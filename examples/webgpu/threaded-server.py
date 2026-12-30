"""Serve browser pthread builds with the isolation required by SharedArrayBuffer."""
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer


class IsolatedHandler(SimpleHTTPRequestHandler):
    def end_headers(self):
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        super().end_headers()


with ThreadingHTTPServer(("127.0.0.1", 8000), IsolatedHandler) as server:
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
