/*
 * Reusable VirtIO 0.9.5 (Legacy PCI) & VirtIO-SCSI definitions for Windows 9x drivers.
 */
#ifndef WIN9X_VIRTIO_H
#define WIN9X_VIRTIO_H

#include <stdint.h>

/* PCI IDs (VirtIO Legacy / Transitional) */
#define VIRTIO_PCI_VENDOR_ID        0x1AF4
#define VIRTIO_PCI_DEV_NET_LEGACY   0x1000
#define VIRTIO_PCI_DEV_BLK_LEGACY   0x1001
#define VIRTIO_PCI_DEV_SCSI_LEGACY  0x1004

/* VirtIO Legacy PCI BAR0 I/O register offsets */
#define VIRTIO_PCI_HOST_FEATURES    0x00 /* 32-bit R   */
#define VIRTIO_PCI_GUEST_FEATURES   0x04 /* 32-bit R/W */
#define VIRTIO_PCI_QUEUE_PFN        0x08 /* 32-bit R/W (phys_addr >> 12) */
#define VIRTIO_PCI_QUEUE_NUM        0x0C /* 16-bit R   */
#define VIRTIO_PCI_QUEUE_SEL        0x0E /* 16-bit R/W */
#define VIRTIO_PCI_QUEUE_NOTIFY     0x10 /* 16-bit W   */
#define VIRTIO_PCI_STATUS           0x12 /*  8-bit R/W */
#define VIRTIO_PCI_ISR              0x13 /*  8-bit R (read-and-clear) */
#define VIRTIO_PCI_CONFIG_OFF       0x14 /* Device-specific config (no MSI-X) */

/* VirtIO Status register bits */
#define VIRTIO_STATUS_RESET         0x00
#define VIRTIO_STATUS_ACKNOWLEDGE   0x01
#define VIRTIO_STATUS_DRIVER        0x02
#define VIRTIO_STATUS_DRIVER_OK     0x04
#define VIRTIO_STATUS_FAILED        0x80

/* Legacy Split Virtqueue alignment & descriptor flags */
#define VIRTIO_PCI_VRING_ALIGN      4096U
#define VRING_DESC_F_NEXT           1
#define VRING_DESC_F_WRITE          2
#define VRING_DESC_F_INDIRECT       4

#define VRING_AVAIL_F_NO_INTERRUPT  1
#define VRING_USED_F_NO_NOTIFY      1

typedef struct __attribute__((packed)) {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} vring_desc_t;

typedef struct __attribute__((packed)) {
    volatile uint16_t flags;
    volatile uint16_t idx;
    volatile uint16_t ring[1]; /* variable length [qsize], followed by uint16_t used_event */
} vring_avail_t;

typedef struct __attribute__((packed)) {
    volatile uint32_t id;
    volatile uint32_t len;
} vring_used_elem_t;

typedef struct __attribute__((packed)) {
    volatile uint16_t flags;
    volatile uint16_t idx;
    vring_used_elem_t ring[1]; /* variable length [qsize], followed by uint16_t avail_event */
} vring_used_t;

static inline uint32_t vring_used_offset(uint16_t qsize)
{
    uint32_t desc_bytes  = (uint32_t)qsize * sizeof(vring_desc_t);
    uint32_t avail_bytes = 6U + 2U * (uint32_t)qsize;
    return (desc_bytes + avail_bytes + (VIRTIO_PCI_VRING_ALIGN - 1U)) & ~(VIRTIO_PCI_VRING_ALIGN - 1U);
}

static inline uint32_t vring_total_size(uint16_t qsize)
{
    uint32_t used_off   = vring_used_offset(qsize);
    uint32_t used_bytes = 6U + (uint32_t)qsize * sizeof(vring_used_elem_t);
    return (used_off + used_bytes + (VIRTIO_PCI_VRING_ALIGN - 1U)) & ~(VIRTIO_PCI_VRING_ALIGN - 1U);
}

/* VirtIO-SCSI queues */
#define VIRTIO_SCSI_VQ_CONTROL      0
#define VIRTIO_SCSI_VQ_EVENT        1
#define VIRTIO_SCSI_VQ_REQUEST      2
#define VIRTIO_SCSI_NUM_QUEUES      3

/* VirtIO-SCSI device config offsets relative to VIRTIO_PCI_CONFIG_OFF */
#define VIRTIO_SCSI_CFG_NUM_QUEUES  0x00
#define VIRTIO_SCSI_CFG_SEG_MAX     0x04
#define VIRTIO_SCSI_CFG_MAX_SECTORS 0x08
#define VIRTIO_SCSI_CFG_CMD_PER_LUN 0x0C
#define VIRTIO_SCSI_CFG_EVENT_SIZE  0x10
#define VIRTIO_SCSI_CFG_SENSE_SIZE  0x14
#define VIRTIO_SCSI_CFG_CDB_SIZE    0x18
#define VIRTIO_SCSI_CFG_MAX_CHANNEL 0x1C
#define VIRTIO_SCSI_CFG_MAX_TARGET  0x1E
#define VIRTIO_SCSI_CFG_MAX_LUN     0x20

/* VirtIO-SCSI fixed default request/response buffer sizes */
#define VIRTIO_SCSI_CDB_SIZE        32
#define VIRTIO_SCSI_SENSE_SIZE      96

