/*
 * viogpu_glide_core.h - Clean-Room MIT 3dfx Glide 2.x / 3.x Core Engine on VirGL
 *
 * Shared internal state, canonical hardware-independent enums, and VirGL
 * backend interface used by both glide2x.dll and glide3x.dll on Windows 98 SE
 * over \\.\VIOGPU9 (VirtIO-GPU 1.0 + VirGL 3D).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef VIOGPU_GLIDE_CORE_H
#define VIOGPU_GLIDE_CORE_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include "virtio_gpu.h"
#include "viogpu_ioctl.h"
#include "virgl_gl.h"

/* ---- Basic Glide ABI scalar types (x86 Win32) ---- */
typedef uint8_t   FxU8;
typedef int8_t    FxI8;
typedef uint16_t  FxU16;
typedef int16_t   FxI16;
typedef uint32_t  FxU32;
typedef int32_t   FxI32;
typedef int       FxBool;
typedef float     FxFloat;
typedef uint32_t  GrColor_t;
typedef uint8_t   GrAlpha_t;
typedef uint32_t  GrMipMapId_t;
typedef uint8_t   GrFog_t;
typedef uint32_t  GrContext_t;
typedef void (__cdecl *GrErrorCallbackFnc_t)(const char *string, FxBool fatal);

#define FXTRUE  1
#define FXFALSE 0

/* ---- TMU & Cache Geometry ---- */
#define GLIDE_NUM_TMUS          2u
#define GLIDE_TMU_MEM_BYTES     (4u * 1024u * 1024u) /* 4 MB per TMU (Voodoo2/3) */
#define GLIDE_FOG_TABLE_SIZE    64u
#define GLIDE_GAMMA_ENTRIES     256u
#define GLIDE_MAX_MIPMAPS       1024u

/* VirGL command buffer & dynamic VB ring sizing */
#define GLIDE_CB_PREFIX_DW      128u
#define GLIDE_CB_MAX_DW         32768u
#define GLIDE_VB_RING_SLOTS     4u
#define GLIDE_VB_SLOT_BYTES     (512u * 1024u)
#define GLIDE_BATCH_MAX_VERTS   2048u

/* Caches */
#define GLIDE_TEX_CACHE_SIZE    1024u
#define GLIDE_TEX_HASH_BUCKETS  2048u
#define GLIDE_FS_CACHE_SIZE     128u
#define GLIDE_BLEND_CACHE_SIZE  64u
#define GLIDE_DSA_CACHE_SIZE    64u
#define GLIDE_RS_CACHE_SIZE     64u
#define GLIDE_SAMP_CACHE_SIZE   64u
#define GLIDE_ZOMBIE_MAX        512u

/* ---- Canonical Glide Constants (shared across Glide 2.x & 3.x) ---- */
#define G_COMBINE_FUNC_ZERO                             0x00u
#define G_COMBINE_FUNC_LOCAL                            0x01u
#define G_COMBINE_FUNC_LOCAL_ALPHA                      0x02u
#define G_COMBINE_FUNC_SCALE_OTHER                      0x03u
#define G_COMBINE_FUNC_SCALE_OTHER_ADD_LOCAL            0x04u
#define G_COMBINE_FUNC_SCALE_OTHER_ADD_LOCAL_ALPHA      0x05u
#define G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL          0x06u
#define G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL_ADD_LOCAL 0x07u
#define G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL_ADD_LOCAL_ALPHA 0x08u
#define G_COMBINE_FUNC_SCALE_MINUS_LOCAL_ADD_LOCAL      0x09u
#define G_COMBINE_FUNC_SCALE_MINUS_LOCAL_ADD_LOCAL_ALPHA 0x10u

#define G_COMBINE_FACTOR_ZERO                           0x00u
#define G_COMBINE_FACTOR_LOCAL                          0x01u
#define G_COMBINE_FACTOR_OTHER_ALPHA                    0x02u
#define G_COMBINE_FACTOR_LOCAL_ALPHA                    0x03u
#define G_COMBINE_FACTOR_TEXTURE_ALPHA                  0x04u
#define G_COMBINE_FACTOR_TEXTURE_RGB                    0x05u /* or LOD_FRACTION for TMU */
#define G_COMBINE_FACTOR_ONE                            0x08u
#define G_COMBINE_FACTOR_ONE_MINUS_LOCAL                0x09u
#define G_COMBINE_FACTOR_ONE_MINUS_OTHER_ALPHA          0x0Au
#define G_COMBINE_FACTOR_ONE_MINUS_LOCAL_ALPHA          0x0Bu
#define G_COMBINE_FACTOR_ONE_MINUS_TEXTURE_ALPHA        0x0Cu
#define G_COMBINE_FACTOR_ONE_MINUS_LOD_FRACTION         0x0Du

