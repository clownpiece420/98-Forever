/*
 * vioscsi9.mpd v0.2.0 - Hardened Native VirtIO-SCSI ScsiPort Miniport for Windows 98 SE / Me
 *
 * Architecture:
 *   - Standard 32-bit PE NT4/Win98 ScsiPort miniport loaded by Windows 98 IOS/SCSIPORT.PDR
 *   - Imports strictly from SCSIPORT.SYS (zero ntoskrnl/WDMSTUB dependencies)
 *   - VirtIO 0.9.5 Legacy PCI BAR0 I/O + Split Virtqueues + PCI INTx
 *   - True 32-bit physical scatter-gather DMA with adjacent-page coalescing
 *   - Multi-command pipelining (TaggedQueuing + MultipleRequestPerLu) with clean backpressure
 *   - Real SYNCHRONIZE CACHE (10) on SRB_FUNCTION_FLUSH / SRB_FUNCTION_SHUTDOWN
 *   - Controlq TMF (ABORT_TASK / LOGICAL_UNIT_RESET) + safe DMA-first HwResetBus
 *   - Clean HwAdapterState quiesce/reset for BIOS/real-mode DOS shutdown & warm reboot
 *   - Handles SCSI disks (scsi-hd, including >137GB 32-bit LBA) & CD-ROMs (scsi-cd)
 */

#include <stdint.h>
#include <stddef.h>
#include <ntdef.h>
#include <ddk/miniport.h>
#include <ddk/srb.h>
#include <ddk/scsi.h>

#include "virtio.h"

/* NT4 / Windows 98 exact HW_INITIALIZATION_DATA size (excludes Win2K HwAdapterControl) */
#define WIN98_HW_INIT_DATA_SIZE 0x4C

/* Queue & transfer limits tuned for Win98 IOS + QEMU VirtIO-SCSI (qsize up to 1024 for QEMU 10.0+) */
#define MAX_VQ_SIZE         1024
#define MAX_DMA_RING_BYTES  32768   /* Covers up to qsize=1024 (8 x 4KB pages) */
#define MAX_CMD_SLOTS       31      /* 31 request slots + 1 control TMF slot = 8KB (2 pages) */
#define MAX_SG_SEGMENTS     66      /* Up to 64 data SG segments + req + resp */
#define MAX_DATA_SG         64
#define MAX_TRANSFER_BYTES  (128 * 1024)
#define MAX_TARGETS         8
#define MAX_LUNS            8
#define VQ_RESUME_HEADROOM  16      /* Require at least 16 free descs before resuming queue */

/* PCI configuration space offsets */
#define PCI_CFG_VENDOR_ID   0x00
#define PCI_CFG_COMMAND     0x04
#define PCI_CMD_IO_SPACE    0x0001
#define PCI_CMD_MEM_SPACE   0x0002
#define PCI_CMD_BUS_MASTER  0x0004
#define PCI_CMD_INTX_DIS    0x0400

/*
 * Contiguous 256-byte DMA slot for one in-flight VirtIO-SCSI request or TMF.
 * 256-byte alignment guarantees req and resp NEVER cross a 4KB physical page boundary!
 */
typedef struct {
    virtio_scsi_cmd_req_t  req;
    uint8_t                pad1[13]; /* align resp to offset 64 */
    virtio_scsi_cmd_resp_t resp;
    uint8_t                scratch[16]; /* internal READ CAPACITY (10) DMA buffer */
    uint8_t                pad2[256 - 64 - sizeof(virtio_scsi_cmd_resp_t) - 16];
} vioscsi_dma_slot_t;

typedef struct {
    virtio_scsi_ctrl_tmf_req_t  req;
    uint8_t                     pad1[40]; /* align resp to offset 64 */
    virtio_scsi_ctrl_tmf_resp_t resp;
    uint8_t                     pad2[256 - 64 - sizeof(virtio_scsi_ctrl_tmf_resp_t)];
} vioscsi_ctrl_slot_t;

typedef char assert_dma_slot_size[(sizeof(vioscsi_dma_slot_t) == 256) ? 1 : -1];
typedef char assert_ctrl_slot_size[(sizeof(vioscsi_ctrl_slot_t) == 256) ? 1 : -1];

/*
 * Uncached contiguous DMA region allocated via ScsiPortGetUncachedExtension:
 *   - controlq ring (12 KB = 3 pages)
 *   - eventq   ring (12 KB = 3 pages)
 *   - requestq ring (12 KB = 3 pages)
 *   - 31 request DMA slots + 1 control TMF DMA slot (8 KB = 2 pages)
 *   = 11 contiguous 4KB pages + 4KB alignment slack = 48 KB total.
 */
#define UNCACHED_USE_BYTES   (3 * MAX_DMA_RING_BYTES + (MAX_CMD_SLOTS + 1) * 256)
#define UNCACHED_ALLOC_BYTES (UNCACHED_USE_BYTES + 4096)

typedef struct {
    uint16_t       queue_idx;
    uint16_t       qsize;
    uint32_t       phys_base;
    vring_desc_t  *desc;
    vring_avail_t *avail;
    vring_used_t  *used;
    uint16_t       free_head;
    uint16_t       num_free;
    uint16_t       last_used_idx;
    int16_t        desc_to_slot[MAX_VQ_SIZE];
} virtqueue_t;

typedef struct {
    PSCSI_REQUEST_BLOCK srb;
    vioscsi_dma_slot_t *dma;
    uint32_t            dma_phys;
    uint64_t            tag;
    uint8_t             in_use;
    uint8_t             is_flush;   /* Synthetic SYNCHRONIZE CACHE for SRB_FUNCTION_FLUSH/SHUTDOWN */
    uint8_t             is_readcap; /* Synthetic READ CAPACITY (10) prefix to sync QEMU scsi-cd max_lba */
    uint8_t             orig_op;
} cmd_slot_t;

typedef struct {
    PUCHAR               io_base;
    ULONG                bus_number;
    ULONG                slot_number;
    uint32_t             host_features;
    uint32_t             seg_max;
    uint32_t             max_sectors;
    uint16_t             max_target;
    uint32_t             max_lun;
    uint32_t             effective_max_sg;
    uint32_t             effective_max_xfer;

    uint8_t             *uncached_raw;
    uint8_t             *dma_base_virt;
    uint32_t             dma_base_phys;

    virtqueue_t          vq[VIRTIO_SCSI_NUM_QUEUES];
    cmd_slot_t           slots[MAX_CMD_SLOTS];
    vioscsi_ctrl_slot_t *ctrl_dma;
    uint32_t             ctrl_dma_phys;

    uint8_t              target_is_disk[MAX_TARGETS];
    uint8_t              target_is_cdrom[MAX_TARGETS];
    uint8_t              cdrom_need_readcap[MAX_TARGETS];
    uint32_t             inflight_count;
    uint32_t             cmd_counter;
    uint8_t              initialized;
    uint8_t              queue_paused;

    /* Saved pre-Windows BIOS VirtIO-SCSI state for HwAdapterState(SaveState=FALSE) handoff */
    uint8_t              bios_saved;
    uint8_t              bios_status;
    uint32_t             bios_features;
    uint16_t             bios_qsize[VIRTIO_SCSI_NUM_QUEUES];
    uint32_t             bios_pfn[VIRTIO_SCSI_NUM_QUEUES];
    uint8_t             *bios_vq_virt[VIRTIO_SCSI_NUM_QUEUES];
    uint8_t              bios_vq_verified[VIRTIO_SCSI_NUM_QUEUES];

    /* Telemetry counters for stress verification */
    uint32_t             stat_max_depth;
    uint32_t             stat_sg_raw;
    uint32_t             stat_sg_merged;
    uint32_t             stat_flushes;
    uint32_t             stat_shutdowns;
    uint32_t             stat_busy;
    uint32_t             stat_resets;
    uint32_t             stat_tmfs;
    uint32_t             stat_errors;
    uint32_t             stat_err_logs;

    /* Scratch SG arrays kept off the Ring-0 IRQ/StartIo stack (-512 B per HwInterrupt!) */
    uint32_t             sg_addrs[MAX_DATA_SG];
    uint32_t             sg_lens[MAX_DATA_SG];
} vioscsi_ext_t;

/* -------------------------------------------------------------------------
 * Lightweight Ring-0 Port 0xE9 Debug Console Logging
 * ------------------------------------------------------------------------- */
static void dbg_putc(char c)
{
    __asm__ volatile("outb %0, %1" : : "a"((uint8_t)c), "Nd"((uint16_t)0x00E9));
}

static void dbg_puts(const char *s)
{
    while (*s) {
        dbg_putc(*s++);
    }
}

static void dbg_hex32(uint32_t v)
{
    static const char hex[] = "0123456789ABCDEF";
    int i;
    for (i = 28; i >= 0; i -= 4) {
        dbg_putc(hex[(v >> i) & 0xF]);
    }
}

static void dbg_hex16(uint16_t v)
{
    static const char hex[] = "0123456789ABCDEF";
    int i;
    for (i = 12; i >= 0; i -= 4) {
        dbg_putc(hex[(v >> i) & 0xF]);
    }
}

static void dbg_hex8(uint8_t v)
{
    static const char hex[] = "0123456789ABCDEF";
    dbg_putc(hex[(v >> 4) & 0xF]);
    dbg_putc(hex[v & 0xF]);
}

static void dbg_dump_stats(vioscsi_ext_t *ext, const char *reason)
{
    dbg_puts("[vioscsi9] STATS(");
    dbg_puts(reason);
    dbg_puts(") cmds=0x");
    dbg_hex32(ext->cmd_counter);
    dbg_puts(" max_q=");
    dbg_hex8((uint8_t)ext->stat_max_depth);
    dbg_puts(" sg_raw=0x");
    dbg_hex32(ext->stat_sg_raw);
    dbg_puts(" sg_mrg=0x");
    dbg_hex32(ext->stat_sg_merged);
    dbg_puts(" flsh=0x");
    dbg_hex16((uint16_t)ext->stat_flushes);
    dbg_puts(" busy=0x");
    dbg_hex16((uint16_t)ext->stat_busy);
    dbg_puts(" rst=0x");
    dbg_hex8((uint8_t)ext->stat_resets);
    dbg_puts(" tmf=0x");
    dbg_hex8((uint8_t)ext->stat_tmfs);
    dbg_puts(" err=0x");
    dbg_hex16((uint16_t)ext->stat_errors);
    dbg_puts("\r\n");
}

