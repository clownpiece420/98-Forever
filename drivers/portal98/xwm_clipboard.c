/*
 * xwm_clipboard.c - Standalone In-Process ICCCM X11 CLIPBOARD Selection Manager
 *
 * Replaces blocking fork()/exec()/xclip subprocesses and wall-clock echo
 * suppression timers with a pure event-driven X11 selection state machine
 * supporting:
 *   - Real X11 server timestamps (PropertyNotify append trick)
 *   - Direct AND incremental (ICCCM INCR) outgoing & incoming transfers
 *   - UTF-8 <-> CP1252 / Latin-1 with LF <-> CRLF normalization
 *   - In-memory libpng BGR24 <-> PNG encoding & decoding (up to 8 MB)
 *   - Smart TARGETS negotiation preferring image/png with automatic fallback
 *   - Non-fatal BadWindow guarding and 5000 ms stalled INCR expiry
 */

#define _POSIX_C_SOURCE 200809L

#include "xwm_clipboard.h"

#include <X11/Xatom.h>
#include <errno.h>
#include <png.h>
#include <poll.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define XWM_CLIP_INCR_THRESHOLD   65536u
#define XWM_CLIP_MAX_BYTES        (8u * 1024u * 1024u)
#define XWM_CLIP_MAX_OUT_INCR     8
#define XWM_CLIP_INCR_TIMEOUT_MS  5000ULL
#define XWM_CLIP_TIME_TIMEOUT_MS  150ULL

/* ============================================================================
 * Monotonic Clock Helper (only used for bounded server-time poll wait)
 * ============================================================================ */

static uint64_t clip_monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

/* ICCCM §2.2 wraparound-safe 32-bit X11 Time comparison: returns true if a < b */
static bool x11_time_is_before(Time a, Time b) {
    uint32_t diff = (uint32_t)a - (uint32_t)b;
    return diff > 0x80000000u;
}

/* ============================================================================
 * Non-Fatal X11 Error Guard (protects against BadWindow on remote requestors)
 * ============================================================================ */

typedef struct xerr_guard {
    Display           *dpy;
    XErrorHandler      prev;
    struct xerr_guard *prev_guard;
    unsigned long      min_seq;
    int                err;
} xerr_guard_t;

static xerr_guard_t *g_active_xerr_guard = NULL;

static int xwm_clip_xerr_handler(Display *dpy, XErrorEvent *ee) {
    xerr_guard_t *g = g_active_xerr_guard;
    if (g && g->dpy == dpy) {
        if ((long)(ee->serial - g->min_seq) >= 0) {
            if (g->err == 0) {
                g->err = (int)ee->error_code;
            }
            return 0;
        }
    }
    /* Never terminate on stale async errors while guarded */
    return 0;
}

static void xerr_begin(xerr_guard_t *g, Display *dpy) {
    g->dpy = dpy;
    g->min_seq = NextRequest(dpy);
    g->err = 0;
    g->prev_guard = g_active_xerr_guard;
    g->prev = XSetErrorHandler(xwm_clip_xerr_handler);
    g_active_xerr_guard = g;
}

static void xerr_end(xerr_guard_t *g) {
    g_active_xerr_guard = g->prev_guard;
    XSetErrorHandler(g->prev);
}

/* ============================================================================
 * Real X11 Server Timestamp Acquisition (ICCCM §2.1)
 * ============================================================================ */

typedef struct prop_time_match {
    Window        win;
    Atom          prop;
    unsigned long min_seq;
} prop_time_match_t;

static Bool match_prop_time_pred(Display *dpy, XEvent *ev, XPointer arg) {
    (void)dpy;
    const prop_time_match_t *m = (const prop_time_match_t *)arg;
    if (ev->type == PropertyNotify &&
        ev->xproperty.window == m->win &&
        ev->xproperty.atom == m->prop &&
        (long)(ev->xproperty.serial - m->min_seq) >= 0) {
        return True;
    }
    return False;
}

Time xwm_clip_get_server_time(Display *dpy, Window win, Atom prop) {
    if (!dpy || win == None || prop == None) {
        return CurrentTime;
    }

    xerr_guard_t g;
    xerr_begin(&g, dpy);
    unsigned long req_seq = NextRequest(dpy);
    XChangeProperty(dpy, win, prop, XA_STRING, 8, PropModeAppend,
                    (const unsigned char *)"", 0);
    XFlush(dpy);

    prop_time_match_t m;
    m.win = win;
    m.prop = prop;
    m.min_seq = req_seq;

    XEvent ev;
    Time result = CurrentTime;
    uint64_t deadline = clip_monotonic_ms() + XWM_CLIP_TIME_TIMEOUT_MS;
    int fd = ConnectionNumber(dpy);

    for (;;) {
        if (XEventsQueued(dpy, QueuedAfterReading) > 0) {
            if (XCheckIfEvent(dpy, &ev, match_prop_time_pred, (XPointer)&m)) {
                result = ev.xproperty.time;
                break;
            }
        }
        if (g.err != 0) {
            break;
        }

        uint64_t now = clip_monotonic_ms();
        if (now >= deadline) {
            break;
        }
        int wait_ms = (int)(deadline - now);
        if (wait_ms > 50) {
            wait_ms = 50;
        }

        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (pr == 0) {
            if (XEventsQueued(dpy, QueuedAfterReading) > 0 &&
                XCheckIfEvent(dpy, &ev, match_prop_time_pred, (XPointer)&m)) {
                result = ev.xproperty.time;
                break;
            }
            if (clip_monotonic_ms() >= deadline) {
                break;
            }
        }
    }

    if (result == CurrentTime) {
        /* Drain any pending BadWindow error before restoring previous handler */
        XSync(dpy, False);
    }
    xerr_end(&g);
    return result;
}

/* ============================================================================
 * CP1252 / Latin-1 / UTF-8 & CRLF <-> LF Conversion Helpers
 * (Preserves exact portal_hostd.c mapping behavior)
 * ============================================================================ */

static const uint16_t g_cp1252_hi[32] = {
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
    0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178
};

static uint8_t unicode_to_cp1252_byte(uint32_t cp) {
    if (cp < 0x80u) return (uint8_t)cp;
    if (cp >= 0xA0u && cp <= 0xFFu) return (uint8_t)cp;
    for (int i = 0; i < 32; i++) {
        if ((uint32_t)g_cp1252_hi[i] == cp) {
            return (uint8_t)(0x80 + i);
        }
    }
    return '?';
}

/* Normalize UTF-8 CRLF -> UTF-8 LF (for Linux CLIPBOARD) */
static uint8_t *utf8_crlf_to_lf(const uint8_t *src, size_t len, size_t *out_len) {
    uint8_t *dst = (uint8_t *)malloc(len + 1u);
    if (!dst) return NULL;
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        if (src[i] == '\r' && i + 1u < len && src[i + 1u] == '\n') {
            continue;
        }
        dst[o++] = src[i];
    }
    dst[o] = '\0';
    *out_len = o;
    return dst;
}

/* Convert UTF-8 LF -> CP1252/Latin-1 LF (for X11 STRING target) */
static uint8_t *utf8_lf_to_cp1252_lf(const uint8_t *src, size_t len, size_t *out_len) {
    uint8_t *dst = (uint8_t *)malloc(len + 1u);
    if (!dst) return NULL;
    size_t o = 0, i = 0;
    while (i < len) {
        uint32_t cp = 0;
        uint8_t b = src[i];
        if (b < 0x80u) {
            cp = b;
            i++;
        } else if ((b & 0xE0u) == 0xC0u && i + 1u < len &&
                   (src[i + 1u] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(b & 0x1Fu) << 6) | (uint32_t)(src[i + 1u] & 0x3Fu);
            i += 2u;
        } else if ((b & 0xF0u) == 0xE0u && i + 2u < len &&
                   (src[i + 1u] & 0xC0u) == 0x80u &&
                   (src[i + 2u] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(b & 0x0Fu) << 12) |
                 ((uint32_t)(src[i + 1u] & 0x3Fu) << 6) |
                 (uint32_t)(src[i + 2u] & 0x3Fu);
            i += 3u;
        } else if ((b & 0xF8u) == 0xF0u && i + 3u < len &&
                   (src[i + 1u] & 0xC0u) == 0x80u &&
                   (src[i + 2u] & 0xC0u) == 0x80u &&
                   (src[i + 3u] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(b & 0x07u) << 18) |
                 ((uint32_t)(src[i + 1u] & 0x3Fu) << 12) |
                 ((uint32_t)(src[i + 2u] & 0x3Fu) << 6) |
                 (uint32_t)(src[i + 3u] & 0x3Fu);
            i += 4u;
        } else {
            i++;
            continue;
        }
        dst[o++] = unicode_to_cp1252_byte(cp);
    }
    dst[o] = '\0';
    *out_len = o;
    return dst;
}

