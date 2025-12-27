import socket, struct, sys, time, random, select, json

MSG_TYPE_CONFIG = 1

def discover_ip(oracle_ip):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect((oracle_ip, 5000)) 
        return s.getsockname()[0]
    finally:
        s.close()


class VirtualNode:
    def __init__(self, node_id, neighbors, udp_sock):
        self.id = node_id
        self.neighbors = neighbors
        self.udp_sock = udp_sock
        self.seq_num = 0
        self.lsdb = {self.id: (self.neighbors, self.seq_num)}
        self.update_routing()

    def update_neighbors(self, new_list):
        """Update neighbor list on CONFIG change."""
        self.neighbors = new_list
        print(f"[CONFIG] Updated neighbors for {self.id}: {[ (n['id'], n['cost']) for n in new_list ]}")
        self.seq_num += 1
        self.lsdb[self.id] = (self.neighbors, self.seq_num)
        self.update_routing()
        self.flood_lsa(self.make_lsa())

    def make_lsa(self):
        return {"type":"LSA","source":self.id,"seq":self.seq_num,"neighbors":self.neighbors}

    def flood_lsa(self,msg,except_id=None):
        for nbr in self.neighbors:
            if nbr["id"]==except_id: continue
            try:
                self.udp_sock.sendto(json.dumps(msg).encode(),
                                     (nbr["ip"], int(nbr["port"])))
            except Exception as e:
                print(f"[Flood] Error {e}")

    def update_routing(self):
        # Bellman–Ford 
        graph = {}
        for node,(nbrs,_) in self.lsdb.items():
            graph.setdefault(node,{})
            for n in nbrs:
                graph.setdefault(n['id'],{})
                graph[node][n['id']] = n['cost']
        dist={v:float('inf') for v in graph}
        prev={v:None for v in graph}
        dist[self.id]=0
        for _ in range(len(graph)-1):
            for u in graph:
                for v,w in graph[u].items():
                    if dist[u]+w<dist[v]:
                        dist[v]=dist[u]+w; prev[v]=u
        routing={}
        for d in graph:
            if d==self.id or dist[d]==float('inf'): continue
            hop=d
            while prev[hop] and prev[hop]!=self.id:
                hop=prev[hop]
            routing[d]=(dist[d],hop)
        self.routing=routing
        print(f"[Routing Table {self.id}] {self.routing}")

    def handle_lsa(self,msg):
        src,seq = msg["source"], msg["seq"]
        nbrs = msg["neighbors"]
        known = self.lsdb.get(src)
        if known is None or seq>known[1]:
            self.lsdb[src]=(nbrs,seq)
            print(f"[{self.id}] New LSA from {src}, flooding...")
            self.flood_lsa(msg, except_id=src)
            self.update_routing()

    def run(self):
        next_lsa_time = time.time() + random.uniform(0,2)
        while True:
            now = time.time()
            if now>=next_lsa_time:
                msg=self.make_lsa()
                self.flood_lsa(msg)
                next_lsa_time=now+5
            timeout=max(0,next_lsa_time-now)
            r,_,_=select.select([self.udp_sock],[],[],timeout)
            for sock in r:
                data,_=sock.recvfrom(4096)
                # CONFIG or LSA?
                if len(data)>=2 and data[0]==MSG_TYPE_CONFIG:
                    count=data[1]
                    tuples=[]
                    off=2
                    for _ in range(count):
                        node_chr=chr(data[off]); off+=1
                        #ip=socket.inet_ntoa(data[off:off+4]); off+=4
                        ip=socket.inet_ntop(socket.AF_INET, data[off:off+4]); off+=4
                        port=struct.unpack("!H",data[off:off+2])[0]; off+=2
                        cost=struct.unpack("!i",data[off:off+4])[0]; off+=4
                        tuples.append((node_chr,ip,port,cost))
                    me=[t for t in tuples if t[0]==self.id and t[3]==0]
                    if not me: continue
                    nbrs=[{"id":t[0],"ip":t[1],"port":t[2],"cost":t[3]}
                          for t in tuples if t[0]!=self.id]
                    self.update_neighbors(nbrs)
                else:
                    try:
                        msg=json.loads(data.decode())
                        if msg.get("type")=="LSA": self.handle_lsa(msg)
                    except Exception:
                        continue

# ----------- main --------------
if len(sys.argv)!=3:
    print("Usage: python3 VirtualNode.py <OracleIP> <UDPPort>")
    sys.exit(1)

oracle_ip=sys.argv[1]; local_udp=int(sys.argv[2])
local_ip=discover_ip(oracle_ip)
print(f"Detected outward IP {local_ip}")

# TCP register
tcp=socket.socket(socket.AF_INET,socket.SOCK_STREAM)
tcp.connect((oracle_ip,5000))
tcp.sendall(f"{local_ip} {local_udp}\n".encode())
tcp.close()
print(f"[TCP] Registered with Oracle at {oracle_ip}:5000")

udp=socket.socket(socket.AF_INET,socket.SOCK_DGRAM)
udp.bind((local_ip,local_udp))
print(f"[UDP] Listening on {local_ip}:{local_udp}")

while True:
    data,_=udp.recvfrom(4096)
    if len(data)>=2 and data[0]==MSG_TYPE_CONFIG:
        count=data[1]; off=2
        tuples=[]
        for _ in range(count):
            node_chr=chr(data[off]); off+=1
            #ip=socket.inet_ntoa(data[off:off+4]); off+=4
            ip=socket.inet_ntop(socket.AF_INET, data[off:off+4]); off+=4
            port=struct.unpack("!H",data[off:off+2])[0]; off+=2
            cost=struct.unpack("!i",data[off:off+4])[0]; off+=4
            tuples.append((node_chr,ip,port,cost))
        self_entry=[t for t in tuples if t[3]==0]
        if not self_entry: continue
        node_id=self_entry[0][0]
        neighbors=[{"id":t[0],"ip":t[1],"port":t[2],"cost":t[3]}
                   for t in tuples if t[3]!=0]
        print(f"[CONFIG] Node {node_id} received {len(neighbors)} neighbors.")
        vn=VirtualNode(node_id,neighbors,udp)
        vn.run()
        break
