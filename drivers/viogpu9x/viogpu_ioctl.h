/*
 * viogpu_ioctl.h - Ring-0/Ring-3 DeviceIoControl & 16-bit PM API ABI for VIOGPU9.VXD
 *
 * Shared between:
 *   - viogpu9.vxd (Ring-0 VxD mini-VDD + VirtIO-GPU 2D/3D transport)
 *   - viogpu9.drv (16-bit Win98 DIBENG display driver via PM API)
 *   - virgltest.exe / OpenGL ICD (32-bit Ring-3 via \\.\VIOGPU9.VXD)
 */
#ifndef VIOGPU_IOCTL_H
#define VIOGPU_IOCTL_H

#include "virtio_modern.h"

/* Win98 VxD Device ID for VIOGPU9.VXD (used by INT 2Fh AX=1684h BX=VIOGPU9_DEV_ID) */
#define VIOGPU9_DEV_ID              0x4756u  /* 'VG' */
#define VIOGPU9_ABI_VERSION         0x00010000UL

/* DeviceIoControl codes (Win9x VxD convention: simple sequential codes >= 1) */
#define IOCTL_VIOGPU_GET_INFO           0x01u  /* Out: viogpu_info_t */
#define IOCTL_VIOGPU_SET_MODE           0x02u  /* In:  viogpu_mode_req_t, Out: viogpu_mode_resp_t */
#define IOCTL_VIOGPU_FLUSH_2D           0x03u  /* In:  viogpu_rect_req_t (transfer+flush scanout 0) */
#define IOCTL_VIOGPU_DRAW_TEST_PATTERN  0x04u  /* In:  optional u32 variant -> draws 2D test banner */
#define IOCTL_VIOGPU_CURSOR_SET         0x05u  /* In:  viogpu_cursor_req_t (64x64 BGRA + hotspot) */
#define IOCTL_VIOGPU_CURSOR_MOVE        0x06u  /* In:  viogpu_cursor_move_t */
#define IOCTL_VIOGPU_SET_PALETTE        0x07u  /* In:  viogpu_pal_req_t (8-bpp palette entries) */

/* VirGL 3D Bridge IOCTLs (0x20..0x2F) */
#define IOCTL_VIOGPU_GET_CAPSET_INFO    0x20u  /* In: u32 index, Out: viogpu_capset_info_t */
#define IOCTL_VIOGPU_GET_CAPSET         0x21u  /* In: viogpu_capset_req_t, Out: raw capset bytes */
#define IOCTL_VIOGPU_CTX_CREATE         0x22u  /* In: viogpu_ctx_create_t, Out: u32 ctx_id */
#define IOCTL_VIOGPU_CTX_DESTROY        0x23u  /* In: u32 ctx_id */
#define IOCTL_VIOGPU_RES_CREATE_3D      0x24u  /* In: viogpu_res_create_3d_t, Out: viogpu_res_info_t */
#define IOCTL_VIOGPU_RES_UNREF          0x25u  /* In: u32 res_id */
#define IOCTL_VIOGPU_CTX_ATTACH         0x26u  /* In: viogpu_ctx_res_t */
#define IOCTL_VIOGPU_CTX_DETACH         0x27u  /* In: viogpu_ctx_res_t */
#define IOCTL_VIOGPU_TRANSFER_TO_3D     0x28u  /* In: viogpu_xfer_3d_t */
#define IOCTL_VIOGPU_TRANSFER_FROM_3D   0x29u  /* In: viogpu_xfer_3d_t */
#define IOCTL_VIOGPU_SUBMIT_3D          0x2Au  /* In: viogpu_submit_3d_t + DWORD stream */
#define IOCTL_VIOGPU_SET_SCANOUT_RES    0x2Bu  /* In: viogpu_scanout_req_t (bind any 2D/3D res to scanout) */
#define IOCTL_VIOGPU_FLUSH_RES          0x2Cu  /* In: viogpu_flush_res_t (flush any 2D/3D res) */
#define IOCTL_VIOGPU_PRESENT_3D             0x2Du  /* In: viogpu_scanout_req_t (zero-readback scanout+flush!) */
#define IOCTL_VIOGPU_SUBMIT_AND_PRESENT_3D  0x2Eu  /* In: viogpu_submit_present_3d_t + DWORD stream (1-kick frame!) */

/* High-bit flag in viogpu_submit_3d_t.ctx_id / viogpu_submit_present_3d_t.ctx_id */
#define VIOGPU_SUBMIT_F_SYNC                0x80000000UL /* Drain all in-flight async 3D before return (sz=0 allowed) */

