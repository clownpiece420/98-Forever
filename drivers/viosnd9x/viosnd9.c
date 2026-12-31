/*
 * viosnd9.c - Native Windows 98 SE VirtIO-Sound 1.0 Ring-0 VxD Driver
 *
 * Implements:
 *   - Direct PCI Type 1 discovery for PCI\VEN_1AF4&DEV_1059 (virtio-sound-pci)
 *   - Full VirtIO 1.0+ Modern PCI MMIO transport (COMMON_CFG, NOTIFY_CFG, ISR, DEVICE_CFG)
 *   - controlq (VQ 0), eventq (VQ 1), txq (VQ 2), rxq (VQ 3)
 *   - Stream 0 hardware PCM output: 44,100 Hz, 16-bit Signed Stereo, 1,024 B periods (5.8 ms)
 *   - Native Ring-0 DirectSound VxD HAL (DSOUND.VXD 0x357E) + 32 KB PR_SHARED primary ring
 *   - Multi-client (4 streams) WaveOut mixer + linear resampler + L/R volume
 *   - Sample-accurate real-time playback cursor updated strictly on txq.used completions
 *   - Protected-Mode API (INT 2Fh AX=1684h BX=0x5356) for 16-bit viosnd9.drv WaveOut driver
 *
 * Zero WDMSTUB, zero NTKERN, zero legacy SB16/AC97 emulation!
 */

#include "virtio_modern.h"
#include "virtio_snd.h"
#include "viosnd_shm.h"
#include "vmm9x.h"

#define OUT_RATE            44100u
#define OUT_CHANNELS        2u
#define PERIOD_BYTES        1024u   /* 256 stereo S16 frames (~5.80 ms @ 44.1 kHz) */
#define PERIOD_FRAMES       256u
#define NUM_TX_SLOTS        8u      /* 8 * 1024 = 8192 B VirtIO buffer (2 fixed pages) */
#define MAX_IN_FLIGHT       4u      /* Keep <= 4 periods (~23.2 ms) in flight for crisp latency */
#define DS_PRIMARY_PAGES    8u      /* 32 KB shared-arena circular DirectSound primary buffer */
#define DS_PRIMARY_BYTES    (DS_PRIMARY_PAGES * 4096u)
#define DS_TIMER_MS         4u      /* 4 ms Ring-0 VMM pump timer while DirectSound plays */
#define CLIENT_RING_PAGES   16u     /* 64 KB per client (dynamically allocated via _PageAllocate) */
#define CLIENT_RING_BYTES   (CLIENT_RING_PAGES * 4096u)
#define CLIENT_RING_MASK    (CLIENT_RING_BYTES - 1u)
#define NUM_RX_SLOTS        4u      /* 4 * 1024 = 4096 B VirtIO RX DMA page (1 fixed page) */
#define RX_PERIOD_BYTES     1024u   /* 256 stereo S16 frames (~5.80 ms @ 44.1 kHz) */
#define RX_RING_PAGES       8u      /* 32 KB S16 Stereo capture ring (~185 ms @ 44.1 kHz) */
#define RX_RING_BYTES       (RX_RING_PAGES * 4096u)
#define RX_RING_MASK        (RX_RING_BYTES - 1u)
#define PAGEMAPGLOBAL       0x40000000UL
#define PAGEMARKDIRTY       0x80000000UL
#define PCI_CMD_INTX_DISABLE 0x0400u
#define VIOSND_MAX_LOCKS    96u

/* DirectSound VxD (DSOUND.VXD) Constants & COM Status Codes */
#define DSOUND_VXD_ID       0x357Eu
#define VXDLDR_VXD_ID       0x0027u

#define DS_OK                       0x00000000UL
#define DSERR_UNSUPPORTED           0x80004001UL
#define DSERR_NOINTERFACE           0x80004002UL
#define DSERR_GENERIC               0x80004005UL
#define DSERR_OUTOFMEMORY           0x8007000EUL
#define DSERR_INVALIDPARAM          0x80070057UL
#define DSERR_ALLOCATED             0x8878000AUL
#define DSERR_BADFORMAT             0x88780064UL
#define DSERR_NODRIVER              0x88780078UL

#define DSDDESC_DOMMSYSTEMOPEN          0x00000001UL
#define DSDDESC_DOMMSYSTEMSETFORMAT     0x00000002UL
#define DSDDESC_USESYSTEMMEMORY         0x00000004UL
#define DSDDESC_DONTNEEDPRIMARYLOCK     0x00000008UL
#define DSDDESC_DONTNEEDSECONDARYLOCK   0x00000010UL
#define DSDDESC_DONTNEEDWRITELEAD       0x00000020UL
#define DSDHEAP_NOHEAP                  0UL

#define DSCAPS_PRIMARYMONO              0x00000001UL
#define DSCAPS_PRIMARYSTEREO            0x00000002UL
#define DSCAPS_PRIMARY8BIT              0x00000004UL
#define DSCAPS_PRIMARY16BIT             0x00000008UL
#define DSCAPS_CONTINUOUSRATE           0x00000010UL
#define DSCAPS_CERTIFIED                0x00000040UL
#define DSBCAPS_PRIMARYBUFFER           0x00000001UL

extern u32  __cdecl vmm_LinPageLock(u32 linPage, u32 nPages, u32 flags);
extern u32  __cdecl vmm_LinPageUnLock(u32 linPage, u32 nPages, u32 flags);
extern u32  __cdecl vxdldr_LoadDevice(const char *filename);
extern void __cdecl viosnd_ring0_timer_cb(void);
void __cdecl viosnd_on_ring0_timeout(void);

#pragma pack(push, 1)
typedef struct wave_format_ex {
    u16 wFormatTag;
    u16 nChannels;
    u32 nSamplesPerSec;
    u32 nAvgBytesPerSec;
    u16 nBlockAlign;
    u16 wBitsPerSample;
    u16 cbSize;
} wave_format_ex_t;

typedef struct ds_driver_desc {
    u32  dwFlags;
    char szDesc[256];
    char szDrvname[256];
    u32  dnDevNode;
    u16  wVxdId;
    u16  wReserved;
    u32  ulDeviceNum;
    u32  dwHeapType;
    void *pvDirectDrawHeap;
    u32  dwMemStartAddress;
    u32  dwMemEndAddress;
    u32  dwMemAllocExtra;
    void *pvReserved1;
    void *pvReserved2;
} ds_driver_desc_t;

typedef struct ds_driver_caps {
    u32 dwFlags;
    u32 dwMinSecondarySampleRate;
    u32 dwMaxSecondarySampleRate;
    u32 dwPrimaryBuffers;
    u32 dwMaxHwMixingAllBuffers;
    u32 dwMaxHwMixingStaticBuffers;
    u32 dwMaxHwMixingStreamingBuffers;
    u32 dwFreeHwMixingAllBuffers;
    u32 dwFreeHwMixingStaticBuffers;
    u32 dwFreeHwMixingStreamingBuffers;
    u32 dwMaxHw3DAllBuffers;
    u32 dwMaxHw3DStaticBuffers;
    u32 dwMaxHw3DStreamingBuffers;
    u32 dwFreeHw3DAllBuffers;
    u32 dwFreeHw3DStaticBuffers;
    u32 dwFreeHw3DStreamingBuffers;
    u32 dwTotalHwMemBytes;
    u32 dwFreeHwMemBytes;
    u32 dwMaxContigFreeHwMemBytes;
} ds_driver_caps_t;

typedef struct ds_volume_pan {
    u32 dwTotalLeftAmpFactor;
    u32 dwTotalRightAmpFactor;
    s32 lVolume;
    u32 dwVolAmpFactor;
    s32 lPan;
    u32 dwPanLeftAmpFactor;
    u32 dwPanRightAmpFactor;
} ds_volume_pan_t;
#pragma pack(pop)

typedef u32 (__cdecl *dsound_reg_fn_t)(void *pDriver);

static void k_memset(void *dst, u8 val, u32 len) {
    u8 *p = (u8 *)dst;
    while (len--) *p++ = val;
}

static void k_memcpy(void *dst, const void *src, u32 len) {
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    while (len--) *d++ = *s++;
}

