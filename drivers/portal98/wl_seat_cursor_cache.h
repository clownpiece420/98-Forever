#ifndef WL_SEAT_CURSOR_CACHE_H
#define WL_SEAT_CURSOR_CACHE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <X11/Xlib.h>

typedef struct wl_cursor_cache wl_cursor_cache_t;

/* Extract host Xorg XKB keymap via `xkbcomp -xkb <dpy> -` (with built-in US evdev fallback)
 * into a NUL-terminated, F_SEAL_*-sealed memfd suitable for wl_keyboard_send_keymap().
 * Caller owns *out_fd (close on shutdown). Returns true on success. */
bool wl_xkb_build_keymap_memfd(Display *dpy, int *out_fd, uint32_t *out_size);

/* Query current XKB modifier state from host Xorg via XkbGetState(). Returns true on success. */
bool wl_xkb_query_mods(Display *dpy, uint32_t *depressed, uint32_t *latched,
                       uint32_t *locked, uint32_t *group);

/* Select XkbStateNotify events on host Xorg connection; returns xkb event base (>= 0) or -1. */
int wl_xkb_select_state_events(Display *dpy);

/* 32-entry LRU cache of XRender ARGB cursors keyed by FNV-1a pixel hash + (w, h, hx, hy). */
wl_cursor_cache_t *wl_cursor_cache_create(Display *dpy);
void               wl_cursor_cache_destroy(wl_cursor_cache_t *cache);

/* Look up or build an X11 Cursor from Wayland ARGB8888/XRGB8888 SHM pixels.
 * is_xrgb=true forces alpha=0xFF on all pixels. Returns None on failure. */
Cursor wl_cursor_cache_get(wl_cursor_cache_t *cache, const uint32_t *pixels,
                           int w, int h, int stride_bytes, int hx, int hy, bool is_xrgb);

/* Standard cursor shape classification (matches PCURSOR_* 0..12 in portal_proto.h) */
#define WL_CUR_SHAPE_CUSTOM       (-1)
#define WL_CUR_SHAPE_ARROW        0
#define WL_CUR_SHAPE_IBEAM        1
#define WL_CUR_SHAPE_HAND         2
#define WL_CUR_SHAPE_WAIT         3
#define WL_CUR_SHAPE_APPSTARTING  4
#define WL_CUR_SHAPE_CROSS        5
#define WL_CUR_SHAPE_NO           6
#define WL_CUR_SHAPE_SIZEWE       7
#define WL_CUR_SHAPE_SIZENS       8
#define WL_CUR_SHAPE_SIZENWSE     9
#define WL_CUR_SHAPE_SIZENESW     10
#define WL_CUR_SHAPE_SIZEALL      11
#define WL_CUR_SHAPE_NONE         12

typedef struct wl_cursor_std_classifier wl_cursor_std_classifier_t;

/* Build standard Linux cursor classifier populated from libXcursor themes
 * (Adwaita/active/default) and the X11 core "cursor" font, indexing both an
 * exact (w, h, hx, hy, premul_argb) table and a secondary pixel-only
 * (w, h, premul_argb) fallback table. */
wl_cursor_std_classifier_t *wl_cursor_std_classifier_create(Display *dpy, int *out_count);
void wl_cursor_std_classifier_destroy(wl_cursor_std_classifier_t *cls);

/* Classify a Wayland ARGB8888/XRGB8888 cursor buffer into WL_CUR_SHAPE_*:
 *  1) Blank/fully transparent ARGB -> WL_CUR_SHAPE_NONE
 *  2) Primary exact match on (w, h, hx, hy, premul_argb)
 *  3) Secondary pixel-only fallback match on (w, h, premul_argb)
 *  4) Otherwise WL_CUR_SHAPE_CUSTOM (-1)
 * If non-NULL, *out_hash receives the primary exact FNV-1a hash. */
int wl_cursor_std_classify(const wl_cursor_std_classifier_t *cls,
                           const uint8_t *rgba,
                           int width, int height, int stride,
                           int hx, int hy, bool is_xrgb,
                           uint64_t *out_hash);

Cursor wl_cursor_create_xrender_argb(Display *dpy, Window root,
                                     const uint32_t *argb, int w, int h, int hx, int hy);

#endif /* WL_SEAT_CURSOR_CACHE_H */
