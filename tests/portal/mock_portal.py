#!/usr/bin/env python3
"""Mock org.freedesktop.portal.Desktop on a private bus for portal_test.

Speaks the XDG portal wire protocol that libportal 0.9 talks:
Request/Response handling via sender_keyword-derived request paths,
RemoteDesktop + ScreenCast methods, PipeWire fd handoff is stubbed out
(OpenPipeWireRemote returns a pipe fd; frames are never read by curuk).
MOCK_MODE=success|deny|revoke|scaled|hidpi|kde controls Start consent. Deny sends Response
code 1 with empty results; revoke emits Session.Closed only when the test
calls org.freedesktop.portal.Mock.RevokeSession (no timer).
Every pointer method appends one line to MOCK_LOG.
"""
import os
import sys

import dbus
import dbus.mainloop.glib
import dbus.service
from dbus.service import method as dbus_method
from dbus.mainloop.glib import DBusGMainLoop
from dbus.lowlevel import SignalMessage
from gi.repository import GLib

BUS = "org.freedesktop.portal.Desktop"
OBJ = "/org/freedesktop/portal/desktop"
IF_RD = "org.freedesktop.portal.RemoteDesktop"
IF_SC = "org.freedesktop.portal.ScreenCast"
IF_REQ = "org.freedesktop.portal.Request"
IF_SES = "org.freedesktop.portal.Session"
IF_PROP = "org.freedesktop.DBus.Properties"
IF_MOCK = "org.freedesktop.portal.Mock"

MODE = os.environ.get("MOCK_MODE", "success")
LOG = os.environ.get("MOCK_LOG", "/tmp/mock_portal.log")
# scaled: success with a 2x device-pixel stream size, as KDE reports at 200 %.
# hidpi: logical stream size (Mutter); the test gives the output a 2x mode.
SCALE = 2 if MODE == "scaled" else 1
W, H = 1280 * SCALE, 800 * SCALE


def sender_part(sender):
    return sender.lstrip(":").replace(".", "_")


class Request(dbus.service.Object):
    def __init__(self, bus, conn, path, sender, results, delay_ms=0, response_code=0):
        super().__init__(bus, path)
        self.path = path
        self.conn = conn
        self.sender = sender
        self.results = results
        self.delay_ms = delay_ms
        self.response_code = response_code

    def fire(self):
        GLib.timeout_add(max(self.delay_ms, 1), self._emit)
        return True

    def _emit(self):
        # libportal awaits Response with NO_MATCH_RULE on the original caller,
        # so a broadcast signal is never delivered: unicast to that sender.
        msg = SignalMessage(self.path, IF_REQ, "Response")
        msg.set_destination(self.sender)
        msg.append(dbus.UInt32(self.response_code),
                   dbus.Dictionary(self.results, signature="sv"),
                   signature="ua{sv}")
        self.conn.send_message(msg)
        return False

    @dbus_method(IF_REQ, in_signature="", out_signature="")
    def Close(self):
        pass


class Session(dbus.service.Object):
    def __init__(self, bus, conn, path, sender):
        super().__init__(bus, path)
        self.path = path
        self.conn = conn
        self.sender = sender

    def emit_closed(self):
        msg = SignalMessage(self.path, IF_SES, "Closed")
        msg.set_destination(self.sender)
        msg.append(signature="")
        self.conn.send_message(msg)

    @dbus_method(IF_SES, in_signature="", out_signature="")
    def Close(self):
        with open(LOG, "a") as f:
            f.write("Session.Close " + self.path + "\n")
        self.emit_closed()


