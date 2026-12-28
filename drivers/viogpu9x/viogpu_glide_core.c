/*
 * viogpu_glide_core.c - Clean-Room MIT Shared Glide 2.x / 3.x Rendering Core
 *
 * Implements hardware-independent Glide 2.x & 3.x state management, vertex
 * normalization (window coords & clip coords, Z-buffer & W-buffer, dual-TMU
 * aspect scaling), TMU virtual VRAM & table uploads, LFB lock/unlock/read/write
 * (565, 555, 1555, 888, 8888, *_DEPTH, ZA16, RLE16), fog table generation,
 * gamma tables, and clean-room .3df texture file loading.
 *
 * SPDX-License-Identifier: MIT
 */
#include "viogpu_glide_core.h"

glide_ctx_t g_glide;

/* ---- Resolution & Color Format Helpers ---- */

void gc_res_to_dims(uint32_t res, uint32_t *w, uint32_t *h) {
    switch (res) {
    case 0x00u: *w = 320u;  *h = 200u;  break;
    case 0x01u: *w = 320u;  *h = 240u;  break;
    case 0x02u: *w = 400u;  *h = 256u;  break;
    case 0x03u: *w = 512u;  *h = 384u;  break;
    case 0x04u: *w = 640u;  *h = 200u;  break;
    case 0x05u: *w = 640u;  *h = 350u;  break;
    case 0x06u: *w = 640u;  *h = 400u;  break;
    case 0x07u: *w = 640u;  *h = 480u;  break;
    case 0x08u: *w = 800u;  *h = 600u;  break;
    case 0x09u: *w = 960u;  *h = 720u;  break;
    case 0x0Au: *w = 856u;  *h = 480u;  break;
    case 0x0Bu: *w = 512u;  *h = 256u;  break;
    case 0x0Cu: *w = 1024u; *h = 768u;  break;
    case 0x0Du: *w = 1280u; *h = 1024u; break;
    case 0x0Eu: *w = 1600u; *h = 1200u; break;
    case 0x0Fu: *w = 400u;  *h = 300u;  break;
    case 0x10u: *w = 1152u; *h = 864u;  break;
    case 0x11u: *w = 1280u; *h = 960u;  break;
    case 0x12u: *w = 1600u; *h = 1024u; break;
    case 0x13u: *w = 1792u; *h = 1344u; break;
    case 0x14u: *w = 1856u; *h = 1392u; break;
    case 0x15u: *w = 1920u; *h = 1440u; break;
    case 0x16u: *w = 2048u; *h = 1536u; break;
    case 0x17u: *w = 2048u; *h = 2048u; break;
    default:    *w = 640u;  *h = 480u;  break;
    }
}

/* Convert GrColor_t in active GrColorFormat_t into canonical 0xAARRGGBB */
uint32_t gc_color_to_argb(uint32_t raw, uint32_t fmt) {
    uint32_t r, g, b, a;
    switch (fmt) {
    case G_COLORFMT_ARGB:
        return raw;
    case G_COLORFMT_ABGR:
        a = (raw >> 24) & 0xFFu;
        b = (raw >> 16) & 0xFFu;
        g = (raw >>  8) & 0xFFu;
        r =  raw        & 0xFFu;
        return (a << 24) | (r << 16) | (g << 8) | b;
    case G_COLORFMT_RGBA:
        r = (raw >> 24) & 0xFFu;
        g = (raw >> 16) & 0xFFu;
        b = (raw >>  8) & 0xFFu;
        a =  raw        & 0xFFu;
        return (a << 24) | (r << 16) | (g << 8) | b;
    case G_COLORFMT_BGRA:
        b = (raw >> 24) & 0xFFu;
        g = (raw >> 16) & 0xFFu;
        r = (raw >>  8) & 0xFFu;
        a =  raw        & 0xFFu;
        return (a << 24) | (r << 16) | (g << 8) | b;
    default:
        return raw;
    }
}

uint32_t gc_tex_format_bpp(uint32_t fmt) {
    if (fmt == G_TEXFMT_ARGB_8888) return 4u;
    if (fmt >= G_TEXFMT_ARGB_8332) return 2u;
    return 1u;
}

uint32_t gc_tex_level_dims(int32_t lod_log2, int32_t aspect_log2, uint32_t *w, uint32_t *h) {
    uint32_t side;
    if (lod_log2 < 0)  lod_log2 = 0;
    if (lod_log2 > 11) lod_log2 = 11;
    side = 1u << (uint32_t)lod_log2;
    if (aspect_log2 > 0) {
        uint32_t sh = (uint32_t)aspect_log2;
        if (sh > 3u) sh = 3u;
        *w = side;
        *h = (side >> sh) ? (side >> sh) : 1u;
    } else if (aspect_log2 < 0) {
        uint32_t sh = (uint32_t)(-aspect_log2);
        if (sh > 3u) sh = 3u;
        *w = (side >> sh) ? (side >> sh) : 1u;
        *h = side;
    } else {
        *w = side;
        *h = side;
    }
    return (*w) * (*h);
}

uint32_t gc_tex_calc_mem_raw(int32_t small_lod_log2, int32_t large_lod_log2,
                             int32_t aspect_log2, uint32_t fmt, uint32_t even_odd) {
    uint32_t bpp = gc_tex_format_bpp(fmt);
    uint32_t total = 0u;
    int32_t l;
    if (large_lod_log2 < small_lod_log2) {
        int32_t t = large_lod_log2;
        large_lod_log2 = small_lod_log2;
        small_lod_log2 = t;
    }
    if (small_lod_log2 < 0)  small_lod_log2 = 0;
    if (large_lod_log2 > 11) large_lod_log2 = 11;
    if (even_odd == 0u) even_odd = G_MIPMAPMASK_BOTH;

    for (l = large_lod_log2; l >= small_lod_log2; l--) {
        uint32_t lw = 1u, lh = 1u;
        int is_odd = (l & 1);
        if ((even_odd == G_MIPMAPMASK_EVEN && is_odd) ||
            (even_odd == G_MIPMAPMASK_ODD  && !is_odd)) {
            continue;
        }
        gc_tex_level_dims(l, aspect_log2, &lw, &lh);
        total += lw * lh * bpp;
    }
    return total;
}

uint32_t gc_tex_calc_mem(int32_t small_lod_log2, int32_t large_lod_log2,
                         int32_t aspect_log2, uint32_t fmt, uint32_t even_odd) {
    uint32_t total = gc_tex_calc_mem_raw(small_lod_log2, large_lod_log2, aspect_log2, fmt, even_odd);
    /* Align to 8 bytes (GR_TEXTURE_ALIGN = 8) */
    return (total + 7u) & ~7u;
}

void gc_tex_aspect_scales(int32_t aspect_log2, float *s_max, float *t_max) {
    if (aspect_log2 > 0) {
        int sh = (aspect_log2 > 3) ? 3 : aspect_log2;
        *s_max = 256.0f;
        *t_max = 256.0f / (float)(1 << sh);
    } else if (aspect_log2 < 0) {
        int sh = (-aspect_log2 > 3) ? 3 : -aspect_log2;
        *s_max = 256.0f / (float)(1 << sh);
        *t_max = 256.0f;
    } else {
        *s_max = 256.0f;
        *t_max = 256.0f;
    }
}

/* ---- Default Render State ---- */

