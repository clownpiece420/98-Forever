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

WIN98_C = os.environ.get("WIN98_C_MOUNT", "/mnt/win98/C")
WIN98_HOME = os.environ.get("WIN98_DATA_DIR") or os.path.expanduser("~") or "/var/lib/win98"
BRIDGE_SOCK = "/run/win98-appliance/win98-bridge.sock"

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
    if icon_name.lower() in ("mini.xterm", "xterm", "utilities-terminal"):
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
    # Strip FreeDesktop field codes (%u, %U, %f, %F, %i, %c, %k, etc.)
    cleaned = re.sub(r"\s+%[a-zA-Z]", "", exec_line).strip()
    return cleaned


def sanitize_win_filename(name: str) -> str:
    s = re.sub(r'[<>:"/\\|?*]+', "_", name).strip().rstrip(".")
    return s[:64] if s else "LinuxApp"


def discover_desktop_apps() -> list[dict]:
    seen = {}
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
            if sec.get("NoDisplay", "").strip().lower() == "true":
                continue
            if sec.get("Hidden", "").strip().lower() == "true":
                continue
            name = sec.get("Name", "").strip()
            exec_cmd = clean_exec(sec.get("Exec", "").strip())
            if not name or not exec_cmd:
                continue

            # Map well-known apps to optimized portal98 launch aliases
            if app_id in ("chromium", "chromium-browser"):
                portal_arg = "browser"
                nice_name = "Chromium Browser"
            elif app_id in ("org.kde.falkon", "falkon"):
                portal_arg = "falkon"
                nice_name = "Falkon Browser"
            elif app_id == "discord":
                portal_arg = '"exec discord-portal"'
                nice_name = "Discord"
            elif app_id == "steam":
                # Avoid NVIDIA 550 Xwayland GLX child-window GOB tiling corruption in CEF webviews;
                # Steam games / Proton / DXVK still run with 100% full native GPU hardware acceleration!
                portal_arg = '"exec /usr/games/steam -cef-disable-gpu-compositing"'
                nice_name = "Steam"
            elif app_id in ("debian-xterm", "xterm"):
                portal_arg = "term"
                nice_name = "Linux Terminal"
            else:
                if sec.get("Terminal", "").strip().lower() == "true":
                    portal_arg = f'"exec xterm -fa \'DejaVu Sans Mono\' -fs 11 -bg #0d1117 -fg #e6edf3 -e {exec_cmd}"'
                else:
                    portal_arg = f'"exec {exec_cmd}"'
                nice_name = name

            seen[app_id] = {
                "id": app_id,
                "name": sanitize_win_filename(nice_name),
                "portal_arg": portal_arg,
                "icon": resolve_icon_path(sec.get("Icon", "").strip()),
                "category": map_category(sec.get("Categories", "")),
                "comment": sec.get("Comment", nice_name).strip()[:96],
            }
    return list(seen.values())


# =============================================================================
# Reconciliation into /mnt/win98/C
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


def notify_win98_shell() -> None:
    if not os.path.exists(BRIDGE_SOCK):
        return
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(2.0)
            s.connect(BRIDGE_SOCK)
            s.sendall(b"SH_NOTIFY\n")
            s.recv(128)
    except OSError:
        pass


def wait_for_win98_c(timeout_sec: float = 0.0) -> bool:
    deadline = time.time() + timeout_sec
    while True:
        if os.path.isdir(os.path.join(WIN98_C, "WINDOWS", "Desktop")):
            return True
        if time.time() >= deadline:
            return False
        time.sleep(0.5)


