#!/usr/bin/env python3
r"""
/usr/local/bin/portal-appsync - Linux App Auto-Discovery, Win98 .ICO Converter
                                & Start Menu / Desktop Launcher Sync (#8)

Watches /usr/share/applications/*.desktop & ~/.local/share/applications/*.desktop,
rasterizes SVG/PNG icons via librsvg-2 + libcairo into crisp Win98-native 16x16 &
32x32 .ICO files (24-bit BGR XOR + 1-bit WORD-aligned AND mask), generates valid
Windows 98 SE .LNK Shell Links, upgrades built-in Desktop launchers with crisp
custom icons, organizes apps into:
    C:\WINDOWS\Start Menu\Programs\Linux Apps\<Category>\
and reconciles automatically on boot, golden-image rollback, or live app install/
removal via /mnt/win98/C (win98-fuse) + /run/win98-appliance/win98-bridge.sock!
"""
import configparser
import ctypes
import glob
import hashlib
import json
import os
import re
import shlex
import socket
import struct
import sys
import time
import uuid

WIN98_C = os.environ.get("WIN98_C_MOUNT", "/mnt/win98/C")
WIN98_HOME = os.environ.get("WIN98_DATA_DIR") or os.path.expanduser("~") or "/var/lib/win98"
RUN_DIR = "/run/win98-appliance"
RUN_WRAPPERS_DIR = os.path.join(RUN_DIR, "run")
BRIDGE_SOCK = os.path.join(RUN_DIR, "win98-bridge.sock")
HOST_SHIM_TEMPLATE = "/usr/local/share/win98-appliance/portal_open.exe"
HOST_PORTAL_CFG_DIR = os.path.join(WIN98_HOME, ".config", "win98-portal")
HOST_ASSOC_BACKUP = os.path.join(HOST_PORTAL_CFG_DIR, "linux-assocs.json")
HOST_SHORTCUT_PREFS = os.path.join(HOST_PORTAL_CFG_DIR, "shortcut-prefs.json")
APPS_INDEX_RUN = os.path.join(RUN_DIR, "apps-index.json")
APPS_INDEX_CFG = os.path.join(HOST_PORTAL_CFG_DIR, "apps-index.json")

DESKTOP_DIRS = [
    "/usr/share/applications",
    "/usr/local/share/applications",
    os.path.join(WIN98_HOME, ".local", "share", "applications"),
]

# Host infrastructure entries we never expose inside Win98
BLACKLIST_IDS = {
    "openbox",
    "org.freedesktop.xwayland",
    "qemu",
    "portal-open",
    "debian-uxterm",
    "python3.13",
    "python3.12",
    "python3.11",
    "vim",
    "nvim",
    "htop",
    "btop",
}

# Built-in crisp SVG icons (for apps without vector icons & Win98 core launchers)
BUILTIN_SVGS = {
    "terminal": """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
      <rect x="4" y="8" width="56" height="48" rx="6" fill="#161b22" stroke="#58a6ff" stroke-width="3.5"/>
      <rect x="4" y="8" width="56" height="12" rx="5" fill="#21262d"/>
      <circle cx="13" cy="14" r="2.5" fill="#ff5f56"/>
      <circle cx="22" cy="14" r="2.5" fill="#ffbd2e"/>
      <circle cx="31" cy="14" r="2.5" fill="#27c93f"/>
      <polyline points="14,31 25,38 14,45" fill="none" stroke="#3fb950" stroke-width="4.5" stroke-linecap="round" stroke-linejoin="round"/>
      <line x1="30" y1="45" x2="48" y2="45" stroke="#e6edf3" stroke-width="4.5" stroke-linecap="round"/>
    </svg>""",
    "linux-drive": """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
      <path d="M6 16 C6 13 8 11 11 11 L26 11 L31 17 L53 17 C56 17 58 19 58 22 L58 50 C58 53 56 55 53 55 L11 55 C8 55 6 53 6 50 Z" fill="#e6a73c" stroke="#8a5a0b" stroke-width="2.5"/>
      <rect x="8" y="21" width="48" height="31" rx="3" fill="#f7c95c"/>
      <rect x="19" y="26" width="26" height="21" rx="4" fill="#1f6feb" stroke="#ffffff" stroke-width="2"/>
      <text x="32" y="42" font-family="DejaVu Sans,sans-serif" font-size="16" font-weight="bold" fill="#ffffff" text-anchor="middle">L:</text>
    </svg>""",
    "virgl3d": """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
      <polygon points="32,6 56,19 32,32 8,19" fill="#58d5ff" stroke="#0d3b66" stroke-width="2.5" stroke-linejoin="round"/>
      <polygon points="8,19 32,32 32,58 8,45" fill="#1f7ae0" stroke="#0d3b66" stroke-width="2.5" stroke-linejoin="round"/>
      <polygon points="56,19 32,32 32,58 56,45" fill="#7c3aed" stroke="#0d3b66" stroke-width="2.5" stroke-linejoin="round"/>
      <polygon points="32,12 48,20 32,28 16,20" fill="#b8f2ff" opacity="0.7"/>
    </svg>""",
    "generic-app": """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
      <rect x="6" y="6" width="52" height="52" rx="10" fill="#2563eb" stroke="#1e3a8a" stroke-width="3"/>
      <circle cx="32" cy="32" r="15" fill="#ffffff" opacity="0.9"/>
      <polygon points="27,23 43,32 27,41" fill="#2563eb"/>
    </svg>""",
    "deb-package": """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
      <polygon points="32,5 56,16 32,27 8,16" fill="#f2c97d" stroke="#5c3d0e" stroke-width="2.5" stroke-linejoin="round"/>
      <polygon points="8,16 32,27 32,57 8,46" fill="#d9a452" stroke="#5c3d0e" stroke-width="2.5" stroke-linejoin="round"/>
      <polygon points="56,16 32,27 32,57 56,46" fill="#b88032" stroke="#5c3d0e" stroke-width="2.5" stroke-linejoin="round"/>
      <line x1="20" y1="10.5" x2="44" y2="21.5" stroke="#fff3d6" stroke-width="3.5" stroke-linecap="round"/>
      <circle cx="45" cy="43" r="14" fill="#c70039" stroke="#ffffff" stroke-width="2.5"/>
      <path d="M45 34 C50 34 53 38 52 43 C51 47 47 50 43 49 C40 48 39 45 40 42 C41 40 44 39 46 41 C47 42 47 44 45 45" fill="none" stroke="#ffffff" stroke-width="2.6" stroke-linecap="round"/>
    </svg>""",
    "iso-disc": """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
      <circle cx="32" cy="32" r="27" fill="#d8e2ee" stroke="#2c3e50" stroke-width="2.6"/>
      <path d="M32 5 A27 27 0 0 1 56 19 L32 32 Z" fill="#7dd3fc" opacity="0.72"/>
      <path d="M56 19 A27 27 0 0 1 52 50 L32 32 Z" fill="#c4b5fd" opacity="0.58"/>
      <path d="M32 59 A27 27 0 0 1 8 45 L32 32 Z" fill="#93c5fd" opacity="0.65"/>
      <path d="M8 45 A27 27 0 0 1 12 14 L32 32 Z" fill="#fde68a" opacity="0.55"/>
      <circle cx="32" cy="32" r="27" fill="none" stroke="#2c3e50" stroke-width="2.6"/>
      <circle cx="32" cy="32" r="11" fill="#e2e8f0" stroke="#475569" stroke-width="2"/>
      <circle cx="32" cy="32" r="5" fill="#ffffff" stroke="#334155" stroke-width="1.8"/>
    </svg>""",
    "hostcmd": """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
      <rect x="4" y="6" width="56" height="52" rx="4" fill="#c0c0c0" stroke="#1e293b" stroke-width="2.6"/>
      <rect x="7" y="9" width="50" height="9" fill="#000080"/>
      <rect x="50" y="11" width="5" height="5" fill="#c0c0c0"/>
      <rect x="8" y="21" width="22" height="33" fill="#ffffff" stroke="#475569" stroke-width="1.8"/>
      <rect x="34" y="21" width="22" height="33" fill="#ffffff" stroke="#475569" stroke-width="1.8"/>
      <rect x="10" y="24" width="18" height="4" fill="#000080"/>
      <rect x="10" y="31" width="14" height="3" fill="#f59e0b"/>
      <rect x="10" y="37" width="16" height="3" fill="#64748b"/>
      <rect x="36" y="24" width="18" height="4" fill="#94a3b8"/>
      <rect x="36" y="31" width="15" height="3" fill="#f59e0b"/>
      <rect x="36" y="37" width="13" height="3" fill="#64748b"/>
      <polygon points="24,42 35,42 35,36 45,45 35,54 35,48 24,48" fill="#16a34a" stroke="#ffffff" stroke-width="1.8" stroke-linejoin="round"/>
    </svg>""",
    "manual": """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
      <rect x="11" y="7" width="42" height="50" rx="3" fill="#eab308" stroke="#422006" stroke-width="2.6"/>
      <rect x="11" y="7" width="9" height="50" rx="2" fill="#000080" stroke="#422006" stroke-width="2.4"/>
      <rect x="24" y="13" width="24" height="36" fill="#fef9c3" stroke="#854d0e" stroke-width="1.6"/>
      <path d="M31 24 C31 19 41 19 41 24 C41 28 36 28 36 33" fill="none" stroke="#000080" stroke-width="3.6" stroke-linecap="round"/>
      <circle cx="36" cy="40" r="2.4" fill="#000080"/>
    </svg>""",
    "techman": """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
      <rect x="11" y="7" width="42" height="50" rx="3" fill="#000080" stroke="#0f172a" stroke-width="2.6"/>
      <rect x="11" y="7" width="9" height="50" rx="2" fill="#0284c7" stroke="#0f172a" stroke-width="2.4"/>
      <rect x="24" y="13" width="24" height="36" fill="#f8fafc" stroke="#334155" stroke-width="1.6"/>
      <rect x="28" y="19" width="16" height="4" fill="#000080"/>
      <rect x="28" y="27" width="12" height="3" fill="#0284c7"/>
      <rect x="28" y="33" width="16" height="3" fill="#475569"/>
      <rect x="28" y="39" width="10" height="3" fill="#475569"/>
    </svg>""",
}