static void dbg_char(char c) { io_outb(0x00E9u, (u8)c); }
static void dbg_str(const char *s) { while (*s) dbg_char(*s++); }
static void dbg_hex(u32 v) {
    static const char hex[] = "0123456789ABCDEF";
    int i;
    dbg_str("0x");
    for (i = 28; i >= 0; i -= 4) dbg_char(hex[(v >> i) & 0xFu]);
}
static void dbg_dec(u32 v) {
    char buf[12];
    int i = 0;
    if (v == 0) { dbg_char('0'); return; }
    while (v > 0 && i < 11) { buf[i++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (i > 0) dbg_char(buf[--i]);
}

/* Inline EFLAGS save+CLI / restore */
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

/* PCI Type 1 Config Access (CLI + 0xCF8 save/restore so timers/ISRs never corrupt PCI config!) */
static u32 pci_cfg_addr(u8 bus, u8 dev, u8 func, u8 reg) {
    return 0x80000000UL | ((u32)bus << 16) | ((u32)(dev & 0x1Fu) << 11)
         | ((u32)(func & 0x07u) << 8) | ((u32)reg & 0xFCu);
}
static u32 pci_read32(u8 bus, u8 dev, u8 func, u8 reg) {
    u32 fl = irq_save_disable();
    u32 saved = io_inl(0x0CF8u);
    u32 v;
    io_outl(0x0CF8u, pci_cfg_addr(bus, dev, func, reg));
    v = io_inl(0x0CFCu);
    io_outl(0x0CF8u, saved);
    irq_restore(fl);
    return v;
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
    u32 fl = irq_save_disable();
    u32 saved = io_inl(0x0CF8u);
    io_outl(0x0CF8u, pci_cfg_addr(bus, dev, func, reg & 0xFCu));
    io_outl(0x0CFCu, val);
    io_outl(0x0CF8u, saved);
    irq_restore(fl);
}
static void pci_write16(u8 bus, u8 dev, u8 func, u8 reg, u16 val) {
    u32 fl = irq_save_disable();
    u32 saved = io_inl(0x0CF8u);
    u32 shift = (u32)(reg & 2u) * 8u;
    u32 addr = pci_cfg_addr(bus, dev, func, reg & 0xFCu);
    u32 cur;
    io_outl(0x0CF8u, addr);
    cur = io_inl(0x0CFCu);
    cur &= ~(0xFFFFUL << shift);
    cur |= ((u32)val << shift);
    io_outl(0x0CF8u, addr);
    io_outl(0x0CFCu, cur);
    io_outl(0x0CF8u, saved);
    irq_restore(fl);
}

typedef struct vio_vq {
    u16 index;
    u16 size;
    u16 last_used_idx;
    u16 avail_idx;
    u32 page_lin;
    u32 page_phys;
    vring_desc_t *desc;
    volatile u16 *avail_flags;
    volatile u16 *avail_idx_ptr;
    volatile u16 *avail_ring;
    volatile u16 *used_flags;
    volatile u16 *used_idx_ptr;
    vring_used_elem_t *used_ring;
    volatile u16 *notify_addr;
} vio_vq_t;

typedef struct snd_client {
    u8  in_use;
    u8  paused;
    u8  channels;
    u8  bits;
    u16 sample_rate;
    u16 frame_bytes;
    u32 step_16;        /* (sample_rate << 16) / OUT_RATE */
    u32 frac_pos;       /* 16.16 fractional phase inside current frame */
    u16 vol_l;          /* 0..65535 */
    u16 vol_r;          /* 0..65535 */
    u8 *ring;           /* 64 KB dynamically allocated via _PageAllocate */
    u32 r_pos;          /* byte read offset (monotonically wrapping via mask) */
    u32 w_pos;          /* byte write offset */
    u32 bytes_submitted;/* total bytes pushed by client */
    u32 bytes_played;   /* total bytes confirmed completed by QEMU txq */
    u8  tail_ticks;     /* consecutive ticks with < 1 full period while DS plays */
    u8  pad_cl[3];
} snd_client_t;

typedef struct tx_slot_meta {
    virtio_snd_pcm_xfer_t   xfer[NUM_TX_SLOTS];
    virtio_snd_pcm_status_t status[NUM_TX_SLOTS];
    virtio_snd_pcm_xfer_t   rx_xfer[NUM_RX_SLOTS];
    virtio_snd_pcm_status_t rx_status[NUM_RX_SLOTS];
} tx_slot_meta_t;

typedef struct locked_buf {
    u8  in_use;
    u8  pending_unlock;
    u8  owner_slot;
    u8  pad;
    u32 global_lin;
    u32 npages;
} locked_buf_t;

typedef struct viosnd_dev {
    u8  initialized;
    u8  stream_started;
    u8  pci_bus;
    u8  pci_dev;
    u8  pci_func;
    u8  irq_line;
    u16 in_flight;

    u32 bar_phys[6];
    u32 bar_lin[6];
    u32 bar_map_size[6];

    volatile virtio_pci_common_cfg_t *common_cfg;
    volatile u8  *notify_base;
    u32           notify_mult;
    volatile u8  *isr_cfg;
    volatile virtio_snd_config_t *snd_cfg;

    vio_vq_t ctrlq;
    vio_vq_t evtq;
    vio_vq_t txq;
    vio_vq_t rxq;

    /* Control command/response DMA page (1 fixed 4 KB page) */
    u8 *ctrl_page;
    u32 ctrl_phys;

    /* TX metadata page (headers + status) and 8 * 1 KB PCM period slots (on 2 fixed pages) */
    tx_slot_meta_t *meta;
    u32 meta_phys;
    u32 tx_page_lin[2];
    u32 tx_page_phys[2];
    s16 *tx_buf[NUM_TX_SLOTS];
    u32  tx_phys[NUM_TX_SLOTS];
    u8   slot_busy[NUM_TX_SLOTS];
    u32  slot_client_bytes[NUM_TX_SLOTS][VIOSND9_MAX_CLIENTS];
    u32  slot_ds_bytes[NUM_TX_SLOTS];

    /* Native Ring-0 DirectSound VxD HAL (DSOUND.VXD 0x357E) primary buffer state */
    u8   ds_registered;
    u8   ds_reg_attempts;
    u8   ds_open;
    u8   ds_playing;
    u8   ds_channels;
    u8   ds_bits;
    u16  ds_frame_bytes;
    u32  ds_rate;
    u32  ds_step_16;
    u32  ds_frac_pos;
    u16  ds_vol_l;
    u16  ds_vol_r;
    u8  *ds_buf;            /* 32 KB PR_SHARED fixed/locked user+kernel ring */
    u32  ds_buf_alloc_lin;  /* base from _PageReserve(PR_SHARED, DS_PRIMARY_PAGES, PR_FIXED) */
    u32  ds_buf_size;       /* active primary buffer size in bytes (<= DS_PRIMARY_BYTES) */
    u32  ds_read_pos;       /* byte offset in ds_buf[0..ds_buf_size) */
    u32  ds_read_total;     /* monotonic bytes consumed into VirtIO TX slots */
    u32  ds_played_total;   /* monotonic bytes confirmed completed by QEMU txq */
    u32  ds_last_reported_play;
    u32  ds_last_reclaim_ms;
    u32  ds_timer_handle;
    u32  ds_drv_refs;
    u32  ds_buf_refs;
    u32  ds_periods;
    u32  ds_underruns;
    u32  ds_timer_ticks;
    u32  ds_timer_rearms;
    u32  ds_getpos_calls;
    dsound_reg_fn_t ds_dereg_fn;

    /* 4 simultaneous WaveOut clients */
    snd_client_t clients[VIOSND9_MAX_CLIENTS];
    u32 periods_sent;
    u32 periods_done;
    u32 err_count;

    /* On-demand VirtIO-Sound 1.2 RX PCM Capture (WaveIn / Microphone) */
    u8   rx_avail;
    u8   rx_open;
    u8   rx_running;
    u8   rx_hw_channels;
    u8   rx_hw_rate_code;
    u8   rx_channels;
    u8   rx_bits;
    u8   rx_pad0;
    u32  rx_stream_id;
    u32  rx_hw_rate;
    u16  rx_in_flight;
    u16  rx_frame_bytes;
    u32  rx_page_lin;
    u32  rx_page_phys;
    s16 *rx_buf[NUM_RX_SLOTS];
    u32  rx_phys[NUM_RX_SLOTS];
    u8   rx_slot_busy[NUM_RX_SLOTS];
    u8  *rx_ring;
    u32  rx_r_pos;
    u32  rx_w_pos;
    u32  rx_rate;
    u32  rx_step_16;
    u32  rx_frac_pos;
    u32  rx_bytes_recorded;
    u32  rx_periods_done;

    /* Win98 WaveOut mixer fader + standalone fallback master fader */
    u16 wave_vol_l;
    u16 wave_vol_r;
    u8  wave_mute;
    u8  fb_master_mute;
    u16 fb_master_vol_l;
    u16 fb_master_vol_r;
    u16 fb_apps_vol_l;
    u16 fb_apps_vol_r;
    u8  fb_apps_mute;
    u8  ivshm_found;
    u8  ivshm_bus;
    u8  ivshm_dev;
    u8  ivshm_func;
    u8  ivshm_is64;
    u8  pad_shm[2];
    u32 ivshm_bar2_raw;
    u32 ivshm_phys;
    viosnd_shm_page_t *shm_audio;

    /* Global-arena PAGEMAPGLOBAL aliases for async/looping WAVEHDR buffers */
    locked_buf_t locks[VIOSND_MAX_LOCKS];
    u32 lock_log_cnt;
} viosnd_dev_t;

static viosnd_dev_t g_snd;

/* Verify every 4 KB page of [lin, lin+len) is currently mapped & present (IRQ-safe) */
static int is_range_present(u32 lin, u32 len) {
    u32 pg, end_pg;
    if (lin < 0x10000UL || len == 0u) return 0;
    if (lin + len < lin) return 0;
    pg = lin >> 12;
    end_pg = (lin + len - 1u) >> 12;
    while (pg <= end_pg) {
        u32 pte = 0;
        vmm_CopyPageTable(pg, 1, &pte, 0);
        if (!(pte & 1u)) return 0;
        pg++;
    }
    return 1;
}

/* Verify every 4 KB page of [lin, lin+len) is present AND writable (CR0.WP-safe) */
static int is_range_writable(u32 lin, u32 len) {
    u32 pg, end_pg;
    if (lin < 0x10000UL || len == 0u) return 0;
    if (lin + len < lin) return 0;
    pg = lin >> 12;
    end_pg = (lin + len - 1u) >> 12;
    while (pg <= end_pg) {
        u32 pte = 0;
        vmm_CopyPageTable(pg, 1, &pte, 0);
        if ((pte & 3u) != 3u) return 0;
        pg++;
    }
    return 1;
}

/* Task-time only (IF=1, VMM reenter==0): unlock PAGEMAPGLOBAL buffers retired at timer/IRQ time */
static void viosnd_flush_unlocks(void) {
    u32 i;
    if (vmm_GetVmmReenterCount() != 0u) return;
    for (i = 0; i < VIOSND_MAX_LOCKS; i++) {
        u32 glin = 0, np = 0;
        u32 fl = irq_save_disable();
        if (g_snd.locks[i].in_use && g_snd.locks[i].pending_unlock) {
            glin = g_snd.locks[i].global_lin;
            np   = g_snd.locks[i].npages;
            g_snd.locks[i].in_use = 0;
            g_snd.locks[i].pending_unlock = 0;
            g_snd.locks[i].global_lin = 0;
            g_snd.locks[i].npages = 0;
        }
        irq_restore(fl);
        if (glin && np) {
            vmm_LinPageUnLock(glin >> 12, np, PAGEMAPGLOBAL);
        }
    }
}

/* Task-time only (IF=1): unlock every PAGEMAPGLOBAL buffer owned by a client slot */
static void viosnd_unlock_client(u8 slot) {
    u32 i;
    u32 fl = irq_save_disable();
    for (i = 0; i < VIOSND_MAX_LOCKS; i++) {
        if (g_snd.locks[i].in_use && (slot == 0xFFu || g_snd.locks[i].owner_slot == slot)) {
            g_snd.locks[i].pending_unlock = 1u;
        }
    }
    irq_restore(fl);
    viosnd_flush_unlocks();
}

static u32 lin_to_phys(u32 lin) {
    u32 pte = 0;
    vmm_CopyPageTable(lin >> 12, 1, &pte, 0);
    return (pte & 0xFFFFF000UL) | (lin & 0xFFFu);
}

static u32 alloc_fixed_page(u32 *out_phys) {
    u32 lin = vmm_PageAllocate(1, PG_SYS, 0, 0, 0, 0, 0, PAGEZEROINIT | PAGEFIXED);
    if (!lin) return 0;
    *(volatile u8 *)lin = 0;
    *out_phys = lin_to_phys(lin);
    return lin;
}

static int find_virtio_snd_pci(void) {
    u8 bus, dev, func;
    for (bus = 0; bus < 16; bus++) {
        for (dev = 0; dev < 32; dev++) {
            u16 vid = pci_read16(bus, dev, 0, PCI_REG_VENDOR_ID);
            u8 hdr, max_func;
            if (vid == 0xFFFFu) continue;
            hdr = pci_read8(bus, dev, 0, PCI_REG_HEADER_TYPE);
            max_func = (hdr & 0x80u) ? 8u : 1u;
            for (func = 0; func < max_func; func++) {
                u16 fv = pci_read16(bus, dev, func, PCI_REG_VENDOR_ID);
                u16 fd = pci_read16(bus, dev, func, 0x02u);
                if (fv == VIRTIO_PCI_VENDOR_ID && fd == VIRTIO_PCI_DEV_SND_MODERN) {
                    g_snd.pci_bus = bus;
                    g_snd.pci_dev = dev;
                    g_snd.pci_func = func;
                    g_snd.irq_line = pci_read8(bus, dev, func, PCI_REG_IRQ_LINE);
                    dbg_str("[viosnd9] Found 1AF4:1059 at ");
                    dbg_dec(bus); dbg_char(':'); dbg_dec(dev); dbg_char('.'); dbg_dec(func);
                    dbg_str(" IRQ="); dbg_dec(g_snd.irq_line); dbg_str("\r\n");
                    return 1;
                }
            }
        }
    }
    return 0;
}

static u32 map_pci_bar(u8 bar_idx, u32 need_end) {
    u32 raw, phys, map_sz;
    if (bar_idx >= 6) return 0;
    if (g_snd.bar_lin[bar_idx] && g_snd.bar_map_size[bar_idx] >= need_end) {
        return g_snd.bar_lin[bar_idx];
    }
    raw = pci_read32(g_snd.pci_bus, g_snd.pci_dev, g_snd.pci_func, (u8)(PCI_REG_BAR0 + bar_idx * 4u));
    if (raw & 1u) return 0;
    phys = raw & 0xFFFFFFF0UL;
    if (!phys) return 0;
    map_sz = (need_end + 4095u) & ~4095u;
    if (map_sz < 0x4000u) map_sz = 0x4000u;
    g_snd.bar_phys[bar_idx] = phys;
    g_snd.bar_map_size[bar_idx] = map_sz;
    g_snd.bar_lin[bar_idx] = vmm_MapPhysToLinear(phys, map_sz, 0);
    return g_snd.bar_lin[bar_idx];
}

static int parse_virtio_caps(void) {
    u16 cmd, status;
    u8 cap_ptr;
    int guard = 64;

    cmd = pci_read16(g_snd.pci_bus, g_snd.pci_dev, g_snd.pci_func, PCI_REG_COMMAND);
    cmd |= (PCI_CMD_MEM_SPACE | PCI_CMD_BUS_MASTER | PCI_CMD_INTX_DISABLE);
    pci_write16(g_snd.pci_bus, g_snd.pci_dev, g_snd.pci_func, PCI_REG_COMMAND, cmd);

    status = pci_read16(g_snd.pci_bus, g_snd.pci_dev, g_snd.pci_func, PCI_REG_STATUS);
    if (!(status & PCI_STATUS_CAP_LIST)) return 0;

    cap_ptr = (u8)(pci_read8(g_snd.pci_bus, g_snd.pci_dev, g_snd.pci_func, PCI_REG_CAP_PTR) & 0xFCu);
    while (cap_ptr >= 0x40u && guard-- > 0) {
        u8 cap_id = pci_read8(g_snd.pci_bus, g_snd.pci_dev, g_snd.pci_func, cap_ptr);
        u8 next   = (u8)(pci_read8(g_snd.pci_bus, g_snd.pci_dev, g_snd.pci_func, (u8)(cap_ptr + 1u)) & 0xFCu);
        if (cap_id == PCI_CAP_ID_VNDR) {
            u8 cfg_type = pci_read8(g_snd.pci_bus, g_snd.pci_dev, g_snd.pci_func, (u8)(cap_ptr + 3u));
            u8 bar      = pci_read8(g_snd.pci_bus, g_snd.pci_dev, g_snd.pci_func, (u8)(cap_ptr + 4u));
            u32 offset  = pci_read32(g_snd.pci_bus, g_snd.pci_dev, g_snd.pci_func, (u8)(cap_ptr + 8u));
            u32 length  = pci_read32(g_snd.pci_bus, g_snd.pci_dev, g_snd.pci_func, (u8)(cap_ptr + 12u));
            if (bar < 6 && cfg_type >= 1 && cfg_type <= 4) {
                u32 base = map_pci_bar(bar, offset + length);
                if (base) {
                    if (cfg_type == VIRTIO_PCI_CAP_COMMON_CFG && !g_snd.common_cfg)
                        g_snd.common_cfg = (volatile virtio_pci_common_cfg_t *)(base + offset);
                    else if (cfg_type == VIRTIO_PCI_CAP_NOTIFY_CFG && !g_snd.notify_base) {
                        g_snd.notify_base = (volatile u8 *)(base + offset);
                        g_snd.notify_mult = pci_read32(g_snd.pci_bus, g_snd.pci_dev, g_snd.pci_func, (u8)(cap_ptr + 16u));
                    } else if (cfg_type == VIRTIO_PCI_CAP_ISR_CFG && !g_snd.isr_cfg)
                        g_snd.isr_cfg = (volatile u8 *)(base + offset);
                    else if (cfg_type == VIRTIO_PCI_CAP_DEVICE_CFG && !g_snd.snd_cfg)
                        g_snd.snd_cfg = (volatile virtio_snd_config_t *)(base + offset);
                }
            }
        }
        cap_ptr = next;
    }
    return (g_snd.common_cfg && g_snd.notify_base && g_snd.snd_cfg) ? 1 : 0;
}

static int setup_vq(vio_vq_t *vq, u16 idx, u16 max_sz) {
    volatile virtio_pci_common_cfg_t *cc = g_snd.common_cfg;
    u16 qsz, noff;
    u32 desc_sz, avail_off, used_off;

    cc->queue_select = idx;
    cpu_mb();
    qsz = cc->queue_size;
    if (qsz == 0) return 0;
    if (qsz > max_sz) qsz = max_sz;

    vq->page_lin = alloc_fixed_page(&vq->page_phys);
    if (!vq->page_lin) return 0;

    vq->index = idx;
    vq->size  = qsz;
    vq->avail_idx = 0;
    vq->last_used_idx = 0;

    /* Layout fits comfortably inside a single 4 KB page for qsz <= 64 */
    desc_sz   = (u32)qsz * 16u;
    avail_off = desc_sz;
    used_off  = (avail_off + 6u + (u32)qsz * 2u + 63u) & ~63u;

    vq->desc          = (vring_desc_t *)(vq->page_lin);
    vq->avail_flags   = (volatile u16 *)(vq->page_lin + avail_off);
    vq->avail_idx_ptr = (volatile u16 *)(vq->page_lin + avail_off + 2u);
    vq->avail_ring    = (volatile u16 *)(vq->page_lin + avail_off + 4u);
    vq->used_flags    = (volatile u16 *)(vq->page_lin + used_off);
    vq->used_idx_ptr  = (volatile u16 *)(vq->page_lin + used_off + 2u);
    vq->used_ring     = (vring_used_elem_t *)(vq->page_lin + used_off + 4u);

    *vq->avail_flags = VRING_AVAIL_F_NO_INTERRUPT;

    cc->queue_size       = qsz;
    cc->queue_msix_vector = 0xFFFFu;
    cc->queue_desc_lo    = vq->page_phys;
    cc->queue_desc_hi    = 0;
    cc->queue_avail_lo   = vq->page_phys + avail_off;
    cc->queue_avail_hi   = 0;
    cc->queue_used_lo    = vq->page_phys + used_off;
    cc->queue_used_hi    = 0;
    cpu_mb();
    cc->queue_enable = 1;
    cpu_mb();

    noff = cc->queue_notify_off;
    vq->notify_addr = (volatile u16 *)(g_snd.notify_base + (u32)noff * g_snd.notify_mult);
    return 1;
}

static u32 ctrl_exec(const void *req, u32 req_len, void *resp, u32 resp_len) {
    vio_vq_t *vq = &g_snd.ctrlq;
    u32 resp_off = 512u;
    u32 spins = 50000000u;
    u32 fl, code = 0u;
    u16 slot;
    virtio_snd_hdr_t *rh;

    if (!g_snd.ctrl_page || !vq->size) return 0u;
    if (req_len == 0u || req_len > resp_off || resp_len == 0u || resp_off + resp_len > 4096u) {
        g_snd.err_count++;
        return 0u;
    }

    fl = irq_save_disable();
    /* Re-sync last_used_idx in case an earlier command timed out and completed late */
    if (*vq->used_idx_ptr != vq->last_used_idx) {
        vq->last_used_idx = *vq->used_idx_ptr;
    }

    k_memcpy(g_snd.ctrl_page, req, req_len);
    k_memset(g_snd.ctrl_page + resp_off, 0, resp_len);

    vq->desc[0].addr  = g_snd.ctrl_phys;
    vq->desc[0].len   = req_len;
    vq->desc[0].flags = VRING_DESC_F_NEXT;
    vq->desc[0].next  = 1;

    vq->desc[1].addr  = g_snd.ctrl_phys + resp_off;
    vq->desc[1].len   = resp_len;
    vq->desc[1].flags = VRING_DESC_F_WRITE;
    vq->desc[1].next  = 0;

    slot = vq->avail_idx;
    vq->avail_ring[slot % vq->size] = 0;
    cpu_mb();
    vq->avail_idx = (u16)(slot + 1u);
    *vq->avail_idx_ptr = vq->avail_idx;
    cpu_mb();
    *vq->notify_addr = vq->index;

    while (*vq->used_idx_ptr == vq->last_used_idx && spins-- > 0) {
        cpu_pause();
    }
    if (*vq->used_idx_ptr == vq->last_used_idx) {
        g_snd.err_count++;
        irq_restore(fl);
        return 0u;
    }
    vq->last_used_idx = *vq->used_idx_ptr;
    if (resp && resp_len) {
        k_memcpy(resp, g_snd.ctrl_page + resp_off, resp_len);
    }
    rh = (virtio_snd_hdr_t *)(g_snd.ctrl_page + resp_off);
    code = rh->code;
    irq_restore(fl);
    return code;
}

/* Reclaim completed TX periods and credit sample-accurate bytes_played! */
static void tx_reclaim(void) {
    vio_vq_t *vq = &g_snd.txq;
    u32 c;
    while (vq->last_used_idx != *vq->used_idx_ptr) {
        u16 uidx = (u16)(vq->last_used_idx % vq->size);
        u32 head = vq->used_ring[uidx].id;
        u32 slot = head / 3u;
        vq->last_used_idx++;
        if (slot < NUM_TX_SLOTS && g_snd.slot_busy[slot]) {
            for (c = 0; c < VIOSND9_MAX_CLIENTS; c++) {
                if (g_snd.slot_client_bytes[slot][c]) {
                    g_snd.clients[c].bytes_played += g_snd.slot_client_bytes[slot][c];
                    g_snd.slot_client_bytes[slot][c] = 0;
                }
            }
            if (g_snd.slot_ds_bytes[slot]) {
                g_snd.ds_played_total += g_snd.slot_ds_bytes[slot];
                g_snd.ds_last_reclaim_ms = vmm_GetLastUpdatedSystemTime();
                g_snd.slot_ds_bytes[slot] = 0;
            }
            g_snd.slot_busy[slot] = 0;
            if (g_snd.in_flight > 0) g_snd.in_flight--;
            g_snd.periods_done++;
        }
    }
}

/* Read one source stereo sample pair from client's ring at byte offset pos */
static void read_client_frame(const snd_client_t *cl, u32 pos, s32 *out_l, s32 *out_r) {
    const u8 *r = cl->ring;
    if (cl->bits == 16) {
        u32 p0 = pos & CLIENT_RING_MASK;
        u32 p1 = (pos + 1u) & CLIENT_RING_MASK;
        s16 sl = (s16)((u16)r[p0] | ((u16)r[p1] << 8));
        *out_l = (s32)sl;
        if (cl->channels == 2) {
            u32 p2 = (pos + 2u) & CLIENT_RING_MASK;
            u32 p3 = (pos + 3u) & CLIENT_RING_MASK;
            s16 sr = (s16)((u16)r[p2] | ((u16)r[p3] << 8));
            *out_r = (s32)sr;
        } else {
            *out_r = (s32)sl;
        }
    } else {
        s32 sl = ((s32)r[pos & CLIENT_RING_MASK] - 128) << 8;
        *out_l = sl;
        if (cl->channels == 2) {
            *out_r = ((s32)r[(pos + 1u) & CLIENT_RING_MASK] - 128) << 8;
        } else {
            *out_r = sl;
        }
    }
}

static void probe_ivshm_audio(void) {
    u8 b, d, f;
    if (g_snd.ivshm_found) return;
    for (b = 0; b < 4u && !g_snd.ivshm_found; b++) {
        for (d = 0; d < 32u && !g_snd.ivshm_found; d++) {
            u16 vid = pci_read16(b, d, 0, PCI_REG_VENDOR_ID);
            u8 hdr, mf;
            if (vid == 0xFFFFu) continue;
            hdr = pci_read8(b, d, 0, PCI_REG_HEADER_TYPE);
            mf = (hdr & 0x80u) ? 8u : 1u;
            for (f = 0; f < mf; f++) {
                if (pci_read16(b, d, f, PCI_REG_VENDOR_ID) == 0x1AF4u &&
                    pci_read16(b, d, f, 0x02u) == 0x1110u) {
                    u32 bar2_raw = pci_read32(b, d, f, 0x18u);
                    u32 bar2_hi = 0, phys = 0;
                    u16 cmd = pci_read16(b, d, f, PCI_REG_COMMAND);
                    u8 is_64 = (u8)((((bar2_raw >> 1) & 3u) == 2u) ? 1u : 0u);
                    if (bar2_raw & 1u) break;
                    if (is_64) bar2_hi = pci_read32(b, d, f, 0x1Cu);
                    phys = (is_64 && bar2_hi != 0u) ? 0u : (bar2_raw & 0xFFFFFFF0UL);
                    if (phys != 0u) {
                        u32 lin;
                        if (!(cmd & PCI_CMD_MEM_SPACE)) {
                            pci_write16(b, d, f, PCI_REG_COMMAND,
                                        (u16)(cmd | PCI_CMD_MEM_SPACE | PCI_CMD_BUS_MASTER));
                        }
                        lin = vmm_MapPhysToLinear(phys + VIOSND_SHM_OFFSET, 4096u, 0);
                        if (lin) {
                            g_snd.ivshm_found    = 1u;
                            g_snd.ivshm_bus      = b;
                            g_snd.ivshm_dev      = d;
                            g_snd.ivshm_func     = f;
                            g_snd.ivshm_is64     = is_64;
                            g_snd.ivshm_bar2_raw = bar2_raw;
                            g_snd.ivshm_phys     = phys;
                            g_snd.shm_audio      = (viosnd_shm_page_t *)lin;
                            dbg_str("[viosnd9] Mapped IVSHMEM Audio Control @ ");
                            dbg_hex(phys + VIOSND_SHM_OFFSET);
                            dbg_str(" magic="); dbg_hex(g_snd.shm_audio->magic);
                            dbg_str(" sinks="); dbg_dec(g_snd.shm_audio->sink_count);
                            dbg_str("\r\n");
                        }
                    }
                    break;
                }
            }
        }
    }
}

/* IRQ/CLI-safe pure-memory check (zero PCI I/O, zero VMM calls) */
static int ivshm_audio_ready_fast(void) {
    u32 sc;
    if (!g_snd.shm_audio) return 0;
    if (g_snd.shm_audio->magic != VIOSND_SHM_MAGIC ||
        g_snd.shm_audio->version != VIOSND_SHM_VERSION) return 0;
    sc = g_snd.shm_audio->sink_count;
    return (sc >= 1u && sc <= VIOSND_MAX_HOST_SINKS) ? 1 : 0;
}

/* Task-time check (IF=1): lazily maps IVSHMEM and only touches PCI config if PnP disabled BAR2 */
static int ivshm_audio_ready(void) {
    if (!g_snd.ivshm_found) probe_ivshm_audio();
    if (!g_snd.shm_audio) return 0;
    if (g_snd.shm_audio->magic != VIOSND_SHM_MAGIC) {
        u16 cmd = pci_read16(g_snd.ivshm_bus, g_snd.ivshm_dev, g_snd.ivshm_func, PCI_REG_COMMAND);
        if (!(cmd & PCI_CMD_MEM_SPACE)) {
            u32 cur = pci_read32(g_snd.ivshm_bus, g_snd.ivshm_dev, g_snd.ivshm_func, 0x18u);
            if ((cur & 0xFFFFFFF0UL) != g_snd.ivshm_phys) {
                pci_write32(g_snd.ivshm_bus, g_snd.ivshm_dev, g_snd.ivshm_func, 0x18u, g_snd.ivshm_bar2_raw);
                if (g_snd.ivshm_is64) {
                    pci_write32(g_snd.ivshm_bus, g_snd.ivshm_dev, g_snd.ivshm_func, 0x1Cu, 0u);
                }
            }
            pci_write16(g_snd.ivshm_bus, g_snd.ivshm_dev, g_snd.ivshm_func, PCI_REG_COMMAND,
                        (u16)(cmd | PCI_CMD_MEM_SPACE | PCI_CMD_BUS_MASTER));
        }
    }
    return ivshm_audio_ready_fast();
}

static void ivshm_push_cmd(u32 cmd, u32 sink_idx, u16 vol_l, u16 vol_r, u16 mute) {
    viosnd_shm_page_t *shm = g_snd.shm_audio;
    u32 widx, slot;
    if (!ivshm_audio_ready()) return;
    widx = shm->cmd_write_idx;
    slot = widx & (VIOSND_CMD_RING_SIZE - 1u);
    shm->cmds[slot].cmd      = cmd;
    shm->cmds[slot].sink_idx = sink_idx;
    shm->cmds[slot].vol_l    = vol_l;
    shm->cmds[slot].vol_r    = vol_r;
    shm->cmds[slot].mute     = mute;
    shm->cmds[slot].pad      = 0u;
    cpu_mb();
    shm->cmd_write_idx = widx + 1u;
    cpu_mb();
}

/* Read one stereo sample pair from DirectSound primary buffer at byte offset pos */
static void read_ds_frame(u32 pos, s32 *out_l, s32 *out_r) {
    const u8 *r = g_snd.ds_buf;
    u32 sz = g_snd.ds_buf_size;
    if (pos >= sz) pos -= sz;
    if (g_snd.ds_bits == 16u) {
        u32 p1 = pos + 1u;
        if (p1 >= sz) p1 -= sz;
        *out_l = (s32)(s16)((u16)r[pos] | ((u16)r[p1] << 8));
        if (g_snd.ds_channels == 2u) {
            u32 p2 = p1 + 1u;
            u32 p3;
            if (p2 >= sz) p2 -= sz;
            p3 = p2 + 1u;
            if (p3 >= sz) p3 -= sz;
            *out_r = (s32)(s16)((u16)r[p2] | ((u16)r[p3] << 8));
        } else {
            *out_r = *out_l;
        }
    } else {
        s32 sl = ((s32)r[pos] - 128) << 8;
        *out_l = sl;
        if (g_snd.ds_channels == 2u) {
            u32 p1 = pos + 1u;
            if (p1 >= sz) p1 -= sz;
            *out_r = ((s32)r[p1] - 128) << 8;
        } else {
            *out_r = sl;
        }
    }
}

static u32 client_need_period_bytes(const snd_client_t *cl) {
    if (cl->sample_rate == OUT_RATE) {
        return PERIOD_FRAMES * (u32)cl->frame_bytes;
    }
    return (((PERIOD_FRAMES * cl->step_16) + 0xFFFFu) >> 16) * (u32)cl->frame_bytes;
}

static int mix_one_period(u32 slot, int allow_partial) {
    s16 *dst = g_snd.tx_buf[slot];
    u32 c, i;
    int any_data = 0;
    int any_full = 0;
    u32 gw_l = g_snd.wave_mute ? 0u : (u32)g_snd.wave_vol_l;
    u32 gw_r = g_snd.wave_mute ? 0u : (u32)g_snd.wave_vol_r;
    /* Only apply software master gain when host PipeWire IVSHMEM sync is absent (avoid double attenuation!) */
    if (!ivshm_audio_ready_fast()) {
        if (g_snd.fb_master_mute) {
            gw_l = 0u; gw_r = 0u;
        } else {
            if (g_snd.fb_master_vol_l < 0xFFFFu) gw_l = (gw_l * (u32)g_snd.fb_master_vol_l) >> 16;
            if (g_snd.fb_master_vol_r < 0xFFFFu) gw_r = (gw_r * (u32)g_snd.fb_master_vol_r) >> 16;
        }
    }

    /* Mid-stream anti-cutout guard: when in_flight > 0 and DirectSound is not
     * running, never zero-pad a partial WaveOut tail into a full VirtIO period! */
    if (!g_snd.ds_playing && !allow_partial) {
        for (c = 0; c < VIOSND9_MAX_CLIENTS; c++) {
            snd_client_t *cl = &g_snd.clients[c];
            if (!cl->in_use || cl->paused || !cl->ring) continue;
            if ((cl->w_pos - cl->r_pos) >= client_need_period_bytes(cl)) {
                any_full = 1;
                break;
            }
        }
        if (!any_full) return 0;
    }

    k_memset(dst, 0, PERIOD_BYTES);
    for (c = 0; c < VIOSND9_MAX_CLIENTS; c++) {
        g_snd.slot_client_bytes[slot][c] = 0;
    }
    g_snd.slot_ds_bytes[slot] = 0;

    /* 1. Mix Native DirectSound Primary Circular Buffer (if playing) */
    if (g_snd.ds_playing && g_snd.ds_buf && g_snd.ds_buf_size >= (u32)g_snd.ds_frame_bytes) {
        u32 vl = (u32)g_snd.ds_vol_l;
        u32 vr = (u32)g_snd.ds_vol_r;
        u32 sz = g_snd.ds_buf_size;
        u32 rpos = g_snd.ds_read_pos;
        u32 ds_consumed = 0u;
        if (gw_l < 0xFFFFu) vl = (vl * gw_l) >> 16;
        if (gw_r < 0xFFFFu) vr = (vr * gw_r) >> 16;
        any_data = 1;

        if (g_snd.ds_rate == OUT_RATE && g_snd.ds_channels == 2u && g_snd.ds_bits == 16u) {
            for (i = 0; i < PERIOD_FRAMES; i++) {
                s32 sl, sr;
                if (rpos + 4u <= sz) {
                    const s16 *sp = (const s16 *)(g_snd.ds_buf + rpos);
                    sl = (s32)sp[0];
                    sr = (s32)sp[1];
                } else {
                    read_ds_frame(rpos, &sl, &sr);
                }
                if (vl < 0xFFFFu) sl = (sl * (s32)vl) >> 16;
                if (vr < 0xFFFFu) sr = (sr * (s32)vr) >> 16;
                dst[i * 2u + 0u] = (s16)sl;
                dst[i * 2u + 1u] = (s16)sr;
                rpos += 4u;
                if (rpos >= sz) rpos -= sz;
            }
            ds_consumed = PERIOD_FRAMES << 2;
        } else {
            u32 step = g_snd.ds_step_16;
            u32 fb   = (u32)g_snd.ds_frame_bytes;
            for (i = 0; i < PERIOD_FRAMES; i++) {
                s32 sl0, sr0, sl1, sr1, sl, sr, f15;
                u32 next_pos, adv_frames;
                read_ds_frame(rpos, &sl0, &sr0);
                next_pos = rpos + fb;
                if (next_pos >= sz) next_pos -= sz;
                read_ds_frame(next_pos, &sl1, &sr1);
                f15 = (s32)(g_snd.ds_frac_pos >> 1);
                sl = sl0 + (((sl1 - sl0) * f15) >> 15);
                sr = sr0 + (((sr1 - sr0) * f15) >> 15);
                if (vl < 0xFFFFu) sl = (sl * (s32)vl) >> 16;
                if (vr < 0xFFFFu) sr = (sr * (s32)vr) >> 16;
                dst[i * 2u + 0u] = (s16)sl;
                dst[i * 2u + 1u] = (s16)sr;

                g_snd.ds_frac_pos += step;
                adv_frames = g_snd.ds_frac_pos >> 16;
                g_snd.ds_frac_pos &= 0xFFFFu;
                if (adv_frames) {
                    u32 adv_bytes = adv_frames * fb;
                    rpos += adv_bytes;
                    while (rpos >= sz) rpos -= sz;
                    ds_consumed += adv_bytes;
                }
            }
        }
        g_snd.ds_read_pos    = rpos;
        g_snd.ds_read_total += ds_consumed;
        g_snd.slot_ds_bytes[slot] = ds_consumed;
    }

    /* 2. Mix up to 4 simultaneous WaveOut clients */
    for (c = 0; c < VIOSND9_MAX_CLIENTS; c++) {
        snd_client_t *cl = &g_snd.clients[c];
        u32 avail, need_b, consumed = 0;
        u32 vl, vr;
        if (!cl->in_use || cl->paused || !cl->ring) continue;
        avail = cl->w_pos - cl->r_pos;
        if (avail < cl->frame_bytes) continue;
        need_b = client_need_period_bytes(cl);
        if (avail < need_b && !allow_partial) {
            /* If DirectSound is continuously keeping in_flight > 0, hold a partial
             * WaveOut tail briefly (2 ticks = ~8ms) in case more writes arrive, then flush! */
            if (!g_snd.ds_playing) continue;
            if (cl->tail_ticks < 2u) {
                cl->tail_ticks++;
                continue;
            }
        }
        cl->tail_ticks = 0u;

        any_data = 1;
        vl = (u32)cl->vol_l;
        vr = (u32)cl->vol_r;
        if (gw_l < 0xFFFFu) vl = (vl * gw_l) >> 16;
        if (gw_r < 0xFFFFu) vr = (vr * gw_r) >> 16;

        if (cl->sample_rate == OUT_RATE && cl->channels == 2 && cl->bits == 16) {
            /* Fast exact 1:1 44.1 kHz 16-bit stereo path */
            u32 frames = avail >> 2;
            if (frames > PERIOD_FRAMES) frames = PERIOD_FRAMES;
            for (i = 0; i < frames; i++) {
                u32 p = (cl->r_pos + (i << 2)) & CLIENT_RING_MASK;
                s32 sl, sr, ml, mr;
                if (p + 4u <= CLIENT_RING_BYTES) {
                    const s16 *sp = (const s16 *)(cl->ring + p);
                    sl = (s32)sp[0];
                    sr = (s32)sp[1];
                } else {
                    read_client_frame(cl, cl->r_pos + (i << 2), &sl, &sr);
                }
                if (vl < 0xFFFFu) sl = (sl * (s32)vl) >> 16;
                if (vr < 0xFFFFu) sr = (sr * (s32)vr) >> 16;
                ml = (s32)dst[i * 2u + 0u] + sl;
                mr = (s32)dst[i * 2u + 1u] + sr;
                if (ml > 32767) ml = 32767; else if (ml < -32768) ml = -32768;
                if (mr > 32767) mr = 32767; else if (mr < -32768) mr = -32768;
                dst[i * 2u + 0u] = (s16)ml;
                dst[i * 2u + 1u] = (s16)mr;
            }
            consumed = frames << 2;
            cl->r_pos += consumed;
        } else {
            /* General 16.16 linear-interpolating resampler -> 44.1k S16 stereo */
            u32 step = cl->step_16;
            u32 fb   = cl->frame_bytes;
            for (i = 0; i < PERIOD_FRAMES; i++) {
                s32 sl0, sr0, sl1, sr1, sl, sr, ml, mr, f15;
                u32 adv_frames, rem_now;
                rem_now = cl->w_pos - cl->r_pos;
                if (rem_now < fb) break;
                read_client_frame(cl, cl->r_pos, &sl0, &sr0);
                if (rem_now >= fb * 2u) {
                    read_client_frame(cl, cl->r_pos + fb, &sl1, &sr1);
                } else {
                    sl1 = sl0;
                    sr1 = sr0;
                }
                f15 = (s32)(cl->frac_pos >> 1);
                sl = sl0 + (((sl1 - sl0) * f15) >> 15);
                sr = sr0 + (((sr1 - sr0) * f15) >> 15);
                if (vl < 0xFFFFu) sl = (sl * (s32)vl) >> 16;
                if (vr < 0xFFFFu) sr = (sr * (s32)vr) >> 16;
                ml = (s32)dst[i * 2u + 0u] + sl;
                mr = (s32)dst[i * 2u + 1u] + sr;
                if (ml > 32767) ml = 32767; else if (ml < -32768) ml = -32768;
                if (mr > 32767) mr = 32767; else if (mr < -32768) mr = -32768;
                dst[i * 2u + 0u] = (s16)ml;
                dst[i * 2u + 1u] = (s16)mr;

                cl->frac_pos += step;
                adv_frames = cl->frac_pos >> 16;
                cl->frac_pos &= 0xFFFFu;
                if (adv_frames) {
                    u32 adv_bytes = adv_frames * fb;
                    u32 rem = cl->w_pos - cl->r_pos;
                    if (adv_bytes > rem) adv_bytes = rem - (rem % fb);
                    cl->r_pos += adv_bytes;
                    consumed  += adv_bytes;
                }
            }
        }
        g_snd.slot_client_bytes[slot][c] = consumed;
    }
    return any_data;
}

static void submit_tx_slot(u32 slot) {
    vio_vq_t *vq = &g_snd.txq;
    u16 d0 = (u16)(slot * 3u);
    u16 aidx;
    u32 xfer_off   = slot * sizeof(virtio_snd_pcm_xfer_t);
    u32 status_off = (NUM_TX_SLOTS * sizeof(virtio_snd_pcm_xfer_t)) + slot * sizeof(virtio_snd_pcm_status_t);

    g_snd.meta->xfer[slot].stream_id = 0u;
    g_snd.meta->status[slot].status  = 0u;
    g_snd.meta->status[slot].latency_bytes = 0u;

    vq->desc[d0 + 0u].addr  = g_snd.meta_phys + xfer_off;
    vq->desc[d0 + 0u].len   = sizeof(virtio_snd_pcm_xfer_t);
    vq->desc[d0 + 0u].flags = VRING_DESC_F_NEXT;
    vq->desc[d0 + 0u].next  = (u16)(d0 + 1u);

    vq->desc[d0 + 1u].addr  = g_snd.tx_phys[slot];
    vq->desc[d0 + 1u].len   = PERIOD_BYTES;
    vq->desc[d0 + 1u].flags = VRING_DESC_F_NEXT;
    vq->desc[d0 + 1u].next  = (u16)(d0 + 2u);

    vq->desc[d0 + 2u].addr  = g_snd.meta_phys + status_off;
    vq->desc[d0 + 2u].len   = sizeof(virtio_snd_pcm_status_t);
    vq->desc[d0 + 2u].flags = VRING_DESC_F_WRITE;
    vq->desc[d0 + 2u].next  = 0;

    g_snd.slot_busy[slot] = 1;
    g_snd.in_flight++;
    g_snd.periods_sent++;

    aidx = vq->avail_idx;
    vq->avail_ring[aidx % vq->size] = d0;
    cpu_mb();
    vq->avail_idx = (u16)(aidx + 1u);
    *vq->avail_idx_ptr = vq->avail_idx;
    cpu_mb();
    *vq->notify_addr = vq->index;
}

static void ensure_pci_enabled(void) {
    u16 cmd;
    /* Fast path: skip PCI config I/O unless MMIO actually reads 0xFF (PnP cleared MEM/BAR) */
    if (g_snd.common_cfg && g_snd.common_cfg->device_status != 0xFFu) return;
    cmd = pci_read16(g_snd.pci_bus, g_snd.pci_dev, g_snd.pci_func, PCI_REG_COMMAND);
    if ((cmd & (PCI_CMD_MEM_SPACE | PCI_CMD_BUS_MASTER)) != (PCI_CMD_MEM_SPACE | PCI_CMD_BUS_MASTER)) {
        u8 b;
        for (b = 0; b < 6; b++) {
            if (g_snd.bar_phys[b]) {
                u32 cur = pci_read32(g_snd.pci_bus, g_snd.pci_dev, g_snd.pci_func, (u8)(PCI_REG_BAR0 + b * 4u));
                if ((cur & 0xFFFFFFF0UL) != g_snd.bar_phys[b]) {
                    pci_write32(g_snd.pci_bus, g_snd.pci_dev, g_snd.pci_func,
                                (u8)(PCI_REG_BAR0 + b * 4u), g_snd.bar_phys[b]);
                    dbg_str("[viosnd9] Restored BAR"); dbg_dec(b);
                    dbg_str("="); dbg_hex(g_snd.bar_phys[b]); dbg_str("\r\n");
                }
            }
        }
        pci_write16(g_snd.pci_bus, g_snd.pci_dev, g_snd.pci_func, PCI_REG_COMMAND,
                    (u16)(cmd | PCI_CMD_MEM_SPACE | PCI_CMD_BUS_MASTER | PCI_CMD_INTX_DISABLE));
        dbg_str("[viosnd9] Re-enabled PCI MEM+BM after PnP!\r\n");
    }
}

static void viosnd_pump(void) {
    u32 flags;
    if (!g_snd.initialized || !g_snd.stream_started) return;
    flags = irq_save_disable();
    ensure_pci_enabled();
    tx_reclaim();
    if (g_snd.ds_playing && g_snd.ds_periods > 0u && g_snd.in_flight == 0u) {
        g_snd.ds_underruns++;
    }
    while (g_snd.in_flight < MAX_IN_FLIGHT) {
        u32 slot, found = NUM_TX_SLOTS;
        int allow_partial = (g_snd.in_flight == 0u) ? 1 : 0;
        for (slot = 0; slot < NUM_TX_SLOTS; slot++) {
            if (!g_snd.slot_busy[slot]) { found = slot; break; }
        }
        if (found >= NUM_TX_SLOTS) break;
        if (!mix_one_period(found, allow_partial)) break;
        if (g_snd.slot_ds_bytes[found] > 0u) g_snd.ds_periods++;
        submit_tx_slot(found);
    }
    irq_restore(flags);
}

/* ============================================================================
 * VirtIO-Sound 1.2 RX PCM Capture Stream (WaveIn / Host PipeWire Microphone)
 * Stream 1 is opened/started on demand when a Win98 app calls waveInOpen/Start
 * and stopped/released on waveInClose so PipeWire mic stays idle otherwise.
 * ============================================================================ */

static void submit_rx_slot(u32 slot) {
    vio_vq_t *vq = &g_snd.rxq;
    u16 d0 = (u16)(slot * 3u);
    u16 aidx;
    u32 xfer_off   = (u32)((u8 *)&g_snd.meta->rx_xfer[slot]   - (u8 *)g_snd.meta);
    u32 status_off = (u32)((u8 *)&g_snd.meta->rx_status[slot] - (u8 *)g_snd.meta);

    g_snd.meta->rx_xfer[slot].stream_id     = g_snd.rx_stream_id;
    g_snd.meta->rx_status[slot].status      = 0u;
    g_snd.meta->rx_status[slot].latency_bytes = 0u;

    vq->desc[d0 + 0u].addr  = g_snd.meta_phys + xfer_off;
    vq->desc[d0 + 0u].len   = sizeof(virtio_snd_pcm_xfer_t);
    vq->desc[d0 + 0u].flags = VRING_DESC_F_NEXT;
    vq->desc[d0 + 0u].next  = (u16)(d0 + 1u);

    vq->desc[d0 + 1u].addr  = g_snd.rx_phys[slot];
    vq->desc[d0 + 1u].len   = RX_PERIOD_BYTES;
    vq->desc[d0 + 1u].flags = VRING_DESC_F_NEXT | VRING_DESC_F_WRITE;
    vq->desc[d0 + 1u].next  = (u16)(d0 + 2u);

    vq->desc[d0 + 2u].addr  = g_snd.meta_phys + status_off;
    vq->desc[d0 + 2u].len   = sizeof(virtio_snd_pcm_status_t);
    vq->desc[d0 + 2u].flags = VRING_DESC_F_WRITE;
    vq->desc[d0 + 2u].next  = 0;

    g_snd.rx_slot_busy[slot] = 1u;
    g_snd.rx_in_flight++;

    aidx = vq->avail_idx;
    vq->avail_ring[aidx % vq->size] = d0;
    cpu_mb();
    vq->avail_idx = (u16)(aidx + 1u);
    *vq->avail_idx_ptr = vq->avail_idx;
    cpu_mb();
    *vq->notify_addr = vq->index;
}

/* Must be called with interrupts disabled (CLI) */
static void rx_push_stereo_bytes(const u8 *src, u32 bytes) {
    u32 woff, first, used;
    if (!g_snd.rx_ring || bytes == 0u) return;
    if (bytes > RX_RING_BYTES) {
        src   += (bytes - RX_RING_BYTES);
        bytes  = RX_RING_BYTES;
    }
    used = g_snd.rx_w_pos - g_snd.rx_r_pos;
    if (used + bytes > RX_RING_BYTES) {
        u32 drop = (used + bytes) - RX_RING_BYTES;
        drop = (drop + 3u) & ~3u;
        g_snd.rx_r_pos += drop;
    }
    woff  = g_snd.rx_w_pos & RX_RING_MASK;
    first = RX_RING_BYTES - woff;
    if (first > bytes) first = bytes;
    k_memcpy(g_snd.rx_ring + woff, src, first);
    if (bytes > first) {
        k_memcpy(g_snd.rx_ring, src + first, bytes - first);
    }
    g_snd.rx_w_pos += bytes;
}

/* Must be called with interrupts disabled (CLI) */
static void rx_harvest_used_locked(int resubmit) {
    vio_vq_t *vq = &g_snd.rxq;
    u32 hw_fb;
    if (!g_snd.rx_avail || !vq->size) return;
    hw_fb = (g_snd.rx_hw_channels == 1u) ? 2u : 4u;
    while (vq->last_used_idx != *vq->used_idx_ptr) {
        u16 uidx = (u16)(vq->last_used_idx % vq->size);
        u32 head = vq->used_ring[uidx].id;
        u32 ulen = vq->used_ring[uidx].len;
        u32 slot;
        vq->last_used_idx++;
        if ((head % 3u) != 0u) continue;
        slot = head / 3u;
        if (slot < NUM_RX_SLOTS && g_snd.rx_slot_busy[slot]) {
            u32 st = g_snd.meta->rx_status[slot].status;
            u32 dlen = (ulen > sizeof(virtio_snd_pcm_status_t))
                           ? (ulen - sizeof(virtio_snd_pcm_status_t)) : 0u;
            g_snd.rx_slot_busy[slot] = 0u;
            if (g_snd.rx_in_flight > 0u) g_snd.rx_in_flight--;
            if (dlen > RX_PERIOD_BYTES) dlen = RX_PERIOD_BYTES;
            /* QEMU return_rx_buffer() writes virtio_snd_pcm_status at byte offset
             * buffer->size inside in_sg rather than at RX_PERIOD_BYTES on partial periods. */
            if (st == 0u && dlen > 0u && dlen < RX_PERIOD_BYTES &&
                dlen + sizeof(virtio_snd_pcm_status_t) <= RX_PERIOD_BYTES) {
                const u8 *p = ((const u8 *)g_snd.rx_buf[slot]) + dlen;
                st = (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
            }
            dlen -= (dlen % hw_fb);
            if (g_snd.rx_running && st == VIRTIO_SND_S_OK && dlen >= hw_fb) {
                if (g_snd.rx_hw_channels == 2u) {
                    rx_push_stereo_bytes((const u8 *)g_snd.rx_buf[slot], dlen);
                } else {
                    /* Expand mono S16 hardware capture to stereo S16 inside rx_ring */
                    u32 frames = dlen >> 1;
                    u32 i;
                    const s16 *sp = g_snd.rx_buf[slot];
                    for (i = 0; i < frames; i++) {
                        s16 pair[2];
                        pair[0] = sp[i];
                        pair[1] = sp[i];
                        rx_push_stereo_bytes((const u8 *)pair, 4u);
                    }
                }
                g_snd.rx_periods_done++;
            }
            if (resubmit && g_snd.rx_running) {
                submit_rx_slot(slot);
            }
        }
    }
}

static void rx_read_ring_frame(u32 pos, s32 *out_l, s32 *out_r) {
    const u8 *r = g_snd.rx_ring;
    u32 p = pos & RX_RING_MASK;
    if (p + 4u <= RX_RING_BYTES) {
        const s16 *sp = (const s16 *)(r + p);
        *out_l = (s32)sp[0];
        *out_r = (s32)sp[1];
    } else {
        u32 p1 = (pos + 1u) & RX_RING_MASK;
        u32 p2 = (pos + 2u) & RX_RING_MASK;
        u32 p3 = (pos + 3u) & RX_RING_MASK;
        *out_l = (s32)(s16)((u16)r[p]  | ((u16)r[p1] << 8));
        *out_r = (s32)(s16)((u16)r[p2] | ((u16)r[p3] << 8));
    }
}

static u32 rx_open_stream(u32 rate, u8 ch, u8 bits) {
    virtio_snd_pcm_set_params_t sp;
    virtio_snd_pcm_hdr_t ph;
    u32 rc, fl;

    if (!g_snd.initialized || !g_snd.rx_avail || !g_snd.rx_ring) return 1u;
    if (g_snd.rx_open) return 2u;
    if (rate < 4000u || rate > 48000u) return 3u;
    if (ch != 1u && ch != 2u) return 3u;
    if (bits != 8u && bits != 16u) return 3u;

    viosnd_flush_unlocks();
    ensure_pci_enabled();

    k_memset(&sp, 0, sizeof(sp));
    sp.hdr.hdr.code  = VIRTIO_SND_R_PCM_SET_PARAMS;
    sp.hdr.stream_id = g_snd.rx_stream_id;
    sp.buffer_bytes  = NUM_RX_SLOTS * RX_PERIOD_BYTES;
    sp.period_bytes  = RX_PERIOD_BYTES;
    sp.features      = 0u;
    sp.channels      = g_snd.rx_hw_channels;
    sp.format        = VIRTIO_SND_PCM_FMT_S16;
    sp.rate          = g_snd.rx_hw_rate_code;
    rc = ctrl_exec(&sp, sizeof(sp), 0, sizeof(virtio_snd_hdr_t));
    if (rc != VIRTIO_SND_S_OK) {
        dbg_str("[viosnd9] RX SET_PARAMS failed rc="); dbg_hex(rc); dbg_str("\r\n");
        return 4u;
    }

    ph.hdr.code  = VIRTIO_SND_R_PCM_PREPARE;
    ph.stream_id = g_snd.rx_stream_id;
    rc = ctrl_exec(&ph, sizeof(ph), 0, sizeof(virtio_snd_hdr_t));
    if (rc != VIRTIO_SND_S_OK) {
        dbg_str("[viosnd9] RX PREPARE failed rc="); dbg_hex(rc); dbg_str("\r\n");
        return 5u;
    }

    fl = irq_save_disable();
    g_snd.rx_rate           = rate;
    g_snd.rx_channels       = ch;
    g_snd.rx_bits           = bits;
    g_snd.rx_frame_bytes    = (u16)(ch * (bits >> 3));
    g_snd.rx_step_16        = (g_snd.rx_hw_rate << 16) / rate;
    g_snd.rx_frac_pos       = 0u;
    g_snd.rx_r_pos          = 0u;
    g_snd.rx_w_pos          = 0u;
    g_snd.rx_bytes_recorded = 0u;
    g_snd.rx_periods_done   = 0u;
    g_snd.rx_running        = 0u;
    g_snd.rx_open           = 1u;
    irq_restore(fl);

    dbg_str("[viosnd9] RX Open stream="); dbg_dec(g_snd.rx_stream_id);
    dbg_str(" guest="); dbg_dec(rate); dbg_str("Hz/"); dbg_dec(ch);
    dbg_str("ch/"); dbg_dec(bits); dbg_str("b\r\n");
    return 0u;
}

static u32 rx_start_stream(void) {
    virtio_snd_pcm_hdr_t ph;
    u32 rc, fl, s;

    if (!g_snd.initialized || !g_snd.rx_open) return 1u;
    if (g_snd.rx_running) return 0u;
    ensure_pci_enabled();

    ph.hdr.code  = VIRTIO_SND_R_PCM_START;
    ph.stream_id = g_snd.rx_stream_id;
    rc = ctrl_exec(&ph, sizeof(ph), 0, sizeof(virtio_snd_hdr_t));
    if (rc != VIRTIO_SND_S_OK) {
        dbg_str("[viosnd9] RX START failed rc="); dbg_hex(rc); dbg_str("\r\n");
        return 2u;
    }

    fl = irq_save_disable();
    g_snd.rx_running = 1u;
    rx_harvest_used_locked(0);
    for (s = 0; s < NUM_RX_SLOTS; s++) {
        if (!g_snd.rx_slot_busy[s]) {
            submit_rx_slot(s);
        }
    }
    irq_restore(fl);
    return 0u;
}

static void rx_stop_stream(void) {
    virtio_snd_pcm_hdr_t ph;
    u32 fl;

    if (!g_snd.initialized || !g_snd.rx_open || !g_snd.rx_running) return;
    ensure_pci_enabled();

    fl = irq_save_disable();
    rx_harvest_used_locked(0);
    g_snd.rx_running = 0u;
    irq_restore(fl);

    ph.hdr.code  = VIRTIO_SND_R_PCM_STOP;
    ph.stream_id = g_snd.rx_stream_id;
    ctrl_exec(&ph, sizeof(ph), 0, sizeof(virtio_snd_hdr_t));

    fl = irq_save_disable();
    rx_harvest_used_locked(0);
    irq_restore(fl);
}

static void rx_reset_stream(void) {
    virtio_snd_pcm_set_params_t sp;
    virtio_snd_pcm_hdr_t ph;
    u32 fl, s, rc;
    if (!g_snd.initialized || !g_snd.rx_open) return;
    rx_stop_stream();

    /* Flush any partial RX buffers still sitting inside QEMU's stream->queue via
     * PCM_RELEASE, then re-PREPARE so a subsequent waveInStart() starts clean! */
    ensure_pci_enabled();
    ph.hdr.code  = VIRTIO_SND_R_PCM_RELEASE;
    ph.stream_id = g_snd.rx_stream_id;
    ctrl_exec(&ph, sizeof(ph), 0, sizeof(virtio_snd_hdr_t));

    fl = irq_save_disable();
    rx_harvest_used_locked(0);
    for (s = 0; s < NUM_RX_SLOTS; s++) g_snd.rx_slot_busy[s] = 0u;
    g_snd.rx_in_flight      = 0u;
    g_snd.rx_r_pos          = 0u;
    g_snd.rx_w_pos          = 0u;
    g_snd.rx_frac_pos       = 0u;
    g_snd.rx_bytes_recorded = 0u;
    irq_restore(fl);

    k_memset(&sp, 0, sizeof(sp));
    sp.hdr.hdr.code  = VIRTIO_SND_R_PCM_SET_PARAMS;
    sp.hdr.stream_id = g_snd.rx_stream_id;
    sp.buffer_bytes  = NUM_RX_SLOTS * RX_PERIOD_BYTES;
    sp.period_bytes  = RX_PERIOD_BYTES;
    sp.features      = 0u;
    sp.channels      = g_snd.rx_hw_channels;
    sp.format        = VIRTIO_SND_PCM_FMT_S16;
    sp.rate          = g_snd.rx_hw_rate_code;
    rc = ctrl_exec(&sp, sizeof(sp), 0, sizeof(virtio_snd_hdr_t));
    if (rc == VIRTIO_SND_S_OK) {
        ph.hdr.code  = VIRTIO_SND_R_PCM_PREPARE;
        ph.stream_id = g_snd.rx_stream_id;
        rc = ctrl_exec(&ph, sizeof(ph), 0, sizeof(virtio_snd_hdr_t));
    }
    if (rc != VIRTIO_SND_S_OK) {
        dbg_str("[viosnd9] RX Reset re-prepare failed rc="); dbg_hex(rc); dbg_str("\r\n");
    }
    viosnd_unlock_client(VIOSND9_IN_OWNER_SLOT);
}

static void rx_close_stream(void) {
    virtio_snd_pcm_hdr_t ph;
    u32 fl, s;
    u32 p_done, b_rec;

    if (!g_snd.rx_open) return;
    rx_stop_stream();
    if (g_snd.initialized) {
        ensure_pci_enabled();
        ph.hdr.code  = VIRTIO_SND_R_PCM_RELEASE;
        ph.stream_id = g_snd.rx_stream_id;
        ctrl_exec(&ph, sizeof(ph), 0, sizeof(virtio_snd_hdr_t));
    }

    fl = irq_save_disable();
    rx_harvest_used_locked(0);
    for (s = 0; s < NUM_RX_SLOTS; s++) g_snd.rx_slot_busy[s] = 0u;
    g_snd.rx_in_flight = 0u;
    p_done = g_snd.rx_periods_done;
    b_rec  = g_snd.rx_bytes_recorded;
    g_snd.rx_open    = 0u;
    g_snd.rx_running = 0u;
    g_snd.rx_r_pos   = 0u;
    g_snd.rx_w_pos   = 0u;
    irq_restore(fl);

    viosnd_unlock_client(VIOSND9_IN_OWNER_SLOT);
    dbg_str("[viosnd9] RX Close periods="); dbg_dec(p_done);
    dbg_str(" bytes="); dbg_dec(b_rec); dbg_str("\r\n");
}

static u32 rx_read_resampled(u32 dst_lin, u32 max_bytes) {
    u32 fl, s, fb, written = 0u;
    if (max_bytes > 8192u) max_bytes = 8192u;

    fl = irq_save_disable();
    if (!g_snd.initialized || !g_snd.rx_open || !g_snd.rx_ring) {
        irq_restore(fl);
        return 0u;
    }
    fb = (u32)g_snd.rx_frame_bytes;
    if (fb == 0u) {
        irq_restore(fl);
        return 0u;
    }
    max_bytes -= (max_bytes % fb);
    if (max_bytes > 0u && !is_range_writable(dst_lin, max_bytes)) {
        max_bytes = 0u;
    }

    ensure_pci_enabled();
    rx_harvest_used_locked(1);
    if (g_snd.rx_running) {
        for (s = 0; s < NUM_RX_SLOTS; s++) {
            if (!g_snd.rx_slot_busy[s]) submit_rx_slot(s);
        }
    }

    if (max_bytes > 0u) {
        u8 *dst = (u8 *)dst_lin;
        if (g_snd.rx_rate == g_snd.rx_hw_rate &&
            g_snd.rx_channels == 2u && g_snd.rx_bits == 16u) {
            /* Fast 1:1 44.1 kHz 16-bit Stereo copy */
            u32 avail = g_snd.rx_w_pos - g_snd.rx_r_pos;
            u32 want = (avail < max_bytes) ? avail : max_bytes;
            want &= ~3u;
            if (want > 0u) {
                u32 roff  = g_snd.rx_r_pos & RX_RING_MASK;
                u32 first = RX_RING_BYTES - roff;
                if (first > want) first = want;
                k_memcpy(dst, g_snd.rx_ring + roff, first);
                if (want > first) {
                    k_memcpy(dst + first, g_snd.rx_ring, want - first);
                }
                g_snd.rx_r_pos          += want;
                g_snd.rx_bytes_recorded += want;
                written = want;
            }
        } else {
            /* General 16.16 linear-interpolating resampler -> guest PCM format */
            u32 step = g_snd.rx_step_16;
            u8  ch   = g_snd.rx_channels;
            u8  bits = g_snd.rx_bits;
            while (written + fb <= max_bytes) {
                u32 avail_frames = (g_snd.rx_w_pos - g_snd.rx_r_pos) >> 2;
                u32 need_adv = (g_snd.rx_frac_pos + step) >> 16;
                u32 req_frames = (need_adv >= 2u) ? need_adv : 2u;
                s32 sl0, sr0, sl1, sr1, sl, sr, f15;
                u32 adv;

                if (avail_frames < req_frames) break;
                rx_read_ring_frame(g_snd.rx_r_pos, &sl0, &sr0);
                rx_read_ring_frame(g_snd.rx_r_pos + 4u, &sl1, &sr1);
                f15 = (s32)(g_snd.rx_frac_pos >> 1);
                sl = sl0 + (((sl1 - sl0) * f15) >> 15);
                sr = sr0 + (((sr1 - sr0) * f15) >> 15);
                if (sl > 32767) sl = 32767; else if (sl < -32768) sl = -32768;
                if (sr > 32767) sr = 32767; else if (sr < -32768) sr = -32768;

                if (ch == 1u) {
                    s32 mono = (sl + sr) >> 1;
                    if (bits == 16u) {
                        u16 u = (u16)(s16)mono;
                        dst[written + 0u] = (u8)(u & 0xFFu);
                        dst[written + 1u] = (u8)((u >> 8) & 0xFFu);
                    } else {
                        dst[written] = (u8)((mono >> 8) + 128);
                    }
                } else {
                    if (bits == 16u) {
                        u16 ul = (u16)(s16)sl;
                        u16 ur = (u16)(s16)sr;
                        dst[written + 0u] = (u8)(ul & 0xFFu);
                        dst[written + 1u] = (u8)((ul >> 8) & 0xFFu);
                        dst[written + 2u] = (u8)(ur & 0xFFu);
                        dst[written + 3u] = (u8)((ur >> 8) & 0xFFu);
                    } else {
                        dst[written + 0u] = (u8)((sl >> 8) + 128);
                        dst[written + 1u] = (u8)((sr >> 8) + 128);
                    }
                }
                written += fb;

                g_snd.rx_frac_pos += step;
                adv = g_snd.rx_frac_pos >> 16;
                g_snd.rx_frac_pos &= 0xFFFFu;
                g_snd.rx_r_pos += (adv << 2);
            }
            g_snd.rx_bytes_recorded += written;
        }
    }
    irq_restore(fl);
    return written;
}

/* ============================================================================
 * Native Ring-0 DirectSound VxD HAL (DSOUND.VXD Device ID 0x357E)
 * Exposes a 32 KB PR_SHARED fixed/locked primary circular ring buffer so
 * Microsoft DSOUND.VXD mixes all game voices directly in Ring 0 with ~25-40 ms
 * total latency (bypassing Win98 DirectSound Emulated WaveOut 150-300 ms lag).
 * ============================================================================ */

static void viosnd_arm_ring0_timer(u32 delay_ms) {
    u32 fl, h;
    if (vmm_GetVmmReenterCount() != 0u) return;
    fl = irq_save_disable();
    if (g_snd.ds_timer_handle != 0u || !g_snd.ds_playing || !g_snd.initialized) {
        irq_restore(fl);
        return;
    }
    irq_restore(fl);

    h = vmm_SetGlobalTimeOut(delay_ms, 0u, (u32)viosnd_ring0_timer_cb);
    if (h != 0u) {
        fl = irq_save_disable();
        if (g_snd.ds_timer_handle == 0u && g_snd.ds_playing && g_snd.initialized) {
            g_snd.ds_timer_handle = h;
            h = 0u;
        }
        irq_restore(fl);
        if (h != 0u && vmm_GetVmmReenterCount() == 0u) {
            vmm_CancelTimeOut(h);
        }
    }
}

static void viosnd_cancel_ring0_timer(void) {
    u32 fl, h;
    fl = irq_save_disable();
    h = g_snd.ds_timer_handle;
    g_snd.ds_timer_handle = 0u;
    irq_restore(fl);
    if (h != 0u && vmm_GetVmmReenterCount() == 0u) {
        vmm_CancelTimeOut(h);
    }
}

void __cdecl viosnd_on_ring0_timeout(void) {
    u32 fl = irq_save_disable();
    g_snd.ds_timer_handle = 0u;
    g_snd.ds_timer_ticks++;
    irq_restore(fl);
    if (!g_snd.initialized) return;
    viosnd_pump();
    if (g_snd.ds_playing) {
        viosnd_arm_ring0_timer(DS_TIMER_MS);
    }
}

static int guid_eq(const u8 *a, const u8 *b) {
    u32 i;
    if (!a || !b) return 0;
    for (i = 0; i < 16u; i++) {
        if (a[i] != b[i]) return 0;
    }
    return 1;
}

static const u8 k_iid_unknown[16] = {
    0x00,0x00,0x00,0x00, 0x00,0x00, 0x00,0x00, 0xC0,0x00, 0x00,0x00,0x00,0x00,0x00,0x46
};
static const u8 k_iid_ds_driver[16] = {
    0xC0,0x33,0x42,0x8C, 0xCC,0xB4, 0xCE,0x11, 0x92,0x94, 0x44,0x45,0x53,0x54,0x00,0x00
};
static const u8 k_iid_ds_buffer[16] = {
    0xC1,0x33,0x42,0x8C, 0xCC,0xB4, 0xCE,0x11, 0x92,0x94, 0x44,0x45,0x53,0x54,0x00,0x00
};

static void str_copy_z(char *dst, const char *src, u32 cap) {
    u32 i = 0u;
    if (!dst || cap == 0u) return;
    while (src && src[i] && i + 1u < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static u32 ds_apply_format(const wave_format_ex_t *pwfx) {
    u32 rate, fl;
    u8 ch, bits;
    if (!pwfx) return DSERR_INVALIDPARAM;
    if (pwfx->wFormatTag != 1u ||
        (pwfx->nChannels != 1u && pwfx->nChannels != 2u) ||
        (pwfx->wBitsPerSample != 8u && pwfx->wBitsPerSample != 16u) ||
        pwfx->nSamplesPerSec < 4000UL || pwfx->nSamplesPerSec > 48000UL) {
        return DSERR_BADFORMAT;
    }
    rate = pwfx->nSamplesPerSec;
    ch   = (u8)pwfx->nChannels;
    bits = (u8)pwfx->wBitsPerSample;
    fl = irq_save_disable();
    g_snd.ds_channels    = ch;
    g_snd.ds_bits        = bits;
    g_snd.ds_frame_bytes = (u16)(ch * (bits >> 3));
    g_snd.ds_rate        = rate;
    g_snd.ds_step_16     = (rate << 16) / OUT_RATE;
    g_snd.ds_frac_pos    = 0u;
    if (g_snd.ds_frame_bytes > 1u && g_snd.ds_buf_size > 0u) {
        g_snd.ds_read_pos -= (g_snd.ds_read_pos % (u32)g_snd.ds_frame_bytes);
    }
    irq_restore(fl);
    return DS_OK;
}

static u32 ds_one_period_bytes(void) {
    u32 fb = (u32)(g_snd.ds_frame_bytes ? g_snd.ds_frame_bytes : 4u);
    if (g_snd.ds_rate == OUT_RATE) return PERIOD_FRAMES * fb;
    return (((PERIOD_FRAMES * g_snd.ds_step_16) + 0xFFFFu) >> 16) * fb;
}

/* Forward declaration of COM objects */
typedef struct ds_buf_vtbl {
    u32 (__stdcall *QueryInterface)(void *self, const u8 *riid, void **ppv);
    u32 (__stdcall *AddRef)(void *self);
    u32 (__stdcall *Release)(void *self);
    u32 (__stdcall *Lock)(void *self, void **ppv1, u32 *pdw1, void **ppv2, u32 *pdw2,
                          u32 dwWritePos, u32 dwWriteLen, u32 dwFlags);
    u32 (__stdcall *Unlock)(void *self, void *pv1, u32 dw1, void *pv2, u32 dw2);
    u32 (__stdcall *SetFormat)(void *self, wave_format_ex_t *pwfx);
    u32 (__stdcall *SetFrequency)(void *self, u32 dwFrequency);
    u32 (__stdcall *SetVolumePan)(void *self, ds_volume_pan_t *pVolPan);
    u32 (__stdcall *SetPosition)(void *self, u32 dwNewPos);
    u32 (__stdcall *GetPosition)(void *self, u32 *pPlay, u32 *pWrite);
    u32 (__stdcall *Play)(void *self, u32 dwRes1, u32 dwRes2, u32 dwFlags);
    u32 (__stdcall *Stop)(void *self);
} ds_buf_vtbl_t;

typedef struct ds_buf_obj {
    const ds_buf_vtbl_t *lpVtbl;
} ds_buf_obj_t;

typedef struct ds_drv_vtbl {
    u32 (__stdcall *QueryInterface)(void *self, const u8 *riid, void **ppv);
    u32 (__stdcall *AddRef)(void *self);
    u32 (__stdcall *Release)(void *self);
    u32 (__stdcall *GetDriverDesc)(void *self, ds_driver_desc_t *pDesc);
    u32 (__stdcall *Open)(void *self);
    u32 (__stdcall *Close)(void *self);
    u32 (__stdcall *GetCaps)(void *self, ds_driver_caps_t *pCaps);
    u32 (__stdcall *CreateSoundBuffer)(void *self, wave_format_ex_t *pwfx, u32 dwFlags,
                                       u32 dwCardAddress, u32 *pdwcbBufferSize,
                                       u8 **ppbBuffer, void **ppvObj);
    u32 (__stdcall *DuplicateSoundBuffer)(void *self, void *pBuf, void **ppvObj);
} ds_drv_vtbl_t;

typedef struct ds_drv_obj {
    const ds_drv_vtbl_t *lpVtbl;
} ds_drv_obj_t;

static ds_buf_obj_t g_ds_primary_buf;
static ds_drv_obj_t g_ds_driver;

/* --- IDsDriverBuffer methods (COM __stdcall) --- */
static u32 __stdcall ds_buf_QueryInterface(void *self, const u8 *riid, void **ppv) {
    if (!ppv) return DSERR_INVALIDPARAM;
    *ppv = 0;
    if (guid_eq(riid, k_iid_unknown) || guid_eq(riid, k_iid_ds_buffer)) {
        g_snd.ds_buf_refs++;
        *ppv = self;
        return DS_OK;
    }
    return DSERR_NOINTERFACE;
}

static u32 __stdcall ds_buf_AddRef(void *self) {
    (void)self;
    return ++g_snd.ds_buf_refs;
}

static u32 __stdcall ds_buf_Stop(void *self);

static u32 __stdcall ds_buf_Release(void *self) {
    if (g_snd.ds_buf_refs > 0u) g_snd.ds_buf_refs--;
    if (g_snd.ds_buf_refs == 0u) {
        ds_buf_Stop(self);
    }
    return g_snd.ds_buf_refs;
}

static u32 __stdcall ds_buf_Lock(void *self, void **ppv1, u32 *pdw1,
                                 void **ppv2, u32 *pdw2,
                                 u32 dwWritePos, u32 dwWriteLen, u32 dwFlags) {
    u32 sz = g_snd.ds_buf_size;
    (void)self; (void)dwFlags;
    if (!g_snd.ds_buf || sz == 0u || !ppv1 || !pdw1) return DSERR_INVALIDPARAM;
    if (dwWritePos >= sz) dwWritePos %= sz;
    if (dwWriteLen > sz) dwWriteLen = sz;
    *ppv1 = (void *)(g_snd.ds_buf + dwWritePos);
    if (dwWritePos + dwWriteLen <= sz) {
        *pdw1 = dwWriteLen;
        if (ppv2) *ppv2 = 0;
        if (pdw2) *pdw2 = 0u;
    } else {
        u32 first = sz - dwWritePos;
        *pdw1 = first;
        if (ppv2) *ppv2 = (void *)g_snd.ds_buf;
        if (pdw2) *pdw2 = dwWriteLen - first;
    }
    return DS_OK;
}

static u32 __stdcall ds_buf_Unlock(void *self, void *pv1, u32 dw1, void *pv2, u32 dw2) {
    (void)self; (void)pv1; (void)dw1; (void)pv2; (void)dw2;
    return DS_OK;
}

static u32 __stdcall ds_buf_SetFormat(void *self, wave_format_ex_t *pwfx) {
    (void)self;
    return ds_apply_format(pwfx);
}

static u32 __stdcall ds_buf_SetFrequency(void *self, u32 dwFrequency) {
    u32 fl;
    (void)self;
    if (dwFrequency < 4000UL || dwFrequency > 48000UL) return DSERR_INVALIDPARAM;
    fl = irq_save_disable();
    g_snd.ds_rate    = dwFrequency;
    g_snd.ds_step_16 = (dwFrequency << 16) / OUT_RATE;
    irq_restore(fl);
    return DS_OK;
}

static u32 __stdcall ds_buf_SetVolumePan(void *self, ds_volume_pan_t *pVolPan) {
    u32 vl, vr;
    (void)self;
    if (!pVolPan) return DSERR_INVALIDPARAM;
    vl = pVolPan->dwTotalLeftAmpFactor;
    vr = pVolPan->dwTotalRightAmpFactor;
    if (vl > 0xFFFFu) vl = 0xFFFFu;
    if (vr > 0xFFFFu) vr = 0xFFFFu;
    g_snd.ds_vol_l = (u16)vl;
    g_snd.ds_vol_r = (u16)vr;
    return DS_OK;
}

static u32 __stdcall ds_buf_SetPosition(void *self, u32 dwNewPos) {
    u32 fl;
    (void)self;
    if (!g_snd.ds_buf_size) return DSERR_INVALIDPARAM;
    if (dwNewPos >= g_snd.ds_buf_size) dwNewPos %= g_snd.ds_buf_size;
    if (g_snd.ds_frame_bytes > 1u) dwNewPos -= (dwNewPos % (u32)g_snd.ds_frame_bytes);
    fl = irq_save_disable();
    g_snd.ds_read_pos = dwNewPos;
    g_snd.ds_read_total = dwNewPos;
    g_snd.ds_played_total = dwNewPos;
    g_snd.ds_last_reported_play = dwNewPos;
    g_snd.ds_frac_pos = 0u;
    irq_restore(fl);
    return DS_OK;
}

static u32 __stdcall ds_buf_GetPosition(void *self, u32 *pPlay, u32 *pWrite) {
    u32 fl, sz, play_pos, write_pos;
    (void)self;
    sz = g_snd.ds_buf_size;
    if (!sz) {
        if (pPlay) *pPlay = 0u;
        if (pWrite) *pWrite = 0u;
        return DS_OK;
    }
    if (g_snd.ds_playing) {
        viosnd_pump();
        if (g_snd.ds_timer_handle == 0u) {
            viosnd_arm_ring0_timer(DS_TIMER_MS);
            if (g_snd.ds_timer_handle != 0u) g_snd.ds_timer_rearms++;
        }
    }
    fl = irq_save_disable();
    g_snd.ds_getpos_calls++;
    if (!g_snd.ds_playing) {
        play_pos  = g_snd.ds_read_pos % sz;
        write_pos = play_pos;
    } else {
        u32 played = g_snd.ds_played_total;
        u32 read_t = g_snd.ds_read_total;
        u32 inflight_b = read_t - played;
        u32 now_ms = vmm_GetLastUpdatedSystemTime();
        u32 dt_ms  = now_ms - g_snd.ds_last_reclaim_ms;
        u32 est    = played;
        u32 fb     = (u32)(g_snd.ds_frame_bytes ? g_snd.ds_frame_bytes : 4u);
        u32 lead;
        if (dt_ms > 0u) {
            u32 cdt = (dt_ms > 32u) ? 32u : dt_ms;
            u32 extra = (cdt * g_snd.ds_rate * fb) / 1000u;
            if (fb > 1u) extra -= (extra % fb);
            if (extra > inflight_b) extra = inflight_b;
            est = played + extra;
        }
        if ((s32)(est - g_snd.ds_last_reported_play) < 0) {
            est = g_snd.ds_last_reported_play;
        }
        g_snd.ds_last_reported_play = est;
        play_pos = est % sz;
        /* Keep write cursor 2 periods (11.6ms @ 44.1kHz) ahead of ds_read_pos so a
         * 512-sample PipeWire reclaim burst can never race past DSOUND.VXD's remix point. */
        lead = ds_one_period_bytes() * 2u;
        write_pos = (g_snd.ds_read_pos + lead) % sz;
        if (fb > 1u) {
            play_pos  -= (play_pos % fb);
            write_pos -= (write_pos % fb);
        }
    }
    irq_restore(fl);
    if (pPlay)  *pPlay  = play_pos;
    if (pWrite) *pWrite = write_pos;
    return DS_OK;
}

static u32 __stdcall ds_buf_Play(void *self, u32 dwRes1, u32 dwRes2, u32 dwFlags) {
    u32 fl;
    (void)self; (void)dwRes1; (void)dwRes2; (void)dwFlags;
    if (!g_snd.initialized || !g_snd.ds_buf) return DSERR_NODRIVER;
    fl = irq_save_disable();
    if (!g_snd.ds_playing) {
        g_snd.ds_playing = 1u;
        g_snd.ds_played_total = g_snd.ds_read_pos;
        g_snd.ds_read_total   = g_snd.ds_read_pos;
        g_snd.ds_last_reported_play = g_snd.ds_read_pos;
        g_snd.ds_last_reclaim_ms = vmm_GetLastUpdatedSystemTime();
        g_snd.ds_frac_pos = 0u;
        g_snd.ds_periods = 0u;
        g_snd.ds_underruns = 0u;
        g_snd.ds_timer_ticks = 0u;
        g_snd.ds_timer_rearms = 0u;
        g_snd.ds_getpos_calls = 0u;
    }
    irq_restore(fl);
    viosnd_pump();
    viosnd_arm_ring0_timer(DS_TIMER_MS);
    dbg_str("[viosnd9] DS Primary PLAY rate="); dbg_dec(g_snd.ds_rate);
    dbg_str(" ch="); dbg_dec(g_snd.ds_channels);
    dbg_str(" bits="); dbg_dec(g_snd.ds_bits);
    dbg_str(" sz="); dbg_dec(g_snd.ds_buf_size); dbg_str("\r\n");
    return DS_OK;
}

static u32 __stdcall ds_buf_Stop(void *self) {
    u32 fl, s;
    u8 was_playing;
    u32 per, ur, ticks, rearms, gpos;
    (void)self;
    fl = irq_save_disable();
    was_playing = g_snd.ds_playing;
    per    = g_snd.ds_periods;
    ur     = g_snd.ds_underruns;
    ticks  = g_snd.ds_timer_ticks;
    rearms = g_snd.ds_timer_rearms;
    gpos   = g_snd.ds_getpos_calls;
    g_snd.ds_playing = 0u;
    for (s = 0; s < NUM_TX_SLOTS; s++) g_snd.slot_ds_bytes[s] = 0u;
    g_snd.ds_played_total = g_snd.ds_read_total;
    g_snd.ds_last_reported_play = g_snd.ds_read_total;
    irq_restore(fl);
    viosnd_cancel_ring0_timer();
    if (was_playing) {
        dbg_str("[viosnd9] DS Primary STOP periods="); dbg_dec(per);
        dbg_str(" underruns="); dbg_dec(ur);
        dbg_str(" ticks="); dbg_dec(ticks);
        dbg_str(" rearms="); dbg_dec(rearms);
        dbg_str(" getpos="); dbg_dec(gpos); dbg_str("\r\n");
    }
    return DS_OK;
}

static const ds_buf_vtbl_t g_ds_buf_vtbl = {
    ds_buf_QueryInterface,
    ds_buf_AddRef,
    ds_buf_Release,
    ds_buf_Lock,
    ds_buf_Unlock,
    ds_buf_SetFormat,
    ds_buf_SetFrequency,
    ds_buf_SetVolumePan,
    ds_buf_SetPosition,
    ds_buf_GetPosition,
    ds_buf_Play,
    ds_buf_Stop
};

/* --- IDsDriver methods (COM __stdcall) --- */
static u32 __stdcall ds_drv_QueryInterface(void *self, const u8 *riid, void **ppv) {
    if (!ppv) return DSERR_INVALIDPARAM;
    *ppv = 0;
    if (guid_eq(riid, k_iid_unknown) || guid_eq(riid, k_iid_ds_driver)) {
        g_snd.ds_drv_refs++;
        *ppv = self;
        return DS_OK;
    }
    return DSERR_NOINTERFACE;
}

static u32 __stdcall ds_drv_AddRef(void *self) {
    (void)self;
    return ++g_snd.ds_drv_refs;
}

static u32 __stdcall ds_drv_Release(void *self) {
    (void)self;
    if (g_snd.ds_drv_refs > 0u) g_snd.ds_drv_refs--;
    return g_snd.ds_drv_refs;
}

static u32 __stdcall ds_drv_GetDriverDesc(void *self, ds_driver_desc_t *pDesc) {
    (void)self;
    if (!pDesc) return DSERR_INVALIDPARAM;
    k_memset(pDesc, 0, sizeof(*pDesc));
    pDesc->dwFlags     = DSDDESC_USESYSTEMMEMORY | DSDDESC_DONTNEEDPRIMARYLOCK | DSDDESC_DONTNEEDSECONDARYLOCK;
    str_copy_z(pDesc->szDesc, "VirtIO-Sound 1.0 Audio", sizeof(pDesc->szDesc));
    str_copy_z(pDesc->szDrvname, "viosnd9.drv", sizeof(pDesc->szDrvname));
    pDesc->dnDevNode   = 0u;
    pDesc->wVxdId      = VIOSND9_DEV_ID;
    pDesc->wReserved   = 0u;
    pDesc->ulDeviceNum = 0u;
    pDesc->dwHeapType  = DSDHEAP_NOHEAP;
    return DS_OK;
}

static u32 __stdcall ds_drv_Open(void *self) {
    (void)self;
    if (!g_snd.initialized) return DSERR_NODRIVER;
    ensure_pci_enabled();
    g_snd.ds_open = 1u;
    dbg_str("[viosnd9] DS Driver Open()\r\n");
    return DS_OK;
}

static u32 __stdcall ds_drv_Close(void *self) {
    (void)self;
    ds_buf_Stop(&g_ds_primary_buf);
    g_snd.ds_open = 0u;
    return DS_OK;
}

static u32 __stdcall ds_drv_GetCaps(void *self, ds_driver_caps_t *pCaps) {
    (void)self;
    if (!pCaps) return DSERR_INVALIDPARAM;
    k_memset(pCaps, 0, sizeof(*pCaps));
    pCaps->dwFlags = DSCAPS_PRIMARYMONO | DSCAPS_PRIMARYSTEREO |
                     DSCAPS_PRIMARY8BIT | DSCAPS_PRIMARY16BIT |
                     DSCAPS_CONTINUOUSRATE | DSCAPS_CERTIFIED;
    pCaps->dwMinSecondarySampleRate = 8000UL;
    pCaps->dwMaxSecondarySampleRate = 48000UL;
    pCaps->dwPrimaryBuffers         = 1UL;
    return DS_OK;
}

static u32 __stdcall ds_drv_CreateSoundBuffer(void *self, wave_format_ex_t *pwfx,
                                              u32 dwFlags, u32 dwCardAddress,
                                              u32 *pdwcbBufferSize, u8 **ppbBuffer,
                                              void **ppvObj) {
    u32 rc, req_sz;
    (void)self; (void)dwCardAddress;
    if (!pwfx || !pdwcbBufferSize || !ppbBuffer || !ppvObj) return DSERR_INVALIDPARAM;
    *ppvObj = 0;
    *ppbBuffer = 0;
    if (!(dwFlags & DSBCAPS_PRIMARYBUFFER)) {
        return DSERR_UNSUPPORTED;
    }
    if (!g_snd.initialized) return DSERR_NODRIVER;

    /* Lazily allocate 32 KB PR_SHARED fixed/locked buffer once (Ring-0 + Ring-3 accessible!) */
    if (!g_snd.ds_buf) {
        u32 lin = vmm_PageReserve(PR_SHARED, DS_PRIMARY_PAGES, PR_FIXED);
        if (!lin || lin == 0xFFFFFFFFUL) return DSERR_OUTOFMEMORY;
        if (!vmm_PageCommit(lin >> 12, DS_PRIMARY_PAGES, PD_FIXEDZERO, 0u,
                            PC_FIXED | PC_LOCKED | PC_WRITEABLE | PC_USER)) {
            return DSERR_OUTOFMEMORY;
        }
        g_snd.ds_buf_alloc_lin = lin;
        g_snd.ds_buf = (u8 *)lin;
    }

    rc = ds_apply_format(pwfx);
    if (rc != DS_OK) return rc;

    req_sz = *pdwcbBufferSize;
    if (req_sz < 8192u || req_sz > DS_PRIMARY_BYTES) req_sz = DS_PRIMARY_BYTES;
    if (g_snd.ds_frame_bytes > 1u) req_sz -= (req_sz % (u32)g_snd.ds_frame_bytes);
    g_snd.ds_buf_size = req_sz;
    k_memset(g_snd.ds_buf, (g_snd.ds_bits == 8u) ? 0x80u : 0x00u, req_sz);

    ds_buf_Stop(&g_ds_primary_buf);
    g_snd.ds_read_pos = 0u;
    g_snd.ds_read_total = 0u;
    g_snd.ds_played_total = 0u;
    g_snd.ds_last_reported_play = 0u;
    g_snd.ds_vol_l = 0xFFFFu;
    g_snd.ds_vol_r = 0xFFFFu;

    g_ds_primary_buf.lpVtbl = &g_ds_buf_vtbl;
    g_snd.ds_buf_refs = 1u;
    *pdwcbBufferSize = req_sz;
    *ppbBuffer       = g_snd.ds_buf;
    *ppvObj          = &g_ds_primary_buf;
    dbg_str("[viosnd9] DS CreateSoundBuffer(PRIMARY) buf="); dbg_hex((u32)g_snd.ds_buf);
    dbg_str(" sz="); dbg_dec(req_sz);
    dbg_str(" rate="); dbg_dec(g_snd.ds_rate); dbg_str("\r\n");
    return DS_OK;
}

static u32 __stdcall ds_drv_DuplicateSoundBuffer(void *self, void *pBuf, void **ppvObj) {
    (void)self; (void)pBuf;
    if (ppvObj) *ppvObj = 0;
    return DSERR_UNSUPPORTED;
}

static const ds_drv_vtbl_t g_ds_drv_vtbl = {
    ds_drv_QueryInterface,
    ds_drv_AddRef,
    ds_drv_Release,
    ds_drv_GetDriverDesc,
    ds_drv_Open,
    ds_drv_Close,
    ds_drv_GetCaps,
    ds_drv_CreateSoundBuffer,
    ds_drv_DuplicateSoundBuffer
};

static void viosnd_try_register_dsound(void) {
    u32 ddb, svc_cnt, hr;
    u32 *svc_tbl;
    if (!g_snd.initialized || g_snd.ds_registered) return;
    if (g_snd.ds_reg_attempts >= 4u) return;
    if (vmm_GetVmmReenterCount() != 0u) return;
    g_snd.ds_reg_attempts++;

    ddb = vmm_GetDDB(DSOUND_VXD_ID, "DSOUND  ");
    if (!ddb) {
        if (vmm_GetDDB(VXDLDR_VXD_ID, "VXDLDR  ")) {
            (void)vxdldr_LoadDevice("DSOUND.VXD");
            ddb = vmm_GetDDB(DSOUND_VXD_ID, "DSOUND  ");
        }
    }
    if (!ddb) {
        dbg_str("[viosnd9] DSOUND.VXD not loaded yet (attempt ");
        dbg_dec(g_snd.ds_reg_attempts); dbg_str(")\r\n");
        return;
    }
    svc_tbl = *(u32 **)(ddb + 0x30u);
    svc_cnt = *(u32 *)(ddb + 0x34u);
    if (!svc_tbl || svc_cnt < 3u || !svc_tbl[1]) {
        dbg_str("[viosnd9] DSOUND.VXD invalid service table\r\n");
        return;
    }

    g_ds_driver.lpVtbl = &g_ds_drv_vtbl;
    g_ds_primary_buf.lpVtbl = &g_ds_buf_vtbl;
    g_snd.ds_drv_refs = 1u;
    g_snd.ds_vol_l = 0xFFFFu;
    g_snd.ds_vol_r = 0xFFFFu;

    hr = ((dsound_reg_fn_t)svc_tbl[1])(&g_ds_driver);
    if (hr == DS_OK) {
        g_snd.ds_registered = 1u;
        g_snd.ds_dereg_fn   = (dsound_reg_fn_t)svc_tbl[2];
        dbg_str("[viosnd9] Native DirectSound VxD HAL REGISTERED with DSOUND.VXD!\r\n");
    } else {
        dbg_str("[viosnd9] DSOUND_RegisterDeviceDriver failed hr=");
        dbg_hex(hr); dbg_str("\r\n");
    }
}

static void viosnd_deregister_dsound(void) {
    ds_buf_Stop(&g_ds_primary_buf);
    if (g_snd.ds_registered && g_snd.ds_dereg_fn) {
        g_snd.ds_dereg_fn(&g_ds_driver);
    }
    g_snd.ds_registered = 0u;
    g_snd.ds_dereg_fn   = 0;
}

static int init_virtio_snd(void) {
    volatile virtio_pci_common_cfg_t *cc;
    u32 feat_hi, streams, i, rc;
    virtio_snd_pcm_set_params_t sp;
    virtio_snd_pcm_hdr_t ph;

    k_memset(&g_snd, 0, sizeof(g_snd));
    dbg_str("[viosnd9] === Win98SE VirtIO-Sound 1.0 VxD Init ===\r\n");

    if (!find_virtio_snd_pci()) {
        dbg_str("[viosnd9] No virtio-sound-pci (1AF4:1059) found\r\n");
        return 0;
    }
    if (!parse_virtio_caps()) {
        dbg_str("[viosnd9] Failed to parse VirtIO 1.0 PCI caps\r\n");
        return 0;
    }

    cc = g_snd.common_cfg;
    cc->device_status = 0;
    cpu_mb();
    cc->device_status = VIRTIO_STATUS_ACKNOWLEDGE;
    cpu_mb();
    cc->device_status = VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER;
    cpu_mb();

    cc->device_feature_select = 1;
    cpu_mb();
    feat_hi = cc->device_feature;
    cc->driver_feature_select = 0;
    cc->driver_feature = 0;
    cc->driver_feature_select = 1;
    cc->driver_feature = feat_hi & VIRTIO_F_VERSION_1_HI;
    cpu_mb();

    cc->device_status = VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_FEATURES_OK;
    cpu_mb();
    if (!(cc->device_status & VIRTIO_STATUS_FEATURES_OK)) {
        dbg_str("[viosnd9] FEATURES_OK rejected\r\n");
        return 0;
    }

    /* Setup all 4 virtqueues (controlq=0, eventq=1, txq=2, rxq=3) */
    if (!setup_vq(&g_snd.ctrlq, VIRTIO_SND_VQ_CONTROL, 16u)) { dbg_str("[viosnd9] VQ0 failed\r\n"); return 0; }
    setup_vq(&g_snd.evtq, VIRTIO_SND_VQ_EVENT, 8u);
    if (!setup_vq(&g_snd.txq,   VIRTIO_SND_VQ_TX,      64u) || g_snd.txq.size < NUM_TX_SLOTS * 3u) {
        dbg_str("[viosnd9] VQ2 failed or too small\r\n");
        return 0;
    }
    setup_vq(&g_snd.rxq,  VIRTIO_SND_VQ_RX,   32u);

    /* Allocate DMA pages: control page + tx meta page + 2 fixed pages for 8 * 1 KB TX slots */
    g_snd.ctrl_page = (u8 *)alloc_fixed_page(&g_snd.ctrl_phys);
    g_snd.meta      = (tx_slot_meta_t *)alloc_fixed_page(&g_snd.meta_phys);
    if (!g_snd.ctrl_page || !g_snd.meta) { dbg_str("[viosnd9] DMA page alloc failed\r\n"); return 0; }

    for (i = 0; i < 2u; i++) {
        g_snd.tx_page_lin[i] = alloc_fixed_page(&g_snd.tx_page_phys[i]);
        if (!g_snd.tx_page_lin[i]) { dbg_str("[viosnd9] TX DMA alloc failed\r\n"); return 0; }
    }
    for (i = 0; i < NUM_TX_SLOTS; i++) {
        u32 pg = i >> 2;
        u32 off = (i & 3u) * PERIOD_BYTES;
        g_snd.tx_buf[i]  = (s16 *)(g_snd.tx_page_lin[pg] + off);
        g_snd.tx_phys[i] = g_snd.tx_page_phys[pg] + off;
    }

    /* Allocate 4 * 64 KB software mixer client input rings outside static OBJ2 */
    for (i = 0; i < VIOSND9_MAX_CLIENTS; i++) {
        g_snd.clients[i].ring = (u8 *)vmm_PageAllocate(CLIENT_RING_PAGES, PG_SYS, 0, 0, 0, 0, 0,
                                                       PAGEZEROINIT | PAGEFIXED);
        if (!g_snd.clients[i].ring) { dbg_str("[viosnd9] Ring alloc failed\r\n"); return 0; }
        g_snd.clients[i].vol_l = 0xFFFFu;
        g_snd.clients[i].vol_r = 0xFFFFu;
    }

    cc->device_status = VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER |
                        VIRTIO_STATUS_FEATURES_OK | VIRTIO_STATUS_DRIVER_OK;
    cpu_mb();

    streams = g_snd.snd_cfg->streams;
    dbg_str("[viosnd9] DRIVER_OK! streams="); dbg_dec(streams);
    dbg_str(" txq_sz="); dbg_dec(g_snd.txq.size); dbg_str("\r\n");

    if (streams < 1u) {
        dbg_str("[viosnd9] No PCM streams exposed\r\n");
        return 0;
    }

    /* Configure Stream 0 (TX Playback): 44100 Hz, 16-bit Signed Stereo, 4096 B period */
    k_memset(&sp, 0, sizeof(sp));
    sp.hdr.hdr.code  = VIRTIO_SND_R_PCM_SET_PARAMS;
    sp.hdr.stream_id = 0u;
    sp.buffer_bytes  = NUM_TX_SLOTS * PERIOD_BYTES;
    sp.period_bytes  = PERIOD_BYTES;
    sp.features      = 0u;
    sp.channels      = OUT_CHANNELS;
    sp.format        = VIRTIO_SND_PCM_FMT_S16;
    sp.rate          = VIRTIO_SND_PCM_RATE_44100;
    rc = ctrl_exec(&sp, sizeof(sp), 0, sizeof(virtio_snd_hdr_t));
    if (rc != VIRTIO_SND_S_OK) {
        dbg_str("[viosnd9] SET_PARAMS failed rc="); dbg_hex(rc); dbg_str("\r\n");
        return 0;
    }

    ph.hdr.code  = VIRTIO_SND_R_PCM_PREPARE;
    ph.stream_id = 0u;
    rc = ctrl_exec(&ph, sizeof(ph), 0, sizeof(virtio_snd_hdr_t));
    if (rc != VIRTIO_SND_S_OK) {
        dbg_str("[viosnd9] PREPARE failed rc="); dbg_hex(rc); dbg_str("\r\n");
        return 0;
    }

    ph.hdr.code  = VIRTIO_SND_R_PCM_START;
    ph.stream_id = 0u;
    rc = ctrl_exec(&ph, sizeof(ph), 0, sizeof(virtio_snd_hdr_t));
    if (rc != VIRTIO_SND_S_OK) {
        dbg_str("[viosnd9] START failed rc="); dbg_hex(rc); dbg_str("\r\n");
        return 0;
    }

    g_snd.wave_vol_l      = 0xFFFFu;
    g_snd.wave_vol_r      = 0xFFFFu;
    g_snd.wave_mute       = 0u;
    g_snd.fb_master_vol_l = 0xFFFFu;
    g_snd.fb_master_vol_r = 0xFFFFu;
    g_snd.fb_master_mute  = 0u;
    g_snd.fb_apps_vol_l   = 0xFFFFu;
    g_snd.fb_apps_vol_r   = 0xFFFFu;
    g_snd.fb_apps_mute    = 0u;
    probe_ivshm_audio();

    g_snd.stream_started = 1;
    g_snd.initialized    = 1;
    dbg_str("[viosnd9] Stream 0 ACTIVE: 44100 Hz 16-bit Stereo (1024 B / 5.8ms periods)\r\n");

    /* Probe VirtIO-Sound 1.2 RX Input stream (WaveIn / Microphone capture, started on demand) */
    if (streams >= 2u && g_snd.rxq.size >= NUM_RX_SLOTS * 3u) {
        virtio_snd_query_info_t qi;
        u32 qcnt = (streams > 8u) ? 8u : streams;
        u32 resp_sz = sizeof(virtio_snd_hdr_t) + qcnt * sizeof(virtio_snd_pcm_info_t);
        u32 found_rx = 0u, rx_id = 1u;
        u8  rx_hw_ch = 2u;
        u32 rx_hw_rate = OUT_RATE;
        u8  rx_hw_code = VIRTIO_SND_PCM_RATE_44100;

        k_memset(&qi, 0, sizeof(qi));
        qi.hdr.code = VIRTIO_SND_R_PCM_INFO;
        qi.start_id = 0u;
        qi.count    = qcnt;
        qi.size     = sizeof(virtio_snd_pcm_info_t);
        rc = ctrl_exec(&qi, sizeof(qi), 0, resp_sz);
        if (rc == VIRTIO_SND_S_OK) {
            const virtio_snd_pcm_info_t *infos =
                (const virtio_snd_pcm_info_t *)(g_snd.ctrl_page + 512u + sizeof(virtio_snd_hdr_t));
            for (i = 0; i < qcnt; i++) {
                if (infos[i].direction == VIRTIO_SND_D_INPUT) {
                    rx_id = i;
                    found_rx = 1u;
                    rx_hw_ch = (infos[i].channels_max < 2u) ? 1u : 2u;
                    if (!(infos[i].rates_lo & (1UL << VIRTIO_SND_PCM_RATE_44100)) &&
                         (infos[i].rates_lo & (1UL << VIRTIO_SND_PCM_RATE_48000))) {
                        rx_hw_rate = 48000u;
                        rx_hw_code = VIRTIO_SND_PCM_RATE_48000;
                    }
                    break;
                }
            }
        } else {
            /* Fallback: QEMU virtio-sound-pci exposes Stream 1 as VIRTIO_SND_D_INPUT */
            found_rx = 1u;
            rx_id    = 1u;
        }

        if (found_rx) {
            g_snd.rx_page_lin = alloc_fixed_page(&g_snd.rx_page_phys);
            g_snd.rx_ring = (u8 *)vmm_PageAllocate(RX_RING_PAGES, PG_SYS, 0, 0, 0, 0, 0,
                                                   PAGEZEROINIT | PAGEFIXED);
            if (g_snd.rx_page_lin && g_snd.rx_ring) {
                for (i = 0; i < NUM_RX_SLOTS; i++) {
                    u32 off = i * RX_PERIOD_BYTES;
                    g_snd.rx_buf[i]  = (s16 *)(g_snd.rx_page_lin + off);
                    g_snd.rx_phys[i] = g_snd.rx_page_phys + off;
                }
                g_snd.rx_stream_id    = rx_id;
                g_snd.rx_hw_channels  = rx_hw_ch;
                g_snd.rx_hw_rate      = rx_hw_rate;
                g_snd.rx_hw_rate_code = rx_hw_code;
                g_snd.rx_avail        = 1u;
                dbg_str("[viosnd9] RX Input READY: stream="); dbg_dec(rx_id);
                dbg_str(" hw="); dbg_dec(rx_hw_rate); dbg_str("Hz/");
                dbg_dec(rx_hw_ch); dbg_str("ch (on-demand WaveIn)\r\n");
            }
        }
    }
    return 1;
}

static void shutdown_virtio_snd(void) {
    u32 fl, c;
    if (!g_snd.initialized) return;
    viosnd_deregister_dsound();
    if (g_snd.rx_open) rx_close_stream();
    /* Disable all WaveOut clients atomically BEFORE unlocking their PAGEMAPGLOBAL pages */
    fl = irq_save_disable();
    for (c = 0; c < VIOSND9_MAX_CLIENTS; c++) {
        g_snd.clients[c].in_use = 0u;
        g_snd.clients[c].r_pos = g_snd.clients[c].w_pos = 0u;
    }
    irq_restore(fl);
    viosnd_unlock_client(0xFFu);
    if (g_snd.stream_started) {
        virtio_snd_pcm_hdr_t ph;
        ensure_pci_enabled();
        ph.hdr.code  = VIRTIO_SND_R_PCM_STOP;
        ph.stream_id = 0u;
        ctrl_exec(&ph, sizeof(ph), 0, sizeof(virtio_snd_hdr_t));
        ph.hdr.code  = VIRTIO_SND_R_PCM_RELEASE;
        ctrl_exec(&ph, sizeof(ph), 0, sizeof(virtio_snd_hdr_t));
        g_snd.stream_started = 0;
    }
    dbg_str("[viosnd9] Shutdown: sent="); dbg_dec(g_snd.periods_sent);
    dbg_str(" done="); dbg_dec(g_snd.periods_done);
    dbg_str(" err="); dbg_dec(g_snd.err_count); dbg_str("\r\n");
    if (g_snd.common_cfg) {
        g_snd.common_cfg->device_status = 0;
        cpu_mb();
    }
    g_snd.initialized = 0;
}

/* ============================================================================
 * VxD Control Proc & Protected-Mode API Dispatch
 * ============================================================================ */
u32 __cdecl viosnd_control(u32 msg, u32 vm, u32 esi_arg, u32 edx_arg) {
    (void)vm; (void)esi_arg; (void)edx_arg;
    switch (msg) {
    case SYS_DYNAMIC_DEVICE_INIT:
    case DEVICE_INIT:
        if (!g_snd.initialized) init_virtio_snd();
        return 0;
    case INIT_COMPLETE:
        if (g_snd.initialized && !g_snd.ds_registered) {
            viosnd_try_register_dsound();
        }
        return 0;
    case SYS_DYNAMIC_DEVICE_EXIT:
    case SYSTEM_EXIT:
    case SYS_VM_TERMINATE:
        shutdown_virtio_snd();
        return 0;
    default:
        return 0;
    }
}

void __cdecl viosnd_pm_api(u32 vm, client_reg_struc_t *crs) {
    u16 fn = (u16)(crs->Client_EAX & 0xFFFFu);
    u16 bx = (u16)(crs->Client_EBX & 0xFFFFu);
    u16 cx = (u16)(crs->Client_ECX & 0xFFFFu);
    u16 dx = (u16)(crs->Client_EDX & 0xFFFFu);
    u16 si = (u16)(crs->Client_ESI & 0xFFFFu);
    (void)vm;

    switch (fn) {
    case VIOSND_API_GET_INFO:
        if (g_snd.initialized && !g_snd.ds_registered) {
            viosnd_try_register_dsound();
        }
        crs->Client_EAX = g_snd.initialized ? 1u : 0u;
        crs->Client_EBX = VIOSND9_MAX_CLIENTS;
        crs->Client_ECX = OUT_RATE;
        break;

    case VIOSND_API_OPEN: {
        u32 slot, c, fl;
        if (!g_snd.initialized) { crs->Client_EAX = 1u; break; }
        viosnd_flush_unlocks();
        ensure_pci_enabled();
        fl = irq_save_disable();
        slot = VIOSND9_MAX_CLIENTS;
        for (c = 0; c < VIOSND9_MAX_CLIENTS; c++) {
            if (!g_snd.clients[c].in_use) { slot = c; break; }
        }
        if (slot >= VIOSND9_MAX_CLIENTS) {
            irq_restore(fl);
            crs->Client_EAX = 2u;
            break;
        }
        {
            snd_client_t *cl = &g_snd.clients[slot];
            u32 rate = bx ? (u32)bx : OUT_RATE;
            u8 ch    = (cx == 1u) ? 1u : 2u;
            u8 bits  = (dx == 8u) ? 8u : 16u;
            cl->paused          = 0;
            cl->channels        = ch;
            cl->bits            = bits;
            cl->sample_rate     = (u16)rate;
            cl->frame_bytes     = (u16)(ch * (bits >> 3));
            cl->step_16         = (rate << 16) / OUT_RATE;
            cl->frac_pos        = 0;
            cl->r_pos           = 0;
            cl->w_pos           = 0;
            cl->bytes_submitted = 0;
            cl->bytes_played    = 0;
            cl->tail_ticks      = 0;
            cl->vol_l           = 0xFFFFu;
            cl->vol_r           = 0xFFFFu;
            cl->in_use          = 1;
            irq_restore(fl);
            crs->Client_EAX = 0u;
            crs->Client_EBX = slot;
            crs->Client_EDX = slot;
        }
        break;
    }

    case VIOSND_API_CLOSE:
        if (bx < VIOSND9_MAX_CLIENTS) {
            u32 s;
            u32 fl = irq_save_disable();
            g_snd.clients[bx].in_use = 0;
            for (s = 0; s < NUM_TX_SLOTS; s++) g_snd.slot_client_bytes[s][bx] = 0;
            g_snd.clients[bx].r_pos = g_snd.clients[bx].w_pos = 0;
            irq_restore(fl);
            viosnd_unlock_client((u8)bx);
        }
        crs->Client_EAX = 0u;
        break;

    case VIOSND_API_WRITE: {
        if (!g_snd.initialized || bx >= VIOSND9_MAX_CLIENTS || !g_snd.clients[bx].in_use) {
            crs->Client_EAX = 0u;
            break;
        }
        {
            snd_client_t *cl = &g_snd.clients[bx];
            u32 lin_src = ((u32)cx << 16) | (u32)dx;
            u32 want = (u32)si;
            u32 fl = irq_save_disable();
            u32 used = cl->w_pos - cl->r_pos;
            u32 w_start = cl->w_pos;
            u32 space = (used < CLIENT_RING_BYTES) ? (CLIENT_RING_BYTES - used) : 0u;
            if (cl->frame_bytes > 1u) space -= (space % cl->frame_bytes);
            if (want > space) want = space;
            irq_restore(fl);

            if (want > 0u && is_range_present(lin_src, want)) {
                const u8 *src = (const u8 *)lin_src;
                u32 woff = w_start & CLIENT_RING_MASK;
                u32 first = CLIENT_RING_BYTES - woff;
                if (first > want) first = want;
                k_memcpy(cl->ring + woff, src, first);
                if (want > first) {
                    k_memcpy(cl->ring, src + first, want - first);
                }
                fl = irq_save_disable();
                if (cl->in_use && cl->w_pos == w_start) {
                    cl->w_pos += want;
                    cl->bytes_submitted += want;
                    cl->tail_ticks = 0u;
                } else {
                    want = 0u;
                }
                irq_restore(fl);
            } else {
                want = 0u;
            }
            viosnd_pump();
            crs->Client_EAX = want;
        }
        break;
    }

    case VIOSND_API_WRITE_SYNC: {
        if (!g_snd.initialized || bx >= VIOSND9_MAX_CLIENTS || !g_snd.clients[bx].in_use) {
            crs->Client_EAX = 0u;
            break;
        }
        viosnd_flush_unlocks();
        {
            snd_client_t *cl = &g_snd.clients[bx];
            u32 lin_src = ((u32)cx << 16) | (u32)dx;
            u32 want = (u32)si;
            u32 fl = irq_save_disable();
            u32 used = cl->w_pos - cl->r_pos;
            u32 w_start = cl->w_pos;
            u32 space = (used < CLIENT_RING_BYTES) ? (CLIENT_RING_BYTES - used) : 0u;
            if (cl->frame_bytes > 1u) space -= (space % cl->frame_bytes);
            if (want > space) want = space;
            irq_restore(fl);

            if (want > 0u && lin_src >= 0x10000UL && (lin_src + want) > lin_src) {
                int locked = 0;
                u32 first_pg = lin_src >> 12;
                u32 npages = ((lin_src + want - 1u) >> 12) - first_pg + 1u;
                int can_copy = 0;
                if (vmm_GetVmmReenterCount() == 0u) {
                    if (vmm_LinPageLock(first_pg, npages, 0)) {
                        locked = 1;
                        can_copy = 1;
                    }
                } else if (is_range_present(lin_src, want)) {
                    can_copy = 1;
                }
                if (can_copy) {
                    const u8 *src = (const u8 *)lin_src;
                    u32 woff = w_start & CLIENT_RING_MASK;
                    u32 first = CLIENT_RING_BYTES - woff;
                    if (first > want) first = want;
                    k_memcpy(cl->ring + woff, src, first);
                    if (want > first) {
                        k_memcpy(cl->ring, src + first, want - first);
                    }
                    if (locked) vmm_LinPageUnLock(first_pg, npages, 0);
                    fl = irq_save_disable();
                    if (cl->in_use && cl->w_pos == w_start) {
                        cl->w_pos += want;
                        cl->bytes_submitted += want;
                        cl->tail_ticks = 0u;
                    } else {
                        want = 0u;
                    }
                    irq_restore(fl);
                } else {
                    want = 0u;
                }
            } else {
                want = 0u;
            }
            viosnd_pump();
            crs->Client_EAX = want;
        }
        break;
    }

    case VIOSND_API_LOCK_BUF: {
        u32 user_lin = ((u32)cx << 16) | (u32)dx;
        u32 npages = (u32)si;
        u32 global_lin = 0;
        viosnd_flush_unlocks();
        if (g_snd.initialized && (bx < VIOSND9_MAX_CLIENTS || bx == VIOSND9_IN_OWNER_SLOT) &&
            user_lin >= 0x10000UL && npages >= 1u && npages <= 4096u) {
            if (vmm_GetVmmReenterCount() != 0u) {
                if (user_lin >= 0x80000000UL) global_lin = user_lin;
            } else {
                u32 first_pg = user_lin >> 12;
                u32 off = user_lin & 0xFFFu;
                u32 lock_flags = PAGEMAPGLOBAL |
                                 ((bx == VIOSND9_IN_OWNER_SLOT) ? PAGEMARKDIRTY : 0UL);
                u32 gbase = vmm_LinPageLock(first_pg, npages, lock_flags);
                if (gbase) {
                    u32 i, placed = 0;
                    u32 fl = irq_save_disable();
                    for (i = 0; i < VIOSND_MAX_LOCKS; i++) {
                        if (!g_snd.locks[i].in_use) {
                            g_snd.locks[i].in_use = 1u;
                            g_snd.locks[i].pending_unlock = 0u;
                            g_snd.locks[i].owner_slot = (u8)bx;
                            g_snd.locks[i].global_lin = gbase + off;
                            g_snd.locks[i].npages = npages;
                            placed = 1u;
                            break;
                        }
                    }
                    irq_restore(fl);
                    if (placed) {
                        global_lin = gbase + off;
                        if (g_snd.lock_log_cnt < 4u) {
                            g_snd.lock_log_cnt++;
                            dbg_str("[viosnd9] PAGEMAPGLOBAL lock user="); dbg_hex(user_lin);
                            dbg_str(" -> global="); dbg_hex(global_lin);
                            dbg_str(" pages="); dbg_dec(npages); dbg_str("\r\n");
                        }
                    } else {
                        vmm_LinPageUnLock(gbase >> 12, npages, PAGEMAPGLOBAL);
                    }
                }
            }
        }
        crs->Client_EAX = global_lin & 0xFFFFu;
        crs->Client_EDX = (global_lin >> 16) & 0xFFFFu;
        break;
    }

    case VIOSND_API_DEFER_UNLOCK: {
        u32 glin = ((u32)cx << 16) | (u32)dx;
        u32 npages = (u32)si;
        u32 i;
        u32 fl = irq_save_disable();
        for (i = 0; i < VIOSND_MAX_LOCKS; i++) {
            if (g_snd.locks[i].in_use && !g_snd.locks[i].pending_unlock &&
                g_snd.locks[i].owner_slot == (u8)bx &&
                g_snd.locks[i].global_lin == glin &&
                g_snd.locks[i].npages == npages) {
                g_snd.locks[i].pending_unlock = 1u;
                break;
            }
        }
        irq_restore(fl);
        crs->Client_EAX = 0u;
        break;
    }

    case VIOSND_API_PUMP: {
        u32 played = 0;
        viosnd_pump();
        if (g_snd.ds_playing && g_snd.ds_timer_handle == 0u) {
            viosnd_arm_ring0_timer(DS_TIMER_MS);
            if (g_snd.ds_timer_handle != 0u) g_snd.ds_timer_rearms++;
        }
        if (bx < VIOSND9_MAX_CLIENTS) {
            played = g_snd.clients[bx].bytes_played;
        }
        crs->Client_EAX = played & 0xFFFFu;
        crs->Client_EDX = (played >> 16) & 0xFFFFu;
        break;
    }

    case VIOSND_API_RESET: {
        u32 played = 0;
        if (bx < VIOSND9_MAX_CLIENTS) {
            u32 s;
            u32 fl = irq_save_disable();
            snd_client_t *cl = &g_snd.clients[bx];
            for (s = 0; s < NUM_TX_SLOTS; s++) g_snd.slot_client_bytes[s][bx] = 0;
            cl->r_pos = cl->w_pos;
            cl->frac_pos = 0;
            cl->bytes_played = cl->bytes_submitted;
            cl->paused = 0;
            played = cl->bytes_played;
            irq_restore(fl);
            viosnd_unlock_client((u8)bx);
        }
        crs->Client_EAX = played & 0xFFFFu;
        crs->Client_EDX = (played >> 16) & 0xFFFFu;
        break;
    }

    case VIOSND_API_PAUSE:
        if (bx < VIOSND9_MAX_CLIENTS) {
            g_snd.clients[bx].paused = cx ? 1u : 0u;
            if (!cx) viosnd_pump();
        }
        crs->Client_EAX = 0u;
        break;

    case VIOSND_API_SET_VOLUME:
        if (bx < VIOSND9_MAX_CLIENTS) {
            g_snd.clients[bx].vol_l = cx;
            g_snd.clients[bx].vol_r = dx;
        }
        crs->Client_EAX = 0u;
        break;

    case VIOSND_API_GET_VOLUME:
        if (bx < VIOSND9_MAX_CLIENTS) {
            crs->Client_ECX = g_snd.clients[bx].vol_l;
            crs->Client_EDX = g_snd.clients[bx].vol_r;
        } else {
            crs->Client_ECX = 0xFFFFu;
            crs->Client_EDX = 0xFFFFu;
        }
        crs->Client_EAX = 0u;
        break;

    case VIOSND_API_GET_SINK_COUNT:
        if (ivshm_audio_ready()) {
            u32 cnt = g_snd.shm_audio->sink_count;
            u32 def = g_snd.shm_audio->default_sink;
            if (cnt < 1u) cnt = 1u;
            if (cnt > VIOSND_MAX_HOST_SINKS) cnt = VIOSND_MAX_HOST_SINKS;
            if (def >= cnt) def = 0u;
            crs->Client_EAX = cnt;
            crs->Client_EBX = def;
            crs->Client_ECX = 1u;
        } else {
            crs->Client_EAX = g_snd.initialized ? 1u : 0u;
            crs->Client_EBX = 0u;
            crs->Client_ECX = 0u;
        }
        break;

    case VIOSND_API_GET_SINK_NAME: {
        u32 sidx = (u32)(bx & 0xFFu);
        u32 is_long = (u32)((bx >> 8) & 1u);
        u32 lin_dst = ((u32)cx << 16) | (u32)dx;
        u32 max_len = (u32)si;
        static const char fb_short[] = "VirtIO-Sound 1.0 Audio";
        static const char fb_long[]  = "VirtIO-Sound 1.0 Audio Output";
        const char *src = is_long ? fb_long : fb_short;
        u32 i = 0;

        if (ivshm_audio_ready()) {
            u32 sc = g_snd.shm_audio->sink_count;
            if (sc > VIOSND_MAX_HOST_SINKS) sc = VIOSND_MAX_HOST_SINKS;
            if (sidx < sc) {
                const char *sn = is_long ? g_snd.shm_audio->sinks[sidx].long_name
                                         : g_snd.shm_audio->sinks[sidx].name;
                if (sn[0]) src = sn;
            }
        }
        if (lin_dst && max_len > 0u && is_range_present(lin_dst, max_len)) {
            char *dst = (char *)lin_dst;
            while (i + 1u < max_len && src[i]) {
                dst[i] = src[i];
                i++;
            }
            dst[i] = '\0';
        }
        crs->Client_EAX = i;
        break;
    }

    case VIOSND_API_MIX_GET: {
        u32 sidx = (u32)(bx & 0xFFu);
        u32 ctrl = (u32)((bx >> 8) & 0xFFu);
        u16 vl = 0xFFFFu, vr = 0xFFFFu;
        int shm_ok = ivshm_audio_ready();
        u32 sc = shm_ok ? g_snd.shm_audio->sink_count : 0u;
        if (sc > VIOSND_MAX_HOST_SINKS) sc = VIOSND_MAX_HOST_SINKS;

        if (ctrl == VIOSND_CTRL_MASTER_VOL) {
            if (shm_ok && sidx < sc) {
                vl = g_snd.shm_audio->sinks[sidx].vol_l;
                vr = g_snd.shm_audio->sinks[sidx].vol_r;
            } else {
                vl = g_snd.fb_master_vol_l;
                vr = g_snd.fb_master_vol_r;
            }
        } else if (ctrl == VIOSND_CTRL_MASTER_MUTE) {
            if (shm_ok && sidx < sc) {
                vl = (g_snd.shm_audio->sinks[sidx].flags & VIOSND_SINK_F_MUTED) ? 1u : 0u;
            } else {
                vl = g_snd.fb_master_mute ? 1u : 0u;
            }
            vr = vl;
        } else if (ctrl == VIOSND_CTRL_WAVE_VOL) {
            vl = g_snd.wave_vol_l;
            vr = g_snd.wave_vol_r;
        } else if (ctrl == VIOSND_CTRL_WAVE_MUTE) {
            vl = g_snd.wave_mute ? 1u : 0u;
            vr = vl;
        } else if (ctrl == VIOSND_CTRL_APPS_VOL) {
            if (shm_ok) {
                vl = g_snd.shm_audio->apps_vol_l;
                vr = g_snd.shm_audio->apps_vol_r;
            } else {
                vl = g_snd.fb_apps_vol_l;
                vr = g_snd.fb_apps_vol_r;
            }
        } else if (ctrl == VIOSND_CTRL_APPS_MUTE) {
            if (shm_ok) {
                vl = g_snd.shm_audio->apps_mute ? 1u : 0u;
            } else {
                vl = g_snd.fb_apps_mute ? 1u : 0u;
            }
            vr = vl;
        }
        crs->Client_ECX = vl;
        crs->Client_EDX = vr;
        crs->Client_EAX = 0u;
        break;
    }

    case VIOSND_API_MIX_SET: {
        u32 sidx = (u32)(bx & 0xFFu);
        u32 ctrl = (u32)((bx >> 8) & 0xFFu);
        int shm_ok = ivshm_audio_ready();
        u32 sc = shm_ok ? g_snd.shm_audio->sink_count : 0u;
        if (sc > VIOSND_MAX_HOST_SINKS) sc = VIOSND_MAX_HOST_SINKS;

        if (ctrl == VIOSND_CTRL_MASTER_VOL) {
            g_snd.fb_master_vol_l = cx;
            g_snd.fb_master_vol_r = dx;
            if (shm_ok && sidx < sc) {
                u16 muted = (g_snd.shm_audio->sinks[sidx].flags & VIOSND_SINK_F_MUTED) ? 1u : 0u;
                g_snd.shm_audio->sinks[sidx].vol_l = cx;
                g_snd.shm_audio->sinks[sidx].vol_r = dx;
                ivshm_push_cmd(VIOSND_CMD_SET_MASTER, sidx, cx, dx, muted);
            }
        } else if (ctrl == VIOSND_CTRL_MASTER_MUTE) {
            u16 m = cx ? 1u : 0u;
            g_snd.fb_master_mute = (u8)m;
            if (shm_ok && sidx < sc) {
                u16 vl = g_snd.shm_audio->sinks[sidx].vol_l;
                u16 vr = g_snd.shm_audio->sinks[sidx].vol_r;
                if (m) g_snd.shm_audio->sinks[sidx].flags |= VIOSND_SINK_F_MUTED;
                else   g_snd.shm_audio->sinks[sidx].flags &= (u16)~VIOSND_SINK_F_MUTED;
                ivshm_push_cmd(VIOSND_CMD_SET_MASTER, sidx, vl, vr, m);
            }
        } else if (ctrl == VIOSND_CTRL_WAVE_VOL) {
            g_snd.wave_vol_l = cx;
            g_snd.wave_vol_r = dx;
        } else if (ctrl == VIOSND_CTRL_WAVE_MUTE) {
            g_snd.wave_mute = cx ? 1u : 0u;
        } else if (ctrl == VIOSND_CTRL_APPS_VOL) {
            g_snd.fb_apps_vol_l = cx;
            g_snd.fb_apps_vol_r = dx;
            if (shm_ok) {
                u16 m = g_snd.shm_audio->apps_mute ? 1u : 0u;
                g_snd.shm_audio->apps_vol_l = cx;
                g_snd.shm_audio->apps_vol_r = dx;
                ivshm_push_cmd(VIOSND_CMD_SET_APPS, 0u, cx, dx, m);
            }
        } else if (ctrl == VIOSND_CTRL_APPS_MUTE) {
            u16 m = cx ? 1u : 0u;
            g_snd.fb_apps_mute = (u8)m;
            if (shm_ok) {
                u16 vl = g_snd.shm_audio->apps_vol_l;
                u16 vr = g_snd.shm_audio->apps_vol_r;
                g_snd.shm_audio->apps_mute = m;
                ivshm_push_cmd(VIOSND_CMD_SET_APPS, 0u, vl, vr, m);
            }
        }
        crs->Client_EAX = 0u;
        break;
    }

    case VIOSND_API_SET_DEFAULT_SINK:
        if (ivshm_audio_ready()) {
            u32 sc = g_snd.shm_audio->sink_count;
            if (sc > VIOSND_MAX_HOST_SINKS) sc = VIOSND_MAX_HOST_SINKS;
            if ((u32)bx < sc && g_snd.shm_audio->default_sink != (u32)bx) {
                g_snd.shm_audio->default_sink = (u32)bx;
                ivshm_push_cmd(VIOSND_CMD_SET_DEFAULT, (u32)bx, 0u, 0u, 0u);
            }
        }
        crs->Client_EAX = 0u;
        break;

    case VIOSND_API_POLL_HOST_SEQ: {
        u32 seq = ivshm_audio_ready() ? g_snd.shm_audio->host_seq : 0u;
        crs->Client_EAX = seq & 0xFFFFu;
        crs->Client_EDX = (seq >> 16) & 0xFFFFu;
        break;
    }

    case VIOSND_API_IN_CAPS:
        crs->Client_EAX = (g_snd.initialized && g_snd.rx_avail) ? 1u : 0u;
        crs->Client_EBX = g_snd.rx_avail ? g_snd.rx_hw_rate : 0u;
        crs->Client_ECX = g_snd.rx_avail ? g_snd.rx_hw_channels : 0u;
        break;

    case VIOSND_API_IN_OPEN:
        crs->Client_EAX = rx_open_stream((u32)bx, (u8)cx, (u8)dx);
        break;

    case VIOSND_API_IN_CLOSE:
        rx_close_stream();
        crs->Client_EAX = 0u;
        break;

    case VIOSND_API_IN_START:
        crs->Client_EAX = rx_start_stream();
        break;

    case VIOSND_API_IN_STOP:
        rx_stop_stream();
        crs->Client_EAX = 0u;
        break;

    case VIOSND_API_IN_READ: {
        u32 lin_dst = ((u32)cx << 16) | (u32)dx;
        crs->Client_EAX = rx_read_resampled(lin_dst, (u32)si);
        break;
    }

    case VIOSND_API_IN_GETPOS: {
        u32 rec = g_snd.rx_open ? g_snd.rx_bytes_recorded : 0u;
        crs->Client_EAX = rec & 0xFFFFu;
        crs->Client_EDX = (rec >> 16) & 0xFFFFu;
        break;
    }

    case VIOSND_API_IN_RESET:
        rx_reset_stream();
        crs->Client_EAX = 0u;
        break;

    default:
        crs->Client_EAX = 0xFFFFu;
        break;
    }
}