#define G_COMBINE_LOCAL_ITERATED                        0x00u
#define G_COMBINE_LOCAL_CONSTANT                        0x01u
#define G_COMBINE_LOCAL_DEPTH                           0x02u

#define G_COMBINE_OTHER_ITERATED                        0x00u
#define G_COMBINE_OTHER_TEXTURE                         0x01u
#define G_COMBINE_OTHER_CONSTANT                        0x02u

#define G_BLEND_ZERO                                    0x00u
#define G_BLEND_SRC_ALPHA                               0x01u
#define G_BLEND_SRC_COLOR                               0x02u
#define G_BLEND_DST_ALPHA                               0x03u
#define G_BLEND_ONE                                     0x04u
#define G_BLEND_ONE_MINUS_SRC_ALPHA                     0x05u
#define G_BLEND_ONE_MINUS_SRC_COLOR                     0x06u
#define G_BLEND_ONE_MINUS_DST_ALPHA                     0x07u
#define G_BLEND_SAME_COLOR_EXT                          0x08u
#define G_BLEND_ONE_MINUS_SAME_COLOR_EXT                0x09u
#define G_BLEND_ALPHA_SATURATE                          0x0Fu /* PREFOG_COLOR as dst */

#define G_COLORFMT_ARGB                                 0x00u
#define G_COLORFMT_ABGR                                 0x01u
#define G_COLORFMT_RGBA                                 0x02u
#define G_COLORFMT_BGRA                                 0x03u

#define G_ORIGIN_UPPER_LEFT                             0x00u
#define G_ORIGIN_LOWER_LEFT                             0x01u
#define G_ORIGIN_ANY                                    0xFFu

#define G_CULL_DISABLE                                  0x00u
#define G_CULL_NEGATIVE                                 0x01u
#define G_CULL_POSITIVE                                 0x02u

#define G_DEPTH_DISABLE                                 0x00u
#define G_DEPTH_ZBUFFER                                 0x01u
#define G_DEPTH_WBUFFER                                 0x02u
#define G_DEPTH_ZBUFFER_BIAS                            0x03u
#define G_DEPTH_WBUFFER_BIAS                            0x04u

/* Canonical internal fog mode (normalized from Glide 2.x & 3.x) */
#define G_FOG_DISABLE                                   0x00u
#define G_FOG_WITH_ITERATED_ALPHA                       0x01u
#define G_FOG_WITH_TABLE_W                              0x02u
#define G_FOG_WITH_ITERATED_Z                           0x03u
#define G_FOG_WITH_TABLE_FOGCOORD                       0x04u
#define G_FOG_MULT2                                     0x100u
#define G_FOG_ADD2                                      0x200u

#define G_BUFFER_FRONTBUFFER                            0x00u
#define G_BUFFER_BACKBUFFER                             0x01u
#define G_BUFFER_AUXBUFFER                              0x02u
#define G_BUFFER_DEPTHBUFFER                            0x03u
#define G_BUFFER_ALPHABUFFER                            0x04u
#define G_BUFFER_TRIPLEBUFFER                           0x05u

#define G_LFB_READ_ONLY                                 0x00u
#define G_LFB_WRITE_ONLY                                0x01u
#define G_LFB_NOIDLE                                    0x10u

#define G_LFBWRITEMODE_565                              0x00u
#define G_LFBWRITEMODE_555                              0x01u
#define G_LFBWRITEMODE_1555                             0x02u
#define G_LFBWRITEMODE_888                              0x04u
#define G_LFBWRITEMODE_8888                             0x05u
#define G_LFBWRITEMODE_Z32                              0x08u
#define G_LFBWRITEMODE_565_DEPTH                        0x0Cu
#define G_LFBWRITEMODE_555_DEPTH                        0x0Du
#define G_LFBWRITEMODE_1555_DEPTH                       0x0Eu
#define G_LFBWRITEMODE_ZA16                             0x0Fu
#define G_LFBWRITEMODE_RLE16                            0x80u
#define G_LFBWRITEMODE_ANY                              0xFFu

#define G_TEXFMT_RGB_332                                0x00u
#define G_TEXFMT_YIQ_422                                0x01u
#define G_TEXFMT_ALPHA_8                                0x02u
#define G_TEXFMT_INTENSITY_8                            0x03u
#define G_TEXFMT_ALPHA_INTENSITY_44                     0x04u
#define G_TEXFMT_P_8                                    0x05u
#define G_TEXFMT_ARGB_8332                              0x08u
#define G_TEXFMT_AYIQ_8422                              0x09u
#define G_TEXFMT_RGB_565                                0x0Au
#define G_TEXFMT_ARGB_1555                              0x0Bu
#define G_TEXFMT_ARGB_4444                              0x0Cu
#define G_TEXFMT_ALPHA_INTENSITY_88                     0x0Du
#define G_TEXFMT_AP_88                                  0x0Eu
#define G_TEXFMT_ARGB_8888                              0x12u

