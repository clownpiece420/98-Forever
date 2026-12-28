/*
 * glide3x.c - Clean-Room MIT 3dfx Glide 3.x (glide3x.dll) Front-End for Win98SE
 *
 * Exposes the complete Win32 Glide 3.x stdcall ABI (93 core exports + key
 * Voodoo3/Napalm grGetProcAddress extensions: CHROMARANGE, TEXCHROMA, FOGCOORD,
 * PALETTE6666, STENCIL, TEXMIRROR) backed directly by our VirGL 3D engine.
 *
 * SPDX-License-Identifier: MIT
 */
#include "viogpu_glide_core.h"

/* ---- Glide 3.x ABI Struct Definitions ---- */

typedef int (WINAPI *GrProc)(void);

typedef struct {
    int                size;
    void              *lfbPtr;
    FxU32              strideInBytes;
    FxI32              writeMode;
    FxI32              origin;
} GrLfbInfo_t;

typedef struct {
    FxI32              smallLodLog2;    /* 3.x: 0 = 1x1 .. 8 = 256 (9..11 Napalm) */
    FxI32              largeLodLog2;
    FxI32              aspectRatioLog2; /* 3.x: 3 = 8x1 .. 0 = 1x1 .. -3 = 1x8 */
    FxI32              format;
    void              *data;
} GrTexInfo;

typedef struct {
    FxU32              width, height;
    int                small_lod, large_lod;
    FxI32              aspect_ratio;
    FxI32              format;
} Gu3dfHeader;

typedef struct {
    FxU32              data[256];
} GuTexPalette;

typedef union {
    g_ncc_table_t      nccTable;
    GuTexPalette       palette;
} GuTexTable;

typedef struct {
    Gu3dfHeader        header;
    GuTexTable         table;
    void              *data;
    FxU32              mem_required;
} Gu3dfInfo;

typedef struct {
    FxI32              resolution;
    FxI32              refresh;
    int                numColorBuffers;
    int                numAuxBuffers;
} GrResolution;

/* ---- Programmable Glide 3.x Vertex Layout ---- */

typedef struct g3_vlayout {
    int32_t xy_off;    uint8_t xy_en;
    int32_t z_off;     uint8_t z_en;
    int32_t w_off;     uint8_t w_en;
    int32_t q_off;     uint8_t q_en;
    int32_t fog_off;   uint8_t fog_en;
    int32_t a_off;     uint8_t a_en;
    int32_t rgb_off;   uint8_t rgb_en;
    int32_t pargb_off; uint8_t pargb_en;
    int32_t st_off[2]; uint8_t st_en[2];
    int32_t qt_off[2]; uint8_t qt_en[2];
    uint8_t use_pargb;
} g3_vlayout_t;

static g3_vlayout_t g_vl;

static void g3_reset_vl(void) {
    g_memset(&g_vl, 0, sizeof(g_vl));
    g_vl.xy_off = 0;
    g_vl.xy_en  = 1u;
}

static inline float read_f32(const uint8_t *base, int32_t off) {
    float v;
    g_memcpy(&v, base + off, 4u);
    return v;
}

static inline uint32_t read_u32(const uint8_t *base, int32_t off) {
    uint32_t v;
    g_memcpy(&v, base + off, 4u);
    return v;
}

static void g3_unpack_vtx(const void *ptr, g_vtx_in_t *out) {
    const uint8_t *b = (const uint8_t *)ptr;
    int clip = (g_glide.st.coord_space != 0u);
    g_memset(out, 0, sizeof(*out));
    out->clip_coords = (uint8_t)(clip ? 1u : 0u);

    if (g_vl.xy_en) {
        out->x = read_f32(b, g_vl.xy_off);
        out->y = read_f32(b, g_vl.xy_off + 4);
    }
    if (g_vl.z_en) {
        float zv = read_f32(b, g_vl.z_off);
        out->ooz = zv;
        out->z   = zv;
    }
    if (g_vl.w_en) {
        out->oow = read_f32(b, g_vl.w_off);
        out->has_oow = 1u;
    } else if (g_vl.q_en) {
        out->oow = read_f32(b, g_vl.q_off);
        out->has_oow = 1u;
    }
    if (g_vl.fog_en) {
        out->fog_ext = read_f32(b, g_vl.fog_off);
        out->has_fog = 1u;
    }
    if (g_vl.use_pargb && g_vl.pargb_en) {
        uint32_t p = read_u32(b, g_vl.pargb_off);
        /* Packed ARGB is always 0xAARRGGBB in Glide 3.x (see sbench.c:278-282!) */
        float scale = clip ? (1.0f / 255.0f) : 1.0f;
        out->a = (float)((p >> 24) & 0xFFu) * scale;
        out->r = (float)((p >> 16) & 0xFFu) * scale;
        out->g = (float)((p >>  8) & 0xFFu) * scale;
        out->b = (float)( p        & 0xFFu) * scale;
    } else {
        if (g_vl.rgb_en) {
            out->r = read_f32(b, g_vl.rgb_off);
            out->g = read_f32(b, g_vl.rgb_off + 4);
            out->b = read_f32(b, g_vl.rgb_off + 8);
        } else {
            out->r = out->g = out->b = clip ? 1.0f : 255.0f;
        }
        if (g_vl.a_en) {
            out->a = read_f32(b, g_vl.a_off);
        } else {
            out->a = clip ? 1.0f : 255.0f;
        }
    }
    for (int t = 0; t < 2; t++) {
        if (g_vl.st_en[t]) {
            out->sow[t] = read_f32(b, g_vl.st_off[t]);
            out->tow[t] = read_f32(b, g_vl.st_off[t] + 4);
        }
        if (g_vl.qt_en[t]) {
            out->q[t] = read_f32(b, g_vl.qt_off[t]);
            out->has_q[t] = 1u;
        }
    }
}

static void g3_info_to_desc(const GrTexInfo *info, g_tex_desc_t *desc) {
    desc->small_lod_log2 = info->smallLodLog2;
    desc->large_lod_log2 = info->largeLodLog2;
    desc->aspect_log2    = info->aspectRatioLog2;
    desc->format         = (uint32_t)info->format;
}

/* ---- DLL Entry Point ---- */

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
    (void)hinst;
    (void)reserved;
    if (reason == DLL_PROCESS_DETACH) {
        gc_shutdown();
    }
    return TRUE;
}

/* =========================================================================
 * Glide 3.x Extensions (returned via grGetProcAddress)
 * ========================================================================= */

static void WINAPI ext_grChromaRangeModeExt(FxI32 mode) {
    gv_flush_batch(&g_glide);
    g_glide.st.chroma_range_en = (uint8_t)(mode ? 1u : 0u);
    g_glide.state_dirty = 1u;
}

static void WINAPI ext_grChromaRangeExt(GrColor_t min_c, GrColor_t max_c, FxI32 mode) {
    gv_flush_batch(&g_glide);
    g_glide.st.chroma_min = gc_color_to_argb(min_c, g_glide.st.color_format) & 0x00FFFFFFu;
    g_glide.st.chroma_max = gc_color_to_argb(max_c, g_glide.st.color_format) & 0x00FFFFFFu;
    g_glide.st.chroma_range_mode = (uint32_t)mode;
    g_glide.fs_const_dirty = 1u;
    g_glide.state_dirty = 1u;
}

static void WINAPI ext_grTexChromaModeExt(FxI32 tmu, FxI32 mode) {
    if (tmu < 0 || tmu >= (FxI32)GLIDE_NUM_TMUS) return;
    gv_flush_batch(&g_glide);
    g_glide.st.tmu[tmu].tex_chroma_en = (uint8_t)(mode ? 1u : 0u);
    g_glide.state_dirty = 1u;
}

