#!/usr/bin/env python3
"""
/usr/local/bin/win98-portal-test
Self-contained Stage-3 GPU DMA-BUF / Stage-2 IVSHMEM Portal Verification Window.

Launched from Windows 98 SE via `C:\\TOOLS\\PORTAL98.EXE "win98-portal-test"`
(or directly from VIRTIO98.EXE's "Test Portal Window" button). Uses only
standard Python 3 + libX11 + libcairo (already in the appliance runtime — zero
extra packages!) to display:
  - Active Portal transport badge: STAGE-3 GPU ZERO-COPY DMA-BUF vs STAGE-2 IVSHMEM FALLBACK
  - Live host GPU, DRM driver, VirGL, PipeWire audio, and RAM telemetry
  - Smooth 60 FPS animated pacing bar & live FPS counter (visual VSync/DMA-BUF check)
  - Interactive Click Test button, live Keyboard Scancode Echo, Resize proof & Graceful Close
"""
import ctypes
import ctypes.util
import math
import os
import select
import signal
import sys
import time

X11 = ctypes.CDLL(ctypes.util.find_library("X11") or "libX11.so.6")
CAIRO = ctypes.CDLL(ctypes.util.find_library("cairo") or "libcairo.so.2")

Window = ctypes.c_ulong
Atom = ctypes.c_ulong
Bool = ctypes.c_int

ExposureMask = 1 << 15
KeyPressMask = 1 << 0
ButtonPressMask = 1 << 2
StructureNotifyMask = 1 << 17

KeyPress = 2
ButtonPress = 4
Expose = 12
ConfigureNotify = 22
ClientMessage = 33

CAIRO_FORMAT_ARGB32 = 0
CAIRO_FONT_SLANT_NORMAL = 0
CAIRO_FONT_WEIGHT_NORMAL = 0
CAIRO_FONT_WEIGHT_BOLD = 1


class XAnyEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int), ("serial", ctypes.c_ulong),
        ("send_event", Bool), ("display", ctypes.c_void_p), ("window", Window),
    ]


class XKeyEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int), ("serial", ctypes.c_ulong),
        ("send_event", Bool), ("display", ctypes.c_void_p),
        ("window", Window), ("root", Window), ("subwindow", Window),
        ("time", ctypes.c_ulong), ("x", ctypes.c_int), ("y", ctypes.c_int),
        ("x_root", ctypes.c_int), ("y_root", ctypes.c_int),
        ("state", ctypes.c_uint), ("keycode", ctypes.c_uint), ("same_screen", Bool),
    ]


class XButtonEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int), ("serial", ctypes.c_ulong),
        ("send_event", Bool), ("display", ctypes.c_void_p),
        ("window", Window), ("root", Window), ("subwindow", Window),
        ("time", ctypes.c_ulong), ("x", ctypes.c_int), ("y", ctypes.c_int),
        ("x_root", ctypes.c_int), ("y_root", ctypes.c_int),
        ("state", ctypes.c_uint), ("button", ctypes.c_uint), ("same_screen", Bool),
    ]


class XConfigureEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int), ("serial", ctypes.c_ulong),
        ("send_event", Bool), ("display", ctypes.c_void_p),
        ("event", Window), ("window", Window),
        ("x", ctypes.c_int), ("y", ctypes.c_int),
        ("width", ctypes.c_int), ("height", ctypes.c_int),
        ("border_width", ctypes.c_int), ("above", Window),
        ("override_redirect", Bool),
    ]


class XClientMessageData(ctypes.Union):
    _fields_ = [("b", ctypes.c_char * 20), ("s", ctypes.c_short * 10), ("l", ctypes.c_long * 5)]


class XClientMessageEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int), ("serial", ctypes.c_ulong),
        ("send_event", Bool), ("display", ctypes.c_void_p),
        ("window", Window), ("message_type", Atom),
        ("format", ctypes.c_int), ("data", XClientMessageData),
    ]


class XEvent(ctypes.Union):
    _fields_ = [
        ("type", ctypes.c_int),
        ("xany", XAnyEvent),
        ("xkey", XKeyEvent),
        ("xbutton", XButtonEvent),
        ("xconfigure", XConfigureEvent),
        ("xclient", XClientMessageEvent),
        ("pad", ctypes.c_long * 24),
    ]


