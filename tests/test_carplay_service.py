import pathlib
import socket
import subprocess
import sys
import tempfile
import time


def open_control(path, process):
    with_timeout = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    with_timeout.settimeout(2)
    for _ in range(200):
        assert process.poll() is None
        try:
            with_timeout.connect(str(path))
            return with_timeout
        except (FileNotFoundError, ConnectionRefusedError):
            time.sleep(0.01)
    with_timeout.close()
    raise AssertionError('service control socket did not start')


def request(client, command):
    client.sendall(command.encode())
    return client.recv(2048).decode()


def check_cli(directory, *args, expected=0):
    cli = pathlib.Path(sys.argv[1]).with_name('carplayctl')
    result = subprocess.run([cli, '--state-dir', directory, *args], capture_output=True, text=True, timeout=3)
    assert result.returncode == expected, result
    return result.stdout.strip()


def state(message):
    fields = message.splitlines()[0].split()
    assert fields[:2] == ['STATE', '1']
    assert len(fields) == 16
    return tuple(map(int, fields[2:]))


def wait_for_state(client, predicate):
    deadline = time.monotonic() + 2
    while time.monotonic() < deadline:
        snapshot = state(client.recv(2048).decode())
        if predicate(snapshot):
            return snapshot
    raise AssertionError('expected CarPlay state was not published')


with tempfile.TemporaryDirectory(prefix='carplay-ipc-') as directory:
    path = pathlib.Path(directory)
    app = [sys.argv[1], '--headless', '--lan', 'lo', '--state-dir', directory]
    with (path / 'log').open('w+') as log, subprocess.Popen(app, stderr=log) as process:
        try:
            control_path = path / 'control.sock'
            with open_control(control_path, process) as observer:
                assert request(observer, 'VERSION') == 'VERSION 2 STATE 1 CPV1'
                assert request(observer, 'CAPS') == 'CAPS 2 399'
                assert request(observer, 'DISPLAY 800 480 60 1') == 'ERR -7'
                assert check_cli(path, 'version') == 'VERSION 2 STATE 1 CPV1'
                assert check_cli(path, 'caps') == 'CAPS 2 399'
                assert 'display=1024x600@30' in check_cli(path, 'status')
                check_cli(path, 'release')
                check_cli(path, 'volume', '101', expected=2)
                check_cli(path, 'confirm', '0', 'yes', expected=2)
                with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as video:
                    video.settimeout(2)
                    video.connect(str(path / 'video.sock'))
                    assert video.recv(1) == b''
                assert request(observer, 'WATCH') == 'OK 0'
                snapshot = wait_for_state(observer, lambda snapshot: snapshot[0] & 1)
                assert snapshot[7:10] == (1024, 600, 30)
                assert request(observer, 'UI 1') == 'OK 0'
                check_cli(path, 'release', expected=1)
                assert 'session=' in check_cli(path, 'status')
                generation = f'{snapshot[3]} {snapshot[2]}'
                assert request(observer, f'RELEASE {generation}') == 'OK 0'
                assert request(observer, f'RELEASE {snapshot[3]} {snapshot[2] + 1}') == 'ERR -7'
                assert request(observer, f'KEYFRAME {snapshot[3]}') == 'ERR -2'
                assert request(observer, f'PROJECTION {snapshot[3]} 0') == 'ERR -2'
                assert request(observer, f'APPEARANCE {snapshot[3]} 0 0 0') == 'ERR -2'
                assert request(observer, f'TOUCH {snapshot[3]} 1 1 1 0 0 0') == 'ERR -2'
                with open_control(control_path, process) as client:
                    assert request(client, 'UI 1').startswith('ERR ')
                    assert request(client, 'DISPLAY 800 480 60 1').startswith('ERR ')
                    assert request(client, 'STATUS').startswith('STATE 1 ')
                    for verb in ('UI 0', 'PAIR', 'VOLUME 20', 'MUTE 0', f'RELEASE {generation}',
                                 f'PROJECTION {generation} 1', f'APPEARANCE {generation} 0 0 0',
                                 f'TOUCH {generation} 0 0 0 0 0 0', f'KEYFRAME {generation}'):
                        assert request(client, verb) == 'ERR -7', verb

                assert request(observer, 'DISPLAY 800 480 60 1') == 'OK 0'
                updated = wait_for_state(observer, lambda status: status[0] & 1 and
                                         status[7:10] == (800, 480, 60) and status[3] != snapshot[3])

            with open_control(control_path, process) as replacement:
                reply = request(replacement, 'UI 1')
                assert reply == 'OK 0', reply
                assert request(replacement, 'DISPLAY 800 480 60 1') == 'OK 0'
                assert state(request(replacement, 'STATUS'))[3] == updated[3]
                assert request(replacement, f'RELEASE {generation}') == 'ERR -7'
                assert request(replacement, f'RELEASE {updated[3]} {updated[2]}') == 'OK 0'
                assert request(replacement, 'TOUCH 0 1 1 1 0 0 0').startswith('ERR ')
                assert request(replacement, 'DISPLAY 18446744073709551616 480 60 1').startswith('ERR ')

                with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as video:
                    video.settimeout(2)
                    video.connect(str(path / 'video.sock'))
                    assert request(replacement, 'UI 0') == 'OK 0'
                    assert video.recv(1) == b''
                check_cli(path, 'release')
            assert subprocess.run(app, timeout=3, stderr=subprocess.DEVNULL).returncode == 1
        except BaseException:
            log.seek(0)
            print(log.read(), file=sys.stderr)
            raise
        finally:
            process.terminate()
            assert process.wait(timeout=4) == 0
    assert not (path / 'control.sock').exists()
    assert not (path / 'video.sock').exists()
