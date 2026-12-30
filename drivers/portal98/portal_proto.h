/*
 * portal_proto.h - Shared Wire & Zero-Copy SHM Protocol for Win98SE <-> Linux Portal
 *
 * Stage 1 (Fallback):
 *   TCP over VirtIO-Net (guest 10.0.2.2:9898 -> host 127.0.0.1:9898), 32x32 dirty RLE32 tiles.
 * Stage 2 (Zero-Copy Video):
 *   16 MB QEMU ivshmem-plain (PCI 1AF4:1110 BAR2) mapped directly into Win98SE Ring-3 PR_SHARED
 *   via \\.\VIOGPU9 IOCTL_VIOGPU_MAP_PORTAL_SHM (0x30). Host writes dirty scanlines directly to
 *   shared RAM and sends a 32-byte PMSG_SHM_FRAME TCP doorbell; Win98 blits straight from host RAM
 *   via SetDIBitsToDevice (0 TCP pixel bytes, full Win98 Z-order clipping, 60 FPS).
 *
 * Byte order: Little-endian (x86 / x86_64).
 */
#ifndef PORTAL_PROTO_H
#define PORTAL_PROTO_H

#include <stdint.h>

#define PORTAL_MAGIC        0x50543938u  /* '89TP' / "PT98" */
#define PORTAL_VERSION      2u
#define PORTAL_DEFAULT_PORT 9898u
#define PORTAL_TILE_SIZE    32u
#define PORTAL_MAX_W        3840u
#define PORTAL_MAX_H        2160u
#define PORTAL_MAX_MSG_LEN  (8u * 1024u * 1024u) /* up to 8 MB for clipboard images */

/* Stage-2 Zero-Copy IVSHMEM Layout (16 MB total: 4 KB root + 3 x 5 MB slots) */
#define PORTAL_SHM_MAGIC         0x50393853u  /* 'P98S' */
#define PORTAL_SHM_VERSION       2u
#define PORTAL_SHM_SLOTS         3u
#define PORTAL_SHM_TOTAL_BYTES   (16u * 1024u * 1024u)
#define PORTAL_SHM_SLOT_OFFSET   0x00001000u  /* Slot 0 header at +4 KB */
#define PORTAL_SHM_SLOT_STRIDE   0x00500000u  /* 5 MB per slot (up to ~1280x1020x32bpp) */
#define PORTAL_SHM_PIX_OFFSET    0x00001000u  /* Pixels start +4 KB into each slot */
#define PORTAL_SHM_MAX_PIX_BYTES (PORTAL_SHM_SLOT_STRIDE - PORTAL_SHM_PIX_OFFSET)

/* Capability / Session Negotiation Flags */
#define PFLAG_SHM_CAP       0x0001u      /* Client mapped IVSHMEM BAR2 and validated P98S magic */
#define PFLAG_SHM_ACTIVE    0x0001u      /* Host assigned a zero-copy SHM slot for this session */
#define PFLAG_STAGE3_CAP    0x0002u      /* Client supports Stage-3 GPU DMA-BUF chroma-key overlay */
#define PFLAG_STAGE3_ACTIVE 0x0002u      /* Host assigned Stage-3 GPU chroma-key overlay slot */
#define PFLAG_UNIFORM_WINS  0x0004u      /* Wave 4: hidden controller HWND + uniform PMSG_SUBWIN_OPEN/CLOSE lifecycle */

/* Stage-3 per-slot chroma-key color: RGB(1, 2, 3 + slot), packed 0x00RRGGBB */
#define PORTAL_STAGE3_KEY_R        0x01u
#define PORTAL_STAGE3_KEY_G        0x02u
#define PORTAL_STAGE3_KEY_B(slot)  ((uint32_t)(0x03u + ((slot) & 0x3Fu)))
#define PORTAL_STAGE3_KEY_RGB(slot) \
    ((PORTAL_STAGE3_KEY_R << 16) | (PORTAL_STAGE3_KEY_G << 8) | PORTAL_STAGE3_KEY_B(slot))

