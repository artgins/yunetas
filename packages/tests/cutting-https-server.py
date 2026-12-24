#!/usr/bin/env python3
#
#   An https server on 127.0.0.1 that does not finish its answers, for the
#   tests of the downloads (test-install-package.sh, test-install-sh.sh).
#
#   Usage: cutting-https-server.py <certificate and key .pem> <file to serve> <log>
#
#   It prints its port, and serves the file at https://localhost:<port>/<mode>/<any name>.
#   It writes "<mode> <first byte asked> <status>" in the log for each request.
#
#       cut       closes each transfer after CUT bytes; continues where asked
#       norange   the same, and ignores the Range of the request
#       stall     sends CUT bytes to the first request, and then nothing, with
#                 the connection open; continues where asked
#       busy      503 to the first two requests, then the file
#       extra     announces 10 bytes that it does not have
#       gone      404
#       silent    closes each connection with no answer
#
#   Copyright (c) 2026, ArtGins.
#
import http.server
import re
import ssl
import sys
import time

CUT = 300000

with open(sys.argv[2], 'rb') as f:
    DATA = f.read()
requests = {}


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def do_GET(self):
        mode = self.path.split('/')[1]
        requests[mode] = requests.get(mode, 0) + 1
        self.close_connection = True

        first = 0
        asked = re.match(r'bytes=(\d+)-$', self.headers.get('Range') or '')
        if asked:
            first = int(asked.group(1))

        status = 200
        if mode == 'gone':
            status = 404
        elif mode == 'busy' and requests[mode] <= 2:
            status = 503
        elif mode == 'silent':
            status = 0
        elif asked and mode != 'norange':
            status = 206 if first < len(DATA) else 416

        with open(sys.argv[3], 'a') as log:
            log.write('%s %d %d\n' % (mode, first, status))
        if status == 0:
            return

        body = b''
        if status in (200, 206):
            body = DATA[first if status == 206 else 0:]
        self.send_response(status)
        self.send_header('Content-Length', str(len(body) + (10 if mode == 'extra' and body else 0)))
        if status == 206:
            self.send_header('Content-Range', 'bytes %d-%d/%d' % (first, len(DATA) - 1, len(DATA)))
        if status == 416:
            self.send_header('Content-Range', 'bytes */%d' % len(DATA))
        self.end_headers()
        if mode in ('cut', 'norange'):
            self.wfile.write(body[:CUT])
        elif mode == 'stall' and requests[mode] == 1:
            self.wfile.write(body[:CUT])
            self.wfile.flush()
            time.sleep(30)
        else:
            self.wfile.write(body)

    def log_message(self, *args):
        pass


class Server(http.server.ThreadingHTTPServer):
    def handle_error(self, request, client_address):
        # a client that leaves in the middle is what these tests do
        if not isinstance(sys.exc_info()[1], OSError):
            super().handle_error(request, client_address)


server = Server(('127.0.0.1', 0), Handler)
server.daemon_threads = True
context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
context.load_cert_chain(sys.argv[1])
server.socket = context.wrap_socket(server.socket, server_side=True)
print(server.server_address[1], flush=True)
server.serve_forever()
