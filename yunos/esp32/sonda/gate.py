#!/usr/bin/env python3
##############################################
#   A gate for the tests of sonda
#
#   ./gate.py [ip] [port]     default: 127.0.0.1 2035
#
#   It prints each reading and answers {"status": 0}.
##############################################
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


class Gate(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_POST(self):
        size = int(self.headers.get("Content-Length", 0))
        print(self.rfile.read(size).decode(), flush=True)

        answer = b'{"status": 0}'
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(answer)))
        self.end_headers()
        self.wfile.write(answer)

    def log_message(self, *args):
        pass


if __name__ == "__main__":
    ip = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 2035
    print(f"gate in http://{ip}:{port}", flush=True)
    try:
        ThreadingHTTPServer((ip, port), Gate).serve_forever()
    except KeyboardInterrupt:
        pass