#define G_TEXTABLE_NCC0                                 0x00u
#define G_TEXTABLE_NCC1                                 0x01u
#define G_TEXTABLE_PALETTE                              0x02u
#define G_TEXTABLE_PALETTE_6666                         0x03u

#define G_MIPMAP_DISABLE                                0x00u
#define G_MIPMAP_NEAREST                                0x01u
#define G_MIPMAP_NEAREST_DITHER                         0x02u

#define G_FILTER_POINT                                  0x00u
#define G_FILTER_BILINEAR                               0x01u

#define G_CLAMP_WRAP                                    0x00u
#define G_CLAMP_CLAMP                                   0x01u
#define G_CLAMP_MIRROR                                  0x02u

#define G_MIPMAPMASK_EVEN                               0x01u
#define G_MIPMAPMASK_ODD                                0x02u
#define G_MIPMAPMASK_BOTH                               0x03u

/* Canonical normalized texture descriptor:
 *   lod_log2:    0 = 1x1, 1 = 2x2, ..., 8 = 256x256, 9 = 512, 10 = 1024, 11 = 2048
 *   aspect_log2: -3 = 1x8, -2 = 1x4, -1 = 1x2, 0 = 1x1, +1 = 2x1, +2 = 4x1, +3 = 8x1
 */
typedef struct g_tex_desc {
    int32_t  small_lod_log2;
    int32_t  large_lod_log2;
    int32_t  aspect_log2;
    uint32_t format;
} g_tex_desc_t;

typedef struct g_ncc_table {
    uint8_t  yRGB[16];
    int16_t  iRGB[4][3];
    int16_t  qRGB[4][3];
    uint32_t packed_data[12];
} g_ncc_table_t;

/* Normalized 80-byte GPU vertex (5 x PIPE_FORMAT_R32G32B32A32_FLOAT) */
typedef struct g_gpu_vtx {
    float x, y, z, w;        /* IN[0]: clip pos */
    float r, g, b, a;        /* IN[1]: RGBA [0..1] */
    float s0, t0, q0, fog;   /* IN[2]: TMU0 (s/smax, t/tmax, q0), fog_q (oow or fogcoord) */
    float s1, t1, q1, ooz;   /* IN[3]: TMU1 (s/smax, t/tmax, q1), depth_local [0..1] */
    float oow, p1, p2, p3;   /* IN[4]: dedicated vertex oow for W-buffer (never clobbered by fog_ext) */
} g_gpu_vtx_t;

/* Canonical software vertex passed from Glide 2.x or 3.x front-ends */
typedef struct g_vtx_in {
    float    x, y, z;
    float    r, g, b, a;     /* [0..255] in window coords, [0..1] in clip coords */
    float    ooz;            /* [0..65535] */
    float    oow;            /* 1/W in window coords, W in clip coords */
    float    fog_ext;        /* fogcoord (oow) when GR_PARAM_FOG_EXT enabled */
    float    sow[2], tow[2], q[2];
    uint8_t  has_oow;
    uint8_t  has_q[2];
    uint8_t  has_fog;
    uint8_t  clip_coords;
} g_vtx_in_t;

/* ---- Per-TMU Combine & Source State ---- */
typedef struct g_tmu_state {
    uint32_t start_addr;
    uint32_t even_odd;
    g_tex_desc_t info;
    uint8_t  valid;

    /* Multibase support (ranges 0=32_TO_1, 1=64, 2=128, 3=256) */
    uint8_t  multibase_en;
    uint32_t mb_addr[4];
    uint32_t mb_even_odd[4];
    g_tex_desc_t mb_info[4];
    uint8_t  mb_valid[4];

    /* Combine */
    uint32_t rgb_func, rgb_factor;
    uint32_t alpha_func, alpha_factor;
    uint8_t  rgb_invert, alpha_invert;

    /* Sampler */
    uint32_t s_clamp, t_clamp;
    uint32_t min_filter, mag_filter;
    uint32_t mipmap_mode;
    uint8_t  lod_blend;
    float    lod_bias;

    /* Detail */
    int32_t  detail_bias;
    uint8_t  detail_scale;
    float    detail_max;

    /* NCC table selection (0 or 1) */
    uint8_t  ncc_select;

    /* Texture chromarange extension */
    uint8_t  tex_chroma_en;
    uint32_t tex_chroma_min;
    uint32_t tex_chroma_max;
    uint32_t tex_chroma_mode;
} g_tmu_state_t;