/* Convert Win98 CP1252 + CRLF -> Linux UTF-8 + LF */
static uint8_t *cp1252_crlf_to_utf8_lf(const uint8_t *src, size_t len, size_t *out_len) {
    uint8_t *dst = (uint8_t *)malloc(len * 3u + 4u);
    if (!dst) return NULL;
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        uint8_t b = src[i];
        if (b == '\r' && i + 1u < len && src[i + 1u] == '\n') {
            continue;
        }
        uint32_t cp = b;
        if (b >= 0x80u && b <= 0x9Fu) {
            cp = g_cp1252_hi[b - 0x80u];
        }
        if (cp < 0x80u) {
            dst[o++] = (uint8_t)cp;
        } else if (cp < 0x800u) {
            dst[o++] = (uint8_t)(0xC0u | (cp >> 6));
            dst[o++] = (uint8_t)(0x80u | (cp & 0x3Fu));
        } else {
            dst[o++] = (uint8_t)(0xE0u | (cp >> 12));
            dst[o++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[o++] = (uint8_t)(0x80u | (cp & 0x3Fu));
        }
    }
    dst[o] = '\0';
    *out_len = o;
    return dst;
}

/* Convert Linux UTF-8 + LF -> Win98 UTF-8 + CRLF */
static uint8_t *utf8_lf_to_utf8_crlf(const uint8_t *src, size_t len, size_t *out_len) {
    uint8_t *dst = (uint8_t *)malloc(len * 2u + 1u);
    if (!dst) return NULL;
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        uint8_t b = src[i];
        if (b == '\n') {
            if (o == 0 || dst[o - 1u] != '\r') {
                dst[o++] = '\r';
            }
            dst[o++] = '\n';
        } else {
            dst[o++] = b;
        }
    }
    dst[o] = '\0';
    *out_len = o;
    return dst;
}

/* Convert Linux ISO-8859-1 (X11 STRING) + LF -> Win98 UTF-8 + CRLF */
static uint8_t *latin1_lf_to_utf8_crlf(const uint8_t *src, size_t len, size_t *out_len) {
    uint8_t *dst = (uint8_t *)malloc(len * 2u + 1u);
    if (!dst) return NULL;
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        uint8_t b = src[i];
        if (b == '\n') {
            if (o == 0 || dst[o - 1u] != '\r') {
                dst[o++] = '\r';
            }
            dst[o++] = '\n';
        } else if (b < 0x80u) {
            dst[o++] = b;
        } else {
            dst[o++] = (uint8_t)(0xC0u | (b >> 6));
            dst[o++] = (uint8_t)(0x80u | (b & 0x3Fu));
        }
    }
    dst[o] = '\0';
    *out_len = o;
    return dst;
}

/* Convert Linux UTF-8 + LF -> Win98 CP1252 + CRLF */
static uint8_t *utf8_lf_to_cp1252_crlf(const uint8_t *src, size_t len, size_t *out_len) {
    uint8_t *dst = (uint8_t *)malloc(len * 2u + 4u);
    if (!dst) return NULL;
    size_t o = 0, i = 0;
    while (i < len) {
        uint32_t cp = 0;
        uint8_t b = src[i];
        if (b < 0x80u) {
            cp = b;
            i++;
        } else if ((b & 0xE0u) == 0xC0u && i + 1u < len &&
                   (src[i + 1u] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(b & 0x1Fu) << 6) | (uint32_t)(src[i + 1u] & 0x3Fu);
            i += 2u;
        } else if ((b & 0xF0u) == 0xE0u && i + 2u < len &&
                   (src[i + 1u] & 0xC0u) == 0x80u &&
                   (src[i + 2u] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(b & 0x0Fu) << 12) |
                 ((uint32_t)(src[i + 1u] & 0x3Fu) << 6) |
                 (uint32_t)(src[i + 2u] & 0x3Fu);
            i += 3u;
        } else if ((b & 0xF8u) == 0xF0u && i + 3u < len &&
                   (src[i + 1u] & 0xC0u) == 0x80u &&
                   (src[i + 2u] & 0xC0u) == 0x80u &&
                   (src[i + 3u] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(b & 0x07u) << 18) |
                 ((uint32_t)(src[i + 1u] & 0x3Fu) << 12) |
                 ((uint32_t)(src[i + 2u] & 0x3Fu) << 6) |
                 (uint32_t)(src[i + 3u] & 0x3Fu);
            i += 4u;
        } else {
            i++;
            continue;
        }
        if (cp == '\n') {
            if (o == 0 || dst[o - 1u] != '\r') {
                dst[o++] = '\r';
            }
            dst[o++] = '\n';
        } else if (cp == '\r' || cp == '\t' || cp >= 0x20u) {
            dst[o++] = unicode_to_cp1252_byte(cp);
        }
    }
    dst[o] = '\0';
    *out_len = o;
    return dst;
}

/* Truncate a UTF-8 buffer to <= max_bytes without slicing a multi-byte UTF-8
 * codepoint or (optionally) a \r\n pair. Writes NUL terminator at new length. */
static size_t utf8_truncate_safe(uint8_t *buf, size_t len,
                                 size_t max_bytes, bool avoid_split_crlf) {
    if (len <= max_bytes) {
        return len;
    }
    size_t cut = max_bytes;
    if (cut > 0) {
        size_t back = 0;
        while (back < 3u && cut - back > 0 &&
               (buf[cut - back - 1u] & 0xC0u) == 0x80u) {
            back++;
        }
        if (cut - back > 0) {
            uint8_t lead = buf[cut - back - 1u];
            size_t expected = 1u;
            if ((lead & 0x80u) == 0x00u) expected = 1u;
            else if ((lead & 0xE0u) == 0xC0u) expected = 2u;
            else if ((lead & 0xF0u) == 0xE0u) expected = 3u;
            else if ((lead & 0xF8u) == 0xF0u) expected = 4u;
            else expected = 0u; /* stray continuation byte */

            if (expected > 1u && (back + 1u) < expected) {
                cut = cut - back - 1u;
            } else if (expected == 0u && back > 0) {
                cut = cut - back;
            }
        }
    }
    if (avoid_split_crlf && cut > 0 && cut < len &&
        buf[cut - 1u] == '\r' && buf[cut] == '\n') {
        cut--;
    }
    buf[cut] = '\0';
    return cut;
}

/* Truncate a single-byte CP1252/CRLF buffer to <= max_bytes without splitting \r\n. */
static size_t bytes_truncate_crlf_safe(uint8_t *buf, size_t len, size_t max_bytes) {
    if (len <= max_bytes) {
        return len;
    }
    size_t cut = max_bytes;
    if (cut > 0 && cut < len && buf[cut - 1u] == '\r' && buf[cut] == '\n') {
        cut--;
    }
    buf[cut] = '\0';
    return cut;
}

/* ============================================================================
 * In-Memory libpng BGR24 <-> PNG Codec (Zero Temp Files, Zero Leaks)
 * ============================================================================ */

static void png_silent_error_fn(png_structp png, png_const_charp msg) {
    (void)msg;
    png_longjmp(png, 1);
}