class Portal(dbus.service.Object):
    def __init__(self, bus):
        super().__init__(bus, OBJ)
        self.bus = bus
        self.conn = bus.get_connection()
        self.sessions = {}
        self.next_handle = 1
        self.next_stream = 1

    def log(self, line):
        with open(LOG, "a") as f:
            f.write(line + "\n")

    def _new_request(self, sender, handle_token, results, delay_ms=0, response_code=0):
        path = "/org/freedesktop/portal/desktop/request/%s/%s" % (
            sender_part(sender), handle_token)
        req = Request(self.bus, self.conn, path, sender, results, delay_ms,
                      response_code=response_code)
        req.fire()
        return dbus.ObjectPath(path)

    def _new_session(self, sender, handle_token):
        sid = handle_token or "s%d" % self.next_handle
        self.next_handle += 1
        path = "/org/freedesktop/portal/desktop/session/%s/%s" % (
            sender_part(sender), sid)
        self.sessions[sid] = {"path": path, "sender": sender,
                              "obj": Session(self.bus, self.conn, path, sender),
                              "props": {"version": dbus.UInt32(2)}}
        return path, sid

    # org.freedesktop.DBus.Properties (libportal reads version/availability)
    @dbus.service.method(IF_PROP, in_signature="ss", out_signature="v",
                         sender_keyword="sender")
    def Get(self, interface, prop, sender=None):
        self.log("Properties.Get %s.%s" % (interface, prop))
        if interface == IF_RD and prop == "version":
            return dbus.UInt32(2, variant_level=1)
        if interface == IF_RD and prop == "AvailableDeviceTypes":
            return dbus.Dictionary({dbus.UInt32(1): dbus.UInt32(2)},
                                   signature="uu", variant_level=1)
        if interface == IF_SC and prop == "version":
            return dbus.UInt32(4, variant_level=1)
        if interface == IF_SC and prop == "AvailableSourceTypes":
            return dbus.UInt32(3, variant_level=1)
        if interface == IF_SC and prop == "AvailableCursorModes":
            return dbus.UInt32(7, variant_level=1)
        if interface == IF_REQ and prop == "version":
            return dbus.UInt32(1, variant_level=1)
        if interface == IF_SES and prop == "version":
            return dbus.UInt32(1, variant_level=1)
        return dbus.String("", variant_level=1)

    @dbus.service.method(IF_PROP, in_signature="s", out_signature="a{sv}",
                         sender_keyword="sender")
    def GetAll(self, interface, sender=None):
        self.log("Properties.GetAll %s" % interface)
        if interface == IF_RD:
            return dbus.Dictionary({
                "version": dbus.UInt32(2),
                "AvailableDeviceTypes": dbus.Dictionary(
                    {dbus.UInt32(1): dbus.UInt32(2)}, signature="uu"),
            }, signature="sv")
        if interface == IF_SC:
            return dbus.Dictionary({
                "version": dbus.UInt32(4),
                "AvailableSourceTypes": dbus.UInt32(3),
                "AvailableCursorModes": dbus.UInt32(7),
            }, signature="sv")
        return dbus.Dictionary({}, signature="sv")

