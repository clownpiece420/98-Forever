/*
 * vionet9.sys v0.1.0 - Native VirtIO-Net NDIS 4.0 Miniport Driver for Windows 98 SE / Me
 *
 * Architecture:
 *   - Standard 32-bit PE NT-native NDIS 4.0 miniport loaded by stock Win98SE NDIS.VXD
 *   - Imports STRICTLY from NDIS.SYS (zero HAL.dll / ntoskrnl / WDMSTUB dependencies)
 *   - VirtIO 0.9.5 Legacy PCI BAR0 I/O + Split Virtqueues (RX VQ0 + TX VQ1) + Shared PCI INTx
 *   - 64 pre-posted 2KB RX DMA buffers + 64 2KB TX DMA buffers (allocated in 32KB contiguous chunks)
 *   - Full-lookahead EthFilterDprIndicateReceive + MiniportTransferData fallback
 *   - Live link-state reporting (VIRTIO_NET_F_STATUS) + software multicast/filter support
 *   - Clean MiniportShutdown & MiniportHalt DMA teardown
 *   - Ring-0 diagnostics on QEMU ISA debugcon port 0xE9
 */

#include <stdint.h>
#include <stddef.h>
#include "../vioscsi9x/virtio.h"
#include "ndis9x.h"

/* PCI Configuration Space constants */
#define PCI_CFG_COMMAND         0x04
#define PCI_CMD_IO_SPACE        0x0001
#define PCI_CMD_BUS_MASTER      0x0004
#define PCI_CMD_INTX_DIS        0x0400

/* Ring & Packet Buffer Geometry (supports qsize up to 1024 for QEMU 10.0+) */
#define MAX_VQ_SIZE             1024
#define MAX_DMA_RING_BYTES      32768   /* Covers qsize up to 1024 (8 x 4KB pages) */
#define RING_ALLOC_BYTES        (MAX_DMA_RING_BYTES + 4096)

#define BUF_SLOT_SIZE           2048    /* >= 10B virtio_net_hdr + 1518B Eth frame, never crosses 4KB */
#define CHUNK_SLOTS             16      /* 16 * 2048 = 32 KB per contiguous allocation */
#define CHUNK_BYTES             (CHUNK_SLOTS * BUF_SLOT_SIZE)
#define NUM_RX_CHUNKS           4       /* 64 RX buffers (128 KB) */
#define NUM_TX_CHUNKS           4       /* 64 TX buffers (128 KB) */
#define NUM_RX_BUFS             (NUM_RX_CHUNKS * CHUNK_SLOTS)
#define NUM_TX_BUFS             (NUM_TX_CHUNKS * CHUNK_SLOTS)

#define ETH_ADDR_LEN            6
#define ETH_HEADER_LEN          14
#define ETH_MIN_FRAME_LEN       60
#define ETH_MAX_DATA_LEN        1500
#define ETH_MAX_FRAME_LEN       1518
#define MAX_MULTICAST_ADDRS     32

typedef struct {
    uint8_t               *va;
    NDIS_PHYSICAL_ADDRESS  pa;
} dma_chunk_t;

typedef struct {
    uint16_t       queue_idx;
    uint16_t       qsize;
    uint8_t       *raw_va;
    NDIS_PHYSICAL_ADDRESS raw_pa;
    uint8_t       *ring_virt;
    uint32_t       ring_phys;
    vring_desc_t  *desc;
    vring_avail_t *avail;
    vring_used_t  *used;
    uint16_t       free_head;
    uint16_t       num_free;
    uint16_t       last_used_idx;
    int16_t        desc_to_buf[MAX_VQ_SIZE];
} net_vq_t;

typedef struct {
    NDIS_HANDLE             adapter_handle;
    uint32_t                io_port_base;
    uint32_t                io_port_len;
    PVOID                   io_mapped;
    uint16_t                io_port;
    uint32_t                irq_vector;
    uint32_t                irq_level;
    NDIS_MINIPORT_INTERRUPT irq_obj;

    BOOLEAN                 io_registered;
    BOOLEAN                 irq_registered;
    BOOLEAN                 map_regs_allocated;
    BOOLEAN                 shutdown_registered;
    BOOLEAN                 hw_ready;

    uint32_t                host_features;
    uint32_t                guest_features;
    uint8_t                 perm_mac[ETH_ADDR_LEN];
    uint8_t                 curr_mac[ETH_ADDR_LEN];
    uint8_t                 multicast_list[MAX_MULTICAST_ADDRS][ETH_ADDR_LEN];
    uint32_t                multicast_count;
    uint32_t                packet_filter;
    uint32_t                current_lookahead;
    BOOLEAN                 link_up;

    net_vq_t                vq[VIRTIO_NET_NUM_QUEUES];

    dma_chunk_t             rx_chunks[NUM_RX_CHUNKS];
    dma_chunk_t             tx_chunks[NUM_TX_CHUNKS];
    uint8_t                *rx_buf_va[NUM_RX_BUFS];
    uint32_t                rx_buf_pa[NUM_RX_BUFS];
    uint8_t                *tx_buf_va[NUM_TX_BUFS];
    uint32_t                tx_buf_pa[NUM_TX_BUFS];
    uint8_t                 tx_buf_busy[NUM_TX_BUFS];
    uint32_t                tx_inflight;
    BOOLEAN                 tx_stalled;

    volatile uint8_t        pending_isr;
    uint8_t                *cur_rx_frame;
    uint32_t                cur_rx_len;

    /* Statistics */
    uint32_t                stat_tx_ok;
    uint32_t                stat_rx_ok;
    uint32_t                stat_tx_err;
    uint32_t                stat_rx_err;
    uint32_t                stat_rx_nobuf;
    uint32_t                stat_rx_dropped;
    uint32_t                stat_tx_busy;
    uint32_t                stat_irqs;
} vionet_adapter_t;

/* Supported OID list */
static const NDIS_OID g_supported_oids[] = {
    OID_GEN_SUPPORTED_LIST,
    OID_GEN_HARDWARE_STATUS,
    OID_GEN_MEDIA_SUPPORTED,
    OID_GEN_MEDIA_IN_USE,
    OID_GEN_MAXIMUM_LOOKAHEAD,
    OID_GEN_MAXIMUM_FRAME_SIZE,
    OID_GEN_LINK_SPEED,
    OID_GEN_TRANSMIT_BUFFER_SPACE,
    OID_GEN_RECEIVE_BUFFER_SPACE,
    OID_GEN_TRANSMIT_BLOCK_SIZE,
    OID_GEN_RECEIVE_BLOCK_SIZE,
    OID_GEN_VENDOR_ID,
    OID_GEN_VENDOR_DESCRIPTION,
    OID_GEN_CURRENT_PACKET_FILTER,
    OID_GEN_CURRENT_LOOKAHEAD,
    OID_GEN_DRIVER_VERSION,
    OID_GEN_MAXIMUM_TOTAL_SIZE,
    OID_GEN_MAC_OPTIONS,
    OID_GEN_MEDIA_CONNECT_STATUS,
    OID_GEN_MAXIMUM_SEND_PACKETS,
    OID_GEN_VENDOR_DRIVER_VERSION,
    OID_GEN_XMIT_OK,
    OID_GEN_RCV_OK,
    OID_GEN_XMIT_ERROR,
    OID_GEN_RCV_ERROR,
    OID_GEN_RCV_NO_BUFFER,
    OID_802_3_PERMANENT_ADDRESS,
    OID_802_3_CURRENT_ADDRESS,
    OID_802_3_MULTICAST_LIST,
    OID_802_3_MAXIMUM_LIST_SIZE,
    OID_802_3_RCV_ERROR_ALIGNMENT,
    OID_802_3_XMIT_ONE_COLLISION,
    OID_802_3_XMIT_MORE_COLLISIONS
};

static const char g_vendor_desc[] = "Win98 VirtIO-Net Paravirtual Ethernet Adapter";