static void png_silent_warn_fn(png_structp png, png_const_charp msg) {
    (void)png;
    (void)msg;
}

typedef struct png_mem_writer {
    uint8_t   *data;
    size_t     len;
    size_t     cap;
    size_t     max_bytes;
    png_bytep *rows;
} png_mem_writer_t;

static void png_write_mem_cb(png_structp png, png_bytep src, png_size_t count) {
    png_mem_writer_t *mw = (png_mem_writer_t *)png_get_io_ptr(png);
    if (!mw) {
        png_error(png, "null PNG writer");
        return;
    }
    if (count > mw->max_bytes || mw->len > mw->max_bytes - count) {
        png_error(png, "PNG exceeds maximum size");
        return;
    }
    size_t need = mw->len + count;
    if (need > mw->cap) {
        size_t ncap = mw->cap ? mw->cap : 4096u;
        while (ncap < need) {
            if (ncap > mw->max_bytes / 2u) {
                ncap = mw->max_bytes;
                break;
            }
            ncap *= 2u;
        }
        if (ncap < need) {
            ncap = need;
        }
        uint8_t *nb = (uint8_t *)realloc(mw->data, ncap);
        if (!nb) {
            png_error(png, "OOM encoding PNG");
            return;
        }
        mw->data = nb;
        mw->cap = ncap;
    }
    memcpy(mw->data + mw->len, src, count);
    mw->len += count;
}

static void png_flush_mem_cb(png_structp png) {
    (void)png;
}

static int png_encode_bgr24_to_mem(const uint8_t *bgr, uint16_t w, uint16_t h,
                                   uint8_t **out_png, size_t *out_len) {
    *out_png = NULL;
    *out_len = 0;
    if (!bgr || w == 0 || h == 0 || w > 2048 || h > 2048) {
        return -1;
    }

    png_mem_writer_t mw;
    memset(&mw, 0, sizeof(mw));
    mw.max_bytes = XWM_CLIP_MAX_BYTES;

    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL,
                                              png_silent_error_fn, png_silent_warn_fn);
    if (!png) {
        return -1;
    }
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_write_struct(&png, NULL);
        return -1;
    }

    if (setjmp(png_jmpbuf(png))) {
        free(mw.rows);
        free(mw.data);
        png_destroy_write_struct(&png, &info);
        return -1;
    }

    mw.rows = (png_bytep *)malloc((size_t)h * sizeof(png_bytep));
    if (!mw.rows) {
        png_destroy_write_struct(&png, &info);
        return -1;
    }
    for (uint16_t y = 0; y < h; y++) {
        mw.rows[y] = (png_bytep)(uintptr_t)(bgr + (size_t)y * (size_t)w * 3u);
    }

    png_set_write_fn(png, &mw, png_write_mem_cb, png_flush_mem_cb);
    png_set_compression_level(png, 3);
    png_set_IHDR(png, info, w, h, 8, PNG_COLOR_TYPE_RGB,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_BASE, PNG_FILTER_TYPE_BASE);
    png_set_bgr(png);
    png_write_info(png, info);
    png_write_image(png, mw.rows);
    png_write_end(png, NULL);

    free(mw.rows);
    mw.rows = NULL;
    png_destroy_write_struct(&png, &info);

    if (!mw.data || mw.len == 0) {
        free(mw.data);
        return -1;
    }
    *out_png = mw.data;
    *out_len = mw.len;
    return 0;
}

typedef struct png_mem_reader {
    const uint8_t *data;
    size_t         len;
    size_t         pos;
    uint8_t       *buf;
    png_bytep     *rows;
} png_mem_reader_t;

static void png_read_mem_cb(png_structp png, png_bytep out, png_size_t count) {
    png_mem_reader_t *mr = (png_mem_reader_t *)png_get_io_ptr(png);
    if (!mr || count > mr->len - mr->pos) {
        png_error(png, "PNG truncated");
        return;
    }
    memcpy(out, mr->data + mr->pos, count);
    mr->pos += count;
}

static int png_decode_mem_to_bgr24(const uint8_t *data, size_t len,
                                   uint8_t **out_bgr, uint16_t *out_w, uint16_t *out_h) {
    *out_bgr = NULL;
    *out_w = 0;
    *out_h = 0;
    if (!data || len < 8u || png_sig_cmp(data, 0, 8) != 0) {
        return -1;
    }

    png_mem_reader_t mr;
    memset(&mr, 0, sizeof(mr));
    mr.data = data;
    mr.len = len;

    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL,
                                             png_silent_error_fn, png_silent_warn_fn);
    if (!png) {
        return -1;
    }
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, NULL, NULL);
        return -1;
    }

    if (setjmp(png_jmpbuf(png))) {
        free(mr.rows);
        free(mr.buf);
        png_destroy_read_struct(&png, &info, NULL);
        return -1;
    }

    png_set_read_fn(png, &mr, png_read_mem_cb);
    png_read_info(png, info);

    png_uint_32 w = 0, h = 0;
    int bit_depth = 0, color_type = 0;
    png_get_IHDR(png, info, &w, &h, &bit_depth, &color_type, NULL, NULL, NULL);
    if (w == 0 || h == 0 || w > 4096u || h > 4096u) {
        png_destroy_read_struct(&png, &info, NULL);
        return -1;
    }

    if (bit_depth == 16) png_set_strip_16(png);
    if (color_type == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
    if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth < 8) png_set_expand_gray_1_2_4_to_8(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
    if (color_type == PNG_COLOR_TYPE_GRAY || color_type == PNG_COLOR_TYPE_GRAY_ALPHA) {
        png_set_gray_to_rgb(png);
    }
    png_color_16 white_bg = { 0, 255, 255, 255, 255 };
    png_set_background(png, &white_bg, PNG_BACKGROUND_GAMMA_SCREEN, 0, 1.0);
    png_set_bgr(png);
    png_read_update_info(png, info);

    size_t rowbytes = png_get_rowbytes(png, info);
    if (rowbytes != (size_t)w * 3u) {
        png_destroy_read_struct(&png, &info, NULL);
        return -1;
    }

    mr.buf = (uint8_t *)malloc((size_t)w * (size_t)h * 3u);
    mr.rows = (png_bytep *)malloc((size_t)h * sizeof(png_bytep));
    if (!mr.buf || !mr.rows) {
        free(mr.rows);
        free(mr.buf);
        png_destroy_read_struct(&png, &info, NULL);
        return -1;
    }
    for (png_uint_32 y = 0; y < h; y++) {
        mr.rows[y] = mr.buf + (size_t)y * rowbytes;
    }

    png_read_image(png, mr.rows);
    png_read_end(png, NULL);

    free(mr.rows);
    mr.rows = NULL;
    png_destroy_read_struct(&png, &info, NULL);

    uint8_t *buf = mr.buf;
    /* Downscale cleanly by 2x if image exceeds 2048x2048 or 7.5 MB */
    while (w > 2048u || h > 2048u || (size_t)w * (size_t)h * 3u > 7500000u) {
        png_uint_32 nw = (w + 1u) / 2u;
        png_uint_32 nh = (h + 1u) / 2u;
        uint8_t *nb = (uint8_t *)malloc((size_t)nw * (size_t)nh * 3u);
        if (!nb) {
            free(buf);
            return -1;
        }
        for (png_uint_32 y = 0; y < nh; y++) {
            for (png_uint_32 x = 0; x < nw; x++) {
                const uint8_t *sp = buf + ((size_t)(y * 2u) * w + (size_t)(x * 2u)) * 3u;
                uint8_t *dp = nb + ((size_t)y * nw + (size_t)x) * 3u;
                dp[0] = sp[0];
                dp[1] = sp[1];
                dp[2] = sp[2];
            }
        }
        free(buf);
        buf = nb;
        w = nw;
        h = nh;
    }

    *out_bgr = buf;
    *out_w = (uint16_t)w;
    *out_h = (uint16_t)h;
    return 0;
}

/* ============================================================================
 * Selection State Machine Types
 * ============================================================================ */

