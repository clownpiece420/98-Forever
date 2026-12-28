/*
 * stage3_ipc.h - Localhost Unix IPC & Shared IVSHMEM Live Rects between
 *                portal-hostd, portal98.exe, and win98-compositor
 *
 * Uses SOCK_SEQPACKET with SCM_RIGHTS fd passing so portal-hostd attaches each
 * Stage-3 Xwayland (-rootless or rootful) session into win98-compositor's
 * embedded Wayland (zwp_linux_dmabuf_v1 v4 + xwayland_shell_v1 + xdg_wm_base
 * + optional wp_linux_drm_syncobj_manager_v1) compositor.
 *
 * Also defines the zero-latency IVSHMEM live rect page at offset 0x00F02000
 * (right after viosnd_shm_page_t at 0x00F01000) so portal98.exe writes live
 * drag/resize coordinates directly into host RAM (<1 us) read by win98-compositor
 * on every present for 0-frame drag lag (#43).
 */
#ifndef STAGE3_IPC_H
#define STAGE3_IPC_H

#include <stdint.h>

#define STAGE3_CTRL_MAGIC    0x53334354u  /* "S3CT" */
#define STAGE3_REPLY_MAGIC   0x53335250u  /* "S3RP" */
#define STAGE3_MAX_SLOTS     12u          /* 12 simultaneous Stage-3 GPU windows/dialogs/popups (#23) */
#define STAGE3_MAX_CLIENTS   12u          /* Up to 12 concurrent Xwayland sessions */
#define STAGE3_DEFAULT_SOCK  "/run/win98-appliance/compositor-ctrl.sock"

/* Zero-Latency IVSHMEM Live Rect Page (#43, inside 16 MB IVSHMEM BAR2) */
#define STAGE3_SHM_OFFSET       0x00F02000u  /* 4 KB page (after Stage-2 15 MB + viosnd9 4 KB) */
#define STAGE3_SHM_MAGIC        0x53335254u  /* "S3RT" */
#define STAGE3_SHM_VERSION      2u           /* Wave 5 IVSHMEM v2: 64B-aligned slots, epoch, Z-order, SYSRGN clip-rects */
#define STAGE3_MAX_CLIP_RECTS   24u          /* Up to 24 visible Win98 clip-rects per slot */

/* Zero-Latency IVSHMEM Raw Relative FPS Mouse Page (#44, immediately after Stage-3 live rects) */
#define VMMOUS_SHM_OFFSET    0x00F03000u  /* 4 KB page (raw unclamped XI_RawMotion for Win98 3D games) */
#define VMMOUS_SHM_MAGIC     0x564D524Du  /* "VMRM" */
#define VMMOUS_SHM_VERSION   1u

/* Zero-VMEXIT Ring-0 Invariant-TSC VTD/QPC Calibration Page (immediately after vmmous9) */
#define VIOTIME_SHM_OFFSET      0x00F04000u  /* 4 KB page (calibrated host TSC -> 1,193,180 Hz QPC) */
#define VIOTIME_SHM_MAGIC       0x39435354u  /* "TSC9" */
#define VIOTIME_SHM_VERSION     1u
#define VIOTIME_QPC_FREQ_HZ     1193180u     /* Exact Win98SE KERNEL32!QueryPerformanceFrequency (0x1234DC) */
#define VIOTIME_FLAG_INVARIANT  0x00000001u  /* Host CPUID 0x80000007 EDX.8 (Invariant TSC) verified */
#define VIOTIME_FLAG_CALIBRATED 0x00000002u  /* Host tsc_hz & (mult, shift) calibrated vs CLOCK_MONOTONIC_RAW */
#define VIOTIME_VBLANK_MAGIC    0x394C4256u  /* "VBL9" (Live monitor VBlank counter at offset +32) */

