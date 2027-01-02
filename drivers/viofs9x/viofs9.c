/*
 * viofs9.c - Native Windows 98 SE VirtIO-9P (9P2000.L) IFSMgr Network FSD VxD
 *
 * Exposes host Linux directories directly as native Windows 98 drive letter L:\
 * (via \\VIOFS\LINUX) over pure VirtIO 1.0 Modern PCI (virtio-9p-pci, VQ 0),
 * with:
 *   - Multi-page SG DMA (32 KB 9P2000.L msize, zero contiguous allocation risk)
 *   - Full Win32 LFN + MS-DOS 8.3 directory searches, read/write/create/delete/
 *     rename/mkdir/rmdir/truncate/timestamps/statfs
 *   - Lossless Win98 CP1252 <-> Linux UTF-8 aliasing (~uXXXXXXXX_<prefix>.<ext>)
 *     so Japanese/CJK/emoji/illegal-char Linux files can be opened, edited, and
 *     saved from Win98 without EVER renaming the real Linux UTF-8 file
 *   - Root safety filter hiding host dotfiles (.ssh, .config, ...) and VM disk
 *     images (*.qcow2*) so Win98 can never see or modify its own backing disk
 *
 * Zero WDMSTUB, zero NTKERN, zero SMB1 dependency!
 */

#include "virtio_modern.h"
#include "virtio_9p.h"
#include "vmm9x.h"
#include "ifs9x.h"

#define VIOFS_MSIZE             32768u
#define VIOFS_DMA_PAGES         8u      /* 8 * 4096 = 32768 B TX + 32768 B RX */
#define VIOFS_MAX_IO            (VIOFS_MSIZE - 32u)
#define VIOFS_VOLUME_SERIAL     0x56494F39UL  /* 'VIO9' */
#define VIOFS_MAX_DOS_SEARCHES  16u
#define VIOFS_MAX_NAME_UTF8     512u
#define VIOFS_MAX_NAME_WCH      260u
#define VIOFS_EPOCH_SECS_LO     0xB6109100UL  /* 11644473600 seconds (1601->1970) */
#define VIOFS_EPOCH_SECS_HI     0x00000002UL

/* =========================================================================
 * Minimal Freestanding Helpers (Zero CRT)
 * ========================================================================= */
static void k_memset(void *dst, u8 val, u32 len) {
    u8 *p = (u8 *)dst;
    while (len--) *p++ = val;
}

static void k_memcpy(void *dst, const void *src, u32 len) {
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    while (len--) *d++ = *s++;
}

static u32 k_strlen(const char *s) {
    u32 n = 0;
    while (s[n]) n++;
    return n;
}

static int k_streq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (*a == *b);
}

