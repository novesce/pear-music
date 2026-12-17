#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Exercise real curl + FFmpeg against temporary audio and an isolated test CA."""
import http.server
import io
from pathlib import Path
import ssl
import subprocess
import sys
import tempfile
import threading
import wave


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = b'Invalid input fixture'
        if self.path in ('/fixture.wav?test=1&v=2', '/file?token=private'):
            raw = io.BytesIO()
            with wave.open(raw, 'wb') as wav:
                wav.setparams((1, 2, 8000, 0, 'NONE', ''))
                wav.writeframes(bytes(16000))
            body = raw.getvalue()
        if self.path == '/stream?token=private':
            # Synthetic raw PCM from stdin. No audio output or user files.
            body = subprocess.check_output(['ffmpeg', '-nostdin', '-v', 'quiet', '-f', 's16le',
                '-ar', '48000', '-ac', '2', '-i', 'pipe:0', '-f', 'flac', 'pipe:1'],
                input=bytes(48000 * 4))
        self.send_response(200)
        self.send_header('Content-Type', 'audio/wav')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


executable = Path(sys.argv[1] if len(sys.argv) > 1 else 'build/download-test').resolve(strict=True)
with tempfile.TemporaryDirectory(prefix='pear-test-tls-') as temp:
    cert, key = Path(temp, 'test.pem'), Path(temp, 'test.key')
    subprocess.run(['openssl','req','-x509','-newkey','rsa:2048','-nodes',
                    '-keyout',str(key),'-out',str(cert),'-days','1','-subj','/CN=127.0.0.1',
                    '-addext','subjectAltName=IP:127.0.0.1'], check=True, stderr=subprocess.DEVNULL)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert,key)
    with http.server.HTTPServer(('127.0.0.1',0),Handler) as server:
        server.socket = context.wrap_socket(server.socket,server_side=True)
        threading.Thread(target=server.serve_forever,daemon=True).start()
        # The ephemeral certificate exists only in this child mount namespace.
        # curl's ordinary TLS checks are enabled, no system trust files change.
        try:
            subprocess.run(['bwrap','--ro-bind','/usr','/usr','--symlink','usr/lib','/lib',
                            '--symlink','usr/lib','/lib64','--symlink','usr/bin','/bin',
                            '--proc','/proc','--dev','/dev','--tmpfs','/tmp',
                            '--ro-bind',str(cert),'/etc/ssl/certs/ca-certificates.crt',
                            '--ro-bind',str(executable),'/download-test','--chdir','/tmp',
                            '--clearenv','--setenv','PATH','/usr/bin:/bin',
                            '/download-test',str(server.server_port)],check=True,timeout=20)
        finally:
            server.shutdown()