/* Stage-2 Zero-Copy Linux Portal IVSHMEM Bridge (0x30) & Debug Log (0x31) */
#define IOCTL_VIOGPU_MAP_PORTAL_SHM     0x30u  /* Out: viogpu_portal_shm_t (maps PCI 1AF4:1110 BAR2 -> PR_SHARED) */
#define IOCTL_VIOGPU_DBG_LOG            0x31u  /* In:  null-terminated ASCII string -> port 0xE9 debugcon */

/* 16-bit Protected Mode API function numbers (Client_AX in PM_API_Proc) */
#define VIOGPU_PM_GET_VERSION           0x0000u  /* Ret: AX=major, DX=minor, ECX=dev_flags */
#define VIOGPU_PM_SET_MODE              0x0001u  /* In: BX=w, CX=h, DX=bpp -> Ret: EAX=fb_lin, EDX=stride, CF=err */
#define VIOGPU_PM_FLUSH_RECT            0x0002u  /* In: BX=x, CX=y, SI=w, DI=h -> Ret: CF=err */
#define VIOGPU_PM_RESTORE_VGA           0x0003u  /* Detach scanout / return to VGA text mode */
#define VIOGPU_PM_GET_DISPLAY_INFO      0x0004u  /* Ret: BX=pref_w, CX=pref_h, DX=num_scanouts */
#define VIOGPU_PM_CURSOR_MOVE           0x0005u  /* In: BX=x, CX=y, DX=visible */
#define VIOGPU_PM_CURSOR_UPDATE         0x0006u  /* In: BX=hot_x, CX=hot_y, DX=show, ESI=lin_addr_or_1_for_shared */
#define VIOGPU_PM_GET_FB_LINEAR         0x0007u  /* Ret: EAX=fb_lin, ECX=fb_size, EDX=stride */
#define VIOGPU_PM_GET_CURSOR_BUF        0x0008u  /* Ret: EAX=cur_fb_lin (PR_SHARED 64x64 BGRA), ECX=16384 */
#define VIOGPU_PM_GET_DDRAW_MEM         0x0009u  /* Ret: EAX=dd_shm_lin (4KB), EBX=dd_vram_lin (32MB), ECX=dd_vram_sz */
#define VIOGPU_PM_SET_PALETTE           0x000Au  /* In: BX=start, CX=count, ESI=lin_addr_of_u32_rgb_entries */

/* Device flags reported in viogpu_info_t.flags */
#define VIOGPU_FLAG_READY               (1UL << 0)
#define VIOGPU_FLAG_VIRGL               (1UL << 1)
#define VIOGPU_FLAG_EDID                (1UL << 2)
#define VIOGPU_FLAG_HAS_VGA             (1UL << 3)  /* virtio-vga (has legacy BAR0) */
#define VIOGPU_FLAG_SCANOUT_ACTIVE      (1UL << 4)
#define VIOGPU_FLAG_VTD_TSC_RT          (1UL << 5)  /* Ring-0 RDTSC VTD_Get_Real_Time (QPC) active */
#define VIOGPU_FLAG_VTD_TSC_USC         (1UL << 6)  /* Ring-0 RDTSC VTD_Update_System_Clock (timeGetTime) active */
#define VIOGPU_FLAG_ASYNC_3D            (1UL << 7)  /* Multi-buffered Async SUBMIT_3D / PRESENT_3D active */
#define VIOGPU_FLAG_ASYNC_3D_256K       (1UL << 8)  /* 4x256 KB Async SUBMIT_3D ring active (up to 65000 DW/batch) */

#pragma pack(push, 1)

typedef struct viogpu_info {
    u32 abi_version;
    u32 flags;
    u32 pci_bdf;                /* (bus<<8)|(dev<<3)|func */
    u32 irq_line;
    u32 feat_lo;
    u32 feat_hi;
    u32 num_scanouts;
    u32 num_capsets;
    u32 display_w;              /* Preferred/host display width */
    u32 display_h;              /* Preferred/host display height */
    u32 cur_w;                  /* Active scanout width */
    u32 cur_h;                  /* Active scanout height */
    u32 cur_bpp;                /* Active scanout bpp (32) */
    u32 cur_stride;             /* Active scanout bytes/row */
    u32 fb_linear;              /* Shared Ring-3/Ring-0 linear address of 2D framebuffer */
    u32 fb_size;                /* Framebuffer size in bytes */
    u32 fb_res_id;              /* Active 2D scanout resource_id */
    u32 cmd_count;              /* Total controlq commands executed */
    u32 err_count;              /* Total error responses */
} viogpu_info_t;

