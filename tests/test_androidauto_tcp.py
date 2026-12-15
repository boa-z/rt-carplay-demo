import errno
import fcntl
import os
import select
import shutil
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def exercise(stream, context, audio, capture, status_first, frame=None, discovery_only=False, stop=None,
             on_video=None):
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
        if channel == 0:
            assert flags == (3 if expected_message in (1, 3, 4) else 11)
        else:
            assert flags == (15 if expected_message == 8 else 11)
        data = exact(length)
        if flags & 8:
            assert data[:3] == bytes.fromhex('170303')
            assert int.from_bytes(data[3:5], 'big') == length - 5
            incoming.write(data)
            data = tls.read()
            assert length == len(data) + 29
        assert int.from_bytes(data[:2], 'big') == expected_message
        return data[2:]

    def send(channel, flags, message, body=b''):
        data = struct.pack('>H', message) + body
        if flags & 8:
            tls.write(data)
            data = outgoing.read()
        stream.sendall(struct.pack('>BBH', channel, flags, len(data)) + data)

    assert receive(0, 1) == bytes.fromhex('00010007')
    send(0, 3, 2, bytes.fromhex('000100070000'))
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
    send(0, 11, 5, b'\x22\x0bprivate-dev')
    discovery = receive(0, 6)
    assert b'Linux Projection' in discovery
    assert bytes.fromhex('080110021800200028a0015003') in discovery
    assert bytes.fromhex('080912080a02080a0a02080d') in discovery
    assert bytes.fromhex('500330003800') in discovery
    assert bytes.fromhex('68007210') + b'Linux Projection' in discovery
    if stop:
        stop()
        assert receive(0, 15) == b'\x08\x01'
        send(0, 11, 16)
        return discovery
    if discovery_only:
        return discovery
    if '--compare' in sys.argv:
        send(0, 11, 18, b'\x08\x04')
        assert receive(0, 19) == b'\x08\x03'
        assert not select.select([stream], [], [], 2.2)[0], 'ping before ChannelOpen'
    send(0, 11, 11, bytes.fromhex('08ac02'))
    assert receive(0, 12) == bytes.fromhex('08ac02')
    send(9, 15, 7, bytes.fromhex('08001009'))
    assert receive(9, 8) == bytes.fromhex('0800')
    for sensor, event in ((13, '6a02081b'), (10, '52020800')):
        send(9, 11, 0x8001, bytes((8, sensor, 16, 0)))
        assert receive(9, 0x8002) == bytes.fromhex('0800')
        assert receive(9, 0x8003) == bytes.fromhex(event)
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
    assert receive(1, 0x8003) in (bytes.fromhex('080210011800'), bytes.fromhex('080210011a0100'))
    assert receive(1, 0x8008) == bytes.fromhex('08011001')
    send(1, 11, 0x8007, bytes.fromhex('1001'))
    assert receive(1, 0x8008) == bytes.fromhex('08011000')
    send(1, 11, 0x8001, bytes.fromhex('082a1000'))
    sample = frame or bytes.fromhex('0000000165') + b'sink-test'
    send(1, 11, 0, bytes(8) + sample)
    assert receive(1, 0x8004) == bytes.fromhex('082a1001')
    if on_video:
        return on_video(send, receive, sample)
    send(0, 15, 15, b'\x08\x01')
    receive(0, 16)
    return sample, discovery