class RemoteDesktop(Portal):
    # RemoteDesktop
    @dbus.service.method(IF_RD, in_signature="a{sv}", out_signature="o",
                         sender_keyword="sender")
    def CreateSession(self, options, sender=None):
        session_handle_token = str(options.get("session_handle_token", "s"))
        path, sid = self._new_session(sender, session_handle_token)
        self.log("CreateSession " + str(path))
        handle_token = str(options.get("handle_token", "r"))
        return self._new_request(sender, handle_token, {"session_handle": dbus.String(path)}, 0)

    @dbus.service.method(IF_RD, in_signature="oa{sv}", out_signature="o",
                         sender_keyword="sender")
    def SelectDevices(self, session_handle, options, sender=None):
        sid = str(session_handle).rsplit("/", 1)[-1]
        self.sessions[sid]["devices"] = int(options.get("types", 1))
        self.log("SelectDevices %s types=%d" % (sid, self.sessions[sid]["devices"]))
        token = str(options.get("handle_token", "r"))
        return self._new_request(sender, token, {}, 0)

    @dbus.service.method(IF_RD, in_signature="osa{sv}", out_signature="o",
                         sender_keyword="sender")
    def Start(self, session_handle, parent_window, options, sender=None):
        sid = str(session_handle).rsplit("/", 1)[-1]
        sess = self.sessions.get(sid)
        self.log("Start %s mode=%s" % (sid, MODE))
        token = str(options.get("handle_token", "r"))
        if sess is not None and sess.get("sender") != sender:
            self.log("Start unauthorized sender " + str(sender))
        # libportal sends parent_window empty and expects results:
        # devices u, streams a(ua{sv}); key is session path for older impls.
        streams = [dbus.Struct((dbus.UInt32(1),
                                dbus.Dictionary({"size": dbus.Struct((dbus.Int32(W), dbus.Int32(H))),
                                                 "source_type": dbus.UInt32(1),
                                                 "position": dbus.Struct((dbus.Int32(0), dbus.Int32(0)))},
                                                signature="sv")),
                               signature=None)]
        if MODE == "deny":
            # Denied Start: response=1 (user cancelled) and no results. The
            # code is the first Response argument, not a result variant.
            return self._new_request(sender, token, {}, 0, response_code=1)
        results = {"devices": dbus.UInt32(2), "streams": dbus.Array(streams, signature="(ua{sv})")}
        path = self._new_request(sender, token, results, 0)
        if MODE == "revoke" and sess is not None:
            sess["live"] = True
        return path

    def _revoke_session(self, sess):
        self.log("Session.Closed " + sess["path"])
        sess["obj"].emit_closed()
        return False

    # Explicit revocation trigger for the revoke scenario: the test calls this
    # after its inputs are observed so Session.Closed is emitted on demand
    # instead of racing a timer.
    @dbus.service.method(IF_MOCK, in_signature="", out_signature="",
                         sender_keyword="sender")
    def RevokeSession(self, sender=None):
        for sess in self.sessions.values():
            if sess.get("live"):
                sess["live"] = False
                self._revoke_session(sess)

    @dbus.service.method(IF_RD, in_signature="oa{sv}dd", out_signature="",
                         sender_keyword="sender")
    def NotifyPointerMotion(self, session_handle, options, dx, dy, sender=None):
        self.log("NotifyPointerMotion %s %.1f %.1f" % (str(session_handle), dx, dy))

    @dbus.service.method(IF_RD, in_signature="oa{sv}udd", out_signature="",
                         sender_keyword="sender")
    def NotifyPointerMotionAbsolute(self, session_handle, options, stream,
                                    x, y, sender=None):
        self.log("NotifyPointerMotionAbsolute %s %d %d" % (str(session_handle), round(x), round(y)))

    @dbus.service.method(IF_RD, in_signature="oa{sv}iu", out_signature="",
                         sender_keyword="sender")
    def NotifyPointerButton(self, session_handle, options, button, state,
                            sender=None):
        self.log("NotifyPointerButton %d" % int(button))

    @dbus.service.method(IF_RD, in_signature="oa{sv}dd", out_signature="",
                         sender_keyword="sender")
    def NotifyPointerAxis(self, session_handle, options, dx, dy,
                          sender=None):
        self.log("NotifyPointerAxis %s" % str(session_handle))

    @dbus.service.method(IF_RD, in_signature="oa{sv}", out_signature="",
                         sender_keyword="sender")
    def NotifyPointerAxisDiscrete(self, session_handle, options, sender=None):
        self.log("NotifyPointerAxisDiscrete")

    @dbus.service.method(IF_RD, in_signature="oa{sv}", out_signature="",
                         sender_keyword="sender")
    def NotifyKeyboardKeycode(self, session_handle, options, sender=None):
        pass

    @dbus.service.method(IF_RD, in_signature="oa{sv}", out_signature="",
                         sender_keyword="sender")
    def NotifyKeyboardKeysym(self, session_handle, options, sender=None):
        pass

    @dbus.service.method(IF_RD, in_signature="oa{sv}", out_signature="",
                         sender_keyword="sender")
    def ConnectToEIS(self, session_handle, options, sender=None):
        pass

    @dbus.service.method(IF_RD, in_signature="oa{sv}", out_signature="h",
                         sender_keyword="sender")
    def OpenPipeWireRemote(self, session_handle, options, sender=None):
        r, w = os.pipe()
        self.log("OpenPipeWireRemote")
        import dbus.types
        return dbus.types.UnixFd(r)


class ScreenCast(RemoteDesktop):
    @dbus.service.method(IF_SC, in_signature="oa{sv}", out_signature="o",
                         sender_keyword="sender")
    def SelectSources(self, session_handle, options, sender=None):
        sid = str(session_handle).rsplit("/", 1)[-1]
        self.log("SelectSources " + sid)
        token = str(options.get("handle_token", "r"))
        return self._new_request(sender, token, {}, 0)


def main():
    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus = dbus.SessionBus()
    name = dbus.service.BusName(BUS, bus, replace_existing=False)
    portal = ScreenCast(bus)
    portal.log("MOCK_READY " + MODE)
    print("MOCK_READY " + MODE, flush=True)
    GLib.MainLoop().run()
    return 0


if __name__ == "__main__":
    sys.exit(main())
