"""Exercise URLSession against localhost only; run scripts/test.sh to build first."""
import http.server
import json
import os
import subprocess
import threading
import time
from pathlib import Path

class Fixture(http.server.BaseHTTPRequestHandler):
    value = 70
    redirected = 0
    def log_message(self, *args):
        pass
    def do_POST(self):
        if self.path != '/api/v1/ddc':
            Fixture.redirected += 1
            self.send_error(500)
            return
        assert self.headers.get('Authorization') == 'Bearer test-token-1234567890'
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        if body.get('register') == 254:
            self.send_response(307)
            self.send_header('Location', '/must-not-replay')
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        if body.get('register') == 253:
            time.sleep(.3)
        reply = dict(version=1, requestID=body['requestID'], ok=True, serial=body.get('serial'), register=body.get('register'))
        if body['operation'] == 'write':
            Fixture.value = body['value']
        else:
            reply['value'] = Fixture.value
        data = json.dumps(reply).encode()
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        try:
            self.wfile.write(data)
        except (BrokenPipeError, ConnectionResetError):
            pass

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Fixture)
threading.Thread(target=server.serve_forever, daemon=True).start()
env = dict(os.environ, OPENDDPM_TEST_ESP32_ENDPOINT=f'http://127.0.0.1:{server.server_port}')
try:
    subprocess.run(['build/ESP32TransportTests'], cwd=Path(__file__).resolve().parents[1], env=env, check=True)
    assert Fixture.redirected == 0, 'Redirect replayed a monitor command'
finally:
    server.shutdown()
    server.server_close()
