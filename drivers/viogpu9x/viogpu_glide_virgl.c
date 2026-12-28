/*
 * viogpu_glide_virgl.c - Clean-Room MIT VirGL 3D Backend for Glide 2.x / 3.x
 *
 * Implements:
 *   - \\.\VIOGPU9 Ring-3 IOCTL transport (async 3D + 1-kick SUBMIT_AND_PRESENT_3D)
 *   - Triple-buffered dynamic VB ring (COPY_TRANSFER3D + SYNCHRONIZED)
 *   - Procedural TGSI Fragment Shader compiler + LRU cache (dual-TMU combine,
 *     color/alpha combine, chromakey/chromarange, 64-entry table fog, W-buffer)
 *   - 2x4 MB virtual TMU memory -> VirGL 2D mipmapped texture cache decoding
 *     all 14 3dfx pixel formats (incl. P_8, AP_88, YIQ_422, AYIQ_8422, multibase)
 *   - LFB readback / upload (bypass BLIT & pixel-pipeline textured quad)
 *   - Gamma LUT present pass & clean 2D scanout restoration on close/exit
 *
 * SPDX-License-Identifier: MIT
 */
#include "viogpu_glide_core.h"

/* ---- Freestanding CRT & Math Helpers ---- */

void g_memset(void *dst, uint8_t val, uint32_t n) {
    uint32_t dwords = n >> 2;
    uint32_t tail = n & 3u;
    uint32_t v32 = (uint32_t)val * 0x01010101u;
    void *d = dst;
    __asm__ __volatile__ (
        "cld\n\t"
        "rep stosl\n\t"
        "movl %3, %%ecx\n\t"
        "rep stosb\n\t"
        : "+D"(d), "+c"(dwords)
        : "a"(v32), "r"(tail)
        : "memory"
    );
}

void g_memcpy(void *dst, const void *src, uint32_t n) {
    uint32_t dwords = n >> 2;
    uint32_t tail = n & 3u;
    void *d = dst;
    const void *s = src;
    __asm__ __volatile__ (
        "cld\n\t"
        "rep movsl\n\t"
        "movl %3, %%ecx\n\t"
        "rep movsb\n\t"
        : "+D"(d), "+S"(s), "+c"(dwords)
        : "r"(tail)
        : "memory"
    );
}

void g_memmove(void *dst, const void *src, uint32_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d == s || n == 0u) return;
    if (d < s) {
        while (n--) *d++ = *s++;
    } else {
        d += n; s += n;
        while (n--) *--d = *--s;
    }
}

uint32_t g_strlen(const char *s) {
    uint32_t n = 0u;
    if (!s) return 0u;
    while (s[n]) n++;
    return n;
}

int g_strcmp(const char *a, const char *b) {
    while (*a && (*a == *b)) { a++; b++; }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

int g_stricmp(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + ('a' - 'A'));
        if (ca != cb) return (int)(uint8_t)ca - (int)(uint8_t)cb;
    }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

void g_strcpy_s(char *dst, uint32_t maxn, const char *src) {
    uint32_t i = 0u;
    if (!dst || maxn == 0u) return;
    if (src) {
        while (src[i] && i + 1u < maxn) { dst[i] = src[i]; i++; }
    }
    dst[i] = '\0';
}

void g_strcat_s(char *dst, uint32_t maxn, const char *src) {
    uint32_t i = g_strlen(dst);
    if (!dst || !src || maxn == 0u || i >= maxn - 1u) return;
    while (*src && i + 1u < maxn) dst[i++] = *src++;
    dst[i] = '\0';
}

/* Pure C expf / logf / powf (no libm / MSVCRT dependency) */
float g_expf(float x) {
    float k_f, r, p;
    int k;
    union { float f; uint32_t u; } scale;
    if (x < -80.0f) return 0.0f;
    if (x > 80.0f)  return 1e35f;
    k_f = x * 1.4426950408889634f;
    k = (int)(k_f >= 0.0f ? (k_f + 0.5f) : (k_f - 0.5f));
    r = x - (float)k * 0.6931471805599453f;
    p = 1.0f + r * (1.0f + r * (0.5f + r * (0.16666667f + r * (0.04166667f + r * 0.00833333f))));
    scale.u = (uint32_t)(k + 127) << 23;
    return p * scale.f;
}

static float g_logf(float x) {
    union { float f; uint32_t u; } u;
    int e;
    float m, t, t2;
    if (x <= 0.0f) return -80.0f;
    u.f = x;
    e = (int)((u.u >> 23) & 0xFFu) - 127;
    u.u = (u.u & 0x007FFFFFu) | 0x3F800000u;
    m = u.f;
    if (m > 1.41421356f) { m *= 0.5f; e++; }
    t = (m - 1.0f) / (m + 1.0f);
    t2 = t * t;
    return (float)e * 0.6931471805599453f +
           2.0f * t * (1.0f + t2 * (0.33333333f + t2 * (0.2f + t2 * 0.14285714f)));
}

float g_powf(float base, float expv) {
    if (base <= 0.0f) return (expv == 0.0f) ? 1.0f : 0.0f;
    return g_expf(expv * g_logf(base));
}

void g_dbg_log(const char *s) {
    DWORD br = 0;
    uint32_t n;
    if (!s || g_glide.hDev == INVALID_HANDLE_VALUE || g_glide.hDev == NULL) return;
    n = g_strlen(s) + 1u;
    if (n > 256u) n = 256u;
    DeviceIoControl(g_glide.hDev, IOCTL_VIOGPU_DBG_LOG, (LPVOID)s, n, NULL, 0, &br, NULL);
}

/* ---- Low-Level VxD IOCTL Wrappers ---- */

static int vxd_create_res_3d(glide_ctx_t *c, uint32_t target, uint32_t fmt,
                             uint32_t bind, uint32_t w, uint32_t h,
                             uint32_t last_level, uint32_t backing_size,
                             viogpu_res_info_t *out) {
    viogpu_res_create_3d_t req;
    viogpu_ctx_res_t att;
    DWORD br = 0;
    g_memset(&req, 0, sizeof(req));
    req.target       = target;
    req.format       = fmt;
    req.bind         = bind;
    req.width        = w;
    req.height       = h;
    req.depth        = 1u;
    req.array_size   = 1u;
    req.last_level   = last_level;
    req.nr_samples   = 0u;
    req.flags        = 0u;
    req.backing_size = backing_size;
    g_memset(out, 0, sizeof(*out));
    if (!DeviceIoControl(c->hDev, IOCTL_VIOGPU_RES_CREATE_3D,
                         &req, sizeof(req), out, sizeof(*out), &br, NULL) || out->res_id == 0u) {
        return 0;
    }
    att.ctx_id = c->virgl_ctx_id;
    att.res_id = out->res_id;
    if (!DeviceIoControl(c->hDev, IOCTL_VIOGPU_CTX_ATTACH,
                         &att, sizeof(att), NULL, 0, &br, NULL)) {
        uint32_t rid = out->res_id;
        DeviceIoControl(c->hDev, IOCTL_VIOGPU_RES_UNREF, &rid, sizeof(rid), NULL, 0, &br, NULL);
        out->res_id = 0u;
        return 0;
    }
    return 1;
}

static void vxd_destroy_res_now(glide_ctx_t *c, uint32_t res_id) {
    viogpu_ctx_res_t det;
    DWORD br = 0;
    if (!res_id || c->hDev == INVALID_HANDLE_VALUE || c->hDev == NULL) return;
    det.ctx_id = c->virgl_ctx_id;
    det.res_id = res_id;
    DeviceIoControl(c->hDev, IOCTL_VIOGPU_CTX_DETACH, &det, sizeof(det), NULL, 0, &br, NULL);
    DeviceIoControl(c->hDev, IOCTL_VIOGPU_RES_UNREF, &res_id, sizeof(res_id), NULL, 0, &br, NULL);
}

static void vxd_defer_destroy_res(glide_ctx_t *c, uint32_t res_id) {
    if (!res_id) return;
    if (c->zombie_n >= GLIDE_ZOMBIE_MAX) {
        gv_cb_flush(c, 1);
        for (uint32_t i = 0u; i < c->zombie_n; i++) {
            vxd_destroy_res_now(c, c->zombies[i].res_id);
        }
        c->zombie_n = 0u;
    }
    c->zombies[c->zombie_n].res_id = res_id;
    c->zombies[c->zombie_n].epoch  = c->pres_epoch;
    c->zombie_n++;
}

static void vxd_reap_zombies(glide_ctx_t *c, int force_all) {
    uint32_t i, keep = 0u, reaped = 0u;
    if (c->zombie_n == 0u) return;
    for (i = 0u; i < c->zombie_n; i++) {
        if ((force_all || (reaped < 2u && (c->pres_epoch - c->zombies[i].epoch) >= 3u))) {
            vxd_destroy_res_now(c, c->zombies[i].res_id);
            reaped++;
            c->dbg_zombies_reaped++;
        } else {
            c->zombies[keep++] = c->zombies[i];
        }
    }
    c->zombie_n = keep;
}

/* ---- Command Buffer Helpers ---- */

static inline void cb_push(glide_ctx_t *c, uint32_t v) {
    c->cb[c->cb_dw++] = v;
}

static void cb_ensure(glide_ctx_t *c, uint32_t need_dw) {
    if (c->cb_dw + need_dw >= GLIDE_CB_MAX_DW) {
        gv_cb_flush(c, 0);
    }
}

static void cb_destroy_obj(glide_ctx_t *c, uint32_t obj_type, uint32_t handle) {
    if (!handle) return;
    cb_ensure(c, 2u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_DESTROY_OBJECT, obj_type, 1u));
    cb_push(c, handle);
}

static void cb_create_shader(glide_ctx_t *c, uint32_t handle, uint32_t type, const char *tgsi) {
    uint32_t slen = g_strlen(tgsi) + 1u;
    uint32_t text_dw = (slen + 3u) >> 2;
    uint32_t i;
    cb_ensure(c, 6u + text_dw);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SHADER, 5u + text_dw));
    cb_push(c, handle);
    cb_push(c, type);
    cb_push(c, slen);
    cb_push(c, 1024u);
    cb_push(c, 0u);
    for (i = 0u; i < text_dw; i++) {
        uint32_t w = 0u, b;
        for (b = 0u; b < 4u; b++) {
            uint32_t idx = i * 4u + b;
            if (idx < slen) w |= ((uint32_t)(uint8_t)tgsi[idx]) << (b * 8u);
        }
        cb_push(c, w);
    }
}

static void cb_inline_write_2d(glide_ctx_t *c, uint32_t res_id, uint32_t level,
                               uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                               uint32_t stride, const void *src) {
    uint32_t bytes = stride * h;
    uint32_t ndw = (bytes + 3u) >> 2;
    if (ndw + 16u >= GLIDE_CB_MAX_DW) {
        /* Split tall uploads into safe horizontal strips */
        uint32_t max_rows = ((GLIDE_CB_MAX_DW - 64u) * 4u) / (stride ? stride : 1u);
        uint32_t cur_y = 0u;
        if (max_rows == 0u) max_rows = 1u;
        while (cur_y < h) {
            uint32_t chunk = h - cur_y;
            if (chunk > max_rows) chunk = max_rows;
            cb_inline_write_2d(c, res_id, level, x, y + cur_y, w, chunk, stride,
                               (const uint8_t *)src + cur_y * stride);
            cur_y += chunk;
        }
        return;
    }
    cb_ensure(c, 12u + ndw);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw));
    cb_push(c, res_id);
    cb_push(c, level);
    cb_push(c, 0u);
    cb_push(c, stride);
    cb_push(c, 0u);
    cb_push(c, x);
    cb_push(c, y);
    cb_push(c, 0u);
    cb_push(c, w);
    cb_push(c, h);
    cb_push(c, 1u);
    if (ndw > 0u) {
        c->cb[c->cb_dw + ndw - 1u] = 0u;
        g_memcpy(&c->cb[c->cb_dw], src, bytes);
        c->cb_dw += ndw;
    }
}

static uint32_t cb_write_copy_xfer3d(uint32_t *p, uint32_t res_id, uint32_t off, uint32_t bytes) {
    p[0]  = VIRGL_CMD0(VIRGL_CCMD_COPY_TRANSFER3D, 0u, 14u);
    p[1]  = res_id;
    p[2]  = 0u;
    p[3]  = 0u;
    p[4]  = bytes;
    p[5]  = 0u;
    p[6]  = off;
    p[7]  = 0u;
    p[8]  = 0u;
    p[9]  = bytes;
    p[10] = 1u;
    p[11] = 1u;
    p[12] = res_id;
    p[13] = off;
    p[14] = VIRGL_COPY_TRANSFER3D_FLAGS_SYNCHRONIZED;
    return 15u;
}

static uint32_t cb_prepend_vb_transfers(glide_ctx_t *c, uint8_t *out_mask) {
    uint32_t s, n = 0u, prefix_dw;
    uint8_t mask = 0u;
    uint32_t *p;
    for (s = 0u; s < GLIDE_VB_RING_SLOTS; s++) {
        uint32_t lo = (s == c->vb_slot) ? c->vb_batch_start : c->vb_pend_start[s];
        uint32_t hi = (s == c->vb_slot) ? c->vb_cursor      : c->vb_pend_end[s];
        if (c->vb_backing[s] && hi > lo) {
            mask |= (uint8_t)(1u << s);
            n++;
        }
    }
    prefix_dw = n * 15u;
    p = c->cb - prefix_dw;
    for (s = 0u; s < GLIDE_VB_RING_SLOTS; s++) {
        if (mask & (1u << s)) {
            uint32_t lo = (s == c->vb_slot) ? c->vb_batch_start : c->vb_pend_start[s];
            uint32_t hi = (s == c->vb_slot) ? c->vb_cursor      : c->vb_pend_end[s];
            p += cb_write_copy_xfer3d(p, c->vb_res_id[s], lo, hi - lo);
        }
    }
    *out_mask = mask;
    return prefix_dw;
}

static void cb_commit_vb_transfers(glide_ctx_t *c, uint8_t mask) {
    uint32_t s;
    for (s = 0u; s < GLIDE_VB_RING_SLOTS; s++) {
        if (mask & (1u << s)) {
            if (s == c->vb_slot) {
                c->vb_batch_start = c->vb_cursor;
            } else {
                c->vb_pend_start[s] = 0u;
                c->vb_pend_end[s]   = 0u;
            }
            c->vb_slot_epoch[s] = c->pres_epoch;
        }
    }
}

void gv_cb_flush(glide_ctx_t *c, int sync) {
    uint8_t vb_mask = 0u;
    uint32_t prefix_dw = 0u;
    uint32_t total_dw;
    viogpu_submit_3d_t *hdr;
    DWORD br = 0;

    if (!c->virgl_ctx_id || c->hDev == INVALID_HANDLE_VALUE || c->hDev == NULL) {
        c->cb_dw = 0u;
        return;
    }

    prefix_dw = cb_prepend_vb_transfers(c, &vb_mask);
    total_dw = prefix_dw + c->cb_dw;

    if (total_dw == 0u && !sync) return;

    hdr = (viogpu_submit_3d_t *)((uint8_t *)(c->cb - prefix_dw) - sizeof(viogpu_submit_3d_t));
    hdr->ctx_id = c->virgl_ctx_id | (sync ? VIOGPU_SUBMIT_F_SYNC : 0u);
    hdr->size   = total_dw * 4u;
    DeviceIoControl(c->hDev, IOCTL_VIOGPU_SUBMIT_3D,
                    hdr, sizeof(*hdr) + hdr->size, NULL, 0, &br, NULL);

    cb_commit_vb_transfers(c, vb_mask);
    c->cb_dw = 0u;
}

static uint32_t vb_alloc(glide_ctx_t *c, uint32_t bytes, uint32_t *out_res_id) {
    uint32_t off = (c->vb_cursor + 15u) & ~15u;
    if (off + bytes > GLIDE_VB_SLOT_BYTES) {
        uint32_t next_slot = (c->vb_slot + 1u) % GLIDE_VB_RING_SLOTS;
        /* If next slot still has unsubmitted data or recent GPU epoch, drain BEFORE advancing slot */
        if (c->vb_pend_end[next_slot] > c->vb_pend_start[next_slot] ||
            (c->pres_epoch - c->vb_slot_epoch[next_slot]) < 2u) {
            c->dbg_vb_drains++;
            gv_cb_flush(c, 1);
        } else if (c->vb_cursor > c->vb_batch_start) {
            c->vb_pend_start[c->vb_slot] = c->vb_batch_start;
            c->vb_pend_end[c->vb_slot]   = c->vb_cursor;
        }
        c->vb_slot = next_slot;
        c->vb_cursor = 0u;
        c->vb_batch_start = 0u;
        off = 0u;
    }
    c->vb_cursor = off + bytes;
    *out_res_id = c->vb_res_id[c->vb_slot];
    return off;
}

/* ---- Dynamic Geometry Batch Flush ---- */

void gv_flush_batch(glide_ctx_t *c) {
    uint32_t n = c->batch_count;
    uint32_t vb_res = 0u, vb_off, bytes;
    if (n == 0u || !c->win_open) return;
    c->batch_count = 0u;

    gv_prepare_draw(c);

    bytes = n * (uint32_t)sizeof(g_gpu_vtx_t);
    vb_off = vb_alloc(c, bytes, &vb_res);
    g_memcpy(c->vb_backing[c->vb_slot] + vb_off, c->batch_verts, bytes);

    cb_ensure(c, 20u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_VERTEX_BUFFERS, 0u, 3u));
    cb_push(c, (uint32_t)sizeof(g_gpu_vtx_t));
    cb_push(c, vb_off);
    cb_push(c, vb_res);

    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u));
    cb_push(c, 0u);             /* start */
    cb_push(c, n);              /* count */
    cb_push(c, c->batch_prim);  /* mode */
    cb_push(c, 0u);             /* indexed */
    cb_push(c, 0u);             /* instance_count (0 -> 1) */
    cb_push(c, 0u);             /* index_bias */
    cb_push(c, 0u);             /* start_instance */
    cb_push(c, 0u);             /* primitive_restart */
    cb_push(c, 0u);             /* restart_index */
    cb_push(c, 0u);             /* min_index */
    cb_push(c, n - 1u);         /* max_index */
    cb_push(c, 0u);             /* cso */

    if (c->st.render_buf == G_BUFFER_FRONTBUFFER) {
        c->front_dirty = 1u;
        c->front_is_solid_clear = 0u;
    } else {
        c->back_is_solid_clear = 0u;
    }
}

void gv_emit_batch_verts(glide_ctx_t *c, uint32_t pipe_prim,
                         const g_gpu_vtx_t *verts, uint32_t count) {
    if (!c->win_open || count == 0u) return;
    if (c->batch_count > 0u &&
        (c->batch_prim != pipe_prim ||
         c->batch_count + count > GLIDE_BATCH_MAX_VERTS)) {
        gv_flush_batch(c);
    }
    if (c->batch_count == 0u) c->batch_prim = pipe_prim;
    g_memcpy(&c->batch_verts[c->batch_count], verts, count * (uint32_t)sizeof(g_gpu_vtx_t));
    c->batch_count += count;
    if (c->batch_count + 3u > GLIDE_BATCH_MAX_VERTS) {
        gv_flush_batch(c);
    }
}

/* ---- 14-Format 3dfx Texture Decoder + GPU Mipmap Cache ---- */

static inline uint8_t clamp_u8(int v) {
    if (v < 0) return 0u;
    if (v > 255) return 255u;
    return (uint8_t)v;
}

static inline uint32_t pack_bgra(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return ((uint32_t)b) | ((uint32_t)g << 8) | ((uint32_t)r << 16) | ((uint32_t)a << 24);
}

static inline int sign_ext9(int16_t v) {
    int x = (int)v & 0x1FF;
    return (x & 0x100) ? (x - 512) : x;
}

