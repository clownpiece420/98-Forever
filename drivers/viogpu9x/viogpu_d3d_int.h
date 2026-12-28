/*
 * viogpu_d3d_int.h - Shared Internal Types & Helpers between viogpud3d.c (DX1-8.1 HAL)
 *                    and viogpu_dx9.c / future SM2/SM3 modules (Native DX9.0c HAL)
 *
 * Zero-CRT, shared-arena safe (0xB0100000), preserves d3d_ctx_t hot cache-line offsets.
 */
#ifndef VIOGPU_D3D_INT_H
#define VIOGPU_D3D_INT_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ddraw.h>
#include <ddrawi.h>
#include <d3d.h>
#include <d3dhal.h>
#include <stdint.h>
#ifdef __SSE2__
#include <emmintrin.h>
#endif

#include "viogpu_ioctl.h"
#include "viogpu_ddhal.h"
#include "viogpu_d3d.h"
#include "viogpu_d3d8_ddi.h"
#include "viogpu_d3d9_ddi.h"
#include "viogpu_vs8.h"
#include "viogpu_ps8.h"
#include "viogpu_vs9.h"
#include "viogpu_ps9.h"
#include "virgl_gl.h"

/* VirGL target & bind constants (verified against virtio_gpu.h & virgl_protocol.h) */
#define VIRGL_PIPE_BUFFER             0u
#define VIRGL_PIPE_TEXTURE_2D         2u
#define VIRGL_PIPE_TEXTURE_3D         3u
#define VIRGL_PIPE_TEXTURE_CUBE       4u
#define VIRGL_BIND_DEPTH_STENCIL      (1u << 0)
#define VIRGL_BIND_RENDER_TARGET      (1u << 1)
#define VIRGL_BIND_SAMPLER_VIEW       (1u << 3)
#define VIRGL_BIND_VERTEX_BUFFER      (1u << 4)
#define VIRGL_BIND_INDEX_BUFFER       (1u << 5)
#define VIRGL_BIND_CONSTANT_BUFFER    (1u << 6)
#define VIRGL_BIND_DISPLAY_TARGET     (1u << 7)
#define VIRGL_BIND_SCANOUT            (1u << 18)

#ifndef DDSCAPS2_HINTDYNAMIC
#define DDSCAPS2_HINTDYNAMIC          0x00000004UL
#endif

#define VIRGL_FORMAT_S8_UINT_Z24_UNORM 20u

/* Gallium PIPE_STENCIL_OP_* */
#define PIPE_STENCIL_OP_KEEP          0u
#define PIPE_STENCIL_OP_ZERO          1u
#define PIPE_STENCIL_OP_REPLACE       2u
#define PIPE_STENCIL_OP_INCR          3u
#define PIPE_STENCIL_OP_DECR          4u
#define PIPE_STENCIL_OP_INCR_WRAP     5u
#define PIPE_STENCIL_OP_DECR_WRAP     6u
#define PIPE_STENCIL_OP_INVERT        7u

#define VGL_DSA_S1(en, fn, fail, zpass, zfail, vmask, wmask) \
    (((uint32_t)(en) & 1u) | \
     (((uint32_t)(fn) & 7u) << 1) | \
     (((uint32_t)(fail) & 7u) << 4) | \
     (((uint32_t)(zpass) & 7u) << 7) | \
     (((uint32_t)(zfail) & 7u) << 10) | \
     (((uint32_t)(vmask) & 0xFFu) << 13) | \
     (((uint32_t)(wmask) & 0xFFu) << 21))

#define FOURCC_DXT1 0x31545844UL
#define FOURCC_DXT2 0x32545844UL
#define FOURCC_DXT3 0x33545844UL
#define FOURCC_DXT4 0x34545844UL
#define FOURCC_DXT5 0x35545844UL
#define FOURCC_ATI1 0x31495441UL
#define FOURCC_ATI2 0x32495441UL
#define FOURCC_INTZ 0x5A544E49UL
#define FOURCC_NULL 0x4C4C554EUL
#define FOURCC_YUY2 0x32595559UL
#define FOURCC_UYVY 0x59565955UL

static inline int is_dxt_fourcc(DWORD fcc) {
    return (fcc == FOURCC_DXT1 || fcc == FOURCC_DXT2 || fcc == FOURCC_DXT3 ||
            fcc == FOURCC_DXT4 || fcc == FOURCC_DXT5) ? 1 : 0;
}

static inline int is_bc_fourcc(DWORD fcc) {
    return (is_dxt_fourcc(fcc) || fcc == FOURCC_ATI1 || fcc == FOURCC_ATI2) ? 1 : 0;
}

static inline uint32_t bc_block_bytes(DWORD fcc) {
    return (fcc == FOURCC_DXT1 || fcc == FOURCC_ATI1) ? 8u : 16u;
}

/* Missing MinGW D3DHAL / DDHAL callback bitmasks & structs (exact Win98 DDK layout) */
#ifndef D3DHAL2_CB32_SETRENDERTARGET
#define D3DHAL2_CB32_SETRENDERTARGET          0x00000001UL
#endif
#ifndef D3DHAL3_CB32_CLEAR2
#define D3DHAL3_CB32_CLEAR2                   0x00000001UL
#define D3DHAL3_CB32_VALIDATETEXTURESTAGESTATE 0x00000004UL
#define D3DHAL3_CB32_DRAWPRIMITIVES2          0x00000008UL
#endif
#ifndef DDHAL_MISCCB32_GETAVAILDRIVERMEMORY
#define DDHAL_MISCCB32_GETAVAILDRIVERMEMORY   0x00000001UL
#define DDHAL_MISCCB32_GETSYSMEMBLTSTATUS     0x00000008UL
#endif
#ifndef DDHAL_MISC2CB32_CREATESURFACEEX
#define DDHAL_MISC2CB32_CREATESURFACEEX       0x00000002UL
#define DDHAL_MISC2CB32_GETDRIVERSTATE        0x00000004UL
#define DDHAL_MISC2CB32_DESTROYDDLOCAL        0x00000008UL
#endif
#ifndef D3DDEVCAPS_DRAWPRIMITIVES2EX
#define D3DDEVCAPS_DRAWPRIMITIVES2EX          0x00008000UL
#endif
#ifndef D3DDEVCAPS_HWTRANSFORMANDLIGHT
#define D3DDEVCAPS_HWTRANSFORMANDLIGHT        0x00010000UL
#endif
#ifndef D3DDEVCAPS_HWRASTERIZATION
#define D3DDEVCAPS_HWRASTERIZATION            0x00080000UL
#endif
#ifndef D3DVTXPCAPS_TEXGEN
#define D3DVTXPCAPS_TEXGEN                    0x00000001UL
#endif
#ifndef D3DVTXPCAPS_VERTEXFOG
#define D3DVTXPCAPS_VERTEXFOG                 0x00000004UL
#endif
#ifndef D3DVTXPCAPS_DIRECTIONALLIGHTS
#define D3DVTXPCAPS_DIRECTIONALLIGHTS         0x00000008UL
#define D3DVTXPCAPS_POSITIONALLIGHTS          0x00000010UL
#define D3DVTXPCAPS_LOCALVIEWER               0x00000020UL
#define D3DVTXPCAPS_MATERIALSOURCE7           0x00000002UL
#endif
#ifndef D3DHAL_STATESETCREATE
#define D3DHAL_STATESETCREATE                 5u
#endif
#ifndef D3D_OK
#define D3D_OK 0
#endif
#ifndef D3DERR_COMMAND_UNPARSED
#define D3DERR_COMMAND_UNPARSED               0x88760BB8L
#endif
#ifndef D3DHAL_CONTEXT_BAD
#define D3DHAL_CONTEXT_BAD                    0x00000200L
#endif

typedef struct _D3DHAL_CLEAR2DATA {
    ULONG_PTR dwhContext;
    DWORD     dwFlags;
    DWORD     dwFillColor;
    D3DVALUE  dvFillDepth;
    DWORD     dwFillStencil;
    LPD3DRECT lpRects;
    DWORD     dwNumRects;
    HRESULT   ddrval;
} D3DHAL_CLEAR2DATA;

