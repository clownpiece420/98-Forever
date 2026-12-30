/*
 * portal98.c - Native Windows 98 SE Stage-1/2/3 Linux Application Portal Client
 *
 * Features:
 *   - Stage-3 True GPU-to-GPU Zero-Copy DMA-BUF Chroma-Key Overlay (0% Guest CPU)
 *   - Zero-latency IVSHMEM live window rect sync (<1 us, 0-frame drag lag, #43)
 *   - Multi-window & owned dialog support + unclipped overflow WS_POPUP menus (#48, #5)
 *   - Universal AT Set-1 scancode keyboard + modifier/lock sync (#6)
 *   - Extended mouse buttons & horizontal scroll fallback (#51)
 *   - Per-app INI window geometry persistence & cascade (#54)
 *   - Full EWMH CSD borderless windows, live icons, dynamic cursors, fullscreen,
 *     focus sync, graceful close, and rich text + PNG/DIB clipboard (#19,#26,#28,#45-#49)
 *
 * Pure Win32 API (KERNEL32 + USER32 + GDI32 + WS2_32), zero CRT dependencies!
 */

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <ole2.h>
#include <commdlg.h>
#include <stdint.h>

#include "portal_proto.h"
#include "stage3_ipc.h"

_Static_assert(sizeof(stage3_shm_slot_t) == 256u, "slot size");
_Static_assert(sizeof(stage3_shm_page_t) == 3136u, "page size");

#define PORTAL_WND_CLASS    "Win98LinuxPortalWnd"
#define ZORDER_MAX_WINS     256u
#define ZORDER_MAX_WALK     4096u

/* Ring-0 \\.\VIOGPU9 Stage-2/3 IVSHMEM mapping IOCTL (matches viogpu_ioctl.h) */
#define IOCTL_VIOGPU_MAP_PORTAL_SHM 0x30u

#pragma pack(push, 1)
typedef struct viogpu_portal_shm {
    uint32_t linear_addr;
    uint32_t size_bytes;
    uint32_t phys_addr;
    uint32_t pci_bdf;
} viogpu_portal_shm_t;
#pragma pack(pop)

#ifndef WM_MOUSEWHEEL
#define WM_MOUSEWHEEL   0x020A
#endif
#ifndef WM_XBUTTONDOWN
#define WM_XBUTTONDOWN  0x020B
#endif
#ifndef WM_XBUTTONUP
#define WM_XBUTTONUP    0x020C
#endif
#ifndef WM_MOUSEHWHEEL
#define WM_MOUSEHWHEEL  0x020E
#endif
#ifndef XBUTTON1
#define XBUTTON1        0x0001
#endif
#ifndef XBUTTON2
#define XBUTTON2        0x0002
#endif
#ifndef MA_NOACTIVATE
#define MA_NOACTIVATE   3
#endif
#ifndef SW_SHOWNOACTIVATE
#define SW_SHOWNOACTIVATE 4
#endif
#ifndef SC_KEYMENU
#define SC_KEYMENU      0xF100
#endif
#ifndef WM_CANCELMODE
#define WM_CANCELMODE   0x001F
#endif
#ifndef WM_CAPTURECHANGED
#define WM_CAPTURECHANGED 0x0215
#endif
#ifndef WM_SETTINGCHANGE
#define WM_SETTINGCHANGE 0x001A
#endif
#ifndef SPI_SETCURSORS
#define SPI_SETCURSORS  0x0057
#endif
#ifndef SPI_SETWORKAREA
#define SPI_SETWORKAREA 0x002F
#endif
#ifndef WM_DISPLAYCHANGE
#define WM_DISPLAYCHANGE 0x007E
#endif
#ifndef HTTRANSPARENT
#define HTTRANSPARENT   (-1)
#endif
#ifndef WM_SIZING
#define WM_SIZING       0x0214
#endif
#ifndef WMSZ_LEFT
#define WMSZ_LEFT        1
#define WMSZ_RIGHT       2
#define WMSZ_TOP         3
#define WMSZ_TOPLEFT     4
#define WMSZ_TOPRIGHT    5
#define WMSZ_BOTTOM      6
#define WMSZ_BOTTOMLEFT  7
#define WMSZ_BOTTOMRIGHT 8
#endif
#ifndef CF_UNICODETEXT
#define CF_UNICODETEXT   13
#endif

#define MAX_PORTAL_WINS     16u
#define PORTAL_GEOM_INI     "C:\\WINDOWS\\PORTAL98.INI"

#define WM_APP_FRAME        (WM_APP + 1)
#define WM_APP_TITLE        (WM_APP + 2)
#define WM_APP_STATUS       (WM_APP + 3)
#define WM_APP_CLIPDATA     (WM_APP + 4)
#define WM_APP_STAGE3_SYNC  (WM_APP + 5)
#define WM_APP_ICON         (WM_APP + 6)
#define WM_APP_ATTENTION    (WM_APP + 7)
#define WM_APP_CURSOR       (WM_APP + 8)
#define WM_APP_FULLSCREEN   (WM_APP + 9)
#define WM_APP_CSD_MODE     (WM_APP + 10)
#define WM_APP_WM_ACTION    (WM_APP + 11)
#define WM_APP_CLIPIMG      (WM_APP + 12)
#define WM_APP_CONNECTED    (WM_APP + 13)
#define WM_APP_SUBWIN_OPEN  (WM_APP + 14)
#define WM_APP_SUBWIN_CLOSE (WM_APP + 15)
#define WM_APP_SUBWIN_GEOM  (WM_APP + 16)
#define WM_APP_SLOT_UPDATE  (WM_APP + 17)
#define WM_APP_RAISE        (WM_APP + 18)
#define WM_APP_DND_START    (WM_APP + 19)
#define WM_APP_SIZE_HINTS   (WM_APP + 20)
#define WM_APP_INPUT_SHAPE  (WM_APP + 21)
#define WM_APP_CLIP_UTF8    (WM_APP + 22)
#define WM_APP_SLOT_READY   (WM_APP + 23)
#define WM_APP_TERM_STATE   (WM_APP + 24)
#define WM_APP_TERM_SCROLL  (WM_APP + 25)
#define WM_APP_TERM_CTXMENU (WM_APP + 26)

/* Native Win32 Terminal Menu Bar Command IDs (when hosting Linux Terminal) */
#define IDM_TERM_NEW_WIN    4001
#define IDM_TERM_EXIT       4002
#define IDM_TERM_COPY       4010
#define IDM_TERM_PASTE      4011
#define IDM_TERM_CLEAR      4012
#define IDM_TERM_ZOOM_IN    4020
#define IDM_TERM_ZOOM_OUT   4021
#define IDM_TERM_ZOOM_RST   4022
#define IDM_TERM_SCROLLBAR  4023
#define IDM_TERM_SCH_BASE   4030  /* 4030..4036 (7 presets) */
#define IDM_TERM_CUST_FG    4040
#define IDM_TERM_CUST_BG    4041
#define IDM_TERM_FONT_BASE  4050  /* 4050..4053 (4 font families) */
#define IDM_TERM_SIZE_BASE  4060  /* 4060..4066 (7 sizes) */
#define IDM_TERM_CUR_BLOCK  4070
#define IDM_TERM_CUR_IBEAM  4071
#define IDM_TERM_CUR_UNDER  4072
#define IDM_TERM_CUR_BLINK  4073
#define IDM_TERM_ABOUT      4080

#define TIMER_RESIZE        1
#define TIMER_CLIP_PULL     2
#define TIMER_AUTOTEST      3
#define TIMER_RECT_SYNC     4
#define TIMER_FLASH         5
#define TIMER_SHOW_READY    6
#define TIMER_ZORDER_SYNC   7

/* ============================================================================
 * Zero-CRT Helpers
 * ============================================================================ */
static void m_memset(void *dst, uint8_t v, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    while (n--) *p++ = v;
}

static void m_memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) *d++ = *s++;
}

static size_t m_strlen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

static void m_strcopy(char *dst, size_t dstsz, const char *src) {
    size_t i = 0;
    if (dstsz == 0) return;
    while (src[i] && i + 1 < dstsz) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static void m_strcat(char *dst, size_t dstsz, const char *src) {
    size_t i = m_strlen(dst), j = 0;
    while (src[j] && i + 1 < dstsz) {
        dst[i++] = src[j++];
    }
    dst[i] = '\0';
}

static int m_strstarts(const char *s, const char *pfx) {
    while (*pfx) {
        if (*s++ != *pfx++) return 0;
    }
    return 1;
}

static int m_streq(const char *a, const char *b) {
    while (*a && *b) {
        if (*a++ != *b++) return 0;
    }
    return (*a == *b) ? 1 : 0;
}

static uint32_t fnv1a_bytes(uint32_t h, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    while (len--) {
        h ^= (uint32_t)(*p++);
        h *= 16777619u;
    }
    return h;
}

static int m_atoi(const char *s) {
    int sign = 1, v = 0;
    if (*s == '-') { sign = -1; s++; }
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        s++;
    }
    return v * sign;
}

static void m_i32_to_str(int32_t v, char *out) {
    char tmp[16];
    int n = 0, i = 0;
    uint32_t uv;
    if (v < 0) {
        out[i++] = '-';
        uv = (uint32_t)(-v);
    } else {
        uv = (uint32_t)v;
    }
    if (uv == 0) { out[i++] = '0'; out[i] = '\0'; return; }
    while (uv > 0 && n < 15) {
        tmp[n++] = (char)('0' + (uv % 10u));
        uv /= 10u;
    }
    while (n > 0) out[i++] = tmp[--n];
    out[i] = '\0';
}

static void m_u32_to_str(uint32_t v, char *out) {
    char tmp[16];
    int n = 0, i = 0;
    if (v == 0) { out[0] = '0'; out[1] = '\0'; return; }
    while (v > 0 && n < 15) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0) out[i++] = tmp[--n];
    out[i] = '\0';
}

static uint32_t parse_ipv4(const char *s) {
    uint32_t oct[4] = {0, 0, 0, 0};
    int idx = 0;
    while (*s && idx < 4) {
        if (*s >= '0' && *s <= '9') {
            oct[idx] = oct[idx] * 10u + (uint32_t)(*s - '0');
        } else if (*s == '.') {
            idx++;
        } else {
            break;
        }
        s++;
    }
    if (idx != 3) return 0x0202000Au; /* fallback 10.0.2.2 */
    return (oct[0] & 0xFFu) | ((oct[1] & 0xFFu) << 8) |
           ((oct[2] & 0xFFu) << 16) | ((oct[3] & 0xFFu) << 24);
}

/* ============================================================================
 * Self-Contained Zero-CRT UTF-8 <-> UTF-16LE & CP1252 Converters
 * ============================================================================ */
static uint32_t utf8_decode_one(const uint8_t *s, size_t len, size_t *pos) {
    size_t i = *pos;
    if (i >= len) return 0u;
    uint8_t b0 = s[i++];
    if (b0 < 0x80u) {
        *pos = i;
        return (uint32_t)b0;
    }
    if ((b0 & 0xE0u) == 0xC0u && i < len) {
        uint8_t b1 = s[i];
        if ((b1 & 0xC0u) == 0x80u) {
            uint32_t cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
            if (cp >= 0x80u) { *pos = i + 1u; return cp; }
        }
    } else if ((b0 & 0xF0u) == 0xE0u && i + 1u < len) {
        uint8_t b1 = s[i], b2 = s[i + 1u];
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
            uint32_t cp = ((uint32_t)(b0 & 0x0Fu) << 12) |
                          ((uint32_t)(b1 & 0x3Fu) << 6) |
                          (uint32_t)(b2 & 0x3Fu);
            if (cp >= 0x800u && (cp < 0xD800u || cp > 0xDFFFu)) {
                *pos = i + 2u;
                return cp;
            }
        }
    } else if ((b0 & 0xF8u) == 0xF0u && i + 2u < len) {
        uint8_t b1 = s[i], b2 = s[i + 1u], b3 = s[i + 2u];
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u && (b3 & 0xC0u) == 0x80u) {
            uint32_t cp = ((uint32_t)(b0 & 0x07u) << 18) |
                          ((uint32_t)(b1 & 0x3Fu) << 12) |
                          ((uint32_t)(b2 & 0x3Fu) << 6) |
                          (uint32_t)(b3 & 0x3Fu);
            if (cp >= 0x10000u && cp <= 0x10FFFFu) {
                *pos = i + 3u;
                return cp;
            }
        }
    }
    *pos = i;
    return 0xFFFDu;
}

static size_t utf8_to_utf16le(const uint8_t *src, size_t src_len, uint16_t *dst, size_t dst_cap) {
    size_t pos = 0, out = 0;
    size_t lim = (dst && dst_cap > 0) ? (dst_cap - 1u) : 0u;
    while (pos < src_len) {
        uint32_t cp = utf8_decode_one(src, src_len, &pos);
        if (cp == 0u) break;
        if (cp <= 0xFFFFu) {
            if (dst) {
                if (out >= lim) break;
                dst[out] = (uint16_t)cp;
            }
            out++;
        } else {
            uint32_t v = cp - 0x10000u;
            if (dst) {
                if (out + 1u >= lim) break;
                dst[out]      = (uint16_t)(0xD800u + (v >> 10));
                dst[out + 1u] = (uint16_t)(0xDC00u + (v & 0x3FFu));
            }
            out += 2u;
        }
    }
    if (dst && dst_cap > 0) dst[out] = 0u;
    return out;
}

static size_t utf16le_to_utf8(const uint16_t *src, size_t src_units, uint8_t *dst, size_t dst_cap) {
    size_t i = 0, out = 0;
    size_t lim = (dst && dst_cap > 0) ? (dst_cap - 1u) : 0u;
    while (i < src_units) {
        uint16_t u0 = src[i++];
        if (u0 == 0u) break;
        uint32_t cp;
        if (u0 >= 0xD800u && u0 <= 0xDBFFu) {
            if (i < src_units && src[i] >= 0xDC00u && src[i] <= 0xDFFFu) {
                uint16_t u1 = src[i++];
                cp = 0x10000u + (((uint32_t)(u0 - 0xD800u) << 10) | (uint32_t)(u1 - 0xDC00u));
            } else {
                cp = 0xFFFDu;
            }
        } else if (u0 >= 0xDC00u && u0 <= 0xDFFFu) {
            cp = 0xFFFDu;
        } else {
            cp = (uint32_t)u0;
        }

        if (cp < 0x80u) {
            if (dst) {
                if (out >= lim) break;
                dst[out] = (uint8_t)cp;
            }
            out++;
        } else if (cp < 0x800u) {
            if (dst) {
                if (out + 1u >= lim) break;
                dst[out]      = (uint8_t)(0xC0u | (cp >> 6));
                dst[out + 1u] = (uint8_t)(0x80u | (cp & 0x3Fu));
            }
            out += 2u;
        } else if (cp < 0x10000u) {
            if (dst) {
                if (out + 2u >= lim) break;
                dst[out]      = (uint8_t)(0xE0u | (cp >> 12));
                dst[out + 1u] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
                dst[out + 2u] = (uint8_t)(0x80u | (cp & 0x3Fu));
            }
            out += 3u;
        } else {
            if (dst) {
                if (out + 3u >= lim) break;
                dst[out]      = (uint8_t)(0xF0u | (cp >> 18));
                dst[out + 1u] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
                dst[out + 2u] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
                dst[out + 3u] = (uint8_t)(0x80u | (cp & 0x3Fu));
            }
            out += 4u;
        }
    }
    if (dst && dst_cap > 0) dst[out] = 0u;
    return out;
}

static uint8_t unicode_to_cp1252(uint32_t cp) {
    if (cp < 0x80u) return (uint8_t)cp;
    if (cp >= 0xA0u && cp <= 0xFFu) return (uint8_t)cp;
    switch (cp) {
    case 0x20ACu: return 0x80u;
    case 0x201Au: return 0x82u;
    case 0x0192u: return 0x83u;
    case 0x201Eu: return 0x84u;
    case 0x2026u: return 0x85u;
    case 0x2020u: return 0x86u;
    case 0x2021u: return 0x87u;
    case 0x02C6u: return 0x88u;
    case 0x2030u: return 0x89u;
    case 0x0160u: return 0x8Au;
    case 0x2039u: return 0x8Bu;
    case 0x0152u: return 0x8Cu;
    case 0x017Du: return 0x8Eu;
    case 0x2018u: return 0x91u;
    case 0x2019u: return 0x92u;
    case 0x201Cu: return 0x93u;
    case 0x201Du: return 0x94u;
    case 0x2022u: return 0x95u;
    case 0x2013u: return 0x96u;
    case 0x2014u: return 0x97u;
    case 0x02DCu: return 0x98u;
    case 0x2122u: return 0x99u;
    case 0x0161u: return 0x9Au;
    case 0x203Au: return 0x9Bu;
    case 0x0153u: return 0x9Cu;
    case 0x017Eu: return 0x9Eu;
    case 0x0178u: return 0x9Fu;
    default:      return (uint8_t)'?';
    }
}

static size_t utf8_to_cp1252(const uint8_t *src, size_t src_len, char *dst, size_t dst_cap) {
    size_t pos = 0, out = 0;
    size_t lim = (dst && dst_cap > 0) ? (dst_cap - 1u) : 0u;
    while (pos < src_len) {
        uint32_t cp = utf8_decode_one(src, src_len, &pos);
        if (cp == 0u) break;
        if (dst) {
            if (out >= lim) break;
            dst[out] = (char)unicode_to_cp1252(cp);
        }
        out++;
    }
    if (dst && dst_cap > 0) dst[out] = '\0';
    return out;
}

/* ============================================================================
 * Per-Window & Global Portal Client State (#48 Multi-Window, #5 Popups)
 * ============================================================================ */
typedef struct portal_win {
    int             in_use;
    uint16_t        win_id;         /* 0 = controller/legacy primary, 1..15 = uniform/sub-windows */
    uint16_t        parent_win_id;
    HWND            hwnd;

    int             is_popup;       /* Borderless non-activating WS_POPUP menu/tooltip (#5) */
    int             is_transient;   /* Owned dialog window (#48) */
    int             csd_mode;       /* Borderless client-side decorations (#45) */
    int             fullscreen;     /* Edge-to-edge fullscreen (#26) */
    int             no_resize;      /* Fixed-size window (strip WS_THICKFRAME | WS_MAXIMIZEBOX) */
    int             clickthrough;   /* Empty XShape ShapeInput (WS_EX_TRANSPARENT) */
    int             self_moveresize;/* Client handles _NET_WM_MOVERESIZE (no 5px edge steal) */
    int             maximized;      /* Maximized state mirror */
    int             has_custom_rgn; /* SetWindowRgn active on hwnd */
    int             in_nc_drag;
    int             in_size_move;   /* Active Win98 modal move/resize loop */
    int             in_menu_loop;   /* Active Win98 system menu loop (Alt+Space) */
    int             in_vscroll_drag;/* Active Win32 WS_VSCROLL thumb drag */

    uint32_t        stage3_slot;    /* 0..STAGE3_MAX_SLOTS-1, or 0xFFFFu if unbound */
    uint32_t        stage3_epoch;   /* host-assigned monotonic epoch token (IVSHMEM v2) */
    uint32_t        stage3_key;     /* 0x00RRGGBB */
    HBRUSH          stage3_brush;
    HDC             stage3_tile_dc;
    HBITMAP         stage3_tile_bmp;
    HBITMAP         stage3_tile_old;
    uint32_t        stage3_tile_slot;
    uint32_t        last_shm_hash;  /* FNV-1a dedup hash of last published IVSHMEM v2 slot */
    int             has_shm_hash;
    uint16_t        last_z_order;   /* last computed Win98 stacking rank */
    int             wait_ready;     /* Staged Open: keep hidden until PMSG_SLOT_READY / 250ms */
    int             pending_show_cmd;
    int             pending_raise;

    int16_t         last_rx;
    int16_t         last_ry;
    uint16_t        last_rw;
    uint16_t        last_rh;
    uint8_t         last_rvis;

    uint16_t        want_w;
    uint16_t        want_h;
    uint16_t        min_w;
    uint16_t        min_h;
    uint16_t        max_w;
    uint16_t        max_h;
    uint16_t        inc_w;
    uint16_t        inc_h;
    uint16_t        base_w;
    uint16_t        base_h;
    uint32_t        size_hints_flags; /* PSH_* */
    uint32_t        cfg_serial;       /* monotonic guest configure serial */
    uint32_t        last_host_geom_serial;
    int16_t         last_mx;
    int16_t         last_my;

    uint8_t         last_win_state;
    uint8_t         held_btn_mask;  /* Held mouse buttons: LMB=1, RMB=2, MMB=4 */
    int             win_focused;
    int             urgent;
    int             flashing;
    int             close_req_sent;
    DWORD           close_req_tick;

    HICON           dyn_icon_small;
    HICON           dyn_icon_big;
    LONG            saved_style;
    LONG            saved_exstyle;
    WINDOWPLACEMENT saved_placement;
    char            title[320];
} portal_win_t;

static HINSTANCE        g_hinst        = NULL;
static portal_win_t     g_wins[MAX_PORTAL_WINS];
static HWND             g_hwnd         = NULL; /* Alias for g_wins[0].hwnd */
static CRITICAL_SECTION g_fb_cs;
static CRITICAL_SECTION g_send_cs;

static HDC              g_memdc        = NULL;
static HBITMAP          g_dib          = NULL;
static HBITMAP          g_old_bmp      = NULL;
static uint32_t        *g_dib_bits     = NULL;
static uint16_t         g_dib_w        = 0;
static uint16_t         g_dib_h        = 0;

static volatile LONG    g_closing      = 0;
static volatile LONG    g_connected    = 0;
static volatile LONG    g_has_frame    = 0;
static volatile uint32_t g_frames_rx   = 0;
static volatile uint32_t g_shm_frames  = 0;
static volatile uint32_t g_tiles_rx    = 0;
static volatile uint32_t g_bytes_rx    = 0;

/* Stage-2 & Stage-3 IVSHMEM State (mapped PC_WRITEABLE|PC_USER via \\.\VIOGPU9 IOCTL 0x30) */
static HANDLE                    g_gpu_handle  = INVALID_HANDLE_VALUE;
static int                       g_shm_avail   = 0;
static int                       g_force_noshm = 0;
static uint8_t                  *g_shm_base    = NULL;
static uint32_t                  g_shm_size    = 0;
static uint32_t                  g_shm_phys    = 0;
static stage3_shm_page_t        *g_s3_shm      = NULL; /* Zero-latency live rect page (#43) */
static volatile int              g_shm_active  = 0;
static int                       g_frame_is_shm = 0;
static uint32_t                  g_shm_slot_id = 0;
static const portal_shm_slot_t  *g_shm_slot    = NULL;
static const uint32_t           *g_shm_pixels  = NULL;
static uint16_t                  g_shm_w       = 0;
static uint16_t                  g_shm_h       = 0;

/* Stage-3 Global Mode Flag */
static volatile int              g_stage3_active  = 0;
static volatile int              g_uniform_wins   = 0;
static int                       g_force_nostage3 = 0;
static int                       g_in_ole_drag    = 0;
static uint16_t                  g_primary_geom_win_id = 0;
static portal_workarea_t         g_init_workarea;
static portal_workarea_t         g_last_workarea;
static int                       g_workarea_sent  = 0;
static int                       g_zorder_timer_on = 0;

typedef struct zwin_entry {
    HWND hwnd;
    RECT rc;
    int  occludes_below;
} zwin_entry_t;

static zwin_entry_t              g_zwalk[ZORDER_MAX_WINS];

static SOCKET           g_sock         = INVALID_SOCKET;
static HANDLE           g_net_thread   = NULL;

/* Pending dirty region written by net thread, blitted by UI thread (Stage-1/2) */
static uint16_t         g_dirty_x0     = 0;
static uint16_t         g_dirty_y0     = 0;
static uint16_t         g_dirty_x1     = 0;
static uint16_t         g_dirty_y1     = 0;
static uint32_t         g_dirty_seq    = 0;
static int              g_dirty_valid  = 0;

/* Configuration */
static char             g_host_ip[32]  = "10.0.2.2";
static uint16_t         g_host_port    = PORTAL_DEFAULT_PORT;
static char             g_app_name[64] = "browser";
static char             g_app_url[192] = "";
static char             g_status_txt[160] = "Connecting to Linux Portal (10.0.2.2:9898)...";

static uint16_t         g_init_w       = 880;
static uint16_t         g_init_h       = 640;
static int              g_init_x       = 40;
static int              g_init_y       = 24;
static int              g_init_max     = 0;
static int              g_test_secs    = 0;
static int              g_geom_loaded  = 0;

/* Dynamic Linux Cursors (#19) */
static HCURSOR          g_std_cursors[13];
static HCURSOR          g_own_hand_cur   = NULL;
static HCURSOR          g_own_blank_cur  = NULL;
static HCURSOR          g_custom_cursor  = NULL;
static HCURSOR          g_cur_cursor     = NULL;

/* Graceful close (#47) & Event-driven rich clipboard (#49) */
static volatile LONG    g_app_exited     = 0;
static HWND             g_next_cb_viewer = NULL;
static int              g_setting_clip   = 0;
static int              g_cb_dirty       = 0;

/* Native Win32 Terminal Menu State (synced with host portal-term VTE engine) */
static portal_term_state_t g_term_state = {
    0u, 11u, 2u, 1u, 1u, 0u, 0u, 0x00C0C0C0u, 0x00000000u, "DejaVu Sans Mono"
};
static portal_term_scroll_t g_term_scroll = { 0, 27, 28, 0 };
static int32_t              g_last_term_scroll_sent = -2147483647;
static COLORREF            g_term_custom_pal[16] = {
    RGB(0,0,0), RGB(192,192,192), RGB(0,16,0), RGB(51,255,51),
    RGB(20,10,0), RGB(255,176,0), RGB(0,0,128), RGB(232,232,232),
    RGB(13,17,23), RGB(230,237,243), RGB(255,255,255), RGB(48,108,216),
    RGB(0,170,170), RGB(170,0,0), RGB(0,170,0), RGB(170,115,0)
};

/* Static Receive / Tile Buffers (Worker Thread Only) */
static uint8_t          g_rx_buf[65536];
static uint32_t         g_tile_px[PORTAL_TILE_SIZE * PORTAL_TILE_SIZE];

static LRESULT CALLBACK portal_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

static portal_win_t *win_from_hwnd(HWND hwnd) {
    if (!hwnd) return NULL;
    portal_win_t *pw = (portal_win_t *)(uintptr_t)GetWindowLongA(hwnd, GWL_USERDATA);
    if (pw) return pw;
    return (hwnd == g_hwnd) ? &g_wins[0] : NULL;
}

static portal_win_t *find_win(uint16_t win_id) {
    if (win_id >= MAX_PORTAL_WINS) return NULL;
    if (g_uniform_wins && win_id == 0) return NULL;
    if (!g_wins[win_id].in_use || !g_wins[win_id].hwnd) return NULL;
    return &g_wins[win_id];
}

static int is_any_our_window(HWND h) {
    if (!h) return 0;
    uint16_t start = g_uniform_wins ? 1u : 0u;
    for (uint16_t i = start; i < MAX_PORTAL_WINS; i++) {
        if (g_wins[i].in_use && g_wins[i].hwnd == h) return 1;
    }
    return 0;
}

static int is_our_owned_or_popup(HWND owner_hwnd, HWND other) {
    if (!other || other == owner_hwnd) return 0;
    if (GetWindow(other, GW_OWNER) == owner_hwnd) return 1;
    uint16_t start = g_uniform_wins ? 1u : 0u;
    for (uint16_t i = start; i < MAX_PORTAL_WINS; i++) {
        if (g_wins[i].in_use && g_wins[i].hwnd == other) {
            return (g_wins[i].is_popup || (GetWindowLongA(other, GWL_EXSTYLE) & WS_EX_TOPMOST)) ? 1 : 0;
        }
    }
    return 0;
}

static void post_app_ptr(UINT msg, WPARAM wp, void *ptr) {
    HWND h = g_hwnd;
    if (!h || g_closing || !PostMessageA(h, msg, wp, (LPARAM)ptr)) {
        if (ptr) HeapFree(GetProcessHeap(), 0, ptr);
    }
}

static void drain_app_msgs(HWND h) {
    MSG m;
    while (PeekMessageA(&m, h, WM_APP, WM_APP + 64, PM_REMOVE)) {
        switch (m.message) {
        case WM_APP_TITLE:
        case WM_APP_CLIPDATA:
        case WM_APP_CLIP_UTF8:
        case WM_APP_CLIPIMG:
        case WM_APP_ICON:
        case WM_APP_CURSOR:
        case WM_APP_DND_START:
        case WM_APP_SUBWIN_OPEN:
        case WM_APP_SUBWIN_GEOM:
        case WM_APP_SLOT_UPDATE:
        case WM_APP_SIZE_HINTS:
        case WM_APP_INPUT_SHAPE:
        case WM_APP_TERM_STATE:
        case WM_APP_TERM_SCROLL:
            if (m.lParam) HeapFree(GetProcessHeap(), 0, (void *)m.lParam);
            break;
        default:
            break;
        }
    }
}

static int is_portal_wnd_class(const char *cls) {
    return (m_streq(cls, PORTAL_WND_CLASS) || m_streq(cls, "Portal98WndClass")) ? 1 : 0;
}

static HWND find_lowest_topmost_portal_popup(HWND exclude_hwnd) {
    HWND lowest = NULL;
    uint32_t walked = 0;
    for (HWND h = GetTopWindow(NULL); h && walked < ZORDER_MAX_WALK;
         h = GetWindow(h, GW_HWNDNEXT), walked++) {
        LONG exs = GetWindowLongA(h, GWL_EXSTYLE);
        if (!(exs & WS_EX_TOPMOST)) break; /* Passed the topmost band */
        if (h == exclude_hwnd) continue;
        if (!IsWindowVisible(h) || IsIconic(h)) continue;
        char cls[40];
        cls[0] = '\0';
        int clen = GetClassNameA(h, cls, (int)sizeof(cls));
        if (clen <= 0 || !is_portal_wnd_class(cls)) {
            /* Hit a native Win98 WS_EX_TOPMOST window (e.g. Shell_TrayWnd taskbar):
             * stop scanning so fullscreen windows NEVER sink beneath the taskbar! */
            break;
        }
        if (exs & WS_EX_TOOLWINDOW) {
            lowest = h;
        }
    }
    return lowest;
}