def compare_transports(command, context, reference):
    ffmpeg = shutil.which('ffmpeg')
    frame = None
    if ffmpeg:
        frame = subprocess.check_output([ffmpeg, '-v', 'error', '-f', 'lavfi', '-i', 'color=black:s=800x480:r=30',
                                         '-frames:v', '1', '-c:v', 'libx264', '-profile:v', 'baseline', '-f', 'h264', '-'])
    with socket.socket() as probe:
        probe.bind(('127.0.0.1', 0))
        port = probe.getsockname()[1]
    for mode in ('usb', 'reject', 'drop', 'wireless', 'reconnect'):
        peer, adapter = socket.socketpair()
        with peer, adapter:
            args = [command[0], 'androidauto-usb' if mode == 'usb' else 'androidauto-wireless', 'test', *command[3:]]
            env = dict(os.environ, TEST_AA_PEER=str(adapter.fileno()), TEST_AA_PORT=str(port))
            with subprocess.Popen(args, pass_fds=[adapter.fileno()], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as app:
                adapter.close()
                peer.settimeout(5)
                if mode == 'usb':
                    expected, received = exercise(peer, context, None, None, False, frame)
                else:
                    def wpp(message):
                        length, actual = struct.unpack('>HH', peer.recv(4, socket.MSG_WAITALL))
                        assert actual == message
                        return peer.recv(length, socket.MSG_WAITALL)

                    assert wpp(4) == bytes.fromhex('0806100020bc28')
                    if mode == 'reject':
                        peer.sendall(bytes.fromhex('00060005080610002001'))
                    elif mode == 'drop':
                        peer.close()
                    if mode in ('reject', 'drop'):
                        output, logs = app.communicate(timeout=5)
                        assert app.returncode == 1 and not output and b'credentials transmitted' not in logs
                        continue
                    peer.sendall(bytes.fromhex('00060005080610002000'))
                    assert b'192.0.2.1' in wpp(1)
                    peer.sendall(bytes.fromhex('00000002'))
                    credentials = wpp(3)
                    assert b'Synthetic' in credentials and b'fixture-only' in credentials
                    if mode == 'wireless':
                        peer.close()
                    with socket.create_connection(('127.0.0.1', port), timeout=5) as stream:
                        expected, received = exercise(stream, context, None, None, False, frame)
                output, logs = app.communicate(timeout=5)
                assert app.returncode == 0 and output == expected and received == reference, logs
                assert b'AA first H.264 payload' in logs and b'fixture-only' not in logs
                if frame:
                    raw = subprocess.check_output([ffmpeg, '-v', 'error', '-f', 'h264', '-i', '-', '-f', 'rawvideo',
                                                   '-pix_fmt', 'yuv420p', '-'], input=output)
                    assert len(raw) == 800 * 480 * 3 // 2
    print('Transport discovery parity, WPP reconnect and H.264 delivery passed. Decode:', 'PASS' if frame else 'NOT_RUN')


def tls_peer(temp, openssl):
    cert, key = (Path(temp) / name for name in ('cert.pem', 'key.pem'))
    subprocess.run([openssl, 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1',
                    '-subj', '/CN=localhost', '-addext', 'subjectAltName=DNS:localhost',
                    '-out', cert, '-keyout', key], check=True, stderr=subprocess.DEVNULL)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.maximum_version = ssl.TLSVersion.TLSv1_2
    context.set_ciphers('ECDHE-RSA-AES128-GCM-SHA256')
    context.verify_mode = ssl.CERT_REQUIRED
    context.load_cert_chain(cert, key)
    context.load_verify_locations(cert)
    return context, cert, key


def main(temp, listener):
    context, cert, key = tls_peer(temp, sys.argv[2])
    listener.bind(('127.0.0.1', 0))
    listener.listen(1)
    listener.settimeout(5)
    command = [sys.argv[1], 'androidauto-tcp', str(listener.getsockname()[1]),
               cert, key, cert, 'localhost', '--state-dir', temp]
    expired = Path(temp) / 'expired.pem'
    subprocess.run([sys.argv[2], 'x509', '-in', cert, '-signkey', key, '-days', '0',
                    '-out', expired], check=True)
    time.sleep(1.1)
    expired_context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    expired_context.maximum_version = ssl.TLSVersion.TLSv1_2
    expired_context.load_cert_chain(expired, key)
    expired_command = command.copy()
    expired_command[5] = expired
    with subprocess.Popen(expired_command, stderr=subprocess.PIPE) as app:
        try:
            stream, _ = listener.accept()
            with stream:
                stream.settimeout(5)
                try:
                    exercise(stream, expired_context, None, None, False)
                except EOFError:
                    pass
            _, diagnostics = app.communicate(timeout=5)
            assert app.returncode == 1 and b'chain validity: expired system_utc=' in diagnostics, diagnostics
        finally:
            if app.poll() is None:
                app.kill()
    if '--expect-no-framebuffer' in sys.argv[3:]:
        display = subprocess.run([*command, '--display'], stdout=subprocess.DEVNULL,
                                 stderr=subprocess.PIPE, timeout=5)
        assert display.returncode == 1 and b'could not open the framebuffer launcher' in display.stderr, display.stderr
    audio = '--test-playback' in sys.argv[3:]
    mic = '--test-capture' in sys.argv[3:]
    status_first = '--mic-status-first' in sys.argv[3:]
    metadata = '--compare' in sys.argv or (audio and mic)
    if metadata:
        command.append('--discovery-info')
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
        if not status_first:
            with subprocess.Popen([*command, '--capture', 'auto'], stderr=subprocess.PIPE, env=environment) as probe:
                try:
                    stream, _ = listener.accept()
                    with stream:
                        stream.settimeout(5)
                        result = exercise(stream, context, None, None, False, stop=probe.terminate)
                    _, logs = probe.communicate(timeout=5)
                    assert bytes.fromhex('08082a0b0801120708807d10101801') not in result
                    assert b'omitting microphone service' in logs and b'local shutdown acknowledged=1' in logs, logs
                finally:
                    if probe.poll() is None:
                        probe.kill()
            with alsa.open('a') as config:
                config.write('pcm.default pcm.mic\n')
        command += ['--capture', 'mic' if status_first else 'auto']
        if status_first:
            command += ['--mic-status-first']
    if audio:
        unavailable = subprocess.run([*command, '--playback', 'missing'], capture_output=True, env=environment, timeout=5)
        assert unavailable.returncode == 1 and b'ALSA playback unavailable' in unavailable.stderr
        command += ['--playback', 'test']
    environment['AA_TRACE'] = '1'
    with tempfile.TemporaryFile() as trace, subprocess.Popen(command, stdout=subprocess.PIPE, stderr=trace, env=environment) as app:
        try:
            stream, _ = listener.accept()
            with stream:
                if '--compare' not in sys.argv:
                    contender = subprocess.run([sys.argv[1], '--lan', 'lo', '--headless', '--state-dir', temp],
                                               capture_output=True, timeout=5)
                    assert contender.returncode == 1 and b'state lock in use' in contender.stderr
                stream.settimeout(5)
                expected, discovery = exercise(stream, context, recording if audio else None, samples, status_first)
            output, _ = app.communicate(timeout=5)
            trace.seek(0)
            diagnostics = trace.read()
            profile = ('compat' if mic else 'identity') if metadata else ('mic' if mic else 'baseline')
            assert f'AA discovery profile={profile}'.encode() in diagnostics
            assert discovery.count(b'Luban-Lab-01') == (2 if metadata else 0)
            assert (bytes.fromhex('08082a0b0801120708807d10101801') in discovery) == mic
            assert b'AA SDP hex=' + discovery.hex().encode() + b'\n' in diagnostics
            assert b'AA AAP IN state=3 channel=0 flags=0x0b' in diagnostics
            assert all(b' epoch_ms=' in line for line in diagnostics.splitlines() if line.startswith(b'AA AAP IN '))
            assert b'id=0x000c PingResponse tls=17/0303/29 f1=300' in diagnostics
            assert b'private-dev' not in diagnostics and b'sink-test' not in diagnostics
            assert b'partial-record' not in diagnostics
            if os.environ.get('AA_TEST_TRACE'):
                Path(os.environ['AA_TEST_TRACE']).write_bytes(diagnostics)
            assert b'AA ChannelOpen id=9 role=sensor accepted' in diagnostics, diagnostics
            assert b'AA ChannelOpen id=1 role=video accepted' in diagnostics, diagnostics
            assert b'AA video Start H.264' in diagnostics, diagnostics
            assert app.returncode == 0 and output == expected
            if audio:
                rendered = recording.read_bytes()
                for channel in (5, 6, 7):
                    assert struct.pack('<h', channel * 256) * 32 in rendered, channel
        finally:
            if app.poll() is None:
                app.kill()
    if '--compare' in sys.argv:
        compare_transports(command, context, discovery)
        for reset in (False, True):
            with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                  env=dict(os.environ, AA_TRACE='0')) as app:
                stream, _ = listener.accept()
                with stream:
                    stream.settimeout(5)
                    assert exercise(stream, context, None, None, False, discovery_only=True) == discovery
                    if reset:
                        stream.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack('ii', 1, 0))
                _, logs = app.communicate(timeout=5)
                assert app.returncode == 1 and b'before first successful ChannelOpen' in logs, logs
                assert b'AA TLS complete=1' in logs and b'AA TLS subject=' not in logs
                assert b'AA AAP IN ' not in logs and b'AA SDP hex=' not in logs
                reason = f'recv errno={errno.ECONNRESET} '.encode() if reset else b'recv-eof errno=0 '
                assert b'AA TCP failure op=' + reason in logs and b'revents=0x' in logs, logs
    with (Path(temp) / 'owner.lock').open('rb') as owner:
        fcntl.flock(owner, fcntl.LOCK_EX | fcntl.LOCK_NB)
        contender = subprocess.run(command, capture_output=True, timeout=5)
        assert contender.returncode == 1 and b'cannot acquire state directory' in contender.stderr


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as temp, socket.socket() as listener:
        main(temp, listener)