/* Freestanding memory helpers (zero CRT dependency) */
static void zero_mem(void *dst, uint32_t len)
{
    uint8_t *p = (uint8_t *)dst;
    while (len--) {
        *p++ = 0;
    }
}

static void copy_mem(void *dst, const void *src, uint32_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (len--) {
        *d++ = *s++;
    }
}

/* Full x86 hardware store-load memory barrier (required vs SMP KVM host VirtIO thread) */
static inline void mb(void)
{
    __asm__ volatile("lock; addl $0, (%%esp)" ::: "memory", "cc");
}

/* Windows 95/98/Me Ring-0 VMMCall _MapPhysToLinear (VMM Device 0x0001, Service 0x006C).
 * Maps arbitrary physical RAM (such as SeaBIOS's high-RAM VirtIO ring) into Ring-0 linear space. */
static __attribute__((noinline)) void *vmm_map_phys_to_linear(uint32_t phys, uint32_t nbytes)
{
    uint32_t ret;
    __asm__ volatile(
        "pushl $0\n\t"
        "pushl %%edi\n\t"
        "pushl %%esi\n\t"
        "int $0x20\n\t"
        ".long 0x0001006C\n\t"
        "addl $12, %%esp\n\t"
        : "=a"(ret)
        : "S"(phys), "D"(nbytes)
        : "ecx", "edx", "cc", "memory"
    );
    if (ret == 0xFFFFFFFFU || ret == 0) {
        return NULL;
    }
    return (void *)(uintptr_t)ret;
}

/* -------------------------------------------------------------------------
 * VirtIO Legacy PCI Register Access Helpers
 * ------------------------------------------------------------------------- */
static inline uint8_t vio_r8(vioscsi_ext_t *ext, uint32_t off)
{
    return ScsiPortReadPortUchar(ext->io_base + off);
}

static inline uint16_t vio_r16(vioscsi_ext_t *ext, uint32_t off)
{
    return ScsiPortReadPortUshort((PUSHORT)(ext->io_base + off));
}

static inline uint32_t vio_r32(vioscsi_ext_t *ext, uint32_t off)
{
    return ScsiPortReadPortUlong((PULONG)(ext->io_base + off));
}

static inline void vio_w8(vioscsi_ext_t *ext, uint32_t off, uint8_t val)
{
    ScsiPortWritePortUchar(ext->io_base + off, val);
}

static inline void vio_w16(vioscsi_ext_t *ext, uint32_t off, uint16_t val)
{
    ScsiPortWritePortUshort((PUSHORT)(ext->io_base + off), val);
}

static inline void vio_w32(vioscsi_ext_t *ext, uint32_t off, uint32_t val)
{
    ScsiPortWritePortUlong((PULONG)(ext->io_base + off), val);
}

/* -------------------------------------------------------------------------
 * SCSI Opcode Helpers
 * ------------------------------------------------------------------------- */
static uint8_t scsi_cdb_is_data_out(uint8_t op)
{
    switch (op) {
    case 0x04: /* FORMAT UNIT */
    case 0x0A: /* WRITE(6) */
    case 0x15: /* MODE SELECT(6) */
    case 0x2A: /* WRITE(10) */
    case 0x2E: /* WRITE AND VERIFY(10) */
    case 0x3B: /* WRITE BUFFER */
    case 0x3F: /* WRITE LONG(10) */
    case 0x41: /* WRITE SAME(10) */
    case 0x55: /* MODE SELECT(10) */
    case 0x8A: /* WRITE(16) */
    case 0x8E: /* WRITE AND VERIFY(16) */
    case 0x93: /* WRITE SAME(16) */
    case 0xAA: /* WRITE(12) */
    case 0xAE: /* WRITE AND VERIFY(12) */
        return 1;
    default:
        return 0;
    }
}

static uint8_t scsi_op_allows_short_read(uint8_t op)
{
    switch (op) {
    case 0x03: /* REQUEST SENSE */
    case 0x12: /* INQUIRY */
    case 0x1A: /* MODE SENSE(6) */
    case 0x42: /* READ SUB-CHANNEL */
    case 0x43: /* READ TOC/PMA/ATIP */
    case 0x44: /* READ HEADER */
    case 0x46: /* GET CONFIGURATION */
    case 0x4A: /* GET EVENT STATUS NOTIFICATION */
    case 0x51: /* READ DISC INFORMATION */
    case 0x52: /* READ TRACK INFORMATION */
    case 0x5A: /* MODE SENSE(10) */
    case 0xA0: /* REPORT LUNS */
        return 1;
    default:
        return 0;
    }
}

/* -------------------------------------------------------------------------
 * Split Virtqueue Setup & Descriptor Management
 * ------------------------------------------------------------------------- */
static BOOLEAN vq_setup(vioscsi_ext_t *ext, uint16_t qidx, uint8_t *ring_virt, uint32_t ring_phys)
{
    virtqueue_t *vq = &ext->vq[qidx];
    uint16_t qsize;
    uint32_t total_sz;
    uint32_t used_off;
    uint16_t i;

    vio_w16(ext, VIRTIO_PCI_QUEUE_SEL, qidx);
    qsize = vio_r16(ext, VIRTIO_PCI_QUEUE_NUM);
    if (qsize == 0 || qsize > MAX_VQ_SIZE || (qsize & (qsize - 1)) != 0) {
        dbg_puts("[vioscsi9] ERROR: invalid qsize for q=");
        dbg_hex8((uint8_t)qidx);
        dbg_puts(" sz=");
        dbg_hex16(qsize);
        dbg_puts("\r\n");
        return FALSE;
    }

    total_sz = vring_total_size(qsize);
    if (total_sz > MAX_DMA_RING_BYTES) {
        dbg_puts("[vioscsi9] ERROR: ring too large sz=");
        dbg_hex32(total_sz);
        dbg_puts("\r\n");
        return FALSE;
    }

    zero_mem(ring_virt, total_sz);
    used_off = vring_used_offset(qsize);

    vq->queue_idx     = qidx;
    vq->qsize         = qsize;
    vq->phys_base     = ring_phys;
    vq->desc          = (vring_desc_t *)ring_virt;
    vq->avail         = (vring_avail_t *)(ring_virt + (uint32_t)qsize * sizeof(vring_desc_t));
    vq->used          = (vring_used_t *)(ring_virt + used_off);
    vq->free_head     = 0;
    vq->num_free      = qsize;
    vq->last_used_idx = 0;

    for (i = 0; i < qsize; i++) {
        vq->desc[i].next    = (uint16_t)(i + 1);
        vq->desc_to_slot[i] = -1;
    }
    vq->desc[qsize - 1].next = 0xFFFF;

    /* Suppress interrupts on controlq & eventq (controlq is polled synchronously) */
    if (qidx != VIRTIO_SCSI_VQ_REQUEST) {
        vq->avail->flags = VRING_AVAIL_F_NO_INTERRUPT;
    }

    mb();
    vio_w32(ext, VIRTIO_PCI_QUEUE_PFN, ring_phys >> 12);

    dbg_puts("[vioscsi9] vq");
    dbg_hex8((uint8_t)qidx);
    dbg_puts(" qsize=");
    dbg_hex16(qsize);
    dbg_puts(" phys=0x");
    dbg_hex32(ring_phys);
    dbg_puts(" used_off=0x");
    dbg_hex32(used_off);
    dbg_puts("\r\n");

    return TRUE;
}

static int16_t vq_alloc_desc(virtqueue_t *vq)
{
    uint16_t id;
    if (vq->num_free == 0 || vq->free_head == 0xFFFF) {
        return -1;
    }
    id = vq->free_head;
    vq->free_head = vq->desc[id].next;
    vq->num_free--;
    return (int16_t)id;
}

static void vq_free_chain(virtqueue_t *vq, uint16_t head)
{
    uint16_t cur = head;
    uint16_t safety = vq->qsize;
    while (safety-- && cur < vq->qsize) {
        uint16_t flags = vq->desc[cur].flags;
        uint16_t next  = vq->desc[cur].next;
        vq->desc[cur].next  = vq->free_head;
        vq->desc[cur].flags = 0;
        vq->free_head = cur;
        vq->num_free++;
        if (!(flags & VRING_DESC_F_NEXT)) {
            break;
        }
        cur = next;
    }
}

/* -------------------------------------------------------------------------
 * VirtIO-SCSI Hardware Stop, Reset & Initialization
 * ------------------------------------------------------------------------- */
static void vioscsi_stop_hw(vioscsi_ext_t *ext)
{
    ext->initialized = 0;
    if (ext->io_base) {
        /* Writing 0 to STATUS halts device DMA synchronously per VirtIO spec */
        vio_w8(ext, VIRTIO_PCI_STATUS, VIRTIO_STATUS_RESET);
        (void)vio_r8(ext, VIRTIO_PCI_STATUS);
        (void)vio_r8(ext, VIRTIO_PCI_ISR);
    }
}