# =============================================================================
# Cairo + librsvg Icon Rasterizer -> Crisp Win98 16x16 & 32x32 .ICO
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

    def _surface_to_rgba(self, surf, size: int) -> bytes:
        self.cairo.cairo_surface_flush(surf)
        ptr = self.cairo.cairo_image_surface_get_data(surf)
        stride = self.cairo.cairo_image_surface_get_stride(surf)
        raw = ctypes.string_at(ptr, stride * size)
        out = bytearray(size * size * 4)
        for y in range(size):
            row = raw[y * stride : y * stride + size * 4]
            for x in range(size):
                b, g, r, a = row[x * 4 : x * 4 + 4]
                if a > 0 and a < 255:
                    # Un-premultiply Cairo ARGB32 (little-endian BGRA) cleanly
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

    def render_svg_bytes(self, svg_bytes: bytes, size: int) -> bytes | None:
        if not self.cairo or not self.rsvg:
            return None
        handle = self.rsvg.rsvg_handle_new_from_data(svg_bytes, len(svg_bytes), None)
        if not handle:
            return None
        surf = self.cairo.cairo_image_surface_create(0, size, size)  # CAIRO_FORMAT_ARGB32 = 0
        cr = self.cairo.cairo_create(surf)
        vp = RsvgRect(0.0, 0.0, float(size), float(size))
        ok = self.rsvg.rsvg_handle_render_document(handle, cr, ctypes.byref(vp), None)
        bgra = self._surface_to_rgba(surf, size) if ok else None
        self.cairo.cairo_destroy(cr)
        self.cairo.cairo_surface_destroy(surf)
        self.gobj.g_object_unref(handle)
        return bgra

    def render_file(self, path: str, size: int) -> bytes | None:
        if not self.cairo or not path or not os.path.isfile(path):
            return None
        low = path.lower()
        if low.endswith(".svg") or low.endswith(".svgz"):
            if not self.rsvg:
                return None
            handle = self.rsvg.rsvg_handle_new_from_file(path.encode("utf-8"), None)
            if not handle:
                return None
            surf = self.cairo.cairo_image_surface_create(0, size, size)
            cr = self.cairo.cairo_create(surf)
            vp = RsvgRect(0.0, 0.0, float(size), float(size))
            ok = self.rsvg.rsvg_handle_render_document(handle, cr, ctypes.byref(vp), None)
            bgra = self._surface_to_rgba(surf, size) if ok else None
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
            self.cairo.cairo_pattern_set_filter(pat, 2)  # CAIRO_FILTER_BEST = 2
            self.cairo.cairo_paint(cr)
            bgra = self._surface_to_rgba(dst, size)
            self.cairo.cairo_destroy(cr)
            self.cairo.cairo_surface_destroy(dst)
            self.cairo.cairo_surface_destroy(src)
            return bgra
        return None