static void restore_fullscreen_topmost(HWND hwnd) {
    /* Maintain [Portal topmost toasts] > [Fullscreen game] > [Shell_TrayWnd]. */
    HWND lowest_popup = find_lowest_topmost_portal_popup(hwnd);
    if (!(GetWindowLongA(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST)) {
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    if (lowest_popup) {
        SetWindowPos(hwnd, lowest_popup, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    } else {
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        uint16_t start = g_uniform_wins ? 1u : 0u;
        for (uint16_t i = start; i < MAX_PORTAL_WINS; i++) {
            HWND ph = g_wins[i].hwnd;
            if (g_wins[i].in_use && g_wins[i].is_popup && ph && ph != hwnd &&
                !g_wins[i].wait_ready && IsWindowVisible(ph) && !IsIconic(ph) &&
                (GetWindowLongA(ph, GWL_EXSTYLE) & WS_EX_TOPMOST)) {
                SetWindowPos(ph, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
        }
    }
}

static void drop_fullscreen_topmost(HWND hwnd, HWND other) {
    /* Strip WS_EX_TOPMOST only when actually topmost (so calling twice across
     * WM_ACTIVATE + WM_ACTIVATEAPP never raises a non-topmost window back to
     * HWND_TOP for a flash frame), then explicitly sink behind the activating
     * non-topmost window (or HWND_BOTTOM if foreground is topmost or not yet
     * updated). HWND_NOTOPMOST alone places hwnd at the top of the non-topmost
     * z-order, which on Win98 still covers an already-raised Alt-Tab target! */
    if (GetWindowLongA(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) {
        SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
    HWND fg = other ? other : GetForegroundWindow();
    if (fg && fg != hwnd && !is_our_owned_or_popup(hwnd, fg) &&
        !(GetWindowLongA(fg, GWL_EXSTYLE) & WS_EX_TOPMOST)) {
        SetWindowPos(hwnd, fg, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    } else {
        SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
}

/* ============================================================================
 * Stage-2/3 IVSHMEM Discovery (\\.\VIOGPU9 IOCTL 0x30) & Zero-Lag Live Rects (#43)
 * ============================================================================ */
static void init_portal_shm(void) {
    if (g_force_noshm) return;
    g_gpu_handle = CreateFileA("\\\\.\\VIOGPU9", 0, 0, NULL, 0, 0, NULL);
    if (g_gpu_handle == INVALID_HANDLE_VALUE) {
        g_gpu_handle = CreateFileA("\\\\.\\VIOGPU9.VXD", 0, 0, NULL, 0, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    }
    if (g_gpu_handle == INVALID_HANDLE_VALUE) return;

    viogpu_portal_shm_t info;
    DWORD br = 0;
    m_memset(&info, 0, sizeof(info));
    if (!DeviceIoControl(g_gpu_handle, IOCTL_VIOGPU_MAP_PORTAL_SHM,
                         NULL, 0, &info, sizeof(info), &br, NULL) ||
        br < sizeof(info) || !info.linear_addr || info.size_bytes < PORTAL_SHM_TOTAL_BYTES) {
        return;
    }

    uint8_t *base = (uint8_t *)(uintptr_t)info.linear_addr;
    const portal_shm_root_t *root = (const portal_shm_root_t *)base;
    if (root->magic == PORTAL_SHM_MAGIC && root->version == PORTAL_SHM_VERSION) {
        g_shm_avail = 1;
        g_shm_base  = base;
        g_shm_size  = info.size_bytes;
        g_shm_phys  = info.phys_addr;
        if (info.size_bytes >= STAGE3_SHM_OFFSET + 4096u) {
            stage3_shm_page_t *s3p = (stage3_shm_page_t *)(base + STAGE3_SHM_OFFSET);
            if (s3p->magic == STAGE3_SHM_MAGIC && s3p->version == STAGE3_SHM_VERSION) {
                g_s3_shm = s3p;
            }
        }
    }
}

static uint32_t compute_stage3_shm_flags(const portal_win_t *pw, uint8_t vis) {
    uint32_t flg = 0u;
    if (!pw || !pw->hwnd) return 0u;
    if (g_uniform_wins && pw->win_id == 0) return 0u;
    /* Only reserve outer 5px CSD resize edge when client does NOT handle _NET_WM_MOVERESIZE */
    if (pw->csd_mode && !pw->self_moveresize && !pw->no_resize) flg |= S3SHM_CSD_MODE;
    if (pw->fullscreen) flg |= S3SHM_FULLSCREEN;
    if (!pw->fullscreen && IsZoomed(pw->hwnd)) flg |= S3SHM_MAXIMIZED;
    if (pw->in_size_move || pw->in_nc_drag) flg |= S3SHM_DRAGGING;
    if ((GetWindowLongA(pw->hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0) flg |= S3SHM_TOPMOST;

    if (g_connected && g_stage3_active && vis && !pw->wait_ready && !g_in_ole_drag &&
        !pw->clickthrough && !pw->in_size_move && !pw->in_nc_drag && !pw->in_menu_loop) {
        HWND fg = GetForegroundWindow();
        if (!pw->is_popup) {
            if (pw->win_focused > 0 && fg == pw->hwnd) {
                flg |= S3SHM_DIRECT_INPUT_OK;
            }
        } else {
            /* Linux popups accept direct clicks/hover while any sibling portal window is foreground */
            uint16_t start = g_uniform_wins ? 1u : 0u;
            for (uint16_t i = start; i < MAX_PORTAL_WINS; i++) {
                if (g_wins[i].in_use && !g_wins[i].is_popup && g_wins[i].hwnd &&
                    g_wins[i].hwnd == fg && g_wins[i].win_focused > 0 &&
                    !g_wins[i].in_size_move && !g_wins[i].in_nc_drag && !g_wins[i].in_menu_loop) {
                    flg |= S3SHM_DIRECT_INPUT_OK;
                    break;
                }
            }
        }
    }
    return flg;
}

static void publish_stage3_shm_prechange(portal_win_t *pw, int16_t x, int16_t y,
                                         uint16_t w, uint16_t h, uint8_t vis) {
    if (!g_s3_shm || !pw || pw->stage3_slot >= STAGE3_MAX_SLOTS || pw->stage3_epoch == 0u) return;
    if (pw->wait_ready) return;
    if (g_uniform_wins && pw->win_id == 0) return;
    if (g_s3_shm->magic != STAGE3_SHM_MAGIC || g_s3_shm->version != STAGE3_SHM_VERSION) return;
    uint32_t flg = compute_stage3_shm_flags(pw, vis);
    stage3_shm_slot_t *shs = &g_s3_shm->slots[pw->stage3_slot];
    uint32_t s = shs->seq;
    if (s & 1u) s++;
    shs->seq = s + 1u;
    __asm__ __volatile__("" ::: "memory");
    shs->epoch         = pw->stage3_epoch;
    shs->x             = x;
    shs->y             = y;
    shs->w             = w;
    shs->h             = h;
    shs->visible       = vis;
    shs->focused       = (uint8_t)((vis && pw->win_focused > 0) ? 1u : 0u);
    shs->is_popup      = (uint8_t)(pw->is_popup ? 1u : 0u);
    shs->active        = 1u;
    shs->pid           = GetCurrentProcessId();
    shs->flags         = flg;
    shs->z_order       = vis ? pw->last_z_order : 0u;
    shs->clip_count    = 0u;
    shs->clip_overflow = 0u;
    __asm__ __volatile__("" ::: "memory");
    shs->seq = s + 2u;
    pw->has_shm_hash = 0; /* Force WM_WINDOWPOSCHANGED -> refresh_all_shm_rects() to publish full clips */
}

static void clear_stage3_shm_slot(uint32_t slot, uint32_t expected_epoch) {
    if (!g_s3_shm || slot >= STAGE3_MAX_SLOTS || expected_epoch == 0u) return;
    if (g_s3_shm->magic != STAGE3_SHM_MAGIC || g_s3_shm->version != STAGE3_SHM_VERSION) return;
    stage3_shm_slot_t *shs = &g_s3_shm->slots[slot];
    if (shs->epoch != expected_epoch || shs->active == 0u) return;
    uint32_t s = shs->seq;
    if (s & 1u) s++;
    shs->seq = s + 1u;
    __asm__ __volatile__("" ::: "memory");
    shs->epoch         = expected_epoch; /* Preserve epoch for compositor SHM_V2_INACTIVE! */
    shs->active        = 0u;
    shs->visible       = 0u;
    shs->focused       = 0u;
    shs->is_popup      = 0u;
    shs->flags         = 0u;
    shs->z_order       = 0u;
    shs->clip_count    = 0u;
    shs->clip_overflow = 0u;
    __asm__ __volatile__("" ::: "memory");
    shs->seq = s + 2u;
}

static void refresh_all_shm_rects(void) {
    if (!g_s3_shm || !g_stage3_active ||
        g_s3_shm->magic != STAGE3_SHM_MAGIC || g_s3_shm->version != STAGE3_SHM_VERSION) {
        if (g_zorder_timer_on && g_hwnd) {
            KillTimer(g_hwnd, TIMER_ZORDER_SYNC);
            g_zorder_timer_on = 0;
        }
        return;
    }

    uint16_t start = g_uniform_wins ? 1u : 0u;
    int any_bound = 0;
    int any_visible_stage3 = 0;
    int any_visible_popup  = 0;
    for (uint16_t i = start; i < MAX_PORTAL_WINS; i++) {
        portal_win_t *pw = &g_wins[i];
        if (!pw->in_use || !pw->hwnd || pw->stage3_slot >= STAGE3_MAX_SLOTS || pw->stage3_epoch == 0u) {
            continue;
        }
        any_bound = 1;
        if (!pw->wait_ready && IsWindowVisible(pw->hwnd) && !IsIconic(pw->hwnd)) {
            any_visible_stage3 = 1;
            if (pw->is_popup) any_visible_popup = 1;
        }
    }

    /* Fast 33ms Z-order clip polling ONLY when an unpainted ARGB popup is visible;
     * gentle 250ms (4 Hz) background occlusion check when only normal windows are open
     * (windowed non-popups use Frame-0 pixel-exact Mode 0 Dark Phase-Key -> zero lag!). */
    int want_mode = any_visible_popup ? 2 : (any_visible_stage3 ? 1 : 0);
    if (want_mode != g_zorder_timer_on && g_hwnd) {
        if (want_mode == 0) {
            KillTimer(g_hwnd, TIMER_ZORDER_SYNC);
        } else {
            SetTimer(g_hwnd, TIMER_ZORDER_SYNC, (want_mode == 2) ? 33u : 250u, NULL);
        }
        g_zorder_timer_on = want_mode;
    }

    if (!any_bound) return;

    int scr_w = GetSystemMetrics(SM_CXSCREEN);
    int scr_h = GetSystemMetrics(SM_CYSCREEN);
    if (scr_w < 320) scr_w = 800;
    if (scr_h < 240) scr_h = 600;

    uint32_t zcount = 0;
    if (any_visible_stage3) {
        uint32_t walked = 0;
        for (HWND h = GetTopWindow(NULL);
             h && walked < ZORDER_MAX_WALK && zcount < ZORDER_MAX_WINS;
             h = GetWindow(h, GW_HWNDNEXT), walked++) {
            if (!IsWindowVisible(h) || IsIconic(h)) continue;
            RECT rc;
            if (!GetWindowRect(h, &rc)) continue;
            if (rc.right <= rc.left || rc.bottom <= rc.top) continue;

            LONG exs = GetWindowLongA(h, GWL_EXSTYLE);
            int is_clickthrough = ((exs & WS_EX_TRANSPARENT) != 0);
            int occludes = 0;
            if (!is_clickthrough) {
                char cls[40];
                cls[0] = '\0';
                int clen = GetClassNameA(h, cls, (int)sizeof(cls));
                int is_portal = (clen > 0 && is_portal_wnd_class(cls));
                if (!is_portal) {
                    /* Native Win98 window (Explorer, Notepad, Start Menu, Taskbar, CoolSwitch, Halo CE...) */
                    occludes = 1;
                } else {
                    /* Another Portal window: occlude ONLY opaque SSD or opaque fullscreen windows!
                     * Do NOT subtract CSD/popup Portal windows so lower Stage-3 windows show cleanly
                     * through upper rounded corners, shadows, and Steam notification toasts! */
                    LONG st = GetWindowLongA(h, GWL_STYLE);
                    int is_pop = ((exs & WS_EX_TOOLWINDOW) != 0);
                    int is_ssd = ((st & WS_CAPTION) != 0);
                    int is_fs  = (!is_pop && rc.left <= 0 && rc.top <= 0 &&
                                  rc.right >= scr_w && rc.bottom >= scr_h);
                    if (is_ssd || is_fs) {
                        occludes = 1;
                    }
                }
            }

            if (zcount < ZORDER_MAX_WINS) {
                g_zwalk[zcount].hwnd           = h;
                g_zwalk[zcount].rc             = rc;
                g_zwalk[zcount].occludes_below = occludes;
                zcount++;
            }
        }
    }

    DWORD pid = GetCurrentProcessId();
    for (uint16_t i = start; i < MAX_PORTAL_WINS; i++) {
        portal_win_t *pw = &g_wins[i];
        if (!pw->in_use || !pw->hwnd || pw->stage3_slot >= STAGE3_MAX_SLOTS || pw->stage3_epoch == 0u) {
            continue;
        }

        int16_t  nx = 0, ny = 0;
        uint16_t nw = 0, nh = 0;
        uint8_t  vis = (!pw->wait_ready && IsWindowVisible(pw->hwnd) && !IsIconic(pw->hwnd)) ? 1u : 0u;
        if (vis) {
            RECT rc;
            POINT pt;
            pt.x = 0; pt.y = 0;
            rc.left = rc.top = rc.right = rc.bottom = 0;
            if (pw->fullscreen) {
                pt.x = 0; pt.y = 0;
                rc.left = 0; rc.top = 0;
                rc.right  = scr_w;
                rc.bottom = scr_h;
            } else {
                GetClientRect(pw->hwnd, &rc);
                ClientToScreen(pw->hwnd, &pt);
            }
            nx = (int16_t)pt.x;
            ny = (int16_t)pt.y;
            nw = (rc.right > rc.left) ? (uint16_t)(rc.right - rc.left) : 0u;
            nh = (rc.bottom > rc.top) ? (uint16_t)(rc.bottom - rc.top) : 0u;
            if (nw == 0u || nh == 0u) vis = 0u;
        }

        int my_rank = -1;
        if (vis) {
            for (uint32_t r = 0; r < zcount; r++) {
                if (g_zwalk[r].hwnd == pw->hwnd) {
                    my_rank = (int)r;
                    break;
                }
            }
        }

        uint16_t z_order = (vis && my_rank >= 0) ? (uint16_t)(1000u - (uint32_t)my_rank)
                                                 : (vis ? 100u : 0u);
        stage3_clip_rect_t clips[STAGE3_MAX_CLIP_RECTS];
        uint8_t  clip_count    = 0u;
        uint8_t  clip_overflow = 0u;
        uint32_t clip_flags    = 0u;

        if (vis && my_rank >= 0) {
            int cx0 = (int)nx;
            int cy0 = (int)ny;
            int cx1 = (int)nx + (int)nw;
            int cy1 = (int)ny + (int)nh;
            if (cx0 < 0) cx0 = 0;
            if (cy0 < 0) cy0 = 0;
            if (cx1 > scr_w) cx1 = scr_w;
            if (cy1 > scr_h) cy1 = scr_h;

            if (cx1 <= cx0 || cy1 <= cy0) {
                clip_count    = 0u;
                clip_overflow = 0u;
                clip_flags   |= S3SHM_CLIP_VALID | S3SHM_FULLY_OCCLUDED;
            } else {
                HRGN vis_rgn = NULL;
                HRGN tmp_rgn = NULL;
                int  vis_empty = 0;
                int  rgn_failed = 0;

                for (int idx = 0; idx < my_rank && !vis_empty; idx++) {
                    if (!g_zwalk[idx].occludes_below) continue;
                    const RECT *orc = &g_zwalk[idx].rc;
                    if (orc->right <= cx0 || orc->left >= cx1 ||
                        orc->bottom <= cy0 || orc->top >= cy1) {
                        continue;
                    }
                    if (!vis_rgn) {
                        vis_rgn = CreateRectRgn(cx0, cy0, cx1, cy1);
                        if (!vis_rgn) { rgn_failed = 1; break; }
                        tmp_rgn = CreateRectRgn(0, 0, 0, 0);
                        if (!tmp_rgn) { rgn_failed = 1; break; }
                    }
                    HRGN occ_rgn = CreateRectRgn(orc->left, orc->top, orc->right, orc->bottom);
                    if (!occ_rgn) { rgn_failed = 1; break; }
                    int gr = GetWindowRgn(g_zwalk[idx].hwnd, tmp_rgn);
                    if (gr == NULLREGION) {
                        DeleteObject(occ_rgn);
                        continue;
                    } else if (gr == SIMPLEREGION || gr == COMPLEXREGION) {
                        if (OffsetRgn(tmp_rgn, orc->left, orc->top) == ERROR ||
                            CombineRgn(occ_rgn, occ_rgn, tmp_rgn, RGN_AND) == ERROR) {
                            DeleteObject(occ_rgn);
                            rgn_failed = 1;
                            break;
                        }
                    }
                    int cr = CombineRgn(vis_rgn, vis_rgn, occ_rgn, RGN_DIFF);
                    DeleteObject(occ_rgn);
                    if (cr == ERROR) {
                        rgn_failed = 1;
                        break;
                    }
                    if (cr == NULLREGION) {
                        vis_empty = 1;
                    }
                }
                if (tmp_rgn) DeleteObject(tmp_rgn);

                if (rgn_failed) {
                    /* Leave S3SHM_CLIP_VALID unset -> safe Mode 0 fallback */
                } else if (!vis_rgn) {
                    /* Fast path: 0 intersecting occluders -> single full visible rect, 0 GDI allocs! */
                    clips[0].x0   = (int16_t)cx0;
                    clips[0].y0   = (int16_t)cy0;
                    clips[0].x1   = (int16_t)cx1;
                    clips[0].y1   = (int16_t)cy1;
                    clip_count    = 1u;
                    clip_overflow = 0u;
                    clip_flags   |= S3SHM_CLIP_VALID;
                } else if (vis_empty) {
                    clip_count    = 0u;
                    clip_overflow = 0u;
                    clip_flags   |= S3SHM_CLIP_VALID | S3SHM_FULLY_OCCLUDED;
                } else {
                    uint32_t rgnbuf[(sizeof(RGNDATAHEADER) + STAGE3_MAX_CLIP_RECTS * sizeof(RECT) + 3u) / 4u];
                    DWORD need = GetRegionData(vis_rgn, 0, NULL);
                    if (need == 0u) {
                        /* GDI failure: leave S3SHM_CLIP_VALID unset */
                    } else if (need > (DWORD)sizeof(rgnbuf)) {
                        clip_count    = 0u;
                        clip_overflow = 1u;
                        clip_flags   |= S3SHM_CLIP_VALID;
                    } else {
                        DWORD got = GetRegionData(vis_rgn, (DWORD)sizeof(rgnbuf), (RGNDATA *)rgnbuf);
                        if (got >= (DWORD)sizeof(RGNDATAHEADER)) {
                            const RGNDATA *rd = (const RGNDATA *)rgnbuf;
                            DWORD cnt = rd->rdh.nCount;
                            if (cnt == 0u) {
                                clip_count    = 0u;
                                clip_overflow = 0u;
                                clip_flags   |= S3SHM_CLIP_VALID | S3SHM_FULLY_OCCLUDED;
                            } else if (cnt <= STAGE3_MAX_CLIP_RECTS &&
                                       (DWORD)sizeof(RGNDATAHEADER) + cnt * (DWORD)sizeof(RECT) <= got) {
                                const RECT *rlist = (const RECT *)rd->Buffer;
                                uint8_t out_n = 0u;
                                for (DWORD k = 0; k < cnt; k++) {
                                    int rx0 = rlist[k].left;
                                    int ry0 = rlist[k].top;
                                    int rx1 = rlist[k].right;
                                    int ry1 = rlist[k].bottom;
                                    if (rx0 < 0) rx0 = 0;
                                    if (ry0 < 0) ry0 = 0;
                                    if (rx1 > scr_w) rx1 = scr_w;
                                    if (ry1 > scr_h) ry1 = scr_h;
                                    if (rx1 > rx0 && ry1 > ry0) {
                                        clips[out_n].x0 = (int16_t)rx0;
                                        clips[out_n].y0 = (int16_t)ry0;
                                        clips[out_n].x1 = (int16_t)rx1;
                                        clips[out_n].y1 = (int16_t)ry1;
                                        out_n++;
                                    }
                                }
                                clip_count    = out_n;
                                clip_overflow = 0u;
                                clip_flags   |= S3SHM_CLIP_VALID;
                                if (out_n == 0u) {
                                    clip_flags |= S3SHM_FULLY_OCCLUDED;
                                }
                            } else {
                                clip_count    = 0u;
                                clip_overflow = 1u;
                                clip_flags   |= S3SHM_CLIP_VALID;
                            }
                        }
                    }
                }
                if (vis_rgn) DeleteObject(vis_rgn);
            }
        }

        uint8_t  foc = (uint8_t)((vis && pw->win_focused > 0) ? 1u : 0u);
        uint8_t  pop = (uint8_t)(pw->is_popup ? 1u : 0u);
        uint8_t  act = 1u;
        uint32_t flg = compute_stage3_shm_flags(pw, vis) | clip_flags;
        if (clip_flags & S3SHM_FULLY_OCCLUDED) {
            flg &= ~S3SHM_DIRECT_INPUT_OK;
        }

        struct {
            uint32_t epoch;
            int16_t  x, y;
            uint16_t w, h;
            uint8_t  vis, foc, pop, act;
            uint32_t flags;
            uint16_t z_order;
            uint8_t  clip_count, clip_overflow;
        } key_hdr;
        m_memset(&key_hdr, 0, sizeof(key_hdr));
        key_hdr.epoch         = pw->stage3_epoch;
        key_hdr.x             = nx;
        key_hdr.y             = ny;
        key_hdr.w             = nw;
        key_hdr.h             = nh;
        key_hdr.vis           = vis;
        key_hdr.foc           = foc;
        key_hdr.pop           = pop;
        key_hdr.act           = act;
        key_hdr.flags         = flg;
        key_hdr.z_order       = z_order;
        key_hdr.clip_count    = clip_count;
        key_hdr.clip_overflow = clip_overflow;

        uint32_t hash = fnv1a_bytes(2166136261u, &key_hdr, sizeof(key_hdr));
        if (clip_count > 0u) {
            hash = fnv1a_bytes(hash, clips, (size_t)clip_count * sizeof(stage3_clip_rect_t));
        }

        stage3_shm_slot_t *shs = &g_s3_shm->slots[pw->stage3_slot];
        pw->last_z_order = z_order;
        if (pw->has_shm_hash && pw->last_shm_hash == hash &&
            shs->epoch == pw->stage3_epoch && shs->active == 1u) {
            continue;
        }

        uint32_t seq = shs->seq;
        if (seq & 1u) seq++;
        shs->seq = seq + 1u;
        __asm__ __volatile__("" ::: "memory");
        shs->epoch         = pw->stage3_epoch;
        shs->x             = nx;
        shs->y             = ny;
        shs->w             = nw;
        shs->h             = nh;
        shs->visible       = vis;
        shs->focused       = foc;
        shs->is_popup      = pop;
        shs->active        = act;
        shs->pid           = pid;
        shs->flags         = flg;
        shs->z_order       = z_order;
        shs->clip_count    = clip_count;
        shs->clip_overflow = clip_overflow;
        for (uint8_t k = 0; k < clip_count; k++) {
            shs->clips[k].x0 = clips[k].x0;
            shs->clips[k].y0 = clips[k].y0;
            shs->clips[k].x1 = clips[k].x1;
            shs->clips[k].y1 = clips[k].y1;
        }
        __asm__ __volatile__("" ::: "memory");
        shs->seq = seq + 2u;

        pw->last_shm_hash = hash;
        pw->has_shm_hash  = 1;
    }
}

/* Blit directly from host IVSHMEM RAM -> Win98 window DC (Stage-2 fallback) */
static void blit_shm_rect_locked(HDC hdc, int rx, int ry, int rw, int rh) {
    if (!g_shm_pixels || g_shm_w == 0 || g_shm_h == 0) return;
    if (rx < 0) { rw += rx; rx = 0; }
    if (ry < 0) { rh += ry; ry = 0; }
    if (rx >= (int)g_shm_w || ry >= (int)g_shm_h) return;
    if (rx + rw > (int)g_shm_w) rw = (int)g_shm_w - rx;
    if (ry + rh > (int)g_shm_h) rh = (int)g_shm_h - ry;
    if (rw <= 0 || rh <= 0) return;

    if (g_shm_slot) (void)g_shm_slot->frame_seq;

    BITMAPINFO bmi;
    m_memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = (LONG)g_shm_w;
    bmi.bmiHeader.biHeight      = -(LONG)rh;
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    const uint32_t *strip = g_shm_pixels + (size_t)ry * (size_t)g_shm_w;
    SetDIBitsToDevice(hdc, rx, ry, (DWORD)rw, (DWORD)rh,
                      rx, 0, 0, (UINT)rh,
                      strip, &bmi, DIB_RGB_COLORS);
}

/* ============================================================================
 * Top-Down 32-bit BGRX DIBSection Management (Stage-1 Fallback, Caller holds g_fb_cs)
 * ============================================================================ */
static int ensure_dib_locked(uint16_t w, uint16_t h) {
    if (w == 0 || h == 0 || w > PORTAL_MAX_W || h > PORTAL_MAX_H) return 0;
    if (g_dib && g_dib_w == w && g_dib_h == h) return 1;

    if (!g_memdc) {
        HDC scr = GetDC(NULL);
        g_memdc = CreateCompatibleDC(scr);
        ReleaseDC(NULL, scr);
        if (!g_memdc) return 0;
    }

    if (g_dib) {
        if (g_old_bmp) SelectObject(g_memdc, g_old_bmp);
        DeleteObject(g_dib);
        g_dib = NULL;
        g_dib_bits = NULL;
    }

    BITMAPINFO bmi;
    m_memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = (LONG)w;
    bmi.bmiHeader.biHeight      = -(LONG)h;
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HBITMAP hb = CreateDIBSection(g_memdc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hb || !bits) return 0;

    g_old_bmp  = (HBITMAP)SelectObject(g_memdc, hb);
    g_dib      = hb;
    g_dib_bits = (uint32_t *)bits;
    g_dib_w    = w;
    g_dib_h    = h;
    m_memset(g_dib_bits, 0x20, (size_t)w * (size_t)h * 4u);
    return 1;
}

/* ============================================================================
 * Thread-Safe Socket Send (hdr.flags carries win_id!)
 * ============================================================================ */
static int send_msg_w(uint16_t type, uint16_t win_id, const void *payload, uint32_t len) {
    portal_hdr_t hdr;
    hdr.magic = PORTAL_MAGIC;
    hdr.type  = type;
    hdr.flags = win_id;
    hdr.len   = len;

    EnterCriticalSection(&g_send_cs);
    SOCKET s = g_sock;
    if (s == INVALID_SOCKET) {
        LeaveCriticalSection(&g_send_cs);
        return -1;
    }

    const char *p = (const char *)&hdr;
    int rem = (int)sizeof(hdr);
    while (rem > 0) {
        int n = send(s, p, rem, 0);
        if (n <= 0) { LeaveCriticalSection(&g_send_cs); return -1; }
        p += n; rem -= n;
    }

    if (len > 0 && payload) {
        p = (const char *)payload;
        rem = (int)len;
        while (rem > 0) {
            int n = send(s, p, rem, 0);
            if (n <= 0) { LeaveCriticalSection(&g_send_cs); return -1; }
            p += n; rem -= n;
        }
    }

    LeaveCriticalSection(&g_send_cs);
    return 0;
}

static int send_msg(uint16_t type, const void *payload, uint32_t len) {
    return send_msg_w(type, 0u, payload, len);
}

static int recv_exact(SOCKET s, void *buf, uint32_t len) {
    char *p = (char *)buf;
    uint32_t rem = len;
    while (rem > 0) {
        int n = recv(s, p, (int)rem, 0);
        if (n <= 0) return -1;
        p += n;
        rem -= (uint32_t)n;
        g_bytes_rx += (uint32_t)n;
    }
    return 0;
}

/* ============================================================================
 * Fast 32-bit RLE Tile Decoder
 * ============================================================================ */
static int decode_rle32(const uint32_t *src, size_t src_dwords, uint32_t *dst, size_t dst_px) {
    size_t si = 0, di = 0;
    while (si < src_dwords && di < dst_px) {
        uint32_t ctrl = src[si++];
        if (ctrl & 0x80000000u) {
            size_t run = (size_t)(ctrl & 0x7FFFFFFFu);
            if (si >= src_dwords) return 0;
            uint32_t val = src[si++];
            while (run-- > 0 && di < dst_px) {
                dst[di++] = val;
            }
        } else {
            size_t lit = (size_t)ctrl;
            if (si + lit > src_dwords) return 0;
            while (lit-- > 0 && di < dst_px) {
                dst[di++] = src[si++];
            }
        }
    }
    return (di == dst_px);
}

/* ============================================================================
 * Feature #54 (Geometry Persistence Only — C:\WINDOWS\PORTAL98.INI)
 * ============================================================================ */
static void build_geom_section(char *out, size_t sz) {
    m_strcopy(out, sz, "geom_");
    size_t o = m_strlen(out);
    const char *src = g_app_name;
    if (m_strstarts(src, "exec ")) src += 5;
    for (size_t i = 0; src[i] && o + 1 < sz && i < 32u; i++) {
        char c = src[i];
        if ((c >= 'A' && c <= 'Z')) c = (char)(c + 32);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
            out[o++] = c;
        } else {
            out[o++] = '_';
        }
    }
    out[o] = '\0';
}

static int has_saved_geometry(void) {
    char sec[64];
    build_geom_section(sec, sizeof(sec));
    int w = (int)GetPrivateProfileIntA(sec, "w", 0, PORTAL_GEOM_INI);
    int h = (int)GetPrivateProfileIntA(sec, "h", 0, PORTAL_GEOM_INI);
    return (w >= 240 && h >= 180) ? 1 : 0;
}

static void load_saved_geometry(int *ox, int *oy, uint16_t *ow, uint16_t *oh, int *omax) {
    char sec[64];
    build_geom_section(sec, sizeof(sec));
    RECT wa;
    if (!SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0)) {
        wa.left = 0; wa.top = 0;
        wa.right = GetSystemMetrics(SM_CXSCREEN);
        wa.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    int wa_w = wa.right - wa.left;
    int wa_h = wa.bottom - wa.top;
    if (wa_w < 320) wa_w = 800;
    if (wa_h < 240) wa_h = 600;

    int x = (int)GetPrivateProfileIntA(sec, "x", 40, PORTAL_GEOM_INI);
    int y = (int)GetPrivateProfileIntA(sec, "y", 24, PORTAL_GEOM_INI);
    int w = (int)GetPrivateProfileIntA(sec, "w", (int)(*ow), PORTAL_GEOM_INI);
    int h = (int)GetPrivateProfileIntA(sec, "h", (int)(*oh), PORTAL_GEOM_INI);
    int mx = (int)GetPrivateProfileIntA(sec, "max", 0, PORTAL_GEOM_INI);

    if (w < 240) w = (int)(*ow);
    if (h < 180) h = (int)(*oh);
    if (w > wa_w - 16) w = wa_w - 16;
    if (h > wa_h - 32) h = wa_h - 32;
    if (x < wa.left) x = wa.left + 20;
    if (y < wa.top)  y = wa.top  + 20;
    if (x + w > wa.right)  x = wa.right - w;
    if (y + h > wa.bottom) y = wa.bottom - h;
    if (x < wa.left) x = wa.left;
    if (y < wa.top)  y = wa.top;

    /* Cascade cleanly if another Portal98 window already occupies (x, y) */
    if (!mx) {
        for (int tries = 0; tries < 6; tries++) {
            int collision = 0;
            HWND hw = FindWindowExA(NULL, NULL, PORTAL_WND_CLASS, NULL);
            while (hw) {
                if (IsWindowVisible(hw) && !IsIconic(hw) && !IsZoomed(hw)) {
                    RECT r;
                    if (GetWindowRect(hw, &r)) {
                        int dx = r.left - x; if (dx < 0) dx = -dx;
                        int dy = r.top  - y; if (dy < 0) dy = -dy;
                        if (dx < 14 && dy < 14) { collision = 1; break; }
                    }
                }
                hw = FindWindowExA(NULL, hw, PORTAL_WND_CLASS, NULL);
            }
            if (!collision) break;
            x += 28;
            y += 28;
            if (x + w > wa.right || y + h > wa.bottom) {
                x = wa.left + 24;
                y = wa.top  + 24;
                break;
            }
        }
    }

    *ox = x; *oy = y;
    *ow = (uint16_t)w;
    *oh = (uint16_t)h;
    *omax = (mx != 0) ? 1 : 0;
    g_geom_loaded = 1;
}

static void save_window_geometry(portal_win_t *pw) {
    if (!pw || !pw->hwnd || pw->fullscreen || pw->is_popup || pw->is_transient ||
        pw->no_resize || g_test_secs > 0 || !g_geom_loaded) return;
    if (g_uniform_wins) {
        if (pw->win_id == 0 || pw->win_id != g_primary_geom_win_id) return;
    } else {
        if (pw->win_id != 0) return;
    }
    if (IsIconic(pw->hwnd)) return;

    WINDOWPLACEMENT wp;
    m_memset(&wp, 0, sizeof(wp));
    wp.length = sizeof(wp);
    if (!GetWindowPlacement(pw->hwnd, &wp)) return;

    int is_max = IsZoomed(pw->hwnd) ? 1 : 0;
    int rx = (int)wp.rcNormalPosition.left;
    int ry = (int)wp.rcNormalPosition.top;
    int rw = (int)(wp.rcNormalPosition.right - wp.rcNormalPosition.left);
    int rh = (int)(wp.rcNormalPosition.bottom - wp.rcNormalPosition.top);

    /* Convert normal window rect -> client size if standard Win98 chrome is active */
    if (!pw->csd_mode) {
        DWORD st  = (DWORD)GetWindowLongA(pw->hwnd, GWL_STYLE) & ~(DWORD)(WS_MINIMIZE | WS_MAXIMIZE);
        DWORD exs = (DWORD)GetWindowLongA(pw->hwnd, GWL_EXSTYLE);
        RECT adj = { 0, 0, 0, 0 };
        if (AdjustWindowRectEx(&adj, st, GetMenu(pw->hwnd) != NULL, exs)) {
            if (st & WS_VSCROLL) adj.right += GetSystemMetrics(SM_CXVSCROLL);
            rw -= (adj.right - adj.left);
            rh -= (adj.bottom - adj.top);
        }
    }
    if (rw < 200 || rh < 140 || rw > 3840 || rh > 2160) return;

    char sec[64], num[24];
    build_geom_section(sec, sizeof(sec));
    m_i32_to_str(rx, num); WritePrivateProfileStringA(sec, "x", num, PORTAL_GEOM_INI);
    m_i32_to_str(ry, num); WritePrivateProfileStringA(sec, "y", num, PORTAL_GEOM_INI);
    m_i32_to_str(rw, num); WritePrivateProfileStringA(sec, "w", num, PORTAL_GEOM_INI);
    m_i32_to_str(rh, num); WritePrivateProfileStringA(sec, "h", num, PORTAL_GEOM_INI);
    m_i32_to_str(is_max, num); WritePrivateProfileStringA(sec, "max", num, PORTAL_GEOM_INI);
}

/* ============================================================================
 * Real Win98 Workarea Reporting (SPI_GETWORKAREA -> PMSG_WORKAREA)
 * ============================================================================ */
static void query_win98_workarea(portal_workarea_t *out) {
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    if (sw < 320) sw = 800;
    if (sh < 240) sh = 600;
    RECT wa;
    if (!SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0)) {
        wa.left = 0; wa.top = 0; wa.right = sw; wa.bottom = sh;
    }
    out->left     = (int16_t)wa.left;
    out->top      = (int16_t)wa.top;
    out->right    = (int16_t)wa.right;
    out->bottom   = (int16_t)wa.bottom;
    out->screen_w = (uint16_t)sw;
    out->screen_h = (uint16_t)sh;
}

static void publish_workarea_shm(const portal_workarea_t *wa) {
    if (!g_s3_shm || !wa) return;
    if (g_s3_shm->magic != STAGE3_SHM_MAGIC || g_s3_shm->version != STAGE3_SHM_VERSION) return;
    if (g_s3_shm->wa_seq != 0u &&
        g_s3_shm->wa_left == wa->left && g_s3_shm->wa_top == wa->top &&
        g_s3_shm->wa_right == wa->right && g_s3_shm->wa_bottom == wa->bottom) {
        return;
    }
    uint32_t s = g_s3_shm->wa_seq;
    if (s & 1u) s++;
    g_s3_shm->wa_seq = (s + 1u) | 1u;
    __asm__ __volatile__("" ::: "memory");
    g_s3_shm->wa_left   = wa->left;
    g_s3_shm->wa_top    = wa->top;
    g_s3_shm->wa_right  = wa->right;
    g_s3_shm->wa_bottom = wa->bottom;
    __asm__ __volatile__("" ::: "memory");
    g_s3_shm->wa_seq = s + 2u;
}

static void send_workarea(int force) {
    portal_workarea_t wa;
    query_win98_workarea(&wa);
    publish_workarea_shm(&wa);
    if (!g_connected) return;
    EnterCriticalSection(&g_send_cs);
    int same = (!force && g_workarea_sent &&
                wa.left == g_last_workarea.left && wa.top == g_last_workarea.top &&
                wa.right == g_last_workarea.right && wa.bottom == g_last_workarea.bottom &&
                wa.screen_w == g_last_workarea.screen_w && wa.screen_h == g_last_workarea.screen_h);
    if (!same) {
        g_last_workarea = wa;
        g_workarea_sent = 1;
    }
    LeaveCriticalSection(&g_send_cs);
    if (same) return;
    send_msg_w(PMSG_WORKAREA, 0u, &wa, sizeof(wa));
}

/* ============================================================================
 * Clipboard Helpers (Win98 CF_UNICODETEXT + CF_TEXT + CF_DIB <-> X11, #49)
 * ============================================================================ */
static void push_win98_clipboard_to_linux(void) {
    if (!g_connected || g_setting_clip || !g_hwnd) return;
    if (!OpenClipboard(g_hwnd)) return;

    int sent = 0;
    if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        if (h) {
            SIZE_T gsz = GlobalSize(h);
            const uint16_t *wtxt = (const uint16_t *)GlobalLock(h);
            if (wtxt) {
                if (gsz >= 2u) {
                    size_t max_u = (size_t)(gsz / 2u);
                    if (max_u > 262144u) max_u = 262144u;
                    size_t wlen = 0;
                    while (wlen < max_u && wtxt[wlen] != 0u) wlen++;
                    if (wlen > 0) {
                        size_t u8_need = utf16le_to_utf8(wtxt, wlen, NULL, 0);
                        if (u8_need > 524288u) u8_need = 524288u;
                        if (u8_need > 0) {
                            uint8_t *u8 = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, u8_need + 1u);
                            if (u8) {
                                size_t u8_len = utf16le_to_utf8(wtxt, wlen, u8, u8_need + 1u);
                                if (u8_len > 0) {
                                    send_msg(PMSG_CLIP_UTF8_SET, u8, (uint32_t)u8_len);
                                    sent = 1;
                                }
                                HeapFree(GetProcessHeap(), 0, u8);
                            }
                        }
                    }
                }
                GlobalUnlock(h);
            }
        }
    }

    if (!sent && IsClipboardFormatAvailable(CF_TEXT)) {
        HANDLE h = GetClipboardData(CF_TEXT);
        if (h) {
            SIZE_T gsz = GlobalSize(h);
            const char *txt = (const char *)GlobalLock(h);
            if (txt) {
                size_t max_len = (gsz > 262144u) ? 262144u : (size_t)gsz;
                size_t len = 0;
                while (len < max_len && txt[len] != '\0') len++;
                if (len > 0) {
                    send_msg(PMSG_CLIP_SET, txt, (uint32_t)len);
                    sent = 1;
                }
                GlobalUnlock(h);
            }
        }
    }

    if (!sent && (IsClipboardFormatAvailable(CF_DIB) || IsClipboardFormatAvailable(CF_BITMAP))) {
        HBITMAP hbmp = (HBITMAP)GetClipboardData(CF_BITMAP);
        if (hbmp) {
            BITMAP bm;
            m_memset(&bm, 0, sizeof(bm));
            if (GetObjectA(hbmp, sizeof(bm), &bm) &&
                bm.bmWidth >= 1 && bm.bmHeight >= 1 &&
                bm.bmWidth <= 2048 && bm.bmHeight <= 2048) {
                uint16_t w = (uint16_t)bm.bmWidth;
                uint16_t h = (uint16_t)bm.bmHeight;
                uint32_t src_stride = ((uint32_t)w * 3u + 3u) & ~3u;
                uint32_t raw_bytes  = src_stride * (uint32_t)h;
                uint32_t pack_bytes = (uint32_t)w * (uint32_t)h * 3u;
                if (pack_bytes <= 7500000u) {
                    uint8_t *pkt = (uint8_t *)HeapAlloc(GetProcessHeap(), 0,
                                                        sizeof(portal_clip_img_t) + raw_bytes);
                    if (pkt) {
                        portal_clip_img_t *ih = (portal_clip_img_t *)pkt;
                        uint8_t *pix = pkt + sizeof(portal_clip_img_t);
                        ih->width    = w;
                        ih->height   = h;
                        ih->reserved = 0;

                        BITMAPINFO bmi;
                        m_memset(&bmi, 0, sizeof(bmi));
                        bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
                        bmi.bmiHeader.biWidth       = (LONG)w;
                        bmi.bmiHeader.biHeight      = -(LONG)h;
                        bmi.bmiHeader.biPlanes      = 1;
                        bmi.bmiHeader.biBitCount    = 24;
                        bmi.bmiHeader.biCompression = BI_RGB;

                        HDC scr = GetDC(NULL);
                        int got = scr ? GetDIBits(scr, hbmp, 0, h, pix, &bmi, DIB_RGB_COLORS) : 0;
                        if (scr) ReleaseDC(NULL, scr);

                        if (got > 0) {
                            uint32_t dst_stride = (uint32_t)w * 3u;
                            if (src_stride != dst_stride) {
                                for (uint16_t y = 1; y < h; y++) {
                                    m_memcpy(pix + (size_t)y * dst_stride,
                                             pix + (size_t)y * src_stride,
                                             dst_stride);
                                }
                            }
                            send_msg(PMSG_CLIP_IMG_SET, pkt,
                                     (uint32_t)(sizeof(portal_clip_img_t) + pack_bytes));
                        }
                        HeapFree(GetProcessHeap(), 0, pkt);
                    }
                }
            }
        }
    }
    CloseClipboard();
}

static void set_win98_clipboard(const char *txt, size_t len) {
    if (!g_hwnd || !OpenClipboard(g_hwnd)) return;
    g_setting_clip = 1;
    EmptyClipboard();
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, len + 1u);
    if (hg) {
        char *dst = (char *)GlobalLock(hg);
        if (dst) {
            m_memcpy(dst, txt, len);
            dst[len] = '\0';
            GlobalUnlock(hg);
            if (!SetClipboardData(CF_TEXT, hg)) {
                GlobalFree(hg);
            }
        } else {
            GlobalFree(hg);
        }
    }
    CloseClipboard();
    g_setting_clip = 0;
}

static void set_win98_clipboard_utf8(const uint8_t *utf8, size_t len) {
    if (!g_hwnd || !utf8 || len == 0) return;
    size_t wunits = utf8_to_utf16le(utf8, len, NULL, 0);
    size_t cplen  = utf8_to_cp1252(utf8, len, NULL, 0);

    HGLOBAL hg_w = GlobalAlloc(GMEM_MOVEABLE, (wunits + 1u) * sizeof(uint16_t));
    if (hg_w) {
        uint16_t *wdst = (uint16_t *)GlobalLock(hg_w);
        if (wdst) {
            utf8_to_utf16le(utf8, len, wdst, wunits + 1u);
            GlobalUnlock(hg_w);
        } else {
            GlobalFree(hg_w);
            hg_w = NULL;
        }
    }

    HGLOBAL hg_a = GlobalAlloc(GMEM_MOVEABLE, cplen + 1u);
    if (hg_a) {
        char *adst = (char *)GlobalLock(hg_a);
        if (adst) {
            utf8_to_cp1252(utf8, len, adst, cplen + 1u);
            GlobalUnlock(hg_a);
        } else {
            GlobalFree(hg_a);
            hg_a = NULL;
        }
    }

    if (!hg_w && !hg_a) return;
    if (!OpenClipboard(g_hwnd)) {
        if (hg_w) GlobalFree(hg_w);
        if (hg_a) GlobalFree(hg_a);
        return;
    }
    g_setting_clip = 1;
    EmptyClipboard();
    if (hg_w && !SetClipboardData(CF_UNICODETEXT, hg_w)) {
        GlobalFree(hg_w);
    }
    if (hg_a && !SetClipboardData(CF_TEXT, hg_a)) {
        GlobalFree(hg_a);
    }
    CloseClipboard();
    g_setting_clip = 0;
}

static void set_win98_clipboard_img(const portal_clip_img_t *ih, const uint8_t *bgr) {
    uint16_t w = ih->width, h = ih->height;
    if (w == 0 || h == 0 || w > 2048 || h > 2048) return;
    uint32_t dst_stride = ((uint32_t)w * 3u + 3u) & ~3u;
    uint32_t img_bytes  = dst_stride * (uint32_t)h;
    uint32_t total_size = (uint32_t)sizeof(BITMAPINFOHEADER) + img_bytes;

    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, total_size);
    if (!hg) return;
    uint8_t *mem = (uint8_t *)GlobalLock(hg);
    if (!mem) { GlobalFree(hg); return; }

    BITMAPINFOHEADER *bih = (BITMAPINFOHEADER *)mem;
    m_memset(bih, 0, sizeof(*bih));
    bih->biSize        = sizeof(BITMAPINFOHEADER);
    bih->biWidth       = (LONG)w;
    bih->biHeight      = (LONG)h;
    bih->biPlanes      = 1;
    bih->biBitCount    = 24;
    bih->biCompression = BI_RGB;
    bih->biSizeImage   = img_bytes;

    uint8_t *dst_pix = mem + sizeof(BITMAPINFOHEADER);
    uint32_t src_stride = (uint32_t)w * 3u;
    for (uint16_t y = 0; y < h; y++) {
        uint8_t *drow = dst_pix + (size_t)(h - 1u - y) * dst_stride;
        m_memcpy(drow, bgr + (size_t)y * src_stride, src_stride);
        for (uint32_t pad = src_stride; pad < dst_stride; pad++) drow[pad] = 0;
    }
    GlobalUnlock(hg);

    if (!OpenClipboard(g_hwnd)) {
        GlobalFree(hg);
        return;
    }
    g_setting_clip = 1;
    EmptyClipboard();
    if (!SetClipboardData(CF_DIB, hg)) {
        GlobalFree(hg);
    }
    CloseClipboard();
    g_setting_clip = 0;
}

/* ============================================================================
 * Background Network Receiver Thread
 * ============================================================================ */
static DWORD WINAPI net_thread_proc(LPVOID param) {
    (void)param;
    int connect_fails = 0;

    while (!g_closing) {
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) {
            Sleep(1000);
            continue;
        }

        int one = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));

        struct sockaddr_in sa;
        m_memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port   = htons(g_host_port);
        sa.sin_addr.s_addr = parse_ipv4(g_host_ip);

        m_strcopy(g_status_txt, sizeof(g_status_txt), "Connecting to Linux Portal (");
        m_strcat(g_status_txt, sizeof(g_status_txt), g_host_ip);
        m_strcat(g_status_txt, sizeof(g_status_txt), ")...");
        if (g_hwnd) PostMessageA(g_hwnd, WM_APP_STATUS, 0, 0);

        if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
            closesocket(s);
            if (g_closing) break;
            connect_fails++;
            m_strcopy(g_status_txt, sizeof(g_status_txt),
                      "Waiting for Linux portal-hostd (10.0.2.2:9898)... retrying...");
            if (g_hwnd) PostMessageA(g_hwnd, WM_APP_STATUS, (WPARAM)(connect_fails >= 2 ? 1 : 0), 0);
            Sleep(1500);
            continue;
        }
        int got_welcome = 0;

        EnterCriticalSection(&g_send_cs);
        g_sock = s;
        LeaveCriticalSection(&g_send_cs);
        g_connected = 1;

        EnterCriticalSection(&g_fb_cs);
        g_shm_active    = 0;
        g_stage3_active = 0;
        g_uniform_wins  = 0;
        g_frame_is_shm  = 0;
        g_shm_slot      = NULL;
        g_shm_pixels    = NULL;
        LeaveCriticalSection(&g_fb_cs);

        portal_hello_t hello;
        m_memset(&hello, 0, sizeof(hello));
        hello.version = PORTAL_VERSION;
        hello.width   = g_wins[0].want_w;
        hello.height  = g_wins[0].want_h;
        hello.flags   = 0;
        if (g_shm_avail && !g_force_noshm) hello.flags |= PFLAG_SHM_CAP;
        if (!g_force_nostage3)             hello.flags |= (PFLAG_STAGE3_CAP | PFLAG_UNIFORM_WINS);
        m_strcopy(hello.app, sizeof(hello.app), g_app_name);
        m_strcopy(hello.url, sizeof(hello.url), g_app_url);

        m_strcopy(g_status_txt, sizeof(g_status_txt),
                  (hello.flags & PFLAG_STAGE3_CAP)
                      ? "Connected! Negotiating Stage-3 GPU Portal..."
                      : ((hello.flags & PFLAG_SHM_CAP)
                          ? "Connected [Zero-Copy SHM]! Launching Linux application..."
                          : "Connected! Launching Linux application..."));
        if (g_hwnd) PostMessageA(g_hwnd, WM_APP_STATUS, 0, 0);

        if (send_msg(PMSG_HELLO, &hello, sizeof(hello)) != 0) {
            goto disconnected;
        }

        uint16_t cur_fb_w = 0, cur_fb_h = 0;
        uint16_t cur_dx0 = 0, cur_dy0 = 0, cur_dx1 = 0, cur_dy1 = 0;

        while (!g_closing) {
            portal_hdr_t hdr;
            if (recv_exact(s, &hdr, sizeof(hdr)) != 0) break;
            if (hdr.magic != PORTAL_MAGIC || hdr.len > PORTAL_MAX_MSG_LEN) break;

            uint16_t win_id = hdr.flags;
            uint8_t *rx_heap = NULL;
            uint8_t *rx_ptr  = g_rx_buf;
            if (hdr.len > sizeof(g_rx_buf)) {
                rx_heap = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, hdr.len + 1u);
                if (!rx_heap) break;
                rx_ptr = rx_heap;
            }
            if (hdr.len > 0) {
                if (recv_exact(s, rx_ptr, hdr.len) != 0) {
                    if (rx_heap) HeapFree(GetProcessHeap(), 0, rx_heap);
                    break;
                }
            }

            switch (hdr.type) {
            case PMSG_WELCOME: {
                if (hdr.len < sizeof(portal_welcome_t)) break;
                const portal_welcome_t *wel = (const portal_welcome_t *)rx_ptr;
                got_welcome = 1;
                connect_fails = 0;
                int uniform = ((wel->flags & PFLAG_UNIFORM_WINS) != 0) ? 1 : 0;
                g_uniform_wins = uniform;
                if ((wel->flags & PFLAG_STAGE3_ACTIVE) && !g_force_nostage3) {
                    EnterCriticalSection(&g_fb_cs);
                    if (!uniform) {
                        g_wins[0].stage3_slot  = wel->shm_slot;
                        g_wins[0].stage3_epoch = 0u;
                        g_wins[0].has_shm_hash = 0;
                        g_wins[0].stage3_key   = wel->pix_offset ? wel->pix_offset
                                                                 : (wel->shm_slot < STAGE3_MAX_SLOTS
                                                                    ? PORTAL_STAGE3_KEY_RGB(wel->shm_slot)
                                                                    : 0x00010203u);
                    } else {
                        g_wins[0].stage3_slot  = 0xFFFFu;
                        g_wins[0].stage3_epoch = 0u;
                        g_wins[0].has_shm_hash = 0;
                    }
                    g_stage3_active = 1;
                    g_has_frame     = 1;
                    LeaveCriticalSection(&g_fb_cs);
                    if (g_hwnd) PostMessageA(g_hwnd, WM_APP_STAGE3_SYNC, 0, 0);
                } else if ((wel->flags & PFLAG_SHM_ACTIVE) && g_shm_avail && g_shm_base &&
                    wel->shm_offset + sizeof(portal_shm_slot_t) <= g_shm_size &&
                    wel->pix_offset + 4096u <= g_shm_size) {
                    EnterCriticalSection(&g_fb_cs);
                    g_shm_slot_id = wel->shm_slot;
                    g_shm_slot    = (const portal_shm_slot_t *)(g_shm_base + wel->shm_offset);
                    g_shm_pixels  = (const uint32_t *)(g_shm_base + wel->pix_offset);
                    g_shm_active  = 1;
                    LeaveCriticalSection(&g_fb_cs);
                }
                if (g_init_workarea.screen_w > 0 && g_init_workarea.screen_h > 0) {
                    EnterCriticalSection(&g_send_cs);
                    g_last_workarea = g_init_workarea;
                    g_workarea_sent = 1;
                    LeaveCriticalSection(&g_send_cs);
                    send_msg_w(PMSG_WORKAREA, 0u, &g_init_workarea, sizeof(g_init_workarea));
                }
                if (g_hwnd) PostMessageA(g_hwnd, WM_APP_CONNECTED, 0, 0);
                break;
            }

            case PMSG_SLOT_UPDATE: {
                if (hdr.len < sizeof(portal_slot_update_t)) break;
                portal_slot_update_t *su = (portal_slot_update_t *)HeapAlloc(GetProcessHeap(), 0, sizeof(*su));
                if (su) {
                    m_memcpy(su, rx_ptr, sizeof(*su));
                    post_app_ptr(WM_APP_SLOT_UPDATE, 0, su);
                }
                break;
            }

            case PMSG_SLOT_READY: {
                if (hdr.len < sizeof(portal_slot_ready_t)) break;
                const portal_slot_ready_t *sr = (const portal_slot_ready_t *)rx_ptr;
                if (g_hwnd) {
                    WPARAM winfo = ((WPARAM)sr->win_id) | (((WPARAM)sr->slot) << 16);
                    PostMessageA(g_hwnd, WM_APP_SLOT_READY, winfo, (LPARAM)sr->epoch);
                }
                break;
            }

            case PMSG_SUBWIN_OPEN: {
                if (hdr.len < sizeof(portal_subwin_open_t)) break;
                portal_subwin_open_t *sw = (portal_subwin_open_t *)HeapAlloc(GetProcessHeap(), 0, sizeof(*sw));
                if (sw) {
                    m_memcpy(sw, rx_ptr, sizeof(*sw));
                    sw->title[sizeof(sw->title) - 1] = '\0';
                    post_app_ptr(WM_APP_SUBWIN_OPEN, 0, sw);
                }
                break;
            }

            case PMSG_SUBWIN_CLOSE: {
                if (hdr.len < sizeof(portal_subwin_close_t)) break;
                const portal_subwin_close_t *sc = (const portal_subwin_close_t *)rx_ptr;
                if (g_hwnd) PostMessageA(g_hwnd, WM_APP_SUBWIN_CLOSE, (WPARAM)sc->win_id, 0);
                break;
            }

            case PMSG_SUBWIN_GEOM: {
                if (hdr.len < sizeof(portal_subwin_geom_t)) break;
                portal_subwin_geom_t *gm = (portal_subwin_geom_t *)HeapAlloc(GetProcessHeap(), 0, sizeof(*gm));
                if (gm) {
                    m_memcpy(gm, rx_ptr, sizeof(*gm));
                    post_app_ptr(WM_APP_SUBWIN_GEOM, 0, gm);
                }
                break;
            }

            case PMSG_SIZE_HINTS: {
                if (hdr.len < sizeof(portal_size_hints_t)) break;
                portal_size_hints_t *sh = (portal_size_hints_t *)HeapAlloc(GetProcessHeap(), 0, sizeof(*sh));
                if (sh) {
                    m_memcpy(sh, rx_ptr, sizeof(*sh));
                    post_app_ptr(WM_APP_SIZE_HINTS, (WPARAM)win_id, sh);
                }
                break;
            }

            case PMSG_INPUT_SHAPE: {
                if (hdr.len >= sizeof(portal_input_shape_t)) {
                    const portal_input_shape_t *sh = (const portal_input_shape_t *)rx_ptr;
                    if (sh->count <= 64u) {
                        uint32_t need = (uint32_t)sizeof(portal_input_shape_t) +
                                        (uint32_t)sh->count * (uint32_t)sizeof(portal_shape_rect_t);
                        if (hdr.len >= need) {
                            uint8_t *buf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, need);
                            if (buf) {
                                m_memcpy(buf, rx_ptr, need);
                                post_app_ptr(WM_APP_INPUT_SHAPE, (WPARAM)win_id, buf);
                            }
                        }
                    }
                }
                break;
            }

            case PMSG_APP_EXIT: {
                if (rx_heap) HeapFree(GetProcessHeap(), 0, rx_heap);
                g_app_exited = 1;
                g_closing = 1;
                if (g_hwnd) PostMessageA(g_hwnd, WM_CLOSE, 0, 0);
                goto disconnected;
            }

            case PMSG_SHM_FRAME: {
                if (hdr.len < sizeof(portal_shm_frame_t)) break;
                const portal_shm_frame_t *sf = (const portal_shm_frame_t *)rx_ptr;
                uint16_t sx0 = sf->dirty_x;
                uint16_t sy0 = sf->dirty_y;
                uint16_t sx1 = (uint16_t)(sf->dirty_x + sf->dirty_w);
                uint16_t sy1 = (uint16_t)(sf->dirty_y + sf->dirty_h);

                EnterCriticalSection(&g_fb_cs);
                g_shm_w = sf->fb_w;
                g_shm_h = sf->fb_h;
                g_frame_is_shm = 1;
                if (!g_dirty_valid) {
                    g_dirty_x0 = sx0; g_dirty_y0 = sy0;
                    g_dirty_x1 = sx1; g_dirty_y1 = sy1;
                    g_dirty_valid = 1;
                } else {
                    if (sx0 < g_dirty_x0) g_dirty_x0 = sx0;
                    if (sy0 < g_dirty_y0) g_dirty_y0 = sy0;
                    if (sx1 > g_dirty_x1) g_dirty_x1 = sx1;
                    if (sy1 > g_dirty_y1) g_dirty_y1 = sy1;
                }
                g_dirty_seq = sf->seq;
                g_has_frame = 1;
                g_frames_rx++;
                g_shm_frames++;
                LeaveCriticalSection(&g_fb_cs);

                if (g_hwnd) PostMessageA(g_hwnd, WM_APP_FRAME, (WPARAM)sf->seq, 0);
                break;
            }

            case PMSG_FRAME_BEGIN: {
                if (hdr.len < sizeof(portal_frame_begin_t)) break;
                const portal_frame_begin_t *fb = (const portal_frame_begin_t *)rx_ptr;
                cur_fb_w = fb->fb_w;
                cur_fb_h = fb->fb_h;
                cur_dx0  = fb->dirty_x;
                cur_dy0  = fb->dirty_y;
                cur_dx1  = (uint16_t)(fb->dirty_x + fb->dirty_w);
                cur_dy1  = (uint16_t)(fb->dirty_y + fb->dirty_h);

                EnterCriticalSection(&g_fb_cs);
                ensure_dib_locked(cur_fb_w, cur_fb_h);
                LeaveCriticalSection(&g_fb_cs);
                break;
            }

            case PMSG_TILE: {
                if (hdr.len < sizeof(portal_tile_hdr_t)) break;
                const portal_tile_hdr_t *th = (const portal_tile_hdr_t *)rx_ptr;
                if (th->w == 0 || th->h == 0 || th->w > PORTAL_TILE_SIZE || th->h > PORTAL_TILE_SIZE)
                    break;
                size_t npx = (size_t)th->w * (size_t)th->h;
                const uint32_t *pix = NULL;
                const uint8_t *pl = rx_ptr + sizeof(portal_tile_hdr_t);
                uint32_t pl_len = hdr.len - (uint32_t)sizeof(portal_tile_hdr_t);

                if (th->encoding == PTILE_RAW32) {
                    if (pl_len < npx * 4u) break;
                    pix = (const uint32_t *)pl;
                } else if (th->encoding == PTILE_RLE32) {
                    if (!decode_rle32((const uint32_t *)pl, pl_len / 4u, g_tile_px, npx))
                        break;
                    pix = g_tile_px;
                } else {
                    break;
                }

                EnterCriticalSection(&g_fb_cs);
                if (g_dib_bits && th->x + th->w <= g_dib_w && th->y + th->h <= g_dib_h) {
                    for (uint16_t r = 0; r < th->h; r++) {
                        uint32_t *dst = g_dib_bits + (size_t)(th->y + r) * (size_t)g_dib_w + th->x;
                        m_memcpy(dst, pix + (size_t)r * th->w, (size_t)th->w * 4u);
                    }
                    g_tiles_rx++;
                }
                LeaveCriticalSection(&g_fb_cs);
                break;
            }

            case PMSG_FRAME_END: {
                if (hdr.len < sizeof(portal_frame_end_t)) break;
                const portal_frame_end_t *fe = (const portal_frame_end_t *)rx_ptr;

                EnterCriticalSection(&g_fb_cs);
                g_frame_is_shm = 0;
                if (!g_dirty_valid) {
                    g_dirty_x0 = cur_dx0; g_dirty_y0 = cur_dy0;
                    g_dirty_x1 = cur_dx1; g_dirty_y1 = cur_dy1;
                    g_dirty_valid = 1;
                } else {
                    if (cur_dx0 < g_dirty_x0) g_dirty_x0 = cur_dx0;
                    if (cur_dy0 < g_dirty_y0) g_dirty_y0 = cur_dy0;
                    if (cur_dx1 > g_dirty_x1) g_dirty_x1 = cur_dx1;
                    if (cur_dy1 > g_dirty_y1) g_dirty_y1 = cur_dy1;
                }
                g_dirty_seq = fe->seq;
                g_has_frame = 1;
                g_frames_rx++;
                LeaveCriticalSection(&g_fb_cs);

                if (g_hwnd) PostMessageA(g_hwnd, WM_APP_FRAME, (WPARAM)fe->seq, 0);
                break;
            }

            case PMSG_TITLE: {
                if (hdr.len > 0) {
                    size_t n = hdr.len < 240 ? hdr.len : 240;
                    char *buf = (char *)HeapAlloc(GetProcessHeap(), 0, n + 32);
                    if (buf) {
                        m_memcpy(buf, rx_ptr, n);
                        buf[n] = '\0';
                        m_strcat(buf, n + 32,
                                 g_stage3_active ? " [Stage-3 GPU Portal]"
                                                 : (g_shm_active ? " [Zero-Copy Portal]" : " [Linux Portal]"));
                        post_app_ptr(WM_APP_TITLE, (WPARAM)win_id, buf);
                    }
                }
                break;
            }

            case PMSG_CLIP_DATA: {
                if (hdr.len > 0) {
                    char *buf = NULL;
                    if (rx_heap) {
                        buf = (char *)rx_heap;
                        rx_heap = NULL;
                    } else {
                        buf = (char *)HeapAlloc(GetProcessHeap(), 0, hdr.len + 1u);
                        if (buf) m_memcpy(buf, rx_ptr, hdr.len);
                    }
                    if (buf) {
                        buf[hdr.len] = '\0';
                        post_app_ptr(WM_APP_CLIPDATA, (WPARAM)hdr.len, buf);
                    }
                }
                break;
            }

            case PMSG_CLIP_UTF8_DATA: {
                if (hdr.len > 0) {
                    char *buf = NULL;
                    if (rx_heap) {
                        buf = (char *)rx_heap;
                        rx_heap = NULL;
                    } else {
                        buf = (char *)HeapAlloc(GetProcessHeap(), 0, hdr.len + 1u);
                        if (buf) m_memcpy(buf, rx_ptr, hdr.len);
                    }
                    if (buf) {
                        buf[hdr.len] = '\0';
                        post_app_ptr(WM_APP_CLIP_UTF8, (WPARAM)hdr.len, buf);
                    }
                }
                break;
            }

            case PMSG_CLIP_IMG_DATA: {
                if (hdr.len >= sizeof(portal_clip_img_t)) {
                    const portal_clip_img_t *ih = (const portal_clip_img_t *)rx_ptr;
                    uint32_t need = (uint32_t)sizeof(portal_clip_img_t) +
                                    (uint32_t)ih->width * (uint32_t)ih->height * 3u;
                    if (ih->width > 0 && ih->height > 0 && ih->width <= 2048u && ih->height <= 2048u &&
                        hdr.len >= need) {
                        uint8_t *buf = NULL;
                        if (rx_heap) {
                            buf = rx_heap;
                            rx_heap = NULL;
                        } else {
                            buf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, need);
                            if (buf) m_memcpy(buf, rx_ptr, need);
                        }
                        if (buf) {
                            post_app_ptr(WM_APP_CLIPIMG, 0, buf);
                        }
                    }
                }
                break;
            }

            case PMSG_ICON: {
                if (hdr.len >= sizeof(portal_icon_t)) {
                    const portal_icon_t *ih = (const portal_icon_t *)rx_ptr;
                    if (ih->size == 16u || ih->size == 32u) {
                        uint32_t need = (uint32_t)sizeof(portal_icon_t) +
                                        (uint32_t)ih->size * (uint32_t)ih->size * 4u;
                        if (hdr.len >= need) {
                            uint8_t *buf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, need);
                            if (buf) {
                                m_memcpy(buf, rx_ptr, need);
                                post_app_ptr(WM_APP_ICON, (WPARAM)win_id, buf);
                            }
                        }
                    }
                }
                break;
            }

            case PMSG_ATTENTION: {
                if (hdr.len >= sizeof(portal_attention_t)) {
                    const portal_attention_t *att = (const portal_attention_t *)rx_ptr;
                    if (g_hwnd) PostMessageA(g_hwnd, WM_APP_ATTENTION, (WPARAM)win_id, (LPARAM)att->urgent);
                }
                break;
            }

            case PMSG_CURSOR_SHAPE: {
                if (hdr.len >= sizeof(portal_cursor_t)) {
                    const portal_cursor_t *ch = (const portal_cursor_t *)rx_ptr;
                    uint32_t need = (uint32_t)sizeof(portal_cursor_t);
                    if (ch->shape == PCURSOR_CUSTOM) {
                        if (ch->w == 0 || ch->h == 0 || ch->w > 32u || ch->h > 32u) break;
                        need += (uint32_t)ch->w * (uint32_t)ch->h * 4u;
                    }
                    if (hdr.len >= need) {
                        uint8_t *buf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, need);
                        if (buf) {
                            m_memcpy(buf, rx_ptr, need);
                            post_app_ptr(WM_APP_CURSOR, 0, buf);
                        }
                    }
                }
                break;
            }

            case PMSG_FULLSCREEN: {
                if (hdr.len >= sizeof(portal_fullscreen_t)) {
                    const portal_fullscreen_t *fs = (const portal_fullscreen_t *)rx_ptr;
                    if (g_hwnd) PostMessageA(g_hwnd, WM_APP_FULLSCREEN, (WPARAM)win_id, (LPARAM)fs->fullscreen);
                }
                break;
            }

            case PMSG_CSD_MODE: {
                if (hdr.len >= sizeof(portal_csd_t)) {
                    const portal_csd_t *cm = (const portal_csd_t *)rx_ptr;
                    WPARAM winfo = ((WPARAM)win_id) |
                                   (((WPARAM)(cm->csd ? 1u : 0u)) << 16) |
                                   (((WPARAM)(cm->self_moveresize ? 1u : 0u)) << 17);
                    LPARAM dims = ((LPARAM)cm->min_w) | (((LPARAM)cm->min_h) << 16);
                    if (g_hwnd) PostMessageA(g_hwnd, WM_APP_CSD_MODE, winfo, dims);
                }
                break;
            }

            case PMSG_WM_ACTION: {
                if (hdr.len >= sizeof(portal_wm_action_t)) {
                    const portal_wm_action_t *act = (const portal_wm_action_t *)rx_ptr;
                    if (g_hwnd) PostMessageA(g_hwnd, WM_APP_WM_ACTION, (WPARAM)win_id, (LPARAM)act->action);
                }
                break;
            }

            case PMSG_RAISE: {
                if (g_hwnd) PostMessageA(g_hwnd, WM_APP_RAISE, (WPARAM)win_id, 0);
                break;
            }

            case PMSG_DND_START: {
                if (hdr.len >= sizeof(portal_dnd_start_t)) {
                    uint8_t *buf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, hdr.len + 2u);
                    if (buf) {
                        m_memcpy(buf, rx_ptr, hdr.len);
                        buf[hdr.len] = 0;
                        buf[hdr.len + 1u] = 0;
                        post_app_ptr(WM_APP_DND_START, (WPARAM)hdr.len, buf);
                    }
                }
                break;
            }

            case PMSG_TERM_STATE: {
                if (hdr.len >= sizeof(portal_term_state_t)) {
                    portal_term_state_t *ts = (portal_term_state_t *)HeapAlloc(GetProcessHeap(), 0, sizeof(*ts));
                    if (ts) {
                        m_memcpy(ts, rx_ptr, sizeof(*ts));
                        ts->font_name[sizeof(ts->font_name) - 1u] = '\0';
                        post_app_ptr(WM_APP_TERM_STATE, 0, ts);
                    }
                }
                break;
            }

            case PMSG_TERM_SCROLL: {
                if (hdr.len >= sizeof(portal_term_scroll_t)) {
                    portal_term_scroll_t *sc = (portal_term_scroll_t *)HeapAlloc(GetProcessHeap(), 0, sizeof(*sc));
                    if (sc) {
                        m_memcpy(sc, rx_ptr, sizeof(*sc));
                        post_app_ptr(WM_APP_TERM_SCROLL, 0, sc);
                    }
                }
                break;
            }

            case PMSG_TERM_CTXMENU: {
                if (hdr.len >= sizeof(portal_term_ctxmenu_t) && g_hwnd) {
                    const portal_term_ctxmenu_t *cm = (const portal_term_ctxmenu_t *)rx_ptr;
                    WPARAM flg = (cm->has_selection ? 1u : 0u) | (cm->has_xy ? 2u : 0u);
                    LPARAM xy  = MAKELPARAM((uint16_t)cm->x, (uint16_t)cm->y);
                    PostMessageA(g_hwnd, WM_APP_TERM_CTXMENU, flg, xy);
                }
                break;
            }

            default:
                break;
            }
            if (rx_heap) HeapFree(GetProcessHeap(), 0, rx_heap);
        }

