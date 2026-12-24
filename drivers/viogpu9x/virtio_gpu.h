/*
 * virtio_gpu.h - VirtIO-GPU 2D & 3D (VirGL) Protocol Definitions
 *
 * Verified byte-for-byte against Linux UAPI <linux/virtio_gpu.h> and
 * OASIS VirtIO 1.2 Specification Section 5.7 (GPU Device).
 */
#ifndef VIOGPU_VIRTIO_GPU_H
#define VIOGPU_VIRTIO_GPU_H

#include "virtio_modern.h"

/* VirtIO-GPU Feature bits (low word, feature_select = 0) */
#define VIRTIO_GPU_F_VIRGL          (1UL << 0)  /* VirGL 3D acceleration */
#define VIRTIO_GPU_F_EDID           (1UL << 1)  /* EDID support */
#define VIRTIO_GPU_F_RESOURCE_UUID  (1UL << 2)
#define VIRTIO_GPU_F_RESOURCE_BLOB  (1UL << 3)
#define VIRTIO_GPU_F_CONTEXT_INIT   (1UL << 4)

/* Virtqueue indices */
#define VIRTIO_GPU_VQ_CONTROL       0u
#define VIRTIO_GPU_VQ_CURSOR        1u

/* Config event bits */
#define VIRTIO_GPU_EVENT_DISPLAY    (1UL << 0)

#define VIRTIO_GPU_MAX_SCANOUTS     16u

/* Control header flags */
#define VIRTIO_GPU_FLAG_FENCE       (1UL << 0)

/* Command & Response types */
#define VIRTIO_GPU_CMD_GET_DISPLAY_INFO         0x0100u
#define VIRTIO_GPU_CMD_RESOURCE_CREATE_2D       0x0101u
#define VIRTIO_GPU_CMD_RESOURCE_UNREF           0x0102u
#define VIRTIO_GPU_CMD_SET_SCANOUT              0x0103u
#define VIRTIO_GPU_CMD_RESOURCE_FLUSH           0x0104u
#define VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D      0x0105u
#define VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING  0x0106u
#define VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING  0x0107u
#define VIRTIO_GPU_CMD_GET_CAPSET_INFO          0x0108u
#define VIRTIO_GPU_CMD_GET_CAPSET               0x0109u
#define VIRTIO_GPU_CMD_GET_EDID                 0x010Au
#define VIRTIO_GPU_CMD_RESOURCE_ASSIGN_UUID     0x010Bu
#define VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB     0x010Cu
#define VIRTIO_GPU_CMD_SET_SCANOUT_BLOB         0x010Du

/* Blob memory & flag bits */
#define VIRTIO_GPU_BLOB_MEM_GUEST               0x0001u
#define VIRTIO_GPU_BLOB_MEM_HOST3D              0x0002u
#define VIRTIO_GPU_BLOB_MEM_HOST3D_GUEST        0x0003u
#define VIRTIO_GPU_BLOB_FLAG_USE_MAPPABLE       0x0001u
#define VIRTIO_GPU_BLOB_FLAG_USE_SHAREABLE      0x0002u
#define VIRTIO_GPU_BLOB_FLAG_USE_CROSS_DEVICE   0x0004u

/* 3D (VirGL) commands */
#define VIRTIO_GPU_CMD_CTX_CREATE               0x0200u
#define VIRTIO_GPU_CMD_CTX_DESTROY              0x0201u
#define VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE      0x0202u
#define VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE      0x0203u
#define VIRTIO_GPU_CMD_RESOURCE_CREATE_3D       0x0204u
#define VIRTIO_GPU_CMD_TRANSFER_TO_HOST_3D      0x0205u
#define VIRTIO_GPU_CMD_TRANSFER_FROM_HOST_3D    0x0206u
#define VIRTIO_GPU_CMD_SUBMIT_3D                0x0207u

/* Cursor commands (VQ 1) */
#define VIRTIO_GPU_CMD_UPDATE_CURSOR            0x0300u
#define VIRTIO_GPU_CMD_MOVE_CURSOR              0x0301u

