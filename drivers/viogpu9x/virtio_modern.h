/*
 * virtio_modern.h - VirtIO 1.0+ Modern PCI Transport & Split Virtqueue Definitions
 *
 * Compatible with Open Watcom v2 (wcc386, wcc) and GCC/MinGW (i686-w64-mingw32-gcc).
 * Reference: OASIS VirtIO 1.2 Specification Section 2.7 & 4.1.4.
 */
#ifndef VIOGPU_VIRTIO_MODERN_H
#define VIOGPU_VIRTIO_MODERN_H

#if defined(__WATCOMC__) || defined(_MSC_VER)
typedef unsigned char      u8;
typedef unsigned short     u16;
typedef unsigned long      u32;
typedef unsigned __int64   u64;
typedef signed long        s32;
#else
#include <stdint.h>
typedef uint8_t            u8;
typedef uint16_t           u16;
typedef uint32_t           u32;
typedef uint64_t           u64;
typedef int32_t            s32;
#endif

#define VIO_STATIC_ASSERT(cond, name) typedef char vios_assert_##name[(cond) ? 1 : -1]

/* PCI Vendor & Device IDs for VirtIO-GPU */
#define VIRTIO_PCI_VENDOR_ID        0x1AF4u
#define VIRTIO_PCI_DEVICE_GPU       0x1050u  /* Modern VirtIO-GPU (virtio-gpu-pci & virtio-vga) */

/* PCI Configuration Space registers */
#define PCI_REG_VENDOR_ID           0x00u
#define PCI_REG_COMMAND             0x04u
#define PCI_REG_STATUS              0x06u
#define PCI_REG_REVISION            0x08u
#define PCI_REG_HEADER_TYPE         0x0Eu
#define PCI_REG_BAR0                0x10u
#define PCI_REG_SUBSYS_VENDOR       0x2Cu
#define PCI_REG_CAP_PTR             0x34u
#define PCI_REG_IRQ_LINE            0x3Cu

#define PCI_CMD_IO_SPACE            0x0001u
#define PCI_CMD_MEM_SPACE           0x0002u
#define PCI_CMD_BUS_MASTER          0x0004u
#define PCI_CMD_INTX_DISABLE        0x0400u

#define PCI_STATUS_CAP_LIST         0x0010u
#define PCI_CAP_ID_VNDR             0x09u

/* VirtIO 1.0 PCI Capability Types (cfg_type) */
#define VIRTIO_PCI_CAP_COMMON_CFG   1u
#define VIRTIO_PCI_CAP_NOTIFY_CFG   2u
#define VIRTIO_PCI_CAP_ISR_CFG      3u
#define VIRTIO_PCI_CAP_DEVICE_CFG   4u
#define VIRTIO_PCI_CAP_PCI_CFG      5u

/* VirtIO Device Status bits */
#define VIRTIO_STATUS_ACKNOWLEDGE   0x01u
#define VIRTIO_STATUS_DRIVER        0x02u
#define VIRTIO_STATUS_DRIVER_OK     0x04u
#define VIRTIO_STATUS_FEATURES_OK   0x08u
#define VIRTIO_STATUS_NEEDS_RESET   0x40u
#define VIRTIO_STATUS_FAILED        0x80u

/* VirtIO Feature bits (high word, feature_select = 1 -> bits 32..63) */
#define VIRTIO_F_VERSION_1_HI       (1UL << 0)   /* Bit 32: mandatory VirtIO 1.0 */

/* Virtqueue descriptor flags */
#define VRING_DESC_F_NEXT           1u
#define VRING_DESC_F_WRITE          2u
#define VRING_DESC_F_INDIRECT       4u

#define VRING_AVAIL_F_NO_INTERRUPT  1u
#define VRING_USED_F_NO_NOTIFY      1u

#pragma pack(push, 1)

/* VirtIO 1.0 PCI Capability header (16 bytes) */
typedef struct virtio_pci_cap {
    u8  cap_vndr;       /* 0x09 = PCI_CAP_ID_VNDR */
    u8  cap_next;       /* Next capability offset */
    u8  cap_len;        /* Capability length */
    u8  cfg_type;       /* VIRTIO_PCI_CAP_* */
    u8  bar;            /* BAR index 0..5 */
    u8  id;             /* Multiple caps ID */
    u8  padding[2];
    u32 offset;         /* Offset within BAR */
    u32 length;         /* Length within BAR */
} virtio_pci_cap_t;

typedef struct virtio_pci_notify_cap {
    virtio_pci_cap_t cap;
    u32 notify_off_multiplier;
} virtio_pci_notify_cap_t;

/* VirtIO 1.0 Common Configuration MMIO layout (56 bytes) */
typedef struct virtio_pci_common_cfg {
    u32 device_feature_select;  /* +0x00 RW */
    u32 device_feature;         /* +0x04 RO */
    u32 driver_feature_select;  /* +0x08 RW */
    u32 driver_feature;         /* +0x0C RW */
    u16 msix_config;            /* +0x10 RW */
    u16 num_queues;             /* +0x12 RO */
    u8  device_status;          /* +0x14 RW */
    u8  config_generation;      /* +0x15 RO */
    u16 queue_select;           /* +0x16 RW */
    u16 queue_size;             /* +0x18 RW */
    u16 queue_msix_vector;      /* +0x1A RW */
    u16 queue_enable;           /* +0x1C RW */
    u16 queue_notify_off;       /* +0x1E RO */
    u32 queue_desc_lo;          /* +0x20 RW */
    u32 queue_desc_hi;          /* +0x24 RW */
    u32 queue_avail_lo;         /* +0x28 RW */
    u32 queue_avail_hi;         /* +0x2C RW */
    u32 queue_used_lo;          /* +0x30 RW */
    u32 queue_used_hi;          /* +0x34 RW */
} virtio_pci_common_cfg_t;

/* Split Virtqueue structures */
typedef struct vring_desc {
    u64 addr;
    u32 len;
    u16 flags;
    u16 next;
} vring_desc_t;

typedef struct vring_used_elem {
    u32 id;
    u32 len;
} vring_used_elem_t;

#pragma pack(pop)

VIO_STATIC_ASSERT(sizeof(virtio_pci_cap_t) == 16, cap_sz);
VIO_STATIC_ASSERT(sizeof(virtio_pci_notify_cap_t) == 20, notify_cap_sz);
VIO_STATIC_ASSERT(sizeof(virtio_pci_common_cfg_t) == 56, common_cfg_sz);
VIO_STATIC_ASSERT(sizeof(vring_desc_t) == 16, vring_desc_sz);
VIO_STATIC_ASSERT(sizeof(vring_used_elem_t) == 8, vring_used_elem_sz);

#endif /* VIOGPU_VIRTIO_MODERN_H */