/* ---- Complete Render State (saved/restored by grGlideGetState/SetState) ---- */
typedef struct g_render_state {
    uint32_t color_format;
    uint32_t origin;
    uint32_t render_buf;
    uint32_t cull_mode;

    /* Clip window & viewport (Glide 3.x clip coords) */
    uint32_t clip_minx, clip_miny, clip_maxx, clip_maxy;
    uint32_t coord_space; /* 0 = window, 1 = clip */
    int32_t  vp_x, vp_y, vp_w, vp_h;
    float    depth_near, depth_far;

    /* Color & Alpha Combine */
    uint32_t cc_func, cc_factor, cc_local, cc_other;
    uint8_t  cc_invert;
    uint8_t  delta0_mode;
    uint8_t  alpha_controls_itrgb;

    uint32_t ac_func, ac_factor, ac_local, ac_other;
    uint8_t  ac_invert;

    uint32_t constant_color; /* stored in internal 0xAARRGGBB */
    uint32_t constant_color_raw;

    /* Alpha Blend */
    uint32_t blend_rgb_sf, blend_rgb_df;
    uint32_t blend_a_sf, blend_a_df;
    uint32_t blend_rgb_op, blend_a_op;

    /* Alpha Test */
    uint32_t alpha_test_func;
    uint8_t  alpha_test_ref;

    /* Color / Depth Mask & Depth Buffer */
    uint8_t  color_mask_rgb;
    uint8_t  color_mask_a;
    uint8_t  depth_mask;
    uint32_t depth_mode;
    uint32_t depth_func;
    int32_t  depth_bias;

    /* Chromakey & Chromarange */
    uint8_t  chroma_en;
    uint8_t  chroma_range_en;
    uint32_t chroma_key;      /* internal 0x00RRGGBB */
    uint32_t chroma_min;      /* internal 0x00RRGGBB */
    uint32_t chroma_max;      /* internal 0x00RRGGBB */
    uint32_t chroma_range_mode;

    /* Fog */
    uint32_t fog_mode;        /* canonical G_FOG_* | G_FOG_MULT2/ADD2 */
    uint32_t fog_color;       /* internal 0x00RRGGBB */
    uint8_t  fog_table[GLIDE_FOG_TABLE_SIZE];

    /* Dither / Stipple / Hints / LFB constants */
    uint32_t dither_mode;
    uint32_t stipple_mode;
    uint32_t stipple_pattern;
    uint32_t stw_hint;
    uint8_t  lfb_const_alpha;
    uint32_t lfb_const_depth;
    uint8_t  lfb_swizzle_bytes;
    uint8_t  lfb_swap_words;
    uint32_t lfb_color_fmt;

    /* Stencil extension */
    uint8_t  stencil_en;
    uint32_t stencil_func;
    uint8_t  stencil_ref;
    uint8_t  stencil_mask;
    uint8_t  stencil_wmask;
    uint32_t stencil_op_sfail, stencil_op_zfail, stencil_op_zpass;

    /* Per-TMU state */
    g_tmu_state_t tmu[GLIDE_NUM_TMUS];
} g_render_state_t;

/* ---- GPU Texture Cache Entry ---- */
typedef struct g_tex_cache_ent {
    uint8_t  used;
    uint8_t  tmu;
    uint8_t  dirty;
    uint8_t  is_multibase;
    uint32_t start_addr;
    uint32_t end_addr;
    uint32_t even_odd;
    g_tex_desc_t desc;
    uint32_t table_hash0;
    uint32_t table_hash1;
    uint32_t mb_hash;
    uint32_t last_use;
    uint32_t res_id;
    uint32_t sview_h;
    uint32_t width, height;
    uint32_t levels;
    uint16_t dirty_y0;
    uint16_t dirty_y1;
    int16_t  hash_next;
    uint16_t hash_bucket;
} g_tex_cache_ent_t;

/* ---- FS Shader Cache Entry ---- */
typedef struct g_fs_key {
    uint32_t w0; /* cc_func, cc_factor, cc_local, cc_other, cc_inv, ac_func, ac_factor, ac_local, ac_other, ac_inv */
    uint32_t w1; /* tmu0 rgb/a combine + flags */
    uint32_t w2; /* tmu1 rgb/a combine + flags */
    uint32_t w3; /* fog_mode, chroma, tex_chroma, wbuf, alpha_test, alpha_lit, delta0, tmu_mask */
} g_fs_key_t;

typedef struct g_fs_cache_ent {
    uint8_t   used;
    g_fs_key_t key;
    uint32_t  handle;
    uint32_t  last_use;
} g_fs_cache_ent_t;

