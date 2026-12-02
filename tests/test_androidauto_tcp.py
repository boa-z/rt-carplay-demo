import fcntl
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


def exercise(stream, context):
    incoming, outgoing = ssl.MemoryBIO(), ssl.MemoryBIO()
    tls = context.wrap_bio(incoming, outgoing, server_side=True)

    def exact(length):
        result = bytearray()
        while len(result) < length:
            data = stream.recv(length - len(result))
            if not data:
                raise EOFError('receiver closed during exchange')
            result.extend(data)
        return result

    def receive(expected_channel, expected_message):
        channel, flags, length = struct.unpack('>BBH', exact(4))
        assert channel == expected_channel and flags & 3 == 3
        data = exact(length)
        if flags & 8:
            incoming.write(data)
            data = tls.read()
        assert int.from_bytes(data[:2], 'big') == expected_message
        return data[2:]

    def send(channel, flags, message, body=b''):
        data = struct.pack('>H', message) + body
        if flags & 8:
            tls.write(data)
            data = outgoing.read()
        stream.sendall(struct.pack('>BBH', channel, flags, len(data)) + data)

    assert receive(0, 1) == bytes.fromhex('00010001')
    send(0, 3, 2, bytes.fromhex('000100010000'))
    while True:
        incoming.write(receive(0, 3))
        try:
            tls.do_handshake()
            ready = True
        except ssl.SSLWantReadError:
            ready = False
        if outgoing.pending:
            send(0, 7, 3, outgoing.read())
        if ready:
            break
    assert tls.getpeercert() and receive(0, 4) == b'\x08\x00'
    send(0, 11, 5)
    assert b'Linux Projection' in receive(0, 6)
    send(0, 11, 18, b'\x08\x01')
    assert receive(0, 19) == b'\x08\x03'
    send(1, 15, 7, bytes.fromhex('08001001'))
    receive(1, 8)
    send(1, 11, 0x8000, b'\x08\x03')
    receive(1, 0x8003)
    send(1, 11, 0x8001, bytes.fromhex('082a1000'))
    sample = bytes.fromhex('0000000165') + b'sink-test'
    send(1, 11, 0, bytes(8) + sample)
    assert receive(1, 0x8004) == bytes.fromhex('082a1001')
    send(0, 15, 15, b'\x08\x01')
    receive(0, 16)
    return sample


with tempfile.TemporaryDirectory() as temp, socket.socket() as listener:
    cert, key = (Path(temp) / name for name in ('cert.pem', 'key.pem'))
    subprocess.run([sys.argv[2], 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1',
                    '-subj', '/CN=localhost', '-addext', 'subjectAltName=DNS:localhost',
                    '-out', cert, '-keyout', key], check=True, stderr=subprocess.DEVNULL)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.maximum_version = ssl.TLSVersion.TLSv1_2
    context.verify_mode = ssl.CERT_REQUIRED
    context.load_cert_chain(cert, key)
    context.load_verify_locations(cert)
    listener.bind(('127.0.0.1', 0))
    listener.listen(1)
    listener.settimeout(5)
    command = [sys.argv[1], 'androidauto-tcp', str(listener.getsockname()[1]),
               cert, key, cert, 'localhost', '--state-dir', temp]
    if '--expect-no-framebuffer' in sys.argv[3:]:
        display = subprocess.run([*command, '--display'], stdout=subprocess.DEVNULL,
                                 stderr=subprocess.PIPE, timeout=5)
        assert display.returncode == 1 and b'could not open the framebuffer launcher' in display.stderr, display.stderr
    with subprocess.Popen(command, stdout=subprocess.PIPE) as app:
        try:
            stream, _ = listener.accept()
            with stream:
                contender = subprocess.run([sys.argv[1], '--lan', 'lo', '--headless', '--state-dir', temp],
                                           capture_output=True, timeout=5)
                assert contender.returncode == 1 and b'state lock in use' in contender.stderr
                stream.settimeout(5)
                expected = exercise(stream, context)
            output, _ = app.communicate(timeout=5)
            assert app.returncode == 0 and output == expected
        finally:
            if app.poll() is None:
                app.kill()
    with (Path(temp) / 'owner.lock').open('rb') as owner:
        fcntl.flock(owner, fcntl.LOCK_EX | fcntl.LOCK_NB)
        contender = subprocess.run(command, capture_output=True, timeout=5)
        assert contender.returncode == 1 and b'cannot acquire state directory' in contender.stderr
