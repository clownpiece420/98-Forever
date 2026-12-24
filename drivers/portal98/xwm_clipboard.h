#ifndef XWM_CLIPBOARD_H
#define XWM_CLIPBOARD_H

#include <X11/Xlib.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

typedef struct xwm_clipboard xwm_clipboard_t;

typedef struct xwm_clip_callbacks {
    void (*on_text_utf8)(void *user, const uint8_t *utf8_crlf, size_t len,
                         const uint8_t *cp1252_crlf, size_t cp1252_len);
    void (*on_image_bgr)(void *user, uint16_t width, uint16_t height,
                         const uint8_t *bgr24, size_t bgr_len);
} xwm_clip_callbacks_t;

xwm_clipboard_t *xwm_clip_create(Display *dpy, Window root,
                                 const xwm_clip_callbacks_t *cbs, void *user);
void xwm_clip_destroy(xwm_clipboard_t *clip);

Window xwm_clip_window(const xwm_clipboard_t *clip);
bool xwm_clip_owns_selection(const xwm_clipboard_t *clip);

void xwm_clip_set_utf8(xwm_clipboard_t *clip, const uint8_t *utf8, size_t len);
void xwm_clip_set_cp1252(xwm_clipboard_t *clip, const uint8_t *cp1252, size_t len);
void xwm_clip_set_image_bgr(xwm_clipboard_t *clip, uint16_t width, uint16_t height,
                            const uint8_t *bgr24, size_t bgr_len);

void xwm_clip_request_from_linux(xwm_clipboard_t *clip);
bool xwm_clip_handle_event(xwm_clipboard_t *clip, const XEvent *ev);
void xwm_clip_tick(xwm_clipboard_t *clip, uint64_t now_ms);
Time xwm_clip_get_server_time(Display *dpy, Window win, Atom prop);

#endif /* XWM_CLIPBOARD_H */