/* ---- CSO Caches ---- */
typedef struct g_blend_ent { uint8_t used; uint32_t s0, s2, handle, last_use; } g_blend_ent_t;
typedef struct g_dsa_ent   { uint8_t used; uint32_t s0, s1, s2, aref_u, handle, last_use; } g_dsa_ent_t;
typedef struct g_rs_ent    { uint8_t used; uint32_t s0, bias_u, handle, last_use; } g_rs_ent_t;
typedef struct g_samp_ent  { uint8_t used; uint32_t s0, bias_u, handle, last_use; } g_samp_ent_t;

/* ---- LFB Lock Tracking ---- */
typedef struct g_lfb_lock {
    uint8_t  active;
    uint32_t type;       /* READ_ONLY or WRITE_ONLY */
    uint32_t buffer;     /* FRONT/BACK/AUX */
    uint32_t write_mode;
    uint32_t origin;
    uint8_t  pixel_pipe;
    uint32_t stride;
    uint32_t bpp;
    uint8_t *buf;        /* HeapAlloc'd staging buffer given to app */
    uint8_t *orig_buf;   /* Snapshot for dirty-rect / pixel_pipe detection */
} g_lfb_lock_t;

/* ---- Deferred VirGL Resource Unref Queue ---- */
typedef struct g_zombie_res {
    uint32_t res_id;
    uint32_t epoch;
} g_zombie_res_t;

/* ---- Glide 2.x guTex* MipMap Allocator Slot ---- */
typedef struct g_mm_slot {
    uint8_t  valid;
    uint8_t  tmu;
    uint32_t addr;
    uint32_t even_odd;
    g_tex_desc_t desc;
    uint32_t width, height;
    uint32_t mm_mode;
    uint32_t s_clamp, t_clamp;
    uint32_t min_f, mag_f;
    float    lod_bias;
    uint8_t  trilinear;
    uint8_t  has_ncc;
    g_ncc_table_t ncc;
} g_mm_slot_t;

/* ---- Host IVSHMEM Hardware VBlank Telemetry (VIOTIME_SHM_OFFSET + 32) ---- */
#define GLIDE_VIOTIME_SHM_OFFSET 0x00F04000UL
#define GLIDE_VBLANK_MAGIC       0x394C4256UL /* "VBL9" */

typedef struct g_vblank_shm {
    volatile uint32_t vblank_magic;
    volatile uint32_t vblank_seq;
    volatile uint32_t vblank_period_us;
    volatile uint32_t vblank_flags;
} g_vblank_shm_t;