typedef struct _D3DHAL_VALIDATETEXTURESTAGESTATEDATA {
    ULONG_PTR dwhContext;
    DWORD     dwFlags;
    DWORD     dwReserved;
    DWORD     dwNumPasses;
    HRESULT   ddrval;
} D3DHAL_VALIDATETEXTURESTAGESTATEDATA;

typedef struct _DDHAL_GETAVAILDRIVERMEMORYDATA {
    LPDDRAWI_DIRECTDRAW_GBL      lpDD;
    DDSCAPS                      DDSCaps;
    DWORD                        dwTotal;
    DWORD                        dwFree;
    HRESULT                      ddRVal;
    LPDDHAL_GETAVAILDRIVERMEMORY GetAvailDriverMemory;
} DDHAL_GETAVAILDRIVERMEMORYDATA;

typedef struct _DDHAL_CREATESURFACEEXDATA {
    DWORD                     dwFlags;
    LPDDRAWI_DIRECTDRAW_LCL   lpDDLcl;
    LPDDRAWI_DDRAWSURFACE_LCL lpDDSLcl;
    HRESULT                   ddRVal;
} DDHAL_CREATESURFACEEXDATA;

typedef struct _DDHAL_GETDRIVERSTATEDATA {
    DWORD     dwFlags;
    ULONG_PTR dwhContext;
    LPDWORD   lpdwStates;
    DWORD     dwLength;
    HRESULT   ddRVal;
} DDHAL_GETDRIVERSTATEDATA;

typedef struct _DDHAL_DESTROYDDLOCALDATA {
    DWORD                   dwFlags;
    LPDDRAWI_DIRECTDRAW_LCL pDDLcl;
    HRESULT                 ddRVal;
} DDHAL_DESTROYDDLOCALDATA;

typedef struct _DDMORESURFACECAPS_1 {
    DWORD     dwSize;
    DDSCAPSEX ddsCapsMore;
    struct {
        DDSCAPSEX ddsCapsEx;
        DDSCAPSEX ddsCapsExAlt;
    } ddsExtendedHeapRestrictions[1];
} DDMORESURFACECAPS_1;

typedef struct _MY_DP2CLIPPLANE {
    DWORD dwIndex;
    float plane[4];
} MY_DP2CLIPPLANE;

typedef HRESULT (WINAPI *PFN_D3DPARSEUNKNOWNCOMMAND)(LPVOID lpCmd, LPVOID *lplpRetCmd);

/* ============================================================================
 * VirGL Hardware Surface, Light, Matrix & Context Limits & Constants
 * ============================================================================ */
#define MAX_D3D_SURFS      4096
#define SURF_HT_SIZE       8192u
#define SURF_HT_MASK       (SURF_HT_SIZE - 1u)
#define MAX_D3D_CTXS       8
#define MAX_PARSE_PIDS     64
#define MAX_VB_TRACKS      4096
#define VB_HT_SIZE         8192u
#define VB_HT_MASK         (VB_HT_SIZE - 1u)
#define MAX_STATIC_VBS     2048
#define STATIC_VB_HT_SIZE  4096u
#define STATIC_VB_HT_MASK  (STATIC_VB_HT_SIZE - 1u)
#define STATIC_VB_VRAM_CAP (128u * 1024u * 1024u)
#define STATIC_IB_VRAM_CAP (32u * 1024u * 1024u)
#define STATIC_VB_MIN_BYTES 16u
#define STATIC_IB_MIN_BYTES 6u
#define STATIC_VB_MAX_BYTES (8u * 1024u * 1024u)
#define VB_FP_CACHE_SIZE   64u
#define VB_FP_CACHE_MASK   (VB_FP_CACHE_SIZE - 1u)
#define MAX_PAL_GENS       512
#define PAL_HT_SIZE        1024u
#define PAL_HT_MASK        (PAL_HT_SIZE - 1u)
#define MAX_DP2_PALS       256
#define CB_MAX_DWORDS_STD  32768u
#define CB_MAX_DWORDS_256K 65000u
#define CB_PREFIX_DWORDS   144u
#define CB_HDR_BYTES       32u
#define INLINE_WRITE_MAX   32768u
#define DYN_RING_SLOTS     3u
#define DYN_VB_BYTES       (4u * 1024u * 1024u)
#define DYN_IB_BYTES       (1u * 1024u * 1024u)
#define DYN_UBO_BYTES      (2u * 1024u * 1024u)
#define MAX_ZOMBIE_RES     256u
#define ZOMBIE_BYTES_LIMIT (16u * 1024u * 1024u)
#define STATE_CACHE_SIZE   1024u
#define STATE_CACHE_MASK   (STATE_CACHE_SIZE - 1u)
#define STATE_CACHE_LIMIT  768
#define VS_CACHE_SIZE      2048u
#define VS_CACHE_MASK      (VS_CACHE_SIZE - 1u)
#define VS_CACHE_LIMIT     1536
#define FS_CACHE_SIZE      4096u
#define FS_CACHE_MASK      (FS_CACHE_SIZE - 1u)
#define FS_CACHE_LIMIT     3072
#define MAX_LIGHTS         8
#define MAX_LIGHT_SLOTS    256
#define MAX_SB_LIGHTS      64
#define MAX_STATEBLOCKS    128

#define VGL_SWIZ(r, g, b, a) \
    (((uint32_t)(r) & 7u) | (((uint32_t)(g) & 7u) << 3) | \
     (((uint32_t)(b) & 7u) << 6) | (((uint32_t)(a) & 7u) << 9))
#define VGL_SWIZ_XYZW VGL_SWIZ(PIPE_SWIZZLE_X, PIPE_SWIZZLE_Y, PIPE_SWIZZLE_Z, PIPE_SWIZZLE_W)
#define VGL_SWIZ_XYZ1 VGL_SWIZ(PIPE_SWIZZLE_X, PIPE_SWIZZLE_Y, PIPE_SWIZZLE_Z, PIPE_SWIZZLE_1)
#define VGL_SWIZ_XXXY VGL_SWIZ(PIPE_SWIZZLE_X, PIPE_SWIZZLE_X, PIPE_SWIZZLE_X, PIPE_SWIZZLE_Y)
#define VGL_SWIZ_XY11 VGL_SWIZ(PIPE_SWIZZLE_X, PIPE_SWIZZLE_Y, PIPE_SWIZZLE_1, PIPE_SWIZZLE_1)
#define VGL_SWIZ_XXXX VGL_SWIZ(PIPE_SWIZZLE_X, PIPE_SWIZZLE_X, PIPE_SWIZZLE_X, PIPE_SWIZZLE_X)
#define VGL_SWIZ_XXX1 VGL_SWIZ(PIPE_SWIZZLE_X, PIPE_SWIZZLE_X, PIPE_SWIZZLE_X, PIPE_SWIZZLE_1)
#define VGL_SWIZ_X001 VGL_SWIZ(PIPE_SWIZZLE_X, PIPE_SWIZZLE_0, PIPE_SWIZZLE_0, PIPE_SWIZZLE_1)
#define VGL_SWIZ_XY01 VGL_SWIZ(PIPE_SWIZZLE_X, PIPE_SWIZZLE_Y, PIPE_SWIZZLE_0, PIPE_SWIZZLE_1)

#define CTX_DIRTY_BLEND         (1u << 0)
#define CTX_DIRTY_DSA           (1u << 1)
#define CTX_DIRTY_RS            (1u << 2)
#define CTX_DIRTY_SAMP          (1u << 3)
#define CTX_DIRTY_TEX           (1u << 4)
#define CTX_DIRTY_FFP_VS        (1u << 5)
#define CTX_DIRTY_FFP_FS        (1u << 6)
#define CTX_DIRTY_VE            (1u << 7)
#define CTX_DIRTY_VS_PROG       (1u << 8)
#define CTX_DIRTY_PS_PROG       (1u << 9)
#define CTX_DIRTY_FFP_VS_CONST  (1u << 10)
#define CTX_DIRTY_VS_PROG_CONST (1u << 11)
#define CTX_DIRTY_PS_PROG_CONST (1u << 12)
#define CTX_DIRTY_ALL           0x1FFFu

