#!/usr/bin/env python3
"""
/usr/local/bin/portal-term - Chromeless libvte-2.91 Host Terminal Engine for Portal98

Wraps Debian 13's existing libvte-2.91 (full UTF-8, emoji, CJK, TrueColor, xterm-256color,
vim/htop/tmux/cirno-bios support) with ZERO GTK menu bar, ZERO GTK tabs, and ZERO GTK
dialogs — all chrome (titlebar, File/Edit/View/Settings/Help menu bar, ChooseColorA
pickers, About dialog) is rendered natively in Windows 98 SE by C:\\TOOLS\\PORTAL98.EXE!

Listens on PORTAL_TERM_SOCK (0600, owner-only Unix socket) for instant live control
commands from portal-hostd (COPY, PASTE, CLEAR, ZOOM_IN/OUT/RESET, SET_SCHEME,
SET_FONT, SET_CUSTOM_FG, SET_CUSTOM_BG, SET_CURSOR, SET_SCROLLBAR) and persists user
preferences to ~/.config/win98-portal/terminal.json.
"""
import ctypes
import json
import os
import pwd
import socket
import sys
import threading

# =============================================================================
# Classic & Modern Color Schemes (matched to portal98.c Win32 Settings menu!)
# =============================================================================
VGA_PALETTE = [
    "#000000", "#aa0000", "#00aa00", "#aa7300",
    "#306cd8", "#aa00aa", "#00aaaa", "#c0c0c0",
    "#707070", "#ff5555", "#55ff55", "#ffff55",
    "#559bff", "#ff55ff", "#55ffff", "#ffffff",
]

MODERN_PALETTE = [
    "#21262d", "#ff7b72", "#3fb950", "#d29922",
    "#58a6ff", "#bc8cff", "#39c5cf", "#b1bac4",
    "#6e7681", "#ffa198", "#56d364", "#e3b341",
    "#79c0ff", "#d2a8ff", "#56d4dd", "#f0f6fc",
]

LIGHT_PALETTE = [
    "#000000", "#c00000", "#008000", "#805000",
    "#0000c0", "#800080", "#008080", "#c0c0c0",
    "#606060", "#ff2020", "#00a800", "#b08000",
    "#2050ff", "#c020c0", "#00a0a0", "#ffffff",
]

COLOR_SCHEMES = [
    # 0: Windows 98 Classic (VGA DOS)
    {"name": "Win98 Classic", "fg": "#c0c0c0", "bg": "#000000", "palette": VGA_PALETTE},
    # 1: High Contrast White
    {"name": "High Contrast", "fg": "#ffffff", "bg": "#000000", "palette": VGA_PALETTE},
    # 2: Green Phosphor CRT
    {"name": "Green Phosphor", "fg": "#33ff33", "bg": "#001000", "palette": VGA_PALETTE},
    # 3: Amber Phosphor CRT
    {"name": "Amber CRT", "fg": "#ffb000", "bg": "#140a00", "palette": VGA_PALETTE},
    # 4: Classic Blue (BIOS / DOS)
    {"name": "Classic Blue", "fg": "#e8e8e8", "bg": "#000080", "palette": VGA_PALETTE},
    # 5: Modern Dark
    {"name": "Modern Dark", "fg": "#e6edf3", "bg": "#0d1117", "palette": MODERN_PALETTE},
    # 6: Classic Light (Paper)
    {"name": "Classic Light", "fg": "#000000", "bg": "#ffffff", "palette": LIGHT_PALETTE},
]

DEFAULT_CFG = {
    "scheme": 0,
    "font_name": "DejaVu Sans Mono",
    "font_size": 11,
    "cursor_shape": 2,   # 0=block, 1=ibeam, 2=underline (classic DOS/Win98!)
    "cursor_blink": 1,   # 1=on, 0=off
    "show_scrollbar": 1,
    "use_custom_colors": 0,
    "custom_fg": 0xC0C0C0,  # 0x00RRGGBB
    "custom_bg": 0x000000,  # 0x00RRGGBB
}