/* Commands: portal-hostd -> win98-compositor */
#define S3CMD_ATTACH_SLOT    1u  /* Legacy rootful: 1 SCM_RIGHTS fd, attaches fixed slot */
#define S3CMD_DETACH_SLOT    2u  /* Legacy rootful: tear down fixed slot + client */
#define S3CMD_SET_RECT       3u  /* Update Win98 desktop screen rect + visibility */
#define S3CMD_RESIZE_SLOT    4u  /* Legacy rootful: resize xdg_toplevel to (w, h) */
#define S3CMD_ATTACH_CLIENT  5u  /* Rootless: 1 SCM_RIGHTS fd -> replies client_id */
#define S3CMD_DETACH_CLIENT  6u  /* Rootless: destroy client_id + all its bound slots */
#define S3CMD_BIND_SURFACE   7u  /* Rootless: bind (client_id, wl_serial/wl_id) -> replies slot+key */
#define S3CMD_UNBIND_SURFACE 8u  /* Rootless: release single slot (window/dialog/popup closed) */
#define S3CMD_MOUSE_LOCK      9u  /* Engage/release raw XI_RawMotion relative FPS capture (#44); visible=2: unlocked low-latency FS present */
#define S3CMD_WM_DRAG_HANDOFF 10u /* Sync handoff of host LMB + cursor to QEMU/Win98 for CSD MoveResize / XDND */
#define S3CMD_SET_WIN98_CURSOR 11u /* Upload native Win98 std cursor bitmap: slot=shape(0..11), x=hx, y=hy, w, h, 1 SCM_RIGHTS memfd (w*h*4 premul ARGB) */
#define STAGE3_WIN98_STD_CURSORS 12u /* PCURSOR_ARROW(0) .. PCURSOR_SIZEALL(11) */

/* Unsolicited Events: win98-compositor -> portal-hostd (over same SOCK_SEQPACKET fd) */
#define S3EVT_EXT_MOUSE       101u /* Direct mouse buttons (1-9) at slot-local (x, y) (#51/#44/Option 2) */
#define S3EVT_REL_MOUSE       102u /* Raw unclamped XI_RawMotion (dx=x, dy=y) for 3D FPS games (#44) */
#define S3EVT_KEY             103u /* Direct low-latency key (x=evdev_x11_keycode, visible=down) (#44/Option 2) */
#define S3EVT_MOUSE_UNLOCK    104u /* Compositor released pointer lock (Ctrl+Alt+Del/G or Win98 cursor) */
#define S3EVT_ABS_MOUSE       105u /* Direct bare-metal pointer move / XDND edge trigger */
#define S3EVT_SLOT_READY      106u /* First real GPU/SHM buffer committed on slot (slot=idx, req_id=epoch) */

/* Flags on S3CMD_BIND_SURFACE / S3CMD_SET_RECT */
#define S3F_POPUP             0x01u
#define S3F_FOCUSED           0x02u

/* Per-slot live IVSHMEM flags (written by portal98.exe, read-only by win98-compositor) */
#define S3SHM_DIRECT_INPUT_OK 0x01u /* Safe for bare-metal direct input (active fg, no Win98 modal/drag/menu) */
#define S3SHM_CSD_MODE        0x02u /* Borderless CSD window (outer 5px edge belongs to Win98 WM_NCHITTEST) */
#define S3SHM_FULLSCREEN      0x04u /* Edge-to-edge fullscreen window (covers Win98 taskbar) */
#define S3SHM_MAXIMIZED       0x08u /* Maximized window (no 5px CSD resize borders) */
#define S3SHM_CLIP_VALID      0x10u /* clips[0..clip_count-1] & z_order are freshly computed from Win98 Z-order */
#define S3SHM_FULLY_OCCLUDED  0x20u /* 100% covered by higher-Z opaque Win98/Stage-3 windows -> 1 Hz throttle */
#define S3SHM_DRAGGING        0x40u /* Active Win98 move/resize -> force Mode 0 phase-key drag sync */
#define S3SHM_TOPMOST         0x80u /* WS_EX_TOPMOST window */