typedef enum in_state {
    IN_IDLE = 0,
    IN_WAIT_TARGETS,
    IN_WAIT_DATA,
    IN_WAIT_INCR
} in_state_t;

typedef struct out_incr_slot {
    bool     active;
    Window   requestor;
    Atom     property;
    Atom     target_type;
    uint8_t *data;
    size_t   data_len;
    size_t   offset;
    bool     added_prop_mask;
    bool     timer_armed;
    uint64_t last_activity_ms;
} out_incr_slot_t;

struct xwm_clipboard {
    Display              *dpy;
    Window                root;
    Window                win;
    xwm_clip_callbacks_t  cbs;
    void                 *user;

    /* Interned X11 atoms */
    Atom atom_clipboard;
    Atom atom_targets;
    Atom atom_timestamp;
    Atom atom_incr;
    Atom atom_utf8_string;
    Atom atom_text;
    Atom atom_text_plain_utf8;
    Atom atom_text_plain;
    Atom atom_image_png;
    Atom atom_xfer_prop;
    Atom atom_time_prop;

    size_t incr_threshold;
    size_t incr_chunk_size;

    /* Server timestamp tracking */
    Time last_seen_time;

    /* Outgoing ownership state (Win98 -> Linux) */
    bool          owns_clipboard;
    Time          own_time;
    unsigned long own_serial;
    uint8_t      *own_utf8;
    size_t        own_utf8_len;
    uint8_t      *own_latin1;
    size_t        own_latin1_len;
    uint8_t      *own_png;
    size_t        own_png_len;

    /* Concurrent outgoing INCR transfers */
    out_incr_slot_t out_incr[XWM_CLIP_MAX_OUT_INCR];

    /* Incoming transfer state (Linux -> Win98) */
    in_state_t    in_state;
    Atom          in_target;
    Atom          in_fallback_text;
    unsigned long in_req_seq;
    bool          in_has_string;
    bool          in_tried_string;
    uint8_t      *in_buf;
    size_t        in_len;
    size_t        in_cap;
    bool          in_truncated;
    bool          in_timer_armed;
    uint64_t      in_last_activity_ms;
};

/* ============================================================================
 * Internal State Cleanup Helpers
 * ============================================================================ */

static void out_incr_free(xwm_clipboard_t *clip, out_incr_slot_t *slot) {
    if (!slot || !slot->active) {
        return;
    }

    Window req_win = slot->requestor;
    bool restore_mask = slot->added_prop_mask;

    free(slot->data);
    memset(slot, 0, sizeof(*slot));

    if (restore_mask && req_win != None) {
        bool still_used = false;
        for (int i = 0; i < XWM_CLIP_MAX_OUT_INCR; i++) {
            if (clip->out_incr[i].active && clip->out_incr[i].requestor == req_win) {
                still_used = true;
                break;
            }
        }
        if (!still_used) {
            xerr_guard_t g;
            xerr_begin(&g, clip->dpy);
            XWindowAttributes attr;
            if (XGetWindowAttributes(clip->dpy, req_win, &attr)) {
                long new_mask = attr.your_event_mask & ~PropertyChangeMask;
                XSelectInput(clip->dpy, req_win, new_mask);
            }
            XSync(clip->dpy, False);
            xerr_end(&g);
        }
    }
}

static void out_incr_cancel_all(xwm_clipboard_t *clip) {
    for (int i = 0; i < XWM_CLIP_MAX_OUT_INCR; i++) {
        if (clip->out_incr[i].active) {
            out_incr_free(clip, &clip->out_incr[i]);
        }
    }
}

static void in_reset(xwm_clipboard_t *clip) {
    free(clip->in_buf);
    clip->in_buf = NULL;
    clip->in_len = 0;
    clip->in_cap = 0;
    clip->in_state = IN_IDLE;
    clip->in_target = None;
    clip->in_fallback_text = None;
    clip->in_req_seq = 0;
    clip->in_has_string = false;
    clip->in_tried_string = false;
    clip->in_truncated = false;
    clip->in_timer_armed = false;
    clip->in_last_activity_ms = 0;
}

static void own_clear_text(xwm_clipboard_t *clip) {
    free(clip->own_utf8);
    clip->own_utf8 = NULL;
    clip->own_utf8_len = 0;
    free(clip->own_latin1);
    clip->own_latin1 = NULL;
    clip->own_latin1_len = 0;
}

static void own_clear_image(xwm_clipboard_t *clip) {
    free(clip->own_png);
    clip->own_png = NULL;
    clip->own_png_len = 0;
}

static Time clip_fresh_timestamp(xwm_clipboard_t *clip) {
    Time ts = xwm_clip_get_server_time(clip->dpy, clip->win, clip->atom_time_prop);
    if (ts == CurrentTime) {
        ts = clip->last_seen_time;
    }
    if (ts != CurrentTime) {
        clip->last_seen_time = ts;
    }
    return ts;
}

static void clip_claim_ownership(xwm_clipboard_t *clip) {
    /* Cancel any stale Linux -> Win98 fetch since Win98 just replaced clipboard */
    if (clip->in_state != IN_IDLE) {
        in_reset(clip);
        XDeleteProperty(clip->dpy, clip->win, clip->atom_xfer_prop);
    }

    Time ts = clip_fresh_timestamp(clip);
    unsigned long seq = NextRequest(clip->dpy);
    XSetSelectionOwner(clip->dpy, clip->atom_clipboard, clip->win, ts);
    Window owner = XGetSelectionOwner(clip->dpy, clip->atom_clipboard);
    if (owner == clip->win) {
        clip->owns_clipboard = true;
        clip->own_time = ts;
        clip->own_serial = seq;
    } else {
        clip->owns_clipboard = false;
        clip->own_time = CurrentTime;
        clip->own_serial = 0;
    }
    XFlush(clip->dpy);
}

/* ============================================================================
 * Outgoing Selection Request & INCR Handling (Win98 -> Linux)
 * ============================================================================ */

static bool send_selection_notify(xwm_clipboard_t *clip,
                                  const XSelectionRequestEvent *req,
                                  Atom property) {
    XSelectionEvent resp;
    memset(&resp, 0, sizeof(resp));
    resp.type      = SelectionNotify;
    resp.display   = clip->dpy;
    resp.requestor = req->requestor;
    resp.selection = req->selection;
    resp.target    = req->target;
    resp.time      = req->time;
    resp.property  = property;

    xerr_guard_t g;
    xerr_begin(&g, clip->dpy);
    XSendEvent(clip->dpy, req->requestor, False, 0, (XEvent *)&resp);
    XSync(clip->dpy, False);
    bool ok = (g.err == 0);
    xerr_end(&g);
    return ok;
}