/* -------------------------------------------------------------------------
 * Freestanding Ring-0 Port 0xE9 Debug Logging & x86 Port I/O Helpers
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

static void dbg_mac(const uint8_t mac[ETH_ADDR_LEN])
{
    int i;
    for (i = 0; i < ETH_ADDR_LEN; i++) {
        if (i > 0) dbg_putc(':');
        dbg_hex8(mac[i]);
    }
}

static void zero_mem(void *dst, uint32_t len)
{
    uint8_t *p = (uint8_t *)dst;
    while (len--) *p++ = 0;
}

static void copy_mem(void *dst, const void *src, uint32_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (len--) *d++ = *s++;
}

static int mem_eq(const void *a, const void *b, uint32_t len)
{
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    while (len--) {
        if (*pa++ != *pb++) return 0;
    }
    return 1;
}

static inline void mb(void)
{
    __asm__ volatile("lock; addl $0, (%%esp)" ::: "memory", "cc");
}

/* Direct x86 Ring-0 I/O port helpers (zero HAL.dll dependency) */
static inline uint8_t vio_r8(vionet_adapter_t *ad, uint16_t off)
{
    uint8_t val;
    __asm__ volatile("inb %1, %0" : "=a"(val) : "Nd"((uint16_t)(ad->io_port + off)));
    return val;
}

static inline uint16_t vio_r16(vionet_adapter_t *ad, uint16_t off)
{
    uint16_t val;
    __asm__ volatile("inw %1, %0" : "=a"(val) : "Nd"((uint16_t)(ad->io_port + off)));
    return val;
}

static inline uint32_t vio_r32(vionet_adapter_t *ad, uint16_t off)
{
    uint32_t val;
    __asm__ volatile("inl %1, %0" : "=a"(val) : "Nd"((uint16_t)(ad->io_port + off)));
    return val;
}

static inline void vio_w8(vionet_adapter_t *ad, uint16_t off, uint8_t val)
{
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"((uint16_t)(ad->io_port + off)));
}

static inline void vio_w16(vionet_adapter_t *ad, uint16_t off, uint16_t val)
{
    __asm__ volatile("outw %0, %1" : : "a"(val), "Nd"((uint16_t)(ad->io_port + off)));
}

static inline void vio_w32(vionet_adapter_t *ad, uint16_t off, uint32_t val)
{
    __asm__ volatile("outl %0, %1" : : "a"(val), "Nd"((uint16_t)(ad->io_port + off)));
}

/* -------------------------------------------------------------------------
 * Virtqueue Management
 * ------------------------------------------------------------------------- */
static BOOLEAN vq_alloc_and_init(vionet_adapter_t *ad, uint16_t qidx)
{
    net_vq_t *vq = &ad->vq[qidx];
    uint16_t qsize;
    uint32_t total_sz, used_off, align_adj;
    uint16_t i;

    vio_w16(ad, VIRTIO_PCI_QUEUE_SEL, qidx);
    qsize = vio_r16(ad, VIRTIO_PCI_QUEUE_NUM);
    if (qsize == 0 || qsize > MAX_VQ_SIZE || (qsize & (qsize - 1)) != 0) {
        dbg_puts("[vionet9] ERROR: invalid qsize q=");
        dbg_hex8((uint8_t)qidx);
        dbg_puts(" sz=");
        dbg_hex16(qsize);
        dbg_puts("\r\n");
        return FALSE;
    }

    total_sz = vring_total_size(qsize);
    if (total_sz > MAX_DMA_RING_BYTES) {
        dbg_puts("[vionet9] ERROR: ring too large sz=0x");
        dbg_hex32(total_sz);
        dbg_puts("\r\n");
        return FALSE;
    }

    if (!vq->raw_va) {
        PVOID va = NULL;
        NDIS_PHYSICAL_ADDRESS pa;
        pa.QuadPart = 0;
        NdisMAllocateSharedMemory(ad->adapter_handle, RING_ALLOC_BYTES, FALSE, &va, &pa);
        if (!va || pa.HighPart != 0) {
            dbg_puts("[vionet9] ERROR: NdisMAllocateSharedMemory failed for vq");
            dbg_hex8((uint8_t)qidx);
            dbg_puts("\r\n");
            return FALSE;
        }
        vq->raw_va = (uint8_t *)va;
        vq->raw_pa = pa;
    }

    align_adj     = (4096U - (vq->raw_pa.LowPart & 4095U)) & 4095U;
    vq->ring_virt = vq->raw_va + align_adj;
    vq->ring_phys = vq->raw_pa.LowPart + align_adj;
    zero_mem(vq->ring_virt, total_sz);

    used_off          = vring_used_offset(qsize);
    vq->queue_idx     = qidx;
    vq->qsize         = qsize;
    vq->desc          = (vring_desc_t *)vq->ring_virt;
    vq->avail         = (vring_avail_t *)(vq->ring_virt + (uint32_t)qsize * sizeof(vring_desc_t));
    vq->used          = (vring_used_t *)(vq->ring_virt + used_off);
    vq->free_head     = 0;
    vq->num_free      = qsize;
    vq->last_used_idx = 0;

    for (i = 0; i < qsize; i++) {
        vq->desc[i].next   = (uint16_t)(i + 1);
        vq->desc_to_buf[i] = -1;
    }
    vq->desc[qsize - 1].next = 0xFFFF;

    mb();
    vio_w32(ad, VIRTIO_PCI_QUEUE_PFN, vq->ring_phys >> 12);

    dbg_puts("[vionet9] vq");
    dbg_hex8((uint8_t)qidx);
    dbg_puts(" qsize=");
    dbg_hex16(qsize);
    dbg_puts(" phys=0x");
    dbg_hex32(vq->ring_phys);
    dbg_puts(" used_off=0x");
    dbg_hex32(used_off);
    dbg_puts("\r\n");
    return TRUE;
}

static int16_t vq_alloc_desc(net_vq_t *vq)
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

static void vq_free_desc(net_vq_t *vq, uint16_t id)
{
    vq->desc[id].flags = 0;
    vq->desc[id].next  = vq->free_head;
    vq->free_head      = id;
    vq->num_free++;
}

static BOOLEAN post_rx_buf(vionet_adapter_t *ad, uint16_t buf_idx)
{
    net_vq_t *rvq = &ad->vq[VIRTIO_NET_VQ_RX];
    int16_t d = vq_alloc_desc(rvq);
    uint16_t aidx;

    if (d < 0) {
        return FALSE;
    }

    rvq->desc[d].addr  = (uint64_t)ad->rx_buf_pa[buf_idx];
    rvq->desc[d].len   = BUF_SLOT_SIZE;
    rvq->desc[d].flags = VRING_DESC_F_WRITE;
    rvq->desc[d].next  = 0;
    rvq->desc_to_buf[d] = (int16_t)buf_idx;

    aidx = rvq->avail->idx;
    rvq->avail->ring[aidx & (rvq->qsize - 1)] = (uint16_t)d;
    mb();
    rvq->avail->idx = (uint16_t)(aidx + 1);
    return TRUE;
}

static uint32_t reclaim_tx_completions(vionet_adapter_t *ad)
{
    net_vq_t *tvq = &ad->vq[VIRTIO_NET_VQ_TX];
    uint32_t freed = 0;

    mb();
    while (tvq->last_used_idx != tvq->used->idx) {
        uint16_t uidx = tvq->last_used_idx & (tvq->qsize - 1);
        uint16_t head = (uint16_t)tvq->used->ring[uidx].id;
        tvq->last_used_idx++;
        mb();

        if (head < tvq->qsize) {
            int16_t bidx = tvq->desc_to_buf[head];
            tvq->desc_to_buf[head] = -1;
            vq_free_desc(tvq, head);
            if (bidx >= 0 && bidx < NUM_TX_BUFS && ad->tx_buf_busy[bidx]) {
                ad->tx_buf_busy[bidx] = 0;
                if (ad->tx_inflight > 0) {
                    ad->tx_inflight--;
                }
                freed++;
            }
        }
    }
    return freed;
}