/* Success responses */
#define VIRTIO_GPU_RESP_OK_NODATA               0x1100u
#define VIRTIO_GPU_RESP_OK_DISPLAY_INFO         0x1101u
#define VIRTIO_GPU_RESP_OK_CAPSET_INFO          0x1102u
#define VIRTIO_GPU_RESP_OK_CAPSET               0x1103u
#define VIRTIO_GPU_RESP_OK_EDID                 0x1104u

/* Error responses */
#define VIRTIO_GPU_RESP_ERR_UNSPEC              0x1200u
#define VIRTIO_GPU_RESP_ERR_OUT_OF_MEMORY       0x1201u
#define VIRTIO_GPU_RESP_ERR_INVALID_SCANOUT_ID  0x1202u
#define VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID 0x1203u
#define VIRTIO_GPU_RESP_ERR_INVALID_CONTEXT_ID  0x1204u
#define VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER   0x1205u

/* Pixel formats (matching Gallium PIPE_FORMAT / Win32 BGRA) */
#define VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM        1u
#define VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM        2u
#define VIRTIO_GPU_FORMAT_A8R8G8B8_UNORM        3u
#define VIRTIO_GPU_FORMAT_X8R8G8B8_UNORM        4u
#define VIRTIO_GPU_FORMAT_R8G8B8A8_UNORM        67u
#define VIRTIO_GPU_FORMAT_X8B8G8R8_UNORM        68u
#define VIRTIO_GPU_FORMAT_A8B8G8R8_UNORM        121u
#define VIRTIO_GPU_FORMAT_R8G8B8X8_UNORM        134u

/* Capset IDs */
#define VIRTIO_GPU_CAPSET_VIRGL                 1u
#define VIRTIO_GPU_CAPSET_VIRGL2                2u

/* Gallium / VirGL resource targets & bind flags */
#define VIRGL_PIPE_BUFFER                       0u
#define VIRGL_PIPE_TEXTURE_1D                   1u
#define VIRGL_PIPE_TEXTURE_2D                   2u
#define VIRGL_PIPE_TEXTURE_3D                   3u
#define VIRGL_PIPE_TEXTURE_CUBE                 4u

#define VIRGL_BIND_DEPTH_STENCIL                (1UL << 0)
#define VIRGL_BIND_RENDER_TARGET                (1UL << 1)
#define VIRGL_BIND_SAMPLER_VIEW                 (1UL << 3)
#define VIRGL_BIND_VERTEX_BUFFER                (1UL << 4)
#define VIRGL_BIND_INDEX_BUFFER                 (1UL << 5)
#define VIRGL_BIND_CONSTANT_BUFFER              (1UL << 6)
#define VIRGL_BIND_DISPLAY_TARGET               (1UL << 7)
#define VIRGL_BIND_CURSOR                       (1UL << 16)
#define VIRGL_BIND_CUSTOM                       (1UL << 17)
#define VIRGL_BIND_SCANOUT                      (1UL << 18)

#pragma pack(push, 1)

/* Device-specific MMIO config (VIRTIO_PCI_CAP_DEVICE_CFG, 16 bytes) */
typedef struct virtio_gpu_config {
    u32 events_read;
    u32 events_clear;
    u32 num_scanouts;
    u32 num_capsets;
} virtio_gpu_config_t;

/* Common control header (24 bytes) */
typedef struct virtio_gpu_ctrl_hdr {
    u32 type;
    u32 flags;
    u64 fence_id;
    u32 ctx_id;
    u32 padding;
} virtio_gpu_ctrl_hdr_t;

typedef struct virtio_gpu_rect {
    u32 x;
    u32 y;
    u32 width;
    u32 height;
} virtio_gpu_rect_t;

typedef struct virtio_gpu_display_one {
    virtio_gpu_rect_t r;
    u32 enabled;
    u32 flags;
} virtio_gpu_display_one_t;

/* GET_DISPLAY_INFO response (408 bytes) */
typedef struct virtio_gpu_resp_display_info {
    virtio_gpu_ctrl_hdr_t hdr;
    virtio_gpu_display_one_t pmodes[VIRTIO_GPU_MAX_SCANOUTS];
} virtio_gpu_resp_display_info_t;

/* RESOURCE_CREATE_2D (40 bytes) */
typedef struct virtio_gpu_resource_create_2d {
    virtio_gpu_ctrl_hdr_t hdr;
    u32 resource_id;
    u32 format;
    u32 width;
    u32 height;
} virtio_gpu_resource_create_2d_t;

