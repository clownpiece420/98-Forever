/*
 * glide2x.c - Clean-Room MIT 3dfx Glide 2.x (glide2x.dll) Front-End for Win98SE
 *
 * Exposes the complete Win32 Glide 2.4x/2.6x stdcall ABI (121 functions)
 * backed directly by our VirGL 3D engine (viogpu_glide_core + viogpu_glide_virgl).
 *
 * SPDX-License-Identifier: MIT
 */
#include "viogpu_glide_core.h"

/* ---- Glide 2.x ABI Struct Definitions ---- */

typedef struct {
    int                size;
    void              *lfbPtr;
    FxU32              strideInBytes;
    FxI32              writeMode;
    FxI32              origin;
} GrLfbInfo_t;

typedef struct {
    FxI32              smallLod;    /* 2.x: 0 = 256 .. 8 = 1 */
    FxI32              largeLod;
    FxI32              aspectRatio; /* 2.x: 0 = 8x1 .. 3 = 1x1 .. 6 = 1x8 */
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
    int                sst;
    FxBool             valid;
    int                width, height;
    FxI32              aspect_ratio;
    void              *data;
    FxI32              format;
    FxI32              mipmap_mode;
    FxI32              magfilter_mode;
    FxI32              minfilter_mode;
    FxI32              s_clamp_mode;
    FxI32              t_clamp_mode;
    FxU32              tLOD;
    FxU32              tTextureMode;
    FxU32              lod_bias;
    FxI32              lod_min, lod_max;
    int                tmu;
    FxU32              odd_even_mask;
    FxU32              tmu_base_address;
    FxBool             trilinear;
    g_ncc_table_t      ncc_table;
} GrMipMapInfo;

typedef struct {
    int                tmuRev;
    int                tmuRam;
} GrTMUConfig_t;

typedef struct {
    int                fbRam;
    int                fbiRev;
    int                nTexelfx;
    FxBool             sliDetect;
    GrTMUConfig_t      tmuConfig[2];
} GrVoodooConfig_t;

typedef struct {
    int                num_sst;
    struct {
        int            type;
        union {
            GrVoodooConfig_t VoodooConfig;
            GrVoodooConfig_t Voodoo2Config;
            uint32_t         pad[8];
        } sstBoard;
    } SSTs[4];
} GrHwConfiguration;

_Static_assert(sizeof(GrHwConfiguration) == 148u, "GrHwConfiguration ABI size mismatch!");

typedef struct {
    FxU32              pixelsIn;
    FxU32              chromaFail;
    FxU32              zFuncFail;
    FxU32              aFuncFail;
    FxU32              pixelsOut;
} GrSstPerfStats_t;

typedef struct {
    float              sow;
    float              tow;
    float              oow;
} GrTmuVertex;

typedef struct {
    float              x, y, z;
    float              r, g, b;
    float              ooz;
    float              a;
    float              oow;
    GrTmuVertex        tmuvtx[2];
} GrVertex;

/* Compact packed state that fits strictly within Glide 2.x's 312-byte GrState pad! */
typedef struct g2_packed_tmu {
    uint32_t start_addr;
    uint8_t  even_odd, valid, multibase_en, ncc_select;
    int8_t   small_lod, large_lod, aspect, detail_bias;
    uint8_t  fmt, rgb_func, rgb_factor, alpha_func;
    uint8_t  alpha_factor, rgb_inv, alpha_inv, s_clamp;
    uint8_t  t_clamp, min_f, mag_f, mm_mode;
    uint8_t  lod_blend, detail_scale, pad0, pad1;
    float    lod_bias;
    float    detail_max;
} g2_packed_tmu_t;

typedef struct g2_packed_state {
    uint32_t magic;
    uint32_t constant_color, constant_color_raw;
    uint32_t chroma_key, fog_color, stw_hint;
    uint16_t clip_minx, clip_miny, clip_maxx, clip_maxy;
    int16_t  depth_bias;
    uint16_t fog_mode;
    uint8_t  color_format, origin, render_buf, cull_mode;
    uint8_t  cc_func, cc_factor, cc_local, cc_other;
    uint8_t  ac_func, ac_factor, ac_local, ac_other;
    uint8_t  flags0; /* cc_inv|ac_inv|delta0|alpha_lit|cm_rgb|cm_a|dm|chroma_en */
    uint8_t  blend_rgb_sf, blend_rgb_df, blend_a_sf;
    uint8_t  blend_a_df, alpha_test_func, alpha_test_ref, depth_mode;
    uint8_t  depth_func, dither_mode, lfb_const_alpha, lfb_color_fmt;
    uint16_t lfb_const_depth;
    uint8_t  lfb_swiz, lfb_swap;
    g2_packed_tmu_t tmu[2];
    uint8_t  fog_table[64];
} g2_packed_state_t;

_Static_assert(sizeof(g2_packed_state_t) <= 312u, "g2_packed_state_t exceeds 312-byte Glide 2.x GrState!");

static GrMipMapInfo g_mm_info_pub[GLIDE_MAX_MIPMAPS];

/* ---- Glide 2.x -> Canonical Normalization Helpers ---- */

static inline int32_t g2_lod_to_log2(FxI32 lod) {
    /* Glide 2.x: 0 = 256 (log2=8) .. 8 = 1 (log2=0) */
    int32_t l = 8 - lod;
    if (l < 0) l = 0;
    if (l > 8) l = 8;
    return l;
}

static inline FxI32 log2_to_g2_lod(int32_t log2v) {
    int32_t l = 8 - log2v;
    if (l < 0) l = 0;
    if (l > 8) l = 8;
    return l;
}

static inline int32_t g2_aspect_to_log2(FxI32 asp) {
    /* Glide 2.x: 0=8x1 (+3), 1=4x1 (+2), 2=2x1 (+1), 3=1x1 (0), 4=1x2 (-1), 5=1x4 (-2), 6=1x8 (-3) */
    int32_t a = 3 - asp;
    if (a < -3) a = -3;
    if (a >  3) a =  3;
    return a;
}

static inline FxI32 log2_to_g2_aspect(int32_t a) {
    int32_t asp = 3 - a;
    if (asp < 0) asp = 0;
    if (asp > 6) asp = 6;
    return asp;
}

static void g2_info_to_desc(const GrTexInfo *info, g_tex_desc_t *desc) {
    desc->small_lod_log2 = g2_lod_to_log2(info->smallLod);
    desc->large_lod_log2 = g2_lod_to_log2(info->largeLod);
    desc->aspect_log2    = g2_aspect_to_log2(info->aspectRatio);
    desc->format         = (uint32_t)info->format;
}

