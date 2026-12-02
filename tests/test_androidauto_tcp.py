import fcntl
import os
import select
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def exercise(stream, context, audio, capture, status_first):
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
    assert receive(0, 19) == (b'\x08\x01' if audio else b'\x08\x03')
    def setup_playback(channel):
        send(channel, 15, 7, bytes((8, 0, 16, channel)))
        receive(channel, 8)
        send(channel, 11, 0x8000, b'\x08\x01')
        receive(channel, 0x8003)

    if capture:
        send(8, 15, 7, bytes((8, 0, 16, 8)))
        receive(8, 8)
        if status_first:
            send(8, 11, 0x8005, bytes((8, 1, 24, 1)))
            assert receive(8, 0x8006) == bytes((8, 1))
        for session in (1, 2):
            send(8, 11, 0x8005, bytes((8, 1, 32, 1)))
            reply = bytes((8, 0, 16, session)) if status_first else bytes((8, session, 16, 0))
            assert receive(8, 0x8006) == reply
            if status_first:
                assert receive(8, 0x8001) == bytes((8, session, 16, 0))
            first = receive(8, 0)
            assert len(first) == 648 and int.from_bytes(first[:8], 'big') > 0
            assert not select.select([stream], [], [], 0.06)[0]
            if audio and session == 1:
                setup_playback(5)
                send(5, 11, 0x8001, bytes((8, 5, 16, 0)))
                send(5, 11, 0, bytes(8 + 1920))
                assert receive(5, 0x8004) == bytes((8, 5, 16, 1))
                send(5, 11, 0x8002)
            send(8, 11, 0x8004, bytes((8, session, 16, 1)))
            second = receive(8, 0)
            assert len(second) == 648 and second[:8] >= first[:8]
            if session == 1:
                assert first[8:] == capture[:640] and second[8:] == capture[640:1280]
            send(8, 11, 0x8005, bytes((8, 0)))
            assert receive(8, 0x8006) == reply
            assert not select.select([stream], [], [], 0.06)[0]
    if audio:
        for request in (2, 3):
            send(0, 11, 18, bytes((8, request)))
            assert receive(0, 19) == b'\x08\x02'
        for channel in (5, 6, 7):
            if channel != 5 or not capture:
                setup_playback(channel)
            send(channel, 11, 0x8001, bytes((8, channel, 16, 0)))
            pcm = struct.pack('<h', channel * 256) * 2048 + struct.pack('<h', channel * 256 + 1) * 1024
            send(channel, 11, 0, bytes(8) + pcm)
            assert receive(channel, 0x8004) == bytes((8, channel, 16, 1))
            send(channel, 11, 0, bytes(8 + 12288))
            assert receive(channel, 0x8004) == bytes((8, channel, 16, 1))
            deadline = time.monotonic() + 3
            tail = struct.pack('<h', channel * 256 + 1) * 32
            while not audio.exists() or tail not in audio.read_bytes():
                assert time.monotonic() < deadline, f'PCM tail missing on channel {channel}'
                time.sleep(0.01)
            send(channel, 11, 0x8002)
        send(0, 11, 18, b'\x08\x04')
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
    audio = '--test-playback' in sys.argv[3:]
    mic = '--test-capture' in sys.argv[3:]
    status_first = '--mic-status-first' in sys.argv[3:]
    samples = None
    environment = os.environ.copy()
    if audio or mic:
        recording = Path(temp) / 'mixed.raw'
        alsa = Path(temp) / 'asound.conf'
        source = Path(temp) / 'input.raw'
        alsa.write_text(f'pcm.test {{ type file slave.pcm {{ type null }} file "{recording}" format "raw" }}\n'
                        f'pcm.mic {{ type file slave.pcm {{ type null }} file "/dev/null" infile "{source}" format "raw" }}\n')
        environment['ALSA_CONFIG_PATH'] = str(alsa)
    if mic:
        samples = b''.join(struct.pack('<h', index + 1) * 320 for index in range(64))
        source.write_bytes(samples)
        unavailable = subprocess.run([*command, '--capture', 'missing'], capture_output=True, env=environment, timeout=5)
        assert unavailable.returncode == 1 and b'could not open capture device' in unavailable.stderr
        command += ['--capture', 'mic']
        if status_first:
            command += ['--mic-status-first']
    if audio:
        unavailable = subprocess.run([*command, '--playback', 'missing'], capture_output=True, env=environment, timeout=5)
        assert unavailable.returncode == 1 and b'ALSA playback unavailable' in unavailable.stderr
        command += ['--playback', 'test']
    with subprocess.Popen(command, stdout=subprocess.PIPE, env=environment) as app:
        try:
            stream, _ = listener.accept()
            with stream:
                contender = subprocess.run([sys.argv[1], '--lan', 'lo', '--headless', '--state-dir', temp],
                                           capture_output=True, timeout=5)
                assert contender.returncode == 1 and b'state lock in use' in contender.stderr
                stream.settimeout(5)
                expected = exercise(stream, context, recording if audio else None, samples, status_first)
            output, _ = app.communicate(timeout=5)
            assert app.returncode == 0 and output == expected
            if audio:
                rendered = recording.read_bytes()
                for channel in (5, 6, 7):
                    assert struct.pack('<h', channel * 256) * 32 in rendered, channel
        finally:
            if app.poll() is None:
                app.kill()
    with (Path(temp) / 'owner.lock').open('rb') as owner:
        fcntl.flock(owner, fcntl.LOCK_EX | fcntl.LOCK_NB)
        contender = subprocess.run(command, capture_output=True, timeout=5)
        assert contender.returncode == 1 and b'cannot acquire state directory' in contender.stderr