/* Message types: Guest -> Host (hdr.flags carries win_id: 0=main, 1..15=subwin/popup) */
#define PMSG_HELLO          1u   /* portal_hello_t */
#define PMSG_RESIZE         2u   /* portal_resize_t */
#define PMSG_MOUSE_MOVE     3u   /* portal_mouse_t */
#define PMSG_MOUSE_BTN      4u   /* portal_mouse_t */
#define PMSG_KEY            5u   /* portal_key_t */
#define PMSG_FRAME_ACK      6u   /* portal_ack_t */
#define PMSG_CLIP_SET       7u   /* raw ASCII/UTF-8 bytes */
#define PMSG_CLIP_GET       8u   /* empty payload */
#define PMSG_WINDOW_RECT    9u   /* portal_win_rect_t (Stage-3 guest screen rect) */
#define PMSG_WIN_STATE      10u  /* portal_win_state_t (sync Win98 max/min -> X11) */
#define PMSG_FOCUS          11u  /* portal_focus_t (sync Win98 FocusIn/FocusOut -> X11) */
#define PMSG_CLOSE_REQ      12u  /* empty payload: graceful X11 WM_DELETE_WINDOW request */
#define PMSG_CLIP_IMG_SET   13u  /* portal_clip_img_t + w*h*3 top-down BGR24 */
#define PMSG_SYNC_KEYS      14u  /* portal_sync_keys_t (#6 modifier/lock sync & release-all) */
#define PMSG_OPEN_URI       15u  /* NUL-terminated URI/path from Win98 portal_open.exe (#22/#39) */
#define PMSG_DND_DROP       16u  /* portal_dnd_drop_t + NUL-separated Win98 file paths (#25) */
#define PMSG_WIN98_CURSOR_BITMAP 17u /* portal_cursor_t + w*h*4 premul BGRA of native Win98 HCURSOR (0..11) */
#define PMSG_WORKAREA       18u  /* portal_workarea_t (real Win98 SPI_GETWORKAREA -> _NET_WORKAREA) */
#define PMSG_CLIP_UTF8_SET  19u  /* raw UTF-8 bytes from Win98 CF_UNICODETEXT */
#define PMSG_TERM_CMD       20u  /* portal_term_cmd_t: Win32 terminal menu bar action -> portal-term */

/* Message types: Host -> Guest (hdr.flags carries win_id: 0=main, 1..15=subwin/popup) */
#define PMSG_FRAME_BEGIN    101u /* portal_frame_begin_t (Stage-1 TCP RLE) */
#define PMSG_TILE           102u /* portal_tile_hdr_t + pixel/rle payload (Stage-1 TCP RLE) */
#define PMSG_FRAME_END      103u /* portal_frame_end_t (Stage-1 TCP RLE) */
#define PMSG_TITLE          104u /* UTF-8/ASCII title string */
#define PMSG_CLIP_DATA      105u /* CP1252 CRLF text bytes for Win98 CF_TEXT */
#define PMSG_WELCOME        106u /* portal_welcome_t (Stage-2/Stage-3 negotiation response) */
#define PMSG_SHM_FRAME      107u /* portal_shm_frame_t (Stage-2 32-byte zero-copy doorbell!) */
#define PMSG_APP_EXIT       108u /* empty payload: Linux app exited cleanly -> close window */
#define PMSG_ICON           109u /* portal_icon_t + size*size*4 BGRA pixels (16x16 or 32x32) */
#define PMSG_ATTENTION      110u /* portal_attention_t (UrgencyHint / DEMANDS_ATTENTION) */
#define PMSG_CURSOR_SHAPE   111u /* portal_cursor_t [+ optional w*h*4 BGRA custom cursor] */
#define PMSG_FULLSCREEN     112u /* portal_fullscreen_t (_NET_WM_STATE_FULLSCREEN) */
#define PMSG_CSD_MODE       113u /* portal_csd_t (_MOTIF_WM_HINTS borderless CSD window) */
#define PMSG_WM_ACTION      114u /* portal_wm_action_t (minimize/maximize/restore/move/resize) */
#define PMSG_CLIP_IMG_DATA  115u /* portal_clip_img_t + w*h*3 top-down BGR24 for CF_DIB */
#define PMSG_SUBWIN_OPEN    116u /* portal_subwin_open_t (#48 multi-window / #5 overflow popup) */
#define PMSG_SUBWIN_CLOSE   117u /* portal_subwin_close_t */
#define PMSG_SUBWIN_GEOM    118u /* portal_subwin_geom_t (popup/dialog self-move/resize) */
#define PMSG_SLOT_UPDATE    119u /* portal_slot_update_t (bind/rebind main or subwin Stage-3 slot) */
#define PMSG_RAISE          120u /* empty payload: restore & SetForegroundWindow (#39) */
#define PMSG_DND_START      121u /* portal_dnd_start_t + NUL-separated Win98 file paths (#25) */
#define PMSG_SIZE_HINTS     122u /* portal_size_hints_t (WM_NORMAL_HINTS min/max/inc/base) */
#define PMSG_INPUT_SHAPE    123u /* portal_input_shape_t + count * portal_shape_rect_t (XShape ShapeInput) */
#define PMSG_CLIP_UTF8_DATA 124u /* raw UTF-8 CRLF bytes -> Win98 CF_UNICODETEXT + CF_TEXT */
#define PMSG_SLOT_READY     125u /* portal_slot_ready_t: first Stage-3 GPU/SHM frame committed -> safe to show HWND */
#define PMSG_TERM_STATE     126u /* portal_term_state_t: sync active VTE terminal settings -> Win32 menu checkmarks */
#define PMSG_TERM_SCROLL    127u /* portal_term_scroll_t: sync VTE GtkAdjustment -> Win32 WS_VSCROLL */
#define PMSG_TERM_CTXMENU   128u /* portal_term_ctxmenu_t: VTE right-click -> native Win32 TrackPopupMenu */

