#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 Gaurav Kumar

"""Minimal local HTTPS upstream used by tests/test_tls.sh."""
import ssl
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

PORT = int(sys.argv[1])
CERT = sys.argv[2]
KEY = sys.argv[3]


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        sys.stderr.write("[tls-mock] %s\n" % (fmt % args))

    def do_POST(self):
        length = int(self.headers.get("Content-Length", 0))
        body = self.rfile.read(length) if length else b""
        if b'"stream":true' in body:
            payload = (b'data: {"token":"Hello"}\n\n'
                       b'data: {"token":" over TLS"}\n\n'
                       b'data: {"usage":{"prompt_tokens":10,'
                       b'"completion_tokens":20}}\n\n'
                       b'data: [DONE]\n\n')
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
            return
        payload = (b'{"id":"chatcmpl-tls","model":"mock-model",'
                   b'"choices":[{"message":{"role":"assistant",'
                   b'"content":"mock TLS reply"}}],'
                   b'"usage":{"prompt_tokens":100,"completion_tokens":50,'
                   b'"total_tokens":150}}')
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


def main():
    threading.stack_size(256 * 1024)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(CERT, KEY)
    server = ThreadingHTTPServer(("127.0.0.1", PORT), Handler)
    server.daemon_threads = True
    server.request_queue_size = 128
    server.socket = ctx.wrap_socket(server.socket, server_side=True)
    print("tls mock listening on 127.0.0.1:%d" % PORT, flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