static void decode_tex_level(const glide_ctx_t *c, uint32_t tmu, uint32_t fmt,
                             const uint8_t *src, uint32_t *dst, uint32_t npix) {
    uint32_t i;
    const uint32_t *pal = c->tmu_pal[tmu];
    const g_ncc_table_t *ncc = &c->tmu_ncc[tmu][c->st.tmu[tmu].ncc_select & 1u];

    switch (fmt) {
    case G_TEXFMT_RGB_332:
        for (i = 0u; i < npix; i++) {
            uint8_t p = src[i];
            uint8_t r = (uint8_t)(((p >> 5) & 7u) * 255u / 7u);
            uint8_t g = (uint8_t)(((p >> 2) & 7u) * 255u / 7u);
            uint8_t b = (uint8_t)((p & 3u) * 85u);
            dst[i] = pack_bgra(r, g, b, 255u);
        }
        break;

    case G_TEXFMT_YIQ_422:
        for (i = 0u; i < npix; i++) {
            uint8_t p = src[i];
            int y = (int)ncc->yRGB[(p >> 4) & 0xFu];
            int ic = (p >> 2) & 0x3u;
            int qc = p & 0x3u;
            uint8_t r = clamp_u8(y + sign_ext9(ncc->iRGB[ic][0]) + sign_ext9(ncc->qRGB[qc][0]));
            uint8_t g = clamp_u8(y + sign_ext9(ncc->iRGB[ic][1]) + sign_ext9(ncc->qRGB[qc][1]));
            uint8_t b = clamp_u8(y + sign_ext9(ncc->iRGB[ic][2]) + sign_ext9(ncc->qRGB[qc][2]));
            dst[i] = pack_bgra(r, g, b, 255u);
        }
        break;

    case G_TEXFMT_ALPHA_8:
    case G_TEXFMT_INTENSITY_8:
        for (i = 0u; i < npix; i++) {
            uint8_t v = src[i];
            dst[i] = pack_bgra(v, v, v, v);
        }
        break;

    case G_TEXFMT_ALPHA_INTENSITY_44:
        for (i = 0u; i < npix; i++) {
            uint8_t p = src[i];
            uint8_t a = (uint8_t)(((p >> 4) & 0xFu) * 17u);
            uint8_t v = (uint8_t)((p & 0xFu) * 17u);
            dst[i] = pack_bgra(v, v, v, a);
        }
        break;

    case G_TEXFMT_P_8:
        for (i = 0u; i < npix; i++) {
            dst[i] = pal[src[i]];
        }
        break;

    case G_TEXFMT_ARGB_8332: {
        const uint16_t *s16 = (const uint16_t *)src;
        for (i = 0u; i < npix; i++) {
            uint16_t w = s16[i];
            uint8_t a = (uint8_t)(w >> 8);
            uint8_t r = (uint8_t)(((w >> 5) & 7u) * 255u / 7u);
            uint8_t g = (uint8_t)(((w >> 2) & 7u) * 255u / 7u);
            uint8_t b = (uint8_t)((w & 3u) * 85u);
            dst[i] = pack_bgra(r, g, b, a);
        }
        break;
    }

    case G_TEXFMT_AYIQ_8422: {
        const uint16_t *s16 = (const uint16_t *)src;
        for (i = 0u; i < npix; i++) {
            uint16_t w = s16[i];
            uint8_t a = (uint8_t)(w >> 8);
            uint8_t p = (uint8_t)(w & 0xFFu);
            int y = (int)ncc->yRGB[(p >> 4) & 0xFu];
            int ic = (p >> 2) & 0x3u;
            int qc = p & 0x3u;
            uint8_t r = clamp_u8(y + sign_ext9(ncc->iRGB[ic][0]) + sign_ext9(ncc->qRGB[qc][0]));
            uint8_t g = clamp_u8(y + sign_ext9(ncc->iRGB[ic][1]) + sign_ext9(ncc->qRGB[qc][1]));
            uint8_t b = clamp_u8(y + sign_ext9(ncc->iRGB[ic][2]) + sign_ext9(ncc->qRGB[qc][2]));
            dst[i] = pack_bgra(r, g, b, a);
        }
        break;
    }

    case G_TEXFMT_RGB_565: {
        const uint16_t *s16 = (const uint16_t *)src;
        for (i = 0u; i < npix; i++) {
            uint16_t w = s16[i];
            uint8_t r = (uint8_t)(((w >> 11) & 31u) << 3);
            uint8_t g = (uint8_t)(((w >> 5)  & 63u) << 2);
            uint8_t b = (uint8_t)((w & 31u) << 3);
            r |= (uint8_t)(r >> 5);
            g |= (uint8_t)(g >> 6);
            b |= (uint8_t)(b >> 5);
            dst[i] = pack_bgra(r, g, b, 255u);
        }
        break;
    }

    case G_TEXFMT_ARGB_1555: {
        const uint16_t *s16 = (const uint16_t *)src;
        for (i = 0u; i < npix; i++) {
            uint16_t w = s16[i];
            uint8_t a = (w & 0x8000u) ? 255u : 0u;
            uint8_t r = (uint8_t)(((w >> 10) & 31u) << 3);
            uint8_t g = (uint8_t)(((w >> 5)  & 31u) << 3);
            uint8_t b = (uint8_t)((w & 31u) << 3);
            r |= (uint8_t)(r >> 5);
            g |= (uint8_t)(g >> 5);
            b |= (uint8_t)(b >> 5);
            dst[i] = pack_bgra(r, g, b, a);
        }
        break;
    }

    case G_TEXFMT_ARGB_4444: {
        const uint16_t *s16 = (const uint16_t *)src;
        for (i = 0u; i < npix; i++) {
            uint16_t w = s16[i];
            uint8_t a = (uint8_t)(((w >> 12) & 0xFu) * 17u);
            uint8_t r = (uint8_t)(((w >> 8)  & 0xFu) * 17u);
            uint8_t g = (uint8_t)(((w >> 4)  & 0xFu) * 17u);
            uint8_t b = (uint8_t)((w & 0xFu) * 17u);
            dst[i] = pack_bgra(r, g, b, a);
        }
        break;
    }

    case G_TEXFMT_ALPHA_INTENSITY_88: {
        const uint16_t *s16 = (const uint16_t *)src;
        for (i = 0u; i < npix; i++) {
            uint16_t w = s16[i];
            uint8_t a = (uint8_t)(w >> 8);
            uint8_t v = (uint8_t)(w & 0xFFu);
            dst[i] = pack_bgra(v, v, v, a);
        }
        break;
    }

    case G_TEXFMT_AP_88: {
        const uint16_t *s16 = (const uint16_t *)src;
        for (i = 0u; i < npix; i++) {
            uint16_t w = s16[i];
            uint32_t e = pal[w & 0xFFu];
            uint8_t a = (uint8_t)(w >> 8);
            dst[i] = (e & 0x00FFFFFFu) | ((uint32_t)a << 24);
        }
        break;
    }

    case G_TEXFMT_ARGB_8888: {
        const uint32_t *s32 = (const uint32_t *)src;
        for (i = 0u; i < npix; i++) dst[i] = s32[i];
        break;
    }

    default:
        for (i = 0u; i < npix; i++) dst[i] = 0xFFFFFFFFu;
        break;
    }
}

static inline uint32_t tex_hash_bucket(uint32_t tmu, uint32_t start_addr,
                                       uint32_t fmt, uint32_t th0, uint32_t th1) {
    uint32_t h = (start_addr >> 3) * 2654435761u;
    h ^= (tmu * 0x9E3779B9u) ^ (fmt * 0x85EBCA6Bu) ^ th0 ^ (th1 * 0xC2B2AE35u);
    h ^= h >> 16;
    return h & (GLIDE_TEX_HASH_BUCKETS - 1u);
}

static void tex_hash_link(glide_ctx_t *c, int idx, uint32_t bucket) {
    c->tex_cache[idx].hash_bucket = (uint16_t)bucket;
    c->tex_cache[idx].hash_next   = c->tex_hash_head[bucket];
    c->tex_hash_head[bucket]      = (int16_t)idx;
}

static void tex_hash_unlink(glide_ctx_t *c, int idx) {
    uint32_t bucket = c->tex_cache[idx].hash_bucket;
    int16_t *pp = &c->tex_hash_head[bucket];
    while (*pp >= 0) {
        if (*pp == (int16_t)idx) {
            *pp = c->tex_cache[idx].hash_next;
            c->tex_cache[idx].hash_next = -1;
            return;
        }
        pp = &c->tex_cache[*pp].hash_next;
    }
}

static uint32_t tex_resolve_level_addr(const g_tmu_state_t *ts, int32_t lod_log2,
                                       int32_t large_lod_log2, int32_t aspect_log2,
                                       uint32_t fmt, uint32_t even_odd,
                                       uint32_t *out_fmt, uint32_t *out_eo) {
    uint32_t base = ts->start_addr;
    int32_t base_large = large_lod_log2;
    uint32_t bpp = gc_tex_format_bpp(fmt);
    int32_t l;
    uint32_t off = 0u;

    *out_fmt = fmt;
    *out_eo  = even_odd;

    if (ts->multibase_en) {
        uint32_t ridx;
        if (lod_log2 >= 8)      ridx = 3u; /* 256 */
        else if (lod_log2 == 7) ridx = 2u; /* 128 */
        else if (lod_log2 == 6) ridx = 1u; /* 64 */
        else                    ridx = 0u; /* 32_TO_1 */
        if (ts->mb_valid[ridx]) {
            base = ts->mb_addr[ridx];
            base_large = ts->mb_info[ridx].large_lod_log2;
            *out_fmt = ts->mb_info[ridx].format;
            *out_eo  = ts->mb_even_odd[ridx];
            bpp = gc_tex_format_bpp(*out_fmt);
        }
    }

    for (l = base_large; l > lod_log2; l--) {
        uint32_t lw = 1u, lh = 1u;
        int is_odd = (l & 1);
        if ((*out_eo == G_MIPMAPMASK_EVEN && is_odd) ||
            (*out_eo == G_MIPMAPMASK_ODD && !is_odd)) {
            continue;
        }
        gc_tex_level_dims(l, aspect_log2, &lw, &lh);
        off += lw * lh * bpp;
    }
    return base + off;
}

void gv_invalidate_tmu_range(glide_ctx_t *c, uint32_t tmu, uint32_t addr, uint32_t size) {
    uint32_t i;
    uint32_t end = addr + size;
    if (tmu >= GLIDE_NUM_TMUS) return;
    c->tmu_mem_gen[tmu]++;
    /* Mark overlapping GPU cache entries dirty for zero-IOCTL in-place re-upload
     * instead of destroying and recreating VirGL resources on every lightmap/dynamic update! */
    for (i = 0u; i < c->tex_cache_used; i++) {
        g_tex_cache_ent_t *e = &c->tex_cache[i];
        if (!e->used || e->tmu != (uint8_t)tmu) continue;
        if (e->is_multibase || c->st.tmu[tmu].multibase_en) {
            e->dirty = 1u;
            e->dirty_y0 = 0u;
            e->dirty_y1 = 0u;
            if (c->tmu_last_hit[tmu] == (int32_t)i) c->tmu_last_hit[tmu] = -1;
        } else if (e->start_addr < end && e->end_addr > addr) {
            if (e->levels == 1u && e->even_odd == G_MIPMAPMASK_BOTH && e->width > 0u && e->height > 0u) {
                uint32_t row_bytes = e->width * gc_tex_format_bpp(e->desc.format);
                uint32_t ov_lo = (addr > e->start_addr) ? addr : e->start_addr;
                uint32_t ov_hi = (end < e->end_addr) ? end : e->end_addr;
                uint32_t ry0 = row_bytes ? ((ov_lo - e->start_addr) / row_bytes) : 0u;
                uint32_t ry1 = row_bytes ? ((ov_hi - e->start_addr + row_bytes - 1u) / row_bytes) : e->height;
                if (ry1 > e->height) ry1 = e->height;
                if (ry0 >= e->height) { ry0 = 0u; ry1 = e->height; }
                if (!e->dirty) {
                    e->dirty_y0 = (uint16_t)ry0;
                    e->dirty_y1 = (uint16_t)ry1;
                } else if (e->dirty_y1 > e->dirty_y0) {
                    if (ry0 < e->dirty_y0) e->dirty_y0 = (uint16_t)ry0;
                    if (ry1 > e->dirty_y1) e->dirty_y1 = (uint16_t)ry1;
                }
            } else {
                e->dirty_y0 = 0u;
                e->dirty_y1 = 0u;
            }
            e->dirty = 1u;
            if (c->tmu_last_hit[tmu] == (int32_t)i) c->tmu_last_hit[tmu] = -1;
        }
    }
    c->state_dirty = 1u;
}

static void gv_upload_tex_ent(glide_ctx_t *c, uint32_t tmu, const g_tmu_state_t *ts,
                              g_tex_cache_ent_t *ent, int partial_ok) {
    static uint32_t s_decode_buf[256 * 256]; /* up to 256x256 static decode scratch */
    static uint32_t s_alt_buf[256 * 256];
    uint32_t *dyn_decode = NULL;
    uint32_t i;

    /* Fast sub-rect row upload for single-LOD partial updates (e.g. UT99 dynamic lightmaps) */
    if (partial_ok && ent->levels == 1u && !ent->is_multibase &&
        ent->even_odd == G_MIPMAPMASK_BOTH &&
        ent->dirty_y0 < ent->dirty_y1 && ent->dirty_y1 <= ent->height) {
        uint32_t y0 = ent->dirty_y0;
        uint32_t rh = ent->dirty_y1 - y0;
        uint32_t bpp = gc_tex_format_bpp(ent->desc.format);
        uint32_t row_bytes = ent->width * bpp;
        uint32_t laddr = ent->start_addr + y0 * row_bytes;
        uint32_t npix = ent->width * rh;
        uint32_t *dst_buf = s_decode_buf;
        if (npix > 256u * 256u) {
            dyn_decode = (uint32_t *)HeapAlloc(GetProcessHeap(), 0, npix * 4u);
            if (!dyn_decode) goto full_upload;
            dst_buf = dyn_decode;
        }
        if (laddr + rh * row_bytes <= GLIDE_TMU_MEM_BYTES) {
            decode_tex_level(c, tmu, ent->desc.format, c->tmu_mem[tmu] + laddr, dst_buf, npix);
        } else {
            g_memset(dst_buf, 0xFF, npix * 4u);
        }
        cb_inline_write_2d(c, ent->res_id, 0u, 0u, y0, ent->width, rh, ent->width * 4u, dst_buf);
        if (dyn_decode) HeapFree(GetProcessHeap(), 0, dyn_decode);
        ent->dirty = 0u;
        ent->dirty_y0 = 0xFFFFu;
        ent->dirty_y1 = 0u;
        return;
    }

full_upload:
    if (ent->width * ent->height > 256u * 256u) {
        dyn_decode = (uint32_t *)HeapAlloc(GetProcessHeap(), 0, ent->width * ent->height * 4u);
        if (!dyn_decode) return;
    }

    /* Decode & upload every mip level from large_lod_log2 down to small_lod_log2 */
    for (i = 0u; i < ent->levels; i++) {
        int32_t lod = ent->desc.large_lod_log2 - (int32_t)i;
        uint32_t lw = 1u, lh = 1u;
        uint32_t lfmt = ent->desc.format, leo = ent->even_odd;
        uint32_t laddr;
        uint32_t *dst_buf = dyn_decode ? dyn_decode : s_decode_buf;
        uint32_t bpp;

        gc_tex_level_dims(lod, ent->desc.aspect_log2, &lw, &lh);
        laddr = tex_resolve_level_addr(ts, lod, ent->desc.large_lod_log2, ent->desc.aspect_log2,
                                       ent->desc.format, ent->even_odd, &lfmt, &leo);
        bpp = gc_tex_format_bpp(lfmt);

        /* If an odd/even mask skips this level, downsample previous level or clamp to neighbor */
        if ((leo == G_MIPMAPMASK_EVEN && (lod & 1)) ||
            (leo == G_MIPMAPMASK_ODD && !(lod & 1))) {
            int32_t alt_lod = (lod > ent->desc.small_lod_log2) ? (lod - 1) : (lod + 1);
            if (alt_lod >= ent->desc.small_lod_log2 && alt_lod <= ent->desc.large_lod_log2) {
                uint32_t aw = 1u, ah = 1u, abpp;
                uint32_t aaddr = tex_resolve_level_addr(ts, alt_lod, ent->desc.large_lod_log2,
                                                        ent->desc.aspect_log2, ent->desc.format,
                                                        ent->even_odd, &lfmt, &leo);
                abpp = gc_tex_format_bpp(lfmt);
                gc_tex_level_dims(alt_lod, ent->desc.aspect_log2, &aw, &ah);
                if (aaddr + aw * ah * abpp <= GLIDE_TMU_MEM_BYTES && aw * ah <= 256u * 256u) {
                    uint32_t y, x;
                    decode_tex_level(c, tmu, lfmt, c->tmu_mem[tmu] + aaddr, s_alt_buf, aw * ah);
                    for (y = 0u; y < lh; y++) {
                        uint32_t sy = (y * ah) / lh;
                        for (x = 0u; x < lw; x++) {
                            uint32_t sx = (x * aw) / lw;
                            dst_buf[y * lw + x] = s_alt_buf[sy * aw + sx];
                        }
                    }
                    cb_inline_write_2d(c, ent->res_id, i, 0u, 0u, lw, lh, lw * 4u, dst_buf);
                    continue;
                }
            }
        }

        if (laddr + lw * lh * bpp <= GLIDE_TMU_MEM_BYTES) {
            decode_tex_level(c, tmu, lfmt, c->tmu_mem[tmu] + laddr, dst_buf, lw * lh);
        } else {
            g_memset(dst_buf, 0xFF, lw * lh * 4u);
        }
        cb_inline_write_2d(c, ent->res_id, i, 0u, 0u, lw, lh, lw * 4u, dst_buf);
    }

    if (dyn_decode) HeapFree(GetProcessHeap(), 0, dyn_decode);
    ent->dirty = 0u;
    ent->dirty_y0 = 0xFFFFu;
    ent->dirty_y1 = 0u;
}

static uint32_t gv_get_tmu_sview(glide_ctx_t *c, uint32_t tmu) {
    g_tmu_state_t *ts = &c->st.tmu[tmu];
    g_tex_desc_t desc = ts->info;
    uint32_t start_addr = ts->start_addr;
    uint32_t even_odd = ts->even_odd;
    uint8_t is_mb = ts->multibase_en ? 1u : 0u;
    uint32_t th0 = 0u, th1 = 0u, mb_hash = 0u;
    uint32_t bucket, total_mem, w0 = 1u, h0 = 1u, levels;
    int32_t last_idx = c->tmu_last_hit[tmu];
    int16_t cur;
    int free_idx = -1, lru_idx = 0;
    uint32_t lru_tick = 0xFFFFFFFFu;
    viogpu_res_info_t rinfo;
    g_tex_cache_ent_t *ent;

    if (!ts->valid || !c->tmu_mem[tmu]) return c->white_sview_h;

    if (is_mb) {
        int32_t min_lod = 12, max_lod = -1;
        uint32_t r;
        mb_hash = 2166136261u;
        for (r = 0u; r < 4u; r++) {
            mb_hash = (mb_hash ^ (uint32_t)ts->mb_valid[r]) * 16777619u;
            if (!ts->mb_valid[r]) continue;
            mb_hash = (mb_hash ^ ts->mb_addr[r]) * 16777619u;
            mb_hash = (mb_hash ^ ts->mb_even_odd[r]) * 16777619u;
            mb_hash = (mb_hash ^ (uint32_t)ts->mb_info[r].format) * 16777619u;
            mb_hash = (mb_hash ^ (uint32_t)ts->mb_info[r].large_lod_log2) * 16777619u;
            mb_hash = (mb_hash ^ (uint32_t)ts->mb_info[r].small_lod_log2) * 16777619u;
            if (ts->mb_info[r].large_lod_log2 > max_lod) {
                max_lod = ts->mb_info[r].large_lod_log2;
                start_addr = ts->mb_addr[r];
                even_odd   = ts->mb_even_odd[r];
                desc.aspect_log2 = ts->mb_info[r].aspect_log2;
                desc.format      = ts->mb_info[r].format;
            }
            if (ts->mb_info[r].small_lod_log2 < min_lod) {
                min_lod = ts->mb_info[r].small_lod_log2;
            }
        }
        if (max_lod >= 0) {
            desc.large_lod_log2 = max_lod;
            desc.small_lod_log2 = (min_lod <= max_lod) ? min_lod : max_lod;
        }
    }

    if (desc.large_lod_log2 < desc.small_lod_log2) {
        int32_t tmp = desc.large_lod_log2;
        desc.large_lod_log2 = desc.small_lod_log2;
        desc.small_lod_log2 = tmp;
    }
    if (desc.large_lod_log2 > 11) desc.large_lod_log2 = 11;
    if (desc.small_lod_log2 < 0)  desc.small_lod_log2 = 0;

    if (start_addr >= GLIDE_TMU_MEM_BYTES) return c->white_sview_h;

    if (desc.format == G_TEXFMT_P_8 || desc.format == G_TEXFMT_AP_88) {
        th0 = c->tmu_pal_hash0[tmu];
        th1 = c->tmu_pal_hash1[tmu];
    } else if (desc.format == G_TEXFMT_YIQ_422 || desc.format == G_TEXFMT_AYIQ_8422) {
        uint32_t nsel = ts->ncc_select & 1u;
        th0 = c->tmu_ncc_hash0[tmu][nsel];
        th1 = c->tmu_ncc_hash1[tmu][nsel];
    }

    /* Fast O(1) last-hit check (covers consecutive draws with same texture) */
    if (last_idx >= 0 && last_idx < (int32_t)GLIDE_TEX_CACHE_SIZE) {
        g_tex_cache_ent_t *e = &c->tex_cache[last_idx];
        if (e->used && !e->dirty && e->tmu == (uint8_t)tmu &&
            e->start_addr == start_addr && e->even_odd == even_odd &&
            e->desc.small_lod_log2 == desc.small_lod_log2 &&
            e->desc.large_lod_log2 == desc.large_lod_log2 &&
            e->desc.aspect_log2 == desc.aspect_log2 &&
            e->desc.format == desc.format &&
            e->table_hash0 == th0 && e->table_hash1 == th1 &&
            e->is_multibase == is_mb && e->mb_hash == mb_hash) {
            e->last_use = ++c->tick;
            return e->sview_h;
        }
    }

    /* O(1) hash-bucket lookup (zero per-draw TMU byte hashing!) */
    bucket = tex_hash_bucket(tmu, start_addr, desc.format, th0, th1);
    for (cur = c->tex_hash_head[bucket]; cur >= 0; cur = c->tex_cache[cur].hash_next) {
        g_tex_cache_ent_t *e = &c->tex_cache[cur];
        if (e->tmu == (uint8_t)tmu &&
            e->start_addr == start_addr &&
            e->even_odd == even_odd &&
            e->desc.small_lod_log2 == desc.small_lod_log2 &&
            e->desc.large_lod_log2 == desc.large_lod_log2 &&
            e->desc.aspect_log2 == desc.aspect_log2 &&
            e->desc.format == desc.format &&
            e->table_hash0 == th0 &&
            e->table_hash1 == th1 &&
            e->is_multibase == is_mb &&
            e->mb_hash == mb_hash) {
            if (e->dirty) {
                /* Reuse existing VirGL resource & sview in-place — 0 sync IOCTLs! */
                c->dbg_tex_dirty_ups++;
                gv_upload_tex_ent(c, tmu, ts, e, 1);
            }
            e->last_use = ++c->tick;
            c->tmu_last_hit[tmu] = (int32_t)cur;
            return e->sview_h;
        }
    }

    /* Cache miss: allocate new slot or evict LRU */
    total_mem = gc_tex_calc_mem(desc.small_lod_log2, desc.large_lod_log2,
                                desc.aspect_log2, desc.format, even_odd);
    if (start_addr + total_mem > GLIDE_TMU_MEM_BYTES) {
        total_mem = GLIDE_TMU_MEM_BYTES - start_addr;
    }

    gc_tex_level_dims(desc.large_lod_log2, desc.aspect_log2, &w0, &h0);
    levels = (uint32_t)(desc.large_lod_log2 - desc.small_lod_log2) + 1u;
    if (levels == 0u) levels = 1u;

    if (!vxd_create_res_3d(c, VIRGL_PIPE_TEXTURE_2D, PIPE_FORMAT_B8G8R8A8_UNORM,
                           VIRGL_BIND_SAMPLER_VIEW, w0, h0, levels - 1u, 0u, &rinfo)) {
        return c->white_sview_h;
    }
    c->dbg_tex_creates++;

    if (c->tex_cache_used < GLIDE_TEX_CACHE_SIZE) {
        free_idx = (int)(c->tex_cache_used++);
    } else {
        uint32_t i;
        for (i = 0u; i < GLIDE_TEX_CACHE_SIZE; i++) {
            g_tex_cache_ent_t *e = &c->tex_cache[i];
            if (!e->used) { free_idx = (int)i; break; }
            if (e->last_use < lru_tick) {
                lru_tick = e->last_use;
                lru_idx = (int)i;
            }
        }
        if (free_idx < 0) {
            ent = &c->tex_cache[lru_idx];
            tex_hash_unlink(c, lru_idx);
            if (c->tmu_last_hit[ent->tmu] == lru_idx) c->tmu_last_hit[ent->tmu] = -1;
            if (c->bound_sview[ent->tmu] == ent->sview_h) c->bound_sview[ent->tmu] = 0u;
            cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_VIEW, ent->sview_h);
            vxd_defer_destroy_res(c, ent->res_id);
            ent->used = 0u;
            free_idx = lru_idx;
        }
    }

    ent = &c->tex_cache[free_idx];
    ent->used         = 1u;
    ent->tmu          = (uint8_t)tmu;
    ent->dirty        = 0u;
    ent->is_multibase = is_mb;
    ent->start_addr   = start_addr;
    ent->end_addr     = start_addr + total_mem;
    ent->even_odd     = even_odd;
    ent->desc         = desc;
    ent->table_hash0  = th0;
    ent->table_hash1  = th1;
    ent->mb_hash      = mb_hash;
    ent->last_use     = ++c->tick;
    ent->res_id       = rinfo.res_id;
    ent->width        = w0;
    ent->height       = h0;
    ent->levels       = levels;
    ent->dirty_y0     = 0xFFFFu;
    ent->dirty_y1     = 0u;
    ent->sview_h      = c->next_handle++;

    gv_upload_tex_ent(c, tmu, ts, ent, 0);

    cb_ensure(c, 7u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_VIEW, 6u));
    cb_push(c, ent->sview_h);
    cb_push(c, ent->res_id);
    cb_push(c, PIPE_FORMAT_B8G8R8A8_UNORM | (VIRGL_PIPE_TEXTURE_2D << 24));
    cb_push(c, 0u);                        /* DWORD 4: TEXTURE_LAYER (first_layer=0, last_layer=0) */
    cb_push(c, ((levels - 1u) << 8) | 0u); /* DWORD 5: TEXTURE_LEVEL (first_level=0, last_level=levels-1) */
    cb_push(c, PIPE_SWIZZLE_X | (PIPE_SWIZZLE_Y << 3) |
               (PIPE_SWIZZLE_Z << 6) | (PIPE_SWIZZLE_W << 9));

    tex_hash_link(c, free_idx, bucket);
    c->tmu_last_hit[tmu] = free_idx;
    return ent->sview_h;
}