static BOOLEAN vioscsi_init_hw(vioscsi_ext_t *ext)
{
    uint32_t offset = 0;
    uint16_t i;

    /* 1. Reset device cleanly */
    vioscsi_stop_hw(ext);

    /* 2. Acknowledge & Driver status */
    vio_w8(ext, VIRTIO_PCI_STATUS, VIRTIO_STATUS_ACKNOWLEDGE);
    vio_w8(ext, VIRTIO_PCI_STATUS, VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER);

    /* 3. Feature negotiation: minimal clean legacy baseline */
    ext->host_features = vio_r32(ext, VIRTIO_PCI_HOST_FEATURES);
    vio_w32(ext, VIRTIO_PCI_GUEST_FEATURES, 0);

    /* 4. Read VirtIO-SCSI config parameters */
    ext->seg_max     = vio_r32(ext, VIRTIO_PCI_CONFIG_OFF + VIRTIO_SCSI_CFG_SEG_MAX);
    ext->max_sectors = vio_r32(ext, VIRTIO_PCI_CONFIG_OFF + VIRTIO_SCSI_CFG_MAX_SECTORS);
    ext->max_target  = vio_r16(ext, VIRTIO_PCI_CONFIG_OFF + VIRTIO_SCSI_CFG_MAX_TARGET);
    ext->max_lun     = vio_r32(ext, VIRTIO_PCI_CONFIG_OFF + VIRTIO_SCSI_CFG_MAX_LUN);

    dbg_puts("[vioscsi9] host_feat=0x");
    dbg_hex32(ext->host_features);
    dbg_puts(" seg_max=");
    dbg_hex32(ext->seg_max);
    dbg_puts(" max_sec=");
    dbg_hex32(ext->max_sectors);
    dbg_puts(" max_tgt=");
    dbg_hex16(ext->max_target);
    dbg_puts("\r\n");

    /* 5. Set up controlq (0), eventq (1), requestq (2) */
    for (i = 0; i < VIRTIO_SCSI_NUM_QUEUES; i++) {
        if (!vq_setup(ext, i, ext->dma_base_virt + offset, ext->dma_base_phys + offset)) {
            vio_w8(ext, VIRTIO_PCI_STATUS, VIRTIO_STATUS_FAILED);
            return FALSE;
        }
        offset += MAX_DMA_RING_BYTES;
    }

    /* 6. Set up 31 request command DMA slots + 1 control TMF slot */
    for (i = 0; i < MAX_CMD_SLOTS; i++) {
        ext->slots[i].srb        = NULL;
        ext->slots[i].in_use     = 0;
        ext->slots[i].is_flush   = 0;
        ext->slots[i].is_readcap = 0;
        ext->slots[i].orig_op    = 0;
        ext->slots[i].tag        = 0;
        ext->slots[i].dma        = (vioscsi_dma_slot_t *)(ext->dma_base_virt + offset + i * 256U);
        ext->slots[i].dma_phys   = ext->dma_base_phys + offset + i * 256U;
    }
    ext->ctrl_dma      = (vioscsi_ctrl_slot_t *)(ext->dma_base_virt + offset + MAX_CMD_SLOTS * 256U);
    ext->ctrl_dma_phys = ext->dma_base_phys + offset + MAX_CMD_SLOTS * 256U;
    ext->inflight_count = 0;
    ext->queue_paused   = 0;

    /* 7. Clear stale ISR and declare DRIVER_OK */
    (void)vio_r8(ext, VIRTIO_PCI_ISR);
    mb();
    vio_w8(ext, VIRTIO_PCI_STATUS,
           VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_DRIVER_OK);

    ext->initialized = 1;
    dbg_puts("[vioscsi9] v0.2 DRIVER_OK slots=");
    dbg_hex8(MAX_CMD_SLOTS);
    dbg_puts(" max_xfer=0x");
    dbg_hex32(ext->effective_max_xfer);
    dbg_puts(" max_sg=");
    dbg_hex8((uint8_t)ext->effective_max_sg);
    dbg_puts("\r\n");
    return TRUE;
}

/* -------------------------------------------------------------------------
 * Control Queue Synchronous Task Management Function (TMF)
 * ------------------------------------------------------------------------- */
static uint8_t vioscsi_send_tmf(vioscsi_ext_t *ext, uint32_t subtype,
                                uint8_t target, uint8_t lun, uint64_t tag)
{
    virtqueue_t *cvq = &ext->vq[VIRTIO_SCSI_VQ_CONTROL];
    int16_t d_req, d_resp;
    uint16_t aidx;
    uint32_t wait;
    uint8_t result = VIRTIO_SCSI_S_FAILURE;

    if (!ext->initialized || !ext->ctrl_dma || cvq->num_free < 2) {
        return VIRTIO_SCSI_S_FAILURE;
    }

    ext->stat_tmfs++;
    zero_mem(ext->ctrl_dma, sizeof(vioscsi_ctrl_slot_t));
    ext->ctrl_dma->req.type    = VIRTIO_SCSI_T_TMF;
    ext->ctrl_dma->req.subtype = subtype;
    ext->ctrl_dma->req.lun[0]  = 1;
    ext->ctrl_dma->req.lun[1]  = target;
    ext->ctrl_dma->req.lun[2]  = 0x40;
    ext->ctrl_dma->req.lun[3]  = lun;
    ext->ctrl_dma->req.tag     = tag;
    ext->ctrl_dma->resp.response = VIRTIO_SCSI_S_FAILURE;

    d_req  = vq_alloc_desc(cvq);
    d_resp = vq_alloc_desc(cvq);
    if (d_req < 0 || d_resp < 0) {
        if (d_req >= 0)  vq_free_chain(cvq, (uint16_t)d_req);
        if (d_resp >= 0) vq_free_chain(cvq, (uint16_t)d_resp);
        return VIRTIO_SCSI_S_FAILURE;
    }

    cvq->desc[d_req].addr   = (uint64_t)(ext->ctrl_dma_phys + (uint32_t)offsetof(vioscsi_ctrl_slot_t, req));
    cvq->desc[d_req].len    = sizeof(virtio_scsi_ctrl_tmf_req_t);
    cvq->desc[d_req].flags  = VRING_DESC_F_NEXT;
    cvq->desc[d_req].next   = (uint16_t)d_resp;

    cvq->desc[d_resp].addr  = (uint64_t)(ext->ctrl_dma_phys + (uint32_t)offsetof(vioscsi_ctrl_slot_t, resp));
    cvq->desc[d_resp].len   = sizeof(virtio_scsi_ctrl_tmf_resp_t);
    cvq->desc[d_resp].flags = VRING_DESC_F_WRITE;
    cvq->desc[d_resp].next  = 0;

    aidx = cvq->avail->idx;
    cvq->avail->ring[aidx & (cvq->qsize - 1)] = (uint16_t)d_req;
    mb();
    cvq->avail->idx = (uint16_t)(aidx + 1);
    mb();
    vio_w16(ext, VIRTIO_PCI_QUEUE_NOTIFY, VIRTIO_SCSI_VQ_CONTROL);

    /* Poll synchronously up to 200ms (4000 x 50us) */
    for (wait = 0; wait < 4000; wait++) {
        mb();
        if (cvq->last_used_idx != cvq->used->idx) {
            uint16_t uidx = cvq->last_used_idx & (cvq->qsize - 1);
            uint16_t head = (uint16_t)cvq->used->ring[uidx].id;
            cvq->last_used_idx++;
            mb();
            if (head < cvq->qsize) {
                vq_free_chain(cvq, head);
            }
            result = ext->ctrl_dma->resp.response;
            break;
        }
        ScsiPortStallExecution(50);
    }

    dbg_puts("[vioscsi9] TMF sub=");
    dbg_hex8((uint8_t)subtype);
    dbg_puts(" T=");
    dbg_hex8(target);
    dbg_puts(" L=");
    dbg_hex8(lun);
    dbg_puts(" resp=");
    dbg_hex8(result);
    dbg_puts("\r\n");

    return result;
}

/* Forward declaration for synthetic READ CAPACITY (10) -> original SRB chaining */
static BOOLEAN vioscsi_submit_cmd(vioscsi_ext_t *ext, PSCSI_REQUEST_BLOCK Srb,
                                  BOOLEAN is_flush, BOOLEAN skip_readcap);

/* -------------------------------------------------------------------------
 * Request Queue Completion Drainer (shared by HwInterrupt, TMF, HwAdapterState)
 * ------------------------------------------------------------------------- */