static void WINAPI ext_grTexChromaRangeExt(FxI32 tmu, GrColor_t min_c, GrColor_t max_c, FxI32 mode) {
    if (tmu < 0 || tmu >= (FxI32)GLIDE_NUM_TMUS) return;
    gv_flush_batch(&g_glide);
    g_glide.st.tmu[tmu].tex_chroma_min  = gc_color_to_argb(min_c, g_glide.st.color_format) & 0x00FFFFFFu;
    g_glide.st.tmu[tmu].tex_chroma_max  = gc_color_to_argb(max_c, g_glide.st.color_format) & 0x00FFFFFFu;
    g_glide.st.tmu[tmu].tex_chroma_mode = (uint32_t)mode;
    g_glide.fs_const_dirty = 1u;
    g_glide.state_dirty = 1u;
}

static void WINAPI ext_grTexDownloadTableExt(FxI32 tmu, FxU32 type, void *data) {
    gc_tex_download_table((uint32_t)tmu, type, data, 0, 255);
}

static void WINAPI ext_grTexDownloadTablePartialExt(FxI32 tmu, FxU32 type, void *data, int start, int end) {
    gc_tex_download_table((uint32_t)tmu, type, data, start, end);
}

static void WINAPI ext_grTexNCCTableExt(FxI32 tmu, FxU32 table) {
    uint8_t sel = (uint8_t)(table & 1u);
    if (tmu < 0 || tmu >= (FxI32)GLIDE_NUM_TMUS) return;
    if (g_glide.st.tmu[tmu].ncc_select == sel) return;
    gv_flush_batch(&g_glide);
    g_glide.st.tmu[tmu].ncc_select = sel;
    g_glide.tmu_last_hit[tmu] = -1;
    g_glide.state_dirty = 1u;
}

static void WINAPI ext_grStencilMaskExt(FxU8 mask) {
    gv_flush_batch(&g_glide);
    g_glide.st.stencil_wmask = mask;
    g_glide.state_dirty = 1u;
}

static void WINAPI ext_grStencilFuncExt(FxI32 func, FxU8 ref, FxU8 mask) {
    gv_flush_batch(&g_glide);
    g_glide.st.stencil_func = (uint32_t)(func & 7);
    g_glide.st.stencil_ref  = ref;
    g_glide.st.stencil_mask = mask;
    g_glide.state_dirty = 1u;
}

static void WINAPI ext_grStencilOpExt(FxU32 sfail, FxU32 zfail, FxU32 zpass) {
    gv_flush_batch(&g_glide);
    g_glide.st.stencil_op_sfail = sfail;
    g_glide.st.stencil_op_zfail = zfail;
    g_glide.st.stencil_op_zpass = zpass;
    g_glide.state_dirty = 1u;
}

static void WINAPI ext_grAlphaBlendFunctionExt(FxI32 rsf, FxI32 rdf, FxU32 rop,
                                               FxI32 asf, FxI32 adf, FxU32 aop) {
    gv_flush_batch(&g_glide);
    g_glide.st.blend_rgb_sf = (uint32_t)rsf;
    g_glide.st.blend_rgb_df = (uint32_t)rdf;
    g_glide.st.blend_rgb_op = rop;
    g_glide.st.blend_a_sf   = (uint32_t)asf;
    g_glide.st.blend_a_df   = (uint32_t)adf;
    g_glide.st.blend_a_op   = aop;
    g_glide.state_dirty = 1u;
}

static void WINAPI ext_grTexLodBiasValueExt(FxI32 tmu, float bias) {
    if (tmu < 0 || tmu >= (FxI32)GLIDE_NUM_TMUS) return;
    if (g_f2u(g_glide.st.tmu[tmu].lod_bias) == g_f2u(bias)) return;
    gv_flush_batch(&g_glide);
    g_glide.st.tmu[tmu].lod_bias = bias;
    g_glide.state_dirty = 1u;
}

/* =========================================================================
 * Glide 3.x Core Exported Functions (93 exports, all __stdcall)
 * ========================================================================= */

void WINAPI grGlideInit(void) {
    gc_init(1);
    g3_reset_vl();
}

void WINAPI grGlideShutdown(void) {
    gc_shutdown();
}

void WINAPI grGlideGetState(void *state) {
    if (state) g_memcpy(state, &g_glide.st, sizeof(g_render_state_t));
}

void WINAPI grGlideSetState(const void *state) {
    uint32_t t;
    if (!state) return;
    gv_flush_batch(&g_glide);
    g_memcpy(&g_glide.st, state, sizeof(g_render_state_t));
    for (t = 0u; t < GLIDE_NUM_TMUS; t++) {
        gc_update_tmu_scales(&g_glide, t);
        g_glide.tmu_last_hit[t] = -1;
    }
    g_glide.fb_dirty = 1u;
    g_glide.vp_dirty = 1u;
    g_glide.scissor_dirty = 1u;
    g_glide.fs_const_dirty = 1u;
    g_glide.fog_table_dirty = 1u;
    g_glide.state_dirty = 1u;
}

void WINAPI grGlideGetVertexLayout(void *layout) {
    if (layout) g_memcpy(layout, &g_vl, sizeof(g3_vlayout_t));
}

void WINAPI grGlideSetVertexLayout(const void *layout) {
    if (layout) g_memcpy(&g_vl, layout, sizeof(g3_vlayout_t));
}

void WINAPI grErrorSetCallback(GrErrorCallbackFnc_t fnc) {
    g_glide.err_cb = fnc;
}

void WINAPI grSstSelect(int which_sst) { (void)which_sst; }

GrContext_t WINAPI grSstWinOpen(FxU32 hWnd, FxI32 res, FxI32 refresh,
                                FxI32 color_fmt, FxI32 origin,
                                int nColBuffers, int nAuxBuffers) {
    if (!g_glide.inited) grGlideInit();
    if (!gc_win_open(hWnd, (uint32_t)res, (uint32_t)refresh,
                     (uint32_t)color_fmt, (uint32_t)origin,
                     nColBuffers, nAuxBuffers)) {
        return 0u;
    }
    g3_reset_vl();
    return 1u;
}

FxBool WINAPI grSstWinClose(GrContext_t context) {
    (void)context;
    return gc_win_close() ? FXTRUE : FXFALSE;
}

FxBool WINAPI grSelectContext(GrContext_t context) {
    return (context != 0u && g_glide.win_open) ? FXTRUE : FXFALSE;
}

void WINAPI grSstOrigin(FxI32 origin) {
    gv_flush_batch(&g_glide);
    g_glide.st.origin = (origin == G_ORIGIN_LOWER_LEFT) ? G_ORIGIN_LOWER_LEFT : G_ORIGIN_UPPER_LEFT;
    g_glide.vp_dirty = 1u;
    g_glide.scissor_dirty = 1u;
    g_glide.state_dirty = 1u;
}

void WINAPI grFinish(void) {
    gv_flush_batch(&g_glide);
    if (g_glide.front_dirty) gv_present_front_now(&g_glide);
    else gv_cb_flush(&g_glide, 1);
}

void WINAPI grFlush(void) {
    gv_flush_batch(&g_glide);
    if (g_glide.front_dirty) gv_present_front_now(&g_glide);
    else gv_cb_flush(&g_glide, 0);
}

/* ---- Vertex Layout & Array Drawing ---- */

