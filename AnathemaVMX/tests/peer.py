"""peer.py [ADDRESS...]: the other end of net.pl on the host. Port 7001 sends without end, 7002 takes everything, 7003 answers each byte (round trips),
7004 HTTP: GET /MB with the data's MD5 in X-Md5, PUT = MD5 of what came. Ends with its parent process."""
import ctypes, hashlib, http.server, os, signal, socket, sys, threading
ctypes.CDLL(None).prctl(1, signal.SIGKILL)
MB = os.urandom(1 << 20)
def source(c):
    while True: c.sendall(MB)
def sink(c):
    b = bytearray(1 << 20)
    while c.recv_into(b): pass
def echo(c):
    c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    while x := c.recv(65536): c.sendall(x)
def safe(f, c):
    try: f(c)
    except OSError: pass
    finally: c.close()
def serve(port, f):
    s = socket.create_server(("::", port), family=socket.AF_INET6, dualstack_ipv6=True, backlog=64)
    while True: threading.Thread(target=safe, args=(f, s.accept()[0]), daemon=True).start()
class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def do_GET(self):
        n = min(int(self.path.strip("/") or 1), 4096); h = hashlib.md5(); [h.update(MB) for _ in range(n)]
        self.send_response(200); self.send_header("Content-Length", str(n << 20)); self.send_header("X-Md5", h.hexdigest()); self.end_headers()
        for _ in range(n): self.wfile.write(MB)
    def do_PUT(self):
        if self.headers.get("Expect"): self.send_response_only(100); self.end_headers()
        h, left = hashlib.md5(), int(self.headers["Content-Length"])
        while left and (x := self.rfile.read(min(left, 1 << 20))): h.update(x); left -= len(x)
        b = h.hexdigest().encode() + b"\n"; self.send_response(200); self.send_header("Content-Length", str(len(b))); self.end_headers(); self.wfile.write(b)
class S(http.server.ThreadingHTTPServer): address_family = socket.AF_INET6; daemon_threads = True
for p, f in ((7001, source), (7002, sink), (7003, echo)): threading.Thread(target=serve, args=(p, f), daemon=True).start()
S(("::", 7004), H).serve_forever()