static uint32_t vioscsi_drain_requestq(vioscsi_ext_t *ext, BOOLEAN notify_scsiport)
{
    virtqueue_t *vq = &ext->vq[VIRTIO_SCSI_VQ_REQUEST];
    uint32_t completed = 0;

    mb();
    while (vq->last_used_idx != vq->used->idx) {
        uint16_t uidx = vq->last_used_idx & (vq->qsize - 1);
        uint16_t head = (uint16_t)vq->used->ring[uidx].id;
        int16_t slot_idx;

        vq->last_used_idx++;
        mb();

        if (head >= vq->qsize) {
            ext->stat_errors++;
            continue;
        }

        slot_idx = vq->desc_to_slot[head];
        vq->desc_to_slot[head] = -1;
        vq_free_chain(vq, head);

        if (slot_idx >= 0 && slot_idx < MAX_CMD_SLOTS && ext->slots[slot_idx].in_use) {
            cmd_slot_t *slot = &ext->slots[slot_idx];
            PSCSI_REQUEST_BLOCK srb = slot->srb;
            virtio_scsi_cmd_resp_t *resp = &slot->dma->resp;
            uint8_t is_flush   = slot->is_flush;
            uint8_t is_readcap = slot->is_readcap;
            uint8_t path = srb->PathId;
            uint8_t tgt  = srb->TargetId;
            uint8_t lun  = srb->Lun;

            if (ext->inflight_count > 0) {
                ext->inflight_count--;
            }

            if (is_readcap) {
                /* Internal READ CAPACITY (10) finished: QEMU scsi-cd has now updated s->qdev.max_lba! */
                uint8_t forward_ua = 0;
                if (resp->response == VIRTIO_SCSI_S_OK && resp->status == SCSISTAT_GOOD) {
                    if (tgt < MAX_TARGETS) {
                        uint8_t *rc = slot->dma->scratch;
                        uint32_t max_lba = ((uint32_t)rc[0] << 24) | ((uint32_t)rc[1] << 16) |
                                           ((uint32_t)rc[2] << 8)  | (uint32_t)rc[3];
                        uint32_t blk_sz  = ((uint32_t)rc[4] << 24) | ((uint32_t)rc[5] << 16) |
                                           ((uint32_t)rc[6] << 8)  | (uint32_t)rc[7];
                        ext->cdrom_need_readcap[tgt] = 0;
                        dbg_puts("[vioscsi9] CDROM T=");
                        dbg_hex8(tgt);
                        dbg_puts(" synced max_lba=0x");
                        dbg_hex32(max_lba);
                        dbg_puts(" blk=0x");
                        dbg_hex32(blk_sz);
                        dbg_puts("\r\n");
                    }
                } else if (resp->response == VIRTIO_SCSI_S_OK &&
                           resp->status == SCSISTAT_CHECK_CONDITION &&
                           resp->sense_len >= 3 &&
                           (resp->sense[2] & 0x0F) == 0x06) {
                    /* Mid-swap UNIT ATTENTION: never swallow UA — forward straight to guest SRB! */
                    if (tgt < MAX_TARGETS) {
                        ext->cdrom_need_readcap[tgt] = 1;
                    }
                    srb->ScsiStatus = resp->status;
                    srb->DataTransferLength = 0;
                    srb->SrbStatus = SRB_STATUS_ERROR;
                    if (!(srb->SrbFlags & SRB_FLAGS_DISABLE_AUTOSENSE) &&
                        srb->SenseInfoBuffer && srb->SenseInfoBufferLength > 0) {
                        uint32_t slen = resp->sense_len;
                        if (slen > VIRTIO_SCSI_SENSE_SIZE) slen = VIRTIO_SCSI_SENSE_SIZE;
                        if (slen > srb->SenseInfoBufferLength) slen = srb->SenseInfoBufferLength;
                        copy_mem(srb->SenseInfoBuffer, resp->sense, slen);
                        srb->SenseInfoBufferLength = (UCHAR)slen;
                        srb->SrbStatus |= SRB_STATUS_AUTOSENSE_VALID;
                    }
                    forward_ua = 1;
                } else if (resp->response == VIRTIO_SCSI_S_ABORTED ||
                           resp->response == VIRTIO_SCSI_S_RESET) {
                    srb->SrbStatus = (resp->response == VIRTIO_SCSI_S_ABORTED)
                                   ? SRB_STATUS_ABORTED : SRB_STATUS_BUS_RESET;
                    forward_ua = 1;
                }

                slot->srb        = NULL;
                slot->in_use     = 0;
                slot->is_flush   = 0;
                slot->is_readcap = 0;
                slot->tag        = 0;
                completed++;

                if (notify_scsiport) {
                    if (forward_ua) {
                        ScsiPortNotification(RequestComplete, ext, srb);
                        if (ext->inflight_count < MAX_CMD_SLOTS && vq->num_free >= VQ_RESUME_HEADROOM) {
                            ScsiPortNotification(NextLuRequest, ext, path, tgt, lun);
                        }
                    } else {
                        /* Now execute the real guest SRB (READ TOC / READ) without another prefix! */
                        vioscsi_submit_cmd(ext, srb, FALSE, TRUE);
                    }
                }
                continue;
            }

            if (is_flush) {
                /* Never fail OS flush/shutdown even if backend rejects SYNCHRONIZE CACHE */
                srb->ScsiStatus = SCSISTAT_GOOD;
                srb->SrbStatus  = SRB_STATUS_SUCCESS;
            } else if (resp->response == VIRTIO_SCSI_S_OK) {
                srb->ScsiStatus = resp->status;

                if (resp->resid > 0) {
                    if (resp->resid <= srb->DataTransferLength) {
                        srb->DataTransferLength -= resp->resid;
                    } else {
                        srb->DataTransferLength = 0;
                        ext->stat_errors++;
                    }
                }

                if (resp->status == SCSISTAT_GOOD) {
                    if (resp->resid > 0 && !scsi_op_allows_short_read(slot->orig_op)) {
                        srb->SrbStatus = SRB_STATUS_DATA_OVERRUN;
                    } else {
                        srb->SrbStatus = SRB_STATUS_SUCCESS;
                    }

                    /* Record Disk (PDT 0x00) and CD-ROM (PDT 0x05) targets from INQUIRY */
                    if (slot->orig_op == 0x12 && lun == 0 && tgt < MAX_TARGETS &&
                        srb->DataBuffer && srb->DataTransferLength >= 1) {
                        uint8_t pdt = ((uint8_t *)srb->DataBuffer)[0] & 0x1F;
                        if (pdt == 0x00) {
                            ext->target_is_disk[tgt] = 1;
                        } else if (pdt == 0x05) {
                            ext->target_is_cdrom[tgt] = 1;
                            ext->cdrom_need_readcap[tgt] = 1;
                        }
                    } else if (slot->orig_op == 0x25 && tgt < MAX_TARGETS) {
                        ext->cdrom_need_readcap[tgt] = 0;
                    }
                } else {
                    srb->SrbStatus = SRB_STATUS_ERROR;
                    if (!(srb->SrbFlags & SRB_FLAGS_DISABLE_AUTOSENSE) &&
                        resp->sense_len > 0 &&
                        srb->SenseInfoBuffer &&
                        srb->SenseInfoBufferLength > 0) {
                        uint32_t slen = resp->sense_len;
                        if (slen > VIRTIO_SCSI_SENSE_SIZE) {
                            slen = VIRTIO_SCSI_SENSE_SIZE;
                        }
                        if (slen > srb->SenseInfoBufferLength) {
                            slen = srb->SenseInfoBufferLength;
                        }
                        copy_mem(srb->SenseInfoBuffer, resp->sense, slen);
                        srb->SenseInfoBufferLength = (UCHAR)slen;
                        srb->SrbStatus |= SRB_STATUS_AUTOSENSE_VALID;
                    }
                    /* Any UNIT ATTENTION or NOT READY on a CD-ROM means media may have changed:
                     * schedule a READ CAPACITY (10) prefix before the next READ TOC / READ! */
                    if (tgt < MAX_TARGETS && ext->target_is_cdrom[tgt] && resp->sense_len >= 3) {
                        uint8_t sk = resp->sense[2] & 0x0F;
                        if (sk == 0x06 || sk == 0x02) {
                            ext->cdrom_need_readcap[tgt] = 1;
                        }
                    }
                    /* Log non-Unit-Attention CHECK CONDITIONs (rate-limited) */
                    if (ext->cmd_counter > 16 && ext->stat_err_logs < 24) {
                        uint8_t skey = (resp->sense_len >= 3) ? (resp->sense[2] & 0x0F) : 0;
                        if (skey != 0x06) { /* ignore benign UNIT ATTENTION */
                            ext->stat_err_logs++;
                            dbg_puts("[vioscsi9] SENSE op=0x");
                            dbg_hex8(slot->orig_op);
                            dbg_puts(" T=");
                            dbg_hex8(tgt);
                            dbg_puts(" scsi=");
                            dbg_hex8(resp->status);
                            dbg_puts(" key=");
                            dbg_hex8(skey);
                            dbg_puts("\r\n");
                        }
                    }
                }
            } else if (resp->response == VIRTIO_SCSI_S_BAD_TARGET) {
                srb->SrbStatus = SRB_STATUS_SELECTION_TIMEOUT;
            } else if (resp->response == VIRTIO_SCSI_S_BUSY) {
                srb->SrbStatus = SRB_STATUS_BUSY;
                ext->stat_busy++;
            } else if (resp->response == VIRTIO_SCSI_S_OVERRUN) {
                srb->SrbStatus = SRB_STATUS_DATA_OVERRUN;
                ext->stat_errors++;
            } else if (resp->response == VIRTIO_SCSI_S_RESET) {
                srb->SrbStatus = SRB_STATUS_BUS_RESET;
            } else if (resp->response == VIRTIO_SCSI_S_ABORTED) {
                srb->SrbStatus = SRB_STATUS_ABORTED;
            } else {
                srb->SrbStatus = SRB_STATUS_ERROR;
                ext->stat_errors++;
                if (ext->stat_err_logs < 24) {
                    ext->stat_err_logs++;
                    dbg_puts("[vioscsi9] VRESP ERR op=0x");
                    dbg_hex8(slot->orig_op);
                    dbg_puts(" vresp=");
                    dbg_hex8(resp->response);
                    dbg_puts("\r\n");
                }
            }

            if (ext->cmd_counter <= 16) {
                dbg_puts("[vioscsi9] done op=0x");
                dbg_hex8(slot->orig_op);
                dbg_puts(" vresp=");
                dbg_hex8(resp->response);
                dbg_puts(" scsi=");
                dbg_hex8(resp->status);
                dbg_puts(" srb=0x");
                dbg_hex8(srb->SrbStatus);
                dbg_puts(" xfer=0x");
                dbg_hex32(srb->DataTransferLength);
                dbg_puts("\r\n");
            }

            slot->srb        = NULL;
            slot->in_use     = 0;
            slot->is_flush   = 0;
            slot->is_readcap = 0;
            slot->tag        = 0;
            completed++;

            if (notify_scsiport) {
                ScsiPortNotification(RequestComplete, ext, srb);
                if (ext->inflight_count < MAX_CMD_SLOTS && vq->num_free >= VQ_RESUME_HEADROOM) {
                    ScsiPortNotification(NextLuRequest, ext, path, tgt, lun);
                }
            }
        }
    }

    /* If queue was paused due to resource pressure and now has headroom, wake ScsiPort */
    if (notify_scsiport && ext->queue_paused &&
        ext->inflight_count < MAX_CMD_SLOTS && vq->num_free >= VQ_RESUME_HEADROOM) {
        ext->queue_paused = 0;
        ScsiPortNotification(NextRequest, ext, NULL);
    }

    return completed;
}

/* -------------------------------------------------------------------------
 * ScsiPort Callbacks
 * ------------------------------------------------------------------------- */