void WINAPI grVertexLayout(FxU32 param, FxI32 offset, FxU32 mode) {
    uint8_t en = (uint8_t)(mode ? 1u : 0u);
    switch (param) {
    case 0x01u: g_vl.xy_off = offset;    g_vl.xy_en = en;    break; /* GR_PARAM_XY */
    case 0x02u: g_vl.z_off = offset;     g_vl.z_en = en;     break; /* GR_PARAM_Z */
    case 0x03u: g_vl.w_off = offset;     g_vl.w_en = en;     break; /* GR_PARAM_W */
    case 0x04u: g_vl.q_off = offset;     g_vl.q_en = en;     break; /* GR_PARAM_Q */
    case 0x05u: g_vl.fog_off = offset;   g_vl.fog_en = en;   break; /* GR_PARAM_FOG_EXT */
    case 0x10u: g_vl.a_off = offset;     g_vl.a_en = en;     if (en) g_vl.use_pargb = 0u; break; /* GR_PARAM_A */
    case 0x20u: g_vl.rgb_off = offset;   g_vl.rgb_en = en;   if (en) g_vl.use_pargb = 0u; break; /* GR_PARAM_RGB */
    case 0x30u: g_vl.pargb_off = offset; g_vl.pargb_en = en; g_vl.use_pargb = en; break; /* GR_PARAM_PARGB */
    case 0x40u: g_vl.st_off[0] = offset; g_vl.st_en[0] = en; break; /* GR_PARAM_ST0 */
    case 0x41u: g_vl.st_off[1] = offset; g_vl.st_en[1] = en; break; /* GR_PARAM_ST1 */
    case 0x50u: g_vl.qt_off[0] = offset; g_vl.qt_en[0] = en; break; /* GR_PARAM_Q0 */
    case 0x51u: g_vl.qt_off[1] = offset; g_vl.qt_en[1] = en; break; /* GR_PARAM_Q1 */
    default: break;
    }
}

void WINAPI grDrawPoint(const void *pt) {
    g_vtx_in_t v;
    if (!pt) return;
    g3_unpack_vtx(pt, &v);
    gc_draw_point(&v);
}

void WINAPI grDrawLine(const void *v1, const void *v2) {
    g_vtx_in_t a, b;
    if (!v1 || !v2) return;
    g3_unpack_vtx(v1, &a);
    g3_unpack_vtx(v2, &b);
    gc_draw_line(&a, &b);
}

void WINAPI grDrawTriangle(const void *a, const void *b, const void *c) {
    g_vtx_in_t va, vb, vc;
    if (!a || !b || !c) return;
    g3_unpack_vtx(a, &va);
    g3_unpack_vtx(b, &vb);
    g3_unpack_vtx(c, &vc);
    gc_draw_triangle(&va, &vb, &vc);
}

void WINAPI grAADrawTriangle(const void *a, const void *b, const void *c,
                             FxBool ab_aa, FxBool bc_aa, FxBool ca_aa) {
    (void)ab_aa; (void)bc_aa; (void)ca_aa;
    grDrawTriangle(a, b, c);
}

static void g3_draw_va_common(FxU32 mode, FxU32 count, const void *ptrs, FxU32 stride, int is_contig) {
    FxU32 i;
    const void *const *parr = (const void *const *)ptrs;
    const uint8_t *base = (const uint8_t *)ptrs;
    g_vtx_in_t v0, v1, v2;

    if (!ptrs || count == 0u) return;

#define FETCH_VTX(idx, dst) \
    g3_unpack_vtx(is_contig ? (const void *)(base + (idx) * stride) : parr[(idx)], &(dst))

    switch (mode) {
    case 0u: /* GR_POINTS */
        for (i = 0u; i < count; i++) { FETCH_VTX(i, v0); gc_draw_point(&v0); }
        break;
    case 1u: /* GR_LINE_STRIP */
        if (count < 2u) break;
        FETCH_VTX(0u, v0);
        for (i = 1u; i < count; i++) { FETCH_VTX(i, v1); gc_draw_line(&v0, &v1); v0 = v1; }
        break;
    case 2u: /* GR_LINES */
        for (i = 0u; i + 1u < count; i += 2u) {
            FETCH_VTX(i, v0); FETCH_VTX(i + 1u, v1);
            gc_draw_line(&v0, &v1);
        }
        break;
    case 3u: /* GR_POLYGON */
    case 5u: /* GR_TRIANGLE_FAN */
        if (count >= 1u) {
            FETCH_VTX(0u, g_glide.cont_v0);
            g_glide.cont_has = 1u;
        }
        if (count >= 2u) {
            FETCH_VTX(1u, g_glide.cont_v1);
            g_glide.cont_has = 2u;
        }
        for (i = 2u; i < count; i++) {
            FETCH_VTX(i, v2);
            gc_draw_triangle(&g_glide.cont_v0, &g_glide.cont_v1, &v2);
            g_glide.cont_v1 = v2;
        }
        break;
    case 8u: /* GR_TRIANGLE_FAN_CONTINUE */
        for (i = 0u; i < count; i++) {
            FETCH_VTX(i, v2);
            if (g_glide.cont_has == 0u) {
                g_glide.cont_v0 = v2; g_glide.cont_has = 1u;
            } else if (g_glide.cont_has == 1u) {
                g_glide.cont_v1 = v2; g_glide.cont_has = 2u;
            } else {
                gc_draw_triangle(&g_glide.cont_v0, &g_glide.cont_v1, &v2);
                g_glide.cont_v1 = v2;
            }
        }
        break;
    case 4u: /* GR_TRIANGLE_STRIP */
        g_glide.cont_has = 0u;
        g_glide.cont_parity = 0u;
        for (i = 0u; i < count; i++) {
            FETCH_VTX(i, v2);
            if (g_glide.cont_has == 0u) {
                g_glide.cont_v0 = v2; g_glide.cont_has = 1u;
            } else if (g_glide.cont_has == 1u) {
                g_glide.cont_v1 = v2; g_glide.cont_has = 2u;
            } else {
                if (g_glide.cont_parity == 0u) gc_draw_triangle(&g_glide.cont_v0, &g_glide.cont_v1, &v2);
                else                           gc_draw_triangle(&g_glide.cont_v1, &g_glide.cont_v0, &v2);
                g_glide.cont_v0 = g_glide.cont_v1;
                g_glide.cont_v1 = v2;
                g_glide.cont_parity ^= 1u;
            }
        }
        break;
    case 7u: /* GR_TRIANGLE_STRIP_CONTINUE */
        for (i = 0u; i < count; i++) {
            FETCH_VTX(i, v2);
            if (g_glide.cont_has == 0u) {
                g_glide.cont_v0 = v2; g_glide.cont_has = 1u;
            } else if (g_glide.cont_has == 1u) {
                g_glide.cont_v1 = v2; g_glide.cont_has = 2u;
            } else {
                if (g_glide.cont_parity == 0u) gc_draw_triangle(&g_glide.cont_v0, &g_glide.cont_v1, &v2);
                else                           gc_draw_triangle(&g_glide.cont_v1, &g_glide.cont_v0, &v2);
                g_glide.cont_v0 = g_glide.cont_v1;
                g_glide.cont_v1 = v2;
                g_glide.cont_parity ^= 1u;
            }
        }
        break;
    case 6u: /* GR_TRIANGLES */
        for (i = 0u; i + 2u < count; i += 3u) {
            FETCH_VTX(i, v0); FETCH_VTX(i + 1u, v1); FETCH_VTX(i + 2u, v2);
            gc_draw_triangle(&v0, &v1, &v2);
        }
        break;
    default:
        break;
    }
#undef FETCH_VTX
}

void WINAPI grDrawVertexArray(FxU32 mode, FxU32 Count, void *pointers) {
    g3_draw_va_common(mode, Count, pointers, 0u, 0);
}

void WINAPI grDrawVertexArrayContiguous(FxU32 mode, FxU32 Count, void *pointers, FxU32 stride) {
    g3_draw_va_common(mode, Count, pointers, stride, 1);
}

/* ---- Buffer Ops ---- */

void WINAPI grBufferClear(GrColor_t color, GrAlpha_t alpha, FxU32 depth) {
    uint32_t argb = gc_color_to_argb(color, g_glide.st.color_format);
    gv_clear(&g_glide, argb, alpha, depth);
}

void WINAPI grBufferSwap(FxU32 swap_interval) {
    gv_swap_buffers(&g_glide, swap_interval);
}