/* ---- Procedural TGSI Fragment Shader Generator ---- */

typedef struct tgsi_buf {
    char *p;
    uint32_t len;
    uint32_t cap;
} tgsi_buf_t;

static void tb_puts(tgsi_buf_t *tb, const char *s) {
    while (*s && tb->len + 1u < tb->cap) tb->p[tb->len++] = *s++;
    tb->p[tb->len] = '\0';
}

/* Emit a Glide combine stage:
 *   local_reg / other_reg are TGSI regs (e.g. "TEMP[0]", "IN[0]", "CONST[0][0]")
 *   tex_reg is the TMU output reg (or local_reg inside TMU combine)
 *   is_alpha: 0 for RGB (.xyz), 1 for Alpha (.w)
 *   Uses TEMP[5] as factor scratch, writes result into dst_reg (.xyz or .w) */
static void emit_combine_stage(tgsi_buf_t *tb, const char *dst_reg,
                               uint32_t func, uint32_t factor, uint8_t invert,
                               const char *local_rgb, const char *local_a,
                               const char *other_rgb, const char *other_a,
                               const char *tex_rgb, const char *tex_a,
                               int is_alpha, int is_tmu) {
    const char *wm = is_alpha ? ".w" : ".xyz";
    const char *loc = is_alpha ? local_a : local_rgb;
    const char *oth = is_alpha ? other_a : other_rgb;

    if (func == G_COMBINE_FUNC_ZERO) {
        tb_puts(tb, "MOV "); tb_puts(tb, dst_reg); tb_puts(tb, wm);
        tb_puts(tb, ", IMM[0].xxxx\n");
    } else if (func == G_COMBINE_FUNC_LOCAL) {
        tb_puts(tb, "MOV "); tb_puts(tb, dst_reg); tb_puts(tb, wm);
        tb_puts(tb, ", "); tb_puts(tb, loc); tb_puts(tb, "\n");
    } else if (func == G_COMBINE_FUNC_LOCAL_ALPHA) {
        tb_puts(tb, "MOV "); tb_puts(tb, dst_reg); tb_puts(tb, wm);
        tb_puts(tb, ", "); tb_puts(tb, local_a); tb_puts(tb, "\n");
    } else {
        /* Compute combine factor into TEMP[5] */
        switch (factor) {
        case G_COMBINE_FACTOR_ZERO:
            tb_puts(tb, "MOV TEMP[5], IMM[0].xxxx\n");
            break;
        case G_COMBINE_FACTOR_ONE:
            tb_puts(tb, "MOV TEMP[5], IMM[0].yyyy\n");
            break;
        case G_COMBINE_FACTOR_LOCAL:
            tb_puts(tb, "MOV TEMP[5], "); tb_puts(tb, loc); tb_puts(tb, "\n");
            break;
        case G_COMBINE_FACTOR_ONE_MINUS_LOCAL:
            tb_puts(tb, "SUB TEMP[5], IMM[0].yyyy, "); tb_puts(tb, loc); tb_puts(tb, "\n");
            break;
        case G_COMBINE_FACTOR_OTHER_ALPHA:
            tb_puts(tb, "MOV TEMP[5], "); tb_puts(tb, other_a); tb_puts(tb, "\n");
            break;
        case G_COMBINE_FACTOR_ONE_MINUS_OTHER_ALPHA:
            tb_puts(tb, "SUB TEMP[5], IMM[0].yyyy, "); tb_puts(tb, other_a); tb_puts(tb, "\n");
            break;
        case G_COMBINE_FACTOR_LOCAL_ALPHA:
            tb_puts(tb, "MOV TEMP[5], "); tb_puts(tb, local_a); tb_puts(tb, "\n");
            break;
        case G_COMBINE_FACTOR_ONE_MINUS_LOCAL_ALPHA:
            tb_puts(tb, "SUB TEMP[5], IMM[0].yyyy, "); tb_puts(tb, local_a); tb_puts(tb, "\n");
            break;
        case G_COMBINE_FACTOR_TEXTURE_ALPHA:
            if (is_tmu) {
                /* Detail factor: use CONST[0][3].w (detail_max) */
                tb_puts(tb, "MOV TEMP[5], CONST[0][3].wwww\n");
            } else {
                tb_puts(tb, "MOV TEMP[5], "); tb_puts(tb, tex_a); tb_puts(tb, "\n");
            }
            break;
        case G_COMBINE_FACTOR_ONE_MINUS_TEXTURE_ALPHA:
            if (is_tmu) {
                tb_puts(tb, "SUB TEMP[5], IMM[0].yyyy, CONST[0][3].wwww\n");
            } else {
                tb_puts(tb, "SUB TEMP[5], IMM[0].yyyy, "); tb_puts(tb, tex_a); tb_puts(tb, "\n");
            }
            break;
        case G_COMBINE_FACTOR_TEXTURE_RGB:
            if (is_tmu) {
                /* LOD fraction approximation (0.5 for smooth trilinear blend) */
                tb_puts(tb, "MOV TEMP[5], IMM[0].zzzz\n");
            } else {
                tb_puts(tb, "MOV TEMP[5], "); tb_puts(tb, is_alpha ? tex_a : tex_rgb); tb_puts(tb, "\n");
            }
            break;
        case G_COMBINE_FACTOR_ONE_MINUS_LOD_FRACTION:
            tb_puts(tb, "MOV TEMP[5], IMM[0].zzzz\n");
            break;
        default:
            tb_puts(tb, "MOV TEMP[5], IMM[0].yyyy\n");
            break;
        }

        switch (func) {
        case G_COMBINE_FUNC_SCALE_OTHER:
            tb_puts(tb, "MUL_SAT "); tb_puts(tb, dst_reg); tb_puts(tb, wm);
            tb_puts(tb, ", "); tb_puts(tb, oth); tb_puts(tb, ", TEMP[5]\n");
            break;
        case G_COMBINE_FUNC_SCALE_OTHER_ADD_LOCAL:
            tb_puts(tb, "MAD_SAT "); tb_puts(tb, dst_reg); tb_puts(tb, wm);
            tb_puts(tb, ", "); tb_puts(tb, oth); tb_puts(tb, ", TEMP[5], ");
            tb_puts(tb, loc); tb_puts(tb, "\n");
            break;
        case G_COMBINE_FUNC_SCALE_OTHER_ADD_LOCAL_ALPHA:
            tb_puts(tb, "MAD_SAT "); tb_puts(tb, dst_reg); tb_puts(tb, wm);
            tb_puts(tb, ", "); tb_puts(tb, oth); tb_puts(tb, ", TEMP[5], ");
            tb_puts(tb, local_a); tb_puts(tb, "\n");
            break;
        case G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL:
            tb_puts(tb, "SUB TEMP[6], "); tb_puts(tb, oth); tb_puts(tb, ", ");
            tb_puts(tb, loc); tb_puts(tb, "\n");
            tb_puts(tb, "MUL_SAT "); tb_puts(tb, dst_reg); tb_puts(tb, wm);
            tb_puts(tb, ", TEMP[6], TEMP[5]\n");
            break;
        case G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL_ADD_LOCAL:
            tb_puts(tb, "SUB TEMP[6], "); tb_puts(tb, oth); tb_puts(tb, ", ");
            tb_puts(tb, loc); tb_puts(tb, "\n");
            tb_puts(tb, "MAD_SAT "); tb_puts(tb, dst_reg); tb_puts(tb, wm);
            tb_puts(tb, ", TEMP[6], TEMP[5], "); tb_puts(tb, loc); tb_puts(tb, "\n");
            break;
        case G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL_ADD_LOCAL_ALPHA:
            tb_puts(tb, "SUB TEMP[6], "); tb_puts(tb, oth); tb_puts(tb, ", ");
            tb_puts(tb, loc); tb_puts(tb, "\n");
            tb_puts(tb, "MAD_SAT "); tb_puts(tb, dst_reg); tb_puts(tb, wm);
            tb_puts(tb, ", TEMP[6], TEMP[5], "); tb_puts(tb, local_a); tb_puts(tb, "\n");
            break;
        case G_COMBINE_FUNC_SCALE_MINUS_LOCAL_ADD_LOCAL:
            /* (-local) * factor + local = local * (1 - factor) */
            tb_puts(tb, "SUB TEMP[6], IMM[0].yyyy, TEMP[5]\n");
            tb_puts(tb, "MUL_SAT "); tb_puts(tb, dst_reg); tb_puts(tb, wm);
            tb_puts(tb, ", "); tb_puts(tb, loc); tb_puts(tb, ", TEMP[6]\n");
            break;
        case G_COMBINE_FUNC_SCALE_MINUS_LOCAL_ADD_LOCAL_ALPHA:
            tb_puts(tb, "MUL TEMP[6], "); tb_puts(tb, loc); tb_puts(tb, ", TEMP[5]\n");
            tb_puts(tb, "SUB_SAT "); tb_puts(tb, dst_reg); tb_puts(tb, wm);
            tb_puts(tb, ", "); tb_puts(tb, local_a); tb_puts(tb, ", TEMP[6]\n");
            break;
        default:
            tb_puts(tb, "MOV "); tb_puts(tb, dst_reg); tb_puts(tb, wm);
            tb_puts(tb, ", "); tb_puts(tb, loc); tb_puts(tb, "\n");
            break;
        }
    }

    if (invert) {
        tb_puts(tb, "SUB_SAT "); tb_puts(tb, dst_reg); tb_puts(tb, wm);
        tb_puts(tb, ", IMM[0].yyyy, "); tb_puts(tb, dst_reg); tb_puts(tb, "\n");
    }
}

static void build_fs_key(const glide_ctx_t *c, g_fs_key_t *k, int *need_tmu0, int *need_tmu1) {
    const g_render_state_t *s = &c->st;
    int cc_uses_tex = (s->cc_other == G_COMBINE_OTHER_TEXTURE ||
                       s->cc_factor == G_COMBINE_FACTOR_TEXTURE_ALPHA ||
                       s->cc_factor == G_COMBINE_FACTOR_TEXTURE_RGB ||
                       s->cc_factor == G_COMBINE_FACTOR_ONE_MINUS_TEXTURE_ALPHA);
    int ac_uses_tex = (s->ac_other == G_COMBINE_OTHER_TEXTURE ||
                       s->ac_factor == G_COMBINE_FACTOR_TEXTURE_ALPHA ||
                       s->ac_factor == G_COMBINE_FACTOR_ONE_MINUS_TEXTURE_ALPHA);
    int t0_en = (cc_uses_tex || ac_uses_tex) &&
                (s->tmu[0].rgb_func != G_COMBINE_FUNC_ZERO || s->tmu[0].alpha_func != G_COMBINE_FUNC_ZERO ||
                 s->tmu[0].rgb_invert || s->tmu[0].alpha_invert);
    int t0_uses_other = (s->tmu[0].rgb_func >= G_COMBINE_FUNC_SCALE_OTHER &&
                         s->tmu[0].rgb_func <= G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL_ADD_LOCAL_ALPHA) ||
                        (s->tmu[0].alpha_func >= G_COMBINE_FUNC_SCALE_OTHER &&
                         s->tmu[0].alpha_func <= G_COMBINE_FUNC_SCALE_OTHER_MINUS_LOCAL_ADD_LOCAL_ALPHA) ||
                        (s->tmu[0].rgb_factor == G_COMBINE_FACTOR_OTHER_ALPHA ||
                         s->tmu[0].rgb_factor == G_COMBINE_FACTOR_ONE_MINUS_OTHER_ALPHA) ||
                        (s->tmu[0].alpha_factor == G_COMBINE_FACTOR_OTHER_ALPHA ||
                         s->tmu[0].alpha_factor == G_COMBINE_FACTOR_ONE_MINUS_OTHER_ALPHA);
    int t1_en = t0_en && t0_uses_other && s->tmu[1].valid &&
                (s->tmu[1].rgb_func != G_COMBINE_FUNC_ZERO || s->tmu[1].alpha_func != G_COMBINE_FUNC_ZERO ||
                 s->tmu[1].rgb_invert || s->tmu[1].alpha_invert);
    uint32_t wbuf_mode = 0u;
    if (s->depth_mode == G_DEPTH_WBUFFER)      wbuf_mode = 1u;
    else if (s->depth_mode == G_DEPTH_WBUFFER_BIAS) wbuf_mode = 2u;

    *need_tmu0 = t0_en;
    *need_tmu1 = t1_en;

    k->w0 = (s->cc_func & 0x1Fu) |
            ((s->cc_factor & 0xFu) << 5) |
            ((s->cc_local & 0x3u) << 9) |
            ((s->cc_other & 0x3u) << 11) |
            ((uint32_t)(s->cc_invert & 1u) << 13) |
            ((s->ac_func & 0x1Fu) << 14) |
            ((s->ac_factor & 0xFu) << 19) |
            ((s->ac_local & 0x3u) << 23) |
            ((s->ac_other & 0x3u) << 25) |
            ((uint32_t)(s->ac_invert & 1u) << 27) |
            ((uint32_t)(s->alpha_controls_itrgb & 1u) << 28) |
            ((uint32_t)(s->delta0_mode & 1u) << 29);

    k->w1 = t0_en ? ((s->tmu[0].rgb_func & 0x1Fu) |
                     ((s->tmu[0].rgb_factor & 0xFu) << 5) |
                     ((s->tmu[0].alpha_func & 0x1Fu) << 9) |
                     ((s->tmu[0].alpha_factor & 0xFu) << 14) |
                     ((uint32_t)(s->tmu[0].rgb_invert & 1u) << 18) |
                     ((uint32_t)(s->tmu[0].alpha_invert & 1u) << 19) |
                     ((uint32_t)(s->tmu[0].tex_chroma_en & 1u) << 20) |
                     (1u << 21)) : 0u;

    k->w2 = t1_en ? ((s->tmu[1].rgb_func & 0x1Fu) |
                     ((s->tmu[1].rgb_factor & 0xFu) << 5) |
                     ((s->tmu[1].alpha_func & 0x1Fu) << 9) |
                     ((s->tmu[1].alpha_factor & 0xFu) << 14) |
                     ((uint32_t)(s->tmu[1].rgb_invert & 1u) << 18) |
                     ((uint32_t)(s->tmu[1].alpha_invert & 1u) << 19) |
                     (1u << 21)) : 0u;

    k->w3 = (s->fog_mode & 0x30Fu) |
            ((uint32_t)((s->chroma_en || s->chroma_range_en) ? 1u : 0u) << 10) |
            ((wbuf_mode & 0x3u) << 11) |
            ((s->blend_rgb_df == G_BLEND_ALPHA_SATURATE) ? (1u << 13) : 0u);
}