# X11 bindings
X11.XOpenDisplay.argtypes = [ctypes.c_char_p]
X11.XOpenDisplay.restype = ctypes.c_void_p
X11.XDefaultScreen.argtypes = [ctypes.c_void_p]
X11.XDefaultScreen.restype = ctypes.c_int
X11.XRootWindow.argtypes = [ctypes.c_void_p, ctypes.c_int]
X11.XRootWindow.restype = Window
X11.XDefaultVisual.argtypes = [ctypes.c_void_p, ctypes.c_int]
X11.XDefaultVisual.restype = ctypes.c_void_p
X11.XConnectionNumber.argtypes = [ctypes.c_void_p]
X11.XConnectionNumber.restype = ctypes.c_int
X11.XCreateSimpleWindow.argtypes = [
    ctypes.c_void_p, Window, ctypes.c_int, ctypes.c_int,
    ctypes.c_uint, ctypes.c_uint, ctypes.c_uint, ctypes.c_ulong, ctypes.c_ulong,
]
X11.XCreateSimpleWindow.restype = Window
X11.XStoreName.argtypes = [ctypes.c_void_p, Window, ctypes.c_char_p]
X11.XSelectInput.argtypes = [ctypes.c_void_p, Window, ctypes.c_long]
X11.XInternAtom.argtypes = [ctypes.c_void_p, ctypes.c_char_p, Bool]
X11.XInternAtom.restype = Atom
X11.XSetWMProtocols.argtypes = [ctypes.c_void_p, Window, ctypes.POINTER(Atom), ctypes.c_int]
X11.XMapWindow.argtypes = [ctypes.c_void_p, Window]
X11.XPending.argtypes = [ctypes.c_void_p]
X11.XPending.restype = ctypes.c_int
X11.XNextEvent.argtypes = [ctypes.c_void_p, ctypes.POINTER(XEvent)]
X11.XLookupString.argtypes = [
    ctypes.POINTER(XKeyEvent), ctypes.c_char_p, ctypes.c_int,
    ctypes.POINTER(ctypes.c_ulong), ctypes.c_void_p,
]
X11.XLookupString.restype = ctypes.c_int
X11.XFlush.argtypes = [ctypes.c_void_p]
X11.XCloseDisplay.argtypes = [ctypes.c_void_p]

# Cairo bindings
CAIRO.cairo_xlib_surface_create.argtypes = [ctypes.c_void_p, Window, ctypes.c_void_p, ctypes.c_int, ctypes.c_int]
CAIRO.cairo_xlib_surface_create.restype = ctypes.c_void_p
CAIRO.cairo_xlib_surface_set_size.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int]
CAIRO.cairo_image_surface_create.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_int]
CAIRO.cairo_image_surface_create.restype = ctypes.c_void_p
CAIRO.cairo_create.argtypes = [ctypes.c_void_p]
CAIRO.cairo_create.restype = ctypes.c_void_p
CAIRO.cairo_destroy.argtypes = [ctypes.c_void_p]
CAIRO.cairo_surface_destroy.argtypes = [ctypes.c_void_p]
CAIRO.cairo_surface_flush.argtypes = [ctypes.c_void_p]
CAIRO.cairo_set_source_rgb.argtypes = [ctypes.c_void_p, ctypes.c_double, ctypes.c_double, ctypes.c_double]
CAIRO.cairo_set_source_rgba.argtypes = [ctypes.c_void_p, ctypes.c_double, ctypes.c_double, ctypes.c_double, ctypes.c_double]
CAIRO.cairo_set_source_surface.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_double, ctypes.c_double]
CAIRO.cairo_rectangle.argtypes = [ctypes.c_void_p, ctypes.c_double, ctypes.c_double, ctypes.c_double, ctypes.c_double]
CAIRO.cairo_fill.argtypes = [ctypes.c_void_p]
CAIRO.cairo_stroke.argtypes = [ctypes.c_void_p]
CAIRO.cairo_paint.argtypes = [ctypes.c_void_p]
CAIRO.cairo_set_line_width.argtypes = [ctypes.c_void_p, ctypes.c_double]
CAIRO.cairo_select_font_face.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int, ctypes.c_int]
CAIRO.cairo_set_font_size.argtypes = [ctypes.c_void_p, ctypes.c_double]
CAIRO.cairo_move_to.argtypes = [ctypes.c_void_p, ctypes.c_double, ctypes.c_double]
CAIRO.cairo_show_text.argtypes = [ctypes.c_void_p, ctypes.c_char_p]