/* Tile encodings (Stage-1 fallback) */
#define PTILE_RAW32         0u   /* raw w*h 32-bit BGRX pixels */
#define PTILE_RLE32         1u   /* 32-bit dword RLE: high bit 1 = run len (lo 31b) + 1 dword;
                                    high bit 0 = literal count (lo 31b) + N dwords */

/* Mouse buttons (X11 numbering) */
#define PBTN_LEFT           1u
#define PBTN_MIDDLE         2u
#define PBTN_RIGHT          3u
#define PBTN_WHEEL_UP       4u
#define PBTN_WHEEL_DOWN     5u
#define PBTN_WHEEL_LEFT     6u
#define PBTN_WHEEL_RIGHT    7u
#define PBTN_X1             8u   /* Mouse Back / Side button (#51) */
#define PBTN_X2             9u   /* Mouse Forward / Extra button (#51) */

/* Sub-window flags (PMSG_SUBWIN_OPEN) */
#define PSUBWIN_TRANSIENT       0x01u /* Owned dialog window (parent_win_id) */
#define PSUBWIN_POPUP           0x02u /* Borderless non-activating WS_POPUP menu/tooltip (#5) */
#define PSUBWIN_CSD             0x04u /* Borderless client-side decorated window */
#define PSUBWIN_FULLSCREEN      0x08u /* Open directly in true borderless fullscreen */
#define PSUBWIN_NO_RESIZE       0x10u /* Fixed-size window (min == max in WM_NORMAL_HINTS) */
#define PSUBWIN_CLICKTHROUGH    0x20u /* Empty XShape ShapeInput (WS_EX_TRANSPARENT overlay) */
#define PSUBWIN_SELF_MOVERESIZE 0x40u /* Client handles _NET_WM_MOVERESIZE (don't steal 5px CSD edges) */
#define PSUBWIN_MAXIMIZED       0x80u /* Open maximized (_NET_WM_STATE_MAXIMIZED_HORZ|VERT) */
#define PSUBWIN_WAIT_READY      0x0100u /* Staged Open: keep HWND hidden until PMSG_SLOT_READY (or 250 ms fallback) */

/* Size hints validity flags (PMSG_SIZE_HINTS) */
#define PSH_MIN_SIZE            0x01u
#define PSH_MAX_SIZE            0x02u
#define PSH_RESIZE_INC          0x04u
#define PSH_BASE_SIZE           0x08u