static uint32_t gv_get_fs(glide_ctx_t *c, int *need_tmu0, int *need_tmu1) {
    static char s_tgsi[8192];
    g_fs_key_t key;
    uint32_t i, lru_tick = 0xFFFFFFFFu;
    int free_idx = -1, lru_idx = 0;
    tgsi_buf_t tb;
    const g_render_state_t *s = &c->st;
    uint32_t fog_base = s->fog_mode & 0xFFu;
    int uses_fog_tbl = (fog_base == G_FOG_WITH_TABLE_W || fog_base == G_FOG_WITH_TABLE_FOGCOORD);
    int uses_wbuf = (s->depth_mode == G_DEPTH_WBUFFER || s->depth_mode == G_DEPTH_WBUFFER_BIAS);
    int uses_dual_src = (s->blend_rgb_df == G_BLEND_ALPHA_SATURATE);
    int chroma_active = (s->chroma_en || s->chroma_range_en);
    const char *cc_loc_rgb, *cc_loc_a, *cc_oth_rgb, *cc_oth_a;
    const char *ac_loc_a, *ac_oth_a;

    build_fs_key(c, &key, need_tmu0, need_tmu1);

    if (c->fs_last_hit >= 0 && c->fs_last_hit < (int32_t)GLIDE_FS_CACHE_SIZE) {
        g_fs_cache_ent_t *e = &c->fs_cache[c->fs_last_hit];
        if (e->used && e->key.w0 == key.w0 && e->key.w1 == key.w1 &&
            e->key.w2 == key.w2 && e->key.w3 == key.w3) {
            e->last_use = ++c->tick;
            return e->handle;
        }
    }

    for (i = 0u; i < GLIDE_FS_CACHE_SIZE; i++) {
        g_fs_cache_ent_t *e = &c->fs_cache[i];
        if (!e->used) {
            if (free_idx < 0) free_idx = (int)i;
            continue;
        }
        if (e->key.w0 == key.w0 && e->key.w1 == key.w1 &&
            e->key.w2 == key.w2 && e->key.w3 == key.w3) {
            e->last_use = ++c->tick;
            c->fs_last_hit = (int32_t)i;
            return e->handle;
        }
        if (e->last_use < lru_tick) {
            lru_tick = e->last_use;
            lru_idx = (int)i;
        }
    }

    if (free_idx < 0) {
        g_fs_cache_ent_t *e = &c->fs_cache[lru_idx];
        if (c->bound_fs == e->handle) c->bound_fs = 0u;
        cb_destroy_obj(c, VIRGL_OBJECT_SHADER, e->handle);
        e->used = 0u;
        free_idx = lru_idx;
    }

    tb.p = s_tgsi;
    tb.len = 0u;
    tb.cap = sizeof(s_tgsi);
    s_tgsi[0] = '\0';

    tb_puts(&tb, "FRAG\n");
    tb_puts(&tb, "DCL IN[0], COLOR[0], LINEAR\n");
    tb_puts(&tb, "DCL IN[1], GENERIC[0], LINEAR\n");
    tb_puts(&tb, "DCL IN[2], GENERIC[1], LINEAR\n");
    tb_puts(&tb, "DCL IN[3], GENERIC[2], LINEAR\n");
    tb_puts(&tb, "DCL OUT[0], COLOR[0]\n");
    if (uses_dual_src) {
        tb_puts(&tb, "DCL OUT[1], COLOR[1]\n");
        if (uses_wbuf) tb_puts(&tb, "DCL OUT[2], POSITION\n");
    } else if (uses_wbuf) {
        tb_puts(&tb, "DCL OUT[1], POSITION\n");
    }
    if (*need_tmu0) {
        tb_puts(&tb, "DCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n");
    }
    if (*need_tmu1) {
        tb_puts(&tb, "DCL SAMP[1]\nDCL SVIEW[1], 2D, FLOAT\n");
    }
    if (uses_fog_tbl) {
        tb_puts(&tb, "DCL SAMP[2]\nDCL SVIEW[2], 2D, FLOAT\n");
    }
    tb_puts(&tb, "DCL CONST[0][0..5]\n");
    tb_puts(&tb, "DCL TEMP[0..8]\n");
    /* IMM[0] = { 0.0, 1.0, 0.5, 1e-6 }
     * IMM[1] = { 65536.0, 0.0625, 4.0, 0.015625 }
     * IMM[2] = { 0.006, 0.0078125, -1.0, 8.0 } */
    tb_puts(&tb, "IMM[0] FLT32 { 0.0, 1.0, 0.5, 0.000001 }\n");
    tb_puts(&tb, "IMM[1] FLT32 { 65536.0, 0.0625, 4.0, 0.015625 }\n");
    tb_puts(&tb, "IMM[2] FLT32 { 0.006, 0.0078125, -1.0, 8.0 }\n");

    /* TEMP[0] = TMU0 output (default 0,0,0,0 when ZERO), TEMP[1] = TMU1 output (default 0,0,0,0) */
    tb_puts(&tb, "MOV TEMP[0], IMM[0].xxxx\n");
    tb_puts(&tb, "MOV TEMP[1], IMM[0].xxxx\n");

    /* Stage 1: TMU1 sampling & combine */
    if (*need_tmu1) {
        tb_puts(&tb, "MAX TEMP[7].x, IN[2].zzzz, IMM[0].wwww\n");
        tb_puts(&tb, "RCP TEMP[7].x, TEMP[7].xxxx\n");
        tb_puts(&tb, "MUL TEMP[7].xy, IN[2].xyyy, TEMP[7].xxxx\n");
        tb_puts(&tb, "MOV TEMP[7].zw, IMM[0].xxxy\n");
        tb_puts(&tb, "TEX TEMP[2], TEMP[7], SAMP[1], 2D\n");
        emit_combine_stage(&tb, "TEMP[1]", s->tmu[1].rgb_func, s->tmu[1].rgb_factor,
                           s->tmu[1].rgb_invert,
                           "TEMP[2]", "TEMP[2].wwww",
                           "IMM[0].xxxx", "IMM[0].xxxx",
                           "TEMP[2]", "TEMP[2].wwww", 0, 1);
        emit_combine_stage(&tb, "TEMP[1]", s->tmu[1].alpha_func, s->tmu[1].alpha_factor,
                           s->tmu[1].alpha_invert,
                           "TEMP[2]", "TEMP[2].wwww",
                           "IMM[0].xxxx", "IMM[0].xxxx",
                           "TEMP[2]", "TEMP[2].wwww", 1, 1);
    }

    /* Stage 2: TMU0 sampling, tex-chromarange, & combine */
    if (*need_tmu0) {
        tb_puts(&tb, "MAX TEMP[7].x, IN[1].zzzz, IMM[0].wwww\n");
        tb_puts(&tb, "RCP TEMP[7].x, TEMP[7].xxxx\n");
        tb_puts(&tb, "MUL TEMP[7].xy, IN[1].xyyy, TEMP[7].xxxx\n");
        tb_puts(&tb, "MOV TEMP[7].zw, IMM[0].xxxy\n");
        tb_puts(&tb, "TEX TEMP[2], TEMP[7], SAMP[0], 2D\n");

        if (s->tmu[0].tex_chroma_en) {
            tb_puts(&tb, "SUB TEMP[6].xyz, TEMP[2].xyzz, CONST[0][4].xyzz\n");
            tb_puts(&tb, "ADD TEMP[6].xyz, TEMP[6].xyzz, IMM[2].xxxx\n");
            tb_puts(&tb, "SUB TEMP[7].xyz, CONST[0][5].xyzz, TEMP[2].xyzz\n");
            tb_puts(&tb, "ADD TEMP[7].xyz, TEMP[7].xyzz, IMM[2].xxxx\n");
            tb_puts(&tb, "MIN TEMP[6].xyz, TEMP[6].xyzz, TEMP[7].xyzz\n");
            tb_puts(&tb, "MIN TEMP[6].x, TEMP[6].xxxx, TEMP[6].yyyy\n");
            tb_puts(&tb, "MIN TEMP[6].x, TEMP[6].xxxx, TEMP[6].zzzz\n");
            tb_puts(&tb, "MUL TEMP[6].x, TEMP[6].xxxx, IMM[2].zzzz\n");
            tb_puts(&tb, "KILL_IF TEMP[6].xxxx\n");
        }

        emit_combine_stage(&tb, "TEMP[0]", s->tmu[0].rgb_func, s->tmu[0].rgb_factor,
                           s->tmu[0].rgb_invert,
                           "TEMP[2]", "TEMP[2].wwww",
                           "TEMP[1]", "TEMP[1].wwww",
                           "TEMP[2]", "TEMP[2].wwww", 0, 1);
        emit_combine_stage(&tb, "TEMP[0]", s->tmu[0].alpha_func, s->tmu[0].alpha_factor,
                           s->tmu[0].alpha_invert,
                           "TEMP[2]", "TEMP[2].wwww",
                           "TEMP[1]", "TEMP[1].wwww",
                           "TEMP[2]", "TEMP[2].wwww", 1, 1);
    }

    /* Stage 3: Alpha Combine (into TEMP[3].w) first so Color Combine can reference local_alpha! */
    if (s->ac_local == G_COMBINE_LOCAL_ITERATED)      ac_loc_a = "IN[0].wwww";
    else if (s->ac_local == G_COMBINE_LOCAL_DEPTH)    ac_loc_a = "IN[2].wwww";
    else                                               ac_loc_a = "CONST[0][0].wwww";

    if (s->ac_other == G_COMBINE_OTHER_ITERATED)      ac_oth_a = "IN[0].wwww";
    else if (s->ac_other == G_COMBINE_OTHER_TEXTURE)  ac_oth_a = "TEMP[0].wwww";
    else                                               ac_oth_a = "CONST[0][0].wwww";

    tb_puts(&tb, "MOV TEMP[3], IMM[0].xxxy\n");
    emit_combine_stage(&tb, "TEMP[3]", s->ac_func, s->ac_factor, s->ac_invert,
                       ac_loc_a, ac_loc_a, ac_oth_a, ac_oth_a,
                       "TEMP[0]", "TEMP[0].wwww", 1, 0);

    /* Stage 4: Color Combine (into TEMP[3].xyz) */
    if (s->cc_local == G_COMBINE_LOCAL_ITERATED) {
        cc_loc_rgb = s->alpha_controls_itrgb ? "IN[0].wwww" : "IN[0]";
    } else if (s->cc_local == G_COMBINE_LOCAL_DEPTH) {
        cc_loc_rgb = "IN[2].wwww";
    } else {
        cc_loc_rgb = "CONST[0][0]";
    }
    /* Local alpha inside CCU reads ACU local (SST_ALOCALSELECT = ac_loc_a) */
    cc_loc_a = ac_loc_a;

    if (s->cc_other == G_COMBINE_OTHER_ITERATED) {
        cc_oth_rgb = "IN[0]";
        cc_oth_a   = "IN[0].wwww";
    } else if (s->cc_other == G_COMBINE_OTHER_TEXTURE) {
        cc_oth_rgb = "TEMP[0]";
        cc_oth_a   = "TEMP[0].wwww";
    } else {
        cc_oth_rgb = "CONST[0][0]";
        cc_oth_a   = "CONST[0][0].wwww";
    }

    emit_combine_stage(&tb, "TEMP[3]", s->cc_func, s->cc_factor, s->cc_invert,
                       cc_loc_rgb, cc_loc_a, cc_oth_rgb, cc_oth_a,
                       "TEMP[0]", "TEMP[0].wwww", 0, 0);

    /* Stage 5: Chromakey / Chromarange (pre-fog, exact RGB match within eps=0.006) */
    if (chroma_active) {
        tb_puts(&tb, "SUB TEMP[6].xyz, TEMP[3].xyzz, CONST[0][2].xyzz\n");
        tb_puts(&tb, "ADD TEMP[6].xyz, TEMP[6].xyzz, IMM[2].xxxx\n");
        tb_puts(&tb, "SUB TEMP[7].xyz, CONST[0][3].xyzz, TEMP[3].xyzz\n");
        tb_puts(&tb, "ADD TEMP[7].xyz, TEMP[7].xyzz, IMM[2].xxxx\n");
        tb_puts(&tb, "MIN TEMP[6].xyz, TEMP[6].xyzz, TEMP[7].xyzz\n");
        tb_puts(&tb, "MIN TEMP[6].x, TEMP[6].xxxx, TEMP[6].yyyy\n");
        tb_puts(&tb, "MIN TEMP[6].x, TEMP[6].xxxx, TEMP[6].zzzz\n");
        tb_puts(&tb, "MUL TEMP[6].x, TEMP[6].xxxx, IMM[2].zzzz\n");
        tb_puts(&tb, "KILL_IF TEMP[6].xxxx\n");
    }

    /* Emit dual-source pre-fog color into OUT[1] when GR_BLEND_PREFOG_COLOR is active */
    if (uses_dual_src) {
        tb_puts(&tb, "MOV_SAT OUT[1], TEMP[3]\n");
    }

    /* Stage 6: Fog */
    if (fog_base != G_FOG_DISABLE) {
        if (fog_base == G_FOG_WITH_ITERATED_ALPHA) {
            tb_puts(&tb, "MOV_SAT TEMP[4].x, IN[0].wwww\n");
        } else if (fog_base == G_FOG_WITH_ITERATED_Z) {
            tb_puts(&tb, "MOV_SAT TEMP[4].x, IN[2].wwww\n");
        } else {
            /* Exact inverse of official 3dfx W(4k+m) = 2^(k+3) / (8 - m):
             *   k = floor(log2(W)), m = 8 * (1 - 2^k / W), idx = 4*k + m in [0..64] */
            tb_puts(&tb, "MAX TEMP[7].x, IN[1].wwww, IMM[0].wwww\n");
            tb_puts(&tb, "RCP TEMP[7].x, TEMP[7].xxxx\n");
            tb_puts(&tb, "MAX TEMP[7].x, TEMP[7].xxxx, IMM[0].yyyy\n");
            tb_puts(&tb, "MIN TEMP[7].x, TEMP[7].xxxx, IMM[1].xxxx\n");
            tb_puts(&tb, "LG2 TEMP[7].y, TEMP[7].xxxx\n");
            tb_puts(&tb, "FLR TEMP[7].z, TEMP[7].yyyy\n");
            tb_puts(&tb, "SUB TEMP[7].w, TEMP[7].zzzz, TEMP[7].yyyy\n");
            tb_puts(&tb, "EX2 TEMP[7].w, TEMP[7].wwww\n");
            tb_puts(&tb, "SUB TEMP[7].w, IMM[0].yyyy, TEMP[7].wwww\n");
            tb_puts(&tb, "MUL TEMP[7].w, TEMP[7].wwww, IMM[2].wwww\n");
            tb_puts(&tb, "MAD TEMP[7].z, TEMP[7].zzzz, IMM[1].zzzz, TEMP[7].wwww\n"); /* idx in [0..64] */
            tb_puts(&tb, "MAD TEMP[7].x, TEMP[7].zzzz, IMM[1].wwww, IMM[2].yyyy\n"); /* (idx+0.5)/64 */
            tb_puts(&tb, "MOV TEMP[7].yzw, IMM[0].zzzy\n");
            tb_puts(&tb, "TEX TEMP[4], TEMP[7], SAMP[2], 2D\n");
        }

        if (s->fog_mode & G_FOG_ADD2) {
            /* Multi-pass pass 1 / additive: color * (1 - fog) */
            tb_puts(&tb, "SUB TEMP[4].y, IMM[0].yyyy, TEMP[4].xxxx\n");
            tb_puts(&tb, "MUL_SAT TEMP[3].xyz, TEMP[3].xyzz, TEMP[4].yyyy\n");
        } else if (s->fog_mode & G_FOG_MULT2) {
            /* Multi-pass multiplicative pass 2: fogColor * fog (paired with OUT[1] PREFOG_COLOR) */
            tb_puts(&tb, "MUL_SAT TEMP[3].xyz, CONST[0][1].xyzz, TEMP[4].xxxx\n");
        } else {
            /* Standard fog: LRP(fog, fogColor, color) */
            tb_puts(&tb, "LRP TEMP[3].xyz, TEMP[4].xxxx, CONST[0][1].xyzz, TEMP[3].xyzz\n");
        }
    }

    tb_puts(&tb, "MOV_SAT OUT[0], TEMP[3]\n");

    /* Stage 7: W-buffer per-pixel depth output (reads dedicated IN[3].x oow!) */
    if (uses_wbuf) {
        const char *pos_out = uses_dual_src ? "OUT[2].z" : "OUT[1].z";
        if (s->depth_mode == G_DEPTH_WBUFFER_BIAS) {
            tb_puts(&tb, "MOV_SAT "); tb_puts(&tb, pos_out); tb_puts(&tb, ", CONST[0][4].wwww\n");
        } else {
            tb_puts(&tb, "MAX TEMP[8].x, IN[3].xxxx, IMM[0].wwww\n");
            tb_puts(&tb, "RCP TEMP[8].x, TEMP[8].xxxx\n");
            tb_puts(&tb, "MAX TEMP[8].x, TEMP[8].xxxx, IMM[0].yyyy\n");
            tb_puts(&tb, "MIN TEMP[8].x, TEMP[8].xxxx, IMM[1].xxxx\n");
            tb_puts(&tb, "LG2 TEMP[8].x, TEMP[8].xxxx\n");
            tb_puts(&tb, "MAD_SAT "); tb_puts(&tb, pos_out); tb_puts(&tb, ", TEMP[8].xxxx, IMM[1].yyyy, CONST[0][4].wwww\n");
        }
    }

    tb_puts(&tb, "END\n");

    {
        g_fs_cache_ent_t *e = &c->fs_cache[free_idx];
        e->used     = 1u;
        e->key      = key;
        e->last_use = ++c->tick;
        e->handle   = c->next_handle++;
        c->fs_last_hit = free_idx;
        c->dbg_fs_compiles++;
        cb_create_shader(c, e->handle, PIPE_SHADER_FRAGMENT, s_tgsi);
        return e->handle;
    }
}

/* ---- CSO Caches (Blend / DSA / Rasterizer / Sampler) ---- */

#define VGL_PIPE_BLENDFACTOR_SRC1_COLOR 9u

static uint32_t map_blend_factor(uint32_t f, int is_src) {
    switch (f) {
    case G_BLEND_ZERO:                     return PIPE_BLENDFACTOR_ZERO;
    case G_BLEND_SRC_ALPHA:                return PIPE_BLENDFACTOR_SRC_ALPHA;
    case G_BLEND_SRC_COLOR:                return is_src ? PIPE_BLENDFACTOR_DST_COLOR : PIPE_BLENDFACTOR_SRC_COLOR;
    case G_BLEND_DST_ALPHA:                return PIPE_BLENDFACTOR_DST_ALPHA;
    case G_BLEND_ONE:                      return PIPE_BLENDFACTOR_ONE;
    case G_BLEND_ONE_MINUS_SRC_ALPHA:      return PIPE_BLENDFACTOR_INV_SRC_ALPHA;
    case G_BLEND_ONE_MINUS_SRC_COLOR:      return is_src ? PIPE_BLENDFACTOR_INV_DST_COLOR : PIPE_BLENDFACTOR_INV_SRC_COLOR;
    case G_BLEND_ONE_MINUS_DST_ALPHA:      return PIPE_BLENDFACTOR_INV_DST_ALPHA;
    case G_BLEND_SAME_COLOR_EXT:           return is_src ? PIPE_BLENDFACTOR_SRC_COLOR : PIPE_BLENDFACTOR_DST_COLOR;
    case G_BLEND_ONE_MINUS_SAME_COLOR_EXT: return is_src ? PIPE_BLENDFACTOR_INV_SRC_COLOR : PIPE_BLENDFACTOR_INV_DST_COLOR;
    case G_BLEND_ALPHA_SATURATE:           return is_src ? PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE : VGL_PIPE_BLENDFACTOR_SRC1_COLOR;
    default:                               return is_src ? PIPE_BLENDFACTOR_ONE : PIPE_BLENDFACTOR_ZERO;
    }
}

static uint32_t gv_get_blend_raw(glide_ctx_t *c, uint32_t s0, uint32_t s2) {
    uint32_t i, lru_tick = 0xFFFFFFFFu;
    int free_idx = -1, lru_idx = 0;

    if (c->blend_last_hit >= 0 && c->blend_last_hit < (int32_t)GLIDE_BLEND_CACHE_SIZE) {
        g_blend_ent_t *e = &c->blend_cache[c->blend_last_hit];
        if (e->used && e->s0 == s0 && e->s2 == s2) { e->last_use = ++c->tick; return e->handle; }
    }

    for (i = 0u; i < GLIDE_BLEND_CACHE_SIZE; i++) {
        g_blend_ent_t *e = &c->blend_cache[i];
        if (!e->used) { if (free_idx < 0) free_idx = (int)i; continue; }
        if (e->s0 == s0 && e->s2 == s2) { e->last_use = ++c->tick; c->blend_last_hit = (int32_t)i; return e->handle; }
        if (e->last_use < lru_tick) { lru_tick = e->last_use; lru_idx = (int)i; }
    }
    if (free_idx < 0) {
        g_blend_ent_t *e = &c->blend_cache[lru_idx];
        if (c->bound_blend == e->handle) c->bound_blend = 0u;
        cb_destroy_obj(c, VIRGL_OBJECT_BLEND, e->handle);
        e->used = 0u;
        free_idx = lru_idx;
    }
    {
        g_blend_ent_t *e = &c->blend_cache[free_idx];
        e->used = 1u; e->s0 = s0; e->s2 = s2; e->last_use = ++c->tick;
        e->handle = c->next_handle++;
        c->blend_last_hit = free_idx;
        cb_ensure(c, 12u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_BLEND, 11u));
        cb_push(c, e->handle);
        cb_push(c, s0);
        cb_push(c, 0u);
        cb_push(c, s2);
        for (i = 0u; i < 7u; i++) cb_push(c, 0u);
        return e->handle;
    }
}

static uint32_t gv_get_blend(glide_ctx_t *c) {
    const g_render_state_t *s = &c->st;
    uint32_t cmask = (s->color_mask_rgb ? (PIPE_MASK_R | PIPE_MASK_G | PIPE_MASK_B) : 0u) |
                     (s->color_mask_a ? PIPE_MASK_A : 0u);
    uint32_t rsf = map_blend_factor(s->blend_rgb_sf, 1);
    uint32_t rdf = map_blend_factor(s->blend_rgb_df, 0);
    uint32_t asf = map_blend_factor(s->blend_a_sf, 1);
    uint32_t adf = map_blend_factor(s->blend_a_df, 0);
    int en = !(rsf == PIPE_BLENDFACTOR_ONE && rdf == PIPE_BLENDFACTOR_ZERO &&
               asf == PIPE_BLENDFACTOR_ONE && adf == PIPE_BLENDFACTOR_ZERO &&
               s->blend_rgb_op == 0u && s->blend_a_op == 0u);
    uint32_t s0 = (s->dither_mode != 0u) ? (1u << 2) : 0u;
    uint32_t s2 = VGL_BLEND_S2((uint32_t)en, s->blend_rgb_op, rsf, rdf,
                               s->blend_a_op, asf, adf, cmask);
    return gv_get_blend_raw(c, s0, s2);
}

static uint32_t map_stencil_op(uint32_t op) {
    switch (op) {
    case 0u: return 0u; /* KEEP */
    case 1u: return 1u; /* ZERO */
    case 2u: return 2u; /* REPLACE */
    case 3u: return 3u; /* INCR_CLAMP */
    case 4u: return 4u; /* DECR_CLAMP */
    case 5u: return 7u; /* INVERT */
    case 6u: return 5u; /* INCR_WRAP */
    case 7u: return 6u; /* DECR_WRAP */
    default: return 0u;
    }
}

static uint32_t gv_get_dsa_raw(glide_ctx_t *c, uint32_t s0, uint32_t s1, uint32_t s2, uint32_t aref_u) {
    uint32_t i, lru_tick = 0xFFFFFFFFu;
    int free_idx = -1, lru_idx = 0;

    if (c->dsa_last_hit >= 0 && c->dsa_last_hit < (int32_t)GLIDE_DSA_CACHE_SIZE) {
        g_dsa_ent_t *e = &c->dsa_cache[c->dsa_last_hit];
        if (e->used && e->s0 == s0 && e->s1 == s1 && e->s2 == s2 && e->aref_u == aref_u) {
            e->last_use = ++c->tick;
            return e->handle;
        }
    }

    for (i = 0u; i < GLIDE_DSA_CACHE_SIZE; i++) {
        g_dsa_ent_t *e = &c->dsa_cache[i];
        if (!e->used) { if (free_idx < 0) free_idx = (int)i; continue; }
        if (e->s0 == s0 && e->s1 == s1 && e->s2 == s2 && e->aref_u == aref_u) {
            e->last_use = ++c->tick;
            c->dsa_last_hit = (int32_t)i;
            return e->handle;
        }
        if (e->last_use < lru_tick) { lru_tick = e->last_use; lru_idx = (int)i; }
    }
    if (free_idx < 0) {
        g_dsa_ent_t *e = &c->dsa_cache[lru_idx];
        if (c->bound_dsa == e->handle) c->bound_dsa = 0u;
        cb_destroy_obj(c, VIRGL_OBJECT_DSA, e->handle);
        e->used = 0u;
        free_idx = lru_idx;
    }
    {
        g_dsa_ent_t *e = &c->dsa_cache[free_idx];
        e->used = 1u; e->s0 = s0; e->s1 = s1; e->s2 = s2; e->aref_u = aref_u;
        e->last_use = ++c->tick; e->handle = c->next_handle++;
        c->dsa_last_hit = free_idx;
        cb_ensure(c, 6u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_DSA, 5u));
        cb_push(c, e->handle);
        cb_push(c, s0);
        cb_push(c, s1);
        cb_push(c, s2);
        cb_push(c, aref_u);
        return e->handle;
    }
}

static uint32_t gv_get_dsa(glide_ctx_t *c) {
    const g_render_state_t *s = &c->st;
    uint32_t z_en = (s->depth_mode != G_DEPTH_DISABLE && c->depth_surf_h != 0u) ? 1u : 0u;
    uint32_t z_wr = (z_en && s->depth_mask) ? 1u : 0u;
    uint32_t z_fn = s->depth_func & 7u;
    uint32_t a_en = (s->alpha_test_func != PIPE_FUNC_ALWAYS) ? 1u : 0u;
    uint32_t a_fn = s->alpha_test_func & 7u;
    uint32_t s0   = VGL_DSA_S0(z_en, z_wr, z_fn, a_en, a_fn);
    uint32_t s1   = 0u, s2 = 0u;
    uint32_t aref_u = g_f2u((float)s->alpha_test_ref / 255.0f);

    if (s->stencil_en && c->depth_surf_h != 0u) {
        s1 = 1u |
             ((s->stencil_func & 7u) << 1) |
             ((map_stencil_op(s->stencil_op_sfail) & 7u) << 4) |
             ((map_stencil_op(s->stencil_op_zpass) & 7u) << 7) |
             ((map_stencil_op(s->stencil_op_zfail) & 7u) << 10) |
             ((uint32_t)s->stencil_mask << 13) |
             ((uint32_t)s->stencil_wmask << 21);
    }
    return gv_get_dsa_raw(c, s0, s1, s2, aref_u);
}