disconnected:
        g_connected = 0;
        EnterCriticalSection(&g_send_cs);
        g_workarea_sent = 0;
        if (g_sock != INVALID_SOCKET) {
            closesocket(g_sock);
            g_sock = INVALID_SOCKET;
        }
        LeaveCriticalSection(&g_send_cs);

        if (g_uniform_wins && !g_closing) {
            g_app_exited = 1;
            g_closing = 1;
            HWND h = g_hwnd;
            if (h) PostMessageA(h, WM_CLOSE, 0, 0);
            break;
        }

        if (!g_closing) {
            if (!got_welcome) connect_fails++;
            m_strcopy(g_status_txt, sizeof(g_status_txt), "Disconnected from Linux Portal. Reconnecting...");
            if (g_hwnd) PostMessageA(g_hwnd, WM_APP_STATUS, (WPARAM)(connect_fails >= 2 ? 1 : 0), 0);
            Sleep(1500);
        }
    }
    return 0;
}

/* ============================================================================
 * Helper: Write Optional Automated Test Log
 * ============================================================================ */
static void write_test_log(void) {
    HANDLE hf = CreateFileA("C:\\PORTAL.LOG", GENERIC_WRITE, 0, NULL,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return;
    const portal_win_t *pw = &g_wins[0];
    if (g_uniform_wins) {
        for (uint16_t i = 1; i < MAX_PORTAL_WINS; i++) {
            if (g_wins[i].in_use && g_wins[i].hwnd && !g_wins[i].is_popup) {
                pw = &g_wins[i];
                break;
            }
        }
    }
    char buf[768], num[24];
    m_strcopy(buf, sizeof(buf), "PORTAL98 TEST LOG\r\n");
    m_strcat(buf, sizeof(buf), "connected=");
    m_u32_to_str((uint32_t)g_connected, num); m_strcat(buf, sizeof(buf), num);
    m_strcat(buf, sizeof(buf), " frames=");
    m_u32_to_str(g_frames_rx, num); m_strcat(buf, sizeof(buf), num);
    m_strcat(buf, sizeof(buf), " stage3_active=");
    m_u32_to_str((uint32_t)g_stage3_active, num); m_strcat(buf, sizeof(buf), num);
    m_strcat(buf, sizeof(buf), " uniform=");
    m_u32_to_str((uint32_t)g_uniform_wins, num); m_strcat(buf, sizeof(buf), num);
    m_strcat(buf, sizeof(buf), " s3_slot=");
    m_u32_to_str(pw->stage3_slot, num); m_strcat(buf, sizeof(buf), num);
    m_strcat(buf, sizeof(buf), " s3_shm=");
    m_u32_to_str(g_s3_shm ? 1u : 0u, num); m_strcat(buf, sizeof(buf), num);
    m_strcat(buf, sizeof(buf), "\r\ntitle=");
    m_strcat(buf, sizeof(buf), pw->title);
    m_strcat(buf, sizeof(buf), "\r\n");
    DWORD wr = 0;
    WriteFile(hf, buf, (DWORD)m_strlen(buf), &wr, NULL);
    CloseHandle(hf);
}

/* ============================================================================
 * Input, Rect, Focus, Icon, Cursor, CSD & Fullscreen Helpers
 * ============================================================================ */
static void get_nc_overhead(const portal_win_t *pw, int *out_w, int *out_h) {
    *out_w = 0;
    *out_h = 0;
    if (!pw || !pw->hwnd || pw->csd_mode || pw->fullscreen || pw->is_popup) return;
    DWORD st  = (DWORD)GetWindowLongA(pw->hwnd, GWL_STYLE) & ~(DWORD)(WS_MINIMIZE | WS_MAXIMIZE);
    DWORD exs = (DWORD)GetWindowLongA(pw->hwnd, GWL_EXSTYLE);
    RECT adj = { 0, 0, 0, 0 };
    if (AdjustWindowRectEx(&adj, st, GetMenu(pw->hwnd) != NULL, exs)) {
        if (st & WS_VSCROLL) adj.right += GetSystemMetrics(SM_CXVSCROLL);
        *out_w = (int)(adj.right - adj.left);
        *out_h = (int)(adj.bottom - adj.top);
    }
}

static void send_resize_msg(portal_win_t *pw, uint16_t w, uint16_t h) {
    if (!g_connected || !pw) return;
    if (g_uniform_wins && pw->win_id == 0) return;
    portal_resize_t rz;
    rz.width  = w;
    rz.height = h;
    rz.serial = ++pw->cfg_serial;
    send_msg_w(PMSG_RESIZE, pw->win_id, &rz, sizeof(rz));
}
static void send_mouse_btn(portal_win_t *pw, int16_t x, int16_t y, uint8_t btn, uint8_t down) {
    portal_mouse_t m;
    m.x = x; m.y = y; m.button = btn; m.down = down; m.pad = 0;
    send_msg_w(PMSG_MOUSE_BTN, pw ? pw->win_id : 0u, &m, sizeof(m));
}

static void send_key_ev(portal_win_t *pw, WPARAM vk, LPARAM lp, int down) {
    portal_key_t k;
    k.vk       = (uint16_t)vk;
    k.scancode = (uint16_t)((lp >> 16) & 0xFFu);
    k.flags    = (down ? PKEY_DOWN : 0u) |
                 ((lp & 0x01000000L) ? PKEY_EXTENDED : 0u) |
                 ((vk == VK_PAUSE) ? PKEY_PAUSE : 0u);
    send_msg_w(PMSG_KEY, pw ? pw->win_id : 0u, &k, sizeof(k));
}

static void send_sync_keys(portal_win_t *pw, int release_all) {
    if (!g_connected) return;
    portal_sync_keys_t sk;
    m_memset(&sk, 0, sizeof(sk));
    sk.release_all = release_all ? 1u : 0u;
    if (release_all) {
        sk.mods  = 0u;
        sk.locks = 0xFFFFu;
    } else {
        uint16_t mods = 0;
        if (GetAsyncKeyState(VK_LSHIFT)   & 0x8000) mods |= PMOD_LSHIFT;
        if (GetAsyncKeyState(VK_RSHIFT)   & 0x8000) mods |= PMOD_RSHIFT;
        if (GetAsyncKeyState(VK_LCONTROL) & 0x8000) mods |= PMOD_LCTRL;
        if (GetAsyncKeyState(VK_RCONTROL) & 0x8000) mods |= PMOD_RCTRL;
        if (GetAsyncKeyState(VK_LMENU)    & 0x8000) mods |= PMOD_LALT;
        if (GetAsyncKeyState(VK_RMENU)    & 0x8000) mods |= PMOD_RALT;
        uint16_t locks = 0;
        if (GetKeyState(VK_CAPITAL) & 1) locks |= PLOCK_CAPS;
        if (GetKeyState(VK_NUMLOCK) & 1) locks |= PLOCK_NUM;
        if (GetKeyState(VK_SCROLL)  & 1) locks |= PLOCK_SCROLL;
        sk.mods  = mods;
        sk.locks = locks;
    }
    send_msg_w(PMSG_SYNC_KEYS, pw ? pw->win_id : 0u, &sk, sizeof(sk));
}

static void send_window_rect_tcp(portal_win_t *pw, int force) {
    if (!g_connected || !g_stage3_active || !pw || !pw->hwnd) return;
    if (g_uniform_wins && pw->win_id == 0) return;
    uint8_t vis = (!pw->wait_ready && IsWindowVisible(pw->hwnd) && !IsIconic(pw->hwnd)) ? 1u : 0u;
    RECT rc;
    POINT pt;
    pt.x = 0; pt.y = 0;
    rc.left = rc.top = rc.right = rc.bottom = 0;
    if (vis) {
        if (pw->fullscreen) {
            pt.x = 0; pt.y = 0;
            rc.left = 0; rc.top = 0;
            rc.right  = GetSystemMetrics(SM_CXSCREEN);
            rc.bottom = GetSystemMetrics(SM_CYSCREEN);
        } else {
            GetClientRect(pw->hwnd, &rc);
            ClientToScreen(pw->hwnd, &pt);
        }
    }
    int16_t  nx = (int16_t)pt.x;
    int16_t  ny = (int16_t)pt.y;
    uint16_t nw = (rc.right > rc.left) ? (uint16_t)(rc.right - rc.left) : 0u;
    uint16_t nh = (rc.bottom > rc.top) ? (uint16_t)(rc.bottom - rc.top) : 0u;
    if (nw == 0 || nh == 0) vis = 0;

    /* During an active pure-position drag when IVSHMEM is live, skip TCP PMSG_WINDOW_RECT
     * storm (avoids 100/sec XMoveWindow/Electron re-configure overhead); WM_EXITSIZEMOVE
     * flushes the final settled coordinates once the user releases the mouse button! */
    if (!force && g_s3_shm && (pw->in_size_move || pw->in_nc_drag) &&
        nw == pw->last_rw && nh == pw->last_rh && vis == pw->last_rvis) {
        return;
    }

    if (!force && nx == pw->last_rx && ny == pw->last_ry &&
        nw == pw->last_rw && nh == pw->last_rh && vis == pw->last_rvis) {
        return;
    }
    pw->last_rx = nx; pw->last_ry = ny;
    pw->last_rw = nw; pw->last_rh = nh;
    pw->last_rvis = vis;

    portal_win_rect_t wr;
    wr.x = nx; wr.y = ny; wr.w = nw; wr.h = nh;
    wr.visible = vis;
    wr.pad0 = 0;
    wr.serial = (uint16_t)((++pw->cfg_serial) & 0xFFFFu);
    send_msg_w(PMSG_WINDOW_RECT, pw->win_id, &wr, sizeof(wr));
}

static void send_window_rect(portal_win_t *pw, int force) {
    if (!g_stage3_active || !pw || !pw->hwnd) return;
    if (g_uniform_wins && pw->win_id == 0) return;
    /* ALWAYS refresh zero-latency IVSHMEM v2 Z-order + visible clip-rects immediately! */
    refresh_all_shm_rects();
    send_window_rect_tcp(pw, force);
}

static void free_stage3_tile(portal_win_t *pw) {
    if (!pw) return;
    if (pw->stage3_tile_dc && pw->stage3_tile_old) {
        SelectObject(pw->stage3_tile_dc, pw->stage3_tile_old);
        pw->stage3_tile_old = NULL;
    }
    if (pw->stage3_tile_bmp) {
        DeleteObject(pw->stage3_tile_bmp);
        pw->stage3_tile_bmp = NULL;
    }
    if (pw->stage3_tile_dc) {
        DeleteDC(pw->stage3_tile_dc);
        pw->stage3_tile_dc = NULL;
    }
    pw->stage3_tile_slot = 0xFFFFu;
}

static void ensure_stage3_brush(portal_win_t *pw) {
    if (!pw) return;
    if (pw->is_popup) {
        /* Popups NEVER paint chroma-key/phase-key so underlying Win98 desktop/windows
         * remain intact for premultiplied ARGB8888 rounded corners, shadows & toast fades! */
        if (pw->stage3_brush) {
            DeleteObject(pw->stage3_brush);
            pw->stage3_brush = NULL;
        }
        free_stage3_tile(pw);
        return;
    }
    if (pw->stage3_brush) {
        DeleteObject(pw->stage3_brush);
        pw->stage3_brush = NULL;
    }
    COLORREF c = (pw->stage3_slot < STAGE3_MAX_SLOTS)
        ? RGB(1, 2, 3 + pw->stage3_slot)
        : RGB((pw->stage3_key >> 16) & 0xFFu,
              (pw->stage3_key >> 8)  & 0xFFu,
              (pw->stage3_key)       & 0xFFu);
    pw->stage3_brush = CreateSolidBrush(c);

    /* Build a 256x256 Dark Low-Luminance self-synchronizing phase-key tile (repeating the
     * 32x32 pattern 8x8) for slot s (Wave 5: cuts BitBlts for 1600x1200 from ~130 to ~25!).
     * Even X pixels carry (R=1, G=2, B=3+s);
     * Odd X pixels carry  (R=4+((x>>1)&15), G=4+(y&31), B=16+s). */
    if (pw->stage3_slot < STAGE3_MAX_SLOTS) {
        if (pw->stage3_tile_bmp && pw->stage3_tile_slot == pw->stage3_slot) return;
        free_stage3_tile(pw);

        HDC scr = GetDC(NULL);
        if (!scr) return;
        HDC mdc = CreateCompatibleDC(scr);
        ReleaseDC(NULL, scr);
        if (!mdc) return;

        BITMAPINFO bmi;
        m_memset(&bmi, 0, sizeof(bmi));
        bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth       = 256;
        bmi.bmiHeader.biHeight      = -256;
        bmi.bmiHeader.biPlanes      = 1;
        bmi.bmiHeader.biBitCount    = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void *bits_v = NULL;
        HBITMAP hb = CreateDIBSection(mdc, &bmi, DIB_RGB_COLORS, &bits_v, NULL, 0);
        if (!hb || !bits_v) {
            if (hb) DeleteObject(hb);
            DeleteDC(mdc);
            return;
        }

        /* 128x128 Dark Low-Luminance Phase Key (repeated 2x2 in 256x256 tile):
         * Full +/-64 px (3,840 px/s) whip-drag lock with max channel <= 35 (13.7% dark charcoal)!
         * Even X: (R=1, G=2, B=3+s)
         * Odd  X: rx=(x>>1)&63, ry=y&127; R=4+(rx&31), G=4+(ry&31), B=16+(((rx>>5)&1)<<2)+((ry>>5)&3) */
        uint32_t s = pw->stage3_slot;
        uint32_t even_px = (1u << 16) | (2u << 8) | (3u + s);
        uint32_t *bits = (uint32_t *)bits_v;
        for (uint32_t y = 0; y < 256u; y++) {
            uint32_t *row = bits + y * 256u;
            uint32_t ry = y & 127u;
            uint32_t g  = 4u + (ry & 31u);
            uint32_t ry_hi = (ry >> 5) & 3u;
            for (uint32_t x = 0; x < 256u; x++) {
                if ((x & 1u) == 0u) {
                    row[x] = even_px;
                } else {
                    uint32_t rx = (x >> 1) & 63u;
                    uint32_t r  = 4u + (rx & 31u);
                    uint32_t b  = 16u + (((rx >> 5) & 1u) << 2) + ry_hi;
                    row[x] = (r << 16) | (g << 8) | b;
                }
            }
        }
        pw->stage3_tile_dc   = mdc;
        pw->stage3_tile_bmp  = hb;
        pw->stage3_tile_old  = (HBITMAP)SelectObject(mdc, hb);
        pw->stage3_tile_slot = s;
    } else {
        free_stage3_tile(pw);
    }
}

static void paint_stage3_rect(portal_win_t *pw, HDC hdc, const RECT *rc) {
    if (!pw || pw->is_popup || !hdc || !rc) return;
    if (!pw->stage3_brush || (pw->stage3_slot < STAGE3_MAX_SLOTS && pw->stage3_tile_slot != pw->stage3_slot)) {
        ensure_stage3_brush(pw);
    }
    if (pw->stage3_tile_dc && pw->stage3_tile_bmp && pw->stage3_slot < STAGE3_MAX_SLOTS) {
        int x0 = rc->left, y0 = rc->top, x1 = rc->right, y1 = rc->bottom;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        for (int y = y0; y < y1; ) {
            int sy = y & 255;
            int th = 256 - sy;
            if (y + th > y1) th = y1 - y;
            for (int x = x0; x < x1; ) {
                int sx = x & 255;
                int tw = 256 - sx;
                if (x + tw > x1) tw = x1 - x;
                BitBlt(hdc, x, y, tw, th, pw->stage3_tile_dc, sx, sy, SRCCOPY);
                x += tw;
            }
            y += th;
        }
    } else if (pw->stage3_brush) {
        FillRect(hdc, rc, pw->stage3_brush);
    }
}

/* ============================================================================
 * Win98 SE Native Icon / Cursor Builders (#19, #28)
 * ============================================================================ */
static HICON create_icon_or_cursor_from_bgra(int is_icon, uint16_t src_w, uint16_t src_h,
                                             uint16_t hot_x, uint16_t hot_y,
                                             const uint8_t *bgra) {
    if (src_w == 0 || src_h == 0 || src_w > 32u || src_h > 32u) return NULL;
    uint16_t dst_w = is_icon ? src_w : 32u;
    uint16_t dst_h = is_icon ? src_h : 32u;
    if (hot_x >= dst_w) hot_x = (uint16_t)(dst_w - 1u);
    if (hot_y >= dst_h) hot_y = (uint16_t)(dst_h - 1u);

    BITMAPINFO bmi;
    m_memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = (LONG)dst_w;
    bmi.bmiHeader.biHeight      = (LONG)dst_h;
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HDC scr = GetDC(NULL);
    HBITMAP hbm_color = CreateDIBSection(scr, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, scr);
    if (!hbm_color || !bits) {
        if (hbm_color) DeleteObject(hbm_color);
        return NULL;
    }

    uint8_t mask_bits[4 * 32];
    uint32_t mask_stride = ((dst_w + 15u) / 16u) * 2u;
    m_memset(mask_bits, 0xFFu, sizeof(mask_bits));
    m_memset(bits, 0x00u, (size_t)dst_w * (size_t)dst_h * 4u);

    for (uint16_t y = 0; y < src_h; y++) {
        uint32_t *dst_row = (uint32_t *)bits + (size_t)(dst_h - 1u - y) * (size_t)dst_w;
        uint8_t  *msk_row = mask_bits + (size_t)y * (size_t)mask_stride;
        for (uint16_t x = 0; x < src_w; x++) {
            const uint8_t *sp = bgra + ((size_t)y * (size_t)src_w + (size_t)x) * 4u;
            uint8_t b = sp[0], g = sp[1], r = sp[2], a = sp[3];
            if (a >= 96u) {
                msk_row[x >> 3] &= (uint8_t)~(0x80u >> (x & 7u));
                dst_row[x] = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
            } else {
                dst_row[x] = 0u;
            }
        }
    }

    HBITMAP hbm_mask = CreateBitmap((int)dst_w, (int)dst_h, 1, 1, mask_bits);
    if (!hbm_mask) {
        DeleteObject(hbm_color);
        return NULL;
    }

    ICONINFO ii;
    m_memset(&ii, 0, sizeof(ii));
    ii.fIcon    = is_icon ? TRUE : FALSE;
    ii.xHotspot = is_icon ? 0u : (DWORD)hot_x;
    ii.yHotspot = is_icon ? 0u : (DWORD)hot_y;
    ii.hbmMask  = hbm_mask;
    ii.hbmColor = hbm_color;

    HICON hres = CreateIconIndirect(&ii);
    DeleteObject(hbm_mask);
    DeleteObject(hbm_color);
    return hres;
}

static HCURSOR create_win98_hand_cursor(HINSTANCE hInst) {
    static const char *const art[20] = {
        ".....##..........",
        "....#WW#.........",
        "....#WW#.........",
        "....#WW#.........",
        "....#WW#.........",
        "....#WW###.......",
        "....#WW#WW###....",
        "....#WW#WW#WW##..",
        ".##.#WW#WW#WW#W#.",
        "#WW##WWWWWWWW#W#.",
        "#WWW#WWWWWWWWWW#.",
        ".#WWWWWWWWWWWWW#.",
        "..#WWWWWWWWWWWW#.",
        "..#WWWWWWWWWWWW#.",
        "...#WWWWWWWWWW#..",
        "...#WWWWWWWWWW#..",
        "....#WWWWWWWW#...",
        "....#WWWWWWWW#...",
        "....#WWWWWWWW#...",
        "....##########..."
    };
    uint8_t and_m[128], xor_m[128];
    m_memset(and_m, 0xFFu, sizeof(and_m));
    m_memset(xor_m, 0x00u, sizeof(xor_m));
    for (int y = 0; y < 20; y++) {
        for (int x = 0; x < 17; x++) {
            char c = art[y][x];
            uint8_t bit = (uint8_t)(0x80u >> (x & 7));
            int off = y * 4 + (x >> 3);
            if (c == '#') {
                and_m[off] &= (uint8_t)~bit;
            } else if (c == 'W') {
                and_m[off] &= (uint8_t)~bit;
                xor_m[off] |= bit;
            }
        }
    }
    return CreateCursor(hInst, 5, 0, 32, 32, and_m, xor_m);
}

static HCURSOR create_blank_cursor(HINSTANCE hInst) {
    uint8_t and_m[128], xor_m[128];
    m_memset(and_m, 0xFFu, sizeof(and_m));
    m_memset(xor_m, 0x00u, sizeof(xor_m));
    return CreateCursor(hInst, 0, 0, 32, 32, and_m, xor_m);
}

static void init_portal_cursors(HINSTANCE hInst) {
    if (g_own_hand_cur) {
        if (g_cur_cursor == g_own_hand_cur) g_cur_cursor = NULL;
        DestroyCursor(g_own_hand_cur);
        g_own_hand_cur = NULL;
    }
    if (g_own_blank_cur) {
        if (g_cur_cursor == g_own_blank_cur) g_cur_cursor = NULL;
        DestroyCursor(g_own_blank_cur);
        g_own_blank_cur = NULL;
    }
    g_std_cursors[PCURSOR_ARROW]       = LoadCursorA(NULL, IDC_ARROW);
    g_std_cursors[PCURSOR_IBEAM]       = LoadCursorA(NULL, IDC_IBEAM);
    HCURSOR hand = LoadCursorA(NULL, MAKEINTRESOURCEA(32649));
    if (!hand) {
        g_own_hand_cur = create_win98_hand_cursor(hInst);
        hand = g_own_hand_cur ? g_own_hand_cur : g_std_cursors[PCURSOR_ARROW];
    }
    g_std_cursors[PCURSOR_HAND]        = hand;
    g_std_cursors[PCURSOR_WAIT]        = LoadCursorA(NULL, IDC_WAIT);
    g_std_cursors[PCURSOR_APPSTARTING] = LoadCursorA(NULL, IDC_APPSTARTING);
    g_std_cursors[PCURSOR_CROSS]       = LoadCursorA(NULL, IDC_CROSS);
    g_std_cursors[PCURSOR_NO]          = LoadCursorA(NULL, IDC_NO);
    g_std_cursors[PCURSOR_SIZEWE]      = LoadCursorA(NULL, IDC_SIZEWE);
    g_std_cursors[PCURSOR_SIZENS]      = LoadCursorA(NULL, IDC_SIZENS);
    g_std_cursors[PCURSOR_SIZENWSE]    = LoadCursorA(NULL, IDC_SIZENWSE);
    g_std_cursors[PCURSOR_SIZENESW]    = LoadCursorA(NULL, IDC_SIZENESW);
    g_std_cursors[PCURSOR_SIZEALL]     = LoadCursorA(NULL, IDC_SIZEALL);
    g_own_blank_cur                    = create_blank_cursor(hInst);
    g_std_cursors[PCURSOR_NONE]        = g_own_blank_cur ? g_own_blank_cur : g_std_cursors[PCURSOR_ARROW];
    if (!g_cur_cursor || g_cur_cursor != g_custom_cursor) {
        g_cur_cursor = g_std_cursors[PCURSOR_ARROW];
    }
}

static int read_bitmap_topdown_bgra(HDC hdc, HBITMAP hbm, int w, int h, uint32_t *dst) {
    BITMAPINFO bmi;
    m_memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = (LONG)w;
    bmi.bmiHeader.biHeight      = -(LONG)h;
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    return GetDIBits(hdc, hbm, 0, (UINT)h, dst, &bmi, DIB_RGB_COLORS) != 0;
}

static void send_win98_std_cursors(void) {
    if (!g_connected || !g_stage3_active) return;

    /* Single heap allocation (avoid putting 64 KB arrays on the Win98 stack):
     *   [0..32767]     mask_px  (up to 64 * 128 * 4 bytes)
     *   [32768..49151] color_px (up to 64 * 64 * 4 bytes)
     *   [49152..65543] pkt_buf  (sizeof(portal_cursor_t)=8 + 64 * 64 * 4 bytes)
     *   [65544..69639] xor_flag (up to 64 * 64 bytes) */
    const size_t mask_bytes  = 64u * 128u * 4u;
    const size_t color_bytes = 64u * 64u * 4u;
    const size_t pkt_bytes   = sizeof(portal_cursor_t) + 64u * 64u * 4u;
    const size_t xor_bytes   = 64u * 64u;
    uint8_t *arena = (uint8_t *)HeapAlloc(GetProcessHeap(), 0,
                                          mask_bytes + color_bytes + pkt_bytes + xor_bytes);
    if (!arena) return;

    uint32_t *mask_px  = (uint32_t *)arena;
    uint32_t *color_px = (uint32_t *)(arena + mask_bytes);
    uint8_t  *pkt_buf  = arena + mask_bytes + color_bytes;
    uint32_t *out_px   = (uint32_t *)(pkt_buf + sizeof(portal_cursor_t));
    uint8_t  *xor_flag = pkt_buf + pkt_bytes;

    HDC hdc = GetDC(NULL);
    if (!hdc) {
        HeapFree(GetProcessHeap(), 0, arena);
        return;
    }

    for (uint8_t shape = PCURSOR_ARROW; shape <= PCURSOR_SIZEALL; shape++) {
        HCURSOR hcur = g_std_cursors[shape];
        if (!hcur) continue;

        ICONINFO ii;
        m_memset(&ii, 0, sizeof(ii));
        if (!GetIconInfo(hcur, &ii)) continue;

        int w = 0, h = 0;
        int ok = 0;
        int any_xor = 0;

        if (ii.hbmColor != NULL) {
            BITMAP bm_c, bm_m;
            if (ii.hbmMask != NULL &&
                GetObjectA(ii.hbmColor, sizeof(bm_c), &bm_c) &&
                GetObjectA(ii.hbmMask, sizeof(bm_m), &bm_m)) {
                w = (int)bm_c.bmWidth;
                h = (int)bm_c.bmHeight;
                int mh = (int)bm_m.bmHeight;
                if (w >= 1 && w <= 64 && h >= 1 && h <= 64 &&
                    (int)bm_m.bmWidth == w && (mh == h || mh == h * 2) &&
                    read_bitmap_topdown_bgra(hdc, ii.hbmColor, w, h, color_px) &&
                    read_bitmap_topdown_bgra(hdc, ii.hbmMask, w, mh, mask_px)) {
                    size_t npx = (size_t)w * (size_t)h;
                    m_memset(xor_flag, 0, npx);
                    for (size_t i = 0; i < npx; i++) {
                        int and_bit = ((mask_px[i] & 0x00FFFFFFu) != 0u);
                        uint32_t rgb = color_px[i] & 0x00FFFFFFu;
                        if (!and_bit) {
                            out_px[i] = 0xFF000000u | rgb;
                        } else if (rgb == 0u) {
                            out_px[i] = 0x00000000u;
                        } else {
                            xor_flag[i] = 1u;
                            any_xor = 1;
                            out_px[i] = 0xFF000000u;
                        }
                    }
                    ok = 1;
                }
            }
        } else if (ii.hbmMask != NULL) {
            BITMAP bm_m;
            if (GetObjectA(ii.hbmMask, sizeof(bm_m), &bm_m)) {
                w = (int)bm_m.bmWidth;
                int mh = (int)bm_m.bmHeight;
                h = mh / 2;
                if (w >= 1 && w <= 64 && h >= 1 && h <= 64 && (mh & 1) == 0 &&
                    read_bitmap_topdown_bgra(hdc, ii.hbmMask, w, mh, mask_px)) {
                    size_t npx = (size_t)w * (size_t)h;
                    m_memset(xor_flag, 0, npx);
                    for (int y = 0; y < h; y++) {
                        for (int x = 0; x < w; x++) {
                            size_t i = (size_t)y * (size_t)w + (size_t)x;
                            int and_bit = ((mask_px[i] & 0x00FFFFFFu) != 0u);
                            int xor_bit = ((mask_px[(size_t)(y + h) * (size_t)w + (size_t)x] & 0x00FFFFFFu) != 0u);
                            if (!and_bit && !xor_bit) {
                                out_px[i] = 0xFF000000u;
                            } else if (!and_bit && xor_bit) {
                                out_px[i] = 0xFFFFFFFFu;
                            } else if (and_bit && !xor_bit) {
                                out_px[i] = 0x00000000u;
                            } else {
                                xor_flag[i] = 1u;
                                any_xor = 1;
                                out_px[i] = 0xFF000000u;
                            }
                        }
                    }
                    ok = 1;
                }
            }
        }

        if (ii.hbmMask)  DeleteObject(ii.hbmMask);
        if (ii.hbmColor) DeleteObject(ii.hbmColor);
        if (!ok) continue;

        /* XOR-invert legibility halo: give Win98 XOR I-beam/crosshair a 1px white outline */
        if (any_xor) {
            for (int y = 0; y < h; y++) {
                for (int x = 0; x < w; x++) {
                    size_t idx = (size_t)y * (size_t)w + (size_t)x;
                    if (out_px[idx] != 0u) continue;
                    if ((x > 0     && xor_flag[idx - 1u]) ||
                        (x + 1 < w && xor_flag[idx + 1u]) ||
                        (y > 0     && xor_flag[idx - (size_t)w]) ||
                        (y + 1 < h && xor_flag[idx + (size_t)w])) {
                        out_px[idx] = 0xFFFFFFFFu;
                    }
                }
            }
        }

        portal_cursor_t *ch = (portal_cursor_t *)pkt_buf;
        m_memset(ch, 0, sizeof(*ch));
        ch->shape = shape;
        ch->w     = (uint8_t)w;
        ch->h     = (uint8_t)h;
        ch->hot_x = (ii.xHotspot < (DWORD)w) ? (uint8_t)ii.xHotspot : 0u;
        ch->hot_y = (ii.yHotspot < (DWORD)h) ? (uint8_t)ii.yHotspot : 0u;

        send_msg(PMSG_WIN98_CURSOR_BITMAP, pkt_buf,
                 (uint32_t)(sizeof(portal_cursor_t) + (size_t)w * (size_t)h * 4u));
    }

    ReleaseDC(NULL, hdc);
    HeapFree(GetProcessHeap(), 0, arena);
}

static void apply_cursor_if_over_any_window(void) {
    if (!g_cur_cursor) return;
    POINT pt;
    if (!GetCursorPos(&pt)) return;
    HWND hw = WindowFromPoint(pt);
    uint16_t start = g_uniform_wins ? 1u : 0u;
    for (uint16_t i = start; i < MAX_PORTAL_WINS; i++) {
        if (g_wins[i].in_use && g_wins[i].hwnd == hw) {
            ScreenToClient(hw, &pt);
            RECT rc;
            GetClientRect(hw, &rc);
            if (pt.x >= 0 && pt.y >= 0 && pt.x < rc.right && pt.y < rc.bottom) {
                SetCursor(g_cur_cursor);
            }
            return;
        }
    }
}

static void send_focus_state(portal_win_t *pw, int focused) {
    if (!g_connected || !pw || pw->is_popup) return;
    if (g_uniform_wins && pw->win_id == 0) return;
    int f = focused ? 1 : 0;
    if (f == pw->win_focused) return;
    pw->win_focused = f;
    portal_focus_t msg;
    msg.focused = (uint8_t)f;
    msg.pad[0] = msg.pad[1] = msg.pad[2] = 0;
    send_msg_w(PMSG_FOCUS, pw->win_id, &msg, sizeof(msg));
    refresh_all_shm_rects();
}

static void send_win_state(portal_win_t *pw) {
    if (!g_connected || !pw || !pw->hwnd || pw->is_popup) return;
    if (g_uniform_wins && pw->win_id == 0) return;
    uint8_t fl = 0;
    if (pw->fullscreen)                        fl |= PWS_FULLSCREEN;
    if (IsZoomed(pw->hwnd) && !pw->fullscreen) fl |= PWS_MAXIMIZED;
    if (IsIconic(pw->hwnd))                    fl |= PWS_MINIMIZED;
    if (fl == pw->last_win_state) return;
    pw->last_win_state = fl;
    portal_win_state_t ws;
    ws.flags = fl;
    ws.pad[0] = ws.pad[1] = ws.pad[2] = 0;
    send_msg_w(PMSG_WIN_STATE, pw->win_id, &ws, sizeof(ws));
}

static void apply_csd_mode(portal_win_t *pw, int enable, int self_mr, uint16_t min_w, uint16_t min_h) {
    if (!pw || !pw->hwnd || pw->is_popup) return;
    if (min_w >= 80 && min_w <= 2048) pw->min_w = min_w;
    if (min_h >= 60 && min_h <= 2048) pw->min_h = min_h;
    int smr = self_mr ? 1 : 0;
    int smr_changed = (smr != pw->self_moveresize);
    pw->self_moveresize = smr;
    if (enable == pw->csd_mode) {
        if (smr_changed) send_window_rect(pw, 0);
        return;
    }
    pw->csd_mode = enable;
    if (pw->fullscreen) {
        if (smr_changed) send_window_rect(pw, 0);
        return;
    }

    HWND hwnd = pw->hwnd;
    RECT cur_rc;
    GetWindowRect(hwnd, &cur_rc);
    int was_zoomed = IsZoomed(hwnd);
    LONG vis_flag = pw->wait_ready ? 0L : (LONG)WS_VISIBLE;
    UINT swp_show = pw->wait_ready ? SWP_NOACTIVATE : SWP_SHOWWINDOW;

    if (enable) {
        LONG style = WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | vis_flag;
        if (!pw->no_resize) style |= (WS_THICKFRAME | WS_MAXIMIZEBOX);
        if (was_zoomed) style |= WS_MAXIMIZE;
        SetWindowLongA(hwnd, GWL_STYLE, style);
        SetWindowLongA(hwnd, GWL_EXSTYLE, GetWindowLongA(hwnd, GWL_EXSTYLE) &
                       ~(WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE));
        if (was_zoomed) {
            RECT wa;
            if (SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0)) {
                SetWindowPos(hwnd, NULL, wa.left, wa.top, wa.right - wa.left, wa.bottom - wa.top,
                             SWP_NOZORDER | SWP_FRAMECHANGED | swp_show);
            }
        } else {
            int nw = (pw->want_w >= pw->min_w) ? (int)pw->want_w : (int)pw->min_w;
            int nh = (pw->want_h >= pw->min_h) ? (int)pw->want_h : (int)pw->min_h;
            SetWindowPos(hwnd, NULL, cur_rc.left, cur_rc.top, nw, nh,
                         SWP_NOZORDER | SWP_FRAMECHANGED | swp_show);
        }
    } else {
        LONG style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | vis_flag;
        if (pw->no_resize) style &= ~(LONG)(WS_THICKFRAME | WS_MAXIMIZEBOX);
        if (was_zoomed) style |= WS_MAXIMIZE;
        SetWindowLongA(hwnd, GWL_STYLE, style);
        RECT wr = { 0, 0, (LONG)pw->want_w, (LONG)pw->want_h };
        AdjustWindowRectEx(&wr, (DWORD)(style & ~WS_MAXIMIZE), GetMenu(hwnd) != NULL, (DWORD)GetWindowLongA(hwnd, GWL_EXSTYLE));
        if ((style & WS_VSCROLL) != 0) wr.right += GetSystemMetrics(SM_CXVSCROLL);
        SetWindowPos(hwnd, NULL, cur_rc.left, cur_rc.top,
                     wr.right - wr.left, wr.bottom - wr.top,
                     SWP_NOZORDER | SWP_FRAMECHANGED | swp_show);
    }

    RECT crc;
    GetClientRect(hwnd, &crc);
    uint16_t cw = (crc.right > crc.left) ? (uint16_t)(crc.right - crc.left) : pw->want_w;
    uint16_t ch = (crc.bottom > crc.top) ? (uint16_t)(crc.bottom - crc.top) : pw->want_h;
    KillTimer(hwnd, TIMER_RESIZE);
    if (cw >= 80 && ch >= 60) {
        pw->want_w = cw;
        pw->want_h = ch;
        send_resize_msg(pw, cw, ch);
    }
    send_window_rect(pw, 1);
    if (!pw->wait_ready) InvalidateRect(hwnd, NULL, TRUE);
}