#define VS_DIRTY_WVP       (1u << 0)
#define VS_DIRTY_WORLD0    (1u << 1)
#define VS_DIRTY_VIEW      (1u << 2)
#define VS_DIRTY_WORLD0_IT (1u << 3)
#define VS_DIRTY_VIEW_IT   (1u << 4)
#define VS_DIRTY_FOG       (1u << 5)
#define VS_DIRTY_MAT       (1u << 6)
#define VS_DIRTY_LIGHTS    (1u << 7)
#define VS_DIRTY_CLIP03    (1u << 8)
#define VS_DIRTY_CLIP45    (1u << 9)
#define VS_DIRTY_PTS0      (1u << 10)
#define VS_DIRTY_PTS1      (1u << 11)
#define VS_DIRTY_PAL       (1u << 12)
#define VS_DIRTY_PAL_IT    (1u << 13)
#define VS_DIRTY_ALL       0x3FFFu

#define MAX_TEX_STAGES     8u
#define MAX_WORLD_MATS     16u
#define MAX_DX8_VS         1024u
#define VS8_HT_SIZE        2048u
#define VS8_HT_MASK        (VS8_HT_SIZE - 1u)
#define MAX_DX8_PS         2048u
#define PS8_HT_SIZE        4096u
#define PS8_HT_MASK        (PS8_HT_SIZE - 1u)
#define MAX_DX8_PS_VARS    16u
#define VS_C_WVP              0u
#define VS_C_WORLD0           4u
#define VS_C_WORLD0_IT        7u
#define VS_C_VIEW             10u
#define VS_C_VIEW_IT          13u
#define VS_C_FOG              16u
#define VS_C_MAT_BASE         17u
#define VS_C_LIGHT_BASE       (VS_C_MAT_BASE + 7u)
#define VS_C_TEX_BASE         (VS_C_LIGHT_BASE + MAX_LIGHTS * 6u)
#define VS_C_WORLD1_BASE      (VS_C_TEX_BASE + MAX_TEX_STAGES * 4u)
#define VS_C_WORLD1_IT_BASE   (VS_C_WORLD1_BASE + 9u)
#define VS_C_CLIP_BASE        (VS_C_WORLD1_IT_BASE + 9u)
#define VS_C_PTS_BASE         (VS_C_CLIP_BASE + 6u)
#define VS_C_PAL_BASE         (VS_C_PTS_BASE + 2u)
#define VS_C_PAL_IT_BASE      (VS_C_PAL_BASE + MAX_WORLD_MATS * 3u)
#define VS_CONST_MAX_VECS     (VS_C_PAL_IT_BASE + MAX_WORLD_MATS * 3u)

#define VS_KEY_STAGE_WORDS    ((MAX_TEX_STAGES + 1u) >> 1)
#define VS_KEY_BASE_EXTRA     (3u + VS_KEY_STAGE_WORDS)
#define VS_KEY_DWORDS         (VS_KEY_BASE_EXTRA + 2u)
#define FS_KEY_DWORDS         (1u + MAX_TEX_STAGES * 2u)

#define IB_RANGE_CACHE_SIZE 64u
#define IB_RANGE_CACHE_MASK (IB_RANGE_CACHE_SIZE - 1u)
#define SURF_HDL_CACHE_SIZE 256u
#define SURF_HDL_CACHE_MASK (SURF_HDL_CACHE_SIZE - 1u)

/* ============================================================================
 * Shared Internal Structures
 * ============================================================================ */
typedef struct { uint32_t key, hash, handle; } cache_u32_t;
typedef struct { uint32_t s0, s2, hash, handle; } cache_blend_t;
typedef struct { uint32_t k0, k1, k2, hash, handle; } cache_u96_t;
typedef struct { uint32_t s0, border_col, lod_bias_u, min_lod_u, max_lod_u, hash, handle; } cache_samp_t;
typedef struct { uint32_t s0, zbias, s3, pts_size_u, sprite_en, hash, handle; } cache_rs_t;
typedef struct {
    uint32_t k[VS_KEY_DWORDS];
    uint32_t hash;
    uint32_t handle;
    uint32_t last_frame;
} cache_vs_t;
typedef struct {
    uint32_t w[FS_KEY_DWORDS];
    uint32_t hash;
    uint32_t handle;
    uint32_t last_frame;
} cache_fs_t;

typedef struct {
    uint32_t res_id;
    uint32_t stride;
    uint32_t offset;
} ctx_bound_vb_t;

typedef struct {
    uint32_t fp;
    uint32_t gen;
    uint32_t lo;
    uint32_t hi;
    uint32_t ring_off;
    uint32_t stride;
    uint8_t  buf_idx;
    uint8_t  valid;
} ctx_dyn_vb_cache_t;

typedef struct {
    uint32_t vb_fp;
    uint32_t struct_gen;
    int16_t  track_slot;
    int16_t  svb_slot;
} ctx_vb_cache_t;

typedef struct {
    uint32_t sib_res;
    uint32_t uploaded_gen;
    uint32_t start_idx_bytes;
    uint32_t icount;
    uint32_t ib_stride;
    uint32_t min_i;
    uint32_t max_i;
} ctx_ib_range_t;

typedef struct d3d_ctx d3d_ctx_t;
struct d3d_dx9_state;

typedef struct {
    uint32_t fp;
    uint32_t pitch;
    uint32_t slice_pitch;
    uint16_t w;
    uint16_t h;
    uint16_t d;
} d3d_mip_snap_t;

typedef struct d3d_surf {
    int                       used;
    DWORD                     pid;
    LPDDRAWI_DIRECTDRAW_LCL   dd_lcl;
    DWORD                     handle;
    LPDDRAWI_DDRAWSURFACE_LCL surf_lcl;
    uint32_t                  fp_vidmem;
    uint32_t                  width;
    uint32_t                  height;
    uint32_t                  pitch;
    DWORD                     caps;
    DDPIXELFORMAT             ddpf;

    d3d_ctx_t                *owner_ctx;
    uint32_t                  tex_res_id;
    uint32_t                 *tex_backing;
    uint32_t                  tex_backing_sz;
    uint32_t                  tex_w;
    uint32_t                  tex_h;
    uint32_t                  tex_levels;
    uint32_t                  tex_sview;
    int                       tex_dirty;
    uint32_t                  ck_has;
    int                       ck_applied;
    uint32_t                  ck_lo;
    uint32_t                  ck_hi;

    int                       cpu_dirty_2d;

    DWORD                     last_contents_stamp;
    int                       has_stamp;

    DWORD                     dp2_pal_hdl;
    DWORD                     dp2_pal_flags;
    LPDDRAWI_DDRAWPALETTE_GBL uploaded_pal_gbl;
    DWORD                     uploaded_pal_hdl;
    uint32_t                  uploaded_pal_gen;
    DWORD                     uploaded_pal_stamp;
    DWORD                     uploaded_pal_flags;

    DWORD                     caps2;
    uint8_t                   is_cubemap;
    uint8_t                   cube_face;
    uint8_t                   cube_face_mask;
    uint8_t                   cube_dirty_mask;
    uint8_t                   cube_gpu_dirty;
    struct d3d_surf          *cube_root;
    LPDDRAWI_DDRAWSURFACE_LCL cube_faces[6];

    uint32_t                  rtt_surf_h;
    uint32_t                  rtt_surf_res_id;
    uint32_t                  rtt_cube_surf[6];
    uint32_t                  tex_sview_lvl0;
    uint8_t                   tex_bind_rt;
    uint8_t                   gpu_dirty;
    uint8_t                   rtt_mip0_only;
    uint8_t                   is_zs_res;
    uint8_t                   mip_level;
    struct d3d_surf          *mip_root;

    uint32_t                  linear_size;
    uint32_t                  slice_pitch;
    uint16_t                  depth;
    uint16_t                  tex_d;
    uint8_t                   is_volume;
    uint8_t                   tex_is_vol;
    uint8_t                   is_dx8_snap;
    uint8_t                   snap_nmips;
    d3d_mip_snap_t            snap_mips[12];
    struct d3d_surf          *cube_face_surfs[6];
    DWORD                     cube_face_caps[6];

    uint8_t                   dirty_has_rect;
    uint16_t                  dirty_x0;
    uint16_t                  dirty_y0;
    uint16_t                  dirty_x1;
    uint16_t                  dirty_y1;
    uint16_t                  dirty_z0;
    uint16_t                  dirty_z1;

    uint32_t                  tex_pipe_fmt;
    uint32_t                  tex_swizzle;
    uint8_t                   tex_is_native;
    uint8_t                   tex_is_dxt;
    uint8_t                   tex_is_snorm;
    uint8_t                   tex_elem_sz;
    uint8_t                   tex_uploaded_once;
    uint8_t                   tex_ck_key;
    uint8_t                   tex_native_failed;
    uint8_t                   dx9_flags; /* bit 0=AUTOGENMIPMAP, bit 1=LIGHTWEIGHTMIPMAP, bit 2=NULL_RT, bit 3=HOST_ONLY */
} d3d_surf_t;