/* ---- Master Glide Context ---- */
typedef struct glide_ctx {
    uint8_t  inited;
    uint8_t  win_open;
    uint8_t  is_glide3;
    uint8_t  windowed;
    uint8_t  front_dirty;
    uint8_t  back_is_solid_clear;
    uint32_t back_clear_bgra;
    uint8_t  front_is_solid_clear;
    uint32_t front_clear_bgra;

    /* Win32 + VxD */
    HANDLE   hDev;
    HWND     hwnd;
    viogpu_info_t gpu_info;
    uint32_t virgl_ctx_id;
    uint32_t next_handle;
    uint32_t width, height;
    uint32_t refresh_hz;
    uint64_t qpc_freq;
    uint64_t next_swap_qpc;
    uint64_t last_vblank_qpc;
    uint32_t sleep1_max_us;
    uint8_t  sleep1_slow_streak;
    int8_t   swap_interval_override; /* -1 = honor app, 0..4 = FX_GLIDE_SWAPINTERVAL */
    g_vblank_shm_t *vblank_shm;
    uint64_t dbg_frame_start_qpc;
    uint32_t dbg_tex_creates;
    uint32_t dbg_tex_dirty_ups;
    uint32_t dbg_zombies_reaped;
    uint32_t dbg_fs_compiles;
    uint32_t dbg_vb_drains;
    uint32_t dbg_hitch_thresh_us;
    float    inv_w2, inv_h2; /* Precomputed 2.0f/width, 2.0f/height */
    float    tmu_inv_s[GLIDE_NUM_TMUS];
    float    tmu_inv_t[GLIDE_NUM_TMUS];
    uint32_t num_col_bufs, num_aux_bufs;
    uint32_t frame_num;
    uint32_t tick;
    uint8_t  scanout_bound;

    /* Primary Render Targets & Depth (back & front ping-pong on Swap) */
    uint32_t back_res_id,  back_surf_h,  back_sview_h;
    uint32_t *back_backing;
    uint32_t front_res_id, front_surf_h, front_sview_h;
    uint32_t *front_backing;
    uint32_t gamma_out_res_id, gamma_out_surf_h;
    uint32_t depth_res_id, depth_surf_h;
    uint32_t *depth_backing;

    /* Auxiliary GPU resources */
    uint32_t white_res_id, white_sview_h;
    uint32_t fog_res_id,   fog_sview_h, fog_samp_h;
    uint8_t  fog_table_dirty;
    uint32_t lfb_stage_res_id, lfb_stage_sview_h;
    uint32_t *lfb_stage_backing;
    uint32_t lfb_quad_vs_h, lfb_quad_fs_h, lfb_quad_fs_pipe_h, lfb_quad_samp_h;
    uint32_t clear_vs_h, clear_fs_h;
    uint32_t gamma_res_id, gamma_sview_h, gamma_vs_h, gamma_fs_h, gamma_samp_h;
    uint32_t gamma_r[GLIDE_GAMMA_ENTRIES];
    uint32_t gamma_g[GLIDE_GAMMA_ENTRIES];
    uint32_t gamma_b[GLIDE_GAMMA_ENTRIES];
    uint8_t  gamma_active;
    uint8_t  gamma_dirty;

    /* Static VS & VE handles */
    uint32_t main_vs_h;
    uint32_t main_ve_h;
    uint32_t quad_ve_h;

    /* Dynamic Vertex Buffer Ring */
    uint32_t vb_res_id[GLIDE_VB_RING_SLOTS];
    uint8_t *vb_backing[GLIDE_VB_RING_SLOTS];
    uint32_t vb_slot;
    uint32_t vb_cursor;
    uint32_t vb_batch_start;
    uint32_t vb_pend_start[GLIDE_VB_RING_SLOTS];
    uint32_t vb_pend_end[GLIDE_VB_RING_SLOTS];
    uint32_t vb_slot_epoch[GLIDE_VB_RING_SLOTS];
    uint32_t pres_epoch;

    /* Command Buffer */
    uint32_t cb_storage[GLIDE_CB_PREFIX_DW + GLIDE_CB_MAX_DW + 64u];
    uint32_t *cb;
    uint32_t cb_dw;

    /* CPU Geometry Batching */
    uint32_t batch_prim; /* PIPE_PRIM_TRIANGLES / LINES / POINTS */
    uint32_t batch_count;
    g_gpu_vtx_t batch_verts[GLIDE_BATCH_MAX_VERTS];

    /* Currently Bound VirGL Pipeline State */
    uint32_t bound_rt_surf;
    uint32_t bound_blend;
    uint32_t bound_dsa;
    uint32_t bound_rs;
    uint32_t bound_vs;
    uint32_t bound_fs;
    uint32_t bound_ve;
    uint32_t bound_sview[3]; /* 0=TMU0, 1=TMU1, 2=FogTable */
    uint32_t bound_samp[3];
    uint8_t  fb_dirty;
    uint8_t  vp_dirty;
    uint8_t  scissor_dirty;
    uint8_t  fs_const_dirty;
    uint8_t  state_dirty;

    /* Glide Render State */
    g_render_state_t st;

    /* TMU Backing VRAM & Texture Tables */
    uint8_t  *tmu_mem[GLIDE_NUM_TMUS];
    uint32_t  tmu_pal[GLIDE_NUM_TMUS][256]; /* 0xAARRGGBB */
    g_ncc_table_t tmu_ncc[GLIDE_NUM_TMUS][2];
    uint32_t  tmu_pal_hash0[GLIDE_NUM_TMUS];
    uint32_t  tmu_pal_hash1[GLIDE_NUM_TMUS];
    uint32_t  tmu_ncc_hash0[GLIDE_NUM_TMUS][2];
    uint32_t  tmu_ncc_hash1[GLIDE_NUM_TMUS][2];
    uint32_t  tmu_mem_gen[GLIDE_NUM_TMUS];

    /* Caches & O(1) Lookup Indices */
    g_tex_cache_ent_t tex_cache[GLIDE_TEX_CACHE_SIZE];
    int16_t           tex_hash_head[GLIDE_TEX_HASH_BUCKETS];
    uint32_t          tex_cache_used;
    int32_t           tmu_last_hit[GLIDE_NUM_TMUS];
    g_fs_cache_ent_t  fs_cache[GLIDE_FS_CACHE_SIZE];
    int32_t           fs_last_hit;
    g_blend_ent_t     blend_cache[GLIDE_BLEND_CACHE_SIZE];
    int32_t           blend_last_hit;
    g_dsa_ent_t       dsa_cache[GLIDE_DSA_CACHE_SIZE];
    int32_t           dsa_last_hit;
    g_rs_ent_t        rs_cache[GLIDE_RS_CACHE_SIZE];
    int32_t           rs_last_hit;
    g_samp_ent_t      samp_cache[GLIDE_SAMP_CACHE_SIZE];
    int32_t           samp_last_hit[GLIDE_NUM_TMUS];
    g_zombie_res_t    zombies[GLIDE_ZOMBIE_MAX];
    uint32_t          zombie_n;

    /* LFB locks (index 0 = read, 1 = write) */
    g_lfb_lock_t lfb_lock[2];

    /* Stats */
    uint32_t stat_tris_in;
    uint32_t stat_tris_out;
    uint32_t stat_lines;
    uint32_t stat_points;
    uint32_t stat_pixels_in;
    uint32_t stat_pixels_out;

    /* Glide 2.x guTex* allocator */
    g_mm_slot_t mm_slots[GLIDE_MAX_MIPMAPS];
    uint32_t    mm_next_addr[GLIDE_NUM_TMUS];
    GrMipMapId_t mm_current[GLIDE_NUM_TMUS];

    /* Glide 3.x strip/fan continue tracking */
    g_vtx_in_t cont_v0;
    g_vtx_in_t cont_v1;
    uint8_t    cont_has;
    uint8_t    cont_parity;

    /* Error callback */
    GrErrorCallbackFnc_t err_cb;
    uint8_t    shameless_plug;
} glide_ctx_t;