void WINAPI grRenderBuffer(FxI32 buffer) {
    uint32_t rb = (buffer == G_BUFFER_FRONTBUFFER) ? G_BUFFER_FRONTBUFFER : G_BUFFER_BACKBUFFER;
    if (g_glide.st.render_buf == rb) return;
    gv_flush_batch(&g_glide);
    g_glide.st.render_buf = rb;
    g_glide.fb_dirty = 1u;
    g_glide.state_dirty = 1u;
}

/* ---- Render State ---- */

void WINAPI grAlphaBlendFunction(FxI32 rgb_sf, FxI32 rgb_df, FxI32 alpha_sf, FxI32 alpha_df) {
    if (g_glide.st.blend_rgb_sf == (uint32_t)rgb_sf &&
        g_glide.st.blend_rgb_df == (uint32_t)rgb_df &&
        g_glide.st.blend_a_sf   == (uint32_t)alpha_sf &&
        g_glide.st.blend_a_df   == (uint32_t)alpha_df &&
        g_glide.st.blend_rgb_op == 0u &&
        g_glide.st.blend_a_op   == 0u) {
        return;
    }
    gv_flush_batch(&g_glide);
    g_glide.st.blend_rgb_sf = (uint32_t)rgb_sf;
    g_glide.st.blend_rgb_df = (uint32_t)rgb_df;
    g_glide.st.blend_a_sf   = (uint32_t)alpha_sf;
    g_glide.st.blend_a_df   = (uint32_t)alpha_df;
    g_glide.st.blend_rgb_op = 0u;
    g_glide.st.blend_a_op   = 0u;
    g_glide.state_dirty = 1u;
}

void WINAPI grAlphaCombine(FxI32 function, FxI32 factor, FxI32 local, FxI32 other, FxBool invert) {
    uint8_t inv = (uint8_t)(invert ? 1u : 0u);
    if (g_glide.st.ac_func   == (uint32_t)function &&
        g_glide.st.ac_factor == (uint32_t)factor &&
        g_glide.st.ac_local  == (uint32_t)local &&
        g_glide.st.ac_other  == (uint32_t)other &&
        g_glide.st.ac_invert == inv) {
        return;
    }
    gv_flush_batch(&g_glide);
    g_glide.st.ac_func   = (uint32_t)function;
    g_glide.st.ac_factor = (uint32_t)factor;
    g_glide.st.ac_local  = (uint32_t)local;
    g_glide.st.ac_other  = (uint32_t)other;
    g_glide.st.ac_invert = inv;
    g_glide.state_dirty = 1u;
}

void WINAPI grAlphaControlsITRGBLighting(FxBool enable) {
    uint8_t en = (uint8_t)(enable ? 1u : 0u);
    if (g_glide.st.alpha_controls_itrgb == en) return;
    gv_flush_batch(&g_glide);
    g_glide.st.alpha_controls_itrgb = en;
    g_glide.state_dirty = 1u;
}

void WINAPI grAlphaTestFunction(FxI32 function) {
    uint32_t fn = (uint32_t)(function & 7);
    if (g_glide.st.alpha_test_func == fn) return;
    gv_flush_batch(&g_glide);
    g_glide.st.alpha_test_func = fn;
    g_glide.state_dirty = 1u;
}

void WINAPI grAlphaTestReferenceValue(GrAlpha_t value) {
    if (g_glide.st.alpha_test_ref == value) return;
    gv_flush_batch(&g_glide);
    g_glide.st.alpha_test_ref = value;
    g_glide.fs_const_dirty = 1u;
    g_glide.state_dirty = 1u;
}

void WINAPI grChromakeyMode(FxI32 mode) {
    uint8_t en = (uint8_t)(mode ? 1u : 0u);
    if (g_glide.st.chroma_en == en) return;
    gv_flush_batch(&g_glide);
    g_glide.st.chroma_en = en;
    g_glide.state_dirty = 1u;
}

void WINAPI grChromakeyValue(GrColor_t value) {
    uint32_t ck = gc_color_to_argb(value, g_glide.st.color_format) & 0x00FFFFFFu;
    if (g_glide.st.chroma_key == ck) return;
    gv_flush_batch(&g_glide);
    g_glide.st.chroma_key = ck;
    g_glide.fs_const_dirty = 1u;
    g_glide.state_dirty = 1u;
}

void WINAPI grClipWindow(FxU32 minx, FxU32 miny, FxU32 maxx, FxU32 maxy) {
    if (g_glide.st.clip_minx == minx && g_glide.st.clip_miny == miny &&
        g_glide.st.clip_maxx == maxx && g_glide.st.clip_maxy == maxy) {
        return;
    }
    gv_flush_batch(&g_glide);
    g_glide.st.clip_minx = minx;
    g_glide.st.clip_miny = miny;
    g_glide.st.clip_maxx = maxx;
    g_glide.st.clip_maxy = maxy;
    g_glide.scissor_dirty = 1u;
    g_glide.state_dirty = 1u;
}

void WINAPI grColorCombine(FxI32 function, FxI32 factor, FxI32 local, FxI32 other, FxBool invert) {
    uint8_t inv = (uint8_t)(invert ? 1u : 0u);
    if (g_glide.st.cc_func   == (uint32_t)function &&
        g_glide.st.cc_factor == (uint32_t)factor &&
        g_glide.st.cc_local  == (uint32_t)local &&
        g_glide.st.cc_other  == (uint32_t)other &&
        g_glide.st.cc_invert == inv) {
        return;
    }
    gv_flush_batch(&g_glide);
    g_glide.st.cc_func   = (uint32_t)function;
    g_glide.st.cc_factor = (uint32_t)factor;
    g_glide.st.cc_local  = (uint32_t)local;
    g_glide.st.cc_other  = (uint32_t)other;
    g_glide.st.cc_invert = inv;
    g_glide.state_dirty = 1u;
}

void WINAPI grColorMask(FxBool rgb, FxBool a) {
    uint8_t mrgb = (uint8_t)(rgb ? 1u : 0u);
    uint8_t ma   = (uint8_t)(a ? 1u : 0u);
    if (g_glide.st.color_mask_rgb == mrgb && g_glide.st.color_mask_a == ma) return;
    gv_flush_batch(&g_glide);
    g_glide.st.color_mask_rgb = mrgb;
    g_glide.st.color_mask_a   = ma;
    g_glide.state_dirty = 1u;
}

void WINAPI grCullMode(FxI32 mode) {
    if (g_glide.st.cull_mode == (uint32_t)mode) return;
    gv_flush_batch(&g_glide);
    g_glide.st.cull_mode = (uint32_t)mode;
    g_glide.state_dirty = 1u;
}

void WINAPI grConstantColorValue(GrColor_t value) {
    uint32_t argb = gc_color_to_argb(value, g_glide.st.color_format);
    if (g_glide.st.constant_color == argb && g_glide.st.constant_color_raw == value) return;
    gv_flush_batch(&g_glide);
    g_glide.st.constant_color_raw = value;
    g_glide.st.constant_color = argb;
    g_glide.fs_const_dirty = 1u;
    g_glide.state_dirty = 1u;
}

void WINAPI grDepthBiasLevel(FxI32 level) {
    if (g_glide.st.depth_bias == level) return;
    gv_flush_batch(&g_glide);
    g_glide.st.depth_bias = level;
    g_glide.fs_const_dirty = 1u;
    g_glide.state_dirty = 1u;
}

void WINAPI grDepthBufferFunction(FxI32 function) {
    uint32_t fn = (uint32_t)(function & 7);
    if (g_glide.st.depth_func == fn) return;
    gv_flush_batch(&g_glide);
    g_glide.st.depth_func = fn;
    g_glide.state_dirty = 1u;
}

void WINAPI grDepthBufferMode(FxI32 mode) {
    if (g_glide.st.depth_mode == (uint32_t)mode) return;
    gv_flush_batch(&g_glide);
    g_glide.st.depth_mode = (uint32_t)mode;
    g_glide.state_dirty = 1u;
}

