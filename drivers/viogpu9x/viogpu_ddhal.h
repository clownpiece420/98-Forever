/*
 * viogpu_ddhal.h - Shared PR_SHARED Control Block between 16-bit viogpu9.drv
 *                  and 32-bit viogpudd.dll (Native Win98SE DirectDraw 2D + Direct3D 7 VirGL HAL)
 */
#ifndef VIOGPU_DDHAL_H
#define VIOGPU_DDHAL_H

#include "virtio_modern.h"

#define VIOGPU_DDHAL_MAGIC   0x44444756UL  /* 'VGDD' */
#define VIOGPU_DDHAL_VERSION 3UL

#pragma pack(push, 1)

typedef struct viogpu_ddhal_shm {
    u32 magic;
    u32 version;
    u32 driver_active;
    u32 width;
    u32 height;
    u32 bpp;
    u32 stride;
    u32 fb_linear;
    u32 fb_size;
    u32 vram_linear;
    u32 vram_size;
    u32 monitor_hz;
    u32 front_fp;        /* Currently displayed front-buffer linear pointer */
    u32 hInstance32;     /* HINSTANCE of viogpudd.dll */
    u32 lock_dirty;      /* Primary Lock dirty rect tracking */
    u32 lock_x0;
    u32 lock_y0;
    u32 lock_x1;
    u32 lock_y1;
    u32 blt_count;       /* Telemetry counters */
    u32 flip_count;
    u32 lock_count;

    /* 32-bit DirectDraw 2D HAL callback addresses populated by viogpudd.dll DriverInit */
    u32 cb_DestroyDriver;
    u32 cb_CanCreateSurface;
    u32 cb_CreateSurface;
    u32 cb_WaitForVerticalBlank;
    u32 cb_GetScanLine;
    u32 cb_SetExclusiveMode;
    u32 cb_FlipToGDISurface;

    u32 cb_DestroySurface;
    u32 cb_Lock;
    u32 cb_Unlock;
    u32 cb_Blt;
    u32 cb_Flip;
    u32 cb_GetBltStatus;
    u32 cb_GetFlipStatus;
    u32 cb_SetColorKey;
    u32 cb_AddAttachedSurface;
    u32 cb_DestroyPalette;
    u32 cb_SetEntries;

    /* 32-bit Direct3D 7 VirGL HAL pointers populated by viogpudd.dll DriverInit */
    u32 has_3d;
    u32 cb_GetDriverInfo;
    u32 d3d_global_ptr;
    u32 d3d_callbacks_ptr;
    u32 d3d_draw_count;
    u32 d3d_tri_count;
    u32 d3d_present3d_count;

    /* [2.1] DirectDraw Palette HAL callbacks */
    u32 cb_CreatePalette;
    u32 cb_SetPalette;

    /* [1.5] Direct3D Execute/Vertex Buffer HAL callbacks (DDHAL_DDEXEBUFCALLBACKS) */
    u32 cb_CanCreateExecuteBuffer;
    u32 cb_CreateExecuteBuffer;
    u32 cb_DestroyExecuteBuffer;
    u32 cb_LockExecuteBuffer;
    u32 cb_UnlockExecuteBuffer;

    /* Sync state & telemetry */
    u32 scanout_is_3d;        /* 1 while scanout 0 is bound to a VirGL 3D front buffer */
    u32 lock_refcnt;          /* Active primary Lock32 refcount */
    u32 d3d_static_vb_hits;   /* [1.5] Static GPU VB cache hits */
    u32 d3d_static_vb_uploads;/* [1.5] Static GPU VB promotions/uploads */
    u32 reserved0;

    /* [DX8 Audit] Fullscreen hardware gamma ramp (fits inside existing 4096-byte PR_SHARED page) */
    u32 gamma_gen;            /* Monotonic counter incremented on every DDIGammaRamp SET */
    u32 gamma_non_identity;   /* 1 if current ramp differs from identity, 0 if identity */
    u16 gamma_ramp[3][256];   /* [0]=R, [1]=G, [2]=B 16-bit Win9x gamma ramp */
} viogpu_ddhal_shm_t;

#pragma pack(pop)

#endif /* VIOGPU_DDHAL_H */
