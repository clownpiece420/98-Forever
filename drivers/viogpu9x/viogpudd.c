/*
 * viogpudd.c - Native 32-bit Windows 98 SE DirectDraw 2D HAL Driver (viogpudd.dll)
 *
 * Loaded by DDRAW.DLL via viogpu9.drv DCICOMMAND (DDGET32BITDRIVERNAME).
 * Implements hardware-accelerated DirectDraw 2D:
 *   - 32 MB linear PR_SHARED off-screen VRAM surface pool
 *   - Fast 32-bit Blt: DDBLT_COLORFILL, overlap-safe SRCCOPY, DDBLT_KEYSRC
 *     transparent sprites, 16.16 fixed-point Stretch/Shrink, Mirror X/Y
 *   - Tear-free Flip (2/3/N-buffer chains) + VSync pacing
 *   - Zero-stall primary Lock/Unlock dirty-rect flushing over VIOGPU9.VXD
 *     async shared-IRQ 10 pipeline!
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ddraw.h>
#include <ddrawi.h>
#include <stdint.h>

#include "viogpu_ioctl.h"
#include "viogpu_ddhal.h"
#include "viogpu_d3d.h"
#include "viogpu_d3d8_ddi.h"
#include "viogpu_d3d9_ddi.h"

/* MinGW ddrawi.h forward-declares these 7 standard Win98 DDHAL callback structs
 * without defining their bodies — define them here with exact Win98 DDK layout. */
#ifndef DDWAITVB_I_TESTVB
#define DDWAITVB_I_TESTVB 0x80000006UL
#endif

typedef struct _DDHAL_WAITFORVERTICALBLANKDATA {
    LPDDRAWI_DIRECTDRAW_GBL      lpDD;
    DWORD                        dwFlags;
    DWORD                        bIsInVB;
    DWORD                        hEvent;
    HRESULT                      ddRVal;
    LPDDHAL_WAITFORVERTICALBLANK WaitForVerticalBlank;
} DDHAL_WAITFORVERTICALBLANKDATA;

typedef struct _DDHAL_GETSCANLINEDATA {
    LPDDRAWI_DIRECTDRAW_GBL lpDD;
    DWORD                   dwScanLine;
    HRESULT                 ddRVal;
    LPDDHAL_GETSCANLINE     GetScanLine;
} DDHAL_GETSCANLINEDATA;

typedef struct _DDHAL_FLIPTOGDISURFACEDATA {
    LPDDRAWI_DIRECTDRAW_GBL  lpDD;
    DWORD                    dwToGDI;
    DWORD                    dwReserved;
    HRESULT                  ddRVal;
    LPDDHAL_FLIPTOGDISURFACE FlipToGDISurface;
} DDHAL_FLIPTOGDISURFACEDATA;

typedef struct _DDHAL_GETBLTSTATUSDATA {
    LPDDRAWI_DIRECTDRAW_GBL    lpDD;
    LPDDRAWI_DDRAWSURFACE_LCL  lpDDSurface;
    DWORD                      dwFlags;
    HRESULT                    ddRVal;
    LPDDHALSURFCB_GETBLTSTATUS GetBltStatus;
} DDHAL_GETBLTSTATUSDATA;

typedef struct _DDHAL_GETFLIPSTATUSDATA {
    LPDDRAWI_DIRECTDRAW_GBL     lpDD;
    LPDDRAWI_DDRAWSURFACE_LCL   lpDDSurface;
    DWORD                       dwFlags;
    HRESULT                     ddRVal;
    LPDDHALSURFCB_GETFLIPSTATUS GetFlipStatus;
} DDHAL_GETFLIPSTATUSDATA;

typedef struct _DDHAL_SETCOLORKEYDATA {
    LPDDRAWI_DIRECTDRAW_GBL   lpDD;
    LPDDRAWI_DDRAWSURFACE_LCL lpDDSurface;
    DWORD                     dwFlags;
    DDCOLORKEY                ckNew;
    HRESULT                   ddRVal;
    LPDDHALSURFCB_SETCOLORKEY SetColorKey;
} DDHAL_SETCOLORKEYDATA;

typedef struct _DDHAL_ADDATTACHEDSURFACEDATA {
    LPDDRAWI_DIRECTDRAW_GBL          lpDD;
    LPDDRAWI_DDRAWSURFACE_LCL        lpDDSurface;
    LPDDRAWI_DDRAWSURFACE_LCL        lpSurfAttached;
    HRESULT                          ddRVal;
    LPDDHALSURFCB_ADDATTACHEDSURFACE AddAttachedSurface;
} DDHAL_ADDATTACHEDSURFACEDATA;

#define FOURCC_DXT1 0x31545844UL
#define FOURCC_DXT2 0x32545844UL
#define FOURCC_DXT3 0x33545844UL
#define FOURCC_DXT4 0x34545844UL
#define FOURCC_DXT5 0x35545844UL

static inline int is_dxt_fourcc(DWORD fcc) {
    return (fcc == FOURCC_DXT1 || fcc == FOURCC_DXT2 || fcc == FOURCC_DXT3 ||
            fcc == FOURCC_DXT4 || fcc == FOURCC_DXT5) ? 1 : 0;
}

static inline int is_bc_fourcc(DWORD fcc) {
    return (is_dxt_fourcc(fcc) || fcc == MY_D3DFMT_ATI1 || fcc == MY_D3DFMT_ATI2) ? 1 : 0;
}

static inline uint32_t bc_block_bytes(DWORD fcc) {
    return (fcc == FOURCC_DXT1 || fcc == MY_D3DFMT_ATI1) ? 8u : 16u;
}

/* [2.9] DirectDraw YUV FourCC video surface formats */
#define FOURCC_YUY2 0x32595559UL
#define FOURCC_UYVY 0x59565955UL
#define FOURCC_YV12 0x32315659UL
#define FOURCC_I420 0x30323449UL
#define FOURCC_IYUV 0x56555949UL

#ifndef DDHAL_PLEASEALLOC_BLOCKSIZE
#define DDHAL_PLEASEALLOC_BLOCKSIZE 0x00000002L
#endif

static inline int is_yuv_fourcc(DWORD fcc) {
    return (fcc == FOURCC_YUY2 || fcc == FOURCC_UYVY ||
            fcc == FOURCC_YV12 || fcc == FOURCC_I420 ||
            fcc == FOURCC_IYUV) ? 1 : 0;
}

static inline int is_yuv_planar(DWORD fcc) {
    return (fcc == FOURCC_YV12 || fcc == FOURCC_I420 ||
            fcc == FOURCC_IYUV) ? 1 : 0;
}

static HINSTANCE g_hInst = NULL;
static viogpu_ddhal_shm_t *g_shm = NULL;

/* Win98SE shared-arena (0xB0100000, IMAGE_SCN_MEM_SHARED) x86 spinlock:
 * Process-local Win32 CRITICAL_SECTION is invalid across processes in shared BSS! */
static inline void spin_lock(volatile LONG *lk) {
    uint32_t spins = 0u;
    for (;;) {
        LONG prev = 1;
        __asm__ __volatile__ (
            "lock xchgl %0, %1"
            : "+r"(prev), "+m"(*lk)
            :
            : "memory"
        );
        if (prev == 0) return;
        spins++;
        if (spins < 64u) {
            __asm__ __volatile__ ("pause" ::: "memory");
        } else {
            Sleep(0);
            spins = 0u;
        }
    }
}

static inline void spin_unlock(volatile LONG *lk) {
    __asm__ __volatile__ ("" ::: "memory");
    *lk = 0;
}

/* [P0-11] 64-slot per-PID \\.\VIOGPU9 handle table protected by shared spinlock
 * (never evicts live PIDs; never holds g_vxd_lock across CreateFileA/CloseHandle!) */
#define MAX_VXD_PIDS 64
typedef struct {
    DWORD    pid;
    HANDLE   hVxd;
    uint32_t gen;
} pid_vxd_t;

static pid_vxd_t     g_vxd_tbl[MAX_VXD_PIDS];
static uint32_t      g_vxd_next_gen = 1u;
static volatile LONG g_vxd_lock = 0;
static volatile LONG g_reuse_lock = 0;

static inline uint32_t vxd_alloc_gen_locked(void) {
    uint32_t g = g_vxd_next_gen++;
    if (g == 0u) g = g_vxd_next_gen++;
    return g;
}

/* [P2-1] Shared spinlock protecting g_shm->lock_refcnt, primary dirty rect,
 * and active per-surface Lock32->Unlock32 sub-rect/sub-volume tracking */
static volatile LONG g_lock_state_lock = 0;

/* [Track 5 P2-5 / Track 1 P2-3] Active Lock32->Unlock32 sub-rect/sub-volume tracking */
#define MAX_SURF_LOCKS 64u
typedef struct {
    DWORD    pid;
    uint32_t fp;
    uint32_t refcnt;
    uint8_t  readonly;
    uint8_t  has_rect;
    uint8_t  is_vol;
    uint8_t  used;
    RECT     rc;
    uint32_t z0;
    uint32_t z1;
} surf_lock_rec_t;

static surf_lock_rec_t g_surf_locks[MAX_SURF_LOCKS];

/* [2.1] Active primary surface palette tracking (shared across processes) */
static volatile LONG             g_pal_lock = 0;
static LPDDRAWI_DDRAWPALETTE_GBL g_primary_pal = NULL;
static DWORD                     g_primary_pal_pid = 0;

/* [DX8 1.2 + Volume + Track 1 P0-10] PID-filtered O(1) Knuth-R hash table tracking
 * HeapAlloc VB/IB and VirtualAlloc volume texture backing pointers so
 * DestroyExecuteBuffer32 / DestroySurface32 safely free our blocks even if
 * d3d8.dll passes a temporary LCL, while never freeing sysmem or another
 * process's memory (e.g. DDHELP.EXE). */
#define EXEBUF_HT_SIZE    8192u
#define EXEBUF_HT_MASK    (EXEBUF_HT_SIZE - 1u)
#define ALLOC_KIND_HEAP   1u
#define ALLOC_KIND_VALLOC 2u

typedef struct {
    DWORD    pid;
    uint32_t fp;
    uint32_t kind;
    uint32_t raw_ptr;
} exebuf_alloc_t;

static exebuf_alloc_t g_exebuf_ht[EXEBUF_HT_SIZE];
static uint32_t       g_exebuf_count = 0u;
static volatile LONG  g_exebuf_lock = 0;

static inline uint32_t exebuf_hash(DWORD pid, uint32_t fp) {
    uint32_t h = ((uint32_t)pid * 2654435761u) ^ (fp * 2246822519u);
    h ^= h >> 16;
    return h & EXEBUF_HT_MASK;
}

static void exebuf_ht_delete_slot_locked(uint32_t i) {
    uint32_t j = i;
    for (;;) {
        uint32_t k;
        j = (j + 1u) & EXEBUF_HT_MASK;
        if (g_exebuf_ht[j].fp == 0u) {
            break;
        }
        k = exebuf_hash(g_exebuf_ht[j].pid, g_exebuf_ht[j].fp);
        if (((i - k) & EXEBUF_HT_MASK) < ((j - k) & EXEBUF_HT_MASK)) {
            g_exebuf_ht[i] = g_exebuf_ht[j];
            i = j;
        }
    }
    g_exebuf_ht[i].pid     = 0u;
    g_exebuf_ht[i].fp      = 0u;
    g_exebuf_ht[i].kind    = 0u;
    g_exebuf_ht[i].raw_ptr = 0u;
    if (g_exebuf_count > 0u) g_exebuf_count--;
}

static int exebuf_alloc_insert_raw(DWORD pid, uint32_t fp, uint32_t kind, uint32_t raw_ptr) {
    uint32_t i;
    if (pid == 0u || fp == 0u) return 0;
    spin_lock(&g_exebuf_lock);
    i = exebuf_hash(pid, fp);
    while (g_exebuf_ht[i].fp != 0u) {
        if (g_exebuf_ht[i].pid == pid && g_exebuf_ht[i].fp == fp) {
            g_exebuf_ht[i].kind    = kind;
            g_exebuf_ht[i].raw_ptr = raw_ptr;
            spin_unlock(&g_exebuf_lock);
            return 1;
        }
        i = (i + 1u) & EXEBUF_HT_MASK;
    }
    if (g_exebuf_count >= EXEBUF_HT_SIZE - 64u) {
        spin_unlock(&g_exebuf_lock);
        return 0;
    }
    g_exebuf_ht[i].pid     = pid;
    g_exebuf_ht[i].fp      = fp;
    g_exebuf_ht[i].kind    = kind;
    g_exebuf_ht[i].raw_ptr = raw_ptr;
    g_exebuf_count++;
    spin_unlock(&g_exebuf_lock);
    return 1;
}

static int exebuf_alloc_insert(DWORD pid, uint32_t fp, uint32_t kind) {
    return exebuf_alloc_insert_raw(pid, fp, kind, fp);
}

static int exebuf_alloc_remove_raw(DWORD pid, uint32_t fp, uint32_t kind, uint32_t *out_raw) {
    uint32_t i;
    if (out_raw) *out_raw = fp;
    if (pid == 0u || fp == 0u) return 0;
    spin_lock(&g_exebuf_lock);
    i = exebuf_hash(pid, fp);
    while (g_exebuf_ht[i].fp != 0u) {
        if (g_exebuf_ht[i].pid == pid && g_exebuf_ht[i].fp == fp) {
            if (kind != 0u && g_exebuf_ht[i].kind != kind) {
                spin_unlock(&g_exebuf_lock);
                return 0;
            }
            if (out_raw) *out_raw = g_exebuf_ht[i].raw_ptr ? g_exebuf_ht[i].raw_ptr : fp;
            exebuf_ht_delete_slot_locked(i);
            spin_unlock(&g_exebuf_lock);
            return 1;
        }
        i = (i + 1u) & EXEBUF_HT_MASK;
    }
    spin_unlock(&g_exebuf_lock);
    return 0;
}

static int exebuf_alloc_remove(DWORD pid, uint32_t fp, uint32_t kind) {
    return exebuf_alloc_remove_raw(pid, fp, kind, NULL);
}

static void exebuf_alloc_purge_pid(DWORD pid) {
    uint32_t i = 0u;
    if (pid == 0u) return;
    spin_lock(&g_exebuf_lock);
    while (i < EXEBUF_HT_SIZE) {
        if (g_exebuf_ht[i].fp != 0u && g_exebuf_ht[i].pid == pid) {
            exebuf_ht_delete_slot_locked(i);
            continue;
        }
        i++;
    }
    spin_unlock(&g_exebuf_lock);
}

static int surf_lock_record(DWORD pid, uint32_t fp, int readonly, int is_vol,
                            int has_rect, const RECT *rc, uint32_t z0, uint32_t z1) {
    uint32_t i;
    int free_idx = -1;
    if (pid == 0u || fp == 0u) return 0;

    spin_lock(&g_lock_state_lock);
    for (i = 0u; i < MAX_SURF_LOCKS; i++) {
        if (g_surf_locks[i].used) {
            if (g_surf_locks[i].pid == pid && g_surf_locks[i].fp == fp) {
                surf_lock_rec_t *e = &g_surf_locks[i];
                e->refcnt++;
                if (!readonly) {
                    if (e->readonly) {
                        e->readonly = 0u;
                        e->is_vol   = (uint8_t)(is_vol ? 1u : 0u);
                        e->has_rect = (uint8_t)((has_rect && rc) ? 1u : 0u);
                        if (has_rect && rc) {
                            e->rc = *rc;
                            e->z0 = z0;
                            e->z1 = z1;
                        } else {
                            e->rc.left = e->rc.top = e->rc.right = e->rc.bottom = 0;
                            e->z0 = 0u;
                            e->z1 = 0u;
                        }
                    } else if (!has_rect || !rc || !e->has_rect) {
                        e->has_rect = 0u;
                        e->z0 = 0u;
                        e->z1 = 0u;
                    } else {
                        if (rc->left   < e->rc.left)   e->rc.left   = rc->left;
                        if (rc->top    < e->rc.top)    e->rc.top    = rc->top;
                        if (rc->right  > e->rc.right)  e->rc.right  = rc->right;
                        if (rc->bottom > e->rc.bottom) e->rc.bottom = rc->bottom;
                        if (is_vol) {
                            if (z0 < e->z0) e->z0 = z0;
                            if (z1 > e->z1) e->z1 = z1;
                        }
                    }
                }
                spin_unlock(&g_lock_state_lock);
                return 1;
            }
        } else if (free_idx < 0) {
            free_idx = (int)i;
        }
    }
    if (free_idx >= 0) {
        surf_lock_rec_t *e = &g_surf_locks[free_idx];
        e->pid      = pid;
        e->fp       = fp;
        e->refcnt   = 1u;
        e->readonly = (uint8_t)(readonly ? 1u : 0u);
        e->is_vol   = (uint8_t)(is_vol ? 1u : 0u);
        e->has_rect = (uint8_t)((has_rect && rc) ? 1u : 0u);
        e->used     = 1u;
        if (has_rect && rc) {
            e->rc = *rc;
            e->z0 = z0;
            e->z1 = z1;
        } else {
            e->rc.left = e->rc.top = e->rc.right = e->rc.bottom = 0;
            e->z0 = 0u;
            e->z1 = 0u;
        }
        spin_unlock(&g_lock_state_lock);
        return 1;
    }
    spin_unlock(&g_lock_state_lock);
    return 0;
}

static int surf_lock_consume(DWORD pid, uint32_t fp, int *out_readonly,
                             int *out_has_rect, RECT *out_rc,
                             uint32_t *out_z0, uint32_t *out_z1) {
    uint32_t i;
    if (pid == 0u || fp == 0u) return 0;

    spin_lock(&g_lock_state_lock);
    for (i = 0u; i < MAX_SURF_LOCKS; i++) {
        if (g_surf_locks[i].used && g_surf_locks[i].pid == pid && g_surf_locks[i].fp == fp) {
            surf_lock_rec_t *e = &g_surf_locks[i];
            *out_readonly = (int)e->readonly;
            *out_has_rect = (int)e->has_rect;
            *out_rc       = e->rc;
            *out_z0       = e->z0;
            *out_z1       = e->z1;
            if (e->refcnt > 1u) {
                e->refcnt--;
            } else {
                e->used   = 0u;
                e->pid    = 0u;
                e->fp     = 0u;
                e->refcnt = 0u;
            }
            spin_unlock(&g_lock_state_lock);
            return 1;
        }
    }
    spin_unlock(&g_lock_state_lock);
    return 0;
}

static void surf_lock_evict_fp(DWORD pid, uint32_t fp) {
    uint32_t i;
    if (pid == 0u || fp == 0u) return;
    spin_lock(&g_lock_state_lock);
    for (i = 0u; i < MAX_SURF_LOCKS; i++) {
        if (g_surf_locks[i].used && g_surf_locks[i].pid == pid && g_surf_locks[i].fp == fp) {
            g_surf_locks[i].used   = 0u;
            g_surf_locks[i].pid    = 0u;
            g_surf_locks[i].fp     = 0u;
            g_surf_locks[i].refcnt = 0u;
        }
    }
    spin_unlock(&g_lock_state_lock);
}

static void surf_lock_purge_pid(DWORD pid) {
    uint32_t i;
    if (pid == 0u) return;
    spin_lock(&g_lock_state_lock);
    for (i = 0u; i < MAX_SURF_LOCKS; i++) {
        if (g_surf_locks[i].used && g_surf_locks[i].pid == pid) {
            g_surf_locks[i].used   = 0u;
            g_surf_locks[i].pid    = 0u;
            g_surf_locks[i].fp     = 0u;
            g_surf_locks[i].refcnt = 0u;
        }
    }
    spin_unlock(&g_lock_state_lock);
}

static void surf_lock_clear_all(void) {
    uint32_t i;
    spin_lock(&g_lock_state_lock);
    for (i = 0u; i < MAX_SURF_LOCKS; i++) {
        g_surf_locks[i].used   = 0u;
        g_surf_locks[i].pid    = 0u;
        g_surf_locks[i].fp     = 0u;
        g_surf_locks[i].refcnt = 0u;
    }
    spin_unlock(&g_lock_state_lock);
}

static void purge_pid_state_for_reuse(DWORD pid) {
    if (pid == 0u) return;
    exebuf_alloc_purge_pid(pid);
    surf_lock_purge_pid(pid);
    spin_lock(&g_pal_lock);
    if (g_primary_pal_pid == pid) {
        g_primary_pal     = NULL;
        g_primary_pal_pid = 0;
    }
    spin_unlock(&g_pal_lock);
    viogpu_d3d_on_pid_reuse(pid);
}

static LARGE_INTEGER g_qpc_freq;
static LARGE_INTEGER g_qpc_base;
static BOOL g_has_qpc = FALSE;
static uint64_t g_last_vb_frame = 0;

static __attribute__((noinline)) HANDLE vxd_reclaim_dead_slot(DWORD my_pid, HANDLE my_h) {
    DWORD    snap_pid[MAX_VXD_PIDS];
    HANDLE   snap_h[MAX_VXD_PIDS];
    uint32_t snap_gen[MAX_VXD_PIDS];
    int i, j;

    spin_lock(&g_vxd_lock);
    for (i = 0; i < MAX_VXD_PIDS; i++) {
        if (g_vxd_tbl[i].pid == my_pid &&
            g_vxd_tbl[i].hVxd != INVALID_HANDLE_VALUE &&
            g_vxd_tbl[i].hVxd != NULL) {
            HANDLE existing = g_vxd_tbl[i].hVxd;
            spin_unlock(&g_vxd_lock);
            CloseHandle(my_h);
            return existing;
        }
        snap_pid[i] = g_vxd_tbl[i].pid;
        snap_h[i]   = g_vxd_tbl[i].hVxd;
        snap_gen[i] = g_vxd_tbl[i].gen;
    }
    spin_unlock(&g_vxd_lock);

    for (i = 0; i < MAX_VXD_PIDS; i++) {
        DWORD    cand     = snap_pid[i];
        HANDLE   cand_h   = snap_h[i];
        uint32_t cand_gen = snap_gen[i];
        HANDLE hp;
        int dead = 0;
        if (cand == 0u || cand == my_pid) continue;
        hp = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, cand);
        if (hp == NULL) {
            dead = 1;
        } else {
            DWORD ec = 0;
            if (!GetExitCodeProcess(hp, &ec) || ec != STILL_ACTIVE) {
                dead = 1;
            }
            CloseHandle(hp);
        }
        if (dead) {
            spin_lock(&g_reuse_lock);
            spin_lock(&g_vxd_lock);
            for (j = 0; j < MAX_VXD_PIDS; j++) {
                if (g_vxd_tbl[j].pid == my_pid &&
                    g_vxd_tbl[j].hVxd != INVALID_HANDLE_VALUE &&
                    g_vxd_tbl[j].hVxd != NULL) {
                    HANDLE existing = g_vxd_tbl[j].hVxd;
                    spin_unlock(&g_vxd_lock);
                    spin_unlock(&g_reuse_lock);
                    CloseHandle(my_h);
                    return existing;
                }
            }
            if ((g_vxd_tbl[i].pid == cand && g_vxd_tbl[i].hVxd == cand_h &&
                 g_vxd_tbl[i].gen == cand_gen) ||
                g_vxd_tbl[i].pid == 0u) {
                DWORD dead_pid = g_vxd_tbl[i].pid;
                g_vxd_tbl[i].pid  = my_pid;
                g_vxd_tbl[i].hVxd = my_h;
                g_vxd_tbl[i].gen  = vxd_alloc_gen_locked();
                spin_unlock(&g_vxd_lock);
                if (dead_pid != 0u && dead_pid != my_pid) {
                    purge_pid_state_for_reuse(dead_pid);
                }
                spin_unlock(&g_reuse_lock);
                return my_h;
            }
            spin_unlock(&g_vxd_lock);
            spin_unlock(&g_reuse_lock);
        }
    }

    /* All 64 slots belong to live PIDs: never evict a live PID */
    CloseHandle(my_h);
    return INVALID_HANDLE_VALUE;
}

/* Verify that a cached Win32 handle is still a live \\.\VIOGPU9 VxD handle in the
 * CURRENT process. Critical on Win98 SE because viogpudd.dll lives in the shared arena
 * (loaded by DDHELP.EXE), so client processes never fire DllMain(DLL_PROCESS_DETACH)
 * and Win98 rapidly recycles freed PROCESS_DATABASE addresses (identical PIDs)! */
static int vxd_handle_is_valid(HANDLE h) {
    viogpu_info_t info;
    DWORD br = 0;
    if (h == NULL || h == INVALID_HANDLE_VALUE) return 0;
    info.abi_version = 0u;
    info.flags       = 0u;
    if (!DeviceIoControl(h, IOCTL_VIOGPU_GET_INFO, NULL, 0,
                         &info, sizeof(info), &br, NULL)) {
        return 0;
    }
    return (info.abi_version == VIOGPU9_ABI_VERSION) ? 1 : 0;
}