#define D3D_SURF_DX9_AUTOGEN     (1u << 0)
#define D3D_SURF_DX9_LIGHTMIP    (1u << 1)
#define D3D_SURF_DX9_NULL_RT     (1u << 2)
#define D3D_SURF_DX9_HOST_ONLY   (1u << 3)

typedef struct {
    int                       used;
    DWORD                     pid;
    LPDDRAWI_DIRECTDRAW_LCL   dd_lcl;
    LPDDRAWI_DDRAWSURFACE_LCL lcl;
    uint32_t                  fp_vidmem;
    uint32_t                  size;
    DWORD                     caps2;
    uint32_t                  gen;
    uint32_t                  draw_count;
    uint32_t                  last_draw_gen;
    uint32_t                  first_draw_frame;
    uint32_t                  dirty_lo;
    uint32_t                  dirty_hi;
    int                       write_lock_depth;
    int                       is_dynamic;
    int                       promoted;
    uint8_t                   lock_nooverwrite_only;
    uint32_t                  promo_write_frame;
    uint32_t                  promo_write_cnt;
    uint32_t                  last_write_frame;
} d3d_vb_track_t;

typedef struct {
    int                       used;
    uint8_t                   is_ib;
    uint32_t                  vb_fp;
    uint32_t                  res_id;
    uint32_t                  size;
    uint32_t                  uploaded_gen;
    uint32_t                  last_use_seq;
    uint32_t                  last_use_frame;
} d3d_static_vb_t;

typedef struct {
    int                       used;
    DWORD                     pid;
    LPDDRAWI_DDRAWPALETTE_GBL pal_gbl;
    uint32_t                  gen;
} d3d_pal_gen_t;

typedef struct {
    int          used;
    DWORD        handle;
    DWORD        flags;
    uint32_t     gen;
    PALETTEENTRY entries[256];
} d3d_dp2_pal_t;

typedef struct {
    DWORD                      pid;
    PFN_D3DPARSEUNKNOWNCOMMAND pfn;
    DWORD                      dx_version;
} d3d_parse_pid_t;

typedef struct {
    uint8_t    used;
    DWORD      idx;
    int        enabled;
    int        defined;
    D3DLIGHT7  data;
    float      dir_x, dir_y, dir_z;
    float      cos_half_phi;
    float      cos_half_theta;
} d3d_light_slot_t;

typedef struct {
    DWORD     idx;
    uint8_t   has_en;
    uint8_t   en_val;
    uint8_t   has_data;
    D3DLIGHT7 data;
} sb_light_rec_t;

typedef struct {
    int      is_rhw;
    int      has_beta;
    uint32_t beta_cnt;
    int      has_blend_idx;
    int      blend_idx_is_d3dcolor;
    int      has_normal;
    int      has_psize;
    int      has_diff;
    int      has_spec;
    int      has_pos2;
    int      has_norm2;
    uint32_t ntex;
    uint32_t n_elems;
    uint32_t pos_in;
    uint32_t beta_in;
    uint32_t blend_idx_in;
    uint32_t norm_in;
    uint32_t psize_in;
    uint32_t diff_in;
    uint32_t spec_in;
    uint32_t pos2_in;
    uint32_t norm2_in;
    uint32_t uv_in[8];
    uint32_t uv_nf[8];
    uint32_t elem_off[16];
    uint32_t elem_fmt[16];
    uint8_t  elem_stream[16];
} fvf_layout_t;

typedef struct {
    int                used;
    DWORD              handle;
    int                has_code;
    vs8_decl_t         decl;
    vs8_decl_consts_t  decl_consts;
    vs8_decl_consts_t *def_consts;
    vs8_info_t         info;
    fvf_layout_t       ff_layout;
    uint32_t           ve_handle;
    uint32_t           virgl_vs_handle;
} dx8_vs_t;

typedef struct {
    int        used;
    uint64_t   key;
    uint64_t   key2;
    uint32_t   virgl_ps_handle;
    uint32_t   last_frame;
    ps8_info_t info;
    /* Lean per-variant SM 2.0/3.0 constant layout metadata (10 bytes) */
    uint16_t   ps9_max_constf;
    uint8_t    ps9_uses_int;
    uint8_t    ps9_uses_bool;
    uint8_t    ps9_bool_base;
    uint8_t    ps9_fog_base;
    uint8_t    ps9_const0_n;
    uint8_t    ps9_has_fog;
} dx8_ps_var_t;

typedef struct {
    int               used;
    DWORD             handle;
    uint32_t         *code;
    uint32_t          code_dwords;
    uint32_t          version;
    uint8_t           tex_used_mask;
    uint8_t           uses_bump_mask;
    uint8_t           is_sm2;          /* 1 for ps_2_0 / ps_2_a / ps_2_b / ps_3_0 */
    uint16_t          tex_used_mask_16;
    ps9_info_t        info9;
    ps9_def_consts_t *def_consts9;
    dx8_ps_var_t      vars[MAX_DX8_PS_VARS];
    int               var_evict;
} dx8_ps_t;

typedef struct {
    DWORD vb_hdl;
    DWORD stride;
    int   is_um;
} dx8_stream_t;

typedef struct {
    int            used;
    DWORD          handle;
    uint32_t       rs_mask[8];
    DWORD          rs[256];
    uint32_t       tss_mask[8];
    DWORD          tss[8][32];
    uint32_t       xform_mask;
    float          m_world[MAX_WORLD_MATS][16];
    float          m_view[16];
    float          m_proj[16];
    float          m_tex[MAX_TEX_STAGES][16];
    int            has_material;
    D3DMATERIAL7   material;
    uint8_t        capture_all_lights;
    uint16_t       n_lights;
    sb_light_rec_t lights[MAX_SB_LIGHTS];
    int            has_vp;
    uint32_t       vp_x, vp_y, vp_w, vp_h;
    int            has_zrange;
    float          vp_minz, vp_maxz;
    uint32_t       clip_plane_mask;
    float          clip_planes[6][4];
    int            has_vs;
    DWORD          vs_hdl;
    int            has_ps;
    DWORD          ps_hdl;
    uint16_t       stream_mask;
    DWORD          stream_vb_hdl[VS8_MAX_STREAMS];
    DWORD          stream_stride[VS8_MAX_STREAMS];
    int            has_ib;
    DWORD          ib_hdl;
    DWORD          ib_stride;
    uint32_t       vs8_const_mask[3];
    float          vs8_consts[VS8_MAX_CONSTS][4];
    uint8_t        ps8_const_mask;
    float          ps8_consts[8][4];
} d3d_stateblock_t;

struct d3d_ctx {
    /* ==== HOT PER-DRAW CACHE LINES (UNCHANGED offsets for DX1-8 fast path!) ==== */
    int            used;
    int            is_dx7;
    DWORD          pid;
    DWORD          cur_pid;
    LPDDRAWI_DIRECTDRAW_LCL dd_lcl;
    HANDLE         hGpu;
    viogpu_ddhal_shm_t *shm;
    uint32_t       ctx_id;
    uint32_t       next_handle;

    uint32_t      *cb;
    uint32_t       cb_dwords;
    uint32_t       cb_max_dwords;
    uint8_t       *submit_buf;