static char k_toupper_ascii(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static void dbg_char(char c) { io_outb(0x00E9u, (u8)c); }
static void dbg_str(const char *s) { while (*s) dbg_char(*s++); }
static void dbg_hex(u32 v) {
    static const char hx[] = "0123456789ABCDEF";
    int i;
    dbg_str("0x");
    for (i = 28; i >= 0; i -= 4) dbg_char(hx[(v >> i) & 0xFu]);
}
static void dbg_dec(u32 v) {
    char buf[12];
    int i = 0;
    if (v == 0) { dbg_char('0'); return; }
    while (v > 0 && i < 11) { buf[i++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (i > 0) dbg_char(buf[--i]);
}

/* 64-bit arithmetic without Watcom runtime helpers (implemented in vxdentry.asm) */
extern void __cdecl u64_mul_u32(u32 lo, u32 hi, u32 fac, u32 *out_lo, u32 *out_hi);
extern void __cdecl u64_div_u32(u32 lo, u32 hi, u32 divisor, u32 *out_lo, u32 *out_hi);

static void u64_add(u32 a_lo, u32 a_hi, u32 b_lo, u32 b_hi, u32 *out_lo, u32 *out_hi) {
    u32 lo = a_lo + b_lo;
    u32 hi = a_hi + b_hi + (lo < a_lo ? 1u : 0u);
    *out_lo = lo;
    *out_hi = hi;
}

static int u64_sub(u32 a_lo, u32 a_hi, u32 b_lo, u32 b_hi, u32 *out_lo, u32 *out_hi) {
    if (a_hi < b_hi || (a_hi == b_hi && a_lo < b_lo)) {
        *out_lo = 0; *out_hi = 0;
        return 0;
    }
    *out_hi = a_hi - b_hi - (a_lo < b_lo ? 1u : 0u);
    *out_lo = a_lo - b_lo;
    return 1;
}

typedef union u64_split {
    u64 v;
    struct { u32 lo; u32 hi; } p;
} u64_split_t;

static u32 u64_lo(u64 x) { u64_split_t u; u.v = x; return u.p.lo; }
static u32 u64_hi(u64 x) { u64_split_t u; u.v = x; return u.p.hi; }
static u64 u64_make(u32 lo, u32 hi) { u64_split_t u; u.p.lo = lo; u.p.hi = hi; return u.v; }

/* Convert Unix seconds (64-bit split) -> Win32 FILETIME (100ns since 1601) */
static void unix_sec_to_filetime(u64 unix_sec, ifs_filetime_t *ft) {
    u32 s_lo = u64_lo(unix_sec);
    u32 s_hi = u64_hi(unix_sec);
    u32 tot_lo, tot_hi;
    u64_add(s_lo, s_hi, VIOFS_EPOCH_SECS_LO, VIOFS_EPOCH_SECS_HI, &tot_lo, &tot_hi);
    u64_mul_u32(tot_lo, tot_hi, 10000000UL, &ft->dwLowDateTime, &ft->dwHighDateTime);
}

static u32 unix_sec_to_dostime(u64 unix_sec) {
    ifs_filetime_t ft;
    unix_sec_to_filetime(unix_sec, &ft);
    return ifs_Win32ToDosTime(ft.dwLowDateTime, ft.dwHighDateTime);
}

static u64 dostime_to_unix_sec(u32 dostime) {
    u64 ft64 = ifs_DosToWin32Time(dostime);
    u32 ft_lo = u64_lo(ft64);
    u32 ft_hi = u64_hi(ft64);
    u32 sec_lo, sec_hi, unix_lo, unix_hi;
    u64_div_u32(ft_lo, ft_hi, 10000000UL, &sec_lo, &sec_hi);
    if (!u64_sub(sec_lo, sec_hi, VIOFS_EPOCH_SECS_LO, VIOFS_EPOCH_SECS_HI, &unix_lo, &unix_hi))
        return 0;
    return u64_make(unix_lo, unix_hi);
}

/* =========================================================================
 * PCI Type 1 Config Access & VirtIO 1.0 Modern Transport (VQ 0)
 * ========================================================================= */
static u32 pci_cfg_addr(u8 bus, u8 dev, u8 func, u8 reg) {
    return 0x80000000UL | ((u32)bus << 16) | ((u32)(dev & 0x1Fu) << 11)
         | ((u32)(func & 0x07u) << 8) | ((u32)reg & 0xFCu);
}
static u32 pci_read32(u8 bus, u8 dev, u8 func, u8 reg) {
    io_outl(0x0CF8u, pci_cfg_addr(bus, dev, func, reg));
    return io_inl(0x0CFCu);
}
static u16 pci_read16(u8 bus, u8 dev, u8 func, u8 reg) {
    u32 v = pci_read32(bus, dev, func, reg & 0xFCu);
    return (u16)((v >> ((reg & 2u) * 8u)) & 0xFFFFu);
}
static u8 pci_read8(u8 bus, u8 dev, u8 func, u8 reg) {
    u32 v = pci_read32(bus, dev, func, reg & 0xFCu);
    return (u8)((v >> ((reg & 3u) * 8u)) & 0xFFu);
}
static void pci_write16(u8 bus, u8 dev, u8 func, u8 reg, u16 val) {
    u32 shift = (u32)(reg & 2u) * 8u;
    u32 cur = pci_read32(bus, dev, func, reg & 0xFCu);
    cur &= ~(0xFFFFUL << shift);
    cur |= ((u32)val << shift);
    io_outl(0x0CF8u, pci_cfg_addr(bus, dev, func, reg & 0xFCu));
    io_outl(0x0CFCu, cur);
}

static u32 lin_to_phys(u32 lin) {
    u32 pte = 0;
    vmm_CopyPageTable(lin >> 12, 1, &pte, 0);
    return (pte & 0xFFFFF000UL) | (lin & 0xFFFu);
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

typedef struct viofs_res {
    void *ifs_res;
    u32   root_fid;         /* P9_ROOT_FID for LINUX, or walked fid under .win98-drives/<name> for DRV_<name> */
    u8    is_home_root;     /* 1 = L:\ home root (filter dotfiles/.qcow2), 0 = mounted host drive share */
    u8    pad0;
    u16   cwc_name;
    u16   wsz_name[64];
    struct viofs_res *next;
} viofs_res_t;

typedef struct viofs_file {
    u32 fid;
    u8  access;
    u8  is_dir;
    u16 pad;
    ifs_ppath_t *ppath;
} viofs_file_t;

typedef struct viofs_find {
    u32  dir_fid;
    u64  cookie;
    u32  attr_mask;
    u8   is_root;
    u8   filter_root;
    u8   eof;
    u8   dot_state;         /* 0='.', 1='..', 2=entries */
    int  match_sem;
    u16  pat[VIOFS_MAX_NAME_WCH];
    u8  *buf;               /* buffered Rreaddir data */
    u32  buf_len;
    u32  buf_off;
} viofs_find_t;

typedef struct viofs_dos_srch {
    u8   used;
    u8   gen;
    u8   is_root;
    u8   filter_root;
    u8   eof;
    u8   dot_state;
    u8   f_attr;
    u8   pad;
    u32  dir_fid;
    u64  cookie;
    char fcb_pat[11];
    u8   pad2;
    u8  *buf;
    u32  buf_len;
    u32  buf_off;
} viofs_dos_srch_t;

typedef struct viofs_scratch {
    char sname[VIOFS_MAX_NAME_UTF8];
    char dname[VIOFS_MAX_NAME_UTF8];
    char exist[VIOFS_MAX_NAME_UTF8];
    char walk_name[VIOFS_MAX_NAME_UTF8];
    char find_ename[VIOFS_MAX_NAME_UTF8];
    u16  res_win16[VIOFS_MAX_NAME_WCH];
    u16  find_win16[VIOFS_MAX_NAME_WCH];
    u16  find_upper[VIOFS_MAX_NAME_WCH];
} viofs_scratch_t;

typedef struct viofs_dev {
    u8  hw_ready;
    u8  p9_ready;
    u8  pci_bus;
    u8  pci_dev;
    u8  pci_func;
    u8  irq_line;
    u16 tag_len;
    char mount_tag[68];

    u32 bar_phys[6];
    u32 bar_lin[6];
    u32 bar_map_size[6];

    volatile virtio_pci_common_cfg_t *common_cfg;
    volatile u8 *notify_base;
    u32          notify_mult;
    volatile u8 *isr_cfg;
    volatile virtio_9p_config_t *cfg9p;

    vio_vq_t vq;

    /* 32 KB TX + 32 KB RX page-locked bounce buffers (mapped via SG list) */
    u8  *tx_buf;
    u32  tx_phys[VIOFS_DMA_PAGES];
    u8  *rx_buf;
    u32  rx_phys[VIOFS_DMA_PAGES];
    u32  msize;
    u32  next_fid;
    u16  next_tag;
    u16  pad0;

    int   provider_id;
    void *mutex;
    viofs_res_t *res_list;

    u32 ops_count;

    /* Scratch name buffers (allocated dynamically outside OBJ2; serialized under FS_LOCK()) */
    viofs_scratch_t *scr;
} viofs_dev_t;

static viofs_dev_t g_fs;

#define FS_LOCK()   do { if (g_fs.mutex) vmm_EnterMutex(g_fs.mutex, 0); } while (0)
#define FS_UNLOCK() do { if (g_fs.mutex) vmm_LeaveMutex(g_fs.mutex); } while (0)

/* =========================================================================
 * VirtIO-9P PCI Init & Single-VQ 9P2000.L Transport
 * ========================================================================= */
static int find_virtio_9p_pci(void) {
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
                if (fv == VIRTIO_PCI_VENDOR_ID &&
                    (fd == VIRTIO_PCI_DEV_9P_MODERN || fd == VIRTIO_PCI_DEV_9P_TRANS)) {
                    g_fs.pci_bus = bus;
                    g_fs.pci_dev = dev;
                    g_fs.pci_func = func;
                    g_fs.irq_line = pci_read8(bus, dev, func, PCI_REG_IRQ_LINE);
                    dbg_str("[viofs9] Found VirtIO-9P "); dbg_hex(fd);
                    dbg_str(" at "); dbg_dec(bus); dbg_char(':'); dbg_dec(dev);
                    dbg_char('.'); dbg_dec(func); dbg_str(" IRQ="); dbg_dec(g_fs.irq_line);
                    dbg_str("\r\n");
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
    if (g_fs.bar_lin[bar_idx] && g_fs.bar_map_size[bar_idx] >= need_end)
        return g_fs.bar_lin[bar_idx];
    raw = pci_read32(g_fs.pci_bus, g_fs.pci_dev, g_fs.pci_func, (u8)(PCI_REG_BAR0 + bar_idx * 4u));
    if (raw & 1u) return 0;
    phys = raw & 0xFFFFFFF0UL;
    if (!phys) return 0;
    map_sz = (need_end + 4095u) & ~4095u;
    if (map_sz < 0x4000u) map_sz = 0x4000u;
    g_fs.bar_phys[bar_idx] = phys;
    g_fs.bar_map_size[bar_idx] = map_sz;
    g_fs.bar_lin[bar_idx] = vmm_MapPhysToLinear(phys, map_sz, 0);
    return g_fs.bar_lin[bar_idx];
}

static int parse_virtio_caps(void) {
    u16 cmd, status;
    u8 cap_ptr;
    int guard = 64;

    cmd = pci_read16(g_fs.pci_bus, g_fs.pci_dev, g_fs.pci_func, PCI_REG_COMMAND);
    cmd |= (PCI_CMD_MEM_SPACE | PCI_CMD_BUS_MASTER);
    pci_write16(g_fs.pci_bus, g_fs.pci_dev, g_fs.pci_func, PCI_REG_COMMAND, cmd);

    status = pci_read16(g_fs.pci_bus, g_fs.pci_dev, g_fs.pci_func, PCI_REG_STATUS);
    if (!(status & PCI_STATUS_CAP_LIST)) return 0;

    cap_ptr = (u8)(pci_read8(g_fs.pci_bus, g_fs.pci_dev, g_fs.pci_func, PCI_REG_CAP_PTR) & 0xFCu);
    while (cap_ptr >= 0x40u && guard-- > 0) {
        u8 cap_id = pci_read8(g_fs.pci_bus, g_fs.pci_dev, g_fs.pci_func, cap_ptr);
        u8 next   = (u8)(pci_read8(g_fs.pci_bus, g_fs.pci_dev, g_fs.pci_func, (u8)(cap_ptr + 1u)) & 0xFCu);
        if (cap_id == PCI_CAP_ID_VNDR) {
            u8 cfg_type = pci_read8(g_fs.pci_bus, g_fs.pci_dev, g_fs.pci_func, (u8)(cap_ptr + 3u));
            u8 bar      = pci_read8(g_fs.pci_bus, g_fs.pci_dev, g_fs.pci_func, (u8)(cap_ptr + 4u));
            u32 offset  = pci_read32(g_fs.pci_bus, g_fs.pci_dev, g_fs.pci_func, (u8)(cap_ptr + 8u));
            u32 length  = pci_read32(g_fs.pci_bus, g_fs.pci_dev, g_fs.pci_func, (u8)(cap_ptr + 12u));
            if (bar < 6 && cfg_type >= 1 && cfg_type <= 4) {
                u32 base = map_pci_bar(bar, offset + length);
                if (base) {
                    if (cfg_type == VIRTIO_PCI_CAP_COMMON_CFG && !g_fs.common_cfg)
                        g_fs.common_cfg = (volatile virtio_pci_common_cfg_t *)(base + offset);
                    else if (cfg_type == VIRTIO_PCI_CAP_NOTIFY_CFG && !g_fs.notify_base) {
                        g_fs.notify_base = (volatile u8 *)(base + offset);
                        g_fs.notify_mult = pci_read32(g_fs.pci_bus, g_fs.pci_dev, g_fs.pci_func, (u8)(cap_ptr + 16u));
                    } else if (cfg_type == VIRTIO_PCI_CAP_ISR_CFG && !g_fs.isr_cfg)
                        g_fs.isr_cfg = (volatile u8 *)(base + offset);
                    else if (cfg_type == VIRTIO_PCI_CAP_DEVICE_CFG && !g_fs.cfg9p)
                        g_fs.cfg9p = (volatile virtio_9p_config_t *)(base + offset);
                }
            }
        }
        cap_ptr = next;
    }
    return (g_fs.common_cfg && g_fs.notify_base && g_fs.cfg9p) ? 1 : 0;
}

static int setup_vq0(void) {
    volatile virtio_pci_common_cfg_t *cc = g_fs.common_cfg;
    vio_vq_t *vq = &g_fs.vq;
    u16 qsz, noff;
    u32 desc_sz, avail_off, used_off;

    cc->queue_select = 0;
    cpu_mb();
    qsz = cc->queue_size;
    if (qsz == 0) return 0;
    if (qsz > 64u) qsz = 64u;

    /* 1 fixed page (4096 B) holds 64*16=1024 desc + 134 avail + 518 used = 1676 B */
    vq->page_lin = vmm_PageAllocate(1, PG_SYS, 0, 0, 0, 0, 0, PAGEZEROINIT | PAGEFIXED);
    if (!vq->page_lin) return 0;
    *(volatile u8 *)vq->page_lin = 0;
    vq->page_phys = lin_to_phys(vq->page_lin);

    vq->index = 0;
    vq->size = qsz;
    vq->avail_idx = 0;
    vq->last_used_idx = 0;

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

    cc->queue_size     = qsz;
    cc->queue_desc_lo  = vq->page_phys;
    cc->queue_desc_hi  = 0;
    cc->queue_avail_lo = vq->page_phys + avail_off;
    cc->queue_avail_hi = 0;
    cc->queue_used_lo  = vq->page_phys + used_off;
    cc->queue_used_hi  = 0;
    noff = cc->queue_notify_off;
    vq->notify_addr = (volatile u16 *)(g_fs.notify_base + (u32)noff * g_fs.notify_mult);
    cpu_mb();
    cc->queue_enable = 1;
    cpu_mb();
    return 1;
}

/* =========================================================================
 * 9P2000.L Wire Packing & Transport
 * ========================================================================= */
static void put_u8(u8 *b, u32 *o, u8 v)   { b[(*o)++] = v; }
static void put_u16(u8 *b, u32 *o, u16 v) { b[(*o)++] = (u8)v; b[(*o)++] = (u8)(v >> 8); }
static void put_u32(u8 *b, u32 *o, u32 v) {
    b[(*o)++] = (u8)v; b[(*o)++] = (u8)(v >> 8);
    b[(*o)++] = (u8)(v >> 16); b[(*o)++] = (u8)(v >> 24);
}
static void put_u64(u8 *b, u32 *o, u64 v) {
    put_u32(b, o, u64_lo(v));
    put_u32(b, o, u64_hi(v));
}
static void put_str(u8 *b, u32 *o, const char *s, u16 len) {
    put_u16(b, o, len);
    k_memcpy(b + *o, s, len);
    *o += len;
}

static u8  get_u8(const u8 *b, u32 *o)  { return b[(*o)++]; }
static u16 get_u16(const u8 *b, u32 *o) {
    u16 v = (u16)b[*o] | ((u16)b[*o + 1] << 8);
    *o += 2; return v;
}
static u32 get_u32(const u8 *b, u32 *o) {
    u32 v = (u32)b[*o] | ((u32)b[*o + 1] << 8)
          | ((u32)b[*o + 2] << 16) | ((u32)b[*o + 3] << 24);
    *o += 4; return v;
}
static u64 get_u64(const u8 *b, u32 *o) {
    u32 lo = get_u32(b, o);
    u32 hi = get_u32(b, o);
    return u64_make(lo, hi);
}

/* Execute one synchronous 9P2000.L RPC on VQ 0.
 * Caller has filled g_fs.tx_buf[7..tx_len-1]; this writes the 7-byte header
 * (size[4], type[1], tag[2]), submits page-granular SG chain, waits for reply.
 * Returns 0 on success (reply type == type+1, reply length in *out_rlen),
 * or positive Linux errno on Rlerror / transport error. */
static u32 p9_rpc(u8 type, u32 tx_len, u32 rx_cap, u32 *out_rlen) {
    vio_vq_t *vq = &g_fs.vq;
    u16 tag;
    u32 off = 0, rem, p, d = 0, rlen;
    u8 rtype;
    u32 t0;

    if (!g_fs.hw_ready || tx_len < 7u || tx_len > VIOFS_MSIZE) return LINUX_EIO;
    if (rx_cap > VIOFS_MSIZE) rx_cap = VIOFS_MSIZE;
    if (rx_cap < 11u) rx_cap = 11u;

    tag = (type == P9_TVERSION) ? P9_NOTAG : (++g_fs.next_tag == P9_NOTAG ? ++g_fs.next_tag : g_fs.next_tag);
    put_u32(g_fs.tx_buf, &off, tx_len);
    put_u8(g_fs.tx_buf, &off, type);
    put_u16(g_fs.tx_buf, &off, tag);

    /* TX SG chain across tx_phys[0..7] */
    rem = tx_len;
    for (p = 0; rem > 0 && p < VIOFS_DMA_PAGES; p++) {
        u32 chunk = rem > 4096u ? 4096u : rem;
        vq->desc[d].addr  = (u64)g_fs.tx_phys[p];
        vq->desc[d].len   = chunk;
        vq->desc[d].flags = VRING_DESC_F_NEXT;
        vq->desc[d].next  = (u16)(d + 1u);
        d++;
        rem -= chunk;
    }

    /* RX SG chain across rx_phys[0..7] */
    rem = rx_cap;
    for (p = 0; rem > 0 && p < VIOFS_DMA_PAGES; p++) {
        u32 chunk = rem > 4096u ? 4096u : rem;
        vq->desc[d].addr  = (u64)g_fs.rx_phys[p];
        vq->desc[d].len   = chunk;
        vq->desc[d].flags = (u16)(VRING_DESC_F_WRITE | (rem > chunk ? VRING_DESC_F_NEXT : 0u));
        vq->desc[d].next  = (u16)(d + 1u);
        d++;
        rem -= chunk;
    }

    vq->avail_ring[vq->avail_idx % vq->size] = 0;
    cpu_mb();
    vq->avail_idx++;
    *vq->avail_idx_ptr = vq->avail_idx;
    cpu_mb();
    *vq->notify_addr = 0;

    t0 = vmm_GetSystemTime();
    while (*vq->used_idx_ptr == vq->last_used_idx) {
        cpu_pause();
        if ((u32)(vmm_GetSystemTime() - t0) > 5000u) {
            dbg_str("[viofs9] TIMEOUT on 9P op="); dbg_dec(type); dbg_str("\r\n");
            return LINUX_EIO;
        }
    }
    cpu_mb();
    vq->last_used_idx++;
    g_fs.ops_count++;

    off = 0;
    rlen  = get_u32(g_fs.rx_buf, &off);
    rtype = get_u8(g_fs.rx_buf, &off);
    (void)get_u16(g_fs.rx_buf, &off);
    if (out_rlen) *out_rlen = rlen;

    if (rtype == P9_RLERROR && rlen >= 11u) {
        u32 err = get_u32(g_fs.rx_buf, &off);
        return err ? err : LINUX_EIO;
    }
    if (rtype != (u8)(type + 1u)) {
        return LINUX_EIO;
    }
    return 0;
}

static u32 alloc_fid(void) {
    u32 f = ++g_fs.next_fid;
    if (f < 2u || f == P9_NOFID) { g_fs.next_fid = 2u; f = 2u; }
    return f;
}

static void p9_clunk(u32 fid) {
    u32 o = 7;
    if (fid < 2u || fid == P9_NOFID) return;
    put_u32(g_fs.tx_buf, &o, fid);
    p9_rpc(P9_TCLUNK, o, 64u, 0);
}

static u32 p9_walk_clone(u32 fid, u32 *out_fid) {
    u32 o = 7, rlen = 0, err;
    u32 nf = alloc_fid();
    put_u32(g_fs.tx_buf, &o, fid);
    put_u32(g_fs.tx_buf, &o, nf);
    put_u16(g_fs.tx_buf, &o, 0u);
    err = p9_rpc(P9_TWALK, o, 64u, &rlen);
    if (!err) *out_fid = nf;
    return err;
}

static u32 p9_walk_one(u32 dir_fid, const char *name, u16 nlen, u32 *out_fid) {
    u32 o = 7, rlen = 0, err;
    u32 nf = alloc_fid();
    u16 nwqid;
    put_u32(g_fs.tx_buf, &o, dir_fid);
    put_u32(g_fs.tx_buf, &o, nf);
    put_u16(g_fs.tx_buf, &o, 1u);
    put_str(g_fs.tx_buf, &o, name, nlen);
    err = p9_rpc(P9_TWALK, o, 128u, &rlen);
    if (err) return err;
    o = 7;
    nwqid = get_u16(g_fs.rx_buf, &o);
    if (nwqid != 1u) return LINUX_ENOENT;
    *out_fid = nf;
    return 0;
}

static u32 p9_getattr(u32 fid, p9_attr_t *attr) {
    u32 o = 7, rlen = 0, err;
    put_u32(g_fs.tx_buf, &o, fid);
    put_u64(g_fs.tx_buf, &o, (u64)P9_GETATTR_BASIC);
    err = p9_rpc(P9_TGETATTR, o, 256u, &rlen);
    if (err) return err;
    if (rlen < 7u + 8u + 13u + 4u + 4u + 4u + 8u + 8u + 8u + 8u + 8u + 16u + 16u + 16u)
        return LINUX_EIO;
    o = 7;
    (void)get_u64(g_fs.rx_buf, &o); /* valid */
    (void)get_u8(g_fs.rx_buf, &o);  /* qid.type */
    (void)get_u32(g_fs.rx_buf, &o); /* qid.version */
    attr->ino = get_u64(g_fs.rx_buf, &o); /* qid.path */
    attr->mode = get_u32(g_fs.rx_buf, &o);
    (void)get_u32(g_fs.rx_buf, &o); /* uid */
    (void)get_u32(g_fs.rx_buf, &o); /* gid */
    attr->nlink = get_u64(g_fs.rx_buf, &o);
    (void)get_u64(g_fs.rx_buf, &o); /* rdev */
    attr->size = get_u64(g_fs.rx_buf, &o);
    (void)get_u64(g_fs.rx_buf, &o); /* blksize */
    (void)get_u64(g_fs.rx_buf, &o); /* blocks */
    attr->atime_sec = get_u64(g_fs.rx_buf, &o);
    (void)get_u64(g_fs.rx_buf, &o); /* atime_nsec */
    attr->mtime_sec = get_u64(g_fs.rx_buf, &o);
    (void)get_u64(g_fs.rx_buf, &o); /* mtime_nsec */
    attr->ctime_sec = get_u64(g_fs.rx_buf, &o);
    return 0;
}

static u32 p9_setattr(u32 fid, u32 valid, u32 mode, u64 size, u64 atime_sec, u64 mtime_sec) {
    u32 o = 7;
    put_u32(g_fs.tx_buf, &o, fid);
    put_u32(g_fs.tx_buf, &o, valid);
    put_u32(g_fs.tx_buf, &o, mode);
    put_u32(g_fs.tx_buf, &o, 0u);  /* uid */
    put_u32(g_fs.tx_buf, &o, 0u);  /* gid */
    put_u64(g_fs.tx_buf, &o, size);
    put_u64(g_fs.tx_buf, &o, atime_sec);
    put_u64(g_fs.tx_buf, &o, 0u);  /* atime_nsec */
    put_u64(g_fs.tx_buf, &o, mtime_sec);
    put_u64(g_fs.tx_buf, &o, 0u);  /* mtime_nsec */
    return p9_rpc(P9_TSETATTR, o, 64u, 0);
}

static u32 p9_lopen(u32 fid, u32 flags) {
    u32 o = 7;
    put_u32(g_fs.tx_buf, &o, fid);
    put_u32(g_fs.tx_buf, &o, flags);
    return p9_rpc(P9_TLOPEN, o, 64u, 0);
}

static u32 p9_lcreate(u32 dir_fid, const char *name, u16 nlen, u32 flags, u32 mode) {
    u32 o = 7;
    put_u32(g_fs.tx_buf, &o, dir_fid);
    put_str(g_fs.tx_buf, &o, name, nlen);
    put_u32(g_fs.tx_buf, &o, flags);
    put_u32(g_fs.tx_buf, &o, mode);
    put_u32(g_fs.tx_buf, &o, 0u); /* gid */
    return p9_rpc(P9_TLCREATE, o, 64u, 0);
}

static u32 p9_mkdir(u32 dir_fid, const char *name, u16 nlen, u32 mode) {
    u32 o = 7;
    put_u32(g_fs.tx_buf, &o, dir_fid);
    put_str(g_fs.tx_buf, &o, name, nlen);
    put_u32(g_fs.tx_buf, &o, mode);
    put_u32(g_fs.tx_buf, &o, 0u); /* gid */
    return p9_rpc(P9_TMKDIR, o, 64u, 0);
}

static u32 p9_unlinkat(u32 dir_fid, const char *name, u16 nlen, u32 flags) {
    u32 o = 7;
    put_u32(g_fs.tx_buf, &o, dir_fid);
    put_str(g_fs.tx_buf, &o, name, nlen);
    put_u32(g_fs.tx_buf, &o, flags);
    return p9_rpc(P9_TUNLINKAT, o, 64u, 0);
}

static u32 p9_renameat(u32 olddir_fid, const char *oldname, u16 oldlen,
                       u32 newdir_fid, const char *newname, u16 newlen) {
    u32 o = 7;
    put_u32(g_fs.tx_buf, &o, olddir_fid);
    put_str(g_fs.tx_buf, &o, oldname, oldlen);
    put_u32(g_fs.tx_buf, &o, newdir_fid);
    put_str(g_fs.tx_buf, &o, newname, newlen);
    return p9_rpc(P9_TRENAMEAT, o, 64u, 0);
}

static u32 p9_fsync(u32 fid) {
    u32 o = 7;
    put_u32(g_fs.tx_buf, &o, fid);
    put_u32(g_fs.tx_buf, &o, 0u);
    return p9_rpc(P9_TFSYNC, o, 64u, 0);
}

static u32 p9_read(u32 fid, u64 offset, u8 *dst, u32 count, u32 *out_read) {
    u32 o = 7, rlen = 0, err, got;
    u32 max_c = g_fs.msize - 24u;
    if (count > max_c) count = max_c;
    put_u32(g_fs.tx_buf, &o, fid);
    put_u64(g_fs.tx_buf, &o, offset);
    put_u32(g_fs.tx_buf, &o, count);
    err = p9_rpc(P9_TREAD, o, 11u + count, &rlen);
    if (err) { *out_read = 0; return err; }
    o = 7;
    got = get_u32(g_fs.rx_buf, &o);
    if (got > count) got = count;
    if (rlen <= 11u) got = 0;
    else if (got > rlen - 11u) got = rlen - 11u;
    if (got) k_memcpy(dst, g_fs.rx_buf + 11u, got);
    *out_read = got;
    return 0;
}

static u32 p9_write(u32 fid, u64 offset, const u8 *src, u32 count, u32 *out_written) {
    u32 o = 7, rlen = 0, err;
    u32 max_c = g_fs.msize - 24u;
    if (count > max_c) count = max_c;
    put_u32(g_fs.tx_buf, &o, fid);
    put_u64(g_fs.tx_buf, &o, offset);
    put_u32(g_fs.tx_buf, &o, count);
    k_memcpy(g_fs.tx_buf + o, src, count);
    o += count;
    err = p9_rpc(P9_TWRITE, o, 64u, &rlen);
    if (err) { *out_written = 0; return err; }
    o = 7;
    *out_written = get_u32(g_fs.rx_buf, &o);
    return 0;
}

static u32 p9_readdir(u32 fid, u64 offset, u8 *dst, u32 max_bytes, u32 *out_bytes) {
    u32 o = 7, rlen = 0, err, got;
    u32 max_c = g_fs.msize - 24u;
    if (max_bytes > max_c) max_bytes = max_c;
    put_u32(g_fs.tx_buf, &o, fid);
    put_u64(g_fs.tx_buf, &o, offset);
    put_u32(g_fs.tx_buf, &o, max_bytes);
    err = p9_rpc(P9_TREADDIR, o, 11u + max_bytes, &rlen);
    if (err) { *out_bytes = 0; return err; }
    o = 7;
    got = get_u32(g_fs.rx_buf, &o);
    if (got > max_bytes) got = max_bytes;
    if (rlen <= 11u) got = 0;
    else if (got > rlen - 11u) got = rlen - 11u;
    if (got) k_memcpy(dst, g_fs.rx_buf + 11u, got);
    *out_bytes = got;
    return 0;
}

static u32 p9_statfs(u32 fid, u32 *out_bsize, u64 *out_blocks, u64 *out_bavail) {
    u32 o = 7, rlen = 0, err;
    put_u32(g_fs.tx_buf, &o, fid);
    err = p9_rpc(P9_TSTATFS, o, 128u, &rlen);
    if (err) return err;
    o = 7;
    (void)get_u32(g_fs.rx_buf, &o); /* type */
    *out_bsize = get_u32(g_fs.rx_buf, &o);
    *out_blocks = get_u64(g_fs.rx_buf, &o);
    (void)get_u64(g_fs.rx_buf, &o); /* bfree */
    *out_bavail = get_u64(g_fs.rx_buf, &o);
    return 0;
}

static int p9_handshake(void) {
    u32 o, rlen = 0, err, rmsz;
    if (!g_fs.hw_ready) return 0;
    if (g_fs.p9_ready) return 1;

    /* Tversion("9P2000.L", msize=32768) */
    o = 7;
    put_u32(g_fs.tx_buf, &o, VIOFS_MSIZE);
    put_str(g_fs.tx_buf, &o, "9P2000.L", 8u);
    err = p9_rpc(P9_TVERSION, o, 128u, &rlen);
    if (err) {
        dbg_str("[viofs9] Tversion failed err="); dbg_dec(err); dbg_str("\r\n");
        return 0;
    }
    o = 7;
    rmsz = get_u32(g_fs.rx_buf, &o);
    g_fs.msize = (rmsz >= 4096u && rmsz <= VIOFS_MSIZE) ? rmsz : 8192u;

    /* Tattach(fid=1, afid=NOFID, uname="win98", aname=mount_tag, n_uname=1000) */
    o = 7;
    put_u32(g_fs.tx_buf, &o, P9_ROOT_FID);
    put_u32(g_fs.tx_buf, &o, P9_NOFID);
    put_str(g_fs.tx_buf, &o, "win98", 5u);
    put_str(g_fs.tx_buf, &o, g_fs.mount_tag, g_fs.tag_len);
    put_u32(g_fs.tx_buf, &o, 1000u);
    err = p9_rpc(P9_TATTACH, o, 128u, &rlen);
    if (err) {
        dbg_str("[viofs9] Tattach failed err="); dbg_dec(err); dbg_str("\r\n");
        return 0;
    }

    g_fs.p9_ready = 1;
    g_fs.next_fid = 2u;
    dbg_str("[viofs9] 9P2000.L attached tag='"); dbg_str(g_fs.mount_tag);
    dbg_str("' msize="); dbg_dec(g_fs.msize); dbg_str("\r\n");
    return 1;
}

static int init_virtio_9p_hw(void) {
    volatile virtio_pci_common_cfg_t *cc;
    u32 p, feat_hi;
    u16 tlen, i;

    if (!find_virtio_9p_pci()) {
        dbg_str("[viofs9] No virtio-9p-pci device found\r\n");
        return 0;
    }
    if (!parse_virtio_caps()) {
        dbg_str("[viofs9] VirtIO 1.0 capabilities missing\r\n");
        return 0;
    }

    cc = g_fs.common_cfg;
    cc->device_status = 0;
    cpu_mb();
    cc->device_status = VIRTIO_STATUS_ACKNOWLEDGE;
    cpu_mb();
    cc->device_status = (u8)(VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER);
    cpu_mb();

    /* Negotiate VIRTIO_F_VERSION_1 (bit 32) and VIRTIO_9P_F_MOUNT_TAG (bit 0) */
    cc->device_feature_select = 0;
    cpu_mb();
    {
        u32 flo = cc->device_feature;
        cc->driver_feature_select = 0;
        cc->driver_feature = flo & VIRTIO_9P_F_MOUNT_TAG;
    }
    cc->device_feature_select = 1;
    cpu_mb();
    feat_hi = cc->device_feature;
    cc->driver_feature_select = 1;
    cc->driver_feature = feat_hi & VIRTIO_F_VERSION_1_HI;
    cpu_mb();

    cc->device_status = (u8)(VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_FEATURES_OK);
    cpu_mb();
    if (!(cc->device_status & VIRTIO_STATUS_FEATURES_OK)) {
        dbg_str("[viofs9] FEATURES_OK rejected\r\n");
        return 0;
    }

    /* Read mount tag from device config */
    tlen = g_fs.cfg9p->tag_len;
    if (tlen > 63u) tlen = 63u;
    for (i = 0; i < tlen; i++) g_fs.mount_tag[i] = (char)g_fs.cfg9p->tag[i];
    g_fs.mount_tag[tlen] = '\0';
    g_fs.tag_len = tlen;

    if (!setup_vq0()) {
        dbg_str("[viofs9] setup_vq0 failed\r\n");
        return 0;
    }

    /* Allocate 32 KB TX + 32 KB RX page-locked buffers + 8 KB scratch (outside static OBJ2) */
    g_fs.tx_buf = (u8 *)vmm_PageAllocate(VIOFS_DMA_PAGES, PG_SYS, 0, 0, 0, 0, 0, PAGEZEROINIT | PAGEFIXED);
    g_fs.rx_buf = (u8 *)vmm_PageAllocate(VIOFS_DMA_PAGES, PG_SYS, 0, 0, 0, 0, 0, PAGEZEROINIT | PAGEFIXED);
    g_fs.scr    = (viofs_scratch_t *)vmm_PageAllocate(2u, PG_SYS, 0, 0, 0, 0, 0, PAGEZEROINIT | PAGEFIXED);
    if (!g_fs.tx_buf || !g_fs.rx_buf || !g_fs.scr) {
        dbg_str("[viofs9] DMA/scratch buffer alloc failed\r\n");
        return 0;
    }
    for (p = 0; p < VIOFS_DMA_PAGES; p++) {
        volatile u8 *tp = g_fs.tx_buf + p * 4096u;
        volatile u8 *rp = g_fs.rx_buf + p * 4096u;
        *tp = 0; *rp = 0;
        g_fs.tx_phys[p] = lin_to_phys((u32)tp);
        g_fs.rx_phys[p] = lin_to_phys((u32)rp);
    }

    cc->device_status = (u8)(VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER
                           | VIRTIO_STATUS_FEATURES_OK | VIRTIO_STATUS_DRIVER_OK);
    cpu_mb();
    g_fs.hw_ready = 1;
    g_fs.msize = VIOFS_MSIZE;
    return p9_handshake();
}

/* =========================================================================
 * Linux Errno -> Win32/DOS Error Mapping & Attribute Helpers
 * ========================================================================= */
static int errno_to_dos(u32 err) {
    switch (err) {
        case 0:                 return IFS_NO_ERROR;
        case LINUX_ENOENT:      return IFS_ERR_FILE_NOT_FOUND;
        case LINUX_ENOTDIR:     return IFS_ERR_PATH_NOT_FOUND;
        case LINUX_EACCES:
        case LINUX_EPERM:
        case LINUX_EISDIR:      return IFS_ERR_ACCESS_DENIED;
        case LINUX_EBADF:       return IFS_ERR_INVALID_HANDLE;
        case LINUX_ENOMEM:      return IFS_ERR_NOT_ENOUGH_MEMORY;
        case LINUX_EROFS:       return IFS_ERR_WRITE_PROTECT;
        case LINUX_EBUSY:       return IFS_ERR_SHARING_VIOLATION;
        case LINUX_EEXIST:      return IFS_ERR_FILE_EXISTS;
        case LINUX_EXDEV:       return IFS_ERR_NOT_SAME_DEVICE;
        case LINUX_EINVAL:      return IFS_ERR_INVALID_PARAMETER;
        case LINUX_EMFILE:      return IFS_ERR_TOO_MANY_OPEN_FILES;
        case LINUX_ENOSPC:      return IFS_ERR_DISK_FULL;
        case LINUX_ENAMETOOLONG:return IFS_ERR_INVALID_NAME;
        case LINUX_ENOTEMPTY:   return IFS_ERR_DIR_NOT_EMPTY;
        case LINUX_ENOTSUP:     return IFS_ERR_NOT_SUPPORTED;
        default:                return IFS_ERR_GEN_FAILURE;
    }
}

static u8 mode_to_dos_attr(u32 mode, const char *name) {
    u8 a = 0;
    if ((mode & P9_S_IFMT) == P9_S_IFDIR) a |= FA_DIRECTORY;
    else a |= FA_ARCHIVE;
    if (!(mode & P9_S_IWUSR)) a |= FA_READONLY;
    if (name && name[0] == '.' && name[1] != '\0' && !(name[1] == '.' && name[2] == '\0'))
        a |= FA_HIDDEN;
    return a;
}

/* Root safety filter: NEVER expose dotfiles (.ssh, .config, .local, .cache, ...)
 * or VM disk images (*.qcow2*, *.vmdk, *.vdi, *.raw) from /var/lib/win98 root! */
static int ends_with_ci(const char *s, u32 slen, const char *suf) {
    u32 flen = k_strlen(suf);
    u32 i;
    if (slen < flen) return 0;
    for (i = 0; i < flen; i++) {
        if (k_toupper_ascii(s[slen - flen + i]) != k_toupper_ascii(suf[i]))
            return 0;
    }
    return 1;
}

static int is_blocked_root_name(const char *name, u32 len) {
    if (len == 0) return 1;
    if (name[0] == '.') return 1; /* hides .ssh, .config, .local, .cache, .pki, .bash*, .profile */
    if (ends_with_ci(name, len, ".qcow2")) return 1;
    if (ends_with_ci(name, len, ".qcow2.bak")) return 1;
    if (ends_with_ci(name, len, ".vmdk")) return 1;
    if (ends_with_ci(name, len, ".vdi")) return 1;
    if (ends_with_ci(name, len, ".img")) return 1;
    if (ends_with_ci(name, len, ".raw")) return 1;
    return 0;
}

/* =========================================================================
 * Lossless Win98 CP1252 <-> Linux UTF-8 Filename Aliasing + DOS 8.3 Names
 * ========================================================================= */
static int cp_is_cp1252_win_safe(u32 cp) {
    static const u16 cp1252_hi[27] = {
        0x20AC, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030,
        0x0160, 0x2039, 0x0152, 0x017D, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
        0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x017E, 0x0178
    };
    u32 i;
    if (cp < 0x20u || cp == 0x7Fu) return 0;
    if (cp == '<' || cp == '>' || cp == ':' || cp == '"' ||
        cp == '/' || cp == '\\' || cp == '|' || cp == '?' || cp == '*') return 0;
    if (cp <= 0x7Eu) return 1;
    if (cp >= 0xA0u && cp <= 0xFFu) return 1;
    for (i = 0; i < 27u; i++) {
        if (cp == cp1252_hi[i]) return 1;
    }
    return 0;
}

static int is_reserved_dos_name(const char *s, u32 len) {
    u32 base = 0;
    char u[5];
    while (base < len && s[base] != '.') base++;
    if (base < 3u || base > 4u) return 0;
    u[0] = k_toupper_ascii(s[0]);
    u[1] = k_toupper_ascii(s[1]);
    u[2] = k_toupper_ascii(s[2]);
    u[3] = (base == 4u) ? k_toupper_ascii(s[3]) : '\0';
    u[4] = '\0';
    if (base == 3u) {
        if (k_streq(u, "CON") || k_streq(u, "PRN") || k_streq(u, "AUX") || k_streq(u, "NUL"))
            return 1;
    } else {
        if ((u[0] == 'C' && u[1] == 'O' && u[2] == 'M' && u[3] >= '1' && u[3] <= '9') ||
            (u[0] == 'L' && u[1] == 'P' && u[2] == 'T' && u[3] >= '1' && u[3] <= '9'))
            return 1;
    }
    return 0;
}

static int utf8_decode_one(const u8 *s, u32 len, u32 *pos, u32 *out_cp) {
    u8 c;
    if (*pos >= len) return 0;
    c = s[(*pos)++];
    if (c < 0x80u) { *out_cp = c; return 1; }
    if ((c & 0xE0u) == 0xC0u && *pos < len && (s[*pos] & 0xC0u) == 0x80u) {
        u32 cp = ((u32)(c & 0x1Fu) << 6) | (u32)(s[(*pos)++] & 0x3Fu);
        if (cp < 0x80u) return 0;
        *out_cp = cp; return 1;
    }
    if ((c & 0xF0u) == 0xE0u && *pos + 1u < len &&
        (s[*pos] & 0xC0u) == 0x80u && (s[*pos + 1u] & 0xC0u) == 0x80u) {
        u32 cp = ((u32)(c & 0x0Fu) << 12) | ((u32)(s[*pos] & 0x3Fu) << 6) | (u32)(s[*pos + 1u] & 0x3Fu);
        *pos += 2u;
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return 0;
        *out_cp = cp; return 1;
    }
    if ((c & 0xF8u) == 0xF0u && *pos + 2u < len &&
        (s[*pos] & 0xC0u) == 0x80u && (s[*pos + 1u] & 0xC0u) == 0x80u && (s[*pos + 2u] & 0xC0u) == 0x80u) {
        u32 cp = ((u32)(c & 0x07u) << 18) | ((u32)(s[*pos] & 0x3Fu) << 12)
               | ((u32)(s[*pos + 1u] & 0x3Fu) << 6) | (u32)(s[*pos + 2u] & 0x3Fu);
        *pos += 3u;
        if (cp < 0x10000u || cp > 0x10FFFFu) return 0;
        *out_cp = cp; return 1;
    }
    return 0;
}

static u32 utf16_to_utf8(const u16 *src, u32 cwc, char *dst, u32 cap) {
    u32 i, o = 0;
    for (i = 0; i < cwc; i++) {
        u32 cp = src[i];
        if (cp < 0x80u) {
            if (o + 1u >= cap) break;
            dst[o++] = (char)cp;
        } else if (cp < 0x800u) {
            if (o + 2u >= cap) break;
            dst[o++] = (char)(0xC0u | (cp >> 6));
            dst[o++] = (char)(0x80u | (cp & 0x3Fu));
        } else {
            if (o + 3u >= cap) break;
            dst[o++] = (char)(0xE0u | (cp >> 12));
            dst[o++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[o++] = (char)(0x80u | (cp & 0x3Fu));
        }
    }
    if (cap) dst[o] = '\0';
    return o;
}

/* Deterministic Linux UTF-8 -> Win98 UTF-16 display name.
 * Plain CP1252/Windows-safe names pass through untouched!
 * Non-CP1252 / illegal / >220-char names become deterministic ~uXXXXXXXX_<prefix>.<ext>
 * matching portal_hostd.c's path translator bit-for-bit. */
static u32 linux_name_to_win16(const char *utf8, u32 len, u16 *out_w, u32 max_w) {
    static const char hx[] = "0123456789abcdef";
    u32 pos = 0, n = 0, i;
    int safe = 1;

    if (len == 0) { if (max_w) out_w[0] = 0; return 0; }
    if ((len == 1u && utf8[0] == '.') || (len == 2u && utf8[0] == '.' && utf8[1] == '.')) {
        for (i = 0; i < len && i + 1u < max_w; i++) out_w[i] = (u16)(u8)utf8[i];
        out_w[i] = 0;
        return i;
    }

    if (len > 220u || utf8[len - 1u] == '.' || utf8[len - 1u] == ' ' ||
        is_reserved_dos_name(utf8, len) ||
        (len >= 2u && utf8[0] == '~' && (utf8[1] == 'u' || utf8[1] == 'U'))) {
        safe = 0;
    }

    if (safe) {
        while (pos < len) {
            u32 cp = 0;
            if (!utf8_decode_one((const u8 *)utf8, len, &pos, &cp) || !cp_is_cp1252_win_safe(cp)) {
                safe = 0;
                break;
            }
            if (n + 1u >= max_w) { safe = 0; break; }
            out_w[n++] = (u16)cp;
        }
    }

    if (safe) {
        out_w[n] = 0;
        return n;
    }

    /* Generate collision-proof deterministic alias: ~uXXXXXXXX_<prefix>[.<ext>] */
    {
        u32 h = 2166136261UL;
        u32 dot = len;
        u32 o = 0, pcnt = 0;
        int has_ext = 0;

        for (i = 0; i < len; i++) {
            h ^= (u8)utf8[i];
            h *= 16777619UL;
            if (utf8[i] == '.') dot = i;
        }
        if (dot == 0 || dot == len - 1u) dot = len;
        if (dot < len && (len - dot - 1u) <= 12u) {
            has_ext = 1;
            for (i = dot + 1u; i < len; i++) {
                u8 c = (u8)utf8[i];
                if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                      (c >= '0' && c <= '9') || c == '-' || c == '_')) {
                    has_ext = 0;
                    break;
                }
            }
        }

        if (max_w < 16u) { if (max_w) out_w[0] = 0; return 0; }
        out_w[o++] = '~';
        out_w[o++] = 'u';
        for (i = 0; i < 8u; i++) {
            out_w[o++] = (u16)hx[(h >> (28u - i * 4u)) & 0xFu];
        }
        out_w[o++] = '_';

        for (i = 0; i < dot && pcnt < 16u && o + 16u < max_w; i++) {
            u8 c = (u8)utf8[i];
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                (c >= '0' && c <= '9') || c == '-' || c == '_') {
                out_w[o++] = (u16)c;
                pcnt++;
            } else if (c == ' ' && pcnt > 0 && out_w[o - 1u] != '_') {
                out_w[o++] = '_';
                pcnt++;
            }
        }
        if (pcnt == 0) {
            out_w[o++] = 'u'; out_w[o++] = 't'; out_w[o++] = 'f'; out_w[o++] = '8';
        }
        if (has_ext) {
            out_w[o++] = '.';
            for (i = dot + 1u; i < len && o + 1u < max_w; i++)
                out_w[o++] = (u16)(u8)utf8[i];
        }
        out_w[o] = 0;
        return o;
    }
}

/* DOS 8.3 short name helpers (same NT/VBoxSF style XXHHHH~1.EXT) */
static int is_dos_char(u16 wc) {
    static const char sp[] = "!#$%&'()-@^_`{}~";
    u32 i;
    if ((wc >= 'A' && wc <= 'Z') || (wc >= 'a' && wc <= 'z') || (wc >= '0' && wc <= '9'))
        return 1;
    for (i = 0; sp[i]; i++) if (wc == (u16)(u8)sp[i]) return 1;
    return 0;
}

static u32 win16_to_83(const u16 *pwc, u32 cwc, char *out) {
    u32 i, base = 0, ext = 0;
    int dot = 0;
    if (!cwc || cwc > 12u) return 0;
    for (i = 0; i < cwc; i++) {
        u16 wc = pwc[i];
        if (wc == '.') {
            if (dot || !i) return 0;
            dot = 1;
        } else if (!is_dos_char(wc)) return 0;
        else if (dot) ext++;
        else base++;
        if (wc >= 'a' && wc <= 'z') wc = (u16)(wc - 'a' + 'A');
        out[i] = (char)wc;
    }
    if (!base || base > 8u || ext > 3u || (dot && !ext)) return 0;
    out[cwc] = '\0';
    return cwc;
}

static u32 make_short_83(const u16 *pwc, u32 cwc, char *out, int *out_made) {
    static const char hx[] = "0123456789ABCDEF";
    u32 h = 2166136261UL, i, idot = cwc, o = 0, cext = 0;
    if (out_made) *out_made = 0;
    if ((cwc == 1u && pwc[0] == '.') || (cwc == 2u && pwc[0] == '.' && pwc[1] == '.')) {
        out[0] = '.';
        out[1] = (cwc == 2u) ? '.' : '\0';
        out[2] = '\0';
        return cwc;
    }
    i = win16_to_83(pwc, cwc, out);
    if (i) return i;

    for (i = 0; i < cwc; i++) {
        u16 wc = pwc[i];
        if (wc >= 'a' && wc <= 'z') wc = (u16)(wc - 'a' + 'A');
        h = (h ^ (wc & 0xFFu)) * 16777619UL;
        h = (h ^ (wc >> 8)) * 16777619UL;
        if (wc == '.') idot = i;
    }
    h = (h ^ (h >> 16)) & 0xFFFFu;
    if (idot == 0) idot = cwc;

    for (i = 0; i < idot && o < 2u; i++) {
        u16 wc = pwc[i];
        if (wc != ' ' && wc != '.') {
            if (wc >= 'a' && wc <= 'z') wc = (u16)(wc - 'a' + 'A');
            out[o++] = is_dos_char(wc) ? (char)wc : '_';
        }
    }
    while (o < 2u) out[o++] = '_';
    out[o++] = hx[(h >> 12) & 0xFu];
    out[o++] = hx[(h >> 8) & 0xFu];
    out[o++] = hx[(h >> 4) & 0xFu];
    out[o++] = hx[h & 0xFu];
    out[o++] = '~';
    out[o++] = '1';
    for (i = idot + 1u; i < cwc && cext < 3u; i++) {
        u16 wc = pwc[i];
        if (wc != ' ' && wc != '.') {
            if (!cext) out[o++] = '.';
            if (wc >= 'a' && wc <= 'z') wc = (u16)(wc - 'a' + 'A');
            out[o++] = is_dos_char(wc) ? (char)wc : '_';
            cext++;
        }
    }
    out[o] = '\0';
    if (out_made) *out_made = 1;
    return o;
}

static int is_83_alias_shape(const u16 *pwc, u32 cwc) {
    u32 i;
    if (cwc < 8u || cwc > 12u || (cwc > 8u && pwc[8] != '.') || pwc[6] != '~' || pwc[7] != '1')
        return 0;
    for (i = 2u; i < 6u; i++) {
        u16 c = pwc[i];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f')))
            return 0;
    }
    return 1;
}

static int win16_eq_nocase(const u16 *a, u32 alen, const u16 *b, u32 blen) {
    u32 i;
    if (alen != blen) return 0;
    for (i = 0; i < alen; i++) {
        u16 ca = a[i], cb = b[i];
        if (ca >= 'a' && ca <= 'z') ca = (u16)(ca - 'a' + 'A');
        if (cb >= 'a' && cb <= 'z') cb = (u16)(cb - 'a' + 'A');
        if (ca != cb) {
            u16 ua = ca, ub = cb;
            ifs_UniToUpper(&ua, &ca, 2u);
            ifs_UniToUpper(&ub, &cb, 2u);
            if (ua != ub) return 0;
        }
    }
    return 1;
}

static int win16_eq_ascii83(const u16 *w, u32 wlen, const char *s83, u32 slen) {
    u32 i;
    if (wlen != slen) return 0;
    for (i = 0; i < wlen; i++) {
        u16 c = w[i];
        if (c >= 'a' && c <= 'z') c = (u16)(c - 'a' + 'A');
        if (c != (u16)(u8)s83[i]) return 0;
    }
    return 1;
}

/* =========================================================================
 * Case-Insensitive / Alias-Aware Directory Lookup & Path Walking
 * ========================================================================= */
/* Scan directory `dir_fid` (depth 0 = root) for Win98 component `pwc[0..cwc-1]`.
 * On match, writes the EXACT real Linux UTF-8 entry name into `out_utf8`!
 * Returns 0 on match, LINUX_ENOENT if not found, or Linux errno. */
static u32 resolve_in_dir(u32 dir_fid, int is_root, const u16 *pwc, u32 cwc,
                          char *out_utf8, u32 out_cap, u16 *out_len) {
    u32 dfid = P9_NOFID, err;
    u64 cookie = 0;
    u8 *rbuf;
    int is_u_alias = (cwc >= 11u && pwc[0] == '~' && (pwc[1] == 'u' || pwc[1] == 'U'));
    int is_83_alias = is_83_alias_shape(pwc, cwc);

    /* Fast path: exact UTF-8 walk if not ~u alias and not 8.3 alias */
    if (!is_u_alias && !is_83_alias) {
        u32 ulen = utf16_to_utf8(pwc, cwc, out_utf8, out_cap);
        if (ulen > 0 && !(is_root && is_blocked_root_name(out_utf8, ulen))) {
            u32 tfid = P9_NOFID;
            if (p9_walk_one(dir_fid, out_utf8, (u16)ulen, &tfid) == 0) {
                p9_clunk(tfid);
                *out_len = (u16)ulen;
                return 0;
            }
        }
    }

    /* Slow path: scan directory with Treaddir (handles case-insensitivity,
     * lossless ~uXXXXXXXX aliases, and DOS 8.3 short names!) */
    err = p9_walk_clone(dir_fid, &dfid);
    if (err) return err;
    err = p9_lopen(dfid, P9_DOTL_RDONLY | P9_DOTL_DIRECTORY);
    if (err) { p9_clunk(dfid); return err; }

    rbuf = (u8 *)vmm_HeapAllocate(8192u, 0);
    if (!rbuf) { p9_clunk(dfid); return LINUX_ENOMEM; }

    for (;;) {
        u32 got = 0, off = 0;
        err = p9_readdir(dfid, cookie, rbuf, 8192u, &got);
        if (err || got == 0) break;
        while (off + 24u <= got) {
            u64 next_off;
            u16 nlen;
            const char *ename;
            u16 *win16 = g_fs.scr->res_win16;
            u32 wlen;

            off += 13u; /* qid */
            next_off = get_u64(rbuf, &off);
            (void)get_u8(rbuf, &off); /* type */
            nlen = get_u16(rbuf, &off);
            if (off + nlen > got) break;
            ename = (const char *)(rbuf + off);
            off += nlen;
            cookie = next_off;

            if (nlen == 0 || (nlen == 1u && ename[0] == '.') ||
                (nlen == 2u && ename[0] == '.' && ename[1] == '.'))
                continue;
            if (is_root && is_blocked_root_name(ename, nlen))
                continue;

            wlen = linux_name_to_win16(ename, nlen, win16, VIOFS_MAX_NAME_WCH);
            if (win16_eq_nocase(pwc, cwc, win16, wlen)) {
                if (nlen < out_cap) {
                    k_memcpy(out_utf8, ename, nlen);
                    out_utf8[nlen] = '\0';
                    *out_len = nlen;
                    vmm_HeapFree(rbuf, 0);
                    p9_clunk(dfid);
                    return 0;
                }
            }
            if (cwc <= 12u) {
                char s83[13];
                u32 slen = make_short_83(win16, wlen, s83, 0);
                if (win16_eq_ascii83(pwc, cwc, s83, slen)) {
                    if (nlen < out_cap) {
                        k_memcpy(out_utf8, ename, nlen);
                        out_utf8[nlen] = '\0';
                        *out_len = nlen;
                        vmm_HeapFree(rbuf, 0);
                        p9_clunk(dfid);
                        return 0;
                    }
                }
            }
        }
    }

    vmm_HeapFree(rbuf, 0);
    p9_clunk(dfid);
    return LINUX_ENOENT;
}

static u32 res_root_fid(const viofs_res_t *res) {
    return (res && res->root_fid != P9_NOFID) ? res->root_fid : P9_ROOT_FID;
}

static int res_is_home(const viofs_res_t *res) {
    return (!res || res->is_home_root) ? 1 : 0;
}

/* Walk an IFSMgr ParsedPath skipping the last `skip_last` components.
 * Returns a fresh walked fid in *out_fid (caller must p9_clunk!),
 * sets *out_is_root = 1 if walked result is the share root directory. */
static u32 walk_ppath(const viofs_res_t *res, const ifs_ppath_t *pp, u32 skip_last,
                      u32 *out_fid, int *out_is_root) {
    const u8 *end = (const u8 *)pp + pp->pp_totalLength;
    const ifs_pe_t *pe;
    u32 count = 0, i, cur_fid, err;
    int home_root = res_is_home(res);
    char *real_name = g_fs.scr->walk_name;
    u16 real_len = 0;

    for (pe = pp->pp_elements; (const u8 *)pe < end && pe->pe_length > 2u; pe = IFS_NEXT_PE(pe))
        count++;
    if (skip_last > count) skip_last = count;
    count -= skip_last;

    err = p9_walk_clone(res_root_fid(res), &cur_fid);
    if (err) return err;

    for (pe = pp->pp_elements, i = 0; i < count; pe = IFS_NEXT_PE(pe), i++) {
        u32 next_fid = P9_NOFID;
        u32 cwc = IFS_PE_CWC(pe);
        err = resolve_in_dir(cur_fid, (i == 0 && home_root), pe->pe_unichars, cwc,
                             real_name, VIOFS_MAX_NAME_UTF8, &real_len);
        if (err) {
            p9_clunk(cur_fid);
            /* Missing intermediate directory -> ENOTDIR (PATH_NOT_FOUND) if not final */
            return (i + 1u < count) ? LINUX_ENOTDIR : err;
        }
        err = p9_walk_one(cur_fid, real_name, real_len, &next_fid);
        p9_clunk(cur_fid);
        if (err) return (i + 1u < count) ? LINUX_ENOTDIR : err;
        cur_fid = next_fid;
    }

    *out_fid = cur_fid;
    if (out_is_root) *out_is_root = (count == 0);
    return 0;
}

/* Build desired creation name (preserving case via ir_uFName when available) */
static u32 build_new_utf8_name(const ifs_ppath_t *pp, u32 attr_flags, const u16 *ufname,
                               char *out_utf8, u32 cap) {
    const ifs_pe_t *last = IFS_LAST_PE(pp);
    u32 cwc = IFS_PE_CWC(last);
    const u16 *src = last->pe_unichars;

    if ((attr_flags & FILE_FLAG_KEEP_CASE) && ufname) {
        u32 ulen = 0;
        while (ufname[ulen]) ulen++;
        if (ulen == cwc) src = ufname;
    }
    return utf16_to_utf8(src, cwc, out_utf8, cap);
}

/* =========================================================================
 * User Buffer Page-Lock Helpers (Prevents Page-Fault Reentrancy Deadlock)
 * Returns 1 on success (*out_npages = locked page count, 0 if lock not needed),
 * or 0 if locking the user buffer failed (caller MUST abort before memcpy!).
 * ========================================================================= */
static int lock_io_buf(const ifs_ioreq_t *pir, u32 *out_npages) {
    u32 addr = (u32)pir->ir_data, first, npages;
    *out_npages = 0;
    if (!pir->ir_length) return 1;
    if (!addr || (addr + pir->ir_length) < addr) return 0;
    if (pir->ir_options & (R0_SWAPPER_CALL | R0_MM_READ_WRITE)) return 1;
    first = addr >> 12;
    npages = ((addr + pir->ir_length - 1u) >> 12) - first + 1u;
    if (!vmm_LinPageLock(first, npages, 0)) return 0;
    *out_npages = npages;
    return 1;
}

static void unlock_io_buf(const ifs_ioreq_t *pir, u32 npages) {
    if (npages) vmm_LinPageUnLock(((u32)pir->ir_data) >> 12, npages, 0);
}

/* =========================================================================
 * Forward Declarations & Function Tables
 * ========================================================================= */
static int __cdecl fs_bad(ifs_ioreq_t *pir) {
    pir->ir_error = IFS_ERR_INVALID_FUNCTION;
    return pir->ir_error;
}

static int __cdecl fs_delete(ifs_ioreq_t *pir);
static int __cdecl fs_dir(ifs_ioreq_t *pir);
static int __cdecl fs_attrib(ifs_ioreq_t *pir);
static int __cdecl fs_flush(ifs_ioreq_t *pir);
static int __cdecl fs_getdiskinfo(ifs_ioreq_t *pir);
static int __cdecl fs_open(ifs_ioreq_t *pir);
static int __cdecl fs_rename(ifs_ioreq_t *pir);
static int __cdecl fs_search(ifs_ioreq_t *pir);
static int __cdecl fs_query(ifs_ioreq_t *pir);
static int __cdecl fs_disconnect(ifs_ioreq_t *pir);
static int __cdecl fs_findopen(ifs_ioreq_t *pir);

static int __cdecl fh_read(ifs_ioreq_t *pir);
static int __cdecl fh_write(ifs_ioreq_t *pir);
static int __cdecl fh_seek(ifs_ioreq_t *pir);
static int __cdecl fh_close(ifs_ioreq_t *pir);
static int __cdecl fh_commit(ifs_ioreq_t *pir);
static int __cdecl fh_locks(ifs_ioreq_t *pir);
static int __cdecl fh_times(ifs_ioreq_t *pir);
static int __cdecl fh_enumhandle(ifs_ioreq_t *pir);

static int __cdecl ff_next(ifs_ioreq_t *pir);
static int __cdecl ff_close(ifs_ioreq_t *pir);

static ifs_volfunc_t g_volfuncs = {
    IFS_VERSION, IFS_REVISION, NUM_VOLFUNC,
    {
        fs_delete,          /* VFN_DELETE */
        fs_dir,             /* VFN_DIR */
        fs_attrib,          /* VFN_FILEATTRIB */
        fs_flush,           /* VFN_FLUSH */
        fs_getdiskinfo,     /* VFN_GETDISKINFO */
        fs_open,            /* VFN_OPEN */
        fs_rename,          /* VFN_RENAME */
        fs_search,          /* VFN_SEARCH */
        fs_query,           /* VFN_QUERY */
        fs_disconnect,      /* VFN_DISCONNECT */
        fs_bad,             /* VFN_UNCPIPEREQ */
        fs_bad,             /* VFN_IOCTL16DRIVE */
        fs_bad,             /* VFN_GETDISKPARMS */
        fs_findopen,        /* VFN_FINDOPEN */
        fs_bad              /* VFN_DASDIO */
    }
};

static const ifs_hndlmisc_t g_file_misc = {
    IFS_VERSION, IFS_REVISION, NUM_HNDLMISC,
    {
        fh_seek,            /* HM_SEEK */
        fh_close,           /* HM_CLOSE */
        fh_commit,          /* HM_COMMIT */
        fh_locks,           /* HM_FILELOCKS */
        fh_times,           /* HM_FILETIMES */
        fs_bad,             /* HM_PIPEREQUEST */
        fs_bad,             /* HM_HANDLEINFO */
        fh_enumhandle       /* HM_ENUMHANDLE */
    }
};

static const ifs_hndlmisc_t g_find_misc = {
    IFS_VERSION, IFS_REVISION, NUM_HNDLMISC,
    {
        fs_bad,             /* HM_SEEK */
        ff_close,           /* HM_CLOSE */
        fs_bad,             /* HM_COMMIT */
        fs_bad,             /* HM_FILELOCKS */
        fs_bad,             /* HM_FILETIMES */
        fs_bad,             /* HM_PIPEREQUEST */
        fs_bad,             /* HM_HANDLEINFO */
        fs_bad              /* HM_ENUMHANDLE */
    }
};

/* =========================================================================
 * FS_ConnectNetResource / FS_DisconnectResource / FS_QueryResourceInfo
 * ========================================================================= */
static int is_our_server(const ifs_pe_t *pe) {
    const u16 *pwc = pe->pe_unichars;
    u32 cwc = IFS_PE_CWC(pe), i;
    static const char srv[] = "VIOFS";
    if (cwc && *pwc == '\\') { pwc++; cwc--; }
    if (cwc != 5u) return 0;
    for (i = 0; i < 5u; i++) {
        u16 c = pwc[i];
        if (c >= 'a' && c <= 'z') c = (u16)(c - 'a' + 'A');
        if (c != (u16)(u8)srv[i]) return 0;
    }
    return 1;
}

static int share_name_eq_nocase(const u16 *a, u32 alen, const u16 *b, u32 blen) {
    u32 i;
    if (alen != blen) return 0;
    for (i = 0; i < alen; i++) {
        u16 ca = a[i], cb = b[i];
        if (ca >= 'a' && ca <= 'z') ca = (u16)(ca - 'a' + 'A');
        if (cb >= 'a' && cb <= 'z') cb = (u16)(cb - 'a' + 'A');
        if (ca != cb) return 0;
    }
    return 1;
}

static int share_is_drv_prefix(const u16 *pwc, u32 cwc) {
    static const char pfx[] = "DRV_";
    u32 i;
    if (cwc <= 4u) return 0;
    for (i = 0; i < 4u; i++) {
        u16 c = pwc[i];
        if (c >= 'a' && c <= 'z') c = (u16)(c - 'a' + 'A');
        if (c != (u16)(u8)pfx[i]) return 0;
    }
    return 1;
}

static int __cdecl viofs_net_connect(ifs_ioreq_t *pir) {
    ifs_ppath_t *pp = pir->ir_ppath;
    ifs_pe_t *pe_srv, *pe_shr;
    u32 cwc_shr;
    viofs_res_t *found = 0, *cur;

    if (!pp || IFS_IS_ROOT(pp)) {
        pir->ir_error = IFS_ERR_BAD_NETPATH;
        return pir->ir_error;
    }
    pe_srv = pp->pp_elements;
    pe_shr = IFS_NEXT_PE(pe_srv);
    if (!is_our_server(pe_srv) || (u8 *)pe_shr >= (u8 *)pp + pp->pp_totalLength) {
        pir->ir_error = IFS_ERR_BAD_NETPATH;
        return pir->ir_error;
    }
    if (pir->ir_flags != RESTYPE_DISK && pir->ir_flags != RESTYPE_WILD) {
        pir->ir_error = IFS_ERR_BAD_NET_NAME;
        return pir->ir_error;
    }
    cwc_shr = IFS_PE_CWC(pe_shr);
    if (!cwc_shr || cwc_shr > 63u) {
        pir->ir_error = IFS_ERR_BAD_NET_NAME;
        return pir->ir_error;
    }

    FS_LOCK();
    if (!g_fs.p9_ready && !p9_handshake()) {
        FS_UNLOCK();
        pir->ir_error = IFS_ERR_UNEXP_NET_ERR;
        return pir->ir_error;
    }
    for (cur = g_fs.res_list; cur; cur = cur->next) {
        if (share_name_eq_nocase(cur->wsz_name, cur->cwc_name, pe_shr->pe_unichars, cwc_shr)) {
            found = cur;
            break;
        }
    }
    if (!found) {
        viofs_res_t *res;
        u32 share_fid = P9_ROOT_FID;
        u8  is_home   = 1u;

        if (pir->ir_options & RESOPT_NO_CREATE) {
            FS_UNLOCK();
            pir->ir_error = IFS_ERR_BAD_NET_NAME;
            return pir->ir_error;
        }

        if (share_is_drv_prefix(pe_shr->pe_unichars, cwc_shr)) {
            /* \\VIOFS\DRV_<name> -> walked root fid under .win98-drives/<name> (hidden from L:\!) */
            char sub[64];
            u32 i, slen = 0, dir_fid = P9_NOFID, sub_fid = P9_NOFID, err;
            p9_attr_t attr;
            for (i = 4u; i < cwc_shr && slen + 1u < sizeof(sub); i++) {
                u16 c = pe_shr->pe_unichars[i];
                if (c < 0x20u || c > 0x7Eu || c == '/' || c == '\\') { slen = 0; break; }
                sub[slen++] = (char)c;
            }
            sub[slen] = '\0';
            if (slen == 0 || (slen == 1u && sub[0] == '.') ||
                (slen == 2u && sub[0] == '.' && sub[1] == '.')) {
                FS_UNLOCK();
                pir->ir_error = IFS_ERR_BAD_NET_NAME;
                return pir->ir_error;
            }
            err = p9_walk_one(P9_ROOT_FID, ".win98-drives", 13u, &dir_fid);
            if (!err) {
                err = p9_walk_one(dir_fid, sub, (u16)slen, &sub_fid);
                if (err) {
                    /* Win98 IFSMGR uppercases UNC share names (DRV_nvme0n1p1 -> DRV_NVME0N1P1);
                     * resolve case-insensitively inside .win98-drives against Linux ext4/tmpfs. */
                    char real_sub[64];
                    u16  real_len = 0;
                    if (resolve_in_dir(dir_fid, 0, pe_shr->pe_unichars + 4u, cwc_shr - 4u,
                                       real_sub, sizeof(real_sub), &real_len) == 0 && real_len > 0) {
                        err = p9_walk_one(dir_fid, real_sub, real_len, &sub_fid);
                    }
                }
                p9_clunk(dir_fid);
            }
            if (!err) {
                err = p9_getattr(sub_fid, &attr);
                if (!err && (attr.mode & P9_S_IFMT) != P9_S_IFDIR) err = LINUX_ENOTDIR;
            }
            if (err) {
                if (sub_fid != P9_NOFID) p9_clunk(sub_fid);
                FS_UNLOCK();
                pir->ir_error = IFS_ERR_BAD_NET_NAME;
                return pir->ir_error;
            }
            share_fid = sub_fid;
            is_home   = 0u;
        }

        res = (viofs_res_t *)vmm_HeapAllocate(sizeof(*res), HEAPZEROINIT);
        if (!res) {
            if (share_fid != P9_ROOT_FID && share_fid != P9_NOFID) p9_clunk(share_fid);
            FS_UNLOCK();
            pir->ir_error = IFS_ERR_NOT_ENOUGH_MEMORY;
            return pir->ir_error;
        }
        res->ifs_res      = pir->ir_fh;
        res->root_fid     = share_fid;
        res->is_home_root = is_home;
        res->cwc_name     = (u16)cwc_shr;
        k_memcpy(res->wsz_name, pe_shr->pe_unichars, cwc_shr * 2u);
        res->next         = g_fs.res_list;
        g_fs.res_list     = res;
        found             = res;
        if (is_home) {
            dbg_str("[viofs9] Connected \\\\VIOFS\\LINUX\r\n");
        } else {
            dbg_str("[viofs9] Connected host drive share \\\\VIOFS\\DRV_...\r\n");
        }
    } else {
        pir->ir_fh = found->ifs_res;
    }
    pir->ir_rh = found;
    FS_UNLOCK();

    pir->ir_length = 2u; /* ir_pathSkip = 2 (skip \\VIOFS and <share>) */
    pir->ir_aux1   = (u32)&g_volfuncs;
    if (pir->ir_flags == RESTYPE_WILD) pir->ir_flags = RESTYPE_DISK;
    pir->ir_error = 0;
    return 0;
}

static int __cdecl fs_disconnect(ifs_ioreq_t *pir) {
    viofs_res_t *res = (viofs_res_t *)pir->ir_rh;
    viofs_res_t **pp;
    FS_LOCK();
    for (pp = &g_fs.res_list; *pp; pp = &(*pp)->next) {
        if (*pp == res) {
            *pp = res->next;
            break;
        }
    }
    if (res && res->root_fid != P9_NOFID && res->root_fid != P9_ROOT_FID) {
        p9_clunk(res->root_fid);
        res->root_fid = P9_NOFID;
    }
    FS_UNLOCK();
    if (res) vmm_HeapFree(res, 0);
    pir->ir_error = 0;
    return 0;
}

static int __cdecl fs_query(ifs_ioreq_t *pir) {
    viofs_res_t *res = (viofs_res_t *)pir->ir_rh;
    if ((pir->ir_options == 0u || pir->ir_options == 1u) && !pir->ir_ppath) {
        if (pir->ir_options == 1u) {
            pir->ir_options = RESSTAT_OK;
            pir->ir_flags   = RESTYPE_DISK;
        }
        pir->ir_error = 0;
        return 0;
    }
    if (pir->ir_options == 0u || pir->ir_options == 1u) {
        static const char srv[] = "\\VIOFS";
        ifs_ppath_t *pp = pir->ir_ppath;
        ifs_pe_t *pe = pp->pp_elements;
        u32 i;
        pe->pe_length = (u16)(2u + 6u * 2u);
        for (i = 0; i < 6u; i++) pe->pe_unichars[i] = (u16)(u8)srv[i];
        pe = IFS_NEXT_PE(pe);
        pe->pe_length = (u16)(2u + (u32)res->cwc_name * 2u);
        k_memcpy(pe->pe_unichars, res->wsz_name, (u32)res->cwc_name * 2u);
        pp->pp_prefixLength = (u16)((u8 *)pe - (u8 *)pp);
        pe = IFS_NEXT_PE(pe);
        pp->pp_totalLength  = (u16)((u8 *)pe - (u8 *)pp);
        pe->pe_length = 0;
        if (pir->ir_options == 1u) {
            pir->ir_options = RESSTAT_OK;
            pir->ir_flags   = RESTYPE_DISK;
        }
        pir->ir_error = 0;
        return 0;
    }
    if (pir->ir_options == 2u) {
        static const char fsn[] = "VirtIO9";
        if (pir->ir_data && pir->ir_length >= sizeof(fsn))
            k_memcpy(pir->ir_data, fsn, sizeof(fsn));
        pir->ir_length  = (260UL << 16) | 255UL;
        pir->ir_options = (u16)(FS_CASE_IS_PRESERVED | FS_UNICODE_STORED_ON_DISK | FS_VOL_SUPPORTS_LONG_NAMES);
        pir->ir_pos     = 4096u;
        pir->ir_error   = 0;
        return 0;
    }
    pir->ir_error = IFS_ERR_INVALID_FUNCTION;
    return pir->ir_error;
}

/* =========================================================================
 * Volume Functions: GetDiskInfo, FileAttributes, Dir, Delete, Rename, Flush
 * ========================================================================= */
static int __cdecl fs_getdiskinfo(ifs_ioreq_t *pir) {
    viofs_res_t *res = (viofs_res_t *)pir->ir_rh;
    u32 bsize = 4096u, err;
    u64 blocks = 0, bavail = 0;
    u32 spc, maxc, c_lo, c_hi, f_lo, f_hi;
    u32 tot_b_lo, tot_b_hi, fr_b_lo, fr_b_hi;

    FS_LOCK();
    err = p9_statfs(res_root_fid(res), &bsize, &blocks, &bavail);
    FS_UNLOCK();
    if (err) {
        pir->ir_error = (s16)errno_to_dos(err);
        return pir->ir_error;
    }
    if (bsize < 512u || bsize > 65536u) bsize = 4096u;

    /* Compute bytes in 64-bit, then divide by (512 * spc) */
    u64_mul_u32(u64_lo(blocks), u64_hi(blocks), bsize, &tot_b_lo, &tot_b_hi);
    u64_mul_u32(u64_lo(bavail), u64_hi(bavail), bsize, &fr_b_lo, &fr_b_hi);

    if (pir->ir_options & 1u) {
        spc = bsize / 512u;
        if (!spc) spc = 1u;
        maxc = 0x7FFFFFFFUL;
    } else {
        spc = 64u; /* 32 KB clusters, caps at ~2 GB cleanly for legacy 16-bit callers */
        maxc = 0xFFFFUL;
    }
    for (;;) {
        u64_div_u32(tot_b_lo, tot_b_hi, 512u * spc, &c_lo, &c_hi);
        if ((c_hi == 0 && c_lo <= maxc) || spc >= 0x8000u || maxc == 0xFFFFUL)
            break;
        spc <<= 1;
    }
    u64_div_u32(fr_b_lo, fr_b_hi, 512u * spc, &f_lo, &f_hi);

    pir->ir_length  = 512u;
    pir->ir_options = (u16)spc; /* ir_sectors */
    pir->ir_pos     = (c_hi || c_lo > maxc) ? maxc : c_lo; /* ir_size */
    pir->ir_aux2    = (f_hi || f_lo > maxc) ? maxc : f_lo; /* ir_numfree */
    pir->ir_data    = 0;
    pir->ir_error   = 0;
    return 0;
}

static int __cdecl fs_flush(ifs_ioreq_t *pir) {
    pir->ir_error = 0;
    return 0;
}

static int __cdecl fs_attrib(ifs_ioreq_t *pir) {
    viofs_res_t *res = (viofs_res_t *)pir->ir_rh;
    u32 fid = P9_NOFID, err;
    p9_attr_t attr;
    int is_root = 0;
    u8 fl = pir->ir_flags;

    FS_LOCK();
    err = walk_ppath(res, pir->ir_ppath, 0, &fid, &is_root);
    if (err) {
        FS_UNLOCK();
        pir->ir_error = (s16)errno_to_dos(err);
        return pir->ir_error;
    }

    if (fl == SET_ATTRIBUTES || fl == SET_ATTRIB_MODIFY_DATETIME ||
        fl == SET_ATTRIB_LAST_ACCESS_DT || fl == SET_ATTRIB_CREATION_DT) {
        if (fl == SET_ATTRIBUTES) {
            err = p9_getattr(fid, &attr);
            if (!err) {
                if ((attr.mode & P9_S_IFMT) != P9_S_IFDIR) {
                    u32 new_mode = attr.mode & 07777u;
                    if (pir->ir_length & FA_READONLY) new_mode &= ~0222u;
                    else new_mode |= 0200u;
                    err = p9_setattr(fid, P9_SETATTR_MODE, new_mode, 0, 0, 0);
                } else if (!(pir->ir_length & FA_READONLY) && !(attr.mode & 0200u)) {
                    /* Windows Explorer sets DOS FA_READONLY on folders to trigger
                     * desktop.ini (e.g. Enable Thumbnail View / custom icons). Never
                     * strip POSIX write bits (0222) from Linux directories! */
                    err = p9_setattr(fid, P9_SETATTR_MODE, (attr.mode & 07777u) | 0200u, 0, 0, 0);
                }
            }
        } else if (fl == SET_ATTRIB_MODIFY_DATETIME) {
            u64 sec = dostime_to_unix_sec(pir->ir_aux2);
            if (sec) err = p9_setattr(fid, P9_SETATTR_MTIME | P9_SETATTR_MTIME_SET, 0, 0, 0, sec);
        } else if (fl == SET_ATTRIB_LAST_ACCESS_DT) {
            u64 sec = dostime_to_unix_sec(pir->ir_aux2);
            if (sec) err = p9_setattr(fid, P9_SETATTR_ATIME | P9_SETATTR_ATIME_SET, 0, 0, sec, 0);
        } else {
            err = 0; /* POSIX has no birth time setter */
        }
        p9_clunk(fid);
        FS_UNLOCK();
        pir->ir_error = (s16)errno_to_dos(err);
        return pir->ir_error;
    }

    err = p9_getattr(fid, &attr);
    p9_clunk(fid);
    FS_UNLOCK();
    if (err) {
        pir->ir_error = (s16)errno_to_dos(err);
        return pir->ir_error;
    }

    switch (fl) {
        case GET_ATTRIBUTES:
            pir->ir_length = mode_to_dos_attr(attr.mode, 0);
            if (is_root) pir->ir_length = FA_DIRECTORY;
            pir->ir_pos = (u32)attr.size;
            break;
        case GET_ATTRIB_COMP_FILESIZE:
            pir->ir_pos = (u32)attr.size;
            break;
        case GET_ATTRIB_MODIFY_DATETIME:
            pir->ir_aux2 = unix_sec_to_dostime(attr.mtime_sec);
            break;
        case GET_ATTRIB_LAST_ACCESS_DT:
            pir->ir_aux2 = unix_sec_to_dostime(attr.atime_sec);
            break;
        case GET_ATTRIB_CREATION_DT:
            pir->ir_aux2 = unix_sec_to_dostime(attr.ctime_sec ? attr.ctime_sec : attr.mtime_sec);
            pir->ir_options = 0;
            break;
        case GET_ATTRIB_FIRST_CLUST:
            pir->ir_pos = 0;
            break;
        default:
            pir->ir_error = IFS_ERR_INVALID_FUNCTION;
            return pir->ir_error;
    }
    pir->ir_error = 0;
    return 0;
}

static int query_83_or_long_path(ifs_ioreq_t *pir, int want_short) {
    viofs_res_t *res = (viofs_res_t *)pir->ir_rh;
    int home_root = res_is_home(res);
    const ifs_ppath_t *in_pp = pir->ir_ppath;
    ifs_ppath_t *out_pp = (ifs_ppath_t *)pir->ir_aux1;
    const u8 *end = (const u8 *)in_pp + in_pp->pp_totalLength;
    const ifs_pe_t *pe;
    u8 *op = (u8 *)out_pp->pp_elements;
    u16 last_off = 4u;
    u32 cur_fid = P9_NOFID, err, depth = 0;
    char *real_name = g_fs.scr->walk_name;
    u16 real_len = 0;

    err = p9_walk_clone(res_root_fid(res), &cur_fid);
    if (err) return errno_to_dos(err);

    for (pe = in_pp->pp_elements; (const u8 *)pe < end && pe->pe_length > 2u; pe = IFS_NEXT_PE(pe), depth++) {
        u32 next_fid = P9_NOFID;
        u16 *win16 = g_fs.scr->find_win16;
        u32 wlen, out_wlen, k;
        char s83[13];

        err = resolve_in_dir(cur_fid, (depth == 0 && home_root), pe->pe_unichars, IFS_PE_CWC(pe),
                             real_name, VIOFS_MAX_NAME_UTF8, &real_len);
        if (err) { p9_clunk(cur_fid); return IFS_ERR_PATH_NOT_FOUND; }
        err = p9_walk_one(cur_fid, real_name, real_len, &next_fid);
        p9_clunk(cur_fid);
        if (err) return IFS_ERR_PATH_NOT_FOUND;
        cur_fid = next_fid;

        wlen = linux_name_to_win16(real_name, real_len, win16, VIOFS_MAX_NAME_WCH);
        if (want_short) {
            out_wlen = make_short_83(win16, wlen, s83, 0);
            for (k = 0; k < out_wlen; k++) win16[k] = (u16)(u8)s83[k];
        } else {
            out_wlen = wlen;
        }
        if ((u32)(op - (u8 *)out_pp) + 2u + out_wlen * 2u + 2u > 520u) {
            p9_clunk(cur_fid);
            k_memcpy(out_pp, in_pp, IFS_PATH_SIZE(in_pp));
            return 0;
        }
        last_off = (u16)(op - (u8 *)out_pp);
        *(u16 *)op = (u16)(2u + out_wlen * 2u);
        k_memcpy(op + 2u, win16, out_wlen * 2u);
        op += 2u + out_wlen * 2u;
    }
    p9_clunk(cur_fid);
    out_pp->pp_totalLength  = (u16)(op - (u8 *)out_pp);
    out_pp->pp_prefixLength = last_off;
    *(u16 *)op = 0;
    return 0;
}

static int __cdecl fs_dir(ifs_ioreq_t *pir) {
    viofs_res_t *res = (viofs_res_t *)pir->ir_rh;
    int home_root = res_is_home(res);
    u32 fid = P9_NOFID, err;
    int is_root = 0;
    char name[VIOFS_MAX_NAME_UTF8];
    u16 nlen = 0;

    FS_LOCK();
    switch (pir->ir_flags) {
        case CHECK_DIR: {
            p9_attr_t attr;
            if (IFS_IS_ROOT(pir->ir_ppath)) { FS_UNLOCK(); pir->ir_error = 0; return 0; }
            err = walk_ppath(res, pir->ir_ppath, 0, &fid, &is_root);
            if (!err) {
                err = p9_getattr(fid, &attr);
                p9_clunk(fid);
                if (!err && (attr.mode & P9_S_IFMT) != P9_S_IFDIR) err = LINUX_ENOTDIR;
            }
            FS_UNLOCK();
            pir->ir_error = (s16)(err == LINUX_ENOENT ? IFS_ERR_PATH_NOT_FOUND : errno_to_dos(err));
            return pir->ir_error;
        }

        case QUERY83_DIR:
        case QUERYLONG_DIR: {
            int r = query_83_or_long_path(pir, pir->ir_flags == QUERY83_DIR);
            FS_UNLOCK();
            pir->ir_error = (s16)r;
            return r;
        }

        case CREATE_DIR: {
            if (IFS_IS_ROOT(pir->ir_ppath)) { FS_UNLOCK(); pir->ir_error = IFS_ERR_ACCESS_DENIED; return pir->ir_error; }
            err = walk_ppath(res, pir->ir_ppath, 1u, &fid, &is_root);
            if (err) {
                FS_UNLOCK();
                pir->ir_error = (s16)(err == LINUX_ENOENT ? IFS_ERR_PATH_NOT_FOUND : errno_to_dos(err));
                return pir->ir_error;
            }
            /* Check if case-insensitive / alias entry already exists */
            if (resolve_in_dir(fid, is_root && home_root, IFS_LAST_PE(pir->ir_ppath)->pe_unichars,
                               IFS_PE_CWC(IFS_LAST_PE(pir->ir_ppath)), name, sizeof(name), &nlen) == 0) {
                p9_clunk(fid);
                FS_UNLOCK();
                pir->ir_error = IFS_ERR_ACCESS_DENIED;
                return pir->ir_error;
            }
            nlen = (u16)build_new_utf8_name(pir->ir_ppath, pir->ir_length, (const u16 *)pir->ir_aux2,
                                            name, sizeof(name));
            if (nlen == 0 || (is_root && home_root && is_blocked_root_name(name, nlen))) {
                p9_clunk(fid);
                FS_UNLOCK();
                pir->ir_error = IFS_ERR_ACCESS_DENIED;
                return pir->ir_error;
            }
            err = p9_mkdir(fid, name, nlen, 0755u);
            p9_clunk(fid);
            FS_UNLOCK();
            pir->ir_error = (s16)(err == LINUX_EEXIST ? IFS_ERR_ACCESS_DENIED : errno_to_dos(err));
            return pir->ir_error;
        }

        case DELETE_DIR: {
            if (IFS_IS_ROOT(pir->ir_ppath)) { FS_UNLOCK(); pir->ir_error = IFS_ERR_ACCESS_DENIED; return pir->ir_error; }
            err = walk_ppath(res, pir->ir_ppath, 1u, &fid, &is_root);
            if (err) {
                FS_UNLOCK();
                pir->ir_error = (s16)(err == LINUX_ENOENT ? IFS_ERR_PATH_NOT_FOUND : errno_to_dos(err));
                return pir->ir_error;
            }
            err = resolve_in_dir(fid, is_root && home_root, IFS_LAST_PE(pir->ir_ppath)->pe_unichars,
                                 IFS_PE_CWC(IFS_LAST_PE(pir->ir_ppath)), name, sizeof(name), &nlen);
            if (!err) err = p9_unlinkat(fid, name, nlen, P9_AT_REMOVEDIR);
            p9_clunk(fid);
            FS_UNLOCK();
            pir->ir_error = (s16)(err == LINUX_ENOTEMPTY ? IFS_ERR_ACCESS_DENIED : errno_to_dos(err));
            return pir->ir_error;
        }

        default:
            FS_UNLOCK();
            pir->ir_error = IFS_ERR_INVALID_FUNCTION;
            return pir->ir_error;
    }
}

static int __cdecl fs_delete(ifs_ioreq_t *pir) {
    u32 pfid = P9_NOFID, tfid = P9_NOFID, err;
    int is_root = 0;
    char name[VIOFS_MAX_NAME_UTF8];
    u16 nlen = 0;
    p9_attr_t attr;

    if (pir->ir_length & FILE_FLAG_WILDCARDS) {
        pir->ir_error = IFS_ERR_INVALID_FUNCTION;
        return pir->ir_error;
    }
    if (!pir->ir_ppath || IFS_IS_ROOT(pir->ir_ppath)) {
        pir->ir_error = IFS_ERR_ACCESS_DENIED;
        return pir->ir_error;
    }

    FS_LOCK();
    err = walk_ppath((viofs_res_t *)pir->ir_rh, pir->ir_ppath, 1u, &pfid, &is_root);
    if (!err) {
        err = resolve_in_dir(pfid, is_root && res_is_home((viofs_res_t *)pir->ir_rh),
                             IFS_LAST_PE(pir->ir_ppath)->pe_unichars,
                             IFS_PE_CWC(IFS_LAST_PE(pir->ir_ppath)), name, sizeof(name), &nlen);
    }
    if (!err) {
        err = p9_walk_one(pfid, name, nlen, &tfid);
        if (!err) {
            err = p9_getattr(tfid, &attr);
            p9_clunk(tfid);
            if (!err && ((attr.mode & P9_S_IFMT) == P9_S_IFDIR || !(attr.mode & P9_S_IWUSR)))
                err = LINUX_EACCES;
        }
    }
    if (!err) err = p9_unlinkat(pfid, name, nlen, 0u);
    if (pfid != P9_NOFID) p9_clunk(pfid);
    FS_UNLOCK();

    pir->ir_error = (s16)errno_to_dos(err);
    return pir->ir_error;
}

static int __cdecl fs_rename(ifs_ioreq_t *pir) {
    const ifs_ppath_t *pp_src = pir->ir_ppath;
    const ifs_ppath_t *pp_dst = (const ifs_ppath_t *)pir->ir_aux1;
    u32 spfid = P9_NOFID, dpfid = P9_NOFID, err;
    int s_root = 0, d_root = 0;
    char *sname = g_fs.scr->sname;
    char *dname = g_fs.scr->dname;
    char *exist = g_fs.scr->exist;
    u16 slen = 0, dlen = 0, elen = 0;

    if ((pir->ir_length & FILE_FLAG_WILDCARDS) || (pir->ir_pos & FILE_FLAG_WILDCARDS)) {
        pir->ir_error = IFS_ERR_INVALID_FUNCTION;
        return pir->ir_error;
    }
    if (!pp_src || !pp_dst || IFS_IS_ROOT(pp_src) || IFS_IS_ROOT(pp_dst)) {
        pir->ir_error = IFS_ERR_ACCESS_DENIED;
        return pir->ir_error;
    }

    FS_LOCK();
    {
        viofs_res_t *res = (viofs_res_t *)pir->ir_rh;
        int home_root = res_is_home(res);
        err = walk_ppath(res, pp_src, 1u, &spfid, &s_root);
        if (!err) {
            err = resolve_in_dir(spfid, s_root && home_root, IFS_LAST_PE(pp_src)->pe_unichars,
                                 IFS_PE_CWC(IFS_LAST_PE(pp_src)), sname, VIOFS_MAX_NAME_UTF8, &slen);
        }
        if (!err) {
            err = walk_ppath(res, pp_dst, 1u, &dpfid, &d_root);
        }
        if (!err) {
            dlen = (u16)build_new_utf8_name(pp_dst, pir->ir_pos, (const u16 *)pir->ir_aux2, dname, VIOFS_MAX_NAME_UTF8);
            if (dlen == 0 || (d_root && home_root && is_blocked_root_name(dname, dlen))) {
                err = LINUX_EACCES;
            } else if (resolve_in_dir(dpfid, d_root && home_root, IFS_LAST_PE(pp_dst)->pe_unichars,
                                      IFS_PE_CWC(IFS_LAST_PE(pp_dst)), exist, VIOFS_MAX_NAME_UTF8, &elen) == 0) {
                /* Allow in-place case-only rename of the exact same entry */
                if (!(s_root == d_root && elen == slen && k_streq(exist, sname)))
                    err = LINUX_EEXIST;
            }
        }
    }
    if (!err) err = p9_renameat(spfid, sname, slen, dpfid, dname, dlen);
    if (spfid != P9_NOFID) p9_clunk(spfid);
    if (dpfid != P9_NOFID) p9_clunk(dpfid);
    FS_UNLOCK();

    pir->ir_error = (s16)errno_to_dos(err);
    return pir->ir_error;
}

/* =========================================================================
 * Open File & Handle Functions
 * ========================================================================= */
static int __cdecl fs_open(ifs_ioreq_t *pir) {
    u32 acc = pir->ir_flags & ACCESS_MODE_MASK;
    u32 act = pir->ir_options & ACTION_MASK;
    u32 pfid = P9_NOFID, ffid = P9_NOFID, err;
    int is_root = 0, existed = 0;
    char *name = g_fs.scr->sname;
    u16 nlen = 0;
    u32 open_flags;
    p9_attr_t attr;
    viofs_file_t *vf;
    ifs_hfunc_t *hf;
    u16 ret_act = ACTION_OPENED;
    u8 dos_attr = 0;

    if (!pir->ir_ppath || IFS_IS_ROOT(pir->ir_ppath) || (pir->ir_length & FA_LABEL)) {
        pir->ir_error = IFS_ERR_ACCESS_DENIED;
        return pir->ir_error;
    }

    vf = (viofs_file_t *)vmm_HeapAllocate(sizeof(*vf), HEAPZEROINIT);
    if (vf) vf->ppath = (ifs_ppath_t *)vmm_HeapAllocate(IFS_PATH_SIZE(pir->ir_ppath), 0);
    if (!vf || !vf->ppath) {
        if (vf) vmm_HeapFree(vf, 0);
        pir->ir_error = IFS_ERR_NOT_ENOUGH_MEMORY;
        return pir->ir_error;
    }
    k_memcpy(vf->ppath, pir->ir_ppath, IFS_PATH_SIZE(pir->ir_ppath));

    if (acc == ACCESS_WRITEONLY) open_flags = P9_DOTL_WRONLY;
    else if (acc == ACCESS_READWRITE) open_flags = P9_DOTL_RDWR;
    else open_flags = P9_DOTL_RDONLY;

    FS_LOCK();
    {
        viofs_res_t *res = (viofs_res_t *)pir->ir_rh;
        int home_root = res_is_home(res);
        err = walk_ppath(res, pir->ir_ppath, 1u, &pfid, &is_root);
        if (!err) {
            /* Resolve existing entry first (supports lossless ~uXXXXXXXX round-trip edits!) */
            if (resolve_in_dir(pfid, is_root && home_root, IFS_LAST_PE(pir->ir_ppath)->pe_unichars,
                               IFS_PE_CWC(IFS_LAST_PE(pir->ir_ppath)), name, VIOFS_MAX_NAME_UTF8, &nlen) == 0) {
                existed = 1;
            } else {
                existed = 0;
            }

            if (existed) {
                if (!(act & (ACTION_EXISTS_OPEN | ACTION_TRUNCATE))) {
                    err = LINUX_EEXIST;
                } else {
                    err = p9_walk_one(pfid, name, nlen, &ffid);
                    if (!err) {
                        err = p9_getattr(ffid, &attr);
                        if (!err && (attr.mode & P9_S_IFMT) == P9_S_IFDIR)
                            err = LINUX_EISDIR;
                    }
                    if (!err) {
                        u32 of = open_flags;
                        if (act & ACTION_TRUNCATE) of |= P9_DOTL_TRUNC;
                        err = p9_lopen(ffid, of);
                    }
                    if (!err && (act & ACTION_TRUNCATE)) {
                        (void)p9_getattr(ffid, &attr);
                    }
                    ret_act = (act & ACTION_TRUNCATE) ? ACTION_REPLACED : ACTION_OPENED;
                }
            } else {
                if (!(act & ACTION_NEXISTS_CREATE)) {
                    err = LINUX_ENOENT;
                } else {
                    nlen = (u16)build_new_utf8_name(pir->ir_ppath, pir->ir_length,
                                                    (const u16 *)pir->ir_aux2, name, VIOFS_MAX_NAME_UTF8);
                    if (nlen == 0 || (is_root && home_root && is_blocked_root_name(name, nlen))) {
                        err = LINUX_EACCES;
                    } else {
                        u32 mode = (pir->ir_length & FA_READONLY) ? 0444u : 0644u;
                        /* Tlcreate consumes pfid -> becomes the open file fid! */
                        err = p9_lcreate(pfid, name, nlen, open_flags | P9_DOTL_CREAT, mode);
                        if (!err) {
                            ffid = pfid;
                            pfid = P9_NOFID;
                            (void)p9_getattr(ffid, &attr);
                        }
                        ret_act = ACTION_CREATED;
                    }
                }
            }
        }
    }
    if (pfid != P9_NOFID) p9_clunk(pfid);
    if (!err) dos_attr = mode_to_dos_attr(attr.mode, name);
    if (err && ffid != P9_NOFID) { p9_clunk(ffid); ffid = P9_NOFID; }
    FS_UNLOCK();

    if (err) {
        vmm_HeapFree(vf->ppath, 0);
        vmm_HeapFree(vf, 0);
        pir->ir_error = (s16)errno_to_dos(err);
        return pir->ir_error;
    }

    vf->fid    = ffid;
    vf->access = (u8)acc;
    vf->is_dir = 0;

    hf = (ifs_hfunc_t *)pir->ir_aux1;
    pir->ir_fh      = vf;
    hf->hf_read     = fh_read;
    hf->hf_write    = fh_write;
    hf->hf_misc     = &g_file_misc;
    pir->ir_options = ret_act;
    pir->ir_pos     = (u32)attr.size; /* ir_size */
    pir->ir_length  = dos_attr;
    pir->ir_aux2    = unix_sec_to_dostime(attr.mtime_sec);
    pir->ir_error   = 0;
    return 0;
}

static int __cdecl fh_read(ifs_ioreq_t *pir) {
    viofs_file_t *vf = (viofs_file_t *)pir->ir_fh;
    u8 *dst = pir->ir_data;
    u32 left = pir->ir_length, done = 0, err = 0, lk = 0;
    if (!lock_io_buf(pir, &lk)) {
        pir->ir_length = 0;
        pir->ir_error = IFS_ERR_ACCESS_DENIED;
        return pir->ir_error;
    }

    FS_LOCK();
    while (left > 0) {
        u32 chunk = left > VIOFS_MAX_IO ? VIOFS_MAX_IO : left;
        u32 got = 0;
        err = p9_read(vf->fid, (u64)(pir->ir_pos + done), dst + done, chunk, &got);
        if (err) break;
        done += got;
        left -= got;
        if (got < chunk) break;
    }
    FS_UNLOCK();
    unlock_io_buf(pir, lk);

    if (err && done == 0) {
        pir->ir_length = 0;
        pir->ir_error = (s16)errno_to_dos(err);
        return pir->ir_error;
    }
    pir->ir_length = done;
    pir->ir_pos   += done;
    pir->ir_error  = 0;
    return 0;
}

static int __cdecl fh_write(ifs_ioreq_t *pir) {
    viofs_file_t *vf = (viofs_file_t *)pir->ir_fh;
    const u8 *src = pir->ir_data;
    u32 left = pir->ir_length, done = 0, err = 0, lk = 0;
    if (!lock_io_buf(pir, &lk)) {
        pir->ir_length = 0;
        pir->ir_error = IFS_ERR_ACCESS_DENIED;
        return pir->ir_error;
    }

    FS_LOCK();
    if (left == 0) {
        /* Win98 0-byte write sets EOF to ir_pos */
        err = p9_setattr(vf->fid, P9_SETATTR_SIZE, 0, (u64)pir->ir_pos, 0, 0);
        FS_UNLOCK();
        unlock_io_buf(pir, lk);
        pir->ir_error = (s16)errno_to_dos(err);
        return pir->ir_error;
    }
    while (left > 0) {
        u32 chunk = left > VIOFS_MAX_IO ? VIOFS_MAX_IO : left;
        u32 put = 0;
        err = p9_write(vf->fid, (u64)(pir->ir_pos + done), src + done, chunk, &put);
        if (err) break;
        done += put;
        left -= put;
        if (put < chunk) break;
    }
    FS_UNLOCK();
    unlock_io_buf(pir, lk);

    if (err && done == 0) {
        pir->ir_length = 0;
        pir->ir_error = (s16)errno_to_dos(err);
        return pir->ir_error;
    }
    pir->ir_length = done;
    pir->ir_pos   += done;
    pir->ir_error  = 0;
    return 0;
}

static int __cdecl fh_seek(ifs_ioreq_t *pir) {
    viofs_file_t *vf = (viofs_file_t *)pir->ir_fh;
    p9_attr_t attr;
    u32 err;
    s32 disp;
    u64 new_pos;

    if (pir->ir_flags != IFS_FILE_END) {
        pir->ir_error = 0;
        return 0;
    }
    FS_LOCK();
    err = p9_getattr(vf->fid, &attr);
    FS_UNLOCK();
    if (err) {
        pir->ir_error = (s16)errno_to_dos(err);
        return pir->ir_error;
    }
    disp = (s32)pir->ir_pos;
    if (disp < 0 && (u64)(u32)(-disp) > attr.size) {
        pir->ir_error = IFS_ERR_NEGATIVE_SEEK;
        return pir->ir_error;
    }
    new_pos = (disp < 0) ? (attr.size - (u64)(u32)(-disp)) : (attr.size + (u64)(u32)disp);
    if (u64_hi(new_pos) != 0) {
        pir->ir_error = IFS_ERR_INVALID_PARAMETER;
        return pir->ir_error;
    }
    pir->ir_pos   = (u32)new_pos;
    pir->ir_error = 0;
    return 0;
}

static int __cdecl fh_close(ifs_ioreq_t *pir) {
    viofs_file_t *vf = (viofs_file_t *)pir->ir_fh;
    if (pir->ir_flags == CLOSE_FINAL && vf) {
        FS_LOCK();
        p9_clunk(vf->fid);
        FS_UNLOCK();
        if (vf->ppath) vmm_HeapFree(vf->ppath, 0);
        vmm_HeapFree(vf, 0);
    }
    pir->ir_pos   = 0;
    pir->ir_error = 0;
    return 0;
}

static int __cdecl fh_commit(ifs_ioreq_t *pir) {
    viofs_file_t *vf = (viofs_file_t *)pir->ir_fh;
    u32 err;
    FS_LOCK();
    err = p9_fsync(vf->fid);
    FS_UNLOCK();
    if (err == LINUX_EINVAL || err == LINUX_EACCES || err == LINUX_EBADF) err = 0;
    pir->ir_error = (s16)errno_to_dos(err);
    return pir->ir_error;
}

static int __cdecl fh_locks(ifs_ioreq_t *pir) {
    if (pir->ir_flags != LOCK_REGION && pir->ir_flags != UNLOCK_REGION) {
        pir->ir_error = IFS_ERR_INVALID_FUNCTION;
        return pir->ir_error;
    }
    pir->ir_error = 0;
    return 0;
}

static int __cdecl fh_times(ifs_ioreq_t *pir) {
    viofs_file_t *vf = (viofs_file_t *)pir->ir_fh;
    p9_attr_t attr;
    u32 err = 0;
    u8 fl = pir->ir_flags;

    FS_LOCK();
    if (fl == SET_MODIFY_DATETIME || fl == SET_LAST_ACCESS_DATETIME || fl == SET_CREATION_DATETIME) {
        u64 sec = dostime_to_unix_sec(pir->ir_aux2);
        if (fl == SET_MODIFY_DATETIME && sec)
            err = p9_setattr(vf->fid, P9_SETATTR_MTIME | P9_SETATTR_MTIME_SET, 0, 0, 0, sec);
        else if (fl == SET_LAST_ACCESS_DATETIME && sec)
            err = p9_setattr(vf->fid, P9_SETATTR_ATIME | P9_SETATTR_ATIME_SET, 0, 0, sec, 0);
        FS_UNLOCK();
        pir->ir_error = (s16)errno_to_dos(err);
        return pir->ir_error;
    }
    err = p9_getattr(vf->fid, &attr);
    FS_UNLOCK();
    if (err) {
        pir->ir_error = (s16)errno_to_dos(err);
        return pir->ir_error;
    }
    if (fl == GET_MODIFY_DATETIME)
        pir->ir_aux2 = unix_sec_to_dostime(attr.mtime_sec);
    else if (fl == GET_LAST_ACCESS_DATETIME)
        pir->ir_aux2 = unix_sec_to_dostime(attr.atime_sec);
    else if (fl == GET_CREATION_DATETIME) {
        pir->ir_aux2 = unix_sec_to_dostime(attr.ctime_sec ? attr.ctime_sec : attr.mtime_sec);
        pir->ir_options = 0;
    } else {
        pir->ir_error = IFS_ERR_INVALID_FUNCTION;
        return pir->ir_error;
    }
    pir->ir_error = 0;
    return 0;
}

static int __cdecl fh_enumhandle(ifs_ioreq_t *pir) {
    viofs_file_t *vf = (viofs_file_t *)pir->ir_fh;
    if (pir->ir_flags == ENUMH_GETFILEINFO) {
        ifs_bhfi_t *bhfi = (ifs_bhfi_t *)pir->ir_data;
        p9_attr_t attr;
        u32 err;
        FS_LOCK();
        err = p9_getattr(vf->fid, &attr);
        FS_UNLOCK();
        if (err) {
            pir->ir_error = (s16)errno_to_dos(err);
            return pir->ir_error;
        }
        bhfi->dwFileAttributes = mode_to_dos_attr(attr.mode, 0);
        unix_sec_to_filetime(attr.ctime_sec ? attr.ctime_sec : attr.mtime_sec, &bhfi->ftCreationTime);
        unix_sec_to_filetime(attr.atime_sec, &bhfi->ftLastAccessTime);
        unix_sec_to_filetime(attr.mtime_sec, &bhfi->ftLastWriteTime);
        bhfi->dwVolumeSerialNumber = VIOFS_VOLUME_SERIAL;
        bhfi->nFileSizeHigh        = u64_hi(attr.size);
        bhfi->nFileSizeLow         = u64_lo(attr.size);
        bhfi->nNumberOfLinks       = (u32)(attr.nlink ? attr.nlink : 1u);
        bhfi->nFileIndexHigh       = u64_hi(attr.ino);
        bhfi->nFileIndexLow        = u64_lo(attr.ino);
        pir->ir_error = 0;
        return 0;
    }
    if (pir->ir_flags == ENUMH_GETFILENAME) {
        k_memcpy(pir->ir_ppath, vf->ppath, IFS_PATH_SIZE(vf->ppath));
        pir->ir_error = 0;
        return 0;
    }
    pir->ir_error = IFS_ERR_INVALID_FUNCTION;
    return pir->ir_error;
}

/* =========================================================================
 * Directory Enumeration: Win32 FindFirstFile / FindNextFile & DOS INT 21h 4Eh
 * ========================================================================= */
static int attr_matches(u32 search_attr, u8 entry_attr) {
    u8 special = (u8)(FA_HIDDEN | FA_SYSTEM | FA_DIRECTORY);
    if ((entry_attr & special) & (u8)(~(search_attr & 0xFFu)))
        return 0;
    if ((((search_attr & ((u32)entry_attr << 8)) ^ search_attr) & FA_MUSTMATCH_MASK) != 0)
        return 0;
    return 1;
}

/* Pull next raw entry name from buffered Treaddir (called under FS_LOCK) */
static int dir_stream_next(u32 dir_fid, u8 is_root, u8 *eof, u64 *cookie,
                           u8 **buf_ptr, u32 *buf_len, u32 *buf_off,
                           char *out_name, u16 *out_nlen) {
    for (;;) {
        u32 off;
        u64 next_off;
        u16 nlen;
        const char *ename;
        u32 err;

        if (*buf_off >= *buf_len) {
            u32 got = 0;
            if (*eof) return 0;
            if (!*buf_ptr) {
                *buf_ptr = (u8 *)vmm_HeapAllocate(8192u, 0);
                if (!*buf_ptr) { *eof = 1; return 0; }
            }
            err = p9_readdir(dir_fid, *cookie, *buf_ptr, 8192u, &got);
            if (err || got == 0) {
                *eof = 1;
                return 0;
            }
            *buf_len = got;
            *buf_off = 0;
        }

        off = *buf_off;
        if (off + 24u > *buf_len) { *buf_off = *buf_len; continue; }
        off += 13u; /* qid */
        next_off = get_u64(*buf_ptr, &off);
        (void)get_u8(*buf_ptr, &off); /* d_type */
        nlen = get_u16(*buf_ptr, &off);
        if (off + nlen > *buf_len) { *buf_off = *buf_len; continue; }
        ename = (const char *)(*buf_ptr + off);
        off += nlen;
        *buf_off = off;
        *cookie = next_off;

        if (nlen == 0 || nlen >= VIOFS_MAX_NAME_UTF8) continue;
        if ((nlen == 1u && ename[0] == '.') || (nlen == 2u && ename[0] == '.' && ename[1] == '.'))
            continue;
        if (is_root && is_blocked_root_name(ename, nlen))
            continue;

        k_memcpy(out_name, ename, nlen);
        out_name[nlen] = '\0';
        *out_nlen = nlen;
        return 1;
    }
}

/* Note: In 9P2000.L, Twalk MUST NOT be called on a fid that already had Tlopen called!
 * So each find handle stores BOTH `open_fid` (for Treaddir) and `walk_fid` (unopened, for Twalk+Tgetattr)! */
typedef struct viofs_find2 {
    u32  open_fid;
    u32  walk_fid;
    u64  cookie;
    u32  attr_mask;
    u8   is_root;
    u8   filter_root;
    u8   eof;
    u8   dot_state;
    int  match_sem;
    u16  pat[VIOFS_MAX_NAME_WCH];
    u8  *buf;
    u32  buf_len;
    u32  buf_off;
} viofs_find2_t;

typedef struct viofs_dos2 {
    u8   used;
    u8   gen;
    u8   is_root;
    u8   filter_root;
    u8   eof;
    u8   dot_state;
    u8   f_attr;
    u8   pad;
    u32  open_fid;
    u32  walk_fid;
    u64  cookie;
    char fcb_pat[11];
    u8   pad2;
    u8  *buf;
    u32  buf_len;
    u32  buf_off;
} viofs_dos2_t;

static viofs_dos2_t g_dos2[VIOFS_MAX_DOS_SEARCHES];
static u32 g_dos2_next;

static int win32_find_fill(viofs_find2_t *ff, ifs_find_data_t *fd) {
    char *ename = g_fs.scr->find_ename;
    u16 nlen = 0;
    p9_attr_t attr;

    /* Emit "." and ".." for non-root directories */
    while (ff->dot_state < 2u) {
        u8 st = ff->dot_state++;
        u16 dot[3];
        if (ff->is_root) continue;
        dot[0] = '.'; dot[1] = (st == 1u) ? '.' : 0; dot[2] = 0;
        if (!attr_matches(ff->attr_mask, FA_DIRECTORY)) continue;
        if (!ifs_MetaMatch(ff->pat, dot, ff->match_sem)) continue;
        k_memset(&attr, 0, sizeof(attr));
        (void)p9_getattr(ff->walk_fid, &attr);
        k_memset(fd, 0, sizeof(*fd));
        fd->dwFileAttributes = FA_DIRECTORY;
        unix_sec_to_filetime(attr.ctime_sec ? attr.ctime_sec : attr.mtime_sec, &fd->ftCreationTime);
        unix_sec_to_filetime(attr.atime_sec, &fd->ftLastAccessTime);
        unix_sec_to_filetime(attr.mtime_sec, &fd->ftLastWriteTime);
        fd->cFileName[0] = '.';
        if (st == 1u) fd->cFileName[1] = '.';
        return 0;
    }

    while (dir_stream_next(ff->open_fid, ff->filter_root, &ff->eof, &ff->cookie,
                           &ff->buf, &ff->buf_len, &ff->buf_off,
                           ename, &nlen)) {
        u16 *win16 = g_fs.scr->find_win16;
        u16 *upper = g_fs.scr->find_upper;
        char s83[13];
        u32 wlen, slen, i;
        int made83 = 0, matched = 0;
        u32 cfid = P9_NOFID;
        u8 eattr;

        wlen = linux_name_to_win16(ename, nlen, win16, VIOFS_MAX_NAME_WCH);
        if (wlen == 0) continue;
        ifs_UniToUpper(upper, win16, wlen * 2u);
        upper[wlen] = 0;
        matched = (ifs_MetaMatch(ff->pat, upper, ff->match_sem) != 0);
        slen = make_short_83(win16, wlen, s83, &made83);
        if (!matched && made83) {
            for (i = 0; i <= slen; i++) upper[i] = (u16)(u8)s83[i];
            matched = (ifs_MetaMatch(ff->pat, upper, ff->match_sem) != 0);
        }
        if (!matched) continue;

        if (p9_walk_one(ff->walk_fid, ename, nlen, &cfid) != 0) continue;
        k_memset(&attr, 0, sizeof(attr));
        (void)p9_getattr(cfid, &attr);
        p9_clunk(cfid);

        eattr = mode_to_dos_attr(attr.mode, ename);
        if (!attr_matches(ff->attr_mask, eattr)) continue;

        k_memset(fd, 0, sizeof(*fd));
        fd->dwFileAttributes = eattr;
        unix_sec_to_filetime(attr.ctime_sec ? attr.ctime_sec : attr.mtime_sec, &fd->ftCreationTime);
        unix_sec_to_filetime(attr.atime_sec, &fd->ftLastAccessTime);
        unix_sec_to_filetime(attr.mtime_sec, &fd->ftLastWriteTime);
        if (!(eattr & FA_DIRECTORY)) {
            fd->nFileSizeHigh = u64_hi(attr.size);
            fd->nFileSizeLow  = u64_lo(attr.size);
        }
        if (wlen > 259u) wlen = 259u;
        k_memcpy(fd->cFileName, win16, wlen * 2u);
        fd->cFileName[wlen] = 0;
        if (made83) {
            for (i = 0; i < slen && i < 13u; i++) fd->cAlternateFileName[i] = (u16)(u8)s83[i];
            fd->cAlternateFileName[i] = 0;
        }
        return 0;
    }
    return IFS_ERR_NO_MORE_FILES;
}

static int __cdecl fs_findopen(ifs_ioreq_t *pir) {
    ifs_pe_t *pe_pat;
    u32 cwc_pat, wfid = P9_NOFID, ofid = P9_NOFID, err;
    int is_root = 0, r;
    viofs_find2_t *ff;
    ifs_hfunc_t *hf;

    if (!pir->ir_ppath || IFS_IS_ROOT(pir->ir_ppath) ||
        (pir->ir_length & 0xFFu) == FA_LABEL || (pir->ir_length & ((u32)FA_LABEL << 8))) {
        pir->ir_error = IFS_ERR_FILE_NOT_FOUND;
        return pir->ir_error;
    }
    pe_pat = IFS_LAST_PE(pir->ir_ppath);
    cwc_pat = IFS_PE_CWC(pe_pat);
    if (cwc_pat >= VIOFS_MAX_NAME_WCH) {
        pir->ir_error = IFS_ERR_INVALID_NAME;
        return pir->ir_error;
    }

    ff = (viofs_find2_t *)vmm_HeapAllocate(sizeof(*ff), HEAPZEROINIT);
    if (!ff) {
        pir->ir_error = IFS_ERR_NOT_ENOUGH_MEMORY;
        return pir->ir_error;
    }

    ifs_UniToUpper(ff->pat, pe_pat->pe_unichars, cwc_pat * 2u);
    ff->pat[cwc_pat] = 0;
    ff->match_sem = (pir->ir_length & (FILE_FLAG_KEEP_CASE | FILE_FLAG_IS_LFN)) ? UFLG_NT : UFLG_DOS;
    if (pir->ir_length & FILE_FLAG_WILDCARDS) ff->match_sem |= UFLG_META;
    ff->attr_mask = pir->ir_length & 0xFFFFu;

    FS_LOCK();
    err = walk_ppath((viofs_res_t *)pir->ir_rh, pir->ir_ppath, 1u, &wfid, &is_root);
    if (!err) err = p9_walk_clone(wfid, &ofid);
    if (!err) err = p9_lopen(ofid, P9_DOTL_RDONLY | P9_DOTL_DIRECTORY);
    if (err) {
        if (ofid != P9_NOFID) p9_clunk(ofid);
        if (wfid != P9_NOFID) p9_clunk(wfid);
        FS_UNLOCK();
        vmm_HeapFree(ff, 0);
        pir->ir_error = (s16)(err == LINUX_ENOENT ? IFS_ERR_PATH_NOT_FOUND : errno_to_dos(err));
        return pir->ir_error;
    }

    ff->walk_fid    = wfid;
    ff->open_fid    = ofid;
    ff->is_root     = (u8)is_root;
    ff->filter_root = (u8)(is_root && res_is_home((viofs_res_t *)pir->ir_rh));

    r = win32_find_fill(ff, (ifs_find_data_t *)pir->ir_data);
    if (r) {
        p9_clunk(ff->open_fid);
        p9_clunk(ff->walk_fid);
        if (ff->buf) vmm_HeapFree(ff->buf, 0);
        FS_UNLOCK();
        vmm_HeapFree(ff, 0);
        pir->ir_error = (s16)(r == IFS_ERR_NO_MORE_FILES ? IFS_ERR_FILE_NOT_FOUND : r);
        return pir->ir_error;
    }
    FS_UNLOCK();

    hf = (ifs_hfunc_t *)pir->ir_aux1;
    pir->ir_fh   = ff;
    hf->hf_read  = ff_next;
    hf->hf_write = fs_bad;
    hf->hf_misc  = &g_find_misc;
    pir->ir_pos  = 0;
    pir->ir_error = 0;
    return 0;
}

static int __cdecl ff_next(ifs_ioreq_t *pir) {
    viofs_find2_t *ff = (viofs_find2_t *)pir->ir_fh;
    int r;
    FS_LOCK();
    r = win32_find_fill(ff, (ifs_find_data_t *)pir->ir_data);
    FS_UNLOCK();
    pir->ir_pos = 0;
    pir->ir_error = (s16)r;
    return r;
}

static int __cdecl ff_close(ifs_ioreq_t *pir) {
    viofs_find2_t *ff = (viofs_find2_t *)pir->ir_fh;
    if (ff) {
        FS_LOCK();
        p9_clunk(ff->open_fid);
        p9_clunk(ff->walk_fid);
        FS_UNLOCK();
        if (ff->buf) vmm_HeapFree(ff->buf, 0);
        vmm_HeapFree(ff, 0);
    }
    pir->ir_error = 0;
    return 0;
}

/* DOS INT 21h 4Eh / 4Fh 8.3 searches */
static void to_fcb_name(const char *name, char *fcb) {
    u32 i;
    for (i = 0; i < 11u; i++) fcb[i] = ' ';
    for (i = 0; *name && *name != '.'; name++) {
        if (*name == '*') { while (i < 8u) fcb[i++] = '?'; }
        else if (i < 8u) fcb[i++] = k_toupper_ascii(*name);
    }
    if (*name == '.') {
        for (name++, i = 8u; *name; name++) {
            if (*name == '*') { while (i < 11u) fcb[i++] = '?'; }
            else if (i < 11u) fcb[i++] = k_toupper_ascii(*name);
        }
    }
}

static void dos_srch_close(viofs_dos2_t *ds) {
    if (ds->open_fid >= 2u && ds->open_fid != P9_NOFID) p9_clunk(ds->open_fid);
    if (ds->walk_fid >= 2u && ds->walk_fid != P9_NOFID) p9_clunk(ds->walk_fid);
    ds->open_fid = P9_NOFID;
    ds->walk_fid = P9_NOFID;
    if (ds->buf) { vmm_HeapFree(ds->buf, 0); ds->buf = 0; }
    ds->used = 0;
}

static int dos_srch_fill(viofs_dos2_t *ds, ifs_srch_entry_t *out) {
    char *ename = g_fs.scr->find_ename;
    u16 nlen = 0;
    p9_attr_t attr;

    while (dir_stream_next(ds->open_fid, ds->filter_root, &ds->eof, &ds->cookie,
                           &ds->buf, &ds->buf_len, &ds->buf_off,
                           ename, &nlen)) {
        u16 *win16 = g_fs.scr->find_win16;
        char s83[13], fcb[11];
        u32 wlen, i, cfid = P9_NOFID, dt;
        u8 eattr;

        wlen = linux_name_to_win16(ename, nlen, win16, VIOFS_MAX_NAME_WCH);
        if (wlen == 0) continue;
        make_short_83(win16, wlen, s83, 0);
        to_fcb_name(s83, fcb);
        for (i = 0; i < 11u; i++) {
            if (ds->fcb_pat[i] != '?' && ds->fcb_pat[i] != fcb[i]) break;
        }
        if (i < 11u) continue;

        if (p9_walk_one(ds->walk_fid, ename, nlen, &cfid) != 0) continue;
        k_memset(&attr, 0, sizeof(attr));
        (void)p9_getattr(cfid, &attr);
        p9_clunk(cfid);

        eattr = mode_to_dos_attr(attr.mode, ename);
        if (!attr_matches(ds->f_attr, eattr)) continue;

        dt = unix_sec_to_dostime(attr.mtime_sec);
        out->se_attrib = eattr;
        out->se_time   = (u16)(dt & 0xFFFFu);
        out->se_date   = (u16)(dt >> 16);
        out->se_size   = (eattr & FA_DIRECTORY) ? 0u : (u32)attr.size;
        k_memset(out->se_name, 0, 13u);
        k_memcpy(out->se_name, s83, k_strlen(s83));
        return 0;
    }
    return IFS_ERR_NO_MORE_FILES;
}

static int __cdecl fs_search(ifs_ioreq_t *pir) {
    ifs_srch_entry_t *se = (ifs_srch_entry_t *)pir->ir_data;
    viofs_dos2_t *ds;
    u32 slot;
    int r;

    FS_LOCK();
    if (pir->ir_flags == SEARCH_FIRST) {
        ifs_pe_t *pe_pat = IFS_LAST_PE(pir->ir_ppath);
        u32 cwc_pat = IFS_PE_CWC(pe_pat), i, wfid = P9_NOFID, ofid = P9_NOFID, err;
        u8 fattr = (u8)(pir->ir_length & 0xFFu);
        char pat[13];
        int is_root = 0;

        if (fattr == FA_LABEL || IFS_IS_ROOT(pir->ir_ppath) || cwc_pat > 12u) {
            FS_UNLOCK();
            pir->ir_error = IFS_ERR_NO_MORE_FILES;
            return pir->ir_error;
        }
        for (i = 0; i < cwc_pat; i++) {
            u16 wc = pe_pat->pe_unichars[i];
            pat[i] = (wc < 0x80u) ? k_toupper_ascii((char)wc) : '_';
        }
        pat[cwc_pat] = '\0';

        for (slot = 0; slot < VIOFS_MAX_DOS_SEARCHES && g_dos2[slot].used; slot++) ;
        if (slot == VIOFS_MAX_DOS_SEARCHES) {
            slot = (g_dos2_next++) % VIOFS_MAX_DOS_SEARCHES;
            dos_srch_close(&g_dos2[slot]);
        }
        ds = &g_dos2[slot];
        {
            u8 next_gen = (u8)(ds->gen + 1u);
            k_memset(ds, 0, sizeof(*ds));
            ds->open_fid = P9_NOFID;
            ds->walk_fid = P9_NOFID;
            ds->gen = next_gen ? next_gen : 1u;
        }
        ds->f_attr = fattr;
        to_fcb_name(pat, ds->fcb_pat);

        err = walk_ppath((viofs_res_t *)pir->ir_rh, pir->ir_ppath, 1u, &wfid, &is_root);
        if (!err) err = p9_walk_clone(wfid, &ofid);
        if (!err) err = p9_lopen(ofid, P9_DOTL_RDONLY | P9_DOTL_DIRECTORY);
        if (err) {
            if (ofid != P9_NOFID) p9_clunk(ofid);
            if (wfid != P9_NOFID) p9_clunk(wfid);
            FS_UNLOCK();
            pir->ir_error = (s16)errno_to_dos(err);
            return pir->ir_error;
        }
        ds->walk_fid    = wfid;
        ds->open_fid    = ofid;
        ds->is_root     = (u8)is_root;
        ds->filter_root = (u8)(is_root && res_is_home((viofs_res_t *)pir->ir_rh));
        ds->used     = 1;

        k_memcpy(se->sk_pattern, ds->fcb_pat, 11u);
        se->sk_attr      = fattr;
        se->sk_netFSD[0] = (u8)slot;
        se->sk_netFSD[1] = ds->gen;
    } else {
        slot = se->sk_netFSD[0];
        if (slot >= VIOFS_MAX_DOS_SEARCHES || !g_dos2[slot].used ||
            g_dos2[slot].gen != se->sk_netFSD[1]) {
            FS_UNLOCK();
            pir->ir_error = IFS_ERR_NO_MORE_FILES;
            return pir->ir_error;
        }
        ds = &g_dos2[slot];
    }

    r = dos_srch_fill(ds, se);
    if (r) dos_srch_close(ds);
    FS_UNLOCK();

    pir->ir_aux3  = 0;
    pir->ir_error = (s16)r;
    return r;
}

/* =========================================================================
 * VxD Control Procedure (Device_Init, Init_Complete, W32_DEVICEIOCONTROL)
 * ========================================================================= */
u32 __cdecl viofs_control(u32 msg, u32 vm, u32 esi_arg, u32 edx_arg) {
    (void)vm; (void)edx_arg;

    switch (msg) {
        case SYS_CRITICAL_INIT:
            return 0;

        case DEVICE_INIT: {
            u32 ifs_ver = ifs_GetVersion();
            g_fs.provider_id = -1;
            g_fs.mutex = vmm_CreateMutex(0, 0);
            if (!g_fs.mutex) {
                dbg_str("[viofs9] CreateMutex failed\r\n");
                return 0;
            }
            (void)init_virtio_9p_hw();
            g_fs.provider_id = ifs_RegisterNet(viofs_net_connect, IFSMGR_VERSION_98, VIOFS_NET_ID);
            dbg_str("[viofs9] Device_Init done: IFS="); dbg_hex(ifs_ver);
            dbg_str(" prov="); dbg_dec((u32)g_fs.provider_id);
            dbg_str(" p9="); dbg_dec(g_fs.p9_ready); dbg_str("\r\n");
            return 0;
        }

        case INIT_COMPLETE:
            if (!g_fs.p9_ready && g_fs.hw_ready) {
                FS_LOCK();
                (void)p9_handshake();
                FS_UNLOCK();
            }
            return 0;

        case W32_DEVICEIOCONTROL: {
            dioc_params_t *dp = (dioc_params_t *)esi_arg;
            if (!dp) return WIN32_ERROR_INVALID_PARAM;
            if (dp->dwIoControlCode == DIOC_OPEN || dp->dwIoControlCode == DIOC_CLOSEHANDLE)
                return WIN32_NO_ERROR;
            if (dp->dwIoControlCode == VIOFS_IOCTL_GET_STATUS) {
                if (!dp->lpvOutBuffer || dp->cbOutBuffer < 16u)
                    return WIN32_ERROR_INVALID_PARAM;
                {
                    u32 *out = (u32 *)dp->lpvOutBuffer;
                    out[0] = g_fs.hw_ready;
                    out[1] = g_fs.p9_ready;
                    out[2] = (u32)g_fs.provider_id;
                    out[3] = g_fs.ops_count;
                    if (dp->lpcbBytesReturned) *(u32 *)dp->lpcbBytesReturned = 16u;
                }
                return WIN32_NO_ERROR;
            }
            return WIN32_ERROR_NOT_SUPPORTED;
        }

        default:
            return 0;
    }
}
