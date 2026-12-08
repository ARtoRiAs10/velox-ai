#!/usr/bin/env python3
"""Lightweight mock upstream HTTP server for offline integration tests.

Modes (selected via MODE env var, else X-Velox-Mode header):
  normal   - 200 JSON chat completion
  sse      - 200 text/event-stream token chunks
  429      - 429 Too Many Requests + Retry-After
  503      - 503 Service Unavailable

Usage: MODE=normal python3 tests/mock_upstream.py <port>
"""
import os
import sys
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 9001
MODE = os.environ.get("MODE", "normal")


class MockHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, format, *args):
        sys.stderr.write("[mock %d] %s\n" % (PORT, format % args))

    def _read_body(self):
        length = int(self.headers.get("Content-Length", 0))
        return self.rfile.read(length) if length else b""

    def _mode(self):
        return self.headers.get("X-Velox-Mode", MODE)

    def _send(self, code, body, ctype="application/json", extra=None):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        if extra:
            for k, v in extra.items():
                self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        body = self._read_body()  # consume request body
        mode = self._mode()
        if mode not in ("429", "503") and b'"stream":true' in body:
            mode = "sse"

        if mode == "429":
            msg = b'{"error":"rate limited","retry_after":1}'
            self._send(429, msg, extra={"Retry-After": "1"})
            return
        if mode == "503":
            msg = b'{"error":"unavailable"}'
            self._send(503, msg)
            return

        if mode == "sse":
            chunks = [
                b"data: {\"token\":\"Hello\"}\n\n",
                b"data: {\"token\":\" world\"}\n\n",
                b"data: {\"token\":\"!\"}\n\n",
                b"data: [DONE]\n\n",
            ]
            payload = b"".join(chunks)
            self._send(200, payload, ctype="text/event-stream",
                       extra={"Cache-Control": "no-cache"})
            return

        msg = b'{"id":"chatcmpl-mock","model":"mock-model",'
        msg += b'"choices":[{"message":{"role":"assistant","content":"mock reply"}}]}'
        self._send(200, msg)


def main():
    server = HTTPServer(("127.0.0.1", PORT), MockHandler)
    print(f"mock upstream listening on 127.0.0.1:{PORT} mode={MODE}", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