/* Modifier & Lock masks (PMSG_SYNC_KEYS, #6) */
#define PMOD_LSHIFT         0x0001u
#define PMOD_RSHIFT         0x0002u
#define PMOD_LCTRL          0x0004u
#define PMOD_RCTRL          0x0008u
#define PMOD_LALT           0x0010u
#define PMOD_RALT           0x0020u
#define PLOCK_CAPS          0x0001u
#define PLOCK_NUM           0x0002u
#define PLOCK_SCROLL        0x0004u

/* Key flags */
#define PKEY_DOWN           0x01u
#define PKEY_EXTENDED       0x02u
#define PKEY_PAUSE          0x04u /* E1 1D 45 Pause/Break distinction from NumLock */

/* Icon flags */
#define PICON_SMALL         0x0000u  /* 16x16 ICON_SMALL (titlebar + taskbar) */
#define PICON_BIG           0x0001u  /* 32x32 ICON_BIG (Alt-Tab) */

/* Dynamic Linux cursor shapes (PMSG_CURSOR_SHAPE) */
#define PCURSOR_ARROW       0u
#define PCURSOR_IBEAM       1u
#define PCURSOR_HAND        2u
#define PCURSOR_WAIT        3u
#define PCURSOR_APPSTARTING 4u
#define PCURSOR_CROSS       5u
#define PCURSOR_NO          6u
#define PCURSOR_SIZEWE      7u
#define PCURSOR_SIZENS      8u
#define PCURSOR_SIZENWSE    9u
#define PCURSOR_SIZENESW    10u
#define PCURSOR_SIZEALL     11u
#define PCURSOR_NONE        12u  /* hidden/blank cursor (e.g. fullscreen video) */
#define PCURSOR_CUSTOM      13u  /* custom <=32x32 BGRA pixels follow header */

/* CSD / EWMH Window Manager Actions (PMSG_WM_ACTION) */
#define PWMA_MINIMIZE           1u
#define PWMA_MAXIMIZE           2u
#define PWMA_RESTORE            3u
#define PWMA_BEGIN_MOVE         4u
#define PWMA_RESIZE_TOPLEFT     10u
#define PWMA_RESIZE_TOP         11u
#define PWMA_RESIZE_TOPRIGHT    12u
#define PWMA_RESIZE_RIGHT       13u
#define PWMA_RESIZE_BOTTOMRIGHT 14u
#define PWMA_RESIZE_BOTTOM      15u
#define PWMA_RESIZE_BOTTOMLEFT  16u
#define PWMA_RESIZE_LEFT        17u

/* Guest -> Host Window State Flags (PMSG_WIN_STATE) */
#define PWS_MAXIMIZED           0x01u
#define PWS_MINIMIZED           0x02u
#define PWS_FULLSCREEN          0x04u

/* Native Win32 Terminal Menu Bar Actions (PMSG_TERM_CMD) */
#define PTERM_COPY              1u
#define PTERM_PASTE             2u
#define PTERM_CLEAR             3u
#define PTERM_ZOOM_IN           4u
#define PTERM_ZOOM_OUT          5u
#define PTERM_ZOOM_RESET        6u
#define PTERM_SET_SCHEME        7u   /* a = scheme index (0..6) */
#define PTERM_SET_FONT_NAME     8u   /* text = font family name */
#define PTERM_SET_FONT_SIZE     9u   /* a = font size in pt (7..32) */
#define PTERM_SET_CUSTOM_FG     10u  /* color = 0x00RRGGBB */
#define PTERM_SET_CUSTOM_BG     11u  /* color = 0x00RRGGBB */
#define PTERM_SET_CURSOR        12u  /* a = shape (0=block,1=ibeam,2=underline), b = blink (0/1) */
#define PTERM_SET_SCROLLBAR     13u  /* a = visible (0/1) */
#define PTERM_SET_SCROLL        14u  /* color = (uint32_t)(int32_t)target_row */

#pragma pack(push, 1)

typedef struct portal_hdr {
    uint32_t magic;
    uint16_t type;
    uint16_t flags;
    uint32_t len;       /* payload bytes following this 12-byte header */
} portal_hdr_t;

typedef struct portal_hello {
    uint16_t version;
    uint16_t width;
    uint16_t height;
    uint16_t flags;     /* PFLAG_SHM_CAP if guest mapped IVSHMEM BAR2 */
    char     app[64];   /* e.g. "browser", "term", or custom command */
    char     url[192];  /* optional initial URL/arg */
} portal_hello_t;

