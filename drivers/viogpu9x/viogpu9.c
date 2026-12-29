/*
 * viogpu9.c - Native Windows 98 SE VirtIO-GPU 2D & VirGL 3D Ring-0 VxD Driver
 *
 * Implements:
 *   - Direct PCI Type 1 discovery for PCI\VEN_1AF4&DEV_1050 (virtio-gpu / virtio-vga)
 *   - Full VirtIO 1.0+ Modern PCI MMIO transport (COMMON_CFG, NOTIFY_CFG, ISR, DEVICE_CFG)
 *   - controlq (VQ 0) & cursorq (VQ 1) split virtqueues
 *   - 2D scanout pipeline using Win98 PR_SHARED zero-copy linear framebuffer + SG backing
 *   - Hardware 64x64 BGRA cursor via cursorq
 *   - Full VirGL 3D Ring-3 <-> Ring-0 DeviceIoControl bridge (\\.\VIOGPU9.VXD)
 *   - 16-bit Protected-Mode API (PM_API_Proc) for viogpu9.drv DIBENG display driver
 *
 * Zero WDMSTUB or CRT dependencies; uses strictly stock Win98SE VMM services.
 */

#include "virtio_modern.h"
#include "virtio_gpu.h"
#include "viogpu_ioctl.h"
#include "viogpu_ddhal.h"
#include "vmm9x.h"

VIO_STATIC_ASSERT(sizeof(viogpu_ddhal_shm_t) <= 4096u, ddhal_shm_page);

/* ============================================================================
 * Fixed DMA Buffers (Non-contiguous _PageAllocate PAGEFIXED + cached phys PAs)
 * Zero PAGECONTIG requirement -> 100% immune to Win98SE RAM fragmentation!
 * ============================================================================ */
#define CMD_BUF_PAGES       36u      /* 144 KB: SG attach up to 4K (3840x2160x32) & SUBMIT_3D */
#define DMA_CMD_MAX         (CMD_BUF_PAGES * 4096u)
#define RESP_BUF_PAGES      2u       /* 8 KB: display info & VirGL capsets */
#define DMA_RESP_MAX        (RESP_BUF_PAGES * 4096u)
#define CUR_FB_PAGES        4u       /* 16 KB: 64x64x4 BGRA hardware cursor */
#define ASYNC2D_CMD_OFF     0x0C00u  /* 128 B: batched 2D TRANSFER + FLUSH cmds in curq page */
#define ASYNC2D_RESP_OFF    0x0C80u  /* 128 B: batched 2D TRANSFER + FLUSH responses */
#define CUR_CMD_OFF         0x0E00u  /* 56-byte cursor cmd inside curq's 4 KB page */

/* Dedicated 4 KB aux DMA page offsets for multi-buffered async SUBMIT_3D & PRESENT_3D */
#define S3D_MAX_SLOTS       4u
#define S3D_MAX_GPU_FENCES  2u       /* MaxFrameLatency = 2: full CPU/QEMU overlap + <= 2 frames GPU depth */
#define S3D_BUF_PAGES_BIG   64u      /* 256 KB per async SUBMIT_3D slot (preferred) */
#define S3D_RESP_OFF(slot)  ((u32)(slot) * 0x40u) /* 64 B each: 0x00, 0x40, 0x80, 0xC0 */
#define S3D_PRES_CMD_OFF    0x0100u  /* 64 B: PRESENT_3D RESOURCE_FLUSH command */
#define S3D_PRES_RESP_OFF   0x0140u  /* 64 B: PRESENT_3D RESOURCE_FLUSH response */

#define CTRLQ_MAX_SIZE      64u
#define CURQ_MAX_SIZE       16u

#define MAX_TRACKED_RES     4096u    /* Dynamically allocated via _PageAllocate (RES_TBL_PAGES) */
#define MAX_TRACKED_CTX     64u      /* Tracked VirGL 3D contexts for crash/closehandle reaping */
#define MAX_TRACKED_PROCS   64u      /* Per-process VWIN32 open handle refcounts */
#define RES_ID_CURSOR       1u
#define RES_ID_FIRST_DYN    2u
#define FLUSH_COALESCE_MS   8u       /* Coalesce 2D GDI bursts to max 125 Hz (8 ms window) */
#define S3D_FLUSH_MIN_MS    8u       /* Throttle host 3D RESOURCE_FLUSH -> UpdateDMABUF to max 125 Hz (all frames still render!) */

/* ============================================================================
 * Minimal Ring-0 Utility & Port 0xE9 QEMU Debug Logging
 * ============================================================================ */
static void k_memset(void *dst, u8 val, u32 len);
#pragma aux k_memset = \
    "cld" \
    "movzx eax, al" \
    "imul eax, eax, 01010101h" \
    "mov edx, ecx" \
    "shr ecx, 2" \
    "rep stosd" \
    "mov ecx, edx" \
    "and ecx, 3" \
    "rep stosb" \
    parm [edi] [al] [ecx] modify exact [eax ecx edx edi];

static void k_memcpy(void *dst, const void *src, u32 len);
#pragma aux k_memcpy = \
    "cld" \
    "mov eax, ecx" \
    "shr ecx, 2" \
    "rep movsd" \
    "mov ecx, eax" \
    "and ecx, 3" \
    "rep movsb" \
    parm [edi] [esi] [ecx] modify exact [eax ecx esi edi];

static u32 k_strnlen(const char *s, u32 maxl) {
    u32 n = 0;
    while (n < maxl && s[n] != '\0') n++;
    return n;
}

static void dbg_char(char c) {
    io_outb(0x00E9u, (u8)c);
}

static void dbg_str(const char *s) {
    while (*s) dbg_char(*s++);
}

static void dbg_hex(u32 v) {
    static const char hex[] = "0123456789ABCDEF";
    int i;
    dbg_str("0x");
    for (i = 28; i >= 0; i -= 4) {
        dbg_char(hex[(v >> i) & 0xFu]);
    }
}