static ULONG NTAPI HwFindAdapter(
    PVOID HwDeviceExtension,
    PVOID HwContext,
    PVOID BusInformation,
    PCHAR ArgumentString,
    PPORT_CONFIGURATION_INFORMATION ConfigInfo,
    PBOOLEAN Again)
{
    vioscsi_ext_t *ext = (vioscsi_ext_t *)HwDeviceExtension;
    PACCESS_RANGE range;
    ULONG i;
    ULONG io_idx = 0xFFFFFFFF;
    uint8_t pci_hdr[64];
    ULONG pci_read;
    uint16_t vendor_id, device_id, pci_cmd;
    ULONG phys_len = 0;
    SCSI_PHYSICAL_ADDRESS raw_pa;
    uint32_t align_adj;
    uint32_t dev_seg_max, dev_max_sec;

    (void)HwContext;
    (void)BusInformation;
    (void)ArgumentString;

    *Again = FALSE;

    dbg_puts("[vioscsi9] HwFindAdapter bus=");
    dbg_hex32(ConfigInfo->SystemIoBusNumber);
    dbg_puts(" slot=");
    dbg_hex32(ConfigInfo->SlotNumber);
    dbg_puts(" nranges=");
    dbg_hex32(ConfigInfo->NumberOfAccessRanges);
    dbg_puts(" cfg_len=0x");
    dbg_hex32(ConfigInfo->Length);
    dbg_puts("\r\n");

    ext->bus_number  = ConfigInfo->SystemIoBusNumber;
    ext->slot_number = ConfigInfo->SlotNumber;

    /* Verify PCI identity and ensure I/O space + Bus Master DMA are enabled */
    zero_mem(pci_hdr, sizeof(pci_hdr));
    pci_read = ScsiPortGetBusData(ext, PCIConfiguration,
                                  ConfigInfo->SystemIoBusNumber,
                                  ConfigInfo->SlotNumber,
                                  pci_hdr, sizeof(pci_hdr));
    if (pci_read >= 8) {
        vendor_id = *(uint16_t *)(pci_hdr + 0x00);
        device_id = *(uint16_t *)(pci_hdr + 0x02);
        pci_cmd   = *(uint16_t *)(pci_hdr + 0x04);
        dbg_puts("[vioscsi9] PCI ven=0x");
        dbg_hex16(vendor_id);
        dbg_puts(" dev=0x");
        dbg_hex16(device_id);
        dbg_puts(" cmd=0x");
        dbg_hex16(pci_cmd);
        dbg_puts(" irq=");
        dbg_hex8(pci_hdr[0x3C]);
        dbg_puts("\r\n");

        if (vendor_id != VIRTIO_PCI_VENDOR_ID || device_id != VIRTIO_PCI_DEV_SCSI_LEGACY) {
            return SP_RETURN_NOT_FOUND;
        }

        uint16_t new_cmd = (uint16_t)((pci_cmd | PCI_CMD_IO_SPACE | PCI_CMD_BUS_MASTER) & ~PCI_CMD_INTX_DIS);
        if (new_cmd != pci_cmd) {
            ScsiPortSetBusDataByOffset(ext, PCIConfiguration,
                                       ConfigInfo->SystemIoBusNumber,
                                       ConfigInfo->SlotNumber,
                                       &new_cmd, PCI_CFG_COMMAND, sizeof(new_cmd));
        }
    }

    /* Locate VirtIO Legacy I/O BAR (RangeInMemory == FALSE, length >= 0x20) */
    for (i = 0; i < ConfigInfo->NumberOfAccessRanges; i++) {
        range = &(*ConfigInfo->AccessRanges)[i];
        if (!range->RangeInMemory && range->RangeLength >= 0x20 && io_idx == 0xFFFFFFFF) {
            io_idx = i;
        }
    }

    if (io_idx == 0xFFFFFFFF) {
        dbg_puts("[vioscsi9] ERROR: no Legacy I/O BAR found!\r\n");
        return SP_RETURN_NOT_FOUND;
    }

    range = &(*ConfigInfo->AccessRanges)[io_idx];
    ext->io_base = (PUCHAR)ScsiPortGetDeviceBase(
        ext,
        ConfigInfo->AdapterInterfaceType,
        ConfigInfo->SystemIoBusNumber,
        range->RangeStart,
        range->RangeLength,
        TRUE);

    if (!ext->io_base) {
        dbg_puts("[vioscsi9] ERROR: ScsiPortGetDeviceBase failed!\r\n");
        return SP_RETURN_ERROR;
    }

    /* Save pre-Windows SeaBIOS VirtIO-SCSI state BEFORE HwInitialize resets the device!
     * Windows 98 calls HwAdapterState(SaveState=FALSE) on Start->Restart / MS-DOS exit
     * and immediately invokes real-mode SeaBIOS INT 13h on the boot disk. */
    ext->bios_status = vio_r8(ext, VIRTIO_PCI_STATUS);
    if ((ext->bios_status & VIRTIO_STATUS_DRIVER_OK) != 0) {
        uint16_t q;
        ext->bios_features = vio_r32(ext, VIRTIO_PCI_GUEST_FEATURES);
        ext->bios_saved    = 1;
        dbg_puts("[vioscsi9] BIOS active! status=0x");
        dbg_hex8(ext->bios_status);
        dbg_puts(" feat=0x");
        dbg_hex32(ext->bios_features);
        dbg_puts("\r\n");

        for (q = 0; q < VIRTIO_SCSI_NUM_QUEUES; q++) {
            uint16_t qsz;
            uint32_t pfn;
            vio_w16(ext, VIRTIO_PCI_QUEUE_SEL, q);
            qsz = vio_r16(ext, VIRTIO_PCI_QUEUE_NUM);
            pfn = vio_r32(ext, VIRTIO_PCI_QUEUE_PFN);
            ext->bios_qsize[q] = qsz;
            ext->bios_pfn[q]   = pfn;
            ext->bios_vq_virt[q] = NULL;
            ext->bios_vq_verified[q] = 0;

            if (pfn != 0 && qsz >= 16 && qsz <= MAX_VQ_SIZE && (qsz & (qsz - 1)) == 0) {
                uint32_t ring_phys = pfn << 12;
                uint32_t used_off  = vring_used_offset(qsz);
                uint32_t meta_off  = used_off + 4U + (uint32_t)qsz * 8U;
                uint32_t map_len   = (meta_off + 64U + 4095U) & ~4095U;
                uint8_t *vptr = (uint8_t *)vmm_map_phys_to_linear(ring_phys, map_len);

                dbg_puts("[vioscsi9] BIOS vq");
                dbg_hex8((uint8_t)q);
                dbg_puts(" pfn=0x");
                dbg_hex32(pfn);
                dbg_puts(" qsz=");
                dbg_hex16(qsz);
                dbg_puts(" map=0x");
                dbg_hex32((uint32_t)(uintptr_t)vptr);
                if (vptr) {
                    uint32_t m_num   = *(volatile uint32_t *)(vptr + meta_off + 0);
                    uint32_t m_desc  = *(volatile uint32_t *)(vptr + meta_off + 4);
                    uint32_t m_avail = *(volatile uint32_t *)(vptr + meta_off + 8);
                    uint32_t m_used  = *(volatile uint32_t *)(vptr + meta_off + 12);
                    if (m_num == qsz &&
                        m_desc == ring_phys &&
                        m_avail == ring_phys + (uint32_t)qsz * sizeof(vring_desc_t) &&
                        m_used == ring_phys + used_off) {
                        ext->bios_vq_virt[q]     = vptr;
                        ext->bios_vq_verified[q] = 1;
                        dbg_puts(" [SeaBIOS sig OK]");
                    } else {
                        dbg_puts(" [sig mismatch]");
                    }
                }
                dbg_puts("\r\n");
            }
        }
    }

    /* Probe VirtIO-SCSI limits before advertising capabilities to ScsiPort */
    dev_seg_max = vio_r32(ext, VIRTIO_PCI_CONFIG_OFF + VIRTIO_SCSI_CFG_SEG_MAX);
    dev_max_sec = vio_r32(ext, VIRTIO_PCI_CONFIG_OFF + VIRTIO_SCSI_CFG_MAX_SECTORS);

    ext->effective_max_sg = MAX_DATA_SG;
    if (dev_seg_max > 0 && dev_seg_max < ext->effective_max_sg) {
        ext->effective_max_sg = dev_seg_max;
    }
    if (ext->effective_max_sg < 16) {
        ext->effective_max_sg = 16;
    }

    ext->effective_max_xfer = MAX_TRANSFER_BYTES;
    if (dev_max_sec > 0 && dev_max_sec < (MAX_TRANSFER_BYTES / 512U)) {
        ext->effective_max_xfer = dev_max_sec * 512U;
    }
    /* Guarantee worst-case 4KB-fragmented transfer fits in effective_max_sg */
    if (ext->effective_max_xfer > (ext->effective_max_sg - 1U) * 4096U) {
        ext->effective_max_xfer = (ext->effective_max_sg - 1U) * 4096U;
    }

    dbg_puts("[vioscsi9] Mapped io_base=0x");
    dbg_hex32((uint32_t)ext->io_base);
    dbg_puts(" irq_lvl=");
    dbg_hex32(ConfigInfo->BusInterruptLevel);
    dbg_puts("\r\n");

    /* Fill NT4/Win98 PORT_CONFIGURATION_INFORMATION fields ONLY (never past MaximumNumberOfTargets!) */
    ConfigInfo->MaximumTransferLength   = ext->effective_max_xfer;
    ConfigInfo->NumberOfPhysicalBreaks  = ext->effective_max_sg - 1;
    ConfigInfo->AlignmentMask           = 0;
    ConfigInfo->NumberOfBuses           = 1;
    ConfigInfo->InitiatorBusId[0]       = 7;
    ConfigInfo->ScatterGather           = TRUE;
    ConfigInfo->Master                  = TRUE;
    ConfigInfo->CachesData              = TRUE; /* Ensures Win98 IOS sends SRB_FUNCTION_FLUSH/SHUTDOWN! */
    ConfigInfo->Dma32BitAddresses       = TRUE;
    ConfigInfo->MapBuffers              = TRUE;
    ConfigInfo->NeedPhysicalAddresses   = TRUE;
    ConfigInfo->TaggedQueuing           = TRUE;
    ConfigInfo->AutoRequestSense        = TRUE;
    ConfigInfo->MultipleRequestPerLu    = TRUE;
    ConfigInfo->MaximumNumberOfTargets  = MAX_TARGETS;

    /* Allocate contiguous non-paged physical DMA pool */
    ext->uncached_raw = (uint8_t *)ScsiPortGetUncachedExtension(ext, ConfigInfo, UNCACHED_ALLOC_BYTES);
    if (!ext->uncached_raw) {
        dbg_puts("[vioscsi9] ERROR: ScsiPortGetUncachedExtension failed!\r\n");
        return SP_RETURN_ERROR;
    }

    raw_pa = ScsiPortGetPhysicalAddress(ext, NULL, ext->uncached_raw, &phys_len);
    if (raw_pa.HighPart != 0) {
        dbg_puts("[vioscsi9] ERROR: uncached DMA above 4GB!\r\n");
        return SP_RETURN_ERROR;
    }

    align_adj = (4096U - (raw_pa.LowPart & 4095U)) & 4095U;
    ext->dma_base_virt = ext->uncached_raw + align_adj;
    ext->dma_base_phys = raw_pa.LowPart + align_adj;

    /* Verify every usable 4KB page of our aligned DMA pool is physically contiguous */
    {
        uint32_t npages = UNCACHED_USE_BYTES / 4096U;
        uint32_t p;
        for (p = 0; p < npages; p++) {
            ULONG plen = 0;
            SCSI_PHYSICAL_ADDRESS ppa = ScsiPortGetPhysicalAddress(
                ext, NULL, ext->dma_base_virt + p * 4096U, &plen);
            if (ppa.HighPart != 0 || ppa.LowPart != ext->dma_base_phys + p * 4096U) {
                dbg_puts("[vioscsi9] ERROR: DMA page ");
                dbg_hex8((uint8_t)p);
                dbg_puts(" non-contiguous! got=0x");
                dbg_hex32(ppa.LowPart);
                dbg_puts(" exp=0x");
                dbg_hex32(ext->dma_base_phys + p * 4096U);
                dbg_puts("\r\n");
                return SP_RETURN_ERROR;
            }
        }
        dbg_puts("[vioscsi9] Verified ");
        dbg_hex8((uint8_t)npages);
        dbg_puts(" contiguous 4KB DMA pages at phys 0x");
        dbg_hex32(ext->dma_base_phys);
        dbg_puts("\r\n");
    }

    return SP_RETURN_FOUND;
}

