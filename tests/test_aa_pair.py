import os
from pathlib import Path
import pty
import signal
import socket
import subprocess
import sys
import tempfile

import dbus
import dbus.service
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import GLib


uuid = '4de17a00-52cb-11e6-bdf4-0800200c9a66'
hfp = '0000111e-0000-1000-8000-00805f9b34fb'
device = dbus.ObjectPath('/org/bluez/hci0/dev_02_00_00_00_00_01')
original = dict(Powered=dbus.Boolean(False), Pairable=dbus.Boolean(False),
                Discoverable=dbus.Boolean(False), Alias='Original')


class Adapter(dbus.service.Object):
    state = original.copy()

    @dbus.service.method(dbus.PROPERTIES_IFACE, in_signature='s', out_signature='a{sv}')
    def GetAll(self, interface):
        assert interface == 'org.bluez.Adapter1'
        published = manager.profile and scenario != 'missing'
        services = [uuid, hfp] if scenario == 'listen' else [uuid]
        return dict(self.state, UUIDs=dbus.Array(services if published else [], signature='s'))

    @dbus.service.method(dbus.PROPERTIES_IFACE, in_signature='ssv', out_signature='')
    def Set(self, interface, key, value):
        assert interface == 'org.bluez.Adapter1' and key in original
        self.state[str(key)] = value
        if scenario == 'listen' and key == 'Discoverable' and manager.profile:
            if value and 'closed' not in manager.events:
                GLib.timeout_add(150, self.advance)
            elif not value:
                assert not self.state['Pairable'] and self.state['Powered']
                manager.events.append('closed')
                manager.agent.RequestConfirmation(device, dbus.UInt32(42), signature='ou',
                                                  reply_handler=loop.quit, error_handler=manager.closed)
            else:
                assert self.state['Pairable']
                manager.events.append('reopened')
                manager.profile.Release(reply_handler=lambda: None, error_handler=lambda error: loop.quit())
            return
        if key == 'Discoverable' and value:
            assert manager.profile and manager.agent and self.state['Pairable']
            GLib.idle_add(manager.challenge)

    def advance(self):
        assert (Path(directory) / 'ap/listening').exists()
        Path(env['TEST_AA_ADVANCE']).touch()
        return False


class Manager(dbus.service.Object):
    agent = profile = None
    events = []

    @dbus.service.method('org.bluez.AgentManager1', in_signature='os', out_signature='', sender_keyword='sender')
    def RegisterAgent(self, path, capability, sender=None):
        assert capability == 'DisplayYesNo'
        self.agent = dbus.Interface(bus.get_object(sender, path, introspect=False), 'org.bluez.Agent1')

    @dbus.service.method('org.bluez.AgentManager1', in_signature='o', out_signature='')
    def RequestDefaultAgent(self, path):
        assert self.agent
        self.events.append('default')

    @dbus.service.method('org.bluez.AgentManager1', in_signature='o', out_signature='')
    def UnregisterAgent(self, path):
        self.agent = None

    @dbus.service.method('org.bluez.ProfileManager1', in_signature='osa{sv}', out_signature='', sender_keyword='sender')
    def RegisterProfile(self, path, service, options, sender=None):
        assert service == uuid and adapter.state['Powered'] and adapter.state['Alias'] == 'Luban-AA'
        self.profile = dbus.Interface(bus.get_object(sender, path, introspect=False), 'org.bluez.Profile1')
        self.events.append('registered')

    @dbus.service.method('org.bluez.ProfileManager1', in_signature='o', out_signature='')
    def UnregisterProfile(self, path):
        self.profile = None

    def challenge(self):
        message = dbus.lowlevel.SignalMessage(device, dbus.PROPERTIES_IFACE, 'PropertiesChanged')
        message.append('org.bluez.Device1', {'Connected': dbus.Boolean(True)}, [], signature='sa{sv}as')
        bus.send_message(message)
        self.agent.RequestConfirmation(device, dbus.UInt32(123), signature='ou',
                                       reply_handler=self.confirmed, error_handler=self.declined)

    def closed(self, error):
        assert error.get_dbus_name() == 'org.bluez.Error.Rejected'
        self.agent.AuthorizeService(device, hfp, signature='os', reply_handler=self.reopen, error_handler=self.declined)

    def reopen(self):
        self.events.append('hfp')
        (Path(directory) / 'ap/discover').touch()

    def confirmed(self):
        self.events.append('confirmed')
        self.agent.AuthorizeService(device, uuid, signature='os', reply_handler=loop.quit, error_handler=self.declined)

    def declined(self, error):
        assert error.get_dbus_name() == 'org.bluez.Error.Rejected'
        self.events.append('declined')
        if scenario != 'interrupt':
            self.profile.Release(reply_handler=lambda: None, error_handler=lambda error: loop.quit())


