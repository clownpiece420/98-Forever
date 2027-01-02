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
import configparser
import ctypes
import datetime
import glob
import hashlib
import json
import os
import re
import select
import shutil
import socket
import struct
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import urllib.parse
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
TMSG_DEB_INFO = 11
TMSG_DEB_PROGRESS = 12
TMSG_GUEST_SHUTDOWN = 13
TMSG_MEDIA_STATE = 14
TMSG_TIME_SYNC = 15
TMSG_POWER_STATE = 16
TMSG_FILE_PICK_REQ = 17
TMSG_FILE_PICK_CANCEL = 18

TMSG_HELLO = 100
TMSG_ICON_CLICK = 101
TMSG_MENU_SELECT = 102
TMSG_NOTIFY_CLICK = 103
TMSG_WIFI_REQ = 104
TMSG_SYSMON_REQ = 105
TMSG_FG_RECT = 106
TMSG_DEB_REQ = 107
TMSG_MEDIA_REQ = 108
TMSG_TIME_SET = 109
TMSG_POWER_SYNC = 110
TMSG_FILE_PICK_RES = 111

TCLICK_LEFT = 0
TCLICK_RIGHT = 1
TCLICK_DBLCLICK = 2

TMENU_SEP = 0x01
TMENU_DISABLED = 0x02
TMENU_CHECKED = 0x04
TMENU_SUBMENU = 0x08

TDLG_WIFI = 1
TDLG_SYSMON = 2
TDLG_MEDIA = 3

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
TRES_MEDIA = 3

# Drives & Media Control Panel wire constants (#71 - match tray_proto.h bit-for-bit!)
HOST_DRIVES_JSON = os.path.join(RUN_DIR, "host-drives.json")
ISO_STAGE_DIR = "/var/cache/win98-appliance/iso-stage"

TMEDIA_MAX_HDRIVES = 12
TMEDIA_MAX_VDISKS = 6
TMEDIA_MAX_NDRIVES = 8
TMEDIA_FLAG_RO = 0x01
TMEDIA_FLAG_NFS = 0x02

TMEDIA_REFRESH = 0
TMEDIA_CD_MOUNT = 1
TMEDIA_CD_PHYS = 2
TMEDIA_CD_EJECT = 3
TMEDIA_FLP_MOUNT = 4
TMEDIA_FLP_EJECT = 5
TMEDIA_HDRV_MOUNT = 6
TMEDIA_HDRV_UNMOUNT = 7
TMEDIA_VDISK_ATTACH = 8
TMEDIA_VDISK_CREATE = 9
TMEDIA_VDISK_DETACH = 10
TMEDIA_NDRV_MOUNT = 11
TMEDIA_NDRV_UNMOUNT = 12

MEDIA_HDRIVE_FMT = "<24s32s16s32sIBBcB"
MEDIA_VDISK_FMT = "<192s12sIBBBB"
MEDIA_NDRIVE_FMT = "<8s32s152sBBc5s"
MEDIA_STATE_V5_FMT = "<BBBBBBBB160s32s160s128s"
MEDIA_STATE_FMT = "<BBBBBBBB160s32s160s128sBBBB"
MEDIA_REQ_FMT = "<BBHI64s260s"
MEDIA_REQ_AUTH_FMT = "<64s64s32s"
assert struct.calcsize(MEDIA_HDRIVE_FMT) == 112
assert struct.calcsize(MEDIA_VDISK_FMT) == 212
assert struct.calcsize(MEDIA_NDRIVE_FMT) == 200
assert struct.calcsize(MEDIA_STATE_V5_FMT) == 488
assert struct.calcsize(MEDIA_STATE_FMT) == 492
assert struct.calcsize(MEDIA_REQ_FMT) == 332
assert struct.calcsize(MEDIA_REQ_AUTH_FMT) == 160

# Host <-> Guest Clock Synchronization (#53 - match tray_proto.h bit-for-bit!)
TTIME_FLAG_NTP_SYNCED = 0x01
TIME_MSG_FMT = "<HBBBBBB"
assert struct.calcsize(TIME_MSG_FMT) == 8

# Host <-> Guest Monitor Sleep / DPMS & Screensaver Inhibit Sync (#30)
TPWR_FLAG_SS_RUNNING = 0x01
TPWR_FLAG_FORCE_OFF = 0x02
TPWR_FLAG_FORCE_ON = 0x04
TPWR_FLAG_GAMEPAD_ACT = 0x08
POWER_STATE_FMT = "<BBH"
POWER_SYNC_FMT = "<IIBBH"
assert struct.calcsize(POWER_STATE_FMT) == 4
assert struct.calcsize(POWER_SYNC_FMT) == 12

# Native Win98 SE XDG FileChooser Portal wire constants (proto v8+)
TFILE_OP_OPEN = 0
TFILE_OP_SAVE = 1
TFILE_OP_DIR = 2
TFILE_FLAG_MULTIPLE = 0x01
TFILE_FLAG_OVERWRITE = 0x02
TFILE_RES_OK = 0
TFILE_RES_CANCEL = 1
TFILE_RES_ERR = 2
TFILE_MAX_FILTER_BYTES = 4096
TFILE_MAX_RES_BYTES = 32768

FILE_PICK_REQ_FMT = "<IBBH96s260s128s"
FILE_PICK_CANCEL_FMT = "<I"
FILE_PICK_RES_FMT = "<IBBHI"
assert struct.calcsize(FILE_PICK_REQ_FMT) == 492
assert struct.calcsize(FILE_PICK_CANCEL_FMT) == 4
assert struct.calcsize(FILE_PICK_RES_FMT) == 12

# Seamless .deb Setup Wizard wire constants (#65 - match tray_proto.h bit-for-bit!)
TDEB_MAX_SM_FOLDERS = 24
TDEB_FOLDER_LEN = 64

TDEB_ACT_INSTALL = 0
TDEB_ACT_UPGRADE = 1
TDEB_ACT_REINSTALL = 2

TDEB_OP_INSTALL = 1
TDEB_OP_REMOVE = 2
TDEB_OP_LAUNCH = 3
TDEB_OP_CANCEL = 4
TDEB_OP_REBOOT = 5

TDEB_FLAG_DESKTOP = 0x01
TDEB_FLAG_STARTMENU = 0x02

TDEB_STAGE_RUNNING = 0
TDEB_STAGE_DONE_OK = 1
TDEB_STAGE_DONE_ERR = 2
TDEB_STAGE_REBOOTING = 3

TDEB_PFLAG_NEEDS_REBOOT = 0x0001

DEB_INFO_FMT = "<IIBBBBBBH64s64s48s24s48s64s128s64s384s"
DEB_PROG_FMT = "<IBBBBHH96s32s64s"
DEB_REQ_FMT = "<IBBH64s32s"
assert struct.calcsize(DEB_INFO_FMT) == 904
assert struct.calcsize(DEB_PROG_FMT) == 204
assert struct.calcsize(DEB_REQ_FMT) == 104

DEB_PKG_NAME_RE = re.compile(r"^[a-z0-9][a-z0-9+.-]{1,127}$")
DEB_PROTECTED_PREFIXES = (
    "qemu-", "linux-", "systemd-", "libc6-", "libgcc-", "libstdc++", "apt-", "dpkg-",
    "openssh-", "xserver-", "pipewire-", "wireplumber-", "dbus-", "python3-",
    "samba-", "libfuse3-", "nvidia-", "firmware-", "mesa-", "libgl", "libegl",
    "libvirglrenderer", "grub-", "initramfs-tools-",
)
DEB_PROTECTED_EXACT = {
    "win98-virtio-appliance", "systemd", "libc6", "apt", "dpkg", "base-files",
    "base-passwd", "bash", "dash", "coreutils", "sudo", "xinit", "xwayland",
    "cage", "seatd", "pipewire", "wireplumber", "dbus", "python3", "samba",
    "fuse3", "initramfs-tools", "udev", "kmod", "iproute2", "iwd",
    "network-manager", "util-linux", "mount", "login", "passwd", "adduser",
}

ANSI_RE = re.compile(r"\x1b\[[0-9;]*[a-zA-Z]")