    uint32_t       dirty;
    int            fb_dirty;
    int            rt_needs_upload;
    int            zs_needs_upload;
    int            vp_dirty;
    int            vp_is_rhw;
    uint32_t       cached_surf_gen;
    uint32_t       cached_tex_mod_gen;
    uint8_t        any_bound_sysmem_tex;
    uint8_t        samp_dirty_mask;
    uint16_t       tex_dirty_mask;
    uint8_t        ffp_tex_dirty;
    uint8_t        dyn_vb_cache_next;
    uint8_t        cur_zs_smask;
    uint8_t        bound_zs_smask;
    uint8_t        bound_blend_cmask;
    uint8_t        vb_buf_idx;
    uint8_t        vb_num_slots;
    uint8_t        ib_buf_idx;
    uint8_t        ib_num_slots;
    uint8_t        ubo_buf_idx;
    uint8_t        ubo_num_slots;
    uint8_t        dyn_vb_cache_any;
    uint32_t       pres_epoch;
    uint32_t       pres_last_epoch;
    uint32_t       pres_prev2_epoch;
    uint32_t       pres_done_epoch;
    uint32_t       vb_slot_epoch[DYN_RING_SLOTS];
    uint32_t       ib_slot_epoch[DYN_RING_SLOTS];
    uint32_t       ubo_slot_epoch[DYN_RING_SLOTS];
    uint32_t       vb_pend_start[DYN_RING_SLOTS];
    uint32_t       vb_pend_end[DYN_RING_SLOTS];
    uint32_t       ib_pend_start[DYN_RING_SLOTS];
    uint32_t       ib_pend_end[DYN_RING_SLOTS];
    uint32_t       ubo_pend_start[DYN_RING_SLOTS];
    uint32_t       ubo_pend_end[DYN_RING_SLOTS];

    d3d_surf_t    *rt_surf;
    d3d_surf_t    *zs_surf;
    d3d_surf_t    *bb_surf;
    d3d_surf_t    *bb_zs_surf;
    int            rt_is_rtt;
    uint32_t       rt_w, rt_h;
    uint32_t       active_rt_res_id;
    uint32_t       active_rt_surf_h;
    uint32_t       active_zs_surf_h;
    uint32_t       bb_zs_surf_h;
    int            bb_dirty_3d;
    int            bb_zs_dirty_3d;
    int            last_pres_valid;
    uint32_t       last_pres_fp;

    uint32_t       vb_res_id[DYN_RING_SLOTS];
    uint8_t       *vb_backing[DYN_RING_SLOTS];
    uint32_t       vb_cursor;
    uint32_t       vb_batch_start;
    uint32_t       ib_res_id[DYN_RING_SLOTS];
    uint8_t       *ib_backing[DYN_RING_SLOTS];
    uint32_t       ib_cursor;
    uint32_t       ib_batch_start;
    uint32_t       ubo_res_id[DYN_RING_SLOTS];
    uint8_t       *ubo_backing[DYN_RING_SLOTS];
    uint32_t       ubo_cursor;
    uint32_t       ubo_batch_start;
    uint32_t       bound_ubo_res;
    uint32_t       bound_ubo_off;
    uint32_t       bound_ubo_len;
    uint8_t        bound_ubo_owner;
    uint8_t        last_fs_has_bump;
    uint8_t        last_fs_has_fog;
    uint8_t        lights_list_dirty;
    uint32_t       vb_gen;

    uint32_t       bound_vb_n;
    uint32_t       bound_ib_res;
    uint32_t       bound_ib_stride;
    uint32_t       bound_ib_off;
    uint32_t       bound_blend;
    uint32_t       bound_dsa;
    uint32_t       bound_stencil_ref;
    uint32_t       bound_rs;
    uint32_t       bound_ve;
    uint32_t       bound_vs;
    uint32_t       bound_fs;

    DWORD          dx_version;
    DWORD          cur_vs_hdl;
    DWORD          cur_ps_hdl;
    dx8_vs_t      *cur_vs_obj;
    dx8_ps_t      *cur_ps_obj;
    DWORD          ib_hdl;
    DWORD          ib_stride;
    d3d_stateblock_t *rec_sb;
    int            rec_sb_failed;
    uint32_t       wrap_active_mask;
    int            legacy_modulate_alpha;

    DWORD          last_draw_fvf;
    int            last_draw_is_pts;
    int            last_draw_is_rhw;
    DWORD          last_draw_decl_hdl;
    dx8_vs_t      *last_draw_prog_vs;
    dx8_ps_t      *last_draw_prog_ps;
    uint8_t        last_tex_kind[MAX_TEX_STAGES];
    uint8_t        last_ck_mask;
    uint8_t        last_any_ck;
    uint8_t        last_tex0_alpha;
    uint16_t       last_bump_modes;
    uint8_t        last_proj_mask;
    uint8_t        last_fs_fog_en;
    uint8_t        last_fs_fog_mode;

    uint32_t       vp_x, vp_y, vp_w, vp_h;
    float          vp_minz, vp_maxz;
    float          vp_inv_w, vp_neg_inv_h;
    uint32_t       vp_inv_cached_w, vp_inv_cached_h;
    uint32_t       last_vp_x, last_vp_y, last_vp_w, last_vp_h;

    int            mat_world0_dirty;
    int            mat_vp_dirty;
    int            mat_view_dirty;
    int            vs_const_dirty;
    int            vs_const_mode;
    uint32_t       vs_const_uploaded_n;
    uint32_t       vs_dirty_mask;
    uint32_t       vs_texmat_dirty_mask;
    uint8_t        vs_world1_dirty_mask;
    uint8_t        vs_world1_it_dirty_mask;
    uint32_t       vs_pal_dirty_mask;
    uint32_t       vs_pal_it_dirty_mask;

    uint8_t        ffp_vs_meta_valid;
    uint8_t        ffp_vs_is_rhw;
    uint8_t        ffp_vs_vb_cnt;
    uint8_t        ffp_vs_indexed_blend;
    uint8_t        ffp_vs_do_light;
    uint8_t        ffp_vs_nlights;
    uint8_t        ffp_vs_need_w1_mask;
    uint8_t        ffp_vs_need_w1_it_mask;
    uint32_t       ffp_vs_need_tex_mask;
    uint32_t       ffp_vs_needed_groups;
    uint32_t       ffp_vs_need_n;
    int            ffp_vs_want_mode;

    int            fs_const_valid;
    uint32_t       fs_const_uploaded_n;
    int            fs_bump_dirty;
    int            fs_fog_dirty;
    DWORD          last_tfactor;
    DWORD          last_fog_color;
    int            vs8_consts_dirty;
    uint16_t       vs8_dirty_min;
    int            ps8_consts_dirty;
    uint8_t        last_ps8_need_n;
    int            clip_state_dirty;
    uint32_t       last_vs8_vw;
    uint32_t       last_vs8_vh;
    uint32_t       last_vs8_pmin;
    uint32_t       last_vs8_pmax;
    uint32_t       last_vs8_aux_slot;
    uint8_t        last_vs8_had_defs;
    dx8_vs_t      *last_vs8_def_obj;
    uint32_t       cached_pt_pmin_rs;
    uint32_t       cached_pt_pmax_rs;
    uint32_t       cached_pt_pmin_u;
    uint32_t       cached_pt_pmax_u;
    uint8_t        cached_pt_valid;

    DWORD          last_fvf_val;
    int            last_fvf_indexed;
    int            last_fvf_valid;
    uint32_t       static_vb_seq;
    uint32_t       frame_seq;

    ctx_bound_vb_t     bound_vb[VS8_MAX_STREAMS];
    uint32_t           bound_samp[MAX_TEX_STAGES];
    uint32_t           bound_sview[MAX_TEX_STAGES];
    dx8_stream_t       streams[VS8_MAX_STREAMS];
    ctx_dyn_vb_cache_t dyn_vb_cache[VS8_MAX_STREAMS];
    ctx_vb_cache_t     stream_vb_cache[VS8_MAX_STREAMS];
    ctx_vb_cache_t     ib_vb_cache;
    ctx_vb_cache_t     vb_fp_cache[VB_FP_CACHE_SIZE];
    ctx_ib_range_t     ib_range_cache[IB_RANGE_CACHE_SIZE];

    DWORD              tex_surf_hdl[MAX_TEX_STAGES];
    d3d_surf_t        *tex_surf_ptr[MAX_TEX_STAGES];
    DWORD              stream_surf_hdl[VS8_MAX_STREAMS];
    d3d_surf_t        *stream_surf_ptr[VS8_MAX_STREAMS];
    DWORD              ib_surf_hdl;
    d3d_surf_t        *ib_surf_ptr;
    DWORD              surf_hdl_cache_h[SURF_HDL_CACHE_SIZE];
    d3d_surf_t        *surf_hdl_cache_p[SURF_HDL_CACHE_SIZE];

