#!/usr/bin/env python3
r"""
/usr/local/bin/portal-trayd - Host System Tray, Wi-Fi Picker, Notifications & System Monitor Daemon
                              (#27 System Tray, #29 Notifications, #32 Host System Monitor)

Provides:
  1. D-Bus org.kde.StatusNotifierWatcher (and org.freedesktop.StatusNotifierWatcher)
     + com.canonical.dbusmenu menu proxy on /run/win98-appliance/portal-dbus.sock
     so Linux apps (Discord, Steam, Chromium, OBS, etc.) show crisp 16x16 icons and
     native right-click menus directly in the Windows 98 SE system tray!
  2. D-Bus org.freedesktop.Notifications server forwarding Linux notifications
     (with 32x32 converted icons & click-to-focus) to Win98 classic popup toasts.
  3. Built-in Host Status Tray Icons:
     - Network & Wi-Fi Picker (iwd/iwctl + NetworkManager/nmcli fallback)
     - PipeWire Audio Output Switcher (wpctl / pw-dump + SNDVOL32)
     - USB Hot-Plug / Safely Remove (lsusb + QEMU QMP device_add / device_del)
     - Host System Monitor & Process Manager (CPU/RAM/GPU telemetry + process kill)
  4. Binary TCP server on 127.0.0.1:9900 talking to Win98 C:\TOOLS\TRAY98.EXE.
"""
import ctypes
import glob
import json
import os
import re
import socket
import struct
import subprocess
import sys
import threading
import time
import zlib

# =============================================================================
# Protocol Constants (must match drivers/portal98/tray_proto.h bit-for-bit!)
# =============================================================================
TRAY_MAGIC = 0x59415254  # 'TRAY'
TRAY_PORT = int(os.environ.get("WIN98_TRAY_PORT", "9900"))
RUN_DIR = "/run/win98-appliance"
BRIDGE_SOCK = os.path.join(RUN_DIR, "win98-bridge.sock")
QMP_SOCK = os.path.join(RUN_DIR, "qmp.sock")
CTRL_SOCK = os.path.join(RUN_DIR, "portal-tray.sock")
SCHED_CONF = os.path.join(RUN_DIR, "portal-sched.conf")

TRAY_ID_HOST_NET = 1
TRAY_ID_HOST_AUDIO = 2
TRAY_ID_HOST_USB = 3
TRAY_ID_HOST_SYSMON = 4
TRAY_ID_LINUX_BASE = 100

TKIND_HOST_NET = 0
TKIND_HOST_AUDIO = 1
TKIND_HOST_USB = 2
TKIND_HOST_SYSMON = 3
TKIND_LINUX_SNI = 4

TMSG_ICON_SET = 1
TMSG_ICON_DEL = 2
TMSG_MENU_SHOW = 3
TMSG_NOTIFY = 4
TMSG_WIFI_STATE = 5
TMSG_SYSMON_DATA = 6
TMSG_ACTION_RESULT = 7
TMSG_OPEN_DIALOG = 8
TMSG_CLIP_IMG = 9
TMSG_GET_FG_RECT = 10

TMSG_HELLO = 100
TMSG_ICON_CLICK = 101
TMSG_MENU_SELECT = 102
TMSG_NOTIFY_CLICK = 103
TMSG_WIFI_REQ = 104
TMSG_SYSMON_REQ = 105
TMSG_FG_RECT = 106

TCLICK_LEFT = 0
TCLICK_RIGHT = 1
TCLICK_DBLCLICK = 2

TMENU_SEP = 0x01
TMENU_DISABLED = 0x02
TMENU_CHECKED = 0x04
TMENU_SUBMENU = 0x08

TDLG_WIFI = 1
TDLG_SYSMON = 2

TWIFI_REFRESH = 0
TWIFI_SCAN = 1
TWIFI_CONNECT = 2
TWIFI_DISCONNECT = 3
TWIFI_FORGET = 4
TWIFI_TOGGLE_POWER = 5

TSYSMON_POLL = 0
TSYSMON_KILL_TERM = 1
TSYSMON_KILL_KILL = 2
TSYSMON_FOCUS_SLOT = 3
TSYSMON_OPEN_TERM = 4
TSYSMON_SET_SCHED = 5

TSCHED_PIN_PORTAL = 0x01
TSCHED_NICE0_PORTAL = 0x02
TSCHED_VCPU_PINNED = 0x04

TSYSMON_MAX_PROCS = 64

TRES_GENERAL = 0
TRES_WIFI = 1
TRES_SYSMON = 2

ANSI_RE = re.compile(r"\x1b\[[0-9;]*[a-zA-Z]")

# Critical host processes that Host System Monitor will NEVER allow killing
PROTECTED_PROCS = {
    "qemu-system-i38", "qemu-system-x86", "win98-composito", "win98-session",
    "portal-hostd", "win98-fuse", "portal-trayd", "portal-appsync",
    "portal-xdg-open", "win98-audio-syn", "dbus-daemon", "pipewire",
    "pipewire-pulse", "wireplumber", "openbox", "Xorg", "xinit", "smbd",
    "systemd", "sshd", "bash", "sh", "python3",
}


def strip_ansi(s: str) -> str:
    return ANSI_RE.sub("", s)


def cp1252_fixed(s: str, size: int) -> bytes:
    if not s:
        return b"\x00" * size
    # Replace common Unicode punctuation cleanly before CP1252 encode
    s = (s.replace("\u2014", "-").replace("\u2013", "-")
          .replace("\u2018", "'").replace("\u2019", "'")
          .replace("\u201c", '"').replace("\u201d", '"')
          .replace("\u2026", "..."))
    b = s.encode("cp1252", errors="replace")[: size - 1]
    return b + b"\x00" * (size - len(b))


def send_unix_cmd(sock_path: str, cmd: str, timeout: float = 2.5) -> str | None:
    if not os.path.exists(sock_path):
        return None
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(timeout)
            s.connect(sock_path)
            s.sendall(cmd.encode("utf-8"))
            return s.recv(512).decode("utf-8", errors="replace").strip()
    except OSError:
        return None


# =============================================================================
# Cairo + librsvg Icon Rasterizer & Alpha-Weighted Box Resampler -> BGRA
# =============================================================================
class RsvgRect(ctypes.Structure):
    _fields_ = [
        ("x", ctypes.c_double),
        ("y", ctypes.c_double),
        ("width", ctypes.c_double),
        ("height", ctypes.c_double),
    ]