static uint32_t gv_get_rs_raw(glide_ctx_t *c, uint32_t s0) {
    uint32_t i, lru_tick = 0xFFFFFFFFu;
    int free_idx = -1, lru_idx = 0;

    if (c->rs_last_hit >= 0 && c->rs_last_hit < (int32_t)GLIDE_RS_CACHE_SIZE) {
        g_rs_ent_t *e = &c->rs_cache[c->rs_last_hit];
        if (e->used && e->s0 == s0) { e->last_use = ++c->tick; return e->handle; }
    }

    for (i = 0u; i < GLIDE_RS_CACHE_SIZE; i++) {
        g_rs_ent_t *e = &c->rs_cache[i];
        if (!e->used) { if (free_idx < 0) free_idx = (int)i; continue; }
        if (e->s0 == s0) { e->last_use = ++c->tick; c->rs_last_hit = (int32_t)i; return e->handle; }
        if (e->last_use < lru_tick) { lru_tick = e->last_use; lru_idx = (int)i; }
    }
    if (free_idx < 0) {
        g_rs_ent_t *e = &c->rs_cache[lru_idx];
        if (c->bound_rs == e->handle) c->bound_rs = 0u;
        cb_destroy_obj(c, VIRGL_OBJECT_RASTERIZER, e->handle);
        e->used = 0u;
        free_idx = lru_idx;
    }
    {
        g_rs_ent_t *e = &c->rs_cache[free_idx];
        e->used = 1u; e->s0 = s0; e->bias_u = 0u; e->last_use = ++c->tick;
        e->handle = c->next_handle++;
        c->rs_last_hit = free_idx;
        cb_ensure(c, 10u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_RASTERIZER, 9u));
        cb_push(c, e->handle);
        cb_push(c, s0);
        cb_push(c, g_f2u(1.0f)); /* point_size */
        cb_push(c, 0u);          /* sprite_coord_enable */
        cb_push(c, 0u);          /* s3 */
        cb_push(c, g_f2u(1.0f)); /* line_width */
        cb_push(c, 0u);          /* offset_units */
        cb_push(c, 0u);          /* offset_scale */
        cb_push(c, 0u);          /* offset_clamp */
        return e->handle;
    }
}

static uint32_t gv_get_rs(glide_ctx_t *c) {
    const g_render_state_t *s = &c->st;
    uint32_t cull = PIPE_FACE_NONE;
    uint32_t front_ccw = (s->origin == G_ORIGIN_LOWER_LEFT) ? 1u : 0u;
    uint32_t s0;

    /* Window-space triangles are already culled in software (gc_draw_triangle)
     * with exact Glide sign semantics; only enable HW culling for clip coords. */
    if (s->coord_space != 0u) {
        if (s->cull_mode == G_CULL_POSITIVE)      cull = PIPE_FACE_FRONT;
        else if (s->cull_mode == G_CULL_NEGATIVE) cull = PIPE_FACE_BACK;
    }

    s0 = VGL_RS_S0_EX(0u, cull, PIPE_POLYGON_MODE_FILL, front_ccw, 0u, 0u);
    if (s->coord_space == 0u) s0 &= ~VIRGL_RS_S0_DEPTH_CLIP;
    return gv_get_rs_raw(c, s0);
}

static uint32_t map_clamp(uint32_t cm) {
    if (cm == G_CLAMP_CLAMP)  return PIPE_TEX_WRAP_CLAMP_TO_EDGE;
    if (cm == G_CLAMP_MIRROR) return PIPE_TEX_WRAP_MIRROR_REPEAT;
    return PIPE_TEX_WRAP_REPEAT;
}

static uint32_t gv_get_sampler(glide_ctx_t *c, uint32_t tmu) {
    const g_tmu_state_t *ts = &c->st.tmu[tmu];
    uint32_t ws   = map_clamp(ts->s_clamp);
    uint32_t wt   = map_clamp(ts->t_clamp);
    uint32_t minf = (ts->min_filter == G_FILTER_BILINEAR) ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
    uint32_t magf = (ts->mag_filter == G_FILTER_BILINEAR) ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
    uint32_t mipf;
    uint32_t s0, bias_u;
    uint32_t i, lru_tick = 0xFFFFFFFFu;
    int free_idx = -1, lru_idx = 0;

    if (ts->mipmap_mode == G_MIPMAP_DISABLE) {
        mipf = PIPE_TEX_MIPFILTER_NONE;
    } else if (ts->lod_blend) {
        mipf = PIPE_TEX_MIPFILTER_LINEAR;
    } else {
        mipf = PIPE_TEX_MIPFILTER_NEAREST;
    }
    s0 = VGL_SAMP_S0(ws, wt, minf, mipf, magf);
    bias_u = g_f2u(ts->lod_bias);

    if (c->samp_last_hit[tmu] >= 0 && c->samp_last_hit[tmu] < (int32_t)GLIDE_SAMP_CACHE_SIZE) {
        g_samp_ent_t *e = &c->samp_cache[c->samp_last_hit[tmu]];
        if (e->used && e->s0 == s0 && e->bias_u == bias_u) { e->last_use = ++c->tick; return e->handle; }
    }

    for (i = 0u; i < GLIDE_SAMP_CACHE_SIZE; i++) {
        g_samp_ent_t *e = &c->samp_cache[i];
        if (!e->used) { if (free_idx < 0) free_idx = (int)i; continue; }
        if (e->s0 == s0 && e->bias_u == bias_u) { e->last_use = ++c->tick; c->samp_last_hit[tmu] = (int32_t)i; return e->handle; }
        if (e->last_use < lru_tick) { lru_tick = e->last_use; lru_idx = (int)i; }
    }
    if (free_idx < 0) {
        g_samp_ent_t *e = &c->samp_cache[lru_idx];
        if (c->bound_samp[0] == e->handle) c->bound_samp[0] = 0u;
        if (c->bound_samp[1] == e->handle) c->bound_samp[1] = 0u;
        cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_STATE, e->handle);
        e->used = 0u;
        free_idx = lru_idx;
    }
    {
        g_samp_ent_t *e = &c->samp_cache[free_idx];
        e->used = 1u; e->s0 = s0; e->bias_u = bias_u; e->last_use = ++c->tick;
        e->handle = c->next_handle++;
        c->samp_last_hit[tmu] = free_idx;
        cb_ensure(c, 10u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_STATE, 9u));
        cb_push(c, e->handle);
        cb_push(c, s0);
        cb_push(c, bias_u);
        cb_push(c, g_f2u(0.0f));
        cb_push(c, g_f2u(ts->mipmap_mode == G_MIPMAP_DISABLE ? 0.0f : 16.0f));
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        return e->handle;
    }
}

/* ---- Pipeline Binding Before Draw ---- */

static void gv_bind_fb_vp_scissor(glide_ctx_t *c) {
    uint32_t rt_surf = (c->st.render_buf == G_BUFFER_FRONTBUFFER) ? c->front_surf_h : c->back_surf_h;

    if (c->fb_dirty || c->bound_rt_surf != rt_surf) {
        cb_ensure(c, 4u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 3u));
        cb_push(c, 1u);
        cb_push(c, c->depth_surf_h);
        cb_push(c, rt_surf);
        c->bound_rt_surf = rt_surf;
        c->fb_dirty = 0u;
    }

    if (c->vp_dirty) {
        float vx = 0.0f, vy = 0.0f, vw = (float)c->width, vh = (float)c->height;
        float dn = 0.0f, df = 1.0f;
        if (c->st.coord_space != 0u) {
            vx = (float)c->st.vp_x;
            vy = (c->st.origin == G_ORIGIN_LOWER_LEFT)
                     ? (float)((int32_t)c->height - (c->st.vp_y + c->st.vp_h))
                     : (float)c->st.vp_y;
            vw = (float)c->st.vp_w;
            vh = (float)c->st.vp_h;
            dn = c->st.depth_near;
            df = c->st.depth_far;
        }
        cb_ensure(c, 8u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_VIEWPORT_STATE, 0u, 7u));
        cb_push(c, 0u);
        cb_push(c, g_f2u(vw * 0.5f));
        cb_push(c, g_f2u(-vh * 0.5f));
        cb_push(c, g_f2u((df - dn) * 0.5f));
        cb_push(c, g_f2u(vx + vw * 0.5f));
        cb_push(c, g_f2u(vy + vh * 0.5f));
        cb_push(c, g_f2u((df + dn) * 0.5f));
        c->vp_dirty = 0u;
    }

    if (c->scissor_dirty) {
        uint32_t x0 = c->st.clip_minx, x1 = c->st.clip_maxx;
        uint32_t y0 = c->st.clip_miny, y1 = c->st.clip_maxy;
        uint32_t sy0, sy1;
        if (x0 > c->width)  x0 = c->width;
        if (x1 > c->width)  x1 = c->width;
        if (y0 > c->height) y0 = c->height;
        if (y1 > c->height) y1 = c->height;
        if (x1 < x0) x1 = x0;
        if (y1 < y0) y1 = y0;
        if (c->st.origin == G_ORIGIN_LOWER_LEFT) {
            sy0 = c->height - y1;
            sy1 = c->height - y0;
        } else {
            sy0 = y0;
            sy1 = y1;
        }
        cb_ensure(c, 4u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_SCISSOR_STATE, 0u, 3u));
        cb_push(c, 0u);
        cb_push(c, (x0 & 0xFFFFu) | ((sy0 & 0xFFFFu) << 16));
        cb_push(c, (x1 & 0xFFFFu) | ((sy1 & 0xFFFFu) << 16));
        c->scissor_dirty = 0u;
    }
}

static void gv_upload_fs_consts(glide_ctx_t *c) {
    uint32_t cc   = c->st.constant_color;
    uint32_t fc   = c->st.fog_color;
    uint32_t cmin = c->st.chroma_range_en ? c->st.chroma_min : c->st.chroma_key;
    uint32_t cmax = c->st.chroma_range_en ? c->st.chroma_max : c->st.chroma_key;
    uint32_t tmin = c->st.tmu[0].tex_chroma_min;
    uint32_t tmax = c->st.tmu[0].tex_chroma_max;
    float inv255 = 1.0f / 255.0f;
    float bias_n = (float)c->st.depth_bias / 65535.0f;

    cb_ensure(c, 28u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER, 0u, 2u + 24u));
    cb_push(c, PIPE_SHADER_FRAGMENT);
    cb_push(c, 0u);
    /* CONST[0][0]: constant_color RGBA */
    cb_push(c, g_f2u((float)((cc >> 16) & 0xFFu) * inv255));
    cb_push(c, g_f2u((float)((cc >>  8) & 0xFFu) * inv255));
    cb_push(c, g_f2u((float)( cc        & 0xFFu) * inv255));
    cb_push(c, g_f2u((float)((cc >> 24) & 0xFFu) * inv255));
    /* CONST[0][1]: fog_color RGB, 1.0 */
    cb_push(c, g_f2u((float)((fc >> 16) & 0xFFu) * inv255));
    cb_push(c, g_f2u((float)((fc >>  8) & 0xFFu) * inv255));
    cb_push(c, g_f2u((float)( fc        & 0xFFu) * inv255));
    cb_push(c, g_f2u(1.0f));
    /* CONST[0][2]: chroma_min RGB, alpha_ref */
    cb_push(c, g_f2u((float)((cmin >> 16) & 0xFFu) * inv255));
    cb_push(c, g_f2u((float)((cmin >>  8) & 0xFFu) * inv255));
    cb_push(c, g_f2u((float)( cmin        & 0xFFu) * inv255));
    cb_push(c, g_f2u((float)c->st.alpha_test_ref * inv255));
    /* CONST[0][3]: chroma_max RGB, detail_max */
    cb_push(c, g_f2u((float)((cmax >> 16) & 0xFFu) * inv255));
    cb_push(c, g_f2u((float)((cmax >>  8) & 0xFFu) * inv255));
    cb_push(c, g_f2u((float)( cmax        & 0xFFu) * inv255));
    cb_push(c, g_f2u(c->st.tmu[0].detail_max));
    /* CONST[0][4]: tex_chroma0_min RGB, depth_bias_norm */
    cb_push(c, g_f2u((float)((tmin >> 16) & 0xFFu) * inv255));
    cb_push(c, g_f2u((float)((tmin >>  8) & 0xFFu) * inv255));
    cb_push(c, g_f2u((float)( tmin        & 0xFFu) * inv255));
    cb_push(c, g_f2u(bias_n));
    /* CONST[0][5]: tex_chroma0_max RGB, 0.0 */
    cb_push(c, g_f2u((float)((tmax >> 16) & 0xFFu) * inv255));
    cb_push(c, g_f2u((float)((tmax >>  8) & 0xFFu) * inv255));
    cb_push(c, g_f2u((float)( tmax        & 0xFFu) * inv255));
    cb_push(c, g_f2u(0.0f));
    c->fs_const_dirty = 0u;
}

void gv_prepare_draw(glide_ctx_t *c) {
    int need_tmu0 = 0, need_tmu1 = 0;
    uint32_t fs_h, bl_h, dsa_h, rs_h;
    uint32_t sv0, sv1, sv2, sm0, sm1, sm2;

    if (!c->state_dirty && !c->fb_dirty && !c->vp_dirty && !c->scissor_dirty &&
        !c->fs_const_dirty && !c->fog_table_dirty) {
        return;
    }

    gv_bind_fb_vp_scissor(c);

    if (c->fog_table_dirty && c->fog_res_id) {
        cb_inline_write_2d(c, c->fog_res_id, 0u, 0u, 0u, GLIDE_FOG_TABLE_SIZE, 1u,
                           GLIDE_FOG_TABLE_SIZE, c->st.fog_table);
        c->fog_table_dirty = 0u;
    }

    fs_h  = gv_get_fs(c, &need_tmu0, &need_tmu1);
    bl_h  = gv_get_blend(c);
    dsa_h = gv_get_dsa(c);
    rs_h  = gv_get_rs(c);

    if (c->bound_blend != bl_h) {
        cb_ensure(c, 2u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_BLEND, 1u));
        cb_push(c, bl_h);
        c->bound_blend = bl_h;
    }
    if (c->bound_dsa != dsa_h) {
        cb_ensure(c, 2u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_DSA, 1u));
        cb_push(c, dsa_h);
        c->bound_dsa = dsa_h;
    }
    if (c->st.stencil_en) {
        cb_ensure(c, 2u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_STENCIL_REF, 0u, 1u));
        cb_push(c, (uint32_t)c->st.stencil_ref | ((uint32_t)c->st.stencil_ref << 8));
    }
    if (c->bound_rs != rs_h) {
        cb_ensure(c, 2u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_RASTERIZER, 1u));
        cb_push(c, rs_h);
        c->bound_rs = rs_h;
    }
    if (c->bound_ve != c->main_ve_h) {
        cb_ensure(c, 2u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u));
        cb_push(c, c->main_ve_h);
        c->bound_ve = c->main_ve_h;
    }
    if (c->bound_vs != c->main_vs_h) {
        cb_ensure(c, 3u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u));
        cb_push(c, c->main_vs_h);
        cb_push(c, PIPE_SHADER_VERTEX);
        c->bound_vs = c->main_vs_h;
    }
    if (c->bound_fs != fs_h) {
        cb_ensure(c, 3u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u));
        cb_push(c, fs_h);
        cb_push(c, PIPE_SHADER_FRAGMENT);
        c->bound_fs = fs_h;
    }

    sv0 = need_tmu0 ? gv_get_tmu_sview(c, 0u) : c->white_sview_h;
    sv1 = need_tmu1 ? gv_get_tmu_sview(c, 1u) : c->white_sview_h;
    sv2 = c->fog_sview_h;
    sm0 = need_tmu0 ? gv_get_sampler(c, 0u) : c->fog_samp_h;
    sm1 = need_tmu1 ? gv_get_sampler(c, 1u) : c->fog_samp_h;
    sm2 = c->fog_samp_h;

    if (c->bound_sview[0] != sv0 || c->bound_sview[1] != sv1 || c->bound_sview[2] != sv2) {
        cb_ensure(c, 6u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 5u));
        cb_push(c, PIPE_SHADER_FRAGMENT);
        cb_push(c, 0u);
        cb_push(c, sv0);
        cb_push(c, sv1);
        cb_push(c, sv2);
        c->bound_sview[0] = sv0;
        c->bound_sview[1] = sv1;
        c->bound_sview[2] = sv2;
    }
    if (c->bound_samp[0] != sm0 || c->bound_samp[1] != sm1 || c->bound_samp[2] != sm2) {
        cb_ensure(c, 6u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SAMPLER_STATES, 0u, 5u));
        cb_push(c, PIPE_SHADER_FRAGMENT);
        cb_push(c, 0u);
        cb_push(c, sm0);
        cb_push(c, sm1);
        cb_push(c, sm2);
        c->bound_samp[0] = sm0;
        c->bound_samp[1] = sm1;
        c->bound_samp[2] = sm2;
    }

    if (c->fs_const_dirty) {
        gv_upload_fs_consts(c);
    }

    c->state_dirty = 0u;
}

/* ---- Clear & Swap / Present ---- */

void gv_clear(glide_ctx_t *c, uint32_t color_argb, uint8_t alpha, uint32_t depth16) {
    uint32_t mask = 0u;
    float r = (float)((color_argb >> 16) & 0xFFu) / 255.0f;
    float g = (float)((color_argb >>  8) & 0xFFu) / 255.0f;
    float b = (float)( color_argb        & 0xFFu) / 255.0f;
    float a = (float)alpha / 255.0f;
    uint32_t stencil_val = c->st.stencil_en ? ((depth16 >> 24) & 0xFFu) : 0u;
    uint32_t full_clip;
    int partial_cmask;

    if (!c->win_open) return;
    gv_flush_batch(c);
    gv_bind_fb_vp_scissor(c);

    if (c->st.color_mask_rgb || c->st.color_mask_a) mask |= PIPE_CLEAR_COLOR0;
    if (c->st.depth_mask && c->depth_surf_h != 0u)  mask |= PIPE_CLEAR_DEPTH;
    if (c->st.stencil_en && c->depth_surf_h != 0u)  mask |= PIPE_CLEAR_STENCIL;
    if (mask == 0u) return;

    full_clip = (c->st.clip_minx == 0u && c->st.clip_miny == 0u &&
                 c->st.clip_maxx >= c->width && c->st.clip_maxy >= c->height);
    partial_cmask = (c->st.color_mask_rgb != c->st.color_mask_a);

    if (full_clip && !partial_cmask) {
        union { double d; uint32_t u[2]; } dz;
        dz.d = (double)(depth16 & 0xFFFFu) / 65535.0;
        cb_ensure(c, 10u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CLEAR, 0u, 8u));
        cb_push(c, mask);
        cb_push(c, g_f2u(r));
        cb_push(c, g_f2u(g));
        cb_push(c, g_f2u(b));
        cb_push(c, g_f2u(a));
        cb_push(c, dz.u[0]);
        cb_push(c, dz.u[1]);
        cb_push(c, stencil_val);
    } else {
        /* VirGL CCMD_CLEAR disables scissor & forces full color/depth masks;
         * use a 4-vertex quad draw so grClipWindow and partial grColorMask are 100% honored! */
        static const float qv[16] = {
            -1.0f,  1.0f, 0.0f, 0.0f,
             1.0f,  1.0f, 1.0f, 0.0f,
            -1.0f, -1.0f, 0.0f, 1.0f,
             1.0f, -1.0f, 1.0f, 1.0f
        };
        float z_ndc = ((float)(depth16 & 0xFFFFu) / 65535.0f) * 2.0f - 1.0f;
        uint32_t cmask = (c->st.color_mask_rgb ? (PIPE_MASK_R | PIPE_MASK_G | PIPE_MASK_B) : 0u) |
                         (c->st.color_mask_a ? PIPE_MASK_A : 0u);
        uint32_t bl_h  = gv_get_blend_raw(c, 0u, VGL_BLEND_S2(0u, 0u, PIPE_BLENDFACTOR_ONE, PIPE_BLENDFACTOR_ZERO,
                                                              0u, PIPE_BLENDFACTOR_ONE, PIPE_BLENDFACTOR_ZERO, cmask));
        uint32_t z_wr  = (c->st.depth_mask && c->depth_surf_h != 0u) ? 1u : 0u;
        uint32_t dsa_s0 = VGL_DSA_S0(z_wr, z_wr, PIPE_FUNC_ALWAYS, 0u, PIPE_FUNC_ALWAYS);
        uint32_t dsa_s1 = (c->st.stencil_en && c->depth_surf_h != 0u)
                              ? (1u | (PIPE_FUNC_ALWAYS << 1) | (2u << 4) | (2u << 7) | (2u << 10) |
                                 (0xFFu << 13) | ((uint32_t)c->st.stencil_wmask << 21))
                              : 0u;
        uint32_t dsa_h = gv_get_dsa_raw(c, dsa_s0, dsa_s1, 0u, 0u);
        uint32_t rs_h  = gv_get_rs_raw(c, VGL_RS_S0_EX(0u, PIPE_FACE_NONE, PIPE_POLYGON_MODE_FILL, 0u, 0u, 0u) &
                                          ~VIRGL_RS_S0_DEPTH_CLIP);
        uint32_t vb_res = 0u, vb_off;

        vb_off = vb_alloc(c, sizeof(qv), &vb_res);
        g_memcpy(c->vb_backing[c->vb_slot] + vb_off, qv, sizeof(qv));

        cb_ensure(c, 64u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_VIEWPORT_STATE, 0u, 7u));
        cb_push(c, 0u);
        cb_push(c, g_f2u((float)c->width * 0.5f));
        cb_push(c, g_f2u(-(float)c->height * 0.5f));
        cb_push(c, g_f2u(0.5f));
        cb_push(c, g_f2u((float)c->width * 0.5f));
        cb_push(c, g_f2u((float)c->height * 0.5f));
        cb_push(c, g_f2u(0.5f));

        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_BLEND, 1u)); cb_push(c, bl_h);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_DSA, 1u));   cb_push(c, dsa_h);
        if (dsa_s1) {
            cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_STENCIL_REF, 0u, 1u));
            cb_push(c, stencil_val | (stencil_val << 8));
        }
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_RASTERIZER, 1u)); cb_push(c, rs_h);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u)); cb_push(c, c->quad_ve_h);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u)); cb_push(c, c->clear_vs_h); cb_push(c, PIPE_SHADER_VERTEX);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u)); cb_push(c, c->clear_fs_h); cb_push(c, PIPE_SHADER_FRAGMENT);

        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER, 0u, 2u + 4u));
        cb_push(c, PIPE_SHADER_VERTEX); cb_push(c, 0u);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, g_f2u(z_ndc)); cb_push(c, g_f2u(1.0f));

        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER, 0u, 2u + 4u));
        cb_push(c, PIPE_SHADER_FRAGMENT); cb_push(c, 0u);
        cb_push(c, g_f2u(r)); cb_push(c, g_f2u(g)); cb_push(c, g_f2u(b)); cb_push(c, g_f2u(a));

        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_VERTEX_BUFFERS, 0u, 3u));
        cb_push(c, 16u); cb_push(c, vb_off); cb_push(c, vb_res);

        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u));
        cb_push(c, 0u); cb_push(c, 4u); cb_push(c, PIPE_PRIM_TRIANGLE_STRIP);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 3u); cb_push(c, 0u);

        c->bound_blend = bl_h; c->bound_dsa = dsa_h; c->bound_rs = rs_h;
        c->bound_ve = c->quad_ve_h; c->bound_vs = c->clear_vs_h; c->bound_fs = c->clear_fs_h;
        c->vp_dirty = 1u; c->fs_const_dirty = 1u; c->state_dirty = 1u;
    }

    if (c->st.render_buf == G_BUFFER_FRONTBUFFER) {
        c->front_dirty = 1u;
        if (full_clip && !partial_cmask && (mask & PIPE_CLEAR_COLOR0)) {
            c->front_is_solid_clear = 1u;
            c->front_clear_bgra = (color_argb & 0x00FFFFFFu) | ((uint32_t)alpha << 24);
        } else {
            c->front_is_solid_clear = 0u;
        }
    } else {
        if (full_clip && !partial_cmask && (mask & PIPE_CLEAR_COLOR0)) {
            c->back_is_solid_clear = 1u;
            c->back_clear_bgra = (color_argb & 0x00FFFFFFu) | ((uint32_t)alpha << 24);
        } else {
            c->back_is_solid_clear = 0u;
        }
    }
}

