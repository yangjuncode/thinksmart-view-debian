#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Requires dbus-daemon, GTK4, PyGObject, dbus-python and a display."""
import ctypes
import os
from pathlib import Path
import subprocess
import tempfile
import time

import dbus.service
from dbus.mainloop.glib import DBusGMainLoop
import gi

gi.require_version('Gtk', '4.0')
from gi.repository import Gtk, GLib

NM = 'org.freedesktop.NetworkManager'
ROOT = '/org/freedesktop/NetworkManager'
DEVICE = NM + '.Device'
PROPS = 'org.freedesktop.DBus.Properties'


class MockNetwork(dbus.service.Object):
    @dbus.service.method('org.freedesktop.DBus.ObjectManager', out_signature='a{oa{sa{sv}}}')
    def GetManagedObjects(self):
        return {ROOT: {NM: {'WirelessEnabled': True, 'WirelessHardwareEnabled': True}},
                ROOT + '/Devices/1': {DEVICE: {'DeviceType': dbus.UInt32(1), 'State': dbus.UInt32(100)}},
                ROOT + '/Devices/2': {DEVICE: {'DeviceType': dbus.UInt32(2), 'State': dbus.UInt32(30)}}}


class Properties(dbus.service.Object):
    @dbus.service.signal(PROPS, signature='sa{sv}as')
    def PropertiesChanged(self, interface, changes, invalidated):
        pass


def expect(label, sensitive=True):
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        GLib.MainContext.default().iteration(False)
        if button.get_label() == label and button.get_sensitive() == sensitive:
            print(label, sensitive)
            return
        time.sleep(0.002)
    raise AssertionError((label, button.get_label(), button.get_sensitive()))


with subprocess.Popen(['dbus-daemon', '--session', '--nofork', '--print-address=1'],
                      stdout=subprocess.PIPE, text=True) as daemon:
    try:
        address = daemon.stdout.readline().strip()
        if not address:
            raise RuntimeError('Private bus failed to start')
        os.environ['DBUS_SYSTEM_BUS_ADDRESS'] = address
        bus = dbus.bus.BusConnection(address, mainloop=DBusGMainLoop())
        manager = MockNetwork(bus, '/org/freedesktop')
        root = Properties(bus, ROOT)
        dev = Properties(bus, ROOT + '/Devices/2')
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(__file__).resolve().parents[1] / 'src/mobile/wifi.c'
            lib = tmp + '/wifi.so'
            flags = subprocess.check_output(['pkg-config', '--cflags', '--libs', 'gtk4'], text=True).split()
            subprocess.run(['cc', '-shared', '-fPIC', '-Wall', '-Werror', str(source), '-o', lib, *flags], check=True)
            watch = ctypes.CDLL(lib).wifi_watch
            watch.argtypes = [ctypes.c_void_p]
            watch.restype = None
            button = Gtk.Button(label='waiting')
            watch(hash(button))
            expect('Wi-Fi ?', False)
            bus.request_name(NM)
            expect('离线')
            for state, label in [(50, '连接中'), (100, 'Wi-Fi'), (30, '离线')]:
                dev.PropertiesChanged(DEVICE, {'State': dbus.UInt32(state)}, [])
                expect(label)
            root.PropertiesChanged(NM, {'WirelessEnabled': False}, [])
            expect('已禁用')
            bus.release_name(NM)
            expect('Wi-Fi ?', False)
            bus.request_name(NM)
            expect('离线')
    finally:
        daemon.terminate()
