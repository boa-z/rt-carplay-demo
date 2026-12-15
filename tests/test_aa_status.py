import json
import os
from pathlib import Path
import socket
import stat
import struct
import subprocess
import sys
import tempfile
import time


demo, cli, openssl = sys.argv[1:]


def read_status(path):
    return json.loads(subprocess.check_output([cli, path], timeout=2))


def test_receiver(root, path, enabled):
    cert, key = root / 'cert.pem', root / 'key.pem'
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0))
        listener.listen(1)
        listener.settimeout(4)
        command = [demo, 'androidauto-tcp', str(listener.getsockname()[1]), cert, key,
                   cert, 'localhost', '--state-dir', root]
        env = dict(os.environ, RTAA_STATUS_SOCKET=str(path))
        with subprocess.Popen(command, env=env, stdout=subprocess.PIPE) as app:
            try:
                stream, _ = listener.accept()
                with stream:
                    stream.settimeout(3)
                    assert stream.recv(10, socket.MSG_WAITALL) == bytes.fromhex('00030006000100010007')
                    if enabled:
                        for attempt in range(100):
                            if path.is_socket():
                                break
                            time.sleep(0.01)
                        assert stat.S_IMODE(path.stat().st_mode) == 0o600
                        status = read_status(path)
                        assert status['version'] == 1 and status['state'] == 1
                        assert status['configured_roles'] & 1 and status['open_roles'] == 0
                    stream.sendall(bytes.fromhex('000300080002000100070000'))
                    assert stream.recv(6, socket.MSG_WAITALL)[4:] == b'\x00\x03'
                    if enabled:
                        status = read_status(path)
                        assert status['state'] == 2 and status['protocol_minor'] == 7
                    else:
                        assert not path.is_socket()
                app.wait(timeout=3)
            finally:
                if app.poll() is None:
                    app.kill()
    assert not path.is_socket()


def test_client(path):
    packet = struct.pack('!4sHHIi4I6Q', b'AAST', 1, 80, 7, -9, 7, 63, 3, 1,
                         12, 2**50, 2, 3, 4, 5)
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as server:
        server.bind(str(path))
        server.listen(1)
        server.settimeout(2)
        for reply in (packet, packet[:5], packet + b'!', b'XXXX' + packet[4:],
                      packet[:5] + b'\x02' + packet[6:], packet[:7] + b'\x00' + packet[8:], None):
            with subprocess.Popen([cli, path], stdout=subprocess.PIPE, stderr=subprocess.PIPE) as client:
                peer, _ = server.accept()
                with peer:
                    if reply:
                        peer.sendall(reply)
                    output, errors = client.communicate(timeout=2)
                if reply == packet:
                    assert client.returncode == 0, errors
                    status = json.loads(output)
                    assert status['error'] == -9 and status['video_bytes'] == 2**50
                else:
                    assert client.returncode == 1 and not output and errors


with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    subprocess.run([openssl, 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1',
                    '-subj', '/CN=localhost', '-out', root / 'cert.pem', '-keyout', root / 'key.pem'],
                   check=True, stderr=subprocess.DEVNULL)
    path = root / 'status.sock'
    test_receiver(root, path, True)
    assert not path.exists()
    path.write_text('keep')
    test_receiver(root, path, False)
    assert path.read_text() == 'keep'
    public = root / 'public'
    public.mkdir()
    public.chmod(0o755)
    test_receiver(root, public / 'status.sock', False)
    test_client(root / 'mock.sock')
