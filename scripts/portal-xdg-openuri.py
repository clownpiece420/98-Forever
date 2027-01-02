#!/usr/bin/env python3
"""
/usr/local/bin/portal-xdg-openuri - XDG Desktop Portal Daemon (OpenURI + Win98 FileChooser)

Claims org.freedesktop.portal.Desktop on /run/win98-appliance/portal-dbus.sock so
Chromium, Electron (Discord, VS Code), Firefox, GTK3/GTK4, and Qt apps seamlessly:
  1. Route org.freedesktop.portal.OpenURI (OpenURI / OpenFile / OpenDirectory)
     into /usr/local/bin/portal-open (#39).
  2. Route org.freedesktop.portal.FileChooser (OpenFile / SaveFile / SaveFiles)
     to the REAL Windows 98 SE COMDLG32 GetOpenFileNameA / GetSaveFileNameA /
     SHELL32 SHBrowseForFolderA dialogs via portal-trayd -> C:\\TOOLS\\TRAY98.EXE (#76)!

Zero extra Python deps — uses libgio-2.0.so.0 / libglib-2.0.so.0 via ctypes.
"""
import ctypes
import json
import mimetypes
import os
import re
import socket
import subprocess
import sys
import threading
import urllib.parse

RUN_DIR = os.environ.get("WIN98_RUN_DIR", "/run/win98-appliance")
TRAY_SOCK = os.environ.get("WIN98_TRAY_SOCK", os.path.join(RUN_DIR, "portal-tray.sock"))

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
  <interface name='org.freedesktop.portal.FileChooser'>
    <method name='OpenFile'>
      <arg type='s' name='parent_window' direction='in'/>
      <arg type='s' name='title' direction='in'/>
      <arg type='a{sv}' name='options' direction='in'/>
      <arg type='o' name='handle' direction='out'/>
    </method>
    <method name='SaveFile'>
      <arg type='s' name='parent_window' direction='in'/>
      <arg type='s' name='title' direction='in'/>
      <arg type='a{sv}' name='options' direction='in'/>
      <arg type='o' name='handle' direction='out'/>
    </method>
    <method name='SaveFiles'>
      <arg type='s' name='parent_window' direction='in'/>
      <arg type='s' name='title' direction='in'/>
      <arg type='a{sv}' name='options' direction='in'/>
      <arg type='o' name='handle' direction='out'/>
    </method>
    <property name='version' type='u' access='read'/>
  </interface>
  <interface name='org.freedesktop.portal.Request'>
    <method name='Close'/>
    <signal name='Response'>
      <arg type='u' name='response'/>
      <arg type='a{sv}' name='results'/>
    </signal>
  </interface>