extern glide_ctx_t g_glide;

/* ---- Freestanding CRT Helpers (implemented in viogpu_glide_virgl.c) ---- */
void  g_memset(void *dst, uint8_t val, uint32_t n);
void  g_memcpy(void *dst, const void *src, uint32_t n);
void  g_memmove(void *dst, const void *src, uint32_t n);
uint32_t g_strlen(const char *s);
int   g_strcmp(const char *a, const char *b);
int   g_stricmp(const char *a, const char *b);
void  g_strcpy_s(char *dst, uint32_t maxn, const char *src);
void  g_strcat_s(char *dst, uint32_t maxn, const char *src);
float g_powf(float base, float expv);
float g_expf(float x);
void  g_dbg_log(const char *s);

static inline uint32_t g_f2u(float f) {
    union { float fv; uint32_t uv; } u;
    u.fv = f;
    return u.uv;
}

static inline float g_u2f(uint32_t u) {
    union { float fv; uint32_t uv; } x;
    x.uv = u;
    return x.fv;
}

static inline int g_isfinite(float f) {
    uint32_t u = g_f2u(f);
    return ((u & 0x7F800000u) != 0x7F800000u);
}

static inline void gc_update_tmu_scales(glide_ctx_t *c, uint32_t t) {
    int32_t a = c->st.tmu[t].valid ? c->st.tmu[t].info.aspect_log2 : 0;
    if (a > 0) {
        int sh = (a > 3) ? 3 : a;
        c->tmu_inv_s[t] = 1.0f / 256.0f;
        c->tmu_inv_t[t] = (float)(1u << (uint32_t)sh) * (1.0f / 256.0f);
    } else if (a < 0) {
        int sh = (-a > 3) ? 3 : -a;
        c->tmu_inv_s[t] = (float)(1u << (uint32_t)sh) * (1.0f / 256.0f);
        c->tmu_inv_t[t] = 1.0f / 256.0f;
    } else {
        c->tmu_inv_s[t] = 1.0f / 256.0f;
        c->tmu_inv_t[t] = 1.0f / 256.0f;
    }
}

/* ---- VirGL Backend API (viogpu_glide_virgl.c) ---- */
int  gv_init_device(glide_ctx_t *c, const char *ctx_name);
void gv_shutdown_device(glide_ctx_t *c);
int  gv_open_surfaces(glide_ctx_t *c, uint32_t w, uint32_t h, HWND hwnd, int windowed);
void gv_close_surfaces(glide_ctx_t *c);
void gv_cb_flush(glide_ctx_t *c, int sync);
void gv_flush_batch(glide_ctx_t *c);
void gv_clear(glide_ctx_t *c, uint32_t color_argb, uint8_t alpha, uint32_t depth16);
void gv_swap_buffers(glide_ctx_t *c, uint32_t swap_interval);
void gv_present_front_now(glide_ctx_t *c);
void gv_prepare_draw(glide_ctx_t *c);
void gv_emit_batch_verts(glide_ctx_t *c, uint32_t pipe_prim, const g_gpu_vtx_t *verts, uint32_t count);
void gv_invalidate_tmu_range(glide_ctx_t *c, uint32_t tmu, uint32_t addr, uint32_t size);
void gv_readback_buffer(glide_ctx_t *c, uint32_t buf, uint32_t *out_bgra);
void gv_upload_lfb_region(glide_ctx_t *c, uint32_t buf, uint32_t dst_x, uint32_t dst_y,
                          uint32_t w, uint32_t h, const uint32_t *src_bgra,
                          uint32_t src_stride_px, int pixel_pipe, int flip_y);