void WINAPI grDepthMask(FxBool mask) {
    uint8_t m = (uint8_t)(mask ? 1u : 0u);
    if (g_glide.st.depth_mask == m) return;
    gv_flush_batch(&g_glide);
    g_glide.st.depth_mask = m;
    g_glide.state_dirty = 1u;
}

void WINAPI grDisableAllEffects(void) {
    gv_flush_batch(&g_glide);
    g_glide.st.blend_rgb_sf    = G_BLEND_ONE;
    g_glide.st.blend_rgb_df    = G_BLEND_ZERO;
    g_glide.st.blend_a_sf      = G_BLEND_ONE;
    g_glide.st.blend_a_df      = G_BLEND_ZERO;
    g_glide.st.blend_rgb_op    = 0u;
    g_glide.st.blend_a_op      = 0u;
    g_glide.st.alpha_test_func = PIPE_FUNC_ALWAYS;
    g_glide.st.chroma_en       = 0u;
    g_glide.st.chroma_range_en = 0u;
    g_glide.st.depth_mode      = G_DEPTH_DISABLE;
    g_glide.st.fog_mode        = G_FOG_DISABLE;
    g_glide.st.stencil_en      = 0u;
    g_glide.state_dirty        = 1u;
}

void WINAPI grDitherMode(FxI32 mode) {
    if (g_glide.st.dither_mode == (uint32_t)mode) return;
    gv_flush_batch(&g_glide);
    g_glide.st.dither_mode = (uint32_t)mode;
    g_glide.state_dirty = 1u;
}

void WINAPI grStippleMode(FxI32 mode) {
    if (g_glide.st.stipple_mode == (uint32_t)mode) return;
    gv_flush_batch(&g_glide);
    g_glide.st.stipple_mode = (uint32_t)mode;
    g_glide.state_dirty = 1u;
}

void WINAPI grStipplePattern(FxU32 pattern) {
    if (g_glide.st.stipple_pattern == pattern) return;
    gv_flush_batch(&g_glide);
    g_glide.st.stipple_pattern = pattern;
    g_glide.state_dirty = 1u;
}

void WINAPI grFogColorValue(GrColor_t fogcolor) {
    uint32_t fc = gc_color_to_argb(fogcolor, g_glide.st.color_format) & 0x00FFFFFFu;
    if (g_glide.st.fog_color == fc) return;
    gv_flush_batch(&g_glide);
    g_glide.st.fog_color = fc;
    g_glide.fs_const_dirty = 1u;
    g_glide.state_dirty = 1u;
}

void WINAPI grFogMode(FxI32 mode) {
    uint32_t base = (uint32_t)mode & 0xFFu;
    uint32_t flags = (uint32_t)mode & 0xFF00u;
    uint32_t canon;
    /* Map Glide 3.x fog modes to canonical G_FOG_*:
     *   0 = DISABLE
     *   1 = GR_FOG_WITH_TABLE_ON_FOGCOORD_EXT -> G_FOG_WITH_TABLE_FOGCOORD
     *   2 = GR_FOG_WITH_TABLE_ON_Q / W        -> G_FOG_WITH_TABLE_W
     *   3 = GR_FOG_WITH_ITERATED_Z            -> G_FOG_WITH_ITERATED_Z
     *   4 = GR_FOG_WITH_ITERATED_ALPHA_EXT    -> G_FOG_WITH_ITERATED_ALPHA */
    switch (base) {
    case 0u: canon = G_FOG_DISABLE;             break;
    case 1u: canon = G_FOG_WITH_TABLE_FOGCOORD; break;
    case 2u: canon = G_FOG_WITH_TABLE_W;        break;
    case 3u: canon = G_FOG_WITH_ITERATED_Z;     break;
    case 4u: canon = G_FOG_WITH_ITERATED_ALPHA; break;
    default: canon = G_FOG_DISABLE;             break;
    }
    if (g_glide.st.fog_mode == (canon | flags)) return;
    gv_flush_batch(&g_glide);
    g_glide.st.fog_mode = canon | flags;
    g_glide.state_dirty = 1u;
}

void WINAPI grFogTable(const GrFog_t ft[]) {
    uint32_t i, diff = 0u;
    if (!ft) return;
    for (i = 0u; i < GLIDE_FOG_TABLE_SIZE; i++) {
        if (g_glide.st.fog_table[i] != ft[i]) { diff = 1u; break; }
    }
    if (!diff) return;
    gv_flush_batch(&g_glide);
    g_memcpy(g_glide.st.fog_table, ft, GLIDE_FOG_TABLE_SIZE);
    g_glide.fog_table_dirty = 1u;
    g_glide.state_dirty = 1u;
}

void WINAPI grLoadGammaTable(FxU32 nentries, FxU32 *red, FxU32 *green, FxU32 *blue) {
    gc_load_gamma_table(nentries, red, green, blue);
}

void WINAPI grSplash(float x, float y, float width, float height, FxU32 frame) {
    (void)x; (void)y; (void)width; (void)height; (void)frame;
}

void WINAPI grEnable(FxU32 mode) {
    if (mode == 0x04u) g_glide.shameless_plug = 1u;
    else if (mode == 0x07u) { /* GR_STENCIL_MODE_EXT */
        gv_flush_batch(&g_glide);
        g_glide.st.stencil_en = 1u;
        g_glide.state_dirty = 1u;
    }
}

void WINAPI grDisable(FxU32 mode) {
    if (mode == 0x04u) g_glide.shameless_plug = 0u;
    else if (mode == 0x07u) {
        gv_flush_batch(&g_glide);
        g_glide.st.stencil_en = 0u;
        g_glide.state_dirty = 1u;
    }
}

void WINAPI grCoordinateSpace(FxU32 mode) {
    gv_flush_batch(&g_glide);
    g_glide.st.coord_space = (mode != 0u) ? 1u : 0u;
    g_glide.vp_dirty = 1u;
    g_glide.state_dirty = 1u;
}

void WINAPI grDepthRange(FxFloat n, FxFloat f) {
    gv_flush_batch(&g_glide);
    g_glide.st.depth_near = n;
    g_glide.st.depth_far  = f;
    g_glide.vp_dirty = 1u;
    g_glide.state_dirty = 1u;
}

void WINAPI grViewport(FxI32 x, FxI32 y, FxI32 width, FxI32 height) {
    gv_flush_batch(&g_glide);
    g_glide.st.vp_x = x;
    g_glide.st.vp_y = y;
    g_glide.st.vp_w = width;
    g_glide.st.vp_h = height;
    g_glide.vp_dirty = 1u;
    g_glide.state_dirty = 1u;
}

/* ---- Queries (grGet / grGetString / grQueryResolutions / grReset / grGetProcAddress) ---- */

