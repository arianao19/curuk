#!/usr/bin/env python3
"""Session-bus stand-ins for a panel's StatusNotifierWatcher and a
notification daemon. Every call is appended to the log file as one line."""
import sys

from gi.repository import Gio, GLib

LOG = open(sys.argv[1], "a", buffering=1)
XML = """<node>
<interface name='org.kde.StatusNotifierWatcher'>
  <method name='RegisterStatusNotifierItem'><arg type='s' direction='in'/></method>
  <method name='RegisterStatusNotifierHost'><arg type='s' direction='in'/></method>
  <property name='RegisteredStatusNotifierItems' type='as' access='read'/>
  <property name='IsStatusNotifierHostRegistered' type='b' access='read'/>
  <property name='ProtocolVersion' type='i' access='read'/>
</interface>
<interface name='org.freedesktop.Notifications'>
  <method name='Notify'>
    <arg type='s' direction='in'/><arg type='u' direction='in'/><arg type='s' direction='in'/>
    <arg type='s' direction='in'/><arg type='s' direction='in'/><arg type='as' direction='in'/>
    <arg type='a{sv}' direction='in'/><arg type='i' direction='in'/><arg type='u' direction='out'/>
  </method>
  <method name='GetCapabilities'><arg type='as' direction='out'/></method>
  <method name='GetServerInformation'>
    <arg type='s' direction='out'/><arg type='s' direction='out'/><arg type='s' direction='out'/><arg type='s' direction='out'/>
  </method>
</interface>
</node>"""
items = []


def call(conn, sender, path, iface, method, params, inv):
    if method == "RegisterStatusNotifierItem":
        name = params[0] if params[0].startswith(":") or "." in params[0] else sender
        items.append(name)
        LOG.write("register %s from %s\n" % (name, sender))
        inv.return_value(None)
    elif method == "Notify":
        app, _, icon, title, body, _, hints, _ = params.unpack()
        LOG.write("notify app=%s icon=%s title=%s body=%s entry=%s\n" % (app, icon, title, body, hints.get("desktop-entry")))
        inv.return_value(GLib.Variant("(u)", (len(items) + 1,)))
    elif method == "GetCapabilities":
        inv.return_value(GLib.Variant("(as)", (["body"],)))
    elif method == "GetServerInformation":
        inv.return_value(GLib.Variant("(ssss)", ("mock", "curuk", "1", "1.2")))
    else:
        inv.return_value(None)


def get(conn, sender, path, iface, prop):
    return {"RegisteredStatusNotifierItems": GLib.Variant("as", items),
            "IsStatusNotifierHostRegistered": GLib.Variant("b", True),
            "ProtocolVersion": GLib.Variant("i", 0)}[prop]


def owner_changed(conn, sender, path, iface, signal, params):
    name, old, new = params.unpack()
    if name.startswith("org.kde.StatusNotifierItem-") and not new:
        LOG.write("vanished %s\n" % name)


bus = Gio.bus_get_sync(Gio.BusType.SESSION)
info = Gio.DBusNodeInfo.new_for_xml(XML)
for i in info.interfaces:
    path = "/StatusNotifierWatcher" if "Watcher" in i.name else "/org/freedesktop/Notifications"
    bus.register_object(path, i, call, get, None)
bus.signal_subscribe("org.freedesktop.DBus", "org.freedesktop.DBus", "NameOwnerChanged", None, None,
                     Gio.DBusSignalFlags.NONE, owner_changed)
for name in ("org.kde.StatusNotifierWatcher", "org.freedesktop.Notifications"):
    Gio.bus_own_name_on_connection(bus, name, Gio.BusNameOwnerFlags.NONE, None, None)
LOG.write("ready\n")
GLib.MainLoop().run()