static void set_portal_fullscreen(portal_win_t *pw, int enable) {
    if (!pw || !pw->hwnd || pw->is_popup) return;
    HWND hwnd = pw->hwnd;
    LONG vis_flag = pw->wait_ready ? 0L : (LONG)WS_VISIBLE;
    if (enable && !pw->fullscreen) {
        pw->saved_style   = GetWindowLongA(hwnd, GWL_STYLE);
        pw->saved_exstyle = GetWindowLongA(hwnd, GWL_EXSTYLE);
        m_memset(&pw->saved_placement, 0, sizeof(pw->saved_placement));
        pw->saved_placement.length = sizeof(pw->saved_placement);
        GetWindowPlacement(hwnd, &pw->saved_placement);
        if (pw->wait_ready) {
            pw->saved_placement.showCmd = (pw->pending_show_cmd == SW_SHOWMAXIMIZED)
                                              ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
            pw->pending_show_cmd        = SW_SHOW;
        }
        pw->fullscreen = 1;

        LONG fs_style = (pw->saved_style & ~(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX |
                                             WS_MAXIMIZEBOX | WS_SYSMENU | WS_BORDER | WS_DLGFRAME |
                                             WS_MAXIMIZE | WS_VISIBLE))
                        | WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | vis_flag;
        LONG fs_ex    = pw->saved_exstyle & ~(WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE |
                                              WS_EX_CLIENTEDGE | WS_EX_STATICEDGE);
        SetWindowLongA(hwnd, GWL_STYLE, fs_style);
        SetWindowLongA(hwnd, GWL_EXSTYLE, fs_ex);

        int sw = GetSystemMetrics(SM_CXSCREEN);
        int sh = GetSystemMetrics(SM_CYSCREEN);
        if (pw->wait_ready) {
            SetWindowPos(hwnd, NULL, 0, 0, sw, sh,
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        } else {
            HWND fg = GetForegroundWindow();
            if (!fg || fg == hwnd || is_any_our_window(fg)) {
                SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, sw, sh, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
                restore_fullscreen_topmost(hwnd);
            } else {
                HWND after = !(GetWindowLongA(fg, GWL_EXSTYLE) & WS_EX_TOPMOST) ? fg : HWND_BOTTOM;
                SetWindowPos(hwnd, after, 0, 0, sw, sh,
                             SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOACTIVATE);
            }
        }

        KillTimer(hwnd, TIMER_RESIZE);
        if (sw >= 160 && sh >= 120) {
            pw->want_w = (uint16_t)sw;
            pw->want_h = (uint16_t)sh;
            send_resize_msg(pw, pw->want_w, pw->want_h);
        }
        send_win_state(pw);
        send_window_rect(pw, 1);
        if (!pw->wait_ready) InvalidateRect(hwnd, NULL, TRUE);
    } else if (!enable && pw->fullscreen) {
        pw->fullscreen = 0;
        LONG rest_style;
        if (pw->csd_mode) {
            rest_style = WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | vis_flag;
            if (!pw->no_resize) rest_style |= (WS_THICKFRAME | WS_MAXIMIZEBOX);
        } else if (pw->saved_style) {
            rest_style = (LONG)(((DWORD)pw->saved_style & ~(DWORD)WS_VISIBLE) | (DWORD)vis_flag);
        } else {
            rest_style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | vis_flag;
            if (pw->no_resize) rest_style &= ~(LONG)(WS_THICKFRAME | WS_MAXIMIZEBOX);
        }
        SetWindowLongA(hwnd, GWL_STYLE, rest_style);
        SetWindowLongA(hwnd, GWL_EXSTYLE, pw->saved_exstyle);
        if (pw->wait_ready) {
            if (pw->saved_placement.length == sizeof(WINDOWPLACEMENT)) {
                RECT nr = pw->saved_placement.rcNormalPosition;
                int rw = (int)(nr.right - nr.left);
                int rh = (int)(nr.bottom - nr.top);
                if (rw > 0 && rh > 0) {
                    SetWindowPos(hwnd, NULL, (int)nr.left, (int)nr.top, rw, rh,
                                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
                } else {
                    SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
                }
                if (pw->saved_placement.showCmd == SW_SHOWMAXIMIZED && !pw->no_resize) {
                    pw->pending_show_cmd = SW_SHOWMAXIMIZED;
                    pw->maximized = 1;
                } else {
                    pw->pending_show_cmd = pw->clickthrough ? SW_SHOWNOACTIVATE : SW_SHOW;
                    pw->maximized = 0;
                }
            } else {
                SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
                pw->pending_show_cmd = pw->clickthrough ? SW_SHOWNOACTIVATE : SW_SHOW;
                pw->maximized = 0;
            }
        } else {
            if (pw->saved_placement.length == sizeof(WINDOWPLACEMENT)) {
                SetWindowPlacement(hwnd, &pw->saved_placement);
            }
            SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        }

        RECT rc;
        GetClientRect(hwnd, &rc);
        uint16_t nw = (rc.right > rc.left) ? (uint16_t)(rc.right - rc.left) : pw->want_w;
        uint16_t nh = (rc.bottom > rc.top) ? (uint16_t)(rc.bottom - rc.top) : pw->want_h;
        KillTimer(hwnd, TIMER_RESIZE);
        if (nw >= 80 && nh >= 60) {
            pw->want_w = nw;
            pw->want_h = nh;
            send_resize_msg(pw, pw->want_w, pw->want_h);
        }
        send_win_state(pw);
        send_window_rect(pw, 1);
        if (!pw->wait_ready) InvalidateRect(hwnd, NULL, TRUE);
    }
}

/* ============================================================================
 * Multi-Window / Dialog / Overflow Popup Creation & Teardown (#48, #5)
 * ============================================================================ */
static void destroy_subwin_entry(portal_win_t *pw) {
    if (!pw || !pw->in_use || pw->win_id == 0) return;
    if (pw->hwnd && IsWindow(pw->hwnd)) {
        save_window_geometry(pw);
    }
    if (g_connected) {
        portal_win_rect_t wr;
        m_memset(&wr, 0, sizeof(wr));
        wr.visible = 0;
        send_msg_w(PMSG_WINDOW_RECT, pw->win_id, &wr, sizeof(wr));
    }
    if (pw->stage3_slot < STAGE3_MAX_SLOTS) {
        int shared = 0;
        uint16_t start = g_uniform_wins ? 1u : 0u;
        for (uint16_t i = start; i < MAX_PORTAL_WINS; i++) {
            if (i != pw->win_id && g_wins[i].in_use &&
                g_wins[i].stage3_slot == pw->stage3_slot &&
                g_wins[i].stage3_epoch == pw->stage3_epoch) {
                shared = 1;
                break;
            }
        }
        if (!shared) clear_stage3_shm_slot(pw->stage3_slot, pw->stage3_epoch);
    }
    uint16_t closed_id = pw->win_id;
    int was_popup = pw->is_popup;
    HWND h = pw->hwnd;
    RECT old_rc;
    int had_old_popup_rc = (was_popup && h && IsWindow(h) && IsWindowVisible(h) &&
                            GetWindowRect(h, &old_rc)) ? 1 : 0;
    pw->hwnd = NULL;
    pw->in_use = 0;
    pw->has_custom_rgn = 0;
    pw->wait_ready = 0;
    pw->pending_raise = 0;
    pw->stage3_epoch = 0u;
    pw->has_shm_hash = 0;
    if (h && IsWindow(h)) {
        KillTimer(h, TIMER_SHOW_READY);
        SetWindowLongA(h, GWL_USERDATA, 0);
        DestroyWindow(h);
    }
    if (had_old_popup_rc) {
        RedrawWindow(NULL, &old_rc, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }
    if (pw->stage3_brush) { DeleteObject(pw->stage3_brush); pw->stage3_brush = NULL; }
    free_stage3_tile(pw);
    if (pw->dyn_icon_small) { DestroyIcon(pw->dyn_icon_small); pw->dyn_icon_small = NULL; }
    if (pw->dyn_icon_big)   { DestroyIcon(pw->dyn_icon_big);   pw->dyn_icon_big   = NULL; }
    pw->stage3_slot = 0xFFFFu;

    if (g_uniform_wins && closed_id == g_primary_geom_win_id) {
        uint16_t next_primary = 0;
        for (uint16_t i = 1; i < MAX_PORTAL_WINS; i++) {
            if (g_wins[i].in_use && g_wins[i].hwnd &&
                !g_wins[i].is_popup && !g_wins[i].is_transient &&
                !g_wins[i].fullscreen && !g_wins[i].no_resize) {
                next_primary = i;
                break;
            }
        }
        g_primary_geom_win_id = next_primary;
    }
    refresh_all_shm_rects();
}

static void reveal_staged_window(portal_win_t *pw) {
    if (!pw || !pw->in_use || !pw->hwnd || !pw->wait_ready) return;
    HWND h = pw->hwnd;
    int show_cmd = pw->pending_show_cmd ? pw->pending_show_cmd
                                        : ((pw->is_popup || pw->clickthrough) ? SW_SHOWNOACTIVATE : SW_SHOW);
    int want_raise = pw->pending_raise;
    pw->wait_ready    = 0;
    pw->pending_raise = 0;
    KillTimer(h, TIMER_SHOW_READY);

    ShowWindow(h, show_cmd);
    if (!pw->is_popup && !pw->clickthrough) {
        SetForegroundWindow(h);
        if (want_raise) {
            BringWindowToTop(h);
            SetActiveWindow(h);
        }
        if (pw->fullscreen) {
            HWND fg = GetForegroundWindow();
            if (fg && fg != h && !is_any_our_window(fg)) {
                drop_fullscreen_topmost(h, fg);
            } else {
                restore_fullscreen_topmost(h);
            }
        }
    }
    UpdateWindow(h);

    if (!pw->is_popup) {
        RECT crc;
        if (GetClientRect(h, &crc) && crc.right > crc.left && crc.bottom > crc.top) {
            uint16_t acw = (uint16_t)(crc.right - crc.left);
            uint16_t ach = (uint16_t)(crc.bottom - crc.top);
            if (!(pw->maximized && IsZoomed(h)) && (acw != pw->want_w || ach != pw->want_h)) {
                pw->want_w = acw;
                pw->want_h = ach;
                KillTimer(h, TIMER_RESIZE);
                send_resize_msg(pw, acw, ach);
            } else {
                pw->want_w = acw;
                pw->want_h = ach;
            }
        }
    }
    send_win_state(pw);
    send_window_rect(pw, 1);
    refresh_all_shm_rects();
}

/* ============================================================================
 * Native Win32 Terminal Menu Bar & Settings (wraps host libvte-2.91 cleanly)
 * ============================================================================ */
static const char *const k_term_fonts[4] = {
    "DejaVu Sans Mono",
    "Liberation Mono",
    "Noto Mono",
    "Monospace"
};
static const uint8_t k_term_sizes[7] = { 9, 10, 11, 12, 14, 16, 18 };

static int m_strieq(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + 32);
        if (ca != cb) return 0;
    }
    return (*a == *b) ? 1 : 0;
}

static int is_term_app(void) {
    return (m_strieq(g_app_name, "term") || m_strieq(g_app_name, "portal-term")) ? 1 : 0;
}

static void sync_term_menu_checks(HMENU hm) {
    int i;
    if (!hm) return;
    CheckMenuItem(hm, IDM_TERM_SCROLLBAR,
                  MF_BYCOMMAND | (g_term_state.show_scrollbar ? MF_CHECKED : MF_UNCHECKED));
    for (i = 0; i < 7; i++) {
        UINT chk = (!g_term_state.use_custom_colors && g_term_state.scheme == (uint8_t)i)
                   ? MF_CHECKED : MF_UNCHECKED;
        CheckMenuItem(hm, (UINT)(IDM_TERM_SCH_BASE + i), MF_BYCOMMAND | chk);
    }
    for (i = 0; i < 4; i++) {
        UINT chk = m_strieq(g_term_state.font_name, k_term_fonts[i]) ? MF_CHECKED : MF_UNCHECKED;
        CheckMenuItem(hm, (UINT)(IDM_TERM_FONT_BASE + i), MF_BYCOMMAND | chk);
    }
    for (i = 0; i < 7; i++) {
        UINT chk = (g_term_state.font_size == k_term_sizes[i]) ? MF_CHECKED : MF_UNCHECKED;
        CheckMenuItem(hm, (UINT)(IDM_TERM_SIZE_BASE + i), MF_BYCOMMAND | chk);
    }
    CheckMenuItem(hm, IDM_TERM_CUR_BLOCK,
                  MF_BYCOMMAND | (g_term_state.cursor_shape == 0u ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hm, IDM_TERM_CUR_IBEAM,
                  MF_BYCOMMAND | (g_term_state.cursor_shape == 1u ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hm, IDM_TERM_CUR_UNDER,
                  MF_BYCOMMAND | (g_term_state.cursor_shape == 2u ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hm, IDM_TERM_CUR_BLINK,
                  MF_BYCOMMAND | (g_term_state.cursor_blink ? MF_CHECKED : MF_UNCHECKED));
}

static void apply_term_scroll_to_hwnd(portal_win_t *pw) {
    if (!pw || !pw->hwnd || pw->is_transient || !is_term_app() || pw->in_vscroll_drag) return;
    if ((GetWindowLongA(pw->hwnd, GWL_STYLE) & WS_VSCROLL) == 0) return;
    SCROLLINFO si;
    m_memset(&si, 0, sizeof(si));
    si.cbSize = sizeof(si);
    si.fMask  = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
    si.nMin   = g_term_scroll.min_row;
    si.nMax   = (g_term_scroll.max_row > g_term_scroll.min_row) ? g_term_scroll.max_row : g_term_scroll.min_row;
    si.nPage  = (g_term_scroll.page_rows >= 1) ? (UINT)g_term_scroll.page_rows : 1u;
    si.nPos   = g_term_scroll.cur_row;
    SetScrollInfo(pw->hwnd, SB_VERT, &si, TRUE);
}

static void sync_all_term_scrollbars(void) {
    uint16_t i;
    if (!is_term_app()) return;
    for (i = 0; i < MAX_PORTAL_WINS; i++) {
        if (g_wins[i].in_use && g_wins[i].hwnd && !g_wins[i].is_transient && !g_wins[i].is_popup) {
            int want = g_term_state.show_scrollbar ? 1 : 0;
            int has  = ((GetWindowLongA(g_wins[i].hwnd, GWL_STYLE) & WS_VSCROLL) != 0) ? 1 : 0;
            if (want != has) {
                ShowScrollBar(g_wins[i].hwnd, SB_VERT, want ? TRUE : FALSE);
            }
            if (want) apply_term_scroll_to_hwnd(&g_wins[i]);
        }
    }
}

static void sync_all_term_menus(void) {
    uint16_t i;
    for (i = 0; i < MAX_PORTAL_WINS; i++) {
        if (g_wins[i].in_use && g_wins[i].hwnd) {
            HMENU hm = GetMenu(g_wins[i].hwnd);
            if (hm) {
                sync_term_menu_checks(hm);
                DrawMenuBar(g_wins[i].hwnd);
            }
        }
    }
}

static HMENU build_term_menu(void) {
    HMENU hbar  = CreateMenu();
    HMENU hfile = CreatePopupMenu();
    HMENU hedit = CreatePopupMenu();
    HMENU hview = CreatePopupMenu();
    HMENU hset  = CreatePopupMenu();
    HMENU hsch  = CreatePopupMenu();
    HMENU hfont = CreatePopupMenu();
    HMENU hsz   = CreatePopupMenu();
    HMENU hcur  = CreatePopupMenu();
    HMENU hhelp = CreatePopupMenu();
    if (!hbar || !hfile || !hedit || !hview || !hset || !hsch || !hfont || !hsz || !hcur || !hhelp) {
        if (hbar)  DestroyMenu(hbar);
        if (hfile) DestroyMenu(hfile);
        if (hedit) DestroyMenu(hedit);
        if (hview) DestroyMenu(hview);
        if (hset)  DestroyMenu(hset);
        if (hsch)  DestroyMenu(hsch);
        if (hfont) DestroyMenu(hfont);
        if (hsz)   DestroyMenu(hsz);
        if (hcur)  DestroyMenu(hcur);
        if (hhelp) DestroyMenu(hhelp);
        return NULL;
    }

    AppendMenuA(hfile, MF_STRING, IDM_TERM_NEW_WIN, "&New Window");
    AppendMenuA(hfile, MF_SEPARATOR, 0, NULL);
    AppendMenuA(hfile, MF_STRING, IDM_TERM_EXIT,    "E&xit\tAlt+F4");

    AppendMenuA(hedit, MF_STRING, IDM_TERM_COPY,  "&Copy\tCtrl+Shift+C");
    AppendMenuA(hedit, MF_STRING, IDM_TERM_PASTE, "&Paste\tCtrl+Shift+V");
    AppendMenuA(hedit, MF_SEPARATOR, 0, NULL);
    AppendMenuA(hedit, MF_STRING, IDM_TERM_CLEAR, "Clear &Scrollback");

    AppendMenuA(hview, MF_STRING, IDM_TERM_ZOOM_IN,   "Zoom &In\tCtrl++");
    AppendMenuA(hview, MF_STRING, IDM_TERM_ZOOM_OUT,  "Zoom &Out\tCtrl+-");
    AppendMenuA(hview, MF_STRING, IDM_TERM_ZOOM_RST,  "&Reset Zoom\tCtrl+0");
    AppendMenuA(hview, MF_SEPARATOR, 0, NULL);
    AppendMenuA(hview, MF_STRING, IDM_TERM_SCROLLBAR, "Show &Scrollbar");

    AppendMenuA(hsch, MF_STRING, IDM_TERM_SCH_BASE + 0, "Windows 98 Classic (VGA)");
    AppendMenuA(hsch, MF_STRING, IDM_TERM_SCH_BASE + 1, "High Contrast White");
    AppendMenuA(hsch, MF_STRING, IDM_TERM_SCH_BASE + 2, "Green Phosphor CRT");
    AppendMenuA(hsch, MF_STRING, IDM_TERM_SCH_BASE + 3, "Amber Phosphor CRT");
    AppendMenuA(hsch, MF_STRING, IDM_TERM_SCH_BASE + 4, "Classic Blue (BIOS / DOS)");
    AppendMenuA(hsch, MF_STRING, IDM_TERM_SCH_BASE + 5, "Modern Dark");
    AppendMenuA(hsch, MF_STRING, IDM_TERM_SCH_BASE + 6, "Classic Light (Paper)");

    AppendMenuA(hfont, MF_STRING, IDM_TERM_FONT_BASE + 0, "DejaVu Sans Mono");
    AppendMenuA(hfont, MF_STRING, IDM_TERM_FONT_BASE + 1, "Liberation Mono");
    AppendMenuA(hfont, MF_STRING, IDM_TERM_FONT_BASE + 2, "Noto Mono");
    AppendMenuA(hfont, MF_STRING, IDM_TERM_FONT_BASE + 3, "Monospace (System)");

    AppendMenuA(hsz, MF_STRING, IDM_TERM_SIZE_BASE + 0, "9 pt");
    AppendMenuA(hsz, MF_STRING, IDM_TERM_SIZE_BASE + 1, "10 pt");
    AppendMenuA(hsz, MF_STRING, IDM_TERM_SIZE_BASE + 2, "11 pt");
    AppendMenuA(hsz, MF_STRING, IDM_TERM_SIZE_BASE + 3, "12 pt");
    AppendMenuA(hsz, MF_STRING, IDM_TERM_SIZE_BASE + 4, "14 pt");
    AppendMenuA(hsz, MF_STRING, IDM_TERM_SIZE_BASE + 5, "16 pt");
    AppendMenuA(hsz, MF_STRING, IDM_TERM_SIZE_BASE + 6, "18 pt");

    AppendMenuA(hcur, MF_STRING, IDM_TERM_CUR_UNDER, "Underline (DOS)");
    AppendMenuA(hcur, MF_STRING, IDM_TERM_CUR_BLOCK, "Block");
    AppendMenuA(hcur, MF_STRING, IDM_TERM_CUR_IBEAM, "Vertical Bar (I-Beam)");
    AppendMenuA(hcur, MF_SEPARATOR, 0, NULL);
    AppendMenuA(hcur, MF_STRING, IDM_TERM_CUR_BLINK, "Blinking Cursor");

    AppendMenuA(hset, MF_POPUP, (UINT_PTR)hsch,  "&Color Scheme");
    AppendMenuA(hset, MF_STRING, IDM_TERM_CUST_FG, "Custom &Text Color...");
    AppendMenuA(hset, MF_STRING, IDM_TERM_CUST_BG, "Custom &Background Color...");
    AppendMenuA(hset, MF_SEPARATOR, 0, NULL);
    AppendMenuA(hset, MF_POPUP, (UINT_PTR)hfont, "&Font Family");
    AppendMenuA(hset, MF_POPUP, (UINT_PTR)hsz,   "Font &Size");
    AppendMenuA(hset, MF_SEPARATOR, 0, NULL);
    AppendMenuA(hset, MF_POPUP, (UINT_PTR)hcur,  "C&ursor Style");

    AppendMenuA(hhelp, MF_STRING, IDM_TERM_ABOUT, "&About Linux Terminal...");

    AppendMenuA(hbar, MF_POPUP, (UINT_PTR)hfile, "&File");
    AppendMenuA(hbar, MF_POPUP, (UINT_PTR)hedit, "&Edit");
    AppendMenuA(hbar, MF_POPUP, (UINT_PTR)hview, "&View");
    AppendMenuA(hbar, MF_POPUP, (UINT_PTR)hset,  "&Settings");
    AppendMenuA(hbar, MF_POPUP, (UINT_PTR)hhelp, "&Help");

    sync_term_menu_checks(hbar);
    return hbar;
}

static void send_term_cmd(uint8_t op, uint8_t a, uint8_t b, uint32_t color, const char *text) {
    portal_term_cmd_t tc;
    if (!g_connected) return;
    m_memset(&tc, 0, sizeof(tc));
    tc.op    = op;
    tc.a     = a;
    tc.b     = b;
    tc.color = color;
    if (text && text[0]) m_strcopy(tc.text, sizeof(tc.text), text);
    send_msg(PMSG_TERM_CMD, &tc, sizeof(tc));
}

static const uint32_t k_term_scheme_fg[7] = {
    0x00C0C0C0u, 0x00FFFFFFu, 0x0033FF33u, 0x00FFB000u,
    0x00E8E8E8u, 0x00E6EDF3u, 0x00000000u
};
static const uint32_t k_term_scheme_bg[7] = {
    0x00000000u, 0x00000000u, 0x00001000u, 0x00140A00u,
    0x00000080u, 0x000D1117u, 0x00FFFFFFu
};

static void handle_term_command(HWND hwnd, WORD id) {
    portal_win_t *pw = (portal_win_t *)(uintptr_t)GetWindowLongA(hwnd, GWL_USERDATA);
    if (id == IDM_TERM_NEW_WIN) {
        char exe_path[260], cmdline[300];
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        if (GetModuleFileNameA(NULL, exe_path, sizeof(exe_path)) > 0) {
            m_strcopy(cmdline, sizeof(cmdline), "\"");
            m_strcat(cmdline, sizeof(cmdline), exe_path);
            m_strcat(cmdline, sizeof(cmdline), "\" term");
            m_memset(&si, 0, sizeof(si));
            m_memset(&pi, 0, sizeof(pi));
            si.cb = sizeof(si);
            if (CreateProcessA(NULL, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            }
        }
        return;
    }
    if (id == IDM_TERM_EXIT) {
        PostMessageA(hwnd, WM_CLOSE, 0, 0);
        return;
    }
    if (id == IDM_TERM_COPY) {
        send_term_cmd(PTERM_COPY, 0, 0, 0, NULL);
        return;
    }
    if (id == IDM_TERM_PASTE) {
        if (g_connected) push_win98_clipboard_to_linux();
        send_term_cmd(PTERM_PASTE, 0, 0, 0, NULL);
        return;
    }
    if (id == IDM_TERM_CLEAR) {
        send_term_cmd(PTERM_CLEAR, 0, 0, 0, NULL);
        return;
    }
    if (id == IDM_TERM_ZOOM_IN)  { send_term_cmd(PTERM_ZOOM_IN, 0, 0, 0, NULL); return; }
    if (id == IDM_TERM_ZOOM_OUT) { send_term_cmd(PTERM_ZOOM_OUT, 0, 0, 0, NULL); return; }
    if (id == IDM_TERM_ZOOM_RST) { send_term_cmd(PTERM_ZOOM_RESET, 0, 0, 0, NULL); return; }
    if (id == IDM_TERM_SCROLLBAR) {
        g_term_state.show_scrollbar = g_term_state.show_scrollbar ? 0u : 1u;
        sync_all_term_menus();
        sync_all_term_scrollbars();
        send_term_cmd(PTERM_SET_SCROLLBAR, g_term_state.show_scrollbar, 0, 0, NULL);
        return;
    }
    if (id >= IDM_TERM_SCH_BASE && id < IDM_TERM_SCH_BASE + 7) {
        uint8_t idx = (uint8_t)(id - IDM_TERM_SCH_BASE);
        g_term_state.scheme = idx;
        g_term_state.use_custom_colors = 0u;
        sync_all_term_menus();
        send_term_cmd(PTERM_SET_SCHEME, idx, 0, 0, NULL);
        return;
    }
    if (id == IDM_TERM_CUST_FG || id == IDM_TERM_CUST_BG) {
        CHOOSECOLORA cc;
        uint8_t sidx = (g_term_state.scheme < 7u) ? g_term_state.scheme : 0u;
        uint32_t cur_fg = g_term_state.use_custom_colors ? g_term_state.custom_fg : k_term_scheme_fg[sidx];
        uint32_t cur_bg = g_term_state.use_custom_colors ? g_term_state.custom_bg : k_term_scheme_bg[sidx];
        uint32_t cur = (id == IDM_TERM_CUST_FG) ? cur_fg : cur_bg;
        m_memset(&cc, 0, sizeof(cc));
        cc.lStructSize  = sizeof(cc);
        cc.hwndOwner    = hwnd;
        cc.rgbResult    = RGB((cur >> 16) & 0xFFu, (cur >> 8) & 0xFFu, cur & 0xFFu);
        cc.lpCustColors = g_term_custom_pal;
        cc.Flags        = CC_RGBINIT | CC_FULLOPEN;
        if (pw) {
            pw->in_menu_loop = 1;
            refresh_all_shm_rects();
        }
        BOOL ok = ChooseColorA(&cc);
        if (pw) {
            pw->in_menu_loop = 0;
            refresh_all_shm_rects();
        }
        if (ok) {
            uint32_t rgb = ((uint32_t)GetRValue(cc.rgbResult) << 16) |
                           ((uint32_t)GetGValue(cc.rgbResult) << 8)  |
                           ((uint32_t)GetBValue(cc.rgbResult));
            if (!g_term_state.use_custom_colors) {
                g_term_state.custom_fg = cur_fg;
                g_term_state.custom_bg = cur_bg;
            }
            g_term_state.use_custom_colors = 1u;
            if (id == IDM_TERM_CUST_FG) {
                g_term_state.custom_fg = rgb;
                send_term_cmd(PTERM_SET_CUSTOM_FG, 0, 0, rgb, NULL);
            } else {
                g_term_state.custom_bg = rgb;
                send_term_cmd(PTERM_SET_CUSTOM_BG, 0, 0, rgb, NULL);
            }
            sync_all_term_menus();
        }
        return;
    }
    if (id >= IDM_TERM_FONT_BASE && id < IDM_TERM_FONT_BASE + 4) {
        const char *fn = k_term_fonts[id - IDM_TERM_FONT_BASE];
        m_strcopy(g_term_state.font_name, sizeof(g_term_state.font_name), fn);
        sync_all_term_menus();
        send_term_cmd(PTERM_SET_FONT_NAME, 0, 0, 0, fn);
        return;
    }
    if (id >= IDM_TERM_SIZE_BASE && id < IDM_TERM_SIZE_BASE + 7) {
        uint8_t sz = k_term_sizes[id - IDM_TERM_SIZE_BASE];
        g_term_state.font_size = sz;
        sync_all_term_menus();
        send_term_cmd(PTERM_SET_FONT_SIZE, sz, 0, 0, NULL);
        return;
    }
    if (id == IDM_TERM_CUR_BLOCK || id == IDM_TERM_CUR_IBEAM || id == IDM_TERM_CUR_UNDER) {
        g_term_state.cursor_shape = (id == IDM_TERM_CUR_BLOCK) ? 0u : ((id == IDM_TERM_CUR_IBEAM) ? 1u : 2u);
        sync_all_term_menus();
        send_term_cmd(PTERM_SET_CURSOR, g_term_state.cursor_shape, g_term_state.cursor_blink, 0, NULL);
        return;
    }
    if (id == IDM_TERM_CUR_BLINK) {
        g_term_state.cursor_blink = g_term_state.cursor_blink ? 0u : 1u;
        sync_all_term_menus();
        send_term_cmd(PTERM_SET_CURSOR, g_term_state.cursor_shape, g_term_state.cursor_blink, 0, NULL);
        return;
    }
    if (id == IDM_TERM_ABOUT) {
        if (pw) {
            pw->in_menu_loop = 1;
            refresh_all_shm_rects();
        }
        MessageBoxA(
            hwnd,
            "98-Forever Linux Host Terminal\r\n\r\n"
            "Native Windows 98 SE Win32 chrome, menu bar & scrollbar\r\n"
            "wrapping Debian 13 libvte-2.91 (UTF-8 / 256-color / TrueColor).\r\n\r\n"
            "Shortcuts:\r\n"
            "  Ctrl+Shift+C / V  - Copy / Paste\r\n"
            "  Ctrl++ / - / 0    - Zoom In / Out / Reset\r\n"
            "  Right-Click       - Copy / Paste / Clear (Shift+Right-Click in TUIs)\r\n"
            "  Settings menu     - Live Font, Color Scheme & Cursor",
            "About Linux Terminal",
            MB_OK | MB_ICONINFORMATION
        );
        if (pw) {
            pw->in_menu_loop = 0;
            refresh_all_shm_rects();
        }
        return;
    }
}

static void handle_term_vscroll(HWND hwnd, portal_win_t *pw, WPARAM wp) {
    if (!pw || !is_term_app()) return;
    SCROLLINFO si;
    m_memset(&si, 0, sizeof(si));
    si.cbSize = sizeof(si);
    si.fMask  = SIF_ALL;
    if (!GetScrollInfo(hwnd, SB_VERT, &si)) return;

    int page    = (si.nPage >= 1u) ? (int)si.nPage : 1;
    int max_pos = si.nMax - (page - 1);
    if (max_pos < si.nMin) max_pos = si.nMin;
    int npos = si.nPos;
    WORD code = LOWORD(wp);

    switch (code) {
    case SB_LINEUP:        npos -= 1; break;
    case SB_LINEDOWN:      npos += 1; break;
    case SB_PAGEUP:        npos -= (page > 1 ? page - 1 : 1); break;
    case SB_PAGEDOWN:      npos += (page > 1 ? page - 1 : 1); break;
    case SB_TOP:           npos = si.nMin; break;
    case SB_BOTTOM:        npos = max_pos; break;
    case SB_THUMBTRACK:    pw->in_vscroll_drag = 1; npos = si.nTrackPos; break;
    case SB_THUMBPOSITION: pw->in_vscroll_drag = 0; npos = si.nTrackPos; break;
    case SB_ENDSCROLL:
        pw->in_vscroll_drag = 0;
        apply_term_scroll_to_hwnd(pw);
        return;
    default:
        return;
    }

    if (npos < si.nMin) npos = si.nMin;
    if (npos > max_pos) npos = max_pos;

    si.fMask = SIF_POS;
    si.nPos  = npos;
    SetScrollInfo(hwnd, SB_VERT, &si, TRUE);
    g_term_scroll.cur_row = (int32_t)npos;

    if (npos != g_last_term_scroll_sent || code == SB_THUMBPOSITION) {
        g_last_term_scroll_sent = (int32_t)npos;
        send_term_cmd(PTERM_SET_SCROLL, 0, 0, (uint32_t)(int32_t)npos, NULL);
    }
}

static void show_term_context_menu(int has_sel, int has_xy, int16_t cx, int16_t cy) {
    portal_win_t *tw = NULL;
    HWND fg = GetForegroundWindow();
    uint16_t start = g_uniform_wins ? 1u : 0u;
    for (uint16_t i = start; i < MAX_PORTAL_WINS; i++) {
        if (g_wins[i].in_use && g_wins[i].hwnd && !g_wins[i].is_transient && !g_wins[i].is_popup) {
            if (g_wins[i].hwnd == fg) { tw = &g_wins[i]; break; }
            if (!tw && IsWindowVisible(g_wins[i].hwnd)) tw = &g_wins[i];
        }
    }
    if (!tw || !tw->hwnd) return;

    HMENU hpop = CreatePopupMenu();
    if (!hpop) return;
    AppendMenuA(hpop, MF_STRING | (has_sel ? 0u : MF_GRAYED), IDM_TERM_COPY, "&Copy\tCtrl+Shift+C");
    AppendMenuA(hpop, MF_STRING, IDM_TERM_PASTE, "&Paste\tCtrl+Shift+V");
    AppendMenuA(hpop, MF_SEPARATOR, 0, NULL);
    AppendMenuA(hpop, MF_STRING, IDM_TERM_CLEAR, "Clear &Scrollback");
    AppendMenuA(hpop, MF_SEPARATOR, 0, NULL);
    AppendMenuA(hpop, MF_STRING, IDM_TERM_NEW_WIN, "&New Window");

    POINT pt;
    if (has_xy) {
        pt.x = (LONG)cx;
        pt.y = (LONG)cy;
        ClientToScreen(tw->hwnd, &pt);
        SetCursorPos(pt.x, pt.y);
    } else {
        GetCursorPos(&pt);
    }
    SetForegroundWindow(tw->hwnd);
    tw->in_menu_loop = 1;
    refresh_all_shm_rects();
    TrackPopupMenu(hpop, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, pt.x, pt.y, 0, tw->hwnd, NULL);
    DestroyMenu(hpop);
    tw->in_menu_loop = 0;
    refresh_all_shm_rects();
}

static void handle_subwin_open(const portal_subwin_open_t *sw) {
    if (!sw || sw->win_id == 0 || sw->win_id >= MAX_PORTAL_WINS) return;
    portal_win_t *pw = &g_wins[sw->win_id];
    if (pw->in_use) destroy_subwin_entry(pw);

    m_memset(pw, 0, sizeof(*pw));
    pw->in_use          = 1;
    pw->win_id          = sw->win_id;
    pw->parent_win_id   = sw->parent_win_id;
    pw->is_popup        = (sw->flags & PSUBWIN_POPUP) ? 1 : 0;
    pw->is_transient    = (sw->flags & PSUBWIN_TRANSIENT) ? 1 : 0;
    pw->csd_mode        = (sw->flags & PSUBWIN_CSD) ? 1 : 0;
    pw->fullscreen      = (!pw->is_popup && (sw->flags & PSUBWIN_FULLSCREEN)) ? 1 : 0;
    pw->no_resize       = (sw->flags & PSUBWIN_NO_RESIZE) ? 1 : 0;
    pw->clickthrough    = (sw->flags & PSUBWIN_CLICKTHROUGH) ? 1 : 0;
    pw->self_moveresize = (sw->flags & PSUBWIN_SELF_MOVERESIZE) ? 1 : 0;
    pw->maximized       = (!pw->is_popup && !pw->fullscreen && !pw->no_resize &&
                           (sw->flags & PSUBWIN_MAXIMIZED)) ? 1 : 0;
    pw->stage3_slot     = sw->slot;
    pw->stage3_epoch    = sw->epoch;
    pw->stage3_key      = sw->key_rgb ? sw->key_rgb
                                      : (sw->slot < STAGE3_MAX_SLOTS
                                         ? PORTAL_STAGE3_KEY_RGB(sw->slot)
                                         : 0x00010203u);
    pw->has_shm_hash    = 0;
    pw->want_w          = sw->w ? sw->w : 320;
    pw->want_h          = sw->h ? sw->h : 240;
    if (sw->min_w > 0 || sw->min_h > 0) {
        pw->min_w            = sw->min_w;
        pw->min_h            = sw->min_h;
        pw->size_hints_flags = PSH_MIN_SIZE;
    } else {
        pw->min_w            = pw->is_popup ? 0 : 120;
        pw->min_h            = pw->is_popup ? 0 : 80;
        pw->size_hints_flags = 0;
    }
    if (pw->no_resize && !pw->is_popup && !pw->fullscreen) {
        pw->min_w             = pw->want_w;
        pw->min_h             = pw->want_h;
        pw->max_w             = pw->want_w;
        pw->max_h             = pw->want_h;
        pw->size_hints_flags |= (PSH_MIN_SIZE | PSH_MAX_SIZE);
    }
    pw->last_rx         = -32768;
    pw->last_ry         = -32768;
    pw->last_rvis       = 255;
    pw->last_win_state  = 0xFFu;
    pw->win_focused     = -1;
    pw->last_mx         = -1;
    pw->last_my         = -1;
    ensure_stage3_brush(pw);

    if (sw->title[0]) {
        m_strcopy(pw->title, sizeof(pw->title), sw->title);
        if (!pw->is_popup) {
            m_strcat(pw->title, sizeof(pw->title), " [Stage-3 GPU Portal]");
        }
    } else {
        m_strcopy(pw->title, sizeof(pw->title), "Linux Window [Stage-3 GPU Portal]");
    }

    HWND hparent = NULL;
    if (pw->is_transient || pw->is_popup) {
        portal_win_t *par = find_win(pw->parent_win_id);
        if (par && par->hwnd) hparent = par->hwnd;
        else if (!g_uniform_wins) hparent = g_hwnd;
    }

    RECT wa;
    if (!SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0)) {
        wa.left = 0; wa.top = 0;
        wa.right  = GetSystemMetrics(SM_CXSCREEN);
        wa.bottom = GetSystemMetrics(SM_CYSCREEN);
    }

    DWORD exstyle = 0, style = 0;
    int wx = (int)sw->x, wy = (int)sw->y;
    int ww = (int)pw->want_w, wh = (int)pw->want_h;
    int used_saved_xy = 0;

    /* Apply persisted geometry cleanly to first non-popup, non-transient, non-fullscreen,
     * resizable top-level window in uniform mode (NEVER clamp PSUBWIN_FULLSCREEN!). */
    if (g_uniform_wins && !pw->is_popup && !pw->is_transient && !pw->fullscreen &&
        !pw->no_resize && g_primary_geom_win_id == 0) {
        g_primary_geom_win_id = pw->win_id;
        if (g_test_secs == 0 && has_saved_geometry()) {
            int sx = 40, sy = 24, smax = 0;
            uint16_t sv_w = pw->want_w, sv_h = pw->want_h;
            load_saved_geometry(&sx, &sy, &sv_w, &sv_h, &smax);
            if (pw->min_w > 0 && sv_w < pw->min_w) sv_w = pw->min_w;
            if (pw->min_h > 0 && sv_h < pw->min_h) sv_h = pw->min_h;
            wx = sx; wy = sy;
            pw->want_w = sv_w; pw->want_h = sv_h;
            ww = (int)sv_w; wh = (int)sv_h;
            if (smax) pw->maximized = 1;
            used_saved_xy = 1;
        } else if (g_test_secs == 0) {
            g_geom_loaded = 1;
        }
    }

    /* When opening maximized without a saved INI normal rect, seed a reasonable normal
     * size before ShowWindow(SW_SHOWMAXIMIZED) so drag-unmaximize shrinks cleanly! */
    if (pw->maximized && !used_saved_xy) {
        int wa_w = (int)(wa.right - wa.left);
        int wa_h = (int)(wa.bottom - wa.top);
        if (wa_w < 320) wa_w = 800;
        if (wa_h < 240) wa_h = 600;
        if (ww >= wa_w - 32 || wh >= wa_h - 48) {
            ww = (int)g_init_w;
            wh = (int)g_init_h;
            if (pw->min_w > 0 && ww < (int)pw->min_w) ww = (int)pw->min_w;
            if (pw->min_h > 0 && wh < (int)pw->min_h) wh = (int)pw->min_h;
            if (ww > wa_w - 40) ww = wa_w - 40;
            if (wh > wa_h - 56) wh = wa_h - 56;
            if (ww < 240) ww = 240;
            if (wh < 180) wh = 180;
            wx = (int)wa.left + (wa_w - ww) / 2;
            wy = (int)wa.top  + (wa_h - wh) / 2;
            if (wx < (int)wa.left) wx = (int)wa.left;
            if (wy < (int)wa.top)  wy = (int)wa.top;
            used_saved_xy = 1;
        }
    }

    HMENU hmenu = NULL;
    if (pw->fullscreen) {
        int scr_w = GetSystemMetrics(SM_CXSCREEN);
        int scr_h = GetSystemMetrics(SM_CYSCREEN);
        if (scr_w < 320) scr_w = 800;
        if (scr_h < 240) scr_h = 600;

        /* Pre-populate saved windowed state so exiting fullscreen later restores cleanly */
        LONG norm_st = pw->csd_mode
            ? (LONG)(WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN | WS_CLIPSIBLINGS |
                     (pw->no_resize ? 0u : (WS_THICKFRAME | WS_MAXIMIZEBOX)))
            : (LONG)((WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_CLIPSIBLINGS) &
                     ~(pw->no_resize ? (WS_THICKFRAME | WS_MAXIMIZEBOX) : 0u));
        pw->saved_style   = norm_st;
        pw->saved_exstyle = pw->clickthrough ? WS_EX_TRANSPARENT : 0;
        m_memset(&pw->saved_placement, 0, sizeof(pw->saved_placement));
        pw->saved_placement.length  = sizeof(pw->saved_placement);
        pw->saved_placement.showCmd = SW_SHOWNORMAL;
        int rw = (sw->w >= 240 && (int)sw->w < scr_w) ? (int)sw->w : (int)g_init_w;
        int rh = (sw->h >= 180 && (int)sw->h < scr_h) ? (int)sw->h : (int)g_init_h;
        if (rw > wa.right - wa.left) rw = wa.right - wa.left;
        if (rh > wa.bottom - wa.top) rh = wa.bottom - wa.top;
        int rx = wa.left + ((wa.right - wa.left) - rw) / 2;
        int ry = wa.top  + ((wa.bottom - wa.top) - rh) / 2;
        if (rx < wa.left) rx = wa.left;
        if (ry < wa.top)  ry = wa.top;
        pw->saved_placement.rcNormalPosition.left   = rx;
        pw->saved_placement.rcNormalPosition.top    = ry;
        pw->saved_placement.rcNormalPosition.right  = rx + rw;
        pw->saved_placement.rcNormalPosition.bottom = ry + rh;

        style   = WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
        exstyle = WS_EX_TOPMOST;
        if (pw->clickthrough) exstyle |= WS_EX_TRANSPARENT;
        wx = 0; wy = 0;
        ww = scr_w; wh = scr_h;
        pw->want_w = (uint16_t)scr_w;
        pw->want_h = (uint16_t)scr_h;
    } else if (pw->is_popup) {
        int owner_topmost = (hparent == NULL) ||
                            ((GetWindowLongA(hparent, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);
        exstyle = WS_EX_TOOLWINDOW | (owner_topmost ? WS_EX_TOPMOST : 0u);
        if (pw->clickthrough) exstyle |= WS_EX_TRANSPARENT;
        style   = WS_POPUP | WS_CLIPSIBLINGS;
    } else if (pw->csd_mode) {
        style = WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
        if (!pw->no_resize) style |= (WS_THICKFRAME | WS_MAXIMIZEBOX);
        if (pw->clickthrough) exstyle |= WS_EX_TRANSPARENT;
        if (!used_saved_xy) {
            if (wy < wa.top)  wy = wa.top;
            if (wx < wa.left) wx = wa.left;
        }
    } else {
        style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
        if (pw->no_resize) style &= ~(DWORD)(WS_THICKFRAME | WS_MAXIMIZEBOX);
        if (pw->clickthrough) exstyle |= WS_EX_TRANSPARENT;
        if (!pw->is_transient && is_term_app()) {
            hmenu = build_term_menu();
            if (g_term_state.show_scrollbar) style |= WS_VSCROLL;
        }
        RECT adj = { 0, 0, ww, wh };
        AdjustWindowRectEx(&adj, style, hmenu != NULL, exstyle);
        if (style & WS_VSCROLL) adj.right += GetSystemMetrics(SM_CXVSCROLL);
        if (!used_saved_xy) {
            wx += adj.left;
            wy += adj.top;
            if (wy < wa.top)  wy = wa.top;
            if (wx < wa.left) wx = wa.left;
        }
        ww = adj.right - adj.left;
        wh = adj.bottom - adj.top;
    }

    HWND h = CreateWindowExA(
        exstyle,
        PORTAL_WND_CLASS,
        pw->title,
        style,
        wx, wy, ww, wh,
        hparent, hmenu, g_hinst, (LPVOID)pw
    );
    if (!h) {
        if (hmenu) DestroyMenu(hmenu);
        destroy_subwin_entry(pw);
        return;
    }
    pw->hwnd = h;
    SetWindowLongA(h, GWL_USERDATA, (LONG)(uintptr_t)pw);
    if ((style & WS_VSCROLL) && is_term_app()) {
        apply_term_scroll_to_hwnd(pw);
    }

    int show_cmd = (pw->is_popup || pw->clickthrough)
                       ? SW_SHOWNOACTIVATE
                       : (pw->maximized ? SW_SHOWMAXIMIZED : SW_SHOW);

    if ((sw->flags & PSUBWIN_WAIT_READY) && pw->stage3_slot < STAGE3_MAX_SLOTS) {
        /* Staged Open: keep HWND hidden and IVSHMEM visible=0 until PMSG_SLOT_READY
         * arrives (first real GPU/SHM buffer committed) or 250 ms fallback fires. */
        pw->pending_show_cmd = show_cmd;
        pw->wait_ready       = 1;
        if (!pw->is_popup && !pw->maximized) {
            RECT crc;
            if (GetClientRect(h, &crc) && crc.right > crc.left && crc.bottom > crc.top) {
                uint16_t acw = (uint16_t)(crc.right - crc.left);
                uint16_t ach = (uint16_t)(crc.bottom - crc.top);
                pw->want_w = acw;
                pw->want_h = ach;
                if (acw != sw->w || ach != sw->h) {
                    KillTimer(h, TIMER_RESIZE);
                    send_resize_msg(pw, acw, ach);
                }
            }
        }
        SetTimer(h, TIMER_SHOW_READY, 250u, NULL);
        refresh_all_shm_rects();
        return;
    }

    ShowWindow(h, show_cmd);
    if (!pw->is_popup && !pw->clickthrough) {
        SetForegroundWindow(h);
        if (pw->fullscreen) {
            HWND fg = GetForegroundWindow();
            if (fg && fg != h && !is_any_our_window(fg)) {
                drop_fullscreen_topmost(h, fg);
            } else {
                restore_fullscreen_topmost(h);
            }
        }
    }
    UpdateWindow(h);

    if (!pw->is_popup) {
        RECT crc;
        if (GetClientRect(h, &crc) && crc.right > crc.left && crc.bottom > crc.top) {
            uint16_t acw = (uint16_t)(crc.right - crc.left);
            uint16_t ach = (uint16_t)(crc.bottom - crc.top);
            pw->want_w = acw;
            pw->want_h = ach;
            if (!(pw->maximized && IsZoomed(h)) && (acw != sw->w || ach != sw->h)) {
                KillTimer(h, TIMER_RESIZE);
                send_resize_msg(pw, acw, ach);
            }
        }
    }
    send_win_state(pw);
    send_window_rect(pw, 1);
    if (!pw->is_popup) InvalidateRect(h, NULL, TRUE);
}

/* ============================================================================
 * Cross-OS Drag-and-Drop: Compact Zero-CRT Win98 OLE CF_HDROP DoDragDrop (#25)
 * ============================================================================ */
static int guid_eq(REFIID a, const GUID *b) {
    const uint8_t *pa = (const uint8_t *)a, *pb = (const uint8_t *)b;
    for (int i = 0; i < 16; i++) if (pa[i] != pb[i]) return 0;
    return 1;
}

static const GUID k_iid_unknown = {0x00000000,0x0000,0x0000,{0xC0,0x00,0x00,0x00,0x00,0x00,0x00,0x46}};
static const GUID k_iid_dataobj = {0x0000010E,0x0000,0x0000,{0xC0,0x00,0x00,0x00,0x00,0x00,0x00,0x46}};
static const GUID k_iid_dropsrc = {0x00000121,0x0000,0x0000,{0xC0,0x00,0x00,0x00,0x00,0x00,0x00,0x46}};
static const GUID k_iid_enumfmt = {0x00000103,0x0000,0x0000,{0xC0,0x00,0x00,0x00,0x00,0x00,0x00,0x46}};

typedef struct {
    IEnumFORMATETCVtbl *lpVtbl;
    LONG ref;
    ULONG idx;
} my_enum_fmt_t;

static HRESULT STDMETHODCALLTYPE ef_qi(IEnumFORMATETC *This, REFIID riid, void **ppv) {
    if (guid_eq(riid, &k_iid_unknown) || guid_eq(riid, &k_iid_enumfmt)) {
        *ppv = This; This->lpVtbl->AddRef(This); return S_OK;
    }
    *ppv = NULL; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE ef_addref(IEnumFORMATETC *This) {
    return (ULONG)InterlockedIncrement(&((my_enum_fmt_t *)This)->ref);
}
static ULONG STDMETHODCALLTYPE ef_release(IEnumFORMATETC *This) {
    LONG r = InterlockedDecrement(&((my_enum_fmt_t *)This)->ref);
    if (r == 0) HeapFree(GetProcessHeap(), 0, This);
    return (ULONG)r;
}
static HRESULT STDMETHODCALLTYPE ef_next(IEnumFORMATETC *This, ULONG celt, FORMATETC *rgelt, ULONG *pcelt) {
    my_enum_fmt_t *e = (my_enum_fmt_t *)This;
    if (pcelt) *pcelt = 0;
    if (celt == 0 || e->idx > 0) return S_FALSE;
    m_memset(rgelt, 0, sizeof(*rgelt));
    rgelt[0].cfFormat = CF_HDROP;
    rgelt[0].dwAspect = DVASPECT_CONTENT;
    rgelt[0].lindex   = -1;
    rgelt[0].tymed    = TYMED_HGLOBAL;
    e->idx = 1;
    if (pcelt) *pcelt = 1;
    return (celt == 1) ? S_OK : S_FALSE;
}
static HRESULT STDMETHODCALLTYPE ef_skip(IEnumFORMATETC *This, ULONG celt) {
    my_enum_fmt_t *e = (my_enum_fmt_t *)This;
    e->idx += celt;
    return (e->idx <= 1) ? S_OK : S_FALSE;
}
static HRESULT STDMETHODCALLTYPE ef_reset(IEnumFORMATETC *This) {
    ((my_enum_fmt_t *)This)->idx = 0; return S_OK;
}
static HRESULT STDMETHODCALLTYPE ef_clone(IEnumFORMATETC *This, IEnumFORMATETC **pp) {
    (void)This; *pp = NULL; return E_NOTIMPL;
}
static IEnumFORMATETCVtbl g_ef_vtbl = { ef_qi, ef_addref, ef_release, ef_next, ef_skip, ef_reset, ef_clone };

typedef struct {
    IDataObjectVtbl *lpVtbl;
    LONG   ref;
    uint8_t *hdrop_bytes;
    size_t   hdrop_len;
} my_data_obj_t;

static HRESULT STDMETHODCALLTYPE do_qi(IDataObject *This, REFIID riid, void **ppv) {
    if (guid_eq(riid, &k_iid_unknown) || guid_eq(riid, &k_iid_dataobj)) {
        *ppv = This; This->lpVtbl->AddRef(This); return S_OK;
    }
    *ppv = NULL; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE do_addref(IDataObject *This) {
    return (ULONG)InterlockedIncrement(&((my_data_obj_t *)This)->ref);
}
static ULONG STDMETHODCALLTYPE do_release(IDataObject *This) {
    my_data_obj_t *d = (my_data_obj_t *)This;
    LONG r = InterlockedDecrement(&d->ref);
    if (r == 0) {
        if (d->hdrop_bytes) HeapFree(GetProcessHeap(), 0, d->hdrop_bytes);
        HeapFree(GetProcessHeap(), 0, d);
    }
    return (ULONG)r;
}
static HRESULT STDMETHODCALLTYPE do_getdata(IDataObject *This, FORMATETC *fmt, STGMEDIUM *med) {
    my_data_obj_t *d = (my_data_obj_t *)This;
    if (!fmt || !med || fmt->cfFormat != CF_HDROP || !(fmt->tymed & TYMED_HGLOBAL))
        return DV_E_FORMATETC;
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, d->hdrop_len);
    if (!hg) return E_OUTOFMEMORY;
    void *p = GlobalLock(hg);
    if (p) { m_memcpy(p, d->hdrop_bytes, d->hdrop_len); GlobalUnlock(hg); }
    med->tymed = TYMED_HGLOBAL;
    med->hGlobal = hg;
    med->pUnkForRelease = NULL;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE do_getdatahere(IDataObject *T, FORMATETC *f, STGMEDIUM *m) { (void)T;(void)f;(void)m; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE do_queryget(IDataObject *T, FORMATETC *f) {
    (void)T;
    return (f && f->cfFormat == CF_HDROP && (f->tymed & TYMED_HGLOBAL)) ? S_OK : DV_E_FORMATETC;
}
static HRESULT STDMETHODCALLTYPE do_getcanon(IDataObject *T, FORMATETC *a, FORMATETC *b) {
    (void)T;(void)a; if (b) b->ptd = NULL; return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE do_setdata(IDataObject *T, FORMATETC *f, STGMEDIUM *m, BOOL r) { (void)T;(void)f;(void)m;(void)r; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE do_enumfmt(IDataObject *T, DWORD dir, IEnumFORMATETC **pp) {
    (void)T;
    if (dir != DATADIR_GET) { *pp = NULL; return E_NOTIMPL; }
    my_enum_fmt_t *e = (my_enum_fmt_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*e));
    if (!e) return E_OUTOFMEMORY;
    e->lpVtbl = &g_ef_vtbl; e->ref = 1; e->idx = 0;
    *pp = (IEnumFORMATETC *)e;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE do_dadvise(IDataObject *T, FORMATETC *f, DWORD a, IAdviseSink *s, DWORD *c) { (void)T;(void)f;(void)a;(void)s;(void)c; return OLE_E_ADVISENOTSUPPORTED; }
static HRESULT STDMETHODCALLTYPE do_dunadvise(IDataObject *T, DWORD c) { (void)T;(void)c; return OLE_E_ADVISENOTSUPPORTED; }
static HRESULT STDMETHODCALLTYPE do_enumadv(IDataObject *T, IEnumSTATDATA **p) { (void)T; if (p) *p = NULL; return OLE_E_ADVISENOTSUPPORTED; }
static IDataObjectVtbl g_do_vtbl = {
    do_qi, do_addref, do_release, do_getdata, do_getdatahere, do_queryget,
    do_getcanon, do_setdata, do_enumfmt, do_dadvise, do_dunadvise, do_enumadv
};

typedef struct {
    IDropSourceVtbl *lpVtbl;
    LONG ref;
} my_drop_src_t;

static HRESULT STDMETHODCALLTYPE ds_qi(IDropSource *This, REFIID riid, void **ppv) {
    if (guid_eq(riid, &k_iid_unknown) || guid_eq(riid, &k_iid_dropsrc)) {
        *ppv = This; This->lpVtbl->AddRef(This); return S_OK;
    }
    *ppv = NULL; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE ds_addref(IDropSource *This) {
    return (ULONG)InterlockedIncrement(&((my_drop_src_t *)This)->ref);
}
static ULONG STDMETHODCALLTYPE ds_release(IDropSource *This) {
    LONG r = InterlockedDecrement(&((my_drop_src_t *)This)->ref);
    if (r == 0) HeapFree(GetProcessHeap(), 0, This);
    return (ULONG)r;
}
static HRESULT STDMETHODCALLTYPE ds_querycont(IDropSource *T, BOOL esc, DWORD grfKeyState) {
    (void)T;
    if (esc) return DRAGDROP_S_CANCEL;
    if (!(grfKeyState & MK_LBUTTON)) return DRAGDROP_S_DROP;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE ds_givefb(IDropSource *T, DWORD eff) {
    (void)T; (void)eff; return DRAGDROP_S_USEDEFAULTCURSORS;
}
static IDropSourceVtbl g_ds_vtbl = { ds_qi, ds_addref, ds_release, ds_querycont, ds_givefb };

static void run_win98_ole_drag(const uint8_t *payload, size_t len) {
    if (len <= sizeof(portal_dnd_start_t)) return;
    const uint8_t *paths = payload + sizeof(portal_dnd_start_t);
    size_t plen = len - sizeof(portal_dnd_start_t);
    size_t total = sizeof(DROPFILES) + plen + 2u;
    my_data_obj_t *dobj = (my_data_obj_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*dobj));
    my_drop_src_t *dsrc = (my_drop_src_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*dsrc));
    if (!dobj || !dsrc) {
        if (dobj) HeapFree(GetProcessHeap(), 0, dobj);
        if (dsrc) HeapFree(GetProcessHeap(), 0, dsrc);
        return;
    }
    dobj->hdrop_bytes = (uint8_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, total);
    if (!dobj->hdrop_bytes) {
        HeapFree(GetProcessHeap(), 0, dobj);
        HeapFree(GetProcessHeap(), 0, dsrc);
        return;
    }
    DROPFILES *df = (DROPFILES *)dobj->hdrop_bytes;
    df->pFiles = sizeof(DROPFILES);
    df->fWide  = FALSE;
    m_memcpy(dobj->hdrop_bytes + sizeof(DROPFILES), paths, plen);
    dobj->hdrop_len = total;
    dobj->lpVtbl = &g_do_vtbl; dobj->ref = 1;
    dsrc->lpVtbl = &g_ds_vtbl; dsrc->ref = 1;

    DWORD eff = 0;
    g_in_ole_drag = 1;
    refresh_all_shm_rects();
    DoDragDrop((IDataObject *)dobj, (IDropSource *)dsrc, DROPEFFECT_COPY | DROPEFFECT_LINK, &eff);
    g_in_ole_drag = 0;
    refresh_all_shm_rects();
    dobj->lpVtbl->Release((IDataObject *)dobj);
    dsrc->lpVtbl->Release((IDropSource *)dsrc);
}

/* ============================================================================
 * Win32 Window Procedure (Handles Primary Window + All Sub-Windows/Popups)
 * ============================================================================ */
static LRESULT CALLBACK portal_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        CREATESTRUCTA *cs = (CREATESTRUCTA *)lp;
        if (cs && cs->lpCreateParams) {
            portal_win_t *cpw = (portal_win_t *)cs->lpCreateParams;
            cpw->hwnd = hwnd;
            SetWindowLongA(hwnd, GWL_USERDATA, (LONG)(uintptr_t)cpw);
        }
        return DefWindowProcA(hwnd, msg, wp, lp);
    }

    portal_win_t *pw = win_from_hwnd(hwnd);
    if (!pw) return DefWindowProcA(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_CREATE:
        if (!pw->is_popup) {
            DragAcceptFiles(hwnd, TRUE);
        }
        if (pw->win_id == 0) {
            g_next_cb_viewer = SetClipboardViewer(hwnd);
            if (g_test_secs > 0) {
                SetTimer(hwnd, TIMER_AUTOTEST, (UINT)(g_test_secs * 1000), NULL);
            }
        }
        return 0;

    case WM_DROPFILES: {
        HDROP hDrop = (HDROP)wp;
        POINT pt = { 0, 0 };
        DragQueryPoint(hDrop, &pt);
        UINT cnt = DragQueryFileA(hDrop, 0xFFFFFFFFu, NULL, 0);
        if (cnt > 0 && g_connected) {
            UINT max_cnt = (cnt > 4096u) ? 4096u : cnt;
            size_t total = sizeof(portal_dnd_drop_t);
            for (UINT i = 0; i < max_cnt; i++) {
                UINT fl = DragQueryFileA(hDrop, i, NULL, 0);
                if (fl > 0 && fl <= 32768u) {
                    total += (size_t)fl + 1u;
                    if (total > PORTAL_MAX_MSG_LEN) break;
                }
            }
            if (total > sizeof(portal_dnd_drop_t) && total <= PORTAL_MAX_MSG_LEN) {
                uint8_t *pkt = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, total);
                if (pkt) {
                    portal_dnd_drop_t *dh = (portal_dnd_drop_t *)pkt;
                    size_t po = sizeof(*dh);
                    uint16_t added = 0;
                    for (UINT i = 0; i < max_cnt; i++) {
                        UINT fl = DragQueryFileA(hDrop, i, NULL, 0);
                        if (fl > 0 && fl <= 32768u && po + (size_t)fl + 1u <= total) {
                            UINT got = DragQueryFileA(hDrop, i, (LPSTR)(pkt + po), fl + 1u);
                            if (got > 0) {
                                po += (size_t)got + 1u;
                                added++;
                            }
                        }
                    }
                    if (added > 0) {
                        dh->x     = (int16_t)pt.x;
                        dh->y     = (int16_t)pt.y;
                        dh->count = added;
                        dh->pad   = 0;
                        send_msg_w(PMSG_DND_DROP, pw->win_id, pkt, (uint32_t)po);
                    }
                    HeapFree(GetProcessHeap(), 0, pkt);
                }
            }
        }
        DragFinish(hDrop);
        return 0;
    }

    case WM_MOUSEACTIVATE:
        if (pw->is_popup || pw->clickthrough) {
            return MA_NOACTIVATE;
        }
        return DefWindowProcA(hwnd, msg, wp, lp);

    case WM_CHANGECBCHAIN:
        if (pw->win_id == 0) {
            if ((HWND)wp == g_next_cb_viewer) {
                g_next_cb_viewer = (HWND)lp;
            } else if (g_next_cb_viewer) {
                SendMessageA(g_next_cb_viewer, msg, wp, lp);
            }
        }
        return 0;

    case WM_DRAWCLIPBOARD:
        if (pw->win_id == 0) {
            if (!g_setting_clip) {
                if (g_connected) push_win98_clipboard_to_linux();
                else g_cb_dirty = 1;
            }
            if (g_next_cb_viewer) {
                SendMessageA(g_next_cb_viewer, msg, wp, lp);
            }
        }
        return 0;

    case WM_APP_FRAME: {
        uint16_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        int valid = 0;
        EnterCriticalSection(&g_fb_cs);
        if (g_dirty_valid && ((g_frame_is_shm && g_shm_pixels) || (!g_frame_is_shm && g_memdc && g_dib))) {
            x0 = g_dirty_x0; y0 = g_dirty_y0;
            x1 = g_dirty_x1; y1 = g_dirty_y1;
            g_dirty_valid = 0;
            valid = 1;
        }
        if (valid && x1 > x0 && y1 > y0) {
            HDC hdc = GetDC(hwnd);
            if (hdc) {
                if (g_frame_is_shm && g_shm_pixels) {
                    blit_shm_rect_locked(hdc, x0, y0, x1 - x0, y1 - y0);
                } else if (g_memdc && g_dib) {
                    BitBlt(hdc, x0, y0, x1 - x0, y1 - y0, g_memdc, x0, y0, SRCCOPY);
                }
                ReleaseDC(hwnd, hdc);
            }
        }
        LeaveCriticalSection(&g_fb_cs);

        portal_ack_t ack;
        ack.seq = (uint32_t)wp;
        send_msg(PMSG_FRAME_ACK, &ack, sizeof(ack));
        return 0;
    }

    case WM_APP_TITLE: {
        char *t = (char *)lp;
        portal_win_t *tw = find_win((uint16_t)wp);
        if (t) {
            if (tw && tw->hwnd && !tw->is_popup) {
                m_strcopy(tw->title, sizeof(tw->title), t);
                SetWindowTextA(tw->hwnd, tw->title);
            }
            HeapFree(GetProcessHeap(), 0, t);
        }
        return 0;
    }

    case WM_APP_STATUS:
        if (!g_uniform_wins && !g_has_frame && g_hwnd) {
            if (wp != 0 && !IsWindowVisible(g_hwnd)) {
                ShowWindow(g_hwnd, SW_SHOW);
                UpdateWindow(g_hwnd);
            }
            if (IsWindowVisible(g_hwnd)) InvalidateRect(g_hwnd, NULL, TRUE);
        }
        return 0;

    case WM_APP_CLIPDATA: {
        char *txt = (char *)lp;
        if (txt) {
            set_win98_clipboard(txt, (size_t)wp);
            HeapFree(GetProcessHeap(), 0, txt);
        }
        return 0;
    }

    case WM_APP_CLIP_UTF8: {
        uint8_t *utf8 = (uint8_t *)lp;
        if (utf8) {
            set_win98_clipboard_utf8(utf8, (size_t)wp);
            HeapFree(GetProcessHeap(), 0, utf8);
        }
        return 0;
    }

    case WM_APP_CLIPIMG: {
        uint8_t *buf = (uint8_t *)lp;
        if (buf) {
            const portal_clip_img_t *ih = (const portal_clip_img_t *)buf;
            set_win98_clipboard_img(ih, buf + sizeof(portal_clip_img_t));
            HeapFree(GetProcessHeap(), 0, buf);
        }
        return 0;
    }

    case WM_APP_CONNECTED:
        send_workarea(0);
        if (!g_uniform_wins) {
            if (g_hwnd && !IsWindowVisible(g_hwnd)) {
                ShowWindow(g_hwnd, g_init_max ? SW_SHOWMAXIMIZED : SW_SHOW);
                UpdateWindow(g_hwnd);
                RECT crc;
                if (GetClientRect(g_hwnd, &crc) && crc.right > crc.left && crc.bottom > crc.top) {
                    uint16_t cw = (uint16_t)(crc.right - crc.left);
                    uint16_t ch = (uint16_t)(crc.bottom - crc.top);
                    if (cw != g_wins[0].want_w || ch != g_wins[0].want_h) {
                        g_wins[0].want_w = cw;
                        g_wins[0].want_h = ch;
                        send_resize_msg(&g_wins[0], cw, ch);
                    }
                }
            }
            g_wins[0].win_focused = -1;
            g_wins[0].close_req_sent = 0;
            send_focus_state(&g_wins[0], GetForegroundWindow() == g_hwnd);
            if (GetForegroundWindow() == g_hwnd) {
                send_sync_keys(&g_wins[0], 0);
            }
            send_win_state(&g_wins[0]);
            if (g_stage3_active) send_window_rect(&g_wins[0], 1);
        } else if (g_hwnd && IsWindowVisible(g_hwnd)) {
            ShowWindow(g_hwnd, SW_HIDE);
        }
        if (g_cb_dirty) {
            g_cb_dirty = 0;
            push_win98_clipboard_to_linux();
        }
        return 0;

    case WM_APP_STAGE3_SYNC:
        if (g_hwnd) SetTimer(g_hwnd, TIMER_RECT_SYNC, 1000, NULL);
        if (!g_uniform_wins) {
            if (g_hwnd && !IsWindowVisible(g_hwnd)) {
                ShowWindow(g_hwnd, g_init_max ? SW_SHOWMAXIMIZED : SW_SHOW);
                UpdateWindow(g_hwnd);
            }
            ensure_stage3_brush(&g_wins[0]);
            send_window_rect(&g_wins[0], 1);
            if (g_hwnd) InvalidateRect(g_hwnd, NULL, TRUE);
        } else if (g_hwnd && IsWindowVisible(g_hwnd)) {
            ShowWindow(g_hwnd, SW_HIDE);
        }
        send_win98_std_cursors();
        return 0;

    case WM_SETTINGCHANGE:
        if (pw->win_id == 0) {
            if (wp == SPI_SETCURSORS || wp == 0) {
                init_portal_cursors(g_hinst);
                send_win98_std_cursors();
            }
            if (wp == SPI_SETWORKAREA || wp == 0) {
                send_workarea(1);
            }
        }
        return DefWindowProcA(hwnd, msg, wp, lp);

    case WM_DISPLAYCHANGE:
        if (pw->win_id == 0) {
            send_workarea(1);
        }
        return DefWindowProcA(hwnd, msg, wp, lp);

    case WM_APP_SLOT_UPDATE: {
        portal_slot_update_t *su = (portal_slot_update_t *)lp;
        if (su) {
            portal_win_t *tw = find_win(su->win_id);
            if (tw && tw->hwnd) {
                if (tw->stage3_slot < STAGE3_MAX_SLOTS && tw->stage3_slot != su->slot) {
                    int shared = 0;
                    uint16_t start = g_uniform_wins ? 1u : 0u;
                    for (uint16_t i = start; i < MAX_PORTAL_WINS; i++) {
                        if (i != tw->win_id && g_wins[i].in_use &&
                            g_wins[i].stage3_slot == tw->stage3_slot &&
                            g_wins[i].stage3_epoch == tw->stage3_epoch) {
                            shared = 1;
                            break;
                        }
                    }
                    if (!shared) clear_stage3_shm_slot(tw->stage3_slot, tw->stage3_epoch);
                }
                tw->stage3_slot  = su->slot;
                tw->stage3_epoch = su->epoch;
                tw->stage3_key   = su->key_rgb ? su->key_rgb
                                               : (su->slot < STAGE3_MAX_SLOTS
                                                  ? PORTAL_STAGE3_KEY_RGB(su->slot)
                                                  : 0x00010203u);
                tw->has_shm_hash = 0;
                ensure_stage3_brush(tw);
                send_window_rect(tw, 1);
                if (!tw->is_popup && !tw->wait_ready) {
                    InvalidateRect(tw->hwnd, NULL, TRUE);
                }
            }
            HeapFree(GetProcessHeap(), 0, su);
        }
        return 0;
    }

    case WM_APP_SLOT_READY: {
        uint16_t wid   = (uint16_t)(wp & 0xFFFFu);
        uint32_t epoch = (uint32_t)lp;
        portal_win_t *tw = find_win(wid);
        if (tw && tw->wait_ready && (epoch == 0u || epoch == tw->stage3_epoch)) {
            reveal_staged_window(tw);
        }
        return 0;
    }

    case WM_APP_SUBWIN_OPEN: {
        portal_subwin_open_t *sw = (portal_subwin_open_t *)lp;
        if (sw) {
            handle_subwin_open(sw);
            HeapFree(GetProcessHeap(), 0, sw);
        }
        return 0;
    }

    case WM_APP_SUBWIN_CLOSE: {
        portal_win_t *tw = find_win((uint16_t)wp);
        if (tw && tw->win_id > 0) {
            destroy_subwin_entry(tw);
        }
        return 0;
    }

    case WM_APP_SUBWIN_GEOM: {
        portal_subwin_geom_t *gm = (portal_subwin_geom_t *)lp;
        if (gm) {
            portal_win_t *tw = find_win(gm->win_id);
            if (tw && tw->hwnd && !tw->in_size_move && !tw->in_nc_drag &&
                !tw->fullscreen && !IsIconic(tw->hwnd) && gm->w >= 4 && gm->h >= 4) {
                int stale = (gm->serial != 0u && tw->last_host_geom_serial != 0u &&
                             (int32_t)(gm->serial - tw->last_host_geom_serial) < 0);
                if (!stale) {
                    if (gm->serial != 0u) tw->last_host_geom_serial = gm->serial;
                    int wx = (int)gm->x, wy = (int)gm->y;
                    int ww = (int)gm->w, wh = (int)gm->h;
                    if (!tw->is_popup && !tw->csd_mode) {
                        DWORD st  = (DWORD)GetWindowLongA(tw->hwnd, GWL_STYLE) & ~(DWORD)(WS_MINIMIZE | WS_MAXIMIZE);
                        DWORD exs = (DWORD)GetWindowLongA(tw->hwnd, GWL_EXSTYLE);
                        RECT adj = { 0, 0, ww, wh };
                        AdjustWindowRectEx(&adj, st, GetMenu(tw->hwnd) != NULL, exs);
                        if (st & WS_VSCROLL) adj.right += GetSystemMetrics(SM_CXVSCROLL);
                        wx += adj.left; wy += adj.top;
                        ww = adj.right - adj.left; wh = adj.bottom - adj.top;
                    }
                    RECT old_rc;
                    int had_old_popup_rc = (tw->is_popup && IsWindowVisible(tw->hwnd) &&
                                            GetWindowRect(tw->hwnd, &old_rc)) ? 1 : 0;
                    SetWindowPos(tw->hwnd, NULL, wx, wy, ww, wh,
                                 SWP_NOACTIVATE | SWP_NOZORDER | (tw->is_popup ? SWP_NOCOPYBITS : 0u));
                    if (had_old_popup_rc) {
                        RedrawWindow(NULL, &old_rc, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
                    }
                    KillTimer(tw->hwnd, TIMER_RESIZE);
                    if (!tw->is_popup) {
                        RECT crc;
                        if (GetClientRect(tw->hwnd, &crc) && crc.right > crc.left && crc.bottom > crc.top) {
                            tw->want_w = (uint16_t)(crc.right - crc.left);
                            tw->want_h = (uint16_t)(crc.bottom - crc.top);
                        }
                    }
                    send_window_rect(tw, 1);
                    if (!tw->is_popup && !tw->wait_ready) {
                        InvalidateRect(tw->hwnd, NULL, TRUE);
                    }
                }
            }
            HeapFree(GetProcessHeap(), 0, gm);
        }
        return 0;
    }

    case WM_APP_SIZE_HINTS: {
        portal_size_hints_t *sh = (portal_size_hints_t *)lp;
        portal_win_t *tw = find_win((uint16_t)wp);
        if (sh) {
            if (tw && tw->hwnd && !tw->is_popup) {
                tw->size_hints_flags = sh->flags;
                if (sh->flags & PSH_MIN_SIZE) {
                    tw->min_w = sh->min_w;
                    tw->min_h = sh->min_h;
                } else {
                    tw->min_w = 120;
                    tw->min_h = 80;
                }
                if (sh->flags & PSH_MAX_SIZE) {
                    tw->max_w = sh->max_w;
                    tw->max_h = sh->max_h;
                } else {
                    tw->max_w = 0;
                    tw->max_h = 0;
                }
                if (sh->flags & PSH_RESIZE_INC) {
                    tw->inc_w = sh->inc_w;
                    tw->inc_h = sh->inc_h;
                } else {
                    tw->inc_w = 0;
                    tw->inc_h = 0;
                }
                if (sh->flags & PSH_BASE_SIZE) {
                    tw->base_w = sh->base_w;
                    tw->base_h = sh->base_h;
                } else {
                    tw->base_w = 0;
                    tw->base_h = 0;
                }
                if (!tw->fullscreen) {
                    int fixed = ((sh->flags & (PSH_MIN_SIZE | PSH_MAX_SIZE)) == (PSH_MIN_SIZE | PSH_MAX_SIZE) &&
                                 tw->min_w > 0 && tw->min_h > 0 &&
                                 tw->min_w == tw->max_w && tw->min_h == tw->max_h);
                    if (fixed != tw->no_resize) {
                        tw->no_resize = fixed;
                        LONG st = GetWindowLongA(tw->hwnd, GWL_STYLE);
                        LONG nst = fixed ? (st & ~(LONG)(WS_THICKFRAME | WS_MAXIMIZEBOX))
                                         : (st | (LONG)(WS_THICKFRAME | WS_MAXIMIZEBOX));
                        if (nst != st) {
                            SetWindowLongA(tw->hwnd, GWL_STYLE, nst);
                            SetWindowPos(tw->hwnd, NULL, 0, 0, 0, 0,
                                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                                         SWP_NOACTIVATE | SWP_FRAMECHANGED);
                        }
                        send_window_rect(tw, 0);
                    }
                }
            }
            HeapFree(GetProcessHeap(), 0, sh);
        }
        return 0;
    }

    case WM_APP_INPUT_SHAPE: {
        uint8_t *buf = (uint8_t *)lp;
        portal_win_t *tw = find_win((uint16_t)wp);
        if (buf) {
            if (tw && tw->hwnd) {
                const portal_input_shape_t *sh = (const portal_input_shape_t *)buf;
                int ct = sh->clickthrough ? 1 : 0;
                tw->clickthrough = ct;
                LONG ex = GetWindowLongA(tw->hwnd, GWL_EXSTYLE);
                LONG nex = ct ? (ex | WS_EX_TRANSPARENT) : (ex & ~WS_EX_TRANSPARENT);
                if (nex != ex) {
                    SetWindowLongA(tw->hwnd, GWL_EXSTYLE, nex);
                    SetWindowPos(tw->hwnd, NULL, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                                 SWP_NOACTIVATE | SWP_FRAMECHANGED);
                }

                if (sh->has_rects && sh->count > 0 && sh->count <= 64u) {
                    int is_ssd = (!tw->csd_mode && !tw->fullscreen && !tw->is_popup);
                    int ox = 0, oy = 0, wr_w = 0, wr_h = 0, rc_w = 0, rc_h = 0;
                    int rgn_ok = 1;
                    if (is_ssd) {
                        RECT wr, crc;
                        POINT pt;
                        pt.x = 0; pt.y = 0;
                        if (GetWindowRect(tw->hwnd, &wr) && GetClientRect(tw->hwnd, &crc)) {
                            ClientToScreen(tw->hwnd, &pt);
                            ox   = (int)(pt.x - wr.left);
                            oy   = (int)(pt.y - wr.top);
                            wr_w = (int)(wr.right - wr.left);
                            wr_h = (int)(wr.bottom - wr.top);
                            rc_w = (int)(crc.right - crc.left);
                            rc_h = (int)(crc.bottom - crc.top);
                            if (wr_w <= 0 || wr_h <= 0) rgn_ok = 0;
                        } else {
                            rgn_ok = 0;
                        }
                    }

                    HRGN hrgn = NULL;
                    if (rgn_ok) {
                        const portal_shape_rect_t *rects =
                            (const portal_shape_rect_t *)(buf + sizeof(portal_input_shape_t));
                        for (uint16_t i = 0; i < sh->count; i++) {
                            if (rects[i].w == 0 || rects[i].h == 0) continue;
                            int rx0 = ox + (int)rects[i].x;
                            int ry0 = oy + (int)rects[i].y;
                            int rx1 = rx0 + (int)rects[i].w;
                            int ry1 = ry0 + (int)rects[i].h;
                            HRGN part = CreateRectRgn(rx0, ry0, rx1, ry1);
                            if (!part) { rgn_ok = 0; break; }
                            if (!hrgn) {
                                hrgn = part;
                            } else {
                                int cr = CombineRgn(hrgn, hrgn, part, RGN_OR);
                                DeleteObject(part);
                                if (cr == ERROR) { rgn_ok = 0; break; }
                            }
                        }
                    }

                    /* For SSD windows, union the non-client frame (titlebar + borders + buttons)
                     * into hrgn so Win98's frame chrome is never clipped away! */
                    if (rgn_ok && hrgn && is_ssd) {
                        HRGN rgn_win = CreateRectRgn(0, 0, wr_w, wr_h);
                        HRGN rgn_cli = CreateRectRgn(ox, oy, ox + rc_w, oy + rc_h);
                        if (!rgn_win || !rgn_cli) {
                            rgn_ok = 0;
                        } else if (CombineRgn(rgn_win, rgn_win, rgn_cli, RGN_DIFF) == ERROR) {
                            rgn_ok = 0;
                        } else if (CombineRgn(hrgn, hrgn, rgn_win, RGN_OR) == ERROR) {
                            rgn_ok = 0;
                        }
                        if (rgn_cli) DeleteObject(rgn_cli);
                        if (rgn_win) DeleteObject(rgn_win);
                    }

                    if (!rgn_ok) {
                        if (hrgn) DeleteObject(hrgn);
                    } else if (hrgn) {
                        if (SetWindowRgn(tw->hwnd, hrgn, TRUE)) {
                            tw->has_custom_rgn = 1;
                        } else {
                            DeleteObject(hrgn);
                        }
                    } else if (tw->has_custom_rgn) {
                        SetWindowRgn(tw->hwnd, NULL, TRUE);
                        tw->has_custom_rgn = 0;
                    }
                } else {
                    if (tw->has_custom_rgn) {
                        SetWindowRgn(tw->hwnd, NULL, TRUE);
                        tw->has_custom_rgn = 0;
                    }
                }
                send_window_rect(tw, 0);
            }
            HeapFree(GetProcessHeap(), 0, buf);
        }
        return 0;
    }

    case WM_APP_ICON: {
        uint8_t *buf = (uint8_t *)lp;
        portal_win_t *tw = find_win((uint16_t)wp);
        if (buf) {
            if (tw && tw->hwnd && !tw->is_popup) {
                const portal_icon_t *ih = (const portal_icon_t *)buf;
                const uint8_t *bgra = buf + sizeof(portal_icon_t);
                HICON hico = create_icon_or_cursor_from_bgra(1, ih->size, ih->size, 0, 0, bgra);
                if (hico) {
                    if (ih->flags & PICON_BIG) {
                        SendMessageA(tw->hwnd, WM_SETICON, ICON_BIG, (LPARAM)hico);
                        if (tw->dyn_icon_big) DestroyIcon(tw->dyn_icon_big);
                        tw->dyn_icon_big = hico;
                    } else {
                        SendMessageA(tw->hwnd, WM_SETICON, ICON_SMALL, (LPARAM)hico);
                        if (tw->dyn_icon_small) DestroyIcon(tw->dyn_icon_small);
                        tw->dyn_icon_small = hico;
                    }
                }
            }
            HeapFree(GetProcessHeap(), 0, buf);
        }
        return 0;
    }

    case WM_APP_ATTENTION: {
        portal_win_t *tw = find_win((uint16_t)wp);
        if (tw && tw->hwnd && !tw->is_popup) {
            tw->urgent = (lp != 0) ? 1 : 0;
            if (tw->urgent && GetForegroundWindow() != tw->hwnd) {
                FlashWindow(tw->hwnd, TRUE);
                tw->flashing = 1;
                SetTimer(tw->hwnd, TIMER_FLASH, 550, NULL);
            } else if (!tw->urgent && tw->flashing) {
                KillTimer(tw->hwnd, TIMER_FLASH);
                FlashWindow(tw->hwnd, FALSE);
                tw->flashing = 0;
            }
        }
        return 0;
    }

    case WM_APP_CURSOR: {
        uint8_t *buf = (uint8_t *)lp;
        if (buf) {
            const portal_cursor_t *ch = (const portal_cursor_t *)buf;
            HCURSOR old_custom = g_custom_cursor;
            HCURSOR new_cur = NULL;
            if (ch->shape == PCURSOR_CUSTOM) {
                const uint8_t *bgra = buf + sizeof(portal_cursor_t);
                new_cur = (HCURSOR)create_icon_or_cursor_from_bgra(0, ch->w, ch->h,
                                                                   ch->hot_x, ch->hot_y, bgra);
                if (new_cur) {
                    g_custom_cursor = new_cur;
                    g_cur_cursor = new_cur;
                }
            } else if (ch->shape <= PCURSOR_NONE) {
                g_custom_cursor = NULL;
                g_cur_cursor = g_std_cursors[ch->shape] ? g_std_cursors[ch->shape]
                                                        : g_std_cursors[PCURSOR_ARROW];
            }
            apply_cursor_if_over_any_window();
            if (old_custom && old_custom != g_custom_cursor) {
                DestroyCursor(old_custom);
            }
            HeapFree(GetProcessHeap(), 0, buf);
        }
        return 0;
    }

    case WM_APP_FULLSCREEN: {
        portal_win_t *tw = find_win((uint16_t)wp);
        if (tw) set_portal_fullscreen(tw, lp != 0 ? 1 : 0);
        return 0;
    }

    case WM_APP_CSD_MODE: {
        portal_win_t *tw = find_win((uint16_t)(wp & 0xFFFFu));
        int enable  = ((wp >> 16) & 1u) ? 1 : 0;
        int self_mr = ((wp >> 17) & 1u) ? 1 : 0;
        if (tw) apply_csd_mode(tw, enable, self_mr,
                               (uint16_t)(lp & 0xFFFFu), (uint16_t)((lp >> 16) & 0xFFFFu));
        return 0;
    }

    case WM_APP_RAISE: {
        portal_win_t *tw = find_win((uint16_t)wp);
        if (tw && tw->hwnd) {
            if (tw->wait_ready) {
                tw->pending_raise = 1;
                return 0;
            }
            if (IsIconic(tw->hwnd)) ShowWindow(tw->hwnd, SW_RESTORE);
            SetForegroundWindow(tw->hwnd);
            BringWindowToTop(tw->hwnd);
            SetActiveWindow(tw->hwnd);
        }
        return 0;
    }

    case WM_APP_DND_START: {
        uint8_t *buf = (uint8_t *)lp;
        if (buf) {
            run_win98_ole_drag(buf, (size_t)wp);
            HeapFree(GetProcessHeap(), 0, buf);
        }
        return 0;
    }

    case WM_APP_WM_ACTION: {
        portal_win_t *tw = find_win((uint16_t)wp);
        uint8_t act = (uint8_t)lp;
        if (!tw || !tw->hwnd) return 0;
        if (act == PWMA_MINIMIZE) {
            if (tw->fullscreen) set_portal_fullscreen(tw, 0);
            if (tw->wait_ready) {
                tw->wait_ready    = 0;
                tw->pending_raise = 0;
                KillTimer(tw->hwnd, TIMER_SHOW_READY);
            }
            ShowWindow(tw->hwnd, SW_MINIMIZE);
            send_win_state(tw);
            send_window_rect(tw, 1);
        } else if (act == PWMA_MAXIMIZE) {
            if (tw->fullscreen) set_portal_fullscreen(tw, 0);
            if (tw->wait_ready) {
                if (!tw->no_resize) {
                    tw->maximized        = 1;
                    tw->pending_show_cmd = SW_SHOWMAXIMIZED;
                }
            } else {
                ShowWindow(tw->hwnd, SW_MAXIMIZE);
                send_win_state(tw);
                send_window_rect(tw, 1);
            }
        } else if (act == PWMA_RESTORE) {
            if (tw->fullscreen) set_portal_fullscreen(tw, 0);
            if (tw->wait_ready) {
                tw->maximized        = 0;
                tw->pending_show_cmd = (tw->is_popup || tw->clickthrough) ? SW_SHOWNOACTIVATE : SW_SHOW;
            } else {
                ShowWindow(tw->hwnd, SW_RESTORE);
                send_win_state(tw);
                send_window_rect(tw, 1);
            }
        } else if ((act == PWMA_BEGIN_MOVE ||
                    (act >= PWMA_RESIZE_TOPLEFT && act <= PWMA_RESIZE_LEFT)) &&
                   !tw->fullscreen && !tw->in_nc_drag && !tw->wait_ready) {
            if (!(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) return 0;
            if (act != PWMA_BEGIN_MOVE && (IsZoomed(tw->hwnd) || tw->no_resize)) return 0;

            POINT pt;
            GetCursorPos(&pt);

            tw->held_btn_mask = 0u;
            if (GetCapture() == tw->hwnd) ReleaseCapture();

            /* Maximized CSD drag-unmaximize: restore proportionally under cursor and drag! */
            if (act == PWMA_BEGIN_MOVE && IsZoomed(tw->hwnd)) {
                RECT mrc;
                GetWindowRect(tw->hwnd, &mrc);
                int ratio_den = (int)(mrc.right - mrc.left);
                if (ratio_den < 1) ratio_den = 1;
                int ratio_num = (int)(pt.x - mrc.left);
                if (ratio_num < 0) ratio_num = 0;
                if (ratio_num > ratio_den) ratio_num = ratio_den;

                ShowWindow(tw->hwnd, SW_RESTORE);
                RECT nrc;
                GetWindowRect(tw->hwnd, &nrc);
                int nw = (int)(nrc.right - nrc.left);
                if (nw < 1) nw = 1;
                int nx = (int)pt.x - (nw * ratio_num) / ratio_den;
                int ny = (int)pt.y - 16;
                RECT wa;
                if (SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0)) {
                    if (ny < (int)wa.top) ny = (int)wa.top;
                } else if (ny < 0) {
                    ny = 0;
                }
                SetWindowPos(tw->hwnd, NULL, nx, ny, 0, 0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                tw->maximized = 0;
                send_win_state(tw);
                send_window_rect(tw, 1);
            }

            tw->in_nc_drag = 1;
            refresh_all_shm_rects();
            if (act == PWMA_BEGIN_MOVE) {
                DefWindowProcA(tw->hwnd, WM_SYSCOMMAND, SC_MOVE | 0x0002, MAKELPARAM(pt.x, pt.y));
            } else {
                static const WPARAM ht_map[8] = {
                    HTTOPLEFT, HTTOP, HTTOPRIGHT, HTRIGHT,
                    HTBOTTOMRIGHT, HTBOTTOM, HTBOTTOMLEFT, HTLEFT
                };
                WPARAM ht = ht_map[act - PWMA_RESIZE_TOPLEFT];
                DefWindowProcA(tw->hwnd, WM_NCLBUTTONDOWN, ht, MAKELPARAM(pt.x, pt.y));
            }
            tw->in_nc_drag = 0;
            send_win_state(tw);
            send_window_rect(tw, 1);
            refresh_all_shm_rects();
            save_window_geometry(tw);
        }
        return 0;
    }

    case WM_NCCALCSIZE:
        if (pw->csd_mode || pw->is_popup || pw->fullscreen) return 0;
        return DefWindowProcA(hwnd, msg, wp, lp);

    case WM_NCPAINT:
        if (pw->csd_mode || pw->is_popup || pw->fullscreen) return 0;
        return DefWindowProcA(hwnd, msg, wp, lp);

    case WM_NCACTIVATE:
        if (pw->csd_mode || pw->is_popup || pw->fullscreen) return TRUE;
        return DefWindowProcA(hwnd, msg, wp, lp);

    case WM_SETTEXT:
    case WM_SETICON: {
        if ((pw->csd_mode || pw->fullscreen) && !pw->is_popup) {
            LONG st = GetWindowLongA(hwnd, GWL_STYLE);
            LONG nc_mask = WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
            if (st & nc_mask) SetWindowLongA(hwnd, GWL_STYLE, st & ~nc_mask);
            LRESULT r = DefWindowProcA(hwnd, msg, wp, lp);
            if (st & nc_mask) SetWindowLongA(hwnd, GWL_STYLE, st);
            return r;
        }
        return DefWindowProcA(hwnd, msg, wp, lp);
    }

    case WM_NCHITTEST: {
        if (pw->clickthrough) return HTTRANSPARENT;
        if (pw->is_popup) return HTCLIENT;
        if (pw->csd_mode && !pw->fullscreen) {
            if (pw->self_moveresize || pw->no_resize || IsZoomed(hwnd)) {
                return HTCLIENT;
            }
            RECT wr;
            GetWindowRect(hwnd, &wr);
            int x = (int)(SHORT)LOWORD(lp) - wr.left;
            int y = (int)(SHORT)HIWORD(lp) - wr.top;
            int w = wr.right - wr.left;
            int h = wr.bottom - wr.top;
            if (y >= 0 && y < 32 && x >= w - 140 && x < w) return HTCLIENT;
            const int B = 5;
            int L = (x < B), R = (x >= w - B), T = (y < B), Bm = (y >= h - B);
            if (T && L)  return HTTOPLEFT;
            if (T && R)  return HTTOPRIGHT;
            if (Bm && L) return HTBOTTOMLEFT;
            if (Bm && R) return HTBOTTOMRIGHT;
            if (L)       return HTLEFT;
            if (R)       return HTRIGHT;
            if (T)       return HTTOP;
            if (Bm)      return HTBOTTOM;
            return HTCLIENT;
        }
        return DefWindowProcA(hwnd, msg, wp, lp);
    }

    case WM_GETMINMAXINFO: {
        MINMAXINFO *mmi = (MINMAXINFO *)lp;
        if (pw->is_popup || pw->fullscreen) {
            return DefWindowProcA(hwnd, msg, wp, lp);
        }
        DefWindowProcA(hwnd, msg, wp, lp);
        if (pw->csd_mode) {
            RECT wa;
            if (SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0)) {
                mmi->ptMaxPosition.x = wa.left;
                mmi->ptMaxPosition.y = wa.top;
                mmi->ptMaxSize.x     = wa.right - wa.left;
                mmi->ptMaxSize.y     = wa.bottom - wa.top;
            }
        }
        int nc_w = 0, nc_h = 0;
        get_nc_overhead(pw, &nc_w, &nc_h);
        if (pw->min_w > 0) {
            mmi->ptMinTrackSize.x = (LONG)pw->min_w + (LONG)nc_w;
        }
        if (pw->min_h > 0) {
            mmi->ptMinTrackSize.y = (LONG)pw->min_h + (LONG)nc_h;
        }
        if (pw->size_hints_flags & PSH_MAX_SIZE) {
            if (pw->max_w > 0 && pw->max_w < 16384u) {
                LONG xw = (LONG)pw->max_w + (LONG)nc_w;
                if (xw < mmi->ptMinTrackSize.x) xw = mmi->ptMinTrackSize.x;
                mmi->ptMaxTrackSize.x = xw;
                if (xw < mmi->ptMaxSize.x) mmi->ptMaxSize.x = xw;
            }
            if (pw->max_h > 0 && pw->max_h < 16384u) {
                LONG xh = (LONG)pw->max_h + (LONG)nc_h;
                if (xh < mmi->ptMinTrackSize.y) xh = mmi->ptMinTrackSize.y;
                mmi->ptMaxTrackSize.y = xh;
                if (xh < mmi->ptMaxSize.y) mmi->ptMaxSize.y = xh;
            }
        }
        return 0;
    }

    case WM_SIZING: {
        if (!pw->is_popup && !pw->fullscreen && (pw->size_hints_flags & PSH_RESIZE_INC) &&
            (pw->inc_w > 1u || pw->inc_h > 1u) && lp) {
            RECT *rc = (RECT *)lp;
            int nc_w = 0, nc_h = 0;
            get_nc_overhead(pw, &nc_w, &nc_h);
            int bw = (pw->size_hints_flags & PSH_BASE_SIZE)
                         ? (int)pw->base_w
                         : ((pw->size_hints_flags & PSH_MIN_SIZE) ? (int)pw->min_w : 0);
            int bh = (pw->size_hints_flags & PSH_BASE_SIZE)
                         ? (int)pw->base_h
                         : ((pw->size_hints_flags & PSH_MIN_SIZE) ? (int)pw->min_h : 0);

            if (pw->inc_w > 1u) {
                int inc = (int)pw->inc_w;
                int cw = (int)(rc->right - rc->left) - nc_w;
                int delta = cw - bw;
                if (delta < 0) delta = 0;
                int snapped = bw + ((delta + inc / 2) / inc) * inc;
                int min_floor = (pw->min_w > 0) ? (int)pw->min_w : 0;
                if (min_floor > 0 && snapped < min_floor) {
                    int rem = min_floor - snapped;
                    snapped += ((rem + inc - 1) / inc) * inc;
                }
                if ((pw->size_hints_flags & PSH_MAX_SIZE) && pw->max_w > 0) {
                    int eff_max = ((int)pw->max_w >= min_floor) ? (int)pw->max_w : min_floor;
                    if (snapped > eff_max) {
                        int rem = snapped - eff_max;
                        int cand = snapped - ((rem + inc - 1) / inc) * inc;
                        int lo = (bw > min_floor) ? bw : min_floor;
                        snapped = (cand >= lo) ? cand : eff_max;
                    }
                }
                int new_ww = snapped + nc_w;
                if (wp == WMSZ_LEFT || wp == WMSZ_TOPLEFT || wp == WMSZ_BOTTOMLEFT) {
                    rc->left = rc->right - new_ww;
                } else if (wp == WMSZ_RIGHT || wp == WMSZ_TOPRIGHT || wp == WMSZ_BOTTOMRIGHT) {
                    rc->right = rc->left + new_ww;
                }
            }
            if (pw->inc_h > 1u) {
                int inc = (int)pw->inc_h;
                int ch = (int)(rc->bottom - rc->top) - nc_h;
                int delta = ch - bh;
                if (delta < 0) delta = 0;
                int snapped = bh + ((delta + inc / 2) / inc) * inc;
                int min_floor = (pw->min_h > 0) ? (int)pw->min_h : 0;
                if (min_floor > 0 && snapped < min_floor) {
                    int rem = min_floor - snapped;
                    snapped += ((rem + inc - 1) / inc) * inc;
                }
                if ((pw->size_hints_flags & PSH_MAX_SIZE) && pw->max_h > 0) {
                    int eff_max = ((int)pw->max_h >= min_floor) ? (int)pw->max_h : min_floor;
                    if (snapped > eff_max) {
                        int rem = snapped - eff_max;
                        int cand = snapped - ((rem + inc - 1) / inc) * inc;
                        int lo = (bh > min_floor) ? bh : min_floor;
                        snapped = (cand >= lo) ? cand : eff_max;
                    }
                }
                int new_wh = snapped + nc_h;
                if (wp == WMSZ_TOP || wp == WMSZ_TOPLEFT || wp == WMSZ_TOPRIGHT) {
                    rc->top = rc->bottom - new_wh;
                } else if (wp == WMSZ_BOTTOM || wp == WMSZ_BOTTOMLEFT || wp == WMSZ_BOTTOMRIGHT) {
                    rc->bottom = rc->top + new_wh;
                }
            }
            return TRUE;
        }
        return DefWindowProcA(hwnd, msg, wp, lp);
    }

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && g_cur_cursor) {
            SetCursor(g_cur_cursor);
            return TRUE;
        }
        return DefWindowProcA(hwnd, msg, wp, lp);

    case WM_ACTIVATE: {
        if (pw->is_popup) return 0;
        int active = (LOWORD(wp) != WA_INACTIVE);
        int minimized = (HIWORD(wp) != 0);
        send_focus_state(pw, active);
        if (active && pw->flashing) {
            KillTimer(hwnd, TIMER_FLASH);
            FlashWindow(hwnd, FALSE);
            pw->flashing = 0;
            pw->urgent = 0;
        }
        if (pw->fullscreen) {
            HWND other = (HWND)lp;
            if (active && !minimized) {
                restore_fullscreen_topmost(hwnd);
                refresh_all_shm_rects();
            } else if (!active && !is_our_owned_or_popup(hwnd, other)) {
                drop_fullscreen_topmost(hwnd, other);
                refresh_all_shm_rects();
            }
        }
        return DefWindowProcA(hwnd, msg, wp, lp);
    }

    case WM_ACTIVATEAPP: {
        if (!pw->is_popup && pw->fullscreen && !wp) {
            drop_fullscreen_topmost(hwnd, NULL);
            refresh_all_shm_rects();
        }
        return DefWindowProcA(hwnd, msg, wp, lp);
    }

    case WM_ERASEBKGND:
        if (g_stage3_active) {
            if (!pw->is_popup && !pw->wait_ready && IsWindowVisible(hwnd) && !IsIconic(hwnd)) {
                HDC hdc = (HDC)wp;
                RECT rc;
                if (hdc) {
                    EnterCriticalSection(&g_fb_cs);
                    if (GetClipBox(hdc, &rc) != ERROR && rc.right > rc.left && rc.bottom > rc.top) {
                        paint_stage3_rect(pw, hdc, &rc);
                    } else if (GetClientRect(hwnd, &rc) && rc.right > rc.left && rc.bottom > rc.top) {
                        paint_stage3_rect(pw, hdc, &rc);
                    }
                    LeaveCriticalSection(&g_fb_cs);
                }
            }
            return 1;
        }
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (g_stage3_active) {
            if (!pw->is_popup && !pw->wait_ready && IsWindowVisible(hwnd) && !IsIconic(hwnd)) {
                EnterCriticalSection(&g_fb_cs);
                paint_stage3_rect(pw, hdc, &ps.rcPaint);
                LeaveCriticalSection(&g_fb_cs);
            }
            EndPaint(hwnd, &ps);
            if (!pw->wait_ready) send_window_rect(pw, 0);
            return 0;
        }
        EnterCriticalSection(&g_fb_cs);
        if (pw->win_id == 0 && g_has_frame &&
            ((g_frame_is_shm && g_shm_pixels) || (!g_frame_is_shm && g_memdc && g_dib))) {
            int px = ps.rcPaint.left;
            int py = ps.rcPaint.top;
            int pw_ = ps.rcPaint.right - px;
            int ph_ = ps.rcPaint.bottom - py;
            if (pw_ > 0 && ph_ > 0) {
                if (g_frame_is_shm && g_shm_pixels) {
                    blit_shm_rect_locked(hdc, px, py, pw_, ph_);
                } else {
                    BitBlt(hdc, px, py, pw_, ph_, g_memdc, px, py, SRCCOPY);
                }
            }
        } else {
            RECT rc;
            GetClientRect(hwnd, &rc);
            HBRUSH br = CreateSolidBrush(RGB(28, 34, 42));
            FillRect(hdc, &rc, br);
            DeleteObject(br);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(220, 232, 244));
            DrawTextA(hdc, g_status_txt, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        LeaveCriticalSection(&g_fb_cs);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_WINDOWPOSCHANGING: {
        WINDOWPOS *wp_pos = (WINDOWPOS *)lp;
        /* Keep any visible WS_EX_TOPMOST Portal popup (e.g. Steam notification toast) ABOVE
         * an already-topmost fullscreen window even when the user clicks inside the game! */
        if (pw->fullscreen && !pw->is_popup && wp_pos &&
            !(wp_pos->flags & (SWP_NOZORDER | SWP_HIDEWINDOW)) &&
            (wp_pos->hwndInsertAfter == HWND_TOP || wp_pos->hwndInsertAfter == HWND_TOPMOST ||
             wp_pos->hwndInsertAfter == NULL) &&
            (GetWindowLongA(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST)) {
            HWND lp_pop = find_lowest_topmost_portal_popup(hwnd);
            if (lp_pop) {
                wp_pos->hwndInsertAfter = lp_pop;
            }
        }

        /* Write hide/minimize or live drag rect into IVSHMEM BEFORE Win98 USER.EXE BitBlt
         * moves or hides the window, keeping win98_tex & u_slot_rect phase-locked (#43). */
        if (g_stage3_active && g_s3_shm && !(g_uniform_wins && pw->win_id == 0) &&
            pw->stage3_slot < STAGE3_MAX_SLOTS && pw->stage3_epoch != 0u &&
            !pw->wait_ready && wp_pos) {
            int hiding = ((wp_pos->flags & SWP_HIDEWINDOW) != 0) ||
                         (!(wp_pos->flags & SWP_NOMOVE) &&
                          (wp_pos->x <= -16000 || wp_pos->y <= -16000));
            if (hiding) {
                publish_stage3_shm_prechange(pw, pw->last_rx, pw->last_ry,
                                             pw->last_rw, pw->last_rh, 0u);
            } else if (!pw->fullscreen && !pw->is_popup &&
                       (pw->in_size_move || pw->in_nc_drag) &&
                       !(wp_pos->flags & SWP_FRAMECHANGED) &&
                       (!(wp_pos->flags & SWP_NOMOVE) || !(wp_pos->flags & SWP_NOSIZE)) &&
                       IsWindowVisible(hwnd) && !IsIconic(hwnd)) {
                RECT wr, rc;
                POINT pt;
                pt.x = 0; pt.y = 0;
                if (GetWindowRect(hwnd, &wr) && GetClientRect(hwnd, &rc)) {
                    ClientToScreen(hwnd, &pt);
                    int16_t nx, ny;
                    if (!(wp_pos->flags & SWP_NOMOVE)) {
                        int dx = pw->csd_mode ? 0 : (int)(pt.x - wr.left);
                        int dy = pw->csd_mode ? 0 : (int)(pt.y - wr.top);
                        nx = (int16_t)(wp_pos->x + dx);
                        ny = (int16_t)(wp_pos->y + dy);
                    } else {
                        nx = (int16_t)pt.x;
                        ny = (int16_t)pt.y;
                    }
                    uint16_t nw = (rc.right > rc.left) ? (uint16_t)(rc.right - rc.left) : 0u;
                    uint16_t nh = (rc.bottom > rc.top) ? (uint16_t)(rc.bottom - rc.top) : 0u;
                    if (!(wp_pos->flags & SWP_NOSIZE)) {
                        int nc_w = 0, nc_h = 0;
                        get_nc_overhead(pw, &nc_w, &nc_h);
                        nw = (wp_pos->cx > nc_w) ? (uint16_t)(wp_pos->cx - nc_w) : 0u;
                        nh = (wp_pos->cy > nc_h) ? (uint16_t)(wp_pos->cy - nc_h) : 0u;
                    }
                    if (nw > 0 && nh > 0) {
                        publish_stage3_shm_prechange(pw, nx, ny, nw, nh, 1u);
                    }
                }
            }
        }
        return DefWindowProcA(hwnd, msg, wp, lp);
    }

    case WM_MOVE:
        send_window_rect_tcp(pw, 0);
        return 0;

    case WM_WINDOWPOSCHANGED: {
        LRESULT lr = DefWindowProcA(hwnd, msg, wp, lp);
        const WINDOWPOS *wp_pos = (const WINDOWPOS *)lp;
        if (pw->is_popup && wp_pos && (wp_pos->flags & SWP_HIDEWINDOW)) {
            RECT old_rc;
            if (GetWindowRect(hwnd, &old_rc)) {
                RedrawWindow(NULL, &old_rc, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
            }
        }
        int force = (wp_pos && (wp_pos->flags & (SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_HIDEWINDOW))) ? 1 : 0;
        send_window_rect(pw, force);
        return lr;
    }

    case WM_ENTERSIZEMOVE:
        pw->in_size_move = 1;
        refresh_all_shm_rects();
        return 0;

    case WM_EXITSIZEMOVE:
        pw->in_size_move = 0;
        send_window_rect(pw, 1);
        refresh_all_shm_rects();
        save_window_geometry(pw);
        return 0;

    case WM_APP_TERM_STATE: {
        portal_term_state_t *ts = (portal_term_state_t *)lp;
        if (ts) {
            m_memcpy(&g_term_state, ts, sizeof(g_term_state));
            g_term_state.font_name[sizeof(g_term_state.font_name) - 1u] = '\0';
            HeapFree(GetProcessHeap(), 0, ts);
            sync_all_term_menus();
            sync_all_term_scrollbars();
        }
        return 0;
    }

    case WM_APP_TERM_SCROLL: {
        portal_term_scroll_t *sc = (portal_term_scroll_t *)lp;
        if (sc) {
            m_memcpy(&g_term_scroll, sc, sizeof(g_term_scroll));
            HeapFree(GetProcessHeap(), 0, sc);
            uint16_t start = g_uniform_wins ? 1u : 0u;
            for (uint16_t i = start; i < MAX_PORTAL_WINS; i++) {
                if (g_wins[i].in_use && g_wins[i].hwnd && !g_wins[i].is_transient) {
                    apply_term_scroll_to_hwnd(&g_wins[i]);
                }
            }
        }
        return 0;
    }

    case WM_APP_TERM_CTXMENU:
        show_term_context_menu((wp & 1u) ? 1 : 0, (wp & 2u) ? 1 : 0,
                               (int16_t)(SHORT)LOWORD(lp), (int16_t)(SHORT)HIWORD(lp));
        return 0;

    case WM_NCLBUTTONDOWN:
        if (wp == HTVSCROLL && is_term_app()) {
            pw->in_menu_loop = 1;
            refresh_all_shm_rects();
            LRESULT lr = DefWindowProcA(hwnd, msg, wp, lp);
            pw->in_menu_loop = 0;
            pw->in_vscroll_drag = 0;
            refresh_all_shm_rects();
            apply_term_scroll_to_hwnd(pw);
            return lr;
        }
        return DefWindowProcA(hwnd, msg, wp, lp);

    case WM_VSCROLL:
        if (is_term_app()) {
            handle_term_vscroll(hwnd, pw, wp);
            return 0;
        }
        return DefWindowProcA(hwnd, msg, wp, lp);

    case WM_COMMAND: {
        WORD cmd_id = LOWORD(wp);
        if (cmd_id >= 4000 && cmd_id <= 4099) {
            handle_term_command(hwnd, cmd_id);
            return 0;
        }
        return DefWindowProcA(hwnd, msg, wp, lp);
    }

    case WM_ENTERMENULOOP:
        pw->in_menu_loop = 1;
        if (!pw->is_popup && g_connected) send_sync_keys(pw, 1);
        refresh_all_shm_rects();
        return 0;

    case WM_EXITMENULOOP:
        pw->in_menu_loop = 0;
        refresh_all_shm_rects();
        return 0;

    case WM_SHOWWINDOW:
        send_window_rect(pw, 1);
        return DefWindowProcA(hwnd, msg, wp, lp);

    case WM_SIZE: {
        if (pw->is_popup) {
            send_window_rect_tcp(pw, 0);
            return 0;
        }
        int was_max = (pw->last_win_state != 0xFFu && (pw->last_win_state & PWS_MAXIMIZED));
        pw->maximized = (wp == SIZE_MAXIMIZED && !pw->fullscreen) ? 1 : 0;
        if (wp != SIZE_MINIMIZED) {
            uint16_t nw = (uint16_t)LOWORD(lp);
            uint16_t nh = (uint16_t)HIWORD(lp);
            if (nw >= 80 && nh >= 60) {
                pw->want_w = nw;
                pw->want_h = nh;
                if (wp == SIZE_MAXIMIZED || (wp == SIZE_RESTORED && was_max)) {
                    KillTimer(hwnd, TIMER_RESIZE);
                    send_resize_msg(pw, nw, nh);
                    save_window_geometry(pw);
                } else {
                    SetTimer(hwnd, TIMER_RESIZE, 16, NULL);
                }
            }
        }
        send_win_state(pw);
        if (wp == SIZE_MINIMIZED || wp == SIZE_MAXIMIZED) {
            send_window_rect(pw, 0);
        } else {
            send_window_rect_tcp(pw, 0);
        }
        return 0;
    }

    case WM_TIMER:
        if (wp == TIMER_RESIZE) {
            KillTimer(hwnd, TIMER_RESIZE);
            if (g_connected) {
                send_resize_msg(pw, pw->want_w, pw->want_h);
                send_window_rect(pw, 1);
            }
        } else if (wp == TIMER_CLIP_PULL) {
            KillTimer(hwnd, TIMER_CLIP_PULL);
            if (g_connected) send_msg(PMSG_CLIP_GET, NULL, 0);
        } else if (wp == TIMER_RECT_SYNC) {
            uint16_t start = g_uniform_wins ? 1u : 0u;
            for (uint16_t i = start; i < MAX_PORTAL_WINS; i++) {
                if (g_wins[i].in_use && g_wins[i].hwnd) {
                    send_window_rect_tcp(&g_wins[i], 0);
                }
            }
            refresh_all_shm_rects();
        } else if (wp == TIMER_ZORDER_SYNC && pw->win_id == 0) {
            refresh_all_shm_rects();
        } else if (wp == TIMER_SHOW_READY) {
            KillTimer(hwnd, TIMER_SHOW_READY);
            reveal_staged_window(pw);
        } else if (wp == TIMER_FLASH) {
            if (!pw->urgent || GetForegroundWindow() == hwnd) {
                KillTimer(hwnd, TIMER_FLASH);
                FlashWindow(hwnd, FALSE);
                pw->flashing = 0;
            } else {
                FlashWindow(hwnd, TRUE);
            }
        } else if (wp == TIMER_AUTOTEST && pw->win_id == 0) {
            KillTimer(hwnd, TIMER_AUTOTEST);
            write_test_log();
            g_closing = 1;
            PostMessageA(hwnd, WM_CLOSE, 0, 0);
        }
        return 0;

    case WM_MOUSEMOVE: {
        int16_t x = (int16_t)(SHORT)LOWORD(lp);
        int16_t y = (int16_t)(SHORT)HIWORD(lp);
        if (g_connected && (x != pw->last_mx || y != pw->last_my)) {
            pw->last_mx = x; pw->last_my = y;
            portal_mouse_t m = { x, y, 0, 0, 0 };
            send_msg_w(PMSG_MOUSE_MOVE, pw->win_id, &m, sizeof(m));
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        int16_t mx = (int16_t)(SHORT)LOWORD(lp);
        int16_t my = (int16_t)(SHORT)HIWORD(lp);
        pw->last_mx = mx; pw->last_my = my;
        if (!pw->is_popup) {
            SetFocus(hwnd);
            if (pw->held_btn_mask == 0u && GetCapture() != hwnd) SetCapture(hwnd);
            pw->held_btn_mask |= 1u;
        }
        if (g_connected) send_mouse_btn(pw, mx, my, PBTN_LEFT, 1);
        return 0;
    }
    case WM_LBUTTONUP:
        if (!pw->is_popup) {
            uint8_t prev = pw->held_btn_mask;
            pw->held_btn_mask &= (uint8_t)~1u;
            if (prev != 0u && pw->held_btn_mask == 0u && GetCapture() == hwnd) {
                ReleaseCapture();
            }
        }
        if (g_connected) send_mouse_btn(pw, (int16_t)(SHORT)LOWORD(lp), (int16_t)(SHORT)HIWORD(lp), PBTN_LEFT, 0);
        return 0;
    case WM_RBUTTONDOWN: {
        int16_t mx = (int16_t)(SHORT)LOWORD(lp);
        int16_t my = (int16_t)(SHORT)HIWORD(lp);
        pw->last_mx = mx; pw->last_my = my;
        if (!pw->is_popup) {
            SetFocus(hwnd);
            if (pw->held_btn_mask == 0u && GetCapture() != hwnd) SetCapture(hwnd);
            pw->held_btn_mask |= 2u;
        }
        if (g_connected) send_mouse_btn(pw, mx, my, PBTN_RIGHT, 1);
        return 0;
    }
    case WM_RBUTTONUP:
        if (!pw->is_popup) {
            uint8_t prev = pw->held_btn_mask;
            pw->held_btn_mask &= (uint8_t)~2u;
            if (prev != 0u && pw->held_btn_mask == 0u && GetCapture() == hwnd) {
                ReleaseCapture();
            }
        }
        if (g_connected) send_mouse_btn(pw, (int16_t)(SHORT)LOWORD(lp), (int16_t)(SHORT)HIWORD(lp), PBTN_RIGHT, 0);
        return 0;
    case WM_MBUTTONDOWN: {
        int16_t mx = (int16_t)(SHORT)LOWORD(lp);
        int16_t my = (int16_t)(SHORT)HIWORD(lp);
        pw->last_mx = mx; pw->last_my = my;
        if (!pw->is_popup) {
            SetFocus(hwnd);
            if (pw->held_btn_mask == 0u && GetCapture() != hwnd) SetCapture(hwnd);
            pw->held_btn_mask |= 4u;
        }
        if (g_connected) send_mouse_btn(pw, mx, my, PBTN_MIDDLE, 1);
        return 0;
    }
    case WM_MBUTTONUP:
        if (!pw->is_popup) {
            uint8_t prev = pw->held_btn_mask;
            pw->held_btn_mask &= (uint8_t)~4u;
            if (prev != 0u && pw->held_btn_mask == 0u && GetCapture() == hwnd) {
                ReleaseCapture();
            }
        }
        if (g_connected) send_mouse_btn(pw, (int16_t)(SHORT)LOWORD(lp), (int16_t)(SHORT)HIWORD(lp), PBTN_MIDDLE, 0);
        return 0;

    case WM_CAPTURECHANGED:
    case WM_CANCELMODE: {
        uint8_t held = pw->held_btn_mask;
        pw->held_btn_mask = 0u;
        if (g_connected && held != 0u) {
            if (held & 1u) send_mouse_btn(pw, pw->last_mx, pw->last_my, PBTN_LEFT,   0);
            if (held & 2u) send_mouse_btn(pw, pw->last_mx, pw->last_my, PBTN_RIGHT,  0);
            if (held & 4u) send_mouse_btn(pw, pw->last_mx, pw->last_my, PBTN_MIDDLE, 0);
        }
        if (msg == WM_CANCELMODE) {
            if (GetCapture() == hwnd) ReleaseCapture();
            return DefWindowProcA(hwnd, msg, wp, lp);
        }
        return 0;
    }

    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP: {
        if (g_connected) {
            WORD xb = HIWORD(wp);
            uint8_t btn = (xb & XBUTTON1) ? PBTN_X1 : ((xb & XBUTTON2) ? PBTN_X2 : 0u);
            if (btn) {
                send_mouse_btn(pw, (int16_t)(SHORT)LOWORD(lp), (int16_t)(SHORT)HIWORD(lp),
                               btn, (msg == WM_XBUTTONDOWN) ? 1u : 0u);
                return TRUE;
            }
        }
        return 0;
    }

    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
        if (g_connected) {
            POINT pt;
            pt.x = (SHORT)LOWORD(lp);
            pt.y = (SHORT)HIWORD(lp);
            ScreenToClient(hwnd, &pt);
            SHORT delta = (SHORT)HIWORD(wp);
            uint8_t btn;
            if (msg == WM_MOUSEWHEEL) {
                btn = (delta > 0) ? PBTN_WHEEL_UP : PBTN_WHEEL_DOWN;
            } else {
                btn = (delta > 0) ? PBTN_WHEEL_RIGHT : PBTN_WHEEL_LEFT;
            }
            int steps = (delta > 0 ? delta : -delta) / 120;
            if (steps < 1) steps = 1;
            if (steps > 5) steps = 5;
            for (int i = 0; i < steps; i++) {
                send_mouse_btn(pw, (int16_t)pt.x, (int16_t)pt.y, btn, 1);
                send_mouse_btn(pw, (int16_t)pt.x, (int16_t)pt.y, btn, 0);
            }
        }
        return 0;
    }

    /* #6 Universal Keyboard Handling: swallow bare Alt/F10 menu hijack & WM_CHAR beeps,
     * while preserving Alt+Space (SC_KEYMENU with lParam == ' ') for Win98's system menu! */
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0u) == SC_KEYMENU && lp != (LPARAM)' ') {
            return 0;
        }
        return DefWindowProcA(hwnd, msg, wp, lp);

    case WM_CHAR:
    case WM_SYSCHAR:
    case WM_DEADCHAR:
    case WM_SYSDEADCHAR:
        return 0;

    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        if (msg == WM_SYSKEYDOWN &&
            (wp == VK_TAB || wp == VK_ESCAPE || wp == VK_F4 || wp == VK_SPACE)) {
            if (wp == VK_SPACE && !(lp & (1L << 30)) && (lp & (1L << 29)) &&
                !pw->is_popup && !pw->fullscreen) {
                /* TranslateMessage() is omitted (#6), so post SC_KEYMENU(' ') explicitly so
                 * Win98 opens its native window system menu instead of forwarding VK_SPACE! */
                PostMessageA(hwnd, WM_SYSCOMMAND, SC_KEYMENU, (LPARAM)' ');
            }
            return DefWindowProcA(hwnd, msg, wp, lp);
        }
        if (g_connected) {
            send_key_ev(pw, wp, lp, 1);
        }
        return 0;
    }

    case WM_KEYUP:
    case WM_SYSKEYUP: {
        if (msg == WM_SYSKEYUP &&
            (wp == VK_TAB || wp == VK_ESCAPE || wp == VK_F4 || wp == VK_SPACE)) {
            return DefWindowProcA(hwnd, msg, wp, lp);
        }
        if (g_connected) {
            if (wp == VK_SNAPSHOT) {
                /* Win98 only emits WM_KEYUP for PrintScreen -> synthesize clean press+release */
                send_key_ev(pw, wp, lp, 1);
            }
            send_key_ev(pw, wp, lp, 0);
        }
        return 0;
    }

    case WM_SETFOCUS:
        if (!pw->is_popup) {
            if (GetForegroundWindow() == hwnd) {
                if (g_connected) {
                    send_focus_state(pw, 1);
                } else {
                    pw->win_focused = 1;
                }
            }
            if (g_connected) {
                send_sync_keys(pw, 0);
            }
            refresh_all_shm_rects();
        }
        return 0;

    case WM_KILLFOCUS:
        if (!pw->is_popup) {
            if (g_connected) {
                /* Release EVERY pressed X11 keycode cleanly on focus loss (#6) */
                send_sync_keys(pw, 1);
                send_focus_state(pw, 0);
            } else {
                pw->win_focused = 0;
            }
            refresh_all_shm_rects();
        }
        return 0;

    case WM_CLOSE: {
        if (pw->win_id > 0) {
            /* Visible window / dialog close: ask Linux cleanly, do NOT kill controller! */
            save_window_geometry(pw);
            if (g_connected) {
                DWORD now = GetTickCount();
                if (!pw->close_req_sent || (now - pw->close_req_tick) > 2500u) {
                    send_msg_w(PMSG_CLOSE_REQ, pw->win_id, NULL, 0);
                    pw->close_req_sent = 1;
                    pw->close_req_tick = now;
                    return 0;
                }
                /* Second click within 2.5s: tell portal-hostd to force-destroy & unbind slot */
                uint8_t force = 1u;
                send_msg_w(PMSG_CLOSE_REQ, pw->win_id, &force, 1u);
            }
            destroy_subwin_entry(pw);
            return 0;
        }
        save_window_geometry(pw);
        if (!g_uniform_wins && g_connected && !g_app_exited && !g_closing) {
            DWORD now = GetTickCount();
            if (!pw->close_req_sent || (now - pw->close_req_tick) > 2500u) {
                pw->close_req_sent = 1;
                pw->close_req_tick = now;
                send_msg_w(PMSG_CLOSE_REQ, 0, NULL, 0);
                return 0;
            }
        }
        g_closing = 1;
        for (uint16_t i = 1; i < MAX_PORTAL_WINS; i++) {
            if (g_wins[i].in_use) destroy_subwin_entry(&g_wins[i]);
        }
        if (g_wins[0].stage3_slot < STAGE3_MAX_SLOTS) {
            clear_stage3_shm_slot(g_wins[0].stage3_slot, g_wins[0].stage3_epoch);
            g_wins[0].stage3_epoch = 0u;
            g_wins[0].has_shm_hash = 0;
        }
        EnterCriticalSection(&g_send_cs);
        if (g_sock != INVALID_SOCKET) {
            shutdown(g_sock, SD_BOTH);
            closesocket(g_sock);
            g_sock = INVALID_SOCKET;
        }
        LeaveCriticalSection(&g_send_cs);
        drain_app_msgs(hwnd);
        DestroyWindow(hwnd);
        return 0;
    }

    case WM_DESTROY:
        if (hwnd == g_hwnd) {
            if (g_zorder_timer_on) {
                KillTimer(hwnd, TIMER_ZORDER_SYNC);
                g_zorder_timer_on = 0;
            }
            KillTimer(hwnd, TIMER_RECT_SYNC);
            ChangeClipboardChain(hwnd, g_next_cb_viewer);
            g_next_cb_viewer = NULL;
            g_hwnd = NULL;
            PostQuitMessage(0);
        }
        return 0;
    }

    return DefWindowProcA(hwnd, msg, wp, lp);
}

/* ============================================================================
 * Command-Line Parsing
 * ============================================================================ */
static void parse_cmdline(const char *cmd) {
    const char *exe_start = cmd;
    const char *exe_end = cmd;
    if (*cmd == '"') {
        exe_start = ++cmd;
        while (*cmd && *cmd != '"') cmd++;
        exe_end = cmd;
        if (*cmd == '"') cmd++;
    } else {
        while (*cmd && *cmd != ' ' && *cmd != '\t') cmd++;
        exe_end = cmd;
    }
    for (const char *p = exe_start; p + 4 <= exe_end; p++) {
        char c0 = (p[0] >= 'A' && p[0] <= 'Z') ? (char)(p[0] + 32) : p[0];
        char c1 = (p[1] >= 'A' && p[1] <= 'Z') ? (char)(p[1] + 32) : p[1];
        char c2 = (p[2] >= 'A' && p[2] <= 'Z') ? (char)(p[2] + 32) : p[2];
        char c3 = (p[3] >= 'A' && p[3] <= 'Z') ? (char)(p[3] + 32) : p[3];
        if (c0 == 't' && c1 == 'e' && c2 == 'r' && c3 == 'm') {
            m_strcopy(g_app_name, sizeof(g_app_name), "term");
            break;
        }
        if (p + 7 <= exe_end && c0 == 'd' && c1 == 'i' && c2 == 's' && c3 == 'c') {
            char c4 = (p[4] >= 'A' && p[4] <= 'Z') ? (char)(p[4] + 32) : p[4];
            char c5 = (p[5] >= 'A' && p[5] <= 'Z') ? (char)(p[5] + 32) : p[5];
            char c6 = (p[6] >= 'A' && p[6] <= 'Z') ? (char)(p[6] + 32) : p[6];
            if (c4 == 'o' && c5 == 'r' && c6 == 'd') {
                m_strcopy(g_app_name, sizeof(g_app_name), "exec discord-portal");
                g_init_w = 1120;
                g_init_h = 720;
                break;
            }
        }
    }

    int pos_arg = 0;
    while (*cmd) {
        while (*cmd == ' ' || *cmd == '\t') cmd++;
        if (!*cmd) break;
        char tok[256];
        size_t n = 0;
        if (*cmd == '"') {
            cmd++;
            while (*cmd && *cmd != '"' && n + 1 < sizeof(tok)) tok[n++] = *cmd++;
            if (*cmd == '"') cmd++;
        } else {
            while (*cmd && *cmd != ' ' && *cmd != '\t' && n + 1 < sizeof(tok)) tok[n++] = *cmd++;
        }
        tok[n] = '\0';

        if (m_strstarts(tok, "host="))         m_strcopy(g_host_ip, sizeof(g_host_ip), tok + 5);
        else if (m_strstarts(tok, "port="))    g_host_port = (uint16_t)m_atoi(tok + 5);
        else if (m_strstarts(tok, "app="))     m_strcopy(g_app_name, sizeof(g_app_name), tok + 4);
        else if (m_strstarts(tok, "url="))     m_strcopy(g_app_url, sizeof(g_app_url), tok + 4);
        else if (m_strstarts(tok, "test="))    g_test_secs = m_atoi(tok + 5);
        else if (m_strstarts(tok, "noshm"))    g_force_noshm = 1;
        else if (m_strstarts(tok, "nostage3")) g_force_nostage3 = 1;
        else if (pos_arg == 0) {
            m_strcopy(g_app_name, sizeof(g_app_name), tok);
            pos_arg++;
        } else if (pos_arg == 1) {
            m_strcopy(g_app_url, sizeof(g_app_url), tok);
            pos_arg++;
        }
    }
}

/* ============================================================================
 * WinMain Entry Point (Zero CRT)
 * ============================================================================ */
void __stdcall WinMainCRTStartup(void) {
    g_hinst = GetModuleHandleA(NULL);
    OleInitialize(NULL);
    m_memset(g_wins, 0, sizeof(g_wins));
    for (uint16_t i = 0; i < MAX_PORTAL_WINS; i++) {
        g_wins[i].win_id         = i;
        g_wins[i].stage3_slot    = 0xFFFFu;
        g_wins[i].last_rx        = -32768;
        g_wins[i].last_ry        = -32768;
        g_wins[i].last_rvis      = 255;
        g_wins[i].last_win_state = 0xFFu;
        g_wins[i].win_focused    = -1;
        g_wins[i].last_mx        = -1;
        g_wins[i].last_my        = -1;
        g_wins[i].min_w          = 160;
        g_wins[i].min_h          = 120;
    }

    parse_cmdline(GetCommandLineA());

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        MessageBoxA(NULL, "Winsock 2 initialization failed.", "Portal98", MB_ICONERROR);
        ExitProcess(1);
    }

    InitializeCriticalSection(&g_fb_cs);
    InitializeCriticalSection(&g_send_cs);

    init_portal_shm();
    init_portal_cursors(g_hinst);

    WNDCLASSA wc;
    m_memset(&wc, 0, sizeof(wc));
    wc.style         = CS_OWNDC;
    wc.lpfnWndProc   = portal_wndproc;
    wc.hInstance     = g_hinst;
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hIcon         = LoadIconA(g_hinst, MAKEINTRESOURCEA(101));
    if (!wc.hIcon) wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
    wc.hbrBackground = NULL;
    wc.lpszClassName = PORTAL_WND_CLASS;
    RegisterClassA(&wc);

    uint16_t cw = g_init_w, ch = g_init_h;
    if (g_test_secs == 0) {
        load_saved_geometry(&g_init_x, &g_init_y, &cw, &ch, &g_init_max);
    }

    g_wins[0].in_use = 1;
    g_wins[0].want_w = cw;
    g_wins[0].want_h = ch;
    m_strcopy(g_wins[0].title, sizeof(g_wins[0].title), "Linux Browser [Portal]");
    if (g_app_name[0] == 't' && g_app_name[1] == 'e') {
        m_strcopy(g_wins[0].title, sizeof(g_wins[0].title), "Linux Terminal [Linux Portal]");
    } else if (m_strstarts(g_app_name, "discord") || m_strstarts(g_app_name, "exec discord")) {
        m_strcopy(g_wins[0].title, sizeof(g_wins[0].title), "Discord [Linux Portal]");
    }

    RECT wr = { 0, 0, (LONG)cw, (LONG)ch };
    AdjustWindowRect(&wr, WS_OVERLAPPEDWINDOW, FALSE);

    /* Create hidden controller HWND (WITHOUT WS_VISIBLE!):
     * - Under PFLAG_UNIFORM_WINS, stays permanently hidden (owns clipboard chain,
     *   WM_APP_* dispatch, WM_SETTINGCHANGE, session lifetime; never holds a slot).
     * - Under legacy Stage-1/2 fallback (g_uniform_wins == 0), shown on PMSG_WELCOME. */
    g_hwnd = CreateWindowExA(
        0,
        PORTAL_WND_CLASS,
        g_wins[0].title,
        WS_OVERLAPPEDWINDOW,
        g_init_x, g_init_y,
        wr.right - wr.left,
        wr.bottom - wr.top,
        NULL, NULL, g_hinst, (LPVOID)&g_wins[0]
    );
    if (!g_hwnd) {
        WSACleanup();
        ExitProcess(1);
    }
    g_wins[0].hwnd = g_hwnd;
    SetWindowLongA(g_hwnd, GWL_USERDATA, (LONG)(uintptr_t)&g_wins[0]);

    query_win98_workarea(&g_init_workarea);
    g_last_workarea = g_init_workarea;
    g_workarea_sent = 0;

    DWORD tid = 0;
    g_net_thread = CreateThread(NULL, 0, net_thread_proc, NULL, 0, &tid);

    /* #6: Omit TranslateMessage() so Win98 never injects WM_SYSCHAR / beeps on Alt chords! */
    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        DispatchMessageA(&msg);
    }

    g_closing = 1;
    EnterCriticalSection(&g_send_cs);
    if (g_sock != INVALID_SOCKET) {
        shutdown(g_sock, SD_BOTH);
        closesocket(g_sock);
        g_sock = INVALID_SOCKET;
    }
    LeaveCriticalSection(&g_send_cs);
    if (g_net_thread) {
        WaitForSingleObject(g_net_thread, 2000);
        CloseHandle(g_net_thread);
    }
    drain_app_msgs(NULL);

    EnterCriticalSection(&g_fb_cs);
    if (g_dib) {
        if (g_old_bmp) SelectObject(g_memdc, g_old_bmp);
        DeleteObject(g_dib);
    }
    if (g_memdc) DeleteDC(g_memdc);
    LeaveCriticalSection(&g_fb_cs);

    for (uint16_t i = 0; i < MAX_PORTAL_WINS; i++) {
        if (g_wins[i].stage3_slot < STAGE3_MAX_SLOTS) {
            clear_stage3_shm_slot(g_wins[i].stage3_slot, g_wins[i].stage3_epoch);
            g_wins[i].stage3_epoch = 0u;
        }
        if (g_wins[i].stage3_brush)   { DeleteObject(g_wins[i].stage3_brush); g_wins[i].stage3_brush = NULL; }
        free_stage3_tile(&g_wins[i]);
        if (g_wins[i].dyn_icon_small) { DestroyIcon(g_wins[i].dyn_icon_small); g_wins[i].dyn_icon_small = NULL; }
        if (g_wins[i].dyn_icon_big)   { DestroyIcon(g_wins[i].dyn_icon_big);   g_wins[i].dyn_icon_big   = NULL; }
    }
    if (g_custom_cursor)  { DestroyCursor(g_custom_cursor); g_custom_cursor = NULL; }
    if (g_own_hand_cur)   { DestroyCursor(g_own_hand_cur);  g_own_hand_cur  = NULL; }
    if (g_own_blank_cur)  { DestroyCursor(g_own_blank_cur); g_own_blank_cur = NULL; }
    if (g_gpu_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(g_gpu_handle);
        g_gpu_handle = INVALID_HANDLE_VALUE;
    }

    DeleteCriticalSection(&g_fb_cs);
    DeleteCriticalSection(&g_send_cs);
    WSACleanup();
    OleUninitialize();
    ExitProcess(0);
}
