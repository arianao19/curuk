#!/usr/bin/env python3
# Maximized GTK4 window; logs press/release/scroll/key with coordinates to argv[1].
import sys, time
import gi
gi.require_version("Gtk", "4.0")
from gi.repository import Gdk, Gtk

log = open(sys.argv[1] if len(sys.argv) > 1 else "/tmp/clicklog.txt", "a", buffering=1)
def w(*a): log.write("%.3f %s\n" % (time.time(), " ".join(str(x) for x in a)))

def activate(app):
    win = Gtk.ApplicationWindow(application=app, title="curuk-target")
    area = Gtk.DrawingArea(); area.set_hexpand(True); area.set_vexpand(True)
    win.set_child(area)
    click = Gtk.GestureClick(button=0)
    click.connect("pressed", lambda g, n, x, y: w("press", g.get_current_button(), n, int(x), int(y)))
    click.connect("released", lambda g, n, x, y: w("release", g.get_current_button(), n, int(x), int(y)))
    area.add_controller(click)
    # Raw button events: GestureClick hides presses/releases it cancels.
    raw = Gtk.EventControllerLegacy()
    def on_raw(c, ev):
        ev = ev or c.get_current_event()
        if ev is None:
            return False
        t = ev.get_event_type()
        if t in (Gdk.EventType.BUTTON_PRESS, Gdk.EventType.BUTTON_RELEASE):
            ok, x, y = ev.get_position()
            w("raw", t.value_nick, ev.get_button(), int(x), int(y))
        return False
    raw.connect("event", on_raw)
    area.add_controller(raw)
    click.connect("cancel", lambda g, seq: w("cancel"))
    sc = Gtk.EventControllerScroll(flags=Gtk.EventControllerScrollFlags.BOTH_AXES)
    sc.connect("scroll", lambda c, dx, dy: (w("scroll", round(dx, 2), round(dy, 2)), True)[1])
    area.add_controller(sc)
    key = Gtk.EventControllerKey()
    key.connect("key-pressed", lambda c, kv, kc, st: (w("key", kv), False)[1])
    win.add_controller(key)
    win.maximize(); win.present(); w("ready")

app = Gtk.Application(application_id="dev.curuk.Target")
app.connect("activate", activate)
app.run([])
