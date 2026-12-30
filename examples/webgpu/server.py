"""Serve local WebGPU builds without caching files across rebuilds or presets."""
import argparse
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--threads", action="store_true", help="Enable isolation for SharedArrayBuffer")
args = parser.parse_args()


class ExampleHandler(SimpleHTTPRequestHandler):
    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        if args.threads:
            self.send_header("Cross-Origin-Opener-Policy", "same-origin")
            self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        super().end_headers()


with ThreadingHTTPServer(("127.0.0.1", 8000), ExampleHandler) as server:
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