static BOOLEAN NTAPI HwInitialize(PVOID HwDeviceExtension)
{
    vioscsi_ext_t *ext = (vioscsi_ext_t *)HwDeviceExtension;
    dbg_puts("[vioscsi9] HwInitialize\r\n");
    return vioscsi_init_hw(ext);
}

static BOOLEAN NTAPI HwResetBus(PVOID HwDeviceExtension, ULONG PathId)
{
    vioscsi_ext_t *ext = (vioscsi_ext_t *)HwDeviceExtension;
    uint16_t i;

    ext->stat_resets++;
    dbg_puts("[vioscsi9] HwResetBus path=");
    dbg_hex32(PathId);
    dbg_puts(" inflight=");
    dbg_hex8((uint8_t)ext->inflight_count);
    dbg_puts("\r\n");

    /* 1. Halt VirtIO DMA FIRST so QEMU cannot touch freed SRB buffers! */
    vioscsi_stop_hw(ext);

    /* 2. Clear driver slot tracking before completing requests back to ScsiPort */
    for (i = 0; i < MAX_CMD_SLOTS; i++) {
        ext->slots[i].srb        = NULL;
        ext->slots[i].in_use     = 0;
        ext->slots[i].is_flush   = 0;
        ext->slots[i].is_readcap = 0;
        ext->slots[i].tag        = 0;
    }
    for (i = 0; i < MAX_TARGETS; i++) {
        if (ext->target_is_cdrom[i]) {
            ext->cdrom_need_readcap[i] = 1;
        }
    }
    ext->inflight_count = 0;
    ext->queue_paused   = 0;

    /* 3. Complete all pending SRBs on this bus with SRB_STATUS_BUS_RESET */
    ScsiPortCompleteRequest(ext, (UCHAR)PathId, SP_UNTAGGED, SP_UNTAGGED, SRB_STATUS_BUS_RESET);

    /* 4. Re-initialize VirtIO queues & device */
    vioscsi_init_hw(ext);

    ScsiPortNotification(NextRequest, ext, NULL);
    return TRUE;
}

static BOOLEAN NTAPI HwAdapterState(
    PVOID HwDeviceExtension,
    PVOID Context,
    BOOLEAN SaveState)
{
    vioscsi_ext_t *ext = (vioscsi_ext_t *)HwDeviceExtension;
    (void)Context;

    if (SaveState) {
        dbg_puts("[vioscsi9] HwAdapterState SaveState=1\r\n");
        return TRUE;
    }

    dbg_puts("[vioscsi9] HwAdapterState SaveState=0 (quiesce & reset)\r\n");
    dbg_dump_stats(ext, "adapter_state");

    if (ext->initialized && ext->io_base) {
        /* Drain any in-flight disk I/O up to 500ms before handing off to BIOS/DOS */
        uint32_t wait;
        for (wait = 0; wait < 5000 && ext->inflight_count > 0; wait++) {
            vioscsi_drain_requestq(ext, FALSE);
            if (ext->inflight_count == 0) {
                break;
            }
            ScsiPortStallExecution(100);
        }
        vioscsi_stop_hw(ext);

        /* Restore SeaBIOS's VirtIO-SCSI virtqueue & device state so real-mode INT 13h
         * works cleanly during Start->Restart, Shut Down, and Restart in MS-DOS mode! */
        if (ext->bios_saved && ext->bios_pfn[VIRTIO_SCSI_VQ_REQUEST] != 0) {
            uint16_t q;
            BOOLEAN any_restored = FALSE;

            vio_w8(ext, VIRTIO_PCI_STATUS, VIRTIO_STATUS_ACKNOWLEDGE);
            vio_w8(ext, VIRTIO_PCI_STATUS, VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER);
            vio_w32(ext, VIRTIO_PCI_GUEST_FEATURES, ext->bios_features);

            for (q = 0; q < VIRTIO_SCSI_NUM_QUEUES; q++) {
                if (ext->bios_pfn[q] == 0) {
                    continue;
                }
                if (ext->bios_vq_verified[q] && ext->bios_vq_virt[q]) {
                    uint8_t *base      = ext->bios_vq_virt[q];
                    uint16_t qsz       = ext->bios_qsize[q];
                    uint32_t used_off  = vring_used_offset(qsz);
                    uint32_t meta_off  = used_off + 4U + (uint32_t)qsz * 8U;
                    vring_desc_t  *bdesc  = (vring_desc_t *)base;
                    vring_avail_t *bavail = (vring_avail_t *)(base + (uint32_t)qsz * sizeof(vring_desc_t));
                    vring_used_t  *bused  = (vring_used_t *)(base + used_off);
                    uint16_t k;

                    /* Re-sync SeaBIOS's ring & struct vring_virtqueue indices to 0
                     * so they match QEMU's freshly reset last_avail_idx=0 / used_idx=0! */
                    for (k = 0; k < qsz; k++) {
                        bdesc[k].addr  = 0;
                        bdesc[k].len   = 0;
                        bdesc[k].flags = 0;
                        bdesc[k].next  = (uint16_t)((k + 1 < qsz) ? (k + 1) : 0);
                    }
                    bavail->flags = VRING_AVAIL_F_NO_INTERRUPT;
                    bavail->idx   = 0;
                    bused->flags  = 0;
                    bused->idx    = 0;
                    *(volatile uint16_t *)(base + meta_off + 16) = 0; /* free_head = 0 */
                    *(volatile uint16_t *)(base + meta_off + 18) = 0; /* last_used_idx = 0 */
                    mb();
                }
                vio_w16(ext, VIRTIO_PCI_QUEUE_SEL, q);
                vio_w32(ext, VIRTIO_PCI_QUEUE_PFN, ext->bios_pfn[q]);
                any_restored = TRUE;
            }

            if (any_restored) {
                (void)vio_r8(ext, VIRTIO_PCI_ISR);
                mb();
                vio_w8(ext, VIRTIO_PCI_STATUS,
                       VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_DRIVER_OK);
                dbg_puts("[vioscsi9] Restored SeaBIOS VirtIO-SCSI ring -> INT 13h ready!\r\n");
            }
        }
    }

    return TRUE;
}

/* Submit a single SCSI command (either normal EXECUTE_SCSI, synthetic SYNCHRONIZE CACHE,
 * or synthetic READ CAPACITY (10) prefix to keep QEMU scsi-cd max_lba synced after hot-insert) */