static void gv_emit_gamma_copy(glide_ctx_t *c, uint32_t src_sview, uint32_t dst_surf) {
    static const float quad_v[16] = {
        -1.0f,  1.0f, 0.0f, 0.0f,
         1.0f,  1.0f, 1.0f, 0.0f,
        -1.0f, -1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 1.0f, 1.0f
    };
    static uint32_t s_lut[256];
    uint32_t vb_res = 0u, vb_off;
    uint32_t bl_h, dsa_h, rs_h;

    if (c->gamma_dirty) {
        uint32_t i;
        for (i = 0u; i < 256u; i++) {
            uint8_t r = (uint8_t)(c->gamma_r[i] & 0xFFu);
            uint8_t g = (uint8_t)(c->gamma_g[i] & 0xFFu);
            uint8_t b = (uint8_t)(c->gamma_b[i] & 0xFFu);
            s_lut[i] = pack_bgra(r, g, b, 255u);
        }
        cb_inline_write_2d(c, c->gamma_res_id, 0u, 0u, 0u, 256u, 1u, 256u * 4u, s_lut);
        c->gamma_dirty = 0u;
    }

    vb_off = vb_alloc(c, sizeof(quad_v), &vb_res);
    g_memcpy(c->vb_backing[c->vb_slot] + vb_off, quad_v, sizeof(quad_v));

    bl_h  = gv_get_blend_raw(c, 0u, VGL_BLEND_S2(0u, 0u, PIPE_BLENDFACTOR_ONE, PIPE_BLENDFACTOR_ZERO,
                                                 0u, PIPE_BLENDFACTOR_ONE, PIPE_BLENDFACTOR_ZERO, PIPE_MASK_RGBA));
    dsa_h = gv_get_dsa_raw(c, VGL_DSA_S0(0u, 0u, PIPE_FUNC_ALWAYS, 0u, PIPE_FUNC_ALWAYS), 0u, 0u, 0u);
    rs_h  = gv_get_rs_raw(c, VGL_RS_S0_EX(0u, PIPE_FACE_NONE, PIPE_POLYGON_MODE_FILL, 0u, 0u, 0u) &
                             ~VIRGL_RS_S0_DEPTH_CLIP);

    cb_ensure(c, 64u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 3u));
    cb_push(c, 1u); cb_push(c, 0u); cb_push(c, dst_surf);

    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_VIEWPORT_STATE, 0u, 7u));
    cb_push(c, 0u);
    cb_push(c, g_f2u((float)c->width * 0.5f));
    cb_push(c, g_f2u(-(float)c->height * 0.5f));
    cb_push(c, g_f2u(0.5f));
    cb_push(c, g_f2u((float)c->width * 0.5f));
    cb_push(c, g_f2u((float)c->height * 0.5f));
    cb_push(c, g_f2u(0.5f));

    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_SCISSOR_STATE, 0u, 3u));
    cb_push(c, 0u); cb_push(c, 0u);
    cb_push(c, (c->width & 0xFFFFu) | ((c->height & 0xFFFFu) << 16));

    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_BLEND, 1u)); cb_push(c, bl_h);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_DSA, 1u));   cb_push(c, dsa_h);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_RASTERIZER, 1u)); cb_push(c, rs_h);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u)); cb_push(c, c->quad_ve_h);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u)); cb_push(c, c->gamma_vs_h); cb_push(c, PIPE_SHADER_VERTEX);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u)); cb_push(c, c->gamma_fs_h); cb_push(c, PIPE_SHADER_FRAGMENT);

    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 4u));
    cb_push(c, PIPE_SHADER_FRAGMENT); cb_push(c, 0u);
    cb_push(c, src_sview); cb_push(c, c->gamma_sview_h);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SAMPLER_STATES, 0u, 4u));
    cb_push(c, PIPE_SHADER_FRAGMENT); cb_push(c, 0u);
    cb_push(c, c->gamma_samp_h); cb_push(c, c->gamma_samp_h);

    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_VERTEX_BUFFERS, 0u, 3u));
    cb_push(c, 16u); cb_push(c, vb_off); cb_push(c, vb_res);

    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u));
    cb_push(c, 0u); cb_push(c, 4u); cb_push(c, PIPE_PRIM_TRIANGLE_STRIP);
    cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
    cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 3u); cb_push(c, 0u);

    /* Immediately unbind src_sview to prevent GL feedback loops on next frame */
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 5u));
    cb_push(c, PIPE_SHADER_FRAGMENT); cb_push(c, 0u);
    cb_push(c, c->white_sview_h); cb_push(c, c->white_sview_h); cb_push(c, c->fog_sview_h);

    c->bound_rt_surf = 0u; c->bound_blend = bl_h; c->bound_dsa = dsa_h; c->bound_rs = rs_h;
    c->bound_ve = c->quad_ve_h; c->bound_vs = c->gamma_vs_h; c->bound_fs = c->gamma_fs_h;
    c->bound_sview[0] = c->white_sview_h; c->bound_sview[1] = c->white_sview_h; c->bound_sview[2] = c->fog_sview_h;
    c->bound_samp[0] = 0u; c->bound_samp[1] = 0u; c->bound_samp[2] = 0u;
    c->fb_dirty = 1u; c->vp_dirty = 1u; c->scissor_dirty = 1u; c->state_dirty = 1u;
}

static void gv_present_windowed(glide_ctx_t *c) {
    viogpu_xfer_3d_t xfer;
    BITMAPINFO bmi;
    HDC hdc;
    DWORD br = 0;

    gv_cb_flush(c, 0);
    if (!c->front_backing || !c->hwnd) return;

    g_memset(&xfer, 0, sizeof(xfer));
    xfer.ctx_id = c->virgl_ctx_id;
    xfer.res_id = c->front_res_id;
    xfer.w      = c->width;
    xfer.h      = c->height;
    xfer.d      = 1u;
    xfer.stride = c->width * 4u;
    DeviceIoControl(c->hDev, IOCTL_VIOGPU_TRANSFER_FROM_3D,
                    &xfer, sizeof(xfer), NULL, 0, &br, NULL);

    hdc = GetDC(c->hwnd);
    if (hdc) {
        g_memset(&bmi, 0, sizeof(bmi));
        bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth       = (LONG)c->width;
        bmi.bmiHeader.biHeight      = -(LONG)c->height;
        bmi.bmiHeader.biPlanes      = 1;
        bmi.bmiHeader.biBitCount    = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        SetDIBitsToDevice(hdc, 0, 0, c->width, c->height, 0, 0, 0, c->height,
                          c->front_backing, &bmi, DIB_RGB_COLORS);
        ReleaseDC(c->hwnd, hdc);
    }
}

void gv_present_front_now(glide_ctx_t *c) {
    uint8_t vb_mask = 0u;
    uint32_t prefix_dw, total_dw, scan_res;
    viogpu_submit_present_3d_t *hdr;
    DWORD br = 0;

    if (!c->win_open) return;
    gv_flush_batch(c);

    if (c->gamma_active && c->gamma_out_res_id && c->gamma_out_surf_h) {
        gv_emit_gamma_copy(c, c->front_sview_h, c->gamma_out_surf_h);
        scan_res = c->gamma_out_res_id;
    } else if (!c->windowed && c->gamma_out_res_id) {
        /* Copy front -> fixed scanout resource (gamma_out_res_id) on GPU so
         * IOCTL_VIOGPU_SUBMIT_AND_PRESENT_3D always presents the same resource ID
         * and stays on the 1-kick zero-DMA-BUF-reexport steady-state fast path! */
        cb_ensure(c, 15u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_COPY_REGION, 0u, 13u));
        cb_push(c, c->gamma_out_res_id);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, c->front_res_id);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, c->width);
        cb_push(c, c->height);
        cb_push(c, 1u);
        scan_res = c->gamma_out_res_id;
    } else {
        scan_res = c->front_res_id;
    }

    if (c->windowed) {
        gv_present_windowed(c);
        c->front_dirty = 0u;
        c->pres_epoch++;
        vxd_reap_zombies(c, 0);
        return;
    }

    prefix_dw = cb_prepend_vb_transfers(c, &vb_mask);
    total_dw = prefix_dw + c->cb_dw;

    hdr = (viogpu_submit_present_3d_t *)((uint8_t *)(c->cb - prefix_dw) - sizeof(viogpu_submit_present_3d_t));
    hdr->ctx_id     = c->virgl_ctx_id;
    hdr->size       = total_dw * 4u;
    hdr->scanout_id = 0u;
    hdr->res_id     = scan_res;
    hdr->x          = 0u;
    hdr->y          = 0u;
    hdr->width      = c->width;
    hdr->height     = c->height;

    DeviceIoControl(c->hDev, IOCTL_VIOGPU_SUBMIT_AND_PRESENT_3D,
                    hdr, sizeof(*hdr) + hdr->size, NULL, 0, &br, NULL);

    cb_commit_vb_transfers(c, vb_mask);
    c->cb_dw = 0u;
    c->scanout_bound = 1u;
    c->front_dirty = 0u;
    c->pres_epoch++;
    vxd_reap_zombies(c, 0);
}

static void dbg_append_str(char *buf, uint32_t cap, uint32_t *pos, const char *s) {
    while (*s && (*pos + 1u) < cap) buf[(*pos)++] = *s++;
    buf[*pos] = '\0';
}

static void dbg_append_u32(char *buf, uint32_t cap, uint32_t *pos, uint32_t v) {
    char tmp[12];
    uint32_t n = 0u;
    if (v == 0u) {
        if (*pos + 1u < cap) buf[(*pos)++] = '0';
        buf[*pos] = '\0';
        return;
    }
    while (v > 0u && n < 11u) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (n > 0u && (*pos + 1u) < cap) buf[(*pos)++] = tmp[--n];
    buf[*pos] = '\0';
}

static void gv_ensure_qpc_freq(glide_ctx_t *c) {
    if (c->qpc_freq == 0u) {
        LARGE_INTEGER freq_li;
        if (QueryPerformanceFrequency(&freq_li) && freq_li.QuadPart > 0) {
            c->qpc_freq = (uint64_t)freq_li.QuadPart;
        }
    }
}

static uint64_t gv_qpc_now(void) {
    LARGE_INTEGER li;
    QueryPerformanceCounter(&li);
    return (uint64_t)li.QuadPart;
}

static void gv_adapt_sleep1(glide_ctx_t *c, uint64_t dt_us) {
    if (dt_us > 6000u) {
        c->sleep1_slow_streak++;
        if (c->sleep1_slow_streak >= 2u && dt_us <= 60000u) {
            c->sleep1_max_us = (uint32_t)dt_us;
        }
    } else {
        c->sleep1_slow_streak = 0u;
        if (dt_us > c->sleep1_max_us) {
            c->sleep1_max_us = (uint32_t)dt_us;
        } else if (c->sleep1_max_us > 2000u) {
            c->sleep1_max_us -= 50u;
        }
    }
}

/* Hardware-VBlank locked pacer via host win98-compositor IVSHMEM (zero beat drift!) */
static int gv_pace_swap_hw_vbl(glide_ctx_t *c, uint32_t eff_interval, uint32_t pre_vbl_seq) {
    g_vblank_shm_t *vbl = c->vblank_shm;
    uint32_t host_per_us, target_seq;
    uint64_t now, period_qpc, est_qpc, deadline_qpc;
    int got_vbl = 0;

    if (!vbl || c->qpc_freq == 0u) return 0;
    host_per_us = vbl->vblank_period_us;
    if (host_per_us < 4000u || host_per_us > 33333u) return 0;

    period_qpc = (c->qpc_freq * (uint64_t)host_per_us) / 1000000u;
    if (period_qpc == 0u) return 0;

    now = gv_qpc_now();
    target_seq = pre_vbl_seq + 1u;
    deadline_qpc = now + period_qpc + (period_qpc >> 1) + (c->qpc_freq / 200u);

    /* Estimate next VBlank QPC so we can Sleep(1) safely up to ~3.5 ms before the edge */
    if (c->last_vblank_qpc != 0u && now < c->last_vblank_qpc + period_qpc) {
        est_qpc = c->last_vblank_qpc + period_qpc;
        while ((int32_t)(vbl->vblank_seq - target_seq) < 0) {
            uint64_t margin = (c->qpc_freq * (uint64_t)(c->sleep1_max_us + 2000u)) / 1000000u;
            if (now + margin >= est_qpc || now >= deadline_qpc) break;
            {
                uint64_t t0 = now;
                Sleep(1);
                now = gv_qpc_now();
                if (now > t0) {
                    gv_adapt_sleep1(c, ((now - t0) * 1000000u) / c->qpc_freq);
                }
            }
        }
    }

    /* Fine zero-VMEXIT RAM-poll on IVSHMEM vblank_seq until real hardware VBlank flips */
    while ((int32_t)(vbl->vblank_seq - target_seq) < 0) {
        uint32_t k;
        for (k = 0u; k < 256u; k++) {
            if ((int32_t)(vbl->vblank_seq - target_seq) >= 0) break;
            __asm__ __volatile__("pause");
        }
        now = gv_qpc_now();
        if ((int32_t)(vbl->vblank_seq - target_seq) >= 0) break;
        if (now >= deadline_qpc) break;
    }

    if ((int32_t)(vbl->vblank_seq - target_seq) >= 0) {
        c->last_vblank_qpc = now;
        got_vbl = 1;
    }

    /* If swap_interval > 1 (e.g. 30 Hz on 60 Hz), wait remaining (eff_interval - 1) periods via QPC */
    if (eff_interval > 1u) {
        uint64_t extra_target = now + period_qpc * (uint64_t)(eff_interval - 1u);
        while (now < extra_target) {
            uint64_t margin = (c->qpc_freq * (uint64_t)(c->sleep1_max_us + 1500u)) / 1000000u;
            if (now + margin < extra_target) {
                uint64_t t0 = now;
                Sleep(1);
                now = gv_qpc_now();
                if (now > t0) gv_adapt_sleep1(c, ((now - t0) * 1000000u) / c->qpc_freq);
            } else {
                uint32_t k;
                for (k = 0u; k < 256u; k++) __asm__ __volatile__("pause");
                now = gv_qpc_now();
            }
        }
        c->last_vblank_qpc = now;
    }

    c->next_swap_qpc = now + period_qpc;
    return got_vbl;
}

static void gv_pace_swap_qpc(glide_ctx_t *c, uint32_t eff_interval) {
    uint64_t now, period;

    if (eff_interval == 0u || c->qpc_freq == 0u) {
        c->next_swap_qpc = 0u;
        return;
    }

    {
        uint32_t hz = c->refresh_hz ? c->refresh_hz : 60u;
        period = (c->qpc_freq * (uint64_t)eff_interval) / (uint64_t)hz;
    }
    if (period == 0u) return;

    now = gv_qpc_now();

    /* First frame or recovery after loading hitch: anchor cleanly without catch-up burst */
    if (c->next_swap_qpc == 0u || now >= c->next_swap_qpc + period) {
        c->next_swap_qpc = now + period;
        return;
    }

    if (now < c->next_swap_qpc) {
        while (now < c->next_swap_qpc) {
            uint64_t margin = (c->qpc_freq * (uint64_t)(c->sleep1_max_us + 1500u)) / 1000000u;
            if (now + margin >= c->next_swap_qpc) break;
            {
                uint64_t t0 = now;
                Sleep(1);
                now = gv_qpc_now();
                if (now > t0) {
                    gv_adapt_sleep1(c, ((now - t0) * 1000000u) / c->qpc_freq);
                }
            }
        }
        while (now < c->next_swap_qpc) {
            uint64_t rem = c->next_swap_qpc - now;
            uint32_t k;
            if (rem * 500u > c->qpc_freq) {
                Sleep(0);
            }
            if (rem * 10000u > c->qpc_freq) {
                for (k = 0u; k < 2000u; k++) __asm__ __volatile__("pause");
            } else {
                for (k = 0u; k < 200u; k++) __asm__ __volatile__("pause");
            }
            now = gv_qpc_now();
        }
    }

    c->next_swap_qpc += period;
    if (c->next_swap_qpc <= now) {
        c->next_swap_qpc = now + period;
    }
}

void gv_swap_buffers(glide_ctx_t *c, uint32_t swap_interval) {
    uint32_t tmp_u, eff_iv, pre_vbl_seq = 0u;
    uint32_t *tmp_p;
    uint8_t tmp_b;
    int use_hw_vbl = 0, got_vbl = 0;
    uint64_t t_swap_in = 0u, t_pres_done = 0u, t_pace_done = 0u;

    if (!c->win_open) return;
    gv_ensure_qpc_freq(c);
    if (c->dbg_hitch_thresh_us != 0u && c->qpc_freq != 0u) {
        t_swap_in = gv_qpc_now();
    }

    gv_flush_batch(c);

    /* True double-buffer ping-pong swap (preserves FRONTBUFFER across swaps per test12.c!) */
    tmp_u = c->back_res_id;   c->back_res_id   = c->front_res_id;   c->front_res_id   = tmp_u;
    tmp_u = c->back_surf_h;   c->back_surf_h   = c->front_surf_h;   c->front_surf_h   = tmp_u;
    tmp_u = c->back_sview_h;  c->back_sview_h  = c->front_sview_h;  c->front_sview_h  = tmp_u;
    tmp_p = c->back_backing;  c->back_backing  = c->front_backing;  c->front_backing  = tmp_p;
    tmp_b = c->back_is_solid_clear; c->back_is_solid_clear = c->front_is_solid_clear; c->front_is_solid_clear = tmp_b;
    tmp_u = c->back_clear_bgra;     c->back_clear_bgra     = c->front_clear_bgra;     c->front_clear_bgra     = tmp_u;

    c->fb_dirty = 1u;
    c->frame_num++;

    eff_iv = (c->swap_interval_override >= 0) ? (uint32_t)c->swap_interval_override : swap_interval;
    if (eff_iv > 4u) eff_iv = 4u;

    if (!c->windowed && eff_iv > 0u && c->vblank_shm &&
        c->vblank_shm->vblank_magic == GLIDE_VBLANK_MAGIC &&
        (c->vblank_shm->vblank_flags & 1u)) {
        uint32_t host_per_us = c->vblank_shm->vblank_period_us;
        if (host_per_us >= 4000u && host_per_us <= 33333u) {
            uint32_t host_hz = (1000000u + host_per_us / 2u) / host_per_us;
            uint32_t want_hz = c->refresh_hz ? c->refresh_hz : 60u;
            if (want_hz + 5u >= host_hz && host_hz + 5u >= want_hz) {
                use_hw_vbl = 1;
                pre_vbl_seq = c->vblank_shm->vblank_seq;
            }
        }
    }

    gv_present_front_now(c);

    if (c->dbg_hitch_thresh_us != 0u && c->qpc_freq != 0u) {
        t_pres_done = gv_qpc_now();
    }

    if (use_hw_vbl) {
        got_vbl = gv_pace_swap_hw_vbl(c, eff_iv, pre_vbl_seq);
    } else if (eff_iv > 0u) {
        gv_pace_swap_qpc(c, eff_iv);
    } else {
        c->next_swap_qpc = 0u;
        c->last_vblank_qpc = 0u;
    }

    if (c->dbg_hitch_thresh_us != 0u && c->qpc_freq != 0u) {
        t_pace_done = gv_qpc_now();
        if (c->dbg_frame_start_qpc != 0u && t_pace_done > c->dbg_frame_start_qpc) {
            uint32_t tot_us = (uint32_t)(((t_pace_done - c->dbg_frame_start_qpc) * 1000000u) / c->qpc_freq);
            if (tot_us >= c->dbg_hitch_thresh_us) {
                uint32_t rnd_us = (t_swap_in > c->dbg_frame_start_qpc)
                                      ? (uint32_t)(((t_swap_in - c->dbg_frame_start_qpc) * 1000000u) / c->qpc_freq) : 0u;
                uint32_t prs_us = (t_pres_done > t_swap_in)
                                      ? (uint32_t)(((t_pres_done - t_swap_in) * 1000000u) / c->qpc_freq) : 0u;
                uint32_t pac_us = (t_pace_done > t_pres_done)
                                      ? (uint32_t)(((t_pace_done - t_pres_done) * 1000000u) / c->qpc_freq) : 0u;
                char msg[160];
                uint32_t pos = 0u;
                msg[0] = '\0';
                dbg_append_str(msg, sizeof(msg), &pos, "[glide-hitch] f=");
                dbg_append_u32(msg, sizeof(msg), &pos, c->frame_num);
                dbg_append_str(msg, sizeof(msg), &pos, " tot=");
                dbg_append_u32(msg, sizeof(msg), &pos, tot_us);
                dbg_append_str(msg, sizeof(msg), &pos, " rnd=");
                dbg_append_u32(msg, sizeof(msg), &pos, rnd_us);
                dbg_append_str(msg, sizeof(msg), &pos, " prs=");
                dbg_append_u32(msg, sizeof(msg), &pos, prs_us);
                dbg_append_str(msg, sizeof(msg), &pos, " pac=");
                dbg_append_u32(msg, sizeof(msg), &pos, pac_us);
                dbg_append_str(msg, sizeof(msg), &pos, " tex=");
                dbg_append_u32(msg, sizeof(msg), &pos, c->dbg_tex_creates);
                dbg_append_str(msg, sizeof(msg), &pos, " dir=");
                dbg_append_u32(msg, sizeof(msg), &pos, c->dbg_tex_dirty_ups);
                dbg_append_str(msg, sizeof(msg), &pos, " fs=");
                dbg_append_u32(msg, sizeof(msg), &pos, c->dbg_fs_compiles);
                dbg_append_str(msg, sizeof(msg), &pos, " zmb=");
                dbg_append_u32(msg, sizeof(msg), &pos, c->dbg_zombies_reaped);
                dbg_append_str(msg, sizeof(msg), &pos, " vbd=");
                dbg_append_u32(msg, sizeof(msg), &pos, c->dbg_vb_drains);
                dbg_append_str(msg, sizeof(msg), &pos, " vbl=");
                dbg_append_u32(msg, sizeof(msg), &pos, (uint32_t)(use_hw_vbl ? (got_vbl ? 2u : 1u) : 0u));
                dbg_append_str(msg, sizeof(msg), &pos, "\r\n");
                g_dbg_log(msg);
            }
        }
        c->dbg_frame_start_qpc = t_pace_done;
        c->dbg_tex_creates     = 0u;
        c->dbg_tex_dirty_ups   = 0u;
        c->dbg_zombies_reaped  = 0u;
        c->dbg_fs_compiles     = 0u;
        c->dbg_vb_drains       = 0u;
    }
}