typedef struct portal_welcome {
    uint16_t version;
    uint16_t flags;     /* PFLAG_SHM_ACTIVE if Stage-2 zero-copy SHM active */
    uint32_t shm_slot;  /* Assigned slot index (0..PORTAL_SHM_SLOTS-1) */
    uint32_t shm_offset;/* Byte offset of portal_shm_slot_t from BAR2 base */
    uint32_t pix_offset;/* Byte offset of top-down 32-bit BGRX pixels from BAR2 base */
} portal_welcome_t;

typedef struct portal_shm_frame {
    uint32_t seq;
    uint16_t fb_w;
    uint16_t fb_h;
    uint16_t dirty_x;
    uint16_t dirty_y;
    uint16_t dirty_w;
    uint16_t dirty_h;
    uint32_t reserved;
} portal_shm_frame_t;

typedef struct portal_shm_root {
    uint32_t magic;            /* PORTAL_SHM_MAGIC ('P98S') */
    uint32_t version;          /* PORTAL_SHM_VERSION (2) */
    uint32_t num_slots;        /* PORTAL_SHM_SLOTS (3) */
    uint32_t slot_offset;      /* PORTAL_SHM_SLOT_OFFSET */
    uint32_t slot_stride;      /* PORTAL_SHM_SLOT_STRIDE */
    uint32_t pixel_offset;     /* PORTAL_SHM_PIX_OFFSET */
    uint32_t max_pixel_bytes;  /* PORTAL_SHM_MAX_PIX_BYTES */
    uint32_t host_pid;         /* Diagnostic host portal-hostd PID */
} portal_shm_root_t;

typedef struct portal_shm_slot {
    volatile uint32_t active;     /* 1 while attached to an active portal session */
    volatile uint32_t frame_seq;  /* Monotonic published frame sequence number */
    volatile uint32_t width;      /* Active framebuffer width in pixels */
    volatile uint32_t height;     /* Active framebuffer height in pixels */
    volatile uint32_t stride;     /* Bytes per row (width * 4, top-down BGRX8888) */
    volatile uint32_t dirty_x;
    volatile uint32_t dirty_y;
    volatile uint32_t dirty_w;
    volatile uint32_t dirty_h;
    volatile uint32_t pixel_fmt;  /* 0 = top-down BGRX8888 */
    volatile uint32_t reserved[6];
} portal_shm_slot_t;

typedef struct portal_resize {
    uint16_t width;
    uint16_t height;
    uint32_t serial;   /* monotonic guest configure serial */
} portal_resize_t;

typedef struct portal_win_rect {
    int16_t  x;        /* Client-area top-left X in Win98 desktop screen coords */
    int16_t  y;        /* Client-area top-left Y in Win98 desktop screen coords */
    uint16_t w;        /* Client-area width in Win98 desktop pixels */
    uint16_t h;        /* Client-area height in Win98 desktop pixels */
    uint8_t  visible;  /* 1 = visible & unminimized, 0 = hidden/minimized */
    uint8_t  pad0;
    uint16_t serial;   /* low 16 bits of monotonic configure serial */
} portal_win_rect_t;

typedef struct portal_mouse {
    int16_t  x;
    int16_t  y;
    uint8_t  button;    /* PBTN_* for PMSG_MOUSE_BTN, 0 for MOVE */
    uint8_t  down;      /* 1=press, 0=release */
    uint16_t pad;
} portal_mouse_t;

typedef struct portal_key {
    uint16_t vk;        /* Win32 VK_* code */
    uint16_t scancode;  /* Hardware scancode */
    uint32_t flags;     /* PKEY_DOWN | PKEY_EXTENDED */
} portal_key_t;

typedef struct portal_ack {
    uint32_t seq;
} portal_ack_t;

typedef struct portal_frame_begin {
    uint32_t seq;
    uint16_t fb_w;
    uint16_t fb_h;
    uint16_t dirty_x;
    uint16_t dirty_y;
    uint16_t dirty_w;
    uint16_t dirty_h;
    uint16_t num_tiles;
    uint16_t pad;
} portal_frame_begin_t;