def sync_once(renderer: IconRenderer, verbose: bool = True) -> bool:
    desktop_dir = os.path.join(WIN98_C, "WINDOWS", "Desktop")
    if not os.path.isdir(desktop_dir):
        if verbose:
            sys.stderr.write("[portal-appsync] /mnt/win98/C/WINDOWS/Desktop not mounted yet; skipping.\n")
        return False

    icons_dir = os.path.join(WIN98_C, "TOOLS", "ICONS")
    sm_root = os.path.join(WIN98_C, "WINDOWS", "Start Menu", "Programs", "Linux Apps")
    manifest_path = os.path.join(icons_dir, "appsync-manifest.json")
    os.makedirs(icons_dir, exist_ok=True)
    os.makedirs(sm_root, exist_ok=True)

    old_manifest = {}
    if os.path.isfile(manifest_path):
        try:
            with open(manifest_path, "r", encoding="utf-8") as f:
                old_manifest = json.load(f)
        except Exception:
            old_manifest = {}

    changed = False
    managed_lnks = set()
    managed_icos = set()

    # 1) Discover all host Linux .desktop apps -> Start Menu\Programs\Linux Apps\<Category>\
    apps = discover_desktop_apps()
    for app in apps:
        safe_id = re.sub(r"[^a-z0-9_-]+", "_", app["id"])[:24]
        ico_file = f"{safe_id}.ico"
        ico_linux = os.path.join(icons_dir, ico_file)
        ico_win = f"C:\\TOOLS\\ICONS\\{ico_file}"

        fb_key = "terminal" if app["portal_arg"] == "term" else "generic-app"
        ico_bytes = build_win98_ico(renderer, app["icon"], fallback_svg_key=fb_key)
        if write_if_changed(ico_linux, ico_bytes):
            changed = True
        managed_icos.add(ico_file)

        cat_dir = os.path.join(sm_root, app["category"])
        lnk_rel = os.path.join(app["category"], app["name"] + ".lnk")
        lnk_linux = os.path.join(sm_root, lnk_rel)
        lnk_bytes = build_win98_lnk(
            target="C:\\TOOLS\\PORTAL98.EXE",
            args=app["portal_arg"],
            workdir="C:\\TOOLS",
            icon_path=ico_win,
            desc=app["comment"],
        )
        if write_if_changed(lnk_linux, lnk_bytes):
            changed = True
        managed_lnks.add(lnk_rel)

    # 2) Upgrade core Win98 Desktop icons (replacing generic .exe icons with crisp .ICO + .LNK!)
    # Check if existing VirGL 3D Demo exe exists on Desktop -> copy into C:\TOOLS\VIRGL3D.EXE once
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
         "term_desk.ico", "builtin:terminal", "terminal", "Linux Host Terminal (xterm)", False,
         ["Linux Terminal.exe"]),
        ("Discord.lnk", "C:\\TOOLS\\PORTAL98.EXE", '"exec discord-portal"', "C:\\TOOLS",
         "discord_desk.ico", discord_ico, "generic-app", "Discord (Stage-3 GPU Portal)", False,
         ["Discord.exe"]),
        ("Linux Drive (L).lnk", "C:\\WINDOWS\\EXPLORER.EXE", "L:\\", "C:\\WINDOWS",
         "linuxdrv_desk.ico", "builtin:linux-drive", "linux-drive", "Native VirtIO-9P Linux Home Drive (L:\\)", False,
         ["Shared Folder.exe"]),
    ]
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
            # Keep legacy falkon_desk.ico alias synced for older Win98 guests referencing it
            if write_if_changed(os.path.join(icons_dir, "falkon_desk.ico"), ico_bytes):
                changed = True
            managed_icos.add("falkon_desk.ico")
        lnk_bytes = build_win98_lnk(tgt, arg, wd, f"C:\\TOOLS\\ICONS\\{ico_f}", desc, is_dir=is_d)
        if write_if_changed(os.path.join(desktop_dir, lnk_name), lnk_bytes):
            changed = True
        # Remove old generic-icon stub .exe files from Desktop once new .lnk is in place
        for stub in old_stubs:
            sp = os.path.join(desktop_dir, stub)
            if os.path.isfile(sp):
                try:
                    os.remove(sp)
                    changed = True
                except OSError:
                    pass

    # Clean old top-level Start Menu\Programs\Discord.exe stub if present
    old_sm_discord = os.path.join(WIN98_C, "WINDOWS", "Start Menu", "Programs", "Discord.exe")
    if os.path.isfile(old_sm_discord):
        try:
            os.remove(old_sm_discord)
            changed = True
        except OSError:
            pass

    # 3) Remove Start Menu launchers & icons for uninstalled Linux apps
    for old_rel in old_manifest.get("lnks", []):
        if old_rel not in managed_lnks:
            p = os.path.join(sm_root, old_rel)
            if os.path.isfile(p):
                try:
                    os.remove(p)
                    changed = True
                except OSError:
                    pass
            # Prune empty category folder
            parent = os.path.dirname(p)
            if parent != sm_root and os.path.isdir(parent):
                try:
                    if not os.listdir(parent):
                        os.rmdir(parent)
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

    new_manifest = {"lnks": sorted(managed_lnks), "icos": sorted(managed_icos)}
    if new_manifest != old_manifest:
        write_if_changed(manifest_path, json.dumps(new_manifest, indent=2).encode("utf-8"))

    if changed:
        notify_win98_shell()
    if verbose:
        sys.stderr.write(
            f"[portal-appsync] Synced {len(apps)} Start Menu apps + {len(core_desktop)} Desktop launchers "
            f"(changed={int(changed)})\n"
        )
        sys.stderr.flush()
    return True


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
    return h.hexdigest()


def main() -> int:
    watch = "--watch" in sys.argv
    renderer = IconRenderer()

    if not watch:
        wait_for_win98_c(timeout_sec=10.0)
        return 0 if sync_once(renderer, verbose=True) else 1

    last_snap = ""
    synced_once = False
    while True:
        if os.path.isdir(os.path.join(WIN98_C, "WINDOWS", "Desktop")):
            snap = desktop_snapshot_hash()
            # Reconcile on first boot/reconnect, on .desktop change, or if golden restore wiped manifest
            manifest_ok = os.path.isfile(os.path.join(WIN98_C, "TOOLS", "ICONS", "appsync-manifest.json"))
            if (not synced_once) or (snap != last_snap) or (not manifest_ok):
                if sync_once(renderer, verbose=True):
                    last_snap = snap
                    synced_once = True
        else:
            synced_once = False
        time.sleep(3.0)


if __name__ == "__main__":
    sys.exit(main())