typedef struct viogpu_mode_req {
    u32 width;
    u32 height;
    u32 bpp;                    /* 32 supported */
    u32 flags;
} viogpu_mode_req_t;

typedef struct viogpu_mode_resp {
    u32 width;
    u32 height;
    u32 bpp;
    u32 stride;
    u32 fb_linear;              /* Directly writable from Ring-3! */
    u32 fb_size;
    u32 res_id;
    u32 reserved;
} viogpu_mode_resp_t;

typedef struct viogpu_rect_req {
    u32 x;
    u32 y;
    u32 width;
    u32 height;
} viogpu_rect_req_t;

typedef struct viogpu_cursor_req {
    u32 hot_x;
    u32 hot_y;
    u32 x;
    u32 y;
    u32 visible;
    u32 pixels[64 * 64];        /* 64x64 BGRA8888 */
} viogpu_cursor_req_t;

typedef struct viogpu_cursor_move {
    u32 x;
    u32 y;
    u32 visible;
} viogpu_cursor_move_t;

typedef struct viogpu_pal_req {
    u32 start;
    u32 count;
    u32 entries[256];           /* 0x00RRGGBB (or PALETTEENTRY R|G<<8|B<<16 when flags bit 0 set) */
    u32 flags;                  /* bit 0: entries are Win32 PALETTEENTRY (R in low byte) */
} viogpu_pal_req_t;

typedef struct viogpu_capset_info {
    u32 capset_id;
    u32 max_version;
    u32 max_size;
    u32 resp_type;
} viogpu_capset_info_t;

typedef struct viogpu_capset_req {
    u32 capset_id;
    u32 capset_version;
} viogpu_capset_req_t;

typedef struct viogpu_ctx_create {
    u32 ctx_id;                 /* 0 = auto-assign, else requested ID */
    u32 context_init;
    char name[64];
} viogpu_ctx_create_t;

typedef struct viogpu_res_create_3d {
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
    u32 backing_size;           /* Bytes of Ring-3 shared backing memory to allocate & attach (0 = none) */
} viogpu_res_create_3d_t;

typedef struct viogpu_res_info {
    u32 res_id;
    u32 backing_linear;         /* Shared Ring-3/Ring-0 linear address (0 if backing_size == 0) */
    u32 backing_size;
    u32 resp_type;
} viogpu_res_info_t;

typedef struct viogpu_ctx_res {
    u32 ctx_id;
    u32 res_id;
} viogpu_ctx_res_t;

typedef struct viogpu_xfer_3d {
    u32 ctx_id;
    u32 res_id;
    u32 x, y, z;
    u32 w, h, d;
    u32 offset_lo;
    u32 offset_hi;
    u32 level;
    u32 stride;
    u32 layer_stride;
} viogpu_xfer_3d_t;

typedef struct viogpu_submit_3d {
    u32 ctx_id;
    u32 size;                   /* Byte length of VirGL DWORD stream immediately following */
    /* u32 cmds[]; */
} viogpu_submit_3d_t;

typedef struct viogpu_submit_present_3d {
    u32 ctx_id;                 /* VirGL ctx_id (may OR VIOGPU_SUBMIT_F_SYNC) */
    u32 size;                   /* Byte length of VirGL DWORD stream immediately following (0 = present only) */
    u32 scanout_id;
    u32 res_id;
    u32 x, y, width, height;
    /* u32 cmds[]; */
} viogpu_submit_present_3d_t;

typedef struct viogpu_scanout_req {
    u32 scanout_id;
    u32 res_id;
    u32 x, y, width, height;
} viogpu_scanout_req_t;

typedef struct viogpu_flush_res {
    u32 res_id;
    u32 x, y, width, height;
} viogpu_flush_res_t;

typedef struct viogpu_portal_shm {
    u32 linear_addr;            /* Ring-3 PR_SHARED linear address of ivshmem-plain BAR2 */
    u32 size_bytes;             /* Mapped size in bytes */
    u32 phys_addr;              /* Physical BAR2 address */
    u32 pci_bdf;                /* (bus<<8)|(dev<<3)|func */
} viogpu_portal_shm_t;

#pragma pack(pop)

#endif /* VIOGPU_IOCTL_H */
