#include <bits/stdc++.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <netinet/in.h>
#include <sys/socket.h> 
#include <sys/stat.h>
using namespace std;
 
#define PORT 5000
#define BUFFER_SIZE 1024
#define CHECK_INTERVAL 5 // seconds
#define MSG_TYPE_CONFIG 1

// Global maps
unordered_map<char, set<pair<char,int>>> neighbor_config;
unordered_map<char, pair<string,string>> node_info;

// ------------------ helpers ------------------
time_t get_file_mtime(const string &path) {
    struct stat attr;
    if (stat(path.c_str(), &attr) == 0) return attr.st_mtime;
    return 0;
}

// Reads config file -> adjacency list
vector<vector<int>> tokenize(const string &file) {
    ifstream f(file);
    if (!f.is_open()) { cerr << "Cannot open config file\n"; exit(1); }
    vector<vector<int>> data;
    string line;
    while (getline(f, line)) {
        auto s = line.find_first_not_of(" \t\r\n");
        if (s == string::npos) continue;
        if (line[s] == '#') continue;
        auto e = line.find_last_not_of(" \t\r\n");
        string trimmed = line.substr(s, e - s + 1);
        if (!isdigit(trimmed[0]) && trimmed[0] != '-' && trimmed[0] != '+') continue;
        vector<int> row;
        regex re(R"([+-]?\d+)");
        for (sregex_iterator it(trimmed.begin(), trimmed.end(), re), end; it != end; ++it)
            row.push_back(stoi(it->str()));
        if (!row.empty()) data.push_back(row);
    }
    return data; 
}

unordered_map<char, set<pair<char,int>>> build_map(const vector<vector<int>> &data) {
    unordered_map<char, set<pair<char,int>>> g;
    int n = data.size();
    for (int i = 0; i < n; ++i) {
        char node = 'A' + i;
        for (int j = 0; j < (int)data[i].size(); ++j) {
            int cost = data[i][j];
            if (cost == -1) continue;
            char nbr = 'A' + i + j + 1;
            if (nbr <= 'A' + n) {
                g[node].insert({nbr, cost});
                g[nbr].insert({node, cost});
            }
        }
    }
    return g;
}

set<char> diff_nodes(const unordered_map<char,set<pair<char,int>>> &oldm,
                     const unordered_map<char,set<pair<char,int>>> &newm) {
    set<char> changed;
    set<char> all;
    for (auto &p: oldm) all.insert(p.first);
    for (auto &p: newm) all.insert(p.first);
    for (char c : all) {
        if (oldm.find(c)==oldm.end() || newm.find(c)==newm.end()
            || oldm.at(c)!=newm.at(c)) changed.insert(c);
    }
    return changed;
}

// ------------------ Binary CONFIG sender ------------------
void send_config_binary(int sock, char node) {
    auto info_it = node_info.find(node);
    if (info_it == node_info.end()) return;

    const auto &[ip, port_str] = info_it->second;
    int port = stoi(port_str);
    if (port <= 0 || port > 65535) return;

    vector<uint8_t> msg;
    msg.push_back(MSG_TYPE_CONFIG);
    // placeholder for count
    msg.push_back(0);

    // Build tuples: self (cost=0) + neighbors
    vector<tuple<char,string,int,int>> tuples;
    tuples.push_back({node, ip, port, 0}); // self
    for (auto &p : neighbor_config[node]) {
        char nbr = p.first;
        int cost = p.second;
        if (node_info.find(nbr) != node_info.end())
            tuples.push_back({nbr, node_info[nbr].first, stoi(node_info[nbr].second), cost});
    }

    msg[1] = (uint8_t)tuples.size();

    for (auto &[id, ip_s, udp_port, cost] : tuples) {
        msg.push_back((uint8_t)id);
        in_addr addr{};
        inet_pton(AF_INET, ip_s.c_str(), &addr);
        uint32_t ip_bin = addr.s_addr;
        uint8_t *bytes = (uint8_t*)&ip_bin;
        msg.insert(msg.end(), bytes, bytes+4);
        uint16_t nport = htons((uint16_t)udp_port);
        uint8_t *pb = (uint8_t*)&nport;
        msg.insert(msg.end(), pb, pb+2);
        int32_t ncost = htonl(cost);
        uint8_t *cb = (uint8_t*)&ncost;
        msg.insert(msg.end(), cb, cb+4);
    }

    sockaddr_in cli{};
    cli.sin_family = AF_INET;
    cli.sin_port = htons(port);
    inet_pton(AF_INET, ip.c_str(), &cli.sin_addr);

    sendto(sock, msg.data(), msg.size(), 0, (sockaddr*)&cli, sizeof(cli));

    cout << "[UDP] Sent binary CONFIG to node " << node << " (" << ip << ":" << port
         << "), tuples=" << tuples.size() << endl;
}