static void handle_selection_request(xwm_clipboard_t *clip,
                                     const XSelectionRequestEvent *req) {
    if (!clip->owns_clipboard || req->requestor == None || req->requestor == clip->win) {
        send_selection_notify(clip, req, None);
        return;
    }

    if (req->time != CurrentTime && clip->own_time != CurrentTime &&
        x11_time_is_before(req->time, clip->own_time)) {
        send_selection_notify(clip, req, None);
        return;
    }

    /* Per ICCCM §2.2: obsolete clients may pass property == None -> use target */
    Atom prop = (req->property != None) ? req->property : req->target;
    if (prop == None) {
        send_selection_notify(clip, req, None);
        return;
    }

    if (req->target == clip->atom_targets) {
        Atom targets[8];
        int n = 0;
        targets[n++] = clip->atom_targets;
        targets[n++] = clip->atom_timestamp;
        if (clip->own_utf8 && clip->own_utf8_len > 0) {
            targets[n++] = clip->atom_utf8_string;
            targets[n++] = clip->atom_text_plain_utf8;
            targets[n++] = clip->atom_text_plain;
            targets[n++] = clip->atom_text;
            targets[n++] = XA_STRING;
        }
        if (clip->own_png && clip->own_png_len > 0) {
            targets[n++] = clip->atom_image_png;
        }

        xerr_guard_t g;
        xerr_begin(&g, clip->dpy);
        XChangeProperty(clip->dpy, req->requestor, prop, XA_ATOM, 32,
                        PropModeReplace, (const unsigned char *)targets, n);
        XSync(clip->dpy, False);
        bool ok = (g.err == 0);
        xerr_end(&g);

        send_selection_notify(clip, req, ok ? prop : None);
        return;
    }

    if (req->target == clip->atom_timestamp) {
        long ts_val = (long)clip->own_time;
        xerr_guard_t g;
        xerr_begin(&g, clip->dpy);
        XChangeProperty(clip->dpy, req->requestor, prop, XA_INTEGER, 32,
                        PropModeReplace, (const unsigned char *)&ts_val, 1);
        XSync(clip->dpy, False);
        bool ok = (g.err == 0);
        xerr_end(&g);

        send_selection_notify(clip, req, ok ? prop : None);
        return;
    }

    const uint8_t *payload = NULL;
    size_t payload_len = 0;
    Atom prop_type = req->target;

    if (req->target == clip->atom_utf8_string ||
        req->target == clip->atom_text_plain_utf8 ||
        req->target == clip->atom_text_plain ||
        req->target == clip->atom_text) {
        if (clip->own_utf8 && clip->own_utf8_len > 0) {
            payload = clip->own_utf8;
            payload_len = clip->own_utf8_len;
            if (req->target == clip->atom_text) {
                prop_type = clip->atom_utf8_string;
            }
        }
    } else if (req->target == XA_STRING) {
        if (clip->own_latin1 && clip->own_latin1_len > 0) {
            payload = clip->own_latin1;
            payload_len = clip->own_latin1_len;
            prop_type = XA_STRING;
        }
    } else if (req->target == clip->atom_image_png) {
        if (clip->own_png && clip->own_png_len > 0) {
            payload = clip->own_png;
            payload_len = clip->own_png_len;
            prop_type = clip->atom_image_png;
        }
    }

    if (!payload || payload_len == 0) {
        send_selection_notify(clip, req, None);
        return;
    }

    /* Direct single-shot transfer */
    if (payload_len <= clip->incr_threshold) {
        xerr_guard_t g;
        xerr_begin(&g, clip->dpy);
        XChangeProperty(clip->dpy, req->requestor, prop, prop_type, 8,
                        PropModeReplace, payload, (int)payload_len);
        XSync(clip->dpy, False);
        bool ok = (g.err == 0);
        xerr_end(&g);

        send_selection_notify(clip, req, ok ? prop : None);
        return;
    }

    /* Outgoing INCR transfer (> incr_threshold) */
    /* Purge any stale outgoing INCR for the same (requestor, property) */
    for (int i = 0; i < XWM_CLIP_MAX_OUT_INCR; i++) {
        if (clip->out_incr[i].active &&
            clip->out_incr[i].requestor == req->requestor &&
            clip->out_incr[i].property == prop) {
            out_incr_free(clip, &clip->out_incr[i]);
        }
    }

    int free_idx = -1;
    bool existing_added_mask = false;
    for (int i = 0; i < XWM_CLIP_MAX_OUT_INCR; i++) {
        if (!clip->out_incr[i].active) {
            if (free_idx < 0) free_idx = i;
        } else if (clip->out_incr[i].requestor == req->requestor &&
                   clip->out_incr[i].added_prop_mask) {
            existing_added_mask = true;
        }
    }
    if (free_idx < 0) {
        send_selection_notify(clip, req, None);
        return;
    }

    uint8_t *copy = (uint8_t *)malloc(payload_len);
    if (!copy) {
        send_selection_notify(clip, req, None);
        return;
    }
    memcpy(copy, payload, payload_len);

    bool added_mask = existing_added_mask;
    xerr_guard_t g;
    xerr_begin(&g, clip->dpy);
    XWindowAttributes attr;
    memset(&attr, 0, sizeof(attr));
    if (XGetWindowAttributes(clip->dpy, req->requestor, &attr)) {
        if ((attr.your_event_mask & PropertyChangeMask) == 0) {
            XSelectInput(clip->dpy, req->requestor,
                         attr.your_event_mask | PropertyChangeMask);
            added_mask = true;
        }
    } else if (g.err == 0) {
        g.err = BadWindow;
    }

    if (g.err == 0) {
        unsigned long size_hint = (unsigned long)payload_len;
        XChangeProperty(clip->dpy, req->requestor, prop, clip->atom_incr, 32,
                        PropModeReplace, (const unsigned char *)&size_hint, 1);
    }
    XSync(clip->dpy, False);
    bool ok = (g.err == 0);
    xerr_end(&g);

    if (!ok) {
        free(copy);
        send_selection_notify(clip, req, None);
        return;
    }

    out_incr_slot_t *slot = &clip->out_incr[free_idx];
    slot->active = true;
    slot->requestor = req->requestor;
    slot->property = prop;
    slot->target_type = prop_type;
    slot->data = copy;
    slot->data_len = payload_len;
    slot->offset = 0;
    slot->added_prop_mask = added_mask;
    slot->timer_armed = false;
    slot->last_activity_ms = 0;

    if (!send_selection_notify(clip, req, prop)) {
        out_incr_free(clip, slot);
    }
}

static void handle_outgoing_incr_delete(xwm_clipboard_t *clip, out_incr_slot_t *slot) {
    slot->timer_armed = false;
    slot->last_activity_ms = 0;

    if (slot->offset < slot->data_len) {
        size_t chunk = slot->data_len - slot->offset;
        if (chunk > clip->incr_chunk_size) {
            chunk = clip->incr_chunk_size;
        }

        xerr_guard_t g;
        xerr_begin(&g, clip->dpy);
        XChangeProperty(clip->dpy, slot->requestor, slot->property,
                        slot->target_type, 8, PropModeReplace,
                        slot->data + slot->offset, (int)chunk);
        XSync(clip->dpy, False);
        bool ok = (g.err == 0);
        xerr_end(&g);

        if (!ok) {
            out_incr_free(clip, slot);
            return;
        }
        slot->offset += chunk;
    } else {
        /* All data chunks sent & deleted: write 0-length terminator and free slot */
        xerr_guard_t g;
        xerr_begin(&g, clip->dpy);
        XChangeProperty(clip->dpy, slot->requestor, slot->property,
                        slot->target_type, 8, PropModeReplace,
                        (const unsigned char *)"", 0);
        XSync(clip->dpy, False);
        xerr_end(&g);

        out_incr_free(clip, slot);
    }
}

/* ============================================================================
 * Incoming Selection Request & INCR Handling (Linux -> Win98)
 * ============================================================================ */

static void in_request_target(xwm_clipboard_t *clip, Atom target) {
    free(clip->in_buf);
    clip->in_buf = NULL;
    clip->in_len = 0;
    clip->in_cap = 0;
    clip->in_truncated = false;
    clip->in_state = IN_WAIT_DATA;
    clip->in_target = target;
    clip->in_timer_armed = false;
    clip->in_last_activity_ms = 0;

    XDeleteProperty(clip->dpy, clip->win, clip->atom_xfer_prop);
    Time ts = clip_fresh_timestamp(clip);
    clip->in_req_seq = NextRequest(clip->dpy);
    XConvertSelection(clip->dpy, clip->atom_clipboard, target,
                      clip->atom_xfer_prop, clip->win, ts);
    XFlush(clip->dpy);
}

static void in_try_fallback(xwm_clipboard_t *clip) {
    if (clip->in_target == clip->atom_image_png) {
        if (clip->in_fallback_text != None) {
            Atom next = clip->in_fallback_text;
            clip->in_fallback_text = None;
            clip->in_tried_string = (next == XA_STRING);
            in_request_target(clip, next);
            return;
        }
    } else if (!clip->in_tried_string && clip->in_target != XA_STRING) {
        if (clip->in_has_string || clip->in_target == clip->atom_utf8_string) {
            clip->in_tried_string = true;
            in_request_target(clip, XA_STRING);
            return;
        }
    }
    in_reset(clip);
}

