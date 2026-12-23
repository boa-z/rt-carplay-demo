import json
import select
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from test_androidauto_tcp import exercise, tls_peer


VIDEO = 1 << 0
INPUT = 1 << 5
SENSOR = 1 << 6
MEDIA_INFO = 1 << 7
PHONE = 1 << 9


def run_sessions(listener, context, process, ctl, path):
    def command(*args):
        assert process.poll() is None, f'daemon exited with {process.returncode}'
        result = subprocess.run([ctl, '--socket', path, *args], stdin=subprocess.DEVNULL,
                                capture_output=True, text=True, timeout=4)
        assert result.returncode == 0, (args, result.returncode, result.stderr)
        return result.stdout

    def wait_status(**expected):
        deadline = time.monotonic() + 4
        while True:
            state = json.loads(command('status'))
            if all(state[key] == value for key, value in expected.items()):
                return state
            assert time.monotonic() < deadline, (expected, state)
            time.sleep(0.05)

    def session(number, previous):
        def on_video(send, receive, sample):
            for channel in (2, 3):
                send(channel, 15, 7, bytes((8, 0, 16, channel)))
                assert receive(channel, 8) == b'\x08\x00'
            title = f'Track "{number}"'.encode()
            send(2, 11, 0x8003, bytes((10, len(title))) + title)
            send(3, 11, 0x8001, bytes((16, number)))
            state = wait_status(phase_name='projecting', transport_name='loopback', policy_name='auto',
                                protocol_minor=7, title=title.decode(), signal=number, focused=1)
            assert state['generation'] > previous, state
            assert state['version'] == 3 and state['stream_generation'] == 1 and 'hmi' not in state, state
            assert state['capabilities'] & 0x1c0 == 0x1c0, state
            roles = VIDEO | SENSOR | MEDIA_INFO | PHONE
            assert state['open_roles'] == roles, state
            assert state['configured_roles'] == roles | (INPUT if number == 3 else 0), state
            assert state['streaming_roles'] == VIDEO and state['video_bytes'] == len(sample), state
            assert state['audio_bytes'] == state['microphone_bytes'] == 0, state
            if number == 1:
                command('keyframe')
                assert receive(1, 0x8008) == bytes.fromhex('08021001')
                assert receive(1, 0x8008) == bytes.fromhex('08011001')
                send(1, 11, 0x8002)
                wait_status(phase_name='negotiating', streaming_roles=0)
                send(1, 11, 0x8001, bytes.fromhex('082b1000'))
                wait_status(phase_name='projecting', generation=state['generation'], stream_generation=2)
            elif number == 2:
                command('disconnect')
                assert receive(0, 15) == b'\x08\x01'
                send(0, 11, 16)
            else:
                assert state['contacts'] == 2
                send(4, 15, 7, bytes.fromhex('08001004'))
                assert receive(4, 8) == b'\x08\x00'
                send(4, 11, 0x8002, bytes.fromhex('0a0404808004'))
                assert receive(4, 0x8003) == b'\x08\x00'
                command('touch', '0', '1', '30', '40')
                assert receive(4, 0x8001).endswith(bytes.fromhex('081e1028180110001800'))
                assert receive(4, 0x8001).endswith(bytes.fromhex('081e1028180110001801'))
                command('key', '4', '1')
                assert bytes.fromhex('080410011800') in receive(4, 0x8001)
                assert bytes.fromhex('080410001800') in receive(4, 0x8001)
                command('rotary', '2')
                assert receive(4, 0x8001).endswith(bytes.fromhex('088080041002'))
                command('release')
                send(0, 15, 15, b'\x08\x01')
                receive(0, 16)
            return state['generation']

        stream, _ = listener.accept()
        with stream:
            stream.settimeout(5)
            return exercise(stream, context, None, None, False, on_video=on_video)

    first = session(1, 0)
    second = session(2, first)
    wait_status(phase_name='paused', policy_name='disabled', transport_name='idle',
                open_roles=0, streaming_roles=0, title='', signal=0, video_bytes=0)
    assert not select.select([listener], [], [], 1.25)[0], 'automatic reconnect while paused'
    wait_status(phase_name='paused', policy_name='disabled')
    command('display', '800', '480', '30', '2')
    command('connect', 'auto')
    session(3, second)


def main(daemon, ctl, openssl):
    with tempfile.TemporaryDirectory() as temp, socket.socket() as listener:
        context, cert, key = tls_peer(temp, openssl)
        path = Path(temp) / 'control.sock'
        listener.bind(('127.0.0.1', 0))
        listener.listen(1)
        listener.settimeout(6)
        args = [daemon, '--socket', path, '--loopback', str(listener.getsockname()[1]),
                '--cert', cert, '--key', key, '--ca', cert, '--hostname', 'localhost',
                '--capture', 'off', '--playback', 'off', '--keycode', '4', '--keycode', '65536']
        with subprocess.Popen(args, stdin=subprocess.DEVNULL) as process:
            try:
                run_sessions(listener, context, process, ctl, path)
            finally:
                if process.poll() is None:
                    process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    raise
            assert process.returncode == 0, process.returncode


if __name__ == '__main__':
    main(*sys.argv[1:])
