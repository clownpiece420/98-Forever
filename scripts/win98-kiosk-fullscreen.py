#!/usr/bin/env python3
"""
/usr/local/bin/win98-kiosk-fullscreen
Lightweight zero-WM X11 SubstructureRedirect fullscreen kiosk enforcer for
Windows 98 SE Setup Mode and Stage-2 GTK fallback (zero Openbox / zero WM!).

Why this exists:
  QEMU `-display gtk,full-screen=on` requests `_NET_WM_STATE_FULLSCREEN` from an
  EWMH window manager. In raw `xinit` with no WM, GTK ignores fullscreen (leaving
  a small 640x480 window with a menubar in the top-left corner) and shrinks again
  whenever DOS/Win98 Setup switches between 720x400 text and 640x480 VGA modes.

This tiny helper advertises `_NET_WM_STATE_FULLSCREEN` via `_NET_SUPPORTED`,
pins every non-override-redirect top-level window edge-to-edge to the physical
root window (`0, 0, root_w, root_h`), blocks resize-shrink ConfigureRequests, and
keeps keyboard focus locked on the QEMU window.
"""
import ctypes
import ctypes.util
import os
import signal
import sys
import time

libx11_name = ctypes.util.find_library("X11") or "libX11.so.6"
X11 = ctypes.CDLL(libx11_name)

Window = ctypes.c_ulong
Atom = ctypes.c_ulong
Time = ctypes.c_ulong
Bool = ctypes.c_int

SubstructureNotifyMask = 1 << 19
SubstructureRedirectMask = 1 << 20
StructureNotifyMask = 1 << 17
PropertyChangeMask = 1 << 22

MapNotify = 19
MapRequest = 20
ConfigureNotify = 22
ConfigureRequest = 23
ClientMessage = 33

PropModeReplace = 0
XA_ATOM = 4
XA_WINDOW = 33
XA_STRING = 31
RevertToParent = 2
CurrentTime = 0
InputOutput = 1


class XWindowAttributes(ctypes.Structure):
    _fields_ = [
        ("x", ctypes.c_int), ("y", ctypes.c_int),
        ("width", ctypes.c_int), ("height", ctypes.c_int),
        ("border_width", ctypes.c_int), ("depth", ctypes.c_int),
        ("visual", ctypes.c_void_p), ("root", Window),
        ("c_class", ctypes.c_int), ("bit_gravity", ctypes.c_int),
        ("win_gravity", ctypes.c_int), ("backing_store", ctypes.c_int),
        ("backing_planes", ctypes.c_ulong), ("backing_pixel", ctypes.c_ulong),
        ("save_under", Bool), ("colormap", ctypes.c_ulong),
        ("map_installed", Bool), ("map_state", ctypes.c_int),
        ("all_event_masks", ctypes.c_long), ("your_event_mask", ctypes.c_long),
        ("do_not_propagate_mask", ctypes.c_long), ("override_redirect", Bool),
        ("screen", ctypes.c_void_p),
    ]


class XAnyEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int), ("serial", ctypes.c_ulong),
        ("send_event", Bool), ("display", ctypes.c_void_p), ("window", Window),
    ]


class XMapRequestEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int), ("serial", ctypes.c_ulong),
        ("send_event", Bool), ("display", ctypes.c_void_p),
        ("parent", Window), ("window", Window),
    ]


class XMapEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int), ("serial", ctypes.c_ulong),
        ("send_event", Bool), ("display", ctypes.c_void_p),
        ("event", Window), ("window", Window), ("override_redirect", Bool),
    ]


class XConfigureRequestEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int), ("serial", ctypes.c_ulong),
        ("send_event", Bool), ("display", ctypes.c_void_p),
        ("parent", Window), ("window", Window),
        ("x", ctypes.c_int), ("y", ctypes.c_int),
        ("width", ctypes.c_int), ("height", ctypes.c_int),
        ("border_width", ctypes.c_int), ("above", Window),
        ("detail", ctypes.c_int), ("value_mask", ctypes.c_ulong),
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
        ("xmaprequest", XMapRequestEvent),
        ("xmap", XMapEvent),
        ("xconfigurerequest", XConfigureRequestEvent),
        ("xconfigure", XConfigureEvent),
        ("xclient", XClientMessageEvent),
        ("pad", ctypes.c_long * 24),
    ]


