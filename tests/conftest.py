import json
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import pytest

from bridge import Xangi


@pytest.fixture
def api():
    calls = []
    mode = {"value": "success"}

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            calls.append((self.path, body, self.headers.get("Authorization")))
            if mode["value"] == "unauthorized":
                self.send_error(401)
            elif mode["value"] == "redirect":
                self.send_response(307)
                self.send_header("Location", "/redirected")
                self.end_headers()
            elif self.path == "/api/sessions":
                self.send_response(200)
                self.end_headers()
                self.wfile.write(b'{"sessionId":"tab5-own-session"}')
            elif self.path == "/api/chat":
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.end_headers()
                if mode["value"] == "disconnect":
                    self.wfile.write(b'event: text\ndata: {"fullText":"partial"}\n\n')
                elif mode["value"] == "error":
                    self.wfile.write(b'event: error\ndata: {"message":"private"}\n\n')
                else:
                    payload = json.dumps(
                        {"response": "こんにちは", "sessionId": "tab5-own-session"}
                    )
                    self.wfile.write(f"event: done\ndata: {payload}\n\n".encode())

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    yield Xangi(f"http://127.0.0.1:{server.server_port}", "secret", timeout=2), calls, mode
    server.shutdown()
    server.server_close()
    thread.join()
