#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 Gaurav Kumar

"""Lightweight mock upstream HTTP server for offline integration tests.

Modes (selected via MODE env var, else X-Velox-Mode header):
  normal   - 200 JSON chat completion
  sse      - 200 text/event-stream token chunks
  sse_hold - long-lived chunked text/event-stream connection
  429      - 429 Too Many Requests + Retry-After
  503      - 503 Service Unavailable

Usage: MODE=normal python3 tests/mock_upstream.py <port>
"""
import os
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 9001
MODE = os.environ.get("MODE", "normal")


class MockHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def setup(self):
        super().setup()
        self.connection.setsockopt(6, 1, 1)  # TCP_NODELAY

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
        if mode not in ("429", "503", "sse", "sse_slow", "sse_abort",
                        "sse_hold") and b'"stream":true' in body:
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
                b"data: {\"token\":\"[DONE]\"}\n\n",
            ]
            payload = b"".join(chunks)
            self._send(200, payload, ctype="text/event-stream",
                       extra={"Cache-Control": "no-cache"})
            return

        if mode == "sse_slow":
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-cache")
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            chunks = [
                b"data: {\"token\":\"Hello\"}\n\n",
                b"data: {\"token\":\" from\"}\n\n",
                b"data: {\"token\":\" slow\"}\n\n",
                b"data: {\"token\":\" upstream\"}\n\n",
                b'data: {"usage":{"prompt_tokens":10,'
                b'"completion_tokens":20}}\n\ndata: [DONE]\n\n',
            ]
            try:
                for payload in chunks:
                    self.wfile.write(b"%x\r\n" % len(payload))
                    self.wfile.write(payload + b"\r\n")
                    self.wfile.flush()
                    time.sleep(0.125)
                self.wfile.write(b"0\r\n\r\n")
                self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError, OSError):
                pass
            return

        if mode == "sse_abort":
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-cache")
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            chunks = [
                b"data: {\"token\":\"tok0\"}\n\n",
                b"data: {\"token\":\"tok1\"}\n\n",
            ]
            try:
                for payload in chunks:
                    self.wfile.write(b"%x\r\n" % len(payload))
                    self.wfile.write(payload + b"\r\n")
                    self.wfile.flush()
                    time.sleep(0.05)
            except (BrokenPipeError, ConnectionResetError, OSError):
                pass
            self.close_connection = True
            return

        if mode == "sse_hold":
            hold = float(os.environ.get("SSE_HOLD_SEC", "3"))
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-cache")
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            try:
                deadline = time.time() + hold
                i = 0
                while time.time() < deadline:
                    payload = (b"data: {\"token\":\"tok%d\"}\n\n"
                               % i)
                    self.wfile.write(b"%x\r\n" % len(payload))
                    self.wfile.write(payload + b"\r\n")
                    self.wfile.flush()
                    i += 1
                    time.sleep(0.1)
                done = b'data: {"usage":{"prompt_tokens":10,'
                done += b'"completion_tokens":20}}\n\ndata: [DONE]\n\n'
                self.wfile.write(b"%x\r\n" % len(done))
                self.wfile.write(done + b"\r\n")
                self.wfile.write(b"0\r\n\r\n")
                self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError, OSError):
                pass
            return

        msg = b'{"id":"chatcmpl-mock","model":"mock-model",'
        msg += b'"choices":[{"message":{"role":"assistant","content":"mock reply"}}],'
        msg += b'"usage":{"prompt_tokens":100,"completion_tokens":50,'
        msg += b'"total_tokens":150}}'
        self._send(200, msg)


def main():
    threading.stack_size(256 * 1024)
    server = ThreadingHTTPServer(("127.0.0.1", PORT), MockHandler)
    server.daemon_threads = True
    server.request_queue_size = 2048
    print(f"mock upstream listening on 127.0.0.1:{PORT} mode={MODE}", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
