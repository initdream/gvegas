#!/usr/bin/env python3
"""Capture server for GLOTv3/GAIA telemetry from the game.

The engine resolves eve.gameloft.com:20001 (GAIA config bootstrap)
and then POSTs event batches to the "pandora" URL returned in the
config JSON.  Point the game at this server with:

    GV_GLOT_REDIRECT=127.0.0.1 python3 tools/glot_server.py
    GV_GLOT_REDIRECT=127.0.0.1 ./run.sh

The server answers the config bootstrap with a pandora URL pointing
back at itself, logs every request (method, path, headers, body)
to stdout and to a JSON-lines capture file, and replies 200 {} to
event posts.  Iterate on response formats from real captures.
"""

from __future__ import annotations

import argparse
import json
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

CAPTURE = None


def log_event(obj: dict) -> None:
    line = json.dumps(obj, ensure_ascii=False)
    print(line, flush=True)
    if CAPTURE is not None:
        with open(CAPTURE, "a", encoding="utf-8") as f:
            f.write(line + "\n")


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def _read_body(self) -> bytes:
        n = int(self.headers.get("Content-Length") or 0)
        return self.rfile.read(n) if n else b""

    def _reply(self, code: int, payload: bytes, ctype: str = "application/json") -> None:
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        if payload:
            self.wfile.write(payload)

    def _handle(self, method: str) -> None:
        body = self._read_body() if method in ("POST", "PUT") else b""
        log_event({
            "ts": time.time(),
            "method": method,
            "path": self.path,
            "headers": dict(self.headers),
            "body": body.decode("utf-8", "replace"),
        })
        host = self.headers.get("Host", "127.0.0.1:20001")
        if self.path.startswith("/config/"):
            payload = json.dumps(
                {"pandora": f"http://{host}/pandora"}).encode()
            self._reply(200, payload)
        elif method == "GET":
            self._reply(404, b"{}")
        else:
            self._reply(200, b"{}")

    def do_GET(self) -> None:
        self._handle("GET")

    def do_POST(self) -> None:
        self._handle("POST")

    def do_PUT(self) -> None:
        self._handle("PUT")

    def log_message(self, fmt: str, *args) -> None:
        pass


def main() -> int:
    global CAPTURE
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=20001)
    ap.add_argument("--log", default="glot-capture.jsonl",
                    help="append capture JSON lines here (default: %(default)s)")
    args = ap.parse_args()
    CAPTURE = args.log
    server = ThreadingHTTPServer((args.host, args.port), Handler)
    print(f"[glot] listening on {args.host}:{args.port}, capture -> {CAPTURE}",
          file=sys.stderr)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