#pragma pack(push, 1)

typedef struct stage3_ctrl_msg {
    uint32_t magic;
    uint16_t cmd;
    uint16_t slot;        /* slot (0..STAGE3_MAX_SLOTS-1) or client_id for ATTACH/DETACH/BIND */
    int16_t  x;           /* desktop X (or slot-local X for S3EVT_EXT_MOUSE) */
    int16_t  y;           /* desktop Y (or slot-local Y for S3EVT_EXT_MOUSE) */
    uint16_t w;
    uint16_t h;
    uint8_t  visible;     /* visible (SET_RECT) or down (S3EVT_EXT_MOUSE) */
    uint8_t  key_r;       /* chroma key R (or xbtn 6/7/8/9 for S3EVT_EXT_MOUSE) */
    uint8_t  key_g;       /* chroma key G (or S3F_* flags for BIND/SET_RECT) */
    uint8_t  key_b;       /* chroma key B */
    uint64_t wl_serial;   /* xwayland_surface_v1 serial (0 = use wl_surf_id) */
    uint32_t wl_surf_id;  /* legacy WL_SURFACE_ID object id (when wl_serial == 0) */
    uint32_t req_id;      /* echoed back in stage3_ctrl_reply_t */
} stage3_ctrl_msg_t;

typedef struct stage3_ctrl_reply {
    uint32_t magic;       /* STAGE3_REPLY_MAGIC */
    uint16_t ok;          /* 1 = success, 0 = error/full */
    uint16_t slot;        /* allocated slot (BIND_SURFACE) or client_id (ATTACH_CLIENT) */
    uint8_t  key_r;
    uint8_t  key_g;
    uint8_t  key_b;
    uint8_t  pad;
    uint32_t req_id;      /* matches stage3_ctrl_msg.req_id */
    uint32_t epoch;       /* host-assigned monotonic slot epoch token (Wave 5 IVSHMEM v2) */
} stage3_ctrl_reply_t;

typedef struct stage3_clip_rect {
    int16_t x0;           /* Win98 desktop screen X left (inclusive) */
    int16_t y0;           /* Win98 desktop screen Y top (inclusive) */
    int16_t x1;           /* Win98 desktop screen X right (exclusive) */
    int16_t y1;           /* Win98 desktop screen Y bottom (exclusive) */
} stage3_clip_rect_t;     /* 8 bytes */

/* 256-byte (4 x 64-byte cache line) per-slot IVSHMEM v2 record.
 * Strict single-writer ownership: ONLY Win98 (portal98.exe) writes slots; host reads only! */
typedef struct stage3_shm_slot {
    /* Cache line 0 (64 bytes): live geometry, flags, epoch & Z-order */
    volatile uint32_t seq;          /* seqlock: odd while guest writes, even when stable */
    volatile uint32_t epoch;        /* host-assigned monotonic epoch token (0 = unbound/invalid) */
    volatile int16_t  x;            /* Win98 client-area screen X */
    volatile int16_t  y;            /* Win98 client-area screen Y */
    volatile uint16_t w;            /* Win98 client-area width */
    volatile uint16_t h;            /* Win98 client-area height */
    volatile uint8_t  visible;      /* 1 = visible & unminimized */
    volatile uint8_t  focused;      /* 1 = active foreground window */
    volatile uint8_t  is_popup;     /* 1 = floating popup menu */
    volatile uint8_t  active;       /* 1 = valid live portal98 HWND owns this slot */
    volatile uint32_t pid;          /* Win98 diagnostic PID */
    volatile uint32_t flags;        /* S3SHM_* flags */
    volatile uint16_t z_order;      /* Real Win98 stacking rank (higher = closer to viewer) */
    volatile uint8_t  clip_count;   /* 0..STAGE3_MAX_CLIP_RECTS (valid iff S3SHM_CLIP_VALID) */
    volatile uint8_t  clip_overflow;/* 1 = >24 clip rects (use Mode 0 phase-key fallback) */
    volatile uint32_t pad0[8];      /* pads header to exact 64 bytes */
    /* Cache lines 1..3 (192 bytes): up to 24 visible Win98 clip-rects */
    stage3_clip_rect_t clips[STAGE3_MAX_CLIP_RECTS];
} stage3_shm_slot_t;                /* Exact 256 bytes */

