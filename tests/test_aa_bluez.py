import os
import socket
import subprocess
import sys
import tempfile

import dbus
import dbus.service
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import GLib


class Manager(dbus.service.Object):
    registered = rejected = removed = False

    @dbus.service.method('org.bluez.ProfileManager1', in_signature='osa{sv}', out_signature='', sender_keyword='sender')
    def RegisterProfile(self, path, uuid, options, sender=None):
        assert uuid == '4de17a00-52cb-11e6-bdf4-0800200c9a66'
        assert options['Role'] == 'server' and options['Channel'] == 9
        assert options['RequireAuthentication'] and options['RequireAuthorization']
        self.registered = True
        self.path = path
        self.profile = dbus.Interface(bus.get_object(sender, path, introspect=False), 'org.bluez.Profile1')
        GLib.idle_add(self.attempt)

    def attempt(self):
        self.profile.NewConnection(dbus.ObjectPath('/org/bluez/hci0/dev_test'), dbus.types.UnixFd(adapter.fileno()),
                                   dbus.Dictionary(signature='sv'), signature='oha{sv}',
                                   reply_handler=loop.quit, error_handler=self.reject)

    def reject(self, error):
        self.rejected = error.get_dbus_name() == 'org.bluez.Error.Rejected'
        self.profile.Release(reply_handler=lambda: None, error_handler=lambda error: loop.quit())

    @dbus.service.method('org.bluez.ProfileManager1', in_signature='o', out_signature='')
    def UnregisterProfile(self, path):
        self.removed = path == self.path
        loop.quit()


DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()
name = dbus.service.BusName('org.bluez', bus)
manager = Manager(name, '/org/bluez')
loop = GLib.MainLoop()
GLib.timeout_add_seconds(6, loop.quit)
with socket.socket() as probe:
    probe.bind(('127.0.0.1', 0))
    port = probe.getsockname()[1]
env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=os.environ['DBUS_SESSION_BUS_ADDRESS'], TEST_AA_PORT=str(port))
peer, adapter = socket.socketpair()
with peer, adapter, tempfile.TemporaryDirectory() as directory:
    args = [sys.argv[1], 'androidauto-wireless', 'test', '--bootstrap-only', '--channel', '6', '--state-dir', directory]
    with subprocess.Popen(args, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as app:
        try:
            loop.run()
            if not manager.removed:
                app.terminate()
            output, logs = app.communicate(timeout=3)
            assert manager.registered and manager.rejected and manager.removed, logs
            assert app.returncode == 1 and not output and b'AA WPP' not in logs, logs
            adapter.close()
            peer.settimeout(1)
            assert peer.recv(1) == b''
        finally:
            if app.poll() is None:
                app.kill()