FxU32 WINAPI grGet(FxU32 pname, FxU32 plength, FxI32 *params) {
    if (!params || plength < 4u) return 0u;
    switch (pname) {
    case 0x01u: params[0] = 16; return 4u; /* GR_BITS_DEPTH */
    case 0x02u: /* GR_BITS_RGBA */
        if (plength < 16u) return 0u;
        params[0] = 5; params[1] = 6; params[2] = 5; params[3] = 0;
        return 16u;
    case 0x03u: /* GR_FIFO_FULLNESS */
        if (plength < 8u) return 0u;
        params[0] = 0; params[1] = 65536; return 8u;
    case 0x04u: params[0] = (FxI32)GLIDE_FOG_TABLE_SIZE; return 4u; /* GR_FOG_TABLE_ENTRIES */
    case 0x05u: params[0] = (FxI32)GLIDE_GAMMA_ENTRIES;  return 4u; /* GR_GAMMA_TABLE_ENTRIES */
    case 0x06u: params[0] = (FxI32)sizeof(g_render_state_t); return 4u; /* GR_GLIDE_STATE_SIZE */
    case 0x07u: params[0] = (FxI32)sizeof(g3_vlayout_t); return 4u; /* GR_GLIDE_VERTEXLAYOUT_SIZE */
    case 0x08u: params[0] = FXFALSE; return 4u; /* GR_IS_BUSY */
    case 0x09u: params[0] = FXTRUE;  return 4u; /* GR_LFB_PIXEL_PIPE */
    case 0x0Au: params[0] = 256;     return 4u; /* GR_MAX_TEXTURE_SIZE */
    case 0x0Bu: params[0] = 3;       return 4u; /* GR_MAX_TEXTURE_ASPECT_RATIO */
    case 0x0Cu: params[0] = 4 * 1024 * 1024; return 4u; /* GR_MEMORY_FB */
    case 0x0Du: params[0] = (FxI32)GLIDE_TMU_MEM_BYTES; return 4u; /* GR_MEMORY_TMU */
    case 0x0Eu: params[0] = 0;       return 4u; /* GR_MEMORY_UMA */
    case 0x0Fu: params[0] = 1;       return 4u; /* GR_NUM_BOARDS */
    case 0x10u: params[0] = FXFALSE; return 4u; /* GR_NON_POWER_OF_TWO_TEXTURES */
    case 0x11u: params[0] = (FxI32)(g_glide.num_col_bufs ? g_glide.num_col_bufs : 2u); return 4u; /* GR_NUM_FB */
    case 0x12u: params[0] = 8;       return 4u; /* GR_NUM_SWAP_HISTORY_BUFFER */
    case 0x13u: params[0] = (FxI32)GLIDE_NUM_TMUS; return 4u; /* GR_NUM_TMU */
    case 0x14u: params[0] = 0;       return 4u; /* GR_PENDING_BUFFERSWAPS */
    case 0x15u: params[0] = 2;       return 4u; /* GR_REVISION_FB */
    case 0x16u: params[0] = 1;       return 4u; /* GR_REVISION_TMU */
    case 0x17u: params[0] = (FxI32)g_glide.stat_lines; return 4u;
    case 0x18u: params[0] = 0;       return 4u;
    case 0x19u: params[0] = 0;       return 4u;
    case 0x1Au: params[0] = 0;       return 4u;
    case 0x1Bu: params[0] = (FxI32)g_glide.stat_pixels_in; return 4u;
    case 0x1Cu: params[0] = (FxI32)g_glide.stat_pixels_out; return 4u;
    case 0x1Eu: params[0] = (FxI32)g_glide.stat_points; return 4u;
    case 0x1Fu: params[0] = (FxI32)g_glide.stat_tris_in; return 4u;
    case 0x20u: params[0] = (FxI32)g_glide.stat_tris_out; return 4u;
    case 0x22u: { /* GR_SWAP_HISTORY */
        uint32_t n = plength / 4u, i;
        if (n > 8u) n = 8u;
        for (i = 0u; i < n; i++) params[i] = 1;
        return n * 4u;
    }
    case 0x23u: params[0] = FXFALSE; return 4u; /* GR_SUPPORTS_PASSTHRU */
    case 0x24u: params[0] = 8;       return 4u; /* GR_TEXTURE_ALIGN */
    case 0x25u: /* GR_VIDEO_POSITION */
        if (plength < 8u) return 0u;
        params[0] = 0; params[1] = 0; return 8u;
    case 0x26u: /* GR_VIEWPORT */
        if (plength < 16u) return 0u;
        params[0] = g_glide.st.vp_x;
        params[1] = g_glide.st.vp_y;
        params[2] = g_glide.st.vp_w ? g_glide.st.vp_w : (FxI32)(g_glide.width ? g_glide.width : 640u);
        params[3] = g_glide.st.vp_h ? g_glide.st.vp_h : (FxI32)(g_glide.height ? g_glide.height : 480u);
        return 16u;
    case 0x27u: /* GR_WDEPTH_MIN_MAX */
        if (plength < 8u) return 0u;
        params[0] = 0; params[1] = 65535; return 8u;
    case 0x28u: /* GR_ZDEPTH_MIN_MAX (nearest=65535, farthest=0 per 3dfx spec & test37.c!) */
        if (plength < 8u) return 0u;
        params[0] = 65535; params[1] = 0; return 8u;
    case 0x2Au: params[0] = 8; return 4u; /* GR_BITS_GAMMA */
    default: return 0u;
    }
}

const char * WINAPI grGetString(FxU32 pname) {
    switch (pname) {
    case 0xA0u: return " CHROMARANGE TEXCHROMA FOGCOORD PALETTE6666 STENCIL TEXMIRROR "; /* GR_EXTENSION */
    case 0xA1u: return "Voodoo2"; /* Matches tlVoodooType() in 3dfx SDK tests! */
    case 0xA2u: return "VirtIO-GPU VirGL Glide 3.x";
    case 0xA3u: return "3Dfx Interactive";
    case 0xA4u: return "3.10";
    default:    return "";
    }
}

FxI32 WINAPI grQueryResolutions(const GrResolution *resTemplate, GrResolution *output) {
    static const FxI32 k_res[] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
        0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11
    };
    uint32_t i, count = 0u;
    if (!resTemplate) return 0;
    for (i = 0u; i < (uint32_t)(sizeof(k_res) / sizeof(k_res[0])); i++) {
        FxI32 r = k_res[i];
        FxI32 ref = (resTemplate->refresh == -1) ? 0 : resTemplate->refresh;
        int ncol  = (resTemplate->numColorBuffers == -1) ? 2 : resTemplate->numColorBuffers;
        int naux  = (resTemplate->numAuxBuffers == -1) ? 1 : resTemplate->numAuxBuffers;
        if (resTemplate->resolution != -1 && resTemplate->resolution != r) continue;
        if (ncol < 2 || ncol > 3) continue;
        if (naux < 0 || naux > 1) continue;
        if (output) {
            output[count].resolution      = r;
            output[count].refresh         = ref;
            output[count].numColorBuffers = ncol;
            output[count].numAuxBuffers   = naux;
        }
        count++;
    }
    return (FxI32)(count * sizeof(GrResolution));
}

FxBool WINAPI grReset(FxU32 what) {
    switch (what) {
    case 0x17u: g_glide.stat_lines = 0u; return FXTRUE;
    case 0x1Du: g_glide.stat_pixels_in = g_glide.stat_pixels_out = 0u; return FXTRUE;
    case 0x1Eu: g_glide.stat_points = 0u; return FXTRUE;
    case 0x21u: g_glide.stat_tris_in = g_glide.stat_tris_out = 0u; return FXTRUE;
    case 0x29u: g3_reset_vl(); return FXTRUE; /* GR_VERTEX_PARAMETER */
    default:    return FXTRUE;
    }
}

GrProc WINAPI grGetProcAddress(char *procName) {
    if (!procName) return NULL;
    if (g_strcmp(procName, "grChromaRangeModeExt") == 0)         return (GrProc)(uintptr_t)ext_grChromaRangeModeExt;
    if (g_strcmp(procName, "grChromaRangeExt") == 0)             return (GrProc)(uintptr_t)ext_grChromaRangeExt;
    if (g_strcmp(procName, "grTexChromaModeExt") == 0)           return (GrProc)(uintptr_t)ext_grTexChromaModeExt;
    if (g_strcmp(procName, "grTexChromaRangeExt") == 0)          return (GrProc)(uintptr_t)ext_grTexChromaRangeExt;
    if (g_strcmp(procName, "grTexDownloadTableExt") == 0)        return (GrProc)(uintptr_t)ext_grTexDownloadTableExt;
    if (g_strcmp(procName, "grTexDownloadTablePartialExt") == 0) return (GrProc)(uintptr_t)ext_grTexDownloadTablePartialExt;
    if (g_strcmp(procName, "grTexNCCTableExt") == 0)             return (GrProc)(uintptr_t)ext_grTexNCCTableExt;
    if (g_strcmp(procName, "grStencilMaskExt") == 0)             return (GrProc)(uintptr_t)ext_grStencilMaskExt;
    if (g_strcmp(procName, "grStencilFuncExt") == 0)             return (GrProc)(uintptr_t)ext_grStencilFuncExt;
    if (g_strcmp(procName, "grStencilOpExt") == 0)               return (GrProc)(uintptr_t)ext_grStencilOpExt;
    if (g_strcmp(procName, "grAlphaBlendFunctionExt") == 0)      return (GrProc)(uintptr_t)ext_grAlphaBlendFunctionExt;
    if (g_strcmp(procName, "grTexLodBiasValueExt") == 0)         return (GrProc)(uintptr_t)ext_grTexLodBiasValueExt;
    return NULL;
}