static BOOLEAN vioscsi_submit_cmd(vioscsi_ext_t *ext, PSCSI_REQUEST_BLOCK Srb,
                                  BOOLEAN is_flush, BOOLEAN skip_readcap)
{
    virtqueue_t *vq = &ext->vq[VIRTIO_SCSI_VQ_REQUEST];
    int slot_idx = -1;
    int i;
    cmd_slot_t *slot;
    uint8_t is_data_in = 0, is_data_out = 0;
    uint8_t do_readcap = 0;
    uint32_t *sg_addrs = ext->sg_addrs;
    uint32_t *sg_lens  = ext->sg_lens;
    uint32_t sg_count = 0;
    uint32_t need_descs;
    int16_t head_desc, prev_desc, cur_desc;
    uint32_t req_phys, resp_phys;
    uint8_t cdb0 = is_flush ? 0x35 : Srb->Cdb[0];

    /* QEMU scsi-cd only updates s->qdev.max_lba on READ CAPACITY (10), whereas Win98SE
     * CDFS/CDVSD issues READ TOC (0x43) + READ(12) (0xA8) after hot-insert without ever
     * issuing READ CAPACITY (0x25) — causing LBA 16 to fail with 05/21/00 ("Audio CD")!
     * Prepend an async internal READ CAPACITY (10) before READ TOC or first READ after media change. */
    if (!is_flush && !skip_readcap && Srb->TargetId < MAX_TARGETS &&
        ext->target_is_cdrom[Srb->TargetId]) {
        if (cdb0 == 0x43 ||
            (ext->cdrom_need_readcap[Srb->TargetId] &&
             (cdb0 == 0x08 || cdb0 == 0x28 || cdb0 == 0xA8 || cdb0 == 0xBE))) {
            do_readcap = 1;
        }
    }

    /* Allocate a free command slot */
    for (i = 0; i < MAX_CMD_SLOTS; i++) {
        if (!ext->slots[i].in_use) {
            slot_idx = i;
            break;
        }
    }
    if (slot_idx < 0) {
        ext->stat_busy++;
        ext->queue_paused = 1;
        Srb->SrbStatus = SRB_STATUS_BUSY;
        ScsiPortNotification(RequestComplete, ext, Srb);
        return TRUE;
    }

    if (do_readcap) {
        slot = &ext->slots[slot_idx];
        need_descs = 3; /* req + resp + 8-byte scratch */
        if (vq->num_free < need_descs) {
            ext->stat_busy++;
            ext->queue_paused = 1;
            Srb->SrbStatus = SRB_STATUS_BUSY;
            ScsiPortNotification(RequestComplete, ext, Srb);
            return TRUE;
        }

        slot->in_use     = 1;
        slot->is_flush   = 0;
        slot->is_readcap = 1;
        slot->orig_op    = 0x25;
        slot->srb        = Srb;
        slot->tag        = (uint64_t)(++ext->cmd_counter);

        zero_mem(slot->dma, sizeof(vioscsi_dma_slot_t));
        slot->dma->req.lun[0]    = 1;
        slot->dma->req.lun[1]    = Srb->TargetId;
        slot->dma->req.lun[2]    = (uint8_t)(((Srb->Lun >> 8) & 0x3F) | 0x40);
        slot->dma->req.lun[3]    = (uint8_t)(Srb->Lun & 0xFF);
        slot->dma->req.tag       = slot->tag;
        slot->dma->req.task_attr = VIRTIO_SCSI_S_SIMPLE;
        slot->dma->req.cdb[0]    = 0x25; /* READ CAPACITY (10) */

        req_phys  = slot->dma_phys + (uint32_t)offsetof(vioscsi_dma_slot_t, req);
        resp_phys = slot->dma_phys + (uint32_t)offsetof(vioscsi_dma_slot_t, resp);

        head_desc = vq_alloc_desc(vq);
        vq->desc[head_desc].addr  = (uint64_t)req_phys;
        vq->desc[head_desc].len   = sizeof(virtio_scsi_cmd_req_t);
        vq->desc[head_desc].flags = VRING_DESC_F_NEXT;

        prev_desc = vq_alloc_desc(vq);
        vq->desc[head_desc].next  = (uint16_t)prev_desc;
        vq->desc[prev_desc].addr  = (uint64_t)resp_phys;
        vq->desc[prev_desc].len   = sizeof(virtio_scsi_cmd_resp_t);
        vq->desc[prev_desc].flags = VRING_DESC_F_WRITE | VRING_DESC_F_NEXT;

        cur_desc = vq_alloc_desc(vq);
        vq->desc[prev_desc].next = (uint16_t)cur_desc;
        vq->desc[cur_desc].addr  = (uint64_t)(slot->dma_phys + (uint32_t)offsetof(vioscsi_dma_slot_t, scratch));
        vq->desc[cur_desc].len   = 8;
        vq->desc[cur_desc].flags = VRING_DESC_F_WRITE;
        vq->desc[cur_desc].next  = 0;

        vq->desc_to_slot[head_desc] = (int16_t)slot_idx;
        ext->inflight_count++;
        if (ext->inflight_count > ext->stat_max_depth) {
            ext->stat_max_depth = ext->inflight_count;
        }

        {
            uint16_t aidx = vq->avail->idx;
            vq->avail->ring[aidx & (vq->qsize - 1)] = (uint16_t)head_desc;
            mb();
            vq->avail->idx = (uint16_t)(aidx + 1);
            mb();
            vio_w16(ext, VIRTIO_PCI_QUEUE_NOTIFY, VIRTIO_SCSI_VQ_REQUEST);
        }
        /* Hold off NextRequest/NextLuRequest until READ CAPACITY completes so guest READs stay ordered behind it */
        return TRUE;
    }

    /* Resolve data direction & build coalesced physical scatter-gather list */
    if (!is_flush && Srb->DataTransferLength > 0) {
        ULONG dir_flags = Srb->SrbFlags & SRB_FLAGS_UNSPECIFIED_DIRECTION;
        if (dir_flags == SRB_FLAGS_UNSPECIFIED_DIRECTION) {
            if (scsi_cdb_is_data_out(cdb0)) {
                is_data_out = 1;
            } else {
                is_data_in = 1;
            }
        } else if (dir_flags == SRB_FLAGS_DATA_OUT) {
            is_data_out = 1;
        } else if (dir_flags == SRB_FLAGS_DATA_IN) {
            is_data_in = 1;
        }
    }

    if (is_data_in || is_data_out) {
        uint32_t rem = Srb->DataTransferLength;
        PUCHAR vptr  = (PUCHAR)Srb->DataBuffer;

        if (!vptr) {
            ext->stat_errors++;
            Srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
            ScsiPortNotification(RequestComplete, ext, Srb);
            ScsiPortNotification(NextRequest, ext, NULL);
            return TRUE;
        }

        while (rem > 0) {
            ULONG seg_len = 0;
            SCSI_PHYSICAL_ADDRESS pa = ScsiPortGetPhysicalAddress(ext, Srb, vptr, &seg_len);

            if (seg_len == 0 || pa.HighPart != 0) {
                ext->stat_errors++;
                if (ext->stat_err_logs < 24) {
                    ext->stat_err_logs++;
                    dbg_puts("[vioscsi9] ERROR: bad phys addr len=0x");
                    dbg_hex32(seg_len);
                    dbg_puts(" hi=0x");
                    dbg_hex32(pa.HighPart);
                    dbg_puts("\r\n");
                }
                Srb->SrbStatus = SRB_STATUS_INTERNAL_ERROR;
                ScsiPortNotification(RequestComplete, ext, Srb);
                ScsiPortNotification(NextRequest, ext, NULL);
                return TRUE;
            }
            if (seg_len > rem) {
                seg_len = rem;
            }

            ext->stat_sg_raw++;

            /* Coalesce physically contiguous 4KB pages into a single VirtIO descriptor */
            if (sg_count > 0 &&
                sg_addrs[sg_count - 1] + sg_lens[sg_count - 1] == pa.LowPart &&
                sg_lens[sg_count - 1] <= (0xFFFFFFFFU - seg_len)) {
                sg_lens[sg_count - 1] += seg_len;
                ext->stat_sg_merged++;
            } else {
                if (sg_count >= ext->effective_max_sg || sg_count >= MAX_DATA_SG) {
                    ext->stat_errors++;
                    dbg_puts("[vioscsi9] ERROR: SG overflow len=0x");
                    dbg_hex32(Srb->DataTransferLength);
                    dbg_puts(" sg=");
                    dbg_hex8((uint8_t)sg_count);
                    dbg_puts("\r\n");
                    Srb->SrbStatus = SRB_STATUS_DATA_OVERRUN;
                    ScsiPortNotification(RequestComplete, ext, Srb);
                    ScsiPortNotification(NextRequest, ext, NULL);
                    return TRUE;
                }
                sg_addrs[sg_count] = pa.LowPart;
                sg_lens[sg_count]  = seg_len;
                sg_count++;
            }

            vptr += seg_len;
            rem  -= seg_len;
        }
    }

    need_descs = 2 + sg_count;
    if (vq->num_free < need_descs) {
        ext->stat_busy++;
        ext->queue_paused = 1;
        Srb->SrbStatus = SRB_STATUS_BUSY;
        ScsiPortNotification(RequestComplete, ext, Srb);
        return TRUE;
    }

    /* Populate command slot & VirtIO-SCSI request header */
    slot = &ext->slots[slot_idx];
    slot->in_use     = 1;
    slot->is_flush   = is_flush ? 1 : 0;
    slot->is_readcap = 0;
    slot->orig_op    = cdb0;
    slot->srb      = Srb;
    slot->tag      = (uint64_t)(++ext->cmd_counter);

    zero_mem(slot->dma, sizeof(vioscsi_dma_slot_t));
    slot->dma->req.lun[0] = 1;
    slot->dma->req.lun[1] = Srb->TargetId;
    slot->dma->req.lun[2] = (uint8_t)(((Srb->Lun >> 8) & 0x3F) | 0x40);
    slot->dma->req.lun[3] = (uint8_t)(Srb->Lun & 0xFF);
    slot->dma->req.tag    = slot->tag;

    if (!is_flush && (Srb->SrbFlags & SRB_FLAGS_QUEUE_ACTION_ENABLE)) {
        if (Srb->QueueAction == SRB_HEAD_OF_QUEUE_TAG_REQUEST) {
            slot->dma->req.task_attr = VIRTIO_SCSI_S_HEAD;
        } else if (Srb->QueueAction == SRB_ORDERED_QUEUE_TAG_REQUEST) {
            slot->dma->req.task_attr = VIRTIO_SCSI_S_ORDERED;
        } else {
            slot->dma->req.task_attr = VIRTIO_SCSI_S_SIMPLE;
        }
    } else {
        slot->dma->req.task_attr = VIRTIO_SCSI_S_SIMPLE;
    }

    if (is_flush) {
        /* 10-byte SYNCHRONIZE CACHE (10) */
        slot->dma->req.cdb[0] = 0x35;
    } else {
        uint32_t cdb_len = Srb->CdbLength;
        if (cdb_len > sizeof(Srb->Cdb)) {
            cdb_len = sizeof(Srb->Cdb);
        }
        if (cdb_len > VIRTIO_SCSI_CDB_SIZE) {
            cdb_len = VIRTIO_SCSI_CDB_SIZE;
        }
        copy_mem(slot->dma->req.cdb, Srb->Cdb, cdb_len);
    }

    req_phys  = slot->dma_phys + (uint32_t)offsetof(vioscsi_dma_slot_t, req);
    resp_phys = slot->dma_phys + (uint32_t)offsetof(vioscsi_dma_slot_t, resp);

    /*
     * VirtIO-SCSI spec descriptor order:
     *   All device-readable descriptors FIRST, all device-writable descriptors SECOND!
     */
    head_desc = vq_alloc_desc(vq);
    vq->desc[head_desc].addr  = (uint64_t)req_phys;
    vq->desc[head_desc].len   = sizeof(virtio_scsi_cmd_req_t);
    vq->desc[head_desc].flags = VRING_DESC_F_NEXT;
    prev_desc = head_desc;

    if (is_data_out) {
        for (i = 0; i < (int)sg_count; i++) {
            cur_desc = vq_alloc_desc(vq);
            vq->desc[prev_desc].next = (uint16_t)cur_desc;
            vq->desc[cur_desc].addr  = (uint64_t)sg_addrs[i];
            vq->desc[cur_desc].len   = sg_lens[i];
            vq->desc[cur_desc].flags = VRING_DESC_F_NEXT;
            prev_desc = cur_desc;
        }
        cur_desc = vq_alloc_desc(vq);
        vq->desc[prev_desc].next = (uint16_t)cur_desc;
        vq->desc[cur_desc].addr  = (uint64_t)resp_phys;
        vq->desc[cur_desc].len   = sizeof(virtio_scsi_cmd_resp_t);
        vq->desc[cur_desc].flags = VRING_DESC_F_WRITE;
        vq->desc[cur_desc].next  = 0;
    } else {
        cur_desc = vq_alloc_desc(vq);
        vq->desc[prev_desc].next = (uint16_t)cur_desc;
        vq->desc[cur_desc].addr  = (uint64_t)resp_phys;
        vq->desc[cur_desc].len   = sizeof(virtio_scsi_cmd_resp_t);
        vq->desc[cur_desc].flags = VRING_DESC_F_WRITE | (is_data_in ? VRING_DESC_F_NEXT : 0);
        vq->desc[cur_desc].next  = 0;
        prev_desc = cur_desc;

        if (is_data_in) {
            for (i = 0; i < (int)sg_count; i++) {
                cur_desc = vq_alloc_desc(vq);
                vq->desc[prev_desc].next = (uint16_t)cur_desc;
                vq->desc[cur_desc].addr  = (uint64_t)sg_addrs[i];
                vq->desc[cur_desc].len   = sg_lens[i];
                vq->desc[cur_desc].flags = VRING_DESC_F_WRITE | ((i + 1 < (int)sg_count) ? VRING_DESC_F_NEXT : 0);
                vq->desc[cur_desc].next  = 0;
                prev_desc = cur_desc;
            }
        }
    }

    vq->desc_to_slot[head_desc] = (int16_t)slot_idx;
    ext->inflight_count++;
    if (ext->inflight_count > ext->stat_max_depth) {
        ext->stat_max_depth = ext->inflight_count;
    }

    if (ext->cmd_counter <= 16) {
        dbg_puts("[vioscsi9] cmd#");
        dbg_hex8((uint8_t)ext->cmd_counter);
        dbg_puts(" T=");
        dbg_hex8(Srb->TargetId);
        dbg_puts(" L=");
        dbg_hex8(Srb->Lun);
        dbg_puts(" op=0x");
        dbg_hex8(cdb0);
        dbg_puts(" len=0x");
        dbg_hex32(Srb->DataTransferLength);
        dbg_puts(" sg=");
        dbg_hex8((uint8_t)sg_count);
        dbg_puts("\r\n");
    } else if ((ext->cmd_counter & 0x0FFFU) == 0) {
        dbg_dump_stats(ext, "milestone");
    }

    /* Publish descriptor chain to avail ring and ring doorbell */
    {
        uint16_t aidx = vq->avail->idx;
        vq->avail->ring[aidx & (vq->qsize - 1)] = (uint16_t)head_desc;
        mb();
        vq->avail->idx = (uint16_t)(aidx + 1);
        mb();
        vio_w16(ext, VIRTIO_PCI_QUEUE_NOTIFY, VIRTIO_SCSI_VQ_REQUEST);
    }

    /* Pipeline next request if we still have healthy slot & descriptor headroom */
    if (ext->inflight_count < MAX_CMD_SLOTS && vq->num_free >= VQ_RESUME_HEADROOM) {
        if (!is_flush && (Srb->SrbFlags & SRB_FLAGS_QUEUE_ACTION_ENABLE)) {
            ScsiPortNotification(NextLuRequest, ext, Srb->PathId, Srb->TargetId, Srb->Lun);
        } else {
            ScsiPortNotification(NextRequest, ext, NULL);
        }
    } else {
        ext->queue_paused = 1;
    }

    return TRUE;
}

