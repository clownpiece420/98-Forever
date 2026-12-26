#!/usr/bin/env python3
"""
/usr/local/bin/portal-xdg-openuri - Minimal org.freedesktop.portal.OpenURI D-Bus Daemon (#39)

Claims org.freedesktop.portal.Desktop on the portal private D-Bus session bus
so Electron / Chromium / Discord / Qt apps invoking org.freedesktop.portal.OpenURI
(OpenURI / OpenFile) route seamlessly into /usr/local/bin/portal-open!

Zero extra Python deps — uses libgio-2.0.so.0 via ctypes (already installed for
win98-compositor) or falls back cleanly if gio is unavailable.
"""
import os
import subprocess
import sys
import ctypes

GIO_LIB = None
for cand in ("libgio-2.0.so.0", "libgio-2.0.so"):
    try:
        GIO_LIB = ctypes.CDLL(cand)
        break
    except OSError:
        pass

GLIB_LIB = None
for cand in ("libglib-2.0.so.0", "libglib-2.0.so"):
    try:
        GLIB_LIB = ctypes.CDLL(cand)
        break
    except OSError:
        pass

if not GIO_LIB or not GLIB_LIB:
    sys.stderr.write("[portal-xdg-openuri] libgio-2.0 / libglib-2.0 not found\n")
    sys.exit(1)

INTROSPECTION_XML = b"""
<node>
  <interface name='org.freedesktop.portal.OpenURI'>
    <method name='OpenURI'>
      <arg type='s' name='parent_window' direction='in'/>
      <arg type='s' name='uri' direction='in'/>
      <arg type='a{sv}' name='options' direction='in'/>
      <arg type='o' name='handle' direction='out'/>
    </method>
    <method name='OpenFile'>
      <arg type='s' name='parent_window' direction='in'/>
      <arg type='h' name='fd' direction='in'/>
      <arg type='a{sv}' name='options' direction='in'/>
      <arg type='o' name='handle' direction='out'/>
    </method>
    <method name='OpenDirectory'>
      <arg type='s' name='parent_window' direction='in'/>
      <arg type='h' name='fd' direction='in'/>
      <arg type='a{sv}' name='options' direction='in'/>
      <arg type='o' name='handle' direction='out'/>
    </method>
    <property name='version' type='u' access='read'/>
  </interface>
</node>
"""

c_void_p = ctypes.c_void_p
c_char_p = ctypes.c_char_p
c_int = ctypes.c_int
c_uint = ctypes.c_uint

GLIB_LIB.g_main_loop_new.argtypes = [c_void_p, c_int]
GLIB_LIB.g_main_loop_new.restype = c_void_p
GLIB_LIB.g_main_loop_run.argtypes = [c_void_p]
GLIB_LIB.g_variant_get_child_value.argtypes = [c_void_p, ctypes.c_size_t]
GLIB_LIB.g_variant_get_child_value.restype = c_void_p
GLIB_LIB.g_variant_get_string.argtypes = [c_void_p, c_void_p]
GLIB_LIB.g_variant_get_string.restype = c_char_p
GLIB_LIB.g_variant_get_handle.argtypes = [c_void_p]
GLIB_LIB.g_variant_get_handle.restype = ctypes.c_int32
GLIB_LIB.g_variant_unref.argtypes = [c_void_p]
GLIB_LIB.g_variant_new_object_path.argtypes = [c_char_p]
GLIB_LIB.g_variant_new_object_path.restype = c_void_p
GLIB_LIB.g_variant_new_tuple.argtypes = [ctypes.POINTER(c_void_p), ctypes.c_size_t]
GLIB_LIB.g_variant_new_tuple.restype = c_void_p
GLIB_LIB.g_variant_new_uint32.argtypes = [ctypes.c_uint32]
GLIB_LIB.g_variant_new_uint32.restype = c_void_p

GIO_LIB.g_dbus_node_info_new_for_xml.argtypes = [c_char_p, c_void_p]
GIO_LIB.g_dbus_node_info_new_for_xml.restype = c_void_p
GIO_LIB.g_dbus_node_info_lookup_interface.argtypes = [c_void_p, c_char_p]
GIO_LIB.g_dbus_node_info_lookup_interface.restype = c_void_p
GIO_LIB.g_dbus_method_invocation_return_value.argtypes = [c_void_p, c_void_p]
GIO_LIB.g_dbus_method_invocation_get_message.argtypes = [c_void_p]
GIO_LIB.g_dbus_method_invocation_get_message.restype = c_void_p
GIO_LIB.g_dbus_message_get_unix_fd_list.argtypes = [c_void_p]
GIO_LIB.g_dbus_message_get_unix_fd_list.restype = c_void_p
GIO_LIB.g_unix_fd_list_get.argtypes = [c_void_p, c_int, c_void_p]
GIO_LIB.g_unix_fd_list_get.restype = c_int

METHOD_CB = ctypes.CFUNCTYPE(
    None, c_void_p, c_char_p, c_char_p, c_char_p, c_char_p, c_void_p, c_void_p, c_void_p
)
GET_PROP_CB = ctypes.CFUNCTYPE(
    c_void_p, c_void_p, c_char_p, c_char_p, c_char_p, c_char_p, c_void_p, c_void_p
)
SET_PROP_CB = ctypes.CFUNCTYPE(
    c_int, c_void_p, c_char_p, c_char_p, c_char_p, c_char_p, c_void_p, c_void_p, c_void_p
)