# Critical host processes that Host System Monitor will NEVER allow killing
PROTECTED_PROCS = {
    "qemu-system-i38", "qemu-system-x86", "win98-composito", "win98-session",
    "portal-hostd", "win98-fuse", "portal-trayd", "portal-filecmd", "portal-appsync",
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

SVG_DEB_PKG = """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
  <polygon points="32,5 56,16 32,27 8,16" fill="#f2c97d" stroke="#5c3d0e" stroke-width="2.5" stroke-linejoin="round"/>
  <polygon points="8,16 32,27 32,57 8,46" fill="#d9a452" stroke="#5c3d0e" stroke-width="2.5" stroke-linejoin="round"/>
  <polygon points="56,16 32,27 32,57 56,46" fill="#b88032" stroke="#5c3d0e" stroke-width="2.5" stroke-linejoin="round"/>
  <line x1="20" y1="10.5" x2="44" y2="21.5" stroke="#fff3d6" stroke-width="3.5" stroke-linecap="round"/>
  <circle cx="45" cy="43" r="14" fill="#c70039" stroke="#ffffff" stroke-width="2.5"/>
  <path d="M45 34 C50 34 53 38 52 43 C51 47 47 50 43 49 C40 48 39 45 40 42 C41 40 44 39 46 41 C47 42 47 44 45 45" fill="none" stroke="#ffffff" stroke-width="2.6" stroke-linecap="round"/>
</svg>"""

SVG_DISC_ICON = """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
  <circle cx="32" cy="32" r="27" fill="#d8e2ee" stroke="#2c3e50" stroke-width="2.6"/>
  <path d="M32 5 A27 27 0 0 1 56 19 L32 32 Z" fill="#7dd3fc" opacity="0.72"/>
  <path d="M56 19 A27 27 0 0 1 52 50 L32 32 Z" fill="#c4b5fd" opacity="0.58"/>
  <path d="M32 59 A27 27 0 0 1 8 45 L32 32 Z" fill="#93c5fd" opacity="0.65"/>
  <path d="M8 45 A27 27 0 0 1 12 14 L32 32 Z" fill="#fde68a" opacity="0.55"/>
  <circle cx="32" cy="32" r="27" fill="none" stroke="#2c3e50" stroke-width="2.6"/>
  <circle cx="32" cy="32" r="11" fill="#e2e8f0" stroke="#475569" stroke-width="2"/>
  <circle cx="32" cy="32" r="5" fill="#ffffff" stroke="#334155" stroke-width="1.8"/>
</svg>"""


# =============================================================================
# Seamless .deb Package Inspection & Shortcut Preferences Helpers (#65)
# =============================================================================
def deb_is_protected_pkg(pkg_name: str) -> bool:
    p = (pkg_name or "").strip().lower()
    if p in DEB_PROTECTED_EXACT:
        return True
    return any(p.startswith(pfx) for pfx in DEB_PROTECTED_PREFIXES)


def deb_sanitize_sm_folder(raw: str) -> str:
    s = (raw or "").replace("/", "\\").strip().strip("\\")
    if not s or s.lower() in ("(programs root)", "(root)", "programs", "."):
        return ""
    clean_parts: list[str] = []
    for seg in s.split("\\"):
        seg = seg.strip().rstrip(".")
        if not seg or seg in (".", ".."):
            continue
        seg = re.sub(r'[<>:"/|?*]+', "_", seg).strip().rstrip(".")
        if not seg or seg in (".", ".."):
            continue
        clean_parts.append(seg[:48])
        if len(clean_parts) >= 4:
            break
    return "\\".join(clean_parts)


def deb_map_category(cats_raw: str) -> str:
    cats = {c.strip().lower() for c in (cats_raw or "").split(";") if c.strip()}
    if cats & {"game"}:
        return "Games"
    if cats & {"webbrowser", "network", "instantmessaging", "email", "chat"}:
        return "Internet"
    if cats & {"audiovideo", "audio", "video", "player", "music"}:
        return "Multimedia"
    if cats & {"graphics", "2dgraphics", "3dgraphics", "photography"}:
        return "Graphics"
    if cats & {"development", "ide", "debugger"}:
        return "Development"
    if cats & {"office", "wordprocessor", "spreadsheet", "presentation"}:
        return "Office"
    if cats & {"terminalemulator", "system", "utility", "settings", "filemanager"}:
        return "System Tools"
    return "Other"


def deb_parse_control_fields(raw: str) -> dict[str, str]:
    fields: dict[str, str] = {}
    cur_key = ""
    for line in (raw or "").splitlines():
        if line and line[0] in (" ", "\t"):
            if cur_key:
                part = line.strip()
                fields[cur_key] += "\n" if part == "." else ("\n" + part)
        elif ":" in line:
            k, v = line.split(":", 1)
            cur_key = k.strip().lower()
            fields[cur_key] = v.strip()
    return fields


def deb_shortcut_prefs_path(data_dir: str) -> str:
    base = data_dir or os.path.expanduser("~") or "/var/lib/win98"
    return os.path.join(base, ".config", "win98-portal", "shortcut-prefs.json")


def deb_load_shortcut_prefs(data_dir: str) -> dict[str, dict]:
    p = deb_shortcut_prefs_path(data_dir)
    if not os.path.isfile(p):
        return {}
    try:
        with open(p, "r", encoding="utf-8") as f:
            doc = json.load(f)
        if isinstance(doc, dict) and isinstance(doc.get("apps"), dict):
            return {str(k).lower(): v for k, v in doc["apps"].items() if isinstance(v, dict)}
    except Exception:
        pass
    return {}


def deb_save_shortcut_prefs(data_dir: str, apps_map: dict[str, dict]) -> None:
    p = deb_shortcut_prefs_path(data_dir)
    try:
        os.makedirs(os.path.dirname(p), exist_ok=True)
        tmp = f"{p}.tmp.{os.getpid()}"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump({"version": 1, "apps": apps_map}, f, indent=2)
        os.replace(tmp, p)
    except OSError:
        pass


def deb_list_win98_sm_folders(c_mount: str, default_folder: str) -> list[str]:
    presets = [
        default_folder,
        "Linux Apps",
        "Linux Apps\\Internet",
        "Linux Apps\\Games",
        "Linux Apps\\Multimedia",
        "Linux Apps\\Graphics",
        "Linux Apps\\Office",
        "Linux Apps\\Development",
        "Linux Apps\\System Tools",
        "Linux Apps\\Other",
    ]
    discovered: list[str] = []
    prog_dir = os.path.join(c_mount or "/mnt/win98/C", "WINDOWS", "Start Menu", "Programs")
    if os.path.isdir(prog_dir):
        try:
            for entry in sorted(os.listdir(prog_dir)):
                full = os.path.join(prog_dir, entry)
                if not os.path.isdir(full) or entry.lower() == "startup":
                    continue
                discovered.append(entry)
                try:
                    for sub in sorted(os.listdir(full)):
                        sub_full = os.path.join(full, sub)
                        if os.path.isdir(sub_full):
                            discovered.append(f"{entry}\\{sub}")
                except OSError:
                    pass
        except OSError:
            pass

    seen_ci: set[str] = set()
    out: list[str] = []
    for raw in presets + discovered:
        clean = deb_sanitize_sm_folder(raw)
        key = clean.lower()
        if clean and key not in seen_ci:
            seen_ci.add(key)
            out.append(clean)
            if len(out) >= TDEB_MAX_SM_FOLDERS - 1:
                break
    # Always include "" sentinel -> "(Programs Root)"
    if "" not in seen_ci and len(out) < TDEB_MAX_SM_FOLDERS:
        out.append("")
    return out[:TDEB_MAX_SM_FOLDERS]


def deb_format_win98_display_path(path: str, data_dir: str, c_mount: str) -> str:
    p = os.path.abspath(path)
    dd = os.path.abspath(data_dir) if data_dir else ""
    cm = os.path.abspath(c_mount) if c_mount else ""
    if cm and (p == cm or p.startswith(cm + os.sep)):
        rel = p[len(cm):].lstrip(os.sep).replace("/", "\\")
        return f"C:\\{rel}"
    if dd and (p == dd or p.startswith(dd + os.sep)):
        rel = p[len(dd):].lstrip(os.sep).replace("/", "\\")
        return f"L:\\{rel}"
    return p


def deb_peek_desktop_and_icon(deb_path: str, pkg_name: str, renderer: IconRenderer | None = None) -> dict:
    """Stream dpkg-deb --fsys-tarfile in memory to extract .desktop metadata & optional 32x32 icon."""
    desktops: list[dict] = []
    icon_blobs: list[tuple[str, bytes]] = []
    proc = None
    try:
        proc = subprocess.Popen(
            ["dpkg-deb", "--fsys-tarfile", deb_path],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
        )
        assert proc.stdout is not None
        with tarfile.open(fileobj=proc.stdout, mode="r|*") as tf:
            for member in tf:
                if not member.isfile():
                    continue
                norm = member.name.lstrip("./")
                low = norm.lower()
                if ((low.startswith("usr/share/applications/") or low.startswith("usr/local/share/applications/"))
                        and low.endswith(".desktop") and member.size <= 65536):
                    fobj = tf.extractfile(member)
                    if not fobj:
                        continue
                    txt = fobj.read(65536).decode("utf-8", errors="replace")
                    cp = configparser.ConfigParser(interpolation=None, strict=False)
                    try:
                        cp.read_string(txt)
                    except Exception:
                        continue
                    if not cp.has_section("Desktop Entry"):
                        continue
                    sec = cp["Desktop Entry"]
                    if sec.get("Type", "").strip() != "Application":
                        continue
                    if (sec.get("NoDisplay", "").strip().lower() == "true" or
                            sec.get("Hidden", "").strip().lower() == "true"):
                        continue
                    name = sec.get("Name", "").strip()
                    if not name:
                        continue
                    app_id = os.path.splitext(os.path.basename(norm))[0].lower()
                    desktops.append({
                        "id": app_id,
                        "name": name,
                        "categories": sec.get("Categories", "").strip(),
                        "icon": sec.get("Icon", "").strip(),
                    })
                elif (len(icon_blobs) < 12 and member.size <= 524288
                      and low.endswith((".png", ".svg"))
                      and (low.startswith(("usr/share/icons/", "usr/share/pixmaps/"))
                           or (pkg_name and low.startswith(f"usr/share/{pkg_name.lower()}/"))
                           or low.startswith("opt/"))):
                    fobj = tf.extractfile(member)
                    if fobj:
                        icon_blobs.append((norm, fobj.read(524288)))
        proc.wait(timeout=4.0)
    except Exception:
        if proc and proc.poll() is None:
            try:
                proc.kill()
                proc.wait(timeout=1.0)
            except Exception:
                pass

    primary = desktops[0] if desktops else None
    bgra32 = None
    if primary and renderer and icon_blobs:
        want_icon = os.path.basename(primary.get("icon", "")).lower()
        want_stem = os.path.splitext(want_icon)[0] if want_icon else ""
        # Rank candidates: exact icon stem match + prefer 32..128px PNG or scalable SVG
        scored: list[tuple[int, str, bytes]] = []
        for path_in_deb, blob in icon_blobs:
            bn = os.path.basename(path_in_deb).lower()
            stem = os.path.splitext(bn)[0]
            score = 0
            if want_stem and (stem == want_stem or bn == want_icon):
                score += 100
            elif pkg_name and pkg_name.lower() in stem:
                score += 40
            if "/48x48/" in path_in_deb or "/64x64/" in path_in_deb or "/32x32/" in path_in_deb:
                score += 20
            elif "/128x128/" in path_in_deb or "/scalable/" in path_in_deb:
                score += 15
            if score > 0:
                scored.append((score, path_in_deb, blob))
        scored.sort(key=lambda x: -x[0])
        for _sc, path_in_deb, blob in scored[:3]:
            low = path_in_deb.lower()
            if low.endswith(".svg"):
                bgra32 = renderer.render_svg(blob.decode("utf-8", errors="replace"), 32)
            elif low.endswith(".png"):
                tmp_png = None
                try:
                    fd, tmp_png = tempfile.mkstemp(prefix="win98-debico-", suffix=".png")
                    with os.fdopen(fd, "wb") as tf_out:
                        tf_out.write(blob)
                    bgra32 = renderer.render_file(tmp_png, 32)
                except OSError:
                    bgra32 = None
                finally:
                    if tmp_png:
                        try:
                            os.unlink(tmp_png)
                        except OSError:
                            pass
            if bgra32 and len(bgra32) == 4096:
                break

    return {
        "desktops": desktops,
        "primary": primary,
        "bgra32": bgra32,
    }


def deb_inspect_archive(deb_path: str, orig_path: str = "", data_dir: str = "",
                        c_mount: str = "/mnt/win98/C", renderer: IconRenderer | None = None) -> dict | None:
    rc, raw_ctrl = run_cmd(["dpkg-deb", "--field", deb_path], timeout=8.0)
    if rc != 0:
        return None
    fields = deb_parse_control_fields(raw_ctrl)
    pkg_name = fields.get("package", "").strip()
    if not pkg_name or not DEB_PKG_NAME_RE.match(pkg_name):
        return None
    pkg_ver = fields.get("version", "").strip()
    pkg_arch = fields.get("architecture", "").strip()
    try:
        inst_size_kb = max(0, int(fields.get("installed-size", "0").strip() or "0"))
    except ValueError:
        inst_size_kb = 0
    maint = re.sub(r"\s*<[^>]+>", "", fields.get("maintainer", "").strip()).strip()
    desc_raw = fields.get("description", "").strip()
    desc_crlf = "\r\n".join(line.rstrip() for line in desc_raw.splitlines())

    # Check if already installed on host
    installed_ver = ""
    action_hint = TDEB_ACT_INSTALL
    q_rc, q_out = run_cmd(["dpkg-query", "-W", "-f=${Status}\t${Version}\n", pkg_name], timeout=4.0)
    if q_rc == 0 and "install ok installed" in q_out:
        parts = q_out.strip().split("\t")
        installed_ver = parts[1].strip() if len(parts) >= 2 else ""
        if installed_ver:
            cmp_rc, _ = run_cmd(["dpkg", "--compare-versions", pkg_ver, "eq", installed_ver], timeout=3.0)
            action_hint = TDEB_ACT_REINSTALL if cmp_rc == 0 else TDEB_ACT_UPGRADE

    peek = deb_peek_desktop_and_icon(deb_path, pkg_name, renderer=renderer)
    primary = peek["primary"]
    has_gui = bool(primary)
    app_title = primary["name"] if primary else pkg_name
    default_cat = deb_map_category(primary["categories"]) if primary else "Other"
    default_sm_folder = f"Linux Apps\\{default_cat}" if has_gui else "Linux Apps"
    default_desktop = 1 if has_gui else 0
    default_startmenu = 1 if has_gui else 0

    # Pre-populate saved shortcut preferences when upgrading/reinstalling an existing app
    saved_prefs = deb_load_shortcut_prefs(data_dir)
    if primary and primary["id"] in saved_prefs:
        pr = saved_prefs[primary["id"]]
        default_desktop = 1 if pr.get("desktop", False) else 0
        default_startmenu = 1 if pr.get("start_menu", True) else 0
        default_sm_folder = deb_sanitize_sm_folder(str(pr.get("start_menu_folder", default_sm_folder)))

    folders = deb_list_win98_sm_folders(c_mount, default_sm_folder)
    bgra32 = peek["bgra32"]
    if (not bgra32 or len(bgra32) != 4096) and renderer:
        bgra32 = renderer.render_svg(SVG_DEB_PKG, 32)

    disp_path = deb_format_win98_display_path(orig_path or deb_path, data_dir, c_mount)
    return {
        "deb_path": deb_path,
        "deb_display": disp_path,
        "pkg_name": pkg_name,
        "app_title": app_title,
        "pkg_ver": pkg_ver,
        "pkg_arch": pkg_arch,
        "installed_size_kb": inst_size_kb,
        "installed_ver": installed_ver,
        "action_hint": action_hint,
        "maintainer": maint,
        "description": desc_crlf or f"Debian package {pkg_name} ({pkg_ver})",
        "has_gui_app": 1 if has_gui else 0,
        "default_desktop": default_desktop,
        "default_startmenu": default_startmenu,
        "default_sm_folder": default_sm_folder,
        "folders": folders,
        "desktop_ids": [d["id"] for d in peek["desktops"]],
        "bgra32": bgra32 if (bgra32 and len(bgra32) == 4096) else None,
    }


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


class HostMediaBackend:
    """Live QEMU CD/DVD + Floppy hot-swap, opt-in Host Drives (M:..Z:), and Extra Virtual Disks (#71)."""

    def __init__(self, data_dir: str, c_mount: str, disk_dir: str, disk_image: str, golden_image: str):
        self.data_dir = os.path.realpath(data_dir) if os.path.isdir(data_dir) else data_dir
        self.c_mount = os.path.normpath(c_mount)
        self.disk_dir = disk_dir
        self.disk_image = disk_image
        self.golden_image = golden_image
        self.extra_disks_json = os.path.join(self.disk_dir, "extra-disks.json")
        self._lock = threading.Lock()
        # Map staged cache path -> friendly original Win98 display label
        self._staged_labels: dict[str, str] = {}

    @staticmethod
    def qmp_cmd(payload: dict, timeout: float = 4.0) -> tuple[bool, object]:
        if not os.path.exists(QMP_SOCK):
            return False, "QMP socket unavailable"
        try:
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
                s.settimeout(timeout)
                s.connect(QMP_SOCK)
                f = s.makefile("rwb", buffering=0)
                f.readline()  # QMP greeting
                f.write(b'{"execute":"qmp_capabilities"}\n')
                while True:
                    ln = f.readline()
                    if not ln:
                        return False, "QMP closed during handshake"
                    msg = json.loads(ln.decode("utf-8", errors="replace"))
                    if "event" not in msg:
                        break
                f.write((json.dumps(payload) + "\n").encode("utf-8"))
                while True:
                    ln = f.readline()
                    if not ln:
                        return False, "QMP closed before reply"
                    msg = json.loads(ln.decode("utf-8", errors="replace"))
                    if "event" in msg:
                        continue
                    if "error" in msg:
                        return False, msg["error"].get("desc", "QMP error")
                    return True, msg.get("return")
        except Exception as e:
            return False, str(e)

    @staticmethod
    def _decode_mountinfo_path(s: str) -> str:
        return re.sub(r"\\([0-7]{3})", lambda m: chr(int(m.group(1), 8)), s)

    def _active_drive_mounts(self) -> dict[str, dict]:
        """Return {safe_label: {'mountpoint': mp, 'readonly': bool}} for active mounts in .win98-drives."""
        drives_root = os.path.join(self.data_dir, ".win98-drives")
        pfx = drives_root + "/"
        out: dict[str, dict] = {}
        try:
            with open("/proc/self/mountinfo", "r", encoding="utf-8", errors="ignore") as mf:
                for ln in mf:
                    parts = ln.split()
                    if len(parts) < 6:
                        continue
                    mp = self._decode_mountinfo_path(parts[4])
                    if not mp.startswith(pfx):
                        continue
                    rel = mp[len(pfx):]
                    if "/" in rel or not rel:
                        continue
                    mopts = set(parts[5].split(","))
                    # Also inspect superblock options after " - "
                    if "-" in parts:
                        di = parts.index("-")
                        if di + 3 < len(parts):
                            mopts |= set(parts[di + 3].split(","))
                    out[rel] = {"mountpoint": mp, "readonly": ("ro" in mopts)}
        except OSError:
            pass
        return out

    def load_host_drives_map(self) -> dict[str, dict]:
        try:
            with open(HOST_DRIVES_JSON, "r", encoding="utf-8") as f:
                d = json.load(f)
            if isinstance(d, dict):
                return d
        except Exception:
            pass
        return {}

    def save_host_drives_map(self, mapping: dict[str, dict]) -> None:
        tmp = f"{HOST_DRIVES_JSON}.tmp.{os.getpid()}"
        try:
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(mapping, f, indent=2)
                f.flush()
            os.chmod(tmp, 0o644)
            os.replace(tmp, HOST_DRIVES_JSON)
        except OSError:
            try:
                if os.path.exists(tmp):
                    os.unlink(tmp)
            except OSError:
                pass

    @staticmethod
    def _fnv1a_32(data: bytes) -> int:
        h = 2166136261
        for b in data:
            h = ((h ^ b) * 16777619) & 0xFFFFFFFF
        return h

    def _resolve_viofs_path(self, base_dir: str, rel_parts: list[str]) -> str:
        cur = base_dir
        for comp in rel_parts:
            if not comp or comp in (".", ".."):
                continue
            direct = os.path.join(cur, comp)
            if os.path.exists(direct) or not os.path.isdir(cur):
                cur = direct
                continue
            cl = comp.lower()
            is_u = len(cl) >= 11 and cl.startswith("~u") and cl[10] == "_"
            found = comp
            try:
                entries = os.listdir(cur)
            except OSError:
                entries = []
            if is_u:
                pfx = cl[:11]
                for e in entries:
                    if f"~u{self._fnv1a_32(os.fsencode(e)):08x}_" == pfx:
                        found = e
                        break
            if found == comp:
                for e in entries:
                    if e.lower() == cl:
                        found = e
                        break
            cur = os.path.join(cur, found)
        return cur

    @classmethod
    def _linux_name_to_win98(cls, name: str) -> str:
        """Mirror viofs9.c lossless UTF-8 -> CP1252 ~uXXXXXXXX_ aliasing for host->Win98 paths."""
        if name in ("", ".", ".."):
            return name
        raw = os.fsencode(name)
        safe = True
        try:
            dec = raw.decode("utf-8")
        except UnicodeDecodeError:
            dec = ""
            safe = False
        reserved = {
            "CON", "PRN", "AUX", "NUL",
            "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
            "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9",
        }
        if safe:
            base_u = dec.split(".", 1)[0].upper()
            if (len(raw) > 220 or dec.endswith(".") or dec.endswith(" ")
                    or base_u in reserved
                    or (len(dec) >= 2 and dec[0] == "~" and dec[1] in ("u", "U"))):
                safe = False
            if safe:
                for ch in dec:
                    cp = ord(ch)
                    if cp < 0x20 or cp == 0x7F or ch in '<>:"/\\|?*':
                        safe = False
                        break
                    if cp > 0xFF:
                        try:
                            ch.encode("cp1252")
                        except UnicodeEncodeError:
                            safe = False
                            break
        if safe:
            return dec
        h = cls._fnv1a_32(raw)
        dot = raw.rfind(b".")
        if dot <= 0 or dot == len(raw) - 1:
            dot = len(raw)
        has_ext = False
        if dot < len(raw) and (len(raw) - dot - 1) <= 12:
            ext_b = raw[dot + 1:]
            if all((65 <= c <= 90) or (97 <= c <= 122) or (48 <= c <= 57) or c in (45, 95) for c in ext_b):
                has_ext = True
        pfx = []
        for c in raw[:dot]:
            if len(pfx) >= 16:
                break
            if (65 <= c <= 90) or (97 <= c <= 122) or (48 <= c <= 57) or c in (45, 95):
                pfx.append(chr(c))
        pfx_s = "".join(pfx) or "file"
        ext_s = ("." + raw[dot + 1:].decode("ascii")) if has_ext else ""
        return f"~u{h:08x}_{pfx_s}{ext_s}"

    def host_path_to_win98(self, host_path: str) -> str:
        """Map a Linux host directory/file path to a Win98 drive path (M:..Z:, C:, or L:)."""
        raw = (host_path or "").strip()
        if not raw:
            return "L:\\"
        if raw.startswith("file://"):
            import urllib.parse
            raw = urllib.parse.unquote(urllib.parse.urlparse(raw).path)
        if not raw.startswith("/"):
            return "L:\\"
        norm = os.path.normpath(raw)
        real = os.path.realpath(norm) if os.path.exists(norm) else norm

        # 1. Longest-prefix match against mounted opt-in host & network drives (M:..Z:, E:..K:)
        best_ltr = ""
        best_mp = ""
        hmap = self.load_host_drives_map()
        for ltr, rec in hmap.items():
            if not isinstance(rec, dict) or not ltr or len(ltr) != 1:
                continue
            mp = str(rec.get("mountpoint") or "").strip()
            if not mp:
                continue
            mp_n = os.path.normpath(mp)
            for cand in (real, norm):
                if (cand == mp_n or cand.startswith(mp_n + "/")) and len(mp_n) > len(best_mp):
                    best_ltr = ltr.upper()
                    best_mp = mp_n
        if best_ltr and best_mp:
            rel = os.path.relpath(real if (real == best_mp or real.startswith(best_mp + "/")) else norm, best_mp)
            if rel in (".", ""):
                return f"{best_ltr}:\\"
            parts = [self._linux_name_to_win98(p) for p in rel.split("/") if p and p not in (".", "..")]
            return f"{best_ltr}:\\" + "\\".join(parts)

        # 2. C:\ via win98-fuse (/mnt/win98/C)
        c_n = os.path.normpath(self.c_mount)
        if c_n and (norm == c_n or norm.startswith(c_n + "/")):
            rel = os.path.relpath(norm, c_n)
            if rel in (".", ""):
                return "C:\\"
            parts = [p for p in rel.split("/") if p and p not in (".", "..")]
            return "C:\\" + "\\".join(parts)

        # 3. L:\ via virtio-9p ($WIN98_DATA_DIR / $HOME)
        d_n = os.path.normpath(self.data_dir)
        for cand in (real, norm):
            if d_n and (cand == d_n or cand.startswith(d_n + "/")):
                rel = os.path.relpath(cand, d_n)
                if rel in (".", ""):
                    return "L:\\"
                first = rel.split("/", 1)[0]
                if first.startswith("."):
                    return "L:\\"
                parts = [self._linux_name_to_win98(p) for p in rel.split("/") if p and p not in (".", "..")]
                return "L:\\" + "\\".join(parts)

        return "L:\\"

    def resolve_win98_path(self, raw: str) -> str:
        s = (raw or "").strip()
        if len(s) >= 2 and s[0] == '"' and s[-1] == '"':
            s = s[1:-1]
        if not s:
            return ""
        if s.startswith("/"):
            return s
        sl = s.lower().replace("/", "\\")
        if sl.startswith("c:\\") or sl == "c:":
            rest = s[3:] if len(s) > 3 else ""
            parts = [p for p in rest.replace("\\", "/").split("/") if p and p not in (".", "..")]
            return self._resolve_viofs_path(self.c_mount, parts) if parts else self.c_mount
        if sl.startswith("l:\\") or sl == "l:":
            rest = s[3:] if len(s) > 3 else ""
            parts = [p for p in rest.replace("\\", "/").split("/") if p]
            return self._resolve_viofs_path(self.data_dir, parts)
        if len(sl) >= 2 and sl[1] == ":" and "e" <= sl[0] <= "z" and (len(sl) == 2 or sl[2] == "\\"):
            hmap = self.load_host_drives_map()
            rec = hmap.get(sl[0].upper())
            if isinstance(rec, dict):
                mp = str(rec.get("mountpoint", "")).strip()
                if mp and os.path.isdir(mp):
                    rest = s[3:] if len(s) > 3 else ""
                    parts = [p for p in rest.replace("\\", "/").split("/") if p]
                    return self._resolve_viofs_path(mp, parts)
        if sl.startswith("\\\\viofs\\linux\\") or sl == "\\\\viofs\\linux":
            rest = s[len("\\\\viofs\\linux"):].lstrip("\\/")
            parts = [p for p in rest.replace("\\", "/").split("/") if p]
            return self._resolve_viofs_path(self.data_dir, parts)
        if sl.startswith("\\\\viofs\\drv_"):
            tail = s[len("\\\\viofs\\"):].replace("/", "\\")
            segs = [p for p in tail.split("\\") if p]
            if segs and segs[0].lower().startswith("drv_"):
                mp = os.path.join(self.data_dir, ".win98-drives", segs[0][4:])
                if os.path.isdir(mp):
                    return self._resolve_viofs_path(mp, segs[1:])
        if sl.startswith("\\\\linuxhost\\shared\\") or sl == "\\\\linuxhost\\shared":
            rest = s[len("\\\\linuxhost\\shared"):].lstrip("\\/")
            parts = [p for p in rest.replace("\\", "/").split("/") if p]
            return self._resolve_viofs_path(os.path.join(self.data_dir, "shared"), parts)
        return s

    def is_on_win98_c(self, linux_path: str) -> bool:
        if not linux_path:
            return False
        norm = os.path.normpath(os.path.abspath(linux_path))
        return norm == self.c_mount or norm.startswith(self.c_mount + "/")

    def linux_to_display(self, linux_path: str) -> str:
        if not linux_path:
            return ""
        if linux_path in self._staged_labels:
            return self._staged_labels[linux_path]
        norm = os.path.normpath(linux_path)
        if norm.startswith("/dev/sr"):
            return f"Physical CD/DVD ({norm})"
        if norm.startswith(self.c_mount + "/"):
            return "C:\\" + norm[len(self.c_mount) + 1:].replace("/", "\\")
        hmap = self.load_host_drives_map()
        for letter, rec in sorted(hmap.items()):
            mp = os.path.normpath(str((rec or {}).get("mountpoint", "")))
            if mp and mp != "/" and norm.startswith(mp + "/"):
                return f"{letter}:\\" + norm[len(mp) + 1:].replace("/", "\\")
        if norm.startswith(self.data_dir + "/"):
            rel = norm[len(self.data_dir) + 1:]
            if not rel.startswith("."):
                return "L:\\" + rel.replace("/", "\\")
        if norm.startswith(self.disk_dir + "/"):
            return os.path.basename(norm)
        return norm

    def _get_stage_dir(self) -> str:
        for cand in (ISO_STAGE_DIR, "/tmp/win98-iso-stage"):
            try:
                os.makedirs(cand, mode=0o755, exist_ok=True)
                if os.access(cand, os.W_OK):
                    return cand
            except OSError:
                continue
        return tempfile.gettempdir()

    def stage_c_file(self, linux_path: str) -> tuple[bool, str]:
        """Copy a file stored on Win98 C:\\ FUSE mount to host cache so QEMU never deadlocks."""
        try:
            st = os.stat(linux_path)
        except OSError as e:
            return False, f"Cannot read file on C:\\: {e}"
        if st.st_size <= 0:
            return False, "File is empty"
        stage_dir = self._get_stage_dir()
        base = re.sub(r"[^A-Za-z0-9._-]+", "_", os.path.basename(linux_path))[:64] or "disc.iso"
        key = hashlib.sha256(f"{linux_path}:{st.st_size}:{st.st_mtime_ns}".encode("utf-8")).hexdigest()[:12]
        dst = os.path.join(stage_dir, f"{key}_{base}")
        if os.path.isfile(dst):
            try:
                if os.path.getsize(dst) == st.st_size:
                    self._staged_labels[dst] = f"{self.linux_to_display(linux_path)} (cached)"
                    return True, dst
            except OSError:
                pass
        tmp = f"{dst}.tmp.{os.getpid()}"
        try:
            with open(linux_path, "rb") as src_f, open(tmp, "wb") as dst_f:
                shutil.copyfileobj(src_f, dst_f, length=1024 * 1024)
            os.chmod(tmp, 0o644)
            os.replace(tmp, dst)
        except OSError as e:
            try:
                if os.path.exists(tmp):
                    os.unlink(tmp)
            except OSError:
                pass
            return False, f"Failed to stage C:\\ image to host cache: {e}"
        # Trim cache to 4 most-recently used staged images (never delete currently mounted dst)
        try:
            cands = sorted(
                (p for p in glob.glob(os.path.join(stage_dir, "*")) if os.path.isfile(p) and not p.endswith(".tmp")),
                key=lambda p: os.path.getmtime(p),
                reverse=True,
            )
            for old_p in cands[4:]:
                if os.path.abspath(old_p) != os.path.abspath(dst):
                    try:
                        os.unlink(old_p)
                    except OSError:
                        pass
        except OSError:
            pass
        self._staged_labels[dst] = f"{self.linux_to_display(linux_path)} (cached)"
        return True, dst

    @staticmethod
    def detect_physical_cd() -> str:
        for cand in sorted(glob.glob("/dev/sr[0-9]*")):
            if os.path.exists(cand) and os.access(cand, os.R_OK):
                return cand
        return ""

    def cd_mount(self, raw_path: str) -> tuple[bool, str]:
        lpath = self.resolve_win98_path(raw_path)
        if not lpath or not os.path.isfile(lpath):
            return False, f"ISO image not found: {raw_path}"
        if not lpath.lower().endswith((".iso", ".img", ".bin")):
            return False, "Selected file is not a disc image (.iso)"
        mount_path = os.path.realpath(lpath)
        staged = False
        if self.is_on_win98_c(lpath):
            ok_s, res_s = self.stage_c_file(lpath)
            if not ok_s:
                return False, res_s
            mount_path = res_s
            staged = True
        ok, res = self.qmp_cmd({
            "execute": "blockdev-change-medium",
            "arguments": {"id": "cdrom0", "filename": mount_path, "format": "raw"},
        })
        if not ok:
            return False, f"Mount CD failed: {res}"
        bn = os.path.basename(lpath)
        note = " (staged safely from C:\\)" if staged else ""
        return True, f"Mounted {bn} to Virtual CD (D:){note}"

    def cd_mount_physical(self) -> tuple[bool, str]:
        sr = self.detect_physical_cd()
        if not sr:
            return False, "No readable physical CD/DVD drive (/dev/sr*) detected."
        ok, res = self.qmp_cmd({
            "execute": "blockdev-change-medium",
            "arguments": {"id": "cdrom0", "filename": sr, "format": "raw"},
        })
        if not ok:
            return False, f"Attach physical CD failed: {res}"
        return True, f"Attached physical CD/DVD drive ({sr}) to D:"

    def cd_eject(self) -> tuple[bool, str]:
        ok, res = self.qmp_cmd({"execute": "eject", "arguments": {"id": "cdrom0", "force": True}})
        if not ok:
            return False, f"Eject CD failed: {res}"
        return True, "Virtual CD (D:) ejected."

    def floppy_mount(self, raw_path: str, readonly: bool = False) -> tuple[bool, str]:
        lpath = self.resolve_win98_path(raw_path)
        if not lpath or not os.path.isfile(lpath):
            return False, f"Floppy image not found: {raw_path}"
        if not lpath.lower().endswith((".img", ".ima", ".flp", ".vfd")):
            return False, "Selected file is not a floppy image (.img / .ima / .flp)"
        mount_path = os.path.realpath(lpath)
        if self.is_on_win98_c(lpath):
            if not readonly:
                return False, "Floppy images on C:\\ must be Read-Only (or move to L:\\ for write access)."
            ok_s, res_s = self.stage_c_file(lpath)
            if not ok_s:
                return False, res_s
            mount_path = res_s
        ro_mode = "read-only" if readonly else "read-write"
        ok, res = self.qmp_cmd({
            "execute": "blockdev-change-medium",
            "arguments": {
                "device": "floppy0",
                "filename": mount_path,
                "format": "raw",
                "read-only-mode": ro_mode,
            },
        })
        if not ok:
            return False, f"Insert floppy failed: {res}"
        mode_s = "Read-Only" if readonly else "Read-Write"
        return True, f"Inserted {os.path.basename(lpath)} into Floppy (A:) [{mode_s}]"

    def floppy_eject(self) -> tuple[bool, str]:
        ok, res = self.qmp_cmd({"execute": "eject", "arguments": {"device": "floppy0", "force": True}})
        if not ok:
            return False, f"Eject floppy failed: {res}"
        return True, "Floppy (A:) ejected."

    def _protected_block_devs(self) -> set[str]:
        prot: set[str] = set()
        for p in ("/", "/boot", "/boot/efi", "/var", "/usr", "/etc",
                  self.data_dir, self.disk_dir, os.path.dirname(self.disk_image)):
            if not p or not os.path.exists(p):
                continue
            rc, out = run_cmd(["findmnt", "-n", "-o", "SOURCE", "--target", p], timeout=2.0)
            src = (out or "").strip().split("[")[0] if rc == 0 else ""
            if src.startswith("/dev/"):
                try:
                    prot.add(os.path.realpath(src))
                except OSError:
                    prot.add(src)
        return prot

    def list_host_drives(self) -> list[dict]:
        """List non-OS / non-VM-disk host partitions (EXPLICIT OPT-IN ONLY — none auto-mounted!)."""
        rc, out = run_cmd(
            ["lsblk", "-J", "-b", "-o", "NAME,KNAME,PATH,TYPE,FSTYPE,MOUNTPOINTS,SIZE,LABEL,RM"],
            timeout=3.0,
        )
        if rc != 0 or not out.strip().startswith("{"):
            return []
        try:
            tree = json.loads(out).get("blockdevices", [])
        except Exception:
            return []

        prot_devs = self._protected_block_devs()
        prot_mps = {"/", "/boot", "/boot/efi", "/var", "/usr", "/etc", "[SWAP]"}
        active_mps = self._active_drive_mounts()
        hmap = self.load_host_drives_map()
        drives_root = os.path.join(self.data_dir, ".win98-drives")

        # Prune stale entries from host-drives.json that are no longer mounted
        clean_map = {}
        for ltr, rec in hmap.items():
            if not isinstance(rec, dict):
                continue
            lbl = str(rec.get("label", ""))
            if lbl and lbl in active_mps:
                clean_map[ltr] = rec
        if clean_map != hmap:
            self.save_host_drives_map(clean_map)
            hmap = clean_map

        # Build reverse lookup by dev or label
        by_dev: dict[str, tuple[str, dict]] = {}
        by_lbl: dict[str, tuple[str, dict]] = {}
        for ltr, rec in hmap.items():
            if rec.get("dev"):
                by_dev[str(rec["dev"])] = (ltr, rec)
            if rec.get("label"):
                by_lbl[str(rec["label"])] = (ltr, rec)

        results: list[dict] = []

        def walk(nodes, parent_rm: bool = False):
            for n in nodes or []:
                name = str(n.get("name") or "")
                kname = str(n.get("kname") or name)
                npath = str(n.get("path") or f"/dev/{name}")
                real_n = os.path.realpath(npath) if os.path.exists(npath) else npath
                mps = [m for m in (n.get("mountpoints") or []) if m]
                rm = bool(n.get("rm")) or parent_rm
                children = n.get("children") or []
                if any(m in prot_mps for m in mps):
                    prot_devs.add(real_n)
                if children:
                    walk(children, parent_rm=rm)
                    continue
                if any(name.startswith(p) for p in ("loop", "zram", "ram", "sr", "fd", "nbd")):
                    continue
                if real_n in prot_devs:
                    continue
                fstype = str(n.get("fstype") or "").strip().lower()
                if not fstype or fstype in ("swap", "lvm2_member", "crypto_luks", "linux_raid_member", "zfs_member"):
                    continue
                raw_lbl = str(n.get("label") or "").strip()
                safe_lbl = re.sub(r"[^A-Za-z0-9_-]+", "_", raw_lbl).strip("_")[:24] or name
                size_b = int(n.get("size") or 0)
                size_mb = max(1, size_b // (1024 * 1024)) if size_b > 0 else 0

                mounted = False
                ro = False
                letter = ""
                share = f"DRV_{safe_lbl}"

                # Match active mount either by host-drives.json record or direct .win98-drives mountpoint
                if name in by_dev:
                    letter, rec = by_dev[name]
                    mlbl = str(rec.get("label", safe_lbl))
                    if mlbl in active_mps:
                        mounted = True
                        ro = bool(active_mps[mlbl]["readonly"])
                        share = f"DRV_{mlbl}"
                else:
                    for m in mps:
                        if m.startswith(drives_root + "/"):
                            mlbl = m[len(drives_root) + 1:].split("/", 1)[0]
                            if mlbl in active_mps:
                                mounted = True
                                ro = bool(active_mps[mlbl]["readonly"])
                                share = f"DRV_{mlbl}"
                                if mlbl in by_lbl:
                                    letter = by_lbl[mlbl][0]
                                break

                results.append({
                    "dev": name,
                    "kname": kname,
                    "label": raw_lbl or name,
                    "safe_label": safe_lbl,
                    "fs": fstype,
                    "share": share,
                    "size_mb": min(0xFFFFFFFF, size_mb),
                    "mounted": mounted,
                    "readonly": ro,
                    "drive_letter": letter,
                    "removable": rm,
                })

        walk(tree)
        return results[:TMEDIA_MAX_HDRIVES]

    def mount_host_drive(self, dev: str, req_label: str, readonly: bool, pref_letter: int) -> tuple[bool, str]:
        dev = (dev or "").strip()
        if not re.match(r"^[A-Za-z0-9][A-Za-z0-9_-]{0,31}$", dev):
            return False, f"Invalid block device: {dev}"
        safe_label = re.sub(r"[^A-Za-z0-9_-]+", "_", (req_label or "").strip()).strip("_")[:24] or dev
        # Ensure unique safe_label among already-mounted host drives
        active = self._active_drive_mounts()
        hmap = self.load_host_drives_map()
        if safe_label in active:
            # Check if it's already mounted for this exact dev
            for ltr, rec in hmap.items():
                if rec.get("dev") == dev and rec.get("label") == safe_label:
                    return True, f"{safe_label} is already mounted as {ltr}:\\"
            safe_label = f"{safe_label[:16]}_{dev[:7]}"

        # Pick letter (prefer Win98's suggested free letter M..Z)
        used_letters = set(hmap.keys()) | {"A", "B", "C", "D", "L"}
        letter = ""
        if 69 <= pref_letter <= 90:
            cand = chr(pref_letter)
            if cand not in used_letters:
                letter = cand
        if not letter:
            for c in "MNOPQRSTUVWXYZEFGHIJK":
                if c not in used_letters:
                    letter = c
                    break
        if not letter:
            return False, "No free Windows 98 drive letters available."

        staged = os.path.join(RUN_DIR, "pending-host-mount.json")
        tmp = f"{staged}.tmp.{os.getpid()}"
        try:
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump({"dev": dev, "label": safe_label, "readonly": bool(readonly)}, f)
            os.chmod(tmp, 0o644)
            os.replace(tmp, staged)
        except OSError as e:
            return False, f"Failed to stage mount request: {e}"

        rc, out = run_cmd(["sudo", "-n", "/usr/local/bin/win98-ctl", "mount-host-drive"], timeout=15.0)
        res = {}
        for ln in reversed((out or "").splitlines()):
            ln = ln.strip()
            if ln.startswith("{") and ln.endswith("}"):
                try:
                    res = json.loads(ln)
                    break
                except Exception:
                    pass
        if rc != 0 or not res.get("ok"):
            err = res.get("error") or (out or "").strip() or f"mount-host-drive failed (rc={rc})"
            return False, str(err)[:150]

        actual_lbl = str(res.get("label") or safe_label)
        hmap[letter] = {
            "dev": dev,
            "label": actual_lbl,
            "share": str(res.get("share") or f"DRV_{actual_lbl}"),
            "mountpoint": str(res.get("mountpoint") or os.path.join(self.data_dir, ".win98-drives", actual_lbl)),
            "readonly": bool(readonly),
            "fstype": str(res.get("fstype") or ""),
        }
        self.save_host_drives_map(hmap)
        mode_s = "Read-Only" if readonly else "Read-Write"
        return True, f"Mounted /dev/{dev} ({actual_lbl}) as {letter}:\\ [{mode_s}]"

    def unmount_host_drive(self, arg: str) -> tuple[bool, str]:
        arg = (arg or "").strip()
        hmap = self.load_host_drives_map()
        label = arg
        if label.lower().startswith("drv_"):
            label = label[4:]
        rm_letter = ""
        for ltr, rec in list(hmap.items()):
            if rec.get("label") == label or rec.get("dev") == arg or rec.get("share") == arg:
                label = str(rec.get("label") or label)
                rm_letter = ltr
                break
        if not re.match(r"^[A-Za-z0-9][A-Za-z0-9_-]{0,23}$", label):
            return False, f"Unknown mounted host drive: {arg}"

        staged = os.path.join(RUN_DIR, "pending-host-unmount.json")
        tmp = f"{staged}.tmp.{os.getpid()}"
        try:
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump({"label": label}, f)
            os.chmod(tmp, 0o644)
            os.replace(tmp, staged)
        except OSError as e:
            return False, f"Failed to stage unmount request: {e}"

        rc, out = run_cmd(["sudo", "-n", "/usr/local/bin/win98-ctl", "unmount-host-drive"], timeout=15.0)
        res = {}
        for ln in reversed((out or "").splitlines()):
            ln = ln.strip()
            if ln.startswith("{") and ln.endswith("}"):
                try:
                    res = json.loads(ln)
                    break
                except Exception:
                    pass
        if rc != 0 or not res.get("ok"):
            err = res.get("error") or (out or "").strip() or f"unmount failed (rc={rc})"
            return False, str(err)[:150]

        if rm_letter and rm_letter in hmap:
            hmap.pop(rm_letter, None)
            self.save_host_drives_map(hmap)
        ltr_s = f" ({rm_letter}:)" if rm_letter else ""
        return True, f"Safely ejected {label}{ltr_s}"

    def list_net_drives(self) -> list[dict]:
        """List actively mounted SMB/NFS network drives recorded in host-drives.json."""
        active_mps = self._active_drive_mounts()
        hmap = self.load_host_drives_map()
        out: list[dict] = []
        for ltr in sorted(hmap.keys()):
            rec = hmap.get(ltr)
            if not isinstance(rec, dict) or not rec.get("is_net"):
                continue
            lbl = str(rec.get("label") or "")
            if not lbl or lbl not in active_mps:
                continue
            out.append({
                "proto": str(rec.get("proto") or "smb").upper()[:7],
                "share": str(rec.get("share") or f"DRV_{lbl}"),
                "target": str(rec.get("target") or lbl),
                "mounted": True,
                "readonly": bool(active_mps[lbl]["readonly"]),
                "drive_letter": ltr,
            })
        return out[:TMEDIA_MAX_NDRIVES]

    def mount_net_drive(
        self,
        proto: str,
        target: str,
        username: str,
        password: str,
        domain: str,
        readonly: bool,
        pref_letter: int,
    ) -> tuple[bool, str]:
        proto = (proto or "smb").strip().lower()
        target = (target or "").strip()
        username = (username or "").strip()
        domain = (domain or "").strip()
        if proto not in ("smb", "nfs"):
            return False, f"Unsupported network protocol: {proto}"
        if not target:
            return False, "Enter a network share path first."
        if any(c in target for c in (",", "\r", "\n", "\t", " ")) or target.startswith("-"):
            return False, "Network path cannot contain spaces, commas, or leading '-'."
        for fld in (username, password, domain):
            if any(c in fld for c in ("\r", "\n", "\x00")):
                return False, "Credentials cannot contain newline or NUL characters."

        if proto == "smb":
            norm_t = target.replace("\\", "/")
            if not re.match(r"^//[A-Za-z0-9._:-]+/[^/\s,]+(?:/[^\s,]+)*$", norm_t):
                return False, "SMB path must look like \\\\server\\share or //server/share."
            tail = norm_t.lstrip("/")
        else:
            if not re.match(r"^[A-Za-z0-9._:-]+:/[^\s,]*$", target):
                return False, "NFS path must look like server:/export/path."
            tail = target

        active = self._active_drive_mounts()
        hmap = self.load_host_drives_map()
        base_slug = re.sub(r"[^A-Za-z0-9_-]+", "_", tail).strip("_")[:16] or "share"
        safe_label = f"net_{base_slug}"
        if safe_label in active:
            for idx in range(2, 99):
                cand = f"net_{base_slug[:13]}_{idx}"
                if cand not in active:
                    safe_label = cand
                    break

        used_letters = set(hmap.keys()) | {"A", "B", "C", "D", "L"}
        letter = ""
        if 69 <= pref_letter <= 90:
            cand = chr(pref_letter)
            if cand not in used_letters:
                letter = cand
        if not letter:
            for c in "NOPQRSTUVWXYZMEFGHIJK":
                if c not in used_letters:
                    letter = c
                    break
        if not letter:
            return False, "No free Windows 98 drive letters available."

        staged = os.path.join(RUN_DIR, "pending-net-mount.json")
        tmp = f"{staged}.tmp.{os.getpid()}"
        try:
            fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
            with os.fdopen(fd, "w", encoding="utf-8") as f:
                json.dump({
                    "proto": proto,
                    "target": target,
                    "label": safe_label,
                    "username": username,
                    "password": password,
                    "domain": domain,
                    "readonly": bool(readonly),
                }, f)
            os.replace(tmp, staged)
        except OSError as e:
            return False, f"Failed to stage network mount request: {e}"

        try:
            rc, out = run_cmd(["sudo", "-n", "/usr/local/bin/win98-ctl", "mount-net-drive"], timeout=22.0)
        finally:
            try:
                if os.path.exists(staged):
                    os.unlink(staged)
            except OSError:
                pass
        res = {}
        for ln in reversed((out or "").splitlines()):
            ln = ln.strip()
            if ln.startswith("{") and ln.endswith("}"):
                try:
                    res = json.loads(ln)
                    break
                except Exception:
                    pass
        if rc != 0 or not res.get("ok"):
            err = res.get("error") or (out or "").strip() or f"mount-net-drive failed (rc={rc})"
            return False, str(err)[:155]

        actual_lbl = str(res.get("label") or safe_label)
        disp_tgt = str(res.get("target") or target)
        hmap[letter] = {
            "dev": "",
            "is_net": True,
            "proto": proto,
            "target": disp_tgt,
            "label": actual_lbl,
            "share": str(res.get("share") or f"DRV_{actual_lbl}"),
            "mountpoint": str(res.get("mountpoint") or os.path.join(self.data_dir, ".win98-drives", actual_lbl)),
            "readonly": bool(readonly),
            "fstype": proto,
        }
        self.save_host_drives_map(hmap)
        mode_s = "Read-Only" if readonly else "Read-Write"
        return True, f"Connected {proto.upper()} {disp_tgt} as {letter}:\\ [{mode_s}]"

    def unmount_net_drive(self, arg: str) -> tuple[bool, str]:
        return self.unmount_host_drive(arg)

    def _load_extra_disks(self) -> list[dict]:
        try:
            with open(self.extra_disks_json, "r", encoding="utf-8") as f:
                items = json.load(f)
            if isinstance(items, list):
                return [it for it in items if isinstance(it, dict) and it.get("path")][:TMEDIA_MAX_VDISKS]
        except Exception:
            pass
        return []

    def _save_extra_disks(self, items: list[dict]) -> tuple[bool, str]:
        try:
            os.makedirs(self.disk_dir, exist_ok=True)
            tmp = f"{self.extra_disks_json}.tmp.{os.getpid()}"
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(items[:TMEDIA_MAX_VDISKS], f, indent=2)
                f.flush()
            os.chmod(tmp, 0o644)
            os.replace(tmp, self.extra_disks_json)
            return True, ""
        except OSError as e:
            return False, f"Cannot save extra-disks.json: {e}"

    @staticmethod
    def _probe_disk_info(path: str) -> tuple[str, int]:
        """Return (format, virtual_size_mb) using qemu-img info."""
        rc, out = run_cmd(["qemu-img", "info", "--output=json", path], timeout=4.0)
        if rc == 0 and out.strip().startswith("{"):
            try:
                info = json.loads(out)
                fmt = str(info.get("format") or "raw").lower()
                if fmt not in ("qcow2", "raw", "vmdk", "vpc"):
                    fmt = "raw"
                vsz = int(info.get("virtual-size") or 0)
                return fmt, max(1, vsz // (1024 * 1024)) if vsz > 0 else 0
            except Exception:
                pass
        ext = os.path.splitext(path)[1].lower()
        fmt = {".qcow2": "qcow2", ".vmdk": "vmdk", ".vhd": "vpc"}.get(ext, "raw")
        try:
            sz = os.path.getsize(path) // (1024 * 1024)
        except OSError:
            sz = 0
        return fmt, sz

    def attach_vdisk(self, raw_path: str, readonly: bool = False) -> tuple[bool, str]:
        items = self._load_extra_disks()
        if len(items) >= TMEDIA_MAX_VDISKS:
            return False, f"Maximum {TMEDIA_MAX_VDISKS} extra virtual disks already attached (SCSI 2..7)."
        lpath = self.resolve_win98_path(raw_path)
        if not lpath:
            return False, "No virtual disk path provided."
        # Also allow bare filenames inside WIN98_DISK_DIR
        if not lpath.startswith("/") and "/" not in lpath and "\\" not in lpath:
            cand = os.path.join(self.disk_dir, lpath)
            if os.path.isfile(cand):
                lpath = cand
        if not os.path.isfile(lpath):
            return False, f"Virtual disk image not found: {raw_path}"
        if self.is_on_win98_c(lpath):
            return False, "Cannot attach a virtual disk on C:\\ (move it to L:\\ or a host drive first)."
        rp = os.path.realpath(lpath)
        if "," in rp or ":" in rp:
            return False, "Disk path cannot contain commas or colons."
        blocked = {os.path.realpath(self.disk_image), os.path.realpath(self.golden_image)}
        if rp in blocked:
            return False, "Cannot attach the main Windows 98 system disk as an extra disk."
        if any(os.path.realpath(str(it.get("path", ""))) == rp for it in items):
            return False, "That virtual disk is already attached."
        fmt, sz_mb = self._probe_disk_info(rp)
        items.append({"path": rp, "format": fmt, "readonly": bool(readonly)})
        ok, err = self._save_extra_disks(items)
        if not ok:
            return False, err
        return True, f"Attached {os.path.basename(rp)} ({fmt}, {sz_mb} MB) — restart Win98 to activate."

    def create_vdisk(self, name_or_path: str, size_gb: int) -> tuple[bool, str]:
        items = self._load_extra_disks()
        if len(items) >= TMEDIA_MAX_VDISKS:
            return False, f"Maximum {TMEDIA_MAX_VDISKS} extra virtual disks already attached (SCSI 2..7)."
        if size_gb < 1 or size_gb > 2048:
            return False, "Disk size must be between 1 GB and 2048 GB."
        raw = (name_or_path or "").strip()
        if not raw:
            return False, "Please enter a name for the new virtual disk."
        if ":" in raw or "\\" in raw or "/" in raw:
            lpath = self.resolve_win98_path(raw)
            if self.is_on_win98_c(lpath):
                return False, "Cannot create a virtual disk on C:\\ (save to L:\\ or leave as bare name)."
            if not lpath.lower().endswith(".qcow2"):
                lpath += ".qcow2"
            parent = os.path.dirname(lpath)
            if not parent or not os.path.isdir(parent):
                return False, f"Target folder does not exist: {parent}"
        else:
            safe = re.sub(r"[^A-Za-z0-9._-]+", "_", raw).strip("._")[:48]
            if not safe:
                return False, "Invalid virtual disk name."
            if not safe.lower().endswith(".qcow2"):
                safe += ".qcow2"
            os.makedirs(self.disk_dir, exist_ok=True)
            lpath = os.path.join(self.disk_dir, safe)
        if "," in lpath or ":" in lpath:
            return False, "Target path cannot contain commas or colons."
        if os.path.exists(lpath):
            return False, f"File already exists: {os.path.basename(lpath)}"
        rc, out = run_cmd(["qemu-img", "create", "-f", "qcow2", lpath, f"{size_gb}G"], timeout=15.0)
        if rc != 0:
            return False, f"qemu-img create failed: {(out or '').strip()[:100]}"
        try:
            os.chmod(lpath, 0o644)
        except OSError:
            pass
        rp = os.path.realpath(lpath)
        items.append({"path": rp, "format": "qcow2", "readonly": False})
        ok, err = self._save_extra_disks(items)
        if not ok:
            return False, err
        return True, f"Created {os.path.basename(rp)} ({size_gb} GB) — restart Win98 & run FDISK/Format."

    def detach_vdisk(self, idx: int, arg_path: str = "") -> tuple[bool, str]:
        items = self._load_extra_disks()
        if not items:
            return False, "No extra virtual disks are attached."
        if 0 <= idx < len(items):
            rem = items.pop(idx)
        else:
            return False, "Select a virtual disk to detach."
        ok, err = self._save_extra_disks(items)
        if not ok:
            return False, err
        return True, f"Detached {os.path.basename(str(rem.get('path', '')))} (file kept on disk) — restart Win98."

    def query_state(self) -> dict:
        with self._lock:
            ok_qb, blk_list = self.qmp_cmd({"execute": "query-block"}, timeout=2.5)
            blocks = blk_list if (ok_qb and isinstance(blk_list, list)) else []

            cd_inserted = False
            cd_is_phys = False
            cd_label = ""
            flp_inserted = False
            flp_ro = False
            flp_label = ""
            live_extra_paths: set[str] = set()

            for b in blocks:
                if not isinstance(b, dict):
                    continue
                dev = str(b.get("device") or "")
                qdev = str(b.get("qdev") or "")
                ins = b.get("inserted") if isinstance(b.get("inserted"), dict) else None
                fname = str(ins.get("file") or "") if ins else ""
                if dev == "hostcd0" or qdev == "cdrom0" or qdev.endswith("/cdrom0"):
                    if fname:
                        cd_inserted = True
                        cd_is_phys = fname.startswith("/dev/sr")
                        cd_label = self.linux_to_display(fname)
                elif dev == "floppy0":
                    if fname:
                        flp_inserted = True
                        flp_ro = bool(ins.get("ro"))
                        flp_label = self.linux_to_display(fname)
                elif dev.startswith("extradisk") and fname:
                    live_extra_paths.add(os.path.realpath(fname))

            phys_dev = self.detect_physical_cd()
            hdrives = self.list_host_drives()
            ndrives = self.list_net_drives()
            cifs_avail = os.path.exists("/sbin/mount.cifs") or bool(shutil.which("mount.cifs"))
            nfs_avail = os.path.exists("/sbin/mount.nfs") or bool(shutil.which("mount.nfs"))

            cfg_disks = self._load_extra_disks()
            vdisks = []
            cfg_real_set: set[str] = set()
            for idx, it in enumerate(cfg_disks):
                p = str(it.get("path") or "")
                rp = os.path.realpath(p) if os.path.exists(p) else p
                cfg_real_set.add(rp)
                fmt, sz_mb = self._probe_disk_info(p) if os.path.isfile(p) else (str(it.get("format") or "qcow2"), 0)
                vdisks.append({
                    "path": self.linux_to_display(p),
                    "format": fmt,
                    "size_mb": min(0xFFFFFFFF, sz_mb),
                    "scsi_id": 2 + idx,
                    "readonly": bool(it.get("readonly")),
                    "active_in_vm": (rp in live_extra_paths),
                })

            vdisk_reboot_req = (cfg_real_set != live_extra_paths)
            return {
                "cd_inserted": cd_inserted,
                "cd_is_phys": cd_is_phys,
                "cd_phys_avail": bool(phys_dev),
                "cd_phys_dev": phys_dev,
                "cd_label": cd_label,
                "flp_inserted": flp_inserted,
                "flp_ro": flp_ro,
                "flp_label": flp_label,
                "hdrives": hdrives,
                "vdisks": vdisks,
                "ndrives": ndrives,
                "cifs_avail": cifs_avail,
                "nfs_avail": nfs_avail,
                "vdisk_reboot_req": vdisk_reboot_req,
                "default_disk_dir": self.disk_dir,
            }

    def handle_req(
        self,
        op: int,
        flags: int,
        param: int,
        arg: str,
        path: str,
        user: str = "",
        password: str = "",
        domain: str = "",
    ) -> tuple[bool, str]:
        ro = bool(flags & TMEDIA_FLAG_RO)
        if op == TMEDIA_REFRESH:
            return True, "Refreshed."
        if op == TMEDIA_CD_MOUNT:
            return self.cd_mount(path)
        if op == TMEDIA_CD_PHYS:
            return self.cd_mount_physical()
        if op == TMEDIA_CD_EJECT:
            return self.cd_eject()
        if op == TMEDIA_FLP_MOUNT:
            return self.floppy_mount(path, readonly=ro)
        if op == TMEDIA_FLP_EJECT:
            return self.floppy_eject()
        if op == TMEDIA_HDRV_MOUNT:
            return self.mount_host_drive(arg, path, readonly=ro, pref_letter=param)
        if op == TMEDIA_HDRV_UNMOUNT:
            return self.unmount_host_drive(arg)
        if op == TMEDIA_VDISK_ATTACH:
            return self.attach_vdisk(path, readonly=ro)
        if op == TMEDIA_VDISK_CREATE:
            return self.create_vdisk(path, int(param))
        if op == TMEDIA_VDISK_DETACH:
            return self.detach_vdisk(int(param), arg)
        if op == TMEDIA_NDRV_MOUNT:
            proto = "nfs" if (flags & TMEDIA_FLAG_NFS) else "smb"
            return self.mount_net_drive(proto, path, user, password, domain, readonly=ro, pref_letter=param)
        if op == TMEDIA_NDRV_UNMOUNT:
            return self.unmount_net_drive(arg)
        return False, f"Unknown media op ({op})"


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

SCREENSAVER_XML = b"""
<node>
  <interface name='org.freedesktop.ScreenSaver'>
    <method name='Inhibit'>
      <arg type='s' name='application_name' direction='in'/>
      <arg type='s' name='reason_for_inhibit' direction='in'/>
      <arg type='u' name='cookie' direction='out'/>
    </method>
    <method name='UnInhibit'>
      <arg type='u' name='cookie' direction='in'/>
    </method>
    <method name='Throttle'>
      <arg type='s' name='application_name' direction='in'/>
      <arg type='s' name='reason_for_inhibit' direction='in'/>
      <arg type='u' name='cookie' direction='out'/>
    </method>
    <method name='UnThrottle'>
      <arg type='u' name='cookie' direction='in'/>
    </method>
    <method name='SimulateUserActivity'/>
    <method name='GetActive'>
      <arg type='b' name='active' direction='out'/>
    </method>
    <method name='GetActiveTime'>
      <arg type='u' name='seconds' direction='out'/>
    </method>
    <method name='GetSessionIdleTime'>
      <arg type='u' name='seconds' direction='out'/>
    </method>
    <method name='SetActive'>
      <arg type='b' name='e' direction='in'/>
      <arg type='b' name='active' direction='out'/>
    </method>
    <method name='Lock'/>
    <signal name='ActiveChanged'>
      <arg type='b' name='new_value'/>
    </signal>
  </interface>
</node>
"""

POWERMGMT_INHIBIT_XML = b"""
<node>
  <interface name='org.freedesktop.PowerManagement.Inhibit'>
    <method name='Inhibit'>
      <arg type='s' name='application' direction='in'/>
      <arg type='s' name='reason' direction='in'/>
      <arg type='u' name='cookie' direction='out'/>
    </method>
    <method name='UnInhibit'>
      <arg type='u' name='cookie' direction='in'/>
    </method>
    <method name='HasInhibit'>
      <arg type='b' name='has_inhibit' direction='out'/>
    </method>
    <signal name='HasInhibitChanged'>
      <arg type='b' name='has_inhibit'/>
    </signal>
  </interface>
</node>
"""


# =============================================================================
# Monitor Sleep / DPMS & Screensaver Inhibit Coordinator (#30)
# =============================================================================
class HostPowerManager:
    """Coordinates org.freedesktop.ScreenSaver / PowerManagement.Inhibit,
    gamepad activity detection, Win98 monitor sleep settings, and host Xorg DPMS."""

    JS_EVENT_FMT = "<IhBB"
    JS_EVENT_SIZE = 8
    JS_EVENT_BUTTON = 0x01
    JS_EVENT_AXIS = 0x02
    JS_EVENT_INIT = 0x80
    AXIS_DEADZONE = 6000
    GAMEPAD_HOLD_SEC = 60.0
    MAX_COOKIES = 256

    def __init__(
        self,
        display: str | None = None,
        dpms_sync_enabled: bool | None = None,
        dpms_override_sec: int | None = None,
        xset_runner=None,
        clock=None,
    ):
        self.lock = threading.Lock()
        self.display = display if display is not None else (os.environ.get("DISPLAY") or ":0")
        if dpms_sync_enabled is None:
            raw_sync = (os.environ.get("WIN98_DPMS_SYNC") or "auto").strip().lower()
            self.dpms_sync_enabled = raw_sync not in ("0", "off", "false", "no", "disable", "disabled")
        else:
            self.dpms_sync_enabled = bool(dpms_sync_enabled)

        if dpms_override_sec is None:
            raw_ovr = (os.environ.get("WIN98_DPMS_TIMEOUT") or "").strip()
            if raw_ovr.isdigit():
                self.dpms_override_sec: int | None = int(raw_ovr)
            else:
                self.dpms_override_sec = None
        else:
            self.dpms_override_sec = int(dpms_override_sec)

        self._clock = clock or time.monotonic
        self._xset_runner = xset_runner or self._default_xset_runner

        self._next_cookie = 1
        self._inhibits: dict[int, dict] = {}
        self._manual_inhibit = False
        self._gamepad_active_until = 0.0

        self._guest_monitor_off_sec = 0
        self._guest_ss_sec = 0
        self._guest_ss_running = False
        self._guest_ss_started_at = 0.0

        self._last_applied_xset: tuple[str, int] | None = None
        self._dpms_forced_off = False
        self._last_has_inhibit = False

        # Host /dev/input/js* non-blocking watchers
        self._js_fds: dict[str, int] = {}
        self._js_axes: dict[str, dict[int, int]] = {}
        self._last_js_scan = 0.0

    def _default_xset_runner(self, args: list[str]) -> bool:
        env = dict(os.environ)
        env["DISPLAY"] = self.display
        try:
            r = subprocess.run(
                ["xset"] + args,
                env=env,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                timeout=2.0,
            )
            return r.returncode == 0
        except (OSError, subprocess.SubprocessError):
            return False

    def add_inhibit(self, sender: str, app: str, reason: str, iface: str = "ScreenSaver") -> int:
        app_s = (app or "Linux App").strip()[:48] or "Linux App"
        reason_s = (reason or "Active media").strip()[:96]
        with self.lock:
            if len(self._inhibits) >= self.MAX_COOKIES:
                oldest = next(iter(self._inhibits))
                self._inhibits.pop(oldest, None)
            cookie = self._next_cookie
            self._next_cookie = (self._next_cookie + 1) & 0xFFFFFFFF
            if self._next_cookie == 0:
                self._next_cookie = 1
            while cookie in self._inhibits:
                cookie = (cookie + 1) & 0xFFFFFFFF or 1
            self._inhibits[cookie] = {
                "sender": sender or "",
                "app": app_s,
                "reason": reason_s,
                "iface": iface,
                "created_at": self._clock(),
            }
            return cookie

    def remove_inhibit(self, cookie: int, sender: str = "") -> bool:
        with self.lock:
            entry = self._inhibits.get(cookie)
            if not entry:
                return False
            if sender and entry["sender"] and entry["sender"] != sender:
                return False
            del self._inhibits[cookie]
            return True

    def release_sender(self, sender: str) -> int:
        if not sender:
            return 0
        with self.lock:
            dead = [c for c, v in self._inhibits.items() if v["sender"] == sender]
            for c in dead:
                del self._inhibits[c]
            return len(dead)

    def toggle_manual_inhibit(self) -> bool:
        with self.lock:
            self._manual_inhibit = not self._manual_inhibit
            return self._manual_inhibit

    def set_manual_inhibit(self, enabled: bool) -> bool:
        with self.lock:
            self._manual_inhibit = bool(enabled)
            return self._manual_inhibit

    def record_gamepad_activity(self, source: str = "host") -> None:
        _ = source
        now = self._clock()
        with self.lock:
            self._gamepad_active_until = max(self._gamepad_active_until, now + self.GAMEPAD_HOLD_SEC)

    def poll_host_gamepads(self, js_glob: str = "/dev/input/js*") -> bool:
        now = self._clock()
        if now - self._last_js_scan >= 5.0:
            self._last_js_scan = now
            found = set(glob.glob(js_glob))
            for stale in list(self._js_fds.keys()):
                if stale not in found:
                    try:
                        os.close(self._js_fds.pop(stale))
                    except OSError:
                        pass
                    self._js_axes.pop(stale, None)
            for path in sorted(found):
                if path not in self._js_fds and len(self._js_fds) < 8:
                    try:
                        fd = os.open(path, os.O_RDONLY | os.O_NONBLOCK)
                        self._js_fds[path] = fd
                        self._js_axes[path] = {}
                    except OSError:
                        pass

        active = False
        for path, fd in list(self._js_fds.items()):
            axes = self._js_axes.setdefault(path, {})
            for _ in range(64):
                try:
                    raw = os.read(fd, self.JS_EVENT_SIZE)
                except BlockingIOError:
                    break
                except OSError:
                    try:
                        os.close(self._js_fds.pop(path, fd))
                    except OSError:
                        pass
                    self._js_axes.pop(path, None)
                    break
                if len(raw) < self.JS_EVENT_SIZE:
                    break
                _ts, val, etype, num = struct.unpack(self.JS_EVENT_FMT, raw)
                if etype & self.JS_EVENT_INIT:
                    if (etype & ~self.JS_EVENT_INIT) == self.JS_EVENT_AXIS:
                        axes[num] = val
                    continue
                if etype == self.JS_EVENT_BUTTON:
                    active = True
                elif etype == self.JS_EVENT_AXIS:
                    prev = axes.get(num)
                    if prev is None:
                        axes[num] = val
                    elif abs(val - prev) > self.AXIS_DEADZONE:
                        axes[num] = val
                        active = True
        if active:
            self.record_gamepad_activity("host")
        return active

    def update_guest_sync(self, monitor_off_sec: int, screensave_sec: int, flags: int) -> dict:
        now = self._clock()
        ss_run = bool(flags & TPWR_FLAG_SS_RUNNING)
        gp_act = bool(flags & TPWR_FLAG_GAMEPAD_ACT)
        force_off = bool(flags & TPWR_FLAG_FORCE_OFF)
        force_on = bool(flags & TPWR_FLAG_FORCE_ON)
        mon_sec = max(0, min(86400, int(monitor_off_sec)))
        ss_sec = max(0, min(86400, int(screensave_sec)))

        with self.lock:
            ss_changed = (ss_run != self._guest_ss_running)
            self._guest_monitor_off_sec = mon_sec
            self._guest_ss_sec = ss_sec
            self._guest_ss_running = ss_run
            if ss_changed:
                self._guest_ss_started_at = now if ss_run else 0.0
            if gp_act:
                self._gamepad_active_until = max(self._gamepad_active_until, now + self.GAMEPAD_HOLD_SEC)

        return {
            "ss_changed": ss_changed,
            "ss_running": ss_run,
            "force_off": force_off,
            "force_on": force_on,
            "gamepad_active": gp_act,
        }

    def is_inhibited(self) -> bool:
        now = self._clock()
        with self.lock:
            return bool(self._inhibits) or self._manual_inhibit or (now < self._gamepad_active_until)

    def inhibit_summary(self) -> str:
        now = self._clock()
        with self.lock:
            names: list[str] = []
            seen: set[str] = set()
            if self._manual_inhibit:
                names.append("Manual")
                seen.add("Manual")
            for v in self._inhibits.values():
                a = v["app"]
                if a not in seen:
                    seen.add(a)
                    names.append(a)
            if now < self._gamepad_active_until and "Gamepad" not in seen:
                names.append("Gamepad")
            if not names:
                return ""
            if len(names) == 1:
                return names[0]
            return f"{names[0]} +{len(names) - 1}"

    def effective_dpms_sec(self) -> int:
        with self.lock:
            if not self.dpms_sync_enabled:
                return 0
            raw = self.dpms_override_sec if self.dpms_override_sec is not None else self._guest_monitor_off_sec
            if raw <= 0:
                return 0
            return max(60, min(86400, raw))

    def get_active(self) -> bool:
        with self.lock:
            return self._guest_ss_running

    def get_active_time(self) -> int:
        now = self._clock()
        with self.lock:
            if not self._guest_ss_running or self._guest_ss_started_at <= 0.0:
                return 0
            return max(0, int(now - self._guest_ss_started_at))

    def get_status(self) -> dict:
        now = self._clock()
        with self.lock:
            inhibited = bool(self._inhibits) or self._manual_inhibit or (now < self._gamepad_active_until)
            eff = 0
            if self.dpms_sync_enabled:
                raw = self.dpms_override_sec if self.dpms_override_sec is not None else self._guest_monitor_off_sec
                if raw > 0:
                    eff = max(60, min(86400, raw))
            return {
                "inhibited": inhibited,
                "manual_inhibit": self._manual_inhibit,
                "dbus_inhibit_count": len(self._inhibits),
                "dbus_apps": sorted({v["app"] for v in self._inhibits.values()}),
                "gamepad_active": now < self._gamepad_active_until,
                "dpms_sync_enabled": self.dpms_sync_enabled,
                "guest_monitor_off_sec": self._guest_monitor_off_sec,
                "guest_screensave_sec": self._guest_ss_sec,
                "guest_screensave_running": self._guest_ss_running,
                "effective_dpms_sec": eff,
                "xorg_dpms_active": (eff > 0 and not inhibited),
                "dpms_forced_off": self._dpms_forced_off,
            }

    def pop_inhibit_changed(self) -> tuple[bool, bool]:
        cur = self.is_inhibited()
        with self.lock:
            changed = (cur != self._last_has_inhibit)
            self._last_has_inhibit = cur
            return changed, cur

    def reconcile_xorg(self, force: bool = False) -> tuple[bool, tuple[str, int]]:
        inhibited = self.is_inhibited()
        eff_sec = self.effective_dpms_sec()
        target: tuple[str, int] = ("off", 0) if (inhibited or eff_sec <= 0) else ("on", eff_sec)

        with self.lock:
            was_forced_off = self._dpms_forced_off
            if was_forced_off and not inhibited and not force:
                # Keep monitor asleep without poking Xorg DPMS timers until wake or inhibit
                return False, target
            if not force and not was_forced_off and self._last_applied_xset == target:
                return False, target

        if was_forced_off and inhibited:
            self._xset_runner(["dpms", "force", "on"])

        if target[0] == "off":
            ok = self._xset_runner(["s", "off", "-dpms", "s", "noblank"])
        else:
            t_str = str(target[1])
            ok = self._xset_runner(["s", "off", "s", "noblank", "+dpms", "dpms", t_str, t_str, t_str])

        if ok:
            with self.lock:
                self._last_applied_xset = target
                if inhibited or force:
                    self._dpms_forced_off = False
        return ok, target

    def simulate_activity(self) -> bool:
        ok1 = self._xset_runner(["s", "reset"])
        with self.lock:
            was_off = self._dpms_forced_off
            self._dpms_forced_off = False
            self._last_applied_xset = None
        if was_off or self.effective_dpms_sec() > 0:
            self._xset_runner(["dpms", "force", "on"])
        ok2, _ = self.reconcile_xorg(force=True)
        return ok1 or ok2

    def force_monitor_off(self, respect_inhibit: bool = True) -> bool:
        if respect_inhibit and self.is_inhibited():
            return False
        eff_sec = self.effective_dpms_sec()
        t_str = str(eff_sec) if eff_sec > 0 else "0"
        # Program desired post-wake DPMS timeout before forcing off so mouse wake never inherits stale defaults
        self._xset_runner(["s", "off", "s", "noblank", "+dpms", "dpms", t_str, t_str, t_str])
        ok = self._xset_runner(["dpms", "force", "off"])
        if ok:
            with self.lock:
                self._dpms_forced_off = True
        return ok

    def force_monitor_on(self) -> bool:
        ok = self._xset_runner(["dpms", "force", "on"])
        with self.lock:
            self._dpms_forced_off = False
            self._last_applied_xset = None
        self.reconcile_xorg(force=True)
        return ok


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
        self._conn_gen = 0
        self.dbus_conn = None

        # Active icons: id -> {"kind", "tooltip", "bgra16", ...}
        self.icons_lock = threading.Lock()
        self.icons: dict[int, dict] = {}
        self.sni_lock = threading.Lock()
        self.sni_items: dict[str, dict] = {}  # key="bus_name|obj_path" -> info
        self.next_linux_id = TRAY_ID_LINUX_BASE

        # Notification click routing: nid -> app_name, Win98 path, or custom callback(action)
        self.notif_lock = threading.Lock()
        self.notif_seq = 1
        self.notif_apps: dict[int, str] = {}
        self.notif_open_paths: dict[int, str] = {}
        self.notif_callbacks: dict[int, object] = {}
        self.client_proto_ver = 1

        # Appliance update & crash-report state
        self.log_dir = os.environ.get("WIN98_LOG_DIR", "/var/log/win98-appliance")
        self.data_dir = os.environ.get("WIN98_DATA_DIR") or os.path.expanduser("~")
        self.c_mount = os.environ.get("WIN98_C_MOUNT", "/mnt/win98/C")
        self.disk_dir = os.environ.get("WIN98_DISK_DIR", "/var/lib/win98-disks")
        self.disk_image = os.environ.get("WIN98_DISK_IMAGE", os.path.join(self.disk_dir, "win98.qcow2"))
        self.golden_image = os.environ.get("WIN98_GOLDEN_IMAGE", os.path.join(self.disk_dir, "win98-golden.qcow2.bak"))
        self.media = HostMediaBackend(self.data_dir, self.c_mount, self.disk_dir, self.disk_image, self.golden_image)
        self.update_status_path = "/var/cache/win98-appliance/updates/status.json"
        self.update_status: dict = {}
        self._notified_update_ver = ""
        self._post_connect_started = False
        self._update_busy = False

        # Foreground window rect RPC waiters (TMSG_GET_FG_RECT -> TMSG_FG_RECT)
        self.fg_lock = threading.Lock()
        self.fg_seq = 1
        self.fg_waiters: dict[int, tuple[threading.Event, dict]] = {}

        # Native Win98 SE XDG FileChooser Portal RPC waiters (proto v8+)
        self.fp_lock = threading.Lock()
        self.fp_seq = 1
        self.fp_waiters: dict[int, tuple[threading.Event, dict]] = {}

        # Seamless .deb Setup Wizard sessions (#65)
        self._deb_lock = threading.Lock()
        self._deb_seq = 1
        self._deb_busy = False
        self._deb_sessions: dict[int, dict] = {}
        self._deb_reboot_allowed_sid: int = 0

        # Active host menus (icon_id -> {menu_item_id: (action_type, arg)})
        self.menu_lock = threading.Lock()
        self.host_menu_actions: dict[int, dict[int, tuple]] = {}

        # Live Wi-Fi / SysMon cached state
        self.last_lan_ip = "127.0.0.1"
        self.sysmon_open_until = 0.0
        self._last_usb_visible = False

        # Host <-> Guest Clock Sync state (#53)
        self._time_lock = threading.Lock()
        self._last_guest_time_mono = 0.0
        self._last_wall = time.time()
        self._last_mono = time.monotonic()

        # Global Media Key OSD toast state (#52)
        self._media_key_lock = threading.Lock()
        self._media_toast_nid = 900001

        # Monitor Sleep / DPMS & Screensaver Inhibit Sync (#30)
        self.power = HostPowerManager()
        self._last_guest_power_inhibit: bool | None = None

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
                    s.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass
                try:
                    s.close()
                except OSError:
                    pass
                if self.client_sock is s:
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
        with self.notif_lock:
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

    def send_media_state(self, st: dict | None = None) -> None:
        if st is None:
            st = self.media.query_state()
        hdrives = list(st.get("hdrives") or [])[:TMEDIA_MAX_HDRIVES]
        vdisks = list(st.get("vdisks") or [])[:TMEDIA_MAX_VDISKS]
        ndrives = list(st.get("ndrives") or [])[:TMEDIA_MAX_NDRIVES]
        with self.conn_lock:
            pver = self.client_proto_ver
        if pver >= 7:
            buf = bytearray(struct.pack(
                MEDIA_STATE_FMT,
                1 if st.get("cd_inserted") else 0,
                1 if st.get("cd_is_phys") else 0,
                1 if st.get("cd_phys_avail") else 0,
                1 if st.get("flp_inserted") else 0,
                1 if st.get("flp_ro") else 0,
                len(hdrives),
                len(vdisks),
                1 if st.get("vdisk_reboot_req") else 0,
                cp1252_fixed(str(st.get("cd_label") or ""), 160),
                cp1252_fixed(str(st.get("cd_phys_dev") or ""), 32),
                cp1252_fixed(str(st.get("flp_label") or ""), 160),
                cp1252_fixed(str(st.get("default_disk_dir") or ""), 128),
                len(ndrives),
                1 if st.get("cifs_avail") else 0,
                1 if st.get("nfs_avail") else 0,
                0,
            ))
        else:
            buf = bytearray(struct.pack(
                MEDIA_STATE_V5_FMT,
                1 if st.get("cd_inserted") else 0,
                1 if st.get("cd_is_phys") else 0,
                1 if st.get("cd_phys_avail") else 0,
                1 if st.get("flp_inserted") else 0,
                1 if st.get("flp_ro") else 0,
                len(hdrives),
                len(vdisks),
                1 if st.get("vdisk_reboot_req") else 0,
                cp1252_fixed(str(st.get("cd_label") or ""), 160),
                cp1252_fixed(str(st.get("cd_phys_dev") or ""), 32),
                cp1252_fixed(str(st.get("flp_label") or ""), 160),
                cp1252_fixed(str(st.get("default_disk_dir") or ""), 128),
            ))
        for d in hdrives:
            ltr_s = str(d.get("drive_letter") or "")
            ltr_b = ltr_s[0].upper().encode("ascii", errors="ignore") if ltr_s else b"\x00"
            if len(ltr_b) != 1:
                ltr_b = b"\x00"
            buf += struct.pack(
                MEDIA_HDRIVE_FMT,
                cp1252_fixed(str(d.get("dev") or ""), 24),
                cp1252_fixed(str(d.get("label") or ""), 32),
                cp1252_fixed(str(d.get("fs") or ""), 16),
                cp1252_fixed(str(d.get("share") or ""), 32),
                int(d.get("size_mb") or 0) & 0xFFFFFFFF,
                1 if d.get("mounted") else 0,
                1 if d.get("readonly") else 0,
                ltr_b,
                1 if d.get("removable") else 0,
            )
        for v in vdisks:
            buf += struct.pack(
                MEDIA_VDISK_FMT,
                cp1252_fixed(str(v.get("path") or ""), 192),
                cp1252_fixed(str(v.get("format") or "qcow2"), 12),
                int(v.get("size_mb") or 0) & 0xFFFFFFFF,
                int(v.get("scsi_id") or 2) & 0xFF,
                1 if v.get("readonly") else 0,
                1 if v.get("active_in_vm") else 0,
                0,
            )
        if pver >= 7:
            for nd in ndrives:
                ltr_s = str(nd.get("drive_letter") or "")
                ltr_b = ltr_s[0].upper().encode("ascii", errors="ignore") if ltr_s else b"\x00"
                if len(ltr_b) != 1:
                    ltr_b = b"\x00"
                buf += struct.pack(
                    MEDIA_NDRIVE_FMT,
                    cp1252_fixed(str(nd.get("proto") or "SMB"), 8),
                    cp1252_fixed(str(nd.get("share") or ""), 32),
                    cp1252_fixed(str(nd.get("target") or ""), 152),
                    1 if nd.get("mounted") else 0,
                    1 if nd.get("readonly") else 0,
                    ltr_b,
                    b"\x00" * 5,
                )
        self.send_msg(TMSG_MEDIA_STATE, bytes(buf))

    def _mount_iso_explorer_worker(self, iso_path: str) -> None:
        ico = self.renderer.render_svg(SVG_DISC_ICON, 32)
        if self.media.is_on_win98_c(iso_path):
            self.send_notify(
                "Virtual CD (D:)",
                "Staging disc image from C:\\...",
                f"Caching {os.path.basename(iso_path)} safely to host before mounting.",
                bgra32=ico, timeout_ms=4000,
            )
        ok, msg = self.media.cd_mount(iso_path)
        self.send_media_state()
        if ok:
            nid = self.send_notify("Virtual CD (D:)", "Disc Image Mounted", msg, bgra32=ico, timeout_ms=5000)
            with self.notif_lock:
                self.notif_open_paths[nid] = "D:\\"
            time.sleep(0.35)
            send_unix_cmd(BRIDGE_SOCK, "SHELL_EXEC EXPLORER.EXE\tD:\\\t\n", timeout=2.5)
        else:
            self.send_notify("Virtual CD (D:)", "Failed to Mount ISO", msg, bgra32=ico, timeout_ms=7000)

    @staticmethod
    def _host_ntp_synced() -> bool:
        rc, out = run_cmd(["timedatectl", "show", "-p", "NTPSynchronized", "--value"], timeout=2.0)
        return rc == 0 and out.strip().lower() == "yes"

    def send_time_sync(self, ntp_synced: bool | None = None) -> None:
        if ntp_synced is None:
            ntp_synced = self._host_ntp_synced()
        lt = time.localtime()
        fl = TTIME_FLAG_NTP_SYNCED if ntp_synced else 0
        payload = struct.pack(
            TIME_MSG_FMT,
            lt.tm_year & 0xFFFF,
            lt.tm_mon & 0xFF,
            lt.tm_mday & 0xFF,
            lt.tm_hour & 0xFF,
            lt.tm_min & 0xFF,
            lt.tm_sec & 0xFF,
            fl,
        )
        self.send_msg(TMSG_TIME_SYNC, payload)

    def send_power_state(self, inhibit: bool, force_wake: bool = False, force_send: bool = False) -> None:
        with self.conn_lock:
            pver = self.client_proto_ver
            has_cli = bool(self.client_sock)
        if not has_cli or pver < 6:
            return
        if not force_send and not force_wake and self._last_guest_power_inhibit == bool(inhibit):
            return
        payload = struct.pack(POWER_STATE_FMT, 1 if inhibit else 0, 1 if force_wake else 0, 0)
        if self.send_msg(TMSG_POWER_STATE, payload):
            self._last_guest_power_inhibit = bool(inhibit)

    def sync_power_all(self, force_guest: bool = False, force_wake: bool = False) -> None:
        changed, cur_inh = self.power.pop_inhibit_changed()
        self.power.reconcile_xorg()
        self.send_power_state(cur_inh, force_wake=force_wake, force_send=(force_guest or changed))
        if changed and self.dbus_conn:
            try:
                args = gv_tuple([GLIB.g_variant_new_boolean(1 if cur_inh else 0)])
                GIO.g_dbus_connection_emit_signal(
                    self.dbus_conn, None, b"/org/freedesktop/PowerManagement/Inhibit",
                    b"org.freedesktop.PowerManagement.Inhibit", b"HasInhibitChanged", args, None
                )
            except Exception:
                pass

    def _handle_guest_time_set(self, year: int, month: int, day: int, hour: int, minute: int, second: int) -> None:
        if year < 1998 or year > 2099:
            return
        try:
            target_dt = datetime.datetime(year, month, day, hour, minute, second)
        except ValueError:
            return
        delta = abs(datetime.datetime.now().timestamp() - target_dt.timestamp())
        if delta <= 2.5:
            return
        iso = target_dt.strftime("%Y-%m-%d %H:%M:%S")
        staged = os.path.join(RUN_DIR, "pending-host-time.json")
        tmp = f"{staged}.tmp.{os.getpid()}"
        with self._time_lock:
            self._last_guest_time_mono = time.monotonic()
            try:
                with open(tmp, "w", encoding="utf-8") as f:
                    json.dump({"iso": iso}, f)
                os.chmod(tmp, 0o644)
                os.replace(tmp, staged)
            except OSError as e:
                sys.stderr.write(f"[portal-trayd] Failed to stage host time update: {e}\n")
                sys.stderr.flush()
                return
            rc, out = run_cmd(["sudo", "-n", "/usr/local/bin/win98-ctl", "set-host-time"], timeout=8.0)
            self._last_wall = time.time()
            self._last_mono = time.monotonic()
            self._last_guest_time_mono = self._last_mono
        res = {}
        for ln in reversed((out or "").splitlines()):
            ln = ln.strip()
            if ln.startswith("{") and ln.endswith("}"):
                try:
                    res = json.loads(ln)
                    break
                except Exception:
                    pass
        if rc == 0 and res.get("ok"):
            rtc_note = " & CMOS RTC" if res.get("rtc_synced") else ""
            sys.stderr.write(f"[portal-trayd] Synced host clock{rtc_note} from Win98 -> {iso}\n")
            sys.stderr.flush()
            self.send_notify("Clock Sync", "Host Clock Updated",
                             f"Synced host clock{rtc_note} to {iso}.", timeout_ms=4000)
        else:
            err = res.get("error") or (out or "").strip() or f"rc={rc}"
            sys.stderr.write(f"[portal-trayd] Host clock update failed ({iso}): {err}\n")
            sys.stderr.flush()

    # -------------------------------------------------------------------------
    # Global Host Media Keys -> PipeWire Volume/Mute + MPRIS Playback (#52)
    # -------------------------------------------------------------------------
    def _mpris_list_players(self) -> list[str]:
        if not self.dbus_conn:
            return []
        err = c_void_p(None)
        res = GIO.g_dbus_connection_call_sync(
            self.dbus_conn, b"org.freedesktop.DBus", b"/org/freedesktop/DBus",
            b"org.freedesktop.DBus", b"ListNames", None, None, 0, 600, None, ctypes.byref(err),
        )
        if err.value:
            GLIB.g_error_free(err)
            return []
        if not res:
            return []
        players: list[str] = []
        try:
            v0 = GLIB.g_variant_get_child_value(res, 0)
            n = GLIB.g_variant_n_children(v0)
            for i in range(n):
                c = GLIB.g_variant_get_child_value(v0, i)
                nm = gv_str(c)
                GLIB.g_variant_unref(c)
                if nm.startswith("org.mpris.MediaPlayer2."):
                    players.append(nm)
            GLIB.g_variant_unref(v0)
        finally:
            GLIB.g_variant_unref(res)
        return players

    def _mpris_get_prop(self, bus_name: str, iface: str, prop: str):
        v = self._dbus_get_prop(bus_name, "/org/mpris/MediaPlayer2", iface, prop)
        return v

    def _mpris_dispatch(self, action: str) -> tuple[bool, str, str]:
        method_map = {
            "play":  ("PlayPause", "Play / Pause"),
            "pause": ("Pause",     "Paused"),
            "stop":  ("Stop",      "Stopped"),
            "next":  ("Next",      "Next Track"),
            "prev":  ("Previous",  "Previous Track"),
        }
        if action not in method_map or not self.dbus_conn:
            return False, "", ""
        method, label = method_map[action]
        players = self._mpris_list_players()
        if not players:
            return False, "Media Keys", "No active Linux media player (MPRIS)"

        # Prefer a player whose PlaybackStatus == "Playing"
        chosen = players[0]
        for pl in players:
            vp = self._mpris_get_prop(pl, "org.mpris.MediaPlayer2.Player", "PlaybackStatus")
            st = ""
            if vp:
                st = gv_str(vp)
                GLIB.g_variant_unref(vp)
            if st == "Playing":
                chosen = pl
                break

        err = c_void_p(None)
        res = GIO.g_dbus_connection_call_sync(
            self.dbus_conn, chosen.encode("utf-8"), b"/org/mpris/MediaPlayer2",
            b"org.mpris.MediaPlayer2.Player", method.encode("utf-8"),
            None, None, 0, 800, None, ctypes.byref(err),
        )
        if err.value:
            GLIB.g_error_free(err)
            return False, "Media Keys", f"Player {chosen.split('.')[-1]} did not respond"
        if res:
            GLIB.g_variant_unref(res)

        ident = chosen.split(".")[-1].capitalize()
        vi = self._mpris_get_prop(chosen, "org.mpris.MediaPlayer2", "Identity")
        if vi:
            s_id = gv_str(vi).strip()
            GLIB.g_variant_unref(vi)
            if s_id:
                ident = s_id
        return True, ident, label

    @staticmethod
    def _wpctl_read_vol(target: str) -> tuple[int, bool]:
        rc, out = run_cmd(["wpctl", "get-volume", target], timeout=1.5)
        if rc != 0:
            return 0, False
        m = re.search(r"Volume:\s*([0-9.]+)", out)
        pct = int(round(float(m.group(1)) * 100.0)) if m else 0
        muted = "[MUTED]" in out.upper()
        return max(0, min(150, pct)), muted

    def handle_media_key(self, action: str) -> None:
        with self._media_key_lock:
            title = ""
            body = ""
            ico = None
            if action in ("vol_up", "vol_down", "mute"):
                if action == "vol_up":
                    run_cmd(["wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "0"], timeout=1.5)
                    run_cmd(["wpctl", "set-volume", "-l", "1.0", "@DEFAULT_AUDIO_SINK@", "5%+"], timeout=1.5)
                elif action == "vol_down":
                    run_cmd(["wpctl", "set-volume", "@DEFAULT_AUDIO_SINK@", "5%-"], timeout=1.5)
                else:
                    run_cmd(["wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle"], timeout=1.5)
                pct, muted = self._wpctl_read_vol("@DEFAULT_AUDIO_SINK@")
                title = "Volume Muted" if muted else f"Volume: {pct}%"
                bars = "#" * (min(100, pct) // 10) + "-" * (10 - (min(100, pct) // 10))
                body = f"[{bars}] {'Muted' if muted else f'{pct}%'} (Synced with Win98 Mixer)"
                ico = self.renderer.render_svg(svg_audio_switcher_icon(muted), 32)
            elif action == "mic_mute":
                run_cmd(["wpctl", "set-mute", "@DEFAULT_AUDIO_SOURCE@", "toggle"], timeout=1.5)
                pct, muted = self._wpctl_read_vol("@DEFAULT_AUDIO_SOURCE@")
                title = "Microphone Muted" if muted else f"Microphone Active ({pct}%)"
                body = "Host default microphone input"
                ico = self.renderer.render_svg(svg_audio_switcher_icon(muted), 32)
            elif action in ("play", "pause", "stop", "next", "prev"):
                ok, player, lbl = self._mpris_dispatch(action)
                if not ok and not player:
                    return
                title = f"{player}: {lbl}" if ok else player
                body = "MPRIS Media Control" if ok else lbl
                ico = self.renderer.render_svg(svg_audio_switcher_icon(False), 32)
            else:
                return

            # Suppress popup toast over exclusive fullscreen 3D games (same as PrintScreen!)
            fg = self.query_win98_fg_rect(0.15)
            if not (fg and fg.get("is_fullscreen")):
                self.send_notify("Audio / Media", title, body, bgra32=ico,
                                 timeout_ms=2000, nid=self._media_toast_nid)

    def send_deb_info(self, session_id: int, info: dict) -> bool:
        folders = list(info.get("folders") or [])[:TDEB_MAX_SM_FOLDERS]
        bgra32 = info.get("bgra32")
        has_icon = 1 if (bgra32 and len(bgra32) == 4096) else 0
        buf = bytearray(struct.pack(
            DEB_INFO_FMT,
            session_id & 0xFFFFFFFF,
            int(info.get("installed_size_kb", 0)) & 0xFFFFFFFF,
            int(info.get("action_hint", TDEB_ACT_INSTALL)) & 0xFF,
            int(info.get("has_gui_app", 0)) & 0xFF,
            int(info.get("default_desktop", 0)) & 0xFF,
            int(info.get("default_startmenu", 0)) & 0xFF,
            len(folders) & 0xFF,
            has_icon,
            0,
            cp1252_fixed(info.get("pkg_name", ""), 64),
            cp1252_fixed(info.get("app_title", ""), 64),
            cp1252_fixed(info.get("pkg_ver", ""), 48),
            cp1252_fixed(info.get("pkg_arch", ""), 24),
            cp1252_fixed(info.get("installed_ver", ""), 48),
            cp1252_fixed(info.get("maintainer", ""), 64),
            cp1252_fixed(info.get("deb_display", ""), 128),
            cp1252_fixed(info.get("default_sm_folder", ""), 64),
            cp1252_fixed(info.get("description", ""), 384),
        ))
        for fld in folders:
            buf += cp1252_fixed(fld, TDEB_FOLDER_LEN)
        if has_icon:
            buf += bgra32
        return self.send_msg(TMSG_DEB_INFO, bytes(buf))

    def send_deb_progress(self, session_id: int, pct: int, stage: int, status_line: str,
                          log_chunk: str = "", can_launch: bool = False, is_remove: bool = False,
                          launch_slug: str = "", launch_name: str = "",
                          needs_reboot: bool = False) -> bool:
        raw_log = b""
        if log_chunk:
            norm = log_chunk.replace("\r\n", "\n").replace("\r", "\n").replace("\n", "\r\n")
            raw_log = norm.encode("cp1252", errors="replace")
        extra_flags = TDEB_PFLAG_NEEDS_REBOOT if needs_reboot else 0
        # Send in <= 4096 byte chunks so every frame fits comfortably under TRAY_MAX_PAYLOAD
        if len(raw_log) <= 4096:
            payload = struct.pack(
                DEB_PROG_FMT,
                session_id & 0xFFFFFFFF,
                max(0, min(100, int(pct))),
                stage & 0xFF,
                1 if can_launch else 0,
                1 if is_remove else 0,
                len(raw_log),
                extra_flags,
                cp1252_fixed(status_line, 96),
                cp1252_fixed(launch_slug, 32),
                cp1252_fixed(launch_name, 64),
            ) + raw_log
            return self.send_msg(TMSG_DEB_PROGRESS, payload)
        ok = True
        for off in range(0, len(raw_log), 4096):
            chunk = raw_log[off : off + 4096]
            is_last = (off + 4096 >= len(raw_log))
            payload = struct.pack(
                DEB_PROG_FMT,
                session_id & 0xFFFFFFFF,
                max(0, min(100, int(pct))),
                (stage if is_last else TDEB_STAGE_RUNNING) & 0xFF,
                1 if (can_launch and is_last) else 0,
                1 if is_remove else 0,
                len(chunk),
                extra_flags if is_last else 0,
                cp1252_fixed(status_line, 96),
                cp1252_fixed(launch_slug if is_last else "", 32),
                cp1252_fixed(launch_name if is_last else "", 64),
            ) + chunk
            ok = self.send_msg(TMSG_DEB_PROGRESS, payload) and ok
        return ok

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

                # 6) Detect host wall-clock jumps (e.g. post-boot NTP step after Wi-Fi connects)
                #    and periodic NTP drift catchup -> push to Win98 SetLocalTime (#53)
                with self._time_lock:
                    now_wall = time.time()
                    now_mono = time.monotonic()
                    wall_jump = abs((now_wall - self._last_wall) - (now_mono - self._last_mono))
                    since_guest = now_mono - self._last_guest_time_mono
                    self._last_wall = now_wall
                    self._last_mono = now_mono
                if wall_jump >= 3.0 and since_guest > 8.0:
                    sys.stderr.write(f"[portal-trayd] Host clock jumped {wall_jump:.1f}s -> syncing Win98 clock\n")
                    sys.stderr.flush()
                    self.send_time_sync()
                elif tick > 0 and tick % 200 == 0 and since_guest > 30.0:
                    if self._host_ntp_synced():
                        self.send_time_sync(ntp_synced=True)

                # 7) Poll host gamepads (/dev/input/js*) and reconcile DPMS / screensaver inhibit (#30)
                self.power.poll_host_gamepads()
                self.sync_power_all()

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
        with self.sni_lock:
            item = self.sni_items.get(key)
            if not item:
                return
            bus_name, obj_path, iface, icon_id = item["bus"], item["path"], item["iface"], item["icon_id"]
        if not self.dbus_conn:
            return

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

        new_menu_path = None
        v_menu = self._dbus_get_prop(bus_name, obj_path, iface, "Menu")
        if v_menu:
            new_menu_path = gv_str(v_menu)
            GLIB.g_variant_unref(v_menu)

        final_title = title or bus_name
        with self.sni_lock:
            live = self.sni_items.get(key)
            if not live:
                return
            if new_menu_path is not None:
                live["menu_path"] = new_menu_path
            live["title"] = final_title
        bgra16 = self._sni_extract_bgra16(bus_name, obj_path, iface)
        self.push_icon(icon_id, TKIND_LINUX_SNI, final_title, bgra16)

    def register_sni(self, sender: str, service: str) -> None:
        if service.startswith("/"):
            bus_name, obj_path = sender, service
        else:
            bus_name, obj_path = service, "/StatusNotifierItem"
        key = f"{bus_name}|{obj_path}"
        added_id = None
        with self.sni_lock:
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
                added_id = iid
        if added_id is not None:
            sys.stderr.write(f"[portal-trayd] Registered SNI icon #{added_id}: {bus_name} {obj_path}\n")
            sys.stderr.flush()
        self.refresh_sni_item(key)

    def unregister_sni_by_owner(self, owner: str) -> None:
        removed_ids: list[int] = []
        with self.sni_lock:
            drop = [k for k, v in self.sni_items.items() if v["bus"] == owner or v["sender"] == owner]
            for k in drop:
                removed_ids.append(self.sni_items[k]["icon_id"])
                del self.sni_items[k]
        for iid in removed_ids:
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
                with self.menu_lock:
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
            with self.menu_lock:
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
            with self.menu_lock:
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
                m_st = self.media.query_state()
                items = [
                    {"id": 1, "flags": 0, "label": "Open Host System Monitor..."},
                    {"id": 2, "flags": 0, "label": "Drives & Media..."},
                    {"id": 3, "flags": 0, "label": "Host File Commander"},
                ]
                acts = {
                    1: ("open_sysmon", None),
                    2: ("open_media", None),
                    3: ("open_hostcmd", None),
                }
                mid = 4
                if m_st.get("cd_inserted"):
                    items.append({"id": mid, "flags": 0, "label": "Eject Virtual CD (D:)"})
                    acts[mid] = ("eject_cd", None)
                    mid += 1
                items.append({"id": mid, "flags": 0, "label": "Open Linux Terminal"})
                acts[mid] = ("open_term", None)
                mid += 1
                items.append({"id": mid, "flags": TMENU_SEP, "label": ""}); mid += 1
                pwr_st = self.power.get_status()
                pwr_sum = self.power.inhibit_summary()
                if pwr_st["manual_inhibit"]:
                    awake_lbl = "Keep Screen Awake"
                elif pwr_sum:
                    awake_lbl = f"Keep Screen Awake ({pwr_sum[:24]})"
                else:
                    awake_lbl = "Keep Screen Awake"
                items.append({
                    "id": mid,
                    "flags": TMENU_CHECKED if pwr_st["manual_inhibit"] else 0,
                    "label": awake_lbl,
                })
                acts[mid] = ("toggle_keep_awake", None)
                mid += 1
                items.append({"id": mid, "flags": 0, "label": "Turn Off Monitor Now"})
                acts[mid] = ("monitor_off_now", None)
                mid += 1
                items.append({"id": mid, "flags": TMENU_SEP, "label": ""}); mid += 1
                items.append({"id": mid, "flags": 0, "label": "Sync Linux Apps & Icons"})
                acts[mid] = ("sync_apps", None)
                mid += 1
                items.append({"id": mid, "flags": TMENU_SEP, "label": ""}); mid += 1
                if upd.get("update_available") and upd.get("latest"):
                    ver = str(upd.get("latest"))[:16]
                    items.append({"id": mid, "flags": 0, "label": f"Install Update v{ver} (Snapshot + Reboot)"})
                    acts[mid] = ("install_update", ver)
                    mid += 1
                items.append({"id": mid, "flags": 0, "label": "Check for 98-Forever Updates..."})
                acts[mid] = ("check_update", None)
                mid += 1
                items.append({"id": mid, "flags": 0, "label": "98-Forever User Manual (Help)..."})
                acts[mid] = ("open_manual", None)
                mid += 1
                items.append({"id": mid, "flags": 0, "label": "98-Forever Technical Reference..."})
                acts[mid] = ("open_tech_manual", None)
                mid += 1
                items.append({"id": mid, "flags": 0, "label": "Report a Bug / Collect Logs..."})
                acts[mid] = ("bug_report", None)
                mid += 1
                crash_dir = os.path.join(self.data_dir, "CrashReports")
                if os.path.isdir(crash_dir) and glob.glob(os.path.join(crash_dir, "*.zip")):
                    items.append({"id": mid, "flags": 0, "label": "Open Crash Reports (L:\\CrashReports)"})
                    acts[mid] = ("open_crashes", None)
                    mid += 1
                with self.menu_lock:
                    self.host_menu_actions[icon_id] = acts
                self.send_menu(icon_id, x, y, items)
            return

        # Linux SNI item
        with self.sni_lock:
            snap_sni = [dict(v) for v in self.sni_items.values()]
        for item in snap_sni:
            if item["icon_id"] == icon_id:
                if button in (TCLICK_LEFT, TCLICK_DBLCLICK):
                    self._sni_activate(item)
                else:
                    self._sni_show_menu(item, x, y)
                return

    def handle_menu_select(self, icon_id: int, item_id: int) -> None:
        if icon_id < TRAY_ID_LINUX_BASE:
            with self.menu_lock:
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
            elif kind == "open_media":
                with self.conn_lock:
                    pver = self.client_proto_ver
                if pver < 5:
                    self.send_notify(
                        "Drives & Media",
                        "Restart Windows 98 SE to Activate",
                        "Updated guest tools are staged; restart Windows 98 to enable Drives & Media.",
                        timeout_ms=6000,
                    )
                    return
                self.send_media_state()
                self.send_open_dialog(TDLG_MEDIA)
            elif kind == "open_hostcmd":
                if (os.path.isdir(os.path.join(self.c_mount, "TOOLS")) and
                        not os.path.isfile(os.path.join(self.c_mount, "TOOLS", "HOSTCMD.EXE")) and
                        not os.path.isfile(os.path.join(self.c_mount, "TOOLS", "hostcmd.exe"))):
                    self.send_notify(
                        "Host File Commander",
                        "Restart Windows 98 SE to Activate",
                        "Updated guest tools are staged; restart Windows 98 to activate Host File Commander.",
                        timeout_ms=6000,
                    )
                    return
                send_unix_cmd(BRIDGE_SOCK, "SHELL_EXEC C:\\TOOLS\\HOSTCMD.EXE\t\tC:\\TOOLS\n")
            elif kind == "eject_cd":
                ok, msg = self.media.cd_eject()
                self.send_media_state()
                self.send_notify("Virtual CD (D:)", "Virtual CD Ejected" if ok else "Eject Failed",
                                 msg, bgra32=self.renderer.render_svg(SVG_DISC_ICON, 32), timeout_ms=4000)
            elif kind == "open_term":
                send_unix_cmd(BRIDGE_SOCK, "LAUNCH_PORTAL term\t\n")
            elif kind == "toggle_keep_awake":
                now_on = self.power.toggle_manual_inhibit()
                self.sync_power_all(force_guest=True)
                self.send_notify(
                    "Display Power",
                    "Keep Screen Awake: ON" if now_on else "Keep Screen Awake: OFF",
                    "Monitor sleep and screensaver inhibited." if now_on else "Restored normal display sleep policy.",
                    timeout_ms=3000,
                )
            elif kind == "monitor_off_now":
                def _sleep_now():
                    time.sleep(0.6)
                    self.power.force_monitor_off(respect_inhibit=False)
                threading.Thread(target=_sleep_now, daemon=True).start()
            elif kind == "sync_apps":
                subprocess.Popen(["/usr/local/bin/portal-appsync"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            elif kind == "check_update":
                threading.Thread(target=self._run_update_check, args=(True,), daemon=True).start()
            elif kind == "open_manual":
                send_unix_cmd(BRIDGE_SOCK, "SHELL_EXEC C:\\WINDOWS\\HH.EXE\tC:\\TOOLS\\98HELP.CHM\tC:\\TOOLS\n")
            elif kind == "open_tech_manual":
                send_unix_cmd(BRIDGE_SOCK, "SHELL_EXEC C:\\WINDOWS\\HH.EXE\tC:\\TOOLS\\98TECH.CHM\tC:\\TOOLS\n")
            elif kind == "install_update":
                threading.Thread(target=self._run_install_update, args=(str(arg or ""),), daemon=True).start()
            elif kind == "bug_report":
                threading.Thread(target=self._run_bug_report, daemon=True).start()
            elif kind == "open_crashes":
                send_unix_cmd(BRIDGE_SOCK, "SHELL_EXEC EXPLORER.EXE\tL:\\CrashReports\t\n")
            return

        with self.sni_lock:
            snap_sni = [dict(v) for v in self.sni_items.values()]
        for item in snap_sni:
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
        with self.notif_lock:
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
                with self.notif_lock:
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
    # Seamless .deb Package Setup Wizard Controller (#65)
    # -------------------------------------------------------------------------
    @staticmethod
    def _dpkg_list_desktop_ids(pkg_name: str) -> list[str]:
        rc, out = run_cmd(["dpkg", "-L", pkg_name], timeout=5.0)
        if rc != 0:
            return []
        ids: list[str] = []
        for line in out.splitlines():
            p = line.strip()
            if (p.startswith(("/usr/share/applications/", "/usr/local/share/applications/"))
                    and p.lower().endswith(".desktop")):
                app_id = os.path.splitext(os.path.basename(p))[0].lower()
                if app_id and app_id not in ids:
                    ids.append(app_id)
        return ids

    def _find_launchable_app(self, desktop_ids: list[str], pkg_name: str) -> tuple[str, str]:
        idx_paths = [
            os.path.join(RUN_DIR, "apps-index.json"),
            os.path.join(self.data_dir, ".config", "win98-portal", "apps-index.json"),
        ]
        apps = []
        for ip in idx_paths:
            if os.path.isfile(ip):
                try:
                    doc = json.load(open(ip, "r", encoding="utf-8"))
                    if isinstance(doc, dict) and isinstance(doc.get("apps"), list):
                        apps = doc["apps"]
                        break
                except Exception:
                    pass
        want_ids = {d.lower() for d in desktop_ids}
        for a in apps:
            if str(a.get("id", "")).lower() in want_ids:
                return str(a.get("slug", "")), str(a.get("name", ""))
        pkg_low = pkg_name.lower()
        for a in apps:
            if str(a.get("id", "")).lower() == pkg_low or str(a.get("slug", "")).lower() == pkg_low:
                return str(a.get("slug", "")), str(a.get("name", ""))
        return "", ""

    def _open_deb_wizard_worker(self, real_path: str, orig_path: str) -> None:
        info = deb_inspect_archive(
            real_path, orig_path=orig_path, data_dir=self.data_dir,
            c_mount=self.c_mount, renderer=self.renderer,
        )
        if not info:
            self.send_notify(
                "Package Setup", "Invalid Debian Package",
                f"Could not read Debian metadata from {os.path.basename(orig_path or real_path)}.",
                bgra32=self.renderer.render_svg(SVG_CRASH_ICON, 32),
            )
            return
        with self._deb_lock:
            sid = self._deb_seq
            self._deb_seq = (self._deb_seq + 1) & 0xFFFFFFFF
            if self._deb_seq == 0:
                self._deb_seq = 1
            self._deb_sessions[sid] = info
            if len(self._deb_sessions) > 8:
                self._deb_sessions.pop(next(iter(self._deb_sessions)))
        sys.stderr.write(
            f"[portal-trayd] Opening Win98 .deb Setup Wizard session #{sid}: "
            f"{info['pkg_name']} {info['pkg_ver']} ({info['deb_display']})\n"
        )
        sys.stderr.flush()
        self.send_deb_info(sid, info)

    def _stream_ctl_cmd(self, session_id: int, argv: list[str], is_remove: bool) -> int:
        pct = 12
        status = "Removing package via Debian APT..." if is_remove else "Resolving dependencies via Debian APT..."
        self.send_deb_progress(session_id, pct, TDEB_STAGE_RUNNING, status, is_remove=is_remove)
        try:
            proc = subprocess.Popen(
                argv, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                text=True, errors="replace", bufsize=1,
            )
        except OSError as e:
            self.send_deb_progress(session_id, 100, TDEB_STAGE_DONE_ERR, f"Launch error: {e}",
                                   log_chunk=f"ERROR: {e}\n", is_remove=is_remove)
            return 1

        assert proc.stdout is not None
        buf_lines: list[str] = []
        last_flush = time.monotonic()
        for raw_line in proc.stdout:
            clean = strip_ansi(raw_line)
            low = clean.lower()
            if "reading package lists" in low:
                pct, status = max(pct, 18), "Reading Debian package lists..."
            elif "building dependency tree" in low:
                pct, status = max(pct, 26), "Resolving package dependencies..."
            elif "the following additional packages" in low or "get:" in low:
                pct, status = max(pct, 38), "Downloading required dependencies..."
            elif "selecting previously unselected" in low or "preparing to unpack" in low:
                pct, status = max(pct, 52), "Unpacking package files..."
            elif "removing " in low and is_remove:
                pct, status = max(pct, 58), "Removing package files..."
            elif "setting up " in low:
                pct, status = max(pct, 74), "Configuring installed package..."
            elif "processing triggers" in low:
                pct, status = max(pct, 84), "Processing system triggers..."
            buf_lines.append(clean)
            now = time.monotonic()
            if (now - last_flush) >= 0.15 or sum(len(x) for x in buf_lines) >= 1024:
                self.send_deb_progress(session_id, pct, TDEB_STAGE_RUNNING, status,
                                       log_chunk="".join(buf_lines), is_remove=is_remove)
                buf_lines.clear()
                last_flush = now
        rc = proc.wait()
        if buf_lines:
            self.send_deb_progress(session_id, pct, TDEB_STAGE_RUNNING, status,
                                   log_chunk="".join(buf_lines), is_remove=is_remove)
        return rc

    def _run_deb_install(self, session_id: int, sess: dict, flags: int, sm_folder_raw: str) -> None:
        with self._deb_lock:
            if self._deb_busy:
                self.send_deb_progress(session_id, 100, TDEB_STAGE_DONE_ERR,
                                       "Another package operation is already running.")
                return
            self._deb_busy = True

        staged_deb = os.path.join(RUN_DIR, "pending-install.deb")
        tmp_stage = f"{staged_deb}.tmp.{os.getpid()}"
        try:
            deb_path = sess["deb_path"]
            pkg_name = sess["pkg_name"]
            is_appliance_pkg = (pkg_name == "win98-virtio-appliance")
            reboot_before = os.path.exists("/var/run/reboot-required")
            want_desk = bool(flags & TDEB_FLAG_DESKTOP)
            want_sm = bool(flags & TDEB_FLAG_STARTMENU)
            sm_folder = deb_sanitize_sm_folder(sm_folder_raw)

            self.send_deb_progress(
                session_id, 6, TDEB_STAGE_RUNNING,
                "Staging package archive...",
                log_chunk=f"=== Installing {pkg_name} ({sess['pkg_ver']}) ===\nSource: {sess['deb_display']}\n",
            )
            try:
                if not os.path.isfile(deb_path):
                    raise OSError(f"File disappeared: {deb_path}")
                if os.path.getsize(deb_path) > (2 * 1024 * 1024 * 1024):
                    raise OSError("Package exceeds 2 GiB safety limit.")
                shutil.copyfile(deb_path, tmp_stage)
                os.chmod(tmp_stage, 0o644)
                os.replace(tmp_stage, staged_deb)
            except OSError as e:
                try:
                    os.unlink(tmp_stage)
                except OSError:
                    pass
                self.send_deb_progress(
                    session_id, 100, TDEB_STAGE_DONE_ERR,
                    f"Could not read .deb file: {e}",
                    log_chunk=f"ERROR: {e}\n",
                )
                return

            rc = self._stream_ctl_cmd(
                session_id,
                ["sudo", "-n", "/usr/local/bin/win98-ctl", "install-staged-deb"],
                is_remove=False,
            )
            if rc != 0:
                self.send_deb_progress(
                    session_id, 100, TDEB_STAGE_DONE_ERR,
                    f"APT installation failed (exit code {rc}).",
                    log_chunk=f"\n=== APT exited with code {rc} ===\n",
                )
                return

            if is_appliance_pkg and os.path.isfile("/usr/local/bin/win98-updater"):
                self.send_deb_progress(
                    session_id, 88, TDEB_STAGE_RUNNING,
                    "Staging updated Windows 98 guest drivers...",
                    log_chunk="\n=== Staging updated Windows 98 SE guest files ===\n",
                )
                try:
                    sp = subprocess.run(
                        ["/usr/local/bin/win98-updater", "stage-guest", "--json", "--c-mount", self.c_mount],
                        capture_output=True, text=True, timeout=30,
                    )
                    sres = json.loads(sp.stdout) if sp.stdout.strip().startswith("{") else {}
                    if sres.get("mounted"):
                        scnt = int(sres.get("staged_count") or 0)
                        smsg = (f"Staged {scnt} updated Win98 guest file(s) -> active after host restart.\n"
                                if scnt > 0 else "Windows 98 guest drivers already up to date.\n")
                        self.send_deb_progress(session_id, 92, TDEB_STAGE_RUNNING,
                                               "Windows 98 guest files staged.", log_chunk=smsg)
                        pending_sync = "/var/cache/win98-appliance/updates/pending-guest-sync.json"
                        if os.path.isfile(pending_sync):
                            try:
                                os.unlink(pending_sync)
                            except OSError:
                                pass
                    else:
                        self.send_deb_progress(
                            session_id, 92, TDEB_STAGE_RUNNING,
                            "Deferred Win98 guest sync to next boot.",
                            log_chunk="Note: C:\\ FUSE mount not active; guest drivers will sync on next boot.\n",
                        )
                except Exception as e:
                    self.send_deb_progress(
                        session_id, 92, TDEB_STAGE_RUNNING,
                        "Deferred Win98 guest sync to next boot.",
                        log_chunk=f"WARN: stage-guest deferred: {e}\n",
                    )

            self.send_deb_progress(
                session_id, 94, TDEB_STAGE_RUNNING,
                "Creating Windows 98 shortcuts and icons...",
                log_chunk="\n=== Syncing Windows 98 icons & shortcuts ===\n",
            )
            desktop_ids = list(dict.fromkeys(list(sess.get("desktop_ids") or []) + self._dpkg_list_desktop_ids(pkg_name)))
            if desktop_ids:
                prefs = deb_load_shortcut_prefs(self.data_dir)
                for did in desktop_ids:
                    prefs[did.lower()] = {
                        "desktop": want_desk,
                        "start_menu": want_sm,
                        "start_menu_folder": sm_folder,
                        "pkg": pkg_name,
                    }
                deb_save_shortcut_prefs(self.data_dir, prefs)

            if os.path.isfile("/usr/local/bin/portal-appsync"):
                sync_rc, sync_out = run_cmd(["/usr/local/bin/portal-appsync", "--force"], timeout=30.0)
                if sync_out:
                    self.send_deb_progress(session_id, 97, TDEB_STAGE_RUNNING,
                                           "Refreshing Windows 98 Shell...", log_chunk=sync_out)
                if sync_rc != 0:
                    self.send_deb_progress(session_id, 97, TDEB_STAGE_RUNNING,
                                           "Shortcut sync returned a warning.",
                                           log_chunk=f"WARN: portal-appsync exited {sync_rc}\n")

            needs_reboot = (
                is_appliance_pkg
                or pkg_name.startswith(("linux-image-", "nvidia-driver", "firmware-"))
                or (not reboot_before and os.path.exists("/var/run/reboot-required"))
            )
            with self._deb_lock:
                self._deb_reboot_allowed_sid = session_id if needs_reboot else 0

            l_slug, l_name = ("", "") if needs_reboot else self._find_launchable_app(desktop_ids, pkg_name)
            self.send_deb_progress(
                session_id, 100, TDEB_STAGE_DONE_OK,
                f"{sess['app_title']} installed — host restart required." if needs_reboot
                else f"{sess['app_title']} installed successfully!",
                log_chunk="Done! Host restart recommended to activate changes.\n" if needs_reboot else "Done!\n",
                can_launch=bool(l_slug) and not needs_reboot,
                is_remove=False,
                launch_slug=l_slug,
                launch_name=l_name or sess["app_title"],
                needs_reboot=needs_reboot,
            )
        finally:
            try:
                if os.path.exists(staged_deb):
                    os.unlink(staged_deb)
            except OSError:
                pass
            with self._deb_lock:
                self._deb_busy = False

    def _run_deb_remove(self, session_id: int, sess: dict) -> None:
        with self._deb_lock:
            if self._deb_busy:
                self.send_deb_progress(session_id, 100, TDEB_STAGE_DONE_ERR,
                                       "Another package operation is already running.", is_remove=True)
                return
            self._deb_busy = True

        staged_pkg = os.path.join(RUN_DIR, "pending-remove.pkg")
        try:
            pkg_name = sess["pkg_name"]
            if not DEB_PKG_NAME_RE.match(pkg_name) or deb_is_protected_pkg(pkg_name):
                self.send_deb_progress(
                    session_id, 100, TDEB_STAGE_DONE_ERR,
                    f"Cannot remove protected core package '{pkg_name}'.",
                    log_chunk=f"ERROR: '{pkg_name}' is a protected core appliance/OS package.\n",
                    is_remove=True,
                )
                return

            owned_ids = list(dict.fromkeys(self._dpkg_list_desktop_ids(pkg_name) + list(sess.get("desktop_ids") or [])))
            self.send_deb_progress(
                session_id, 8, TDEB_STAGE_RUNNING,
                f"Removing {pkg_name}...",
                log_chunk=f"=== Removing Debian package {pkg_name} ===\n",
                is_remove=True,
            )
            tmp_stage = f"{staged_pkg}.tmp.{os.getpid()}"
            with open(tmp_stage, "w", encoding="utf-8") as f:
                f.write(pkg_name + "\n")
            os.chmod(tmp_stage, 0o644)
            os.replace(tmp_stage, staged_pkg)

            rc = self._stream_ctl_cmd(
                session_id,
                ["sudo", "-n", "/usr/local/bin/win98-ctl", "remove-staged-pkg"],
                is_remove=True,
            )
            if rc != 0:
                self.send_deb_progress(
                    session_id, 100, TDEB_STAGE_DONE_ERR,
                    f"APT removal failed (exit code {rc}).",
                    log_chunk=f"\n=== APT exited with code {rc} ===\n",
                    is_remove=True,
                )
                return

            self.send_deb_progress(
                session_id, 90, TDEB_STAGE_RUNNING,
                "Cleaning up Windows 98 shortcuts...",
                log_chunk="\n=== Removing Windows 98 icons & shortcuts ===\n",
                is_remove=True,
            )
            prefs = deb_load_shortcut_prefs(self.data_dir)
            changed_prefs = False
            for did in owned_ids:
                if prefs.pop(did.lower(), None) is not None:
                    changed_prefs = True
            for k in [k for k, v in prefs.items() if str(v.get("pkg", "")).lower() == pkg_name.lower()]:
                prefs.pop(k, None)
                changed_prefs = True
            if changed_prefs:
                deb_save_shortcut_prefs(self.data_dir, prefs)

            if os.path.isfile("/usr/local/bin/portal-appsync"):
                _, sync_out = run_cmd(["/usr/local/bin/portal-appsync", "--force"], timeout=30.0)
                if sync_out:
                    self.send_deb_progress(session_id, 96, TDEB_STAGE_RUNNING,
                                           "Refreshing Windows 98 Shell...", log_chunk=sync_out, is_remove=True)

            self.send_deb_progress(
                session_id, 100, TDEB_STAGE_DONE_OK,
                f"{sess['app_title']} removed cleanly!",
                log_chunk="Done!\n",
                is_remove=True,
            )
        finally:
            try:
                if os.path.exists(staged_pkg):
                    os.unlink(staged_pkg)
            except OSError:
                pass
            with self._deb_lock:
                self._deb_busy = False

    def _run_deb_launch(self, launch_slug: str) -> None:
        slug = (launch_slug or "").strip().lower()
        if not slug:
            return
        for ip in (os.path.join(RUN_DIR, "apps-index.json"),
                   os.path.join(self.data_dir, ".config", "win98-portal", "apps-index.json")):
            if not os.path.isfile(ip):
                continue
            try:
                doc = json.load(open(ip, "r", encoding="utf-8"))
                for a in doc.get("apps", []):
                    if str(a.get("slug", "")).lower() == slug or str(a.get("id", "")).lower() == slug:
                        papp = str(a.get("portal_app", "")).strip()
                        if papp:
                            send_unix_cmd(BRIDGE_SOCK, f"LAUNCH_PORTAL {papp}\t\n", timeout=3.0)
                            return
            except Exception:
                pass

    # -------------------------------------------------------------------------
    # Incoming Messages from Win98 tray98.exe
    # -------------------------------------------------------------------------
    def handle_guest_msg(self, mtype: int, payload: bytes) -> None:
        if mtype == TMSG_HELLO:
            ver = 1
            if len(payload) >= 4:
                ver = struct.unpack("<I", payload[:4])[0]
            with self.conn_lock:
                self.client_proto_ver = ver
            sys.stderr.write(f"[portal-trayd] Win98 tray98.exe connected (proto v{ver})!\n")
            sys.stderr.flush()
            self.resend_all_icons()
            if ver >= 5:
                def _sync_if_ntp():
                    if self._host_ntp_synced():
                        self.send_time_sync(ntp_synced=True)
                threading.Thread(target=_sync_if_ntp, daemon=True).start()
            if ver >= 6:
                self._last_guest_power_inhibit = None
                threading.Thread(target=self.sync_power_all, args=(True, False), daemon=True).start()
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
            with self.notif_lock:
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
        elif mtype == TMSG_DEB_REQ and len(payload) >= 104:
            sid, op, flags, _, sm_raw, l_raw = struct.unpack(DEB_REQ_FMT, payload[:104])
            sm_folder = sm_raw.split(b"\x00", 1)[0].decode("cp1252", errors="replace").strip()
            l_slug = l_raw.split(b"\x00", 1)[0].decode("cp1252", errors="replace").strip()
            if op == TDEB_OP_LAUNCH:
                threading.Thread(target=self._run_deb_launch, args=(l_slug,), daemon=True).start()
            elif op == TDEB_OP_REBOOT:
                with self._deb_lock:
                    allowed = (sid != 0 and sid == self._deb_reboot_allowed_sid)
                    if allowed:
                        self._deb_reboot_allowed_sid = 0
                if allowed:
                    flag_path = os.path.join(RUN_DIR, "pending-host-reboot")
                    tmp_flag = f"{flag_path}.tmp.{os.getpid()}"
                    try:
                        with open(tmp_flag, "w", encoding="ascii") as ff:
                            ff.write(f"{int(time.time())}\n")
                            ff.flush()
                            os.fsync(ff.fileno())
                        os.chmod(tmp_flag, 0o644)
                        os.replace(tmp_flag, flag_path)
                        sys.stderr.write(
                            f"[portal-trayd] Armed {flag_path} for session #{sid}; instructing Win98 clean shutdown\n"
                        )
                        sys.stderr.flush()
                        self.send_deb_progress(
                            sid, 100, TDEB_STAGE_REBOOTING,
                            "Shutting down Windows 98 SE cleanly to restart host...",
                            needs_reboot=True,
                        )
                    except OSError as e:
                        sys.stderr.write(f"[portal-trayd] Failed to arm pending-host-reboot: {e}\n")
                        sys.stderr.flush()
                        self.send_deb_progress(
                            sid, 100, TDEB_STAGE_DONE_ERR,
                            f"Could not arm host restart: {e}",
                        )
            elif op == TDEB_OP_CANCEL:
                with self._deb_lock:
                    self._deb_sessions.pop(sid, None)
            elif op in (TDEB_OP_INSTALL, TDEB_OP_REMOVE):
                with self._deb_lock:
                    sess = self._deb_sessions.get(sid)
                if not sess:
                    self.send_deb_progress(sid, 100, TDEB_STAGE_DONE_ERR,
                                           "Setup session expired; double-click the .deb again.",
                                           is_remove=(op == TDEB_OP_REMOVE))
                elif op == TDEB_OP_INSTALL:
                    threading.Thread(target=self._run_deb_install, args=(sid, sess, flags, sm_folder), daemon=True).start()
                else:
                    threading.Thread(target=self._run_deb_remove, args=(sid, sess), daemon=True).start()
        elif mtype == TMSG_MEDIA_REQ and len(payload) >= 332:
            op, flags, _, param, arg_b, path_b = struct.unpack(MEDIA_REQ_FMT, payload[:332])
            arg_s = arg_b.split(b"\x00", 1)[0].decode("cp1252", errors="replace").strip()
            path_s = path_b.split(b"\x00", 1)[0].decode("cp1252", errors="replace").strip()
            user_s = pass_s = dom_s = ""
            if len(payload) >= 492:
                ub, pb, db = struct.unpack(MEDIA_REQ_AUTH_FMT, payload[332:492])
                user_s = ub.split(b"\x00", 1)[0].decode("cp1252", errors="replace").strip()
                pass_s = pb.split(b"\x00", 1)[0].decode("cp1252", errors="replace")
                dom_s = db.split(b"\x00", 1)[0].decode("cp1252", errors="replace").strip()
            def _do_media():
                if op == TMEDIA_REFRESH:
                    self.send_media_state()
                    return
                ok, msg = self.media.handle_req(op, flags, param, arg_s, path_s, user_s, pass_s, dom_s)
                self.send_action_result(ok, TRES_MEDIA, msg)
                self.send_media_state()
            threading.Thread(target=_do_media, daemon=True).start()
        elif mtype == TMSG_TIME_SET and len(payload) >= 8:
            yr, mo, dy, hr, mn, sc, _fl = struct.unpack(TIME_MSG_FMT, payload[:8])
            threading.Thread(
                target=self._handle_guest_time_set,
                args=(yr, mo, dy, hr, mn, sc),
                daemon=True,
            ).start()
        elif mtype == TMSG_POWER_SYNC and len(payload) >= 12:
            mon_sec, ss_sec, flags, _p0, _p1 = struct.unpack(POWER_SYNC_FMT, payload[:12])
            def _do_pwr_sync():
                info = self.power.update_guest_sync(mon_sec, ss_sec, flags)
                if info["ss_changed"] and self.dbus_conn:
                    try:
                        args = gv_tuple([GLIB.g_variant_new_boolean(1 if info["ss_running"] else 0)])
                        for p in (b"/org/freedesktop/ScreenSaver", b"/ScreenSaver"):
                            GIO.g_dbus_connection_emit_signal(
                                self.dbus_conn, None, p,
                                b"org.freedesktop.ScreenSaver", b"ActiveChanged", args, None
                            )
                    except Exception:
                        pass
                if info["force_off"]:
                    self.power.force_monitor_off(respect_inhibit=True)
                elif info["force_on"]:
                    self.power.force_monitor_on()
                self.sync_power_all()
            threading.Thread(target=_do_pwr_sync, daemon=True).start()
        elif mtype == TMSG_FILE_PICK_RES and len(payload) >= 12:
            rid, status, _, pcnt, dlen = struct.unpack(FILE_PICK_RES_FMT, payload[:12])
            raw_paths = payload[12:12 + min(dlen, len(payload) - 12)]
            win_paths = [
                p.decode("cp1252", errors="replace").strip()
                for p in raw_paths.split(b"\x00")
                if p
            ][:pcnt]
            host_paths: list[str] = []
            for wp in win_paths:
                hp = self.media.resolve_win98_path(wp)
                if hp:
                    host_paths.append(hp)
            with self.fp_lock:
                waiter = self.fp_waiters.get(rid)
            if waiter:
                ev, res_box = waiter
                res_box["status"] = status if (status != TFILE_RES_OK or host_paths) else TFILE_RES_ERR
                res_box["paths"] = host_paths
                ev.set()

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

    @staticmethod
    def _configure_client_socket(cli: socket.socket) -> None:
        cli.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        cli.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
        for opt_name, val in (("TCP_KEEPIDLE", 10), ("TCP_KEEPINTVL", 5), ("TCP_KEEPCNT", 3)):
            opt = getattr(socket, opt_name, None)
            if opt is not None:
                try:
                    cli.setsockopt(socket.IPPROTO_TCP, opt, val)
                except OSError:
                    pass
        # Bound blocking sendall() to 3s without waking up blocking recv()!
        try:
            cli.setsockopt(socket.SOL_SOCKET, socket.SO_SNDTIMEO, struct.pack("ll", 3, 0))
        except OSError:
            pass

    def _client_reader_loop(self, cli: socket.socket, gen: int) -> None:
        try:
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
            try:
                cli.close()
            except OSError:
                pass
            with self.conn_lock:
                if self._conn_gen == gen and self.client_sock is cli:
                    self.client_sock = None
            with self.fp_lock:
                for ev, res_box in list(self.fp_waiters.values()):
                    res_box.setdefault("status", TFILE_RES_ERR)
                    res_box.setdefault("paths", [])
                    ev.set()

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
                self._configure_client_socket(cli)
                old_sock = None
                with self.conn_lock:
                    old_sock = self.client_sock
                    self._conn_gen += 1
                    gen = self._conn_gen
                    self.client_sock = cli
                    self.client_proto_ver = 1
                if old_sock is not None:
                    try:
                        old_sock.shutdown(socket.SHUT_RDWR)
                    except OSError:
                        pass
                    try:
                        old_sock.close()
                    except OSError:
                        pass
                threading.Thread(target=self._client_reader_loop, args=(cli, gen), daemon=True).start()
            except OSError:
                time.sleep(0.1)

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
            with self.notif_lock:
                self.notif_open_paths[nid] = "L:\\Pictures\\Screenshots"
                if len(self.notif_open_paths) > 32:
                    self.notif_open_paths.pop(next(iter(self.notif_open_paths)))

    @staticmethod
    def _peer_allowed(conn: socket.socket) -> bool:
        """Verify Unix socket peer UID matches service user or root via SO_PEERCRED."""
        so_peercred = getattr(socket, "SO_PEERCRED", 17)
        try:
            cred = conn.getsockopt(socket.SOL_SOCKET, so_peercred, struct.calcsize("3i"))
            _pid, uid, _gid = struct.unpack("3i", cred)
            return uid in (os.getuid(), 0)
        except OSError:
            return False

    @staticmethod
    def build_win32_filter_blob(filters: list) -> bytes:
        """Convert [(label, '*.png;*.jpg'), ...] into Win32 double-NUL CP1252 filter bytes."""
        chunks: list[bytes] = []
        has_all = False
        if isinstance(filters, list):
            for item in filters:
                if not isinstance(item, (list, tuple)) or len(item) < 2:
                    continue
                lbl = str(item[0] or "").replace("\x00", "").strip()[:80]
                pat = str(item[1] or "").replace("\x00", "").strip()[:240]
                if not pat:
                    continue
                if not lbl:
                    lbl = f"Files ({pat})"
                if pat in ("*.*", "*"):
                    pat = "*.*"
                    has_all = True
                entry = lbl.encode("cp1252", errors="replace") + b"\x00" + pat.encode("cp1252", errors="replace") + b"\x00"
                if sum(len(c) for c in chunks) + len(entry) + 32 > TFILE_MAX_FILTER_BYTES:
                    break
                chunks.append(entry)
        if not has_all:
            chunks.append(b"All Files (*.*)\x00*.*\x00")
        chunks.append(b"\x00")
        blob = b"".join(chunks)
        if len(blob) > TFILE_MAX_FILTER_BYTES:
            blob = b"All Files (*.*)\x00*.*\x00\x00"
        return blob

    def request_win98_file_pick(
        self,
        op: int,
        title: str,
        init_dir_host: str,
        init_name: str,
        filters: list,
        multiple: bool = False,
        overwrite: bool = True,
        peer_sock: socket.socket | None = None,
        timeout: float = 900.0,
    ) -> tuple[int, list[str]]:
        with self.conn_lock:
            if not self.client_sock or self.client_proto_ver < 8:
                return TFILE_RES_ERR, []

        win_dir = self.media.host_path_to_win98(init_dir_host)
        fblob = self.build_win32_filter_blob(filters)
        flags = 0
        if multiple and op == TFILE_OP_OPEN:
            flags |= TFILE_FLAG_MULTIPLE
        if overwrite and op == TFILE_OP_SAVE:
            flags |= TFILE_FLAG_OVERWRITE

        ev = threading.Event()
        res_box: dict = {}
        with self.fp_lock:
            rid = self.fp_seq
            self.fp_seq = (self.fp_seq + 1) & 0xFFFFFFFF
            if self.fp_seq == 0:
                self.fp_seq = 1
            self.fp_waiters[rid] = (ev, res_box)

        try:
            pkt = struct.pack(
                FILE_PICK_REQ_FMT,
                rid,
                int(op) & 0xFF,
                flags & 0xFF,
                len(fblob),
                cp1252_fixed(title or "", 96),
                cp1252_fixed(win_dir or "L:\\", 260),
                cp1252_fixed(init_name or "", 128),
            ) + fblob
            self.send_msg(TMSG_FILE_PICK_REQ, pkt)

            deadline = time.monotonic() + timeout
            while not ev.is_set():
                if time.monotonic() >= deadline:
                    self.send_msg(TMSG_FILE_PICK_CANCEL, struct.pack(FILE_PICK_CANCEL_FMT, rid))
                    return TFILE_RES_CANCEL, []
                if peer_sock is not None:
                    try:
                        rlist, _, _ = select.select([peer_sock], [], [], 0.2)
                        if rlist:
                            peek = peer_sock.recv(64)
                            if not peek or b"CANCEL" in peek.upper():
                                self.send_msg(TMSG_FILE_PICK_CANCEL, struct.pack(FILE_PICK_CANCEL_FMT, rid))
                                return TFILE_RES_CANCEL, []
                    except OSError:
                        self.send_msg(TMSG_FILE_PICK_CANCEL, struct.pack(FILE_PICK_CANCEL_FMT, rid))
                        return TFILE_RES_CANCEL, []
                else:
                    ev.wait(0.2)
            return int(res_box.get("status", TFILE_RES_ERR)), list(res_box.get("paths") or [])
        finally:
            with self.fp_lock:
                self.fp_waiters.pop(rid, None)

    def _handle_ctrl_file_pick(self, sock: socket.socket, raw_json: str) -> None:
        try:
            try:
                req = json.loads(raw_json)
            except Exception:
                sock.sendall(json.dumps({"status": TFILE_RES_ERR, "paths": [], "error": "bad_json"}).encode() + b"\n")
                return
            op_s = str(req.get("op", "open")).strip().lower()
            op = TFILE_OP_SAVE if op_s == "save" else (TFILE_OP_DIR if op_s == "dir" else TFILE_OP_OPEN)
            status, paths = self.request_win98_file_pick(
                op=op,
                title=str(req.get("title") or ""),
                init_dir_host=str(req.get("init_dir") or ""),
                init_name=str(req.get("init_name") or ""),
                filters=req.get("filters") if isinstance(req.get("filters"), list) else [],
                multiple=bool(req.get("multiple", False)),
                overwrite=bool(req.get("overwrite", True)),
                peer_sock=sock,
            )
            try:
                sock.sendall((json.dumps({"status": status, "paths": paths}) + "\n").encode("utf-8"))
            except OSError:
                pass
        finally:
            try:
                sock.close()
            except OSError:
                pass

    def ctrl_sock_loop(self) -> None:
        try:
            os.unlink(CTRL_SOCK)
        except OSError:
            pass
        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        srv.bind(CTRL_SOCK)
        os.chmod(CTRL_SOCK, 0o660)
        srv.listen(8)
        while True:
            try:
                c, _ = srv.accept()
                handed_off = False
                try:
                    c.settimeout(2.0)
                    if not self._peer_allowed(c):
                        c.sendall(b"ERR forbidden\n")
                        continue
                    raw = bytearray()
                    while len(raw) < 16384:
                        chunk = c.recv(4096)
                        if not chunk:
                            break
                        raw += chunk
                        if b"\n" in raw:
                            break
                    line = bytes(raw).split(b"\n", 1)[0].decode("utf-8", errors="replace").strip()
                    if line.startswith("FILE_PICK "):
                        c.settimeout(None)
                        threading.Thread(
                            target=self._handle_ctrl_file_pick,
                            args=(c, line[10:].strip()),
                            daemon=True,
                        ).start()
                        handed_off = True
                        continue
                    if line == "STATUS":
                        with self.conn_lock:
                            conn = 1 if self.client_sock else 0
                        with self.icons_lock:
                            icnt = len(self.icons)
                        with self.sni_lock:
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
                    elif line == "OPEN_MEDIA":
                        self.send_media_state()
                        self.send_open_dialog(TDLG_MEDIA)
                        c.sendall(b"OK\n")
                    elif line.startswith("MOUNT_ISO "):
                        iso_raw = line[10:].strip()
                        iso_p = self.media.resolve_win98_path(iso_raw)
                        if iso_p and os.path.isfile(iso_p):
                            threading.Thread(
                                target=self._mount_iso_explorer_worker,
                                args=(iso_p,),
                                daemon=True,
                            ).start()
                            c.sendall(b"OK\n")
                        else:
                            c.sendall(b"ERR not_found\n")
                    elif line.startswith("MEDIA_KEY "):
                        act = line[10:].strip().lower()
                        if act in ("vol_up", "vol_down", "mute", "mic_mute", "play", "pause", "stop", "next", "prev"):
                            threading.Thread(target=self.handle_media_key, args=(act,), daemon=True).start()
                            c.sendall(b"OK\n")
                        else:
                            c.sendall(b"ERR bad_key\n")
                    elif line == "SHUTDOWN":
                        with self.conn_lock:
                            has_cli = bool(self.client_sock)
                        if has_cli:
                            self.send_msg(TMSG_GUEST_SHUTDOWN, b"")
                            c.sendall(b"OK\n")
                        else:
                            c.sendall(b"ERR no_client\n")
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
                    elif line == "POWER_STATUS":
                        c.sendall((json.dumps(self.power.get_status()) + "\n").encode("utf-8"))
                    elif line == "POWER_INHIBIT_TOGGLE":
                        now_on = self.power.toggle_manual_inhibit()
                        self.sync_power_all(force_guest=True)
                        c.sendall((f"OK manual_inhibit={int(now_on)}\n").encode("utf-8"))
                    elif line == "POWER_MONITOR_OFF":
                        ok = self.power.force_monitor_off(respect_inhibit=False)
                        c.sendall(b"OK\n" if ok else b"ERR xset_failed\n")
                    elif line == "POWER_MONITOR_ON":
                        ok = self.power.force_monitor_on()
                        c.sendall(b"OK\n" if ok else b"ERR xset_failed\n")
                    elif line.startswith("DEB_OPEN "):
                        parts = line[9:].split("\t", 1)
                        raw_p = parts[0].strip()
                        opath = parts[1].strip() if len(parts) > 1 else raw_p
                        rpath = os.path.realpath(raw_p) if raw_p else ""
                        valid_deb = False
                        if rpath and rpath.lower().endswith(".deb") and os.path.isfile(rpath):
                            try:
                                with open(rpath, "rb") as df:
                                    valid_deb = (df.read(8) == b"!<arch>\n")
                            except OSError:
                                valid_deb = False
                        with self.conn_lock:
                            has_cli = bool(self.client_sock)
                            pver = self.client_proto_ver
                        with self._deb_lock:
                            busy = self._deb_busy
                        if not has_cli:
                            c.sendall(b"ERR no_client\n")
                        elif pver < 4:
                            c.sendall(b"ERR old_tray\n")
                        elif busy:
                            self.send_notify("Package Setup", "Setup Wizard Busy",
                                             "Wait for the current package installation to finish.",
                                             bgra32=self.renderer.render_svg(SVG_DEB_PKG, 32))
                            c.sendall(b"ERR busy\n")
                        elif not valid_deb:
                            c.sendall(b"ERR invalid_deb\n")
                        else:
                            threading.Thread(
                                target=self._open_deb_wizard_worker,
                                args=(rpath, opath),
                                daemon=True,
                            ).start()
                            c.sendall(b"OK\n")
                    else:
                        c.sendall(b"ERR unknown\n")
                finally:
                    if not handed_off:
                        try:
                            c.close()
                        except OSError:
                            pass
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
        ss_node = GIO.g_dbus_node_info_new_for_xml(SCREENSAVER_XML, None)
        ss_iface = GIO.g_dbus_node_info_lookup_interface(ss_node, b"org.freedesktop.ScreenSaver")
        pm_node = GIO.g_dbus_node_info_new_for_xml(POWERMGMT_INHIBIT_XML, None)
        pm_iface = GIO.g_dbus_node_info_lookup_interface(pm_node, b"org.freedesktop.PowerManagement.Inhibit")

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
                with self.sni_lock:
                    items_list = [f"{v['bus']}{v['path']}" for v in self.sni_items.values()]
                return gv_strv(items_list)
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

        @METHOD_CB
        def on_screensaver_method(conn, sender, obj_path, iface_name, method_name, params, invocation, ud):
            m = method_name.decode("utf-8", errors="ignore") if method_name else ""
            snd = sender.decode("utf-8", errors="ignore") if sender else ""
            if m in ("Inhibit", "Throttle"):
                v0 = GLIB.g_variant_get_child_value(params, 0)
                v1 = GLIB.g_variant_get_child_value(params, 1)
                app = gv_str(v0)
                reason = gv_str(v1)
                GLIB.g_variant_unref(v0); GLIB.g_variant_unref(v1)
                cookie = self.power.add_inhibit(snd, app, reason, iface=m)
                sys.stderr.write(f"[portal-trayd] ScreenSaver.{m} #{cookie} ({app}: {reason})\n")
                sys.stderr.flush()
                threading.Thread(target=self.sync_power_all, daemon=True).start()
                GIO.g_dbus_method_invocation_return_value(
                    invocation, gv_tuple([GLIB.g_variant_new_uint32(cookie)])
                )
                return
            if m in ("UnInhibit", "UnThrottle"):
                v0 = GLIB.g_variant_get_child_value(params, 0)
                cookie = GLIB.g_variant_get_uint32(v0)
                GLIB.g_variant_unref(v0)
                if self.power.remove_inhibit(cookie, sender=snd):
                    sys.stderr.write(f"[portal-trayd] ScreenSaver.{m} #{cookie}\n")
                    sys.stderr.flush()
                    threading.Thread(target=self.sync_power_all, daemon=True).start()
                GIO.g_dbus_method_invocation_return_value(invocation, None)
                return
            if m == "SimulateUserActivity":
                def _do_sim():
                    self.power.simulate_activity()
                    self.sync_power_all(force_wake=True)
                threading.Thread(target=_do_sim, daemon=True).start()
                GIO.g_dbus_method_invocation_return_value(invocation, None)
                return
            if m == "GetActive":
                GIO.g_dbus_method_invocation_return_value(
                    invocation, gv_tuple([GLIB.g_variant_new_boolean(1 if self.power.get_active() else 0)])
                )
                return
            if m == "GetActiveTime":
                GIO.g_dbus_method_invocation_return_value(
                    invocation, gv_tuple([GLIB.g_variant_new_uint32(self.power.get_active_time())])
                )
                return
            if m == "GetSessionIdleTime":
                GIO.g_dbus_method_invocation_return_value(
                    invocation, gv_tuple([GLIB.g_variant_new_uint32(0)])
                )
                return
            if m == "SetActive":
                GIO.g_dbus_method_invocation_return_value(
                    invocation, gv_tuple([GLIB.g_variant_new_boolean(0)])
                )
                return
            GIO.g_dbus_method_invocation_return_value(invocation, None)

        @METHOD_CB
        def on_powermgmt_method(conn, sender, obj_path, iface_name, method_name, params, invocation, ud):
            m = method_name.decode("utf-8", errors="ignore") if method_name else ""
            snd = sender.decode("utf-8", errors="ignore") if sender else ""
            if m == "Inhibit":
                v0 = GLIB.g_variant_get_child_value(params, 0)
                v1 = GLIB.g_variant_get_child_value(params, 1)
                app = gv_str(v0)
                reason = gv_str(v1)
                GLIB.g_variant_unref(v0); GLIB.g_variant_unref(v1)
                cookie = self.power.add_inhibit(snd, app, reason, iface="PowerManagement")
                sys.stderr.write(f"[portal-trayd] PowerManagement.Inhibit #{cookie} ({app}: {reason})\n")
                sys.stderr.flush()
                threading.Thread(target=self.sync_power_all, daemon=True).start()
                GIO.g_dbus_method_invocation_return_value(
                    invocation, gv_tuple([GLIB.g_variant_new_uint32(cookie)])
                )
                return
            if m == "UnInhibit":
                v0 = GLIB.g_variant_get_child_value(params, 0)
                cookie = GLIB.g_variant_get_uint32(v0)
                GLIB.g_variant_unref(v0)
                if self.power.remove_inhibit(cookie, sender=snd):
                    sys.stderr.write(f"[portal-trayd] PowerManagement.UnInhibit #{cookie}\n")
                    sys.stderr.flush()
                    threading.Thread(target=self.sync_power_all, daemon=True).start()
                GIO.g_dbus_method_invocation_return_value(invocation, None)
                return
            if m == "HasInhibit":
                GIO.g_dbus_method_invocation_return_value(
                    invocation, gv_tuple([GLIB.g_variant_new_boolean(1 if self.power.is_inhibited() else 0)])
                )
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
                if self.power.release_sender(name) > 0:
                    sys.stderr.write(f"[portal-trayd] Released screen inhibit(s) for vanished client {name}\n")
                    sys.stderr.flush()
                    threading.Thread(target=self.sync_power_all, daemon=True).start()

        @SIG_CB
        def on_sni_item_changed(conn, sender, obj_path, iface_name, sig_name, params, ud):
            snd = sender.decode("utf-8", errors="ignore") if sender else ""
            pth = obj_path.decode("utf-8", errors="ignore") if obj_path else ""
            with self.sni_lock:
                snap = [(k, v["bus"], v["sender"], v["path"]) for k, v in self.sni_items.items()]
            for k, bus, sdr, p in snap:
                if (bus == snd or sdr == snd) and (not pth or p == pth):
                    threading.Thread(target=self.refresh_sni_item, args=(k,), daemon=True).start()

        self._sni_vt = GDBusInterfaceVTable(on_sni_method, on_sni_prop, on_set_prop_noop)
        self._notif_vt = GDBusInterfaceVTable(on_notif_method, GET_PROP_CB(0), SET_PROP_CB(0))
        self._ss_vt = GDBusInterfaceVTable(on_screensaver_method, GET_PROP_CB(0), SET_PROP_CB(0))
        self._pm_vt = GDBusInterfaceVTable(on_powermgmt_method, GET_PROP_CB(0), SET_PROP_CB(0))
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
            GIO.g_dbus_connection_register_object(
                conn, b"/org/freedesktop/ScreenSaver", ss_iface, ctypes.byref(self._ss_vt), None, None, None
            )
            GIO.g_dbus_connection_register_object(
                conn, b"/ScreenSaver", ss_iface, ctypes.byref(self._ss_vt), None, None, None
            )
            GIO.g_dbus_connection_register_object(
                conn, b"/org/freedesktop/PowerManagement/Inhibit", pm_iface, ctypes.byref(self._pm_vt), None, None, None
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

        # Own StatusNotifierWatcher, StatusNotifierHost, Notifications, ScreenSaver & PowerManagement!
        GIO.g_bus_own_name(2, b"org.kde.StatusNotifierWatcher", 0, self._cb_bus, self._cb_acq, self._cb_lost, None, None)
        GIO.g_bus_own_name(2, b"org.kde.StatusNotifierHost-1", 0, self._cb_noop, self._cb_acq, self._cb_lost, None, None)
        GIO.g_bus_own_name(2, b"org.freedesktop.Notifications", 0, self._cb_noop, self._cb_acq, self._cb_lost, None, None)
        GIO.g_bus_own_name(2, b"org.freedesktop.ScreenSaver", 0, self._cb_noop, self._cb_acq, self._cb_lost, None, None)
        GIO.g_bus_own_name(2, b"org.freedesktop.PowerManagement", 0, self._cb_noop, self._cb_acq, self._cb_lost, None, None)
        GIO.g_bus_own_name(2, b"org.freedesktop.PowerManagement.Inhibit", 0, self._cb_noop, self._cb_acq, self._cb_lost, None, None)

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