def cfg_path() -> str:
    home = os.environ.get("WIN98_DATA_DIR") or os.environ.get("HOME") or os.path.expanduser("~")
    return os.path.join(home, ".config", "win98-portal", "terminal.json")


def load_cfg() -> dict:
    cfg = dict(DEFAULT_CFG)
    p = cfg_path()
    if os.path.isfile(p):
        try:
            with open(p, "r", encoding="utf-8") as f:
                doc = json.load(f)
            if isinstance(doc, dict):
                cfg["scheme"] = max(0, min(len(COLOR_SCHEMES) - 1, int(doc.get("scheme", cfg["scheme"]))))
                fn = str(doc.get("font_name", cfg["font_name"])).strip()
                if fn:
                    cfg["font_name"] = fn[:47]
                cfg["font_size"] = max(7, min(32, int(doc.get("font_size", cfg["font_size"]))))
                cfg["cursor_shape"] = max(0, min(2, int(doc.get("cursor_shape", cfg["cursor_shape"]))))
                cfg["cursor_blink"] = 1 if doc.get("cursor_blink", cfg["cursor_blink"]) else 0
                cfg["show_scrollbar"] = 1 if doc.get("show_scrollbar", cfg["show_scrollbar"]) else 0
                cfg["use_custom_colors"] = 1 if doc.get("use_custom_colors", cfg["use_custom_colors"]) else 0
                cfg["custom_fg"] = int(doc.get("custom_fg", cfg["custom_fg"])) & 0xFFFFFF
                cfg["custom_bg"] = int(doc.get("custom_bg", cfg["custom_bg"])) & 0xFFFFFF
        except Exception:
            pass
    return cfg


def save_cfg(cfg: dict) -> None:
    p = cfg_path()
    try:
        os.makedirs(os.path.dirname(p), exist_ok=True)
        tmp = f"{p}.tmp.{os.getpid()}"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(cfg, f, indent=2)
        os.replace(tmp, p)
    except OSError:
        pass


# =============================================================================
# GTK3 + libvte-2.91 ctypes Bindings (Zero Python GI dependency!)
# =============================================================================
c_void_p = ctypes.c_void_p
c_char_p = ctypes.c_char_p
c_int = ctypes.c_int
c_uint = ctypes.c_uint
c_ulong = ctypes.c_ulong
c_double = ctypes.c_double
c_size_t = ctypes.c_size_t


class GdkRGBA(ctypes.Structure):
    _fields_ = [
        ("red", c_double),
        ("green", c_double),
        ("blue", c_double),
        ("alpha", c_double),
    ]


class GdkEventKey(ctypes.Structure):
    _fields_ = [
        ("type", c_int),
        ("window", c_void_p),
        ("send_event", ctypes.c_int8),
        ("time", ctypes.c_uint32),
        ("state", c_uint),
        ("keyval", c_uint),
        ("length", c_int),
        ("string", c_char_p),
        ("hardware_keycode", ctypes.c_uint16),
        ("group", ctypes.c_uint8),
        ("is_modifier", c_uint),
    ]


class GdkEventButton(ctypes.Structure):
    _fields_ = [
        ("type", c_int),
        ("window", c_void_p),
        ("send_event", ctypes.c_int8),
        ("time", ctypes.c_uint32),
        ("x", c_double),
        ("y", c_double),
        ("axes", c_void_p),
        ("state", c_uint),
        ("button", c_uint),
        ("device", c_void_p),
        ("x_root", c_double),
        ("y_root", c_double),
    ]


def rgba_from_hex(hx: str) -> GdkRGBA:
    s = hx.lstrip("#")
    r = int(s[0:2], 16) / 255.0
    g = int(s[2:4], 16) / 255.0
    b = int(s[4:6], 16) / 255.0
    return GdkRGBA(r, g, b, 1.0)


def rgba_from_rgb24(rgb: int) -> GdkRGBA:
    r = ((rgb >> 16) & 0xFF) / 255.0
    g = ((rgb >> 8) & 0xFF) / 255.0
    b = (rgb & 0xFF) / 255.0
    return GdkRGBA(r, g, b, 1.0)


