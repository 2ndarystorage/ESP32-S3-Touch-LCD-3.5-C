from pathlib import Path
from contextlib import closing
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import importlib.util
import threading
import unittest

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('voicevox_lan', ROOT / 'waveshare-3.5-unified/tools/voicevox_lan.py')
gateway = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gateway)


class GatewayTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.calls = []

        class Backend(BaseHTTPRequestHandler):
            def do_GET(self):
                cls.calls.append((self.command, self.path, b''))
                data = b'"0.24.0"'
                self.send_response(200)
                self.send_header('Content-Type', 'application/json')
                self.send_header('Content-Length', str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            def do_POST(self):
                data = self.rfile.read(int(self.headers.get('Content-Length', 0)))
                cls.calls.append((self.command, self.path, data))
                result = b'RIFF-test-audio'
                self.send_response(200)
                self.send_header('Content-Type', 'audio/wav')
                self.send_header('Content-Length', str(len(result)))
                self.end_headers()
                self.wfile.write(result)

            def log_message(self, *args):
                pass

        cls.backend = ThreadingHTTPServer(('127.0.0.1', 0), Backend)
        Handler = type('Gateway', (gateway.VoicevoxGateway,), {
            'upstream': 'http://127.0.0.1:' + str(cls.backend.server_port),
            'log_message': lambda self, *args: None})
        cls.frontend = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        cls.threads = [threading.Thread(target=s.serve_forever, daemon=True)
                       for s in (cls.backend, cls.frontend)]
        for t in cls.threads:
            t.start()

    @classmethod
    def tearDownClass(cls):
        for s in (cls.frontend, cls.backend):
            s.shutdown()
            s.server_close()
        for t in cls.threads:
            t.join()

    def setUp(self):
        self.calls.clear()

    def request(self, method, path, body=None, headers=None):
        with closing(http.client.HTTPConnection('127.0.0.1', self.frontend.server_port, timeout=3)) as connection:
            connection.request(method, path, body=body, headers=headers or {})
            response = connection.getresponse()
            return response.status, response.getheader('Content-Type'), response.read()

    def test_query_body_and_wav_response_are_preserved(self):
        body = b'{"outputSamplingRate":24000}'
        path = '/synthesis?speaker=10005'
        status, kind, audio = self.request('POST', path, body, {'Content-Type': 'application/json'})
        self.assertEqual((status, kind, audio), (200, 'audio/wav', b'RIFF-test-audio'))
        self.assertEqual(self.calls, [('POST', path, body)])

    def test_mutating_engine_apis_are_not_exposed(self):
        self.assertEqual(self.request('POST', '/user_dict', b'{}')[0], 404)
        self.assertEqual(self.request('GET', '/settings')[0], 404)
        self.assertEqual(self.calls, [])
        self.assertEqual(self.request('GET', '/version')[2], b'"0.24.0"')

    def test_invalid_body_lengths_never_reach_engine(self):
        for value, expected in [('bad', 400), (str(gateway.MAX_BODY + 1), 413), ('-1', 413)]:
            self.assertEqual(self.request('POST', '/synthesis', b'', {'Content-Length': value})[0], expected)
        self.assertEqual(self.calls, [])


if __name__ == '__main__':
    unittest.main()