static void in_finalize_data(xwm_clipboard_t *clip, Atom target,
                             const uint8_t *raw, size_t raw_len, bool truncated) {
    if (target == clip->atom_image_png) {
        if (!raw || raw_len == 0 || truncated) {
            in_try_fallback(clip);
            return;
        }
        uint8_t *bgr = NULL;
        uint16_t iw = 0, ih = 0;
        if (png_decode_mem_to_bgr24(raw, raw_len, &bgr, &iw, &ih) == 0 && bgr) {
            size_t bgr_len = (size_t)iw * (size_t)ih * 3u;
            in_reset(clip);
            if (clip->cbs.on_image_bgr) {
                clip->cbs.on_image_bgr(clip->user, iw, ih, bgr, bgr_len);
            }
            free(bgr);
            return;
        }
        /* Invalid/corrupted PNG: fall back to text if also offered */
        in_try_fallback(clip);
        return;
    }

    /* Text targets (UTF8_STRING, text/plain;charset=utf-8, text/plain, TEXT, STRING) */
    if (!raw || raw_len == 0) {
        in_try_fallback(clip);
        return;
    }

    /* Strip trailing NUL bytes emitted by some X11 clients */
    while (raw_len > 0 && raw[raw_len - 1u] == '\0') {
        raw_len--;
    }
    if (raw_len == 0) {
        in_reset(clip);
        return;
    }
    if (raw_len > XWM_CLIP_MAX_BYTES) {
        raw_len = XWM_CLIP_MAX_BYTES;
    }

    uint8_t *utf8_crlf = NULL;
    size_t utf8_crlf_len = 0;
    uint8_t *cp1252_crlf = NULL;
    size_t cp1252_crlf_len = 0;

    if (target == XA_STRING) {
        utf8_crlf = latin1_lf_to_utf8_crlf(raw, raw_len, &utf8_crlf_len);
        if (utf8_crlf) {
            cp1252_crlf = utf8_lf_to_cp1252_crlf(utf8_crlf, utf8_crlf_len, &cp1252_crlf_len);
        }
    } else {
        utf8_crlf = utf8_lf_to_utf8_crlf(raw, raw_len, &utf8_crlf_len);
        cp1252_crlf = utf8_lf_to_cp1252_crlf(raw, raw_len, &cp1252_crlf_len);
    }

    /* Post-expansion cap to <= XWM_CLIP_MAX_BYTES without slicing UTF-8 or \r\n */
    if (utf8_crlf) {
        utf8_crlf_len = utf8_truncate_safe(utf8_crlf, utf8_crlf_len,
                                           XWM_CLIP_MAX_BYTES, true);
    }
    if (cp1252_crlf) {
        cp1252_crlf_len = bytes_truncate_crlf_safe(cp1252_crlf, cp1252_crlf_len,
                                                   XWM_CLIP_MAX_BYTES);
    }

    /* Reset incoming state BEFORE callback (re-entrancy safe) */
    in_reset(clip);

    if (utf8_crlf && cp1252_crlf && utf8_crlf_len > 0) {
        if (clip->cbs.on_text_utf8) {
            clip->cbs.on_text_utf8(clip->user, utf8_crlf, utf8_crlf_len,
                                   cp1252_crlf, cp1252_crlf_len);
        }
    }
    free(utf8_crlf);
    free(cp1252_crlf);
}

static void handle_selection_notify(xwm_clipboard_t *clip, const XSelectionEvent *sn) {
    if (clip->in_state == IN_IDLE) {
        return;
    }
    if (clip->in_req_seq != 0 && (long)(sn->serial - clip->in_req_seq) < 0) {
        return;
    }

    if (clip->in_state == IN_WAIT_TARGETS) {
        if (sn->target != clip->atom_targets) {
            return;
        }
        if (sn->property == None) {
            /* Owner doesn't implement TARGETS: try UTF8_STRING -> STRING directly */
            clip->in_fallback_text = None;
            clip->in_has_string = true;
            clip->in_tried_string = false;
            in_request_target(clip, clip->atom_utf8_string);
            return;
        }

        Atom actual_type = None;
        int actual_format = 0;
        unsigned long nitems = 0;
        unsigned long bytes_after = 0;
        unsigned char *prop_data = NULL;

        xerr_guard_t g;
        xerr_begin(&g, clip->dpy);
        int rc = XGetWindowProperty(clip->dpy, clip->win, sn->property,
                                    0, 4096, True /* delete */, AnyPropertyType,
                                    &actual_type, &actual_format,
                                    &nitems, &bytes_after, &prop_data);
        if (bytes_after > 0) {
            XDeleteProperty(clip->dpy, clip->win, sn->property);
        }
        xerr_end(&g);

        if (rc != Success || !prop_data || actual_type != XA_ATOM ||
            actual_format != 32 || nitems == 0) {
            if (prop_data) XFree(prop_data);
            clip->in_fallback_text = None;
            clip->in_has_string = true;
            clip->in_tried_string = false;
            in_request_target(clip, clip->atom_utf8_string);
            return;
        }

        const Atom *atoms = (const Atom *)prop_data;
        bool has_png = false;
        bool has_utf8 = false;
        bool has_text_plain_utf8 = false;
        bool has_text_plain = false;
        bool has_text = false;
        bool has_string = false;

        for (unsigned long i = 0; i < nitems; i++) {
            Atom a = atoms[i];
            if (a == clip->atom_image_png) has_png = true;
            else if (a == clip->atom_utf8_string) has_utf8 = true;
            else if (a == clip->atom_text_plain_utf8) has_text_plain_utf8 = true;
            else if (a == clip->atom_text_plain) has_text_plain = true;
            else if (a == clip->atom_text) has_text = true;
            else if (a == XA_STRING) has_string = true;
        }
        XFree(prop_data);

        Atom best_text = None;
        if (has_utf8) best_text = clip->atom_utf8_string;
        else if (has_text_plain_utf8) best_text = clip->atom_text_plain_utf8;
        else if (has_text_plain) best_text = clip->atom_text_plain;
        else if (has_text) best_text = clip->atom_text;
        else if (has_string) best_text = XA_STRING;

        if (has_png) {
            /* Prefer image/png even when text/plain is also offered; keep text fallback */
            clip->in_fallback_text = best_text;
            clip->in_has_string = has_string;
            clip->in_tried_string = false;
            in_request_target(clip, clip->atom_image_png);
        } else if (best_text != None) {
            clip->in_fallback_text = None;
            clip->in_has_string = has_string;
            clip->in_tried_string = (best_text == XA_STRING);
            in_request_target(clip, best_text);
        } else {
            in_reset(clip);
        }
        return;
    }

    if (clip->in_state == IN_WAIT_DATA) {
        if (sn->target != clip->in_target) {
            return;
        }
        if (sn->property == None) {
            in_try_fallback(clip);
            return;
        }

        Atom actual_type = None;
        int actual_format = 0;
        unsigned long nitems = 0;
        unsigned long bytes_after = 0;
        unsigned char *prop_data = NULL;

        xerr_guard_t g;
        xerr_begin(&g, clip->dpy);
        int rc = XGetWindowProperty(clip->dpy, clip->win, sn->property,
                                    0, (long)(XWM_CLIP_MAX_BYTES / 4u),
                                    True /* delete */, AnyPropertyType,
                                    &actual_type, &actual_format,
                                    &nitems, &bytes_after, &prop_data);
        if (bytes_after > 0) {
            XDeleteProperty(clip->dpy, clip->win, sn->property);
        }
        xerr_end(&g);

        if (rc != Success || actual_type == None) {
            if (prop_data) XFree(prop_data);
            in_try_fallback(clip);
            return;
        }

        if (actual_type == clip->atom_incr) {
            /* Deleting the INCR property above signals owner to send chunk #1 */
            if (prop_data) XFree(prop_data);
            free(clip->in_buf);
            clip->in_buf = NULL;
            clip->in_len = 0;
            clip->in_cap = 0;
            clip->in_truncated = false;
            clip->in_state = IN_WAIT_INCR;
            clip->in_timer_armed = false;
            clip->in_last_activity_ms = 0;
            return;
        }

        size_t byte_len = (actual_format == 8) ? (size_t)nitems : 0u;
        bool truncated = (bytes_after > 0);
        Atom target = clip->in_target;
        in_finalize_data(clip, target, prop_data, byte_len, truncated);
        if (prop_data) {
            XFree(prop_data);
        }
        return;
    }
}