static void vionet_stop_hw(vionet_adapter_t *ad)
{
    ad->hw_ready = FALSE;
    if (ad->io_registered) {
        vio_w8(ad, VIRTIO_PCI_STATUS, VIRTIO_STATUS_RESET);
        (void)vio_r8(ad, VIRTIO_PCI_STATUS);
        (void)vio_r8(ad, VIRTIO_PCI_ISR);
    }
}

static BOOLEAN vionet_init_hw(vionet_adapter_t *ad)
{
    uint16_t i;
    uint32_t want_feat = 0;

    vionet_stop_hw(ad);

    /* 1. Acknowledge & Driver status */
    vio_w8(ad, VIRTIO_PCI_STATUS, VIRTIO_STATUS_ACKNOWLEDGE);
    vio_w8(ad, VIRTIO_PCI_STATUS, VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER);

    /* 2. Feature negotiation: MAC + STATUS only (keeps 10-byte legacy virtio_net_hdr_t) */
    ad->host_features = vio_r32(ad, VIRTIO_PCI_HOST_FEATURES);
    if (ad->host_features & VIRTIO_NET_F_MAC)    want_feat |= VIRTIO_NET_F_MAC;
    if (ad->host_features & VIRTIO_NET_F_STATUS) want_feat |= VIRTIO_NET_F_STATUS;
    ad->guest_features = want_feat;
    vio_w32(ad, VIRTIO_PCI_GUEST_FEATURES, want_feat);

    dbg_puts("[vionet9] host_feat=0x");
    dbg_hex32(ad->host_features);
    dbg_puts(" guest_feat=0x");
    dbg_hex32(ad->guest_features);
    dbg_puts("\r\n");

    /* 3. Read permanent MAC & initial link status */
    if (want_feat & VIRTIO_NET_F_MAC) {
        for (i = 0; i < ETH_ADDR_LEN; i++) {
            ad->perm_mac[i] = vio_r8(ad, (uint16_t)(VIRTIO_PCI_CONFIG_OFF + VIRTIO_NET_CFG_MAC + i));
        }
    } else {
        ad->perm_mac[0] = 0x52; ad->perm_mac[1] = 0x54; ad->perm_mac[2] = 0x00;
        ad->perm_mac[3] = 0x98; ad->perm_mac[4] = 0x00; ad->perm_mac[5] = 0x01;
    }

    if (want_feat & VIRTIO_NET_F_STATUS) {
        uint16_t st = vio_r16(ad, VIRTIO_PCI_CONFIG_OFF + VIRTIO_NET_CFG_STATUS);
        ad->link_up = (st & VIRTIO_NET_S_LINK_UP) ? TRUE : FALSE;
    } else {
        ad->link_up = TRUE;
    }

    /* 4. Set up RX (0) and TX (1) virtqueues */
    for (i = 0; i < VIRTIO_NET_NUM_QUEUES; i++) {
        if (!vq_alloc_and_init(ad, i)) {
            vio_w8(ad, VIRTIO_PCI_STATUS, VIRTIO_STATUS_FAILED);
            return FALSE;
        }
    }

    /* 5. Reset TX tracking and pre-post all 64 RX buffers */
    for (i = 0; i < NUM_TX_BUFS; i++) {
        ad->tx_buf_busy[i] = 0;
    }
    ad->tx_inflight = 0;
    ad->tx_stalled  = FALSE;

    /* Suppress TX completion interrupts (we reclaim TX eagerly in MiniportSend + RX DPC!) */
    ad->vq[VIRTIO_NET_VQ_TX].avail->flags = VRING_AVAIL_F_NO_INTERRUPT;

    for (i = 0; i < NUM_RX_BUFS; i++) {
        if (!post_rx_buf(ad, i)) {
            break;
        }
    }

    /* 6. Clear ISR, set DRIVER_OK, and notify RX queue that buffers are ready */
    (void)vio_r8(ad, VIRTIO_PCI_ISR);
    mb();
    vio_w8(ad, VIRTIO_PCI_STATUS,
           VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_DRIVER_OK);
    ad->hw_ready = TRUE;

    mb();
    vio_w16(ad, VIRTIO_PCI_QUEUE_NOTIFY, VIRTIO_NET_VQ_RX);

    dbg_puts("[vionet9] DRIVER_OK! MAC=");
    dbg_mac(ad->perm_mac);
    dbg_puts(" link=");
    dbg_puts(ad->link_up ? "UP" : "DOWN");
    dbg_puts(" rx_posted=");
    dbg_hex8(NUM_RX_BUFS);
    dbg_puts("\r\n");

    return TRUE;
}

/* -------------------------------------------------------------------------
 * Ethernet Software Packet Filter
 * ------------------------------------------------------------------------- */
static BOOLEAN rx_passes_filter(vionet_adapter_t *ad, const uint8_t *dst)
{
    uint32_t f = ad->packet_filter;
    uint32_t i;

    if (f == 0) {
        return FALSE;
    }
    if (f & NDIS_PACKET_TYPE_PROMISCUOUS) {
        return TRUE;
    }
    /* Broadcast FF:FF:FF:FF:FF:FF */
    if (dst[0] == 0xFF && dst[1] == 0xFF && dst[2] == 0xFF &&
        dst[3] == 0xFF && dst[4] == 0xFF && dst[5] == 0xFF) {
        return (f & NDIS_PACKET_TYPE_BROADCAST) ? TRUE : FALSE;
    }
    /* Multicast (LSB of byte 0 set) */
    if (dst[0] & 0x01) {
        if (f & NDIS_PACKET_TYPE_ALL_MULTICAST) {
            return TRUE;
        }
        if (f & NDIS_PACKET_TYPE_MULTICAST) {
            for (i = 0; i < ad->multicast_count; i++) {
                if (mem_eq(dst, ad->multicast_list[i], ETH_ADDR_LEN)) {
                    return TRUE;
                }
            }
        }
        return FALSE;
    }
    /* Unicast directed to our MAC */
    if ((f & NDIS_PACKET_TYPE_DIRECTED) && mem_eq(dst, ad->curr_mac, ETH_ADDR_LEN)) {
        return TRUE;
    }
    return FALSE;
}

/* -------------------------------------------------------------------------
 * NDIS 4.0 Miniport Handlers
 * ------------------------------------------------------------------------- */
static VOID NTAPI MiniportISR(
    PBOOLEAN    InterruptRecognized,
    PBOOLEAN    QueueMiniportHandleInterrupt,
    NDIS_HANDLE MiniportAdapterContext)
{
    vionet_adapter_t *ad = (vionet_adapter_t *)MiniportAdapterContext;
    uint8_t isr;

    if (!ad || !ad->hw_ready) {
        *InterruptRecognized          = FALSE;
        *QueueMiniportHandleInterrupt = FALSE;
        return;
    }

    isr = vio_r8(ad, VIRTIO_PCI_ISR);
    if (!(isr & 0x03)) {
        *InterruptRecognized          = FALSE;
        *QueueMiniportHandleInterrupt = FALSE;
        return;
    }

    /* Mask RX interrupts while DPC drains the ring */
    ad->vq[VIRTIO_NET_VQ_RX].avail->flags = VRING_AVAIL_F_NO_INTERRUPT;
    ad->pending_isr |= isr;
    ad->stat_irqs++;

    *InterruptRecognized          = TRUE;
    *QueueMiniportHandleInterrupt = TRUE;
}

