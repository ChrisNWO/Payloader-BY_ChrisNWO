import http.server, ssl, threading, sys, time, socketserver
PAY = bytes(range(256))*4000  # 1 MB
class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self,*a): pass
    def send_body(self, b, chunked=False, close_delim=False):
        self.send_response(200)
        if chunked:
            self.send_header("Transfer-Encoding","chunked"); self.end_headers()
            for i in range(0,len(b),7000):
                part=b[i:i+7000]; self.wfile.write(b"%x\r\n"%len(part)+part+b"\r\n")
            self.wfile.write(b"0\r\n\r\n"); return
        if not close_delim: self.send_header("Content-Length",str(len(b)))
        self.send_header("Connection","close"); self.end_headers(); self.wfile.write(b)
        if close_delim: self.close_connection=True
    def do_GET(self):
        p=self.path; port=self.server.server_address[1]
        if p=="/file": self.send_body(PAY)
        elif p=="/chunked": self.send_body(PAY, chunked=True)
        elif p=="/close": self.send_body(PAY, close_delim=True)
        elif p=="/r_rel": self.send_response(302); self.send_header("Location","file"); self.send_header("Content-Length","0"); self.end_headers()
        elif p=="/r_abs": self.send_response(301); self.send_header("Location",f"https://localhost:{port}/chunked"); self.send_header("Content-Length","0"); self.end_headers()
        elif p=="/r_http": self.send_response(302); self.send_header("Location",f"http://localhost:{HTTP_PORT}/file"); self.send_header("Content-Length","0"); self.end_headers()
        elif p=="/r_loop": self.send_response(302); self.send_header("Location","/r_loop"); self.send_header("Content-Length","0"); self.end_headers()
        elif p=="/stall": self.send_response(200); self.send_header("Content-Length","100"); self.end_headers(); self.wfile.write(b"x"*10); self.wfile.flush(); time.sleep(6)
        elif p=="/json": self.send_body(open(sys.argv[1],'rb').read())
        elif p.startswith("/www/") and ".." not in p and len(sys.argv) > 2:
            import os
            f=os.path.join(sys.argv[2], p[5:].split("?")[0])
            if os.path.isfile(f): self.send_body(open(f,'rb').read())
            else:
                self.send_response(404); self.send_header("Content-Length","0"); self.end_headers()
        else:
            self.send_response(404); self.send_header("Content-Length","0"); self.end_headers()
class S(socketserver.ThreadingMixIn, http.server.HTTPServer): daemon_threads=True
def serve(port, cert=None, key=None):
    s=S(("127.0.0.1",port),H)
    if cert:
        ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); ctx.load_cert_chain(cert,key); s.socket=ctx.wrap_socket(s.socket, server_side=True)
    threading.Thread(target=s.serve_forever,daemon=True).start()
HTTP_PORT=18080
serve(18443,"good.pem","good.key"); serve(18444,"evil.pem","evil.key"); serve(18445,"other.pem","other.key"); serve(18446,"expired.pem","expired.key"); serve(HTTP_PORT)
print("ready",flush=True)
while True: time.sleep(100)