class IconRenderer:
    def __init__(self):
        self.cairo = None
        self.rsvg = None
        self.gobj = None
        self._lock = threading.Lock()
        try:
            self.cairo = ctypes.CDLL("libcairo.so.2")
            self.cairo.cairo_image_surface_create.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_int]
            self.cairo.cairo_image_surface_create.restype = ctypes.c_void_p
            self.cairo.cairo_image_surface_create_from_png.argtypes = [ctypes.c_char_p]
            self.cairo.cairo_image_surface_create_from_png.restype = ctypes.c_void_p
            self.cairo.cairo_surface_status.argtypes = [ctypes.c_void_p]
            self.cairo.cairo_surface_status.restype = ctypes.c_int
            self.cairo.cairo_image_surface_get_width.argtypes = [ctypes.c_void_p]
            self.cairo.cairo_image_surface_get_width.restype = ctypes.c_int
            self.cairo.cairo_image_surface_get_height.argtypes = [ctypes.c_void_p]
            self.cairo.cairo_image_surface_get_height.restype = ctypes.c_int
            self.cairo.cairo_image_surface_get_data.argtypes = [ctypes.c_void_p]
            self.cairo.cairo_image_surface_get_data.restype = ctypes.c_void_p
            self.cairo.cairo_image_surface_get_stride.argtypes = [ctypes.c_void_p]
            self.cairo.cairo_image_surface_get_stride.restype = ctypes.c_int
            self.cairo.cairo_surface_flush.argtypes = [ctypes.c_void_p]
            self.cairo.cairo_surface_destroy.argtypes = [ctypes.c_void_p]
            self.cairo.cairo_create.argtypes = [ctypes.c_void_p]
            self.cairo.cairo_create.restype = ctypes.c_void_p
            self.cairo.cairo_destroy.argtypes = [ctypes.c_void_p]
            self.cairo.cairo_scale.argtypes = [ctypes.c_void_p, ctypes.c_double, ctypes.c_double]
            self.cairo.cairo_set_source_surface.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_double, ctypes.c_double]
            self.cairo.cairo_get_source.argtypes = [ctypes.c_void_p]
            self.cairo.cairo_get_source.restype = ctypes.c_void_p
            self.cairo.cairo_pattern_set_filter.argtypes = [ctypes.c_void_p, ctypes.c_int]
            self.cairo.cairo_paint.argtypes = [ctypes.c_void_p]
        except OSError:
            self.cairo = None

        try:
            self.rsvg = ctypes.CDLL("librsvg-2.so.2")
            self.gobj = ctypes.CDLL("libgobject-2.0.so.0")
            self.rsvg.rsvg_handle_new_from_file.argtypes = [ctypes.c_char_p, ctypes.c_void_p]
            self.rsvg.rsvg_handle_new_from_file.restype = ctypes.c_void_p
            self.rsvg.rsvg_handle_new_from_data.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p]
            self.rsvg.rsvg_handle_new_from_data.restype = ctypes.c_void_p
            self.rsvg.rsvg_handle_render_document.argtypes = [
                ctypes.c_void_p, ctypes.c_void_p, ctypes.POINTER(RsvgRect), ctypes.c_void_p
            ]
            self.rsvg.rsvg_handle_render_document.restype = ctypes.c_int
            self.gobj.g_object_unref.argtypes = [ctypes.c_void_p]
        except OSError:
            self.rsvg = None

    def _surface_to_bgra(self, surf, size: int) -> bytes:
        self.cairo.cairo_surface_flush(surf)
        ptr = self.cairo.cairo_image_surface_get_data(surf)
        stride = self.cairo.cairo_image_surface_get_stride(surf)
        raw = ctypes.string_at(ptr, stride * size)
        out = bytearray(size * size * 4)
        for y in range(size):
            row = raw[y * stride : y * stride + size * 4]
            for x in range(size):
                b, g, r, a = row[x * 4 : x * 4 + 4]
                if 0 < a < 255:
                    r = min(255, (r * 255 + a // 2) // a)
                    g = min(255, (g * 255 + a // 2) // a)
                    b = min(255, (b * 255 + a // 2) // a)
                elif a == 0:
                    r = g = b = 0
                o = (y * size + x) * 4
                out[o] = b
                out[o + 1] = g
                out[o + 2] = r
                out[o + 3] = a
        return bytes(out)

    def render_svg(self, svg_str: str, size: int) -> bytes:
        with self._lock:
            if self.cairo and self.rsvg:
                data = svg_str.encode("utf-8")
                handle = self.rsvg.rsvg_handle_new_from_data(data, len(data), None)
                if handle:
                    surf = self.cairo.cairo_image_surface_create(0, size, size)
                    cr = self.cairo.cairo_create(surf)
                    vp = RsvgRect(0.0, 0.0, float(size), float(size))
                    ok = self.rsvg.rsvg_handle_render_document(handle, cr, ctypes.byref(vp), None)
                    bgra = self._surface_to_bgra(surf, size) if ok else None
                    self.cairo.cairo_destroy(cr)
                    self.cairo.cairo_surface_destroy(surf)
                    self.gobj.g_object_unref(handle)
                    if bgra:
                        return bgra
        return bytes([0xB0, 0x60, 0x20, 0xFF] * (size * size))

    def render_file(self, path: str, size: int) -> bytes | None:
        if not path or not os.path.isfile(path):
            return None
        low = path.lower()
        with self._lock:
            if not self.cairo:
                return None
            if low.endswith((".svg", ".svgz")):
                if not self.rsvg:
                    return None
                handle = self.rsvg.rsvg_handle_new_from_file(path.encode("utf-8"), None)
                if not handle:
                    return None
                surf = self.cairo.cairo_image_surface_create(0, size, size)
                cr = self.cairo.cairo_create(surf)
                vp = RsvgRect(0.0, 0.0, float(size), float(size))
                ok = self.rsvg.rsvg_handle_render_document(handle, cr, ctypes.byref(vp), None)
                bgra = self._surface_to_bgra(surf, size) if ok else None
                self.cairo.cairo_destroy(cr)
                self.cairo.cairo_surface_destroy(surf)
                self.gobj.g_object_unref(handle)
                return bgra
            if low.endswith(".png"):
                src = self.cairo.cairo_image_surface_create_from_png(path.encode("utf-8"))
                if not src or self.cairo.cairo_surface_status(src) != 0:
                    if src:
                        self.cairo.cairo_surface_destroy(src)
                    return None
                sw = self.cairo.cairo_image_surface_get_width(src)
                sh = self.cairo.cairo_image_surface_get_height(src)
                if sw <= 0 or sh <= 0:
                    self.cairo.cairo_surface_destroy(src)
                    return None
                dst = self.cairo.cairo_image_surface_create(0, size, size)
                cr = self.cairo.cairo_create(dst)
                self.cairo.cairo_scale(cr, float(size) / float(sw), float(size) / float(sh))
                self.cairo.cairo_set_source_surface(cr, src, 0.0, 0.0)
                pat = self.cairo.cairo_get_source(cr)
                self.cairo.cairo_pattern_set_filter(pat, 2)
                self.cairo.cairo_paint(cr)
                bgra = self._surface_to_bgra(dst, size)
                self.cairo.cairo_destroy(cr)
                self.cairo.cairo_surface_destroy(dst)
                self.cairo.cairo_surface_destroy(src)
                return bgra
        return None


def resample_to_bgra(raw: bytes, sw: int, sh: int, stride: int, channels: int,
                     fmt: str, dst_sz: int) -> bytes:
    """Alpha-weighted box-resample ARGB32_BE / RGBA / RGB into exact dst_sz x dst_sz BGRA."""
    if sw <= 0 or sh <= 0 or dst_sz <= 0:
        return bytes(dst_sz * dst_sz * 4)
    out = bytearray(dst_sz * dst_sz * 4)
    for dy in range(dst_sz):
        sy0 = (dy * sh) // dst_sz
        sy1 = max(sy0 + 1, ((dy + 1) * sh) // dst_sz)
        for dx in range(dst_sz):
            sx0 = (dx * sw) // dst_sz
            sx1 = max(sx0 + 1, ((dx + 1) * sw) // dst_sz)
            ra = rb = rg = rr = 0
            cnt = 0
            for sy in range(sy0, min(sy1, sh)):
                row_off = sy * stride
                for sx in range(sx0, min(sx1, sw)):
                    o = row_off + sx * channels
                    if o + channels > len(raw):
                        continue
                    if fmt == "argb_be":
                        a, r, g, b = raw[o], raw[o + 1], raw[o + 2], raw[o + 3]
                    elif fmt == "rgba":
                        r, g, b = raw[o], raw[o + 1], raw[o + 2]
                        a = raw[o + 3] if channels >= 4 else 255
                    else:  # bgra
                        b, g, r = raw[o], raw[o + 1], raw[o + 2]
                        a = raw[o + 3] if channels >= 4 else 255
                    rr += r * a
                    rg += g * a
                    rb += b * a
                    ra += a
                    cnt += 1
            do = (dy * dst_sz + dx) * 4
            if cnt > 0 and ra > 0:
                out[do] = min(255, rb // ra)
                out[do + 1] = min(255, rg // ra)
                out[do + 2] = min(255, rr // ra)
                out[do + 3] = min(255, ra // cnt)
    return bytes(out)


def resolve_icon_file(icon_name: str, extra_theme_path: str = "") -> str | None:
    if not icon_name:
        return None
    if icon_name.startswith("file://"):
        icon_name = icon_name[7:]
    if os.path.isabs(icon_name) and os.path.isfile(icon_name):
        return icon_name
    exts = (".png", ".svg", ".svgz")
    if extra_theme_path and os.path.isdir(extra_theme_path):
        for ext in exts:
            p = os.path.join(extra_theme_path, icon_name + ext)
            if os.path.isfile(p):
                return p
        for root, _, files in os.walk(extra_theme_path):
            for ext in exts:
                if (icon_name + ext) in files:
                    return os.path.join(root, icon_name + ext)
    if icon_name.lower() == "discord":
        for p in ("/usr/share/discord/discord.png", "/usr/share/pixmaps/discord.png"):
            if os.path.isfile(p):
                return p
    icon_roots = [
        os.path.join(os.path.expanduser("~"), ".local", "share", "icons"),
        "/usr/local/share/icons",
        "/usr/share/icons",
    ]
    if (os.environ.get("WIN98_ICON_PRIORITY") or "user").strip().lower() == "system":
        icon_roots = [
            "/usr/share/icons",
            "/usr/local/share/icons",
            os.path.join(os.path.expanduser("~"), ".local", "share", "icons"),
        ]
    for root in icon_roots:
        for th in ("hicolor", "Adwaita", "breeze", "gnome"):
            for sz in ("32x32", "48x48", "64x64", "24x24", "16x16", "256x256", "scalable"):
                for cat in ("apps", "status", "devices", "actions", "notifications"):
                    for ext in exts:
                        p = f"{root}/{th}/{sz}/{cat}/{icon_name}{ext}"
                        if os.path.isfile(p):
                            return p
    for ext in exts:
        p = f"/usr/share/pixmaps/{icon_name}{ext}"
        if os.path.isfile(p):
            return p
    return None


# =============================================================================
# Built-In Crisp 16x16 & 32x32 SVG Icon Generators
# =============================================================================
def svg_net_icon(eth_up: bool, wifi_conn: bool, signal: int) -> str:
    if eth_up:
        # Classic Win98 dual-monitor LAN icon (crisp teal/green link!)
        return """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 32 32">
          <rect x="3" y="4" width="16" height="13" rx="2" fill="#2b579a" stroke="#111" stroke-width="2"/>
          <rect x="6" y="7" width="10" height="7" fill="#3fb950"/>
          <rect x="8" y="17" width="6" height="3" fill="#888"/>
          <rect x="13" y="14" width="16" height="13" rx="2" fill="#2b579a" stroke="#111" stroke-width="2"/>
          <rect x="16" y="17" width="10" height="7" fill="#58d5ff"/>
          <rect x="18" y="27" width="6" height="3" fill="#888"/>
        </svg>"""
    if wifi_conn:
        c1 = "#3fb950" if signal >= 20 else "#666"
        c2 = "#3fb950" if signal >= 50 else "#666"
        c3 = "#3fb950" if signal >= 75 else "#666"
        return f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 32 32">
          <rect x="1" y="1" width="30" height="30" rx="5" fill="#162030" stroke="#0b111a" stroke-width="2"/>
          <path d="M5 13 Q16 3 27 13" fill="none" stroke="{c3}" stroke-width="3.2" stroke-linecap="round"/>
          <path d="M9 18 Q16 11 23 18" fill="none" stroke="{c2}" stroke-width="3.2" stroke-linecap="round"/>
          <path d="M13 23 Q16 19 19 23" fill="none" stroke="{c1}" stroke-width="3.2" stroke-linecap="round"/>
          <circle cx="16" cy="26.5" r="2.2" fill="#58d5ff"/>
        </svg>"""
    return """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 32 32">
      <rect x="3" y="5" width="20" height="16" rx="2" fill="#555" stroke="#111" stroke-width="2"/>
      <rect x="6" y="8" width="14" height="10" fill="#222"/>
      <circle cx="23" cy="23" r="8" fill="#d92b2b" stroke="#fff" stroke-width="1.5"/>
      <line x1="19" y1="19" x2="27" y2="27" stroke="#fff" stroke-width="2.5" stroke-linecap="round"/>
      <line x1="27" y1="19" x2="19" y2="27" stroke="#fff" stroke-width="2.5" stroke-linecap="round"/>
    </svg>"""


def svg_audio_switcher_icon(muted: bool) -> str:
    if muted:
        return """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 32 32">
          <rect x="2" y="2" width="28" height="28" rx="5" fill="#253042" stroke="#101720" stroke-width="2"/>
          <path d="M8 20 V15 A8 8 0 0 1 24 15 V20" fill="none" stroke="#9aa7b8" stroke-width="3"/>
          <rect x="6" y="18" width="5" height="8" rx="2" fill="#9aa7b8"/>
          <rect x="21" y="18" width="5" height="8" rx="2" fill="#9aa7b8"/>
          <line x1="6" y1="6" x2="26" y2="26" stroke="#ff4d4f" stroke-width="3.2" stroke-linecap="round"/>
        </svg>"""
    return """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 32 32">
      <rect x="2" y="2" width="28" height="28" rx="5" fill="#1b3a5c" stroke="#0d1f33" stroke-width="2"/>
      <path d="M8 20 V15 A8 8 0 0 1 24 15 V20" fill="none" stroke="#ffd24c" stroke-width="3"/>
      <rect x="5.5" y="17.5" width="5.5" height="8.5" rx="2" fill="#58d5ff" stroke="#0d1f33" stroke-width="1.2"/>
      <rect x="21" y="17.5" width="5.5" height="8.5" rx="2" fill="#58d5ff" stroke="#0d1f33" stroke-width="1.2"/>
    </svg>"""


def svg_usb_icon() -> str:
    return """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 32 32">
      <rect x="2" y="12" width="28" height="17" rx="3" fill="#c8d0d8" stroke="#333" stroke-width="2"/>
      <rect x="6" y="16" width="20" height="4" fill="#444"/>
      <polygon points="16,2 25,12 20,12 20,21 12,21 12,12 7,12" fill="#2ea043" stroke="#114d20" stroke-width="1.5"/>
    </svg>"""


def make_sysmon_cpu_bgra16(cpu_pct: int) -> bytes:
    """Classic Win98 Task Manager green-bar CPU gauge (crisp pixel-exact 16x16 BGRA)."""
    out = bytearray(16 * 16 * 4)
    fill_rows = max(1, min(12, int((cpu_pct * 12 + 50) // 100))) if cpu_pct > 0 else 0
    for y in range(16):
        for x in range(16):
            o = (y * 16 + x) * 4
            if x == 0 or y == 0:
                b, g, r, a = 128, 128, 128, 255  # Win98 sunken top-left bevel
            elif x == 15 or y == 15:
                b, g, r, a = 240, 240, 240, 255  # Win98 sunken bottom-right bevel
            elif x == 1 or y == 1 or x == 14 or y == 14:
                b, g, r, a = 16, 16, 16, 255     # black inner frame
            else:
                row_from_bot = 13 - y
                if row_from_bot < fill_rows and (y % 2 == 0 or fill_rows >= 10):
                    if row_from_bot >= 10:
                        b, g, r, a = 40, 200, 255, 255  # yellow/orange high load
                    else:
                        b, g, r, a = 40, 235, 40, 255   # classic bright green
                else:
                    b, g, r, a = 16, 56, 16, 255        # classic dark green grid
            out[o], out[o + 1], out[o + 2], out[o + 3] = b, g, r, a
    return bytes(out)


SVG_NOTIFY_BELL = """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
  <rect x="4" y="4" width="56" height="56" rx="10" fill="#1f6feb" stroke="#0d3b66" stroke-width="3"/>
  <path d="M32 14 C23 14 18 21 18 30 L18 41 L13 46 L51 46 L46 41 L46 30 C46 21 41 14 32 14 Z" fill="#ffd24c" stroke="#7a5200" stroke-width="2.5"/>
  <circle cx="32" cy="51" r="4.5" fill="#ffd24c" stroke="#7a5200" stroke-width="2"/>
</svg>"""

SVG_CAMERA = """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
  <rect x="4" y="4" width="56" height="56" rx="10" fill="#1b6f5c" stroke="#0d3b30" stroke-width="3"/>
  <path d="M12 22 L21 22 L25 16 L39 16 L43 22 L52 22 L52 48 L12 48 Z" fill="#e6edf3" stroke="#1f2933" stroke-width="2.5" stroke-linejoin="round"/>
  <circle cx="32" cy="35" r="9.5" fill="#2563eb" stroke="#1f2933" stroke-width="2.5"/>
  <circle cx="32" cy="35" r="4.5" fill="#93c5fd"/>
  <circle cx="45" cy="27" r="2.2" fill="#ef4444"/>
</svg>"""

SVG_UPDATE_ICON = """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
  <rect x="4" y="4" width="56" height="56" rx="10" fill="#1a5fb4" stroke="#0b2e59" stroke-width="3"/>
  <polygon points="32,12 50,32 39,32 39,50 25,50 25,32 14,32" fill="#4ade80" stroke="#0d4a26" stroke-width="2.5" stroke-linejoin="round"/>
</svg>"""

SVG_CRASH_ICON = """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
  <rect x="4" y="4" width="56" height="56" rx="10" fill="#7f1d1d" stroke="#450a0a" stroke-width="3"/>
  <polygon points="32,11 54,50 10,50" fill="#facc15" stroke="#1f2937" stroke-width="3" stroke-linejoin="round"/>
  <rect x="29.5" y="23" width="5" height="14" rx="2" fill="#1f2937"/>
  <circle cx="32" cy="43" r="3" fill="#1f2937"/>
</svg>"""


def _png_chunk(tag: bytes, data: bytes) -> bytes:
    crc = zlib.crc32(tag)
    crc = zlib.crc32(data, crc) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)


def write_rgb24_png(path: str, w: int, h: int, rgb: bytes | bytearray | memoryview) -> None:
    stride = w * 3
    mv = memoryview(rgb)
    scanlines = bytearray((stride + 1) * h)
    dst_stride = stride + 1
    for y in range(h):
        o = y * dst_stride
        scanlines[o] = 0
        scanlines[o + 1 : o + dst_stride] = mv[y * stride : (y + 1) * stride]
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    idat = zlib.compress(scanlines, level=1)
    tmp_path = path + ".tmp"
    with open(tmp_path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(_png_chunk(b"IHDR", ihdr))
        f.write(_png_chunk(b"IDAT", idat))
        f.write(_png_chunk(b"IEND", b""))
    os.replace(tmp_path, path)


def crop_rgb24(rgb: bytes | bytearray, w: int, h: int,
               x0: int, y0: int, x1: int, y1: int) -> tuple[int, int, bytearray]:
    x0 = max(0, min(w - 1, x0))
    y0 = max(0, min(h - 1, y0))
    x1 = max(x0 + 1, min(w, x1))
    y1 = max(y0 + 1, min(h, y1))
    cw = x1 - x0
    ch = y1 - y0
    if x0 == 0 and y0 == 0 and cw == w and ch == h:
        return w, h, bytearray(rgb)
    out = bytearray(cw * ch * 3)
    mv = memoryview(rgb)
    s_stride = w * 3
    d_stride = cw * 3
    xoff = x0 * 3
    for y in range(ch):
        so = (y0 + y) * s_stride + xoff
        do = y * d_stride
        out[do : do + d_stride] = mv[so : so + d_stride]
    return cw, ch, out


def downscale_bgr24_half(w: int, h: int, bgr: bytearray) -> tuple[int, int, bytearray]:
    nw = max(1, w // 2)
    nh = max(1, h // 2)
    out = bytearray(nw * nh * 3)
    s_stride = w * 3
    d_stride = nw * 3
    mv = memoryview(bgr)
    for y in range(nh):
        row = mv[(y * 2) * s_stride : (y * 2) * s_stride + nw * 6]
        do = y * d_stride
        out[do + 0 : do + d_stride : 3] = row[0::6]
        out[do + 1 : do + d_stride : 3] = row[1::6]
        out[do + 2 : do + d_stride : 3] = row[2::6]
    return nw, nh, out


# =============================================================================
# Host Telemetry & Control Backends (Network/Wi-Fi, PipeWire Audio, USB, SysMon)
# =============================================================================
def run_cmd(argv: list[str], timeout: float = 4.0) -> tuple[int, str]:
    try:
        p = subprocess.run(argv, capture_output=True, text=True, timeout=timeout)
        return p.returncode, (p.stdout or "") + (p.stderr or "")
    except Exception as e:
        return 1, str(e)


class HostNetworkBackend:
    def __init__(self):
        self.has_iwctl = bool(self._which("iwctl"))
        self.has_nmcli = bool(self._which("nmcli"))
        self.scanning = False
        self.last_status = "Ready"
        self.last_wifi_connected = False
        self.last_wifi_ssid = ""

    @staticmethod
    def _which(name: str) -> str | None:
        for d in ("/usr/bin", "/usr/sbin", "/bin", "/sbin", "/usr/local/bin"):
            p = os.path.join(d, name)
            if os.path.isfile(p) and os.access(p, os.X_OK):
                return p
        return None

    def get_ip_map(self) -> dict[str, tuple[bool, str]]:
        res = {}
        rc, out = run_cmd(["ip", "-4", "-o", "addr", "show"])
        if rc == 0:
            for line in out.splitlines():
                parts = line.split()
                if len(parts) >= 4:
                    iface = parts[1]
                    ip = parts[3].split("/")[0]
                    res[iface] = (True, ip)
        rc2, out2 = run_cmd(["ip", "-br", "link", "show"])
        if rc2 == 0:
            for line in out2.splitlines():
                parts = line.split()
                if len(parts) >= 2:
                    iface, state = parts[0], parts[1]
                    up = (state == "UP")
                    if iface not in res:
                        res[iface] = (up, "")
                    else:
                        res[iface] = (up or bool(res[iface][1]), res[iface][1])
        return res

    def find_wifi_iface(self, ip_map: dict[str, tuple[bool, str]]) -> str:
        for iface in sorted(ip_map.keys()):
            if iface.startswith(("wl", "wlan")):
                return iface
        for p in sorted(glob.glob("/sys/class/net/*/wireless")):
            return os.path.basename(os.path.dirname(p))
        return ""

    def find_eth_iface(self, ip_map: dict[str, tuple[bool, str]]) -> tuple[str, bool, str]:
        best = ("", False, "")
        for iface, (up, ip) in sorted(ip_map.items()):
            if iface == "lo" or iface.startswith(("wl", "wlan", "docker", "br-", "virbr", "tailscale", "wg", "tun")):
                continue
            if up and ip:
                return (iface, True, ip)
            if not best[0]:
                best = (iface, up, ip)
        return best

    def query_state(self) -> dict:
        ip_map = self.get_ip_map()
        eth_if, eth_up, eth_ip = self.find_eth_iface(ip_map)
        wifi_if = self.find_wifi_iface(ip_map)
        wifi_present = bool(wifi_if)
        wifi_powered = False
        wifi_connected = False
        wifi_ssid = ""
        wifi_ip = ip_map.get(wifi_if, (False, ""))[1] if wifi_if else ""
        nets = []
        known_ssids = set()

        if wifi_present and self.has_iwctl:
            rc, out = run_cmd(["iwctl", "device", "list"])
            if rc == 0:
                for line in strip_ansi(out).splitlines():
                    if wifi_if in line:
                        wifi_powered = (" on " in f" {line} ")
            rc, out = run_cmd(["iwctl", "known-networks", "list"])
            if rc == 0:
                for line in strip_ansi(out).splitlines()[4:]:
                    s = line.strip()
                    if not s or s.startswith("---"):
                        continue
                    cols = re.split(r"\s{2,}", s)
                    if cols and cols[0]:
                        known_ssids.add(cols[0].strip())
            rc, out = run_cmd(["iwctl", "station", wifi_if, "show"])
            if rc == 0:
                for line in strip_ansi(out).splitlines():
                    low = line.lower()
                    if "state" in low and "connected" in low and "disconnected" not in low:
                        wifi_connected = True
                    if "connected network" in low:
                        parts = re.split(r"\s{2,}", line.strip())
                        if len(parts) >= 2:
                            wifi_ssid = parts[-1].strip()
                    if "scanning" in low:
                        self.scanning = ("yes" in low)
            rc, out = run_cmd(["iwctl", "station", wifi_if, "get-networks"])
            if rc == 0:
                for line in strip_ansi(out).splitlines()[4:]:
                    raw = line.rstrip()
                    if not raw.strip() or raw.strip().startswith("---"):
                        continue
                    is_conn = raw.lstrip().startswith(">")
                    clean = raw.lstrip("> ").strip()
                    cols = re.split(r"\s{2,}", clean)
                    if not cols:
                        continue
                    ssid = cols[0].strip()
                    sec_raw = cols[1].strip().lower() if len(cols) >= 2 else "open"
                    sig_raw = cols[2].strip() if len(cols) >= 3 else "**"
                    sec = "WPA2/PSK" if "psk" in sec_raw else ("802.1X" if "8021x" in sec_raw else "Open")
                    stars = sig_raw.count("*")
                    sig = {4: 95, 3: 75, 2: 50, 1: 25}.get(stars, 15)
                    if is_conn:
                        wifi_connected = True
                        if not wifi_ssid:
                            wifi_ssid = ssid
                    nets.append({
                        "ssid": ssid,
                        "security": sec,
                        "signal": sig,
                        "connected": 1 if (is_conn or (wifi_connected and ssid == wifi_ssid)) else 0,
                        "known": 1 if ssid in known_ssids else 0,
                    })
        elif wifi_present and self.has_nmcli:
            rc, out = run_cmd(["nmcli", "-t", "-f", "IN-USE,SSID,SECURITY,SIGNAL", "dev", "wifi", "list"])
            if rc == 0:
                wifi_powered = True
                for line in out.splitlines():
                    parts = line.split(":")
                    if len(parts) >= 4 and parts[1]:
                        is_c = (parts[0] == "*")
                        ssid = parts[1]
                        if is_c:
                            wifi_connected = True
                            wifi_ssid = ssid
                        nets.append({
                            "ssid": ssid,
                            "security": parts[2] or "Open",
                            "signal": int(parts[3] or "50"),
                            "connected": 1 if is_c else 0,
                            "known": 0,
                        })

        nets.sort(key=lambda n: (-n["connected"], -n["signal"], n["ssid"].lower()))
        best_sig = max((n["signal"] for n in nets if n["connected"]), default=75) if wifi_connected else 0
        return {
            "eth_up": eth_up,
            "eth_iface": eth_if,
            "eth_ip": eth_ip,
            "wifi_present": wifi_present,
            "wifi_iface": wifi_if,
            "wifi_powered": wifi_powered,
            "wifi_connected": wifi_connected,
            "wifi_ssid": wifi_ssid,
            "wifi_ip": wifi_ip,
            "wifi_signal": best_sig,
            "scanning": self.scanning,
            "status_text": self.last_status,
            "nets": nets[:24],
        }

    def handle_req(self, op: int, ssid: str, passphrase: str) -> tuple[bool, str]:
        st = self.query_state()
        w = st["wifi_iface"]
        if not w:
            self.last_status = "No Wi-Fi adapter detected on host"
            return False, self.last_status

        if op == TWIFI_REFRESH:
            self.last_status = "Network list refreshed"
            return True, self.last_status
        if op == TWIFI_SCAN:
            if self.has_iwctl:
                run_cmd(["iwctl", "station", w, "scan"], timeout=5.0)
            elif self.has_nmcli:
                run_cmd(["nmcli", "dev", "wifi", "rescan"], timeout=5.0)
            time.sleep(1.0)
            self.last_status = "Wi-Fi scan completed"
            return True, self.last_status
        if op == TWIFI_CONNECT:
            if not ssid:
                self.last_status = "Select a Wi-Fi network first"
                return False, self.last_status
            if self.has_iwctl:
                cmd = ["iwctl"]
                if passphrase:
                    cmd += ["--passphrase", passphrase]
                cmd += ["station", w, "connect", ssid]
                rc, out = run_cmd(cmd, timeout=15.0)
            elif self.has_nmcli:
                cmd = ["nmcli", "dev", "wifi", "connect", ssid]
                if passphrase:
                    cmd += ["password", passphrase]
                rc, out = run_cmd(cmd, timeout=15.0)
            else:
                return False, "Neither iwctl nor nmcli installed"
            clean = strip_ansi(out).strip().splitlines()
            msg = clean[-1][:120] if clean else ("Connected" if rc == 0 else "Connection failed")
            if rc == 0:
                self.last_status = f"Connected to {ssid}"
                return True, self.last_status
            self.last_status = f"Failed: {msg}"
            return False, self.last_status
        if op == TWIFI_DISCONNECT:
            if self.has_iwctl:
                rc, _ = run_cmd(["iwctl", "station", w, "disconnect"], timeout=6.0)
            elif self.has_nmcli:
                rc, _ = run_cmd(["nmcli", "dev", "disconnect", w], timeout=6.0)
            else:
                rc = 1
            self.last_status = "Disconnected Wi-Fi" if rc == 0 else "Disconnect failed"
            return rc == 0, self.last_status
        if op == TWIFI_FORGET:
            if not ssid:
                return False, "Select a network to forget"
            if self.has_iwctl:
                rc, _ = run_cmd(["iwctl", "known-networks", ssid, "forget"], timeout=5.0)
            elif self.has_nmcli:
                rc, _ = run_cmd(["nmcli", "con", "delete", ssid], timeout=5.0)
            else:
                rc = 1
            self.last_status = f"Forgot {ssid}" if rc == 0 else f"Could not forget {ssid}"
            return rc == 0, self.last_status
        if op == TWIFI_TOGGLE_POWER:
            want = "off" if st["wifi_powered"] else "on"
            if self.has_iwctl:
                rc, _ = run_cmd(["iwctl", "device", w, "set-property", "Powered", want], timeout=5.0)
            elif self.has_nmcli:
                rc, _ = run_cmd(["nmcli", "radio", "wifi", want], timeout=5.0)
            else:
                rc = 1
            self.last_status = f"Wi-Fi radio turned {want}" if rc == 0 else "Radio toggle failed"
            return rc == 0, self.last_status
        return False, "Unknown Wi-Fi action"


class HostAudioBackend:
    def query_sinks(self) -> tuple[list[dict], bool]:
        sinks = []
        default_name = ""
        muted = False
        rc, out = run_cmd(["pw-dump"], timeout=3.0)
        if rc != 0:
            return sinks, muted
        try:
            objs = json.loads(out)
        except Exception:
            return sinks, muted
        for o in objs:
            if o.get("type") == "PipeWire:Interface:Metadata":
                for m in o.get("metadata", []):
                    if m.get("key") == "default.audio.sink":
                        val = m.get("value", {})
                        if isinstance(val, dict):
                            default_name = val.get("name", "")
        for o in objs:
            if o.get("type") != "PipeWire:Interface:Node":
                continue
            info = o.get("info", {})
            props = info.get("props", {})
            if props.get("media.class") != "Audio/Sink":
                continue
            nid = int(o.get("id", 0))
            name = props.get("node.name", "")
            desc = props.get("node.description") or props.get("node.nick") or name
            is_def = (name == default_name) if default_name else (len(sinks) == 0)
            if is_def:
                rc2, vol_out = run_cmd(["wpctl", "get-volume", "@DEFAULT_AUDIO_SINK@"], timeout=2.0)
                if rc2 == 0 and "MUTED" in vol_out:
                    muted = True
            sinks.append({"id": nid, "name": desc[:54], "is_default": is_def})
        return sinks, muted


class HostUsbBackend:
    HID_SKIP_CLASSES = ("Hub", "Keyboard", "Mouse", "Linux Foundation")

    def __init__(self):
        self._last_sysfs_sig = None
        self._cached_result = ([], [])

    @staticmethod
    def _usb_sysfs_sig() -> tuple:
        devs = []
        try:
            for d in sorted(glob.glob("/sys/bus/usb/devices/*")):
                vp = os.path.join(d, "idVendor")
                pp = os.path.join(d, "idProduct")
                if os.path.isfile(vp) and os.path.isfile(pp):
                    try:
                        devs.append((os.path.basename(d), open(vp).read().strip(), open(pp).read().strip()))
                    except OSError:
                        pass
        except OSError:
            pass
        return tuple(devs)

    def query_devices(self, force: bool = True) -> tuple[list[dict], list[dict]]:
        sig = self._usb_sysfs_sig()
        if not force and self._last_sysfs_sig is not None and sig == self._last_sysfs_sig:
            return self._cached_result
        attached = []
        if os.path.exists(QMP_SOCK):
            try:
                with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
                    s.settimeout(2.0)
                    s.connect(QMP_SOCK)
                    s.recv(4096)
                    s.sendall(b'{"execute":"qmp_capabilities"}\n')
                    s.recv(4096)
                    s.sendall(b'{"execute":"human-monitor-command","arguments":{"command-line":"info usb"}}\n')
                    ret = json.loads(s.recv(8192).decode(errors="replace")).get("return", "")
                    for line in ret.splitlines():
                        # e.g. "  Device 0.1, Port 1, Speed 480 Mb/s, Product ..., ID: usb_1234_5678"
                        m = re.search(r"ID:\s*(\S+)", line)
                        pm = re.search(r"Product\s+([^,]+)", line)
                        if m:
                            did = m.group(1)
                            prod = pm.group(1).strip() if pm else did
                            if not did.startswith("usb_kbd") and "Hub" not in prod:
                                attached.append({"qmp_id": did, "label": prod[:48]})
            except Exception:
                pass

        pluggable = []
        rc, out = run_cmd(["lsusb"], timeout=2.0)
        if rc == 0:
            for line in out.splitlines():
                m = re.match(r"Bus\s+\d+\s+Device\s+\d+:\s+ID\s+([0-9a-fA-F]{4}):([0-9a-fA-F]{4})\s*(.*)", line)
                if not m:
                    continue
                vid, pid, desc = m.group(1).lower(), m.group(2).lower(), m.group(3).strip()
                if any(k.lower() in desc.lower() for k in self.HID_SKIP_CLASSES):
                    continue
                if "root hub" in desc.lower() or "hub" in desc.lower() or "bluetooth" in desc.lower():
                    continue
                qmp_id = f"usb_{vid}_{pid}"
                if any(a["qmp_id"] == qmp_id for a in attached):
                    continue
                pluggable.append({"vid": vid, "pid": pid, "qmp_id": qmp_id, "label": (desc or f"{vid}:{pid}")[:48]})
        self._last_sysfs_sig = sig
        self._cached_result = (attached, pluggable)
        return attached, pluggable

    def qmp_exec(self, payload: dict) -> tuple[bool, str]:
        if not os.path.exists(QMP_SOCK):
            return False, "QMP socket unavailable"
        try:
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
                s.settimeout(3.0)
                s.connect(QMP_SOCK)
                s.recv(4096)
                s.sendall(b'{"execute":"qmp_capabilities"}\n')
                s.recv(4096)
                s.sendall((json.dumps(payload) + "\n").encode())
                resp = json.loads(s.recv(4096).decode(errors="replace"))
                if "error" in resp:
                    return False, resp["error"].get("desc", "QMP error")
                return True, "OK"
        except Exception as e:
            return False, str(e)


class HostSysMonBackend:
    def __init__(self):
        self._prev_total = 0
        self._prev_idle = 0
        self._prev_proc_ticks: dict[int, tuple[int, float]] = {}
        self._uid = os.getuid()
        try:
            self._clk_tck = float(os.sysconf("SC_CLK_TCK"))
        except Exception:
            self._clk_tck = 100.0
        try:
            self._page_kb = os.sysconf("SC_PAGE_SIZE") // 1024
        except Exception:
            self._page_kb = 4
        self.cpu_model = self._read_cpu_model()
        self.gpu_model = self._read_gpu_model()
        self._cached_gpu = (self.gpu_model, 0, 0, 0, 0, 0)
        self._gpu_sampled_once = False
        self._sched_lock = threading.Lock()
        self._sample_lock = threading.Lock()
        self._last_cpu_x10 = 0

    @staticmethod
    def _parse_cpu_list(raw: str) -> list[int]:
        out: set[int] = set()
        for part in (raw or "").strip().split(","):
            part = part.strip()
            if not part:
                continue
            if "-" in part:
                try:
                    a, b = map(int, part.split("-", 1))
                    out.update(range(a, b + 1))
                except ValueError:
                    pass
            else:
                try:
                    out.add(int(part))
                except ValueError:
                    pass
        return sorted(out)

    @classmethod
    def _online_cpus(cls) -> list[int]:
        try:
            cpus = cls._parse_cpu_list(open("/sys/devices/system/cpu/online", "r", encoding="utf-8").read())
            if cpus:
                return cpus
        except OSError:
            pass
        return list(range(os.cpu_count() or 1))

    @classmethod
    def _default_host_cpus(cls, all_cpus: list[int], vcpu_core: int) -> list[int]:
        if len(all_cpus) < 2 or vcpu_core not in all_cpus:
            return list(all_cpus)
        sibs = {vcpu_core}
        try:
            raw = open(f"/sys/devices/system/cpu/cpu{vcpu_core}/topology/thread_siblings_list", "r", encoding="utf-8").read()
            sibs.update(cls._parse_cpu_list(raw))
        except OSError:
            pass
        host = [c for c in all_cpus if c not in sibs]
        if not host:
            host = [c for c in all_cpus if c != vcpu_core]
        return host or list(all_cpus)

    def _detect_live_sched_defaults(self) -> dict:
        all_cpus = self._online_cpus()
        vcpu_core = 0xFF
        vcpu_pinned = False
        pin_portal = False
        nice0_portal = True
        host_cpus = list(all_cpus)

        if len(all_cpus) >= 2:
            # Query QEMU QMP for exact vCPU thread ID so we read its true CPU affinity
            if os.path.exists(QMP_SOCK):
                try:
                    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as qs:
                        qs.settimeout(1.0)
                        qs.connect(QMP_SOCK)
                        qf = qs.makefile("rwb", buffering=0)
                        qf.readline()
                        qf.write(b'{"execute":"qmp_capabilities"}\n')
                        qf.readline()
                        qf.write(b'{"execute":"query-cpus-fast"}\n')
                        resp = json.loads(qf.readline().decode("utf-8", errors="ignore"))
                        for cinfo in resp.get("return", []):
                            tid = int(cinfo.get("thread-id", 0) or 0)
                            if tid > 0:
                                aff = os.sched_getaffinity(tid)
                                if len(aff) == 1:
                                    vcpu_core = next(iter(aff))
                                    vcpu_pinned = True
                                    break
                except Exception:
                    pass
            if vcpu_pinned:
                host_cpus = self._default_host_cpus(all_cpus, vcpu_core)
            else:
                host_cpus = self._default_host_cpus(all_cpus, all_cpus[0])

            # Inspect running portal-hostd child apps (or portal-hostd itself) to reflect actual live state
            ph_pids = set()
            ppid_map: dict[int, int] = {}
            comm_map: dict[int, str] = {}
            for p in glob.glob("/proc/[0-9]*"):
                try:
                    if os.stat(p).st_uid != self._uid:
                        continue
                    pid = int(os.path.basename(p))
                    st = open(f"{p}/stat", "r", encoding="utf-8", errors="ignore").read()
                    rp = st.rfind(")")
                    if rp < 0:
                        continue
                    comm = st[st.find("(") + 1:rp]
                    rest = st[rp + 2:].split()
                    ppid_map[pid] = int(rest[1])
                    comm_map[pid] = comm
                    if comm == "portal-hostd":
                        ph_pids.add(pid)
                except Exception:
                    pass

            sample_pids = []
            for pid, comm in comm_map.items():
                if pid in ph_pids or comm in ("portal-hostd", "Xwayland"):
                    continue
                cur = ppid_map.get(pid, 0)
                hops = 0
                while cur > 1 and hops < 16:
                    if cur in ph_pids:
                        sample_pids.append(pid)
                        break
                    cur = ppid_map.get(cur, 0)
                    hops += 1
            if not sample_pids:
                sample_pids = list(ph_pids)
            if sample_pids:
                pinned_cnt = 0
                any_neg_nice = False
                checked = 0
                for pid in sample_pids:
                    try:
                        aff = os.sched_getaffinity(pid)
                        ni = os.getpriority(os.PRIO_PROCESS, pid)
                        if len(aff) < len(all_cpus):
                            pinned_cnt += 1
                        if ni < 0:
                            any_neg_nice = True
                        checked += 1
                    except OSError:
                        pass
                if checked > 0:
                    pin_portal = (pinned_cnt * 2 >= checked)
                    nice0_portal = (not any_neg_nice)

        return {
            "pin_portal": pin_portal,
            "nice0_portal": nice0_portal,
            "vcpu_pinned": vcpu_pinned,
            "vcpu_core": vcpu_core,
            "all_cpus": all_cpus,
            "host_cpus": host_cpus,
        }

    def read_sched_state(self) -> dict:
        with self._sched_lock:
            all_cpus = self._online_cpus()
            kv: dict[str, str] = {}
            try:
                with open(SCHED_CONF, "r", encoding="utf-8", errors="ignore") as f:
                    for line in f:
                        line = line.strip()
                        if "=" in line and not line.startswith("#"):
                            k, v = line.split("=", 1)
                            kv[k.strip()] = v.strip()
            except OSError:
                pass
            if not kv:
                return self._detect_live_sched_defaults()
            vcpu_core = int(kv.get("VCPU_CORE", "255") or "255")
            vcpu_pinned = (vcpu_core != 255 and vcpu_core in all_cpus and len(all_cpus) >= 2)
            host_cpus = self._parse_cpu_list(kv.get("HOST_CPUS", "")) or self._default_host_cpus(
                all_cpus, vcpu_core if vcpu_pinned else all_cpus[0]
            )
            return {
                "pin_portal": kv.get("PIN_PORTAL", "0") == "1",
                "nice0_portal": kv.get("NICE0_PORTAL", "1") == "1",
                "vcpu_pinned": vcpu_pinned,
                "vcpu_core": vcpu_core if vcpu_pinned else 0xFF,
                "all_cpus": all_cpus,
                "host_cpus": host_cpus,
            }

    def apply_sched_policy(self, pin_portal: bool, nice0_portal: bool, write_conf: bool = True) -> tuple[bool, str]:
        st = self.read_sched_state()
        all_cpus = st["all_cpus"]
        vcpu_core = st["vcpu_core"]
        host_cpus = st["host_cpus"]
        if len(all_cpus) < 2:
            pin_portal = False
            host_cpus = list(all_cpus)
        target_cpus = set(host_cpus if pin_portal else all_cpus)

        # Persist policy atomically so portal-hostd applies it to all future app launches
        if write_conf:
            with self._sched_lock:
                try:
                    tmp = SCHED_CONF + ".tmp"
                    with open(tmp, "w", encoding="utf-8") as f:
                        f.write(f"PIN_PORTAL={1 if pin_portal else 0}\n")
                        f.write(f"NICE0_PORTAL={1 if nice0_portal else 0}\n")
                        f.write(f"HOST_CPUS={','.join(str(c) for c in host_cpus)}\n")
                        f.write(f"ALL_CPUS={','.join(str(c) for c in all_cpus)}\n")
                        f.write(f"VCPU_CORE={vcpu_core}\n")
                    os.chmod(tmp, 0o644)
                    os.replace(tmp, SCHED_CONF)
                except OSError as e:
                    return False, f"Failed to save policy: {e}"

        # Walk all processes owned by this user and find every portal-hostd descendant
        ph_pids: set[int] = set()
        ppid_map: dict[int, int] = {}
        comm_map: dict[int, str] = {}
        for p in glob.glob("/proc/[0-9]*"):
            try:
                if os.stat(p).st_uid != self._uid:
                    continue
                pid = int(os.path.basename(p))
                raw = open(f"{p}/stat", "r", encoding="utf-8", errors="ignore").read()
                rp = raw.rfind(")")
                if rp < 0:
                    continue
                comm = raw[raw.find("(") + 1:rp]
                rest = raw[rp + 2:].split()
                ppid_map[pid] = int(rest[1])
                comm_map[pid] = comm
                if comm == "portal-hostd":
                    ph_pids.add(pid)
            except Exception:
                pass

        # Also catch detached/setsid Portal98 apps whose slot worker PID is in portal-slot-*.info
        # or that hold DISPLAY=:98..:120
        slot_pids: set[int] = set()
        for info_p in glob.glob(os.path.join(RUN_DIR, "portal-slot-*.info")):
            try:
                for line in open(info_p, "r", encoding="utf-8", errors="ignore"):
                    if line.startswith("pid="):
                        sp = int(line.split("=", 1)[1].strip() or "0")
                        if sp > 0:
                            slot_pids.add(sp)
            except Exception:
                pass
        root_portal_pids = ph_pids | slot_pids

        target_procs: list[tuple[int, str]] = []
        for pid, comm in comm_map.items():
            if pid in root_portal_pids or comm in PROTECTED_PROCS:
                continue
            is_desc = False
            cur = ppid_map.get(pid, 0)
            hops = 0
            while cur > 1 and hops < 24:
                if cur in root_portal_pids:
                    is_desc = True
                    break
                cur = ppid_map.get(cur, 0)
                hops += 1
            if not is_desc:
                # Catch setsid()-reparented Portal98 user apps by their Stage-3 Xwayland DISPLAY=:9x
                try:
                    env_b = open(f"/proc/{pid}/environ", "rb").read()
                    for item in env_b.split(b"\x00"):
                        if item.startswith(b"DISPLAY=:9") or item.startswith(b"DISPLAY=:10"):
                            is_desc = True
                            break
                except OSError:
                    pass
            if is_desc:
                target_procs.append((pid, comm))

        # Also update portal-hostd master/worker CPU affinity (without touching its nice!) so
        # newly forked apps immediately inherit the chosen CPU mask even before a session restart.
        for ph_pid in ph_pids:
            for tpath in glob.glob(f"/proc/{ph_pid}/task/*"):
                try:
                    os.sched_setaffinity(int(os.path.basename(tpath)), target_cpus)
                except (ValueError, OSError):
                    pass

        procs_ok = 0
        tids_ok = 0
        nice_eperm = 0
        for pid, comm in target_procs:
            proc_touched = False
            for tpath in glob.glob(f"/proc/{pid}/task/*"):
                try:
                    tid = int(os.path.basename(tpath))
                except ValueError:
                    continue
                try:
                    os.sched_setaffinity(tid, target_cpus)
                    tids_ok += 1
                    proc_touched = True
                except OSError:
                    pass
                # Keep Xwayland at its elevated priority for smooth composition; apply nice policy to user apps
                if comm != "Xwayland":
                    try:
                        cur_ni = os.getpriority(os.PRIO_PROCESS, tid)
                        if nice0_portal:
                            if cur_ni < 0:
                                os.setpriority(os.PRIO_PROCESS, tid, 0)
                                proc_touched = True
                        else:
                            if cur_ni == 0:
                                os.setpriority(os.PRIO_PROCESS, tid, -5)
                                proc_touched = True
                    except PermissionError:
                        nice_eperm += 1
                    except OSError:
                        pass
            if proc_touched:
                procs_ok += 1

        cpu_lbl = f"Pinned [{','.join(str(c) for c in sorted(target_cpus))}]" if pin_portal else f"All CPUs [{','.join(str(c) for c in sorted(target_cpus))}]"
        ni_lbl = "Nice 0" if nice0_portal else "Inherit (-5)"
        if nice_eperm > 0 and not nice0_portal:
            return True, f"Policy: {cpu_lbl}, {ni_lbl} ({procs_ok} apps; restart app to raise nice)"
        return True, f"Policy: {cpu_lbl}, {ni_lbl} ({procs_ok} apps, {tids_ok} threads)"

    @staticmethod
    def _read_cpu_model() -> str:
        try:
            with open("/proc/cpuinfo", "r", encoding="utf-8", errors="ignore") as f:
                for line in f:
                    if line.startswith("model name"):
                        m = line.split(":", 1)[1].strip()
                        return re.sub(r"\s+", " ", m)[:60]
        except OSError:
            pass
        return "x86_64 Host CPU"

    @staticmethod
    def _read_gpu_model() -> str:
        try:
            with open(os.path.join(RUN_DIR, "host-gpu.txt"), "r", encoding="utf-8") as f:
                return f.read().strip()[:60]
        except OSError:
            return "Host GPU"

    def _sample_cpu_pct_x10(self) -> int:
        with self._sample_lock:
            try:
                with open("/proc/stat", "r", encoding="utf-8") as f:
                    parts = f.readline().split()
                vals = [int(x) for x in parts[1:9]]
                idle = vals[3] + vals[4]
                total = sum(vals)
                dt = total - self._prev_total
                di = idle - self._prev_idle
                if self._prev_total > 0 and dt < 5:
                    return self._last_cpu_x10
                self._prev_total = total
                self._prev_idle = idle
                if dt <= 0:
                    return self._last_cpu_x10
                self._last_cpu_x10 = max(0, min(1000, int(((dt - di) * 1000) // dt)))
                return self._last_cpu_x10
            except Exception:
                return self._last_cpu_x10

    def _sample_mem_mb(self) -> tuple[int, int]:
        mem = {}
        try:
            with open("/proc/meminfo", "r", encoding="utf-8") as f:
                for line in f:
                    k, v = line.split(":", 1)
                    mem[k.strip()] = int(v.strip().split()[0])
            tot = mem.get("MemTotal", 0) // 1024
            avail = mem.get("MemAvailable", mem.get("MemFree", 0)) // 1024
            return max(0, tot - avail), tot
        except Exception:
            return 0, 0

    def _sample_gpu(self) -> tuple[str, int, int, int, int, int]:
        rc, out = run_cmd([
            "nvidia-smi",
            "--query-gpu=name,utilization.gpu,memory.used,memory.total,temperature.gpu,power.draw",
            "--format=csv,noheader,nounits",
        ], timeout=1.5)
        if rc == 0 and out.strip():
            parts = [p.strip() for p in out.strip().splitlines()[0].split(",")]
            if len(parts) >= 6:
                try:
                    return (
                        parts[0][:60],
                        int(float(parts[1])),
                        int(float(parts[2])),
                        int(float(parts[3])),
                        int(float(parts[4])),
                        int(float(parts[5])),
                    )
                except ValueError:
                    pass
        # AMD/Intel sysfs fallback
        util, vused, vtot, temp = 0, 0, 0, 0
        for p in glob.glob("/sys/class/drm/card*/device/gpu_busy_percent"):
            try:
                util = int(open(p).read().strip())
                break
            except Exception:
                pass
        return (self.gpu_model, util, vused, vtot, temp, 0)

    def _sample_portals_and_procs(self) -> tuple[int, list[dict]]:
        # Read active Stage-3 portal slots
        portals: dict[int, dict] = {}
        for info_p in sorted(glob.glob(os.path.join(RUN_DIR, "portal-slot-*.info"))):
            m = re.search(r"portal-slot-(\d+)\.info$", info_p)
            if not m:
                continue
            slot = int(m.group(1))
            kv = {}
            try:
                for line in open(info_p, "r", encoding="utf-8", errors="ignore"):
                    if "=" in line:
                        k, v = line.strip().split("=", 1)
                        kv[k] = v
                pid = int(kv.get("pid", "0") or "0")
                if pid > 0 and os.path.exists(f"/proc/{pid}"):
                    portals[slot] = {
                        "slot": slot,
                        "pid": pid,
                        "app": kv.get("app", "portal"),
                        "disp": kv.get("disp", ""),
                    }
            except Exception:
                pass

        portal_pids = {v["pid"]: k for k, v in portals.items()}
        disp_to_slot = {v["disp"]: k for k, v in portals.items() if v.get("disp")}
        now = time.monotonic()

        raw_procs: dict[int, dict] = {}
        ph_pids: set[int] = set()
        for p in glob.glob("/proc/[0-9]*"):
            try:
                if os.stat(p).st_uid != self._uid:
                    continue
                pid = int(os.path.basename(p))
                st = open(f"{p}/stat", "r", encoding="utf-8", errors="ignore").read()
                lp = st.find("(")
                rp = st.rfind(")")
                if lp < 0 or rp < 0:
                    continue
                comm = st[lp + 1:rp]
                rest = st[rp + 2:].split()
                if len(rest) < 22:
                    continue
                ppid = int(rest[1])
                utime = int(rest[11])
                stime = int(rest[12])
                nice_val = max(-20, min(19, int(rest[16])))
                rss_pages = int(rest[21])
                mem_mb = (rss_pages * self._page_kb) // 1024
                ticks = utime + stime
                cpu_x10 = 0
                prev = self._prev_proc_ticks.get(pid)
                if prev is not None:
                    dt_s = now - prev[1]
                    dt_t = ticks - prev[0]
                    if dt_s > 0.05 and dt_t >= 0:
                        cpu_x10 = int(round((dt_t / self._clk_tck) / dt_s * 1000.0))
                self._prev_proc_ticks[pid] = (ticks, now)

                cpu_mask = 0
                try:
                    for c in os.sched_getaffinity(pid):
                        if 0 <= c < 32:
                            cpu_mask |= (1 << c)
                except OSError:
                    pass

                try:
                    cmd_b = open(f"{p}/cmdline", "rb").read()
                    args = cmd_b.replace(b"\x00", b" ").decode("utf-8", errors="replace").strip()
                except OSError:
                    args = ""
                if not args:
                    args = comm

                if comm == "portal-hostd":
                    ph_pids.add(pid)
                raw_procs[pid] = {
                    "pid": pid,
                    "ppid": ppid,
                    "comm": comm,
                    "args": args,
                    "cpu_x10": min(65535, max(0, cpu_x10)),
                    "mem_mb": min(65535, max(0, mem_mb)),
                    "nice_val": nice_val,
                    "cpu_mask": cpu_mask,
                }
            except Exception:
                continue

        # Prune exited PIDs from delta tick table
        if len(self._prev_proc_ticks) > len(raw_procs) + 64:
            self._prev_proc_ticks = {k: v for k, v in self._prev_proc_ticks.items() if k in raw_procs}

        procs: list[dict] = []
        for pid, r in raw_procs.items():
            comm = r["comm"]
            args = r["args"]
            # Resolve Stage-3 slot ownership via ancestry chain OR DISPLAY=:9x env (for setsid() children!)
            slot_id = portal_pids.get(pid, -1)
            is_p = 1 if (pid in portal_pids or pid in ph_pids) else 0
            cur = r["ppid"]
            hops = 0
            while slot_id < 0 and cur > 1 and hops < 24:
                if cur in portal_pids:
                    slot_id = portal_pids[cur]
                    is_p = 1
                    break
                if cur in ph_pids:
                    is_p = 1
                parent = raw_procs.get(cur)
                if not parent:
                    break
                cur = parent["ppid"]
                hops += 1

            if slot_id < 0 and disp_to_slot and comm not in PROTECTED_PROCS:
                try:
                    env_b = open(f"/proc/{pid}/environ", "rb").read()
                    for item in env_b.split(b"\x00"):
                        if item.startswith(b"DISPLAY="):
                            dv = item[8:].decode("utf-8", errors="ignore")
                            if dv in disp_to_slot:
                                slot_id = disp_to_slot[dv]
                                is_p = 1
                            break
                except OSError:
                    pass

            if comm in ("ps", "sh", "bash") and not is_p and r["cpu_x10"] < 5 and r["mem_mb"] < 16:
                continue
            if "--type=zygote" in args and r["cpu_x10"] == 0:
                continue

            procs.append({
                "pid": pid,
                "cpu_x10": r["cpu_x10"],
                "mem_mb": r["mem_mb"],
                "slot_id": slot_id,
                "is_portal": is_p,
                "nice_val": r["nice_val"],
                "cpu_mask": r["cpu_mask"],
                "name": comm[:38],
                "desc": args[:70],
            })

        # Deterministic tie-breaking on PID so rows never randomly shuffle
        procs.sort(key=lambda x: (-x["cpu_x10"], -x["mem_mb"], -x["is_portal"], x["pid"]))
        return len(portals), procs[:TSYSMON_MAX_PROCS]

    def query(self, lan_ip: str, detailed: bool = True) -> dict:
        cpu_x10 = self._sample_cpu_pct_x10()
        rused, rtot = self._sample_mem_mb()
        if detailed or not self._gpu_sampled_once:
            self._cached_gpu = self._sample_gpu()
            self._gpu_sampled_once = True
        gname, gpct, vused, vtot, gtemp, gpow = self._cached_gpu
        uptime = 0
        try:
            uptime = int(float(open("/proc/uptime").read().split()[0]))
        except Exception:
            pass
        if detailed:
            pcount, procs = self._sample_portals_and_procs()
            sched = self.read_sched_state()
        else:
            pcount, procs = 0, []
            sched = {"pin_portal": False, "nice0_portal": False, "vcpu_pinned": False, "vcpu_core": 0xFF, "all_cpus": self._online_cpus()}
        sflags = 0
        if sched["pin_portal"]:
            sflags |= TSCHED_PIN_PORTAL
        if sched["nice0_portal"]:
            sflags |= TSCHED_NICE0_PORTAL
        if sched["vcpu_pinned"]:
            sflags |= TSCHED_VCPU_PINNED
        return {
            "cpu_pct_x10": cpu_x10,
            "gpu_pct": gpct,
            "gpu_temp_c": gtemp,
            "gpu_power_w": gpow,
            "ram_used_mb": rused,
            "ram_total_mb": rtot,
            "vram_used_mb": vused,
            "vram_total_mb": vtot,
            "uptime_sec": uptime,
            "portal_count": pcount,
            "cpu_model": self.cpu_model,
            "gpu_model": gname,
            "lan_ip": lan_ip,
            "sched_flags": sflags,
            "ncpus": min(255, len(sched["all_cpus"])),
            "vcpu_core": sched["vcpu_core"] & 0xFF,
            "procs": procs,
        }

    def kill_pid(self, pid: int, force: bool) -> tuple[bool, str]:
        if pid <= 1:
            return False, "Invalid PID"
        try:
            comm = open(f"/proc/{pid}/comm").read().strip()
        except OSError:
            return False, f"Process {pid} already exited"
        if comm in PROTECTED_PROCS:
            return False, f"Protected appliance service: {comm}"
        sig = 9 if force else 15
        try:
            os.kill(pid, sig)
            return True, f"Sent {'SIGKILL' if force else 'SIGTERM'} to {comm} ({pid})"
        except OSError as e:
            return False, f"Failed to stop {comm} ({pid}): {e}"


# =============================================================================
# GIO / GLib D-Bus Bindings (StatusNotifierWatcher + Notifications + DBusMenu)
# =============================================================================
GIO = ctypes.CDLL("libgio-2.0.so.0")
GLIB = ctypes.CDLL("libglib-2.0.so.0")

c_void_p = ctypes.c_void_p
c_char_p = ctypes.c_char_p
c_int = ctypes.c_int
c_uint = ctypes.c_uint
c_size_t = ctypes.c_size_t

GLIB.g_main_loop_new.argtypes = [c_void_p, c_int]
GLIB.g_main_loop_new.restype = c_void_p
GLIB.g_main_loop_run.argtypes = [c_void_p]
GLIB.g_variant_unref.argtypes = [c_void_p]
GLIB.g_variant_n_children.argtypes = [c_void_p]
GLIB.g_variant_n_children.restype = c_size_t
GLIB.g_variant_get_child_value.argtypes = [c_void_p, c_size_t]
GLIB.g_variant_get_child_value.restype = c_void_p
GLIB.g_variant_get_variant.argtypes = [c_void_p]
GLIB.g_variant_get_variant.restype = c_void_p
GLIB.g_variant_get_type_string.argtypes = [c_void_p]
GLIB.g_variant_get_type_string.restype = c_char_p
GLIB.g_variant_get_string.argtypes = [c_void_p, c_void_p]
GLIB.g_variant_get_string.restype = c_char_p
GLIB.g_variant_get_int32.argtypes = [c_void_p]
GLIB.g_variant_get_int32.restype = ctypes.c_int32
GLIB.g_variant_get_uint32.argtypes = [c_void_p]
GLIB.g_variant_get_uint32.restype = ctypes.c_uint32
GLIB.g_variant_get_boolean.argtypes = [c_void_p]
GLIB.g_variant_get_boolean.restype = c_int
GLIB.g_variant_get_fixed_array.argtypes = [c_void_p, ctypes.POINTER(c_size_t), c_size_t]
GLIB.g_variant_get_fixed_array.restype = c_void_p
GLIB.g_variant_new_string.argtypes = [c_char_p]
GLIB.g_variant_new_string.restype = c_void_p
GLIB.g_variant_new_int32.argtypes = [ctypes.c_int32]
GLIB.g_variant_new_int32.restype = c_void_p
GLIB.g_variant_new_uint32.argtypes = [ctypes.c_uint32]
GLIB.g_variant_new_uint32.restype = c_void_p
GLIB.g_variant_new_boolean.argtypes = [c_int]
GLIB.g_variant_new_boolean.restype = c_void_p
GLIB.g_variant_new_variant.argtypes = [c_void_p]
GLIB.g_variant_new_variant.restype = c_void_p
GLIB.g_variant_new_tuple.argtypes = [ctypes.POINTER(c_void_p), c_size_t]
GLIB.g_variant_new_tuple.restype = c_void_p
GLIB.g_variant_new_strv.argtypes = [ctypes.POINTER(c_char_p), ctypes.c_ssize_t]
GLIB.g_variant_new_strv.restype = c_void_p
GLIB.g_variant_type_new.argtypes = [c_char_p]
GLIB.g_variant_type_new.restype = c_void_p
GLIB.g_variant_type_free.argtypes = [c_void_p]
GLIB.g_error_free.argtypes = [c_void_p]

GIO.g_dbus_node_info_new_for_xml.argtypes = [c_char_p, c_void_p]
GIO.g_dbus_node_info_new_for_xml.restype = c_void_p
GIO.g_dbus_node_info_lookup_interface.argtypes = [c_void_p, c_char_p]
GIO.g_dbus_node_info_lookup_interface.restype = c_void_p
GIO.g_dbus_method_invocation_return_value.argtypes = [c_void_p, c_void_p]
GIO.g_dbus_connection_emit_signal.argtypes = [c_void_p, c_char_p, c_char_p, c_char_p, c_char_p, c_void_p, c_void_p]
GIO.g_dbus_connection_emit_signal.restype = c_int
GIO.g_dbus_connection_call_sync.argtypes = [
    c_void_p, c_char_p, c_char_p, c_char_p, c_char_p, c_void_p, c_void_p, c_uint, c_int, c_void_p, c_void_p
]
GIO.g_dbus_connection_call_sync.restype = c_void_p

METHOD_CB = ctypes.CFUNCTYPE(None, c_void_p, c_char_p, c_char_p, c_char_p, c_char_p, c_void_p, c_void_p, c_void_p)
GET_PROP_CB = ctypes.CFUNCTYPE(c_void_p, c_void_p, c_char_p, c_char_p, c_char_p, c_char_p, c_void_p, c_void_p)
SET_PROP_CB = ctypes.CFUNCTYPE(c_int, c_void_p, c_char_p, c_char_p, c_char_p, c_char_p, c_void_p, c_void_p, c_void_p)
SIG_CB = ctypes.CFUNCTYPE(None, c_void_p, c_char_p, c_char_p, c_char_p, c_char_p, c_void_p, c_void_p)
BUS_ACQ_CB = ctypes.CFUNCTYPE(None, c_void_p, c_char_p, c_void_p)
NAME_ACQ_CB = ctypes.CFUNCTYPE(None, c_void_p, c_char_p, c_void_p)
NAME_LOST_CB = ctypes.CFUNCTYPE(None, c_void_p, c_char_p, c_void_p)


class GDBusInterfaceVTable(ctypes.Structure):
    _fields_ = [
        ("method_call", METHOD_CB),
        ("get_property", GET_PROP_CB),
        ("set_property", SET_PROP_CB),
        ("padding", c_void_p * 8),
    ]


GIO.g_dbus_connection_register_object.argtypes = [
    c_void_p, c_char_p, c_void_p, ctypes.POINTER(GDBusInterfaceVTable), c_void_p, c_void_p, c_void_p
]
GIO.g_dbus_connection_register_object.restype = c_uint
GIO.g_dbus_connection_signal_subscribe.argtypes = [
    c_void_p, c_char_p, c_char_p, c_char_p, c_char_p, c_char_p, c_uint, SIG_CB, c_void_p, c_void_p
]
GIO.g_dbus_connection_signal_subscribe.restype = c_uint
GIO.g_bus_own_name.argtypes = [c_int, c_char_p, c_uint, BUS_ACQ_CB, NAME_ACQ_CB, NAME_LOST_CB, c_void_p, c_void_p]
GIO.g_bus_own_name.restype = c_uint


def gv_str(v) -> str:
    if not v:
        return ""
    s = GLIB.g_variant_get_string(v, None)
    return s.decode("utf-8", errors="replace") if s else ""


def gv_bytes(v) -> bytes:
    if not v:
        return b""
    n = c_size_t(0)
    ptr = GLIB.g_variant_get_fixed_array(v, ctypes.byref(n), 1)
    if not ptr or n.value == 0:
        return b""
    return ctypes.string_at(ptr, n.value)


def gv_unwrap(v):
    """Unwrap nested GVariant ('v') containers. Caller must unref if returned != v."""
    if not v:
        return None
    ts = GLIB.g_variant_get_type_string(v)
    if ts == b"v":
        return GLIB.g_variant_get_variant(v)
    return None


def gv_tuple(items: list) -> c_void_p:
    arr = (c_void_p * len(items))(*items)
    return GLIB.g_variant_new_tuple(arr, len(items))


def gv_strv(strs: list[str]) -> c_void_p:
    if not strs:
        return GLIB.g_variant_new_strv(None, 0)
    b = [s.encode("utf-8") for s in strs]
    arr = (c_char_p * len(b))(*b)
    return GLIB.g_variant_new_strv(arr, len(b))


SNI_WATCHER_XML = b"""
<node>
  <interface name='org.kde.StatusNotifierWatcher'>
    <method name='RegisterStatusNotifierItem'>
      <arg type='s' name='service' direction='in'/>
    </method>
    <method name='RegisterStatusNotifierHost'>
      <arg type='s' name='service' direction='in'/>
    </method>
    <property name='RegisteredStatusNotifierItems' type='as' access='read'/>
    <property name='IsStatusNotifierHostRegistered' type='b' access='read'/>
    <property name='ProtocolVersion' type='i' access='read'/>
    <signal name='StatusNotifierItemRegistered'>
      <arg type='s' name='service'/>
    </signal>
    <signal name='StatusNotifierItemUnregistered'>
      <arg type='s' name='service'/>
    </signal>
    <signal name='StatusNotifierHostRegistered'/>
  </interface>
</node>
"""

NOTIF_XML = b"""
<node>
  <interface name='org.freedesktop.Notifications'>
    <method name='GetCapabilities'>
      <arg type='as' name='capabilities' direction='out'/>
    </method>
    <method name='Notify'>
      <arg type='s' name='app_name' direction='in'/>
      <arg type='u' name='replaces_id' direction='in'/>
      <arg type='s' name='app_icon' direction='in'/>
      <arg type='s' name='summary' direction='in'/>
      <arg type='s' name='body' direction='in'/>
      <arg type='as' name='actions' direction='in'/>
      <arg type='a{sv}' name='hints' direction='in'/>
      <arg type='i' name='expire_timeout' direction='in'/>
      <arg type='u' name='id' direction='out'/>
    </method>
    <method name='CloseNotification'>
      <arg type='u' name='id' direction='in'/>
    </method>
    <method name='GetServerInformation'>
      <arg type='s' name='name' direction='out'/>
      <arg type='s' name='vendor' direction='out'/>
      <arg type='s' name='version' direction='out'/>
      <arg type='s' name='spec_version' direction='out'/>
    </method>
    <signal name='NotificationClosed'>
      <arg type='u' name='id'/>
      <arg type='u' name='reason'/>
    </signal>
    <signal name='ActionInvoked'>
      <arg type='u' name='id'/>
      <arg type='s' name='action_key'/>
    </signal>
  </interface>
</node>
"""


# =============================================================================
# Main Tray Daemon Orchestrator
# =============================================================================
class PortalTrayDaemon:
    def __init__(self):
        self.renderer = IconRenderer()
        self.net = HostNetworkBackend()
        self.audio = HostAudioBackend()
        self.usb = HostUsbBackend()
        self.sysmon = HostSysMonBackend()

        self.conn_lock = threading.Lock()
        self.client_sock: socket.socket | None = None
        self.dbus_conn = None

        # Active icons: id -> {"kind", "tooltip", "bgra16", ...}
        self.icons_lock = threading.Lock()
        self.icons: dict[int, dict] = {}
        self.sni_items: dict[str, dict] = {}  # key="bus_name|obj_path" -> info
        self.next_linux_id = TRAY_ID_LINUX_BASE

        # Notification click routing: nid -> app_name, Win98 path, or custom callback(action)
        self.notif_seq = 1
        self.notif_apps: dict[int, str] = {}
        self.notif_open_paths: dict[int, str] = {}
        self.notif_callbacks: dict[int, object] = {}
        self.client_proto_ver = 1

        # Appliance update & crash-report state
        self.log_dir = os.environ.get("WIN98_LOG_DIR", "/var/log/win98-appliance")
        self.data_dir = os.environ.get("WIN98_DATA_DIR") or os.path.expanduser("~")
        self.c_mount = os.environ.get("WIN98_C_MOUNT", "/mnt/win98/C")
        self.update_status_path = "/var/cache/win98-appliance/updates/status.json"
        self.update_status: dict = {}
        self._notified_update_ver = ""
        self._post_connect_started = False
        self._update_busy = False

        # Foreground window rect RPC waiters (TMSG_GET_FG_RECT -> TMSG_FG_RECT)
        self.fg_lock = threading.Lock()
        self.fg_seq = 1
        self.fg_waiters: dict[int, tuple[threading.Event, dict]] = {}

        # Active host menus (icon_id -> {menu_item_id: (action_type, arg)})
        self.host_menu_actions: dict[int, dict[int, tuple]] = {}

        # Live Wi-Fi / SysMon cached state
        self.last_lan_ip = "127.0.0.1"
        self.sysmon_open_until = 0.0
        self._last_usb_visible = False

    # -------------------------------------------------------------------------
    # Wire TX Helpers
    # -------------------------------------------------------------------------
    def send_msg(self, mtype: int, payload: bytes = b"") -> bool:
        hdr = struct.pack("<IHHI", TRAY_MAGIC, mtype, 0, len(payload))
        with self.conn_lock:
            s = self.client_sock
            if not s:
                return False
            try:
                s.sendall(hdr + payload)
                return True
            except OSError:
                try:
                    s.close()
                except OSError:
                    pass
                self.client_sock = None
                return False

    def push_icon(self, icon_id: int, kind: int, tooltip: str, bgra16: bytes) -> None:
        assert len(bgra16) == 1024
        with self.icons_lock:
            prev = self.icons.get(icon_id)
            if prev and prev["tooltip"] == tooltip and prev["bgra16"] == bgra16 and prev["kind"] == kind:
                return
            self.icons[icon_id] = {"kind": kind, "tooltip": tooltip, "bgra16": bgra16}
        payload = struct.pack("<IBBH64s", icon_id, kind, 1, 0, cp1252_fixed(tooltip, 64)) + bgra16
        self.send_msg(TMSG_ICON_SET, payload)

    def remove_icon(self, icon_id: int) -> None:
        with self.icons_lock:
            if icon_id not in self.icons:
                return
            del self.icons[icon_id]
        self.send_msg(TMSG_ICON_DEL, struct.pack("<I", icon_id))

    def resend_all_icons(self) -> None:
        with self.icons_lock:
            snap = list(self.icons.items())
        for icon_id, info in snap:
            payload = struct.pack(
                "<IBBH64s", icon_id, info["kind"], 1, 0, cp1252_fixed(info["tooltip"], 64)
            ) + info["bgra16"]
            self.send_msg(TMSG_ICON_SET, payload)

    def send_menu(self, icon_id: int, x: int, y: int, items: list[dict]) -> None:
        buf = bytearray(struct.pack("<IhhHH", icon_id, x, y, len(items), 0))
        for it in items:
            buf += struct.pack(
                "<IIB3s64s",
                it["id"],
                it.get("parent", 0),
                it.get("flags", 0),
                b"\x00\x00\x00",
                cp1252_fixed(it.get("label", ""), 64),
            )
        self.send_msg(TMSG_MENU_SHOW, bytes(buf))

    def send_notify(self, app: str, title: str, body: str, bgra32: bytes | None = None,
                    timeout_ms: int = 5000, nid: int | None = None) -> int:
        if nid is None or nid == 0:
            nid = self.notif_seq
            self.notif_seq += 1
        self.notif_apps[nid] = app
        if len(self.notif_apps) > 64:
            self.notif_apps.pop(next(iter(self.notif_apps)))
        if not bgra32 or len(bgra32) != 4096:
            bgra32 = self.renderer.render_svg(SVG_NOTIFY_BELL, 32)
        payload = struct.pack(
            "<IIHH48s96s256s",
            nid,
            max(1500, min(15000, timeout_ms)),
            1,
            0,
            cp1252_fixed(app or "Linux Host", 48),
            cp1252_fixed(title or app or "Notification", 96),
            cp1252_fixed(body or "", 256),
        ) + bgra32
        self.send_msg(TMSG_NOTIFY, payload)
        return nid

    def send_wifi_state(self, st: dict | None = None) -> None:
        if st is None:
            st = self.net.query_state()
        nets = st["nets"][:24]
        buf = bytearray(struct.pack(
            "<BBBBBBH24s32s24s64s32s96s",
            1 if st["eth_up"] else 0,
            1 if st["wifi_present"] else 0,
            1 if st["wifi_powered"] else 0,
            1 if st["wifi_connected"] else 0,
            1 if st["scanning"] else 0,
            len(nets),
            0,
            cp1252_fixed(st["eth_iface"], 24),
            cp1252_fixed(st["eth_ip"], 32),
            cp1252_fixed(st["wifi_iface"], 24),
            cp1252_fixed(st["wifi_ssid"], 64),
            cp1252_fixed(st["wifi_ip"], 32),
            cp1252_fixed(st["status_text"], 96),
        ))
        for n in nets:
            buf += struct.pack(
                "<64s16sBBBB",
                cp1252_fixed(n["ssid"], 64),
                cp1252_fixed(n["security"], 16),
                max(0, min(100, int(n["signal"]))),
                1 if n["connected"] else 0,
                1 if n["known"] else 0,
                0,
            )
        self.send_msg(TMSG_WIFI_STATE, bytes(buf))

    def send_sysmon_data(self, data: dict | None = None) -> None:
        if data is None:
            data = self.sysmon.query(self.last_lan_ip)
        proto_ver = getattr(self, "client_proto_ver", 1)
        if proto_ver >= 2:
            procs = data["procs"][:TSYSMON_MAX_PROCS]
            buf = bytearray(struct.pack(
                "<HHHHIIIIIHH64s64s32sBBBB",
                data["cpu_pct_x10"],
                data["gpu_pct"],
                data["gpu_temp_c"],
                data["gpu_power_w"],
                data["ram_used_mb"],
                data["ram_total_mb"],
                data["vram_used_mb"],
                data["vram_total_mb"],
                data["uptime_sec"],
                data["portal_count"],
                len(procs),
                cp1252_fixed(data["cpu_model"], 64),
                cp1252_fixed(data["gpu_model"], 64),
                cp1252_fixed(data["lan_ip"], 32),
                data.get("sched_flags", 0) & 0xFF,
                data.get("ncpus", 1) & 0xFF,
                data.get("vcpu_core", 0xFF) & 0xFF,
                0,
            ))
            for p in procs:
                buf += struct.pack(
                    "<IHHhBbI40s72s",
                    p["pid"],
                    p["cpu_x10"],
                    p["mem_mb"],
                    p["slot_id"],
                    p["is_portal"],
                    max(-128, min(127, int(p.get("nice_val", 0)))),
                    p.get("cpu_mask", 0) & 0xFFFFFFFF,
                    cp1252_fixed(p["name"], 40),
                    cp1252_fixed(p["desc"], 72),
                )
        else:
            # Backwards-compatible v1 wire layout for legacy tray98.exe
            procs = data["procs"][:32]
            buf = bytearray(struct.pack(
                "<HHHHIIIIIHH64s64s32s",
                data["cpu_pct_x10"],
                data["gpu_pct"],
                data["gpu_temp_c"],
                data["gpu_power_w"],
                data["ram_used_mb"],
                data["ram_total_mb"],
                data["vram_used_mb"],
                data["vram_total_mb"],
                data["uptime_sec"],
                data["portal_count"],
                len(procs),
                cp1252_fixed(data["cpu_model"], 64),
                cp1252_fixed(data["gpu_model"], 64),
                cp1252_fixed(data["lan_ip"], 32),
            ))
            for p in procs:
                buf += struct.pack(
                    "<IHHhBB40s72s",
                    p["pid"],
                    p["cpu_x10"],
                    p["mem_mb"],
                    p["slot_id"],
                    p["is_portal"],
                    0,
                    cp1252_fixed(p["name"], 40),
                    cp1252_fixed(p["desc"], 72),
                )
        self.send_msg(TMSG_SYSMON_DATA, bytes(buf))

    def send_action_result(self, ok: bool, target: int, msg: str) -> None:
        payload = struct.pack("<BBH160s", 1 if ok else 0, target, 0, cp1252_fixed(msg, 160))
        self.send_msg(TMSG_ACTION_RESULT, payload)

    def send_open_dialog(self, dlg_id: int) -> None:
        self.send_msg(TMSG_OPEN_DIALOG, struct.pack("<B3s", dlg_id, b"\x00\x00\x00"))

    # -------------------------------------------------------------------------
    # Host Status Polling Loop (2s interval)
    # -------------------------------------------------------------------------
    def host_poll_loop(self) -> None:
        tick = 0
        last_cpu_bucket = -1
        while True:
            try:
                # 1) Network & Wi-Fi icon (on boot, then every 12s to avoid subprocess churn)
                if tick % 4 == 0:
                    st = self.net.query_state()
                    if st["eth_ip"]:
                        self.last_lan_ip = st["eth_ip"]
                    elif st["wifi_ip"]:
                        self.last_lan_ip = st["wifi_ip"]
                    if st["eth_up"] and st["eth_ip"]:
                        tip = f"Network: {st['eth_ip']} ({st['eth_iface']})"
                        if st["wifi_connected"]:
                            tip = f"LAN {st['eth_ip']} + Wi-Fi: {st['wifi_ssid']}"
                    elif st["wifi_connected"]:
                        tip = f"Wi-Fi: {st['wifi_ssid']} ({st['wifi_signal']}%) {st['wifi_ip']}"
                    elif st["wifi_present"]:
                        tip = f"Network: Disconnected (Click for Wi-Fi)"
                    else:
                        tip = "Network: Disconnected"
                    bgra = self.renderer.render_svg(
                        svg_net_icon(st["eth_up"], st["wifi_connected"], st["wifi_signal"]), 16
                    )
                    self.push_icon(TRAY_ID_HOST_NET, TKIND_HOST_NET, tip, bgra)

                    # Emit toast on live Wi-Fi connect/disconnect transition
                    if tick > 0 and st["wifi_connected"] != self.net.last_wifi_connected:
                        if st["wifi_connected"]:
                            self.send_notify("Wi-Fi", f"Connected to {st['wifi_ssid']}",
                                             f"IP: {st['wifi_ip'] or 'DHCP pending'} ({st['wifi_iface']})")
                        elif self.net.last_wifi_ssid:
                            self.send_notify("Wi-Fi", "Wi-Fi Disconnected",
                                             f"Disconnected from {self.net.last_wifi_ssid}")
                    self.net.last_wifi_connected = st["wifi_connected"]
                    self.net.last_wifi_ssid = st["wifi_ssid"]

                # 2) Audio Output Switcher icon (on boot, then every 12s)
                if tick % 4 == 0:
                    sinks, muted = self.audio.query_sinks()
                    if sinks:
                        def_s = next((s for s in sinks if s["is_default"]), sinks[0])
                        tip = f"Audio Output: {def_s['name']}"
                        if muted:
                            tip = f"Audio Output (Muted): {def_s['name']}"
                        self.push_icon(
                            TRAY_ID_HOST_AUDIO, TKIND_HOST_AUDIO, tip,
                            self.renderer.render_svg(svg_audio_switcher_icon(muted), 16),
                        )

                # 3) USB Hot-Plug icon (checks /sys/bus/usb/devices first -> 0 QMP/lsusb unless USB changed!)
                if tick % 2 == 0:
                    att, plug = self.usb.query_devices(force=False)
                    if att or plug:
                        tip = f"USB: {len(att)} attached, {len(plug)} available"
                        self.push_icon(
                            TRAY_ID_HOST_USB, TKIND_HOST_USB, tip,
                            self.renderer.render_svg(svg_usb_icon(), 16),
                        )
                        self._last_usb_visible = True
                    elif self._last_usb_visible:
                        self.remove_icon(TRAY_ID_HOST_USB)
                        self._last_usb_visible = False

                # 4) Host System Monitor tray icon (lightweight /proc only — dialog refreshes
                # are driven cleanly by tray98.exe's TIMER_SYSMON_POLL to prevent double-refresh jumps!)
                sm = self.sysmon.query(self.last_lan_ip, detailed=False)
                cpu_i = sm["cpu_pct_x10"] // 10
                cpu_bucket = cpu_i // 5
                if tick == 0 or cpu_bucket != last_cpu_bucket:
                    last_cpu_bucket = cpu_bucket
                    ram_u_gb = sm["ram_used_mb"] / 1024.0
                    ram_t_gb = sm["ram_total_mb"] / 1024.0
                    tip = f"Host CPU {cpu_i}% | RAM {ram_u_gb:.1f}/{ram_t_gb:.1f}G | GPU {sm['gpu_temp_c']}C"
                    self.push_icon(TRAY_ID_HOST_SYSMON, TKIND_HOST_SYSMON, tip, make_sysmon_cpu_bgra16(cpu_i))

                # 5) Enforce active user-selected scheduling policy on any newly-spawned Portal98 apps
                if os.path.exists(SCHED_CONF):
                    st_sc = self.sysmon.read_sched_state()
                    self.sysmon.apply_sched_policy(st_sc["pin_portal"], st_sc["nice0_portal"], write_conf=False)

                tick += 1
            except Exception as e:
                sys.stderr.write(f"[portal-trayd] poll error: {e}\n")
                sys.stderr.flush()
            time.sleep(3.0)

    # -------------------------------------------------------------------------
    # Linux StatusNotifierItem (SNI) & DBusMenu Integration
    # -------------------------------------------------------------------------
    def _dbus_get_prop(self, bus_name: str, obj_path: str, iface: str, prop: str):
        if not self.dbus_conn:
            return None
        params = gv_tuple([GLIB.g_variant_new_string(iface.encode()), GLIB.g_variant_new_string(prop.encode())])
        err = c_void_p(None)
        res = GIO.g_dbus_connection_call_sync(
            self.dbus_conn, bus_name.encode(), obj_path.encode(),
            b"org.freedesktop.DBus.Properties", b"Get", params, None, 0, 800, None, ctypes.byref(err)
        )
        if err.value:
            GLIB.g_error_free(err)
        if not res:
            return None
        outer = GLIB.g_variant_get_child_value(res, 0)
        inner = GLIB.g_variant_get_variant(outer)
        GLIB.g_variant_unref(outer)
        GLIB.g_variant_unref(res)
        return inner

    def _sni_extract_bgra16(self, bus_name: str, obj_path: str, iface: str) -> bytes:
        # 1) Try IconPixmap a(iiay)
        v_pix = self._dbus_get_prop(bus_name, obj_path, iface, "IconPixmap")
        if v_pix:
            try:
                n = GLIB.g_variant_n_children(v_pix)
                best = None
                for i in range(n):
                    tup = GLIB.g_variant_get_child_value(v_pix, i)
                    vw = GLIB.g_variant_get_child_value(tup, 0)
                    vh = GLIB.g_variant_get_child_value(tup, 1)
                    vb = GLIB.g_variant_get_child_value(tup, 2)
                    w = GLIB.g_variant_get_int32(vw)
                    h = GLIB.g_variant_get_int32(vh)
                    raw = gv_bytes(vb)
                    GLIB.g_variant_unref(vw); GLIB.g_variant_unref(vh); GLIB.g_variant_unref(vb); GLIB.g_variant_unref(tup)
                    if w > 0 and h > 0 and len(raw) >= w * h * 4:
                        score = abs(w - 32) if w >= 16 else (1000 - w)
                        if best is None or score < best[0]:
                            best = (score, w, h, raw)
                if best:
                    _, w, h, raw = best
                    return resample_to_bgra(raw, w, h, w * 4, 4, "argb_be", 16)
            finally:
                GLIB.g_variant_unref(v_pix)

        # 2) Try IconName + IconThemePath
        theme_path = ""
        v_tp = self._dbus_get_prop(bus_name, obj_path, iface, "IconThemePath")
        if v_tp:
            theme_path = gv_str(v_tp)
            GLIB.g_variant_unref(v_tp)
        v_in = self._dbus_get_prop(bus_name, obj_path, iface, "IconName")
        if v_in:
            iname = gv_str(v_in)
            GLIB.g_variant_unref(v_in)
            fpath = resolve_icon_file(iname, theme_path)
            if fpath:
                bgra = self.renderer.render_file(fpath, 16)
                if bgra:
                    return bgra

        return self.renderer.render_svg(SVG_NOTIFY_BELL, 16)

    def refresh_sni_item(self, key: str) -> None:
        item = self.sni_items.get(key)
        if not item or not self.dbus_conn:
            return
        bus_name, obj_path, iface = item["bus"], item["path"], item["iface"]

        title = ""
        v_t = self._dbus_get_prop(bus_name, obj_path, iface, "Title")
        if v_t:
            title = gv_str(v_t)
            GLIB.g_variant_unref(v_t)
        if not title:
            v_id = self._dbus_get_prop(bus_name, obj_path, iface, "Id")
            if v_id:
                title = gv_str(v_id)
                GLIB.g_variant_unref(v_id)

        # ToolTip: (sa(iiay)ss) -> prefer non-empty tooltip title
        v_tt = self._dbus_get_prop(bus_name, obj_path, iface, "ToolTip")
        if v_tt:
            try:
                if GLIB.g_variant_n_children(v_tt) >= 3:
                    vt2 = GLIB.g_variant_get_child_value(v_tt, 2)
                    tt_str = gv_str(vt2)
                    GLIB.g_variant_unref(vt2)
                    if tt_str:
                        title = tt_str
            finally:
                GLIB.g_variant_unref(v_tt)

        v_menu = self._dbus_get_prop(bus_name, obj_path, iface, "Menu")
        if v_menu:
            item["menu_path"] = gv_str(v_menu)
            GLIB.g_variant_unref(v_menu)

        item["title"] = title or bus_name
        bgra16 = self._sni_extract_bgra16(bus_name, obj_path, iface)
        self.push_icon(item["icon_id"], TKIND_LINUX_SNI, item["title"], bgra16)

    def register_sni(self, sender: str, service: str) -> None:
        if service.startswith("/"):
            bus_name, obj_path = sender, service
        else:
            bus_name, obj_path = service, "/StatusNotifierItem"
        key = f"{bus_name}|{obj_path}"
        if key not in self.sni_items:
            iid = self.next_linux_id
            self.next_linux_id += 1
            self.sni_items[key] = {
                "icon_id": iid,
                "bus": bus_name,
                "sender": sender,
                "path": obj_path,
                "iface": "org.kde.StatusNotifierItem",
                "menu_path": "/MenuBar",
                "title": bus_name,
            }
            sys.stderr.write(f"[portal-trayd] Registered SNI icon #{iid}: {bus_name} {obj_path}\n")
            sys.stderr.flush()
        self.refresh_sni_item(key)

    def unregister_sni_by_owner(self, owner: str) -> None:
        drop = [k for k, v in self.sni_items.items() if v["bus"] == owner or v["sender"] == owner]
        for k in drop:
            iid = self.sni_items[k]["icon_id"]
            del self.sni_items[k]
            self.remove_icon(iid)
            sys.stderr.write(f"[portal-trayd] Unregistered SNI icon #{iid} (owner {owner} exited)\n")
            sys.stderr.flush()

    def _sni_activate(self, item: dict) -> None:
        if not self.dbus_conn:
            return
        params = gv_tuple([GLIB.g_variant_new_int32(0), GLIB.g_variant_new_int32(0)])
        err = c_void_p(None)
        res = GIO.g_dbus_connection_call_sync(
            self.dbus_conn, item["bus"].encode(), item["path"].encode(),
            item["iface"].encode(), b"Activate", params, None, 0, 800, None, ctypes.byref(err)
        )
        if err.value:
            GLIB.g_error_free(err)
        if res:
            GLIB.g_variant_unref(res)
        self.raise_portal_for_app(item.get("title", ""))

    def _parse_dbusmenu_node(self, node_v, parent_id: int, out: list[dict]) -> None:
        # node_v is (ia{sv}av)
        if not node_v or GLIB.g_variant_n_children(node_v) < 3:
            return
        v_id = GLIB.g_variant_get_child_value(node_v, 0)
        v_props = GLIB.g_variant_get_child_value(node_v, 1)
        v_kids = GLIB.g_variant_get_child_value(node_v, 2)
        mid = GLIB.g_variant_get_int32(v_id)

        props = {}
        n_p = GLIB.g_variant_n_children(v_props)
        for i in range(n_p):
            kv = GLIB.g_variant_get_child_value(v_props, i)
            vk = GLIB.g_variant_get_child_value(kv, 0)
            vv = GLIB.g_variant_get_child_value(kv, 1)
            k = gv_str(vk)
            inner = GLIB.g_variant_get_variant(vv)
            ts = GLIB.g_variant_get_type_string(inner)
            if ts == b"s":
                props[k] = gv_str(inner)
            elif ts == b"b":
                props[k] = bool(GLIB.g_variant_get_boolean(inner))
            elif ts == b"i":
                props[k] = GLIB.g_variant_get_int32(inner)
            GLIB.g_variant_unref(inner); GLIB.g_variant_unref(vk); GLIB.g_variant_unref(vv); GLIB.g_variant_unref(kv)

        visible = props.get("visible", True)
        n_kids = GLIB.g_variant_n_children(v_kids)
        if mid != 0 and visible:
            flags = 0
            if props.get("type") == "separator":
                flags |= TMENU_SEP
            if not props.get("enabled", True):
                flags |= TMENU_DISABLED
            if props.get("toggle-state", 0) == 1:
                flags |= TMENU_CHECKED
            if n_kids > 0:
                flags |= TMENU_SUBMENU
            label = str(props.get("label", "")).replace("_", "")
            if (flags & TMENU_SEP) or label:
                out.append({"id": mid, "parent": parent_id, "flags": flags, "label": label[:62]})

        if visible:
            child_parent = mid if mid != 0 else 0
            for i in range(n_kids):
                kc = GLIB.g_variant_get_child_value(v_kids, i)
                inner = GLIB.g_variant_get_variant(kc)
                self._parse_dbusmenu_node(inner, child_parent, out)
                GLIB.g_variant_unref(inner); GLIB.g_variant_unref(kc)

        GLIB.g_variant_unref(v_id); GLIB.g_variant_unref(v_props); GLIB.g_variant_unref(v_kids)

    def _sni_show_menu(self, item: dict, x: int, y: int) -> None:
        items = []
        if self.dbus_conn and item.get("menu_path"):
            # Notify AboutToShow first
            p_ats = gv_tuple([GLIB.g_variant_new_int32(0)])
            err = c_void_p(None)
            r = GIO.g_dbus_connection_call_sync(
                self.dbus_conn, item["bus"].encode(), item["menu_path"].encode(),
                b"com.canonical.dbusmenu", b"AboutToShow", p_ats, None, 0, 500, None, ctypes.byref(err)
            )
            if err.value: GLIB.g_error_free(err)
            if r: GLIB.g_variant_unref(r)

            p_gl = gv_tuple([
                GLIB.g_variant_new_int32(0),
                GLIB.g_variant_new_int32(-1),
                gv_strv([]),
            ])
            err = c_void_p(None)
            res = GIO.g_dbus_connection_call_sync(
                self.dbus_conn, item["bus"].encode(), item["menu_path"].encode(),
                b"com.canonical.dbusmenu", b"GetLayout", p_gl, None, 0, 800, None, ctypes.byref(err)
            )
            if err.value: GLIB.g_error_free(err)
            if res:
                if GLIB.g_variant_n_children(res) >= 2:
                    root_node = GLIB.g_variant_get_child_value(res, 1)
                    self._parse_dbusmenu_node(root_node, 0, items)
                    GLIB.g_variant_unref(root_node)
                GLIB.g_variant_unref(res)

        if not items:
            items = [{"id": 999901, "parent": 0, "flags": 0, "label": f"Open {item['title'][:50]}"}]
        self.send_menu(item["icon_id"], x, y, items[:64])

    def _sni_menu_click(self, item: dict, menu_id: int) -> None:
        if menu_id == 999901:
            self._sni_activate(item)
            return
        if not self.dbus_conn or not item.get("menu_path"):
            return
        params = gv_tuple([
            GLIB.g_variant_new_int32(menu_id),
            GLIB.g_variant_new_string(b"clicked"),
            GLIB.g_variant_new_variant(GLIB.g_variant_new_string(b"")),
            GLIB.g_variant_new_uint32(int(time.time()) & 0xFFFFFFFF),
        ])
        err = c_void_p(None)
        res = GIO.g_dbus_connection_call_sync(
            self.dbus_conn, item["bus"].encode(), item["menu_path"].encode(),
            b"com.canonical.dbusmenu", b"Event", params, None, 0, 800, None, ctypes.byref(err)
        )
        if err.value: GLIB.g_error_free(err)
        if res: GLIB.g_variant_unref(res)

    # -------------------------------------------------------------------------
    # Focus Matching Portal Window
    # -------------------------------------------------------------------------
    def raise_portal_for_app(self, app_hint: str) -> None:
        hint = (app_hint or "").lower()
        for info_p in sorted(glob.glob(os.path.join(RUN_DIR, "portal-slot-*.info"))):
            try:
                txt = open(info_p, "r", encoding="utf-8", errors="ignore").read().lower()
                if hint and (hint in txt or ("falkon" in hint and "browser" in txt)
                             or ("chromium" in hint and ("browser" in txt or "chromium" in txt))
                             or ("discord" in hint and "discord" in txt)):
                    send_unix_cmd(info_p[:-5] + ".sock", "RAISE\n", timeout=1.5)
                    return
            except OSError:
                pass

    # -------------------------------------------------------------------------
    # Host Icon Click & Menu Action Dispatch
    # -------------------------------------------------------------------------
    def handle_icon_click(self, icon_id: int, button: int, x: int, y: int) -> None:
        if icon_id == TRAY_ID_HOST_NET:
            if button in (TCLICK_LEFT, TCLICK_DBLCLICK):
                self.send_wifi_state()
                self.send_open_dialog(TDLG_WIFI)
            else:
                st = self.net.query_state()
                items = []
                acts = {}
                mid = 1
                hdr_txt = f"LAN: {st['eth_ip']}" if (st["eth_up"] and st["eth_ip"]) else "LAN: Disconnected"
                items.append({"id": mid, "flags": TMENU_DISABLED, "label": hdr_txt}); mid += 1
                if st["wifi_present"]:
                    w_txt = f"Wi-Fi: {st['wifi_ssid']} ({st['wifi_signal']}%)" if st["wifi_connected"] else "Wi-Fi: Disconnected"
                    items.append({"id": mid, "flags": TMENU_DISABLED, "label": w_txt}); mid += 1
                items.append({"id": mid, "flags": TMENU_SEP, "label": ""}); mid += 1
                items.append({"id": mid, "flags": 0, "label": "Open Network & Wi-Fi Picker..."}); acts[mid] = ("open_wifi", None); mid += 1
                if st["wifi_present"]:
                    items.append({"id": mid, "flags": 0, "label": "Scan Wi-Fi Networks"}); acts[mid] = ("wifi_scan", None); mid += 1
                    if st["wifi_connected"]:
                        items.append({"id": mid, "flags": 0, "label": f"Disconnect ({st['wifi_ssid']})"}); acts[mid] = ("wifi_disc", None); mid += 1
                self.host_menu_actions[icon_id] = acts
                self.send_menu(icon_id, x, y, items)
            return

        if icon_id == TRAY_ID_HOST_AUDIO:
            sinks, muted = self.audio.query_sinks()
            items = []
            acts = {}
            mid = 1
            items.append({"id": mid, "flags": TMENU_DISABLED, "label": "Host Audio Outputs (PipeWire)"}); mid += 1
            items.append({"id": mid, "flags": TMENU_SEP, "label": ""}); mid += 1
            for s in sinks:
                fl = TMENU_CHECKED if s["is_default"] else 0
                items.append({"id": mid, "flags": fl, "label": s["name"]})
                acts[mid] = ("audio_sink", s["id"]); mid += 1
            items.append({"id": mid, "flags": TMENU_SEP, "label": ""}); mid += 1
            items.append({"id": mid, "flags": TMENU_CHECKED if muted else 0, "label": "Mute Master Audio"})
            acts[mid] = ("audio_mute", None); mid += 1
            items.append({"id": mid, "flags": 0, "label": "Open Win98 Volume Control..."})
            acts[mid] = ("audio_sndvol", None); mid += 1
            self.host_menu_actions[icon_id] = acts
            self.send_menu(icon_id, x, y, items)
            return

        if icon_id == TRAY_ID_HOST_USB:
            att, plug = self.usb.query_devices()
            items = []
            acts = {}
            mid = 1
            if att:
                items.append({"id": mid, "flags": TMENU_DISABLED, "label": "Safely Remove from Win98:"}); mid += 1
                for d in att:
                    items.append({"id": mid, "flags": 0, "label": f"Eject {d['label']}"})
                    acts[mid] = ("usb_del", d); mid += 1
            if plug:
                if att:
                    items.append({"id": mid, "flags": TMENU_SEP, "label": ""}); mid += 1
                items.append({"id": mid, "flags": TMENU_DISABLED, "label": "Attach Host USB to Win98:"}); mid += 1
                for d in plug:
                    items.append({"id": mid, "flags": 0, "label": f"Attach {d['label']}"})
                    acts[mid] = ("usb_add", d); mid += 1
            if not att and not plug:
                items.append({"id": mid, "flags": TMENU_DISABLED, "label": "No pluggable USB devices"}); mid += 1
            self.host_menu_actions[icon_id] = acts
            self.send_menu(icon_id, x, y, items)
            return

        if icon_id == TRAY_ID_HOST_SYSMON:
            if button in (TCLICK_LEFT, TCLICK_DBLCLICK):
                self.sysmon_open_until = time.time() + 120.0
                self.send_sysmon_data()
                self.send_open_dialog(TDLG_SYSMON)
            else:
                upd = self._load_update_status()
                items = [
                    {"id": 1, "flags": 0, "label": "Open Host System Monitor..."},
                    {"id": 2, "flags": 0, "label": "Open Linux Terminal"},
                    {"id": 3, "flags": TMENU_SEP, "label": ""},
                    {"id": 4, "flags": 0, "label": "Sync Linux Apps & Icons"},
                    {"id": 5, "flags": TMENU_SEP, "label": ""},
                ]
                acts = {
                    1: ("open_sysmon", None),
                    2: ("open_term", None),
                    4: ("sync_apps", None),
                }
                mid = 6
                if upd.get("update_available") and upd.get("latest"):
                    ver = str(upd.get("latest"))[:16]
                    items.append({"id": mid, "flags": 0, "label": f"Install Update v{ver} (Snapshot + Reboot)"})
                    acts[mid] = ("install_update", ver)
                    mid += 1
                items.append({"id": mid, "flags": 0, "label": "Check for 98-Forever Updates..."})
                acts[mid] = ("check_update", None)
                mid += 1
                items.append({"id": mid, "flags": 0, "label": "Report a Bug / Collect Logs..."})
                acts[mid] = ("bug_report", None)
                mid += 1
                crash_dir = os.path.join(self.data_dir, "CrashReports")
                if os.path.isdir(crash_dir) and glob.glob(os.path.join(crash_dir, "*.zip")):
                    items.append({"id": mid, "flags": 0, "label": "Open Crash Reports (L:\\CrashReports)"})
                    acts[mid] = ("open_crashes", None)
                    mid += 1
                self.host_menu_actions[icon_id] = acts
                self.send_menu(icon_id, x, y, items)
            return

        # Linux SNI item
        for item in list(self.sni_items.values()):
            if item["icon_id"] == icon_id:
                if button in (TCLICK_LEFT, TCLICK_DBLCLICK):
                    self._sni_activate(item)
                else:
                    self._sni_show_menu(item, x, y)
                return

    def handle_menu_select(self, icon_id: int, item_id: int) -> None:
        if icon_id < TRAY_ID_LINUX_BASE:
            act = self.host_menu_actions.get(icon_id, {}).get(item_id)
            if not act:
                return
            kind, arg = act
            if kind == "open_wifi":
                self.send_wifi_state()
                self.send_open_dialog(TDLG_WIFI)
            elif kind == "wifi_scan":
                self.net.handle_req(TWIFI_SCAN, "", "")
                self.send_wifi_state()
            elif kind == "wifi_disc":
                self.net.handle_req(TWIFI_DISCONNECT, "", "")
                self.send_wifi_state()
            elif kind == "audio_sink":
                run_cmd(["wpctl", "set-default", str(arg)], timeout=2.0)
            elif kind == "audio_mute":
                run_cmd(["wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle"], timeout=2.0)
            elif kind == "audio_sndvol":
                send_unix_cmd(BRIDGE_SOCK, "SHELL_EXEC SNDVOL32.EXE\t\t\n")
            elif kind == "usb_add":
                ok, msg = self.usb.qmp_exec({
                    "execute": "device_add",
                    "arguments": {
                        "driver": "usb-host", "bus": "ehci.0",
                        "vendorid": int(arg["vid"], 16), "productid": int(arg["pid"], 16),
                        "id": arg["qmp_id"],
                    },
                })
                self.send_notify("USB Devices", f"Attached {arg['label']}" if ok else "USB Attach Failed", msg)
            elif kind == "usb_del":
                ok, msg = self.usb.qmp_exec({"execute": "device_del", "arguments": {"id": arg["qmp_id"]}})
                self.send_notify("USB Devices", f"Safely Removed {arg['label']}" if ok else "USB Remove Failed", msg)
            elif kind == "open_sysmon":
                self.sysmon_open_until = time.time() + 120.0
                self.send_sysmon_data()
                self.send_open_dialog(TDLG_SYSMON)
            elif kind == "open_term":
                send_unix_cmd(BRIDGE_SOCK, "LAUNCH_PORTAL term\t\n")
            elif kind == "sync_apps":
                subprocess.Popen(["/usr/local/bin/portal-appsync"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            elif kind == "check_update":
                threading.Thread(target=self._run_update_check, args=(True,), daemon=True).start()
            elif kind == "install_update":
                threading.Thread(target=self._run_install_update, args=(str(arg or ""),), daemon=True).start()
            elif kind == "bug_report":
                threading.Thread(target=self._run_bug_report, daemon=True).start()
            elif kind == "open_crashes":
                send_unix_cmd(BRIDGE_SOCK, "SHELL_EXEC EXPLORER.EXE\tL:\\CrashReports\t\n")
            return

        for item in list(self.sni_items.values()):
            if item["icon_id"] == icon_id:
                self._sni_menu_click(item, item_id)
                return

    # -------------------------------------------------------------------------
    # Appliance Updates, Deferred Guest Driver Sync & Crash Reporting
    # -------------------------------------------------------------------------
    def _load_update_status(self) -> dict:
        try:
            if os.path.isfile(self.update_status_path):
                with open(self.update_status_path, "r", encoding="utf-8") as f:
                    data = json.load(f)
                if isinstance(data, dict):
                    self.update_status = data
                    return data
        except Exception:
            pass
        return self.update_status

    def _register_notif_cb(self, nid: int, cb) -> None:
        self.notif_callbacks[nid] = cb
        if len(self.notif_callbacks) > 32:
            self.notif_callbacks.pop(next(iter(self.notif_callbacks)))

    def _open_url_portal(self, url: str) -> None:
        if not url or not url.startswith(("https://", "http://")):
            return
        opener = "/usr/local/bin/portal-open" if os.path.isfile("/usr/local/bin/portal-open") else "xdg-open"
        try:
            subprocess.Popen([opener, url], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        except OSError:
            pass

    def _run_update_check(self, interactive: bool = False) -> None:
        if not os.path.isfile("/usr/local/bin/win98-updater"):
            if interactive:
                self.send_notify("98-Forever Updates", "Updater not installed",
                                 "/usr/local/bin/win98-updater is missing.")
            return
        ico = self.renderer.render_svg(SVG_UPDATE_ICON, 32)
        if interactive:
            self.send_notify("98-Forever Updates", "Checking GitHub Releases...",
                             "Contacting github.com for the latest release.", bgra32=ico, timeout_ms=3500)
        try:
            p = subprocess.run(
                ["/usr/local/bin/win98-updater", "check", "--json"],
                capture_output=True, text=True, timeout=25,
            )
            data = json.loads(p.stdout) if p.stdout.strip().startswith("{") else {}
        except Exception as e:
            if interactive:
                self.send_notify("98-Forever Updates", "Update check failed", str(e)[:180], bgra32=ico)
            return
        if not data:
            if interactive:
                self.send_notify("98-Forever Updates", "Update check failed",
                                 "Could not parse response from win98-updater.", bgra32=ico)
            return
        if data.get("offline"):
            if interactive:
                self.send_notify("98-Forever Updates", "Cannot reach GitHub",
                                 str(data.get("error") or "Host appears offline.")[:200], bgra32=ico)
            return
        self.update_status = data
        inst = str(data.get("installed") or "unknown")
        latest = str(data.get("latest") or inst)
        rel_url = str(data.get("release_url") or "")
        if data.get("update_available"):
            if interactive or self._notified_update_ver != latest:
                self._notified_update_ver = latest
                nid = self.send_notify(
                    "98-Forever Updates",
                    f"98-Forever v{latest} is available!",
                    f"Installed: v{inst}. Click to view release notes, or right-click System Monitor to update.",
                    bgra32=ico, timeout_ms=9000,
                )
                if rel_url:
                    self._register_notif_cb(nid, lambda act, u=rel_url: self._open_url_portal(u) if act == 0 else None)
        elif interactive:
            self.send_notify(
                "98-Forever Updates",
                f"98-Forever v{inst} is up to date",
                "You are running the latest release on this channel.",
                bgra32=ico, timeout_ms=4500,
            )

    def _run_install_update(self, target_ver: str) -> None:
        if self._update_busy:
            self.send_notify("98-Forever Updates", "Update already in progress",
                             "Please wait while the update finishes.")
            return
        self._update_busy = True
        ico = self.renderer.render_svg(SVG_UPDATE_ICON, 32)
        try:
            ver_label = f"v{target_ver}" if target_ver else "latest"
            self.send_notify(
                "98-Forever Updates",
                f"Installing 98-Forever {ver_label}...",
                "Downloading & SHA-256 verifying package, snapshotting disk, and staging Win98 drivers.",
                bgra32=ico, timeout_ms=10000,
            )
            p = subprocess.run(
                ["sudo", "-n", "/usr/local/bin/win98-ctl", "update", "--yes"],
                capture_output=True, text=True, timeout=600,
            )
            if p.returncode != 0:
                err_lines = [ln.strip() for ln in (p.stderr + "\n" + p.stdout).splitlines() if ln.strip()]
                tail = err_lines[-1] if err_lines else f"exit code {p.returncode}"
                self.send_notify(
                    "98-Forever Updates",
                    "Update failed (system untouched)",
                    tail[:220],
                    bgra32=self.renderer.render_svg(SVG_CRASH_ICON, 32),
                    timeout_ms=9000,
                )
        except Exception as e:
            self.send_notify(
                "98-Forever Updates",
                "Update error",
                str(e)[:220],
                bgra32=self.renderer.render_svg(SVG_CRASH_ICON, 32),
                timeout_ms=9000,
            )
        finally:
            self._update_busy = False

    def _run_bug_report(self) -> None:
        if not os.path.isfile("/usr/local/bin/win98-crash-report"):
            self.send_notify("98-Forever Crash Handler", "Crash reporter not installed",
                             "/usr/local/bin/win98-crash-report is missing.")
            return
        ico = self.renderer.render_svg(SVG_CRASH_ICON, 32)
        self.send_notify("98-Forever Crash Handler", "Collecting privacy-scrubbed logs...",
                         "Redacting passwords/IPs and preparing GitHub Issue...",
                         bgra32=ico, timeout_ms=4000)
        try:
            p = subprocess.run(
                ["/usr/local/bin/win98-crash-report", "open", "--upload", "--log-dir", self.log_dir],
                capture_output=True, text=True, timeout=35,
            )
            if p.returncode == 0:
                nid = self.send_notify(
                    "98-Forever Crash Handler",
                    "Bug report ready (GitHub Issue opened)",
                    "Scrubbed .zip saved to L:\\CrashReports. Click here to open folder.",
                    bgra32=ico, timeout_ms=8000,
                )
                self.notif_open_paths[nid] = "L:\\CrashReports"
            else:
                self.send_notify("98-Forever Crash Handler", "Bug report failed",
                                 (p.stderr or p.stdout or "Unknown error").strip()[:200], bgra32=ico)
        except Exception as e:
            self.send_notify("98-Forever Crash Handler", "Bug report error", str(e)[:200], bgra32=ico)

    def _post_connect_housekeeping(self) -> None:
        time.sleep(6.0)
        # 1) Check for unacknowledged crash recovery bundle from previous session
        latest_crash = os.path.join(self.log_dir, "crashes", "latest.json")
        if os.path.isfile(latest_crash):
            try:
                meta = json.load(open(latest_crash, "r", encoding="utf-8"))
                if isinstance(meta, dict) and meta.get("unacked"):
                    ico = self.renderer.render_svg(SVG_CRASH_ICON, 32)
                    sig = str(meta.get("signature") or meta.get("reason") or "crash")[:64]
                    wpath = str(meta.get("win98_path") or "L:\\CrashReports")
                    nid = self.send_notify(
                        "98-Forever Crash Handler",
                        "Windows 98 recovered from a crash",
                        f"{sig} | Saved to {wpath}. Click to report on GitHub.",
                        bgra32=ico, timeout_ms=12000,
                    )
                    def _on_crash_toast(action: int) -> None:
                        if action == 0:
                            self._run_bug_report()
                        else:
                            subprocess.run(
                                ["/usr/local/bin/win98-crash-report", "ack", "--log-dir", self.log_dir],
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=5,
                            )
                    self._register_notif_cb(nid, _on_crash_toast)
            except Exception:
                pass

        # 2) Deferred Win98 guest driver sync (ONLY when an offline host .deb update wrote pending-guest-sync.json!)
        pending_sync = "/var/cache/win98-appliance/updates/pending-guest-sync.json"
        if os.path.isfile(pending_sync) and os.path.isfile("/usr/local/bin/win98-updater"):
            for _ in range(25):
                if os.path.isdir(os.path.join(self.c_mount, "WINDOWS")) or os.path.isdir(os.path.join(self.c_mount, "windows")):
                    break
                time.sleep(1.5)
            try:
                p = subprocess.run(
                    ["/usr/local/bin/win98-updater", "stage-guest", "--check", "--json", "--c-mount", self.c_mount],
                    capture_output=True, text=True, timeout=20,
                )
                chk = json.loads(p.stdout) if p.stdout.strip().startswith("{") else {}
                if chk.get("mounted") and chk.get("needs_sync"):
                    p2 = subprocess.run(
                        ["/usr/local/bin/win98-updater", "stage-guest", "--json", "--c-mount", self.c_mount],
                        capture_output=True, text=True, timeout=30,
                    )
                    res = json.loads(p2.stdout) if p2.stdout.strip().startswith("{") else {}
                    cnt = int(res.get("staged_count") or 0)
                    if cnt > 0:
                        ver = str(res.get("target_version") or "")
                        self.send_notify(
                            "98-Forever Updates",
                            f"Win98 guest drivers staged (v{ver})",
                            f"{cnt} updated Pure-VirtIO driver(s) ready. Restart Windows 98 SE to activate.",
                            bgra32=self.renderer.render_svg(SVG_UPDATE_ICON, 32),
                            timeout_ms=10000,
                        )
                if chk.get("mounted"):
                    try:
                        os.unlink(pending_sync)
                    except OSError:
                        pass
            except Exception:
                pass

        # 3) Throttled background GitHub Releases check (at most once every 24h)
        if os.environ.get("WIN98_AUTO_UPDATE_CHECK", "1") != "0":
            time.sleep(30.0)
            cached = self._load_update_status()
            last_epoch = int(cached.get("checked_epoch") or 0) if isinstance(cached, dict) else 0
            if (time.time() - last_epoch) >= 86400:
                self._run_update_check(interactive=False)
            elif cached and cached.get("update_available") and cached.get("latest"):
                latest = str(cached["latest"])
                if self._notified_update_ver != latest:
                    self._notified_update_ver = latest
                    inst = str(cached.get("installed") or "unknown")
                    rel_url = str(cached.get("release_url") or "")
                    nid = self.send_notify(
                        "98-Forever Updates",
                        f"98-Forever v{latest} is available!",
                        f"Installed: v{inst}. Click for release notes, or right-click System Monitor to update.",
                        bgra32=self.renderer.render_svg(SVG_UPDATE_ICON, 32),
                        timeout_ms=9000,
                    )
                    if rel_url:
                        self._register_notif_cb(nid, lambda act, u=rel_url: self._open_url_portal(u) if act == 0 else None)

    # -------------------------------------------------------------------------
    # Incoming Messages from Win98 tray98.exe
    # -------------------------------------------------------------------------
    def handle_guest_msg(self, mtype: int, payload: bytes) -> None:
        if mtype == TMSG_HELLO:
            ver = 1
            if len(payload) >= 4:
                ver = struct.unpack("<I", payload[:4])[0]
            self.client_proto_ver = ver
            sys.stderr.write(f"[portal-trayd] Win98 tray98.exe connected (proto v{ver})!\n")
            sys.stderr.flush()
            self.resend_all_icons()
            if not self._post_connect_started:
                self._post_connect_started = True
                threading.Thread(target=self._post_connect_housekeeping, daemon=True).start()
        elif mtype == TMSG_ICON_CLICK and len(payload) >= 12:
            icon_id, btn, _, x, y = struct.unpack("<IB3shh", payload[:12])
            threading.Thread(target=self.handle_icon_click, args=(icon_id, btn, x, y), daemon=True).start()
        elif mtype == TMSG_MENU_SELECT and len(payload) >= 8:
            icon_id, item_id = struct.unpack("<II", payload[:8])
            threading.Thread(target=self.handle_menu_select, args=(icon_id, item_id), daemon=True).start()
        elif mtype == TMSG_NOTIFY_CLICK and len(payload) >= 8:
            nid, action = struct.unpack("<IB", payload[:5])
            cb = self.notif_callbacks.pop(nid, None)
            open_path = self.notif_open_paths.pop(nid, "")
            app = self.notif_apps.get(nid, "")
            if cb is not None:
                threading.Thread(target=cb, args=(action,), daemon=True).start()
            elif action == 0:
                if open_path:
                    send_unix_cmd(BRIDGE_SOCK, f"SHELL_EXEC EXPLORER.EXE\t{open_path}\t\n")
                elif app:
                    self.raise_portal_for_app(app)
            if self.dbus_conn:
                reason = 2 if action == 1 else 2
                args = gv_tuple([GLIB.g_variant_new_uint32(nid), GLIB.g_variant_new_uint32(reason)])
                GIO.g_dbus_connection_emit_signal(
                    self.dbus_conn, None, b"/org/freedesktop/Notifications",
                    b"org.freedesktop.Notifications", b"NotificationClosed", args, None
                )
        elif mtype == TMSG_FG_RECT and len(payload) >= 16:
            rid, left, top, right, bottom, valid, is_fs, _ = struct.unpack("<IhhhhBBH", payload[:16])
            with self.fg_lock:
                waiter = self.fg_waiters.get(rid)
            if waiter is not None:
                ev, res = waiter
                res.update({
                    "left": left, "top": top, "right": right, "bottom": bottom,
                    "valid": bool(valid), "is_fullscreen": bool(is_fs),
                })
                ev.set()
        elif mtype == TMSG_WIFI_REQ and len(payload) >= 196:
            op = payload[0]
            ssid = payload[4:68].split(b"\x00", 1)[0].decode("cp1252", errors="replace").strip()
            pw = payload[68:196].split(b"\x00", 1)[0].decode("cp1252", errors="replace")
            def _do_wifi():
                ok, msg = self.net.handle_req(op, ssid, pw)
                self.send_action_result(ok, TRES_WIFI, msg)
                self.send_wifi_state()
            threading.Thread(target=_do_wifi, daemon=True).start()
        elif mtype == TMSG_SYSMON_REQ and len(payload) >= 8:
            op, pid = struct.unpack("<B3xI", payload[:8])
            if op == TSYSMON_POLL:
                self.sysmon_open_until = time.time() + 10.0
                threading.Thread(target=self.send_sysmon_data, daemon=True).start()
            elif op in (TSYSMON_KILL_TERM, TSYSMON_KILL_KILL):
                def _do_kill():
                    ok, msg = self.sysmon.kill_pid(pid, force=(op == TSYSMON_KILL_KILL))
                    self.send_action_result(ok, TRES_SYSMON, msg)
                    time.sleep(0.3)
                    self.send_sysmon_data()
                threading.Thread(target=_do_kill, daemon=True).start()
            elif op == TSYSMON_FOCUS_SLOT:
                sock_p = os.path.join(RUN_DIR, f"portal-slot-{pid}.sock")
                ok = bool(send_unix_cmd(sock_p, "RAISE\n"))
                self.send_action_result(ok, TRES_SYSMON, f"Focused slot {pid}" if ok else "Window not running")
            elif op == TSYSMON_OPEN_TERM:
                send_unix_cmd(BRIDGE_SOCK, "LAUNCH_PORTAL term\t\n")
            elif op == TSYSMON_SET_SCHED:
                def _do_sched():
                    pin_p = bool(pid & TSCHED_PIN_PORTAL)
                    nice0_p = bool(pid & TSCHED_NICE0_PORTAL)
                    ok, msg = self.sysmon.apply_sched_policy(pin_p, nice0_p)
                    self.send_action_result(ok, TRES_SYSMON, msg)
                    self.send_sysmon_data()
                threading.Thread(target=_do_sched, daemon=True).start()

    # -------------------------------------------------------------------------
    # TCP Server Thread (127.0.0.1:9900) & Unix Control Socket Thread
    # -------------------------------------------------------------------------
    @staticmethod
    def _recv_exact(sock: socket.socket, n: int) -> bytes | None:
        buf = bytearray()
        while len(buf) < n:
            chunk = sock.recv(n - len(buf))
            if not chunk:
                return None
            buf += chunk
        return bytes(buf)

    def tcp_server_loop(self) -> None:
        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind(("127.0.0.1", TRAY_PORT))
        srv.listen(4)
        sys.stderr.write(f"[portal-trayd] Listening on 127.0.0.1:{TRAY_PORT} for Win98 tray98.exe\n")
        sys.stderr.flush()

        while True:
            try:
                cli, _ = srv.accept()
                cli.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                with self.conn_lock:
                    if self.client_sock:
                        try:
                            self.client_sock.close()
                        except OSError:
                            pass
                    self.client_sock = cli
                while True:
                    hdr_b = self._recv_exact(cli, 12)
                    if not hdr_b:
                        break
                    magic, mtype, _, mlen = struct.unpack("<IHHI", hdr_b)
                    if magic != TRAY_MAGIC or mlen > 65536:
                        break
                    body = self._recv_exact(cli, mlen) if mlen > 0 else b""
                    if body is None:
                        break
                    self.handle_guest_msg(mtype, body)
            except OSError:
                pass
            finally:
                with self.conn_lock:
                    if self.client_sock:
                        try:
                            self.client_sock.close()
                        except OSError:
                            pass
                        self.client_sock = None

    def query_win98_fg_rect(self, timeout: float = 0.4) -> dict | None:
        with self.conn_lock:
            if not self.client_sock or self.client_proto_ver < 3:
                return None
        ev = threading.Event()
        res: dict = {}
        with self.fg_lock:
            rid = self.fg_seq
            self.fg_seq = (self.fg_seq + 1) & 0xFFFFFFFF
            if self.fg_seq == 0:
                self.fg_seq = 1
            self.fg_waiters[rid] = (ev, res)
        try:
            self.send_msg(TMSG_GET_FG_RECT, struct.pack("<I", rid))
            if ev.wait(timeout):
                return res
            return None
        finally:
            with self.fg_lock:
                self.fg_waiters.pop(rid, None)

    def handle_screenshot_capture(self, mode: int, cx: int, cy: int, cw: int, ch: int, raw_path: str) -> None:
        try:
            with open(raw_path, "rb") as f:
                hdr = f.read(16)
                if len(hdr) != 16:
                    return
                magic, w, h, _ = struct.unpack("<4sIII", hdr)
                if magic != b"SH98" or w < 1 or h < 1 or w > 4096 or h > 4096:
                    return
                need = w * h * 3
                rgb = f.read(need)
                if len(rgb) != need:
                    return
        except OSError as e:
            sys.stderr.write(f"[portal-trayd] Screenshot read failed ({raw_path}): {e}\n")
            sys.stderr.flush()
            return
        finally:
            try:
                os.unlink(raw_path)
            except OSError:
                pass

        fg_info = self.query_win98_fg_rect(0.4)
        is_fs = bool(fg_info and fg_info.get("is_fullscreen"))

        # Alt+PrintScreen (mode == 2): crop to active Stage-3 CSD window or Win98 foreground window
        out_w, out_h, out_rgb = w, h, bytearray(rgb)
        kind_label = "Screenshot"
        if mode == 2:
            if cw > 0 and ch > 0:
                out_w, out_h, out_rgb = crop_rgb24(out_rgb, w, h, cx, cy, cx + cw, cy + ch)
                kind_label = "Window Screenshot"
            elif fg_info and fg_info.get("valid") and not is_fs:
                fx0 = int(fg_info["left"])
                fy0 = int(fg_info["top"])
                fx1 = int(fg_info["right"])
                fy1 = int(fg_info["bottom"])
                if fx1 - fx0 >= 16 and fy1 - fy0 >= 16:
                    out_w, out_h, out_rgb = crop_rgb24(out_rgb, w, h, fx0, fy0, fx1, fy1)
                    kind_label = "Window Screenshot"

        # Save lossless PNG to ~/Pictures/Screenshots (L:\Pictures\Screenshots in Win98!)
        data_dir = os.environ.get("WIN98_DATA_DIR") or os.path.expanduser("~")
        shots_dir = os.path.join(data_dir, "Pictures", "Screenshots")
        os.makedirs(shots_dir, exist_ok=True)
        stamp = time.strftime("%Y-%m-%d_%H-%M-%S")
        fname = f"Screenshot_{stamp}.png"
        png_path = os.path.join(shots_dir, fname)
        suffix = 1
        while os.path.exists(png_path) and suffix < 100:
            fname = f"Screenshot_{stamp}_{suffix}.png"
            png_path = os.path.join(shots_dir, fname)
            suffix += 1
        try:
            write_rgb24_png(png_path, out_w, out_h, out_rgb)
        except OSError as e:
            sys.stderr.write(f"[portal-trayd] Screenshot PNG write failed ({png_path}): {e}\n")
            sys.stderr.flush()
            return

        # Push 24-bit BGR -> Win98 CF_DIB clipboard (auto-mirrors to Linux X11 when Portal app open!)
        clip_ok = False
        with self.conn_lock:
            can_clip = bool(self.client_sock and self.client_proto_ver >= 3)
        if can_clip:
            bgr = bytearray(out_rgb)
            bgr[0::3], bgr[2::3] = bgr[2::3], bgr[0::3]
            cw_c, ch_c = out_w, out_h
            while cw_c > 2048 or ch_c > 2048 or (cw_c * ch_c * 3) > 7500000:
                cw_c, ch_c, bgr = downscale_bgr24_half(cw_c, ch_c, bgr)
            clip_payload = struct.pack("<HHI", cw_c, ch_c, 0) + bytes(bgr)
            self.send_msg(TMSG_CLIP_IMG, clip_payload)
            clip_ok = True

        sys.stderr.write(
            f"[portal-trayd] Saved {kind_label} {out_w}x{out_h} -> {png_path} "
            f"(clipboard={'yes' if clip_ok else 'no'}, fs={'yes' if is_fs else 'no'})\n"
        )
        sys.stderr.flush()

        # Show non-activating Win98 toast on desktop/windowed mode (skip over exclusive fullscreen 3D games)
        if not is_fs:
            cam_icon = self.renderer.render_svg(SVG_CAMERA, 32)
            body = f"L:\\Pictures\\Screenshots\\{fname} ({out_w}x{out_h})"
            title = f"{kind_label} copied to clipboard" if clip_ok else f"{kind_label} saved"
            nid = self.send_notify("Screenshots", title, body, bgra32=cam_icon, timeout_ms=4500)
            self.notif_open_paths[nid] = "L:\\Pictures\\Screenshots"
            if len(self.notif_open_paths) > 32:
                self.notif_open_paths.pop(next(iter(self.notif_open_paths)))

    def ctrl_sock_loop(self) -> None:
        try:
            os.unlink(CTRL_SOCK)
        except OSError:
            pass
        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        srv.bind(CTRL_SOCK)
        os.chmod(CTRL_SOCK, 0o666)
        srv.listen(8)
        while True:
            try:
                c, _ = srv.accept()
                with c:
                    c.settimeout(2.0)
                    line = c.recv(1024).decode("utf-8", errors="replace").strip()
                    if line == "STATUS":
                        with self.conn_lock:
                            conn = 1 if self.client_sock else 0
                        with self.icons_lock:
                            icnt = len(self.icons)
                            scnt = len(self.sni_items)
                        c.sendall(f"OK connected={conn} icons={icnt} sni={scnt}\n".encode())
                    elif line.startswith("NOTIFY "):
                        parts = line[7:].split("\t")
                        app = parts[0] if len(parts) > 0 else "Host"
                        title = parts[1] if len(parts) > 1 else "Notification"
                        body = parts[2] if len(parts) > 2 else ""
                        nid = self.send_notify(app, title, body)
                        c.sendall(f"OK nid={nid}\n".encode())
                    elif line == "OPEN_WIFI":
                        self.send_wifi_state()
                        self.send_open_dialog(TDLG_WIFI)
                        c.sendall(b"OK\n")
                    elif line == "OPEN_SYSMON":
                        self.sysmon_open_until = time.time() + 120.0
                        self.send_sysmon_data()
                        self.send_open_dialog(TDLG_SYSMON)
                        c.sendall(b"OK\n")
                    elif line.startswith("SCREENSHOT "):
                        parts = line.split(None, 6)
                        if len(parts) == 7:
                            try:
                                mode = int(parts[1])
                                cx, cy, cw, ch = int(parts[2]), int(parts[3]), int(parts[4]), int(parts[5])
                                raw_path = parts[6]
                            except ValueError:
                                mode = 0
                                raw_path = ""
                            if (mode in (1, 2) and raw_path.startswith("/dev/shm/win98-shot-")
                                    and ".." not in raw_path and os.path.isfile(raw_path)):
                                threading.Thread(
                                    target=self.handle_screenshot_capture,
                                    args=(mode, cx, cy, cw, ch, raw_path),
                                    daemon=True,
                                ).start()
                                c.sendall(b"OK\n")
                            else:
                                c.sendall(b"ERR invalid_args\n")
                        else:
                            c.sendall(b"ERR usage\n")
                    else:
                        c.sendall(b"ERR unknown\n")
            except OSError:
                pass

    # -------------------------------------------------------------------------
    # D-Bus Callbacks (StatusNotifierWatcher + Notifications)
    # -------------------------------------------------------------------------
    def start_dbus_and_run(self) -> None:
        sni_node = GIO.g_dbus_node_info_new_for_xml(SNI_WATCHER_XML, None)
        sni_iface = GIO.g_dbus_node_info_lookup_interface(sni_node, b"org.kde.StatusNotifierWatcher")
        notif_node = GIO.g_dbus_node_info_new_for_xml(NOTIF_XML, None)
        notif_iface = GIO.g_dbus_node_info_lookup_interface(notif_node, b"org.freedesktop.Notifications")

        @METHOD_CB
        def on_sni_method(conn, sender, obj_path, iface_name, method_name, params, invocation, ud):
            m = method_name.decode("utf-8", errors="ignore") if method_name else ""
            snd = sender.decode("utf-8", errors="ignore") if sender else ""
            if m == "RegisterStatusNotifierItem":
                v0 = GLIB.g_variant_get_child_value(params, 0)
                svc = gv_str(v0)
                GLIB.g_variant_unref(v0)
                threading.Thread(target=self.register_sni, args=(snd, svc), daemon=True).start()
                if self.dbus_conn:
                    sig_arg = gv_tuple([GLIB.g_variant_new_string(svc.encode())])
                    GIO.g_dbus_connection_emit_signal(
                        self.dbus_conn, None, b"/StatusNotifierWatcher",
                        b"org.kde.StatusNotifierWatcher", b"StatusNotifierItemRegistered", sig_arg, None
                    )
            elif m == "RegisterStatusNotifierHost":
                pass
            GIO.g_dbus_method_invocation_return_value(invocation, None)

        @GET_PROP_CB
        def on_sni_prop(conn, sender, obj_path, iface_name, prop_name, err, ud):
            if prop_name == b"RegisteredStatusNotifierItems":
                return gv_strv([f"{v['bus']}{v['path']}" for v in self.sni_items.values()])
            if prop_name == b"IsStatusNotifierHostRegistered":
                return GLIB.g_variant_new_boolean(1)
            if prop_name == b"ProtocolVersion":
                return GLIB.g_variant_new_int32(0)
            return None

        @SET_PROP_CB
        def on_set_prop_noop(conn, sender, obj_path, iface_name, prop_name, val, err, ud):
            return 0

        @METHOD_CB
        def on_notif_method(conn, sender, obj_path, iface_name, method_name, params, invocation, ud):
            m = method_name.decode("utf-8", errors="ignore") if method_name else ""
            if m == "GetCapabilities":
                res = gv_tuple([gv_strv(["body", "actions", "icon-static", "persistence"])])
                GIO.g_dbus_method_invocation_return_value(invocation, res)
                return
            if m == "GetServerInformation":
                res = gv_tuple([
                    GLIB.g_variant_new_string(b"Portal98"),
                    GLIB.g_variant_new_string(b"Win98SE"),
                    GLIB.g_variant_new_string(b"1.0"),
                    GLIB.g_variant_new_string(b"1.2"),
                ])
                GIO.g_dbus_method_invocation_return_value(invocation, res)
                return
            if m == "CloseNotification":
                v0 = GLIB.g_variant_get_child_value(params, 0)
                nid = GLIB.g_variant_get_uint32(v0)
                GLIB.g_variant_unref(v0)
                GIO.g_dbus_method_invocation_return_value(invocation, None)
                return
            if m == "Notify":
                v_app = GLIB.g_variant_get_child_value(params, 0)
                v_rep = GLIB.g_variant_get_child_value(params, 1)
                v_ico = GLIB.g_variant_get_child_value(params, 2)
                v_sum = GLIB.g_variant_get_child_value(params, 3)
                v_bod = GLIB.g_variant_get_child_value(params, 4)
                v_hnt = GLIB.g_variant_get_child_value(params, 6)
                v_exp = GLIB.g_variant_get_child_value(params, 7)

                app = gv_str(v_app)
                rep_id = GLIB.g_variant_get_uint32(v_rep)
                app_icon = gv_str(v_ico)
                summary = gv_str(v_sum)
                body = gv_str(v_bod)
                timeout_ms = GLIB.g_variant_get_int32(v_exp)
                if timeout_ms <= 0:
                    timeout_ms = 5500

                bgra32 = None
                # Check hints["image-data"] / "image_data" / "icon_data" / "image-path"
                n_h = GLIB.g_variant_n_children(v_hnt)
                img_path = ""
                for i in range(n_h):
                    kv = GLIB.g_variant_get_child_value(v_hnt, i)
                    vk = GLIB.g_variant_get_child_value(kv, 0)
                    vv = GLIB.g_variant_get_child_value(kv, 1)
                    k = gv_str(vk)
                    if k in ("image-data", "image_data", "icon_data"):
                        iv = GLIB.g_variant_get_variant(vv)
                        if iv and GLIB.g_variant_n_children(iv) >= 7:
                            cw = GLIB.g_variant_get_child_value(iv, 0)
                            ch = GLIB.g_variant_get_child_value(iv, 1)
                            cs = GLIB.g_variant_get_child_value(iv, 2)
                            cc = GLIB.g_variant_get_child_value(iv, 5)
                            cb = GLIB.g_variant_get_child_value(iv, 6)
                            iw = GLIB.g_variant_get_int32(cw)
                            ih = GLIB.g_variant_get_int32(ch)
                            ist = GLIB.g_variant_get_int32(cs)
                            ich = GLIB.g_variant_get_int32(cc)
                            raw = gv_bytes(cb)
                            if iw > 0 and ih > 0 and ich in (3, 4) and len(raw) >= ih * ist:
                                bgra32 = resample_to_bgra(raw, iw, ih, ist, ich, "rgba", 32)
                            for x in (cw, ch, cs, cc, cb):
                                GLIB.g_variant_unref(x)
                        if iv:
                            GLIB.g_variant_unref(iv)
                    elif k in ("image-path", "image_path"):
                        iv = GLIB.g_variant_get_variant(vv)
                        if iv and GLIB.g_variant_get_type_string(iv) == b"s":
                            img_path = gv_str(iv)
                        if iv:
                            GLIB.g_variant_unref(iv)
                    GLIB.g_variant_unref(vk); GLIB.g_variant_unref(vv); GLIB.g_variant_unref(kv)

                if not bgra32 and img_path:
                    fp = resolve_icon_file(img_path)
                    if fp:
                        bgra32 = self.renderer.render_file(fp, 32)
                if not bgra32 and app_icon:
                    fp = resolve_icon_file(app_icon)
                    if fp:
                        bgra32 = self.renderer.render_file(fp, 32)

                for x in (v_app, v_rep, v_ico, v_sum, v_bod, v_hnt, v_exp):
                    GLIB.g_variant_unref(x)

                nid = self.send_notify(app, summary, body, bgra32, timeout_ms, nid=(rep_id if rep_id > 0 else None))
                sys.stderr.write(f"[portal-trayd] Notification #{nid}: [{app}] {summary}\n")
                sys.stderr.flush()
                GIO.g_dbus_method_invocation_return_value(invocation, gv_tuple([GLIB.g_variant_new_uint32(nid)]))
                return
            GIO.g_dbus_method_invocation_return_value(invocation, None)

        @SIG_CB
        def on_name_owner_changed(conn, sender, obj_path, iface_name, sig_name, params, ud):
            v0 = GLIB.g_variant_get_child_value(params, 0)
            v2 = GLIB.g_variant_get_child_value(params, 2)
            name = gv_str(v0)
            new_owner = gv_str(v2)
            GLIB.g_variant_unref(v0); GLIB.g_variant_unref(v2)
            if not new_owner and name:
                self.unregister_sni_by_owner(name)

        @SIG_CB
        def on_sni_item_changed(conn, sender, obj_path, iface_name, sig_name, params, ud):
            snd = sender.decode("utf-8", errors="ignore") if sender else ""
            pth = obj_path.decode("utf-8", errors="ignore") if obj_path else ""
            for k, v in list(self.sni_items.items()):
                if (v["bus"] == snd or v["sender"] == snd) and (not pth or v["path"] == pth):
                    threading.Thread(target=self.refresh_sni_item, args=(k,), daemon=True).start()

        self._sni_vt = GDBusInterfaceVTable(on_sni_method, on_sni_prop, on_set_prop_noop)
        self._notif_vt = GDBusInterfaceVTable(on_notif_method, GET_PROP_CB(0), SET_PROP_CB(0))
        self._sig_noc = on_name_owner_changed
        self._sig_sni = on_sni_item_changed

        @BUS_ACQ_CB
        def on_bus_acq(conn, name, ud):
            self.dbus_conn = conn
            GIO.g_dbus_connection_register_object(
                conn, b"/StatusNotifierWatcher", sni_iface, ctypes.byref(self._sni_vt), None, None, None
            )
            GIO.g_dbus_connection_register_object(
                conn, b"/org/freedesktop/Notifications", notif_iface, ctypes.byref(self._notif_vt), None, None, None
            )
            GIO.g_dbus_connection_signal_subscribe(
                conn, b"org.freedesktop.DBus", b"org.freedesktop.DBus", b"NameOwnerChanged",
                b"/org/freedesktop/DBus", None, 0, self._sig_noc, None, None
            )
            for sig in (b"NewIcon", b"NewTitle", b"NewToolTip", b"NewStatus"):
                GIO.g_dbus_connection_signal_subscribe(
                    conn, None, b"org.kde.StatusNotifierItem", sig, None, None, 0, self._sig_sni, None, None
                )

        @NAME_ACQ_CB
        def on_name_acq(conn, name, ud):
            sys.stderr.write(f"[portal-trayd] Acquired D-Bus name: {name.decode()}\n")
            sys.stderr.flush()

        @NAME_LOST_CB
        def on_name_lost(conn, name, ud):
            sys.stderr.write(f"[portal-trayd] Name lost: {name.decode()}\n")
            sys.stderr.flush()

        self._cb_bus = on_bus_acq
        self._cb_acq = on_name_acq
        self._cb_lost = on_name_lost
        self._cb_noop = BUS_ACQ_CB(lambda c, n, u: None)

        # Own StatusNotifierWatcher, StatusNotifierHost, and Notifications on portal D-Bus!
        GIO.g_bus_own_name(2, b"org.kde.StatusNotifierWatcher", 0, self._cb_bus, self._cb_acq, self._cb_lost, None, None)
        GIO.g_bus_own_name(2, b"org.kde.StatusNotifierHost-1", 0, self._cb_noop, self._cb_acq, self._cb_lost, None, None)
        GIO.g_bus_own_name(2, b"org.freedesktop.Notifications", 0, self._cb_noop, self._cb_acq, self._cb_lost, None, None)

        threading.Thread(target=self.tcp_server_loop, daemon=True).start()
        threading.Thread(target=self.ctrl_sock_loop, daemon=True).start()
        threading.Thread(target=self.host_poll_loop, daemon=True).start()

        loop = GLIB.g_main_loop_new(None, 0)
        GLIB.g_main_loop_run(loop)


def main() -> int:
    daemon = PortalTrayDaemon()
    daemon.start_dbus_and_run()
    return 0


if __name__ == "__main__":
    sys.exit(main())