static HANDLE lookup_cached_vxd_handle(DWORD pid, uint32_t *out_gen) {
    HANDLE h = INVALID_HANDLE_VALUE;
    uint32_t gen = 0u;
    int i;
    if (out_gen) *out_gen = 0u;
    if (pid == 0u) return INVALID_HANDLE_VALUE;
    spin_lock(&g_vxd_lock);
    for (i = 0; i < MAX_VXD_PIDS; i++) {
        if (g_vxd_tbl[i].pid == pid &&
            g_vxd_tbl[i].hVxd != INVALID_HANDLE_VALUE &&
            g_vxd_tbl[i].hVxd != NULL) {
            h   = g_vxd_tbl[i].hVxd;
            gen = g_vxd_tbl[i].gen;
            break;
        }
    }
    spin_unlock(&g_vxd_lock);
    if (out_gen) *out_gen = gen;
    return h;
}

static HANDLE get_vxd_handle(void) {
    DWORD pid = GetCurrentProcessId();
    HANDLE h = INVALID_HANDLE_VALUE;
    uint32_t old_gen = 0u;
    int i, free_idx = -1;

    if (pid == 0u) return INVALID_HANDLE_VALUE;

    h = lookup_cached_vxd_handle(pid, &old_gen);
    if (h != INVALID_HANDLE_VALUE) {
        if (vxd_handle_is_valid(h)) {
            return h;
        }
        /* Stale entry from a dead prior process whose PID Win98 just recycled!
         * Serialize eviction+purge under g_reuse_lock and verify generation tag
         * so concurrent threads seeing the same Win98 handle value after reuse
         * (ABA race) never evict or wipe freshly created state. */
        {
            int evicted = 0;
            spin_lock(&g_reuse_lock);
            spin_lock(&g_vxd_lock);
            for (i = 0; i < MAX_VXD_PIDS; i++) {
                if (g_vxd_tbl[i].pid == pid &&
                    g_vxd_tbl[i].hVxd == h &&
                    g_vxd_tbl[i].gen == old_gen) {
                    g_vxd_tbl[i].pid  = 0u;
                    g_vxd_tbl[i].hVxd = NULL;
                    g_vxd_tbl[i].gen  = 0u;
                    evicted = 1;
                }
            }
            spin_unlock(&g_vxd_lock);
            if (evicted) {
                purge_pid_state_for_reuse(pid);
            }
            spin_unlock(&g_reuse_lock);
        }
        h = INVALID_HANDLE_VALUE;
    }

    /* Open VxD handle outside g_vxd_lock */
    h = CreateFileA("\\\\.\\VIOGPU9", GENERIC_READ | GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        h = CreateFileA("\\\\.\\VIOGPU9.VXD", GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                        OPEN_EXISTING, 0, NULL);
    }
    if (h == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;

    spin_lock(&g_reuse_lock);
    spin_lock(&g_vxd_lock);
    for (i = 0; i < MAX_VXD_PIDS; i++) {
        if (g_vxd_tbl[i].pid == pid &&
            g_vxd_tbl[i].hVxd != INVALID_HANDLE_VALUE &&
            g_vxd_tbl[i].hVxd != NULL) {
            HANDLE existing = g_vxd_tbl[i].hVxd;
            spin_unlock(&g_vxd_lock);
            spin_unlock(&g_reuse_lock);
            CloseHandle(h);
            return existing;
        }
        if (free_idx < 0 && g_vxd_tbl[i].pid == 0u) {
            free_idx = i;
        }
    }
    if (free_idx >= 0) {
        g_vxd_tbl[free_idx].pid  = pid;
        g_vxd_tbl[free_idx].hVxd = h;
        g_vxd_tbl[free_idx].gen  = vxd_alloc_gen_locked();
        spin_unlock(&g_vxd_lock);
        spin_unlock(&g_reuse_lock);
        return h;
    }
    spin_unlock(&g_vxd_lock);
    spin_unlock(&g_reuse_lock);

    return vxd_reclaim_dead_slot(pid, h);
}

/* [Track 5 P2-1] Fast per-frame/per-flush VxD handle lookup: skips redundant
 * IOCTL_VIOGPU_GET_INFO probe on hot paths; falls back to full verified
 * get_vxd_handle() on cache miss or IOCTL failure. */
static HANDLE get_vxd_handle_fast(void) {
    DWORD pid = GetCurrentProcessId();
    HANDLE h = lookup_cached_vxd_handle(pid, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        return h;
    }
    return get_vxd_handle();
}

/* [Track 1 P0-1] Verified PID freshness barrier called at session / surface /
 * VB / context creation boundaries BEFORE allocating PID-owned shared state. */
void viogpu_dd_ensure_pid_fresh(void) {
    (void)get_vxd_handle();
}

void viogpu_dd_release_pid_vxd(DWORD target_pid, int close_if_self) {
    HANDLE to_close[4];
    int n_close = 0;
    int i;

    if (target_pid == 0u) return;

    spin_lock(&g_vxd_lock);
    for (i = 0; i < MAX_VXD_PIDS; i++) {
        if (g_vxd_tbl[i].pid == target_pid) {
            HANDLE h = g_vxd_tbl[i].hVxd;
            g_vxd_tbl[i].pid  = 0u;
            g_vxd_tbl[i].hVxd = NULL;
            g_vxd_tbl[i].gen  = 0u;
            if (close_if_self && h != NULL && h != INVALID_HANDLE_VALUE && n_close < 4) {
                to_close[n_close++] = h;
            }
        }
    }
    spin_unlock(&g_vxd_lock);

    surf_lock_purge_pid(target_pid);
    spin_lock(&g_pal_lock);
    if (g_primary_pal_pid == target_pid) {
        g_primary_pal     = NULL;
        g_primary_pal_pid = 0;
    }
    spin_unlock(&g_pal_lock);

    if (close_if_self && target_pid == GetCurrentProcessId()) {
        for (i = 0; i < n_close; i++) {
            if (vxd_handle_is_valid(to_close[i])) {
                CloseHandle(to_close[i]);
            }
        }
    }
}

void viogpu_dd_purge_exebuf_pid(DWORD pid) {
    exebuf_alloc_purge_pid(pid);
}

static void close_pid_vxd_handle(void) {
    viogpu_dd_release_pid_vxd(GetCurrentProcessId(), 1);
}

static __attribute__((noinline)) void vxd_push_palette_entries(const PALETTEENTRY *entries,
                                                               uint32_t start,
                                                               uint32_t count) {
    HANDLE hv;
    viogpu_pal_req_t req;
    DWORD br = 0;
    uint32_t i;

    if (!entries || count == 0u || start >= 256u) return;
    if (count > 256u - start) count = 256u - start;
    hv = get_vxd_handle_fast();
    if (hv == INVALID_HANDLE_VALUE) return;

    req.start = start;
    req.count = count;
    req.flags = 1u; /* Win32 PALETTEENTRY */
    for (i = 0; i < count; i++) {
        PALETTEENTRY e = entries[i];
        req.entries[i] = (uint32_t)e.peRed |
                         ((uint32_t)e.peGreen << 8) |
                         ((uint32_t)e.peBlue << 16);
    }
    if (!DeviceIoControl(hv, IOCTL_VIOGPU_SET_PALETTE, &req, sizeof(req), NULL, 0, &br, NULL)) {
        hv = get_vxd_handle();
        if (hv != INVALID_HANDLE_VALUE) {
            DeviceIoControl(hv, IOCTL_VIOGPU_SET_PALETTE, &req, sizeof(req), NULL, 0, &br, NULL);
        }
    }
}

static void vxd_flush_2d(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    HANDLE hv;
    viogpu_rect_req_t req;
    DWORD br = 0;

    if (!g_shm || w == 0 || h == 0) return;
    if (x >= g_shm->width || y >= g_shm->height) return;
    if (x + w > g_shm->width)  w = g_shm->width - x;
    if (y + h > g_shm->height) h = g_shm->height - y;

    hv = get_vxd_handle_fast();
    if (hv == INVALID_HANDLE_VALUE) return;

    req.x      = x;
    req.y      = y;
    req.width  = w;
    req.height = h;
    if (!DeviceIoControl(hv, IOCTL_VIOGPU_FLUSH_2D, &req, sizeof(req), NULL, 0, &br, NULL)) {
        hv = get_vxd_handle();
        if (hv != INVALID_HANDLE_VALUE) {
            DeviceIoControl(hv, IOCTL_VIOGPU_FLUSH_2D, &req, sizeof(req), NULL, 0, &br, NULL);
        }
    }
}

/* [Track 1 P0-11] Unified pixel-format presence guard across DX7 & DX8 surfaces
 * (d3d8.dll can populate DDPF_D3DFORMAT or DDPF_FOURCC without DDRAWISURF_HASPIXELFORMAT) */
static inline int lcl_has_pf(LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    return (lcl && ((lcl->dwFlags & DDRAWISURF_HASPIXELFORMAT) ||
                    (lcl->lpGbl &&
                     (lcl->lpGbl->ddpfSurface.dwFlags & (DDPF_D3DFORMAT | DDPF_FOURCC))))) ? 1 : 0;
}

static uint32_t d3dfmt_bpp(DWORD fmt) {
    switch (fmt) {
    case MY_D3DFMT_R3G3B2:
    case MY_D3DFMT_A8:
    case MY_D3DFMT_P8:
    case MY_D3DFMT_L8:
    case MY_D3DFMT_A4L4:
        return 8u;
    case MY_D3DFMT_R5G6B5:
    case MY_D3DFMT_X1R5G5B5:
    case MY_D3DFMT_A1R5G5B5:
    case MY_D3DFMT_A4R4G4B4:
    case MY_D3DFMT_A8R3G3B2:
    case MY_D3DFMT_X4R4G4B4:
    case MY_D3DFMT_A8P8:
    case MY_D3DFMT_A8L8:
    case MY_D3DFMT_V8U8:
    case MY_D3DFMT_L6V5U5:
    case MY_D3DFMT_L16:
    case MY_D3DFMT_R16F:
    case MY_D3DFMT_CxV8U8:
    case MY_D3DFMT_D16_LOCKABLE:
    case MY_D3DFMT_D15S1:
    case MY_D3DFMT_D16:
    case FOURCC_YUY2:
    case FOURCC_UYVY:
        return 16u;
    case MY_D3DFMT_R8G8B8:
        return 24u;
    case MY_D3DFMT_A8R8G8B8:
    case MY_D3DFMT_X8R8G8B8:
    case MY_D3DFMT_A8B8G8R8:
    case MY_D3DFMT_X8B8G8R8:
    case MY_D3DFMT_A2B10G10R10:
    case MY_D3DFMT_A2R10G10B10:
    case MY_D3DFMT_G16R16:
    case MY_D3DFMT_G16R16F:
    case MY_D3DFMT_R32F:
    case MY_D3DFMT_X8L8V8U8:
    case MY_D3DFMT_Q8W8V8U8:
    case MY_D3DFMT_V16U16:
    case MY_D3DFMT_W11V11U10:
    case MY_D3DFMT_A2W10V10U10:
    case MY_D3DFMT_D24X8:
    case MY_D3DFMT_D24S8:
    case MY_D3DFMT_D24X4S4:
    case MY_D3DFMT_D32:
    case MY_D3DFMT_D32F_LOCKABLE:
    case MY_D3DFMT_D24FS8:
    case MY_D3DFMT_INTZ:
        return 32u;
    case MY_D3DFMT_A16B16G16R16:
    case MY_D3DFMT_Q16W16V16U16:
    case MY_D3DFMT_A16B16G16R16F:
    case MY_D3DFMT_G32R32F:
        return 64u;
    case MY_D3DFMT_A32B32G32R32F:
        return 128u;
    default:
        return 0u;
    }
}

static uint32_t surf_bpp(LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    if (!lcl || !lcl->lpGbl) return 32u;
    if (lcl_has_pf(lcl)) {
        const DDPIXELFORMAT *pf = &lcl->lpGbl->ddpfSurface;
        /* [DX8 1.2] DDPF_D3DFORMAT (or DX8 DDPF_FOURCC with numeric D3DFMT_*) carries MY_D3DFMT_* in dwFourCC */
        if (pf->dwFlags & DDPF_D3DFORMAT) {
            return d3dfmt_bpp(pf->dwFourCC);
        }
        /* [P0-7 + DX8/DX9] DDPF_FOURCC: numeric DX8/DX9 D3DFMT_* + INTZ has linear bpp;
         * ASCII FourCCs (DXT1..5, ATI1/2, YUV, NULL) return 0 */
        if (pf->dwFlags & DDPF_FOURCC) {
            if (pf->dwFourCC == MY_D3DFMT_INTZ) return 32u;
            return (pf->dwFourCC > 0u && pf->dwFourCC < 256u) ? d3dfmt_bpp(pf->dwFourCC) : 0u;
        }
        /* [2.5] EMBM bump-map formats (V8U8, L6V5U5, X8L8V8U8) use dwBumpBitCount */
        if (pf->dwFlags & DDPF_BUMPDUDV) {
            return (pf->dwBumpBitCount > 0) ? (uint32_t)pf->dwBumpBitCount : 0u;
        }
        if (pf->dwFlags & DDPF_PALETTEINDEXED8) {
            if (pf->dwFlags & DDPF_ALPHAPIXELS) {
                return (pf->dwRGBBitCount > 0) ? (uint32_t)pf->dwRGBBitCount : 16u;
            }
            return 8u;
        }
        if (pf->dwRGBBitCount > 0) {
            return (uint32_t)pf->dwRGBBitCount;
        }
    }
    /* DirectDraw 1/2 Z-buffers created with DDSD_ZBUFFERBITDEPTH may omit DDRAWISURF_HASPIXELFORMAT */
    if (lcl->ddsCaps.dwCaps & DDSCAPS_ZBUFFER) {
        const DDPIXELFORMAT *pf = &lcl->lpGbl->ddpfSurface;
        if (pf->dwZBufferBitDepth == 16u || pf->dwZBufferBitDepth == 24u || pf->dwZBufferBitDepth == 32u) {
            return (uint32_t)pf->dwZBufferBitDepth;
        }
        if (lcl->lpGbl->wWidth > 0u && lcl->lpGbl->lPitch > 0) {
            uint32_t bpp_est = ((uint32_t)lcl->lpGbl->lPitch / (uint32_t)lcl->lpGbl->wWidth) * 8u;
            if (bpp_est == 16u || bpp_est == 24u || bpp_est == 32u) return bpp_est;
        }
    }
    return g_shm ? g_shm->bpp : 32u;
}

static inline int is_volume_surf(LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    return (lcl && lcl->lpSurfMore &&
            (lcl->lpSurfMore->ddsCapsEx.dwCaps2 & MY_DDSCAPS2_VOLUME)) ? 1 : 0;
}

static inline DWORD surf_dxt_fourcc(LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    if (lcl && lcl->lpGbl && lcl_has_pf(lcl)) {
        const DDPIXELFORMAT *pf = &lcl->lpGbl->ddpfSurface;
        if (pf->dwFlags & (DDPF_D3DFORMAT | DDPF_FOURCC)) {
            DWORD fcc = pf->dwFourCC;
            if (is_bc_fourcc(fcc)) {
                return fcc;
            }
        }
    }
    return 0u;
}

typedef struct {
    DWORD flags;
    DWORD bpp;
    DWORD rm, gm, bm, am;
} surf_pf_t;

static void decode_d3dfmt_to_surf_pf(DWORD fmt, surf_pf_t *out) {
    out->flags = DDPF_D3DFORMAT;
    out->bpp   = d3dfmt_bpp(fmt);
    out->rm = out->gm = out->bm = out->am = 0u;
    switch (fmt) {
    case MY_D3DFMT_X8R8G8B8:
        out->flags = DDPF_RGB; out->bpp = 32u;
        out->rm = 0x00FF0000u; out->gm = 0x0000FF00u; out->bm = 0x000000FFu;
        break;
    case MY_D3DFMT_A8R8G8B8:
        out->flags = DDPF_RGB | DDPF_ALPHAPIXELS; out->bpp = 32u;
        out->rm = 0x00FF0000u; out->gm = 0x0000FF00u; out->bm = 0x000000FFu; out->am = 0xFF000000u;
        break;
    case MY_D3DFMT_R8G8B8:
        out->flags = DDPF_RGB; out->bpp = 24u;
        out->rm = 0x00FF0000u; out->gm = 0x0000FF00u; out->bm = 0x000000FFu;
        break;
    case MY_D3DFMT_R5G6B5:
        out->flags = DDPF_RGB; out->bpp = 16u;
        out->rm = 0x0000F800u; out->gm = 0x000007E0u; out->bm = 0x0000001Fu;
        break;
    case MY_D3DFMT_X1R5G5B5:
        out->flags = DDPF_RGB; out->bpp = 16u;
        out->rm = 0x00007C00u; out->gm = 0x000003E0u; out->bm = 0x0000001Fu;
        break;
    case MY_D3DFMT_A1R5G5B5:
        out->flags = DDPF_RGB | DDPF_ALPHAPIXELS; out->bpp = 16u;
        out->rm = 0x00007C00u; out->gm = 0x000003E0u; out->bm = 0x0000001Fu; out->am = 0x00008000u;
        break;
    case MY_D3DFMT_X4R4G4B4:
        out->flags = DDPF_RGB; out->bpp = 16u;
        out->rm = 0x00000F00u; out->gm = 0x000000F0u; out->bm = 0x0000000Fu;
        break;
    case MY_D3DFMT_A4R4G4B4:
        out->flags = DDPF_RGB | DDPF_ALPHAPIXELS; out->bpp = 16u;
        out->rm = 0x00000F00u; out->gm = 0x000000F0u; out->bm = 0x0000000Fu; out->am = 0x0000F000u;
        break;
    case MY_D3DFMT_R3G3B2:
        out->flags = DDPF_RGB; out->bpp = 8u;
        out->rm = 0x000000E0u; out->gm = 0x0000001Cu; out->bm = 0x00000003u;
        break;
    case MY_D3DFMT_A8R3G3B2:
        out->flags = DDPF_RGB | DDPF_ALPHAPIXELS; out->bpp = 16u;
        out->rm = 0x000000E0u; out->gm = 0x0000001Cu; out->bm = 0x00000003u; out->am = 0x0000FF00u;
        break;
    case MY_D3DFMT_A2B10G10R10:
        out->flags = DDPF_RGB | DDPF_ALPHAPIXELS; out->bpp = 32u;
        out->rm = 0x000003FFu; out->gm = 0x000FFC00u; out->bm = 0x3FF00000u; out->am = 0xC0000000u;
        break;
    case MY_D3DFMT_A2R10G10B10:
        out->flags = DDPF_RGB | DDPF_ALPHAPIXELS; out->bpp = 32u;
        out->rm = 0x3FF00000u; out->gm = 0x000FFC00u; out->bm = 0x000003FFu; out->am = 0xC0000000u;
        break;
    case MY_D3DFMT_A8B8G8R8:
        out->flags = DDPF_RGB | DDPF_ALPHAPIXELS; out->bpp = 32u;
        out->rm = 0x000000FFu; out->gm = 0x0000FF00u; out->bm = 0x00FF0000u; out->am = 0xFF000000u;
        break;
    case MY_D3DFMT_X8B8G8R8:
        out->flags = DDPF_RGB; out->bpp = 32u;
        out->rm = 0x000000FFu; out->gm = 0x0000FF00u; out->bm = 0x00FF0000u;
        break;
    case MY_D3DFMT_G16R16:
        out->flags = DDPF_RGB; out->bpp = 32u;
        out->rm = 0x0000FFFFu; out->gm = 0xFFFF0000u;
        break;
    case MY_D3DFMT_L16:
        out->flags = DDPF_LUMINANCE; out->bpp = 16u; out->rm = 0x0000FFFFu;
        break;
    case MY_D3DFMT_P8:
        out->flags = DDPF_RGB | DDPF_PALETTEINDEXED8; out->bpp = 8u;
        break;
    case MY_D3DFMT_A8P8:
        out->flags = DDPF_RGB | DDPF_PALETTEINDEXED8 | DDPF_ALPHAPIXELS; out->bpp = 16u;
        out->am = 0x0000FF00u;
        break;
    case MY_D3DFMT_A8:
        out->flags = DDPF_ALPHA; out->bpp = 8u;
        break;
    case MY_D3DFMT_L8:
        out->flags = DDPF_LUMINANCE; out->bpp = 8u; out->rm = 0x000000FFu;
        break;
    case MY_D3DFMT_A4L4:
        out->flags = DDPF_LUMINANCE | DDPF_ALPHAPIXELS; out->bpp = 8u;
        out->rm = 0x0000000Fu; out->am = 0x000000F0u;
        break;
    case MY_D3DFMT_A8L8:
        out->flags = DDPF_LUMINANCE | DDPF_ALPHAPIXELS; out->bpp = 16u;
        out->rm = 0x000000FFu; out->am = 0x0000FF00u;
        break;
    case MY_D3DFMT_V8U8:
        out->flags = DDPF_BUMPDUDV; out->bpp = 16u;
        out->rm = 0x000000FFu; out->gm = 0x0000FF00u;
        break;
    case MY_D3DFMT_L6V5U5:
        out->flags = DDPF_BUMPDUDV | DDPF_BUMPLUMINANCE; out->bpp = 16u;
        out->rm = 0x0000001Fu; out->gm = 0x000003E0u; out->bm = 0x0000FC00u;
        break;
    case MY_D3DFMT_X8L8V8U8:
        out->flags = DDPF_BUMPDUDV | DDPF_BUMPLUMINANCE; out->bpp = 32u;
        out->rm = 0x000000FFu; out->gm = 0x0000FF00u; out->bm = 0x00FF0000u;
        break;
    case MY_D3DFMT_Q8W8V8U8:
        out->flags = DDPF_BUMPDUDV; out->bpp = 32u;
        out->rm = 0x000000FFu; out->gm = 0x0000FF00u; out->bm = 0x00FF0000u; out->am = 0xFF000000u;
        break;
    case MY_D3DFMT_V16U16:
        out->flags = DDPF_BUMPDUDV; out->bpp = 32u;
        out->rm = 0x0000FFFFu; out->gm = 0xFFFF0000u;
        break;
    case MY_D3DFMT_W11V11U10:
        out->flags = DDPF_BUMPDUDV; out->bpp = 32u;
        out->rm = 0x000003FFu; out->gm = 0x001FFC00u; out->bm = 0xFFE00000u;
        break;
    case MY_D3DFMT_A2W10V10U10:
        out->flags = DDPF_BUMPDUDV | DDPF_ALPHAPIXELS; out->bpp = 32u;
        out->rm = 0x000003FFu; out->gm = 0x000FFC00u; out->bm = 0x3FF00000u; out->am = 0xC0000000u;
        break;
    default:
        out->rm = fmt;
        break;
    }
}

static void get_surf_pf(LPDDRAWI_DDRAWSURFACE_LCL lcl, surf_pf_t *out) {
    if (lcl && lcl->lpGbl && lcl_has_pf(lcl)) {
        const DDPIXELFORMAT *pf = &lcl->lpGbl->ddpfSurface;
        out->flags = pf->dwFlags;
        if ((pf->dwFlags & DDPF_D3DFORMAT) ||
            ((pf->dwFlags & DDPF_FOURCC) && pf->dwFourCC > 0u && pf->dwFourCC < 256u)) {
            decode_d3dfmt_to_surf_pf(pf->dwFourCC, out);
        } else if (pf->dwFlags & DDPF_FOURCC) {
            out->bpp = 0u;
            out->rm  = 0u;
            out->gm  = 0u;
            out->bm  = 0u;
            out->am  = 0u;
        } else if (pf->dwFlags & DDPF_BUMPDUDV) {
            /* [2.5 + DX8] Compare exact bump/normal flags, bit-count, and all 4 channel masks */
            out->bpp = pf->dwBumpBitCount;
            out->rm  = pf->dwBumpDuBitMask;
            out->gm  = pf->dwBumpDvBitMask;
            out->bm  = pf->dwBumpLuminanceBitMask;
            out->am  = pf->dwRGBAlphaBitMask;
        } else {
            out->bpp = pf->dwRGBBitCount;
            out->rm  = pf->dwRBitMask;
            out->gm  = pf->dwGBitMask;
            out->bm  = pf->dwBBitMask;
            out->am  = (pf->dwFlags & DDPF_ALPHAPIXELS) ? pf->dwRGBAlphaBitMask : 0u;
        }
    } else {
        uint32_t dbpp = g_shm ? g_shm->bpp : 32u;
        out->bpp = dbpp;
        out->am  = 0u;
        if (dbpp == 32u) {
            out->flags = DDPF_RGB;
            out->rm = 0x00FF0000u; out->gm = 0x0000FF00u; out->bm = 0x000000FFu;
        } else if (dbpp == 16u) {
            out->flags = DDPF_RGB;
            out->rm = 0x0000F800u; out->gm = 0x000007E0u; out->bm = 0x0000001Fu;
        } else {
            out->flags = DDPF_RGB | DDPF_PALETTEINDEXED8;
            out->rm = 0u; out->gm = 0u; out->bm = 0u;
        }
    }
    /* Normalize non-RGB masks and PAL8 optional DDPF_RGB flag */
    if (!(out->flags & (DDPF_BUMPDUDV | DDPF_D3DFORMAT))) {
        if (out->flags & DDPF_PALETTEINDEXED8) {
            out->flags |= DDPF_RGB;
            out->rm = out->gm = out->bm = 0u;
            if (!(out->flags & DDPF_ALPHAPIXELS)) {
                out->am = 0u;
            }
        } else if ((out->flags & DDPF_LUMINANCE) && !(out->flags & DDPF_RGB)) {
            out->gm = 0u;
            out->bm = 0u;
        } else if ((out->flags & DDPF_ALPHA) && !(out->flags & (DDPF_RGB | DDPF_LUMINANCE))) {
            out->rm = out->gm = out->bm = out->am = 0u;
        }
    }
}

/* [P1-24 / DX8 P0-2] Exact pixel-format equivalence + A8R8G8B8 <-> X8R8G8B8 Present() Blt compatibility */
static BOOL surf_pf_blt_compat(LPDDRAWI_DDRAWSURFACE_LCL src, LPDDRAWI_DDRAWSURFACE_LCL dst) {
    surf_pf_t pa, pb;
    if (src == dst) return (surf_bpp(src) != 0u) ? TRUE : FALSE;
    get_surf_pf(src, &pa);
    get_surf_pf(dst, &pb);
    if (pa.bpp == 0u || pa.bpp != pb.bpp) return FALSE;
    if (pa.flags == pb.flags &&
        pa.rm == pb.rm && pa.gm == pb.gm && pa.bm == pb.bm && pa.am == pb.am) {
        return TRUE;
    }
    /* Allow 32-bpp A8R8G8B8 -> X8R8G8B8 (and reverse) for DX8 windowed Present() on X8R8G8B8 desktop */
    if (pa.bpp == 32u &&
        (pa.flags & ~DDPF_ALPHAPIXELS) == DDPF_RGB &&
        (pb.flags & ~DDPF_ALPHAPIXELS) == DDPF_RGB &&
        pa.rm == 0x00FF0000u && pa.gm == 0x0000FF00u && pa.bm == 0x000000FFu &&
        pb.rm == 0x00FF0000u && pb.gm == 0x0000FF00u && pb.bm == 0x000000FFu) {
        return TRUE;
    }
    return FALSE;
}

static inline DWORD surf_yuv_fourcc(LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    if (lcl && lcl->lpGbl && lcl_has_pf(lcl)) {
        const DDPIXELFORMAT *pf = &lcl->lpGbl->ddpfSurface;
        if ((pf->dwFlags & (DDPF_FOURCC | DDPF_D3DFORMAT)) && is_yuv_fourcc(pf->dwFourCC)) {
            return pf->dwFourCC;
        }
    }
    return 0u;
}

static BOOL is_front_surface(LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    uint32_t fp;
    if (!g_shm || !lcl || !lcl->lpGbl) return FALSE;
    fp = (uint32_t)lcl->lpGbl->fpVidMem;
    if (fp == 0) return FALSE;
    if (g_shm->front_fp != 0 && fp == g_shm->front_fp) return TRUE;
    if (g_shm->front_fp == 0 && fp == g_shm->fb_linear) return TRUE;
    return FALSE;
}

static inline void copy_dwords(void *dst, const void *src, uint32_t count) {
    uint32_t *d = (uint32_t *)dst;
    const uint32_t *s = (const uint32_t *)src;
    __asm__ __volatile__ (
        "cld\n\t"
        "rep movsl"
        : "+D"(d), "+S"(s), "+c"(count)
        :
        : "memory"
    );
}

static inline void copy_dwords_rev(void *dst, const void *src, uint32_t count) {
    uint32_t *d = (uint32_t *)dst + count - 1u;
    const uint32_t *s = (const uint32_t *)src + count - 1u;
    __asm__ __volatile__ (
        "std\n\t"
        "rep movsl\n\t"
        "cld"
        : "+D"(d), "+S"(s), "+c"(count)
        :
        : "memory"
    );
}

static inline void fill_dwords(void *dst, uint32_t val, uint32_t count) {
    uint32_t *d = (uint32_t *)dst;
    __asm__ __volatile__ (
        "cld\n\t"
        "rep stosl"
        : "+D"(d), "+c"(count)
        : "a"(val)
        : "memory"
    );
}

static inline void copy_words(void *dst, const void *src, uint32_t count) {
    uint16_t *d = (uint16_t *)dst;
    const uint16_t *s = (const uint16_t *)src;
    __asm__ __volatile__ ("cld\n\trep movsw" : "+D"(d), "+S"(s), "+c"(count) : : "memory");
}

static inline void copy_words_rev(void *dst, const void *src, uint32_t count) {
    uint16_t *d = (uint16_t *)dst + count - 1u;
    const uint16_t *s = (const uint16_t *)src + count - 1u;
    __asm__ __volatile__ ("std\n\trep movsw\n\tcld" : "+D"(d), "+S"(s), "+c"(count) : : "memory");
}

static inline void fill_words(void *dst, uint16_t val, uint32_t count) {
    uint16_t *d = (uint16_t *)dst;
    __asm__ __volatile__ ("cld\n\trep stosw" : "+D"(d), "+c"(count) : "a"(val) : "memory");
}

static inline void copy_bytes(void *dst, const void *src, uint32_t count) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    __asm__ __volatile__ ("cld\n\trep movsb" : "+D"(d), "+S"(s), "+c"(count) : : "memory");
}