/* ---- Texture Mapping ---- */

FxU32 WINAPI grTexCalcMemRequired(FxI32 lodmin, FxI32 lodmax, FxI32 aspect, FxI32 fmt) {
    return gc_tex_calc_mem(lodmin, lodmax, aspect, (uint32_t)fmt, G_MIPMAPMASK_BOTH);
}

FxU32 WINAPI grTexTextureMemRequired(FxU32 evenOdd, GrTexInfo *info) {
    if (!info) return 0u;
    return gc_tex_calc_mem(info->smallLodLog2, info->largeLodLog2,
                           info->aspectRatioLog2, (uint32_t)info->format, evenOdd);
}

FxBool WINAPI grSstVidMode(FxU32 whichSst, void *vidTimings) {
    (void)whichSst; (void)vidTimings;
    return FXTRUE;
}

FxU32 WINAPI grTexMinAddress(FxI32 tmu) { (void)tmu; return 0u; }
FxU32 WINAPI grTexMaxAddress(FxI32 tmu) { (void)tmu; return GLIDE_TMU_MEM_BYTES - 8u; }

void WINAPI grTexNCCTable(FxU32 table) {
    uint8_t sel = (uint8_t)(table & 1u);
    uint32_t t;
    if (g_glide.st.tmu[0].ncc_select == sel && g_glide.st.tmu[1].ncc_select == sel) return;
    gv_flush_batch(&g_glide);
    for (t = 0u; t < GLIDE_NUM_TMUS; t++) {
        g_glide.st.tmu[t].ncc_select = sel;
        g_glide.tmu_last_hit[t] = -1;
    }
    g_glide.state_dirty = 1u;
}

void WINAPI grTexSource(FxI32 tmu, FxU32 startAddress, FxU32 evenOdd, GrTexInfo *info) {
    g_tex_desc_t desc;
    if (!info) return;
    g3_info_to_desc(info, &desc);
    gc_tex_source((uint32_t)tmu, startAddress, evenOdd, &desc);
}

void WINAPI grTexClampMode(FxI32 tmu, FxI32 s_clamp, FxI32 t_clamp) {
    if (tmu < 0 || tmu >= (FxI32)GLIDE_NUM_TMUS) return;
    if (g_glide.st.tmu[tmu].s_clamp == (uint32_t)s_clamp &&
        g_glide.st.tmu[tmu].t_clamp == (uint32_t)t_clamp) {
        return;
    }
    gv_flush_batch(&g_glide);
    g_glide.st.tmu[tmu].s_clamp = (uint32_t)s_clamp;
    g_glide.st.tmu[tmu].t_clamp = (uint32_t)t_clamp;
    g_glide.state_dirty = 1u;
}

void WINAPI grTexCombine(FxI32 tmu, FxI32 rgb_func, FxI32 rgb_factor,
                         FxI32 alpha_func, FxI32 alpha_factor,
                         FxBool rgb_invert, FxBool alpha_invert) {
    uint8_t rinv = (uint8_t)(rgb_invert ? 1u : 0u);
    uint8_t ainv = (uint8_t)(alpha_invert ? 1u : 0u);
    if (tmu < 0 || tmu >= (FxI32)GLIDE_NUM_TMUS) return;
    if (g_glide.st.tmu[tmu].rgb_func     == (uint32_t)rgb_func &&
        g_glide.st.tmu[tmu].rgb_factor   == (uint32_t)rgb_factor &&
        g_glide.st.tmu[tmu].alpha_func   == (uint32_t)alpha_func &&
        g_glide.st.tmu[tmu].alpha_factor == (uint32_t)alpha_factor &&
        g_glide.st.tmu[tmu].rgb_invert   == rinv &&
        g_glide.st.tmu[tmu].alpha_invert == ainv) {
        return;
    }
    gv_flush_batch(&g_glide);
    g_glide.st.tmu[tmu].rgb_func     = (uint32_t)rgb_func;
    g_glide.st.tmu[tmu].rgb_factor   = (uint32_t)rgb_factor;
    g_glide.st.tmu[tmu].alpha_func   = (uint32_t)alpha_func;
    g_glide.st.tmu[tmu].alpha_factor = (uint32_t)alpha_factor;
    g_glide.st.tmu[tmu].rgb_invert   = rinv;
    g_glide.st.tmu[tmu].alpha_invert = ainv;
    g_glide.state_dirty = 1u;
}

void WINAPI grTexDetailControl(FxI32 tmu, int lod_bias, FxU8 detail_scale, float detail_max) {
    if (tmu < 0 || tmu >= (FxI32)GLIDE_NUM_TMUS) return;
    if (g_glide.st.tmu[tmu].detail_bias  == lod_bias &&
        g_glide.st.tmu[tmu].detail_scale == detail_scale &&
        g_f2u(g_glide.st.tmu[tmu].detail_max) == g_f2u(detail_max)) {
        return;
    }
    gv_flush_batch(&g_glide);
    g_glide.st.tmu[tmu].detail_bias  = lod_bias;
    g_glide.st.tmu[tmu].detail_scale = detail_scale;
    g_glide.st.tmu[tmu].detail_max   = detail_max;
    g_glide.fs_const_dirty = 1u;
    g_glide.state_dirty = 1u;
}

void WINAPI grTexFilterMode(FxI32 tmu, FxI32 minfilter, FxI32 magfilter) {
    if (tmu < 0 || tmu >= (FxI32)GLIDE_NUM_TMUS) return;
    if (g_glide.st.tmu[tmu].min_filter == (uint32_t)minfilter &&
        g_glide.st.tmu[tmu].mag_filter == (uint32_t)magfilter) {
        return;
    }
    gv_flush_batch(&g_glide);
    g_glide.st.tmu[tmu].min_filter = (uint32_t)minfilter;
    g_glide.st.tmu[tmu].mag_filter = (uint32_t)magfilter;
    g_glide.state_dirty = 1u;
}

void WINAPI grTexLodBiasValue(FxI32 tmu, float bias) {
    if (tmu < 0 || tmu >= (FxI32)GLIDE_NUM_TMUS) return;
    if (g_f2u(g_glide.st.tmu[tmu].lod_bias) == g_f2u(bias)) return;
    gv_flush_batch(&g_glide);
    g_glide.st.tmu[tmu].lod_bias = bias;
    g_glide.state_dirty = 1u;
}

void WINAPI grTexMipMapMode(FxI32 tmu, FxI32 mode, FxBool lodBlend) {
    uint8_t lb = (uint8_t)(lodBlend ? 1u : 0u);
    if (tmu < 0 || tmu >= (FxI32)GLIDE_NUM_TMUS) return;
    if (g_glide.st.tmu[tmu].mipmap_mode == (uint32_t)mode &&
        g_glide.st.tmu[tmu].lod_blend   == lb) {
        return;
    }
    gv_flush_batch(&g_glide);
    g_glide.st.tmu[tmu].mipmap_mode = (uint32_t)mode;
    g_glide.st.tmu[tmu].lod_blend   = lb;
    g_glide.state_dirty = 1u;
}