static void handle_incoming_incr_chunk(xwm_clipboard_t *clip) {
    Atom actual_type = None;
    int actual_format = 0;
    unsigned long nitems = 0;
    unsigned long bytes_after = 0;
    unsigned char *prop_data = NULL;

    xerr_guard_t g;
    xerr_begin(&g, clip->dpy);
    int rc = XGetWindowProperty(clip->dpy, clip->win, clip->atom_xfer_prop,
                                0, (long)(XWM_CLIP_MAX_BYTES / 4u),
                                True /* delete */, AnyPropertyType,
                                &actual_type, &actual_format,
                                &nitems, &bytes_after, &prop_data);
    if (bytes_after > 0) {
        XDeleteProperty(clip->dpy, clip->win, clip->atom_xfer_prop);
    }
    xerr_end(&g);

    if (rc != Success || actual_type == None) {
        if (prop_data) XFree(prop_data);
        return;
    }

    if (actual_type == clip->atom_incr) {
        if (prop_data) XFree(prop_data);
        return;
    }

    clip->in_timer_armed = false;
    clip->in_last_activity_ms = 0;

    if (nitems == 0) {
        /* 0-length terminator property: INCR transfer complete */
        if (prop_data) XFree(prop_data);
        uint8_t *buf = clip->in_buf;
        size_t len = clip->in_len;
        bool truncated = clip->in_truncated;
        Atom target = clip->in_target;
        clip->in_buf = NULL;
        clip->in_len = 0;
        clip->in_cap = 0;
        in_finalize_data(clip, target, buf, len, truncated);
        free(buf);
        return;
    }

    if (actual_format == 8 && prop_data) {
        size_t chunk_len = (size_t)nitems;
        if (bytes_after > 0) {
            clip->in_truncated = true;
        }
        if (clip->in_len < XWM_CLIP_MAX_BYTES) {
            size_t avail = XWM_CLIP_MAX_BYTES - clip->in_len;
            size_t copy_len = chunk_len;
            if (copy_len > avail) {
                copy_len = avail;
                clip->in_truncated = true;
            }
            size_t need = clip->in_len + copy_len;
            if (need > clip->in_cap) {
                size_t ncap = clip->in_cap ? clip->in_cap : 65536u;
                while (ncap < need) {
                    if (ncap > XWM_CLIP_MAX_BYTES / 2u) {
                        ncap = XWM_CLIP_MAX_BYTES;
                        break;
                    }
                    ncap *= 2u;
                }
                if (ncap < need) {
                    ncap = need;
                }
                uint8_t *nb = (uint8_t *)realloc(clip->in_buf, ncap);
                if (nb) {
                    clip->in_buf = nb;
                    clip->in_cap = ncap;
                } else {
                    copy_len = 0;
                    clip->in_truncated = true;
                }
            }
            if (copy_len > 0) {
                memcpy(clip->in_buf + clip->in_len, prop_data, copy_len);
                clip->in_len += copy_len;
            }
        } else {
            clip->in_truncated = true;
        }
    }

    if (prop_data) {
        XFree(prop_data);
    }
}

/* ============================================================================
 * Public API Implementation
 * ============================================================================ */

xwm_clipboard_t *xwm_clip_create(Display *dpy, Window root,
                                 const xwm_clip_callbacks_t *cbs, void *user) {
    if (!dpy) {
        return NULL;
    }
    if (root == None) {
        root = DefaultRootWindow(dpy);
    }

    xwm_clipboard_t *clip = (xwm_clipboard_t *)calloc(1, sizeof(*clip));
    if (!clip) {
        return NULL;
    }

    clip->dpy = dpy;
    clip->root = root;
    if (cbs) {
        clip->cbs = *cbs;
    }
    clip->user = user;
    clip->last_seen_time = CurrentTime;
    clip->own_time = CurrentTime;

    XSetWindowAttributes swa;
    memset(&swa, 0, sizeof(swa));
    swa.event_mask = PropertyChangeMask;
    clip->win = XCreateWindow(dpy, root, -10, -10, 1, 1, 0,
                              0, InputOnly, CopyFromParent,
                              CWEventMask, &swa);
    if (clip->win == None) {
        free(clip);
        return NULL;
    }

    clip->atom_clipboard       = XInternAtom(dpy, "CLIPBOARD", False);
    clip->atom_targets         = XInternAtom(dpy, "TARGETS", False);
    clip->atom_timestamp       = XInternAtom(dpy, "TIMESTAMP", False);
    clip->atom_incr            = XInternAtom(dpy, "INCR", False);
    clip->atom_utf8_string     = XInternAtom(dpy, "UTF8_STRING", False);
    clip->atom_text            = XInternAtom(dpy, "TEXT", False);
    clip->atom_text_plain_utf8 = XInternAtom(dpy, "text/plain;charset=utf-8", False);
    clip->atom_text_plain      = XInternAtom(dpy, "text/plain", False);
    clip->atom_image_png       = XInternAtom(dpy, "image/png", False);
    clip->atom_xfer_prop       = XInternAtom(dpy, "_XWM_CLIP_DATA", False);
    clip->atom_time_prop       = XInternAtom(dpy, "_XWM_CLIP_TIME", False);

    long max_req_units = XMaxRequestSize(dpy);
    size_t half_max = (max_req_units > 0)
        ? ((size_t)max_req_units * 2u)
        : XWM_CLIP_INCR_THRESHOLD;
    clip->incr_threshold = (half_max < XWM_CLIP_INCR_THRESHOLD)
        ? half_max
        : XWM_CLIP_INCR_THRESHOLD;
    if (clip->incr_threshold < 4096u) {
        clip->incr_threshold = 4096u;
    }
    clip->incr_chunk_size = clip->incr_threshold;

    XFlush(dpy);
    return clip;
}

void xwm_clip_destroy(xwm_clipboard_t *clip) {
    if (!clip) {
        return;
    }
    out_incr_cancel_all(clip);
    in_reset(clip);
    own_clear_text(clip);
    own_clear_image(clip);

    if (clip->win != None) {
        xerr_guard_t g;
        xerr_begin(&g, clip->dpy);
        XDestroyWindow(clip->dpy, clip->win);
        XSync(clip->dpy, False);
        xerr_end(&g);
        clip->win = None;
    }

    free(clip);
}

Window xwm_clip_window(const xwm_clipboard_t *clip) {
    return clip ? clip->win : None;
}

bool xwm_clip_owns_selection(const xwm_clipboard_t *clip) {
    return clip ? clip->owns_clipboard : false;
}

void xwm_clip_set_utf8(xwm_clipboard_t *clip, const uint8_t *utf8, size_t len) {
    if (!clip || !utf8 || len == 0 || len > XWM_CLIP_MAX_BYTES) {
        return;
    }

    size_t norm_len = 0;
    uint8_t *norm_utf8 = utf8_crlf_to_lf(utf8, len, &norm_len);
    if (!norm_utf8 || norm_len == 0) {
        free(norm_utf8);
        return;
    }

    size_t lat_len = 0;
    uint8_t *lat = utf8_lf_to_cp1252_lf(norm_utf8, norm_len, &lat_len);
    if (!lat) {
        free(norm_utf8);
        return;
    }

    own_clear_image(clip);
    own_clear_text(clip);
    clip->own_utf8 = norm_utf8;
    clip->own_utf8_len = norm_len;
    clip->own_latin1 = lat;
    clip->own_latin1_len = lat_len;

    clip_claim_ownership(clip);
}