</node>
"""

c_void_p = ctypes.c_void_p
c_char_p = ctypes.c_char_p
c_int = ctypes.c_int
c_uint = ctypes.c_uint
c_uint32 = ctypes.c_uint32
c_size_t = ctypes.c_size_t

GLIB_LIB.g_main_loop_new.argtypes = [c_void_p, c_int]
GLIB_LIB.g_main_loop_new.restype = c_void_p
GLIB_LIB.g_main_loop_run.argtypes = [c_void_p]
GLIB_LIB.g_variant_get_child_value.argtypes = [c_void_p, c_size_t]
GLIB_LIB.g_variant_get_child_value.restype = c_void_p
GLIB_LIB.g_variant_n_children.argtypes = [c_void_p]
GLIB_LIB.g_variant_n_children.restype = c_size_t
GLIB_LIB.g_variant_lookup_value.argtypes = [c_void_p, c_char_p, c_void_p]
GLIB_LIB.g_variant_lookup_value.restype = c_void_p
GLIB_LIB.g_variant_get_type_string.argtypes = [c_void_p]
GLIB_LIB.g_variant_get_type_string.restype = c_char_p
GLIB_LIB.g_variant_get_string.argtypes = [c_void_p, c_void_p]
GLIB_LIB.g_variant_get_string.restype = c_char_p
GLIB_LIB.g_variant_get_handle.argtypes = [c_void_p]
GLIB_LIB.g_variant_get_handle.restype = ctypes.c_int32
GLIB_LIB.g_variant_get_boolean.argtypes = [c_void_p]
GLIB_LIB.g_variant_get_boolean.restype = c_int
GLIB_LIB.g_variant_get_uint32.argtypes = [c_void_p]
GLIB_LIB.g_variant_get_uint32.restype = c_uint32
GLIB_LIB.g_variant_get_fixed_array.argtypes = [c_void_p, ctypes.POINTER(c_size_t), c_size_t]
GLIB_LIB.g_variant_get_fixed_array.restype = c_void_p
GLIB_LIB.g_variant_unref.argtypes = [c_void_p]
GLIB_LIB.g_variant_new_object_path.argtypes = [c_char_p]
GLIB_LIB.g_variant_new_object_path.restype = c_void_p
GLIB_LIB.g_variant_new_string.argtypes = [c_char_p]
GLIB_LIB.g_variant_new_string.restype = c_void_p
GLIB_LIB.g_variant_new_uint32.argtypes = [c_uint32]
GLIB_LIB.g_variant_new_uint32.restype = c_void_p
GLIB_LIB.g_variant_new_variant.argtypes = [c_void_p]
GLIB_LIB.g_variant_new_variant.restype = c_void_p
GLIB_LIB.g_variant_new_tuple.argtypes = [ctypes.POINTER(c_void_p), c_size_t]
GLIB_LIB.g_variant_new_tuple.restype = c_void_p
GLIB_LIB.g_variant_new_dict_entry.argtypes = [c_void_p, c_void_p]
GLIB_LIB.g_variant_new_dict_entry.restype = c_void_p
GLIB_LIB.g_variant_new_array.argtypes = [c_void_p, ctypes.POINTER(c_void_p), c_size_t]
GLIB_LIB.g_variant_new_array.restype = c_void_p
GLIB_LIB.g_variant_type_new.argtypes = [c_char_p]
GLIB_LIB.g_variant_type_new.restype = c_void_p
GLIB_LIB.g_variant_type_free.argtypes = [c_void_p]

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
GIO_LIB.g_dbus_connection_register_object.argtypes = [
    c_void_p, c_char_p, c_void_p, c_void_p, c_void_p, c_void_p, c_void_p
]
GIO_LIB.g_dbus_connection_register_object.restype = c_uint
GIO_LIB.g_dbus_connection_unregister_object.argtypes = [c_void_p, c_uint]
GIO_LIB.g_dbus_connection_unregister_object.restype = c_int
GIO_LIB.g_dbus_connection_emit_signal.argtypes = [
    c_void_p, c_char_p, c_char_p, c_char_p, c_char_p, c_void_p, c_void_p
]
GIO_LIB.g_dbus_connection_emit_signal.restype = c_int
GIO_LIB.g_dbus_connection_flush_sync.argtypes = [c_void_p, c_void_p, c_void_p]
GIO_LIB.g_dbus_connection_flush_sync.restype = c_int

SIGNAL_CB = ctypes.CFUNCTYPE(
    None, c_void_p, c_char_p, c_char_p, c_char_p, c_char_p, c_void_p, c_void_p
)
GIO_LIB.g_dbus_connection_signal_subscribe.argtypes = [
    c_void_p, c_char_p, c_char_p, c_char_p, c_char_p, c_char_p, c_uint,
    SIGNAL_CB, c_void_p, c_void_p,
]
GIO_LIB.g_dbus_connection_signal_subscribe.restype = c_uint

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

GIO_LIB.g_bus_own_name.argtypes = [
    c_int, c_char_p, c_uint, BUS_ACQ_CB, NAME_ACQ_CB, NAME_LOST_CB, c_void_p, c_void_p
]
GIO_LIB.g_bus_own_name.restype = c_uint

REQ_SEQ = 0
REQ_LOCK = threading.Lock()
ACTIVE_REQUESTS: dict[str, dict] = {}  # handle_path -> {"reg_id", "conn", "sock", "closed"}

NODE_INFO = GIO_LIB.g_dbus_node_info_new_for_xml(INTROSPECTION_XML, None)
OPENURI_IFACE = GIO_LIB.g_dbus_node_info_lookup_interface(NODE_INFO, b"org.freedesktop.portal.OpenURI")
FILECHOOSER_IFACE = GIO_LIB.g_dbus_node_info_lookup_interface(NODE_INFO, b"org.freedesktop.portal.FileChooser")
REQUEST_IFACE = GIO_LIB.g_dbus_node_info_lookup_interface(NODE_INFO, b"org.freedesktop.portal.Request")

# Common MIME -> Win32 glob expansions for Chromium / Discord / Electron / GTK / Qt
MIME_GLOB_MAP: dict[str, list[str]] = {
    "image/*": ["*.png", "*.jpg", "*.jpeg", "*.gif", "*.webp", "*.bmp", "*.ico", "*.svg", "*.tif", "*.tiff"],
    "image/png": ["*.png"],
    "image/jpeg": ["*.jpg", "*.jpeg"],
    "image/gif": ["*.gif"],
    "image/webp": ["*.webp"],
    "image/bmp": ["*.bmp"],
    "image/x-ms-bmp": ["*.bmp"],
    "image/svg+xml": ["*.svg"],
    "image/x-icon": ["*.ico"],
    "image/tiff": ["*.tif", "*.tiff"],
    "video/*": ["*.mp4", "*.mkv", "*.webm", "*.avi", "*.mov", "*.wmv", "*.mpg", "*.mpeg"],
    "video/mp4": ["*.mp4"],
    "video/webm": ["*.webm"],
    "video/x-matroska": ["*.mkv"],
    "video/quicktime": ["*.mov"],
    "audio/*": ["*.mp3", "*.wav", "*.ogg", "*.flac", "*.m4a", "*.aac", "*.opus", "*.mid", "*.midi"],
    "audio/mpeg": ["*.mp3"],
    "audio/wav": ["*.wav"],
    "audio/x-wav": ["*.wav"],
    "audio/ogg": ["*.ogg"],
    "audio/flac": ["*.flac"],
    "text/*": ["*.txt", "*.log", "*.md", "*.csv", "*.ini", "*.cfg", "*.json", "*.xml", "*.html", "*.htm"],
    "text/plain": ["*.txt"],
    "text/html": ["*.html", "*.htm"],
    "text/css": ["*.css"],
    "text/csv": ["*.csv"],
    "text/javascript": ["*.js"],
    "application/javascript": ["*.js"],
    "application/json": ["*.json"],
    "application/xml": ["*.xml"],
    "application/pdf": ["*.pdf"],
    "application/zip": ["*.zip"],
    "application/x-7z-compressed": ["*.7z"],
    "application/x-rar-compressed": ["*.rar"],
    "application/gzip": ["*.gz", "*.tgz"],
    "application/x-tar": ["*.tar"],
    "application/x-cd-image": ["*.iso"],
    "application/vnd.debian.binary-package": ["*.deb"],
    "application/octet-stream": ["*.*"],
    "*/*": ["*.*"],
}


def mime_to_globs(mime: str) -> list[str]:
    m = (mime or "").strip().lower()
    if not m:
        return []
    if m in MIME_GLOB_MAP:
        return list(MIME_GLOB_MAP[m])
    exts = mimetypes.guess_all_extensions(m, strict=False) or []
    out = []
    for ext in exts:
        if ext and ext.startswith(".") and len(ext) <= 10:
            pat = f"*{ext}"
            if pat not in out:
                out.append(pat)
    if not out and m.endswith("/*"):
        prefix = m[:-2]
        if f"{prefix}/*" in MIME_GLOB_MAP:
            return list(MIME_GLOB_MAP[f"{prefix}/*"])
    return out


def parse_single_filter(v_filt) -> tuple[str, str] | None:
    """Parse GVariant '(sa(us))' -> (label, '*.png;*.jpg') or None."""
    if not v_filt or GLIB_LIB.g_variant_n_children(v_filt) < 2:
        return None
    v_name = GLIB_LIB.g_variant_get_child_value(v_filt, 0)
    v_rules = GLIB_LIB.g_variant_get_child_value(v_filt, 1)
    try:
        nb = GLIB_LIB.g_variant_get_string(v_name, None)
        label = nb.decode("utf-8", errors="replace").strip() if nb else ""
        n_rules = GLIB_LIB.g_variant_n_children(v_rules)
        globs: list[str] = []
        seen: set[str] = set()
        for i in range(n_rules):
            v_r = GLIB_LIB.g_variant_get_child_value(v_rules, i)
            try:
                if GLIB_LIB.g_variant_n_children(v_r) < 2:
                    continue
                v_t = GLIB_LIB.g_variant_get_child_value(v_r, 0)
                v_p = GLIB_LIB.g_variant_get_child_value(v_r, 1)
                try:
                    rtype = int(GLIB_LIB.g_variant_get_uint32(v_t))
                    pb = GLIB_LIB.g_variant_get_string(v_p, None)
                    pat = pb.decode("utf-8", errors="replace").strip() if pb else ""
                finally:
                    GLIB_LIB.g_variant_unref(v_t)
                    GLIB_LIB.g_variant_unref(v_p)
                if not pat:
                    continue
                cands = []
                if rtype == 0:
                    cands = ["*.*"] if pat in ("*", "*.*") else [pat]
                elif rtype == 1:
                    cands = mime_to_globs(pat)
                for g in cands:
                    gl = g.lower()
                    if gl not in seen:
                        seen.add(gl)
                        globs.append(g)
            finally:
                GLIB_LIB.g_variant_unref(v_r)
        if not globs:
            return None
        pat_str = ";".join(globs)
        if not label:
            label = f"Files ({pat_str[:48]})"
        return (label, pat_str)
    finally:
        GLIB_LIB.g_variant_unref(v_name)
        GLIB_LIB.g_variant_unref(v_rules)


def gv_read_bytestring_or_str(v) -> str:
    if not v:
        return ""
    ts = GLIB_LIB.g_variant_get_type_string(v) or b""
    if ts == b"s":
        sb = GLIB_LIB.g_variant_get_string(v, None)
        return sb.decode("utf-8", errors="replace") if sb else ""
    if ts == b"ay":
        n = c_size_t(0)
        ptr = GLIB_LIB.g_variant_get_fixed_array(v, ctypes.byref(n), 1)
        if ptr and n.value > 0:
            raw = ctypes.string_at(ptr, n.value).split(b"\x00", 1)[0]
            return os.fsdecode(raw)
    return ""


def parse_filechooser_options(v_opts) -> dict:
    opts = {
        "handle_token": "",
        "multiple": False,
        "directory": False,
        "current_name": "",
        "current_folder": "",
        "current_file": "",
        "files": [],
        "filters": [],
    }
    if not v_opts:
        return opts

    def lookup(key: bytes):
        return GLIB_LIB.g_variant_lookup_value(v_opts, key, None)

    v = lookup(b"handle_token")
    if v:
        opts["handle_token"] = gv_read_bytestring_or_str(v).strip()
        GLIB_LIB.g_variant_unref(v)

    v = lookup(b"multiple")
    if v:
        if (GLIB_LIB.g_variant_get_type_string(v) or b"") == b"b":
            opts["multiple"] = bool(GLIB_LIB.g_variant_get_boolean(v))
        GLIB_LIB.g_variant_unref(v)

    v = lookup(b"directory")
    if v:
        if (GLIB_LIB.g_variant_get_type_string(v) or b"") == b"b":
            opts["directory"] = bool(GLIB_LIB.g_variant_get_boolean(v))
        GLIB_LIB.g_variant_unref(v)

    v = lookup(b"current_name")
    if v:
        opts["current_name"] = gv_read_bytestring_or_str(v).strip()
        GLIB_LIB.g_variant_unref(v)

    v = lookup(b"current_folder")
    if v:
        opts["current_folder"] = gv_read_bytestring_or_str(v).strip()
        GLIB_LIB.g_variant_unref(v)

    v = lookup(b"current_file")
    if v:
        opts["current_file"] = gv_read_bytestring_or_str(v).strip()
        GLIB_LIB.g_variant_unref(v)

    v = lookup(b"files")
    if v:
        if (GLIB_LIB.g_variant_get_type_string(v) or b"") == b"aay":
            for i in range(GLIB_LIB.g_variant_n_children(v)):
                vc = GLIB_LIB.g_variant_get_child_value(v, i)
                fn = gv_read_bytestring_or_str(vc).strip()
                GLIB_LIB.g_variant_unref(vc)
                if fn:
                    opts["files"].append(fn)
        GLIB_LIB.g_variant_unref(v)

    parsed_filters: list[tuple[str, str]] = []
    v = lookup(b"filters")
    if v:
        if (GLIB_LIB.g_variant_get_type_string(v) or b"") == b"a(sa(us))":
            for i in range(GLIB_LIB.g_variant_n_children(v)):
                vf = GLIB_LIB.g_variant_get_child_value(v, i)
                pf = parse_single_filter(vf)
                GLIB_LIB.g_variant_unref(vf)
                if pf:
                    parsed_filters.append(pf)
        GLIB_LIB.g_variant_unref(v)

    v = lookup(b"current_filter")
    if v:
        if (GLIB_LIB.g_variant_get_type_string(v) or b"") == b"(sa(us))":
            cf = parse_single_filter(v)
            if cf:
                # Promote matching current_filter to position 0 (Win98 nFilterIndex=1)
                parsed_filters = [cf] + [f for f in parsed_filters if f != cf]
        GLIB_LIB.g_variant_unref(v)

    opts["filters"] = [[lbl, pat] for (lbl, pat) in parsed_filters]
    return opts


def make_handle_path(sender: str, handle_token: str) -> str:
    global REQ_SEQ
    with REQ_LOCK:
        REQ_SEQ += 1
        seq = REQ_SEQ
    s_clean = re.sub(r"[^A-Za-z0-9_]", "_", (sender or "portal98").lstrip(":")) or "portal98"
    tok = handle_token if re.fullmatch(r"[A-Za-z0-9_]{1,96}", handle_token or "") else f"p98_{seq}"
    return f"/org/freedesktop/portal/desktop/request/{s_clean}/{tok}"


def path_to_file_uri(path: str) -> str:
    raw = os.fsencode(path)
    return "file://" + urllib.parse.quote_from_bytes(raw, safe=b"/")


def build_response_gvariant(code: int, uris: list[str]):
    """Build GVariant '(ua{sv})' for org.freedesktop.portal.Request::Response."""
    t_dict_entry = GLIB_LIB.g_variant_type_new(b"{sv}")
    t_str = GLIB_LIB.g_variant_type_new(b"s")
    try:
        entries = []
        if code == 0 and uris:
            u_vars = [GLIB_LIB.g_variant_new_string(u.encode("utf-8")) for u in uris]
            u_arr_c = (c_void_p * len(u_vars))(*u_vars)
            v_as = GLIB_LIB.g_variant_new_array(t_str, u_arr_c, len(u_vars))
            v_val = GLIB_LIB.g_variant_new_variant(v_as)
            v_key = GLIB_LIB.g_variant_new_string(b"uris")
            entries.append(GLIB_LIB.g_variant_new_dict_entry(v_key, v_val))
        if entries:
            e_arr_c = (c_void_p * len(entries))(*entries)
            v_dict = GLIB_LIB.g_variant_new_array(t_dict_entry, e_arr_c, len(entries))
        else:
            v_dict = GLIB_LIB.g_variant_new_array(t_dict_entry, None, 0)
        v_code = GLIB_LIB.g_variant_new_uint32(int(code) & 0xFFFFFFFF)
        tup_arr = (c_void_p * 2)(v_code, v_dict)
        return GLIB_LIB.g_variant_new_tuple(tup_arr, 2)
    finally:
        GLIB_LIB.g_variant_type_free(t_dict_entry)
        GLIB_LIB.g_variant_type_free(t_str)


def emit_request_response(conn, sender_b: bytes, handle_path: str, code: int, uris: list[str]) -> None:
    reg_id = 0
    with REQ_LOCK:
        entry = ACTIVE_REQUESTS.pop(handle_path, None)
        if entry:
            reg_id = entry.get("reg_id", 0)
            if entry.get("closed"):
                # Request.Close already closed & unregistered this handle
                return
    try:
        v_resp = build_response_gvariant(code, uris)
        GIO_LIB.g_dbus_connection_emit_signal(
            conn,
            sender_b if sender_b else None,
            handle_path.encode("utf-8"),
            b"org.freedesktop.portal.Request",
            b"Response",
            v_resp,
            None,
        )
        GIO_LIB.g_dbus_connection_flush_sync(conn, None, None)
    except Exception as e:
        sys.stderr.write(f"[portal-xdg-openuri] emit_signal failed: {e}\n")
        sys.stderr.flush()
    finally:
        if reg_id:
            try:
                GIO_LIB.g_dbus_connection_unregister_object(conn, reg_id)
            except Exception:
                pass


def query_trayd_file_pick(handle_path: str, payload: dict) -> tuple[int, list[str]]:
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(5.0)
    try:
        s.connect(TRAY_SOCK)
        s.settimeout(None)
        with REQ_LOCK:
            entry = ACTIVE_REQUESTS.get(handle_path)
            if not entry or entry.get("closed"):
                return 1, []
            entry["sock"] = s
        msg = ("FILE_PICK " + json.dumps(payload, separators=(",", ":")) + "\n").encode("utf-8")
        s.sendall(msg)
        buf = bytearray()
        while len(buf) < 65536:
            chunk = s.recv(4096)
            if not chunk:
                break
            buf += chunk
            if b"\n" in buf:
                break
        line = bytes(buf).split(b"\n", 1)[0].decode("utf-8", errors="replace").strip()
        if not line:
            return 2, []
        obj = json.loads(line)
        return int(obj.get("status", 2)), [str(p) for p in (obj.get("paths") or []) if p]
    except Exception as e:
        sys.stderr.write(f"[portal-xdg-openuri] trayd FILE_PICK failed: {e}\n")
        sys.stderr.flush()
        return 2, []
    finally:
        with REQ_LOCK:
            entry = ACTIVE_REQUESTS.get(handle_path)
            if entry and entry.get("sock") is s:
                entry["sock"] = None
        try:
            s.close()
        except OSError:
            pass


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


def cancel_active_request(hp: str) -> None:
    sock_to_cancel = None
    reg_id = 0
    conn = None
    with REQ_LOCK:
        entry = ACTIVE_REQUESTS.pop(hp, None)
        if entry:
            entry["closed"] = True
            sock_to_cancel = entry.get("sock")
            reg_id = entry.get("reg_id", 0)
            conn = entry.get("conn")
    if sock_to_cancel is not None:
        try:
            sock_to_cancel.sendall(b"CANCEL\n")
        except OSError:
            pass
        try:
            sock_to_cancel.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
    if reg_id and conn:
        try:
            GIO_LIB.g_dbus_connection_unregister_object(conn, reg_id)
        except Exception:
            pass


@SIGNAL_CB
def on_name_owner_changed(conn, sender_name, obj_path, iface_name, signal_name, params, user_data):
    if not params or GLIB_LIB.g_variant_n_children(params) < 3:
        return
    v_name = GLIB_LIB.g_variant_get_child_value(params, 0)
    v_new = GLIB_LIB.g_variant_get_child_value(params, 2)
    try:
        nb = GLIB_LIB.g_variant_get_string(v_name, None)
        newb = GLIB_LIB.g_variant_get_string(v_new, None)
        name = nb.decode("utf-8", errors="ignore") if nb else ""
        new_owner = newb.decode("utf-8", errors="ignore") if newb else ""
    finally:
        GLIB_LIB.g_variant_unref(v_name)
        GLIB_LIB.g_variant_unref(v_new)
    if new_owner or not name:
        return
    with REQ_LOCK:
        dead_handles = [
            hp for hp, ent in ACTIVE_REQUESTS.items()
            if ent.get("sender") == name
        ]
    for hp in dead_handles:
        cancel_active_request(hp)


@METHOD_CB
def on_request_method(conn, sender, obj_path, iface_name, method_name, params, invocation, user_data):
    m = method_name.decode("utf-8", errors="ignore") if method_name else ""
    hp = obj_path.decode("utf-8", errors="ignore") if obj_path else ""
    if m == "Close":
        cancel_active_request(hp)
    GIO_LIB.g_dbus_method_invocation_return_value(invocation, None)


@GET_PROP_CB
def on_empty_get_prop(conn, sender, obj_path, iface_name, prop_name, err, user_data):
    return None


@SET_PROP_CB
def on_set_prop(conn, sender, obj_path, iface_name, prop_name, value, err, user_data):
    return 0


REQUEST_VTABLE = GDBusInterfaceVTable(on_request_method, on_empty_get_prop, on_set_prop)


@METHOD_CB
def on_openuri_method(conn, sender, obj_path, iface_name, method_name, params, invocation, user_data):
    m = method_name.decode("utf-8", errors="ignore") if method_name else ""
    snd = sender.decode("utf-8", errors="ignore") if sender else ""
    v_opts = GLIB_LIB.g_variant_get_child_value(params, 2)
    tok = ""
    if v_opts:
        vt = GLIB_LIB.g_variant_lookup_value(v_opts, b"handle_token", None)
        if vt:
            tok = gv_read_bytestring_or_str(vt).strip()
            GLIB_LIB.g_variant_unref(vt)
        GLIB_LIB.g_variant_unref(v_opts)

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

    handle_path = make_handle_path(snd, tok)
    child = GLIB_LIB.g_variant_new_object_path(handle_path.encode("utf-8"))
    arr = (c_void_p * 1)(child)
    tup = GLIB_LIB.g_variant_new_tuple(arr, 1)
    GIO_LIB.g_dbus_method_invocation_return_value(invocation, tup)
    # Emit async Response(0, {}) for callers awaiting OpenURI Request completion
    sender_b = sender if sender else b""
    threading.Thread(
        target=emit_request_response,
        args=(conn, sender_b, handle_path, 0, []),
        daemon=True,
    ).start()


@METHOD_CB
def on_filechooser_method(conn, sender, obj_path, iface_name, method_name, params, invocation, user_data):
    m = method_name.decode("utf-8", errors="ignore") if method_name else ""
    snd = sender.decode("utf-8", errors="ignore") if sender else ""
    sender_b = sender if sender else b""

    v_title = GLIB_LIB.g_variant_get_child_value(params, 1)
    v_opts = GLIB_LIB.g_variant_get_child_value(params, 2)
    try:
        tb = GLIB_LIB.g_variant_get_string(v_title, None)
        title = tb.decode("utf-8", errors="replace").strip() if tb else ""
        opts = parse_filechooser_options(v_opts)
    finally:
        GLIB_LIB.g_variant_unref(v_title)
        GLIB_LIB.g_variant_unref(v_opts)

    handle_path = make_handle_path(snd, opts["handle_token"])
    reg_id = GIO_LIB.g_dbus_connection_register_object(
        conn,
        handle_path.encode("utf-8"),
        REQUEST_IFACE,
        ctypes.byref(REQUEST_VTABLE),
        None,
        None,
        None,
    )
    with REQ_LOCK:
        ACTIVE_REQUESTS[handle_path] = {
            "reg_id": reg_id,
            "conn": conn,
            "sender": snd,
            "sock": None,
            "closed": False,
        }

    # Return handle immediately so GLib MainLoop stays 100% responsive while Win98 dialog is open
    child = GLIB_LIB.g_variant_new_object_path(handle_path.encode("utf-8"))
    arr = (c_void_p * 1)(child)
    tup = GLIB_LIB.g_variant_new_tuple(arr, 1)
    GIO_LIB.g_dbus_method_invocation_return_value(invocation, tup)

    init_dir = opts["current_folder"]
    init_name = opts["current_name"]
    if not init_dir and opts["current_file"]:
        init_dir = os.path.dirname(opts["current_file"])
        if not init_name:
            init_name = os.path.basename(opts["current_file"])

    save_files_list = opts["files"] if m == "SaveFiles" else []
    if m == "SaveFile":
        op_s = "save"
        default_title = "Save As"
    elif m == "SaveFiles" or opts["directory"]:
        op_s = "dir"
        default_title = "Select Destination Folder" if m == "SaveFiles" else "Select Folder"
    else:
        op_s = "open"
        default_title = "Open"

    pick_payload = {
        "op": op_s,
        "title": title or default_title,
        "init_dir": init_dir,
        "init_name": init_name,
        "multiple": bool(opts["multiple"]) if op_s == "open" else False,
        "overwrite": True,
        "filters": opts["filters"],
    }

    def _worker():
        status, host_paths = query_trayd_file_pick(handle_path, pick_payload)
        uris: list[str] = []
        if status == 0 and host_paths:
            if m == "SaveFiles" and save_files_list:
                base_dir = host_paths[0]
                for fn in save_files_list:
                    clean_fn = os.path.basename(fn.replace("\\", "/"))
                    if clean_fn and clean_fn not in (".", ".."):
                        uris.append(path_to_file_uri(os.path.join(base_dir, clean_fn)))
            else:
                uris = [path_to_file_uri(p) for p in host_paths]
        emit_request_response(conn, sender_b, handle_path, status, uris)

    threading.Thread(target=_worker, daemon=True).start()


@GET_PROP_CB
def on_version_get_prop(conn, sender, obj_path, iface_name, prop_name, err, user_data):
    if prop_name == b"version":
        return GLIB_LIB.g_variant_new_uint32(3)
    return None


OPENURI_VTABLE = GDBusInterfaceVTable(on_openuri_method, on_version_get_prop, on_set_prop)
FILECHOOSER_VTABLE = GDBusInterfaceVTable(on_filechooser_method, on_version_get_prop, on_set_prop)


@BUS_ACQ_CB
def on_bus_acquired(conn, name, user_data):
    GIO_LIB.g_dbus_connection_register_object(
        conn, b"/org/freedesktop/portal/desktop", OPENURI_IFACE,
        ctypes.byref(OPENURI_VTABLE), None, None, None
    )
    GIO_LIB.g_dbus_connection_register_object(
        conn, b"/org/freedesktop/portal/desktop", FILECHOOSER_IFACE,
        ctypes.byref(FILECHOOSER_VTABLE), None, None, None
    )
    GIO_LIB.g_dbus_connection_signal_subscribe(
        conn,
        b"org.freedesktop.DBus",
        b"org.freedesktop.DBus",
        b"NameOwnerChanged",
        b"/org/freedesktop/DBus",
        None,
        0,
        on_name_owner_changed,
        None,
        None,
    )


@NAME_ACQ_CB
def on_name_acquired(conn, name, user_data):
    sys.stderr.write("[portal-xdg-openuri] Acquired org.freedesktop.portal.Desktop (OpenURI + Win98 FileChooser v3)\n")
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