static inline void copy_bytes_rev(void *dst, const void *src, uint32_t count) {
    uint8_t *d = (uint8_t *)dst + count - 1u;
    const uint8_t *s = (const uint8_t *)src + count - 1u;
    __asm__ __volatile__ ("std\n\trep movsb\n\tcld" : "+D"(d), "+S"(s), "+c"(count) : : "memory");
}

static inline void fill_bytes(void *dst, uint8_t val, uint32_t count) {
    uint8_t *d = (uint8_t *)dst;
    __asm__ __volatile__ ("cld\n\trep stosb" : "+D"(d), "+c"(count) : "a"(val) : "memory");
}

static inline void copy_bytes_fast(void *dst, const void *src, uint32_t count) {
    uint32_t dwords = count >> 2;
    uint32_t rem    = count & 3u;
    if (dwords > 0u) copy_dwords(dst, src, dwords);
    if (rem > 0u) {
        copy_bytes((uint8_t *)dst + (dwords << 2),
                   (const uint8_t *)src + (dwords << 2), rem);
    }
}

/* [2.9] Exact integer BT.601 studio-swing YUV -> RGB conversion helpers (zero stack LUTs) */
static inline uint32_t yuv_clamp8(int v) {
    if (v < 0)   return 0u;
    if (v > 255) return 255u;
    return (uint32_t)v;
}

static inline uint32_t yuv_to_xrgb32(uint8_t y, uint8_t u, uint8_t v) {
    int c = (int)y - 16;
    int d = (int)u - 128;
    int e = (int)v - 128;
    int c298 = 298 * c;
    uint32_t r = yuv_clamp8((c298 + 409 * e + 128) >> 8);
    uint32_t g = yuv_clamp8((c298 - 100 * d - 208 * e + 128) >> 8);
    uint32_t b = yuv_clamp8((c298 + 516 * d + 128) >> 8);
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

static inline uint16_t yuv_to_rgb565(uint8_t y, uint8_t u, uint8_t v) {
    int c = (int)y - 16;
    int d = (int)u - 128;
    int e = (int)v - 128;
    int c298 = 298 * c;
    uint32_t r = yuv_clamp8((c298 + 409 * e + 128) >> 8);
    uint32_t g = yuv_clamp8((c298 - 100 * d - 208 * e + 128) >> 8);
    uint32_t b = yuv_clamp8((c298 + 516 * d + 128) >> 8);
    return (uint16_t)(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3));
}

static inline void yuv_pair_to_xrgb32(uint32_t *out, uint8_t y0, uint8_t y1, uint8_t u, uint8_t v) {
    int d    = (int)u - 128;
    int e    = (int)v - 128;
    int r_uv = 409 * e + 128;
    int g_uv = -100 * d - 208 * e + 128;
    int b_uv = 516 * d + 128;
    int c0   = 298 * ((int)y0 - 16);
    int c1   = 298 * ((int)y1 - 16);
    out[0] = 0xFF000000u |
             (yuv_clamp8((c0 + r_uv) >> 8) << 16) |
             (yuv_clamp8((c0 + g_uv) >> 8) << 8)  |
              yuv_clamp8((c0 + b_uv) >> 8);
    out[1] = 0xFF000000u |
             (yuv_clamp8((c1 + r_uv) >> 8) << 16) |
             (yuv_clamp8((c1 + g_uv) >> 8) << 8)  |
              yuv_clamp8((c1 + b_uv) >> 8);
}

static inline void yuv_pair_to_rgb565(uint16_t *out, uint8_t y0, uint8_t y1, uint8_t u, uint8_t v) {
    int d    = (int)u - 128;
    int e    = (int)v - 128;
    int r_uv = 409 * e + 128;
    int g_uv = -100 * d - 208 * e + 128;
    int b_uv = 516 * d + 128;
    int c0   = 298 * ((int)y0 - 16);
    int c1   = 298 * ((int)y1 - 16);
    out[0] = (uint16_t)(((yuv_clamp8((c0 + r_uv) >> 8) & 0xF8u) << 8) |
                        ((yuv_clamp8((c0 + g_uv) >> 8) & 0xFCu) << 3) |
                         (yuv_clamp8((c0 + b_uv) >> 8) >> 3));
    out[1] = (uint16_t)(((yuv_clamp8((c1 + r_uv) >> 8) & 0xF8u) << 8) |
                        ((yuv_clamp8((c1 + g_uv) >> 8) & 0xFCu) << 3) |
                         (yuv_clamp8((c1 + b_uv) >> 8) >> 3));
}

/* [P1-19] Exported to viogpud3d.c: sync dirty rect to 2D scanout, promoting to full-screen
 * copy+flush whenever scanout 0 is currently bound to a VirGL 3D front buffer! */
void viogpu_dd_sync_rect_to_scanout(uint32_t src_fp, uint32_t src_pitch,
                                    uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    uint32_t bpp_bytes;
    int was_3d;

    if (!g_shm || g_shm->fb_linear == 0u) return;
    was_3d = (g_shm->scanout_is_3d != 0u) ? 1 : 0;
    if (was_3d) {
        /* 3D -> 2D scanout transition: copy full surface into fb_linear before 2D flush */
        x = 0u;
        y = 0u;
        w = g_shm->width;
        h = g_shm->height;
    }

    if (w == 0u || h == 0u) return;
    if (x >= g_shm->width || y >= g_shm->height) return;
    if (x + w > g_shm->width)  w = g_shm->width - x;
    if (y + h > g_shm->height) h = g_shm->height - y;

    bpp_bytes = g_shm->bpp >> 3;
    if (bpp_bytes == 0u) bpp_bytes = 4u;

    if (src_fp != g_shm->fb_linear && src_fp != 0u) {
        uint32_t spitch = (src_pitch != 0u) ? src_pitch : g_shm->stride;
        uint8_t *dst = (uint8_t *)(uintptr_t)g_shm->fb_linear + y * g_shm->stride + x * bpp_bytes;
        const uint8_t *src = (const uint8_t *)(uintptr_t)src_fp + y * spitch + x * bpp_bytes;
        uint32_t row;
        for (row = 0; row < h; row++) {
            if (bpp_bytes == 4u)      copy_dwords(dst, src, w);
            else if (bpp_bytes == 2u) copy_words(dst, src, w);
            else                      copy_bytes(dst, src, w);
            dst += g_shm->stride;
            src += spitch;
        }
    }
    vxd_flush_2d(x, y, w, h);
    if (was_3d) {
        g_shm->scanout_is_3d = 0u;
    }
}

/* Pure-integer phase-locked frame position [0..999] synced to monitor_hz (zero x87 FPU!) */
static uint32_t get_frame_phase_permille(uint32_t hz) {
    if (g_has_qpc && g_qpc_freq.QuadPart > 0) {
        LARGE_INTEGER now;
        uint64_t dt, tpf;
        QueryPerformanceCounter(&now);
        dt  = (uint64_t)(now.QuadPart - g_qpc_base.QuadPart);
        tpf = (uint64_t)g_qpc_freq.QuadPart / (uint64_t)hz;
        if (tpf > 0ULL) {
            return (uint32_t)(((dt % tpf) * 1000ULL) / tpf);
        }
    }
    {
        uint32_t ms = GetTickCount();
        uint32_t period_ms = (hz >= 70u) ? 13u : 16u;
        return ((ms % period_ms) * 1000u) / period_ms;
    }
}

/* ============================================================================
 * [1.5] Direct3D Execute / Vertex Buffer Callbacks (DDHAL_DDEXEBUFCALLBACKS)
 * ============================================================================ */
static uint32_t exebuf_desc_size(const DDSURFACEDESC2 *sd2) {
    if (!sd2) return 0u;
    if ((sd2->dwFlags & DDSD_LINEARSIZE) && sd2->dwLinearSize > 0u) {
        return (uint32_t)sd2->dwLinearSize;
    }
    if ((sd2->dwFlags & DDSD_WIDTH) && sd2->dwWidth > 0u) {
        return (uint32_t)sd2->dwWidth;
    }
    return 0u;
}