/* VirtIO-SCSI command response codes */
#define VIRTIO_SCSI_S_OK                0
#define VIRTIO_SCSI_S_OVERRUN           1
#define VIRTIO_SCSI_S_ABORTED           2
#define VIRTIO_SCSI_S_BAD_TARGET        3
#define VIRTIO_SCSI_S_RESET             4
#define VIRTIO_SCSI_S_BUSY              5
#define VIRTIO_SCSI_S_TRANSPORT_FAILURE 6
#define VIRTIO_SCSI_S_TARGET_FAILURE    7
#define VIRTIO_SCSI_S_NEXUS_FAILURE     8
#define VIRTIO_SCSI_S_FAILURE           9
#define VIRTIO_SCSI_S_FUNCTION_SUCCEEDED 10
#define VIRTIO_SCSI_S_FUNCTION_REJECTED  11
#define VIRTIO_SCSI_S_FUNCTION_COMPLETE  0

/* VirtIO-SCSI Task Attributes */
#define VIRTIO_SCSI_S_SIMPLE            0
#define VIRTIO_SCSI_S_ORDERED           1
#define VIRTIO_SCSI_S_HEAD              2
#define VIRTIO_SCSI_S_ACA               3

/* VirtIO-SCSI Control Queue TMF Types & Subtypes */
#define VIRTIO_SCSI_T_TMF                       0
#define VIRTIO_SCSI_T_TMF_ABORT_TASK            0
#define VIRTIO_SCSI_T_TMF_ABORT_TASK_SET        1
#define VIRTIO_SCSI_T_TMF_CLEAR_ACA             2
#define VIRTIO_SCSI_T_TMF_CLEAR_TASK_SET        3
#define VIRTIO_SCSI_T_TMF_I_T_NEXUS_RESET       4
#define VIRTIO_SCSI_T_TMF_LOGICAL_UNIT_RESET    5
#define VIRTIO_SCSI_T_TMF_QUERY_TASK            6
#define VIRTIO_SCSI_T_TMF_QUERY_TASK_SET        7

typedef struct __attribute__((packed)) {
    uint8_t  lun[8];
    uint64_t tag;
    uint8_t  task_attr;
    uint8_t  prio;
    uint8_t  crn;
    uint8_t  cdb[VIRTIO_SCSI_CDB_SIZE];
} virtio_scsi_cmd_req_t;

typedef struct __attribute__((packed)) {
    uint32_t sense_len;
    uint32_t resid;
    uint16_t status_qualifier;
    uint8_t  status;
    uint8_t  response;
    uint8_t  sense[VIRTIO_SCSI_SENSE_SIZE];
} virtio_scsi_cmd_resp_t;

typedef struct __attribute__((packed)) {
    uint32_t type;
    uint32_t subtype;
    uint8_t  lun[8];
    uint64_t tag;
} virtio_scsi_ctrl_tmf_req_t;

typedef struct __attribute__((packed)) {
    uint8_t  response;
} virtio_scsi_ctrl_tmf_resp_t;

/* Compile-time layout assertions against VirtIO 1.0 / 0.9.5 spec */
typedef char assert_vring_desc_size[(sizeof(vring_desc_t) == 16) ? 1 : -1];
typedef char assert_vring_used_elem_size[(sizeof(vring_used_elem_t) == 8) ? 1 : -1];
typedef char assert_scsi_req_size[(sizeof(virtio_scsi_cmd_req_t) == 51) ? 1 : -1];
typedef char assert_scsi_resp_size[(sizeof(virtio_scsi_cmd_resp_t) == 108) ? 1 : -1];
typedef char assert_scsi_tmf_req_size[(sizeof(virtio_scsi_ctrl_tmf_req_t) == 24) ? 1 : -1];
typedef char assert_scsi_tmf_resp_size[(sizeof(virtio_scsi_ctrl_tmf_resp_t) == 1) ? 1 : -1];

/* =========================================================================
 * VirtIO-Net 0.9.5 (Legacy PCI) Definitions
 * ========================================================================= */
#define VIRTIO_NET_VQ_RX            0
#define VIRTIO_NET_VQ_TX            1
#define VIRTIO_NET_NUM_QUEUES       2

/* VirtIO-Net Feature Bits */
#define VIRTIO_NET_F_CSUM           (1U << 0)
#define VIRTIO_NET_F_GUEST_CSUM     (1U << 1)
#define VIRTIO_NET_F_MAC            (1U << 5)
#define VIRTIO_NET_F_GSO            (1U << 6)
#define VIRTIO_NET_F_MRG_RXBUF      (1U << 15)
#define VIRTIO_NET_F_STATUS         (1U << 16)
#define VIRTIO_NET_F_CTRL_VQ        (1U << 17)

/* VirtIO-Net Device-Specific Config Offsets (relative to VIRTIO_PCI_CONFIG_OFF) */
#define VIRTIO_NET_CFG_MAC          0x00 /* 6 bytes */
#define VIRTIO_NET_CFG_STATUS       0x06 /* uint16_t */

#define VIRTIO_NET_S_LINK_UP        1

/* Legacy 0.9.5 VirtIO-Net Packet Header (without MRG_RXBUF: 10 bytes) */
#define VIRTIO_NET_HDR_F_NEEDS_CSUM 1
#define VIRTIO_NET_HDR_GSO_NONE     0

typedef struct __attribute__((packed)) {
    uint8_t  flags;
    uint8_t  gso_type;
    uint16_t hdr_len;
    uint16_t gso_size;
    uint16_t csum_start;
    uint16_t csum_offset;
} virtio_net_hdr_t;

typedef char assert_net_hdr_size[(sizeof(virtio_net_hdr_t) == 10) ? 1 : -1];

#endif /* WIN9X_VIRTIO_H */