    fvf_layout_t       last_fvf_layout;

    uint32_t       blend_mru_s0, blend_mru_s2, blend_mru_h;
    uint32_t       dsa_mru_k0, dsa_mru_k1, dsa_mru_k2, dsa_mru_h;
    uint32_t       rs_mru_s0, rs_mru_zbias, rs_mru_s3, rs_mru_pts, rs_mru_sp, rs_mru_h;
    uint32_t       samp_mru_s0, samp_mru_bc, samp_mru_lb, samp_mru_minl, samp_mru_maxl, samp_mru_h;
    uint32_t       ve_mru_key, ve_mru_h;
    uint32_t       vs_mru_k[VS_KEY_DWORDS];
    uint32_t       vs_mru_h;
    uint32_t       fs_mru_w[FS_KEY_DWORDS];
    uint32_t       fs_mru_h;

    DWORD          rs[256];
    DWORD          tss[8][32];
    float          m_world[MAX_WORLD_MATS][16];
    float          m_view[16];
    float          m_proj[16];
    float          m_tex[MAX_TEX_STAGES][16];
    float          m_vp[16];
    float          m_wvp[16];
    float          eye_w[3];
    float          view_dir_w[3];
    D3DMATERIAL7   material;
    float          clip_planes[6][4];
    float          vs8_consts[VS8_MAX_CONSTS][4];
    float          ps8_consts[8][4];
    uint32_t       ps8_clamped_u[32];

    const uint8_t *ds_base[VS8_MAX_STREAMS];
    uint32_t       ds_stride[VS8_MAX_STREAMS];
    uint32_t       ds_bufsz[VS8_MAX_STREAMS];
    uint32_t       ds_res[VS8_MAX_STREAMS];
    uint32_t       ds_off[VS8_MAX_STREAMS];
    uint32_t       ds_svb_res[VS8_MAX_STREAMS];
    uint32_t       ds_svb_sz[VS8_MAX_STREAMS];
    uint32_t       ds_blo[VS8_MAX_STREAMS];
    uint32_t       ds_vbytes[VS8_MAX_STREAMS];
    uint32_t       ds_fp[VS8_MAX_STREAMS];
    uint32_t       ds_tgen[VS8_MAX_STREAMS];

    uint32_t       vs_cbuf[VS_CONST_MAX_VECS * 4u];

    LPDDRAWI_DDRAWSURFACE_LCL last_rt_lcl;
    LPDDRAWI_DDRAWSURFACE_LCL last_bb_lcl;
    LPDDRAWI_DDRAWSURFACE_LCL last_zs_lcl;
    DWORD          last_rt_hdl;
    DWORD          last_bb_hdl;
    DWORD          last_zs_hdl;

    uint32_t       bb_w, bb_h;
    uint32_t       bb_res_id;
    uint32_t      *bb_backing;
    uint32_t       bb_surf_h;
    uint32_t       bb_sview;
    uint32_t       pres_res_id;
    uint32_t       pres_surf_h;
    uint32_t       pres_w, pres_h;
    uint32_t       bb_zs_res_id;
    uint32_t      *bb_zs_backing;
    uint32_t       bb_zs_backing_sz;
    int            bb_zs_needs_zero;

    uint32_t       gamma_lut_res;
    uint32_t      *gamma_lut_backing;
    uint32_t       gamma_lut_sview;
    uint32_t       gamma_lut_gen;
    uint32_t       gamma_vs;
    uint32_t       gamma_fs;
    uint32_t       gamma_samp;

    uint32_t       white_res_id;
    uint32_t      *white_backing;
    uint32_t       white_sview;
    uint32_t       black_res_id;
    uint32_t      *black_backing;
    uint32_t       black_sview;
    uint32_t       ps_fallback_fs;

    uint32_t       clear_vs;
    uint32_t       clear_fs;
    uint32_t       clear_ve;
    uint32_t       clear_rs;
    uint32_t       clear_blend[2];
    uint32_t       clear_dsa[4];

    d3d_stateblock_t *sbs;
    d3d_dp2_pal_t    *dp2_pals;
    dx8_vs_t         *vs_objs;
    dx8_ps_t         *ps_objs;
    uint32_t          vs_alloc_hint;
    uint32_t          ps_alloc_hint;

    d3d_light_slot_t lights[MAX_LIGHT_SLOTS];
    uint16_t         active_lights[MAX_LIGHT_SLOTS];
    int              num_active_lights;
    int              prev_active_light_n;
    uint32_t         prev_active_light_sig;

    cache_blend_t  blend_cache[STATE_CACHE_SIZE];
    int            blend_n;
    cache_u96_t    dsa_cache[STATE_CACHE_SIZE];
    int            dsa_n;
    cache_rs_t     rs_cache[STATE_CACHE_SIZE];
    int            rs_n;
    cache_samp_t   samp_cache[STATE_CACHE_SIZE];
    int            samp_n;
    cache_u32_t    ve_cache[STATE_CACHE_SIZE];
    int            ve_n;
    cache_vs_t     vs_cache[VS_CACHE_SIZE];
    int            vs_n;
    cache_fs_t     fs_cache[FS_CACHE_SIZE];
    int            fs_n;

    d3d_static_vb_t static_vbs[MAX_STATIC_VBS];
    uint16_t        static_vb_ht[STATIC_VB_HT_SIZE];
    uint16_t        static_vb_free[MAX_STATIC_VBS];
    int             static_vb_free_top;
    int             static_vb_hi;
    uint32_t        static_vb_bytes;
    uint32_t        static_ib_bytes;

    uint16_t        vs_ht[VS8_HT_SIZE];
    uint16_t        ps_ht[PS8_HT_SIZE];

    uint32_t        zombie_res[MAX_ZOMBIE_RES];
    uint32_t        zombie_epoch[MAX_ZOMBIE_RES];
    uint32_t        zombie_backing[MAX_ZOMBIE_RES];
    uint32_t        zombie_n;
    uint32_t        zombie_bytes;

    /* Native DX9.0c per-context extension (NULL on DX1-DX8.1 -> 0 bytes, 0 cycles!) */
    struct d3d_dx9_state *dx9;

    char            tgsi_scratch[32768];
};

/* ============================================================================
 * Shared Inline Utilities (zero-CRT, identical across viogpud3d.c & viogpu_dx9.c)
 * ============================================================================ */
static inline uint32_t f2u(float f) {
    union { float f; uint32_t u; } v;
    v.f = f;
    return v.u;
}

static inline float u2f(uint32_t u) {
    union { float f; uint32_t u; } v;
    v.u = u;
    return v.f;
}

static inline uint32_t hash_dwords(const uint32_t *p, uint32_t n) {
    uint32_t h = 2166136261u, i;
    for (i = 0u; i < n; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static inline uint32_t d3d_align_up_stride(uint32_t cursor, uint32_t stride) {
    if (stride <= 1u) return cursor;
    if ((stride & (stride - 1u)) == 0u) return (cursor + stride - 1u) & ~(stride - 1u);
    {
        uint32_t rem = cursor % stride;
        return rem ? (cursor + (stride - rem)) : cursor;
    }
}

static inline int d3d_stride_div_exact(uint32_t off, uint32_t stride, uint32_t *out_q) {
    if (stride == 0u) return 0;
    if (off == 0u) { *out_q = 0u; return 1; }
    if ((stride & (stride - 1u)) == 0u) {
        if (off & (stride - 1u)) return 0;
        *out_q = off >> __builtin_ctz(stride);
        return 1;
    }
    if ((off % stride) != 0u) return 0;
    *out_q = off / stride;
    return 1;
}

/* SSE2-accelerated vec4 (16-byte) diff finder: returns first differing vec4 index [0..nvec-1], or nvec if equal! */
static inline uint32_t d3d_memdiff_vec4(const void *a, const void *b, uint32_t nvec) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    uint32_t i;
#ifdef __SSE2__
    __m128i z = _mm_setzero_si128();
    for (i = 0u; i < nvec; i++) {
        __m128i x = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(pa + (i << 4))),
                                  _mm_loadu_si128((const __m128i *)(pb + (i << 4))));
        if (_mm_movemask_epi8(_mm_cmpeq_epi8(x, z)) != 0xFFFF) return i;
    }