static void g2_vtx_to_in(const GrVertex *v, g_vtx_in_t *out) {
    const g_render_state_t *s = &g_glide.st;
    uint32_t fog_base = s->fog_mode & 0xFFu;
    int uses_tex = (s->cc_other == G_COMBINE_OTHER_TEXTURE ||
                    s->ac_other == G_COMBINE_OTHER_TEXTURE ||
                    s->cc_factor == G_COMBINE_FACTOR_TEXTURE_ALPHA ||
                    s->cc_factor == G_COMBINE_FACTOR_TEXTURE_RGB ||
                    s->cc_factor == G_COMBINE_FACTOR_ONE_MINUS_TEXTURE_ALPHA ||
                    s->ac_factor == G_COMBINE_FACTOR_TEXTURE_ALPHA ||
                    s->ac_factor == G_COMBINE_FACTOR_ONE_MINUS_TEXTURE_ALPHA);
    int uses_w = (s->depth_mode == G_DEPTH_WBUFFER || s->depth_mode == G_DEPTH_WBUFFER_BIAS ||
                  fog_base == G_FOG_WITH_TABLE_W || uses_tex);

    out->x = v->x;
    out->y = v->y;
    out->z = v->z;
    out->r = v->r;
    out->g = v->g;
    out->b = v->b;
    out->a = v->a;
    out->ooz = v->ooz;
    out->oow = v->oow;
    out->fog_ext = v->oow;
    out->sow[0] = v->tmuvtx[0].sow;
    out->tow[0] = v->tmuvtx[0].tow;
    out->q[0]   = v->tmuvtx[0].oow;
    {
        /* Per 3dfx Voodoo2 hardware (GR_STWHINT_ST_DIFF_TMU1 = bit 4): when both TMU0
         * and TMU1 sample their own textures and ST_DIFF_TMU1 is clear, TMU1 inherits
         * TMU0's (sow, tow) coordinates (used by detail-texture and trilinear passes). */
        int t0_uses_local =
            (s->tmu[0].rgb_func != G_COMBINE_FUNC_ZERO &&
             !(s->tmu[0].rgb_func == G_COMBINE_FUNC_SCALE_OTHER &&
               s->tmu[0].rgb_factor != G_COMBINE_FACTOR_LOCAL &&
               s->tmu[0].rgb_factor != G_COMBINE_FACTOR_LOCAL_ALPHA &&
               s->tmu[0].rgb_factor != G_COMBINE_FACTOR_ONE_MINUS_LOCAL &&
               s->tmu[0].rgb_factor != G_COMBINE_FACTOR_ONE_MINUS_LOCAL_ALPHA)) ||
            (s->tmu[0].alpha_func != G_COMBINE_FUNC_ZERO &&
             !(s->tmu[0].alpha_func == G_COMBINE_FUNC_SCALE_OTHER &&
               s->tmu[0].alpha_factor != G_COMBINE_FACTOR_LOCAL &&
               s->tmu[0].alpha_factor != G_COMBINE_FACTOR_LOCAL_ALPHA &&
               s->tmu[0].alpha_factor != G_COMBINE_FACTOR_ONE_MINUS_LOCAL &&
               s->tmu[0].alpha_factor != G_COMBINE_FACTOR_ONE_MINUS_LOCAL_ALPHA));
        int t1_diff_st = (!t0_uses_local) || ((s->stw_hint & (1u << 4)) != 0u);
        out->sow[1] = t1_diff_st ? v->tmuvtx[1].sow : v->tmuvtx[0].sow;
        out->tow[1] = t1_diff_st ? v->tmuvtx[1].tow : v->tmuvtx[0].tow;
    }
    out->q[1]   = v->tmuvtx[1].oow;
    out->has_oow = (uint8_t)(uses_w ? 1u : 0u);
    out->has_q[0] = (uint8_t)((s->stw_hint & (1u << 1)) ? 1u : 0u); /* GR_STWHINT_W_DIFF_TMU0 */
    out->has_q[1] = (uint8_t)((s->stw_hint & (1u << 3)) ? 1u : 0u); /* GR_STWHINT_W_DIFF_TMU1 */
    out->has_fog  = 0u;
    out->clip_coords = 0u;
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
 * Glide 2.x Exported Functions (All __stdcall, 121 exports)
 * ========================================================================= */

/* ---- Management & SST ---- */

void WINAPI grGlideInit(void) {
    gc_init(0);
}

void WINAPI grGlideShutdown(void) {
    gc_shutdown();
}

void WINAPI grGlideGetVersion(char version[80]) {
    if (version) g_strcpy_s(version, 80u, "Glide 2.60 (VirtIO-GPU VirGL 3D)");
}

void WINAPI grGlideGetState(void *state_ptr) {
    g2_packed_state_t *ps = (g2_packed_state_t *)state_ptr;
    const g_render_state_t *s = &g_glide.st;
    uint32_t t;
    if (!ps) return;
    g_memset(ps, 0, sizeof(*ps));
    ps->magic = 0x32444C47u; /* 'GLD2' */
    ps->constant_color     = s->constant_color;
    ps->constant_color_raw = s->constant_color_raw;
    ps->chroma_key         = s->chroma_key;
    ps->fog_color          = s->fog_color;
    ps->stw_hint           = s->stw_hint;
    ps->clip_minx          = (uint16_t)s->clip_minx;
    ps->clip_miny          = (uint16_t)s->clip_miny;
    ps->clip_maxx          = (uint16_t)s->clip_maxx;
    ps->clip_maxy          = (uint16_t)s->clip_maxy;
    ps->depth_bias         = (int16_t)s->depth_bias;
    ps->fog_mode           = (uint16_t)s->fog_mode;
    ps->color_format       = (uint8_t)s->color_format;
    ps->origin             = (uint8_t)s->origin;
    ps->render_buf         = (uint8_t)s->render_buf;
    ps->cull_mode          = (uint8_t)s->cull_mode;
    ps->cc_func            = (uint8_t)s->cc_func;
    ps->cc_factor          = (uint8_t)s->cc_factor;
    ps->cc_local           = (uint8_t)s->cc_local;
    ps->cc_other           = (uint8_t)s->cc_other;
    ps->ac_func            = (uint8_t)s->ac_func;
    ps->ac_factor          = (uint8_t)s->ac_factor;
    ps->ac_local           = (uint8_t)s->ac_local;
    ps->ac_other           = (uint8_t)s->ac_other;
    ps->flags0 = (uint8_t)((s->cc_invert ? 1u : 0u) |
                           (s->ac_invert ? 2u : 0u) |
                           (s->delta0_mode ? 4u : 0u) |
                           (s->alpha_controls_itrgb ? 8u : 0u) |
                           (s->color_mask_rgb ? 16u : 0u) |
                           (s->color_mask_a ? 32u : 0u) |
                           (s->depth_mask ? 64u : 0u) |
                           (s->chroma_en ? 128u : 0u));
    ps->blend_rgb_sf    = (uint8_t)s->blend_rgb_sf;
    ps->blend_rgb_df    = (uint8_t)s->blend_rgb_df;
    ps->blend_a_sf      = (uint8_t)s->blend_a_sf;
    ps->blend_a_df      = (uint8_t)s->blend_a_df;
    ps->alpha_test_func = (uint8_t)s->alpha_test_func;
    ps->alpha_test_ref  = s->alpha_test_ref;
    ps->depth_mode      = (uint8_t)s->depth_mode;
    ps->depth_func      = (uint8_t)s->depth_func;
    ps->dither_mode     = (uint8_t)s->dither_mode;
    ps->lfb_const_alpha = s->lfb_const_alpha;
    ps->lfb_color_fmt   = (uint8_t)s->lfb_color_fmt;
    ps->lfb_const_depth = (uint16_t)s->lfb_const_depth;
    ps->lfb_swiz        = s->lfb_swizzle_bytes;
    ps->lfb_swap        = s->lfb_swap_words;
    for (t = 0u; t < 2u; t++) {
        ps->tmu[t].start_addr   = s->tmu[t].start_addr;
        ps->tmu[t].even_odd     = (uint8_t)s->tmu[t].even_odd;
        ps->tmu[t].valid        = s->tmu[t].valid;
        ps->tmu[t].multibase_en = s->tmu[t].multibase_en;
        ps->tmu[t].ncc_select   = s->tmu[t].ncc_select;
        ps->tmu[t].small_lod    = (int8_t)s->tmu[t].info.small_lod_log2;
        ps->tmu[t].large_lod    = (int8_t)s->tmu[t].info.large_lod_log2;
        ps->tmu[t].aspect       = (int8_t)s->tmu[t].info.aspect_log2;
        ps->tmu[t].fmt          = (uint8_t)s->tmu[t].info.format;
        ps->tmu[t].rgb_func     = (uint8_t)s->tmu[t].rgb_func;
        ps->tmu[t].rgb_factor   = (uint8_t)s->tmu[t].rgb_factor;
        ps->tmu[t].alpha_func   = (uint8_t)s->tmu[t].alpha_func;
        ps->tmu[t].alpha_factor = (uint8_t)s->tmu[t].alpha_factor;
        ps->tmu[t].rgb_inv      = s->tmu[t].rgb_invert;
        ps->tmu[t].alpha_inv    = s->tmu[t].alpha_invert;
        ps->tmu[t].s_clamp      = (uint8_t)s->tmu[t].s_clamp;
        ps->tmu[t].t_clamp      = (uint8_t)s->tmu[t].t_clamp;
        ps->tmu[t].min_f        = (uint8_t)s->tmu[t].min_filter;
        ps->tmu[t].mag_f        = (uint8_t)s->tmu[t].mag_filter;
        ps->tmu[t].mm_mode      = (uint8_t)s->tmu[t].mipmap_mode;
        ps->tmu[t].lod_blend    = s->tmu[t].lod_blend;
        ps->tmu[t].detail_bias  = (int8_t)s->tmu[t].detail_bias;
        ps->tmu[t].detail_scale = s->tmu[t].detail_scale;
        ps->tmu[t].lod_bias     = s->tmu[t].lod_bias;
        ps->tmu[t].detail_max   = s->tmu[t].detail_max;
    }
    g_memcpy(ps->fog_table, s->fog_table, 64u);
}

void WINAPI grGlideSetState(const void *state_ptr) {
    const g2_packed_state_t *ps = (const g2_packed_state_t *)state_ptr;
    g_render_state_t *s = &g_glide.st;
    uint32_t t;
    if (!ps || ps->magic != 0x32444C47u) return;
    gv_flush_batch(&g_glide);
    s->constant_color      = ps->constant_color;
    s->constant_color_raw  = ps->constant_color_raw;
    s->chroma_key          = ps->chroma_key;
    s->fog_color           = ps->fog_color;
    s->stw_hint            = ps->stw_hint;
    s->clip_minx           = ps->clip_minx;
    s->clip_miny           = ps->clip_miny;
    s->clip_maxx           = ps->clip_maxx;
    s->clip_maxy           = ps->clip_maxy;
    s->depth_bias          = ps->depth_bias;
    s->fog_mode            = ps->fog_mode;
    s->color_format        = ps->color_format;
    s->origin              = ps->origin;
    s->render_buf          = ps->render_buf;
    s->cull_mode           = ps->cull_mode;
    s->cc_func             = ps->cc_func;
    s->cc_factor           = ps->cc_factor;
    s->cc_local            = ps->cc_local;
    s->cc_other            = ps->cc_other;
    s->ac_func             = ps->ac_func;
    s->ac_factor           = ps->ac_factor;
    s->ac_local            = ps->ac_local;
    s->ac_other            = ps->ac_other;
    s->cc_invert           = (uint8_t)((ps->flags0 & 1u) ? 1u : 0u);
    s->ac_invert           = (uint8_t)((ps->flags0 & 2u) ? 1u : 0u);
    s->delta0_mode         = (uint8_t)((ps->flags0 & 4u) ? 1u : 0u);
    s->alpha_controls_itrgb = (uint8_t)((ps->flags0 & 8u) ? 1u : 0u);
    s->color_mask_rgb      = (uint8_t)((ps->flags0 & 16u) ? 1u : 0u);
    s->color_mask_a        = (uint8_t)((ps->flags0 & 32u) ? 1u : 0u);
    s->depth_mask          = (uint8_t)((ps->flags0 & 64u) ? 1u : 0u);
    s->chroma_en           = (uint8_t)((ps->flags0 & 128u) ? 1u : 0u);
    s->blend_rgb_sf        = ps->blend_rgb_sf;
    s->blend_rgb_df        = ps->blend_rgb_df;
    s->blend_a_sf          = ps->blend_a_sf;
    s->blend_a_df          = ps->blend_a_df;
    s->alpha_test_func     = ps->alpha_test_func;
    s->alpha_test_ref      = ps->alpha_test_ref;
    s->depth_mode          = ps->depth_mode;
    s->depth_func          = ps->depth_func;
    s->dither_mode         = ps->dither_mode;
    s->lfb_const_alpha     = ps->lfb_const_alpha;
    s->lfb_color_fmt       = ps->lfb_color_fmt;
    s->lfb_const_depth     = ps->lfb_const_depth;
    s->lfb_swizzle_bytes   = ps->lfb_swiz;
    s->lfb_swap_words      = ps->lfb_swap;
    for (t = 0u; t < 2u; t++) {
        s->tmu[t].start_addr          = ps->tmu[t].start_addr;
        s->tmu[t].even_odd            = ps->tmu[t].even_odd;
        s->tmu[t].valid               = ps->tmu[t].valid;
        s->tmu[t].multibase_en        = ps->tmu[t].multibase_en;
        s->tmu[t].ncc_select          = ps->tmu[t].ncc_select;
        s->tmu[t].info.small_lod_log2 = ps->tmu[t].small_lod;
        s->tmu[t].info.large_lod_log2 = ps->tmu[t].large_lod;
        s->tmu[t].info.aspect_log2    = ps->tmu[t].aspect;
        s->tmu[t].info.format         = ps->tmu[t].fmt;
        s->tmu[t].rgb_func            = ps->tmu[t].rgb_func;
        s->tmu[t].rgb_factor          = ps->tmu[t].rgb_factor;
        s->tmu[t].alpha_func          = ps->tmu[t].alpha_func;
        s->tmu[t].alpha_factor        = ps->tmu[t].alpha_factor;
        s->tmu[t].rgb_invert          = ps->tmu[t].rgb_inv;
        s->tmu[t].alpha_invert        = ps->tmu[t].alpha_inv;
        s->tmu[t].s_clamp             = ps->tmu[t].s_clamp;
        s->tmu[t].t_clamp             = ps->tmu[t].t_clamp;
        s->tmu[t].min_filter          = ps->tmu[t].min_f;
        s->tmu[t].mag_filter          = ps->tmu[t].mag_f;
        s->tmu[t].mipmap_mode         = ps->tmu[t].mm_mode;
        s->tmu[t].lod_blend           = ps->tmu[t].lod_blend;
        s->tmu[t].detail_bias         = ps->tmu[t].detail_bias;
        s->tmu[t].detail_scale        = ps->tmu[t].detail_scale;
        s->tmu[t].lod_bias            = ps->tmu[t].lod_bias;
        s->tmu[t].detail_max          = ps->tmu[t].detail_max;
        gc_update_tmu_scales(&g_glide, t);
        g_glide.tmu_last_hit[t]       = -1;
    }
    g_memcpy(s->fog_table, ps->fog_table, 64u);
    g_glide.fb_dirty = 1u;
    g_glide.vp_dirty = 1u;
    g_glide.scissor_dirty = 1u;
    g_glide.fs_const_dirty = 1u;
    g_glide.fog_table_dirty = 1u;
    g_glide.state_dirty = 1u;
}

void WINAPI grGlideShamelessPlug(const FxBool on) {
    g_glide.shameless_plug = (uint8_t)(on ? 1u : 0u);
}

void WINAPI grHints(FxU32 hintType, FxU32 hintMask) {
    if (hintType == 0u) { /* GR_HINT_STWHINT */
        if (g_glide.st.stw_hint == hintMask) return;
        gv_flush_batch(&g_glide);
        g_glide.st.stw_hint = hintMask;
        g_glide.state_dirty = 1u;
    }
}

void WINAPI grErrorSetCallback(GrErrorCallbackFnc_t fnc) {
    g_glide.err_cb = fnc;
}

FxBool WINAPI grSstQueryBoards(GrHwConfiguration *hwconfig) {
    if (!hwconfig) return FXFALSE;
    g_memset(hwconfig, 0, sizeof(*hwconfig));
    hwconfig->num_sst = 1;
    hwconfig->SSTs[0].type = 3; /* GR_SSTTYPE_Voodoo2 */
    return FXTRUE;
}

FxBool WINAPI grSstQueryHardware(GrHwConfiguration *hwconfig) {
    if (!hwconfig) return FXFALSE;
    if (!g_glide.inited) {
        if (!gc_init(0)) return FXFALSE;
    }
    g_memset(hwconfig, 0, sizeof(*hwconfig));
    hwconfig->num_sst = 1;
    hwconfig->SSTs[0].type = 3; /* GR_SSTTYPE_Voodoo2 */
    hwconfig->SSTs[0].sstBoard.Voodoo2Config.fbRam     = 4;
    hwconfig->SSTs[0].sstBoard.Voodoo2Config.fbiRev    = 2;
    hwconfig->SSTs[0].sstBoard.Voodoo2Config.nTexelfx  = 2;
    hwconfig->SSTs[0].sstBoard.Voodoo2Config.sliDetect = FXFALSE;
    hwconfig->SSTs[0].sstBoard.Voodoo2Config.tmuConfig[0].tmuRev = 1;
    hwconfig->SSTs[0].sstBoard.Voodoo2Config.tmuConfig[0].tmuRam = 4;
    hwconfig->SSTs[0].sstBoard.Voodoo2Config.tmuConfig[1].tmuRev = 1;
    hwconfig->SSTs[0].sstBoard.Voodoo2Config.tmuConfig[1].tmuRam = 4;
    return FXTRUE;
}

void WINAPI grSstSelect(int which_sst) { (void)which_sst; }

FxBool WINAPI grSstWinOpen(FxU32 hWnd, FxI32 res, FxI32 refresh,
                           FxI32 color_fmt, FxI32 origin,
                           int nColBuffers, int nAuxBuffers) {
    return gc_win_open(hWnd, (uint32_t)res, (uint32_t)refresh,
                       (uint32_t)color_fmt, (uint32_t)origin,
                       nColBuffers, nAuxBuffers) ? FXTRUE : FXFALSE;
}

void WINAPI grSstWinClose(void) {
    gc_win_close();
}

FxBool WINAPI grSstControl(FxU32 code) {
    (void)code;
    return FXTRUE;
}

void WINAPI grSstOrigin(FxI32 origin) {
    uint32_t org = (origin == G_ORIGIN_LOWER_LEFT) ? G_ORIGIN_LOWER_LEFT : G_ORIGIN_UPPER_LEFT;
    if (g_glide.st.origin == org) return;
    gv_flush_batch(&g_glide);
    g_glide.st.origin = org;
    g_glide.scissor_dirty = 1u;
    g_glide.state_dirty   = 1u;
}

FxU32 WINAPI grSstScreenWidth(void)  { return g_glide.width ? g_glide.width : 640u; }
FxU32 WINAPI grSstScreenHeight(void) { return g_glide.height ? g_glide.height : 480u; }
FxU32 WINAPI grSstStatus(void)       { return 0x0FFFF03Fu; /* FIFO free, idle */ }
FxU32 WINAPI grSstVideoLine(void)    { return (GetTickCount() * 30u) % (g_glide.height ? g_glide.height : 480u); }
FxBool WINAPI grSstVRetraceOn(void)  { return ((GetTickCount() & 15u) == 0u) ? FXTRUE : FXFALSE; }
FxBool WINAPI grSstIsBusy(void)      { return FXFALSE; }

void WINAPI grSstIdle(void) {
    gv_flush_batch(&g_glide);
    if (g_glide.front_dirty) gv_present_front_now(&g_glide);
    else gv_cb_flush(&g_glide, 0);
}

void WINAPI grSstPerfStats(GrSstPerfStats_t *pStats) {
    if (!pStats) return;
    pStats->pixelsIn   = g_glide.stat_pixels_in;
    pStats->chromaFail = 0u;
    pStats->zFuncFail  = 0u;
    pStats->aFuncFail  = 0u;
    pStats->pixelsOut  = g_glide.stat_pixels_out;
}

void WINAPI grSstResetPerfStats(void) {
    g_glide.stat_pixels_in = 0u;
    g_glide.stat_pixels_out = 0u;
}

void WINAPI grResetTriStats(void) {
    g_glide.stat_tris_in = 0u;
    g_glide.stat_tris_out = 0u;
}

void WINAPI grTriStats(FxU32 *trisProcessed, FxU32 *trisDrawn) {
    if (trisProcessed) *trisProcessed = g_glide.stat_tris_in;
    if (trisDrawn)     *trisDrawn     = g_glide.stat_tris_out;
}

void WINAPI grCheckForRoom(FxI32 n) { (void)n; }

/* ---- Buffer Operations ---- */

void WINAPI grBufferClear(GrColor_t color, GrAlpha_t alpha, FxU16 depth) {
    uint32_t argb = gc_color_to_argb(color, g_glide.st.color_format);
    gv_clear(&g_glide, argb, alpha, (uint32_t)depth);
}

int WINAPI grBufferNumPending(void) { return 0; }

void WINAPI grBufferSwap(int swap_interval) {
    gv_swap_buffers(&g_glide, (uint32_t)(swap_interval > 0 ? swap_interval : 0));
}

void WINAPI grRenderBuffer(FxI32 buffer) {
    uint32_t rb = (buffer == G_BUFFER_FRONTBUFFER) ? G_BUFFER_FRONTBUFFER : G_BUFFER_BACKBUFFER;
    if (g_glide.st.render_buf == rb) return;
    gv_flush_batch(&g_glide);
    g_glide.st.render_buf = rb;
    g_glide.fb_dirty = 1u;
    g_glide.state_dirty = 1u;
}

/* ---- Primitive Rendering ---- */

void WINAPI grDrawPoint(const GrVertex *pt) {
    g_vtx_in_t v;
    if (!pt) return;
    g2_vtx_to_in(pt, &v);
    gc_draw_point(&v);
}

void WINAPI grDrawLine(const GrVertex *v1, const GrVertex *v2) {
    g_vtx_in_t a, b;
    if (!v1 || !v2) return;
    g2_vtx_to_in(v1, &a);
    g2_vtx_to_in(v2, &b);
    gc_draw_line(&a, &b);
}

void WINAPI grDrawTriangle(const GrVertex *a, const GrVertex *b, const GrVertex *c) {
    g_vtx_in_t va, vb, vc;
    if (!a || !b || !c) return;
    g2_vtx_to_in(a, &va);
    g2_vtx_to_in(b, &vb);
    g2_vtx_to_in(c, &vc);
    gc_draw_triangle(&va, &vb, &vc);
}

void WINAPI grDrawPolygon(int nverts, const int ilist[], const GrVertex vlist[]) {
    int i;
    if (nverts < 3 || !ilist || !vlist) return;
    for (i = 1; i < nverts - 1; i++) {
        grDrawTriangle(&vlist[ilist[0]], &vlist[ilist[i]], &vlist[ilist[i + 1]]);
    }
}

void WINAPI grDrawPolygonVertexList(int nverts, const GrVertex vlist[]) {
    int i;
    if (nverts < 3 || !vlist) return;
    for (i = 1; i < nverts - 1; i++) {
        grDrawTriangle(&vlist[0], &vlist[i], &vlist[i + 1]);
    }
}

void WINAPI grDrawPlanarPolygon(int nverts, const int ilist[], const GrVertex vlist[]) {
    grDrawPolygon(nverts, ilist, vlist);
}

void WINAPI grDrawPlanarPolygonVertexList(int nverts, const GrVertex vlist[]) {
    grDrawPolygonVertexList(nverts, vlist);
}

void WINAPI grAADrawPoint(const GrVertex *pt) { grDrawPoint(pt); }
void WINAPI grAADrawLine(const GrVertex *v1, const GrVertex *v2) { grDrawLine(v1, v2); }
void WINAPI grAADrawPolygon(const int nverts, const int ilist[], const GrVertex vlist[]) {
    grDrawPolygon(nverts, ilist, vlist);
}
void WINAPI grAADrawPolygonVertexList(const int nverts, const GrVertex vlist[]) {
    grDrawPolygonVertexList(nverts, vlist);
}
void WINAPI grAADrawTriangle(const GrVertex *a, const GrVertex *b, const GrVertex *c,
                             FxBool ab_aa, FxBool bc_aa, FxBool ca_aa) {
    (void)ab_aa; (void)bc_aa; (void)ca_aa;
    grDrawTriangle(a, b, c);
}

/* ---- Render State Configuration ---- */

void WINAPI grAlphaBlendFunction(FxI32 rgb_sf, FxI32 rgb_df, FxI32 alpha_sf, FxI32 alpha_df) {
    if (g_glide.st.blend_rgb_sf == (uint32_t)rgb_sf &&
        g_glide.st.blend_rgb_df == (uint32_t)rgb_df &&
        g_glide.st.blend_a_sf   == (uint32_t)alpha_sf &&
        g_glide.st.blend_a_df   == (uint32_t)alpha_df) {
        return;
    }
    gv_flush_batch(&g_glide);
    g_glide.st.blend_rgb_sf = (uint32_t)rgb_sf;
    g_glide.st.blend_rgb_df = (uint32_t)rgb_df;
    g_glide.st.blend_a_sf   = (uint32_t)alpha_sf;
    g_glide.st.blend_a_df   = (uint32_t)alpha_df;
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
    if (g_glide.st.cc_func     == (uint32_t)function &&
        g_glide.st.cc_factor   == (uint32_t)factor &&
        g_glide.st.cc_local    == (uint32_t)local &&
        g_glide.st.cc_other    == (uint32_t)other &&
        g_glide.st.cc_invert   == inv &&
        g_glide.st.delta0_mode == 0u) {
        return;
    }
    gv_flush_batch(&g_glide);
    g_glide.st.cc_func   = (uint32_t)function;
    g_glide.st.cc_factor = (uint32_t)factor;
    g_glide.st.cc_local  = (uint32_t)local;
    g_glide.st.cc_other  = (uint32_t)other;
    g_glide.st.cc_invert = inv;
    g_glide.st.delta0_mode = 0u;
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

void WINAPI grConstantColorValue4(float a, float r, float g, float b) {
    int ia = (int)a, ir = (int)r, ig = (int)g, ib = (int)b;
    uint32_t argb;
    if (ia < 0) ia = 0; else if (ia > 255) ia = 255;
    if (ir < 0) ir = 0; else if (ir > 255) ir = 255;
    if (ig < 0) ig = 0; else if (ig > 255) ig = 255;
    if (ib < 0) ib = 0; else if (ib > 255) ib = 255;
    argb = ((uint32_t)ia << 24) | ((uint32_t)ir << 16) | ((uint32_t)ig << 8) | (uint32_t)ib;
    if (g_glide.st.constant_color == argb) return;
    gv_flush_batch(&g_glide);
    g_glide.st.constant_color = argb;
    g_glide.fs_const_dirty = 1u;
    g_glide.state_dirty = 1u;
}

void WINAPI grDepthBiasLevel(FxI16 level) {
    if (g_glide.st.depth_bias == (int32_t)level) return;
    gv_flush_batch(&g_glide);
    g_glide.st.depth_bias = (int32_t)level;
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
    g_glide.st.blend_rgb_sf = G_BLEND_ONE;
    g_glide.st.blend_rgb_df = G_BLEND_ZERO;
    g_glide.st.blend_a_sf   = G_BLEND_ONE;
    g_glide.st.blend_a_df   = G_BLEND_ZERO;
    g_glide.st.alpha_test_func = PIPE_FUNC_ALWAYS;
    g_glide.st.chroma_en    = 0u;
    g_glide.st.depth_mode   = G_DEPTH_DISABLE;
    g_glide.st.fog_mode     = G_FOG_DISABLE;
    g_glide.state_dirty     = 1u;
}

void WINAPI grDitherMode(FxI32 mode) {
    if (g_glide.st.dither_mode == (uint32_t)mode) return;
    gv_flush_batch(&g_glide);
    g_glide.st.dither_mode = (uint32_t)mode;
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
    if (g_glide.st.fog_mode == (uint32_t)mode) return;
    gv_flush_batch(&g_glide);
    /* Glide 2.x fog enum values match canonical G_FOG_* directly (0=DIS,1=ALPHA,2=TABLE_W,3=Z,0x100=MULT2,0x200=ADD2) */
    g_glide.st.fog_mode = (uint32_t)mode;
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

void WINAPI grGammaCorrectionValue(float value) {
    gc_gamma_set_rgb(value, value, value);
}

void WINAPI grSplash(float x, float y, float width, float height, FxU32 frame) {
    (void)x; (void)y; (void)width; (void)height; (void)frame;
}

/* ---- Texture Control ---- */

FxU32 WINAPI grTexCalcMemRequired(FxI32 lodmin, FxI32 lodmax, FxI32 aspect, FxI32 fmt) {
    return gc_tex_calc_mem(g2_lod_to_log2(lodmin), g2_lod_to_log2(lodmax),
                           g2_aspect_to_log2(aspect), (uint32_t)fmt, G_MIPMAPMASK_BOTH);
}

FxU32 WINAPI grTexTextureMemRequired(FxU32 evenOdd, GrTexInfo *info) {
    if (!info) return 0u;
    return gc_tex_calc_mem(g2_lod_to_log2(info->smallLod), g2_lod_to_log2(info->largeLod),
                           g2_aspect_to_log2(info->aspectRatio), (uint32_t)info->format, evenOdd);
}

FxU32 WINAPI grTexMinAddress(FxI32 tmu) { (void)tmu; return 0u; }
FxU32 WINAPI grTexMaxAddress(FxI32 tmu) { (void)tmu; return GLIDE_TMU_MEM_BYTES - 8u; }

void WINAPI grTexNCCTable(FxI32 tmu, FxU32 table) {
    uint8_t sel = (uint8_t)(table & 1u);
    if (tmu < 0 || tmu >= (FxI32)GLIDE_NUM_TMUS) return;
    if (g_glide.st.tmu[tmu].ncc_select == sel) return;
    gv_flush_batch(&g_glide);
    g_glide.st.tmu[tmu].ncc_select = sel;
    g_glide.tmu_last_hit[tmu] = -1;
    g_glide.state_dirty = 1u;
}

void WINAPI grTexSource(FxI32 tmu, FxU32 startAddress, FxU32 evenOdd, GrTexInfo *info) {
    g_tex_desc_t desc;
    if (!info) return;
    g2_info_to_desc(info, &desc);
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

void WINAPI grTexCombineFunction(FxI32 tmu, FxI32 fnc) {
    switch (fnc) {
    case 0: /* ZERO */
        grTexCombine(tmu, G_COMBINE_FUNC_ZERO, G_COMBINE_FACTOR_ZERO,
                     G_COMBINE_FUNC_ZERO, G_COMBINE_FACTOR_ZERO, FXFALSE, FXFALSE);
        break;
    case 1: /* DECAL */
        grTexCombine(tmu, G_COMBINE_FUNC_LOCAL, G_COMBINE_FACTOR_ZERO,
                     G_COMBINE_FUNC_LOCAL, G_COMBINE_FACTOR_ZERO, FXFALSE, FXFALSE);
        break;
    case 2: /* OTHER */
        grTexCombine(tmu, G_COMBINE_FUNC_SCALE_OTHER, G_COMBINE_FACTOR_ONE,
                     G_COMBINE_FUNC_SCALE_OTHER, G_COMBINE_FACTOR_ONE, FXFALSE, FXFALSE);
        break;
    case 3: /* ADD */
        grTexCombine(tmu, G_COMBINE_FUNC_SCALE_OTHER_ADD_LOCAL, G_COMBINE_FACTOR_ONE,
                     G_COMBINE_FUNC_SCALE_OTHER_ADD_LOCAL, G_COMBINE_FACTOR_ONE, FXFALSE, FXFALSE);
        break;
    case 4: /* MULTIPLY */
        grTexCombine(tmu, G_COMBINE_FUNC_SCALE_OTHER, G_COMBINE_FACTOR_LOCAL,
                     G_COMBINE_FUNC_SCALE_OTHER, G_COMBINE_FACTOR_LOCAL, FXFALSE, FXFALSE);
        break;
    case 5: /* SUBTRACT */
        grTexCombine(tmu, G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL, G_COMBINE_FACTOR_ONE,
                     G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL, G_COMBINE_FACTOR_ONE, FXFALSE, FXFALSE);
        break;
    case 6: /* DETAIL */
        grTexCombine(tmu, G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL_ADD_LOCAL, G_COMBINE_FACTOR_TEXTURE_ALPHA,
                     G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL_ADD_LOCAL, G_COMBINE_FACTOR_TEXTURE_ALPHA, FXFALSE, FXFALSE);
        break;
    case 7: /* DETAIL_OTHER */
        grTexCombine(tmu, G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL_ADD_LOCAL, G_COMBINE_FACTOR_ONE_MINUS_TEXTURE_ALPHA,
                     G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL_ADD_LOCAL, G_COMBINE_FACTOR_ONE_MINUS_TEXTURE_ALPHA, FXFALSE, FXFALSE);
        break;
    case 8: /* TRILINEAR_ODD */
        grTexCombine(tmu, G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL_ADD_LOCAL, G_COMBINE_FACTOR_ONE_MINUS_LOD_FRACTION,
                     G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL_ADD_LOCAL, G_COMBINE_FACTOR_ONE_MINUS_LOD_FRACTION, FXFALSE, FXFALSE);
        break;
    case 9: /* TRILINEAR_EVEN */
        grTexCombine(tmu, G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL_ADD_LOCAL, G_COMBINE_FACTOR_TEXTURE_RGB,
                     G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL_ADD_LOCAL, G_COMBINE_FACTOR_TEXTURE_RGB, FXFALSE, FXFALSE);
        break;
    case 10: /* ONE */
        grTexCombine(tmu, G_COMBINE_FUNC_ZERO, G_COMBINE_FACTOR_ZERO,
                     G_COMBINE_FUNC_ZERO, G_COMBINE_FACTOR_ZERO, FXTRUE, FXTRUE);
        break;
    default:
        grTexCombine(tmu, G_COMBINE_FUNC_LOCAL, G_COMBINE_FACTOR_ZERO,
                     G_COMBINE_FUNC_LOCAL, G_COMBINE_FACTOR_ZERO, FXFALSE, FXFALSE);
        break;
    }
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
    g2_info_to_desc(info, &desc);
    gc_tex_download_mipmap((uint32_t)tmu, startAddress, evenOdd, &desc, info->data);
}

void WINAPI grTexDownloadMipMapLevel(FxI32 tmu, FxU32 startAddress, FxI32 thisLod,
                                     FxI32 largeLod, FxI32 aspectRatio, FxI32 format,
                                     FxU32 evenOdd, void *data) {
    uint32_t lw = 1u, lh = 1u;
    int32_t tl = g2_lod_to_log2(thisLod);
    int32_t ll = g2_lod_to_log2(largeLod);
    int32_t as = g2_aspect_to_log2(aspectRatio);
    gc_tex_level_dims(tl, as, &lw, &lh);
    gc_tex_download_level_partial((uint32_t)tmu, startAddress, tl, ll, as,
                                  (uint32_t)format, evenOdd, data, 0, (int)lh - 1);
}

void WINAPI grTexDownloadMipMapLevelPartial(FxI32 tmu, FxU32 startAddress, FxI32 thisLod,
                                            FxI32 largeLod, FxI32 aspectRatio, FxI32 format,
                                            FxU32 evenOdd, void *data, int start, int end) {
    gc_tex_download_level_partial((uint32_t)tmu, startAddress,
                                  g2_lod_to_log2(thisLod), g2_lod_to_log2(largeLod),
                                  g2_aspect_to_log2(aspectRatio), (uint32_t)format,
                                  evenOdd, data, start, end);
}

void WINAPI ConvertAndDownloadRle(FxI32 tmu, FxU32 startAddress, FxI32 thisLod,
                                  FxI32 largeLod, FxI32 aspectRatio, FxI32 format,
                                  FxU32 evenOdd, FxU8 *bm_data, long bm_h,
                                  FxU32 u0, FxU32 v0, FxU32 width, FxU32 height,
                                  FxU32 dest_width, FxU32 dest_height, FxU16 *tlut) {
    (void)tmu; (void)startAddress; (void)thisLod; (void)largeLod; (void)aspectRatio;
    (void)format; (void)evenOdd; (void)bm_data; (void)bm_h; (void)u0; (void)v0;
    (void)width; (void)height; (void)dest_width; (void)dest_height; (void)tlut;
}

void WINAPI grTexDownloadTable(FxI32 tmu, FxU32 type, void *data) {
    uint32_t t;
    if (tmu < 0 || tmu >= (FxI32)GLIDE_NUM_TMUS) return;
    /* Real 3dfx Voodoo2 Glide 2.x broadcasts palette and NCC tables to all TMUs
     * (single global palette model relied on by Unreal Engine 1 / UT99 GlideDrv). */
    for (t = 0u; t < GLIDE_NUM_TMUS; t++) {
        gc_tex_download_table(t, type, data, 0, 255);
    }
}

void WINAPI grTexDownloadTablePartial(FxI32 tmu, FxU32 type, void *data, int start, int end) {
    uint32_t t;
    if (tmu < 0 || tmu >= (FxI32)GLIDE_NUM_TMUS) return;
    for (t = 0u; t < GLIDE_NUM_TMUS; t++) {
        gc_tex_download_table(t, type, data, start, end);
    }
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
    /* Glide 2.x: GR_TEXBASE_256=0, 128=1, 64=2, 32_TO_1=3 -> canonical 3,2,1,0 */
    uint32_t ridx = (range <= 3u) ? (3u - range) : 0u;
    if (!info) return;
    g2_info_to_desc(info, &desc);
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
void WINAPI grLfbConstantDepth(FxU16 depth)     { g_glide.st.lfb_const_depth = depth; }

void WINAPI grLfbWriteColorSwizzle(FxBool swizzleBytes, FxBool swapWords) {
    g_glide.st.lfb_swizzle_bytes = (uint8_t)(swizzleBytes ? 1u : 0u);
    g_glide.st.lfb_swap_words    = (uint8_t)(swapWords ? 1u : 0u);
}

void WINAPI grLfbWriteColorFormat(FxI32 colorFormat) {
    g_glide.st.lfb_color_fmt = (uint32_t)colorFormat;
}

FxBool WINAPI grLfbWriteRegion(FxI32 dst_buffer, FxU32 dst_x, FxU32 dst_y,
                               FxU32 src_format, FxU32 src_width, FxU32 src_height,
                               FxI32 src_stride, void *src_data) {
    return gc_lfb_write_region((uint32_t)dst_buffer, dst_x, dst_y, src_format,
                               src_width, src_height, 0, src_stride, src_data)
               ? FXTRUE : FXFALSE;
}

FxBool WINAPI grLfbReadRegion(FxI32 src_buffer, FxU32 src_x, FxU32 src_y,
                              FxU32 src_width, FxU32 src_height,
                              FxU32 dst_stride, void *dst_data) {
    return gc_lfb_read_region((uint32_t)src_buffer, src_x, src_y, src_width, src_height,
                              dst_stride, dst_data) ? FXTRUE : FXFALSE;
}

/* ---- Glide 2.x Utility Functions (gu*) ---- */

void WINAPI guDrawTriangleWithClip(const GrVertex *a, const GrVertex *b, const GrVertex *c) {
    grDrawTriangle(a, b, c);
}

void WINAPI guAADrawTriangleWithClip(const GrVertex *a, const GrVertex *b, const GrVertex *c) {
    grAADrawTriangle(a, b, c, FXTRUE, FXTRUE, FXTRUE);
}

void WINAPI guDrawPolygonVertexListWithClip(int nverts, const GrVertex vlist[]) {
    grDrawPolygonVertexList(nverts, vlist);
}

void WINAPI guAlphaSource(FxI32 mode) {
    switch (mode) {
    case 0: /* CC_ALPHA */
        grAlphaCombine(G_COMBINE_FUNC_LOCAL, G_COMBINE_FACTOR_ZERO,
                       G_COMBINE_LOCAL_CONSTANT, G_COMBINE_OTHER_CONSTANT, FXFALSE);
        break;
    case 1: /* ITERATED_ALPHA */
        grAlphaCombine(G_COMBINE_FUNC_LOCAL, G_COMBINE_FACTOR_ZERO,
                       G_COMBINE_LOCAL_ITERATED, G_COMBINE_OTHER_CONSTANT, FXFALSE);
        break;
    case 2: /* TEXTURE_ALPHA */
        grAlphaCombine(G_COMBINE_FUNC_SCALE_OTHER, G_COMBINE_FACTOR_ONE,
                       G_COMBINE_LOCAL_CONSTANT, G_COMBINE_OTHER_TEXTURE, FXFALSE);
        break;
    case 3: /* TEXTURE_ALPHA_TIMES_ITERATED_ALPHA */
        grAlphaCombine(G_COMBINE_FUNC_SCALE_OTHER, G_COMBINE_FACTOR_LOCAL,
                       G_COMBINE_LOCAL_ITERATED, G_COMBINE_OTHER_TEXTURE, FXFALSE);
        break;
    default:
        break;
    }
}

void WINAPI guColorCombineFunction(FxI32 fnc) {
    uint8_t d0 = 0u;
    switch (fnc) {
    case 0x00: /* ZERO */
        grColorCombine(G_COMBINE_FUNC_ZERO, G_COMBINE_FACTOR_ZERO, G_COMBINE_LOCAL_CONSTANT, G_COMBINE_OTHER_CONSTANT, FXFALSE); break;
    case 0x01: /* CCRGB */
        grColorCombine(G_COMBINE_FUNC_LOCAL, G_COMBINE_FACTOR_ZERO, G_COMBINE_LOCAL_CONSTANT, G_COMBINE_OTHER_CONSTANT, FXFALSE); break;
    case 0x03: /* ITRGB_DELTA0 */
        d0 = 1u; /* fallthrough */
    case 0x02: /* ITRGB */
        grColorCombine(G_COMBINE_FUNC_LOCAL, G_COMBINE_FACTOR_ZERO, G_COMBINE_LOCAL_ITERATED, G_COMBINE_OTHER_CONSTANT, FXFALSE); break;
    case 0x04: /* DECAL_TEXTURE */
        grColorCombine(G_COMBINE_FUNC_SCALE_OTHER, G_COMBINE_FACTOR_ONE, G_COMBINE_LOCAL_CONSTANT, G_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case 0x05: /* TEXTURE_TIMES_CCRGB */
        grColorCombine(G_COMBINE_FUNC_SCALE_OTHER, G_COMBINE_FACTOR_LOCAL, G_COMBINE_LOCAL_CONSTANT, G_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case 0x07: /* TEXTURE_TIMES_ITRGB_DELTA0 */
        d0 = 1u; /* fallthrough */
    case 0x06: /* TEXTURE_TIMES_ITRGB */
        grColorCombine(G_COMBINE_FUNC_SCALE_OTHER, G_COMBINE_FACTOR_LOCAL, G_COMBINE_LOCAL_ITERATED, G_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case 0x08: /* TEXTURE_TIMES_ITRGB_ADD_ALPHA */
        grColorCombine(G_COMBINE_FUNC_SCALE_OTHER_ADD_LOCAL_ALPHA, G_COMBINE_FACTOR_LOCAL, G_COMBINE_LOCAL_ITERATED, G_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case 0x09: /* TEXTURE_TIMES_ALPHA */
        grColorCombine(G_COMBINE_FUNC_SCALE_OTHER, G_COMBINE_FACTOR_LOCAL_ALPHA, G_COMBINE_LOCAL_CONSTANT, G_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case 0x0A: /* TEXTURE_TIMES_ALPHA_ADD_ITRGB */
        grColorCombine(G_COMBINE_FUNC_SCALE_OTHER_ADD_LOCAL, G_COMBINE_FACTOR_LOCAL_ALPHA, G_COMBINE_LOCAL_ITERATED, G_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case 0x0B: /* TEXTURE_ADD_ITRGB */
        grColorCombine(G_COMBINE_FUNC_SCALE_OTHER_ADD_LOCAL, G_COMBINE_FACTOR_ONE, G_COMBINE_LOCAL_ITERATED, G_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case 0x0C: /* TEXTURE_SUB_ITRGB */
        grColorCombine(G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL, G_COMBINE_FACTOR_ONE, G_COMBINE_LOCAL_ITERATED, G_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case 0x0D: /* CCRGB_BLEND_ITRGB_ON_TEXALPHA */
        grColorCombine(G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL_ADD_LOCAL, G_COMBINE_FACTOR_TEXTURE_ALPHA, G_COMBINE_LOCAL_CONSTANT, G_COMBINE_OTHER_ITERATED, FXFALSE); break;
    case 0x0E: /* DIFF_SPEC_A */
        grColorCombine(G_COMBINE_FUNC_SCALE_OTHER_ADD_LOCAL, G_COMBINE_FACTOR_LOCAL_ALPHA, G_COMBINE_LOCAL_ITERATED, G_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case 0x0F: /* DIFF_SPEC_B */
        grColorCombine(G_COMBINE_FUNC_SCALE_OTHER_ADD_LOCAL_ALPHA, G_COMBINE_FACTOR_LOCAL, G_COMBINE_LOCAL_ITERATED, G_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case 0x10: /* ONE */
        grColorCombine(G_COMBINE_FUNC_ZERO, G_COMBINE_FACTOR_ZERO, G_COMBINE_LOCAL_CONSTANT, G_COMBINE_OTHER_CONSTANT, FXTRUE); break;
    default:
        break;
    }
    if (g_glide.st.delta0_mode != d0) {
        gv_flush_batch(&g_glide);
        g_glide.st.delta0_mode = d0;
        g_glide.state_dirty = 1u;
    }
}

float WINAPI guFogTableIndexToW(int i)                          { return gc_fog_index_to_w(i); }
void  WINAPI guFogGenerateExp(GrFog_t ft[], float d)            { gc_fog_generate_exp(ft, d); }
void  WINAPI guFogGenerateExp2(GrFog_t ft[], float d)           { gc_fog_generate_exp2(ft, d); }
void  WINAPI guFogGenerateLinear(GrFog_t ft[], float n, float f){ gc_fog_generate_linear(ft, n, f); }

FxU32 WINAPI guEndianSwapWords(FxU32 v) { return (v >> 16) | (v << 16); }
FxU16 WINAPI guEndianSwapBytes(FxU16 v) { return (FxU16)((v >> 8) | (v << 8)); }

int WINAPI guEncodeRLE16(void *dst, void *src, FxU32 width, FxU32 height) {
    /* Official 3dfx RLE16 encoding: 32-bit words ((run_length << 16) | rgb565) per row */
    const uint16_t *s = (const uint16_t *)src;
    uint32_t *d = (uint32_t *)dst;
    uint32_t y, count = 0u;
    if (!src || width == 0u || height == 0u) return 0;
    for (y = 0u; y < height; y++) {
        const uint16_t *row = s + y * width;
        uint32_t x = 0u;
        while (x < width) {
            uint16_t c = row[x];
            uint32_t run = 1u;
            while (x + run < width && row[x + run] == c && run < 0xFFFFu) run++;
            if (d) d[count] = (run << 16) | (uint32_t)c;
            count++;
            x += run;
        }
    }
    return (int)(count * 4u);
}

FxU16 * WINAPI guTexCreateColorMipMap(void) {
    static const uint16_t k_lod_colors[9] = {
        0xF800u, /* 256: red */
        0x07E0u, /* 128: green */
        0x001Fu, /* 64:  blue */
        0xFFE0u, /* 32:  yellow */
        0xF81Fu, /* 16:  magenta */
        0x07FFu, /* 8:   cyan */
        0xFFFFu, /* 4:   white */
        0x8410u, /* 2:   gray */
        0xFBE0u  /* 1:   orange */
    };
    uint32_t total_px = 0u, sz = 256u, lvl;
    FxU16 *buf, *p;
    for (lvl = 0u; lvl < 9u; lvl++) { total_px += sz * sz; sz >>= 1; }
    buf = (FxU16 *)HeapAlloc(GetProcessHeap(), 0, total_px * 2u);
    if (!buf) return NULL;
    p = buf;
    sz = 256u;
    for (lvl = 0u; lvl < 9u; lvl++) {
        uint32_t n = sz * sz, i;
        for (i = 0u; i < n; i++) *p++ = k_lod_colors[lvl];
        sz >>= 1;
    }
    return buf;
}

FxBool WINAPI gu3dfGetInfo(const char *filename, Gu3dfInfo *info) {
    gc_3df_header_t hdr;
    uint32_t mreq = 0u;
    if (!info || !gc_3df_get_info(filename, &hdr, &mreq)) return FXFALSE;
    info->header.width        = hdr.width;
    info->header.height       = hdr.height;
    info->header.small_lod    = log2_to_g2_lod(hdr.small_lod_log2);
    info->header.large_lod    = log2_to_g2_lod(hdr.large_lod_log2);
    info->header.aspect_ratio = log2_to_g2_aspect(hdr.aspect_log2);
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
    info->header.small_lod    = log2_to_g2_lod(hdr.small_lod_log2);
    info->header.large_lod    = log2_to_g2_lod(hdr.large_lod_log2);
    info->header.aspect_ratio = log2_to_g2_aspect(hdr.aspect_log2);
    info->header.format       = (FxI32)hdr.format;
    info->mem_required        = mreq;
    return FXTRUE;
}

/* ---- Glide 2.x High-Level guTex* MipMap Manager ---- */

static void sync_mm_pub(GrMipMapId_t id) {
    const g_mm_slot_t *sl = &g_glide.mm_slots[id];
    GrMipMapInfo *m = &g_mm_info_pub[id];
    g_memset(m, 0, sizeof(*m));
    m->valid            = sl->valid ? FXTRUE : FXFALSE;
    m->width            = (int)sl->width;
    m->height           = (int)sl->height;
    m->aspect_ratio     = log2_to_g2_aspect(sl->desc.aspect_log2);
    m->format           = (FxI32)sl->desc.format;
    m->mipmap_mode      = (FxI32)sl->mm_mode;
    m->magfilter_mode   = (FxI32)sl->mag_f;
    m->minfilter_mode   = (FxI32)sl->min_f;
    m->s_clamp_mode     = (FxI32)sl->s_clamp;
    m->t_clamp_mode     = (FxI32)sl->t_clamp;
    m->lod_min          = log2_to_g2_lod(sl->desc.small_lod_log2);
    m->lod_max          = log2_to_g2_lod(sl->desc.large_lod_log2);
    m->tmu              = (int)sl->tmu;
    m->odd_even_mask    = sl->even_odd;
    m->tmu_base_address = sl->addr;
    m->trilinear        = sl->trilinear ? FXTRUE : FXFALSE;
    m->ncc_table        = sl->ncc;
}

GrMipMapId_t WINAPI guTexAllocateMemory(FxI32 tmu, FxU8 odd_even_mask, int width, int height,
                                        FxI32 fmt, FxI32 mm_mode, FxI32 smallest_lod,
                                        FxI32 largest_lod, FxI32 aspect, FxI32 s_clamp,
                                        FxI32 t_clamp, FxI32 minfilter, FxI32 magfilter,
                                        float lod_bias, FxBool trilinear) {
    uint32_t i, mem;
    g_tex_desc_t desc;
    if (tmu < 0 || tmu >= (FxI32)GLIDE_NUM_TMUS) return (GrMipMapId_t)-1;
    desc.small_lod_log2 = g2_lod_to_log2(smallest_lod);
    desc.large_lod_log2 = g2_lod_to_log2(largest_lod);
    desc.aspect_log2    = g2_aspect_to_log2(aspect);
    desc.format         = (uint32_t)fmt;
    mem = gc_tex_calc_mem(desc.small_lod_log2, desc.large_lod_log2,
                          desc.aspect_log2, desc.format, odd_even_mask);
    if (g_glide.mm_next_addr[tmu] + mem > GLIDE_TMU_MEM_BYTES) return (GrMipMapId_t)-1;
    for (i = 0u; i < GLIDE_MAX_MIPMAPS; i++) {
        if (!g_glide.mm_slots[i].valid) {
            g_mm_slot_t *sl = &g_glide.mm_slots[i];
            g_memset(sl, 0, sizeof(*sl));
            sl->valid     = 1u;
            sl->tmu       = (uint8_t)tmu;
            sl->addr      = g_glide.mm_next_addr[tmu];
            sl->even_odd  = odd_even_mask ? odd_even_mask : G_MIPMAPMASK_BOTH;
            sl->desc      = desc;
            sl->width     = (uint32_t)width;
            sl->height    = (uint32_t)height;
            sl->mm_mode   = (uint32_t)mm_mode;
            sl->s_clamp   = (uint32_t)s_clamp;
            sl->t_clamp   = (uint32_t)t_clamp;
            sl->min_f     = (uint32_t)minfilter;
            sl->mag_f     = (uint32_t)magfilter;
            sl->lod_bias  = lod_bias;
            sl->trilinear = (uint8_t)(trilinear ? 1u : 0u);
            g_glide.mm_next_addr[tmu] += mem;
            sync_mm_pub(i);
            return i;
        }
    }
    return (GrMipMapId_t)-1;
}

FxBool WINAPI guTexChangeAttributes(GrMipMapId_t mmid, int width, int height, FxI32 fmt,
                                    FxI32 mm_mode, FxI32 smallest_lod, FxI32 largest_lod,
                                    FxI32 aspect, FxI32 s_clamp, FxI32 t_clamp,
                                    FxI32 minFilter, FxI32 magFilter) {
    g_mm_slot_t *sl;
    if (mmid >= GLIDE_MAX_MIPMAPS || !g_glide.mm_slots[mmid].valid) return FXFALSE;
    sl = &g_glide.mm_slots[mmid];
    if (width  != -1) sl->width  = (uint32_t)width;
    if (height != -1) sl->height = (uint32_t)height;
    if (fmt    != -1) sl->desc.format         = (uint32_t)fmt;
    if (mm_mode != -1) sl->mm_mode            = (uint32_t)mm_mode;
    if (smallest_lod != -1) sl->desc.small_lod_log2 = g2_lod_to_log2(smallest_lod);
    if (largest_lod  != -1) sl->desc.large_lod_log2 = g2_lod_to_log2(largest_lod);
    if (aspect != -1) sl->desc.aspect_log2    = g2_aspect_to_log2(aspect);
    if (s_clamp != -1) sl->s_clamp            = (uint32_t)s_clamp;
    if (t_clamp != -1) sl->t_clamp            = (uint32_t)t_clamp;
    if (minFilter != -1) sl->min_f            = (uint32_t)minFilter;
    if (magFilter != -1) sl->mag_f            = (uint32_t)magFilter;
    sync_mm_pub(mmid);
    return FXTRUE;
}

void WINAPI guTexCombineFunction(FxI32 tmu, FxI32 fnc) { grTexCombineFunction(tmu, fnc); }

GrMipMapId_t WINAPI guTexGetCurrentMipMap(FxI32 tmu) {
    if (tmu < 0 || tmu >= (FxI32)GLIDE_NUM_TMUS) return (GrMipMapId_t)-1;
    return g_glide.mm_current[tmu];
}

GrMipMapInfo * WINAPI guTexGetMipMapInfo(GrMipMapId_t mmid) {
    if (mmid >= GLIDE_MAX_MIPMAPS || !g_glide.mm_slots[mmid].valid) return NULL;
    return &g_mm_info_pub[mmid];
}

FxU32 WINAPI guTexMemQueryAvail(FxI32 tmu) {
    if (tmu < 0 || tmu >= (FxI32)GLIDE_NUM_TMUS) return 0u;
    return (GLIDE_TMU_MEM_BYTES > g_glide.mm_next_addr[tmu])
               ? (GLIDE_TMU_MEM_BYTES - g_glide.mm_next_addr[tmu]) : 0u;
}

void WINAPI guTexMemReset(void) {
    g_memset(g_glide.mm_slots, 0, sizeof(g_glide.mm_slots));
    g_glide.mm_next_addr[0] = 0u;
    g_glide.mm_next_addr[1] = 0u;
    g_glide.mm_current[0] = (GrMipMapId_t)-1;
    g_glide.mm_current[1] = (GrMipMapId_t)-1;
}

void WINAPI guTexDownloadMipMap(GrMipMapId_t mmid, const void *src, const g_ncc_table_t *table) {
    g_mm_slot_t *sl;
    if (mmid >= GLIDE_MAX_MIPMAPS || !g_glide.mm_slots[mmid].valid) return;
    sl = &g_glide.mm_slots[mmid];
    if (table) {
        uint32_t t;
        sl->ncc = *table;
        sl->has_ncc = 1u;
        for (t = 0u; t < GLIDE_NUM_TMUS; t++) {
            gc_tex_download_table(t, G_TEXTABLE_NCC0, table, 0, 0);
        }
    }
    gc_tex_download_mipmap(sl->tmu, sl->addr, sl->even_odd, &sl->desc, src);
}

void WINAPI guTexDownloadMipMapLevel(GrMipMapId_t mmid, FxI32 lod, const void **src) {
    g_mm_slot_t *sl;
    int32_t tl;
    uint32_t lw = 1u, lh = 1u;
    if (mmid >= GLIDE_MAX_MIPMAPS || !g_glide.mm_slots[mmid].valid || !src || !*src) return;
    sl = &g_glide.mm_slots[mmid];
    tl = g2_lod_to_log2(lod);
    gc_tex_level_dims(tl, sl->desc.aspect_log2, &lw, &lh);
    gc_tex_download_level_partial(sl->tmu, sl->addr, tl, sl->desc.large_lod_log2,
                                  sl->desc.aspect_log2, sl->desc.format, sl->even_odd,
                                  *src, 0, (int)lh - 1);
    *src = (const uint8_t *)(*src) + lw * lh * gc_tex_format_bpp(sl->desc.format);
}

void WINAPI guTexSource(GrMipMapId_t id) {
    g_mm_slot_t *sl;
    if (id >= GLIDE_MAX_MIPMAPS || !g_glide.mm_slots[id].valid) return;
    sl = &g_glide.mm_slots[id];
    g_glide.mm_current[sl->tmu] = id;
    grTexClampMode(sl->tmu, (FxI32)sl->s_clamp, (FxI32)sl->t_clamp);
    grTexFilterMode(sl->tmu, (FxI32)sl->min_f, (FxI32)sl->mag_f);
    grTexMipMapMode(sl->tmu, (FxI32)sl->mm_mode, sl->trilinear ? FXTRUE : FXFALSE);
    grTexLodBiasValue(sl->tmu, sl->lod_bias);
    if (sl->has_ncc) {
        uint32_t t;
        for (t = 0u; t < GLIDE_NUM_TMUS; t++) {
            gc_tex_download_table(t, G_TEXTABLE_NCC0, &sl->ncc, 0, 0);
        }
    }
    gc_tex_source(sl->tmu, sl->addr, sl->even_odd, &sl->desc);
}