def monitor():
    if app.poll() is not None:
        loop.quit()
        return False
    return True


def terminal(source, condition):
    logs.extend(os.read(source, 4096))
    if scenario == 'listen':
        for request in Path(directory).glob('ap/pair-*.pending'):
            assert 'authorize HFP Hands-Free' in request.read_text()
            request.rename(str(request) + '.yes')
    if scenario == 'serial' and b'S95androidauto pair' in logs:
        for request in Path(directory).glob('pair-*.pending'):
            prompt = request.read_text()
            assert '02_00_00_00_00_01' in prompt
            if '000123' in prompt:
                request.rename(str(request) + '.yes')
            else:
                assert 'authorize Android Auto' in prompt
                request.rename(str(request) + '.no')
    if logs.endswith(b'(yes/no, 20s): '):
        if scenario == 'interrupt':
            app.send_signal(signal.SIGINT)
        else:
            os.write(source, b'yes\n' if b'authorize Android Auto' not in logs else b'no\n')
    return True


DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()
name = dbus.service.BusName('org.bluez', bus)
adapter = Adapter(name, '/org/bluez/hci0')
manager = Manager(name, '/org/bluez')
loop = GLib.MainLoop()
with socket.socket() as probe:
    probe.bind(('127.0.0.1', 0))
    port = probe.getsockname()[1]
env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=os.environ['DBUS_SESSION_BUS_ADDRESS'], TEST_AA_PORT=str(port))
with tempfile.TemporaryDirectory() as directory:
    args = [sys.argv[1], 'androidauto-wireless', 'test', '--bootstrap-only', '--pair', '--channel', '6', '--state-dir', directory]
    assert subprocess.run(args, stdin=subprocess.DEVNULL, env=env).returncode == 2
    for scenario in ('confirm', 'interrupt', 'missing', 'serial', 'listen'):
        if scenario == 'listen':
            args += ['--listen', '--hfp']
            (Path(directory) / 'ap').mkdir()
            env['TEST_AA_PAIR_DIR'] = directory + '/ap'
            env['TEST_AA_ADVANCE'] = directory + '/advance'
        if scenario == 'serial':
            env['TEST_AA_PAIR_DIR'] = directory
        manager.events.clear()
        logs = bytearray()
        master, slave = pty.openpty()
        with subprocess.Popen(args, env=env, stdin=slave, stderr=slave, stdout=subprocess.DEVNULL) as app:
            watch = GLib.io_add_watch(master, GLib.IO_IN, terminal)
            timer = GLib.timeout_add_seconds(6, loop.quit)
            GLib.timeout_add(30, monitor)
            try:
                loop.run()
                assert app.poll() == 1, logs
                assert adapter.state == original and not manager.profile and not manager.agent, logs
                expected = ['default', 'registered']
                if scenario == 'listen':
                    expected += ['closed', 'hfp', 'reopened']
                    assert b'HFP HF UUID 111e verified' in logs and b'RFCOMM timeout' not in logs, logs
                    assert not (Path(directory) / 'ap').exists()
                elif scenario == 'interrupt':
                    expected.append('declined')
                elif scenario == 'serial':
                    expected += ['confirmed', 'declined']
                    assert b'confirmed (serial)' in logs and b'declined (serial)' in logs, logs
                    assert b'000123' not in logs and not list(Path(directory).glob('pair-*'))
                elif scenario == 'confirm':
                    expected += ['confirmed', 'declined']
                    assert b'AA BlueZ device Connected=yes' in logs, logs
                    assert b'passkey 000123' in logs and b'authorize Android Auto' in logs, logs
                else:
                    assert b'UUID missing' in logs, logs
                assert manager.events == expected, logs
            finally:
                if app.poll() is None:
                    app.kill()
                GLib.source_remove(timer)
                GLib.source_remove(watch)
                os.close(master)
                os.close(slave)