def read_host_state():
    st = {}
    try:
        with open("/run/win98-appliance/state.env", "r", encoding="utf-8", errors="replace") as f:
            for line in f:
                line = line.strip()
                if "=" in line and not line.startswith("#"):
                    k, v = line.split("=", 1)
                    st[k.strip()] = v.strip().strip('"').strip("'")
    except OSError:
        pass
    try:
        with open("/run/win98-appliance/host-gpu.txt", "r", encoding="utf-8", errors="replace") as f:
            st["GPU_NAME"] = f.readline().strip()
    except OSError:
        pass
    return st


def rounded_rect(cr, x, y, w, h):
    CAIRO.cairo_rectangle(cr, x, y, w, h)


def draw_text(cr, x, y, text, size=13.0, bold=False, rgb=(0.92, 0.94, 0.97)):
    CAIRO.cairo_select_font_face(
        cr, b"DejaVu Sans", CAIRO_FONT_SLANT_NORMAL,
        CAIRO_FONT_WEIGHT_BOLD if bold else CAIRO_FONT_WEIGHT_NORMAL,
    )
    CAIRO.cairo_set_font_size(cr, size)
    CAIRO.cairo_set_source_rgb(cr, *rgb)
    CAIRO.cairo_move_to(cr, x, y)
    CAIRO.cairo_show_text(cr, text.encode("utf-8", errors="replace"))