class PortalVteApp:
    def __init__(self, exec_cmd: list[str] | None, ctrl_sock_path: str, evt_sock_path: str = ""):
        self.exec_cmd = exec_cmd
        self.ctrl_sock_path = ctrl_sock_path
        self.evt_sock_path = evt_sock_path
        self.hosted_win32 = bool(ctrl_sock_path or evt_sock_path)
        self.cfg = load_cfg()
        self.cfg_lock = threading.Lock()
        self._callbacks = []
        self._evt_sock = None
        self._last_scroll_tuple = None
        self._rbtn_ctx_pending = False

        self.gtk = ctypes.CDLL("libgtk-3.so.0")
        self.vte = ctypes.CDLL("libvte-2.91.so.0")
        self.pango = ctypes.CDLL("libpango-1.0.so.0")
        self.gobj = ctypes.CDLL("libgobject-2.0.so.0")
        self.glib = ctypes.CDLL("libglib-2.0.so.0")
        self._bind_symbols()

        self.win = None
        self.vte_w = None
        self.vadj = None
        self.sb_w = None

    def _bind_symbols(self) -> None:
        g, v, p, go, gl = self.gtk, self.vte, self.pango, self.gobj, self.glib
        g.gtk_init.argtypes = [c_void_p, c_void_p]
        g.gtk_main.argtypes = []
        g.gtk_main_quit.argtypes = []
        g.gtk_window_new.argtypes = [c_int]
        g.gtk_window_new.restype = c_void_p
        g.gtk_window_set_title.argtypes = [c_void_p, c_char_p]
        g.gtk_window_set_icon_name.argtypes = [c_void_p, c_char_p]
        g.gtk_window_set_default_size.argtypes = [c_void_p, c_int, c_int]
        g.gtk_box_new.argtypes = [c_int, c_int]
        g.gtk_box_new.restype = c_void_p
        g.gtk_box_pack_start.argtypes = [c_void_p, c_void_p, c_int, c_int, c_uint]
        g.gtk_container_add.argtypes = [c_void_p, c_void_p]
        g.gtk_scrollbar_new.argtypes = [c_int, c_void_p]
        g.gtk_scrollbar_new.restype = c_void_p
        g.gtk_scrollable_get_vadjustment.argtypes = [c_void_p]
        g.gtk_scrollable_get_vadjustment.restype = c_void_p
        g.gtk_adjustment_get_lower.argtypes = [c_void_p]
        g.gtk_adjustment_get_lower.restype = c_double
        g.gtk_adjustment_get_upper.argtypes = [c_void_p]
        g.gtk_adjustment_get_upper.restype = c_double
        g.gtk_adjustment_get_page_size.argtypes = [c_void_p]
        g.gtk_adjustment_get_page_size.restype = c_double
        g.gtk_adjustment_get_value.argtypes = [c_void_p]
        g.gtk_adjustment_get_value.restype = c_double
        g.gtk_adjustment_set_value.argtypes = [c_void_p, c_double]
        g.gtk_widget_show_all.argtypes = [c_void_p]
        g.gtk_widget_set_visible.argtypes = [c_void_p, c_int]

        v.vte_terminal_new.argtypes = []
        v.vte_terminal_new.restype = c_void_p
        v.vte_terminal_set_size.argtypes = [c_void_p, ctypes.c_long, ctypes.c_long]
        v.vte_terminal_set_scrollback_lines.argtypes = [c_void_p, ctypes.c_long]
        v.vte_terminal_set_bold_is_bright.argtypes = [c_void_p, c_int]
        v.vte_terminal_set_audible_bell.argtypes = [c_void_p, c_int]
        v.vte_terminal_set_font.argtypes = [c_void_p, c_void_p]
        v.vte_terminal_set_font_scale.argtypes = [c_void_p, c_double]
        v.vte_terminal_get_font_scale.argtypes = [c_void_p]
        v.vte_terminal_get_font_scale.restype = c_double
        v.vte_terminal_set_colors.argtypes = [
            c_void_p, ctypes.POINTER(GdkRGBA), ctypes.POINTER(GdkRGBA),
            ctypes.POINTER(GdkRGBA), c_size_t,
        ]
        v.vte_terminal_set_cursor_shape.argtypes = [c_void_p, c_int]
        v.vte_terminal_set_cursor_blink_mode.argtypes = [c_void_p, c_int]
        v.vte_terminal_copy_clipboard_format.argtypes = [c_void_p, c_int]
        v.vte_terminal_get_has_selection.argtypes = [c_void_p]
        v.vte_terminal_get_has_selection.restype = c_int
        v.vte_terminal_paste_clipboard.argtypes = [c_void_p]
        v.vte_terminal_reset.argtypes = [c_void_p, c_int, c_int]
        v.vte_terminal_feed_child.argtypes = [c_void_p, c_char_p, ctypes.c_ssize_t]
        v.vte_terminal_get_window_title.argtypes = [c_void_p]
        v.vte_terminal_get_window_title.restype = c_char_p
        v.vte_terminal_spawn_async.argtypes = [
            c_void_p, c_int, c_char_p, ctypes.POINTER(c_char_p), ctypes.POINTER(c_char_p),
            c_int, c_void_p, c_void_p, c_void_p, c_int, c_void_p, c_void_p, c_void_p,
        ]

        p.pango_font_description_from_string.argtypes = [c_char_p]
        p.pango_font_description_from_string.restype = c_void_p
        p.pango_font_description_free.argtypes = [c_void_p]

        go.g_signal_connect_data.argtypes = [c_void_p, c_char_p, c_void_p, c_void_p, c_void_p, c_int]
        go.g_signal_connect_data.restype = c_ulong

        self.IDLE_CB = ctypes.CFUNCTYPE(c_int, c_void_p)
        gl.g_idle_add.argtypes = [self.IDLE_CB, c_void_p]
        gl.g_idle_add.restype = c_uint

    def apply_cfg_to_vte(self) -> None:
        with self.cfg_lock:
            c = dict(self.cfg)
        sch = COLOR_SCHEMES[c["scheme"] % len(COLOR_SCHEMES)]
        fg = rgba_from_rgb24(c["custom_fg"]) if c["use_custom_colors"] else rgba_from_hex(sch["fg"])
        bg = rgba_from_rgb24(c["custom_bg"]) if c["use_custom_colors"] else rgba_from_hex(sch["bg"])
        pal_arr = (GdkRGBA * 16)(*(rgba_from_hex(h) for h in sch["palette"]))
        self.vte.vte_terminal_set_colors(self.vte_w, ctypes.byref(fg), ctypes.byref(bg), pal_arr, 16)

        fdesc_str = f"{c['font_name']} {c['font_size']}".encode("utf-8")
        fd = self.pango.pango_font_description_from_string(fdesc_str)
        if fd:
            self.vte.vte_terminal_set_font(self.vte_w, fd)
            self.pango.pango_font_description_free(fd)

        self.vte.vte_terminal_set_cursor_shape(self.vte_w, int(c["cursor_shape"]))
        # VTE_CURSOR_BLINK_ON = 1, VTE_CURSOR_BLINK_OFF = 2
        self.vte.vte_terminal_set_cursor_blink_mode(self.vte_w, 1 if c["cursor_blink"] else 2)
        if self.sb_w:
            self.gtk.gtk_widget_set_visible(self.sb_w, 1 if c["show_scrollbar"] else 0)

    def _run_on_main(self, fn) -> None:
        def _tramp(_ud):
            try:
                fn()
            finally:
                try:
                    self._callbacks.remove(cb)
                except ValueError:
                    pass
            return 0  # G_SOURCE_REMOVE
        cb = self.IDLE_CB(_tramp)
        self._callbacks.append(cb)
        self.glib.g_idle_add(cb, None)

    def _emit_evt(self, msg: str) -> None:
        if not self.evt_sock_path:
            return
        try:
            if self._evt_sock is None:
                self._evt_sock = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
                self._evt_sock.setblocking(False)
            self._evt_sock.sendto(msg.encode("utf-8"), self.evt_sock_path)
        except OSError:
            pass

    def _emit_scroll_state(self, force: bool = False) -> None:
        if not self.vadj or not self.evt_sock_path:
            return
        lo = int(round(self.gtk.gtk_adjustment_get_lower(self.vadj)))
        hi = int(round(self.gtk.gtk_adjustment_get_upper(self.vadj)))
        pg = max(1, int(round(self.gtk.gtk_adjustment_get_page_size(self.vadj))))
        val = int(round(self.gtk.gtk_adjustment_get_value(self.vadj)))
        nmax = max(lo, hi - 1)
        max_pos = max(lo, nmax - pg + 1)
        val = max(lo, min(max_pos, val))
        st = (lo, nmax, pg, val)
        if force or st != self._last_scroll_tuple:
            self._last_scroll_tuple = st
            self._emit_evt(f"SCROLL\t{lo}\t{nmax}\t{pg}\t{val}\n")

    def _set_scroll_row(self, row: int) -> None:
        if not self.vadj:
            return
        lo = self.gtk.gtk_adjustment_get_lower(self.vadj)
        hi = self.gtk.gtk_adjustment_get_upper(self.vadj)
        pg = max(1.0, self.gtk.gtk_adjustment_get_page_size(self.vadj))
        max_pos = max(lo, hi - pg)
        target = max(lo, min(max_pos, float(row)))
        self.gtk.gtk_adjustment_set_value(self.vadj, target)

    def _do_zoom(self, delta: float | None) -> None:
        if delta is None:
            self.vte.vte_terminal_set_font_scale(self.vte_w, 1.0)
        else:
            cur = self.vte.vte_terminal_get_font_scale(self.vte_w)
            nxt = max(0.5, min(2.5, round(cur + delta, 2)))
            self.vte.vte_terminal_set_font_scale(self.vte_w, nxt)

    def handle_ctrl_line(self, line: str) -> str:
        parts = line.strip().split("\t")
        cmd = parts[0].upper() if parts else ""
        if cmd == "GET_CFG":
            with self.cfg_lock:
                return "OK " + json.dumps(self.cfg) + "\n"
        if cmd == "COPY":
            self._run_on_main(lambda: self.vte.vte_terminal_copy_clipboard_format(self.vte_w, 1))
            return "OK\n"
        if cmd == "PASTE":
            self._run_on_main(lambda: self.vte.vte_terminal_paste_clipboard(self.vte_w))
            return "OK\n"
        if cmd == "CLEAR":
            def _clr():
                self.vte.vte_terminal_reset(self.vte_w, 1, 1)
                self.vte.vte_terminal_feed_child(self.vte_w, b"\x0c", 1)
            self._run_on_main(_clr)
            return "OK\n"
        if cmd == "ZOOM_IN":
            self._run_on_main(lambda: self._do_zoom(0.1))
            return "OK\n"
        if cmd == "ZOOM_OUT":
            self._run_on_main(lambda: self._do_zoom(-0.1))
            return "OK\n"
        if cmd == "ZOOM_RESET":
            self._run_on_main(lambda: self._do_zoom(None))
            return "OK\n"
        if cmd == "SET_SCHEME" and len(parts) >= 2:
            idx = max(0, min(len(COLOR_SCHEMES) - 1, int(parts[1])))
            with self.cfg_lock:
                self.cfg["scheme"] = idx
                self.cfg["use_custom_colors"] = 0
                save_cfg(self.cfg)
            self._run_on_main(self.apply_cfg_to_vte)
            return "OK\n"
        if cmd == "SET_FONT_NAME" and len(parts) >= 2 and parts[1].strip():
            with self.cfg_lock:
                self.cfg["font_name"] = parts[1].strip()[:47]
                save_cfg(self.cfg)
            self._run_on_main(self.apply_cfg_to_vte)
            return "OK\n"
        if cmd == "SET_FONT_SIZE" and len(parts) >= 2:
            sz = max(7, min(32, int(parts[1])))
            with self.cfg_lock:
                self.cfg["font_size"] = sz
                save_cfg(self.cfg)
            self._run_on_main(self.apply_cfg_to_vte)
            return "OK\n"
        if cmd in ("SET_CUSTOM_FG", "SET_CUSTOM_BG") and len(parts) >= 2:
            rgb = int(parts[1], 16) & 0xFFFFFF
            with self.cfg_lock:
                if not self.cfg["use_custom_colors"]:
                    sch = COLOR_SCHEMES[self.cfg["scheme"] % len(COLOR_SCHEMES)]
                    self.cfg["custom_fg"] = int(sch["fg"].lstrip("#"), 16)
                    self.cfg["custom_bg"] = int(sch["bg"].lstrip("#"), 16)
                if cmd == "SET_CUSTOM_FG":
                    self.cfg["custom_fg"] = rgb
                else:
                    self.cfg["custom_bg"] = rgb
                self.cfg["use_custom_colors"] = 1
                save_cfg(self.cfg)
            self._run_on_main(self.apply_cfg_to_vte)
            return "OK\n"
        if cmd == "SET_CURSOR" and len(parts) >= 3:
            sh = max(0, min(2, int(parts[1])))
            bl = 1 if int(parts[2]) else 0
            with self.cfg_lock:
                self.cfg["cursor_shape"] = sh
                self.cfg["cursor_blink"] = bl
                save_cfg(self.cfg)
            self._run_on_main(self.apply_cfg_to_vte)
            return "OK\n"
        if cmd == "SET_SCROLLBAR" and len(parts) >= 2:
            vis = 1 if int(parts[1]) else 0
            with self.cfg_lock:
                self.cfg["show_scrollbar"] = vis
                save_cfg(self.cfg)
            self._run_on_main(self.apply_cfg_to_vte)
            return "OK\n"
        if cmd == "SET_SCROLL" and len(parts) >= 2:
            row = int(parts[1])
            self._run_on_main(lambda r=row: self._set_scroll_row(r))
            return "OK\n"
        return "ERR unknown\n"

    def _ctrl_loop(self) -> None:
        if not self.ctrl_sock_path:
            return
        try:
            sdir = os.path.dirname(self.ctrl_sock_path)
            if sdir:
                os.makedirs(sdir, exist_ok=True)
            os.unlink(self.ctrl_sock_path)
        except OSError:
            pass
        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            srv.bind(self.ctrl_sock_path)
            os.chmod(self.ctrl_sock_path, 0o600)
            srv.listen(8)
        except OSError:
            return
        while True:
            try:
                c, _ = srv.accept()
                with c:
                    c.settimeout(2.0)
                    raw = c.recv(1024).decode("utf-8", errors="replace").strip()
                    if raw:
                        resp = self.handle_ctrl_line(raw)
                        c.sendall(resp.encode("utf-8"))
            except OSError:
                break

    def run(self) -> int:
        # Clean shell environment before spawning child PTY
        os.environ.pop("BASH_XTRACEFD", None)
        os.environ.pop("PS4", None)
        os.environ["TERM"] = "xterm-256color"
        os.environ["COLORTERM"] = "truecolor"
        os.environ["GDK_BACKEND"] = "x11"
        os.environ["GTK_CSD"] = "0"

        self.gtk.gtk_init(None, None)
        self.win = self.gtk.gtk_window_new(0)  # GTK_WINDOW_TOPLEVEL
        self.gtk.gtk_window_set_title(self.win, b"Linux Terminal (Host)")
        self.gtk.gtk_window_set_icon_name(self.win, b"utilities-terminal")

        box = self.gtk.gtk_box_new(0, 0)  # GTK_ORIENTATION_HORIZONTAL
        self.vte_w = self.vte.vte_terminal_new()
        self.vte.vte_terminal_set_size(self.vte_w, 90, 28)
        self.vte.vte_terminal_set_scrollback_lines(self.vte_w, 10000)
        self.vte.vte_terminal_set_bold_is_bright(self.vte_w, 1)
        self.vte.vte_terminal_set_audible_bell(self.vte_w, 0)

        self.vadj = self.gtk.gtk_scrollable_get_vadjustment(self.vte_w)
        self.gtk.gtk_box_pack_start(box, self.vte_w, 1, 1, 0)
        if not self.hosted_win32:
            # Standalone fallback outside Portal98 keeps a GTK scrollbar; under Win98SE
            # PORTAL98.EXE renders a genuine native Win32 WS_VSCROLL scrollbar!
            self.sb_w = self.gtk.gtk_scrollbar_new(1, self.vadj)  # GTK_ORIENTATION_VERTICAL
            self.gtk.gtk_box_pack_start(box, self.sb_w, 0, 0, 0)
        self.gtk.gtk_container_add(self.win, box)

        # Connect signals (keep strong references so ctypes closures are never GC'd!)
        DESTROY_CB = ctypes.CFUNCTYPE(None, c_void_p, c_void_p)
        EXIT_CB = ctypes.CFUNCTYPE(None, c_void_p, c_int, c_void_p)
        KEY_CB = ctypes.CFUNCTYPE(c_int, c_void_p, ctypes.POINTER(GdkEventKey), c_void_p)
        BTN_CB = ctypes.CFUNCTYPE(c_int, c_void_p, ctypes.POINTER(GdkEventButton), c_void_p)

        def on_destroy(_w, _ud):
            self.gtk.gtk_main_quit()

        def on_child_exit(_w, _status, _ud):
            self.gtk.gtk_main_quit()

        def on_title_changed(_w, _ud):
            t = self.vte.vte_terminal_get_window_title(self.vte_w)
            if t:
                self.gtk.gtk_window_set_title(self.win, t)

        def on_adj_changed(_adj, _ud):
            self._emit_scroll_state(force=False)

        def on_btn_press_after(_w, ev_p, _ud):
            # Runs via G_CONNECT_AFTER (2): only fires when VteTerminal did NOT consume
            # the right-click for a TUI mouse-tracking app (or when Shift bypasses TUI capture).
            if not ev_p or not self.evt_sock_path:
                return 0
            if ev_p.contents.button == 3:
                self._rbtn_ctx_pending = True
                return 1
            return 0

        def on_btn_release(_w, ev_p, _ud):
            if not ev_p or not self.evt_sock_path:
                return 0
            if ev_p.contents.button == 3 and self._rbtn_ctx_pending:
                self._rbtn_ctx_pending = False
                has_sel = 1 if self.vte.vte_terminal_get_has_selection(self.vte_w) else 0
                cx = int(round(ev_p.contents.x))
                cy = int(round(ev_p.contents.y))
                self._emit_evt(f"CTXMENU\t{has_sel}\t{cx}\t{cy}\n")
                return 1
            return 0

        def on_key_press(_w, ev_p, _ud):
            if not ev_p:
                return 0
            st = ev_p.contents.state
            kv = ev_p.contents.keyval
            ctrl = bool(st & 0x04)
            shift = bool(st & 0x01)
            if ctrl and shift and kv in (0x43, 0x63):  # Ctrl+Shift+C
                self.vte.vte_terminal_copy_clipboard_format(self.vte_w, 1)
                return 1
            if ctrl and shift and kv in (0x56, 0x76):  # Ctrl+Shift+V
                self.vte.vte_terminal_paste_clipboard(self.vte_w)
                return 1
            if ctrl and kv in (0x2B, 0x3D, 0xFFAB):    # Ctrl++ / Ctrl+=
                self._do_zoom(0.1)
                return 1
            if ctrl and kv in (0x2D, 0xFFAD):          # Ctrl+-
                self._do_zoom(-0.1)
                return 1
            if ctrl and kv in (0x30, 0xFFB0):          # Ctrl+0
                self._do_zoom(None)
                return 1
            return 0

        cb_destroy = DESTROY_CB(on_destroy)
        cb_exit = EXIT_CB(on_child_exit)
        cb_title = DESTROY_CB(on_title_changed)
        cb_key = KEY_CB(on_key_press)
        cb_adj = DESTROY_CB(on_adj_changed)
        cb_bp = BTN_CB(on_btn_press_after)
        cb_br = BTN_CB(on_btn_release)
        self._callbacks.extend([cb_destroy, cb_exit, cb_title, cb_key, cb_adj, cb_bp, cb_br])

        self.gobj.g_signal_connect_data(self.win, b"destroy", cb_destroy, None, None, 0)
        self.gobj.g_signal_connect_data(self.vte_w, b"child-exited", cb_exit, None, None, 0)
        self.gobj.g_signal_connect_data(self.vte_w, b"window-title-changed", cb_title, None, None, 0)
        self.gobj.g_signal_connect_data(self.vte_w, b"key-press-event", cb_key, None, None, 0)
        if self.vadj and self.evt_sock_path:
            self.gobj.g_signal_connect_data(self.vadj, b"changed", cb_adj, None, None, 0)
            self.gobj.g_signal_connect_data(self.vadj, b"value-changed", cb_adj, None, None, 0)
        if self.evt_sock_path:
            self.gobj.g_signal_connect_data(self.vte_w, b"button-press-event", cb_bp, None, None, 2)  # G_CONNECT_AFTER
            self.gobj.g_signal_connect_data(self.vte_w, b"button-release-event", cb_br, None, None, 0)

        self.apply_cfg_to_vte()
        self.gtk.gtk_widget_show_all(self.win)
        if self.sb_w:
            with self.cfg_lock:
                sb_vis = 1 if self.cfg["show_scrollbar"] else 0
            self.gtk.gtk_widget_set_visible(self.sb_w, sb_vis)
        self._emit_scroll_state(force=True)

        # Resolve user home & shell cleanly
        try:
            pw = pwd.getpwuid(os.getuid())
            pw_home, pw_shell = pw.pw_dir, pw.pw_shell
        except KeyError:
            pw_home, pw_shell = "/", "/bin/bash"
        home = os.environ.get("WIN98_DATA_DIR") or os.environ.get("HOME") or pw_home or "/"
        if not os.path.isdir(home):
            home = pw_home if os.path.isdir(pw_home) else "/"
        shell = os.environ.get("SHELL") or pw_shell or "/bin/bash"
        if not os.path.isfile(shell):
            shell = "/bin/bash" if os.path.isfile("/bin/bash") else "/bin/sh"

        argv_list = self.exec_cmd if self.exec_cmd else [shell]
        argv_c = (c_char_p * (len(argv_list) + 1))(*(a.encode("utf-8") for a in argv_list), None)
        self.vte.vte_terminal_spawn_async(
            self.vte_w, 0, home.encode("utf-8"), argv_c, None,
            0, None, None, None, -1, None, None, None,
        )

        if self.ctrl_sock_path:
            threading.Thread(target=self._ctrl_loop, daemon=True).start()

        try:
            self.gtk.gtk_main()
        finally:
            if self.ctrl_sock_path:
                try:
                    os.unlink(self.ctrl_sock_path)
                except OSError:
                    pass
        return 0


def main(argv: list[str]) -> int:
    exec_cmd: list[str] | None = None
    ctrl_sock = os.environ.get("PORTAL_TERM_SOCK", "")
    evt_sock = os.environ.get("PORTAL_TERM_EVT_SOCK", "")
    i = 1
    while i < len(argv):
        if argv[i] == "--ctrl-sock" and i + 1 < len(argv):
            ctrl_sock = argv[i + 1]
            i += 2
        elif argv[i] == "--evt-sock" and i + 1 < len(argv):
            evt_sock = argv[i + 1]
            i += 2
        elif argv[i] == "-e" and i + 1 < len(argv):
            exec_cmd = argv[i + 1 :]
            break
        else:
            i += 1
    app = PortalVteApp(exec_cmd, ctrl_sock, evt_sock)
    return app.run()


if __name__ == "__main__":
    sys.exit(main(sys.argv))
