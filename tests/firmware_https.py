"""Exercise TDM's firmware service over loopback TLS without hardware or external network access."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import os
import ssl
import subprocess
import sys
import tempfile
import threading

LOOPBACK = '127.0.0.1'
MANIFEST = '/update/Thymio2-firmware-meta.xml'
IMAGE = '/update/fixture.hex'
HEX = b':0100000001FE\n:00000001FF\n'


def certificates(openssl, root):
    config = root / 'request.cnf'
    config.write_text('[req]\ndistinguished_name=dn\n[dn]\n')
    def run(*args):
        subprocess.run([openssl, *args], cwd=root, capture_output=True, check=True)
    run('req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', 'ca.key', '-out', 'ca.pem',
        '-days', '2', '-subj', '/CN=TDM fixture CA', '-config', config,
        '-addext', 'basicConstraints=critical,CA:TRUE', '-addext', 'keyUsage=critical,keyCertSign')
    run('req', '-new', '-newkey', 'rsa:2048', '-nodes', '-keyout', 'server.key', '-out', 'server.csr',
        '-subj', '/CN=localhost', '-config', config)
    for serial, cert, san in [('2', 'server.pem', f'IP:{LOOPBACK}'), ('3', 'wrong-host.pem', 'DNS:localhost')]:
        (root / 'server.ext').write_text(f'subjectAltName={san}\nextendedKeyUsage=serverAuth\n')
        run('x509', '-req', '-in', 'server.csr', '-CA', 'ca.pem', '-CAkey', 'ca.key', '-set_serial', serial,
            '-days', '2', '-extfile', 'server.ext', '-out', cert)


def exercise(probe, protocol, root, case, mode, expected_paths):
    paths = []
    protocol_checks = []
    probe_finished = threading.Event()
    port_file = root / 'port'
    port_file.unlink(missing_ok=True)

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_GET(self):
            paths.append(self.path)
            if self.path == MANIFEST:
                if case == 'responsive':
                    # The firmware response is held until a full TDM handshake succeeds on this same io_context.
                    protocol_checks.append(subprocess.run([protocol, 'tcp', port_file.read_text()],
                                                          capture_output=True, timeout=6).returncode)
                if case in ('cancel', 'timeout'):
                    # Hold the manifest until the probe observes cancellation or its deadline.
                    probe_finished.wait()
                    return
                target = IMAGE
                if case == 'absolute':
                    target = f'https://{LOOPBACK}:{self.server.server_port}{IMAGE}'
                elif case == 'cross-host':
                    target = 'https://example.invalid' + IMAGE
                body = f'<firmware version="14" url="{target}"/>'.encode()
                if case == 'bad-manifest' and len(paths) == 1:
                    body = b'<firmware'
                if case == 'node-failure':
                    body = b'invalid XML'
                if case == 'large-manifest':
                    body = b'x' * 65537
            elif self.path == IMAGE:
                body = HEX
                if case == 'bad-image' and paths.count(IMAGE) == 1:
                    body = b'invalid HEX'
                if case == 'redirect':
                    self.send_response(302)
                    self.send_header('Location', 'https://example.invalid/')
                    self.end_headers()
                    return
            else:
                self.send_error(404)
                return
            self.send_response(200)
            size = len(body)
            if case == 'truncated' and self.path == IMAGE:
                size += 4
            self.send_header('Content-Length', str(size))
            self.end_headers()
            try:
                self.wfile.write(body)
            except (BrokenPipeError, ConnectionResetError, ssl.SSLError):
                pass

    with ThreadingHTTPServer((LOOPBACK, 0), Handler) as server:
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        cert = 'wrong-host.pem' if case == 'wrong-host' else 'server.pem'
        tls.load_cert_chain(root / cert, root / 'server.key')
        server.socket = tls.wrap_socket(server.socket, server_side=True)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            ca = 'system' if case == 'untrusted' else str(root / 'ca.pem')
            args = [probe, LOOPBACK, str(server.server_port), ca, mode, port_file]
            if sys.platform == 'darwin' and case in ('unplug', 'node-failure'):
                master, slave = os.openpty()
                try:
                    subprocess.run([*args, os.ttyname(slave)], check=True, timeout=30)
                finally:
                    os.close(slave)
                    os.close(master)
            else:
                subprocess.run(args, check=True, timeout=30)
        finally:
            probe_finished.set()
            server.shutdown()
            thread.join()
    assert paths == expected_paths, (case, paths)
    if case == 'responsive':
        assert protocol_checks == [0], protocol_checks


def main():
    probe, protocol, openssl = sys.argv[1:]
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        certificates(openssl, root)
        for case, mode, paths in [
            ('responsive', 'responsive', [MANIFEST, IMAGE]),
            ('absolute', 'success', [MANIFEST, IMAGE]),
            ('untrusted', 'failure', []),
            ('wrong-host', 'failure', []),
            ('cross-host', 'failure', [MANIFEST]),
            ('large-manifest', 'failure', [MANIFEST]),
            ('redirect', 'failure', [MANIFEST, IMAGE]),
            ('truncated', 'failure', [MANIFEST, IMAGE]),
            ('bad-manifest', 'retry', [MANIFEST, MANIFEST, IMAGE]),
            ('bad-image', 'retry', [MANIFEST, IMAGE, IMAGE]),
            ('timeout', 'timeout', [MANIFEST]),
            ('cancel', 'cancel', [MANIFEST]),
            ('unplug', 'unplug', [MANIFEST, IMAGE]),
        ]:
            if case == 'unplug' and sys.platform not in ('win32', 'darwin'):
                continue  # Only the serial backend can stand in for a physical device here.
            print(case, flush=True)
            exercise(probe, protocol, root, case, mode, paths)
        if sys.platform == 'darwin':
            exercise(probe, protocol, root, 'node-failure', 'node-failure', [MANIFEST])


if __name__ == '__main__':
    main()