void gc_reset_default_state(glide_ctx_t *c) {
    g_render_state_t *s = &c->st;
    uint32_t t, i;
    g_memset(s, 0, sizeof(*s));

    s->color_format   = G_COLORFMT_ARGB;
    s->origin         = G_ORIGIN_UPPER_LEFT;
    s->render_buf     = G_BUFFER_BACKBUFFER;
    s->cull_mode      = G_CULL_DISABLE;
    s->clip_minx      = 0u;
    s->clip_miny      = 0u;
    s->clip_maxx      = c->width ? c->width : 640u;
    s->clip_maxy      = c->height ? c->height : 480u;
    s->coord_space    = 0u;
    s->vp_x           = 0;
    s->vp_y           = 0;
    s->vp_w           = (int32_t)s->clip_maxx;
    s->vp_h           = (int32_t)s->clip_maxy;
    s->depth_near     = 0.0f;
    s->depth_far      = 1.0f;

    /* Default combine: iterated RGB, constant alpha (0xFF) */
    s->cc_func        = G_COMBINE_FUNC_LOCAL;
    s->cc_factor      = G_COMBINE_FACTOR_ZERO;
    s->cc_local       = G_COMBINE_LOCAL_ITERATED;
    s->cc_other       = G_COMBINE_OTHER_CONSTANT;
    s->cc_invert      = 0u;

    s->ac_func        = G_COMBINE_FUNC_LOCAL;
    s->ac_factor      = G_COMBINE_FACTOR_ZERO;
    s->ac_local       = G_COMBINE_LOCAL_CONSTANT;
    s->ac_other       = G_COMBINE_OTHER_CONSTANT;
    s->ac_invert      = 0u;

    s->constant_color     = 0xFFFFFFFFu;
    s->constant_color_raw = 0xFFFFFFFFu;

    s->blend_rgb_sf   = G_BLEND_ONE;
    s->blend_rgb_df   = G_BLEND_ZERO;
    s->blend_a_sf     = G_BLEND_ONE;
    s->blend_a_df     = G_BLEND_ZERO;
    s->blend_rgb_op   = 0u;
    s->blend_a_op     = 0u;

    s->alpha_test_func = PIPE_FUNC_ALWAYS;
    s->alpha_test_ref  = 0u;

    s->color_mask_rgb = 1u;
    s->color_mask_a   = 0u;
    s->depth_mask     = 0u;
    s->depth_mode     = G_DEPTH_DISABLE;
    s->depth_func     = PIPE_FUNC_LESS;
    s->depth_bias     = 0;

    s->dither_mode    = 2u; /* GR_DITHER_4x4 */
    s->lfb_const_alpha = 0xFFu;
    s->lfb_const_depth = 0u;
    s->lfb_color_fmt  = G_COLORFMT_ARGB;

    s->stencil_func   = PIPE_FUNC_ALWAYS;
    s->stencil_mask   = 0xFFu;
    s->stencil_wmask  = 0xFFu;

    for (t = 0u; t < GLIDE_NUM_TMUS; t++) {
        s->tmu[t].rgb_func     = G_COMBINE_FUNC_LOCAL;
        s->tmu[t].rgb_factor   = G_COMBINE_FACTOR_ZERO;
        s->tmu[t].alpha_func   = G_COMBINE_FUNC_LOCAL;
        s->tmu[t].alpha_factor = G_COMBINE_FACTOR_ZERO;
        s->tmu[t].s_clamp      = G_CLAMP_WRAP;
        s->tmu[t].t_clamp      = G_CLAMP_WRAP;
        s->tmu[t].min_filter   = G_FILTER_POINT;
        s->tmu[t].mag_filter   = G_FILTER_POINT;
        s->tmu[t].mipmap_mode  = G_MIPMAP_DISABLE;
        s->tmu[t].detail_max   = 1.0f;
        gc_update_tmu_scales(c, t);
        c->tmu_last_hit[t]     = -1;
    }

    c->inv_w2 = c->width  ? (2.0f / (float)c->width)  : (2.0f / 640.0f);
    c->inv_h2 = c->height ? (2.0f / (float)c->height) : (2.0f / 480.0f);

    for (i = 0u; i < GLIDE_GAMMA_ENTRIES; i++) {
        c->gamma_r[i] = i;
        c->gamma_g[i] = i;
        c->gamma_b[i] = i;
    }
    c->gamma_active = 0u;
    c->gamma_dirty  = 0u;
    c->fb_dirty = 1u;
    c->vp_dirty = 1u;
    c->scissor_dirty = 1u;
    c->fs_const_dirty = 1u;
    c->fog_table_dirty = 1u;
    c->state_dirty = 1u;
}

/* ---- Core Init / Open / Close / Shutdown ---- */

static void hash_u32_64(const void *data, uint32_t bytes, uint32_t *out0, uint32_t *out1) {
    const uint32_t *p32 = (const uint32_t *)data;
    uint32_t n32 = bytes >> 2;
    uint32_t h0 = 2166136261u;
    uint32_t h1 = 0x9E3779B9u;
    uint32_t i;
    for (i = 0u; i < n32; i++) {
        uint32_t v = p32[i];
        h0 = (h0 ^ v) * 16777619u;
        h1 ^= v + 0x9E3779B9u + (h1 << 6) + (h1 >> 2);
    }
    for (i = n32 << 2; i < bytes; i++) {
        uint32_t v = ((const uint8_t *)data)[i];
        h0 = (h0 ^ v) * 16777619u;
        h1 ^= v + 0x9E3779B9u + (h1 << 6) + (h1 >> 2);
    }
    *out0 = h0;
    *out1 = h1;
}

int gc_init(int is_glide3) {
    glide_ctx_t *c = &g_glide;
    uint32_t t, i;
    if (c->inited) return 1;
    g_memset(c, 0, sizeof(*c));
    c->is_glide3 = (uint8_t)(is_glide3 ? 1u : 0u);
    for (i = 0u; i < GLIDE_TEX_HASH_BUCKETS; i++) c->tex_hash_head[i] = -1;
    c->fs_last_hit = c->blend_last_hit = c->dsa_last_hit = c->rs_last_hit = -1;
    for (t = 0u; t < GLIDE_NUM_TMUS; t++) {
        c->tmu_last_hit[t] = -1;
        c->samp_last_hit[t] = -1;
        hash_u32_64(c->tmu_pal[t], 256u * 4u, &c->tmu_pal_hash0[t], &c->tmu_pal_hash1[t]);
        hash_u32_64(&c->tmu_ncc[t][0], (uint32_t)sizeof(g_ncc_table_t),
                    &c->tmu_ncc_hash0[t][0], &c->tmu_ncc_hash1[t][0]);
        hash_u32_64(&c->tmu_ncc[t][1], (uint32_t)sizeof(g_ncc_table_t),
                    &c->tmu_ncc_hash0[t][1], &c->tmu_ncc_hash1[t][1]);
    }
    if (!gv_init_device(c, is_glide3 ? "viogpu-glide3x" : "viogpu-glide2x")) {
        return 0;
    }
    gc_reset_default_state(c);
    c->mm_current[0] = (GrMipMapId_t)-1;
    c->mm_current[1] = (GrMipMapId_t)-1;
    c->inited = 1u;
    return 1;
}

void gc_shutdown(void) {
    glide_ctx_t *c = &g_glide;
    if (!c->inited) return;
    gv_shutdown_device(c);
    c->inited = 0u;
}

static uint32_t gc_refresh_to_hz(uint32_t refresh) {
    switch (refresh) {
    case 0x00u: return 60u;
    case 0x01u: return 70u;
    case 0x02u: return 72u;
    case 0x03u: return 75u;
    case 0x04u: return 80u;
    case 0x05u: return 90u;
    case 0x06u: return 100u;
    case 0x07u: return 85u;
    case 0x08u: return 120u;
    default:    return 60u;
    }
}

int gc_win_open(uint32_t hwnd_u, uint32_t res, uint32_t refresh,
                uint32_t color_fmt, uint32_t origin, int ncol, int naux) {
    glide_ctx_t *c = &g_glide;
    uint32_t w = 640u, h = 480u;
    int windowed = 0;
    HWND hwnd = (HWND)(uintptr_t)hwnd_u;

    if (!c->inited) {
        if (!gc_init((int)c->is_glide3)) return 0;
    }

    if (res == 0xFFu) { /* GR_RESOLUTION_NONE -> windowed */
        RECT rc;
        windowed = 1;
        if (hwnd && GetClientRect(hwnd, &rc) && (rc.right - rc.left) > 0 && (rc.bottom - rc.top) > 0) {
            w = (uint32_t)(rc.right - rc.left);
            h = (uint32_t)(rc.bottom - rc.top);
        }
    } else {
        gc_res_to_dims(res, &w, &h);
    }

    c->refresh_hz   = gc_refresh_to_hz(refresh);
    c->num_col_bufs = (ncol >= 2 && ncol <= 3) ? (uint32_t)ncol : 2u;
    c->num_aux_bufs = (naux >= 0 && naux <= 1) ? (uint32_t)naux : 1u;

    if (!gv_open_surfaces(c, w, h, hwnd, windowed)) {
        return 0;
    }

    gc_reset_default_state(c);
    c->st.color_format = color_fmt;
    c->st.origin       = (origin == G_ORIGIN_LOWER_LEFT) ? G_ORIGIN_LOWER_LEFT : G_ORIGIN_UPPER_LEFT;
    c->st.lfb_color_fmt = color_fmt;
    c->st.clip_minx    = 0u;
    c->st.clip_miny    = 0u;
    c->st.clip_maxx    = w;
    c->st.clip_maxy    = h;
    c->st.vp_x         = 0;
    c->st.vp_y         = 0;
    c->st.vp_w         = (int32_t)w;
    c->st.vp_h         = (int32_t)h;
    c->fb_dirty = 1u; c->vp_dirty = 1u; c->scissor_dirty = 1u;
    c->fs_const_dirty = 1u; c->state_dirty = 1u;
    return 1;
}

int gc_win_close(void) {
    glide_ctx_t *c = &g_glide;
    if (!c->win_open) return 1;
    gv_close_surfaces(c);
    return 1;
}

/* ---- Vertex Conversion & Geometry Submission ---- */