static VOID NTAPI MiniportHandleInterrupt(NDIS_HANDLE MiniportAdapterContext)
{
    vionet_adapter_t *ad = (vionet_adapter_t *)MiniportAdapterContext;
    net_vq_t *rvq = &ad->vq[VIRTIO_NET_VQ_RX];
    PVOID eth_db;
    uint8_t isr;
    uint32_t indicated = 0;
    uint32_t reposted  = 0;

    if (!ad || !ad->hw_ready) {
        return;
    }

    isr = 0;
    __asm__ volatile("xchgb %0, %1" : "+q"(isr), "+m"(ad->pending_isr) :: "memory");

    /* 1. Handle configuration / link status change interrupt (bit 1) */
    if ((isr & 0x02) && (ad->guest_features & VIRTIO_NET_F_STATUS)) {
        uint16_t st = vio_r16(ad, VIRTIO_PCI_CONFIG_OFF + VIRTIO_NET_CFG_STATUS);
        BOOLEAN now_up = (st & VIRTIO_NET_S_LINK_UP) ? TRUE : FALSE;
        if (now_up != ad->link_up) {
            ad->link_up = now_up;
            dbg_puts("[vionet9] Link state changed -> ");
            dbg_puts(now_up ? "UP\r\n" : "DOWN\r\n");
            NdisMIndicateStatus(ad->adapter_handle,
                                now_up ? NDIS_STATUS_MEDIA_CONNECT : NDIS_STATUS_MEDIA_DISCONNECT,
                                NULL, 0);
            NdisMIndicateStatusComplete(ad->adapter_handle);
        }
    }

    /* 2. Reclaim any completed TX buffers; wake NDIS if TX ring was previously full */
    if (reclaim_tx_completions(ad) > 0 && ad->tx_stalled) {
        ad->tx_stalled = FALSE;
        ad->vq[VIRTIO_NET_VQ_TX].avail->flags = VRING_AVAIL_F_NO_INTERRUPT;
        mb();
        NdisMSendResourcesAvailable(ad->adapter_handle);
    }

    /* 3. Drain ALL received frames from RX virtqueue without stranding packets */
    eth_db = ndis_get_eth_db(ad->adapter_handle);

    for (;;) {
        uint32_t batch = 0;

        mb();
        while (rvq->last_used_idx != rvq->used->idx) {
            uint16_t uidx = rvq->last_used_idx & (rvq->qsize - 1);
            uint16_t head = (uint16_t)rvq->used->ring[uidx].id;
            uint32_t ulen = rvq->used->ring[uidx].len;
            int16_t  bidx;

            rvq->last_used_idx++;
            mb();

            if (head >= rvq->qsize) {
                ad->stat_rx_err++;
                continue;
            }

            bidx = rvq->desc_to_buf[head];
            rvq->desc_to_buf[head] = -1;
            vq_free_desc(rvq, head);

            if (bidx < 0 || bidx >= NUM_RX_BUFS) {
                ad->stat_rx_err++;
                continue;
            }

            if (ulen >= sizeof(virtio_net_hdr_t) + ETH_HEADER_LEN) {
                uint8_t *frame = ad->rx_buf_va[bidx] + sizeof(virtio_net_hdr_t);
                uint32_t flen  = ulen - (uint32_t)sizeof(virtio_net_hdr_t);

                if (flen > ETH_MAX_FRAME_LEN) {
                    flen = ETH_MAX_FRAME_LEN;
                }

                if (eth_db && rx_passes_filter(ad, frame)) {
                    uint32_t payload_len = flen - ETH_HEADER_LEN;
                    ad->cur_rx_frame = frame;
                    ad->cur_rx_len   = flen;

                    if (ad->stat_rx_ok < 4) {
                        dbg_puts("[vionet9] RX#");
                        dbg_hex8((uint8_t)(ad->stat_rx_ok + 1));
                        dbg_puts(" len=");
                        dbg_hex16((uint16_t)flen);
                        dbg_puts(" etype=0x");
                        dbg_hex8(frame[12]);
                        dbg_hex8(frame[13]);
                        dbg_puts("\r\n");
                    }

                    EthFilterDprIndicateReceive(
                        eth_db,
                        (NDIS_HANDLE)ad,
                        (PCHAR)frame,
                        frame,
                        ETH_HEADER_LEN,
                        frame + ETH_HEADER_LEN,
                        payload_len,
                        payload_len);

                    ad->cur_rx_frame = NULL;
                    ad->cur_rx_len   = 0;
                    ad->stat_rx_ok++;
                    indicated++;
                } else {
                    ad->stat_rx_dropped++;
                }
            } else {
                ad->stat_rx_err++;
            }

            /* Immediately recycle RX buffer back into VirtIO RX ring */
            if (post_rx_buf(ad, (uint16_t)bidx)) {
                reposted++;
            }
            batch++;
            /* Kick RX doorbell periodically during huge bursts so host never starves */
            if (reposted >= 16) {
                mb();
                vio_w16(ad, VIRTIO_PCI_QUEUE_NOTIFY, VIRTIO_NET_VQ_RX);
                reposted = 0;
            }
            if (batch >= 256) {
                break;
            }
        }

        if (reposted > 0) {
            mb();
            vio_w16(ad, VIRTIO_PCI_QUEUE_NOTIFY, VIRTIO_NET_VQ_RX);
            reposted = 0;
        }

        /* Flush receive-complete after each batch so TCP/IP ACKs promptly during floods */
        if (indicated > 0 && eth_db) {
            EthFilterDprIndicateReceiveComplete(eth_db);
            indicated = 0;
        }

        /* Reclaim any TX that finished during RX processing */
        if (reclaim_tx_completions(ad) > 0 && ad->tx_stalled) {
            ad->tx_stalled = FALSE;
            ad->vq[VIRTIO_NET_VQ_TX].avail->flags = VRING_AVAIL_F_NO_INTERRUPT;
            mb();
            NdisMSendResourcesAvailable(ad->adapter_handle);
        }

        /* Unmask RX interrupts and re-check to close the race window */
        rvq->avail->flags = 0;
        mb();
        if (rvq->last_used_idx == rvq->used->idx) {
            break;
        }
        rvq->avail->flags = VRING_AVAIL_F_NO_INTERRUPT;
    }
}

