#!/usr/bin/env python3
"""Production desktop WSS + Noise integration against an isolated TLS peer.

Uses disposable keys, simulated readings, and no public relay or pump commands.
Requires a configured desktop build and websockets==15.0.1.
"""
import ctypes as c
import json
import logging
import os
from pathlib import Path
import queue
import shlex
import ssl
import subprocess
import tempfile
import threading
import time
from websockets.sync.server import serve
from websockets.exceptions import ConnectionClosed

root = Path(__file__).resolve().parents[1]
build = root / 'build/desktop'
lib = c.CDLL(str(build / 'relay/libheisha_noise_api.so'))
lib.hn_new.restype = c.c_void_p
lib.hn_new.argtypes = [c.c_int, c.c_int, c.c_void_p, c.c_void_p, c.c_void_p, c.c_void_p]
for name, types in {
    'hn_keypair': [c.c_void_p, c.c_void_p],
    'hn_write': [c.c_void_p, c.c_void_p, c.c_size_t],
    'hn_read': [c.c_void_p, c.c_void_p, c.c_size_t],
    'hn_open': [c.c_void_p, c.c_void_p, c.c_size_t],
    'hn_free': [c.c_void_p],
}.items():
    getattr(lib, name).argtypes = types

def key(text):
    return (c.c_ubyte * 32).from_buffer_copy(bytes.fromhex(text))

with tempfile.TemporaryDirectory(prefix='heisha-relay-transport-') as temporary:
    work = Path(temporary)
    binary = work / 'transport'
    subprocess.run([
        *shlex.split(os.environ.get('HOST_CC', 'cc')), '-std=c11', '-Wall', '-Wextra', '-Werror', '-pthread',
        '-I', str(root / 'main'), '-I', str(root / 'main/relay'),
        '-I', str(root / 'targets/desktop/relay'), '-I', str(build / '_deps/panel_cjson-src'),
        str(root / 'tests/test_relay_transport.c'),
        str(build / 'relay/libheisha_relay.a'), str(build / '_deps/panel_cjson-src/cJSON.c'),
        str(build / '_deps/panel_websockets-build/lib/libwebsockets.a'),
        '-L', str(build / 'relay'), '-lheisha_noise_api', '-Wl,-rpath,' + str(build / 'relay'),
        '-lssl', '-lcrypto', '-lm', '-o', str(binary),
    ], check=True)
    certificate, private_key = work / 'cert.pem', work / 'key.pem'
    subprocess.run([
        'openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', str(private_key),
        '-out', str(certificate), '-days', '1', '-subj', '/CN=localhost',
        '-addext', 'subjectAltName=DNS:localhost',
    ], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.load_cert_chain(certificate, private_key)
    connections, frames = queue.Queue(), queue.Queue()

    def handle(connection):
        assert len(connection.request.path) == 65
        connections.put(connection)
        try:
            for frame in connection:
                assert isinstance(frame, bytes), 'Plaintext telemetry is forbidden'
                frames.put(frame)
        except ConnectionClosed:
            pass

    with serve(handle, '127.0.0.1', 0, ssl=tls, logger=logging.getLogger('relay-test')) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        url = f'wss://localhost:{server.socket.getsockname()[1]}'

        def launch(trusted):
            env = dict(os.environ)
            if trusted:
                env['SSL_CERT_FILE'] = str(certificate)
            else:
                env.pop('SSL_CERT_FILE', None)
            return subprocess.Popen([str(binary), url], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                    stderr=subprocess.PIPE, text=True, env=env)

        def command(process, text):
            process.stdin.write(text + '\n')
            process.stdin.flush()
            return process.stdout.readline().strip()

        def finish(process):
            output, errors = process.communicate('quit\n', timeout=8)
            assert process.returncode == 0, errors
            assert 'worker stopped' in errors and 'room_target' not in errors
            return errors

        process = launch(False)
        try:
            assert process.stdout.readline().strip() == 'READY'
            command(process, "pair")
            time.sleep(2)
            assert connections.empty() and frames.empty(), 'Untrusted TLS peer was accepted'
            finish(process)
        finally:
            if process.poll() is None:
                process.kill(); process.wait()

        process = launch(True)
        session = None
        try:
            assert process.stdout.readline().strip() == 'READY'
            time.sleep(.3)
            assert connections.empty(), "Unpaired panel opened a socket"
            qr = json.loads(command(process, "pair"))
            connection = connections.get(timeout=8)
            time.sleep(.2)
            assert frames.empty(), 'Telemetry was sent before pairing'
            private, public = (c.c_ubyte * 32)(), (c.c_ubyte * 32)()
            assert lib.hn_keypair(private, public) == 0

            def handshake(pairing):
                sid = os.urandom(16)
                session = lib.hn_new(1, int(pairing), private, key(qr['key']),
                                     key(qr['secret']) if pairing else None, c.c_char_p(sid))
                assert session
                def send(kind, payload):
                    connection.send(b'HP\x02' + bytes([kind]) + sid + payload)
                def write():
                    buf = c.create_string_buffer(512)
                    n = lib.hn_write(session, buf, 512)
                    assert n > 0
                    return buf.raw[:n]
                send(1 if pairing else 4, (bytes.fromhex(qr['ticket']) if pairing else b'') + write())
                response = frames.get(timeout=8)
                assert response[3] == (2 if pairing else 5) and response[4:20] == sid
                assert lib.hn_read(session, c.c_char_p(response[20:]), len(response) - 20) == 0
                if pairing:
                    send(3, write())
                    time.sleep(.3)
                    assert frames.empty(), 'Local approval was bypassed'
                    assert command(process, 'approve') == 'APPROVED'
                return session, sid

            def plaintext(expected_sid):
                response = frames.get(timeout=8)
                assert response[3] == 6 and response[4:20] == expected_sid
                buf = c.create_string_buffer(response[20:], 2064)
                n = lib.hn_open(session, buf, len(response) - 20)
                assert n >= 0
                return buf.raw[:n]

            session, sid = handshake(True)
            assert plaintext(sid) == b'ready'
            assert json.loads(plaintext(sid))['room_target'] == 20.5
            connection.close()
            lib.hn_free(session); session = None
            connection = connections.get(timeout=8)
            while not frames.empty(): frames.get_nowait()
            session, sid = handshake(False)
            assert plaintext(sid) == b'ready'
            assert json.loads(plaintext(sid))['room_target'] == 20.5
            errors = finish(process)
            assert qr['channel'] not in errors and qr['secret'] not in errors
        finally:
            if session: lib.hn_free(session)
            if process.poll() is None:
                process.kill(); process.wait()
        server.shutdown()
        thread.join(timeout=5)
print('Desktop verified WSS, local approval, encrypted telemetry, reconnect and shutdown passed.')