def main():
    running = [True]
    signal.signal(signal.SIGTERM, lambda *_: running.__setitem__(0, False))
    signal.signal(signal.SIGINT, lambda *_: running.__setitem__(0, False))

    dpy = X11.XOpenDisplay(None)
    if not dpy:
        sys.stderr.write("[win98-portal-test] Could not open X11 display\n")
        return 1

    scr = X11.XDefaultScreen(dpy)
    root = X11.XRootWindow(dpy, scr)
    vis = X11.XDefaultVisual(dpy, scr)
    w, h = 580, 410

    win = X11.XCreateSimpleWindow(dpy, root, 0, 0, w, h, 0, 0, 0x0D1117)
    X11.XStoreName(dpy, win, b"Win98SE Pure-VirtIO Portal Verification")
    X11.XSelectInput(dpy, win, ExposureMask | KeyPressMask | ButtonPressMask | StructureNotifyMask)

    wm_del = X11.XInternAtom(dpy, b"WM_DELETE_WINDOW", 0)
    wm_del_atom = Atom(wm_del)
    X11.XSetWMProtocols(dpy, win, ctypes.byref(wm_del_atom), 1)
    X11.XMapWindow(dpy, win)
    X11.XFlush(dpy)

    xlib_surf = CAIRO.cairo_xlib_surface_create(dpy, win, vis, w, h)
    back_surf = CAIRO.cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h)

    st = read_host_state()
    sw_gl = os.environ.get("LIBGL_ALWAYS_SOFTWARE", "") == "1"
    is_stage3 = (st.get("USE_STAGE3", "0") == "1") and not sw_gl

    if is_stage3:
        mode_title = "STAGE-3 GPU ZERO-COPY DMA-BUF ACTIVE"
        mode_sub = "Native Xwayland Glamor -> GLES3 Direct-Flip Compositor (0 guest pixel copies)"
        badge_rgb = (0.12, 0.55, 0.27)
    else:
        mode_title = "STAGE-2 IVSHMEM FALLBACK ACTIVE"
        mode_sub = "Software/Xvfb Portal over Shared Memory (Stage-3 GPU compositor inactive)"
        badge_rgb = (0.76, 0.52, 0.08)

    gpu_name = st.get("GPU_NAME") or "Host GPU (auto-detected)"
    gpu_drv = st.get("GPU_DRIVER") or "unknown"
    audio_drv = st.get("AUDIO_DRV") or "unknown"
    ram_mb = st.get("RAM_MB") or "?"
    fuse_ok = "ONLINE (/mnt/win98/C)" if st.get("FUSE_PID") else "WAITING"
    tray_ok = "ONLINE (port 9900)" if st.get("TRAYD_PID") else "WAITING"

    clicks = 0
    typed_buf = ""
    last_key_info = "Press any key to test scancode forwarding..."
    btn_test = (20, 348, 175, 38)
    btn_close = (445, 348, 115, 38)

    t0 = time.monotonic()
    fps_t0 = t0
    fps_frames = 0
    cur_fps = 60.0
    next_frame = t0
    xfd = X11.XConnectionNumber(dpy)
    ev = XEvent()

    while running[0]:
        while True:
            rem = next_frame - time.monotonic()
            if rem <= 0 and not X11.XPending(dpy):
                break
            if X11.XPending(dpy) or (rem > 0 and select.select([xfd], [], [], rem)[0]):
                while X11.XPending(dpy):
                    X11.XNextEvent(dpy, ctypes.byref(ev))
                    et = ev.type
                    if et == ClientMessage:
                        if (ev.xclient.data.l[0] & 0xFFFFFFFF) == (wm_del & 0xFFFFFFFF):
                            running[0] = False
                    elif et == ConfigureNotify:
                        nw, nh = max(320, ev.xconfigure.width), max(260, ev.xconfigure.height)
                        if nw != w or nh != h:
                            w, h = nw, nh
                            CAIRO.cairo_xlib_surface_set_size(xlib_surf, w, h)
                            CAIRO.cairo_surface_destroy(back_surf)
                            back_surf = CAIRO.cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h)
                    elif et == ButtonPress:
                        bx, by = ev.xbutton.x, ev.xbutton.y
                        bt_x, bt_y, bt_w, bt_h = 20, h - 56, 180, 36
                        bc_x, bc_y, bc_w, bc_h = w - 135, h - 56, 115, 36
                        if bt_x <= bx <= bt_x + bt_w and bt_y <= by <= bt_y + bt_h:
                            clicks += 1
                        elif bc_x <= bx <= bc_x + bc_w and bc_y <= by <= bc_y + bc_h:
                            running[0] = False
                    elif et == KeyPress:
                        buf = ctypes.create_string_buffer(32)
                        ks = ctypes.c_ulong(0)
                        n = X11.XLookupString(ctypes.byref(ev.xkey), buf, 31, ctypes.byref(ks), None)
                        kc = ev.xkey.keycode
                        if ks.value == 0xFF1B:  # Escape
                            running[0] = False
                        elif ks.value == 0xFF08:  # BackSpace
                            typed_buf = typed_buf[:-1]
                            last_key_info = f"keycode={kc} (BackSpace)"
                        elif n > 0:
                            ch = buf.value.decode("utf-8", errors="ignore")
                            if ch.isprintable():
                                typed_buf = (typed_buf + ch)[-36:]
                            last_key_info = f"keycode={kc} keysym=0x{ks.value:x}"
                        else:
                            last_key_info = f"keycode={kc} keysym=0x{ks.value:x}"
            else:
                break
            if not running[0]:
                break
        if not running[0]:
            break

        now = time.monotonic()
        next_frame = max(now + 0.016, next_frame + 0.0166)
        elapsed = now - t0
        fps_frames += 1
        if now - fps_t0 >= 0.5:
            cur_fps = fps_frames / (now - fps_t0)
            fps_frames = 0
            fps_t0 = now

        cr = CAIRO.cairo_create(back_surf)
        # Background
        CAIRO.cairo_set_source_rgb(cr, 0.055, 0.075, 0.105)
        CAIRO.cairo_paint(cr)

        # Header badge
        CAIRO.cairo_set_source_rgb(cr, *badge_rgb)
        rounded_rect(cr, 16, 14, w - 32, 62)
        CAIRO.cairo_fill(cr)
        draw_text(cr, 28, 40, mode_title, size=16.5, bold=True, rgb=(1.0, 1.0, 1.0))
        draw_text(cr, 28, 62, mode_sub, size=11.0, bold=False, rgb=(0.92, 0.97, 0.92))

        # Live Telemetry Panel
        CAIRO.cairo_set_source_rgb(cr, 0.095, 0.125, 0.165)
        rounded_rect(cr, 16, 88, w - 32, 126)
        CAIRO.cairo_fill(cr)
        rows = [
            ("Host GPU / Driver:", f"{gpu_name}  [{gpu_drv}]"),
            ("Audio / Guest RAM:", f"PipeWire ({audio_drv})  |  Guest RAM: {ram_mb} MB"),
            ("Filesystems & Tray:", f"FUSE C:\\ {fuse_ok}  |  Tray {tray_ok}"),
            ("Window & Pacing:", f"{w} x {h} px  |  Live Refresh: {cur_fps:4.1f} FPS  |  Resize me!"),
        ]
        ry = 112
        for k, v in rows:
            draw_text(cr, 28, ry, k, size=12.0, bold=True, rgb=(0.56, 0.76, 0.98))
            draw_text(cr, 170, ry, v, size=12.0, bold=False, rgb=(0.90, 0.93, 0.96))
            ry += 28

        # 60 FPS Smooth Motion / VSync Bar
        bar_x, bar_y, bar_w, bar_h = 16, 226, w - 32, 34
        CAIRO.cairo_set_source_rgb(cr, 0.095, 0.125, 0.165)
        rounded_rect(cr, bar_x, bar_y, bar_w, bar_h)
        CAIRO.cairo_fill(cr)
        pos = 0.5 + 0.5 * math.sin(elapsed * 2.4)
        pill_w = 88
        px = bar_x + 4 + pos * max(1, bar_w - pill_w - 8)
        CAIRO.cairo_set_source_rgb(cr, 0.18, 0.62, 0.98)
        rounded_rect(cr, px, bar_y + 4, pill_w, bar_h - 8)
        CAIRO.cairo_fill(cr)
        draw_text(cr, bar_x + 12, bar_y + 21, "Smooth Motion / VSync Test", size=11.0, bold=True, rgb=(0.82, 0.88, 0.95))

        # Keyboard Echo Box
        kb_y = 272
        CAIRO.cairo_set_source_rgb(cr, 0.08, 0.10, 0.13)
        rounded_rect(cr, 16, kb_y, w - 32, max(48, h - kb_y - 70))
        CAIRO.cairo_fill(cr)
        CAIRO.cairo_set_source_rgb(cr, 0.25, 0.35, 0.48)
        CAIRO.cairo_set_line_width(cr, 1.0)
        rounded_rect(cr, 16.5, kb_y + 0.5, w - 33, max(47, h - kb_y - 71))
        CAIRO.cairo_stroke(cr)
        draw_text(cr, 28, kb_y + 22, f"Keyboard Test:  {typed_buf}_", size=13.0, bold=True, rgb=(0.45, 0.92, 0.62))
        draw_text(cr, 28, kb_y + 44, last_key_info, size=11.0, bold=False, rgb=(0.68, 0.74, 0.82))

        # Bottom Buttons
        bt_x, bt_y, bt_w, bt_h = 20, h - 56, 180, 36
        CAIRO.cairo_set_source_rgb(cr, 0.16, 0.44, 0.78)
        rounded_rect(cr, bt_x, bt_y, bt_w, bt_h)
        CAIRO.cairo_fill(cr)
        draw_text(cr, bt_x + 16, bt_y + 23, f"Click Test ({clicks})", size=13.0, bold=True, rgb=(1.0, 1.0, 1.0))

        draw_text(cr, 218, bt_y + 22, "Drag, resize, or press Esc", size=11.5, bold=False, rgb=(0.66, 0.72, 0.80))

        bc_x, bc_y, bc_w, bc_h = w - 135, h - 56, 115, 36
        CAIRO.cairo_set_source_rgb(cr, 0.65, 0.22, 0.22)
        rounded_rect(cr, bc_x, bc_y, bc_w, bc_h)
        CAIRO.cairo_fill(cr)
        draw_text(cr, bc_x + 34, bc_y + 23, "Close", size=13.0, bold=True, rgb=(1.0, 1.0, 1.0))

        CAIRO.cairo_destroy(cr)

        # Blit double buffer -> X11 window
        cr_x = CAIRO.cairo_create(xlib_surf)
        CAIRO.cairo_set_source_surface(cr_x, back_surf, 0.0, 0.0)
        CAIRO.cairo_paint(cr_x)
        CAIRO.cairo_destroy(cr_x)
        CAIRO.cairo_surface_flush(xlib_surf)
        X11.XFlush(dpy)

    CAIRO.cairo_surface_destroy(back_surf)
    CAIRO.cairo_surface_destroy(xlib_surf)
    X11.XCloseDisplay(dpy)
    return 0


if __name__ == "__main__":
    sys.exit(main())