static void dbg_dec(u32 v) {
    char buf[12];
    int i = 0;
    if (v == 0) { dbg_char('0'); return; }
    while (v > 0 && i < 11) {
        buf[i++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (i > 0) dbg_char(buf[--i]);
}

/* Inline EFLAGS read & save+CLI / restore for short atomic updates on Win98SE Ring-0 */
static u32 cpu_get_eflags(void);
#pragma aux cpu_get_eflags = \
    "pushfd" \
    "pop eax" \
    value [eax] modify exact [eax];

static u32 irq_save_disable(void);
#pragma aux irq_save_disable = \
    "pushfd" \
    "pop eax" \
    "cli" \
    value [eax] modify exact [eax];

static void irq_restore(u32 eflags);
#pragma aux irq_restore = \
    "push eax" \
    "popfd" \
    parm [eax] modify exact [];

/* High-resolution monotonic clock: (RDTSC >> 10), 0 VMEXITs, 0 CRT helpers.
 * At 3.5 GHz: ~3,418 ticks/ms (~0.29 us resolution), 32-bit wrap ~20.9 min. */
static u32 cpu_rdtsc_shr10(void);
#pragma aux cpu_rdtsc_shr10 = \
    "db 0Fh, 31h" \
    "shrd eax, edx, 10" \
    value [eax] modify exact [eax edx];

/* ============================================================================
 * PCI Type 1 Configuration Space Access (0xCF8 / 0xCFC)
 * ============================================================================ */
static u32 pci_cfg_addr(u8 bus, u8 dev, u8 func, u8 reg) {
    return 0x80000000UL
         | ((u32)bus << 16)
         | ((u32)(dev & 0x1Fu) << 11)
         | ((u32)(func & 0x07u) << 8)
         | ((u32)reg & 0xFCu);
}

static u32 pci_read32(u8 bus, u8 dev, u8 func, u8 reg) {
    u32 ef, val;
    ef = irq_save_disable();
    io_outl(0x0CF8u, pci_cfg_addr(bus, dev, func, reg));
    val = io_inl(0x0CFCu);
    irq_restore(ef);
    return val;
}

static u16 pci_read16(u8 bus, u8 dev, u8 func, u8 reg) {
    u32 v = pci_read32(bus, dev, func, reg & 0xFCu);
    return (u16)((v >> ((reg & 2u) * 8u)) & 0xFFFFu);
}

static u8 pci_read8(u8 bus, u8 dev, u8 func, u8 reg) {
    u32 v = pci_read32(bus, dev, func, reg & 0xFCu);
    return (u8)((v >> ((reg & 3u) * 8u)) & 0xFFu);
}

static void pci_write32(u8 bus, u8 dev, u8 func, u8 reg, u32 val) {
    u32 ef = irq_save_disable();
    io_outl(0x0CF8u, pci_cfg_addr(bus, dev, func, reg & 0xFCu));
    io_outl(0x0CFCu, val);
    irq_restore(ef);
}

static void pci_write16(u8 bus, u8 dev, u8 func, u8 reg, u16 val) {
    u32 ef = irq_save_disable();
    io_outl(0x0CF8u, pci_cfg_addr(bus, dev, func, reg & 0xFCu));
    io_outw((u16)(0x0CFCu + (reg & 2u)), val);
    irq_restore(ef);
}

/* ============================================================================
 * Virtqueue & Device State
 * ============================================================================ */
typedef struct vio_vq {
    u16 index;
    u16 size;
    u16 last_used_idx;
    u16 avail_idx;
    u32 desc_phys;
    u32 avail_phys;
    u32 used_phys;
    vring_desc_t *desc;
    volatile u16 *avail_flags;
    volatile u16 *avail_idx_ptr;
    volatile u16 *avail_ring;
    volatile u16 *used_flags;
    volatile u16 *used_idx_ptr;
    volatile vring_used_elem_t *used_ring;
    volatile u16 *notify_addr;
} vio_vq_t;

typedef struct tracked_res {
    u32 res_id;
    u32 lin_addr;
    u32 size_bytes;
    u32 owner_tag;
    u32 owner_hdev;
    u8  in_use;
    u8  is_3d;
    u8  has_backing;
    u8  pad;
} tracked_res_t;

#define RES_TBL_PAGES (((MAX_TRACKED_RES * (u32)sizeof(tracked_res_t)) + 4095u) >> 12)

typedef struct tracked_ctx {
    u32 ctx_id;
    u32 owner_tag;
    u32 owner_hdev;
    u8  in_use;
    u8  pad[3];
} tracked_ctx_t;

typedef struct tracked_proc {
    u32 owner_tag;
    u32 open_cnt;
} tracked_proc_t;

VIO_STATIC_ASSERT(MAX_TRACKED_CTX * sizeof(tracked_ctx_t) +
                  MAX_TRACKED_PROCS * sizeof(tracked_proc_t) <= 4096u, ctx_proc_page_fit);

typedef struct viogpu_dev {
    u8  initialized;
    u8  dynamic_loaded;
    u8  display_driver_active;
    u8  pci_bus;
    u8  pci_dev;
    u8  pci_func;
    u8  irq_line;
    u8  pad0;
    u16 open_count;
    u16 pad1;

    u32 flags;
    u32 feat_lo;
    u32 feat_hi;

    /* Mapped PCI BARs */
    u32 bar_phys[6];
    u32 bar_lin[6];
    u32 bar_map_size[6];

    /* VirtIO 1.0 MMIO pointers */
    volatile virtio_pci_common_cfg_t *common_cfg;
    volatile u8  *notify_base;
    u32           notify_mult;
    volatile u8  *isr_cfg;
    volatile virtio_gpu_config_t *gpu_cfg;

    /* Fixed DMA allocations (fragmentation-proof) */
    u32 ctrlq_lin;
    u32 ctrlq_phys;
    u32 curq_lin;
    u32 curq_phys;
    u8 *cmd_buf;
    u32 cmd_pages_phys[CMD_BUF_PAGES];
    u8 *resp_buf;
    u32 resp_pages_phys[RESP_BUF_PAGES];
    u32 *cur_fb;

    /* Multi-buffered Async SUBMIT_3D & Pipelined PRESENT_3D (overlaps Win98 CPU + VirGL!) */
    u8  *s3d_buf[S3D_MAX_SLOTS];
    u32  s3d_pages_phys[S3D_MAX_SLOTS][S3D_BUF_PAGES_BIG];
    u32  s3d_aux_lin;
    u32  s3d_aux_phys;
    u32  s3d_buf_bytes;
    u16  s3d_desc_base[S3D_MAX_SLOTS];
    u16  s3d_desc_cap[S3D_MAX_SLOTS];
    u16  s3d_pres_desc_base;
    u16  s3d_frame_desc_base;   /* Unfenced desc head ID of Frame N-1 (pres or sub) */
    volatile u8  s3d_enabled;
    u8           s3d_num_slots;
    u8           s3d_buf_pages;
    volatile u8  s3d_sub_busy[S3D_MAX_SLOTS];
    volatile u8  s3d_sub_fenced[S3D_MAX_SLOTS]; /* 1 while slot holds an active GPU fence */
    u8           s3d_fq[S3D_MAX_SLOTS];         /* FIFO of in-flight GPU-fenced slot indices */
    volatile u8  s3d_fq_len;                    /* Active GPU-fenced slots in s3d_fq[] */
    volatile u8  s3d_pres_busy;
    volatile u8  s3d_frame_busy;
    volatile u8  s3d_pend_flush;
    volatile u8  s3d_inflight;
    u8           s3d_sub_next;
    u8           s3d_tsc_avail;       /* 1 if CPUID reports RDTSC */
    u8           s3d_tsc_cal_started; /* 1 if fallback online TSC calibration seeded */
    u8           pad_s3d[2];
    u32  s3d_last_flush_ms;
    u32  s3d_last_present_ms;
    u32  s3d_last_flush_tsc10;
    u32  s3d_last_fence_ms;
    u32  s3d_last_fence_tsc10;
    u32  s3d_flush_tsc10_min;         /* (TSC >> 10) ticks per S3D_FLUSH_MIN_MS (0 = ms fallback) */
    u32  s3d_tsc_cal_ms;
    u32  s3d_tsc_cal_tsc10;
    u32  s3d_last_flush_res;
    u32  s3d_pend_res, s3d_pend_x, s3d_pend_y, s3d_pend_w, s3d_pend_h;
    u32  s3d_async_submits;
    u32  s3d_async_presents;
    u32  s3d_zero_wait_hits;
    u32  s3d_gpu_fences;
    u32  s3d_fence_waits;

    /* Virtqueues */
    vio_vq_t ctrlq;
    vio_vq_t curq;

    /* Display & Scanout 0 state */
    u32 num_scanouts;
    u32 num_capsets;
    u32 display_w;
    u32 display_h;

    u32 cur_w;
    u32 cur_h;
    u32 cur_bpp;
    u32 cur_stride;
    u32 fb_lin;
    u32 fb_size;
    u32 scan_lin;       /* 32-bpp B8G8R8X8 VirtIO scanout backing (== fb_lin when cur_bpp == 32) */
    u32 scan_stride;    /* Always cur_w * 4 */
    u32 scan_size;      /* Always scan_stride * cur_h */
    u32 fb_res_id;
    u32 active_scanout_res; /* Currently bound scanout 0 resource (fb_res_id or 3D RT res_id) */
    u32 active_scanout_x;
    u32 active_scanout_y;
    u32 active_scanout_w;
    u32 active_scanout_h;
    u32 *lut565;        /* Lazy 64 KB RGB565 -> BGRX8888 LUT for blazing fast 16-bpp flush */
    u32 *pal8;          /* Lazy 4 KB 8-bpp palette -> BGRX8888 LUT */

    /* Hardware cursor state */
    u8  cursor_created;
    u8  cursor_visible;
    volatile u8 cur_busy;
    volatile u8 cursor_dirty;
    u32 cursor_hot_x;
    u32 cursor_hot_y;
    u32 cursor_x;
    u32 cursor_y;

    /* Resource / Context ID allocators & stats */
    u32 next_res_id;
    u32 next_ctx_id;
    u32 next_fence_id;
    u32 cmd_count;
    u32 err_count;

    /* Re-entrancy guard & async IRQ-pipelined 2D dirty-rect flush batching */
    volatile u32 ctrl_busy;
    volatile u8  ctrl_sync_lock;
    volatile u8  ctrlq_stale;
    volatile u8  pend_valid;
    volatile u8  irq_enabled;
    volatile u8  flush_inflight;
    volatile u8  sync_waiting;
    volatile u8  has_blob;
    volatile u8  scanout_is_blob;
    volatile u8  flush_expect_used;
    u8           pad_blob[3];
    u32 pend_x0;
    u32 pend_y0;
    u32 pend_x1;
    u32 pend_y1;
    u32 flush_last_ms;
    volatile u32 flush_timer_handle;
    u32 irq_handle;
    u32 irq_count;
    u32 async_kicks;
    u32 async_irq_drains;
    u32 flushes_sent;
    u32 flushes_coalesced;

    tracked_res_t  *res_tbl;
    tracked_ctx_t  *ctx_tbl;
    tracked_proc_t *proc_tbl;

    /* Stage-2 Zero-Copy Portal IVSHMEM (PCI 1AF4:1110 BAR2 -> PR_SHARED) */
    u8  ivshm_found;
    u8  ivshm_bus;
    u8  ivshm_dev;
    u8  ivshm_func;
    u8  ivshm_is64;
    u8  pad_iv[3];
    u32 ivshm_bar2_raw;
    u32 ivshm_phys;
    u32 ivshm_size;
    u32 ivshm_lin;

    /* Native DirectDraw 2D HAL PR_SHARED control block & 32 MB off-screen VRAM pool */
    u32 dd_shm_lin;
    u32 dd_vram_lin;
    u32 dd_vram_size;
} viogpu_dev_t;

static viogpu_dev_t g_gpu;
static u32 g_pte_scratch[64]; /* 256 B static PTE copy scratch (64 pages = 256 KB per chunk) */
static vpicd_irq_desc_t g_irq_desc;

static void gpu_kick_async_2d_locked(u32 res_id, u32 x, u32 y, u32 w, u32 h, u64 offset);
static void viogpu_wait_inflight_2d(void);
static int  ctrlq_drain_stale(u32 timeout_ms);
static int  ctrl_sync_acquire(void);
static void ctrl_sync_release(void);
static void viogpu_reap_async3d_locked(void);
static int  viogpu_wait_async3d_locked(u8 wait_all, u8 wait_sub_slot, u8 wait_pres, u32 timeout_ms);
static void viogpu_wait_inflight_3d(void);

/* ============================================================================
 * Shared Ring-3/Ring-0 Memory Allocator (PR_SHARED: 0x80000000..0xBFFFFFFF)
 * ============================================================================ */
static u32 alloc_shared_pages(u32 size_bytes) {
    u32 npages, lin, i;
    volatile u8 *p;

    if (size_bytes == 0u || size_bytes > 0xFFFFF000UL) {
        dbg_str("[viogpu9] alloc_shared_pages invalid size\r\n");
        return 0;
    }
    npages = (size_bytes + 4095u) >> 12;
    lin = vmm_PageReserve(PR_SHARED, npages, 0);
    if (lin == 0 || lin == 0xFFFFFFFFUL) {
        dbg_str("[viogpu9] _PageReserve failed\r\n");
        return 0;
    }
    if (!vmm_PageCommit(lin >> 12, npages, PD_FIXEDZERO, 0,
                        PC_FIXED | PC_WRITEABLE | PC_USER)) {
        dbg_str("[viogpu9] _PageCommit failed\r\n");
        vmm_PageFree(lin, 0);
        return 0;
    }
    /* Touch every page once so PTEs are 100% present before _CopyPageTable */
    p = (volatile u8 *)lin;
    for (i = 0; i < npages; i++) {
        p[i << 12] = 0;
    }
    return lin;
}

static void free_shared_pages(u32 lin) {
    if (lin != 0 && lin != 0xFFFFFFFFUL) {
        vmm_PageFree(lin, 0);
    }
}

/* ============================================================================
 * Resource, VirGL Context & Process Owner Tracking Helpers
 * ============================================================================ */
static tracked_res_t *res_alloc_slot(u32 res_id, u32 lin, u32 sz, u8 is_3d,
                                     u8 has_backing, u32 owner_tag, u32 owner_hdev) {
    u32 i, ef;
    tracked_res_t *slot = 0;
    if (!g_gpu.res_tbl) return 0;
    ef = irq_save_disable();
    for (i = 0; i < MAX_TRACKED_RES; i++) {
        if (!g_gpu.res_tbl[i].in_use) {
            g_gpu.res_tbl[i].res_id      = res_id;
            g_gpu.res_tbl[i].lin_addr    = lin;
            g_gpu.res_tbl[i].size_bytes  = sz;
            g_gpu.res_tbl[i].owner_tag   = owner_tag;
            g_gpu.res_tbl[i].owner_hdev  = owner_hdev;
            g_gpu.res_tbl[i].in_use      = 1u;
            g_gpu.res_tbl[i].is_3d       = is_3d;
            g_gpu.res_tbl[i].has_backing = has_backing;
            slot = &g_gpu.res_tbl[i];
            break;
        }
    }
    irq_restore(ef);
    return slot;
}

static int res_take_slot(u32 res_id, u32 *out_lin, u8 *out_has_backing) {
    u32 i, ef;
    int found = 0;
    if (!g_gpu.res_tbl) return 0;
    ef = irq_save_disable();
    for (i = 0; i < MAX_TRACKED_RES; i++) {
        if (g_gpu.res_tbl[i].in_use && g_gpu.res_tbl[i].res_id == res_id) {
            if (out_lin) *out_lin = g_gpu.res_tbl[i].lin_addr;
            if (out_has_backing) *out_has_backing = g_gpu.res_tbl[i].has_backing;
            g_gpu.res_tbl[i].in_use      = 0u;
            g_gpu.res_tbl[i].lin_addr    = 0u;
            g_gpu.res_tbl[i].has_backing = 0u;
            g_gpu.res_tbl[i].owner_tag   = 0u;
            g_gpu.res_tbl[i].owner_hdev  = 0u;
            found = 1;
            break;
        }
    }
    irq_restore(ef);
    return found;
}

static void ctx_track_slot(u32 ctx_id, u32 owner_tag, u32 owner_hdev) {
    u32 i, ef;
    int free_idx = -1;
    if (!g_gpu.ctx_tbl) return;
    ef = irq_save_disable();
    for (i = 0; i < MAX_TRACKED_CTX; i++) {
        if (g_gpu.ctx_tbl[i].in_use && g_gpu.ctx_tbl[i].ctx_id == ctx_id) {
            g_gpu.ctx_tbl[i].owner_tag  = owner_tag;
            g_gpu.ctx_tbl[i].owner_hdev = owner_hdev;
            irq_restore(ef);
            return;
        }
        if (free_idx < 0 && !g_gpu.ctx_tbl[i].in_use) {
            free_idx = (int)i;
        }
    }
    if (free_idx >= 0) {
        g_gpu.ctx_tbl[free_idx].ctx_id     = ctx_id;
        g_gpu.ctx_tbl[free_idx].owner_tag  = owner_tag;
        g_gpu.ctx_tbl[free_idx].owner_hdev = owner_hdev;
        g_gpu.ctx_tbl[free_idx].in_use     = 1u;
    }
    irq_restore(ef);
}

static void ctx_remove_slot(u32 ctx_id) {
    u32 i, ef;
    if (!g_gpu.ctx_tbl) return;
    ef = irq_save_disable();
    for (i = 0; i < MAX_TRACKED_CTX; i++) {
        if (g_gpu.ctx_tbl[i].in_use && g_gpu.ctx_tbl[i].ctx_id == ctx_id) {
            g_gpu.ctx_tbl[i].in_use     = 0u;
            g_gpu.ctx_tbl[i].ctx_id     = 0u;
            g_gpu.ctx_tbl[i].owner_tag  = 0u;
            g_gpu.ctx_tbl[i].owner_hdev = 0u;
            break;
        }
    }
    irq_restore(ef);
}

static void proc_on_open(u32 owner_tag) {
    u32 i, ef;
    int free_idx = -1;
    if (owner_tag == 0u || !g_gpu.proc_tbl) return;
    ef = irq_save_disable();
    for (i = 0; i < MAX_TRACKED_PROCS; i++) {
        if (g_gpu.proc_tbl[i].owner_tag == owner_tag) {
            g_gpu.proc_tbl[i].open_cnt++;
            irq_restore(ef);
            return;
        }
        if (free_idx < 0 && g_gpu.proc_tbl[i].owner_tag == 0u) {
            free_idx = (int)i;
        }
    }
    if (free_idx >= 0) {
        g_gpu.proc_tbl[free_idx].owner_tag = owner_tag;
        g_gpu.proc_tbl[free_idx].open_cnt  = 1u;
    }
    irq_restore(ef);
}

static u8 proc_on_close(u32 owner_tag, u8 *out_found) {
    u32 i, ef;
    u8 last_handle = 0u;
    if (out_found) *out_found = 0u;
    if (owner_tag == 0u || !g_gpu.proc_tbl) return 0u;
    ef = irq_save_disable();
    for (i = 0; i < MAX_TRACKED_PROCS; i++) {
        if (g_gpu.proc_tbl[i].owner_tag == owner_tag) {
            if (out_found) *out_found = 1u;
            if (g_gpu.proc_tbl[i].open_cnt > 1u) {
                g_gpu.proc_tbl[i].open_cnt--;
            } else {
                g_gpu.proc_tbl[i].owner_tag = 0u;
                g_gpu.proc_tbl[i].open_cnt  = 0u;
                last_handle = 1u;
            }
            break;
        }
    }
    irq_restore(ef);
    return last_handle;
}

static int owner_matches(u32 ent_tag, u32 ent_hdev, u32 close_tag, u32 close_hdev,
                         u8 last_proc_handle, u8 found_proc) {
    if (close_tag == 0u && close_hdev == 0u) return 0;
    if (last_proc_handle && close_tag != 0u && ent_tag == close_tag) return 1;
    if (close_hdev != 0u && ent_hdev == close_hdev &&
        (close_tag == 0u || ent_tag == close_tag)) {
        return 1;
    }
    if (!found_proc && close_hdev == 0u && close_tag != 0u && ent_tag == close_tag) {
        return 1;
    }
    return 0;
}

/* ============================================================================
 * VirtIO 1.0 Modern Virtqueue Setup & Synchronous Submission
 * ============================================================================ */
static int vq_setup(vio_vq_t *vq, u16 qidx, u16 max_want, u32 page_lin, u32 page_phys) {
    volatile virtio_pci_common_cfg_t *cc = g_gpu.common_cfg;
    u16 dev_max, qsz, notify_off;
    u32 desc_sz, avail_off, used_off;

    cc->queue_select = qidx;
    cpu_mb();
    dev_max = cc->queue_size;
    if (dev_max == 0) {
        dbg_str("[viogpu9] VQ unavailable: "); dbg_dec(qidx); dbg_str("\r\n");
        return -1;
    }
    qsz = (dev_max < max_want) ? dev_max : max_want;

    /* Layout inside a single 4 KB page:
     *   desc:  offset 0x000 (qsz * 16 bytes, max 1024 B for qsz=64)
     *   avail: offset 0x400 (6 + qsz * 2 bytes, max 134 B)
     *   used:  offset 0x800 (6 + qsz * 8 bytes, max 518 B)
     */
    desc_sz = (u32)qsz * 16u;
    avail_off = (desc_sz + 63u) & ~63u;
    if (avail_off < 0x400u && qsz > 16u) avail_off = 0x400u;
    used_off = (qsz > 16u) ? 0x800u : 0x400u;

    k_memset((void *)page_lin, 0, 4096u);

    vq->index = qidx;
    vq->size = qsz;
    vq->last_used_idx = 0;
    vq->avail_idx = 0;

    vq->desc_phys  = page_phys;
    vq->avail_phys = page_phys + avail_off;
    vq->used_phys  = page_phys + used_off;

    vq->desc          = (vring_desc_t *)(page_lin);
    vq->avail_flags   = (volatile u16 *)(page_lin + avail_off);
    vq->avail_idx_ptr = (volatile u16 *)(page_lin + avail_off + 2u);
    vq->avail_ring    = (volatile u16 *)(page_lin + avail_off + 4u);

    vq->used_flags    = (volatile u16 *)(page_lin + used_off);
    vq->used_idx_ptr  = (volatile u16 *)(page_lin + used_off + 2u);
    vq->used_ring     = (volatile vring_used_elem_t *)(page_lin + used_off + 4u);

    /* Polling mode: suppress device IRQs so we never fight Win98 PIC sharing */
    *vq->avail_flags = VRING_AVAIL_F_NO_INTERRUPT;

    cc->queue_size = qsz;
    cc->queue_desc_lo  = vq->desc_phys;
    cc->queue_desc_hi  = 0;
    cc->queue_avail_lo = vq->avail_phys;
    cc->queue_avail_hi = 0;
    cc->queue_used_lo  = vq->used_phys;
    cc->queue_used_hi  = 0;
    notify_off = cc->queue_notify_off;
    vq->notify_addr = (volatile u16 *)(g_gpu.notify_base + (u32)notify_off * g_gpu.notify_mult);

    cpu_mb();
    cc->queue_enable = 1u;
    cpu_mb();

    dbg_str("[viogpu9] VQ"); dbg_dec(qidx);
    dbg_str(" qsz="); dbg_dec(qsz);
    dbg_str(" notify_off="); dbg_dec(notify_off);
    dbg_str(" desc="); dbg_hex(vq->desc_phys);
    dbg_str("\r\n");
    return 0;
}

/*
 * Allocate fixed locked system pages and record their physical page addresses.
 * Works reliably on Win98SE without requiring physically contiguous RAM.
 */
static u32 alloc_fixed_dma(u32 npages, u32 *out_phys_arr) {
    u32 lin, i;
    volatile u8 *p;
    lin = vmm_PageAllocate(npages, PG_SYS, 0, 0, 0, 0, 0, PAGEFIXED | PAGEZEROINIT);
    if (!lin) return 0;
    p = (volatile u8 *)lin;
    for (i = 0; i < npages; i++) p[i << 12] = 0;
    if (!vmm_CopyPageTable(lin >> 12, npages, out_phys_arr, 0)) {
        vmm_PageFree(lin, 0);
        return 0;
    }
    for (i = 0; i < npages; i++) {
        if ((out_phys_arr[i] & 1u) == 0u) {
            vmm_PageFree(lin, 0);
            return 0;
        }
        out_phys_arr[i] &= 0xFFFFF000UL;
    }
    return lin;
}

static u32 count_phys_runs(const u32 *phys, u32 npages) {
    u32 i, runs;
    if (npages == 0u) return 0u;
    runs = 1u;
    for (i = 1u; i < npages; i++) {
        if (phys[i] != phys[i - 1u] + 4096u) runs++;
    }
    return runs;
}

/*
 * Allocate fixed DMA pages, preferring a single physically contiguous block
 * (1 VirtIO descriptor instead of 36) with automatic non-contiguous fallback.
 */
static u32 alloc_dma_prefer_contig(u32 npages, u32 *out_phys_arr, u32 *out_runs) {
    u32 lin, phys_contig = 0u, i;
    volatile u8 *p;
    lin = vmm_PageAllocate(npages, PG_SYS, 0, 0, 0, 0xFFFFFu, &phys_contig,
                           PAGEFIXED | PAGECONTIG | PAGEZEROINIT);
    if (lin && phys_contig != 0u) {
        p = (volatile u8 *)lin;
        for (i = 0u; i < npages; i++) p[i << 12] = 0u;
        if (vmm_CopyPageTable(lin >> 12, npages, out_phys_arr, 0)) {
            int ok = 1;
            for (i = 0u; i < npages; i++) {
                if ((out_phys_arr[i] & 1u) == 0u) { ok = 0; break; }
                out_phys_arr[i] &= 0xFFFFF000UL;
            }
            if (ok) {
                if (out_runs) *out_runs = count_phys_runs(out_phys_arr, npages);
                return lin;
            }
        }
        vmm_PageFree(lin, 0);
    }
    lin = alloc_fixed_dma(npages, out_phys_arr);
    if (lin && out_runs) {
        *out_runs = count_phys_runs(out_phys_arr, npages);
    }
    return lin;
}

static void s3d_fq_compact_locked(void) {
    u8 i, keep = 0u;
    for (i = 0u; i < g_gpu.s3d_fq_len; i++) {
        u8 s = g_gpu.s3d_fq[i];
        if (s < g_gpu.s3d_num_slots && g_gpu.s3d_sub_busy[s] && g_gpu.s3d_sub_fenced[s]) {
            g_gpu.s3d_fq[keep++] = s;
        }
    }
    g_gpu.s3d_fq_len = keep;
}

/*
 * Reap any completed multi-buffered async SUBMIT_3D / PRESENT_3D slots.
 * Walks used_ring[] by descriptor head ID so out-of-order VirtIO completions
 * (GPU-fenced SUBMIT_3D retiring after subsequent unfenced SUBMIT_3D /
 * RESOURCE_FLUSH commands) are tracked with 100% accuracy!
 * CALLER MUST HOLD CLI (interrupts disabled)!
 */
static void viogpu_reap_async3d_locked(void) {
    vio_vq_t *vq = &g_gpu.ctrlq;
    u16 cur_used, mask;
    u8 slot, nslots = g_gpu.s3d_num_slots;

    if (!g_gpu.s3d_inflight) return;
    cur_used = *vq->used_idx_ptr;
    if (cur_used == vq->last_used_idx) return;
    cpu_mb();
    mask = (u16)(vq->size - 1u);

    while (vq->last_used_idx != cur_used) {
        u16 id = (u16)vq->used_ring[vq->last_used_idx & mask].id;
        vq->last_used_idx++;

        if (g_gpu.s3d_pres_busy && id == g_gpu.s3d_pres_desc_base) {
            virtio_gpu_ctrl_hdr_t *resp =
                (virtio_gpu_ctrl_hdr_t *)(g_gpu.s3d_aux_lin + S3D_PRES_RESP_OFF);
            g_gpu.s3d_pres_busy = 0u;
            if (g_gpu.s3d_inflight > 0u) g_gpu.s3d_inflight--;
            g_gpu.cmd_count++;
            if (resp->type >= 0x1200u) {
                g_gpu.err_count++;
            }
            if (g_gpu.s3d_frame_busy && g_gpu.s3d_frame_desc_base == id) {
                g_gpu.s3d_frame_busy = 0u;
            }
            continue;
        }

        for (slot = 0u; slot < nslots; slot++) {
            if (g_gpu.s3d_sub_busy[slot] && id == g_gpu.s3d_desc_base[slot]) {
                virtio_gpu_ctrl_hdr_t *resp =
                    (virtio_gpu_ctrl_hdr_t *)(g_gpu.s3d_aux_lin + S3D_RESP_OFF(slot));
                g_gpu.s3d_sub_busy[slot]   = 0u;
                g_gpu.s3d_sub_fenced[slot] = 0u;
                if (g_gpu.s3d_inflight > 0u) g_gpu.s3d_inflight--;
                g_gpu.cmd_count++;
                if (resp->type >= 0x1200u) {
                    g_gpu.err_count++;
                }
                if (g_gpu.s3d_frame_busy && g_gpu.s3d_frame_desc_base == id) {
                    g_gpu.s3d_frame_busy = 0u;
                }
                break;
            }
        }
    }

    s3d_fq_compact_locked();

    if (g_gpu.s3d_inflight == 0u) {
        g_gpu.s3d_frame_busy = 0u;
        g_gpu.s3d_fq_len     = 0u;
        if (vq->last_used_idx == vq->avail_idx) {
            g_gpu.ctrlq_stale = 0u;
        }
        if (g_gpu.ctrl_busy > 0u) g_gpu.ctrl_busy--;
    }
}

static int s3d_wait_cond_met(u8 wait_all, u8 s_idx, u8 wait_pres) {
    if (wait_all)        return (g_gpu.s3d_inflight == 0u);
    if (wait_pres == 2u) return (!g_gpu.s3d_frame_busy);
    if (wait_pres)       return (!g_gpu.s3d_pres_busy);
    return (!g_gpu.s3d_sub_busy[s_idx]);
}

/*
 * Wait for a specific async 3D slot (or all in-flight async 3D cmds when wait_all=1).
 * Handles out-of-order completions cleanly and pokes QEMU ctrlq immediately on entry
 * and every ~250 us while waiting on a GPU-fenced SUBMIT_3D so QEMU polls
 * glClientWaitSync without waiting up to 10 ms on virtio_gpu_fence_poll!
 * Returns 0 on success, -1 on timeout.
 */
static int viogpu_wait_async3d_locked(u8 wait_all, u8 wait_sub_slot, u8 wait_pres, u32 timeout_ms) {
    vio_vq_t *vq = &g_gpu.ctrlq;
    u32 ef, start_ms, spins, max_spins;
    u32 poke_tsc10, last_poke_tsc10, last_poke_ms;
    u16 seen_used;
    u8 s_idx = (wait_sub_slot < S3D_MAX_SLOTS) ? wait_sub_slot : 0u;
    int if_en, waiting_fence;

    if (!g_gpu.initialized || !g_gpu.s3d_inflight) return 0;

    ef = irq_save_disable();
    viogpu_reap_async3d_locked();
    if (s3d_wait_cond_met(wait_all, s_idx, wait_pres)) {
        g_gpu.s3d_zero_wait_hits++;
        irq_restore(ef);
        return 0;
    }
    seen_used = vq->last_used_idx;
    waiting_fence = ((wait_all && g_gpu.s3d_fq_len > 0u) ||
                     (!wait_all && !wait_pres && g_gpu.s3d_sub_fenced[s_idx])) ? 1 : 0;
    if (waiting_fence) {
        /* Prompt QEMU virgl_renderer_poll() immediately (cmdq is empty -> ~40 us check!) */
        *vq->notify_addr = vq->index;
    }
    irq_restore(ef);

    if_en = (int)((cpu_get_eflags() & 0x0200u) != 0u);
    max_spins = if_en ? 200000000u : 4000000u;
    start_ms = vmm_GetSystemTime();
    last_poke_ms = start_ms;
    poke_tsc10 = (g_gpu.s3d_flush_tsc10_min >= 32u) ? (g_gpu.s3d_flush_tsc10_min >> 5)
               : ((g_gpu.s3d_flush_tsc10_min >= 8u) ? (g_gpu.s3d_flush_tsc10_min >> 3) : 0u);
    last_poke_tsc10 = (waiting_fence && poke_tsc10) ? cpu_rdtsc_shr10() : 0u;
    spins = 0u;
    for (;;) {
        if (*vq->used_idx_ptr != seen_used || s3d_wait_cond_met(wait_all, s_idx, wait_pres)) {
            ef = irq_save_disable();
            viogpu_reap_async3d_locked();
            if (s3d_wait_cond_met(wait_all, s_idx, wait_pres)) {
                irq_restore(ef);
                return 0;
            }
            seen_used = vq->last_used_idx;
            waiting_fence = ((wait_all && g_gpu.s3d_fq_len > 0u) ||
                             (!wait_all && !wait_pres && g_gpu.s3d_sub_fenced[s_idx])) ? 1 : 0;
            irq_restore(ef);
        }
        cpu_pause();
        spins++;
        if (waiting_fence && (spins & 0x3Fu) == 0u) {
            if (poke_tsc10 != 0u) {
                u32 cur_t = cpu_rdtsc_shr10();
                if ((u32)(cur_t - last_poke_tsc10) >= poke_tsc10) {
                    *vq->notify_addr = vq->index;
                    last_poke_tsc10 = cur_t;
                }
            } else if (if_en) {
                u32 cur_m = vmm_GetSystemTime();
                if (cur_m != last_poke_ms) {
                    *vq->notify_addr = vq->index;
                    last_poke_ms = cur_m;
                }
            }
        }
        if ((spins & 0x3FFu) == 0u) {
            if (spins >= max_spins ||
                (if_en && (vmm_GetSystemTime() - start_ms) >= timeout_ms)) {
                u8 s;
                dbg_str("[viogpu9] TIMEOUT waiting for async 3D slot!\r\n");
                g_gpu.err_count++;
                ef = irq_save_disable();
                vq->last_used_idx = *vq->used_idx_ptr;
                if (vq->last_used_idx != vq->avail_idx) {
                    g_gpu.ctrlq_stale = 1u;
                }
                if (g_gpu.s3d_inflight > 0u) {
                    for (s = 0u; s < S3D_MAX_SLOTS; s++) {
                        g_gpu.s3d_sub_busy[s]   = 0u;
                        g_gpu.s3d_sub_fenced[s] = 0u;
                    }
                    g_gpu.s3d_pres_busy  = 0u;
                    g_gpu.s3d_frame_busy = 0u;
                    g_gpu.s3d_fq_len     = 0u;
                    g_gpu.s3d_inflight   = 0u;
                    if (g_gpu.ctrl_busy > 0u) g_gpu.ctrl_busy--;
                }
                irq_restore(ef);
                return -1;
            }
        }
    }
}

static u32 s3d_alloc_fence_id(void) {
    u32 fid = g_gpu.next_fence_id++;
    if (fid == 0u) {
        fid = g_gpu.next_fence_id++;
    }
    return fid;
}

/* Pick a free SUBMIT_3D ring slot without stalling on in-flight GPU-fenced slots */
static u8 s3d_pick_slot(void) {
    u32 ef;
    u8 i, nslots = g_gpu.s3d_num_slots;
    u8 start = g_gpu.s3d_sub_next;

    ef = irq_save_disable();
    if (g_gpu.s3d_inflight) {
        viogpu_reap_async3d_locked();
    }
    for (i = 0u; i < nslots; i++) {
        u8 s = (u8)(start + i);
        if (s >= nslots) s = (u8)(s - nslots);
        if (!g_gpu.s3d_sub_busy[s]) {
            g_gpu.s3d_sub_next = (u8)((s + 1u < nslots) ? (s + 1u) : 0u);
            irq_restore(ef);
            return s;
        }
    }
    /* All busy: prefer an unfenced slot (completes in us) over a GPU-fenced slot */
    for (i = 0u; i < nslots; i++) {
        u8 s = (u8)(start + i);
        if (s >= nslots) s = (u8)(s - nslots);
        if (!g_gpu.s3d_sub_fenced[s]) {
            g_gpu.s3d_sub_next = (u8)((s + 1u < nslots) ? (s + 1u) : 0u);
            irq_restore(ef);
            return s;
        }
    }
    /* All fenced: pick the oldest fence slot so we wait the shortest time */
    if (g_gpu.s3d_fq_len > 0u) {
        start = g_gpu.s3d_fq[0];
    }
    g_gpu.s3d_sub_next = (u8)((start + 1u < nslots) ? (start + 1u) : 0u);
    irq_restore(ef);
    return start;
}

static void viogpu_wait_inflight_3d(void) {
    u32 ef;
    if (!g_gpu.initialized || !g_gpu.s3d_inflight) return;
    if (!ctrl_sync_acquire()) return;
    ef = irq_save_disable();
    g_gpu.sync_waiting++;
    irq_restore(ef);
    (void)viogpu_wait_async3d_locked(1u, 0u, 0u, 5000u);
    ef = irq_save_disable();
    if (g_gpu.sync_waiting > 0u) g_gpu.sync_waiting--;
    irq_restore(ef);
    ctrl_sync_release();
}

/* Populate ctrlq descriptors for an async SUBMIT_3D slot (fast straight-line path when contiguous!) */
static int s3d_fill_submit_descs(vio_vq_t *vq, u8 slot, u32 req_len, u32 resp_phys) {
    u16 base_d = g_gpu.s3d_desc_base[slot];
    u16 cap_d  = g_gpu.s3d_desc_cap[slot];
    u16 didx, used_d;
    u32 rem, pg, seg_len, max_pg = (u32)g_gpu.s3d_buf_pages;

    if (cap_d == 2u) {
        vq->desc[base_d].addr       = (u64)g_gpu.s3d_pages_phys[slot][0];
        vq->desc[base_d].len        = req_len;
        vq->desc[base_d].flags      = VRING_DESC_F_NEXT;
        vq->desc[base_d].next       = (u16)(base_d + 1u);
        vq->desc[base_d + 1u].addr  = (u64)resp_phys;
        vq->desc[base_d + 1u].len   = sizeof(virtio_gpu_ctrl_hdr_t);
        vq->desc[base_d + 1u].flags = VRING_DESC_F_WRITE;
        vq->desc[base_d + 1u].next  = 0u;
        return 0;
    }

    didx   = base_d;
    used_d = 0u;
    rem    = req_len;
    pg     = 0u;
    while (rem > 0u) {
        u32 phys;
        if (pg >= max_pg || (u16)(used_d + 1u) >= cap_d) {
            return -1;
        }
        phys = g_gpu.s3d_pages_phys[slot][pg++];
        seg_len = (rem >= 4096u) ? 4096u : rem;
        rem -= seg_len;
        while (rem > 0u && pg < max_pg &&
               g_gpu.s3d_pages_phys[slot][pg] == phys + seg_len) {
            u32 add = (rem >= 4096u) ? 4096u : rem;
            seg_len += add;
            rem -= add;
            pg++;
        }
        vq->desc[didx].addr  = (u64)phys;
        vq->desc[didx].len   = seg_len;
        vq->desc[didx].flags = VRING_DESC_F_NEXT;
        vq->desc[didx].next  = (u16)(didx + 1u);
        didx++;
        used_d++;
    }

    vq->desc[didx].addr  = (u64)resp_phys;
    vq->desc[didx].len   = sizeof(virtio_gpu_ctrl_hdr_t);
    vq->desc[didx].flags = VRING_DESC_F_WRITE;
    vq->desc[didx].next  = 0u;
    return 0;
}

static void s3d_maybe_calibrate_tsc(u32 now_ms);

/*
 * Multi-buffered Async SUBMIT_3D: copies VirGL command stream into ring DMA
 * slot 0..N-1, rings VirtIO doorbell, and returns immediately so Win98 CPU
 * overlaps recording the next draw batch with QEMU/VirGL/OpenGL execution!
 * If >= 2*S3D_FLUSH_MIN_MS (16 ms) elapsed without a GPU fence (e.g. pure
 * headless/offscreen SUBMIT_3D bursts), attaches a hardware GPU fence so the
 * host GPU command queue can never grow unbounded.
 */
static u32 gpu_submit_3d_async(u32 cid, const u8 *payload, u32 sz) {
    vio_vq_t *vq = &g_gpu.ctrlq;
    virtio_gpu_cmd_submit_t *req;
    virtio_gpu_ctrl_hdr_t *resp;
    u32 req_len = sizeof(*req) + sz;
    u32 ef, resp_phys, now_ms, now_tsc10;
    u16 base_d, slot_ring;
    u8 slot, max_fences, wait_slot = 0u;
    int do_fence, need_wait_fence = 0;

    if (!ctrl_sync_acquire()) return WIN32_ERROR_GEN_FAILURE;

    ef = irq_save_disable();
    g_gpu.sync_waiting++;
    irq_restore(ef);

    viogpu_wait_inflight_2d();
    if (g_gpu.ctrlq_stale) {
        if (ctrlq_drain_stale(5000u) != 0) {
            ef = irq_save_disable();
            if (g_gpu.sync_waiting > 0u) g_gpu.sync_waiting--;
            irq_restore(ef);
            ctrl_sync_release();
            return WIN32_ERROR_GEN_FAILURE;
        }
    }

    now_ms = vmm_GetSystemTime();
    if (g_gpu.s3d_flush_tsc10_min == 0u && g_gpu.s3d_tsc_avail) {
        s3d_maybe_calibrate_tsc(now_ms);
    }
    now_tsc10 = g_gpu.s3d_flush_tsc10_min ? cpu_rdtsc_shr10() : 0u;
    do_fence = ((u32)(now_ms - g_gpu.s3d_last_fence_ms) >= (S3D_FLUSH_MIN_MS * 2u)) ||
               (g_gpu.s3d_flush_tsc10_min != 0u &&
                (u32)(now_tsc10 - g_gpu.s3d_last_fence_tsc10) >= (g_gpu.s3d_flush_tsc10_min << 1));

    max_fences = (g_gpu.s3d_num_slots >= 3u) ? S3D_MAX_GPU_FENCES : 1u;
    if (do_fence) {
        ef = irq_save_disable();
        if (g_gpu.s3d_inflight) {
            viogpu_reap_async3d_locked();
        }
        if (g_gpu.s3d_fq_len >= max_fences) {
            need_wait_fence = 1;
            wait_slot = g_gpu.s3d_fq[0];
        }
        irq_restore(ef);
        if (need_wait_fence) {
            g_gpu.s3d_fence_waits++;
            if (viogpu_wait_async3d_locked(0u, wait_slot, 0u, 5000u) != 0) {
                ef = irq_save_disable();
                if (g_gpu.sync_waiting > 0u) g_gpu.sync_waiting--;
                irq_restore(ef);
                ctrl_sync_release();
                return WIN32_ERROR_GEN_FAILURE;
            }
        }
    }

    slot = s3d_pick_slot();

    /* Only wait if OUR target ring slot is still executing on host */
    if (g_gpu.s3d_sub_busy[slot]) {
        if (viogpu_wait_async3d_locked(0u, slot, 0u, 5000u) != 0) {
            ef = irq_save_disable();
            if (g_gpu.sync_waiting > 0u) g_gpu.sync_waiting--;
            irq_restore(ef);
            ctrl_sync_release();
            return WIN32_ERROR_GEN_FAILURE;
        }
    }

    req = (virtio_gpu_cmd_submit_t *)g_gpu.s3d_buf[slot];
    k_memset(req, 0, sizeof(*req));
    req->hdr.type     = VIRTIO_GPU_CMD_SUBMIT_3D;
    if (do_fence) {
        req->hdr.flags    = VIRTIO_GPU_FLAG_FENCE;
        req->hdr.fence_id = (u64)s3d_alloc_fence_id();
    } else {
        req->hdr.flags    = 0u;
        req->hdr.fence_id = 0u;
    }
    req->hdr.ctx_id   = cid;
    req->size         = sz;
    k_memcpy(g_gpu.s3d_buf[slot] + sizeof(*req), payload, sz);

    resp = (virtio_gpu_ctrl_hdr_t *)(g_gpu.s3d_aux_lin + S3D_RESP_OFF(slot));
    resp->type = 0u;
    resp_phys = g_gpu.s3d_aux_phys + S3D_RESP_OFF(slot);

    if (s3d_fill_submit_descs(vq, slot, req_len, resp_phys) != 0) {
        ef = irq_save_disable();
        if (g_gpu.sync_waiting > 0u) g_gpu.sync_waiting--;
        irq_restore(ef);
        ctrl_sync_release();
        g_gpu.err_count++;
        return WIN32_ERROR_GEN_FAILURE;
    }

    base_d = g_gpu.s3d_desc_base[slot];
    ef = irq_save_disable();
    if (g_gpu.s3d_inflight) {
        viogpu_reap_async3d_locked();
    }
    if (g_gpu.s3d_inflight == 0u) {
        g_gpu.ctrl_busy++;
        *vq->avail_flags = VRING_AVAIL_F_NO_INTERRUPT;
    }
    slot_ring = vq->avail_idx & (vq->size - 1u);
    vq->avail_ring[slot_ring] = base_d;
    cpu_mb();
    vq->avail_idx++;
    *vq->avail_idx_ptr = vq->avail_idx;
    g_gpu.s3d_sub_busy[slot]   = 1u;
    g_gpu.s3d_sub_fenced[slot] = (u8)(do_fence ? 1u : 0u);
    g_gpu.s3d_inflight++;
    g_gpu.s3d_async_submits++;
    if (do_fence) {
        if (g_gpu.s3d_fq_len < S3D_MAX_SLOTS) {
            g_gpu.s3d_fq[g_gpu.s3d_fq_len++] = slot;
        }
        g_gpu.s3d_last_fence_ms    = now_ms;
        g_gpu.s3d_last_fence_tsc10 = now_tsc10;
        g_gpu.s3d_gpu_fences++;
    }
    cpu_mb();
    *vq->notify_addr = vq->index;
    if (g_gpu.sync_waiting > 0u) g_gpu.sync_waiting--;
    irq_restore(ef);

    ctrl_sync_release();
    return WIN32_NO_ERROR;
}

/*
 * Pipelined Async PRESENT_3D (MaxFrameLatency = 1): drains only the PREVIOUS
 * frame's RESOURCE_FLUSH (if still running), then queues the new frame's
 * RESOURCE_FLUSH asynchronously and returns so Frame N+1 starts immediately!
 */
static u32 gpu_present_3d_async(u32 res_id, u32 x, u32 y, u32 w, u32 h) {
    vio_vq_t *vq = &g_gpu.ctrlq;
    virtio_gpu_resource_flush_t *cmd;
    virtio_gpu_ctrl_hdr_t *resp;
    u32 ef;
    u16 base_d, slot_ring;

    if (!ctrl_sync_acquire()) return WIN32_ERROR_GEN_FAILURE;

    ef = irq_save_disable();
    g_gpu.sync_waiting++;
    irq_restore(ef);

    viogpu_wait_inflight_2d();
    if (g_gpu.ctrlq_stale) {
        if (ctrlq_drain_stale(5000u) != 0) {
            ef = irq_save_disable();
            if (g_gpu.sync_waiting > 0u) g_gpu.sync_waiting--;
            irq_restore(ef);
            ctrl_sync_release();
            return WIN32_ERROR_GEN_FAILURE;
        }
    }

    /* Cap frame-ahead to 1: wait only if Frame N-1's present hasn't finished yet */
    if (g_gpu.s3d_pres_busy) {
        if (viogpu_wait_async3d_locked(0u, 0u, 1u, 5000u) != 0) {
            ef = irq_save_disable();
            if (g_gpu.sync_waiting > 0u) g_gpu.sync_waiting--;
            irq_restore(ef);
            ctrl_sync_release();
            return WIN32_ERROR_GEN_FAILURE;
        }
    }

    cmd  = (virtio_gpu_resource_flush_t *)(g_gpu.s3d_aux_lin + S3D_PRES_CMD_OFF);
    resp = (virtio_gpu_ctrl_hdr_t *)(g_gpu.s3d_aux_lin + S3D_PRES_RESP_OFF);
    k_memset(cmd, 0, sizeof(*cmd));
    cmd->hdr.type    = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
    cmd->r.x         = x;
    cmd->r.y         = y;
    cmd->r.width     = w;
    cmd->r.height    = h;
    cmd->resource_id = res_id;
    resp->type       = 0u;

    base_d = g_gpu.s3d_pres_desc_base;
    vq->desc[base_d].addr       = (u64)(g_gpu.s3d_aux_phys + S3D_PRES_CMD_OFF);
    vq->desc[base_d].len        = sizeof(*cmd);
    vq->desc[base_d].flags      = VRING_DESC_F_NEXT;
    vq->desc[base_d].next       = (u16)(base_d + 1u);

    vq->desc[base_d + 1u].addr  = (u64)(g_gpu.s3d_aux_phys + S3D_PRES_RESP_OFF);
    vq->desc[base_d + 1u].len   = sizeof(*resp);
    vq->desc[base_d + 1u].flags = VRING_DESC_F_WRITE;
    vq->desc[base_d + 1u].next  = 0u;

    ef = irq_save_disable();
    if (g_gpu.s3d_inflight) {
        viogpu_reap_async3d_locked();
    }
    if (g_gpu.s3d_inflight == 0u) {
        g_gpu.ctrl_busy++;
        *vq->avail_flags = VRING_AVAIL_F_NO_INTERRUPT;
    }
    slot_ring = vq->avail_idx & (vq->size - 1u);
    vq->avail_ring[slot_ring] = base_d;
    cpu_mb();
    vq->avail_idx++;
    *vq->avail_idx_ptr = vq->avail_idx;
    g_gpu.s3d_pres_busy      = 1u;
    g_gpu.s3d_frame_desc_base = base_d;
    g_gpu.s3d_frame_busy     = 1u;
    g_gpu.s3d_pend_flush     = 0u;
    g_gpu.s3d_last_flush_ms  = vmm_GetSystemTime();
    g_gpu.s3d_last_flush_tsc10 = g_gpu.s3d_flush_tsc10_min ? cpu_rdtsc_shr10() : 0u;
    g_gpu.s3d_last_flush_res = res_id;
    g_gpu.s3d_inflight++;
    g_gpu.s3d_async_presents++;
    cpu_mb();
    *vq->notify_addr = vq->index;
    if (g_gpu.sync_waiting > 0u) g_gpu.sync_waiting--;
    irq_restore(ef);

    ctrl_sync_release();
    return WIN32_NO_ERROR;
}

static void viogpu_arm_flush_timer(u32 delay_ms);

/* Fallback online RDTSC calibration when IVSHMEM viotime_shm_t is absent */
static void s3d_maybe_calibrate_tsc(u32 now_ms) {
    u32 now_t, dt_ms, dt_t, tpm;
    if (g_gpu.s3d_flush_tsc10_min != 0u || !g_gpu.s3d_tsc_avail) return;
    now_t = cpu_rdtsc_shr10();
    if (!g_gpu.s3d_tsc_cal_started) {
        g_gpu.s3d_tsc_cal_ms      = now_ms;
        g_gpu.s3d_tsc_cal_tsc10   = now_t;
        g_gpu.s3d_tsc_cal_started = 1u;
        return;
    }
    dt_ms = (u32)(now_ms - g_gpu.s3d_tsc_cal_ms);
    if (dt_ms < 250u) return;
    dt_t = (u32)(now_t - g_gpu.s3d_tsc_cal_tsc10);
    tpm  = dt_t / dt_ms;
    if (tpm < 100u) tpm = 100u;
    if (tpm > 20000u) tpm = 20000u;
    g_gpu.s3d_flush_tsc10_min = tpm * S3D_FLUSH_MIN_MS;
}

/*
 * Fused Async SUBMIT_3D + PRESENT_3D (1 IOCTL + 1 KVM doorbell kick per frame!):
 * - True per-frame MaxFrameLatency = 2 pre-submit hardware GPU fencing:
 *   BEFORE submitting Frame N, waits ONLY if 2 prior fenced frames (N-2, N-1)
 *   are still in flight (draining N-2 via empty-cmdq virgl_renderer_poll).
 *   Then submits Frame N with VIRTIO_GPU_FLAG_FENCE, kicks QEMU, and returns
 *   IMMEDIATELY (ZERO post-kick wait!) so Win98 vCPU (Core 0) overlaps 100%
 *   in parallel with QEMU/VirGL (Core 1) while capping GPU backlog to <= 2 frames!
 * - Host RESOURCE_FLUSH (UpdateDMABUF) remains throttled to max 125 Hz (8 ms)
 *   via 0-VMEXIT RDTSC with a trailing timer so the final frame always displays.
 */
static u32 gpu_submit_and_present_3d_async(u32 cid, const u8 *payload, u32 sz,
                                           u32 res_id, u32 x, u32 y, u32 w, u32 h) {
    vio_vq_t *vq = &g_gpu.ctrlq;
    virtio_gpu_resource_flush_t *cmd;
    virtio_gpu_ctrl_hdr_t *pres_resp;
    u32 ef, now_ms, now_tsc10;
    u16 sub_base_d = 0u, pres_base_d = 0u, mask;
    u8 slot = 0u, max_fences, wait_slot = 0u;
    int do_flush, do_fence, need_wait_fence = 0, arm_timer = 0;

    if (!ctrl_sync_acquire()) return WIN32_ERROR_GEN_FAILURE;

    ef = irq_save_disable();
    g_gpu.sync_waiting++;
    irq_restore(ef);

    viogpu_wait_inflight_2d();
    if (g_gpu.ctrlq_stale) {
        if (ctrlq_drain_stale(5000u) != 0) {
            ef = irq_save_disable();
            if (g_gpu.sync_waiting > 0u) g_gpu.sync_waiting--;
            irq_restore(ef);
            ctrl_sync_release();
            return WIN32_ERROR_GEN_FAILURE;
        }
    }

    if (g_gpu.s3d_frame_busy) {
        if (viogpu_wait_async3d_locked(0u, 0u, 2u, 5000u) != 0) {
            ef = irq_save_disable();
            if (g_gpu.sync_waiting > 0u) g_gpu.sync_waiting--;
            irq_restore(ef);
            ctrl_sync_release();
            return WIN32_ERROR_GEN_FAILURE;
        }
    }

    /* Pre-submit MaxFrameLatency = 2 fence drain: on CPU-bound workloads Frame N-2
     * was ALREADY retired by Frame N-1's kick on Core 1 -> 0.000 ms wait & 100%
     * Core 0/1 parallel overlap! On GPU-bound scenes Frame N-1 stays queued on
     * the GPU while waiting for Frame N-2 -> 0 GPU bubbles & <= 2 frames depth! */
    max_fences = (g_gpu.s3d_num_slots >= 3u) ? S3D_MAX_GPU_FENCES : 1u;
    ef = irq_save_disable();
    if (g_gpu.s3d_inflight) {
        viogpu_reap_async3d_locked();
    }
    if (g_gpu.s3d_fq_len >= max_fences) {
        need_wait_fence = 1;
        wait_slot = g_gpu.s3d_fq[0];
    }
    irq_restore(ef);

    if (need_wait_fence) {
        g_gpu.s3d_fence_waits++;
        if (viogpu_wait_async3d_locked(0u, wait_slot, 0u, 5000u) != 0) {
            ef = irq_save_disable();
            if (g_gpu.sync_waiting > 0u) g_gpu.sync_waiting--;
            irq_restore(ef);
            ctrl_sync_release();
            return WIN32_ERROR_GEN_FAILURE;
        }
    }

    now_ms = vmm_GetSystemTime();
    if (g_gpu.s3d_flush_tsc10_min == 0u && g_gpu.s3d_tsc_avail) {
        s3d_maybe_calibrate_tsc(now_ms);
    }
    now_tsc10 = g_gpu.s3d_flush_tsc10_min ? cpu_rdtsc_shr10() : 0u;
    do_flush = (sz == 0u) ||
               (res_id != g_gpu.s3d_last_flush_res) ||
               ((u32)(now_ms - g_gpu.s3d_last_flush_ms) >= S3D_FLUSH_MIN_MS) ||
               (g_gpu.s3d_flush_tsc10_min != 0u &&
                (u32)(now_tsc10 - g_gpu.s3d_last_flush_tsc10) >= g_gpu.s3d_flush_tsc10_min);
    do_fence = (sz > 0u) ? 1 : 0;

    if (do_flush && g_gpu.s3d_pres_busy) {
        if (viogpu_wait_async3d_locked(0u, 0u, 1u, 5000u) != 0) {
            ef = irq_save_disable();
            if (g_gpu.sync_waiting > 0u) g_gpu.sync_waiting--;
            irq_restore(ef);
            ctrl_sync_release();
            return WIN32_ERROR_GEN_FAILURE;
        }
    }

    if (sz > 0u) {
        virtio_gpu_cmd_submit_t *req;
        virtio_gpu_ctrl_hdr_t *sub_resp;
        u32 req_len = sizeof(*req) + sz;
        u32 resp_phys;

        slot = s3d_pick_slot();

        if (g_gpu.s3d_sub_busy[slot]) {
            if (viogpu_wait_async3d_locked(0u, slot, 0u, 5000u) != 0) {
                ef = irq_save_disable();
                if (g_gpu.sync_waiting > 0u) g_gpu.sync_waiting--;
                irq_restore(ef);
                ctrl_sync_release();
                return WIN32_ERROR_GEN_FAILURE;
            }
        }

        req = (virtio_gpu_cmd_submit_t *)g_gpu.s3d_buf[slot];
        k_memset(req, 0, sizeof(*req));
        req->hdr.type     = VIRTIO_GPU_CMD_SUBMIT_3D;
        if (do_fence) {
            req->hdr.flags    = VIRTIO_GPU_FLAG_FENCE;
            req->hdr.fence_id = (u64)s3d_alloc_fence_id();
        } else {
            req->hdr.flags    = 0u;
            req->hdr.fence_id = 0u;
        }
        req->hdr.ctx_id   = cid;
        req->size         = sz;
        k_memcpy(g_gpu.s3d_buf[slot] + sizeof(*req), payload, sz);

        sub_resp  = (virtio_gpu_ctrl_hdr_t *)(g_gpu.s3d_aux_lin + S3D_RESP_OFF(slot));
        sub_resp->type = 0u;
        resp_phys = g_gpu.s3d_aux_phys + S3D_RESP_OFF(slot);

        if (s3d_fill_submit_descs(vq, slot, req_len, resp_phys) != 0) {
            ef = irq_save_disable();
            if (g_gpu.sync_waiting > 0u) g_gpu.sync_waiting--;
            irq_restore(ef);
            ctrl_sync_release();
            g_gpu.err_count++;
            return WIN32_ERROR_GEN_FAILURE;
        }
        sub_base_d = g_gpu.s3d_desc_base[slot];
    }

    if (do_flush) {
        cmd       = (virtio_gpu_resource_flush_t *)(g_gpu.s3d_aux_lin + S3D_PRES_CMD_OFF);
        pres_resp = (virtio_gpu_ctrl_hdr_t *)(g_gpu.s3d_aux_lin + S3D_PRES_RESP_OFF);
        k_memset(cmd, 0, sizeof(*cmd));
        cmd->hdr.type    = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
        cmd->r.x         = x;
        cmd->r.y         = y;
        cmd->r.width     = w;
        cmd->r.height    = h;
        cmd->resource_id = res_id;
        pres_resp->type  = 0u;

        pres_base_d = g_gpu.s3d_pres_desc_base;
        vq->desc[pres_base_d].addr       = (u64)(g_gpu.s3d_aux_phys + S3D_PRES_CMD_OFF);
        vq->desc[pres_base_d].len        = sizeof(*cmd);
        vq->desc[pres_base_d].flags      = VRING_DESC_F_NEXT;
        vq->desc[pres_base_d].next       = (u16)(pres_base_d + 1u);

        vq->desc[pres_base_d + 1u].addr  = (u64)(g_gpu.s3d_aux_phys + S3D_PRES_RESP_OFF);
        vq->desc[pres_base_d + 1u].len   = sizeof(*pres_resp);
        vq->desc[pres_base_d + 1u].flags = VRING_DESC_F_WRITE;
        vq->desc[pres_base_d + 1u].next  = 0u;
    }

    mask = (u16)(vq->size - 1u);
    ef = irq_save_disable();
    if (g_gpu.s3d_inflight) {
        viogpu_reap_async3d_locked();
    }
    if (g_gpu.s3d_inflight == 0u) {
        g_gpu.ctrl_busy++;
        *vq->avail_flags = VRING_AVAIL_F_NO_INTERRUPT;
    }
    if (sz > 0u) {
        vq->avail_ring[vq->avail_idx & mask] = sub_base_d;
        vq->avail_idx++;
        g_gpu.s3d_sub_busy[slot]   = 1u;
        g_gpu.s3d_sub_fenced[slot] = (u8)(do_fence ? 1u : 0u);
        g_gpu.s3d_inflight++;
        g_gpu.s3d_async_submits++;
        if (do_fence) {
            if (g_gpu.s3d_fq_len < S3D_MAX_SLOTS) {
                g_gpu.s3d_fq[g_gpu.s3d_fq_len++] = slot;
            }
            g_gpu.s3d_last_fence_ms    = now_ms;
            g_gpu.s3d_last_fence_tsc10 = now_tsc10;
            g_gpu.s3d_gpu_fences++;
        }
    }
    if (do_flush) {
        vq->avail_ring[vq->avail_idx & mask] = pres_base_d;
        vq->avail_idx++;
        g_gpu.s3d_pres_busy        = 1u;
        g_gpu.s3d_inflight++;
        g_gpu.s3d_async_presents++;
        g_gpu.s3d_last_flush_ms    = now_ms;
        g_gpu.s3d_last_flush_tsc10 = now_tsc10;
        g_gpu.s3d_last_flush_res   = res_id;
        g_gpu.s3d_pend_flush       = 0u;
    } else {
        g_gpu.s3d_pend_flush = 1u;
        g_gpu.s3d_pend_res   = res_id;
        g_gpu.s3d_pend_x     = x;
        g_gpu.s3d_pend_y     = y;
        g_gpu.s3d_pend_w     = w;
        g_gpu.s3d_pend_h     = h;
        arm_timer = (g_gpu.flush_timer_handle == 0u);
    }
    g_gpu.s3d_frame_busy = 0u;
    cpu_mb();
    *vq->avail_idx_ptr = vq->avail_idx;
    cpu_mb();
    *vq->notify_addr = vq->index;
    if (g_gpu.sync_waiting > 0u) g_gpu.sync_waiting--;
    irq_restore(ef);

    ctrl_sync_release();
    if (arm_timer) {
        viogpu_arm_flush_timer(S3D_FLUSH_MIN_MS + 2u);
    }
    return WIN32_NO_ERROR;
}

/*
 * Drain any stale timed-out controlq descriptors before reusing desc[] or cmd_buf/resp_buf.
 * Returns 0 once ctrlq is fully caught up (last_used_idx == avail_idx), -1 if still stuck.
 */
static int ctrlq_drain_stale(u32 timeout_ms) {
    vio_vq_t *vq = &g_gpu.ctrlq;
    u32 ef, start_ms, spins, max_spins;
    int if_en;

    ef = irq_save_disable();
    if (!g_gpu.ctrlq_stale && vq->last_used_idx == vq->avail_idx) {
        irq_restore(ef);
        return 0;
    }
    if (*vq->used_idx_ptr == vq->avail_idx) {
        cpu_mb();
        vq->last_used_idx = vq->avail_idx;
        g_gpu.ctrlq_stale = 0u;
        if (g_gpu.isr_cfg) (void)*g_gpu.isr_cfg;
        irq_restore(ef);
        return 0;
    }
    irq_restore(ef);

    if_en = (int)((cpu_get_eflags() & 0x0200u) != 0u);
    max_spins = if_en ? 200000000u : 4000000u;
    start_ms = vmm_GetSystemTime();
    spins = 0u;
    while (*vq->used_idx_ptr != vq->avail_idx) {
        cpu_pause();
        spins++;
        if ((spins & 0x3FFu) == 0u) {
            if (spins >= max_spins ||
                (if_en && (vmm_GetSystemTime() - start_ms) >= timeout_ms)) {
                return -1;
            }
        }
    }

    ef = irq_save_disable();
    cpu_mb();
    vq->last_used_idx = *vq->used_idx_ptr;
    if (vq->last_used_idx == vq->avail_idx) {
        g_gpu.ctrlq_stale = 0u;
        if (g_gpu.isr_cfg) (void)*g_gpu.isr_cfg;
        irq_restore(ef);
        return 0;
    }
    irq_restore(ef);
    return -1;
}

/*
 * Serialize all synchronous cmd_buf / resp_buf / g_pte_scratch / ctrlq callers.
 * Safe on single-CPU Win98SE Ring-0: fails fast if contended while IF==0.
 */
static int ctrl_sync_acquire(void) {
    u32 ef, start_ms, spins;
    int if_en;

    if (!g_gpu.initialized) return 0;

    ef = irq_save_disable();
    if (g_gpu.ctrl_sync_lock == 0u) {
        g_gpu.ctrl_sync_lock = 1u;
        irq_restore(ef);
        goto acquired;
    }
    irq_restore(ef);

    if_en = (int)((ef & 0x0200u) != 0u);
    if (!if_en) {
        g_gpu.err_count++;
        return 0;
    }

    start_ms = vmm_GetSystemTime();
    spins = 0u;
    for (;;) {
        ef = irq_save_disable();
        if (g_gpu.ctrl_sync_lock == 0u) {
            g_gpu.ctrl_sync_lock = 1u;
            irq_restore(ef);
            goto acquired;
        }
        irq_restore(ef);

        cpu_pause();
        spins++;
        if ((spins & 0x3FFu) == 0u) {
            if ((vmm_GetSystemTime() - start_ms) >= 5000u || spins >= 200000000u) {
                dbg_str("[viogpu9] TIMEOUT acquiring ctrl_sync_lock!\r\n");
                g_gpu.err_count++;
                return 0;
            }
        }
    }

acquired:
    if (g_gpu.ctrlq_stale) {
        if (ctrlq_drain_stale(1000u) != 0) {
            ef = irq_save_disable();
            g_gpu.ctrl_sync_lock = 0u;
            irq_restore(ef);
            g_gpu.err_count++;
            return 0;
        }
    }
    return 1;
}

static void ctrl_sync_release(void) {
    u32 ef = irq_save_disable();
    g_gpu.ctrl_sync_lock = 0u;
    irq_restore(ef);
}

/*
 * Wait until any in-flight asynchronous 2D flush on controlq (VQ 0) completes.
 * Safe both with interrupts enabled (IRQ harvests) and disabled (bounded spin poll).
 */
static void viogpu_wait_inflight_2d(void) {
    vio_vq_t *vq = &g_gpu.ctrlq;
    u32 start_ms, spins, max_spins, ef;
    int if_en;

    if (!g_gpu.initialized) return;

    if_en = (int)((cpu_get_eflags() & 0x0200u) != 0u);
    max_spins = if_en ? 200000000u : 4000000u;
    start_ms = vmm_GetSystemTime();
    spins = 0u;

    for (;;) {
        u16 need;
        ef = irq_save_disable();
        if (!g_gpu.flush_inflight) {
            irq_restore(ef);
            return;
        }
        need = (u16)(g_gpu.flush_expect_used ? g_gpu.flush_expect_used : 2u);
        if ((u16)(*vq->used_idx_ptr - vq->last_used_idx) >= need) {
            cpu_mb();
            vq->last_used_idx = *vq->used_idx_ptr;
            if (vq->last_used_idx == vq->avail_idx) {
                g_gpu.ctrlq_stale = 0u;
            }
            if (g_gpu.isr_cfg) (void)*g_gpu.isr_cfg;
            g_gpu.flush_inflight = 0u;
            g_gpu.cmd_count += need;
            if (g_gpu.ctrl_busy > 0) g_gpu.ctrl_busy--;
            irq_restore(ef);
            return;
        }
        irq_restore(ef);

        while (g_gpu.flush_inflight) {
            if ((u16)(*vq->used_idx_ptr - vq->last_used_idx) >= need) break;
            cpu_pause();
            spins++;
            if ((spins & 0x3FFu) == 0u) {
                if (spins >= max_spins ||
                    (if_en && (vmm_GetSystemTime() - start_ms) >= 2000u)) {
                    dbg_str("[viogpu9] TIMEOUT waiting for async 2D flush!\r\n");
                    g_gpu.err_count++;
                    ef = irq_save_disable();
                    if (g_gpu.flush_inflight) {
                        vq->last_used_idx = *vq->used_idx_ptr;
                        if (vq->last_used_idx != vq->avail_idx) {
                            g_gpu.ctrlq_stale = 1u;
                        }
                        g_gpu.flush_inflight = 0u;
                        if (g_gpu.ctrl_busy > 0) g_gpu.ctrl_busy--;
                    }
                    irq_restore(ef);
                    return;
                }
            }
        }
    }
}

/*
 * Submit a synchronous command on ctrlq (VQ 0) using cmd_buf (req_len bytes)
 * and receiving up to resp_len bytes into resp_buf.
 * CALLER MUST HOLD ctrl_sync_lock via ctrl_sync_acquire()!
 */
static u32 gpu_ctrl_cmd_locked(u32 req_len, u32 resp_len, u32 timeout_ms) {
    vio_vq_t *vq = &g_gpu.ctrlq;
    u32 start_ms, spins, max_spins, rem, pg, seg_len, ef;
    u16 slot, didx = 0;
    int if_en;
    virtio_gpu_ctrl_hdr_t *resp = (virtio_gpu_ctrl_hdr_t *)g_gpu.resp_buf;

    if (!g_gpu.initialized || req_len == 0 || req_len > DMA_CMD_MAX ||
        resp_len == 0 || resp_len > DMA_RESP_MAX || vq->size < 2u) {
        g_gpu.err_count++;
        return 0;
    }

    /* Prevent ISR from kicking a new async 2D flush while we drain & run sync cmd */
    ef = irq_save_disable();
    g_gpu.sync_waiting++;
    irq_restore(ef);

    viogpu_wait_inflight_2d();
    if (g_gpu.s3d_inflight) {
        (void)viogpu_wait_async3d_locked(1u, 0u, 0u, timeout_ms);
    }

    /* Never reuse live descriptors after a timeout without draining! */
    if (g_gpu.ctrlq_stale || vq->last_used_idx != vq->avail_idx) {
        if (ctrlq_drain_stale(timeout_ms) != 0) {
            g_gpu.err_count++;
            ef = irq_save_disable();
            if (g_gpu.sync_waiting > 0) g_gpu.sync_waiting--;
            irq_restore(ef);
            return 0;
        }
    }

    ef = irq_save_disable();
    g_gpu.ctrl_busy++;
    *vq->avail_flags = VRING_AVAIL_F_NO_INTERRUPT;
    irq_restore(ef);

    k_memset(g_gpu.resp_buf, 0, (resp_len < 64u) ? resp_len : 64u);

    /* Build device-readable descriptors for cmd_buf (coalescing adjacent physical pages) */
    rem = req_len;
    pg = 0;
    while (rem > 0) {
        u32 phys;
        if (pg >= CMD_BUF_PAGES || didx >= vq->size) {
            dbg_str("[viogpu9] ctrlq req descriptor overflow!\r\n");
            g_gpu.err_count++;
            ef = irq_save_disable();
            if (g_gpu.ctrl_busy > 0) g_gpu.ctrl_busy--;
            if (g_gpu.sync_waiting > 0) g_gpu.sync_waiting--;
            irq_restore(ef);
            return 0;
        }
        phys = g_gpu.cmd_pages_phys[pg++];
        seg_len = (rem >= 4096u) ? 4096u : rem;
        rem -= seg_len;
        while (rem > 0 && pg < CMD_BUF_PAGES && g_gpu.cmd_pages_phys[pg] == phys + seg_len) {
            u32 add = (rem >= 4096u) ? 4096u : rem;
            seg_len += add;
            rem -= add;
            pg++;
        }
        vq->desc[didx].addr  = (u64)phys;
        vq->desc[didx].len   = seg_len;
        vq->desc[didx].flags = VRING_DESC_F_NEXT;
        vq->desc[didx].next  = (u16)(didx + 1u);
        didx++;
    }

    /* Build device-writable descriptors for resp_buf */
    rem = resp_len;
    pg = 0;
    while (rem > 0) {
        u32 phys;
        if (pg >= RESP_BUF_PAGES || didx >= vq->size) {
            dbg_str("[viogpu9] ctrlq resp descriptor overflow!\r\n");
            g_gpu.err_count++;
            ef = irq_save_disable();
            if (g_gpu.ctrl_busy > 0) g_gpu.ctrl_busy--;
            if (g_gpu.sync_waiting > 0) g_gpu.sync_waiting--;
            irq_restore(ef);
            return 0;
        }
        phys = g_gpu.resp_pages_phys[pg++];
        seg_len = (rem >= 4096u) ? 4096u : rem;
        rem -= seg_len;
        while (rem > 0 && pg < RESP_BUF_PAGES && g_gpu.resp_pages_phys[pg] == phys + seg_len) {
            u32 add = (rem >= 4096u) ? 4096u : rem;
            seg_len += add;
            rem -= add;
            pg++;
        }
        vq->desc[didx].addr  = (u64)phys;
        vq->desc[didx].len   = seg_len;
        vq->desc[didx].flags = (u16)(VRING_DESC_F_WRITE | ((rem > 0) ? VRING_DESC_F_NEXT : 0u));
        vq->desc[didx].next  = (rem > 0) ? (u16)(didx + 1u) : 0u;
        didx++;
    }

    slot = vq->avail_idx & (vq->size - 1u);
    vq->avail_ring[slot] = 0u;
    cpu_mb();
    vq->avail_idx++;
    *vq->avail_idx_ptr = vq->avail_idx;
    cpu_mb();

    /* Ring MMIO doorbell */
    *vq->notify_addr = vq->index;

    /* Poll used->idx with bounded wall-clock timeout AND secondary spin-count cap */
    if_en = (int)((cpu_get_eflags() & 0x0200u) != 0u);
    max_spins = if_en ? 200000000u : 4000000u;
    start_ms = vmm_GetSystemTime();
    spins = 0;
    while (*vq->used_idx_ptr != vq->avail_idx) {
        cpu_pause();
        spins++;
        if ((spins & 0x3FFu) == 0u) {
            if (spins >= max_spins ||
                (if_en && (vmm_GetSystemTime() - start_ms) >= timeout_ms)) {
                dbg_str("[viogpu9] TIMEOUT on controlq cmd=");
                dbg_hex(((virtio_gpu_ctrl_hdr_t *)g_gpu.cmd_buf)->type);
                dbg_str("\r\n");
                g_gpu.err_count++;
                {
                    u32 ef2 = irq_save_disable();
                    vq->last_used_idx = *vq->used_idx_ptr;
                    if (vq->last_used_idx != vq->avail_idx) {
                        g_gpu.ctrlq_stale = 1u;
                    }
                    if (g_gpu.ctrl_busy > 0) g_gpu.ctrl_busy--;
                    if (g_gpu.sync_waiting > 0) g_gpu.sync_waiting--;
                    irq_restore(ef2);
                }
                return 0;
            }
        }
    }

    cpu_mb();
    vq->last_used_idx = *vq->used_idx_ptr;
    /* Sync ctrlq uses VRING_AVAIL_F_NO_INTERRUPT; never read isr_cfg here! */

    g_gpu.cmd_count++;
    if (resp->type >= 0x1200u) {
        u32 ctype = ((virtio_gpu_ctrl_hdr_t *)g_gpu.cmd_buf)->type;
        if (ctype != VIRTIO_GPU_CMD_SET_SCANOUT_BLOB && ctype != VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB) {
            g_gpu.err_count++;
            dbg_str("[viogpu9] GPU ERR resp="); dbg_hex(resp->type);
            dbg_str(" for cmd="); dbg_hex(ctype);
            dbg_str("\r\n");
        }
    }
    ef = irq_save_disable();
    if (g_gpu.ctrl_busy > 0) g_gpu.ctrl_busy--;
    if (g_gpu.sync_waiting > 0) g_gpu.sync_waiting--;
    /* Kick any 2D dirty rect that accumulated while this sync cmd ran */
    if (g_gpu.irq_enabled && !g_gpu.ctrlq_stale && g_gpu.sync_waiting == 0 && g_gpu.ctrl_busy == 0 &&
        !g_gpu.flush_inflight && g_gpu.pend_valid && g_gpu.fb_res_id != 0 &&
        g_gpu.active_scanout_res == g_gpu.fb_res_id) {
        u32 fx = g_gpu.pend_x0;
        u32 fy = g_gpu.pend_y0;
        u32 fw = (g_gpu.pend_x1 > fx) ? (g_gpu.pend_x1 - fx) : 0u;
        u32 fh = (g_gpu.pend_y1 > fy) ? (g_gpu.pend_y1 - fy) : 0u;
        g_gpu.pend_valid = 0u;
        if (fw > 0 && fh > 0) {
            gpu_kick_async_2d_locked(g_gpu.fb_res_id, fx, fy, fw, fh,
                                     (u64)(fy * g_gpu.scan_stride + fx * 4u));
        }
    }
    irq_restore(ef);
    return resp->type;
}

/*
 * Submit a cursor command on cursorq (VQ 1) using scratch area inside curq's 4 KB page.
 */
static int gpu_cursor_cmd(const virtio_gpu_update_cursor_t *cmd) {
    vio_vq_t *vq = &g_gpu.curq;
    u32 start_ms, spins, max_spins, ef;
    u16 slot;
    int if_en;

    if (!g_gpu.initialized || vq->size == 0) return -1;

    ef = irq_save_disable();
    if (g_gpu.cur_busy) {
        irq_restore(ef);
        return 0; /* IRQ interrupted an in-flight cursor cmd; skip cleanly */
    }
    g_gpu.cur_busy = 1u;
    irq_restore(ef);

    /* P0-6: Never overwrite live desc[0]/CUR_CMD_OFF if a prior cursor cmd timed out */
    if (vq->last_used_idx != vq->avail_idx) {
        if (*vq->used_idx_ptr == vq->avail_idx) {
            cpu_mb();
            vq->last_used_idx = vq->avail_idx;
        } else {
            ef = irq_save_disable();
            g_gpu.cur_busy = 0u;
            irq_restore(ef);
            return -1;
        }
    }

    k_memcpy((void *)(g_gpu.curq_lin + CUR_CMD_OFF), cmd, sizeof(*cmd));

    vq->desc[0].addr  = (u64)(g_gpu.curq_phys + CUR_CMD_OFF);
    vq->desc[0].len   = sizeof(*cmd);
    vq->desc[0].flags = 0u;
    vq->desc[0].next  = 0u;

    slot = vq->avail_idx & (vq->size - 1u);
    vq->avail_ring[slot] = 0u;
    cpu_mb();
    vq->avail_idx++;
    *vq->avail_idx_ptr = vq->avail_idx;
    cpu_mb();

    *vq->notify_addr = vq->index;

    if_en = (int)((cpu_get_eflags() & 0x0200u) != 0u);
    max_spins = if_en ? 50000000u : 2000000u;
    start_ms = vmm_GetSystemTime();
    spins = 0;
    while (*vq->used_idx_ptr != vq->avail_idx) {
        cpu_pause();
        spins++;
        if ((spins & 0x3FFu) == 0u) {
            if (spins >= max_spins ||
                (if_en && (vmm_GetSystemTime() - start_ms) >= 500u)) {
                ef = irq_save_disable();
                vq->last_used_idx = *vq->used_idx_ptr;
                g_gpu.cur_busy = 0u;
                irq_restore(ef);
                return -1;
            }
        }
    }
    cpu_mb();
    vq->last_used_idx = *vq->used_idx_ptr;
    /* P1-1: Never read shared read-to-clear isr_cfg here (curq uses NO_INTERRUPT)! */
    ef = irq_save_disable();
    g_gpu.cur_busy = 0u;
    irq_restore(ef);
    return 0;
}

/* ============================================================================
 * VirtIO-GPU Protocol Commands (2D, Backing SG, Cursor, VirGL 3D)
 * ============================================================================ */
static u32 gpu_get_display_info(void) {
    virtio_gpu_ctrl_hdr_t *req;
    virtio_gpu_resp_display_info_t *resp;
    u32 rtype, w = 1024u, h = 768u, en = 0u;

    if (!ctrl_sync_acquire()) return 0;
    req  = (virtio_gpu_ctrl_hdr_t *)g_gpu.cmd_buf;
    resp = (virtio_gpu_resp_display_info_t *)g_gpu.resp_buf;

    k_memset(req, 0, sizeof(*req));
    req->type = VIRTIO_GPU_CMD_GET_DISPLAY_INFO;

    rtype = gpu_ctrl_cmd_locked(sizeof(*req), sizeof(*resp), 2000u);
    if (rtype == VIRTIO_GPU_RESP_OK_DISPLAY_INFO) {
        en = resp->pmodes[0].enabled;
        if (en && resp->pmodes[0].r.width > 0 && resp->pmodes[0].r.height > 0) {
            w = resp->pmodes[0].r.width;
            h = resp->pmodes[0].r.height;
        }
    }
    ctrl_sync_release();

    if (rtype == VIRTIO_GPU_RESP_OK_DISPLAY_INFO) {
        g_gpu.display_w = w;
        g_gpu.display_h = h;
        dbg_str("[viogpu9] Display0: ");
        dbg_dec(g_gpu.display_w); dbg_char('x'); dbg_dec(g_gpu.display_h);
        dbg_str(" enabled="); dbg_dec(en);
        dbg_str("\r\n");
    }
    return rtype;
}

static u32 gpu_resource_create_2d(u32 res_id, u32 format, u32 w, u32 h) {
    virtio_gpu_resource_create_2d_t *req;
    u32 rtype;
    if (!ctrl_sync_acquire()) return 0;
    req = (virtio_gpu_resource_create_2d_t *)g_gpu.cmd_buf;
    k_memset(req, 0, sizeof(*req));
    req->hdr.type    = VIRTIO_GPU_CMD_RESOURCE_CREATE_2D;
    req->resource_id = res_id;
    req->format      = format;
    req->width       = w;
    req->height      = h;
    rtype = gpu_ctrl_cmd_locked(sizeof(*req), sizeof(virtio_gpu_ctrl_hdr_t), 2000u);
    ctrl_sync_release();
    return rtype;
}

static u32 gpu_resource_unref(u32 res_id) {
    virtio_gpu_resource_unref_t *req;
    u32 rtype;
    if (!ctrl_sync_acquire()) return 0;
    req = (virtio_gpu_resource_unref_t *)g_gpu.cmd_buf;
    k_memset(req, 0, sizeof(*req));
    req->hdr.type    = VIRTIO_GPU_CMD_RESOURCE_UNREF;
    req->resource_id = res_id;
    rtype = gpu_ctrl_cmd_locked(sizeof(*req), sizeof(virtio_gpu_ctrl_hdr_t), 2000u);
    ctrl_sync_release();
    return rtype;
}

static u32 gpu_resource_detach_backing(u32 res_id) {
    virtio_gpu_resource_detach_backing_t *req;
    u32 rtype;
    if (!ctrl_sync_acquire()) return 0;
    req = (virtio_gpu_resource_detach_backing_t *)g_gpu.cmd_buf;
    k_memset(req, 0, sizeof(*req));
    req->hdr.type    = VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING;
    req->resource_id = res_id;
    rtype = gpu_ctrl_cmd_locked(sizeof(*req), sizeof(virtio_gpu_ctrl_hdr_t), 2000u);
    ctrl_sync_release();
    return rtype;
}

static u32 gpu_ctx_destroy(u32 ctx_id) {
    virtio_gpu_ctx_destroy_t *req;
    u32 rtype;
    if (!ctrl_sync_acquire()) return 0;
    req = (virtio_gpu_ctx_destroy_t *)g_gpu.cmd_buf;
    k_memset(req, 0, sizeof(*req));
    req->hdr.type   = VIRTIO_GPU_CMD_CTX_DESTROY;
    req->hdr.ctx_id = ctx_id;
    rtype = gpu_ctrl_cmd_locked(sizeof(*req), sizeof(virtio_gpu_ctrl_hdr_t), 2000u);
    ctrl_sync_release();
    return rtype;
}

/*
 * Build coalesced physical SG table via _CopyPageTable and attach to res_id.
 */
static u32 gpu_attach_backing_linear(u32 res_id, u32 lin_addr, u32 size_bytes) {
    virtio_gpu_resource_attach_backing_t *req;
    virtio_gpu_mem_entry_t *entries;
    u32 max_entries, total_pages, lin_pg, done_pages, nr_entries, remaining_bytes;
    u32 rtype;

    if (size_bytes == 0u || size_bytes > 0xFFFFF000UL || lin_addr == 0u) return 0;
    if (!ctrl_sync_acquire()) return 0;

    req = (virtio_gpu_resource_attach_backing_t *)g_gpu.cmd_buf;
    entries = (virtio_gpu_mem_entry_t *)(g_gpu.cmd_buf + sizeof(*req));
    max_entries = (DMA_CMD_MAX - sizeof(*req)) / sizeof(virtio_gpu_mem_entry_t);
    total_pages = (size_bytes + 4095u) >> 12;
    lin_pg = lin_addr >> 12;
    done_pages = 0u;
    nr_entries = 0u;
    remaining_bytes = size_bytes;

    while (done_pages < total_pages) {
        u32 chunk = total_pages - done_pages;
        u32 i;
        if (chunk > 64u) chunk = 64u;
        if (!vmm_CopyPageTable(lin_pg + done_pages, chunk, g_pte_scratch, 0)) {
            ctrl_sync_release();
            dbg_str("[viogpu9] _CopyPageTable failed!\r\n");
            return 0;
        }
        for (i = 0; i < chunk; i++) {
            u32 pte = g_pte_scratch[i];
            u32 phys = pte & 0xFFFFF000UL;
            u32 seg_len = (remaining_bytes >= 4096u) ? 4096u : remaining_bytes;
            if ((pte & 1u) == 0u) {
                ctrl_sync_release();
                dbg_str("[viogpu9] Page not present in attach_backing!\r\n");
                return 0;
            }
            if (nr_entries > 0 &&
                (u32)entries[nr_entries - 1u].addr + entries[nr_entries - 1u].length == phys) {
                entries[nr_entries - 1u].length += seg_len;
            } else {
                if (nr_entries >= max_entries) {
                    ctrl_sync_release();
                    dbg_str("[viogpu9] SG table overflow in attach_backing!\r\n");
                    return 0;
                }
                entries[nr_entries].addr    = (u64)phys;
                entries[nr_entries].length  = seg_len;
                entries[nr_entries].padding = 0;
                nr_entries++;
            }
            remaining_bytes -= seg_len;
        }
        done_pages += chunk;
    }

    k_memset(req, 0, sizeof(*req));
    req->hdr.type    = VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;
    req->resource_id = res_id;
    req->nr_entries  = nr_entries;

    rtype = gpu_ctrl_cmd_locked(sizeof(*req) + nr_entries * sizeof(virtio_gpu_mem_entry_t),
                                sizeof(virtio_gpu_ctrl_hdr_t), 2000u);
    ctrl_sync_release();
    return rtype;
}

/*
 * Create a Zero-Copy Guest-RAM Blob Resource (VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB)
 * backed directly by Linux udmabuf on the host -> 0 pixel copies on 2D flush!
 * Returns VIRTIO_GPU_RESP_OK_NODATA on success, or 0 if SG count exceeds udmabuf limit.
 */
static u32 gpu_resource_create_blob_guest(u32 res_id, u32 lin_addr, u32 size_bytes, u32 *out_nrent) {
    virtio_gpu_resource_create_blob_t *req;
    virtio_gpu_mem_entry_t *entries;
    u32 max_entries, aligned_sz, total_pages, lin_pg, done_pages, nr_entries;
    u32 rtype;

    if (size_bytes == 0u || size_bytes > 0xFFFFF000UL || lin_addr == 0u) return 0;
    if (!ctrl_sync_acquire()) return 0;

    req = (virtio_gpu_resource_create_blob_t *)g_gpu.cmd_buf;
    entries = (virtio_gpu_mem_entry_t *)(g_gpu.cmd_buf + sizeof(*req));
    max_entries = (DMA_CMD_MAX - sizeof(*req)) / sizeof(virtio_gpu_mem_entry_t);
    /* P1-7: Linux udmabuf requires page-aligned SG lengths & blob size */
    aligned_sz = (size_bytes + 4095u) & ~4095u;
    total_pages = aligned_sz >> 12;
    lin_pg = lin_addr >> 12;
    done_pages = 0u;
    nr_entries = 0u;

    if (max_entries > 1024u) max_entries = 1024u; /* Linux udmabuf default list_limit */

    while (done_pages < total_pages) {
        u32 chunk = total_pages - done_pages;
        u32 i;
        if (chunk > 64u) chunk = 64u;
        if (!vmm_CopyPageTable(lin_pg + done_pages, chunk, g_pte_scratch, 0)) {
            ctrl_sync_release();
            return 0;
        }
        for (i = 0; i < chunk; i++) {
            u32 pte = g_pte_scratch[i];
            u32 phys = pte & 0xFFFFF000UL;
            if ((pte & 1u) == 0u) {
                ctrl_sync_release();
                return 0;
            }
            if (nr_entries > 0 &&
                (u32)entries[nr_entries - 1u].addr + entries[nr_entries - 1u].length == phys) {
                entries[nr_entries - 1u].length += 4096u;
            } else {
                if (nr_entries >= max_entries) {
                    ctrl_sync_release();
                    dbg_str("[viogpu9] Blob SG entries > 1024 -> classic 2D fallback\r\n");
                    return 0;
                }
                entries[nr_entries].addr    = (u64)phys;
                entries[nr_entries].length  = 4096u;
                entries[nr_entries].padding = 0;
                nr_entries++;
            }
        }
        done_pages += chunk;
    }

    if (out_nrent) *out_nrent = nr_entries;

    k_memset(req, 0, sizeof(*req));
    req->hdr.type    = VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB;
    req->resource_id = res_id;
    req->blob_mem    = VIRTIO_GPU_BLOB_MEM_GUEST;
    req->blob_flags  = 0u;
    req->nr_entries  = nr_entries;
    req->blob_id     = 0ULL;
    req->size        = (u64)aligned_sz;

    rtype = gpu_ctrl_cmd_locked(sizeof(*req) + nr_entries * sizeof(virtio_gpu_mem_entry_t),
                                sizeof(virtio_gpu_ctrl_hdr_t), 2000u);
    ctrl_sync_release();
    return rtype;
}

static u32 gpu_set_scanout_blob(u32 scanout_id, u32 res_id, u32 w, u32 h, u32 stride, u32 format) {
    virtio_gpu_set_scanout_blob_t *req;
    u32 rtype;
    if (!ctrl_sync_acquire()) return 0;
    req = (virtio_gpu_set_scanout_blob_t *)g_gpu.cmd_buf;
    k_memset(req, 0, sizeof(*req));
    req->hdr.type    = VIRTIO_GPU_CMD_SET_SCANOUT_BLOB;
    req->r.x         = 0u;
    req->r.y         = 0u;
    req->r.width     = w;
    req->r.height    = h;
    req->scanout_id  = scanout_id;
    req->resource_id = res_id;
    req->width       = w;
    req->height      = h;
    req->format      = format;
    req->strides[0]  = stride;
    req->offsets[0]  = 0u;
    rtype = gpu_ctrl_cmd_locked(sizeof(*req), sizeof(virtio_gpu_ctrl_hdr_t), 2000u);
    ctrl_sync_release();
    return rtype;
}

static u32 gpu_set_scanout(u32 scanout_id, u32 res_id, u32 x, u32 y, u32 w, u32 h) {
    virtio_gpu_set_scanout_t *req;
    u32 rtype;
    if (!ctrl_sync_acquire()) return 0;
    req = (virtio_gpu_set_scanout_t *)g_gpu.cmd_buf;
    k_memset(req, 0, sizeof(*req));
    req->hdr.type    = VIRTIO_GPU_CMD_SET_SCANOUT;
    req->r.x         = x;
    req->r.y         = y;
    req->r.width     = w;
    req->r.height    = h;
    req->scanout_id  = scanout_id;
    req->resource_id = res_id;
    rtype = gpu_ctrl_cmd_locked(sizeof(*req), sizeof(virtio_gpu_ctrl_hdr_t), 2000u);
    ctrl_sync_release();
    return rtype;
}

static u32 gpu_transfer_to_host_2d(u32 res_id, u32 x, u32 y, u32 w, u32 h, u64 offset) {
    virtio_gpu_transfer_to_host_2d_t *req;
    u32 rtype;
    if (!ctrl_sync_acquire()) return 0;
    req = (virtio_gpu_transfer_to_host_2d_t *)g_gpu.cmd_buf;
    k_memset(req, 0, sizeof(*req));
    req->hdr.type    = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    req->r.x         = x;
    req->r.y         = y;
    req->r.width     = w;
    req->r.height    = h;
    req->offset      = offset;
    req->resource_id = res_id;
    rtype = gpu_ctrl_cmd_locked(sizeof(*req), sizeof(virtio_gpu_ctrl_hdr_t), 2000u);
    ctrl_sync_release();
    return rtype;
}

static u32 gpu_resource_flush(u32 res_id, u32 x, u32 y, u32 w, u32 h) {
    virtio_gpu_resource_flush_t *req;
    u32 rtype;
    if (!ctrl_sync_acquire()) return 0;
    req = (virtio_gpu_resource_flush_t *)g_gpu.cmd_buf;
    k_memset(req, 0, sizeof(*req));
    req->hdr.type    = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
    req->r.x         = x;
    req->r.y         = y;
    req->r.width     = w;
    req->r.height    = h;
    req->resource_id = res_id;
    rtype = gpu_ctrl_cmd_locked(sizeof(*req), sizeof(virtio_gpu_ctrl_hdr_t), 2000u);
    ctrl_sync_release();
    return rtype;
}

/*
 * Non-blocking single-kick pipelined TRANSFER_TO_HOST_2D + RESOURCE_FLUSH
 * on controlq (VQ 0) using dedicated DMA slice at curq + ASYNC2D_CMD_OFF.
 * MUST be called with interrupts disabled (CLI), ctrl_busy == 0, flush_inflight == 0,
 * and !ctrlq_stale. Note: 8/16-bpp conversion is performed eagerly outside CLI/ISR!
 */
static void gpu_kick_async_2d_locked(u32 res_id, u32 x, u32 y, u32 w, u32 h, u64 offset) {
    vio_vq_t *vq = &g_gpu.ctrlq;
    virtio_gpu_transfer_to_host_2d_t *xfer =
        (virtio_gpu_transfer_to_host_2d_t *)(g_gpu.curq_lin + ASYNC2D_CMD_OFF);
    virtio_gpu_resource_flush_t *flsh =
        (virtio_gpu_resource_flush_t *)(g_gpu.curq_lin + ASYNC2D_CMD_OFF + 64u);
    virtio_gpu_ctrl_hdr_t *r0 =
        (virtio_gpu_ctrl_hdr_t *)(g_gpu.curq_lin + ASYNC2D_RESP_OFF);
    virtio_gpu_ctrl_hdr_t *r1 =
        (virtio_gpu_ctrl_hdr_t *)(g_gpu.curq_lin + ASYNC2D_RESP_OFF + 64u);
    u32 cmd_phys  = g_gpu.curq_phys + ASYNC2D_CMD_OFF;
    u32 resp_phys = g_gpu.curq_phys + ASYNC2D_RESP_OFF;
    u16 s0, s1;

    if (g_gpu.ctrlq_stale || vq->last_used_idx != vq->avail_idx || vq->size < 4u) {
        return;
    }

    k_memset(flsh, 0, sizeof(*flsh));
    flsh->hdr.type    = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
    flsh->r.x         = x;
    flsh->r.y         = y;
    flsh->r.width     = w;
    flsh->r.height    = h;
    flsh->resource_id = res_id;
    r1->type = 0u;

    /* Zero-Copy Blob Scanout fast path: ZERO TRANSFER_TO_HOST_2D pixel copy! */
    if (g_gpu.scanout_is_blob) {
        vq->desc[0].addr  = (u64)(cmd_phys + 64u);
        vq->desc[0].len   = sizeof(*flsh);
        vq->desc[0].flags = VRING_DESC_F_NEXT;
        vq->desc[0].next  = 1u;

        vq->desc[1].addr  = (u64)(resp_phys + 64u);
        vq->desc[1].len   = sizeof(*r1);
        vq->desc[1].flags = VRING_DESC_F_WRITE;
        vq->desc[1].next  = 0u;

        *vq->avail_flags = 0u;
        s0 = vq->avail_idx & (vq->size - 1u);
        vq->avail_ring[s0] = 0u;
        cpu_mb();
        vq->avail_idx = (u16)(vq->avail_idx + 1u);
        *vq->avail_idx_ptr = vq->avail_idx;
        cpu_mb();

        g_gpu.flush_expect_used = 1u;
        g_gpu.flush_inflight = 1u;
        g_gpu.ctrl_busy++;
        g_gpu.flushes_sent++;
        g_gpu.async_kicks++;

        *vq->notify_addr = vq->index;
        return;
    }

    k_memset(xfer, 0, sizeof(*xfer));
    xfer->hdr.type    = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    xfer->r.x         = x;
    xfer->r.y         = y;
    xfer->r.width     = w;
    xfer->r.height    = h;
    xfer->offset      = offset;
    xfer->resource_id = res_id;
    r0->type = 0u;

    /* Chain 0: TRANSFER_TO_HOST_2D (desc 0 -> desc 1) */
    vq->desc[0].addr  = (u64)cmd_phys;
    vq->desc[0].len   = sizeof(*xfer);
    vq->desc[0].flags = VRING_DESC_F_NEXT;
    vq->desc[0].next  = 1u;

    vq->desc[1].addr  = (u64)resp_phys;
    vq->desc[1].len   = sizeof(*r0);
    vq->desc[1].flags = VRING_DESC_F_WRITE;
    vq->desc[1].next  = 0u;

    /* Chain 1: RESOURCE_FLUSH (desc 2 -> desc 3) */
    vq->desc[2].addr  = (u64)(cmd_phys + 64u);
    vq->desc[2].len   = sizeof(*flsh);
    vq->desc[2].flags = VRING_DESC_F_NEXT;
    vq->desc[2].next  = 3u;

    vq->desc[3].addr  = (u64)(resp_phys + 64u);
    vq->desc[3].len   = sizeof(*r1);
    vq->desc[3].flags = VRING_DESC_F_WRITE;
    vq->desc[3].next  = 0u;

    /* Enable completion IRQ on controlq before ringing doorbell */
    *vq->avail_flags = 0u;

    s0 = vq->avail_idx & (vq->size - 1u);
    s1 = (vq->avail_idx + 1u) & (vq->size - 1u);
    vq->avail_ring[s0] = 0u;
    vq->avail_ring[s1] = 2u;
    cpu_mb();
    vq->avail_idx = (u16)(vq->avail_idx + 2u);
    *vq->avail_idx_ptr = vq->avail_idx;
    cpu_mb();

    g_gpu.flush_expect_used = 2u;
    g_gpu.flush_inflight = 1u;
    g_gpu.ctrl_busy++;
    g_gpu.flushes_sent++;
    g_gpu.async_kicks++;

    /* ONE single MMIO doorbell kick — return immediately to Win98 GDI! */
    *vq->notify_addr = vq->index;
}

/*
 * Synchronous single-kick fallback (used only if VPICD IRQ virtualization fails).
 */
static int gpu_transfer_and_flush_2d(u32 res_id, u32 x, u32 y, u32 w, u32 h, u64 offset) {
    vio_vq_t *vq = &g_gpu.ctrlq;
    virtio_gpu_transfer_to_host_2d_t *xfer =
        (virtio_gpu_transfer_to_host_2d_t *)(g_gpu.curq_lin + ASYNC2D_CMD_OFF);
    virtio_gpu_resource_flush_t *flsh =
        (virtio_gpu_resource_flush_t *)(g_gpu.curq_lin + ASYNC2D_CMD_OFF + 64u);
    virtio_gpu_ctrl_hdr_t *r0 =
        (virtio_gpu_ctrl_hdr_t *)(g_gpu.curq_lin + ASYNC2D_RESP_OFF);
    virtio_gpu_ctrl_hdr_t *r1 =
        (virtio_gpu_ctrl_hdr_t *)(g_gpu.curq_lin + ASYNC2D_RESP_OFF + 64u);
    u32 cmd_p0, resp_p0, start_ms, spins, max_spins, ef;
    u16 s0, s1;
    int if_en, ok;

    if (!g_gpu.initialized || vq->size < 4u) return -1;
    if (g_gpu.scanout_is_blob) {
        return (gpu_resource_flush(res_id, x, y, w, h) == VIRTIO_GPU_RESP_OK_NODATA) ? 0 : -1;
    }

    if (!ctrl_sync_acquire()) return -1;
    if (g_gpu.s3d_inflight) {
        (void)viogpu_wait_async3d_locked(1u, 0u, 0u, 2000u);
    }

    if (g_gpu.ctrlq_stale || vq->last_used_idx != vq->avail_idx) {
        if (ctrlq_drain_stale(2000u) != 0) {
            ctrl_sync_release();
            return -1;
        }
    }

    ef = irq_save_disable();
    g_gpu.ctrl_busy++;
    *vq->avail_flags = VRING_AVAIL_F_NO_INTERRUPT;
    irq_restore(ef);

    k_memset(xfer, 0, sizeof(*xfer));
    xfer->hdr.type    = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    xfer->r.x         = x;
    xfer->r.y         = y;
    xfer->r.width     = w;
    xfer->r.height    = h;
    xfer->offset      = offset;
    xfer->resource_id = res_id;

    k_memset(flsh, 0, sizeof(*flsh));
    flsh->hdr.type    = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
    flsh->r.x         = x;
    flsh->r.y         = y;
    flsh->r.width     = w;
    flsh->r.height    = h;
    flsh->resource_id = res_id;

    r0->type = 0u;
    r1->type = 0u;

    cmd_p0  = g_gpu.curq_phys + ASYNC2D_CMD_OFF;
    resp_p0 = g_gpu.curq_phys + ASYNC2D_RESP_OFF;

    vq->desc[0].addr  = (u64)cmd_p0;
    vq->desc[0].len   = sizeof(*xfer);
    vq->desc[0].flags = VRING_DESC_F_NEXT;
    vq->desc[0].next  = 1u;

    vq->desc[1].addr  = (u64)resp_p0;
    vq->desc[1].len   = sizeof(*r0);
    vq->desc[1].flags = VRING_DESC_F_WRITE;
    vq->desc[1].next  = 0u;

    vq->desc[2].addr  = (u64)(cmd_p0 + 64u);
    vq->desc[2].len   = sizeof(*flsh);
    vq->desc[2].flags = VRING_DESC_F_NEXT;
    vq->desc[2].next  = 3u;

    vq->desc[3].addr  = (u64)(resp_p0 + 64u);
    vq->desc[3].len   = sizeof(*r1);
    vq->desc[3].flags = VRING_DESC_F_WRITE;
    vq->desc[3].next  = 0u;

    s0 = vq->avail_idx & (vq->size - 1u);
    s1 = (vq->avail_idx + 1u) & (vq->size - 1u);
    vq->avail_ring[s0] = 0u;
    vq->avail_ring[s1] = 2u;
    cpu_mb();
    vq->avail_idx = (u16)(vq->avail_idx + 2u);
    *vq->avail_idx_ptr = vq->avail_idx;
    cpu_mb();

    *vq->notify_addr = vq->index;

    if_en = (int)((cpu_get_eflags() & 0x0200u) != 0u);
    max_spins = if_en ? 200000000u : 4000000u;
    start_ms = vmm_GetSystemTime();
    spins = 0u;
    while (*vq->used_idx_ptr != vq->avail_idx) {
        cpu_pause();
        spins++;
        if ((spins & 0x3FFu) == 0u) {
            if (spins >= max_spins ||
                (if_en && (vmm_GetSystemTime() - start_ms) >= 2000u)) {
                dbg_str("[viogpu9] TIMEOUT on batched 2D transfer+flush\r\n");
                g_gpu.err_count++;
                ef = irq_save_disable();
                vq->last_used_idx = *vq->used_idx_ptr;
                if (vq->last_used_idx != vq->avail_idx) {
                    g_gpu.ctrlq_stale = 1u;
                }
                if (g_gpu.ctrl_busy > 0) g_gpu.ctrl_busy--;
                irq_restore(ef);
                ctrl_sync_release();
                return -1;
            }
        }
    }

    cpu_mb();
    vq->last_used_idx = *vq->used_idx_ptr;
    if (g_gpu.isr_cfg) (void)*g_gpu.isr_cfg;
    g_gpu.cmd_count += 2u;
    ok = (r0->type == VIRTIO_GPU_RESP_OK_NODATA && r1->type == VIRTIO_GPU_RESP_OK_NODATA) ? 0 : -1;

    ef = irq_save_disable();
    if (g_gpu.ctrl_busy > 0) g_gpu.ctrl_busy--;
    irq_restore(ef);
    ctrl_sync_release();

    return ok;
}

/*
 * VPICD Shared PCI Hardware Interrupt Handler (called with CLI from vxdentry.asm).
 * Returns 1 if serviced (CLC), 0 if not our device (STC -> chain to vionet9!).
 */
int __cdecl viogpu_on_hw_irq(u32 irq_handle) {
    vio_vq_t *vq = &g_gpu.ctrlq;
    u8 isr;

    if (!g_gpu.initialized || !g_gpu.isr_cfg) return 0;

    /* Reading VirtIO PCI ISR status clears the device interrupt latch */
    isr = *g_gpu.isr_cfg;
    if ((isr & 0x03u) == 0u) {
        return 0; /* Not ours — chain to next shared IRQ handler (e.g. vionet9) */
    }

    g_gpu.irq_count++;

    if (g_gpu.ctrlq_stale && *vq->used_idx_ptr == vq->avail_idx) {
        cpu_mb();
        vq->last_used_idx = vq->avail_idx;
        g_gpu.ctrlq_stale = 0u;
    }

    if (g_gpu.flush_inflight) {
        u16 need = (u16)(g_gpu.flush_expect_used ? g_gpu.flush_expect_used : 2u);
        if ((u16)(*vq->used_idx_ptr - vq->last_used_idx) >= need) {
            cpu_mb();
            vq->last_used_idx = *vq->used_idx_ptr;
            if (vq->last_used_idx == vq->avail_idx) {
                g_gpu.ctrlq_stale = 0u;
            }
            g_gpu.flush_inflight = 0u;
            g_gpu.cmd_count += need;
            if (g_gpu.ctrl_busy > 0) g_gpu.ctrl_busy--;

            /* Immediately drain any merged dirty rects that arrived while in flight! */
            if (!g_gpu.ctrlq_stale && !g_gpu.sync_waiting && g_gpu.ctrl_busy == 0 &&
                g_gpu.pend_valid && g_gpu.fb_res_id != 0 &&
                g_gpu.active_scanout_res == g_gpu.fb_res_id) {
                u32 fx = g_gpu.pend_x0;
                u32 fy = g_gpu.pend_y0;
                u32 fw = (g_gpu.pend_x1 > fx) ? (g_gpu.pend_x1 - fx) : 0u;
                u32 fh = (g_gpu.pend_y1 > fy) ? (g_gpu.pend_y1 - fy) : 0u;
                g_gpu.pend_valid = 0u;
                if (fw > 0 && fh > 0) {
                    g_gpu.async_irq_drains++;
                    gpu_kick_async_2d_locked(g_gpu.fb_res_id, fx, fy, fw, fh,
                                             (u64)(fy * g_gpu.scan_stride + fx * 4u));
                }
            }
        }
    }

    vpicd_PhysEOI(irq_handle);
    return 1;
}

/* ============================================================================
 * High-Level 2D Mode Management, Coalesced Flush Batching & Hardware Cursor
 * ============================================================================ */
static void viogpu_cancel_flush_timer(void) {
    u32 ef, h;
    ef = irq_save_disable();
    h = g_gpu.flush_timer_handle;
    g_gpu.flush_timer_handle = 0;
    irq_restore(ef);
    if (h != 0 && vmm_GetVmmReenterCount() == 0u) {
        vmm_CancelTimeOut(h);
    }
}

static void viogpu_arm_flush_timer(u32 delay_ms) {
    u32 ef, h;
    if (delay_ms < 1u) delay_ms = 1u;
    if (delay_ms > 16u) delay_ms = 16u;
    if (vmm_GetVmmReenterCount() != 0u) return;

    ef = irq_save_disable();
    if (g_gpu.flush_timer_handle != 0 ||
        (!((g_gpu.pend_valid && g_gpu.fb_res_id != 0)) &&
         !g_gpu.cursor_dirty && !g_gpu.s3d_pend_flush)) {
        irq_restore(ef);
        return;
    }
    irq_restore(ef);

    h = vmm_SetGlobalTimeOut(delay_ms, 0u, (u32)viogpu_flush_timer_cb);
    if (h != 0) {
        ef = irq_save_disable();
        if (g_gpu.flush_timer_handle == 0 &&
            ((g_gpu.pend_valid && g_gpu.fb_res_id != 0) ||
             g_gpu.cursor_dirty || g_gpu.s3d_pend_flush)) {
            g_gpu.flush_timer_handle = h;
            h = 0;
        }
        irq_restore(ef);
        if (h != 0 && vmm_GetVmmReenterCount() == 0u) {
            vmm_CancelTimeOut(h);
        }
    }
}

static void viogpu_destroy_scanout_2d(void) {
    u32 ef;
    viogpu_cancel_flush_timer();
    ef = irq_save_disable();
    g_gpu.pend_valid = 0;
    irq_restore(ef);
    viogpu_wait_inflight_2d();
    viogpu_wait_inflight_3d();

    if (g_gpu.fb_res_id != 0) {
        gpu_set_scanout(0, 0, 0, 0, 0, 0);
        if (!g_gpu.scanout_is_blob) {
            gpu_resource_detach_backing(g_gpu.fb_res_id);
        }
        gpu_resource_unref(g_gpu.fb_res_id);
        g_gpu.fb_res_id = 0;
        g_gpu.scanout_is_blob = 0u;
    }
    if (g_gpu.scan_lin != 0 && g_gpu.scan_lin != g_gpu.fb_lin) {
        free_shared_pages(g_gpu.scan_lin);
    }
    g_gpu.scan_lin = 0;
    g_gpu.scan_stride = 0;
    g_gpu.scan_size = 0;
    if (g_gpu.fb_lin != 0) {
        free_shared_pages(g_gpu.fb_lin);
        g_gpu.fb_lin = 0;
    }
    g_gpu.fb_size = 0;
    g_gpu.cur_w = 0;
    g_gpu.cur_h = 0;
    g_gpu.cur_bpp = 0;
    g_gpu.cur_stride = 0;
    g_gpu.active_scanout_res = 0;
    g_gpu.active_scanout_x = 0;
    g_gpu.active_scanout_y = 0;
    g_gpu.active_scanout_w = 0;
    g_gpu.active_scanout_h = 0;
    g_gpu.flags &= ~VIOGPU_FLAG_SCANOUT_ACTIVE;
}

static int viogpu_ensure_lut565(void) {
    u32 i;
    if (g_gpu.lut565) return 0;
    g_gpu.lut565 = (u32 *)alloc_shared_pages(65536u * 4u);
    if (!g_gpu.lut565) return -1;
    for (i = 0; i < 65536u; i++) {
        u32 r = ((i >> 11) & 0x1Fu);
        u32 g = ((i >>  5) & 0x3Fu);
        u32 b = ( i        & 0x1Fu);
        r = (r << 3) | (r >> 2);
        g = (g << 2) | (g >> 4);
        b = (b << 3) | (b >> 2);
        g_gpu.lut565[i] = (r << 16) | (g << 8) | b;
    }
    return 0;
}

static int viogpu_ensure_pal8(void) {
    static const u32 std10_lo[10] = {
        0x000000, 0x800000, 0x008000, 0x808000, 0x000080,
        0x800080, 0x008080, 0xC0C0C0, 0xC0DCC0, 0xA6CAF0
    };
    static const u32 std10_hi[10] = {
        0xFFFBF0, 0xA0A0A4, 0x808080, 0xFF0000, 0x00FF00,
        0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF
    };
    u32 i;
    if (g_gpu.pal8) return 0;
    g_gpu.pal8 = (u32 *)alloc_shared_pages(4096u);
    if (!g_gpu.pal8) return -1;
    for (i = 0; i < 256u; i++) {
        u32 r = ((i >> 5) & 7u) * 255u / 7u;
        u32 g = ((i >> 2) & 7u) * 255u / 7u;
        u32 b = ( i       & 3u) * 85u;
        g_gpu.pal8[i] = (r << 16) | (g << 8) | b;
    }
    for (i = 0; i < 10u; i++) {
        g_gpu.pal8[i] = std10_lo[i];
        g_gpu.pal8[246u + i] = std10_hi[i];
    }
    return 0;
}

static void viogpu_convert_rect_to_scan32(u32 fx, u32 fy, u32 fw, u32 fh) {
    u32 y, x;
    if (g_gpu.cur_bpp == 32u || !g_gpu.fb_lin || !g_gpu.scan_lin || fw == 0 || fh == 0) return;
    if (fx >= g_gpu.cur_w || fy >= g_gpu.cur_h) return;
    if (fx + fw > g_gpu.cur_w) fw = g_gpu.cur_w - fx;
    if (fy + fh > g_gpu.cur_h) fh = g_gpu.cur_h - fy;

    if (g_gpu.cur_bpp == 16u && g_gpu.lut565) {
        const u32 *lut = g_gpu.lut565;
        for (y = 0; y < fh; y++) {
            const u16 *src = (const u16 *)(g_gpu.fb_lin + (fy + y) * g_gpu.cur_stride) + fx;
            u32 *dst = (u32 *)(g_gpu.scan_lin + (fy + y) * g_gpu.scan_stride) + fx;
            for (x = 0; x < fw; x++) dst[x] = lut[src[x]];
        }
    } else if (g_gpu.cur_bpp == 8u && g_gpu.pal8) {
        const u32 *pal = g_gpu.pal8;
        for (y = 0; y < fh; y++) {
            const u8 *src = (const u8 *)(g_gpu.fb_lin + (fy + y) * g_gpu.cur_stride) + fx;
            u32 *dst = (u32 *)(g_gpu.scan_lin + (fy + y) * g_gpu.scan_stride) + fx;
            for (x = 0; x < fw; x++) dst[x] = pal[src[x]];
        }
    }
}

static int viogpu_ensure_cursor_res(void);
static void viogpu_drain_pending_cursor(void);

static u32 viogpu_restore_fb_scanout(void) {
    u32 r, ef;
    if (g_gpu.fb_res_id == 0) return VIRTIO_GPU_RESP_OK_NODATA;
    if (g_gpu.scanout_is_blob) {
        r = gpu_set_scanout_blob(0u, g_gpu.fb_res_id, g_gpu.cur_w, g_gpu.cur_h,
                                 g_gpu.scan_stride, VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM);
    } else {
        r = gpu_set_scanout(0u, g_gpu.fb_res_id, 0u, 0u, g_gpu.cur_w, g_gpu.cur_h);
    }
    if (r == VIRTIO_GPU_RESP_OK_NODATA) {
        ef = irq_save_disable();
        g_gpu.active_scanout_res = g_gpu.fb_res_id;
        g_gpu.active_scanout_x   = 0u;
        g_gpu.active_scanout_y   = 0u;
        g_gpu.active_scanout_w   = g_gpu.cur_w;
        g_gpu.active_scanout_h   = g_gpu.cur_h;
        g_gpu.s3d_pend_flush     = 0u;
        irq_restore(ef);
    }
    return r;
}

static int viogpu_set_mode(u32 w, u32 h, u32 bpp) {
    u32 guest_stride, guest_sz, scan_stride, scan_sz;
    u32 guest_lin, scan_lin, res_id, r;

    if (!g_gpu.initialized) return -1;
    if (w < 320u || w > 3840u || h < 200u || h > 2160u) return -1;
    if (bpp != 8u && bpp != 16u && bpp != 32u) bpp = 32u;

    /* Fast path: already in exact requested mode */
    if (g_gpu.fb_res_id != 0 && g_gpu.cur_w == w && g_gpu.cur_h == h && g_gpu.cur_bpp == bpp) {
        if (g_gpu.active_scanout_res != g_gpu.fb_res_id) {
            viogpu_restore_fb_scanout();
        }
        return 0;
    }

    viogpu_destroy_scanout_2d();

    if (bpp == 16u && viogpu_ensure_lut565() != 0) return -1;
    if (bpp == 8u  && viogpu_ensure_pal8() != 0) return -1;

    scan_stride = w * 4u;
    scan_sz = scan_stride * h;
    scan_lin = alloc_shared_pages(scan_sz);
    if (!scan_lin) return -1;

    if (bpp == 32u) {
        guest_stride = scan_stride;
        guest_sz     = scan_sz;
        guest_lin    = scan_lin;
    } else {
        guest_stride = (w * (bpp >> 3) + 3u) & ~3u;
        guest_sz     = guest_stride * h;
        guest_lin    = alloc_shared_pages(guest_sz);
        if (!guest_lin) {
            free_shared_pages(scan_lin);
            return -1;
        }
    }

    res_id = g_gpu.next_res_id++;
    g_gpu.scanout_is_blob = 0u;

    /* Prefer Zero-Copy Guest-RAM Blob Scanout (udmabuf -> NVIDIA/Mesa EGL, 0 pixel copies!) */
    if (g_gpu.has_blob) {
        u32 nr_ent = 0u;
        r = gpu_resource_create_blob_guest(res_id, scan_lin, scan_sz, &nr_ent);
        if (r == VIRTIO_GPU_RESP_OK_NODATA) {
            r = gpu_set_scanout_blob(0, res_id, w, h, scan_stride, VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM);
            if (r == VIRTIO_GPU_RESP_OK_NODATA) {
                g_gpu.scanout_is_blob = 1u;
                dbg_str("[viogpu9] ZERO-COPY BLOB SCANOUT ACTIVE! sg=");
                dbg_dec(nr_ent); dbg_str(" (0 pixel copies!)\r\n");
            } else {
                dbg_str("[viogpu9] Host virgl backend has no blob scanout -> classic 2D async IRQ\r\n");
                g_gpu.has_blob = 0u; /* Cache so mode switches don't re-probe */
                gpu_resource_unref(res_id);
                res_id = g_gpu.next_res_id++;
            }
        } else if (r != 0) {
            dbg_str("[viogpu9] CREATE_BLOB err="); dbg_hex(r);
            dbg_str(" -> classic 2D fallback\r\n");
        }
    }

    if (!g_gpu.scanout_is_blob) {
        r = gpu_resource_create_2d(res_id, VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM, w, h);
        if (r != VIRTIO_GPU_RESP_OK_NODATA) {
            if (guest_lin != scan_lin) free_shared_pages(guest_lin);
            free_shared_pages(scan_lin);
            return -1;
        }

        r = gpu_attach_backing_linear(res_id, scan_lin, scan_sz);
        if (r != VIRTIO_GPU_RESP_OK_NODATA) {
            gpu_resource_unref(res_id);
            if (guest_lin != scan_lin) free_shared_pages(guest_lin);
            free_shared_pages(scan_lin);
            return -1;
        }

        r = gpu_set_scanout(0, res_id, 0, 0, w, h);
        if (r != VIRTIO_GPU_RESP_OK_NODATA) {
            gpu_resource_detach_backing(res_id);
            gpu_resource_unref(res_id);
            if (guest_lin != scan_lin) free_shared_pages(guest_lin);
            free_shared_pages(scan_lin);
            return -1;
        }
    }

    g_gpu.cur_w       = w;
    g_gpu.cur_h       = h;
    g_gpu.cur_bpp     = bpp;
    g_gpu.cur_stride  = guest_stride;
    g_gpu.fb_lin      = guest_lin;
    g_gpu.fb_size     = guest_sz;
    g_gpu.scan_lin    = scan_lin;
    g_gpu.scan_stride = scan_stride;
    g_gpu.scan_size   = scan_sz;
    g_gpu.fb_res_id          = res_id;
    g_gpu.active_scanout_res = res_id;
    g_gpu.active_scanout_x   = 0u;
    g_gpu.active_scanout_y   = 0u;
    g_gpu.active_scanout_w   = w;
    g_gpu.active_scanout_h   = h;
    g_gpu.flags |= VIOGPU_FLAG_SCANOUT_ACTIVE;

    /* Pre-create hardware cursor resource in PR_SHARED while safely outside IRQ context */
    (void)viogpu_ensure_cursor_res();
    if (g_gpu.cursor_visible && g_gpu.cursor_created) {
        virtio_gpu_update_cursor_t ccmd;
        k_memset(&ccmd, 0, sizeof(ccmd));
        ccmd.hdr.type       = VIRTIO_GPU_CMD_UPDATE_CURSOR;
        ccmd.pos.scanout_id = 0u;
        ccmd.pos.x          = g_gpu.cursor_x;
        ccmd.pos.y          = g_gpu.cursor_y;
        ccmd.resource_id    = RES_ID_CURSOR;
        ccmd.hot_x          = g_gpu.cursor_hot_x;
        ccmd.hot_y          = g_gpu.cursor_hot_y;
        (void)gpu_cursor_cmd(&ccmd);
    }

    dbg_str("[viogpu9] Mode set: "); dbg_dec(w); dbg_char('x'); dbg_dec(h);
    dbg_char('x'); dbg_dec(bpp); dbg_str(" res="); dbg_dec(res_id);
    dbg_str(" fb_lin="); dbg_hex(guest_lin);
    dbg_str("\r\n");
    return 0;
}

/*
 * Async IRQ-pipelined 2D dirty-rect flush (with synchronous batched fallback):
 *   - First draw when controlq is idle kicks TRANSFER_TO_HOST_2D + RESOURCE_FLUSH
 *     in ONE single avail_ring batch and returns to Win98 GDI in ~3 us with ZERO
 *     spin-wait and 0 ms added latency!
 *   - While QEMU + host GPU upload that rect in parallel on another host core,
 *     Win98 GDI continues painting at full bare-metal speed and merges all incoming
 *     dirty rects into pend_x0..y1 with zero VMEXITs.
 *   - The exact microsecond QEMU finishes, shared PCI IRQ fires -> viogpu_on_hw_irq()
 *     harvests completion and immediately kicks the entire merged burst in ONE flush!
 */
static int viogpu_flush_2d_exec(u8 force_now, u32 x0, u32 y0, u32 x1, u32 y1, u8 has_rect) {
    vio_vq_t *vq = &g_gpu.ctrlq;
    u64 off;
    u32 ef;
    u32 fx, fy, fw, fh;
    u32 drain_guard = 0u;
    int rc = 0;

    (void)force_now;
    if (!g_gpu.initialized || g_gpu.fb_res_id == 0) return -1;

    /* P1-3: Deferred drains must never clobber an active 3D scanout! */
    if (!has_rect && g_gpu.active_scanout_res != g_gpu.fb_res_id) {
        return 0;
    }

    /* If scanout 0 was bound directly to a 3D VirGL RT, do not let incidental
     * background Win98 GDI repaints (taskbar clock, system tray, unfocused
     * windows) clobber an actively presenting fullscreen Glide/D3D scanout.
     * Once 3D presentation stops (>250 ms idle, e.g. Alt-Tab) or explicit
     * scanout restore runs, seamlessly restore the 2D desktop scanout. */
    if (g_gpu.active_scanout_res != g_gpu.fb_res_id) {
        if ((u32)(vmm_GetSystemTime() - g_gpu.s3d_last_present_ms) < 250u) {
            return 0;
        }
        viogpu_wait_inflight_2d();
        viogpu_restore_fb_scanout();
        x0 = 0; y0 = 0; x1 = g_gpu.cur_w; y1 = g_gpu.cur_h; has_rect = 1u;
    }

    /* P1-6: Eagerly convert 8/16-bpp dirty rects to 32-bpp scan_lin OUTSIDE CLI/ISR! */
    if (has_rect && x1 > x0 && y1 > y0 && g_gpu.cur_bpp != 32u) {
        viogpu_convert_rect_to_scan32(x0, y0, x1 - x0, y1 - y0);
    }

    ef = irq_save_disable();
    if (has_rect && x1 > x0 && y1 > y0) {
        if (!g_gpu.pend_valid) {
            g_gpu.pend_x0 = x0; g_gpu.pend_y0 = y0;
            g_gpu.pend_x1 = x1; g_gpu.pend_y1 = y1;
            g_gpu.pend_valid = 1u;
        } else {
            if (x0 < g_gpu.pend_x0) g_gpu.pend_x0 = x0;
            if (y0 < g_gpu.pend_y0) g_gpu.pend_y0 = y0;
            if (x1 > g_gpu.pend_x1) g_gpu.pend_x1 = x1;
            if (y1 > g_gpu.pend_y1) g_gpu.pend_y1 = y1;
        }
    }

    if (!g_gpu.pend_valid || g_gpu.fb_res_id == 0) {
        irq_restore(ef);
        return 0;
    }

    /* Fast path: Async IRQ-driven 2D pipeline (0 us spin-wait!) */
    if (g_gpu.irq_enabled) {
        if (g_gpu.ctrlq_stale && *vq->used_idx_ptr == vq->avail_idx) {
            cpu_mb();
            vq->last_used_idx = vq->avail_idx;
            g_gpu.ctrlq_stale = 0u;
        }
        if (g_gpu.s3d_inflight) {
            viogpu_reap_async3d_locked();
        }
        /* Opportunistically harvest if QEMU already completed before IRQ ran */
        if (g_gpu.flush_inflight) {
            u16 need = (u16)(g_gpu.flush_expect_used ? g_gpu.flush_expect_used : 2u);
            if ((u16)(*vq->used_idx_ptr - vq->last_used_idx) >= need) {
                cpu_mb();
                vq->last_used_idx = *vq->used_idx_ptr;
                if (vq->last_used_idx == vq->avail_idx) {
                    g_gpu.ctrlq_stale = 0u;
                }
                if (g_gpu.isr_cfg) (void)*g_gpu.isr_cfg;
                g_gpu.flush_inflight = 0u;
                g_gpu.cmd_count += need;
                if (g_gpu.ctrl_busy > 0) g_gpu.ctrl_busy--;
            }
        }

        if (g_gpu.ctrlq_stale || g_gpu.flush_inflight || g_gpu.ctrl_busy > 0 || g_gpu.sync_waiting > 0) {
            int need_timer = (g_gpu.s3d_inflight > 0u && !g_gpu.flush_inflight && g_gpu.flush_timer_handle == 0u);
            g_gpu.flushes_coalesced++;
            irq_restore(ef);
            if (need_timer) viogpu_arm_flush_timer(FLUSH_COALESCE_MS);
            return 0;
        }

        fx = g_gpu.pend_x0;
        fy = g_gpu.pend_y0;
        fw = (g_gpu.pend_x1 > fx) ? (g_gpu.pend_x1 - fx) : 0u;
        fh = (g_gpu.pend_y1 > fy) ? (g_gpu.pend_y1 - fy) : 0u;
        g_gpu.pend_valid = 0u;
        if (fw > 0 && fh > 0) {
            off = (u64)(fy * g_gpu.scan_stride + fx * 4u);
            gpu_kick_async_2d_locked(g_gpu.fb_res_id, fx, fy, fw, fh, off);
        }
        {
            u32 s = g_gpu.flushes_sent;
            irq_restore(ef);
            if (s == 100u || s == 300u || s == 600u) {
                dbg_str("[viogpu9] Async2D stats: sent="); dbg_dec(s);
                dbg_str(" coalesced="); dbg_dec(g_gpu.flushes_coalesced);
                dbg_str(" irqs="); dbg_dec(g_gpu.irq_count);
                dbg_str(" drains="); dbg_dec(g_gpu.async_irq_drains);
                dbg_str("\r\n");
            }
        }
        return 0;
    }

    /* Fallback path when IRQ virtualization is unavailable: sync single-kick drain */
    if (g_gpu.s3d_inflight) {
        viogpu_reap_async3d_locked();
    }
    if (g_gpu.ctrl_busy > 0) {
        g_gpu.flushes_coalesced++;
        irq_restore(ef);
        return 0;
    }

    g_gpu.ctrl_busy++;
    for (;;) {
        if (!g_gpu.pend_valid || g_gpu.fb_res_id == 0 || drain_guard >= 8u) {
            break;
        }
        fx = g_gpu.pend_x0;
        fy = g_gpu.pend_y0;
        fw = (g_gpu.pend_x1 > fx) ? (g_gpu.pend_x1 - fx) : 0u;
        fh = (g_gpu.pend_y1 > fy) ? (g_gpu.pend_y1 - fy) : 0u;
        g_gpu.pend_valid = 0u;
        if (fw == 0 || fh == 0) {
            break;
        }
        drain_guard++;
        irq_restore(ef);

        off = (u64)(fy * g_gpu.scan_stride + fx * 4u);
        if (gpu_transfer_and_flush_2d(g_gpu.fb_res_id, fx, fy, fw, fh, off) != 0) {
            rc = -1;
        }
        g_gpu.flushes_sent++;

        ef = irq_save_disable();
    }

    if (g_gpu.ctrl_busy > 0) g_gpu.ctrl_busy--;
    irq_restore(ef);

    viogpu_drain_pending_cursor();
    return rc;
}

static int viogpu_flush_2d(u32 x, u32 y, u32 w, u32 h) {
    if (!g_gpu.initialized || g_gpu.fb_res_id == 0) return -1;
    if (w == 0 || h == 0) {
        x = 0; y = 0; w = g_gpu.cur_w; h = g_gpu.cur_h;
    }
    if (x >= g_gpu.cur_w || y >= g_gpu.cur_h) return 0;
    if (x + w > g_gpu.cur_w) w = g_gpu.cur_w - x;
    if (y + h > g_gpu.cur_h) h = g_gpu.cur_h - y;
    return viogpu_flush_2d_exec(0u, x, y, x + w, y + h, 1u);
}

static void viogpu_drain_pending_cursor(void);

static void viogpu_drain_pending_flush(void) {
    if (!g_gpu.initialized) return;
    if (g_gpu.pend_valid && g_gpu.fb_res_id != 0 &&
        g_gpu.active_scanout_res == g_gpu.fb_res_id) {
        (void)viogpu_flush_2d_exec(0u, 0u, 0u, 0u, 0u, 0u);
    }
    viogpu_drain_pending_cursor();
}

void __cdecl viogpu_on_flush_timeout(void) {
    u32 ef;
    ef = irq_save_disable();
    g_gpu.flush_timer_handle = 0;
    irq_restore(ef);
    if (!g_gpu.initialized) return;
    viogpu_drain_pending_cursor();
    if (g_gpu.pend_valid && g_gpu.fb_res_id != 0 &&
        g_gpu.active_scanout_res == g_gpu.fb_res_id) {
        (void)viogpu_flush_2d_exec(1u, 0u, 0u, 0u, 0u, 0u);
    }
    /* Trailing flush for throttled 3D bursts so the final frame always hits the monitor */
    if (g_gpu.s3d_pend_flush && g_gpu.s3d_enabled &&
        g_gpu.active_scanout_res == g_gpu.s3d_pend_res &&
        g_gpu.active_scanout_res != g_gpu.fb_res_id) {
        int rearm = 0;
        ef = irq_save_disable();
        if (g_gpu.s3d_inflight) {
            viogpu_reap_async3d_locked();
        }
        if (g_gpu.s3d_pend_flush && g_gpu.active_scanout_res == g_gpu.s3d_pend_res &&
            g_gpu.ctrl_sync_lock == 0u && !g_gpu.s3d_pres_busy &&
            !g_gpu.flush_inflight && !g_gpu.ctrlq_stale && g_gpu.sync_waiting == 0u) {
            vio_vq_t *vq = &g_gpu.ctrlq;
            virtio_gpu_resource_flush_t *cmd =
                (virtio_gpu_resource_flush_t *)(g_gpu.s3d_aux_lin + S3D_PRES_CMD_OFF);
            virtio_gpu_ctrl_hdr_t *resp =
                (virtio_gpu_ctrl_hdr_t *)(g_gpu.s3d_aux_lin + S3D_PRES_RESP_OFF);
            u16 base_d = g_gpu.s3d_pres_desc_base;
            u16 slot_ring;
            g_gpu.s3d_pend_flush = 0u;
            k_memset(cmd, 0, sizeof(*cmd));
            cmd->hdr.type    = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
            cmd->r.x         = g_gpu.s3d_pend_x;
            cmd->r.y         = g_gpu.s3d_pend_y;
            cmd->r.width     = g_gpu.s3d_pend_w;
            cmd->r.height    = g_gpu.s3d_pend_h;
            cmd->resource_id = g_gpu.s3d_pend_res;
            resp->type       = 0u;
            vq->desc[base_d].addr       = (u64)(g_gpu.s3d_aux_phys + S3D_PRES_CMD_OFF);
            vq->desc[base_d].len        = sizeof(*cmd);
            vq->desc[base_d].flags      = VRING_DESC_F_NEXT;
            vq->desc[base_d].next       = (u16)(base_d + 1u);
            vq->desc[base_d + 1u].addr  = (u64)(g_gpu.s3d_aux_phys + S3D_PRES_RESP_OFF);
            vq->desc[base_d + 1u].len   = sizeof(*resp);
            vq->desc[base_d + 1u].flags = VRING_DESC_F_WRITE;
            vq->desc[base_d + 1u].next  = 0u;
            if (g_gpu.s3d_inflight == 0u) {
                g_gpu.ctrl_busy++;
                *vq->avail_flags = VRING_AVAIL_F_NO_INTERRUPT;
            }
            slot_ring = vq->avail_idx & (vq->size - 1u);
            vq->avail_ring[slot_ring] = base_d;
            cpu_mb();
            vq->avail_idx++;
            *vq->avail_idx_ptr       = vq->avail_idx;
            g_gpu.s3d_pres_busy      = 1u;
            g_gpu.s3d_last_flush_ms  = vmm_GetSystemTime();
            g_gpu.s3d_last_flush_tsc10 = g_gpu.s3d_flush_tsc10_min ? cpu_rdtsc_shr10() : 0u;
            g_gpu.s3d_last_flush_res = g_gpu.s3d_pend_res;
            g_gpu.s3d_inflight++;
            g_gpu.s3d_async_presents++;
            cpu_mb();
            *vq->notify_addr = vq->index;
        } else if (g_gpu.s3d_pend_flush) {
            rearm = 1;
        }
        irq_restore(ef);
        if (rearm) {
            viogpu_arm_flush_timer(S3D_FLUSH_MIN_MS);
        }
    }
    if (g_gpu.cursor_dirty) {
        viogpu_arm_flush_timer(4u);
    }
}

static int viogpu_ensure_cursor_res(void) {
    u32 r;
    if (g_gpu.cursor_created) return 0;
    if (!g_gpu.cur_fb) {
        g_gpu.cur_fb = (u32 *)alloc_shared_pages(64u * 64u * 4u);
        if (!g_gpu.cur_fb) {
            dbg_str("[viogpu9] cur_fb PR_SHARED alloc failed\r\n");
            return -1;
        }
    }
    r = gpu_resource_create_2d(RES_ID_CURSOR, VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM, 64u, 64u);
    if (r != VIRTIO_GPU_RESP_OK_NODATA) return -1;
    r = gpu_attach_backing_linear(RES_ID_CURSOR, (u32)g_gpu.cur_fb, 64u * 64u * 4u);
    if (r != VIRTIO_GPU_RESP_OK_NODATA) {
        gpu_resource_unref(RES_ID_CURSOR);
        return -1;
    }
    g_gpu.cursor_created = 1;
    dbg_str("[viogpu9] Hardware cursor resource ready: cur_fb=");
    dbg_hex((u32)g_gpu.cur_fb); dbg_str("\r\n");
    return 0;
}

static int viogpu_cursor_update(u32 hot_x, u32 hot_y, u32 x, u32 y, u32 visible, const u32 *pixels) {
    virtio_gpu_update_cursor_t cmd;
    u32 ef;
    if (!g_gpu.initialized) return -1;
    if (hot_x >= 64u) hot_x = 0u;
    if (hot_y >= 64u) hot_y = 0u;

    g_gpu.cursor_hot_x = hot_x;
    g_gpu.cursor_hot_y = hot_y;
    g_gpu.cursor_x = x;
    g_gpu.cursor_y = y;
    g_gpu.cursor_visible = (u8)(visible ? 1u : 0u);

    if (visible && pixels != 0) {
        if (pixels != (const u32 *)1u) {
            if (!g_gpu.cur_fb && viogpu_ensure_cursor_res() != 0) return -1;
            k_memcpy(g_gpu.cur_fb, pixels, 64u * 64u * 4u);
        }
        ef = irq_save_disable();
        if (g_gpu.flush_inflight && (ef & 0x0200u)) {
            irq_restore(ef);
            viogpu_wait_inflight_2d();
            ef = irq_save_disable();
        }
        if (g_gpu.ctrl_busy > 0 || g_gpu.ctrl_sync_lock != 0u) {
            g_gpu.cursor_dirty = 1u;
            irq_restore(ef);
            viogpu_arm_flush_timer(4u);
            return 0;
        }
        g_gpu.cursor_dirty = 0u;
        irq_restore(ef);

        if (viogpu_ensure_cursor_res() != 0) return -1;
        if (gpu_transfer_to_host_2d(RES_ID_CURSOR, 0, 0, 64u, 64u, 0) != VIRTIO_GPU_RESP_OK_NODATA)
            return -1;
    } else if (visible && !g_gpu.cursor_created) {
        ef = irq_save_disable();
        if (g_gpu.ctrl_busy > 0 || g_gpu.ctrl_sync_lock != 0u) {
            g_gpu.cursor_dirty = 1u;
            irq_restore(ef);
            viogpu_arm_flush_timer(4u);
            return 0;
        }
        irq_restore(ef);
        if (viogpu_ensure_cursor_res() != 0) return -1;
    } else if (!visible) {
        g_gpu.cursor_dirty = 0u;
    }

    k_memset(&cmd, 0, sizeof(cmd));
    cmd.hdr.type       = VIRTIO_GPU_CMD_UPDATE_CURSOR;
    cmd.pos.scanout_id = 0u;
    cmd.pos.x          = x;
    cmd.pos.y          = y;
    cmd.resource_id    = (visible && g_gpu.cursor_created) ? RES_ID_CURSOR : 0u;
    cmd.hot_x          = hot_x;
    cmd.hot_y          = hot_y;
    return gpu_cursor_cmd(&cmd);
}

static void viogpu_drain_pending_cursor(void) {
    u32 ef;
    if (!g_gpu.initialized || !g_gpu.cursor_dirty) return;
    ef = irq_save_disable();
    if (g_gpu.ctrl_busy > 0 || g_gpu.ctrl_sync_lock != 0u || !g_gpu.cursor_dirty) {
        irq_restore(ef);
        return;
    }
    g_gpu.cursor_dirty = 0u;
    irq_restore(ef);
    (void)viogpu_cursor_update(g_gpu.cursor_hot_x, g_gpu.cursor_hot_y,
                               g_gpu.cursor_x, g_gpu.cursor_y,
                               g_gpu.cursor_visible, (const u32 *)1u);
}

static int viogpu_cursor_move(u32 x, u32 y, u32 visible) {
    virtio_gpu_update_cursor_t cmd;
    if (!g_gpu.initialized) return -1;

    g_gpu.cursor_x = x;
    g_gpu.cursor_y = y;
    if ((u8)(visible ? 1u : 0u) != g_gpu.cursor_visible) {
        g_gpu.cursor_visible = (u8)(visible ? 1u : 0u);
        k_memset(&cmd, 0, sizeof(cmd));
        cmd.hdr.type       = VIRTIO_GPU_CMD_UPDATE_CURSOR;
        cmd.pos.scanout_id = 0u;
        cmd.pos.x          = x;
        cmd.pos.y          = y;
        cmd.resource_id    = (visible && g_gpu.cursor_created) ? RES_ID_CURSOR : 0u;
        cmd.hot_x          = g_gpu.cursor_hot_x;
        cmd.hot_y          = g_gpu.cursor_hot_y;
        return gpu_cursor_cmd(&cmd);
    }
    if (!g_gpu.cursor_visible || !g_gpu.cursor_created) return 0;

    k_memset(&cmd, 0, sizeof(cmd));
    cmd.hdr.type       = VIRTIO_GPU_CMD_MOVE_CURSOR;
    cmd.pos.scanout_id = 0u;
    cmd.pos.x          = x;
    cmd.pos.y          = y;
    cmd.resource_id    = RES_ID_CURSOR;
    cmd.hot_x          = g_gpu.cursor_hot_x;
    cmd.hot_y          = g_gpu.cursor_hot_y;
    return gpu_cursor_cmd(&cmd);
}

/* ============================================================================
 * Built-in Crisp 2D Diagnostic Pattern (5x7 Font + Color Bars + VirGL Banner)
 * ============================================================================ */
static void fb_put_px(u32 x, u32 y, u32 bgrx) {
    if (x < g_gpu.cur_w && y < g_gpu.cur_h) {
        ((u32 *)g_gpu.fb_lin)[y * g_gpu.cur_w + x] = bgrx;
    }
}

static void fb_fill_rect(u32 x, u32 y, u32 w, u32 h, u32 bgrx) {
    u32 yy, xx;
    for (yy = y; yy < y + h && yy < g_gpu.cur_h; yy++) {
        u32 *row = ((u32 *)g_gpu.fb_lin) + yy * g_gpu.cur_w;
        for (xx = x; xx < x + w && xx < g_gpu.cur_w; xx++) {
            row[xx] = bgrx;
        }
    }
}

/* Minimal 5x7 uppercase/digits bitmap font for diagnostic banner */
static const u8 *glyph_5x7(char c) {
    static const u8 g_sp[7] = {0x00,0x00,0x00,0x00,0x00,0x00,0x00};
    static const u8 g_A[7]  = {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11};
    static const u8 g_B[7]  = {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E};
    static const u8 g_C[7]  = {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E};
    static const u8 g_D[7]  = {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C};
    static const u8 g_E[7]  = {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F};
    static const u8 g_F[7]  = {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10};
    static const u8 g_G[7]  = {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F};
    static const u8 g_H[7]  = {0x11,0x11,0x11,0x1F,0x11,0x11,0x11};
    static const u8 g_I[7]  = {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E};
    static const u8 g_K[7]  = {0x11,0x12,0x14,0x18,0x14,0x12,0x11};
    static const u8 g_L[7]  = {0x10,0x10,0x10,0x10,0x10,0x10,0x1F};
    static const u8 g_M[7]  = {0x11,0x1B,0x15,0x15,0x11,0x11,0x11};
    static const u8 g_N[7]  = {0x11,0x19,0x15,0x13,0x11,0x11,0x11};
    static const u8 g_O[7]  = {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E};
    static const u8 g_P[7]  = {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10};
    static const u8 g_R[7]  = {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11};
    static const u8 g_S[7]  = {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E};
    static const u8 g_T[7]  = {0x1F,0x04,0x04,0x04,0x04,0x04,0x04};
    static const u8 g_U[7]  = {0x11,0x11,0x11,0x11,0x11,0x11,0x0E};
    static const u8 g_V[7]  = {0x11,0x11,0x11,0x11,0x11,0x0A,0x04};
    static const u8 g_W[7]  = {0x11,0x11,0x11,0x15,0x15,0x1B,0x11};
    static const u8 g_X[7]  = {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11};
    static const u8 g_0[7]  = {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E};
    static const u8 g_1[7]  = {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E};
    static const u8 g_2[7]  = {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F};
    static const u8 g_3[7]  = {0x1E,0x01,0x01,0x0E,0x01,0x01,0x1E};
    static const u8 g_8[7]  = {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E};
    static const u8 g_9[7]  = {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C};
    static const u8 g_dash[7]={0x00,0x00,0x00,0x1F,0x00,0x00,0x00};
    static const u8 g_plus[7]={0x00,0x04,0x04,0x1F,0x04,0x04,0x00};
    static const u8 g_dot[7] ={0x00,0x00,0x00,0x00,0x00,0x0C,0x0C};
    static const u8 g_excl[7]={0x04,0x04,0x04,0x04,0x04,0x00,0x04};
    switch (c) {
        case 'A': return g_A; case 'B': return g_B; case 'C': return g_C;
        case 'D': return g_D; case 'E': return g_E; case 'F': return g_F;
        case 'G': return g_G; case 'H': return g_H; case 'I': return g_I;
        case 'K': return g_K; case 'L': return g_L; case 'M': return g_M;
        case 'N': return g_N; case 'O': return g_O; case 'P': return g_P;
        case 'R': return g_R; case 'S': return g_S; case 'T': return g_T;
        case 'U': return g_U; case 'V': return g_V; case 'W': return g_W;
        case 'X': return g_X; case '0': return g_0; case '1': return g_1;
        case '2': return g_2; case '3': return g_3; case '8': return g_8;
        case '9': return g_9; case '-': return g_dash; case '+': return g_plus;
        case '.': return g_dot; case '!': return g_excl;
        default:  return g_sp;
    }
}

static void fb_draw_text(u32 x, u32 y, u32 scale, u32 color, const char *s) {
    while (*s) {
        const u8 *g = glyph_5x7(*s++);
        u32 row, col;
        for (row = 0; row < 7u; row++) {
            for (col = 0; col < 5u; col++) {
                if (g[row] & (0x10u >> col)) {
                    fb_fill_rect(x + col * scale, y + row * scale, scale, scale, color);
                }
            }
        }
        x += 6u * scale;
    }
}

static int viogpu_draw_test_pattern(u32 variant) {
    static const u32 bars[8] = {
        0x00FFFFFFUL, 0x00FFFF00UL, 0x0000FFFFUL, 0x0000FF00UL,
        0x00FF00FFUL, 0x00FF0000UL, 0x000000FFUL, 0x00181828UL
    };
    u32 x, y, i, bar_w;
    (void)variant;

    if (!g_gpu.initialized) return -1;
    if (g_gpu.fb_res_id == 0) {
        if (viogpu_set_mode(800u, 600u, 32u) != 0) return -1;
    }
    /* P0-4: Test pattern writes 32-bpp BGRX directly; reject non-32-bpp modes */
    if (g_gpu.cur_bpp != 32u || !g_gpu.fb_lin || g_gpu.cur_w < 320u || g_gpu.cur_h < 200u) {
        return -1;
    }

    /* Deep navy-to-teal gradient background */
    for (y = 0; y < g_gpu.cur_h; y++) {
        u32 *row = ((u32 *)g_gpu.fb_lin) + y * g_gpu.cur_w;
        u32 b = 40u + (y * 90u) / g_gpu.cur_h;
        u32 g = 20u + (y * 60u) / g_gpu.cur_h;
        u32 r = 12u + (y * 20u) / g_gpu.cur_h;
        u32 px = (r << 16) | (g << 8) | b;
        for (x = 0; x < g_gpu.cur_w; x++) row[x] = px;
    }

    /* Outer crisp teal border */
    fb_fill_rect(0, 0, g_gpu.cur_w, 6, 0x0000E5FFUL);
    fb_fill_rect(0, g_gpu.cur_h - 6, g_gpu.cur_w, 6, 0x0000E5FFUL);
    fb_fill_rect(0, 0, 6, g_gpu.cur_h, 0x0000E5FFUL);
    fb_fill_rect(g_gpu.cur_w - 6, 0, 6, g_gpu.cur_h, 0x0000E5FFUL);

    /* Title panel */
    fb_fill_rect(40, 36, g_gpu.cur_w - 80, 120, 0x00101824UL);
    fb_draw_text(64, 56, 4, 0x0000FFCCUL, "WIN98SE VIRTIO-GPU 1.0");
    if (g_gpu.flags & VIOGPU_FLAG_VIRGL) {
        fb_draw_text(64, 108, 3, 0x00FFD700UL, "2D + VIRGL 3D READY!");
    } else {
        fb_draw_text(64, 108, 3, 0x00A0D8FFUL, "NATIVE 2D SCANOUT OK!");
    }

    /* SMPTE-style 8 color bars */
    bar_w = (g_gpu.cur_w - 80u) / 8u;
    for (i = 0; i < 8u; i++) {
        fb_fill_rect(40u + i * bar_w, 180u, bar_w, 180u, bars[i]);
    }

    /* Smooth RGB gradients */
    for (x = 40u; x < g_gpu.cur_w - 40u; x++) {
        u32 v = ((x - 40u) * 255u) / (g_gpu.cur_w - 80u);
        for (y = 385u; y < 425u; y++) fb_put_px(x, y, v << 16);
        for (y = 435u; y < 475u; y++) fb_put_px(x, y, v << 8);
        for (y = 485u; y < 525u; y++) fb_put_px(x, y, v);
    }

    /* Footer */
    fb_draw_text(40, g_gpu.cur_h - 46, 2, 0x00E0F0FFUL, "PURE VIRTIO: SCSI + NET + GPU");

    if (viogpu_flush_2d(0, 0, g_gpu.cur_w, g_gpu.cur_h) == 0) {
        dbg_str("[viogpu9] Test pattern flushed OK\r\n");
        return 0;
    }
    return -1;
}

/* ============================================================================
 * PCI Probe & VirtIO 1.0 Modern Device Initialization
 * ============================================================================ */
static u32 map_pci_bar(u8 bar_idx, u32 needed_end) {
    u32 bar_lo, bar_hi, phys, map_sz, mask, bar_sz;
    u8 reg;
    int is_64;

    if (bar_idx >= 6u) return 0;

    if (g_gpu.bar_lin[bar_idx] != 0) {
        if (needed_end <= g_gpu.bar_map_size[bar_idx]) {
            return g_gpu.bar_lin[bar_idx];
        }
    }

    reg = (u8)(PCI_REG_BAR0 + bar_idx * 4u);
    bar_lo = pci_read32(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, reg);
    dbg_str("[viogpu9] BAR"); dbg_dec(bar_idx); dbg_str(" raw="); dbg_hex(bar_lo);
    if ((bar_lo & 1u) != 0u) {
        dbg_str(" (I/O BAR unsupported)\r\n");
        return 0;
    }
    is_64 = (((bar_lo >> 1) & 3u) == 2u && bar_idx < 5u) ? 1 : 0;
    phys = bar_lo & 0xFFFFFFF0UL;
    if (is_64) {
        bar_hi = pci_read32(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, (u8)(reg + 4u));
        dbg_str(" hi="); dbg_hex(bar_hi);
        if (bar_hi != 0) {
            /* Force 64-bit BAR below 4GB */
            phys = 0;
        }
    }
    dbg_str("\r\n");

    /* Win98 PCI.VXD often clears 64-bit or unconfigured BARs to 0; rescue into 0xFC000000+ */
    if (phys == 0) {
        u16 saved_cmd = pci_read16(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, PCI_REG_COMMAND);
        pci_write16(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, PCI_REG_COMMAND,
                    (u16)(saved_cmd & ~(PCI_CMD_MEM_SPACE | PCI_CMD_IO_SPACE)));
        pci_write32(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, reg, 0xFFFFFFFFUL);
        mask = pci_read32(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, reg);
        bar_sz = (~(mask & 0xFFFFFFF0UL)) + 1u;
        if (bar_sz < 4096u || bar_sz > 0x04000000UL) bar_sz = 16384u;

        phys = 0xFC000000UL + (u32)bar_idx * 0x00100000UL;
        phys = (phys + bar_sz - 1u) & ~(bar_sz - 1u);

        pci_write32(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, reg, phys | (bar_lo & 0xFu));
        if (is_64) {
            pci_write32(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, (u8)(reg + 4u), 0u);
        }
        pci_write16(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, PCI_REG_COMMAND,
                    (u16)(saved_cmd | PCI_CMD_MEM_SPACE | PCI_CMD_BUS_MASTER));

        bar_lo = pci_read32(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, reg);
        phys = bar_lo & 0xFFFFFFF0UL;
        dbg_str("[viogpu9] Rescued BAR"); dbg_dec(bar_idx);
        dbg_str(" sz="); dbg_hex(bar_sz);
        dbg_str(" -> phys="); dbg_hex(phys); dbg_str("\r\n");
        if (phys == 0) return 0;
    }

    map_sz = (needed_end + 4095u) & ~4095u;
    if (map_sz < 16384u) map_sz = 16384u;

    g_gpu.bar_phys[bar_idx] = phys;
    g_gpu.bar_map_size[bar_idx] = map_sz;
    g_gpu.bar_lin[bar_idx] = vmm_MapPhysToLinear(phys, map_sz, 0);
    if (g_gpu.bar_lin[bar_idx] == 0xFFFFFFFFUL) {
        g_gpu.bar_lin[bar_idx] = 0;
        dbg_str("[viogpu9] _MapPhysToLinear failed for BAR"); dbg_dec(bar_idx); dbg_str("\r\n");
        return 0;
    }
    dbg_str("[viogpu9] Mapped BAR"); dbg_dec(bar_idx);
    dbg_str(" phys="); dbg_hex(phys);
    dbg_str(" -> lin="); dbg_hex(g_gpu.bar_lin[bar_idx]);
    dbg_str(" sz="); dbg_hex(map_sz);
    dbg_str("\r\n");
    return g_gpu.bar_lin[bar_idx];
}

static int viogpu_probe_pci(void) {
    u8 bus, dev, func;
    u16 cmd, status;
    u8 cap_ptr;
    u32 bar0;
    int found = 0;

    for (bus = 0; bus < 4u && !found; bus++) {
        for (dev = 0; dev < 32u && !found; dev++) {
            for (func = 0; func < 8u && !found; func++) {
                u32 id = pci_read32(bus, dev, func, PCI_REG_VENDOR_ID);
                if ((id & 0xFFFFu) == VIRTIO_PCI_VENDOR_ID &&
                    ((id >> 16) & 0xFFFFu) == VIRTIO_PCI_DEVICE_GPU) {
                    g_gpu.pci_bus = bus;
                    g_gpu.pci_dev = dev;
                    g_gpu.pci_func = func;
                    found = 1;
                } else if (func == 0 && (id == 0xFFFFFFFFUL ||
                           (pci_read8(bus, dev, 0, PCI_REG_HEADER_TYPE) & 0x80u) == 0u)) {
                    break;
                }
            }
        }
    }

    if (!found) {
        dbg_str("[viogpu9] No VirtIO-GPU (1AF4:1050) found on PCI bus\r\n");
        return -1;
    }

    g_gpu.irq_line = pci_read8(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, PCI_REG_IRQ_LINE);
    bar0 = pci_read32(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, PCI_REG_BAR0);
    if ((bar0 & 0xFFFFFFF0UL) != 0 && (bar0 & 1u) == 0u) {
        g_gpu.flags |= VIOGPU_FLAG_HAS_VGA; /* virtio-vga has legacy VGA framebuffer at BAR0 */
    }

    dbg_str("[viogpu9] Found 1AF4:1050 at ");
    dbg_dec(g_gpu.pci_bus); dbg_char(':'); dbg_dec(g_gpu.pci_dev); dbg_char('.'); dbg_dec(g_gpu.pci_func);
    dbg_str(" IRQ="); dbg_dec(g_gpu.irq_line);
    dbg_str((g_gpu.flags & VIOGPU_FLAG_HAS_VGA) ? " (virtio-vga)\r\n" : " (virtio-gpu-pci)\r\n");

    /* Enable Memory Space & Bus Mastering, ensure INTx not disabled */
    cmd = pci_read16(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, PCI_REG_COMMAND);
    cmd |= (PCI_CMD_MEM_SPACE | PCI_CMD_BUS_MASTER);
    cmd &= (u16)~PCI_CMD_INTX_DISABLE;
    pci_write16(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, PCI_REG_COMMAND, cmd);

    /* Walk PCI Capabilities list for VirtIO 1.0 Modern MMIO regions */
    status = pci_read16(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, PCI_REG_STATUS);
    if ((status & PCI_STATUS_CAP_LIST) == 0u) {
        dbg_str("[viogpu9] PCI Capabilities list missing!\r\n");
        return -1;
    }

    cap_ptr = pci_read8(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, PCI_REG_CAP_PTR) & 0xFCu;
    while (cap_ptr != 0u) {
        u8 vndr = pci_read8(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, cap_ptr);
        u8 next = pci_read8(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, (u8)(cap_ptr + 1u)) & 0xFCu;
        if (vndr == PCI_CAP_ID_VNDR) {
            u8 cfg_type = pci_read8(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, (u8)(cap_ptr + 3u));
            u8 bar      = pci_read8(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, (u8)(cap_ptr + 4u));
            u32 offset  = pci_read32(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, (u8)(cap_ptr + 8u));
            u32 length  = pci_read32(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func, (u8)(cap_ptr + 12u));
            if (cfg_type >= 1u && cfg_type <= 4u && bar < 6u) {
                u32 base = map_pci_bar(bar, offset + length);
                if (base != 0) {
                    if (cfg_type == VIRTIO_PCI_CAP_COMMON_CFG && !g_gpu.common_cfg) {
                        g_gpu.common_cfg = (volatile virtio_pci_common_cfg_t *)(base + offset);
                    } else if (cfg_type == VIRTIO_PCI_CAP_NOTIFY_CFG && !g_gpu.notify_base) {
                        g_gpu.notify_base = (volatile u8 *)(base + offset);
                        g_gpu.notify_mult = pci_read32(g_gpu.pci_bus, g_gpu.pci_dev, g_gpu.pci_func,
                                                       (u8)(cap_ptr + 16u));
                    } else if (cfg_type == VIRTIO_PCI_CAP_ISR_CFG && !g_gpu.isr_cfg) {
                        g_gpu.isr_cfg = (volatile u8 *)(base + offset);
                    } else if (cfg_type == VIRTIO_PCI_CAP_DEVICE_CFG && !g_gpu.gpu_cfg) {
                        g_gpu.gpu_cfg = (volatile virtio_gpu_config_t *)(base + offset);
                    }
                }
            }
        }
        if (next == cap_ptr) break;
        cap_ptr = next;
    }

    if (!g_gpu.common_cfg || !g_gpu.notify_base || !g_gpu.gpu_cfg) {
        dbg_str("[viogpu9] Missing required VirtIO 1.0 PCI capabilities!\r\n");
        return -1;
    }
    return 0;
}

static void probe_virgl_capsets(void) {
    u32 i;
    for (i = 0; i < g_gpu.num_capsets && i < 8u; i++) {
        virtio_gpu_get_capset_info_t *req;
        virtio_gpu_resp_capset_info_t *resp;
        u32 rtype, cid = 0u, mver = 0u, msz = 0u;
        if (!ctrl_sync_acquire()) break;
        req  = (virtio_gpu_get_capset_info_t *)g_gpu.cmd_buf;
        resp = (virtio_gpu_resp_capset_info_t *)g_gpu.resp_buf;
        k_memset(req, 0, sizeof(*req));
        req->hdr.type = VIRTIO_GPU_CMD_GET_CAPSET_INFO;
        req->capset_index = i;
        rtype = gpu_ctrl_cmd_locked(sizeof(*req), sizeof(*resp), 2000u);
        if (rtype == VIRTIO_GPU_RESP_OK_CAPSET_INFO) {
            cid  = resp->capset_id;
            mver = resp->capset_max_version;
            msz  = resp->capset_max_size;
        }
        ctrl_sync_release();
        if (rtype == VIRTIO_GPU_RESP_OK_CAPSET_INFO) {
            dbg_str("[viogpu9] Capset["); dbg_dec(i);
            dbg_str("]: id="); dbg_dec(cid);
            dbg_str(" max_ver="); dbg_dec(mver);
            dbg_str(" max_sz="); dbg_dec(msz);
            dbg_str("\r\n");
        }
    }
}

static void viogpu_probe_ivshm(void) {
    u8 b, d, f;
    if (g_gpu.ivshm_found) return;
    for (b = 0; b < 4u && !g_gpu.ivshm_found; b++) {
        for (d = 0; d < 32u && !g_gpu.ivshm_found; d++) {
            u16 vid = pci_read16(b, d, 0, PCI_REG_VENDOR_ID);
            u8 hdr, mf;
            if (vid == 0xFFFFu) continue;
            hdr = pci_read8(b, d, 0, PCI_REG_HEADER_TYPE);
            mf = (hdr & 0x80u) ? 8u : 1u;
            for (f = 0; f < mf; f++) {
                if (pci_read16(b, d, f, PCI_REG_VENDOR_ID) == 0x1AF4u &&
                    pci_read16(b, d, f, 0x02u) == 0x1110u) {
                    u32 bar2_raw, bar2_hi = 0, mask, true_sz, sz, phys;
                    u16 cmd;
                    u8 is_64;
                    u32 fl = irq_save_disable();
                    cmd = pci_read16(b, d, f, PCI_REG_COMMAND);
                    pci_write16(b, d, f, PCI_REG_COMMAND, (u16)(cmd & ~PCI_CMD_MEM_SPACE));
                    bar2_raw = pci_read32(b, d, f, 0x18u);
                    if ((bar2_raw & 1u) != 0u) {
                        pci_write16(b, d, f, PCI_REG_COMMAND, cmd);
                        irq_restore(fl);
                        break; /* Reject I/O BAR */
                    }
                    is_64 = (u8)((((bar2_raw >> 1) & 3u) == 2u) ? 1u : 0u);
                    if (is_64) bar2_hi = pci_read32(b, d, f, 0x1Cu);
                    pci_write32(b, d, f, 0x18u, 0xFFFFFFFFUL);
                    mask = pci_read32(b, d, f, 0x18u);
                    pci_write32(b, d, f, 0x18u, bar2_raw);
                    if (is_64) pci_write32(b, d, f, 0x1Cu, bar2_hi);
                    pci_write16(b, d, f, PCI_REG_COMMAND,
                                (u16)(cmd | PCI_CMD_MEM_SPACE | PCI_CMD_BUS_MASTER));
                    irq_restore(fl);

                    if ((mask & 0xFFFFFFF0UL) == 0u || mask == 0xFFFFFFFFUL) break;
                    phys = bar2_raw & 0xFFFFFFF0UL;
                    true_sz = (~(mask & 0xFFFFFFF0UL)) + 1u;
                    if (true_sz < 0x00100000UL || (true_sz & (true_sz - 1u)) != 0u) break;
                    sz = (true_sz > 0x04000000UL) ? 0x01000000UL : true_sz;

                    /* Rescue BAR2 below 4 GB aligned to true un-clamped BAR size & read back */
                    if (phys == 0 || (is_64 && bar2_hi != 0)) {
                        u32 base_hint = (true_sz <= 0x04000000UL) ? 0xFA000000UL : 0xF0000000UL;
                        u32 rescue = base_hint & ~(true_sz - 1u);
                        if (rescue != 0u) {
                            fl = irq_save_disable();
                            pci_write16(b, d, f, PCI_REG_COMMAND, (u16)(cmd & ~PCI_CMD_MEM_SPACE));
                            pci_write32(b, d, f, 0x18u, rescue | (bar2_raw & 0xFu));
                            if (is_64) pci_write32(b, d, f, 0x1Cu, 0u);
                            pci_write16(b, d, f, PCI_REG_COMMAND,
                                        (u16)(cmd | PCI_CMD_MEM_SPACE | PCI_CMD_BUS_MASTER));
                            bar2_raw = pci_read32(b, d, f, 0x18u);
                            if (is_64) bar2_hi = pci_read32(b, d, f, 0x1Cu);
                            irq_restore(fl);
                            phys = (is_64 && bar2_hi != 0u) ? 0u : (bar2_raw & 0xFFFFFFF0UL);
                        }
                    }

                    if (phys != 0 && sz >= 0x00100000UL) {
                        g_gpu.ivshm_found    = 1u;
                        g_gpu.ivshm_bus      = b;
                        g_gpu.ivshm_dev      = d;
                        g_gpu.ivshm_func     = f;
                        g_gpu.ivshm_is64     = is_64;
                        g_gpu.ivshm_bar2_raw = bar2_raw;
                        g_gpu.ivshm_phys     = phys;
                        g_gpu.ivshm_size     = sz;
                        dbg_str("[viogpu9] Found IVSHMEM 1AF4:1110 at ");
                        dbg_dec(b); dbg_char(':'); dbg_dec(d); dbg_char('.'); dbg_dec(f);
                        dbg_str(" BAR2 phys="); dbg_hex(phys);
                        dbg_str(" sz="); dbg_hex(sz); dbg_str("\r\n");
                    }
                    break;
                }
            }
        }
    }
}

static void viogpu_ensure_ivshm_enabled(void) {
    u16 cmd;
    u32 cur, hi = 0;
    if (!g_gpu.ivshm_found) return;
    cmd = pci_read16(g_gpu.ivshm_bus, g_gpu.ivshm_dev, g_gpu.ivshm_func, PCI_REG_COMMAND);
    cur = pci_read32(g_gpu.ivshm_bus, g_gpu.ivshm_dev, g_gpu.ivshm_func, 0x18u);
    if (g_gpu.ivshm_is64) {
        hi = pci_read32(g_gpu.ivshm_bus, g_gpu.ivshm_dev, g_gpu.ivshm_func, 0x1Cu);
    }
    if ((cur & 0xFFFFFFF0UL) != g_gpu.ivshm_phys || hi != 0 || (cmd & PCI_CMD_MEM_SPACE) == 0u) {
        u32 fl = irq_save_disable();
        pci_write16(g_gpu.ivshm_bus, g_gpu.ivshm_dev, g_gpu.ivshm_func, PCI_REG_COMMAND,
                    (u16)(cmd & ~PCI_CMD_MEM_SPACE));
        pci_write32(g_gpu.ivshm_bus, g_gpu.ivshm_dev, g_gpu.ivshm_func, 0x18u, g_gpu.ivshm_bar2_raw);
        if (g_gpu.ivshm_is64) {
            pci_write32(g_gpu.ivshm_bus, g_gpu.ivshm_dev, g_gpu.ivshm_func, 0x1Cu, 0u);
        }
        pci_write16(g_gpu.ivshm_bus, g_gpu.ivshm_dev, g_gpu.ivshm_func, PCI_REG_COMMAND,
                    (u16)(cmd | PCI_CMD_MEM_SPACE | PCI_CMD_BUS_MASTER));
        irq_restore(fl);
        dbg_str("[viogpu9] Restored IVSHMEM BAR2="); dbg_hex(g_gpu.ivshm_phys); dbg_str("\r\n");
    }
}

/* ============================================================================
 * Ring-0 Invariant-TSC VTD_Get_Real_Time (0x00050007) Accelerator
 * Reads calibrated host TSC frequency from IVSHMEM BAR2 +0x00F04000 ('TSC9')
 * and hooks VTD_Get_Real_Time so QueryPerformanceCounter() runs in ~11 ns
 * with ZERO 8254 PIT (0x43/0x40) VMEXITs.
 * ============================================================================ */
#define VMM_UPDATE_SYS_CLK_SVC  0x000100C0UL
#define VTD_UPDATE_SYS_CLK_SVC  0x00050001UL
#define VTD_GET_REAL_TIME_SVC   0x00050007UL
#define VIOTIME_SHM_OFFSET      0x00F04000UL
#define VIOTIME_SHM_MAGIC       0x39435354UL /* "TSC9" */
#define VIOTIME_SHM_VERSION     1u
#define VIOTIME_QPC_FREQ_HZ     1193180u
#define VIOTIME_FLAG_INVARIANT  0x00000001UL
#define VIOTIME_FLAG_CALIBRATED 0x00000002UL

#pragma pack(push, 1)
typedef struct {
    volatile u32 magic;
    volatile u32 version;
    volatile u32 flags;
    volatile u32 qpc_freq;
    volatile u32 tsc_hz_lo;
    volatile u32 tsc_hz_hi;
    volatile u32 mult;
    volatile u32 shift;
} viotime_shm_t;
#pragma pack(pop)

/* Referenced directly by vxdentry.asm (_viotime_vtd_hook, _viotime_usc_hook & _viotime_seed_baseline) */
u32 g_prev_vtd_rt        = 0u;
u32 g_viotime_active     = 0u;
u32 g_vt_base_tsc_lo     = 0u;
u32 g_vt_base_tsc_hi     = 0u;
u32 g_vt_base_tick_lo    = 0u;
u32 g_vt_base_tick_hi    = 0u;
u32 g_vt_last_tick_lo    = 0u;
u32 g_vt_last_tick_hi    = 0u;
u32 g_vt_mult            = 0u;
u32 g_vt_shift_m32       = 0u;
u32 g_prev_vtd_usc       = 0u;
u32 g_vt_usc_last_lo     = 0u;
u32 g_vt_usc_last_hi     = 0u;
u32 g_vt_usc_min_cyc     = 0u;
u32 g_vt_sys_base_tsc_lo = 0u;
u32 g_vt_sys_base_tsc_hi = 0u;
u32 g_vt_base_sys_ms     = 0u;
u32 g_vt_ms_mult         = 0u;
u32 g_vt_ms_shift_m32    = 0u;
u32 g_vt_in_usc          = 0u;
u32 g_vt_usc_catchup_ms  = 0u;
u32 g_prev_vmm_usc       = 0u;
u32 g_vt_in_vmm_usc      = 0u;

/*
 * Pure 32-bit fixed-point reciprocal: compute (mult, shift) such that
 *   mult in [0x40000000, 0x7FFFFFFF], shift in [32, 63],
 *   (tsc_delta * mult) >> shift == tsc_delta * 1000 / tsc_hz  (<0.001 ppm error).
 * Uses zero 64-bit CRT helpers (safe for Watcom wcc386 -zl -zld Ring-0 VxD).
 */
static int viotime_calc_ms_scale(u32 hz_lo, u32 hz_hi, u32 *out_mult, u32 *out_shift_m32) {
    u32 rem_hi = 0u, rem_lo = 1000u;
    u32 q = 0u, sh = 0u;
    int got_msb = 0;
    u32 bits_emitted = 0u;

    if (hz_hi == 0u && hz_lo < 10000000u) return 0; /* < 10 MHz invalid */
    while (bits_emitted < 31u && sh < 63u) {
        u32 carry = (rem_lo >> 31);
        rem_hi = (rem_hi << 1) | carry;
        rem_lo = (rem_lo << 1);
        sh++;
        if (rem_hi > hz_hi || (rem_hi == hz_hi && rem_lo >= hz_lo)) {
            u32 borrow = (rem_lo < hz_lo) ? 1u : 0u;
            rem_lo -= hz_lo;
            rem_hi -= (hz_hi + borrow);
            q = (q << 1) | 1u;
            got_msb = 1;
            bits_emitted++;
        } else if (got_msb) {
            q <<= 1;
            bits_emitted++;
        }
    }
    if (bits_emitted != 31u || sh < 32u || sh > 63u) return 0;
    /* Round to nearest: if (2 * rem >= tsc_hz), increment q */
    {
        u32 d_hi = (rem_hi << 1) | (rem_lo >> 31);
        u32 d_lo = (rem_lo << 1);
        if (d_hi > hz_hi || (d_hi == hz_hi && d_lo >= hz_lo)) {
            q++;
            if (q == 0x80000000UL) {
                q >>= 1;
                sh--;
            }
        }
    }
    if (q < 0x40000000UL || q > 0x7FFFFFFFUL || sh < 32u || sh > 63u) return 0;
    *out_mult      = q;
    *out_shift_m32 = sh - 32u;
    return 1;
}

static u8  g_viotime_hooked = 0u;
static u8  g_viotime_logged = 0u;
static u32 g_vt_shm_lin     = 0u;

static void viogpu_init_tsc_timer(void) {
    volatile viotime_shm_t *vt;
    u32 magic, ver, flags, qpc_freq, mult, shift, hz_lo, hz_hi, mhz, prev, ef;
    u32 ms_mult = 0u, ms_shift_m32 = 0u;

    if (g_viotime_hooked) return;
    if (!g_gpu.ivshm_found || !g_gpu.ivshm_phys ||
        g_gpu.ivshm_size < (VIOTIME_SHM_OFFSET + 4096u)) {
        return;
    }

    viogpu_ensure_ivshm_enabled();
    if (!g_vt_shm_lin) {
        u32 lin = vmm_MapPhysToLinear(g_gpu.ivshm_phys + VIOTIME_SHM_OFFSET, 4096u, 0u);
        if (!lin || lin == 0xFFFFFFFFUL) {
            if (!g_viotime_logged) {
                dbg_str("[viogpu9] VTD-TSC: _MapPhysToLinear failed for IVSHMEM +0xF04000\r\n");
                g_viotime_logged = 1u;
            }
            return;
        }
        g_vt_shm_lin = lin;
    }

    vt = (volatile viotime_shm_t *)g_vt_shm_lin;
    magic = vt->magic;
    cpu_mb();
    if (magic != VIOTIME_SHM_MAGIC) {
        if (!g_viotime_logged) {
            dbg_str("[viogpu9] VTD-TSC: IVSHMEM +0xF04000 not published yet (magic=");
            dbg_hex(magic); dbg_str(") -> PIT fallback\r\n");
            g_viotime_logged = 1u;
        }
        return;
    }

    ver      = vt->version;
    flags    = vt->flags;
    qpc_freq = vt->qpc_freq;
    hz_lo    = vt->tsc_hz_lo;
    hz_hi    = vt->tsc_hz_hi;
    mult     = vt->mult;
    shift    = vt->shift;

    if (ver != VIOTIME_SHM_VERSION ||
        (flags & (VIOTIME_FLAG_INVARIANT | VIOTIME_FLAG_CALIBRATED)) !=
                 (VIOTIME_FLAG_INVARIANT | VIOTIME_FLAG_CALIBRATED) ||
        qpc_freq != VIOTIME_QPC_FREQ_HZ ||
        mult < 0x40000000UL || mult > 0x7FFFFFFFUL ||
        shift < 32u || shift > 48u) {
        if (!g_viotime_logged) {
            dbg_str("[viogpu9] VTD-TSC: host TSC not invariant/calibrated (flags=");
            dbg_hex(flags); dbg_str(") -> PIT fallback\r\n");
            g_viotime_logged = 1u;
        }
        return;
    }

    if (!cpu_has_rdtsc()) {
        dbg_str("[viogpu9] VTD-TSC: guest CPU lacks RDTSC -> PIT fallback\r\n");
        g_viotime_hooked = 1u;
        return;
    }

    /* Install Hook_Device_Service while g_viotime_active == 0 (safe passthrough) */
    g_viotime_active = 0u;
    prev = vmm_HookDeviceService(VTD_GET_REAL_TIME_SVC, (u32)viotime_vtd_hook);
    if (!prev && !g_prev_vtd_rt) {
        dbg_str("[viogpu9] VTD-TSC: VMM_Hook_Device_Service(VTD_Get_Real_Time) failed\r\n");
        g_viotime_hooked = 1u;
        return;
    }
    if (!g_prev_vtd_rt) {
        g_prev_vtd_rt = prev;
    }

    /* Also hook VMM!Update_System_Clock (reentrancy tracker for PIT IRQ 0) and VTD_Update_System_Clock */
    mhz = (hz_hi * 4295u) + (hz_lo / 1000000u);
    if (mhz >= 100u) {
        u32 prev_vmm_usc = vmm_HookDeviceService(VMM_UPDATE_SYS_CLK_SVC, (u32)viotime_vmm_usc_hook);
        if (prev_vmm_usc && !g_prev_vmm_usc) {
            g_prev_vmm_usc = prev_vmm_usc;
        }
        {
            u32 prev_usc = vmm_HookDeviceService(VTD_UPDATE_SYS_CLK_SVC, (u32)viotime_usc_hook);
            if (prev_usc && !g_prev_vtd_usc) {
                g_prev_vtd_usc = prev_usc;
            }
        }
        if (g_prev_vtd_usc != 0u && g_prev_vmm_usc != 0u) {
            if (!viotime_calc_ms_scale(hz_lo, hz_hi, &ms_mult, &ms_shift_m32)) {
                ms_mult = 0u;
                ms_shift_m32 = 0u;
            }
        }
    }

    /* Refresh VMM_System_Time & pre-snap Get_VMM_Reenter_Count once at task time */
    (void)vmm_GetSystemTime();
    (void)vmm_GetVmmReenterCount();

    ef = irq_save_disable();
    /* Pre-snap VMM int 20h dynamic links (0x000100CF, 0x00010001 & 0x000100C0) BEFORE hook activates! */
    (void)vmm_GetLastUpdatedSystemTime();
    if (ms_mult != 0u) {
        vmm_UpdateSystemClock(0u);
    }
    g_vt_mult           = mult;
    g_vt_shift_m32      = shift - 32u;
    g_vt_ms_mult        = ms_mult;
    g_vt_ms_shift_m32   = ms_shift_m32;
    g_vt_in_usc         = 0u;
    g_vt_in_vmm_usc     = 0u;
    g_vt_usc_catchup_ms = 0u;
    g_vt_usc_last_lo    = 0u;
    g_vt_usc_last_hi    = 0u;
    g_vt_usc_min_cyc    = (mhz >= 100u) ? (mhz * 500u) : 0u;
    viotime_seed_baseline();
    g_viotime_active = 1u;
    irq_restore(ef);

    g_viotime_hooked = 1u;
    g_gpu.flags |= VIOGPU_FLAG_VTD_TSC_RT;
    if (g_prev_vtd_usc != 0u) {
        g_gpu.flags |= VIOGPU_FLAG_VTD_TSC_USC;
    }
    if (hz_hi < 1024u) {
        u32 tsc10_per_sec = (hz_hi << 22) | (hz_lo >> 10);
        u32 min_ticks = (tsc10_per_sec / 1000u) * S3D_FLUSH_MIN_MS;
        if (min_ticks >= 100u) {
            g_gpu.s3d_flush_tsc10_min = min_ticks;
            g_gpu.s3d_tsc_avail = 1u;
        }
    }
    dbg_str("[viogpu9] VTD RDTSC accelerator ON! (rt_prev=");
    dbg_hex(g_prev_vtd_rt); dbg_str(" usc_prev="); dbg_hex(g_prev_vtd_usc);
    dbg_str(" tsc="); dbg_dec(mhz);
    dbg_str("MHz mult="); dbg_hex(mult); dbg_str(" shift="); dbg_dec(shift);
    dbg_str(" ms_mult="); dbg_hex(ms_mult); dbg_str(" ms_sh="); dbg_dec(ms_shift_m32 + 32u);
    dbg_str(" flush_tsc10="); dbg_dec(g_gpu.s3d_flush_tsc10_min);
    dbg_str(")\r\n");
}

static int viogpu_init(u8 is_dynamic) {
    volatile virtio_pci_common_cfg_t *cc;
    u32 dev_feat_lo, dev_feat_hi, drv_feat_lo, drv_feat_hi;
    u32 t0;

    if (g_gpu.initialized) {
        dbg_str("[viogpu9] Already initialized\r\n");
        return 0;
    }

    k_memset(&g_gpu, 0, sizeof(g_gpu));
    g_gpu.dynamic_loaded = is_dynamic;
    g_gpu.next_res_id = RES_ID_FIRST_DYN;
    g_gpu.next_ctx_id = 1u;
    g_gpu.next_fence_id = 1u;
    g_gpu.s3d_tsc_avail = (u8)(cpu_has_rdtsc() ? 1u : 0u);

    dbg_str("[viogpu9] === Win98SE VirtIO-GPU 1.0 VxD Init (dyn=");
    dbg_dec(is_dynamic); dbg_str(") ===\r\n");

    if (viogpu_probe_pci() != 0) return -1;
    cc = g_gpu.common_cfg;

    /* 1. Reset device */
    cc->device_status = 0u;
    cpu_mb();
    t0 = vmm_GetSystemTime();
    {
        u32 rspins = 0u;
        while (cc->device_status != 0u) {
            cpu_pause();
            rspins++;
            if (rspins >= 4000000u ||
                ((rspins & 0x3FFu) == 0u && (vmm_GetSystemTime() - t0) > 1000u)) {
                break;
            }
        }
    }

    /* 2. ACKNOWLEDGE | DRIVER */
    cc->device_status = VIRTIO_STATUS_ACKNOWLEDGE;
    cpu_mb();
    cc->device_status = VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER;
    cpu_mb();

    /* 3. Negotiate VirtIO 1.0 + VirGL / EDID features */
    cc->device_feature_select = 0u;
    cpu_mb();
    dev_feat_lo = cc->device_feature;

    cc->device_feature_select = 1u;
    cpu_mb();
    dev_feat_hi = cc->device_feature;

    dbg_str("[viogpu9] Host features lo="); dbg_hex(dev_feat_lo);
    dbg_str(" hi="); dbg_hex(dev_feat_hi); dbg_str("\r\n");

    if ((dev_feat_hi & VIRTIO_F_VERSION_1_HI) == 0u) {
        dbg_str("[viogpu9] Device does not offer VIRTIO_F_VERSION_1!\r\n");
        cc->device_status = VIRTIO_STATUS_FAILED;
        return -1;
    }

    drv_feat_lo = dev_feat_lo & (VIRTIO_GPU_F_VIRGL | VIRTIO_GPU_F_EDID | VIRTIO_GPU_F_RESOURCE_BLOB);
    drv_feat_hi = VIRTIO_F_VERSION_1_HI;

    cc->driver_feature_select = 0u;
    cpu_mb();
    cc->driver_feature = drv_feat_lo;

    cc->driver_feature_select = 1u;
    cpu_mb();
    cc->driver_feature = drv_feat_hi;
    cpu_mb();

    /* 4. FEATURES_OK handshake */
    cc->device_status = VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_FEATURES_OK;
    cpu_mb();
    if ((cc->device_status & VIRTIO_STATUS_FEATURES_OK) == 0u) {
        dbg_str("[viogpu9] Device rejected FEATURES_OK!\r\n");
        cc->device_status = VIRTIO_STATUS_FAILED;
        return -1;
    }

    g_gpu.feat_lo = drv_feat_lo;
    g_gpu.feat_hi = drv_feat_hi;
    if (drv_feat_lo & VIRTIO_GPU_F_VIRGL)         g_gpu.flags |= VIOGPU_FLAG_VIRGL;
    if (drv_feat_lo & VIRTIO_GPU_F_EDID)          g_gpu.flags |= VIOGPU_FLAG_EDID;
    if (drv_feat_lo & VIRTIO_GPU_F_RESOURCE_BLOB) g_gpu.has_blob = 1u;

    /* 5. Allocate fixed DMA pages (fragmentation-proof, zero PAGECONTIG needed) */
    g_gpu.ctrlq_lin = alloc_fixed_dma(1u, &g_gpu.ctrlq_phys);
    g_gpu.curq_lin  = alloc_fixed_dma(1u, &g_gpu.curq_phys);
    g_gpu.cmd_buf   = (u8 *)alloc_fixed_dma(CMD_BUF_PAGES, g_gpu.cmd_pages_phys);
    g_gpu.resp_buf  = (u8 *)alloc_fixed_dma(RESP_BUF_PAGES, g_gpu.resp_pages_phys);
    g_gpu.cur_fb    = 0; /* Lazily allocated in PR_SHARED via viogpu_ensure_cursor_res() */
    g_gpu.res_tbl   = (tracked_res_t *)vmm_PageAllocate(RES_TBL_PAGES, PG_SYS, 0, 0, 0, 0, 0,
                                                        PAGEFIXED | PAGEZEROINIT);
    g_gpu.ctx_tbl   = (tracked_ctx_t *)vmm_PageAllocate(1u, PG_SYS, 0, 0, 0, 0, 0,
                                                        PAGEFIXED | PAGEZEROINIT);
    if (g_gpu.ctx_tbl) {
        g_gpu.proc_tbl = (tracked_proc_t *)(g_gpu.ctx_tbl + MAX_TRACKED_CTX);
    }
    if (!g_gpu.ctrlq_lin || !g_gpu.curq_lin || !g_gpu.cmd_buf || !g_gpu.resp_buf ||
        !g_gpu.res_tbl || !g_gpu.ctx_tbl) {
        dbg_str("[viogpu9] Fixed DMA page allocation failed!\r\n");
        cc->device_status = VIRTIO_STATUS_FAILED;
        return -1;
    }

    dbg_str("[viogpu9] DMA ready ctrlq="); dbg_hex(g_gpu.ctrlq_phys);
    dbg_str(" curq="); dbg_hex(g_gpu.curq_phys);
    dbg_str(" cmd0="); dbg_hex(g_gpu.cmd_pages_phys[0]);
    dbg_str(" resp0="); dbg_hex(g_gpu.resp_pages_phys[0]); dbg_str("\r\n");

    /* 6. Setup controlq (VQ 0) & cursorq (VQ 1) */
    if (vq_setup(&g_gpu.ctrlq, VIRTIO_GPU_VQ_CONTROL, CTRLQ_MAX_SIZE,
                 g_gpu.ctrlq_lin, g_gpu.ctrlq_phys) != 0) {
        cc->device_status = VIRTIO_STATUS_FAILED;
        return -1;
    }
    (void)vq_setup(&g_gpu.curq, VIRTIO_GPU_VQ_CURSOR, CURQ_MAX_SIZE,
                   g_gpu.curq_lin, g_gpu.curq_phys);

    /* 6b. Allocate multi-buffered Async SUBMIT_3D + PRESENT_3D DMA rings (VirGL only)
     * Tier 1 (preferred): 4 slots x 256 KB contiguous -> up to 65000 DW/batch + 4-deep overlap!
     * Tier 2 (fallback):  2 slots x 144 KB -> guarantees async 3D even under fragmented RAM. */
    if ((g_gpu.flags & VIOGPU_FLAG_VIRGL) && g_gpu.ctrlq.size >= 8u) {
        u32 runs[S3D_MAX_SLOTS];
        u32 i, total_d;
        int ok = 1;
        g_gpu.s3d_aux_lin = alloc_fixed_dma(1u, &g_gpu.s3d_aux_phys);
        if (g_gpu.s3d_aux_lin) {
            /* Tier 1: 4 x 256 KB */
            total_d = 0u;
            for (i = 0u; i < S3D_MAX_SLOTS; i++) {
                runs[i] = 0u;
                g_gpu.s3d_buf[i] = (u8 *)alloc_dma_prefer_contig(S3D_BUF_PAGES_BIG,
                                                                 g_gpu.s3d_pages_phys[i], &runs[i]);
                if (!g_gpu.s3d_buf[i] || runs[i] == 0u) { ok = 0; break; }
                total_d += runs[i] + 1u;
            }
            if (ok && (total_d + 2u) <= g_gpu.ctrlq.size) {
                u16 cur_d = 0u;
                for (i = 0u; i < S3D_MAX_SLOTS; i++) {
                    g_gpu.s3d_desc_base[i] = cur_d;
                    g_gpu.s3d_desc_cap[i]  = (u16)(runs[i] + 1u);
                    cur_d = (u16)(cur_d + runs[i] + 1u);
                }
                g_gpu.s3d_pres_desc_base = cur_d;
                g_gpu.s3d_num_slots      = S3D_MAX_SLOTS;
                g_gpu.s3d_buf_pages      = S3D_BUF_PAGES_BIG;
                g_gpu.s3d_buf_bytes      = S3D_BUF_PAGES_BIG * 4096u;
                g_gpu.s3d_enabled        = 1u;
                g_gpu.flags             |= VIOGPU_FLAG_ASYNC_3D | VIOGPU_FLAG_ASYNC_3D_256K;
                dbg_str("[viogpu9] Async3D 4x256KB ring ON! (descs=");
                dbg_dec(total_d + 2u); dbg_char('/'); dbg_dec(g_gpu.ctrlq.size);
                dbg_str(")\r\n");
            } else {
                /* Free partial Tier 1 buffers and try Tier 2: 2 x 144 KB */
                for (i = 0u; i < S3D_MAX_SLOTS; i++) {
                    if (g_gpu.s3d_buf[i]) {
                        vmm_PageFree((u32)g_gpu.s3d_buf[i], 0);
                        g_gpu.s3d_buf[i] = 0;
                    }
                    runs[i] = 0u;
                }
                g_gpu.s3d_buf[0] = (u8 *)alloc_dma_prefer_contig(CMD_BUF_PAGES, g_gpu.s3d_pages_phys[0], &runs[0]);
                g_gpu.s3d_buf[1] = (u8 *)alloc_dma_prefer_contig(CMD_BUF_PAGES, g_gpu.s3d_pages_phys[1], &runs[1]);
                if (g_gpu.s3d_buf[0] && g_gpu.s3d_buf[1] &&
                    runs[0] > 0u && runs[1] > 0u && (runs[0] + 1u + runs[1] + 1u + 2u) <= g_gpu.ctrlq.size) {
                    g_gpu.s3d_desc_base[0]   = 0u;
                    g_gpu.s3d_desc_cap[0]    = (u16)(runs[0] + 1u);
                    g_gpu.s3d_desc_base[1]   = (u16)(runs[0] + 1u);
                    g_gpu.s3d_desc_cap[1]    = (u16)(runs[1] + 1u);
                    g_gpu.s3d_pres_desc_base = (u16)(runs[0] + 1u + runs[1] + 1u);
                    g_gpu.s3d_num_slots      = 2u;
                    g_gpu.s3d_buf_pages      = CMD_BUF_PAGES;
                    g_gpu.s3d_buf_bytes      = CMD_BUF_PAGES * 4096u;
                    g_gpu.s3d_enabled        = 1u;
                    g_gpu.flags             |= VIOGPU_FLAG_ASYNC_3D;
                    dbg_str("[viogpu9] Async3D 2x144KB fallback ON! (runs="); dbg_dec(runs[0]);
                    dbg_char('+'); dbg_dec(runs[1]); dbg_str(" descs=");
                    dbg_dec(runs[0] + runs[1] + 4u); dbg_char('/'); dbg_dec(g_gpu.ctrlq.size);
                    dbg_str(")\r\n");
                } else {
                    dbg_str("[viogpu9] Async3D unavailable (runs="); dbg_dec(runs[0]);
                    dbg_char('+'); dbg_dec(runs[1]); dbg_str(") -> sync 3D fallback\r\n");
                }
            }
        }
    }

    /* 7. DRIVER_OK! */
    cc->device_status = VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER
                      | VIRTIO_STATUS_FEATURES_OK | VIRTIO_STATUS_DRIVER_OK;
    cpu_mb();

    g_gpu.num_scanouts = g_gpu.gpu_cfg->num_scanouts;
    g_gpu.num_capsets  = (g_gpu.flags & VIOGPU_FLAG_VIRGL) ? g_gpu.gpu_cfg->num_capsets : 0u;
    g_gpu.initialized  = 1u;
    g_gpu.flags       |= VIOGPU_FLAG_READY;

    dbg_str("[viogpu9] DRIVER_OK! scanouts="); dbg_dec(g_gpu.num_scanouts);
    dbg_str(" capsets="); dbg_dec(g_gpu.num_capsets);
    dbg_str((g_gpu.flags & VIOGPU_FLAG_VIRGL) ? " [VIRGL 3D ENABLED!]\r\n" : " [2D ONLY]\r\n");

    /* 8. Query display info & VirGL capsets immediately */
    gpu_get_display_info();
    if ((g_gpu.flags & VIOGPU_FLAG_VIRGL) && g_gpu.num_capsets > 0u) {
        probe_virgl_capsets();
    }

    /* 9. Virtualize shared PCI IRQ via VPICD for async 2D pipelined flush drain */
    if (g_gpu.irq_line >= 3u && g_gpu.irq_line <= 15u && g_gpu.isr_cfg != 0) {
        u32 irqh;
        (void)*g_gpu.isr_cfg; /* Clear any stale boot-time ISR latch */
        k_memset(&g_irq_desc, 0, sizeof(g_irq_desc));
        g_irq_desc.IRQ_Number    = (u16)g_gpu.irq_line;
        g_irq_desc.Options       = VPICD_OPT_CAN_SHARE;
        g_irq_desc.Hw_Int_Proc   = (u32)viogpu_hw_irq_cb;
        g_irq_desc.IRET_Time_Out = 500u;
        irqh = vpicd_VirtualizeIRQ(&g_irq_desc);
        if (irqh != 0) {
            g_gpu.irq_handle  = irqh;
            g_gpu.irq_enabled = 1u;
            vpicd_PhysicallyUnmask(irqh);
            dbg_str("[viogpu9] Shared IRQ="); dbg_dec(g_gpu.irq_line);
            dbg_str(" virtualized (h="); dbg_hex(irqh);
            dbg_str(") -> ASYNC 2D PIPELINE ON!\r\n");
        } else {
            dbg_str("[viogpu9] IRQ virtualization unavailable -> sync batched 2D fallback\r\n");
        }
    }

    /* 10. Capture Stage-2 Portal IVSHMEM BAR2 early while SeaBIOS config is intact */
    viogpu_probe_ivshm();

    /* 11. Engage Ring-0 Invariant-TSC VTD_Get_Real_Time accelerator (static boot VxD only) */
    if (!is_dynamic) {
        viogpu_init_tsc_timer();
    }
    return 0;
}

static void viogpu_cleanup_all_resources(void) {
    u32 i;
    if (!g_gpu.initialized) return;

    if (g_gpu.ctx_tbl) {
        for (i = 0; i < MAX_TRACKED_CTX; i++) {
            if (g_gpu.ctx_tbl[i].in_use) {
                u32 cid = g_gpu.ctx_tbl[i].ctx_id;
                g_gpu.ctx_tbl[i].in_use = 0u;
                (void)gpu_ctx_destroy(cid);
            }
        }
    }

    if (g_gpu.res_tbl) {
        for (i = 0; i < MAX_TRACKED_RES; i++) {
            if (g_gpu.res_tbl[i].in_use) {
                if (g_gpu.res_tbl[i].has_backing) {
                    gpu_resource_detach_backing(g_gpu.res_tbl[i].res_id);
                }
                gpu_resource_unref(g_gpu.res_tbl[i].res_id);
                if (g_gpu.res_tbl[i].lin_addr != 0) {
                    free_shared_pages(g_gpu.res_tbl[i].lin_addr);
                }
                g_gpu.res_tbl[i].in_use = 0;
            }
        }
    }

    if (g_gpu.cursor_created) {
        gpu_resource_detach_backing(RES_ID_CURSOR);
        gpu_resource_unref(RES_ID_CURSOR);
        g_gpu.cursor_created = 0;
    }

    viogpu_destroy_scanout_2d();
}

/*
 * P0-12: Reap any leaked VirGL contexts & 3D resources belonging to a closing
 * Win32 handle/process on DIOC_CLOSEHANDLE, restoring 2D scanout if needed.
 */
static void viogpu_reap_owner(u32 close_tag, u32 close_hdev, u8 last_proc_handle, u8 found_proc) {
    u32 i, ef;
    u32 reaped_ctx = 0u, reaped_res = 0u;
    int has_any = 0, need_scanout_restore = 0;

    if (!g_gpu.initialized) return;
    if (close_tag == 0u && close_hdev == 0u) return;

    /* Fast pre-scan: zero VirtIO overhead on clean exits */
    if (g_gpu.ctx_tbl) {
        for (i = 0; i < MAX_TRACKED_CTX; i++) {
            if (g_gpu.ctx_tbl[i].in_use &&
                owner_matches(g_gpu.ctx_tbl[i].owner_tag, g_gpu.ctx_tbl[i].owner_hdev,
                              close_tag, close_hdev, last_proc_handle, found_proc)) {
                has_any = 1;
                break;
            }
        }
    }
    if (g_gpu.res_tbl) {
        for (i = 0; i < MAX_TRACKED_RES; i++) {
            if (g_gpu.res_tbl[i].in_use &&
                owner_matches(g_gpu.res_tbl[i].owner_tag, g_gpu.res_tbl[i].owner_hdev,
                              close_tag, close_hdev, last_proc_handle, found_proc)) {
                has_any = 1;
                if (g_gpu.active_scanout_res != 0u &&
                    g_gpu.active_scanout_res != g_gpu.fb_res_id &&
                    g_gpu.res_tbl[i].res_id == g_gpu.active_scanout_res) {
                    need_scanout_restore = 1;
                }
            }
        }
    }
    if (!has_any) return;

    viogpu_wait_inflight_2d();
    viogpu_wait_inflight_3d();

    if (need_scanout_restore) {
        if (g_gpu.fb_res_id != 0u) {
            (void)viogpu_restore_fb_scanout();
        } else {
            (void)gpu_set_scanout(0u, 0u, 0u, 0u, 0u, 0u);
            ef = irq_save_disable();
            g_gpu.active_scanout_res = 0u;
            g_gpu.active_scanout_x   = 0u;
            g_gpu.active_scanout_y   = 0u;
            g_gpu.active_scanout_w   = 0u;
            g_gpu.active_scanout_h   = 0u;
            irq_restore(ef);
        }
    }

    /* Destroy matching VirGL contexts first so attached resources drop context refs */
    if (g_gpu.ctx_tbl) {
        for (i = 0; i < MAX_TRACKED_CTX; i++) {
            u32 cid = 0u;
            ef = irq_save_disable();
            if (g_gpu.ctx_tbl[i].in_use &&
                owner_matches(g_gpu.ctx_tbl[i].owner_tag, g_gpu.ctx_tbl[i].owner_hdev,
                              close_tag, close_hdev, last_proc_handle, found_proc)) {
                cid = g_gpu.ctx_tbl[i].ctx_id;
                g_gpu.ctx_tbl[i].in_use     = 0u;
                g_gpu.ctx_tbl[i].ctx_id     = 0u;
                g_gpu.ctx_tbl[i].owner_tag  = 0u;
                g_gpu.ctx_tbl[i].owner_hdev = 0u;
            }
            irq_restore(ef);
            if (cid != 0u) {
                (void)gpu_ctx_destroy(cid);
                reaped_ctx++;
            }
        }
    }

    /* Detach, unref, and free PR_SHARED backing for all matching tracked resources */
    if (g_gpu.res_tbl) {
        for (i = 0; i < MAX_TRACKED_RES; i++) {
            u32 rid = 0u, lin = 0u;
            u8 hb = 0u;
            ef = irq_save_disable();
            if (g_gpu.res_tbl[i].in_use &&
                owner_matches(g_gpu.res_tbl[i].owner_tag, g_gpu.res_tbl[i].owner_hdev,
                              close_tag, close_hdev, last_proc_handle, found_proc)) {
                rid = g_gpu.res_tbl[i].res_id;
                lin = g_gpu.res_tbl[i].lin_addr;
                hb  = g_gpu.res_tbl[i].has_backing;
                g_gpu.res_tbl[i].in_use      = 0u;
                g_gpu.res_tbl[i].lin_addr    = 0u;
                g_gpu.res_tbl[i].has_backing = 0u;
                g_gpu.res_tbl[i].owner_tag   = 0u;
                g_gpu.res_tbl[i].owner_hdev  = 0u;
            }
            irq_restore(ef);
            if (rid != 0u) {
                u32 drc = VIRTIO_GPU_RESP_OK_NODATA;
                u32 urc;
                if (hb) drc = gpu_resource_detach_backing(rid);
                urc = gpu_resource_unref(rid);
                /* Only free physical backing pages if host confirmed detach/unref (avoid DMA UAF!) */
                if (lin != 0u && drc == VIRTIO_GPU_RESP_OK_NODATA && urc == VIRTIO_GPU_RESP_OK_NODATA) {
                    free_shared_pages(lin);
                }
                reaped_res++;
            }
        }
    }

    if (reaped_ctx > 0u || reaped_res > 0u) {
        dbg_str("[viogpu9] Reaped closed owner tag="); dbg_hex(close_tag);
        dbg_str(" ctxs="); dbg_dec(reaped_ctx);
        dbg_str(" res="); dbg_dec(reaped_res);
        dbg_str("\r\n");
    }
}

static void viogpu_shutdown(void) {
    u32 ef;
    if (!g_gpu.initialized) return;
    dbg_str("[viogpu9] Shutdown: sent="); dbg_dec(g_gpu.flushes_sent);
    dbg_str(" coalesced="); dbg_dec(g_gpu.flushes_coalesced);
    dbg_str(" irqs="); dbg_dec(g_gpu.irq_count);
    dbg_str(" drains="); dbg_dec(g_gpu.async_irq_drains);
    dbg_str(" s3d_sub="); dbg_dec(g_gpu.s3d_async_submits);
    dbg_str(" s3d_pres="); dbg_dec(g_gpu.s3d_async_presents);
    dbg_str(" s3d_0wait="); dbg_dec(g_gpu.s3d_zero_wait_hits);
    dbg_str(" s3d_fences="); dbg_dec(g_gpu.s3d_gpu_fences);
    dbg_str(" s3d_fwaits="); dbg_dec(g_gpu.s3d_fence_waits);
    dbg_str(" cleaning resources (deferring PCI reset)\r\n");

    /* Quiesce timer & block any new async 2D kicks before waiting/teardown */
    viogpu_cancel_flush_timer();
    ef = irq_save_disable();
    g_viotime_active = 0u;
    g_gpu.sync_waiting++;
    g_gpu.s3d_pend_flush = 0u;
    g_gpu.pend_valid     = 0u;
    g_gpu.cursor_dirty   = 0u;
    irq_restore(ef);

    viogpu_wait_inflight_2d();
    viogpu_wait_inflight_3d();
    if (g_gpu.irq_handle != 0) {
        u32 h = g_gpu.irq_handle;
        ef = irq_save_disable();
        g_gpu.irq_enabled = 0u;
        g_gpu.irq_handle = 0u;
        *g_gpu.ctrlq.avail_flags = VRING_AVAIL_F_NO_INTERRUPT;
        if (g_gpu.isr_cfg) (void)*g_gpu.isr_cfg;
        irq_restore(ef);
        vpicd_ForceDefaultBehavior(h);
    }
    viogpu_cleanup_all_resources();
    /*
     * Do NOT write common_cfg->device_status = 0 during SYSTEM_EXIT!
     * On QEMU 10.0 with `-display dbus,gl=on`, a guest MMIO write to
     * device_status=0 invokes virtio_gpu_gl_reset() on the KVM vCPU thread
     * (no EGL context bound), leaving placeholder surface->texture == 0 and
     * tripping `ui/dbus-listener.c:511: dbus_scanout_texture: Assertion 'tex_id' failed`.
     * All contexts, resources, cursor, scanout, and IRQs are already cleanly
     * quiesced above via virtqueue commands (executed on QEMU's main GL thread),
     * and QEMU performs a safe main-thread reset on VM poweroff/reboot.
     */
    if (g_gpu.pal8)        { free_shared_pages((u32)g_gpu.pal8);   g_gpu.pal8 = 0; }
    if (g_gpu.lut565)      { free_shared_pages((u32)g_gpu.lut565); g_gpu.lut565 = 0; }
    if (g_gpu.dd_vram_lin) { free_shared_pages(g_gpu.dd_vram_lin); g_gpu.dd_vram_lin = 0; g_gpu.dd_vram_size = 0; }
    if (g_gpu.dd_shm_lin)  { free_shared_pages(g_gpu.dd_shm_lin);  g_gpu.dd_shm_lin  = 0; }
    if (g_gpu.ivshm_lin) {
        if (g_gpu.ivshm_size >= 4096u) {
            vmm_PageDecommit(g_gpu.ivshm_lin >> 12, g_gpu.ivshm_size >> 12, 0);
        }
        vmm_PageFree(g_gpu.ivshm_lin, 0);
        g_gpu.ivshm_lin = 0;
    }
    if (g_gpu.ctx_tbl)   { vmm_PageFree((u32)g_gpu.ctx_tbl, 0); g_gpu.ctx_tbl = 0; g_gpu.proc_tbl = 0; }
    if (g_gpu.res_tbl)   { vmm_PageFree((u32)g_gpu.res_tbl, 0); g_gpu.res_tbl = 0; }
    if (g_gpu.cur_fb)    { free_shared_pages((u32)g_gpu.cur_fb); g_gpu.cur_fb = 0; }
    {
        u32 si;
        for (si = S3D_MAX_SLOTS; si > 0u; si--) {
            if (g_gpu.s3d_buf[si - 1u]) {
                vmm_PageFree((u32)g_gpu.s3d_buf[si - 1u], 0);
                g_gpu.s3d_buf[si - 1u] = 0;
            }
        }
    }
    if (g_gpu.s3d_aux_lin) { vmm_PageFree(g_gpu.s3d_aux_lin, 0);     g_gpu.s3d_aux_lin = 0; }
    g_gpu.s3d_enabled   = 0u;
    g_gpu.s3d_num_slots = 0u;
    if (g_gpu.resp_buf)  { vmm_PageFree((u32)g_gpu.resp_buf, 0); g_gpu.resp_buf = 0; }
    if (g_gpu.cmd_buf)   { vmm_PageFree((u32)g_gpu.cmd_buf, 0); g_gpu.cmd_buf = 0; }
    if (g_gpu.curq_lin)  { vmm_PageFree(g_gpu.curq_lin, 0); g_gpu.curq_lin = 0; }
    if (g_gpu.ctrlq_lin) { vmm_PageFree(g_gpu.ctrlq_lin, 0); g_gpu.ctrlq_lin = 0; }
    g_gpu.sync_waiting = 0;
    g_gpu.initialized = 0;
    g_gpu.flags = 0;
}

/* ============================================================================
 * Win32 Ring-3 W32_DEVICEIOCONTROL Handler (\\.\VIOGPU9.VXD)
 * ============================================================================ */
static void set_bytes_ret(dioc_params_t *dp, u32 n) {
    if (dp->lpcbBytesReturned != 0) {
        *(u32 *)dp->lpcbBytesReturned = n;
    }
}

static u32 viogpu_ioctl(dioc_params_t *dp) {
    u32 code;
    u32 rtype;
    if (!dp) return WIN32_ERROR_INVALID_PARAM;
    code = dp->dwIoControlCode;

    if (code == DIOC_OPEN) {
        g_gpu.open_count++;
        proc_on_open(dp->tagProcess);
        return WIN32_NO_ERROR;
    }
    if (code == DIOC_CLOSEHANDLE) {
        u8 found_proc = 0u;
        u8 last_handle = proc_on_close(dp->tagProcess, &found_proc);
        if (g_gpu.open_count > 0) g_gpu.open_count--;
        viogpu_reap_owner(dp->tagProcess, dp->hDevice, last_handle, found_proc);
        return WIN32_NO_ERROR;
    }
    if (!g_gpu.initialized) {
        return WIN32_ERROR_GEN_FAILURE;
    }

    switch (code) {
    case IOCTL_VIOGPU_GET_INFO: {
        viogpu_info_t *out;
        if (!dp->lpvOutBuffer || dp->cbOutBuffer < sizeof(viogpu_info_t))
            return WIN32_ERROR_INSUFFICIENT_BUF;
        out = (viogpu_info_t *)dp->lpvOutBuffer;
        k_memset(out, 0, sizeof(*out));
        out->abi_version  = VIOGPU9_ABI_VERSION;
        out->flags        = g_gpu.flags;
        out->pci_bdf      = ((u32)g_gpu.pci_bus << 8) | ((u32)g_gpu.pci_dev << 3) | g_gpu.pci_func;
        out->irq_line     = g_gpu.irq_line;
        out->feat_lo      = g_gpu.feat_lo;
        out->feat_hi      = g_gpu.feat_hi;
        out->num_scanouts = g_gpu.num_scanouts;
        out->num_capsets  = g_gpu.num_capsets;
        out->display_w    = g_gpu.display_w;
        out->display_h    = g_gpu.display_h;
        out->cur_w        = g_gpu.cur_w;
        out->cur_h        = g_gpu.cur_h;
        out->cur_bpp      = g_gpu.cur_bpp;
        out->cur_stride   = g_gpu.cur_stride;
        out->fb_linear    = g_gpu.fb_lin;
        out->fb_size      = g_gpu.fb_size;
        out->fb_res_id    = g_gpu.fb_res_id;
        out->cmd_count    = g_gpu.cmd_count;
        out->err_count    = g_gpu.err_count;
        set_bytes_ret(dp, sizeof(*out));
        return WIN32_NO_ERROR;
    }

    case IOCTL_VIOGPU_SET_MODE: {
        viogpu_mode_req_t *in;
        viogpu_mode_resp_t *out;
        if (!dp->lpvInBuffer || dp->cbInBuffer < sizeof(viogpu_mode_req_t))
            return WIN32_ERROR_INVALID_PARAM;
        in = (viogpu_mode_req_t *)dp->lpvInBuffer;
        if (viogpu_set_mode(in->width, in->height, in->bpp) != 0)
            return WIN32_ERROR_GEN_FAILURE;
        if (dp->lpvOutBuffer && dp->cbOutBuffer >= sizeof(viogpu_mode_resp_t)) {
            out = (viogpu_mode_resp_t *)dp->lpvOutBuffer;
            out->width     = g_gpu.cur_w;
            out->height    = g_gpu.cur_h;
            out->bpp       = g_gpu.cur_bpp;
            out->stride    = g_gpu.cur_stride;
            out->fb_linear = g_gpu.fb_lin;
            out->fb_size   = g_gpu.fb_size;
            out->res_id    = g_gpu.fb_res_id;
            out->reserved  = 0;
            set_bytes_ret(dp, sizeof(*out));
        }
        return WIN32_NO_ERROR;
    }

    case IOCTL_VIOGPU_FLUSH_2D: {
        viogpu_rect_req_t *in = (viogpu_rect_req_t *)dp->lpvInBuffer;
        u32 x = 0, y = 0, w = 0, h = 0;
        if (in && dp->cbInBuffer >= sizeof(*in)) {
            x = in->x; y = in->y; w = in->width; h = in->height;
        }
        return (viogpu_flush_2d(x, y, w, h) == 0) ? WIN32_NO_ERROR : WIN32_ERROR_GEN_FAILURE;
    }

    case IOCTL_VIOGPU_DRAW_TEST_PATTERN: {
        u32 var = 0;
        if (dp->lpvInBuffer && dp->cbInBuffer >= 4u) var = *(u32 *)dp->lpvInBuffer;
        return (viogpu_draw_test_pattern(var) == 0) ? WIN32_NO_ERROR : WIN32_ERROR_GEN_FAILURE;
    }

    case IOCTL_VIOGPU_CURSOR_SET: {
        viogpu_cursor_req_t *in;
        if (!dp->lpvInBuffer || dp->cbInBuffer < sizeof(*in))
            return WIN32_ERROR_INVALID_PARAM;
        in = (viogpu_cursor_req_t *)dp->lpvInBuffer;
        return (viogpu_cursor_update(in->hot_x, in->hot_y, in->x, in->y,
                                     in->visible, in->pixels) == 0)
               ? WIN32_NO_ERROR : WIN32_ERROR_GEN_FAILURE;
    }

    case IOCTL_VIOGPU_CURSOR_MOVE: {
        viogpu_cursor_move_t *in;
        if (!dp->lpvInBuffer || dp->cbInBuffer < sizeof(*in))
            return WIN32_ERROR_INVALID_PARAM;
        in = (viogpu_cursor_move_t *)dp->lpvInBuffer;
        return (viogpu_cursor_move(in->x, in->y, in->visible) == 0)
               ? WIN32_NO_ERROR : WIN32_ERROR_GEN_FAILURE;
    }

    case IOCTL_VIOGPU_SET_PALETTE: {
        viogpu_pal_req_t *in;
        u32 i, st, cnt;
        if (!dp->lpvInBuffer || dp->cbInBuffer < sizeof(*in))
            return WIN32_ERROR_INVALID_PARAM;
        in = (viogpu_pal_req_t *)dp->lpvInBuffer;
        st = in->start;
        cnt = in->count;
        if (st >= 256u || viogpu_ensure_pal8() != 0) return WIN32_NO_ERROR;
        if (cnt > 256u - st) cnt = 256u - st;
        for (i = 0; i < cnt; i++) {
            u32 v = in->entries[i];
            if (in->flags & 1u) {
                /* Win32 PALETTEENTRY: peRed=bits0..7, peGreen=bits8..15, peBlue=bits16..23 -> BGRX */
                v = ((v & 0xFFu) << 16) | (v & 0x0000FF00u) | ((v >> 16) & 0xFFu);
            }
            g_gpu.pal8[st + i] = v & 0x00FFFFFFu;
        }
        if (g_gpu.cur_bpp == 8u && g_gpu.fb_res_id != 0) {
            (void)viogpu_flush_2d(0u, 0u, g_gpu.cur_w, g_gpu.cur_h);
        }
        return WIN32_NO_ERROR;
    }

    /* ==================== VirGL 3D Bridge IOCTLs ==================== */
    case IOCTL_VIOGPU_GET_CAPSET_INFO: {
        virtio_gpu_get_capset_info_t *req;
        virtio_gpu_resp_capset_info_t *resp;
        viogpu_capset_info_t *out;
        u32 idx;
        if (!(g_gpu.flags & VIOGPU_FLAG_VIRGL)) return WIN32_ERROR_NOT_SUPPORTED;
        if (!dp->lpvInBuffer || dp->cbInBuffer < 4u ||
            !dp->lpvOutBuffer || dp->cbOutBuffer < sizeof(*out))
            return WIN32_ERROR_INVALID_PARAM;

        idx = *(u32 *)dp->lpvInBuffer;
        if (!ctrl_sync_acquire()) return WIN32_ERROR_GEN_FAILURE;
        req  = (virtio_gpu_get_capset_info_t *)g_gpu.cmd_buf;
        resp = (virtio_gpu_resp_capset_info_t *)g_gpu.resp_buf;
        k_memset(req, 0, sizeof(*req));
        req->hdr.type     = VIRTIO_GPU_CMD_GET_CAPSET_INFO;
        req->capset_index = idx;
        rtype = gpu_ctrl_cmd_locked(sizeof(*req), sizeof(*resp), 2000u);

        out = (viogpu_capset_info_t *)dp->lpvOutBuffer;
        out->capset_id   = resp->capset_id;
        out->max_version = resp->capset_max_version;
        out->max_size    = resp->capset_max_size;
        out->resp_type   = rtype;
        ctrl_sync_release();

        set_bytes_ret(dp, sizeof(*out));
        return (rtype == VIRTIO_GPU_RESP_OK_CAPSET_INFO) ? WIN32_NO_ERROR : WIN32_ERROR_GEN_FAILURE;
    }

    case IOCTL_VIOGPU_GET_CAPSET: {
        viogpu_capset_req_t *in;
        virtio_gpu_get_capset_t *req;
        u32 copy_len, csid, csver;
        if (!(g_gpu.flags & VIOGPU_FLAG_VIRGL)) return WIN32_ERROR_NOT_SUPPORTED;
        if (!dp->lpvInBuffer || dp->cbInBuffer < sizeof(*in) ||
            !dp->lpvOutBuffer || dp->cbOutBuffer == 0)
            return WIN32_ERROR_INVALID_PARAM;

        in = (viogpu_capset_req_t *)dp->lpvInBuffer;
        csid  = in->capset_id;
        csver = in->capset_version;
        copy_len = dp->cbOutBuffer;
        if (copy_len > DMA_RESP_MAX - sizeof(virtio_gpu_resp_capset_t))
            copy_len = DMA_RESP_MAX - sizeof(virtio_gpu_resp_capset_t);

        if (!ctrl_sync_acquire()) return WIN32_ERROR_GEN_FAILURE;
        req = (virtio_gpu_get_capset_t *)g_gpu.cmd_buf;
        k_memset(req, 0, sizeof(*req));
        req->hdr.type       = VIRTIO_GPU_CMD_GET_CAPSET;
        req->capset_id      = csid;
        req->capset_version = csver;
        rtype = gpu_ctrl_cmd_locked(sizeof(*req), sizeof(virtio_gpu_resp_capset_t) + copy_len, 2000u);
        if (rtype != VIRTIO_GPU_RESP_OK_CAPSET) {
            ctrl_sync_release();
            return WIN32_ERROR_GEN_FAILURE;
        }

        k_memcpy((void *)dp->lpvOutBuffer,
                 g_gpu.resp_buf + sizeof(virtio_gpu_resp_capset_t), copy_len);
        ctrl_sync_release();

        set_bytes_ret(dp, copy_len);
        return WIN32_NO_ERROR;
    }

    case IOCTL_VIOGPU_CTX_CREATE: {
        viogpu_ctx_create_t *in;
        virtio_gpu_ctx_create_t *req;
        u32 req_cid, cid, nlen, ef;
        if (!(g_gpu.flags & VIOGPU_FLAG_VIRGL)) return WIN32_ERROR_NOT_SUPPORTED;
        if (!dp->lpvInBuffer || dp->cbInBuffer < sizeof(*in))
            return WIN32_ERROR_INVALID_PARAM;

        in = (viogpu_ctx_create_t *)dp->lpvInBuffer;
        req_cid = in->ctx_id;
        nlen = k_strnlen(in->name, 64u);
        ef = irq_save_disable();
        if (req_cid != 0u) {
            cid = req_cid;
            if (cid >= g_gpu.next_ctx_id && cid < 0xFFFFFFFFUL) {
                g_gpu.next_ctx_id = cid + 1u;
            }
        } else {
            cid = g_gpu.next_ctx_id++;
            if (g_gpu.next_ctx_id == 0u) g_gpu.next_ctx_id = 1u;
        }
        irq_restore(ef);

        if (!ctrl_sync_acquire()) return WIN32_ERROR_GEN_FAILURE;
        req = (virtio_gpu_ctx_create_t *)g_gpu.cmd_buf;
        k_memset(req, 0, sizeof(*req));
        req->hdr.type     = VIRTIO_GPU_CMD_CTX_CREATE;
        req->hdr.ctx_id   = cid;
        req->nlen         = nlen;
        req->context_init = in->context_init;
        if (nlen > 0) k_memcpy(req->debug_name, in->name, nlen);

        rtype = gpu_ctrl_cmd_locked(sizeof(*req), sizeof(virtio_gpu_ctrl_hdr_t), 3000u);
        ctrl_sync_release();
        if (rtype != VIRTIO_GPU_RESP_OK_NODATA) return WIN32_ERROR_GEN_FAILURE;

        ctx_track_slot(cid, dp->tagProcess, dp->hDevice);
        if (dp->lpvOutBuffer && dp->cbOutBuffer >= 4u) {
            *(u32 *)dp->lpvOutBuffer = cid;
            set_bytes_ret(dp, 4u);
        }
        return WIN32_NO_ERROR;
    }

    case IOCTL_VIOGPU_CTX_DESTROY: {
        u32 cid;
        if (!(g_gpu.flags & VIOGPU_FLAG_VIRGL)) return WIN32_ERROR_NOT_SUPPORTED;
        if (!dp->lpvInBuffer || dp->cbInBuffer < 4u) return WIN32_ERROR_INVALID_PARAM;

        cid = *(u32 *)dp->lpvInBuffer;
        ctx_remove_slot(cid);
        rtype = gpu_ctx_destroy(cid);
        return (rtype == VIRTIO_GPU_RESP_OK_NODATA) ? WIN32_NO_ERROR : WIN32_ERROR_GEN_FAILURE;
    }

    case IOCTL_VIOGPU_RES_CREATE_3D: {
        viogpu_res_create_3d_t *in;
        viogpu_res_info_t *out;
        virtio_gpu_resource_create_3d_t *req;
        u32 rid, lin = 0, ef;
        u8 has_back = 0;

        if (!(g_gpu.flags & VIOGPU_FLAG_VIRGL)) return WIN32_ERROR_NOT_SUPPORTED;
        if (!dp->lpvInBuffer || dp->cbInBuffer < sizeof(*in) ||
            !dp->lpvOutBuffer || dp->cbOutBuffer < sizeof(*out))
            return WIN32_ERROR_INVALID_PARAM;

        in = (viogpu_res_create_3d_t *)dp->lpvInBuffer;
        /* P0-3: Cap backing_size to prevent page-count overflow / PR_SHARED exhaustion */
        if (in->backing_size > (64u * 1024u * 1024u)) {
            return WIN32_ERROR_INVALID_PARAM;
        }

        ef = irq_save_disable();
        rid = g_gpu.next_res_id++;
        if (g_gpu.next_res_id < RES_ID_FIRST_DYN) g_gpu.next_res_id = RES_ID_FIRST_DYN;
        irq_restore(ef);

        if (!ctrl_sync_acquire()) return WIN32_ERROR_GEN_FAILURE;
        req = (virtio_gpu_resource_create_3d_t *)g_gpu.cmd_buf;
        k_memset(req, 0, sizeof(*req));
        req->hdr.type    = VIRTIO_GPU_CMD_RESOURCE_CREATE_3D;
        req->resource_id = rid;
        req->target      = in->target;
        req->format      = in->format;
        req->bind        = in->bind;
        req->width       = in->width;
        req->height      = in->height;
        req->depth       = (in->depth > 0) ? in->depth : 1u;
        req->array_size  = (in->array_size > 0) ? in->array_size : 1u;
        req->last_level  = in->last_level;
        req->nr_samples  = in->nr_samples;
        req->flags       = in->flags;

        rtype = gpu_ctrl_cmd_locked(sizeof(*req), sizeof(virtio_gpu_ctrl_hdr_t), 3000u);
        ctrl_sync_release();
        if (rtype != VIRTIO_GPU_RESP_OK_NODATA) return WIN32_ERROR_GEN_FAILURE;

        if (in->backing_size > 0) {
            lin = alloc_shared_pages(in->backing_size);
            if (!lin) {
                gpu_resource_unref(rid);
                return WIN32_ERROR_OUTOFMEMORY;
            }
            rtype = gpu_attach_backing_linear(rid, lin, in->backing_size);
            if (rtype != VIRTIO_GPU_RESP_OK_NODATA) {
                gpu_resource_unref(rid);
                free_shared_pages(lin);
                return WIN32_ERROR_GEN_FAILURE;
            }
            has_back = 1;
        }

        if (!res_alloc_slot(rid, lin, in->backing_size, 1u, has_back,
                            dp->tagProcess, dp->hDevice)) {
            dbg_str("[viogpu9] res_alloc_slot FULL!\r\n");
            if (has_back) gpu_resource_detach_backing(rid);
            gpu_resource_unref(rid);
            if (lin) free_shared_pages(lin);
            return WIN32_ERROR_OUTOFMEMORY;
        }

        out = (viogpu_res_info_t *)dp->lpvOutBuffer;
        out->res_id         = rid;
        out->backing_linear = lin;
        out->backing_size   = in->backing_size;
        out->resp_type      = rtype;
        set_bytes_ret(dp, sizeof(*out));
        return WIN32_NO_ERROR;
    }

    case IOCTL_VIOGPU_RES_UNREF: {
        u32 rid, lin = 0u, ef;
        u8 hb = 0u;
        if (!dp->lpvInBuffer || dp->cbInBuffer < 4u) return WIN32_ERROR_INVALID_PARAM;
        rid = *(u32 *)dp->lpvInBuffer;
        /* P1-4: Protect reserved cursor & active 2D framebuffer resources */
        if (rid == 0u || rid == RES_ID_CURSOR ||
            (g_gpu.fb_res_id != 0u && rid == g_gpu.fb_res_id)) {
            return WIN32_ERROR_INVALID_PARAM;
        }
        if (rid == g_gpu.active_scanout_res) {
            if (g_gpu.fb_res_id != 0u) {
                (void)viogpu_restore_fb_scanout();
            } else {
                (void)gpu_set_scanout(0u, 0u, 0u, 0u, 0u, 0u);
                ef = irq_save_disable();
                g_gpu.active_scanout_res = 0u;
                g_gpu.active_scanout_x   = 0u;
                g_gpu.active_scanout_y   = 0u;
                g_gpu.active_scanout_w   = 0u;
                g_gpu.active_scanout_h   = 0u;
                g_gpu.s3d_pend_flush     = 0u;
                irq_restore(ef);
            }
        }
        if (res_take_slot(rid, &lin, &hb)) {
            u32 drc = VIRTIO_GPU_RESP_OK_NODATA;
            u32 urc;
            if (hb) drc = gpu_resource_detach_backing(rid);
            urc = gpu_resource_unref(rid);
            if (lin && drc == VIRTIO_GPU_RESP_OK_NODATA && urc == VIRTIO_GPU_RESP_OK_NODATA) {
                free_shared_pages(lin);
            }
        } else {
            gpu_resource_unref(rid);
        }
        return WIN32_NO_ERROR;
    }

    case IOCTL_VIOGPU_CTX_ATTACH:
    case IOCTL_VIOGPU_CTX_DETACH: {
        viogpu_ctx_res_t *in;
        virtio_gpu_ctx_resource_t *req;
        u32 cid, rid;
        if (!(g_gpu.flags & VIOGPU_FLAG_VIRGL)) return WIN32_ERROR_NOT_SUPPORTED;
        if (!dp->lpvInBuffer || dp->cbInBuffer < sizeof(*in))
            return WIN32_ERROR_INVALID_PARAM;

        in = (viogpu_ctx_res_t *)dp->lpvInBuffer;
        cid = in->ctx_id;
        rid = in->res_id;
        if (!ctrl_sync_acquire()) return WIN32_ERROR_GEN_FAILURE;
        req = (virtio_gpu_ctx_resource_t *)g_gpu.cmd_buf;
        k_memset(req, 0, sizeof(*req));
        req->hdr.type    = (code == IOCTL_VIOGPU_CTX_ATTACH)
                           ? VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE
                           : VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE;
        req->hdr.ctx_id  = cid;
        req->resource_id = rid;
        rtype = gpu_ctrl_cmd_locked(sizeof(*req), sizeof(virtio_gpu_ctrl_hdr_t), 2000u);
        ctrl_sync_release();
        return (rtype == VIRTIO_GPU_RESP_OK_NODATA) ? WIN32_NO_ERROR : WIN32_ERROR_GEN_FAILURE;
    }

    case IOCTL_VIOGPU_TRANSFER_TO_3D:
    case IOCTL_VIOGPU_TRANSFER_FROM_3D: {
        viogpu_xfer_3d_t *in;
        virtio_gpu_transfer_host_3d_t *req;
        if (!(g_gpu.flags & VIOGPU_FLAG_VIRGL)) return WIN32_ERROR_NOT_SUPPORTED;
        if (!dp->lpvInBuffer || dp->cbInBuffer < sizeof(*in))
            return WIN32_ERROR_INVALID_PARAM;

        in = (viogpu_xfer_3d_t *)dp->lpvInBuffer;
        if (!ctrl_sync_acquire()) return WIN32_ERROR_GEN_FAILURE;
        req = (virtio_gpu_transfer_host_3d_t *)g_gpu.cmd_buf;
        k_memset(req, 0, sizeof(*req));
        req->hdr.type     = (code == IOCTL_VIOGPU_TRANSFER_TO_3D)
                            ? VIRTIO_GPU_CMD_TRANSFER_TO_HOST_3D
                            : VIRTIO_GPU_CMD_TRANSFER_FROM_HOST_3D;
        /* QEMU virgl_renderer_transfer_{write,read}_iov executes synchronously
         * in FIFO GL order; setting VIRTIO_GPU_FLAG_FENCE only adds QEMU's
         * 10 ms virgl_fence_poll timer stall on real hardware GPUs! */
        req->hdr.flags    = 0u;
        req->hdr.fence_id = 0u;
        req->hdr.ctx_id   = in->ctx_id;
        req->box.x        = in->x;
        req->box.y        = in->y;
        req->box.z        = in->z;
        req->box.w        = in->w;
        req->box.h        = in->h;
        req->box.d        = (in->d > 0) ? in->d : 1u;
        ((u32 *)&req->offset)[0] = in->offset_lo;
        ((u32 *)&req->offset)[1] = in->offset_hi;
        req->resource_id  = in->res_id;
        req->level        = in->level;
        req->stride       = in->stride;
        req->layer_stride = in->layer_stride;

        rtype = gpu_ctrl_cmd_locked(sizeof(*req), sizeof(virtio_gpu_ctrl_hdr_t), 5000u);
        ctrl_sync_release();
        return (rtype == VIRTIO_GPU_RESP_OK_NODATA) ? WIN32_NO_ERROR : WIN32_ERROR_GEN_FAILURE;
    }

    case IOCTL_VIOGPU_SUBMIT_3D: {
        viogpu_submit_3d_t *in;
        virtio_gpu_cmd_submit_t *req;
        u32 sz, cid, max_sz;
        int sync_flag;
        if (!(g_gpu.flags & VIOGPU_FLAG_VIRGL)) return WIN32_ERROR_NOT_SUPPORTED;
        if (!dp->lpvInBuffer || dp->cbInBuffer < sizeof(*in))
            return WIN32_ERROR_INVALID_PARAM;

        in = (viogpu_submit_3d_t *)dp->lpvInBuffer;
        sz = in->size;
        sync_flag = (in->ctx_id & VIOGPU_SUBMIT_F_SYNC) != 0u;
        cid = in->ctx_id & ~VIOGPU_SUBMIT_F_SYNC;
        if (sync_flag && sz == 0u) {
            viogpu_wait_inflight_3d();
            return WIN32_NO_ERROR;
        }
        max_sz = (g_gpu.s3d_enabled ? g_gpu.s3d_buf_bytes : DMA_CMD_MAX) - sizeof(*req);
        /* P0-1: Wraparound-safe 32-bit bounds check */
        if (sz == 0u || (sz & 3u) != 0u ||
            sz > dp->cbInBuffer - sizeof(*in) ||
            sz > max_sz) {
            return WIN32_ERROR_INVALID_PARAM;
        }

        if (g_gpu.s3d_enabled) {
            u32 rc = gpu_submit_3d_async(cid, (const u8 *)dp->lpvInBuffer + sizeof(*in), sz);
            if (rc == WIN32_NO_ERROR && sync_flag) {
                viogpu_wait_inflight_3d();
            }
            return rc;
        }

        if (!ctrl_sync_acquire()) return WIN32_ERROR_GEN_FAILURE;
        req = (virtio_gpu_cmd_submit_t *)g_gpu.cmd_buf;
        k_memset(req, 0, sizeof(*req));
        req->hdr.type     = VIRTIO_GPU_CMD_SUBMIT_3D;
        /* GL commands execute strictly in-order before subsequent transfers;
         * omitting VIRTIO_GPU_FLAG_FENCE avoids QEMU's 10 ms fence_poll stall! */
        req->hdr.flags    = 0u;
        req->hdr.fence_id = 0u;
        req->hdr.ctx_id   = cid;
        req->size         = sz;
        k_memcpy(g_gpu.cmd_buf + sizeof(*req),
                 (const u8 *)dp->lpvInBuffer + sizeof(*in), sz);

        rtype = gpu_ctrl_cmd_locked(sizeof(*req) + sz, sizeof(virtio_gpu_ctrl_hdr_t), 5000u);
        ctrl_sync_release();
        return (rtype == VIRTIO_GPU_RESP_OK_NODATA) ? WIN32_NO_ERROR : WIN32_ERROR_GEN_FAILURE;
    }

    case IOCTL_VIOGPU_SET_SCANOUT_RES: {
        viogpu_scanout_req_t req_in;
        u32 target_res, ef;
        if (!dp->lpvInBuffer || dp->cbInBuffer < sizeof(req_in))
            return WIN32_ERROR_INVALID_PARAM;
        k_memcpy(&req_in, (const void *)dp->lpvInBuffer, sizeof(req_in));
        if (req_in.scanout_id >= VIRTIO_GPU_MAX_SCANOUTS)
            return WIN32_ERROR_INVALID_PARAM;
        target_res = (req_in.res_id != 0u) ? req_in.res_id : g_gpu.fb_res_id;

        ef = irq_save_disable();
        g_gpu.sync_waiting++;
        irq_restore(ef);

        viogpu_wait_inflight_2d();
        if (target_res != 0u && target_res == g_gpu.fb_res_id && req_in.scanout_id == 0u) {
            rtype = viogpu_restore_fb_scanout();
        } else {
            rtype = gpu_set_scanout(req_in.scanout_id, target_res, req_in.x, req_in.y, req_in.width, req_in.height);
            if (rtype == VIRTIO_GPU_RESP_OK_NODATA && req_in.scanout_id == 0u) {
                u32 now_ms = vmm_GetSystemTime();
                ef = irq_save_disable();
                g_gpu.active_scanout_res = target_res;
                g_gpu.active_scanout_x   = req_in.x;
                g_gpu.active_scanout_y   = req_in.y;
                g_gpu.active_scanout_w   = req_in.width;
                g_gpu.active_scanout_h   = req_in.height;
                if (target_res != g_gpu.fb_res_id) {
                    g_gpu.pend_valid = 0u;
                    g_gpu.s3d_last_present_ms = now_ms;
                }
                irq_restore(ef);
            }
        }

        ef = irq_save_disable();
        if (g_gpu.sync_waiting > 0) g_gpu.sync_waiting--;
        irq_restore(ef);

        return (rtype == VIRTIO_GPU_RESP_OK_NODATA) ? WIN32_NO_ERROR : WIN32_ERROR_GEN_FAILURE;
    }

    case IOCTL_VIOGPU_FLUSH_RES: {
        viogpu_flush_res_t *in;
        if (!dp->lpvInBuffer || dp->cbInBuffer < sizeof(*in))
            return WIN32_ERROR_INVALID_PARAM;
        in = (viogpu_flush_res_t *)dp->lpvInBuffer;
        rtype = gpu_resource_flush(in->res_id, in->x, in->y, in->width, in->height);
        return (rtype == VIRTIO_GPU_RESP_OK_NODATA) ? WIN32_NO_ERROR : WIN32_ERROR_GEN_FAILURE;
    }

    case IOCTL_VIOGPU_PRESENT_3D: {
        viogpu_scanout_req_t req_in;
        u32 ef;
        int need_bind;
        if (!dp->lpvInBuffer || dp->cbInBuffer < sizeof(req_in))
            return WIN32_ERROR_INVALID_PARAM;
        k_memcpy(&req_in, (const void *)dp->lpvInBuffer, sizeof(req_in));
        if (req_in.res_id == 0u || req_in.scanout_id >= VIRTIO_GPU_MAX_SCANOUTS)
            return WIN32_ERROR_INVALID_PARAM;
        if (req_in.scanout_id == 0u && req_in.res_id != g_gpu.fb_res_id) {
            g_gpu.s3d_last_present_ms = vmm_GetSystemTime();
        }

        need_bind = (req_in.scanout_id != 0u) ||
                    (g_gpu.active_scanout_res != req_in.res_id) ||
                    (g_gpu.active_scanout_x != req_in.x) ||
                    (g_gpu.active_scanout_y != req_in.y) ||
                    (g_gpu.active_scanout_w != req_in.width) ||
                    (g_gpu.active_scanout_h != req_in.height);

        if (need_bind) {
            ef = irq_save_disable();
            g_gpu.sync_waiting++;
            irq_restore(ef);

            viogpu_wait_inflight_2d();
            rtype = gpu_set_scanout(req_in.scanout_id, req_in.res_id,
                                    req_in.x, req_in.y, req_in.width, req_in.height);
            ef = irq_save_disable();
            if (rtype == VIRTIO_GPU_RESP_OK_NODATA && req_in.scanout_id == 0u) {
                g_gpu.active_scanout_res = req_in.res_id;
                g_gpu.active_scanout_x   = req_in.x;
                g_gpu.active_scanout_y   = req_in.y;
                g_gpu.active_scanout_w   = req_in.width;
                g_gpu.active_scanout_h   = req_in.height;
                if (req_in.res_id != g_gpu.fb_res_id) {
                    g_gpu.pend_valid = 0u;
                }
            }
            if (g_gpu.sync_waiting > 0) g_gpu.sync_waiting--;
            irq_restore(ef);

            if (rtype != VIRTIO_GPU_RESP_OK_NODATA) return WIN32_ERROR_GEN_FAILURE;
        }
        if (g_gpu.s3d_enabled) {
            return gpu_present_3d_async(req_in.res_id, req_in.x, req_in.y, req_in.width, req_in.height);
        }
        rtype = gpu_resource_flush(req_in.res_id, req_in.x, req_in.y, req_in.width, req_in.height);
        return (rtype == VIRTIO_GPU_RESP_OK_NODATA) ? WIN32_NO_ERROR : WIN32_ERROR_GEN_FAILURE;
    }

    case IOCTL_VIOGPU_SUBMIT_AND_PRESENT_3D: {
        viogpu_submit_present_3d_t req_in;
        u32 sz, cid, max_sz, ef;
        int sync_flag, need_bind;
        if (!dp->lpvInBuffer || dp->cbInBuffer < sizeof(req_in))
            return WIN32_ERROR_INVALID_PARAM;
        k_memcpy(&req_in, (const void *)dp->lpvInBuffer, sizeof(req_in));
        if (req_in.res_id == 0u || req_in.scanout_id >= VIRTIO_GPU_MAX_SCANOUTS)
            return WIN32_ERROR_INVALID_PARAM;
        if (req_in.scanout_id == 0u && req_in.res_id != g_gpu.fb_res_id) {
            g_gpu.s3d_last_present_ms = vmm_GetSystemTime();
        }

        sz = req_in.size;
        sync_flag = (req_in.ctx_id & VIOGPU_SUBMIT_F_SYNC) != 0u;
        cid = req_in.ctx_id & ~VIOGPU_SUBMIT_F_SYNC;
        if (sz > 0u) {
            if (!(g_gpu.flags & VIOGPU_FLAG_VIRGL)) return WIN32_ERROR_NOT_SUPPORTED;
            max_sz = (g_gpu.s3d_enabled ? g_gpu.s3d_buf_bytes : DMA_CMD_MAX) - sizeof(virtio_gpu_cmd_submit_t);
            if ((sz & 3u) != 0u || sz > dp->cbInBuffer - sizeof(req_in) || sz > max_sz) {
                return WIN32_ERROR_INVALID_PARAM;
            }
        }

        need_bind = (req_in.scanout_id != 0u) ||
                    (g_gpu.active_scanout_res != req_in.res_id) ||
                    (g_gpu.active_scanout_x != req_in.x) ||
                    (g_gpu.active_scanout_y != req_in.y) ||
                    (g_gpu.active_scanout_w != req_in.width) ||
                    (g_gpu.active_scanout_h != req_in.height);

        /* Ultra-fast 1-kick path (steady-state fullscreen frames): SUBMIT_3D + RESOURCE_FLUSH in 1 doorbell! */
        if (!need_bind && g_gpu.s3d_enabled) {
            u32 rc = gpu_submit_and_present_3d_async(cid, (const u8 *)dp->lpvInBuffer + sizeof(req_in), sz,
                                                     req_in.res_id, req_in.x, req_in.y, req_in.width, req_in.height);
            if (rc == WIN32_NO_ERROR && sync_flag) {
                viogpu_wait_inflight_3d();
            }
            return rc;
        }

        /* Fallback path (first frame bind / resolution switch / sync 3D mode):
         * Submit VirGL commands FIRST (contains bb -> pres copy), then bind scanout, then flush! */
        if (sz > 0u) {
            if (g_gpu.s3d_enabled) {
                u32 rc = gpu_submit_3d_async(cid, (const u8 *)dp->lpvInBuffer + sizeof(req_in), sz);
                if (rc != WIN32_NO_ERROR) return rc;
            } else {
                virtio_gpu_cmd_submit_t *req;
                if (!ctrl_sync_acquire()) return WIN32_ERROR_GEN_FAILURE;
                req = (virtio_gpu_cmd_submit_t *)g_gpu.cmd_buf;
                k_memset(req, 0, sizeof(*req));
                req->hdr.type     = VIRTIO_GPU_CMD_SUBMIT_3D;
                req->hdr.flags    = 0u;
                req->hdr.fence_id = 0u;
                req->hdr.ctx_id   = cid;
                req->size         = sz;
                k_memcpy(g_gpu.cmd_buf + sizeof(*req),
                         (const u8 *)dp->lpvInBuffer + sizeof(req_in), sz);
                rtype = gpu_ctrl_cmd_locked(sizeof(*req) + sz, sizeof(virtio_gpu_ctrl_hdr_t), 5000u);
                ctrl_sync_release();
                if (rtype != VIRTIO_GPU_RESP_OK_NODATA) return WIN32_ERROR_GEN_FAILURE;
            }
        }

        if (need_bind) {
            ef = irq_save_disable();
            g_gpu.sync_waiting++;
            irq_restore(ef);

            viogpu_wait_inflight_2d();
            rtype = gpu_set_scanout(req_in.scanout_id, req_in.res_id,
                                    req_in.x, req_in.y, req_in.width, req_in.height);
            ef = irq_save_disable();
            if (rtype == VIRTIO_GPU_RESP_OK_NODATA && req_in.scanout_id == 0u) {
                g_gpu.active_scanout_res = req_in.res_id;
                g_gpu.active_scanout_x   = req_in.x;
                g_gpu.active_scanout_y   = req_in.y;
                g_gpu.active_scanout_w   = req_in.width;
                g_gpu.active_scanout_h   = req_in.height;
                if (req_in.res_id != g_gpu.fb_res_id) {
                    g_gpu.pend_valid = 0u;
                }
            }
            if (g_gpu.sync_waiting > 0) g_gpu.sync_waiting--;
            irq_restore(ef);

            if (rtype != VIRTIO_GPU_RESP_OK_NODATA) return WIN32_ERROR_GEN_FAILURE;
        }

        if (g_gpu.s3d_enabled) {
            u32 rc = gpu_present_3d_async(req_in.res_id, req_in.x, req_in.y, req_in.width, req_in.height);
            if (rc == WIN32_NO_ERROR && sync_flag) {
                viogpu_wait_inflight_3d();
            }
            return rc;
        }
        rtype = gpu_resource_flush(req_in.res_id, req_in.x, req_in.y, req_in.width, req_in.height);
        return (rtype == VIRTIO_GPU_RESP_OK_NODATA) ? WIN32_NO_ERROR : WIN32_ERROR_GEN_FAILURE;
    }

    case IOCTL_VIOGPU_MAP_PORTAL_SHM: {
        viogpu_portal_shm_t *out;
        if (!dp->lpvOutBuffer || dp->cbOutBuffer < sizeof(*out))
            return WIN32_ERROR_INSUFFICIENT_BUF;

        if (!g_gpu.ivshm_found) {
            viogpu_probe_ivshm();
        }
        if (!g_gpu.ivshm_found || !g_gpu.ivshm_phys || g_gpu.ivshm_size < 0x00100000UL) {
            return WIN32_ERROR_NOT_SUPPORTED;
        }

        viogpu_ensure_ivshm_enabled();

        if (!g_gpu.ivshm_lin) {
            if (!ctrl_sync_acquire()) return WIN32_ERROR_GEN_FAILURE;
            if (!g_gpu.ivshm_lin) {
                u32 npages = g_gpu.ivshm_size >> 12;
                u32 lin = vmm_PageReserve(PR_SHARED, npages, 0);
                if (!lin || lin == 0xFFFFFFFFUL) {
                    ctrl_sync_release();
                    dbg_str("[viogpu9] IVSHMEM _PageReserve failed\r\n");
                    return WIN32_ERROR_OUTOFMEMORY;
                }
                if (!vmm_PageCommitPhys(lin >> 12, npages, g_gpu.ivshm_phys >> 12,
                                        PC_INCR | PC_WRITEABLE | PC_USER)) {
                    vmm_PageFree(lin, 0);
                    ctrl_sync_release();
                    dbg_str("[viogpu9] IVSHMEM _PageCommitPhys failed\r\n");
                    return WIN32_ERROR_GEN_FAILURE;
                }
                g_gpu.ivshm_lin = lin;
                dbg_str("[viogpu9] Mapped IVSHMEM 1AF4:1110 BAR2 phys=");
                dbg_hex(g_gpu.ivshm_phys); dbg_str(" -> PR_SHARED lin=");
                dbg_hex(lin); dbg_str(" sz="); dbg_hex(g_gpu.ivshm_size); dbg_str("\r\n");
            }
            ctrl_sync_release();
        }

        out = (viogpu_portal_shm_t *)dp->lpvOutBuffer;
        out->linear_addr = g_gpu.ivshm_lin;
        out->size_bytes  = g_gpu.ivshm_size;
        out->phys_addr   = g_gpu.ivshm_phys;
        out->pci_bdf     = ((u32)g_gpu.ivshm_bus << 8) | ((u32)g_gpu.ivshm_dev << 3) | g_gpu.ivshm_func;
        set_bytes_ret(dp, sizeof(*out));
        if (!g_gpu.dynamic_loaded && !g_viotime_hooked) {
            viogpu_init_tsc_timer();
        }
        return WIN32_NO_ERROR;
    }

    case IOCTL_VIOGPU_DBG_LOG: {
        if (dp->lpvInBuffer && dp->cbInBuffer > 0) {
            const char *s = (const char *)dp->lpvInBuffer;
            u32 n = dp->cbInBuffer;
            u32 i;
            if (n > 256u) n = 256u;
            for (i = 0; i < n && s[i]; i++) dbg_char(s[i]);
        }
        return WIN32_NO_ERROR;
    }

    default:
        return WIN32_ERROR_INVALID_FUNC;
    }
}

/* ============================================================================
 * 16-bit Protected-Mode API (PM_API_Proc) for viogpu9.drv DIBENG Display Driver
 * ============================================================================ */
void __cdecl viogpu_pm_api(u32 vm, client_reg_struc_t *crs) {
    u16 fn = (u16)(crs->Client_EAX & 0xFFFFu);
    (void)vm;

    /* Clear client CF by default (success) */
    crs->Client_EFlags &= ~1UL;

    if (!g_gpu.initialized && fn != VIOGPU_PM_GET_VERSION) {
        if (viogpu_init(0) != 0) {
            crs->Client_EFlags |= 1UL;
            return;
        }
    }

    switch (fn) {
    case VIOGPU_PM_GET_VERSION:
        crs->Client_EAX = 0x0001u;           /* Major 1 */
        crs->Client_EDX = 0x0000u;           /* Minor 0 */
        crs->Client_ECX = g_gpu.flags;
        break;

    case VIOGPU_PM_SET_MODE: {
        u32 w   = crs->Client_EBX & 0xFFFFu;
        u32 h   = crs->Client_ECX & 0xFFFFu;
        u32 bpp = crs->Client_EDX & 0xFFFFu;
        if (viogpu_set_mode(w, h, bpp) == 0) {
            g_gpu.display_driver_active = 1u;
            crs->Client_EAX = g_gpu.fb_lin;
            crs->Client_EDX = g_gpu.cur_stride;
            crs->Client_ECX = g_gpu.fb_size;
        } else {
            crs->Client_EFlags |= 1UL;
        }
        break;
    }

    case VIOGPU_PM_FLUSH_RECT: {
        u32 x = crs->Client_EBX & 0xFFFFu;
        u32 y = crs->Client_ECX & 0xFFFFu;
        u32 w = crs->Client_ESI & 0xFFFFu;
        u32 h = crs->Client_EDI & 0xFFFFu;
        if (viogpu_flush_2d(x, y, w, h) != 0) {
            crs->Client_EFlags |= 1UL;
        }
        break;
    }

    case VIOGPU_PM_RESTORE_VGA:
        g_gpu.display_driver_active = 0u;
        if (g_gpu.cursor_visible) {
            (void)viogpu_cursor_update(0u, 0u, 0u, 0u, 0u, 0);
        }
        viogpu_destroy_scanout_2d();
        break;

    case VIOGPU_PM_GET_DISPLAY_INFO:
        crs->Client_EBX = g_gpu.display_w;
        crs->Client_ECX = g_gpu.display_h;
        crs->Client_EDX = g_gpu.num_scanouts;
        break;

    case VIOGPU_PM_CURSOR_MOVE: {
        u32 x   = crs->Client_EBX & 0xFFFFu;
        u32 y   = crs->Client_ECX & 0xFFFFu;
        u32 vis = crs->Client_EDX & 0xFFFFu;
        if (viogpu_cursor_move(x, y, vis) != 0)
            crs->Client_EFlags |= 1UL;
        break;
    }

    case VIOGPU_PM_CURSOR_UPDATE: {
        u32 hx  = crs->Client_EBX & 0xFFFFu;
        u32 hy  = crs->Client_ECX & 0xFFFFu;
        u32 vis = crs->Client_EDX & 0xFFFFu;
        const u32 *pix = (const u32 *)crs->Client_ESI;
        if (viogpu_cursor_update(hx, hy, g_gpu.cursor_x, g_gpu.cursor_y, vis, pix) != 0)
            crs->Client_EFlags |= 1UL;
        break;
    }

    case VIOGPU_PM_GET_FB_LINEAR:
        crs->Client_EAX = g_gpu.fb_lin;
        crs->Client_ECX = g_gpu.fb_size;
        crs->Client_EDX = g_gpu.cur_stride;
        break;

    case VIOGPU_PM_GET_CURSOR_BUF: {
        /* Gate hardware cursorq on VirGL 3D (Stage-3) OR VMMOUS9 (absolute pointer).
         * In 2D Setup Mode before VMMOUS9 is installed, QEMU -display gtk hides the
         * cursor while grabbed in relative PS/2 mode; returning CF=1 keeps viogpu9.drv
         * on its built-in DIBENG software cursor (100% visible during setup!). */
        static const char k_vmmous_nul[8] = {'V','M','M','O','U','S','9','\0'};
        static const char k_vmmous_spc[8] = {'V','M','M','O','U','S','9',' '};
        if (g_gpu.num_capsets == 0u &&
            vmm_GetDDB(0u, k_vmmous_nul) == 0u &&
            vmm_GetDDB(0u, k_vmmous_spc) == 0u) {
            dbg_str("[viogpu9] 2D relative-mouse mode (no VirGL/VMMOUS9) -> DIBENG SW cursor\r\n");
            crs->Client_EFlags |= 1UL;
            break;
        }
        if (viogpu_ensure_cursor_res() == 0 && g_gpu.cur_fb != 0) {
            crs->Client_EAX = (u32)g_gpu.cur_fb;
            crs->Client_ECX = 64u * 64u * 4u;
        } else {
            crs->Client_EFlags |= 1UL;
        }
        break;
    }

    case VIOGPU_PM_GET_DDRAW_MEM: {
        if (!g_gpu.dd_shm_lin) {
            g_gpu.dd_shm_lin = alloc_shared_pages(4096u);
            if (g_gpu.dd_shm_lin) {
                viogpu_ddhal_shm_t *shm = (viogpu_ddhal_shm_t *)g_gpu.dd_shm_lin;
                u32 c, i;
                shm->gamma_gen          = 0u;
                shm->gamma_non_identity = 0u;
                for (c = 0u; c < 3u; c++) {
                    for (i = 0u; i < 256u; i++) {
                        shm->gamma_ramp[c][i] = (u16)(i * 257u);
                    }
                }
            }
        }
        if (!g_gpu.dd_vram_lin) {
            u32 vsz = 96u * 1024u * 1024u; /* 96 MB off-screen DirectDraw VRAM pool */
            g_gpu.dd_vram_lin = alloc_shared_pages(vsz);
            if (!g_gpu.dd_vram_lin) {
                vsz = 64u * 1024u * 1024u;
                g_gpu.dd_vram_lin = alloc_shared_pages(vsz);
            }
            if (!g_gpu.dd_vram_lin) {
                vsz = 32u * 1024u * 1024u;
                g_gpu.dd_vram_lin = alloc_shared_pages(vsz);
            }
            if (!g_gpu.dd_vram_lin) {
                vsz = 16u * 1024u * 1024u;
                g_gpu.dd_vram_lin = alloc_shared_pages(vsz);
            }
            if (g_gpu.dd_vram_lin) {
                g_gpu.dd_vram_size = vsz;
                dbg_str("[viogpu9] DDHAL VRAM ready: ");
                dbg_dec(vsz >> 20); dbg_str("MB @ "); dbg_hex(g_gpu.dd_vram_lin);
                dbg_str("\r\n");
            }
        }
        if (g_gpu.dd_shm_lin && g_gpu.dd_vram_lin) {
            crs->Client_EAX = g_gpu.dd_shm_lin;
            crs->Client_EBX = g_gpu.dd_vram_lin;
            crs->Client_ECX = g_gpu.dd_vram_size;
        } else {
            crs->Client_EFlags |= 1UL;
        }
        break;
    }

    case VIOGPU_PM_SET_PALETTE: {
        u32 st  = crs->Client_EBX & 0xFFFFu;
        u32 cnt = crs->Client_ECX & 0xFFFFu;
        const u32 *src = (const u32 *)crs->Client_ESI;
        u32 i;
        if (src && st < 256u && viogpu_ensure_pal8() == 0) {
            if (cnt > 256u - st) cnt = 256u - st;
            for (i = 0; i < cnt; i++) {
                u32 v = src[i];
                /* Win16 SetPalette supplies RGBQUAD/COLORREF: R=low, G=mid, B=high -> BGRX */
                g_gpu.pal8[st + i] = ((v & 0xFFu) << 16) | (v & 0x0000FF00u) | ((v >> 16) & 0xFFu);
            }
            if (g_gpu.cur_bpp == 8u && g_gpu.fb_res_id != 0) {
                (void)viogpu_flush_2d(0u, 0u, g_gpu.cur_w, g_gpu.cur_h);
            }
        }
        break;
    }

    default:
        crs->Client_EFlags |= 1UL;
        break;
    }
}

/* ============================================================================
 * VxD Control Message Dispatcher (called from vxdentry.asm)
 * ============================================================================ */
u32 __cdecl viogpu_control(u32 msg, u32 vm, u32 esi_arg, u32 edx_arg) {
    (void)vm;
    (void)edx_arg;

    switch (msg) {
    case SYS_CRITICAL_INIT:
        return 0;

    case DEVICE_INIT:
        return (viogpu_init(0) == 0) ? 0u : 1u;

    case INIT_COMPLETE:
        if (!g_gpu.dynamic_loaded && !g_viotime_hooked) {
            viogpu_init_tsc_timer();
        }
        return 0;

    case SYS_DYNAMIC_DEVICE_INIT:
        return (viogpu_init(1) == 0) ? 0u : 1u;

    case SYS_DYNAMIC_DEVICE_EXIT:
        if (g_gpu.dynamic_loaded && !g_gpu.display_driver_active) {
            viogpu_shutdown();
        }
        return 0;

    case SYSTEM_EXIT:
        viogpu_shutdown();
        return 0;

    case W32_DEVICEIOCONTROL: {
        u32 res = viogpu_ioctl((dioc_params_t *)esi_arg);
        viogpu_drain_pending_flush();
        return res;
    }

    default:
        return 0;
    }
}