static DWORD WINAPI CanCreateExecuteBuffer32(LPDDHAL_CANCREATESURFACEDATA pd) {
    LPDDSURFACEDESC sd = pd->lpDDSurfaceDesc;
    LPDDSURFACEDESC2 sd2;
    DWORD caps, caps2;
    uint32_t sz;

    viogpu_dd_ensure_pid_fresh();

    if (!g_shm || !g_shm->has_3d || !sd) {
        pd->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }
    if (!(sd->dwFlags & DDSD_CAPS)) {
        pd->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }
    caps = sd->ddsCaps.dwCaps;
    if (!(caps & DDSCAPS_EXECUTEBUFFER)) {
        pd->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }
    if (sd->dwSize < sizeof(DDSURFACEDESC2)) {
        pd->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }
    sd2   = (LPDDSURFACEDESC2)sd;
    caps2 = sd2->ddsCaps.dwCaps2;
    /* [DX8 1.2] Accept explicit DX7/DX8 vertex & index buffers; reject command & legacy buffers */
    if (!(caps2 & (DDSCAPS2_VERTEXBUFFER | DDSCAPS2_INDEXBUFFER)) ||
        (caps2 & DDSCAPS2_COMMANDBUFFER)) {
        pd->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }
    sz = exebuf_desc_size(sd2);
    if (sz == 0u || sz > (32u * 1024u * 1024u)) {
        pd->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }

    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI CreateExecuteBuffer32(LPDDHAL_CREATESURFACEDATA pd) {
    LPDDSURFACEDESC sd = pd->lpDDSurfaceDesc;
    LPDDRAWI_DDRAWSURFACE_LCL lcl;
    LPDDRAWI_DDRAWSURFACE_GBL gbl;
    DWORD caps2 = 0u;
    uint32_t sz = 0u;
    uint32_t alloc_sz;
    LPVOID mem;

    viogpu_dd_ensure_pid_fresh();

    if (!g_shm || !g_shm->has_3d || !pd->lplpSList || pd->dwSCnt == 0u ||
        !pd->lplpSList[0] || !pd->lplpSList[0]->lpGbl) {
        pd->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }
    lcl = pd->lplpSList[0];
    gbl = lcl->lpGbl;
    if (!(lcl->ddsCaps.dwCaps & DDSCAPS_EXECUTEBUFFER)) {
        pd->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }
    if (sd && sd->dwSize >= sizeof(DDSURFACEDESC2)) {
        LPDDSURFACEDESC2 sd2 = (LPDDSURFACEDESC2)sd;
        if (sd->dwFlags & DDSD_CAPS) {
            caps2 = sd2->ddsCaps.dwCaps2;
        }
        sz = exebuf_desc_size(sd2);
    } else if (sd) {
        if ((sd->dwFlags & DDSD_LINEARSIZE) && sd->dwLinearSize > 0u) {
            sz = (uint32_t)sd->dwLinearSize;
        } else if ((sd->dwFlags & DDSD_WIDTH) && sd->dwWidth > 0u) {
            sz = (uint32_t)sd->dwWidth;
        }
    }
    if (lcl->lpSurfMore) {
        caps2 |= lcl->lpSurfMore->ddsCapsEx.dwCaps2;
    }
    /* [DX8 1.2] Accept explicit DX7/DX8 vertex & index buffers; reject command & legacy buffers */
    if (!(caps2 & (DDSCAPS2_VERTEXBUFFER | DDSCAPS2_INDEXBUFFER)) ||
        (caps2 & DDSCAPS2_COMMANDBUFFER)) {
        pd->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }
    if (sz == 0u) {
        sz = (uint32_t)gbl->dwLinearSize;
        if (sz == 0u) sz = (uint32_t)gbl->wWidth;
    }
    if (sz == 0u || sz > (32u * 1024u * 1024u)) {
        pd->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }

    /* Guarantee 16-byte aligned VB/IB start addresses (DX9 conformance requirement!) */
    alloc_sz = ((sz + 15u) & ~15u) + 16u;
    mem = HeapAlloc(GetProcessHeap(), 0, alloc_sz);
    if (!mem) {
        pd->ddRVal = DDERR_OUTOFMEMORY;
        return DDHAL_DRIVER_HANDLED;
    }
    {
        uint32_t raw_u = (uint32_t)(uintptr_t)mem;
        uint32_t aligned_u = (raw_u + 15u) & ~15u;
        if (!exebuf_alloc_insert_raw(GetCurrentProcessId(), aligned_u, ALLOC_KIND_HEAP, raw_u)) {
            HeapFree(GetProcessHeap(), 0, mem);
            pd->ddRVal = DDERR_OUTOFMEMORY;
            return DDHAL_DRIVER_HANDLED;
        }
        gbl->fpVidMem = (FLATPTR)(uintptr_t)aligned_u;
    }
    gbl->dwLinearSize = sz; /* aliases gbl->lPitch in DDRAWI_DDRAWSURFACE_GBL */
    if (sd) {
        sd->dwLinearSize = sz;
        sd->dwFlags     |= DDSD_LINEARSIZE;
    }

    viogpu_d3d_on_create_vb(lcl, sz, caps2);
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI LockExecuteBuffer32(LPDDHAL_LOCKDATA pd) {
    LPDDRAWI_DDRAWSURFACE_LCL lcl = pd->lpDDSurface;
    LPDDRAWI_DDRAWSURFACE_GBL gbl;
    uint32_t base, sz, off, end;

    if (!lcl || !lcl->lpGbl || lcl->lpGbl->fpVidMem == 0) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    gbl  = lcl->lpGbl;
    base = (uint32_t)gbl->fpVidMem;
    sz   = (uint32_t)gbl->dwLinearSize;
    if (sz == 0u) sz = (uint32_t)gbl->wWidth;

    /* Raw 1D byte offsets — NEVER multiply by bpp! */
    if (pd->bHasRect) {
        off = (pd->rArea.left  > 0) ? (uint32_t)pd->rArea.left  : 0u;
        end = (pd->rArea.right > 0) ? (uint32_t)pd->rArea.right : sz;
        if (sz > 0u) {
            if (off > sz) off = sz;
            if (end > sz) end = sz;
        }
        if (end < off) end = off;
    } else {
        off = 0u;
        end = sz;
    }

    pd->lpSurfData = (LPVOID)(uintptr_t)(base + off);
    viogpu_d3d_on_lock_vb(lcl, pd->dwFlags, off, end);
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI UnlockExecuteBuffer32(LPDDHAL_UNLOCKDATA pd) {
    if (pd->lpDDSurface) {
        viogpu_d3d_on_unlock_vb(pd->lpDDSurface);
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI DestroyExecuteBuffer32(LPDDHAL_DESTROYSURFACEDATA pd) {
    LPDDRAWI_DDRAWSURFACE_LCL lcl = pd->lpDDSurface;
    if (lcl) {
        DWORD cur_pid = GetCurrentProcessId();
        uint32_t fp = (lcl->lpGbl) ? (uint32_t)lcl->lpGbl->fpVidMem : 0u;
        int mine = viogpu_d3d_on_destroy_vb(lcl);
        int heap_owned = 0;

        viogpu_d3d_on_destroy_surface(lcl);

        uint32_t raw_fp = fp;
        if (fp != 0u) {
            if (lcl->dwProcessId == 0u || lcl->dwProcessId == cur_pid) {
                heap_owned = exebuf_alloc_remove_raw(cur_pid, fp, ALLOC_KIND_HEAP, &raw_fp);
            } else {
                /* Foreign PID (e.g. DDHELP.EXE reaping a crashed process): clear stale
                 * tracking entry without calling HeapFree on another process's heap! */
                exebuf_alloc_remove(lcl->dwProcessId, fp, ALLOC_KIND_HEAP);
            }
        }

        if (heap_owned) {
            HeapFree(GetProcessHeap(), 0, (LPVOID)(uintptr_t)raw_fp);
            lcl->lpGbl->fpVidMem = 0;
            pd->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        if (mine) {
            if (lcl->lpGbl && lcl->lpGbl->fpVidMem != 0) {
                lcl->lpGbl->fpVidMem = 0;
            }
            pd->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        /* Let DDRAW free sysmem execute buffers itself */
        if (lcl->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY) {
            pd->ddRVal = DD_OK;
            return DDHAL_DRIVER_NOTHANDLED;
        }
        /* If DDHELP.EXE is reaping a crashed process's HeapAlloc VB/IB (outside VRAM pool),
         * do NOT pass a foreign heap pointer to DDRAW's VidMemFree! */
        if (lcl->lpGbl && lcl->lpGbl->fpVidMem != 0 && g_shm) {
            int in_vram = (fp >= g_shm->vram_linear &&
                           fp < g_shm->vram_linear + g_shm->vram_size);
            if (!in_vram && fp != g_shm->fb_linear) {
                lcl->lpGbl->fpVidMem = 0;
                pd->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
        }
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_NOTHANDLED;
}

/* ============================================================================
 * DirectDraw Driver Callbacks (DDHAL_DDCALLBACKS)
 * ============================================================================ */
static DWORD WINAPI DestroyDriver32(LPDDHAL_DESTROYDRIVERDATA pd) {
    if (g_shm) {
        g_shm->driver_active = 0;
        g_shm->front_fp      = g_shm->fb_linear;
        g_shm->scanout_is_3d = 0u;
        spin_lock(&g_lock_state_lock);
        g_shm->lock_refcnt   = 0u;
        g_shm->lock_dirty    = 0u;
        spin_unlock(&g_lock_state_lock);
    }
    surf_lock_clear_all();
    spin_lock(&g_pal_lock);
    g_primary_pal     = NULL;
    g_primary_pal_pid = 0;
    spin_unlock(&g_pal_lock);
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI CanCreateSurface32(LPDDHAL_CANCREATESURFACEDATA pd) {
    LPDDSURFACEDESC sd = pd->lpDDSurfaceDesc;
    int has_3d = (g_shm && g_shm->has_3d) ? 1 : 0;
    DWORD caps = 0u;
    DWORD caps2 = 0u;
    int is_volume = 0;
    int is_non_tex_rt;

    if (!sd) {
        pd->ddRVal = DDERR_INVALIDPARAMS;
        return DDHAL_DRIVER_HANDLED;
    }
    if (sd->dwFlags & DDSD_CAPS) {
        caps = sd->ddsCaps.dwCaps;
        if (caps & DDSCAPS_OVERLAY) {
            pd->ddRVal = DDERR_UNSUPPORTED;
            return DDHAL_DRIVER_HANDLED;
        }
        if (caps & DDSCAPS_EXECUTEBUFFER) {
            return CanCreateExecuteBuffer32(pd);
        }
        viogpu_dd_ensure_pid_fresh();
        if (!has_3d && (caps & (DDSCAPS_ZBUFFER | DDSCAPS_TEXTURE | DDSCAPS_3DDEVICE | DDSCAPS_MIPMAP))) {
            pd->ddRVal = DDERR_UNSUPPORTED;
            return DDHAL_DRIVER_HANDLED;
        }
        /* [2.4] Cubemaps & [DX8] 3D Volume Textures: allow when VirGL 3D is active */
        if (sd->dwSize >= sizeof(DDSURFACEDESC2)) {
            caps2 = ((const DDSURFACEDESC2 *)sd)->ddsCaps.dwCaps2;
            if ((caps2 & DDSCAPS2_CUBEMAP) && !has_3d) {
                pd->ddRVal = DDERR_UNSUPPORTED;
                return DDHAL_DRIVER_HANDLED;
            }
            if (caps2 & MY_DDSCAPS2_VOLUME) {
                is_volume = 1;
                if (!has_3d ||
                    (caps & (DDSCAPS_3DDEVICE | DDSCAPS_ZBUFFER |
                             DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP)) ||
                    (caps2 & DDSCAPS2_CUBEMAP)) {
                    pd->ddRVal = DDERR_UNSUPPORTED;
                    return DDHAL_DRIVER_HANDLED;
                }
            }
        }
    } else {
        viogpu_dd_ensure_pid_fresh();
    }
    int is_rt = (caps & DDSCAPS_3DDEVICE) ? 1 : 0;
    is_non_tex_rt = (is_rt && !(caps & DDSCAPS_TEXTURE)) ? 1 : 0;

    if (pd->bIsDifferentPixelFormat) {
        if (sd->dwFlags & DDSD_PIXELFORMAT) {
            const DDPIXELFORMAT *dpf = &sd->ddpfPixelFormat;
            DWORD pf = dpf->dwFlags;
            /* [DX8 1.2 + Track 1 P1-6] Accept supported DX8 DDPF_D3DFORMAT and DX8 numeric DDPF_FOURCC descriptors
             * (d3d8.dll passes novel DX8 formats like Q8W8V8U8/V16U16/W11V11U10/A2B10G10R10/G16R16/A2W10V10U10
             * with DDPF_FOURCC + dwFourCC=D3DFMT_*) */
            if (has_3d && ((pf & DDPF_D3DFORMAT) ||
                           ((pf & DDPF_FOURCC) && dpf->dwFourCC > 0u && dpf->dwFourCC < 256u))) {
                DWORD fmt = dpf->dwFourCC;
                if (!(caps & DDSCAPS_ZBUFFER) &&
                    (fmt == MY_D3DFMT_X8R8G8B8 ||
                     fmt == MY_D3DFMT_A8R8G8B8 ||
                     fmt == MY_D3DFMT_R5G6B5 ||
                     fmt == MY_D3DFMT_X1R5G5B5 ||
                     fmt == MY_D3DFMT_A8B8G8R8 ||
                     fmt == MY_D3DFMT_X8B8G8R8 ||
                     fmt == MY_D3DFMT_A2B10G10R10 ||
                     fmt == MY_D3DFMT_A2R10G10B10 ||
                     fmt == MY_D3DFMT_G16R16 ||
                     fmt == MY_D3DFMT_A16B16G16R16 ||
                     fmt == MY_D3DFMT_R16F ||
                     fmt == MY_D3DFMT_G16R16F ||
                     fmt == MY_D3DFMT_A16B16G16R16F ||
                     fmt == MY_D3DFMT_R32F ||
                     fmt == MY_D3DFMT_G32R32F ||
                     fmt == MY_D3DFMT_A32B32G32R32F)) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
                if (!is_volume && fmt == MY_D3DFMT_NULL && is_rt && !(caps & DDSCAPS_ZBUFFER)) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
                if (!is_volume &&
                    (fmt == MY_D3DFMT_D16 ||
                     fmt == MY_D3DFMT_D16_LOCKABLE ||
                     fmt == MY_D3DFMT_D15S1 ||
                     fmt == MY_D3DFMT_D24X8 ||
                     fmt == MY_D3DFMT_D24S8 ||
                     fmt == MY_D3DFMT_D24X4S4 ||
                     fmt == MY_D3DFMT_D32 ||
                     fmt == MY_D3DFMT_D32F_LOCKABLE ||
                     fmt == MY_D3DFMT_D24FS8 ||
                     fmt == MY_D3DFMT_INTZ)) {
                    if (!is_rt || (caps & DDSCAPS_ZBUFFER)) {
                        pd->ddRVal = DD_OK;
                        return DDHAL_DRIVER_HANDLED;
                    }
                }
                if (!is_rt && !(caps & DDSCAPS_ZBUFFER)) {
                    switch (fmt) {
                    case MY_D3DFMT_R8G8B8:
                    case MY_D3DFMT_A1R5G5B5:
                    case MY_D3DFMT_A4R4G4B4:
                    case MY_D3DFMT_R3G3B2:
                    case MY_D3DFMT_A8:
                    case MY_D3DFMT_A8R3G3B2:
                    case MY_D3DFMT_X4R4G4B4:
                    case MY_D3DFMT_A8P8:
                    case MY_D3DFMT_P8:
                    case MY_D3DFMT_L8:
                    case MY_D3DFMT_A8L8:
                    case MY_D3DFMT_A4L4:
                    case MY_D3DFMT_L16:
                    case MY_D3DFMT_V8U8:
                    case MY_D3DFMT_L6V5U5:
                    case MY_D3DFMT_X8L8V8U8:
                    case MY_D3DFMT_Q8W8V8U8:
                    case MY_D3DFMT_V16U16:
                    case MY_D3DFMT_W11V11U10:
                    case MY_D3DFMT_A2W10V10U10:
                    case MY_D3DFMT_Q16W16V16U16:
                    case MY_D3DFMT_CxV8U8:
                    case MY_D3DFMT_DXT1:
                    case MY_D3DFMT_DXT2:
                    case MY_D3DFMT_DXT3:
                    case MY_D3DFMT_DXT4:
                    case MY_D3DFMT_DXT5:
                    case FOURCC_YUY2:
                    case FOURCC_UYVY:
                        pd->ddRVal = DD_OK;
                        return DDHAL_DRIVER_HANDLED;
                    case MY_D3DFMT_ATI1:
                    case MY_D3DFMT_ATI2:
                        if (!is_volume) {
                            pd->ddRVal = DD_OK;
                            return DDHAL_DRIVER_HANDLED;
                        }
                        break;
                    default:
                        break;
                    }
                }
                pd->ddRVal = DDERR_UNSUPPORTEDFORMAT;
                return DDHAL_DRIVER_HANDLED;
            }
            if (has_3d && !is_volume && (pf & DDPF_ZBUFFER)) {
                DWORD zb = dpf->dwZBufferBitDepth;
                if (zb == 16u || zb == 24u || zb == 32u) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
            }
            if (has_3d && (pf & DDPF_FOURCC)) {
                DWORD fcc = dpf->dwFourCC;
                if (!is_rt && (is_dxt_fourcc(fcc) || (!is_volume && (fcc == MY_D3DFMT_ATI1 || fcc == MY_D3DFMT_ATI2)))) {
                    /* DXT1..DXT5 S3TC + ATI1/ATI2 (BC4/BC5) compressed textures (not render targets) */
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
                if (!is_volume && fcc == MY_D3DFMT_INTZ && (!is_rt || (caps & DDSCAPS_ZBUFFER))) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
                if (!is_volume && fcc == MY_D3DFMT_NULL && is_rt && !(caps & DDSCAPS_ZBUFFER)) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
            }
            /* [2.9] YUV FourCC offscreen video surfaces (works in 2D even when !has_3d) */
            if (!is_volume && (pf & DDPF_FOURCC) && !is_rt &&
                !(caps & (DDSCAPS_TEXTURE | DDSCAPS_3DDEVICE | DDSCAPS_ZBUFFER |
                          DDSCAPS_MIPMAP | DDSCAPS_PRIMARYSURFACE))) {
                DWORD fcc = dpf->dwFourCC;
                if (is_yuv_fourcc(fcc)) {
                    int planar = is_yuv_planar(fcc);
                    int w_ok = !(sd->dwFlags & DDSD_WIDTH) ||
                               (sd->dwWidth >= 2u && (sd->dwWidth & 1u) == 0u && sd->dwWidth <= 16384u);
                    int h_ok = !(sd->dwFlags & DDSD_HEIGHT) ||
                               (sd->dwHeight <= 16384u &&
                                (planar ? (sd->dwHeight >= 2u && (sd->dwHeight & 1u) == 0u)
                                        : (sd->dwHeight >= 1u)));
                    if (w_ok && h_ok) {
                        pd->ddRVal = DD_OK;
                        return DDHAL_DRIVER_HANDLED;
                    }
                }
            }
            /* [2.1 + DX8] PAL8 & A8P8 must precede DDPF_RGB because PAL8 often sets DDPF_RGB | DDPF_PALETTEINDEXED8 */
            if ((pf & DDPF_PALETTEINDEXED8) &&
                !(pf & (DDPF_LUMINANCE | DDPF_ZBUFFER | DDPF_FOURCC | DDPF_BUMPDUDV))) {
                if (!is_rt) {
                    if (!(pf & DDPF_ALPHAPIXELS)) {
                        pd->ddRVal = DD_OK;
                        return DDHAL_DRIVER_HANDLED;
                    }
                    if (has_3d && dpf->dwRGBBitCount == 16u && dpf->dwRGBAlphaBitMask == 0xFF00u) {
                        pd->ddRVal = DD_OK;
                        return DDHAL_DRIVER_HANDLED;
                    }
                }
            }
            /* [2.6 + DX8] Luminance formats: L8, A4L4, and A8L8 */
            if (has_3d && (pf & DDPF_LUMINANCE) && !(pf & (DDPF_RGB | DDPF_BUMPDUDV)) && !is_rt) {
                DWORD lb = dpf->dwLuminanceBitCount;
                DWORD lm = dpf->dwLuminanceBitMask;
                DWORD am = dpf->dwLuminanceAlphaBitMask;
                if (!(pf & DDPF_ALPHAPIXELS) && lb == 8u && lm == 0x000000FFu) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
                if ((pf & DDPF_ALPHAPIXELS) && lb == 8u &&
                    lm == 0x0000000Fu && am == 0x000000F0u) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
                if ((pf & DDPF_ALPHAPIXELS) && lb == 16u &&
                    lm == 0x000000FFu && am == 0x0000FF00u) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
            }
            /* [2.6] Pure alpha format: A8 */
            if (has_3d && (pf & DDPF_ALPHA) && !(pf & (DDPF_RGB | DDPF_LUMINANCE | DDPF_BUMPDUDV)) && !is_rt) {
                if (dpf->dwAlphaBitDepth == 8u) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
            }
            /* [2.5 + DX8] Signed bump/normal formats: V8U8, L6V5U5, X8L8V8U8, Q8W8V8U8, V16U16, W11V11U10, A2W10V10U10 */
            if (has_3d && (pf & DDPF_BUMPDUDV) &&
                !(pf & (DDPF_RGB | DDPF_ZBUFFER | DDPF_FOURCC)) && !is_rt) {
                DWORD bb  = dpf->dwBumpBitCount;
                DWORD du  = dpf->dwBumpDuBitMask;
                DWORD dv  = dpf->dwBumpDvBitMask;
                DWORD lum = dpf->dwBumpLuminanceBitMask;
                DWORD am  = dpf->dwRGBAlphaBitMask;
                if (!(pf & DDPF_BUMPLUMINANCE) && bb == 16u &&
                    du == 0x00FFu && dv == 0xFF00u) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
                if ((pf & DDPF_BUMPLUMINANCE) && bb == 16u &&
                    du == 0x001Fu && dv == 0x03E0u && lum == 0xFC00u) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
                if ((pf & DDPF_BUMPLUMINANCE) && bb == 32u &&
                    du == 0x00FFu && dv == 0xFF00u && lum == 0x00FF0000u) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
                if (!(pf & DDPF_BUMPLUMINANCE) && bb == 32u &&
                    du == 0x000000FFu && dv == 0x0000FF00u &&
                    lum == 0x00FF0000u && am == 0xFF000000u) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
                if (!(pf & DDPF_BUMPLUMINANCE) && bb == 32u &&
                    du == 0x0000FFFFu && dv == 0xFFFF0000u) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
                if (!(pf & DDPF_BUMPLUMINANCE) && bb == 32u &&
                    du == 0x000003FFu && dv == 0x001FFC00u && lum == 0xFFE00000u) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
                if (!(pf & DDPF_BUMPLUMINANCE) && bb == 32u &&
                    du == 0x000003FFu && dv == 0x000FFC00u &&
                    lum == 0x3FF00000u && am == 0xC0000000u) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
            }
            if ((pf & DDPF_RGB) && !(pf & DDPF_BUMPDUDV)) {
                DWORD bpp = dpf->dwRGBBitCount;
                if (bpp == 32u) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
                /* [2.6] 24-bpp RGB888 / BGR888 textures */
                if (has_3d && bpp == 24u && !(pf & DDPF_ALPHAPIXELS) && !is_rt) {
                    DWORD rm = dpf->dwRBitMask;
                    DWORD gm = dpf->dwGBitMask;
                    DWORD bm = dpf->dwBBitMask;
                    if ((rm == 0x00FF0000u && gm == 0x0000FF00u && bm == 0x000000FFu) ||
                        (rm == 0x000000FFu && gm == 0x0000FF00u && bm == 0x00FF0000u)) {
                        pd->ddRVal = DD_OK;
                        return DDHAL_DRIVER_HANDLED;
                    }
                }
                /* [DX8] 8-bpp R3G3B2 textures */
                if (has_3d && bpp == 8u && !(pf & DDPF_ALPHAPIXELS) && !is_rt) {
                    if (dpf->dwRBitMask == 0x000000E0u &&
                        dpf->dwGBitMask == 0x0000001Cu &&
                        dpf->dwBBitMask == 0x00000003u) {
                        pd->ddRVal = DD_OK;
                        return DDHAL_DRIVER_HANDLED;
                    }
                }
                if (bpp == 16u) {
                    DWORD rm = dpf->dwRBitMask;
                    DWORD gm = dpf->dwGBitMask;
                    DWORD bm = dpf->dwBBitMask;
                    DWORD am = (pf & DDPF_ALPHAPIXELS) ? dpf->dwRGBAlphaBitMask : 0u;
                    /* RGB565 allowed everywhere (including 16-bpp 3D render targets) */
                    if (rm == 0xF800u && gm == 0x07E0u && bm == 0x001Fu && !(pf & DDPF_ALPHAPIXELS)) {
                        pd->ddRVal = DD_OK;
                        return DDHAL_DRIVER_HANDLED;
                    }
                    /* [2.6 + DX8] X1R5G5B5 allowed for textures/offscreen AND both texture
                     * and non-texture 3D render targets (matching g_dx8_formats
                     * MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET) */
                    if (has_3d && rm == 0x7C00u && gm == 0x03E0u && bm == 0x001Fu &&
                        !(pf & DDPF_ALPHAPIXELS)) {
                        pd->ddRVal = DD_OK;
                        return DDHAL_DRIVER_HANDLED;
                    }
                    /* [2.6] A1R5G5B5, X4R4G4B4, A4R4G4B4 allowed for textures/offscreen,
                     * but NOT for non-texture 16-bpp DDSCAPS_3DDEVICE render targets! */
                    if (has_3d && !is_non_tex_rt) {
                        if (rm == 0x7C00u && gm == 0x03E0u && bm == 0x001Fu &&
                            (pf & DDPF_ALPHAPIXELS) && am == 0x8000u) {
                            pd->ddRVal = DD_OK;
                            return DDHAL_DRIVER_HANDLED;
                        }
                        if (rm == 0x0F00u && gm == 0x00F0u && bm == 0x000Fu &&
                            (!(pf & DDPF_ALPHAPIXELS) || am == 0xF000u)) {
                            pd->ddRVal = DD_OK;
                            return DDHAL_DRIVER_HANDLED;
                        }
                    }
                    /* [DX8] 16-bpp A8R3G3B2 textures */
                    if (has_3d && !is_rt && (pf & DDPF_ALPHAPIXELS) &&
                        rm == 0x00E0u && gm == 0x001Cu && bm == 0x0003u && am == 0xFF00u) {
                        pd->ddRVal = DD_OK;
                        return DDHAL_DRIVER_HANDLED;
                    }
                }
            }
        }
        pd->ddRVal = DDERR_UNSUPPORTEDFORMAT;
        return DDHAL_DRIVER_HANDLED;
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

/* [DX8] Allocate VIDMEM 3D Volume Texture mip chain via VirtualAlloc and populate
 * exact DX8.1 DDK lPitch / dwBlockSizeY (lSlicePitch) so DDRAW does not clobber them! */
static __attribute__((noinline)) DWORD create_volume_surface32(LPDDHAL_CREATESURFACEDATA pd) {
    LPDDRAWI_DDRAWSURFACE_LCL lcl0 = pd->lplpSList[0];
    DWORD pid = GetCurrentProcessId();
    DWORD i, k;
    HRESULT fail_hr = DDERR_OUTOFMEMORY;

    if (!g_shm || !g_shm->has_3d || !lcl0 || pid == 0u) {
        pd->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }
    if ((lcl0->ddsCaps.dwCaps & (DDSCAPS_3DDEVICE | DDSCAPS_ZBUFFER |
                                 DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP)) ||
        (lcl0->lpSurfMore && (lcl0->lpSurfMore->ddsCapsEx.dwCaps2 & DDSCAPS2_CUBEMAP))) {
        pd->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }

    for (i = 0u; i < pd->dwSCnt; i++) {
        LPDDRAWI_DDRAWSURFACE_LCL lcl = pd->lplpSList[i];
        LPDDRAWI_DDRAWSURFACE_GBL gbl;
        uint32_t w, h, depth;
        uint32_t row_pitch, slice_pitch, total_bytes;
        uint64_t total64;
        DWORD dxt_fcc;
        LPVOID ptr;

        if (!lcl || !lcl->lpGbl) {
            fail_hr = DDERR_INVALIDPARAMS;
            goto fail_rollback;
        }
        gbl = lcl->lpGbl;
        if (lcl_has_pf(lcl)) {
            DWORD pf_flags = gbl->ddpfSurface.dwFlags;
            if (pf_flags & DDPF_ZBUFFER) {
                fail_hr = DDERR_UNSUPPORTEDFORMAT;
                goto fail_rollback;
            }
            if ((pf_flags & DDPF_D3DFORMAT) ||
                ((pf_flags & DDPF_FOURCC) && gbl->ddpfSurface.dwFourCC > 0u && gbl->ddpfSurface.dwFourCC < 256u)) {
                DWORD fmt = gbl->ddpfSurface.dwFourCC;
                if (fmt == MY_D3DFMT_D16 || fmt == MY_D3DFMT_D16_LOCKABLE ||
                    fmt == MY_D3DFMT_D24X8 || fmt == MY_D3DFMT_D24S8 ||
                    fmt == MY_D3DFMT_D32 || fmt == MY_D3DFMT_D15S1 ||
                    fmt == MY_D3DFMT_D24X4S4 || fmt == MY_D3DFMT_D32F_LOCKABLE ||
                    fmt == MY_D3DFMT_D24FS8 || fmt == MY_D3DFMT_INTZ ||
                    fmt == MY_D3DFMT_NULL) {
                    fail_hr = DDERR_UNSUPPORTEDFORMAT;
                    goto fail_rollback;
                }
            }
        }

        w = (uint32_t)gbl->wWidth;
        h = (uint32_t)gbl->wHeight;

        /* Primary DX8 DDK source: low 16 bits of ddsCapsEx.dwCaps4 (dwVolumeDepth) */
        depth = (lcl->lpSurfMore)
                ? (uint32_t)(lcl->lpSurfMore->ddsCapsEx.dwCaps4 & 0xFFFFu)
                : 0u;
        /* Fallback: top-level DDSURFACEDESC2::dwDepth shifted by mip index */
        if (depth == 0u && pd->lpDDSurfaceDesc &&
            pd->lpDDSurfaceDesc->dwSize >= sizeof(DDSURFACEDESC2)) {
            DWORD top_depth = ((const DDSURFACEDESC2 *)pd->lpDDSurfaceDesc)->dwDepth;
            if (top_depth > 0u) {
                depth = (i < 31u) ? (uint32_t)(top_depth >> i) : 1u;
            }
        }
        if (depth == 0u) depth = 1u;

        if (w == 0u || h == 0u || w > 512u || h > 512u || depth > 512u) {
            fail_hr = DDERR_UNSUPPORTED;
            goto fail_rollback;
        }

        dxt_fcc = surf_dxt_fourcc(lcl);
        if (dxt_fcc != 0u) {
            uint32_t bw  = (w + 3u) >> 2;
            uint32_t bh  = (h + 3u) >> 2;
            uint32_t bsz = bc_block_bytes(dxt_fcc);
            if (bw == 0u) bw = 1u;
            if (bh == 0u) bh = 1u;
            row_pitch   = bw * bsz;
            slice_pitch = bw * bh * bsz;
            total64     = (uint64_t)slice_pitch * (uint64_t)depth;
        } else {
            uint32_t bpp = surf_bpp(lcl);
            uint32_t bytes_pp;
            if (bpp == 0u) {
                fail_hr = DDERR_UNSUPPORTEDFORMAT;
                goto fail_rollback;
            }
            bytes_pp = bpp >> 3;
            if (bytes_pp == 0u) bytes_pp = 1u;
            row_pitch   = (w * bytes_pp + 15u) & ~15u;
            slice_pitch = row_pitch * h;
            total64     = (uint64_t)slice_pitch * (uint64_t)depth;
        }

        if (total64 == 0ULL || total64 > (64ULL * 1024ULL * 1024ULL)) {
            fail_hr = DDERR_OUTOFMEMORY;
            goto fail_rollback;
        }
        total_bytes = (uint32_t)total64;

        ptr = VirtualAlloc(NULL, total_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!ptr) {
            fail_hr = DDERR_OUTOFMEMORY;
            goto fail_rollback;
        }
        if (!exebuf_alloc_insert(pid, (uint32_t)(uintptr_t)ptr, ALLOC_KIND_VALLOC)) {
            VirtualFree(ptr, 0, MEM_RELEASE);
            fail_hr = DDERR_OUTOFMEMORY;
            goto fail_rollback;
        }

        gbl->fpVidMem     = (FLATPTR)(uintptr_t)ptr;
        gbl->lPitch       = (LONG)row_pitch;
        gbl->dwBlockSizeY = slice_pitch; /* Microsoft DX8 DDK lSlicePitch union slot */
        gbl->lpVidMemHeap = NULL;

        if (i == 0u && pd->lpDDSurfaceDesc) {
            if (dxt_fcc != 0u) {
                pd->lpDDSurfaceDesc->dwLinearSize = total_bytes;
                pd->lpDDSurfaceDesc->dwFlags =
                    (pd->lpDDSurfaceDesc->dwFlags & ~DDSD_PITCH) | DDSD_LINEARSIZE;
            } else {
                pd->lpDDSurfaceDesc->lPitch  = (LONG)row_pitch;
                pd->lpDDSurfaceDesc->dwFlags =
                    (pd->lpDDSurfaceDesc->dwFlags & ~DDSD_LINEARSIZE) | DDSD_PITCH;
            }
        }
    }

    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;

fail_rollback:
    for (k = 0u; k < i; k++) {
        LPDDRAWI_DDRAWSURFACE_LCL rlcl = pd->lplpSList[k];
        if (rlcl && rlcl->lpGbl && rlcl->lpGbl->fpVidMem != 0) {
            uint32_t rfp = (uint32_t)rlcl->lpGbl->fpVidMem;
            exebuf_alloc_remove(pid, rfp, ALLOC_KIND_VALLOC);
            VirtualFree((LPVOID)(uintptr_t)rfp, 0, MEM_RELEASE);
            rlcl->lpGbl->fpVidMem     = 0;
            rlcl->lpGbl->lPitch       = 0;
            rlcl->lpGbl->dwBlockSizeY = 0;
        }
    }
    pd->ddRVal = fail_hr;
    return DDHAL_DRIVER_HANDLED;
}

/* [DX9] VirtualAlloc backing for non-primary/non-flip DX9 64/128-bpp HDR/FP32/NULL surfaces
 * so they never exhaust or confuse DDRAW's 32-bit VIDMEM heap! */
static __attribute__((noinline)) DWORD create_dx9_valloc_surfaces32(LPDDHAL_CREATESURFACEDATA pd) {
    DWORD pid = GetCurrentProcessId();
    DWORD i, k;
    HRESULT fail_hr = DDERR_OUTOFMEMORY;

    if (!g_shm || !g_shm->has_3d || pid == 0u) {
        pd->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }

    for (i = 0u; i < pd->dwSCnt; i++) {
        LPDDRAWI_DDRAWSURFACE_LCL lcl = pd->lplpSList[i];
        LPDDRAWI_DDRAWSURFACE_GBL gbl;
        uint32_t w, h, pitch = 0u, total = 0u;
        DWORD fmt = 0u;
        int is_null = 0;
        LPVOID ptr;

        if (!lcl || !lcl->lpGbl) { fail_hr = DDERR_INVALIDPARAMS; goto fail_rb; }
        gbl = lcl->lpGbl;
        w   = (uint32_t)gbl->wWidth;
        h   = (uint32_t)gbl->wHeight;
        if (lcl_has_pf(lcl) && (gbl->ddpfSurface.dwFlags & (DDPF_D3DFORMAT | DDPF_FOURCC))) {
            fmt = gbl->ddpfSurface.dwFourCC;
        }
        if (fmt == MY_D3DFMT_NULL) {
            is_null = 1;
            pitch   = 16u;
            total   = 64u;
        } else if (fmt == MY_D3DFMT_ATI1 || fmt == MY_D3DFMT_ATI2) {
            uint32_t bw  = (w + 3u) >> 2;
            uint32_t bh  = (h + 3u) >> 2;
            uint32_t bsz = bc_block_bytes(fmt);
            uint64_t lin64, bc64, tot64;
            if (w == 0u || h == 0u) { fail_hr = DDERR_UNSUPPORTEDFORMAT; goto fail_rb; }
            if (bw == 0u) bw = 1u;
            if (bh == 0u) bh = 1u;
            pitch = w;
            lin64 = (uint64_t)pitch * (uint64_t)h;
            bc64  = (uint64_t)bw * (uint64_t)bh * (uint64_t)bsz;
            tot64 = (lin64 > bc64) ? lin64 : bc64;
            if (tot64 == 0ULL || tot64 > (64ULL * 1024ULL * 1024ULL)) {
                fail_hr = DDERR_OUTOFMEMORY;
                goto fail_rb;
            }
            total = (uint32_t)((tot64 + 15ULL) & ~15ULL);
        } else {
            uint32_t bpp = surf_bpp(lcl);
            uint64_t total64;
            if (bpp == 0u || w == 0u || h == 0u) { fail_hr = DDERR_UNSUPPORTEDFORMAT; goto fail_rb; }
            pitch   = (w * (bpp >> 3) + 15u) & ~15u;
            total64 = (uint64_t)pitch * (uint64_t)h;
            if (total64 == 0ULL || total64 > (64ULL * 1024ULL * 1024ULL)) {
                fail_hr = DDERR_OUTOFMEMORY;
                goto fail_rb;
            }
            total = (uint32_t)total64;
        }

        ptr = VirtualAlloc(NULL, total, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!ptr) { fail_hr = DDERR_OUTOFMEMORY; goto fail_rb; }
        if (!exebuf_alloc_insert(pid, (uint32_t)(uintptr_t)ptr, ALLOC_KIND_VALLOC)) {
            VirtualFree(ptr, 0, MEM_RELEASE);
            fail_hr = DDERR_OUTOFMEMORY;
            goto fail_rb;
        }

        gbl->fpVidMem     = (FLATPTR)(uintptr_t)ptr;
        gbl->lPitch       = (LONG)pitch;
        gbl->lpVidMemHeap = NULL;
        if (i == 0u && pd->lpDDSurfaceDesc && !is_null) {
            pd->lpDDSurfaceDesc->lPitch  = (LONG)pitch;
            pd->lpDDSurfaceDesc->dwFlags =
                (pd->lpDDSurfaceDesc->dwFlags & ~DDSD_LINEARSIZE) | DDSD_PITCH;
        }
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;

fail_rb:
    for (k = 0u; k < i; k++) {
        LPDDRAWI_DDRAWSURFACE_LCL rlcl = pd->lplpSList[k];
        if (rlcl && rlcl->lpGbl && rlcl->lpGbl->fpVidMem != 0) {
            uint32_t rfp = (uint32_t)rlcl->lpGbl->fpVidMem;
            exebuf_alloc_remove(pid, rfp, ALLOC_KIND_VALLOC);
            VirtualFree((LPVOID)(uintptr_t)rfp, 0, MEM_RELEASE);
            rlcl->lpGbl->fpVidMem = 0;
            rlcl->lpGbl->lPitch   = 0;
        }
    }
    pd->ddRVal = fail_hr;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI CreateSurface32(LPDDHAL_CREATESURFACEDATA pd) {
    /* Let DDRAW.DLL allocate primary (fpPrimary) & offscreen/backbuffers directly
     * out of our 32 MB PR_SHARED VIDMEM linear heap automatically! */
    if (pd->dwSCnt > 0u && pd->lplpSList) {
        DWORD i;
        if (pd->lplpSList[0] &&
            (pd->lplpSList[0]->ddsCaps.dwCaps & DDSCAPS_EXECUTEBUFFER) &&
            !(pd->lplpSList[0]->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY)) {
            return CreateExecuteBuffer32(pd);
        }
        viogpu_dd_ensure_pid_fresh();
        if (pd->lplpSList[0] &&
            !(pd->lplpSList[0]->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY) &&
            is_volume_surf(pd->lplpSList[0])) {
            return create_volume_surface32(pd);
        }
        /* [DX9] Allocate D3DFMT_NULL sentinels, ATI1/ATI2 private FourCCs, 64/128-bpp HDR/FP32 surfaces,
         * and SYSMEM DDPF_D3DFORMAT surfaces (Win98 DDRAW cannot allocate unknown FourCC/DDPF_D3DFORMAT!) via VirtualAlloc */
        if (pd->lplpSList[0] && pd->lplpSList[0]->lpGbl &&
            !(pd->lplpSList[0]->ddsCaps.dwCaps & (DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP)) &&
            !is_volume_surf(pd->lplpSList[0]) &&
            lcl_has_pf(pd->lplpSList[0])) {
            const DDPIXELFORMAT *pf0 = &pd->lplpSList[0]->lpGbl->ddpfSurface;
            int is_sys = (pd->lplpSList[0]->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY) ? 1 : 0;
            if (pf0->dwFlags & (DDPF_D3DFORMAT | DDPF_FOURCC)) {
                if (pf0->dwFourCC == MY_D3DFMT_ATI1 || pf0->dwFourCC == MY_D3DFMT_ATI2 ||
                    d3dfmt_bpp(pf0->dwFourCC) > 32u ||
                    (is_sys && (pf0->dwFlags & DDPF_D3DFORMAT) && d3dfmt_bpp(pf0->dwFourCC) > 0u) ||
                    (!is_sys && pf0->dwFourCC == MY_D3DFMT_NULL)) {
                    return create_dx9_valloc_surfaces32(pd);
                }
            }
        }
        if (g_shm && pd->lplpSList[0] &&
            (pd->lplpSList[0]->ddsCaps.dwCaps & DDSCAPS_PRIMARYSURFACE)) {
            g_shm->front_fp = g_shm->fb_linear;
        }
        /* [2.9 + DX8/DX9] Provide exact 16-byte-aligned linear block sizes for VIDMEM DXT1-5 / ATI1-2
         * (both DDPF_D3DFORMAT and DDPF_FOURCC!), YUV FourCC, INTZ, and DDPF_D3DFORMAT surfaces
         * (since DDPF_FOURCC / DDPF_D3DFORMAT have dwRGBBitCount == 0!) */
        for (i = 0u; i < pd->dwSCnt; i++) {
            LPDDRAWI_DDRAWSURFACE_LCL lcl = pd->lplpSList[i];
            LPDDRAWI_DDRAWSURFACE_GBL gbl;
            DWORD pf_flags, fcc;
            if (!lcl || !lcl->lpGbl) continue;
            if (lcl->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY) continue;
            gbl = lcl->lpGbl;
            if (!lcl_has_pf(lcl)) continue;
            pf_flags = gbl->ddpfSurface.dwFlags;
            if ((pf_flags & DDPF_D3DFORMAT) ||
                ((pf_flags & DDPF_FOURCC) &&
                 ((gbl->ddpfSurface.dwFourCC > 0u && gbl->ddpfSurface.dwFourCC < 256u) ||
                  gbl->ddpfSurface.dwFourCC == MY_D3DFMT_INTZ))) {
                uint32_t w = (uint32_t)gbl->wWidth;
                uint32_t h = (uint32_t)gbl->wHeight;
                DWORD fmt  = gbl->ddpfSurface.dwFourCC;
                uint32_t pitch = 0u, total = 0u, alloc_sz = 0u;
                int is_bc = is_bc_fourcc(fmt);
                if (is_bc) {
                    uint32_t bw  = (w + 3u) >> 2;
                    uint32_t bh  = (h + 3u) >> 2;
                    uint32_t bsz = bc_block_bytes(fmt);
                    if (bw == 0u) bw = 1u;
                    if (bh == 0u) bh = 1u;
                    total    = bw * bh * bsz;
                    pitch    = total;
                    alloc_sz = (total + 15u) & ~15u;
                } else {
                    uint32_t bpp = d3dfmt_bpp(fmt);
                    if (bpp > 0u && w > 0u && h > 0u) {
                        pitch    = (w * (bpp >> 3) + 15u) & ~15u;
                        total    = pitch * h;
                        alloc_sz = total;
                    }
                }
                if (total > 0u) {
                    gbl->lPitch       = (LONG)pitch;
                    gbl->dwBlockSizeX = alloc_sz;
                    gbl->dwBlockSizeY = 1u;
                    gbl->fpVidMem     = (FLATPTR)DDHAL_PLEASEALLOC_BLOCKSIZE;
                    if (i == 0u && pd->lpDDSurfaceDesc) {
                        if (is_bc) {
                            pd->lpDDSurfaceDesc->dwLinearSize = total;
                            pd->lpDDSurfaceDesc->dwFlags =
                                (pd->lpDDSurfaceDesc->dwFlags & ~DDSD_PITCH) | DDSD_LINEARSIZE;
                        } else {
                            pd->lpDDSurfaceDesc->lPitch  = (LONG)pitch;
                            pd->lpDDSurfaceDesc->dwFlags =
                                (pd->lpDDSurfaceDesc->dwFlags & ~DDSD_LINEARSIZE) | DDSD_PITCH;
                        }
                    }
                    continue;
                }
            }
            if (!(pf_flags & DDPF_FOURCC)) continue;
            fcc = gbl->ddpfSurface.dwFourCC;
            if (is_bc_fourcc(fcc)) {
                uint32_t w   = (uint32_t)gbl->wWidth;
                uint32_t h   = (uint32_t)gbl->wHeight;
                uint32_t bw  = (w + 3u) >> 2;
                uint32_t bh  = (h + 3u) >> 2;
                uint32_t bsz = bc_block_bytes(fcc);
                uint32_t total;
                if (bw == 0u) bw = 1u;
                if (bh == 0u) bh = 1u;
                total = bw * bh * bsz;
                gbl->lPitch       = (LONG)total;
                gbl->dwBlockSizeX = (total + 15u) & ~15u;
                gbl->dwBlockSizeY = 1u;
                gbl->fpVidMem     = (FLATPTR)DDHAL_PLEASEALLOC_BLOCKSIZE;
                if (i == 0u && pd->lpDDSurfaceDesc) {
                    pd->lpDDSurfaceDesc->dwLinearSize = total;
                    pd->lpDDSurfaceDesc->dwFlags =
                        (pd->lpDDSurfaceDesc->dwFlags & ~DDSD_PITCH) | DDSD_LINEARSIZE;
                }
                continue;
            }
            if (!is_yuv_fourcc(fcc)) continue;
            {
                uint32_t w = (uint32_t)gbl->wWidth;
                uint32_t h = (uint32_t)gbl->wHeight;
                uint32_t pitch, total;
                if (fcc == FOURCC_YUY2 || fcc == FOURCC_UYVY) {
                    pitch = (w * 2u + 15u) & ~15u;
                    total = pitch * h;
                } else {
                    uint32_t y_pitch = (w + 15u) & ~15u;
                    uint32_t uv_h    = (h + 1u) >> 1;
                    pitch = y_pitch;
                    total = y_pitch * h + (y_pitch >> 1) * uv_h * 2u;
                }
                if (total > 0u) {
                    gbl->lPitch       = (LONG)pitch;
                    gbl->dwBlockSizeX = total;
                    gbl->dwBlockSizeY = 1u;
                    gbl->fpVidMem     = (FLATPTR)DDHAL_PLEASEALLOC_BLOCKSIZE;
                    if (i == 0u && pd->lpDDSurfaceDesc) {
                        pd->lpDDSurfaceDesc->lPitch   = (LONG)pitch;
                        pd->lpDDSurfaceDesc->dwFlags |= DDSD_PITCH;
                    }
                }
            }
        }
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_NOTHANDLED;
}

static DWORD WINAPI WaitForVerticalBlank32(LPDDHAL_WAITFORVERTICALBLANKDATA pd) {
    uint32_t hz = (g_shm && g_shm->monitor_hz >= 50u && g_shm->monitor_hz <= 240u)
                  ? g_shm->monitor_hz : 60u;

    if (pd->dwFlags & DDWAITVB_I_TESTVB) {
        uint32_t pm = get_frame_phase_permille(hz);
        pd->bIsInVB = (pm >= 920u) ? TRUE : FALSE;
    } else if (pd->dwFlags & (DDWAITVB_BLOCKBEGIN | DDWAITVB_BLOCKEND)) {
        if (g_has_qpc && g_qpc_freq.QuadPart > 0) {
            LARGE_INTEGER now;
            uint64_t tpf = (uint64_t)g_qpc_freq.QuadPart / (uint64_t)hz;
            if (tpf > 0ULL) {
                uint64_t dt, cur_frame, target_frame, target_dt;
                QueryPerformanceCounter(&now);
                dt = (uint64_t)(now.QuadPart - g_qpc_base.QuadPart);
                cur_frame = dt / tpf;
                target_frame = (cur_frame < g_last_vb_frame) ? (g_last_vb_frame + 1ULL) : (cur_frame + 1ULL);
                if (target_frame > cur_frame + 2ULL) target_frame = cur_frame + 1ULL;
                target_dt = target_frame * tpf;
                while (dt < target_dt) {
                    uint64_t rem_ticks = target_dt - dt;
                    uint32_t rem_ms = (uint32_t)((rem_ticks * 1000ULL) / (uint64_t)g_qpc_freq.QuadPart);
                    if (rem_ms > 2u) {
                        Sleep((DWORD)(rem_ms - 1u));
                    } else if (rem_ms >= 1u) {
                        Sleep(1);
                    } else {
                        Sleep(0);
                    }
                    QueryPerformanceCounter(&now);
                    dt = (uint64_t)(now.QuadPart - g_qpc_base.QuadPart);
                }
                g_last_vb_frame = dt / tpf;
            }
        } else {
            Sleep((hz >= 70u) ? 13u : 16u);
        }
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI GetScanLine32(LPDDHAL_GETSCANLINEDATA pd) {
    uint32_t hz = (g_shm && g_shm->monitor_hz >= 50u && g_shm->monitor_hz <= 240u)
                  ? g_shm->monitor_hz : 60u;
    uint32_t h  = (g_shm && g_shm->height > 0) ? g_shm->height : 1200u;
    uint32_t pm = get_frame_phase_permille(hz);
    uint32_t total_lines = h + 45u;
    uint32_t line = (pm * total_lines) / 1000u;
    if (line >= h) {
        pd->dwScanLine = h;
        pd->ddRVal = DDERR_VERTICALBLANKINPROGRESS;
    } else {
        pd->dwScanLine = line;
        pd->ddRVal = DD_OK;
    }
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI SetExclusiveMode32(LPDDHAL_SETEXCLUSIVEMODEDATA pd) {
    if (pd->dwEnterExcl) {
        viogpu_dd_ensure_pid_fresh();
    } else if (g_shm) {
        g_shm->front_fp = g_shm->fb_linear;
        viogpu_dd_sync_rect_to_scanout(g_shm->fb_linear, g_shm->stride,
                                       0u, 0u, g_shm->width, g_shm->height);
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI FlipToGDISurface32(LPDDHAL_FLIPTOGDISURFACEDATA pd) {
    if (g_shm) {
        DWORD pid = GetCurrentProcessId();
        uint32_t prev_fp = g_shm->front_fp;
        uint32_t prev_pitch = g_shm->stride;
        int was_3d = (g_shm->scanout_is_3d != 0u) ? 1 : 0;

        /* [P1-19] Read back any presented/dirty VirGL 3D front surface before switching to 2D GDI */
        if (was_3d && pd->lpDD && pd->lpDD->dsList) {
            LPDDRAWI_DDRAWSURFACE_INT node = pd->lpDD->dsList;
            int steps = 0;
            while (node && steps < 256) {
                LPDDRAWI_DDRAWSURFACE_LCL lcl = node->lpLcl;
                if (lcl && lcl->lpGbl && lcl->dwProcessId == pid) {
                    uint32_t fp = (uint32_t)lcl->lpGbl->fpVidMem;
                    if ((prev_fp != 0u && fp == prev_fp) ||
                        (lcl->ddsCaps.dwCaps & DDSCAPS_PRIMARYSURFACE)) {
                        viogpu_d3d_sync_surface(lcl);
                        if (prev_fp != 0u && fp == prev_fp && lcl->lpGbl->lPitch > 0) {
                            prev_pitch = (uint32_t)lcl->lpGbl->lPitch;
                        }
                    }
                }
                node = node->lpLink;
                steps++;
            }
        }

        g_shm->front_fp = g_shm->fb_linear;
        if (was_3d) {
            uint32_t src_fp = (prev_fp != 0u) ? prev_fp : g_shm->fb_linear;
            viogpu_dd_sync_rect_to_scanout(src_fp, prev_pitch,
                                           0u, 0u, g_shm->width, g_shm->height);
        } else {
            vxd_flush_2d(0u, 0u, g_shm->width, g_shm->height);
        }
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

/* [2.1] DirectDraw Palette Creation Callback */
static DWORD WINAPI CreatePalette32(LPDDHAL_CREATEPALETTEDATA pd) {
    if (!pd->lpDDPalette || !(pd->lpDDPalette->dwFlags & DDRAWIPAL_256)) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    viogpu_dd_ensure_pid_fresh();
    viogpu_d3d_on_create_palette(pd->lpDDPalette);
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

/* ============================================================================
 * DirectDraw Surface Callbacks (DDHAL_DDSURFACECALLBACKS)
 * ============================================================================ */
static DWORD WINAPI DestroySurface32(LPDDHAL_DESTROYSURFACEDATA pd) {
    if (pd->lpDDSurface) {
        LPDDRAWI_DDRAWSURFACE_LCL lcl = pd->lpDDSurface;
        if (lcl->ddsCaps.dwCaps & DDSCAPS_EXECUTEBUFFER) {
            return DestroyExecuteBuffer32(pd);
        }
        if (lcl->lpGbl && lcl->lpGbl->fpVidMem != 0) {
            DWORD owner_pid = lcl->dwProcessId ? lcl->dwProcessId : GetCurrentProcessId();
            surf_lock_evict_fp(owner_pid, (uint32_t)lcl->lpGbl->fpVidMem);
        }
        viogpu_d3d_on_destroy_surface(lcl);
        if (lcl->lpGbl && lcl->lpGbl->fpVidMem != 0 && (lcl->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY)) {
            uint32_t fp = (uint32_t)lcl->lpGbl->fpVidMem;
            DWORD cur_pid = GetCurrentProcessId();
            int va_owned = 0;
            if (lcl->dwProcessId == 0u || lcl->dwProcessId == cur_pid) {
                va_owned = exebuf_alloc_remove(cur_pid, fp, ALLOC_KIND_VALLOC);
            } else {
                exebuf_alloc_remove(lcl->dwProcessId, fp, ALLOC_KIND_VALLOC);
            }
            if (va_owned) {
                VirtualFree((LPVOID)(uintptr_t)fp, 0, MEM_RELEASE);
                lcl->lpGbl->fpVidMem = 0;
                pd->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
        }
        if (!(lcl->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY) && lcl->lpGbl) {
            uint32_t fp = (uint32_t)lcl->lpGbl->fpVidMem;
            int is_vol = is_volume_surf(lcl);
            int outside_vram = (fp != 0u && g_shm &&
                                (fp < g_shm->vram_linear ||
                                 fp >= g_shm->vram_linear + g_shm->vram_size) &&
                                fp != g_shm->fb_linear) ? 1 : 0;
            if (is_vol || outside_vram) {
                if (fp != 0u) {
                    DWORD cur_pid = GetCurrentProcessId();
                    int va_owned = 0;

                    if (lcl->dwProcessId == 0u || lcl->dwProcessId == cur_pid) {
                        va_owned = exebuf_alloc_remove(cur_pid, fp, ALLOC_KIND_VALLOC);
                    } else {
                        /* Foreign PID (e.g. DDHELP.EXE reaping a crashed process): remove stale
                         * tracking entry without calling VirtualFree in another process's space! */
                        exebuf_alloc_remove(lcl->dwProcessId, fp, ALLOC_KIND_VALLOC);
                    }

                    if (va_owned) {
                        VirtualFree((LPVOID)(uintptr_t)fp, 0, MEM_RELEASE);
                        lcl->lpGbl->fpVidMem = 0;
                        pd->ddRVal = DD_OK;
                        return DDHAL_DRIVER_HANDLED;
                    }
                    /* Never hand a non-VRAM VirtualAlloc pointer (volume or DX9 VALLOC) to DDRAW's VidMemFree */
                    if ((is_vol || outside_vram) && (!g_shm || outside_vram)) {
                        lcl->lpGbl->fpVidMem = 0;
                        pd->ddRVal = DD_OK;
                        return DDHAL_DRIVER_HANDLED;
                    }
                } else if (is_vol) {
                    pd->ddRVal = DD_OK;
                    return DDHAL_DRIVER_HANDLED;
                }
            }
        }
        if (g_shm && (lcl->ddsCaps.dwCaps & DDSCAPS_PRIMARYSURFACE)) {
            g_shm->front_fp = g_shm->fb_linear;
            spin_lock(&g_lock_state_lock);
            g_shm->lock_refcnt = 0u;
            g_shm->lock_dirty  = 0u;
            spin_unlock(&g_lock_state_lock);
            if (g_shm->scanout_is_3d != 0u) {
                viogpu_dd_sync_rect_to_scanout(g_shm->fb_linear, g_shm->stride,
                                               0u, 0u, g_shm->width, g_shm->height);
            }
        }
    }
    /* Return NOTHANDLED so DDRAW.DLL frees the VIDMEM heap block cleanly! */
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_NOTHANDLED;
}

static DWORD WINAPI Lock32(LPDDHAL_LOCKDATA pd) {
    LPDDRAWI_DDRAWSURFACE_LCL lcl = pd->lpDDSurface;
    LPDDRAWI_DDRAWSURFACE_GBL gbl;
    DWORD cur_pid;
    uint32_t bpp, pitch, base;
    int is_ro;

    if (lcl && (lcl->ddsCaps.dwCaps & DDSCAPS_EXECUTEBUFFER)) {
        return LockExecuteBuffer32(pd);
    }
    if (!lcl || !lcl->lpGbl || lcl->lpGbl->fpVidMem == 0) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    cur_pid = GetCurrentProcessId();
    if (lookup_cached_vxd_handle(cur_pid, NULL) == INVALID_HANDLE_VALUE) {
        viogpu_dd_ensure_pid_fresh();
    }
    viogpu_d3d_sync_surface(lcl);
    gbl   = lcl->lpGbl;
    bpp   = surf_bpp(lcl);
    pitch = (uint32_t)gbl->lPitch;
    base  = (uint32_t)gbl->fpVidMem;
    is_ro = (pd->dwFlags & DDLOCK_READONLY) ? 1 : 0;

    /* [DX8 + Track 5 P2-5] 3D Volume Texture full & sub-volume box Lock */
    if (is_volume_surf(lcl)) {
        uint32_t slice_pitch = (uint32_t)gbl->dwBlockSizeY;
        uint32_t row_pitch   = pitch;
        int has_box = 0;
        RECT box_rc;
        uint32_t z0 = 0u, z1 = 0u;
        box_rc.left = box_rc.top = box_rc.right = box_rc.bottom = 0;
        if (pd->bHasRect) {
            /* Microsoft DX8.1 DDK sub-volume lock encoding in pd->rArea:
             *   left   = low  16 bits of rArea.left
             *   front  = high 16 bits of rArea.left
             *   right  = low  16 bits of rArea.right
             *   back   = high 16 bits of rArea.right
             *   top    = rArea.top
             *   bottom = rArea.bottom */
            uint32_t left   = (uint32_t)pd->rArea.left & 0xFFFFu;
            uint32_t front  = ((uint32_t)pd->rArea.left >> 16) & 0xFFFFu;
            uint32_t right  = (uint32_t)pd->rArea.right & 0xFFFFu;
            uint32_t back   = ((uint32_t)pd->rArea.right >> 16) & 0xFFFFu;
            uint32_t top    = (pd->rArea.top > 0) ? (uint32_t)pd->rArea.top : 0u;
            uint32_t bottom = (pd->rArea.bottom > 0) ? (uint32_t)pd->rArea.bottom : 0u;
            DWORD dxt_fcc   = surf_dxt_fourcc(lcl);
            uint32_t off;
            if (dxt_fcc != 0u) {
                uint32_t blk_sz = bc_block_bytes(dxt_fcc);
                if (row_pitch == 0u) {
                    uint32_t bw = ((uint32_t)gbl->wWidth + 3u) >> 2;
                    if (bw == 0u) bw = 1u;
                    row_pitch = bw * blk_sz;
                }
                if (slice_pitch == 0u) {
                    uint32_t bh = ((uint32_t)gbl->wHeight + 3u) >> 2;
                    if (bh == 0u) bh = 1u;
                    slice_pitch = row_pitch * bh;
                }
                off = front * slice_pitch + (top >> 2) * row_pitch + (left >> 2) * blk_sz;
            } else {
                uint32_t bpp_bytes = bpp >> 3;
                if (bpp_bytes == 0u) bpp_bytes = 1u;
                if (row_pitch == 0u) row_pitch = (uint32_t)gbl->wWidth * bpp_bytes;
                if (slice_pitch == 0u) slice_pitch = row_pitch * (uint32_t)gbl->wHeight;
                off = front * slice_pitch + top * row_pitch + left * bpp_bytes;
            }
            pd->lpSurfData = (LPVOID)(uintptr_t)(base + off);
            if (right > left && bottom > top && back > front) {
                has_box       = 1;
                box_rc.left   = (LONG)left;
                box_rc.top    = (LONG)top;
                box_rc.right  = (LONG)right;
                box_rc.bottom = (LONG)bottom;
                z0            = front;
                z1            = back;
            }
        } else {
            pd->lpSurfData = (LPVOID)(uintptr_t)base;
        }
        (void)surf_lock_record(cur_pid, base, is_ro, 1, has_box,
                               has_box ? &box_rc : NULL, z0, z1);
        if (!is_ro) {
            viogpu_d3d_on_surface_modified_rect(lcl, has_box ? &box_rc : NULL, z0, z1);
        }
        if (g_shm) g_shm->lock_count++;
        pd->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    {
        int has_2d_rect = 0;
        RECT dirty_rc;
        dirty_rc.left = dirty_rc.top = dirty_rc.right = dirty_rc.bottom = 0;

        if (pd->bHasRect) {
            if (bpp == 0u) {
                /* [P0-7 + 2.9 + Track 1 P0-11] DDPF_FOURCC: DXT1/3/5 block-row or YUV FourCC offset */
                DWORD fourcc = (lcl_has_pf(lcl) &&
                                (gbl->ddpfSurface.dwFlags & (DDPF_FOURCC | DDPF_D3DFORMAT)))
                               ? gbl->ddpfSurface.dwFourCC : 0u;
                if (is_bc_fourcc(fourcc)) {
                    uint32_t w = (uint32_t)gbl->wWidth;
                    uint32_t bw = (w + 3u) >> 2;
                    uint32_t blk_sz = bc_block_bytes(fourcc);
                    uint32_t top  = (pd->rArea.top  > 0) ? (uint32_t)pd->rArea.top  : 0u;
                    uint32_t left = (pd->rArea.left > 0) ? (uint32_t)pd->rArea.left : 0u;
                    uint32_t off;
                    if (bw == 0u) bw = 1u;
                    off = (top >> 2) * bw * blk_sz + (left >> 2) * blk_sz;
                    pd->lpSurfData = (LPVOID)(uintptr_t)(base + off);
                } else if (fourcc == FOURCC_YUY2 || fourcc == FOURCC_UYVY) {
                    uint32_t top  = (pd->rArea.top  > 0) ? (uint32_t)pd->rArea.top  : 0u;
                    uint32_t left = (pd->rArea.left > 0) ? (uint32_t)pd->rArea.left : 0u;
                    uint32_t p    = (pitch != 0u) ? pitch : ((uint32_t)gbl->wWidth * 2u);
                    uint32_t off  = top * p + (left & ~1u) * 2u;
                    pd->lpSurfData = (LPVOID)(uintptr_t)(base + off);
                } else if (is_yuv_planar(fourcc)) {
                    uint32_t top  = (pd->rArea.top  > 0) ? (uint32_t)pd->rArea.top  : 0u;
                    uint32_t left = (pd->rArea.left > 0) ? (uint32_t)pd->rArea.left : 0u;
                    uint32_t p    = (pitch != 0u) ? pitch : (uint32_t)gbl->wWidth;
                    uint32_t off  = top * p + left;
                    pd->lpSurfData = (LPVOID)(uintptr_t)(base + off);
                } else {
                    return DDHAL_DRIVER_NOTHANDLED;
                }
            } else {
                uint32_t bpp_bytes = bpp >> 3;
                uint32_t top  = (pd->rArea.top  > 0) ? (uint32_t)pd->rArea.top  : 0u;
                uint32_t left = (pd->rArea.left > 0) ? (uint32_t)pd->rArea.left : 0u;
                if (bpp_bytes == 0u) bpp_bytes = 1u;
                pd->lpSurfData = (LPVOID)(uintptr_t)(base + top * pitch + left * bpp_bytes);
            }
            if (pd->rArea.right > pd->rArea.left && pd->rArea.bottom > pd->rArea.top) {
                LONG dl = (pd->rArea.left > 0) ? pd->rArea.left : 0;
                LONG dt = (pd->rArea.top  > 0) ? pd->rArea.top  : 0;
                if (pd->rArea.right > dl && pd->rArea.bottom > dt) {
                    has_2d_rect     = 1;
                    dirty_rc.left   = dl;
                    dirty_rc.top    = dt;
                    dirty_rc.right  = pd->rArea.right;
                    dirty_rc.bottom = pd->rArea.bottom;
                }
            }
            if (g_shm && is_front_surface(lcl)) {
                spin_lock(&g_lock_state_lock);
                g_shm->lock_refcnt++;
                if (!is_ro) {
                    uint32_t x0 = (pd->rArea.left   > 0) ? (uint32_t)pd->rArea.left   : 0u;
                    uint32_t y0 = (pd->rArea.top    > 0) ? (uint32_t)pd->rArea.top    : 0u;
                    uint32_t x1 = (pd->rArea.right  > 0) ? (uint32_t)pd->rArea.right  : 0u;
                    uint32_t y1 = (pd->rArea.bottom > 0) ? (uint32_t)pd->rArea.bottom : 0u;
                    if (!g_shm->lock_dirty) {
                        g_shm->lock_x0 = x0; g_shm->lock_y0 = y0;
                        g_shm->lock_x1 = x1; g_shm->lock_y1 = y1;
                        g_shm->lock_dirty = 1u;
                    } else {
                        if (x0 < g_shm->lock_x0) g_shm->lock_x0 = x0;
                        if (y0 < g_shm->lock_y0) g_shm->lock_y0 = y0;
                        if (x1 > g_shm->lock_x1) g_shm->lock_x1 = x1;
                        if (y1 > g_shm->lock_y1) g_shm->lock_y1 = y1;
                    }
                }
                spin_unlock(&g_lock_state_lock);
            }
        } else {
            pd->lpSurfData = (LPVOID)(uintptr_t)base;
            if (g_shm && is_front_surface(lcl)) {
                spin_lock(&g_lock_state_lock);
                g_shm->lock_refcnt++;
                if (!is_ro) {
                    g_shm->lock_x0 = 0u;
                    g_shm->lock_y0 = 0u;
                    g_shm->lock_x1 = g_shm->width;
                    g_shm->lock_y1 = g_shm->height;
                    g_shm->lock_dirty = 1u;
                }
                spin_unlock(&g_lock_state_lock);
            }
        }

        (void)surf_lock_record(cur_pid, base, is_ro, 0, has_2d_rect,
                               has_2d_rect ? &dirty_rc : NULL, 0u, 0u);
        if (!is_ro) {
            viogpu_d3d_on_surface_modified_rect(lcl, has_2d_rect ? &dirty_rc : NULL, 0u, 0u);
        }
    }

    if (g_shm) g_shm->lock_count++;
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI Unlock32(LPDDHAL_UNLOCKDATA pd) {
    LPDDRAWI_DDRAWSURFACE_LCL lcl = pd->lpDDSurface;
    if (lcl && (lcl->ddsCaps.dwCaps & DDSCAPS_EXECUTEBUFFER)) {
        return UnlockExecuteBuffer32(pd);
    }
    if (lcl) {
        DWORD cur_pid = GetCurrentProcessId();
        uint32_t fp = (lcl->lpGbl) ? (uint32_t)lcl->lpGbl->fpVidMem : 0u;
        int was_ro = 0, has_rect = 0;
        RECT rc;
        uint32_t z0 = 0u, z1 = 0u;
        rc.left = rc.top = rc.right = rc.bottom = 0;

        if (fp != 0u && surf_lock_consume(cur_pid, fp, &was_ro, &has_rect, &rc, &z0, &z1)) {
            if (!was_ro) {
                viogpu_d3d_on_surface_modified_rect(lcl, has_rect ? &rc : NULL, z0, z1);
            }
        } else {
            /* Conservative fallback if Unlock32 had no tracked Lock32 record */
            viogpu_d3d_on_surface_modified_rect(lcl, NULL, 0u, 0u);
        }
        if (is_volume_surf(lcl)) {
            pd->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
    }
    /* [P2-1] Flush & clear lock_dirty only when lock_refcnt drops to 0 */
    if (g_shm && lcl && lcl->lpGbl && is_front_surface(lcl)) {
        uint32_t x0 = 0u, y0 = 0u, x1 = 0u, y1 = 0u;
        int do_flush = 0;
        spin_lock(&g_lock_state_lock);
        if (g_shm->lock_refcnt > 0u) {
            g_shm->lock_refcnt--;
        }
        if (g_shm->lock_refcnt == 0u && g_shm->lock_dirty) {
            x0 = g_shm->lock_x0;
            y0 = g_shm->lock_y0;
            x1 = g_shm->lock_x1;
            y1 = g_shm->lock_y1;
            g_shm->lock_dirty = 0u;
            do_flush = 1;
        }
        spin_unlock(&g_lock_state_lock);
        if (do_flush && x1 > x0 && y1 > y0) {
            viogpu_dd_sync_rect_to_scanout((uint32_t)lcl->lpGbl->fpVidMem,
                                           (uint32_t)lcl->lpGbl->lPitch,
                                           x0, y0, x1 - x0, y1 - y0);
        }
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

/* [2.9] Overlap-safe 2D byte-plane copier for planar YUV -> YUV copy */
static void copy_plane_2d(uint8_t *dst_base, uint32_t dpitch,
                          const uint8_t *src_base, uint32_t spitch,
                          uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                          uint32_t w, uint32_t h, int same_buf) {
    uint32_t y;
    if (w == 0u || h == 0u) return;
    if (same_buf && dy > sy) {
        for (y = h; y > 0u; y--) {
            uint32_t row = y - 1u;
            copy_bytes_fast(dst_base + (dy + row) * dpitch + dx,
                            src_base + (sy + row) * spitch + sx, w);
        }
    } else if (same_buf && dy == sy && dx > sx) {
        for (y = 0u; y < h; y++) {
            copy_bytes_rev(dst_base + (dy + y) * dpitch + dx,
                           src_base + (sy + y) * spitch + sx, w);
        }
    } else {
        for (y = 0u; y < h; y++) {
            copy_bytes_fast(dst_base + (dy + y) * dpitch + dx,
                            src_base + (sy + y) * spitch + sx, w);
        }
    }
}

#ifndef DDBLT_DEPTHFILL
#define DDBLT_DEPTHFILL 0x02000000UL
#endif

/* [2.9] Same-FourCC YUV -> YUV 1:1 copy (DDCAPS2_COPYFOURCC) & packed YUV colorfill */
static __attribute__((noinline)) DWORD blt_copy_yuv_same(
    LPDDHAL_BLTDATA pd, LPDDRAWI_DDRAWSURFACE_LCL dstLcl, DWORD fcc,
    int orig_dx, int orig_dy, int orig_dw, int orig_dh,
    int cdx0, int cdy0, int cdw, int cdh)
{
    LPDDRAWI_DDRAWSURFACE_LCL srcLcl = pd->lpDDSrcSurface;
    LPDDRAWI_DDRAWSURFACE_GBL dstGbl = dstLcl->lpGbl;
    LPDDRAWI_DDRAWSURFACE_GBL srcGbl;
    DWORD flags = pd->dwFlags;
    DWORD ddfx  = (flags & DDBLT_DDFX) ? pd->bltFX.dwDDFX : 0u;
    int64_t sw64, sh64;
    int orig_sx, orig_sy;
    int srcW, srcH, clip_l, clip_t, sx, sy, same_buf;

    /* Packed 4:2:2 YUY2 / UYVY DDBLT_COLORFILL (matches DX7/DX8 ATI r200 behavior) */
    if ((flags & DDBLT_COLORFILL) && (fcc == FOURCC_YUY2 || fcc == FOURCC_UYVY) &&
        !(flags & (DDBLT_KEYDEST | DDBLT_KEYDESTOVERRIDE))) {
        uint32_t dpitch = (dstGbl->lPitch > 0) ? (uint32_t)dstGbl->lPitch : ((uint32_t)dstGbl->wWidth * 2u);
        uint8_t *dst_base = (uint8_t *)(uintptr_t)dstGbl->fpVidMem;
        uint32_t color = (uint32_t)pd->bltFX.dwFillColor;
        int y;
        for (y = 0; y < cdh; y++) {
            uint8_t *d = dst_base + (uint32_t)(cdy0 + y) * dpitch + (uint32_t)cdx0 * 2u;
            if (((cdx0 | cdw) & 1) == 0) {
                fill_dwords(d, color, (uint32_t)cdw >> 1);
            } else {
                fill_words(d, (uint16_t)color, (uint32_t)cdw);
            }
        }
        if (g_shm) g_shm->blt_count++;
        {
            RECT dirty_rc;
            dirty_rc.left   = cdx0;
            dirty_rc.top    = cdy0;
            dirty_rc.right  = cdx0 + cdw;
            dirty_rc.bottom = cdy0 + cdh;
            viogpu_d3d_on_surface_modified_rect(dstLcl, &dirty_rc, 0u, 0u);
        }
        pd->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    if (!srcLcl || !srcLcl->lpGbl || srcLcl->lpGbl->fpVidMem == 0) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (surf_yuv_fourcc(srcLcl) != fcc) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (flags & (DDBLT_COLORFILL | DDBLT_KEYSRC | DDBLT_KEYSRCOVERRIDE |
                 DDBLT_KEYDEST | DDBLT_KEYDESTOVERRIDE |
                 DDBLT_ALPHADEST | DDBLT_ALPHASRC | DDBLT_ALPHAEDGEBLEND)) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if ((flags & DDBLT_ROP) && pd->bltFX.dwROP != SRCCOPY) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (ddfx & ~(DDBLTFX_NOTEARING | DDBLTFX_ARITHSTRETCHY)) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }

    srcGbl = srcLcl->lpGbl;
    srcW   = (int)srcGbl->wWidth;
    srcH   = (int)srcGbl->wHeight;
    if (pd->rSrc.right == pd->rSrc.left || pd->rSrc.bottom == pd->rSrc.top) {
        pd->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    if (pd->rSrc.right < pd->rSrc.left || pd->rSrc.bottom < pd->rSrc.top) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }
    sw64 = (int64_t)pd->rSrc.right  - (int64_t)pd->rSrc.left;
    sh64 = (int64_t)pd->rSrc.bottom - (int64_t)pd->rSrc.top;
    if (sw64 != (int64_t)orig_dw || sh64 != (int64_t)orig_dh) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }
    orig_sx = (int)pd->rSrc.left;
    orig_sy = (int)pd->rSrc.top;
    if (orig_sx >= srcW || orig_sy >= srcH ||
        pd->rSrc.right <= 0 || pd->rSrc.bottom <= 0) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }

    clip_l = cdx0 - orig_dx;
    clip_t = cdy0 - orig_dy;
    sx = orig_sx + clip_l;
    sy = orig_sy + clip_t;
    if (sx < 0) { int d = -sx; sx = 0; cdx0 += d; cdw -= d; }
    if (sy < 0) { int d = -sy; sy = 0; cdy0 += d; cdh -= d; }
    if (sx + cdw > srcW) cdw = srcW - sx;
    if (sy + cdh > srcH) cdh = srcH - sy;
    if (cdw <= 0 || cdh <= 0) {
        pd->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    same_buf = (dstGbl->fpVidMem == srcGbl->fpVidMem) ? 1 : 0;

    if (fcc == FOURCC_YUY2 || fcc == FOURCC_UYVY) {
        uint32_t dpitch = (dstGbl->lPitch > 0) ? (uint32_t)dstGbl->lPitch : ((uint32_t)dstGbl->wWidth * 2u);
        uint32_t spitch = (srcGbl->lPitch > 0) ? (uint32_t)srcGbl->lPitch : ((uint32_t)srcGbl->wWidth * 2u);
        uint8_t *dst_base = (uint8_t *)(uintptr_t)dstGbl->fpVidMem;
        const uint8_t *src_base = (const uint8_t *)(uintptr_t)srcGbl->fpVidMem;
        int y;
        /* [P1-2] Packed 4:2:2 requires even x-origin and even width so U/V macropixel parity is preserved */
        if (((cdx0 | sx | cdw) & 1) != 0) {
            viogpu_d3d_on_surface_modified(dstLcl);
            return DDHAL_DRIVER_NOTHANDLED;
        }
        if (same_buf && cdy0 > sy) {
            for (y = cdh - 1; y >= 0; y--) {
                uint8_t *d = dst_base + (uint32_t)(cdy0 + y) * dpitch + (uint32_t)cdx0 * 2u;
                const uint8_t *s = src_base + (uint32_t)(sy + y) * spitch + (uint32_t)sx * 2u;
                copy_dwords(d, s, (uint32_t)cdw >> 1);
            }
        } else if (same_buf && cdy0 == sy && cdx0 > sx) {
            for (y = 0; y < cdh; y++) {
                uint8_t *d = dst_base + (uint32_t)(cdy0 + y) * dpitch + (uint32_t)cdx0 * 2u;
                const uint8_t *s = src_base + (uint32_t)(sy + y) * spitch + (uint32_t)sx * 2u;
                copy_dwords_rev(d, s, (uint32_t)cdw >> 1);
            }
        } else {
            for (y = 0; y < cdh; y++) {
                uint8_t *d = dst_base + (uint32_t)(cdy0 + y) * dpitch + (uint32_t)cdx0 * 2u;
                const uint8_t *s = src_base + (uint32_t)(sy + y) * spitch + (uint32_t)sx * 2u;
                copy_dwords(d, s, (uint32_t)cdw >> 1);
            }
        }
    } else {
        /* Planar YV12 / I420 / IYUV: copy Y plane + plane 1 + plane 2 */
        uint32_t dst_y_pitch  = (dstGbl->lPitch > 0) ? (uint32_t)dstGbl->lPitch : (uint32_t)dstGbl->wWidth;
        uint32_t src_y_pitch  = (srcGbl->lPitch > 0) ? (uint32_t)srcGbl->lPitch : (uint32_t)srcGbl->wWidth;
        uint32_t dst_uv_pitch = dst_y_pitch >> 1;
        uint32_t src_uv_pitch = src_y_pitch >> 1;
        uint32_t dst_h        = (uint32_t)dstGbl->wHeight;
        uint32_t src_h        = (uint32_t)srcGbl->wHeight;
        uint32_t dst_uv_h     = (dst_h + 1u) >> 1;
        uint32_t src_uv_h     = (src_h + 1u) >> 1;
        uint8_t *dst_y        = (uint8_t *)(uintptr_t)dstGbl->fpVidMem;
        const uint8_t *src_y  = (const uint8_t *)(uintptr_t)srcGbl->fpVidMem;
        uint8_t *dst_p1       = dst_y + dst_y_pitch * dst_h;
        const uint8_t *src_p1 = src_y + src_y_pitch * src_h;
        uint8_t *dst_p2       = dst_p1 + dst_uv_pitch * dst_uv_h;
        const uint8_t *src_p2 = src_p1 + src_uv_pitch * src_uv_h;
        uint32_t uv_dx        = (uint32_t)cdx0 >> 1;
        uint32_t uv_dy        = (uint32_t)cdy0 >> 1;
        uint32_t uv_sx        = (uint32_t)sx >> 1;
        uint32_t uv_sy        = (uint32_t)sy >> 1;
        uint32_t uv_w         = (((uint32_t)(cdx0 + cdw) + 1u) >> 1) - uv_dx;
        uint32_t uv_h         = (((uint32_t)(cdy0 + cdh) + 1u) >> 1) - uv_dy;
        uint32_t max_dw_uv    = ((uint32_t)dstGbl->wWidth + 1u) >> 1;
        uint32_t max_sw_uv    = ((uint32_t)srcGbl->wWidth + 1u) >> 1;

        if (dst_uv_pitch == 0u || src_uv_pitch == 0u) {
            viogpu_d3d_on_surface_modified(dstLcl);
            return DDHAL_DRIVER_NOTHANDLED;
        }
        if (max_dw_uv > dst_uv_pitch) max_dw_uv = dst_uv_pitch;
        if (max_sw_uv > src_uv_pitch) max_sw_uv = src_uv_pitch;
        if (uv_dx + uv_w > max_dw_uv) uv_w = (max_dw_uv > uv_dx) ? (max_dw_uv - uv_dx) : 0u;
        if (uv_sx + uv_w > max_sw_uv) uv_w = (max_sw_uv > uv_sx) ? (max_sw_uv - uv_sx) : 0u;
        if (uv_dy + uv_h > dst_uv_h)  uv_h = (dst_uv_h  > uv_dy) ? (dst_uv_h  - uv_dy) : 0u;
        if (uv_sy + uv_h > src_uv_h)  uv_h = (src_uv_h  > uv_sy) ? (src_uv_h  - uv_sy) : 0u;

        copy_plane_2d(dst_y,  dst_y_pitch,  src_y,  src_y_pitch,
                      (uint32_t)cdx0, (uint32_t)cdy0, (uint32_t)sx, (uint32_t)sy,
                      (uint32_t)cdw, (uint32_t)cdh, same_buf);
        copy_plane_2d(dst_p1, dst_uv_pitch, src_p1, src_uv_pitch,
                      uv_dx, uv_dy, uv_sx, uv_sy, uv_w, uv_h, same_buf);
        copy_plane_2d(dst_p2, dst_uv_pitch, src_p2, src_uv_pitch,
                      uv_dx, uv_dy, uv_sx, uv_sy, uv_w, uv_h, same_buf);
    }

    if (g_shm) g_shm->blt_count++;
    {
        RECT dirty_rc;
        dirty_rc.left   = cdx0;
        dirty_rc.top    = cdy0;
        dirty_rc.right  = cdx0 + cdw;
        dirty_rc.bottom = cdy0 + cdh;
        viogpu_d3d_on_surface_modified_rect(dstLcl, &dirty_rc, 0u, 0u);
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

/* [2.9] Fast Integer BT.601 YUV -> RGB Blt (DDCAPS_BLTFOURCC)
 * Supports YUY2/UYVY/YV12/I420/IYUV (VIDMEM or SYSMEM) -> 32-bpp XRGB8888/ARGB8888 or 16-bpp RGB565,
 * with 1:1 fast path, 16.16 fixed-point stretch/shrink, mirror X/Y, sub-rect clipping, and dest colorkey. */
static __attribute__((noinline)) DWORD blt_yuv_to_rgb(
    LPDDHAL_BLTDATA pd, LPDDRAWI_DDRAWSURFACE_LCL dstLcl,
    LPDDRAWI_DDRAWSURFACE_LCL srcLcl, DWORD src_fcc,
    int orig_dx, int orig_dy, int orig_dw, int orig_dh,
    int cdx0, int cdy0, int cdw, int cdh)
{
    LPDDRAWI_DDRAWSURFACE_GBL dstGbl = dstLcl->lpGbl;
    LPDDRAWI_DDRAWSURFACE_GBL srcGbl = srcLcl->lpGbl;
    DWORD flags = pd->dwFlags;
    DWORD ddfx  = (flags & DDBLT_DDFX) ? pd->bltFX.dwDDFX : 0u;
    BOOL use_dkey = ((flags & (DDBLT_KEYDEST | DDBLT_KEYDESTOVERRIDE)) != 0);
    BOOL mir_x = ((ddfx & DDBLTFX_MIRRORLEFTRIGHT) != 0);
    BOOL mir_y = ((ddfx & DDBLTFX_MIRRORUPDOWN) != 0);
    surf_pf_t dpf;
    int is_dst_32 = 0, is_dst_565 = 0;
    uint32_t dck_lo = 0u, dck_hi = 0u;
    int64_t sw64, sh64;
    int orig_sx, orig_sy, orig_sw, orig_sh;
    int srcW, srcH, clip_l, clip_t, clip_b, is_1to1;
    uint32_t dpitch, bpp_bytes;
    uint8_t *dst_base;
    const uint8_t *src_base;

    if (dstGbl->fpVidMem == srcGbl->fpVidMem) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (flags & (DDBLT_KEYSRC | DDBLT_KEYSRCOVERRIDE)) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (ddfx & ~(DDBLTFX_MIRRORLEFTRIGHT | DDBLTFX_MIRRORUPDOWN |
                 DDBLTFX_NOTEARING | DDBLTFX_ARITHSTRETCHY)) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }

    get_surf_pf(dstLcl, &dpf);
    if ((dpf.flags & DDPF_RGB) &&
        !(dpf.flags & (DDPF_PALETTEINDEXED8 | DDPF_BUMPDUDV | DDPF_LUMINANCE | DDPF_FOURCC))) {
        if (dpf.bpp == 32u &&
            dpf.rm == 0x00FF0000u && dpf.gm == 0x0000FF00u && dpf.bm == 0x000000FFu &&
            (!(dpf.flags & DDPF_ALPHAPIXELS) || dpf.am == 0xFF000000u)) {
            is_dst_32 = 1;
        } else if (dpf.bpp == 16u && !(dpf.flags & DDPF_ALPHAPIXELS) &&
                   dpf.rm == 0x0000F800u && dpf.gm == 0x000007E0u && dpf.bm == 0x0000001Fu) {
            is_dst_565 = 1;
        }
    }
    if (!is_dst_32 && !is_dst_565) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }

    srcW = (int)srcGbl->wWidth;
    srcH = (int)srcGbl->wHeight;
    if (srcW <= 0 || srcH <= 0) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (pd->rSrc.right == pd->rSrc.left || pd->rSrc.bottom == pd->rSrc.top) {
        pd->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    if (pd->rSrc.right < pd->rSrc.left || pd->rSrc.bottom < pd->rSrc.top) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }
    sw64 = (int64_t)pd->rSrc.right  - (int64_t)pd->rSrc.left;
    sh64 = (int64_t)pd->rSrc.bottom - (int64_t)pd->rSrc.top;
    if (sw64 > 0x7FFFFFFFLL || sh64 > 0x7FFFFFFFLL) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }
    orig_sx = (int)pd->rSrc.left;
    orig_sy = (int)pd->rSrc.top;
    orig_sw = (int)sw64;
    orig_sh = (int)sh64;
    if (orig_sx < 0 || orig_sy < 0 ||
        orig_sx + orig_sw > srcW || orig_sy + orig_sh > srcH) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }

    if (use_dkey) {
        uint32_t mask = is_dst_32 ? 0x00FFFFFFu : 0xFFFFu;
        if (flags & DDBLT_KEYDESTOVERRIDE) {
            dck_lo = (uint32_t)pd->bltFX.ddckDestColorkey.dwColorSpaceLowValue  & mask;
            dck_hi = (uint32_t)pd->bltFX.ddckDestColorkey.dwColorSpaceHighValue & mask;
        } else {
            dck_lo = (uint32_t)dstLcl->ddckCKDestBlt.dwColorSpaceLowValue  & mask;
            dck_hi = (uint32_t)dstLcl->ddckCKDestBlt.dwColorSpaceHighValue & mask;
        }
    }

    dpitch    = (uint32_t)dstGbl->lPitch;
    bpp_bytes = is_dst_32 ? 4u : 2u;
    dst_base  = (uint8_t *)(uintptr_t)dstGbl->fpVidMem;
    src_base  = (const uint8_t *)(uintptr_t)srcGbl->fpVidMem;
    clip_l    = cdx0 - orig_dx;
    clip_t    = cdy0 - orig_dy;
    clip_b    = (int)pd->rDest.bottom - (cdy0 + cdh);
    is_1to1   = (orig_sw == orig_dw && orig_sh == orig_dh) ? 1 : 0;

    if (src_fcc == FOURCC_YUY2 || src_fcc == FOURCC_UYVY) {
        uint32_t spitch = (srcGbl->lPitch > 0) ? (uint32_t)srcGbl->lPitch : ((uint32_t)srcW * 2u);
        int is_yuy2 = (src_fcc == FOURCC_YUY2) ? 1 : 0;
        int sx_fast = orig_sx + clip_l;
        int sy_fast = orig_sy + (mir_y ? clip_b : clip_t);
        int y, x;

        if (is_1to1 && !mir_x && !use_dkey && ((sx_fast & 1) == 0) && ((cdw & 1) == 0)) {
            for (y = 0; y < cdh; y++) {
                int iy = sy_fast + (mir_y ? (cdh - 1 - y) : y);
                const uint8_t *mp = src_base + (uint32_t)iy * spitch + (uint32_t)sx_fast * 2u;
                uint8_t *db = dst_base + (uint32_t)(cdy0 + y) * dpitch + (uint32_t)cdx0 * bpp_bytes;
                if (is_dst_32) {
                    uint32_t *dr = (uint32_t *)db;
                    if (is_yuy2) {
                        for (x = 0; x < cdw; x += 2, mp += 4) {
                            yuv_pair_to_xrgb32(dr + x, mp[0], mp[2], mp[1], mp[3]);
                        }
                    } else {
                        for (x = 0; x < cdw; x += 2, mp += 4) {
                            yuv_pair_to_xrgb32(dr + x, mp[1], mp[3], mp[0], mp[2]);
                        }
                    }
                } else {
                    uint16_t *dr = (uint16_t *)db;
                    if (is_yuy2) {
                        for (x = 0; x < cdw; x += 2, mp += 4) {
                            yuv_pair_to_rgb565(dr + x, mp[0], mp[2], mp[1], mp[3]);
                        }
                    } else {
                        for (x = 0; x < cdw; x += 2, mp += 4) {
                            yuv_pair_to_rgb565(dr + x, mp[1], mp[3], mp[0], mp[2]);
                        }
                    }
                }
            }
        } else {
            uint32_t x_step   = (uint32_t)(((uint64_t)(uint32_t)orig_sw << 16) / (uint32_t)orig_dw);
            uint32_t y_step   = (uint32_t)(((uint64_t)(uint32_t)orig_sh << 16) / (uint32_t)orig_dh);
            uint32_t fx_start = (uint32_t)((uint64_t)(uint32_t)clip_l * (uint64_t)x_step);
            uint32_t fy       = (uint32_t)((uint64_t)(uint32_t)clip_t * (uint64_t)y_step);
            for (y = 0; y < cdh; y++) {
                uint32_t off_y = fy >> 16;
                const uint8_t *sr;
                uint8_t *db;
                uint32_t fx = fx_start;
                if (off_y >= (uint32_t)orig_sh) off_y = (uint32_t)(orig_sh - 1);
                if (mir_y) off_y = (uint32_t)(orig_sh - 1) - off_y;
                sr = src_base + (uint32_t)(orig_sy + (int)off_y) * spitch;
                db = dst_base + (uint32_t)(cdy0 + y) * dpitch + (uint32_t)cdx0 * bpp_bytes;
                if (is_dst_32) {
                    uint32_t *dr = (uint32_t *)db;
                    for (x = 0; x < cdw; x++) {
                        uint32_t off_x = fx >> 16;
                        uint32_t ix;
                        const uint8_t *mp;
                        uint8_t yv, uv, vv;
                        if (off_x >= (uint32_t)orig_sw) off_x = (uint32_t)(orig_sw - 1);
                        if (mir_x) off_x = (uint32_t)(orig_sw - 1) - off_x;
                        ix = (uint32_t)(orig_sx + (int)off_x);
                        mp = sr + ((ix & ~1u) << 1);
                        if (is_yuy2) { yv = (ix & 1u) ? mp[2] : mp[0]; uv = mp[1]; vv = mp[3]; }
                        else         { yv = (ix & 1u) ? mp[3] : mp[1]; uv = mp[0]; vv = mp[2]; }
                        if (!use_dkey || ((dr[x] & 0x00FFFFFFu) >= dck_lo && (dr[x] & 0x00FFFFFFu) <= dck_hi)) {
                            dr[x] = yuv_to_xrgb32(yv, uv, vv);
                        }
                        fx += x_step;
                    }
                } else {
                    uint16_t *dr = (uint16_t *)db;
                    for (x = 0; x < cdw; x++) {
                        uint32_t off_x = fx >> 16;
                        uint32_t ix;
                        const uint8_t *mp;
                        uint8_t yv, uv, vv;
                        if (off_x >= (uint32_t)orig_sw) off_x = (uint32_t)(orig_sw - 1);
                        if (mir_x) off_x = (uint32_t)(orig_sw - 1) - off_x;
                        ix = (uint32_t)(orig_sx + (int)off_x);
                        mp = sr + ((ix & ~1u) << 1);
                        if (is_yuy2) { yv = (ix & 1u) ? mp[2] : mp[0]; uv = mp[1]; vv = mp[3]; }
                        else         { yv = (ix & 1u) ? mp[3] : mp[1]; uv = mp[0]; vv = mp[2]; }
                        if (!use_dkey || ((uint32_t)dr[x] >= dck_lo && (uint32_t)dr[x] <= dck_hi)) {
                            dr[x] = yuv_to_rgb565(yv, uv, vv);
                        }
                        fx += x_step;
                    }
                }
                fy += y_step;
            }
        }
    } else {
        /* Planar YV12 (Y, V, U) and I420 / IYUV (Y, U, V) */
        uint32_t y_pitch  = (srcGbl->lPitch > 0) ? (uint32_t)srcGbl->lPitch : (uint32_t)srcW;
        uint32_t uv_pitch = y_pitch >> 1;
        uint32_t uv_h     = ((uint32_t)srcH + 1u) >> 1;
        const uint8_t *y_plane = src_base;
        const uint8_t *p1      = y_plane + y_pitch * (uint32_t)srcH;
        const uint8_t *p2      = p1 + uv_pitch * uv_h;
        const uint8_t *u_plane = (src_fcc == FOURCC_YV12) ? p2 : p1;
        const uint8_t *v_plane = (src_fcc == FOURCC_YV12) ? p1 : p2;
        int sx_fast = orig_sx + clip_l;
        int sy_fast = orig_sy + (mir_y ? clip_b : clip_t);
        int y, x;

        if (uv_pitch == 0u) {
            viogpu_d3d_on_surface_modified(dstLcl);
            return DDHAL_DRIVER_NOTHANDLED;
        }

        if (is_1to1 && !mir_x && !use_dkey && ((sx_fast & 1) == 0) && ((cdw & 1) == 0)) {
            for (y = 0; y < cdh; y++) {
                int iy = sy_fast + (mir_y ? (cdh - 1 - y) : y);
                const uint8_t *yr = y_plane + (uint32_t)iy * y_pitch + (uint32_t)sx_fast;
                const uint8_t *ur = u_plane + ((uint32_t)iy >> 1) * uv_pitch + ((uint32_t)sx_fast >> 1);
                const uint8_t *vr = v_plane + ((uint32_t)iy >> 1) * uv_pitch + ((uint32_t)sx_fast >> 1);
                uint8_t *db = dst_base + (uint32_t)(cdy0 + y) * dpitch + (uint32_t)cdx0 * bpp_bytes;
                if (is_dst_32) {
                    uint32_t *dr = (uint32_t *)db;
                    for (x = 0; x < cdw; x += 2, yr += 2, ur++, vr++) {
                        yuv_pair_to_xrgb32(dr + x, yr[0], yr[1], *ur, *vr);
                    }
                } else {
                    uint16_t *dr = (uint16_t *)db;
                    for (x = 0; x < cdw; x += 2, yr += 2, ur++, vr++) {
                        yuv_pair_to_rgb565(dr + x, yr[0], yr[1], *ur, *vr);
                    }
                }
            }
        } else {
            uint32_t x_step   = (uint32_t)(((uint64_t)(uint32_t)orig_sw << 16) / (uint32_t)orig_dw);
            uint32_t y_step   = (uint32_t)(((uint64_t)(uint32_t)orig_sh << 16) / (uint32_t)orig_dh);
            uint32_t fx_start = (uint32_t)((uint64_t)(uint32_t)clip_l * (uint64_t)x_step);
            uint32_t fy       = (uint32_t)((uint64_t)(uint32_t)clip_t * (uint64_t)y_step);
            for (y = 0; y < cdh; y++) {
                uint32_t off_y = fy >> 16;
                uint32_t iy;
                const uint8_t *yr, *ur, *vr;
                uint8_t *db;
                uint32_t fx = fx_start;
                if (off_y >= (uint32_t)orig_sh) off_y = (uint32_t)(orig_sh - 1);
                if (mir_y) off_y = (uint32_t)(orig_sh - 1) - off_y;
                iy = (uint32_t)(orig_sy + (int)off_y);
                yr = y_plane + iy * y_pitch;
                ur = u_plane + (iy >> 1) * uv_pitch;
                vr = v_plane + (iy >> 1) * uv_pitch;
                db = dst_base + (uint32_t)(cdy0 + y) * dpitch + (uint32_t)cdx0 * bpp_bytes;
                if (is_dst_32) {
                    uint32_t *dr = (uint32_t *)db;
                    for (x = 0; x < cdw; x++) {
                        uint32_t off_x = fx >> 16;
                        uint32_t ix;
                        if (off_x >= (uint32_t)orig_sw) off_x = (uint32_t)(orig_sw - 1);
                        if (mir_x) off_x = (uint32_t)(orig_sw - 1) - off_x;
                        ix = (uint32_t)(orig_sx + (int)off_x);
                        if (!use_dkey || ((dr[x] & 0x00FFFFFFu) >= dck_lo && (dr[x] & 0x00FFFFFFu) <= dck_hi)) {
                            dr[x] = yuv_to_xrgb32(yr[ix], ur[ix >> 1], vr[ix >> 1]);
                        }
                        fx += x_step;
                    }
                } else {
                    uint16_t *dr = (uint16_t *)db;
                    for (x = 0; x < cdw; x++) {
                        uint32_t off_x = fx >> 16;
                        uint32_t ix;
                        if (off_x >= (uint32_t)orig_sw) off_x = (uint32_t)(orig_sw - 1);
                        if (mir_x) off_x = (uint32_t)(orig_sw - 1) - off_x;
                        ix = (uint32_t)(orig_sx + (int)off_x);
                        if (!use_dkey || ((uint32_t)dr[x] >= dck_lo && (uint32_t)dr[x] <= dck_hi)) {
                            dr[x] = yuv_to_rgb565(yr[ix], ur[ix >> 1], vr[ix >> 1]);
                        }
                        fx += x_step;
                    }
                }
                fy += y_step;
            }
        }
    }

    if (g_shm) g_shm->blt_count++;
    {
        RECT dirty_rc;
        dirty_rc.left   = cdx0;
        dirty_rc.top    = cdy0;
        dirty_rc.right  = cdx0 + cdw;
        dirty_rc.bottom = cdy0 + cdh;
        viogpu_d3d_on_surface_modified_rect(dstLcl, &dirty_rc, 0u, 0u);
    }
    if (is_front_surface(dstLcl)) {
        viogpu_dd_sync_rect_to_scanout((uint32_t)dstGbl->fpVidMem, dpitch,
                                       (uint32_t)cdx0, (uint32_t)cdy0,
                                       (uint32_t)cdw, (uint32_t)cdh);
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI Blt32(LPDDHAL_BLTDATA pd) {
    LPDDRAWI_DDRAWSURFACE_LCL dstLcl = pd->lpDDDestSurface;
    LPDDRAWI_DDRAWSURFACE_GBL dstGbl;
    int orig_dx, orig_dy, orig_dw, orig_dh;
    int cdx0, cdy0, cdx1, cdy1, cdw, cdh;
    int dstW, dstH;
    DWORD flags = pd->dwFlags;
    DWORD dst_fcc;
    uint32_t bpp, bpp_bytes, px_mask;

    if (!dstLcl || !dstLcl->lpGbl || dstLcl->lpGbl->fpVidMem == 0 ||
        (dstLcl->ddsCaps.dwCaps & DDSCAPS_EXECUTEBUFFER) ||
        is_volume_surf(dstLcl) ||
        (pd->lpDDSrcSurface && is_volume_surf(pd->lpDDSrcSurface))) {
        if (pd->lpDDSrcSurface) viogpu_d3d_sync_surface(pd->lpDDSrcSurface);
        return DDHAL_DRIVER_NOTHANDLED;
    }

    dstGbl = dstLcl->lpGbl;
    dstW   = (int)dstGbl->wWidth;
    dstH   = (int)dstGbl->wHeight;

    /* [2.9] Windowed 3D Clipping Hardening: cleanly clip rDest against [0..dstW, 0..dstH] */
    if (pd->rDest.right <= pd->rDest.left || pd->rDest.bottom <= pd->rDest.top) {
        pd->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    {
        int64_t w64 = (int64_t)pd->rDest.right  - (int64_t)pd->rDest.left;
        int64_t h64 = (int64_t)pd->rDest.bottom - (int64_t)pd->rDest.top;
        if (w64 > 0x7FFFFFFFLL || h64 > 0x7FFFFFFFLL) {
            viogpu_d3d_on_surface_modified(dstLcl);
            return DDHAL_DRIVER_NOTHANDLED;
        }
        orig_dx = (int)pd->rDest.left;
        orig_dy = (int)pd->rDest.top;
        orig_dw = (int)w64;
        orig_dh = (int)h64;
    }
    cdx0 = (orig_dx < 0) ? 0 : orig_dx;
    cdy0 = (orig_dy < 0) ? 0 : orig_dy;
    cdx1 = (pd->rDest.right  > dstW) ? dstW : (int)pd->rDest.right;
    cdy1 = (pd->rDest.bottom > dstH) ? dstH : (int)pd->rDest.bottom;
    cdw  = cdx1 - cdx0;
    cdh  = cdy1 - cdy0;
    if (cdw <= 0 || cdh <= 0) {
        /* Fully offscreen: clean no-op without touching VRAM */
        pd->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    /* Zero-Readback Fullscreen 3D Present for D3DSWAPEFFECT_COPY / COPY_VSYNC Blt(Primary, BackBuffer):
     * presents VirGL 3D backbuffer directly to scanout 0 with zero glReadPixels and zero CPU copies! */
    if (is_front_surface(dstLcl) &&
        pd->lpDDSrcSurface && pd->lpDDSrcSurface != dstLcl && pd->lpDDSrcSurface->lpGbl &&
        !(flags & (DDBLT_COLORFILL | DDBLT_KEYSRC | DDBLT_KEYSRCOVERRIDE |
                   DDBLT_KEYDEST | DDBLT_KEYDESTOVERRIDE |
                   DDBLT_ALPHADEST | DDBLT_ALPHASRC | DDBLT_ALPHAEDGEBLEND)) &&
        (!(flags & DDBLT_ROP) || pd->bltFX.dwROP == SRCCOPY) &&
        (!(flags & DDBLT_DDFX) || !(pd->bltFX.dwDDFX & (DDBLTFX_MIRRORLEFTRIGHT | DDBLTFX_MIRRORUPDOWN))) &&
        orig_dx == 0 && orig_dy == 0 && orig_dw == dstW && orig_dh == dstH &&
        pd->rSrc.left == 0 && pd->rSrc.top == 0 &&
        pd->rSrc.right == (LONG)dstW && pd->rSrc.bottom == (LONG)dstH &&
        (int)pd->lpDDSrcSurface->lpGbl->wWidth == dstW &&
        (int)pd->lpDDSrcSurface->lpGbl->wHeight == dstH &&
        surf_pf_blt_compat(pd->lpDDSrcSurface, dstLcl)) {
        if (viogpu_d3d_try_present_3d_ex(pd->lpDDSrcSurface, (uint32_t)dstGbl->fpVidMem, 1)) {
            if (g_shm) {
                g_shm->scanout_is_3d = 1u;
                g_shm->blt_count++;
            }
            pd->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
    }

    viogpu_d3d_sync_surface(dstLcl);
    if (pd->lpDDSrcSurface && pd->lpDDSrcSurface != dstLcl) {
        viogpu_d3d_sync_surface(pd->lpDDSrcSurface);
    }

    /* [2.9] Same-FourCC YUV -> YUV copy (DDCAPS2_COPYFOURCC) before rejecting bpp == 0 */
    dst_fcc = surf_yuv_fourcc(dstLcl);
    if (dst_fcc != 0u) {
        return blt_copy_yuv_same(pd, dstLcl, dst_fcc,
                                 orig_dx, orig_dy, orig_dw, orig_dh,
                                 cdx0, cdy0, cdw, cdh);
    }

    /* [P0-7] Reject non-YUV DDPF_FOURCC (bpp == 0) & non-8/16/32 bpp cleanly
     * (except 24-bpp Z-buffer DDBLT_DEPTHFILL so GPU depth upload tracks it!) */
    bpp = surf_bpp(dstLcl);
    if (bpp == 24u && (flags & DDBLT_DEPTHFILL) &&
        !(flags & (DDBLT_KEYDEST | DDBLT_KEYDESTOVERRIDE))) {
        uint32_t color = (uint32_t)pd->bltFX.dwFillDepth;
        uint8_t c0 = (uint8_t)(color & 0xFFu);
        uint8_t c1 = (uint8_t)((color >> 8) & 0xFFu);
        uint8_t c2 = (uint8_t)((color >> 16) & 0xFFu);
        uint8_t *base = (uint8_t *)(uintptr_t)dstGbl->fpVidMem +
                        (uint32_t)cdy0 * (uint32_t)dstGbl->lPitch +
                        (uint32_t)cdx0 * 3u;
        int y, x;
        for (y = 0; y < cdh; y++) {
            for (x = 0; x < cdw; x++) {
                base[x * 3 + 0] = c0;
                base[x * 3 + 1] = c1;
                base[x * 3 + 2] = c2;
            }
            base += (uint32_t)dstGbl->lPitch;
        }
        if (g_shm) g_shm->blt_count++;
        {
            RECT dirty_rc;
            dirty_rc.left   = cdx0;
            dirty_rc.top    = cdy0;
            dirty_rc.right  = cdx0 + cdw;
            dirty_rc.bottom = cdy0 + cdh;
            viogpu_d3d_on_surface_modified_rect(dstLcl, &dirty_rc, 0u, 0u);
        }
        pd->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    if (bpp != 32u && bpp != 16u && bpp != 8u) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }
    bpp_bytes = bpp >> 3;
    px_mask   = (bpp == 32u) ? 0x00FFFFFFu : ((bpp == 16u) ? 0xFFFFu : 0xFFu);

    /* 1. Fast 8/16/32-bit Solid Fill (DDBLT_COLORFILL, DDBLT_DEPTHFILL, or ROP BLACKNESS/WHITENESS) */
    {
        BOOL is_fill = FALSE;
        uint32_t color = 0u;
        if (flags & DDBLT_COLORFILL) {
            is_fill = TRUE;
            color = (uint32_t)pd->bltFX.dwFillColor;
        } else if (flags & DDBLT_DEPTHFILL) {
            is_fill = TRUE;
            color = (uint32_t)pd->bltFX.dwFillDepth;
        } else if ((flags & DDBLT_ROP) && (pd->bltFX.dwROP == BLACKNESS || pd->bltFX.dwROP == WHITENESS)) {
            is_fill = TRUE;
            color = (pd->bltFX.dwROP == WHITENESS) ? 0xFFFFFFFFu : 0u;
        }
        if (is_fill && !(flags & (DDBLT_KEYDEST | DDBLT_KEYDESTOVERRIDE))) {
            uint8_t *base = (uint8_t *)(uintptr_t)dstGbl->fpVidMem +
                            (uint32_t)cdy0 * (uint32_t)dstGbl->lPitch +
                            (uint32_t)cdx0 * bpp_bytes;
            int y;
            for (y = 0; y < cdh; y++) {
                if (bpp == 32u)      fill_dwords(base, color, (uint32_t)cdw);
                else if (bpp == 16u) fill_words(base, (uint16_t)color, (uint32_t)cdw);
                else                 fill_bytes(base, (uint8_t)color, (uint32_t)cdw);
                base += (uint32_t)dstGbl->lPitch;
            }
            if (g_shm) g_shm->blt_count++;
            {
                RECT dirty_rc;
                dirty_rc.left   = cdx0;
                dirty_rc.top    = cdy0;
                dirty_rc.right  = cdx0 + cdw;
                dirty_rc.bottom = cdy0 + cdh;
                viogpu_d3d_on_surface_modified_rect(dstLcl, &dirty_rc, 0u, 0u);
            }
            if (is_front_surface(dstLcl)) {
                viogpu_dd_sync_rect_to_scanout((uint32_t)dstGbl->fpVidMem, (uint32_t)dstGbl->lPitch,
                                               (uint32_t)cdx0, (uint32_t)cdy0,
                                               (uint32_t)cdw, (uint32_t)cdh);
            }
            pd->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
    }

    /* 2. Source Blits: verify ROP (DDBLT_ALPHADEST/ALPHASRC/ALPHAEDGEBLEND ignored like native Windows drivers) */
    if ((flags & DDBLT_ROP) && pd->bltFX.dwROP != SRCCOPY) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (!pd->lpDDSrcSurface || !pd->lpDDSrcSurface->lpGbl ||
        pd->lpDDSrcSurface->lpGbl->fpVidMem == 0) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }

    /* [2.9] Fast Integer BT.601 YUV -> RGB Blt (DDCAPS_BLTFOURCC) */
    {
        DWORD src_fcc = surf_yuv_fourcc(pd->lpDDSrcSurface);
        if (src_fcc != 0u) {
            return blt_yuv_to_rgb(pd, dstLcl, pd->lpDDSrcSurface, src_fcc,
                                  orig_dx, orig_dy, orig_dw, orig_dh,
                                  cdx0, cdy0, cdw, cdh);
        }
    }

    /* 3. Fast 8/16/32-bit SRCCOPY / Src+Dest Color-Key / Stretched / Mirrored Blit */
    /* [P1-24 / DX8 P0-2] Verify compatible pixel format (including A8R8G8B8 <-> X8R8G8B8 Present() Blt) */
    if (!surf_pf_blt_compat(pd->lpDDSrcSurface, dstLcl)) {
        viogpu_d3d_on_surface_modified(dstLcl);
        return DDHAL_DRIVER_NOTHANDLED;
    }

    {
        LPDDRAWI_DDRAWSURFACE_LCL srcLcl = pd->lpDDSrcSurface;
        LPDDRAWI_DDRAWSURFACE_GBL srcGbl = srcLcl->lpGbl;
        int64_t sw64, sh64;
        int orig_sx, orig_sy, orig_sw, orig_sh;
        int srcW = (int)srcGbl->wWidth;
        int srcH = (int)srcGbl->wHeight;
        int clip_l = cdx0 - orig_dx;
        int clip_t = cdy0 - orig_dy;
        BOOL use_skey = ((flags & (DDBLT_KEYSRC  | DDBLT_KEYSRCOVERRIDE))  != 0);
        BOOL use_dkey = ((flags & (DDBLT_KEYDEST | DDBLT_KEYDESTOVERRIDE)) != 0);
        DWORD ddfx = (flags & DDBLT_DDFX) ? pd->bltFX.dwDDFX : 0u;
        BOOL mir_x = ((ddfx & DDBLTFX_MIRRORLEFTRIGHT) != 0);
        BOOL mir_y = ((ddfx & DDBLTFX_MIRRORUPDOWN) != 0);
        uint32_t sck_lo = 0, sck_hi = 0, dck_lo = 0, dck_hi = 0;

        if (pd->rSrc.right == pd->rSrc.left || pd->rSrc.bottom == pd->rSrc.top) {
            pd->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        if (pd->rSrc.right < pd->rSrc.left || pd->rSrc.bottom < pd->rSrc.top) {
            viogpu_d3d_on_surface_modified(dstLcl);
            return DDHAL_DRIVER_NOTHANDLED;
        }
        sw64 = (int64_t)pd->rSrc.right  - (int64_t)pd->rSrc.left;
        sh64 = (int64_t)pd->rSrc.bottom - (int64_t)pd->rSrc.top;
        if (sw64 > 0x7FFFFFFFLL || sh64 > 0x7FFFFFFFLL) {
            viogpu_d3d_on_surface_modified(dstLcl);
            return DDHAL_DRIVER_NOTHANDLED;
        }
        orig_sx = (int)pd->rSrc.left;
        orig_sy = (int)pd->rSrc.top;
        orig_sw = (int)sw64;
        orig_sh = (int)sh64;

        if (ddfx & ~(DDBLTFX_MIRRORLEFTRIGHT | DDBLTFX_MIRRORUPDOWN | DDBLTFX_NOTEARING | DDBLTFX_ARITHSTRETCHY)) {
            viogpu_d3d_on_surface_modified(dstLcl);
            return DDHAL_DRIVER_NOTHANDLED;
        }

        if (use_skey) {
            if (flags & DDBLT_KEYSRCOVERRIDE) {
                sck_lo = (uint32_t)pd->bltFX.ddckSrcColorkey.dwColorSpaceLowValue  & px_mask;
                sck_hi = (uint32_t)pd->bltFX.ddckSrcColorkey.dwColorSpaceHighValue & px_mask;
            } else {
                sck_lo = (uint32_t)srcLcl->ddckCKSrcBlt.dwColorSpaceLowValue  & px_mask;
                sck_hi = (uint32_t)srcLcl->ddckCKSrcBlt.dwColorSpaceHighValue & px_mask;
            }
        }
        if (use_dkey) {
            if (flags & DDBLT_KEYDESTOVERRIDE) {
                dck_lo = (uint32_t)pd->bltFX.ddckDestColorkey.dwColorSpaceLowValue  & px_mask;
                dck_hi = (uint32_t)pd->bltFX.ddckDestColorkey.dwColorSpaceHighValue & px_mask;
            } else {
                dck_lo = (uint32_t)dstLcl->ddckCKDestBlt.dwColorSpaceLowValue  & px_mask;
                dck_hi = (uint32_t)dstLcl->ddckCKDestBlt.dwColorSpaceHighValue & px_mask;
            }
        }

        /* Fast path: 1:1 unkeyed non-mirrored copy (all 4 overlap directions, 8/16/32-bpp!) */
        if (orig_sw == orig_dw && orig_sh == orig_dh && !use_skey && !use_dkey && !mir_x && !mir_y) {
            int sx = orig_sx + clip_l;
            int sy = orig_sy + clip_t;
            uint32_t dpitch = (uint32_t)dstGbl->lPitch;
            uint32_t spitch = (uint32_t)srcGbl->lPitch;
            int y;

            if (orig_sx >= srcW || orig_sy >= srcH ||
                pd->rSrc.right <= 0 || pd->rSrc.bottom <= 0) {
                viogpu_d3d_on_surface_modified(dstLcl);
                return DDHAL_DRIVER_NOTHANDLED;
            }
            if (sx < 0) { int d = -sx; sx = 0; cdx0 += d; cdw -= d; }
            if (sy < 0) { int d = -sy; sy = 0; cdy0 += d; cdh -= d; }
            if (sx + cdw > srcW) cdw = srcW - sx;
            if (sy + cdh > srcH) cdh = srcH - sy;
            if (cdw <= 0 || cdh <= 0) {
                pd->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }

            if (dstGbl->fpVidMem == srcGbl->fpVidMem && cdy0 > sy) {
                for (y = cdh - 1; y >= 0; y--) {
                    uint8_t *d = (uint8_t *)(uintptr_t)dstGbl->fpVidMem + (uint32_t)(cdy0 + y) * dpitch + (uint32_t)cdx0 * bpp_bytes;
                    const uint8_t *s = (const uint8_t *)(uintptr_t)srcGbl->fpVidMem + (uint32_t)(sy + y) * spitch + (uint32_t)sx * bpp_bytes;
                    if (bpp == 32u)      copy_dwords(d, s, (uint32_t)cdw);
                    else if (bpp == 16u) copy_words(d, s, (uint32_t)cdw);
                    else                 copy_bytes(d, s, (uint32_t)cdw);
                }
            } else if (dstGbl->fpVidMem == srcGbl->fpVidMem && cdy0 == sy && cdx0 > sx) {
                for (y = 0; y < cdh; y++) {
                    uint8_t *d = (uint8_t *)(uintptr_t)dstGbl->fpVidMem + (uint32_t)(cdy0 + y) * dpitch + (uint32_t)cdx0 * bpp_bytes;
                    const uint8_t *s = (const uint8_t *)(uintptr_t)srcGbl->fpVidMem + (uint32_t)(sy + y) * spitch + (uint32_t)sx * bpp_bytes;
                    if (bpp == 32u)      copy_dwords_rev(d, s, (uint32_t)cdw);
                    else if (bpp == 16u) copy_words_rev(d, s, (uint32_t)cdw);
                    else                 copy_bytes_rev(d, s, (uint32_t)cdw);
                }
            } else {
                for (y = 0; y < cdh; y++) {
                    uint8_t *d = (uint8_t *)(uintptr_t)dstGbl->fpVidMem + (uint32_t)(cdy0 + y) * dpitch + (uint32_t)cdx0 * bpp_bytes;
                    const uint8_t *s = (const uint8_t *)(uintptr_t)srcGbl->fpVidMem + (uint32_t)(sy + y) * spitch + (uint32_t)sx * bpp_bytes;
                    if (bpp == 32u)      copy_dwords(d, s, (uint32_t)cdw);
                    else if (bpp == 16u) copy_words(d, s, (uint32_t)cdw);
                    else                 copy_bytes(d, s, (uint32_t)cdw);
                }
            }
        } else {
            /* General 8/16/32-bit Stretch / Shrink / Transparent Sprite / DestKey / Mirror Blitter
             * (overlap-safe via temporary source snapshot when src == dst and rects overlap!) */
            uint32_t dpitch = (uint32_t)dstGbl->lPitch;
            uint32_t spitch = (uint32_t)srcGbl->lPitch;
            const uint8_t *src_base = (const uint8_t *)(uintptr_t)srcGbl->fpVidMem;
            uint8_t *tmp_src = NULL;
            int src_ox = orig_sx, src_oy = orig_sy;
            uint32_t x_step, y_step, fx_start, fy;
            int y, x;
            if (orig_sx < 0 || orig_sy < 0 ||
                orig_sx + orig_sw > srcW || orig_sy + orig_sh > srcH) {
                viogpu_d3d_on_surface_modified(dstLcl);
                return DDHAL_DRIVER_NOTHANDLED;
            }
            if (dstGbl->fpVidMem == srcGbl->fpVidMem &&
                cdx0 < orig_sx + orig_sw && cdx0 + cdw > orig_sx &&
                cdy0 < orig_sy + orig_sh && cdy0 + cdh > orig_sy) {
                uint64_t row_bytes = (uint64_t)(uint32_t)orig_sw * (uint64_t)bpp_bytes;
                uint64_t tmp_bytes = row_bytes * (uint64_t)(uint32_t)orig_sh;
                if (tmp_bytes == 0ULL || tmp_bytes > (64ULL * 1024ULL * 1024ULL)) {
                    viogpu_d3d_on_surface_modified(dstLcl);
                    return DDHAL_DRIVER_NOTHANDLED;
                }
                tmp_src = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)tmp_bytes);
                if (!tmp_src) {
                    viogpu_d3d_on_surface_modified(dstLcl);
                    return DDHAL_DRIVER_NOTHANDLED;
                }
                for (y = 0; y < orig_sh; y++) {
                    const uint8_t *srow = src_base + (uint32_t)(orig_sy + y) * spitch +
                                          (uint32_t)orig_sx * bpp_bytes;
                    uint8_t *drow = tmp_src + (uint32_t)y * (uint32_t)row_bytes;
                    if (bpp == 32u)      copy_dwords(drow, srow, (uint32_t)orig_sw);
                    else if (bpp == 16u) copy_words(drow, srow, (uint32_t)orig_sw);
                    else                 copy_bytes(drow, srow, (uint32_t)orig_sw);
                }
                src_base = tmp_src;
                spitch   = (uint32_t)row_bytes;
                src_ox   = 0;
                src_oy   = 0;
            }
            x_step   = (uint32_t)(((uint64_t)(uint32_t)orig_sw << 16) / (uint32_t)orig_dw);
            y_step   = (uint32_t)(((uint64_t)(uint32_t)orig_sh << 16) / (uint32_t)orig_dh);
            fx_start = (uint32_t)((uint64_t)(uint32_t)clip_l * (uint64_t)x_step);
            fy       = (uint32_t)((uint64_t)(uint32_t)clip_t * (uint64_t)y_step);
            for (y = 0; y < cdh; y++) {
                uint32_t src_off_y = fy >> 16;
                uint32_t fx = fx_start;
                const uint8_t *sb;
                uint8_t *db;
                if (src_off_y >= (uint32_t)orig_sh) src_off_y = (uint32_t)(orig_sh - 1);
                if (mir_y) src_off_y = (uint32_t)(orig_sh - 1) - src_off_y;
                sb = src_base + (uint32_t)(src_oy + (int)src_off_y) * spitch + (uint32_t)src_ox * bpp_bytes;
                db = (uint8_t *)(uintptr_t)dstGbl->fpVidMem + (uint32_t)(cdy0 + y) * dpitch + (uint32_t)cdx0 * bpp_bytes;

                if (bpp == 32u) {
                    const uint32_t *sr = (const uint32_t *)sb;
                    uint32_t *dr = (uint32_t *)db;
                    for (x = 0; x < cdw; x++) {
                        uint32_t ix = fx >> 16, px;
                        if (ix >= (uint32_t)orig_sw) ix = (uint32_t)(orig_sw - 1);
                        if (mir_x) ix = (uint32_t)(orig_sw - 1) - ix;
                        px = sr[ix];
                        if ((!use_skey || ((px & 0x00FFFFFFu) < sck_lo || (px & 0x00FFFFFFu) > sck_hi)) &&
                            (!use_dkey || ((dr[x] & 0x00FFFFFFu) >= dck_lo && (dr[x] & 0x00FFFFFFu) <= dck_hi))) {
                            dr[x] = px;
                        }
                        fx += x_step;
                    }
                } else if (bpp == 16u) {
                    const uint16_t *sr = (const uint16_t *)sb;
                    uint16_t *dr = (uint16_t *)db;
                    for (x = 0; x < cdw; x++) {
                        uint32_t ix = fx >> 16;
                        uint16_t px;
                        if (ix >= (uint32_t)orig_sw) ix = (uint32_t)(orig_sw - 1);
                        if (mir_x) ix = (uint32_t)(orig_sw - 1) - ix;
                        px = sr[ix];
                        if ((!use_skey || ((uint32_t)px < sck_lo || (uint32_t)px > sck_hi)) &&
                            (!use_dkey || ((uint32_t)dr[x] >= dck_lo && (uint32_t)dr[x] <= dck_hi))) {
                            dr[x] = px;
                        }
                        fx += x_step;
                    }
                } else {
                    for (x = 0; x < cdw; x++) {
                        uint32_t ix = fx >> 16;
                        uint8_t px;
                        if (ix >= (uint32_t)orig_sw) ix = (uint32_t)(orig_sw - 1);
                        if (mir_x) ix = (uint32_t)(orig_sw - 1) - ix;
                        px = sb[ix];
                        if ((!use_skey || ((uint32_t)px < sck_lo || (uint32_t)px > sck_hi)) &&
                            (!use_dkey || ((uint32_t)db[x] >= dck_lo && (uint32_t)db[x] <= dck_hi))) {
                            db[x] = px;
                        }
                        fx += x_step;
                    }
                }
                fy += y_step;
            }
            if (tmp_src) HeapFree(GetProcessHeap(), 0, tmp_src);
        }

        if (g_shm) g_shm->blt_count++;
        {
            RECT dirty_rc;
            dirty_rc.left   = cdx0;
            dirty_rc.top    = cdy0;
            dirty_rc.right  = cdx0 + cdw;
            dirty_rc.bottom = cdy0 + cdh;
            viogpu_d3d_on_surface_modified_rect(dstLcl, &dirty_rc, 0u, 0u);
        }
        if (is_front_surface(dstLcl)) {
            viogpu_dd_sync_rect_to_scanout((uint32_t)dstGbl->fpVidMem, (uint32_t)dstGbl->lPitch,
                                           (uint32_t)cdx0, (uint32_t)cdy0,
                                           (uint32_t)cdw, (uint32_t)cdh);
        }
    }

    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI Flip32(LPDDHAL_FLIPDATA pd) {
    LPDDRAWI_DDRAWSURFACE_LCL curr = pd->lpSurfCurr;
    LPDDRAWI_DDRAWSURFACE_LCL targ = pd->lpSurfTarg;
    int is_primary;
    if (!g_shm || !targ || !targ->lpGbl || targ->lpGbl->fpVidMem == 0) {
        pd->ddRVal = DDERR_INVALIDPARAMS;
        return DDHAL_DRIVER_HANDLED;
    }

    is_primary = (!curr || (curr->ddsCaps.dwCaps & DDSCAPS_PRIMARYSURFACE)) ? 1 : 0;
    if (!is_primary) {
        /* Offscreen flip chain: sync GPU contents into fpVidMem BEFORE DDRAW rotates buffers,
         * and never touch desktop scanout front_fp! */
        viogpu_d3d_sync_surface(curr);
        if (targ != curr) viogpu_d3d_sync_surface(targ);
        g_shm->flip_count++;
        pd->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    g_shm->front_fp = (uint32_t)targ->lpGbl->fpVidMem;

    /* Zero-Readback Fast Path: if targ was rendered on host GPU VirGL and matches
     * full scanout size, bind its VirGL 3D texture directly to scanout 0 (0 bytes copied!) */
    if (viogpu_d3d_try_present_3d(targ)) {
        g_shm->scanout_is_3d = 1u;
    } else {
        viogpu_d3d_sync_surface(targ);
        viogpu_dd_sync_rect_to_scanout(g_shm->front_fp, (uint32_t)targ->lpGbl->lPitch,
                                       0u, 0u, g_shm->width, g_shm->height);
    }
    g_shm->flip_count++;

    if (!(pd->dwFlags & DDFLIP_NOVSYNC)) {
        DDHAL_WAITFORVERTICALBLANKDATA vb;
        vb.lpDD = pd->lpDD;
        vb.dwFlags = DDWAITVB_BLOCKBEGIN;
        vb.bIsInVB = 0;
        vb.hEvent = 0;
        vb.ddRVal = DD_OK;
        vb.WaitForVerticalBlank = NULL;
        WaitForVerticalBlank32(&vb);
    }

    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI GetBltStatus32(LPDDHAL_GETBLTSTATUSDATA pd) {
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI GetFlipStatus32(LPDDHAL_GETFLIPSTATUSDATA pd) {
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI SetColorKey32(LPDDHAL_SETCOLORKEYDATA pd) {
    if (pd->lpDDSurface) {
        viogpu_d3d_on_surface_modified(pd->lpDDSurface);
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI AddAttachedSurface32(LPDDHAL_ADDATTACHEDSURFACEDATA pd) {
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

/* [2.1] DirectDraw Surface SetPalette Callback */
static DWORD WINAPI SetPalette32(LPDDHAL_SETPALETTEDATA pd) {
    if (pd->lpDDSurface && (pd->lpDDSurface->ddsCaps.dwCaps & DDSCAPS_PRIMARYSURFACE)) {
        DWORD pid = GetCurrentProcessId();
        spin_lock(&g_pal_lock);
        if (pd->Attach && pd->lpDDPalette) {
            g_primary_pal     = pd->lpDDPalette;
            g_primary_pal_pid = pid;
        } else if (!pd->Attach && (!pd->lpDDPalette || g_primary_pal == pd->lpDDPalette)) {
            g_primary_pal     = NULL;
            g_primary_pal_pid = 0;
        }
        spin_unlock(&g_pal_lock);

        if (g_shm && g_shm->bpp == 8u && pd->Attach &&
            pd->lpDDPalette && pd->lpDDPalette->lpColorTable) {
            vxd_push_palette_entries(pd->lpDDPalette->lpColorTable, 0u, 256u);
        }
    }

    viogpu_d3d_on_set_palette(pd->lpDDSurface, pd->Attach ? pd->lpDDPalette : NULL);
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

/* ============================================================================
 * DirectDraw Palette Callbacks (DDHAL_DDPALETTECALLBACKS)
 * ============================================================================ */
static DWORD WINAPI DestroyPalette32(LPDDHAL_DESTROYPALETTEDATA pd) {
    if (pd->lpDDPalette) {
        spin_lock(&g_pal_lock);
        if (g_primary_pal == pd->lpDDPalette) {
            g_primary_pal     = NULL;
            g_primary_pal_pid = 0;
        }
        spin_unlock(&g_pal_lock);
        viogpu_d3d_on_destroy_palette(pd->lpDDPalette);
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI SetEntries32(LPDDHAL_SETENTRIESDATA pd) {
    LPDDRAWI_DDRAWPALETTE_GBL cur_primary_pal;

    /* [2.1] Always notify D3D7 so palettized textures track animated palette updates */
    viogpu_d3d_on_palette_entries(pd->lpDDPalette);

    spin_lock(&g_pal_lock);
    cur_primary_pal = g_primary_pal;
    spin_unlock(&g_pal_lock);

    /* Gate display DAC IOCTL strictly to 8-bpp primary/exclusive palettes */
    if (g_shm && g_shm->bpp == 8u && pd->lpDDPalette &&
        (pd->lpDDPalette == cur_primary_pal || (pd->lpDDPalette->dwFlags & DDRAWIPAL_EXCLUSIVE))) {
        vxd_push_palette_entries(pd->lpEntries, pd->dwBase, pd->dwNumEntries);
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

/* Helpers exported internally to viogpud3d.c */
HANDLE viogpu_dd_get_vxd(void) {
    return get_vxd_handle();
}

viogpu_ddhal_shm_t *viogpu_dd_get_shm(void) {
    return g_shm;
}

DWORD WINAPI viogpu_dd_get_blt_status(LPDDHAL_GETBLTSTATUSDATA pd) {
    return GetBltStatus32(pd);
}

/* ============================================================================
 * 32-bit DirectDraw HAL Entry Point (called by DDRAW.DLL after DDGET32BITDRIVERNAME)
 * ============================================================================ */
DWORD WINAPI DriverInit(DWORD dwContext) {
    viogpu_ddhal_shm_t *shm = (viogpu_ddhal_shm_t *)(uintptr_t)dwContext;
    if (!shm || shm->magic != VIOGPU_DDHAL_MAGIC) {
        return 0;
    }

    g_shm = shm;
    shm->hInstance32           = (u32)(uintptr_t)g_hInst;
    shm->driver_active         = 1u;
    shm->front_fp              = shm->fb_linear;
    shm->lock_dirty            = 0u;

    shm->cb_DestroyDriver      = (u32)(uintptr_t)DestroyDriver32;
    shm->cb_CanCreateSurface   = (u32)(uintptr_t)CanCreateSurface32;
    shm->cb_CreateSurface      = (u32)(uintptr_t)CreateSurface32;
    shm->cb_WaitForVerticalBlank = (u32)(uintptr_t)WaitForVerticalBlank32;
    shm->cb_GetScanLine        = (u32)(uintptr_t)GetScanLine32;
    shm->cb_SetExclusiveMode   = (u32)(uintptr_t)SetExclusiveMode32;
    shm->cb_FlipToGDISurface   = (u32)(uintptr_t)FlipToGDISurface32;

    shm->cb_DestroySurface     = (u32)(uintptr_t)DestroySurface32;
    shm->cb_Lock               = (u32)(uintptr_t)Lock32;
    shm->cb_Unlock             = (u32)(uintptr_t)Unlock32;
    shm->cb_Blt                = (u32)(uintptr_t)Blt32;
    shm->cb_Flip               = (u32)(uintptr_t)Flip32;
    shm->cb_GetBltStatus       = (u32)(uintptr_t)GetBltStatus32;
    shm->cb_GetFlipStatus      = (u32)(uintptr_t)GetFlipStatus32;
    shm->cb_SetColorKey        = (u32)(uintptr_t)SetColorKey32;
    shm->cb_AddAttachedSurface = (u32)(uintptr_t)AddAttachedSurface32;
    shm->cb_DestroyPalette     = (u32)(uintptr_t)DestroyPalette32;
    shm->cb_SetEntries         = (u32)(uintptr_t)SetEntries32;

    if (shm->version >= VIOGPU_DDHAL_VERSION) {
        shm->cb_CreatePalette          = (u32)(uintptr_t)CreatePalette32;
        shm->cb_SetPalette             = (u32)(uintptr_t)SetPalette32;
        shm->cb_CanCreateExecuteBuffer = 0u;
        shm->cb_CreateExecuteBuffer    = 0u;
        shm->cb_DestroyExecuteBuffer   = 0u;
        shm->cb_LockExecuteBuffer      = 0u;
        shm->cb_UnlockExecuteBuffer    = 0u;
        shm->scanout_is_3d             = 0u;
        shm->lock_refcnt               = 0u;
        shm->d3d_static_vb_hits        = 0u;
        shm->d3d_static_vb_uploads     = 0u;
    }

    viogpu_d3d_init(shm);

    if (shm->version >= VIOGPU_DDHAL_VERSION && shm->has_3d) {
        shm->cb_CanCreateExecuteBuffer = (u32)(uintptr_t)CanCreateExecuteBuffer32;
        shm->cb_CreateExecuteBuffer    = (u32)(uintptr_t)CreateExecuteBuffer32;
        shm->cb_DestroyExecuteBuffer   = (u32)(uintptr_t)DestroyExecuteBuffer32;
        shm->cb_LockExecuteBuffer      = (u32)(uintptr_t)LockExecuteBuffer32;
        shm->cb_UnlockExecuteBuffer    = (u32)(uintptr_t)UnlockExecuteBuffer32;
    }
    return 1;
}

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_hInst = hInst;
        DisableThreadLibraryCalls(hInst);
        if (!g_has_qpc) {
            LARGE_INTEGER freq, base;
            if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
                QueryPerformanceCounter(&base);
                spin_lock(&g_vxd_lock);
                if (!g_has_qpc) {
                    g_qpc_freq = freq;
                    g_qpc_base = base;
                    g_has_qpc  = TRUE;
                }
                spin_unlock(&g_vxd_lock);
            }
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        DWORD pid = GetCurrentProcessId();
        viogpu_d3d_on_process_detach(pid);
        exebuf_alloc_purge_pid(pid);
        surf_lock_purge_pid(pid);
        spin_lock(&g_pal_lock);
        if (g_primary_pal_pid == pid) {
            g_primary_pal     = NULL;
            g_primary_pal_pid = 0;
        }
        spin_unlock(&g_pal_lock);
        close_pid_vxd_handle();
    }
    return TRUE;
}