/* ---- LFB Readback & Upload ---- */

void gv_readback_buffer(glide_ctx_t *c, uint32_t buf, uint32_t *out_bgra) {
    uint32_t res_id = (buf == G_BUFFER_FRONTBUFFER) ? c->front_res_id : c->back_res_id;
    uint32_t *backing = (buf == G_BUFFER_FRONTBUFFER) ? c->front_backing : c->back_backing;
    viogpu_xfer_3d_t xfer;
    DWORD br = 0;

    if (!c->win_open || !backing || !out_bgra) return;
    gv_flush_batch(c);
    gv_cb_flush(c, 0);

    g_memset(&xfer, 0, sizeof(xfer));
    xfer.ctx_id = c->virgl_ctx_id;
    xfer.res_id = res_id;
    xfer.w      = c->width;
    xfer.h      = c->height;
    xfer.d      = 1u;
    xfer.stride = c->width * 4u;
    DeviceIoControl(c->hDev, IOCTL_VIOGPU_TRANSFER_FROM_3D,
                    &xfer, sizeof(xfer), NULL, 0, &br, NULL);

    g_memcpy(out_bgra, backing, c->width * c->height * 4u);
}

void gv_readback_depth(glide_ctx_t *c, uint16_t *out_z16) {
    viogpu_xfer_3d_t xfer;
    DWORD br = 0;
    uint32_t i, npix;
    if (!c->win_open || !c->depth_backing || !out_z16) return;
    gv_flush_batch(c);
    gv_cb_flush(c, 0);

    g_memset(&xfer, 0, sizeof(xfer));
    xfer.ctx_id = c->virgl_ctx_id;
    xfer.res_id = c->depth_res_id;
    xfer.w      = c->width;
    xfer.h      = c->height;
    xfer.d      = 1u;
    xfer.stride = c->width * 4u;
    DeviceIoControl(c->hDev, IOCTL_VIOGPU_TRANSFER_FROM_3D,
                    &xfer, sizeof(xfer), NULL, 0, &br, NULL);

    npix = c->width * c->height;
    /* S8_UINT_Z24_UNORM layout: bits 31..8 = 24-bit depth, bits 7..0 = 8-bit stencil */
    for (i = 0u; i < npix; i++) {
        out_z16[i] = (uint16_t)(c->depth_backing[i] >> 16);
    }
}

void gv_upload_depth_region(glide_ctx_t *c, uint32_t dst_x, uint32_t dst_y,
                            uint32_t w, uint32_t h, const uint16_t *src_z16,
                            uint32_t src_stride_px) {
    uint32_t y, x;
    viogpu_xfer_3d_t xfer;
    DWORD br = 0;
    if (!c->win_open || !c->depth_backing || !src_z16 || w == 0u || h == 0u) return;
    if (dst_x >= c->width || dst_y >= c->height) return;
    if (dst_x + w > c->width)  w = c->width - dst_x;
    if (dst_y + h > c->height) h = c->height - dst_y;
    gv_flush_batch(c);
    gv_cb_flush(c, 0);

    for (y = 0u; y < h; y++) {
        for (x = 0u; x < w; x++) {
            uint32_t z16 = src_z16[y * src_stride_px + x];
            uint32_t z24 = (z16 << 8) | (z16 >> 8);
            c->depth_backing[(dst_y + y) * c->width + (dst_x + x)] = (z24 << 8);
        }
    }

    g_memset(&xfer, 0, sizeof(xfer));
    xfer.ctx_id    = c->virgl_ctx_id;
    xfer.res_id    = c->depth_res_id;
    xfer.x         = dst_x;
    xfer.y         = dst_y;
    xfer.w         = w;
    xfer.h         = h;
    xfer.d         = 1u;
    xfer.offset_lo = (dst_y * c->width + dst_x) * 4u;
    xfer.stride    = c->width * 4u;
    DeviceIoControl(c->hDev, IOCTL_VIOGPU_TRANSFER_TO_3D,
                    &xfer, sizeof(xfer), NULL, 0, &br, NULL);
}

void gv_upload_lfb_region(glide_ctx_t *c, uint32_t buf, uint32_t dst_x, uint32_t dst_y,
                          uint32_t w, uint32_t h, const uint32_t *src_bgra,
                          uint32_t src_stride_px, int pixel_pipe, int flip_y) {
    uint32_t dst_res  = (buf == G_BUFFER_FRONTBUFFER) ? c->front_res_id : c->back_res_id;
    uint32_t dst_surf = (buf == G_BUFFER_FRONTBUFFER) ? c->front_surf_h : c->back_surf_h;
    uint32_t y;

    if (!c->win_open || !c->lfb_stage_res_id || !c->lfb_stage_backing || w == 0u || h == 0u) return;
    if (dst_x >= c->width || dst_y >= c->height) return;
    if (dst_x + w > c->width)  w = c->width - dst_x;
    if (dst_y + h > c->height) h = c->height - dst_y;

    gv_flush_batch(c);

    /* Pack rows tightly into lfb_stage_backing[0..w*h-1] (optionally Y-flipped) */
    for (y = 0u; y < h; y++) {
        uint32_t sy = flip_y ? (h - 1u - y) : y;
        g_memcpy(c->lfb_stage_backing + y * w,
                 src_bgra + sy * src_stride_px,
                 w * 4u);
    }

    /* Upload staging rect via inline write (or COPY_TRANSFER3D for full-width/large rects) */
    cb_inline_write_2d(c, c->lfb_stage_res_id, 0u, 0u, 0u, w, h, w * 4u, c->lfb_stage_backing);

    if (!pixel_pipe) {
        /* Bypass pipeline: direct GPU copy into target color buffer */
        cb_ensure(c, 15u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_COPY_REGION, 0u, 13u));
        cb_push(c, dst_res);
        cb_push(c, 0u); cb_push(c, dst_x); cb_push(c, dst_y); cb_push(c, 0u);
        cb_push(c, c->lfb_stage_res_id);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, w);
        cb_push(c, h);
        cb_push(c, 1u);
    } else {
        /* Pixel-pipeline write: draw textured quad through active blend/alpha/depth/chroma/scissor */
        float x0 = ((float)dst_x / (float)c->width) * 2.0f - 1.0f;
        float x1 = ((float)(dst_x + w) / (float)c->width) * 2.0f - 1.0f;
        float y0 = 1.0f - ((float)dst_y / (float)c->height) * 2.0f;
        float y1 = 1.0f - ((float)(dst_y + h) / (float)c->height) * 2.0f;
        float u1 = (float)w / (float)c->width;
        float v1 = (float)h / (float)c->height;
        float z_ndc = ((float)(c->st.lfb_const_depth & 0xFFFFu) / 65535.0f) * 2.0f - 1.0f;
        float qv[16] = {
            x0, y0, 0.0f, 0.0f,
            x1, y0, u1,   0.0f,
            x0, y1, 0.0f, v1,
            x1, y1, u1,   v1
        };
        uint32_t vb_res = 0u, vb_off;
        uint32_t bl_h = gv_get_blend(c);
        uint32_t dsa_h = gv_get_dsa(c);
        uint32_t rs_h = gv_get_rs_raw(c, VGL_RS_S0_EX(0u, PIPE_FACE_NONE, PIPE_POLYGON_MODE_FILL, 0u, 0u, 0u) &
                                         ~VIRGL_RS_S0_DEPTH_CLIP);

        vb_off = vb_alloc(c, sizeof(qv), &vb_res);
        g_memcpy(c->vb_backing[c->vb_slot] + vb_off, qv, sizeof(qv));

        c->scissor_dirty = 1u;
        gv_bind_fb_vp_scissor(c);
        if (c->fs_const_dirty) gv_upload_fs_consts(c);

        /* Bind requested target surf + full-screen viewport + depth const */
        cb_ensure(c, 64u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 3u));
        cb_push(c, 1u); cb_push(c, c->depth_surf_h); cb_push(c, dst_surf);

        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_VIEWPORT_STATE, 0u, 7u));
        cb_push(c, 0u);
        cb_push(c, g_f2u((float)c->width * 0.5f));
        cb_push(c, g_f2u(-(float)c->height * 0.5f));
        cb_push(c, g_f2u(0.5f));
        cb_push(c, g_f2u((float)c->width * 0.5f));
        cb_push(c, g_f2u((float)c->height * 0.5f));
        cb_push(c, g_f2u(0.5f));

        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_BLEND, 1u)); cb_push(c, bl_h);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_DSA, 1u));   cb_push(c, dsa_h);
        if (c->st.stencil_en) {
            cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_STENCIL_REF, 0u, 1u));
            cb_push(c, (uint32_t)c->st.stencil_ref | ((uint32_t)c->st.stencil_ref << 8));
        }
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_RASTERIZER, 1u)); cb_push(c, rs_h);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u)); cb_push(c, c->quad_ve_h);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u)); cb_push(c, c->lfb_quad_vs_h); cb_push(c, PIPE_SHADER_VERTEX);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u));
        cb_push(c, (c->st.chroma_en || c->st.chroma_range_en) ? c->lfb_quad_fs_pipe_h : c->lfb_quad_fs_h);
        cb_push(c, PIPE_SHADER_FRAGMENT);

        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER, 0u, 2u + 4u));
        cb_push(c, PIPE_SHADER_VERTEX); cb_push(c, 0u);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, g_f2u(z_ndc)); cb_push(c, g_f2u(1.0f));

        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 3u));
        cb_push(c, PIPE_SHADER_FRAGMENT); cb_push(c, 0u); cb_push(c, c->lfb_stage_sview_h);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SAMPLER_STATES, 0u, 3u));
        cb_push(c, PIPE_SHADER_FRAGMENT); cb_push(c, 0u); cb_push(c, c->lfb_quad_samp_h);

        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_VERTEX_BUFFERS, 0u, 3u));
        cb_push(c, 16u); cb_push(c, vb_off); cb_push(c, vb_res);

        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u));
        cb_push(c, 0u); cb_push(c, 4u); cb_push(c, PIPE_PRIM_TRIANGLE_STRIP);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 3u); cb_push(c, 0u);

        c->bound_rt_surf = 0u; c->bound_blend = bl_h; c->bound_dsa = dsa_h; c->bound_rs = rs_h;
        c->bound_ve = c->quad_ve_h; c->bound_vs = c->lfb_quad_vs_h; c->bound_fs = 0u;
        c->bound_sview[0] = 0u; c->bound_samp[0] = 0u;
        c->fb_dirty = 1u; c->vp_dirty = 1u; c->state_dirty = 1u;
    }

    if (buf == G_BUFFER_FRONTBUFFER) {
        c->front_dirty = 1u;
        c->front_is_solid_clear = 0u;
    } else {
        c->back_is_solid_clear = 0u;
    }
}

/* ---- Device & Surface Lifecycle ---- */

