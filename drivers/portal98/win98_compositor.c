/*
 * win98_compositor.c - Stage-3 True GPU-to-GPU Zero-Copy Chroma-Key Compositor
 *
 * Multi-Threaded Zero-Stall Architecture:
 *   - Main Thread (GLib Event Loop — NEVER blocks on VSync!):
 *       * Handles QEMU `-display dbus,gl=on` Listener (`ScanoutDMABUF`, `ScanoutDMABUF2`,
 *         `UpdateDMABUF`, `Scanout`, `Update`) and replies in < 50 us so QEMU's
 *         `graphic_hw_gl_block()` NEVER stalls Win98 2D GDI or VirGL 3D (e.g. Touhou 7)!
 *       * Forwards X11 keyboard (evdev -> QEMU XT scancode) and mouse events to QEMU
 *         with zero VSync jitter.
 *       * Hosts embedded headless Wayland server (`wl_compositor`, `wl_shm`, `wl_output`,
 *         `xdg_wm_base`, `zwp_linux_dmabuf_v1` v4) accepting up to 4 hardware-accelerated
 *         Xwayland Glamor clients via SCM_RIGHTS from portal-hostd.
 *       * Defers `wl_buffer.release` until AFTER the Render Thread has swapped away from
 *         the old buffer -> eliminates DMA-BUF overwrite flicker completely!
 *       * Avoids redundant GPU redraws on empty Wayland frame-callback probes -> near-0%
 *         compositor CPU when Linux apps are idle.
 *   - Dedicated Render Thread (Exclusive EGL/GLES3 context owner):
 *       * Imports Win98SE & Stage-3 Linux app DMA-BUFs directly into EGL/GLES3 textures.
 *       * Composites Win98SE + up to 4 overlapping Stage-3 Linux Portal windows in a
 *         single GLES 3.0 chroma-key shader (GL_LINEAR smooth Win98 scaling + exact
 *         texelFetch() chroma-key masking + key-excluded edge bilinear).
 *       * Presents directly at physical monitor VSync (`eglSwapInterval(1)`) without
 *         timer beating, then wakes the Main Thread via eventfd to release retired
 *         buffers and fire Wayland frame callbacks locked to monitor VSync.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <pthread.h>
#include <dlfcn.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/eventfd.h>

#include <glib.h>
#include <glib-unix.h>
#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <gio/gunixsocketaddress.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/XF86keysym.h>
#include <X11/cursorfont.h>
#include <X11/extensions/Xrender.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/XInput2.h>
#include <X11/XKBlib.h>
#include <X11/keysym.h>
#include <linux/input-event-codes.h>
#include <math.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <drm_fourcc.h>
#include <xf86drm.h>

#include <wayland-server.h>
#include "xdg-shell-server-protocol.h"
#include "linux-dmabuf-unstable-v1-server-protocol.h"
#include "xwayland-shell-v1-server-protocol.h"
#include "linux-drm-syncobj-v1-server-protocol.h"
#include "viewporter-server-protocol.h"
#include "tearing-control-v1-server-protocol.h"
#include "xdg-output-unstable-v1-server-protocol.h"
#include "relative-pointer-unstable-v1-server-protocol.h"
#include "pointer-constraints-unstable-v1-server-protocol.h"

#include "stage3_ipc.h"
#include "viotime_host.h"
#include "wl_syncobj_merger.h"
#include "wl_seat_cursor_cache.h"

_Static_assert(sizeof(stage3_shm_slot_t) == 256u, "slot size");
_Static_assert(sizeof(stage3_shm_page_t) == 3136u, "page size");

#ifndef DRM_FORMAT_ARGB8888
#define DRM_FORMAT_ARGB8888 0x34325241u
#endif
#ifndef DRM_FORMAT_ABGR8888
#define DRM_FORMAT_ABGR8888 0x34324241u
#endif
#ifndef DRM_FORMAT_ARGB2101010
#define DRM_FORMAT_ARGB2101010 0x30335241u
#endif
#ifndef DRM_FORMAT_ABGR2101010
#define DRM_FORMAT_ABGR2101010 0x30334241u
#endif

static bool buf_has_alpha(uint32_t fourcc) {
    switch (fourcc) {
    case DRM_FORMAT_ARGB8888:
    case DRM_FORMAT_ABGR8888:
    case DRM_FORMAT_ARGB2101010:
    case DRM_FORMAT_ABGR2101010:
        return true;
    default:
        return false;
    }
}

#ifndef DRM_FORMAT_MOD_INVALID
#define DRM_FORMAT_MOD_INVALID ((1ULL << 56) - 1ULL)
#endif
#ifndef DRM_FORMAT_MOD_LINEAR
#define DRM_FORMAT_MOD_LINEAR 0ULL
#endif
#ifndef EGL_IMAGE_PRESERVED_KHR
#define EGL_IMAGE_PRESERVED_KHR 0x30D2
#endif
#ifndef EGL_SYNC_NATIVE_FENCE_ANDROID
#define EGL_SYNC_NATIVE_FENCE_ANDROID 0x3144
#endif
#ifndef EGL_SYNC_NATIVE_FENCE_FD_ANDROID
#define EGL_SYNC_NATIVE_FENCE_FD_ANDROID 0x3145
#endif
#ifndef EGL_NO_NATIVE_FENCE_FD_ANDROID
#define EGL_NO_NATIVE_FENCE_FD_ANDROID -1
#endif
#ifndef EGL_EXT_device_query
typedef void *EGLDeviceEXT;
#define EGL_NO_DEVICE_EXT ((EGLDeviceEXT)0)
#define EGL_DEVICE_EXT 0x322C
typedef EGLBoolean (EGLAPIENTRYP PFNEGLQUERYDISPLAYATTRIBEXTPROC)(EGLDisplay dpy, EGLint attribute, EGLAttrib *value);
typedef const char *(EGLAPIENTRYP PFNEGLQUERYDEVICESTRINGEXTPROC)(EGLDeviceEXT device, EGLint name);
#endif
#ifndef EGL_DRM_DEVICE_FILE_EXT
#define EGL_DRM_DEVICE_FILE_EXT 0x3233
#endif
#ifndef EGL_DRM_RENDER_NODE_FILE_EXT
#define EGL_DRM_RENDER_NODE_FILE_EXT 0x3377
#endif
#ifndef MFD_ALLOW_SEALING
#define MFD_ALLOW_SEALING 0x0002U
#endif
#ifndef F_ADD_SEALS
#define F_ADD_SEALS 1033
#endif
#ifndef F_SEAL_SEAL
#define F_SEAL_SEAL   0x0001
#define F_SEAL_SHRINK 0x0002
#define F_SEAL_GROW   0x0004
#define F_SEAL_WRITE  0x0008
#endif
#ifndef WL_SURFACE_OFFSET_SINCE_VERSION
#define WL_SURFACE_OFFSET_SINCE_VERSION 5
#endif
#ifndef DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE
#define DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE (1u << 2)
#endif
#ifndef GL_TIME_ELAPSED_EXT
#define GL_TIME_ELAPSED_EXT 0x88BF
#endif
#ifndef GL_QUERY_RESULT_EXT
#define GL_QUERY_RESULT_EXT 0x8866
#endif
#ifndef GL_QUERY_RESULT_AVAILABLE_EXT
#define GL_QUERY_RESULT_AVAILABLE_EXT 0x8867
#endif
#ifndef GL_GPU_DISJOINT_EXT
#define GL_GPU_DISJOINT_EXT 0x8FBB
#endif

typedef EGLBoolean (EGLAPIENTRYP win98_pfn_eglQueryDmaBufFormatsEXT_t)(EGLDisplay dpy, EGLint max_formats, EGLint *formats, EGLint *num_formats);
typedef void (GL_APIENTRY *win98_pfn_glGenQueriesEXT_t)(GLsizei n, GLuint *ids);
typedef void (GL_APIENTRY *win98_pfn_glDeleteQueriesEXT_t)(GLsizei n, const GLuint *ids);
typedef void (GL_APIENTRY *win98_pfn_glBeginQueryEXT_t)(GLenum target, GLuint id);
typedef void (GL_APIENTRY *win98_pfn_glEndQueryEXT_t)(GLenum target);
typedef void (GL_APIENTRY *win98_pfn_glGetQueryObjectuivEXT_t)(GLuint id, GLenum pname, GLuint *params);
typedef void (GL_APIENTRY *win98_pfn_glGetQueryObjectui64vEXT_t)(GLuint id, GLenum pname, GLuint64 *params);

#define DMABUF_MAX_TABLE_ENTRIES 512

/* ============================================================================
 * Monotonic Clock Helper
 * ============================================================================ */
static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}

/* ============================================================================
 * Linux evdev keycode (X11 keycode - 8) -> QEMU xtkbd number (AT Set-1 + 0x80)
 * ============================================================================ */
static const uint16_t k_evdev_to_xtkbd[256] = {
    [1]   = 0x01, /* ESC */
    [2]   = 0x02, [3] = 0x03, [4] = 0x04, [5] = 0x05, [6] = 0x06,
    [7]   = 0x07, [8] = 0x08, [9] = 0x09, [10] = 0x0A, [11] = 0x0B,
    [12]  = 0x0C, /* MINUS */
    [13]  = 0x0D, /* EQUAL */
    [14]  = 0x0E, /* BACKSPACE */
    [15]  = 0x0F, /* TAB */
    [16]  = 0x10, [17] = 0x11, [18] = 0x12, [19] = 0x13, [20] = 0x14,
    [21]  = 0x15, [22] = 0x16, [23] = 0x17, [24] = 0x18, [25] = 0x19,
    [26]  = 0x1A, /* LEFTBRACE */
    [27]  = 0x1B, /* RIGHTBRACE */
    [28]  = 0x1C, /* ENTER */
    [29]  = 0x1D, /* LEFTCTRL */
    [30]  = 0x1E, [31] = 0x1F, [32] = 0x20, [33] = 0x21, [34] = 0x22,
    [35]  = 0x23, [36] = 0x24, [37] = 0x25, [38] = 0x26,
    [39]  = 0x27, /* SEMICOLON */
    [40]  = 0x28, /* APOSTROPHE */
    [41]  = 0x29, /* GRAVE */
    [42]  = 0x2A, /* LEFTSHIFT */
    [43]  = 0x2B, /* BACKSLASH */
    [44]  = 0x2C, [45] = 0x2D, [46] = 0x2E, [47] = 0x2F, [48] = 0x30,
    [49]  = 0x31, [50] = 0x32,
    [51]  = 0x33, /* COMMA */
    [52]  = 0x34, /* DOT */
    [53]  = 0x35, /* SLASH */
    [54]  = 0x36, /* RIGHTSHIFT */
    [55]  = 0x37, /* KPASTERISK */
    [56]  = 0x38, /* LEFTALT */
    [57]  = 0x39, /* SPACE */
    [58]  = 0x3A, /* CAPSLOCK */
    [59]  = 0x3B, [60] = 0x3C, [61] = 0x3D, [62] = 0x3E, [63] = 0x3F,
    [64]  = 0x40, [65] = 0x41, [66] = 0x42, [67] = 0x43, [68] = 0x44,
    [69]  = 0x45, /* NUMLOCK */
    [70]  = 0x46, /* SCROLLLOCK */
    [71]  = 0x47, [72] = 0x48, [73] = 0x49, [74] = 0x4A,
    [75]  = 0x4B, [76] = 0x4C, [77] = 0x4D, [78] = 0x4E,
    [79]  = 0x4F, [80] = 0x50, [81] = 0x51, [82] = 0x52, [83] = 0x53,
    [86]  = 0x56, /* 102ND */
    [87]  = 0x57, /* F11 */
    [88]  = 0x58, /* F12 */
    [96]  = 0x9C, /* KPENTER (E0 1C) */
    [97]  = 0x9D, /* RIGHTCTRL (E0 1D) */
    [98]  = 0xB5, /* KPSLASH (E0 35) */
    [99]  = 0xB7, /* SYSRQ / PRINTSCREEN (E0 37) */
    [100] = 0xB8, /* RIGHTALT (E0 38) */
    [102] = 0xC7, /* HOME (E0 47) */
    [103] = 0xC8, /* UP (E0 48) */
    [104] = 0xC9, /* PAGEUP (E0 49) */
    [105] = 0xCB, /* LEFT (E0 4B) */
    [106] = 0xCD, /* RIGHT (E0 4D) */
    [107] = 0xCF, /* END (E0 4F) */
    [108] = 0xD0, /* DOWN (E0 50) */
    [109] = 0xD1, /* PAGEDOWN (E0 51) */
    [110] = 0xD2, /* INSERT (E0 52) */
    [111] = 0xD3, /* DELETE (E0 53) */
    [119] = 0xC6, /* PAUSE */
    [125] = 0xDB, /* LEFTMETA (E0 5B) */
    [126] = 0xDC, /* RIGHTMETA (E0 5C) */
    [127] = 0xDD, /* COMPOSE / MENU (E0 5D) */
};

/* ============================================================================
 * Wayland DMA-BUF Buffer Representation (Per-Buffer Lock Refcounting & Explicit Sync)
 * ============================================================================ */
typedef struct __attribute__((packed)) dmabuf_fmt_entry {
    uint32_t format;
    uint32_t pad;
    uint64_t modifier;
} dmabuf_fmt_entry_t;

typedef struct wl_dmabuf_params {
    uint32_t width, height, format, flags;
    int      num_planes;
    int      planes_added;
    int      fd[4];
    uint32_t offset[4];
    uint32_t stride[4];
    uint64_t modifier[4];
    uint64_t common_modifier;
    bool     has_modifier;
    bool     used;
} wl_dmabuf_params_t;

typedef struct wl_sync_timeline {
    uint32_t handle;                      /* DRM syncobj handle on c->drm_fd */
    int      refcnt;                      /* Atomic refcount */
} wl_sync_timeline_t;

typedef struct wl_dmabuf_buf {
    struct wl_resource    *resource;      /* Main thread only */
    uint32_t               width, height, format, flags;
    int                    num_planes;
    int                    fd[4];
    uint32_t               offset[4];
    uint32_t               stride[4];
    uint64_t               modifier[4];
    EGLImageKHR            egl_img;       /* Render thread only */
    GLuint                 gl_tex;        /* Render thread only */
    uint64_t               last_bound_gen;/* Render thread only: forces NVIDIA DMA-BUF cache sync (#41) */
    bool                   imported;      /* Render thread only */
    bool                   import_failed; /* Render thread only */
    int                    refcnt;        /* Memory/GL lifetime: guarded by c->lock */
    int                    active_locks;  /* Wayland client ownership (wl_buffer.release): guarded by c->lock */
    struct wl_dmabuf_buf  *next_retired;  /* Guarded by c->lock */
} wl_dmabuf_buf_t;

typedef struct rt_done_item {
    wl_dmabuf_buf_t     *db;
    wl_syncobj_merger_t *rel_merger;
    struct rt_done_item *next;
} rt_done_item_t;

typedef struct wl_frame_cb {
    struct wl_resource *res;
    uint64_t            commit_seq;       /* Dedicated slot cb_seq at commit time */
    struct wl_list      link;
} wl_frame_cb_t;

typedef struct pending_win98_dmabuf {
    bool     valid;
    bool     is_v2;
    uint32_t x, y, w, h, bw, bh;
    int      num_planes;
    int      fd[4];
    uint32_t offset[4];
    uint32_t stride[4];
    uint64_t modifier[4];
    uint32_t fourcc;
    bool     y0_top;
} pending_win98_dmabuf_t;

typedef struct portal_client     portal_client_t;
typedef struct portal_slot       portal_slot_t;
typedef struct wl_surf_state     wl_surf_state_t;
typedef struct wl_ptr_constraint wl_ptr_constraint_t;

typedef struct wl_client_output {
    portal_client_t    *owner;
    struct wl_resource *res;
    struct wl_list      link;
} wl_client_output_t;

typedef struct wl_client_xdg_output {
    portal_client_t    *owner;
    struct wl_resource *res;
    struct wl_resource *wl_output_res;
    struct wl_listener  wl_output_destroy;
    struct wl_list      link;
} wl_client_xdg_output_t;

typedef struct wl_seat_res {
    portal_client_t    *owner;
    struct wl_resource *res;
    struct wl_list      link;
} wl_seat_res_t;

typedef struct wl_ptr_res {
    portal_client_t    *owner;
    struct wl_resource *res;
    struct wl_list      link;
} wl_ptr_res_t;

typedef struct wl_kbd_res {
    portal_client_t    *owner;
    struct wl_resource *res;
    struct wl_list      link;
} wl_kbd_res_t;

typedef struct wl_rel_ptr_res {
    portal_client_t    *owner;
    struct wl_resource *res;
    struct wl_resource *ptr_res;
    struct wl_listener  ptr_destroy;
    struct wl_list      link;
} wl_rel_ptr_res_t;

struct wl_ptr_constraint {
    portal_client_t    *owner;
    wl_surf_state_t    *surf;
    struct wl_resource *res;
    struct wl_resource *pointer_res;
    struct wl_listener  ptr_destroy;
    bool                is_lock;          /* true = zwp_locked_pointer_v1, false = zwp_confined_pointer_v1 */
    uint32_t            lifetime;         /* ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_{ONESHOT,PERSISTENT} */
    bool                active;
    bool                spent;
    bool                pend_has_hint;
    double              pend_hint_x;
    double              pend_hint_y;
    bool                has_hint;
    double              hint_x;
    double              hint_y;
};

typedef enum wl_surf_role {
    WL_SURF_ROLE_NONE = 0,
    WL_SURF_ROLE_XWAYLAND,
    WL_SURF_ROLE_XDG_SURFACE,
    WL_SURF_ROLE_CURSOR,
} wl_surf_role_t;

typedef struct wl_region_state {
    int32_t x, y, w, h;
    bool    has_rect;
    bool    complex;
} wl_region_state_t;

/* Double-buffered commit payload (used for both immediate apply & FIFO async acquire queue) */
typedef struct surf_commit_data {
    bool                 buf_set;
    wl_dmabuf_buf_t     *db;              /* Locked via dmabuf_lock_mt when non-NULL */
    uint8_t             *shm_rgba;        /* Synchronously copied RGBA when use_shm */
    uint32_t             shm_w, shm_h;
    bool                 use_shm;
    bool                 shm_has_alpha;
    bool                 damaged;
    bool                 has_xw_serial;
    uint64_t             xw_serial;
    wl_sync_timeline_t  *acq_tl;          /* Owned ref when non-NULL */
    uint64_t             acq_pt;
    wl_syncobj_merger_t *rel_merger;      /* Owned ref when non-NULL */
    struct wl_list       frame_cbs;       /* wl_frame_cb_t */
    int32_t              scale;
    int32_t              transform;
    bool                 vp_has_src;
    double               vp_src_x, vp_src_y, vp_src_w, vp_src_h;
    bool                 vp_has_dst;
    int32_t              vp_dst_w, vp_dst_h;
    bool                 tearing_async;
    bool                 opaque_has_rect;
    bool                 opaque_complex;
    int32_t              opaque_x, opaque_y, opaque_w, opaque_h;
} surf_commit_data_t;

typedef struct surf_locked_commit {
    surf_commit_data_t         cd;
    struct surf_locked_commit *next;
} surf_locked_commit_t;

/* Per-wl_surface state (supports multiple surfaces per rootless Xwayland client, #48/#5) */
struct wl_surf_state {
    portal_client_t    *owner;
    struct wl_resource *surface_res;
    struct wl_resource *xwsurf_res;
    struct wl_resource *xdg_surface_res;
    struct wl_resource *xdg_toplevel_res;
    struct wl_resource *role_res;
    wl_surf_role_t      role;
    struct wl_resource *sync_res;
    struct wl_resource *viewport_res;
    struct wl_resource *tearing_res;
    wl_ptr_constraint_t *ptr_constraint;
    uint32_t            obj_id;
    uint64_t            xw_serial;
    uint64_t            pending_xw_serial;
    bool                has_pending_xw_serial;
    bool                xw_associated;
    bool                has_entered_outputs;
    portal_slot_t      *slot;             /* Bound Stage-3 slot (NULL until matched) */

    /* Pending commit state (Main thread only) */
    struct wl_resource *pending_buf_res;
    struct wl_listener  pending_buf_destroy;
    bool                pending_buf_set;
    bool                damaged;
    struct wl_list      pending_frame_cbs;    /* Double-buffered pending wl_frame_cb_t */
    struct wl_list      committed_frame_cbs;  /* Committed callbacks while unbound */
    uint64_t            last_cb_ms;           /* Unbound committed_frame_cbs keepalive clock */

    /* Persistent double-buffered surface properties (Main thread only) */
    int32_t             pend_scale, cur_scale;
    int32_t             pend_transform, cur_transform;
    bool                pend_vp_has_src, cur_vp_has_src;
    double              pend_vp_src_x, pend_vp_src_y, pend_vp_src_w, pend_vp_src_h;
    double              cur_vp_src_x,  cur_vp_src_y,  cur_vp_src_w,  cur_vp_src_h;
    bool                pend_vp_has_dst, cur_vp_has_dst;
    int32_t             pend_vp_dst_w, pend_vp_dst_h;
    int32_t             cur_vp_dst_w,  cur_vp_dst_h;
    bool                pend_tearing_async, cur_tearing_async;
    bool                pend_opaque_has_rect, cur_opaque_has_rect;
    bool                pend_opaque_complex,  cur_opaque_complex;
    int32_t             pend_opaque_x, pend_opaque_y, pend_opaque_w, pend_opaque_h;
    int32_t             cur_opaque_x,  cur_opaque_y,  cur_opaque_w,  cur_opaque_h;
    bool                has_cur_buf;
    bool                cur_buf_has_alpha;
    uint32_t            cur_buf_w, cur_buf_h;

    /* Pending explicit sync points (Main thread only) */
    wl_sync_timeline_t *pend_acq_tl;
    uint64_t            pend_acq_pt;
    bool                pend_has_acq;
    wl_sync_timeline_t *pend_rel_tl;
    uint64_t            pend_rel_pt;
    bool                pend_has_rel;

    /* FIFO async acquire materialization queue (Main thread only; NEVER cancels before acquire!) */
    surf_locked_commit_t *locked_head;
    surf_locked_commit_t *locked_tail;
    int                   locked_efd;
    guint                 locked_src;

    /* Early buffer + explicit sync state staged if Xwayland commits before S3CMD_BIND_SURFACE */
    wl_dmabuf_buf_t     *early_db;
    wl_sync_timeline_t  *early_acq_tl;
    uint64_t             early_acq_pt;
    wl_syncobj_merger_t *early_rel_merger;
    uint8_t             *early_shm_rgba;
    uint32_t             early_shm_w, early_shm_h;
    bool                 early_use_shm;
    bool                 early_shm_has_alpha;

    /* Native Wayland wl_pointer.set_cursor ARGB/XRGB staging (Main thread only) */
    uint32_t            *cursor_rgba;
    int                  cursor_w;
    int                  cursor_h;
    int                  cursor_stride;
    bool                 cursor_is_xrgb;

    struct wl_surf_state *next;           /* Linked list on owner->surfaces */
};

/* Per-Xwayland-session client (0..STAGE3_MAX_CLIENTS-1) */
struct portal_client {
    int                 id;
    bool                active;
    bool                legacy_rootful;
    int                 legacy_slot;      /* Only when legacy_rootful == true */
    int                 ctrl_fd;          /* portal-hostd SOCK_SEQPACKET fd */
    struct wl_client   *wl_client;
    struct wl_listener  client_destroy_listener;
    struct wl_list      outputs;          /* All bound wl_client_output_t for live sync & enter/leave */
    struct wl_list      seats;            /* All bound wl_seat_res_t */
    struct wl_list      pointers;         /* All bound wl_ptr_res_t */
    struct wl_list      keyboards;        /* All bound wl_kbd_res_t */
    struct wl_list      rel_pointers;     /* All bound wl_rel_ptr_res_t */
    wl_surf_state_t    *cursor_surf;      /* Active wl_pointer.set_cursor surface */
    wl_surf_state_t    *last_cursor_surf; /* Most recent non-NULL cursor surface (Xwayland hide->reshow reuse) */
    int                 cursor_hx;
    int                 cursor_hy;
    bool                cursor_pend_hot_valid;
    int                 cursor_pend_hx;
    int                 cursor_pend_hy;
    guint               cursor_hot_timer_src;
    bool                cursor_hidden;
    bool                cursor_blank;
    bool                cursor_has_set;
    Cursor              cursor_x11;       /* Borrowed from compositor cursor_cache (never XFreeCursor!) */
    wl_surf_state_t    *surfaces;         /* All wl_surfaces belonging to this Xwayland client */
};

/* ============================================================================
 * Per-Portal-Slot Overlay State (0..STAGE3_MAX_SLOTS-1)
 * ============================================================================ */
struct portal_slot {
    int                 index;
    bool                attached;         /* Guarded by c->lock for reads by render */
    portal_client_t    *owner_client;     /* Main thread only (for native Wayland seat routing & cleanup) */
    wl_surf_state_t    *bound_surf;       /* Main thread only */
    uint64_t            want_serial;      /* Pending WL_SURFACE_SERIAL match if surface not yet ready */
    uint32_t            want_surf_id;     /* Pending legacy WL_SURFACE_ID match */

    /* Legacy rootful xdg_shell resources */
    struct wl_resource *xdg_surface_res;
    struct wl_resource *xdg_toplevel_res;
    uint32_t            xdg_serial;

    /* Committed frame callbacks (Main thread only, destroy-listener safe!) */
    struct wl_list      frame_cbs;        /* wl_frame_cb_t entries */
    uint64_t            frame_cb_idle_ms;

    /* Shared slot state (Guarded by c->lock) */
    wl_dmabuf_buf_t     *cur_db;           /* Lock-refcounted DMA-BUF currently active */
    wl_sync_timeline_t  *cur_acq_tl;       /* Per-commit explicit sync acquire timeline */
    uint64_t             cur_acq_pt;
    bool                 cur_acq_consumed; /* Render thread has inserted GPU acquire wait */
    wl_syncobj_merger_t *cur_rel_merger;   /* Per-commit explicit sync release merger */
    uint8_t             *shm_rgba;         /* Optional wl_shm RGBA staging buffer */
    uint32_t             shm_w, shm_h;
    bool                 shm_dirty;
    bool                 use_shm;
    uint32_t             buf_w, buf_h;     /* Raw buffer dimensions */
    uint32_t             surf_w, surf_h;   /* Logical surface dimensions (wp_viewporter dst/src or buf/scale) */
    float                uv_x, uv_y;       /* Normalized UV crop origin (wp_viewporter src_rect) */
    float                uv_w, uv_h;       /* Normalized UV crop scale */
    bool                 tearing_async;    /* wp_tearing_control_v1 ASYNC presentation hint */
    bool                 has_alpha;        /* True iff buffer has alpha & opaque_region doesn't cover surface */
    bool                 has_content;
    uint32_t             epoch;            /* Host-assigned monotonic slot epoch token (IVSHMEM v2) */
    bool                 ready_sent;       /* Main thread only: S3EVT_SLOT_READY / rep.pad=1 delivered */
    bool                 last_mt_visible;  /* Guarded by c->lock: tracks visible 1->0 transitions for tombstone */
    bool                 ever_shown_content;/* Guarded by c->lock: true once slot was visible with content */
    uint64_t             buf_gen;          /* Monotonic content commit counter (NVIDIA cache rebind) */
    uint64_t             cb_seq;           /* Dedicated monotonic wl_surface.frame sequence */
    uint64_t             snap_cb_seq;      /* Latest cb_seq snapshotted by Render Thread */
    bool                 latched_frame;    /* Set by Render Thread on glFlush latch before eglSwapBuffers */
    uint64_t             latched_cb_seq;   /* Latest cb_seq latched by Render Thread */
    uint64_t             last_cb_ms;       /* Last wl_callback.done timestamp (Main thread) */
    uint64_t             last_commit_us;   /* Latest surf_commit monotonic us (Guarded by c->lock) */

    /* Render-thread-only SHM textures & epoch tags */
    GLuint              shm_tex;
    uint32_t            shm_tex_epoch;
    GLuint              tomb_shm_tex;
    uint32_t            tomb_shm_tex_epoch;

    /* Win98 desktop screen coordinates + chroma-key color (Guarded by c->lock) */
    int16_t             win_x, win_y;
    uint16_t            win_w, win_h;
    uint16_t            req_w, req_h;
    bool                visible;
    bool                is_popup;
    bool                focused;
    bool                occluded;         /* Completely covered by a focused foreground slot or hidden -> 1 Hz throttle */
    uint8_t             key_r, key_g, key_b;
    uint64_t            frames_committed;

    /* UpdateDMABUF-latched IVSHMEM v2 live state (frame-locked to win98_tex, #43 / Wave 5) */
    bool                shm_latched;
    int16_t             shm_lx, shm_ly;
    uint16_t            shm_lw, shm_lh;
    bool                shm_lvis;
    bool                shm_lfoc;
    bool                shm_lpop;
    uint32_t            shm_lflags;
    uint16_t            shm_lz_order;
    uint8_t             shm_lclip_count;
    bool                shm_lclip_overflow;
    stage3_clip_rect_t  shm_lclips[STAGE3_MAX_CLIP_RECTS];

    /* 2-UpdateDMABUF / 100 ms Tombstone Hold for zero-flash close & minimize (P5-P0-1, Guarded by c->lock) */
    bool                 tomb_active;
    wl_dmabuf_buf_t     *tomb_db;
    wl_syncobj_merger_t *tomb_rel_merger;
    wl_sync_timeline_t  *tomb_acq_tl;
    uint64_t             tomb_acq_pt;
    bool                 tomb_acq_consumed;
    uint64_t             tomb_gen;
    uint8_t             *tomb_shm_rgba;
    uint32_t             tomb_shm_w, tomb_shm_h;
    bool                 tomb_shm_dirty;
    uint32_t             tomb_epoch;
    bool                 tomb_use_shm;
    int                  tomb_buf_w, tomb_buf_h;
    int                  tomb_surf_w, tomb_surf_h;
    int16_t              tomb_x, tomb_y;
    uint16_t             tomb_w, tomb_h;
    float                tomb_uv_x, tomb_uv_y, tomb_uv_w, tomb_uv_h;
    uint64_t             tomb_start_w98_upd;
    uint64_t             tomb_until_ms;
    uint16_t             tomb_z_order;
    uint32_t             tomb_flags;
    uint8_t              tomb_key_r, tomb_key_g, tomb_key_b;
};

/* ============================================================================
 * Global Compositor State
 * ============================================================================ */
typedef struct compositor {
    GMainLoop *loop;
    char       dbus_addr[256];
    char       ctrl_sock_path[104];
    char       shm_path[256];
    stage3_shm_page_t *s3_shm;            /* Zero-latency IVSHMEM v2 live rect page (#43 / Wave 5) */
    bool               s3_shm_writable;   /* True only if mmap succeeded with PROT_WRITE */
    vmmous_rel_shm_t  *vmmous_shm;        /* Zero-latency IVSHMEM raw relative FPS mouse page (#44) */
    volatile viotime_shm_t *viotime_shm;  /* Zero-latency IVSHMEM TSC & hardware VBlank telemetry page */
    uint32_t           next_slot_epoch;   /* Monotonic host-assigned slot epoch counter (Main Thread only, starts at 1) */
    bool       fullscreen;
    int        win_w, win_h;              /* Guarded by c->lock when resized */

    /* Synchronization & Render Thread */
    pthread_t       render_tid;
    bool            render_started;
    pthread_mutex_t lock;
    pthread_cond_t  cond;
    pthread_cond_t  egl_ready_cond;
    bool            egl_ready;
    bool            egl_init_ok;
    bool            quit;
    bool            shutting_down;        /* Main Thread teardown guard: blocks rel_active/grab/warp/cursor side effects */
    bool            in_swap;              /* True while Render Thread sleeps inside eglSwapBuffers(1) (Guarded by c->lock) */
    bool            in_late_latch;        /* True while Render Thread sleeps in Phase B sawtooth late-latch (Guarded by c->lock) */
    bool            in_swap_shadow_safe;  /* True when active_w98_tex is win98_shadow_tex && win98_shadow_valid (Guarded by c->lock) */
    bool            in_w98_snapshot;      /* True ONLY while Render Thread snapshots win98_tex -> win98_shadow_tex (Guarded by c->lock) */
    bool            win98_shadow_ready;   /* Mirrored win98_shadow_valid && win98_is_dmabuf (Guarded by c->lock) */
    bool            render_dirty;
    bool            slot_dirty;           /* True when a Stage-3 portal slot committed a new frame */
    bool            allow_tearing;        /* Opt-in WIN98_ALLOW_TEARING=1 (default false -> tear-free VSync!) */
    bool            low_latency_present;  /* True during active 3D FPS lock / fullscreen streaming */
    bool            late_latch_enabled;   /* Gamescope-style sawtooth late-latch (WIN98_LATE_LATCH=0 disables) */
    uint32_t        redzone_us;           /* Sawtooth safety margin before VBlank (default 2500 us; WIN98_REDZONE_US) */
    uint64_t        monitor_period_us;    /* Active physical monitor refresh period (Guarded by c->lock) */
    uint64_t        last_w98_upd_ms;      /* Last UpdateDMABUF timestamp (Guarded by c->lock) */
    bool            dump_native_req;      /* SIGUSR1: dump true native guest-res composited FBO to /tmp/win98-native-shot.ppm */
    uint8_t         shot_req_mode;        /* PrintScreen (#50): 0=none, 1=full screen, 2=active window (Alt+PrintScreen) */
    int             shot_crop_x, shot_crop_y, shot_crop_w, shot_crop_h; /* Guarded by c->lock */
    uint64_t        last_shot_ms;         /* Main Thread only: 250 ms PrintScreen debounce */
    uint64_t        last_media_key_ms;    /* Main Thread only: media key repeat throttle */
    uint32_t        shot_seq;             /* Render Thread only: unique /dev/shm shot sequence */
    uint64_t        last_slot_commit_ms;  /* Last Stage-3 portal commit timestamp (Guarded by c->lock) */
    uint64_t        last_swap_ms;         /* Last eglSwapBuffers completion timestamp (Guarded by c->lock) */
    int             draw_done_efd;        /* Wakes Main ONLY when win98_update_reply_ready is set */
    int             latch_done_efd;       /* Wakes Main right after glFlush() BEFORE eglSwapBuffers(1) (Gamescope latch!) */
    int             swap_done_efd;        /* Wakes Main right after eglSwapBuffers (buffer unlocks + VSync housekeeping) */
    uint64_t        swap_seq;

    /* Render Thread -> Main Thread finished buffer unlock queue (Guarded by c->lock) */
    rt_done_item_t *rt_done_head;
    rt_done_item_t *rt_done_tail;

    /* Retired DMA-BUF GL cleanup list (Main pushes, Render frees on EGL thread) */
    wl_dmabuf_buf_t *retired_dmabufs;

    /* Render-thread-only per-slot DMA-BUF log flag (eliminates cross-thread data race) */
    bool            rt_logged_dmabuf[STAGE3_MAX_SLOTS];

    /* X11 Window (Main Thread uses xdpy; Render Thread owns egl_xdpy -> ZERO XLockDisplay stutter!) */
    Display   *xdpy;
    Display   *egl_xdpy;
    Window     xwin;
    Colormap   xcolormap;
    Atom       wm_delete;
    bool       has_focus;

    /* Host XRandR Physical Monitor Mode & High-Refresh Sync (#7, Main Thread only) */
    bool       sync_host_mode;
    bool       rr_ready;
    RROutput   rr_output;
    RRCrtc     rr_crtc;
    RRMode     rr_native_mode;
    RRMode     rr_cur_mode;
    uint32_t   rr_native_w, rr_native_h;
    uint32_t   rr_cur_w, rr_cur_h;
    int        rr_mm_w, rr_mm_h;
    double     rr_native_hz, rr_cur_hz, rr_max_hz;
    char       rr_output_name[64];
    guint      rr_sync_timer_src;
    uint32_t   rr_pend_w, rr_pend_h;

    /* EGL + GLES3 (Display/Config chosen before XCreateWindow; Context/Surface/MakeCurrent strictly Render Thread!) */
    EGLDisplay egl_dpy;
    EGLConfig  egl_cfg;
    EGLint     egl_maj, egl_min;
    EGLContext egl_ctx;
    EGLSurface egl_surf;
    bool       is_nvidia;
    bool       has_dmabuf_import;
    bool       has_dmabuf_modifiers;
    bool       has_fence_sync;
    bool       has_native_fence;
    bool       has_wait_sync;
    bool       has_explicit_sync;         /* Runtime-gated: DRM syncobj + EGL native fence */
    int        drm_fd;
    dev_t      drm_render_dev;

    PFNEGLCREATEIMAGEKHRPROC               eglCreateImageKHR;
    PFNEGLDESTROYIMAGEKHRPROC              eglDestroyImageKHR;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC    glEGLImageTargetTexture2DOES;
    win98_pfn_eglQueryDmaBufFormatsEXT_t   eglQueryDmaBufFormatsEXT;
    PFNEGLQUERYDMABUFMODIFIERSEXTPROC      eglQueryDmaBufModifiersEXT;
    PFNEGLCREATESYNCKHRPROC                eglCreateSyncKHR;
    PFNEGLDESTROYSYNCKHRPROC               eglDestroySyncKHR;
    PFNEGLCLIENTWAITSYNCKHRPROC            eglClientWaitSyncKHR;
    PFNEGLWAITSYNCKHRPROC                  eglWaitSyncKHR;
    PFNEGLDUPNATIVEFENCEFDANDROIDPROC      eglDupNativeFenceFDANDROID;

    /* Non-blocking 4-slot GL_EXT_disjoint_timer_query & Sawtooth Pacing (Render Thread ONLY!) */
    bool                                   has_timer_query;
    bool                                   timer_query_allocated;
    bool                                   timer_query_checked;
    win98_pfn_glGenQueriesEXT_t            glGenQueriesEXT;
    win98_pfn_glDeleteQueriesEXT_t         glDeleteQueriesEXT;
    win98_pfn_glBeginQueryEXT_t            glBeginQueryEXT;
    win98_pfn_glEndQueryEXT_t              glEndQueryEXT;
    win98_pfn_glGetQueryObjectuivEXT_t     glGetQueryObjectuivEXT;
    win98_pfn_glGetQueryObjectui64vEXT_t   glGetQueryObjectui64vEXT;
    GLuint                                 timer_queries[4];
    bool                                   timer_query_pending[4];
    uint32_t                               timer_query_age[4];
    int                                    timer_query_idx;
    uint64_t                               rolling_max_draw_us;
    uint64_t                               adaptive_miss_margin_us;
    uint64_t                               last_swap_done_us;

    /* XPresent Hardware VBlank Sync (Non-NVIDIA only; Render Thread ONLY!) */
    void       *xcb_lib;
    void       *pres_lib;
    void       *vblank_xcb;
    int         vblank_fd;
    uint32_t    vblank_serial;
    uint64_t    vblank_last_msc;
    uint64_t    vblank_last_ust;
    uint64_t    vblank_last_us;
    uint64_t    vblank_period_us;
    bool        vblank_ready;
    bool        vblank_synced;
    bool        vblank_logged_present_mode;
    uint8_t     vblank_last_present_mode;
    uint64_t    lat_sum_us;
    uint64_t    lat_max_us;
    uint64_t    lat_samples;
    uint64_t    last_lat_gen[STAGE3_MAX_SLOTS]; /* Render Thread only: sample comp_lat once per new slot commit */

    GLuint     prog_fs;
    GLuint     prog_base;
    GLuint     prog_slot;
    GLuint     prog_cursor;
    GLuint     vao;
    GLuint     dummy_tex;

    /* Program 4 (prog_cursor: VSync-latched Premultiplied RGBA8 GL Cursor; Render Thread only) */
    GLint      u_cur_ndc_rect;
    GLint      u_cur_uv_bounds;
    GLint      u_cur_tex;
    GLuint     gl_cur_tex;
    uint64_t   gl_cur_rt_tex_gen;

    /* Program 1 (prog_fs: 1-fetch Fullscreen Bypass) uniform locations (Render Thread only) */
    GLint      u_fs_ndc_rect;
    GLint      u_fs_uv_bounds;
    GLint      u_fs_slot;
    GLint      u_fs_uv_rect;
    GLint      u_fs_tex_inv;

    /* Program 2 (prog_base: 1-fetch Win98 Base Pass) uniform locations (Render Thread only) */
    GLint      u_base_ndc_rect;
    GLint      u_base_uv_bounds;
    GLint      u_base_win98;
    GLint      u_base_w98_uv_rect;
    GLint      u_base_win98_yflip;

    /* Program 3 (prog_slot: 0-loop Per-Slot Scissored Quad Pass) uniform locations (Render Thread only) */
    GLint      u_sl_ndc_rect;
    GLint      u_sl_uv_bounds;
    GLint      u_sl_win98;
    GLint      u_sl_slot;
    GLint      u_sl_mode;
    GLint      u_sl_has_alpha;
    GLint      u_sl_slot_idx;
    GLint      u_sl_guest_sz;
    GLint      u_sl_w98_uv_rect;
    GLint      u_sl_win98_yflip;
    GLint      u_sl_slot_rect;
    GLint      u_sl_slot_surf_sz;
    GLint      u_sl_slot_uv_rect;
    GLint      u_sl_slot_tex_inv;
    GLint      u_sl_scale_to_rect;

    /* Win98SE QEMU Scanout State & Private Shadow-FBO Snapshot Sync */
    GLuint                  win98_tex;
    GLuint                  win98_shadow_tex;
    GLuint                  win98_src_fbo;
    GLuint                  win98_dst_fbo;
    GLuint                  win98_src_fbo_tex;
    GLuint                  win98_dst_fbo_tex;
    bool                    win98_fbo_complete;
    uint32_t                win98_shadow_w, win98_shadow_h;
    bool                    win98_shadow_valid;
    bool                    logged_shadow_fbo_fail;
    EGLImageKHR             win98_egl_img;
    bool                    win98_is_dmabuf;
    bool                    win98_y0_top;
    uint32_t                win98_w, win98_h;       /* Guarded by c->lock for mouse scaling */
    uint32_t                win98_rt_w, win98_rt_h; /* Render-thread-only active texture dims */
    uint32_t                win98_backing_w, win98_backing_h;
    uint32_t                win98_crop_x, win98_crop_y;
    bool                    win98_has_frame;
    uint64_t                win98_updates;
    uint64_t                win98_updates_stats;
    uint64_t                slot_commits_stats;

    /* Deferred UpdateDMABUF reply & dirty rect accumulation (Guarded by c->lock) */
    GDBusMethodInvocation  *pending_update_inv;
    uint64_t                win98_update_seq;
    uint64_t                win98_update_done_seq;
    bool                    win98_update_pending;
    bool                    win98_settle_pending;
    bool                    win98_update_reply_ready;
    bool                    win98_dirty_full;
    bool                    win98_dirty_valid;
    int                     win98_dx0, win98_dy0, win98_dx1, win98_dy1;
    guint                   win98_settle_timer_src; /* Main Thread only: 1-shot NV550 settle */

    pending_win98_dmabuf_t  pending_w98_dmabuf;
    bool                    pending_w98_disable;

    /* CPU Pixman fallback shadow buffer (BIOS/DOS/Win98 splash; Guarded by c->lock) */
    uint8_t                *pixman_rgba;
    uint32_t                pixman_w, pixman_h;
    bool                    pixman_full_dirty;
    bool                    pixman_rect_dirty;
    int                     pixman_dx0, pixman_dy0, pixman_dx1, pixman_dy1;

    /* QEMU D-Bus proxies (Main Thread only) */
    GDBusConnection *bus_conn;
    GDBusConnection *p2p_conn;
    guint            listener_reg_id;
    guint            dmabuf2_reg_id;
    bool             qemu_connected;
    bool             mouse_is_abs;
    int              last_mx, last_my;
    bool             have_last_mouse;
    bool             pending_mouse;
    int              pending_mx, pending_my;
    uint64_t         last_mouse_send_ms;
    guint            mouse_flush_src;

    /* Hardware Cursor state (X11 Cursors on Main Thread; raw bitmap/pos guarded by c->lock) */
    Cursor           invis_cursor;
    Cursor           guest_cursor;
    bool             cursor_has_shape;
    bool             cursor_shown;
    bool             logged_hw_cursor;
    int              cursor_x, cursor_y;
    int              cursor_w, cursor_h;
    int              cursor_hx, cursor_hy;
    uint8_t         *cursor_argb;
    size_t           cursor_argb_sz;
    int              cursor_scaled_vw, cursor_scaled_vh;
    uint32_t         cursor_scaled_gw, cursor_scaled_gh;

    /* VSync-latched GL Cursor (eliminates un-VSynced Xorg HWCursor scanline split/flicker
     * on high-polling-rate mice; default ON, opt-out via WIN98_GL_CURSOR=0) */
    bool             use_gl_cursor;       /* Immutable after startup */
    bool             gl_cur_in_win;       /* Main Thread only: true while pointer is inside c->xwin */
    bool             gl_cur_visible_mt;   /* Main Thread shadow of gl_cur_visible */
    uint64_t         gl_cur_hash_mt;      /* Main Thread: FNV-1a hash of last published cursor bitmap */
    int              gl_cur_w_mt, gl_cur_h_mt;
    int              gl_cur_hx_mt, gl_cur_hy_mt;
    bool             gl_cur_scale_mt;
    int              gl_cur_x;            /* Atomic host window X (Main writes, Render reads lock-free) */
    int              gl_cur_y;            /* Atomic host window Y (Main writes, Render reads lock-free) */
    bool             gl_cur_visible;      /* Guarded by c->lock */
    bool             gl_cur_scale_guest;  /* Guarded by c->lock: scale by (vpw/gw, vph/gh) */
    int              gl_cur_w, gl_cur_h;  /* Guarded by c->lock */
    int              gl_cur_hx, gl_cur_hy;/* Guarded by c->lock */
    uint64_t         gl_cur_tex_gen;      /* Guarded by c->lock: bumped only when bitmap/dims change */
    uint8_t         *gl_cur_rgba;         /* Guarded by c->lock: premultiplied RGBA8 top-down */
    size_t           gl_cur_rgba_cap;     /* Guarded by c->lock */

    /* True Raw Relative 360-Degree FPS Mouselook (#44) & Native Wayland Seat Input (Main Thread only) */
    bool             has_xi2;
    int              xi_opcode;
    int              xi_rel_x_val;
    int              xi_rel_y_val;
    int              portal_rel_slot;     /* Legacy S3CMD_MOUSE_LOCK fallback: -1 = unlocked, 0..11 = slot */
    int              manual_lock_slot;    /* Ctrl+Alt+G manual lock on Stage-3 slot (-1 = none) */
    bool             user_manual_unlock;  /* True after Ctrl+Alt+G unlock until click or focus leaves slot */
    int              manual_unlock_slot;  /* Slot unlocked via Ctrl+Alt+G (-1 = any) */
    int              sys_combo_escape_slot;   /* Stage-3 slot temporarily yielded to Win98 during Alt+Tab / Super / CAD */
    uint64_t         sys_combo_escape_rel_ms; /* Timestamp when Alt/Super was released (0 while still held) */
    uint32_t         host_alt_super_mask;     /* Bitmask of physically held LAlt/RAlt/Super_L/Super_R */
    uint8_t          wl_mirrored_lock_kc[3];  /* X11 keycodes mirrored to QEMU for Caps/Num/Scroll Lock while on Wayland */
    uint64_t         last_xdnd_edge_ms;       /* Rate-limiter (50 ms) for outgoing XDND edge S3EVT_ABS_MOUSE trigger */
    bool             ignore_warp_active;      /* Suppress matching synthetic MotionNotify after XWarpPointer hint warp */
    int              ignore_warp_host_x;
    int              ignore_warp_host_y;
    bool             xkb_detectable_repeat;   /* True when XkbSetDetectableAutoRepeat succeeded */
    int              low_lat_hint_slot;   /* -1 = normal VSync, >=0 = unlocked FS hidden-cursor low-latency present */
    bool             win98_rel_active;    /* true = native Win98 3D FPS raw relative mode */
    bool             manual_rel_lock;     /* true = Ctrl+Alt+G manual lock override */
    bool             pointer_grabbed;
    uint64_t         portal_rel_lock_ms;
    uint8_t          suppressed_rel_keys[256];    /* Swallow orphan KeyRelease after Ctrl+Alt+G / Alt+Tab */
    int              last_direct_mouse_slot;      /* Tracks slot-entry so Win98 gets 1 cursor-park sync */
    int              direct_mouse_slot;           /* Captured direct slot while host mouse button 1..31 is held */
    uint32_t         direct_mouse_btns;           /* Bitmask of currently held direct buttons (1..31) */
    uint32_t         host_mouse_btns;             /* Bitmask of physically held host buttons (1..31) */
    bool             direct_wm_drag_active;       /* True during CSD _NET_WM_MOVERESIZE / XDND handoff to Win98 */
    int              last_host_mx, last_host_my;  /* Latest host X11 pointer coords for WM drag handoff */
    double           rel_frac_x, rel_frac_y;
    int32_t          vmmous_accum_dx, vmmous_accum_dy;
    uint32_t         vmmous_seq;
    uint32_t         vmmous_rel_epoch;
    uint64_t         guest_mouse_min_iv_ms;  /* Configurable Win98 mouse coalescing interval (WIN98_GUEST_MOUSE_HZ) */
    uint64_t         portal_mouse_min_iv_ms; /* Configurable Portal hover coalescing (WIN98_PORTAL_MOUSE_HZ) */
    uint64_t         last_portal_motion_ms;
    bool             pending_portal_motion;
    int              pending_portal_mx, pending_portal_my;
    double           pending_portal_rdx, pending_portal_rdy;
    guint            portal_mouse_flush_src;
    uint64_t         fps_mouse_min_iv_us;    /* Configurable locked FPS raw delta batching (WIN98_FPS_MOUSE_HZ) */
    uint64_t         last_fps_rel_us;
    int              pending_w98_dx, pending_w98_dy;
    double           pending_wl_rel_dx, pending_wl_rel_dy;
    guint            fps_mouse_flush_src;

    /* Host XKB State & 0-Hop Native Wayland Cursor Cache (Main Thread only) */
    int                xkb_ev_base;
    int                xkb_keymap_fd;
    uint32_t           xkb_keymap_size;
    uint32_t           xkb_mods_depressed;
    uint32_t           xkb_mods_latched;
    uint32_t           xkb_mods_locked;
    uint32_t           xkb_mods_group;
    wl_cursor_cache_t          *cursor_cache;
    wl_cursor_std_classifier_t *cursor_classifier;
    struct {
        uint32_t *argb;
        int       w, h, hx, hy;
        int       scaled_vw, scaled_vh;
        uint32_t  scaled_gw, scaled_gh;
        Cursor    x11_cur;
    } win98_std_cur[STAGE3_WIN98_STD_CURSORS];
    uint32_t           win98_std_cur_loaded_mask;
    bool               logged_win98_std_palette;
    uint64_t           logged_custom_cur_hashes[32];
    int                logged_custom_cur_n;
    Cursor             applied_x11_cursor;

    /* Global Native Wayland Seat Focus & Pointer Constraints (Main Thread only) */
    wl_surf_state_t     *wl_ptr_focus_surf;
    double               wl_ptr_sx;
    double               wl_ptr_sy;
    uint32_t             wl_ptr_enter_serial;
    wl_surf_state_t     *wl_kbd_focus_surf;
    uint32_t             wl_kbd_enter_serial;
    uint32_t             wl_ptr_btns_down;        /* Bitmask of X11 buttons (1..31) currently pressed via wl_pointer */
    uint8_t              wl_keys_down[256];       /* Non-zero while evdev keycode is pressed on wl_kbd_focus_surf */
    wl_ptr_constraint_t *wl_locked_constraint;    /* Active zwp_locked_pointer_v1 */
    wl_ptr_constraint_t *wl_confined_constraint;  /* Active zwp_confined_pointer_v1 */

    /* One-shot event-driven idle/occluded Wayland frame callback timer, Tombstone timer & post-UpdateDMABUF IVSHMEM recheck timer (Main Thread only) */
    guint            idle_cb_timer_src;
    uint64_t         idle_cb_timer_deadline_ms;
    guint            tombstone_timer_src;
    guint            w98_shm_recheck_timer_src;

    /* Embedded Wayland Server for Stage-3 Xwayland slots (Main Thread only) */
    struct wl_display *wl_dpy;
    dmabuf_fmt_entry_t dmabuf_entries[DMABUF_MAX_TABLE_ENTRIES];
    size_t             dmabuf_entry_count;
    int                dmabuf_table_fd;
    uint32_t           dmabuf_table_size;
    uint16_t           dmabuf_tranche_indices[DMABUF_MAX_TABLE_ENTRIES];
    size_t             dmabuf_tranche_count;
    struct wl_list     xdg_outputs;       /* All bound wl_client_xdg_output_t */
    portal_client_t    clients[STAGE3_MAX_CLIENTS];
    portal_slot_t      slots[STAGE3_MAX_SLOTS];

    /* Unix Control Socket from portal-hostd (Main Thread only) */
    int        ctrl_srv_fd;
    guint      ctrl_srv_src;

    /* Render Thread stats */
    uint64_t   frame_count;
    uint64_t   stats_t0;
    uint32_t   stats_frames;
} compositor_t;

static compositor_t g_comp;

/* ============================================================================
 * Wave 5 (C1 Hybrid) 3 Specialized GLSL ES 3.00 Programs
 *   1. prog_fs   : 1-fetch Fullscreen Bypass (zero win98_tex read!)
 *   2. prog_base : 1-fetch Win98 Base Pass (clean GL_LINEAR + ScanoutDMABUF2 crop)
 *   3. prog_slot : 0-loop Per-Slot Scissored Quad Pass
 *                  - Mode 1: Direct / Premultiplied ARGB8888 Alpha via SYSRGN Clip-Rects
 *                  - Mode 0: Dark Low-Luminance 32x32 Phase-Key (drags / tombstones / overflow)
 * ============================================================================ */
static const char *k_vert_quad_src =
    "#version 300 es\n"
    "uniform vec4 u_ndc_rect;\n"
    "uniform vec4 u_uv_bounds;\n"
    "out vec2 v_uv;\n"
    "void main() {\n"
    "    vec2 pos;\n"
    "    vec2 uv;\n"
    "    if (gl_VertexID == 0) {\n"
    "        pos = vec2(u_ndc_rect.x, u_ndc_rect.y);\n"
    "        uv  = vec2(u_uv_bounds.x, u_uv_bounds.w);\n"
    "    } else if (gl_VertexID == 1) {\n"
    "        pos = vec2(u_ndc_rect.z, u_ndc_rect.y);\n"
    "        uv  = vec2(u_uv_bounds.z, u_uv_bounds.w);\n"
    "    } else if (gl_VertexID == 2) {\n"
    "        pos = vec2(u_ndc_rect.x, u_ndc_rect.w);\n"
    "        uv  = vec2(u_uv_bounds.x, u_uv_bounds.y);\n"
    "    } else {\n"
    "        pos = vec2(u_ndc_rect.z, u_ndc_rect.w);\n"
    "        uv  = vec2(u_uv_bounds.z, u_uv_bounds.y);\n"
    "    }\n"
    "    gl_Position = vec4(pos, 0.0, 1.0);\n"
    "    v_uv = uv;\n"
    "}\n";

static const char *k_frag_fs_src =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec2 v_uv;\n"
    "out vec4 fragColor;\n"
    "uniform sampler2D u_slot;\n"
    "uniform vec4 u_uv_rect;\n"
    "uniform vec2 u_tex_inv;\n"
    "void main() {\n"
    "    vec2 half_px = 0.5 * u_tex_inv;\n"
    "    vec2 puv = clamp(v_uv, vec2(0.0), vec2(1.0));\n"
    "    vec2 uv = u_uv_rect.xy + puv * u_uv_rect.zw;\n"
    "    vec2 uv_lo = u_uv_rect.xy + half_px;\n"
    "    vec2 uv_hi = u_uv_rect.xy + u_uv_rect.zw - half_px;\n"
    "    uv = clamp(uv, min(uv_lo, uv_hi), max(uv_lo, uv_hi));\n"
    "    fragColor = vec4(texture(u_slot, uv).rgb, 1.0);\n"
    "}\n";

static const char *k_frag_base_src =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec2 v_uv;\n"
    "out vec4 fragColor;\n"
    "uniform sampler2D u_win98;\n"
    "uniform vec4 u_w98_uv_rect;\n"
    "uniform int u_win98_yflip;\n"
    "void main() {\n"
    "    vec2 w_uv = u_w98_uv_rect.xy + v_uv * u_w98_uv_rect.zw;\n"
    "    if (u_win98_yflip != 0) {\n"
    "        w_uv.y = 1.0 - w_uv.y;\n"
    "    }\n"
    "    fragColor = vec4(texture(u_win98, w_uv).rgb, 1.0);\n"
    "}\n";

static const char *k_frag_slot_src =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "in vec2 v_uv;\n"
    "out vec4 fragColor;\n"
    "uniform sampler2D u_win98;\n"
    "uniform sampler2D u_slot;\n"
    "uniform int       u_mode;\n"
    "uniform int       u_has_alpha;\n"
    "uniform int       u_slot_idx;\n"
    "uniform vec2      u_guest_sz;\n"
    "uniform vec4      u_w98_uv_rect;\n"
    "uniform int       u_win98_yflip;\n"
    "uniform vec4      u_slot_rect;\n"
    "uniform vec2      u_slot_surf_sz;\n"
    "uniform vec4      u_slot_uv_rect;\n"
    "uniform vec2      u_slot_tex_inv;\n"
    "uniform int       u_scale_to_rect;\n"
    "bool is_even(ivec3 px) {\n"
    "    return (px.r == 1 && px.g == 2 && px.b == (3 + u_slot_idx));\n"
    "}\n"
    "bool is_odd(ivec3 px) {\n"
    "    return (px.b >= 16 && px.b <= 23 && px.r >= 4 && px.r <= 35 && px.g >= 4 && px.g <= 35);\n"
    "}\n"
    "ivec2 decode_odd(ivec3 o) {\n"
    "    int hi = o.b - 16;\n"
    "    int rx = (o.r - 4) + ((hi >> 2) & 1) * 32;\n"
    "    int ry = (o.g - 4) + (hi & 3) * 32;\n"
    "    return ivec2(rx, ry);\n"
    "}\n"
    "void main() {\n"
    "    vec2 guest_px = v_uv * u_guest_sz;\n"
    "    vec2 denom = max((u_scale_to_rect != 0) ? u_slot_rect.zw : u_slot_surf_sz, vec2(1.0));\n"
    "    vec2 half_px = 0.5 * u_slot_tex_inv;\n"
    "    vec2 uv_lo = u_slot_uv_rect.xy + half_px;\n"
    "    vec2 uv_hi = u_slot_uv_rect.xy + u_slot_uv_rect.zw - half_px;\n"
    "    vec2 uv_min = min(uv_lo, uv_hi);\n"
    "    vec2 uv_max = max(uv_lo, uv_hi);\n"
    "    if (u_mode != 0) {\n"
    "        vec2 local = guest_px - u_slot_rect.xy;\n"
    "        vec2 puv = clamp(local / denom, vec2(0.0), vec2(1.0));\n"
    "        vec2 uv = clamp(u_slot_uv_rect.xy + puv * u_slot_uv_rect.zw, uv_min, uv_max);\n"
    "        vec4 s = texture(u_slot, uv);\n"
    "        fragColor = (u_has_alpha != 0) ? s : vec4(s.rgb, 1.0);\n"
    "        return;\n"
    "    }\n"
    "    vec2 w_uv = u_w98_uv_rect.xy + v_uv * u_w98_uv_rect.zw;\n"
    "    if (u_win98_yflip != 0) {\n"
    "        w_uv.y = 1.0 - w_uv.y;\n"
    "    }\n"
    "    ivec2 tsz = textureSize(u_win98, 0);\n"
    "    int min_x = clamp(int(round(u_w98_uv_rect.x * float(tsz.x))), 0, max(tsz.x - 1, 0));\n"
    "    int max_x = clamp(min_x + int(round(u_guest_sz.x)) - 1, min_x, max(tsz.x - 1, 0));\n"
    "    ivec2 p = clamp(ivec2(floor(w_uv * vec2(tsz))), ivec2(0), max(tsz - ivec2(1), ivec2(0)));\n"
    "    ivec3 c = ivec3(round(texelFetch(u_win98, p, 0).rgb * 255.0));\n"
    "    bool hit = false;\n"
    "    float lx_mod = 0.0;\n"
    "    float ly_mod = 0.0;\n"
    "    if (is_even(c)) {\n"
    "        if (p.x < max_x) {\n"
    "            ivec3 cR = ivec3(round(texelFetch(u_win98, p + ivec2(1, 0), 0).rgb * 255.0));\n"
    "            if (is_odd(cR)) {\n"
    "                ivec2 d = decode_odd(cR);\n"
    "                hit = true;\n"
    "                lx_mod = float(d.x * 2);\n"
    "                ly_mod = float(d.y);\n"
    "            }\n"
    "        }\n"
    "        if (!hit && p.x > min_x) {\n"
    "            ivec3 cL = ivec3(round(texelFetch(u_win98, p - ivec2(1, 0), 0).rgb * 255.0));\n"
    "            if (is_odd(cL)) {\n"
    "                ivec2 d = decode_odd(cL);\n"
    "                hit = true;\n"
    "                lx_mod = mod(float(d.x * 2 + 2), 128.0);\n"
    "                ly_mod = float(d.y);\n"
    "            }\n"
    "        }\n"
    "    } else if (is_odd(c)) {\n"
    "        bool pair_ok = false;\n"
    "        bool other_slot_left = false;\n"
    "        if (p.x > min_x) {\n"
    "            ivec3 cL = ivec3(round(texelFetch(u_win98, p - ivec2(1, 0), 0).rgb * 255.0));\n"
    "            if (is_even(cL)) pair_ok = true;\n"
    "            else if (cL.r == 1 && cL.g == 2 && cL.b >= 3 && cL.b <= 14) other_slot_left = true;\n"
    "        }\n"
    "        if (!pair_ok && !other_slot_left && p.x < max_x) {\n"
    "            ivec3 cR = ivec3(round(texelFetch(u_win98, p + ivec2(1, 0), 0).rgb * 255.0));\n"
    "            if (is_even(cR)) pair_ok = true;\n"
    "        }\n"
    "        if (pair_ok) {\n"
    "            ivec2 d = decode_odd(c);\n"
    "            hit = true;\n"
    "            lx_mod = float(d.x * 2 + 1);\n"
    "            ly_mod = float(d.y);\n"
    "        }\n"
    "    }\n"
    "    if (!hit) {\n"
    "        discard;\n"
    "    }\n"
    "    float est_lx = floor(guest_px.x) - u_slot_rect.x;\n"
    "    float est_ly = floor(guest_px.y) - u_slot_rect.y;\n"
    "    float dlx = mod(lx_mod - est_lx + 64.0, 128.0) - 64.0;\n"
    "    float dly = mod(ly_mod - est_ly + 64.0, 128.0) - 64.0;\n"
    "    vec2 local = vec2(est_lx + dlx + fract(guest_px.x),\n"
    "                      est_ly + dly + fract(guest_px.y));\n"
    "    vec2 puv = clamp(local / denom, vec2(0.0), vec2(1.0));\n"
    "    vec2 uv = clamp(u_slot_uv_rect.xy + puv * u_slot_uv_rect.zw, uv_min, uv_max);\n"
    "    vec4 s = texture(u_slot, uv);\n"
    "    fragColor = vec4(s.rgb, 1.0);\n"
    "}\n";

static const char *k_frag_cursor_src =
    "#version 300 es\n"
    "precision highp float;\n"
    "in vec2 v_uv;\n"
    "out vec4 fragColor;\n"
    "uniform sampler2D u_cur;\n"
    "void main() {\n"
    "    fragColor = texture(u_cur, v_uv);\n"
    "}\n";

/* ============================================================================
 * Refcounting & Viewport Helpers
 * ============================================================================ */
static wl_sync_timeline_t *sync_tl_ref(wl_sync_timeline_t *tl) {
    if (!tl) return NULL;
    __atomic_add_fetch(&tl->refcnt, 1, __ATOMIC_RELAXED);
    return tl;
}

static void sync_tl_unref(wl_sync_timeline_t *tl) {
    if (!tl) return;
    if (__atomic_sub_fetch(&tl->refcnt, 1, __ATOMIC_ACQ_REL) == 0) {
        if (g_comp.drm_fd >= 0 && tl->handle) {
            drmSyncobjDestroy(g_comp.drm_fd, tl->handle);
        }
        free(tl);
    }
}

static void sync_tl_unref_cb(void *ctx) {
    sync_tl_unref((wl_sync_timeline_t *)ctx);
}

static void dmabuf_unref_locked(compositor_t *c, wl_dmabuf_buf_t *b) {
    if (!b) return;
    b->refcnt--;
    if (b->refcnt <= 0) {
        b->next_retired = c->retired_dmabufs;
        c->retired_dmabufs = b;
        pthread_cond_signal(&c->cond);
    }
}

/* Main Thread: acquire Wayland client-ownership lock + memory ref on a DMA-BUF */
static void dmabuf_lock_mt(compositor_t *c, wl_dmabuf_buf_t *db) {
    if (!db) return;
    pthread_mutex_lock(&c->lock);
    db->refcnt++;
    db->active_locks++;
    pthread_mutex_unlock(&c->lock);
}

/* Main Thread: release Wayland client-ownership lock + memory ref on a DMA-BUF.
 * When active_locks hits 0: sends wl_buffer.release if resource is still alive.
 * Per-commit explicit sync mergers live on portal_slot_t/wl_surf_state_t (never aliased across re-attaches!). */
static bool dmabuf_unlock_mt(compositor_t *c, wl_dmabuf_buf_t *db) {
    if (!db) return false;
    struct wl_resource *rel_res = NULL;

    pthread_mutex_lock(&c->lock);
    if (db->active_locks > 0) {
        db->active_locks--;
    }
    if (db->active_locks == 0) {
        rel_res = db->resource;
    }
    dmabuf_unref_locked(c, db);
    pthread_mutex_unlock(&c->lock);

    if (rel_res) {
        wl_buffer_send_release(rel_res);
        return true;
    }
    return false;
}

static void compute_slot_viewport(uint32_t buf_w, uint32_t buf_h, int32_t scale,
                                  bool has_src, double sx, double sy, double sw, double sh,
                                  bool has_dst, int32_t dw, int32_t dh,
                                  uint32_t *out_surf_w, uint32_t *out_surf_h,
                                  float *out_uv_x, float *out_uv_y,
                                  float *out_uv_w, float *out_uv_h) {
    if (scale <= 0) scale = 1;
    double eff_w = (buf_w > 0u) ? ((double)buf_w / (double)scale) : 1.0;
    double eff_h = (buf_h > 0u) ? ((double)buf_h / (double)scale) : 1.0;
    if (eff_w < 1.0) eff_w = 1.0;
    if (eff_h < 1.0) eff_h = 1.0;

    if (has_src && buf_w > 0u && buf_h > 0u) {
        *out_uv_x = (float)(sx / eff_w);
        *out_uv_y = (float)(sy / eff_h);
        *out_uv_w = (float)(sw / eff_w);
        *out_uv_h = (float)(sh / eff_h);
    } else {
        *out_uv_x = 0.0f;
        *out_uv_y = 0.0f;
        *out_uv_w = 1.0f;
        *out_uv_h = 1.0f;
    }

    if (has_dst && dw > 0 && dh > 0) {
        *out_surf_w = (uint32_t)dw;
        *out_surf_h = (uint32_t)dh;
    } else if (has_src && sw >= 1.0 && sh >= 1.0) {
        *out_surf_w = (uint32_t)llround(sw);
        *out_surf_h = (uint32_t)llround(sh);
    } else {
        *out_surf_w = (buf_w > 0u) ? (uint32_t)llround(eff_w) : 0u;
        *out_surf_h = (buf_h > 0u) ? (uint32_t)llround(eff_h) : 0u;
    }
}

/* ============================================================================
 * Wave 5 IVSHMEM v2 Strict Single-Writer Reader (C11 Acquire + 64x PAUSE Retry)
 * ============================================================================ */
typedef enum shm_v2_res {
    SHM_V2_UNAVAILABLE = 0,
    SHM_V2_OK,
    SHM_V2_INACTIVE,
    SHM_V2_CLEARED,
    SHM_V2_MISMATCH,
    SHM_V2_CONTENDED,
} shm_v2_res_t;

typedef struct shm_slot_v2 {
    uint32_t           epoch;
    int16_t            x, y;
    uint16_t           w, h;
    bool               visible;
    bool               focused;
    bool               is_popup;
    uint32_t           flags;
    uint16_t           z_order;
    uint8_t            clip_count;
    bool               clip_overflow;
    stage3_clip_rect_t clips[STAGE3_MAX_CLIP_RECTS];
} shm_slot_v2_t;

static inline void cpu_relax_pause(void) {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}

static inline bool s3_shm_v2_ready(const compositor_t *c) {
    if (!c || !c->s3_shm) return false;
    uint32_t magic = __atomic_load_n(&c->s3_shm->magic, __ATOMIC_ACQUIRE);
    uint32_t ver   = __atomic_load_n(&c->s3_shm->version, __ATOMIC_ACQUIRE);
    return (magic == STAGE3_SHM_MAGIC && ver == STAGE3_SHM_VERSION);
}

static shm_v2_res_t read_shm_slot_v2(const compositor_t *c, unsigned i,
                                     uint32_t expected_epoch,
                                     shm_slot_v2_t *out,
                                     bool read_clips) {
    if (!s3_shm_v2_ready(c) || i >= STAGE3_MAX_SLOTS) return SHM_V2_UNAVAILABLE;
    const stage3_shm_slot_t *shs = &c->s3_shm->slots[i];
    for (int tries = 0; tries < 64; tries++) {
        uint32_t s1 = __atomic_load_n(&shs->seq, __ATOMIC_ACQUIRE);
        if (s1 == 0u) return SHM_V2_UNAVAILABLE;
        if ((s1 & 1u) != 0u) {
            cpu_relax_pause();
            continue;
        }
        uint32_t ep  = __atomic_load_n(&shs->epoch,         __ATOMIC_RELAXED);
        int16_t  sx  = __atomic_load_n(&shs->x,             __ATOMIC_RELAXED);
        int16_t  sy  = __atomic_load_n(&shs->y,             __ATOMIC_RELAXED);
        uint16_t sw  = __atomic_load_n(&shs->w,             __ATOMIC_RELAXED);
        uint16_t sh  = __atomic_load_n(&shs->h,             __ATOMIC_RELAXED);
        uint8_t  vis = __atomic_load_n(&shs->visible,       __ATOMIC_RELAXED);
        uint8_t  foc = __atomic_load_n(&shs->focused,       __ATOMIC_RELAXED);
        uint8_t  pop = __atomic_load_n(&shs->is_popup,      __ATOMIC_RELAXED);
        uint8_t  act = __atomic_load_n(&shs->active,        __ATOMIC_RELAXED);
        uint32_t flg = __atomic_load_n(&shs->flags,         __ATOMIC_RELAXED);
        uint16_t zo  = __atomic_load_n(&shs->z_order,       __ATOMIC_RELAXED);
        uint8_t  cc  = __atomic_load_n(&shs->clip_count,    __ATOMIC_RELAXED);
        uint8_t  cov = __atomic_load_n(&shs->clip_overflow, __ATOMIC_RELAXED);

        stage3_clip_rect_t tmp_clips[STAGE3_MAX_CLIP_RECTS];
        bool bad_cc = (cc > STAGE3_MAX_CLIP_RECTS);
        uint8_t ncopy = 0u;
        if (read_clips && out && act != 0u && ep != 0u &&
            (expected_epoch == 0u || ep == expected_epoch) &&
            (flg & S3SHM_CLIP_VALID) != 0u && cov == 0u && !bad_cc && cc > 0u) {
            ncopy = cc;
            for (uint8_t k = 0u; k < ncopy; k++) {
                tmp_clips[k].x0 = __atomic_load_n(&shs->clips[k].x0, __ATOMIC_RELAXED);
                tmp_clips[k].y0 = __atomic_load_n(&shs->clips[k].y0, __ATOMIC_RELAXED);
                tmp_clips[k].x1 = __atomic_load_n(&shs->clips[k].x1, __ATOMIC_RELAXED);
                tmp_clips[k].y1 = __atomic_load_n(&shs->clips[k].y1, __ATOMIC_RELAXED);
            }
        }

        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s2 = __atomic_load_n(&shs->seq, __ATOMIC_RELAXED);
        if (s2 == s1) {
            if (expected_epoch != 0u && ep == expected_epoch && act == 0u) {
                return SHM_V2_INACTIVE;
            }
            if (act == 0u && ep == 0u) {
                return SHM_V2_CLEARED;
            }
            if (act == 0u || ep == 0u || (expected_epoch != 0u && ep != expected_epoch)) {
                return SHM_V2_MISMATCH;
            }
            if (out) {
                out->epoch         = ep;
                out->x             = sx;
                out->y             = sy;
                out->w             = sw;
                out->h             = sh;
                out->visible       = (vis != 0u);
                out->focused       = (foc != 0u);
                out->is_popup      = (pop != 0u);
                out->flags         = flg;
                out->z_order       = zo;
                out->clip_overflow = (cov != 0u) || bad_cc;
                out->clip_count    = out->clip_overflow ? 0u : cc;
                if (ncopy > 0u) {
                    memcpy(out->clips, tmp_clips, (size_t)ncopy * sizeof(stage3_clip_rect_t));
                }
            }
            return SHM_V2_OK;
        }
        cpu_relax_pause();
    }
    return SHM_V2_CONTENDED;
}

static bool read_shm_workarea(const compositor_t *c, int *ol, int *ot, int *or_, int *ob) {
    if (!s3_shm_v2_ready(c)) return false;
    const stage3_shm_page_t *pg = c->s3_shm;
    for (int tries = 0; tries < 64; tries++) {
        uint32_t s1 = __atomic_load_n(&pg->wa_seq, __ATOMIC_ACQUIRE);
        if (s1 == 0u) return false;
        if ((s1 & 1u) != 0u) {
            cpu_relax_pause();
            continue;
        }
        int16_t wl = __atomic_load_n(&pg->wa_left,   __ATOMIC_RELAXED);
        int16_t wt = __atomic_load_n(&pg->wa_top,    __ATOMIC_RELAXED);
        int16_t wr = __atomic_load_n(&pg->wa_right,  __ATOMIC_RELAXED);
        int16_t wb = __atomic_load_n(&pg->wa_bottom, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s2 = __atomic_load_n(&pg->wa_seq, __ATOMIC_RELAXED);
        if (s2 == s1) {
            if (wr <= wl || wb <= wt) return false;
            if (ol)  *ol  = (int)wl;
            if (ot)  *ot  = (int)wt;
            if (or_) *or_ = (int)wr;
            if (ob)  *ob  = (int)wb;
            return true;
        }
        cpu_relax_pause();
    }
    return false;
}

/* Latch all active Stage-3 IVSHMEM v2 rects/clips atomically when UpdateDMABUF arrives */
static bool latch_shm_rects_locked(compositor_t *c) {
    if (!s3_shm_v2_ready(c)) return false;
    bool any_moved = false;
    uint32_t clamp_gw = c->win98_rt_w ? c->win98_rt_w : c->win98_w;
    uint32_t clamp_gh = c->win98_rt_h ? c->win98_rt_h : c->win98_h;
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        portal_slot_t *sl = &c->slots[i];
        if (!sl->attached) {
            sl->shm_latched = false;
            continue;
        }
        shm_slot_v2_t sv;
        shm_v2_res_t rc = read_shm_slot_v2(c, i, sl->epoch, &sv, true);
        if (rc == SHM_V2_OK) {
            if ((sv.flags & S3SHM_FULLSCREEN) && clamp_gw > 0u && clamp_gh > 0u &&
                sv.x <= 0 && sv.y <= 0 &&
                (int)sv.x + (int)sv.w >= (int)clamp_gw &&
                (int)sv.y + (int)sv.h >= (int)clamp_gh) {
                sv.x = 0;
                sv.y = 0;
                sv.w = (uint16_t)clamp_gw;
                sv.h = (uint16_t)clamp_gh;
            }
            bool clips_changed = (sv.clip_count != sl->shm_lclip_count ||
                                  sv.clip_overflow != sl->shm_lclip_overflow);
            if (!clips_changed && sv.clip_count > 0u) {
                clips_changed = (memcmp(sv.clips, sl->shm_lclips,
                                        (size_t)sv.clip_count * sizeof(stage3_clip_rect_t)) != 0);
            }
            if (!sl->shm_latched || sv.x != sl->shm_lx || sv.y != sl->shm_ly ||
                sv.w != sl->shm_lw || sv.h != sl->shm_lh || sv.visible != sl->shm_lvis ||
                sv.focused != sl->shm_lfoc || sv.is_popup != sl->shm_lpop ||
                sv.flags != sl->shm_lflags || sv.z_order != sl->shm_lz_order || clips_changed) {
                any_moved = true;
            }
            sl->shm_lx             = sv.x;
            sl->shm_ly             = sv.y;
            sl->shm_lw             = sv.w;
            sl->shm_lh             = sv.h;
            sl->shm_lvis           = sv.visible;
            sl->shm_lfoc           = sv.focused;
            sl->shm_lpop           = sv.is_popup;
            sl->shm_lflags         = sv.flags;
            sl->shm_lz_order       = sv.z_order;
            sl->shm_lclip_count    = sv.clip_count;
            sl->shm_lclip_overflow = sv.clip_overflow;
            if (sv.clip_count > 0u) {
                memcpy(sl->shm_lclips, sv.clips, (size_t)sv.clip_count * sizeof(stage3_clip_rect_t));
            }
            sl->shm_latched        = true;
        } else if (rc == SHM_V2_INACTIVE || (rc == SHM_V2_CLEARED && sl->shm_latched)) {
            if (sl->shm_latched && sl->shm_lvis) {
                sl->shm_lvis = false;
                any_moved = true;
            }
        }
        /* On SHM_V2_CONTENDED: keep previous latched IVSHMEM state intact! */
    }
    return any_moved;
}

static void pending_win98_dmabuf_clear(pending_win98_dmabuf_t *p) {
    if (!p->valid) return;
    for (int i = 0; i < 4; i++) {
        if (p->fd[i] >= 0) {
            close(p->fd[i]);
            p->fd[i] = -1;
        }
    }
    p->valid = false;
}

/* CIRNO-9 BIOS scaling mode (set once in main() before threads start):
 * 0 = aspect (4:3 / aspect-fit), 1 = integer (pixel-exact), 2 = stretch, 3 = center (1:1) */
static int g_scale_mode = 0;

static void compute_viewport_dims(int ww, int wh, int gw, int gh,
                                  int *ox, int *oy, int *ow, int *oh) {
    if (gw <= 0) gw = 1024;
    if (gh <= 0) gh = 768;
    if (ww <= 0) ww = 1024;
    if (wh <= 0) wh = 768;

    int dw = ww, dh = wh;
    if (g_scale_mode == 2) {
        /* Stretch fullscreen */
        dw = ww;
        dh = wh;
    } else if (g_scale_mode == 3 && gw <= ww && gh <= wh) {
        /* 1:1 unscaled centered */
        dw = gw;
        dh = gh;
    } else if (g_scale_mode == 1 && ww >= gw && wh >= gh) {
        /* Integer pixel-exact multiple */
        int kx = ww / gw;
        int ky = wh / gh;
        int k  = (kx < ky) ? kx : ky;
        if (k < 1) k = 1;
        dw = gw * k;
        dh = gh * k;
    } else {
        /* Aspect-Fit (default, or fallback if guest exceeds monitor in integer/center) */
        double sx = (double)ww / (double)gw;
        double sy = (double)wh / (double)gh;
        double s  = sx < sy ? sx : sy;
        dw = (int)(gw * s + 0.5);
        dh = (int)(gh * s + 0.5);
    }
    if (dw > ww) dw = ww;
    if (dh > wh) dh = wh;
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    *ox = (ww - dw) / 2;
    *oy = (wh - dh) / 2;
    *ow = dw;
    *oh = dh;
}

/* ============================================================================
 * Render-Thread-Only EGL / GLES3 Helpers
 * ============================================================================ */
static GLuint compile_shader(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(s, sizeof(log), NULL, log);
        fprintf(stderr, "[win98-compositor] Shader compile error: %s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static EGLImageKHR import_dmabuf_egl(compositor_t *c,
                                     uint32_t width, uint32_t height,
                                     uint32_t fourcc, int num_planes,
                                     const int *fds, const uint32_t *offsets,
                                     const uint32_t *strides, const uint64_t *modifiers) {
    if (!c->has_dmabuf_import || !c->eglCreateImageKHR || num_planes < 1 || num_planes > 4) {
        return EGL_NO_IMAGE_KHR;
    }

    if (!c->has_dmabuf_modifiers) {
        for (int p = 0; p < num_planes; p++) {
            if (modifiers[p] != DRM_FORMAT_MOD_INVALID &&
                modifiers[p] != DRM_FORMAT_MOD_LINEAR) {
                fprintf(stderr, "[win98-compositor] Rejecting DMA-BUF explicit modifier 0x%llx (EGL lacks EGL_EXT_image_dma_buf_import_modifiers)\n",
                        (unsigned long long)modifiers[p]);
                return EGL_NO_IMAGE_KHR;
            }
        }
    }

    static const EGLint k_fd_attr[4]     = {
        EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE1_FD_EXT,
        EGL_DMA_BUF_PLANE2_FD_EXT, EGL_DMA_BUF_PLANE3_FD_EXT
    };
    static const EGLint k_off_attr[4]    = {
        EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT,
        EGL_DMA_BUF_PLANE2_OFFSET_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT
    };
    static const EGLint k_pitch_attr[4]  = {
        EGL_DMA_BUF_PLANE0_PITCH_EXT, EGL_DMA_BUF_PLANE1_PITCH_EXT,
        EGL_DMA_BUF_PLANE2_PITCH_EXT, EGL_DMA_BUF_PLANE3_PITCH_EXT
    };
    static const EGLint k_mod_lo_attr[4] = {
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT,
        EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT
    };
    static const EGLint k_mod_hi_attr[4] = {
        EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT,
        EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT
    };

    EGLint attribs[64];
    int n = 0;
    attribs[n++] = EGL_WIDTH;
    attribs[n++] = (EGLint)width;
    attribs[n++] = EGL_HEIGHT;
    attribs[n++] = (EGLint)height;
    attribs[n++] = EGL_LINUX_DRM_FOURCC_EXT;
    attribs[n++] = (EGLint)fourcc;

    for (int i = 0; i < num_planes; i++) {
        attribs[n++] = k_fd_attr[i];     attribs[n++] = fds[i];
        attribs[n++] = k_off_attr[i];    attribs[n++] = (EGLint)offsets[i];
        attribs[n++] = k_pitch_attr[i];  attribs[n++] = (EGLint)strides[i];
        if (c->has_dmabuf_modifiers && modifiers[i] != DRM_FORMAT_MOD_INVALID) {
            attribs[n++] = k_mod_lo_attr[i]; attribs[n++] = (EGLint)(modifiers[i] & 0xFFFFFFFFu);
            attribs[n++] = k_mod_hi_attr[i]; attribs[n++] = (EGLint)(modifiers[i] >> 32);
        }
    }
    attribs[n++] = EGL_IMAGE_PRESERVED_KHR;
    attribs[n++] = EGL_TRUE;
    attribs[n++] = EGL_NONE;

    EGLImageKHR img = c->eglCreateImageKHR(c->egl_dpy, EGL_NO_CONTEXT,
                                           EGL_LINUX_DMA_BUF_EXT, NULL, attribs);
    if (img == EGL_NO_IMAGE_KHR) {
        fprintf(stderr, "[win98-compositor] eglCreateImageKHR failed (err=0x%x, %ux%u fourcc=0x%x planes=%d mod=0x%llx)\n",
                eglGetError(), width, height, fourcc, num_planes,
                (unsigned long long)modifiers[0]);
    }
    return img;
}

static GLuint link_program_rt(GLuint vs, const char *frag_src, const char *label) {
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, frag_src);
    if (!fs) return 0;
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(prog, sizeof(log), NULL, log);
        fprintf(stderr, "[win98-compositor] Shader link error (%s): %s\n", label, log);
        glDeleteProgram(prog);
        return 0;
    }
    return prog;
}

static void set_tex_linear_clamp_rt(GLuint tex) {
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

static void set_win98_tex_filter_clamp_rt(GLuint tex) {
    GLint filt = (g_scale_mode == 1 || g_scale_mode == 3) ? GL_NEAREST : GL_LINEAR;
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filt);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filt);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

static void bind_egl_image_to_tex(compositor_t *c, GLuint tex, EGLImageKHR img) {
    glBindTexture(GL_TEXTURE_2D, tex);
    c->glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, (GLeglImageOES)img);
}

static void win98_release_egl_img_rt(compositor_t *c) {
    if (c->win98_egl_img != EGL_NO_IMAGE_KHR && c->eglDestroyImageKHR) {
        c->eglDestroyImageKHR(c->egl_dpy, c->win98_egl_img);
        c->win98_egl_img = EGL_NO_IMAGE_KHR;
    }
    c->win98_is_dmabuf = false;
    c->win98_src_fbo_tex = 0;
    c->win98_fbo_complete = false;
}

static void free_retired_dmabufs_rt(compositor_t *c, wl_dmabuf_buf_t *list) {
    while (list) {
        wl_dmabuf_buf_t *next = list->next_retired;
        if (list->gl_tex) {
            glDeleteTextures(1, &list->gl_tex);
        }
        if (list->egl_img != EGL_NO_IMAGE_KHR && c->eglDestroyImageKHR) {
            c->eglDestroyImageKHR(c->egl_dpy, list->egl_img);
        }
        for (int i = 0; i < list->num_planes; i++) {
            if (list->fd[i] >= 0) close(list->fd[i]);
        }
        free(list);
        list = next;
    }
}

static bool dmabuf_table_has_mod(const dmabuf_fmt_entry_t *entries, size_t start, size_t end, uint64_t mod) {
    for (size_t k = start; k < end; k++) {
        if (entries[k].modifier == mod) return true;
    }
    return false;
}

static void build_dmabuf_format_table_rt(compositor_t *c) {
    static const uint32_t k_probe_fmts[] = {
        DRM_FORMAT_XRGB8888,
        DRM_FORMAT_ARGB8888,
        DRM_FORMAT_XBGR8888,
        DRM_FORMAT_ABGR8888,
        DRM_FORMAT_RGB565,
        DRM_FORMAT_XRGB2101010,
        DRM_FORMAT_ARGB2101010,
    };
    const size_t n_probe = sizeof(k_probe_fmts) / sizeof(k_probe_fmts[0]);

    EGLint egl_fmts[256];
    EGLint n_egl_fmts = 0;
    bool have_egl_fmt_list = false;
    if (c->has_dmabuf_modifiers && c->eglQueryDmaBufFormatsEXT) {
        EGLint total = 0;
        if (c->eglQueryDmaBufFormatsEXT(c->egl_dpy, 0, NULL, &total) && total > 0) {
            if (total > 256) total = 256;
            if (c->eglQueryDmaBufFormatsEXT(c->egl_dpy, total, egl_fmts, &n_egl_fmts) && n_egl_fmts > 0) {
                have_egl_fmt_list = true;
            }
        }
    }

    size_t n = 0;
    for (size_t fi = 0; fi < n_probe; fi++) {
        uint32_t f = k_probe_fmts[fi];
        if (have_egl_fmt_list) {
            bool supported = false;
            for (EGLint ef = 0; ef < n_egl_fmts; ef++) {
                if ((uint32_t)egl_fmts[ef] == f) {
                    supported = true;
                    break;
                }
            }
            if (!supported) continue;
        }

        size_t fmt_start = n;
        bool queried_any_mod = false;
        bool egl_mod_query_ok = false;
        if (c->has_dmabuf_modifiers && c->eglQueryDmaBufModifiersEXT) {
            EGLint count = 0;
            if (c->eglQueryDmaBufModifiersEXT(c->egl_dpy, (EGLint)f, 0, NULL, NULL, &count) &&
                count > 0) {
                if (count > 128) count = 128;
                EGLuint64KHR mods[128];
                EGLBoolean ext[128];
                if (c->eglQueryDmaBufModifiersEXT(c->egl_dpy, (EGLint)f, count, mods, ext, &count)) {
                    egl_mod_query_ok = true;
                    for (EGLint m = 0; m < count && n < (DMABUF_MAX_TABLE_ENTRIES - 2u); m++) {
                        /* Skip external_only modifiers (e.g. AMD/Intel DCC/CCS) because our
                         * chroma-key shader samples GL_TEXTURE_2D (sampler2D)! */
                        if (ext[m] == EGL_TRUE) continue;
                        if (dmabuf_table_has_mod(c->dmabuf_entries, fmt_start, n, mods[m])) continue;
                        c->dmabuf_entries[n].format   = f;
                        c->dmabuf_entries[n].pad      = 0;
                        c->dmabuf_entries[n].modifier = mods[m];
                        n++;
                        queried_any_mod = true;
                    }
                }
            }
        }

        /* Without eglQueryDmaBufFormatsEXT, only keep extra formats if EGL returned modifiers */
        if (!have_egl_fmt_list && !queried_any_mod &&
            f != DRM_FORMAT_XRGB8888 && f != DRM_FORMAT_ARGB8888) {
            continue;
        }

        /* Only synthesize DRM_FORMAT_MOD_LINEAR when EGL modifier query was unavailable or empty */
        if (!egl_mod_query_ok && !queried_any_mod && n < DMABUF_MAX_TABLE_ENTRIES &&
            !dmabuf_table_has_mod(c->dmabuf_entries, fmt_start, n, DRM_FORMAT_MOD_LINEAR)) {
            c->dmabuf_entries[n].format   = f;
            c->dmabuf_entries[n].pad      = 0;
            c->dmabuf_entries[n].modifier = DRM_FORMAT_MOD_LINEAR;
            n++;
        }
        if (n < DMABUF_MAX_TABLE_ENTRIES &&
            !dmabuf_table_has_mod(c->dmabuf_entries, fmt_start, n, DRM_FORMAT_MOD_INVALID)) {
            c->dmabuf_entries[n].format   = f;
            c->dmabuf_entries[n].pad      = 0;
            c->dmabuf_entries[n].modifier = DRM_FORMAT_MOD_INVALID;
            n++;
        }
    }

    c->dmabuf_entry_count = n;

    int fd = memfd_create("win98-dmabuf-fmts", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) {
        fd = memfd_create("win98-dmabuf-fmts", MFD_CLOEXEC);
    }
    if (fd >= 0 && n > 0) {
        size_t sz = n * sizeof(dmabuf_fmt_entry_t);
        if (ftruncate(fd, (off_t)sz) == 0) {
            void *p = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (p != MAP_FAILED) {
                memcpy(p, c->dmabuf_entries, sz);
                munmap(p, sz);
                /* Seal memfd immutable so no Wayland client can corrupt or truncate the table */
                (void)fcntl(fd, F_ADD_SEALS,
                            F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL);
                c->dmabuf_table_fd      = fd;
                c->dmabuf_table_size    = (uint32_t)sz;
                c->dmabuf_tranche_count = n;
                for (size_t i = 0; i < n; i++) c->dmabuf_tranche_indices[i] = (uint16_t)i;
                fprintf(stderr, "[win98-compositor] Built sealed zwp_linux_dmabuf_v1 v4 format table (%zu non-external format/modifier pairs)\n", n);
                return;
            }
        }
        close(fd);
    }
    c->dmabuf_table_fd = -1;
}

/* ============================================================================
 * Render-Thread-Only XPresent Hardware VBlank Sync (Zero NVIDIA Swap Queue!)
 * ============================================================================ */
typedef struct { uint32_t sequence; } win98_xcb_cookie_t;
typedef void *(*pfn_xcb_connect_t)(const char *, int *);
typedef void  (*pfn_xcb_disconnect_t)(void *);
typedef int   (*pfn_xcb_conn_err_t)(void *);
typedef uint32_t (*pfn_xcb_gen_id_t)(void *);
typedef int   (*pfn_xcb_get_fd_t)(void *);
typedef int   (*pfn_xcb_flush_t)(void *);
typedef void *(*pfn_xcb_poll_ev_t)(void *);
typedef win98_xcb_cookie_t (*pfn_xcb_pres_sel_t)(void *, uint32_t, uint32_t, uint32_t);
typedef win98_xcb_cookie_t (*pfn_xcb_pres_msc_t)(void *, uint32_t, uint32_t, uint64_t, uint64_t, uint64_t);

static struct {
    pfn_xcb_connect_t  connect;
    pfn_xcb_disconnect_t disconnect;
    pfn_xcb_conn_err_t conn_err;
    pfn_xcb_gen_id_t   gen_id;
    pfn_xcb_get_fd_t   get_fd;
    pfn_xcb_flush_t    flush;
    pfn_xcb_poll_ev_t  poll_ev;
    pfn_xcb_pres_sel_t pres_sel;
    pfn_xcb_pres_msc_t pres_msc;
} g_xcb;

static bool vblank_wait_msc_rt(compositor_t *c, uint64_t target_msc, uint64_t divisor,
                               uint64_t *out_msc, uint64_t *out_ust, int timeout_ms) {
    if (!c->vblank_ready || !c->vblank_xcb || c->vblank_fd < 0) return false;
    if (g_xcb.conn_err(c->vblank_xcb)) {
        c->vblank_ready = false;
        c->vblank_synced = false;
        return false;
    }
    uint32_t ser = ++c->vblank_serial;
    if (ser == 0u) ser = ++c->vblank_serial;
    g_xcb.pres_msc(c->vblank_xcb, (uint32_t)c->xwin, ser, target_msc, divisor, 0ULL);
    g_xcb.flush(c->vblank_xcb);

    uint64_t deadline = now_us() + (uint64_t)timeout_ms * 1000ULL;
    for (;;) {
        void *ev = NULL;
        while ((ev = g_xcb.poll_ev(c->vblank_xcb)) != NULL) {
            const uint8_t *raw = (const uint8_t *)ev;
            uint8_t rt = raw[0] & 0x7Fu;
            if (rt == 35u) { /* XCB_GE_GENERIC */
                uint16_t evtype = 0;
                uint8_t  kind   = raw[10];
                uint32_t ev_ser = 0;
                memcpy(&evtype, raw + 8, sizeof(evtype));
                memcpy(&ev_ser, raw + 20, sizeof(ev_ser));
                if (evtype == 1u && kind == 0u /* XCB_PRESENT_COMPLETE_KIND_PIXMAP */) {
                    uint8_t pmode = raw[11];
                    if (!c->vblank_logged_present_mode || pmode != c->vblank_last_present_mode) {
                        const char *mstr = (pmode == 1u) ? "FLIP (KMS direct pageflip)" :
                                           (pmode == 0u) ? "COPY" :
                                           (pmode == 2u) ? "SKIP" :
                                           (pmode == 3u) ? "SUBOPTIMAL_COPY" : "UNKNOWN";
                        fprintf(stderr, "[win98-compositor] XPresent mode -> %s (mode=%u)\n", mstr, (unsigned)pmode);
                        c->vblank_last_present_mode   = pmode;
                        c->vblank_logged_present_mode = true;
                    }
                } else if (evtype == 1u && kind == 1u /* XCB_PRESENT_COMPLETE_KIND_NOTIFY_MSC */ &&
                    ev_ser == ser) {
                    uint64_t ust = 0, msc = 0;
                    memcpy(&ust, raw + 24, sizeof(ust));
                    memcpy(&msc, raw + 36, sizeof(msc)); /* byte 32 is libxcb full_sequence */
                    free(ev);
                    if (out_msc) *out_msc = msc;
                    if (out_ust) *out_ust = ust;
                    return true;
                }
            }
            free(ev);
        }
        uint64_t now = now_us();
        if (now >= deadline) return false;
        int rem_ms = (int)((deadline - now + 999ULL) / 1000ULL);
        if (rem_ms < 1) rem_ms = 1;
        struct pollfd pfd = { .fd = c->vblank_fd, .events = POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, rem_ms);
        if (pr <= 0 && errno != EINTR) {
            return false;
        }
    }
}

static void vblank_record_sample_rt(compositor_t *c, uint64_t msc, uint64_t ust,
                                    uint64_t vb_now, bool waited_for_vblank) {
    if (ust == 0ULL) return;
    /* Linux DRM drm_crtc_vblank_count_and_time() reports CLOCK_MONOTONIC us.
     * Verify clock-domain match before anchoring directly to hardware ust
     * (allowing up to 5 ms forward scanline-prediction slack). */
    bool ust_is_mono = (vb_now >= ust && (vb_now - ust) < 250000ULL) ||
                       (ust > vb_now && (ust - vb_now) < 5000ULL);
    if (c->vblank_synced && msc > c->vblank_last_msc && ust > c->vblank_last_ust) {
        uint64_t dmsc = msc - c->vblank_last_msc;
        if (dmsc <= 8ULL) {
            uint64_t d = (ust - c->vblank_last_ust) / dmsc;
            if (d >= 2500ULL && d <= 33333ULL) {
                c->vblank_period_us = (c->vblank_period_us * 3ULL + d) / 4ULL;
            }
        }
    }
    if (!c->vblank_synced || msc >= c->vblank_last_msc) {
        c->vblank_last_msc = msc;
        c->vblank_last_ust = ust;
        if (ust_is_mono) {
            c->vblank_last_us = ust;
            c->vblank_synced  = true;
        } else if (waited_for_vblank) {
            c->vblank_last_us = vb_now;
            c->vblank_synced  = true;
        }
    }
}

static void vblank_init_rt(compositor_t *c) {
    c->vblank_ready = false;
    c->vblank_synced = false;
    c->vblank_fd = -1;
    c->vblank_period_us = 16667ULL;

    if (c->is_nvidia) {
        fprintf(stderr, "[win98-compositor] NVIDIA detected -> disabling XPresent VBlank wait (using eglSwapInterval(1) + adaptive sawtooth late-latch)\n");
        return;
    }

    const char *dis = getenv("WIN98_DISABLE_XPRESENT_SYNC");
    if (dis && strcmp(dis, "1") == 0) return;

    c->xcb_lib  = dlopen("libxcb.so.1", RTLD_LAZY);
    c->pres_lib = dlopen("libxcb-present.so.0", RTLD_LAZY);
    if (!c->xcb_lib || !c->pres_lib) return;

    g_xcb.connect    = (pfn_xcb_connect_t)dlsym(c->xcb_lib, "xcb_connect");
    g_xcb.disconnect = (pfn_xcb_disconnect_t)dlsym(c->xcb_lib, "xcb_disconnect");
    g_xcb.conn_err   = (pfn_xcb_conn_err_t)dlsym(c->xcb_lib, "xcb_connection_has_error");
    g_xcb.gen_id     = (pfn_xcb_gen_id_t)dlsym(c->xcb_lib, "xcb_generate_id");
    g_xcb.get_fd     = (pfn_xcb_get_fd_t)dlsym(c->xcb_lib, "xcb_get_file_descriptor");
    g_xcb.flush      = (pfn_xcb_flush_t)dlsym(c->xcb_lib, "xcb_flush");
    g_xcb.poll_ev    = (pfn_xcb_poll_ev_t)dlsym(c->xcb_lib, "xcb_poll_for_event");
    g_xcb.pres_sel   = (pfn_xcb_pres_sel_t)dlsym(c->pres_lib, "xcb_present_select_input");
    g_xcb.pres_msc   = (pfn_xcb_pres_msc_t)dlsym(c->pres_lib, "xcb_present_notify_msc");
    if (!g_xcb.connect || !g_xcb.disconnect || !g_xcb.conn_err || !g_xcb.gen_id ||
        !g_xcb.get_fd || !g_xcb.flush || !g_xcb.poll_ev || !g_xcb.pres_sel || !g_xcb.pres_msc) {
        return;
    }

    c->vblank_xcb = g_xcb.connect(NULL, NULL);
    if (!c->vblank_xcb || g_xcb.conn_err(c->vblank_xcb)) {
        if (c->vblank_xcb) { g_xcb.disconnect(c->vblank_xcb); c->vblank_xcb = NULL; }
        return;
    }
    c->vblank_fd = g_xcb.get_fd(c->vblank_xcb);
    uint32_t eid = g_xcb.gen_id(c->vblank_xcb);
    g_xcb.pres_sel(c->vblank_xcb, eid, (uint32_t)c->xwin, 2u /* COMPLETE_NOTIFY */);
    g_xcb.flush(c->vblank_xcb);

    c->vblank_ready = true;
    uint64_t msc = 0, ust = 0;
    if (vblank_wait_msc_rt(c, 0ULL, 0ULL, &msc, &ust, 40) && ust > 0ULL) {
        vblank_record_sample_rt(c, msc, ust, now_us(), false);
        fprintf(stderr, "[win98-compositor] XPresent hardware VBlank sync READY (msc=%llu, redzone=%u us, mono_ust=%d)\n",
                (unsigned long long)msc, (unsigned)c->redzone_us, (int)c->vblank_synced);
    } else {
        c->vblank_ready = false;
        g_xcb.disconnect(c->vblank_xcb);
        c->vblank_xcb = NULL;
        c->vblank_fd = -1;
    }
}

static void vblank_cleanup_rt(compositor_t *c) {
    c->vblank_ready = false;
    c->vblank_synced = false;
    if (c->vblank_xcb && g_xcb.disconnect) {
        g_xcb.disconnect(c->vblank_xcb);
        c->vblank_xcb = NULL;
    }
    c->vblank_fd = -1;
    if (c->pres_lib) { dlclose(c->pres_lib); c->pres_lib = NULL; }
    if (c->xcb_lib)  { dlclose(c->xcb_lib);  c->xcb_lib  = NULL; }
}

static bool has_egl_ext(const char *exts, const char *name) {
    if (!exts || !name || !name[0]) return false;
    size_t nlen = strlen(name);
    const char *p = exts;
    while ((p = strstr(p, name)) != NULL) {
        bool ok_l = (p == exts || p[-1] == ' ');
        bool ok_r = (p[nlen] == '\0' || p[nlen] == ' ');
        if (ok_l && ok_r) return true;
        p += nlen;
    }
    return false;
}

static bool init_egl_gl_rt(compositor_t *c) {
    /* EGLDisplay & opaque EGLConfig were selected on c->egl_xdpy before XCreateWindow
     * so c->xwin matches the exact EGL_NATIVE_VISUAL_ID (Direct Flip!). Surface, context,
     * and eglMakeCurrent live strictly on this Render Thread. */
    if (c->egl_dpy == EGL_NO_DISPLAY || c->egl_cfg == NULL) {
        fprintf(stderr, "[win98-compositor] ERROR: EGL display/config not initialized!\n");
        return false;
    }

    bool egl_current = false;
    eglBindAPI(EGL_OPENGL_ES_API);
    const char *exts = eglQueryString(c->egl_dpy, EGL_EXTENSIONS);
    EGLint ctx_prio_val = 0;
    c->egl_ctx = EGL_NO_CONTEXT;
#ifndef EGL_CONTEXT_PRIORITY_LEVEL_IMG
#define EGL_CONTEXT_PRIORITY_LEVEL_IMG  0x3100
#define EGL_CONTEXT_PRIORITY_HIGH_IMG   0x3101
#define EGL_CONTEXT_PRIORITY_MEDIUM_IMG 0x3102
#define EGL_CONTEXT_PRIORITY_LOW_IMG    0x3103
#endif
    if (has_egl_ext(exts, "EGL_IMG_context_priority")) {
        const EGLint hi_attr[] = {
            EGL_CONTEXT_CLIENT_VERSION, 3,
            EGL_CONTEXT_PRIORITY_LEVEL_IMG, EGL_CONTEXT_PRIORITY_HIGH_IMG,
            EGL_NONE
        };
        c->egl_ctx = eglCreateContext(c->egl_dpy, c->egl_cfg, EGL_NO_CONTEXT, hi_attr);
        if (c->egl_ctx != EGL_NO_CONTEXT) {
            eglQueryContext(c->egl_dpy, c->egl_ctx, EGL_CONTEXT_PRIORITY_LEVEL_IMG, &ctx_prio_val);
        }
    }
    if (c->egl_ctx == EGL_NO_CONTEXT) {
        const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
        c->egl_ctx = eglCreateContext(c->egl_dpy, c->egl_cfg, EGL_NO_CONTEXT, ctx_attr);
    }
    c->egl_surf = eglCreateWindowSurface(c->egl_dpy, c->egl_cfg, (EGLNativeWindowType)c->xwin, NULL);
    if (c->egl_ctx == EGL_NO_CONTEXT || c->egl_surf == EGL_NO_SURFACE) {
        fprintf(stderr, "[win98-compositor] ERROR: EGL context/surface creation failed (0x%x)!\n", eglGetError());
        goto fail;
    }
    if (!eglMakeCurrent(c->egl_dpy, c->egl_surf, c->egl_surf, c->egl_ctx)) {
        fprintf(stderr, "[win98-compositor] ERROR: eglMakeCurrent failed (0x%x)!\n", eglGetError());
        goto fail;
    }
    egl_current = true;
    eglSwapInterval(c->egl_dpy, 1);

    const char *gl_vendor  = (const char *)glGetString(GL_VENDOR);
    const char *egl_vendor = eglQueryString(c->egl_dpy, EGL_VENDOR);
    c->is_nvidia = (gl_vendor && strstr(gl_vendor, "NVIDIA") != NULL) ||
                   (egl_vendor && strstr(egl_vendor, "NVIDIA") != NULL);

    if (ctx_prio_val != 0) {
        const char *pn = (ctx_prio_val == EGL_CONTEXT_PRIORITY_HIGH_IMG) ? "HIGH"
                       : (ctx_prio_val == EGL_CONTEXT_PRIORITY_MEDIUM_IMG) ? "MEDIUM"
                       : (ctx_prio_val == EGL_CONTEXT_PRIORITY_LOW_IMG) ? "LOW" : "OTHER";
        fprintf(stderr, "[win98-compositor] EGL context priority: %s (0x%x)\n", pn, (unsigned)ctx_prio_val);
    }
    c->has_dmabuf_import    = has_egl_ext(exts, "EGL_EXT_image_dma_buf_import");
    c->has_dmabuf_modifiers = has_egl_ext(exts, "EGL_EXT_image_dma_buf_import_modifiers");
    c->has_fence_sync       = has_egl_ext(exts, "EGL_KHR_fence_sync");
    c->has_native_fence     = has_egl_ext(exts, "EGL_ANDROID_native_fence_sync");
    c->has_wait_sync        = has_egl_ext(exts, "EGL_KHR_wait_sync");
    c->eglCreateImageKHR    = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    c->eglDestroyImageKHR   = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    c->glEGLImageTargetTexture2DOES = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    c->eglQueryDmaBufFormatsEXT     = (win98_pfn_eglQueryDmaBufFormatsEXT_t)eglGetProcAddress("eglQueryDmaBufFormatsEXT");
    c->eglQueryDmaBufModifiersEXT   = (PFNEGLQUERYDMABUFMODIFIERSEXTPROC)eglGetProcAddress("eglQueryDmaBufModifiersEXT");
    c->eglCreateSyncKHR     = (PFNEGLCREATESYNCKHRPROC)eglGetProcAddress("eglCreateSyncKHR");
    c->eglDestroySyncKHR    = (PFNEGLDESTROYSYNCKHRPROC)eglGetProcAddress("eglDestroySyncKHR");
    c->eglClientWaitSyncKHR = (PFNEGLCLIENTWAITSYNCKHRPROC)eglGetProcAddress("eglClientWaitSyncKHR");
    c->eglWaitSyncKHR       = (PFNEGLWAITSYNCKHRPROC)eglGetProcAddress("eglWaitSyncKHR");
    c->eglDupNativeFenceFDANDROID = (PFNEGLDUPNATIVEFENCEFDANDROIDPROC)eglGetProcAddress("eglDupNativeFenceFDANDROID");

    const char *gl_exts = (const char *)glGetString(GL_EXTENSIONS);
    c->glGenQueriesEXT =
        (win98_pfn_glGenQueriesEXT_t)eglGetProcAddress("glGenQueriesEXT");
    c->glDeleteQueriesEXT =
        (win98_pfn_glDeleteQueriesEXT_t)eglGetProcAddress("glDeleteQueriesEXT");
    c->glBeginQueryEXT =
        (win98_pfn_glBeginQueryEXT_t)eglGetProcAddress("glBeginQueryEXT");
    c->glEndQueryEXT =
        (win98_pfn_glEndQueryEXT_t)eglGetProcAddress("glEndQueryEXT");
    c->glGetQueryObjectuivEXT =
        (win98_pfn_glGetQueryObjectuivEXT_t)eglGetProcAddress("glGetQueryObjectuivEXT");
    c->glGetQueryObjectui64vEXT =
        (win98_pfn_glGetQueryObjectui64vEXT_t)eglGetProcAddress("glGetQueryObjectui64vEXT");
    c->has_timer_query = (has_egl_ext(gl_exts, "GL_EXT_disjoint_timer_query") &&
                          c->glGenQueriesEXT != NULL &&
                          c->glDeleteQueriesEXT != NULL &&
                          c->glBeginQueryEXT != NULL &&
                          c->glEndQueryEXT != NULL &&
                          c->glGetQueryObjectuivEXT != NULL &&
                          c->glGetQueryObjectui64vEXT != NULL);
    c->timer_query_allocated = false;
    c->timer_query_checked   = false;
    if (c->has_timer_query) {
        while (glGetError() != GL_NO_ERROR) {}
        c->glGenQueriesEXT(4, c->timer_queries);
        if (glGetError() != GL_NO_ERROR) {
            fprintf(stderr, "[win98-compositor] WARN: glGenQueriesEXT failed -> disabling GPU timer queries (CPU fallback)\n");
            c->has_timer_query = false;
        } else {
            c->timer_query_allocated = true;
            GLint dummy_dj = 0;
            glGetIntegerv(GL_GPU_DISJOINT_EXT, &dummy_dj);
            while (glGetError() != GL_NO_ERROR) {}
        }
    }

    /* Dynamically discover the exact DRM render node backing our EGLDisplay via EGL_EXT_device_query
     * (critical on multi-GPU hosts such as Intel iGPU + NVIDIA/AMD dGPU!). */
    char rnode_buf[128];
    char dnode_buf[128];
    rnode_buf[0] = '\0';
    dnode_buf[0] = '\0';
    const char *rnode_src = "default";
    {
        const char *cli_exts = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
        if (has_egl_ext(cli_exts, "EGL_EXT_device_query") ||
            has_egl_ext(cli_exts, "EGL_EXT_device_base")) {
            PFNEGLQUERYDISPLAYATTRIBEXTPROC pfnQueryDisplayAttribEXT =
                (PFNEGLQUERYDISPLAYATTRIBEXTPROC)eglGetProcAddress("eglQueryDisplayAttribEXT");
            PFNEGLQUERYDEVICESTRINGEXTPROC pfnQueryDeviceStringEXT =
                (PFNEGLQUERYDEVICESTRINGEXTPROC)eglGetProcAddress("eglQueryDeviceStringEXT");
            if (pfnQueryDisplayAttribEXT && pfnQueryDeviceStringEXT) {
                EGLAttrib dev_attr = 0;
                if (pfnQueryDisplayAttribEXT(c->egl_dpy, EGL_DEVICE_EXT, &dev_attr) && dev_attr != 0) {
                    EGLDeviceEXT dev = (EGLDeviceEXT)(intptr_t)dev_attr;
                    const char *dev_exts = pfnQueryDeviceStringEXT(dev, EGL_EXTENSIONS);
                    if (has_egl_ext(dev_exts, "EGL_EXT_device_drm_render_node")) {
                        const char *rn = pfnQueryDeviceStringEXT(dev, EGL_DRM_RENDER_NODE_FILE_EXT);
                        if (rn && rn[0]) {
                            snprintf(rnode_buf, sizeof(rnode_buf), "%s", rn);
                            rnode_src = "EGL_EXT_device_query(render_node)";
                        }
                    }
                    if (has_egl_ext(dev_exts, "EGL_EXT_device_drm")) {
                        const char *dn = pfnQueryDeviceStringEXT(dev, EGL_DRM_DEVICE_FILE_EXT);
                        if (dn && dn[0]) {
                            snprintf(dnode_buf, sizeof(dnode_buf), "%s", dn);
                        }
                    }
                }
            }
        }
        /* Multi-GPU cardN -> renderD128+ resolution when driver only exposes EGL_EXT_device_drm */
        if (!rnode_buf[0] && dnode_buf[0]) {
            int cfd = open(dnode_buf, O_RDWR | O_CLOEXEC);
            if (cfd < 0) cfd = open(dnode_buf, O_RDONLY | O_CLOEXEC);
            if (cfd >= 0) {
                char *resolved = drmGetRenderDeviceNameFromFd(cfd);
                if (resolved && resolved[0]) {
                    snprintf(rnode_buf, sizeof(rnode_buf), "%s", resolved);
                    rnode_src = "EGL_EXT_device_query(card->render)";
                }
                free(resolved);
                close(cfd);
            }
        }
    }
    const char *rnode = rnode_buf;
    if (!rnode[0]) {
        const char *env_rn = getenv("WIN98_RENDER_NODE");
        if (env_rn && env_rn[0]) {
            rnode = env_rn;
            rnode_src = "WIN98_RENDER_NODE";
        } else {
            rnode = "/dev/dri/renderD128";
            rnode_src = "fallback";
        }
    }
    c->drm_fd = open(rnode, O_RDWR | O_CLOEXEC);
    if (c->drm_fd < 0 && dnode_buf[0] && strcmp(rnode, dnode_buf) != 0) {
        c->drm_fd = open(dnode_buf, O_RDWR | O_CLOEXEC);
        if (c->drm_fd >= 0) {
            rnode = dnode_buf;
            rnode_src = "EGL_EXT_device_query(drm_device)";
        }
    }
    struct stat st;
    if (stat(rnode, &st) == 0) {
        c->drm_render_dev = st.st_rdev;
    }
    fprintf(stderr, "[win98-compositor] DRM render node: %s (via %s, fd=%d, rdev=0x%lx)\n",
            rnode, rnode_src, c->drm_fd, (unsigned long)c->drm_render_dev);

    c->has_explicit_sync = (c->drm_fd >= 0 &&
                            c->has_fence_sync &&
                            c->has_native_fence &&
                            c->has_wait_sync &&
                            c->eglCreateSyncKHR != NULL &&
                            c->eglDestroySyncKHR != NULL &&
                            c->eglWaitSyncKHR != NULL &&
                            c->eglDupNativeFenceFDANDROID != NULL &&
                            wl_syncobj_probe_caps(c->drm_fd));

    fprintf(stderr, "[win98-compositor] EGL %d.%d | Vendor: %s | Renderer: %s | GL: %s\n",
            c->egl_maj, c->egl_min,
            gl_vendor ? gl_vendor : "unknown",
            (const char *)glGetString(GL_RENDERER),
            (const char *)glGetString(GL_VERSION));
    fprintf(stderr, "[win98-compositor] DMA-BUF import=%d modifiers=%d fence=%d explicit_sync=%d nvidia=%d timer_query=%d late_latch=%d redzone=%uus gl_cursor=%d slots=%u render_dev=0x%lx window=%dx%d\n",
            (int)c->has_dmabuf_import, (int)c->has_dmabuf_modifiers,
            (int)c->has_fence_sync, (int)c->has_explicit_sync,
            (int)c->is_nvidia, (int)c->has_timer_query,
            (int)c->late_latch_enabled, (unsigned)c->redzone_us,
            (int)c->use_gl_cursor,
            (unsigned)STAGE3_MAX_SLOTS,
            (unsigned long)c->drm_render_dev, c->win_w, c->win_h);

    if (c->has_dmabuf_import) {
        build_dmabuf_format_table_rt(c);
    }

    GLuint vs = compile_shader(GL_VERTEX_SHADER, k_vert_quad_src);
    if (!vs) {
        goto fail;
    }
    c->prog_fs     = link_program_rt(vs, k_frag_fs_src,     "prog_fs");
    c->prog_base   = link_program_rt(vs, k_frag_base_src,   "prog_base");
    c->prog_slot   = link_program_rt(vs, k_frag_slot_src,   "prog_slot");
    c->prog_cursor = link_program_rt(vs, k_frag_cursor_src, "prog_cursor");
    glDeleteShader(vs);
    if (!c->prog_fs || !c->prog_base || !c->prog_slot || !c->prog_cursor) {
        goto fail;
    }

    c->u_fs_ndc_rect  = glGetUniformLocation(c->prog_fs, "u_ndc_rect");
    c->u_fs_uv_bounds = glGetUniformLocation(c->prog_fs, "u_uv_bounds");
    c->u_fs_slot      = glGetUniformLocation(c->prog_fs, "u_slot");
    c->u_fs_uv_rect   = glGetUniformLocation(c->prog_fs, "u_uv_rect");
    c->u_fs_tex_inv   = glGetUniformLocation(c->prog_fs, "u_tex_inv");

    c->u_base_ndc_rect    = glGetUniformLocation(c->prog_base, "u_ndc_rect");
    c->u_base_uv_bounds   = glGetUniformLocation(c->prog_base, "u_uv_bounds");
    c->u_base_win98       = glGetUniformLocation(c->prog_base, "u_win98");
    c->u_base_w98_uv_rect = glGetUniformLocation(c->prog_base, "u_w98_uv_rect");
    c->u_base_win98_yflip = glGetUniformLocation(c->prog_base, "u_win98_yflip");

    c->u_sl_ndc_rect      = glGetUniformLocation(c->prog_slot, "u_ndc_rect");
    c->u_sl_uv_bounds     = glGetUniformLocation(c->prog_slot, "u_uv_bounds");
    c->u_sl_win98         = glGetUniformLocation(c->prog_slot, "u_win98");
    c->u_sl_slot          = glGetUniformLocation(c->prog_slot, "u_slot");
    c->u_sl_mode          = glGetUniformLocation(c->prog_slot, "u_mode");
    c->u_sl_has_alpha     = glGetUniformLocation(c->prog_slot, "u_has_alpha");
    c->u_sl_slot_idx      = glGetUniformLocation(c->prog_slot, "u_slot_idx");
    c->u_sl_guest_sz      = glGetUniformLocation(c->prog_slot, "u_guest_sz");
    c->u_sl_w98_uv_rect   = glGetUniformLocation(c->prog_slot, "u_w98_uv_rect");
    c->u_sl_win98_yflip   = glGetUniformLocation(c->prog_slot, "u_win98_yflip");
    c->u_sl_slot_rect     = glGetUniformLocation(c->prog_slot, "u_slot_rect");
    c->u_sl_slot_surf_sz  = glGetUniformLocation(c->prog_slot, "u_slot_surf_sz");
    c->u_sl_slot_uv_rect  = glGetUniformLocation(c->prog_slot, "u_slot_uv_rect");
    c->u_sl_slot_tex_inv  = glGetUniformLocation(c->prog_slot, "u_slot_tex_inv");
    c->u_sl_scale_to_rect = glGetUniformLocation(c->prog_slot, "u_scale_to_rect");

    c->u_cur_ndc_rect  = glGetUniformLocation(c->prog_cursor, "u_ndc_rect");
    c->u_cur_uv_bounds = glGetUniformLocation(c->prog_cursor, "u_uv_bounds");
    c->u_cur_tex       = glGetUniformLocation(c->prog_cursor, "u_cur");

    /* Bind static texture sampler units once per program */
    glUseProgram(c->prog_fs);
    glUniform1i(c->u_fs_slot, 0);
    glUseProgram(c->prog_base);
    glUniform1i(c->u_base_win98, 0);
    glUseProgram(c->prog_slot);
    glUniform1i(c->u_sl_win98, 0);
    glUniform1i(c->u_sl_slot, 1);
    glUseProgram(c->prog_cursor);
    glUniform1i(c->u_cur_tex, 0);
    glUseProgram(0);

    glGenVertexArrays(1, &c->vao);

    uint32_t black = 0xFF000000u;
    glGenTextures(1, &c->dummy_tex);
    glBindTexture(GL_TEXTURE_2D, c->dummy_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &black);
    vblank_init_rt(c);
    return true;

fail:
    if (egl_current) {
        if (c->timer_query_allocated && c->glDeleteQueriesEXT) {
            c->glDeleteQueriesEXT(4, c->timer_queries);
            c->timer_query_allocated = false;
        }
        if (c->dummy_tex)   { glDeleteTextures(1, &c->dummy_tex);  c->dummy_tex = 0; }
        if (c->gl_cur_tex)  { glDeleteTextures(1, &c->gl_cur_tex); c->gl_cur_tex = 0; }
        if (c->vao)         { glDeleteVertexArrays(1, &c->vao);    c->vao = 0; }
        if (c->prog_fs)     { glDeleteProgram(c->prog_fs);         c->prog_fs = 0; }
        if (c->prog_base)   { glDeleteProgram(c->prog_base);       c->prog_base = 0; }
        if (c->prog_slot)   { glDeleteProgram(c->prog_slot);       c->prog_slot = 0; }
        if (c->prog_cursor) { glDeleteProgram(c->prog_cursor);     c->prog_cursor = 0; }
    }
    if (c->egl_dpy != EGL_NO_DISPLAY) {
        eglMakeCurrent(c->egl_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (c->egl_surf != EGL_NO_SURFACE) {
            eglDestroySurface(c->egl_dpy, c->egl_surf);
            c->egl_surf = EGL_NO_SURFACE;
        }
        if (c->egl_ctx != EGL_NO_CONTEXT) {
            eglDestroyContext(c->egl_dpy, c->egl_ctx);
            c->egl_ctx = EGL_NO_CONTEXT;
        }
        eglTerminate(c->egl_dpy);
        c->egl_dpy = EGL_NO_DISPLAY;
    }
    if (c->egl_xdpy) {
        XCloseDisplay(c->egl_xdpy);
        c->egl_xdpy = NULL;
    }
    return false;
}

typedef struct slot_snap {
    bool                 attached;
    bool                 visible;
    bool                 occluded;
    bool                 has_content;
    bool                 use_shm;
    bool                 has_alpha;
    bool                 is_popup;
    wl_dmabuf_buf_t     *db;
    wl_sync_timeline_t  *acq_tl;
    uint64_t             acq_pt;
    wl_syncobj_merger_t *rel_merger;
    uint8_t             *shm_rgba_copy;
    uint32_t             shm_w, shm_h;
    int16_t              win_x, win_y;
    uint16_t             win_w, win_h;
    uint32_t             buf_w, buf_h;
    uint32_t             surf_w, surf_h;
    float                uv_x, uv_y, uv_w, uv_h;
    uint8_t              key_r, key_g, key_b;
    uint32_t             flags;
    uint16_t             z_order;
    uint8_t              clip_count;
    bool                 clip_overflow;
    stage3_clip_rect_t   clips[STAGE3_MAX_CLIP_RECTS];
    uint64_t             gen;
    uint32_t             epoch;
    uint64_t             cb_seq;
    uint64_t             commit_us;

    /* Tombstone hold snapshot (Mode 0 seamless close/minimize) */
    bool                 tomb_active;
    bool                 tomb_use_shm;
    wl_dmabuf_buf_t     *tomb_db;
    wl_syncobj_merger_t *tomb_rel_merger;
    wl_sync_timeline_t  *tomb_acq_tl;
    uint64_t             tomb_acq_pt;
    uint64_t             tomb_gen;
    uint8_t             *tomb_shm_rgba_copy;
    uint32_t             tomb_shm_w, tomb_shm_h;
    uint32_t             tomb_epoch;
    int16_t              tomb_x, tomb_y;
    uint16_t             tomb_w, tomb_h;
    uint32_t             tomb_buf_w, tomb_buf_h;
    uint32_t             tomb_surf_w, tomb_surf_h;
    float                tomb_uv_x, tomb_uv_y, tomb_uv_w, tomb_uv_h;
    uint16_t             tomb_z_order;
    uint32_t             tomb_flags;
    uint8_t              tomb_key_b;
} slot_snap_t;

typedef struct composite_draw_item {
    int                slot_idx;
    int                key_slot_idx;
    GLuint             tex;
    bool               is_tombstone;
    bool               is_popup;
    bool               has_alpha;
    bool               use_mode1;
    bool               scale_to_rect;
    uint32_t           flags;
    uint16_t           z_order;
    int16_t            win_x, win_y;
    uint16_t           win_w, win_h;
    uint32_t           buf_w, buf_h;
    uint32_t           surf_w, surf_h;
    float              uv_x, uv_y, uv_w, uv_h;
    uint8_t            clip_count;
    bool               clip_overflow;
    stage3_clip_rect_t clips[STAGE3_MAX_CLIP_RECTS];
} composite_draw_item_t;

static bool draw_item_before(const composite_draw_item_t *a,
                             const composite_draw_item_t *b) {
    if (a->z_order != b->z_order) return a->z_order < b->z_order;
    if (a->is_tombstone != b->is_tombstone) return a->is_tombstone;
    if (a->is_popup != b->is_popup) return !a->is_popup;
    return a->slot_idx < b->slot_idx;
}

static void draw_guest_rect_scissored_rt(compositor_t *c,
                                         uint32_t gw, uint32_t gh,
                                         int vp_x, int vp_y, int vp_w, int vp_h,
                                         int gx0, int gy0, int gx1, int gy1) {
    if (gw == 0u || gh == 0u || vp_w <= 0 || vp_h <= 0) return;
    if (gx0 < 0) gx0 = 0;
    if (gy0 < 0) gy0 = 0;
    if (gx1 > (int)gw) gx1 = (int)gw;
    if (gy1 > (int)gh) gy1 = (int)gh;
    if (gx1 <= gx0 || gy1 <= gy0) return;

    int px0    = vp_x + (int)llround((double)gx0 * (double)vp_w / (double)gw);
    int px1    = vp_x + (int)llround((double)gx1 * (double)vp_w / (double)gw);
    int py_top = vp_y + vp_h - (int)llround((double)gy0 * (double)vp_h / (double)gh);
    int py_bot = vp_y + vp_h - (int)llround((double)gy1 * (double)vp_h / (double)gh);
    if (px0 < vp_x) px0 = vp_x;
    if (px1 > vp_x + vp_w) px1 = vp_x + vp_w;
    if (py_bot < vp_y) py_bot = vp_y;
    if (py_top > vp_y + vp_h) py_top = vp_y + vp_h;
    if (px1 <= px0 || py_top <= py_bot) return;

    float u0        = (float)(px0 - vp_x) / (float)vp_w;
    float u1        = (float)(px1 - vp_x) / (float)vp_w;
    float v0        = (float)((vp_y + vp_h) - py_top) / (float)vp_h;
    float v1        = (float)((vp_y + vp_h) - py_bot) / (float)vp_h;
    float ndc_x0    = u0 * 2.0f - 1.0f;
    float ndc_x1    = u1 * 2.0f - 1.0f;
    float ndc_y_bot = 1.0f - v1 * 2.0f;
    float ndc_y_top = 1.0f - v0 * 2.0f;

    glScissor(px0, py_bot, px1 - px0, py_top - py_bot);
    glUniform4f(c->u_sl_ndc_rect, ndc_x0, ndc_y_bot, ndc_x1, ndc_y_top);
    glUniform4f(c->u_sl_uv_bounds, u0, v0, u1, v1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static void render_composite_pass_rt(compositor_t *c,
                                     GLuint active_w98_tex, int active_w98_yflip,
                                     const float w98_uv_rect[4],
                                     uint32_t gw, uint32_t gh,
                                     int vp_x, int vp_y, int vp_w, int vp_h,
                                     const composite_draw_item_t *items,
                                     int n_items, int n_tomb) {
    glViewport(vp_x, vp_y, vp_w, vp_h);
    glBindVertexArray(c->vao);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);

    /* Program 1 (prog_fs): Strict 1-fetch Fullscreen Bypass */
    if (n_items == 1 && n_tomb == 0 && !items[0].is_tombstone) {
        const composite_draw_item_t *fs_it = &items[0];
        bool covers_screen = (fs_it->win_x <= 0 && fs_it->win_y <= 0 &&
                              (int)fs_it->win_x + (int)fs_it->win_w >= (int)gw &&
                              (int)fs_it->win_y + (int)fs_it->win_h >= (int)gh);
        bool clip_valid = (fs_it->flags & S3SHM_CLIP_VALID) != 0u;
        bool clip_ok = clip_valid && fs_it->use_mode1 &&
                       !fs_it->clip_overflow && fs_it->clip_count == 1u &&
                       fs_it->clips[0].x0 <= 0 && fs_it->clips[0].y0 <= 0 &&
                       fs_it->clips[0].x1 >= (int)gw && fs_it->clips[0].y1 >= (int)gh;
        if ((fs_it->flags & S3SHM_FULLSCREEN) != 0u &&
            (fs_it->flags & S3SHM_DIRECT_INPUT_OK) != 0u &&
            (fs_it->flags & S3SHM_DRAGGING) == 0u &&
            (fs_it->flags & S3SHM_FULLY_OCCLUDED) == 0u &&
            !fs_it->has_alpha && covers_screen && clip_ok) {
            glUseProgram(c->prog_fs);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, fs_it->tex);
            glUniform4f(c->u_fs_ndc_rect, -1.0f, -1.0f, 1.0f, 1.0f);
            glUniform4f(c->u_fs_uv_bounds, 0.0f, 0.0f, 1.0f, 1.0f);
            glUniform4f(c->u_fs_uv_rect, fs_it->uv_x, fs_it->uv_y, fs_it->uv_w, fs_it->uv_h);
            glUniform2f(c->u_fs_tex_inv,
                        1.0f / (float)(fs_it->buf_w ? fs_it->buf_w : 1u),
                        1.0f / (float)(fs_it->buf_h ? fs_it->buf_h : 1u));
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            return;
        }
    }

    /* Program 2 (prog_base): 1-fetch Win98 Base Pass */
    glUseProgram(c->prog_base);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, active_w98_tex);
    glUniform4f(c->u_base_ndc_rect, -1.0f, -1.0f, 1.0f, 1.0f);
    glUniform4f(c->u_base_uv_bounds, 0.0f, 0.0f, 1.0f, 1.0f);
    glUniform4fv(c->u_base_w98_uv_rect, 1, w98_uv_rect);
    glUniform1i(c->u_base_win98_yflip, active_w98_yflip);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    if (n_items <= 0) {
        return;
    }

    /* Program 3 (prog_slot): 0-loop Per-Slot Scissored Quad Pass (back-to-front by z_order) */
    glUseProgram(c->prog_slot);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, active_w98_tex);
    glUniform2f(c->u_sl_guest_sz, (float)gw, (float)gh);
    glUniform4fv(c->u_sl_w98_uv_rect, 1, w98_uv_rect);
    glUniform1i(c->u_sl_win98_yflip, active_w98_yflip);

    glEnable(GL_SCISSOR_TEST);
    bool blend_on = false;

    for (int di = 0; di < n_items; di++) {
        const composite_draw_item_t *it = &items[di];
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, it->tex);
        glUniform1i(c->u_sl_mode, it->use_mode1 ? 1 : 0);
        glUniform1i(c->u_sl_has_alpha, (it->use_mode1 && it->has_alpha) ? 1 : 0);
        glUniform1i(c->u_sl_slot_idx, it->key_slot_idx);
        glUniform4f(c->u_sl_slot_rect,
                    (float)it->win_x, (float)it->win_y,
                    (float)it->win_w, (float)it->win_h);
        glUniform2f(c->u_sl_slot_surf_sz,
                    (float)(it->surf_w ? it->surf_w : 1u),
                    (float)(it->surf_h ? it->surf_h : 1u));
        glUniform4f(c->u_sl_slot_uv_rect, it->uv_x, it->uv_y, it->uv_w, it->uv_h);
        glUniform2f(c->u_sl_slot_tex_inv,
                    1.0f / (float)(it->buf_w ? it->buf_w : 1u),
                    1.0f / (float)(it->buf_h ? it->buf_h : 1u));
        glUniform1i(c->u_sl_scale_to_rect, it->scale_to_rect ? 1 : 0);

        if (it->use_mode1) {
            if (it->has_alpha) {
                if (!blend_on) {
                    glEnable(GL_BLEND);
                    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
                    blend_on = true;
                }
            } else if (blend_on) {
                glDisable(GL_BLEND);
                blend_on = false;
            }
            for (uint8_t k = 0u; k < it->clip_count; k++) {
                draw_guest_rect_scissored_rt(c, gw, gh, vp_x, vp_y, vp_w, vp_h,
                                             (int)it->clips[k].x0, (int)it->clips[k].y0,
                                             (int)it->clips[k].x1, (int)it->clips[k].y1);
            }
        } else {
            if (blend_on) {
                glDisable(GL_BLEND);
                blend_on = false;
            }
            int pad = (it->is_tombstone || (it->flags & S3SHM_DRAGGING) != 0u) ? 64 : 4;
            int gx0 = (int)it->win_x - pad;
            int gy0 = (int)it->win_y - pad;
            int gx1 = (int)it->win_x + (int)it->win_w + pad;
            int gy1 = (int)it->win_y + (int)it->win_h + pad;
            draw_guest_rect_scissored_rt(c, gw, gh, vp_x, vp_y, vp_w, vp_h,
                                         gx0, gy0, gx1, gy1);
        }
    }

    if (blend_on) {
        glDisable(GL_BLEND);
    }
    glDisable(GL_SCISSOR_TEST);
}

static void update_rolling_draw_time_rt(compositor_t *c, uint64_t sample_us) {
    if (sample_us == 0ULL || sample_us > 100000ULL) return;
    if (sample_us > c->rolling_max_draw_us) {
        c->rolling_max_draw_us = sample_us;
    } else {
        uint64_t diff  = c->rolling_max_draw_us - sample_us;
        uint64_t decay = diff / 60ULL;
        if (decay == 0ULL && diff > 0ULL) decay = 1ULL;
        c->rolling_max_draw_us -= decay;
    }
}

static void poll_timer_queries_rt(compositor_t *c) {
    if (!c->has_timer_query) return;
    GLint disjoint = 0;
    glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
    for (int i = 0; i < 4; i++) {
        if (!c->timer_query_pending[i]) continue;
        GLuint avail = 0;
        c->glGetQueryObjectuivEXT(c->timer_queries[i], GL_QUERY_RESULT_AVAILABLE_EXT, &avail);
        if (avail) {
            GLuint64 ns = 0;
            c->glGetQueryObjectui64vEXT(c->timer_queries[i], GL_QUERY_RESULT_EXT, &ns);
            c->timer_query_pending[i] = false;
            c->timer_query_age[i] = 0u;
            if (!disjoint && ns > 0ULL && ns < 100000000ULL) {
                update_rolling_draw_time_rt(c, (uint64_t)(ns / 1000ULL));
            }
        } else {
            c->timer_query_age[i]++;
            if (c->timer_query_age[i] > 32u) {
                fprintf(stderr, "[win98-compositor] WARN: GL_EXT_disjoint_timer_query slot %d stalled >32 frames -> disabling GPU timer queries (CPU fallback)\n", i);
                for (int j = 0; j < 4; j++) {
                    c->timer_query_pending[j] = false;
                    c->timer_query_age[j] = 0u;
                }
                c->has_timer_query = false;
                return;
            }
        }
    }
}

static void win98_ensure_shadow_fbo_rt(compositor_t *c, uint32_t w, uint32_t h) {
    if (w == 0u || h == 0u) return;
    if (!c->win98_src_fbo)    glGenFramebuffers(1, &c->win98_src_fbo);
    if (!c->win98_dst_fbo)    glGenFramebuffers(1, &c->win98_dst_fbo);
    if (!c->win98_shadow_tex) {
        glGenTextures(1, &c->win98_shadow_tex);
        glActiveTexture(GL_TEXTURE0);
        set_win98_tex_filter_clamp_rt(c->win98_shadow_tex);
    }
    if (c->win98_shadow_w != w || c->win98_shadow_h != h) {
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, c->win98_shadow_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)w, (GLsizei)h,
                     0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        c->win98_shadow_w = w;
        c->win98_shadow_h = h;
        c->win98_shadow_valid = false;
        c->win98_dst_fbo_tex = 0;
        c->win98_fbo_complete = false;
    }
}

static void win98_snapshot_shadow_rt(compositor_t *c, bool rebind_src,
                                     bool full, bool has_rect,
                                     int dx0, int dy0, int dx1, int dy1) {
    if (!c->win98_is_dmabuf || !c->win98_has_frame || !c->win98_tex ||
        c->win98_egl_img == EGL_NO_IMAGE_KHR) {
        return;
    }
    uint32_t gw = c->win98_rt_w;
    uint32_t gh = c->win98_rt_h;
    if (gw == 0u || gh == 0u) return;

    bool did_rebind = false;
    if (rebind_src && (!c->has_explicit_sync || c->is_nvidia)) {
        glActiveTexture(GL_TEXTURE0);
        bind_egl_image_to_tex(c, c->win98_tex, c->win98_egl_img);
        did_rebind = true;
    }

    win98_ensure_shadow_fbo_rt(c, gw, gh);
    if (!c->win98_shadow_tex || !c->win98_src_fbo || !c->win98_dst_fbo) {
        c->win98_shadow_valid = false;
        return;
    }

    /* Always snapshot the full visible scanout (0, 0, gw, gh) instead of only the
     * partial UpdateDMABUF dirty rect: QEMU's dbus_call_update_gl() calls glFlush()
     * without implicit sync on NVIDIA 550, so partial-rect shadow blits can copy stale
     * VRAM pixels before virgl's glTexSubImage2D finishes and freeze Solitaire-style
     * window drag trails forever. Full-frame VRAM blit takes <0.3 ms on GTX 1080 Ti. */
    (void)full;
    (void)has_rect;
    dx0 = 0;
    dy0 = 0;
    dx1 = (int)gw;
    dy1 = (int)gh;

    int bw = (int)(c->win98_backing_w ? c->win98_backing_w : gw);
    int bh = (int)(c->win98_backing_h ? c->win98_backing_h : gh);
    int cx = (int)c->win98_crop_x;
    int cy = (int)c->win98_crop_y;
    int vis_w = (cx < bw) ? ((cx + (int)gw <= bw) ? (int)gw : (bw - cx)) : 0;
    int vis_h = (cy < bh) ? ((cy + (int)gh <= bh) ? (int)gh : (bh - cy)) : 0;

    if (dx0 < 0) dx0 = 0;
    if (dy0 < 0) dy0 = 0;
    if (dx1 > vis_w) dx1 = vis_w;
    if (dy1 > vis_h) dy1 = vis_h;
    if (dx1 <= dx0 || dy1 <= dy0) return;

    bool src_att_changed = false;
    bool dst_att_changed = false;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, c->win98_src_fbo);
    if (c->win98_src_fbo_tex != c->win98_tex) {
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, c->win98_tex, 0);
        c->win98_src_fbo_tex = c->win98_tex;
        src_att_changed = true;
    }
    (void)did_rebind;

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, c->win98_dst_fbo);
    if (c->win98_dst_fbo_tex != c->win98_shadow_tex) {
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, c->win98_shadow_tex, 0);
        c->win98_dst_fbo_tex = c->win98_shadow_tex;
        dst_att_changed = true;
    }

    GLenum st_src = GL_FRAMEBUFFER_COMPLETE;
    GLenum st_dst = GL_FRAMEBUFFER_COMPLETE;
    if (src_att_changed || dst_att_changed || !c->win98_fbo_complete) {
        if (src_att_changed || !c->win98_fbo_complete) {
            st_src = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER);
        }
        if (dst_att_changed || !c->win98_fbo_complete) {
            st_dst = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
        }
        c->win98_fbo_complete = (st_src == GL_FRAMEBUFFER_COMPLETE &&
                                 st_dst == GL_FRAMEBUFFER_COMPLETE);
    }

    if (c->win98_fbo_complete) {
        int sx0 = cx + dx0;
        int sx1 = cx + dx1;
        int sy0, sy1;
        if (c->win98_y0_top) {
            /* QEMU y0_top=true: row 0 of backing buffer sits at GL tex_y = bh, so guest row
             * (cy + dy) maps to GL tex_y = bh - cy - dy (exact for cropped/padded ScanoutDMABUF2!).
             * Normalize vertically into top-down win98_shadow_tex (dst_y=0 is guest top). */
            sy0 = bh - cy - dy0;
            sy1 = bh - cy - dy1;
        } else {
            /* QEMU y0_top=false: GL tex_y = cy is already guest top (dy=0). */
            sy0 = cy + dy0;
            sy1 = cy + dy1;
        }
        glBlitFramebuffer(sx0, sy0, sx1, sy1,
                          dx0, dy0, dx1, dy1,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
        c->win98_shadow_valid = true;
    } else {
        c->win98_shadow_valid = false;
        if (!c->logged_shadow_fbo_fail) {
            c->logged_shadow_fbo_fail = true;
            fprintf(stderr, "[win98-compositor] WARN: Shadow FBO incomplete (src=0x%x dst=0x%x) -> falling back to direct win98_tex\n",
                    (unsigned)st_src, (unsigned)st_dst);
        }
    }

    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
}

typedef struct shot_job {
    uint8_t *rgba;      /* Bottom-up GL_RGBA pixels (gw * gh * 4), owned by worker */
    uint32_t gw, gh;
    uint8_t  mode;      /* 1 = full screen, 2 = active window */
    int      cx, cy, cw, ch;
    uint32_t seq;
} shot_job_t;

static void *shot_worker_fn(void *arg) {
    shot_job_t *job = (shot_job_t *)arg;
    if (!job || !job->rgba || job->gw == 0u || job->gh == 0u) {
        if (job) { free(job->rgba); free(job); }
        return NULL;
    }
    const uint32_t gw = job->gw, gh = job->gh;
    const size_t npx = (size_t)gw * (size_t)gh;
    uint8_t *rgb = (uint8_t *)malloc(npx * 3u);
    if (!rgb) {
        free(job->rgba);
        free(job);
        return NULL;
    }
    /* Flip bottom-up GL_RGBA -> tightly packed top-down RGB24 */
    for (uint32_t y = 0; y < gh; y++) {
        const uint8_t *sr = job->rgba + (size_t)(gh - 1u - y) * (size_t)gw * 4u;
        uint8_t *dr = rgb + (size_t)y * (size_t)gw * 3u;
        for (uint32_t x = 0; x < gw; x++) {
            dr[x * 3u + 0u] = sr[x * 4u + 0u];
            dr[x * 3u + 1u] = sr[x * 4u + 1u];
            dr[x * 3u + 2u] = sr[x * 4u + 2u];
        }
    }
    free(job->rgba);
    job->rgba = NULL;

    char raw_path[128];
    snprintf(raw_path, sizeof(raw_path), "/dev/shm/win98-shot-%d-%u.raw",
             (int)getpid(), job->seq);
    int fd = open(raw_path, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0600);
    bool wrote_ok = false;
    if (fd >= 0) {
        uint8_t hdr[16];
        memcpy(hdr, "SH98", 4);
        memcpy(hdr + 4, &gw, 4);
        memcpy(hdr + 8, &gh, 4);
        uint32_t m32 = (uint32_t)job->mode;
        memcpy(hdr + 12, &m32, 4);
        size_t total = npx * 3u;
        if (write(fd, hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr)) {
            size_t off = 0;
            while (off < total) {
                ssize_t w = write(fd, rgb + off, total - off);
                if (w < 0) {
                    if (errno == EINTR) continue;
                    break;
                }
                if (w == 0) break;
                off += (size_t)w;
            }
            wrote_ok = (off == total);
        }
        close(fd);
    }
    free(rgb);

    bool handed_off = false;
    if (wrote_ok) {
        int sfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (sfd >= 0) {
            struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
            setsockopt(sfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            setsockopt(sfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            struct sockaddr_un su;
            memset(&su, 0, sizeof(su));
            su.sun_family = AF_UNIX;
            snprintf(su.sun_path, sizeof(su.sun_path), "/run/win98-appliance/portal-tray.sock");
            if (connect(sfd, (struct sockaddr *)&su, sizeof(su)) == 0) {
                char cmd[256];
                int n = snprintf(cmd, sizeof(cmd), "SCREENSHOT %u %d %d %d %d %s\n",
                                 (unsigned)job->mode, job->cx, job->cy, job->cw, job->ch, raw_path);
                if (n > 0 && write(sfd, cmd, (size_t)n) == n) {
                    char resp[64];
                    ssize_t r = read(sfd, resp, sizeof(resp) - 1u);
                    if (r > 0) {
                        resp[r] = '\0';
                        if (strncmp(resp, "OK", 2) == 0) handed_off = true;
                    }
                }
            }
            close(sfd);
        }
    }
    if (!handed_off) {
        unlink(raw_path);
        fprintf(stderr, "[win98-compositor] PrintScreen handoff failed (portal-trayd unavailable?)\n");
    } else {
        fprintf(stderr, "[win98-compositor] PrintScreen %ux%u (mode=%u) handed to portal-trayd\n",
                gw, gh, (unsigned)job->mode);
    }
    free(job);
    return NULL;
}

/* Non-blocking fire-and-forget media key handoff to portal-trayd (#52) */
static void dispatch_media_key_nonblock(const char *action) {
    if (!action || !action[0]) return;
    int sfd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (sfd < 0) return;
    struct sockaddr_un su;
    memset(&su, 0, sizeof(su));
    su.sun_family = AF_UNIX;
    snprintf(su.sun_path, sizeof(su.sun_path), "/run/win98-appliance/portal-tray.sock");
    if (connect(sfd, (struct sockaddr *)&su, sizeof(su)) == 0) {
        char cmd[64];
        int n = snprintf(cmd, sizeof(cmd), "MEDIA_KEY %s\n", action);
        if (n > 0) {
            ssize_t _ign = send(sfd, cmd, (size_t)n, MSG_DONTWAIT | MSG_NOSIGNAL);
            (void)_ign;
        }
    }
    close(sfd);
}

static void *render_thread_fn(void *arg) {
    compositor_t *c = (compositor_t *)arg;

    bool init_ok = init_egl_gl_rt(c);
    int cur_swap_iv = 1;
    pthread_mutex_lock(&c->lock);
    c->egl_init_ok = init_ok;
    c->egl_ready = true;
    pthread_cond_broadcast(&c->egl_ready_cond);
    if (!init_ok) {
        pthread_mutex_unlock(&c->lock);
        return NULL;
    }

    while (!c->quit) {
        bool has_immediate_work = (c->retired_dmabufs != NULL) ||
                                  c->pending_w98_disable ||
                                  c->pending_w98_dmabuf.valid ||
                                  c->win98_update_pending ||
                                  c->win98_settle_pending ||
                                  (c->pixman_rgba && (c->pixman_full_dirty || c->pixman_rect_dirty));

        if (!c->render_dirty && !c->dump_native_req && !c->shot_req_mode && !has_immediate_work) {
            pthread_cond_wait(&c->cond, &c->lock);
            continue;
        }

        /* Phase A: Always process non-present work immediately with ZERO late-latch delay:
         * retired DMA-BUF cleanup, QEMU Scanout/Disable/Pixman staging, and QEMU UpdateDMABUF
         * Shadow-FBO snapshot + deferred D-Bus reply (<0.5 ms unblock with zero tearing!). */
        if (has_immediate_work) {
            wl_dmabuf_buf_t *retired = c->retired_dmabufs;
            c->retired_dmabufs = NULL;

            pending_win98_dmabuf_t pw98 = { .valid = false };
            bool do_w98_disable = false;
            bool do_w98_update = c->win98_update_pending;
            bool do_w98_settle = c->win98_settle_pending;
            bool do_w98_dirty_full = c->win98_dirty_full;
            bool do_w98_dirty_valid = c->win98_dirty_valid;
            int w98_dx0 = c->win98_dx0, w98_dy0 = c->win98_dy0;
            int w98_dx1 = c->win98_dx1, w98_dy1 = c->win98_dy1;
            uint64_t w98_upd_seq = c->win98_update_seq;
            c->win98_update_pending = false;
            c->win98_settle_pending = false;
            c->win98_dirty_full = false;
            c->win98_dirty_valid = false;

            uint8_t *pix_upload = NULL;
            uint32_t pix_w = 0, pix_h = 0;
            bool pix_full = false;
            int pdx0 = 0, pdy0 = 0, pdx1 = 0, pdy1 = 0;

            if (c->pending_w98_disable) {
                do_w98_disable = true;
                c->pending_w98_disable = false;
            }
            if (c->pending_w98_dmabuf.valid) {
                pw98 = c->pending_w98_dmabuf;
                c->pending_w98_dmabuf.valid = false;
                for (int i = 0; i < 4; i++) c->pending_w98_dmabuf.fd[i] = -1;
            }
            if (do_w98_disable || pw98.valid) {
                c->win98_shadow_ready = false;
            }
            bool will_snapshot = (do_w98_update || do_w98_settle || pw98.valid);
            if (will_snapshot) {
                c->in_w98_snapshot = true;
            }
            if (c->pixman_rgba && (c->pixman_full_dirty || c->pixman_rect_dirty)) {
                pix_w = c->pixman_w;
                pix_h = c->pixman_h;
                pix_full = c->pixman_full_dirty;
                pdx0 = c->pixman_dx0; pdy0 = c->pixman_dy0;
                pdx1 = c->pixman_dx1; pdy1 = c->pixman_dy1;
                if (pix_full) {
                    size_t sz = (size_t)pix_w * (size_t)pix_h * 4u;
                    pix_upload = (uint8_t *)malloc(sz);
                    if (pix_upload) memcpy(pix_upload, c->pixman_rgba, sz);
                } else if (pdx1 > pdx0 && pdy1 > pdy0) {
                    int rw = pdx1 - pdx0, rh = pdy1 - pdy0;
                    pix_upload = (uint8_t *)malloc((size_t)rw * (size_t)rh * 4u);
                    if (pix_upload) {
                        for (int row = 0; row < rh; row++) {
                            memcpy(pix_upload + (size_t)row * (size_t)rw * 4u,
                                   c->pixman_rgba + ((size_t)(pdy0 + row) * (size_t)pix_w + (size_t)pdx0) * 4u,
                                   (size_t)rw * 4u);
                        }
                    }
                }
                c->pixman_full_dirty = false;
                c->pixman_rect_dirty = false;
            }
            pthread_mutex_unlock(&c->lock);

            if (retired) {
                free_retired_dmabufs_rt(c, retired);
            }
            if (do_w98_disable) {
                win98_release_egl_img_rt(c);
                c->win98_has_frame = false;
                c->win98_shadow_valid = false;
            }
            if (pw98.valid) {
                win98_release_egl_img_rt(c);
                uint32_t iw = (pw98.is_v2 && pw98.bw) ? pw98.bw : pw98.w;
                uint32_t ih = (pw98.is_v2 && pw98.bh) ? pw98.bh : pw98.h;
                EGLImageKHR img = import_dmabuf_egl(c, iw, ih, pw98.fourcc, pw98.num_planes,
                                                    pw98.fd, pw98.offset, pw98.stride, pw98.modifier);
                for (int i = 0; i < 4; i++) if (pw98.fd[i] >= 0) close(pw98.fd[i]);
                if (img != EGL_NO_IMAGE_KHR) {
                    if (!c->win98_tex) {
                        glGenTextures(1, &c->win98_tex);
                        set_win98_tex_filter_clamp_rt(c->win98_tex);
                    }
                    bind_egl_image_to_tex(c, c->win98_tex, img);
                    c->win98_egl_img   = img;
                    c->win98_is_dmabuf = true;
                    c->win98_y0_top    = pw98.y0_top;
                    c->win98_rt_w      = pw98.w;
                    c->win98_rt_h      = pw98.h;
                    c->win98_backing_w = iw;
                    c->win98_backing_h = ih;
                    c->win98_crop_x    = pw98.x;
                    c->win98_crop_y    = pw98.y;
                    c->win98_has_frame = true;
                    win98_ensure_shadow_fbo_rt(c, pw98.w, pw98.h);
                    do_w98_dirty_full  = true;
                    pthread_mutex_lock(&c->lock);
                    c->win98_w = pw98.w;
                    c->win98_h = pw98.h;
                    pthread_mutex_unlock(&c->lock);
                    if (pw98.is_v2) {
                        fprintf(stderr, "[win98-compositor] QEMU Win98 ScanoutDMABUF2: %ux%u (crop %u,%u backing %ux%u, planes=%d, fourcc=0x%x, mod=0x%llx, y0_top=%d)\n",
                                pw98.w, pw98.h, pw98.x, pw98.y, pw98.bw, pw98.bh, pw98.num_planes, pw98.fourcc,
                                (unsigned long long)pw98.modifier[0], (int)pw98.y0_top);
                    } else {
                        fprintf(stderr, "[win98-compositor] QEMU Win98 ScanoutDMABUF: %ux%u fourcc=0x%x mod=0x%llx y0_top=%d\n",
                                pw98.w, pw98.h, pw98.fourcc, (unsigned long long)pw98.modifier[0], (int)pw98.y0_top);
                    }
                }
            }
            if (pix_upload) {
                if (!c->win98_is_dmabuf) {
                    if (!c->win98_tex) {
                        glGenTextures(1, &c->win98_tex);
                        set_win98_tex_filter_clamp_rt(c->win98_tex);
                    }
                    glBindTexture(GL_TEXTURE_2D, c->win98_tex);
                    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
                    if (pix_full) {
                        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)pix_w, (GLsizei)pix_h,
                                     0, GL_RGBA, GL_UNSIGNED_BYTE, pix_upload);
                        c->win98_y0_top       = false;
                        c->win98_shadow_valid = false;
                        c->win98_rt_w         = pix_w;
                        c->win98_rt_h         = pix_h;
                        c->win98_has_frame    = true;
                        pthread_mutex_lock(&c->lock);
                        c->win98_w = pix_w;
                        c->win98_h = pix_h;
                        pthread_mutex_unlock(&c->lock);
                    } else if (c->win98_has_frame && pdx1 > pdx0 && pdy1 > pdy0) {
                        glTexSubImage2D(GL_TEXTURE_2D, 0, pdx0, pdy0, pdx1 - pdx0, pdy1 - pdy0,
                                        GL_RGBA, GL_UNSIGNED_BYTE, pix_upload);
                    }
                }
                free(pix_upload);
            }

            /* Snapshot QEMU live DMA-BUF into private normalized win98_shadow_tex */
            if (c->win98_is_dmabuf && c->win98_has_frame && will_snapshot) {
                win98_snapshot_shadow_rt(c, !pw98.valid, do_w98_dirty_full || do_w98_settle, do_w98_dirty_valid,
                                         w98_dx0, w98_dy0, w98_dx1, w98_dy1);
            }

            /* Wait on copy_fence ONLY for brand-new ScanoutDMABUF imports (mode switches);
             * on steady-state updates, let Phase A shadow blit + Phase C composite +
             * eglSwapBuffers(1) submit as ONE atomic GPU batch so heavy QEMU 3D draws
             * cannot cut in line between Phase A and Phase C and halve monitor FPS! */
            if (will_snapshot) {
                if (pw98.valid && c->win98_is_dmabuf && c->win98_shadow_valid) {
                    if (c->has_fence_sync && c->eglCreateSyncKHR &&
                        c->eglClientWaitSyncKHR && c->eglDestroySyncKHR) {
                        EGLSyncKHR copy_fence = c->eglCreateSyncKHR(c->egl_dpy, EGL_SYNC_FENCE_KHR, NULL);
                        if (copy_fence != EGL_NO_SYNC_KHR) {
                            c->eglClientWaitSyncKHR(c->egl_dpy, copy_fence,
                                                    EGL_SYNC_FLUSH_COMMANDS_BIT_KHR, 20000000ULL);
                            c->eglDestroySyncKHR(c->egl_dpy, copy_fence);
                        } else {
                            glFinish();
                        }
                    } else {
                        glFinish();
                    }
                }
                bool need_wake = false;
                bool will_present_now = false;
                pthread_mutex_lock(&c->lock);
                c->in_w98_snapshot = false;
                c->win98_shadow_ready = (c->win98_is_dmabuf && c->win98_shadow_valid);
                c->win98_update_done_seq = c->win98_update_seq;
                (void)w98_upd_seq;
                will_present_now = (c->render_dirty || c->dump_native_req || c->shot_req_mode != 0u);
                if (c->pending_update_inv != NULL && (pw98.valid || !will_present_now)) {
                    c->win98_update_reply_ready = true;
                    need_wake = true;
                }
                pthread_mutex_unlock(&c->lock);
                if (!pw98.valid && !will_present_now && c->win98_is_dmabuf && c->win98_shadow_valid) {
                    glFlush();
                }
                if (need_wake) {
                    uint64_t one = 1;
                    ssize_t wr = write(c->draw_done_efd, &one, sizeof(one));
                    (void)wr;
                }
            }

            pthread_mutex_lock(&c->lock);
            /* Only loop back if there is nothing to present; when render_dirty is true,
             * fall straight through to Phase B/C + eglSwapBuffers so high-FPS 3D streams
             * NEVER starve monitor VSync (at most 1 shadow snapshot per monitor frame!). */
            if (!c->render_dirty && !c->dump_native_req && !c->shot_req_mode) {
                continue;
            }
        }

        /* Phase B: Gamescope-style Adaptive Sawtooth Late-Latch Pacing.
         * Strictly gated on c->vblank_ready + exact hardware VBlank CLOCK_MONOTONIC anchor!
         * On NVIDIA X11 EGL (where XPresent is disabled -> vblank_ready=false), Direct Flip +
         * Option "NoFlip" "false" + __GL_MaxFramesAllowed=1 + eglSwapInterval(1) already paces
         * at locked 60 FPS with 1-frame queue depth. On AMD/Intel (Mesa DRI3), anchoring to true
         * hardware ust and waiting for pre_msc + 1 after swap gives identical 1-frame depth and
         * ~3 ms cursor/frame latency! */
        bool     did_late_latch = false;
        uint64_t latch_base_msc = 0ULL;
        if (c->render_dirty && c->late_latch_enabled && c->vblank_ready && !c->dump_native_req &&
            !c->shot_req_mode && !(c->allow_tearing && c->low_latency_present)) {
            uint64_t period_us = (c->vblank_period_us >= 2500ULL)
                                 ? c->vblank_period_us : c->monitor_period_us;
            if (period_us < 2500ULL || period_us > 50000ULL) period_us = 16667ULL;
            uint64_t nowu = now_us();
            bool fresh_anchor = c->vblank_synced && c->vblank_last_us != 0ULL &&
                                ((nowu >= c->vblank_last_us && (nowu - c->vblank_last_us) < period_us) ||
                                 (c->vblank_last_us > nowu && (c->vblank_last_us - nowu) < 5000ULL));
            if (!fresh_anchor) {
                /* Refresh exact hardware VBlank phase after idle or missed boundary (~40 us) */
                pthread_mutex_unlock(&c->lock);
                uint64_t q_msc = 0ULL, q_ust = 0ULL;
                if (vblank_wait_msc_rt(c, 0ULL, 0ULL, &q_msc, &q_ust, 5)) {
                    vblank_record_sample_rt(c, q_msc, q_ust, now_us(), false);
                }
                pthread_mutex_lock(&c->lock);
                if (c->quit) break;
                if (c->retired_dmabufs != NULL || c->pending_w98_disable ||
                    c->pending_w98_dmabuf.valid || c->win98_update_pending ||
                    c->win98_settle_pending ||
                    (c->pixman_rgba && (c->pixman_full_dirty || c->pixman_rect_dirty))) {
                    continue;
                }
                if (!c->render_dirty || c->dump_native_req || c->shot_req_mode ||
                    (c->allow_tearing && c->low_latency_present)) {
                    goto skip_late_latch;
                }
                period_us = (c->vblank_period_us >= 2500ULL) ? c->vblank_period_us : c->monitor_period_us;
                if (period_us < 2500ULL || period_us > 50000ULL) period_us = 16667ULL;
                nowu = now_us();
                fresh_anchor = c->vblank_synced && c->vblank_last_us != 0ULL &&
                               ((nowu >= c->vblank_last_us && (nowu - c->vblank_last_us) < period_us) ||
                                (c->vblank_last_us > nowu && (c->vblank_last_us - nowu) < 5000ULL));
            }
            uint64_t budget_us = c->rolling_max_draw_us + (uint64_t)c->redzone_us + c->adaptive_miss_margin_us;
            if (fresh_anchor && period_us > 2000ULL && (budget_us + 500ULL) < period_us) {
                uint64_t next_vblank = c->vblank_last_us + period_us;
                uint64_t target_wake = (next_vblank > budget_us) ? (next_vblank - budget_us) : 0ULL;
                if (target_wake > nowu + 500ULL) {
                    /* NEVER hold QEMU's UpdateDMABUF reply (renderer_blocked=1) across a late-latch sleep! */
                    if (c->pending_update_inv != NULL && c->win98_is_dmabuf && c->win98_shadow_valid) {
                        c->win98_update_done_seq    = c->win98_update_seq;
                        c->win98_update_reply_ready = true;
                        pthread_mutex_unlock(&c->lock);
                        glFlush();
                        {
                            uint64_t one = 1;
                            ssize_t wr = write(c->draw_done_efd, &one, sizeof(one));
                            (void)wr;
                        }
                        pthread_mutex_lock(&c->lock);
                        if (c->quit) break;
                        if (c->retired_dmabufs != NULL || c->pending_w98_disable ||
                            c->pending_w98_dmabuf.valid || c->win98_update_pending ||
                            c->win98_settle_pending ||
                            (c->pixman_rgba && (c->pixman_full_dirty || c->pixman_rect_dirty))) {
                            continue;
                        }
                        if (c->dump_native_req || c->shot_req_mode ||
                            (c->allow_tearing && c->low_latency_present)) {
                            goto skip_late_latch;
                        }
                        nowu = now_us();
                    }
                    if (target_wake > nowu + 500ULL) {
                        bool woke_for_immediate = false;
                        did_late_latch = true;
                        latch_base_msc = c->vblank_last_msc;
                        c->in_late_latch = true;
                        while (!c->quit && !c->dump_native_req && !c->shot_req_mode &&
                               !(c->allow_tearing && c->low_latency_present)) {
                            if (c->retired_dmabufs != NULL || c->pending_w98_disable ||
                                c->pending_w98_dmabuf.valid || c->win98_update_pending ||
                                c->win98_settle_pending ||
                                (c->pixman_rgba && (c->pixman_full_dirty || c->pixman_rect_dirty))) {
                                woke_for_immediate = true;
                                break;
                            }
                            nowu = now_us();
                            if (nowu >= target_wake) break;
                            struct timespec ts;
                            ts.tv_sec  = (time_t)(target_wake / 1000000ULL);
                            ts.tv_nsec = (long)((target_wake % 1000000ULL) * 1000ULL);
                            pthread_cond_timedwait(&c->cond, &c->lock, &ts);
                        }
                        c->in_late_latch = false;
                        if (c->quit) break;
                        if (woke_for_immediate) continue;
                    }
                }
            }
        }
skip_late_latch: ;

        /* Phase C: Snapshot active Stage-3 portal slots & composite present */
        bool do_draw = c->render_dirty;
        bool do_dump = c->dump_native_req;
        uint8_t do_shot = c->shot_req_mode;
        int shot_cx = c->shot_crop_x, shot_cy = c->shot_crop_y;
        int shot_cw = c->shot_crop_w, shot_ch = c->shot_crop_h;
        c->render_dirty = false;
        c->slot_dirty = false;
        c->dump_native_req = false;
        c->shot_req_mode = 0u;
        if (do_dump || do_shot) do_draw = true;

        int win_w = c->win_w;
        int win_h = c->win_h;

        /* Snapshot active Stage-3 portal slots & lock-refcount their DMA-BUFs */
        slot_snap_t snap[STAGE3_MAX_SLOTS];
        memset(snap, 0, sizeof(snap));
        bool     cur_visible     = false;
        bool     cur_scale_guest = false;
        int      cur_w = 0, cur_h = 0, cur_hx = 0, cur_hy = 0;
        uint64_t cur_tex_gen     = 0ULL;
        uint8_t *cur_rgba_upload = NULL;
        bool fs_win98_guard = false;
        if (do_draw) {
            if (c->use_gl_cursor) {
                cur_visible     = c->gl_cur_visible;
                cur_scale_guest = c->gl_cur_scale_guest;
                cur_w           = c->gl_cur_w;
                cur_h           = c->gl_cur_h;
                cur_hx          = c->gl_cur_hx;
                cur_hy          = c->gl_cur_hy;
                cur_tex_gen     = c->gl_cur_tex_gen;
                if (cur_visible && cur_w > 0 && cur_h > 0 &&
                    cur_tex_gen != 0ULL && cur_tex_gen != c->gl_cur_rt_tex_gen &&
                    c->gl_cur_rgba != NULL) {
                    size_t csz = (size_t)cur_w * (size_t)cur_h * 4u;
                    if (csz <= c->gl_cur_rgba_cap) {
                        cur_rgba_upload = (uint8_t *)malloc(csz);
                        if (cur_rgba_upload) {
                            memcpy(cur_rgba_upload, c->gl_cur_rgba, csz);
                        }
                    }
                }
            }
            uint32_t clamp_gw = c->win98_rt_w ? c->win98_rt_w : c->win98_w;
            uint32_t clamp_gh = c->win98_rt_h ? c->win98_rt_h : c->win98_h;
            uint64_t snap_now = now_ms();
            int esc_slot_rt = __atomic_load_n(&c->sys_combo_escape_slot, __ATOMIC_ACQUIRE);
            fs_win98_guard = (esc_slot_rt >= 0) ||
                             (c->last_w98_upd_ms != 0ULL &&
                              snap_now >= c->last_w98_upd_ms &&
                              (snap_now - c->last_w98_upd_ms) < 100ULL);
            for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
                portal_slot_t *sl = &c->slots[i];
                snap[i].attached    = sl->attached;
                snap[i].visible     = sl->visible;
                snap[i].occluded    = sl->occluded;
                snap[i].has_content = sl->has_content;
                snap[i].use_shm     = sl->use_shm;
                snap[i].has_alpha   = sl->has_alpha;
                snap[i].is_popup    = sl->is_popup;
                snap[i].win_x       = sl->win_x;
                snap[i].win_y       = sl->win_y;
                snap[i].win_w       = sl->win_w;
                snap[i].win_h       = sl->win_h;
                snap[i].buf_w       = sl->buf_w;
                snap[i].buf_h       = sl->buf_h;
                snap[i].surf_w      = sl->surf_w ? sl->surf_w : sl->buf_w;
                snap[i].surf_h      = sl->surf_h ? sl->surf_h : sl->buf_h;
                snap[i].uv_x        = sl->uv_x;
                snap[i].uv_y        = sl->uv_y;
                snap[i].uv_w        = (sl->uv_w > 0.0f) ? sl->uv_w : 1.0f;
                snap[i].uv_h        = (sl->uv_h > 0.0f) ? sl->uv_h : 1.0f;
                snap[i].key_r       = sl->key_r;
                snap[i].key_g       = sl->key_g;
                snap[i].key_b       = sl->key_b;
                snap[i].gen         = sl->buf_gen;
                snap[i].epoch       = sl->epoch;
                snap[i].cb_seq      = sl->cb_seq;
                sl->snap_cb_seq     = sl->cb_seq;
                snap[i].commit_us   = sl->last_commit_us;
                if (!sl->attached) {
                    c->rt_logged_dmabuf[i] = false;
                }
                /* Read freshest IVSHMEM v2 rect, Z-order & SYSRGN clip-rects atomically */
                if (sl->attached) {
                    shm_slot_v2_t sv;
                    shm_v2_res_t rc = read_shm_slot_v2(c, i, sl->epoch, &sv, true);
                    if (rc == SHM_V2_OK) {
                        if ((sv.flags & S3SHM_FULLSCREEN) && clamp_gw > 0u && clamp_gh > 0u &&
                            sv.x <= 0 && sv.y <= 0 &&
                            (int)sv.x + (int)sv.w >= (int)clamp_gw &&
                            (int)sv.y + (int)sv.h >= (int)clamp_gh) {
                            sv.x = 0;
                            sv.y = 0;
                            sv.w = (uint16_t)clamp_gw;
                            sv.h = (uint16_t)clamp_gh;
                        }
                        sl->shm_lx             = sv.x;
                        sl->shm_ly             = sv.y;
                        sl->shm_lw             = sv.w;
                        sl->shm_lh             = sv.h;
                        sl->shm_lvis           = sv.visible;
                        sl->shm_lfoc           = sv.focused;
                        sl->shm_lpop           = sv.is_popup;
                        sl->shm_lflags         = sv.flags;
                        sl->shm_lz_order       = sv.z_order;
                        sl->shm_lclip_count    = sv.clip_count;
                        sl->shm_lclip_overflow = sv.clip_overflow;
                        if (sv.clip_count > 0u) {
                            memcpy(sl->shm_lclips, sv.clips,
                                   (size_t)sv.clip_count * sizeof(stage3_clip_rect_t));
                        }
                        sl->shm_latched       = true;
                        snap[i].win_x         = sv.x;
                        snap[i].win_y         = sv.y;
                        snap[i].win_w         = sv.w;
                        snap[i].win_h         = sv.h;
                        snap[i].visible       = sv.visible;
                        snap[i].is_popup      = sv.is_popup;
                        snap[i].flags         = sv.flags;
                        snap[i].z_order       = sv.z_order;
                        snap[i].clip_count    = sv.clip_count;
                        snap[i].clip_overflow = sv.clip_overflow;
                        if (sv.clip_count > 0u) {
                            memcpy(snap[i].clips, sv.clips,
                                   (size_t)sv.clip_count * sizeof(stage3_clip_rect_t));
                        }
                    } else if (rc == SHM_V2_CONTENDED && sl->shm_latched) {
                        /* Keep previous latched IVSHMEM state on seqlock contention! */
                        snap[i].win_x         = sl->shm_lx;
                        snap[i].win_y         = sl->shm_ly;
                        snap[i].win_w         = sl->shm_lw;
                        snap[i].win_h         = sl->shm_lh;
                        snap[i].visible       = sl->shm_lvis;
                        snap[i].is_popup      = sl->shm_lpop;
                        snap[i].flags         = sl->shm_lflags;
                        snap[i].z_order       = sl->shm_lz_order;
                        snap[i].clip_count    = sl->shm_lclip_count;
                        snap[i].clip_overflow = sl->shm_lclip_overflow;
                        if (sl->shm_lclip_count > 0u) {
                            memcpy(snap[i].clips, sl->shm_lclips,
                                   (size_t)sl->shm_lclip_count * sizeof(stage3_clip_rect_t));
                        }
                    } else if (rc == SHM_V2_INACTIVE || (rc == SHM_V2_CLEARED && sl->shm_latched)) {
                        snap[i].visible = false;
                    }
                }
                bool live_vis = snap[i].attached && snap[i].visible &&
                                snap[i].win_w > 0u && snap[i].win_h > 0u;
                if (live_vis) {
                    if (sl->cur_db) {
                        sl->cur_db->refcnt++;
                        sl->cur_db->active_locks++;
                        snap[i].db = sl->cur_db;
                        if (sl->cur_rel_merger) {
                            snap[i].rel_merger = wl_syncobj_merger_ref(sl->cur_rel_merger);
                        }
                        if (c->win98_has_frame && snap[i].has_content && !snap[i].use_shm &&
                            sl->cur_acq_tl && !sl->cur_acq_consumed) {
                            snap[i].acq_tl = sync_tl_ref(sl->cur_acq_tl);
                            snap[i].acq_pt = sl->cur_acq_pt;
                            sl->cur_acq_consumed = true;
                        }
                    }
                    if (sl->shm_dirty && sl->shm_rgba && sl->shm_w > 0 && sl->shm_h > 0) {
                        size_t sz = (size_t)sl->shm_w * (size_t)sl->shm_h * 4u;
                        snap[i].shm_rgba_copy = (uint8_t *)malloc(sz);
                        if (snap[i].shm_rgba_copy) {
                            memcpy(snap[i].shm_rgba_copy, sl->shm_rgba, sz);
                            snap[i].shm_w = sl->shm_w;
                            snap[i].shm_h = sl->shm_h;
                        }
                        sl->shm_dirty = false;
                    }
                }
                /* Snapshot active Tombstone Hold (if live slot is not currently visible with content) */
                if (sl->tomb_active && !(live_vis && snap[i].has_content) &&
                    (c->win98_updates - sl->tomb_start_w98_upd) < 2ULL &&
                    snap_now < sl->tomb_until_ms) {
                    snap[i].tomb_active  = true;
                    snap[i].tomb_use_shm = sl->tomb_use_shm;
                    snap[i].tomb_epoch   = sl->tomb_epoch;
                    snap[i].tomb_gen     = sl->tomb_gen;
                    if (!sl->tomb_use_shm && sl->tomb_db) {
                        sl->tomb_db->refcnt++;
                        sl->tomb_db->active_locks++;
                        snap[i].tomb_db = sl->tomb_db;
                        if (sl->tomb_rel_merger) {
                            snap[i].tomb_rel_merger = wl_syncobj_merger_ref(sl->tomb_rel_merger);
                        }
                        if (c->win98_has_frame && sl->tomb_acq_tl && !sl->tomb_acq_consumed) {
                            snap[i].tomb_acq_tl = sync_tl_ref(sl->tomb_acq_tl);
                            snap[i].tomb_acq_pt = sl->tomb_acq_pt;
                            sl->tomb_acq_consumed = true;
                        }
                    } else if (sl->tomb_use_shm && sl->tomb_shm_dirty &&
                               sl->tomb_shm_rgba && sl->tomb_shm_w > 0u && sl->tomb_shm_h > 0u) {
                        size_t tsz = (size_t)sl->tomb_shm_w * (size_t)sl->tomb_shm_h * 4u;
                        snap[i].tomb_shm_rgba_copy = (uint8_t *)malloc(tsz);
                        if (snap[i].tomb_shm_rgba_copy) {
                            memcpy(snap[i].tomb_shm_rgba_copy, sl->tomb_shm_rgba, tsz);
                            snap[i].tomb_shm_w = sl->tomb_shm_w;
                            snap[i].tomb_shm_h = sl->tomb_shm_h;
                        }
                        sl->tomb_shm_dirty = false;
                    }
                    snap[i].tomb_x       = sl->tomb_x;
                    snap[i].tomb_y       = sl->tomb_y;
                    snap[i].tomb_w       = sl->tomb_w;
                    snap[i].tomb_h       = sl->tomb_h;
                    snap[i].tomb_buf_w   = (uint32_t)(sl->tomb_buf_w > 0 ? sl->tomb_buf_w : 0);
                    snap[i].tomb_buf_h   = (uint32_t)(sl->tomb_buf_h > 0 ? sl->tomb_buf_h : 0);
                    snap[i].tomb_surf_w  = (uint32_t)(sl->tomb_surf_w > 0 ? sl->tomb_surf_w : 0);
                    snap[i].tomb_surf_h  = (uint32_t)(sl->tomb_surf_h > 0 ? sl->tomb_surf_h : 0);
                    snap[i].tomb_uv_x    = sl->tomb_uv_x;
                    snap[i].tomb_uv_y    = sl->tomb_uv_y;
                    snap[i].tomb_uv_w    = sl->tomb_uv_w;
                    snap[i].tomb_uv_h    = sl->tomb_uv_h;
                    snap[i].tomb_z_order = sl->tomb_z_order;
                    snap[i].tomb_flags   = sl->tomb_flags;
                    snap[i].tomb_key_b   = sl->tomb_key_b;
                } else if (!live_vis && sl->attached && sl->has_content && sl->ever_shown_content &&
                           sl->last_mt_visible && !sl->is_popup && !sl->tomb_active &&
                           !c->shutting_down && snap[i].win_w > 0u && snap[i].win_h > 0u &&
                           (sl->cur_db != NULL || sl->use_shm)) {
                    /* Bridge Frame-0 hide gap between IVSHMEM visible=0 and Main-Thread tombstone arm */
                    snap[i].tomb_active  = true;
                    snap[i].tomb_use_shm = sl->use_shm;
                    snap[i].tomb_epoch   = sl->epoch;
                    snap[i].tomb_gen     = sl->buf_gen;
                    if (!sl->use_shm && sl->cur_db) {
                        sl->cur_db->refcnt++;
                        sl->cur_db->active_locks++;
                        snap[i].tomb_db = sl->cur_db;
                        if (sl->cur_rel_merger) {
                            snap[i].tomb_rel_merger = wl_syncobj_merger_ref(sl->cur_rel_merger);
                        }
                        if (c->win98_has_frame && sl->cur_acq_tl && !sl->cur_acq_consumed) {
                            snap[i].tomb_acq_tl = sync_tl_ref(sl->cur_acq_tl);
                            snap[i].tomb_acq_pt = sl->cur_acq_pt;
                            sl->cur_acq_consumed = true;
                        }
                    }
                    snap[i].tomb_x       = snap[i].win_x;
                    snap[i].tomb_y       = snap[i].win_y;
                    snap[i].tomb_w       = snap[i].win_w;
                    snap[i].tomb_h       = snap[i].win_h;
                    snap[i].tomb_buf_w   = snap[i].buf_w;
                    snap[i].tomb_buf_h   = snap[i].buf_h;
                    snap[i].tomb_surf_w  = snap[i].surf_w;
                    snap[i].tomb_surf_h  = snap[i].surf_h;
                    snap[i].tomb_uv_x    = snap[i].uv_x;
                    snap[i].tomb_uv_y    = snap[i].uv_y;
                    snap[i].tomb_uv_w    = snap[i].uv_w;
                    snap[i].tomb_uv_h    = snap[i].uv_h;
                    snap[i].tomb_z_order = snap[i].z_order;
                    snap[i].tomb_flags   = snap[i].flags;
                    snap[i].tomb_key_b   = snap[i].key_b;
                }
            }
        }
        pthread_mutex_unlock(&c->lock);

        if (!do_draw) {
            pthread_mutex_lock(&c->lock);
            continue;
        }

        /* 3. Lazily import any newly attached Stage-3 DMA-BUFs / upload SHM fallbacks */
        GLuint slot_tex[STAGE3_MAX_SLOTS] = {0};
        GLuint tomb_tex[STAGE3_MAX_SLOTS] = {0};
        for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
            if (snap[i].shm_rgba_copy) {
                if (!c->slots[i].shm_tex) {
                    glGenTextures(1, &c->slots[i].shm_tex);
                    set_tex_linear_clamp_rt(c->slots[i].shm_tex);
                }
                glBindTexture(GL_TEXTURE_2D, c->slots[i].shm_tex);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)snap[i].shm_w, (GLsizei)snap[i].shm_h,
                             0, GL_RGBA, GL_UNSIGNED_BYTE, snap[i].shm_rgba_copy);
                c->slots[i].shm_tex_epoch = snap[i].epoch;
                free(snap[i].shm_rgba_copy);
                snap[i].shm_rgba_copy = NULL;
            }
            if (!snap[i].use_shm && snap[i].db) {
                wl_dmabuf_buf_t *db = snap[i].db;
                if (!db->imported && !db->import_failed) {
                    db->egl_img = import_dmabuf_egl(c, db->width, db->height, db->format,
                                                    db->num_planes, db->fd, db->offset,
                                                    db->stride, db->modifier);
                    if (db->egl_img != EGL_NO_IMAGE_KHR) {
                        /* Kernel dma-buf ref is now held by EGLImage -> close FDs immediately! */
                        for (int p = 0; p < db->num_planes; p++) {
                            if (db->fd[p] >= 0) {
                                close(db->fd[p]);
                                db->fd[p] = -1;
                            }
                        }
                        glGenTextures(1, &db->gl_tex);
                        set_tex_linear_clamp_rt(db->gl_tex);
                        bind_egl_image_to_tex(c, db->gl_tex, db->egl_img);
                        db->last_bound_gen = snap[i].gen;
                        db->imported = true;
                        if (!c->rt_logged_dmabuf[i]) {
                            c->rt_logged_dmabuf[i] = true;
                            fprintf(stderr, "[win98-compositor] Slot %u ACTIVE: TRUE GPU DMA-BUF (%ux%u fourcc=0x%x mod=0x%llx)!\n",
                                    i, db->width, db->height, db->format, (unsigned long long)db->modifier[0]);
                        }
                    } else {
                        for (int p = 0; p < db->num_planes; p++) {
                            if (db->fd[p] >= 0) {
                                close(db->fd[p]);
                                db->fd[p] = -1;
                            }
                        }
                        db->import_failed = true;
                    }
                }
                if (db->imported && db->gl_tex) {
                    /* Re-bind EGLImage on new commit gen for implicit-sync slots on NVIDIA
                     * (including NVIDIA 555+ when a client uses implicit sync, #41). */
                    if (((!c->has_explicit_sync || c->is_nvidia) && !snap[i].rel_merger) &&
                        db->last_bound_gen != snap[i].gen) {
                        bind_egl_image_to_tex(c, db->gl_tex, db->egl_img);
                        db->last_bound_gen = snap[i].gen;
                    }
                    slot_tex[i] = db->gl_tex;
                }
            } else if (snap[i].use_shm && c->slots[i].shm_tex &&
                       c->slots[i].shm_tex_epoch == snap[i].epoch && snap[i].epoch != 0u) {
                slot_tex[i] = c->slots[i].shm_tex;
            }
            if (snap[i].tomb_shm_rgba_copy) {
                if (!c->slots[i].tomb_shm_tex) {
                    glGenTextures(1, &c->slots[i].tomb_shm_tex);
                    set_tex_linear_clamp_rt(c->slots[i].tomb_shm_tex);
                }
                glBindTexture(GL_TEXTURE_2D, c->slots[i].tomb_shm_tex);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA,
                             (GLsizei)snap[i].tomb_shm_w, (GLsizei)snap[i].tomb_shm_h,
                             0, GL_RGBA, GL_UNSIGNED_BYTE, snap[i].tomb_shm_rgba_copy);
                c->slots[i].tomb_shm_tex_epoch = snap[i].tomb_epoch;
                free(snap[i].tomb_shm_rgba_copy);
                snap[i].tomb_shm_rgba_copy = NULL;
            }
            if (snap[i].tomb_active) {
                if (!snap[i].tomb_use_shm && snap[i].tomb_db) {
                    wl_dmabuf_buf_t *tdb = snap[i].tomb_db;
                    if (!tdb->imported && !tdb->import_failed) {
                        tdb->egl_img = import_dmabuf_egl(c, tdb->width, tdb->height, tdb->format,
                                                         tdb->num_planes, tdb->fd, tdb->offset,
                                                         tdb->stride, tdb->modifier);
                        if (tdb->egl_img != EGL_NO_IMAGE_KHR) {
                            for (int p = 0; p < tdb->num_planes; p++) {
                                if (tdb->fd[p] >= 0) {
                                    close(tdb->fd[p]);
                                    tdb->fd[p] = -1;
                                }
                            }
                            glGenTextures(1, &tdb->gl_tex);
                            set_tex_linear_clamp_rt(tdb->gl_tex);
                            bind_egl_image_to_tex(c, tdb->gl_tex, tdb->egl_img);
                            tdb->last_bound_gen = snap[i].tomb_gen;
                            tdb->imported = true;
                        } else {
                            for (int p = 0; p < tdb->num_planes; p++) {
                                if (tdb->fd[p] >= 0) {
                                    close(tdb->fd[p]);
                                    tdb->fd[p] = -1;
                                }
                            }
                            tdb->import_failed = true;
                        }
                    }
                    if (tdb->imported && tdb->gl_tex) {
                        if (((!c->has_explicit_sync || c->is_nvidia) && !snap[i].tomb_rel_merger) &&
                            tdb->last_bound_gen != snap[i].tomb_gen) {
                            bind_egl_image_to_tex(c, tdb->gl_tex, tdb->egl_img);
                            tdb->last_bound_gen = snap[i].tomb_gen;
                        }
                        tomb_tex[i] = tdb->gl_tex;
                    }
                } else if (snap[i].tomb_use_shm && snap[i].tomb_epoch != 0u) {
                    if (c->slots[i].tomb_shm_tex &&
                        c->slots[i].tomb_shm_tex_epoch == snap[i].tomb_epoch) {
                        tomb_tex[i] = c->slots[i].tomb_shm_tex;
                    } else if (c->slots[i].shm_tex &&
                               c->slots[i].shm_tex_epoch == snap[i].tomb_epoch) {
                        tomb_tex[i] = c->slots[i].shm_tex;
                    }
                }
            }
        }

        if (cur_rgba_upload) {
            if (!c->gl_cur_tex) {
                glGenTextures(1, &c->gl_cur_tex);
                glBindTexture(GL_TEXTURE_2D, c->gl_cur_tex);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            } else {
                glBindTexture(GL_TEXTURE_2D, c->gl_cur_tex);
            }
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)cur_w, (GLsizei)cur_h,
                         0, GL_RGBA, GL_UNSIGNED_BYTE, cur_rgba_upload);
            free(cur_rgba_upload);
            cur_rgba_upload = NULL;
            c->gl_cur_rt_tex_gen = cur_tex_gen;
        }

        /* 4. Draw composite frame (wrapped in non-blocking 4-slot GL_TIME_ELAPSED_EXT ring) */
        poll_timer_queries_rt(c);
        uint64_t cpu_draw_t0 = now_us();
        bool tq_started = false;
        int  tq_slot    = c->timer_query_idx;
        if (c->has_timer_query && !c->timer_query_pending[tq_slot]) {
            if (!c->timer_query_checked) {
                while (glGetError() != GL_NO_ERROR) {}
            }
            c->glBeginQueryEXT(GL_TIME_ELAPSED_EXT, c->timer_queries[tq_slot]);
            if (!c->timer_query_checked && glGetError() != GL_NO_ERROR) {
                fprintf(stderr, "[win98-compositor] WARN: glBeginQueryEXT(GL_TIME_ELAPSED_EXT) failed -> disabling GPU timer queries (CPU fallback)\n");
                c->has_timer_query = false;
                c->timer_query_checked = true;
            } else {
                tq_started = true;
            }
        }

        uint32_t gw = c->win98_rt_w;
        uint32_t gh = c->win98_rt_h;
        GLuint active_w98_tex = (c->win98_is_dmabuf && c->win98_shadow_valid && c->win98_shadow_tex)
                                ? c->win98_shadow_tex : c->win98_tex;
        int active_w98_yflip  = (active_w98_tex == c->win98_shadow_tex && c->win98_shadow_valid)
                                ? 0 : (c->win98_y0_top ? 1 : 0);

        int vpx, vpy, vpw, vph;
        compute_viewport_dims(win_w, win_h, (int)gw, (int)gh, &vpx, &vpy, &vpw, &vph);

        if (!(c->win98_has_frame && active_w98_tex && gw > 0 && gh > 0 &&
              vpx == 0 && vpy == 0 && vpw == win_w && vph == win_h)) {
            glViewport(0, 0, win_w, win_h);
            glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
        }

        int n_act = 0;
        int n_draw = 0;
        int n_tomb = 0;
        bool active_drawn[STAGE3_MAX_SLOTS];
        bool tomb_drawn[STAGE3_MAX_SLOTS];
        memset(active_drawn, 0, sizeof(active_drawn));
        memset(tomb_drawn, 0, sizeof(tomb_drawn));
        composite_draw_item_t draw_items[STAGE3_MAX_SLOTS];
        memset(draw_items, 0, sizeof(draw_items));
        float w98_uv_rect[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
        if (!(active_w98_tex == c->win98_shadow_tex && c->win98_shadow_valid) &&
            c->win98_is_dmabuf && gw > 0u && gh > 0u) {
            float bw = (float)(c->win98_backing_w ? c->win98_backing_w : gw);
            float bh = (float)(c->win98_backing_h ? c->win98_backing_h : gh);
            w98_uv_rect[0] = (float)c->win98_crop_x / bw;
            w98_uv_rect[1] = (float)c->win98_crop_y / bh;
            w98_uv_rect[2] = (float)gw / bw;
            w98_uv_rect[3] = (float)gh / bh;
        }
        EGLSyncKHR draw_fence = EGL_NO_SYNC_KHR;
        bool draw_fence_is_native = false;
        if (c->win98_has_frame && active_w98_tex && gw > 0 && gh > 0) {
            /* Non-blocking explicit sync GPU acquire wait (materialization already assured on Main Thread!) */
            if (c->has_explicit_sync && c->drm_fd >= 0 &&
                c->eglCreateSyncKHR && c->eglWaitSyncKHR && c->eglDestroySyncKHR) {
                for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
                    if (snap[i].acq_tl) {
                        int sync_fd = wl_syncobj_export_sync_file(c->drm_fd,
                                                                  snap[i].acq_tl->handle,
                                                                  snap[i].acq_pt);
                        if (sync_fd >= 0) {
                            EGLint sattr[] = { EGL_SYNC_NATIVE_FENCE_FD_ANDROID, sync_fd, EGL_NONE };
                            EGLSyncKHR acq = c->eglCreateSyncKHR(c->egl_dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, sattr);
                            if (acq != EGL_NO_SYNC_KHR) {
                                c->eglWaitSyncKHR(c->egl_dpy, acq, 0);
                                c->eglDestroySyncKHR(c->egl_dpy, acq);
                            } else {
                                close(sync_fd);
                            }
                        }
                        sync_tl_unref(snap[i].acq_tl);
                        snap[i].acq_tl = NULL;
                    }
                    if (snap[i].tomb_acq_tl) {
                        int tsync_fd = wl_syncobj_export_sync_file(c->drm_fd,
                                                                   snap[i].tomb_acq_tl->handle,
                                                                   snap[i].tomb_acq_pt);
                        if (tsync_fd >= 0) {
                            EGLint tsattr[] = { EGL_SYNC_NATIVE_FENCE_FD_ANDROID, tsync_fd, EGL_NONE };
                            EGLSyncKHR tacq = c->eglCreateSyncKHR(c->egl_dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, tsattr);
                            if (tacq != EGL_NO_SYNC_KHR) {
                                c->eglWaitSyncKHR(c->egl_dpy, tacq, 0);
                                c->eglDestroySyncKHR(c->egl_dpy, tacq);
                            } else {
                                close(tsync_fd);
                            }
                        }
                        sync_tl_unref(snap[i].tomb_acq_tl);
                        snap[i].tomb_acq_tl = NULL;
                    }
                }
            }

            /* Collect all visible live slots + active tombstones into sorted back-to-front draw list */
            for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
                bool live_ok = snap[i].attached && snap[i].visible && snap[i].has_content &&
                               slot_tex[i] != 0 && snap[i].win_w > 0 && snap[i].win_h > 0 &&
                               snap[i].buf_w > 0 && snap[i].buf_h > 0;
                if (live_ok) {
                    bool clip_valid = (snap[i].flags & S3SHM_CLIP_VALID) != 0u;
                    bool dragging   = (snap[i].flags & S3SHM_DRAGGING) != 0u;
                    bool is_fs      = (snap[i].flags & S3SHM_FULLSCREEN) != 0u;
                    /* True C1 Hybrid mode split:
                     * - Popups (Steam toasts, dropdown menus, tooltips): Mode 1 (SYSRGN clip-rects
                     *   + premultiplied ARGB8888 alpha blending, back-to-front by Win98 z_order).
                     * - Fullscreen games (when steady & unclipped): Mode 1 -> 1-fetch prog_fs bypass
                     *   (instantly dropping to Mode 0 on Frame 0 whenever fs_win98_guard fires).
                     * - Windowed non-popups (Steam, Discord, Falkon): Mode 0 (128x128 Dark Phase-Key
                     *   + 1:1 edge-clamp + Tombstone) -> 0.00ms Frame-0 Start Menu & Win98 Z-order,
                     *   zero 33ms clip-rect lag/chroma-leak, and zero full-window GL_BLEND stall! */
                    bool mode1 = false;
                    if (snap[i].is_popup) {
                        mode1 = clip_valid && !snap[i].clip_overflow;
                    } else if (is_fs && !dragging && clip_valid && !snap[i].clip_overflow &&
                               !fs_win98_guard && !snap[i].has_alpha) {
                        mode1 = true;
                    }
                    /* Popups NEVER fall back to Mode 0 (unpainted ARGB8888 popups must remain visible!) */
                    bool synth_popup_clip = false;
                    int pop_x0 = 0, pop_y0 = 0, pop_x1 = 0, pop_y1 = 0;
                    if (snap[i].is_popup && !mode1) {
                        mode1 = true;
                        synth_popup_clip = true;
                        pop_x0 = (int)snap[i].win_x;
                        pop_y0 = (int)snap[i].win_y;
                        pop_x1 = pop_x0 + (int)snap[i].win_w;
                        pop_y1 = pop_y0 + (int)snap[i].win_h;
                        if (pop_x0 < 0) pop_x0 = 0;
                        if (pop_y0 < 0) pop_y0 = 0;
                        if (pop_x1 > (int)gw) pop_x1 = (int)gw;
                        if (pop_y1 > (int)gh) pop_y1 = (int)gh;
                        if (pop_x1 <= pop_x0 || pop_y1 <= pop_y0) {
                            continue;
                        }
                    }
                    if (mode1 && !synth_popup_clip && snap[i].clip_count == 0u) {
                        continue;
                    }
                    composite_draw_item_t *di = &draw_items[n_draw++];
                    di->slot_idx      = (int)i;
                    di->key_slot_idx  = (snap[i].key_b >= 3u && snap[i].key_b < 3u + STAGE3_MAX_SLOTS)
                                        ? (int)(snap[i].key_b - 3u) : (int)i;
                    di->tex           = slot_tex[i];
                    di->is_tombstone  = false;
                    di->is_popup      = snap[i].is_popup;
                    di->has_alpha     = snap[i].has_alpha;
                    di->use_mode1     = mode1;
                    di->scale_to_rect = ((snap[i].flags & S3SHM_FULLSCREEN) != 0u);
                    di->flags         = snap[i].flags;
                    di->z_order       = snap[i].z_order;
                    di->win_x         = snap[i].win_x;
                    di->win_y         = snap[i].win_y;
                    di->win_w         = snap[i].win_w;
                    di->win_h         = snap[i].win_h;
                    di->buf_w         = snap[i].buf_w;
                    di->buf_h         = snap[i].buf_h;
                    di->surf_w        = snap[i].surf_w ? snap[i].surf_w : snap[i].buf_w;
                    di->surf_h        = snap[i].surf_h ? snap[i].surf_h : snap[i].buf_h;
                    di->uv_x          = snap[i].uv_x;
                    di->uv_y          = snap[i].uv_y;
                    di->uv_w          = snap[i].uv_w;
                    di->uv_h          = snap[i].uv_h;
                    if (synth_popup_clip) {
                        di->clip_count    = 1u;
                        di->clip_overflow = false;
                        di->clips[0].x0   = (int16_t)pop_x0;
                        di->clips[0].y0   = (int16_t)pop_y0;
                        di->clips[0].x1   = (int16_t)pop_x1;
                        di->clips[0].y1   = (int16_t)pop_y1;
                    } else {
                        di->clip_count    = snap[i].clip_count;
                        di->clip_overflow = snap[i].clip_overflow;
                        if (snap[i].clip_count > 0u) {
                            memcpy(di->clips, snap[i].clips,
                                   (size_t)snap[i].clip_count * sizeof(stage3_clip_rect_t));
                        }
                    }
                    active_drawn[i] = true;
                    n_act++;
                } else if (snap[i].tomb_active && tomb_tex[i] != 0 &&
                           snap[i].tomb_w > 0 && snap[i].tomb_h > 0 &&
                           snap[i].tomb_buf_w > 0 && snap[i].tomb_buf_h > 0) {
                    composite_draw_item_t *di = &draw_items[n_draw++];
                    di->slot_idx      = (int)i;
                    di->key_slot_idx  = (snap[i].tomb_key_b >= 3u && snap[i].tomb_key_b < 3u + STAGE3_MAX_SLOTS)
                                        ? (int)(snap[i].tomb_key_b - 3u) : (int)i;
                    di->tex           = tomb_tex[i];
                    di->is_tombstone  = true;
                    di->is_popup      = false;
                    di->has_alpha     = false;
                    di->use_mode1     = false;
                    di->scale_to_rect = ((snap[i].tomb_flags & S3SHM_FULLSCREEN) != 0u);
                    di->flags         = snap[i].tomb_flags;
                    di->z_order       = snap[i].tomb_z_order;
                    di->win_x         = snap[i].tomb_x;
                    di->win_y         = snap[i].tomb_y;
                    di->win_w         = snap[i].tomb_w;
                    di->win_h         = snap[i].tomb_h;
                    di->buf_w         = snap[i].tomb_buf_w;
                    di->buf_h         = snap[i].tomb_buf_h;
                    di->surf_w        = snap[i].tomb_surf_w ? snap[i].tomb_surf_w : snap[i].tomb_buf_w;
                    di->surf_h        = snap[i].tomb_surf_h ? snap[i].tomb_surf_h : snap[i].tomb_buf_h;
                    di->uv_x          = snap[i].tomb_uv_x;
                    di->uv_y          = snap[i].tomb_uv_y;
                    di->uv_w          = snap[i].tomb_uv_w;
                    di->uv_h          = snap[i].tomb_uv_h;
                    di->clip_count    = 0u;
                    di->clip_overflow = false;
                    tomb_drawn[i] = true;
                    n_tomb++;
                    n_act++;
                }
            }

            /* Sort strictly back-to-front by z_order (tie-break: tombstones, non-popup, lower slot) */
            for (int sa = 1; sa < n_draw; sa++) {
                composite_draw_item_t key_it = draw_items[sa];
                int sb = sa - 1;
                while (sb >= 0 && draw_item_before(&key_it, &draw_items[sb])) {
                    draw_items[sb + 1] = draw_items[sb];
                    sb--;
                }
                draw_items[sb + 1] = key_it;
            }

            render_composite_pass_rt(c, active_w98_tex, active_w98_yflip, w98_uv_rect,
                                     gw, gh, vpx, vpy, vpw, vph,
                                     draw_items, n_draw, n_tomb);
        }

        /* VSync-latched GL Cursor pass: reads latest atomic host pointer coords right before
         * flush so cursor movement is 100% locked to monitor VBlank (zero scanline split/flicker!). */
        if (c->use_gl_cursor && cur_visible && c->gl_cur_tex != 0 &&
            c->gl_cur_rt_tex_gen != 0ULL &&
            cur_w > 0 && cur_h > 0 && win_w > 0 && win_h > 0) {
            int mx = __atomic_load_n(&c->gl_cur_x, __ATOMIC_ACQUIRE);
            int my = __atomic_load_n(&c->gl_cur_y, __ATOMIC_ACQUIRE);
            int dw = cur_w, dh = cur_h;
            int dhx = cur_hx, dhy = cur_hy;
            if (cur_scale_guest && gw > 0u && gh > 0u && vpw > 0 && vph > 0) {
                double sx = (double)vpw / (double)gw;
                double sy = (double)vph / (double)gh;
                if (sx < 0.98 || sx > 1.02 || sy < 0.98 || sy > 1.02) {
                    dw  = (int)(cur_w * sx + 0.5);
                    dh  = (int)(cur_h * sy + 0.5);
                    dhx = (int)(cur_hx * sx + 0.5);
                    dhy = (int)(cur_hy * sy + 0.5);
                    if (dw < 8) dw = 8;
                    if (dh < 8) dh = 8;
                    if (dw > 128) dw = 128;
                    if (dh > 128) dh = 128;
                }
            }
            if (dhx < 0) dhx = 0;
            if (dhy < 0) dhy = 0;
            if (dhx >= dw) dhx = dw - 1;
            if (dhy >= dh) dhy = dh - 1;

            int px0 = mx - dhx;
            int py0 = my - dhy;
            int px1 = px0 + dw;
            int py1 = py0 + dh;
            float ndc_x0    = ((float)px0 / (float)win_w) * 2.0f - 1.0f;
            float ndc_x1    = ((float)px1 / (float)win_w) * 2.0f - 1.0f;
            float ndc_y_top = 1.0f - ((float)py0 / (float)win_h) * 2.0f;
            float ndc_y_bot = 1.0f - ((float)py1 / (float)win_h) * 2.0f;

            glViewport(0, 0, win_w, win_h);
            glBindVertexArray(c->vao);
            glDisable(GL_SCISSOR_TEST);
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            glUseProgram(c->prog_cursor);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, c->gl_cur_tex);
            glUniform4f(c->u_cur_ndc_rect, ndc_x0, ndc_y_bot, ndc_x1, ndc_y_top);
            glUniform4f(c->u_cur_uv_bounds, 0.0f, 0.0f, 1.0f, 1.0f);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            glDisable(GL_BLEND);
        }

        if (tq_started) {
            c->glEndQueryEXT(GL_TIME_ELAPSED_EXT);
            if (!c->timer_query_checked) {
                c->timer_query_checked = true;
                if (glGetError() != GL_NO_ERROR) {
                    fprintf(stderr, "[win98-compositor] WARN: glEndQueryEXT(GL_TIME_ELAPSED_EXT) failed -> disabling GPU timer queries (CPU fallback)\n");
                    c->has_timer_query = false;
                }
            }
            if (c->has_timer_query) {
                c->timer_query_pending[tq_slot] = true;
                c->timer_query_age[tq_slot] = 0u;
                c->timer_query_idx = (tq_slot + 1) & 3;
            }
        }

        /* Optional SIGUSR1 or PrintScreen (#50) true native guest-resolution FBO screenshot */
        if ((do_dump || do_shot) && c->win98_has_frame && active_w98_tex &&
            gw > 0 && gh > 0 && gw <= 4096 && gh <= 4096) {
            GLuint fbo = 0, ftex = 0;
            glGenFramebuffers(1, &fbo);
            glGenTextures(1, &ftex);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, ftex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)gw, (GLsizei)gh,
                         0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ftex, 0);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
                render_composite_pass_rt(c, active_w98_tex, active_w98_yflip, w98_uv_rect,
                                         gw, gh, 0, 0, (int)gw, (int)gh,
                                         draw_items, n_draw, n_tomb);
                size_t npx = (size_t)gw * (size_t)gh;
                uint8_t *rgba = (uint8_t *)malloc(npx * 4u);
                if (rgba) {
                    glPixelStorei(GL_PACK_ALIGNMENT, 1);
                    glReadPixels(0, 0, (GLsizei)gw, (GLsizei)gh, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
                    if (do_shot) {
                        shot_job_t *job = (shot_job_t *)calloc(1, sizeof(*job));
                        uint8_t *shot_rgba = do_dump ? (uint8_t *)malloc(npx * 4u) : rgba;
                        if (job && shot_rgba) {
                            if (do_dump) memcpy(shot_rgba, rgba, npx * 4u);
                            else rgba = NULL; /* transferred ownership to detached worker */
                            job->rgba = shot_rgba;
                            job->gw   = gw;
                            job->gh   = gh;
                            job->mode = do_shot;
                            job->cx   = shot_cx;
                            job->cy   = shot_cy;
                            job->cw   = shot_cw;
                            job->ch   = shot_ch;
                            job->seq  = ++c->shot_seq;
                            pthread_t stid;
                            if (pthread_create(&stid, NULL, shot_worker_fn, job) == 0) {
                                pthread_detach(stid);
                            } else {
                                free(job->rgba);
                                free(job);
                            }
                        } else {
                            if (do_dump) free(shot_rgba);
                            free(job);
                        }
                    }
                    if (do_dump && rgba) {
                        uint8_t *rgb = (uint8_t *)malloc(npx * 3u);
                        if (rgb) {
                            for (uint32_t y = 0; y < gh; y++) {
                                const uint8_t *sr = rgba + (size_t)(gh - 1u - y) * (size_t)gw * 4u;
                                uint8_t *dr = rgb + (size_t)y * (size_t)gw * 3u;
                                for (uint32_t x = 0; x < gw; x++) {
                                    dr[x * 3 + 0] = sr[x * 4 + 0];
                                    dr[x * 3 + 1] = sr[x * 4 + 1];
                                    dr[x * 3 + 2] = sr[x * 4 + 2];
                                }
                            }
                            /* Alpha-blend active hardware cursor into native screenshot if visible */
                            pthread_mutex_lock(&c->lock);
                            if (c->cursor_shown && c->cursor_argb && c->cursor_w > 0 && c->cursor_h > 0) {
                                const uint32_t *cpx = (const uint32_t *)c->cursor_argb;
                                int cx0 = c->cursor_x - c->cursor_hx;
                                int cy0 = c->cursor_y - c->cursor_hy;
                                int cw  = c->cursor_w;
                                int ch  = c->cursor_h;
                                for (int cy = 0; cy < ch; cy++) {
                                    int dy = cy0 + cy;
                                    if (dy < 0 || (uint32_t)dy >= gh) continue;
                                    for (int cx = 0; cx < cw; cx++) {
                                        int dx = cx0 + cx;
                                        if (dx < 0 || (uint32_t)dx >= gw) continue;
                                        uint32_t p = cpx[cy * cw + cx];
                                        uint32_t a = (p >> 24) & 0xFFu;
                                        if (a == 0) continue;
                                        uint8_t *dp = rgb + ((size_t)dy * (size_t)gw + (size_t)dx) * 3u;
                                        uint32_t r = (p >> 16) & 0xFFu;
                                        uint32_t g = (p >>  8) & 0xFFu;
                                        uint32_t b =  p        & 0xFFu;
                                        if (a == 255u) {
                                            dp[0] = (uint8_t)r;
                                            dp[1] = (uint8_t)g;
                                            dp[2] = (uint8_t)b;
                                        } else {
                                            uint32_t inv = 255u - a;
                                            dp[0] = (uint8_t)((r * a + dp[0] * inv + 127u) / 255u);
                                            dp[1] = (uint8_t)((g * a + dp[1] * inv + 127u) / 255u);
                                            dp[2] = (uint8_t)((b * a + dp[2] * inv + 127u) / 255u);
                                        }
                                    }
                                }
                            }
                            pthread_mutex_unlock(&c->lock);
                            FILE *fp = fopen("/tmp/win98-native-shot.ppm.tmp", "wb");
                            if (fp) {
                                fprintf(fp, "P6\n%u %u\n255\n", gw, gh);
                                fwrite(rgb, 1, npx * 3u, fp);
                                fclose(fp);
                                rename("/tmp/win98-native-shot.ppm.tmp", "/tmp/win98-native-shot.ppm");
                                fprintf(stderr, "[win98-compositor] Saved native %ux%u composited screenshot -> /tmp/win98-native-shot.ppm\n", gw, gh);
                            }
                            free(rgb);
                        }
                    }
                    free(rgba);
                }
            }
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glDeleteFramebuffers(1, &fbo);
            glDeleteTextures(1, &ftex);
        }

        /* Insert GPU completion fence covering all Stage-3 DMA-BUF sampling (including optional dump) */
        if (n_act > 0 && c->eglCreateSyncKHR && c->eglDestroySyncKHR) {
            if (c->has_explicit_sync && c->eglDupNativeFenceFDANDROID) {
                draw_fence = c->eglCreateSyncKHR(c->egl_dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL);
                if (draw_fence != EGL_NO_SYNC_KHR) {
                    draw_fence_is_native = true;
                }
            }
            if (draw_fence == EGL_NO_SYNC_KHR && c->has_fence_sync) {
                draw_fence = c->eglCreateSyncKHR(c->egl_dpy, EGL_SYNC_FENCE_KHR, NULL);
            }
        }

        /* Flush GPU draw BEFORE VSync wait (never glFinish() — on NVIDIA X11 glFinish busy-spins). */
        glFlush();
        if (!c->has_timer_query) {
            uint64_t cpu_draw_us = now_us() - cpu_draw_t0;
            update_rolling_draw_time_rt(c, cpu_draw_us);
        }

        /* Merge explicit-sync native GPU read fence immediately after glFlush() (ZERO CPU wait!) */
        bool exported_rel = false;
        bool any_implicit_db = false;
        for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
            if ((active_drawn[i] && snap[i].db && !snap[i].rel_merger) ||
                (tomb_drawn[i] && snap[i].tomb_db && !snap[i].tomb_rel_merger)) {
                any_implicit_db = true;
            }
        }
        if (draw_fence != EGL_NO_SYNC_KHR && draw_fence_is_native &&
            c->has_explicit_sync && c->drm_fd >= 0 && c->eglDupNativeFenceFDANDROID) {
            int rel_fd = c->eglDupNativeFenceFDANDROID(c->egl_dpy, draw_fence);
            if (rel_fd >= 0) {
                for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
                    if (active_drawn[i] && snap[i].rel_merger) {
                        wl_syncobj_merger_add_fence_fd(snap[i].rel_merger, rel_fd);
                    }
                    if (tomb_drawn[i] && snap[i].tomb_rel_merger) {
                        wl_syncobj_merger_add_fence_fd(snap[i].tomb_rel_merger, rel_fd);
                    }
                }
                close(rel_fd);
                exported_rel = true;
                if (!any_implicit_db) {
                    c->eglDestroySyncKHR(c->egl_dpy, draw_fence);
                    draw_fence = EGL_NO_SYNC_KHR;
                }
            }
        }

        /* Gamescope-model Latch-Time wakeup: fire wl_surface.frame callbacks (and unlock
         * explicit-sync buffers already handed their merged fence or not sampled in this draw)
         * BEFORE eglSwapBuffers(1) blocks -> gives ALL FIFO apps the full 16.7ms budget! */
        {
            bool any_latched = false;
            pthread_mutex_lock(&c->lock);
            for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
                if (snap[i].attached && !snap[i].occluded) {
                    c->slots[i].latched_frame = true;
                    if (snap[i].cb_seq > c->slots[i].latched_cb_seq) {
                        c->slots[i].latched_cb_seq = snap[i].cb_seq;
                    }
                    any_latched = true;
                }
                if (snap[i].db && snap[i].rel_merger && (exported_rel || !active_drawn[i])) {
                    rt_done_item_t *it = (rt_done_item_t *)malloc(sizeof(*it));
                    if (it) {
                        it->db = snap[i].db;
                        it->rel_merger = snap[i].rel_merger;
                        it->next = NULL;
                        if (c->rt_done_tail) c->rt_done_tail->next = it;
                        else c->rt_done_head = it;
                        c->rt_done_tail = it;
                        snap[i].db = NULL;
                        snap[i].rel_merger = NULL;
                        any_latched = true;
                    }
                }
            }
            pthread_mutex_unlock(&c->lock);
            if (any_latched && c->latch_done_efd >= 0) {
                uint64_t one_l = 1;
                ssize_t wr_l = write(c->latch_done_efd, &one_l, sizeof(one_l));
                (void)wr_l;
            }
        }

        /* 5. Present on physical monitor (Tear-free VSync + Direct Flip + 1-frame max queue) */
        uint64_t pre_msc = 0ULL, pre_ust = 0ULL;
        bool have_pre_msc = false;
        {
            bool wake_before_swap = false;
            pthread_mutex_lock(&c->lock);
            int want_iv = (c->allow_tearing && c->low_latency_present) ? 0 : 1;
            c->in_swap             = true;
            c->in_swap_shadow_safe = (active_w98_tex == c->win98_shadow_tex && c->win98_shadow_valid);
            /* Belt-and-suspenders: NEVER enter a 16.67 ms eglSwapBuffers(1) sleep with a
             * parked UpdateDMABUF reply (which holds QEMU's renderer_blocked=1)! */
            if (c->in_swap_shadow_safe && c->pending_update_inv != NULL) {
                c->win98_update_done_seq    = c->win98_update_seq;
                c->win98_update_reply_ready = true;
                wake_before_swap            = true;
            }
            pthread_mutex_unlock(&c->lock);
            if (wake_before_swap) {
                uint64_t one = 1;
                ssize_t wr = write(c->draw_done_efd, &one, sizeof(one));
                (void)wr;
            }
            if (want_iv != cur_swap_iv) {
                eglSwapInterval(c->egl_dpy, want_iv);
                cur_swap_iv = want_iv;
                fprintf(stderr, "[win98-compositor] Present pacing -> %s (eglSwapInterval=%d)\n",
                        want_iv == 0 ? "LOW-LATENCY TEARING (opt-in)" : "LOW-QUEUE VSYNC TEAR-FREE", want_iv);
            }
            /* On non-NVIDIA (Mesa DRI3 / AMD / Intel), sample exact pre-swap MSC so we can
             * wait for pre_msc + 1 right after eglSwapBuffers(1): enforces 1-frame max queue
             * depth (parity with NVIDIA __GL_MaxFramesAllowed=1) and anchors sawtooth late-latch
             * to exact hardware CLOCK_MONOTONIC VBlank ust. */
            if (cur_swap_iv == 1 && c->vblank_ready) {
                have_pre_msc = vblank_wait_msc_rt(c, 0ULL, 0ULL, &pre_msc, &pre_ust, 5);
                if (have_pre_msc && pre_ust > 0ULL) {
                    vblank_record_sample_rt(c, pre_msc, pre_ust, now_us(), false);
                }
            }
        }
        eglSwapBuffers(c->egl_dpy, c->egl_surf);

        /* Non-NVIDIA (Mesa DRI3 / AMD / Intel) 1-frame queue barrier & exact VBlank anchor:
         * Mesa DRI3 eglSwapBuffers(1) submits PresentPixmap asynchronously into a 3-4 buffer
         * swapchain and returns immediately (~0.2 ms). Waiting for pre_msc + 1 (~2-3 ms after
         * sawtooth late-latch, with QEMU and Portal apps already unblocked) guarantees <= 1
         * frame queued in Mesa and wakes right on the hardware VBlank edge. */
        uint64_t done_msc = 0ULL, done_ust = 0ULL;
        bool have_done_msc = false;
        if (cur_swap_iv == 1 && c->vblank_ready) {
            uint64_t per_wait = (c->vblank_period_us >= 2500ULL) ? c->vblank_period_us
                              : ((c->monitor_period_us >= 2500ULL) ? c->monitor_period_us : 16667ULL);
            int vb_to_ms = (int)(per_wait / 1000ULL) * 2 + 15;
            if (vb_to_ms < 25) vb_to_ms = 25;
            if (vb_to_ms > 80) vb_to_ms = 80;
            uint64_t target_msc = have_pre_msc ? (pre_msc + 1ULL) : 0ULL;
            have_done_msc = vblank_wait_msc_rt(c, target_msc, 0ULL, &done_msc, &done_ust, vb_to_ms);
            if (have_done_msc && done_ust > 0ULL) {
                vblank_record_sample_rt(c, done_msc, done_ust, now_us(), target_msc > 0ULL);
            }
        }

        if (c->viotime_shm) {
            uint64_t per_u64 = (c->vblank_period_us >= 2500ULL) ? c->vblank_period_us
                             : ((c->monitor_period_us >= 2500ULL) ? c->monitor_period_us : 16667ULL);
            __atomic_store_n(&c->viotime_shm->vblank_period_us, (uint32_t)per_u64, __ATOMIC_RELAXED);
            __atomic_store_n(&c->viotime_shm->vblank_flags, (cur_swap_iv == 1) ? 1u : 0u, __ATOMIC_RELAXED);
            __atomic_add_fetch(&c->viotime_shm->vblank_seq, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&c->viotime_shm->vblank_magic, VIOTIME_VBLANK_MAGIC, __ATOMIC_RELEASE);
        }
        {
            pthread_mutex_lock(&c->lock);
            c->in_swap             = false;
            c->in_swap_shadow_safe = false;
            pthread_mutex_unlock(&c->lock);
            uint64_t swap_now = now_us();
            if (did_late_latch && cur_swap_iv == 1 && c->vblank_synced) {
                /* True hardware VBlank-miss detection: only penalize when sawtooth late-latch
                 * actually slipped past latch_base_msc + 1 (never falsely penalize normal idle
                 * pauses between user mouse movements!). */
                bool missed_vb = (have_pre_msc && pre_msc > latch_base_msc) ||
                                 (have_done_msc && done_msc > (latch_base_msc + 1ULL));
                if (missed_vb) {
                    c->adaptive_miss_margin_us += 500ULL;
                    if (c->adaptive_miss_margin_us > 4000ULL) c->adaptive_miss_margin_us = 4000ULL;
                } else if (c->adaptive_miss_margin_us > 0ULL) {
                    c->adaptive_miss_margin_us = (c->adaptive_miss_margin_us > 50ULL)
                                                 ? (c->adaptive_miss_margin_us - 50ULL) : 0ULL;
                }
            }
            c->last_swap_done_us = swap_now;
        }

        /* Wait on GPU completion fence ONLY when explicit-sync export did not cover all active buffers */
        if (draw_fence != EGL_NO_SYNC_KHR) {
            if ((!exported_rel || any_implicit_db) && c->eglClientWaitSyncKHR) {
                c->eglClientWaitSyncKHR(c->egl_dpy, draw_fence, 0, 30000000ULL);
            }
            c->eglDestroySyncKHR(c->egl_dpy, draw_fence);
            draw_fence = EGL_NO_SYNC_KHR;
        } else if (n_act > 0 && (any_implicit_db || !exported_rel)) {
            glFinish();
        }

        /* Drop any unused acquire timeline refs (e.g. if win98_has_frame became false) */
        for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
            if (snap[i].acq_tl) {
                sync_tl_unref(snap[i].acq_tl);
                snap[i].acq_tl = NULL;
            }
            if (snap[i].tomb_acq_tl) {
                sync_tl_unref(snap[i].tomb_acq_tl);
                snap[i].tomb_acq_tl = NULL;
            }
        }

        /* Track exact commit -> swap-complete compositor latency strictly for genuinely NEW slot commits */
        {
            uint64_t pres_us = now_us();
            for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
                if (!snap[i].attached) {
                    c->last_lat_gen[i] = 0ULL;
                    continue;
                }
                if (snap[i].visible && !snap[i].occluded && snap[i].has_content &&
                    snap[i].gen != 0ULL && snap[i].gen != c->last_lat_gen[i]) {
                    c->last_lat_gen[i] = snap[i].gen;
                    if (snap[i].commit_us > 0ULL && pres_us >= snap[i].commit_us) {
                        uint64_t lu = pres_us - snap[i].commit_us;
                        if (lu < 250000ULL) {
                            c->lat_sum_us += lu;
                            if (lu > c->lat_max_us) c->lat_max_us = lu;
                            c->lat_samples++;
                        }
                    }
                }
            }
        }

        /* 6. Enqueue remaining snapshotted buffers for Main-Thread unlock & wake Main Thread */
        pthread_mutex_lock(&c->lock);
        c->last_swap_ms = now_ms();
        for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
            if (snap[i].db || snap[i].rel_merger) {
                rt_done_item_t *it = (rt_done_item_t *)malloc(sizeof(*it));
                if (it) {
                    it->db = snap[i].db;
                    it->rel_merger = snap[i].rel_merger;
                    it->next = NULL;
                    if (c->rt_done_tail) c->rt_done_tail->next = it;
                    else c->rt_done_head = it;
                    c->rt_done_tail = it;
                    snap[i].db = NULL;
                    snap[i].rel_merger = NULL;
                } else {
                    /* OOM safety fallback */
                    if (snap[i].db) {
                        if (snap[i].db->active_locks > 0) snap[i].db->active_locks--;
                        dmabuf_unref_locked(c, snap[i].db);
                        snap[i].db = NULL;
                    }
                }
            }
            if (snap[i].tomb_db || snap[i].tomb_rel_merger) {
                rt_done_item_t *tit = (rt_done_item_t *)malloc(sizeof(*tit));
                if (tit) {
                    tit->db = snap[i].tomb_db;
                    tit->rel_merger = snap[i].tomb_rel_merger;
                    tit->next = NULL;
                    if (c->rt_done_tail) c->rt_done_tail->next = tit;
                    else c->rt_done_head = tit;
                    c->rt_done_tail = tit;
                    snap[i].tomb_db = NULL;
                    snap[i].tomb_rel_merger = NULL;
                } else {
                    if (snap[i].tomb_db) {
                        if (snap[i].tomb_db->active_locks > 0) snap[i].tomb_db->active_locks--;
                        dmabuf_unref_locked(c, snap[i].tomb_db);
                        snap[i].tomb_db = NULL;
                    }
                }
            }
        }
        c->swap_seq++;
        uint64_t w98_u = c->win98_updates_stats;
        uint64_t sl_c  = c->slot_commits_stats;
        uint64_t t = now_ms();
        c->frame_count++;
        c->stats_frames++;
        if (c->stats_t0 == 0) {
            c->stats_t0 = t;
        } else if (t - c->stats_t0 >= 5000ULL) {
            double secs = (double)(t - c->stats_t0) / 1000.0;
            c->win98_updates_stats = 0;
            c->slot_commits_stats  = 0;
            double draw_ms = (double)c->rolling_max_draw_us / 1000.0;
            if (c->lat_samples > 0ULL) {
                double avg_ms = (double)c->lat_sum_us / (double)c->lat_samples / 1000.0;
                double max_ms = (double)c->lat_max_us / 1000.0;
                fprintf(stderr, "[win98-compositor] Present: %.1f FPS (win98=%ux%u %s upd=%llu, slots=%d commits=%llu, draw=%.2fms, comp_lat=%.1fms max=%.1fms)\n",
                        (double)c->stats_frames / secs,
                        gw, gh,
                        c->win98_is_dmabuf ? (c->win98_shadow_valid ? "DMABUF+FBO" : "DMABUF") : "SHM",
                        (unsigned long long)w98_u,
                        n_act,
                        (unsigned long long)sl_c,
                        draw_ms, avg_ms, max_ms);
            } else {
                fprintf(stderr, "[win98-compositor] Present: %.1f FPS (win98=%ux%u %s upd=%llu, slots=%d commits=%llu, draw=%.2fms)\n",
                        (double)c->stats_frames / secs,
                        gw, gh,
                        c->win98_is_dmabuf ? (c->win98_shadow_valid ? "DMABUF+FBO" : "DMABUF") : "SHM",
                        (unsigned long long)w98_u,
                        n_act,
                        (unsigned long long)sl_c,
                        draw_ms);
            }
            c->lat_sum_us = 0ULL;
            c->lat_max_us = 0ULL;
            c->lat_samples = 0ULL;
            c->stats_t0 = t;
            c->stats_frames = 0;
        }
        pthread_mutex_unlock(&c->lock);

        for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
            if (snap[i].rel_merger) {
                wl_syncobj_merger_unref(snap[i].rel_merger);
                snap[i].rel_merger = NULL;
            }
            if (snap[i].tomb_rel_merger) {
                wl_syncobj_merger_unref(snap[i].tomb_rel_merger);
                snap[i].tomb_rel_merger = NULL;
            }
        }

        uint64_t one = 1;
        ssize_t wr = write(c->swap_done_efd, &one, sizeof(one));
        (void)wr;

        pthread_mutex_lock(&c->lock);
    }

    /* Final GL cleanup on EGL thread (drain rt_done_head & tear down all active GL/EGLImage objects
     * BEFORE eglTerminate! Main Thread joins us before destroying Wayland clients & closing drm_fd.) */
    rt_done_item_t *leftover_done = c->rt_done_head;
    c->rt_done_head = NULL;
    c->rt_done_tail = NULL;
    wl_dmabuf_buf_t *live_dbs[STAGE3_MAX_SLOTS];
    wl_dmabuf_buf_t *live_tomb_dbs[STAGE3_MAX_SLOTS];
    wl_syncobj_merger_t *live_mergers[STAGE3_MAX_SLOTS];
    wl_syncobj_merger_t *live_tomb_mergers[STAGE3_MAX_SLOTS];
    wl_sync_timeline_t  *live_acqs[STAGE3_MAX_SLOTS];
    wl_sync_timeline_t  *live_tomb_acqs[STAGE3_MAX_SLOTS];
    memset(live_dbs, 0, sizeof(live_dbs));
    memset(live_tomb_dbs, 0, sizeof(live_tomb_dbs));
    memset(live_mergers, 0, sizeof(live_mergers));
    memset(live_tomb_mergers, 0, sizeof(live_tomb_mergers));
    memset(live_acqs, 0, sizeof(live_acqs));
    memset(live_tomb_acqs, 0, sizeof(live_tomb_acqs));
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        live_dbs[i] = c->slots[i].cur_db;
        c->slots[i].cur_db = NULL;
        live_tomb_dbs[i] = c->slots[i].tomb_db;
        c->slots[i].tomb_db = NULL;
        c->slots[i].tomb_active = false;
        live_tomb_mergers[i] = c->slots[i].tomb_rel_merger;
        c->slots[i].tomb_rel_merger = NULL;
        live_tomb_acqs[i] = c->slots[i].tomb_acq_tl;
        c->slots[i].tomb_acq_tl = NULL;
        c->slots[i].tomb_acq_pt = 0;
        c->slots[i].tomb_acq_consumed = false;
        free(c->slots[i].tomb_shm_rgba);
        c->slots[i].tomb_shm_rgba = NULL;
        c->slots[i].tomb_shm_w = c->slots[i].tomb_shm_h = 0u;
        c->slots[i].tomb_shm_dirty = false;
        live_mergers[i] = c->slots[i].cur_rel_merger;
        c->slots[i].cur_rel_merger = NULL;
        live_acqs[i] = c->slots[i].cur_acq_tl;
        c->slots[i].cur_acq_tl = NULL;
        c->slots[i].cur_acq_pt = 0;
        c->slots[i].cur_acq_consumed = false;
    }
    wl_dmabuf_buf_t *rem = c->retired_dmabufs;
    c->retired_dmabufs = NULL;
    pending_win98_dmabuf_clear(&c->pending_w98_dmabuf);
    pthread_mutex_unlock(&c->lock);

    while (leftover_done) {
        rt_done_item_t *next_it = leftover_done->next;
        wl_dmabuf_buf_t *ldb = leftover_done->db;
        wl_syncobj_merger_t *lm = leftover_done->rel_merger;
        free(leftover_done);
        leftover_done = next_it;
        if (lm) {
            wl_syncobj_merger_unref(lm);
        }
        if (ldb) {
            if (ldb->gl_tex) {
                glDeleteTextures(1, &ldb->gl_tex);
                ldb->gl_tex = 0;
            }
            if (ldb->egl_img != EGL_NO_IMAGE_KHR && c->eglDestroyImageKHR) {
                c->eglDestroyImageKHR(c->egl_dpy, ldb->egl_img);
                ldb->egl_img = EGL_NO_IMAGE_KHR;
            }
            ldb->imported = false;
            pthread_mutex_lock(&c->lock);
            if (ldb->active_locks > 0) ldb->active_locks--;
            dmabuf_unref_locked(c, ldb);
            pthread_mutex_unlock(&c->lock);
        }
    }
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        if (live_acqs[i]) {
            sync_tl_unref(live_acqs[i]);
        }
        if (live_tomb_acqs[i]) {
            sync_tl_unref(live_tomb_acqs[i]);
        }
        if (live_mergers[i]) {
            wl_syncobj_merger_unref(live_mergers[i]);
        }
        if (live_tomb_mergers[i]) {
            wl_syncobj_merger_unref(live_tomb_mergers[i]);
        }
        if (live_dbs[i]) {
            wl_dmabuf_buf_t *cdb = live_dbs[i];
            if (cdb->gl_tex) {
                glDeleteTextures(1, &cdb->gl_tex);
                cdb->gl_tex = 0;
            }
            if (cdb->egl_img != EGL_NO_IMAGE_KHR && c->eglDestroyImageKHR) {
                c->eglDestroyImageKHR(c->egl_dpy, cdb->egl_img);
                cdb->egl_img = EGL_NO_IMAGE_KHR;
            }
            cdb->imported = false;
            pthread_mutex_lock(&c->lock);
            if (cdb->active_locks > 0) cdb->active_locks--;
            dmabuf_unref_locked(c, cdb);
            pthread_mutex_unlock(&c->lock);
        }
        if (live_tomb_dbs[i]) {
            wl_dmabuf_buf_t *tdb = live_tomb_dbs[i];
            if (tdb->gl_tex) {
                glDeleteTextures(1, &tdb->gl_tex);
                tdb->gl_tex = 0;
            }
            if (tdb->egl_img != EGL_NO_IMAGE_KHR && c->eglDestroyImageKHR) {
                c->eglDestroyImageKHR(c->egl_dpy, tdb->egl_img);
                tdb->egl_img = EGL_NO_IMAGE_KHR;
            }
            tdb->imported = false;
            pthread_mutex_lock(&c->lock);
            if (tdb->active_locks > 0) tdb->active_locks--;
            dmabuf_unref_locked(c, tdb);
            pthread_mutex_unlock(&c->lock);
        }
    }
    pthread_mutex_lock(&c->lock);
    wl_dmabuf_buf_t *rem2 = c->retired_dmabufs;
    c->retired_dmabufs = NULL;
    pthread_mutex_unlock(&c->lock);

    free_retired_dmabufs_rt(c, rem);
    free_retired_dmabufs_rt(c, rem2);
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        if (c->slots[i].shm_tex)      glDeleteTextures(1, &c->slots[i].shm_tex);
        if (c->slots[i].tomb_shm_tex) glDeleteTextures(1, &c->slots[i].tomb_shm_tex);
    }
    win98_release_egl_img_rt(c);
    if (c->win98_shadow_tex) glDeleteTextures(1, &c->win98_shadow_tex);
    if (c->win98_src_fbo)    glDeleteFramebuffers(1, &c->win98_src_fbo);
    if (c->win98_dst_fbo)    glDeleteFramebuffers(1, &c->win98_dst_fbo);
    if (c->timer_query_allocated && c->glDeleteQueriesEXT) {
        c->glDeleteQueriesEXT(4, c->timer_queries);
        c->timer_query_allocated = false;
    }
    if (c->win98_tex)  glDeleteTextures(1, &c->win98_tex);
    if (c->gl_cur_tex) { glDeleteTextures(1, &c->gl_cur_tex); c->gl_cur_tex = 0; }
    if (c->dummy_tex)  glDeleteTextures(1, &c->dummy_tex);
    if (c->vao) glDeleteVertexArrays(1, &c->vao);
    if (c->prog_fs)     { glDeleteProgram(c->prog_fs);     c->prog_fs = 0; }
    if (c->prog_base)   { glDeleteProgram(c->prog_base);   c->prog_base = 0; }
    if (c->prog_slot)   { glDeleteProgram(c->prog_slot);   c->prog_slot = 0; }
    if (c->prog_cursor) { glDeleteProgram(c->prog_cursor); c->prog_cursor = 0; }
    vblank_cleanup_rt(c);
    if (c->egl_dpy != EGL_NO_DISPLAY) {
        eglMakeCurrent(c->egl_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (c->egl_surf != EGL_NO_SURFACE) eglDestroySurface(c->egl_dpy, c->egl_surf);
        if (c->egl_ctx != EGL_NO_CONTEXT)  eglDestroyContext(c->egl_dpy, c->egl_ctx);
        eglTerminate(c->egl_dpy);
        c->egl_dpy  = EGL_NO_DISPLAY;
        c->egl_surf = EGL_NO_SURFACE;
        c->egl_ctx  = EGL_NO_CONTEXT;
    }
    if (c->egl_xdpy) {
        XCloseDisplay(c->egl_xdpy);
        c->egl_xdpy = NULL;
    }
    return NULL;
}

/* ============================================================================
 * Main-Thread Post-Draw (QEMU Deferred UpdateDMABUF Reply), Latch & Post-Swap
 * ============================================================================ */
static void schedule_idle_cb_timer_mt(compositor_t *c);
static void update_low_latency_present_mt(compositor_t *c);
static void apply_active_host_cursor_mt(compositor_t *c);
static void update_gl_cursor_pos_mt(compositor_t *c, int x, int y);
static void sync_gl_cursor_pos_from_x11_mt(compositor_t *c);
static void rebuild_win98_std_cursor_mt(compositor_t *c, unsigned shape);
static void rebuild_all_win98_std_cursors_mt(compositor_t *c);
static wl_surf_state_t *wl_get_locked_surf_mt(compositor_t *c);
static int  wl_get_locked_slot_idx_mt(compositor_t *c);
static void wl_seat_set_pointer_focus(compositor_t *c, wl_surf_state_t *new_sf, double sx, double sy);
static void wl_seat_set_kbd_focus(compositor_t *c, wl_surf_state_t *new_sf);
static void wl_seat_sync_constraints_mt(compositor_t *c);
static void wl_seat_deactivate_constraint_mt(compositor_t *c, wl_ptr_constraint_t *pc, bool allow_warp, bool send_event);
static void wl_seat_detach_surface_mt(compositor_t *c, wl_surf_state_t *sf);
static void wl_seat_check_focus_loss_mt(compositor_t *c);
static void wl_seat_release_ptr_btns_mt(compositor_t *c);
static void wl_seat_release_kbd_keys_mt(compositor_t *c);
static void client_detach_seat_mt(compositor_t *c, portal_client_t *cli);
static void clear_client_direct_state_mt(compositor_t *c, portal_client_t *cli);
static gboolean on_tombstone_timer_mt(gpointer user_data);

static bool surf_opaque_covers_rect(const wl_surf_state_t *sf, uint32_t surf_w, uint32_t surf_h) {
    if (!sf || surf_w == 0u || surf_h == 0u) return false;
    if (!sf->cur_opaque_has_rect || sf->cur_opaque_complex) return false;
    int64_t ox0 = (int64_t)sf->cur_opaque_x;
    int64_t oy0 = (int64_t)sf->cur_opaque_y;
    int64_t ox1 = ox0 + (int64_t)sf->cur_opaque_w;
    int64_t oy1 = oy0 + (int64_t)sf->cur_opaque_h;
    return (ox0 <= 0 && oy0 <= 0 && ox1 >= (int64_t)surf_w && oy1 >= (int64_t)surf_h);
}

/* Wave 5 Staged Open: notify portal-hostd as soon as slot has its first committed frame */
static void slot_maybe_send_ready_mt(compositor_t *c, portal_slot_t *sl) {
    if (!sl || sl->ready_sent || !sl->owner_client || sl->owner_client->ctrl_fd < 0) return;
    pthread_mutex_lock(&c->lock);
    bool ready = sl->attached && sl->has_content && sl->buf_w > 0u && sl->buf_h > 0u;
    uint32_t ep = sl->epoch;
    pthread_mutex_unlock(&c->lock);
    if (!ready) return;

    sl->ready_sent = true;
    stage3_ctrl_msg_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.magic  = STAGE3_CTRL_MAGIC;
    ev.cmd    = S3EVT_SLOT_READY;
    ev.slot   = (uint16_t)sl->index;
    ev.req_id = ep;
    ssize_t wr = send(sl->owner_client->ctrl_fd, &ev, sizeof(ev), MSG_NOSIGNAL | MSG_DONTWAIT);
    (void)wr;
}

typedef struct tomb_prev_refs {
    wl_dmabuf_buf_t     *db;
    wl_syncobj_merger_t *rel_merger;
    wl_sync_timeline_t  *acq_tl;
} tomb_prev_refs_t;

static bool tomb_prev_refs_release_mt(compositor_t *c, tomb_prev_refs_t *pr) {
    bool flushed = false;
    if (pr->acq_tl) {
        sync_tl_unref(pr->acq_tl);
        pr->acq_tl = NULL;
    }
    if (pr->rel_merger) {
        wl_syncobj_merger_unref(pr->rel_merger);
        pr->rel_merger = NULL;
    }
    if (pr->db) {
        flushed = dmabuf_unlock_mt(c, pr->db);
        pr->db = NULL;
    }
    return flushed;
}

/* Wave 5 Tombstone Hold (P5-P0-1): capture last live frame + explicit sync / SHM pixels for 2 UpdateDMABUFs / 100 ms */
static void slot_start_tombstone_locked(compositor_t *c, portal_slot_t *sl,
                                        tomb_prev_refs_t *out_prev) {
    if (out_prev) memset(out_prev, 0, sizeof(*out_prev));
    if (!sl || c->shutting_down || !sl->has_content) return;
    if (!sl->use_shm && !sl->cur_db) return;

    int16_t  tx = sl->shm_latched ? sl->shm_lx : sl->win_x;
    int16_t  ty = sl->shm_latched ? sl->shm_ly : sl->win_y;
    uint16_t tw = sl->shm_latched ? sl->shm_lw : sl->win_w;
    uint16_t th = sl->shm_latched ? sl->shm_lh : sl->win_h;
    if (tw == 0u || th == 0u || sl->buf_w == 0u || sl->buf_h == 0u) return;

    if (sl->tomb_db) {
        if (out_prev) {
            out_prev->db = sl->tomb_db;
        } else {
            if (sl->tomb_db->active_locks > 0) sl->tomb_db->active_locks--;
            dmabuf_unref_locked(c, sl->tomb_db);
        }
        sl->tomb_db = NULL;
    }
    if (sl->tomb_rel_merger) {
        if (out_prev) {
            out_prev->rel_merger = sl->tomb_rel_merger;
        } else {
            wl_syncobj_merger_unref(sl->tomb_rel_merger);
        }
        sl->tomb_rel_merger = NULL;
    }
    if (sl->tomb_acq_tl) {
        if (out_prev) {
            out_prev->acq_tl = sl->tomb_acq_tl;
        } else {
            sync_tl_unref(sl->tomb_acq_tl);
        }
        sl->tomb_acq_tl = NULL;
    }
    sl->tomb_acq_pt       = 0;
    sl->tomb_acq_consumed = true;
    free(sl->tomb_shm_rgba);
    sl->tomb_shm_rgba     = NULL;
    sl->tomb_shm_w        = 0u;
    sl->tomb_shm_h        = 0u;
    sl->tomb_shm_dirty    = false;

    sl->tomb_epoch = sl->epoch;
    sl->tomb_gen   = sl->buf_gen;
    if (!sl->use_shm && sl->cur_db) {
        sl->cur_db->refcnt++;
        sl->cur_db->active_locks++;
        sl->tomb_db         = sl->cur_db;
        sl->tomb_rel_merger = sl->cur_rel_merger ? wl_syncobj_merger_ref(sl->cur_rel_merger) : NULL;
        if (sl->cur_acq_tl && !sl->cur_acq_consumed) {
            sl->tomb_acq_tl       = sync_tl_ref(sl->cur_acq_tl);
            sl->tomb_acq_pt       = sl->cur_acq_pt;
            sl->tomb_acq_consumed = false;
        }
        sl->tomb_use_shm = false;
    } else {
        sl->tomb_db      = NULL;
        sl->tomb_use_shm = true;
        if (sl->shm_rgba && sl->shm_w > 0u && sl->shm_h > 0u) {
            size_t tsz = (size_t)sl->shm_w * (size_t)sl->shm_h * 4u;
            sl->tomb_shm_rgba = (uint8_t *)malloc(tsz);
            if (sl->tomb_shm_rgba) {
                memcpy(sl->tomb_shm_rgba, sl->shm_rgba, tsz);
                sl->tomb_shm_w     = sl->shm_w;
                sl->tomb_shm_h     = sl->shm_h;
                sl->tomb_shm_dirty = true;
            }
        }
    }

    sl->tomb_buf_w         = (int)sl->buf_w;
    sl->tomb_buf_h         = (int)sl->buf_h;
    sl->tomb_surf_w        = (int)(sl->surf_w ? sl->surf_w : sl->buf_w);
    sl->tomb_surf_h        = (int)(sl->surf_h ? sl->surf_h : sl->buf_h);
    sl->tomb_x             = tx;
    sl->tomb_y             = ty;
    sl->tomb_w             = tw;
    sl->tomb_h             = th;
    sl->tomb_uv_x          = sl->uv_x;
    sl->tomb_uv_y          = sl->uv_y;
    sl->tomb_uv_w          = (sl->uv_w > 0.0f) ? sl->uv_w : 1.0f;
    sl->tomb_uv_h          = (sl->uv_h > 0.0f) ? sl->uv_h : 1.0f;
    sl->tomb_start_w98_upd = c->win98_updates;
    sl->tomb_until_ms      = now_ms() + 100ULL;
    sl->tomb_z_order       = sl->shm_latched ? sl->shm_lz_order : 0u;
    sl->tomb_flags         = sl->shm_latched ? sl->shm_lflags : 0u;
    sl->tomb_key_r         = sl->key_r;
    sl->tomb_key_g         = sl->key_g;
    sl->tomb_key_b         = sl->key_b;
    sl->tomb_active        = true;
    c->render_dirty        = true;
    pthread_cond_signal(&c->cond);
}

static bool slot_clear_tombstone_mt(compositor_t *c, portal_slot_t *sl) {
    if (!sl) return false;
    wl_dmabuf_buf_t     *old_db     = NULL;
    wl_syncobj_merger_t *old_merger = NULL;
    wl_sync_timeline_t  *old_acq    = NULL;
    bool was_active = false;
    pthread_mutex_lock(&c->lock);
    was_active            = sl->tomb_active;
    old_db                = sl->tomb_db;
    old_merger            = sl->tomb_rel_merger;
    old_acq               = sl->tomb_acq_tl;
    sl->tomb_db           = NULL;
    sl->tomb_rel_merger   = NULL;
    sl->tomb_acq_tl       = NULL;
    sl->tomb_acq_pt       = 0;
    sl->tomb_acq_consumed = true;
    sl->tomb_gen          = 0;
    free(sl->tomb_shm_rgba);
    sl->tomb_shm_rgba     = NULL;
    sl->tomb_shm_w        = 0u;
    sl->tomb_shm_h        = 0u;
    sl->tomb_shm_dirty    = false;
    sl->tomb_epoch        = 0u;
    sl->tomb_active       = false;
    sl->tomb_use_shm      = false;
    if (was_active && !c->shutting_down) {
        c->render_dirty = true;
        pthread_cond_signal(&c->cond);
    }
    pthread_mutex_unlock(&c->lock);
    if (old_acq) {
        sync_tl_unref(old_acq);
    }
    if (old_merger) {
        wl_syncobj_merger_unref(old_merger);
    }
    if (old_db) {
        if (c->shutting_down) {
            pthread_mutex_lock(&c->lock);
            if (old_db->active_locks > 0) old_db->active_locks--;
            dmabuf_unref_locked(c, old_db);
            pthread_mutex_unlock(&c->lock);
            return false;
        }
        return dmabuf_unlock_mt(c, old_db);
    }
    return false;
}

static void arm_tombstone_timer_mt(compositor_t *c) {
    if (c->shutting_down) return;
    uint64_t now = now_ms();
    bool any = false;
    uint64_t min_wait = 100ULL;
    pthread_mutex_lock(&c->lock);
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        if (!c->slots[i].tomb_active) continue;
        any = true;
        uint64_t w = (c->slots[i].tomb_until_ms > now) ? (c->slots[i].tomb_until_ms - now) : 1ULL;
        if (w < min_wait) min_wait = w;
    }
    pthread_mutex_unlock(&c->lock);

    if (!any) {
        if (c->tombstone_timer_src) {
            g_source_remove(c->tombstone_timer_src);
            c->tombstone_timer_src = 0;
        }
        return;
    }
    if (min_wait < 1ULL) min_wait = 1ULL;
    if (min_wait > 100ULL) min_wait = 100ULL;
    if (c->tombstone_timer_src) {
        g_source_remove(c->tombstone_timer_src);
    }
    c->tombstone_timer_src = g_timeout_add((guint)min_wait, on_tombstone_timer_mt, c);
}

static void sweep_expired_tombstones_mt(compositor_t *c) {
    uint64_t now = now_ms();
    bool expire[STAGE3_MAX_SLOTS];
    memset(expire, 0, sizeof(expire));
    bool any_exp = false;
    bool any_active = false;
    pthread_mutex_lock(&c->lock);
    uint64_t cur_upd = c->win98_updates;
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        portal_slot_t *sl = &c->slots[i];
        if (!sl->tomb_active) continue;
        any_active = true;
        if (now >= sl->tomb_until_ms || (cur_upd - sl->tomb_start_w98_upd) >= 2ULL) {
            expire[i] = true;
            any_exp = true;
        }
    }
    pthread_mutex_unlock(&c->lock);
    if (!any_exp) {
        if (any_active && c->tombstone_timer_src == 0) {
            arm_tombstone_timer_mt(c);
        }
        return;
    }

    bool flushed = false;
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        if (expire[i]) {
            flushed |= slot_clear_tombstone_mt(c, &c->slots[i]);
        }
    }
    if (flushed && c->wl_dpy) {
        wl_display_flush_clients(c->wl_dpy);
    }
    arm_tombstone_timer_mt(c);
}

static gboolean on_tombstone_timer_mt(gpointer user_data) {
    compositor_t *c = (compositor_t *)user_data;
    c->tombstone_timer_src = 0;
    sweep_expired_tombstones_mt(c);
    return G_SOURCE_REMOVE;
}

static bool recompute_slot_occlusion_mt(compositor_t *c);

/* Lightweight one-shot 40 ms post-UpdateDMABUF IVSHMEM recheck (all GPUs, 0 CPU when idle):
 * catches Win98 33 ms TIMER_ZORDER_SYNC clip/occlusion transitions after the final UpdateDMABUF! */
static gboolean on_w98_shm_recheck_tick(gpointer user_data) {
    compositor_t *c = (compositor_t *)user_data;
    c->w98_shm_recheck_timer_src = 0;
    if (c->shutting_down) return G_SOURCE_REMOVE;

    uint64_t now = now_ms();
    uint64_t last_upd = 0;
    bool any_attached = false;
    bool any_moved = false;
    pthread_mutex_lock(&c->lock);
    last_upd = c->last_w98_upd_ms;
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        if (c->slots[i].attached) {
            any_attached = true;
            break;
        }
    }
    if (any_attached) {
        any_moved = latch_shm_rects_locked(c);
        if (any_moved) {
            c->render_dirty = true;
            pthread_cond_signal(&c->cond);
        }
    }
    pthread_mutex_unlock(&c->lock);

    if (any_attached) {
        recompute_slot_occlusion_mt(c);
        if (any_moved) {
            wl_seat_check_focus_loss_mt(c);
        }
        if (now >= last_upd && (now - last_upd) < 38ULL) {
            uint64_t rem = 40ULL - (now - last_upd);
            if (rem < 5ULL) rem = 5ULL;
            c->w98_shm_recheck_timer_src = g_timeout_add((guint)rem, on_w98_shm_recheck_tick, c);
        }
    }
    return G_SOURCE_REMOVE;
}

static void arm_w98_shm_recheck_timer_mt(compositor_t *c) {
    if (c->shutting_down || c->w98_shm_recheck_timer_src != 0) return;
    bool any_attached = false;
    pthread_mutex_lock(&c->lock);
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        if (c->slots[i].attached) {
            any_attached = true;
            break;
        }
    }
    pthread_mutex_unlock(&c->lock);
    if (any_attached) {
        c->w98_shm_recheck_timer_src = g_timeout_add(40, on_w98_shm_recheck_tick, c);
    }
}

static void client_cancel_cursor_hot_timer_mt(portal_client_t *cli) {
    if (!cli) return;
    if (cli->cursor_hot_timer_src) {
        g_source_remove(cli->cursor_hot_timer_src);
        cli->cursor_hot_timer_src = 0;
    }
    cli->cursor_pend_hot_valid = false;
    cli->cursor_pend_hx = 0;
    cli->cursor_pend_hy = 0;
}

static gboolean on_cursor_hot_timer_mt(gpointer user_data) {
    portal_client_t *cli = (portal_client_t *)user_data;
    if (!cli) return G_SOURCE_REMOVE;
    cli->cursor_hot_timer_src = 0;
    if (g_comp.shutting_down || !cli->active || !cli->cursor_surf || !cli->cursor_pend_hot_valid) {
        cli->cursor_pend_hot_valid = false;
        return G_SOURCE_REMOVE;
    }
    cli->cursor_hx             = cli->cursor_pend_hx;
    cli->cursor_hy             = cli->cursor_pend_hy;
    cli->cursor_hidden         = (cli->cursor_surf->cursor_rgba == NULL);
    cli->cursor_pend_hot_valid = false;
    if (g_comp.wl_ptr_focus_surf && g_comp.wl_ptr_focus_surf->owner == cli) {
        apply_active_host_cursor_mt(&g_comp);
    }
    return G_SOURCE_REMOVE;
}

static void frame_cb_res_destroy(struct wl_resource *res) {
    wl_frame_cb_t *fcb = (wl_frame_cb_t *)wl_resource_get_user_data(res);
    if (!fcb) return;
    wl_list_remove(&fcb->link);
    wl_resource_set_user_data(res, NULL);
    free(fcb);
}

static bool fire_frame_cbs_list(struct wl_list *list, uint32_t ts) {
    bool any = false;
    wl_frame_cb_t *fcb, *tmp;
    wl_list_for_each_safe(fcb, tmp, list, link) {
        struct wl_resource *cb_res = fcb->res;
        wl_callback_send_done(cb_res, ts);
        wl_resource_destroy(cb_res);
        any = true;
    }
    return any;
}

static void destroy_frame_cbs_list(struct wl_list *list) {
    wl_frame_cb_t *fcb, *tmp;
    wl_list_for_each_safe(fcb, tmp, list, link) {
        wl_resource_destroy(fcb->res);
    }
}

/* Drain Render-Thread-finished buffers and unlock them on Main Thread (exact per-buffer refcount!) */
static bool drain_rt_done_bufs_mt(compositor_t *c) {
    rt_done_item_t *list = NULL;
    pthread_mutex_lock(&c->lock);
    list = c->rt_done_head;
    c->rt_done_head = NULL;
    c->rt_done_tail = NULL;
    pthread_mutex_unlock(&c->lock);

    bool flushed = false;
    while (list) {
        rt_done_item_t *next = list->next;
        if (list->rel_merger) {
            wl_syncobj_merger_unref(list->rel_merger);
        }
        if (list->db) {
            if (dmabuf_unlock_mt(c, list->db)) {
                flushed = true;
            }
        }
        free(list);
        list = next;
    }
    return flushed;
}

static void flush_pending_update_reply_mt(compositor_t *c, bool force) {
    GDBusMethodInvocation *inv = NULL;
    pthread_mutex_lock(&c->lock);
    if (c->pending_update_inv &&
        (force || (c->win98_update_reply_ready && c->win98_update_done_seq == c->win98_update_seq))) {
        inv = c->pending_update_inv;
        c->pending_update_inv = NULL;
        c->win98_update_reply_ready = false;
    } else if (force || (c->win98_update_reply_ready && !c->pending_update_inv)) {
        c->win98_update_reply_ready = false;
    }
    pthread_mutex_unlock(&c->lock);
    if (inv) {
        g_dbus_method_invocation_return_value(inv, NULL);
    }
}

static gboolean on_draw_done(gint fd, GIOCondition cond, gpointer user_data) {
    (void)cond;
    compositor_t *c = (compositor_t *)user_data;
    uint64_t cnt = 0;
    while (read(fd, &cnt, sizeof(cnt)) > 0) {}

    /* Unblock QEMU's held UpdateDMABUF invocation right after Shadow-FBO copy_fence (<0.5 ms!). */
    flush_pending_update_reply_mt(c, false);
    return G_SOURCE_CONTINUE;
}

/* Latch-Time handler (Gamescope model): fires right after Render Thread glFlush() BEFORE
 * eglSwapBuffers(1) blocks -> fires wl_surface.frame callbacks for all non-occluded latched
 * slots and drains explicit-sync finished buffers, eliminating Double-VSync for ALL FIFO apps! */
static gboolean on_latch_done(gint fd, GIOCondition cond, gpointer user_data) {
    (void)cond;
    compositor_t *c = (compositor_t *)user_data;
    uint64_t cnt = 0;
    while (read(fd, &cnt, sizeof(cnt)) > 0) {}

    bool flushed = drain_rt_done_bufs_mt(c);

    uint64_t now = now_ms();
    uint32_t ts = (uint32_t)now;
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        portal_slot_t *sl = &c->slots[i];
        pthread_mutex_lock(&c->lock);
        bool latched = sl->latched_frame;
        sl->latched_frame = false;
        uint64_t lcb = sl->latched_cb_seq;
        bool is_occ = sl->occluded;
        pthread_mutex_unlock(&c->lock);

        if (latched && !is_occ && !wl_list_empty(&sl->frame_cbs)) {
            wl_frame_cb_t *fcb, *tmp;
            bool fired_any = false;
            wl_list_for_each_safe(fcb, tmp, &sl->frame_cbs, link) {
                if (fcb->commit_seq <= lcb) {
                    struct wl_resource *cb_res = fcb->res;
                    wl_callback_send_done(cb_res, ts);
                    wl_resource_destroy(cb_res);
                    fired_any = true;
                    flushed = true;
                }
            }
            if (fired_any) {
                sl->last_cb_ms = now;
                if (wl_list_empty(&sl->frame_cbs)) {
                    sl->frame_cb_idle_ms = 0;
                }
            }
        }
    }

    if (flushed && c->wl_dpy) {
        wl_display_flush_clients(c->wl_dpy);
    }
    schedule_idle_cb_timer_mt(c);
    return G_SOURCE_CONTINUE;
}

/* Recompute whether each Stage-3 slot is completely occluded (exact Win98 SYSRGN clip-rects
 * when S3SHM_CLIP_VALID && !clip_overflow, including Win98-over-Linux 1 Hz throttling, with
 * Stage-3 rect fallback only when !S3SHM_CLIP_VALID || clip_overflow). */
static bool recompute_slot_occlusion_mt(compositor_t *c) {
    bool     att[STAGE3_MAX_SLOTS];
    bool     hasc[STAGE3_MAX_SLOTS];
    bool     rsent[STAGE3_MAX_SLOTS];
    bool     vis[STAGE3_MAX_SLOTS];
    bool     foc[STAGE3_MAX_SLOTS];
    bool     pop[STAGE3_MAX_SLOTS];
    int16_t  sx[STAGE3_MAX_SLOTS], sy[STAGE3_MAX_SLOTS];
    uint16_t sw[STAGE3_MAX_SLOTS], sh[STAGE3_MAX_SLOTS];
    uint32_t ep[STAGE3_MAX_SLOTS];
    uint32_t flg[STAGE3_MAX_SLOTS];
    uint8_t  clip_cnt[STAGE3_MAX_SLOTS];
    bool     clip_ovf[STAGE3_MAX_SLOTS];
    bool     lat_ok[STAGE3_MAX_SLOTS];
    int16_t  lat_x[STAGE3_MAX_SLOTS], lat_y[STAGE3_MAX_SLOTS];
    uint16_t lat_w[STAGE3_MAX_SLOTS], lat_h[STAGE3_MAX_SLOTS];
    bool     lat_vis[STAGE3_MAX_SLOTS], lat_foc[STAGE3_MAX_SLOTS], lat_pop[STAGE3_MAX_SLOTS];
    uint32_t lat_flg[STAGE3_MAX_SLOTS];
    uint8_t  lat_cc[STAGE3_MAX_SLOTS];
    bool     lat_cov[STAGE3_MAX_SLOTS];
    bool     occ[STAGE3_MAX_SLOTS];

    pthread_mutex_lock(&c->lock);
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        portal_slot_t *sl = &c->slots[i];
        att[i]      = sl->attached;
        hasc[i]     = sl->has_content;
        rsent[i]    = sl->ready_sent;
        vis[i]      = sl->visible;
        foc[i]      = sl->focused;
        pop[i]      = sl->is_popup;
        sx[i]       = sl->win_x;
        sy[i]       = sl->win_y;
        sw[i]       = sl->win_w;
        sh[i]       = sl->win_h;
        ep[i]       = sl->epoch;
        flg[i]      = 0u;
        clip_cnt[i] = 0u;
        clip_ovf[i] = false;
        lat_ok[i]   = sl->shm_latched;
        lat_x[i]    = sl->shm_lx;
        lat_y[i]    = sl->shm_ly;
        lat_w[i]    = sl->shm_lw;
        lat_h[i]    = sl->shm_lh;
        lat_vis[i]  = sl->shm_lvis;
        lat_foc[i]  = sl->shm_lfoc;
        lat_pop[i]  = sl->shm_lpop;
        lat_flg[i]  = sl->shm_lflags;
        lat_cc[i]   = sl->shm_lclip_count;
        lat_cov[i]  = sl->shm_lclip_overflow;
        occ[i]      = false;
    }
    pthread_mutex_unlock(&c->lock);

    bool shm_ok[STAGE3_MAX_SLOTS];
    memset(shm_ok, 0, sizeof(shm_ok));
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        if (!att[i]) continue;
        shm_slot_v2_t sv;
        shm_v2_res_t rc = read_shm_slot_v2(c, i, ep[i], &sv, false);
        if (rc == SHM_V2_OK) {
            shm_ok[i]   = true;
            sx[i]       = sv.x;
            sy[i]       = sv.y;
            sw[i]       = sv.w;
            sh[i]       = sv.h;
            vis[i]      = sv.visible;
            foc[i]      = sv.focused;
            pop[i]      = sv.is_popup;
            flg[i]      = sv.flags;
            clip_cnt[i] = sv.clip_count;
            clip_ovf[i] = sv.clip_overflow;
        } else if (rc == SHM_V2_CONTENDED && lat_ok[i]) {
            shm_ok[i]   = true;
            sx[i]       = lat_x[i];
            sy[i]       = lat_y[i];
            sw[i]       = lat_w[i];
            sh[i]       = lat_h[i];
            vis[i]      = lat_vis[i];
            foc[i]      = lat_foc[i];
            pop[i]      = lat_pop[i];
            flg[i]      = lat_flg[i];
            clip_cnt[i] = lat_cc[i];
            clip_ovf[i] = lat_cov[i];
        } else if (rc == SHM_V2_INACTIVE || (rc == SHM_V2_CLEARED && lat_ok[i])) {
            vis[i] = false;
            foc[i] = false;
        }
    }

    int locked_slot = wl_get_locked_slot_idx_mt(c);
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        if (!att[i]) continue;
        if (!hasc[i] && !rsent[i]) {
            /* Pending initial Staged-Open frame: keep full frame-callback rate until first commit! */
            occ[i] = false;
            continue;
        }
        if (!vis[i] || sw[i] == 0u || sh[i] == 0u) {
            occ[i] = true;
            continue;
        }
        /* Exact Win98-over-Linux + Stage3-over-Stage3 occlusion via IVSHMEM v2 SYSRGN */
        if (shm_ok[i] && (flg[i] & S3SHM_CLIP_VALID) != 0u && !clip_ovf[i]) {
            if ((flg[i] & S3SHM_FULLY_OCCLUDED) != 0u || clip_cnt[i] == 0u) {
                occ[i] = true;
            } else {
                occ[i] = false;
            }
            continue;
        }
        /* Fallback Stage-3 rect occlusion ONLY when !S3SHM_CLIP_VALID || clip_overflow */
        if (pop[i] || foc[i] || (int)i == locked_slot) {
            continue;
        }
        int ix0 = (int)sx[i], iy0 = (int)sy[i];
        int ix1 = ix0 + (int)sw[i], iy1 = iy0 + (int)sh[i];
        for (unsigned j = 0; j < STAGE3_MAX_SLOTS; j++) {
            if (j == i || !att[j] || !hasc[j] || !vis[j] || pop[j]) continue;
            if (c->s3_shm && !shm_ok[j]) continue;
            if (!foc[j] && (int)j != locked_slot) continue;
            int jx0 = (int)sx[j], jy0 = (int)sy[j];
            int jx1 = jx0 + (int)sw[j], jy1 = jy0 + (int)sh[j];
            if (jx0 <= ix0 && jy0 <= iy0 && jx1 >= ix1 && jy1 >= iy1) {
                occ[i] = true;
                break;
            }
        }
    }

    bool any_unoccluded = false;
    bool unocc[STAGE3_MAX_SLOTS];
    bool cancel_tomb[STAGE3_MAX_SLOTS];
    tomb_prev_refs_t prev_tomb[STAGE3_MAX_SLOTS];
    memset(unocc, 0, sizeof(unocc));
    memset(cancel_tomb, 0, sizeof(cancel_tomb));
    memset(prev_tomb, 0, sizeof(prev_tomb));
    bool started_tomb = false;
    uint64_t now = now_ms();
    bool flushed = false;

    pthread_mutex_lock(&c->lock);
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        portal_slot_t *sl = &c->slots[i];
        bool was_vis = sl->last_mt_visible;
        bool now_vis = att[i] ? vis[i] : false;
        if (att[i] && was_vis && !now_vis && sl->has_content && sl->ever_shown_content && !c->shutting_down) {
            slot_start_tombstone_locked(c, sl, &prev_tomb[i]);
            started_tomb = true;
        } else if (att[i] && now_vis && sl->tomb_active) {
            cancel_tomb[i] = true;
        }
        if (att[i] && now_vis && sl->has_content) {
            sl->ever_shown_content = true;
        }
        sl->last_mt_visible = now_vis;

        bool prev = sl->occluded;
        bool next = att[i] ? occ[i] : false;
        if (prev != next) {
            sl->occluded = next;
            if (att[i]) {
                fprintf(stderr, "[win98-compositor] Slot %u %s -> %s\n",
                        i, next ? "occluded/hidden" : "visible/active",
                        next ? "throttled to 1 Hz" : "restored to full rate");
            }
            if (prev && !next && att[i]) {
                any_unoccluded = true;
                unocc[i] = true;
                c->render_dirty = true;
                c->slot_dirty = true;
            }
        }
    }
    if (any_unoccluded) {
        pthread_cond_signal(&c->cond);
    }
    pthread_mutex_unlock(&c->lock);

    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        flushed |= tomb_prev_refs_release_mt(c, &prev_tomb[i]);
        if (cancel_tomb[i]) {
            flushed |= slot_clear_tombstone_mt(c, &c->slots[i]);
        }
    }
    if (started_tomb) {
        arm_tombstone_timer_mt(c);
    }

    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        portal_slot_t *sl = &c->slots[i];
        if (unocc[i] && !wl_list_empty(&sl->frame_cbs)) {
            if (fire_frame_cbs_list(&sl->frame_cbs, (uint32_t)now)) {
                sl->frame_cb_idle_ms = 0;
                sl->last_cb_ms = now;
                flushed = true;
            }
        }
    }
    if (flushed && c->wl_dpy) {
        wl_display_flush_clients(c->wl_dpy);
    }
    update_low_latency_present_mt(c);
    schedule_idle_cb_timer_mt(c);
    return any_unoccluded;
}

static gboolean on_swap_done(gint fd, GIOCondition cond, gpointer user_data) {
    (void)cond;
    compositor_t *c = (compositor_t *)user_data;
    uint64_t cnt = 0;
    while (read(fd, &cnt, sizeof(cnt)) > 0) {}

    bool flushed = drain_rt_done_bufs_mt(c);
    sweep_expired_tombstones_mt(c);
    recompute_slot_occlusion_mt(c);
    wl_seat_check_focus_loss_mt(c);

    uint64_t now = now_ms();
    uint32_t ts = (uint32_t)now;
    bool need_redraw = false;

    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        portal_slot_t *sl = &c->slots[i];
        if (wl_list_empty(&sl->frame_cbs)) continue;

        pthread_mutex_lock(&c->lock);
        uint64_t lcb = sl->latched_cb_seq;
        uint64_t scb = sl->snap_cb_seq;
        bool is_occ = sl->occluded;
        pthread_mutex_unlock(&c->lock);

        if (is_occ) {
            if ((now - sl->last_cb_ms) >= 1000ULL) {
                if (fire_frame_cbs_list(&sl->frame_cbs, ts)) {
                    sl->frame_cb_idle_ms = 0;
                    sl->last_cb_ms = now;
                    flushed = true;
                }
            }
        } else {
            bool has_unsnapped = false;
            wl_frame_cb_t *fcb, *tmp;
            wl_list_for_each_safe(fcb, tmp, &sl->frame_cbs, link) {
                if (fcb->commit_seq <= lcb) {
                    struct wl_resource *cb_res = fcb->res;
                    wl_callback_send_done(cb_res, ts);
                    wl_resource_destroy(cb_res);
                    sl->last_cb_ms = now;
                    flushed = true;
                } else if (fcb->commit_seq > scb) {
                    has_unsnapped = true;
                }
            }
            if (has_unsnapped) {
                /* A newer commit genuinely arrived AFTER Render Thread's latest snapshot */
                sl->frame_cb_idle_ms = now;
                need_redraw = true;
            } else if (wl_list_empty(&sl->frame_cbs)) {
                sl->frame_cb_idle_ms = 0;
            }
        }
    }

    if (need_redraw) {
        pthread_mutex_lock(&c->lock);
        if (!c->render_dirty) {
            c->render_dirty = true;
            pthread_cond_signal(&c->cond);
        }
        pthread_mutex_unlock(&c->lock);
    }
    if (flushed && c->wl_dpy) {
        wl_display_flush_clients(c->wl_dpy);
    }
    schedule_idle_cb_timer_mt(c);
    return G_SOURCE_CONTINUE;
}

/* One-shot event-driven timer for idle Wayland frame probes (~60 Hz), occluded 1 Hz keepalive,
 * and unbound wl_surface 250 ms keepalive. ZERO polling timers run when idle! */
static gboolean on_idle_cb_tick(gpointer user_data) {
    compositor_t *c = (compositor_t *)user_data;
    c->idle_cb_timer_src = 0;
    c->idle_cb_timer_deadline_ms = 0;

    /* Recheck IVSHMEM occlusion if any attached slot is currently occluded (prevents permanent 1 Hz stall) */
    bool any_occ = false;
    pthread_mutex_lock(&c->lock);
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        if (c->slots[i].attached && c->slots[i].occluded) {
            any_occ = true;
            break;
        }
    }
    pthread_mutex_unlock(&c->lock);
    if (any_occ) {
        recompute_slot_occlusion_mt(c);
        if (c->idle_cb_timer_src) {
            g_source_remove(c->idle_cb_timer_src);
            c->idle_cb_timer_src = 0;
            c->idle_cb_timer_deadline_ms = 0;
        }
    }

    uint64_t now = now_ms();
    bool flushed = false;

    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        portal_slot_t *sl = &c->slots[i];
        if (wl_list_empty(&sl->frame_cbs)) continue;

        pthread_mutex_lock(&c->lock);
        bool is_occ = sl->occluded;
        pthread_mutex_unlock(&c->lock);

        if (is_occ) {
            if ((now - sl->last_cb_ms) >= 1000ULL) {
                if (fire_frame_cbs_list(&sl->frame_cbs, (uint32_t)now)) {
                    sl->frame_cb_idle_ms = 0;
                    sl->last_cb_ms = now;
                    flushed = true;
                }
            }
        } else if (sl->frame_cb_idle_ms != 0 && (now - sl->last_cb_ms) >= 15ULL) {
            if (fire_frame_cbs_list(&sl->frame_cbs, (uint32_t)now)) {
                sl->frame_cb_idle_ms = 0;
                sl->last_cb_ms = now;
                flushed = true;
            }
        }
    }

    /* Keepalive for unbound wl_surfaces so offscreen/unmatched surfaces never starve on wl_surface.frame */
    for (unsigned ci = 0; ci < STAGE3_MAX_CLIENTS; ci++) {
        if (!c->clients[ci].active) continue;
        for (wl_surf_state_t *sf = c->clients[ci].surfaces; sf; sf = sf->next) {
            if (sf->slot || wl_list_empty(&sf->committed_frame_cbs)) continue;
            if ((now - sf->last_cb_ms) >= 250ULL) {
                if (fire_frame_cbs_list(&sf->committed_frame_cbs, (uint32_t)now)) {
                    sf->last_cb_ms = now;
                    flushed = true;
                }
            }
        }
    }

    if (flushed && c->wl_dpy) {
        wl_display_flush_clients(c->wl_dpy);
    }
    schedule_idle_cb_timer_mt(c);
    return G_SOURCE_REMOVE;
}

static void schedule_idle_cb_timer_mt(compositor_t *c) {
    uint64_t now = now_ms();
    bool need = false;
    uint64_t min_wait = 1000ULL;

    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        portal_slot_t *sl = &c->slots[i];
        if (wl_list_empty(&sl->frame_cbs)) continue;

        pthread_mutex_lock(&c->lock);
        bool is_occ = sl->occluded;
        pthread_mutex_unlock(&c->lock);

        if (is_occ) {
            uint64_t el = (now >= sl->last_cb_ms) ? (now - sl->last_cb_ms) : 0ULL;
            uint64_t w  = (el >= 1000ULL) ? 1ULL : (1000ULL - el);
            if (!need || w < min_wait) {
                min_wait = w;
                need = true;
            }
        } else if (sl->frame_cb_idle_ms != 0) {
            uint64_t el = (now >= sl->last_cb_ms) ? (now - sl->last_cb_ms) : 0ULL;
            uint64_t w  = (el >= 15ULL) ? 1ULL : (15ULL - el);
            if (!need || w < min_wait) {
                min_wait = w;
                need = true;
            }
        }
    }

    for (unsigned ci = 0; ci < STAGE3_MAX_CLIENTS; ci++) {
        if (!c->clients[ci].active) continue;
        for (wl_surf_state_t *sf = c->clients[ci].surfaces; sf; sf = sf->next) {
            if (sf->slot || wl_list_empty(&sf->committed_frame_cbs)) continue;
            uint64_t el = (now >= sf->last_cb_ms) ? (now - sf->last_cb_ms) : 0ULL;
            uint64_t w  = (el >= 250ULL) ? 1ULL : (250ULL - el);
            if (!need || w < min_wait) {
                min_wait = w;
                need = true;
            }
        }
    }

    if (!need) {
        if (c->idle_cb_timer_src) {
            g_source_remove(c->idle_cb_timer_src);
            c->idle_cb_timer_src = 0;
            c->idle_cb_timer_deadline_ms = 0;
        }
        return;
    }

    if (min_wait < 1ULL) min_wait = 1ULL;
    if (min_wait > 1000ULL) min_wait = 1000ULL;
    uint64_t target_deadline = now + min_wait;

    if (c->idle_cb_timer_src && c->idle_cb_timer_deadline_ms <= target_deadline) {
        return;
    }
    if (c->idle_cb_timer_src) {
        g_source_remove(c->idle_cb_timer_src);
    }
    c->idle_cb_timer_deadline_ms = target_deadline;
    c->idle_cb_timer_src = g_timeout_add((guint)min_wait, on_idle_cb_tick, c);
}

/* ============================================================================
 * Embedded Headless Wayland Server (Main Thread Only!)
 * Supports BOTH rootless multi-window Xwayland (xwayland_shell_v1 + WL_SURFACE_ID)
 * and legacy rootful Xwayland (xdg_wm_base), plus wp_linux_drm_syncobj_v1,
 * zwp_linux_dmabuf_v1 v4, wp_viewporter, wp_tearing_control_v1, wl_output v4 + xdg_output_v1.
 * ============================================================================ */
static portal_client_t *find_client_by_wl(compositor_t *c, struct wl_client *wl) {
    for (unsigned i = 0; i < STAGE3_MAX_CLIENTS; i++) {
        if (c->clients[i].active && c->clients[i].wl_client == wl) {
            return &c->clients[i];
        }
    }
    return NULL;
}

static void slot_clear_surface(compositor_t *c, portal_slot_t *sl, bool allow_tombstone) {
    if (sl->bound_surf) {
        wl_surf_state_t *old_sf = sl->bound_surf;
        wl_seat_detach_surface_mt(c, old_sf);
        old_sf->slot = NULL;
        sl->bound_surf = NULL;
    }
    sl->want_serial      = 0;
    sl->want_surf_id     = 0;
    sl->xdg_surface_res  = NULL;
    sl->xdg_toplevel_res = NULL;

    bool flushed = fire_frame_cbs_list(&sl->frame_cbs, (uint32_t)now_ms());
    sl->frame_cb_idle_ms = 0;

    wl_dmabuf_buf_t     *old_db     = NULL;
    tomb_prev_refs_t     prev_tomb;
    memset(&prev_tomb, 0, sizeof(prev_tomb));
    wl_sync_timeline_t  *old_acq    = NULL;
    wl_syncobj_merger_t *old_merger = NULL;
    bool started_tomb = false;
    pthread_mutex_lock(&c->lock);
    if (allow_tombstone && sl->has_content &&
        (sl->visible || (sl->shm_latched && sl->shm_lvis) || sl->last_mt_visible) &&
        !c->shutting_down) {
        slot_start_tombstone_locked(c, sl, &prev_tomb);
        started_tomb = true;
    }
    old_db = sl->cur_db;
    sl->cur_db = NULL;
    old_acq = sl->cur_acq_tl;
    sl->cur_acq_tl = NULL;
    sl->cur_acq_pt = 0;
    sl->cur_acq_consumed = false;
    old_merger = sl->cur_rel_merger;
    sl->cur_rel_merger = NULL;
    free(sl->shm_rgba);
    sl->shm_rgba = NULL;
    sl->shm_w = sl->shm_h = 0;
    sl->shm_dirty = false;
    sl->use_shm = false;
    sl->has_alpha = false;
    sl->buf_w = sl->buf_h = 0;
    sl->surf_w = sl->surf_h = 0;
    sl->uv_x = 0.0f;
    sl->uv_y = 0.0f;
    sl->uv_w = 1.0f;
    sl->uv_h = 1.0f;
    sl->tearing_async = false;
    sl->has_content = false;
    sl->buf_gen++;
    sl->latched_frame = false;
    sl->snap_cb_seq = sl->cb_seq;
    sl->latched_cb_seq = sl->cb_seq;
    c->render_dirty = true;
    pthread_cond_signal(&c->cond);
    pthread_mutex_unlock(&c->lock);

    flushed |= tomb_prev_refs_release_mt(c, &prev_tomb);
    if (started_tomb) {
        arm_tombstone_timer_mt(c);
    }
    if (old_acq) {
        sync_tl_unref(old_acq);
    }
    if (old_merger) {
        wl_syncobj_merger_unref(old_merger);
    }
    if (old_db) {
        if (dmabuf_unlock_mt(c, old_db)) {
            flushed = true;
        }
    }
    if (flushed && c->wl_dpy) {
        wl_display_flush_clients(c->wl_dpy);
    }
    update_low_latency_present_mt(c);
    schedule_idle_cb_timer_mt(c);
}

static void slot_detach_all(compositor_t *c, portal_slot_t *sl) {
    if (sl && sl->index >= 0) {
        if (c->manual_unlock_slot == sl->index) {
            c->user_manual_unlock = false;
            c->manual_unlock_slot = -1;
        }
        if (c->sys_combo_escape_slot == sl->index) {
            __atomic_store_n(&c->sys_combo_escape_slot, -1, __ATOMIC_RELEASE);
            c->sys_combo_escape_rel_ms = 0ULL;
        }
    }
    sl->owner_client = NULL;
    sl->ready_sent   = false;
    tomb_prev_refs_t prev_tomb;
    memset(&prev_tomb, 0, sizeof(prev_tomb));
    bool started_tomb = false;
    pthread_mutex_lock(&c->lock);
    if (sl->has_content &&
        (sl->visible || (sl->shm_latched && sl->shm_lvis) || sl->last_mt_visible) &&
        !c->shutting_down) {
        slot_start_tombstone_locked(c, sl, &prev_tomb);
        started_tomb = true;
    }
    sl->attached           = false;
    sl->visible            = false;
    sl->is_popup           = false;
    sl->focused            = false;
    sl->occluded           = false;
    sl->tearing_async      = false;
    sl->has_alpha          = false;
    sl->last_mt_visible    = false;
    sl->ever_shown_content = false;
    sl->shm_latched        = false;
    sl->epoch              = 0u;
    sl->last_commit_us     = 0ULL;
    pthread_mutex_unlock(&c->lock);
    if (tomb_prev_refs_release_mt(c, &prev_tomb) && c->wl_dpy) {
        wl_display_flush_clients(c->wl_dpy);
    }
    if (started_tomb) {
        arm_tombstone_timer_mt(c);
    }
    slot_clear_surface(c, sl, false);
    /* Wave 5 IVSHMEM v2 strict single-writer ownership: NEVER write c->s3_shm->slots[i] from host! */
}

static void client_detach_all_slots(compositor_t *c, portal_client_t *cli) {
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        if (c->slots[i].owner_client == cli) {
            slot_detach_all(c, &c->slots[i]);
        }
    }
}

static void client_detach_outputs_mt(portal_client_t *cli) {
    if (!cli) return;
    wl_client_output_t *co, *tmp;
    wl_list_for_each_safe(co, tmp, &cli->outputs, link) {
        wl_list_remove(&co->link);
        wl_list_init(&co->link);
        co->owner = NULL;
    }
}

static void on_wl_client_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    portal_client_t *cli = wl_container_of(listener, cli, client_destroy_listener);
    fprintf(stderr, "[win98-compositor] Wayland client disconnected (client_id=%d)\n", cli->id);
    client_cancel_cursor_hot_timer_mt(cli);
    cli->last_cursor_surf = NULL;
    clear_client_direct_state_mt(&g_comp, cli);
    client_detach_seat_mt(&g_comp, cli);
    cli->wl_client = NULL;
    cli->active    = false;
    cli->ctrl_fd   = -1;
    client_detach_outputs_mt(cli);
    client_detach_all_slots(&g_comp, cli);
    recompute_slot_occlusion_mt(&g_comp);
}

static bool surf_clear_early(compositor_t *c, wl_surf_state_t *sf) {
    free(sf->early_shm_rgba);
    sf->early_shm_rgba = NULL;
    sf->early_shm_w = sf->early_shm_h = 0;
    sf->early_use_shm = false;
    sf->early_shm_has_alpha = false;
    if (sf->early_acq_tl) {
        sync_tl_unref(sf->early_acq_tl);
        sf->early_acq_tl = NULL;
        sf->early_acq_pt = 0;
    }
    if (sf->early_rel_merger) {
        wl_syncobj_merger_unref(sf->early_rel_merger);
        sf->early_rel_merger = NULL;
    }
    wl_dmabuf_buf_t *old_db = sf->early_db;
    sf->early_db = NULL;
    if (old_db) {
        return dmabuf_unlock_mt(c, old_db);
    }
    return false;
}

/* Bind a wl_surf_state_t to a Stage-3 slot and promote any early-committed frame */
static void bind_surface_to_slot(compositor_t *c, wl_surf_state_t *sf, portal_slot_t *sl, bool emit_ready) {
    if (!sf || !sl) return;
    if (sl->bound_surf == sf && sf->slot == sl) return;
    if (sl->bound_surf && sl->bound_surf != sf) {
        slot_clear_surface(c, sl, false);
    }
    if (sf->slot && sf->slot != sl) {
        portal_slot_t *old_sl = sf->slot;
        slot_clear_surface(c, old_sl, false);
        old_sl->owner_client = NULL;
        old_sl->ready_sent   = false;
        pthread_mutex_lock(&c->lock);
        old_sl->attached           = false;
        old_sl->visible            = false;
        old_sl->epoch              = 0u;
        old_sl->shm_latched        = false;
        old_sl->last_mt_visible    = false;
        old_sl->ever_shown_content = false;
        pthread_mutex_unlock(&c->lock);
    }
    sf->slot             = sl;
    sl->bound_surf       = sf;
    sl->want_serial      = 0;
    sl->want_surf_id     = 0;
    sl->xdg_surface_res  = sf->xdg_surface_res;
    sl->xdg_toplevel_res = sf->xdg_toplevel_res;
    if (sf->cursor_rgba) {
        free(sf->cursor_rgba);
        sf->cursor_rgba = NULL;
        sf->cursor_w = sf->cursor_h = sf->cursor_stride = 0;
    }

    bool promoted_frame = false;
    bool is_occ = false;
    bool flushed = false;
    bool has_early_cbs = !wl_list_empty(&sf->committed_frame_cbs);
    uint64_t ncb = 0;
    wl_dmabuf_buf_t     *old_db     = NULL;
    wl_sync_timeline_t  *old_acq    = NULL;
    wl_syncobj_merger_t *old_merger = NULL;

    if (sf->early_db || sf->early_shm_rgba) {
        uint32_t bw = sf->early_db ? sf->early_db->width : sf->early_shm_w;
        uint32_t bh = sf->early_db ? sf->early_db->height : sf->early_shm_h;
        uint32_t sw = 0, sh = 0;
        float uvx = 0.0f, uvy = 0.0f, uvw = 1.0f, uvh = 1.0f;
        compute_slot_viewport(bw, bh, sf->cur_scale,
                              sf->cur_vp_has_src, sf->cur_vp_src_x, sf->cur_vp_src_y,
                              sf->cur_vp_src_w, sf->cur_vp_src_h,
                              sf->cur_vp_has_dst, sf->cur_vp_dst_w, sf->cur_vp_dst_h,
                              &sw, &sh, &uvx, &uvy, &uvw, &uvh);
        bool early_b_alpha = sf->early_db ? buf_has_alpha(sf->early_db->format) : sf->early_shm_has_alpha;
        bool new_has_alpha = early_b_alpha && !surf_opaque_covers_rect(sf, sw, sh);

        pthread_mutex_lock(&c->lock);
        sl->buf_gen++;
        if (has_early_cbs) {
            ncb = ++sl->cb_seq;
        }
        old_db     = sl->cur_db;
        old_acq    = sl->cur_acq_tl;
        old_merger = sl->cur_rel_merger;
        if (sf->early_db) {
            sl->cur_db           = sf->early_db;
            sf->early_db         = NULL;
            sl->cur_acq_tl       = sf->early_acq_tl;
            sl->cur_acq_pt       = sf->early_acq_pt;
            sl->cur_acq_consumed = false;
            sl->cur_rel_merger   = sf->early_rel_merger;
            sf->early_acq_tl     = NULL;
            sf->early_acq_pt     = 0;
            sf->early_rel_merger = NULL;
            free(sl->shm_rgba);
            sl->shm_rgba         = NULL;
            sl->shm_w = sl->shm_h = 0;
            sl->shm_dirty        = false;
            sl->use_shm          = false;
            sl->buf_w            = sl->cur_db->width;
            sl->buf_h            = sl->cur_db->height;
            sl->has_content      = true;
        } else if (sf->early_shm_rgba) {
            sl->cur_db           = NULL;
            sl->cur_acq_tl       = NULL;
            sl->cur_acq_pt       = 0;
            sl->cur_acq_consumed = false;
            sl->cur_rel_merger   = NULL;
            free(sl->shm_rgba);
            sl->shm_rgba         = sf->early_shm_rgba;
            sf->early_shm_rgba   = NULL;
            sl->shm_w            = sf->early_shm_w;
            sl->shm_h            = sf->early_shm_h;
            sl->shm_dirty        = true;
            sl->use_shm          = true;
            sl->buf_w            = sl->shm_w;
            sl->buf_h            = sl->shm_h;
            sl->has_content      = true;
            sf->early_shm_w = sf->early_shm_h = 0;
            sf->early_use_shm = false;
            sf->early_shm_has_alpha = false;
        }
        sl->has_alpha      = new_has_alpha;
        if (sl->visible || (sl->shm_latched && sl->shm_lvis)) {
            sl->ever_shown_content = true;
        }
        sl->surf_w         = sw;
        sl->surf_h         = sh;
        sl->uv_x           = uvx;
        sl->uv_y           = uvy;
        sl->uv_w           = uvw;
        sl->uv_h           = uvh;
        sl->tearing_async  = sf->cur_tearing_async;
        sl->last_commit_us = now_us();
        sl->frames_committed++;
        is_occ = sl->occluded;
        if (!is_occ) {
            c->slot_commits_stats++;
            c->last_slot_commit_ms = now_ms();
            c->slot_dirty = true;
            c->render_dirty = true;
            pthread_cond_signal(&c->cond);
        }
        pthread_mutex_unlock(&c->lock);
        promoted_frame = !is_occ;
        if (old_acq) sync_tl_unref(old_acq);
        if (old_merger) wl_syncobj_merger_unref(old_merger);
        if (old_db) {
            flushed |= dmabuf_unlock_mt(c, old_db);
        }
        if (emit_ready) {
            slot_maybe_send_ready_mt(c, sl);
        }
    } else {
        pthread_mutex_lock(&c->lock);
        if (has_early_cbs) {
            ncb = ++sl->cb_seq;
        }
        sl->tearing_async = sf->cur_tearing_async;
        is_occ = sl->occluded;
        pthread_mutex_unlock(&c->lock);
    }

    if (has_early_cbs) {
        wl_frame_cb_t *fcb;
        wl_list_for_each(fcb, &sf->committed_frame_cbs, link) {
            fcb->commit_seq = ncb;
        }
        wl_list_insert_list(sl->frame_cbs.prev, &sf->committed_frame_cbs);
        wl_list_init(&sf->committed_frame_cbs);
        if (promoted_frame) {
            sl->frame_cb_idle_ms = 0;
        } else {
            sl->frame_cb_idle_ms = now_ms();
            schedule_idle_cb_timer_mt(c);
        }
    } else if (!wl_list_empty(&sl->frame_cbs) && !promoted_frame) {
        sl->frame_cb_idle_ms = now_ms();
        schedule_idle_cb_timer_mt(c);
    }

    if (flushed && c->wl_dpy) {
        wl_display_flush_clients(c->wl_dpy);
    }
    update_low_latency_present_mt(c);
}

/* Try to satisfy any slot waiting on (cli, xw_serial or obj_id) */
static void try_match_waiting_slots(compositor_t *c, wl_surf_state_t *sf) {
    if (!sf || !sf->owner || sf->slot) return;
    portal_client_t *cli = sf->owner;
    if (cli->legacy_rootful && cli->legacy_slot >= 0 && cli->legacy_slot < (int)STAGE3_MAX_SLOTS) {
        portal_slot_t *sl = &c->slots[cli->legacy_slot];
        if (sl->attached && sl->owner_client == cli && !sl->bound_surf) {
            bind_surface_to_slot(c, sf, sl, true);
            return;
        }
    }
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        portal_slot_t *sl = &c->slots[i];
        if (!sl->attached || sl->owner_client != cli || sl->bound_surf) continue;
        if ((sl->want_serial != 0 && sf->xw_serial == sl->want_serial) ||
            (sl->want_serial == 0 && sl->want_surf_id != 0 && sf->obj_id == sl->want_surf_id)) {
            bind_surface_to_slot(c, sf, sl, true);
            return;
        }
    }
}

/* --- wl_buffer (DMA-BUF) --- */
static void dmabuf_buf_destroy_req(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static const struct wl_buffer_interface k_dmabuf_buf_iface = {
    .destroy = dmabuf_buf_destroy_req,
};

static void dmabuf_buf_resource_destroy(struct wl_resource *resource) {
    wl_dmabuf_buf_t *b = (wl_dmabuf_buf_t *)wl_resource_get_user_data(resource);
    if (!b) return;
    b->resource = NULL;
    /* Pending surface attachments are automatically cleared by wl_surf_state_t.pending_buf_destroy!
     * Active slot/render locks keep b alive until unlocked -> ZERO UAF and ZERO black flash! */
    pthread_mutex_lock(&g_comp.lock);
    dmabuf_unref_locked(&g_comp, b);
    pthread_mutex_unlock(&g_comp.lock);
}

static bool is_dmabuf_buffer(struct wl_resource *res) {
    return res && wl_resource_instance_of(res, &wl_buffer_interface, &k_dmabuf_buf_iface);
}

/* --- zwp_linux_buffer_params_v1 (Strict wlroots-grade protocol validation!) --- */
static void params_close_fds(wl_dmabuf_params_t *p) {
    if (!p) return;
    for (int i = 0; i < 4; i++) {
        if (p->fd[i] >= 0) {
            close(p->fd[i]);
            p->fd[i] = -1;
        }
    }
}

static void params_destroy_res(struct wl_resource *res) {
    wl_dmabuf_params_t *p = (wl_dmabuf_params_t *)wl_resource_get_user_data(res);
    if (!p) return;
    params_close_fds(p);
    free(p);
}

static void params_destroy(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_resource_destroy(res);
}

static void params_add(struct wl_client *client, struct wl_resource *res,
                       int32_t fd, uint32_t plane_idx, uint32_t offset,
                       uint32_t stride, uint32_t mod_hi, uint32_t mod_lo) {
    (void)client;
    wl_dmabuf_params_t *p = (wl_dmabuf_params_t *)wl_resource_get_user_data(res);
    if (!p || p->used) {
        wl_resource_post_error(res, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_ALREADY_USED,
                               "zwp_linux_buffer_params_v1 already used");
        close(fd);
        return;
    }
    if (plane_idx >= 4u) {
        wl_resource_post_error(res, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_IDX,
                               "DMA-BUF plane index %u out of range (>= 4)", plane_idx);
        close(fd);
        return;
    }
    if (p->fd[plane_idx] >= 0) {
        wl_resource_post_error(res, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_SET,
                               "DMA-BUF plane %u already set", plane_idx);
        close(fd);
        return;
    }
    uint64_t mod = ((uint64_t)mod_hi << 32) | (uint64_t)mod_lo;
    if (p->has_modifier && mod != p->common_modifier) {
        wl_resource_post_error(res, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_FORMAT,
                               "DMA-BUF plane %u modifier 0x%llx != 0x%llx",
                               plane_idx, (unsigned long long)mod,
                               (unsigned long long)p->common_modifier);
        close(fd);
        return;
    }
    p->common_modifier     = mod;
    p->has_modifier        = true;
    p->fd[plane_idx]       = fd;
    p->offset[plane_idx]   = offset;
    p->stride[plane_idx]   = stride;
    p->modifier[plane_idx] = mod;
    p->planes_added++;
    if ((int)plane_idx + 1 > p->num_planes) {
        p->num_planes = (int)plane_idx + 1;
    }
}

static void params_create_common(struct wl_client *client, struct wl_resource *res,
                                 uint32_t buffer_id, int32_t width, int32_t height,
                                 uint32_t format, uint32_t flags, bool is_immed) {
    wl_dmabuf_params_t *p = (wl_dmabuf_params_t *)wl_resource_get_user_data(res);
    if (!p || p->used) {
        wl_resource_post_error(res, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_ALREADY_USED,
                               "zwp_linux_buffer_params_v1 already used");
        return;
    }
    p->used = true;

    if (p->planes_added <= 0 || p->num_planes < 1 || p->fd[0] < 0) {
        wl_resource_post_error(res, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INCOMPLETE,
                               "no DMA-BUF planes added");
        params_close_fds(p);
        return;
    }
    for (int i = 0; i < p->num_planes; i++) {
        if (p->fd[i] < 0) {
            wl_resource_post_error(res, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INCOMPLETE,
                                   "gap in DMA-BUF planes at index %d", i);
            params_close_fds(p);
            return;
        }
    }

    uint32_t ver = (uint32_t)wl_resource_get_version(res);
    if (!zwp_linux_buffer_params_v1_flags_is_valid(flags, ver)) {
        wl_resource_post_error(res, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_FORMAT,
                               "unknown DMA-BUF flags 0x%x", flags);
        params_close_fds(p);
        return;
    }

    if (width <= 0 || height <= 0) {
        wl_resource_post_error(res, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_DIMENSIONS,
                               "invalid DMA-BUF dimensions %dx%d", width, height);
        params_close_fds(p);
        return;
    }

    /* Reject Y_INVERT / INTERLACED / BOTTOM_FIRST cleanly instead of silently rendering upside-down */
    if (flags != 0u) {
        params_close_fds(p);
        if (!is_immed) {
            zwp_linux_buffer_params_v1_send_failed(res);
        } else {
            wl_resource_post_error(res, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_WL_BUFFER,
                                   "unsupported DMA-BUF flags 0x%x", flags);
        }
        return;
    }

    for (int i = 0; i < p->num_planes; i++) {
        if (p->stride[i] == 0u ||
            (uint64_t)p->offset[i] + (uint64_t)p->stride[i] > UINT32_MAX ||
            (uint64_t)p->offset[i] + (uint64_t)p->stride[i] * (uint64_t)height > UINT32_MAX) {
            wl_resource_post_error(res, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_OUT_OF_BOUNDS,
                                   "DMA-BUF plane %d stride/offset overflow", i);
            params_close_fds(p);
            return;
        }
        off_t bo_sz = lseek(p->fd[i], 0, SEEK_END);
        if (bo_sz != (off_t)-1) {
            if ((uint64_t)p->offset[i] > (uint64_t)bo_sz ||
                (uint64_t)p->offset[i] + (uint64_t)p->stride[i] > (uint64_t)bo_sz ||
                (i == 0 && (uint64_t)p->offset[i] + (uint64_t)p->stride[i] * (uint64_t)height > (uint64_t)bo_sz)) {
                wl_resource_post_error(res, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_OUT_OF_BOUNDS,
                                       "DMA-BUF plane %d exceeds BO size %lld", i, (long long)bo_sz);
                params_close_fds(p);
                return;
            }
        }
    }

    wl_dmabuf_buf_t *b = (wl_dmabuf_buf_t *)calloc(1, sizeof(*b));
    if (!b) {
        params_close_fds(p);
        wl_resource_post_no_memory(res);
        return;
    }
    struct wl_resource *bres = wl_resource_create(client, &wl_buffer_interface, 1,
                                                  is_immed ? buffer_id : 0);
    if (!bres) {
        free(b);
        params_close_fds(p);
        wl_resource_post_no_memory(res);
        return;
    }

    b->resource   = bres;
    b->width      = (uint32_t)width;
    b->height     = (uint32_t)height;
    b->format     = format;
    b->flags      = flags;
    b->num_planes = p->num_planes;
    b->egl_img    = EGL_NO_IMAGE_KHR;
    b->refcnt     = 1; /* Owned by Wayland wl_buffer resource */
    b->active_locks = 0;
    for (int i = 0; i < 4; i++) b->fd[i] = -1;
    for (int i = 0; i < p->num_planes; i++) {
        b->fd[i]       = p->fd[i];
        p->fd[i]       = -1;
        b->offset[i]   = p->offset[i];
        b->stride[i]   = p->stride[i];
        b->modifier[i] = p->modifier[i];
    }

    wl_resource_set_implementation(bres, &k_dmabuf_buf_iface, b, dmabuf_buf_resource_destroy);
    if (!is_immed) {
        zwp_linux_buffer_params_v1_send_created(res, bres);
    }
}

static void params_create(struct wl_client *client, struct wl_resource *res,
                          int32_t width, int32_t height, uint32_t format, uint32_t flags) {
    params_create_common(client, res, 0, width, height, format, flags, false);
}

static void params_create_immed(struct wl_client *client, struct wl_resource *res,
                                uint32_t buffer_id, int32_t width, int32_t height,
                                uint32_t format, uint32_t flags) {
    params_create_common(client, res, buffer_id, width, height, format, flags, true);
}

static const struct zwp_linux_buffer_params_v1_interface k_params_iface = {
    .destroy      = params_destroy,
    .add          = params_add,
    .create       = params_create,
    .create_immed = params_create_immed,
};

/* --- zwp_linux_dmabuf_feedback_v1 --- */
static void feedback_destroy(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_resource_destroy(res);
}

static const struct zwp_linux_dmabuf_feedback_v1_interface k_feedback_iface = {
    .destroy = feedback_destroy,
};

static void send_dmabuf_feedback(compositor_t *c, struct wl_resource *fb_res) {
    if (c->dmabuf_table_fd < 0 || c->dmabuf_table_size == 0) return;

    struct wl_array dev_arr, idx_arr;
    wl_array_init(&dev_arr);
    dev_t *d = (dev_t *)wl_array_add(&dev_arr, sizeof(dev_t));
    if (d) *d = c->drm_render_dev;

    wl_array_init(&idx_arr);
    if (c->dmabuf_tranche_count > 0) {
        void *dst = wl_array_add(&idx_arr, c->dmabuf_tranche_count * sizeof(uint16_t));
        if (dst) {
            memcpy(dst, c->dmabuf_tranche_indices, c->dmabuf_tranche_count * sizeof(uint16_t));
        }
    }

    zwp_linux_dmabuf_feedback_v1_send_format_table(fb_res, c->dmabuf_table_fd, c->dmabuf_table_size);
    zwp_linux_dmabuf_feedback_v1_send_main_device(fb_res, &dev_arr);
    zwp_linux_dmabuf_feedback_v1_send_tranche_target_device(fb_res, &dev_arr);
    zwp_linux_dmabuf_feedback_v1_send_tranche_flags(fb_res, 0);
    zwp_linux_dmabuf_feedback_v1_send_tranche_formats(fb_res, &idx_arr);
    zwp_linux_dmabuf_feedback_v1_send_tranche_done(fb_res);
    zwp_linux_dmabuf_feedback_v1_send_done(fb_res);

    wl_array_release(&dev_arr);
    wl_array_release(&idx_arr);
}

/* --- zwp_linux_dmabuf_v1 --- */
static void dmabuf_destroy(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_resource_destroy(res);
}

static void dmabuf_create_params(struct wl_client *client, struct wl_resource *res, uint32_t params_id) {
    wl_dmabuf_params_t *p = (wl_dmabuf_params_t *)calloc(1, sizeof(*p));
    if (!p) {
        wl_resource_post_no_memory(res);
        return;
    }
    for (int i = 0; i < 4; i++) p->fd[i] = -1;
    struct wl_resource *pres = wl_resource_create(client, &zwp_linux_buffer_params_v1_interface,
                                                  wl_resource_get_version(res), params_id);
    if (!pres) {
        free(p);
        wl_resource_post_no_memory(res);
        return;
    }
    wl_resource_set_implementation(pres, &k_params_iface, p, params_destroy_res);
}

static void dmabuf_get_default_feedback(struct wl_client *client, struct wl_resource *res, uint32_t id) {
    struct wl_resource *fres = wl_resource_create(client, &zwp_linux_dmabuf_feedback_v1_interface,
                                                  wl_resource_get_version(res), id);
    if (!fres) {
        wl_resource_post_no_memory(res);
        return;
    }
    wl_resource_set_implementation(fres, &k_feedback_iface, NULL, NULL);
    send_dmabuf_feedback(&g_comp, fres);
}

static void dmabuf_get_surface_feedback(struct wl_client *client, struct wl_resource *res,
                                        uint32_t id, struct wl_resource *surface) {
    (void)surface;
    dmabuf_get_default_feedback(client, res, id);
}

static const struct zwp_linux_dmabuf_v1_interface k_dmabuf_iface = {
    .destroy              = dmabuf_destroy,
    .create_params        = dmabuf_create_params,
    .get_default_feedback = dmabuf_get_default_feedback,
    .get_surface_feedback = dmabuf_get_surface_feedback,
};

static void bind_dmabuf(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    compositor_t *c = (compositor_t *)data;
    uint32_t v = version < 4 ? version : 4;
    struct wl_resource *res = wl_resource_create(client, &zwp_linux_dmabuf_v1_interface, (int)v, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_dmabuf_iface, c, NULL);

    if (v < 4) {
        /* Advertise real EGL-queried non-external formats/modifiers from c->dmabuf_entries.
         * Entries are grouped consecutively per format. Avoid sending ONLY {INVALID, LINEAR}
         * (wlroots/wlr_linux_dmabuf_v1.c:803-811 — Xwayland #1166). */
        size_t pos = 0;
        while (pos < c->dmabuf_entry_count) {
            uint32_t f = c->dmabuf_entries[pos].format;
            size_t end = pos;
            bool has_inv = false, has_lin = false;
            while (end < c->dmabuf_entry_count && c->dmabuf_entries[end].format == f) {
                if (c->dmabuf_entries[end].modifier == DRM_FORMAT_MOD_INVALID) has_inv = true;
                if (c->dmabuf_entries[end].modifier == DRM_FORMAT_MOD_LINEAR)  has_lin = true;
                end++;
            }
            size_t cnt = end - pos;
            if (v < 3) {
                if (has_inv) zwp_linux_dmabuf_v1_send_format(res, f);
            } else if (cnt == 2u && has_inv && has_lin) {
                uint64_t mod = DRM_FORMAT_MOD_INVALID;
                zwp_linux_dmabuf_v1_send_modifier(res, f,
                    (uint32_t)(mod >> 32), (uint32_t)(mod & 0xFFFFFFFFu));
            } else {
                for (size_t k = pos; k < end; k++) {
                    uint64_t mod = c->dmabuf_entries[k].modifier;
                    zwp_linux_dmabuf_v1_send_modifier(res, f,
                        (uint32_t)(mod >> 32), (uint32_t)(mod & 0xFFFFFFFFu));
                }
            }
            pos = end;
        }
    }
}

/* --- wl_surface (Zero-UAF double-buffered state + async explicit sync + viewporter + tearing) --- */
static void surf_set_pending_buf(wl_surf_state_t *sf, struct wl_resource *buf_res) {
    wl_list_remove(&sf->pending_buf_destroy.link);
    wl_list_init(&sf->pending_buf_destroy.link);
    sf->pending_buf_res = buf_res;
    if (buf_res) {
        wl_resource_add_destroy_listener(buf_res, &sf->pending_buf_destroy);
    }
}

static void pending_buf_handle_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    wl_surf_state_t *sf = wl_container_of(listener, sf, pending_buf_destroy);
    surf_set_pending_buf(sf, NULL);
    sf->pending_buf_set = false;
}

static void surf_commit_data_cleanup(compositor_t *c, surf_commit_data_t *cd, bool destroy_cbs) {
    if (!cd) return;
    if (cd->rel_merger) {
        wl_syncobj_merger_unref(cd->rel_merger);
        cd->rel_merger = NULL;
    }
    if (cd->acq_tl) {
        sync_tl_unref(cd->acq_tl);
        cd->acq_tl = NULL;
    }
    if (cd->db) {
        dmabuf_unlock_mt(c, cd->db);
        cd->db = NULL;
    }
    if (cd->shm_rgba) {
        free(cd->shm_rgba);
        cd->shm_rgba = NULL;
    }
    if (destroy_cbs) {
        destroy_frame_cbs_list(&cd->frame_cbs);
    }
}

static void surf_locked_stop_watcher(wl_surf_state_t *sf) {
    if (!sf) return;
    if (sf->locked_src) {
        g_source_remove(sf->locked_src);
        sf->locked_src = 0;
    }
    if (sf->locked_efd >= 0) {
        close(sf->locked_efd);
        sf->locked_efd = -1;
    }
}

/* Tear down all queued async-acquire commits strictly on wl_surface destruction. */
static void surf_locked_destroy_all(compositor_t *c, wl_surf_state_t *sf) {
    if (!sf) return;
    surf_locked_stop_watcher(sf);
    while (sf->locked_head) {
        surf_locked_commit_t *lc = sf->locked_head;
        sf->locked_head = lc->next;
        surf_commit_data_cleanup(c, &lc->cd, true);
        free(lc);
    }
    sf->locked_tail = NULL;
}

static void surf_resource_destroy(struct wl_resource *res) {
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    if (!sf) return;

    wl_seat_detach_surface_mt(&g_comp, sf);
    if (sf->ptr_constraint) {
        wl_ptr_constraint_t *pc = sf->ptr_constraint;
        sf->ptr_constraint = NULL;
        pc->surf = NULL;
    }
    if (sf->owner && sf->owner->last_cursor_surf == sf) {
        sf->owner->last_cursor_surf = NULL;
    }
    if (sf->owner && sf->owner->cursor_surf == sf) {
        client_cancel_cursor_hot_timer_mt(sf->owner);
        sf->owner->cursor_surf    = NULL;
        sf->owner->cursor_x11     = None;
        sf->owner->cursor_hidden  = false;
        sf->owner->cursor_blank   = false;
        sf->owner->cursor_has_set = false;
        if (g_comp.wl_ptr_focus_surf && g_comp.wl_ptr_focus_surf->owner == sf->owner) {
            apply_active_host_cursor_mt(&g_comp);
        }
    }
    free(sf->cursor_rgba);
    sf->cursor_rgba   = NULL;
    sf->cursor_w      = 0;
    sf->cursor_h      = 0;
    sf->cursor_stride = 0;

    surf_set_pending_buf(sf, NULL);
    surf_locked_destroy_all(&g_comp, sf);

    if (sf->slot && sf->slot->bound_surf == sf) {
        slot_clear_surface(&g_comp, sf->slot, true);
    }
    destroy_frame_cbs_list(&sf->pending_frame_cbs);
    destroy_frame_cbs_list(&sf->committed_frame_cbs);

    if (sf->pend_acq_tl) { sync_tl_unref(sf->pend_acq_tl); sf->pend_acq_tl = NULL; }
    if (sf->pend_rel_tl) { sync_tl_unref(sf->pend_rel_tl); sf->pend_rel_tl = NULL; }
    sf->pend_has_acq = false;
    sf->pend_has_rel = false;

    if (surf_clear_early(&g_comp, sf) && g_comp.wl_dpy) {
        wl_display_flush_clients(g_comp.wl_dpy);
    }

    if (sf->xwsurf_res)       wl_resource_set_user_data(sf->xwsurf_res, NULL);
    if (sf->xdg_surface_res)  wl_resource_set_user_data(sf->xdg_surface_res, NULL);
    if (sf->xdg_toplevel_res) wl_resource_set_user_data(sf->xdg_toplevel_res, NULL);
    if (sf->sync_res)         wl_resource_set_user_data(sf->sync_res, NULL);
    if (sf->viewport_res)     wl_resource_set_user_data(sf->viewport_res, NULL);
    if (sf->tearing_res)      wl_resource_set_user_data(sf->tearing_res, NULL);
    sf->surface_res = NULL;

    if (sf->owner) {
        wl_surf_state_t **pp = &sf->owner->surfaces;
        while (*pp) {
            if (*pp == sf) { *pp = sf->next; break; }
            pp = &(*pp)->next;
        }
    }
    free(sf);
}

static void surf_destroy(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    if (sf && sf->role_res != NULL) {
        wl_resource_post_error(res, WL_SURFACE_ERROR_DEFUNCT_ROLE_OBJECT,
                               "wl_surface destroyed before its role object");
        return;
    }
    wl_resource_destroy(res);
}

static void surf_attach(struct wl_client *client, struct wl_resource *res,
                        struct wl_resource *buf_res, int32_t x, int32_t y) {
    (void)client;
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    if (!sf) return;
    if (wl_resource_get_version(res) >= WL_SURFACE_OFFSET_SINCE_VERSION && (x != 0 || y != 0)) {
        wl_resource_post_error(res, WL_SURFACE_ERROR_INVALID_OFFSET,
                               "wl_surface.attach offset (%d,%d) must be (0,0) for v5+", x, y);
        return;
    }
    surf_set_pending_buf(sf, buf_res);
    sf->pending_buf_set = true;
}

static void surf_damage(struct wl_client *client, struct wl_resource *r,
                        int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)client; (void)x; (void)y;
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(r);
    if (sf && w > 0 && h > 0) sf->damaged = true;
}

static void surf_damage_buffer(struct wl_client *client, struct wl_resource *r,
                               int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)client; (void)x; (void)y;
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(r);
    if (sf && w > 0 && h > 0) sf->damaged = true;
}

static void surf_frame(struct wl_client *client, struct wl_resource *res, uint32_t cb_id) {
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    struct wl_resource *cb = wl_resource_create(client, &wl_callback_interface, 1, cb_id);
    if (!cb) {
        wl_resource_post_no_memory(res);
        return;
    }
    if (!sf) {
        wl_callback_send_done(cb, (uint32_t)now_ms());
        wl_resource_destroy(cb);
        return;
    }
    wl_frame_cb_t *fcb = (wl_frame_cb_t *)calloc(1, sizeof(*fcb));
    if (!fcb) {
        wl_resource_destroy(cb);
        wl_resource_post_no_memory(res);
        return;
    }
    fcb->res = cb;
    fcb->commit_seq = 0;
    wl_resource_set_implementation(cb, NULL, fcb, frame_cb_res_destroy);
    /* Strictly double-buffered: appended to pending list until wl_surface.commit! */
    wl_list_insert(sf->pending_frame_cbs.prev, &fcb->link);
}

static const struct wl_region_interface k_region_iface;

static void surf_set_opaque_region(struct wl_client *client, struct wl_resource *r, struct wl_resource *reg) {
    (void)client;
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(r);
    if (!sf) return;
    if (!reg) {
        sf->pend_opaque_has_rect = false;
        sf->pend_opaque_complex  = false;
        sf->pend_opaque_x        = 0;
        sf->pend_opaque_y        = 0;
        sf->pend_opaque_w        = 0;
        sf->pend_opaque_h        = 0;
        return;
    }
    if (!wl_resource_instance_of(reg, &wl_region_interface, &k_region_iface)) {
        return;
    }
    wl_region_state_t *rs = (wl_region_state_t *)wl_resource_get_user_data(reg);
    if (!rs || !rs->has_rect) {
        sf->pend_opaque_has_rect = false;
        sf->pend_opaque_complex  = false;
        sf->pend_opaque_x        = 0;
        sf->pend_opaque_y        = 0;
        sf->pend_opaque_w        = 0;
        sf->pend_opaque_h        = 0;
        return;
    }
    sf->pend_opaque_has_rect = rs->has_rect;
    sf->pend_opaque_complex  = rs->complex;
    sf->pend_opaque_x        = rs->x;
    sf->pend_opaque_y        = rs->y;
    sf->pend_opaque_w        = rs->w;
    sf->pend_opaque_h        = rs->h;
}

static void surf_set_input_region(struct wl_client *client, struct wl_resource *r, struct wl_resource *reg) {
    (void)client; (void)r; (void)reg;
}

/* Apply a validated & acquire-materialized commit payload to sf (and its bound slot if any) */
static void surf_apply_commit_mt(compositor_t *c, wl_surf_state_t *sf, surf_commit_data_t *cd) {
    if (cd->has_xw_serial && !sf->xw_associated) {
        sf->xw_serial     = cd->xw_serial;
        sf->xw_associated = true;
        try_match_waiting_slots(c, sf);
    }

    sf->cur_scale           = cd->scale;
    sf->cur_transform       = cd->transform;
    sf->cur_vp_has_src      = cd->vp_has_src;
    sf->cur_vp_src_x        = cd->vp_src_x;
    sf->cur_vp_src_y        = cd->vp_src_y;
    sf->cur_vp_src_w        = cd->vp_src_w;
    sf->cur_vp_src_h        = cd->vp_src_h;
    sf->cur_vp_has_dst      = cd->vp_has_dst;
    sf->cur_vp_dst_w        = cd->vp_dst_w;
    sf->cur_vp_dst_h        = cd->vp_dst_h;
    sf->cur_tearing_async   = cd->tearing_async;
    sf->cur_opaque_has_rect = cd->opaque_has_rect;
    sf->cur_opaque_complex  = cd->opaque_complex;
    sf->cur_opaque_x        = cd->opaque_x;
    sf->cur_opaque_y        = cd->opaque_y;
    sf->cur_opaque_w        = cd->opaque_w;
    sf->cur_opaque_h        = cd->opaque_h;

    if (cd->buf_set) {
        if (cd->db) {
            sf->has_cur_buf       = true;
            sf->cur_buf_has_alpha = buf_has_alpha(cd->db->format);
            sf->cur_buf_w         = cd->db->width;
            sf->cur_buf_h         = cd->db->height;
        } else if (cd->use_shm) {
            sf->has_cur_buf       = true;
            sf->cur_buf_has_alpha = cd->shm_has_alpha;
            sf->cur_buf_w         = cd->shm_w;
            sf->cur_buf_h         = cd->shm_h;
        } else {
            sf->has_cur_buf       = false;
            sf->cur_buf_has_alpha = false;
            sf->cur_buf_w         = 0;
            sf->cur_buf_h         = 0;
        }
    }

    portal_slot_t *sl = sf->slot;
    bool flushed = false;

    /* Unbound surface (e.g. Xwayland committed before S3CMD_BIND_SURFACE arrived): stage early state! */
    if (!sl) {
        if (!wl_list_empty(&cd->frame_cbs)) {
            if (wl_list_empty(&sf->committed_frame_cbs) && sf->last_cb_ms == 0ULL) {
                sf->last_cb_ms = now_ms();
            }
            wl_list_insert_list(sf->committed_frame_cbs.prev, &cd->frame_cbs);
            wl_list_init(&cd->frame_cbs);
            schedule_idle_cb_timer_mt(c);
        }
        if (cd->buf_set) {
            if (!cd->db && !cd->use_shm) {
                flushed |= surf_clear_early(c, sf);
            } else if (cd->db) {
                wl_dmabuf_buf_t *new_db = cd->db;
                cd->db = NULL;
                wl_sync_timeline_t  *old_acq    = sf->early_acq_tl;
                wl_syncobj_merger_t *old_merger = sf->early_rel_merger;
                wl_dmabuf_buf_t     *old_early  = sf->early_db;

                sf->early_db         = new_db;
                sf->early_acq_tl     = cd->acq_tl;     cd->acq_tl     = NULL;
                sf->early_acq_pt     = cd->acq_pt;
                sf->early_rel_merger = cd->rel_merger; cd->rel_merger = NULL;
                free(sf->early_shm_rgba);
                sf->early_shm_rgba   = NULL;
                sf->early_shm_w = sf->early_shm_h = 0;
                sf->early_use_shm    = false;

                if (old_acq) sync_tl_unref(old_acq);
                if (old_merger) wl_syncobj_merger_unref(old_merger);
                if (old_early) {
                    flushed |= dmabuf_unlock_mt(c, old_early);
                }
            } else if (cd->use_shm) {
                flushed |= surf_clear_early(c, sf);
                sf->early_shm_rgba      = cd->shm_rgba;
                cd->shm_rgba = NULL;
                sf->early_shm_w         = cd->shm_w;
                sf->early_shm_h         = cd->shm_h;
                sf->early_use_shm       = true;
                sf->early_shm_has_alpha = cd->shm_has_alpha;
            }
        }
        surf_commit_data_cleanup(c, cd, true);
        if (flushed && c->wl_dpy) {
            wl_display_flush_clients(c->wl_dpy);
        }
        return;
    }

    /* Bound slot: apply double-buffered buffer + explicit sync + viewport + tearing + callbacks atomically! */
    bool triggered_draw   = false;
    bool draw_pending     = false;
    bool slot_is_occluded = false;
    bool has_cbs          = !wl_list_empty(&cd->frame_cbs);
    uint64_t new_cb_seq   = 0;

    uint32_t eff_bw = sf->cur_buf_w;
    uint32_t eff_bh = sf->cur_buf_h;
    uint32_t new_sw = 0, new_sh = 0;
    float new_uvx = 0.0f, new_uvy = 0.0f, new_uvw = 1.0f, new_uvh = 1.0f;
    compute_slot_viewport(eff_bw, eff_bh, sf->cur_scale,
                          sf->cur_vp_has_src, sf->cur_vp_src_x, sf->cur_vp_src_y,
                          sf->cur_vp_src_w, sf->cur_vp_src_h,
                          sf->cur_vp_has_dst, sf->cur_vp_dst_w, sf->cur_vp_dst_h,
                          &new_sw, &new_sh, &new_uvx, &new_uvy, &new_uvw, &new_uvh);
    bool new_has_alpha = sf->cur_buf_has_alpha && !surf_opaque_covers_rect(sf, new_sw, new_sh);

    if (cd->buf_set) {
        if (!cd->db && !cd->use_shm) {
            wl_dmabuf_buf_t     *old_db     = NULL;
            tomb_prev_refs_t     prev_tomb;
            memset(&prev_tomb, 0, sizeof(prev_tomb));
            wl_sync_timeline_t  *old_acq    = NULL;
            wl_syncobj_merger_t *old_merger = NULL;
            bool started_tomb = false;
            pthread_mutex_lock(&c->lock);
            if (sl->has_content &&
                (sl->visible || (sl->shm_latched && sl->shm_lvis) || sl->last_mt_visible) &&
                !c->shutting_down) {
                slot_start_tombstone_locked(c, sl, &prev_tomb);
                started_tomb = true;
            }
            old_db     = sl->cur_db;
            old_acq    = sl->cur_acq_tl;
            old_merger = sl->cur_rel_merger;
            sl->cur_db           = NULL;
            sl->cur_acq_tl       = NULL;
            sl->cur_acq_pt       = 0;
            sl->cur_acq_consumed = false;
            sl->cur_rel_merger   = NULL;
            free(sl->shm_rgba);
            sl->shm_rgba = NULL;
            sl->shm_w = sl->shm_h = 0;
            sl->shm_dirty = false;
            sl->use_shm = false;
            sl->has_alpha = false;
            sl->buf_w = sl->buf_h = 0;
            sl->surf_w = sl->surf_h = 0;
            sl->uv_x = 0.0f; sl->uv_y = 0.0f;
            sl->uv_w = 1.0f; sl->uv_h = 1.0f;
            sl->tearing_async = sf->cur_tearing_async;
            sl->has_content = false;
            sl->buf_gen++;
            if (has_cbs) new_cb_seq = ++sl->cb_seq;
            slot_is_occluded = sl->occluded;
            if (!slot_is_occluded) {
                c->render_dirty = true;
                pthread_cond_signal(&c->cond);
            }
            draw_pending = c->render_dirty;
            pthread_mutex_unlock(&c->lock);
            flushed |= tomb_prev_refs_release_mt(c, &prev_tomb);
            if (started_tomb) arm_tombstone_timer_mt(c);
            if (old_acq) sync_tl_unref(old_acq);
            if (old_merger) wl_syncobj_merger_unref(old_merger);
            if (old_db) {
                flushed |= dmabuf_unlock_mt(c, old_db);
            }
            triggered_draw = !slot_is_occluded;
        } else if (cd->db) {
            wl_dmabuf_buf_t *new_db = cd->db;
            cd->db = NULL;
            wl_dmabuf_buf_t     *old_db     = NULL;
            wl_sync_timeline_t  *old_acq    = NULL;
            wl_syncobj_merger_t *old_merger = NULL;
            bool cancel_tomb = false;

            pthread_mutex_lock(&c->lock);
            old_db     = sl->cur_db;
            old_acq    = sl->cur_acq_tl;
            old_merger = sl->cur_rel_merger;
            if (sl->tomb_active && (sl->visible || (sl->shm_latched && sl->shm_lvis))) {
                cancel_tomb = true;
            }

            sl->cur_db           = new_db;
            sl->cur_acq_tl       = cd->acq_tl;     cd->acq_tl     = NULL;
            sl->cur_acq_pt       = cd->acq_pt;
            sl->cur_acq_consumed = false;
            sl->cur_rel_merger   = cd->rel_merger; cd->rel_merger = NULL;
            free(sl->shm_rgba);
            sl->shm_rgba         = NULL;
            sl->shm_w = sl->shm_h = 0;
            sl->shm_dirty        = false;
            sl->use_shm          = false;
            sl->has_alpha        = new_has_alpha;
            sl->buf_w            = new_db->width;
            sl->buf_h            = new_db->height;
            sl->surf_w           = new_sw;
            sl->surf_h           = new_sh;
            sl->uv_x             = new_uvx;
            sl->uv_y             = new_uvy;
            sl->uv_w             = new_uvw;
            sl->uv_h             = new_uvh;
            sl->tearing_async    = sf->cur_tearing_async;
            sl->has_content      = true;
            if (sl->visible || (sl->shm_latched && sl->shm_lvis)) {
                sl->ever_shown_content = true;
            }
            sl->buf_gen++;
            if (has_cbs) new_cb_seq = ++sl->cb_seq;
            sl->last_commit_us   = now_us();
            sl->frames_committed++;
            slot_is_occluded     = sl->occluded;
            if (!slot_is_occluded) {
                c->slot_commits_stats++;
                c->last_slot_commit_ms = now_ms();
                c->slot_dirty = true;
                c->render_dirty = true;
                pthread_cond_signal(&c->cond);
            }
            draw_pending = c->render_dirty;
            pthread_mutex_unlock(&c->lock);

            if (cancel_tomb) flushed |= slot_clear_tombstone_mt(c, sl);
            if (old_acq) sync_tl_unref(old_acq);
            if (old_merger) wl_syncobj_merger_unref(old_merger);
            if (old_db) {
                flushed |= dmabuf_unlock_mt(c, old_db);
            }
            slot_maybe_send_ready_mt(c, sl);
            triggered_draw = !slot_is_occluded;
        } else if (cd->use_shm) {
            wl_dmabuf_buf_t     *old_db     = NULL;
            wl_sync_timeline_t  *old_acq    = NULL;
            wl_syncobj_merger_t *old_merger = NULL;
            bool cancel_tomb = false;
            pthread_mutex_lock(&c->lock);
            old_db     = sl->cur_db;
            old_acq    = sl->cur_acq_tl;
            old_merger = sl->cur_rel_merger;
            if (sl->tomb_active && (sl->visible || (sl->shm_latched && sl->shm_lvis))) {
                cancel_tomb = true;
            }
            sl->cur_db           = NULL;
            sl->cur_acq_tl       = NULL;
            sl->cur_acq_pt       = 0;
            sl->cur_acq_consumed = false;
            sl->cur_rel_merger   = NULL;
            free(sl->shm_rgba);
            sl->shm_rgba   = cd->shm_rgba; cd->shm_rgba = NULL;
            sl->shm_w      = cd->shm_w;
            sl->shm_h      = cd->shm_h;
            sl->shm_dirty  = true;
            sl->use_shm    = true;
            sl->has_alpha  = new_has_alpha;
            sl->buf_w      = cd->shm_w;
            sl->buf_h      = cd->shm_h;
            sl->surf_w     = new_sw;
            sl->surf_h     = new_sh;
            sl->uv_x       = new_uvx;
            sl->uv_y       = new_uvy;
            sl->uv_w       = new_uvw;
            sl->uv_h       = new_uvh;
            sl->tearing_async = sf->cur_tearing_async;
            if (!sl->has_content) {
                fprintf(stderr, "[win98-compositor] Slot %d active via wl_shm fallback (%ux%u)\n",
                        sl->index, cd->shm_w, cd->shm_h);
            }
            sl->has_content    = true;
            if (sl->visible || (sl->shm_latched && sl->shm_lvis)) {
                sl->ever_shown_content = true;
            }
            sl->buf_gen++;
            if (has_cbs) new_cb_seq = ++sl->cb_seq;
            sl->last_commit_us = now_us();
            sl->frames_committed++;
            slot_is_occluded   = sl->occluded;
            if (!slot_is_occluded) {
                c->slot_commits_stats++;
                c->last_slot_commit_ms = now_ms();
                c->slot_dirty = true;
                c->render_dirty = true;
                pthread_cond_signal(&c->cond);
            }
            draw_pending = c->render_dirty;
            pthread_mutex_unlock(&c->lock);

            if (cancel_tomb) flushed |= slot_clear_tombstone_mt(c, sl);
            if (old_acq) sync_tl_unref(old_acq);
            if (old_merger) wl_syncobj_merger_unref(old_merger);
            if (old_db) {
                flushed |= dmabuf_unlock_mt(c, old_db);
            }
            slot_maybe_send_ready_mt(c, sl);
            triggered_draw = !slot_is_occluded;
        }
    } else {
        pthread_mutex_lock(&c->lock);
        bool vp_changed = (sl->surf_w != new_sw || sl->surf_h != new_sh ||
                           sl->uv_x != new_uvx || sl->uv_y != new_uvy ||
                           sl->uv_w != new_uvw || sl->uv_h != new_uvh);
        bool alpha_changed = (sl->has_alpha != new_has_alpha);
        if (sl->has_content) {
            sl->surf_w    = new_sw;
            sl->surf_h    = new_sh;
            sl->uv_x      = new_uvx;
            sl->uv_y      = new_uvy;
            sl->uv_w      = new_uvw;
            sl->uv_h      = new_uvh;
            sl->has_alpha = new_has_alpha;
        }
        sl->tearing_async = sf->cur_tearing_async;
        slot_is_occluded  = sl->occluded;
        if ((cd->damaged || vp_changed || alpha_changed) && sl->has_content) {
            sl->buf_gen++;
            sl->last_commit_us = now_us();
            if (!slot_is_occluded) {
                c->slot_commits_stats++;
                c->last_slot_commit_ms = now_ms();
                c->slot_dirty = true;
                c->render_dirty = true;
                pthread_cond_signal(&c->cond);
                triggered_draw = true;
            }
        }
        /* Always increment dedicated cb_seq for frame callbacks WITHOUT bumping buf_gen */
        if (has_cbs) {
            new_cb_seq = ++sl->cb_seq;
        }
        draw_pending = c->render_dirty;
        pthread_mutex_unlock(&c->lock);
    }

    update_low_latency_present_mt(c);

    if (has_cbs) {
        wl_frame_cb_t *fcb;
        wl_list_for_each(fcb, &cd->frame_cbs, link) {
            fcb->commit_seq = new_cb_seq;
        }
        wl_list_insert_list(sl->frame_cbs.prev, &cd->frame_cbs);
        wl_list_init(&cd->frame_cbs);

        if (slot_is_occluded) {
            sl->frame_cb_idle_ms = now_ms();
            schedule_idle_cb_timer_mt(c);
        } else if (triggered_draw || draw_pending) {
            /* Wait for latch-time callback firing in on_latch_done() right after glFlush()! */
            sl->frame_cb_idle_ms = 0;
        } else {
            /* Empty commit (no buffer/damage/viewport change, no draw pending): ONLY fire
             * callbacks from THIS commit (commit_seq == new_cb_seq), NEVER earlier unlatched ones! */
            uint64_t now = now_ms();
            if ((now - sl->last_cb_ms) >= 16ULL) {
                wl_frame_cb_t *cb_it, *cb_tmp;
                bool fired_any = false;
                wl_list_for_each_safe(cb_it, cb_tmp, &sl->frame_cbs, link) {
                    if (cb_it->commit_seq == new_cb_seq) {
                        struct wl_resource *cb_res = cb_it->res;
                        wl_callback_send_done(cb_res, (uint32_t)now);
                        wl_resource_destroy(cb_res);
                        fired_any = true;
                        flushed = true;
                    }
                }
                if (fired_any) {
                    sl->last_cb_ms = now;
                    if (wl_list_empty(&sl->frame_cbs)) {
                        sl->frame_cb_idle_ms = 0;
                    }
                }
            } else {
                sl->frame_cb_idle_ms = now;
                schedule_idle_cb_timer_mt(c);
            }
        }
    }

    surf_commit_data_cleanup(c, cd, true);
    if (flushed && c->wl_dpy) {
        wl_display_flush_clients(c->wl_dpy);
    }
}

static gboolean on_syncobj_acquire_ready(gint fd, GIOCondition cond, gpointer user_data);

/* Drain any materialized commits at the head of sf's FIFO queue and arm waiter on the first pending one. */
static void surf_locked_drain_ready_mt(compositor_t *c, wl_surf_state_t *sf) {
    while (sf->locked_head) {
        surf_locked_commit_t *lc = sf->locked_head;
        if (lc->cd.acq_tl != NULL && c->drm_fd >= 0) {
            int efd = -1;
            int wrc = wl_syncobj_waiter_start(c->drm_fd, lc->cd.acq_tl->handle, lc->cd.acq_pt, &efd);
            if (wrc == 0 && efd >= 0) {
                sf->locked_efd = efd;
                sf->locked_src = g_unix_fd_add(efd, G_IO_IN | G_IO_ERR | G_IO_HUP,
                                               on_syncobj_acquire_ready, sf);
                break;
            }
        }
        sf->locked_head = lc->next;
        if (!sf->locked_head) {
            sf->locked_tail = NULL;
        }
        surf_apply_commit_mt(c, sf, &lc->cd);
        free(lc);
    }
}

static gboolean on_syncobj_acquire_ready(gint fd, GIOCondition cond, gpointer user_data) {
    (void)cond;
    wl_surf_state_t *sf = (wl_surf_state_t *)user_data;
    uint64_t val = 0;
    ssize_t rd = read(fd, &val, sizeof(val));
    (void)rd;
    close(fd);
    sf->locked_efd = -1;
    sf->locked_src = 0;

    if (!sf->locked_head) {
        return G_SOURCE_REMOVE;
    }

    /* Pop & apply the head commit whose acquire point just materialized, then drain FIFO queue */
    surf_locked_commit_t *lc = sf->locked_head;
    sf->locked_head = lc->next;
    if (!sf->locked_head) {
        sf->locked_tail = NULL;
    }
    surf_apply_commit_mt(&g_comp, sf, &lc->cd);
    free(lc);

    surf_locked_drain_ready_mt(&g_comp, sf);
    if (g_comp.wl_dpy) {
        wl_display_flush_clients(g_comp.wl_dpy);
    }
    return G_SOURCE_REMOVE;
}

static void surf_commit(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    if (!sf) return;

    /* 0a. Latch double-buffered zwp_locked_pointer_v1 cursor position hint */
    if (sf->ptr_constraint && sf->ptr_constraint->pend_has_hint) {
        sf->ptr_constraint->has_hint      = true;
        sf->ptr_constraint->hint_x        = sf->ptr_constraint->pend_hint_x;
        sf->ptr_constraint->hint_y        = sf->ptr_constraint->pend_hint_y;
        sf->ptr_constraint->pend_has_hint = false;
    }

    /* 0b. Fast 0-hop native Wayland cursor surface commit (Xwayland xwayland-cursor.c contract:
     *     IMMEDIATELY release wl_shm buffer AND ALWAYS immediately fire pending frame callbacks!) */
    if (sf->role == WL_SURF_ROLE_CURSOR) {
        bool cur_flushed = false;
        portal_client_t *cli = sf->owner;
        sf->damaged = false;
        if (sf->pending_buf_set) {
            sf->pending_buf_set = false;
            struct wl_resource *cnb = sf->pending_buf_res;
            surf_set_pending_buf(sf, NULL);
            if (cnb == NULL) {
                free(sf->cursor_rgba);
                sf->cursor_rgba    = NULL;
                sf->cursor_w       = 0;
                sf->cursor_h       = 0;
                sf->cursor_stride  = 0;
                sf->cursor_is_xrgb = false;
                if (cli && cli->cursor_surf == sf) {
                    cli->cursor_hidden = true;
                    cli->cursor_x11    = None;
                }
            } else {
                struct wl_shm_buffer *cshmb = wl_shm_buffer_get(cnb);
                if (cshmb) {
                    int32_t cw      = wl_shm_buffer_get_width(cshmb);
                    int32_t ch      = wl_shm_buffer_get_height(cshmb);
                    int32_t cstride = wl_shm_buffer_get_stride(cshmb);
                    uint32_t cfmt   = wl_shm_buffer_get_format(cshmb);
                    if (cw > 0 && ch > 0 && cw <= 256 && ch <= 256 && cstride >= cw * 4 &&
                        (cfmt == WL_SHM_FORMAT_ARGB8888 || cfmt == WL_SHM_FORMAT_XRGB8888)) {
                        uint32_t *ccopy = (uint32_t *)malloc((size_t)cw * (size_t)ch * 4u);
                        if (ccopy) {
                            wl_shm_buffer_begin_access(cshmb);
                            const uint8_t *csrc = (const uint8_t *)wl_shm_buffer_get_data(cshmb);
                            for (int32_t crow = 0; crow < ch; crow++) {
                                memcpy((uint8_t *)ccopy + (size_t)crow * (size_t)cw * 4u,
                                       csrc + (size_t)crow * (size_t)cstride,
                                       (size_t)cw * 4u);
                            }
                            wl_shm_buffer_end_access(cshmb);
                            free(sf->cursor_rgba);
                            sf->cursor_rgba    = ccopy;
                            sf->cursor_w       = (int)cw;
                            sf->cursor_h       = (int)ch;
                            sf->cursor_stride  = (int)cw * 4;
                            sf->cursor_is_xrgb = (cfmt == WL_SHM_FORMAT_XRGB8888);
                            if (cli && cli->cursor_surf == sf) {
                                cli->cursor_hidden = false;
                            }
                        }
                    }
                }
                wl_buffer_send_release(cnb);
                cur_flushed = true;
            }
        }
        if (fire_frame_cbs_list(&sf->pending_frame_cbs, (uint32_t)now_ms())) {
            cur_flushed = true;
        }
        if (cli && cli->cursor_surf == sf) {
            if (cli->cursor_pend_hot_valid) {
                cli->cursor_hx             = cli->cursor_pend_hx;
                cli->cursor_hy             = cli->cursor_pend_hy;
                cli->cursor_hidden         = (sf->cursor_rgba == NULL);
                cli->cursor_pend_hot_valid = false;
                if (cli->cursor_hot_timer_src) {
                    g_source_remove(cli->cursor_hot_timer_src);
                    cli->cursor_hot_timer_src = 0;
                }
            }
            if (g_comp.wl_ptr_focus_surf && g_comp.wl_ptr_focus_surf->owner == cli) {
                apply_active_host_cursor_mt(&g_comp);
            }
        }
        if (cur_flushed && g_comp.wl_dpy) {
            wl_display_flush_clients(g_comp.wl_dpy);
        }
        return;
    }

    /* 1. Validate wp_linux_drm_syncobj_v1 commit invariants (ALL required protocol errors!) */
    bool has_non_null_buf = (sf->pending_buf_set && sf->pending_buf_res != NULL);
    if (sf->sync_res != NULL || sf->pend_has_acq || sf->pend_has_rel) {
        struct wl_resource *err_res = sf->sync_res ? sf->sync_res : res;
        if ((sf->pend_has_acq || sf->pend_has_rel) && !has_non_null_buf) {
            wl_resource_post_error(err_res, WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_BUFFER,
                                   "Explicit sync point set without attaching a non-NULL buffer");
            if (sf->pend_acq_tl) { sync_tl_unref(sf->pend_acq_tl); sf->pend_acq_tl = NULL; }
            if (sf->pend_rel_tl) { sync_tl_unref(sf->pend_rel_tl); sf->pend_rel_tl = NULL; }
            sf->pend_has_acq = false;
            sf->pend_has_rel = false;
            return;
        }
        if (has_non_null_buf && sf->sync_res != NULL && !is_dmabuf_buffer(sf->pending_buf_res)) {
            wl_resource_post_error(err_res, WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_UNSUPPORTED_BUFFER,
                                   "Attached buffer type does not support explicit sync");
            return;
        }
        if (has_non_null_buf && sf->sync_res != NULL && !sf->pend_has_acq) {
            wl_resource_post_error(err_res, WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_ACQUIRE_POINT,
                                   "Buffer attached without an explicit sync acquire point");
            return;
        }
        if (has_non_null_buf && sf->sync_res != NULL && !sf->pend_has_rel) {
            wl_resource_post_error(err_res, WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_RELEASE_POINT,
                                   "Buffer attached without an explicit sync release point");
            return;
        }
        if (sf->pend_has_acq && sf->pend_has_rel &&
            sf->pend_acq_tl == sf->pend_rel_tl &&
            sf->pend_acq_pt >= sf->pend_rel_pt) {
            wl_resource_post_error(err_res, WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_CONFLICTING_POINTS,
                                   "Acquire point >= release point on identical syncobj timeline");
            return;
        }
    }

    /* 2. Validate wp_viewporter commit-time invariants (BAD_SIZE & OUT_OF_BUFFER) */
    if (sf->viewport_res != NULL && sf->pend_vp_has_src) {
        if (!sf->pend_vp_has_dst &&
            (floor(sf->pend_vp_src_w) != sf->pend_vp_src_w ||
             floor(sf->pend_vp_src_h) != sf->pend_vp_src_h)) {
            wl_resource_post_error(sf->viewport_res, WP_VIEWPORT_ERROR_BAD_SIZE,
                                   "wp_viewport source size must be integer when destination is unset");
            return;
        }
        uint32_t chk_bw = 0, chk_bh = 0;
        if (sf->pending_buf_set) {
            if (sf->pending_buf_res != NULL) {
                if (is_dmabuf_buffer(sf->pending_buf_res)) {
                    wl_dmabuf_buf_t *tdb = (wl_dmabuf_buf_t *)wl_resource_get_user_data(sf->pending_buf_res);
                    if (tdb) { chk_bw = tdb->width; chk_bh = tdb->height; }
                } else {
                    struct wl_shm_buffer *tsh = wl_shm_buffer_get(sf->pending_buf_res);
                    if (tsh) {
                        int32_t tw = wl_shm_buffer_get_width(tsh);
                        int32_t th = wl_shm_buffer_get_height(tsh);
                        if (tw > 0 && th > 0) { chk_bw = (uint32_t)tw; chk_bh = (uint32_t)th; }
                    }
                }
            }
        } else {
            bool found_qbuf = false;
            for (surf_locked_commit_t *ql = sf->locked_head; ql; ql = ql->next) {
                if (ql->cd.buf_set) {
                    found_qbuf = true;
                    if (ql->cd.db) {
                        chk_bw = ql->cd.db->width;
                        chk_bh = ql->cd.db->height;
                    } else if (ql->cd.use_shm) {
                        chk_bw = ql->cd.shm_w;
                        chk_bh = ql->cd.shm_h;
                    } else {
                        chk_bw = 0;
                        chk_bh = 0;
                    }
                }
            }
            if (!found_qbuf && sf->has_cur_buf) {
                chk_bw = sf->cur_buf_w;
                chk_bh = sf->cur_buf_h;
            }
        }
        if (chk_bw > 0u && chk_bh > 0u) {
            if (sf->pend_transform == WL_OUTPUT_TRANSFORM_90 ||
                sf->pend_transform == WL_OUTPUT_TRANSFORM_270 ||
                sf->pend_transform == WL_OUTPUT_TRANSFORM_FLIPPED_90 ||
                sf->pend_transform == WL_OUTPUT_TRANSFORM_FLIPPED_270) {
                uint32_t tmp_d = chk_bw;
                chk_bw = chk_bh;
                chk_bh = tmp_d;
            }
            int32_t sc = (sf->pend_scale > 0) ? sf->pend_scale : 1;
            double eff_w = (double)chk_bw / (double)sc;
            double eff_h = (double)chk_bh / (double)sc;
            if (sf->pend_vp_src_x + sf->pend_vp_src_w > eff_w + 1e-6 ||
                sf->pend_vp_src_y + sf->pend_vp_src_h > eff_h + 1e-6) {
                wl_resource_post_error(sf->viewport_res, WP_VIEWPORT_ERROR_OUT_OF_BUFFER,
                                       "wp_viewport source rect extends outside buffer bounds");
                return;
            }
        }
    }

    /* 3. Validate double-buffered xwayland_surface_v1 serial */
    bool commit_has_serial = false;
    uint64_t commit_serial = 0;
    if (sf->has_pending_xw_serial) {
        if (sf->xw_associated) {
            if (sf->xwsurf_res) {
                wl_resource_post_error(sf->xwsurf_res, XWAYLAND_SURFACE_V1_ERROR_ALREADY_ASSOCIATED,
                                       "xwayland_surface_v1 serial already committed");
            }
            sf->has_pending_xw_serial = false;
            return;
        }
        commit_has_serial = true;
        commit_serial = sf->pending_xw_serial;
        sf->has_pending_xw_serial = false;
    }

    /* 4. Emit wl_surface.enter on first commit to all bound wl_outputs of sf->owner */
    if (!sf->has_entered_outputs && sf->owner && sf->surface_res) {
        sf->has_entered_outputs = true;
        wl_client_output_t *co;
        wl_list_for_each(co, &sf->owner->outputs, link) {
            if (co->res) {
                wl_surface_send_enter(sf->surface_res, co->res);
            }
        }
    }

    /* 5. If FIFO async-acquire queue is non-empty and this commit does NOT attach a new buffer,
     *    merge non-buffer state onto locked_tail->cd while preserving head's acquire wait! */
    if (sf->locked_head != NULL && !sf->pending_buf_set) {
        surf_commit_data_t *tcd = &sf->locked_tail->cd;
        wl_list_insert_list(tcd->frame_cbs.prev, &sf->pending_frame_cbs);
        wl_list_init(&sf->pending_frame_cbs);
        tcd->damaged      |= sf->damaged;
        sf->damaged        = false;
        tcd->scale         = (sf->pend_scale > 0) ? sf->pend_scale : 1;
        tcd->transform     = sf->pend_transform;
        tcd->vp_has_src    = sf->pend_vp_has_src;
        tcd->vp_src_x      = sf->pend_vp_src_x;
        tcd->vp_src_y      = sf->pend_vp_src_y;
        tcd->vp_src_w      = sf->pend_vp_src_w;
        tcd->vp_src_h      = sf->pend_vp_src_h;
        tcd->vp_has_dst    = sf->pend_vp_has_dst;
        tcd->vp_dst_w      = sf->pend_vp_dst_w;
        tcd->vp_dst_h      = sf->pend_vp_dst_h;
        tcd->tearing_async   = sf->pend_tearing_async;
        tcd->opaque_has_rect = sf->pend_opaque_has_rect;
        tcd->opaque_complex  = sf->pend_opaque_complex;
        tcd->opaque_x        = sf->pend_opaque_x;
        tcd->opaque_y        = sf->pend_opaque_y;
        tcd->opaque_w        = sf->pend_opaque_w;
        tcd->opaque_h        = sf->pend_opaque_h;
        if (commit_has_serial && !tcd->has_xw_serial) {
            tcd->has_xw_serial = true;
            tcd->xw_serial     = commit_serial;
        }
        return;
    }

    /* Extract & snapshot all double-buffered pending state into surf_commit_data_t */
    surf_commit_data_t cd;
    memset(&cd, 0, sizeof(cd));
    wl_list_init(&cd.frame_cbs);
    wl_list_insert_list(&cd.frame_cbs, &sf->pending_frame_cbs);
    wl_list_init(&sf->pending_frame_cbs);

    cd.damaged       = sf->damaged;
    sf->damaged      = false;
    cd.has_xw_serial = commit_has_serial;
    cd.xw_serial     = commit_serial;
    cd.scale         = (sf->pend_scale > 0) ? sf->pend_scale : 1;
    cd.transform     = sf->pend_transform;
    cd.vp_has_src    = sf->pend_vp_has_src;
    cd.vp_src_x      = sf->pend_vp_src_x;
    cd.vp_src_y      = sf->pend_vp_src_y;
    cd.vp_src_w      = sf->pend_vp_src_w;
    cd.vp_src_h      = sf->pend_vp_src_h;
    cd.vp_has_dst    = sf->pend_vp_has_dst;
    cd.vp_dst_w      = sf->pend_vp_dst_w;
    cd.vp_dst_h      = sf->pend_vp_dst_h;
    cd.tearing_async   = sf->pend_tearing_async;
    cd.opaque_has_rect = sf->pend_opaque_has_rect;
    cd.opaque_complex  = sf->pend_opaque_complex;
    cd.opaque_x        = sf->pend_opaque_x;
    cd.opaque_y        = sf->pend_opaque_y;
    cd.opaque_w        = sf->pend_opaque_w;
    cd.opaque_h        = sf->pend_opaque_h;

    wl_sync_timeline_t *acq_tl = sf->pend_acq_tl;
    uint64_t            acq_pt = sf->pend_acq_pt;
    wl_sync_timeline_t *rel_tl = sf->pend_rel_tl;
    uint64_t            rel_pt = sf->pend_rel_pt;
    sf->pend_acq_tl  = NULL; sf->pend_acq_pt = 0; sf->pend_has_acq = false;
    sf->pend_rel_tl  = NULL; sf->pend_rel_pt = 0; sf->pend_has_rel = false;

    if (sf->pending_buf_set) {
        cd.buf_set = true;
        sf->pending_buf_set = false;
        struct wl_resource *nb = sf->pending_buf_res;
        surf_set_pending_buf(sf, NULL);

        if (nb == NULL) {
            if (sf->cursor_rgba) {
                free(sf->cursor_rgba);
                sf->cursor_rgba    = NULL;
                sf->cursor_w       = 0;
                sf->cursor_h       = 0;
                sf->cursor_stride  = 0;
                sf->cursor_is_xrgb = false;
            }
        } else if (nb != NULL) {
            if (is_dmabuf_buffer(nb)) {
                wl_dmabuf_buf_t *db = (wl_dmabuf_buf_t *)wl_resource_get_user_data(nb);
                if (db) {
                    dmabuf_lock_mt(&g_comp, db);
                    cd.db = db;
                    cd.acq_tl = acq_tl;
                    cd.acq_pt = acq_pt;
                    acq_tl = NULL;
                    if (rel_tl) {
                        cd.rel_merger = wl_syncobj_merger_create(g_comp.drm_fd,
                                                                 rel_tl->handle, rel_pt,
                                                                 sync_tl_unref_cb, rel_tl);
                        if (!cd.rel_merger) {
                            if (g_comp.drm_fd >= 0) {
                                uint64_t spt = rel_pt;
                                drmSyncobjTimelineSignal(g_comp.drm_fd, &rel_tl->handle, &spt, 1);
                            }
                            sync_tl_unref(rel_tl);
                        }
                        rel_tl = NULL;
                    }
                }
            } else {
                struct wl_shm_buffer *shmb = wl_shm_buffer_get(nb);
                if (shmb) {
                    int32_t w = wl_shm_buffer_get_width(shmb);
                    int32_t h = wl_shm_buffer_get_height(shmb);
                    int32_t stride = wl_shm_buffer_get_stride(shmb);
                    uint32_t fmt = wl_shm_buffer_get_format(shmb);
                    if (w > 0 && h > 0 && stride >= w * 4 &&
                        (fmt == WL_SHM_FORMAT_XRGB8888 || fmt == WL_SHM_FORMAT_ARGB8888)) {
                        wl_shm_buffer_begin_access(shmb);
                        const uint8_t *src = (const uint8_t *)wl_shm_buffer_get_data(shmb);
                        if (sf->role == WL_SURF_ROLE_NONE && !sf->slot && w <= 256 && h <= 256) {
                            uint32_t *ccopy = (uint32_t *)malloc((size_t)w * (size_t)h * 4u);
                            if (ccopy) {
                                for (int32_t row = 0; row < h; row++) {
                                    memcpy((uint8_t *)ccopy + (size_t)row * (size_t)w * 4u,
                                           src + (size_t)row * (size_t)stride,
                                           (size_t)w * 4u);
                                }
                                free(sf->cursor_rgba);
                                sf->cursor_rgba    = ccopy;
                                sf->cursor_w       = (int)w;
                                sf->cursor_h       = (int)h;
                                sf->cursor_stride  = (int)w * 4;
                                sf->cursor_is_xrgb = (fmt == WL_SHM_FORMAT_XRGB8888);
                            }
                        }
                        uint8_t *tmp = (uint8_t *)malloc((size_t)w * (size_t)h * 4u);
                        if (tmp) {
                            bool is_xrgb = (fmt == WL_SHM_FORMAT_XRGB8888);
                            for (int32_t row = 0; row < h; row++) {
                                const uint8_t *sr = src + (size_t)row * (size_t)stride;
                                uint8_t *dr = tmp + (size_t)row * (size_t)w * 4u;
                                for (int32_t col = 0; col < w; col++) {
                                    dr[col * 4 + 0] = sr[col * 4 + 2];
                                    dr[col * 4 + 1] = sr[col * 4 + 1];
                                    dr[col * 4 + 2] = sr[col * 4 + 0];
                                    dr[col * 4 + 3] = is_xrgb ? 255u : sr[col * 4 + 3];
                                }
                            }
                            cd.shm_rgba      = tmp;
                            cd.shm_w         = (uint32_t)w;
                            cd.shm_h         = (uint32_t)h;
                            cd.use_shm       = true;
                            cd.shm_has_alpha = !is_xrgb;
                        }
                        wl_shm_buffer_end_access(shmb);
                    }
                    /* Synchronous CPU copy complete -> release wl_shm buffer immediately! */
                    wl_buffer_send_release(nb);
                }
            }
        }
    }

    /* Safety cleanup if any sync timeline wasn't consumed */
    if (acq_tl) sync_tl_unref(acq_tl);
    if (rel_tl) {
        if (g_comp.drm_fd >= 0) {
            uint64_t spt = rel_pt;
            drmSyncobjTimelineSignal(g_comp.drm_fd, &rel_tl->handle, &spt, 1);
        }
        sync_tl_unref(rel_tl);
    }

    /* 6. Strict FIFO Async Main-Thread Acquire Materialization Queue:
     *    NEVER cancel/signal an earlier commit's rel_pt before its acq_pt materializes! */
    if (sf->locked_head != NULL) {
        surf_locked_commit_t *lc = (surf_locked_commit_t *)calloc(1, sizeof(*lc));
        if (!lc) {
            surf_commit_data_cleanup(&g_comp, &cd, true);
            wl_resource_post_no_memory(res);
            return;
        }
        lc->cd = cd;
        wl_list_init(&lc->cd.frame_cbs);
        wl_list_insert_list(&lc->cd.frame_cbs, &cd.frame_cbs);
        wl_list_init(&cd.frame_cbs);
        sf->locked_tail->next = lc;
        sf->locked_tail       = lc;
        return;
    }

    if (cd.acq_tl != NULL && g_comp.drm_fd >= 0) {
        int efd = -1;
        int wrc = wl_syncobj_waiter_start(g_comp.drm_fd, cd.acq_tl->handle, cd.acq_pt, &efd);
        if (wrc == 0 && efd >= 0) {
            surf_locked_commit_t *lc = (surf_locked_commit_t *)calloc(1, sizeof(*lc));
            if (!lc) {
                close(efd);
                surf_commit_data_cleanup(&g_comp, &cd, true);
                wl_resource_post_no_memory(res);
                return;
            }
            lc->cd = cd;
            wl_list_init(&lc->cd.frame_cbs);
            wl_list_insert_list(&lc->cd.frame_cbs, &cd.frame_cbs);
            wl_list_init(&cd.frame_cbs);
            sf->locked_head = lc;
            sf->locked_tail = lc;
            sf->locked_efd  = efd;
            sf->locked_src  = g_unix_fd_add(efd, G_IO_IN | G_IO_ERR | G_IO_HUP,
                                            on_syncobj_acquire_ready, sf);
            return;
        }
        /* wrc == 1: already materialized (fast path -> apply immediately!).
         * wrc < 0: unexpected error -> apply immediately so client never stalls. */
    }

    surf_apply_commit_mt(&g_comp, sf, &cd);
}

static void surf_set_buffer_transform(struct wl_client *client, struct wl_resource *r, int32_t t) {
    (void)client;
    if (t < WL_OUTPUT_TRANSFORM_NORMAL || t > WL_OUTPUT_TRANSFORM_FLIPPED_270) {
        wl_resource_post_error(r, WL_SURFACE_ERROR_INVALID_TRANSFORM,
                               "Invalid buffer transform %d", t);
        return;
    }
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(r);
    if (sf) sf->pend_transform = t;
}

static void surf_set_buffer_scale(struct wl_client *client, struct wl_resource *r, int32_t s) {
    (void)client;
    if (s <= 0) {
        wl_resource_post_error(r, WL_SURFACE_ERROR_INVALID_SCALE,
                               "Invalid buffer scale %d (must be > 0)", s);
        return;
    }
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(r);
    if (sf) sf->pend_scale = s;
}

static void surf_offset(struct wl_client *client, struct wl_resource *r, int32_t x, int32_t y) {
    (void)client; (void)r; (void)x; (void)y;
}

static const struct wl_surface_interface k_surf_iface = {
    .destroy              = surf_destroy,
    .attach               = surf_attach,
    .damage               = surf_damage,
    .frame                = surf_frame,
    .set_opaque_region    = surf_set_opaque_region,
    .set_input_region     = surf_set_input_region,
    .commit               = surf_commit,
    .set_buffer_transform = surf_set_buffer_transform,
    .set_buffer_scale     = surf_set_buffer_scale,
    .damage_buffer        = surf_damage_buffer,
    .offset               = surf_offset,
};

static void region_res_destroy(struct wl_resource *r) {
    wl_region_state_t *rs = (wl_region_state_t *)wl_resource_get_user_data(r);
    free(rs);
    wl_resource_set_user_data(r, NULL);
}

static void region_destroy(struct wl_client *client, struct wl_resource *r) {
    (void)client;
    wl_resource_destroy(r);
}

static void region_add(struct wl_client *client, struct wl_resource *r,
                       int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)client;
    if (w <= 0 || h <= 0) return;
    wl_region_state_t *rs = (wl_region_state_t *)wl_resource_get_user_data(r);
    if (!rs) return;
    if (!rs->has_rect) {
        rs->x        = x;
        rs->y        = y;
        rs->w        = w;
        rs->h        = h;
        rs->has_rect = true;
        rs->complex  = false;
        return;
    }
    int64_t ax0 = (int64_t)rs->x;
    int64_t ay0 = (int64_t)rs->y;
    int64_t ax1 = ax0 + (int64_t)rs->w;
    int64_t ay1 = ay0 + (int64_t)rs->h;
    int64_t bx0 = (int64_t)x;
    int64_t by0 = (int64_t)y;
    int64_t bx1 = bx0 + (int64_t)w;
    int64_t by1 = by0 + (int64_t)h;

    if (bx0 <= ax0 && by0 <= ay0 && bx1 >= ax1 && by1 >= ay1) {
        rs->x       = x;
        rs->y       = y;
        rs->w       = w;
        rs->h       = h;
        rs->complex = false;
        return;
    }
    if (ax0 <= bx0 && ay0 <= by0 && ax1 >= bx1 && ay1 >= by1) {
        return;
    }
    bool exact_rect = false;
    if (!rs->complex) {
        if ((ax0 == bx0 && ax1 == bx1 && by0 <= ay1 && by1 >= ay0) ||
            (ay0 == by0 && ay1 == by1 && bx0 <= ax1 && bx1 >= ax0)) {
            exact_rect = true;
        }
    }
    int64_t ux0 = (ax0 < bx0) ? ax0 : bx0;
    int64_t uy0 = (ay0 < by0) ? ay0 : by0;
    int64_t ux1 = (ax1 > bx1) ? ax1 : bx1;
    int64_t uy1 = (ay1 > by1) ? ay1 : by1;
    int64_t uw  = ux1 - ux0;
    int64_t uh  = uy1 - uy0;
    if (uw > INT32_MAX) uw = INT32_MAX;
    if (uh > INT32_MAX) uh = INT32_MAX;
    rs->x = (int32_t)ux0;
    rs->y = (int32_t)uy0;
    rs->w = (int32_t)uw;
    rs->h = (int32_t)uh;
    if (!exact_rect) {
        rs->complex = true;
    }
}

static void region_sub(struct wl_client *client, struct wl_resource *r,
                       int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)client;
    if (w <= 0 || h <= 0) return;
    wl_region_state_t *rs = (wl_region_state_t *)wl_resource_get_user_data(r);
    if (!rs || !rs->has_rect) return;
    int64_t ax0 = (int64_t)rs->x;
    int64_t ay0 = (int64_t)rs->y;
    int64_t ax1 = ax0 + (int64_t)rs->w;
    int64_t ay1 = ay0 + (int64_t)rs->h;
    int64_t sx0 = (int64_t)x;
    int64_t sy0 = (int64_t)y;
    int64_t sx1 = sx0 + (int64_t)w;
    int64_t sy1 = sy0 + (int64_t)h;
    if (sx1 <= ax0 || sx0 >= ax1 || sy1 <= ay0 || sy0 >= ay1) {
        return;
    }
    if (sx0 <= ax0 && sy0 <= ay0 && sx1 >= ax1 && sy1 >= ay1) {
        rs->has_rect = false;
        rs->complex  = false;
        rs->x = rs->y = rs->w = rs->h = 0;
        return;
    }
    rs->complex = true;
}

static const struct wl_region_interface k_region_iface = {
    .destroy = region_destroy, .add = region_add, .subtract = region_sub,
};

static void comp_create_surface(struct wl_client *client, struct wl_resource *res, uint32_t id) {
    portal_client_t *cli = find_client_by_wl(&g_comp, client);
    wl_surf_state_t *sf = (wl_surf_state_t *)calloc(1, sizeof(*sf));
    if (!sf) {
        wl_resource_post_no_memory(res);
        return;
    }
    struct wl_resource *sres = wl_resource_create(client, &wl_surface_interface,
                                                  wl_resource_get_version(res), id);
    if (!sres) {
        free(sf);
        wl_resource_post_no_memory(res);
        return;
    }
    sf->owner             = cli;
    sf->surface_res       = sres;
    sf->obj_id            = wl_resource_get_id(sres);
    sf->pend_scale        = 1;
    sf->cur_scale         = 1;
    sf->pend_transform = WL_OUTPUT_TRANSFORM_NORMAL;
    sf->cur_transform  = WL_OUTPUT_TRANSFORM_NORMAL;
    sf->locked_efd     = -1;
    wl_list_init(&sf->pending_frame_cbs);
    wl_list_init(&sf->committed_frame_cbs);
    wl_list_init(&sf->pending_buf_destroy.link);
    sf->pending_buf_destroy.notify = pending_buf_handle_destroy;
    if (cli) {
        sf->next = cli->surfaces;
        cli->surfaces = sf;
    }
    wl_resource_set_implementation(sres, &k_surf_iface, sf, surf_resource_destroy);
    try_match_waiting_slots(&g_comp, sf);
}

/* --- xwayland_shell_v1 / xwayland_surface_v1 (Strictly double-buffered role & serial!) --- */
static void xwsurf_set_serial(struct wl_client *client, struct wl_resource *res,
                              uint32_t serial_lo, uint32_t serial_hi) {
    (void)client;
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    if (!sf) return;
    uint64_t ser = ((uint64_t)serial_hi << 32) | (uint64_t)serial_lo;
    if (ser == 0ULL) {
        wl_resource_post_error(res, XWAYLAND_SURFACE_V1_ERROR_INVALID_SERIAL,
                               "xwayland_surface_v1 serial must be non-zero");
        return;
    }
    if (sf->xw_associated || sf->xw_serial != 0ULL) {
        wl_resource_post_error(res, XWAYLAND_SURFACE_V1_ERROR_ALREADY_ASSOCIATED,
                               "xwayland_surface_v1 is already associated with an X11 window");
        return;
    }
    /* Double-buffered: applied strictly on wl_surface.commit! */
    sf->pending_xw_serial     = ser;
    sf->has_pending_xw_serial = true;
}

static void xwsurf_destroy(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_resource_destroy(res);
}

static void xwsurf_resource_destroy(struct wl_resource *res) {
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    if (!sf) return;
    if (sf->xwsurf_res == res) sf->xwsurf_res = NULL;
    if (sf->role_res == res)   sf->role_res   = NULL;
}

static const struct xwayland_surface_v1_interface k_xwsurf_iface = {
    .set_serial = xwsurf_set_serial,
    .destroy    = xwsurf_destroy,
};

static void xwshell_destroy(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_resource_destroy(res);
}

static void xwshell_get_surface(struct wl_client *client, struct wl_resource *res,
                                uint32_t id, struct wl_resource *surface) {
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(surface);
    if (!sf) return;
    if ((sf->role != WL_SURF_ROLE_NONE && sf->role != WL_SURF_ROLE_XWAYLAND) || sf->role_res != NULL) {
        wl_resource_post_error(res, XWAYLAND_SHELL_V1_ERROR_ROLE,
                               "wl_surface already has an assigned role");
        return;
    }
    struct wl_resource *xres = wl_resource_create(client, &xwayland_surface_v1_interface,
                                                  wl_resource_get_version(res), id);
    if (!xres) {
        wl_resource_post_no_memory(res);
        return;
    }
    sf->role       = WL_SURF_ROLE_XWAYLAND;
    sf->xwsurf_res = xres;
    sf->role_res   = xres;
    if (sf->cursor_rgba) {
        free(sf->cursor_rgba);
        sf->cursor_rgba = NULL;
        sf->cursor_w = sf->cursor_h = sf->cursor_stride = 0;
    }
    wl_resource_set_implementation(xres, &k_xwsurf_iface, sf, xwsurf_resource_destroy);
}

static const struct xwayland_shell_v1_interface k_xwshell_iface = {
    .destroy              = xwshell_destroy,
    .get_xwayland_surface = xwshell_get_surface,
};

static void bind_xwshell(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    uint32_t v = version < 1 ? version : 1;
    struct wl_resource *res = wl_resource_create(client, &xwayland_shell_v1_interface, (int)v, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_xwshell_iface, NULL, NULL);
}

/* --- wp_linux_drm_syncobj_manager_v1 (Production async explicit sync for AMD/Intel/NV555+) --- */
static void sync_tl_destroy_req(struct wl_client *client, struct wl_resource *r) { (void)client; wl_resource_destroy(r); }
static const struct wp_linux_drm_syncobj_timeline_v1_interface k_sync_tl_iface = {
    .destroy = sync_tl_destroy_req,
};
static void sync_tl_res_destroy(struct wl_resource *res) {
    wl_sync_timeline_t *tl = (wl_sync_timeline_t *)wl_resource_get_user_data(res);
    if (!tl) return;
    sync_tl_unref(tl);
}

static void sync_surf_destroy_req(struct wl_client *client, struct wl_resource *r) { (void)client; wl_resource_destroy(r); }
static void sync_surf_res_destroy(struct wl_resource *res) {
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    if (sf && sf->sync_res == res) {
        sf->sync_res = NULL;
        if (sf->pend_acq_tl) { sync_tl_unref(sf->pend_acq_tl); sf->pend_acq_tl = NULL; }
        if (sf->pend_rel_tl) { sync_tl_unref(sf->pend_rel_tl); sf->pend_rel_tl = NULL; }
        sf->pend_acq_pt  = 0;
        sf->pend_rel_pt  = 0;
        sf->pend_has_acq = false;
        sf->pend_has_rel = false;
    }
}

static void sync_surf_set_acq(struct wl_client *client, struct wl_resource *res,
                              struct wl_resource *tl_res, uint32_t pt_hi, uint32_t pt_lo) {
    (void)client;
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    if (!sf) {
        wl_resource_post_error(res, WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_SURFACE,
                               "set_acquire_point called after wl_surface was destroyed");
        return;
    }
    wl_sync_timeline_t *tl = tl_res ? (wl_sync_timeline_t *)wl_resource_get_user_data(tl_res) : NULL;
    if (!tl) return;
    if (sf->pend_acq_tl) sync_tl_unref(sf->pend_acq_tl);
    sf->pend_acq_tl  = sync_tl_ref(tl);
    sf->pend_acq_pt  = ((uint64_t)pt_hi << 32) | (uint64_t)pt_lo;
    sf->pend_has_acq = true;
}

static void sync_surf_set_rel(struct wl_client *client, struct wl_resource *res,
                              struct wl_resource *tl_res, uint32_t pt_hi, uint32_t pt_lo) {
    (void)client;
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    if (!sf) {
        wl_resource_post_error(res, WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_SURFACE,
                               "set_release_point called after wl_surface was destroyed");
        return;
    }
    wl_sync_timeline_t *tl = tl_res ? (wl_sync_timeline_t *)wl_resource_get_user_data(tl_res) : NULL;
    if (!tl) return;
    if (sf->pend_rel_tl) sync_tl_unref(sf->pend_rel_tl);
    sf->pend_rel_tl  = sync_tl_ref(tl);
    sf->pend_rel_pt  = ((uint64_t)pt_hi << 32) | (uint64_t)pt_lo;
    sf->pend_has_rel = true;
}

static const struct wp_linux_drm_syncobj_surface_v1_interface k_sync_surf_iface = {
    .destroy           = sync_surf_destroy_req,
    .set_acquire_point = sync_surf_set_acq,
    .set_release_point = sync_surf_set_rel,
};

static void sync_mgr_destroy(struct wl_client *client, struct wl_resource *r) { (void)client; wl_resource_destroy(r); }
static void sync_mgr_get_surf(struct wl_client *client, struct wl_resource *res,
                              uint32_t id, struct wl_resource *surface) {
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(surface);
    if (!sf) return;
    if (sf->sync_res != NULL) {
        wl_resource_post_error(res, WP_LINUX_DRM_SYNCOBJ_MANAGER_V1_ERROR_SURFACE_EXISTS,
                               "wp_linux_drm_syncobj_surface_v1 already exists for wl_surface");
        return;
    }
    struct wl_resource *sres = wl_resource_create(client, &wp_linux_drm_syncobj_surface_v1_interface,
                                                  wl_resource_get_version(res), id);
    if (!sres) {
        wl_resource_post_no_memory(res);
        return;
    }
    sf->sync_res = sres;
    wl_resource_set_implementation(sres, &k_sync_surf_iface, sf, sync_surf_res_destroy);
}

static void sync_mgr_import_tl(struct wl_client *client, struct wl_resource *res, uint32_t id, int32_t fd) {
    uint32_t handle = 0;
    if (g_comp.drm_fd < 0 || drmSyncobjFDToHandle(g_comp.drm_fd, fd, &handle) != 0) {
        close(fd);
        wl_resource_post_error(res, WP_LINUX_DRM_SYNCOBJ_MANAGER_V1_ERROR_INVALID_TIMELINE,
                               "Failed to import DRM syncobj timeline");
        return;
    }
    close(fd);
    wl_sync_timeline_t *tl = (wl_sync_timeline_t *)calloc(1, sizeof(*tl));
    if (!tl) {
        drmSyncobjDestroy(g_comp.drm_fd, handle);
        wl_client_post_no_memory(client);
        return;
    }
    tl->handle = handle;
    tl->refcnt = 1;
    struct wl_resource *tres = wl_resource_create(client, &wp_linux_drm_syncobj_timeline_v1_interface,
                                                  wl_resource_get_version(res), id);
    if (!tres) {
        sync_tl_unref(tl);
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(tres, &k_sync_tl_iface, tl, sync_tl_res_destroy);
}

static const struct wp_linux_drm_syncobj_manager_v1_interface k_sync_mgr_iface = {
    .destroy         = sync_mgr_destroy,
    .get_surface     = sync_mgr_get_surf,
    .import_timeline = sync_mgr_import_tl,
};

static void bind_syncobj_mgr(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    uint32_t v = version < 1 ? version : 1;
    struct wl_resource *res = wl_resource_create(client, &wp_linux_drm_syncobj_manager_v1_interface, (int)v, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_sync_mgr_iface, NULL, NULL);
}

/* --- wp_viewporter / wp_viewport (Enables Xwayland XRandR fake-mode emulation & crop/scale!) --- */
static void viewport_destroy_req(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_resource_destroy(res);
}

static void viewport_res_destroy(struct wl_resource *res) {
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    if (sf && sf->viewport_res == res) {
        sf->viewport_res    = NULL;
        sf->pend_vp_has_src = false;
        sf->pend_vp_has_dst = false;
    }
}

static void viewport_set_source(struct wl_client *client, struct wl_resource *res,
                                wl_fixed_t x_fix, wl_fixed_t y_fix,
                                wl_fixed_t w_fix, wl_fixed_t h_fix) {
    (void)client;
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    if (!sf) {
        wl_resource_post_error(res, WP_VIEWPORT_ERROR_NO_SURFACE,
                               "wp_viewport.set_source sent after wl_surface was destroyed");
        return;
    }
    double sx = wl_fixed_to_double(x_fix);
    double sy = wl_fixed_to_double(y_fix);
    double sw = wl_fixed_to_double(w_fix);
    double sh = wl_fixed_to_double(h_fix);
    if (sx == -1.0 && sy == -1.0 && sw == -1.0 && sh == -1.0) {
        sf->pend_vp_has_src = false;
    } else if (sx < 0.0 || sy < 0.0 || sw <= 0.0 || sh <= 0.0) {
        wl_resource_post_error(res, WP_VIEWPORT_ERROR_BAD_VALUE,
                               "wp_viewport.set_source invalid values");
        return;
    } else {
        sf->pend_vp_has_src = true;
        sf->pend_vp_src_x   = sx;
        sf->pend_vp_src_y   = sy;
        sf->pend_vp_src_w   = sw;
        sf->pend_vp_src_h   = sh;
    }
}

static void viewport_set_destination(struct wl_client *client, struct wl_resource *res,
                                     int32_t width, int32_t height) {
    (void)client;
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    if (!sf) {
        wl_resource_post_error(res, WP_VIEWPORT_ERROR_NO_SURFACE,
                               "wp_viewport.set_destination sent after wl_surface was destroyed");
        return;
    }
    if (width == -1 && height == -1) {
        sf->pend_vp_has_dst = false;
    } else if (width <= 0 || height <= 0) {
        wl_resource_post_error(res, WP_VIEWPORT_ERROR_BAD_VALUE,
                               "wp_viewport.set_destination invalid values %dx%d", width, height);
        return;
    } else {
        sf->pend_vp_has_dst = true;
        sf->pend_vp_dst_w   = width;
        sf->pend_vp_dst_h   = height;
    }
}

static const struct wp_viewport_interface k_viewport_iface = {
    .destroy         = viewport_destroy_req,
    .set_source      = viewport_set_source,
    .set_destination = viewport_set_destination,
};

static void viewporter_destroy(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_resource_destroy(res);
}

static void viewporter_get_viewport(struct wl_client *client, struct wl_resource *res,
                                    uint32_t id, struct wl_resource *surface) {
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(surface);
    if (!sf) return;
    if (sf->viewport_res != NULL) {
        wl_resource_post_error(res, WP_VIEWPORTER_ERROR_VIEWPORT_EXISTS,
                               "wp_viewport already exists for this wl_surface");
        return;
    }
    struct wl_resource *vres = wl_resource_create(client, &wp_viewport_interface,
                                                  wl_resource_get_version(res), id);
    if (!vres) {
        wl_resource_post_no_memory(res);
        return;
    }
    sf->viewport_res = vres;
    wl_resource_set_implementation(vres, &k_viewport_iface, sf, viewport_res_destroy);
}

static const struct wp_viewporter_interface k_viewporter_iface = {
    .destroy      = viewporter_destroy,
    .get_viewport = viewporter_get_viewport,
};

static void bind_viewporter(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    uint32_t v = version < 1 ? version : 1;
    struct wl_resource *res = wl_resource_create(client, &wp_viewporter_interface, (int)v, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_viewporter_iface, NULL, NULL);
}

/* --- wp_tearing_control_manager_v1 / wp_tearing_control_v1 (Per-surface async present hint!) --- */
static void tearing_ctrl_set_hint(struct wl_client *client, struct wl_resource *res, uint32_t hint) {
    (void)client;
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    if (!sf) return;
    sf->pend_tearing_async = (hint == WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC);
}

static void tearing_ctrl_destroy_req(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_resource_destroy(res);
}

static void tearing_ctrl_res_destroy(struct wl_resource *res) {
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    if (sf && sf->tearing_res == res) {
        sf->tearing_res        = NULL;
        sf->pend_tearing_async = false;
    }
}

static const struct wp_tearing_control_v1_interface k_tearing_ctrl_iface = {
    .set_presentation_hint = tearing_ctrl_set_hint,
    .destroy               = tearing_ctrl_destroy_req,
};

static void tearing_mgr_destroy(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_resource_destroy(res);
}

static void tearing_mgr_get_ctrl(struct wl_client *client, struct wl_resource *res,
                                 uint32_t id, struct wl_resource *surface) {
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(surface);
    if (!sf) return;
    if (sf->tearing_res != NULL) {
        wl_resource_post_error(res, WP_TEARING_CONTROL_MANAGER_V1_ERROR_TEARING_CONTROL_EXISTS,
                               "wp_tearing_control_v1 already exists for this wl_surface");
        return;
    }
    struct wl_resource *tres = wl_resource_create(client, &wp_tearing_control_v1_interface,
                                                  wl_resource_get_version(res), id);
    if (!tres) {
        wl_resource_post_no_memory(res);
        return;
    }
    sf->tearing_res = tres;
    wl_resource_set_implementation(tres, &k_tearing_ctrl_iface, sf, tearing_ctrl_res_destroy);
}

static const struct wp_tearing_control_manager_v1_interface k_tearing_mgr_iface = {
    .destroy             = tearing_mgr_destroy,
    .get_tearing_control = tearing_mgr_get_ctrl,
};

static void bind_tearing_mgr(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    uint32_t v = version < 1 ? version : 1;
    struct wl_resource *res = wl_resource_create(client, &wp_tearing_control_manager_v1_interface, (int)v, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_tearing_mgr_iface, NULL, NULL);
}

static void comp_create_region(struct wl_client *client, struct wl_resource *res, uint32_t id) {
    wl_region_state_t *rs = (wl_region_state_t *)calloc(1, sizeof(*rs));
    if (!rs) {
        wl_resource_post_no_memory(res);
        return;
    }
    struct wl_resource *rres = wl_resource_create(client, &wl_region_interface,
                                                  wl_resource_get_version(res), id);
    if (!rres) {
        free(rs);
        wl_resource_post_no_memory(res);
        return;
    }
    wl_resource_set_implementation(rres, &k_region_iface, rs, region_res_destroy);
}

static const struct wl_compositor_interface k_comp_iface = {
    .create_surface = comp_create_surface,
    .create_region  = comp_create_region,
};

static void bind_compositor(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    uint32_t v = version < 5 ? version : 5;
    struct wl_resource *res = wl_resource_create(client, &wl_compositor_interface, (int)v, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_comp_iface, NULL, NULL);
}

/* --- xdg_wm_base / xdg_surface / xdg_toplevel / xdg_positioner / xdg_popup --- */
static void send_xdg_configure(portal_slot_t *sl, int32_t w, int32_t h) {
    if (!sl || !sl->xdg_surface_res || !sl->xdg_toplevel_res) return;
    struct wl_array states;
    wl_array_init(&states);
    uint32_t *st = (uint32_t *)wl_array_add(&states, sizeof(uint32_t));
    if (st) *st = XDG_TOPLEVEL_STATE_ACTIVATED;
    xdg_toplevel_send_configure(sl->xdg_toplevel_res, w, h, &states);
    wl_array_release(&states);
    xdg_surface_send_configure(sl->xdg_surface_res, ++sl->xdg_serial);
    if (g_comp.wl_dpy) wl_display_flush_clients(g_comp.wl_dpy);
}

static void xdg_pos_destroy(struct wl_client *client, struct wl_resource *r) { (void)client; wl_resource_destroy(r); }
static void xdg_pos_set_size(struct wl_client *client, struct wl_resource *r, int32_t w, int32_t h) { (void)client;(void)r;(void)w;(void)h; }
static void xdg_pos_set_anchor_rect(struct wl_client *client, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h) { (void)client;(void)r;(void)x;(void)y;(void)w;(void)h; }
static void xdg_pos_set_anchor(struct wl_client *client, struct wl_resource *r, uint32_t a) { (void)client;(void)r;(void)a; }
static void xdg_pos_set_gravity(struct wl_client *client, struct wl_resource *r, uint32_t g) { (void)client;(void)r;(void)g; }
static void xdg_pos_set_constraint(struct wl_client *client, struct wl_resource *r, uint32_t ca) { (void)client;(void)r;(void)ca; }
static void xdg_pos_set_offset(struct wl_client *client, struct wl_resource *r, int32_t x, int32_t y) { (void)client;(void)r;(void)x;(void)y; }
static void xdg_pos_set_reactive(struct wl_client *client, struct wl_resource *r) { (void)client;(void)r; }
static void xdg_pos_set_parent_size(struct wl_client *client, struct wl_resource *r, int32_t pw, int32_t ph) { (void)client;(void)r;(void)pw;(void)ph; }
static void xdg_pos_set_parent_configure(struct wl_client *client, struct wl_resource *r, uint32_t ser) { (void)client;(void)r;(void)ser; }

static const struct xdg_positioner_interface k_xdg_pos_iface = {
    .destroy                   = xdg_pos_destroy,
    .set_size                  = xdg_pos_set_size,
    .set_anchor_rect           = xdg_pos_set_anchor_rect,
    .set_anchor                = xdg_pos_set_anchor,
    .set_gravity               = xdg_pos_set_gravity,
    .set_constraint_adjustment = xdg_pos_set_constraint,
    .set_offset                = xdg_pos_set_offset,
    .set_reactive              = xdg_pos_set_reactive,
    .set_parent_size           = xdg_pos_set_parent_size,
    .set_parent_configure      = xdg_pos_set_parent_configure,
};

static void xdg_popup_destroy(struct wl_client *client, struct wl_resource *r) { (void)client; wl_resource_destroy(r); }
static void xdg_popup_grab(struct wl_client *client, struct wl_resource *r, struct wl_resource *seat, uint32_t ser) { (void)client;(void)r;(void)seat;(void)ser; }
static void xdg_popup_reposition(struct wl_client *client, struct wl_resource *r, struct wl_resource *pos, uint32_t token) {
    (void)client; (void)pos;
    if (wl_resource_get_version(r) >= XDG_POPUP_REPOSITIONED_SINCE_VERSION) {
        xdg_popup_send_repositioned(r, token);
    }
    xdg_popup_send_configure(r, 0, 0, 200, 200);
}

static const struct xdg_popup_interface k_xdg_popup_iface = {
    .destroy    = xdg_popup_destroy,
    .grab       = xdg_popup_grab,
    .reposition = xdg_popup_reposition,
};

static void toplevel_res_destroy(struct wl_resource *res) {
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    if (!sf) return;
    if (sf->xdg_toplevel_res == res) sf->xdg_toplevel_res = NULL;
    if (sf->slot && sf->slot->xdg_toplevel_res == res) sf->slot->xdg_toplevel_res = NULL;
}

static void toplevel_destroy(struct wl_client *client, struct wl_resource *r) { (void)client; wl_resource_destroy(r); }
static void toplevel_set_parent(struct wl_client *client, struct wl_resource *r, struct wl_resource *p) { (void)client;(void)r;(void)p; }
static void toplevel_set_title(struct wl_client *client, struct wl_resource *r, const char *t) { (void)client;(void)r;(void)t; }
static void toplevel_set_app_id(struct wl_client *client, struct wl_resource *r, const char *a) { (void)client;(void)r;(void)a; }
static void toplevel_show_window_menu(struct wl_client *client, struct wl_resource *r, struct wl_resource *s, uint32_t ser, int32_t x, int32_t y) {
    (void)client;(void)r;(void)s;(void)ser;(void)x;(void)y;
}
static void toplevel_move(struct wl_client *client, struct wl_resource *r, struct wl_resource *s, uint32_t ser) { (void)client;(void)r;(void)s;(void)ser; }
static void toplevel_resize(struct wl_client *client, struct wl_resource *r, struct wl_resource *s, uint32_t ser, uint32_t e) { (void)client;(void)r;(void)s;(void)ser;(void)e; }
static void toplevel_set_max_size(struct wl_client *client, struct wl_resource *r, int32_t w, int32_t h) { (void)client;(void)r;(void)w;(void)h; }
static void toplevel_set_min_size(struct wl_client *client, struct wl_resource *r, int32_t w, int32_t h) { (void)client;(void)r;(void)w;(void)h; }
static void toplevel_set_maximized(struct wl_client *client, struct wl_resource *r) { (void)client;(void)r; }
static void toplevel_unset_maximized(struct wl_client *client, struct wl_resource *r) { (void)client;(void)r; }
static void toplevel_set_fullscreen(struct wl_client *client, struct wl_resource *r, struct wl_resource *o) { (void)client;(void)r;(void)o; }
static void toplevel_unset_fullscreen(struct wl_client *client, struct wl_resource *r) { (void)client;(void)r; }
static void toplevel_set_minimized(struct wl_client *client, struct wl_resource *r) { (void)client;(void)r; }

static const struct xdg_toplevel_interface k_toplevel_iface = {
    .destroy          = toplevel_destroy,
    .set_parent       = toplevel_set_parent,
    .set_title        = toplevel_set_title,
    .set_app_id       = toplevel_set_app_id,
    .show_window_menu = toplevel_show_window_menu,
    .move             = toplevel_move,
    .resize           = toplevel_resize,
    .set_max_size     = toplevel_set_max_size,
    .set_min_size     = toplevel_set_min_size,
    .set_maximized    = toplevel_set_maximized,
    .unset_maximized  = toplevel_unset_maximized,
    .set_fullscreen   = toplevel_set_fullscreen,
    .unset_fullscreen = toplevel_unset_fullscreen,
    .set_minimized    = toplevel_set_minimized,
};

static void xdgsurf_res_destroy(struct wl_resource *res) {
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    if (!sf) return;
    if (sf->xdg_surface_res == res) sf->xdg_surface_res = NULL;
    if (sf->role_res == res)        sf->role_res        = NULL;
    if (sf->slot && sf->slot->xdg_surface_res == res) sf->slot->xdg_surface_res = NULL;
}

static void xdgsurf_destroy(struct wl_client *client, struct wl_resource *r) { (void)client; wl_resource_destroy(r); }
static void xdgsurf_get_toplevel(struct wl_client *client, struct wl_resource *res, uint32_t id) {
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    if (!sf) return;
    if (sf->xdg_toplevel_res != NULL) {
        wl_resource_post_error(res, XDG_WM_BASE_ERROR_ROLE,
                               "xdg_surface already has a toplevel role");
        return;
    }
    struct wl_resource *tres = wl_resource_create(client, &xdg_toplevel_interface,
                                                  wl_resource_get_version(res), id);
    if (!tres) {
        wl_resource_post_no_memory(res);
        return;
    }
    wl_resource_set_implementation(tres, &k_toplevel_iface, sf, toplevel_res_destroy);
    sf->xdg_toplevel_res = tres;
    portal_slot_t *sl = sf->slot;
    if (sl) {
        sl->xdg_toplevel_res = tres;
        send_xdg_configure(sl, sl->req_w ? (int32_t)sl->req_w : 880,
                               sl->req_h ? (int32_t)sl->req_h : 640);
    }
}
static void xdgsurf_get_popup(struct wl_client *client, struct wl_resource *res, uint32_t id,
                              struct wl_resource *parent, struct wl_resource *pos) {
    (void)parent; (void)pos;
    struct wl_resource *pres = wl_resource_create(client, &xdg_popup_interface,
                                                  wl_resource_get_version(res), id);
    if (!pres) {
        wl_resource_post_no_memory(res);
        return;
    }
    wl_resource_set_implementation(pres, &k_xdg_popup_iface, NULL, NULL);
    xdg_popup_send_configure(pres, 0, 0, 200, 200);
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(res);
    uint32_t ser = (sf && sf->slot) ? ++sf->slot->xdg_serial : 1u;
    xdg_surface_send_configure(res, ser);
}
static void xdgsurf_set_geom(struct wl_client *client, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)client;(void)r;(void)x;(void)y;(void)w;(void)h;
}
static void xdgsurf_ack_configure(struct wl_client *client, struct wl_resource *r, uint32_t serial) {
    (void)client;(void)r;(void)serial;
}

static const struct xdg_surface_interface k_xdgsurf_iface = {
    .destroy             = xdgsurf_destroy,
    .get_toplevel        = xdgsurf_get_toplevel,
    .get_popup           = xdgsurf_get_popup,
    .set_window_geometry = xdgsurf_set_geom,
    .ack_configure       = xdgsurf_ack_configure,
};

static void wmbase_destroy(struct wl_client *client, struct wl_resource *r) { (void)client; wl_resource_destroy(r); }
static void wmbase_create_positioner(struct wl_client *client, struct wl_resource *res, uint32_t id) {
    struct wl_resource *pres = wl_resource_create(client, &xdg_positioner_interface,
                                                  wl_resource_get_version(res), id);
    if (!pres) {
        wl_resource_post_no_memory(res);
        return;
    }
    wl_resource_set_implementation(pres, &k_xdg_pos_iface, NULL, NULL);
}
static void wmbase_get_xdg_surface(struct wl_client *client, struct wl_resource *res,
                                   uint32_t id, struct wl_resource *surface) {
    wl_surf_state_t *sf = (wl_surf_state_t *)wl_resource_get_user_data(surface);
    if (!sf) return;
    if ((sf->role != WL_SURF_ROLE_NONE && sf->role != WL_SURF_ROLE_XDG_SURFACE) || sf->role_res != NULL) {
        wl_resource_post_error(res, XDG_WM_BASE_ERROR_ROLE,
                               "wl_surface already has an assigned role");
        return;
    }
    struct wl_resource *xres = wl_resource_create(client, &xdg_surface_interface,
                                                  wl_resource_get_version(res), id);
    if (!xres) {
        wl_resource_post_no_memory(res);
        return;
    }
    sf->role            = WL_SURF_ROLE_XDG_SURFACE;
    sf->xdg_surface_res = xres;
    sf->role_res        = xres;
    if (sf->cursor_rgba) {
        free(sf->cursor_rgba);
        sf->cursor_rgba = NULL;
        sf->cursor_w = sf->cursor_h = sf->cursor_stride = 0;
    }
    if (sf->slot) sf->slot->xdg_surface_res = xres;
    wl_resource_set_implementation(xres, &k_xdgsurf_iface, sf, xdgsurf_res_destroy);
}
static void wmbase_pong(struct wl_client *client, struct wl_resource *r, uint32_t serial) { (void)client;(void)r;(void)serial; }

static const struct xdg_wm_base_interface k_wmbase_iface = {
    .destroy           = wmbase_destroy,
    .create_positioner = wmbase_create_positioner,
    .get_xdg_surface   = wmbase_get_xdg_surface,
    .pong              = wmbase_pong,
};

static void bind_wmbase(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    uint32_t v = version < 3 ? version : 3;
    struct wl_resource *res = wl_resource_create(client, &xdg_wm_base_interface, (int)v, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_wmbase_iface, NULL, NULL);
}

/* --- Real wl_output v4 + wl_surface.enter/leave + zxdg_output_manager_v1 v3 --- */
static void get_output_metrics_mt(compositor_t *c, uint32_t *out_w, uint32_t *out_h,
                                  int32_t *out_mm_w, int32_t *out_mm_h,
                                  int32_t *out_mhz, const char **out_name) {
    pthread_mutex_lock(&c->lock);
    uint32_t ow = (c->win98_w >= 640u) ? c->win98_w
                  : (c->rr_cur_w >= 640u ? c->rr_cur_w
                     : (uint32_t)(c->win_w > 0 ? c->win_w : 1600));
    uint32_t oh = (c->win98_h >= 480u) ? c->win98_h
                  : (c->rr_cur_h >= 480u ? c->rr_cur_h
                     : (uint32_t)(c->win_h > 0 ? c->win_h : 1200));
    pthread_mutex_unlock(&c->lock);

    int32_t mm_w = (c->rr_mm_w > 0) ? (int32_t)c->rr_mm_w : (int32_t)llround((double)ow * 25.4 / 96.0);
    int32_t mm_h = (c->rr_mm_h > 0) ? (int32_t)c->rr_mm_h : (int32_t)llround((double)oh * 25.4 / 96.0);
    int32_t mhz  = (c->rr_cur_hz > 10.0) ? (int32_t)llround(c->rr_cur_hz * 1000.0) : 60000;
    const char *name = (c->rr_output_name[0] != '\0') ? c->rr_output_name : "WIN98-0";

    if (out_w)    *out_w    = ow;
    if (out_h)    *out_h    = oh;
    if (out_mm_w) *out_mm_w = mm_w;
    if (out_mm_h) *out_mm_h = mm_h;
    if (out_mhz)  *out_mhz  = mhz;
    if (out_name) *out_name = name;
}

static void output_release_req(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_resource_destroy(res);
}

static const struct wl_output_interface k_output_iface = {
    .release = output_release_req,
};

static void output_res_destroy(struct wl_resource *res) {
    wl_client_output_t *co = (wl_client_output_t *)wl_resource_get_user_data(res);
    if (!co) return;
    wl_list_remove(&co->link);
    free(co);
}

static void broadcast_wl_output_mode(compositor_t *c, uint32_t gw, uint32_t gh) {
    if (!c->wl_dpy) return;
    uint32_t ow = 0, oh = 0;
    int32_t mhz = 60000;
    get_output_metrics_mt(c, &ow, &oh, NULL, NULL, &mhz, NULL);
    if (gw >= 320u && gh >= 240u) {
        ow = gw;
        oh = gh;
    }
    if (ow < 320u || oh < 240u) return;

    bool any = false;

    /* Send zxdg_output_v1 updates BEFORE wl_output.done so v3 clients see atomic state! */
    wl_client_xdg_output_t *xo;
    wl_list_for_each(xo, &c->xdg_outputs, link) {
        if (!xo->res || !xo->wl_output_res) continue;
        zxdg_output_v1_send_logical_position(xo->res, 0, 0);
        zxdg_output_v1_send_logical_size(xo->res, (int32_t)ow, (int32_t)oh);
        if (wl_resource_get_version(xo->res) < 3) {
            zxdg_output_v1_send_done(xo->res);
        }
        any = true;
    }

    for (unsigned i = 0; i < STAGE3_MAX_CLIENTS; i++) {
        if (!c->clients[i].active) continue;
        wl_client_output_t *co;
        wl_list_for_each(co, &c->clients[i].outputs, link) {
            if (!co->res) continue;
            wl_output_send_mode(co->res, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED,
                                (int32_t)ow, (int32_t)oh, mhz);
            if (wl_resource_get_version(co->res) >= 2) {
                wl_output_send_done(co->res);
            }
            any = true;
        }
    }
    if (any) wl_display_flush_clients(c->wl_dpy);
}

static void bind_output(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    compositor_t *c = (compositor_t *)data;
    portal_client_t *cli = find_client_by_wl(c, client);
    uint32_t v = version < 4 ? version : 4;
    struct wl_resource *res = wl_resource_create(client, &wl_output_interface, (int)v, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_client_output_t *co = (wl_client_output_t *)calloc(1, sizeof(*co));
    if (!co) {
        wl_resource_destroy(res);
        wl_client_post_no_memory(client);
        return;
    }
    co->owner = cli;
    co->res   = res;
    wl_list_init(&co->link);
    if (cli) {
        wl_list_insert(cli->outputs.prev, &co->link);
    }
    wl_resource_set_implementation(res, &k_output_iface, co, output_res_destroy);

    uint32_t ow = 1600, oh = 1200;
    int32_t mm_w = 408, mm_h = 306, mhz = 60000;
    const char *oname = "WIN98-0";
    get_output_metrics_mt(c, &ow, &oh, &mm_w, &mm_h, &mhz, &oname);

    char desc[128];
    snprintf(desc, sizeof(desc), "Win98Portal Stage3-GPU (%s)", oname);

    wl_output_send_geometry(res, 0, 0, mm_w, mm_h, WL_OUTPUT_SUBPIXEL_UNKNOWN,
                            "Win98Portal", "Stage3-GPU", WL_OUTPUT_TRANSFORM_NORMAL);
    wl_output_send_mode(res, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED,
                        (int32_t)ow, (int32_t)oh, mhz);
    if (v >= 2) {
        wl_output_send_scale(res, 1);
    }
    if (v >= 4) {
        wl_output_send_name(res, oname);
        wl_output_send_description(res, desc);
    }
    if (v >= 2) {
        wl_output_send_done(res);
    }

    /* Send wl_surface.enter for any already-committed surfaces belonging to this client */
    if (cli) {
        for (wl_surf_state_t *sf = cli->surfaces; sf; sf = sf->next) {
            if (sf->has_entered_outputs && sf->surface_res) {
                wl_surface_send_enter(sf->surface_res, res);
            }
        }
    }
}

/* --- zxdg_output_manager_v1 / zxdg_output_v1 (v3) --- */
static void xdg_output_wl_output_destroyed(struct wl_listener *listener, void *data) {
    (void)data;
    wl_client_xdg_output_t *xo = wl_container_of(listener, xo, wl_output_destroy);
    xo->wl_output_res = NULL;
    wl_list_remove(&xo->wl_output_destroy.link);
    wl_list_init(&xo->wl_output_destroy.link);
}

static void xdg_output_destroy_req(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_resource_destroy(res);
}

static void xdg_output_res_destroy(struct wl_resource *res) {
    wl_client_xdg_output_t *xo = (wl_client_xdg_output_t *)wl_resource_get_user_data(res);
    if (!xo) return;
    wl_list_remove(&xo->wl_output_destroy.link);
    wl_list_remove(&xo->link);
    free(xo);
}

static const struct zxdg_output_v1_interface k_xdg_output_iface = {
    .destroy = xdg_output_destroy_req,
};

static void xdg_output_mgr_destroy(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_resource_destroy(res);
}

static void xdg_output_mgr_get_xdg_output(struct wl_client *client, struct wl_resource *res,
                                          uint32_t id, struct wl_resource *output_res) {
    uint32_t ver = (uint32_t)wl_resource_get_version(res);
    struct wl_resource *xres = wl_resource_create(client, &zxdg_output_v1_interface, (int)ver, id);
    if (!xres) {
        wl_resource_post_no_memory(res);
        return;
    }
    wl_client_xdg_output_t *xo = (wl_client_xdg_output_t *)calloc(1, sizeof(*xo));
    if (!xo) {
        wl_resource_destroy(xres);
        wl_resource_post_no_memory(res);
        return;
    }
    xo->owner         = find_client_by_wl(&g_comp, client);
    xo->res           = xres;
    xo->wl_output_res = output_res;
    wl_list_init(&xo->wl_output_destroy.link);
    xo->wl_output_destroy.notify = xdg_output_wl_output_destroyed;
    if (output_res) {
        wl_resource_add_destroy_listener(output_res, &xo->wl_output_destroy);
    }
    wl_list_insert(g_comp.xdg_outputs.prev, &xo->link);
    wl_resource_set_implementation(xres, &k_xdg_output_iface, xo, xdg_output_res_destroy);

    uint32_t ow = 1600, oh = 1200;
    const char *oname = "WIN98-0";
    get_output_metrics_mt(&g_comp, &ow, &oh, NULL, NULL, NULL, &oname);
    char desc[128];
    snprintf(desc, sizeof(desc), "Win98Portal Stage3-GPU (%s)", oname);

    if (ver >= ZXDG_OUTPUT_V1_NAME_SINCE_VERSION) {
        zxdg_output_v1_send_name(xres, oname);
    }
    if (ver >= ZXDG_OUTPUT_V1_DESCRIPTION_SINCE_VERSION) {
        zxdg_output_v1_send_description(xres, desc);
    }
    zxdg_output_v1_send_logical_position(xres, 0, 0);
    zxdg_output_v1_send_logical_size(xres, (int32_t)ow, (int32_t)oh);
    if (ver < 3) {
        zxdg_output_v1_send_done(xres);
    } else if (output_res && wl_resource_get_version(output_res) >= 2) {
        wl_output_send_done(output_res);
    }
}

static const struct zxdg_output_manager_v1_interface k_xdg_output_mgr_iface = {
    .destroy        = xdg_output_mgr_destroy,
    .get_xdg_output = xdg_output_mgr_get_xdg_output,
};

static void bind_xdg_output_mgr(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    uint32_t v = version < 3 ? version : 3;
    struct wl_resource *res = wl_resource_create(client, &zxdg_output_manager_v1_interface, (int)v, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_xdg_output_mgr_iface, NULL, NULL);
}

static gboolean on_wayland_fd(gint fd, GIOCondition cond, gpointer user_data) {
    (void)fd; (void)cond;
    compositor_t *c = (compositor_t *)user_data;
    struct wl_event_loop *el = wl_display_get_event_loop(c->wl_dpy);
    wl_event_loop_dispatch(el, 0);
    wl_display_flush_clients(c->wl_dpy);
    return G_SOURCE_CONTINUE;
}

/* --- Native Wayland wl_seat v5 (POINTER|KEYBOARD) + zwp_relative_pointer_v1 + zwp_pointer_constraints_v1 --- */
static void seat_res_release(struct wl_client *client, struct wl_resource *r) {
    (void)client;
    wl_resource_destroy(r);
}

static void seat_res_destroy(struct wl_resource *res) {
    wl_seat_res_t *sr = (wl_seat_res_t *)wl_resource_get_user_data(res);
    if (!sr) return;
    wl_list_remove(&sr->link);
    wl_resource_set_user_data(res, NULL);
    free(sr);
}

static void ptr_res_destroy(struct wl_resource *res) {
    wl_ptr_res_t *pr = (wl_ptr_res_t *)wl_resource_get_user_data(res);
    if (!pr) return;
    wl_list_remove(&pr->link);
    wl_resource_set_user_data(res, NULL);
    free(pr);
}

static void kbd_res_destroy(struct wl_resource *res) {
    wl_kbd_res_t *kr = (wl_kbd_res_t *)wl_resource_get_user_data(res);
    if (!kr) return;
    wl_list_remove(&kr->link);
    wl_resource_set_user_data(res, NULL);
    free(kr);
}

static void seat_ptr_set_cursor(struct wl_client *client, struct wl_resource *ptr_res,
                                uint32_t serial, struct wl_resource *surf_res,
                                int32_t hx, int32_t hy) {
    (void)serial;
    wl_ptr_res_t *pr = (wl_ptr_res_t *)wl_resource_get_user_data(ptr_res);
    portal_client_t *cli = pr ? pr->owner : find_client_by_wl(&g_comp, client);
    if (!cli) return;

    wl_surf_state_t *sf = surf_res ? (wl_surf_state_t *)wl_resource_get_user_data(surf_res) : NULL;
    if (surf_res && !sf) {
        return; /* Stale/destroyed surface resource */
    }
    if (sf) {
        if (sf->role != WL_SURF_ROLE_NONE && sf->role != WL_SURF_ROLE_CURSOR) {
            wl_resource_post_error(ptr_res, WL_POINTER_ERROR_ROLE,
                                   "wl_surface already has a non-cursor role");
            return;
        }
        sf->role = WL_SURF_ROLE_CURSOR;
        bool cur_prep_flush = false;
        if (sf->early_db || sf->early_shm_rgba) {
            cur_prep_flush |= surf_clear_early(&g_comp, sf);
        }
        cur_prep_flush |= fire_frame_cbs_list(&sf->committed_frame_cbs, (uint32_t)now_ms());
        if (cur_prep_flush && g_comp.wl_dpy) {
            wl_display_flush_clients(g_comp.wl_dpy);
        }
    }

    /* Remember per-client cursor state (so pre-committed Xwayland cursors apply immediately on enter),
     * while ONLY touching host X11 cursor when this client currently holds pointer focus. */
    if (!sf) {
        client_cancel_cursor_hot_timer_mt(cli);
        cli->cursor_surf    = NULL;
        cli->cursor_hx      = hx;
        cli->cursor_hy      = hy;
        cli->cursor_hidden  = true;
        cli->cursor_blank   = false;
        cli->cursor_has_set = true;
        cli->cursor_x11     = None;
    } else if ((sf == cli->cursor_surf || (cli->cursor_surf == NULL && sf == cli->last_cursor_surf)) &&
               sf->cursor_rgba != NULL &&
               (cli->cursor_surf == NULL || hx != cli->cursor_hx || hy != cli->cursor_hy)) {
        /* Xwayland reuses a single wl_surface and sends wl_pointer.set_cursor(NEW_hot) BEFORE
         * wl_surface.attach(NEW_buf)+commit() — both on shape switches AND hide(NULL)->reshow(sf).
         * Defer applying the new hotspot/visibility until surf_commit() updates sf->cursor_rgba so we
         * never pair (OLD_pixels, NEW_hotspot) or flash old pixels; arm a 16ms one-shot fallback timer
         * in case a client genuinely re-shows or updates only the hotspot without committing a buffer. */
        if (cli->cursor_hot_timer_src) {
            g_source_remove(cli->cursor_hot_timer_src);
            cli->cursor_hot_timer_src = 0;
        }
        cli->cursor_surf           = sf;
        cli->last_cursor_surf      = sf;
        cli->cursor_pend_hx        = hx;
        cli->cursor_pend_hy        = hy;
        cli->cursor_pend_hot_valid = true;
        cli->cursor_has_set        = true;
        if (!g_comp.shutting_down) {
            cli->cursor_hot_timer_src = g_timeout_add(16, on_cursor_hot_timer_mt, cli);
        }
        return;
    } else {
        client_cancel_cursor_hot_timer_mt(cli);
        cli->cursor_surf      = sf;
        cli->last_cursor_surf = sf;
        cli->cursor_hx        = hx;
        cli->cursor_hy        = hy;
        cli->cursor_hidden    = (sf->cursor_rgba == NULL);
        cli->cursor_blank     = false;
        cli->cursor_has_set   = true;
    }

    if (g_comp.wl_ptr_focus_surf && g_comp.wl_ptr_focus_surf->owner == cli) {
        apply_active_host_cursor_mt(&g_comp);
    }
}

static const struct wl_pointer_interface  k_seat_ptr_iface   = {
    .set_cursor = seat_ptr_set_cursor,
    .release    = seat_res_release,
};
static const struct wl_keyboard_interface k_seat_kbd_iface   = { .release = seat_res_release };
static const struct wl_touch_interface    k_seat_touch_iface = { .release = seat_res_release };

static void seat_get_pointer(struct wl_client *cl, struct wl_resource *res, uint32_t id) {
    wl_seat_res_t *sr = (wl_seat_res_t *)wl_resource_get_user_data(res);
    portal_client_t *cli = sr ? sr->owner : find_client_by_wl(&g_comp, cl);
    struct wl_resource *r = wl_resource_create(cl, &wl_pointer_interface, wl_resource_get_version(res), id);
    if (!r) { wl_resource_post_no_memory(res); return; }
    wl_ptr_res_t *pr = (wl_ptr_res_t *)calloc(1, sizeof(*pr));
    if (!pr) {
        wl_resource_destroy(r);
        wl_resource_post_no_memory(res);
        return;
    }
    pr->owner = cli;
    pr->res   = r;
    wl_list_init(&pr->link);
    if (cli) {
        wl_list_insert(cli->pointers.prev, &pr->link);
    }
    wl_resource_set_implementation(r, &k_seat_ptr_iface, pr, ptr_res_destroy);

    if (cli && g_comp.wl_ptr_focus_surf && g_comp.wl_ptr_focus_surf->owner == cli &&
        g_comp.wl_ptr_focus_surf->surface_res && g_comp.wl_dpy) {
        uint32_t ser = wl_display_next_serial(g_comp.wl_dpy);
        g_comp.wl_ptr_enter_serial = ser;
        wl_pointer_send_enter(r, ser, g_comp.wl_ptr_focus_surf->surface_res,
                              wl_fixed_from_double(g_comp.wl_ptr_sx),
                              wl_fixed_from_double(g_comp.wl_ptr_sy));
        if (wl_resource_get_version(r) >= WL_POINTER_FRAME_SINCE_VERSION) {
            wl_pointer_send_frame(r);
        }
    }
}

static void seat_get_keyboard(struct wl_client *cl, struct wl_resource *res, uint32_t id) {
    wl_seat_res_t *sr = (wl_seat_res_t *)wl_resource_get_user_data(res);
    portal_client_t *cli = sr ? sr->owner : find_client_by_wl(&g_comp, cl);
    int ver = wl_resource_get_version(res);
    struct wl_resource *r = wl_resource_create(cl, &wl_keyboard_interface, ver, id);
    if (!r) { wl_resource_post_no_memory(res); return; }
    wl_kbd_res_t *kr = (wl_kbd_res_t *)calloc(1, sizeof(*kr));
    if (!kr) {
        wl_resource_destroy(r);
        wl_resource_post_no_memory(res);
        return;
    }
    kr->owner = cli;
    kr->res   = r;
    wl_list_init(&kr->link);
    if (cli) {
        wl_list_insert(cli->keyboards.prev, &kr->link);
    }
    wl_resource_set_implementation(r, &k_seat_kbd_iface, kr, kbd_res_destroy);

    if (g_comp.xkb_keymap_fd >= 0 && g_comp.xkb_keymap_size > 0u) {
        wl_keyboard_send_keymap(r, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1,
                                g_comp.xkb_keymap_fd, g_comp.xkb_keymap_size);
    } else {
        int devnull = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (devnull >= 0) {
            wl_keyboard_send_keymap(r, WL_KEYBOARD_KEYMAP_FORMAT_NO_KEYMAP, devnull, 0u);
            close(devnull);
        }
    }
    if (ver >= WL_KEYBOARD_REPEAT_INFO_SINCE_VERSION) {
        wl_keyboard_send_repeat_info(r, 25, 400);
    }
    if (cli && g_comp.wl_kbd_focus_surf && g_comp.wl_kbd_focus_surf->owner == cli &&
        g_comp.wl_kbd_focus_surf->surface_res && g_comp.wl_dpy) {
        struct wl_array empty_keys;
        wl_array_init(&empty_keys);
        uint32_t enter_ser = wl_display_next_serial(g_comp.wl_dpy);
        uint32_t mod_ser   = wl_display_next_serial(g_comp.wl_dpy);
        g_comp.wl_kbd_enter_serial = enter_ser;
        wl_keyboard_send_enter(r, enter_ser, g_comp.wl_kbd_focus_surf->surface_res, &empty_keys);
        wl_keyboard_send_modifiers(r, mod_ser,
                                   g_comp.xkb_mods_depressed, g_comp.xkb_mods_latched,
                                   g_comp.xkb_mods_locked, g_comp.xkb_mods_group);
        wl_array_release(&empty_keys);
    }
}

static void seat_get_touch(struct wl_client *cl, struct wl_resource *res, uint32_t id) {
    struct wl_resource *r = wl_resource_create(cl, &wl_touch_interface, wl_resource_get_version(res), id);
    if (!r) { wl_resource_post_no_memory(res); return; }
    wl_resource_set_implementation(r, &k_seat_touch_iface, NULL, NULL);
}

static const struct wl_seat_interface k_seat_iface = {
    .get_pointer  = seat_get_pointer,
    .get_keyboard = seat_get_keyboard,
    .get_touch    = seat_get_touch,
    .release      = seat_res_release,
};

static void bind_seat(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    compositor_t *c = (compositor_t *)data;
    portal_client_t *cli = find_client_by_wl(c, client);
    uint32_t v = version < 5 ? version : 5;
    struct wl_resource *res = wl_resource_create(client, &wl_seat_interface, (int)v, id);
    if (!res) { wl_client_post_no_memory(client); return; }
    wl_seat_res_t *sr = (wl_seat_res_t *)calloc(1, sizeof(*sr));
    if (!sr) {
        wl_resource_destroy(res);
        wl_client_post_no_memory(client);
        return;
    }
    sr->owner = cli;
    sr->res   = res;
    wl_list_init(&sr->link);
    if (cli) {
        wl_list_insert(cli->seats.prev, &sr->link);
    }
    wl_resource_set_implementation(res, &k_seat_iface, sr, seat_res_destroy);
    wl_seat_send_capabilities(res, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
    if (v >= 2) wl_seat_send_name(res, "seat0");
}

/* --- zwp_relative_pointer_manager_v1 / zwp_relative_pointer_v1 --- */
static void rel_ptr_destroy_internal(wl_rel_ptr_res_t *rp) {
    if (!rp) return;
    wl_list_remove(&rp->ptr_destroy.link);
    wl_list_init(&rp->ptr_destroy.link);
    wl_list_remove(&rp->link);
    wl_list_init(&rp->link);
    if (rp->res) {
        wl_resource_set_user_data(rp->res, NULL);
    }
    free(rp);
}

static void rel_ptr_handle_ptr_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    wl_rel_ptr_res_t *rp = wl_container_of(listener, rp, ptr_destroy);
    rel_ptr_destroy_internal(rp);
}

static void rel_ptr_res_destroy(struct wl_resource *res) {
    wl_rel_ptr_res_t *rp = (wl_rel_ptr_res_t *)wl_resource_get_user_data(res);
    if (!rp) return;
    rp->res = NULL;
    rel_ptr_destroy_internal(rp);
}

static void rel_ptr_destroy_req(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_resource_destroy(res);
}

static const struct zwp_relative_pointer_v1_interface k_rel_ptr_iface = {
    .destroy = rel_ptr_destroy_req,
};

static void rel_ptr_mgr_destroy_req(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_resource_destroy(res);
}

static void rel_ptr_mgr_get_rel_ptr(struct wl_client *client, struct wl_resource *res,
                                    uint32_t id, struct wl_resource *pointer) {
    wl_ptr_res_t *pr = pointer ? (wl_ptr_res_t *)wl_resource_get_user_data(pointer) : NULL;
    portal_client_t *cli = pr ? pr->owner : find_client_by_wl(&g_comp, client);

    struct wl_resource *r = wl_resource_create(client, &zwp_relative_pointer_v1_interface,
                                               wl_resource_get_version(res), id);
    if (!r) { wl_resource_post_no_memory(res); return; }
    wl_resource_set_implementation(r, &k_rel_ptr_iface, NULL, rel_ptr_res_destroy);

    if (!cli || !pointer) {
        return; /* Leave resource inert (wlroots convention) */
    }
    wl_rel_ptr_res_t *rp = (wl_rel_ptr_res_t *)calloc(1, sizeof(*rp));
    if (!rp) {
        wl_resource_destroy(r);
        wl_resource_post_no_memory(res);
        return;
    }
    rp->owner   = cli;
    rp->res     = r;
    rp->ptr_res = pointer;
    wl_list_init(&rp->link);
    wl_list_init(&rp->ptr_destroy.link);
    rp->ptr_destroy.notify = rel_ptr_handle_ptr_destroy;
    wl_resource_add_destroy_listener(pointer, &rp->ptr_destroy);
    wl_list_insert(cli->rel_pointers.prev, &rp->link);
    wl_resource_set_user_data(r, rp);
}

static const struct zwp_relative_pointer_manager_v1_interface k_rel_ptr_mgr_iface = {
    .destroy              = rel_ptr_mgr_destroy_req,
    .get_relative_pointer = rel_ptr_mgr_get_rel_ptr,
};

static void bind_rel_ptr_mgr(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    uint32_t v = version < 1 ? version : 1;
    struct wl_resource *res = wl_resource_create(client, &zwp_relative_pointer_manager_v1_interface, (int)v, id);
    if (!res) { wl_client_post_no_memory(client); return; }
    wl_resource_set_implementation(res, &k_rel_ptr_mgr_iface, NULL, NULL);
}

/* --- zwp_pointer_constraints_v1 / zwp_locked_pointer_v1 / zwp_confined_pointer_v1 --- */
static void ptr_constraint_destroy_req(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_resource_destroy(res);
}

static void ptr_constraint_set_region(struct wl_client *client, struct wl_resource *res,
                                      struct wl_resource *region) {
    (void)client; (void)res; (void)region;
}

static void ptr_constraint_set_cursor_hint(struct wl_client *client, struct wl_resource *res,
                                           wl_fixed_t surface_x, wl_fixed_t surface_y) {
    (void)client;
    wl_ptr_constraint_t *pc = (wl_ptr_constraint_t *)wl_resource_get_user_data(res);
    if (!pc) return;
    pc->pend_has_hint = true;
    pc->pend_hint_x   = wl_fixed_to_double(surface_x);
    pc->pend_hint_y   = wl_fixed_to_double(surface_y);
}

static void ptr_constraint_handle_ptr_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    wl_ptr_constraint_t *pc = wl_container_of(listener, pc, ptr_destroy);
    wl_list_remove(&pc->ptr_destroy.link);
    wl_list_init(&pc->ptr_destroy.link);
    pc->pointer_res = NULL;
    if (g_comp.wl_locked_constraint == pc || g_comp.wl_confined_constraint == pc) {
        wl_seat_deactivate_constraint_mt(&g_comp, pc, false, true);
    }
}

static void ptr_constraint_res_destroy(struct wl_resource *res) {
    wl_ptr_constraint_t *pc = (wl_ptr_constraint_t *)wl_resource_get_user_data(res);
    if (!pc) return;
    wl_list_remove(&pc->ptr_destroy.link);
    wl_list_init(&pc->ptr_destroy.link);
    pc->pointer_res = NULL;
    pc->res = NULL;
    if (pc->is_lock && g_comp.user_manual_unlock &&
        (g_comp.manual_unlock_slot < 0 ||
         (pc->surf && pc->surf->slot && pc->surf->slot->index == g_comp.manual_unlock_slot))) {
        g_comp.user_manual_unlock = false;
        g_comp.manual_unlock_slot = -1;
    }
    if (g_comp.wl_locked_constraint == pc || g_comp.wl_confined_constraint == pc) {
        wl_seat_deactivate_constraint_mt(&g_comp, pc, pc->is_lock, false);
    }
    if (pc->surf && pc->surf->ptr_constraint == pc) {
        pc->surf->ptr_constraint = NULL;
    }
    wl_resource_set_user_data(res, NULL);
    free(pc);
}

static const struct zwp_locked_pointer_v1_interface k_locked_ptr_iface = {
    .destroy                  = ptr_constraint_destroy_req,
    .set_cursor_position_hint = ptr_constraint_set_cursor_hint,
    .set_region               = ptr_constraint_set_region,
};

static const struct zwp_confined_pointer_v1_interface k_confined_ptr_iface = {
    .destroy    = ptr_constraint_destroy_req,
    .set_region = ptr_constraint_set_region,
};

static void ptr_constraints_create_common(struct wl_client *client, struct wl_resource *mgr_res,
                                          uint32_t id, struct wl_resource *surface_res,
                                          struct wl_resource *pointer_res,
                                          struct wl_resource *region_res,
                                          uint32_t lifetime, bool is_lock) {
    (void)region_res;
    wl_surf_state_t *sf = surface_res ? (wl_surf_state_t *)wl_resource_get_user_data(surface_res) : NULL;
    wl_ptr_res_t    *pr = pointer_res ? (wl_ptr_res_t *)wl_resource_get_user_data(pointer_res) : NULL;
    portal_client_t *cli = pr ? pr->owner : find_client_by_wl(&g_comp, client);

    const struct wl_interface *iface = is_lock ? &zwp_locked_pointer_v1_interface
                                               : &zwp_confined_pointer_v1_interface;
    const void *impl = is_lock ? (const void *)&k_locked_ptr_iface
                               : (const void *)&k_confined_ptr_iface;
    struct wl_resource *cres = wl_resource_create(client, iface, wl_resource_get_version(mgr_res), id);
    if (!cres) { wl_resource_post_no_memory(mgr_res); return; }
    wl_resource_set_implementation(cres, impl, NULL, ptr_constraint_res_destroy);

    if (!sf || !cli || !pointer_res) {
        return; /* Leave inert */
    }
    if (sf->ptr_constraint != NULL) {
        wl_resource_destroy(cres);
        wl_resource_post_error(mgr_res, ZWP_POINTER_CONSTRAINTS_V1_ERROR_ALREADY_CONSTRAINED,
                               "a pointer constraint is already requested on this surface");
        return;
    }

    wl_ptr_constraint_t *pc = (wl_ptr_constraint_t *)calloc(1, sizeof(*pc));
    if (!pc) {
        wl_resource_destroy(cres);
        wl_resource_post_no_memory(mgr_res);
        return;
    }
    pc->owner       = cli;
    pc->surf        = sf;
    pc->res         = cres;
    pc->pointer_res = pointer_res;
    pc->is_lock     = is_lock;
    pc->lifetime    = (lifetime == ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_ONESHOT)
                      ? ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_ONESHOT
                      : ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT;
    wl_list_init(&pc->ptr_destroy.link);
    pc->ptr_destroy.notify = ptr_constraint_handle_ptr_destroy;
    wl_resource_add_destroy_listener(pointer_res, &pc->ptr_destroy);
    sf->ptr_constraint = pc;
    wl_resource_set_user_data(cres, pc);

    wl_seat_sync_constraints_mt(&g_comp);
    if (g_comp.wl_dpy) {
        wl_display_flush_clients(g_comp.wl_dpy);
    }
}

static void ptr_constraints_destroy_req(struct wl_client *client, struct wl_resource *res) {
    (void)client;
    wl_resource_destroy(res);
}

static void ptr_constraints_lock_pointer(struct wl_client *client, struct wl_resource *res,
                                         uint32_t id, struct wl_resource *surface,
                                         struct wl_resource *pointer, struct wl_resource *region,
                                         uint32_t lifetime) {
    ptr_constraints_create_common(client, res, id, surface, pointer, region, lifetime, true);
}

static void ptr_constraints_confine_pointer(struct wl_client *client, struct wl_resource *res,
                                            uint32_t id, struct wl_resource *surface,
                                            struct wl_resource *pointer, struct wl_resource *region,
                                            uint32_t lifetime) {
    ptr_constraints_create_common(client, res, id, surface, pointer, region, lifetime, false);
}

static const struct zwp_pointer_constraints_v1_interface k_ptr_constraints_iface = {
    .destroy         = ptr_constraints_destroy_req,
    .lock_pointer    = ptr_constraints_lock_pointer,
    .confine_pointer = ptr_constraints_confine_pointer,
};

static void bind_ptr_constraints(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    (void)data;
    uint32_t v = version < 1 ? version : 1;
    struct wl_resource *res = wl_resource_create(client, &zwp_pointer_constraints_v1_interface, (int)v, id);
    if (!res) { wl_client_post_no_memory(client); return; }
    wl_resource_set_implementation(res, &k_ptr_constraints_iface, NULL, NULL);
}

static bool init_wayland_server(compositor_t *c) {
    c->wl_dpy = wl_display_create();
    if (!c->wl_dpy) return false;

    wl_display_init_shm(c->wl_dpy);
    wl_global_create(c->wl_dpy, &wl_compositor_interface,               5, c, bind_compositor);
    wl_global_create(c->wl_dpy, &xdg_wm_base_interface,                 3, c, bind_wmbase);
    wl_global_create(c->wl_dpy, &xwayland_shell_v1_interface,           1, c, bind_xwshell);
    wl_global_create(c->wl_dpy, &wl_output_interface,                   4, c, bind_output);
    wl_global_create(c->wl_dpy, &zxdg_output_manager_v1_interface,      3, c, bind_xdg_output_mgr);
    wl_global_create(c->wl_dpy, &wl_seat_interface,                     5, c, bind_seat);
    wl_global_create(c->wl_dpy, &zwp_relative_pointer_manager_v1_interface, 1, c, bind_rel_ptr_mgr);
    wl_global_create(c->wl_dpy, &zwp_pointer_constraints_v1_interface,      1, c, bind_ptr_constraints);
    wl_global_create(c->wl_dpy, &wp_viewporter_interface,               1, c, bind_viewporter);
    wl_global_create(c->wl_dpy, &wp_tearing_control_manager_v1_interface, 1, c, bind_tearing_mgr);

    if (c->has_dmabuf_import) {
        int ver = (c->dmabuf_table_fd >= 0 && c->drm_render_dev != 0) ? 4 : 3;
        wl_global_create(c->wl_dpy, &zwp_linux_dmabuf_v1_interface, ver, c, bind_dmabuf);
    }
    if (c->has_explicit_sync) {
        wl_global_create(c->wl_dpy, &wp_linux_drm_syncobj_manager_v1_interface, 1, c, bind_syncobj_mgr);
        fprintf(stderr, "[win98-compositor] Advertised wp_linux_drm_syncobj_manager_v1 (hardware explicit sync ON!)\n");
    }
    fprintf(stderr, "[win98-compositor] Wayland globals ready: wl_compositor v5, wl_seat v5 (POINTER|KEYBOARD), zwp_relative_pointer_manager_v1 v1, zwp_pointer_constraints_v1 v1, wl_output v4, zxdg_output_manager_v1 v3, wp_viewporter v1, wp_tearing_control_manager_v1 v1, xwayland_shell_v1 v1\n");

    int wl_fd = wl_event_loop_get_fd(wl_display_get_event_loop(c->wl_dpy));
    g_unix_fd_add(wl_fd, G_IO_IN, on_wayland_fd, c);
    return true;
}

/* ============================================================================
 * Stage-3 Unix Control Socket Server (portal-hostd <-> win98-compositor)
 * ============================================================================ */
static void send_ctrl_reply_ex(int fd, uint16_t ok, uint16_t slot,
                               uint8_t kr, uint8_t kg, uint8_t kb,
                               uint8_t pad, uint32_t req_id, uint32_t epoch) {
    stage3_ctrl_reply_t rep;
    memset(&rep, 0, sizeof(rep));
    rep.magic  = STAGE3_REPLY_MAGIC;
    rep.ok     = ok;
    rep.slot   = slot;
    rep.key_r  = kr;
    rep.key_g  = kg;
    rep.key_b  = kb;
    rep.pad    = pad;
    rep.req_id = req_id;
    rep.epoch  = epoch;
    ssize_t wr = send(fd, &rep, sizeof(rep), MSG_NOSIGNAL);
    (void)wr;
}

static void send_ctrl_reply(int fd, uint16_t ok, uint16_t slot,
                            uint8_t kr, uint8_t kg, uint8_t kb, uint32_t req_id) {
    send_ctrl_reply_ex(fd, ok, slot, kr, kg, kb, 0u, req_id, 0u);
}

/* Forward declarations for True Raw Relative 360-Degree FPS Mouselook (#44) & Option 2 */
static void set_portal_rel_lock_mt(compositor_t *c, int slot);
static void notify_portal_unlock_mt(compositor_t *c, int slot);
static void set_low_lat_hint_mt(compositor_t *c, int slot);
static void sync_win98_rel_mode_mt(compositor_t *c);
static bool any_portal_slot_focused_mt(compositor_t *c, int *out_slot);
static void qemu_send_mouse_move(compositor_t *c, int mx, int my);
static void qemu_send_mouse_btn(compositor_t *c, unsigned int xbtn, bool down);
static void clear_client_direct_state_mt(compositor_t *c, portal_client_t *cli);

static gboolean on_ctrl_client_data(gint fd, GIOCondition cond, gpointer user_data) {
    compositor_t *c = (compositor_t *)user_data;
    if (cond & (G_IO_HUP | G_IO_ERR | G_IO_NVAL)) {
        for (unsigned i = 0; i < STAGE3_MAX_CLIENTS; i++) {
            if (c->clients[i].active && c->clients[i].ctrl_fd == fd) {
                clear_client_direct_state_mt(c, &c->clients[i]);
                c->clients[i].ctrl_fd = -1;
            }
        }
        close(fd);
        return G_SOURCE_REMOVE;
    }

    stage3_ctrl_msg_t msg;
    struct iovec iov = { .iov_base = &msg, .iov_len = sizeof(msg) };
    char cbuf[CMSG_SPACE(sizeof(int))];
    struct msghdr mh;
    memset(&mh, 0, sizeof(mh));
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    mh.msg_control = cbuf;
    mh.msg_controllen = sizeof(cbuf);

    ssize_t n = recvmsg(fd, &mh, MSG_CMSG_CLOEXEC);
    if (n <= 0) {
        for (unsigned i = 0; i < STAGE3_MAX_CLIENTS; i++) {
            if (c->clients[i].active && c->clients[i].ctrl_fd == fd) {
                clear_client_direct_state_mt(c, &c->clients[i]);
                c->clients[i].ctrl_fd = -1;
            }
        }
        close(fd);
        return G_SOURCE_REMOVE;
    }

    int attached_fd = -1;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&mh); cm; cm = CMSG_NXTHDR(&mh, cm)) {
        if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
            memcpy(&attached_fd, CMSG_DATA(cm), sizeof(int));
            break;
        }
    }

    if (n != (ssize_t)sizeof(msg) || msg.magic != STAGE3_CTRL_MAGIC) {
        if (attached_fd >= 0) close(attached_fd);
        return G_SOURCE_CONTINUE;
    }

    switch (msg.cmd) {
    case S3CMD_ATTACH_CLIENT: {
        int cid = -1;
        if (attached_fd >= 0) {
            for (unsigned i = 0; i < STAGE3_MAX_CLIENTS; i++) {
                if (!c->clients[i].active) { cid = (int)i; break; }
            }
        }
        if (cid < 0) {
            if (attached_fd >= 0) close(attached_fd);
            send_ctrl_reply(fd, 0, 0, 0, 0, 0, msg.req_id);
            break;
        }
        portal_client_t *cli = &c->clients[cid];
        client_cancel_cursor_hot_timer_mt(cli);
        cli->last_cursor_surf = NULL;
        memset(cli, 0, sizeof(*cli));
        wl_list_init(&cli->outputs);
        wl_list_init(&cli->seats);
        wl_list_init(&cli->pointers);
        wl_list_init(&cli->keyboards);
        wl_list_init(&cli->rel_pointers);
        cli->cursor_x11     = None;
        cli->id             = cid;
        cli->active         = true;
        cli->legacy_rootful = false;
        cli->legacy_slot    = -1;
        cli->ctrl_fd        = fd;
        cli->wl_client      = wl_client_create(c->wl_dpy, attached_fd);
        if (cli->wl_client) {
            cli->client_destroy_listener.notify = on_wl_client_destroy;
            wl_client_add_destroy_listener(cli->wl_client, &cli->client_destroy_listener);
            fprintf(stderr, "[win98-compositor] Attached rootless Stage-3 client_id=%d\n", cid);
            send_ctrl_reply(fd, 1, (uint16_t)cid, 0, 0, 0, msg.req_id);
        } else {
            close(attached_fd);
            cli->active = false;
            cli->ctrl_fd = -1;
            send_ctrl_reply(fd, 0, 0, 0, 0, 0, msg.req_id);
        }
        break;
    }

    case S3CMD_DETACH_CLIENT: {
        if (attached_fd >= 0) close(attached_fd);
        if (msg.slot < STAGE3_MAX_CLIENTS) {
            portal_client_t *cli = &c->clients[msg.slot];
            fprintf(stderr, "[win98-compositor] Detached Stage-3 client_id=%u\n", msg.slot);
            cli->active = false;
            clear_client_direct_state_mt(c, cli);
            client_detach_seat_mt(c, cli);
            client_detach_outputs_mt(cli);
            if (cli->wl_client) {
                wl_list_remove(&cli->client_destroy_listener.link);
                wl_client_destroy(cli->wl_client);
                cli->wl_client = NULL;
            }
            cli->ctrl_fd = -1;
            client_detach_all_slots(c, cli);
            recompute_slot_occlusion_mt(c);
            if (c->wl_dpy) wl_display_flush_clients(c->wl_dpy);
        }
        break;
    }

    case S3CMD_BIND_SURFACE: {
        if (attached_fd >= 0) close(attached_fd);
        if (msg.slot >= STAGE3_MAX_CLIENTS || !c->clients[msg.slot].active) {
            send_ctrl_reply(fd, 0, 0, 0, 0, 0, msg.req_id);
            break;
        }
        portal_client_t *cli = &c->clients[msg.slot];
        int sidx = -1;
        for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
            if (!c->slots[i].attached) { sidx = (int)i; break; }
        }
        if (sidx < 0) {
            fprintf(stderr, "[win98-compositor] WARN: All %u Stage-3 slots busy!\n", (unsigned)STAGE3_MAX_SLOTS);
            send_ctrl_reply(fd, 0, 0, 0, 0, 0, msg.req_id);
            break;
        }
        portal_slot_t *sl = &c->slots[sidx];
        if (slot_clear_tombstone_mt(c, sl) && c->wl_dpy) {
            wl_display_flush_clients(c->wl_dpy);
        }
        arm_tombstone_timer_mt(c);
        slot_clear_surface(c, sl, false);
        uint32_t new_epoch = c->next_slot_epoch++;
        if (c->next_slot_epoch == 0u) c->next_slot_epoch = 1u;
        uint8_t kr = 1u, kg = 2u, kb = (uint8_t)(3u + sidx);
        pthread_mutex_lock(&c->lock);
        sl->attached           = true;
        sl->owner_client       = cli;
        sl->epoch              = new_epoch;
        sl->ready_sent         = false;
        sl->want_serial        = msg.wl_serial;
        sl->want_surf_id       = msg.wl_surf_id;
        sl->win_x              = msg.x;
        sl->win_y              = msg.y;
        sl->win_w              = msg.w ? msg.w : 640;
        sl->win_h              = msg.h ? msg.h : 480;
        sl->req_w              = sl->win_w;
        sl->req_h              = sl->win_h;
        sl->visible            = msg.visible != 0;
        sl->last_mt_visible    = sl->visible;
        sl->ever_shown_content = false;
        sl->is_popup           = (msg.key_g & S3F_POPUP) != 0;
        sl->focused            = (msg.key_g & S3F_FOCUSED) != 0;
        sl->has_alpha          = false;
        sl->key_r              = kr;
        sl->key_g              = kg;
        sl->key_b              = kb;
        sl->frames_committed   = 0;
        sl->shm_latched        = false;
        sl->shm_lflags         = 0u;
        sl->shm_lz_order       = 0u;
        sl->shm_lclip_count    = 0u;
        sl->shm_lclip_overflow = false;
        pthread_mutex_unlock(&c->lock);

        /* Match existing wl_surface immediately if Xwayland already created it */
        for (wl_surf_state_t *sf = cli->surfaces; sf; sf = sf->next) {
            if (sf->slot) continue;
            if ((msg.wl_serial != 0 && sf->xw_serial == msg.wl_serial) ||
                (msg.wl_serial == 0 && msg.wl_surf_id != 0 && sf->obj_id == msg.wl_surf_id)) {
                bind_surface_to_slot(c, sf, sl, false);
                break;
            }
        }
        uint8_t already_ready = 0u;
        pthread_mutex_lock(&c->lock);
        if (sl->has_content && sl->buf_w > 0u && sl->buf_h > 0u) {
            already_ready = 1u;
        }
        pthread_mutex_unlock(&c->lock);
        if (already_ready) {
            sl->ready_sent = true;
        }
        fprintf(stderr, "[win98-compositor] Bound client=%d serial=%llu id=%u -> slot %d epoch=%u ready=%u (%dx%d @ %d,%d popup=%d chroma=#%02x%02x%02x)\n",
                cli->id, (unsigned long long)msg.wl_serial, msg.wl_surf_id, sidx,
                (unsigned)new_epoch, (unsigned)already_ready,
                sl->win_w, sl->win_h, sl->win_x, sl->win_y, (int)sl->is_popup, kr, kg, kb);
        recompute_slot_occlusion_mt(c);
        wl_seat_check_focus_loss_mt(c);
        send_ctrl_reply_ex(fd, 1, (uint16_t)sidx, kr, kg, kb, already_ready, msg.req_id, new_epoch);
        break;
    }

    case S3CMD_UNBIND_SURFACE: {
        if (attached_fd >= 0) close(attached_fd);
        if (msg.slot < STAGE3_MAX_SLOTS) {
            portal_slot_t *sl = &c->slots[msg.slot];
            if (sl->bound_surf) {
                wl_seat_detach_surface_mt(c, sl->bound_surf);
            }
            if (c->manual_lock_slot == (int)msg.slot) {
                c->manual_lock_slot = -1;
                c->manual_rel_lock  = false;
            }
            if (c->portal_rel_slot == (int)msg.slot) {
                set_portal_rel_lock_mt(c, -1);
            }
            if (c->low_lat_hint_slot == (int)msg.slot) {
                set_low_lat_hint_mt(c, -1);
            }
            if (c->direct_mouse_slot == (int)msg.slot) {
                wl_seat_release_ptr_btns_mt(c);
                c->direct_mouse_slot = -1;
            }
            if (c->last_direct_mouse_slot == (int)msg.slot) {
                c->last_direct_mouse_slot = -1;
            }
            fprintf(stderr, "[win98-compositor] Unbound Stage-3 slot %u (frames=%llu)\n",
                    msg.slot, (unsigned long long)sl->frames_committed);
            slot_detach_all(c, sl);
            sync_win98_rel_mode_mt(c);
            recompute_slot_occlusion_mt(c);
            wl_seat_check_focus_loss_mt(c);
            if (c->wl_dpy) wl_display_flush_clients(c->wl_dpy);
        }
        break;
    }

    case S3CMD_ATTACH_SLOT:
        /* Legacy rootful compatibility */
        if (attached_fd >= 0 && msg.slot < STAGE3_MAX_SLOTS && msg.slot < STAGE3_MAX_CLIENTS) {
            portal_client_t *cli = &c->clients[msg.slot];
            portal_slot_t *sl = &c->slots[msg.slot];
            cli->active = false;
            clear_client_direct_state_mt(c, cli);
            client_detach_seat_mt(c, cli);
            client_detach_outputs_mt(cli);
            if (cli->wl_client) {
                wl_list_remove(&cli->client_destroy_listener.link);
                wl_client_destroy(cli->wl_client);
                cli->wl_client = NULL;
            }
            slot_detach_all(c, sl);
            if (slot_clear_tombstone_mt(c, sl) && c->wl_dpy) {
                wl_display_flush_clients(c->wl_dpy);
            }
            arm_tombstone_timer_mt(c);
            memset(cli, 0, sizeof(*cli));
            wl_list_init(&cli->outputs);
            wl_list_init(&cli->seats);
            wl_list_init(&cli->pointers);
            wl_list_init(&cli->keyboards);
            wl_list_init(&cli->rel_pointers);
            cli->cursor_x11     = None;
            cli->id             = (int)msg.slot;
            cli->active         = true;
            cli->legacy_rootful = true;
            cli->legacy_slot    = (int)msg.slot;
            cli->ctrl_fd        = fd;

            uint32_t new_epoch = c->next_slot_epoch++;
            if (c->next_slot_epoch == 0u) c->next_slot_epoch = 1u;

            pthread_mutex_lock(&c->lock);
            sl->attached           = true;
            sl->owner_client       = cli;
            sl->epoch              = new_epoch;
            sl->ready_sent         = false;
            sl->req_w              = msg.w ? msg.w : 880;
            sl->req_h              = msg.h ? msg.h : 640;
            sl->win_w              = sl->req_w;
            sl->win_h              = sl->req_h;
            sl->visible            = msg.visible != 0;
            sl->last_mt_visible    = sl->visible;
            sl->ever_shown_content = false;
            sl->has_alpha          = false;
            sl->key_r              = msg.key_r ? msg.key_r : 1;
            sl->key_g              = msg.key_g ? msg.key_g : 2;
            sl->key_b              = msg.key_b ? msg.key_b : (uint8_t)(3 + msg.slot);
            sl->frames_committed   = 0;
            sl->shm_latched        = false;
            sl->shm_lflags         = 0u;
            sl->shm_lz_order       = 0u;
            sl->shm_lclip_count    = 0u;
            sl->shm_lclip_overflow = false;
            pthread_mutex_unlock(&c->lock);

            cli->wl_client = wl_client_create(c->wl_dpy, attached_fd);
            if (cli->wl_client) {
                cli->client_destroy_listener.notify = on_wl_client_destroy;
                wl_client_add_destroy_listener(cli->wl_client, &cli->client_destroy_listener);
                fprintf(stderr, "[win98-compositor] Attached legacy Stage-3 slot %u epoch=%u (%ux%u, chroma=#%02x%02x%02x)\n",
                        msg.slot, (unsigned)new_epoch, sl->req_w, sl->req_h, sl->key_r, sl->key_g, sl->key_b);
                if (msg.req_id != 0u) {
                    send_ctrl_reply_ex(fd, 1, msg.slot, sl->key_r, sl->key_g, sl->key_b,
                                       0u, msg.req_id, new_epoch);
                }
            } else {
                close(attached_fd);
                cli->active = false;
                slot_detach_all(c, sl);
                if (msg.req_id != 0u) {
                    send_ctrl_reply_ex(fd, 0, msg.slot, 0, 0, 0, 0u, msg.req_id, 0u);
                }
            }
            recompute_slot_occlusion_mt(c);
        } else if (attached_fd >= 0) {
            close(attached_fd);
        }
        break;

    case S3CMD_DETACH_SLOT:
        if (attached_fd >= 0) close(attached_fd);
        if (msg.slot < STAGE3_MAX_SLOTS && msg.slot < STAGE3_MAX_CLIENTS) {
            portal_client_t *cli = &c->clients[msg.slot];
            portal_slot_t *sl = &c->slots[msg.slot];
            if (sl->bound_surf) {
                wl_seat_detach_surface_mt(c, sl->bound_surf);
            }
            if (c->manual_lock_slot == (int)msg.slot) {
                c->manual_lock_slot = -1;
                c->manual_rel_lock  = false;
            }
            if (c->portal_rel_slot == (int)msg.slot) {
                set_portal_rel_lock_mt(c, -1);
            }
            if (c->low_lat_hint_slot == (int)msg.slot) {
                set_low_lat_hint_mt(c, -1);
            }
            if (c->direct_mouse_slot == (int)msg.slot) {
                wl_seat_release_ptr_btns_mt(c);
                c->direct_mouse_slot = -1;
            }
            if (c->last_direct_mouse_slot == (int)msg.slot) {
                c->last_direct_mouse_slot = -1;
            }
            fprintf(stderr, "[win98-compositor] Detached legacy Stage-3 slot %u (frames=%llu)\n",
                    msg.slot, (unsigned long long)sl->frames_committed);
            cli->active = false;
            clear_client_direct_state_mt(c, cli);
            client_detach_seat_mt(c, cli);
            client_detach_outputs_mt(cli);
            if (cli->wl_client) {
                wl_list_remove(&cli->client_destroy_listener.link);
                wl_client_destroy(cli->wl_client);
                cli->wl_client = NULL;
            }
            cli->ctrl_fd = -1;
            slot_detach_all(c, sl);
            sync_win98_rel_mode_mt(c);
            recompute_slot_occlusion_mt(c);
            wl_seat_check_focus_loss_mt(c);
            if (c->wl_dpy) wl_display_flush_clients(c->wl_dpy);
        }
        break;

    case S3CMD_SET_RECT:
        if (attached_fd >= 0) close(attached_fd);
        if (msg.slot < STAGE3_MAX_SLOTS) {
            portal_slot_t *sl = &c->slots[msg.slot];
            tomb_prev_refs_t prev_tomb;
            memset(&prev_tomb, 0, sizeof(prev_tomb));
            bool started_tomb = false;
            bool cancel_tomb = false;
            pthread_mutex_lock(&c->lock);
            bool was_vis = sl->visible || (sl->shm_latched && sl->shm_lvis) || sl->last_mt_visible;
            bool now_vis = (msg.visible != 0);
            if (was_vis && !now_vis && sl->has_content && sl->ever_shown_content && !c->shutting_down) {
                slot_start_tombstone_locked(c, sl, &prev_tomb);
                started_tomb = true;
            } else if (now_vis && sl->tomb_active) {
                cancel_tomb = true;
            }
            sl->win_x           = msg.x;
            sl->win_y           = msg.y;
            sl->win_w           = msg.w;
            sl->win_h           = msg.h;
            sl->visible         = now_vis;
            sl->last_mt_visible = now_vis;
            if (now_vis && sl->has_content) {
                sl->ever_shown_content = true;
            }
            if (msg.key_r || msg.key_g || msg.key_b) {
                if (msg.key_r == 1u && msg.key_g == 2u) {
                    sl->key_r = msg.key_r;
                    sl->key_g = msg.key_g;
                    sl->key_b = msg.key_b;
                }
            }
            c->render_dirty = true;
            pthread_cond_signal(&c->cond);
            pthread_mutex_unlock(&c->lock);
            bool rect_flushed = tomb_prev_refs_release_mt(c, &prev_tomb);
            if (cancel_tomb) {
                rect_flushed |= slot_clear_tombstone_mt(c, sl);
            }
            if (rect_flushed && c->wl_dpy) {
                wl_display_flush_clients(c->wl_dpy);
            }
            if (started_tomb || cancel_tomb) {
                arm_tombstone_timer_mt(c);
            }
            recompute_slot_occlusion_mt(c);
            wl_seat_check_focus_loss_mt(c);
        }
        break;

    case S3CMD_RESIZE_SLOT:
        if (attached_fd >= 0) close(attached_fd);
        if (msg.slot < STAGE3_MAX_SLOTS) {
            portal_slot_t *sl = &c->slots[msg.slot];
            sl->req_w = msg.w;
            sl->req_h = msg.h;
            send_xdg_configure(sl, msg.w, msg.h);
        }
        break;

    case S3CMD_MOUSE_LOCK:
        if (attached_fd >= 0) close(attached_fd);
        if (msg.visible == 2u) {
            /* Unlocked fullscreen software-cursor / streaming low-latency present */
            if (msg.slot < STAGE3_MAX_SLOTS) {
                set_low_lat_hint_mt(c, (int)msg.slot);
            }
        } else if (msg.visible == 1u) {
            if (msg.slot < STAGE3_MAX_SLOTS) {
                set_portal_rel_lock_mt(c, (int)msg.slot);
            }
        } else {
            if (c->portal_rel_slot == (int)msg.slot || msg.slot >= STAGE3_MAX_SLOTS) {
                set_portal_rel_lock_mt(c, -1);
            }
            if (c->low_lat_hint_slot == (int)msg.slot || msg.slot >= STAGE3_MAX_SLOTS) {
                set_low_lat_hint_mt(c, -1);
            }
        }
        break;

    case S3CMD_WM_DRAG_HANDOFF:
        if (attached_fd >= 0) close(attached_fd);
        /* Hand off live host pointer + held LMB from native Wayland direct input -> QEMU/Win98
         * ONLY if physical host LMB is still pressed! Release Wayland BTN_LEFT (and any other
         * held Wayland buttons) + leave pointer focus BEFORE activating Win98 drag. */
        if ((c->host_mouse_btns & (1u << 1)) != 0u) {
            if (c->wl_ptr_focus_surf && c->wl_ptr_focus_surf->owner && c->wl_dpy &&
                (c->wl_ptr_btns_down & (1u << 1)) != 0u) {
                uint32_t ser = wl_display_next_serial(c->wl_dpy);
                uint32_t ts  = (uint32_t)now_ms();
                wl_ptr_res_t *pr;
                wl_list_for_each(pr, &c->wl_ptr_focus_surf->owner->pointers, link) {
                    wl_pointer_send_button(pr->res, ser, ts, BTN_LEFT,
                                           WL_POINTER_BUTTON_STATE_RELEASED);
                    if (wl_resource_get_version(pr->res) >= WL_POINTER_FRAME_SINCE_VERSION) {
                        wl_pointer_send_frame(pr->res);
                    }
                }
                c->wl_ptr_btns_down &= ~(1u << 1);
                wl_display_flush_clients(c->wl_dpy);
            }
            wl_seat_release_ptr_btns_mt(c);
            wl_seat_set_pointer_focus(c, NULL, 0.0, 0.0);
            c->direct_wm_drag_active  = true;
            c->direct_mouse_slot      = -1;
            c->direct_mouse_btns      = 0u;
            c->last_direct_mouse_slot = -1;
            c->last_xdnd_edge_ms      = 0ULL;
            c->pending_mouse          = false;
            if (c->mouse_flush_src) {
                g_source_remove(c->mouse_flush_src);
                c->mouse_flush_src = 0;
            }
            c->pending_portal_motion  = false;
            c->pending_portal_rdx     = 0.0;
            c->pending_portal_rdy     = 0.0;
            if (c->portal_mouse_flush_src) {
                g_source_remove(c->portal_mouse_flush_src);
                c->portal_mouse_flush_src = 0;
            }
            qemu_send_mouse_move(c, c->last_host_mx, c->last_host_my);
            qemu_send_mouse_btn(c, 1u, true);
            send_ctrl_reply(fd, 1, msg.slot, 0, 0, 0, msg.req_id);
        } else {
            send_ctrl_reply(fd, 0, msg.slot, 0, 0, 0, msg.req_id);
        }
        break;

    case S3CMD_SET_WIN98_CURSOR: {
        int cur_fd = attached_fd;
        attached_fd = -1;
        if (msg.slot >= STAGE3_WIN98_STD_CURSORS ||
            msg.w < 1u || msg.w > 64u || msg.h < 1u || msg.h > 64u ||
            cur_fd < 0) {
            if (cur_fd >= 0) close(cur_fd);
            send_ctrl_reply(fd, 0, msg.slot, 0, 0, 0, msg.req_id);
            break;
        }
        size_t sz = (size_t)msg.w * (size_t)msg.h * 4u;
        uint32_t *buf = (uint32_t *)malloc(sz);
        if (!buf) {
            close(cur_fd);
            send_ctrl_reply(fd, 0, msg.slot, 0, 0, 0, msg.req_id);
            break;
        }
        size_t got = 0;
        uint8_t *dst = (uint8_t *)buf;
        while (got < sz) {
            ssize_t r = pread(cur_fd, dst + got, sz - got, (off_t)got);
            if (r < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (r == 0) break;
            got += (size_t)r;
        }
        close(cur_fd);
        if (got != sz) {
            free(buf);
            send_ctrl_reply(fd, 0, msg.slot, 0, 0, 0, msg.req_id);
            break;
        }
        unsigned shape = (unsigned)msg.slot;
        int hx = (int)msg.x;
        int hy = (int)msg.y;
        if (hx < 0) hx = 0;
        if (hy < 0) hy = 0;
        if (hx >= (int)msg.w) hx = (int)msg.w - 1;
        if (hy >= (int)msg.h) hy = (int)msg.h - 1;
        free(c->win98_std_cur[shape].argb);
        c->win98_std_cur[shape].argb = buf;
        c->win98_std_cur[shape].w    = (int)msg.w;
        c->win98_std_cur[shape].h    = (int)msg.h;
        c->win98_std_cur[shape].hx   = hx;
        c->win98_std_cur[shape].hy   = hy;
        c->win98_std_cur_loaded_mask |= (1u << shape);
        rebuild_win98_std_cursor_mt(c, shape);
        if (shape == (unsigned)WL_CUR_SHAPE_ARROW) {
            fprintf(stderr, "[win98-compositor] Loaded native Win98 standard cursor shape=%u (%ux%u hot=%d,%d)\n",
                    shape, (unsigned)msg.w, (unsigned)msg.h, hx, hy);
        } else if (!c->logged_win98_std_palette &&
                   c->win98_std_cur_loaded_mask == ((1u << STAGE3_WIN98_STD_CURSORS) - 1u)) {
            c->logged_win98_std_palette = true;
            fprintf(stderr, "[win98-compositor] Native Win98 standard cursor palette complete (%u/%u shapes ready!)\n",
                    (unsigned)STAGE3_WIN98_STD_CURSORS, (unsigned)STAGE3_WIN98_STD_CURSORS);
        }
        send_ctrl_reply(fd, 1, msg.slot, 0, 0, 0, msg.req_id);
        break;
    }

    default:
        if (attached_fd >= 0) close(attached_fd);
        break;
    }

    return G_SOURCE_CONTINUE;
}

static gboolean on_ctrl_accept(gint fd, GIOCondition cond, gpointer user_data) {
    (void)cond;
    compositor_t *c = (compositor_t *)user_data;
    int cfd = accept4(fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (cfd >= 0) {
        g_unix_fd_add(cfd, G_IO_IN | G_IO_HUP | G_IO_ERR, on_ctrl_client_data, c);
    }
    return G_SOURCE_CONTINUE;
}

static bool init_ctrl_socket(compositor_t *c) {
    unlink(c->ctrl_sock_path);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        perror("socket(ctrl)");
        return false;
    }
    struct sockaddr_un un;
    memset(&un, 0, sizeof(un));
    un.sun_family = AF_UNIX;
    snprintf(un.sun_path, sizeof(un.sun_path), "%s", c->ctrl_sock_path);
    if (bind(fd, (struct sockaddr *)&un, sizeof(un)) != 0) {
        perror("bind(ctrl)");
        close(fd);
        return false;
    }
    chmod(c->ctrl_sock_path, 0660);
    if (listen(fd, 16) != 0) {
        perror("listen(ctrl)");
        close(fd);
        return false;
    }
    c->ctrl_srv_fd  = fd;
    c->ctrl_srv_src = g_unix_fd_add(fd, G_IO_IN, on_ctrl_accept, c);
    fprintf(stderr, "[win98-compositor] Stage-3 control socket ready: %s\n", c->ctrl_sock_path);
    return true;
}

/* ============================================================================
 * QEMU D-Bus Display Listener (NEVER Blocks — Unblocks QEMU Immediately!)
 * ============================================================================ */
static const char *k_listener_xml =
    "<node>"
    "  <interface name='org.qemu.Display1.Listener'>"
    "    <method name='Scanout'>"
    "      <arg name='width' type='u' direction='in'/>"
    "      <arg name='height' type='u' direction='in'/>"
    "      <arg name='stride' type='u' direction='in'/>"
    "      <arg name='pixman_format' type='u' direction='in'/>"
    "      <arg name='data' type='ay' direction='in'/>"
    "    </method>"
    "    <method name='Update'>"
    "      <arg name='x' type='i' direction='in'/>"
    "      <arg name='y' type='i' direction='in'/>"
    "      <arg name='width' type='i' direction='in'/>"
    "      <arg name='height' type='i' direction='in'/>"
    "      <arg name='stride' type='u' direction='in'/>"
    "      <arg name='pixman_format' type='u' direction='in'/>"
    "      <arg name='data' type='ay' direction='in'/>"
    "    </method>"
    "    <method name='ScanoutDMABUF'>"
    "      <arg name='dmabuf' type='h' direction='in'/>"
    "      <arg name='width' type='u' direction='in'/>"
    "      <arg name='height' type='u' direction='in'/>"
    "      <arg name='stride' type='u' direction='in'/>"
    "      <arg name='fourcc' type='u' direction='in'/>"
    "      <arg name='modifier' type='t' direction='in'/>"
    "      <arg name='y0_top' type='b' direction='in'/>"
    "    </method>"
    "    <method name='UpdateDMABUF'>"
    "      <arg name='x' type='i' direction='in'/>"
    "      <arg name='y' type='i' direction='in'/>"
    "      <arg name='width' type='i' direction='in'/>"
    "      <arg name='height' type='i' direction='in'/>"
    "    </method>"
    "    <method name='Disable'/>"
    "    <method name='MouseSet'>"
    "      <arg name='x' type='i' direction='in'/>"
    "      <arg name='y' type='i' direction='in'/>"
    "      <arg name='on' type='i' direction='in'/>"
    "    </method>"
    "    <method name='CursorDefine'>"
    "      <arg name='width' type='i' direction='in'/>"
    "      <arg name='height' type='i' direction='in'/>"
    "      <arg name='hot_x' type='i' direction='in'/>"
    "      <arg name='hot_y' type='i' direction='in'/>"
    "      <arg name='data' type='ay' direction='in'/>"
    "    </method>"
    "    <property name='Interfaces' type='as' access='read'/>"
    "  </interface>"
    "  <interface name='org.qemu.Display1.Listener.Unix.ScanoutDMABUF2'>"
    "    <method name='ScanoutDMABUF2'>"
    "      <arg name='dmabuf' type='ah' direction='in'/>"
    "      <arg name='x' type='u' direction='in'/>"
    "      <arg name='y' type='u' direction='in'/>"
    "      <arg name='width' type='u' direction='in'/>"
    "      <arg name='height' type='u' direction='in'/>"
    "      <arg name='offset' type='au' direction='in'/>"
    "      <arg name='stride' type='au' direction='in'/>"
    "      <arg name='num_planes' type='u' direction='in'/>"
    "      <arg name='fourcc' type='u' direction='in'/>"
    "      <arg name='backing_width' type='u' direction='in'/>"
    "      <arg name='backing_height' type='u' direction='in'/>"
    "      <arg name='modifier' type='t' direction='in'/>"
    "      <arg name='y0_top' type='b' direction='in'/>"
    "    </method>"
    "  </interface>"
    "</node>";

static void stage_pixman_rect(compositor_t *c, int x, int y, int w, int h,
                              uint32_t stride, const uint8_t *src, size_t src_len, bool full_alloc) {
    if (w <= 0 || h <= 0 || !src) return;
    if ((size_t)h * (size_t)stride > src_len) return;

    pthread_mutex_lock(&c->lock);
    if (full_alloc) {
        if (c->pixman_w != (uint32_t)w || c->pixman_h != (uint32_t)h || !c->pixman_rgba) {
            free(c->pixman_rgba);
            c->pixman_rgba = (uint8_t *)malloc((size_t)w * (size_t)h * 4u);
            c->pixman_w = (uint32_t)w;
            c->pixman_h = (uint32_t)h;
        }
        if (c->pixman_rgba) {
            for (int row = 0; row < h; row++) {
                const uint8_t *sr = src + (size_t)row * (size_t)stride;
                uint8_t *dr = c->pixman_rgba + (size_t)row * (size_t)w * 4u;
                for (int col = 0; col < w; col++) {
                    dr[col * 4 + 0] = sr[col * 4 + 2];
                    dr[col * 4 + 1] = sr[col * 4 + 1];
                    dr[col * 4 + 2] = sr[col * 4 + 0];
                    dr[col * 4 + 3] = 255;
                }
            }
            c->pixman_full_dirty = true;
            c->pixman_rect_dirty = false;
            c->win98_w = (uint32_t)w;
            c->win98_h = (uint32_t)h;
            c->last_w98_upd_ms = now_ms();
            c->render_dirty = true;
            pthread_cond_signal(&c->cond);
        }
    } else if (c->pixman_rgba && x >= 0 && y >= 0 &&
               (uint32_t)(x + w) <= c->pixman_w && (uint32_t)(y + h) <= c->pixman_h) {
        for (int row = 0; row < h; row++) {
            const uint8_t *sr = src + (size_t)row * (size_t)stride;
            uint8_t *dr = c->pixman_rgba + ((size_t)(y + row) * (size_t)c->pixman_w + (size_t)x) * 4u;
            for (int col = 0; col < w; col++) {
                dr[col * 4 + 0] = sr[col * 4 + 2];
                dr[col * 4 + 1] = sr[col * 4 + 1];
                dr[col * 4 + 2] = sr[col * 4 + 0];
                dr[col * 4 + 3] = 255;
            }
        }
        if (!c->pixman_rect_dirty) {
            c->pixman_dx0 = x; c->pixman_dy0 = y;
            c->pixman_dx1 = x + w; c->pixman_dy1 = y + h;
            c->pixman_rect_dirty = true;
        } else {
            if (x < c->pixman_dx0) c->pixman_dx0 = x;
            if (y < c->pixman_dy0) c->pixman_dy0 = y;
            if (x + w > c->pixman_dx1) c->pixman_dx1 = x + w;
            if (y + h > c->pixman_dy1) c->pixman_dy1 = y + h;
        }
        c->win98_updates++;
        c->win98_updates_stats++;
        c->last_w98_upd_ms = now_ms();
        c->render_dirty = true;
        pthread_cond_signal(&c->cond);
    }
    pthread_mutex_unlock(&c->lock);
    sweep_expired_tombstones_mt(c);
    arm_w98_shm_recheck_timer_mt(c);
}

static uint64_t gl_cur_hash_argb(const uint8_t *src, int w, int h, int stride_bytes,
                                 bool src_premul, bool is_xrgb) {
    uint64_t hv = 14695981039346656037ULL;
    uint32_t meta = ((uint32_t)w & 0xFFFFu) | (((uint32_t)h & 0xFFFFu) << 16);
    hv ^= (uint64_t)meta;         hv *= 1099511628211ULL;
    hv ^= (uint64_t)(src_premul ? 1u : 0u) | ((uint64_t)(is_xrgb ? 2u : 0u));
    hv *= 1099511628211ULL;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = src + (size_t)y * (size_t)stride_bytes;
        for (int x = 0; x < w; x++) {
            uint32_t px = 0;
            memcpy(&px, row + (size_t)x * 4u, 4u);
            if (is_xrgb) px |= 0xFF000000u;
            hv ^= (uint64_t)px;
            hv *= 1099511628211ULL;
        }
    }
    return hv ? hv : 1ULL;
}

static void publish_gl_cursor_mt(compositor_t *c, bool visible,
                                 const uint8_t *src_argb, int w, int h, int stride_bytes,
                                 int hx, int hy, bool src_premul, bool is_xrgb, bool scale_guest) {
    if (!c->use_gl_cursor) return;

    bool eff_vis = visible && c->gl_cur_in_win &&
                   src_argb != NULL && w > 0 && h > 0 && w <= 256 && h <= 256 &&
                   stride_bytes >= w * 4;
    if (!eff_vis) {
        if (!c->gl_cur_visible_mt) return;
        c->gl_cur_visible_mt = false;
        pthread_mutex_lock(&c->lock);
        c->gl_cur_visible = false;
        c->render_dirty   = true;
        if (!c->in_swap) pthread_cond_signal(&c->cond);
        pthread_mutex_unlock(&c->lock);
        return;
    }

    if (hx < 0) hx = 0;
    if (hy < 0) hy = 0;
    if (hx >= w) hx = w - 1;
    if (hy >= h) hy = h - 1;

    uint64_t hv = gl_cur_hash_argb(src_argb, w, h, stride_bytes, src_premul, is_xrgb);
    bool same_bmp = (c->gl_cur_hash_mt == hv &&
                     c->gl_cur_w_mt == w &&
                     c->gl_cur_h_mt == h);
    if (same_bmp) {
        if (c->gl_cur_visible_mt &&
            c->gl_cur_hx_mt == hx &&
            c->gl_cur_hy_mt == hy &&
            c->gl_cur_scale_mt == scale_guest) {
            return;
        }
        c->gl_cur_visible_mt = true;
        c->gl_cur_hx_mt      = hx;
        c->gl_cur_hy_mt      = hy;
        c->gl_cur_scale_mt   = scale_guest;
        pthread_mutex_lock(&c->lock);
        c->gl_cur_visible     = true;
        c->gl_cur_hx          = hx;
        c->gl_cur_hy          = hy;
        c->gl_cur_scale_guest = scale_guest;
        c->render_dirty       = true;
        if (!c->in_swap) pthread_cond_signal(&c->cond);
        pthread_mutex_unlock(&c->lock);
        return;
    }

    size_t sz = (size_t)w * (size_t)h * 4u;
    uint8_t *rgba = (uint8_t *)malloc(sz);
    if (!rgba) return;

    /* Convert little-endian 0xAARRGGBB ([B,G,R,A]) -> GL_RGBA premultiplied ([R,G,B,A]) */
    for (int y = 0; y < h; y++) {
        const uint8_t *srow = src_argb + (size_t)y * (size_t)stride_bytes;
        uint8_t *drow = rgba + (size_t)y * (size_t)w * 4u;
        for (int x = 0; x < w; x++) {
            uint32_t px = 0;
            memcpy(&px, srow + (size_t)x * 4u, 4u);
            uint32_t a = is_xrgb ? 0xFFu : ((px >> 24) & 0xFFu);
            uint32_t r = (px >> 16) & 0xFFu;
            uint32_t g = (px >>  8) & 0xFFu;
            uint32_t b =  px        & 0xFFu;
            if (a == 0u) {
                r = g = b = 0u;
            } else if (!src_premul && a < 255u) {
                r = (r * a + 127u) / 255u;
                g = (g * a + 127u) / 255u;
                b = (b * a + 127u) / 255u;
            }
            drow[x * 4 + 0] = (uint8_t)r;
            drow[x * 4 + 1] = (uint8_t)g;
            drow[x * 4 + 2] = (uint8_t)b;
            drow[x * 4 + 3] = (uint8_t)a;
        }
    }

    uint8_t *old_buf = NULL;
    pthread_mutex_lock(&c->lock);
    old_buf               = c->gl_cur_rgba;
    c->gl_cur_rgba        = rgba;
    c->gl_cur_rgba_cap    = sz;
    c->gl_cur_w           = w;
    c->gl_cur_h           = h;
    c->gl_cur_hx          = hx;
    c->gl_cur_hy          = hy;
    c->gl_cur_scale_guest = scale_guest;
    c->gl_cur_visible     = true;
    c->gl_cur_tex_gen++;
    c->render_dirty       = true;
    if (!c->in_swap) pthread_cond_signal(&c->cond);
    pthread_mutex_unlock(&c->lock);
    free(old_buf);

    c->gl_cur_visible_mt = true;
    c->gl_cur_hash_mt    = hv;
    c->gl_cur_w_mt       = w;
    c->gl_cur_h_mt       = h;
    c->gl_cur_hx_mt      = hx;
    c->gl_cur_hy_mt      = hy;
    c->gl_cur_scale_mt   = scale_guest;
}

static void update_gl_cursor_pos_mt(compositor_t *c, int x, int y) {
    int prev_x = __atomic_load_n(&c->gl_cur_x, __ATOMIC_RELAXED);
    int prev_y = __atomic_load_n(&c->gl_cur_y, __ATOMIC_RELAXED);
    __atomic_store_n(&c->gl_cur_x, x, __ATOMIC_RELEASE);
    __atomic_store_n(&c->gl_cur_y, y, __ATOMIC_RELEASE);
    if (c->use_gl_cursor && c->gl_cur_visible_mt && c->gl_cur_in_win &&
        (x != prev_x || y != prev_y)) {
        pthread_mutex_lock(&c->lock);
        c->render_dirty = true;
        if (!c->in_swap && !c->in_late_latch) pthread_cond_signal(&c->cond);
        pthread_mutex_unlock(&c->lock);
    }
}

static void sync_gl_cursor_pos_from_x11_mt(compositor_t *c) {
    if (!c->use_gl_cursor || !c->xdpy || !c->xwin) return;
    Window q_root = None, q_child = None;
    int q_rx = 0, q_ry = 0, q_wx = 0, q_wy = 0;
    unsigned int q_mask = 0;
    if (XQueryPointer(c->xdpy, c->xwin, &q_root, &q_child,
                      &q_rx, &q_ry, &q_wx, &q_wy, &q_mask)) {
        c->last_host_mx = q_wx;
        c->last_host_my = q_wy;
        if (c->fullscreen || (q_wx >= 0 && q_wy >= 0 && q_wx < c->win_w && q_wy < c->win_h)) {
            c->gl_cur_in_win = true;
        }
        update_gl_cursor_pos_mt(c, q_wx, q_wy);
    }
}

static void apply_active_host_cursor_mt(compositor_t *c) {
    if (c->shutting_down || !c->xdpy || !c->xwin) return;
    Cursor want = None;
    bool   gl_resolved = false;

    if (c->pointer_grabbed || wl_get_locked_surf_mt(c) != NULL || c->win98_rel_active) {
        want = c->invis_cursor;
        publish_gl_cursor_mt(c, false, NULL, 0, 0, 0, 0, 0, false, false, false);
        gl_resolved = true;
    } else if (c->wl_ptr_focus_surf != NULL && c->wl_ptr_focus_surf->owner != NULL) {
        portal_client_t *cli = c->wl_ptr_focus_surf->owner;
        cli->cursor_blank = false;
        if (cli->cursor_has_set) {
            if (cli->cursor_hidden) {
                want = c->invis_cursor;
                publish_gl_cursor_mt(c, false, NULL, 0, 0, 0, 0, 0, false, false, false);
                gl_resolved = true;
            } else if (cli->cursor_surf && cli->cursor_surf->cursor_rgba &&
                       cli->cursor_surf->cursor_w > 0 && cli->cursor_surf->cursor_h > 0) {
                wl_surf_state_t *sf = cli->cursor_surf;
                uint64_t chash = 0ULL;
                int std_shape = c->cursor_classifier
                    ? wl_cursor_std_classify(c->cursor_classifier,
                                             (const uint8_t *)sf->cursor_rgba,
                                             sf->cursor_w, sf->cursor_h, sf->cursor_stride,
                                             cli->cursor_hx, cli->cursor_hy,
                                             sf->cursor_is_xrgb, &chash)
                    : WL_CUR_SHAPE_CUSTOM;
                if (std_shape == WL_CUR_SHAPE_NONE) {
                    cli->cursor_blank = true;
                    want = c->invis_cursor;
                    publish_gl_cursor_mt(c, false, NULL, 0, 0, 0, 0, 0, false, false, false);
                    gl_resolved = true;
                } else if (std_shape >= 0 && std_shape < (int)STAGE3_WIN98_STD_CURSORS) {
                    if (c->use_gl_cursor && c->win98_std_cur[std_shape].argb != NULL &&
                        c->win98_std_cur[std_shape].w > 0 && c->win98_std_cur[std_shape].h > 0) {
                        publish_gl_cursor_mt(c, true,
                                             (const uint8_t *)c->win98_std_cur[std_shape].argb,
                                             c->win98_std_cur[std_shape].w,
                                             c->win98_std_cur[std_shape].h,
                                             c->win98_std_cur[std_shape].w * 4,
                                             c->win98_std_cur[std_shape].hx,
                                             c->win98_std_cur[std_shape].hy,
                                             true, false, true);
                        gl_resolved = true;
                    } else if (!c->use_gl_cursor) {
                        want = (c->win98_std_cur[std_shape].x11_cur != None)
                               ? c->win98_std_cur[std_shape].x11_cur
                               : ((c->cursor_shown && c->guest_cursor != None) ? c->guest_cursor : c->invis_cursor);
                    }
                } else {
                    bool seen = false;
                    for (int k = 0; k < c->logged_custom_cur_n; k++) {
                        if (c->logged_custom_cur_hashes[k] == chash) {
                            seen = true;
                            break;
                        }
                    }
                    if (!seen && c->logged_custom_cur_n < 32) {
                        c->logged_custom_cur_hashes[c->logged_custom_cur_n++] = chash;
                        fprintf(stderr, "[win98-compositor] Custom Wayland cursor: %dx%d hot=(%d,%d) hash=0x%016llx\n",
                                sf->cursor_w, sf->cursor_h, cli->cursor_hx, cli->cursor_hy,
                                (unsigned long long)chash);
                    }
                    if (c->use_gl_cursor) {
                        publish_gl_cursor_mt(c, true,
                                             (const uint8_t *)sf->cursor_rgba,
                                             sf->cursor_w, sf->cursor_h, sf->cursor_stride,
                                             cli->cursor_hx, cli->cursor_hy,
                                             true, sf->cursor_is_xrgb, false);
                        gl_resolved = true;
                    } else {
                        cli->cursor_x11 = c->cursor_cache
                            ? wl_cursor_cache_get(c->cursor_cache,
                                                  sf->cursor_rgba,
                                                  sf->cursor_w, sf->cursor_h,
                                                  sf->cursor_stride,
                                                  cli->cursor_hx, cli->cursor_hy,
                                                  sf->cursor_is_xrgb)
                            : None;
                        if (cli->cursor_x11 != None) {
                            want = cli->cursor_x11;
                        } else {
                            want = (c->cursor_shown && c->guest_cursor != None) ? c->guest_cursor : c->invis_cursor;
                        }
                    }
                }
            }
        }
    }

    if (c->use_gl_cursor) {
        if (!gl_resolved) {
            if (c->cursor_shown && c->cursor_has_shape && c->cursor_argb != NULL &&
                c->cursor_w > 0 && c->cursor_h > 0) {
                publish_gl_cursor_mt(c, true,
                                     c->cursor_argb, c->cursor_w, c->cursor_h, c->cursor_w * 4,
                                     c->cursor_hx, c->cursor_hy,
                                     false, false, true);
            } else {
                publish_gl_cursor_mt(c, false, NULL, 0, 0, 0, 0, 0, false, false, false);
            }
        }
        want = c->invis_cursor;
    } else if (want == None) {
        want = (c->cursor_shown && c->guest_cursor != None) ? c->guest_cursor : c->invis_cursor;
    }

    if (want != None && want != c->applied_x11_cursor) {
        XDefineCursor(c->xdpy, c->xwin, want);
        XFlush(c->xdpy);
        c->applied_x11_cursor = want;
    }
    update_low_latency_present_mt(c);
}

static void rebuild_win98_std_cursor_mt(compositor_t *c, unsigned shape) {
    if (c->shutting_down || !c->xdpy || shape >= STAGE3_WIN98_STD_CURSORS) return;
    if (!c->win98_std_cur[shape].argb ||
        c->win98_std_cur[shape].w <= 0 || c->win98_std_cur[shape].h <= 0) {
        return;
    }
    if (c->use_gl_cursor) {
        apply_active_host_cursor_mt(c);
        return;
    }

    pthread_mutex_lock(&c->lock);
    int win_w = c->win_w, win_h = c->win_h;
    uint32_t gw = c->win98_w, gh = c->win98_h;
    pthread_mutex_unlock(&c->lock);

    int vpx = 0, vpy = 0, vpw = win_w, vph = win_h;
    if (gw > 0u && gh > 0u && win_w > 0 && win_h > 0) {
        compute_viewport_dims(win_w, win_h, (int)gw, (int)gh, &vpx, &vpy, &vpw, &vph);
    }

    double sx = (gw > 0u && vpw > 0) ? ((double)vpw / (double)gw) : 1.0;
    double sy = (gh > 0u && vph > 0) ? ((double)vph / (double)gh) : 1.0;
    int cw = c->win98_std_cur[shape].w;
    int ch = c->win98_std_cur[shape].h;
    int hx = c->win98_std_cur[shape].hx;
    int hy = c->win98_std_cur[shape].hy;
    int dw = cw, dh = ch, dhx = hx, dhy = hy;
    if (sx < 0.98 || sx > 1.02 || sy < 0.98 || sy > 1.02) {
        dw  = (int)(cw * sx + 0.5);
        dh  = (int)(ch * sy + 0.5);
        dhx = (int)(hx * sx + 0.5);
        dhy = (int)(hy * sy + 0.5);
        if (dw < 8) dw = 8;
        if (dh < 8) dh = 8;
        if (dw > 128) dw = 128;
        if (dh > 128) dh = 128;
    }
    if (dhx < 0) dhx = 0;
    if (dhy < 0) dhy = 0;
    if (dhx >= dw) dhx = dw - 1;
    if (dhy >= dh) dhy = dh - 1;

    const uint32_t *src = c->win98_std_cur[shape].argb;
    uint32_t *scaled = NULL;
    if (dw != cw || dh != ch) {
        scaled = (uint32_t *)malloc((size_t)dw * (size_t)dh * 4u);
        if (!scaled) return;
        for (int y = 0; y < dh; y++) {
            int sy_i = (y * ch) / dh;
            if (sy_i >= ch) sy_i = ch - 1;
            for (int x = 0; x < dw; x++) {
                int sx_i = (x * cw) / dw;
                if (sx_i >= cw) sx_i = cw - 1;
                scaled[y * dw + x] = src[sy_i * cw + sx_i];
            }
        }
    }

    Cursor cur = wl_cursor_create_xrender_argb(c->xdpy, DefaultRootWindow(c->xdpy),
                                               scaled ? scaled : src, dw, dh, dhx, dhy);
    free(scaled);

    if (cur != None) {
        Cursor old = c->win98_std_cur[shape].x11_cur;
        c->win98_std_cur[shape].x11_cur   = cur;
        c->win98_std_cur[shape].scaled_vw = vpw;
        c->win98_std_cur[shape].scaled_vh = vph;
        c->win98_std_cur[shape].scaled_gw = gw;
        c->win98_std_cur[shape].scaled_gh = gh;
        if (old != None && c->applied_x11_cursor == old) {
            c->applied_x11_cursor = None;
        }
        apply_active_host_cursor_mt(c);
        if (old != None) {
            XFreeCursor(c->xdpy, old);
        }
    }
}

static void rebuild_all_win98_std_cursors_mt(compositor_t *c) {
    if (c->use_gl_cursor) return;
    if (c->shutting_down || !c->xdpy || c->win98_std_cur_loaded_mask == 0u) return;

    pthread_mutex_lock(&c->lock);
    int win_w = c->win_w, win_h = c->win_h;
    uint32_t gw = c->win98_w, gh = c->win98_h;
    pthread_mutex_unlock(&c->lock);

    int vpx = 0, vpy = 0, vpw = win_w, vph = win_h;
    if (gw > 0u && gh > 0u && win_w > 0 && win_h > 0) {
        compute_viewport_dims(win_w, win_h, (int)gw, (int)gh, &vpx, &vpy, &vpw, &vph);
    }
    for (unsigned i = 0; i < STAGE3_WIN98_STD_CURSORS; i++) {
        if (c->win98_std_cur[i].argb != NULL &&
            (c->win98_std_cur[i].x11_cur == None ||
             vpw != c->win98_std_cur[i].scaled_vw ||
             vph != c->win98_std_cur[i].scaled_vh ||
             gw  != c->win98_std_cur[i].scaled_gw ||
             gh  != c->win98_std_cur[i].scaled_gh)) {
            rebuild_win98_std_cursor_mt(c, i);
        }
    }
}

static void rebuild_x11_cursor_mt(compositor_t *c) {
    if (!c->xdpy || !c->xwin) return;
    if (c->use_gl_cursor) {
        c->cursor_has_shape = (c->cursor_argb != NULL && c->cursor_w > 0 && c->cursor_h > 0);
        apply_active_host_cursor_mt(c);
        return;
    }

    pthread_mutex_lock(&c->lock);
    int cw = c->cursor_w, ch = c->cursor_h;
    int hx = c->cursor_hx, hy = c->cursor_hy;
    int win_w = c->win_w, win_h = c->win_h;
    uint32_t gw = c->win98_w, gh = c->win98_h;
    if (!c->cursor_argb || cw <= 0 || ch <= 0 || cw > 256 || ch > 256) {
        pthread_mutex_unlock(&c->lock);
        return;
    }
    size_t src_sz = (size_t)cw * (size_t)ch * 4u;
    uint32_t *src = (uint32_t *)malloc(src_sz);
    if (src) memcpy(src, c->cursor_argb, src_sz);
    pthread_mutex_unlock(&c->lock);
    if (!src) return;

    int vpx = 0, vpy = 0, vpw = win_w, vph = win_h;
    if (gw > 0 && gh > 0 && win_w > 0 && win_h > 0) {
        compute_viewport_dims(win_w, win_h, (int)gw, (int)gh, &vpx, &vpy, &vpw, &vph);
    }

    double sx = (gw > 0 && vpw > 0) ? ((double)vpw / (double)gw) : 1.0;
    double sy = (gh > 0 && vph > 0) ? ((double)vph / (double)gh) : 1.0;
    int dw = cw, dh = ch, dhx = hx, dhy = hy;
    if (sx < 0.98 || sx > 1.02 || sy < 0.98 || sy > 1.02) {
        dw  = (int)(cw * sx + 0.5);
        dh  = (int)(ch * sy + 0.5);
        dhx = (int)(hx * sx + 0.5);
        dhy = (int)(hy * sy + 0.5);
        if (dw < 8) dw = 8;
        if (dh < 8) dh = 8;
        if (dw > 128) dw = 128;
        if (dh > 128) dh = 128;
    }
    if (dhx < 0) dhx = 0;
    if (dhy < 0) dhy = 0;
    if (dhx >= dw) dhx = dw - 1;
    if (dhy >= dh) dhy = dh - 1;

    uint32_t *premul = (uint32_t *)malloc((size_t)dw * (size_t)dh * 4u);
    if (!premul) {
        free(src);
        return;
    }

    for (int y = 0; y < dh; y++) {
        int sy_i = (dh == ch) ? y : ((y * ch) / dh);
        if (sy_i >= ch) sy_i = ch - 1;
        for (int x = 0; x < dw; x++) {
            int sx_i = (dw == cw) ? x : ((x * cw) / dw);
            if (sx_i >= cw) sx_i = cw - 1;
            uint32_t px = src[sy_i * cw + sx_i];
            uint32_t a = (px >> 24) & 0xFFu;
            if (a == 0u) {
                premul[y * dw + x] = 0u;
            } else if (a == 255u) {
                premul[y * dw + x] = px;
            } else {
                uint32_t r = (((px >> 16) & 0xFFu) * a + 127u) / 255u;
                uint32_t g = (((px >>  8) & 0xFFu) * a + 127u) / 255u;
                uint32_t b = (( px        & 0xFFu) * a + 127u) / 255u;
                premul[y * dw + x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        }
    }
    free(src);

    XRenderPictFormat *fmt = XRenderFindStandardFormat(c->xdpy, PictStandardARGB32);
    if (!fmt) {
        free(premul);
        return;
    }

    Pixmap pm = XCreatePixmap(c->xdpy, c->xwin, (unsigned)dw, (unsigned)dh, 32);
    GC gc = XCreateGC(c->xdpy, pm, 0, NULL);
    XImage *xim = XCreateImage(c->xdpy, NULL, 32, ZPixmap, 0, (char *)premul,
                               (unsigned)dw, (unsigned)dh, 32, dw * 4);
    if (xim) {
        xim->byte_order = LSBFirst;
        XPutImage(c->xdpy, pm, gc, xim, 0, 0, 0, 0, (unsigned)dw, (unsigned)dh);
        xim->data = NULL;
        XDestroyImage(xim);
    }
    free(premul);
    XFreeGC(c->xdpy, gc);

    Picture pic = XRenderCreatePicture(c->xdpy, pm, fmt, 0, NULL);
    Cursor cur = XRenderCreateCursor(c->xdpy, pic, (unsigned)dhx, (unsigned)dhy);
    XRenderFreePicture(c->xdpy, pic);
    XFreePixmap(c->xdpy, pm);

    if (cur != None) {
        Cursor old = c->guest_cursor;
        if (old != None && c->applied_x11_cursor == old) {
            c->applied_x11_cursor = None;
        }
        c->guest_cursor     = cur;
        c->cursor_has_shape = true;
        c->cursor_scaled_vw = vpw;
        c->cursor_scaled_vh = vph;
        c->cursor_scaled_gw = gw;
        c->cursor_scaled_gh = gh;
        apply_active_host_cursor_mt(c);
        if (old != None) XFreeCursor(c->xdpy, old);
    }
    rebuild_all_win98_std_cursors_mt(c);
}

/* ============================================================================
 * Host Physical Monitor XRandR Mode & Highest-Refresh-Rate Sync (#7)
 * ============================================================================ */
static double xrandr_mode_hz(const XRRModeInfo *mi) {
    if (!mi || mi->hTotal == 0 || mi->vTotal == 0) return 60.0;
    double denom = (double)mi->hTotal * (double)mi->vTotal;
    if (mi->modeFlags & RR_DoubleScan) denom *= 2.0;
    if (mi->modeFlags & RR_Interlace)  denom *= 0.5;
    if (denom <= 0.0) return 60.0;
    return (double)mi->dotClock / denom;
}

static const XRRModeInfo *xrandr_find_mode_info(XRRScreenResources *res, RRMode id) {
    for (int i = 0; i < res->nmode; i++) {
        if (res->modes[i].id == id) return &res->modes[i];
    }
    return NULL;
}

static void init_xrandr_mt(compositor_t *c) {
    int ev_base = 0, err_base = 0;
    if (!c->xdpy || !c->fullscreen || !c->sync_host_mode) return;
    if (!XRRQueryExtension(c->xdpy, &ev_base, &err_base)) return;

    int scr = DefaultScreen(c->xdpy);
    Window root = RootWindow(c->xdpy, scr);
    XRRScreenResources *res = XRRGetScreenResourcesCurrent(c->xdpy, root);
    if (!res) return;

    RROutput primary = XRRGetOutputPrimary(c->xdpy, root);
    RROutput chosen = None;
    for (int pass = 0; pass < 2 && chosen == None; pass++) {
        for (int i = 0; i < res->noutput; i++) {
            RROutput out = res->outputs[i];
            if (pass == 0 && primary != None && out != primary) continue;
            XRROutputInfo *oi = XRRGetOutputInfo(c->xdpy, res, out);
            if (!oi) continue;
            if (oi->connection == RR_Connected && oi->crtc != None) {
                XRRCrtcInfo *ci = XRRGetCrtcInfo(c->xdpy, res, oi->crtc);
                if (ci && ci->mode != None) {
                    const XRRModeInfo *mi = xrandr_find_mode_info(res, ci->mode);
                    chosen = out;
                    c->rr_output      = out;
                    c->rr_crtc        = oi->crtc;
                    c->rr_native_mode = ci->mode;
                    c->rr_cur_mode    = ci->mode;
                    c->rr_native_w    = mi ? (uint32_t)mi->width  : (uint32_t)ci->width;
                    c->rr_native_h    = mi ? (uint32_t)mi->height : (uint32_t)ci->height;
                    c->rr_native_hz   = mi ? xrandr_mode_hz(mi) : 60.0;
                    c->rr_cur_w       = c->rr_native_w;
                    c->rr_cur_h       = c->rr_native_h;
                    c->rr_cur_hz      = c->rr_native_hz;
                    c->rr_mm_w        = (oi->mm_width > 0)
                                        ? (int)oi->mm_width
                                        : (int)llround((double)c->rr_native_w * 25.4 / 96.0);
                    c->rr_mm_h        = (oi->mm_height > 0)
                                        ? (int)oi->mm_height
                                        : (int)llround((double)c->rr_native_h * 25.4 / 96.0);
                    snprintf(c->rr_output_name, sizeof(c->rr_output_name), "%s",
                             oi->name ? oi->name : "output0");
                    c->rr_ready = true;
                }
                if (ci) XRRFreeCrtcInfo(ci);
            }
            XRRFreeOutputInfo(oi);
            if (chosen != None) break;
        }
    }
    XRRFreeScreenResources(res);

    if (c->rr_ready) {
        pthread_mutex_lock(&c->lock);
        c->monitor_period_us = (c->rr_cur_hz > 10.0)
                               ? (uint64_t)(1000000.0 / c->rr_cur_hz + 0.5)
                               : 16667ULL;
        pthread_mutex_unlock(&c->lock);
        if (c->rr_max_hz > 0.0) {
            fprintf(stderr, "[win98-compositor] Host XRandR monitor: %s native %ux%u @ %.2f Hz (auto-sync ON, max %.0f Hz!)\n",
                    c->rr_output_name, c->rr_native_w, c->rr_native_h, c->rr_native_hz, c->rr_max_hz);
        } else {
            fprintf(stderr, "[win98-compositor] Host XRandR monitor: %s native %ux%u @ %.2f Hz (auto-sync ON!)\n",
                    c->rr_output_name, c->rr_native_w, c->rr_native_h, c->rr_native_hz);
        }
    }
}

static bool xrandr_apply_mode_mt(compositor_t *c, XRRScreenResources *res,
                                 RRMode target_mode, uint32_t tw, uint32_t th, double thz) {
    if (!c->rr_ready || target_mode == None || target_mode == c->rr_cur_mode) return true;

    int scr = DefaultScreen(c->xdpy);
    Window root = RootWindow(c->xdpy, scr);
    XRRCrtcInfo *ci = XRRGetCrtcInfo(c->xdpy, res, c->rr_crtc);
    if (!ci) return false;

    /* Query live root screen geometry from X server (DisplayWidth/Height stays stale!) */
    Window dummy_root = None;
    int rx = 0, ry = 0;
    unsigned int cur_w = c->rr_cur_w, cur_h = c->rr_cur_h, bw = 0, depth = 0;
    (void)XGetGeometry(c->xdpy, root, &dummy_root, &rx, &ry, &cur_w, &cur_h, &bw, &depth);

    uint32_t max_w = (tw > cur_w) ? tw : cur_w;
    uint32_t max_h = (th > cur_h) ? th : cur_h;

    XGrabServer(c->xdpy);
    if (max_w > cur_w || max_h > cur_h) {
        XRRSetScreenSize(c->xdpy, root, (int)max_w, (int)max_h, c->rr_mm_w, c->rr_mm_h);
    }
    Status st = XRRSetCrtcConfig(c->xdpy, res, c->rr_crtc, CurrentTime,
                                 0, 0, target_mode, ci->rotation,
                                 ci->outputs, ci->noutput);
    if (st == RRSetConfigSuccess && (tw < max_w || th < max_h)) {
        XRRSetScreenSize(c->xdpy, root, (int)tw, (int)th, c->rr_mm_w, c->rr_mm_h);
    }
    XUngrabServer(c->xdpy);
    XRRFreeCrtcInfo(ci);

    if (st != RRSetConfigSuccess) {
        fprintf(stderr, "[win98-compositor] WARN: XRRSetCrtcConfig(%ux%u @ %.2f Hz) failed (st=%d)\n",
                tw, th, thz, (int)st);
        return false;
    }

    c->rr_cur_mode = target_mode;
    c->rr_cur_w    = tw;
    c->rr_cur_h    = th;
    c->rr_cur_hz   = thz;

    XMoveResizeWindow(c->xdpy, c->xwin, 0, 0, (unsigned)tw, (unsigned)th);
    if (c->fullscreen) {
        XRaiseWindow(c->xdpy, c->xwin);
        XSetInputFocus(c->xdpy, c->xwin, RevertToParent, CurrentTime);
        c->has_focus = true;
    }
    XSync(c->xdpy, False);

    pthread_mutex_lock(&c->lock);
    c->win_w = (int)tw;
    c->win_h = (int)th;
    c->monitor_period_us = (thz > 10.0) ? (uint64_t)(1000000.0 / thz + 0.5) : 16667ULL;
    c->render_dirty = true;
    pthread_cond_signal(&c->cond);
    pthread_mutex_unlock(&c->lock);
    broadcast_wl_output_mode(c, 0u, 0u);
    rebuild_all_win98_std_cursors_mt(c);
    return true;
}

static bool xrandr_sync_guest_mode_mt(compositor_t *c, uint32_t gw, uint32_t gh) {
    if (!c->rr_ready || !c->sync_host_mode || !c->fullscreen) return false;
    if (gw < 640u || gh < 480u) return false;

    int scr = DefaultScreen(c->xdpy);
    Window root = RootWindow(c->xdpy, scr);
    XRRScreenResources *res = XRRGetScreenResourcesCurrent(c->xdpy, root);
    if (!res) return false;

    XRROutputInfo *oi = XRRGetOutputInfo(c->xdpy, res, c->rr_output);
    if (!oi) {
        XRRFreeScreenResources(res);
        return false;
    }

    RRMode best_mode = None;
    double best_hz = 0.0;
    /* When uncapped (rr_max_hz == 0), never exceed the monitor's own native preferred refresh
     * rate so 60 Hz LCDs/TVs/capture cards are never pushed to legacy EDID 75 Hz VESA modes! */
    double eff_max_hz = (c->rr_max_hz > 0.0) ? c->rr_max_hz : c->rr_native_hz;
    for (int i = 0; i < oi->nmode; i++) {
        const XRRModeInfo *mi = xrandr_find_mode_info(res, oi->modes[i]);
        if (!mi) continue;
        if (mi->width != gw || mi->height != gh) continue;
        if (mi->modeFlags & (RR_Interlace | RR_DoubleScan)) continue;
        double hz = xrandr_mode_hz(mi);
        /* Refresh-rate cap (+1.0 Hz tolerance for 60.02/60.32 Hz VESA modes) */
        if (eff_max_hz > 0.0 && hz > eff_max_hz + 1.0) continue;
        if (best_mode == None || hz > best_hz + 0.05) {
            best_mode = mi->id;
            best_hz   = hz;
        }
    }
    XRRFreeOutputInfo(oi);

    bool broadcasted = false;
    if (best_mode != None) {
        if (best_mode != c->rr_cur_mode) {
            if (xrandr_apply_mode_mt(c, res, best_mode, gw, gh, best_hz)) {
                fprintf(stderr, "[win98-compositor] Host XRandR synced -> %ux%u @ %.2f Hz (native 1:1!)\n",
                        gw, gh, best_hz);
                broadcasted = true;
            }
        }
    } else if (c->rr_cur_mode != c->rr_native_mode) {
        if (xrandr_apply_mode_mt(c, res, c->rr_native_mode, c->rr_native_w, c->rr_native_h, c->rr_native_hz)) {
            fprintf(stderr, "[win98-compositor] Guest %ux%u -> GPU scaling on native %ux%u @ %.2f Hz\n",
                    gw, gh, c->rr_native_w, c->rr_native_h, c->rr_native_hz);
            broadcasted = true;
        }
    }

    XRRFreeScreenResources(res);
    return broadcasted;
}

static void xrandr_restore_native_mt(compositor_t *c) {
    if (c->rr_sync_timer_src) {
        g_source_remove(c->rr_sync_timer_src);
        c->rr_sync_timer_src = 0;
    }
    if (!c->rr_ready || !c->xdpy || c->rr_cur_mode == c->rr_native_mode) return;
    int scr = DefaultScreen(c->xdpy);
    Window root = RootWindow(c->xdpy, scr);
    XRRScreenResources *res = XRRGetScreenResourcesCurrent(c->xdpy, root);
    if (!res) return;
    (void)xrandr_apply_mode_mt(c, res, c->rr_native_mode, c->rr_native_w, c->rr_native_h, c->rr_native_hz);
    XRRFreeScreenResources(res);
}

static void xrandr_cancel_pending_sync_mt(compositor_t *c) {
    if (c->rr_sync_timer_src) {
        g_source_remove(c->rr_sync_timer_src);
        c->rr_sync_timer_src = 0;
    }
}

static gboolean on_xrandr_sync_timer_mt(gpointer user_data) {
    compositor_t *c = (compositor_t *)user_data;
    c->rr_sync_timer_src = 0;
    if (c->shutting_down) return G_SOURCE_REMOVE;
    uint32_t pw = c->rr_pend_w;
    uint32_t ph = c->rr_pend_h;
    if (pw >= 640u && ph >= 480u) {
        if (!xrandr_sync_guest_mode_mt(c, pw, ph)) {
            broadcast_wl_output_mode(c, pw, ph);
        }
    }
    return G_SOURCE_REMOVE;
}

/* Debounce non-native XRandR switches by 1200 ms so transient BIOS/VGA boot modes
 * (e.g., 0.2s SeaBIOS 640x480 -> 640x400 Win98 LOGO.SYS -> 1600x1200 desktop)
 * never blank the monitor during the Windows 98 boot logo. */
static void xrandr_schedule_guest_mode_mt(compositor_t *c, uint32_t w, uint32_t h) {
    xrandr_cancel_pending_sync_mt(c);
    if (w < 640u || h < 480u) return;

    if (c->rr_ready && c->sync_host_mode && c->fullscreen) {
        if (w == c->rr_native_w && h == c->rr_native_h) {
            if (c->rr_cur_mode != c->rr_native_mode) {
                if (xrandr_sync_guest_mode_mt(c, w, h)) return;
            }
        } else if (w != c->rr_cur_w || h != c->rr_cur_h) {
            c->rr_pend_w = w;
            c->rr_pend_h = h;
            c->rr_sync_timer_src = g_timeout_add(1200, on_xrandr_sync_timer_mt, c);
        }
    }
    broadcast_wl_output_mode(c, w, h);
}

/* 1-shot 20 ms settle re-snapshot on NVIDIA 550 (!has_explicit_sync): QEMU's
 * dbus_call_update_gl() only calls glFlush() without an implicit fence, so when a
 * drag/burst ends, one single settle re-blit guarantees the final VRAM write lands
 * in win98_shadow_tex cleanly (0 CPU when idle). */
static gboolean on_win98_settle_tick(gpointer user_data) {
    compositor_t *c = (compositor_t *)user_data;
    c->win98_settle_timer_src = 0;

    uint64_t now = now_ms();
    uint64_t last_upd = 0;
    pthread_mutex_lock(&c->lock);
    last_upd = c->last_w98_upd_ms;
    bool still_active = (now >= last_upd && (now - last_upd) < 16ULL);
    if (!still_active) {
        c->win98_settle_pending = true;
        c->render_dirty = true;
        pthread_cond_signal(&c->cond);
    }
    pthread_mutex_unlock(&c->lock);

    if (still_active) {
        uint64_t rem = 20ULL - (now - last_upd);
        if (rem < 4ULL) rem = 4ULL;
        c->win98_settle_timer_src = g_timeout_add((guint)rem, on_win98_settle_tick, c);
    }
    return G_SOURCE_REMOVE;
}

static void on_listener_method(GDBusConnection *conn, const gchar *sender,
                               const gchar *obj_path, const gchar *iface_name,
                               const gchar *method_name, GVariant *params,
                               GDBusMethodInvocation *inv, gpointer user_data) {
    (void)conn; (void)sender; (void)obj_path; (void)iface_name;
    compositor_t *c = (compositor_t *)user_data;

    if (g_strcmp0(method_name, "UpdateDMABUF") == 0) {
        gint32 ux = 0, uy = 0, uw = 0, uh = 0;
        g_variant_get(params, "(iiii)", &ux, &uy, &uw, &uh);
        GDBusMethodInvocation *stale_inv = NULL;
        bool rect_changed = false;
        bool return_now = false;

        bool any_slots = false;
        pthread_mutex_lock(&c->lock);
        if (c->pending_update_inv) {
            stale_inv = c->pending_update_inv;
            c->pending_update_inv = NULL;
        }
        /* win98_tex is ONLY sampled during Phase A win98_snapshot_shadow_rt (in_w98_snapshot=true).
         * During Phase C composite (reads win98_shadow_tex), eglSwapBuffers(1), and idle, replying
         * immediately avoids trapping QEMU's renderer_blocked=1 across a 16.67 ms VSync wait! */
        if (!c->in_w98_snapshot && c->win98_shadow_ready && !c->pending_w98_dmabuf.valid) {
            return_now = true;
            c->win98_update_reply_ready = false;
        } else {
            c->pending_update_inv       = inv;
            c->win98_update_seq++;
            c->win98_update_reply_ready = false;
        }
        c->win98_updates++;
        c->win98_updates_stats++;
        c->last_w98_upd_ms = now_ms();
        if (uw <= 0 || uh <= 0) {
            c->win98_dirty_full = true;
        } else if (!c->win98_dirty_full) {
            if (!c->win98_dirty_valid) {
                c->win98_dx0 = ux;
                c->win98_dy0 = uy;
                c->win98_dx1 = ux + uw;
                c->win98_dy1 = uy + uh;
                c->win98_dirty_valid = true;
            } else {
                if (ux < c->win98_dx0) c->win98_dx0 = ux;
                if (uy < c->win98_dy0) c->win98_dy0 = uy;
                if (ux + uw > c->win98_dx1) c->win98_dx1 = ux + uw;
                if (uy + uh > c->win98_dy1) c->win98_dy1 = uy + uh;
            }
        }
        for (unsigned si = 0; si < STAGE3_MAX_SLOTS; si++) {
            if (c->slots[si].attached || c->slots[si].tomb_active) {
                any_slots = true;
                break;
            }
        }
        if (any_slots) {
            rect_changed = latch_shm_rects_locked(c);
        }
        c->win98_update_pending = true;
        c->render_dirty = true;
        if (!c->in_swap) {
            pthread_cond_signal(&c->cond);
        }
        pthread_mutex_unlock(&c->lock);

        if (stale_inv) {
            g_dbus_method_invocation_return_value(stale_inv, NULL);
        }
        if (any_slots) {
            sweep_expired_tombstones_mt(c);
            arm_w98_shm_recheck_timer_mt(c);
            if (rect_changed) {
                recompute_slot_occlusion_mt(c);
            }
            wl_seat_check_focus_loss_mt(c);
        } else {
            bool want_rel = (c->has_xi2 && c->vmmous_shm &&
                             (c->manual_rel_lock || (!c->cursor_shown && c->logged_hw_cursor)));
            if (want_rel != c->win98_rel_active) {
                sync_win98_rel_mode_mt(c);
            }
        }
        if ((!c->has_explicit_sync || c->is_nvidia) && c->win98_settle_timer_src == 0) {
            c->win98_settle_timer_src = g_timeout_add(20, on_win98_settle_tick, c);
        }
        if (return_now) {
            g_dbus_method_invocation_return_value(inv, NULL);
        }
        return;
    }

    if (g_strcmp0(method_name, "ScanoutDMABUF") == 0) {
        flush_pending_update_reply_mt(c, true);
        gint32 fd_idx = -1;
        guint32 w = 0, h = 0, stride = 0, fourcc = 0;
        guint64 modifier = DRM_FORMAT_MOD_INVALID;
        gboolean y0_top = TRUE;
        g_variant_get(params, "(huuuutb)", &fd_idx, &w, &h, &stride, &fourcc, &modifier, &y0_top);

        GDBusMessage *msg = g_dbus_method_invocation_get_message(inv);
        GUnixFDList *fdl = g_dbus_message_get_unix_fd_list(msg);
        int fd = (fdl && fd_idx >= 0) ? g_unix_fd_list_get(fdl, fd_idx, NULL) : -1;
        if (fd >= 0) {
            pthread_mutex_lock(&c->lock);
            pending_win98_dmabuf_clear(&c->pending_w98_dmabuf);
            c->pending_w98_dmabuf.valid      = true;
            c->pending_w98_dmabuf.is_v2      = false;
            c->pending_w98_dmabuf.x          = 0;
            c->pending_w98_dmabuf.y          = 0;
            c->pending_w98_dmabuf.w          = w;
            c->pending_w98_dmabuf.h          = h;
            c->pending_w98_dmabuf.bw         = w;
            c->pending_w98_dmabuf.bh         = h;
            c->pending_w98_dmabuf.num_planes = 1;
            for (int i = 0; i < 4; i++) c->pending_w98_dmabuf.fd[i] = -1;
            c->pending_w98_dmabuf.fd[0]       = fd;
            c->pending_w98_dmabuf.offset[0]   = 0;
            c->pending_w98_dmabuf.stride[0]   = stride;
            c->pending_w98_dmabuf.modifier[0] = modifier;
            c->pending_w98_dmabuf.fourcc      = fourcc;
            c->pending_w98_dmabuf.y0_top      = y0_top != FALSE;
            c->win98_w          = w;
            c->win98_h          = h;
            c->win98_dirty_full = true;
            c->render_dirty     = true;
            pthread_cond_signal(&c->cond);
            pthread_mutex_unlock(&c->lock);
            xrandr_schedule_guest_mode_mt(c, w, h);
            if (c->cursor_has_shape && (c->cursor_scaled_gw != w || c->cursor_scaled_gh != h)) {
                rebuild_x11_cursor_mt(c);
            }
            rebuild_all_win98_std_cursors_mt(c);
        }
        g_dbus_method_invocation_return_value(inv, NULL);
        return;
    }

    if (g_strcmp0(method_name, "ScanoutDMABUF2") == 0) {
        flush_pending_update_reply_mt(c, true);
        GVariant *v_fds = NULL, *v_offs = NULL, *v_strides = NULL;
        guint32 x = 0, y = 0, w = 0, h = 0, nplanes = 0, fourcc = 0, bw = 0, bh = 0;
        guint64 modifier = DRM_FORMAT_MOD_INVALID;
        gboolean y0_top = TRUE;
        g_variant_get(params, "(@ahuuuu@au@auuuuutb)",
                      &v_fds, &x, &y, &w, &h, &v_offs, &v_strides,
                      &nplanes, &fourcc, &bw, &bh, &modifier, &y0_top);

        GDBusMessage *msg = g_dbus_method_invocation_get_message(inv);
        GUnixFDList *fdl = g_dbus_message_get_unix_fd_list(msg);
        int fds[4] = { -1, -1, -1, -1 };
        uint32_t offs[4] = {0}, strides[4] = {0};
        if (nplanes > 4) nplanes = 4;

        bool ok = (fdl != NULL && nplanes >= 1);
        for (guint32 i = 0; i < nplanes && ok; i++) {
            gint32 idx = -1;
            g_variant_get_child(v_fds, i, "h", &idx);
            g_variant_get_child(v_offs, i, "u", &offs[i]);
            g_variant_get_child(v_strides, i, "u", &strides[i]);
            fds[i] = g_unix_fd_list_get(fdl, idx, NULL);
            if (fds[i] < 0) ok = false;
        }
        if (ok) {
            pthread_mutex_lock(&c->lock);
            pending_win98_dmabuf_clear(&c->pending_w98_dmabuf);
            c->pending_w98_dmabuf.valid      = true;
            c->pending_w98_dmabuf.is_v2      = true;
            c->pending_w98_dmabuf.x          = x;
            c->pending_w98_dmabuf.y          = y;
            c->pending_w98_dmabuf.w          = w;
            c->pending_w98_dmabuf.h          = h;
            c->pending_w98_dmabuf.bw         = bw ? bw : w;
            c->pending_w98_dmabuf.bh         = bh ? bh : h;
            c->pending_w98_dmabuf.num_planes = (int)nplanes;
            for (int i = 0; i < 4; i++) {
                c->pending_w98_dmabuf.fd[i]       = fds[i];
                c->pending_w98_dmabuf.offset[i]   = offs[i];
                c->pending_w98_dmabuf.stride[i]   = strides[i];
                c->pending_w98_dmabuf.modifier[i] = modifier;
            }
            c->pending_w98_dmabuf.fourcc = fourcc;
            c->pending_w98_dmabuf.y0_top = y0_top != FALSE;
            c->win98_w          = w;
            c->win98_h          = h;
            c->win98_dirty_full = true;
            c->render_dirty     = true;
            pthread_cond_signal(&c->cond);
            pthread_mutex_unlock(&c->lock);
            xrandr_schedule_guest_mode_mt(c, w, h);
            if (c->cursor_has_shape && (c->cursor_scaled_gw != w || c->cursor_scaled_gh != h)) {
                rebuild_x11_cursor_mt(c);
            }
            rebuild_all_win98_std_cursors_mt(c);
        } else {
            for (int i = 0; i < 4; i++) if (fds[i] >= 0) close(fds[i]);
        }
        if (v_fds) g_variant_unref(v_fds);
        if (v_offs) g_variant_unref(v_offs);
        if (v_strides) g_variant_unref(v_strides);
        g_dbus_method_invocation_return_value(inv, NULL);
        return;
    }

    if (g_strcmp0(method_name, "Scanout") == 0) {
        flush_pending_update_reply_mt(c, true);
        guint32 w = 0, h = 0, stride = 0, fmt = 0;
        GVariant *v_data = NULL;
        g_variant_get(params, "(uuuu@ay)", &w, &h, &stride, &fmt, &v_data);
        gsize len = 0;
        const uint8_t *data = (const uint8_t *)g_variant_get_fixed_array(v_data, &len, 1);
        pthread_mutex_lock(&c->lock);
        pending_win98_dmabuf_clear(&c->pending_w98_dmabuf);
        c->pending_w98_disable = true;
        pthread_mutex_unlock(&c->lock);
        xrandr_cancel_pending_sync_mt(c);
        stage_pixman_rect(c, 0, 0, (int)w, (int)h, stride, data, len, true);
        if (v_data) g_variant_unref(v_data);
        g_dbus_method_invocation_return_value(inv, NULL);
        return;
    }

    if (g_strcmp0(method_name, "Update") == 0) {
        gint32 x = 0, y = 0, w = 0, h = 0;
        guint32 stride = 0, fmt = 0;
        GVariant *v_data = NULL;
        g_variant_get(params, "(iiiiuu@ay)", &x, &y, &w, &h, &stride, &fmt, &v_data);
        gsize len = 0;
        const uint8_t *data = (const uint8_t *)g_variant_get_fixed_array(v_data, &len, 1);
        stage_pixman_rect(c, x, y, w, h, stride, data, len, false);
        if (v_data) g_variant_unref(v_data);
        g_dbus_method_invocation_return_value(inv, NULL);
        return;
    }

    if (g_strcmp0(method_name, "Disable") == 0) {
        flush_pending_update_reply_mt(c, true);
        pthread_mutex_lock(&c->lock);
        pending_win98_dmabuf_clear(&c->pending_w98_dmabuf);
        c->pending_w98_disable = true;
        c->cursor_shown = false;
        c->render_dirty = true;
        pthread_cond_signal(&c->cond);
        pthread_mutex_unlock(&c->lock);
        xrandr_cancel_pending_sync_mt(c);
        apply_active_host_cursor_mt(c);
        g_dbus_method_invocation_return_value(inv, NULL);
        return;
    }

    if (g_strcmp0(method_name, "CursorDefine") == 0) {
        gint32 cw = 0, ch = 0, hx = 0, hy = 0;
        GVariant *v_data = NULL;
        g_variant_get(params, "(iiii@ay)", &cw, &ch, &hx, &hy, &v_data);
        gsize len = 0;
        const uint8_t *data = v_data ? (const uint8_t *)g_variant_get_fixed_array(v_data, &len, 1) : NULL;
        if (cw > 0 && ch > 0 && cw <= 256 && ch <= 256 &&
            data && len >= (gsize)cw * (gsize)ch * 4u) {
            size_t sz = (size_t)cw * (size_t)ch * 4u;
            bool unchanged = false;
            pthread_mutex_lock(&c->lock);
            if (c->cursor_has_shape && (c->use_gl_cursor || c->guest_cursor != None) &&
                c->cursor_argb != NULL &&
                c->cursor_argb_sz == sz &&
                c->cursor_w == cw && c->cursor_h == ch &&
                c->cursor_hx == hx && c->cursor_hy == hy &&
                memcmp(c->cursor_argb, data, sz) == 0) {
                unchanged = true;
            } else {
                uint8_t *copy = (uint8_t *)realloc(c->cursor_argb, sz);
                if (copy) {
                    memcpy(copy, data, sz);
                    c->cursor_argb      = copy;
                    c->cursor_argb_sz   = sz;
                    c->cursor_w         = cw;
                    c->cursor_h         = ch;
                    c->cursor_hx        = hx;
                    c->cursor_hy        = hy;
                    c->cursor_has_shape = true;
                }
            }
            pthread_mutex_unlock(&c->lock);
            if (!unchanged) {
                rebuild_x11_cursor_mt(c);
            }
            if (!c->logged_hw_cursor) {
                c->logged_hw_cursor = true;
                fprintf(stderr, "[win98-compositor] Hardware Cursor ACTIVE (%s): %dx%d hot=(%d,%d)\n",
                        c->use_gl_cursor ? "GL VSync-latched" : "X11 HWCursor",
                        cw, ch, hx, hy);
            }
        }
        if (v_data) g_variant_unref(v_data);
        g_dbus_method_invocation_return_value(inv, NULL);
        return;
    }

    if (g_strcmp0(method_name, "MouseSet") == 0) {
        gint32 mx = 0, my = 0, on = 0;
        g_variant_get(params, "(iii)", &mx, &my, &on);
        pthread_mutex_lock(&c->lock);
        c->cursor_x = mx;
        c->cursor_y = my;
        bool want = (on != 0);
        bool changed = (want != c->cursor_shown);
        c->cursor_shown = want;
        pthread_mutex_unlock(&c->lock);
        if (changed) {
            apply_active_host_cursor_mt(c);
            /* If Win98 itself shows a visible system cursor AND took foreground focus away
             * from the portal game (e.g. Ctrl+Alt+Del Close Program dialog or Start Menu),
             * unlock immediately! Never unlock while the game slot still owns Win98 focus. */
            if (want && wl_get_locked_surf_mt(c) != NULL &&
                !any_portal_slot_focused_mt(c, NULL) &&
                (now_ms() - c->portal_rel_lock_ms) > 250ULL) {
                wl_seat_release_ptr_btns_mt(c);
                if (c->wl_locked_constraint) {
                    wl_seat_deactivate_constraint_mt(c, c->wl_locked_constraint, false, true);
                }
                c->manual_lock_slot = -1;
                c->manual_rel_lock  = false;
                if (c->portal_rel_slot >= 0) {
                    notify_portal_unlock_mt(c, c->portal_rel_slot);
                    set_portal_rel_lock_mt(c, -1);
                }
                wl_seat_set_kbd_focus(c, NULL);
                wl_seat_set_pointer_focus(c, NULL, 0.0, 0.0);
                sync_win98_rel_mode_mt(c);
            } else {
                sync_win98_rel_mode_mt(c);
            }
        }
        g_dbus_method_invocation_return_value(inv, NULL);
        return;
    }

    g_dbus_method_invocation_return_value(inv, NULL);
}

static GVariant *on_listener_get_prop(GDBusConnection *conn, const gchar *sender,
                                      const gchar *obj_path, const gchar *iface_name,
                                      const gchar *prop_name, GError **error, gpointer user_data) {
    (void)conn; (void)sender; (void)obj_path; (void)iface_name; (void)error; (void)user_data;
    if (g_strcmp0(prop_name, "Interfaces") == 0) {
        const gchar *ifaces[] = {
            "org.qemu.Display1.Listener.Unix.ScanoutDMABUF2",
            NULL
        };
        return g_variant_new_strv(ifaces, -1);
    }
    return NULL;
}

static const GDBusInterfaceVTable k_listener_vtable = {
    .method_call  = on_listener_method,
    .get_property = on_listener_get_prop,
    .set_property = NULL,
};

static void on_p2p_closed(GDBusConnection *conn, gboolean remote_peer_vanished,
                          GError *error, gpointer user_data) {
    (void)conn; (void)remote_peer_vanished; (void)error;
    compositor_t *c = (compositor_t *)user_data;
    fprintf(stderr, "[win98-compositor] QEMU Display1 peer disconnected -> exiting cleanly.\n");
    flush_pending_update_reply_mt(c, true);
    g_main_loop_quit(c->loop);
}

static void on_p2p_ready(GObject *src, GAsyncResult *res, gpointer user_data) {
    (void)src;
    compositor_t *c = (compositor_t *)user_data;
    GError *err = NULL;
    c->p2p_conn = g_dbus_connection_new_finish(res, &err);
    if (!c->p2p_conn) {
        fprintf(stderr, "[win98-compositor] P2P listener auth failed: %s\n", err ? err->message : "unknown");
        g_clear_error(&err);
        g_main_loop_quit(c->loop);
        return;
    }
    g_dbus_connection_set_exit_on_close(c->p2p_conn, FALSE);
    g_signal_connect(c->p2p_conn, "closed", G_CALLBACK(on_p2p_closed), c);

    GDBusNodeInfo *node = g_dbus_node_info_new_for_xml(k_listener_xml, &err);
    c->listener_reg_id = g_dbus_connection_register_object(
        c->p2p_conn, "/org/qemu/Display1/Listener",
        node->interfaces[0], &k_listener_vtable, c, NULL, &err);
    c->dmabuf2_reg_id = g_dbus_connection_register_object(
        c->p2p_conn, "/org/qemu/Display1/Listener",
        node->interfaces[1], &k_listener_vtable, c, NULL, &err);
    g_dbus_node_info_unref(node);

    g_dbus_connection_start_message_processing(c->p2p_conn);
    c->qemu_connected = true;
    fprintf(stderr, "[win98-compositor] Registered QEMU org.qemu.Display1.Listener (DMA-BUF v1+v2 ready!)\n");
}

static void on_register_done(GObject *src, GAsyncResult *res, gpointer user_data) {
    compositor_t *c = (compositor_t *)user_data;
    GError *err = NULL;
    GVariant *ret = g_dbus_connection_call_with_unix_fd_list_finish(G_DBUS_CONNECTION(src), NULL, res, &err);
    if (ret) g_variant_unref(ret);
    if (err) {
        fprintf(stderr, "[win98-compositor] Console.RegisterListener error: %s\n", err->message);
        g_clear_error(&err);
        g_main_loop_quit(c->loop);
    }
}

static void query_mouse_is_abs(compositor_t *c) {
    if (!c->bus_conn) return;
    GError *err = NULL;
    GVariant *v = g_dbus_connection_call_sync(
        c->bus_conn, "org.qemu", "/org/qemu/Display1/Console_0",
        "org.freedesktop.DBus.Properties", "Get",
        g_variant_new("(ss)", "org.qemu.Display1.Mouse", "IsAbsolute"),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 500, NULL, &err);
    if (v) {
        GVariant *inner = NULL;
        g_variant_get(v, "(v)", &inner);
        if (inner && g_variant_is_of_type(inner, G_VARIANT_TYPE_BOOLEAN)) {
            c->mouse_is_abs = g_variant_get_boolean(inner) != FALSE;
        }
        if (inner) g_variant_unref(inner);
        g_variant_unref(v);
    }
    g_clear_error(&err);
}

static gboolean try_connect_qemu(gpointer user_data) {
    compositor_t *c = (compositor_t *)user_data;
    if (c->qemu_connected) return G_SOURCE_REMOVE;

    GError *err = NULL;
    if (!c->bus_conn) {
        c->bus_conn = g_dbus_connection_new_for_address_sync(
            c->dbus_addr,
            G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
            NULL, NULL, &err);
        if (!c->bus_conn) {
            g_clear_error(&err);
            return G_SOURCE_CONTINUE;
        }
        g_dbus_connection_set_exit_on_close(c->bus_conn, FALSE);
    }

    GVariant *v = g_dbus_connection_call_sync(
        c->bus_conn, "org.qemu", "/org/qemu/Display1/Console_0",
        "org.freedesktop.DBus.Properties", "Get",
        g_variant_new("(ss)", "org.qemu.Display1.Console", "Type"),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 500, NULL, &err);
    if (!v) {
        g_clear_error(&err);
        return G_SOURCE_CONTINUE;
    }
    g_variant_unref(v);

    g_dbus_connection_call(
        c->bus_conn, "org.qemu", "/org/qemu/Display1/Console_0",
        "org.qemu.Display1.Console", "SetUIInfo",
        g_variant_new("(qqiiuu)", (guint16)408, (guint16)306, 0, 0,
                      (guint32)(c->win_w > 0 ? c->win_w : 1600),
                      (guint32)(c->win_h > 0 ? c->win_h : 1200)),
        NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);

    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) {
        perror("socketpair");
        return G_SOURCE_CONTINUE;
    }

    GSocket *gsock = g_socket_new_from_fd(sv[0], &err);
    if (!gsock) {
        close(sv[0]); close(sv[1]);
        g_clear_error(&err);
        return G_SOURCE_CONTINUE;
    }
    GSocketConnection *sconn = g_socket_connection_factory_create_connection(gsock);
    g_object_unref(gsock);

    g_dbus_connection_new(G_IO_STREAM(sconn), NULL,
                          G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                          G_DBUS_CONNECTION_FLAGS_DELAY_MESSAGE_PROCESSING,
                          NULL, NULL, on_p2p_ready, c);
    g_object_unref(sconn);

    GUnixFDList *fdl = g_unix_fd_list_new();
    gint idx = g_unix_fd_list_append(fdl, sv[1], &err);
    close(sv[1]);
    if (idx < 0) {
        g_object_unref(fdl);
        g_clear_error(&err);
        return G_SOURCE_CONTINUE;
    }

    g_dbus_connection_call_with_unix_fd_list(
        c->bus_conn, "org.qemu", "/org/qemu/Display1/Console_0",
        "org.qemu.Display1.Console", "RegisterListener",
        g_variant_new("(h)", idx), NULL,
        G_DBUS_CALL_FLAGS_NONE, -1, fdl, NULL, on_register_done, c);
    g_object_unref(fdl);

    query_mouse_is_abs(c);
    return G_SOURCE_REMOVE;
}

/* ============================================================================
 * X11 Input Forwarding -> QEMU D-Bus Keyboard / Mouse (Zero VSync Lag!)
 * ============================================================================ */
static void dbus_call_noreply(GDBusConnection *conn, const char *iface,
                              const char *method, GVariant *body) {
    GDBusMessage *m = g_dbus_message_new_method_call(
        "org.qemu", "/org/qemu/Display1/Console_0", iface, method);
    if (!m) {
        if (body) {
            g_variant_ref_sink(body);
            g_variant_unref(body);
        }
        return;
    }
    g_dbus_message_set_flags(m, G_DBUS_MESSAGE_FLAGS_NO_REPLY_EXPECTED);
    if (body) g_dbus_message_set_body(m, body);
    g_dbus_connection_send_message(conn, m, G_DBUS_SEND_MESSAGE_FLAGS_NONE, NULL, NULL);
    g_object_unref(m);
}

static void qemu_send_key(compositor_t *c, unsigned int x_keycode, bool down) {
    if (!c->bus_conn || !c->qemu_connected) return;
    if (x_keycode < 8 || x_keycode - 8 >= 256) return;
    uint16_t xt = k_evdev_to_xtkbd[x_keycode - 8];
    if (!xt) return;
    dbus_call_noreply(c->bus_conn, "org.qemu.Display1.Keyboard",
                      down ? "Press" : "Release",
                      g_variant_new("(u)", (guint32)xt));
}

static void qemu_send_mouse_move(compositor_t *c, int mx, int my) {
    if (!c->bus_conn || !c->qemu_connected) return;
    static uint64_t last_abs_chk = 0;
    uint64_t t = now_ms();
    if (!c->mouse_is_abs && (t - last_abs_chk) > 1000ULL) {
        query_mouse_is_abs(c);
        last_abs_chk = t;
    }

    pthread_mutex_lock(&c->lock);
    int ww = c->win_w;
    int wh = c->win_h;
    uint32_t gw = c->win98_w;
    uint32_t gh = c->win98_h;
    pthread_mutex_unlock(&c->lock);

    int vpx, vpy, vpw, vph;
    compute_viewport_dims(ww, wh, (int)gw, (int)gh, &vpx, &vpy, &vpw, &vph);

    if (c->mouse_is_abs && vpw > 0 && vph > 0 && gw > 0 && gh > 0) {
        uint32_t gx = 0u, gy = 0u;
        if (g_scale_mode == 1 || g_scale_mode == 3) {
            /* Exact integer/1:1 pixel bucket mapping (zero 3x boundary drift) */
            int rx_i = mx - vpx;
            int ry_i = my - vpy;
            if (rx_i < 0) rx_i = 0;
            if (ry_i < 0) ry_i = 0;
            if (rx_i >= vpw) rx_i = vpw - 1;
            if (ry_i >= vph) ry_i = vph - 1;
            gx = (uint32_t)(((int64_t)rx_i * (int64_t)gw) / (int64_t)vpw);
            gy = (uint32_t)(((int64_t)ry_i * (int64_t)gh) / (int64_t)vph);
        } else {
            double rx = (vpw > 1) ? ((double)(mx - vpx) / (double)(vpw - 1)) : 0.0;
            double ry = (vph > 1) ? ((double)(my - vpy) / (double)(vph - 1)) : 0.0;
            if (rx < 0.0) rx = 0.0;
            if (rx > 1.0) rx = 1.0;
            if (ry < 0.0) ry = 0.0;
            if (ry > 1.0) ry = 1.0;
            gx = (uint32_t)llround(rx * (double)(gw > 1u ? (gw - 1u) : 0u));
            gy = (uint32_t)llround(ry * (double)(gh > 1u ? (gh - 1u) : 0u));
        }
        if (gx >= gw) gx = gw - 1u;
        if (gy >= gh) gy = gh - 1u;
        dbus_call_noreply(c->bus_conn, "org.qemu.Display1.Mouse", "SetAbsPosition",
                          g_variant_new("(uu)", gx, gy));
    } else if (c->have_last_mouse) {
        int dx = mx - c->last_mx;
        int dy = my - c->last_my;
        if (dx != 0 || dy != 0) {
            dbus_call_noreply(c->bus_conn, "org.qemu.Display1.Mouse", "RelMotion",
                              g_variant_new("(ii)", dx, dy));
        }
    }
    c->last_mx = mx;
    c->last_my = my;
    c->have_last_mouse = true;
    c->last_mouse_send_ms = t;
}

static gboolean on_mouse_flush_timer(gpointer user_data) {
    compositor_t *c = (compositor_t *)user_data;
    c->mouse_flush_src = 0;
    if (c->pending_mouse) {
        c->pending_mouse = false;
        qemu_send_mouse_move(c, c->pending_mx, c->pending_my);
    }
    return G_SOURCE_REMOVE;
}

static void flush_pending_mouse_now(compositor_t *c) {
    if (c->mouse_flush_src) {
        g_source_remove(c->mouse_flush_src);
        c->mouse_flush_src = 0;
    }
    if (c->pending_mouse) {
        c->pending_mouse = false;
        qemu_send_mouse_move(c, c->pending_mx, c->pending_my);
    }
}

static void qemu_send_mouse_btn(compositor_t *c, unsigned int xbtn, bool down) {
    if (!c->bus_conn || !c->qemu_connected) return;
    guint32 qbtn = 0;
    switch (xbtn) {
    case 1: qbtn = 0; break; /* Left */
    case 2: qbtn = 1; break; /* Middle */
    case 3: qbtn = 2; break; /* Right */
    case 4: qbtn = 3; break; /* Wheel-up */
    case 5: qbtn = 4; break; /* Wheel-down */
    case 8: qbtn = 5; break; /* Side */
    case 9: qbtn = 6; break; /* Extra */
    default: return;
    }
    dbus_call_noreply(c->bus_conn, "org.qemu.Display1.Mouse",
                      down ? "Press" : "Release",
                      g_variant_new("(u)", qbtn));
}

/* ============================================================================
 * Native Wayland Seat Focus, Pointer Constraints & 360-Deg FPS Input Router
 * ============================================================================ */
static uint32_t x11_btn_to_linux(unsigned int xbtn) {
    switch (xbtn) {
    case 1u: return BTN_LEFT;
    case 2u: return BTN_MIDDLE;
    case 3u: return BTN_RIGHT;
    case 8u: return BTN_SIDE;
    case 9u: return BTN_EXTRA;
    default: return 0u;
    }
}

static wl_surf_state_t *wl_get_locked_surf_mt(compositor_t *c) {
    if (c->wl_locked_constraint && c->wl_locked_constraint->active &&
        c->wl_locked_constraint->surf && c->wl_locked_constraint->surf->surface_res) {
        return c->wl_locked_constraint->surf;
    }
    if (c->manual_lock_slot >= 0 && (unsigned)c->manual_lock_slot < STAGE3_MAX_SLOTS &&
        c->slots[c->manual_lock_slot].attached && c->slots[c->manual_lock_slot].bound_surf &&
        c->slots[c->manual_lock_slot].bound_surf->surface_res) {
        return c->slots[c->manual_lock_slot].bound_surf;
    }
    if (c->portal_rel_slot >= 0 && (unsigned)c->portal_rel_slot < STAGE3_MAX_SLOTS &&
        c->slots[c->portal_rel_slot].attached && c->slots[c->portal_rel_slot].bound_surf &&
        c->slots[c->portal_rel_slot].bound_surf->surface_res) {
        return c->slots[c->portal_rel_slot].bound_surf;
    }
    return NULL;
}

static int wl_get_locked_slot_idx_mt(compositor_t *c) {
    wl_surf_state_t *lsf = wl_get_locked_surf_mt(c);
    if (lsf && lsf->slot) return lsf->slot->index;
    if (c->manual_lock_slot >= 0) return c->manual_lock_slot;
    if (c->portal_rel_slot >= 0) return c->portal_rel_slot;
    return -1;
}

static bool any_portal_slot_focused_mt(compositor_t *c, int *out_slot) {
    if (out_slot) *out_slot = -1;
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        portal_slot_t *sl = &c->slots[i];
        pthread_mutex_lock(&c->lock);
        bool att   = sl->attached;
        bool vis   = sl->visible;
        bool foc   = sl->focused;
        bool pop   = sl->is_popup;
        uint32_t ep = sl->epoch;
        bool l_ok  = sl->shm_latched;
        bool l_vis = sl->shm_lvis;
        bool l_foc = sl->shm_lfoc;
        bool l_pop = sl->shm_lpop;
        pthread_mutex_unlock(&c->lock);
        if (!att) continue;
        shm_slot_v2_t sv;
        shm_v2_res_t rc = read_shm_slot_v2(c, i, ep, &sv, false);
        if (rc == SHM_V2_OK) {
            vis = sv.visible;
            foc = sv.focused;
            pop = sv.is_popup;
        } else if (rc == SHM_V2_CONTENDED && l_ok) {
            vis = l_vis;
            foc = l_foc;
            pop = l_pop;
        } else if (rc == SHM_V2_INACTIVE || (rc == SHM_V2_CLEARED && l_ok)) {
            vis = false;
            foc = false;
        }
        if (vis && foc && !pop) {
            if (out_slot) *out_slot = (int)i;
            return true;
        }
    }
    return false;
}

static bool host_to_guest_xy_mt(compositor_t *c, int mx, int my, int *ogx, int *ogy) {
    pthread_mutex_lock(&c->lock);
    int ww = c->win_w, wh = c->win_h;
    uint32_t gw = c->win98_w, gh = c->win98_h;
    pthread_mutex_unlock(&c->lock);
    if (gw == 0u || gh == 0u || ww <= 0 || wh <= 0) return false;
    int vpx, vpy, vpw, vph;
    compute_viewport_dims(ww, wh, (int)gw, (int)gh, &vpx, &vpy, &vpw, &vph);
    if (vpw <= 0 || vph <= 0) return false;
    if (g_scale_mode == 1 || g_scale_mode == 3) {
        int rx_i = mx - vpx;
        int ry_i = my - vpy;
        if (rx_i < 0) rx_i = 0;
        if (ry_i < 0) ry_i = 0;
        if (rx_i >= vpw) rx_i = vpw - 1;
        if (ry_i >= vph) ry_i = vph - 1;
        int gx = (int)(((int64_t)rx_i * (int64_t)gw) / (int64_t)vpw);
        int gy = (int)(((int64_t)ry_i * (int64_t)gh) / (int64_t)vph);
        if (gx >= (int)gw) gx = (int)gw - 1;
        if (gy >= (int)gh) gy = (int)gh - 1;
        *ogx = gx;
        *ogy = gy;
        return true;
    }
    double rx = (vpw > 1) ? ((double)(mx - vpx) / (double)(vpw - 1)) : 0.0;
    double ry = (vph > 1) ? ((double)(my - vpy) / (double)(vph - 1)) : 0.0;
    if (rx < 0.0) rx = 0.0;
    if (rx > 1.0) rx = 1.0;
    if (ry < 0.0) ry = 0.0;
    if (ry > 1.0) ry = 1.0;
    *ogx = (int)llround(rx * (double)(gw > 1u ? (gw - 1u) : 0u));
    *ogy = (int)llround(ry * (double)(gh > 1u ? (gh - 1u) : 0u));
    return true;
}

static bool guest_to_host_xy_mt(compositor_t *c, double gx, double gy, int *ohx, int *ohy) {
    pthread_mutex_lock(&c->lock);
    int ww = c->win_w, wh = c->win_h;
    uint32_t gw = c->win98_w, gh = c->win98_h;
    pthread_mutex_unlock(&c->lock);
    if (gw == 0u || gh == 0u || ww <= 0 || wh <= 0) return false;
    int vpx, vpy, vpw, vph;
    compute_viewport_dims(ww, wh, (int)gw, (int)gh, &vpx, &vpy, &vpw, &vph);
    if (vpw <= 0 || vph <= 0) return false;
    double rx = (gw > 1u) ? (gx / (double)(gw - 1u)) : 0.0;
    double ry = (gh > 1u) ? (gy / (double)(gh - 1u)) : 0.0;
    if (rx < 0.0) rx = 0.0;
    if (rx > 1.0) rx = 1.0;
    if (ry < 0.0) ry = 0.0;
    if (ry > 1.0) ry = 1.0;
    int hx = vpx + (int)llround(rx * (double)(vpw > 1 ? (vpw - 1) : 0));
    int hy = vpy + (int)llround(ry * (double)(vph > 1 ? (vph - 1) : 0));
    if (hx < 0) hx = 0;
    if (hy < 0) hy = 0;
    if (hx >= ww) hx = ww - 1;
    if (hy >= wh) hy = wh - 1;
    *ohx = hx;
    *ohy = hy;
    return true;
}

static bool get_slot_guest_rect_mt(compositor_t *c, portal_slot_t *sl,
                                   int16_t *ox, int16_t *oy, uint16_t *ow, uint16_t *oh,
                                   uint32_t *oflags) {
    if (!sl || !sl->attached) return false;
    pthread_mutex_lock(&c->lock);
    uint32_t ep   = sl->epoch;
    int16_t  rx   = sl->win_x, ry = sl->win_y;
    uint16_t rw   = sl->win_w, rh = sl->win_h;
    bool     l_ok = sl->shm_latched;
    int16_t  l_x  = sl->shm_lx, l_y = sl->shm_ly;
    uint16_t l_w  = sl->shm_lw, l_h = sl->shm_lh;
    uint32_t l_fl = sl->shm_lflags;
    uint32_t gw_fs = c->win98_w, gh_fs = c->win98_h;
    pthread_mutex_unlock(&c->lock);

    uint32_t rflg = 0u;
    shm_slot_v2_t sv;
    shm_v2_res_t rc = read_shm_slot_v2(c, (unsigned)sl->index, ep, &sv, false);
    bool have_shm = false;
    if (rc == SHM_V2_OK) {
        rx = sv.x; ry = sv.y; rw = sv.w; rh = sv.h; rflg = sv.flags;
        have_shm = true;
    } else if (rc == SHM_V2_CONTENDED && l_ok) {
        rx = l_x; ry = l_y; rw = l_w; rh = l_h; rflg = l_fl;
        have_shm = true;
    }
    if (have_shm && (rflg & S3SHM_FULLSCREEN) && rx <= 0 && ry <= 0 &&
        gw_fs > 0u && gh_fs > 0u &&
        (int)rx + (int)rw >= (int)gw_fs && (int)ry + (int)rh >= (int)gh_fs) {
        rx = 0;
        ry = 0;
        rw = (uint16_t)gw_fs;
        rh = (uint16_t)gh_fs;
    }
    if (ox) *ox = rx;
    if (oy) *oy = ry;
    if (ow) *ow = rw;
    if (oh) *oh = rh;
    if (oflags) *oflags = rflg;
    return true;
}

static bool slot_is_direct_input_ok_mt(compositor_t *c, portal_slot_t *sl, bool require_focused) {
    if (!sl || !sl->attached || !sl->bound_surf || !sl->bound_surf->surface_res) return false;
    pthread_mutex_lock(&c->lock);
    uint32_t ep    = sl->epoch;
    bool     t_vis = sl->visible;
    bool     t_foc = sl->focused;
    bool     t_pop = sl->is_popup;
    bool     l_ok  = sl->shm_latched;
    bool     l_vis = sl->shm_lvis;
    bool     l_foc = sl->shm_lfoc;
    bool     l_pop = sl->shm_lpop;
    uint32_t l_flg = sl->shm_lflags;
    pthread_mutex_unlock(&c->lock);

    bool vis = false, foc = false, pop = false;
    uint32_t flg = 0u;
    shm_slot_v2_t sv;
    shm_v2_res_t rc = read_shm_slot_v2(c, (unsigned)sl->index, ep, &sv, false);
    if (rc == SHM_V2_OK) {
        vis = sv.visible; foc = sv.focused; pop = sv.is_popup; flg = sv.flags;
    } else if (rc == SHM_V2_CONTENDED && l_ok) {
        vis = l_vis; foc = l_foc; pop = l_pop; flg = l_flg;
    } else if (rc == SHM_V2_INACTIVE || (rc == SHM_V2_CLEARED && l_ok)) {
        return false;
    } else {
        return t_vis && (!require_focused || t_foc || t_pop);
    }
    if (!vis || !(flg & S3SHM_DIRECT_INPUT_OK)) return false;
    if (require_focused && !foc && !pop) return false;
    return true;
}

static inline bool qemu_owns_mouse_btn_mt(const compositor_t *c) {
    return (c->host_mouse_btns & ~c->direct_mouse_btns) != 0u;
}

/* Keep Stage-3 slot yielded to Win98 during Alt+Tab / Super / Ctrl+Alt+Del / Alt+Space until:
 *  - Win98 deactivates the slot (S3SHM_DIRECT_INPUT_OK/focused clears -> clear latch immediately), OR
 *  - Alt/Super is released AND a 350 ms Win98 settle grace expires (or user clicks back in). */
static bool is_sys_combo_escaped_slot_mt(compositor_t *c, int slot_idx) {
    if (c->sys_combo_escape_slot < 0) return false;
    if ((unsigned)c->sys_combo_escape_slot >= STAGE3_MAX_SLOTS ||
        !slot_is_direct_input_ok_mt(c, &c->slots[c->sys_combo_escape_slot], true)) {
        __atomic_store_n(&c->sys_combo_escape_slot, -1, __ATOMIC_RELEASE);
        c->sys_combo_escape_rel_ms = 0ULL;
        return false;
    }
    if (c->host_alt_super_mask != 0u) {
        c->sys_combo_escape_rel_ms = 0ULL;
        return (slot_idx == c->sys_combo_escape_slot);
    }
    uint64_t now = now_ms();
    if (c->sys_combo_escape_rel_ms == 0ULL) {
        c->sys_combo_escape_rel_ms = now;
    }
    if ((now - c->sys_combo_escape_rel_ms) < 350ULL) {
        return (slot_idx == c->sys_combo_escape_slot);
    }
    __atomic_store_n(&c->sys_combo_escape_slot, -1, __ATOMIC_RELEASE);
    c->sys_combo_escape_rel_ms = 0ULL;
    return false;
}

static void wl_seat_clamp_confined_xy_mt(compositor_t *c, wl_surf_state_t *sf,
                                         double *io_sx, double *io_sy) {
    if (!sf || !sf->slot) return;
    if (!c->wl_confined_constraint || !c->wl_confined_constraint->active ||
        c->wl_confined_constraint->surf != sf) {
        return;
    }
    pthread_mutex_lock(&c->lock);
    uint32_t max_w = sf->slot->surf_w ? sf->slot->surf_w : (uint32_t)sf->slot->win_w;
    uint32_t max_h = sf->slot->surf_h ? sf->slot->surf_h : (uint32_t)sf->slot->win_h;
    pthread_mutex_unlock(&c->lock);
    if (max_w > 0u) {
        if (*io_sx < 0.0) *io_sx = 0.0;
        if (*io_sx > (double)(max_w - 1u)) *io_sx = (double)(max_w - 1u);
    }
    if (max_h > 0u) {
        if (*io_sy < 0.0) *io_sy = 0.0;
        if (*io_sy > (double)(max_h - 1u)) *io_sy = (double)(max_h - 1u);
    }
}

static void wl_seat_send_rel_motion_client_mt(compositor_t *c, portal_client_t *cli,
                                              double dx, double dy, bool send_frame) {
    if (!cli || !c->wl_dpy || (dx == 0.0 && dy == 0.0)) return;
    uint64_t utime = now_us();
    uint32_t uhi   = (uint32_t)(utime >> 32);
    uint32_t ulo   = (uint32_t)(utime & 0xFFFFFFFFULL);
    wl_fixed_t fdx = wl_fixed_from_double(dx);
    wl_fixed_t fdy = wl_fixed_from_double(dy);
    bool any_rel = false;
    wl_rel_ptr_res_t *rp;
    wl_list_for_each(rp, &cli->rel_pointers, link) {
        zwp_relative_pointer_v1_send_relative_motion(rp->res, uhi, ulo, fdx, fdy, fdx, fdy);
        any_rel = true;
    }
    if (send_frame && any_rel) {
        wl_ptr_res_t *pr;
        wl_list_for_each(pr, &cli->pointers, link) {
            if (wl_resource_get_version(pr->res) >= WL_POINTER_FRAME_SINCE_VERSION) {
                wl_pointer_send_frame(pr->res);
            }
        }
        wl_display_flush_clients(c->wl_dpy);
    }
}

static void wl_seat_send_x11_btn_mt(compositor_t *c, unsigned int xbtn, bool down) {
    wl_surf_state_t *sf = c->wl_ptr_focus_surf;
    if (!sf || !sf->owner || !c->wl_dpy) return;
    portal_client_t *cli = sf->owner;
    uint32_t ts = (uint32_t)now_ms();

    /* Scroll wheel buttons 4..7 -> wl_pointer.axis_source + axis_discrete + axis + frame (press only) */
    if (xbtn >= 4u && xbtn <= 7u) {
        if (!down) return;
        uint32_t axis = (xbtn == 4u || xbtn == 5u)
                        ? WL_POINTER_AXIS_VERTICAL_SCROLL
                        : WL_POINTER_AXIS_HORIZONTAL_SCROLL;
        int32_t disc  = (xbtn == 4u || xbtn == 6u) ? -1 : 1;
        double  val   = (xbtn == 4u || xbtn == 6u) ? -15.0 : 15.0;
        wl_ptr_res_t *pr;
        wl_list_for_each(pr, &cli->pointers, link) {
            int ver = wl_resource_get_version(pr->res);
            if (ver >= WL_POINTER_AXIS_SOURCE_SINCE_VERSION) {
                wl_pointer_send_axis_source(pr->res, WL_POINTER_AXIS_SOURCE_WHEEL);
            }
            if (ver >= WL_POINTER_AXIS_DISCRETE_SINCE_VERSION) {
                wl_pointer_send_axis_discrete(pr->res, axis, disc);
            }
            wl_pointer_send_axis(pr->res, ts, axis, wl_fixed_from_double(val));
            if (ver >= WL_POINTER_FRAME_SINCE_VERSION) {
                wl_pointer_send_frame(pr->res);
            }
        }
        wl_display_flush_clients(c->wl_dpy);
        return;
    }

    uint32_t lbtn = x11_btn_to_linux(xbtn);
    if (lbtn == 0u || xbtn >= 32u) return;
    uint32_t bit = (1u << xbtn);
    if (down) {
        c->wl_ptr_btns_down |= bit;
    } else {
        if ((c->wl_ptr_btns_down & bit) == 0u) return;
        c->wl_ptr_btns_down &= ~bit;
    }

    uint32_t ser = wl_display_next_serial(c->wl_dpy);
    uint32_t st  = down ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED;
    wl_ptr_res_t *pr;
    wl_list_for_each(pr, &cli->pointers, link) {
        wl_pointer_send_button(pr->res, ser, ts, lbtn, st);
        if (wl_resource_get_version(pr->res) >= WL_POINTER_FRAME_SINCE_VERSION) {
            wl_pointer_send_frame(pr->res);
        }
    }
    wl_display_flush_clients(c->wl_dpy);
}

static void wl_seat_release_ptr_btns_mt(compositor_t *c) {
    uint32_t mask = c->wl_ptr_btns_down;
    c->wl_ptr_btns_down  = 0u;
    c->direct_mouse_btns = 0u;
    c->direct_mouse_slot = -1;
    c->last_xdnd_edge_ms = 0ULL;
    if (mask == 0u) return;

    wl_surf_state_t *sf = c->wl_ptr_focus_surf;
    if (!sf || !sf->owner || !c->wl_dpy) return;
    portal_client_t *cli = sf->owner;
    uint32_t ts = (uint32_t)now_ms();
    bool sent = false;
    for (unsigned btn = 1u; btn < 32u; btn++) {
        if ((mask & (1u << btn)) == 0u) continue;
        uint32_t lbtn = x11_btn_to_linux(btn);
        if (lbtn == 0u) continue;
        uint32_t ser = wl_display_next_serial(c->wl_dpy);
        wl_ptr_res_t *pr;
        wl_list_for_each(pr, &cli->pointers, link) {
            wl_pointer_send_button(pr->res, ser, ts, lbtn, WL_POINTER_BUTTON_STATE_RELEASED);
            if (wl_resource_get_version(pr->res) >= WL_POINTER_FRAME_SINCE_VERSION) {
                wl_pointer_send_frame(pr->res);
            }
            sent = true;
        }
    }
    if (sent) {
        wl_display_flush_clients(c->wl_dpy);
    }
}

static void wl_seat_release_kbd_keys_mt(compositor_t *c) {
    wl_surf_state_t *sf = c->wl_kbd_focus_surf;
    uint32_t ts = (uint32_t)now_ms();
    bool sent = false;
    for (unsigned evk = 0u; evk < 256u; evk++) {
        if (c->wl_keys_down[evk]) {
            c->wl_keys_down[evk] = 0u;
            if (sf && sf->owner && sf->surface_res && c->wl_dpy) {
                uint32_t ser = wl_display_next_serial(c->wl_dpy);
                wl_kbd_res_t *kr;
                wl_list_for_each(kr, &sf->owner->keyboards, link) {
                    wl_keyboard_send_key(kr->res, ser, ts, evk, WL_KEYBOARD_KEY_STATE_RELEASED);
                    sent = true;
                }
            }
        }
    }
    if (sent && c->wl_dpy) {
        wl_display_flush_clients(c->wl_dpy);
    }
}

static void wl_seat_set_pointer_focus_ex(compositor_t *c, wl_surf_state_t *new_sf,
                                         double sx, double sy, bool sync_constraints) {
    if (new_sf && (!new_sf->owner || !new_sf->surface_res)) {
        new_sf = NULL;
    }
    if (new_sf == c->wl_ptr_focus_surf) {
        return;
    }

    wl_surf_state_t *old_sf = c->wl_ptr_focus_surf;
    if (old_sf) {
        if (c->wl_locked_constraint && c->wl_locked_constraint->surf == old_sf) {
            wl_seat_deactivate_constraint_mt(c, c->wl_locked_constraint, false, true);
        }
        if (c->wl_confined_constraint && c->wl_confined_constraint->surf == old_sf) {
            wl_seat_deactivate_constraint_mt(c, c->wl_confined_constraint, false, true);
        }
        if (c->wl_ptr_btns_down != 0u) {
            wl_seat_release_ptr_btns_mt(c);
        }
        if (old_sf->owner && old_sf->surface_res && c->wl_dpy) {
            uint32_t ser = wl_display_next_serial(c->wl_dpy);
            wl_ptr_res_t *pr;
            wl_list_for_each(pr, &old_sf->owner->pointers, link) {
                wl_pointer_send_leave(pr->res, ser, old_sf->surface_res);
                if (wl_resource_get_version(pr->res) >= WL_POINTER_FRAME_SINCE_VERSION) {
                    wl_pointer_send_frame(pr->res);
                }
            }
        }
    }

    c->wl_ptr_focus_surf = new_sf;
    c->wl_ptr_sx         = sx;
    c->wl_ptr_sy         = sy;

    if (new_sf && new_sf->owner && new_sf->surface_res && c->wl_dpy) {
        uint32_t ser = wl_display_next_serial(c->wl_dpy);
        c->wl_ptr_enter_serial = ser;
        wl_ptr_res_t *pr;
        wl_list_for_each(pr, &new_sf->owner->pointers, link) {
            wl_pointer_send_enter(pr->res, ser, new_sf->surface_res,
                                  wl_fixed_from_double(sx), wl_fixed_from_double(sy));
            if (wl_resource_get_version(pr->res) >= WL_POINTER_FRAME_SINCE_VERSION) {
                wl_pointer_send_frame(pr->res);
            }
        }
        apply_active_host_cursor_mt(c);
        if (sync_constraints) {
            wl_seat_sync_constraints_mt(c);
        }
    } else {
        apply_active_host_cursor_mt(c);
    }

    if (c->wl_dpy) {
        wl_display_flush_clients(c->wl_dpy);
    }
}

static void wl_seat_set_pointer_focus(compositor_t *c, wl_surf_state_t *new_sf,
                                      double sx, double sy) {
    wl_seat_set_pointer_focus_ex(c, new_sf, sx, sy, true);
}

static void wl_seat_set_kbd_focus(compositor_t *c, wl_surf_state_t *new_sf) {
    if (new_sf && (!new_sf->owner || !new_sf->surface_res)) {
        new_sf = NULL;
    }
    if (new_sf == c->wl_kbd_focus_surf) {
        return;
    }

    wl_surf_state_t *old_sf = c->wl_kbd_focus_surf;
    if (old_sf) {
        wl_seat_release_kbd_keys_mt(c);
        if (old_sf->owner && old_sf->surface_res && c->wl_dpy) {
            uint32_t ser = wl_display_next_serial(c->wl_dpy);
            wl_kbd_res_t *kr;
            wl_list_for_each(kr, &old_sf->owner->keyboards, link) {
                wl_keyboard_send_leave(kr->res, ser, old_sf->surface_res);
            }
        }
    }

    c->wl_kbd_focus_surf = new_sf;

    if (new_sf && new_sf->owner && new_sf->surface_res && c->wl_dpy) {
        if (c->xdpy) {
            (void)wl_xkb_query_mods(c->xdpy, &c->xkb_mods_depressed, &c->xkb_mods_latched,
                                    &c->xkb_mods_locked, &c->xkb_mods_group);
        }
        struct wl_array empty_keys;
        wl_array_init(&empty_keys);
        uint32_t enter_ser = wl_display_next_serial(c->wl_dpy);
        uint32_t mod_ser   = wl_display_next_serial(c->wl_dpy);
        c->wl_kbd_enter_serial = enter_ser;
        wl_kbd_res_t *kr;
        wl_list_for_each(kr, &new_sf->owner->keyboards, link) {
            wl_keyboard_send_enter(kr->res, enter_ser, new_sf->surface_res, &empty_keys);
            wl_keyboard_send_modifiers(kr->res, mod_ser,
                                       c->xkb_mods_depressed, c->xkb_mods_latched,
                                       c->xkb_mods_locked, c->xkb_mods_group);
        }
        wl_array_release(&empty_keys);
    }

    if (c->wl_dpy) {
        wl_display_flush_clients(c->wl_dpy);
    }
}

static void wl_seat_warp_to_constraint_hint_mt(compositor_t *c, wl_ptr_constraint_t *pc) {
    if (c->shutting_down || !c->xdpy || !c->xwin || !pc || !pc->surf || !pc->surf->slot) return;
    /* Wayland pointer-constraints-unstable-v1 spec: strictly double-buffered, use committed hint ONLY */
    if (!pc->has_hint) return;
    if (!slot_is_direct_input_ok_mt(c, pc->surf->slot, true)) return;

    int16_t rx = 0, ry = 0;
    uint16_t rw = 0, rh = 0;
    if (!get_slot_guest_rect_mt(c, pc->surf->slot, &rx, &ry, &rw, &rh, NULL)) return;

    pthread_mutex_lock(&c->lock);
    uint32_t surf_w = pc->surf->slot->surf_w;
    uint32_t surf_h = pc->surf->slot->surf_h;
    pthread_mutex_unlock(&c->lock);

    double surf_hx = pc->hint_x;
    double surf_hy = pc->hint_y;
    double gx_off  = surf_hx;
    double gy_off  = surf_hy;
    if (surf_w > 0u && surf_h > 0u && (surf_w != (uint32_t)rw || surf_h != (uint32_t)rh)) {
        gx_off = surf_hx * (double)rw / (double)surf_w;
        gy_off = surf_hy * (double)rh / (double)surf_h;
    }
    if (rw > 0u) {
        if (gx_off < 0.0) gx_off = 0.0;
        if (gx_off > (double)(rw - 1u)) gx_off = (double)(rw - 1u);
    }
    if (rh > 0u) {
        if (gy_off < 0.0) gy_off = 0.0;
        if (gy_off > (double)(rh - 1u)) gy_off = (double)(rh - 1u);
    }
    uint32_t clamp_sw = surf_w ? surf_w : (uint32_t)rw;
    uint32_t clamp_sh = surf_h ? surf_h : (uint32_t)rh;
    if (clamp_sw > 0u) {
        if (surf_hx < 0.0) surf_hx = 0.0;
        if (surf_hx > (double)(clamp_sw - 1u)) surf_hx = (double)(clamp_sw - 1u);
    }
    if (clamp_sh > 0u) {
        if (surf_hy < 0.0) surf_hy = 0.0;
        if (surf_hy > (double)(clamp_sh - 1u)) surf_hy = (double)(clamp_sh - 1u);
    }

    int host_x = 0, host_y = 0;
    if (!guest_to_host_xy_mt(c, (double)rx + gx_off, (double)ry + gy_off, &host_x, &host_y)) return;

    c->ignore_warp_host_x = host_x;
    c->ignore_warp_host_y = host_y;
    c->ignore_warp_active = true;
    XWarpPointer(c->xdpy, None, c->xwin, 0, 0, 0, 0, host_x, host_y);
    XFlush(c->xdpy);
    c->last_host_mx = host_x;
    c->last_host_my = host_y;
    update_gl_cursor_pos_mt(c, host_x, host_y);
    qemu_send_mouse_move(c, host_x, host_y);

    if (c->wl_ptr_focus_surf == pc->surf && pc->surf->owner && c->wl_dpy) {
        c->wl_ptr_sx = surf_hx;
        c->wl_ptr_sy = surf_hy;
        uint32_t ts = (uint32_t)now_ms();
        wl_ptr_res_t *pr;
        wl_list_for_each(pr, &pc->surf->owner->pointers, link) {
            wl_pointer_send_motion(pr->res, ts, wl_fixed_from_double(surf_hx),
                                   wl_fixed_from_double(surf_hy));
            if (wl_resource_get_version(pr->res) >= WL_POINTER_FRAME_SINCE_VERSION) {
                wl_pointer_send_frame(pr->res);
            }
        }
        wl_display_flush_clients(c->wl_dpy);
    }
}

static void cancel_pending_portal_motion_mt(compositor_t *c) {
    if (c->portal_mouse_flush_src) {
        g_source_remove(c->portal_mouse_flush_src);
        c->portal_mouse_flush_src = 0;
    }
    c->pending_portal_motion = false;
    c->pending_portal_rdx    = 0.0;
    c->pending_portal_rdy    = 0.0;
}

static void cancel_pending_fps_rel_mt(compositor_t *c) {
    if (c->fps_mouse_flush_src) {
        g_source_remove(c->fps_mouse_flush_src);
        c->fps_mouse_flush_src = 0;
    }
    c->pending_w98_dx    = 0;
    c->pending_w98_dy    = 0;
    c->pending_wl_rel_dx = 0.0;
    c->pending_wl_rel_dy = 0.0;
}

static void flush_pending_fps_rel_mt(compositor_t *c);

static void wl_seat_deactivate_constraint_mt(compositor_t *c, wl_ptr_constraint_t *pc,
                                             bool allow_warp, bool send_event) {
    if (!pc || !pc->active) return;
    bool was_lock = pc->is_lock;
    if (was_lock) {
        /* Flush any buffered 1ms FPS relative deltas BEFORE clearing lock state! */
        flush_pending_fps_rel_mt(c);
    }
    pc->active = false;
    if (c->wl_locked_constraint == pc) {
        c->wl_locked_constraint = NULL;
    }
    if (c->wl_confined_constraint == pc) {
        c->wl_confined_constraint = NULL;
    }
    if (was_lock) {
        sync_win98_rel_mode_mt(c);
        if (allow_warp) {
            wl_seat_warp_to_constraint_hint_mt(c, pc);
        }
        apply_active_host_cursor_mt(c);
        fprintf(stderr, "[win98-compositor] Native Wayland zwp_locked_pointer_v1 -> UNLOCKED\n");
    } else {
        fprintf(stderr, "[win98-compositor] Native Wayland zwp_confined_pointer_v1 -> UNCONFINED\n");
    }
    if (send_event && pc->res && c->wl_dpy) {
        if (was_lock) {
            zwp_locked_pointer_v1_send_unlocked(pc->res);
        } else {
            zwp_confined_pointer_v1_send_unconfined(pc->res);
        }
        wl_display_flush_clients(c->wl_dpy);
    }
    if (pc->lifetime == ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_ONESHOT) {
        pc->spent = true;
        if (pc->surf && pc->surf->ptr_constraint == pc) {
            pc->surf->ptr_constraint = NULL;
        }
        pc->surf = NULL;
    }
    recompute_slot_occlusion_mt(c);
}

static int find_direct_kb_slot_mt(compositor_t *c);
static int find_direct_mouse_slot_mt(compositor_t *c, int mx, int my, int *out_lx, int *out_ly);

static void wl_seat_sync_constraints_mt(compositor_t *c) {
    if (c->shutting_down || !c->has_focus || c->win98_rel_active || c->direct_wm_drag_active) {
        if (c->wl_locked_constraint) {
            wl_seat_deactivate_constraint_mt(c, c->wl_locked_constraint, false, true);
        }
        if (c->wl_confined_constraint) {
            wl_seat_deactivate_constraint_mt(c, c->wl_confined_constraint, false, true);
        }
        return;
    }

    wl_surf_state_t *cand = NULL;
    if (c->wl_ptr_focus_surf && c->wl_ptr_focus_surf->ptr_constraint &&
        !c->wl_ptr_focus_surf->ptr_constraint->spent &&
        c->wl_ptr_focus_surf->ptr_constraint->pointer_res != NULL &&
        c->wl_ptr_focus_surf->slot &&
        !is_sys_combo_escaped_slot_mt(c, c->wl_ptr_focus_surf->slot->index) &&
        slot_is_direct_input_ok_mt(c, c->wl_ptr_focus_surf->slot, true)) {
        cand = c->wl_ptr_focus_surf;
    } else {
        int kb_slot = find_direct_kb_slot_mt(c);
        if (kb_slot >= 0 && !is_sys_combo_escaped_slot_mt(c, kb_slot) &&
            c->slots[kb_slot].bound_surf &&
            c->slots[kb_slot].bound_surf->ptr_constraint &&
            !c->slots[kb_slot].bound_surf->ptr_constraint->spent &&
            c->slots[kb_slot].bound_surf->ptr_constraint->pointer_res != NULL) {
            wl_ptr_constraint_t *kpc = c->slots[kb_slot].bound_surf->ptr_constraint;
            if (kpc->is_lock) {
                cand = c->slots[kb_slot].bound_surf;
            } else {
                /* Confine only when fullscreen or host pointer is already inside the slot
                 * (never steal Win98 desktop/taskbar pointer for a windowed confine_pointer!) */
                uint32_t kflg = 0u;
                (void)get_slot_guest_rect_mt(c, &c->slots[kb_slot], NULL, NULL, NULL, NULL, &kflg);
                if ((kflg & S3SHM_FULLSCREEN) ||
                    find_direct_mouse_slot_mt(c, c->last_host_mx, c->last_host_my, NULL, NULL) == kb_slot) {
                    cand = c->slots[kb_slot].bound_surf;
                }
            }
        }
    }

    wl_ptr_constraint_t *want_pc = (cand && cand->ptr_constraint &&
                                    !cand->ptr_constraint->spent &&
                                    cand->ptr_constraint->pointer_res != NULL)
                                   ? cand->ptr_constraint : NULL;
    if (want_pc && c->user_manual_unlock &&
        (c->manual_unlock_slot < 0 ||
         (want_pc->surf && want_pc->surf->slot &&
          want_pc->surf->slot->index == c->manual_unlock_slot))) {
        want_pc = NULL;
    }

    if (c->wl_locked_constraint && c->wl_locked_constraint != want_pc) {
        wl_seat_deactivate_constraint_mt(c, c->wl_locked_constraint, false, true);
    }
    if (c->wl_confined_constraint && c->wl_confined_constraint != want_pc) {
        wl_seat_deactivate_constraint_mt(c, c->wl_confined_constraint, false, true);
    }

    if (!want_pc || !want_pc->res || !want_pc->pointer_res || !want_pc->surf || !want_pc->surf->surface_res) {
        return;
    }
    /* Never steal pointer focus or engage a new lock/confinement while QEMU owns a held mouse button
     * (e.g. clicking an unfocused Stage-3 window activates it mid-press before ButtonRelease arrives!) */
    if (!want_pc->active && qemu_owns_mouse_btn_mt(c)) {
        return;
    }

    /* Protocol guarantee: constrained surface MUST have pointer focus BEFORE locked/confined is sent */
    if (c->wl_ptr_focus_surf != want_pc->surf) {
        double esx = 0.0, esy = 0.0;
        if (want_pc->surf->slot) {
            int16_t rx = 0, ry = 0;
            uint16_t rw = 0, rh = 0;
            if (get_slot_guest_rect_mt(c, want_pc->surf->slot, &rx, &ry, &rw, &rh, NULL)) {
                int gx = 0, gy = 0;
                if (host_to_guest_xy_mt(c, c->last_host_mx, c->last_host_my, &gx, &gy) &&
                    gx >= (int)rx && gy >= (int)ry &&
                    gx < (int)rx + (int)rw && gy < (int)ry + (int)rh) {
                    esx = (double)(gx - (int)rx);
                    esy = (double)(gy - (int)ry);
                } else {
                    esx = (double)rw * 0.5;
                    esy = (double)rh * 0.5;
                }
            }
        }
        wl_seat_set_pointer_focus_ex(c, want_pc->surf, esx, esy, false);
    }

    if (!want_pc->active) {
        if (want_pc->is_lock) {
            c->wl_locked_constraint = want_pc;
            want_pc->active = true;
            c->portal_rel_lock_ms = now_ms();
            c->pending_mouse = false;
            if (c->mouse_flush_src) {
                g_source_remove(c->mouse_flush_src);
                c->mouse_flush_src = 0;
            }
            cancel_pending_portal_motion_mt(c);
            sync_win98_rel_mode_mt(c);
            if (want_pc->res && c->wl_dpy) {
                zwp_locked_pointer_v1_send_locked(want_pc->res);
                wl_display_flush_clients(c->wl_dpy);
            }
            recompute_slot_occlusion_mt(c);
            fprintf(stderr, "[win98-compositor] Native Wayland zwp_locked_pointer_v1 -> LOCKED (slot=%d)\n",
                    want_pc->surf->slot ? want_pc->surf->slot->index : -1);
        } else {
            c->wl_confined_constraint = want_pc;
            want_pc->active = true;
            if (want_pc->res && c->wl_dpy) {
                zwp_confined_pointer_v1_send_confined(want_pc->res);
                wl_display_flush_clients(c->wl_dpy);
            }
            fprintf(stderr, "[win98-compositor] Native Wayland zwp_confined_pointer_v1 -> CONFINED (slot=%d)\n",
                    want_pc->surf->slot ? want_pc->surf->slot->index : -1);
        }
    }
}

static void wl_seat_detach_surface_mt(compositor_t *c, wl_surf_state_t *sf) {
    if (!sf) return;
    if (sf->ptr_constraint) {
        wl_ptr_constraint_t *pc = sf->ptr_constraint;
        if (c->wl_locked_constraint == pc || c->wl_confined_constraint == pc) {
            wl_seat_deactivate_constraint_mt(c, pc, false, true);
        }
    }
    if (sf->slot) {
        int sidx = sf->slot->index;
        if (c->manual_lock_slot == sidx) {
            c->manual_lock_slot = -1;
            c->manual_rel_lock  = false;
        }
        if (c->manual_unlock_slot == sidx) {
            c->user_manual_unlock = false;
            c->manual_unlock_slot = -1;
        }
        if (c->sys_combo_escape_slot == sidx) {
            __atomic_store_n(&c->sys_combo_escape_slot, -1, __ATOMIC_RELEASE);
            c->sys_combo_escape_rel_ms = 0ULL;
        }
        if (c->portal_rel_slot == sidx) {
            c->portal_rel_slot = -1;
        }
        if (c->direct_mouse_slot == sidx) {
            wl_seat_release_ptr_btns_mt(c);
            c->direct_mouse_slot = -1;
        }
        if (c->last_direct_mouse_slot == sidx) {
            c->last_direct_mouse_slot = -1;
        }
    }
    if (c->wl_ptr_focus_surf == sf) {
        cancel_pending_portal_motion_mt(c);
        cancel_pending_fps_rel_mt(c);
        wl_seat_set_pointer_focus_ex(c, NULL, 0.0, 0.0, false);
    }
    if (c->wl_kbd_focus_surf == sf) {
        wl_seat_set_kbd_focus(c, NULL);
    }
    sync_win98_rel_mode_mt(c);
}

static void client_detach_seat_mt(compositor_t *c, portal_client_t *cli) {
    if (!cli) return;
    if (c->wl_locked_constraint && c->wl_locked_constraint->owner == cli) {
        wl_seat_deactivate_constraint_mt(c, c->wl_locked_constraint, false, false);
    }
    if (c->wl_confined_constraint && c->wl_confined_constraint->owner == cli) {
        wl_seat_deactivate_constraint_mt(c, c->wl_confined_constraint, false, false);
    }
    if (c->wl_ptr_focus_surf && c->wl_ptr_focus_surf->owner == cli) {
        cancel_pending_portal_motion_mt(c);
        cancel_pending_fps_rel_mt(c);
        c->wl_ptr_btns_down  = 0u;
        c->direct_mouse_btns = 0u;
        c->direct_mouse_slot = -1;
        wl_seat_set_pointer_focus_ex(c, NULL, 0.0, 0.0, false);
    }
    if (c->wl_kbd_focus_surf && c->wl_kbd_focus_surf->owner == cli) {
        memset(c->wl_keys_down, 0, sizeof(c->wl_keys_down));
        wl_seat_set_kbd_focus(c, NULL);
    }
    client_cancel_cursor_hot_timer_mt(cli);
    cli->cursor_surf      = NULL;
    cli->last_cursor_surf = NULL;
    cli->cursor_hidden    = false;
    cli->cursor_blank   = false;
    cli->cursor_has_set = false;
    cli->cursor_x11     = None;

    wl_seat_res_t *sr, *sr_tmp;
    wl_list_for_each_safe(sr, sr_tmp, &cli->seats, link) {
        wl_list_remove(&sr->link);
        wl_list_init(&sr->link);
        sr->owner = NULL;
    }
    wl_ptr_res_t *pr, *pr_tmp;
    wl_list_for_each_safe(pr, pr_tmp, &cli->pointers, link) {
        wl_list_remove(&pr->link);
        wl_list_init(&pr->link);
        pr->owner = NULL;
    }
    wl_kbd_res_t *kr, *kr_tmp;
    wl_list_for_each_safe(kr, kr_tmp, &cli->keyboards, link) {
        wl_list_remove(&kr->link);
        wl_list_init(&kr->link);
        kr->owner = NULL;
    }
    wl_rel_ptr_res_t *rp, *rp_tmp;
    wl_list_for_each_safe(rp, rp_tmp, &cli->rel_pointers, link) {
        wl_list_remove(&rp->link);
        wl_list_init(&rp->link);
        rp->owner = NULL;
    }
    sync_win98_rel_mode_mt(c);
    apply_active_host_cursor_mt(c);
}

static void notify_portal_unlock_mt(compositor_t *c, int slot) {
    if (slot < 0 || (unsigned)slot >= STAGE3_MAX_SLOTS) return;
    portal_slot_t *sl = &c->slots[slot];
    if (!sl->attached || !sl->owner_client || sl->owner_client->ctrl_fd < 0) return;
    stage3_ctrl_msg_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.magic = STAGE3_CTRL_MAGIC;
    ev.cmd   = S3EVT_MOUSE_UNLOCK;
    ev.slot  = (uint16_t)slot;
    ssize_t wr = send(sl->owner_client->ctrl_fd, &ev, sizeof(ev), MSG_NOSIGNAL | MSG_DONTWAIT);
    (void)wr;
}

static void wl_seat_check_focus_loss_mt(compositor_t *c) {
    if (c->shutting_down) return;
    if (c->wl_locked_constraint && c->wl_locked_constraint->active) {
        wl_surf_state_t *lsf = c->wl_locked_constraint->surf;
        if (!lsf || !lsf->slot ||
            is_sys_combo_escaped_slot_mt(c, lsf->slot->index) ||
            !slot_is_direct_input_ok_mt(c, lsf->slot, true)) {
            wl_seat_deactivate_constraint_mt(c, c->wl_locked_constraint, false, true);
        }
    }
    if (c->manual_lock_slot >= 0 && (unsigned)c->manual_lock_slot < STAGE3_MAX_SLOTS) {
        if (is_sys_combo_escaped_slot_mt(c, c->manual_lock_slot) ||
            !slot_is_direct_input_ok_mt(c, &c->slots[c->manual_lock_slot], true)) {
            c->manual_lock_slot = -1;
            c->manual_rel_lock  = false;
            sync_win98_rel_mode_mt(c);
        }
    }
    if (c->portal_rel_slot >= 0 && (unsigned)c->portal_rel_slot < STAGE3_MAX_SLOTS) {
        if (is_sys_combo_escaped_slot_mt(c, c->portal_rel_slot) ||
            !slot_is_direct_input_ok_mt(c, &c->slots[c->portal_rel_slot], true)) {
            notify_portal_unlock_mt(c, c->portal_rel_slot);
            set_portal_rel_lock_mt(c, -1);
        }
    }
    if (c->wl_confined_constraint && c->wl_confined_constraint->active) {
        wl_surf_state_t *csf = c->wl_confined_constraint->surf;
        if (!csf || !csf->slot ||
            is_sys_combo_escaped_slot_mt(c, csf->slot->index) ||
            !slot_is_direct_input_ok_mt(c, csf->slot, true)) {
            wl_seat_deactivate_constraint_mt(c, c->wl_confined_constraint, false, true);
        }
    }

    /* Drop native Win98 FPS relative mode BEFORE probing Stage-3 focus/constraints so
     * Alt-Tabbing from a native Win98 FPS game back to a Stage-3 FPS game immediately re-locks! */
    sync_win98_rel_mode_mt(c);

    int kb_slot = find_direct_kb_slot_mt(c);
    if (c->user_manual_unlock && kb_slot != c->manual_unlock_slot) {
        c->user_manual_unlock = false;
        c->manual_unlock_slot = -1;
    }
    if (kb_slot < 0) {
        if (c->wl_kbd_focus_surf != NULL) {
            wl_seat_set_kbd_focus(c, NULL);
        }
    } else if (c->has_focus && c->slots[kb_slot].bound_surf != c->wl_kbd_focus_surf) {
        wl_seat_set_kbd_focus(c, c->slots[kb_slot].bound_surf);
    }

    if (c->wl_ptr_focus_surf != NULL) {
        wl_surf_state_t *psf = c->wl_ptr_focus_surf;
        if (!psf->slot ||
            is_sys_combo_escaped_slot_mt(c, psf->slot->index) ||
            !slot_is_direct_input_ok_mt(c, psf->slot, false)) {
            cancel_pending_portal_motion_mt(c);
            wl_seat_set_pointer_focus_ex(c, NULL, 0.0, 0.0, false);
            c->last_direct_mouse_slot = -1;
        }
    }

    wl_seat_sync_constraints_mt(c);
    sync_win98_rel_mode_mt(c);
}

static void clear_client_direct_state_mt(compositor_t *c, portal_client_t *cli) {
    if (!cli) return;
    if (c->manual_lock_slot >= 0 && (unsigned)c->manual_lock_slot < STAGE3_MAX_SLOTS &&
        c->slots[c->manual_lock_slot].owner_client == cli) {
        c->manual_lock_slot = -1;
        c->manual_rel_lock  = false;
    }
    if (c->portal_rel_slot >= 0 && (unsigned)c->portal_rel_slot < STAGE3_MAX_SLOTS &&
        c->slots[c->portal_rel_slot].owner_client == cli) {
        set_portal_rel_lock_mt(c, -1);
    }
    if (c->low_lat_hint_slot >= 0 && (unsigned)c->low_lat_hint_slot < STAGE3_MAX_SLOTS &&
        c->slots[c->low_lat_hint_slot].owner_client == cli) {
        set_low_lat_hint_mt(c, -1);
    }
    if (c->direct_mouse_slot >= 0 && (unsigned)c->direct_mouse_slot < STAGE3_MAX_SLOTS &&
        c->slots[c->direct_mouse_slot].owner_client == cli) {
        wl_seat_release_ptr_btns_mt(c);
        c->direct_mouse_slot = -1;
    }
    if (c->last_direct_mouse_slot >= 0 && (unsigned)c->last_direct_mouse_slot < STAGE3_MAX_SLOTS &&
        c->slots[c->last_direct_mouse_slot].owner_client == cli) {
        c->last_direct_mouse_slot = -1;
    }
}

static bool any_active_slot_wants_tearing_mt(compositor_t *c) {
    int locked_slot = wl_get_locked_slot_idx_mt(c);
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        portal_slot_t *sl = &c->slots[i];
        pthread_mutex_lock(&c->lock);
        bool att   = sl->attached;
        bool hasc  = sl->has_content;
        bool occ   = sl->occluded;
        bool tear  = sl->tearing_async;
        bool vis   = sl->visible;
        bool foc   = sl->focused;
        bool pop   = sl->is_popup;
        uint32_t ep = sl->epoch;
        bool l_ok  = sl->shm_latched;
        bool l_vis = sl->shm_lvis;
        bool l_foc = sl->shm_lfoc;
        bool l_pop = sl->shm_lpop;
        uint32_t l_flg = sl->shm_lflags;
        pthread_mutex_unlock(&c->lock);
        if (!att || !hasc || occ || !tear) continue;
        uint32_t flg = 0u;
        shm_slot_v2_t sv;
        shm_v2_res_t rc = read_shm_slot_v2(c, i, ep, &sv, false);
        if (rc == SHM_V2_OK) {
            vis = sv.visible; foc = sv.focused; pop = sv.is_popup; flg = sv.flags;
        } else if (rc == SHM_V2_CONTENDED && l_ok) {
            vis = l_vis; foc = l_foc; pop = l_pop; flg = l_flg;
        } else if (rc == SHM_V2_INACTIVE || (rc == SHM_V2_CLEARED && l_ok)) {
            vis = false;
        }
        if (vis && !pop && (foc || (int)i == locked_slot || (flg & S3SHM_FULLSCREEN))) {
            return true;
        }
    }
    return false;
}

static void update_low_latency_present_mt(compositor_t *c) {
    bool want_grab   = (wl_get_locked_surf_mt(c) != NULL || c->win98_rel_active);
    bool want_tear   = any_active_slot_wants_tearing_mt(c);
    bool fs_hid_cur  = false;
    if (c->wl_ptr_focus_surf && c->wl_ptr_focus_surf->owner &&
        c->wl_ptr_focus_surf->owner->cursor_has_set &&
        (c->wl_ptr_focus_surf->owner->cursor_hidden || c->wl_ptr_focus_surf->owner->cursor_blank) &&
        c->wl_ptr_focus_surf->slot) {
        uint32_t flg = 0u;
        if (get_slot_guest_rect_mt(c, c->wl_ptr_focus_surf->slot, NULL, NULL, NULL, NULL, &flg) &&
            (flg & S3SHM_FULLSCREEN)) {
            fs_hid_cur = true;
        }
    }
    bool want_lowlat = want_grab || (c->low_lat_hint_slot >= 0) || want_tear || fs_hid_cur;
    pthread_mutex_lock(&c->lock);
    c->low_latency_present = want_lowlat;
    pthread_mutex_unlock(&c->lock);
}

static void update_pointer_grab_mt(compositor_t *c) {
    if (c->shutting_down) return;
    update_low_latency_present_mt(c);
    if (!c->xdpy || !c->xwin) return;
    bool want_grab = (wl_get_locked_surf_mt(c) != NULL || c->win98_rel_active);
    if (want_grab && !c->pointer_grabbed) {
        int rc = XGrabPointer(c->xdpy, c->xwin, False,
                              ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                              GrabModeAsync, GrabModeAsync,
                              c->xwin, c->invis_cursor, CurrentTime);
        if (rc == GrabSuccess) {
            c->pointer_grabbed = true;
            c->applied_x11_cursor = c->invis_cursor;
            if (c->use_gl_cursor) {
                apply_active_host_cursor_mt(c);
            }
        }
        XFlush(c->xdpy);
    } else if (!want_grab && c->pointer_grabbed) {
        XUngrabPointer(c->xdpy, CurrentTime);
        c->pointer_grabbed = false;
        c->applied_x11_cursor = None;
        sync_gl_cursor_pos_from_x11_mt(c);
        apply_active_host_cursor_mt(c);
        XFlush(c->xdpy);
    }
}

static void set_low_lat_hint_mt(compositor_t *c, int slot) {
    int target = -1;
    if (slot >= 0 && (unsigned)slot < STAGE3_MAX_SLOTS &&
        c->slots[slot].attached && c->slots[slot].owner_client != NULL) {
        target = slot;
    }
    if (target != c->low_lat_hint_slot) {
        c->low_lat_hint_slot = target;
        fprintf(stderr, "[win98-compositor] Fullscreen low-latency present -> %s (slot=%d)\n",
                (target >= 0)
                    ? (c->allow_tearing ? "ON (eglSwapInterval=0)" : "ON (1-frame low-queue VSync)")
                    : "OFF",
                target);
    }
    update_pointer_grab_mt(c);
}

/* Native Wayland Direct Input: find the focused Stage-3 slot cleared by portal98.exe
 * for bare-metal direct input (S3SHM_DIRECT_INPUT_OK in IVSHMEM) with a bound wl_surface. */
static int find_direct_kb_slot_mt(compositor_t *c) {
    wl_surf_state_t *lsf = wl_get_locked_surf_mt(c);
    if (lsf && lsf->slot && lsf->slot->attached &&
        !is_sys_combo_escaped_slot_mt(c, lsf->slot->index)) {
        return lsf->slot->index;
    }
    if (c->win98_rel_active || c->direct_wm_drag_active) return -1;
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        portal_slot_t *sl = &c->slots[i];
        if (!sl->attached || !sl->owner_client || !sl->bound_surf || !sl->bound_surf->surface_res) {
            continue;
        }
        if (is_sys_combo_escaped_slot_mt(c, (int)i)) continue;
        pthread_mutex_lock(&c->lock);
        uint32_t ep    = sl->epoch;
        bool     l_ok  = sl->shm_latched;
        bool     l_vis = sl->shm_lvis;
        bool     l_foc = sl->shm_lfoc;
        bool     l_pop = sl->shm_lpop;
        uint32_t l_flg = sl->shm_lflags;
        pthread_mutex_unlock(&c->lock);

        bool vis = false, foc = false, pop = false;
        uint32_t flg = 0u;
        shm_slot_v2_t sv;
        shm_v2_res_t rc = read_shm_slot_v2(c, i, ep, &sv, false);
        if (rc == SHM_V2_OK) {
            vis = sv.visible; foc = sv.focused; pop = sv.is_popup; flg = sv.flags;
        } else if (rc == SHM_V2_CONTENDED && l_ok) {
            vis = l_vis; foc = l_foc; pop = l_pop; flg = l_flg;
        } else {
            continue;
        }
        if (vis && foc && !pop && (flg & S3SHM_DIRECT_INPUT_OK)) {
            return (int)i;
        }
    }
    return -1;
}

static int find_direct_mouse_slot_mt(compositor_t *c, int mx, int my, int *out_lx, int *out_ly) {
    if (wl_get_locked_surf_mt(c) != NULL || c->win98_rel_active ||
        c->direct_wm_drag_active || qemu_owns_mouse_btn_mt(c)) {
        return -1;
    }
    int gx = 0, gy = 0;
    if (!host_to_guest_xy_mt(c, mx, my, &gx, &gy)) return -1;

    /* Coexistence Rule #5: keep routing to captured slot while any direct mouse button is held */
    if (c->direct_mouse_btns != 0u && c->direct_mouse_slot >= 0 &&
        (unsigned)c->direct_mouse_slot < STAGE3_MAX_SLOTS) {
        unsigned cs = (unsigned)c->direct_mouse_slot;
        portal_slot_t *sl = &c->slots[cs];
        if (sl->attached && sl->owner_client && sl->bound_surf && sl->bound_surf->surface_res &&
            !is_sys_combo_escaped_slot_mt(c, (int)cs)) {
            pthread_mutex_lock(&c->lock);
            uint32_t ep    = sl->epoch;
            bool     l_ok  = sl->shm_latched;
            int16_t  l_x   = sl->shm_lx, l_y = sl->shm_ly;
            uint16_t l_w   = sl->shm_lw, l_h = sl->shm_lh;
            bool     l_vis = sl->shm_lvis;
            uint32_t l_flg = sl->shm_lflags;
            uint32_t gw_fs = c->win98_w, gh_fs = c->win98_h;
            pthread_mutex_unlock(&c->lock);

            int16_t sx = 0, sy = 0;
            uint16_t sw = 0, sh = 0;
            bool vis = false;
            uint32_t flg = 0u;
            bool got_cs = false;
            shm_slot_v2_t sv;
            shm_v2_res_t rc = read_shm_slot_v2(c, cs, ep, &sv, false);
            if (rc == SHM_V2_OK) {
                sx = sv.x; sy = sv.y; sw = sv.w; sh = sv.h; vis = sv.visible; flg = sv.flags;
                got_cs = true;
            } else if (rc == SHM_V2_CONTENDED && l_ok) {
                sx = l_x; sy = l_y; sw = l_w; sh = l_h; vis = l_vis; flg = l_flg;
                got_cs = true;
            }
            if (got_cs && vis && (flg & S3SHM_DIRECT_INPUT_OK)) {
                if ((flg & S3SHM_FULLSCREEN) && sx <= 0 && sy <= 0 &&
                    gw_fs > 0u && gh_fs > 0u &&
                    (int)sx + (int)sw >= (int)gw_fs && (int)sy + (int)sh >= (int)gh_fs) {
                    sx = 0; sy = 0;
                }
                if (out_lx) *out_lx = gx - (int)sx;
                if (out_ly) *out_ly = gy - (int)sy;
                return (int)cs;
            }
        }
        wl_seat_release_ptr_btns_mt(c);
    }

    int wa_l = 0, wa_t = 0, wa_r = 0, wa_b = 0;
    bool have_wa = read_shm_workarea(c, &wa_l, &wa_t, &wa_r, &wa_b);

    int best = -1, best_prio = -1, best_lx = 0, best_ly = 0;
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        portal_slot_t *sl = &c->slots[i];
        if (!sl->attached || !sl->owner_client || !sl->bound_surf || !sl->bound_surf->surface_res) {
            continue;
        }
        if (is_sys_combo_escaped_slot_mt(c, (int)i)) continue;
        pthread_mutex_lock(&c->lock);
        uint32_t ep    = sl->epoch;
        bool     l_ok  = sl->shm_latched;
        int16_t  l_x   = sl->shm_lx, l_y = sl->shm_ly;
        uint16_t l_w   = sl->shm_lw, l_h = sl->shm_lh;
        bool     l_vis = sl->shm_lvis;
        bool     l_foc = sl->shm_lfoc;
        bool     l_pop = sl->shm_lpop;
        uint32_t l_flg = sl->shm_lflags;
        uint32_t gw_fs = c->win98_w, gh_fs = c->win98_h;
        pthread_mutex_unlock(&c->lock);

        int16_t sx = 0, sy = 0;
        uint16_t sw = 0, sh = 0;
        bool vis = false, foc = false, pop = false;
        uint32_t flg = 0u;
        shm_slot_v2_t sv;
        shm_v2_res_t rc = read_shm_slot_v2(c, i, ep, &sv, false);
        if (rc == SHM_V2_OK) {
            sx = sv.x; sy = sv.y; sw = sv.w; sh = sv.h;
            vis = sv.visible; foc = sv.focused; pop = sv.is_popup; flg = sv.flags;
        } else if (rc == SHM_V2_CONTENDED && l_ok) {
            sx = l_x; sy = l_y; sw = l_w; sh = l_h;
            vis = l_vis; foc = l_foc; pop = l_pop; flg = l_flg;
        } else {
            continue;
        }
        if (!vis || sw == 0u || sh == 0u || !(flg & S3SHM_DIRECT_INPUT_OK)) continue;

        int lx = gx - (int)sx;
        int ly = gy - (int)sy;
        if (lx < 0 || ly < 0 || lx >= (int)sw || ly >= (int)sh) continue;

        bool is_fs = (flg & S3SHM_FULLSCREEN) != 0u;
        if (is_fs && sx <= 0 && sy <= 0 &&
            gw_fs > 0u && gh_fs > 0u &&
            (int)sx + (int)sw >= (int)gw_fs && (int)sy + (int)sh >= (int)gh_fs) {
            sx = 0; sy = 0;
            sw = (uint16_t)gw_fs; sh = (uint16_t)gh_fs;
            lx = gx; ly = gy;
        }
        /* Respect Win98 taskbar/workarea for non-fullscreen, non-popup windows! */
        if (!is_fs && !pop && have_wa) {
            if (gx < wa_l || gy < wa_t || gx >= wa_r || gy >= wa_b) continue;
        }
        /* Keep outer 5px CSD resize borders on Win98 WM_NCHITTEST (except top-right caption buttons) */
        if (!is_fs && !pop && (flg & S3SHM_CSD_MODE) && !(flg & S3SHM_MAXIMIZED)) {
            bool in_cap_btns = (ly >= 0 && ly < 32 && lx >= (int)sw - 140 && lx < (int)sw);
            if (!in_cap_btns && (lx < 5 || ly < 5 || lx >= (int)sw - 5 || ly >= (int)sh - 5)) {
                continue;
            }
        }
        int prio = (pop ? 4 : 0) + (foc ? 2 : 0) + 1;
        if (prio > best_prio) {
            best_prio = prio;
            best = (int)i;
            best_lx = lx;
            best_ly = ly;
        }
    }
    if (best >= 0) {
        if (out_lx) *out_lx = best_lx;
        if (out_ly) *out_ly = best_ly;
    }
    return best;
}

static bool try_dispatch_direct_motion_mt(compositor_t *c, int mx, int my,
                                          double raw_dx, double raw_dy) {
    c->last_host_mx = mx;
    c->last_host_my = my;
    int lx = 0, ly = 0;
    int dslot = find_direct_mouse_slot_mt(c, mx, my, &lx, &ly);
    if (dslot >= 0) {
        portal_slot_t *sl = &c->slots[dslot];
        wl_surf_state_t *sf = sl->bound_surf;
        if (!sf || !sf->owner || !sf->surface_res) {
            c->last_direct_mouse_slot = -1;
            wl_seat_set_pointer_focus(c, NULL, 0.0, 0.0);
            return false;
        }
        c->pending_mouse = false;
        if (c->mouse_flush_src) {
            g_source_remove(c->mouse_flush_src);
            c->mouse_flush_src = 0;
        }
        /* Park Win98 cursor ONCE on entering a new direct slot so Win98 never fights */
        if (dslot != c->last_direct_mouse_slot) {
            qemu_send_mouse_move(c, mx, my);
            c->last_direct_mouse_slot = dslot;
        }
        double sx = (double)lx;
        double sy = (double)ly;
        wl_seat_clamp_confined_xy_mt(c, sf, &sx, &sy);
        bool entered_now = (c->wl_ptr_focus_surf != sf);
        wl_seat_set_pointer_focus(c, sf, sx, sy);

        if (c->wl_dpy && c->wl_ptr_focus_surf == sf && sf->owner) {
            if (wl_get_locked_surf_mt(c) != NULL) {
                /* Lock just engaged on enter: emit relative motion only (never wl_pointer.motion!) */
                if (raw_dx != 0.0 || raw_dy != 0.0) {
                    wl_seat_send_rel_motion_client_mt(c, sf->owner, raw_dx, raw_dy, true);
                }
            } else {
                bool need_frame = false;
                if (raw_dx != 0.0 || raw_dy != 0.0) {
                    wl_seat_send_rel_motion_client_mt(c, sf->owner, raw_dx, raw_dy, false);
                    need_frame = true;
                }
                if (!entered_now) {
                    uint32_t ts = (uint32_t)now_ms();
                    wl_fixed_t fx = wl_fixed_from_double(sx);
                    wl_fixed_t fy = wl_fixed_from_double(sy);
                    c->wl_ptr_sx = sx;
                    c->wl_ptr_sy = sy;
                    wl_ptr_res_t *pr;
                    wl_list_for_each(pr, &sf->owner->pointers, link) {
                        wl_pointer_send_motion(pr->res, ts, fx, fy);
                    }
                    need_frame = true;
                }
                if (need_frame) {
                    wl_ptr_res_t *pr;
                    wl_list_for_each(pr, &sf->owner->pointers, link) {
                        if (wl_resource_get_version(pr->res) >= WL_POINTER_FRAME_SINCE_VERSION) {
                            wl_pointer_send_frame(pr->res);
                        }
                    }
                    wl_display_flush_clients(c->wl_dpy);
                }
            }
        }
        /* Outgoing Linux -> Win98 XDND edge trigger during captured LMB drag:
         * rate-limited S3EVT_ABS_MOUSE (max once per 50 ms) when hitting outer 4px edge or exiting slot */
        if ((c->direct_mouse_btns & (1u << 1)) != 0u && c->direct_mouse_slot == dslot &&
            sl->owner_client && sl->owner_client->ctrl_fd >= 0) {
            uint16_t rw = 0, rh = 0;
            if (get_slot_guest_rect_mt(c, sl, NULL, NULL, &rw, &rh, NULL) && rw > 0u && rh > 0u) {
                if (lx <= 4 || ly <= 4 || lx >= (int)rw - 4 || ly >= (int)rh - 4) {
                    uint64_t now = now_ms();
                    if (c->last_xdnd_edge_ms == 0ULL || (now - c->last_xdnd_edge_ms) >= 50ULL) {
                        c->last_xdnd_edge_ms = now;
                        int cx = lx < -32768 ? -32768 : (lx > 32767 ? 32767 : lx);
                        int cy = ly < -32768 ? -32768 : (ly > 32767 ? 32767 : ly);
                        stage3_ctrl_msg_t ev;
                        memset(&ev, 0, sizeof(ev));
                        ev.magic   = STAGE3_CTRL_MAGIC;
                        ev.cmd     = S3EVT_ABS_MOUSE;
                        ev.slot    = (uint16_t)dslot;
                        ev.x       = (int16_t)cx;
                        ev.y       = (int16_t)cy;
                        ev.visible = 1u;
                        ssize_t wr = send(sl->owner_client->ctrl_fd, &ev, sizeof(ev),
                                          MSG_NOSIGNAL | MSG_DONTWAIT);
                        (void)wr;
                    }
                } else {
                    c->last_xdnd_edge_ms = 0ULL;
                }
            }
        }
        return true;
    }
    c->last_direct_mouse_slot = -1;
    wl_seat_set_pointer_focus(c, NULL, 0.0, 0.0);
    return false;
}

static void sync_win98_rel_mode_mt(compositor_t *c) {
    if (c->shutting_down) return;
    bool portal_foc  = any_portal_slot_focused_mt(c, NULL);
    bool portal_lock = (wl_get_locked_surf_mt(c) != NULL);
    bool want = false;
    if (c->has_xi2 && c->vmmous_shm && !portal_lock) {
        if (c->manual_rel_lock && !portal_foc) {
            want = true;
        } else if (!c->cursor_shown && c->logged_hw_cursor && !portal_foc) {
            want = true;
        }
    }
    if (want != c->win98_rel_active) {
        if (!want) {
            /* Flush final buffered Win98 FPS deltas before dropping rel_active */
            flush_pending_fps_rel_mt(c);
        } else {
            /* Discard any stale deltas & cancel Portal hover before entering new Win98 FPS epoch */
            cancel_pending_portal_motion_mt(c);
            cancel_pending_fps_rel_mt(c);
        }
        c->win98_rel_active = want;
        c->rel_frac_x = 0.0;
        c->rel_frac_y = 0.0;
        if (c->vmmous_shm) {
            if (want) {
                /* Monotonic epoch + seqlock reset of accum_dx/dy to 0 BEFORE publishing
                 * rel_active=ep (lockstep with Track 1C vmmous9d.c to prevent reverse-spin
                 * bursts across rapid 1 -> 0 -> 1 toggles!) */
                uint32_t ep = ++c->vmmous_rel_epoch;
                if (ep == 0u) ep = ++c->vmmous_rel_epoch;
                c->vmmous_accum_dx = 0;
                c->vmmous_accum_dy = 0;
                uint32_t s = (c->vmmous_seq + 1u) | 1u;
                c->vmmous_seq = s;
                __atomic_store_n(&c->vmmous_shm->seq, s, __ATOMIC_RELEASE);
                __atomic_thread_fence(__ATOMIC_RELEASE);
                c->vmmous_shm->reserved[0] = ep;
                c->vmmous_shm->accum_dx = 0;
                c->vmmous_shm->accum_dy = 0;
                __atomic_thread_fence(__ATOMIC_RELEASE);
                c->vmmous_seq = s + 1u;
                __atomic_store_n(&c->vmmous_shm->seq, s + 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&c->vmmous_shm->rel_active, ep, __ATOMIC_RELEASE);

                /* Send harmless wake move to parked coords so vmmous9.vxd fires hEvent -> wakes vmmous9d in <1 ms! */
                int wx = c->have_last_mouse ? c->last_mx
                         : ((c->last_host_mx > 0 || c->last_host_my > 0) ? c->last_host_mx : (c->win_w / 2));
                int wy = c->have_last_mouse ? c->last_my
                         : ((c->last_host_mx > 0 || c->last_host_my > 0) ? c->last_host_my : (c->win_h / 2));
                qemu_send_mouse_move(c, wx, wy);
            } else {
                __atomic_store_n(&c->vmmous_shm->rel_active, 0u, __ATOMIC_RELEASE);
            }
        }
        fprintf(stderr, "[win98-compositor] Native Win98 Raw Relative FPS Mouse -> %s\n",
                want ? "ON (XI_RawMotion -> IVSHMEM)" : "OFF (seamless abs)");
        if (!want) {
            c->pending_mouse = false;
            sync_gl_cursor_pos_from_x11_mt(c);
        }
        apply_active_host_cursor_mt(c);
    }
    update_pointer_grab_mt(c);
}

static void set_portal_rel_lock_mt(compositor_t *c, int slot) {
    int target = -1;
    if (slot >= 0 && (unsigned)slot < STAGE3_MAX_SLOTS &&
        c->slots[slot].attached && c->slots[slot].bound_surf &&
        c->slots[slot].bound_surf->surface_res) {
        target = slot;
    }
    bool changed = (target != c->portal_rel_slot);
    if (changed) {
        int prev_slot = c->portal_rel_slot;
        if (prev_slot >= 0 && target != prev_slot) {
            flush_pending_fps_rel_mt(c);
            wl_seat_release_ptr_btns_mt(c);
        }
        c->portal_rel_slot = target;
        if (target < 0) {
            c->low_lat_hint_slot = -1;
        }
        c->rel_frac_x = 0.0;
        c->rel_frac_y = 0.0;
        if (target >= 0) {
            c->portal_rel_lock_ms = now_ms();
            c->pending_mouse = false;
            if (c->mouse_flush_src) {
                g_source_remove(c->mouse_flush_src);
                c->mouse_flush_src = 0;
            }
            cancel_pending_portal_motion_mt(c);
            cancel_pending_fps_rel_mt(c);
            wl_seat_set_pointer_focus_ex(c, c->slots[target].bound_surf, 0.0, 0.0, false);
            wl_seat_set_kbd_focus(c, c->slots[target].bound_surf);
        }
        fprintf(stderr, "[win98-compositor] Stage-3 Portal Raw Relative FPS Mouse -> %s (slot=%d)\n",
                (target >= 0) ? "ON (Native Wayland zwp_relative_pointer_v1)" : "OFF", target);
    }
    sync_win98_rel_mode_mt(c);
    if (changed) {
        recompute_slot_occlusion_mt(c);
    }
}

static void push_win98_rel_motion_mt(compositor_t *c, int dx, int dy) {
    if (!c->vmmous_shm || (dx == 0 && dy == 0)) return;
    c->vmmous_accum_dx += (int32_t)dx;
    c->vmmous_accum_dy += (int32_t)dy;
    uint32_t s = (c->vmmous_seq + 1u) | 1u;
    c->vmmous_seq = s;
    __atomic_store_n(&c->vmmous_shm->seq, s, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    c->vmmous_shm->accum_dx = c->vmmous_accum_dx;
    c->vmmous_shm->accum_dy = c->vmmous_accum_dy;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    c->vmmous_seq = s + 1u;
    __atomic_store_n(&c->vmmous_shm->seq, s + 1u, __ATOMIC_RELEASE);
}

static void probe_xi2_valuators_mt(compositor_t *c) {
    c->xi_rel_x_val = 0;
    c->xi_rel_y_val = 1;
    if (!c->xdpy || !c->has_xi2) return;

    int count = 0;
    XIDeviceInfo *devinfo = XIQueryDevice(c->xdpy, XIAllMasterDevices, &count);
    if (!devinfo) return;

    Atom rel_x = XInternAtom(c->xdpy, "Rel X", True);
    Atom rel_y = XInternAtom(c->xdpy, "Rel Y", True);

    int found_x = -1, found_y = -1;
    for (int i = 0; i < count; i++) {
        if (devinfo[i].use != XIMasterPointer) continue;
        for (int j = 0; j < devinfo[i].num_classes; j++) {
            XIAnyClassInfo *ci = devinfo[i].classes[j];
            if (ci->type == XIValuatorClass) {
                XIValuatorClassInfo *vi = (XIValuatorClassInfo *)ci;
                if (rel_x != None && vi->label == rel_x && vi->mode == XIModeRelative) {
                    found_x = vi->number;
                } else if (rel_y != None && vi->label == rel_y && vi->mode == XIModeRelative) {
                    found_y = vi->number;
                } else if (found_x < 0 && ((rel_x != None && vi->label == rel_x) ||
                           (vi->label == None && vi->number == 0 && vi->mode == XIModeRelative))) {
                    found_x = vi->number;
                } else if (found_y < 0 && ((rel_y != None && vi->label == rel_y) ||
                           (vi->label == None && vi->number == 1 && vi->mode == XIModeRelative))) {
                    found_y = vi->number;
                }
            }
        }
        if (found_x >= 0 && found_y >= 0) break;
    }
    XIFreeDeviceInfo(devinfo);

    if (found_x >= 0 && found_y >= 0) {
        c->xi_rel_x_val = found_x;
        c->xi_rel_y_val = found_y;
    }
    fprintf(stderr, "[win98-compositor] XI2 relative valuators: Rel X=%d, Rel Y=%d\n",
            c->xi_rel_x_val, c->xi_rel_y_val);
}

/* Apply CIRNO-9 BIOS libinput mouse accel profile & pointer speed live to physical mice
 * (skips laptop touchpads & virtual XTEST pointers, skips no-op writes; called ONLY on
 * startup and XI_HierarchyChanged hotplugs — NEVER on XI_DeviceChanged!) */
static void apply_libinput_mouse_prefs_mt(compositor_t *c) {
    if (!c->xdpy || !c->has_xi2) return;
    const char *accel_env = getenv("WIN98_MOUSE_ACCEL");
    const char *speed_env = getenv("WIN98_MOUSE_SPEED");
    if ((!accel_env || !accel_env[0]) && (!speed_env || !speed_env[0])) return;

    static Atom prof_atom  = None;
    static Atom avail_atom = None;
    static Atom speed_atom = None;
    static Atom float_atom = None;
    static Atom tap_atom   = None;
    static Atom tap_def    = None;
    if (prof_atom  == None) prof_atom  = XInternAtom(c->xdpy, "libinput Accel Profile Enabled", True);
    if (avail_atom == None) avail_atom = XInternAtom(c->xdpy, "libinput Accel Profiles Available", True);
    if (speed_atom == None) speed_atom = XInternAtom(c->xdpy, "libinput Accel Speed", True);
    if (float_atom == None) float_atom = XInternAtom(c->xdpy, "FLOAT", True);
    if (tap_atom   == None) tap_atom   = XInternAtom(c->xdpy, "libinput Tapping Enabled", True);
    if (tap_def    == None) tap_def    = XInternAtom(c->xdpy, "libinput Tapping Enabled Default", True);

    int all_cnt = 0;
    XIDeviceInfo *all_devs = XIQueryDevice(c->xdpy, XIAllDevices, &all_cnt);
    if (!all_devs) return;

    bool changed = false;
    for (int i = 0; i < all_cnt; i++) {
        if (all_devs[i].use != XISlavePointer) continue;
        if (all_devs[i].name && strstr(all_devs[i].name, "XTEST") != NULL) continue;
        int devid = all_devs[i].deviceid;

        /* Skip touchpads (identified by libinput Tapping Enabled property) */
        bool is_touchpad = false;
        Atom check_atoms[2] = { tap_atom, tap_def };
        for (int ti = 0; ti < 2 && !is_touchpad; ti++) {
            if (check_atoms[ti] == None) continue;
            Atom t_ret = None; int fmt = 0; unsigned long nitems = 0, after = 0;
            unsigned char *data = NULL;
            if (XIGetProperty(c->xdpy, devid, check_atoms[ti], 0, 4, False, AnyPropertyType,
                              &t_ret, &fmt, &nitems, &after, &data) == Success && data) {
                if (nitems > 0) is_touchpad = true;
                XFree(data);
            }
        }
        if (is_touchpad) continue;

        if (accel_env && accel_env[0] && prof_atom != None) {
            bool want_adaptive = (strcmp(accel_env, "adaptive") == 0);
            bool profile_supported = true;
            if (avail_atom != None) {
                Atom at = None; int af = 0; unsigned long an = 0, aa = 0; unsigned char *ad = NULL;
                if (XIGetProperty(c->xdpy, devid, avail_atom, 0, 8, False, AnyPropertyType,
                                  &at, &af, &an, &aa, &ad) == Success && ad) {
                    if (at == XA_INTEGER && af == 8 && an >= 2) {
                        profile_supported = want_adaptive ? (ad[0] != 0) : (ad[1] != 0);
                    }
                    XFree(ad);
                }
            }
            if (profile_supported) {
                Atom t_ret = None; int fmt = 0; unsigned long nitems = 0, after = 0;
                unsigned char *data = NULL;
                if (XIGetProperty(c->xdpy, devid, prof_atom, 0, 8, False, AnyPropertyType,
                                  &t_ret, &fmt, &nitems, &after, &data) == Success && data) {
                    if (t_ret == XA_INTEGER && fmt == 8 && nitems >= 2 && nitems <= 8) {
                        unsigned char vals[8];
                        memset(vals, 0, sizeof(vals));
                        vals[0] = want_adaptive ? 1u : 0u;
                        vals[1] = want_adaptive ? 0u : 1u;
                        if (memcmp(data, vals, nitems) != 0) {
                            XIChangeProperty(c->xdpy, devid, prof_atom, XA_INTEGER, 8,
                                             PropModeReplace, vals, (int)nitems);
                            changed = true;
                        }
                    }
                    XFree(data);
                }
            }
        }

        if (speed_env && speed_env[0] && speed_atom != None && float_atom != None) {
            char *endp = NULL;
            float spd = strtof(speed_env, &endp);
            if (endp && endp != speed_env && *endp == '\0' && spd >= -1.0f && spd <= 1.0f) {
                Atom t_ret = None; int fmt = 0; unsigned long nitems = 0, after = 0;
                unsigned char *data = NULL;
                if (XIGetProperty(c->xdpy, devid, speed_atom, 0, 4, False, AnyPropertyType,
                                  &t_ret, &fmt, &nitems, &after, &data) == Success && data) {
                    if (t_ret == float_atom && fmt == 32 && nitems >= 1) {
                        float cur = 0.0f;
                        memcpy(&cur, data, sizeof(cur));
                        if (fabsf(cur - spd) > 0.001f) {
                            XIChangeProperty(c->xdpy, devid, speed_atom, float_atom, 32,
                                             PropModeReplace, (unsigned char *)&spd, 1);
                            changed = true;
                        }
                    }
                    XFree(data);
                }
            }
        }
    }
    XIFreeDeviceInfo(all_devs);
    if (changed) XFlush(c->xdpy);
}

static inline bool is_held_mouse_btn(unsigned int btn) {
    /* Exclude instantaneous X11 scroll wheel ticks (4..7) from held-button capture masks */
    return (btn >= 1u && btn < 32u && !(btn >= 4u && btn <= 7u));
}

static void flush_pending_portal_motion_mt(compositor_t *c) {
    if (c->portal_mouse_flush_src) {
        g_source_remove(c->portal_mouse_flush_src);
        c->portal_mouse_flush_src = 0;
    }
    if (!c->pending_portal_motion) return;
    int pmx = c->pending_portal_mx;
    int pmy = c->pending_portal_my;
    double prdx = c->pending_portal_rdx;
    double prdy = c->pending_portal_rdy;
    c->pending_portal_motion = false;
    c->pending_portal_rdx    = 0.0;
    c->pending_portal_rdy    = 0.0;
    /* CRITICAL: NEVER dispatch absolute hover motion while FPS pointer lock or WM drag is active! */
    if (wl_get_locked_surf_mt(c) != NULL || c->win98_rel_active || c->direct_wm_drag_active) {
        return;
    }
    if (try_dispatch_direct_motion_mt(c, pmx, pmy, prdx, prdy)) {
        c->last_portal_motion_ms = now_ms();
    }
}

static gboolean on_portal_mouse_flush_timer(gpointer user_data) {
    compositor_t *c = (compositor_t *)user_data;
    c->portal_mouse_flush_src = 0;
    flush_pending_portal_motion_mt(c);
    return G_SOURCE_REMOVE;
}

static void flush_pending_fps_rel_mt(compositor_t *c) {
    if (c->fps_mouse_flush_src) {
        g_source_remove(c->fps_mouse_flush_src);
        c->fps_mouse_flush_src = 0;
    }
    if (c->pending_w98_dx != 0 || c->pending_w98_dy != 0) {
        if (c->win98_rel_active) {
            push_win98_rel_motion_mt(c, c->pending_w98_dx, c->pending_w98_dy);
            c->last_fps_rel_us = now_us();
        }
        c->pending_w98_dx = 0;
        c->pending_w98_dy = 0;
    }
    if (c->pending_wl_rel_dx != 0.0 || c->pending_wl_rel_dy != 0.0) {
        wl_surf_state_t *lsf = wl_get_locked_surf_mt(c);
        if (lsf != NULL) {
            if (c->wl_ptr_focus_surf != lsf) {
                wl_seat_set_pointer_focus_ex(c, lsf, c->wl_ptr_sx, c->wl_ptr_sy, false);
            }
            wl_seat_send_rel_motion_client_mt(c, lsf->owner,
                                              c->pending_wl_rel_dx, c->pending_wl_rel_dy, true);
            c->last_fps_rel_us = now_us();
        }
        c->pending_wl_rel_dx = 0.0;
        c->pending_wl_rel_dy = 0.0;
    }
}

static gboolean on_fps_mouse_flush_timer(gpointer user_data) {
    compositor_t *c = (compositor_t *)user_data;
    c->fps_mouse_flush_src = 0;
    flush_pending_fps_rel_mt(c);
    return G_SOURCE_REMOVE;
}

static guint compute_fps_delay_ms(uint64_t min_iv_us, uint64_t el_us) {
    if (el_us >= min_iv_us) return 1u;
    uint64_t rem_us = min_iv_us - el_us;
    guint ms = (guint)((rem_us + 999ULL) / 1000ULL);
    return (ms < 1u) ? 1u : ms;
}

static void flush_x11_motion_batches_mt(compositor_t *c,
                                        bool *io_saw_motion, int mot_x, int mot_y,
                                        int *io_w98_dx, int *io_w98_dy,
                                        double *io_wl_dx, double *io_wl_dy,
                                        bool throttle_win98) {
    wl_surf_state_t *lsf = wl_get_locked_surf_mt(c);

    if (*io_w98_dx != 0 || *io_w98_dy != 0) {
        c->pending_w98_dx += *io_w98_dx;
        c->pending_w98_dy += *io_w98_dy;
        *io_w98_dx = 0;
        *io_w98_dy = 0;
    }
    if (c->pending_w98_dx != 0 || c->pending_w98_dy != 0) {
        uint64_t el_us = now_us() - c->last_fps_rel_us;
        if (!throttle_win98 || c->fps_mouse_min_iv_us == 0ULL || el_us >= c->fps_mouse_min_iv_us) {
            flush_pending_fps_rel_mt(c);
        } else if (!c->fps_mouse_flush_src) {
            c->fps_mouse_flush_src = g_timeout_add(compute_fps_delay_ms(c->fps_mouse_min_iv_us, el_us),
                                                   on_fps_mouse_flush_timer, c);
        }
    }

    if (lsf != NULL) {
        *io_saw_motion = false;
        cancel_pending_portal_motion_mt(c);
        if (*io_wl_dx != 0.0 || *io_wl_dy != 0.0) {
            c->pending_wl_rel_dx += *io_wl_dx;
            c->pending_wl_rel_dy += *io_wl_dy;
            *io_wl_dx = 0.0;
            *io_wl_dy = 0.0;
        }
        if (c->pending_wl_rel_dx != 0.0 || c->pending_wl_rel_dy != 0.0) {
            uint64_t el_us = now_us() - c->last_fps_rel_us;
            if (!throttle_win98 || c->fps_mouse_min_iv_us == 0ULL || el_us >= c->fps_mouse_min_iv_us) {
                flush_pending_fps_rel_mt(c);
            } else if (!c->fps_mouse_flush_src) {
                c->fps_mouse_flush_src = g_timeout_add(compute_fps_delay_ms(c->fps_mouse_min_iv_us, el_us),
                                                       on_fps_mouse_flush_timer, c);
            }
        }
        return;
    }
    if (!throttle_win98) {
        /* Immediate lossless flush before any click, scroll, key, or focus event (only when unlocked!) */
        flush_pending_fps_rel_mt(c);
        flush_pending_portal_motion_mt(c);
    }

    if (*io_saw_motion) {
        *io_saw_motion = false;
        c->gl_cur_in_win = true;
        update_gl_cursor_pos_mt(c, mot_x, mot_y);
        double rdx = *io_wl_dx;
        double rdy = *io_wl_dy;
        *io_wl_dx = 0.0;
        *io_wl_dy = 0.0;

        /* Optional Portal hover coalescing (WIN98_PORTAL_MOUSE_HZ): coalesce only
         * continuous hover within the SAME direct slot; enter/leave & clicks stay 0 ms! */
        if (throttle_win98 && c->portal_mouse_min_iv_ms > 0ULL &&
            c->wl_ptr_focus_surf != NULL && c->last_direct_mouse_slot >= 0) {
            int cur_slot = find_direct_mouse_slot_mt(c, mot_x, mot_y, NULL, NULL);
            if (cur_slot == c->last_direct_mouse_slot) {
                uint64_t el = now_ms() - c->last_portal_motion_ms;
                if (el < c->portal_mouse_min_iv_ms) {
                    c->last_host_mx          = mot_x;
                    c->last_host_my          = mot_y;
                    c->pending_portal_motion = true;
                    c->pending_portal_mx     = mot_x;
                    c->pending_portal_my     = mot_y;
                    c->pending_portal_rdx   += rdx;
                    c->pending_portal_rdy   += rdy;
                    if (!c->portal_mouse_flush_src) {
                        guint delay = (guint)(c->portal_mouse_min_iv_ms - el);
                        if (delay < 1u) delay = 1u;
                        c->portal_mouse_flush_src = g_timeout_add(delay, on_portal_mouse_flush_timer, c);
                    }
                    return;
                }
            }
        }
        if (c->portal_mouse_flush_src) {
            g_source_remove(c->portal_mouse_flush_src);
            c->portal_mouse_flush_src = 0;
        }
        if (c->pending_portal_motion) {
            rdx += c->pending_portal_rdx;
            rdy += c->pending_portal_rdy;
            c->pending_portal_motion = false;
            c->pending_portal_rdx    = 0.0;
            c->pending_portal_rdy    = 0.0;
        }
        if (try_dispatch_direct_motion_mt(c, mot_x, mot_y, rdx, rdy)) {
            c->last_portal_motion_ms = now_ms();
        } else {
            if (!throttle_win98) {
                c->pending_mouse = false;
                if (c->mouse_flush_src) {
                    g_source_remove(c->mouse_flush_src);
                    c->mouse_flush_src = 0;
                }
                qemu_send_mouse_move(c, mot_x, mot_y);
            } else {
                /* Coalesce 500-8000 Hz physical mice down to configurable Win98 desktop rate
                 * (default ~125 Hz / 8 ms via WIN98_GUEST_MOUSE_HZ) ONLY for Win98 USER.EXE
                 * windows/desktop so Win98 stays razor-responsive without queuing stale BitBlt drags! */
                uint64_t min_iv = c->guest_mouse_min_iv_ms ? c->guest_mouse_min_iv_ms : 8ULL;
                uint64_t el = now_ms() - c->last_mouse_send_ms;
                if (el >= min_iv) {
                    c->pending_mouse = false;
                    if (c->mouse_flush_src) {
                        g_source_remove(c->mouse_flush_src);
                        c->mouse_flush_src = 0;
                    }
                    qemu_send_mouse_move(c, mot_x, mot_y);
                } else {
                    c->pending_mouse = true;
                    c->pending_mx = mot_x;
                    c->pending_my = mot_y;
                    if (!c->mouse_flush_src) {
                        guint delay = (guint)(min_iv - el);
                        if (delay < 1u) delay = 1u;
                        c->mouse_flush_src = g_timeout_add(delay, on_mouse_flush_timer, c);
                    }
                }
            }
        }
    } else if (*io_wl_dx != 0.0 || *io_wl_dy != 0.0) {
        if (c->pending_portal_motion) {
            c->pending_portal_rdx += *io_wl_dx;
            c->pending_portal_rdy += *io_wl_dy;
        } else if (c->wl_ptr_focus_surf && c->wl_ptr_focus_surf->owner) {
            wl_seat_send_rel_motion_client_mt(c, c->wl_ptr_focus_surf->owner,
                                              *io_wl_dx, *io_wl_dy, true);
        }
        *io_wl_dx = 0.0;
        *io_wl_dy = 0.0;
    }
}

static gboolean on_x11_fd(gint fd, GIOCondition cond, gpointer user_data) {
    (void)fd; (void)cond;
    compositor_t *c = (compositor_t *)user_data;
    bool   saw_motion = false;
    int    mot_x = 0, mot_y = 0;
    int    w98_raw_dx = 0, w98_raw_dy = 0;
    double wl_raw_dx  = 0.0, wl_raw_dy = 0.0;

    while (XPending(c->xdpy) > 0) {
        XkbEvent xev;
        XNextEvent(c->xdpy, &xev.core);

        /* Live host XKB modifier sync -> immediate wl_keyboard.modifiers to focused Wayland client */
        if (c->xkb_ev_base >= 0 && xev.core.type == c->xkb_ev_base) {
            if (xev.any.xkb_type == XkbStateNotify) {
                uint32_t dep = (uint32_t)xev.state.base_mods;
                uint32_t lat = (uint32_t)xev.state.latched_mods;
                uint32_t lck = (uint32_t)xev.state.locked_mods;
                uint32_t grp = (xev.state.group >= 0) ? (uint32_t)xev.state.group : 0u;
                if (dep != c->xkb_mods_depressed || lat != c->xkb_mods_latched ||
                    lck != c->xkb_mods_locked    || grp != c->xkb_mods_group) {
                    c->xkb_mods_depressed = dep;
                    c->xkb_mods_latched   = lat;
                    c->xkb_mods_locked    = lck;
                    c->xkb_mods_group     = grp;
                    if (c->wl_kbd_focus_surf && c->wl_kbd_focus_surf->owner && c->wl_dpy) {
                        uint32_t mser = wl_display_next_serial(c->wl_dpy);
                        wl_kbd_res_t *kr;
                        wl_list_for_each(kr, &c->wl_kbd_focus_surf->owner->keyboards, link) {
                            wl_keyboard_send_modifiers(kr->res, mser, dep, lat, lck, grp);
                        }
                        wl_display_flush_clients(c->wl_dpy);
                    }
                }
            }
            continue;
        }

        if (c->has_xi2 && xev.core.type == GenericEvent &&
            xev.core.xcookie.extension == c->xi_opcode) {
            if (XGetEventData(c->xdpy, &xev.core.xcookie)) {
                if (xev.core.xcookie.evtype == XI_HierarchyChanged) {
                    probe_xi2_valuators_mt(c);
                    apply_libinput_mouse_prefs_mt(c);
                } else if (xev.core.xcookie.evtype == XI_DeviceChanged) {
                    probe_xi2_valuators_mt(c);
                } else if (xev.core.xcookie.evtype == XI_RawMotion &&
                           (wl_get_locked_surf_mt(c) != NULL ||
                            c->wl_ptr_focus_surf != NULL ||
                            c->win98_rel_active)) {
                    const XIRawEvent *raw = (const XIRawEvent *)xev.core.xcookie.data;
                    if (raw && raw->raw_values && raw->valuators.mask &&
                        raw->valuators.mask_len > 0) {
                        double rdx = 0.0, rdy = 0.0;
                        int vi = 0;
                        int nbits = raw->valuators.mask_len * 8;
                        for (int i = 0; i < nbits; i++) {
                            if (XIMaskIsSet(raw->valuators.mask, i)) {
                                if (i == c->xi_rel_x_val)      rdx = raw->raw_values[vi];
                                else if (i == c->xi_rel_y_val) rdy = raw->raw_values[vi];
                                vi++;
                            }
                        }
                        if (c->win98_rel_active) {
                            c->rel_frac_x += rdx;
                            c->rel_frac_y += rdy;
                            int idx = (int)trunc(c->rel_frac_x);
                            int idy = (int)trunc(c->rel_frac_y);
                            c->rel_frac_x -= (double)idx;
                            c->rel_frac_y -= (double)idy;
                            w98_raw_dx += idx;
                            w98_raw_dy += idy;
                        } else {
                            wl_raw_dx += rdx;
                            wl_raw_dy += rdy;
                        }
                    }
                }
                XFreeEventData(c->xdpy, &xev.core.xcookie);
            }
            continue;
        }

        if (xev.core.type == MotionNotify) {
            if (c->ignore_warp_active) {
                c->ignore_warp_active = false;
                if (xev.core.xmotion.x == c->ignore_warp_host_x &&
                    xev.core.xmotion.y == c->ignore_warp_host_y) {
                    continue;
                }
            }
            if (wl_get_locked_surf_mt(c) != NULL || c->win98_rel_active) {
                continue;
            }
            saw_motion = true;
            mot_x = xev.core.xmotion.x;
            mot_y = xev.core.xmotion.y;
            continue;
        }

        flush_x11_motion_batches_mt(c, &saw_motion, mot_x, mot_y,
                                    &w98_raw_dx, &w98_raw_dy,
                                    &wl_raw_dx, &wl_raw_dy, false);

        switch (xev.core.type) {
        case MapNotify:
            if (c->fullscreen && xev.core.xmap.window == c->xwin) {
                XSetInputFocus(c->xdpy, c->xwin, RevertToParent, CurrentTime);
                c->has_focus = true;
            }
            break;
        case Expose:
            pthread_mutex_lock(&c->lock);
            c->render_dirty = true;
            pthread_cond_signal(&c->cond);
            pthread_mutex_unlock(&c->lock);
            break;
        case ConfigureNotify: {
            bool resized = false;
            pthread_mutex_lock(&c->lock);
            if (xev.core.xconfigure.width != c->win_w || xev.core.xconfigure.height != c->win_h) {
                c->win_w = xev.core.xconfigure.width;
                c->win_h = xev.core.xconfigure.height;
                c->render_dirty = true;
                pthread_cond_signal(&c->cond);
                resized = true;
            }
            pthread_mutex_unlock(&c->lock);
            if (resized) {
                if (c->cursor_has_shape) {
                    rebuild_x11_cursor_mt(c);
                }
                rebuild_all_win98_std_cursors_mt(c);
            }
            break;
        }
        case KeyPress: {
            if (xev.core.xkey.keycode < 256u) {
                c->suppressed_rel_keys[xev.core.xkey.keycode] = 0u;
            }
            KeySym ks = XLookupKeysym(&xev.core.xkey, 0);
            if (ks == XK_Alt_L)        c->host_alt_super_mask |= (1u << 0);
            else if (ks == XK_Alt_R)   c->host_alt_super_mask |= (1u << 1);
            else if (ks == XK_Super_L) c->host_alt_super_mask |= (1u << 2);
            else if (ks == XK_Super_R) c->host_alt_super_mask |= (1u << 3);

            bool ctrl_alt = (xev.core.xkey.state & (ControlMask | Mod1Mask)) == (ControlMask | Mod1Mask);
            bool alt_down = (xev.core.xkey.state & Mod1Mask) != 0;

            /* Universal manual FPS mouse-lock toggle/escape hotkey: Ctrl+Alt+G (#44) */
            if (ctrl_alt && (ks == XK_g || ks == XK_G)) {
                if (xev.core.xkey.keycode < 256u) {
                    c->suppressed_rel_keys[xev.core.xkey.keycode] = 1u;
                }
                if (wl_get_locked_surf_mt(c) != NULL || c->wl_confined_constraint != NULL ||
                    c->win98_rel_active || c->manual_rel_lock) {
                    for (unsigned evk = 0u; evk < 256u; evk++) {
                        if (c->wl_keys_down[evk] && (evk + 8u) < 256u) {
                            c->suppressed_rel_keys[evk + 8u] = 1u;
                        }
                    }
                    int unlock_slot = -1;
                    if (c->wl_locked_constraint && c->wl_locked_constraint->surf &&
                        c->wl_locked_constraint->surf->slot) {
                        unlock_slot = c->wl_locked_constraint->surf->slot->index;
                    } else if (c->wl_confined_constraint && c->wl_confined_constraint->surf &&
                               c->wl_confined_constraint->surf->slot) {
                        unlock_slot = c->wl_confined_constraint->surf->slot->index;
                    } else if (c->manual_lock_slot >= 0) {
                        unlock_slot = c->manual_lock_slot;
                    } else {
                        unlock_slot = find_direct_kb_slot_mt(c);
                    }
                    c->manual_rel_lock    = false;
                    c->manual_lock_slot   = -1;
                    c->user_manual_unlock = true;
                    c->manual_unlock_slot = unlock_slot;
                    wl_seat_release_ptr_btns_mt(c);
                    wl_seat_release_kbd_keys_mt(c);
                    if (c->wl_locked_constraint) {
                        wl_seat_deactivate_constraint_mt(c, c->wl_locked_constraint, false, true);
                    }
                    if (c->wl_confined_constraint) {
                        wl_seat_deactivate_constraint_mt(c, c->wl_confined_constraint, false, true);
                    }
                    if (c->portal_rel_slot >= 0) {
                        notify_portal_unlock_mt(c, c->portal_rel_slot);
                        set_portal_rel_lock_mt(c, -1);
                    }
                    sync_win98_rel_mode_mt(c);
                } else {
                    int fslot = find_direct_kb_slot_mt(c);
                    if (fslot < 0) (void)any_portal_slot_focused_mt(c, &fslot);
                    c->user_manual_unlock = false;
                    c->manual_unlock_slot = -1;
                    c->manual_rel_lock    = true;
                    if (fslot >= 0 && (unsigned)fslot < STAGE3_MAX_SLOTS &&
                        c->slots[fslot].attached && c->slots[fslot].bound_surf &&
                        c->slots[fslot].bound_surf->surface_res) {
                        c->manual_lock_slot = fslot;
                        c->portal_rel_lock_ms = now_ms();
                        wl_seat_set_kbd_focus(c, c->slots[fslot].bound_surf);
                        wl_seat_set_pointer_focus(c, c->slots[fslot].bound_surf,
                                                  c->wl_ptr_sx, c->wl_ptr_sy);
                        sync_win98_rel_mode_mt(c);
                    } else {
                        sync_win98_rel_mode_mt(c);
                    }
                }
                break;
            }

            /* Stage-3 Aware PrintScreen / Alt+PrintScreen Composited Screenshot (#50) */
            if (ks == XK_Print || ks == XK_Sys_Req) {
                if (xev.core.xkey.keycode < 256u) {
                    c->suppressed_rel_keys[xev.core.xkey.keycode] = 1u;
                }
                uint64_t tnow = now_ms();
                if (tnow - c->last_shot_ms >= 250ULL) {
                    c->last_shot_ms = tnow;
                    bool want_win = (ks == XK_Sys_Req) || alt_down || ((c->host_alt_super_mask & 0x3u) != 0u);
                    int cx = 0, cy = 0, cw = 0, ch = 0;
                    if (want_win) {
                        int fslot = find_direct_kb_slot_mt(c);
                        if (fslot < 0) (void)any_portal_slot_focused_mt(c, &fslot);
                        if (fslot >= 0 && (unsigned)fslot < STAGE3_MAX_SLOTS) {
                            pthread_mutex_lock(&c->lock);
                            uint32_t ep = c->slots[fslot].attached ? c->slots[fslot].epoch : 0u;
                            pthread_mutex_unlock(&c->lock);
                            shm_slot_v2_t sv;
                            if (ep != 0u &&
                                read_shm_slot_v2(c, (unsigned)fslot, ep, &sv, false) == SHM_V2_OK &&
                                sv.visible && sv.focused && (sv.flags & S3SHM_CSD_MODE) &&
                                sv.w > 0 && sv.h > 0) {
                                cx = sv.x;
                                cy = sv.y;
                                cw = sv.w;
                                ch = sv.h;
                            }
                        }
                    }
                    pthread_mutex_lock(&c->lock);
                    c->shot_req_mode = want_win ? 2u : 1u;
                    c->shot_crop_x   = cx;
                    c->shot_crop_y   = cy;
                    c->shot_crop_w   = cw;
                    c->shot_crop_h   = ch;
                    c->render_dirty  = true;
                    pthread_cond_signal(&c->cond);
                    pthread_mutex_unlock(&c->lock);
                }
                break;
            }

            /* Global Host Media Keys -> PipeWire Volume/Mute + MPRIS Playback (#52) */
            {
                const char *media_act = NULL;
                uint64_t min_gap_ms = 200ULL;
                if (ks == XF86XK_AudioRaiseVolume)      { media_act = "vol_up";   min_gap_ms = 45ULL; }
                else if (ks == XF86XK_AudioLowerVolume) { media_act = "vol_down"; min_gap_ms = 45ULL; }
                else if (ks == XF86XK_AudioMute)        { media_act = "mute";     min_gap_ms = 180ULL; }
#ifdef XF86XK_AudioMicMute
                else if (ks == XF86XK_AudioMicMute)     { media_act = "mic_mute"; min_gap_ms = 180ULL; }
#endif
                else if (ks == XF86XK_AudioPlay)        { media_act = "play";     min_gap_ms = 200ULL; }
                else if (ks == XF86XK_AudioPause)       { media_act = "pause";    min_gap_ms = 200ULL; }
                else if (ks == XF86XK_AudioStop)        { media_act = "stop";     min_gap_ms = 200ULL; }
                else if (ks == XF86XK_AudioNext)        { media_act = "next";     min_gap_ms = 200ULL; }
                else if (ks == XF86XK_AudioPrev)        { media_act = "prev";     min_gap_ms = 200ULL; }
                if (media_act) {
                    if (xev.core.xkey.keycode < 256u) {
                        c->suppressed_rel_keys[xev.core.xkey.keycode] = 1u;
                    }
                    uint64_t tnow = now_ms();
                    if (tnow - c->last_media_key_ms >= min_gap_ms) {
                        c->last_media_key_ms = tnow;
                        dispatch_media_key_nonblock(media_act);
                    }
                    break;
                }
            }

            /* Direct 0-hop Native Wayland wl_keyboard for focused S3SHM_DIRECT_INPUT_OK Stage-3 slots,
             * while routing Win98 global shell chords (Ctrl+Alt+Del, Alt+Tab/Esc/F4/Space, Win) cleanly to Win98! */
            int kb_slot = find_direct_kb_slot_mt(c);
            if (kb_slot >= 0 && c->slots[kb_slot].bound_surf != NULL) {
                bool is_locked = (wl_get_locked_surf_mt(c) != NULL);
                bool is_cad = ctrl_alt && (ks == XK_Delete || ks == XK_KP_Delete);
                bool is_sys_combo = is_cad ||
                                    (alt_down && (ks == XK_Tab || ks == XK_ISO_Left_Tab ||
                                                  ks == XK_Escape || ks == XK_F4)) ||
                                    (!is_locked && alt_down && ks == XK_space) ||
                                    (ks == XK_Super_L || ks == XK_Super_R);
                if (is_sys_combo) {
                    int esc_slot = kb_slot;
                    if (c->wl_locked_constraint && c->wl_locked_constraint->surf &&
                        c->wl_locked_constraint->surf->slot) {
                        esc_slot = c->wl_locked_constraint->surf->slot->index;
                    } else if (c->wl_kbd_focus_surf && c->wl_kbd_focus_surf->slot) {
                        esc_slot = c->wl_kbd_focus_surf->slot->index;
                    }
                    __atomic_store_n(&c->sys_combo_escape_slot, esc_slot, __ATOMIC_RELEASE);
                    c->sys_combo_escape_rel_ms = (c->host_alt_super_mask != 0u) ? 0ULL : now_ms();
                    pthread_mutex_lock(&c->lock);
                    c->render_dirty = true;
                    pthread_cond_signal(&c->cond);
                    pthread_mutex_unlock(&c->lock);

                    bool had_lctrl  = (c->wl_keys_down[KEY_LEFTCTRL]   != 0u);
                    bool had_rctrl  = (c->wl_keys_down[KEY_RIGHTCTRL]  != 0u);
                    bool had_lalt   = (c->wl_keys_down[KEY_LEFTALT]    != 0u);
                    bool had_ralt   = (c->wl_keys_down[KEY_RIGHTALT]   != 0u);
                    bool had_lshift = (c->wl_keys_down[KEY_LEFTSHIFT]  != 0u);
                    bool had_rshift = (c->wl_keys_down[KEY_RIGHTSHIFT] != 0u);
                    for (unsigned evk = 0u; evk < 256u; evk++) {
                        if (c->wl_keys_down[evk] &&
                            evk != KEY_LEFTCTRL && evk != KEY_RIGHTCTRL &&
                            evk != KEY_LEFTALT  && evk != KEY_RIGHTALT &&
                            evk != KEY_LEFTSHIFT && evk != KEY_RIGHTSHIFT &&
                            (evk + 8u) < 256u && (evk + 8u) != xev.core.xkey.keycode) {
                            c->suppressed_rel_keys[evk + 8u] = 1u;
                        }
                    }
                    wl_seat_release_ptr_btns_mt(c);
                    c->manual_lock_slot = -1;
                    c->manual_rel_lock  = false;
                    if (c->wl_locked_constraint) {
                        wl_seat_deactivate_constraint_mt(c, c->wl_locked_constraint, false, true);
                    }
                    if (c->wl_confined_constraint) {
                        wl_seat_deactivate_constraint_mt(c, c->wl_confined_constraint, false, true);
                    }
                    if (c->portal_rel_slot >= 0) {
                        notify_portal_unlock_mt(c, c->portal_rel_slot);
                        set_portal_rel_lock_mt(c, -1);
                    }
                    wl_seat_set_kbd_focus(c, NULL);
                    if (is_locked) {
                        wl_seat_set_pointer_focus_ex(c, NULL, 0.0, 0.0, false);
                    }
                    sync_win98_rel_mode_mt(c);
                    /* Hand off held Ctrl/Alt/Shift modifiers to QEMU for Win98 Alt+Tab / Ctrl+Alt+Del */
                    if (had_lctrl)  qemu_send_key(c, 37u, true);
                    if (had_rctrl)  qemu_send_key(c, 105u, true);
                    if (had_lalt)   qemu_send_key(c, 64u, true);
                    if (had_ralt)   qemu_send_key(c, 108u, true);
                    if (had_lshift) qemu_send_key(c, 50u, true);
                    if (had_rshift) qemu_send_key(c, 62u, true);
                    qemu_send_key(c, xev.core.xkey.keycode, true);
                } else {
                    wl_seat_set_kbd_focus(c, c->slots[kb_slot].bound_surf);
                    uint32_t evk = (xev.core.xkey.keycode >= 8u) ? (xev.core.xkey.keycode - 8u) : 0u;
                    if (evk > 0u && evk < 256u && !c->wl_keys_down[evk] &&
                        c->wl_kbd_focus_surf && c->wl_kbd_focus_surf->owner && c->wl_dpy) {
                        c->wl_keys_down[evk] = 1u;
                        uint32_t kser = wl_display_next_serial(c->wl_dpy);
                        uint32_t kts  = (uint32_t)now_ms();
                        wl_kbd_res_t *kr;
                        wl_list_for_each(kr, &c->wl_kbd_focus_surf->owner->keyboards, link) {
                            wl_keyboard_send_key(kr->res, kser, kts, evk,
                                                 WL_KEYBOARD_KEY_STATE_PRESSED);
                        }
                        wl_display_flush_clients(c->wl_dpy);
                        /* Mirror Caps/Num/Scroll Lock to QEMU so Win98 stays in sync with host LEDs */
                        if ((ks == XK_Caps_Lock || ks == XK_Num_Lock || ks == XK_Scroll_Lock) &&
                            xev.core.xkey.keycode < 256u) {
                            int li = (ks == XK_Caps_Lock) ? 0 : ((ks == XK_Num_Lock) ? 1 : 2);
                            if (c->wl_mirrored_lock_kc[li] == 0u) {
                                c->wl_mirrored_lock_kc[li] = (uint8_t)xev.core.xkey.keycode;
                                qemu_send_key(c, xev.core.xkey.keycode, true);
                            }
                        }
                    }
                }
                break;
            }
            /* Native Win98 window focused -> leave Wayland keyboard focus & drop any portal lock */
            if (c->wl_kbd_focus_surf != NULL) {
                wl_seat_set_kbd_focus(c, NULL);
            }
            if (c->wl_locked_constraint) {
                wl_seat_deactivate_constraint_mt(c, c->wl_locked_constraint, false, true);
            }
            qemu_send_key(c, xev.core.xkey.keycode, true);
            break;
        }
        case KeyRelease: {
            bool is_synth_repeat = false;
            if (!c->xkb_detectable_repeat && XEventsQueued(c->xdpy, QueuedAfterReading) > 0) {
                XEvent peek_ev;
                XPeekEvent(c->xdpy, &peek_ev);
                if (peek_ev.type == KeyPress &&
                    peek_ev.xkey.time == xev.core.xkey.time &&
                    peek_ev.xkey.keycode == xev.core.xkey.keycode) {
                    is_synth_repeat = true;
                }
            }
            if (!is_synth_repeat) {
                KeySym rks = XLookupKeysym(&xev.core.xkey, 0);
                uint32_t prev_mask = c->host_alt_super_mask;
                if (rks == XK_Alt_L)        c->host_alt_super_mask &= ~(1u << 0);
                else if (rks == XK_Alt_R)   c->host_alt_super_mask &= ~(1u << 1);
                else if (rks == XK_Super_L) c->host_alt_super_mask &= ~(1u << 2);
                else if (rks == XK_Super_R) c->host_alt_super_mask &= ~(1u << 3);
                if (prev_mask != 0u && c->host_alt_super_mask == 0u &&
                    c->sys_combo_escape_slot >= 0) {
                    c->sys_combo_escape_rel_ms = now_ms();
                }
            }
            int mirrored_li = -1;
            if (!is_synth_repeat && xev.core.xkey.keycode > 0u && xev.core.xkey.keycode < 256u) {
                for (int li = 0; li < 3; li++) {
                    if (c->wl_mirrored_lock_kc[li] == (uint8_t)xev.core.xkey.keycode) {
                        mirrored_li = li;
                        break;
                    }
                }
            }
            if (xev.core.xkey.keycode < 256u && c->suppressed_rel_keys[xev.core.xkey.keycode]) {
                c->suppressed_rel_keys[xev.core.xkey.keycode] = 0u;
                if (mirrored_li >= 0) {
                    c->wl_mirrored_lock_kc[mirrored_li] = 0u;
                    qemu_send_key(c, xev.core.xkey.keycode, false);
                }
                break;
            }
            uint32_t evk = (xev.core.xkey.keycode >= 8u) ? (xev.core.xkey.keycode - 8u) : 0u;
            if (evk > 0u && evk < 256u && c->wl_keys_down[evk]) {
                /* Fallback when XkbSetDetectableAutoRepeat is unavailable: swallow synthetic X11 repeat pair */
                if (is_synth_repeat) {
                    XEvent drop_ev;
                    XNextEvent(c->xdpy, &drop_ev);
                    break;
                }
                c->wl_keys_down[evk] = 0u;
                if (c->wl_kbd_focus_surf && c->wl_kbd_focus_surf->owner && c->wl_dpy) {
                    uint32_t kser = wl_display_next_serial(c->wl_dpy);
                    uint32_t kts  = (uint32_t)now_ms();
                    wl_kbd_res_t *kr;
                    wl_list_for_each(kr, &c->wl_kbd_focus_surf->owner->keyboards, link) {
                        wl_keyboard_send_key(kr->res, kser, kts, evk,
                                             WL_KEYBOARD_KEY_STATE_RELEASED);
                    }
                    wl_display_flush_clients(c->wl_dpy);
                }
                if (mirrored_li >= 0) {
                    c->wl_mirrored_lock_kc[mirrored_li] = 0u;
                    qemu_send_key(c, xev.core.xkey.keycode, false);
                }
                break;
            }
            if (mirrored_li >= 0) {
                c->wl_mirrored_lock_kc[mirrored_li] = 0u;
            }
            qemu_send_key(c, xev.core.xkey.keycode, false);
            break;
        }
        case ButtonPress: {
            unsigned int btn = xev.core.xbutton.button;
            c->ignore_warp_active = false;
            c->last_host_mx = xev.core.xbutton.x;
            c->last_host_my = xev.core.xbutton.y;
            c->gl_cur_in_win = true;
            update_gl_cursor_pos_mt(c, xev.core.xbutton.x, xev.core.xbutton.y);
            if (c->host_alt_super_mask == 0u && c->sys_combo_escape_slot >= 0) {
                __atomic_store_n(&c->sys_combo_escape_slot, -1, __ATOMIC_RELEASE);
                c->sys_combo_escape_rel_ms = 0ULL;
            }
            if (is_held_mouse_btn(btn)) {
                c->host_mouse_btns |= (1u << btn);
            }
            if (c->fullscreen && !c->has_focus) {
                XSetInputFocus(c->xdpy, c->xwin, RevertToParent, CurrentTime);
                c->has_focus = true;
            }
            wl_surf_state_t *lsf = wl_get_locked_surf_mt(c);
            if (lsf != NULL) {
                if (c->wl_ptr_focus_surf != lsf) {
                    wl_seat_set_pointer_focus_ex(c, lsf, c->wl_ptr_sx, c->wl_ptr_sy, false);
                }
                if (is_held_mouse_btn(btn)) {
                    c->direct_mouse_slot = lsf->slot ? lsf->slot->index : -1;
                    c->direct_mouse_btns |= (1u << btn);
                }
                wl_seat_send_x11_btn_mt(c, btn, true);
                break;
            }
            if (c->win98_rel_active) {
                qemu_send_mouse_btn(c, btn, true);
                break;
            }
            int dlx = 0, dly = 0;
            /* Exclude the button being pressed right now from qemu_owns_mouse_btn_mt while hit-testing */
            uint32_t saved_host_btns = c->host_mouse_btns;
            if (is_held_mouse_btn(btn)) {
                c->host_mouse_btns &= ~(1u << btn);
            }
            int dslot = find_direct_mouse_slot_mt(c, xev.core.xbutton.x, xev.core.xbutton.y, &dlx, &dly);
            c->host_mouse_btns = saved_host_btns;
            if (dslot >= 0 && c->slots[dslot].bound_surf != NULL) {
                wl_surf_state_t *sf = c->slots[dslot].bound_surf;
                c->pending_mouse = false;
                if (c->mouse_flush_src) {
                    g_source_remove(c->mouse_flush_src);
                    c->mouse_flush_src = 0;
                }
                if (dslot != c->last_direct_mouse_slot) {
                    qemu_send_mouse_move(c, xev.core.xbutton.x, xev.core.xbutton.y);
                    c->last_direct_mouse_slot = dslot;
                }
                double sx = (double)dlx;
                double sy = (double)dly;
                wl_seat_clamp_confined_xy_mt(c, sf, &sx, &sy);
                bool entered_now = (c->wl_ptr_focus_surf != sf);
                wl_seat_set_pointer_focus_ex(c, sf, sx, sy, false);
                if (!entered_now && c->wl_dpy && sf->owner &&
                    (wl_fixed_from_double(c->wl_ptr_sx) != wl_fixed_from_double(sx) ||
                     wl_fixed_from_double(c->wl_ptr_sy) != wl_fixed_from_double(sy))) {
                    uint32_t ts = (uint32_t)now_ms();
                    c->wl_ptr_sx = sx;
                    c->wl_ptr_sy = sy;
                    wl_ptr_res_t *pr;
                    wl_list_for_each(pr, &sf->owner->pointers, link) {
                        wl_pointer_send_motion(pr->res, ts, wl_fixed_from_double(sx),
                                               wl_fixed_from_double(sy));
                        if (wl_resource_get_version(pr->res) >= WL_POINTER_FRAME_SINCE_VERSION) {
                            wl_pointer_send_frame(pr->res);
                        }
                    }
                }
                if (is_held_mouse_btn(btn)) {
                    if (c->direct_mouse_btns != 0u && c->direct_mouse_slot >= 0 &&
                        c->direct_mouse_slot != dslot) {
                        wl_seat_release_ptr_btns_mt(c);
                    }
                    c->direct_mouse_slot = dslot;
                    c->direct_mouse_btns |= (1u << btn);
                    c->user_manual_unlock = false;
                    c->manual_unlock_slot = -1;
                }
                wl_seat_send_x11_btn_mt(c, btn, true);
                wl_seat_sync_constraints_mt(c);
                break;
            }
            /* Over Win98 desktop, taskbar, unfocused Stage-3 window, or 5px CSD edge -> QEMU/Win98! */
            c->last_direct_mouse_slot = -1;
            wl_seat_set_pointer_focus(c, NULL, 0.0, 0.0);
            flush_pending_mouse_now(c);
            qemu_send_mouse_move(c, xev.core.xbutton.x, xev.core.xbutton.y);
            qemu_send_mouse_btn(c, btn, true);
            break;
        }
        case ButtonRelease: {
            unsigned int btn = xev.core.xbutton.button;
            c->ignore_warp_active = false;
            c->last_host_mx = xev.core.xbutton.x;
            c->last_host_my = xev.core.xbutton.y;
            update_gl_cursor_pos_mt(c, xev.core.xbutton.x, xev.core.xbutton.y);
            if (is_held_mouse_btn(btn)) {
                c->host_mouse_btns &= ~(1u << btn);
            }
            if (btn == 1u) {
                c->last_xdnd_edge_ms = 0ULL;
            }
            wl_surf_state_t *lsf = wl_get_locked_surf_mt(c);
            if (btn >= 4u && btn <= 7u) {
                if (lsf != NULL || c->wl_ptr_focus_surf != NULL) {
                    /* Scroll wheel release on Wayland surface: already emitted as discrete axis on press */
                    break;
                }
                if (c->win98_rel_active) {
                    qemu_send_mouse_btn(c, btn, false);
                    break;
                }
                flush_pending_mouse_now(c);
                qemu_send_mouse_move(c, xev.core.xbutton.x, xev.core.xbutton.y);
                qemu_send_mouse_btn(c, btn, false);
                break;
            }
            /* Check Wayland capture ownership BEFORE checking lsf so a QEMU-owned click that
             * activated a Stage-3 window mid-press NEVER has its ButtonRelease swallowed! */
            bool was_captured = is_held_mouse_btn(btn) &&
                                (((c->direct_mouse_btns & (1u << btn)) != 0u) ||
                                 ((c->wl_ptr_btns_down & (1u << btn)) != 0u));
            if (was_captured) {
                c->direct_mouse_btns &= ~(1u << btn);
                if (c->direct_mouse_btns == 0u) c->direct_mouse_slot = -1;
                if (lsf != NULL) {
                    wl_seat_send_x11_btn_mt(c, btn, false);
                    break;
                }
                if (c->wl_ptr_focus_surf && c->wl_ptr_focus_surf->slot) {
                    int gx = 0, gy = 0;
                    int16_t rx = 0, ry = 0;
                    uint16_t rw = 0, rh = 0;
                    if (host_to_guest_xy_mt(c, xev.core.xbutton.x, xev.core.xbutton.y, &gx, &gy) &&
                        get_slot_guest_rect_mt(c, c->wl_ptr_focus_surf->slot, &rx, &ry, &rw, &rh, NULL)) {
                        double sx = (double)(gx - (int)rx);
                        double sy = (double)(gy - (int)ry);
                        wl_seat_clamp_confined_xy_mt(c, c->wl_ptr_focus_surf, &sx, &sy);
                        if (c->wl_dpy && c->wl_ptr_focus_surf->owner &&
                            (wl_fixed_from_double(c->wl_ptr_sx) != wl_fixed_from_double(sx) ||
                             wl_fixed_from_double(c->wl_ptr_sy) != wl_fixed_from_double(sy))) {
                            uint32_t ts = (uint32_t)now_ms();
                            c->wl_ptr_sx = sx;
                            c->wl_ptr_sy = sy;
                            wl_ptr_res_t *pr;
                            wl_list_for_each(pr, &c->wl_ptr_focus_surf->owner->pointers, link) {
                                wl_pointer_send_motion(pr->res, ts, wl_fixed_from_double(sx),
                                                       wl_fixed_from_double(sy));
                                if (wl_resource_get_version(pr->res) >= WL_POINTER_FRAME_SINCE_VERSION) {
                                    wl_pointer_send_frame(pr->res);
                                }
                            }
                        }
                    }
                    wl_seat_send_x11_btn_mt(c, btn, false);
                } else {
                    c->wl_ptr_btns_down &= ~(1u << btn);
                }
                /* If last button released outside Stage-3 slot, immediately leave focus & restore Win98 cursor */
                if (c->direct_mouse_btns == 0u) {
                    int nlx = 0, nly = 0;
                    int nslot = find_direct_mouse_slot_mt(c, xev.core.xbutton.x, xev.core.xbutton.y,
                                                          &nlx, &nly);
                    if (nslot < 0) {
                        c->last_direct_mouse_slot = -1;
                        wl_seat_set_pointer_focus(c, NULL, 0.0, 0.0);
                    } else if (c->slots[nslot].bound_surf != c->wl_ptr_focus_surf) {
                        wl_seat_set_pointer_focus(c, c->slots[nslot].bound_surf,
                                                  (double)nlx, (double)nly);
                    }
                }
                /* Never leak an unmatched ButtonRelease to QEMU/Win98! */
                break;
            }
            if (c->win98_rel_active) {
                qemu_send_mouse_btn(c, btn, false);
                break;
            }
            if (c->direct_wm_drag_active && btn == 1u) {
                c->direct_wm_drag_active = false;
            }
            flush_pending_mouse_now(c);
            qemu_send_mouse_move(c, xev.core.xbutton.x, xev.core.xbutton.y);
            qemu_send_mouse_btn(c, btn, false);
            /* Now that QEMU click has cleanly released, allow any newly-focused game to acquire lock */
            wl_seat_sync_constraints_mt(c);
            break;
        }
        case EnterNotify:
            c->gl_cur_in_win = true;
            c->last_host_mx = xev.core.xcrossing.x;
            c->last_host_my = xev.core.xcrossing.y;
            update_gl_cursor_pos_mt(c, xev.core.xcrossing.x, xev.core.xcrossing.y);
            apply_active_host_cursor_mt(c);
            break;
        case LeaveNotify:
            if (!c->fullscreen &&
                xev.core.xcrossing.mode == NotifyNormal &&
                xev.core.xcrossing.detail != NotifyInferior) {
                c->gl_cur_in_win = false;
                apply_active_host_cursor_mt(c);
            }
            break;
        case FocusIn:
            if (xev.core.xfocus.mode != NotifyGrab && xev.core.xfocus.mode != NotifyUngrab) {
                c->has_focus = true;
                wl_seat_check_focus_loss_mt(c);
            }
            break;
        case FocusOut:
            if (xev.core.xfocus.mode == NotifyGrab || xev.core.xfocus.mode == NotifyUngrab) {
                break;
            }
            c->has_focus               = false;
            c->host_mouse_btns         = 0u;
            c->pending_mouse           = false;
            if (c->mouse_flush_src) {
                g_source_remove(c->mouse_flush_src);
                c->mouse_flush_src = 0;
            }
            cancel_pending_portal_motion_mt(c);
            cancel_pending_fps_rel_mt(c);
            c->host_alt_super_mask     = 0u;
            __atomic_store_n(&c->sys_combo_escape_slot, -1, __ATOMIC_RELEASE);
            c->sys_combo_escape_rel_ms = 0ULL;
            c->user_manual_unlock      = false;
            c->manual_unlock_slot      = -1;
            c->last_xdnd_edge_ms       = 0ULL;
            c->ignore_warp_active      = false;
            memset(c->suppressed_rel_keys, 0, sizeof(c->suppressed_rel_keys));
            for (int li = 0; li < 3; li++) {
                if (c->wl_mirrored_lock_kc[li] != 0u) {
                    qemu_send_key(c, c->wl_mirrored_lock_kc[li], false);
                    c->wl_mirrored_lock_kc[li] = 0u;
                }
            }
            c->manual_rel_lock  = false;
            c->manual_lock_slot = -1;
            if (c->wl_locked_constraint) {
                wl_seat_deactivate_constraint_mt(c, c->wl_locked_constraint, false, true);
            }
            if (c->wl_confined_constraint) {
                wl_seat_deactivate_constraint_mt(c, c->wl_confined_constraint, false, true);
            }
            if (c->portal_rel_slot >= 0) {
                notify_portal_unlock_mt(c, c->portal_rel_slot);
                set_portal_rel_lock_mt(c, -1);
            }
            wl_seat_release_ptr_btns_mt(c);
            wl_seat_set_pointer_focus_ex(c, NULL, 0.0, 0.0, false);
            wl_seat_set_kbd_focus(c, NULL);
            if (c->direct_wm_drag_active) {
                qemu_send_mouse_btn(c, 1u, false);
                c->direct_wm_drag_active = false;
            }
            sync_win98_rel_mode_mt(c);
            break;
        case ClientMessage:
            if ((Atom)xev.core.xclient.data.l[0] == c->wm_delete) {
                g_main_loop_quit(c->loop);
            }
            break;
        default:
            break;
        }
    }

    flush_x11_motion_batches_mt(c, &saw_motion, mot_x, mot_y,
                                &w98_raw_dx, &w98_raw_dy,
                                &wl_raw_dx, &wl_raw_dy, true);
    return G_SOURCE_CONTINUE;
}

/* ============================================================================
 * X11 Direct-Flip Opaque Window Setup (EGL Config Chosen Before XCreateWindow;
 * Surface/Context/MakeCurrent Strictly Owned by Render Thread!)
 * ============================================================================ */
static int x11_nonfatal_error_handler(Display *dpy, XErrorEvent *ev) {
    char err_buf[128];
    err_buf[0] = '\0';
    if (dpy && ev) {
        XGetErrorText(dpy, ev->error_code, err_buf, (int)sizeof(err_buf));
    }
    fprintf(stderr, "[win98-compositor] X11 non-fatal error: code=%u (%s) req=%u.%u resource=0x%lx serial=%lu\n",
            ev ? (unsigned)ev->error_code : 0u,
            err_buf[0] ? err_buf : "unknown",
            ev ? (unsigned)ev->request_code : 0u,
            ev ? (unsigned)ev->minor_code : 0u,
            ev ? (unsigned long)ev->resourceid : 0UL,
            ev ? (unsigned long)ev->serial : 0UL);
    return 0;
}

static bool init_x11_window(compositor_t *c) {
    c->xdpy = XOpenDisplay(NULL);
    if (!c->xdpy) {
        fprintf(stderr, "[win98-compositor] ERROR: XOpenDisplay failed!\n");
        return false;
    }
    /* Non-fatal error handler prevents XSetInputFocus BadMatch (e.g. during VT switch) from calling exit(1) */
    XSetErrorHandler(x11_nonfatal_error_handler);

    /* Dedicated X11 Display connection for EGL/Render Thread -> ZERO XLockDisplay stutter!
     * Choose opaque EGLConfig (EGL_ALPHA_SIZE == 0) BEFORE XCreateWindow so c->xwin
     * matches the exact EGL_NATIVE_VISUAL_ID (required for NVIDIA Direct Flip!). */
    c->egl_xdpy = XOpenDisplay(NULL);
    if (!c->egl_xdpy) {
        fprintf(stderr, "[win98-compositor] ERROR: Render EGL XOpenDisplay failed!\n");
        return false;
    }
    c->egl_dpy = eglGetDisplay((EGLNativeDisplayType)c->egl_xdpy);
    if (c->egl_dpy == EGL_NO_DISPLAY) {
        fprintf(stderr, "[win98-compositor] ERROR: eglGetDisplay failed!\n");
        return false;
    }
    if (!eglInitialize(c->egl_dpy, &c->egl_maj, &c->egl_min)) {
        fprintf(stderr, "[win98-compositor] ERROR: eglInitialize failed (0x%x)\n", eglGetError());
        c->egl_dpy = EGL_NO_DISPLAY;
        return false;
    }

    int scr = DefaultScreen(c->xdpy);
    Window root = RootWindow(c->xdpy, scr);
    int sw = DisplayWidth(c->xdpy, scr);
    int sh = DisplayHeight(c->xdpy, scr);
    c->win_w = c->fullscreen ? sw : 1280;
    c->win_h = c->fullscreen ? sh : 960;

    const EGLint cfg_attr[] = {
        EGL_SURFACE_TYPE,    EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE,        8,
        EGL_GREEN_SIZE,      8,
        EGL_BLUE_SIZE,       8,
        EGL_ALPHA_SIZE,      0,
        EGL_NONE
    };
    EGLConfig cfgs[64];
    EGLint ncfg = 0;
    if (!eglChooseConfig(c->egl_dpy, cfg_attr, cfgs, 64, &ncfg) || ncfg < 1) {
        fprintf(stderr, "[win98-compositor] ERROR: eglChooseConfig failed (0x%x)!\n", eglGetError());
        return false;
    }

    VisualID def_vid = XVisualIDFromVisual(DefaultVisual(c->xdpy, scr));
    EGLConfig chosen_cfg = NULL;
    XVisualInfo *chosen_vi = NULL;
    int best_score = -1;
    EGLint chosen_r = 0, chosen_g = 0, chosen_b = 0, chosen_a = 0;

    for (EGLint i = 0; i < ncfg; i++) {
        EGLint r = 0, g = 0, b = 0, a = 0, caveat = EGL_NONE, vid = 0;
        eglGetConfigAttrib(c->egl_dpy, cfgs[i], EGL_RED_SIZE, &r);
        eglGetConfigAttrib(c->egl_dpy, cfgs[i], EGL_GREEN_SIZE, &g);
        eglGetConfigAttrib(c->egl_dpy, cfgs[i], EGL_BLUE_SIZE, &b);
        eglGetConfigAttrib(c->egl_dpy, cfgs[i], EGL_ALPHA_SIZE, &a);
        eglGetConfigAttrib(c->egl_dpy, cfgs[i], EGL_CONFIG_CAVEAT, &caveat);
        if (!eglGetConfigAttrib(c->egl_dpy, cfgs[i], EGL_NATIVE_VISUAL_ID, &vid) || vid == 0) {
            continue;
        }
        XVisualInfo vtmpl;
        memset(&vtmpl, 0, sizeof(vtmpl));
        vtmpl.visualid = (VisualID)vid;
        vtmpl.screen   = scr;
        int nvis = 0;
        XVisualInfo *vi = XGetVisualInfo(c->xdpy, VisualIDMask | VisualScreenMask, &vtmpl, &nvis);
        if (!vi || nvis < 1) {
            if (vi) XFree(vi);
            continue;
        }
        int score = 1;
        if (caveat != EGL_SLOW_CONFIG) score += 2;
        if (r == 8 && g == 8 && b == 8 && a == 0) score += 100;
        if (vi->depth == 24) score += 50;
        if (vi->class == TrueColor) score += 10;
        if (vi->visualid == def_vid) score += 5;
        if (score > best_score) {
            if (chosen_vi) XFree(chosen_vi);
            chosen_vi  = vi;
            chosen_cfg = cfgs[i];
            best_score = score;
            chosen_r = r; chosen_g = g; chosen_b = b; chosen_a = a;
        } else {
            XFree(vi);
        }
    }

    if (!chosen_cfg || !chosen_vi) {
        chosen_cfg = cfgs[0];
        XVisualInfo vtmpl;
        memset(&vtmpl, 0, sizeof(vtmpl));
        vtmpl.visualid = def_vid;
        vtmpl.screen   = scr;
        int nvis = 0;
        chosen_vi = XGetVisualInfo(c->xdpy, VisualIDMask | VisualScreenMask, &vtmpl, &nvis);
        if (!chosen_vi || nvis < 1) {
            if (chosen_vi) XFree(chosen_vi);
            fprintf(stderr, "[win98-compositor] ERROR: XGetVisualInfo failed!\n");
            return false;
        }
    }
    c->egl_cfg = chosen_cfg;
    c->xcolormap = XCreateColormap(c->xdpy, root, chosen_vi->visual, AllocNone);

    XSetWindowAttributes swa;
    memset(&swa, 0, sizeof(swa));
    swa.background_pixel = 0;
    swa.border_pixel     = 0;
    swa.colormap         = c->xcolormap;
    swa.event_mask = ExposureMask | StructureNotifyMask | KeyPressMask | KeyReleaseMask |
                     PointerMotionMask | ButtonPressMask | ButtonReleaseMask |
                     EnterWindowMask | LeaveWindowMask | FocusChangeMask;
    unsigned long cw_mask = CWBackPixel | CWBorderPixel | CWColormap | CWEventMask;
    if (c->fullscreen) {
        swa.override_redirect = True;
        cw_mask |= CWOverrideRedirect;
    }

    c->xwin = XCreateWindow(c->xdpy, root, 0, 0, (unsigned)c->win_w, (unsigned)c->win_h,
                            0, chosen_vi->depth, InputOutput, chosen_vi->visual,
                            cw_mask, &swa);
    fprintf(stderr, "[win98-compositor] X11 Direct-Flip window: %dx%d visual=0x%lx depth=%d RGBA=%d/%d/%d/%d override_redirect=%d\n",
            c->win_w, c->win_h, (unsigned long)chosen_vi->visualid, chosen_vi->depth,
            (int)chosen_r, (int)chosen_g, (int)chosen_b, (int)chosen_a, (int)c->fullscreen);
    XFree(chosen_vi);

    XStoreName(c->xdpy, c->xwin, "Windows 98 SE Pure-VirtIO [Stage-3 GPU Compositor]");
    c->wm_delete = XInternAtom(c->xdpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(c->xdpy, c->xwin, &c->wm_delete, 1);

    /* Always request compositor bypass (_NET_WM_BYPASS_COMPOSITOR = 1, Cardinal) */
    {
        Atom bypass_atom = XInternAtom(c->xdpy, "_NET_WM_BYPASS_COMPOSITOR", False);
        unsigned long bypass_val = 1;
        XChangeProperty(c->xdpy, c->xwin, bypass_atom, XA_CARDINAL, 32, PropModeReplace,
                        (unsigned char *)&bypass_val, 1);
    }

    if (c->fullscreen) {
        Atom motif = XInternAtom(c->xdpy, "_MOTIF_WM_HINTS", False);
        unsigned long mhints[5] = { 2, 0, 0, 0, 0 }; /* MWM_HINTS_DECORATIONS = 0 */
        XChangeProperty(c->xdpy, c->xwin, motif, motif, 32, PropModeReplace,
                        (unsigned char *)mhints, 5);
        Atom wm_state = XInternAtom(c->xdpy, "_NET_WM_STATE", False);
        Atom fs_atom  = XInternAtom(c->xdpy, "_NET_WM_STATE_FULLSCREEN", False);
        XChangeProperty(c->xdpy, c->xwin, wm_state, XA_ATOM, 32, PropModeReplace,
                        (unsigned char *)&fs_atom, 1);
    }

    Pixmap blank = XCreatePixmap(c->xdpy, c->xwin, 1, 1, 1);
    GC gc = XCreateGC(c->xdpy, blank, 0, NULL);
    XSetForeground(c->xdpy, gc, 0);
    XDrawPoint(c->xdpy, blank, gc, 0, 0);
    XFreeGC(c->xdpy, gc);
    XColor dummy_col;
    memset(&dummy_col, 0, sizeof(dummy_col));
    c->invis_cursor = XCreatePixmapCursor(c->xdpy, blank, blank, &dummy_col, &dummy_col, 0, 0);
    XDefineCursor(c->xdpy, c->xwin, c->invis_cursor);
    c->applied_x11_cursor = c->invis_cursor;
    XFreePixmap(c->xdpy, blank);

    XMapRaised(c->xdpy, c->xwin);
    if (c->fullscreen) {
        XMoveResizeWindow(c->xdpy, c->xwin, 0, 0, (unsigned)c->win_w, (unsigned)c->win_h);
        XSync(c->xdpy, False);
        XSetInputFocus(c->xdpy, c->xwin, RevertToParent, CurrentTime);
        c->has_focus = true;
    }
    XSync(c->xdpy, False);
    c->gl_cur_in_win = c->fullscreen;
    {
        Window q_root = None, q_child = None;
        int q_rx = 0, q_ry = 0, q_wx = c->win_w / 2, q_wy = c->win_h / 2;
        unsigned int q_mask = 0;
        if (XQueryPointer(c->xdpy, c->xwin, &q_root, &q_child,
                          &q_rx, &q_ry, &q_wx, &q_wy, &q_mask)) {
            c->last_host_mx = q_wx;
            c->last_host_my = q_wy;
            __atomic_store_n(&c->gl_cur_x, q_wx, __ATOMIC_RELEASE);
            __atomic_store_n(&c->gl_cur_y, q_wy, __ATOMIC_RELEASE);
            if (q_wx >= 0 && q_wy >= 0 && q_wx < c->win_w && q_wy < c->win_h) {
                c->gl_cur_in_win = true;
            }
        } else {
            __atomic_store_n(&c->gl_cur_x, c->win_w / 2, __ATOMIC_RELEASE);
            __atomic_store_n(&c->gl_cur_y, c->win_h / 2, __ATOMIC_RELEASE);
        }
    }
    init_xrandr_mt(c);

    /* Host XKB keymap memfd + live XkbStateNotify modifier tracking + detectable repeat + 0-hop cursor cache */
    c->xkb_ev_base = wl_xkb_select_state_events(c->xdpy);
    {
        Bool detectable = False;
        XkbSetDetectableAutoRepeat(c->xdpy, True, &detectable);
        c->xkb_detectable_repeat = (detectable == True);
    }
    if (!wl_xkb_build_keymap_memfd(c->xdpy, &c->xkb_keymap_fd, &c->xkb_keymap_size)) {
        fprintf(stderr, "[win98-compositor] WARN: wl_xkb_build_keymap_memfd failed!\n");
        c->xkb_keymap_fd   = -1;
        c->xkb_keymap_size = 0u;
    } else {
        fprintf(stderr, "[win98-compositor] Host XKB keymap memfd ready (%u bytes, xkb_ev_base=%d)\n",
                c->xkb_keymap_size, c->xkb_ev_base);
    }
    (void)wl_xkb_query_mods(c->xdpy, &c->xkb_mods_depressed, &c->xkb_mods_latched,
                            &c->xkb_mods_locked, &c->xkb_mods_group);
    c->cursor_cache = wl_cursor_cache_create(c->xdpy);
    {
        int std_cur_n = 0;
        c->cursor_classifier = wl_cursor_std_classifier_create(c->xdpy, &std_cur_n);
        fprintf(stderr, "[win98-compositor] Standard Linux cursor classifier ready (%d Adwaita + X11 core font hashes -> native Win98 theme)\n",
                std_cur_n);
    }

    /* Configure Win98/Portal/FPS mouse coalescing rates unconditionally (works with or without XI2) */
    c->guest_mouse_min_iv_ms  = 8ULL;
    c->portal_mouse_min_iv_ms = 4ULL;    /* 250 Hz default */
    c->fps_mouse_min_iv_us    = 1000ULL; /* 1000 Hz (1 ms lossless batch) default */
    {
        const char *ghz = getenv("WIN98_GUEST_MOUSE_HZ");
        if (ghz && ghz[0]) {
            int hz = atoi(ghz);
            if (hz >= 30 && hz <= 1000) {
                uint64_t iv = (uint64_t)(1000 / hz);
                c->guest_mouse_min_iv_ms = (iv < 1ULL) ? 1ULL : iv;
            }
        }
        const char *phz = getenv("WIN98_PORTAL_MOUSE_HZ");
        if (phz && phz[0]) {
            if (strcmp(phz, "raw") == 0 || strcmp(phz, "0") == 0) {
                c->portal_mouse_min_iv_ms = 0ULL;
            } else {
                int hz = atoi(phz);
                if (hz >= 60 && hz <= 1000) {
                    uint64_t iv = (uint64_t)(1000 / hz);
                    c->portal_mouse_min_iv_ms = (iv < 1ULL) ? 1ULL : iv;
                }
            }
        }
        const char *fhz = getenv("WIN98_FPS_MOUSE_HZ");
        if (fhz && fhz[0]) {
            if (strcmp(fhz, "raw") == 0 || strcmp(fhz, "0") == 0) {
                c->fps_mouse_min_iv_us = 0ULL;
            } else {
                int hz = atoi(fhz);
                if (hz >= 125 && hz <= 4000) {
                    c->fps_mouse_min_iv_us = (uint64_t)(1000000 / hz);
                }
            }
        }
    }

    /* Enable XInput2 XI_RawMotion + XI_HierarchyChanged on root window for 360-deg FPS mouselook (#44) */
    {
        int ev_base = 0, err_base = 0;
        if (XQueryExtension(c->xdpy, "XInputExtension", &c->xi_opcode, &ev_base, &err_base)) {
            int maj = 2, min = 2;
            if (XIQueryVersion(c->xdpy, &maj, &min) == Success) {
                XIEventMask xim[2];
                unsigned char mask_master[XIMaskLen(XI_LASTEVENT)];
                unsigned char mask_all[XIMaskLen(XI_LASTEVENT)];
                memset(mask_master, 0, sizeof(mask_master));
                memset(mask_all, 0, sizeof(mask_all));
                xim[0].deviceid = XIAllMasterDevices;
                xim[0].mask_len = sizeof(mask_master);
                xim[0].mask     = mask_master;
                XISetMask(mask_master, XI_RawMotion);
                XISetMask(mask_master, XI_DeviceChanged);
                /* XI_HierarchyChanged is only legal on XIAllDevices per XInput2 spec */
                xim[1].deviceid = XIAllDevices;
                xim[1].mask_len = sizeof(mask_all);
                xim[1].mask     = mask_all;
                XISetMask(mask_all, XI_HierarchyChanged);
                XISelectEvents(c->xdpy, root, xim, 2);
                XFlush(c->xdpy);
                c->has_xi2 = true;
                fprintf(stderr, "[win98-compositor] XInput2 %d.%d XI_RawMotion ACTIVE (guest_mouse_iv=%llums, 360-deg FPS mouselook ready!)\n",
                        maj, min, (unsigned long long)c->guest_mouse_min_iv_ms);
                probe_xi2_valuators_mt(c);
                apply_libinput_mouse_prefs_mt(c);
            }
        }
    }

    g_unix_fd_add(ConnectionNumber(c->xdpy), G_IO_IN, on_x11_fd, c);
    return true;
}

static gboolean on_term_signal(gpointer user_data) {
    compositor_t *c = (compositor_t *)user_data;
    c->shutting_down = true;
    if (c->vmmous_shm) {
        __atomic_store_n(&c->vmmous_shm->rel_active, 0u, __ATOMIC_RELEASE);
    }
    if (c->pointer_grabbed && c->xdpy) {
        XUngrabPointer(c->xdpy, CurrentTime);
        XFlush(c->xdpy);
        c->pointer_grabbed = false;
    }
    g_main_loop_quit(c->loop);
    return G_SOURCE_REMOVE;
}

static gboolean on_dump_signal(gpointer user_data) {
    compositor_t *c = (compositor_t *)user_data;
    pthread_mutex_lock(&c->lock);
    c->dump_native_req = true;
    c->render_dirty = true;
    pthread_cond_signal(&c->cond);
    pthread_mutex_unlock(&c->lock);
    return G_SOURCE_CONTINUE;
}

static void init_stage3_shm(compositor_t *c) {
    const char *path = c->shm_path[0] ? c->shm_path : getenv("PORTAL_SHM_PATH");
    if (!path || !path[0]) {
        if (access("/dev/shm/win98-portal-9898.shm", R_OK) == 0) {
            path = "/dev/shm/win98-portal-9898.shm";
        } else if (access("/dev/shm/win98-portal.shm", R_OK) == 0) {
            path = "/dev/shm/win98-portal.shm";
        } else {
            return;
        }
    }
    if (strcmp(path, "none") == 0) return;

    int fd = open(path, O_RDWR);
    int prot = PROT_READ | PROT_WRITE;
    if (fd < 0) {
        fd = open(path, O_RDONLY);
        prot = PROT_READ;
    }
    if (fd < 0) return;

    struct stat st;
    if (fstat(fd, &st) != 0 || (size_t)st.st_size < (size_t)(VIOTIME_SHM_OFFSET + 4096u)) {
        close(fd);
        return;
    }
    void *p = mmap(NULL, 12288u, prot, MAP_SHARED, fd, (off_t)STAGE3_SHM_OFFSET);
    if (p == MAP_FAILED) {
        close(fd);
        return;
    }

    c->s3_shm          = (stage3_shm_page_t *)p;
    c->s3_shm_writable = ((prot & PROT_WRITE) != 0);
    c->vmmous_shm      = c->s3_shm_writable ? (vmmous_rel_shm_t *)((uint8_t *)p + 4096u) : NULL;
    c->viotime_shm     = c->s3_shm_writable ? (volatile viotime_shm_t *)((uint8_t *)p + 8192u) : NULL;
    if (c->s3_shm_writable) {
        bool locked = false;
        for (;;) {
            if (flock(fd, LOCK_EX) == 0) { locked = true; break; }
            if (errno != EINTR) break;
        }
        uint32_t cur_magic = __atomic_load_n(&c->s3_shm->magic, __ATOMIC_ACQUIRE);
        uint32_t cur_ver   = __atomic_load_n(&c->s3_shm->version, __ATOMIC_ACQUIRE);
        if (cur_magic != STAGE3_SHM_MAGIC || cur_ver != STAGE3_SHM_VERSION) {
            memset(p, 0, 4096u);
            __atomic_store_n(&c->s3_shm->version,   STAGE3_SHM_VERSION, __ATOMIC_RELAXED);
            __atomic_store_n(&c->s3_shm->max_slots, STAGE3_MAX_SLOTS,   __ATOMIC_RELAXED);
            __atomic_store_n(&c->s3_shm->magic,     STAGE3_SHM_MAGIC,   __ATOMIC_RELEASE);
        }
        memset((void *)c->vmmous_shm, 0, 4096u);
        __atomic_store_n(&c->vmmous_shm->version,    VMMOUS_SHM_VERSION, __ATOMIC_RELAXED);
        __atomic_store_n(&c->vmmous_shm->rel_active, 0u,                 __ATOMIC_RELAXED);
        __atomic_store_n(&c->vmmous_shm->magic,      VMMOUS_SHM_MAGIC,   __ATOMIC_RELEASE);
        viotime_publish_shm(c->viotime_shm, "win98-compositor");
        if (c->viotime_shm) {
            uint32_t per_us = (c->monitor_period_us >= 2500ULL) ? (uint32_t)c->monitor_period_us : 16667u;
            __atomic_store_n(&c->viotime_shm->vblank_period_us, per_us, __ATOMIC_RELAXED);
            __atomic_store_n(&c->viotime_shm->vblank_flags, 1u, __ATOMIC_RELAXED);
            __atomic_store_n(&c->viotime_shm->vblank_magic, VIOTIME_VBLANK_MAGIC, __ATOMIC_RELEASE);
        }
        if (locked) {
            flock(fd, LOCK_UN);
        }
    }
    close(fd);
    fprintf(stderr, "[win98-compositor] Mapped Stage-3 IVSHMEM v%u live-rect (+0x%X, %s), raw-FPS mouse (+0x%X) & TSC (+0x%X) pages (%s)\n",
            (unsigned)STAGE3_SHM_VERSION, (unsigned)STAGE3_SHM_OFFSET,
            c->s3_shm_writable ? "RW-init/RO-runtime" : "RO",
            (unsigned)VMMOUS_SHM_OFFSET, (unsigned)VIOTIME_SHM_OFFSET, path);
}

int main(int argc, char **argv) {
    /* Prevent NVIDIA libEGL/GLES from busy-spinning a Celeron core or queuing 2-3 swap frames! */
    setenv("__GL_YIELD", "USLEEP", 0);
    setenv("__GL_MaxFramesAllowed", "1", 0);
    XInitThreads();

    memset(&g_comp, 0, sizeof(g_comp));
    g_comp.fullscreen = true;
    g_comp.next_slot_epoch = 1u;
    g_comp.xcolormap = None;
    g_comp.egl_dpy = EGL_NO_DISPLAY;
    g_comp.egl_ctx = EGL_NO_CONTEXT;
    g_comp.egl_surf = EGL_NO_SURFACE;
    g_comp.drm_fd = -1;
    g_comp.vblank_fd = -1;
    g_comp.vblank_period_us = 16667ULL;
    g_comp.monitor_period_us = 16667ULL;
    g_comp.late_latch_enabled = true;
    g_comp.use_gl_cursor = true;
    g_comp.redzone_us = 2500u;
    g_comp.rolling_max_draw_us = 1500ULL;
    g_comp.xi_rel_x_val = 0;
    g_comp.xi_rel_y_val = 1;
    g_comp.portal_rel_slot = -1;
    g_comp.manual_lock_slot = -1;
    g_comp.manual_unlock_slot = -1;
    g_comp.sys_combo_escape_slot = -1;
    g_comp.low_lat_hint_slot = -1;
    g_comp.last_direct_mouse_slot = -1;
    g_comp.direct_mouse_slot = -1;
    g_comp.xkb_ev_base = -1;
    g_comp.xkb_keymap_fd = -1;
    g_comp.applied_x11_cursor = None;
    for (unsigned i = 0; i < STAGE3_WIN98_STD_CURSORS; i++) {
        g_comp.win98_std_cur[i].x11_cur = None;
    }
    {
        const char *win_env    = getenv("WIN98_WINDOWED");
        const char *sync_env   = getenv("WIN98_SYNC_HOST_MODE");
        const char *max_hz_env = getenv("WIN98_MAX_HOST_HZ");
        const char *tear_env   = getenv("WIN98_ALLOW_TEARING");
        const char *ll_env     = getenv("WIN98_LATE_LATCH");
        const char *glcur_env  = getenv("WIN98_GL_CURSOR");
        const char *rz_env     = getenv("WIN98_REDZONE_US");
        const char *scale_env  = getenv("WIN98_SCALE_MODE");
        if (win_env && strcmp(win_env, "1") == 0) g_comp.fullscreen = false;
        g_comp.sync_host_mode = (sync_env && strcmp(sync_env, "1") == 0);
        g_comp.allow_tearing  = (tear_env && strcmp(tear_env, "1") == 0);
        if (scale_env) {
            if (strcmp(scale_env, "integer") == 0)      g_scale_mode = 1;
            else if (strcmp(scale_env, "stretch") == 0) g_scale_mode = 2;
            else if (strcmp(scale_env, "center") == 0)  g_scale_mode = 3;
            else                                        g_scale_mode = 0;
        }
        if (ll_env && strcmp(ll_env, "0") == 0) g_comp.late_latch_enabled = false;
        if (glcur_env && strcmp(glcur_env, "0") == 0) g_comp.use_gl_cursor = false;
        if (rz_env && rz_env[0]) {
            int v = atoi(rz_env);
            if (v >= 0 && v <= 12000) g_comp.redzone_us = (uint32_t)v;
        }
        if (max_hz_env && max_hz_env[0]) {
            double mh = atof(max_hz_env);
            if (mh > 0.0) g_comp.rr_max_hz = mh;
        }
    }
    g_comp.dmabuf_table_fd = -1;
    g_comp.ctrl_srv_fd = -1;
    g_comp.draw_done_efd = -1;
    g_comp.latch_done_efd = -1;
    g_comp.swap_done_efd = -1;
    g_comp.win98_egl_img = EGL_NO_IMAGE_KHR;
    wl_list_init(&g_comp.xdg_outputs);
    for (int i = 0; i < 4; i++) g_comp.pending_w98_dmabuf.fd[i] = -1;
    snprintf(g_comp.dbus_addr, sizeof(g_comp.dbus_addr),
             "unix:path=/run/win98-appliance/qemu-dbus.sock");
    snprintf(g_comp.ctrl_sock_path, sizeof(g_comp.ctrl_sock_path),
             "%s", STAGE3_DEFAULT_SOCK);

    pthread_mutex_init(&g_comp.lock, NULL);
    {
        pthread_condattr_t cattr;
        pthread_condattr_init(&cattr);
        pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
        pthread_cond_init(&g_comp.cond, &cattr);
        pthread_condattr_destroy(&cattr);
    }
    pthread_cond_init(&g_comp.egl_ready_cond, NULL);

    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        g_comp.slots[i].index = (int)i;
        wl_list_init(&g_comp.slots[i].frame_cbs);
        g_comp.slots[i].uv_w = 1.0f;
        g_comp.slots[i].uv_h = 1.0f;
    }
    for (unsigned i = 0; i < STAGE3_MAX_CLIENTS; i++) {
        g_comp.clients[i].id = (int)i;
        g_comp.clients[i].ctrl_fd = -1;
        g_comp.clients[i].legacy_slot = -1;
        g_comp.clients[i].cursor_x11 = None;
        wl_list_init(&g_comp.clients[i].outputs);
        wl_list_init(&g_comp.clients[i].seats);
        wl_list_init(&g_comp.clients[i].pointers);
        wl_list_init(&g_comp.clients[i].keyboards);
        wl_list_init(&g_comp.clients[i].rel_pointers);
    }

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--dbus-addr") == 0 && i + 1 < argc) {
            snprintf(g_comp.dbus_addr, sizeof(g_comp.dbus_addr), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--ctrl-sock") == 0 && i + 1 < argc) {
            snprintf(g_comp.ctrl_sock_path, sizeof(g_comp.ctrl_sock_path), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--shm-path") == 0 && i + 1 < argc) {
            snprintf(g_comp.shm_path, sizeof(g_comp.shm_path), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--windowed") == 0) {
            g_comp.fullscreen = false;
        } else if (strcmp(argv[i], "--max-hz") == 0 && i + 1 < argc) {
            double mh = atof(argv[++i]);
            g_comp.rr_max_hz = (mh > 0.0) ? mh : 0.0;
        }
    }

    init_stage3_shm(&g_comp);

    signal(SIGPIPE, SIG_IGN);
    g_comp.draw_done_efd  = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    g_comp.latch_done_efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    g_comp.swap_done_efd  = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (g_comp.draw_done_efd < 0 || g_comp.latch_done_efd < 0 || g_comp.swap_done_efd < 0) {
        perror("eventfd");
        return 1;
    }

    g_comp.loop = g_main_loop_new(NULL, FALSE);
    g_unix_signal_add(SIGINT,  on_term_signal, &g_comp);
    g_unix_signal_add(SIGTERM, on_term_signal, &g_comp);
    g_unix_signal_add(SIGUSR1, on_dump_signal, &g_comp);

    int ret = 0;

    if (!init_x11_window(&g_comp)) {
        ret = 1;
        goto shutdown;
    }

    /* Spawn dedicated EGL/GLES3 Render Thread and wait for EGL init */
    if (pthread_create(&g_comp.render_tid, NULL, render_thread_fn, &g_comp) != 0) {
        perror("pthread_create(render)");
        ret = 1;
        goto shutdown;
    }
    g_comp.render_started = true;

    pthread_mutex_lock(&g_comp.lock);
    while (!g_comp.egl_ready) {
        pthread_cond_wait(&g_comp.egl_ready_cond, &g_comp.lock);
    }
    bool egl_ok = g_comp.egl_init_ok;
    pthread_mutex_unlock(&g_comp.lock);
    if (!egl_ok) {
        pthread_join(g_comp.render_tid, NULL);
        g_comp.render_started = false;
        ret = 1;
        goto shutdown;
    }

    if (!init_wayland_server(&g_comp)) {
        fprintf(stderr, "[win98-compositor] ERROR: Wayland server init failed!\n");
        ret = 1;
        goto shutdown;
    }
    if (!init_ctrl_socket(&g_comp)) {
        ret = 1;
        goto shutdown;
    }

    g_unix_fd_add(g_comp.draw_done_efd,  G_IO_IN, on_draw_done,  &g_comp);
    g_unix_fd_add(g_comp.latch_done_efd, G_IO_IN, on_latch_done, &g_comp);
    g_unix_fd_add(g_comp.swap_done_efd,  G_IO_IN, on_swap_done,  &g_comp);
    g_timeout_add(150, try_connect_qemu, &g_comp);

    g_main_loop_run(g_comp.loop);

shutdown:
    g_comp.shutting_down = true;
    if (g_comp.tombstone_timer_src) {
        g_source_remove(g_comp.tombstone_timer_src);
        g_comp.tombstone_timer_src = 0;
    }
    if (g_comp.w98_shm_recheck_timer_src) {
        g_source_remove(g_comp.w98_shm_recheck_timer_src);
        g_comp.w98_shm_recheck_timer_src = 0;
    }
    for (unsigned i = 0; i < STAGE3_MAX_SLOTS; i++) {
        slot_clear_tombstone_mt(&g_comp, &g_comp.slots[i]);
    }
    pthread_mutex_lock(&g_comp.lock);
    g_comp.quit = true;
    pthread_cond_signal(&g_comp.cond);
    pthread_mutex_unlock(&g_comp.lock);

    if (g_comp.vmmous_shm) {
        __atomic_store_n(&g_comp.vmmous_shm->rel_active, 0u, __ATOMIC_RELEASE);
    }
    if (g_comp.xdpy && g_comp.pointer_grabbed) {
        XUngrabPointer(g_comp.xdpy, CurrentTime);
        XFlush(g_comp.xdpy);
        g_comp.pointer_grabbed = false;
    }
    if (g_comp.idle_cb_timer_src) {
        g_source_remove(g_comp.idle_cb_timer_src);
        g_comp.idle_cb_timer_src = 0;
    }
    if (g_comp.win98_settle_timer_src) {
        g_source_remove(g_comp.win98_settle_timer_src);
        g_comp.win98_settle_timer_src = 0;
    }
    if (g_comp.portal_mouse_flush_src) {
        g_source_remove(g_comp.portal_mouse_flush_src);
        g_comp.portal_mouse_flush_src = 0;
    }
    if (g_comp.fps_mouse_flush_src) {
        g_source_remove(g_comp.fps_mouse_flush_src);
        g_comp.fps_mouse_flush_src = 0;
    }
    for (unsigned ci = 0; ci < STAGE3_MAX_CLIENTS; ci++) {
        client_cancel_cursor_hot_timer_mt(&g_comp.clients[ci]);
        g_comp.clients[ci].last_cursor_surf = NULL;
    }
    flush_pending_update_reply_mt(&g_comp, true);

    /* Stop & join Render Thread FIRST so shutdown is 100% single-threaded (zero frame_count race,
     * zero spurious VSync draws during Wayland teardown, and all EGL/GL objects destroyed cleanly). */
    if (g_comp.render_started) {
        pthread_join(g_comp.render_tid, NULL);
        g_comp.render_started = false;
    } else {
        if (g_comp.egl_dpy != EGL_NO_DISPLAY) {
            eglTerminate(g_comp.egl_dpy);
            g_comp.egl_dpy = EGL_NO_DISPLAY;
        }
        if (g_comp.egl_xdpy) {
            XCloseDisplay(g_comp.egl_xdpy);
            g_comp.egl_xdpy = NULL;
        }
    }

    fprintf(stderr, "[win98-compositor] Shutting down (presented %llu frames)...\n",
            (unsigned long long)g_comp.frame_count);

    /* Destroy Wayland clients BEFORE display & drm_fd (clear g_comp.wl_dpy first to block re-entrant flushes) */
    if (g_comp.wl_dpy) {
        struct wl_display *dpy = g_comp.wl_dpy;
        g_comp.wl_dpy = NULL;
        wl_display_destroy_clients(dpy);
        wl_display_destroy(dpy);
    }
    if (g_comp.vmmous_shm) {
        __atomic_store_n(&g_comp.vmmous_shm->rel_active, 0u, __ATOMIC_RELEASE);
    }
    if (g_comp.xdpy) {
        XUngrabPointer(g_comp.xdpy, CurrentTime);
        XFlush(g_comp.xdpy);
        g_comp.pointer_grabbed = false;
    }
    if (g_comp.idle_cb_timer_src) {
        g_source_remove(g_comp.idle_cb_timer_src);
        g_comp.idle_cb_timer_src = 0;
    }

    /* Single-threaded final drain of any DMA-BUFs retired during client teardown */
    drain_rt_done_bufs_mt(&g_comp);
    {
        wl_dmabuf_buf_t *rb = g_comp.retired_dmabufs;
        g_comp.retired_dmabufs = NULL;
        while (rb) {
            wl_dmabuf_buf_t *nxt = rb->next_retired;
            for (int p = 0; p < 4; p++) {
                if (rb->fd[p] >= 0) {
                    close(rb->fd[p]);
                    rb->fd[p] = -1;
                }
            }
            free(rb);
            rb = nxt;
        }
    }

    if (g_comp.ctrl_srv_fd >= 0) {
        close(g_comp.ctrl_srv_fd);
        g_comp.ctrl_srv_fd = -1;
        unlink(g_comp.ctrl_sock_path);
    }
    if (g_comp.draw_done_efd >= 0)  close(g_comp.draw_done_efd);
    if (g_comp.latch_done_efd >= 0) close(g_comp.latch_done_efd);
    if (g_comp.swap_done_efd >= 0)  close(g_comp.swap_done_efd);
    if (g_comp.dmabuf_table_fd >= 0) close(g_comp.dmabuf_table_fd);
    if (g_comp.xkb_keymap_fd >= 0) {
        close(g_comp.xkb_keymap_fd);
        g_comp.xkb_keymap_fd = -1;
    }
    if (g_comp.drm_fd >= 0) close(g_comp.drm_fd);
    if (g_comp.s3_shm) {
        munmap(g_comp.s3_shm, 8192u);
        g_comp.s3_shm = NULL;
        g_comp.vmmous_shm = NULL;
    }
    free(g_comp.pixman_rgba);
    free(g_comp.cursor_argb);
    free(g_comp.gl_cur_rgba);
    if (g_comp.cursor_classifier) {
        wl_cursor_std_classifier_destroy(g_comp.cursor_classifier);
        g_comp.cursor_classifier = NULL;
    }
    for (unsigned i = 0; i < STAGE3_WIN98_STD_CURSORS; i++) {
        free(g_comp.win98_std_cur[i].argb);
        g_comp.win98_std_cur[i].argb = NULL;
    }
    if (g_comp.xdpy) {
        xrandr_restore_native_mt(&g_comp);
        g_comp.applied_x11_cursor = None;
        if (g_comp.xwin != None) {
            XDefineCursor(g_comp.xdpy, g_comp.xwin, None);
        }
        for (unsigned i = 0; i < STAGE3_WIN98_STD_CURSORS; i++) {
            if (g_comp.win98_std_cur[i].x11_cur != None) {
                XFreeCursor(g_comp.xdpy, g_comp.win98_std_cur[i].x11_cur);
                g_comp.win98_std_cur[i].x11_cur = None;
            }
        }
        if (g_comp.cursor_cache) {
            wl_cursor_cache_destroy(g_comp.cursor_cache);
            g_comp.cursor_cache = NULL;
        }
        if (g_comp.guest_cursor != None) XFreeCursor(g_comp.xdpy, g_comp.guest_cursor);
        if (g_comp.invis_cursor != None) XFreeCursor(g_comp.xdpy, g_comp.invis_cursor);
        if (g_comp.xwin != None) {
            XDestroyWindow(g_comp.xdpy, g_comp.xwin);
            g_comp.xwin = None;
        }
        if (g_comp.xcolormap != None) {
            XFreeColormap(g_comp.xdpy, g_comp.xcolormap);
            g_comp.xcolormap = None;
        }
    }
    if (g_comp.p2p_conn) g_object_unref(g_comp.p2p_conn);
    if (g_comp.bus_conn) g_object_unref(g_comp.bus_conn);
    if (g_comp.xdpy) XCloseDisplay(g_comp.xdpy);
    pthread_cond_destroy(&g_comp.egl_ready_cond);
    pthread_cond_destroy(&g_comp.cond);
    pthread_mutex_destroy(&g_comp.lock);
    if (g_comp.loop) g_main_loop_unref(g_comp.loop);
    return ret;
}