void WINAPI grTexDownloadMipMap(FxI32 tmu, FxU32 startAddress, FxU32 evenOdd, GrTexInfo *info) {
    g_tex_desc_t desc;
    if (!info || !info->data) return;
    g3_info_to_desc(info, &desc);
    gc_tex_download_mipmap((uint32_t)tmu, startAddress, evenOdd, &desc, info->data);
}

void WINAPI grTexDownloadMipMapLevel(FxI32 tmu, FxU32 startAddress, FxI32 thisLod,
                                     FxI32 largeLod, FxI32 aspectRatio, FxI32 format,
                                     FxU32 evenOdd, void *data) {
    uint32_t lw = 1u, lh = 1u;
    gc_tex_level_dims(thisLod, aspectRatio, &lw, &lh);
    gc_tex_download_level_partial((uint32_t)tmu, startAddress, thisLod, largeLod,
                                  aspectRatio, (uint32_t)format, evenOdd, data, 0, (int)lh - 1);
}

FxBool WINAPI grTexDownloadMipMapLevelPartial(FxI32 tmu, FxU32 startAddress, FxI32 thisLod,
                                              FxI32 largeLod, FxI32 aspectRatio, FxI32 format,
                                              FxU32 evenOdd, void *data, int start, int end) {
    return gc_tex_download_level_partial((uint32_t)tmu, startAddress, thisLod, largeLod,
                                         aspectRatio, (uint32_t)format, evenOdd, data,
                                         start, end) ? FXTRUE : FXFALSE;
}

void WINAPI grTexDownloadTable(FxU32 type, void *data) {
    uint32_t t;
    for (t = 0u; t < GLIDE_NUM_TMUS; t++) gc_tex_download_table(t, type, data, 0, 255);
}

void WINAPI grTexDownloadTablePartial(FxU32 type, void *data, int start, int end) {
    uint32_t t;
    for (t = 0u; t < GLIDE_NUM_TMUS; t++) gc_tex_download_table(t, type, data, start, end);
}

void WINAPI grTexMultibase(FxI32 tmu, FxBool enable) {
    uint8_t en = (uint8_t)(enable ? 1u : 0u);
    if (tmu < 0 || tmu >= (FxI32)GLIDE_NUM_TMUS) return;
    if (g_glide.st.tmu[tmu].multibase_en == en) return;
    gv_flush_batch(&g_glide);
    g_glide.st.tmu[tmu].multibase_en = en;
    g_glide.tmu_last_hit[tmu] = -1;
    g_glide.state_dirty = 1u;
}

void WINAPI grTexMultibaseAddress(FxI32 tmu, FxU32 range, FxU32 startAddress,
                                  FxU32 evenOdd, GrTexInfo *info) {
    g_tex_desc_t desc;
    /* Glide 3.x: GR_TEXBASE_32_TO_1=0, 64=1, 128=2, 256=3 (already canonical!) */
    uint32_t ridx = (range <= 3u) ? range : 3u;
    if (!info) return;
    g3_info_to_desc(info, &desc);
    gc_tex_multibase_addr((uint32_t)tmu, ridx, startAddress, evenOdd, &desc);
}

/* ---- Linear Frame Buffer ---- */

FxBool WINAPI grLfbLock(FxU32 type, FxI32 buffer, FxI32 writeMode, FxI32 origin,
                        FxBool pixelPipeline, GrLfbInfo_t *info) {
    void *ptr = NULL;
    uint32_t stride = 0u, wm = 0u, org = 0u;
    if (!info || info->size < (int)sizeof(GrLfbInfo_t)) return FXFALSE;
    if (!gc_lfb_lock(type, (uint32_t)buffer, (uint32_t)writeMode, (uint32_t)origin,
                     pixelPipeline ? 1 : 0, &ptr, &stride, &wm, &org)) {
        return FXFALSE;
    }
    info->lfbPtr        = ptr;
    info->strideInBytes = stride;
    info->writeMode     = (FxI32)wm;
    info->origin        = (FxI32)org;
    return FXTRUE;
}

FxBool WINAPI grLfbUnlock(FxU32 type, FxI32 buffer) {
    return gc_lfb_unlock(type, (uint32_t)buffer) ? FXTRUE : FXFALSE;
}

void WINAPI grLfbConstantAlpha(GrAlpha_t alpha) { g_glide.st.lfb_const_alpha = alpha; }
void WINAPI grLfbConstantDepth(FxU32 depth)     { g_glide.st.lfb_const_depth = depth; }

void WINAPI grLfbWriteColorSwizzle(FxBool swizzleBytes, FxBool swapWords) {
    g_glide.st.lfb_swizzle_bytes = (uint8_t)(swizzleBytes ? 1u : 0u);
    g_glide.st.lfb_swap_words    = (uint8_t)(swapWords ? 1u : 0u);
}

void WINAPI grLfbWriteColorFormat(FxI32 colorFormat) {
    g_glide.st.lfb_color_fmt = (uint32_t)colorFormat;
}

FxBool WINAPI grLfbWriteRegion(FxI32 dst_buffer, FxU32 dst_x, FxU32 dst_y,
                               FxU32 src_format, FxU32 src_width, FxU32 src_height,
                               FxBool pixelPipeline, FxI32 src_stride, void *src_data) {
    return gc_lfb_write_region((uint32_t)dst_buffer, dst_x, dst_y, src_format,
                               src_width, src_height, pixelPipeline ? 1 : 0,
                               src_stride, src_data) ? FXTRUE : FXFALSE;
}

FxBool WINAPI grLfbReadRegion(FxI32 src_buffer, FxU32 src_x, FxU32 src_y,
                              FxU32 src_width, FxU32 src_height,
                              FxU32 dst_stride, void *dst_data) {
    return gc_lfb_read_region((uint32_t)src_buffer, src_x, src_y, src_width, src_height,
                              dst_stride, dst_data) ? FXTRUE : FXFALSE;
}

/* ---- Glide 3.x Utility Functions (gu*) ---- */

void  WINAPI guGammaCorrectionRGB(FxFloat r, FxFloat g, FxFloat b) { gc_gamma_set_rgb(r, g, b); }
float WINAPI guFogTableIndexToW(int i)                             { return gc_fog_index_to_w(i); }
void  WINAPI guFogGenerateExp(GrFog_t *ft, float d)                { gc_fog_generate_exp(ft, d); }
void  WINAPI guFogGenerateExp2(GrFog_t *ft, float d)               { gc_fog_generate_exp2(ft, d); }
void  WINAPI guFogGenerateLinear(GrFog_t *ft, float n, float f)    { gc_fog_generate_linear(ft, n, f); }

FxBool WINAPI gu3dfGetInfo(const char *filename, Gu3dfInfo *info) {
    gc_3df_header_t hdr;
    uint32_t mreq = 0u;
    if (!info || !gc_3df_get_info(filename, &hdr, &mreq)) return FXFALSE;
    info->header.width        = hdr.width;
    info->header.height       = hdr.height;
    info->header.small_lod    = hdr.small_lod_log2;
    info->header.large_lod    = hdr.large_lod_log2;
    info->header.aspect_ratio = hdr.aspect_log2;
    info->header.format       = (FxI32)hdr.format;
    info->mem_required        = mreq;
    return FXTRUE;
}

FxBool WINAPI gu3dfLoad(const char *filename, Gu3dfInfo *info) {
    gc_3df_header_t hdr;
    uint32_t mreq = 0u;
    if (!info) return FXFALSE;
    if (!gc_3df_load(filename, &hdr, info->table.palette.data,
                     &info->table.nccTable, info->data, &mreq)) {
        return FXFALSE;
    }
    info->header.width        = hdr.width;
    info->header.height       = hdr.height;
    info->header.small_lod    = hdr.small_lod_log2;
    info->header.large_lod    = hdr.large_lod_log2;
    info->header.aspect_ratio = hdr.aspect_log2;
    info->header.format       = (FxI32)hdr.format;
    info->mem_required        = mreq;
    return FXTRUE;
}