#else
    for (i = 0u; i < nvec; i++) {
        const uint32_t *ua = (const uint32_t *)(pa + (i << 4));
        const uint32_t *ub = (const uint32_t *)(pb + (i << 4));
        if (ua[0] != ub[0] || ua[1] != ub[1] || ua[2] != ub[2] || ua[3] != ub[3]) return i;
    }
#endif
    return nvec;
}

/* 16-entry associative dynamic VB ring cache (avoids re-uploads on multi-pass dynamic VBs!) */
static inline int ctx_dyn_vb_cache_find(const d3d_ctx_t *ctx, uint32_t fp, uint32_t gen,
                                        uint32_t stride, uint32_t blo, uint32_t bhi,
                                        uint32_t *out_ring_off) {
    uint32_t i;
    uint8_t bidx;
    if (!ctx->dyn_vb_cache_any) return 0;
    bidx = ctx->vb_buf_idx;
    for (i = 0u; i < VS8_MAX_STREAMS; i++) {
        const ctx_dyn_vb_cache_t *dc = &ctx->dyn_vb_cache[i];
        if (dc->valid && dc->buf_idx == bidx && dc->fp == fp && dc->gen == gen &&
            dc->stride == stride && blo >= dc->lo && bhi <= dc->hi) {
            *out_ring_off = dc->ring_off + (blo - dc->lo);
            return 1;
        }
    }
    return 0;
}

static inline void ctx_dyn_vb_cache_put(d3d_ctx_t *ctx, uint32_t fp, uint32_t gen,
                                        uint32_t stride, uint32_t blo, uint32_t bhi,
                                        uint32_t ring_off) {
    uint32_t idx = ctx->dyn_vb_cache_next;
    ctx_dyn_vb_cache_t *dc = &ctx->dyn_vb_cache[idx];
    ctx->dyn_vb_cache_next = (uint8_t)((idx + 1u) & (VS8_MAX_STREAMS - 1u));
    dc->fp       = fp;
    dc->gen      = gen;
    dc->lo       = blo;
    dc->hi       = bhi;
    dc->ring_off = ring_off;
    dc->stride   = stride;
    dc->buf_idx  = ctx->vb_buf_idx;
    dc->valid    = 1u;
    ctx->dyn_vb_cache_any = 1u;
}

/* ============================================================================
 * Internal Functions Exported by viogpud3d.c for viogpu_dx9.c
 * ============================================================================ */
void     d3d_zero(void *p, uint32_t n);
void     d3d_memcpy(void *dst, const void *src, uint32_t n);
void     d3d_memmove(void *dst, const void *src, uint32_t n);
void     d3d_dbg_event(const char *tag, uint32_t a, uint32_t b, uint32_t c);

void     cb_flush_ex(d3d_ctx_t *ctx, int sync_drain);
void     cb_flush(d3d_ctx_t *ctx);
void     cb_destroy_object(d3d_ctx_t *ctx, uint32_t obj_type, uint32_t handle);
void     cb_create_shader(d3d_ctx_t *ctx, uint32_t handle, uint32_t shader_type, const char *tgsi);
void     cb_inline_write_tex_box(d3d_ctx_t *ctx, uint32_t res_id, uint32_t level,
                                 uint32_t x, uint32_t y, uint32_t z,
                                 uint32_t w, uint32_t h, uint32_t d,
                                 uint32_t stride, uint32_t layer_stride,
                                 const void *src, uint32_t bytes);

static inline void cb_ensure(d3d_ctx_t *ctx, uint32_t need) {
    if (__builtin_expect(ctx->cb_dwords + need > ctx->cb_max_dwords, 0)) cb_flush(ctx);
}

static inline uint32_t *cb_alloc(d3d_ctx_t *ctx, uint32_t n) {
    uint32_t *p;
    if (__builtin_expect(ctx->cb_dwords + n > ctx->cb_max_dwords, 0)) cb_flush(ctx);
    p = &ctx->cb[ctx->cb_dwords];
    ctx->cb_dwords += n;
    return p;
}

static inline void cb_push(d3d_ctx_t *ctx, uint32_t v) {
    ctx->cb[ctx->cb_dwords++] = v;
}

/* Inline zero-scan single-stream static VBO & static IB binders (skip dynamic ring epoch loop!) */
static inline void ctx_set_vertex_buffer1_static(d3d_ctx_t *ctx, uint32_t res_id,
                                                 uint32_t stride, uint32_t offset) {
    if (__builtin_expect(ctx->bound_vb_n == 1u &&
                         ctx->bound_vb[0].res_id == res_id &&
                         ctx->bound_vb[0].stride == stride &&
                         ctx->bound_vb[0].offset == offset, 1)) {
        return;
    }
    {
        uint32_t *p = cb_alloc(ctx, 4u);
        p[0] = VIRGL_CMD0(VIRGL_CCMD_SET_VERTEX_BUFFERS, 0u, 3u);
        p[1] = stride;
        p[2] = offset;
        p[3] = res_id;
        ctx->bound_vb[0].res_id = res_id;
        ctx->bound_vb[0].stride = stride;
        ctx->bound_vb[0].offset = offset;
        ctx->bound_vb_n = 1u;
    }
}

static inline void ctx_set_index_buffer_static(d3d_ctx_t *ctx, uint32_t res_id,
                                               uint32_t stride, uint32_t offset) {
    if (__builtin_expect(ctx->bound_ib_res == res_id &&
                         ctx->bound_ib_stride == stride &&
                         ctx->bound_ib_off == offset, 1)) {
        return;
    }
    {
        uint32_t *p = cb_alloc(ctx, 4u);
        p[0] = VIRGL_CMD0(VIRGL_CCMD_SET_INDEX_BUFFER, 0u, 3u);
        p[1] = res_id;
        p[2] = stride;
        p[3] = offset;
        ctx->bound_ib_res    = res_id;
        ctx->bound_ib_stride = stride;
        ctx->bound_ib_off    = offset;
    }
}

static inline void ctx_record_draw_prims(d3d_ctx_t *ctx, uint32_t pipe_prim, uint32_t prim_count) {
    viogpu_ddhal_shm_t *shm = ctx->shm;
    if (__builtin_expect(shm != NULL, 1)) {
        shm->d3d_draw_count++;
        if (pipe_prim == PIPE_PRIM_TRIANGLES || pipe_prim == PIPE_PRIM_TRIANGLE_STRIP ||
            pipe_prim == PIPE_PRIM_TRIANGLE_FAN) {
            shm->d3d_tri_count += prim_count;
        }
    }
}

int      gpu_create_res_3d(d3d_ctx_t *ctx, uint32_t target, uint32_t fmt, uint32_t bind,
                           uint32_t w, uint32_t h, uint32_t d, uint32_t array_size, uint32_t last_level,
                           uint32_t backing_sz, viogpu_res_info_t *out);
int      gpu_create_res_arr(d3d_ctx_t *ctx, uint32_t target, uint32_t fmt, uint32_t bind,
                            uint32_t w, uint32_t h, uint32_t array_size, uint32_t last_level,
                            uint32_t backing_sz, viogpu_res_info_t *out);
int      gpu_create_res_ex(d3d_ctx_t *ctx, uint32_t target, uint32_t fmt, uint32_t bind,
                           uint32_t w, uint32_t h, uint32_t last_level,
                           uint32_t backing_sz, viogpu_res_info_t *out);
void     gpu_destroy_res(d3d_ctx_t *ctx, uint32_t res_id);
void     ctx_defer_destroy_res(d3d_ctx_t *ctx, uint32_t res_id, uint32_t backing_bytes);
void     gpu_xfer_to_3d_box(d3d_ctx_t *ctx, uint32_t res_id, uint32_t level,
                            uint32_t x, uint32_t y, uint32_t z,
                            uint32_t w, uint32_t h, uint32_t d,
                            uint32_t stride, uint32_t layer_stride, uint32_t off);
void     gpu_xfer_from_3d_box(d3d_ctx_t *ctx, uint32_t res_id, uint32_t level,
                              uint32_t x, uint32_t y, uint32_t z,
                              uint32_t w, uint32_t h, uint32_t d,
                              uint32_t stride, uint32_t layer_stride, uint32_t off);

DWORD    dxver_tbl_get(DWORD pid);
void     dxver_tbl_set(DWORD pid, DWORD ver);
void     viogpu_d3d_bump_tex_mod_gen(void);
void     viogpu_d3d_fill_caps8(MY_D3DCAPS8 *c);