static NDIS_STATUS NTAPI MiniportTransferData(
    PNDIS_PACKET Packet,
    PUINT        BytesTransferred,
    NDIS_HANDLE  MiniportAdapterContext,
    NDIS_HANDLE  MiniportReceiveContext,
    UINT         ByteOffset,
    UINT         BytesToTransfer)
{
    vionet_adapter_t *ad = (vionet_adapter_t *)MiniportAdapterContext;
    PNDIS_BUFFER buf;
    uint32_t src_off = ETH_HEADER_LEN + ByteOffset;
    uint32_t copied = 0;
    uint32_t rem;

    (void)MiniportReceiveContext;

    if (!ad || !ad->cur_rx_frame || src_off > ad->cur_rx_len) {
        *BytesTransferred = 0;
        return NDIS_STATUS_FAILURE;
    }

    rem = ad->cur_rx_len - src_off;
    if (rem > BytesToTransfer) {
        rem = BytesToTransfer;
    }

    buf = Packet->Private.Head;
    while (buf && rem > 0) {
        PVOID va = NULL;
        UINT  blen = 0;
        uint32_t n;
        NdisQueryBuffer(buf, &va, &blen);
        n = (blen < rem) ? blen : rem;
        if (va && n > 0) {
            copy_mem(va, ad->cur_rx_frame + src_off + copied, n);
            copied += n;
            rem    -= n;
        }
        buf = buf->Next;
    }

    *BytesTransferred = copied;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS NTAPI MiniportSend(
    NDIS_HANDLE  MiniportAdapterContext,
    PNDIS_PACKET Packet,
    UINT         Flags)
{
    vionet_adapter_t *ad = (vionet_adapter_t *)MiniportAdapterContext;
    net_vq_t *tvq = &ad->vq[VIRTIO_NET_VQ_TX];
    int bidx = -1;
    int i;
    int16_t desc_id;
    uint8_t *dst;
    uint32_t total = 0;
    PNDIS_BUFFER buf;
    uint16_t aidx;

    (void)Flags;

    if (!ad || !ad->hw_ready) {
        ad->stat_tx_err++;
        return NDIS_STATUS_FAILURE;
    }

    /* Reclaim any finished TX slots eagerly before allocating */
    reclaim_tx_completions(ad);

    for (i = 0; i < NUM_TX_BUFS; i++) {
        if (!ad->tx_buf_busy[i]) {
            bidx = i;
            break;
        }
    }
    if (bidx < 0 || tvq->num_free == 0) {
        /* Unmask TX completion interrupts and re-check once before returning RESOURCES */
        tvq->avail->flags = 0;
        mb();
        if (reclaim_tx_completions(ad) > 0) {
            for (i = 0; i < NUM_TX_BUFS; i++) {
                if (!ad->tx_buf_busy[i]) {
                    bidx = i;
                    break;
                }
            }
        }
        if (bidx < 0 || tvq->num_free == 0) {
            ad->tx_stalled = TRUE;
            ad->stat_tx_busy++;
            return NDIS_STATUS_RESOURCES;
        }
        tvq->avail->flags = VRING_AVAIL_F_NO_INTERRUPT;
    }

    /* Zero 10-byte Legacy VirtIO-Net header */
    dst = ad->tx_buf_va[bidx];
    zero_mem(dst, sizeof(virtio_net_hdr_t));
    dst += sizeof(virtio_net_hdr_t);

    /* Gather NDIS_BUFFER chain into contiguous DMA TX buffer */
    buf = Packet->Private.Head;
    while (buf) {
        PVOID va = NULL;
        UINT  blen = 0;
        NdisQueryBuffer(buf, &va, &blen);
        if (va && blen > 0) {
            if (total + blen > ETH_MAX_FRAME_LEN) {
                blen = ETH_MAX_FRAME_LEN - total;
            }
            if (blen > 0) {
                copy_mem(dst + total, va, blen);
                total += blen;
            }
        }
        if (total >= ETH_MAX_FRAME_LEN) {
            break;
        }
        buf = buf->Next;
    }

    if (total < ETH_HEADER_LEN) {
        ad->stat_tx_err++;
        return NDIS_STATUS_FAILURE;
    }

    /* Pad runt Ethernet frames to 60 bytes */
    if (total < ETH_MIN_FRAME_LEN) {
        zero_mem(dst + total, ETH_MIN_FRAME_LEN - total);
        total = ETH_MIN_FRAME_LEN;
    }

    desc_id = vq_alloc_desc(tvq);
    if (desc_id < 0) {
        ad->stat_tx_busy++;
        return NDIS_STATUS_RESOURCES;
    }

    ad->tx_buf_busy[bidx] = 1;
    ad->tx_inflight++;

    tvq->desc[desc_id].addr  = (uint64_t)ad->tx_buf_pa[bidx];
    tvq->desc[desc_id].len   = (uint32_t)sizeof(virtio_net_hdr_t) + total;
    tvq->desc[desc_id].flags = 0; /* Device-readable */
    tvq->desc[desc_id].next  = 0;
    tvq->desc_to_buf[desc_id] = (int16_t)bidx;

    if (ad->stat_tx_ok < 4) {
        dbg_puts("[vionet9] TX#");
        dbg_hex8((uint8_t)(ad->stat_tx_ok + 1));
        dbg_puts(" len=");
        dbg_hex16((uint16_t)total);
        dbg_puts(" etype=0x");
        dbg_hex8(dst[12]);
        dbg_hex8(dst[13]);
        dbg_puts("\r\n");
    }

    aidx = tvq->avail->idx;
    tvq->avail->ring[aidx & (tvq->qsize - 1)] = (uint16_t)desc_id;
    mb();
    tvq->avail->idx = (uint16_t)(aidx + 1);
    mb();
    vio_w16(ad, VIRTIO_PCI_QUEUE_NOTIFY, VIRTIO_NET_VQ_TX);

    ad->stat_tx_ok++;
    /* Frame is safely copied into our DMA ring: complete synchronously! */
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS NTAPI MiniportQueryInformation(
    NDIS_HANDLE MiniportAdapterContext,
    NDIS_OID    Oid,
    PVOID       InformationBuffer,
    ULONG       InformationBufferLength,
    PULONG      BytesWritten,
    PULONG      BytesNeeded)
{
    vionet_adapter_t *ad = (vionet_adapter_t *)MiniportAdapterContext;
    ULONG  val_u32 = 0;
    USHORT val_u16 = 0;
    const void *src = &val_u32;
    ULONG  src_len = sizeof(ULONG);

    *BytesWritten = 0;
    *BytesNeeded  = 0;

    switch (Oid) {
    case OID_GEN_SUPPORTED_LIST:
        src     = g_supported_oids;
        src_len = sizeof(g_supported_oids);
        break;
    case OID_GEN_HARDWARE_STATUS:
        val_u32 = NdisHardwareStatusReady;
        break;
    case OID_GEN_MEDIA_SUPPORTED:
    case OID_GEN_MEDIA_IN_USE:
        val_u32 = NdisMedium802_3;
        break;
    case OID_GEN_MAXIMUM_LOOKAHEAD:
    case OID_GEN_MAXIMUM_FRAME_SIZE:
        val_u32 = ETH_MAX_DATA_LEN;
        break;
    case OID_GEN_LINK_SPEED:
        val_u32 = 10000000U; /* 1 Gbps in 100 bps units */
        break;
    case OID_GEN_TRANSMIT_BUFFER_SPACE:
        val_u32 = NUM_TX_BUFS * ETH_MAX_FRAME_LEN;
        break;
    case OID_GEN_RECEIVE_BUFFER_SPACE:
        val_u32 = NUM_RX_BUFS * ETH_MAX_FRAME_LEN;
        break;
    case OID_GEN_TRANSMIT_BLOCK_SIZE:
    case OID_GEN_RECEIVE_BLOCK_SIZE:
    case OID_GEN_MAXIMUM_TOTAL_SIZE:
        val_u32 = ETH_MAX_FRAME_LEN;
        break;
    case OID_GEN_VENDOR_ID:
        val_u32 = 0x001AF400U;
        break;
    case OID_GEN_VENDOR_DESCRIPTION:
        src     = g_vendor_desc;
        src_len = sizeof(g_vendor_desc);
        break;
    case OID_GEN_VENDOR_DRIVER_VERSION:
        val_u32 = 0x00010000U;
        break;
    case OID_GEN_DRIVER_VERSION:
        val_u16 = 0x0400U; /* NDIS 4.0 */
        src     = &val_u16;
        src_len = sizeof(USHORT);
        break;
    case OID_GEN_CURRENT_PACKET_FILTER:
        val_u32 = ad->packet_filter;
        break;
    case OID_GEN_CURRENT_LOOKAHEAD:
        val_u32 = ad->current_lookahead;
        break;
    case OID_GEN_MAC_OPTIONS:
        val_u32 = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA |
                  NDIS_MAC_OPTION_RECEIVE_SERIALIZED |
                  NDIS_MAC_OPTION_TRANSFERS_NOT_PEND |
                  NDIS_MAC_OPTION_NO_LOOPBACK;
        break;
    case OID_GEN_MEDIA_CONNECT_STATUS:
        val_u32 = ad->link_up ? NdisMediaStateConnected : NdisMediaStateDisconnected;
        break;
    case OID_GEN_MAXIMUM_SEND_PACKETS:
        val_u32 = 16;
        break;
    case OID_GEN_XMIT_OK:
        val_u32 = ad->stat_tx_ok;
        break;
    case OID_GEN_RCV_OK:
        val_u32 = ad->stat_rx_ok;
        break;
    case OID_GEN_XMIT_ERROR:
        val_u32 = ad->stat_tx_err;
        break;
    case OID_GEN_RCV_ERROR:
        val_u32 = ad->stat_rx_err;
        break;
    case OID_GEN_RCV_NO_BUFFER:
        val_u32 = ad->stat_rx_nobuf;
        break;
    case OID_802_3_PERMANENT_ADDRESS:
        src     = ad->perm_mac;
        src_len = ETH_ADDR_LEN;
        break;
    case OID_802_3_CURRENT_ADDRESS:
        src     = ad->curr_mac;
        src_len = ETH_ADDR_LEN;
        break;
    case OID_802_3_MULTICAST_LIST:
        src     = ad->multicast_list;
        src_len = ad->multicast_count * ETH_ADDR_LEN;
        break;
    case OID_802_3_MAXIMUM_LIST_SIZE:
        val_u32 = MAX_MULTICAST_ADDRS;
        break;
    case OID_802_3_RCV_ERROR_ALIGNMENT:
    case OID_802_3_XMIT_ONE_COLLISION:
    case OID_802_3_XMIT_MORE_COLLISIONS:
        val_u32 = 0;
        break;
    default:
        return NDIS_STATUS_INVALID_OID;
    }

    if (InformationBufferLength < src_len) {
        *BytesNeeded = src_len;
        return NDIS_STATUS_BUFFER_TOO_SHORT;
    }

    if (src_len > 0 && InformationBuffer) {
        copy_mem(InformationBuffer, src, src_len);
    }
    *BytesWritten = src_len;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS NTAPI MiniportSetInformation(
    NDIS_HANDLE MiniportAdapterContext,
    NDIS_OID    Oid,
    PVOID       InformationBuffer,
    ULONG       InformationBufferLength,
    PULONG      BytesRead,
    PULONG      BytesNeeded)
{
    vionet_adapter_t *ad = (vionet_adapter_t *)MiniportAdapterContext;

    *BytesRead   = 0;
    *BytesNeeded = 0;

    switch (Oid) {
    case OID_GEN_CURRENT_PACKET_FILTER:
        if (InformationBufferLength < sizeof(ULONG)) {
            *BytesNeeded = sizeof(ULONG);
            return NDIS_STATUS_INVALID_LENGTH;
        }
        ad->packet_filter = *(PULONG)InformationBuffer;
        *BytesRead = sizeof(ULONG);
        dbg_puts("[vionet9] SetPacketFilter=0x");
        dbg_hex32(ad->packet_filter);
        dbg_puts("\r\n");
        return NDIS_STATUS_SUCCESS;

    case OID_GEN_CURRENT_LOOKAHEAD:
        if (InformationBufferLength < sizeof(ULONG)) {
            *BytesNeeded = sizeof(ULONG);
            return NDIS_STATUS_INVALID_LENGTH;
        }
        {
            ULONG la = *(PULONG)InformationBuffer;
            if (la > ETH_MAX_DATA_LEN) la = ETH_MAX_DATA_LEN;
            ad->current_lookahead = la;
        }
        *BytesRead = sizeof(ULONG);
        return NDIS_STATUS_SUCCESS;

    case OID_802_3_MULTICAST_LIST:
        if ((InformationBufferLength % ETH_ADDR_LEN) != 0) {
            return NDIS_STATUS_INVALID_LENGTH;
        }
        if (InformationBufferLength > MAX_MULTICAST_ADDRS * ETH_ADDR_LEN) {
            *BytesNeeded = MAX_MULTICAST_ADDRS * ETH_ADDR_LEN;
            return NDIS_STATUS_INVALID_LENGTH;
        }
        ad->multicast_count = InformationBufferLength / ETH_ADDR_LEN;
        if (InformationBufferLength > 0 && InformationBuffer) {
            copy_mem(ad->multicast_list, InformationBuffer, InformationBufferLength);
        }
        *BytesRead = InformationBufferLength;
        return NDIS_STATUS_SUCCESS;

    case OID_GEN_PROTOCOL_OPTIONS:
        *BytesRead = InformationBufferLength;
        return NDIS_STATUS_SUCCESS;

    default:
        return NDIS_STATUS_INVALID_OID;
    }
}

static BOOLEAN NTAPI MiniportCheckForHang(NDIS_HANDLE MiniportAdapterContext)
{
    vionet_adapter_t *ad = (vionet_adapter_t *)MiniportAdapterContext;
    if (ad && ad->hw_ready) {
        if (reclaim_tx_completions(ad) > 0 && ad->tx_stalled) {
            ad->tx_stalled = FALSE;
            ad->vq[VIRTIO_NET_VQ_TX].avail->flags = VRING_AVAIL_F_NO_INTERRUPT;
            mb();
            NdisMSendResourcesAvailable(ad->adapter_handle);
        }
    }
    return FALSE;
}

static NDIS_STATUS NTAPI MiniportReset(
    PBOOLEAN    AddressingReset,
    NDIS_HANDLE MiniportAdapterContext)
{
    vionet_adapter_t *ad = (vionet_adapter_t *)MiniportAdapterContext;
    dbg_puts("[vionet9] MiniportReset\r\n");
    *AddressingReset = FALSE;
    return vionet_init_hw(ad) ? NDIS_STATUS_SUCCESS : NDIS_STATUS_FAILURE;
}

static VOID NTAPI MiniportShutdown(PVOID ShutdownContext)
{
    vionet_adapter_t *ad = (vionet_adapter_t *)ShutdownContext;
    if (ad) {
        dbg_puts("[vionet9] MiniportShutdown tx=");
        dbg_hex32(ad->stat_tx_ok);
        dbg_puts(" rx=");
        dbg_hex32(ad->stat_rx_ok);
        dbg_puts(" irqs=");
        dbg_hex32(ad->stat_irqs);
        dbg_puts(" err=");
        dbg_hex16((uint16_t)(ad->stat_tx_err + ad->stat_rx_err));
        dbg_puts("\r\n");
        vionet_stop_hw(ad);
    }
}

static VOID free_adapter_resources(vionet_adapter_t *ad)
{
    int i;
    if (!ad) return;

    vionet_stop_hw(ad);

    if (ad->shutdown_registered) {
        NdisMDeregisterAdapterShutdownHandler(ad->adapter_handle);
        ad->shutdown_registered = FALSE;
    }
    if (ad->irq_registered) {
        NdisMDeregisterInterrupt(&ad->irq_obj);
        ad->irq_registered = FALSE;
    }
    for (i = 0; i < VIRTIO_NET_NUM_QUEUES; i++) {
        if (ad->vq[i].raw_va) {
            NdisMFreeSharedMemory(ad->adapter_handle, RING_ALLOC_BYTES, FALSE,
                                  ad->vq[i].raw_va, ad->vq[i].raw_pa);
            ad->vq[i].raw_va = NULL;
        }
    }
    for (i = 0; i < NUM_RX_CHUNKS; i++) {
        if (ad->rx_chunks[i].va) {
            NdisMFreeSharedMemory(ad->adapter_handle, CHUNK_BYTES, FALSE,
                                  ad->rx_chunks[i].va, ad->rx_chunks[i].pa);
            ad->rx_chunks[i].va = NULL;
        }
    }
    for (i = 0; i < NUM_TX_CHUNKS; i++) {
        if (ad->tx_chunks[i].va) {
            NdisMFreeSharedMemory(ad->adapter_handle, CHUNK_BYTES, FALSE,
                                  ad->tx_chunks[i].va, ad->tx_chunks[i].pa);
            ad->tx_chunks[i].va = NULL;
        }
    }
    if (ad->map_regs_allocated) {
        NdisMFreeMapRegisters(ad->adapter_handle);
        ad->map_regs_allocated = FALSE;
    }
    if (ad->io_registered) {
        NdisMDeregisterIoPortRange(ad->adapter_handle, ad->io_port_base,
                                   ad->io_port_len, ad->io_mapped);
        ad->io_registered = FALSE;
    }
    NdisFreeMemory(ad, sizeof(vionet_adapter_t), 0);
}

static VOID NTAPI MiniportHalt(NDIS_HANDLE MiniportAdapterContext)
{
    vionet_adapter_t *ad = (vionet_adapter_t *)MiniportAdapterContext;
    dbg_puts("[vionet9] MiniportHalt\r\n");
    free_adapter_resources(ad);
}

/* -------------------------------------------------------------------------
 * MiniportInitialize
 * ------------------------------------------------------------------------- */
static NDIS_STATUS NTAPI MiniportInitialize(
    PNDIS_STATUS OpenErrorStatus,
    PUINT        SelectedMediumIndex,
    PNDIS_MEDIUM MediumArray,
    UINT         MediumArraySize,
    NDIS_HANDLE  MiniportAdapterHandle,
    NDIS_HANDLE  WrapperConfigurationContext)
{
    NDIS_STATUS status;
    NDIS_PHYSICAL_ADDRESS max_addr;
    vionet_adapter_t *ad = NULL;
    UINT i;
    uint8_t res_buf[512];
    UINT res_size = sizeof(res_buf);
    PNDIS_RESOURCE_LIST res_list = (PNDIS_RESOURCE_LIST)res_buf;
    uint8_t pci_cfg[64];
    ULONG pci_len;
    BOOLEAN found_io = FALSE, found_irq = FALSE;

    (void)OpenErrorStatus;

    dbg_puts("[vionet9] MiniportInitialize\r\n");

    /* 1. Select Ethernet 802.3 medium */
    for (i = 0; i < MediumArraySize; i++) {
        if (MediumArray[i] == NdisMedium802_3) {
            *SelectedMediumIndex = i;
            break;
        }
    }
    if (i == MediumArraySize) {
        dbg_puts("[vionet9] ERROR: NdisMedium802_3 not offered\r\n");
        return NDIS_STATUS_UNSUPPORTED_MEDIA;
    }

    /* 2. Allocate adapter context */
    max_addr.LowPart  = 0xFFFFFFFFU;
    max_addr.HighPart = 0;
    status = NdisAllocateMemory((PVOID *)&ad, sizeof(vionet_adapter_t), 0, max_addr);
    if (status != NDIS_STATUS_SUCCESS || !ad) {
        dbg_puts("[vionet9] ERROR: NdisAllocateMemory failed\r\n");
        return NDIS_STATUS_RESOURCES;
    }
    zero_mem(ad, sizeof(vionet_adapter_t));
    ad->adapter_handle    = MiniportAdapterHandle;
    ad->current_lookahead = ETH_MAX_DATA_LEN;

    /* 3. Declare Bus-Master PCI attributes BEFORE allocating resources/DMA */
    NdisMSetAttributesEx(MiniportAdapterHandle,
                         (NDIS_HANDLE)ad,
                         4, /* CheckForHang every 4s */
                         NDIS_ATTRIBUTE_BUS_MASTER,
                         NdisInterfacePci);

    /* 4. Query assigned PCI I/O BAR & IRQ via Win98 PnP resource list */
    zero_mem(res_buf, sizeof(res_buf));
    NdisMQueryAdapterResources(&status, WrapperConfigurationContext, res_list, &res_size);
    dbg_puts("[vionet9] QueryAdapterResources status=0x");
    dbg_hex32(status);
    dbg_puts(" count=");
    dbg_hex32((status == NDIS_STATUS_SUCCESS) ? res_list->Count : 0);
    dbg_puts("\r\n");

    if (status != NDIS_STATUS_SUCCESS || res_list->Count == 0) {
        PNDIS_RESOURCE_LIST assigned = NULL;
        status = NdisMPciAssignResources(MiniportAdapterHandle, 0, &assigned);
        dbg_puts("[vionet9] PciAssignResources status=0x");
        dbg_hex32(status);
        dbg_puts("\r\n");
        if (status == NDIS_STATUS_SUCCESS && assigned) {
            res_list = assigned;
        }
    }

    if (status == NDIS_STATUS_SUCCESS && res_list) {
        for (i = 0; i < res_list->Count; i++) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &res_list->PartialDescriptors[i];
            if (d->Type == CmResourceTypePort && d->u.Port.Length >= 0x20 && !found_io) {
                ad->io_port_base = d->u.Port.Start.LowPart;
                ad->io_port_len  = d->u.Port.Length;
                found_io = TRUE;
                dbg_puts("[vionet9] Resource IO=0x");
                dbg_hex32(ad->io_port_base);
                dbg_puts(" len=0x");
                dbg_hex32(ad->io_port_len);
                dbg_puts("\r\n");
            } else if (d->Type == CmResourceTypeInterrupt && !found_irq) {
                ad->irq_level  = d->u.Interrupt.Level;
                ad->irq_vector = d->u.Interrupt.Vector;
                found_irq = TRUE;
                dbg_puts("[vionet9] Resource IRQ lvl=");
                dbg_hex8((uint8_t)ad->irq_level);
                dbg_puts(" vec=");
                dbg_hex8((uint8_t)ad->irq_vector);
                dbg_puts("\r\n");
            }
        }
    }

    /* 5. Verify PCI config space, ensure Bus Master + IO enabled, and fill any missing resource */
    zero_mem(pci_cfg, sizeof(pci_cfg));
    pci_len = NdisReadPciSlotInformation(MiniportAdapterHandle, 0, 0, pci_cfg, sizeof(pci_cfg));
    if (pci_len >= 0x40) {
        uint16_t vid = *(uint16_t *)(pci_cfg + 0x00);
        uint16_t did = *(uint16_t *)(pci_cfg + 0x02);
        uint16_t cmd = *(uint16_t *)(pci_cfg + 0x04);
        uint32_t bar0 = *(uint32_t *)(pci_cfg + 0x10);
        uint8_t  irq_line = pci_cfg[0x3C];

        dbg_puts("[vionet9] PCI ven=0x");
        dbg_hex16(vid);
        dbg_puts(" dev=0x");
        dbg_hex16(did);
        dbg_puts(" cmd=0x");
        dbg_hex16(cmd);
        dbg_puts(" bar0=0x");
        dbg_hex32(bar0);
        dbg_puts(" irq=");
        dbg_hex8(irq_line);
        dbg_puts("\r\n");

        if (vid != VIRTIO_PCI_VENDOR_ID || did != VIRTIO_PCI_DEV_NET_LEGACY) {
            dbg_puts("[vionet9] ERROR: PCI ID mismatch!\r\n");
            free_adapter_resources(ad);
            return NDIS_STATUS_ADAPTER_NOT_FOUND;
        }

        if (!found_io && (bar0 & 1U)) {
            ad->io_port_base = bar0 & ~3U;
            ad->io_port_len  = 0x20;
            found_io = TRUE;
        }
        if (!found_irq && irq_line > 0 && irq_line < 16) {
            ad->irq_level  = irq_line;
            ad->irq_vector = irq_line;
            found_irq = TRUE;
        }

        {
            uint16_t new_cmd = (uint16_t)((cmd | PCI_CMD_IO_SPACE | PCI_CMD_BUS_MASTER) & ~PCI_CMD_INTX_DIS);
            if (new_cmd != cmd) {
                NdisWritePciSlotInformation(MiniportAdapterHandle, 0, PCI_CFG_COMMAND, &new_cmd, sizeof(new_cmd));
                dbg_puts("[vionet9] Enabled PCI BusMaster+IO cmd=0x");
                dbg_hex16(new_cmd);
                dbg_puts("\r\n");
            }
        }
    }

    if (!found_io || !found_irq) {
        dbg_puts("[vionet9] ERROR: missing IO or IRQ resource!\r\n");
        free_adapter_resources(ad);
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    /* 6. Register I/O port range */
    status = NdisMRegisterIoPortRange(&ad->io_mapped, MiniportAdapterHandle,
                                      ad->io_port_base, ad->io_port_len);
    if (status != NDIS_STATUS_SUCCESS) {
        dbg_puts("[vionet9] ERROR: RegisterIoPortRange failed 0x");
        dbg_hex32(status);
        dbg_puts("\r\n");
        free_adapter_resources(ad);
        return status;
    }
    ad->io_registered = TRUE;
    ad->io_port       = (uint16_t)(uintptr_t)ad->io_mapped;

    /* 7. Allocate map registers (required by NT4/Win98 NDIS before SharedMemory on some builds) */
    status = NdisMAllocateMapRegisters(MiniportAdapterHandle, 0, FALSE, 16, BUF_SLOT_SIZE);
    if (status == NDIS_STATUS_SUCCESS) {
        ad->map_regs_allocated = TRUE;
    }

    /* 8. Allocate RX & TX DMA packet buffer chunks (32 KB each -> 64 RX + 64 TX buffers) */
    for (i = 0; i < NUM_RX_CHUNKS; i++) {
        PVOID va = NULL;
        NDIS_PHYSICAL_ADDRESS pa;
        UINT j;
        pa.QuadPart = 0;
        NdisMAllocateSharedMemory(MiniportAdapterHandle, CHUNK_BYTES, FALSE, &va, &pa);
        if (!va || pa.HighPart != 0) {
            dbg_puts("[vionet9] ERROR: RX DMA chunk alloc failed\r\n");
            free_adapter_resources(ad);
            return NDIS_STATUS_RESOURCES;
        }
        ad->rx_chunks[i].va = (uint8_t *)va;
        ad->rx_chunks[i].pa = pa;
        for (j = 0; j < CHUNK_SLOTS; j++) {
            UINT idx = i * CHUNK_SLOTS + j;
            ad->rx_buf_va[idx] = ad->rx_chunks[i].va + j * BUF_SLOT_SIZE;
            ad->rx_buf_pa[idx] = pa.LowPart + j * BUF_SLOT_SIZE;
        }
    }

    for (i = 0; i < NUM_TX_CHUNKS; i++) {
        PVOID va = NULL;
        NDIS_PHYSICAL_ADDRESS pa;
        UINT j;
        pa.QuadPart = 0;
        NdisMAllocateSharedMemory(MiniportAdapterHandle, CHUNK_BYTES, FALSE, &va, &pa);
        if (!va || pa.HighPart != 0) {
            dbg_puts("[vionet9] ERROR: TX DMA chunk alloc failed\r\n");
            free_adapter_resources(ad);
            return NDIS_STATUS_RESOURCES;
        }
        ad->tx_chunks[i].va = (uint8_t *)va;
        ad->tx_chunks[i].pa = pa;
        for (j = 0; j < CHUNK_SLOTS; j++) {
            UINT idx = i * CHUNK_SLOTS + j;
            ad->tx_buf_va[idx] = ad->tx_chunks[i].va + j * BUF_SLOT_SIZE;
            ad->tx_buf_pa[idx] = pa.LowPart + j * BUF_SLOT_SIZE;
        }
    }

    /* 9. Register shared level-sensitive PCI interrupt BEFORE bringing hardware live */
    status = NdisMRegisterInterrupt(&ad->irq_obj,
                                    MiniportAdapterHandle,
                                    ad->irq_vector,
                                    ad->irq_level,
                                    TRUE,  /* RequestIsr = TRUE */
                                    TRUE,  /* SharedInterrupt = TRUE */
                                    NdisInterruptLevelSensitive);
    if (status != NDIS_STATUS_SUCCESS) {
        dbg_puts("[vionet9] ERROR: RegisterInterrupt failed 0x");
        dbg_hex32(status);
        dbg_puts("\r\n");
        free_adapter_resources(ad);
        return status;
    }
    ad->irq_registered = TRUE;

    /* 10. Bring up VirtIO-Net hardware, rings, MAC, and RX pre-posts */
    if (!vionet_init_hw(ad)) {
        free_adapter_resources(ad);
        return NDIS_STATUS_FAILURE;
    }

    /* Default curr_mac = perm_mac, then check for optional Registry NetworkAddress override */
    copy_mem(ad->curr_mac, ad->perm_mac, ETH_ADDR_LEN);
    {
        NDIS_STATUS cfg_st = NDIS_STATUS_FAILURE;
        NDIS_HANDLE cfg_h  = NULL;
        NdisOpenConfiguration(&cfg_st, &cfg_h, WrapperConfigurationContext);
        if (cfg_st == NDIS_STATUS_SUCCESS && cfg_h) {
            PVOID net_addr = NULL;
            UINT  net_len  = 0;
            NdisReadNetworkAddress(&cfg_st, &net_addr, &net_len, cfg_h);
            if (cfg_st == NDIS_STATUS_SUCCESS && net_addr && net_len == ETH_ADDR_LEN) {
                const uint8_t *m = (const uint8_t *)net_addr;
                if (!(m[0] & 0x01) && (m[0] | m[1] | m[2] | m[3] | m[4] | m[5]) != 0) {
                    copy_mem(ad->curr_mac, m, ETH_ADDR_LEN);
                    dbg_puts("[vionet9] Using registry override MAC=");
                    dbg_mac(ad->curr_mac);
                    dbg_puts("\r\n");
                }
            }
            NdisCloseConfiguration(cfg_h);
        }
    }

    /* 11. Register shutdown handler for clean DMA stop on Win98 shutdown/reboot */
    NdisMRegisterAdapterShutdownHandler(MiniportAdapterHandle, ad, MiniportShutdown);
    ad->shutdown_registered = TRUE;

    dbg_puts("[vionet9] MiniportInitialize SUCCESS!\r\n");
    return NDIS_STATUS_SUCCESS;
}

/* -------------------------------------------------------------------------
 * DriverEntry
 * ------------------------------------------------------------------------- */
NDIS_STATUS NTAPI DriverEntry(PVOID DriverObject, PVOID RegistryPath)
{
    NDIS_HANDLE wrapper_handle = NULL;
    NDIS40_MINIPORT_CHARACTERISTICS chars;
    NDIS_STATUS status;

    dbg_puts("\r\n[vionet9] v0.2.0 DriverEntry loaded at 0x");
    dbg_hex32((uint32_t)(uintptr_t)&DriverEntry);
    dbg_puts("\r\n");

    NdisInitializeWrapper(&wrapper_handle, DriverObject, RegistryPath, NULL);
    if (!wrapper_handle) {
        dbg_puts("[vionet9] ERROR: NdisInitializeWrapper failed!\r\n");
        return NDIS_STATUS_FAILURE;
    }

    zero_mem(&chars, sizeof(chars));
    chars.MajorNdisVersion        = 4;
    chars.MinorNdisVersion        = 0;
    chars.CheckForHangHandler     = MiniportCheckForHang;
    chars.DisableInterruptHandler = NULL;
    chars.EnableInterruptHandler  = NULL;
    chars.HaltHandler             = MiniportHalt;
    chars.HandleInterruptHandler  = MiniportHandleInterrupt;
    chars.InitializeHandler       = MiniportInitialize;
    chars.ISRHandler              = MiniportISR;
    chars.QueryInformationHandler = MiniportQueryInformation;
    chars.ReconfigureHandler      = NULL;
    chars.ResetHandler            = MiniportReset;
    chars.SendHandler             = MiniportSend;
    chars.SetInformationHandler   = MiniportSetInformation;
    chars.TransferDataHandler     = MiniportTransferData;
    chars.ReturnPacketHandler     = NULL;
    chars.SendPacketsHandler      = NULL;
    chars.AllocateCompleteHandler = NULL;

    status = NdisMRegisterMiniport(wrapper_handle, &chars, sizeof(chars));
    dbg_puts("[vionet9] NdisMRegisterMiniport(NDIS 4.0, sz=0x48) returned 0x");
    dbg_hex32(status);
    dbg_puts("\r\n");

    if (status != NDIS_STATUS_SUCCESS) {
        NdisTerminateWrapper(wrapper_handle, NULL);
    }

    return status;
}
