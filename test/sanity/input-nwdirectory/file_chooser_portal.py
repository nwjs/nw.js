#!/usr/bin/env python3
"""Stand-in xdg-desktop-portal FileChooser: answers every dialog with the paths
given on argv. Run under dbus-run-session; prints its bus address. Needs PyGObject."""

import json  # per-dialog log line
import os  # read the bus address
import pathlib  # paths -> file:// URIs
import sys  # argv, exit code

from gi.repository import Gio, GLib

OBJECT = "/org/freedesktop/portal/desktop"  # portal object path

# Just the two FileChooser methods NW.js calls.
INTERFACE = Gio.DBusNodeInfo.new_for_xml(
    """
<node>
  <interface name="org.freedesktop.portal.FileChooser">
    <method name="OpenFile">
      <arg type="s" name="parent_window" direction="in"/>
      <arg type="s" name="title" direction="in"/>
      <arg type="a{sv}" name="options" direction="in"/>
      <arg type="o" name="handle" direction="out"/>
    </method>
    <method name="SaveFile">
      <arg type="s" name="parent_window" direction="in"/>
      <arg type="s" name="title" direction="in"/>
      <arg type="a{sv}" name="options" direction="in"/>
      <arg type="o" name="handle" direction="out"/>
    </method>
    <property name="version" type="u" access="read"/>
  </interface>
</node>
"""
).interfaces[0]


def main(paths):
    uris = [pathlib.Path(p).resolve().as_uri() for p in paths]  # what we "pick"

    def open_file(conn, sender, path, interface, method, params, invocation):
        caller = sender.lstrip(":").replace(".", "_")  # Request object owner
        _, title, options = params.unpack()
        token = options["handle_token"]  # ties the Response to this call
        print(json.dumps({"method": method, "title": title}), flush=True)
        handle = f"{OBJECT}/request/{caller}/{token}"
        invocation.return_value(GLib.Variant("(o)", (handle,)))  # answer the call
        conn.emit_signal(  # deliver the pick: Response code 0 + URIs
            sender, handle, "org.freedesktop.portal.Request", "Response",
            GLib.Variant("(ua{sv})", (0, {"uris": GLib.Variant("as", uris)})),
        )

    bus = Gio.bus_get_sync(Gio.BusType.SESSION)  # the private bus
    bus.register_object(
        OBJECT, INTERFACE, open_file, lambda *_: GLib.Variant("u", 4), None
    )
    loop = GLib.MainLoop()
    Gio.bus_own_name_on_connection(  # claim the portal name so NW.js finds us
        bus, "org.freedesktop.portal.Desktop", Gio.BusNameOwnerFlags.NONE,
        lambda *_: print(os.environ["DBUS_SESSION_BUS_ADDRESS"], flush=True),  # tell the test the bus
        lambda *_: loop.quit(),  # name lost -> exit
    )
    loop.run()
    return 1  # only if the name was lost or never acquired


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