/* 3,136-byte IVSHMEM v2 page (fits cleanly inside the 4 KB page at STAGE3_SHM_OFFSET) */
typedef struct stage3_shm_page {
    /* Cache line 0 (64 bytes): page header + separate workarea seqlock */
    volatile uint32_t magic;        /* STAGE3_SHM_MAGIC ('S3RT') */
    volatile uint32_t version;      /* STAGE3_SHM_VERSION (2) */
    volatile uint32_t max_slots;    /* STAGE3_MAX_SLOTS (12) */
    volatile uint32_t wa_seq;       /* separate workarea seqlock (updated only on WM_SETTINGCHANGE/DISPLAYCHANGE) */
    volatile int16_t  wa_left;      /* Win98 SPI_GETWORKAREA bounds (excludes taskbar!) */
    volatile int16_t  wa_top;
    volatile int16_t  wa_right;
    volatile int16_t  wa_bottom;
    volatile uint32_t reserved[10]; /* pads header to exact 64 bytes */
    stage3_shm_slot_t slots[STAGE3_MAX_SLOTS];
} stage3_shm_page_t;

typedef struct vmmous_rel_shm {
    volatile uint32_t magic;       /* VMMOUS_SHM_MAGIC ('VMRM') */
    volatile uint32_t version;     /* VMMOUS_SHM_VERSION (1) */
    volatile uint32_t rel_active;  /* 1 = raw unclamped relative FPS mode active, 0 = abs desktop */
    volatile uint32_t seq;         /* incremented by host on every raw (dx, dy) update */
    volatile int32_t  accum_dx;    /* monotonic wrapping cumulative raw X delta */
    volatile int32_t  accum_dy;    /* monotonic wrapping cumulative raw Y delta */
    volatile uint32_t reserved[2];
} vmmous_rel_shm_t;

typedef struct viotime_shm {
    volatile uint32_t magic;            /* VIOTIME_SHM_MAGIC ('TSC9') — written last with release barrier */
    volatile uint32_t version;          /* VIOTIME_SHM_VERSION (1) */
    volatile uint32_t flags;            /* VIOTIME_FLAG_* */
    volatile uint32_t qpc_freq;         /* Target Win98SE QPC frequency: 1193180 Hz (0x001234DC) */
    volatile uint32_t tsc_hz_lo;        /* Calibrated host TSC frequency (Hz) low 32 bits */
    volatile uint32_t tsc_hz_hi;        /* Calibrated host TSC frequency (Hz) high 32 bits */
    volatile uint32_t mult;             /* Fixed-point multiplier in [2^30, 2^31-1]: round(qpc_freq * 2^shift / tsc_hz) */
    volatile uint32_t shift;            /* Fixed-point right-shift in [32, 48] */
    /* Offset +32: Real Monitor VBlank Telemetry (written by win98-compositor on every eglSwapBuffers) */
    volatile uint32_t vblank_magic;     /* VIOTIME_VBLANK_MAGIC ('VBL9') */
    volatile uint32_t vblank_seq;       /* Monotonic counter incremented on every eglSwapBuffers() return */
    volatile uint32_t vblank_period_us; /* Real physical monitor period in microseconds (e.g. 16720 for 59.81 Hz) */
    volatile uint32_t vblank_flags;     /* bit 0: VSync active (eglSwapInterval == 1) */
} viotime_shm_t;

#pragma pack(pop)

#endif /* STAGE3_IPC_H */