X11.XOpenDisplay.argtypes = [ctypes.c_char_p]
X11.XOpenDisplay.restype = ctypes.c_void_p
X11.XDefaultScreen.argtypes = [ctypes.c_void_p]
X11.XDefaultScreen.restype = ctypes.c_int
X11.XRootWindow.argtypes = [ctypes.c_void_p, ctypes.c_int]
X11.XRootWindow.restype = Window
X11.XDisplayWidth.argtypes = [ctypes.c_void_p, ctypes.c_int]
X11.XDisplayWidth.restype = ctypes.c_int
X11.XDisplayHeight.argtypes = [ctypes.c_void_p, ctypes.c_int]
X11.XDisplayHeight.restype = ctypes.c_int
X11.XInternAtom.argtypes = [ctypes.c_void_p, ctypes.c_char_p, Bool]
X11.XInternAtom.restype = Atom
X11.XSelectInput.argtypes = [ctypes.c_void_p, Window, ctypes.c_long]
X11.XChangeProperty.argtypes = [
    ctypes.c_void_p, Window, Atom, Atom, ctypes.c_int, ctypes.c_int,
    ctypes.c_void_p, ctypes.c_int,
]
X11.XCreateSimpleWindow.argtypes = [
    ctypes.c_void_p, Window, ctypes.c_int, ctypes.c_int,
    ctypes.c_uint, ctypes.c_uint, ctypes.c_uint, ctypes.c_ulong, ctypes.c_ulong,
]
X11.XCreateSimpleWindow.restype = Window
X11.XGetWindowAttributes.argtypes = [ctypes.c_void_p, Window, ctypes.POINTER(XWindowAttributes)]
X11.XGetWindowAttributes.restype = ctypes.c_int
X11.XMoveResizeWindow.argtypes = [ctypes.c_void_p, Window, ctypes.c_int, ctypes.c_int, ctypes.c_uint, ctypes.c_uint]
X11.XSetWindowBorderWidth.argtypes = [ctypes.c_void_p, Window, ctypes.c_uint]
X11.XMapWindow.argtypes = [ctypes.c_void_p, Window]
X11.XRaiseWindow.argtypes = [ctypes.c_void_p, Window]
X11.XSetInputFocus.argtypes = [ctypes.c_void_p, Window, ctypes.c_int, Time]
X11.XSendEvent.argtypes = [ctypes.c_void_p, Window, Bool, ctypes.c_long, ctypes.POINTER(XEvent)]
X11.XNextEvent.argtypes = [ctypes.c_void_p, ctypes.POINTER(XEvent)]
X11.XFlush.argtypes = [ctypes.c_void_p]
X11.XSync.argtypes = [ctypes.c_void_p, Bool]
X11.XQueryTree.argtypes = [
    ctypes.c_void_p, Window, ctypes.POINTER(Window), ctypes.POINTER(Window),
    ctypes.POINTER(ctypes.POINTER(Window)), ctypes.POINTER(ctypes.c_uint),
]
X11.XFree.argtypes = [ctypes.c_void_p]

XERR_HANDLER = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p)
X11.XSetErrorHandler.argtypes = [XERR_HANDLER]


@XERR_HANDLER
def _ignore_x_err(_dpy, _ev):
    return 0