typedef struct portal_tile_hdr {
    uint16_t x;
    uint16_t y;
    uint16_t w;
    uint16_t h;
    uint8_t  encoding;  /* PTILE_RAW32 or PTILE_RLE32 */
    uint8_t  pad[3];
} portal_tile_hdr_t;

typedef struct portal_frame_end {
    uint32_t seq;
} portal_frame_end_t;

typedef struct portal_icon {
    uint16_t size;      /* 16 or 32 */
    uint16_t flags;     /* PICON_SMALL or PICON_BIG */
    /* followed by size * size * 4 bytes of top-down 32-bit BGRA */
} portal_icon_t;

typedef struct portal_attention {
    uint8_t  urgent;    /* 1 = flash taskbar/titlebar, 0 = stop flashing */
    uint8_t  pad[3];
} portal_attention_t;

typedef struct portal_cursor {
    uint8_t  shape;     /* PCURSOR_* */
    uint8_t  w;         /* custom width (1..32) when shape == PCURSOR_CUSTOM */
    uint8_t  h;         /* custom height (1..32) when shape == PCURSOR_CUSTOM */
    uint8_t  hot_x;     /* custom hotspot X */
    uint8_t  hot_y;     /* custom hotspot Y */
    uint8_t  pad[3];
    /* if shape == PCURSOR_CUSTOM: followed by w * h * 4 bytes of top-down BGRA */
} portal_cursor_t;

typedef struct portal_fullscreen {
    uint8_t  fullscreen; /* 1 = true borderless fullscreen, 0 = restore window */
    uint8_t  pad[3];
} portal_fullscreen_t;

typedef struct portal_csd {
    uint8_t  csd;             /* 1 = client-side decorations (strip Win98 frame), 0 = normal */
    uint8_t  self_moveresize; /* 1 = client supports _NET_WM_MOVERESIZE (no 5px edge steal) */
    uint8_t  pad[2];
    uint16_t min_w;           /* optional WM_NORMAL_HINTS min width (0 = default) */
    uint16_t min_h;           /* optional WM_NORMAL_HINTS min height (0 = default) */
} portal_csd_t;

typedef struct portal_wm_action {
    uint8_t  action;     /* PWMA_* */
    uint8_t  pad[3];
} portal_wm_action_t;

typedef struct portal_win_state {
    uint8_t  flags;      /* PWS_MAXIMIZED | PWS_MINIMIZED */
    uint8_t  pad[3];
} portal_win_state_t;

typedef struct portal_focus {
    uint8_t  focused;    /* 1 = Win98 window focused, 0 = unfocused */
    uint8_t  pad[3];
} portal_focus_t;

typedef struct portal_clip_img {
    uint16_t width;      /* 1..2048 */
    uint16_t height;     /* 1..2048 */
    uint32_t reserved;   /* 0 = tightly packed top-down 24-bit BGR */
} portal_clip_img_t;

typedef struct portal_sync_keys {
    uint16_t mods;       /* PMOD_* live modifier state */
    uint16_t locks;      /* PLOCK_* live Caps/Num/Scroll state (0xFFFF = don't touch locks) */
    uint8_t  release_all;/* 1 = WM_KILLFOCUS: release every pressed X11 key */
    uint8_t  pad[3];
} portal_sync_keys_t;

typedef struct portal_subwin_open {
    uint16_t win_id;        /* 1..15 */
    uint16_t parent_win_id; /* 0 = main window */
    uint16_t slot;          /* Stage-3 slot index (0..STAGE3_MAX_SLOTS-1) */
    uint16_t flags;         /* PSUBWIN_* */
    int16_t  x;             /* Win98 desktop screen X (client top-left) */
    int16_t  y;             /* Win98 desktop screen Y (client top-left) */
    uint16_t w;             /* Client width */
    uint16_t h;             /* Client height */
    uint32_t key_rgb;       /* 0x00RRGGBB chroma-key color */
    uint16_t min_w;
    uint16_t min_h;
    uint32_t epoch;         /* host-assigned monotonic slot epoch token (IVSHMEM v2) */
    char     title[128];
} portal_subwin_open_t;

typedef struct portal_subwin_close {
    uint16_t win_id;
    uint16_t pad;
} portal_subwin_close_t;