void xwm_clip_set_cp1252(xwm_clipboard_t *clip, const uint8_t *cp1252, size_t len) {
    if (!clip || !cp1252 || len == 0 || len > XWM_CLIP_MAX_BYTES) {
        return;
    }

    size_t ulen = 0;
    uint8_t *utf8 = cp1252_crlf_to_utf8_lf(cp1252, len, &ulen);
    if (!utf8 || ulen == 0) {
        free(utf8);
        return;
    }
    if (ulen > XWM_CLIP_MAX_BYTES) {
        ulen = utf8_truncate_safe(utf8, ulen, XWM_CLIP_MAX_BYTES, false);
        if (ulen == 0) {
            free(utf8);
            return;
        }
    }

    size_t lat_len = 0;
    uint8_t *lat = utf8_crlf_to_lf(cp1252, len, &lat_len);
    if (!lat) {
        free(utf8);
        return;
    }

    own_clear_image(clip);
    own_clear_text(clip);
    clip->own_utf8 = utf8;
    clip->own_utf8_len = ulen;
    clip->own_latin1 = lat;
    clip->own_latin1_len = lat_len;

    clip_claim_ownership(clip);
}

void xwm_clip_set_image_bgr(xwm_clipboard_t *clip, uint16_t width, uint16_t height,
                            const uint8_t *bgr24, size_t bgr_len) {
    if (!clip || !bgr24 || width == 0 || height == 0 || width > 2048 || height > 2048) {
        return;
    }
    size_t need = (size_t)width * (size_t)height * 3u;
    if (bgr_len < need) {
        return;
    }

    uint8_t *png_buf = NULL;
    size_t png_len = 0;
    if (png_encode_bgr24_to_mem(bgr24, width, height, &png_buf, &png_len) != 0 ||
        !png_buf || png_len == 0) {
        free(png_buf);
        return;
    }

    own_clear_text(clip);
    own_clear_image(clip);
    clip->own_png = png_buf;
    clip->own_png_len = png_len;

    clip_claim_ownership(clip);
}

void xwm_clip_request_from_linux(xwm_clipboard_t *clip) {
    if (!clip) {
        return;
    }

    /* Zero self-echo: query live server owner so we never echo ourselves AND
     * never miss a copy if XFixesSelectionNotify arrives before SelectionClear. */
    Window owner = XGetSelectionOwner(clip->dpy, clip->atom_clipboard);
    if (owner == None || owner == clip->win) {
        return;
    }
    if (clip->owns_clipboard) {
        clip->owns_clipboard = false;
        clip->own_time = CurrentTime;
        clip->own_serial = 0;
        out_incr_cancel_all(clip);
    }

    in_reset(clip);
    XDeleteProperty(clip->dpy, clip->win, clip->atom_xfer_prop);

    Time ts = clip_fresh_timestamp(clip);
    clip->in_state = IN_WAIT_TARGETS;
    clip->in_target = clip->atom_targets;
    clip->in_timer_armed = false;
    clip->in_last_activity_ms = 0;
    clip->in_req_seq = NextRequest(clip->dpy);

    XConvertSelection(clip->dpy, clip->atom_clipboard, clip->atom_targets,
                      clip->atom_xfer_prop, clip->win, ts);
    XFlush(clip->dpy);
}

static void clip_note_event_time(xwm_clipboard_t *clip, const XEvent *ev) {
    Time ev_time = CurrentTime;
    switch (ev->type) {
    case KeyPress:
    case KeyRelease:
        ev_time = ev->xkey.time;
        break;
    case ButtonPress:
    case ButtonRelease:
        ev_time = ev->xbutton.time;
        break;
    case MotionNotify:
        ev_time = ev->xmotion.time;
        break;
    case EnterNotify:
    case LeaveNotify:
        ev_time = ev->xcrossing.time;
        break;
    case PropertyNotify:
        ev_time = ev->xproperty.time;
        break;
    case SelectionClear:
        ev_time = ev->xselectionclear.time;
        break;
    case SelectionRequest:
        ev_time = ev->xselectionrequest.time;
        break;
    case SelectionNotify:
        ev_time = ev->xselection.time;
        break;
    default:
        break;
    }
    if (ev_time != CurrentTime) {
        clip->last_seen_time = ev_time;
    }
}

bool xwm_clip_handle_event(xwm_clipboard_t *clip, const XEvent *ev) {
    if (!clip || !ev) {
        return false;
    }

    clip_note_event_time(clip, ev);

    switch (ev->type) {
    case SelectionClear:
        if (ev->xselectionclear.window == clip->win &&
            ev->xselectionclear.selection == clip->atom_clipboard) {
            if (clip->own_serial != 0 &&
                (long)(ev->xselectionclear.serial - clip->own_serial) < 0) {
                return true;
            }
            if (ev->xselectionclear.time != CurrentTime &&
                clip->own_time != CurrentTime &&
                x11_time_is_before(ev->xselectionclear.time, clip->own_time)) {
                return true;
            }
            clip->owns_clipboard = false;
            clip->own_time = CurrentTime;
            clip->own_serial = 0;
            out_incr_cancel_all(clip);
            return true;
        }
        return false;

    case SelectionRequest:
        if (ev->xselectionrequest.owner == clip->win &&
            ev->xselectionrequest.selection == clip->atom_clipboard) {
            handle_selection_request(clip, &ev->xselectionrequest);
            return true;
        }
        return false;

    case SelectionNotify:
        if (ev->xselection.requestor == clip->win &&
            ev->xselection.selection == clip->atom_clipboard) {
            handle_selection_notify(clip, &ev->xselection);
            return true;
        }
        return false;

    case PropertyNotify:
        if (ev->xproperty.window == clip->win) {
            if (ev->xproperty.atom == clip->atom_xfer_prop &&
                ev->xproperty.state == PropertyNewValue &&
                clip->in_state == IN_WAIT_INCR) {
                handle_incoming_incr_chunk(clip);
            }
            return true;
        }
        for (int i = 0; i < XWM_CLIP_MAX_OUT_INCR; i++) {
            out_incr_slot_t *slot = &clip->out_incr[i];
            if (slot->active &&
                ev->xproperty.window == slot->requestor &&
                ev->xproperty.atom == slot->property) {
                if (ev->xproperty.state == PropertyDelete) {
                    handle_outgoing_incr_delete(clip, slot);
                }
                return true;
            }
        }
        return false;

    case DestroyNotify:
        for (int i = 0; i < XWM_CLIP_MAX_OUT_INCR; i++) {
            if (clip->out_incr[i].active &&
                clip->out_incr[i].requestor == ev->xdestroywindow.window) {
                out_incr_free(clip, &clip->out_incr[i]);
            }
        }
        /* Never consume DestroyNotify so caller can handle its own windows */
        return false;

    default:
        return false;
    }
}

void xwm_clip_tick(xwm_clipboard_t *clip, uint64_t now_ms) {
    if (!clip) {
        return;
    }

    for (int i = 0; i < XWM_CLIP_MAX_OUT_INCR; i++) {
        out_incr_slot_t *slot = &clip->out_incr[i];
        if (!slot->active) {
            continue;
        }
        if (!slot->timer_armed) {
            slot->last_activity_ms = now_ms;
            slot->timer_armed = true;
        } else if (now_ms >= slot->last_activity_ms &&
                   (now_ms - slot->last_activity_ms) >= XWM_CLIP_INCR_TIMEOUT_MS) {
            out_incr_free(clip, slot);
        }
    }

    if (clip->in_state != IN_IDLE) {
        if (!clip->in_timer_armed) {
            clip->in_last_activity_ms = now_ms;
            clip->in_timer_armed = true;
        } else if (now_ms >= clip->in_last_activity_ms &&
                   (now_ms - clip->in_last_activity_ms) >= XWM_CLIP_INCR_TIMEOUT_MS) {
            in_reset(clip);
            XDeleteProperty(clip->dpy, clip->win, clip->atom_xfer_prop);
            XFlush(clip->dpy);
        }
    }
}