/* RESOURCE_UNREF (32 bytes) */
typedef struct virtio_gpu_resource_unref {
    virtio_gpu_ctrl_hdr_t hdr;
    u32 resource_id;
    u32 padding;
} virtio_gpu_resource_unref_t;

/* SET_SCANOUT (48 bytes) */
typedef struct virtio_gpu_set_scanout {
    virtio_gpu_ctrl_hdr_t hdr;
    virtio_gpu_rect_t r;
    u32 scanout_id;
    u32 resource_id;
} virtio_gpu_set_scanout_t;

/* RESOURCE_FLUSH (48 bytes) */
typedef struct virtio_gpu_resource_flush {
    virtio_gpu_ctrl_hdr_t hdr;
    virtio_gpu_rect_t r;
    u32 resource_id;
    u32 padding;
} virtio_gpu_resource_flush_t;

/* TRANSFER_TO_HOST_2D (56 bytes) */
typedef struct virtio_gpu_transfer_to_host_2d {
    virtio_gpu_ctrl_hdr_t hdr;
    virtio_gpu_rect_t r;
    u64 offset;
    u32 resource_id;
    u32 padding;
} virtio_gpu_transfer_to_host_2d_t;

/* RESOURCE_ATTACH_BACKING (32 bytes + nr_entries * 16 bytes) */
typedef struct virtio_gpu_mem_entry {
    u64 addr;
    u32 length;
    u32 padding;
} virtio_gpu_mem_entry_t;

typedef struct virtio_gpu_resource_attach_backing {
    virtio_gpu_ctrl_hdr_t hdr;
    u32 resource_id;
    u32 nr_entries;
} virtio_gpu_resource_attach_backing_t;

/* RESOURCE_DETACH_BACKING (32 bytes) */
typedef struct virtio_gpu_resource_detach_backing {
    virtio_gpu_ctrl_hdr_t hdr;
    u32 resource_id;
    u32 padding;
} virtio_gpu_resource_detach_backing_t;

/* RESOURCE_CREATE_BLOB (56 bytes + nr_entries * 16 bytes) */
typedef struct virtio_gpu_resource_create_blob {
    virtio_gpu_ctrl_hdr_t hdr;
    u32 resource_id;
    u32 blob_mem;
    u32 blob_flags;
    u32 nr_entries;
    u64 blob_id;
    u64 size;
} virtio_gpu_resource_create_blob_t;

/* SET_SCANOUT_BLOB (96 bytes) */
typedef struct virtio_gpu_set_scanout_blob {
    virtio_gpu_ctrl_hdr_t hdr;
    virtio_gpu_rect_t r;
    u32 scanout_id;
    u32 resource_id;
    u32 width;
    u32 height;
    u32 format;
    u32 padding;
    u32 strides[4];
    u32 offsets[4];
} virtio_gpu_set_scanout_blob_t;

/* GET_CAPSET_INFO (32 bytes) / RESP_CAPSET_INFO (40 bytes) */
typedef struct virtio_gpu_get_capset_info {
    virtio_gpu_ctrl_hdr_t hdr;
    u32 capset_index;
    u32 padding;
} virtio_gpu_get_capset_info_t;

typedef struct virtio_gpu_resp_capset_info {
    virtio_gpu_ctrl_hdr_t hdr;
    u32 capset_id;
    u32 capset_max_version;
    u32 capset_max_size;
    u32 padding;
} virtio_gpu_resp_capset_info_t;

/* GET_CAPSET (32 bytes) / RESP_CAPSET (24 bytes + data) */
typedef struct virtio_gpu_get_capset {
    virtio_gpu_ctrl_hdr_t hdr;
    u32 capset_id;
    u32 capset_version;
} virtio_gpu_get_capset_t;

typedef struct virtio_gpu_resp_capset {
    virtio_gpu_ctrl_hdr_t hdr;
    /* followed by capset_data[] */
} virtio_gpu_resp_capset_t;

