/*
 * viogpu_d3d.h - Internal interface between viogpudd.c (DirectDraw 2D HAL)
 *                and viogpud3d.c (Direct3D 7 VirGL Hardware Accelerator HAL)
 */
#ifndef VIOGPU_D3D_H
#define VIOGPU_D3D_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ddraw.h>
#include <ddrawi.h>
#include <stdint.h>
#include "viogpu_ddhal.h"

/* Provided by viogpudd.c */
HANDLE viogpu_dd_get_vxd(void);
void   viogpu_dd_ensure_pid_fresh(void);
viogpu_ddhal_shm_t *viogpu_dd_get_shm(void);
DWORD WINAPI viogpu_dd_get_blt_status(LPDDHAL_GETBLTSTATUSDATA pd);
void  viogpu_dd_sync_rect_to_scanout(uint32_t src_fp, uint32_t src_pitch,
                                     uint32_t x, uint32_t y, uint32_t w, uint32_t h);
void  viogpu_dd_release_pid_vxd(DWORD target_pid, int close_if_self);
void  viogpu_dd_purge_exebuf_pid(DWORD pid);

/* Provided by viogpud3d.c */
void  viogpu_d3d_init(viogpu_ddhal_shm_t *shm);
DWORD WINAPI viogpu_d3d_get_driver_info(LPDDHAL_GETDRIVERINFODATA pd);
void  viogpu_d3d_sync_surface(LPDDRAWI_DDRAWSURFACE_LCL lcl);
int   viogpu_d3d_try_present_3d(LPDDRAWI_DDRAWSURFACE_LCL targ);
int   viogpu_d3d_try_present_3d_ex(LPDDRAWI_DDRAWSURFACE_LCL targ, uint32_t front_fp, int keep_bb_dirty);
void  viogpu_d3d_on_destroy_surface(LPDDRAWI_DDRAWSURFACE_LCL lcl);
void  viogpu_d3d_on_surface_modified(LPDDRAWI_DDRAWSURFACE_LCL lcl);
void  viogpu_d3d_on_surface_modified_rect(LPDDRAWI_DDRAWSURFACE_LCL lcl,
                                          const RECT *rc, uint32_t z0, uint32_t z1);
void  viogpu_d3d_on_process_detach(DWORD pid);
void  viogpu_d3d_on_pid_reuse(DWORD pid);

/* [1.5] Persistent Static GPU Vertex Buffer lifecycle hooks */
void  viogpu_d3d_on_create_vb(LPDDRAWI_DDRAWSURFACE_LCL lcl, uint32_t size, DWORD caps2);
void  viogpu_d3d_on_lock_vb(LPDDRAWI_DDRAWSURFACE_LCL lcl, DWORD dwFlags, uint32_t off, uint32_t end);
void  viogpu_d3d_on_unlock_vb(LPDDRAWI_DDRAWSURFACE_LCL lcl);
int   viogpu_d3d_on_destroy_vb(LPDDRAWI_DDRAWSURFACE_LCL lcl);

/* [2.1] DirectDraw Palette HAL hooks for 8-bit palettized textures */
void  viogpu_d3d_on_create_palette(LPDDRAWI_DDRAWPALETTE_GBL pal_gbl);
void  viogpu_d3d_on_set_palette(LPDDRAWI_DDRAWSURFACE_LCL surf_lcl, LPDDRAWI_DDRAWPALETTE_GBL pal_gbl);
void  viogpu_d3d_on_palette_entries(LPDDRAWI_DDRAWPALETTE_GBL pal_gbl);
void  viogpu_d3d_on_destroy_palette(LPDDRAWI_DDRAWPALETTE_GBL pal_gbl);

#endif /* VIOGPU_D3D_H */