static BOOLEAN NTAPI HwStartIo(PVOID HwDeviceExtension, PSCSI_REQUEST_BLOCK Srb)
{
    vioscsi_ext_t *ext = (vioscsi_ext_t *)HwDeviceExtension;
    int i;

    switch (Srb->Function) {
    case SRB_FUNCTION_EXECUTE_SCSI:
        if (!ext->initialized) {
            Srb->SrbStatus = SRB_STATUS_ERROR;
            ScsiPortNotification(RequestComplete, ext, Srb);
            ScsiPortNotification(NextRequest, ext, NULL);
            return TRUE;
        }
        if (Srb->PathId != 0 || Srb->TargetId >= MAX_TARGETS || Srb->Lun >= MAX_LUNS) {
            Srb->SrbStatus = SRB_STATUS_SELECTION_TIMEOUT;
            ScsiPortNotification(RequestComplete, ext, Srb);
            ScsiPortNotification(NextRequest, ext, NULL);
            return TRUE;
        }
        return vioscsi_submit_cmd(ext, Srb, FALSE, FALSE);

    case SRB_FUNCTION_FLUSH:
    case SRB_FUNCTION_SHUTDOWN:
        if (Srb->Function == SRB_FUNCTION_SHUTDOWN) {
            ext->stat_shutdowns++;
            if (ext->stat_shutdowns == 1) {
                dbg_dump_stats(ext, "shutdown");
            }
        } else {
            ext->stat_flushes++;
        }
        if (ext->initialized && Srb->PathId == 0 &&
            Srb->TargetId < MAX_TARGETS && ext->target_is_disk[Srb->TargetId] &&
            ext->inflight_count < MAX_CMD_SLOTS &&
            ext->vq[VIRTIO_SCSI_VQ_REQUEST].num_free >= 2) {
            return vioscsi_submit_cmd(ext, Srb, TRUE, TRUE);
        }
        Srb->SrbStatus = SRB_STATUS_SUCCESS;
        ScsiPortNotification(RequestComplete, ext, Srb);
        ScsiPortNotification(NextRequest, ext, NULL);
        return TRUE;

    case SRB_FUNCTION_FLUSH_QUEUE:
        Srb->SrbStatus = SRB_STATUS_SUCCESS;
        ScsiPortNotification(RequestComplete, ext, Srb);
        ScsiPortNotification(NextRequest, ext, NULL);
        return TRUE;

    case SRB_FUNCTION_RESET_BUS:
        HwResetBus(ext, Srb->PathId);
        Srb->SrbStatus = SRB_STATUS_SUCCESS;
        ScsiPortNotification(RequestComplete, ext, Srb);
        return TRUE;

    case SRB_FUNCTION_ABORT_COMMAND: {
        PSCSI_REQUEST_BLOCK target_srb = Srb->NextSrb;
        uint64_t abort_tag = 0;
        BOOLEAN found = FALSE;

        for (i = 0; i < MAX_CMD_SLOTS; i++) {
            if (ext->slots[i].in_use && ext->slots[i].srb == target_srb) {
                abort_tag = ext->slots[i].tag;
                found = TRUE;
                break;
            }
        }
        if (found) {
            uint8_t r = vioscsi_send_tmf(ext, VIRTIO_SCSI_T_TMF_ABORT_TASK,
                                         Srb->TargetId, Srb->Lun, abort_tag);
            vioscsi_drain_requestq(ext, TRUE);
            Srb->SrbStatus = (r == VIRTIO_SCSI_S_FUNCTION_COMPLETE ||
                              r == VIRTIO_SCSI_S_FUNCTION_SUCCEEDED)
                             ? SRB_STATUS_SUCCESS : SRB_STATUS_ABORT_FAILED;
        } else {
            Srb->SrbStatus = SRB_STATUS_ABORT_FAILED;
        }
        ScsiPortNotification(RequestComplete, ext, Srb);
        ScsiPortNotification(NextRequest, ext, NULL);
        return TRUE;
    }

    case SRB_FUNCTION_RESET_DEVICE:
    case SRB_FUNCTION_RESET_LOGICAL_UNIT: {
        uint8_t r = vioscsi_send_tmf(ext, VIRTIO_SCSI_T_TMF_LOGICAL_UNIT_RESET,
                                     Srb->TargetId, Srb->Lun, 0);
        BOOLEAN still_busy = FALSE;
        if (r == VIRTIO_SCSI_S_FUNCTION_COMPLETE || r == VIRTIO_SCSI_S_FUNCTION_SUCCEEDED) {
            vioscsi_drain_requestq(ext, TRUE);
            for (i = 0; i < MAX_CMD_SLOTS; i++) {
                if (ext->slots[i].in_use && ext->slots[i].srb &&
                    ext->slots[i].srb->TargetId == Srb->TargetId &&
                    ext->slots[i].srb->Lun == Srb->Lun) {
                    still_busy = TRUE;
                    break;
                }
            }
        } else {
            still_busy = TRUE;
        }
        if (!still_busy) {
            Srb->SrbStatus = SRB_STATUS_SUCCESS;
            ScsiPortNotification(RequestComplete, ext, Srb);
            ScsiPortNotification(NextRequest, ext, NULL);
        } else {
            HwResetBus(ext, Srb->PathId);
            Srb->SrbStatus = SRB_STATUS_SUCCESS;
            ScsiPortNotification(RequestComplete, ext, Srb);
        }
        return TRUE;
    }

    default:
        Srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
        ScsiPortNotification(RequestComplete, ext, Srb);
        ScsiPortNotification(NextRequest, ext, NULL);
        return TRUE;
    }
}

static BOOLEAN NTAPI HwInterrupt(PVOID HwDeviceExtension)
{
    vioscsi_ext_t *ext = (vioscsi_ext_t *)HwDeviceExtension;
    uint8_t isr;

    if (!ext->initialized || !ext->io_base) {
        return FALSE;
    }

    /* Read-and-clear VirtIO PCI ISR status register */
    isr = vio_r8(ext, VIRTIO_PCI_ISR);
    if (!(isr & 0x03)) {
        return FALSE; /* Shared IRQ belonged to another PCI device */
    }

    if (isr & 0x01) {
        vioscsi_drain_requestq(ext, TRUE);
    }

    return TRUE;
}

/* -------------------------------------------------------------------------
 * DriverEntry
 * ------------------------------------------------------------------------- */
ULONG NTAPI DriverEntry(PVOID DriverObject, PVOID Argument2)
{
    HW_INITIALIZATION_DATA init_data;
    static char vendor_id[] = "1AF4";
    static char device_id[] = "1004";
    ULONG hw_context = 0;
    ULONG status;

    dbg_puts("\r\n[vioscsi9] v0.2.2 DriverEntry loaded at 0x");
    dbg_hex32((uint32_t)(uintptr_t)&DriverEntry);
    dbg_puts("\r\n");

    zero_mem(&init_data, sizeof(init_data));

    /* Exact NT4 / Win98 size (0x4C) rather than Win2K sizeof (0x50) */
    init_data.HwInitializationDataSize = WIN98_HW_INIT_DATA_SIZE;
    init_data.AdapterInterfaceType     = PCIBus;
    init_data.HwInitialize             = HwInitialize;
    init_data.HwStartIo                = HwStartIo;
    init_data.HwInterrupt              = HwInterrupt;
    init_data.HwFindAdapter            = HwFindAdapter;
    init_data.HwResetBus               = HwResetBus;
    init_data.HwAdapterState           = HwAdapterState;
    init_data.DeviceExtensionSize      = sizeof(vioscsi_ext_t);
    init_data.SpecificLuExtensionSize  = 0;
    init_data.SrbExtensionSize         = 0;
    init_data.NumberOfAccessRanges     = 2;
    init_data.MapBuffers               = TRUE;
    init_data.NeedPhysicalAddresses    = TRUE;
    init_data.TaggedQueuing            = TRUE;
    init_data.AutoRequestSense         = TRUE;
    init_data.MultipleRequestPerLu     = TRUE;
    init_data.ReceiveEvent             = FALSE;
    init_data.VendorIdLength           = 4;
    init_data.VendorId                 = vendor_id;
    init_data.DeviceIdLength           = 4;
    init_data.DeviceId                 = device_id;

    status = ScsiPortInitialize(DriverObject, Argument2, &init_data, &hw_context);
    dbg_puts("[vioscsi9] ScsiPortInitialize(1AF4:1004) returned 0x");
    dbg_hex32(status);
    dbg_puts("\r\n");

    if (status != 0) {
        init_data.VendorIdLength = 0;
        init_data.VendorId       = NULL;
        init_data.DeviceIdLength = 0;
        init_data.DeviceId       = NULL;
        hw_context = 0;
        status = ScsiPortInitialize(DriverObject, Argument2, &init_data, &hw_context);
        dbg_puts("[vioscsi9] ScsiPortInitialize(wildcard) returned 0x");
        dbg_hex32(status);
        dbg_puts("\r\n");
    }

    return status;
}