typedef struct portal_subwin_geom {
    uint16_t win_id;
    uint16_t pad;
    int16_t  x;
    int16_t  y;
    uint16_t w;
    uint16_t h;
    uint32_t serial;    /* monotonic host configure serial */
} portal_subwin_geom_t;

typedef struct portal_workarea {
    int16_t  left;
    int16_t  top;
    int16_t  right;
    int16_t  bottom;
    uint16_t screen_w;
    uint16_t screen_h;
} portal_workarea_t;

typedef struct portal_size_hints {
    uint16_t min_w;
    uint16_t min_h;
    uint16_t max_w;
    uint16_t max_h;
    uint16_t inc_w;
    uint16_t inc_h;
    uint16_t base_w;
    uint16_t base_h;
    uint32_t flags;     /* PSH_* */
} portal_size_hints_t;

typedef struct portal_shape_rect {
    int16_t  x;
    int16_t  y;
    uint16_t w;
    uint16_t h;
} portal_shape_rect_t;

typedef struct portal_input_shape {
    uint8_t  clickthrough; /* 1 = empty input shape (WS_EX_TRANSPARENT) */
    uint8_t  has_rects;    /* 1 = custom rect list follows; 0 = full window rect */
    uint16_t count;        /* number of portal_shape_rect_t following (0..64) */
} portal_input_shape_t;

typedef struct portal_slot_update {
    uint16_t win_id;
    uint16_t slot;
    uint32_t key_rgb;
    uint32_t epoch;         /* host-assigned monotonic slot epoch token (IVSHMEM v2) */
} portal_slot_update_t;

typedef struct portal_slot_ready {
    uint16_t win_id;
    uint16_t slot;
    uint32_t epoch;
} portal_slot_ready_t;

typedef struct portal_dnd_drop {
    int16_t  x;         /* Client drop X in portal window */
    int16_t  y;         /* Client drop Y in portal window */
    uint16_t count;     /* Number of NUL-terminated Win98 paths following header */
    uint16_t pad;
} portal_dnd_drop_t;

typedef struct portal_dnd_start {
    uint16_t count;     /* Number of NUL-terminated Win98 paths following header */
    uint16_t pad;
} portal_dnd_start_t;

typedef struct portal_term_cmd {
    uint8_t  op;        /* PTERM_* */
    uint8_t  a;         /* scheme / size / shape / visible */
    uint8_t  b;         /* blink (0/1) */
    uint8_t  pad;
    uint32_t color;     /* 0x00RRGGBB for custom fg/bg */
    char     text[64];  /* font family name */
} portal_term_cmd_t;    /* 72 bytes */

typedef struct portal_term_state {
    uint8_t  scheme;
    uint8_t  font_size;
    uint8_t  cursor_shape;      /* 0=block, 1=ibeam, 2=underline */
    uint8_t  cursor_blink;      /* 0/1 */
    uint8_t  show_scrollbar;    /* 0/1 */
    uint8_t  use_custom_colors; /* 0/1 */
    uint16_t pad;
    uint32_t custom_fg;         /* 0x00RRGGBB */
    uint32_t custom_bg;         /* 0x00RRGGBB */
    char     font_name[48];
} portal_term_state_t;          /* 64 bytes */

typedef struct portal_term_scroll {
    int32_t  min_row;           /* GtkAdjustment lower (first row in scrollback) */
    int32_t  max_row;           /* GtkAdjustment upper - 1 (Win32 SCROLLINFO nMax) */
    int32_t  page_rows;         /* GtkAdjustment page_size (visible rows) */
    int32_t  cur_row;           /* GtkAdjustment value (top visible row) */
} portal_term_scroll_t;         /* 16 bytes */

typedef struct portal_term_ctxmenu {
    uint8_t  has_selection;     /* 1 = enable Copy, 0 = gray out Copy */
    uint8_t  has_xy;            /* 1 = use client-relative (x, y) below instead of GetCursorPos */
    int16_t  x;                 /* Client-area X in VTE where right-click occurred */
    int16_t  y;                 /* Client-area Y in VTE where right-click occurred */
    uint16_t pad;
} portal_term_ctxmenu_t;        /* 8 bytes */

#pragma pack(pop)

#endif /* PORTAL_PROTO_H */