// ----------------------------------------------------------
int main(int argc, char *argv[]) {
    if (argc != 2) { cerr << "Usage: " << argv[0] << " <config_file>\n"; return 1; }

    string cfg = argv[1];
    neighbor_config = build_map(tokenize(cfg));

    // ---------------- TCP REGISTRATION PHASE ----------------
    int sfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sfd < 0) {
        perror("socket() failed");
        return 1;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(PORT);

    if (bind(sfd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind() failed");
        close(sfd);
        return 1;
    }
    if (listen(sfd, SOMAXCONN) < 0) {
        perror("listen() failed");
        close(sfd);
        return 1;
    }
 
    cout << "Waiting for Virtual Nodes..." << endl;

    int count = 0;
    int max_clients = neighbor_config.size();
    if (max_clients > 26) max_clients = 26; // enforce upper bound A–Z

    while (true) {
        sockaddr_in cli;
        socklen_t len = sizeof(cli);
        int cfd = accept(sfd, (sockaddr*)&cli, &len);
        if (cfd < 0) {
            perror("accept() failed");
            continue;
        }

        char buf[128];
        int r = recv(cfd, buf, sizeof(buf) - 1, 0);
        if (r > 0) {
            buf[r] = '\0';
            string ip, port;
            istringstream(buf) >> ip >> port;

            if (count < max_clients) {
                char node = 'A' + count;
                node_info[node] = {ip, port};
                cout << "Registered node " << node
                    << " from " << ip << ":" << port << endl;
                ++count;
            } else {
                // Extra node beyond configuration — isolated island
                cout << "[Oracle] Extra node connected from "
                    << ip << ":" << port
                    << " — isolated island (ignored in topology)" << endl;
            }
        }
        close(cfd);

        // If we’ve registered all configured nodes, we can stop accepting
        if (count >= max_clients)
            break;
    }

    close(sfd);
    // ---------------- UDP CONFIG SENDING PHASE ----------------

    int udp_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (udp_sock < 0) { perror("socket() failed for UDP"); return 1; }
    sockaddr_in loc{}; loc.sin_family=AF_INET; 
    loc.sin_port=htons(0); loc.sin_addr.s_addr=INADDR_ANY;
    if (bind(udp_sock,(sockaddr*)&loc,sizeof(loc)) < 0) { perror("bind() failed for UDP"); close(udp_sock); return 1; }

    for (auto &p: node_info) {
        send_config_binary(udp_sock, p.first);
    }

    time_t last_m = get_file_mtime(cfg);
    cout << "[Monitor] Watching for config changes...\n";

    while (true) {
        sleep(CHECK_INTERVAL);
        time_t now = get_file_mtime(cfg);
        if (now!=last_m && now!=0) {
            last_m = now;
            auto new_map = build_map(tokenize(cfg));
            auto changed = diff_nodes(neighbor_config, new_map);
            neighbor_config = new_map;
            for (char c: changed)
                if (node_info.count(c)) send_config_binary(udp_sock, c);
        }
    }
}