class GDBusInterfaceVTable(ctypes.Structure):
    _fields_ = [
        ("method_call", METHOD_CB),
        ("get_property", GET_PROP_CB),
        ("set_property", SET_PROP_CB),
        ("padding", c_void_p * 8),
    ]

BUS_ACQ_CB = ctypes.CFUNCTYPE(None, c_void_p, c_char_p, c_void_p)
NAME_ACQ_CB = ctypes.CFUNCTYPE(None, c_void_p, c_char_p, c_void_p)
NAME_LOST_CB = ctypes.CFUNCTYPE(None, c_void_p, c_char_p, c_void_p)

GIO_LIB.g_dbus_connection_register_object.argtypes = [
    c_void_p, c_char_p, c_void_p, ctypes.POINTER(GDBusInterfaceVTable), c_void_p, c_void_p, c_void_p
]
GIO_LIB.g_dbus_connection_register_object.restype = c_uint
GIO_LIB.g_bus_own_name.argtypes = [
    c_int, c_char_p, c_uint, BUS_ACQ_CB, NAME_ACQ_CB, NAME_LOST_CB, c_void_p, c_void_p
]
GIO_LIB.g_bus_own_name.restype = c_uint

REQ_SEQ = 0
NODE_INFO = GIO_LIB.g_dbus_node_info_new_for_xml(INTROSPECTION_XML, None)
IFACE_INFO = GIO_LIB.g_dbus_node_info_lookup_interface(NODE_INFO, b"org.freedesktop.portal.OpenURI")


def spawn_portal_open(target: str, reveal: bool = False) -> None:
    if not target:
        return
    cmd = ["/usr/local/bin/portal-open"]
    if reveal:
        cmd.append("--reveal")
    cmd.extend(["--", target])
    try:
        subprocess.Popen(
            cmd,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            start_new_session=True,
        )
    except OSError:
        pass


@METHOD_CB
def on_method_call(conn, sender, obj_path, iface_name, method_name, params, invocation, user_data):
    global REQ_SEQ
    REQ_SEQ += 1
    m = method_name.decode("utf-8", errors="ignore") if method_name else ""
    if m == "OpenURI":
        v_uri = GLIB_LIB.g_variant_get_child_value(params, 1)
        uri_b = GLIB_LIB.g_variant_get_string(v_uri, None)
        uri = uri_b.decode("utf-8", errors="ignore") if uri_b else ""
        GLIB_LIB.g_variant_unref(v_uri)
        spawn_portal_open(uri, reveal=False)
    elif m in ("OpenFile", "OpenDirectory"):
        v_idx = GLIB_LIB.g_variant_get_child_value(params, 1)
        fd_idx = GLIB_LIB.g_variant_get_handle(v_idx)
        GLIB_LIB.g_variant_unref(v_idx)
        msg = GIO_LIB.g_dbus_method_invocation_get_message(invocation)
        fdlist = GIO_LIB.g_dbus_message_get_unix_fd_list(msg) if msg else None
        if fdlist:
            fd = GIO_LIB.g_unix_fd_list_get(fdlist, fd_idx, None)
            if fd >= 0:
                try:
                    real = os.readlink(f"/proc/self/fd/{fd}")
                    if real.startswith("/") and not real.endswith(" (deleted)") and os.path.exists(real):
                        spawn_portal_open(real, reveal=(m == "OpenDirectory"))
                except OSError:
                    pass
                os.close(fd)

    handle_path = f"/org/freedesktop/portal/desktop/request/portal98/r{REQ_SEQ}".encode("ascii")
    child = GLIB_LIB.g_variant_new_object_path(handle_path)
    arr = (c_void_p * 1)(child)
    tup = GLIB_LIB.g_variant_new_tuple(arr, 1)
    GIO_LIB.g_dbus_method_invocation_return_value(invocation, tup)


@GET_PROP_CB
def on_get_prop(conn, sender, obj_path, iface_name, prop_name, err, user_data):
    if prop_name == b"version":
        return GLIB_LIB.g_variant_new_uint32(3)
    return None


@SET_PROP_CB
def on_set_prop(conn, sender, obj_path, iface_name, prop_name, value, err, user_data):
    return 0


VTABLE = GDBusInterfaceVTable(on_method_call, on_get_prop, on_set_prop)


@BUS_ACQ_CB
def on_bus_acquired(conn, name, user_data):
    GIO_LIB.g_dbus_connection_register_object(
        conn, b"/org/freedesktop/portal/desktop", IFACE_INFO, ctypes.byref(VTABLE), None, None, None
    )


@NAME_ACQ_CB
def on_name_acquired(conn, name, user_data):
    sys.stderr.write("[portal-xdg-openuri] Acquired org.freedesktop.portal.Desktop (OpenURI)\n")
    sys.stderr.flush()


@NAME_LOST_CB
def on_name_lost(conn, name, user_data):
    sys.stderr.write("[portal-xdg-openuri] Name lost or bus disconnected\n")
    sys.stderr.flush()


def main():
    # G_BUS_TYPE_SESSION = 2
    GIO_LIB.g_bus_own_name(
        2, b"org.freedesktop.portal.Desktop", 0,
        on_bus_acquired, on_name_acquired, on_name_lost, None, None
    )
    loop = GLIB_LIB.g_main_loop_new(None, 0)
    GLIB_LIB.g_main_loop_run(loop)


if __name__ == "__main__":
    main()