int gv_init_device(glide_ctx_t *c, const char *ctx_name) {
    DWORD br = 0;
    viogpu_ctx_create_t ccreq;
    uint32_t i;

    if (c->hDev != NULL && c->hDev != INVALID_HANDLE_VALUE && c->virgl_ctx_id != 0u) {
        return 1;
    }

    c->hDev = CreateFileA("\\\\.\\VIOGPU9", GENERIC_READ | GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (c->hDev == INVALID_HANDLE_VALUE) {
        c->hDev = CreateFileA("\\\\.\\VIOGPU9.VXD", GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    }
    if (c->hDev == INVALID_HANDLE_VALUE) {
        c->hDev = NULL;
        return 0;
    }

    g_memset(&c->gpu_info, 0, sizeof(c->gpu_info));
    if (!DeviceIoControl(c->hDev, IOCTL_VIOGPU_GET_INFO, NULL, 0,
                         &c->gpu_info, sizeof(c->gpu_info), &br, NULL) ||
        !(c->gpu_info.flags & VIOGPU_FLAG_VIRGL)) {
        CloseHandle(c->hDev);
        c->hDev = NULL;
        return 0;
    }

    g_memset(&ccreq, 0, sizeof(ccreq));
    g_strcpy_s(ccreq.name, sizeof(ccreq.name), ctx_name ? ctx_name : "viogpu-glide");
    c->virgl_ctx_id = 0u;
    if (!DeviceIoControl(c->hDev, IOCTL_VIOGPU_CTX_CREATE, &ccreq, sizeof(ccreq),
                         &c->virgl_ctx_id, sizeof(c->virgl_ctx_id), &br, NULL) ||
        c->virgl_ctx_id == 0u) {
        CloseHandle(c->hDev);
        c->hDev = NULL;
        return 0;
    }

    c->cb = &c->cb_storage[GLIDE_CB_PREFIX_DW];
    c->cb_dw = 0u;
    c->next_handle = 1u;
    c->vblank_shm = NULL;
    {
        viogpu_portal_shm_t pshm;
        g_memset(&pshm, 0, sizeof(pshm));
        if (DeviceIoControl(c->hDev, IOCTL_VIOGPU_MAP_PORTAL_SHM,
                            NULL, 0, &pshm, sizeof(pshm), &br, NULL) &&
            pshm.linear_addr != 0u &&
            pshm.size_bytes >= (GLIDE_VIOTIME_SHM_OFFSET + 64u)) {
            c->vblank_shm = (g_vblank_shm_t *)(uintptr_t)(pshm.linear_addr + GLIDE_VIOTIME_SHM_OFFSET + 32u);
        }
    }

    /* Allocate virtual TMU memory (2 x 4 MB) */
    for (i = 0u; i < GLIDE_NUM_TMUS; i++) {
        if (!c->tmu_mem[i]) {
            c->tmu_mem[i] = (uint8_t *)VirtualAlloc(NULL, GLIDE_TMU_MEM_BYTES,
                                                    MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        }
    }

    return 1;
}

static void gv_destroy_cached_objects(glide_ctx_t *c) {
    uint32_t i;
    for (i = 0u; i < GLIDE_TEX_CACHE_SIZE; i++) {
        if (c->tex_cache[i].used) {
            cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_VIEW, c->tex_cache[i].sview_h);
            vxd_defer_destroy_res(c, c->tex_cache[i].res_id);
            c->tex_cache[i].used = 0u;
            c->tex_cache[i].dirty = 0u;
            c->tex_cache[i].hash_next = -1;
        }
    }
    for (i = 0u; i < GLIDE_TEX_HASH_BUCKETS; i++) c->tex_hash_head[i] = -1;
    c->tex_cache_used = 0u;
    c->tmu_last_hit[0] = -1;
    c->tmu_last_hit[1] = -1;
    c->fs_last_hit = c->blend_last_hit = c->dsa_last_hit = c->rs_last_hit = -1;
    c->samp_last_hit[0] = c->samp_last_hit[1] = -1;
    for (i = 0u; i < GLIDE_FS_CACHE_SIZE; i++) {
        if (c->fs_cache[i].used) {
            cb_destroy_obj(c, VIRGL_OBJECT_SHADER, c->fs_cache[i].handle);
            c->fs_cache[i].used = 0u;
        }
    }
    for (i = 0u; i < GLIDE_BLEND_CACHE_SIZE; i++) {
        if (c->blend_cache[i].used) {
            cb_destroy_obj(c, VIRGL_OBJECT_BLEND, c->blend_cache[i].handle);
            c->blend_cache[i].used = 0u;
        }
    }
    for (i = 0u; i < GLIDE_DSA_CACHE_SIZE; i++) {
        if (c->dsa_cache[i].used) {
            cb_destroy_obj(c, VIRGL_OBJECT_DSA, c->dsa_cache[i].handle);
            c->dsa_cache[i].used = 0u;
        }
    }
    for (i = 0u; i < GLIDE_RS_CACHE_SIZE; i++) {
        if (c->rs_cache[i].used) {
            cb_destroy_obj(c, VIRGL_OBJECT_RASTERIZER, c->rs_cache[i].handle);
            c->rs_cache[i].used = 0u;
        }
    }
    for (i = 0u; i < GLIDE_SAMP_CACHE_SIZE; i++) {
        if (c->samp_cache[i].used) {
            cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_STATE, c->samp_cache[i].handle);
            c->samp_cache[i].used = 0u;
        }
    }
}

void gv_close_surfaces(glide_ctx_t *c) {
    uint32_t i;
    DWORD br = 0;

    if (!c->win_open) return;
    gv_flush_batch(c);

    /* Free any leaked LFB lock staging buffers */
    for (i = 0u; i < 2u; i++) {
        if (c->lfb_lock[i].buf)      { HeapFree(GetProcessHeap(), 0, c->lfb_lock[i].buf); c->lfb_lock[i].buf = NULL; }
        if (c->lfb_lock[i].orig_buf) { HeapFree(GetProcessHeap(), 0, c->lfb_lock[i].orig_buf); c->lfb_lock[i].orig_buf = NULL; }
        c->lfb_lock[i].active = 0u;
    }

    /* Restore Win98 2D desktop scanout BEFORE destroying our 3D scanout resource */
    if (c->scanout_bound && c->hDev != NULL && c->hDev != INVALID_HANDLE_VALUE) {
        viogpu_scanout_req_t sreq;
        gv_cb_flush(c, 1);
        g_memset(&sreq, 0, sizeof(sreq));
        sreq.scanout_id = 0u;
        sreq.res_id     = 0u; /* 0 = restore 2D fb_res_id */
        DeviceIoControl(c->hDev, IOCTL_VIOGPU_SET_SCANOUT_RES,
                        &sreq, sizeof(sreq), NULL, 0, &br, NULL);
        c->scanout_bound = 0u;
    }

    gv_destroy_cached_objects(c);

    cb_destroy_obj(c, VIRGL_OBJECT_SURFACE,         c->back_surf_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_VIEW,    c->back_sview_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SURFACE,         c->front_surf_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_VIEW,    c->front_sview_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SURFACE,         c->gamma_out_surf_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SURFACE,         c->depth_surf_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_VIEW,    c->white_sview_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_VIEW,    c->fog_sview_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_STATE,   c->fog_samp_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_VIEW,    c->lfb_stage_sview_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_STATE,   c->lfb_quad_samp_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SHADER,          c->lfb_quad_vs_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SHADER,          c->lfb_quad_fs_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SHADER,          c->lfb_quad_fs_pipe_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SHADER,          c->clear_vs_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SHADER,          c->clear_fs_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_VIEW,    c->gamma_sview_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_STATE,   c->gamma_samp_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SHADER,          c->gamma_vs_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SHADER,          c->gamma_fs_h);
    cb_destroy_obj(c, VIRGL_OBJECT_SHADER,          c->main_vs_h);
    cb_destroy_obj(c, VIRGL_OBJECT_VERTEX_ELEMENTS, c->main_ve_h);
    cb_destroy_obj(c, VIRGL_OBJECT_VERTEX_ELEMENTS, c->quad_ve_h);

    gv_cb_flush(c, 1);
    vxd_reap_zombies(c, 1);

    vxd_destroy_res_now(c, c->back_res_id);
    vxd_destroy_res_now(c, c->front_res_id);
    vxd_destroy_res_now(c, c->gamma_out_res_id);
    vxd_destroy_res_now(c, c->depth_res_id);
    vxd_destroy_res_now(c, c->white_res_id);
    vxd_destroy_res_now(c, c->fog_res_id);
    vxd_destroy_res_now(c, c->lfb_stage_res_id);
    vxd_destroy_res_now(c, c->gamma_res_id);
    for (i = 0u; i < GLIDE_VB_RING_SLOTS; i++) {
        vxd_destroy_res_now(c, c->vb_res_id[i]);
        c->vb_res_id[i] = 0u;
        c->vb_backing[i] = NULL;
    }

    c->back_res_id = c->front_res_id = c->gamma_out_res_id = c->depth_res_id = 0u;
    c->white_res_id = c->fog_res_id = c->lfb_stage_res_id = c->gamma_res_id = 0u;
    c->back_surf_h = c->back_sview_h = c->front_surf_h = c->front_sview_h = c->gamma_out_surf_h = c->depth_surf_h = 0u;
    c->white_sview_h = c->fog_sview_h = c->fog_samp_h = 0u;
    c->lfb_stage_sview_h = c->lfb_quad_samp_h = c->lfb_quad_vs_h = c->lfb_quad_fs_h = c->lfb_quad_fs_pipe_h = 0u;
    c->clear_vs_h = c->clear_fs_h = 0u;
    c->gamma_sview_h = c->gamma_samp_h = c->gamma_vs_h = c->gamma_fs_h = 0u;
    c->main_vs_h = c->main_ve_h = c->quad_ve_h = 0u;
    c->back_backing = c->front_backing = c->depth_backing = c->lfb_stage_backing = NULL;

    c->bound_rt_surf = c->bound_blend = c->bound_dsa = c->bound_rs = 0u;
    c->bound_vs = c->bound_fs = c->bound_ve = 0u;
    c->bound_sview[0] = c->bound_sview[1] = c->bound_sview[2] = 0u;
    c->bound_samp[0]  = c->bound_samp[1]  = c->bound_samp[2]  = 0u;
    c->win_open = 0u;
}

int gv_open_surfaces(glide_ctx_t *c, uint32_t w, uint32_t h, HWND hwnd, int windowed) {
    viogpu_res_info_t ri;
    uint32_t i, white_px = 0xFFFFFFFFu;
    static const char k_main_vs[] =
        "VERT\n"
        "DCL IN[0]\n"
        "DCL IN[1]\n"
        "DCL IN[2]\n"
        "DCL IN[3]\n"
        "DCL IN[4]\n"
        "DCL OUT[0], POSITION\n"
        "DCL OUT[1], COLOR[0]\n"
        "DCL OUT[2], GENERIC[0]\n"
        "DCL OUT[3], GENERIC[1]\n"
        "DCL OUT[4], GENERIC[2]\n"
        "MOV OUT[0], IN[0]\n"
        "MOV OUT[1], IN[1]\n"
        "MOV OUT[2], IN[2]\n"
        "MOV OUT[3], IN[3]\n"
        "MOV OUT[4], IN[4]\n"
        "END\n";
    static const char k_quad_vs[] =
        "VERT\n"
        "DCL IN[0]\n"
        "DCL OUT[0], POSITION\n"
        "DCL OUT[1], GENERIC[0]\n"
        "IMM[0] FLT32 { 0.0, 1.0, 0.0, 0.0 }\n"
        "MOV OUT[0].xy, IN[0].xyyy\n"
        "MOV OUT[0].zw, IMM[0].xxxy\n"
        "MOV OUT[1].xy, IN[0].zwww\n"
        "MOV OUT[1].zw, IMM[0].xxxy\n"
        "END\n";
    static const char k_lfb_vs[] =
        "VERT\n"
        "DCL IN[0]\n"
        "DCL CONST[0][0]\n"
        "DCL OUT[0], POSITION\n"
        "DCL OUT[1], GENERIC[0]\n"
        "IMM[0] FLT32 { 0.0, 1.0, 0.0, 0.0 }\n"
        "MOV OUT[0].xy, IN[0].xyyy\n"
        "MOV OUT[0].zw, CONST[0][0].zzzw\n"
        "MOV OUT[1].xy, IN[0].zwww\n"
        "MOV OUT[1].zw, IMM[0].xxxy\n"
        "END\n";
    static const char k_clear_vs[] =
        "VERT\n"
        "DCL IN[0]\n"
        "DCL CONST[0][0]\n"
        "DCL OUT[0], POSITION\n"
        "MOV OUT[0].xy, IN[0].xyyy\n"
        "MOV OUT[0].zw, CONST[0][0].zzzw\n"
        "END\n";
    static const char k_clear_fs[] =
        "FRAG\n"
        "DCL CONST[0][0]\n"
        "DCL OUT[0], COLOR\n"
        "MOV OUT[0], CONST[0][0]\n"
        "END\n";
    static const char k_lfb_fs[] =
        "FRAG\n"
        "DCL IN[0], GENERIC[0], LINEAR\n"
        "DCL OUT[0], COLOR\n"
        "DCL SAMP[0]\n"
        "DCL SVIEW[0], 2D, FLOAT\n"
        "TEX OUT[0], IN[0], SAMP[0], 2D\n"
        "END\n";
    static const char k_lfb_fs_pipe[] =
        "FRAG\n"
        "DCL IN[0], GENERIC[0], LINEAR\n"
        "DCL OUT[0], COLOR\n"
        "DCL SAMP[0]\n"
        "DCL SVIEW[0], 2D, FLOAT\n"
        "DCL CONST[0][0..5]\n"
        "DCL TEMP[0..2]\n"
        "IMM[0] FLT32 { 0.006, -1.0, 0.0, 1.0 }\n"
        "TEX TEMP[0], IN[0], SAMP[0], 2D\n"
        "SUB TEMP[1].xyz, TEMP[0].xyzz, CONST[0][2].xyzz\n"
        "ADD TEMP[1].xyz, TEMP[1].xyzz, IMM[0].xxxx\n"
        "SUB TEMP[2].xyz, CONST[0][3].xyzz, TEMP[0].xyzz\n"
        "ADD TEMP[2].xyz, TEMP[2].xyzz, IMM[0].xxxx\n"
        "MIN TEMP[1].xyz, TEMP[1].xyzz, TEMP[2].xyzz\n"
        "MIN TEMP[1].x, TEMP[1].xxxx, TEMP[1].yyyy\n"
        "MIN TEMP[1].x, TEMP[1].xxxx, TEMP[1].zzzz\n"
        "MUL TEMP[1].x, TEMP[1].xxxx, IMM[0].yyyy\n"
        "KILL_IF TEMP[1].xxxx\n"
        "MOV OUT[0], TEMP[0]\n"
        "END\n";
    static const char k_gamma_fs[] =
        "FRAG\n"
        "DCL IN[0], GENERIC[0], LINEAR\n"
        "DCL OUT[0], COLOR\n"
        "DCL SAMP[0]\n"
        "DCL SAMP[1]\n"
        "DCL SVIEW[0], 2D, FLOAT\n"
        "DCL SVIEW[1], 2D, FLOAT\n"
        "DCL TEMP[0..2]\n"
        "IMM[0] FLT32 { 0.99609375, 0.001953125, 0.5, 1.0 }\n"
        "TEX TEMP[0], IN[0], SAMP[0], 2D\n"
        "MAD TEMP[0].xyz, TEMP[0].xyzz, IMM[0].xxxx, IMM[0].yyyy\n"
        "MOV TEMP[1].x, TEMP[0].xxxx\n"
        "MOV TEMP[1].yzw, IMM[0].zzzw\n"
        "TEX TEMP[2], TEMP[1], SAMP[1], 2D\n"
        "MOV OUT[0].x, TEMP[2].xxxx\n"
        "MOV TEMP[1].x, TEMP[0].yyyy\n"
        "TEX TEMP[2], TEMP[1], SAMP[1], 2D\n"
        "MOV OUT[0].y, TEMP[2].yyyy\n"
        "MOV TEMP[1].x, TEMP[0].zzzz\n"
        "TEX TEMP[2], TEMP[1], SAMP[1], 2D\n"
        "MOV OUT[0].z, TEMP[2].zzzz\n"
        "MOV OUT[0].w, TEMP[0].wwww\n"
        "END\n";

    if (c->win_open) gv_close_surfaces(c);
    if (!c->virgl_ctx_id) return 0;

    c->width    = w;
    c->height   = h;
    c->inv_w2   = w ? (2.0f / (float)w) : (2.0f / 640.0f);
    c->inv_h2   = h ? (2.0f / (float)h) : (2.0f / 480.0f);
    c->hwnd     = hwnd;
    c->windowed = (uint8_t)(windowed ? 1u : 0u);
    c->qpc_freq = 0u;
    c->next_swap_qpc = 0u;
    c->last_vblank_qpc = 0u;
    c->sleep1_max_us = 2000u;
    c->sleep1_slow_streak = 0u;
    c->swap_interval_override = -1;
    c->dbg_frame_start_qpc = 0u;
    c->dbg_tex_creates = 0u;
    c->dbg_tex_dirty_ups = 0u;
    c->dbg_zombies_reaped = 0u;
    c->dbg_fs_compiles = 0u;
    c->dbg_vb_drains = 0u;
    c->dbg_hitch_thresh_us = 0u; /* Opt-in via FX_GLIDE_TRACE_HITCH=<ms> */
    {
        char env_buf[16];
        if (GetEnvironmentVariableA("FX_GLIDE_SWAPINTERVAL", env_buf, sizeof(env_buf)) > 0u) {
            if (env_buf[0] >= '0' && env_buf[0] <= '4') {
                c->swap_interval_override = (int8_t)(env_buf[0] - '0');
            }
        }
        if (GetEnvironmentVariableA("FX_GLIDE_TRACE_HITCH", env_buf, sizeof(env_buf)) > 0u) {
            uint32_t ms = 0u, j = 0u;
            while (env_buf[j] >= '0' && env_buf[j] <= '9') {
                ms = ms * 10u + (uint32_t)(env_buf[j] - '0');
                j++;
            }
            c->dbg_hitch_thresh_us = ms * 1000u;
        }
    }
    c->vb_slot  = 0u;
    c->vb_cursor = 0u;
    c->vb_batch_start = 0u;
    for (i = 0u; i < GLIDE_VB_RING_SLOTS; i++) {
        c->vb_pend_start[i] = 0u;
        c->vb_pend_end[i]   = 0u;
        c->vb_slot_epoch[i] = 0u;
    }

    /* 1. Back buffer (BGRA8888, RT + SV + DISPLAY_TARGET + SCANOUT for ping-pong swap + backing) */
    if (!vxd_create_res_3d(c, VIRGL_PIPE_TEXTURE_2D, PIPE_FORMAT_B8G8R8A8_UNORM,
                           VIRGL_BIND_RENDER_TARGET | VIRGL_BIND_SAMPLER_VIEW |
                           VIRGL_BIND_DISPLAY_TARGET | VIRGL_BIND_SCANOUT,
                           w, h, 0u, w * h * 4u, &ri)) {
        goto fail;
    }
    c->back_res_id  = ri.res_id;
    c->back_backing = (uint32_t *)(uintptr_t)ri.backing_linear;

    /* 2. Front / Scanout buffer (BGRA8888, RT + SV + DISPLAY_TARGET + SCANOUT + backing) */
    if (!vxd_create_res_3d(c, VIRGL_PIPE_TEXTURE_2D, PIPE_FORMAT_B8G8R8A8_UNORM,
                           VIRGL_BIND_RENDER_TARGET | VIRGL_BIND_SAMPLER_VIEW |
                           VIRGL_BIND_DISPLAY_TARGET | VIRGL_BIND_SCANOUT,
                           w, h, 0u, w * h * 4u, &ri)) {
        goto fail;
    }
    c->front_res_id  = ri.res_id;
    c->front_backing = (uint32_t *)(uintptr_t)ri.backing_linear;

    /* 2b. Dedicated Gamma-LUT Output Scanout buffer (used only when gamma != 1.0) */
    if (!vxd_create_res_3d(c, VIRGL_PIPE_TEXTURE_2D, PIPE_FORMAT_B8G8R8A8_UNORM,
                           VIRGL_BIND_RENDER_TARGET | VIRGL_BIND_DISPLAY_TARGET | VIRGL_BIND_SCANOUT,
                           w, h, 0u, 0u, &ri)) {
        goto fail;
    }
    c->gamma_out_res_id = ri.res_id;

    /* 3. Depth-Stencil buffer (S8_UINT_Z24_UNORM, verified registered in virglrenderer 1.1.0) */
    if (!vxd_create_res_3d(c, VIRGL_PIPE_TEXTURE_2D, PIPE_FORMAT_S8_UINT_Z24_UNORM,
                           VIRGL_BIND_DEPTH_STENCIL,
                           w, h, 0u, w * h * 4u, &ri)) {
        goto fail;
    }
    c->depth_res_id  = ri.res_id;
    c->depth_backing = (uint32_t *)(uintptr_t)ri.backing_linear;

    /* 4. 1x1 White fallback texture */
    if (!vxd_create_res_3d(c, VIRGL_PIPE_TEXTURE_2D, PIPE_FORMAT_B8G8R8A8_UNORM,
                           VIRGL_BIND_SAMPLER_VIEW, 1u, 1u, 0u, 0u, &ri)) {
        goto fail;
    }
    c->white_res_id = ri.res_id;

    /* 5. 64x1 Fog Table texture (R8_UNORM) */
    if (!vxd_create_res_3d(c, VIRGL_PIPE_TEXTURE_2D, PIPE_FORMAT_R8_UNORM,
                           VIRGL_BIND_SAMPLER_VIEW, GLIDE_FOG_TABLE_SIZE, 1u, 0u, 0u, &ri)) {
        goto fail;
    }
    c->fog_res_id = ri.res_id;

    /* 6. LFB Staging texture */
    if (!vxd_create_res_3d(c, VIRGL_PIPE_TEXTURE_2D, PIPE_FORMAT_B8G8R8A8_UNORM,
                           VIRGL_BIND_SAMPLER_VIEW, w, h, 0u, w * h * 4u, &ri)) {
        goto fail;
    }
    c->lfb_stage_res_id  = ri.res_id;
    c->lfb_stage_backing = (uint32_t *)(uintptr_t)ri.backing_linear;

    /* 7. 256x1 Gamma LUT texture */
    if (!vxd_create_res_3d(c, VIRGL_PIPE_TEXTURE_2D, PIPE_FORMAT_B8G8R8A8_UNORM,
                           VIRGL_BIND_SAMPLER_VIEW, 256u, 1u, 0u, 0u, &ri)) {
        goto fail;
    }
    c->gamma_res_id = ri.res_id;

    /* 8. Triple-buffered dynamic Vertex Buffer ring */
    for (i = 0u; i < GLIDE_VB_RING_SLOTS; i++) {
        if (!vxd_create_res_3d(c, VIRGL_PIPE_BUFFER, PIPE_FORMAT_R8_UNORM,
                               VIRGL_BIND_VERTEX_BUFFER, GLIDE_VB_SLOT_BYTES, 1u, 0u,
                               GLIDE_VB_SLOT_BYTES, &ri)) {
            goto fail;
        }
        c->vb_res_id[i]  = ri.res_id;
        c->vb_backing[i] = (uint8_t *)(uintptr_t)ri.backing_linear;
    }

    /* Create surfaces, sampler views, static shaders, vertex elements */
    c->back_surf_h        = c->next_handle++;
    c->back_sview_h       = c->next_handle++;
    c->front_surf_h       = c->next_handle++;
    c->front_sview_h      = c->next_handle++;
    c->gamma_out_surf_h   = c->next_handle++;
    c->depth_surf_h       = c->next_handle++;
    c->white_sview_h      = c->next_handle++;
    c->fog_sview_h        = c->next_handle++;
    c->fog_samp_h         = c->next_handle++;
    c->lfb_stage_sview_h  = c->next_handle++;
    c->lfb_quad_samp_h    = c->next_handle++;
    c->lfb_quad_vs_h      = c->next_handle++;
    c->lfb_quad_fs_h      = c->next_handle++;
    c->lfb_quad_fs_pipe_h = c->next_handle++;
    c->clear_vs_h         = c->next_handle++;
    c->clear_fs_h         = c->next_handle++;
    c->gamma_sview_h      = c->next_handle++;
    c->gamma_samp_h       = c->next_handle++;
    c->gamma_vs_h         = c->next_handle++;
    c->gamma_fs_h         = c->next_handle++;
    c->main_vs_h          = c->next_handle++;
    c->main_ve_h          = c->next_handle++;
    c->quad_ve_h          = c->next_handle++;

    {
        uint32_t swiz_xyzw = PIPE_SWIZZLE_X | (PIPE_SWIZZLE_Y << 3) |
                             (PIPE_SWIZZLE_Z << 6) | (PIPE_SWIZZLE_W << 9);
        uint32_t swiz_xxxx = PIPE_SWIZZLE_X | (PIPE_SWIZZLE_X << 3) |
                             (PIPE_SWIZZLE_X << 6) | (PIPE_SWIZZLE_X << 9);

        cb_ensure(c, 160u);
        /* Back & Front Surfaces + Gamma Out + Depth Surface */
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, 5u));
        cb_push(c, c->back_surf_h);  cb_push(c, c->back_res_id);  cb_push(c, PIPE_FORMAT_B8G8R8A8_UNORM); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, 5u));
        cb_push(c, c->front_surf_h); cb_push(c, c->front_res_id); cb_push(c, PIPE_FORMAT_B8G8R8A8_UNORM); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, 5u));
        cb_push(c, c->gamma_out_surf_h); cb_push(c, c->gamma_out_res_id); cb_push(c, PIPE_FORMAT_B8G8R8A8_UNORM); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, 5u));
        cb_push(c, c->depth_surf_h); cb_push(c, c->depth_res_id); cb_push(c, PIPE_FORMAT_S8_UINT_Z24_UNORM); cb_push(c, 0u); cb_push(c, 0u);

        /* Sampler Views */
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_VIEW, 6u));
        cb_push(c, c->back_sview_h); cb_push(c, c->back_res_id);
        cb_push(c, PIPE_FORMAT_B8G8R8A8_UNORM | (VIRGL_PIPE_TEXTURE_2D << 24)); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, swiz_xyzw);

        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_VIEW, 6u));
        cb_push(c, c->front_sview_h); cb_push(c, c->front_res_id);
        cb_push(c, PIPE_FORMAT_B8G8R8A8_UNORM | (VIRGL_PIPE_TEXTURE_2D << 24)); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, swiz_xyzw);

        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_VIEW, 6u));
        cb_push(c, c->white_sview_h); cb_push(c, c->white_res_id);
        cb_push(c, PIPE_FORMAT_B8G8R8A8_UNORM | (VIRGL_PIPE_TEXTURE_2D << 24)); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, swiz_xyzw);

        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_VIEW, 6u));
        cb_push(c, c->fog_sview_h); cb_push(c, c->fog_res_id);
        cb_push(c, PIPE_FORMAT_R8_UNORM | (VIRGL_PIPE_TEXTURE_2D << 24)); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, swiz_xxxx);

        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_VIEW, 6u));
        cb_push(c, c->lfb_stage_sview_h); cb_push(c, c->lfb_stage_res_id);
        cb_push(c, PIPE_FORMAT_B8G8R8A8_UNORM | (VIRGL_PIPE_TEXTURE_2D << 24)); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, swiz_xyzw);

        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_VIEW, 6u));
        cb_push(c, c->gamma_sview_h); cb_push(c, c->gamma_res_id);
        cb_push(c, PIPE_FORMAT_B8G8R8A8_UNORM | (VIRGL_PIPE_TEXTURE_2D << 24)); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, swiz_xyzw);

        /* Fog Sampler (LINEAR + CLAMP_TO_EDGE) */
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_STATE, 9u));
        cb_push(c, c->fog_samp_h);
        cb_push(c, VGL_SAMP_S0(PIPE_TEX_WRAP_CLAMP_TO_EDGE, PIPE_TEX_WRAP_CLAMP_TO_EDGE,
                               PIPE_TEX_FILTER_LINEAR, PIPE_TEX_MIPFILTER_NONE, PIPE_TEX_FILTER_LINEAR));
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);

        /* LFB & Gamma Samplers (NEAREST + CLAMP_TO_EDGE) */
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_STATE, 9u));
        cb_push(c, c->lfb_quad_samp_h);
        cb_push(c, VGL_SAMP_S0(PIPE_TEX_WRAP_CLAMP_TO_EDGE, PIPE_TEX_WRAP_CLAMP_TO_EDGE,
                               PIPE_TEX_FILTER_NEAREST, PIPE_TEX_MIPFILTER_NONE, PIPE_TEX_FILTER_NEAREST));
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);

        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_STATE, 9u));
        cb_push(c, c->gamma_samp_h);
        cb_push(c, VGL_SAMP_S0(PIPE_TEX_WRAP_CLAMP_TO_EDGE, PIPE_TEX_WRAP_CLAMP_TO_EDGE,
                               PIPE_TEX_FILTER_NEAREST, PIPE_TEX_MIPFILTER_NONE, PIPE_TEX_FILTER_NEAREST));
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);

        /* Main Vertex Elements (5 x R32G32B32A32_FLOAT = 80 bytes) */
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u + 5u * 4u));
        cb_push(c, c->main_ve_h);
        for (i = 0u; i < 5u; i++) {
            cb_push(c, i * 16u);
            cb_push(c, 0u);
            cb_push(c, 0u);
            cb_push(c, PIPE_FORMAT_R32G32B32A32_FLOAT);
        }

        /* Quad Vertex Elements (1 x R32G32B32A32_FLOAT = 16 bytes) */
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u + 4u));
        cb_push(c, c->quad_ve_h);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, PIPE_FORMAT_R32G32B32A32_FLOAT);
    }

    /* Static shaders */
    cb_create_shader(c, c->main_vs_h,          PIPE_SHADER_VERTEX,   k_main_vs);
    cb_create_shader(c, c->lfb_quad_vs_h,      PIPE_SHADER_VERTEX,   k_lfb_vs);
    cb_create_shader(c, c->lfb_quad_fs_h,      PIPE_SHADER_FRAGMENT, k_lfb_fs);
    cb_create_shader(c, c->lfb_quad_fs_pipe_h, PIPE_SHADER_FRAGMENT, k_lfb_fs_pipe);
    cb_create_shader(c, c->clear_vs_h,         PIPE_SHADER_VERTEX,   k_clear_vs);
    cb_create_shader(c, c->clear_fs_h,         PIPE_SHADER_FRAGMENT, k_clear_fs);
    cb_create_shader(c, c->gamma_vs_h,         PIPE_SHADER_VERTEX,   k_quad_vs);
    cb_create_shader(c, c->gamma_fs_h,         PIPE_SHADER_FRAGMENT, k_gamma_fs);

    /* Upload 1x1 white texture */
    cb_inline_write_2d(c, c->white_res_id, 0u, 0u, 0u, 1u, 1u, 4u, &white_px);

    c->win_open       = 1u;
    c->fb_dirty       = 1u;
    c->vp_dirty       = 1u;
    c->scissor_dirty  = 1u;
    c->fs_const_dirty = 1u;
    c->fog_table_dirty = 1u;
    c->state_dirty    = 1u;
    c->scanout_bound  = 0u;
    c->front_dirty    = 0u;

    /* Unconditionally clear back buffer + depth + front buffer */
    {
        union { double d; uint32_t u[2]; } dz;
        dz.d = 1.0;
        cb_ensure(c, 32u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 3u));
        cb_push(c, 1u); cb_push(c, c->depth_surf_h); cb_push(c, c->back_surf_h);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CLEAR, 0u, 8u));
        cb_push(c, PIPE_CLEAR_COLOR0 | PIPE_CLEAR_DEPTH | PIPE_CLEAR_STENCIL);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, dz.u[0]); cb_push(c, dz.u[1]); cb_push(c, 0u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_COPY_REGION, 0u, 13u));
        cb_push(c, c->front_res_id);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, c->back_res_id);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, w); cb_push(c, h); cb_push(c, 1u);
        c->bound_rt_surf = c->back_surf_h;
        c->back_is_solid_clear = 1u; c->back_clear_bgra = 0u;
        c->front_is_solid_clear = 1u; c->front_clear_bgra = 0u;
    }
    gv_cb_flush(c, 0);

    return 1;

fail:
    c->win_open = 1u;
    gv_close_surfaces(c);
    return 0;
}

void gv_shutdown_device(glide_ctx_t *c) {
    uint32_t i;
    DWORD br = 0;

    if (c->win_open) gv_close_surfaces(c);

    if (c->virgl_ctx_id && c->hDev != NULL && c->hDev != INVALID_HANDLE_VALUE) {
        uint32_t cid = c->virgl_ctx_id;
        DeviceIoControl(c->hDev, IOCTL_VIOGPU_CTX_DESTROY, &cid, sizeof(cid), NULL, 0, &br, NULL);
        c->virgl_ctx_id = 0u;
    }

    if (c->hDev != NULL && c->hDev != INVALID_HANDLE_VALUE) {
        CloseHandle(c->hDev);
        c->hDev = NULL;
    }

    for (i = 0u; i < GLIDE_NUM_TMUS; i++) {
        if (c->tmu_mem[i]) {
            VirtualFree(c->tmu_mem[i], 0, MEM_RELEASE);
            c->tmu_mem[i] = NULL;
        }
    }
}
