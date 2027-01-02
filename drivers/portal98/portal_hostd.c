/*
 * portal_hostd.c - Stage-1 Linux-App-in-Win98SE Portal Host Daemon
 *
 * Listens strictly on 127.0.0.1:9898 (reachable from Win98 QEMU user-net at 10.0.2.2:9898).
 * Each Win98 portal98.exe window gets an isolated headless Xvfb display (:98..:107),
 * a lightweight frameless X11 WM (so Win98 provides the real native titlebar & resize border),
 * XShm fast capture + 32x32 dirty-tile RLE32 streaming, XTest mouse/wheel/keyboard injection,
 * live window title forwarding, and bidirectional clipboard sync.
 *
 * Build:
 *   gcc -O2 -Wall -Wextra -o portal-hostd portal_hostd.c -lX11 -lXext -lXtst -lXfixes -lpng -lz
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <locale.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/file.h>
#include <signal.h>
#include <time.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sched.h>
#include <linux/capability.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/XKBlib.h>
#include <X11/cursorfont.h>
#include <dlfcn.h>
#include <X11/keysym.h>
#include <X11/extensions/XShm.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xfixes.h>
#include <X11/extensions/shape.h>
#include <X11/extensions/sync.h>

#include <dirent.h>
#include <ctype.h>
#include "portal_proto.h"
#include "stage3_ipc.h"
#include "viotime_host.h"
#include "xwm_clipboard.h"

#define MAX_SLOTS        12
#define MAX_APP_WINS     16
#define MAX_TRACKED_WINS 256
#define BASE_DISPLAY     98
#define MAX_IN_FLIGHT    2

/* Motif WM hints bits (wlroots-exact) */
#define MWM_HINTS_DECORATIONS (1UL << 1)
#define MWM_DECOR_ALL         (1UL << 0)
#define MWM_DECOR_BORDER      (1UL << 1)
#define MWM_DECOR_TITLE       (1UL << 3)

static volatile sig_atomic_t g_stop = 0;
static uint8_t *g_ivshm = NULL;
static size_t   g_ivshm_size = 0;

static void init_portal_ivshm(void) {
    const char *path = getenv("PORTAL_SHM_PATH");
    if (!path || !path[0]) {
        if (access("/dev/shm/win98-portal-9898.shm", R_OK | W_OK) == 0) {
            path = "/dev/shm/win98-portal-9898.shm";
        } else if (access("/dev/shm/win98-portal.shm", R_OK | W_OK) == 0) {
            path = "/dev/shm/win98-portal.shm";
        } else {
            return;
        }
    }
    if (strcmp(path, "none") == 0) return;

    int fd = open(path, O_RDWR | O_CREAT, 0660);
    if (fd < 0) {
        fprintf(stderr, "[portal-hostd] WARN: cannot open IVSHMEM %s: %s (Stage-1 TCP fallback)\n",
                path, strerror(errno));
        return;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || (size_t)st.st_size < PORTAL_SHM_TOTAL_BYTES) {
        if (ftruncate(fd, (off_t)PORTAL_SHM_TOTAL_BYTES) != 0) {
            fprintf(stderr, "[portal-hostd] WARN: ftruncate %s failed: %s\n", path, strerror(errno));
            close(fd);
            return;
        }
    }
    void *p = mmap(NULL, PORTAL_SHM_TOTAL_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) {
        fprintf(stderr, "[portal-hostd] WARN: mmap %s failed: %s\n", path, strerror(errno));
        close(fd);
        return;
    }

    g_ivshm = (uint8_t *)p;
    g_ivshm_size = PORTAL_SHM_TOTAL_BYTES;

    /* Initialize root page & per-slot headers (leave pixel pages untouched/lazy on tmpfs) */
    memset(g_ivshm, 0, 4096u);
    for (uint32_t i = 0; i < PORTAL_SHM_SLOTS; i++) {
        memset(g_ivshm + PORTAL_SHM_SLOT_OFFSET + i * PORTAL_SHM_SLOT_STRIDE, 0, 4096u);
    }
    portal_shm_root_t *root = (portal_shm_root_t *)g_ivshm;
    root->version         = PORTAL_SHM_VERSION;
    root->num_slots       = PORTAL_SHM_SLOTS;
    root->slot_offset     = PORTAL_SHM_SLOT_OFFSET;
    root->slot_stride     = PORTAL_SHM_SLOT_STRIDE;
    root->pixel_offset    = PORTAL_SHM_PIX_OFFSET;
    root->max_pixel_bytes = PORTAL_SHM_MAX_PIX_BYTES;
    root->host_pid        = (uint32_t)getpid();
    __sync_synchronize();
    root->magic           = PORTAL_SHM_MAGIC;
    __sync_synchronize();

    /* Also initialize Stage-3 zero-latency IVSHMEM live rect page (#43) at +0x00F02000 */
    if (g_ivshm_size >= STAGE3_SHM_OFFSET + 4096u) {
        int locked = 0;
        for (;;) {
            if (flock(fd, LOCK_EX) == 0) {
                locked = 1;
                break;
            }
            if (errno != EINTR) break;
        }
        stage3_shm_page_t *s3p = (stage3_shm_page_t *)(g_ivshm + STAGE3_SHM_OFFSET);
        if (s3p->magic != STAGE3_SHM_MAGIC || s3p->version != STAGE3_SHM_VERSION) {
            s3p->magic = 0;
            __sync_synchronize();
            memset((void *)s3p, 0, 4096u);
            s3p->version   = STAGE3_SHM_VERSION;
            s3p->max_slots = STAGE3_MAX_SLOTS;
            __sync_synchronize();
            s3p->magic     = STAGE3_SHM_MAGIC;
            __sync_synchronize();
        }
        if (g_ivshm_size >= VIOTIME_SHM_OFFSET + 4096u) {
            viotime_publish_shm((volatile viotime_shm_t *)(g_ivshm + VIOTIME_SHM_OFFSET), "portal-hostd");
        }
        if (locked) {
            flock(fd, LOCK_UN);
        }
    }
    close(fd);

    fprintf(stderr, "[portal-hostd] Stage-2 Zero-Copy IVSHMEM ready: %s (%u MB, %u slots x %u KB)\n",
            path, (unsigned)(PORTAL_SHM_TOTAL_BYTES >> 20),
            (unsigned)PORTAL_SHM_SLOTS, (unsigned)(PORTAL_SHM_MAX_PIX_BYTES >> 10));
}

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

/* ============================================================================
 * Reliable TCP I/O, Non-Blocking Read Buffer & Write Buffer
 * ============================================================================ */
static int send_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    uint64_t deadline = 0;
    while (len > 0) {
        ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                uint64_t now = now_ms();
                if (deadline == 0) deadline = now + 5000ULL;
                if (now >= deadline) return -1;
                struct pollfd pfd = { .fd = fd, .events = POLLOUT };
                int rem = (int)(deadline - now);
                if (rem > 250) rem = 250;
                int pr = poll(&pfd, 1, rem);
                if (pr < 0 && errno != EINTR) return -1;
                if (pr > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) return -1;
                continue;
            }
            return -1;
        }
        if (n == 0) return -1;
        p += n;
        len -= (size_t)n;
        deadline = 0;
    }
    return 0;
}

static int recv_all(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    while (len > 0) {
        ssize_t n = recv(fd, p, len, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

typedef struct rbuf {
    uint8_t *data;
    size_t   len;
    size_t   head;
    size_t   cap;
} rbuf_t;

static int rbuf_reserve(rbuf_t *rb, size_t need_total) {
    if (need_total <= rb->cap) return 0;
    size_t max_cap = sizeof(portal_hdr_t) + PORTAL_MAX_MSG_LEN + 4096u;
    if (need_total > max_cap) return -1;
    size_t ncap = rb->cap ? rb->cap * 2u : 65536u;
    while (ncap < need_total) {
        ncap *= 2u;
        if (ncap > max_cap) {
            ncap = max_cap;
            break;
        }
    }
    uint8_t *nd = (uint8_t *)realloc(rb->data, ncap);
    if (!nd) return -1;
    rb->data = nd;
    rb->cap = ncap;
    return 0;
}

static void rbuf_compact(rbuf_t *rb) {
    if (rb->head == 0) return;
    if (rb->head >= rb->len) {
        rb->head = 0;
        rb->len = 0;
    } else {
        size_t rem = rb->len - rb->head;
        memmove(rb->data, rb->data + rb->head, rem);
        rb->head = 0;
        rb->len = rem;
    }
}

typedef struct wbuf {
    uint8_t *data;
    size_t   len;
    size_t   cap;
} wbuf_t;

static int wbuf_reserve(wbuf_t *wb, size_t add) {
    if (add > SIZE_MAX - wb->len) return -1;
    if (wb->len + add <= wb->cap) return 0;
    size_t ncap = wb->cap ? wb->cap * 2u : 262144u;
    while (ncap < wb->len + add) {
        if (ncap > SIZE_MAX / 2u) {
            ncap = wb->len + add;
            break;
        }
        ncap *= 2u;
    }
    uint8_t *nd = (uint8_t *)realloc(wb->data, ncap);
    if (!nd) return -1;
    wb->data = nd;
    wb->cap  = ncap;
    return 0;
}

static void wbuf_append(wbuf_t *wb, const void *p, size_t n) {
    if (n == 0) return;
    if (wbuf_reserve(wb, n) != 0) return;
    memcpy(wb->data + wb->len, p, n);
    wb->len += n;
}

static void wbuf_append_msg_w(wbuf_t *wb, uint16_t type, uint16_t win_id, const void *payload, uint32_t len) {
    if (wbuf_reserve(wb, sizeof(portal_hdr_t) + (size_t)len) != 0) return;
    portal_hdr_t hdr;
    hdr.magic = PORTAL_MAGIC;
    hdr.type  = type;
    hdr.flags = win_id;
    hdr.len   = len;
    wbuf_append(wb, &hdr, sizeof(hdr));
    if (len > 0 && payload) wbuf_append(wb, payload, len);
}

static void wbuf_append_msg(wbuf_t *wb, uint16_t type, const void *payload, uint32_t len) {
    wbuf_append_msg_w(wb, type, 0u, payload, len);
}

static int wbuf_flush(wbuf_t *wb, int fd) {
    int rc = 0;
    if (wb->len > 0) {
        rc = send_all(fd, wb->data, wb->len);
        wb->len = 0;
    }
    if (wb->cap > 524288u) {
        uint8_t *shrunk = (uint8_t *)realloc(wb->data, 262144u);
        if (shrunk) {
            wb->data = shrunk;
            wb->cap  = 262144u;
        }
    }
    return rc;
}

/* ============================================================================
 * Universal AT Set-1 Scancode (+ E0 Extended) -> Linux evdev Keycode Table (#6)
 * Preserves exact physical keys (RShift, RCtrl, RAlt/AltGr, OEM102, Numpad,
 * Pause, PrintScreen, international layouts) without US-only VK translation!
 * ============================================================================ */
static const uint8_t k_xt_to_evdev[128] = {
    [0x01] = 1,   /* ESC */
    [0x02] = 2,   [0x03] = 3,   [0x04] = 4,   [0x05] = 5,   [0x06] = 6,
    [0x07] = 7,   [0x08] = 8,   [0x09] = 9,   [0x0A] = 10,  [0x0B] = 11,
    [0x0C] = 12,  /* MINUS */
    [0x0D] = 13,  /* EQUAL */
    [0x0E] = 14,  /* BACKSPACE */
    [0x0F] = 15,  /* TAB */
    [0x10] = 16,  [0x11] = 17,  [0x12] = 18,  [0x13] = 19,  [0x14] = 20,
    [0x15] = 21,  [0x16] = 22,  [0x17] = 23,  [0x18] = 24,  [0x19] = 25,
    [0x1A] = 26,  /* LEFTBRACE */
    [0x1B] = 27,  /* RIGHTBRACE */
    [0x1C] = 28,  /* ENTER */
    [0x1D] = 29,  /* LEFTCTRL */
    [0x1E] = 30,  [0x1F] = 31,  [0x20] = 32,  [0x21] = 33,  [0x22] = 34,
    [0x23] = 35,  [0x24] = 36,  [0x25] = 37,  [0x26] = 38,
    [0x27] = 39,  /* SEMICOLON */
    [0x28] = 40,  /* APOSTROPHE */
    [0x29] = 41,  /* GRAVE */
    [0x2A] = 42,  /* LEFTSHIFT */
    [0x2B] = 43,  /* BACKSLASH */
    [0x2C] = 44,  [0x2D] = 45,  [0x2E] = 46,  [0x2F] = 47,  [0x30] = 48,
    [0x31] = 49,  [0x32] = 50,
    [0x33] = 51,  /* COMMA */
    [0x34] = 52,  /* DOT */
    [0x35] = 53,  /* SLASH */
    [0x36] = 54,  /* RIGHTSHIFT */
    [0x37] = 55,  /* KPASTERISK */
    [0x38] = 56,  /* LEFTALT */
    [0x39] = 57,  /* SPACE */
    [0x3A] = 58,  /* CAPSLOCK */
    [0x3B] = 59,  [0x3C] = 60,  [0x3D] = 61,  [0x3E] = 62,  [0x3F] = 63,
    [0x40] = 64,  [0x41] = 65,  [0x42] = 66,  [0x43] = 67,  [0x44] = 68,
    [0x45] = 69,  /* NUMLOCK (or Pause when PKEY_PAUSE set) */
    [0x46] = 70,  /* SCROLLLOCK */
    [0x47] = 71,  [0x48] = 72,  [0x49] = 73,  [0x4A] = 74,
    [0x4B] = 75,  [0x4C] = 76,  [0x4D] = 77,  [0x4E] = 78,
    [0x4F] = 79,  [0x50] = 80,  [0x51] = 81,  [0x52] = 82,  [0x53] = 83,
    [0x54] = 99,  /* SYSRQ */
    [0x56] = 86,  /* 102ND (ISO <>) */
    [0x57] = 87,  /* F11 */
    [0x58] = 88,  /* F12 */
    [0x64] = 183, [0x65] = 184, [0x66] = 185, [0x67] = 186, /* F13-F16 */
    [0x68] = 187, [0x69] = 188, [0x6A] = 189, [0x6B] = 190, /* F17-F20 */
    [0x70] = 93,  /* KATAKANAHIRAGANA */
    [0x73] = 89,  /* RO */
    [0x79] = 92,  /* HENKAN */
    [0x7B] = 94,  /* MUHENKAN */
    [0x7D] = 124, /* YEN */
};

static const uint8_t k_xt_ext_to_evdev[128] = {
    [0x1C] = 96,  /* KPENTER */
    [0x1D] = 97,  /* RIGHTCTRL */
    [0x35] = 98,  /* KPSLASH */
    [0x37] = 99,  /* SYSRQ / PRINTSCREEN */
    [0x38] = 100, /* RIGHTALT / ALTGR */
    [0x45] = 69,  /* NUMLOCK (Win9x sometimes marks NumLock extended!) */
    [0x46] = 119, /* PAUSE / BREAK */
    [0x47] = 102, /* HOME */
    [0x48] = 103, /* UP */
    [0x49] = 104, /* PAGEUP */
    [0x4B] = 105, /* LEFT */
    [0x4D] = 106, /* RIGHT */
    [0x4F] = 107, /* END */
    [0x50] = 108, /* DOWN */
    [0x51] = 109, /* PAGEDOWN */
    [0x52] = 110, /* INSERT */
    [0x53] = 111, /* DELETE */
    [0x5B] = 125, /* LEFTMETA */
    [0x5C] = 126, /* RIGHTMETA */
    [0x5D] = 127, /* COMPOSE / MENU */
    [0x10] = 165, /* PREVIOUSSONG */
    [0x19] = 163, /* NEXTSONG */
    [0x20] = 113, /* MUTE */
    [0x22] = 164, /* PLAYPAUSE */
    [0x24] = 166, /* STOPCD */
    [0x2E] = 114, /* VOLUMEDOWN */
    [0x30] = 115, /* VOLUMEUP */
    [0x6A] = 158, /* BACK */
    [0x69] = 159, /* FORWARD */
};

/* Fallback Win32 VK_* -> X11 KeySym Mapper (only when scancode == 0) */
static KeySym vk_to_keysym(uint16_t vk, uint32_t flags) {
    int ext = (flags & PKEY_EXTENDED) != 0;
    if (vk >= 'A' && vk <= 'Z') return XK_a + (vk - 'A');
    if (vk >= '0' && vk <= '9') return XK_0 + (vk - '0');
    if (vk >= 0x70 && vk <= 0x7B) return XK_F1 + (vk - 0x70);
    if (vk >= 0x60 && vk <= 0x69) return XK_KP_0 + (vk - 0x60);

    switch (vk) {
    case 0x08: return XK_BackSpace;
    case 0x09: return XK_Tab;
    case 0x0D: return ext ? XK_KP_Enter : XK_Return;
    case 0x10: return XK_Shift_L;
    case 0xA0: return XK_Shift_L;
    case 0xA1: return XK_Shift_R;
    case 0x11: return ext ? XK_Control_R : XK_Control_L;
    case 0xA2: return XK_Control_L;
    case 0xA3: return XK_Control_R;
    case 0x12: return ext ? XK_Alt_R : XK_Alt_L;
    case 0xA4: return XK_Alt_L;
    case 0xA5: return XK_Alt_R;
    case 0x13: return XK_Pause;
    case 0x14: return XK_Caps_Lock;
    case 0x1B: return XK_Escape;
    case 0x20: return XK_space;
    case 0x21: return XK_Page_Up;
    case 0x22: return XK_Page_Down;
    case 0x23: return XK_End;
    case 0x24: return XK_Home;
    case 0x25: return XK_Left;
    case 0x26: return XK_Up;
    case 0x27: return XK_Right;
    case 0x28: return XK_Down;
    case 0x2D: return XK_Insert;
    case 0x2E: return XK_Delete;
    case 0x5B: return XK_Super_L;
    case 0x5C: return XK_Super_R;
    case 0x5D: return XK_Menu;
    case 0x6A: return XK_KP_Multiply;
    case 0x6B: return XK_KP_Add;
    case 0x6D: return XK_KP_Subtract;
    case 0x6E: return XK_KP_Decimal;
    case 0x6F: return XK_KP_Divide;
    case 0x90: return XK_Num_Lock;
    case 0x91: return XK_Scroll_Lock;
    /* US OEM punctuation */
    case 0xBA: return XK_semicolon;
    case 0xBB: return XK_equal;
    case 0xBC: return XK_comma;
    case 0xBD: return XK_minus;
    case 0xBE: return XK_period;
    case 0xBF: return XK_slash;
    case 0xC0: return XK_grave;
    case 0xDB: return XK_bracketleft;
    case 0xDC: return XK_backslash;
    case 0xDD: return XK_bracketright;
    case 0xDE: return XK_apostrophe;
    default:   return NoSymbol;
    }
}

/* ============================================================================
 * Fast 32-bit RLE Encoder for 32x32 Tiles
 * ============================================================================ */
static size_t encode_rle32(const uint32_t *src, size_t npx, uint32_t *dst, size_t max_dwords) {
    size_t i = 0, o = 0;
    while (i < npx) {
        uint32_t v = src[i];
        size_t run = 1;
        while (i + run < npx && src[i + run] == v && run < 0x7FFFFFFFu) run++;
        if (run >= 3) {
            if (o + 2 > max_dwords) return 0;
            dst[o++] = 0x80000000u | (uint32_t)run;
            dst[o++] = v;
            i += run;
        } else {
            size_t lit_start = i;
            size_t lit_len = 0;
            while (i < npx) {
                /* Stop literal run if a >=3 repeat starts here */
                if (i + 2 < npx && src[i] == src[i + 1] && src[i] == src[i + 2]) break;
                i++;
                lit_len++;
            }
            if (o + 1 + lit_len > max_dwords) return 0;
            dst[o++] = (uint32_t)lit_len;
            memcpy(&dst[o], &src[lit_start], lit_len * sizeof(uint32_t));
            o += lit_len;
        }
    }
    return o * sizeof(uint32_t);
}

/* ============================================================================
 * Per-Window & Per-Session State (Authoritative Wave 4 Rootless XWM!)
 * ============================================================================ */
typedef struct tracked_xwin {
    int           in_use;
    Window        xwin;
    int           override_redirect;
    int           input_only;
    int           mapped;
    int           lazy_or_deferred;  /* < 4x4 O-R window awaiting ConfigureNotify >= 2x2 */
    int           win_id;            /* -1 if unbound, else 0..MAX_APP_WINS-1 */
    int16_t       x, y;
    uint16_t      w, h;
    uint64_t      wl_serial;         /* WL_SURFACE_SERIAL (xwayland-shell-v1) */
    uint32_t      wl_surf_id;        /* Fallback WL_SURFACE_ID */
} tracked_xwin_t;

typedef struct portal_xwin {
    int           in_use;
    uint16_t      win_id;            /* uniform_wins: 1..15; legacy: 0=main, 1..15=subwin */
    uint16_t      parent_win_id;
    Window        xwin;
    Window        client_leader;     /* Cached WM_CLIENT_LEADER */
    int           s3_slot;           /* Dynamically bound Stage-3 GPU slot (-1 if unbound) */
    uint32_t      stage3_epoch;      /* Host-assigned monotonic slot epoch token (IVSHMEM v2) */
    uint8_t       slot_ready;        /* 1 once first GPU/SHM frame committed for this slot/epoch */
    uint32_t      key_rgb;
    uint64_t      wl_serial;         /* WL_SURFACE_SERIAL (xwayland-shell-v1) */
    uint32_t      wl_surf_id;        /* Fallback WL_SURFACE_ID */
    uint64_t      bound_serial;      /* Already bound serial in win98-compositor */
    uint32_t      bound_surf_id;     /* Already bound surf_id in win98-compositor */
    int           override_redirect; /* True X11 override_redirect attribute */
    int           is_popup;          /* override_redirect OR popup _NET_WM_WINDOW_TYPE */
    int           is_transient;      /* WM_TRANSIENT_FOR / dialog / utility */
    int           is_csd;            /* Motif/GTK/Splash borderless CSD */
    int           self_moveresize;   /* Client handles _NET_WM_MOVERESIZE (no 5px edge steal) */
    int           sent_moveresize;   /* Observed _NET_WM_MOVERESIZE from this window */
    int           no_resize;         /* min == max in WM_NORMAL_HINTS */
    int           clickthrough;      /* Empty XShape ShapeInput */
    int           csd_sent;
    int           opened_on_guest;   /* PMSG_SUBWIN_OPEN / PMSG_SLOT_UPDATE already sent */
    int           mapped;
    int16_t       x, y;              /* Desktop screen coords (= X11 rootless coords!) */
    uint16_t      w, h;
    uint16_t      min_w, min_h;
    uint8_t       visible;
    uint8_t       focused;
    uint8_t       max_horz;          /* Independent _NET_WM_STATE_MAXIMIZED_HORZ */
    uint8_t       max_vert;          /* Independent _NET_WM_STATE_MAXIMIZED_VERT */
    uint8_t       is_maximized;
    uint8_t       is_minimized;
    uint8_t       min_req_pending;   /* Deduplicate back-to-back WM_CHANGE_STATE(IconicState) */
    uint8_t       is_fullscreen;
    uint8_t       last_urgent;
    int           wm_hints_input;    /* ICCCM §4.1.7 InputHint (default 1) */
    int           proto_delete;      /* WM_DELETE_WINDOW */
    int           proto_take_focus;  /* WM_TAKE_FOCUS */
    int           proto_sync_request;/* _NET_WM_SYNC_REQUEST */
    int           close_req_pending;

    /* Sommelier-style single-in-flight configure barrier */
    uint32_t      configure_serial;
    uint32_t      inflight_serial;
    uint32_t      host_geom_serial;  /* Dedicated monotonic host -> guest PMSG_SUBWIN_GEOM serial */
    bool          configure_in_flight;
    uint64_t      configure_sent_ms;
    uint16_t      inflight_w, inflight_h;
    int16_t       pending_x, pending_y;
    uint16_t      pending_w, pending_h;
    bool          has_pending_resize;
    XSyncCounter  sync_counter;
    XSyncAlarm    sync_alarm;
    uint64_t      sync_val;
    uint64_t      inflight_sync_val;

    /* Cached size hints & input shape */
    portal_size_hints_t size_hints;
    uint64_t      last_size_hints_hash;
    int           size_hints_sent;
    uint64_t      last_shape_hash;
    int           shape_sent;

    char          last_title[256];
    uint64_t      last_icon_small_hash;
    uint64_t      last_icon_big_hash;
    int           icon_sent_once;
} portal_xwin_t;

typedef struct session {
    int        sock;
    int        disp_num;
    char       disp_str[16];
    pid_t      xvfb_pid;
    pid_t      app_pid;

    Display   *dpy;
    Window     root;
    Window     wm_check_win;
    Window     no_focus_window;
    Atom       atom_wm_s0;
    Atom       atom_net_wm_cm_s0;
    Atom       atom_portal_time_prop;
    Atom       atom_net_wm_name;
    Atom       atom_utf8_string;
    Atom       atom_wm_protocols;
    Atom       atom_wm_delete;
    Atom       atom_wm_take_focus;
    Atom       atom_wm_client_leader;
    Atom       atom_clipboard;
    Atom       atom_net_supported;
    Atom       atom_net_supporting_wm_check;
    Atom       atom_net_client_list;
    Atom       atom_net_client_list_stacking;
    Atom       atom_net_wm_icon;
    Atom       atom_net_wm_state;
    Atom       atom_net_wm_state_focused;
    Atom       atom_net_wm_state_fullscreen;
    Atom       atom_net_wm_state_attention;
    Atom       atom_net_wm_state_max_horz;
    Atom       atom_net_wm_state_max_vert;
    Atom       atom_net_wm_state_hidden;
    Atom       atom_net_wm_moveresize;
    Atom       atom_net_wm_allowed_actions;
    Atom       atom_net_wm_act_move;
    Atom       atom_net_wm_act_resize;
    Atom       atom_net_wm_act_minimize;
    Atom       atom_net_wm_act_max_horz;
    Atom       atom_net_wm_act_max_vert;
    Atom       atom_net_wm_act_fullscreen;
    Atom       atom_net_wm_act_close;
    Atom       atom_net_close_window;
    Atom       atom_net_active_window;
    Atom       atom_net_workarea;
    Atom       atom_net_desktop_geometry;
    Atom       atom_net_frame_extents;
    Atom       atom_net_wm_sync_request;
    Atom       atom_net_wm_sync_request_counter;
    Atom       atom_gtk_frame_extents;
    Atom       atom_net_wm_window_type;
    Atom       atom_net_wm_window_type_normal;
    Atom       atom_net_wm_window_type_dialog;
    Atom       atom_net_wm_window_type_utility;
    Atom       atom_net_wm_window_type_menu;
    Atom       atom_net_wm_window_type_popup_menu;
    Atom       atom_net_wm_window_type_dropdown;
    Atom       atom_net_wm_window_type_tooltip;
    Atom       atom_net_wm_window_type_combo;
    Atom       atom_net_wm_window_type_dnd;
    Atom       atom_net_wm_window_type_notification;
    Atom       atom_net_wm_window_type_splash;
    Atom       atom_motif_wm_hints;
    Atom       atom_wm_change_state;
    Atom       atom_wm_state;
    Atom       atom_wl_surface_serial;
    Atom       atom_wl_surface_id;

    /* Cross-OS Drag-and-Drop (X11 XDND v5 <-> Win98 CF_HDROP, #25) */
    Atom       atom_xdnd_aware;
    Atom       atom_xdnd_proxy;
    Atom       atom_xdnd_enter;
    Atom       atom_xdnd_position;
    Atom       atom_xdnd_status;
    Atom       atom_xdnd_drop;
    Atom       atom_xdnd_finished;
    Atom       atom_xdnd_leave;
    Atom       atom_xdnd_selection;
    Atom       atom_xdnd_action_copy;
    Atom       atom_text_uri_list;
    Atom       atom_text_plain;
    Atom       atom_targets;
    Atom       atom_portal_dnd_prop;
    Window     dnd_win;
    Window     dnd_drop_target;
    int        dnd_drop_state;       /* 0=idle, 1=wait_status, 2=dropped_wait_finish */
    uint64_t   dnd_drop_ts_ms;
    char      *dnd_uri_list;
    size_t     dnd_uri_len;
    Window     dnd_linux_owner;      /* non-None while Linux app owns XdndSelection */
    int        dnd_out_requested;
    int        mouse_left_down;

    /* Per-session broker control socket (#39/#22) */
    int        broker_fd;
    char       broker_sock_path[128];
    char       broker_info_path[128];
    char       term_sock_path[128];     /* portal-term live VTE control socket (0600) */
    int        term_evt_fd;             /* AF_UNIX SOCK_DGRAM receiving SCROLL/CTXMENU events */
    char       term_evt_sock_path[128];
    char       app_norm[256];
    char       browser_profile[512]; /* Chromium --user-data-dir (or Falkon --profile name) */
    int        browser_is_falkon;    /* 1 if explicitly running Falkon or fallback */

    uint16_t   cur_w;                /* Main window client size (Stage-1/2 or default) */
    uint16_t   cur_h;
    uint16_t   screen_w;             /* Rootless X11 virtual desktop size (= Win98 res) */
    uint16_t   screen_h;
    int        has_workarea;         /* True once PMSG_WORKAREA received from portal98.exe */
    int16_t    wa_left;
    int16_t    wa_top;
    int16_t    wa_right;
    int16_t    wa_bottom;
    int        uniform_wins;         /* Wave 4 PFLAG_UNIFORM_WINS active (wins[0] unused!) */
    int        full_redraw;

    /* Lightweight CreateNotify table for EVERY root child + active window table (1..15) */
    tracked_xwin_t tracked[MAX_TRACKED_WINS];
    portal_xwin_t  wins[MAX_APP_WINS];
    Window         stack_order[MAX_APP_WINS]; /* bottom -> top managed-only stacking order */
    int            stack_count;

    int           xfixes_avail;
    int           xfixes_ev_base;
    int           xshape_avail;
    int           xshape_ev_base;
    int           xshape_err_base;
    int           xsync_avail;
    int           xsync_ev_base;
    int           xsync_err_base;
    unsigned long last_cursor_serial;
    uint8_t       last_cursor_shape;
    uint64_t      last_cursor_hash;
    struct {
        uint64_t hash;
        uint8_t  shape;
    } cursor_hashes[2048];
    int           cursor_hash_count;

    /* Universal keyboard state tracking (#6) */
    int           evdev_keymap_ok;
    uint8_t       key_down[256];

    /* Native X11 ICCCM CLIPBOARD state machine (xwm_clipboard.c) */
    xwm_clipboard_t *clip;

    XImage          *shm_img;
    XShmSegmentInfo  shm_info;
    int              shm_attached;
    uint32_t        *prev_fb;
    size_t           prev_fb_px;

    uint32_t   frame_seq;
    uint32_t   acked_seq;
    wbuf_t     wb;
    rbuf_t     rb;

    /* Stage-2 Zero-Copy IVSHMEM state */
    int                use_shm;
    uint32_t           shm_slot_idx;
    portal_shm_slot_t *shm_slot;
    uint32_t          *shm_pixels;
    uint64_t           tcp_bytes_sent;
    uint64_t           stats_t0;
    uint32_t           stats_frames;

    /* Stage-3 GPU-to-GPU DMA-BUF Chroma-Key Compositor state */
    int                use_stage3;
    int                s3_fd;
    int                s3_client_id;
    uint32_t           s3_req_seq;
    int                slot_idx;
    uint32_t           early_ready_epoch[STAGE3_MAX_SLOTS];

    /* Stage-3 drag-handoff mouse-bounce guard & active XTest button tracking */
    uint32_t           xtest_btn_mask;
    uint64_t           ignore_guest_mouse_until_ms;
} session_t;

/* Forward declarations */
static void handle_stage3_event(session_t *s, const stage3_ctrl_msg_t *ev);
static void utf8_to_win98_cp1252(const char *src, char *dst, size_t dstsz);
static void fetch_window_title_cp1252(session_t *s, Window w, char *out, size_t outsz);
static void check_and_send_title_w(session_t *s, portal_xwin_t *pw);
static void dnd_handle_linux_uris(session_t *s, Atom prop);
static Time wm_server_time(session_t *s);
static int win_has_window_type(session_t *s, Window w, Atom target);

/* ============================================================================
 * Stage-3 Compositor Unix Control Socket Helpers (SCM_RIGHTS Wayland handoff)
 * ============================================================================ */
static int stage3_connect(void) {
    const char *path = getenv("PORTAL_COMPOSITOR_SOCK");
    if (!path || !path[0]) path = STAGE3_DEFAULT_SOCK;
    if (strcmp(path, "none") == 0) return -1;

    int fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (fd < 0) return -1;

    struct sockaddr_un un;
    memset(&un, 0, sizeof(un));
    un.sun_family = AF_UNIX;
    snprintf(un.sun_path, sizeof(un.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&un, sizeof(un)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int stage3_send(int fd, const stage3_ctrl_msg_t *msg, int attach_fd) {
    if (fd < 0) return -1;
    struct iovec iov = { .iov_base = (void *)msg, .iov_len = sizeof(*msg) };
    struct msghdr mh;
    memset(&mh, 0, sizeof(mh));
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;

    char cbuf[CMSG_SPACE(sizeof(int))];
    if (attach_fd >= 0) {
        memset(cbuf, 0, sizeof(cbuf));
        mh.msg_control = cbuf;
        mh.msg_controllen = sizeof(cbuf);
        struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type  = SCM_RIGHTS;
        cm->cmsg_len   = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cm), &attach_fd, sizeof(int));
    }
    ssize_t n = sendmsg(fd, &mh, MSG_NOSIGNAL);
    return (n == (ssize_t)sizeof(*msg)) ? 0 : -1;
}

/* Synchronous SEQPACKET RPC to win98-compositor (safely dispatches any interleaved S3EVT_*) */
static int stage3_call_sync(session_t *s, stage3_ctrl_msg_t *msg, int attach_fd,
                            stage3_ctrl_reply_t *out_rep) {
    if (s->s3_fd < 0) return -1;
    uint32_t rid = ++s->s3_req_seq;
    if (rid == 0) rid = ++s->s3_req_seq;
    msg->req_id = rid;
    if (stage3_send(s->s3_fd, msg, attach_fd) != 0) return -1;

    uint64_t deadline = now_ms() + 1500ULL;
    while (now_ms() < deadline) {
        struct pollfd pfd = { .fd = s->s3_fd, .events = POLLIN };
        int rem = (int)(deadline - now_ms());
        if (rem < 1) rem = 1;
        int pr = poll(&pfd, 1, rem);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (pr == 0) break;
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return -1;

        uint8_t buf[256];
        ssize_t n = recv(s->s3_fd, buf, sizeof(buf), 0);
        if (n <= 0) return -1;
        if (n == (ssize_t)sizeof(stage3_ctrl_reply_t)) {
            const stage3_ctrl_reply_t *rep = (const stage3_ctrl_reply_t *)buf;
            if (rep->magic == STAGE3_REPLY_MAGIC && rep->req_id == rid) {
                if (out_rep) *out_rep = *rep;
                return 0;
            }
        } else if (n == (ssize_t)sizeof(stage3_ctrl_msg_t)) {
            const stage3_ctrl_msg_t *ev = (const stage3_ctrl_msg_t *)buf;
            if (ev->magic == STAGE3_CTRL_MAGIC) {
                handle_stage3_event(s, ev);
            }
        }
    }
    return -1;
}

static int is_internal_xwin(const session_t *s, Window w) {
    if (w == None || w == s->root || w == s->wm_check_win ||
        w == s->no_focus_window || w == s->dnd_win) {
        return 1;
    }
    if (s->clip && w == xwm_clip_window(s->clip)) {
        return 1;
    }
    return 0;
}

static Time wm_server_time(session_t *s) {
    if (!s || !s->dpy || s->no_focus_window == None || s->atom_portal_time_prop == None) {
        return CurrentTime;
    }
    return xwm_clip_get_server_time(s->dpy, s->no_focus_window, s->atom_portal_time_prop);
}

static tracked_xwin_t *find_tracked_xwin(session_t *s, Window xw) {
    if (xw == None) return NULL;
    for (int i = 0; i < MAX_TRACKED_WINS; i++) {
        if (s->tracked[i].in_use && s->tracked[i].xwin == xw) {
            return &s->tracked[i];
        }
    }
    return NULL;
}

static tracked_xwin_t *ensure_tracked_xwin(session_t *s, Window xw, int override_redirect) {
    if (is_internal_xwin(s, xw)) return NULL;
    tracked_xwin_t *tw = find_tracked_xwin(s, xw);
    if (tw) {
        if (override_redirect >= 0) tw->override_redirect = override_redirect;
        return tw;
    }
    int free_idx = -1;
    for (int i = 0; i < MAX_TRACKED_WINS; i++) {
        if (!s->tracked[i].in_use) {
            free_idx = i;
            break;
        }
    }
    if (free_idx < 0) {
        /* Evict an unmapped, unbound stale helper entry if table is ever saturated */
        for (int i = 0; i < MAX_TRACKED_WINS; i++) {
            if (s->tracked[i].in_use && !s->tracked[i].mapped && s->tracked[i].win_id < 0) {
                free_idx = i;
                break;
            }
        }
    }
    if (free_idx < 0) return NULL;
    tw = &s->tracked[free_idx];
    memset(tw, 0, sizeof(*tw));
    tw->in_use            = 1;
    tw->xwin              = xw;
    tw->override_redirect = (override_redirect > 0) ? 1 : 0;
    tw->win_id            = -1;
    return tw;
}

static void remove_tracked_xwin(session_t *s, Window xw) {
    tracked_xwin_t *tw = find_tracked_xwin(s, xw);
    if (tw) {
        memset(tw, 0, sizeof(*tw));
        tw->win_id = -1;
    }
}

static portal_xwin_t *find_xwin_by_xid(session_t *s, Window xw) {
    if (xw == None) return NULL;
    int start = s->uniform_wins ? 1 : 0;
    for (int i = start; i < MAX_APP_WINS; i++) {
        if (s->wins[i].in_use && s->wins[i].xwin == xw) return &s->wins[i];
    }
    return NULL;
}

static portal_xwin_t *find_xwin_by_id(session_t *s, uint16_t win_id) {
    if (win_id >= MAX_APP_WINS) return NULL;
    if (s->uniform_wins && win_id == 0) return NULL;
    if (!s->wins[win_id].in_use) return NULL;
    return &s->wins[win_id];
}

static portal_xwin_t *find_primary_managed_win(session_t *s) {
    int start = s->uniform_wins ? 1 : 0;
    for (int i = start; i < MAX_APP_WINS; i++) {
        if (s->wins[i].in_use && !s->wins[i].is_popup && s->wins[i].focused && s->wins[i].xwin != None) {
            return &s->wins[i];
        }
    }
    for (int j = s->stack_count - 1; j >= 0; j--) {
        portal_xwin_t *pw = find_xwin_by_xid(s, s->stack_order[j]);
        if (pw && !pw->is_popup) return pw;
    }
    for (int i = start; i < MAX_APP_WINS; i++) {
        if (s->wins[i].in_use && !s->wins[i].is_popup && s->wins[i].xwin != None) {
            return &s->wins[i];
        }
    }
    return NULL;
}

static portal_xwin_t *alloc_subwin(session_t *s, Window xw, int is_popup, int is_transient,
                                   uint16_t parent_id) {
    for (int i = 1; i < MAX_APP_WINS; i++) {
        if (!s->wins[i].in_use) {
            portal_xwin_t *pw = &s->wins[i];
            memset(pw, 0, sizeof(*pw));
            pw->in_use         = 1;
            pw->win_id         = (uint16_t)i;
            pw->parent_win_id  = parent_id;
            pw->xwin           = xw;
            pw->s3_slot        = -1;
            pw->is_popup       = is_popup;
            pw->is_transient   = is_transient;
            pw->visible        = 1;
            pw->wm_hints_input = 1; /* ICCCM default: Passive input model */
            return pw;
        }
    }
    return NULL;
}

static void send_stage3_set_rect(session_t *s, const portal_xwin_t *pw) {
    if (!s->use_stage3 || s->s3_fd < 0 || !pw || pw->s3_slot < 0) return;
    stage3_ctrl_msg_t cm;
    memset(&cm, 0, sizeof(cm));
    cm.magic   = STAGE3_CTRL_MAGIC;
    cm.cmd     = S3CMD_SET_RECT;
    cm.slot    = (uint16_t)pw->s3_slot;
    cm.x       = pw->x;
    cm.y       = pw->y;
    cm.w       = pw->w;
    cm.h       = pw->h;
    cm.visible = pw->visible ? 1u : 0u;
    cm.key_g   = (uint8_t)((pw->is_popup ? S3F_POPUP : 0u) | (pw->focused ? S3F_FOCUSED : 0u));
    stage3_send(s->s3_fd, &cm, -1);
}

/* Direct absolute pointer positioning for Stage-1/2 Xvfb and unfocused Stage-3 click activation */
static void inject_abs_pointer(session_t *s, int rx, int ry) {
    if (!s->dpy || s->root == None) return;
    int max_x = (s->screen_w > 0) ? ((int)s->screen_w - 1) : 1599;
    int max_y = (s->screen_h > 0) ? ((int)s->screen_h - 1) : 1199;
    if (rx < 0) rx = 0;
    if (rx > max_x) rx = max_x;
    if (ry < 0) ry = 0;
    if (ry > max_y) ry = max_y;
    XTestFakeMotionEvent(s->dpy, 0, rx, ry, CurrentTime);
}

static void inject_x11_btn(session_t *s, unsigned int btn, int down) {
    if (!s->dpy || btn < 1u || btn > 9u) return;
    if (down) {
        s->xtest_btn_mask |= (1u << btn);
    } else {
        s->xtest_btn_mask &= ~(1u << btn);
    }
    XTestFakeButtonEvent(s->dpy, btn, down ? True : False, CurrentTime);
}

static void handle_stage3_event(session_t *s, const stage3_ctrl_msg_t *ev) {
    if (!s || !ev) return;
    switch (ev->cmd) {
    case S3EVT_ABS_MOUSE:
        /* Stage-3 native Wayland wl_seat + relative-pointer + pointer-constraints in
         * win98-compositor handles pointer/keyboard/cursor/lock directly. Track 3C
         * emits rate-limited S3EVT_ABS_MOUSE (visible=1) only when a captured LMB
         * drag reaches a slot's outer 4px edge or exits slot bounds for outgoing XDND. */
        if (s->dpy && ev->visible && s->dnd_linux_owner != None && !s->dnd_out_requested) {
            s->dnd_out_requested = 1;
            Time ts = wm_server_time(s);
            XConvertSelection(s->dpy, s->atom_xdnd_selection, s->atom_text_uri_list,
                              s->atom_portal_dnd_prop, s->dnd_win, ts);
            XFlush(s->dpy);
        }
        break;
    case S3EVT_SLOT_READY: {
        uint16_t slot  = ev->slot;
        uint32_t epoch = ev->req_id;
        if ((uint32_t)slot < STAGE3_MAX_SLOTS) {
            s->early_ready_epoch[slot] = epoch;
        }
        for (int i = 0; i < MAX_APP_WINS; i++) {
            portal_xwin_t *pw = &s->wins[i];
            if (!pw->in_use || pw->s3_slot != (int)slot) continue;
            if (epoch != 0u && pw->stage3_epoch != epoch) continue;
            if (!pw->slot_ready) {
                pw->slot_ready = 1u;
                if (pw->opened_on_guest) {
                    portal_slot_ready_t sr;
                    memset(&sr, 0, sizeof(sr));
                    sr.win_id = pw->win_id;
                    sr.slot   = slot;
                    sr.epoch  = pw->stage3_epoch;
                    wbuf_append_msg_w(&s->wb, PMSG_SLOT_READY, pw->win_id, &sr, sizeof(sr));
                    wbuf_flush(&s->wb, s->sock);
                    fprintf(stderr, "[portal:%d] Window win=%u slot %u ready (epoch=%u) -> PMSG_SLOT_READY\n",
                            s->disp_num, (unsigned)pw->win_id, (unsigned)slot, pw->stage3_epoch);
                }
            }
            break;
        }
        break;
    }
    default:
        break;
    }
}

static int x_err_ignore(Display *d, XErrorEvent *e) {
    (void)d; (void)e;
    return 0;
}

static void session_destroy_shm(session_t *s) {
    if (s->shm_attached && s->dpy) {
        XShmDetach(s->dpy, &s->shm_info);
        s->shm_attached = 0;
    }
    if (s->shm_img) {
        XDestroyImage(s->shm_img);
        s->shm_img = NULL;
    }
    if (s->shm_info.shmaddr && s->shm_info.shmaddr != (char *)-1) {
        shmdt(s->shm_info.shmaddr);
        s->shm_info.shmaddr = NULL;
    }
    if (s->shm_info.shmid >= 0) {
        shmctl(s->shm_info.shmid, IPC_RMID, NULL);
        s->shm_info.shmid = -1;
    }
}

static int session_setup_shm(session_t *s, uint16_t w, uint16_t h) {
    session_destroy_shm(s);
    memset(&s->shm_info, 0, sizeof(s->shm_info));
    s->shm_info.shmid = -1;

    int scr = DefaultScreen(s->dpy);
    s->shm_img = XShmCreateImage(s->dpy, DefaultVisual(s->dpy, scr),
                                 (unsigned)DefaultDepth(s->dpy, scr),
                                 ZPixmap, NULL, &s->shm_info, w, h);
    if (!s->shm_img) return -1;

    size_t sz = (size_t)s->shm_img->bytes_per_line * (size_t)s->shm_img->height;
    s->shm_info.shmid = shmget(IPC_PRIVATE, sz, IPC_CREAT | 0600);
    if (s->shm_info.shmid < 0) {
        XDestroyImage(s->shm_img);
        s->shm_img = NULL;
        return -1;
    }
    s->shm_info.shmaddr = s->shm_img->data = (char *)shmat(s->shm_info.shmid, NULL, 0);
    if (s->shm_info.shmaddr == (char *)-1) {
        shmctl(s->shm_info.shmid, IPC_RMID, NULL);
        s->shm_info.shmid = -1;
        XDestroyImage(s->shm_img);
        s->shm_img = NULL;
        return -1;
    }
    s->shm_info.readOnly = False;
    if (!XShmAttach(s->dpy, &s->shm_info)) {
        session_destroy_shm(s);
        return -1;
    }
    XSync(s->dpy, False);
    /* Mark shmid for automatic cleanup on process exit */
    shmctl(s->shm_info.shmid, IPC_RMID, NULL);
    s->shm_info.shmid = -1;
    s->shm_attached = 1;

    if (!s->use_shm) {
        size_t npx = (size_t)w * (size_t)h;
        if (npx > s->prev_fb_px) {
            s->prev_fb = (uint32_t *)realloc(s->prev_fb, npx * sizeof(uint32_t));
            s->prev_fb_px = npx;
        }
        memset(s->prev_fb, 0xFF, npx * sizeof(uint32_t));
    }
    s->full_redraw = 1;
    return 0;
}

static uint64_t fnv1a_64(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h ? h : 1ULL;
}

static void wm_update_workarea(session_t *s) {
    if (!s->dpy) return;
    unsigned long sw = (unsigned long)(s->use_stage3 && s->screen_w ? s->screen_w : s->cur_w);
    unsigned long sh = (unsigned long)(s->use_stage3 && s->screen_h ? s->screen_h : s->cur_h);
    if (s->atom_net_workarea != None) {
        unsigned long wx = 0, wy = 0, ww = sw, wh = sh;
        if (s->has_workarea && s->wa_right > s->wa_left && s->wa_bottom > s->wa_top) {
            wx = (s->wa_left > 0) ? (unsigned long)s->wa_left : 0UL;
            wy = (s->wa_top  > 0) ? (unsigned long)s->wa_top  : 0UL;
            ww = (unsigned long)(s->wa_right - s->wa_left);
            wh = (unsigned long)(s->wa_bottom - s->wa_top);
        }
        unsigned long wa[4] = { wx, wy, ww, wh };
        XChangeProperty(s->dpy, s->root, s->atom_net_workarea, XA_CARDINAL, 32,
                        PropModeReplace, (unsigned char *)wa, 4);
    }
    if (s->atom_net_desktop_geometry != None) {
        unsigned long dg[2] = { sw, sh };
        XChangeProperty(s->dpy, s->root, s->atom_net_desktop_geometry, XA_CARDINAL, 32,
                        PropModeReplace, (unsigned char *)dg, 2);
    }
}

static void wm_update_active_window(session_t *s, Window w) {
    if (!s->dpy || s->atom_net_active_window == None) return;
    unsigned long val = (unsigned long)w;
    XChangeProperty(s->dpy, s->root, s->atom_net_active_window, XA_WINDOW, 32,
                    PropModeReplace, (unsigned char *)&val, 1);
}

static void wm_update_client_lists(session_t *s) {
    if (!s->dpy) return;
    Window list[MAX_APP_WINS];
    int nlist = 0;
    int start = s->uniform_wins ? 1 : 0;
    for (int i = start; i < MAX_APP_WINS; i++) {
        if (s->wins[i].in_use && !s->wins[i].override_redirect &&
            !s->wins[i].is_popup && s->wins[i].xwin != None) {
            list[nlist++] = s->wins[i].xwin;
        }
    }
    if (s->atom_net_client_list != None) {
        XChangeProperty(s->dpy, s->root, s->atom_net_client_list, XA_WINDOW, 32,
                        PropModeReplace, (unsigned char *)list, nlist);
    }
    if (s->atom_net_client_list_stacking != None) {
        XChangeProperty(s->dpy, s->root, s->atom_net_client_list_stacking, XA_WINDOW, 32,
                        PropModeReplace, (unsigned char *)s->stack_order, s->stack_count);
    }
}

static void wm_stack_remove(session_t *s, Window w) {
    if (w == None) return;
    int dst = 0;
    for (int i = 0; i < s->stack_count; i++) {
        if (s->stack_order[i] != w) {
            s->stack_order[dst++] = s->stack_order[i];
        }
    }
    s->stack_count = dst;
}

/* Managed-only restacking: raise pw above all managed siblings WITHOUT burying O-R popups! */
static void wm_stack_raise_managed(session_t *s, portal_xwin_t *pw) {
    if (!s->dpy || !pw || pw->xwin == None || pw->override_redirect || pw->is_popup) return;
    Window top_managed = None;
    for (int i = s->stack_count - 1; i >= 0; i--) {
        Window cand = s->stack_order[i];
        if (cand == pw->xwin) continue;
        portal_xwin_t *cpw = find_xwin_by_xid(s, cand);
        if (cpw && !cpw->override_redirect && !cpw->is_popup && cpw->mapped) {
            top_managed = cand;
            break;
        }
    }
    if (top_managed != None) {
        XWindowChanges wc;
        memset(&wc, 0, sizeof(wc));
        wc.sibling    = top_managed;
        wc.stack_mode = Above;
        XConfigureWindow(s->dpy, pw->xwin, CWSibling | CWStackMode, &wc);
    } else {
        /* Per wlroots xwm.c:1593: place below all other windows (including deferred O-R popups) */
        XLowerWindow(s->dpy, pw->xwin);
    }
    wm_stack_remove(s, pw->xwin);
    if (s->stack_count < MAX_APP_WINS) {
        s->stack_order[s->stack_count++] = pw->xwin;
    }
    wm_update_client_lists(s);
}

static void wm_set_frame_extents(session_t *s, const portal_xwin_t *pw) {
    if (!s->dpy || !pw || pw->xwin == None || s->atom_net_frame_extents == None) return;
    unsigned long ext[4];
    if (pw->is_csd || pw->is_fullscreen || pw->is_popup || pw->override_redirect) {
        ext[0] = 0; ext[1] = 0; ext[2] = 0; ext[3] = 0;
    } else {
        /* Standard Win98 SSD frame: left=4, right=4, top=24, bottom=4 */
        ext[0] = 4; ext[1] = 4; ext[2] = 24; ext[3] = 4;
    }
    XChangeProperty(s->dpy, pw->xwin, s->atom_net_frame_extents, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)ext, 4);
}

static int win_has_net_wm_state(session_t *s, Window w, Atom target) {
    if (w == None || target == None) return 0;
    Atom actual_type = None;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *prop = NULL;
    int found = 0;
    if (XGetWindowProperty(s->dpy, w, s->atom_net_wm_state,
                           0, 32L, False, XA_ATOM,
                           &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == Success && prop) {
        if (actual_fmt == 32) {
            const unsigned long *atoms = (const unsigned long *)prop;
            for (unsigned long i = 0; i < nitems; i++) {
                if ((Atom)atoms[i] == target) { found = 1; break; }
            }
        }
        XFree(prop);
    }
    return found;
}

static void win_set_net_wm_state_atom(session_t *s, Window w, Atom target, int add) {
    if (w == None || target == None) return;
    Atom actual_type = None;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *prop = NULL;
    Atom out[32];
    int nout = 0;
    int present = 0;

    if (XGetWindowProperty(s->dpy, w, s->atom_net_wm_state,
                           0, 32L, False, XA_ATOM,
                           &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == Success && prop) {
        if (actual_fmt == 32) {
            const unsigned long *atoms = (const unsigned long *)prop;
            for (unsigned long i = 0; i < nitems && nout < 31; i++) {
                Atom a = (Atom)atoms[i];
                if (a == target) {
                    present = 1;
                    if (!add) continue;
                }
                out[nout++] = a;
            }
        }
        XFree(prop);
    }
    if (add && !present && nout < 32) {
        out[nout++] = target;
    }
    XChangeProperty(s->dpy, w, s->atom_net_wm_state, XA_ATOM, 32,
                    PropModeReplace, (unsigned char *)out, nout);
    XFlush(s->dpy);
}

static void init_cursor_theme_hashes(session_t *s);

static void wm_init_ewmh(session_t *s) {
    s->atom_wm_s0                        = XInternAtom(s->dpy, "WM_S0", False);
    s->atom_net_wm_cm_s0                 = XInternAtom(s->dpy, "_NET_WM_CM_S0", False);
    s->atom_portal_time_prop             = XInternAtom(s->dpy, "_PORTAL98_SERVER_TIME", False);
    s->atom_net_wm_name                  = XInternAtom(s->dpy, "_NET_WM_NAME", False);
    s->atom_utf8_string                  = XInternAtom(s->dpy, "UTF8_STRING", False);
    s->atom_wm_protocols                 = XInternAtom(s->dpy, "WM_PROTOCOLS", False);
    s->atom_wm_delete                    = XInternAtom(s->dpy, "WM_DELETE_WINDOW", False);
    s->atom_wm_take_focus                = XInternAtom(s->dpy, "WM_TAKE_FOCUS", False);
    s->atom_wm_client_leader             = XInternAtom(s->dpy, "WM_CLIENT_LEADER", False);
    s->atom_clipboard                    = XInternAtom(s->dpy, "CLIPBOARD", False);
    s->atom_net_supported                = XInternAtom(s->dpy, "_NET_SUPPORTED", False);
    s->atom_net_supporting_wm_check      = XInternAtom(s->dpy, "_NET_SUPPORTING_WM_CHECK", False);
    s->atom_net_client_list              = XInternAtom(s->dpy, "_NET_CLIENT_LIST", False);
    s->atom_net_client_list_stacking     = XInternAtom(s->dpy, "_NET_CLIENT_LIST_STACKING", False);
    s->atom_net_wm_icon                  = XInternAtom(s->dpy, "_NET_WM_ICON", False);
    s->atom_net_wm_state                 = XInternAtom(s->dpy, "_NET_WM_STATE", False);
    s->atom_net_wm_state_focused         = XInternAtom(s->dpy, "_NET_WM_STATE_FOCUSED", False);
    s->atom_net_wm_state_fullscreen      = XInternAtom(s->dpy, "_NET_WM_STATE_FULLSCREEN", False);
    s->atom_net_wm_state_attention       = XInternAtom(s->dpy, "_NET_WM_STATE_DEMANDS_ATTENTION", False);
    s->atom_net_wm_state_max_horz        = XInternAtom(s->dpy, "_NET_WM_STATE_MAXIMIZED_HORZ", False);
    s->atom_net_wm_state_max_vert        = XInternAtom(s->dpy, "_NET_WM_STATE_MAXIMIZED_VERT", False);
    s->atom_net_wm_state_hidden          = XInternAtom(s->dpy, "_NET_WM_STATE_HIDDEN", False);
    s->atom_net_wm_moveresize            = XInternAtom(s->dpy, "_NET_WM_MOVERESIZE", False);
    s->atom_net_wm_allowed_actions       = XInternAtom(s->dpy, "_NET_WM_ALLOWED_ACTIONS", False);
    s->atom_net_wm_act_move              = XInternAtom(s->dpy, "_NET_WM_ACTION_MOVE", False);
    s->atom_net_wm_act_resize            = XInternAtom(s->dpy, "_NET_WM_ACTION_RESIZE", False);
    s->atom_net_wm_act_minimize          = XInternAtom(s->dpy, "_NET_WM_ACTION_MINIMIZE", False);
    s->atom_net_wm_act_max_horz          = XInternAtom(s->dpy, "_NET_WM_ACTION_MAXIMIZE_HORZ", False);
    s->atom_net_wm_act_max_vert          = XInternAtom(s->dpy, "_NET_WM_ACTION_MAXIMIZE_VERT", False);
    s->atom_net_wm_act_fullscreen        = XInternAtom(s->dpy, "_NET_WM_ACTION_FULLSCREEN", False);
    s->atom_net_wm_act_close             = XInternAtom(s->dpy, "_NET_WM_ACTION_CLOSE", False);
    s->atom_net_close_window             = XInternAtom(s->dpy, "_NET_CLOSE_WINDOW", False);
    s->atom_net_active_window            = XInternAtom(s->dpy, "_NET_ACTIVE_WINDOW", False);
    s->atom_net_workarea                 = XInternAtom(s->dpy, "_NET_WORKAREA", False);
    s->atom_net_desktop_geometry         = XInternAtom(s->dpy, "_NET_DESKTOP_GEOMETRY", False);
    s->atom_net_frame_extents            = XInternAtom(s->dpy, "_NET_FRAME_EXTENTS", False);
    s->atom_net_wm_sync_request          = XInternAtom(s->dpy, "_NET_WM_SYNC_REQUEST", False);
    s->atom_net_wm_sync_request_counter  = XInternAtom(s->dpy, "_NET_WM_SYNC_REQUEST_COUNTER", False);
    s->atom_gtk_frame_extents            = XInternAtom(s->dpy, "_GTK_FRAME_EXTENTS", False);
    s->atom_net_wm_window_type           = XInternAtom(s->dpy, "_NET_WM_WINDOW_TYPE", False);
    s->atom_net_wm_window_type_normal    = XInternAtom(s->dpy, "_NET_WM_WINDOW_TYPE_NORMAL", False);
    s->atom_net_wm_window_type_dialog    = XInternAtom(s->dpy, "_NET_WM_WINDOW_TYPE_DIALOG", False);
    s->atom_net_wm_window_type_utility   = XInternAtom(s->dpy, "_NET_WM_WINDOW_TYPE_UTILITY", False);
    s->atom_net_wm_window_type_menu      = XInternAtom(s->dpy, "_NET_WM_WINDOW_TYPE_MENU", False);
    s->atom_net_wm_window_type_popup_menu= XInternAtom(s->dpy, "_NET_WM_WINDOW_TYPE_POPUP_MENU", False);
    s->atom_net_wm_window_type_dropdown  = XInternAtom(s->dpy, "_NET_WM_WINDOW_TYPE_DROPDOWN_MENU", False);
    s->atom_net_wm_window_type_tooltip   = XInternAtom(s->dpy, "_NET_WM_WINDOW_TYPE_TOOLTIP", False);
    s->atom_net_wm_window_type_combo     = XInternAtom(s->dpy, "_NET_WM_WINDOW_TYPE_COMBO", False);
    s->atom_net_wm_window_type_dnd       = XInternAtom(s->dpy, "_NET_WM_WINDOW_TYPE_DND", False);
    s->atom_net_wm_window_type_notification = XInternAtom(s->dpy, "_NET_WM_WINDOW_TYPE_NOTIFICATION", False);
    s->atom_net_wm_window_type_splash    = XInternAtom(s->dpy, "_NET_WM_WINDOW_TYPE_SPLASH", False);
    s->atom_motif_wm_hints               = XInternAtom(s->dpy, "_MOTIF_WM_HINTS", False);
    s->atom_wm_change_state              = XInternAtom(s->dpy, "WM_CHANGE_STATE", False);
    s->atom_wm_state                     = XInternAtom(s->dpy, "WM_STATE", False);
    s->atom_wl_surface_serial            = XInternAtom(s->dpy, "WL_SURFACE_SERIAL", False);
    s->atom_wl_surface_id                = XInternAtom(s->dpy, "WL_SURFACE_ID", False);

    /* X11 XDND v5 atoms & unmapped selection proxy window (#25) */
    s->atom_xdnd_aware                   = XInternAtom(s->dpy, "XdndAware", False);
    s->atom_xdnd_proxy                   = XInternAtom(s->dpy, "XdndProxy", False);
    s->atom_xdnd_enter                   = XInternAtom(s->dpy, "XdndEnter", False);
    s->atom_xdnd_position                = XInternAtom(s->dpy, "XdndPosition", False);
    s->atom_xdnd_status                  = XInternAtom(s->dpy, "XdndStatus", False);
    s->atom_xdnd_drop                    = XInternAtom(s->dpy, "XdndDrop", False);
    s->atom_xdnd_finished                = XInternAtom(s->dpy, "XdndFinished", False);
    s->atom_xdnd_leave                   = XInternAtom(s->dpy, "XdndLeave", False);
    s->atom_xdnd_selection               = XInternAtom(s->dpy, "XdndSelection", False);
    s->atom_xdnd_action_copy             = XInternAtom(s->dpy, "XdndActionCopy", False);
    s->atom_text_uri_list                = XInternAtom(s->dpy, "text/uri-list", False);
    s->atom_text_plain                   = XInternAtom(s->dpy, "text/plain", False);
    s->atom_targets                      = XInternAtom(s->dpy, "TARGETS", False);
    s->atom_portal_dnd_prop              = XInternAtom(s->dpy, "_PORTAL98_DND_DATA", False);
    s->dnd_win = XCreateSimpleWindow(s->dpy, s->root, -200, -200, 1, 1, 0, 0, 0);
    XSelectInput(s->dpy, s->dnd_win, PropertyChangeMask);

    /* Dedicated 1x1 off-screen InputOnly no_focus_window (wlroots/ICCCM §4.1.7):
     * Mapped InputOnly generates zero Wayland surfaces, can legally receive XSetInputFocus
     * without BadMatch (preserving Wine WA_INACTIVE & popup grabs), and carries
     * PropertyChangeMask for xwm_clip_get_server_time(). */
    {
        XSetWindowAttributes swa;
        memset(&swa, 0, sizeof(swa));
        swa.override_redirect = True;
        swa.event_mask = PropertyChangeMask | KeyPressMask | KeyReleaseMask | FocusChangeMask;
        s->no_focus_window = XCreateWindow(s->dpy, s->root, -100, -100, 1, 1, 0,
                                           0, InputOnly, CopyFromParent,
                                           CWOverrideRedirect | CWEventMask, &swa);
        XMapWindow(s->dpy, s->no_focus_window);
    }

    /* Unmapped WM check window required by QtWebEngine/Chromium/Electron EWMH detection */
    s->wm_check_win = XCreateSimpleWindow(s->dpy, s->root, -100, -100, 1, 1, 0, 0, 0);
    Time init_ts = wm_server_time(s);

    /* Claim ICCCM2 WM_S0 AND EWMH _NET_WM_CM_S0 with real server timestamp so Xwayland
     * -rootless and ARGB32 toolkits see Portal98WM as both WM and compositing manager! */
    XSetSelectionOwner(s->dpy, s->atom_wm_s0, s->wm_check_win, init_ts);
    XSetSelectionOwner(s->dpy, s->atom_net_wm_cm_s0, s->wm_check_win, init_ts);
    unsigned long check_val = (unsigned long)s->wm_check_win;
    XChangeProperty(s->dpy, s->root, s->atom_net_supporting_wm_check, XA_WINDOW, 32,
                    PropModeReplace, (unsigned char *)&check_val, 1);
    XChangeProperty(s->dpy, s->wm_check_win, s->atom_net_supporting_wm_check, XA_WINDOW, 32,
                    PropModeReplace, (unsigned char *)&check_val, 1);
    const char *wm_name = "Portal98WM";
    XChangeProperty(s->dpy, s->wm_check_win, s->atom_net_wm_name, s->atom_utf8_string, 8,
                    PropModeReplace, (const unsigned char *)wm_name, (int)strlen(wm_name));

    Atom supported[] = {
        s->atom_net_supported,
        s->atom_net_supporting_wm_check,
        s->atom_net_client_list,
        s->atom_net_client_list_stacking,
        s->atom_net_wm_name,
        s->atom_net_wm_icon,
        s->atom_net_wm_state,
        s->atom_net_wm_state_focused,
        s->atom_net_wm_state_fullscreen,
        s->atom_net_wm_state_attention,
        s->atom_net_wm_state_max_horz,
        s->atom_net_wm_state_max_vert,
        s->atom_net_wm_state_hidden,
        s->atom_net_wm_moveresize,
        s->atom_net_wm_allowed_actions,
        s->atom_net_wm_act_move,
        s->atom_net_wm_act_resize,
        s->atom_net_wm_act_minimize,
        s->atom_net_wm_act_max_horz,
        s->atom_net_wm_act_max_vert,
        s->atom_net_wm_act_fullscreen,
        s->atom_net_wm_act_close,
        s->atom_net_close_window,
        s->atom_net_active_window,
        s->atom_net_workarea,
        s->atom_net_desktop_geometry,
        s->atom_net_frame_extents,
        s->atom_net_wm_sync_request,
        s->atom_net_wm_window_type,
        s->atom_net_wm_window_type_normal,
        s->atom_net_wm_window_type_dialog,
        s->atom_net_wm_window_type_utility,
        s->atom_net_wm_window_type_menu,
        s->atom_net_wm_window_type_popup_menu,
        s->atom_net_wm_window_type_dropdown,
        s->atom_net_wm_window_type_tooltip,
        s->atom_net_wm_window_type_combo,
        s->atom_net_wm_window_type_dnd,
        s->atom_net_wm_window_type_notification,
        s->atom_net_wm_window_type_splash
    };
    XChangeProperty(s->dpy, s->root, s->atom_net_supported, XA_ATOM, 32,
                    PropModeReplace, (unsigned char *)supported,
                    (int)(sizeof(supported) / sizeof(supported[0])));
    wm_update_workarea(s);
    wm_update_client_lists(s);
    wm_update_active_window(s, None);

    /* Verify standard Linux evdev XKB mapping (KEY_A=30 -> X11 keycode 38) for #6 */
    s->evdev_keymap_ok = (XKeysymToKeycode(s->dpy, XK_a) == 38);

    /* Stage-3 Xwayland -rootless REQUIRES CompositeRedirectManual on root so Xwayland
     * creates per-window Wayland wl_surfaces and emits WL_SURFACE_SERIAL (#48/#5/#41)! */
    if (s->use_stage3) {
        typedef void (*xcomp_redir_fn)(Display *, Window, int);
        void *xcomp = dlopen("libXcomposite.so.1", RTLD_LAZY | RTLD_LOCAL);
        if (!xcomp) xcomp = dlopen("libXcomposite.so", RTLD_LAZY | RTLD_LOCAL);
        if (xcomp) {
            xcomp_redir_fn fn = (xcomp_redir_fn)dlsym(xcomp, "XCompositeRedirectSubwindows");
            if (fn) {
                fn(s->dpy, s->root, 1 /* CompositeRedirectManual */);
                XFlush(s->dpy);
            }
        } else {
            fprintf(stderr, "[portal:%d] WARN: libXcomposite.so.1 unavailable; rootless surfaces may not emit!\n",
                    s->disp_num);
        }
    }

    int sh_ev = 0, sh_err = 0, sh_maj = 0, sh_min = 0;
    if (XShapeQueryExtension(s->dpy, &sh_ev, &sh_err) &&
        XShapeQueryVersion(s->dpy, &sh_maj, &sh_min) &&
        (sh_maj > 1 || (sh_maj == 1 && sh_min >= 1))) {
        s->xshape_avail    = 1;
        s->xshape_ev_base  = sh_ev;
        s->xshape_err_base = sh_err;
    }

    int sy_ev = 0, sy_err = 0, sy_maj = 0, sy_min = 0;
    if (XSyncQueryExtension(s->dpy, &sy_ev, &sy_err) &&
        XSyncInitialize(s->dpy, &sy_maj, &sy_min)) {
        s->xsync_avail    = 1;
        s->xsync_ev_base  = sy_ev;
        s->xsync_err_base = sy_err;
    }

    int xf_ev = 0, xf_err = 0;
    if (XFixesQueryExtension(s->dpy, &xf_ev, &xf_err)) {
        s->xfixes_avail = 1;
        s->xfixes_ev_base = xf_ev;
        s->last_cursor_shape = 0xFFu;
        if (!s->use_stage3) {
            XFixesSelectCursorInput(s->dpy, s->root, XFixesDisplayCursorNotifyMask);
        }
        XFixesSelectSelectionInput(s->dpy, s->root, s->atom_clipboard,
                                   XFixesSetSelectionOwnerNotifyMask);
        XFixesSelectSelectionInput(s->dpy, s->root, s->atom_xdnd_selection,
                                   XFixesSetSelectionOwnerNotifyMask);
    }
    /* Stage-1/2 only: pre-hash standard host Xcursor theme bitmaps so anonymous Qt6/Electron/
     * Chromium cursors (ci->name == "") map cleanly to native Win98 cursors. Stage-3 handles
     * cursors directly via 0-hop native Wayland wl_pointer.set_cursor in win98-compositor! */
    if (!s->use_stage3) {
        init_cursor_theme_hashes(s);
    }
}

static int win_has_property(session_t *s, Window w, Atom prop) {
    if (!s->dpy || w == None || prop == None) return 0;
    Atom actual_type = None;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *data = NULL;
    int ok = 0;
    if (XGetWindowProperty(s->dpy, w, prop, 0, 1L, False, AnyPropertyType,
                           &actual_type, &actual_fmt, &nitems, &bytes_after, &data) == Success) {
        if (actual_type != None) ok = 1;
        if (data) XFree(data);
    }
    return ok;
}

static int win_supports_protocol(session_t *s, Window w, Atom proto) {
    if (!s->dpy || w == None || proto == None) return 0;
    Atom *protos = NULL;
    int count = 0;
    int found = 0;
    if (XGetWMProtocols(s->dpy, w, &protos, &count) && protos) {
        for (int i = 0; i < count; i++) {
            if (protos[i] == proto) { found = 1; break; }
        }
        XFree(protos);
    }
    return found;
}

static void wm_send_protocol_ts(session_t *s, Window w, Atom proto, Time ts) {
    if (!s->dpy || w == None || proto == None) return;
    XEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.xclient.type         = ClientMessage;
    ev.xclient.window       = w;
    ev.xclient.message_type = s->atom_wm_protocols;
    ev.xclient.format       = 32;
    ev.xclient.data.l[0]    = (long)proto;
    ev.xclient.data.l[1]    = (long)ts;
    XSendEvent(s->dpy, w, False, NoEventMask, &ev);
}

static void wm_unfocus_all(session_t *s) {
    if (!s->dpy) return;
    int start = s->uniform_wins ? 1 : 0;
    for (int i = start; i < MAX_APP_WINS; i++) {
        if (s->wins[i].in_use && s->wins[i].focused) {
            s->wins[i].focused = 0;
            if (s->wins[i].xwin != None && !s->wins[i].override_redirect) {
                win_set_net_wm_state_atom(s, s->wins[i].xwin, s->atom_net_wm_state_focused, 0);
            }
            send_stage3_set_rect(s, &s->wins[i]);
        }
    }
    Time ts = wm_server_time(s);
    if (s->no_focus_window != None) {
        XSetInputFocus(s->dpy, s->no_focus_window, RevertToParent, ts);
    } else {
        XSetInputFocus(s->dpy, PointerRoot, RevertToPointerRoot, ts);
    }
    wm_update_active_window(s, None);
    XFlush(s->dpy);
}

/* ICCCM §4.1.7 4-model focus (No Input, Passive, Locally Active, Globally Active) */
static void wm_focus_xwin(session_t *s, portal_xwin_t *pw) {
    if (!s->dpy || !pw || pw->xwin == None || pw->override_redirect || pw->is_popup) return;

    int allow_input = pw->wm_hints_input;
    int take_focus  = pw->proto_take_focus;

    /* Model 1: No Input -> do not transfer keyboard focus */
    if (!allow_input && !take_focus) {
        return;
    }

    int start = s->uniform_wins ? 1 : 0;
    for (int i = start; i < MAX_APP_WINS; i++) {
        if (s->wins[i].in_use && s->wins[i].win_id != pw->win_id && s->wins[i].focused) {
            s->wins[i].focused = 0;
            if (s->wins[i].xwin != None && !s->wins[i].override_redirect) {
                win_set_net_wm_state_atom(s, s->wins[i].xwin, s->atom_net_wm_state_focused, 0);
            }
            send_stage3_set_rect(s, &s->wins[i]);
        }
    }

    pw->focused = 1u;
    Time ts = wm_server_time(s);

    if (allow_input && !take_focus) {
        /* Model 2: Passive */
        XSetInputFocus(s->dpy, pw->xwin, RevertToParent, ts);
    } else if (allow_input && take_focus) {
        /* Model 3: Locally Active */
        XSetInputFocus(s->dpy, pw->xwin, RevertToParent, ts);
        wm_send_protocol_ts(s, pw->xwin, s->atom_wm_take_focus, ts);
    } else {
        /* Model 4: Globally Active (Wine/Java/CEF) -> WM_TAKE_FOCUS(ts) only, never force XSetInputFocus! */
        wm_send_protocol_ts(s, pw->xwin, s->atom_wm_take_focus, ts);
    }

    win_set_net_wm_state_atom(s, pw->xwin, s->atom_net_wm_state_focused, 1);
    wm_update_active_window(s, pw->xwin);
    send_stage3_set_rect(s, pw);
    XFlush(s->dpy);
}

static void wm_apply_focus(session_t *s, uint16_t win_id, int focused) {
    if (!focused && s->uniform_wins && win_id == 0) {
        wm_unfocus_all(s);
        return;
    }
    portal_xwin_t *pw = find_xwin_by_id(s, win_id);
    if (!pw) {
        if (!focused) {
            /* If focus loss arrives for a recently closed window and nothing else is focused, unfocus cleanly */
            int any_foc = 0;
            int start = s->uniform_wins ? 1 : 0;
            for (int i = start; i < MAX_APP_WINS; i++) {
                if (s->wins[i].in_use && s->wins[i].focused) { any_foc = 1; break; }
            }
            if (!any_foc) wm_unfocus_all(s);
        } else {
            fprintf(stderr, "[portal:%d] Ignoring focus(%d) for unknown win_id=%u\n",
                    s->disp_num, focused, (unsigned)win_id);
        }
        return;
    }
    if (!s->dpy) return;
    if (focused) {
        if (!pw->override_redirect && !pw->is_popup && pw->xwin != None) {
            wm_stack_raise_managed(s, pw);
            wm_focus_xwin(s, pw);
        }
    } else {
        if (pw->focused) {
            pw->focused = 0;
            if (pw->xwin != None && !pw->override_redirect) {
                win_set_net_wm_state_atom(s, pw->xwin, s->atom_net_wm_state_focused, 0);
            }
            send_stage3_set_rect(s, pw);
        }
        int any_foc = 0;
        int start = s->uniform_wins ? 1 : 0;
        for (int i = start; i < MAX_APP_WINS; i++) {
            if (s->wins[i].in_use && s->wins[i].focused) { any_foc = 1; break; }
        }
        if (!any_foc) {
            /* NEVER inject synthetic XK_Escape and NEVER focus None (preserves Wine/popups!) */
            wm_unfocus_all(s);
        }
    }
}

/* ICCCM §4.1.5 Synthetic ConfigureNotify (root-relative coordinates) */
static void wm_send_synthetic_configure(session_t *s, Window w,
                                        int16_t x, int16_t y,
                                        uint16_t width, uint16_t height) {
    if (!s->dpy || w == None) return;
    XEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.xconfigure.type              = ConfigureNotify;
    ev.xconfigure.event             = w;
    ev.xconfigure.window            = w;
    ev.xconfigure.x                 = x;
    ev.xconfigure.y                 = y;
    ev.xconfigure.width             = width;
    ev.xconfigure.height            = height;
    ev.xconfigure.border_width      = 0;
    ev.xconfigure.above             = None;
    ev.xconfigure.override_redirect = False;
    XSendEvent(s->dpy, w, False, StructureNotifyMask, &ev);
}

static void wm_destroy_sync_alarm(session_t *s, portal_xwin_t *pw) {
    if (!pw || pw->sync_alarm == None) return;
    if (s->dpy && s->xsync_avail) {
        XSyncDestroyAlarm(s->dpy, pw->sync_alarm);
    }
    pw->sync_alarm = None;
}

static void wm_arm_sync_request(session_t *s, portal_xwin_t *pw) {
    if (!s->dpy || !s->xsync_avail || !pw || pw->xwin == None) return;
    if (!pw->proto_sync_request || pw->sync_counter == None) return;

    pw->sync_val++;
    if (pw->sync_val == 0) pw->sync_val = 1;

    XSyncValue target_val;
    XSyncIntsToValue(&target_val,
                     (unsigned int)(pw->sync_val & 0xFFFFFFFFULL),
                     (int)((pw->sync_val >> 32) & 0xFFFFFFFFULL));

    XSyncAlarmAttributes attr;
    memset(&attr, 0, sizeof(attr));
    attr.trigger.counter    = pw->sync_counter;
    attr.trigger.value_type = XSyncAbsolute;
    attr.trigger.wait_value = target_val;
    attr.trigger.test_type  = XSyncPositiveComparison;
    XSyncIntToValue(&attr.delta, 0);
    attr.events = True;

    unsigned long mask = XSyncCACounter | XSyncCAValueType | XSyncCAValue |
                         XSyncCATestType | XSyncCADelta | XSyncCAEvents;
    if (pw->sync_alarm == None) {
        pw->sync_alarm = XSyncCreateAlarm(s->dpy, mask, &attr);
        if (pw->sync_alarm == None) return;
    } else {
        XSyncChangeAlarm(s->dpy, pw->sync_alarm, mask, &attr);
    }

    Time ts = wm_server_time(s);
    XEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.xclient.type         = ClientMessage;
    ev.xclient.window       = pw->xwin;
    ev.xclient.message_type = s->atom_wm_protocols;
    ev.xclient.format       = 32;
    ev.xclient.data.l[0]    = (long)s->atom_net_wm_sync_request;
    ev.xclient.data.l[1]    = (long)ts;
    ev.xclient.data.l[2]    = (long)(pw->sync_val & 0xFFFFFFFFULL);
    ev.xclient.data.l[3]    = (long)((pw->sync_val >> 32) & 0xFFFFFFFFULL);
    ev.xclient.data.l[4]    = 0;
    XSendEvent(s->dpy, pw->xwin, False, NoEventMask, &ev);
    pw->inflight_sync_val = pw->sync_val;
}

static void wm_dispatch_client_resize(session_t *s, portal_xwin_t *pw,
                                      uint16_t nw, uint16_t nh, uint32_t serial) {
    if (!pw || !s->dpy || pw->xwin == None) return;
    if (nw == pw->w && nh == pw->h && !pw->configure_in_flight) return;

    pw->w = nw;
    pw->h = nh;
    if (!s->uniform_wins && pw->win_id == 0) {
        s->cur_w = nw;
        s->cur_h = nh;
    }

    pw->configure_serial    = serial ? serial : (pw->configure_serial + 1u);
    pw->inflight_serial     = pw->configure_serial;
    pw->configure_in_flight = true;
    pw->configure_sent_ms   = now_ms();
    pw->inflight_w          = nw;
    pw->inflight_h          = nh;
    pw->inflight_sync_val   = 0;

    wm_arm_sync_request(s, pw);
    XResizeWindow(s->dpy, pw->xwin, nw, nh);
    XFlush(s->dpy);
    send_stage3_set_rect(s, pw);
}

static void wm_request_client_resize(session_t *s, portal_xwin_t *pw,
                                     uint16_t nw, uint16_t nh, uint32_t serial) {
    if (!pw) return;
    uint64_t now = now_ms();
    if (pw->configure_in_flight && (now - pw->configure_sent_ms) >= 100ULL) {
        /* 100 ms watchdog expired: release barrier so slow clients never stall resize */
        pw->configure_in_flight = false;
        pw->inflight_sync_val   = 0;
    }
    if (pw->configure_in_flight) {
        pw->pending_w          = nw;
        pw->pending_h          = nh;
        pw->has_pending_resize = true;
        if (serial) pw->configure_serial = serial;
        return;
    }
    if (nw == pw->w && nh == pw->h) return;
    wm_dispatch_client_resize(s, pw, nw, nh, serial);
}

static void wm_complete_configure_barrier(session_t *s, portal_xwin_t *pw) {
    if (!pw) return;
    pw->configure_in_flight = false;
    pw->inflight_sync_val   = 0;
    if (pw->has_pending_resize) {
        uint16_t nw = pw->pending_w;
        uint16_t nh = pw->pending_h;
        uint32_t ser = pw->configure_serial;
        pw->has_pending_resize = false;
        if (nw != pw->w || nh != pw->h) {
            wm_dispatch_client_resize(s, pw, nw, nh, ser);
        }
    }
}

static void wm_tick_configure_barriers(session_t *s, uint64_t now) {
    int start = s->uniform_wins ? 1 : 0;
    for (int i = start; i < MAX_APP_WINS; i++) {
        portal_xwin_t *pw = &s->wins[i];
        if (pw->in_use && pw->configure_in_flight && (now - pw->configure_sent_ms) >= 100ULL) {
            wm_complete_configure_barrier(s, pw);
        }
    }
}

static int wm_any_configure_in_flight(const session_t *s) {
    int start = s->uniform_wins ? 1 : 0;
    for (int i = start; i < MAX_APP_WINS; i++) {
        if (s->wins[i].in_use && s->wins[i].configure_in_flight) return 1;
    }
    return 0;
}

static void wm_set_allowed_actions(session_t *s, Window w) {
    if (!s->dpy || w == None) return;
    Atom acts[] = {
        s->atom_net_wm_act_move,
        s->atom_net_wm_act_resize,
        s->atom_net_wm_act_minimize,
        s->atom_net_wm_act_max_horz,
        s->atom_net_wm_act_max_vert,
        s->atom_net_wm_act_fullscreen,
        s->atom_net_wm_act_close
    };
    XChangeProperty(s->dpy, w, s->atom_net_wm_allowed_actions, XA_ATOM, 32,
                    PropModeReplace, (unsigned char *)acts,
                    (int)(sizeof(acts) / sizeof(acts[0])));
}

static void wm_set_icccm_state(session_t *s, Window w, unsigned long state) {
    if (!s->dpy || w == None || s->atom_wm_state == None) return;
    unsigned long data[2] = { state, None };
    XChangeProperty(s->dpy, w, s->atom_wm_state, s->atom_wm_state, 32,
                    PropModeReplace, (unsigned char *)data, 2);
}

static void send_wm_action(session_t *s, uint16_t win_id, uint8_t action) {
    portal_wm_action_t act;
    act.action = action;
    act.pad[0] = act.pad[1] = act.pad[2] = 0;
    wbuf_append_msg_w(&s->wb, PMSG_WM_ACTION, win_id, &act, sizeof(act));
    wbuf_flush(&s->wb, s->sock);
}

static void query_window_protocols(session_t *s, portal_xwin_t *pw) {
    if (!s->dpy || !pw || pw->xwin == None) return;
    pw->proto_delete       = 0;
    pw->proto_take_focus   = 0;
    pw->proto_sync_request = 0;
    Atom *protos = NULL;
    int count = 0;
    if (XGetWMProtocols(s->dpy, pw->xwin, &protos, &count) && protos) {
        for (int i = 0; i < count; i++) {
            if (protos[i] == s->atom_wm_delete)          pw->proto_delete       = 1;
            else if (protos[i] == s->atom_wm_take_focus) pw->proto_take_focus   = 1;
            else if (protos[i] == s->atom_net_wm_sync_request) pw->proto_sync_request = 1;
        }
        XFree(protos);
    }
    if (pw->proto_sync_request && s->atom_net_wm_sync_request_counter != None) {
        Atom actual_type = None;
        int actual_fmt = 0;
        unsigned long nitems = 0, bytes_after = 0;
        unsigned char *prop = NULL;
        XSyncCounter old_counter = pw->sync_counter;
        pw->sync_counter = None;
        if (XGetWindowProperty(s->dpy, pw->xwin, s->atom_net_wm_sync_request_counter,
                               0, 2L, False, XA_CARDINAL,
                               &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == Success && prop) {
            if (actual_fmt == 32 && nitems >= 1) {
                const unsigned long *vals = (const unsigned long *)prop;
                pw->sync_counter = (XSyncCounter)vals[0];
            }
            XFree(prop);
        }
        if (pw->sync_counter != old_counter) {
            wm_destroy_sync_alarm(s, pw);
        }
    } else {
        pw->sync_counter = None;
        wm_destroy_sync_alarm(s, pw);
    }
}

static void query_window_wm_hints(session_t *s, portal_xwin_t *pw) {
    if (!s->dpy || !pw || pw->xwin == None) return;
    pw->wm_hints_input = 1; /* ICCCM default when WM_HINTS or InputHint absent */
    XWMHints *hints = XGetWMHints(s->dpy, pw->xwin);
    if (hints) {
        if (hints->flags & InputHint) {
            pw->wm_hints_input = hints->input ? 1 : 0;
        }
        XFree(hints);
    }
}

static Window query_window_client_leader(session_t *s, Window w) {
    if (!s->dpy || w == None || s->atom_wm_client_leader == None) return None;
    Atom actual_type = None;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *prop = NULL;
    Window leader = None;
    if (XGetWindowProperty(s->dpy, w, s->atom_wm_client_leader,
                           0, 1L, False, XA_WINDOW,
                           &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == Success && prop) {
        if (actual_fmt == 32 && nitems >= 1) {
            leader = (Window)(*(const unsigned long *)prop);
        }
        XFree(prop);
    }
    return leader;
}

static void query_window_size_hints(session_t *s, Window w, portal_size_hints_t *out,
                                    int *out_no_resize, int *out_has_pos) {
    portal_size_hints_t sh_msg;
    memset(&sh_msg, 0, sizeof(sh_msg));
    int no_resize = 0;
    int has_pos = 0;

    if (s->dpy && w != None) {
        XSizeHints sh;
        long supplied = 0;
        if (XGetWMNormalHints(s->dpy, w, &sh, &supplied)) {
            if (sh.flags & (USPosition | PPosition)) has_pos = 1;
            if ((sh.flags & PMinSize) && sh.min_width > 0 && sh.min_height > 0 &&
                sh.min_width <= 4096 && sh.min_height <= 4096) {
                sh_msg.min_w = (uint16_t)sh.min_width;
                sh_msg.min_h = (uint16_t)sh.min_height;
                sh_msg.flags |= PSH_MIN_SIZE;
            }
            if ((sh.flags & PMaxSize) && sh.max_width > 0 && sh.max_height > 0 &&
                sh.max_width <= 4096 && sh.max_height <= 4096) {
                sh_msg.max_w = (uint16_t)sh.max_width;
                sh_msg.max_h = (uint16_t)sh.max_height;
                sh_msg.flags |= PSH_MAX_SIZE;
            }
            if ((sh.flags & PResizeInc) && sh.width_inc > 0 && sh.height_inc > 0 &&
                sh.width_inc <= 256 && sh.height_inc <= 256) {
                sh_msg.inc_w = (uint16_t)sh.width_inc;
                sh_msg.inc_h = (uint16_t)sh.height_inc;
                sh_msg.flags |= PSH_RESIZE_INC;
            }
            if ((sh.flags & PBaseSize) && sh.base_width >= 0 && sh.base_height >= 0 &&
                sh.base_width <= 4096 && sh.base_height <= 4096) {
                sh_msg.base_w = (uint16_t)sh.base_width;
                sh_msg.base_h = (uint16_t)sh.base_height;
                sh_msg.flags |= PSH_BASE_SIZE;
            }
            if ((sh_msg.flags & (PSH_MIN_SIZE | PSH_MAX_SIZE)) == (PSH_MIN_SIZE | PSH_MAX_SIZE) &&
                sh_msg.min_w == sh_msg.max_w && sh_msg.min_h == sh_msg.max_h) {
                no_resize = 1;
            }
        }
    }
    if (out)           *out           = sh_msg;
    if (out_no_resize) *out_no_resize = no_resize;
    if (out_has_pos)   *out_has_pos   = has_pos;
}

static void send_size_hints_w(session_t *s, portal_xwin_t *pw, int force_if_nonzero) {
    if (!pw || !pw->opened_on_guest || pw->is_popup) return;
    uint64_t hval = fnv1a_64(&pw->size_hints, sizeof(pw->size_hints));
    if (pw->size_hints_sent && hval == pw->last_size_hints_hash) return;
    if (!pw->size_hints_sent && force_if_nonzero && pw->size_hints.flags == 0) {
        pw->last_size_hints_hash = hval;
        pw->size_hints_sent = 1;
        return;
    }
    pw->last_size_hints_hash = hval;
    pw->size_hints_sent = 1;
    wbuf_append_msg_w(&s->wb, PMSG_SIZE_HINTS, pw->win_id, &pw->size_hints, sizeof(pw->size_hints));
    wbuf_flush(&s->wb, s->sock);
}

static void check_and_send_size_hints_w(session_t *s, portal_xwin_t *pw) {
    if (!pw || pw->xwin == None || pw->is_popup) return;
    portal_size_hints_t sh;
    int no_resize = 0;
    query_window_size_hints(s, pw->xwin, &sh, &no_resize, NULL);
    pw->size_hints = sh;
    pw->no_resize  = no_resize;
    pw->min_w      = (sh.flags & PSH_MIN_SIZE) ? sh.min_w : 0;
    pw->min_h      = (sh.flags & PSH_MIN_SIZE) ? sh.min_h : 0;
    send_size_hints_w(s, pw, 0);
}

/* wlroots-exact _MOTIF_WM_HINTS + _GTK_FRAME_EXTENTS + PSUBWIN_SELF_MOVERESIZE */
static void query_window_csd(session_t *s, portal_xwin_t *pw,
                             uint8_t *out_csd, uint8_t *out_self_mr,
                             uint16_t *out_min_w, uint16_t *out_min_h) {
    uint8_t csd = 0;
    uint8_t self_mr = 0;
    int has_gtk_extents = 0;
    Window w = pw ? pw->xwin : None;

    if (w != None) {
        Atom actual_type = None;
        int actual_fmt = 0;
        unsigned long nitems = 0, bytes_after = 0;
        unsigned char *prop = NULL;
        if (XGetWindowProperty(s->dpy, w, s->atom_motif_wm_hints,
                               0, 5L, False, AnyPropertyType,
                               &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == Success && prop) {
            if (actual_fmt == 32 && nitems >= 3) {
                const unsigned long *h = (const unsigned long *)prop;
                unsigned long flags = h[0];
                unsigned long decor = h[2];
                if (flags & MWM_HINTS_DECORATIONS) {
                    /* Match wlroots xwm.c:1104 so legacy Motif/Java/Wine apps setting
                     * MWM_DECOR_ALL (e.g. 0x7F) keep their Win98 titlebar. */
                    if ((decor & MWM_DECOR_ALL) == 0UL && !(decor & MWM_DECOR_TITLE)) {
                        csd = 1;
                    }
                }
            }
            XFree(prop);
        }
        has_gtk_extents = win_has_property(s, w, s->atom_gtk_frame_extents);
        if (has_gtk_extents) csd = 1;
        if (win_has_window_type(s, w, s->atom_net_wm_window_type_splash)) csd = 1;

        /* Only enable PSUBWIN_SELF_MOVERESIZE when CSD window advertises _GTK_FRAME_EXTENTS
         * or _NET_WM_SYNC_REQUEST (Chromium/Electron/Discord/GTK/CEF) or has sent
         * _NET_WM_MOVERESIZE at least once — legacy borderless apps keep 5px Win98 resize edges! */
        if (csd && (has_gtk_extents || (pw && (pw->proto_sync_request || pw->sent_moveresize)))) {
            self_mr = 1;
        }
    }

    uint16_t min_w = pw ? pw->min_w : 0;
    uint16_t min_h = pw ? pw->min_h : 0;
    /* CIRNO-9 BIOS override: WIN98_PORTAL_CSD=win98 | borderless | auto */
    {
        const char *csd_env = getenv("WIN98_PORTAL_CSD");
        if (csd_env) {
            if (strcmp(csd_env, "win98") == 0) {
                csd = 0;
                self_mr = 0;
            } else if (strcmp(csd_env, "borderless") == 0) {
                csd = 1;
            }
        }
    }
    if (out_csd)     *out_csd     = csd;
    if (out_self_mr) *out_self_mr = self_mr;
    if (out_min_w)   *out_min_w   = min_w;
    if (out_min_h)   *out_min_h   = min_h;
}

static void check_and_send_csd_w(session_t *s, portal_xwin_t *pw) {
    if (!pw || pw->xwin == None || pw->is_popup) return;
    uint8_t csd = 0, self_mr = 0;
    uint16_t min_w = 0, min_h = 0;
    query_window_csd(s, pw, &csd, &self_mr, &min_w, &min_h);

    int changed = (!pw->csd_sent || csd != pw->is_csd || self_mr != pw->self_moveresize ||
                   min_w != pw->min_w || min_h != pw->min_h);
    pw->is_csd          = csd;
    pw->self_moveresize = self_mr;
    pw->min_w           = min_w;
    pw->min_h           = min_h;
    if (csd) {
        /* Prevent Xwayland from blanking the whole CSD window to WhitePixel on resize! */
        XWindowAttributes wa;
        if (XGetWindowAttributes(s->dpy, pw->xwin, &wa) && wa.bit_gravity == ForgetGravity) {
            XSetWindowAttributes swa;
            swa.bit_gravity = NorthWestGravity;
            XChangeWindowAttributes(s->dpy, pw->xwin, CWBitGravity, &swa);
        }
    }
    wm_set_frame_extents(s, pw);

    if (!pw->opened_on_guest) return;
    if (changed) {
        pw->csd_sent = 1;
        portal_csd_t msg;
        memset(&msg, 0, sizeof(msg));
        msg.csd             = csd;
        msg.self_moveresize = self_mr;
        msg.min_w           = min_w;
        msg.min_h           = min_h;
        wbuf_append_msg_w(&s->wb, PMSG_CSD_MODE, pw->win_id, &msg, sizeof(msg));
        wbuf_flush(&s->wb, s->sock);
        fprintf(stderr, "[portal:%d] win=%u CSD mode -> %u (self_mr=%u min=%ux%u)\n",
                s->disp_num, (unsigned)pw->win_id, (unsigned)csd, (unsigned)self_mr,
                (unsigned)min_w, (unsigned)min_h);
    }
}

/* Query XShape ShapeInput and optionally send PMSG_INPUT_SHAPE to portal98.exe */
static void query_and_send_input_shape(session_t *s, portal_xwin_t *pw, int send_msg) {
    if (!s->dpy || !s->xshape_avail || !pw || pw->xwin == None) return;

    int count = -1, ordering = 0;
    XRectangle *rects = XShapeGetRectangles(s->dpy, pw->xwin, ShapeInput, &count, &ordering);
    if (count < 0) {
        if (rects) XFree(rects);
        return;
    }

    uint8_t pkt[sizeof(portal_input_shape_t) + 64u * sizeof(portal_shape_rect_t)];
    portal_input_shape_t *ih = (portal_input_shape_t *)pkt;
    portal_shape_rect_t *dst_rects = (portal_shape_rect_t *)(pkt + sizeof(portal_input_shape_t));
    memset(ih, 0, sizeof(*ih));

    if (count == 0) {
        /* Empty ShapeInput region -> click-through overlay (WS_EX_TRANSPARENT) */
        ih->clickthrough = 1;
        ih->has_rects    = 0;
        ih->count        = 0;
        pw->clickthrough = 1;
    } else if (count == 1 && rects &&
               rects[0].x <= 0 && rects[0].y <= 0 &&
               rects[0].x + (int)rects[0].width  >= (int)pw->w &&
               rects[0].y + (int)rects[0].height >= (int)pw->h) {
        /* Single full-window rect -> normal non-shaped input */
        ih->clickthrough = 0;
        ih->has_rects    = 0;
        ih->count        = 0;
        pw->clickthrough = 0;
    } else if (rects) {
        int n = (count > 64) ? 64 : count;
        ih->clickthrough = 0;
        ih->has_rects    = 1;
        ih->count        = (uint16_t)n;
        pw->clickthrough = 0;
        for (int i = 0; i < n; i++) {
            dst_rects[i].x = (int16_t)rects[i].x;
            dst_rects[i].y = (int16_t)rects[i].y;
            dst_rects[i].w = (uint16_t)rects[i].width;
            dst_rects[i].h = (uint16_t)rects[i].height;
        }
    }
    if (rects) XFree(rects);

    size_t total_len = sizeof(portal_input_shape_t) + (size_t)ih->count * sizeof(portal_shape_rect_t);
    uint64_t hval = fnv1a_64(pkt, total_len);

    if (!send_msg || !pw->opened_on_guest) return;
    if (!pw->shape_sent) {
        pw->shape_sent = 1;
        pw->last_shape_hash = hval;
        if (!ih->clickthrough && !ih->has_rects) return; /* Don't spam default full-rect on open */
    } else if (hval == pw->last_shape_hash) {
        return;
    } else {
        pw->last_shape_hash = hval;
    }

    wbuf_append_msg_w(&s->wb, PMSG_INPUT_SHAPE, pw->win_id, pkt, (uint32_t)total_len);
    wbuf_flush(&s->wb, s->sock);
}

/* ============================================================================
 * Feature #28A: Live Window/Taskbar/Alt-Tab Icon Forwarding (_NET_WM_ICON)
 * ============================================================================ */
static void resample_argb_icon(const unsigned long *src, uint32_t sw, uint32_t sh,
                               uint32_t *dst, uint32_t ds) {
    if (sw == ds && sh == ds) {
        size_t n = (size_t)ds * (size_t)ds;
        for (size_t i = 0; i < n; i++) {
            dst[i] = (uint32_t)(src[i] & 0xFFFFFFFFUL);
        }
        return;
    }
    for (uint32_t dy = 0; dy < ds; dy++) {
        uint32_t sy0 = (dy * sh) / ds;
        uint32_t sy1 = ((dy + 1u) * sh) / ds;
        if (sy1 <= sy0) sy1 = sy0 + 1u;
        if (sy1 > sh) sy1 = sh;
        for (uint32_t dx = 0; dx < ds; dx++) {
            uint32_t sx0 = (dx * sw) / ds;
            uint32_t sx1 = ((dx + 1u) * sw) / ds;
            if (sx1 <= sx0) sx1 = sx0 + 1u;
            if (sx1 > sw) sx1 = sw;

            uint64_t sum_a = 0, sum_r = 0, sum_g = 0, sum_b = 0, cnt = 0;
            for (uint32_t sy = sy0; sy < sy1; sy++) {
                const unsigned long *row = src + (size_t)sy * (size_t)sw;
                for (uint32_t sx = sx0; sx < sx1; sx++) {
                    uint32_t p = (uint32_t)(row[sx] & 0xFFFFFFFFUL);
                    uint32_t a = (p >> 24) & 0xFFu;
                    uint32_t r = (p >> 16) & 0xFFu;
                    uint32_t g = (p >> 8)  & 0xFFu;
                    uint32_t b =  p        & 0xFFu;
                    sum_a += a;
                    sum_r += (uint64_t)r * a;
                    sum_g += (uint64_t)g * a;
                    sum_b += (uint64_t)b * a;
                    cnt++;
                }
            }
            uint32_t oa = cnt ? (uint32_t)((sum_a + cnt / 2u) / cnt) : 0u;
            uint32_t or_ = 0, og = 0, ob = 0;
            if (sum_a > 0) {
                or_ = (uint32_t)((sum_r + sum_a / 2u) / sum_a);
                og  = (uint32_t)((sum_g + sum_a / 2u) / sum_a);
                ob  = (uint32_t)((sum_b + sum_a / 2u) / sum_a);
                if (or_ > 255u) or_ = 255u;
                if (og  > 255u) og  = 255u;
                if (ob  > 255u) ob  = 255u;
            }
            dst[(size_t)dy * ds + dx] = (oa << 24) | (or_ << 16) | (og << 8) | ob;
        }
    }
}

static void send_best_icon_for_size(session_t *s, portal_xwin_t *pw,
                                    const unsigned long *data, unsigned long nitems,
                                    uint16_t target_sz, uint16_t flags, uint64_t *last_hash) {
    const unsigned long *best_px = NULL;
    uint32_t best_w = 0, best_h = 0;
    int best_score = 0x7FFFFFFF;

    unsigned long pos = 0;
    while (pos + 2UL < nitems) {
        unsigned long w = data[pos];
        unsigned long h = data[pos + 1UL];
        if (w == 0 || h == 0 || w > 512UL || h > 512UL) break;
        unsigned long npx = w * h;
        if (pos + 2UL + npx > nitems) break;

        int score;
        if (w == target_sz && h == target_sz) {
            score = 0;
        } else if (w >= target_sz && h >= target_sz) {
            score = 100 + (int)(w - target_sz) + (int)(h - target_sz);
        } else {
            score = 100000 + (int)(target_sz - (w < target_sz ? w : target_sz)) +
                    (int)(target_sz - (h < target_sz ? h : target_sz));
        }
        if (score < best_score) {
            best_score = score;
            best_w = (uint32_t)w;
            best_h = (uint32_t)h;
            best_px = data + pos + 2UL;
        }
        pos += 2UL + npx;
    }

    if (!best_px) return;

    uint8_t pkt[sizeof(portal_icon_t) + 32u * 32u * 4u];
    portal_icon_t *ih = (portal_icon_t *)pkt;
    uint32_t *dst_px = (uint32_t *)(pkt + sizeof(portal_icon_t));
    ih->size  = target_sz;
    ih->flags = flags;
    resample_argb_icon(best_px, best_w, best_h, dst_px, target_sz);

    size_t pix_bytes = (size_t)target_sz * (size_t)target_sz * 4u;
    uint64_t hval = fnv1a_64(dst_px, pix_bytes);
    if (hval == *last_hash) return;
    *last_hash = hval;
    pw->icon_sent_once = 1;

    wbuf_append_msg_w(&s->wb, PMSG_ICON, pw->win_id, pkt, (uint32_t)(sizeof(portal_icon_t) + pix_bytes));
    wbuf_flush(&s->wb, s->sock);
}

static void check_and_send_icon_w(session_t *s, portal_xwin_t *pw) {
    if (!pw || pw->xwin == None || pw->is_popup || !pw->opened_on_guest) return;
    Atom actual_type = None;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *prop = NULL;

    if (XGetWindowProperty(s->dpy, pw->xwin, s->atom_net_wm_icon,
                           0, 262144L, False, XA_CARDINAL,
                           &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) != Success || !prop) {
        return;
    }
    if (actual_fmt == 32 && nitems >= 3) {
        const unsigned long *data = (const unsigned long *)prop;
        send_best_icon_for_size(s, pw, data, nitems, 16u, PICON_SMALL, &pw->last_icon_small_hash);
        send_best_icon_for_size(s, pw, data, nitems, 32u, PICON_BIG,   &pw->last_icon_big_hash);
    }
    XFree(prop);
}

/* ============================================================================
 * Feature #28B & #26: _NET_WM_STATE (Attention Flashing & Per-Window Fullscreen)
 * ============================================================================ */
static void check_and_send_attention_w(session_t *s, portal_xwin_t *pw) {
    if (!pw || pw->xwin == None || pw->is_popup || !pw->opened_on_guest) return;
    uint8_t urgent = 0;
    XWMHints *hints = XGetWMHints(s->dpy, pw->xwin);
    if (hints) {
        if (hints->flags & XUrgencyHint) urgent = 1;
        XFree(hints);
    }
    if (!urgent && win_has_net_wm_state(s, pw->xwin, s->atom_net_wm_state_attention)) {
        urgent = 1;
    }
    if (urgent != pw->last_urgent) {
        pw->last_urgent = urgent;
        portal_attention_t att;
        att.urgent = urgent;
        att.pad[0] = att.pad[1] = att.pad[2] = 0;
        wbuf_append_msg_w(&s->wb, PMSG_ATTENTION, pw->win_id, &att, sizeof(att));
        wbuf_flush(&s->wb, s->sock);
    }
}

static void wm_set_fullscreen_w(session_t *s, portal_xwin_t *pw, Window w, uint8_t enable) {
    if (!pw) return;
    if (w != None) {
        win_set_net_wm_state_atom(s, w, s->atom_net_wm_state_fullscreen, enable ? 1 : 0);
    }
    uint8_t prev = pw->is_fullscreen;
    pw->is_fullscreen = enable;
    wm_set_frame_extents(s, pw);

    if (enable && s->use_stage3 && w != None) {
        uint16_t fw = s->screen_w ? s->screen_w : 1600u;
        uint16_t fh = s->screen_h ? s->screen_h : 1200u;
        pw->x = 0;
        pw->y = 0;
        pw->w = fw;
        pw->h = fh;
        pw->configure_in_flight = false;
        pw->has_pending_resize  = false;
        pw->inflight_sync_val   = 0;
        XMoveResizeWindow(s->dpy, w, 0, 0, fw, fh);
        XFlush(s->dpy);
        send_stage3_set_rect(s, pw);
    }
    if (enable != prev && pw->opened_on_guest) {
        portal_fullscreen_t fs;
        fs.fullscreen = enable;
        fs.pad[0] = fs.pad[1] = fs.pad[2] = 0;
        wbuf_append_msg_w(&s->wb, PMSG_FULLSCREEN, pw->win_id, &fs, sizeof(fs));
        wbuf_flush(&s->wb, s->sock);
        fprintf(stderr, "[portal:%d] win=%u Fullscreen -> %u\n",
                s->disp_num, (unsigned)pw->win_id, (unsigned)enable);
    }
}

/* ============================================================================
 * Feature #19: Dynamic Linux Cursor Shape Forwarding via XFixes
 * ============================================================================ */
static uint64_t hash_cursor_u32(uint32_t w, uint32_t h, uint32_t hx, uint32_t hy,
                                const uint32_t *px) {
    uint64_t hv = 14695981039346656037ULL;
    uint32_t meta[4] = { w, h, hx, hy };
    for (int i = 0; i < 4; i++) {
        hv ^= (uint64_t)meta[i];
        hv *= 1099511628211ULL;
    }
    size_t n = (size_t)w * (size_t)h;
    for (size_t i = 0; i < n; i++) {
        hv ^= (uint64_t)px[i];
        hv *= 1099511628211ULL;
    }
    return hv;
}

static uint64_t hash_cursor_ulong(uint32_t w, uint32_t h, uint32_t hx, uint32_t hy,
                                  const unsigned long *px) {
    uint64_t hv = 14695981039346656037ULL;
    uint32_t meta[4] = { w, h, hx, hy };
    for (int i = 0; i < 4; i++) {
        hv ^= (uint64_t)meta[i];
        hv *= 1099511628211ULL;
    }
    size_t n = (size_t)w * (size_t)h;
    for (size_t i = 0; i < n; i++) {
        hv ^= (uint64_t)(px[i] & 0xFFFFFFFFUL);
        hv *= 1099511628211ULL;
    }
    return hv;
}

static void add_cursor_theme_hash(session_t *s, uint64_t h, uint8_t shape) {
    for (int i = 0; i < s->cursor_hash_count; i++) {
        if (s->cursor_hashes[i].hash == h) return;
    }
    if (s->cursor_hash_count < (int)(sizeof(s->cursor_hashes) / sizeof(s->cursor_hashes[0]))) {
        s->cursor_hashes[s->cursor_hash_count].hash  = h;
        s->cursor_hashes[s->cursor_hash_count].shape = shape;
        s->cursor_hash_count++;
    }
}

static int lookup_cursor_theme_hash(const session_t *s, uint64_t h) {
    for (int i = 0; i < s->cursor_hash_count; i++) {
        if (s->cursor_hashes[i].hash == h) return (int)s->cursor_hashes[i].shape;
    }
    return -1;
}

/* Load Xcursor theme images via dlopen("libXcursor.so.1") without extra -dev deps */
typedef struct {
    uint32_t  version;
    uint32_t  size;
    uint32_t  width;
    uint32_t  height;
    uint32_t  xhot;
    uint32_t  yhot;
    uint32_t  delay;
    uint32_t *pixels;
} xcur_image_t;

typedef struct {
    int            nimage;
    xcur_image_t **images;
    char          *name;
} xcur_images_t;

static void init_cursor_theme_hashes(session_t *s) {
    if (!s || !s->dpy || s->use_stage3) return;
    void *lib = dlopen("libXcursor.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!lib) lib = dlopen("libXcursor.so", RTLD_LAZY | RTLD_LOCAL);
    if (!lib) return;

    typedef const char *(*get_theme_fn)(Display *);
    typedef int (*get_size_fn)(Display *);
    typedef xcur_images_t *(*load_imgs_fn)(const char *, const char *, int);
    typedef void (*destroy_imgs_fn)(xcur_images_t *);

    get_theme_fn    fn_theme   = (get_theme_fn)dlsym(lib, "XcursorGetTheme");
    get_size_fn     fn_size    = (get_size_fn)dlsym(lib, "XcursorGetDefaultSize");
    load_imgs_fn    fn_load    = (load_imgs_fn)dlsym(lib, "XcursorLibraryLoadImages");
    destroy_imgs_fn fn_destroy = (destroy_imgs_fn)dlsym(lib, "XcursorImagesDestroy");
    if (!fn_load || !fn_destroy) return;

    const char *active_theme = fn_theme ? fn_theme(s->dpy) : NULL;
    int def_sz = fn_size ? fn_size(s->dpy) : 24;
    const char *themes[3] = {
        (active_theme && active_theme[0]) ? active_theme : "default",
        "Adwaita",
        "default"
    };
    int sizes[9] = { def_sz, 16, 20, 22, 24, 28, 32, 36, 48 };

    static const struct { const char *name; uint8_t shape; } k_std[] = {
        { "left_ptr",            PCURSOR_ARROW },
        { "default",             PCURSOR_ARROW },
        { "arrow",               PCURSOR_ARROW },
        { "top_left_arrow",      PCURSOR_ARROW },
        { "context-menu",        PCURSOR_ARROW },
        { "help",                PCURSOR_ARROW },
        { "copy",                PCURSOR_ARROW },
        { "alias",               PCURSOR_ARROW },
        { "xterm",               PCURSOR_IBEAM },
        { "text",                PCURSOR_IBEAM },
        { "vertical-text",       PCURSOR_IBEAM },
        { "hand2",               PCURSOR_HAND },
        { "hand1",               PCURSOR_HAND },
        { "pointer",             PCURSOR_HAND },
        { "grab",                PCURSOR_HAND },
        { "grabbing",            PCURSOR_HAND },
        { "watch",               PCURSOR_WAIT },
        { "wait",                PCURSOR_WAIT },
        { "left_ptr_watch",      PCURSOR_APPSTARTING },
        { "progress",            PCURSOR_APPSTARTING },
        { "crosshair",           PCURSOR_CROSS },
        { "cross",               PCURSOR_CROSS },
        { "tcross",              PCURSOR_CROSS },
        { "cell",                PCURSOR_CROSS },
        { "not-allowed",         PCURSOR_NO },
        { "no-drop",             PCURSOR_NO },
        { "crossed_circle",      PCURSOR_NO },
        { "sb_h_double_arrow",   PCURSOR_SIZEWE },
        { "ew-resize",           PCURSOR_SIZEWE },
        { "col-resize",          PCURSOR_SIZEWE },
        { "e-resize",            PCURSOR_SIZEWE },
        { "w-resize",            PCURSOR_SIZEWE },
        { "sb_v_double_arrow",   PCURSOR_SIZENS },
        { "ns-resize",           PCURSOR_SIZENS },
        { "row-resize",          PCURSOR_SIZENS },
        { "n-resize",            PCURSOR_SIZENS },
        { "s-resize",            PCURSOR_SIZENS },
        { "nwse-resize",         PCURSOR_SIZENWSE },
        { "bd_double_arrow",     PCURSOR_SIZENWSE },
        { "nw-resize",           PCURSOR_SIZENWSE },
        { "se-resize",           PCURSOR_SIZENWSE },
        { "nesw-resize",         PCURSOR_SIZENESW },
        { "fd_double_arrow",     PCURSOR_SIZENESW },
        { "ne-resize",           PCURSOR_SIZENESW },
        { "sw-resize",           PCURSOR_SIZENESW },
        { "fleur",               PCURSOR_SIZEALL },
        { "move",                PCURSOR_SIZEALL },
        { "all-scroll",          PCURSOR_SIZEALL },
    };

    for (size_t ni = 0; ni < sizeof(k_std) / sizeof(k_std[0]); ni++) {
        for (int ti = 0; ti < 3; ti++) {
            if (ti > 0 && strcmp(themes[ti], themes[0]) == 0) continue;
            if (ti == 2 && strcmp(themes[2], themes[1]) == 0) continue;
            for (int si = 0; si < 9; si++) {
                if (sizes[si] <= 0) continue;
                xcur_images_t *imgs = fn_load(k_std[ni].name, themes[ti], sizes[si]);
                if (!imgs) continue;
                for (int k = 0; k < imgs->nimage; k++) {
                    const xcur_image_t *im = imgs->images[k];
                    if (!im || !im->pixels || im->width == 0 || im->height == 0 ||
                        im->width > 128u || im->height > 128u) continue;
                    uint64_t h = hash_cursor_u32(im->width, im->height, im->xhot, im->yhot, im->pixels);
                    add_cursor_theme_hash(s, h, k_std[ni].shape);
                }
                fn_destroy(imgs);
            }
        }
    }
    fprintf(stderr, "[portal:%d] Pre-hashed %d host Xcursor theme bitmaps -> native Win98 cursors\n",
            s->disp_num, s->cursor_hash_count);
}

static int map_cursor_name_to_shape(const char *name) {
    if (!name || !name[0]) return -1;
    if (strcmp(name, "left_ptr") == 0 || strcmp(name, "default") == 0 ||
        strcmp(name, "arrow") == 0 || strcmp(name, "top_left_arrow") == 0 ||
        strcmp(name, "right_ptr") == 0 || strcmp(name, "context-menu") == 0 ||
        strcmp(name, "X_cursor") == 0)
        return PCURSOR_ARROW;

    if (strcmp(name, "xterm") == 0 || strcmp(name, "text") == 0 ||
        strcmp(name, "ibeam") == 0 || strcmp(name, "vertical-text") == 0 ||
        strcmp(name, "caret") == 0)
        return PCURSOR_IBEAM;

    if (strcmp(name, "hand") == 0 || strcmp(name, "hand1") == 0 ||
        strcmp(name, "hand2") == 0 || strcmp(name, "pointer") == 0 ||
        strcmp(name, "pointing_hand") == 0 || strcmp(name, "openhand") == 0 ||
        strcmp(name, "closedhand") == 0 || strcmp(name, "grab") == 0 ||
        strcmp(name, "grabbing") == 0 || strcmp(name, "link") == 0 ||
        strcmp(name, "alias") == 0 || strcmp(name, "dnd-link") == 0)
        return PCURSOR_HAND;

    if (strcmp(name, "watch") == 0 || strcmp(name, "wait") == 0 ||
        strcmp(name, "clock") == 0)
        return PCURSOR_WAIT;

    if (strcmp(name, "left_ptr_watch") == 0 || strcmp(name, "progress") == 0 ||
        strcmp(name, "half-busy") == 0)
        return PCURSOR_APPSTARTING;

    if (strcmp(name, "crosshair") == 0 || strcmp(name, "cross") == 0 ||
        strcmp(name, "tcross") == 0 || strcmp(name, "plus") == 0 ||
        strcmp(name, "cell") == 0)
        return PCURSOR_CROSS;

    if (strcmp(name, "not-allowed") == 0 || strcmp(name, "no-drop") == 0 ||
        strcmp(name, "crossed_circle") == 0 || strcmp(name, "pirate") == 0 ||
        strcmp(name, "forbidden") == 0 || strcmp(name, "dnd-none") == 0 ||
        strcmp(name, "circle") == 0)
        return PCURSOR_NO;

    if (strcmp(name, "sb_h_double_arrow") == 0 || strcmp(name, "ew-resize") == 0 ||
        strcmp(name, "e-resize") == 0 || strcmp(name, "w-resize") == 0 ||
        strcmp(name, "col-resize") == 0 || strcmp(name, "size_hor") == 0 ||
        strcmp(name, "h_double_arrow") == 0 || strcmp(name, "left_side") == 0 ||
        strcmp(name, "right_side") == 0 || strcmp(name, "split_h") == 0)
        return PCURSOR_SIZEWE;

    if (strcmp(name, "sb_v_double_arrow") == 0 || strcmp(name, "ns-resize") == 0 ||
        strcmp(name, "n-resize") == 0 || strcmp(name, "s-resize") == 0 ||
        strcmp(name, "row-resize") == 0 || strcmp(name, "size_ver") == 0 ||
        strcmp(name, "v_double_arrow") == 0 || strcmp(name, "top_side") == 0 ||
        strcmp(name, "bottom_side") == 0 || strcmp(name, "split_v") == 0)
        return PCURSOR_SIZENS;

    if (strcmp(name, "nwse-resize") == 0 || strcmp(name, "nw-resize") == 0 ||
        strcmp(name, "se-resize") == 0 || strcmp(name, "size_fdiag") == 0 ||
        strcmp(name, "bd_double_arrow") == 0 || strcmp(name, "top_left_corner") == 0 ||
        strcmp(name, "bottom_right_corner") == 0 || strcmp(name, "fdiag") == 0)
        return PCURSOR_SIZENWSE;

    if (strcmp(name, "nesw-resize") == 0 || strcmp(name, "ne-resize") == 0 ||
        strcmp(name, "sw-resize") == 0 || strcmp(name, "size_bdiag") == 0 ||
        strcmp(name, "fd_double_arrow") == 0 || strcmp(name, "top_right_corner") == 0 ||
        strcmp(name, "bottom_left_corner") == 0 || strcmp(name, "bdiag") == 0)
        return PCURSOR_SIZENESW;

    if (strcmp(name, "fleur") == 0 || strcmp(name, "move") == 0 ||
        strcmp(name, "all-scroll") == 0 || strcmp(name, "size_all") == 0 ||
        strcmp(name, "dnd-move") == 0)
        return PCURSOR_SIZEALL;

    if (strcmp(name, "none") == 0 || strcmp(name, "blank") == 0)
        return PCURSOR_NONE;

    return -1;
}

static void check_and_send_cursor(session_t *s) {
    if (s->use_stage3 || !s->xfixes_avail || !s->dpy) return;
    XFixesCursorImage *ci = XFixesGetCursorImage(s->dpy);
    if (!ci) return;

    if (ci->cursor_serial != 0 && ci->cursor_serial == s->last_cursor_serial) {
        XFree(ci);
        return;
    }
    s->last_cursor_serial = ci->cursor_serial;

    int shape = map_cursor_name_to_shape(ci->name);

    /* Detect fully transparent / blank cursor (e.g. HTML5 fullscreen video hiding pointer) */
    int any_visible = 0;
    if (ci->width > 0 && ci->height > 0 && ci->pixels) {
        size_t npx = (size_t)ci->width * (size_t)ci->height;
        for (size_t i = 0; i < npx; i++) {
            if (((ci->pixels[i] >> 24) & 0xFFUL) >= 16UL) {
                any_visible = 1;
                break;
            }
        }
    }
    if (!any_visible) {
        shape = PCURSOR_NONE;
    }

    if (any_visible && shape < 0 && s->cursor_hash_count > 0 &&
        ci->width > 0 && ci->height > 0 && ci->pixels) {
        uint64_t bh = hash_cursor_ulong(ci->width, ci->height, ci->xhot, ci->yhot, ci->pixels);
        shape = lookup_cursor_theme_hash(s, bh);
    }

    if (shape >= 0) {
        if ((uint8_t)shape != s->last_cursor_shape) {
            s->last_cursor_shape = (uint8_t)shape;
            s->last_cursor_hash = 0;
            portal_cursor_t cur;
            memset(&cur, 0, sizeof(cur));
            cur.shape = (uint8_t)shape;
            wbuf_append_msg(&s->wb, PMSG_CURSOR_SHAPE, &cur, sizeof(cur));
            wbuf_flush(&s->wb, s->sock);
        }
        XFree(ci);
        return;
    }

    /* Custom cursor image: un-premultiply and scale into <=32x32 BGRA */
    uint32_t sw = ci->width, sh = ci->height;
    uint32_t dw = sw, dh = sh;
    if (dw > 32u || dh > 32u) {
        if (dw >= dh) {
            dh = (dh * 32u + dw / 2u) / dw;
            dw = 32u;
        } else {
            dw = (dw * 32u + dh / 2u) / dh;
            dh = 32u;
        }
    }
    if (dw < 1u) dw = 1u;
    if (dh < 1u) dh = 1u;

    uint32_t hx = sw ? ((uint32_t)ci->xhot * dw) / sw : 0u;
    uint32_t hy = sh ? ((uint32_t)ci->yhot * dh) / sh : 0u;
    if (hx >= dw) hx = dw - 1u;
    if (hy >= dh) hy = dh - 1u;

    uint8_t pkt[sizeof(portal_cursor_t) + 32u * 32u * 4u];
    portal_cursor_t *ch = (portal_cursor_t *)pkt;
    uint32_t *dst_px = (uint32_t *)(pkt + sizeof(portal_cursor_t));
    memset(ch, 0, sizeof(*ch));
    ch->shape = PCURSOR_CUSTOM;
    ch->w     = (uint8_t)dw;
    ch->h     = (uint8_t)dh;
    ch->hot_x = (uint8_t)hx;
    ch->hot_y = (uint8_t)hy;

    for (uint32_t dy = 0; dy < dh; dy++) {
        uint32_t sy0 = (dy * sh) / dh;
        uint32_t sy1 = ((dy + 1u) * sh) / dh;
        if (sy1 <= sy0) sy1 = sy0 + 1u;
        if (sy1 > sh) sy1 = sh;
        for (uint32_t dx = 0; dx < dw; dx++) {
            uint32_t sx0 = (dx * sw) / dw;
            uint32_t sx1 = ((dx + 1u) * sw) / dw;
            if (sx1 <= sx0) sx1 = sx0 + 1u;
            if (sx1 > sw) sx1 = sw;

            uint64_t sum_a = 0, sum_r = 0, sum_g = 0, sum_b = 0, cnt = 0;
            for (uint32_t sy = sy0; sy < sy1; sy++) {
                const unsigned long *row = ci->pixels + (size_t)sy * (size_t)sw;
                for (uint32_t sx = sx0; sx < sx1; sx++) {
                    /* XFixesCursorImage pixels are premultiplied ARGB in low 32 bits */
                    uint32_t p = (uint32_t)(row[sx] & 0xFFFFFFFFUL);
                    uint32_t a = (p >> 24) & 0xFFu;
                    uint32_t r = (p >> 16) & 0xFFu;
                    uint32_t g = (p >> 8)  & 0xFFu;
                    uint32_t b =  p        & 0xFFu;
                    sum_a += a;
                    sum_r += r;
                    sum_g += g;
                    sum_b += b;
                    cnt++;
                }
            }
            uint32_t oa = cnt ? (uint32_t)((sum_a + cnt / 2u) / cnt) : 0u;
            uint32_t or_ = 0, og = 0, ob = 0;
            if (sum_a > 0) {
                /* Un-premultiply: sum_r is already alpha-weighted! */
                or_ = (uint32_t)((sum_r * 255ULL + sum_a / 2u) / sum_a);
                og  = (uint32_t)((sum_g * 255ULL + sum_a / 2u) / sum_a);
                ob  = (uint32_t)((sum_b * 255ULL + sum_a / 2u) / sum_a);
                if (or_ > 255u) or_ = 255u;
                if (og  > 255u) og  = 255u;
                if (ob  > 255u) ob  = 255u;
            }
            dst_px[(size_t)dy * dw + dx] = (oa << 24) | (or_ << 16) | (og << 8) | ob;
        }
    }

    size_t total_len = sizeof(portal_cursor_t) + (size_t)dw * (size_t)dh * 4u;
    uint64_t hval = fnv1a_64(pkt, total_len);
    if (s->last_cursor_shape != PCURSOR_CUSTOM || hval != s->last_cursor_hash) {
        s->last_cursor_shape = PCURSOR_CUSTOM;
        s->last_cursor_hash = hval;
        wbuf_append_msg(&s->wb, PMSG_CURSOR_SHAPE, pkt, (uint32_t)total_len);
        wbuf_flush(&s->wb, s->sock);
    }
    XFree(ci);
}

static int win_has_window_type(session_t *s, Window w, Atom target) {
    if (w == None || target == None || s->atom_net_wm_window_type == None) return 0;
    Atom actual_type = None;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *prop = NULL;
    int found = 0;
    if (XGetWindowProperty(s->dpy, w, s->atom_net_wm_window_type,
                           0, 16L, False, XA_ATOM,
                           &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == Success && prop) {
        if (actual_fmt == 32) {
            const unsigned long *atoms = (const unsigned long *)prop;
            for (unsigned long i = 0; i < nitems; i++) {
                if ((Atom)atoms[i] == target) { found = 1; break; }
            }
        }
        XFree(prop);
    }
    return found;
}

static int win_is_popup_window_type(session_t *s, Window w) {
    if (w == None || s->atom_net_wm_window_type == None) return 0;
    Atom actual_type = None;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *prop = NULL;
    int is_pop = 0;
    if (XGetWindowProperty(s->dpy, w, s->atom_net_wm_window_type,
                           0, 16L, False, XA_ATOM,
                           &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == Success && prop) {
        if (actual_fmt == 32) {
            const unsigned long *atoms = (const unsigned long *)prop;
            for (unsigned long i = 0; i < nitems; i++) {
                Atom a = (Atom)atoms[i];
                if (a == s->atom_net_wm_window_type_menu ||
                    a == s->atom_net_wm_window_type_popup_menu ||
                    a == s->atom_net_wm_window_type_dropdown ||
                    a == s->atom_net_wm_window_type_tooltip ||
                    a == s->atom_net_wm_window_type_combo ||
                    a == s->atom_net_wm_window_type_dnd ||
                    a == s->atom_net_wm_window_type_notification) {
                    is_pop = 1;
                    break;
                }
            }
        }
        XFree(prop);
    }
    return is_pop;
}

/* Resolve popup/dialog parent: WM_TRANSIENT_FOR -> WM_CLIENT_LEADER -> currently focused -> 0 */
static uint16_t resolve_parent_win_id(session_t *s, Window w, Window leader, int need_parent) {
    Window trans = None;
    if (w != None && XGetTransientForHint(s->dpy, w, &trans) && trans != None && trans != w) {
        portal_xwin_t *par = find_xwin_by_xid(s, trans);
        if (par) return par->win_id;
    }
    if (leader != None) {
        portal_xwin_t *par = find_xwin_by_xid(s, leader);
        if (par && par->xwin != w) return par->win_id;
        int start = s->uniform_wins ? 1 : 0;
        portal_xwin_t *fallback = NULL;
        for (int i = start; i < MAX_APP_WINS; i++) {
            portal_xwin_t *cand = &s->wins[i];
            if (!cand->in_use || cand->xwin == w || cand->is_popup) continue;
            if (cand->client_leader == leader) {
                if (cand->focused) return cand->win_id;
                if (!fallback) fallback = cand;
            }
        }
        if (fallback) return fallback->win_id;
    }
    if (need_parent) {
        int start = s->uniform_wins ? 1 : 0;
        for (int i = start; i < MAX_APP_WINS; i++) {
            if (s->wins[i].in_use && s->wins[i].xwin != w &&
                !s->wins[i].is_popup && s->wins[i].focused) {
                return s->wins[i].win_id;
            }
        }
    }
    return 0;
}

static void unbind_xwin_stage3_slot(session_t *s, portal_xwin_t *pw) {
    if (!pw) return;
    if (pw->s3_slot < 0) {
        pw->stage3_epoch = 0;
        pw->slot_ready   = 0;
        return;
    }
    if ((uint32_t)pw->s3_slot < STAGE3_MAX_SLOTS &&
        pw->stage3_epoch != 0u &&
        s->early_ready_epoch[pw->s3_slot] == pw->stage3_epoch) {
        s->early_ready_epoch[pw->s3_slot] = 0;
    }
    if (s->use_stage3 && s->s3_fd >= 0) {
        stage3_ctrl_msg_t cm;
        memset(&cm, 0, sizeof(cm));
        cm.magic = STAGE3_CTRL_MAGIC;
        cm.cmd   = S3CMD_UNBIND_SURFACE;
        cm.slot  = (uint16_t)pw->s3_slot;
        stage3_send(s->s3_fd, &cm, -1);
    }
    pw->s3_slot       = -1;
    pw->stage3_epoch  = 0;
    pw->slot_ready    = 0;
    pw->bound_serial  = 0;
    pw->bound_surf_id = 0;
}

static void send_post_open_metadata(session_t *s, portal_xwin_t *pw) {
    if (!pw || !pw->opened_on_guest) return;
    if (!pw->is_popup) {
        send_size_hints_w(s, pw, 1);
    }
    query_and_send_input_shape(s, pw, 1);
    if (!pw->is_popup) {
        check_and_send_icon_w(s, pw);
        check_and_send_attention_w(s, pw);
    }
}

static void bind_xwin_stage3_slot(session_t *s, portal_xwin_t *pw) {
    if (!s->use_stage3 || s->s3_fd < 0 || s->s3_client_id < 0 || !pw) return;
    if (pw->wl_serial == 0 && pw->wl_surf_id == 0) return;

    /* Skip redundant rebind if this exact Wayland surface is already bound */
    if (pw->s3_slot >= 0 &&
        pw->wl_serial == pw->bound_serial &&
        pw->wl_surf_id == pw->bound_surf_id) {
        return;
    }

    if (pw->s3_slot >= 0) {
        unbind_xwin_stage3_slot(s, pw);
    }

    stage3_ctrl_msg_t cm;
    memset(&cm, 0, sizeof(cm));
    cm.magic      = STAGE3_CTRL_MAGIC;
    cm.cmd        = S3CMD_BIND_SURFACE;
    cm.slot       = (uint16_t)s->s3_client_id;
    cm.x          = pw->x;
    cm.y          = pw->y;
    cm.w          = pw->w ? pw->w : 640;
    cm.h          = pw->h ? pw->h : 480;
    cm.visible    = pw->visible ? 1u : 0u;
    cm.key_g      = (uint8_t)((pw->is_popup ? S3F_POPUP : 0u) | (pw->focused ? S3F_FOCUSED : 0u));
    cm.wl_serial  = pw->wl_serial;
    cm.wl_surf_id = pw->wl_surf_id;

    stage3_ctrl_reply_t rep;
    memset(&rep, 0, sizeof(rep));
    if (stage3_call_sync(s, &cm, -1, &rep) != 0 || !rep.ok) {
        fprintf(stderr, "[portal:%d] WARN: S3CMD_BIND_SURFACE failed for win=%u xwin=0x%lx\n",
                s->disp_num, (unsigned)pw->win_id, (unsigned long)pw->xwin);
        return;
    }

    pw->s3_slot       = (int)rep.slot;
    pw->stage3_epoch  = rep.epoch;
    pw->slot_ready    = 0;
    if ((rep.pad & 1u) != 0u ||
        ((uint32_t)rep.slot < STAGE3_MAX_SLOTS && rep.epoch != 0u &&
         s->early_ready_epoch[rep.slot] == rep.epoch)) {
        pw->slot_ready = 1u;
    }
    pw->bound_serial  = pw->wl_serial;
    pw->bound_surf_id = pw->wl_surf_id;
    pw->key_rgb       = ((uint32_t)rep.key_r << 16) | ((uint32_t)rep.key_g << 8) | (uint32_t)rep.key_b;

    if (!s->uniform_wins && pw->win_id == 0) {
        int first_open = !pw->opened_on_guest;
        pw->opened_on_guest = 1;
        portal_slot_update_t su;
        memset(&su, 0, sizeof(su));
        su.win_id  = 0;
        su.slot    = rep.slot;
        su.key_rgb = pw->key_rgb;
        su.epoch   = pw->stage3_epoch;
        wbuf_append_msg_w(&s->wb, PMSG_SLOT_UPDATE, 0, &su, sizeof(su));
        if (pw->slot_ready) {
            portal_slot_ready_t sr;
            memset(&sr, 0, sizeof(sr));
            sr.win_id = 0;
            sr.slot   = rep.slot;
            sr.epoch  = pw->stage3_epoch;
            wbuf_append_msg_w(&s->wb, PMSG_SLOT_READY, 0, &sr, sizeof(sr));
        }
        wbuf_flush(&s->wb, s->sock);
        fprintf(stderr, "[portal:%d] Main window bound -> Stage-3 slot %u (epoch=%u ready=%u key=#%06x)\n",
                s->disp_num, (unsigned)rep.slot, pw->stage3_epoch, (unsigned)pw->slot_ready, pw->key_rgb);
        if (first_open) {
            check_and_send_csd_w(s, pw);
            check_and_send_title_w(s, pw);
            send_post_open_metadata(s, pw);
            if (pw->is_fullscreen) {
                portal_fullscreen_t fs = { 1, { 0, 0, 0 } };
                wbuf_append_msg_w(&s->wb, PMSG_FULLSCREEN, 0, &fs, sizeof(fs));
                wbuf_flush(&s->wb, s->sock);
            }
        }
    } else if (!pw->opened_on_guest) {
        pw->opened_on_guest = 1;
        pw->csd_sent        = 1;
        portal_subwin_open_t sw;
        memset(&sw, 0, sizeof(sw));
        sw.win_id        = pw->win_id;
        sw.parent_win_id = pw->parent_win_id;
        sw.slot          = rep.slot;
        sw.flags         = (uint16_t)(
            (pw->is_transient    ? PSUBWIN_TRANSIENT       : 0u) |
            (pw->is_popup        ? PSUBWIN_POPUP           : 0u) |
            (pw->is_csd          ? PSUBWIN_CSD             : 0u) |
            (pw->is_fullscreen   ? PSUBWIN_FULLSCREEN      : 0u) |
            (pw->no_resize       ? PSUBWIN_NO_RESIZE       : 0u) |
            (pw->clickthrough    ? PSUBWIN_CLICKTHROUGH    : 0u) |
            (pw->self_moveresize ? PSUBWIN_SELF_MOVERESIZE : 0u) |
            (pw->is_maximized    ? PSUBWIN_MAXIMIZED       : 0u)
        );
        if (s->use_stage3 && pw->s3_slot >= 0 && (uint32_t)pw->s3_slot < STAGE3_MAX_SLOTS && !pw->slot_ready) {
            sw.flags |= PSUBWIN_WAIT_READY;
        }
        sw.x             = pw->x;
        sw.y             = pw->y;
        sw.w             = pw->w;
        sw.h             = pw->h;
        sw.key_rgb       = pw->key_rgb;
        sw.min_w         = pw->min_w;
        sw.min_h         = pw->min_h;
        sw.epoch         = pw->stage3_epoch;
        if (!pw->is_popup) {
            fetch_window_title_cp1252(s, pw->xwin, sw.title, sizeof(sw.title));
            if (!sw.title[0]) snprintf(sw.title, sizeof(sw.title), "Linux Window");
            snprintf(pw->last_title, sizeof(pw->last_title), "%s", sw.title);
        }
        wbuf_append_msg_w(&s->wb, PMSG_SUBWIN_OPEN, pw->win_id, &sw, sizeof(sw));
        wbuf_flush(&s->wb, s->sock);
        fprintf(stderr, "[portal:%d] Window win=%u (%s, flags=0x%04x) opened -> slot %u epoch=%u ready=%u (%dx%d @ %d,%d, '%s')\n",
                s->disp_num, (unsigned)pw->win_id,
                pw->is_popup ? "POPUP" : (pw->is_transient ? "DIALOG" : "TOPLEVEL"),
                (unsigned)sw.flags,
                (unsigned)rep.slot, pw->stage3_epoch, (unsigned)pw->slot_ready,
                (int)pw->w, (int)pw->h, (int)pw->x, (int)pw->y, sw.title);
        send_post_open_metadata(s, pw);
    } else {
        portal_slot_update_t su;
        memset(&su, 0, sizeof(su));
        su.win_id  = pw->win_id;
        su.slot    = rep.slot;
        su.key_rgb = pw->key_rgb;
        su.epoch   = pw->stage3_epoch;
        wbuf_append_msg_w(&s->wb, PMSG_SLOT_UPDATE, pw->win_id, &su, sizeof(su));
        if (pw->slot_ready) {
            portal_slot_ready_t sr;
            memset(&sr, 0, sizeof(sr));
            sr.win_id = pw->win_id;
            sr.slot   = rep.slot;
            sr.epoch  = pw->stage3_epoch;
            wbuf_append_msg_w(&s->wb, PMSG_SLOT_READY, pw->win_id, &sr, sizeof(sr));
        }
        wbuf_flush(&s->wb, s->sock);
    }
}

static void release_portal_xwin(session_t *s, portal_xwin_t *pw, int send_guest_close) {
    if (!pw || !pw->in_use) return;
    uint16_t old_id = pw->win_id;
    Window old_xwin = pw->xwin;
    int was_focused = pw->focused ? 1 : 0;

    /* Wave 5 Reverse Close Order: notify Win98 FIRST so it starts destroying the HWND
     * and repainting the desktop immediately, BEFORE S3CMD_UNBIND_SURFACE engages
     * win98-compositor's frozen-texture tombstone hold! */
    if (send_guest_close && pw->opened_on_guest && (s->uniform_wins || old_id > 0)) {
        portal_subwin_close_t sc;
        sc.win_id = old_id;
        sc.pad    = 0;
        wbuf_append_msg_w(&s->wb, PMSG_SUBWIN_CLOSE, old_id, &sc, sizeof(sc));
        wbuf_flush(&s->wb, s->sock);
        fprintf(stderr, "[portal:%d] Window win=%u closed\n", s->disp_num, (unsigned)old_id);
    }

    wm_destroy_sync_alarm(s, pw);
    unbind_xwin_stage3_slot(s, pw);
    wm_stack_remove(s, old_xwin);

    tracked_xwin_t *tw = find_tracked_xwin(s, old_xwin);
    if (tw) {
        tw->win_id     = -1;
        tw->wl_serial  = 0;
        tw->wl_surf_id = 0;
    }

    for (int i = 1; i < MAX_APP_WINS; i++) {
        if (s->wins[i].in_use && s->wins[i].parent_win_id == old_id) {
            s->wins[i].parent_win_id = 0;
        }
    }

    if (s->uniform_wins || old_id > 0) {
        memset(pw, 0, sizeof(*pw));
        pw->s3_slot = -1;
    } else {
        pw->xwin                = None;
        pw->mapped              = 0;
        pw->focused             = 0;
        pw->wl_serial           = 0;
        pw->wl_surf_id          = 0;
        pw->stage3_epoch        = 0;
        pw->slot_ready          = 0;
        pw->is_fullscreen       = 0;
        pw->configure_in_flight = false;
        pw->has_pending_resize  = false;
        pw->inflight_sync_val   = 0;
    }

    wm_update_client_lists(s);
    if (was_focused) {
        wm_unfocus_all(s);
    }
}

static void get_workarea_bounds(const session_t *s, int *out_l, int *out_t, int *out_r, int *out_b) {
    int sw = s->screen_w ? (int)s->screen_w : 1600;
    int sh = s->screen_h ? (int)s->screen_h : 1200;
    if (s->has_workarea && s->wa_right > s->wa_left + 160 && s->wa_bottom > s->wa_top + 120) {
        *out_l = (int)s->wa_left;
        *out_t = (int)s->wa_top;
        *out_r = (int)s->wa_right;
        *out_b = (int)s->wa_bottom;
    } else {
        *out_l = 0;
        *out_t = 0;
        *out_r = sw;
        *out_b = (sh > 160) ? (sh - 28) : sh;
    }
}

static void clamp_rect_to_workarea(int *x, int *y, int w, int h, int wl, int wt, int wr, int wb) {
    if (wr - wl < 160) wr = wl + 160;
    if (wb - wt < 120) wb = wt + 120;
    if (*x + w > wr) *x = wr - w;
    if (*y + h > wb) *y = wb - h;
    if (*x < wl) *x = wl;
    if (*y < wt) *y = wt;
}

/* Pre-map comprehensive inspection of ALL X11 window properties */
static void inspect_window_properties(session_t *s, portal_xwin_t *pw,
                                      int *out_is_splash, int *out_has_pos) {
    Window w = pw->xwin;
    int is_splash = win_has_window_type(s, w, s->atom_net_wm_window_type_splash);
    int is_notif  = win_has_window_type(s, w, s->atom_net_wm_window_type_notification);
    int is_pop    = pw->override_redirect || win_is_popup_window_type(s, w);
    Window trans  = None;
    int has_trans = (XGetTransientForHint(s->dpy, w, &trans) && trans != None);
    int is_dialog = !is_pop && (has_trans ||
                    win_has_window_type(s, w, s->atom_net_wm_window_type_dialog) ||
                    win_has_window_type(s, w, s->atom_net_wm_window_type_utility));

    pw->is_popup      = is_pop ? 1 : 0;
    pw->is_transient  = is_dialog ? 1 : 0;
    pw->client_leader = query_window_client_leader(s, w);
    pw->parent_win_id = is_notif ? 0u : resolve_parent_win_id(s, w, pw->client_leader, is_pop || is_dialog);

    pw->is_fullscreen = win_has_net_wm_state(s, w, s->atom_net_wm_state_fullscreen) ? 1u : 0u;
    pw->max_horz      = win_has_net_wm_state(s, w, s->atom_net_wm_state_max_horz)   ? 1u : 0u;
    pw->max_vert      = win_has_net_wm_state(s, w, s->atom_net_wm_state_max_vert)   ? 1u : 0u;
    pw->is_maximized  = (pw->max_horz && pw->max_vert) ? 1u : 0u;

    query_window_wm_hints(s, pw);
    query_window_protocols(s, pw);

    int no_resize = 0, has_pos = 0;
    query_window_size_hints(s, w, &pw->size_hints, &no_resize, &has_pos);
    pw->no_resize = no_resize;
    pw->min_w     = (pw->size_hints.flags & PSH_MIN_SIZE) ? pw->size_hints.min_w : 0;
    pw->min_h     = (pw->size_hints.flags & PSH_MIN_SIZE) ? pw->size_hints.min_h : 0;

    uint8_t csd = 0, self_mr = 0;
    query_window_csd(s, pw, &csd, &self_mr, NULL, NULL);
    pw->is_csd          = csd;
    pw->self_moveresize = self_mr;

    if (out_is_splash) *out_is_splash = is_splash;
    if (out_has_pos)   *out_has_pos   = has_pos;
}

/* Open a tracked O-R popup on Stage-3 (called on MapNotify or lazy ConfigureNotify growth) */
static void open_or_popup_window(session_t *s, tracked_xwin_t *tw) {
    if (!s->use_stage3 || !tw || !tw->in_use || tw->input_only || tw->xwin == None) return;
    Window w = tw->xwin;
    portal_xwin_t *pw = find_xwin_by_xid(s, w);
    if (!pw) {
        Window leader = query_window_client_leader(s, w);
        int is_notif = win_has_window_type(s, w, s->atom_net_wm_window_type_notification);
        uint16_t parent_id = is_notif ? 0u : resolve_parent_win_id(s, w, leader, 1);
        pw = alloc_subwin(s, w, 1, 0, parent_id);
        if (!pw) return;
        pw->client_leader     = leader;
        pw->override_redirect = 1;
        pw->is_popup          = 1;
        tw->win_id            = (int)pw->win_id;
    }
    XSelectInput(s->dpy, w, StructureNotifyMask | PropertyChangeMask);
    if (s->xshape_avail) {
        XShapeSelectInput(s->dpy, w, ShapeNotifyMask);
    }
    /* NEVER call XMoveWindow on override-redirect popups! */
    pw->x       = tw->x;
    pw->y       = tw->y;
    pw->w       = tw->w;
    pw->h       = tw->h;
    pw->mapped  = 1;
    pw->visible = 1;
    if (tw->wl_serial)  pw->wl_serial  = tw->wl_serial;
    if (tw->wl_surf_id) pw->wl_surf_id = tw->wl_surf_id;

    query_and_send_input_shape(s, pw, 0);
    bind_xwin_stage3_slot(s, pw);
}

static void wm_fit_window_stage2(session_t *s, Window w) {
    if (is_internal_xwin(s, w)) return;
    Window trans = None;
    if (XGetTransientForHint(s->dpy, w, &trans) && trans != None) {
        XWindowAttributes attr;
        if (XGetWindowAttributes(s->dpy, w, &attr)) {
            int nw = attr.width  > s->cur_w ? s->cur_w : (attr.width  < 100 ? 320 : attr.width);
            int nh = attr.height > s->cur_h ? s->cur_h : (attr.height < 60  ? 200 : attr.height);
            int nx = (s->cur_w - nw) / 2;
            int ny = (s->cur_h - nh) / 2;
            XMoveResizeWindow(s->dpy, w, nx, ny, (unsigned)nw, (unsigned)nh);
        }
        return;
    }
    XSetWindowBorderWidth(s->dpy, w, 0);
    XMoveResizeWindow(s->dpy, w, 0, 0, s->cur_w, s->cur_h);
    s->wins[0].xwin = w;
    s->wins[0].mapped = 1;
    wm_update_active_window(s, w);
}

static void wm_resize_all(session_t *s) {
    wm_update_workarea(s);
    if (s->use_stage3) {
        if (!s->uniform_wins && s->wins[0].xwin != None) {
            wm_request_client_resize(s, &s->wins[0], s->wins[0].w, s->wins[0].h, 0);
        }
        XFlush(s->dpy);
        return;
    }
    Window r, p, *children = NULL;
    unsigned n = 0;
    if (!XQueryTree(s->dpy, s->root, &r, &p, &children, &n)) return;
    for (unsigned i = 0; i < n; i++) {
        if (is_internal_xwin(s, children[i])) continue;
        XWindowAttributes attr;
        if (!XGetWindowAttributes(s->dpy, children[i], &attr)) continue;
        if (attr.override_redirect || attr.map_state != IsViewable) continue;
        wm_fit_window_stage2(s, children[i]);
    }
    if (children) XFree(children);
    XFlush(s->dpy);
}

static void wm_pump_events(session_t *s) {
    while (XPending(s->dpy) > 0) {
        XEvent ev;
        XNextEvent(s->dpy, &ev);

        if (s->clip && xwm_clip_handle_event(s->clip, &ev)) {
            continue;
        }

        if (ev.type == CreateNotify) {
            XCreateWindowEvent *ce = &ev.xcreatewindow;
            if (ce->parent != s->root || is_internal_xwin(s, ce->window)) continue;
            tracked_xwin_t *tw = ensure_tracked_xwin(s, ce->window, ce->override_redirect ? 1 : 0);
            if (tw) {
                tw->x = (int16_t)ce->x;
                tw->y = (int16_t)ce->y;
                tw->w = (uint16_t)(ce->width  > 0 ? ce->width  : 1);
                tw->h = (uint16_t)(ce->height > 0 ? ce->height : 1);
                XWindowAttributes attr;
                if (XGetWindowAttributes(s->dpy, ce->window, &attr)) {
                    tw->input_only = (attr.class == InputOnly) ? 1 : 0;
                }
                if (!tw->input_only) {
                    XSelectInput(s->dpy, ce->window, PropertyChangeMask | StructureNotifyMask);
                    if (s->xshape_avail) {
                        XShapeSelectInput(s->dpy, ce->window, ShapeNotifyMask);
                    }
                }
            }
        } else if (ev.type == MapRequest) {
            Window w = ev.xmaprequest.window;
            if (is_internal_xwin(s, w)) continue;
            XWindowAttributes attr;
            if (!XGetWindowAttributes(s->dpy, w, &attr)) continue;
            tracked_xwin_t *tw = ensure_tracked_xwin(s, w, 0);
            if (attr.class == InputOnly) {
                if (tw) tw->input_only = 1;
                XMapWindow(s->dpy, w);
                XFlush(s->dpy);
                continue;
            }
            XSelectInput(s->dpy, w, PropertyChangeMask | StructureNotifyMask);
            if (s->xshape_avail) {
                XShapeSelectInput(s->dpy, w, ShapeNotifyMask);
            }

            if (!s->use_stage3) {
                wm_fit_window_stage2(s, w);
                wm_set_allowed_actions(s, w);
                wm_set_icccm_state(s, w, NormalState);
                XMapWindow(s->dpy, w);
                if (w == s->wins[0].xwin) {
                    inspect_window_properties(s, &s->wins[0], NULL, NULL);
                    wm_set_frame_extents(s, &s->wins[0]);
                    wm_stack_raise_managed(s, &s->wins[0]);
                    if (s->wins[0].focused) {
                        wm_focus_xwin(s, &s->wins[0]);
                    }
                    check_and_send_csd_w(s, &s->wins[0]);
                    send_size_hints_w(s, &s->wins[0], 1);
                    query_and_send_input_shape(s, &s->wins[0], 1);
                    check_and_send_title_w(s, &s->wins[0]);
                    check_and_send_icon_w(s, &s->wins[0]);
                    check_and_send_attention_w(s, &s->wins[0]);
                    check_and_send_cursor(s);
                } else {
                    XRaiseWindow(s->dpy, w);
                }
                if (win_has_net_wm_state(s, w, s->atom_net_wm_state_fullscreen)) {
                    wm_set_fullscreen_w(s, &s->wins[0], w, 1);
                }
                XFlush(s->dpy);
                continue;
            }

            /* Stage-3 Authoritative Rootless XWM */
            portal_xwin_t *pw = find_xwin_by_xid(s, w);
            if (pw) {
                /* Remap / restore of an existing (possibly iconified) window */
                pw->mapped = 1;
                pw->visible = 1;
                if (pw->is_minimized || pw->min_req_pending) {
                    pw->is_minimized = 0;
                    pw->min_req_pending = 0;
                    win_set_net_wm_state_atom(s, w, s->atom_net_wm_state_hidden, 0);
                    wm_set_icccm_state(s, w, NormalState);
                    if (pw->opened_on_guest) {
                        wbuf_append_msg_w(&s->wb, PMSG_RAISE, pw->win_id, NULL, 0);
                        wbuf_flush(&s->wb, s->sock);
                    }
                }
                XMapWindow(s->dpy, w);
                if (!pw->is_popup) {
                    wm_stack_raise_managed(s, pw);
                    wm_focus_xwin(s, pw);
                }
                XFlush(s->dpy);
                if (tw) {
                    if (tw->wl_serial)  pw->wl_serial  = tw->wl_serial;
                    if (tw->wl_surf_id) pw->wl_surf_id = tw->wl_surf_id;
                }
                bind_xwin_stage3_slot(s, pw);
                continue;
            }

            int is_pop_pre = win_is_popup_window_type(s, w);
            Window trans_pre = None;
            int is_dlg_pre = !is_pop_pre &&
                             ((XGetTransientForHint(s->dpy, w, &trans_pre) && trans_pre != None) ||
                              win_has_window_type(s, w, s->atom_net_wm_window_type_dialog) ||
                              win_has_window_type(s, w, s->atom_net_wm_window_type_utility));

            if (!s->uniform_wins && !is_pop_pre && !is_dlg_pre &&
                (s->wins[0].xwin == None || (!s->wins[0].mapped && !s->wins[0].is_minimized))) {
                /* Legacy non-uniform Stage-3 fallback: primary window uses win_id = 0 */
                if (s->wins[0].s3_slot >= 0) unbind_xwin_stage3_slot(s, &s->wins[0]);
                wm_destroy_sync_alarm(s, &s->wins[0]);
                pw = &s->wins[0];
                pw->in_use               = 1;
                pw->win_id               = 0;
                pw->xwin                 = w;
                pw->override_redirect    = 0;
                pw->wl_serial            = 0;
                pw->wl_surf_id           = 0;
                pw->stage3_epoch         = 0;
                pw->slot_ready           = 0;
                pw->csd_sent             = 0;
                pw->size_hints_sent      = 0;
                pw->shape_sent           = 0;
                pw->icon_sent_once       = 0;
                pw->last_icon_small_hash = 0;
                pw->last_icon_big_hash   = 0;
                pw->last_title[0]        = '\0';
                pw->wm_hints_input       = 1;
                pw->configure_in_flight  = false;
                pw->has_pending_resize   = false;
                pw->inflight_sync_val    = 0;
            } else {
                pw = alloc_subwin(s, w, is_pop_pre, is_dlg_pre, 0);
                if (!pw) {
                    /* All 15 window slots exhausted: still map cleanly in workarea */
                    int wl, wt, wr, wb;
                    get_workarea_bounds(s, &wl, &wt, &wr, &wb);
                    int nw = attr.width  < 160 ? 400 : (attr.width  > wr - wl ? wr - wl : attr.width);
                    int nh = attr.height < 120 ? 300 : (attr.height > wb - wt ? wb - wt : attr.height);
                    XMoveResizeWindow(s->dpy, w, wl + (wr - wl - nw) / 2, wt + (wb - wt - nh) / 2,
                                      (unsigned)nw, (unsigned)nh);
                    XMapWindow(s->dpy, w);
                    XFlush(s->dpy);
                    continue;
                }
            }

            if (tw) {
                tw->win_id = (int)pw->win_id;
                tw->mapped = 1;
            }
            pw->override_redirect = 0;

            /* Inspect ALL properties BEFORE deciding geometry or sending PMSG_SUBWIN_OPEN! */
            int is_splash = 0, has_pos = 0;
            inspect_window_properties(s, pw, &is_splash, &has_pos);

            int sw_lim = s->screen_w ? (int)s->screen_w : 1600;
            int sh_lim = s->screen_h ? (int)s->screen_h : 1200;
            int wl, wt, wr, wb;
            get_workarea_bounds(s, &wl, &wt, &wr, &wb);
            int wa_w = wr - wl;
            int wa_h = wb - wt;

            if (!s->uniform_wins && pw->win_id == 0) {
                if (pw->is_fullscreen) {
                    pw->x = 0; pw->y = 0;
                    pw->w = (uint16_t)sw_lim; pw->h = (uint16_t)sh_lim;
                }
            } else {
                int nw = attr.width;
                int nh = attr.height;
                int nx = attr.x;
                int ny = attr.y;

                int want_fs = pw->is_fullscreen ||
                              (!pw->is_popup && !pw->is_transient && pw->is_csd &&
                               nw >= sw_lim && nh >= sh_lim);
                if (want_fs) {
                    /* Pre-map fullscreen: map directly at full screen_w x screen_h without clamping! */
                    pw->is_fullscreen = 1;
                    win_set_net_wm_state_atom(s, w, s->atom_net_wm_state_fullscreen, 1);
                    nx = 0; ny = 0;
                    nw = sw_lim; nh = sh_lim;
                } else if (pw->is_maximized && !pw->is_popup) {
                    nx = wl; ny = wt;
                    nw = wa_w; nh = wa_h;
                } else if (pw->is_popup) {
                    if (nw < 2) nw = 100;
                    if (nh < 2) nh = 40;
                    if (nw > sw_lim) nw = sw_lim;
                    if (nh > sh_lim) nh = sh_lim;
                } else {
                    if (nw < 80) {
                        if ((pw->size_hints.flags & PSH_MIN_SIZE) && pw->size_hints.min_w > 0)
                            nw = pw->size_hints.min_w;
                        else
                            nw = pw->is_transient ? 520 : (s->cur_w ? (int)s->cur_w : 880);
                    }
                    if (nh < 60) {
                        if ((pw->size_hints.flags & PSH_MIN_SIZE) && pw->size_hints.min_h > 0)
                            nh = pw->size_hints.min_h;
                        else
                            nh = pw->is_transient ? 380 : (s->cur_h ? (int)s->cur_h : 640);
                    }
                    if ((pw->size_hints.flags & PSH_MIN_SIZE) && pw->size_hints.min_w > 0 && nw < (int)pw->size_hints.min_w)
                        nw = pw->size_hints.min_w;
                    if ((pw->size_hints.flags & PSH_MIN_SIZE) && pw->size_hints.min_h > 0 && nh < (int)pw->size_hints.min_h)
                        nh = pw->size_hints.min_h;
                    if ((pw->size_hints.flags & PSH_MAX_SIZE) && pw->size_hints.max_w > 0 && nw > (int)pw->size_hints.max_w)
                        nw = pw->size_hints.max_w;
                    if ((pw->size_hints.flags & PSH_MAX_SIZE) && pw->size_hints.max_h > 0 && nh > (int)pw->size_hints.max_h)
                        nh = pw->size_hints.max_h;

                    int max_w = (pw->is_csd || pw->no_resize) ? wa_w : (wa_w > 40 ? wa_w - 8 : wa_w);
                    int max_h = (pw->is_csd || pw->no_resize) ? wa_h : (wa_h > 60 ? wa_h - 32 : wa_h);
                    if (nw > max_w) nw = max_w;
                    if (nh > max_h) nh = max_h;

                    portal_xwin_t *par = (pw->parent_win_id > 0) ? find_xwin_by_id(s, pw->parent_win_id) : NULL;
                    if (has_pos && nx >= wl - 32 && ny >= wt - 32 && nx < wr && ny < wb) {
                        /* Honor client-requested position */
                    } else if (pw->is_transient && par) {
                        nx = (int)par->x + ((int)par->w - nw) / 2;
                        ny = (int)par->y + ((int)par->h - nh) / 2;
                    } else if (is_splash) {
                        nx = wl + (wa_w - nw) / 2;
                        ny = wt + (wa_h - nh) / 2;
                    } else {
                        int step = ((int)pw->win_id - 1) % 8;
                        nx = wl + 40 + 28 * step;
                        ny = wt + 24 + 28 * step;
                    }
                    clamp_rect_to_workarea(&nx, &ny, nw, nh, wl, wt, wr, wb);
                }

                pw->x = (int16_t)nx;
                pw->y = (int16_t)ny;
                pw->w = (uint16_t)nw;
                pw->h = (uint16_t)nh;
            }

            /* Inspect ShapeInput now that pw->w/pw->h are decided so PSUBWIN_CLICKTHROUGH is exact */
            query_and_send_input_shape(s, pw, 0);

            XSetWindowBorderWidth(s->dpy, w, 0);
            XMoveResizeWindow(s->dpy, w, pw->x, pw->y, pw->w, pw->h);
            wm_set_allowed_actions(s, w);
            wm_set_frame_extents(s, pw);
            wm_set_icccm_state(s, w, NormalState);
            pw->mapped  = 1;
            pw->visible = 1;
            XMapWindow(s->dpy, w);
            if (!pw->is_popup) {
                wm_stack_raise_managed(s, pw);
                if (s->uniform_wins || pw->win_id > 0 || s->wins[0].focused) {
                    wm_focus_xwin(s, pw);
                }
            }
            XFlush(s->dpy);

            if (tw) {
                if (tw->wl_serial)  pw->wl_serial  = tw->wl_serial;
                if (tw->wl_surf_id) pw->wl_surf_id = tw->wl_surf_id;
            }
            bind_xwin_stage3_slot(s, pw);
        } else if (ev.type == ConfigureRequest) {
            XConfigureRequestEvent *cr = &ev.xconfigurerequest;
            if (is_internal_xwin(s, cr->window)) continue;
            if (!s->use_stage3) {
                Window trans = None;
                if (XGetTransientForHint(s->dpy, cr->window, &trans) && trans != None) {
                    XWindowChanges wc;
                    wc.x = cr->x; wc.y = cr->y;
                    wc.width  = cr->width  > s->cur_w ? s->cur_w : cr->width;
                    wc.height = cr->height > s->cur_h ? s->cur_h : cr->height;
                    wc.border_width = 0;
                    wc.sibling = cr->above;
                    wc.stack_mode = cr->detail;
                    XConfigureWindow(s->dpy, cr->window, (unsigned)cr->value_mask, &wc);
                } else {
                    wm_fit_window_stage2(s, cr->window);
                    wm_send_synthetic_configure(s, cr->window, 0, 0, s->cur_w, s->cur_h);
                }
                XFlush(s->dpy);
                continue;
            }
            portal_xwin_t *pw = find_xwin_by_xid(s, cr->window);
            if (pw) {
                int deny_geom = (pw->is_fullscreen || pw->is_maximized ||
                                 pw->configure_in_flight ||
                                 (!s->uniform_wins && pw->win_id == 0));
                int did_stack = 0;
                if ((cr->value_mask & CWStackMode) && !pw->override_redirect && !pw->is_popup) {
                    if (cr->detail == Above && !(cr->value_mask & CWSibling)) {
                        wm_stack_raise_managed(s, pw);
                        did_stack = 1;
                    } else if (cr->detail == Below && !(cr->value_mask & CWSibling)) {
                        XLowerWindow(s->dpy, pw->xwin);
                        wm_stack_remove(s, pw->xwin);
                        if (s->stack_count < MAX_APP_WINS) {
                            memmove(&s->stack_order[1], &s->stack_order[0],
                                    (size_t)s->stack_count * sizeof(Window));
                            s->stack_order[0] = pw->xwin;
                            s->stack_count++;
                        }
                        wm_update_client_lists(s);
                        did_stack = 1;
                    }
                }
                if (deny_geom) {
                    /* ICCCM §4.1.5: denied ConfigureRequest MUST get synthetic ConfigureNotify */
                    wm_send_synthetic_configure(s, cr->window, pw->x, pw->y, pw->w, pw->h);
                } else {
                    int old_x = (int)pw->x, old_y = (int)pw->y;
                    int old_w = (int)pw->w, old_h = (int)pw->h;
                    int nx = (cr->value_mask & CWX)      ? cr->x      : old_x;
                    int ny = (cr->value_mask & CWY)      ? cr->y      : old_y;
                    int nw = (cr->value_mask & CWWidth)  ? cr->width  : old_w;
                    int nh = (cr->value_mask & CWHeight) ? cr->height : old_h;
                    int sw_lim = s->screen_w ? (int)s->screen_w : 1600;
                    int sh_lim = s->screen_h ? (int)s->screen_h : 1200;
                    int min_w = pw->is_popup ? 2 : 80;
                    int min_h = pw->is_popup ? 2 : 60;
                    if (!pw->is_popup && (pw->size_hints.flags & PSH_MIN_SIZE)) {
                        if (pw->size_hints.min_w > min_w) min_w = pw->size_hints.min_w;
                        if (pw->size_hints.min_h > min_h) min_h = pw->size_hints.min_h;
                    }
                    int max_w = sw_lim, max_h = sh_lim;
                    if (!pw->is_popup && (pw->size_hints.flags & PSH_MAX_SIZE)) {
                        if (pw->size_hints.max_w > 0 && pw->size_hints.max_w < max_w) max_w = pw->size_hints.max_w;
                        if (pw->size_hints.max_h > 0 && pw->size_hints.max_h < max_h) max_h = pw->size_hints.max_h;
                    }
                    int clamped = 0;
                    if (nw < min_w) { nw = min_w; clamped = 1; }
                    if (nh < min_h) { nh = min_h; clamped = 1; }
                    if (nw > max_w) { nw = max_w; clamped = 1; }
                    if (nh > max_h) { nh = max_h; clamped = 1; }
                    if (!pw->is_popup) {
                        int bx = nx, by = ny;
                        clamp_rect_to_workarea(&nx, &ny, nw, nh, 0, 0, sw_lim, sh_lim);
                        if (nx != bx || ny != by) clamped = 1;
                    }
                    int geom_changed = (nx != old_x || ny != old_y || nw != old_w || nh != old_h);
                    if (geom_changed) {
                        pw->x = (int16_t)nx; pw->y = (int16_t)ny;
                        pw->w = (uint16_t)nw; pw->h = (uint16_t)nh;
                        XMoveResizeWindow(s->dpy, cr->window, nx, ny, (unsigned)nw, (unsigned)nh);
                        if (clamped) {
                            wm_send_synthetic_configure(s, cr->window, pw->x, pw->y, pw->w, pw->h);
                        }
                        send_stage3_set_rect(s, pw);
                        if (pw->opened_on_guest) {
                            portal_subwin_geom_t gm;
                            memset(&gm, 0, sizeof(gm));
                            gm.win_id = pw->win_id;
                            gm.x      = pw->x;
                            gm.y      = pw->y;
                            gm.w      = pw->w;
                            gm.h      = pw->h;
                            gm.serial = ++pw->host_geom_serial;
                            wbuf_append_msg_w(&s->wb, PMSG_SUBWIN_GEOM, pw->win_id, &gm, sizeof(gm));
                            wbuf_flush(&s->wb, s->sock);
                        }
                    } else if (!did_stack || clamped) {
                        /* ICCCM §4.1.5: no-op or clamped ConfigureRequest -> synthetic ConfigureNotify */
                        wm_send_synthetic_configure(s, cr->window, pw->x, pw->y, pw->w, pw->h);
                    }
                }
            } else {
                /* Unmapped window pre-map ConfigureRequest: apply cleanly (keep border_width=0) */
                XWindowChanges wc;
                memset(&wc, 0, sizeof(wc));
                wc.x = cr->x; wc.y = cr->y;
                wc.width = cr->width; wc.height = cr->height;
                wc.border_width = 0;
                wc.sibling = cr->above;
                wc.stack_mode = cr->detail;
                unsigned mask = (unsigned)cr->value_mask & ~(unsigned)(CWSibling | CWStackMode);
                if (mask) {
                    XConfigureWindow(s->dpy, cr->window, mask, &wc);
                }
                tracked_xwin_t *tw = find_tracked_xwin(s, cr->window);
                if (tw) {
                    if (cr->value_mask & CWX)      tw->x = (int16_t)cr->x;
                    if (cr->value_mask & CWY)      tw->y = (int16_t)cr->y;
                    if (cr->value_mask & CWWidth)  tw->w = (uint16_t)cr->width;
                    if (cr->value_mask & CWHeight) tw->h = (uint16_t)cr->height;
                }
            }
            XFlush(s->dpy);
        } else if (ev.type == MapNotify) {
            Window w = ev.xmap.window;
            if (is_internal_xwin(s, w)) continue;
            if (ev.xmap.override_redirect) {
                XWindowAttributes attr;
                if (!XGetWindowAttributes(s->dpy, w, &attr)) continue;
                tracked_xwin_t *tw = ensure_tracked_xwin(s, w, 1);
                if (attr.class == InputOnly) {
                    if (tw) tw->input_only = 1;
                    continue;
                }
                /* NEVER call XMoveWindow on override-redirect popups! */
                if (!s->use_stage3) {
                    continue;
                }
                if (tw) {
                    tw->x = (int16_t)attr.x;
                    tw->y = (int16_t)attr.y;
                    tw->w = (uint16_t)(attr.width  > 0 ? attr.width  : 1);
                    tw->h = (uint16_t)(attr.height > 0 ? attr.height : 1);
                    tw->mapped = 1;
                    tw->override_redirect = 1;
                    XSelectInput(s->dpy, w, StructureNotifyMask | PropertyChangeMask);
                    if (s->xshape_avail) {
                        XShapeSelectInput(s->dpy, w, ShapeNotifyMask);
                    }
                    if (attr.width < 4 || attr.height < 4) {
                        /* Lazy Stage-3 slot bind: track without dropping; bind once ConfigureNotify grows >= 2x2 */
                        tw->lazy_or_deferred = 1;
                    } else {
                        tw->lazy_or_deferred = 0;
                        open_or_popup_window(s, tw);
                    }
                }
            } else {
                XSelectInput(s->dpy, w, PropertyChangeMask | StructureNotifyMask);
                if (s->xshape_avail) {
                    XShapeSelectInput(s->dpy, w, ShapeNotifyMask);
                }
                portal_xwin_t *pw = find_xwin_by_xid(s, w);
                if (pw) {
                    pw->mapped = 1;
                    if (!pw->is_popup && pw->opened_on_guest) {
                        check_and_send_csd_w(s, pw);
                        check_and_send_title_w(s, pw);
                        check_and_send_icon_w(s, pw);
                        check_and_send_attention_w(s, pw);
                    }
                    if (!s->use_stage3) check_and_send_cursor(s);
                }
            }
        } else if (ev.type == ConfigureNotify) {
            if (ev.xconfigure.window == s->root && s->use_stage3) {
                if (ev.xconfigure.width >= 320 && ev.xconfigure.height >= 240) {
                    s->screen_w = (uint16_t)ev.xconfigure.width;
                    s->screen_h = (uint16_t)ev.xconfigure.height;
                    wm_update_workarea(s);
                }
            } else if (s->use_stage3 && !is_internal_xwin(s, ev.xconfigure.window)) {
                Window cw = ev.xconfigure.window;
                tracked_xwin_t *tw = find_tracked_xwin(s, cw);
                uint16_t prev_w = tw ? tw->w : 0;
                uint16_t prev_h = tw ? tw->h : 0;
                uint16_t nw = (uint16_t)(ev.xconfigure.width  > 0 ? ev.xconfigure.width  : 1);
                uint16_t nh = (uint16_t)(ev.xconfigure.height > 0 ? ev.xconfigure.height : 1);
                if (tw) {
                    tw->x = (int16_t)ev.xconfigure.x;
                    tw->y = (int16_t)ev.xconfigure.y;
                    tw->w = nw;
                    tw->h = nh;
                    tw->override_redirect = ev.xconfigure.override_redirect ? 1 : 0;
                    if (tw->lazy_or_deferred && tw->mapped && !tw->input_only &&
                        nw >= 2 && nh >= 2 && (nw > prev_w || nh > prev_h || (nw >= 4 && nh >= 4))) {
                        tw->lazy_or_deferred = 0;
                        open_or_popup_window(s, tw);
                        continue;
                    }
                }
                portal_xwin_t *pw = find_xwin_by_xid(s, cw);
                if (!pw) continue;

                /* Sommelier configure barrier: NEVER echo PMSG_SUBWIN_GEOM for our own in-flight resize! */
                if (pw->configure_in_flight) {
                    if (nw == pw->inflight_w && nh == pw->inflight_h) {
                        if (pw->inflight_sync_val == 0) {
                            wm_complete_configure_barrier(s, pw);
                        }
                    }
                    continue;
                }

                if (pw->is_popup && pw->mapped) {
                    int16_t nx = (int16_t)ev.xconfigure.x;
                    int16_t ny = (int16_t)ev.xconfigure.y;
                    if (nx != pw->x || ny != pw->y || nw != pw->w || nh != pw->h) {
                        pw->x = nx; pw->y = ny;
                        pw->w = nw; pw->h = nh;
                        send_stage3_set_rect(s, pw);
                        if (pw->opened_on_guest) {
                            portal_subwin_geom_t gm;
                            memset(&gm, 0, sizeof(gm));
                            gm.win_id = pw->win_id;
                            gm.x      = pw->x;
                            gm.y      = pw->y;
                            gm.w      = pw->w;
                            gm.h      = pw->h;
                            gm.serial = ++pw->host_geom_serial;
                            wbuf_append_msg_w(&s->wb, PMSG_SUBWIN_GEOM, pw->win_id, &gm, sizeof(gm));
                            wbuf_flush(&s->wb, s->sock);
                        }
                    }
                }
            }
        } else if (ev.type == PropertyNotify) {
            if (is_internal_xwin(s, ev.xproperty.window)) continue;
            portal_xwin_t *pw = find_xwin_by_xid(s, ev.xproperty.window);
            if (pw && !pw->is_popup) {
                Atom a = ev.xproperty.atom;
                if (a == s->atom_net_wm_name || a == XA_WM_NAME) {
                    check_and_send_title_w(s, pw);
                } else if (a == s->atom_net_wm_icon) {
                    check_and_send_icon_w(s, pw);
                } else if (a == s->atom_motif_wm_hints || a == s->atom_gtk_frame_extents) {
                    check_and_send_csd_w(s, pw);
                } else if (a == XA_WM_NORMAL_HINTS) {
                    check_and_send_size_hints_w(s, pw);
                    check_and_send_csd_w(s, pw);
                } else if (a == XA_WM_HINTS) {
                    query_window_wm_hints(s, pw);
                    check_and_send_attention_w(s, pw);
                } else if (a == s->atom_wm_protocols || a == s->atom_net_wm_sync_request_counter) {
                    query_window_protocols(s, pw);
                    check_and_send_csd_w(s, pw);
                } else if (a == s->atom_net_wm_state) {
                    check_and_send_attention_w(s, pw);
                } else if (a == s->atom_wm_client_leader) {
                    pw->client_leader = query_window_client_leader(s, pw->xwin);
                }
            }
        } else if (ev.type == ClientMessage) {
            if (s->use_stage3 && ev.xclient.format == 32 &&
                (ev.xclient.message_type == s->atom_wl_surface_serial ||
                 ev.xclient.message_type == s->atom_wl_surface_id)) {
                Window xw = ev.xclient.window;
                if (is_internal_xwin(s, xw)) continue;
                uint64_t ser = 0;
                uint32_t sid = 0;
                if (ev.xclient.message_type == s->atom_wl_surface_serial) {
                    ser = ((uint64_t)(uint32_t)ev.xclient.data.l[1] << 32) |
                          (uint32_t)ev.xclient.data.l[0];
                } else {
                    sid = (uint32_t)ev.xclient.data.l[0];
                }
                tracked_xwin_t *tw = ensure_tracked_xwin(s, xw, -1);
                if (tw) {
                    if (ser) tw->wl_serial  = ser;
                    if (sid) tw->wl_surf_id = sid;
                }
                portal_xwin_t *pw = find_xwin_by_xid(s, xw);
                if (pw) {
                    if (ser) pw->wl_serial  = ser;
                    if (sid) pw->wl_surf_id = sid;
                    if (pw->mapped || (!s->uniform_wins && pw->win_id == 0)) {
                        bind_xwin_stage3_slot(s, pw);
                    }
                }
            } else if (ev.xclient.message_type == s->atom_net_wm_state && ev.xclient.format == 32) {
                long action = ev.xclient.data.l[0];
                Atom p1     = (Atom)ev.xclient.data.l[1];
                Atom p2     = (Atom)ev.xclient.data.l[2];
                Window tw   = ev.xclient.window;
                portal_xwin_t *pw = find_xwin_by_xid(s, tw);
                if (!pw) {
                    fprintf(stderr, "[portal:%d] Ignoring _NET_WM_STATE for unknown xwin 0x%lx\n",
                            s->disp_num, (unsigned long)tw);
                    continue;
                }

                if (p1 == s->atom_net_wm_state_fullscreen || p2 == s->atom_net_wm_state_fullscreen) {
                    uint8_t want_fs;
                    if (action == 0)      want_fs = 0;
                    else if (action == 1) want_fs = 1;
                    else                  want_fs = pw->is_fullscreen ? 0u : 1u;
                    wm_set_fullscreen_w(s, pw, tw, want_fs);
                }
                int max_touched = 0;
                if (p1 == s->atom_net_wm_state_max_horz || p2 == s->atom_net_wm_state_max_horz) {
                    uint8_t mh = (action == 0) ? 0u : ((action == 1) ? 1u : (pw->max_horz ? 0u : 1u));
                    pw->max_horz = mh;
                    win_set_net_wm_state_atom(s, tw, s->atom_net_wm_state_max_horz, mh);
                    max_touched = 1;
                }
                if (p1 == s->atom_net_wm_state_max_vert || p2 == s->atom_net_wm_state_max_vert) {
                    uint8_t mv = (action == 0) ? 0u : ((action == 1) ? 1u : (pw->max_vert ? 0u : 1u));
                    pw->max_vert = mv;
                    win_set_net_wm_state_atom(s, tw, s->atom_net_wm_state_max_vert, mv);
                    max_touched = 1;
                }
                if (max_touched) {
                    uint8_t want_max = (pw->max_horz || pw->max_vert) ? 1u : 0u;
                    if (want_max != pw->is_maximized) {
                        pw->is_maximized = want_max;
                        if (pw->opened_on_guest) {
                            send_wm_action(s, pw->win_id, want_max ? PWMA_MAXIMIZE : PWMA_RESTORE);
                        }
                        fprintf(stderr, "[portal:%d] win=%u Maximize -> %u (h=%u v=%u)\n",
                                s->disp_num, (unsigned)pw->win_id, (unsigned)want_max,
                                (unsigned)pw->max_horz, (unsigned)pw->max_vert);
                    }
                }
                if (p1 == s->atom_net_wm_state_attention || p2 == s->atom_net_wm_state_attention) {
                    int want_att;
                    if (action == 0)      want_att = 0;
                    else if (action == 1) want_att = 1;
                    else                  want_att = !win_has_net_wm_state(s, tw, s->atom_net_wm_state_attention);
                    win_set_net_wm_state_atom(s, tw, s->atom_net_wm_state_attention, want_att);
                    check_and_send_attention_w(s, pw);
                }
            } else if (ev.xclient.message_type == s->atom_net_active_window && ev.xclient.format == 32) {
                Window tw = ev.xclient.window;
                portal_xwin_t *pw = find_xwin_by_xid(s, tw);
                if (pw && !pw->is_popup) {
                    if (pw->is_minimized || pw->min_req_pending) {
                        pw->is_minimized = 0;
                        pw->min_req_pending = 0;
                        win_set_net_wm_state_atom(s, tw, s->atom_net_wm_state_hidden, 0);
                        wm_set_icccm_state(s, tw, NormalState);
                        if (!pw->mapped) {
                            pw->mapped = 1;
                            XMapWindow(s->dpy, tw);
                        }
                    }
                    wm_stack_raise_managed(s, pw);
                    wm_focus_xwin(s, pw);
                    if (pw->opened_on_guest) {
                        wbuf_append_msg_w(&s->wb, PMSG_RAISE, pw->win_id, NULL, 0);
                        wbuf_flush(&s->wb, s->sock);
                    }
                }
            } else if (ev.xclient.message_type == s->atom_net_close_window && ev.xclient.format == 32) {
                Window tw = ev.xclient.window;
                portal_xwin_t *pw = find_xwin_by_xid(s, tw);
                if (pw && pw->xwin != None) {
                    pw->close_req_pending = 1;
                    if (pw->proto_delete || win_supports_protocol(s, pw->xwin, s->atom_wm_delete)) {
                        Time ts = wm_server_time(s);
                        wm_send_protocol_ts(s, pw->xwin, s->atom_wm_delete, ts);
                    } else {
                        XDestroyWindow(s->dpy, pw->xwin);
                    }
                    XFlush(s->dpy);
                }
            } else if (ev.xclient.message_type == s->atom_wm_change_state && ev.xclient.format == 32) {
                long req_state = ev.xclient.data.l[0];
                Window tw = ev.xclient.window;
                portal_xwin_t *pw = find_xwin_by_xid(s, tw);
                if (!pw) {
                    fprintf(stderr, "[portal:%d] Ignoring WM_CHANGE_STATE for unknown xwin 0x%lx\n",
                            s->disp_num, (unsigned long)tw);
                    continue;
                }
                if (req_state == IconicState) {
                    /* Defer WM_STATE=IconicState & _NET_WM_STATE_HIDDEN until Win98 actually
                     * minimizes the HWND and confirms via PMSG_WIN_STATE(PWS_MINIMIZED)!
                     * Setting _NET_WM_STATE_HIDDEN prematurely makes Steam/CEF tear down its
                     * dark child renderer and flash a pure white frame before Win98 hides it. */
                    if (!pw->is_minimized && !pw->min_req_pending && pw->opened_on_guest) {
                        pw->min_req_pending = 1;
                        send_wm_action(s, pw->win_id, PWMA_MINIMIZE);
                        fprintf(stderr, "[portal:%d] win=%u Minimize requested (WM_CHANGE_STATE)\n",
                                s->disp_num, (unsigned)pw->win_id);
                    }
                } else if (req_state == NormalState) {
                    pw->is_minimized = 0;
                    pw->min_req_pending = 0;
                    if (tw != None) {
                        wm_set_icccm_state(s, tw, NormalState);
                        win_set_net_wm_state_atom(s, tw, s->atom_net_wm_state_hidden, 0);
                        if (!pw->mapped) {
                            pw->mapped = 1;
                            XMapWindow(s->dpy, tw);
                        }
                        XFlush(s->dpy);
                    }
                    if (pw->opened_on_guest) {
                        send_wm_action(s, pw->win_id, PWMA_RESTORE);
                        wbuf_append_msg_w(&s->wb, PMSG_RAISE, pw->win_id, NULL, 0);
                        wbuf_flush(&s->wb, s->sock);
                    }
                    fprintf(stderr, "[portal:%d] win=%u Restore requested (WM_CHANGE_STATE)\n",
                            s->disp_num, (unsigned)pw->win_id);
                }
            } else if (ev.xclient.message_type == s->atom_net_wm_moveresize && ev.xclient.format == 32) {
                long dir = ev.xclient.data.l[2];
                Window tw = ev.xclient.window;
                portal_xwin_t *pw = find_xwin_by_xid(s, tw);
                if (!pw) {
                    fprintf(stderr, "[portal:%d] Ignoring _NET_WM_MOVERESIZE for unknown xwin 0x%lx\n",
                            s->disp_num, (unsigned long)tw);
                    continue;
                }
                /* Record that this client actively supports _NET_WM_MOVERESIZE */
                if (!pw->sent_moveresize) {
                    pw->sent_moveresize = 1;
                    if (pw->is_csd && !pw->self_moveresize) {
                        check_and_send_csd_w(s, pw);
                    }
                }
                uint8_t act = 0;
                if (dir == 8)                  act = PWMA_BEGIN_MOVE;
                else if (dir >= 0 && dir <= 7) act = (uint8_t)(PWMA_RESIZE_TOPLEFT + dir);
                if (act) {
                    if (pw->is_fullscreen) continue;
                    if (act != PWMA_BEGIN_MOVE &&
                        (pw->no_resize || pw->is_maximized ||
                         win_has_net_wm_state(s, tw, s->atom_net_wm_state_max_horz) ||
                         win_has_net_wm_state(s, tw, s->atom_net_wm_state_max_vert))) {
                        continue;
                    }
                    inject_x11_btn(s, 1u, 0);
                    XFlush(s->dpy);
                    if (s->use_stage3 && s->s3_fd >= 0) {
                        stage3_ctrl_msg_t cm;
                        memset(&cm, 0, sizeof(cm));
                        cm.magic = STAGE3_CTRL_MAGIC;
                        cm.cmd   = S3CMD_WM_DRAG_HANDOFF;
                        cm.slot  = (pw->s3_slot >= 0) ? (uint16_t)pw->s3_slot : 0u;
                        stage3_ctrl_reply_t rep;
                        memset(&rep, 0, sizeof(rep));
                        int hrc = stage3_call_sync(s, &cm, -1, &rep);
                        s->mouse_left_down = 0;
                        if (hrc != 0 || !rep.ok) {
                            continue;
                        }
                        s->ignore_guest_mouse_until_ms = now_ms() + 350ULL;
                        usleep(8000);
                    } else {
                        s->mouse_left_down = 0;
                    }
                    send_wm_action(s, pw->win_id, act);
                    fprintf(stderr, "[portal:%d] win=%u MoveResize dir=%ld -> act=%u\n",
                            s->disp_num, (unsigned)pw->win_id, dir, (unsigned)act);
                }
            } else if (ev.xclient.message_type == s->atom_xdnd_status && ev.xclient.format == 32) {
                if (s->dnd_drop_state == 1 && s->dnd_drop_target != None) {
                    int accepted = (ev.xclient.data.l[1] & 1) != 0;
                    XEvent de;
                    memset(&de, 0, sizeof(de));
                    de.xclient.type         = ClientMessage;
                    de.xclient.window       = s->dnd_drop_target;
                    de.xclient.format       = 32;
                    de.xclient.data.l[0]    = (long)s->dnd_win;
                    if (accepted) {
                        Time ts = wm_server_time(s);
                        de.xclient.message_type = s->atom_xdnd_drop;
                        de.xclient.data.l[2]    = (long)ts;
                        s->dnd_drop_state       = 2;
                        s->dnd_drop_ts_ms       = now_ms();
                    } else {
                        de.xclient.message_type = s->atom_xdnd_leave;
                        s->dnd_drop_state       = 0;
                        s->dnd_drop_target      = None;
                    }
                    XSendEvent(s->dpy, de.xclient.window, False, NoEventMask, &de);
                    XFlush(s->dpy);
                }
            } else if (ev.xclient.message_type == s->atom_xdnd_finished && ev.xclient.format == 32) {
                s->dnd_drop_state  = 0;
                s->dnd_drop_target = None;
            }
        } else if (ev.type == SelectionRequest) {
            XSelectionRequestEvent *req = &ev.xselectionrequest;
            if (req->owner == s->dnd_win && req->selection == s->atom_xdnd_selection) {
                XSelectionEvent resp;
                memset(&resp, 0, sizeof(resp));
                resp.type      = SelectionNotify;
                resp.display   = req->display;
                resp.requestor = req->requestor;
                resp.selection = req->selection;
                resp.target    = req->target;
                resp.time      = req->time;
                resp.property  = None;
                Atom prop = req->property != None ? req->property : req->target;
                if (req->target == s->atom_targets) {
                    Atom targets[3] = { s->atom_targets, s->atom_text_uri_list, s->atom_text_plain };
                    XChangeProperty(s->dpy, req->requestor, prop, XA_ATOM, 32, PropModeReplace,
                                    (unsigned char *)targets, 3);
                    resp.property = prop;
                } else if ((req->target == s->atom_text_uri_list || req->target == s->atom_text_plain ||
                            req->target == s->atom_utf8_string || req->target == XA_STRING) &&
                           s->dnd_uri_list && s->dnd_uri_len > 0) {
                    XChangeProperty(s->dpy, req->requestor, prop, req->target, 8, PropModeReplace,
                                    (unsigned char *)s->dnd_uri_list, (int)s->dnd_uri_len);
                    resp.property = prop;
                }
                XSendEvent(s->dpy, req->requestor, False, 0, (XEvent *)&resp);
                XFlush(s->dpy);
            }
        } else if (ev.type == SelectionNotify) {
            XSelectionEvent *sn = &ev.xselection;
            if (sn->requestor == s->dnd_win && sn->selection == s->atom_xdnd_selection) {
                if (sn->property != None) dnd_handle_linux_uris(s, sn->property);
                s->dnd_out_requested = 0;
            }
        } else if (ev.type == UnmapNotify) {
            Window uw = ev.xunmap.window;
            if (is_internal_xwin(s, uw)) continue;
            tracked_xwin_t *tw = find_tracked_xwin(s, uw);
            if (tw) {
                tw->mapped = 0;
                tw->lazy_or_deferred = 0;
            }
            portal_xwin_t *pw = find_xwin_by_xid(s, uw);
            if (!pw) continue;

            /* ICCCM §4.1.4: Iconified window unmap (non-synthetic) keeps WM_STATE=IconicState
             * and keeps its Win98 HWND & win_id intact! */
            if (pw->is_minimized && !ev.xunmap.send_event) {
                pw->mapped = 0;
                wm_set_icccm_state(s, uw, IconicState);
                continue;
            }

            /* Real withdraw: WM_STATE = WithdrawnState, delete _NET_WM_STATE, unbind & close */
            if (!pw->override_redirect) {
                wm_set_icccm_state(s, uw, WithdrawnState);
                XDeleteProperty(s->dpy, uw, s->atom_net_wm_state);
                XFlush(s->dpy);
            }
            int had_close_req = pw->close_req_pending;
            int is_legacy_main = (!s->uniform_wins && pw->win_id == 0);
            release_portal_xwin(s, pw, 1);
            if (is_legacy_main && ev.xunmap.send_event && had_close_req) {
                fprintf(stderr, "[portal:%d] Main window withdrew after close request, closing portal.\n", s->disp_num);
                wbuf_append_msg(&s->wb, PMSG_APP_EXIT, NULL, 0);
                wbuf_flush(&s->wb, s->sock);
            }
        } else if (ev.type == DestroyNotify) {
            Window dw = ev.xdestroywindow.window;
            if (is_internal_xwin(s, dw)) continue;
            portal_xwin_t *pw = find_xwin_by_xid(s, dw);
            if (pw) {
                release_portal_xwin(s, pw, 1);
            }
            remove_tracked_xwin(s, dw);
        } else if (s->xshape_avail && ev.type == s->xshape_ev_base + ShapeNotify) {
            XShapeEvent *sev = (XShapeEvent *)&ev;
            if (sev->kind == ShapeInput && !is_internal_xwin(s, sev->window)) {
                portal_xwin_t *pw = find_xwin_by_xid(s, sev->window);
                if (pw) {
                    query_and_send_input_shape(s, pw, 1);
                }
            }
        } else if (s->xsync_avail && ev.type == s->xsync_ev_base + XSyncAlarmNotify) {
            XSyncAlarmNotifyEvent *aev = (XSyncAlarmNotifyEvent *)&ev;
            int start = s->uniform_wins ? 1 : 0;
            for (int i = start; i < MAX_APP_WINS; i++) {
                if (s->wins[i].in_use && s->wins[i].sync_alarm == aev->alarm) {
                    if (s->wins[i].configure_in_flight) {
                        uint64_t iv = s->wins[i].inflight_sync_val;
                        int reached = (iv == 0);
                        if (!reached) {
                            XSyncValue expected;
                            XSyncIntsToValue(&expected,
                                             (unsigned int)(iv & 0xFFFFFFFFULL),
                                             (int)((iv >> 32) & 0xFFFFFFFFULL));
                            reached = XSyncValueGreaterOrEqual(aev->counter_value, expected) ? 1 : 0;
                        }
                        if (reached) {
                            wm_complete_configure_barrier(s, &s->wins[i]);
                        }
                    }
                    break;
                }
            }
        } else if (s->xfixes_avail && !s->use_stage3 && ev.type == s->xfixes_ev_base + XFixesCursorNotify) {
            check_and_send_cursor(s);
        } else if (s->xfixes_avail && ev.type == s->xfixes_ev_base + XFixesSelectionNotify) {
            XFixesSelectionNotifyEvent *sev = (XFixesSelectionNotifyEvent *)&ev;
            if (sev->selection == s->atom_clipboard) {
                if (s->clip && sev->owner != None &&
                    sev->owner != xwm_clip_window(s->clip)) {
                    xwm_clip_request_from_linux(s->clip);
                }
            } else if (sev->selection == s->atom_xdnd_selection) {
                if (sev->owner != None && sev->owner != s->dnd_win) {
                    s->dnd_linux_owner   = sev->owner;
                    s->dnd_out_requested = 0;
                } else if (sev->owner == None) {
                    s->dnd_linux_owner   = None;
                    s->dnd_out_requested = 0;
                }
            }
        }
    }
}

static const char *kana_to_romaji(uint32_t cp) {
    /* Normalize Katakana (U+30A1..U+30F3) -> Hiragana (U+3041..U+3093) */
    if (cp >= 0x30A1u && cp <= 0x30F3u) cp -= 0x60u;
    if (cp < 0x3041u || cp > 0x3093u) return NULL;
    static const char *const tbl[83] = {
        "a","a","i","i","u","u","e","e","o","o",
        "ka","ga","ki","gi","ku","gu","ke","ge","ko","go",
        "sa","za","shi","ji","su","zu","se","ze","so","zo",
        "ta","da","chi","ji","tsu","tsu","zu","te","de","to","do",
        "na","ni","nu","ne","no",
        "ha","ba","pa","hi","bi","pi","fu","bu","pu","he","be","pe","ho","bo","po",
        "ma","mi","mu","me","mo",
        "ya","ya","yu","yu","yo","yo",
        "ra","ri","ru","re","ro",
        "wa","wa","wi","we","wo","n"
    };
    return tbl[cp - 0x3041u];
}

static void utf8_to_win98_cp1252(const char *src, char *dst, size_t dstsz) {
    if (!dst || dstsz == 0) return;
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)src;
    while (*p && o + 6 < dstsz) {
        uint32_t cp = 0;
        if (*p < 0x80u) {
            cp = *p++;
        } else if ((*p & 0xE0u) == 0xC0u && (p[1] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(p[0] & 0x1Fu) << 6) | (uint32_t)(p[1] & 0x3Fu);
            p += 2;
        } else if ((*p & 0xF0u) == 0xE0u && (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(p[0] & 0x0Fu) << 12) | ((uint32_t)(p[1] & 0x3Fu) << 6) |
                 (uint32_t)(p[2] & 0x3Fu);
            p += 3;
        } else if ((*p & 0xF8u) == 0xF0u && (p[1] & 0xC0u) == 0x80u &&
                   (p[2] & 0xC0u) == 0x80u && (p[3] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(p[0] & 0x07u) << 18) | ((uint32_t)(p[1] & 0x3Fu) << 12) |
                 ((uint32_t)(p[2] & 0x3Fu) << 6)  | (uint32_t)(p[3] & 0x3Fu);
            p += 4;
        } else {
            p++;
            continue;
        }

        if (cp >= 0x20u && cp <= 0x7Eu) {
            dst[o++] = (char)cp;
        } else if (cp == 0x00A0u || cp == 0x3000u) {
            dst[o++] = ' ';
        } else if (cp >= 0x00A1u && cp <= 0x00FFu) {
            dst[o++] = (char)cp; /* Direct CP1252 Latin-1 */
        } else if (cp >= 0xFF01u && cp <= 0xFF5Eu) {
            dst[o++] = (char)(cp - 0xFEE0u); /* Fullwidth ASCII -> ASCII */
        } else if (cp == 0x2013u || cp == 0x2014u || cp == 0x2212u) {
            dst[o++] = '-';
        } else if (cp == 0x2018u || cp == 0x2019u) {
            dst[o++] = '\'';
        } else if (cp == 0x201Cu || cp == 0x201Du) {
            dst[o++] = '"';
        } else if (cp == 0x2022u || cp == 0x30FBu) {
            dst[o++] = '-';
        } else if (cp == 0x2026u) {
            dst[o++] = '.'; dst[o++] = '.'; dst[o++] = '.';
        } else if (cp == 0x3001u) {
            dst[o++] = ','; dst[o++] = ' ';
        } else if (cp == 0x3002u) {
            dst[o++] = '.'; dst[o++] = ' ';
        } else if (cp == 0x300Cu || cp == 0x300Eu || cp == 0x3010u) {
            dst[o++] = '[';
        } else if (cp == 0x300Du || cp == 0x300Fu || cp == 0x3011u) {
            dst[o++] = ']';
        } else if (cp == 0x301Cu) {
            dst[o++] = '~';
        } else if (cp == 0x30FCu) {
            /* Katakana prolonged sound mark: repeat previous vowel if ASCII */
            if (o > 0 && (dst[o - 1] == 'a' || dst[o - 1] == 'i' ||
                          dst[o - 1] == 'u' || dst[o - 1] == 'e' || dst[o - 1] == 'o')) {
                dst[o] = dst[o - 1];
                o++;
            }
        } else if (cp == 0x20ACu) {
            dst[o++] = (char)0x80u; /* Euro in CP1252 */
        } else if (cp == 0x2122u) {
            dst[o++] = (char)0x99u; /* TM in CP1252 */
        } else {
            const char *rom = kana_to_romaji(cp);
            if (rom) {
                while (*rom && o + 2 < dstsz) dst[o++] = *rom++;
            }
            /* Unmappable Kanji/Hangul/Emoji omitted instead of CP1252 mojibake */
        }
    }
    dst[o] = '\0';

    /* Collapse double spaces & trim leading/trailing spaces */
    size_t r = 0, w = 0;
    int prev_sp = 1;
    while (dst[r]) {
        if (dst[r] == ' ') {
            if (!prev_sp) { dst[w++] = ' '; prev_sp = 1; }
        } else {
            dst[w++] = dst[r];
            prev_sp = 0;
        }
        r++;
    }
    while (w > 0 && dst[w - 1] == ' ') w--;
    dst[w] = '\0';

    /* Collapse empty brackets & dangling "- -" left when non-ASCII text was stripped */
    const char *empty_toks[] = { "()", "[]", " - - " };
    for (int t = 0; t < 3; t++) {
        char *hit = strstr(dst, empty_toks[t]);
        while (hit) {
            if (t == 2) {
                memmove(hit + 2, hit + 4, strlen(hit + 4) + 1);
            } else {
                memmove(hit, hit + 2, strlen(hit + 2) + 1);
            }
            hit = strstr(dst, empty_toks[t]);
        }
    }
    /* Trim leading "- " if non-ASCII prefix before " - Chromium" / " - Falkon" was stripped */
    while (dst[0] == ' ' || (dst[0] == '-' && dst[1] == ' ')) {
        size_t skip = (dst[0] == '-') ? 2 : 1;
        memmove(dst, dst + skip, strlen(dst + skip) + 1);
    }
}

static void fetch_window_title_cp1252(session_t *s, Window w, char *out, size_t outsz) {
    if (!out || outsz == 0) return;
    out[0] = '\0';
    if (!s->dpy || w == None) return;
    char raw_title[256] = {0};
    Atom actual_type = None;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *prop = NULL;

    if (XGetWindowProperty(s->dpy, w, s->atom_net_wm_name,
                           0, 64, False, s->atom_utf8_string,
                           &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == Success && prop) {
        size_t len = nitems < sizeof(raw_title) - 1 ? nitems : sizeof(raw_title) - 1;
        memcpy(raw_title, prop, len);
        raw_title[len] = '\0';
        XFree(prop);
    } else {
        char *wm_name = NULL;
        if (XFetchName(s->dpy, w, &wm_name) && wm_name) {
            snprintf(raw_title, sizeof(raw_title), "%s", wm_name);
            XFree(wm_name);
        }
    }

    if (raw_title[0]) {
        utf8_to_win98_cp1252(raw_title, out, outsz);
    }
}

static void check_and_send_title_w(session_t *s, portal_xwin_t *pw) {
    if (!pw || !pw->in_use || pw->xwin == None || pw->is_popup || !pw->opened_on_guest) return;
    char title[256] = {0};
    fetch_window_title_cp1252(s, pw->xwin, title, sizeof(title));
    if (!title[0] && pw->win_id == 0) return;
    if (title[0] && strcmp(title, pw->last_title) != 0) {
        snprintf(pw->last_title, sizeof(pw->last_title), "%s", title);
        wbuf_append_msg_w(&s->wb, PMSG_TITLE, pw->win_id, title, (uint32_t)strlen(title));
        wbuf_flush(&s->wb, s->sock);
    }
}

/* ============================================================================
 * Launch Xvfb or Rootless Xwayland and Target Linux GUI Application
 * ============================================================================ */
static pid_t start_xvfb(const char *disp_str) {
    pid_t pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, 0);
            dup2(devnull, 1);
            dup2(devnull, 2);
            close(devnull);
        }
        execlp("Xvfb", "Xvfb", disp_str,
               "-screen", "0", "1920x1200x24",
               "-nolisten", "tcp",
               "-ac",
               (char *)NULL);
        _exit(127);
    }
    return pid;
}

static void parse_cpu_list_into_set(const char *s, cpu_set_t *set) {
    if (!s || !set) return;
    const char *p = s;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p || *p == '\n' || *p == '\r') break;
        char *end = NULL;
        long a = strtol(p, &end, 10);
        if (end == p) { p++; continue; }
        long b = a;
        if (*end == '-') {
            char *end2 = NULL;
            b = strtol(end + 1, &end2, 10);
            if (end2 > end + 1) end = end2;
        }
        if (a < 0) a = 0;
        if (b >= CPU_SETSIZE) b = CPU_SETSIZE - 1;
        for (long c = a; c <= b; c++) CPU_SET((int)c, set);
        p = end;
    }
}

static void apply_portal_sched_policy(int apply_nice) {
    int pin_portal = -1;
    int nice0_portal = -1;
    char host_cpus[256] = {0};
    char all_cpus[256] = {0};

    FILE *f = fopen("/run/win98-appliance/portal-sched.conf", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            char *nl = strpbrk(line, "\r\n");
            if (nl) *nl = '\0';
            if (strncmp(line, "PIN_PORTAL=", 11) == 0) {
                pin_portal = (atoi(line + 11) != 0) ? 1 : 0;
            } else if (strncmp(line, "NICE0_PORTAL=", 13) == 0) {
                nice0_portal = (atoi(line + 13) != 0) ? 1 : 0;
            } else if (strncmp(line, "HOST_CPUS=", 10) == 0) {
                snprintf(host_cpus, sizeof(host_cpus), "%.255s", line + 10);
            } else if (strncmp(line, "ALL_CPUS=", 9) == 0) {
                snprintf(all_cpus, sizeof(all_cpus), "%.255s", line + 9);
            }
        }
        fclose(f);
    }

    if (!all_cpus[0]) {
        FILE *of = fopen("/sys/devices/system/cpu/online", "r");
        if (of) {
            if (fgets(all_cpus, sizeof(all_cpus), of)) {
                char *nl = strpbrk(all_cpus, "\r\n");
                if (nl) *nl = '\0';
            }
            fclose(of);
        }
    }

    cpu_set_t all_set, host_set;
    CPU_ZERO(&all_set);
    CPU_ZERO(&host_set);
    parse_cpu_list_into_set(all_cpus, &all_set);
    if (CPU_COUNT(&all_set) == 0) {
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        if (ncpu < 1) ncpu = 1;
        if (ncpu > CPU_SETSIZE) ncpu = CPU_SETSIZE;
        for (long i = 0; i < ncpu; i++) CPU_SET((int)i, &all_set);
    }
    parse_cpu_list_into_set(host_cpus, &host_set);

    if (pin_portal < 0) {
        pin_portal = (CPU_COUNT(&all_set) >= 4) ? 1 : 0;
    }
    if (nice0_portal < 0) {
        nice0_portal = 1;
    }

    if (pin_portal && CPU_COUNT(&host_set) > 0) {
        (void)sched_setaffinity(0, sizeof(host_set), &host_set);
    } else if (CPU_COUNT(&all_set) > 0) {
        (void)sched_setaffinity(0, sizeof(all_set), &all_set);
    }

    if (apply_nice && nice0_portal) {
        errno = 0;
        int cur = getpriority(PRIO_PROCESS, 0);
        if (errno == 0 && cur < 0) {
            (void)setpriority(PRIO_PROCESS, 0, 0);
        }
    }
}

static pid_t start_xwayland_rootless(const char *disp_str, int wl_sock_fd) {
    pid_t pid = fork();
    if (pid == 0) {
        apply_portal_sched_policy(0);
        char wfd[16];
        int fl = fcntl(wl_sock_fd, F_GETFD);
        if (fl >= 0) fcntl(wl_sock_fd, F_SETFD, fl & ~FD_CLOEXEC);
        snprintf(wfd, sizeof(wfd), "%d", wl_sock_fd);
        setenv("WAYLAND_SOCKET", wfd, 1);
        unsetenv("WAYLAND_DISPLAY");
        unsetenv("LIBGL_ALWAYS_SOFTWARE");
        /* CIRNO-9 BIOS rescue escape hatch: WIN98_XWAYLAND_GLAMOR=sw */
        const char *glamor_env = getenv("WIN98_XWAYLAND_GLAMOR");
        if (glamor_env && strcmp(glamor_env, "sw") == 0) {
            setenv("XWAYLAND_NO_GLAMOR", "1", 1);
        }

        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, 0);
            close(devnull);
        }
        execlp("Xwayland", "Xwayland", disp_str,
               "-rootless",
               "-nolisten", "tcp",
               "-ac",
               (char *)NULL);
        _exit(127);
    }
    return pid;
}

static const char *find_chromium_bin(void) {
    if (access("/usr/bin/chromium", X_OK) == 0) return "/usr/bin/chromium";
    if (access("/usr/bin/chromium-browser", X_OK) == 0) return "/usr/bin/chromium-browser";
    return NULL;
}

static int chromium_profile_in_use(const char *profile_dir) {
    char lock_path[600], target[256];
    snprintf(lock_path, sizeof(lock_path), "%s/SingletonLock", profile_dir);
    ssize_t n = readlink(lock_path, target, sizeof(target) - 1);
    if (n <= 0) return 0;
    target[n] = '\0';
    const char *dash = strrchr(target, '-');
    if (!dash || !dash[1]) return 0;
    char *endp = NULL;
    long pid = strtol(dash + 1, &endp, 10);
    if (pid <= 1 || !endp || *endp != '\0') return 0;
    if (kill((pid_t)pid, 0) == 0 || errno == EPERM) {
        char comm_path[64], comm[64];
        snprintf(comm_path, sizeof(comm_path), "/proc/%ld/comm", pid);
        FILE *cf = fopen(comm_path, "r");
        if (cf) {
            int is_chr = 0;
            if (fgets(comm, sizeof(comm), cf)) {
                if (strcasestr(comm, "chrom") != NULL) is_chr = 1;
            }
            fclose(cf);
            return is_chr;
        }
        return 1;
    }
    return 0;
}

static int is_browser_app_name(const char *app) {
    return (!app || app[0] == '\0' ||
            strcmp(app, "browser") == 0 ||
            strcmp(app, "chromium") == 0 ||
            strcmp(app, "chromium-browser") == 0 ||
            strcmp(app, "falkon") == 0);
}

static void ensure_falkon_profile(const char *prof_name) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) home = "/tmp";
    char base1[512], base2[512], prof_dir[512], path[600];
    snprintf(base1, sizeof(base1), "%s/.config", home);
    mkdir(base1, 0700);
    snprintf(base2, sizeof(base2), "%s/.config/falkon", home);
    mkdir(base2, 0700);
    snprintf(base1, sizeof(base1), "%s/.config/falkon/profiles", home);
    mkdir(base1, 0700);
    snprintf(prof_dir, sizeof(prof_dir), "%s/.config/falkon/profiles/%s", home, prof_name);
    mkdir(prof_dir, 0700);
    snprintf(path, sizeof(path), "%s/settings.ini", prof_dir);
    if (access(path, F_OK) != 0) {
        FILE *f = fopen(path, "w");
        if (f) {
            const char *sh = getenv("PORTAL_SHARED_DIR");
            if (!sh || !sh[0]) sh = "/var/lib/win98/shared";
            fprintf(f,
                    "[General]\n"
                    "CheckDefaultBrowser=false\n"
                    "[Browser-View-Settings]\n"
                    "showStatusBar=true\n"
                    "[Web-Browser-Settings]\n"
                    "DefaultZoomLevel=100\n"
                    "loadTabsOnActivation=false\n"
                    "[DownloadManager]\n"
                    "defaultLocation=%s/Downloads\n"
                    "useExternalManager=false\n", sh);
            fclose(f);
        }
    }
}

/* Detect NVIDIA <=550 host without kernel drmSyncobj (explicit_sync=0) */
static int host_needs_nv550_sync_shim(void) {
    if (access("/usr/local/lib/libwin98_nv550_sync.so", R_OK) != 0) return 0;
    if (access("/sys/module/nvidia_drm", F_OK) != 0) return 0;
    /* Probe DRM_IOCTL_SYNCOBJ_CREATE on WIN98_RENDER_NODE (or renderD128 fallback):
     * succeeds on NVIDIA 555+, fails on 550 */
    const char *rnode = getenv("WIN98_RENDER_NODE");
    if (!rnode || !rnode[0]) rnode = "/dev/dri/renderD128";
    int fd = open(rnode, O_RDWR | O_CLOEXEC);
    if (fd < 0 && strcmp(rnode, "/dev/dri/renderD128") != 0) {
        fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    }
    if (fd < 0) return 1;
    struct { uint32_t handle; uint32_t flags; } arg = { 0, 0 };
    /* DRM_IOWR(0xBF, struct drm_syncobj_create) = 0xC00864BF */
    int rc = ioctl(fd, 0xC00864BFUL, &arg);
    if (rc == 0) {
        /* DRM_IOW(0xC0, struct drm_syncobj_destroy) = 0x400864C0 */
        struct { uint32_t handle; uint32_t pad; } darg = { arg.handle, 0 };
        ioctl(fd, 0x400864C0UL, &darg);
        close(fd);
        return 0; /* Explicit sync supported natively! */
    }
    close(fd);
    return 1;
}

static void close_inherited_fds(void) {
    long maxfd = sysconf(_SC_OPEN_MAX);
    if (maxfd < 3 || maxfd > 4096) maxfd = 1024;
    for (int fd = 3; fd < (int)maxfd; fd++) close(fd);
}

static void apply_nv550_vk_sync_env(void) {
    /* CIRNO-9 BIOS WIN98_NV550_SYNC: auto | force | off (legacy 0 = off) */
    const char *sync_env = getenv("WIN98_NV550_SYNC");
    if (sync_env && (strcmp(sync_env, "0") == 0 || strcmp(sync_env, "off") == 0)) {
        setenv("WIN98_NV550_SYNC", "0", 1);
        setenv("DISABLE_WIN98_NV550_VK_SYNC", "1", 1);
        unsetenv("WIN98_NV550_VK_SYNC_FORCE");
    } else if (sync_env && (strcmp(sync_env, "force") == 0 || strcmp(sync_env, "1") == 0)) {
        unsetenv("DISABLE_WIN98_NV550_VK_SYNC");
        setenv("WIN98_NV550_VK_SYNC_FORCE", "1", 1);
    }
}

static void setup_child_env_common(const session_t *s) {
    /* Drop any inherited ambient/effective capabilities (e.g. CAP_WAKE_ALARM from
     * PAM/systemd) so bubblewrap / Steam pressure-vessel / Flatpak user namespaces
     * never fail with "Unexpected capabilities but not setuid"!
     * Controlled by CIRNO-9 BIOS toggle WIN98_CAP_DROP (1=default on, 0=off). */
    const char *cap_env = getenv("WIN98_CAP_DROP");
    if (!cap_env || strcmp(cap_env, "0") != 0) {
#ifdef PR_CAP_AMBIENT
        prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0);
#endif
        {
            struct __user_cap_header_struct chdr = { _LINUX_CAPABILITY_VERSION_3, 0 };
            struct __user_cap_data_struct cdata[2];
            memset(cdata, 0, sizeof(cdata));
            syscall(SYS_capset, &chdr, cdata);
        }
    }
    /* Never leak win98-session's debug trace fd env into child shells (bash prints
     * "BASH_XTRACEFD: 9: invalid value for trace file descriptor" after fd close!) */
    unsetenv("BASH_XTRACEFD");
    unsetenv("PS4");
    unsetenv("SSH_CONNECTION");
    unsetenv("SSH_CLIENT");
    unsetenv("SSH_TTY");
    /* Start interactive Linux apps/terminals in $HOME rather than systemd's '/' */
    {
        char cwd[64];
        const char *home = getenv("HOME");
        if (home && home[0] && getcwd(cwd, sizeof(cwd)) && strcmp(cwd, "/") == 0) {
            if (chdir(home) != 0) { /* best-effort */ }
        }
    }
    /* Guarantee valid UTF-8 locale so Qt/Chromium/Electron render CJK & Emoji cleanly (#40) */
    if (!setlocale(LC_CTYPE, "")) {
        setenv("LANG", "C.UTF-8", 1);
        setenv("LC_ALL", "C.UTF-8", 1);
    }
    setenv("DISPLAY", s->disp_str, 1);
    setenv("QT_QPA_PLATFORM", "xcb", 1);
    setenv("QTWEBENGINE_DISABLE_SANDBOX", "1", 1);
    /* Inter-app launching (#39) & native Win98 FileChooser Portal (#76) */
    setenv("BROWSER", "/usr/local/bin/portal-open", 1);
    setenv("XDG_CURRENT_DESKTOP", "Portal98", 1);
    if (access("/run/win98-appliance/portal-dbus.sock", F_OK) == 0) {
        setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/run/win98-appliance/portal-dbus.sock", 1);
        /* Route GTK3/GTK4/Firefox/Chromium/Electron file dialogs into Win98 COMDLG32 (#76).
         * overwrite=0 lets users explicitly opt out with GTK_USE_PORTAL=0 when needed. */
        setenv("GTK_USE_PORTAL", "1", 0);
        setenv("GDK_DEBUG", "portals", 0);
        if (access("/usr/lib/x86_64-linux-gnu/qt6/plugins/platformthemes/libqxdgdesktopportal.so", R_OK) == 0 ||
            access("/usr/lib/x86_64-linux-gnu/qt5/plugins/platformthemes/libqxdgdesktopportal.so", R_OK) == 0) {
            setenv("QT_QPA_PLATFORMTHEME", "xdgdesktopportal", 0);
        }
    }
    apply_nv550_vk_sync_env();
}

static int read_portal_argfile(const char *arg, char *out, size_t cap) {
    if (!arg || strncmp(arg, "@argfile:", 9) != 0 || !out || cap < 2) return 0;
    const char *path = arg + 9;
    static const char pfx[] = "/run/win98-appliance/arg-";
    if (strncmp(path, pfx, sizeof(pfx) - 1) != 0) return 0;
    /* Strict flat basename grammar: arg-[0-9]+-[0-9a-f]+\.txt (zero '/' or '..') */
    const char *rest = path + (sizeof(pfx) - 1);
    if (!rest[0] || strchr(rest, '/') != NULL || strstr(rest, "..") != NULL) return 0;
    for (const char *q = rest; *q; q++) {
        if (!((*q >= '0' && *q <= '9') || (*q >= 'a' && *q <= 'f') || *q == '-' || *q == '.'))
            return 0;
    }
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
        st.st_nlink != 1 || (st.st_mode & 0077) != 0 || st.st_size < 0 || (size_t)st.st_size >= cap) {
        close(fd);
        return 0;
    }
    size_t got = 0;
    while (got + 1 < cap) {
        ssize_t r = read(fd, out + got, cap - 1 - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            out[0] = '\0';
            return 0;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    unlink(path);
    if (memchr(out, '\0', got) != NULL) { out[0] = '\0'; return 0; }
    out[got] = '\0';
    while (got > 0 && (out[got - 1] == '\n' || out[got - 1] == '\r')) out[--got] = '\0';
    return 1;
}

static pid_t launch_linux_app(const session_t *s, const char *app, const char *url_in) {
    char arg_buf[4096];
    const char *url = url_in;
    if (url_in && strncmp(url_in, "@argfile:", 9) == 0) {
        if (read_portal_argfile(url_in, arg_buf, sizeof(arg_buf))) {
            url = arg_buf;
        } else {
            url = "";
        }
    }
    int hw_gpu = s->use_stage3;
    int is_browser = is_browser_app_name(app);
    if (is_browser && s->browser_is_falkon) {
        ensure_falkon_profile(s->browser_profile);
    }

    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        apply_portal_sched_policy(1);
        close_inherited_fds();
        setup_child_env_common(s);
        if (hw_gpu) {
            /* Stage-3 True GPU-to-GPU Zero-Copy: FULL hardware GPU acceleration! */
            unsetenv("LIBGL_ALWAYS_SOFTWARE");
            /* Sleep instead of busy-spinning on NVIDIA GL waits/glFinish (Celeron G5905!) */
            setenv("__GL_YIELD", "USLEEP", 0);
            setenv("QTWEBENGINE_CHROMIUM_FLAGS",
                   "--no-sandbox --enable-gpu --ignore-gpu-blocklist --enable-zero-copy --disable-dev-shm-usage", 1);
            /* Enable hardware NVDEC VA-API decode (#16) for Steam Remote Play, Chromium & browsers */
            if (access("/sys/module/nvidia_drm", F_OK) == 0 &&
                access("/usr/lib/x86_64-linux-gnu/dri/nvidia_drv_video.so", R_OK) == 0) {
                setenv("LIBVA_DRIVER_NAME", "nvidia", 0);
                setenv("NVD_BACKEND", "direct", 0);
                setenv("MOZ_DISABLE_RDD_SANDBOX", "1", 0);
            }
            /* On NVIDIA <=550 without kernel explicit sync, inject producer glFinish() shim
             * before GLX/EGL/DRI3 swap for all Stage-3 GUI apps (browsers, Electron, media,
             * OpenGL terminals/games/editors) unless explicitly excluded (Steam/Proton/Wine/
             * pressure-vessel/reaper/srt-/streaming_client/plain xterm; streaming_client loads
             * the shim via its own wrapper when WIN98_NV550_SYNC != 0, and nv550_sync_shim.c
             * also self-bypasses those processes safely). */
            /* CIRNO-9 BIOS toggle WIN98_NV550_SYNC: auto | force | off (legacy 0 = off) */
            const char *sync_env = getenv("WIN98_NV550_SYNC");
            int sync_disabled = (sync_env && (strcmp(sync_env, "0") == 0 || strcmp(sync_env, "off") == 0));
            int sync_forced   = (sync_env && (strcmp(sync_env, "force") == 0 || strcmp(sync_env, "1") == 0));
            int need_nv550 = 0;
            if (sync_disabled) {
                need_nv550 = 0;
            } else if (sync_forced) {
                need_nv550 = (access("/usr/local/lib/libwin98_nv550_sync.so", R_OK) == 0);
            } else {
                need_nv550 = host_needs_nv550_sync_shim();
                if (!need_nv550) {
                    setenv("WIN98_NV550_SYNC", "0", 1);
                }
            }
            /* Extract executable basename (first non-env/non-wrapper token) so URLs/args
             * containing e.g. "steam" never accidentally bypass the shim. */
            char app_base[128];
            app_base[0] = '\0';
            {
                const char *p = app;
                while (*p) {
                    while (*p == ' ' || *p == '\t') p++;
                    if (!*p) break;
                    char q = (*p == '"' || *p == '\'') ? *p++ : '\0';
                    const char *tok = p;
                    if (q) {
                        while (*p && *p != q) p++;
                    } else {
                        while (*p && *p != ' ' && *p != '\t') p++;
                    }
                    size_t tlen = (size_t)(p - tok);
                    if (q && *p == q) p++;
                    int is_env_assign = 0;
                    if (!q) {
                        for (size_t i = 0; i < tlen; i++) {
                            if (tok[i] == '=') { is_env_assign = (i > 0); break; }
                            if (tok[i] == '/') break;
                        }
                    }
                    if (is_env_assign ||
                        (tlen == 3 && strncmp(tok, "env", 3) == 0) ||
                        (tlen == 4 && strncmp(tok, "exec", 4) == 0)) {
                        continue;
                    }
                    const char *base = tok;
                    for (size_t i = 0; i < tlen; i++) {
                        if (tok[i] == '/') base = tok + i + 1;
                    }
                    size_t blen = (size_t)((tok + tlen) - base);
                    if (blen >= sizeof(app_base)) blen = sizeof(app_base) - 1;
                    memcpy(app_base, base, blen);
                    app_base[blen] = '\0';
                    break;
                }
            }
            int skip_nv550_shim = (sync_disabled ||
                                   strcmp(app_base, "term") == 0 ||
                                   strcmp(app_base, "portal-term") == 0 ||
                                   strcmp(app_base, "lxterminal") == 0 ||
                                   strcmp(app_base, "xterm") == 0 ||
                                   strcasestr(app_base, "steam") != NULL ||
                                   strcasestr(app_base, "wine") != NULL ||
                                   strcasestr(app_base, "proton") != NULL ||
                                   strcasestr(app_base, "pressure-vessel") != NULL ||
                                   strcasestr(app_base, "reaper") != NULL ||
                                   strcasestr(app_base, "srt-") != NULL ||
                                   strcasestr(app_base, "streaming_client") != NULL ||
                                   strcasestr(app_base, "lutris") != NULL ||
                                   strcasestr(app_base, "heroic") != NULL ||
                                   strcasestr(app_base, "bottles") != NULL);
            if (!skip_nv550_shim && need_nv550) {
                const char *prev = getenv("LD_PRELOAD");
                if (prev && prev[0]) {
                    if (!strstr(prev, "libwin98_nv550_sync.so")) {
                        char buf[2048];
                        snprintf(buf, sizeof(buf), "/usr/local/lib/libwin98_nv550_sync.so:%s", prev);
                        setenv("LD_PRELOAD", buf, 1);
                    }
                } else {
                    setenv("LD_PRELOAD", "/usr/local/lib/libwin98_nv550_sync.so", 1);
                }
            }
        } else {
            setenv("QTWEBENGINE_CHROMIUM_FLAGS",
                   "--no-sandbox --disable-gpu --disable-dev-shm-usage", 1);
            setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1);
        }
        if (!getenv("XDG_RUNTIME_DIR")) setenv("XDG_RUNTIME_DIR", "/tmp", 1);

        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, 0);
            dup2(devnull, 1);
            dup2(devnull, 2);
            close(devnull);
        }

        if (s && s->term_sock_path[0]) {
            setenv("PORTAL_TERM_SOCK", s->term_sock_path, 1);
        }
        if (s && s->term_evt_sock_path[0]) {
            setenv("PORTAL_TERM_EVT_SOCK", s->term_evt_sock_path, 1);
        }

        if (strcmp(app, "term") == 0 || strcmp(app, "portal-term") == 0 || strcmp(app, "lxterminal") == 0) {
            setenv("TERM", "xterm-256color", 1);
            setenv("COLORTERM", "truecolor", 1);
            setenv("GDK_BACKEND", "x11", 1);
            setenv("GTK_CSD", "0", 1);
            /* Avoid GTK3 GDK_DEBUG warning noise in interactive terminal subshells */
            unsetenv("GDK_DEBUG");
            if (access("/usr/share/themes/Win98-Classic/gtk-3.0/gtk.css", R_OK) == 0) {
                setenv("GTK_THEME", "Win98-Classic", 1);
            }
            if (access("/usr/local/bin/portal-term", X_OK) == 0) {
                if (s && s->term_sock_path[0] && s->term_evt_sock_path[0]) {
                    execl("/usr/local/bin/portal-term", "portal-term",
                          "--ctrl-sock", s->term_sock_path,
                          "--evt-sock", s->term_evt_sock_path, (char *)NULL);
                } else if (s && s->term_sock_path[0]) {
                    execl("/usr/local/bin/portal-term", "portal-term",
                          "--ctrl-sock", s->term_sock_path, (char *)NULL);
                } else {
                    execl("/usr/local/bin/portal-term", "portal-term", (char *)NULL);
                }
            }
            execlp("xterm", "xterm",
                   "-tn", "xterm-256color",
                   "-fa", "DejaVu Sans Mono", "-fs", "11",
                   "-bg", "#000000", "-fg", "#c0c0c0",
                   "-sl", "10000", "-sb", "-rightbar", "-bc", "-uc",
                   "-xrm", "XTerm*selectToClipboard: true",
                   "-title", "Linux Terminal (Host)",
                   (char *)NULL);
            _exit(127);
        } else if (strcmp(app, "xterm") == 0) {
            setenv("TERM", "xterm-256color", 1);
            execlp("xterm", "xterm",
                   "-tn", "xterm-256color",
                   "-fa", "DejaVu Sans Mono", "-fs", "11",
                   "-bg", "#000000", "-fg", "#c0c0c0",
                   "-sl", "10000", "-sb", "-rightbar", "-bc", "-uc",
                   "-xrm", "XTerm*selectToClipboard: true",
                   "-title", "Linux Terminal (Host)",
                   (char *)NULL);
            _exit(127);
        } else if (is_browser) {
            /* Guard against option injection: never pass a '-' flag as a browser URL! */
            const char *safe_url = (url && url[0] && url[0] != '-') ? url : NULL;
            if (s->browser_is_falkon) {
                const char *start_url = safe_url ? safe_url : "https://en.wikipedia.org/wiki/Windows_98";
                /* Drop --no-remote while keeping per-slot --profile so portal-open can open
                 * new tabs inside an existing Falkon instance AND allow multiple separate windows! */
                execlp("falkon", "falkon",
                       "--profile", s->browser_profile,
                       "--",
                       start_url,
                       (char *)NULL);
                _exit(127);
            } else {
                const char *cbin = find_chromium_bin();
                if (!cbin) cbin = "chromium";
                char udd_arg[600];
                snprintf(udd_arg, sizeof(udd_arg), "--user-data-dir=%s", s->browser_profile);
                const char *argv[18];
                int n = 0;
                argv[n++] = cbin;
                argv[n++] = "--ozone-platform=x11";
                argv[n++] = "--no-first-run";
                argv[n++] = "--no-default-browser-check";
                if (!hw_gpu) {
                    argv[n++] = "--disable-gpu";
                    argv[n++] = "--disable-gpu-compositing";
                    argv[n++] = "--disable-dev-shm-usage";
                }
                argv[n++] = udd_arg;
                if (safe_url) {
                    argv[n++] = "--";
                    argv[n++] = safe_url;
                }
                argv[n] = NULL;
                execvp(cbin, (char *const *)argv);
                _exit(127);
            }
        } else if (strcmp(app, "discord") == 0) {
            const char *safe_url = (url && url[0] && url[0] != '-') ? url : NULL;
            if (safe_url) execlp("discord-portal", "discord-portal", "--", safe_url, (char *)NULL);
            else execlp("discord-portal", "discord-portal", (char *)NULL);
            _exit(127);
        } else {
            if (url && url[0] && url[0] != '-') {
                char cmd_arg[512];
                snprintf(cmd_arg, sizeof(cmd_arg), "%s \"$1\"", app);
                execlp("/bin/sh", "sh", "-c", cmd_arg, "sh", url, (char *)NULL);
            } else {
                execlp("/bin/sh", "sh", "-c", app, (char *)NULL);
            }
            _exit(127);
        }
    }
    return pid;
}

/* ============================================================================
 * Feature #49: Rich Event-Driven Clipboard Helpers (CP1252/CRLF & PNG <-> BGR24)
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
        if ((uint32_t)g_cp1252_hi[i] == cp) return (uint8_t)(0x80 + i);
    }
    return '?';
}

/* Convert Win98 CP1252 + CRLF -> Linux UTF-8 + LF */
static char *cp1252_crlf_to_utf8_lf(const uint8_t *src, size_t len, size_t *out_len) {
    char *dst = (char *)malloc(len * 3u + 4u);
    if (!dst) return NULL;
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        uint8_t b = src[i];
        if (b == '\r' && i + 1 < len && src[i + 1] == '\n') continue;
        uint32_t cp = b;
        if (b >= 0x80u && b <= 0x9Fu) cp = g_cp1252_hi[b - 0x80u];
        if (cp < 0x80u) {
            dst[o++] = (char)cp;
        } else if (cp < 0x800u) {
            dst[o++] = (char)(0xC0u | (cp >> 6));
            dst[o++] = (char)(0x80u | (cp & 0x3Fu));
        } else {
            dst[o++] = (char)(0xE0u | (cp >> 12));
            dst[o++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[o++] = (char)(0x80u | (cp & 0x3Fu));
        }
    }
    dst[o] = '\0';
    *out_len = o;
    return dst;
}

/* ============================================================================
 * Native X11 ICCCM CLIPBOARD Callbacks (xwm_clipboard.c -> portal98.exe)
 * ============================================================================ */
static void on_clip_text_utf8(void *user, const uint8_t *utf8_crlf, size_t len,
                              const uint8_t *cp1252_crlf, size_t cp1252_len) {
    session_t *s = (session_t *)user;
    if (!s || s->sock < 0) return;
    if (utf8_crlf && len > 0 && len <= PORTAL_MAX_MSG_LEN) {
        wbuf_append_msg(&s->wb, PMSG_CLIP_UTF8_DATA, utf8_crlf, (uint32_t)len);
        wbuf_flush(&s->wb, s->sock);
    } else if (cp1252_crlf && cp1252_len > 0 && cp1252_len <= PORTAL_MAX_MSG_LEN) {
        wbuf_append_msg(&s->wb, PMSG_CLIP_DATA, cp1252_crlf, (uint32_t)cp1252_len);
        wbuf_flush(&s->wb, s->sock);
    }
}

static void on_clip_image_bgr(void *user, uint16_t width, uint16_t height,
                              const uint8_t *bgr24, size_t bgr_len) {
    session_t *s = (session_t *)user;
    if (!s || s->sock < 0 || !bgr24 || bgr_len == 0) return;
    if (sizeof(portal_clip_img_t) + bgr_len > PORTAL_MAX_MSG_LEN) return;
    portal_clip_img_t hdr;
    hdr.width    = width;
    hdr.height   = height;
    hdr.reserved = 0;
    portal_hdr_t ph;
    ph.magic = PORTAL_MAGIC;
    ph.type  = PMSG_CLIP_IMG_DATA;
    ph.flags = 0;
    ph.len   = (uint32_t)(sizeof(hdr) + bgr_len);
    wbuf_append(&s->wb, &ph, sizeof(ph));
    wbuf_append(&s->wb, &hdr, sizeof(hdr));
    wbuf_append(&s->wb, bgr24, bgr_len);
    wbuf_flush(&s->wb, s->sock);
    fprintf(stderr, "[portal:%d] Clipboard image pulled Linux -> Win98 (%ux%u)\n",
            s->disp_num, (unsigned)width, (unsigned)height);
}

/* ============================================================================
 * Stage-2 Zero-Copy IVSHMEM Capture (0 TCP pixel bytes, 0 RLE, 60 FPS!)
 * ============================================================================ */
static int capture_and_send_frame_tcp(session_t *s);

static int capture_and_send_frame_shm(session_t *s) {
    if (!s->shm_attached || !s->shm_img || !s->shm_pixels || !s->shm_slot) return 0;

    const uint16_t w = s->cur_w;
    const uint16_t h = s->cur_h;
    const size_t frame_bytes = (size_t)w * (size_t)h * 4u;
    if (frame_bytes > PORTAL_SHM_MAX_PIX_BYTES) {
        /* Fallback for oversized (>5 MB) windows */
        if ((size_t)w * (size_t)h > s->prev_fb_px) {
            s->prev_fb = (uint32_t *)realloc(s->prev_fb, frame_bytes);
            s->prev_fb_px = (size_t)w * (size_t)h;
            memset(s->prev_fb, 0xFF, frame_bytes);
            s->full_redraw = 1;
        }
        return capture_and_send_frame_tcp(s);
    }

    if (!XShmGetImage(s->dpy, s->root, s->shm_img, 0, 0, AllPlanes)) {
        return 0;
    }

    const int stride_px = s->shm_img->bytes_per_line / 4;
    const uint32_t *src = (const uint32_t *)s->shm_img->data;
    const size_t row_bytes = (size_t)w * 4u;

    uint16_t dx0 = w, dy0 = h, dx1 = 0, dy1 = 0;
    int changed = 0;

    if (s->full_redraw) {
        for (uint16_t y = 0; y < h; y++) {
            const uint32_t *sr = src + (size_t)y * (size_t)stride_px;
            uint32_t *dr = s->shm_pixels + (size_t)y * (size_t)w;
            memcpy(dr, sr, row_bytes);
        }
        dx0 = 0; dy0 = 0; dx1 = w; dy1 = h;
        changed = 1;
    } else {
        for (uint16_t y = 0; y < h; y++) {
            const uint32_t *sr = src + (size_t)y * (size_t)stride_px;
            uint32_t *dr = s->shm_pixels + (size_t)y * (size_t)w;
            if (memcmp(sr, dr, row_bytes) != 0) {
                uint16_t rx0 = 0;
                while (rx0 < w && sr[rx0] == dr[rx0]) rx0++;
                uint16_t rx1 = (uint16_t)(w - 1u);
                while (rx1 > rx0 && sr[rx1] == dr[rx1]) rx1--;
                memcpy(dr + rx0, sr + rx0, (size_t)(rx1 - rx0 + 1u) * 4u);
                if (rx0 < dx0) dx0 = rx0;
                if (y   < dy0) dy0 = y;
                if ((uint16_t)(rx1 + 1u) > dx1) dx1 = (uint16_t)(rx1 + 1u);
                if ((uint16_t)(y   + 1u) > dy1) dy1 = (uint16_t)(y   + 1u);
                changed = 1;
            }
        }
    }

    s->full_redraw = 0;
    if (!changed) return 0;

    uint32_t seq = ++s->frame_seq;
    __sync_synchronize();
    s->shm_slot->width     = w;
    s->shm_slot->height    = h;
    s->shm_slot->stride    = (uint32_t)w * 4u;
    s->shm_slot->dirty_x   = dx0;
    s->shm_slot->dirty_y   = dy0;
    s->shm_slot->dirty_w   = (uint32_t)(dx1 - dx0);
    s->shm_slot->dirty_h   = (uint32_t)(dy1 - dy0);
    s->shm_slot->pixel_fmt = 0;
    s->shm_slot->frame_seq = seq;
    __sync_synchronize();

    portal_shm_frame_t sf;
    sf.seq      = seq;
    sf.fb_w     = w;
    sf.fb_h     = h;
    sf.dirty_x  = dx0;
    sf.dirty_y  = dy0;
    sf.dirty_w  = (uint16_t)(dx1 - dx0);
    sf.dirty_h  = (uint16_t)(dy1 - dy0);
    sf.reserved = 0;
    wbuf_append_msg(&s->wb, PMSG_SHM_FRAME, &sf, sizeof(sf));
    s->tcp_bytes_sent += s->wb.len;
    if (wbuf_flush(&s->wb, s->sock) != 0) return -1;

    s->stats_frames++;
    uint64_t now = now_ms();
    if (s->stats_t0 == 0) {
        s->stats_t0 = now;
    } else if (now - s->stats_t0 >= 3000ULL) {
        double secs = (double)(now - s->stats_t0) / 1000.0;
        fprintf(stderr, "[portal:%d] Zero-Copy SHM: %.1f FPS (%u frames / %.1fs, total_seq=%u, tcp=%llu B)\n",
                s->disp_num, (double)s->stats_frames / secs, s->stats_frames, secs,
                seq, (unsigned long long)s->tcp_bytes_sent);
        s->stats_t0 = now;
        s->stats_frames = 0;
    }
    return 1;
}

/* ============================================================================
 * Stage-1 Fallback: Capture + Dirty-Tile Diff + RLE32 Encode + Send Frame
 * ============================================================================ */
static int capture_and_send_frame_tcp(session_t *s) {
    if (!s->shm_attached || !s->shm_img) return 0;

    if (!XShmGetImage(s->dpy, s->root, s->shm_img, 0, 0, AllPlanes)) {
        return 0;
    }

    const uint16_t w = s->cur_w;
    const uint16_t h = s->cur_h;
    const int stride_px = s->shm_img->bytes_per_line / 4;
    const uint32_t *src = (const uint32_t *)s->shm_img->data;

    typedef struct { uint16_t x, y, tw, th; } dirty_tile_t;
    static dirty_tile_t dirty[8400]; /* max 120x68 = 8160 tiles at 3840x2160 */
    uint16_t ndirty = 0;
    uint16_t dx0 = w, dy0 = h, dx1 = 0, dy1 = 0;

    for (uint16_t ty = 0; ty < h; ty += PORTAL_TILE_SIZE) {
        uint16_t th = (uint16_t)(((uint32_t)ty + PORTAL_TILE_SIZE <= h) ? PORTAL_TILE_SIZE : (uint32_t)(h - ty));
        for (uint16_t tx = 0; tx < w; tx += PORTAL_TILE_SIZE) {
            uint16_t tw = (uint16_t)(((uint32_t)tx + PORTAL_TILE_SIZE <= w) ? PORTAL_TILE_SIZE : (uint32_t)(w - tx));
            int changed = s->full_redraw;
            if (!changed) {
                for (uint16_t r = 0; r < th; r++) {
                    const uint32_t *sp = src + (size_t)(ty + r) * (size_t)stride_px + tx;
                    const uint32_t *pp = s->prev_fb + (size_t)(ty + r) * (size_t)w + tx;
                    if (memcmp(sp, pp, (size_t)tw * 4u) != 0) {
                        changed = 1;
                        break;
                    }
                }
            }
            if (changed) {
                dirty[ndirty].x  = tx;
                dirty[ndirty].y  = ty;
                dirty[ndirty].tw = tw;
                dirty[ndirty].th = th;
                ndirty++;
                if (tx < dx0) dx0 = tx;
                if (ty < dy0) dy0 = ty;
                if (tx + tw > dx1) dx1 = (uint16_t)(tx + tw);
                if (ty + th > dy1) dy1 = (uint16_t)(ty + th);

                /* Copy updated tile into prev_fb */
                for (uint16_t r = 0; r < th; r++) {
                    const uint32_t *sp = src + (size_t)(ty + r) * (size_t)stride_px + tx;
                    uint32_t *pp = s->prev_fb + (size_t)(ty + r) * (size_t)w + tx;
                    memcpy(pp, sp, (size_t)tw * 4u);
                }
            }
        }
    }

    s->full_redraw = 0;
    if (ndirty == 0) return 0;

    uint32_t seq = ++s->frame_seq;
    portal_frame_begin_t fb;
    fb.seq       = seq;
    fb.fb_w      = w;
    fb.fb_h      = h;
    fb.dirty_x   = dx0;
    fb.dirty_y   = dy0;
    fb.dirty_w   = (uint16_t)(dx1 - dx0);
    fb.dirty_h   = (uint16_t)(dy1 - dy0);
    fb.num_tiles = ndirty;
    fb.pad       = 0;
    wbuf_append_msg(&s->wb, PMSG_FRAME_BEGIN, &fb, sizeof(fb));

    uint32_t tile_raw[PORTAL_TILE_SIZE * PORTAL_TILE_SIZE];
    uint32_t tile_rle[PORTAL_TILE_SIZE * PORTAL_TILE_SIZE + 64];

    for (uint16_t i = 0; i < ndirty; i++) {
        uint16_t tx = dirty[i].x, ty = dirty[i].y, tw = dirty[i].tw, th = dirty[i].th;
        size_t npx = (size_t)tw * (size_t)th;
        for (uint16_t r = 0; r < th; r++) {
            const uint32_t *sp = src + (size_t)(ty + r) * (size_t)stride_px + tx;
            memcpy(&tile_raw[(size_t)r * tw], sp, (size_t)tw * 4u);
        }

        size_t raw_bytes = npx * 4u;
        size_t rle_bytes = encode_rle32(tile_raw, npx, tile_rle, npx);

        portal_tile_hdr_t thdr;
        thdr.x = tx; thdr.y = ty; thdr.w = tw; thdr.h = th;
        thdr.pad[0] = thdr.pad[1] = thdr.pad[2] = 0;

        portal_hdr_t mh;
        mh.magic = PORTAL_MAGIC;
        mh.type  = PMSG_TILE;
        mh.flags = 0;

        if (rle_bytes > 0 && rle_bytes < raw_bytes) {
            thdr.encoding = PTILE_RLE32;
            mh.len = (uint32_t)(sizeof(thdr) + rle_bytes);
            wbuf_append(&s->wb, &mh, sizeof(mh));
            wbuf_append(&s->wb, &thdr, sizeof(thdr));
            wbuf_append(&s->wb, tile_rle, rle_bytes);
        } else {
            thdr.encoding = PTILE_RAW32;
            mh.len = (uint32_t)(sizeof(thdr) + raw_bytes);
            wbuf_append(&s->wb, &mh, sizeof(mh));
            wbuf_append(&s->wb, &thdr, sizeof(thdr));
            wbuf_append(&s->wb, tile_raw, raw_bytes);
        }
    }

    portal_frame_end_t fe;
    fe.seq = seq;
    wbuf_append_msg(&s->wb, PMSG_FRAME_END, &fe, sizeof(fe));

    s->tcp_bytes_sent += s->wb.len;
    if (wbuf_flush(&s->wb, s->sock) != 0) return -1;
    return 1;
}

static int capture_and_send_frame(session_t *s) {
    if (s->use_stage3) return 0; /* Stage 3: 0% CPU, GPU DMA-BUF composited directly on host GPU! */
    if (s->use_shm) return capture_and_send_frame_shm(s);
    return capture_and_send_frame_tcp(s);
}

/* ============================================================================
 * Universal Keyboard Injection & Modifier/Lock Reconciliation (#6)
 * ============================================================================ */
static void inject_x11_key(session_t *s, KeyCode kc, int down) {
    if (!s->dpy || kc < 8) return;
    if (down) {
        s->key_down[kc] = 1;
        XTestFakeKeyEvent(s->dpy, kc, True, CurrentTime);
    } else {
        s->key_down[kc] = 0;
        XTestFakeKeyEvent(s->dpy, kc, False, CurrentTime);
    }
}

static KeyCode resolve_portal_keycode(session_t *s, const portal_key_t *k) {
    if (s->evdev_keymap_ok && k->scancode > 0 && k->scancode < 128u) {
        uint8_t ev = 0;
        if ((k->flags & PKEY_PAUSE) || k->vk == 0x13u) {
            ev = 119; /* KEY_PAUSE */
        } else if (k->flags & PKEY_EXTENDED) {
            ev = k_xt_ext_to_evdev[k->scancode];
        } else {
            ev = k_xt_to_evdev[k->scancode];
        }
        if (ev > 0 && ev <= 247) {
            return (KeyCode)(ev + 8u);
        }
    }
    KeySym ks = vk_to_keysym(k->vk, k->flags);
    if (ks != NoSymbol) return XKeysymToKeycode(s->dpy, ks);
    return 0;
}

static void handle_sync_keys(session_t *s, const portal_sync_keys_t *sk) {
    if (!s->dpy || !sk) return;
    if (sk->release_all) {
        int any = 0;
        for (int kc = 8; kc < 256; kc++) {
            if (s->key_down[kc]) {
                s->key_down[kc] = 0;
                XTestFakeKeyEvent(s->dpy, (KeyCode)kc, False, CurrentTime);
                any = 1;
            }
        }
        if (any) XFlush(s->dpy);
        return;
    }

    /* Stage-3 native Wayland wl_keyboard.modifiers in win98-compositor is authoritative
     * from host Xorg; never let Win98's stale WM_SETFOCUS PMSG_SYNC_KEYS fight it via XTest. */
    if (s->use_stage3) return;

    /* Reconcile live modifier state on WM_SETFOCUS */
    static const struct { uint16_t bit; uint8_t ev; KeySym ks; } k_mods[6] = {
        { PMOD_LSHIFT, 42,  XK_Shift_L   },
        { PMOD_RSHIFT, 54,  XK_Shift_R   },
        { PMOD_LCTRL,  29,  XK_Control_L },
        { PMOD_RCTRL,  97,  XK_Control_R },
        { PMOD_LALT,   56,  XK_Alt_L     },
        { PMOD_RALT,   100, XK_Alt_R     },
    };
    int changed = 0;
    for (int i = 0; i < 6; i++) {
        KeyCode kc = s->evdev_keymap_ok ? (KeyCode)(k_mods[i].ev + 8u)
                                        : XKeysymToKeycode(s->dpy, k_mods[i].ks);
        if (kc < 8) continue;
        int want = (sk->mods & k_mods[i].bit) ? 1 : 0;
        if (s->key_down[kc] != want) {
            inject_x11_key(s, kc, want);
            changed = 1;
        }
    }

    /* Reconcile CapsLock & NumLock via XKB locked_mods (works in headless Xwayland/Xvfb!) */
    if (sk->locks != 0xFFFFu) {
        XkbStateRec xst;
        if (XkbGetState(s->dpy, XkbUseCoreKbd, &xst) == Success) {
            int x_caps = (xst.locked_mods & LockMask) ? 1 : 0;
            int w_caps = (sk->locks & PLOCK_CAPS) ? 1 : 0;
            if (x_caps != w_caps) {
                KeyCode kc = s->evdev_keymap_ok ? (KeyCode)(58 + 8) : XKeysymToKeycode(s->dpy, XK_Caps_Lock);
                if (kc >= 8) {
                    XTestFakeKeyEvent(s->dpy, kc, True, CurrentTime);
                    XTestFakeKeyEvent(s->dpy, kc, False, CurrentTime);
                    changed = 1;
                }
            }
            int x_num = (xst.locked_mods & Mod2Mask) ? 1 : 0;
            int w_num = (sk->locks & PLOCK_NUM) ? 1 : 0;
            if (x_num != w_num) {
                KeyCode kc = s->evdev_keymap_ok ? (KeyCode)(69 + 8) : XKeysymToKeycode(s->dpy, XK_Num_Lock);
                if (kc >= 8) {
                    XTestFakeKeyEvent(s->dpy, kc, True, CurrentTime);
                    XTestFakeKeyEvent(s->dpy, kc, False, CurrentTime);
                    changed = 1;
                }
            }
        }
    }
    if (changed) XFlush(s->dpy);
}

/* ============================================================================
 * Cross-OS Path Translator (~uXXXXXXXX Alias Codec) & XDND v5 Bridge (#25/#39)
 * ============================================================================ */
static uint32_t dnd_fnv1a(const char *s, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint8_t)s[i];
        h *= 16777619u;
    }
    return h;
}

static int dnd_cp_is_cp1252_safe(uint32_t cp) {
    if (cp < 0x20u || cp == 0x7Fu) return 0;
    if (cp == '<' || cp == '>' || cp == ':' || cp == '"' ||
        cp == '/' || cp == '\\' || cp == '|' || cp == '?' || cp == '*') return 0;
    if (cp <= 0x7Eu || (cp >= 0xA0u && cp <= 0xFFu)) return 1;
    for (int i = 0; i < 32; i++) {
        if (g_cp1252_hi[i] == cp && cp >= 0x100u) return 1;
    }
    return 0;
}

static void dnd_linux_comp_to_win98(const char *utf8, char *out, size_t cap) {
    size_t len = strlen(utf8);
    int safe = (len > 0 && len <= 220 && utf8[len - 1] != '.' && utf8[len - 1] != ' ' &&
                !(len >= 2 && utf8[0] == '~' && (utf8[1] == 'u' || utf8[1] == 'U')));
    size_t o = 0;
    const uint8_t *p = (const uint8_t *)utf8;
    if (safe) {
        while (*p && o + 1 < cap) {
            uint32_t cp = 0;
            if (*p < 0x80) cp = *p++;
            else if ((*p & 0xE0) == 0xC0 && p[1]) { cp = ((p[0] & 0x1Fu) << 6) | (p[1] & 0x3Fu); p += 2; }
            else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) { cp = ((p[0] & 0x0Fu) << 12) | ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu); p += 3; }
            else { safe = 0; break; }
            if (!dnd_cp_is_cp1252_safe(cp)) { safe = 0; break; }
            out[o++] = (char)unicode_to_cp1252_byte(cp);
        }
    }
    if (safe) { out[o] = '\0'; return; }

    /* Identical deterministic ~uXXXXXXXX_<prefix>.<ext> alias as viofs9.vxd */
    uint32_t h = dnd_fnv1a(utf8, len);
    size_t dot = len;
    for (size_t i = 0; i < len; i++) if (utf8[i] == '.') dot = i;
    if (dot == 0 || dot == len - 1) dot = len;
    int has_ext = (dot < len && (len - dot - 1) <= 12);
    if (has_ext) {
        for (size_t i = dot + 1; i < len; i++) {
            unsigned char c = (unsigned char)utf8[i];
            if (!(isalnum(c) || c == '-' || c == '_')) { has_ext = 0; break; }
        }
    }
    o = (size_t)snprintf(out, cap, "~u%08x_", h);
    size_t pcnt = 0;
    for (size_t i = 0; i < dot && pcnt < 16 && o + 18 < cap; i++) {
        unsigned char c = (unsigned char)utf8[i];
        if (isalnum(c) || c == '-' || c == '_') { out[o++] = (char)c; pcnt++; }
        else if (c == ' ' && pcnt > 0 && out[o - 1] != '_') { out[o++] = '_'; pcnt++; }
    }
    if (pcnt == 0 && o + 5 < cap) { memcpy(out + o, "utf8", 4); o += 4; }
    if (has_ext && o + (len - dot) + 1 < cap) {
        memcpy(out + o, utf8 + dot, len - dot);
        o += (len - dot);
    }
    out[o] = '\0';
}

static void dnd_resolve_linux_comp(const char *parent, const char *comp, char *out, size_t cap) {
    char cand[1400];
    snprintf(cand, sizeof(cand), "%s/%s", parent, comp);
    if (access(cand, F_OK) == 0) { snprintf(out, cap, "%s", comp); return; }
    DIR *dir = opendir(parent);
    if (!dir) { snprintf(out, cap, "%s", comp); return; }
    int is_ualias = (strlen(comp) >= 11 && comp[0] == '~' && (comp[1] == 'u' || comp[1] == 'U') && comp[10] == '_');
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (de->d_name[0] == '.' && (de->d_name[1] == '\0' || (de->d_name[1] == '.' && de->d_name[2] == '\0')))
            continue;
        if (is_ualias) {
            char pref[16];
            snprintf(pref, sizeof(pref), "~u%08x_", dnd_fnv1a(de->d_name, strlen(de->d_name)));
            if (strncasecmp(comp, pref, 11) == 0) {
                snprintf(out, cap, "%s", de->d_name);
                closedir(dir);
                return;
            }
        }
        if (strcasecmp(de->d_name, comp) == 0) {
            snprintf(out, cap, "%s", de->d_name);
            closedir(dir);
            return;
        }
    }
    closedir(dir);
    snprintf(out, cap, "%s", comp);
}

static int win98_path_to_linux(const char *win, char *out, size_t cap) {
    const char *home = getenv("WIN98_DATA_DIR");
    if (!home || !home[0]) home = "/var/lib/win98";
    const char *shared = getenv("PORTAL_SHARED_DIR");
    if (!shared || !shared[0]) shared = "/var/lib/win98/shared";

    size_t ulen = 0;
    char *utf8 = cp1252_crlf_to_utf8_lf((const uint8_t *)win, strlen(win), &ulen);
    if (!utf8) return -1;

    const char *base = NULL;
    const char *rest = NULL;
    if ((utf8[0] == 'C' || utf8[0] == 'c') && utf8[1] == ':') {
        base = "/mnt/win98/C";
        rest = utf8 + 2;
    } else if ((utf8[0] == 'L' || utf8[0] == 'l') && utf8[1] == ':') {
        base = home;
        rest = utf8 + 2;
    } else if (strncasecmp(utf8, "\\\\linuxhost\\shared", 18) == 0) {
        base = shared;
        rest = utf8 + 18;
    } else if (strncasecmp(utf8, "\\\\viofs\\linux", 13) == 0) {
        base = home;
        rest = utf8 + 13;
    } else {
        free(utf8);
        return -1;
    }

    char cur[1024];
    snprintf(cur, sizeof(cur), "%s", base);
    while (*rest == '\\' || *rest == '/') rest++;
    while (*rest) {
        char comp[256];
        size_t ci = 0;
        while (*rest && *rest != '\\' && *rest != '/' && ci + 1 < sizeof(comp)) comp[ci++] = *rest++;
        comp[ci] = '\0';
        while (*rest == '\\' || *rest == '/') rest++;
        if (!comp[0] || strcmp(comp, ".") == 0) continue;
        char realc[256];
        if (strcmp(base, "/mnt/win98/C") == 0) snprintf(realc, sizeof(realc), "%s", comp);
        else dnd_resolve_linux_comp(cur, comp, realc, sizeof(realc));
        size_t cl = strlen(cur);
        snprintf(cur + cl, sizeof(cur) - cl, "/%s", realc);
    }
    free(utf8);
    snprintf(out, cap, "%s", cur);
    return 0;
}

static int linux_path_to_win98(const char *lin, char *out, size_t cap) {
    const char *home = getenv("WIN98_DATA_DIR");
    if (!home || !home[0]) home = "/var/lib/win98";
    size_t hlen = strlen(home);

    if (strncmp(lin, "/mnt/win98/C", 12) == 0 && (lin[12] == '/' || lin[12] == '\0')) {
        const char *rest = lin + 12;
        if (*rest == '/') rest++;
        char tmp[1024];
        utf8_to_win98_cp1252(rest, tmp, sizeof(tmp));
        for (char *p = tmp; *p; p++) if (*p == '/') *p = '\\';
        snprintf(out, cap, "C:\\%.*s", (int)(cap > 4 ? cap - 4 : 0), tmp);
        return 0;
    }
    if (strncmp(lin, home, hlen) == 0 && (lin[hlen] == '/' || lin[hlen] == '\0')) {
        const char *rest = lin + hlen;
        if (*rest == '/') rest++;
        snprintf(out, cap, "L:\\");
        while (*rest) {
            char comp[256], wcomp[256];
            size_t ci = 0;
            while (*rest && *rest != '/' && ci + 1 < sizeof(comp)) comp[ci++] = *rest++;
            comp[ci] = '\0';
            while (*rest == '/') rest++;
            if (!comp[0]) continue;
            dnd_linux_comp_to_win98(comp, wcomp, sizeof(wcomp));
            size_t ol = strlen(out);
            if (ol > 3 && out[ol - 1] != '\\' && ol + 1 < cap) { out[ol++] = '\\'; out[ol] = '\0'; }
            snprintf(out + ol, cap - ol, "%s", wcomp);
        }
        return 0;
    }
    return -1;
}

static void url_encode_path(const char *path, char *out, size_t cap) {
    static const char hx[] = "0123456789ABCDEF";
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)path; *p && o + 4 < cap; p++) {
        if (isalnum(*p) || *p == '/' || *p == '-' || *p == '_' || *p == '.' || *p == '~') {
            out[o++] = (char)*p;
        } else {
            out[o++] = '%';
            out[o++] = hx[(*p >> 4) & 0xF];
            out[o++] = hx[*p & 0xF];
        }
    }
    out[o] = '\0';
}

static void url_decode_inplace(char *s) {
    char *r = s, *w = s;
    while (*r) {
        if (*r == '%' && isxdigit((unsigned char)r[1]) && isxdigit((unsigned char)r[2])) {
            char hx[3] = { r[1], r[2], 0 };
            *w++ = (char)strtol(hx, NULL, 16);
            r += 3;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
}

static int win_get_xdnd_version(session_t *s, Window w) {
    if (!s->dpy || w == None || s->atom_xdnd_aware == None) return 0;
    Atom actual = None;
    int fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *data = NULL;
    int ver = 0;
    if (XGetWindowProperty(s->dpy, w, s->atom_xdnd_aware, 0, 1, False, AnyPropertyType,
                           &actual, &fmt, &nitems, &bytes_after, &data) == Success && data) {
        if (fmt == 32 && nitems >= 1) {
            unsigned long v = *(const unsigned long *)data;
            ver = (v > 0 && v <= 10) ? (int)v : 1;
        }
        XFree(data);
    }
    return ver;
}

static Window query_xdnd_proxy_prop(session_t *s, Window w) {
    if (!s->dpy || w == None || s->atom_xdnd_proxy == None) return None;
    Atom actual = None;
    int fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *data = NULL;
    Window proxy = None;
    if (XGetWindowProperty(s->dpy, w, s->atom_xdnd_proxy, 0, 1, False, XA_WINDOW,
                           &actual, &fmt, &nitems, &bytes_after, &data) == Success && data) {
        if (fmt == 32 && nitems >= 1) {
            proxy = (Window)(*(const unsigned long *)data);
        }
        XFree(data);
    }
    return proxy;
}

/* XDND v5 spec: follow XdndProxy and verify proxy points to itself & advertises XdndAware */
static Window resolve_xdnd_proxy(session_t *s, Window w, int *out_ver) {
    Window proxy = query_xdnd_proxy_prop(s, w);
    if (proxy != None && proxy != w) {
        Window back = query_xdnd_proxy_prop(s, proxy);
        int pver = win_get_xdnd_version(s, proxy);
        if (back == proxy && pver > 0) {
            if (out_ver) *out_ver = pver;
            return proxy;
        }
    }
    int v = win_get_xdnd_version(s, w);
    if (out_ver) *out_ver = v;
    return (v > 0) ? w : None;
}

static Window find_xdnd_target(session_t *s, Window root_win, int rx, int ry, int *out_ver) {
    Window cur = root_win;
    int best_ver = 0;
    Window best = resolve_xdnd_proxy(s, cur, &best_ver);
    for (int depth = 0; depth < 16; depth++) {
        Window child = None;
        int dx = 0, dy = 0;
        if (!XTranslateCoordinates(s->dpy, s->root, cur, rx, ry, &dx, &dy, &child) || child == None)
            break;
        int cv = 0;
        Window cand = resolve_xdnd_proxy(s, child, &cv);
        if (cand != None && cv > 0) {
            best = cand;
            best_ver = cv;
        }
        cur = child;
    }
    if (out_ver) *out_ver = (best_ver > 0) ? (best_ver > 5 ? 5 : best_ver) : 5;
    return best;
}

static void dnd_inject_drop_from_win98(session_t *s, portal_xwin_t *pw,
                                       const portal_dnd_drop_t *dh,
                                       const char *paths_buf, size_t paths_len) {
    if (!s->dpy || pw->xwin == None || dh->count == 0) return;
    size_t ucap = paths_len * 3 + 256;
    char *ulist = (char *)malloc(ucap);
    if (!ulist) return;
    size_t ulen = 0;

    size_t off = 0;
    int valid = 0;
    for (uint16_t i = 0; i < dh->count && off < paths_len; i++) {
        const char *wp = paths_buf + off;
        size_t wlen = strnlen(wp, paths_len - off);
        off += wlen + 1;
        if (wlen == 0) continue;
        char lpath[1024], enc[2048];
        if (win98_path_to_linux(wp, lpath, sizeof(lpath)) == 0) {
            url_encode_path(lpath, enc, sizeof(enc));
            int n = snprintf(ulist + ulen, ucap - ulen, "file://%s\r\n", enc);
            if (n > 0 && ulen + (size_t)n < ucap) {
                ulen += (size_t)n;
                valid++;
            }
        }
    }
    if (valid == 0) { free(ulist); return; }

    int rx = (s->use_stage3 ? (int)pw->x : 0) + (int)dh->x;
    int ry = (s->use_stage3 ? (int)pw->y : 0) + (int)dh->y;
    int xdnd_ver = 5;
    Window target = find_xdnd_target(s, pw->xwin, rx, ry, &xdnd_ver);
    if (target == None) {
        target = pw->xwin;
        xdnd_ver = 5;
    }

    free(s->dnd_uri_list);
    s->dnd_uri_list = ulist;
    s->dnd_uri_len  = ulen;
    s->dnd_drop_target = target;
    s->dnd_drop_state  = 1;
    s->dnd_drop_ts_ms  = now_ms();

    Time ts = wm_server_time(s);
    XSetSelectionOwner(s->dpy, s->atom_xdnd_selection, s->dnd_win, ts);

    XEvent enter;
    memset(&enter, 0, sizeof(enter));
    enter.xclient.type         = ClientMessage;
    enter.xclient.window       = target;
    enter.xclient.message_type = s->atom_xdnd_enter;
    enter.xclient.format       = 32;
    enter.xclient.data.l[0]    = (long)s->dnd_win;
    enter.xclient.data.l[1]    = ((long)xdnd_ver << 24); /* negotiated min(5, target_ver), <=3 types */
    enter.xclient.data.l[2]    = (long)s->atom_text_uri_list;
    enter.xclient.data.l[3]    = (long)s->atom_text_plain;
    enter.xclient.data.l[4]    = None;
    XSendEvent(s->dpy, target, False, NoEventMask, &enter);

    XEvent pos;
    memset(&pos, 0, sizeof(pos));
    pos.xclient.type         = ClientMessage;
    pos.xclient.window       = target;
    pos.xclient.message_type = s->atom_xdnd_position;
    pos.xclient.format       = 32;
    pos.xclient.data.l[0]    = (long)s->dnd_win;
    pos.xclient.data.l[1]    = 0;
    pos.xclient.data.l[2]    = (long)(((uint32_t)(rx & 0xFFFF) << 16) | (uint32_t)(ry & 0xFFFF));
    pos.xclient.data.l[3]    = (long)ts;
    pos.xclient.data.l[4]    = (long)s->atom_xdnd_action_copy;
    XSendEvent(s->dpy, target, False, NoEventMask, &pos);
    XFlush(s->dpy);
    fprintf(stderr, "[portal:%d] XDND v%d Win98->Linux drop (%d file(s)) at (%d,%d) -> 0x%lx: %.*s",
            s->disp_num, xdnd_ver, valid, rx, ry, (unsigned long)target, (int)ulen, ulist);
}

static void dnd_handle_linux_uris(session_t *s, Atom prop) {
    Atom actual = None;
    int fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *data = NULL;
    if (XGetWindowProperty(s->dpy, s->dnd_win, prop, 0, 65536, True, AnyPropertyType,
                           &actual, &fmt, &nitems, &bytes_after, &data) != Success || !data)
        return;

    char *txt = (char *)malloc(nitems + 1);
    if (!txt) { XFree(data); return; }
    memcpy(txt, data, nitems);
    txt[nitems] = '\0';
    XFree(data);

    uint8_t pkt[4096];
    portal_dnd_start_t *hdr = (portal_dnd_start_t *)pkt;
    size_t po = sizeof(*hdr);
    uint16_t cnt = 0;

    char *saveptr = NULL;
    for (char *line = strtok_r(txt, "\r\n", &saveptr); line; line = strtok_r(NULL, "\r\n", &saveptr)) {
        if (line[0] == '#' || strncmp(line, "file://", 7) != 0) continue;
        char *p = line + 7;
        if (strncmp(p, "localhost/", 10) == 0) p += 9;
        url_decode_inplace(p);
        char wpath[512];
        if (linux_path_to_win98(p, wpath, sizeof(wpath)) == 0) {
            size_t wl = strlen(wpath) + 1;
            if (po + wl < sizeof(pkt)) {
                memcpy(pkt + po, wpath, wl);
                po += wl;
                cnt++;
            }
        }
    }
    free(txt);

    if (cnt > 0) {
        /* Release LMB cleanly (no destructive XK_Escape) and hand off to Win98 OLE DoDragDrop */
        inject_x11_btn(s, 1u, 0);
        XFlush(s->dpy);
        if (s->use_stage3 && s->s3_fd >= 0) {
            portal_xwin_t *apw = find_primary_managed_win(s);
            stage3_ctrl_msg_t cm;
            memset(&cm, 0, sizeof(cm));
            cm.magic = STAGE3_CTRL_MAGIC;
            cm.cmd   = S3CMD_WM_DRAG_HANDOFF;
            cm.slot  = (apw && apw->s3_slot >= 0) ? (uint16_t)apw->s3_slot : 0u;
            stage3_ctrl_reply_t rep;
            memset(&rep, 0, sizeof(rep));
            int hrc = stage3_call_sync(s, &cm, -1, &rep);
            s->mouse_left_down = 0;
            if (hrc != 0 || !rep.ok) {
                return;
            }
            s->ignore_guest_mouse_until_ms = now_ms() + 350ULL;
            usleep(8000);
        } else {
            s->mouse_left_down = 0;
        }

        hdr->count = cnt;
        hdr->pad   = 0;
        wbuf_append_msg(&s->wb, PMSG_DND_START, pkt, (uint32_t)po);
        wbuf_flush(&s->wb, s->sock);
        fprintf(stderr, "[portal:%d] XDND Linux->Win98 handoff (%u file(s))!\n", s->disp_num, (unsigned)cnt);
    }
}

static void handle_broker_client(session_t *s, int cfd) {
    struct timeval tv = { .tv_sec = 0, .tv_usec = 500000 };
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    char buf[4096];
    size_t got = 0;
    while (got + 1 < sizeof(buf)) {
        ssize_t r = recv(cfd, buf + got, sizeof(buf) - 1 - got, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        got += (size_t)r;
        if (memchr(buf, '\n', got) != NULL) break;
    }
    if (got == 0) return;
    buf[got] = '\0';
    while (got > 0 && (buf[got - 1] == '\n' || buf[got - 1] == '\r')) buf[--got] = '\0';

    if (strncmp(buf, "OPEN_URL ", 9) == 0) {
        const char *url = buf + 9;
        char arg_buf[4096];
        if (strncmp(url, "@argfile:", 9) == 0) {
            if (!read_portal_argfile(url, arg_buf, sizeof(arg_buf))) {
                const char *err = "ERR\n";
                (void)send(cfd, err, 4, MSG_NOSIGNAL);
                return;
            }
            url = arg_buf;
        }
        if (!url[0] || url[0] == '-') {
            const char *err = "ERR\n";
            (void)send(cfd, err, 4, MSG_NOSIGNAL);
            return;
        }
        pid_t pid = fork();
        if (pid == 0) {
            setsid();
            close_inherited_fds();
            setup_child_env_common(s);
            if (!s->use_stage3) {
                setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1);
            }
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); close(dn); }
            if (strcmp(s->app_norm, "browser") == 0) {
                if (s->browser_is_falkon) {
                    execlp("falkon", "falkon", "--profile", s->browser_profile, "--", url, (char *)NULL);
                } else {
                    const char *cbin = find_chromium_bin();
                    if (!cbin) cbin = "chromium";
                    char udd_arg[600];
                    snprintf(udd_arg, sizeof(udd_arg), "--user-data-dir=%s", s->browser_profile);
                    if (s->use_stage3) {
                        execlp(cbin, cbin,
                               "--ozone-platform=x11",
                               "--no-first-run",
                               "--no-default-browser-check",
                               udd_arg,
                               "--",
                               url,
                               (char *)NULL);
                    } else {
                        execlp(cbin, cbin,
                               "--ozone-platform=x11",
                               "--no-first-run",
                               "--no-default-browser-check",
                               "--disable-gpu",
                               "--disable-gpu-compositing",
                               "--disable-dev-shm-usage",
                               udd_arg,
                               "--",
                               url,
                               (char *)NULL);
                    }
                }
            } else if (strcmp(s->app_norm, "discord") == 0) {
                execlp("discord-portal", "discord-portal", "--", url, (char *)NULL);
            } else if (s->app_norm[0]) {
                char cmd_arg[512];
                snprintf(cmd_arg, sizeof(cmd_arg), "%s \"$1\"", s->app_norm);
                execlp("/bin/sh", "sh", "-c", cmd_arg, "sh", url, (char *)NULL);
            }
            _exit(127);
        }
        portal_xwin_t *apw = find_primary_managed_win(s);
        wbuf_append_msg_w(&s->wb, PMSG_RAISE, apw ? apw->win_id : 0u, NULL, 0);
        wbuf_flush(&s->wb, s->sock);
        if (s->dpy && apw && apw->xwin != None) {
            wm_stack_raise_managed(s, apw);
            XFlush(s->dpy);
        }
        const char *ok = "OK\n";
        (void)send(cfd, ok, 3, MSG_NOSIGNAL);
    } else if (strcmp(buf, "RAISE") == 0) {
        portal_xwin_t *apw = find_primary_managed_win(s);
        wbuf_append_msg_w(&s->wb, PMSG_RAISE, apw ? apw->win_id : 0u, NULL, 0);
        wbuf_flush(&s->wb, s->sock);
        const char *ok = "OK\n";
        (void)send(cfd, ok, 3, MSG_NOSIGNAL);
    } else {
        const char *err = "ERR\n";
        (void)send(cfd, err, 4, MSG_NOSIGNAL);
    }
}

static void setup_session_broker(session_t *s, const char *app_name) {
    s->broker_fd = -1;
    s->term_evt_fd = -1;
    s->browser_is_falkon = 0;
    s->browser_profile[0] = '\0';
    if (is_browser_app_name(app_name)) {
        snprintf(s->app_norm, sizeof(s->app_norm), "browser");
        int want_falkon = (app_name && strcmp(app_name, "falkon") == 0);
        if (want_falkon || find_chromium_bin() == NULL) {
            s->browser_is_falkon = 1;
            snprintf(s->browser_profile, sizeof(s->browser_profile), "portal98_%d", s->slot_idx);
        } else {
            const char *home = getenv("HOME");
            if (!home || !home[0]) home = "/tmp";
            char def_dir[512];
            snprintf(def_dir, sizeof(def_dir), "%s/.config/chromium", home);
            if (!chromium_profile_in_use(def_dir)) {
                snprintf(s->browser_profile, sizeof(s->browser_profile), "%s", def_dir);
            } else {
                char base[512];
                snprintf(base, sizeof(base), "%s/.config", home);
                mkdir(base, 0700);
                snprintf(base, sizeof(base), "%s/.config/chromium-portal98", home);
                mkdir(base, 0700);
                snprintf(s->browser_profile, sizeof(s->browser_profile),
                         "%s/.config/chromium-portal98/slot_%d", home, s->slot_idx);
                mkdir(s->browser_profile, 0700);
            }
        }
    } else {
        snprintf(s->app_norm, sizeof(s->app_norm), "%s", app_name);
        snprintf(s->browser_profile, sizeof(s->browser_profile), "portal98_%d", s->slot_idx);
    }
    snprintf(s->broker_sock_path, sizeof(s->broker_sock_path), "/run/win98-appliance/portal-slot-%d.sock", s->slot_idx);
    snprintf(s->broker_info_path, sizeof(s->broker_info_path), "/run/win98-appliance/portal-slot-%d.info", s->slot_idx);
    snprintf(s->term_sock_path, sizeof(s->term_sock_path), "/run/win98-appliance/portal-term-%d.sock",
             s->slot_idx >= 0 ? s->slot_idx : (int)getpid());
    unlink(s->term_sock_path);
    snprintf(s->term_evt_sock_path, sizeof(s->term_evt_sock_path), "/run/win98-appliance/portal-term-evt-%d.sock",
             s->slot_idx >= 0 ? s->slot_idx : (int)getpid());
    unlink(s->term_evt_sock_path);
    if (strcmp(s->app_norm, "term") == 0 || strcmp(s->app_norm, "portal-term") == 0) {
        int efd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK, 0);
        if (efd >= 0) {
            struct sockaddr_un esu;
            memset(&esu, 0, sizeof(esu));
            esu.sun_family = AF_UNIX;
            snprintf(esu.sun_path, sizeof(esu.sun_path), "%.*s",
                     (int)(sizeof(esu.sun_path) - 1), s->term_evt_sock_path);
            if (bind(efd, (struct sockaddr *)&esu, sizeof(esu)) == 0) {
                chmod(s->term_evt_sock_path, 0600);
                s->term_evt_fd = efd;
            } else {
                close(efd);
                s->term_evt_sock_path[0] = '\0';
            }
        }
    } else {
        s->term_evt_sock_path[0] = '\0';
    }

    unlink(s->broker_sock_path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (fd >= 0) {
        struct sockaddr_un su;
        memset(&su, 0, sizeof(su));
        su.sun_family = AF_UNIX;
        snprintf(su.sun_path, sizeof(su.sun_path), "%.*s",
                 (int)(sizeof(su.sun_path) - 1), s->broker_sock_path);
        if (bind(fd, (struct sockaddr *)&su, sizeof(su)) == 0 && listen(fd, 4) == 0) {
            chmod(s->broker_sock_path, 0660);
            s->broker_fd = fd;
            FILE *f = fopen(s->broker_info_path, "w");
            if (f) {
                const char *btype = (strcmp(s->app_norm, "browser") == 0)
                    ? (s->browser_is_falkon ? "falkon" : "chromium")
                    : "";
                fprintf(f, "app=%s\nraw_app=%s\ndisp=%s\nprofile=%s\nbrowser=%s\npid=%d\n",
                        s->app_norm, app_name ? app_name : "", s->disp_str, s->browser_profile,
                        btype, (int)getpid());
                fclose(f);
                chmod(s->broker_info_path, 0644);
            }
        } else {
            close(fd);
        }
    }
}

/* ============================================================================
 * Native Win32 Terminal Menu Bridge (portal98.exe <-> portal-term VTE engine)
 * ============================================================================ */
static int json_read_int_field(const char *buf, const char *key, int defval) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(buf, pat);
    if (!p) return defval;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ':') p++;
    if (*p == '-' || (*p >= '0' && *p <= '9')) {
        return (int)strtol(p, NULL, 10);
    }
    return defval;
}

static void json_read_str_field(const char *buf, const char *key, char *out, size_t out_sz) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(buf, pat);
    if (!p) return;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ':') p++;
    if (*p != '"') return;
    p++;
    size_t n = 0;
    while (*p && *p != '"' && n + 1 < out_sz) {
        if (*p == '\\' && p[1]) p++;
        out[n++] = *p++;
    }
    out[n] = '\0';
}

static void load_term_state_from_file(portal_term_state_t *ts) {
    memset(ts, 0, sizeof(*ts));
    ts->scheme            = 0u;
    ts->font_size         = 11u;
    ts->cursor_shape      = 2u; /* classic DOS/Win98 underline */
    ts->cursor_blink      = 1u;
    ts->show_scrollbar    = 1u;
    ts->use_custom_colors = 0u;
    ts->custom_fg         = 0x00C0C0C0u;
    ts->custom_bg         = 0x00000000u;
    snprintf(ts->font_name, sizeof(ts->font_name), "DejaVu Sans Mono");

    const char *home = getenv("WIN98_DATA_DIR");
    if (!home || !home[0]) home = getenv("HOME");
    if (!home || !home[0]) return;
    char path[512];
    snprintf(path, sizeof(path), "%s/.config/win98-portal/terminal.json", home);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char buf[4096];
    size_t nr = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[nr] = '\0';

    int v;
    v = json_read_int_field(buf, "scheme", ts->scheme);
    if (v < 0) v = 0;
    if (v > 6) v = 6;
    ts->scheme = (uint8_t)v;

    v = json_read_int_field(buf, "font_size", ts->font_size);
    if (v < 7) v = 7;
    if (v > 32) v = 32;
    ts->font_size = (uint8_t)v;

    v = json_read_int_field(buf, "cursor_shape", ts->cursor_shape);
    if (v < 0) v = 0;
    if (v > 2) v = 2;
    ts->cursor_shape = (uint8_t)v;

    ts->cursor_blink      = json_read_int_field(buf, "cursor_blink", ts->cursor_blink) ? 1u : 0u;
    ts->show_scrollbar    = json_read_int_field(buf, "show_scrollbar", ts->show_scrollbar) ? 1u : 0u;
    ts->use_custom_colors = json_read_int_field(buf, "use_custom_colors", ts->use_custom_colors) ? 1u : 0u;
    ts->custom_fg         = (uint32_t)json_read_int_field(buf, "custom_fg", (int)ts->custom_fg) & 0x00FFFFFFu;
    ts->custom_bg         = (uint32_t)json_read_int_field(buf, "custom_bg", (int)ts->custom_bg) & 0x00FFFFFFu;
    json_read_str_field(buf, "font_name", ts->font_name, sizeof(ts->font_name));
}

static void send_term_state_to_guest(session_t *s) {
    if (strcmp(s->app_norm, "term") != 0 && strcmp(s->app_norm, "portal-term") != 0) return;
    portal_term_state_t ts;
    load_term_state_from_file(&ts);
    wbuf_append_msg(&s->wb, PMSG_TERM_STATE, &ts, sizeof(ts));
}

static void send_term_ctrl_line(session_t *s, const char *line) {
    if (!s || !s->term_sock_path[0] || !line || !line[0]) return;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return;
    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = 500000;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    struct sockaddr_un su;
    memset(&su, 0, sizeof(su));
    su.sun_family = AF_UNIX;
    snprintf(su.sun_path, sizeof(su.sun_path), "%.*s",
             (int)(sizeof(su.sun_path) - 1), s->term_sock_path);
    if (connect(fd, (struct sockaddr *)&su, sizeof(su)) == 0) {
        size_t len = strlen(line);
        ssize_t nw = write(fd, line, len);
        if (nw > 0) {
            char ack[64];
            ssize_t nr = read(fd, ack, sizeof(ack));
            (void)nr;
        }
    }
    close(fd);
}

static void drain_term_events(session_t *s) {
    if (!s || s->term_evt_fd < 0) return;
    int queued = 0;
    int have_scroll = 0;
    portal_term_scroll_t latest_sc;
    memset(&latest_sc, 0, sizeof(latest_sc));
    for (int i = 0; i < 64; i++) {
        char buf[256];
        ssize_t n = recv(s->term_evt_fd, buf, sizeof(buf) - 1, MSG_DONTWAIT);
        if (n <= 0) break;
        buf[n] = '\0';
        int32_t mn = 0, mx = 0, pg = 1, cur = 0;
        int has_sel = 0, cx = 0, cy = 0;
        if (sscanf(buf, "SCROLL\t%d\t%d\t%d\t%d", &mn, &mx, &pg, &cur) == 4) {
            latest_sc.min_row   = mn;
            latest_sc.max_row   = mx;
            latest_sc.page_rows = (pg >= 1) ? pg : 1;
            latest_sc.cur_row   = cur;
            have_scroll = 1;
        } else if (sscanf(buf, "CTXMENU\t%d\t%d\t%d", &has_sel, &cx, &cy) == 3) {
            portal_term_ctxmenu_t cm;
            memset(&cm, 0, sizeof(cm));
            cm.has_selection = has_sel ? 1u : 0u;
            cm.has_xy        = 1u;
            cm.x             = (int16_t)cx;
            cm.y             = (int16_t)cy;
            wbuf_append_msg(&s->wb, PMSG_TERM_CTXMENU, &cm, sizeof(cm));
            queued = 1;
        } else if (sscanf(buf, "CTXMENU\t%d", &has_sel) == 1) {
            portal_term_ctxmenu_t cm;
            memset(&cm, 0, sizeof(cm));
            cm.has_selection = has_sel ? 1u : 0u;
            wbuf_append_msg(&s->wb, PMSG_TERM_CTXMENU, &cm, sizeof(cm));
            queued = 1;
        }
    }
    if (have_scroll) {
        wbuf_append_msg(&s->wb, PMSG_TERM_SCROLL, &latest_sc, sizeof(latest_sc));
        queued = 1;
    }
    if (queued) {
        s->tcp_bytes_sent += s->wb.len;
        wbuf_flush(&s->wb, s->sock);
    }
}

/* ============================================================================
 * Handle Incoming Guest Message (hdr->flags carries win_id: 1..15 in uniform_wins)
 * ============================================================================ */
static void dispatch_guest_msg(session_t *s, const portal_hdr_t *hdr, const uint8_t *payload) {
    uint16_t win_id = hdr->flags;
    portal_xwin_t *pw = find_xwin_by_id(s, win_id);

    switch (hdr->type) {
    case PMSG_RESIZE: {
        if (hdr->len < 4u) break;
        if (!pw) {
            fprintf(stderr, "[portal:%d] Ignoring RESIZE for unknown win_id=%u\n",
                    s->disp_num, (unsigned)win_id);
            break;
        }
        const portal_resize_t *rz = (const portal_resize_t *)payload;
        uint16_t nw = rz->width, nh = rz->height;
        uint32_t rz_serial = (hdr->len >= sizeof(portal_resize_t)) ? rz->serial : 0u;
        if (nw < 80) nw = 80;
        if (nh < 60) nh = 60;
        if (nw > PORTAL_MAX_W) nw = PORTAL_MAX_W;
        if (nh > PORTAL_MAX_H) nh = PORTAL_MAX_H;
        /* Never let a transient Win98 bordered-frame resize shrink OR oversize
         * a fullscreen 3D game or Steam streaming window! */
        if (pw->is_fullscreen && s->use_stage3 && s->screen_w > 0 && s->screen_h > 0 &&
            (nw != s->screen_w || nh != s->screen_h)) {
            break;
        }
        if (s->use_stage3) {
            wm_request_client_resize(s, pw, nw, nh, rz_serial);
        } else if (nw != pw->w || nh != pw->h) {
            pw->w = nw;
            pw->h = nh;
            if (pw->win_id == 0) {
                s->cur_w = nw;
                s->cur_h = nh;
            }
            session_setup_shm(s, nw, nh);
            wm_resize_all(s);
            fprintf(stderr, "[portal:%d] win=%u Resized to %ux%u\n",
                    s->disp_num, (unsigned)pw->win_id, nw, nh);
        }
        break;
    }

    case PMSG_WINDOW_RECT: {
        if (hdr->len < sizeof(portal_win_rect_t)) break;
        if (!s->use_stage3 || s->s3_fd < 0) break;
        if (!pw) break;
        const portal_win_rect_t *wr = (const portal_win_rect_t *)payload;
        /* Separate placement from client resize: PMSG_WINDOW_RECT NEVER triggers XResizeWindow! */
        if (!wr->visible) {
            pw->visible = 0;
            send_stage3_set_rect(s, pw);
            break;
        }
        int sw_lim = s->screen_w ? (int)s->screen_w : 1600;
        int sh_lim = s->screen_h ? (int)s->screen_h : 1200;
        int nx = (int)wr->x;
        int ny = (int)wr->y;
        if (pw->is_fullscreen && s->screen_w > 0 && s->screen_h > 0) {
            nx = 0;
            ny = 0;
            pw->w = s->screen_w;
            pw->h = s->screen_h;
        } else {
            /* Clamp wildly out-of-range coords (e.g. Win98 minimized -32000,-32000) */
            if (nx < -sw_lim) nx = -sw_lim;
            if (nx >  sw_lim) nx =  sw_lim;
            if (ny < -sh_lim) ny = -sh_lim;
            if (ny >  sh_lim) ny =  sh_lim;
        }
        int pos_changed = (nx != (int)pw->x || ny != (int)pw->y);
        pw->x       = (int16_t)nx;
        pw->y       = (int16_t)ny;
        pw->visible = 1u;
        if (pos_changed && !pw->override_redirect && !pw->is_popup && pw->xwin != None) {
            XMoveWindow(s->dpy, pw->xwin, pw->x, pw->y);
            XFlush(s->dpy);
        }
        send_stage3_set_rect(s, pw);
        break;
    }

    case PMSG_WORKAREA: {
        if (hdr->len < sizeof(portal_workarea_t)) break;
        const portal_workarea_t *wa = (const portal_workarea_t *)payload;
        if (wa->right > wa->left && wa->bottom > wa->top) {
            s->wa_left      = wa->left;
            s->wa_top       = wa->top;
            s->wa_right     = wa->right;
            s->wa_bottom    = wa->bottom;
            s->has_workarea = 1;
        }
        if (wa->screen_w >= 320 && wa->screen_h >= 240) {
            s->screen_w = wa->screen_w;
            s->screen_h = wa->screen_h;
        }
        wm_update_workarea(s);
        if (s->dpy) XFlush(s->dpy);
        fprintf(stderr, "[portal:%d] Workarea -> (%d,%d)-(%d,%d) screen=%ux%u\n",
                s->disp_num, (int)s->wa_left, (int)s->wa_top, (int)s->wa_right, (int)s->wa_bottom,
                (unsigned)s->screen_w, (unsigned)s->screen_h);
        break;
    }

    case PMSG_MOUSE_MOVE: {
        if (hdr->len < sizeof(portal_mouse_t)) break;
        if (!pw || now_ms() < s->ignore_guest_mouse_until_ms) break;
        const portal_mouse_t *m = (const portal_mouse_t *)payload;
        int rx = (s->use_stage3 ? (int)pw->x : 0) + (int)m->x;
        int ry = (s->use_stage3 ? (int)pw->y : 0) + (int)m->y;
        inject_abs_pointer(s, rx, ry);
        XFlush(s->dpy);
        /* Linux -> Win98 outgoing XDND drag detection (#25) */
        if (s->dnd_linux_owner != None && s->mouse_left_down && !s->dnd_out_requested &&
            (m->x <= 4 || m->y <= 4 || m->x >= (int)pw->w - 4 || m->y >= (int)pw->h - 4)) {
            s->dnd_out_requested = 1;
            Time ts = wm_server_time(s);
            XConvertSelection(s->dpy, s->atom_xdnd_selection, s->atom_text_uri_list,
                              s->atom_portal_dnd_prop, s->dnd_win, ts);
            XFlush(s->dpy);
        }
        break;
    }

    case PMSG_MOUSE_BTN: {
        if (hdr->len < sizeof(portal_mouse_t)) break;
        const portal_mouse_t *m = (const portal_mouse_t *)payload;
        int suppressed = (now_ms() < s->ignore_guest_mouse_until_ms);
        if (suppressed) {
            if (m->down) break;
            /* Never drop a button-UP release for an active XTest button! */
            if (m->button < 1u || m->button > 9u || !(s->xtest_btn_mask & (1u << m->button))) {
                break;
            }
        }
        if (!pw) {
            /* Stale subwindow: drop presses, but still release button-up so X11 never sticks! */
            if (!m->down) {
                if (m->button == 1) {
                    s->mouse_left_down = 0;
                    s->dnd_out_requested = 0;
                }
                if (m->button >= 1 && m->button <= 9) {
                    inject_x11_btn(s, m->button, 0);
                    XFlush(s->dpy);
                }
            }
            break;
        }
        if (m->button == 1) {
            s->mouse_left_down = m->down ? 1 : 0;
            if (!m->down) s->dnd_out_requested = 0;
        }
        if (!suppressed) {
            int rx = (s->use_stage3 ? (int)pw->x : 0) + (int)m->x;
            int ry = (s->use_stage3 ? (int)pw->y : 0) + (int)m->y;
            inject_abs_pointer(s, rx, ry);
        }
        if (m->button >= 1 && m->button <= 9) {
            inject_x11_btn(s, m->button, m->down ? 1 : 0);
        }
        XFlush(s->dpy);
        break;
    }

    case PMSG_KEY: {
        if (hdr->len < sizeof(portal_key_t)) break;
        const portal_key_t *k = (const portal_key_t *)payload;
        KeyCode kc = resolve_portal_keycode(s, k);
        if (kc >= 8) {
            inject_x11_key(s, kc, (k->flags & PKEY_DOWN) ? 1 : 0);
            XFlush(s->dpy);
        }
        break;
    }

    case PMSG_SYNC_KEYS: {
        if (hdr->len < sizeof(portal_sync_keys_t)) break;
        handle_sync_keys(s, (const portal_sync_keys_t *)payload);
        break;
    }

    case PMSG_FRAME_ACK: {
        if (hdr->len < sizeof(portal_ack_t)) break;
        const portal_ack_t *a = (const portal_ack_t *)payload;
        s->acked_seq = a->seq;
        break;
    }

    case PMSG_CLIP_UTF8_SET: {
        if (hdr->len > 0 && s->clip) {
            xwm_clip_set_utf8(s->clip, payload, hdr->len);
        }
        break;
    }

    case PMSG_CLIP_SET: {
        if (hdr->len > 0 && s->clip) {
            xwm_clip_set_cp1252(s->clip, payload, hdr->len);
        }
        break;
    }

    case PMSG_CLIP_IMG_SET: {
        if (hdr->len >= sizeof(portal_clip_img_t) && s->clip) {
            const portal_clip_img_t *ih = (const portal_clip_img_t *)payload;
            size_t bgr_len = (size_t)ih->width * (size_t)ih->height * 3u;
            if (ih->width > 0 && ih->height > 0 && ih->width <= 2048 && ih->height <= 2048 &&
                hdr->len >= sizeof(portal_clip_img_t) + bgr_len) {
                xwm_clip_set_image_bgr(s->clip, ih->width, ih->height,
                                       payload + sizeof(portal_clip_img_t), bgr_len);
            }
        }
        break;
    }

    case PMSG_CLIP_GET: {
        if (s->clip) {
            xwm_clip_request_from_linux(s->clip);
        }
        break;
    }

    case PMSG_FOCUS: {
        if (hdr->len < sizeof(portal_focus_t)) break;
        const portal_focus_t *f = (const portal_focus_t *)payload;
        wm_apply_focus(s, win_id, f->focused);
        break;
    }

    case PMSG_TERM_CMD: {
        if (hdr->len < sizeof(portal_term_cmd_t)) break;
        const portal_term_cmd_t *tc = (const portal_term_cmd_t *)payload;
        char cmd[128];
        cmd[0] = '\0';
        switch (tc->op) {
        case PTERM_COPY:        snprintf(cmd, sizeof(cmd), "COPY\n"); break;
        case PTERM_PASTE:       snprintf(cmd, sizeof(cmd), "PASTE\n"); break;
        case PTERM_CLEAR:       snprintf(cmd, sizeof(cmd), "CLEAR\n"); break;
        case PTERM_ZOOM_IN:     snprintf(cmd, sizeof(cmd), "ZOOM_IN\n"); break;
        case PTERM_ZOOM_OUT:    snprintf(cmd, sizeof(cmd), "ZOOM_OUT\n"); break;
        case PTERM_ZOOM_RESET:  snprintf(cmd, sizeof(cmd), "ZOOM_RESET\n"); break;
        case PTERM_SET_SCHEME:  snprintf(cmd, sizeof(cmd), "SET_SCHEME\t%u\n", (unsigned)tc->a); break;
        case PTERM_SET_FONT_SIZE:
            snprintf(cmd, sizeof(cmd), "SET_FONT_SIZE\t%u\n", (unsigned)tc->a);
            break;
        case PTERM_SET_FONT_NAME: {
            char safe[64];
            size_t j = 0;
            for (size_t i = 0; i < sizeof(tc->text) && tc->text[i] && j + 1 < sizeof(safe); i++) {
                unsigned char ch = (unsigned char)tc->text[i];
                if (ch >= 0x20u && ch <= 0x7Eu && ch != '\t') {
                    safe[j++] = (char)ch;
                }
            }
            safe[j] = '\0';
            if (safe[0]) snprintf(cmd, sizeof(cmd), "SET_FONT_NAME\t%s\n", safe);
            break;
        }
        case PTERM_SET_CUSTOM_FG:
            snprintf(cmd, sizeof(cmd), "SET_CUSTOM_FG\t%06x\n", (unsigned)(tc->color & 0x00FFFFFFu));
            break;
        case PTERM_SET_CUSTOM_BG:
            snprintf(cmd, sizeof(cmd), "SET_CUSTOM_BG\t%06x\n", (unsigned)(tc->color & 0x00FFFFFFu));
            break;
        case PTERM_SET_CURSOR:
            snprintf(cmd, sizeof(cmd), "SET_CURSOR\t%u\t%u\n", (unsigned)tc->a, (unsigned)(tc->b ? 1u : 0u));
            break;
        case PTERM_SET_SCROLLBAR:
            snprintf(cmd, sizeof(cmd), "SET_SCROLLBAR\t%u\n", (unsigned)(tc->a ? 1u : 0u));
            break;
        case PTERM_SET_SCROLL:
            snprintf(cmd, sizeof(cmd), "SET_SCROLL\t%d\n", (int)(int32_t)tc->color);
            break;
        default:
            break;
        }
        if (cmd[0]) send_term_ctrl_line(s, cmd);
        break;
    }

    case PMSG_CLOSE_REQ: {
        if (s->uniform_wins && win_id == 0) {
            int sent = 0;
            Time ts = wm_server_time(s);
            for (int i = 1; i < MAX_APP_WINS; i++) {
                if (s->wins[i].in_use && !s->wins[i].is_popup && s->wins[i].xwin != None) {
                    s->wins[i].close_req_pending = 1;
                    if (s->wins[i].proto_delete || win_supports_protocol(s, s->wins[i].xwin, s->atom_wm_delete)) {
                        wm_send_protocol_ts(s, s->wins[i].xwin, s->atom_wm_delete, ts);
                    } else {
                        XDestroyWindow(s->dpy, s->wins[i].xwin);
                    }
                    sent++;
                }
            }
            if (sent > 0) {
                XFlush(s->dpy);
            } else if (s->app_pid > 0) {
                kill(-s->app_pid, SIGTERM);
            }
            break;
        }
        if (!pw) {
            fprintf(stderr, "[portal:%d] Ignoring CLOSE_REQ for unknown win_id=%u\n",
                    s->disp_num, (unsigned)win_id);
            break;
        }
        pw->close_req_pending = 1;
        int force_close = (hdr->len >= 1u && payload && payload[0] != 0u);
        if (force_close) {
            uint16_t closed_id = pw->win_id;
            Window cxwin = pw->xwin;
            fprintf(stderr, "[portal:%d] win=%u Force-closing 0x%lx (guest second-click close)\n",
                    s->disp_num, (unsigned)closed_id, (unsigned long)cxwin);
            if (cxwin != None) {
                XDestroyWindow(s->dpy, cxwin);
                XFlush(s->dpy);
            }
            /* Compute transitive descendant bitmask BEFORE release_portal_xwin() clears parent_win_id */
            uint32_t kill_mask = (1u << closed_id);
            int changed;
            do {
                changed = 0;
                for (int i = 1; i < MAX_APP_WINS; i++) {
                    if (s->wins[i].in_use && !(kill_mask & (1u << i)) &&
                        s->wins[i].parent_win_id < MAX_APP_WINS &&
                        (kill_mask & (1u << s->wins[i].parent_win_id))) {
                        kill_mask |= (1u << i);
                        changed = 1;
                    }
                }
            } while (changed);
            for (int i = 1; i < MAX_APP_WINS; i++) {
                if (i != (int)closed_id && (kill_mask & (1u << i)) && s->wins[i].in_use) {
                    if (s->wins[i].xwin != None) XDestroyWindow(s->dpy, s->wins[i].xwin);
                    release_portal_xwin(s, &s->wins[i], 1);
                }
            }
            release_portal_xwin(s, pw, 0);
            XFlush(s->dpy);
            int remaining = 0;
            for (int i = 1; i < MAX_APP_WINS; i++) {
                if (s->wins[i].in_use && !s->wins[i].is_popup) remaining++;
            }
            if (remaining == 0 && s->app_pid > 0) {
                fprintf(stderr, "[portal:%d] No managed windows left after force-close, sending SIGTERM to pid=%d\n",
                        s->disp_num, (int)s->app_pid);
                kill(-s->app_pid, SIGTERM);
            }
            break;
        }
        if (pw->xwin != None && (pw->proto_delete || win_supports_protocol(s, pw->xwin, s->atom_wm_delete))) {
            Time ts = wm_server_time(s);
            wm_send_protocol_ts(s, pw->xwin, s->atom_wm_delete, ts);
            XFlush(s->dpy);
            fprintf(stderr, "[portal:%d] win=%u Sent graceful WM_DELETE_WINDOW to 0x%lx\n",
                    s->disp_num, (unsigned)pw->win_id, (unsigned long)pw->xwin);
        } else if (pw->win_id > 0 && pw->xwin != None) {
            XDestroyWindow(s->dpy, pw->xwin);
            XFlush(s->dpy);
        } else if (s->app_pid > 0) {
            fprintf(stderr, "[portal:%d] App lacks WM_DELETE_WINDOW, sending SIGTERM\n", s->disp_num);
            kill(-s->app_pid, SIGTERM);
        }
        break;
    }

    case PMSG_WIN_STATE: {
        if (hdr->len < sizeof(portal_win_state_t)) break;
        if (!pw) {
            fprintf(stderr, "[portal:%d] Ignoring WIN_STATE for unknown win_id=%u\n",
                    s->disp_num, (unsigned)win_id);
            break;
        }
        const portal_win_state_t *ws = (const portal_win_state_t *)payload;
        uint8_t is_max = (ws->flags & PWS_MAXIMIZED)  ? 1u : 0u;
        uint8_t is_min = (ws->flags & PWS_MINIMIZED)  ? 1u : 0u;
        uint8_t is_fs  = (ws->flags & PWS_FULLSCREEN) ? 1u : 0u;
        int max_changed = (is_max != pw->is_maximized);
        int min_changed = (is_min != pw->is_minimized);
        int fs_changed  = (is_fs  != pw->is_fullscreen);
        if (is_min) pw->min_req_pending = 0;
        pw->max_horz      = is_max;
        pw->max_vert      = is_max;
        pw->is_maximized  = is_max;
        pw->is_minimized  = is_min;
        pw->is_fullscreen = is_fs;
        if (pw->xwin != None) {
            int need_flush = 0;
            if (max_changed) {
                win_set_net_wm_state_atom(s, pw->xwin, s->atom_net_wm_state_max_horz, is_max);
                win_set_net_wm_state_atom(s, pw->xwin, s->atom_net_wm_state_max_vert, is_max);
                need_flush = 1;
            }
            if (min_changed) {
                pw->min_req_pending = 0;
                win_set_net_wm_state_atom(s, pw->xwin, s->atom_net_wm_state_hidden, is_min);
                wm_set_icccm_state(s, pw->xwin, is_min ? IconicState : NormalState);
                need_flush = 1;
            }
            if (fs_changed) {
                win_set_net_wm_state_atom(s, pw->xwin, s->atom_net_wm_state_fullscreen, is_fs);
                wm_set_frame_extents(s, pw);
                if (is_fs && s->use_stage3 && s->screen_w > 0 && s->screen_h > 0) {
                    pw->x = 0; pw->y = 0;
                    pw->w = s->screen_w; pw->h = s->screen_h;
                    XMoveResizeWindow(s->dpy, pw->xwin, 0, 0, pw->w, pw->h);
                    send_stage3_set_rect(s, pw);
                }
                need_flush = 1;
            }
            if (!is_min && !pw->mapped) {
                pw->mapped = 1;
                XMapWindow(s->dpy, pw->xwin);
                need_flush = 1;
            }
            if (need_flush) XFlush(s->dpy);
        }
        break;
    }

    case PMSG_DND_DROP: {
        if (!pw) {
            fprintf(stderr, "[portal:%d] Ignoring DND_DROP for unknown win_id=%u\n",
                    s->disp_num, (unsigned)win_id);
            break;
        }
        if (hdr->len >= sizeof(portal_dnd_drop_t)) {
            const portal_dnd_drop_t *dh = (const portal_dnd_drop_t *)payload;
            dnd_inject_drop_from_win98(s, pw, dh, (const char *)(payload + sizeof(*dh)),
                                       hdr->len - sizeof(*dh));
        }
        break;
    }

    case PMSG_WIN98_CURSOR_BITMAP: {
        if (hdr->len < sizeof(portal_cursor_t)) break;
        const portal_cursor_t *cur = (const portal_cursor_t *)payload;
        if (cur->shape >= STAGE3_WIN98_STD_CURSORS ||
            cur->w < 1u || cur->w > 64u ||
            cur->h < 1u || cur->h > 64u) {
            break;
        }
        size_t pix_sz = (size_t)cur->w * (size_t)cur->h * 4u;
        if (hdr->len < sizeof(portal_cursor_t) + pix_sz) break;
        if (s->use_stage3 && s->s3_fd >= 0) {
            int mfd = memfd_create("win98-cur", MFD_CLOEXEC);
            if (mfd >= 0) {
                const uint8_t *p = payload + sizeof(portal_cursor_t);
                size_t rem = pix_sz;
                int ok = 1;
                while (rem > 0) {
                    ssize_t wn = write(mfd, p, rem);
                    if (wn < 0) {
                        if (errno == EINTR) continue;
                        ok = 0;
                        break;
                    }
                    if (wn == 0) {
                        ok = 0;
                        break;
                    }
                    p += (size_t)wn;
                    rem -= (size_t)wn;
                }
                if (ok) {
                    lseek(mfd, 0, SEEK_SET);
                    stage3_ctrl_msg_t cm;
                    memset(&cm, 0, sizeof(cm));
                    cm.magic = STAGE3_CTRL_MAGIC;
                    cm.cmd   = S3CMD_SET_WIN98_CURSOR;
                    cm.slot  = (uint16_t)cur->shape;
                    cm.x     = (cur->hot_x < cur->w) ? (int16_t)cur->hot_x : 0;
                    cm.y     = (cur->hot_y < cur->h) ? (int16_t)cur->hot_y : 0;
                    cm.w     = (uint16_t)cur->w;
                    cm.h     = (uint16_t)cur->h;
                    stage3_ctrl_reply_t rep;
                    memset(&rep, 0, sizeof(rep));
                    if (stage3_call_sync(s, &cm, mfd, &rep) != 0 || !rep.ok) {
                        fprintf(stderr, "[portal:%d] WARN: S3CMD_SET_WIN98_CURSOR shape=%u (%ux%u) failed\n",
                                s->disp_num, (unsigned)cur->shape, (unsigned)cur->w, (unsigned)cur->h);
                    }
                }
                close(mfd);
            }
        }
        break;
    }

    default:
        break;
    }
}

/* Non-blocking TCP rbuf drainer: drains ALL complete portal_hdr_t+payload messages per poll() wakeup */
static int rbuf_drain_and_dispatch(session_t *s) {
    rbuf_t *rb = &s->rb;
    const size_t max_cap = sizeof(portal_hdr_t) + PORTAL_MAX_MSG_LEN + 4096u;
    for (int iter = 0; iter < 256; iter++) {
        if (rb->head > 0 && (rb->head == rb->len || rb->head >= 65536u || (rb->cap - rb->len) < 16384u)) {
            rbuf_compact(rb);
        }

        size_t need = rb->len + 65536u;
        if (rb->len - rb->head >= sizeof(portal_hdr_t)) {
            portal_hdr_t peek;
            memcpy(&peek, rb->data + rb->head, sizeof(peek));
            if (peek.magic != PORTAL_MAGIC || peek.len > PORTAL_MAX_MSG_LEN) {
                return -1;
            }
            if (rb->head > 0 && rb->head + sizeof(portal_hdr_t) + (size_t)peek.len > max_cap) {
                rbuf_compact(rb);
            }
            size_t msg_end = rb->head + sizeof(portal_hdr_t) + (size_t)peek.len;
            need = rb->len + 65536u;
            if (msg_end > need) need = msg_end;
        }
        if (need > max_cap) need = max_cap;
        if (rbuf_reserve(rb, need) != 0) return -1;

        size_t avail = rb->cap - rb->len;
        if (avail == 0) {
            rbuf_compact(rb);
            avail = rb->cap - rb->len;
            if (avail == 0) return -1;
        }
        ssize_t n = recv(s->sock, rb->data + rb->len, avail, 0);
        if (n > 0) {
            rb->len += (size_t)n;
        } else if (n == 0) {
            return -1;
        } else {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                /* Process any buffered messages below, then return to main poll loop */
                n = 0;
            } else {
                return -1;
            }
        }

        while (rb->len - rb->head >= sizeof(portal_hdr_t)) {
            portal_hdr_t hdr;
            memcpy(&hdr, rb->data + rb->head, sizeof(hdr));
            if (hdr.magic != PORTAL_MAGIC || hdr.len > PORTAL_MAX_MSG_LEN) {
                return -1;
            }
            size_t total = sizeof(portal_hdr_t) + (size_t)hdr.len;
            if (rb->len - rb->head < total) {
                break;
            }
            const uint8_t *payload = rb->data + rb->head + sizeof(portal_hdr_t);
            dispatch_guest_msg(s, &hdr, payload);
            rb->head += total;
        }

        if (rb->head == rb->len) {
            rb->head = 0;
            rb->len  = 0;
            if (rb->cap > 262144u) {
                uint8_t *shrunk = (uint8_t *)realloc(rb->data, 65536u);
                if (shrunk) {
                    rb->data = shrunk;
                    rb->cap  = 65536u;
                }
            }
        }

        if (n == 0) break; /* EAGAIN/EWOULDBLOCK reached */
    }
    return 0;
}

/* ============================================================================
 * Per-Client Session Main Loop (Runs in Child Process)
 * ============================================================================ */
static void run_session(int client_fd, int slot) {
    session_t s;
    memset(&s, 0, sizeof(s));
    s.sock = client_fd;
    s.disp_num = BASE_DISPLAY + slot;
    s.slot_idx = slot;
    s.s3_fd = -1;
    s.s3_client_id = -1;
    s.broker_fd = -1;
    s.term_evt_fd = -1;
    s.shm_info.shmid = -1;
    for (int i = 0; i < MAX_APP_WINS; i++) s.wins[i].s3_slot = -1;
    for (int i = 0; i < MAX_TRACKED_WINS; i++) s.tracked[i].win_id = -1;
    snprintf(s.disp_str, sizeof(s.disp_str), ":%d", s.disp_num);

    int one = 1;
    setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    /* Bound initial header read with 5s SO_RCVTIMEO so stalled TCP clients never pin a slot */
    {
        struct timeval tv = { .tv_sec = 5, .tv_usec = 0 };
        setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }

    /* Read initial PMSG_HELLO (or one-shot PMSG_OPEN_URI from Win98 portal_open.exe!) */
    portal_hdr_t hdr;
    portal_hello_t hello;
    memset(&hello, 0, sizeof(hello));
    if (recv_all(client_fd, &hdr, sizeof(hdr)) != 0 || hdr.magic != PORTAL_MAGIC) {
        fprintf(stderr, "[portal:%d] Invalid initial header, closing.\n", s.disp_num);
        close(client_fd);
        return;
    }
    if (hdr.type == PMSG_OPEN_URI && hdr.len > 0 && hdr.len <= 2048) {
        char uri_buf[2052];
        if (recv_all(client_fd, uri_buf, hdr.len) == 0) {
            uri_buf[hdr.len] = '\0';
            /* Convert Win98 CP1252 bytes -> UTF-8 & reject CR/LF control chars */
            size_t ulen = 0;
            char *utf8_uri = cp1252_crlf_to_utf8_lf((const uint8_t *)uri_buf, strlen(uri_buf), &ulen);
            const char *clean_uri = utf8_uri ? utf8_uri : uri_buf;
            int valid = 1;
            for (const char *q = clean_uri; *q; q++) {
                if (*q == '\r' || *q == '\n') { valid = 0; break; }
            }
            if (valid && strncmp(clean_uri, "@app:", 5) == 0) {
                const char *sl = clean_uri + 5;
                size_t sn = 0;
                while (sl[sn] && sl[sn] != '\t') {
                    char c = sl[sn];
                    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                          (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.')) {
                        valid = 0;
                        break;
                    }
                    if (++sn > 48u) { valid = 0; break; }
                }
                if (sn == 0 || sl[0] == '.' || sl[sn - 1] == '.') valid = 0;
            }
            if (valid) {
                fprintf(stderr, "[portal] Win98 PMSG_OPEN_URI -> '%s'\n", clean_uri);
                pid_t opid = fork();
                if (opid == 0) {
                    setsid();
                    close_inherited_fds();
                    int dn = open("/dev/null", O_RDWR);
                    if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); close(dn); }
                    execl("/usr/local/bin/portal-open", "portal-open", "--from-win98", "--", clean_uri, (char *)NULL);
                    _exit(127);
                }
                const char *ok = "OK\n";
                (void)send(client_fd, ok, 3, MSG_NOSIGNAL);
            } else {
                const char *err = "ERR\n";
                (void)send(client_fd, err, 4, MSG_NOSIGNAL);
            }
            free(utf8_uri);
        }
        close(client_fd);
        return;
    }
    if (slot < 0) {
        fprintf(stderr, "[portal-hostd] All %d display slots busy!\n", MAX_SLOTS);
        close(client_fd);
        return;
    }
    /* Clear handshake timeout for interactive session */
    {
        struct timeval tv = { .tv_sec = 0, .tv_usec = 0 };
        setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }
    if (hdr.type != PMSG_HELLO || hdr.len < sizeof(hello)) {
        fprintf(stderr, "[portal:%d] Invalid HELLO, closing.\n", s.disp_num);
        close(client_fd);
        return;
    }
    if (recv_all(client_fd, &hello, sizeof(hello)) != 0) {
        close(client_fd);
        return;
    }
    if (hdr.len > sizeof(hello)) {
        uint8_t sink[256];
        size_t extra = hdr.len - sizeof(hello);
        while (extra > 0) {
            size_t chunk = extra > sizeof(sink) ? sizeof(sink) : extra;
            if (recv_all(client_fd, sink, chunk) != 0) break;
            extra -= chunk;
        }
    }
    hello.app[sizeof(hello.app) - 1] = '\0';
    hello.url[sizeof(hello.url) - 1] = '\0';

    s.cur_w = (hello.width  >= 160 && hello.width  <= PORTAL_MAX_W) ? hello.width  : 880;
    s.cur_h = (hello.height >= 120 && hello.height <= PORTAL_MAX_H) ? hello.height : 640;

    /* Negotiate Stage-3 Rootless GPU DMA-BUF -> fallback Stage-2 IVSHMEM -> Stage-1 TCP */
    portal_welcome_t wel;
    memset(&wel, 0, sizeof(wel));
    wel.version = PORTAL_VERSION;
    int s3_wl_child_fd = -1;

    if ((hello.flags & PFLAG_STAGE3_CAP) && slot >= 0 && slot < (int)STAGE3_MAX_CLIENTS) {
        int s3fd = stage3_connect();
        if (s3fd >= 0) {
            int sv[2];
            if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0) {
                s.s3_fd = s3fd;
                stage3_ctrl_msg_t cm;
                memset(&cm, 0, sizeof(cm));
                cm.magic = STAGE3_CTRL_MAGIC;
                cm.cmd   = S3CMD_ATTACH_CLIENT;
                stage3_ctrl_reply_t rep;
                memset(&rep, 0, sizeof(rep));
                if (stage3_call_sync(&s, &cm, sv[0], &rep) == 0 && rep.ok) {
                    close(sv[0]);
                    s3_wl_child_fd = sv[1];
                    s.s3_client_id = (int)rep.slot;
                    s.use_stage3   = 1;
                    wel.flags      = PFLAG_STAGE3_ACTIVE;
                    if (hello.flags & PFLAG_UNIFORM_WINS) {
                        s.uniform_wins = 1;
                        wel.flags     |= PFLAG_UNIFORM_WINS;
                    }
                    wel.shm_slot   = 0xFFFFu; /* Dynamic rootless slot via PMSG_SUBWIN_OPEN / SLOT_UPDATE */
                    wel.pix_offset = 0;
                } else {
                    close(sv[0]);
                    close(sv[1]);
                    close(s3fd);
                    s.s3_fd = -1;
                }
            } else {
                close(s3fd);
            }
        }
    }

    if (!s.use_stage3 && g_ivshm != NULL && (hello.flags & PFLAG_SHM_CAP) && slot >= 0 && slot < (int)PORTAL_SHM_SLOTS) {
        uint32_t slot_off = PORTAL_SHM_SLOT_OFFSET + (uint32_t)slot * PORTAL_SHM_SLOT_STRIDE;
        uint32_t pix_off  = slot_off + PORTAL_SHM_PIX_OFFSET;
        s.use_shm      = 1;
        s.shm_slot_idx = (uint32_t)slot;
        s.shm_slot     = (portal_shm_slot_t *)(g_ivshm + slot_off);
        s.shm_pixels   = (uint32_t *)(g_ivshm + pix_off);
        memset((void *)s.shm_slot, 0, sizeof(*s.shm_slot));
        s.shm_slot->active = 1;
        s.shm_slot->width  = s.cur_w;
        s.shm_slot->height = s.cur_h;
        s.shm_slot->stride = (uint32_t)s.cur_w * 4u;
        __sync_synchronize();

        wel.flags      = PFLAG_SHM_ACTIVE;
        wel.shm_slot   = (uint32_t)slot;
        wel.shm_offset = slot_off;
        wel.pix_offset = pix_off;
    }

    /* Keep wins[0] strictly unused in uniform_wins mode; initialize only for legacy fallback! */
    if (!s.uniform_wins) {
        s.wins[0].in_use          = 1;
        s.wins[0].win_id          = 0;
        s.wins[0].x               = 40;
        s.wins[0].y               = 24;
        s.wins[0].w               = s.cur_w;
        s.wins[0].h               = s.cur_h;
        s.wins[0].visible         = 1;
        s.wins[0].focused         = 1;
        s.wins[0].wm_hints_input  = 1;
        s.wins[0].opened_on_guest = s.use_stage3 ? 0 : 1;
    }

    wbuf_append_msg(&s.wb, PMSG_WELCOME, &wel, sizeof(wel));
    s.tcp_bytes_sent += s.wb.len;
    if (wbuf_flush(&s.wb, s.sock) != 0) {
        if (s3_wl_child_fd >= 0) close(s3_wl_child_fd);
        if (s.s3_fd >= 0) close(s.s3_fd);
        close(client_fd);
        return;
    }

    /* Switch guest TCP socket to non-blocking mode for multi-message rbuf draining */
    {
        int sfl = fcntl(s.sock, F_GETFL, 0);
        if (sfl >= 0) fcntl(s.sock, F_SETFL, sfl | O_NONBLOCK);
    }

    fprintf(stderr, "[portal:%d] Session start: app='%s' url='%s' size=%ux%u mode=%s%s (slot=%d client_id=%d)\n",
            s.disp_num, hello.app, hello.url, s.cur_w, s.cur_h,
            s.use_stage3 ? "STAGE3-ROOTLESS-GPU"
                         : (s.use_shm ? "STAGE2-ZEROCOPY-SHM" : "STAGE1-TCP-RLE"),
            s.uniform_wins ? "+UNIFORM_WINS" : "",
            slot, s.s3_client_id);

    if (s.use_stage3) {
        s.xvfb_pid = start_xwayland_rootless(s.disp_str, s3_wl_child_fd);
        close(s3_wl_child_fd);
        s3_wl_child_fd = -1;
    } else {
        s.xvfb_pid = start_xvfb(s.disp_str);
    }
    if (s.xvfb_pid <= 0) {
        fprintf(stderr, "[portal:%d] Failed to start %s\n", s.disp_num,
                s.use_stage3 ? "Xwayland" : "Xvfb");
        if (s.s3_fd >= 0) close(s.s3_fd);
        close(client_fd);
        return;
    }

    /* Wait for X server socket to become ready */
    for (int i = 0; i < 60; i++) {
        s.dpy = XOpenDisplay(s.disp_str);
        if (s.dpy) break;
        usleep(50000);
    }
    if (!s.dpy) {
        fprintf(stderr, "[portal:%d] Could not open display %s\n", s.disp_num, s.disp_str);
        kill(s.xvfb_pid, SIGTERM);
        waitpid(s.xvfb_pid, NULL, 0);
        close(client_fd);
        return;
    }

    XSetErrorHandler(x_err_ignore);
    int scr = DefaultScreen(s.dpy);
    s.root = RootWindow(s.dpy, scr);
    s.screen_w = (uint16_t)DisplayWidth(s.dpy, scr);
    s.screen_h = (uint16_t)DisplayHeight(s.dpy, scr);
    wm_init_ewmh(&s);

    /* Initialize native X11 ICCCM CLIPBOARD state machine before redirecting root */
    {
        xwm_clip_callbacks_t clip_cbs;
        clip_cbs.on_text_utf8 = on_clip_text_utf8;
        clip_cbs.on_image_bgr = on_clip_image_bgr;
        s.clip = xwm_clip_create(s.dpy, s.root, &clip_cbs, &s);
    }

    /* Act as frameless EWMH window manager on our private display */
    XSelectInput(s.dpy, s.root, SubstructureRedirectMask | SubstructureNotifyMask | StructureNotifyMask);
    XSync(s.dpy, False);

    /* Set normal arrow root cursor (no X11 'X' flash!) */
    if (!s.use_stage3) {
        XSetWindowBackground(s.dpy, s.root, 0x20242A);
        XClearWindow(s.dpy, s.root);
    }
    Cursor root_cur = XCreateFontCursor(s.dpy, XC_left_ptr);
    if (root_cur) XDefineCursor(s.dpy, s.root, root_cur);
    XFlush(s.dpy);

    if (!s.use_stage3) {
        if (session_setup_shm(&s, s.cur_w, s.cur_h) != 0) {
            fprintf(stderr, "[portal:%d] XShm setup failed!\n", s.disp_num);
            goto cleanup;
        }
    }

    /* Launch requested Linux application (full HW GPU accel in Stage-3!) */
    setup_session_broker(&s, hello.app);
    send_term_state_to_guest(&s);
    s.app_pid = launch_linux_app(&s, hello.app, hello.url);
    fprintf(stderr, "[portal:%d] Launched app pid=%d on %s (hw_gpu=%d screen=%ux%u evdev=%d xshape=%d xsync=%d)\n",
            s.disp_num, (int)s.app_pid, s.disp_str, s.use_stage3,
            (unsigned)s.screen_w, (unsigned)s.screen_h, s.evdev_keymap_ok,
            s.xshape_avail, s.xsync_avail);

    int xfd = ConnectionNumber(s.dpy);
    uint64_t last_cap = 0;

    while (!g_stop) {
        wm_pump_events(&s);

        uint64_t t = now_ms();
        if (s.clip) {
            xwm_clip_tick(s.clip, t);
        }
        wm_tick_configure_barriers(&s, t);

        if (!s.use_stage3) {
            uint32_t max_in_flight = s.use_shm ? 1u : (uint32_t)MAX_IN_FLIGHT;
            uint64_t cap_interval  = s.use_shm ? 16ULL : 20ULL;
            if ((s.frame_seq - s.acked_seq) < max_in_flight && (t - last_cap) >= cap_interval) {
                int rc = capture_and_send_frame(&s);
                if (rc < 0) break;
                last_cap = t;
            }
        }

        if (s.app_pid > 0) {
            int st = 0;
            pid_t wp;
            int app_exited = 0;
            /* Reap ALL exited children (including broker OPEN_URL helpers) so zero zombies leak */
            while ((wp = waitpid(-1, &st, WNOHANG)) > 0) {
                if (wp == s.app_pid) {
                    fprintf(stderr, "[portal:%d] App exited (status=%d), sending PMSG_APP_EXIT.\n", s.disp_num, st);
                    wbuf_append_msg(&s.wb, PMSG_APP_EXIT, NULL, 0);
                    wbuf_flush(&s.wb, s.sock);
                    s.app_pid = -1;
                    app_exited = 1;
                }
            }
            if (app_exited) break;
        }

        if (s.dnd_drop_state == 1 && (t - s.dnd_drop_ts_ms) >= 180 && s.dnd_drop_target != None) {
            /* Some X11 targets don't emit XdndStatus before drop; send XdndDrop fallback with real timestamp */
            Time ts = wm_server_time(&s);
            XEvent de;
            memset(&de, 0, sizeof(de));
            de.xclient.type         = ClientMessage;
            de.xclient.window       = s.dnd_drop_target;
            de.xclient.message_type = s.atom_xdnd_drop;
            de.xclient.format       = 32;
            de.xclient.data.l[0]    = (long)s.dnd_win;
            de.xclient.data.l[2]    = (long)ts;
            XSendEvent(s.dpy, s.dnd_drop_target, False, NoEventMask, &de);
            XFlush(s.dpy);
            s.dnd_drop_state = 2;
            s.dnd_drop_ts_ms = t;
        } else if (s.dnd_drop_state == 2 && (t - s.dnd_drop_ts_ms) >= 3000) {
            s.dnd_drop_state  = 0;
            s.dnd_drop_target = None;
        }

        if (XPending(s.dpy) > 0) continue;

        struct pollfd pfds[5];
        int npfds = 2;
        int s3_pfd_idx = -1, brk_pfd_idx = -1, tevt_pfd_idx = -1;
        pfds[0].fd = s.sock; pfds[0].events = POLLIN;
        pfds[1].fd = xfd;    pfds[1].events = POLLIN;
        if (s.use_stage3 && s.s3_fd >= 0) {
            s3_pfd_idx = npfds;
            pfds[npfds].fd = s.s3_fd; pfds[npfds].events = POLLIN;
            npfds++;
        }
        if (s.broker_fd >= 0) {
            brk_pfd_idx = npfds;
            pfds[npfds].fd = s.broker_fd; pfds[npfds].events = POLLIN;
            npfds++;
        }
        if (s.term_evt_fd >= 0) {
            tevt_pfd_idx = npfds;
            pfds[npfds].fd = s.term_evt_fd; pfds[npfds].events = POLLIN;
            npfds++;
        }
        int wait_ms = s.use_stage3 ? (wm_any_configure_in_flight(&s) ? 16 : 50) : 16;
        if (!s.use_stage3 && s.use_shm) {
            uint32_t max_in_flight = 1u;
            uint64_t cap_interval  = 16ULL;
            uint64_t now2 = now_ms();
            uint64_t elapsed = (now2 >= last_cap) ? (now2 - last_cap) : 0;
            if ((s.frame_seq - s.acked_seq) < max_in_flight) {
                wait_ms = (elapsed >= cap_interval) ? 1 : (int)(cap_interval - elapsed);
            } else {
                wait_ms = 8;
            }
        }
        int pr = poll(pfds, (nfds_t)npfds, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) break;
        if (pfds[0].revents & POLLIN) {
            if (rbuf_drain_and_dispatch(&s) != 0) break;
        }
        if (s3_pfd_idx >= 0) {
            short rev = pfds[s3_pfd_idx].revents;
            if (rev & POLLIN) {
                for (int burst = 0; burst < 64; burst++) {
                    uint8_t evbuf[256];
                    ssize_t en = recv(s.s3_fd, evbuf, sizeof(evbuf), MSG_DONTWAIT);
                    if (en == 0) {
                        close(s.s3_fd);
                        s.s3_fd = -1;
                        break;
                    }
                    if (en < 0) {
                        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
                        close(s.s3_fd);
                        s.s3_fd = -1;
                        break;
                    }
                    if (en == (ssize_t)sizeof(stage3_ctrl_msg_t)) {
                        const stage3_ctrl_msg_t *ev = (const stage3_ctrl_msg_t *)evbuf;
                        if (ev->magic == STAGE3_CTRL_MAGIC) {
                            handle_stage3_event(&s, ev);
                        }
                    }
                }
            }
            if (s.s3_fd >= 0 && (rev & (POLLERR | POLLHUP | POLLNVAL))) {
                close(s.s3_fd);
                s.s3_fd = -1;
            }
        }
        if (brk_pfd_idx >= 0 && (pfds[brk_pfd_idx].revents & POLLIN)) {
            int bcfd = accept(s.broker_fd, NULL, NULL);
            if (bcfd >= 0) {
                handle_broker_client(&s, bcfd);
                close(bcfd);
            }
        }
        if (tevt_pfd_idx >= 0 && (pfds[tevt_pfd_idx].revents & POLLIN)) {
            drain_term_events(&s);
        }
    }

cleanup:
    fprintf(stderr, "[portal:%d] Session ended (frames=%u, tcp_bytes=%llu), cleaning up.\n",
            s.disp_num, s.frame_seq, (unsigned long long)s.tcp_bytes_sent);
    for (int i = 0; i < MAX_APP_WINS; i++) {
        wm_destroy_sync_alarm(&s, &s.wins[i]);
    }
    if (s.clip) {
        xwm_clip_destroy(s.clip);
        s.clip = NULL;
    }
    if (s.s3_fd >= 0) {
        if (s.s3_client_id >= 0) {
            stage3_ctrl_msg_t cm;
            memset(&cm, 0, sizeof(cm));
            cm.magic = STAGE3_CTRL_MAGIC;
            cm.cmd   = S3CMD_DETACH_CLIENT;
            cm.slot  = (uint16_t)s.s3_client_id;
            stage3_send(s.s3_fd, &cm, -1);
        }
        close(s.s3_fd);
        s.s3_fd = -1;
    }
    if (s.shm_slot) {
        s.shm_slot->active = 0;
        __sync_synchronize();
    }
    if (s.broker_fd >= 0) {
        close(s.broker_fd);
        s.broker_fd = -1;
    }
    if (s.term_evt_fd >= 0) {
        close(s.term_evt_fd);
        s.term_evt_fd = -1;
    }
    if (s.broker_sock_path[0]) unlink(s.broker_sock_path);
    if (s.broker_info_path[0]) unlink(s.broker_info_path);
    if (s.term_sock_path[0]) unlink(s.term_sock_path);
    if (s.term_evt_sock_path[0]) unlink(s.term_evt_sock_path);
    free(s.dnd_uri_list);
    session_destroy_shm(&s);
    free(s.prev_fb);
    free(s.wb.data);
    free(s.rb.data);
    if (s.dpy) XCloseDisplay(s.dpy);
    if (s.app_pid > 0) {
        kill(-s.app_pid, SIGTERM);
        usleep(100000);
        kill(-s.app_pid, SIGKILL);
        waitpid(s.app_pid, NULL, 0);
    }
    if (s.xvfb_pid > 0) {
        kill(s.xvfb_pid, SIGTERM);
        waitpid(s.xvfb_pid, NULL, 0);
    }
    close(client_fd);
}

/* ============================================================================
 * Main Listener (Strictly 127.0.0.1:9898)
 * ============================================================================ */
int main(int argc, char **argv) {
    int port = PORTAL_DEFAULT_PORT;
    if (argc >= 2) port = atoi(argv[1]);

    signal(SIGINT,  on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    init_portal_ivshm();

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) { perror("socket"); return 1; }

    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); /* 127.0.0.1 ONLY! */

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind 127.0.0.1");
        close(srv);
        return 1;
    }
    if (listen(srv, 16) < 0) {
        perror("listen");
        close(srv);
        return 1;
    }

    fprintf(stderr, "[portal-hostd] Listening on 127.0.0.1:%d (Win98 QEMU user-net: 10.0.2.2:%d)\n",
            port, port);

    pid_t slot_pids[MAX_SLOTS];
    memset(slot_pids, 0, sizeof(slot_pids));

    while (!g_stop) {
        /* Reap ALL finished children (both display slots and slot-less PMSG_OPEN_URI helpers) */
        pid_t wp;
        while ((wp = waitpid(-1, NULL, WNOHANG)) > 0) {
            for (int i = 0; i < MAX_SLOTS; i++) {
                if (slot_pids[i] == wp) {
                    slot_pids[i] = 0;
                    break;
                }
            }
        }

        struct pollfd pfd = { .fd = srv, .events = POLLIN };
        int pr = poll(&pfd, 1, 250);
        if (pr <= 0) continue;

        int cfd = accept(srv, NULL, NULL);
        if (cfd < 0) continue;

        /* Find free display slot (-1 still allows one-shot PMSG_OPEN_URI without starvation!) */
        int slot = -1;
        for (int i = 0; i < MAX_SLOTS; i++) {
            if (slot_pids[i] == 0) { slot = i; break; }
        }

        pid_t child = fork();
        if (child == 0) {
            close(srv);
            run_session(cfd, slot);
            _exit(0);
        } else if (child > 0) {
            if (slot >= 0) slot_pids[slot] = child;
            close(cfd);
        } else {
            close(cfd);
        }
    }

    fprintf(stderr, "[portal-hostd] Shutting down...\n");
    for (int i = 0; i < MAX_SLOTS; i++) {
        if (slot_pids[i] > 0) {
            kill(slot_pids[i], SIGTERM);
            waitpid(slot_pids[i], NULL, 0);
        }
    }
    close(srv);
    return 0;
}