def build_ico_image_24bpp(bgra: bytes, size: int) -> bytes:
    """Build Win98-universal 24bpp DIB XOR + 1bpp DWORD-aligned AND mask icon entry."""
    xor_stride = (size * 3 + 3) & ~3
    and_stride = ((size + 31) // 32) * 4
    xor_buf = bytearray(xor_stride * size)
    and_buf = bytearray(and_stride * size)

    # ICO DIBs are stored bottom-up!
    for y in range(size):
        dst_y = size - 1 - y
        for x in range(size):
            o = (y * size + x) * 4
            b, g, r, a = bgra[o], bgra[o + 1], bgra[o + 2], bgra[o + 3]
            if a < 96:
                and_buf[dst_y * and_stride + (x >> 3)] |= (0x80 >> (x & 7))
            else:
                xo = dst_y * xor_stride + x * 3
                xor_buf[xo] = b
                xor_buf[xo + 1] = g
                xor_buf[xo + 2] = r

    bih = struct.pack(
        "<IIIHHIIIIII",
        40,
        size,
        size * 2,  # height * 2 (XOR + AND)
        1,         # planes
        24,        # bitcount (100% crisp & native on Win98 SE Shell32 4.72!)
        0,         # BI_RGB
        len(xor_buf) + len(and_buf),
        0, 0, 0, 0,
    )
    return bih + bytes(xor_buf) + bytes(and_buf)


def build_win98_ico(renderer: IconRenderer, icon_path: str | None, fallback_svg_key: str = "generic-app") -> bytes:
    entries = []
    for sz in (32, 16):
        bgra = None
        if icon_path and icon_path.startswith("builtin:"):
            svg = BUILTIN_SVGS.get(icon_path[8:], BUILTIN_SVGS["generic-app"])
            bgra = renderer.render_svg_bytes(svg.encode("utf-8"), sz)
        elif icon_path:
            bgra = renderer.render_file(icon_path, sz)
        if not bgra:
            svg = BUILTIN_SVGS.get(fallback_svg_key, BUILTIN_SVGS["generic-app"])
            bgra = renderer.render_svg_bytes(svg.encode("utf-8"), sz)
        if not bgra:
            # Ultimate pure-Python solid-badge fallback if Cairo unavailable
            bgra = bytes([0xE0, 0x70, 0x20, 0xFF] * (sz * sz))
        entries.append((sz, build_ico_image_24bpp(bgra, sz)))

    hdr = struct.pack("<HHH", 0, 1, len(entries))
    dir_entries = bytearray()
    img_data = bytearray()
    offset = 6 + 16 * len(entries)
    for sz, data in entries:
        dir_entries += struct.pack(
            "<BBBBHHII",
            sz if sz < 256 else 0,
            sz if sz < 256 else 0,
            0, 0, 1, 24,
            len(data),
            offset,
        )
        img_data += data
        offset += len(data)
    return hdr + bytes(dir_entries) + bytes(img_data)


def resolve_icon_path(icon_name: str) -> str | None:
    if not icon_name:
        return None
    if os.path.isabs(icon_name) and os.path.isfile(icon_name):
        if icon_name.lower().endswith((".svg", ".svgz", ".png")):
            return icon_name
    if icon_name.lower() in ("mini.xterm", "xterm", "lxterminal", "utilities-terminal"):
        return "builtin:terminal"
    if icon_name.lower() == "discord":
        for p in ("/usr/share/discord/discord.png", "/usr/share/pixmaps/discord.png"):
            if os.path.isfile(p):
                return p
    themes = ["hicolor", "Adwaita", "breeze", "Papirus", "gnome"]
    sizes = ["scalable", "256x256", "128x128", "64x64", "48x48", "32x32"]
    exts = [".svg", ".png"]
    icon_roots = [
        os.path.join(WIN98_HOME, ".local", "share", "icons"),
        "/usr/local/share/icons",
        "/usr/share/icons",
    ]
    if (os.environ.get("WIN98_ICON_PRIORITY") or "user").strip().lower() == "system":
        icon_roots = [
            "/usr/share/icons",
            "/usr/local/share/icons",
            os.path.join(WIN98_HOME, ".local", "share", "icons"),
        ]
    for root in icon_roots:
        for th in themes:
            for sz in sizes:
                for ext in exts:
                    p = f"{root}/{th}/{sz}/apps/{icon_name}{ext}"
                    if os.path.isfile(p):
                        return p
    for ext in exts:
        p = f"/usr/share/pixmaps/{icon_name}{ext}"
        if os.path.isfile(p):
            return p
    for base in (f"/usr/share/{icon_name}", f"/opt/{icon_name}"):
        for ext in exts:
            p = f"{base}/{icon_name}{ext}"
            if os.path.isfile(p):
                return p
    return None


# =============================================================================
# Genuine Windows 98 SE ANSI .LNK Shell Link Generator (MS-SHLLINK Spec)
# =============================================================================
def _cp1252(s: str) -> bytes:
    return s.encode("cp1252", errors="replace")


def _build_idlist_for_path(win_path: str, is_dir: bool) -> bytes:
    """Build valid Win98 ITEMIDLIST: MyComputer -> Drive -> Folders -> Leaf."""
    items = []
    # Root: My Computer CLSID {20D04FE0-3AEA-1069-A2D8-08002B30309D}
    mycomp = bytes([0x1F, 0x50]) + bytes.fromhex("e04fd020ea3a6910a2d808002b30309d")
    items.append(struct.pack("<H", len(mycomp) + 2) + mycomp)

    drive = win_path[:3].upper()
    if len(drive) == 3 and drive[1] == ":" and drive[2] == "\\":
        drv_bytes = bytes([0x2F]) + drive.encode("ascii") + b"\x00" * 20
        items.append(struct.pack("<H", len(drv_bytes) + 2) + drv_bytes)
        rest = win_path[3:].strip("\\")
        parts = [p for p in rest.split("\\") if p]
        for idx, part in enumerate(parts):
            leaf = (idx == len(parts) - 1)
            type_b = 0x31 if (not leaf or is_dir) else 0x32  # 0x31=dir, 0x32=file
            name_b = _cp1252(part) + b"\x00"
            if len(name_b) % 2 == 1:
                name_b += b"\x00"
            # Win98 File Entry SHITEMID: type(1), dummy(1), size(4), date(2), time(2), attr(2), name
            attr = 0x10 if (not leaf or is_dir) else 0x20
            entry = struct.pack("<BBIHHH", type_b, 0, 0, 0x2821, 0, attr) + name_b
            items.append(struct.pack("<H", len(entry) + 2) + entry)

    body = b"".join(items) + b"\x00\x00"
    return struct.pack("<H", len(body)) + body


def _build_link_info(win_path: str) -> bytes:
    path_b = _cp1252(win_path) + b"\x00"
    vol_label = b"\x00"
    vol_id_size = 16 + len(vol_label)
    vol_id = struct.pack("<IIII", vol_id_size, 3, 0x12345678, 16) + vol_label
    hdr_size = 28
    vol_id_off = hdr_size
    local_base_off = vol_id_off + len(vol_id)
    common_sfx_off = local_base_off + len(path_b)
    common_sfx = b"\x00"
    total_size = common_sfx_off + len(common_sfx)
    return (
        struct.pack("<IIIIIII", total_size, hdr_size, 1, vol_id_off, local_base_off, 0, common_sfx_off)
        + vol_id
        + path_b
        + common_sfx
    )


def _ansi_counted_str(s: str) -> bytes:
    b = _cp1252(s)
    return struct.pack("<H", len(b)) + b


def build_win98_lnk(target: str, args: str, workdir: str, icon_path: str, desc: str, is_dir: bool = False) -> bytes:
    flags = 0x01 | 0x02  # HasLinkTargetIDList | HasLinkInfo (ANSI — NO IsUnicode on Win98!)
    if desc:
        flags |= 0x04    # HasName
    flags |= 0x08        # HasRelativePath
    if workdir:
        flags |= 0x10    # HasWorkingDir
    if args:
        flags |= 0x20    # HasArguments
    if icon_path:
        flags |= 0x40    # HasIconLocation

    clsid = bytes.fromhex("0114020000000000c000000000000046")
    file_attr = 0x10 if is_dir else 0x20
    header = struct.pack(
        "<I16sIIQQQIIIHHI",
        0x4C, clsid, flags, file_attr,
        0, 0, 0,      # creation, access, write FILETIME
        0,            # file size
        0,            # icon index
        1,            # SW_SHOWNORMAL
        0, 0, 0,      # hotkey, reserved1, reserved2
    ) + struct.pack("<I", 0)  # reserved3 (total = 76 bytes)
    assert len(header) == 76

    out = bytearray(header)
    out += _build_idlist_for_path(target, is_dir)
    out += _build_link_info(target)
    if desc:
        out += _ansi_counted_str(desc)
    out += _ansi_counted_str(target)
    if workdir:
        out += _ansi_counted_str(workdir)
    if args:
        out += _ansi_counted_str(args)
    if icon_path:
        out += _ansi_counted_str(icon_path)
    return bytes(out)


# =============================================================================
# PE32 .rsrc Builder -> Stamp Real .ICO + FileDescription + App Slug into Shims
# =============================================================================
def _align_up(val: int, align: int) -> int:
    return (val + align - 1) & ~(align - 1)


def _pad4(b: bytes) -> bytes:
    rem = len(b) & 3
    return b if rem == 0 else b + b"\x00" * (4 - rem)


def _ver_node(key: str, wtype: int, value: bytes = b"", value_len_override: int | None = None,
              children: list[bytes] | None = None) -> bytes:
    # Reserve the 6-byte header FIRST so all 4-byte padding aligns relative to node start!
    buf = bytearray(6)
    buf += (key + "\x00").encode("utf-16le")
    if value:
        rem = len(buf) & 3
        if rem:
            buf += b"\x00" * (4 - rem)
        buf += value
    if children:
        for ch in children:
            rem = len(buf) & 3
            if rem:
                buf += b"\x00" * (4 - rem)
            buf += ch
    vlen = value_len_override if value_len_override is not None else len(value)
    struct.pack_into("<HHH", buf, 0, len(buf), vlen, wtype)
    return bytes(buf)


def _build_vs_version_info(file_desc: str, internal_name: str, orig_filename: str) -> bytes:
    """Build spec-compliant Win32 UTF-16LE RT_VERSION (VS_VERSION_INFO) for Win98 SHELL32."""
    fixed = struct.pack(
        "<13I",
        0xFEEF04BD,  # dwSignature
        0x00010000,  # dwStrucVersion
        0x00010000,  # dwFileVersionMS (1.0)
        0x00000000,  # dwFileVersionLS
        0x00010000,  # dwProductVersionMS (1.0)
        0x00000000,  # dwProductVersionLS
        0x0000003F,  # dwFileFlagsMask
        0x00000000,  # dwFileFlags
        0x00040004,  # dwFileOS (VOS__WINDOWS32)
        0x00000001,  # dwFileType (VFT_APP)
        0x00000000,  # dwFileSubtype
        0x00000000,  # dwFileDateMS
        0x00000000,  # dwFileDateLS
    )
    kv_pairs = [
        ("CompanyName", "98-Forever Linux Portal"),
        ("FileDescription", file_desc),
        ("FileVersion", "1.0.0.0"),
        ("InternalName", internal_name),
        ("OriginalFilename", orig_filename),
        ("ProductName", "98-Forever Linux Portal"),
        ("ProductVersion", "1.0.0.0"),
    ]
    str_nodes = []
    for k, v in kv_pairs:
        v_u16 = (v + "\x00").encode("utf-16le")
        # Win32 spec: for wType=1 (text), wValueLength is in UTF-16 WCHARs (including surrogate pairs & NUL)
        str_nodes.append(_ver_node(k, 1, v_u16, value_len_override=len(v_u16) // 2))

    str_table = _ver_node("040904B0", 1, children=str_nodes)
    sfi = _ver_node("StringFileInfo", 1, children=[str_table])
    trans_var = _ver_node("Translation", 0, struct.pack("<HH", 0x0409, 0x04B0), value_len_override=4)
    vfi = _ver_node("VarFileInfo", 1, children=[trans_var])
    return _ver_node("VS_VERSION_INFO", 0, fixed, value_len_override=len(fixed), children=[sfi, vfi])


def _parse_ico_to_resources(ico_bytes: bytes) -> tuple[list[tuple[int, bytes]], bytes]:
    """Convert .ICO file bytes -> ([(icon_id, dib_bytes), ...], GRPICONDIR bytes)."""
    if len(ico_bytes) < 6:
        return ([], b"")
    _res, itype, count = struct.unpack_from("<HHH", ico_bytes, 0)
    if itype != 1 or count == 0 or len(ico_bytes) < 6 + count * 16:
        return ([], b"")
    icons = []
    grp = bytearray(struct.pack("<HHH", 0, 1, count))
    for i in range(count):
        w, h, colors, res, planes, bpp, sz, off = struct.unpack_from("<BBBBHHII", ico_bytes, 6 + i * 16)
        if off + sz > len(ico_bytes):
            return ([], b"")
        nid = i + 1
        icons.append((nid, ico_bytes[off:off + sz]))
        grp += struct.pack("<BBBBHHIH", w, h, colors, res, planes or 1, bpp or 24, sz, nid)
    return (icons, bytes(grp))


def _build_rsrc_section(rsrc_rva: int, tree: dict[int, dict[int, bytes]]) -> bytes:
    """Build 3-level Win32 PE .rsrc section: {type_id: {res_id: payload}} (lang 0x0409)."""
    sorted_types = sorted(tree.keys())
    num_types = len(sorted_types)

    # Calculate exact directory table sizes
    # Level 1: 1 root dir
    off = 16 + 8 * num_types
    type_dir_offs = {}
    for tid in sorted_types:
        type_dir_offs[tid] = off
        off += 16 + 8 * len(tree[tid])

    lang_dir_offs = {}
    for tid in sorted_types:
        for rid in sorted(tree[tid].keys()):
            lang_dir_offs[(tid, rid)] = off
            off += 16 + 8 * 1  # single language 0x0409

    data_entry_offs = {}
    for tid in sorted_types:
        for rid in sorted(tree[tid].keys()):
            data_entry_offs[(tid, rid)] = off
            off += 16

    # Align data payloads to 4 bytes
    off = _align_up(off, 4)
    payload_offs = {}
    for tid in sorted_types:
        for rid in sorted(tree[tid].keys()):
            payload_offs[(tid, rid)] = off
            off = _align_up(off + len(tree[tid][rid]), 4)

    out = bytearray(off)

    # Write Level 1 (Type directory)
    struct.pack_into("<IIHHHH", out, 0, 0, 0, 0, 0, 0, num_types)
    for i, tid in enumerate(sorted_types):
        struct.pack_into("<II", out, 16 + i * 8, tid, 0x80000000 | type_dir_offs[tid])

    # Write Level 2 (ID directories)
    for tid in sorted_types:
        rids = sorted(tree[tid].keys())
        base = type_dir_offs[tid]
        struct.pack_into("<IIHHHH", out, base, 0, 0, 0, 0, 0, len(rids))
        for i, rid in enumerate(rids):
            struct.pack_into("<II", out, base + 16 + i * 8, rid, 0x80000000 | lang_dir_offs[(tid, rid)])

    # Write Level 3 (Language 0x0409 directories)
    for tid in sorted_types:
        for rid in sorted(tree[tid].keys()):
            base = lang_dir_offs[(tid, rid)]
            struct.pack_into("<IIHHHH", out, base, 0, 0, 0, 0, 0, 1)
            struct.pack_into("<II", out, base + 16, 0x0409, data_entry_offs[(tid, rid)])

    # Write IMAGE_RESOURCE_DATA_ENTRY + raw payloads
    for tid in sorted_types:
        for rid in sorted(tree[tid].keys()):
            payload = tree[tid][rid]
            poff = payload_offs[(tid, rid)]
            struct.pack_into("<IIII", out, data_entry_offs[(tid, rid)], rsrc_rva + poff, len(payload), 0, 0)
            out[poff:poff + len(payload)] = payload

    return bytes(out)


def stamp_shim_exe(template_pe: bytes, ico_bytes: bytes, file_desc: str,
                   app_slug: str, orig_filename: str) -> bytes | None:
    """Append a clean .rsrc section (Icon + FileDescription + RT_RCDATA slug) to portal_open.exe."""
    if len(template_pe) < 0x100 or template_pe[:2] != b"MZ":
        return None
    e_lfanew = struct.unpack_from("<I", template_pe, 0x3C)[0]
    if e_lfanew + 24 > len(template_pe) or template_pe[e_lfanew:e_lfanew + 4] != b"PE\x00\x00":
        return None
    _sig, _mach, nsec, _ts, _psym, _nsym, optsz, _chars = struct.unpack_from("<IHHIIIHH", template_pe, e_lfanew)
    opt_off = e_lfanew + 24
    if optsz < 120 or opt_off + optsz > len(template_pe):
        return None
    if struct.unpack_from("<H", template_pe, opt_off)[0] != 0x010B:
        return None  # PE32 only
    sec_align, file_align = struct.unpack_from("<II", template_pe, opt_off + 32)
    if sec_align == 0 or file_align == 0 or (sec_align & (sec_align - 1)) or (file_align & (file_align - 1)):
        return None
    _size_img, size_hdr = struct.unpack_from("<II", template_pe, opt_off + 56)
    num_rva = struct.unpack_from("<I", template_pe, opt_off + 92)[0]
    if num_rva < 3 or size_hdr > len(template_pe):
        return None
    # Bail if template already has a resource directory
    if struct.unpack_from("<I", template_pe, opt_off + 96 + 2 * 8)[0] != 0:
        return None
    sec_off = opt_off + optsz
    if sec_off + (nsec + 1) * 40 > size_hdr:
        return None  # No room in header for new section table entry

    max_v_end = size_hdr
    max_raw_end = size_hdr
    for i in range(nsec):
        o = sec_off + i * 40
        _nm, vsz, vrva, rsz, rptr = struct.unpack_from("<8sIIII", template_pe, o)
        if _nm.rstrip(b"\x00") == b".rsrc":
            return None
        max_v_end = max(max_v_end, vrva + max(vsz, rsz))
        if rptr > 0 and rsz > 0:
            max_raw_end = max(max_raw_end, rptr + rsz)

    new_rva = _align_up(max_v_end, sec_align)
    new_raw = _align_up(max_raw_end, file_align)

    tree: dict[int, dict[int, bytes]] = {}
    icons, grp_ico = _parse_ico_to_resources(ico_bytes)
    if icons and grp_ico:
        tree[3] = {nid: dib for nid, dib in icons}    # RT_ICON
        tree[14] = {1: grp_ico}                       # RT_GROUP_ICON
    tree[10] = {1: app_slug.encode("ascii", "ignore") + b"\x00"}  # RT_RCDATA (exact app slug!)
    tree[16] = {1: _build_vs_version_info(file_desc, app_slug, orig_filename)}  # RT_VERSION

    rsrc_blob = _build_rsrc_section(new_rva, tree)
    rsrc_vsize = len(rsrc_blob)
    rsrc_rsize = _align_up(rsrc_vsize, file_align)
    rsrc_padded = rsrc_blob + b"\x00" * (rsrc_rsize - rsrc_vsize)

    # Truncate any trailing COFF symbols past max_raw_end and pad to new_raw
    out = bytearray(template_pe[:max_raw_end])
    if len(out) < new_raw:
        out += b"\x00" * (new_raw - len(out))

    # Update COFF header: NumberOfSections += 1, zero symbol table pointers
    struct.pack_into("<H", out, e_lfanew + 6, nsec + 1)
    struct.pack_into("<II", out, e_lfanew + 12, 0, 0)

    # Update Optional Header: SizeOfInitializedData, SizeOfImage, CheckSum=0, DataDirectory[2]
    old_init_sz = struct.unpack_from("<I", out, opt_off + 8)[0]
    struct.pack_into("<I", out, opt_off + 8, old_init_sz + rsrc_rsize)
    new_size_img = _align_up(new_rva + rsrc_vsize, sec_align)
    struct.pack_into("<I", out, opt_off + 56, new_size_img)
    struct.pack_into("<I", out, opt_off + 64, 0)
    struct.pack_into("<II", out, opt_off + 96 + 2 * 8, new_rva, rsrc_vsize)

    # Append .rsrc IMAGE_SECTION_HEADER
    new_sec_hdr = struct.pack(
        "<8sIIIIIIHHI",
        b".rsrc\x00\x00\x00",
        rsrc_vsize,
        new_rva,
        rsrc_rsize,
        new_raw,
        0, 0, 0, 0,
        0x40000040,  # IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ
    )
    hdr_pos = sec_off + nsec * 40
    out[hdr_pos:hdr_pos + 40] = new_sec_hdr
    out += rsrc_padded
    return bytes(out)


# =============================================================================
# .desktop Parsing & Category Mapping
# =============================================================================
def map_category(cats_raw: str) -> str:
    cats = {c.strip().lower() for c in cats_raw.split(";") if c.strip()}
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


def clean_exec(exec_line: str) -> str:
    # Strip FreeDesktop field codes (including quoted "%u"/"%f" and --flag=%f), unescape %% -> %
    s = exec_line.replace("%%", "\x00PCT\x00")
    s = re.sub(r'(?:^|\s+)(?:--?[a-zA-Z0-9_-]+=)?["\']?%[fFuUdDnNickvm]["\']?(?=\s|$)', " ", s)
    s = re.sub(r"\s+", " ", s).strip()
    return s.replace("\x00PCT\x00", "%")


def sanitize_win_filename(name: str) -> str:
    s = re.sub(r'[<>:"/\\|?*]+', "_", name).strip().rstrip(".")
    return s[:64] if s else "LinuxApp"


def sanitize_start_menu_folder(raw: str) -> str:
    """Normalize a Win98 Start Menu\\Programs relative folder path safely (reject traversal/illegal chars)."""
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


def load_shortcut_prefs() -> dict[str, dict]:
    if not os.path.isfile(HOST_SHORTCUT_PREFS):
        return {}
    try:
        with open(HOST_SHORTCUT_PREFS, "r", encoding="utf-8") as f:
            doc = json.load(f)
        if isinstance(doc, dict) and isinstance(doc.get("apps"), dict):
            return {str(k).lower(): v for k, v in doc["apps"].items() if isinstance(v, dict)}
    except Exception:
        pass
    return {}


def make_stable_83_slug(app_id: str, slug_hint: str, used: set[str]) -> str:
    """Deterministic DOS 8.3-clean slug (<=8 chars [a-z0-9_]) so Win98 NEVER mangles
    C:\\TOOLS\\APPS\\<slug>.exe into ~1 short paths, and uninstalling other apps never shifts slugs."""
    tail = slug_hint.rsplit(".", 1)[-1] if "." in slug_hint else slug_hint
    base = re.sub(r"[^a-z0-9]+", "", tail.lower())
    if not base:
        base = "app"
    # Reserved DOS device names cannot be used as filenames
    if base.upper() in ("CON", "PRN", "AUX", "NUL") or re.match(r"^(com|lpt)[1-9]$", base):
        base = "a" + base
    cand = base[:8]
    if cand not in used:
        used.add(cand)
        return cand
    # Deterministic 3-hex-char suffix derived from full app_id (independent of scan order)
    h = hashlib.sha256(app_id.encode("utf-8")).hexdigest()
    for off in range(0, len(h) - 3, 3):
        cand = f"{base[:5]}{h[off:off + 3]}"
        if cand not in used:
            used.add(cand)
            return cand
    used.add(h[:8])
    return h[:8]


def emit_run_wrapper(slug: str, exec_cmd: str, is_terminal: bool) -> str | None:
    """Emit a short 0755 wrapper at /run/win98-appliance/run/<slug> so portal_hello_t.app[64]
    never truncates long/quoted/Terminal=true commands."""
    try:
        os.makedirs(RUN_WRAPPERS_DIR, exist_ok=True)
        wpath = os.path.join(RUN_WRAPPERS_DIR, slug)
        if is_terminal:
            try:
                toks = shlex.split(exec_cmd)
                quoted = " ".join(shlex.quote(t) for t in toks)
            except ValueError:
                quoted = exec_cmd
            body = (
                "#!/bin/sh\n"
                "export TERM=xterm-256color COLORTERM=truecolor GDK_BACKEND=x11 GTK_CSD=0\n"
                "if [ -x /usr/local/bin/portal-term ]; then\n"
                "  [ -r /usr/share/themes/Win98-Classic/gtk-3.0/gtk.css ] && export GTK_THEME=Win98-Classic\n"
                f"  exec /usr/local/bin/portal-term -e {quoted} \"$@\"\n"
                "fi\n"
                "exec xterm -tn xterm-256color -fa 'DejaVu Sans Mono' -fs 11 -bg '#000000' -fg '#c0c0c0' "
                "-sl 10000 -sb -rightbar -bc -uc "
                f"-e {quoted} \"$@\"\n"
            )
        else:
            body = f"#!/bin/sh\nexec {exec_cmd} \"$@\"\n"
        data = body.encode("utf-8")
        if not os.path.isfile(wpath) or open(wpath, "rb").read() != data:
            tmp = f"{wpath}.tmp.{os.getpid()}"
            with open(tmp, "wb") as f:
                f.write(data)
            os.chmod(tmp, 0o755)
            os.replace(tmp, wpath)
        return wpath
    except OSError:
        return None


def discover_desktop_apps() -> list[dict]:
    seen: dict[str, dict] = {}
    used_slugs: set[str] = set()
    for d in DESKTOP_DIRS:
        if not os.path.isdir(d):
            continue
        for path in sorted(glob.glob(os.path.join(d, "*.desktop"))):
            app_id = os.path.splitext(os.path.basename(path))[0].lower()
            if app_id in BLACKLIST_IDS:
                continue
            cp = configparser.ConfigParser(interpolation=None, strict=False)
            try:
                cp.read(path, encoding="utf-8")
            except Exception:
                continue
            if not cp.has_section("Desktop Entry"):
                continue
            sec = cp["Desktop Entry"]
            if sec.get("Type", "").strip() != "Application":
                continue
            if (sec.get("NoDisplay", "").strip().lower() == "true" or
                    sec.get("Hidden", "").strip().lower() == "true"):
                # Respect local ~/.local/share/applications override hiding a system .desktop!
                prev = seen.pop(app_id, None)
                if prev:
                    used_slugs.discard(prev["slug"])
                continue
            name = sec.get("Name", "").strip()
            exec_raw = sec.get("Exec", "").strip()
            exec_cmd = clean_exec(exec_raw)
            if not name or not exec_cmd:
                continue

            cats_raw = sec.get("Categories", "")
            cats_set = {c.strip().lower() for c in cats_raw.split(";") if c.strip()}
            mime_types = [m.strip().lower() for m in sec.get("MimeType", "").split(";") if m.strip()]
            is_terminal = sec.get("Terminal", "").strip().lower() == "true"

            # Map well-known apps to optimized portal98 launch aliases
            if app_id in ("chromium", "chromium-browser"):
                portal_app = "browser"
                nice_name = "Chromium Browser"
                slug_hint = "chromium"
                is_browser = True
            elif app_id in ("org.kde.falkon", "falkon"):
                portal_app = "falkon"
                nice_name = "Falkon Browser"
                slug_hint = "falkon"
                is_browser = True
            elif app_id == "discord":
                portal_app = "exec discord-portal"
                nice_name = "Discord"
                slug_hint = "discord"
                is_browser = False
            elif app_id == "steam":
                # Honor CIRNO-9 BIOS WIN98_STEAM_CEF_GPU (auto | disable | hw);
                # Steam games / Proton / DXVK always run with 100% full native GPU acceleration!
                cef_mode = (os.environ.get("WIN98_STEAM_CEF_GPU") or "auto").strip().lower()
                use_sw_cef = (cef_mode == "disable")
                if cef_mode == "auto" and os.path.isdir("/sys/module/nvidia_drm"):
                    use_sw_cef = True
                    try:
                        with open("/sys/module/nvidia/version", encoding="utf-8", errors="ignore") as vf:
                            vtxt = vf.read().strip()
                        if int(vtxt.split(".", 1)[0]) >= 555:
                            use_sw_cef = False
                    except Exception:
                        pass
                portal_app = (
                    "exec /usr/games/steam -cef-disable-gpu-compositing"
                    if use_sw_cef else "exec /usr/games/steam"
                )
                nice_name = "Steam"
                slug_hint = "steam"
                is_browser = False
            elif app_id in ("lxterminal", "debian-xterm", "xterm"):
                # Avoid duplicate "Linux Terminal" shortcuts when both lxterminal & xterm are installed
                if app_id in ("debian-xterm", "xterm") and os.path.isfile("/usr/share/applications/lxterminal.desktop"):
                    continue
                portal_app = "term"
                nice_name = "Linux Terminal"
                slug_hint = "xterm"
                is_browser = False
            else:
                portal_app = f"exec {exec_cmd}"
                nice_name = name
                slug_hint = app_id
                is_browser = ("webbrowser" in cats_set) or ("x-scheme-handler/http" in mime_types)

            slug = seen[app_id]["slug"] if app_id in seen else make_stable_83_slug(app_id, slug_hint, used_slugs)

            # Guarantee portal_app fits cleanly in portal_hello_t.app[64] with zero nested quotes!
            if is_terminal or len(portal_app.encode("utf-8")) > 60 or any(c in portal_app for c in ('"', "'", "\t", "\n")):
                wpath = emit_run_wrapper(slug, exec_cmd, is_terminal=is_terminal)
                if wpath:
                    portal_app = f"exec {wpath}"

            portal_arg = portal_app if portal_app in ("browser", "falkon", "term") else f'"{portal_app}"'
            has_file_code = bool(re.search(r"%[fFuU]", exec_raw))
            accepts_files = (not is_terminal) and (is_browser or has_file_code or bool(mime_types))

            seen[app_id] = {
                "id": app_id,
                "slug": slug,
                "name": sanitize_win_filename(nice_name),
                "display_name": nice_name[:64],
                "portal_app": portal_app,
                "portal_arg": portal_arg,
                "exec_cmd": exec_cmd,
                "icon": resolve_icon_path(sec.get("Icon", "").strip()),
                "category": map_category(cats_raw),
                "comment": sec.get("Comment", nice_name).strip()[:96],
                "mime_types": mime_types,
                "accepts_files": accepts_files,
                "is_browser": is_browser,
            }
    return list(seen.values())


# =============================================================================
# Reconciliation into /mnt/win98/C & Live Win98 HKCR Open-With Registration
# =============================================================================
def write_if_changed(path: str, data: bytes) -> bool:
    try:
        if os.path.isfile(path):
            with open(path, "rb") as f:
                if f.read() == data:
                    return False
    except OSError:
        pass
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)
    return True


def write_json_atomic(path: str, obj: object) -> None:
    try:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        tmp = f"{path}.tmp.{os.getpid()}"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(obj, f, indent=2)
        os.replace(tmp, path)
    except OSError:
        pass


def send_bridge_cmd(cmd: str, timeout: float = 3.0) -> str | None:
    if not os.path.exists(BRIDGE_SOCK):
        return None
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(timeout)
            s.connect(BRIDGE_SOCK)
            s.sendall(cmd.encode("utf-8"))
            chunks = []
            while True:
                data = s.recv(8192)
                if not data:
                    break
                chunks.append(data)
            return b"".join(chunks).decode("utf-8", errors="replace")
    except OSError:
        return None


def notify_win98_shell() -> None:
    send_bridge_cmd("SH_NOTIFY\n", timeout=2.0)


def reg_assoc_list_apps() -> set[str] | None:
    resp = send_bridge_cmd("REG_ASSOC LIST_APPS\n", timeout=2.0)
    if not resp or not resp.startswith("OK\n"):
        return None
    body = resp[3:]
    return {line.strip().lower() for line in body.splitlines() if line.strip()}


def reg_assoc_app_set(slug: str, exe_win: str, ico_win: str) -> bool:
    resp = send_bridge_cmd(f"REG_ASSOC APP_SET\t{slug}\t{exe_win}\t{ico_win}\n", timeout=2.0)
    return bool(resp and resp.startswith("OK"))


def reg_assoc_app_del(slug: str) -> bool:
    resp = send_bridge_cmd(f"REG_ASSOC APP_DEL\t{slug}\n", timeout=2.0)
    return bool(resp and resp.startswith("OK"))


def load_host_assoc_backup() -> dict:
    if not os.path.isfile(HOST_ASSOC_BACKUP):
        return {}
    try:
        with open(HOST_ASSOC_BACKUP, "r", encoding="utf-8") as f:
            d = json.load(f)
        return d if isinstance(d, dict) else {}
    except Exception:
        return {}


def snapshot_linux_assocs_to_host(disk_epoch: str = "") -> None:
    """Persist user's Win98 -> Linux shim (C:\\TOOLS\\APPS\\<slug>.exe) overrides on Linux host
    so a win98.qcow2 rollback/restore or snapshot-mode boot can replay them automatically."""
    resp = send_bridge_cmd("REG_ASSOC LIST_LINUX_ASSOCS\n", timeout=2.0)
    if not resp or not resp.startswith("OK\n"):
        return
    assocs = {}
    for line in resp[3:].splitlines():
        parts = line.split("\t")
        if len(parts) < 3:
            continue
        ext_or_scheme, _progid, cmd = parts[0].strip().lower(), parts[1].strip(), parts[2].strip()
        m = re.search(r"\\tools\\apps\\([a-z0-9._-]+)\.exe", cmd, re.IGNORECASE)
        if m and ext_or_scheme:
            assocs[ext_or_scheme] = m.group(1).lower()
    old = load_host_assoc_backup()
    ep = disk_epoch or old.get("disk_epoch", "")
    new_doc = {"version": 2, "disk_epoch": ep, "assocs": assocs}
    if new_doc != old:
        write_json_atomic(HOST_ASSOC_BACKUP, new_doc)


def replay_saved_linux_assocs(active_slugs: set[str], verbose: bool = True) -> int:
    """After golden-image restore / wipe / snapshot reset, replay saved user Linux-app overrides safely."""
    saved = load_host_assoc_backup().get("assocs", {})
    if not isinstance(saved, dict):
        return 0
    restored = 0
    for ext, slug in saved.items():
        if slug not in active_slugs:
            continue
        exe_win = f"C:\\TOOLS\\APPS\\{slug}.exe"
        resp = send_bridge_cmd(f"REG_ASSOC RESTORE_EXT\t{ext}\t{slug}\t{exe_win}\n", timeout=2.0)
        if resp and resp.startswith("OK"):
            restored += 1
    if restored and verbose:
        sys.stderr.write(f"[portal-appsync] Replayed {restored} saved Linux-app association(s) after restore.\n")
    return restored


def load_shim_template() -> bytes | None:
    for cand in (HOST_SHIM_TEMPLATE, os.path.join(WIN98_C, "TOOLS", "PORTALOP.EXE")):
        if os.path.isfile(cand):
            try:
                with open(cand, "rb") as f:
                    data = f.read()
                if len(data) >= 0x200 and data[:2] == b"MZ":
                    return data
            except OSError:
                pass
    return None


def wait_for_win98_c(timeout_sec: float = 0.0) -> bool:
    deadline = time.time() + timeout_sec
    while True:
        if os.path.isdir(os.path.join(WIN98_C, "WINDOWS", "Desktop")):
            return True
        if time.time() >= deadline:
            return False
        time.sleep(0.5)


def sync_once(renderer: IconRenderer, verbose: bool = True, force: bool = False) -> bool:
    desktop_dir = os.path.join(WIN98_C, "WINDOWS", "Desktop")
    if not os.path.isdir(desktop_dir):
        if verbose:
            sys.stderr.write("[portal-appsync] /mnt/win98/C/WINDOWS/Desktop not mounted yet; skipping.\n")
        return False

    icons_dir = os.path.join(WIN98_C, "TOOLS", "ICONS")
    apps_dir = os.path.join(WIN98_C, "TOOLS", "APPS")
    programs_dir = os.path.join(WIN98_C, "WINDOWS", "Start Menu", "Programs")
    sm_root = os.path.join(programs_dir, "Linux Apps")
    manifest_path = os.path.join(icons_dir, "appsync-manifest.json")
    was_wiped = force or (not os.path.isfile(manifest_path)) or (not os.path.isdir(apps_dir))
    os.makedirs(icons_dir, exist_ok=True)
    os.makedirs(apps_dir, exist_ok=True)
    os.makedirs(sm_root, exist_ok=True)

    old_manifest = {}
    if os.path.isfile(manifest_path):
        try:
            with open(manifest_path, "r", encoding="utf-8") as f:
                old_manifest = json.load(f)
        except Exception:
            old_manifest = {}

    host_backup = load_host_assoc_backup()
    host_epoch = host_backup.get("disk_epoch", "")
    disk_epoch = old_manifest.get("disk_epoch", "")
    if host_epoch and disk_epoch != host_epoch:
        # Detects golden rollback OR WIN98_DISK_MODE=snapshot even when golden disk had an older manifest!
        was_wiped = True

    # Keep C:\TOOLS\PORTALOP.EXE synced with host template when available
    shim_tpl = load_shim_template()
    if shim_tpl and os.path.isfile(HOST_SHIM_TEMPLATE):
        try:
            write_if_changed(os.path.join(WIN98_C, "TOOLS", "PORTALOP.EXE"), shim_tpl)
        except OSError:
            pass

    changed = False
    reg_ok = True
    managed_sm_lnks: set[str] = set()
    managed_desk_lnks: set[str] = set()
    managed_icos: set[str] = set()
    managed_shims: set[str] = set()
    active_shim_slugs: set[str] = set()

    # Dedicated crisp .deb package file-type icon (used by HKCR\Portal98.Deb\DefaultIcon)
    deb_ico_bytes = build_win98_ico(renderer, "builtin:deb-package", fallback_svg_key="deb-package")
    if write_if_changed(os.path.join(icons_dir, "debpkg.ico"), deb_ico_bytes):
        changed = True
    managed_icos.add("debpkg.ico")

    # Dedicated crisp .iso disc image file-type icon (used by HKCR\Portal98.ISO\DefaultIcon) (#71)
    iso_ico_bytes = build_win98_ico(renderer, "builtin:iso-disc", fallback_svg_key="iso-disc")
    if write_if_changed(os.path.join(icons_dir, "isodisc.ico"), iso_ico_bytes):
        changed = True
    managed_icos.add("isodisc.ico")

    shortcut_prefs = load_shortcut_prefs()
    core_desktop_names = {
        "Linux Browser.lnk", "Linux Terminal.lnk", "Discord.lnk",
        "Linux Drive (L).lnk", "Host File Commander.lnk", "VirGL 3D Demo.lnk",
    }

    # Check live HKCR\Portal98App.* state (detects registry rollback even if files remained)
    live_reg_apps = reg_assoc_list_apps()
    if live_reg_apps is None:
        reg_ok = False
    elif not live_reg_apps:
        was_wiped = True

    # 1) Discover all host Linux .desktop apps -> Start Menu + native Win98 Open-With shims!
    apps = discover_desktop_apps()

    # Publish apps-index.json for portal-open (fast O(1) slug / MIME / scheme lookup)
    index_payload = {
        "version": 1,
        "apps": [
            {
                "id": a["id"],
                "slug": a["slug"],
                "name": a["display_name"],
                "portal_app": a["portal_app"],
                "exec_cmd": a["exec_cmd"],
                "mime_types": a["mime_types"],
                "accepts_files": a["accepts_files"],
                "is_browser": a["is_browser"],
            }
            for a in apps
        ],
    }
    write_json_atomic(APPS_INDEX_RUN, index_payload)
    write_json_atomic(APPS_INDEX_CFG, index_payload)

    for app in apps:
        ico_file = f"{app['slug']}.ico"
        ico_linux = os.path.join(icons_dir, ico_file)
        ico_win = f"C:\\TOOLS\\ICONS\\{ico_file}"

        fb_key = "terminal" if app["portal_arg"] == "term" else "generic-app"
        ico_bytes = build_win98_ico(renderer, app["icon"], fallback_svg_key=fb_key)
        if write_if_changed(ico_linux, ico_bytes):
            changed = True
        managed_icos.add(ico_file)

        lnk_bytes = build_win98_lnk(
            target="C:\\TOOLS\\PORTAL98.EXE",
            args=app["portal_arg"],
            workdir="C:\\TOOLS",
            icon_path=ico_win,
            desc=app["comment"],
        )

        # Honor per-app shortcut preferences saved by the .deb Setup Wizard (#65)
        pref = shortcut_prefs.get(app["id"].lower()) or shortcut_prefs.get(app["slug"].lower())
        if pref is not None:
            want_sm = bool(pref.get("start_menu", True))
            want_desk = bool(pref.get("desktop", False))
            sm_folder = sanitize_start_menu_folder(
                str(pref.get("start_menu_folder", f"Linux Apps\\{app['category']}"))
            )
        else:
            want_sm = True
            want_desk = False
            sm_folder = f"Linux Apps\\{app['category']}"

        if want_sm:
            rel_parts = [p for p in sm_folder.split("\\") if p]
            sm_rel = "/".join(rel_parts + [app["name"] + ".lnk"])
            lnk_linux = os.path.join(programs_dir, *rel_parts, app["name"] + ".lnk")
            if write_if_changed(lnk_linux, lnk_bytes):
                changed = True
            managed_sm_lnks.add(sm_rel)

        if want_desk:
            desk_fname = app["name"] + ".lnk"
            if desk_fname not in core_desktop_names:
                if write_if_changed(os.path.join(desktop_dir, desk_fname), lnk_bytes):
                    changed = True
                managed_desk_lnks.add(desk_fname)

        # Stamp native Win98 .EXE shim into C:\TOOLS\APPS\<slug>.exe & register HKCR\Portal98App.<slug>
        if app["accepts_files"] and shim_tpl:
            slug = app["slug"]
            shim_file = f"{slug}.exe"
            shim_linux = os.path.join(apps_dir, shim_file)
            shim_win = f"C:\\TOOLS\\APPS\\{shim_file}"
            stamped = stamp_shim_exe(
                template_pe=shim_tpl,
                ico_bytes=ico_bytes,
                file_desc=f"{app['display_name']} (Linux)",
                app_slug=slug,
                orig_filename=shim_file,
            )
            if stamped:
                shim_wrote = write_if_changed(shim_linux, stamped)
                if shim_wrote:
                    changed = True
                managed_shims.add(shim_file)
                active_shim_slugs.add(slug)
                if live_reg_apps is not None and (force or shim_wrote or slug not in live_reg_apps):
                    if reg_assoc_app_set(slug, shim_win, ico_win):
                        changed = True
                    else:
                        reg_ok = False

    # 2) Upgrade core Win98 Desktop icons (replacing generic .exe icons with crisp .ICO + .LNK!)
    virgl_src = os.path.join(desktop_dir, "VirGL 3D Demo.exe")
    virgl_tools = os.path.join(WIN98_C, "TOOLS", "VIRGL3D.EXE")
    if os.path.isfile(virgl_src) and not os.path.isfile(virgl_tools):
        try:
            with open(virgl_src, "rb") as f:
                vdata = f.read()
            write_if_changed(virgl_tools, vdata)
        except OSError:
            pass

    browser_ico = resolve_icon_path("chromium") or resolve_icon_path("falkon")
    discord_ico = resolve_icon_path("discord")

    core_desktop = [
        ("Linux Browser.lnk", "C:\\TOOLS\\PORTAL98.EXE", "browser", "C:\\TOOLS",
         "browser_desk.ico", browser_ico, "generic-app", "Modern Linux Web Browser (Chromium)", False,
         ["Linux Browser.exe"]),
        ("Linux Terminal.lnk", "C:\\TOOLS\\PORTAL98.EXE", "term", "C:\\TOOLS",
         "term_desk.ico", "builtin:terminal", "terminal", "Linux Host Terminal", False,
         ["Linux Terminal.exe"]),
        ("Discord.lnk", "C:\\TOOLS\\PORTAL98.EXE", '"exec discord-portal"', "C:\\TOOLS",
         "discord_desk.ico", discord_ico, "generic-app", "Discord (Stage-3 GPU Portal)", False,
         ["Discord.exe"]),
        ("Linux Drive (L).lnk", "C:\\WINDOWS\\EXPLORER.EXE", "L:\\", "C:\\WINDOWS",
         "linuxdrv_desk.ico", "builtin:linux-drive", "linux-drive", "Native VirtIO-9P Linux Home Drive (L:\\)", False,
         ["Shared Folder.exe"]),
    ]
    if os.path.isfile(os.path.join(WIN98_C, "TOOLS", "HOSTCMD.EXE")):
        core_desktop.append(
            ("Host File Commander.lnk", "C:\\TOOLS\\HOSTCMD.EXE", "", "C:\\TOOLS",
             "hostcmd_desk.ico", "builtin:hostcmd", "hostcmd", "Dual-Pane Host-Native File Transfer Manager", False,
             [])
        )
    if os.path.isfile(virgl_tools):
        core_desktop.append(
            ("VirGL 3D Demo.lnk", "C:\\TOOLS\\VIRGL3D.EXE", "", "C:\\TOOLS",
             "virgl3d_desk.ico", "builtin:virgl3d", "virgl3d", "VirtIO-GPU VirGL 3D Hardware Demo", False,
             ["VirGL 3D Demo.exe"])
        )

    for lnk_name, tgt, arg, wd, ico_f, ico_src, fb_k, desc, is_d, old_stubs in core_desktop:
        ico_bytes = build_win98_ico(renderer, ico_src, fallback_svg_key=fb_k)
        if write_if_changed(os.path.join(icons_dir, ico_f), ico_bytes):
            changed = True
        managed_icos.add(ico_f)
        if ico_f == "browser_desk.ico":
            if write_if_changed(os.path.join(icons_dir, "falkon_desk.ico"), ico_bytes):
                changed = True
            managed_icos.add("falkon_desk.ico")
        lnk_bytes = build_win98_lnk(tgt, arg, wd, f"C:\\TOOLS\\ICONS\\{ico_f}", desc, is_dir=is_d)
        if write_if_changed(os.path.join(desktop_dir, lnk_name), lnk_bytes):
            changed = True
        for stub in old_stubs:
            sp = os.path.join(desktop_dir, stub)
            if os.path.isfile(sp):
                try:
                    os.remove(sp)
                    changed = True
                except OSError:
                    pass

    # Native 98-Forever HTML Help User Manual shortcut in Start Menu\Programs\
    if os.path.isfile(os.path.join(WIN98_C, "TOOLS", "98HELP.CHM")):
        man_ico_bytes = build_win98_ico(renderer, "builtin:manual", fallback_svg_key="manual")
        if write_if_changed(os.path.join(icons_dir, "manual.ico"), man_ico_bytes):
            changed = True
        managed_icos.add("manual.ico")
        man_lnk_bytes = build_win98_lnk(
            target="C:\\WINDOWS\\HH.EXE",
            args="C:\\TOOLS\\98HELP.CHM",
            workdir="C:\\TOOLS",
            icon_path="C:\\TOOLS\\ICONS\\manual.ico",
            desc="98-Forever User Manual (Host Integration & Hotkeys)",
        )
        if write_if_changed(os.path.join(programs_dir, "98-Forever User Manual.lnk"), man_lnk_bytes):
            changed = True
        managed_sm_lnks.add("98-Forever User Manual.lnk")

    # Native 98-Forever HTML Help Technical Reference shortcut in Start Menu\Programs\
    if os.path.isfile(os.path.join(WIN98_C, "TOOLS", "98TECH.CHM")):
        tech_ico_bytes = build_win98_ico(renderer, "builtin:techman", fallback_svg_key="techman")
        if write_if_changed(os.path.join(icons_dir, "techman.ico"), tech_ico_bytes):
            changed = True
        managed_icos.add("techman.ico")
        tech_lnk_bytes = build_win98_lnk(
            target="C:\\WINDOWS\\HH.EXE",
            args="C:\\TOOLS\\98TECH.CHM",
            workdir="C:\\TOOLS",
            icon_path="C:\\TOOLS\\ICONS\\techman.ico",
            desc="98-Forever Technical Reference (Drivers, IVSHMEM, IPC, Compositor)",
        )
        if write_if_changed(os.path.join(programs_dir, "98-Forever Technical Reference.lnk"), tech_lnk_bytes):
            changed = True
        managed_sm_lnks.add("98-Forever Technical Reference.lnk")

    # Clean old top-level Start Menu\Programs\Discord.exe stub if present
    old_sm_discord = os.path.join(WIN98_C, "WINDOWS", "Start Menu", "Programs", "Discord.exe")
    if os.path.isfile(old_sm_discord):
        try:
            os.remove(old_sm_discord)
            changed = True
        except OSError:
            pass

    # 3) Remove Start Menu & Desktop launchers, icons, shims & HKCR\Portal98App.* keys for uninstalled apps
    if old_manifest.get("version", 0) >= 4:
        old_sm_lnks = old_manifest.get("sm_lnks", [])
    else:
        old_sm_lnks = [f"Linux Apps/{r.replace(os.sep, '/')}" for r in old_manifest.get("lnks", [])]

    protected_top_sm = {"", "linux apps", "accessories", "startup", "online services", "internet explorer"}
    for old_rel in old_sm_lnks:
        norm_rel = str(old_rel).replace("\\", "/").lstrip("/")
        if norm_rel not in managed_sm_lnks:
            parts = [seg for seg in norm_rel.split("/") if seg and seg not in (".", "..")]
            if not parts:
                continue
            p = os.path.join(programs_dir, *parts)
            if os.path.isfile(p):
                try:
                    os.remove(p)
                    changed = True
                except OSError:
                    pass
            # Clean empty subdirectories strictly under programs_dir (never built-in Win98 folders!)
            cur = os.path.dirname(p)
            while cur and cur != programs_dir and cur.startswith(programs_dir + os.sep):
                rel_dir = os.path.relpath(cur, programs_dir).replace("\\", "/").lower()
                if rel_dir in protected_top_sm:
                    break
                if os.path.isdir(cur):
                    try:
                        if not os.listdir(cur):
                            os.rmdir(cur)
                        else:
                            break
                    except OSError:
                        break
                else:
                    break
                cur = os.path.dirname(cur)

    for old_desk in old_manifest.get("desktop_lnks", []):
        if old_desk not in managed_desk_lnks and old_desk not in core_desktop_names:
            fname = os.path.basename(str(old_desk))
            p = os.path.join(desktop_dir, fname)
            if os.path.isfile(p):
                try:
                    os.remove(p)
                    changed = True
                except OSError:
                    pass

    for old_ico in old_manifest.get("icos", []):
        if old_ico not in managed_icos:
            p = os.path.join(icons_dir, old_ico)
            if os.path.isfile(p):
                try:
                    os.remove(p)
                    changed = True
                except OSError:
                    pass

    for old_shim in old_manifest.get("shims", []):
        if old_shim not in managed_shims:
            p = os.path.join(apps_dir, old_shim)
            if os.path.isfile(p):
                try:
                    os.remove(p)
                    changed = True
                except OSError:
                    pass

    if live_reg_apps is not None:
        for stale_slug in sorted(live_reg_apps - active_shim_slugs):
            if reg_assoc_app_del(stale_slug):
                changed = True

    # 4) Rollback / restore healing: replay saved user Linux-app overrides, then refresh host snapshot
    new_epoch = host_epoch or disk_epoch or uuid.uuid4().hex
    if reg_ok and live_reg_apps is not None:
        if was_wiped and active_shim_slugs:
            if replay_saved_linux_assocs(active_shim_slugs, verbose=verbose) > 0:
                changed = True
        snapshot_linux_assocs_to_host(disk_epoch=new_epoch)

    new_manifest = {
        "version": 4,
        "disk_epoch": new_epoch if reg_ok else "",
        "reg_synced": reg_ok,
        "sm_lnks": sorted(managed_sm_lnks),
        "desktop_lnks": sorted(managed_desk_lnks),
        "icos": sorted(managed_icos),
        "shims": sorted(managed_shims),
    }
    if new_manifest != old_manifest:
        write_if_changed(manifest_path, json.dumps(new_manifest, indent=2).encode("utf-8"))

    if changed:
        notify_win98_shell()
    if verbose:
        sys.stderr.write(
            f"[portal-appsync] Synced {len(managed_sm_lnks)} Start Menu apps, {len(managed_shims)} Open-With shims, "
            f"{len(core_desktop) + len(managed_desk_lnks)} Desktop launchers (changed={int(changed)}, reg_ok={int(reg_ok)})\n"
        )
        sys.stderr.flush()
    return reg_ok


def desktop_snapshot_hash() -> str:
    h = hashlib.sha256()
    for d in DESKTOP_DIRS:
        if not os.path.isdir(d):
            continue
        for p in sorted(glob.glob(os.path.join(d, "*.desktop"))):
            try:
                st = os.stat(p)
                h.update(f"{p}:{st.st_mtime_ns}:{st.st_size}\n".encode("utf-8"))
            except OSError:
                pass
    try:
        st = os.stat(HOST_SHORTCUT_PREFS)
        h.update(f"prefs:{st.st_mtime_ns}:{st.st_size}\n".encode("utf-8"))
    except OSError:
        pass
    return h.hexdigest()


def main() -> int:
    watch = "--watch" in sys.argv
    force = "--force" in sys.argv
    renderer = IconRenderer()

    if not watch:
        wait_for_win98_c(timeout_sec=10.0)
        return 0 if sync_once(renderer, verbose=True, force=force) else 1

    last_snap = ""
    synced_once = False
    last_assoc_snap = 0.0
    disk_img_dir = os.path.dirname(os.environ.get("WIN98_DISK_IMAGE", "/var/lib/win98-disks/win98.qcow2"))
    resync_flags = list(dict.fromkeys([
        os.path.join(os.environ.get("WIN98_DISK_DIR", "/var/lib/win98-disks"), ".portal-resync-needed"),
        os.path.join(disk_img_dir, ".portal-resync-needed"),
        os.path.join(WIN98_HOME, ".portal-resync-needed"),
    ]))
    handled_unlinked: dict[str, tuple[int, int]] = {}
    last_guest_check = 0.0
    while True:
        # Pure host-side checks (0 guest FUSE/TCP RPCs when already synced!)
        snap = desktop_snapshot_hash()
        active_flags: list[tuple[str, tuple[int, int]]] = []
        for fp in resync_flags:
            try:
                st = os.lstat(fp)
                if not os.path.isfile(fp) or os.path.islink(fp):
                    continue
                sig = (st.st_ino, st.st_mtime_ns)
                if handled_unlinked.get(fp) != sig:
                    active_flags.append((fp, sig))
            except OSError:
                handled_unlinked.pop(fp, None)
        flag_hit = bool(active_flags)

        now_ts = time.time()
        need_guest_probe = (not synced_once) or (snap != last_snap) or flag_hit or ((now_ts - last_guest_check) >= 60.0)
        if need_guest_probe:
            last_guest_check = now_ts
            if os.path.isdir(os.path.join(WIN98_C, "WINDOWS", "Desktop")):
                manifest_ok = os.path.isfile(os.path.join(WIN98_C, "TOOLS", "ICONS", "appsync-manifest.json"))
                apps_dir_ok = os.path.isdir(os.path.join(WIN98_C, "TOOLS", "APPS"))
                if (not synced_once) or (snap != last_snap) or (not manifest_ok) or (not apps_dir_ok) or flag_hit:
                    if sync_once(renderer, verbose=True, force=flag_hit):
                        last_snap = snap
                        synced_once = True
                        last_assoc_snap = time.time()
                        for fp, sig in active_flags:
                            try:
                                os.unlink(fp)
                                handled_unlinked.pop(fp, None)
                            except OSError as e:
                                sys.stderr.write(f"[portal-appsync] WARN: could not remove {fp}: {e}\n")
                                handled_unlinked[fp] = sig
                elif now_ts - last_assoc_snap >= 60.0:
                    live = reg_assoc_list_apps()
                    if live is not None and not live:
                        # Registry-only rollback (e.g., scanreg /restore) -> re-sync immediately!
                        synced_once = False
                    elif live is not None:
                        snapshot_linux_assocs_to_host()
                    last_assoc_snap = now_ts
            else:
                synced_once = False
        time.sleep(3.0)


if __name__ == "__main__":
    sys.exit(main())