static inline float clamp01(float v) {
    if (!g_isfinite(v) || v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

static inline float unsnap_xy(float v) {
    /* Classic 3dfx Glide 2.x/3.x IEEE-754 12.4 fixed-point vertex snap bias:
     * apps (Unreal Engine 1, 3dfx gsplash, MiniGL, etc.) add SNAP_BIAS =
     * (float)(3 << 18) = 786432.0f so the low 16 mantissa bits hold signed
     * 12.4 fixed-point screen coordinates directly for Voodoo hardware. */
    if (v >= (786432.0f - 16384.0f) && v <= (786432.0f + 16384.0f)) {
        v -= 786432.0f;
    }
    return v;
}

static void convert_vertex(const glide_ctx_t *c, const g_vtx_in_t *in, g_gpu_vtx_t *out) {
    const g_render_state_t *s = &c->st;
    float oow, q0, q1, fog_q, ooz_n;

    if (in->clip_coords) {
        /* Glide 3.x GR_CLIP_COORDS: x,y,z,w in clip space; rgba in [0..1]; st in [0..1] */
        float w = (in->has_oow && g_isfinite(in->oow) && in->oow > 1e-6f) ? in->oow : 1.0f;
        float y_clip = (s->origin == G_ORIGIN_LOWER_LEFT) ? in->y : -in->y;
        out->x = in->x;
        out->y = y_clip;
        out->z = in->z;
        out->w = w;

        out->r = clamp01(in->r);
        out->g = clamp01(in->g);
        out->b = clamp01(in->b);
        out->a = clamp01(in->a);

        oow = 1.0f / w;
        q0 = (in->has_q[0] && g_isfinite(in->q[0]) && in->q[0] > 1e-6f) ? (in->q[0] * oow) : oow;
        q1 = (in->has_q[1] && g_isfinite(in->q[1]) && in->q[1] > 1e-6f) ? (in->q[1] * oow) : oow;
        out->s0 = in->sow[0] * oow;
        out->t0 = in->tow[0] * oow;
        out->q0 = q0;
        out->fog = (in->has_fog && g_isfinite(in->fog_ext)) ? in->fog_ext : oow;
        out->s1 = in->sow[1] * oow;
        out->t1 = in->tow[1] * oow;
        out->q1 = q1;
        out->ooz = clamp01((in->z * oow) * 0.5f + 0.5f);
        out->oow = oow;
        out->p1 = out->p2 = out->p3 = 0.0f;
    } else {
        /* Standard Glide Window Coordinates (division-free hot path!) */
        const float inv65535 = 1.0f / 65535.0f;
        const float inv255   = 1.0f / 255.0f;
        float vx = unsnap_xy(in->x);
        float vy = unsnap_xy(in->y);
        float ndc_x = vx * c->inv_w2 - 1.0f;
        float ndc_y = (s->origin == G_ORIGIN_LOWER_LEFT)
                          ? (vy * c->inv_h2 - 1.0f)
                          : (1.0f - vy * c->inv_h2);
        float depth_n = 0.0f;

        ooz_n = g_isfinite(in->ooz) ? clamp01(in->ooz * inv65535) : 0.0f;

        if (s->depth_mode == G_DEPTH_ZBUFFER) {
            depth_n = clamp01(ooz_n + (float)s->depth_bias * inv65535);
        } else if (s->depth_mode == G_DEPTH_ZBUFFER_BIAS) {
            depth_n = clamp01((float)s->depth_bias * inv65535);
        } else {
            depth_n = 0.5f; /* W-buffer writes OUT[1].z in FS */
        }

        out->x = ndc_x;
        out->y = ndc_y;
        out->z = depth_n * 2.0f - 1.0f;
        out->w = 1.0f;

        out->r = clamp01(in->r * inv255);
        out->g = clamp01(in->g * inv255);
        out->b = clamp01(in->b * inv255);
        out->a = clamp01(in->a * inv255);

        /* Safely read oow ONLY when active & valid (prevents uninitialized stack garbage in 2D tests) */
        oow = 1.0f;
        if (in->has_oow && g_isfinite(in->oow) && in->oow > 1e-7f && in->oow < 1e6f) {
            oow = in->oow;
        }
        q0 = (in->has_q[0] && g_isfinite(in->q[0]) && in->q[0] > 1e-7f && in->q[0] < 1e6f) ? in->q[0] : oow;
        q1 = (in->has_q[1] && g_isfinite(in->q[1]) && in->q[1] > 1e-7f && in->q[1] < 1e6f) ? in->q[1] : oow;
        fog_q = (in->has_fog && g_isfinite(in->fog_ext) && in->fog_ext > 1e-7f && in->fog_ext < 1e6f)
                    ? in->fog_ext : oow;

        out->s0  = g_isfinite(in->sow[0]) ? (in->sow[0] * c->tmu_inv_s[0]) : 0.0f;
        out->t0  = g_isfinite(in->tow[0]) ? (in->tow[0] * c->tmu_inv_t[0]) : 0.0f;
        out->q0  = q0;
        out->fog = fog_q;
        out->s1  = g_isfinite(in->sow[1]) ? (in->sow[1] * c->tmu_inv_s[1]) : 0.0f;
        out->t1  = g_isfinite(in->tow[1]) ? (in->tow[1] * c->tmu_inv_t[1]) : 0.0f;
        out->q1  = q1;
        out->ooz = ooz_n;
        out->oow = oow;
        out->p1 = out->p2 = out->p3 = 0.0f;
    }
}

void gc_draw_point(const g_vtx_in_t *v) {
    glide_ctx_t *c = &g_glide;
    g_gpu_vtx_t gv;
    if (!c->win_open || !v) return;
    convert_vertex(c, v, &gv);
    gv_emit_batch_verts(c, PIPE_PRIM_POINTS, &gv, 1u);
    c->stat_points++;
}

void gc_draw_line(const g_vtx_in_t *v0, const g_vtx_in_t *v1) {
    glide_ctx_t *c = &g_glide;
    g_gpu_vtx_t gv[2];
    if (!c->win_open || !v0 || !v1) return;
    convert_vertex(c, v0, &gv[0]);
    convert_vertex(c, v1, &gv[1]);
    gv_emit_batch_verts(c, PIPE_PRIM_LINES, gv, 2u);
    c->stat_lines++;
}

void gc_draw_triangle(const g_vtx_in_t *a, const g_vtx_in_t *b, const g_vtx_in_t *cv) {
    glide_ctx_t *c = &g_glide;
    g_gpu_vtx_t *gv;
    if (!c->win_open || !a || !b || !cv) return;
    c->stat_tris_in++;

    /* Software backface culling in window coords guarantees 100% Glide sign fidelity
     * regardless of GPU viewport Y-inversion quirks (tested by test10.c!) */
    if (!a->clip_coords && c->st.cull_mode != G_CULL_DISABLE) {
        float ax = unsnap_xy(a->x), ay = unsnap_xy(a->y);
        float bx = unsnap_xy(b->x), by = unsnap_xy(b->y);
        float cx = unsnap_xy(cv->x), cy = unsnap_xy(cv->y);
        float area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
        if (c->st.cull_mode == G_CULL_POSITIVE && area >= 0.0f) return;
        if (c->st.cull_mode == G_CULL_NEGATIVE && area <= 0.0f) return;
    }

    if (c->batch_count > 0u &&
        (c->batch_prim != PIPE_PRIM_TRIANGLES ||
         c->batch_count + 3u > GLIDE_BATCH_MAX_VERTS)) {
        gv_flush_batch(c);
    }
    if (c->batch_count == 0u) c->batch_prim = PIPE_PRIM_TRIANGLES;

    gv = &c->batch_verts[c->batch_count];
    convert_vertex(c, a,  &gv[0]);
    convert_vertex(c, b,  &gv[1]);
    convert_vertex(c, cv, &gv[2]);

    if (c->st.delta0_mode) {
        gv[1].r = gv[0].r; gv[1].g = gv[0].g; gv[1].b = gv[0].b;
        gv[2].r = gv[0].r; gv[2].g = gv[0].g; gv[2].b = gv[0].b;
    }

    c->batch_count += 3u;
    if (c->batch_count + 3u > GLIDE_BATCH_MAX_VERTS) {
        gv_flush_batch(c);
    }
    c->stat_tris_out++;
}

void gc_draw_polygon(int nverts, const g_vtx_in_t *verts) {
    int i;
    if (nverts < 3 || !verts) return;
    for (i = 1; i < nverts - 1; i++) {
        gc_draw_triangle(&verts[0], &verts[i], &verts[i + 1]);
    }
}

/* ---- TMU Texture Download & Table Management ---- */

void gc_tex_download_mipmap(uint32_t tmu, uint32_t addr, uint32_t even_odd,
                            const g_tex_desc_t *desc, const void *data) {
    glide_ctx_t *c = &g_glide;
    uint32_t raw_sz, aligned_sz;
    if (tmu >= GLIDE_NUM_TMUS || !desc || !data || !c->tmu_mem[tmu]) return;
    raw_sz = gc_tex_calc_mem_raw(desc->small_lod_log2, desc->large_lod_log2,
                                 desc->aspect_log2, desc->format, even_odd);
    aligned_sz = (raw_sz + 7u) & ~7u;
    if (addr >= GLIDE_TMU_MEM_BYTES) return;
    if (addr + raw_sz > GLIDE_TMU_MEM_BYTES) raw_sz = GLIDE_TMU_MEM_BYTES - addr;
    if (addr + aligned_sz > GLIDE_TMU_MEM_BYTES) aligned_sz = GLIDE_TMU_MEM_BYTES - addr;
    gv_flush_batch(c);
    g_memcpy(c->tmu_mem[tmu] + addr, data, raw_sz);
    if (aligned_sz > raw_sz) g_memset(c->tmu_mem[tmu] + addr + raw_sz, 0, aligned_sz - raw_sz);
    gv_invalidate_tmu_range(c, tmu, addr, aligned_sz);
}

int gc_tex_download_level_partial(uint32_t tmu, uint32_t addr,
                                  int32_t this_lod_log2, int32_t large_lod_log2,
                                  int32_t aspect_log2, uint32_t fmt,
                                  uint32_t even_odd, const void *data,
                                  int start_row, int end_row) {
    glide_ctx_t *c = &g_glide;
    uint32_t bpp = gc_tex_format_bpp(fmt);
    uint32_t off = 0u, lw = 1u, lh = 1u, row_bytes, copy_bytes;
    int32_t l;

    if (tmu >= GLIDE_NUM_TMUS || !data || !c->tmu_mem[tmu]) return 0;
    if (even_odd == 0u) even_odd = G_MIPMAPMASK_BOTH;

    /* Skip levels excluded by even/odd mask (per 3dfx spec) */
    if ((even_odd == G_MIPMAPMASK_EVEN && (this_lod_log2 & 1)) ||
        (even_odd == G_MIPMAPMASK_ODD  && !(this_lod_log2 & 1))) {
        return 1;
    }

    /* Compute byte offset of this_lod_log2 starting from large_lod_log2 */
    for (l = large_lod_log2; l > this_lod_log2; l--) {
        int is_odd = (l & 1);
        if ((even_odd == G_MIPMAPMASK_EVEN && is_odd) ||
            (even_odd == G_MIPMAPMASK_ODD  && !is_odd)) {
            continue;
        }
        gc_tex_level_dims(l, aspect_log2, &lw, &lh);
        off += lw * lh * bpp;
    }

    gc_tex_level_dims(this_lod_log2, aspect_log2, &lw, &lh);
    if (start_row < 0) start_row = 0;
    if (end_row >= (int)lh) end_row = (int)lh - 1;
    if (start_row > end_row) return 1;

    row_bytes  = lw * bpp;
    copy_bytes = (uint32_t)(end_row - start_row + 1) * row_bytes;
    off += (uint32_t)start_row * row_bytes;

    if (addr + off >= GLIDE_TMU_MEM_BYTES) return 0;
    if (addr + off + copy_bytes > GLIDE_TMU_MEM_BYTES) {
        copy_bytes = GLIDE_TMU_MEM_BYTES - (addr + off);
    }

    gv_flush_batch(c);
    g_memcpy(c->tmu_mem[tmu] + addr + off, data, copy_bytes);
    gv_invalidate_tmu_range(c, tmu, addr + off, copy_bytes);
    return 1;
}

void gc_tex_download_table(uint32_t tmu, uint32_t type, const void *data,
                           int start_idx, int end_idx) {
    glide_ctx_t *c = &g_glide;
    if (tmu >= GLIDE_NUM_TMUS || !data) return;

    if (type == G_TEXTABLE_PALETTE || type == G_TEXTABLE_PALETTE_6666) {
        const uint32_t *src = (const uint32_t *)data;
        uint32_t *dst = c->tmu_pal[tmu];
        int i, changed = 0;
        if (start_idx < 0) start_idx = 0;
        if (end_idx > 255) end_idx = 255;
        if (start_idx > end_idx) return;
        for (i = start_idx; i <= end_idx; i++) {
            uint32_t e = src[i];
            uint32_t v = (type == G_TEXTABLE_PALETTE) ? ((e & 0x00FFFFFFu) | 0xFF000000u) : e;
            if (dst[i] != v) {
                changed = 1;
                break;
            }
        }
        if (!changed) return;
        gv_flush_batch(c);
        for (; i <= end_idx; i++) {
            uint32_t e = src[i];
            if (type == G_TEXTABLE_PALETTE) {
                /* Standard 3dfx palette is 0x00RRGGBB (opaque alpha) */
                dst[i] = (e & 0x00FFFFFFu) | 0xFF000000u;
            } else {
                dst[i] = e;
            }
        }
        hash_u32_64(dst, 256u * 4u, &c->tmu_pal_hash0[tmu], &c->tmu_pal_hash1[tmu]);
        c->tmu_last_hit[tmu] = -1;
        c->state_dirty = 1u;
    } else if (type == G_TEXTABLE_NCC0 || type == G_TEXTABLE_NCC1) {
        uint32_t slot = (type == G_TEXTABLE_NCC1) ? 1u : 0u;
        const uint8_t *s8 = (const uint8_t *)data;
        const uint8_t *d8 = (const uint8_t *)&c->tmu_ncc[tmu][slot];
        uint32_t k, changed = 0u;
        for (k = 0u; k < (uint32_t)sizeof(g_ncc_table_t); k++) {
            if (d8[k] != s8[k]) { changed = 1u; break; }
        }
        if (!changed) return;
        gv_flush_batch(c);
        g_memcpy(&c->tmu_ncc[tmu][slot], data, sizeof(g_ncc_table_t));
        hash_u32_64(&c->tmu_ncc[tmu][slot], (uint32_t)sizeof(g_ncc_table_t),
                    &c->tmu_ncc_hash0[tmu][slot], &c->tmu_ncc_hash1[tmu][slot]);
        c->tmu_last_hit[tmu] = -1;
        c->state_dirty = 1u;
    }
}

void gc_tex_source(uint32_t tmu, uint32_t addr, uint32_t even_odd, const g_tex_desc_t *desc) {
    glide_ctx_t *c = &g_glide;
    g_tmu_state_t *ts;
    uint32_t eo;
    if (tmu >= GLIDE_NUM_TMUS || !desc) return;
    ts = &c->st.tmu[tmu];
    eo = even_odd ? even_odd : G_MIPMAPMASK_BOTH;
    if (ts->valid && ts->start_addr == addr && ts->even_odd == eo &&
        ts->info.small_lod_log2 == desc->small_lod_log2 &&
        ts->info.large_lod_log2 == desc->large_lod_log2 &&
        ts->info.aspect_log2 == desc->aspect_log2 &&
        ts->info.format == desc->format) {
        return;
    }
    gv_flush_batch(c);
    ts->start_addr = addr;
    ts->even_odd   = eo;
    ts->info       = *desc;
    ts->valid      = 1u;
    gc_update_tmu_scales(c, tmu);
    c->tmu_last_hit[tmu] = -1;
    c->state_dirty = 1u;
}

void gc_tex_multibase_addr(uint32_t tmu, uint32_t range_idx, uint32_t addr,
                           uint32_t even_odd, const g_tex_desc_t *desc) {
    glide_ctx_t *c = &g_glide;
    if (tmu >= GLIDE_NUM_TMUS || range_idx >= 4u || !desc) return;
    gv_flush_batch(c);
    c->st.tmu[tmu].mb_addr[range_idx]     = addr;
    c->st.tmu[tmu].mb_even_odd[range_idx] = even_odd ? even_odd : G_MIPMAPMASK_BOTH;
    c->st.tmu[tmu].mb_info[range_idx]     = *desc;
    c->st.tmu[tmu].mb_valid[range_idx]    = 1u;
    c->st.tmu[tmu].valid                  = 1u;
    gc_update_tmu_scales(c, tmu);
    c->tmu_last_hit[tmu] = -1;
    c->state_dirty = 1u;
}

/* ---- LFB Pixel Format Conversions (Bit-Exact 565 Roundtrip!) ---- */

static inline uint16_t bgra_to_rgb565(uint32_t bgra) {
    uint32_t r = (bgra >> 16) & 0xFFu;
    uint32_t g = (bgra >>  8) & 0xFFu;
    uint32_t b =  bgra        & 0xFFu;
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static inline uint32_t rgb565_to_bgra(uint16_t w, uint8_t alpha) {
    uint8_t r = (uint8_t)(((w >> 11) & 31u) << 3);
    uint8_t g = (uint8_t)(((w >>  5) & 63u) << 2);
    uint8_t b = (uint8_t)(( w        & 31u) << 3);
    r |= (uint8_t)(r >> 5);
    g |= (uint8_t)(g >> 6);
    b |= (uint8_t)(b >> 5);
    return ((uint32_t)b) | ((uint32_t)g << 8) | ((uint32_t)r << 16) | ((uint32_t)alpha << 24);
}

static inline uint32_t rgb555_to_bgra(uint16_t w, uint8_t alpha, int use_bit15_alpha) {
    uint8_t a = use_bit15_alpha ? ((w & 0x8000u) ? 255u : 0u) : alpha;
    uint8_t r = (uint8_t)(((w >> 10) & 31u) << 3);
    uint8_t g = (uint8_t)(((w >>  5) & 31u) << 3);
    uint8_t b = (uint8_t)(( w        & 31u) << 3);
    r |= (uint8_t)(r >> 5);
    g |= (uint8_t)(g >> 5);
    b |= (uint8_t)(b >> 5);
    return ((uint32_t)b) | ((uint32_t)g << 8) | ((uint32_t)r << 16) | ((uint32_t)a << 24);
}

static uint32_t lfb_mode_bpp(uint32_t wmode) {
    switch (wmode) {
    case G_LFBWRITEMODE_888:
    case G_LFBWRITEMODE_8888:
    case G_LFBWRITEMODE_565_DEPTH:
    case G_LFBWRITEMODE_555_DEPTH:
    case G_LFBWRITEMODE_1555_DEPTH:
    case G_LFBWRITEMODE_Z32:
        return 4u;
    default:
        return 2u;
    }
}

static void convert_bgra_row_to_lfb(const uint32_t *src, const uint16_t *src_z,
                                    uint8_t *dst, uint32_t w, uint32_t wmode) {
    uint32_t x;
    if (wmode == G_LFBWRITEMODE_888 || wmode == G_LFBWRITEMODE_8888) {
        g_memcpy(dst, src, w * 4u);
    } else if (wmode == G_LFBWRITEMODE_555 || wmode == G_LFBWRITEMODE_1555) {
        uint16_t *d16 = (uint16_t *)dst;
        for (x = 0u; x < w; x++) {
            uint32_t p = src[x];
            uint16_t a = (wmode == G_LFBWRITEMODE_1555 && ((p >> 24) >= 128u)) ? 0x8000u : 0u;
            uint16_t r = (uint16_t)(((p >> 19) & 31u) << 10);
            uint16_t g = (uint16_t)(((p >> 11) & 31u) << 5);
            uint16_t b = (uint16_t)((p >> 3) & 31u);
            d16[x] = (uint16_t)(a | r | g | b);
        }
    } else if (wmode == G_LFBWRITEMODE_565_DEPTH) {
        uint32_t *d32 = (uint32_t *)dst;
        for (x = 0u; x < w; x++) {
            uint32_t zv = src_z ? ((uint32_t)src_z[x] << 16) : 0u;
            d32[x] = zv | (uint32_t)bgra_to_rgb565(src[x]);
        }
    } else if (wmode == G_LFBWRITEMODE_555_DEPTH || wmode == G_LFBWRITEMODE_1555_DEPTH) {
        uint32_t *d32 = (uint32_t *)dst;
        for (x = 0u; x < w; x++) {
            uint32_t p = src[x];
            uint32_t a = (wmode == G_LFBWRITEMODE_1555_DEPTH && ((p >> 24) >= 128u)) ? 0x8000u : 0u;
            uint32_t r = ((p >> 19) & 31u) << 10;
            uint32_t g = ((p >> 11) & 31u) << 5;
            uint32_t b = (p >> 3) & 31u;
            uint32_t zv = src_z ? ((uint32_t)src_z[x] << 16) : 0u;
            d32[x] = zv | a | r | g | b;
        }
    } else {
        uint16_t *d16 = (uint16_t *)dst;
        for (x = 0u; x < w; x++) d16[x] = bgra_to_rgb565(src[x]);
    }
}

static void convert_lfb_row_to_bgra(const uint8_t *src, uint32_t *dst, uint16_t *dst_z,
                                    uint32_t w, uint32_t fmt, uint8_t const_a) {
    uint32_t x;
    switch (fmt) {
    case G_LFBWRITEMODE_565: {
        const uint16_t *s16 = (const uint16_t *)src;
        for (x = 0u; x < w; x++) dst[x] = rgb565_to_bgra(s16[x], const_a);
        break;
    }
    case G_LFBWRITEMODE_555: {
        const uint16_t *s16 = (const uint16_t *)src;
        for (x = 0u; x < w; x++) dst[x] = rgb555_to_bgra(s16[x], const_a, 0);
        break;
    }
    case G_LFBWRITEMODE_1555: {
        const uint16_t *s16 = (const uint16_t *)src;
        for (x = 0u; x < w; x++) dst[x] = rgb555_to_bgra(s16[x], const_a, 1);
        break;
    }
    case G_LFBWRITEMODE_888: {
        const uint32_t *s32 = (const uint32_t *)src;
        for (x = 0u; x < w; x++) dst[x] = (s32[x] & 0x00FFFFFFu) | ((uint32_t)const_a << 24);
        break;
    }
    case G_LFBWRITEMODE_8888: {
        const uint32_t *s32 = (const uint32_t *)src;
        for (x = 0u; x < w; x++) dst[x] = s32[x];
        break;
    }
    case G_LFBWRITEMODE_565_DEPTH: {
        const uint32_t *s32 = (const uint32_t *)src;
        for (x = 0u; x < w; x++) {
            dst[x] = rgb565_to_bgra((uint16_t)(s32[x] & 0xFFFFu), const_a);
            if (dst_z) dst_z[x] = (uint16_t)(s32[x] >> 16);
        }
        break;
    }
    case G_LFBWRITEMODE_555_DEPTH: {
        const uint32_t *s32 = (const uint32_t *)src;
        for (x = 0u; x < w; x++) {
            dst[x] = rgb555_to_bgra((uint16_t)(s32[x] & 0xFFFFu), const_a, 0);
            if (dst_z) dst_z[x] = (uint16_t)(s32[x] >> 16);
        }
        break;
    }
    case G_LFBWRITEMODE_1555_DEPTH: {
        const uint32_t *s32 = (const uint32_t *)src;
        for (x = 0u; x < w; x++) {
            dst[x] = rgb555_to_bgra((uint16_t)(s32[x] & 0xFFFFu), const_a, 1);
            if (dst_z) dst_z[x] = (uint16_t)(s32[x] >> 16);
        }
        break;
    }
    default: {
        const uint16_t *s16 = (const uint16_t *)src;
        for (x = 0u; x < w; x++) dst[x] = rgb565_to_bgra(s16[x], const_a);
        break;
    }
    }
}

/* ---- LFB Lock / Unlock / ReadRegion / WriteRegion ---- */

int gc_lfb_lock(uint32_t type, uint32_t buffer, uint32_t write_mode,
                uint32_t origin, int pixel_pipe,
                void **out_ptr, uint32_t *out_stride,
                uint32_t *out_wmode, uint32_t *out_origin) {
    glide_ctx_t *c = &g_glide;
    uint32_t rw = type & 0x0Fu;
    g_lfb_lock_t *lk;
    uint32_t bpp, stride, bytes, y;
    int is_aux = (buffer == G_BUFFER_AUXBUFFER || buffer == G_BUFFER_DEPTHBUFFER ||
                  write_mode == G_LFBWRITEMODE_ZA16);

    if (!c->win_open || !out_ptr) return 0;
    if (rw != G_LFB_READ_ONLY && rw != G_LFB_WRITE_ONLY) return 0;
    lk = &c->lfb_lock[rw];
    if (lk->active) return 0;

    if (write_mode == G_LFBWRITEMODE_ANY) {
        write_mode = is_aux ? G_LFBWRITEMODE_ZA16 : G_LFBWRITEMODE_565;
    }
    if (origin == G_ORIGIN_ANY) origin = G_ORIGIN_UPPER_LEFT;

    /* Reject reserved write modes gracefully (matches real Voodoo hardware & test12.c!) */
    if (write_mode != G_LFBWRITEMODE_565 &&
        write_mode != G_LFBWRITEMODE_555 &&
        write_mode != G_LFBWRITEMODE_1555 &&
        write_mode != G_LFBWRITEMODE_888 &&
        write_mode != G_LFBWRITEMODE_8888 &&
        write_mode != G_LFBWRITEMODE_565_DEPTH &&
        write_mode != G_LFBWRITEMODE_555_DEPTH &&
        write_mode != G_LFBWRITEMODE_1555_DEPTH &&
        write_mode != G_LFBWRITEMODE_ZA16) {
        return 0;
    }

    bpp    = lfb_mode_bpp(write_mode);
    stride = c->width * bpp;
    bytes  = stride * c->height;

    lk->buf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, bytes);
    if (!lk->buf) return 0;
    lk->orig_buf = NULL;

    if (is_aux) {
        uint16_t *zbuf = (uint16_t *)HeapAlloc(GetProcessHeap(), 0, c->width * c->height * 2u);
        if (!zbuf) { HeapFree(GetProcessHeap(), 0, lk->buf); lk->buf = NULL; return 0; }
        gv_readback_depth(c, zbuf);
        for (y = 0u; y < c->height; y++) {
            uint32_t sy = (origin == G_ORIGIN_LOWER_LEFT) ? (c->height - 1u - y) : y;
            g_memcpy(lk->buf + y * stride, zbuf + sy * c->width, c->width * 2u);
        }
        HeapFree(GetProcessHeap(), 0, zbuf);
    } else {
        int solid = (buffer == G_BUFFER_FRONTBUFFER) ? c->front_is_solid_clear : c->back_is_solid_clear;
        uint32_t solid_col = (buffer == G_BUFFER_FRONTBUFFER) ? c->front_clear_bgra : c->back_clear_bgra;
        int has_depth_pair = (write_mode == G_LFBWRITEMODE_565_DEPTH ||
                              write_mode == G_LFBWRITEMODE_555_DEPTH ||
                              write_mode == G_LFBWRITEMODE_1555_DEPTH);

        if (rw == G_LFB_WRITE_ONLY && solid && !has_depth_pair) {
            /* Fast path: buffer is a clean solid clear — zero GPU readback stall! */
            uint32_t *row_bgra = (uint32_t *)HeapAlloc(GetProcessHeap(), 0, c->width * 4u);
            if (row_bgra) {
                uint32_t x;
                for (x = 0u; x < c->width; x++) row_bgra[x] = solid_col;
                convert_bgra_row_to_lfb(row_bgra, NULL, lk->buf, c->width, write_mode);
                for (y = 1u; y < c->height; y++) {
                    g_memcpy(lk->buf + y * stride, lk->buf, stride);
                }
                HeapFree(GetProcessHeap(), 0, row_bgra);
            } else {
                g_memset(lk->buf, 0, bytes);
            }
        } else {
            uint32_t *tmp = (uint32_t *)HeapAlloc(GetProcessHeap(), 0, c->width * c->height * 4u);
            uint16_t *zbuf = has_depth_pair ? (uint16_t *)HeapAlloc(GetProcessHeap(), 0, c->width * c->height * 2u) : NULL;
            if (!tmp) {
                if (zbuf) HeapFree(GetProcessHeap(), 0, zbuf);
                HeapFree(GetProcessHeap(), 0, lk->buf); lk->buf = NULL;
                return 0;
            }
            gv_readback_buffer(c, buffer, tmp);
            if (zbuf) gv_readback_depth(c, zbuf);
            for (y = 0u; y < c->height; y++) {
                uint32_t sy = (origin == G_ORIGIN_LOWER_LEFT) ? (c->height - 1u - y) : y;
                convert_bgra_row_to_lfb(tmp + sy * c->width,
                                        zbuf ? (zbuf + sy * c->width) : NULL,
                                        lk->buf + y * stride, c->width, write_mode);
            }
            if (zbuf) HeapFree(GetProcessHeap(), 0, zbuf);
            HeapFree(GetProcessHeap(), 0, tmp);
        }
    }

    if (rw == G_LFB_WRITE_ONLY) {
        lk->orig_buf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, bytes);
        if (lk->orig_buf) g_memcpy(lk->orig_buf, lk->buf, bytes);
    }

    lk->active     = 1u;
    lk->type       = rw;
    lk->buffer     = buffer;
    lk->write_mode = write_mode;
    lk->origin     = origin;
    lk->pixel_pipe = (uint8_t)(pixel_pipe ? 1u : 0u);
    lk->stride     = stride;
    lk->bpp        = bpp;

    *out_ptr    = lk->buf;
    *out_stride = stride;
    *out_wmode  = write_mode;
    *out_origin = origin;
    return 1;
}

int gc_lfb_unlock(uint32_t type, uint32_t buffer) {
    glide_ctx_t *c = &g_glide;
    uint32_t rw = type & 0x0Fu;
    g_lfb_lock_t *lk;
    (void)buffer;

    if (!c->win_open || (rw != G_LFB_READ_ONLY && rw != G_LFB_WRITE_ONLY)) return 0;
    lk = &c->lfb_lock[rw];
    if (!lk->active) return 0;

    if (rw == G_LFB_WRITE_ONLY && lk->buf) {
        uint32_t min_x = c->width, min_y = c->height, max_x = 0u, max_y = 0u;
        uint32_t y, x;
        int is_aux = (lk->buffer == G_BUFFER_AUXBUFFER || lk->buffer == G_BUFFER_DEPTHBUFFER ||
                      lk->write_mode == G_LFBWRITEMODE_ZA16);

        if (lk->orig_buf) {
            for (y = 0u; y < c->height; y++) {
                const uint8_t *cur = lk->buf + y * lk->stride;
                const uint8_t *old = lk->orig_buf + y * lk->stride;
                if (lk->bpp == 2u) {
                    const uint16_t *c16 = (const uint16_t *)cur;
                    const uint16_t *o16 = (const uint16_t *)old;
                    for (x = 0u; x < c->width; x++) {
                        if (c16[x] != o16[x]) {
                            if (x < min_x) min_x = x;
                            if (x > max_x) max_x = x;
                            if (y < min_y) min_y = y;
                            if (y > max_y) max_y = y;
                        }
                    }
                } else {
                    const uint32_t *c32 = (const uint32_t *)cur;
                    const uint32_t *o32 = (const uint32_t *)old;
                    for (x = 0u; x < c->width; x++) {
                        if (c32[x] != o32[x]) {
                            if (x < min_x) min_x = x;
                            if (x > max_x) max_x = x;
                            if (y < min_y) min_y = y;
                            if (y > max_y) max_y = y;
                        }
                    }
                }
            }
        } else {
            min_x = 0u; min_y = 0u; max_x = c->width - 1u; max_y = c->height - 1u;
        }

        if (min_x <= max_x && min_y <= max_y) {
            uint32_t rw_w = max_x - min_x + 1u;
            uint32_t rw_h = max_y - min_y + 1u;
            uint32_t dst_y = (lk->origin == G_ORIGIN_LOWER_LEFT) ? (c->height - 1u - max_y) : min_y;
            int flip_y = (lk->origin == G_ORIGIN_LOWER_LEFT) ? 1 : 0;

            if (is_aux) {
                uint16_t *zsub = (uint16_t *)HeapAlloc(GetProcessHeap(), 0, rw_w * rw_h * 2u);
                if (zsub) {
                    for (y = 0u; y < rw_h; y++) {
                        uint32_t sy = flip_y ? (max_y - y) : (min_y + y);
                        g_memcpy(zsub + y * rw_w,
                                 lk->buf + sy * lk->stride + min_x * 2u,
                                 rw_w * 2u);
                    }
                    gv_upload_depth_region(c, min_x, dst_y, rw_w, rw_h, zsub, rw_w);
                    HeapFree(GetProcessHeap(), 0, zsub);
                }
            } else {
                uint32_t *bgra = (uint32_t *)HeapAlloc(GetProcessHeap(), 0, rw_w * rw_h * 4u);
                int has_z = (lk->write_mode == G_LFBWRITEMODE_565_DEPTH ||
                             lk->write_mode == G_LFBWRITEMODE_555_DEPTH ||
                             lk->write_mode == G_LFBWRITEMODE_1555_DEPTH);
                uint16_t *zsub = has_z ? (uint16_t *)HeapAlloc(GetProcessHeap(), 0, rw_w * rw_h * 2u) : NULL;
                if (bgra) {
                    for (y = 0u; y < rw_h; y++) {
                        convert_lfb_row_to_bgra(lk->buf + (min_y + y) * lk->stride + min_x * lk->bpp,
                                                bgra + y * rw_w,
                                                zsub ? (zsub + y * rw_w) : NULL,
                                                rw_w, lk->write_mode, c->st.lfb_const_alpha);
                    }
                    gv_upload_lfb_region(c, lk->buffer, min_x, dst_y, rw_w, rw_h,
                                         bgra, rw_w, lk->pixel_pipe, flip_y);
                    if (zsub) {
                        if (flip_y) {
                            /* Flip zsub rows in place */
                            for (y = 0u; y < rw_h / 2u; y++) {
                                uint32_t x2;
                                uint16_t *r0 = zsub + y * rw_w;
                                uint16_t *r1 = zsub + (rw_h - 1u - y) * rw_w;
                                for (x2 = 0u; x2 < rw_w; x2++) {
                                    uint16_t t = r0[x2]; r0[x2] = r1[x2]; r1[x2] = t;
                                }
                            }
                        }
                        gv_upload_depth_region(c, min_x, dst_y, rw_w, rw_h, zsub, rw_w);
                    }
                    HeapFree(GetProcessHeap(), 0, bgra);
                }
                if (zsub) HeapFree(GetProcessHeap(), 0, zsub);
            }

            if (lk->buffer == G_BUFFER_FRONTBUFFER) {
                gv_present_front_now(c);
            }
        }
    }

    if (lk->buf)      { HeapFree(GetProcessHeap(), 0, lk->buf); lk->buf = NULL; }
    if (lk->orig_buf) { HeapFree(GetProcessHeap(), 0, lk->orig_buf); lk->orig_buf = NULL; }
    lk->active = 0u;
    return 1;
}

int gc_lfb_write_region(uint32_t dst_buf, uint32_t dst_x, uint32_t dst_y,
                        uint32_t src_fmt, uint32_t src_w, uint32_t src_h,
                        int pixel_pipe, int32_t src_stride, const void *src_data) {
    glide_ctx_t *c = &g_glide;
    uint32_t y;
    const uint8_t *src = (const uint8_t *)src_data;

    if (!c->win_open || !src_data || src_w == 0u || src_h == 0u) return 0;
    if (dst_x >= c->width || dst_y >= c->height) return 0;
    if (dst_x + src_w > c->width)  src_w = c->width - dst_x;
    if (dst_y + src_h > c->height) src_h = c->height - dst_y;

    if (src_fmt == G_LFBWRITEMODE_ZA16 || dst_buf == G_BUFFER_AUXBUFFER || dst_buf == G_BUFFER_DEPTHBUFFER) {
        uint16_t *zsub = (uint16_t *)HeapAlloc(GetProcessHeap(), 0, src_w * src_h * 2u);
        if (!zsub) return 0;
        for (y = 0u; y < src_h; y++) {
            const uint8_t *row = src + (int32_t)y * src_stride;
            g_memcpy(zsub + y * src_w, row, src_w * 2u);
        }
        gv_upload_depth_region(c, dst_x, dst_y, src_w, src_h, zsub, src_w);
        HeapFree(GetProcessHeap(), 0, zsub);
        return 1;
    }

    if (src_fmt == G_LFBWRITEMODE_RLE16) {
        /* Official 3dfx RLE16 decode: 32-bit words ((run_length << 16) | rgb565) */
        uint32_t *bgra = (uint32_t *)HeapAlloc(GetProcessHeap(), 0, src_w * src_h * 4u);
        const uint32_t *p = (const uint32_t *)src;
        uint32_t total = src_w * src_h, out_i = 0u;
        if (!bgra) return 0;
        while (out_i < total) {
            uint32_t word = *p++;
            uint32_t cnt = word >> 16;
            uint32_t col = rgb565_to_bgra((uint16_t)(word & 0xFFFFu), c->st.lfb_const_alpha);
            if (cnt == 0u) cnt = 1u;
            while (cnt-- && out_i < total) bgra[out_i++] = col;
        }
        gv_upload_lfb_region(c, dst_buf, dst_x, dst_y, src_w, src_h, bgra, src_w, pixel_pipe, 0);
        HeapFree(GetProcessHeap(), 0, bgra);
        if (dst_buf == G_BUFFER_FRONTBUFFER) gv_present_front_now(c);
        return 1;
    }

    if (src_fmt != G_LFBWRITEMODE_565 &&
        src_fmt != G_LFBWRITEMODE_555 &&
        src_fmt != G_LFBWRITEMODE_1555 &&
        src_fmt != G_LFBWRITEMODE_888 &&
        src_fmt != G_LFBWRITEMODE_8888 &&
        src_fmt != G_LFBWRITEMODE_565_DEPTH &&
        src_fmt != G_LFBWRITEMODE_555_DEPTH &&
        src_fmt != G_LFBWRITEMODE_1555_DEPTH) {
        return 0;
    }

    {
        uint32_t *bgra = (uint32_t *)HeapAlloc(GetProcessHeap(), 0, src_w * src_h * 4u);
        int has_z = (src_fmt == G_LFBWRITEMODE_565_DEPTH ||
                     src_fmt == G_LFBWRITEMODE_555_DEPTH ||
                     src_fmt == G_LFBWRITEMODE_1555_DEPTH);
        uint16_t *zsub = has_z ? (uint16_t *)HeapAlloc(GetProcessHeap(), 0, src_w * src_h * 2u) : NULL;
        if (!bgra) { if (zsub) HeapFree(GetProcessHeap(), 0, zsub); return 0; }

        for (y = 0u; y < src_h; y++) {
            const uint8_t *row = src + (int32_t)y * src_stride;
            convert_lfb_row_to_bgra(row, bgra + y * src_w,
                                    zsub ? (zsub + y * src_w) : NULL,
                                    src_w, src_fmt, c->st.lfb_const_alpha);
        }

        /* Per 3dfx Glide 2.x/3.x spec, grLfbWriteRegion ALWAYS uses upper-left origin */
        gv_upload_lfb_region(c, dst_buf, dst_x, dst_y, src_w, src_h, bgra, src_w, pixel_pipe, 0);
        if (zsub) {
            gv_upload_depth_region(c, dst_x, dst_y, src_w, src_h, zsub, src_w);
            HeapFree(GetProcessHeap(), 0, zsub);
        }
        HeapFree(GetProcessHeap(), 0, bgra);
    }

    if (dst_buf == G_BUFFER_FRONTBUFFER) gv_present_front_now(c);
    return 1;
}

int gc_lfb_read_region(uint32_t src_buf, uint32_t src_x, uint32_t src_y,
                       uint32_t src_w, uint32_t src_h,
                       uint32_t dst_stride, void *dst_data) {
    glide_ctx_t *c = &g_glide;
    uint32_t y;
    uint8_t *dst = (uint8_t *)dst_data;

    if (!c->win_open || !dst_data || src_w == 0u || src_h == 0u) return 0;
    if (src_x >= c->width || src_y >= c->height) return 0;
    if (src_x + src_w > c->width)  src_w = c->width - src_x;
    if (src_y + src_h > c->height) src_h = c->height - src_y;

    if (src_buf == G_BUFFER_AUXBUFFER || src_buf == G_BUFFER_DEPTHBUFFER) {
        uint16_t *zbuf = (uint16_t *)HeapAlloc(GetProcessHeap(), 0, c->width * c->height * 2u);
        if (!zbuf) return 0;
        gv_readback_depth(c, zbuf);
        for (y = 0u; y < src_h; y++) {
            g_memcpy(dst + y * dst_stride, zbuf + (src_y + y) * c->width + src_x, src_w * 2u);
        }
        HeapFree(GetProcessHeap(), 0, zbuf);
        return 1;
    }

    {
        uint32_t *tmp = (uint32_t *)HeapAlloc(GetProcessHeap(), 0, c->width * c->height * 4u);
        if (!tmp) return 0;
        gv_readback_buffer(c, src_buf, tmp);
        for (y = 0u; y < src_h; y++) {
            uint32_t sy = src_y + y;
            convert_bgra_row_to_lfb(tmp + sy * c->width + src_x, NULL,
                                    dst + y * dst_stride, src_w, G_LFBWRITEMODE_565);
        }
        HeapFree(GetProcessHeap(), 0, tmp);
    }
    return 1;
}

/* ---- Gamma Tables ---- */

void gc_gamma_set_rgb(float r, float g, float b) {
    glide_ctx_t *c = &g_glide;
    uint32_t i;
    float ir = (r > 0.05f) ? (1.0f / r) : 20.0f;
    float ig = (g > 0.05f) ? (1.0f / g) : 20.0f;
    float ib = (b > 0.05f) ? (1.0f / b) : 20.0f;
    int ident = (r > 0.99f && r < 1.01f && g > 0.99f && g < 1.01f && b > 0.99f && b < 1.01f);

    for (i = 0u; i < GLIDE_GAMMA_ENTRIES; i++) {
        float x = (float)i / 255.0f;
        int vr = (int)(g_powf(x, ir) * 255.0f + 0.5f);
        int vg = (int)(g_powf(x, ig) * 255.0f + 0.5f);
        int vb = (int)(g_powf(x, ib) * 255.0f + 0.5f);
        c->gamma_r[i] = (uint32_t)(vr < 0 ? 0 : (vr > 255 ? 255 : vr));
        c->gamma_g[i] = (uint32_t)(vg < 0 ? 0 : (vg > 255 ? 255 : vg));
        c->gamma_b[i] = (uint32_t)(vb < 0 ? 0 : (vb > 255 ? 255 : vb));
    }
    c->gamma_active = ident ? 0u : 1u;
    c->gamma_dirty  = 1u;
}

void gc_load_gamma_table(uint32_t nentries, const uint32_t *r,
                         const uint32_t *g, const uint32_t *b) {
    glide_ctx_t *c = &g_glide;
    uint32_t i;
    int ident = 1;
    if (nentries == 0u || !r || !g || !b) return;
    for (i = 0u; i < GLIDE_GAMMA_ENTRIES; i++) {
        uint32_t idx = (i * (nentries - 1u)) / (GLIDE_GAMMA_ENTRIES - 1u);
        c->gamma_r[i] = r[idx] & 0xFFu;
        c->gamma_g[i] = g[idx] & 0xFFu;
        c->gamma_b[i] = b[idx] & 0xFFu;
        if (c->gamma_r[i] != i || c->gamma_g[i] != i || c->gamma_b[i] != i) ident = 0;
    }
    c->gamma_active = ident ? 0u : 1u;
    c->gamma_dirty  = 1u;
}

/* ---- Fog Table Math (Official 3dfx W(4k+m) = 2^(k+3) / (8 - m)) ---- */

float gc_fog_index_to_w(int i) {
    int exp2_k, mant;
    if (i < 0)  i = 0;
    if (i > 63) i = 63;
    exp2_k = i >> 2;
    mant   = i & 3;
    return (float)(1u << (uint32_t)(exp2_k + 3)) / (float)(8 - mant);
}

void gc_fog_generate_exp(uint8_t *table, float density) {
    int i;
    float dp_max, denom, scale;
    if (!table) return;
    dp_max = density * gc_fog_index_to_w(63);
    denom  = 1.0f - g_expf(-dp_max);
    scale  = (denom > 1e-6f) ? (1.0f / denom) : 1.0f;
    for (i = 0; i < (int)GLIDE_FOG_TABLE_SIZE; i++) {
        float w = gc_fog_index_to_w(i);
        float f = (1.0f - g_expf(-density * w)) * scale;
        int v = (int)(f * 255.0f + 0.5f);
        table[i] = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
    }
}

void gc_fog_generate_exp2(uint8_t *table, float density) {
    int i;
    float dp_max, denom, scale;
    if (!table) return;
    dp_max = density * gc_fog_index_to_w(63);
    denom  = 1.0f - g_expf(-(dp_max * dp_max));
    scale  = (denom > 1e-6f) ? (1.0f / denom) : 1.0f;
    for (i = 0; i < (int)GLIDE_FOG_TABLE_SIZE; i++) {
        float w = gc_fog_index_to_w(i);
        float dw = density * w;
        float f = (1.0f - g_expf(-(dw * dw))) * scale;
        int v = (int)(f * 255.0f + 0.5f);
        table[i] = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
    }
}

void gc_fog_generate_linear(uint8_t *table, float near_z, float far_z) {
    int i;
    float span = far_z - near_z;
    if (!table) return;
    for (i = 0; i < (int)GLIDE_FOG_TABLE_SIZE; i++) {
        float w = gc_fog_index_to_w(i);
        float f;
        if (w <= near_z)      f = 0.0f;
        else if (w >= far_z)  f = 1.0f;
        else                  f = (span > 1e-6f) ? ((w - near_z) / span) : 1.0f;
        int v = (int)(f * 255.0f + 0.5f);
        table[i] = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
    }
}

/* ---- Clean-Room .3df Texture File Parser (v1.0 .. v1.4) ---- */

static int parse_int_token(const char **pp) {
    const char *p = *pp;
    int v = 0;
    while (*p == ' ' || *p == '\t') p++;
    while (*p >= '0' && *p <= '9') {
        v = v * 10 + (*p - '0');
        p++;
    }
    *pp = p;
    return v;
}

static int read_ascii_line(HANDLE hf, char *buf, uint32_t maxn) {
    uint32_t i = 0u;
    DWORD br = 0;
    char ch;
    while (i + 1u < maxn) {
        if (!ReadFile(hf, &ch, 1, &br, NULL) || br == 0) {
            if (i == 0u) return 0;
            break;
        }
        if (ch == '\r') continue;
        if (ch == '\n') break;
        buf[i++] = ch;
    }
    buf[i] = '\0';
    return 1;
}

static int int_to_log2(int v) {
    int l = 0;
    if (v <= 1) return 0;
    while ((1 << l) < v && l < 11) l++;
    return l;
}

static int parse_3df_header(HANDLE hf, gc_3df_header_t *hdr) {
    char line[128];
    const char *p;
    int lod1, lod2, aw, ah;

    /* Line 1: "3df v1.x" */
    if (!read_ascii_line(hf, line, sizeof(line))) return 0;
    if (line[0] != '3' || line[1] != 'd' || line[2] != 'f') return 0;

    /* Line 2: format string */
    if (!read_ascii_line(hf, line, sizeof(line))) return 0;
    /* Strip trailing spaces */
    {
        uint32_t n = g_strlen(line);
        while (n > 0u && (line[n - 1u] == ' ' || line[n - 1u] == '\t')) line[--n] = '\0';
    }
    if      (g_stricmp(line, "rgb332")   == 0) hdr->format = G_TEXFMT_RGB_332;
    else if (g_stricmp(line, "yiq")      == 0 ||
             g_stricmp(line, "yiq422")   == 0) hdr->format = G_TEXFMT_YIQ_422;
    else if (g_stricmp(line, "a8")       == 0 ||
             g_stricmp(line, "alpha8")   == 0) hdr->format = G_TEXFMT_ALPHA_8;
    else if (g_stricmp(line, "i8")       == 0 ||
             g_stricmp(line, "intensity8") == 0) hdr->format = G_TEXFMT_INTENSITY_8;
    else if (g_stricmp(line, "ai44")     == 0) hdr->format = G_TEXFMT_ALPHA_INTENSITY_44;
    else if (g_stricmp(line, "p8")       == 0) hdr->format = G_TEXFMT_P_8;
    else if (g_stricmp(line, "argb8332") == 0) hdr->format = G_TEXFMT_ARGB_8332;
    else if (g_stricmp(line, "ayiq8422") == 0) hdr->format = G_TEXFMT_AYIQ_8422;
    else if (g_stricmp(line, "rgb565")   == 0) hdr->format = G_TEXFMT_RGB_565;
    else if (g_stricmp(line, "argb1555") == 0) hdr->format = G_TEXFMT_ARGB_1555;
    else if (g_stricmp(line, "argb4444") == 0) hdr->format = G_TEXFMT_ARGB_4444;
    else if (g_stricmp(line, "ai88")     == 0) hdr->format = G_TEXFMT_ALPHA_INTENSITY_88;
    else if (g_stricmp(line, "ap88")     == 0) hdr->format = G_TEXFMT_AP_88;
    else if (g_stricmp(line, "argb8888") == 0) hdr->format = G_TEXFMT_ARGB_8888;
    else return 0;

    /* Line 3: "lod range: <small> <large>" */
    if (!read_ascii_line(hf, line, sizeof(line))) return 0;
    p = line;
    while (*p && *p != ':') p++;
    if (*p == ':') p++;
    lod1 = parse_int_token(&p);
    lod2 = parse_int_token(&p);
    if (lod1 > lod2) { int t = lod1; lod1 = lod2; lod2 = t; }
    hdr->small_lod_log2 = int_to_log2(lod1);
    hdr->large_lod_log2 = int_to_log2(lod2);

    /* Line 4: "aspect ratio: <w> <h>" */
    if (!read_ascii_line(hf, line, sizeof(line))) return 0;
    p = line;
    while (*p && *p != ':') p++;
    if (*p == ':') p++;
    aw = parse_int_token(&p);
    ah = parse_int_token(&p);
    if (aw <= 0) aw = 1;
    if (ah <= 0) ah = 1;
    if (aw >= ah) hdr->aspect_log2 = int_to_log2(aw / ah);
    else          hdr->aspect_log2 = -int_to_log2(ah / aw);

    gc_tex_level_dims(hdr->large_lod_log2, hdr->aspect_log2, &hdr->width, &hdr->height);
    return 1;
}

static uint32_t calc_3df_data_bytes(const gc_3df_header_t *hdr) {
    uint32_t bpp = gc_tex_format_bpp(hdr->format);
    uint32_t total = 0u;
    int32_t l;
    for (l = hdr->large_lod_log2; l >= hdr->small_lod_log2; l--) {
        uint32_t lw = 1u, lh = 1u;
        gc_tex_level_dims(l, hdr->aspect_log2, &lw, &lh);
        total += lw * lh * bpp;
    }
    return total;
}

int gc_3df_get_info(const char *filename, gc_3df_header_t *hdr, uint32_t *mem_required) {
    HANDLE hf;
    if (!filename || !hdr) return 0;
    hf = CreateFileA(filename, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                     FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return 0;
    if (!parse_3df_header(hf, hdr)) {
        CloseHandle(hf);
        return 0;
    }
    if (mem_required) *mem_required = calc_3df_data_bytes(hdr);
    CloseHandle(hf);
    return 1;
}

static uint16_t read_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

int gc_3df_load(const char *filename, gc_3df_header_t *hdr,
                uint32_t *palette_out, g_ncc_table_t *ncc_out,
                void *data_out, uint32_t *mem_required) {
    HANDLE hf;
    uint32_t total_bytes, bpp, i;
    DWORD br = 0;

    if (!filename || !hdr) return 0;
    hf = CreateFileA(filename, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                     FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return 0;
    if (!parse_3df_header(hf, hdr)) {
        CloseHandle(hf);
        return 0;
    }

    /* Read optional palette (256 x BE32 = 1024 B) or NCC table (40 x BE16 = 80 B) */
    if (hdr->format == G_TEXFMT_P_8 || hdr->format == G_TEXFMT_AP_88) {
        static uint8_t s_raw_pal[1024];
        g_memset(s_raw_pal, 0, sizeof(s_raw_pal));
        ReadFile(hf, s_raw_pal, sizeof(s_raw_pal), &br, NULL);
        if (palette_out) {
            for (i = 0u; i < 256u; i++) {
                palette_out[i] = read_be32(s_raw_pal + i * 4u);
            }
        }
    } else if (hdr->format == G_TEXFMT_YIQ_422 || hdr->format == G_TEXFMT_AYIQ_8422) {
        uint8_t raw_ncc[80];
        g_memset(raw_ncc, 0, sizeof(raw_ncc));
        ReadFile(hf, raw_ncc, sizeof(raw_ncc), &br, NULL);
        if (ncc_out) {
            g_memset(ncc_out, 0, sizeof(*ncc_out));
            for (i = 0u; i < 16u; i++) {
                ncc_out->yRGB[i] = (uint8_t)(read_be16(raw_ncc + i * 2u) & 0xFFu);
            }
            for (i = 0u; i < 12u; i++) {
                ncc_out->iRGB[i / 3u][i % 3u] = (int16_t)read_be16(raw_ncc + 32u + i * 2u);
            }
            for (i = 0u; i < 12u; i++) {
                ncc_out->qRGB[i / 3u][i % 3u] = (int16_t)read_be16(raw_ncc + 56u + i * 2u);
            }
            /* Populate packed hardware NCC register words for apps that inspect packed_data */
            for (i = 0u; i < 4u; i++) {
                ncc_out->packed_data[i] =
                    ((uint32_t)ncc_out->yRGB[i * 4u + 0u]) |
                    ((uint32_t)ncc_out->yRGB[i * 4u + 1u] << 8) |
                    ((uint32_t)ncc_out->yRGB[i * 4u + 2u] << 16) |
                    ((uint32_t)ncc_out->yRGB[i * 4u + 3u] << 24);
                ncc_out->packed_data[4u + i] =
                    (((uint32_t)ncc_out->iRGB[i][0] & 0x1FFu) << 18) |
                    (((uint32_t)ncc_out->iRGB[i][1] & 0x1FFu) << 9) |
                    (((uint32_t)ncc_out->iRGB[i][2] & 0x1FFu));
                ncc_out->packed_data[8u + i] =
                    (((uint32_t)ncc_out->qRGB[i][0] & 0x1FFu) << 18) |
                    (((uint32_t)ncc_out->qRGB[i][1] & 0x1FFu) << 9) |
                    (((uint32_t)ncc_out->qRGB[i][2] & 0x1FFu));
            }
        }
    }

    total_bytes = calc_3df_data_bytes(hdr);
    if (mem_required) *mem_required = total_bytes;

    if (data_out && total_bytes > 0u) {
        uint8_t *dst = (uint8_t *)data_out;
        /* Zero-pad tail in case legacy CVS-corrupted .3df is slightly truncated */
        g_memset(dst, 0, total_bytes);
        ReadFile(hf, dst, total_bytes, &br, NULL);

        bpp = gc_tex_format_bpp(hdr->format);
        if (bpp == 2u) {
            uint16_t *p16 = (uint16_t *)dst;
            uint32_t npix = total_bytes >> 1;
            for (i = 0u; i < npix; i++) {
                uint8_t hi = dst[i * 2u];
                uint8_t lo = dst[i * 2u + 1u];
                p16[i] = (uint16_t)(((uint16_t)hi << 8) | (uint16_t)lo);
            }
        } else if (bpp == 4u) {
            uint32_t *p32 = (uint32_t *)dst;
            uint32_t npix = total_bytes >> 2;
            for (i = 0u; i < npix; i++) {
                p32[i] = read_be32(dst + i * 4u);
            }
        }
    }

    CloseHandle(hf);
    return 1;
}