/* 3D: CTX_CREATE (96 bytes) */
typedef struct virtio_gpu_ctx_create {
    virtio_gpu_ctrl_hdr_t hdr;
    u32 nlen;
    u32 context_init;
    char debug_name[64];
} virtio_gpu_ctx_create_t;

/* 3D: CTX_DESTROY (24 bytes) */
typedef struct virtio_gpu_ctx_destroy {
    virtio_gpu_ctrl_hdr_t hdr;
} virtio_gpu_ctx_destroy_t;

/* 3D: CTX_ATTACH_RESOURCE / CTX_DETACH_RESOURCE (32 bytes) */
typedef struct virtio_gpu_ctx_resource {
    virtio_gpu_ctrl_hdr_t hdr;
    u32 resource_id;
    u32 padding;
} virtio_gpu_ctx_resource_t;

/* 3D: RESOURCE_CREATE_3D (72 bytes) */
typedef struct virtio_gpu_resource_create_3d {
    virtio_gpu_ctrl_hdr_t hdr;
    u32 resource_id;
    u32 target;
    u32 format;
    u32 bind;
    u32 width;
    u32 height;
    u32 depth;
    u32 array_size;
    u32 last_level;
    u32 nr_samples;
    u32 flags;
    u32 padding;
} virtio_gpu_resource_create_3d_t;

/* 3D: TRANSFER_TO_HOST_3D / TRANSFER_FROM_HOST_3D (72 bytes) */
typedef struct virtio_gpu_box {
    u32 x, y, z;
    u32 w, h, d;
} virtio_gpu_box_t;

typedef struct virtio_gpu_transfer_host_3d {
    virtio_gpu_ctrl_hdr_t hdr;
    virtio_gpu_box_t box;
    u64 offset;
    u32 resource_id;
    u32 level;
    u32 stride;
    u32 layer_stride;
} virtio_gpu_transfer_host_3d_t;

/* 3D: SUBMIT_3D (32 bytes + size bytes of VirGL DWORD commands) */
typedef struct virtio_gpu_cmd_submit {
    virtio_gpu_ctrl_hdr_t hdr;
    u32 size;
    u32 padding;
} virtio_gpu_cmd_submit_t;

/* Cursor: UPDATE_CURSOR / MOVE_CURSOR (56 bytes) */
typedef struct virtio_gpu_cursor_pos {
    u32 scanout_id;
    u32 x;
    u32 y;
    u32 padding;
} virtio_gpu_cursor_pos_t;

typedef struct virtio_gpu_update_cursor {
    virtio_gpu_ctrl_hdr_t hdr;
    virtio_gpu_cursor_pos_t pos;
    u32 resource_id;
    u32 hot_x;
    u32 hot_y;
    u32 padding;
} virtio_gpu_update_cursor_t;

#pragma pack(pop)

VIO_STATIC_ASSERT(sizeof(virtio_gpu_config_t) == 16, gpu_cfg_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_ctrl_hdr_t) == 24, ctrl_hdr_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_resp_display_info_t) == 408, disp_info_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_resource_create_2d_t) == 40, res_c2d_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_resource_unref_t) == 32, res_unref_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_set_scanout_t) == 48, set_scanout_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_resource_flush_t) == 48, res_flush_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_transfer_to_host_2d_t) == 56, xfer_2d_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_mem_entry_t) == 16, mem_entry_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_resource_attach_backing_t) == 32, attach_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_resource_detach_backing_t) == 32, detach_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_resource_create_blob_t) == 56, cblob_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_set_scanout_blob_t) == 96, sblob_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_get_capset_info_t) == 32, cap_info_req_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_resp_capset_info_t) == 40, cap_info_resp_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_get_capset_t) == 32, cap_req_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_resp_capset_t) == 24, cap_resp_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_ctx_create_t) == 96, ctx_create_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_ctx_destroy_t) == 24, ctx_destroy_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_ctx_resource_t) == 32, ctx_res_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_resource_create_3d_t) == 72, res_c3d_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_transfer_host_3d_t) == 72, xfer_3d_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_cmd_submit_t) == 32, submit_3d_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_cursor_pos_t) == 16, cur_pos_sz);
VIO_STATIC_ASSERT(sizeof(virtio_gpu_update_cursor_t) == 56, upd_cur_sz);

#endif /* VIOGPU_VIRTIO_GPU_H */