def main():
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
    signal.signal(signal.SIGINT, lambda *_: sys.exit(0))

    dpy = None
    for _ in range(50):
        dpy = X11.XOpenDisplay(None)
        if dpy:
            break
        time.sleep(0.05)
    if not dpy:
        sys.stderr.write("[win98-kiosk-fullscreen] Could not open X11 display\n")
        return 1

    X11.XSetErrorHandler(_ignore_x_err)
    scr = X11.XDefaultScreen(dpy)
    root = X11.XRootWindow(dpy, scr)
    rw = X11.XDisplayWidth(dpy, scr)
    rh = X11.XDisplayHeight(dpy, scr)

    atom_supported = X11.XInternAtom(dpy, b"_NET_SUPPORTED", 0)
    atom_wm_check = X11.XInternAtom(dpy, b"_NET_SUPPORTING_WM_CHECK", 0)
    atom_wm_name = X11.XInternAtom(dpy, b"_NET_WM_NAME", 0)
    atom_utf8 = X11.XInternAtom(dpy, b"UTF8_STRING", 0)
    atom_wm_state = X11.XInternAtom(dpy, b"_NET_WM_STATE", 0)
    atom_fs = X11.XInternAtom(dpy, b"_NET_WM_STATE_FULLSCREEN", 0)
    atom_active = X11.XInternAtom(dpy, b"_NET_ACTIVE_WINDOW", 0)

    # Tiny unmapped EWMH sentinel window so GTK recognizes fullscreen support & hides its menubar!
    wm_win = X11.XCreateSimpleWindow(dpy, root, -10, -10, 1, 1, 0, 0, 0)
    wm_win_val = Window(wm_win)
    X11.XChangeProperty(dpy, root, atom_wm_check, XA_WINDOW, 32, PropModeReplace, ctypes.byref(wm_win_val), 1)
    X11.XChangeProperty(dpy, wm_win, atom_wm_check, XA_WINDOW, 32, PropModeReplace, ctypes.byref(wm_win_val), 1)
    wm_name = b"Win98SetupKiosk"
    X11.XChangeProperty(dpy, wm_win, atom_wm_name, atom_utf8, 8, PropModeReplace, wm_name, len(wm_name))

    supported = (Atom * 4)(atom_wm_check, atom_wm_state, atom_fs, atom_active)
    X11.XChangeProperty(dpy, root, atom_supported, XA_ATOM, 32, PropModeReplace, supported, 4)

    X11.XSelectInput(dpy, root, SubstructureRedirectMask | SubstructureNotifyMask)

    def send_configure_notify(win):
        ev = XEvent()
        ev.xconfigure.type = ConfigureNotify
        ev.xconfigure.event = win
        ev.xconfigure.window = win
        ev.xconfigure.x = 0
        ev.xconfigure.y = 0
        ev.xconfigure.width = rw
        ev.xconfigure.height = rh
        ev.xconfigure.border_width = 0
        ev.xconfigure.above = 0
        ev.xconfigure.override_redirect = 0
        X11.XSendEvent(dpy, win, 0, StructureNotifyMask, ctypes.byref(ev))

    def pin_fullscreen(win, do_map=False):
        if not win or win == wm_win or win == root:
            return
        wa = XWindowAttributes()
        if not X11.XGetWindowAttributes(dpy, win, ctypes.byref(wa)):
            return
        if wa.override_redirect:
            return
        fs_arr = (Atom * 1)(atom_fs)
        X11.XChangeProperty(dpy, win, atom_wm_state, XA_ATOM, 32, PropModeReplace, fs_arr, 1)
        X11.XSetWindowBorderWidth(dpy, win, 0)
        X11.XMoveResizeWindow(dpy, win, 0, 0, rw, rh)
        if do_map:
            X11.XMapWindow(dpy, win)
        X11.XRaiseWindow(dpy, win)
        send_configure_notify(win)
        X11.XSetInputFocus(dpy, win, RevertToParent, CurrentTime)
        wval = Window(win)
        X11.XChangeProperty(dpy, root, atom_active, XA_WINDOW, 32, PropModeReplace, ctypes.byref(wval), 1)

    # Pin any already-existing top-level windows (zero startup race)
    r_ret, p_ret = Window(), Window()
    children = ctypes.POINTER(Window)()
    nchildren = ctypes.c_uint(0)
    if X11.XQueryTree(dpy, root, ctypes.byref(r_ret), ctypes.byref(p_ret), ctypes.byref(children), ctypes.byref(nchildren)):
        for i in range(nchildren.value):
            wa = XWindowAttributes()
            if X11.XGetWindowAttributes(dpy, children[i], ctypes.byref(wa)) and wa.map_state == 2:
                pin_fullscreen(children[i], do_map=False)
        if children:
            X11.XFree(children)
    X11.XSync(dpy, 0)

    ev = XEvent()
    while True:
        X11.XNextEvent(dpy, ctypes.byref(ev))
        et = ev.type
        if et == MapRequest:
            pin_fullscreen(ev.xmaprequest.window, do_map=True)
        elif et == ConfigureRequest:
            pin_fullscreen(ev.xconfigurerequest.window, do_map=False)
        elif et == MapNotify:
            if not ev.xmap.override_redirect:
                pin_fullscreen(ev.xmap.window, do_map=False)
        elif et == ClientMessage:
            if ev.xclient.message_type == atom_wm_state:
                pin_fullscreen(ev.xclient.window, do_map=False)
        X11.XFlush(dpy)


if __name__ == "__main__":
    sys.exit(main())