d3d_surf_t *find_surf_by_handle(LPDDRAWI_DIRECTDRAW_LCL dd_lcl, DWORD handle);
int      surf_ensure_gpu_tex(d3d_ctx_t *ctx, d3d_surf_t *ts, int require_rt, int want_ck,
                             LPDDRAWI_DDRAWSURFACE_LCL *out_mips, uint32_t *out_nmips);
uint32_t surf_ensure_zs_gpu(d3d_ctx_t *ctx, d3d_surf_t *zs, uint32_t min_w, uint32_t min_h);
void     surf_release_gpu_tex(d3d_surf_t *s);
uint32_t surf_fill_mip_snaps(const d3d_surf_t *s, LPDDRAWI_DDRAWSURFACE_LCL fallback_lcl,
                             d3d_mip_snap_t out[12]);
void     surf_readback_rtt_to_ddraw(d3d_surf_t *s);
void     surf_readback_zs_to_ddraw(d3d_surf_t *s);
void     ctx_sync_bb_to_ddraw(d3d_ctx_t *ctx);
void     ctx_sync_bb_zs_to_ddraw(d3d_ctx_t *ctx, LPDDRAWI_DDRAWSURFACE_LCL fallback_lcl);
int      ctx_ensure_bb_size(d3d_ctx_t *ctx, uint32_t w, uint32_t h);
int      ctx_set_render_target(d3d_ctx_t *ctx, d3d_surf_t *new_rt, d3d_surf_t *new_zs);
void     ctx_bind_fb(d3d_ctx_t *ctx);
void     ctx_unbind_rtt_from_samplers(d3d_ctx_t *ctx, d3d_surf_t *rtt_owner);
void     viogpu_d3d_mark_rt_dirty(d3d_ctx_t *ctx);
void     viogpu_d3d_mark_zs_dirty(d3d_ctx_t *ctx);

int      ddpf_to_native_virgl_fmt(const DDPIXELFORMAT *pf, int is_rtt, int is_vol, int ck_en,
                                  uint32_t *out_pipe_fmt, uint32_t *out_swizzle,
                                  uint32_t *out_elem_or_blk, int *out_is_dxt,
                                  int *out_is_snorm);
void     tex_upload_subbox(d3d_ctx_t *ctx, d3d_surf_t *ts, uint32_t lv,
                           uint32_t bx, uint32_t by, uint32_t bz,
                           uint32_t bw, uint32_t bh, uint32_t bd,
                           uint32_t full_w, uint32_t full_h,
                           const uint8_t *src_base, uint32_t spitch, uint32_t slice_pitch,
                           LPDDRAWI_DDRAWSURFACE_LCL ck_lcl,
                           const PALETTEENTRY *pal, int pal_has_alpha, int want_ck,
                           int *flushed_for_dma);
void     convert_ddpf_to_bgra8(const DDPIXELFORMAT *pf, LPDDRAWI_DDRAWSURFACE_LCL ck_lcl,
                               const PALETTEENTRY *pal, int pal_has_alpha,
                               const uint8_t *src, uint32_t spitch, uint32_t *dst,
                               uint32_t w, uint32_t h, int want_ck);
int      ddpf_compatible(const DDPIXELFORMAT *a, const DDPIXELFORMAT *b);
uint32_t ddpf_bytes_per_pixel(const DDPIXELFORMAT *pf);

uint32_t fvf_stride(DWORD fvf);
void     parse_fvf_layout(DWORD fvf, int indexed_en, fvf_layout_t *L);
int      dx8_prim_to_pipe_vcount_ext(DWORD primType, DWORD primCount,
                                     uint32_t *out_pipe, uint32_t *out_vcount);
int      dx8_resolve_stream(d3d_ctx_t *ctx, const D3DHAL_DRAWPRIMITIVES2DATA *pd,
                            uint32_t s, uint32_t min_bytes,
                            const uint8_t **out_base, uint32_t *out_stride, uint32_t *out_bufsz,
                            uint32_t *out_svb_res, uint32_t *out_svb_sz,
                            uint32_t *out_fp, uint32_t *out_tgen);
int      ctx_try_get_static_buf_by_fp_cached(d3d_ctx_t *ctx, uint32_t vb_fp,
                                             LPDDRAWI_DDRAWSURFACE_LCL lcl,
                                             const uint8_t *cpu_base, int is_ib,
                                             ctx_vb_cache_t *cache,
                                             uint32_t *out_res_id, uint32_t *out_size,
                                             uint32_t *out_track_gen, uint32_t *out_uploaded_gen);
void     viogpu_d3d_scan_ib_minmax(d3d_ctx_t *ctx, uint32_t sib_res, uint32_t sib_ug,
                                   uint32_t start_idx_bytes, const uint8_t *ib_ptr,
                                   uint32_t icount, uint32_t ib_stride,
                                   uint32_t *out_min, uint32_t *out_max);
void    *begin_ib_write(d3d_ctx_t *ctx, uint32_t ib_off, uint32_t ibytes,
                        int *out_is_inline, uint32_t *out_ndw);
void     end_ib_write(d3d_ctx_t *ctx, uint32_t ib_off, uint32_t ibytes,
                      int is_inline, uint32_t ndw);
void     viogpu_d3d_dyn_vb_write(d3d_ctx_t *ctx, uint32_t vb_off, const void *src, uint32_t bytes);
void     gpu_drain_and_reset_vb(d3d_ctx_t *ctx);
void     gpu_drain_and_reset_ib(d3d_ctx_t *ctx);
void     gpu_drain_and_reset_ubo(d3d_ctx_t *ctx);
void     ctx_set_vertex_buffers(d3d_ctx_t *ctx, uint32_t n,
                                const uint32_t *res, const uint32_t *stride, const uint32_t *off);
void     viogpu_d3d_set_vertex_buffer1(d3d_ctx_t *ctx, uint32_t res_id, uint32_t stride, uint32_t off);
void     viogpu_d3d_set_index_buffer(d3d_ctx_t *ctx, uint32_t res_id, uint32_t stride, uint32_t off);
void     viogpu_d3d_bind_pipeline_ext(d3d_ctx_t *ctx, DWORD fvf, const fvf_layout_t *L,
                                      uint32_t pipe_prim, dx8_vs_t *prog_vs, dx8_vs_t *decl_vs);
void     viogpu_d3d_record_draw_stats(d3d_ctx_t *ctx, uint32_t pipe_prim, uint32_t count);
int      ctx_should_skip_point_draw(const d3d_ctx_t *ctx, uint32_t pipe_prim,
                                    const fvf_layout_t *L, const dx8_vs_t *prog_vs);
d3d_surf_t *viogpu_d3d_get_ib_surf(d3d_ctx_t *ctx, DWORD handle);
uint32_t viogpu_d3d_blend_to_pipe(DWORD b);
uint32_t viogpu_d3d_blendop_to_pipe(DWORD op);
uint32_t viogpu_d3d_cmp_to_pipe(DWORD c);
uint32_t viogpu_d3d_stencil_op_to_pipe(DWORD op);
uint32_t viogpu_d3d_zs_stencil_mask(const d3d_ctx_t *ctx);
uint32_t ctx_get_or_create_blend_cso(d3d_ctx_t *ctx, uint32_t b_s0, uint32_t s2);
uint32_t viogpu_d3d_sync_tex_stage(d3d_ctx_t *ctx, int stage, uint32_t *out_sv, int *out_is_sysmem);
uint32_t viogpu_d3d_get_sampler_handle(d3d_ctx_t *ctx, int stage, uint32_t tk_s,
                                       const uint32_t *protect_hs, uint32_t n_protect);

#ifdef VIOGPU_PROF
typedef struct {
    uint32_t t1, t2, t3, t4, ni;
    uint32_t m_svb, m_sib, m_bnd;
    uint32_t ve_hit, ve_miss;
    uint32_t vbo_1, vbo_m, vbo_miss;
    uint32_t ubo_vs, ubo_ps;
    uint32_t vb_drain, ib_drain, ubo_drain;
} dx9_prof_t;
extern dx9_prof_t g_dx9_prof;
#endif

#endif /* VIOGPU_D3D_INT_H */