void gv_upload_depth_region(glide_ctx_t *c, uint32_t dst_x, uint32_t dst_y,
                            uint32_t w, uint32_t h, const uint16_t *src_z16, uint32_t src_stride_px);
void gv_readback_depth(glide_ctx_t *c, uint16_t *out_z16);

/* ---- Shared Glide Core API (viogpu_glide_core.c) ---- */
uint32_t gc_color_to_argb(uint32_t raw, uint32_t fmt);
void     gc_res_to_dims(uint32_t res, uint32_t *w, uint32_t *h);
uint32_t gc_tex_level_dims(int32_t lod_log2, int32_t aspect_log2, uint32_t *w, uint32_t *h);
uint32_t gc_tex_format_bpp(uint32_t fmt);
uint32_t gc_tex_calc_mem_raw(int32_t small_lod_log2, int32_t large_lod_log2,
                             int32_t aspect_log2, uint32_t fmt, uint32_t even_odd);
uint32_t gc_tex_calc_mem(int32_t small_lod_log2, int32_t large_lod_log2,
                         int32_t aspect_log2, uint32_t fmt, uint32_t even_odd);
void     gc_tex_aspect_scales(int32_t aspect_log2, float *s_max, float *t_max);
void     gc_reset_default_state(glide_ctx_t *c);

int      gc_init(int is_glide3);
void     gc_shutdown(void);
int      gc_win_open(uint32_t hwnd, uint32_t res, uint32_t refresh,
                     uint32_t color_fmt, uint32_t origin, int ncol, int naux);
int      gc_win_close(void);

void     gc_draw_point(const g_vtx_in_t *v);
void     gc_draw_line(const g_vtx_in_t *v0, const g_vtx_in_t *v1);
void     gc_draw_triangle(const g_vtx_in_t *a, const g_vtx_in_t *b, const g_vtx_in_t *c);
void     gc_draw_polygon(int nverts, const g_vtx_in_t *verts);

void     gc_tex_download_mipmap(uint32_t tmu, uint32_t addr, uint32_t even_odd,
                                const g_tex_desc_t *desc, const void *data);
int      gc_tex_download_level_partial(uint32_t tmu, uint32_t addr,
                                       int32_t this_lod_log2, int32_t large_lod_log2,
                                       int32_t aspect_log2, uint32_t fmt,
                                       uint32_t even_odd, const void *data,
                                       int start_row, int end_row);
void     gc_tex_download_table(uint32_t tmu, uint32_t type, const void *data,
                               int start_idx, int end_idx);
void     gc_tex_source(uint32_t tmu, uint32_t addr, uint32_t even_odd, const g_tex_desc_t *desc);
void     gc_tex_multibase_addr(uint32_t tmu, uint32_t range_idx, uint32_t addr,
                               uint32_t even_odd, const g_tex_desc_t *desc);

int      gc_lfb_lock(uint32_t type, uint32_t buffer, uint32_t write_mode,
                     uint32_t origin, int pixel_pipe,
                     void **out_ptr, uint32_t *out_stride,
                     uint32_t *out_wmode, uint32_t *out_origin);
int      gc_lfb_unlock(uint32_t type, uint32_t buffer);
int      gc_lfb_write_region(uint32_t dst_buf, uint32_t dst_x, uint32_t dst_y,
                             uint32_t src_fmt, uint32_t src_w, uint32_t src_h,
                             int pixel_pipe, int32_t src_stride, const void *src_data);
int      gc_lfb_read_region(uint32_t src_buf, uint32_t src_x, uint32_t src_y,
                            uint32_t src_w, uint32_t src_h,
                            uint32_t dst_stride, void *dst_data);

void     gc_gamma_set_rgb(float r, float g, float b);
void     gc_load_gamma_table(uint32_t nentries, const uint32_t *r,
                             const uint32_t *g, const uint32_t *b);

/* Fog utilities */
float    gc_fog_index_to_w(int i);
void     gc_fog_generate_exp(uint8_t *table, float density);
void     gc_fog_generate_exp2(uint8_t *table, float density);
void     gc_fog_generate_linear(uint8_t *table, float near_z, float far_z);

/* .3df file loader (clean-room parser supporting v1.0..v1.4) */
typedef struct gc_3df_header {
    uint32_t width, height;
    int32_t  small_lod_log2, large_lod_log2;
    int32_t  aspect_log2;
    uint32_t format;
} gc_3df_header_t;

int      gc_3df_get_info(const char *filename, gc_3df_header_t *hdr, uint32_t *mem_required);
int      gc_3df_load(const char *filename, gc_3df_header_t *hdr,
                     uint32_t *palette_out, g_ncc_table_t *ncc_out,
                     void *data_out, uint32_t *mem_required);

#endif /* VIOGPU_GLIDE_CORE_H */
