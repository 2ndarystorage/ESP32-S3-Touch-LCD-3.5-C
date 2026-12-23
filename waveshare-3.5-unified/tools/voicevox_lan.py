#!/usr/bin/env python3
"""Expose only the read/synthesis VOICEVOX APIs to the display on the LAN."""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import urllib.error
import urllib.parse
import urllib.request

MAX_BODY = 256 * 1024
MAX_REPLY = 8 * 1024 * 1024


class VoicevoxGateway(BaseHTTPRequestHandler):
    upstream = 'http://127.0.0.1:50122'

    def log_message(self, format, *args):
        # Avoid retaining article text from the audio_query URL.
        print(self.command, urllib.parse.urlsplit(self.path).path, flush=True)

    def forward(self):
        path = urllib.parse.urlsplit(self.path).path
        allowed = {'GET': {'/version', '/speakers'}, 'POST': {'/audio_query', '/synthesis'}}
        if path not in allowed.get(self.command, set()):
            self.send_error(404)
            return
        try:
            length = int(self.headers.get('Content-Length', '0'))
        except ValueError:
            self.send_error(400)
            return
        if not 0 <= length <= MAX_BODY:
            self.send_error(413)
            return
        if self.headers.get('Transfer-Encoding'):
            self.send_error(400)
            return
        body = self.rfile.read(length) if self.command == 'POST' else None
        query = urllib.parse.urlsplit(self.path).query
        target = self.upstream + path + ('?' + query if query else '')
        headers = {'Content-Type': self.headers.get('Content-Type', 'application/json')}
        request = urllib.request.Request(target, data=body, headers=headers, method=self.command)
        try:
            try:
                response = urllib.request.urlopen(request, timeout=30)
            except urllib.error.HTTPError as error:
                response = error
            with response:
                data = response.read(MAX_REPLY + 1)
                if len(data) > MAX_REPLY:
                    self.send_error(502)
                    return
                self.send_response(response.status)
                self.send_header('Content-Type', response.headers.get('Content-Type', 'application/octet-stream'))
                self.send_header('Content-Length', str(len(data)))
                self.send_header('Cache-Control', 'no-store')
                self.send_header('Connection', 'close')
                self.end_headers()
                self.wfile.write(data)
        except (OSError, urllib.error.URLError):
            self.send_error(503, 'Voice engine is not available')

    do_GET = forward
    do_POST = forward


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', type=int, default=50021)
    parser.add_argument('--upstream', default=VoicevoxGateway.upstream)
    args = parser.parse_args()
    url = urllib.parse.urlsplit(args.upstream)
    if (url.scheme != 'http' or url.hostname not in {'127.0.0.1', 'localhost', '::1'}
            or url.username or url.password or url.path not in {'', '/'} or url.query or url.fragment):
        parser.error('The voice engine must be on this Mac loopback address')
    VoicevoxGateway.upstream = args.upstream.rstrip('/')
    ThreadingHTTPServer(('0.0.0.0', args.port), VoicevoxGateway).serve_forever()


if __name__ == '__main__':
    main()
