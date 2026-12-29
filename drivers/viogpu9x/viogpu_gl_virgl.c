/*
 * viogpu_gl_virgl.c - Clean-Room MIT VirGL 3D Hardware Backend for OpenGL 1.5 ICD
 *
 * Implements:
 *   - Freestanding CRT/math helpers (zero MSVCRT dependency)
 *   - \\.\VIOGPU9 Ring-3 IOCTL transport + triple-buffered dynamic VB/IB ring
 *   - Dual present path:
 *       * Fullscreen zero-readback 1-kick IOCTL_VIOGPU_SUBMIT_AND_PRESENT_3D + IVSHMEM VBL9 VSync
 *       * Windowed GDI SetDIBitsToDevice (natively clipped by Win98 window manager)
 *   - Procedural Fixed-Function TGSI Vertex & Fragment Shader compilers + LRU caches:
 *       * 8 hardware lights, ColorMaterial, LocalViewer, SeparateSpecular, 6 ClipPlanes
 *       * 4 texture units, Texture Matrices, TexGen (OBJ/EYE_LINEAR, SPHERE/REFLECT/NORMAL_MAP)
 *       * GL 1.1 TexEnv + full GL_ARB_texture_env_combine (DOT3, INTERPOLATE, scale 1/2/4)
 *       * Linear/Exp/Exp2 Fog + FogCoord + AlphaTest + Two-Sided Stencil + LogicOp
 *   - Complete Texture upload/subimage/mipmap/S3TC/CopyTexImage/ReadPixels/DrawPixels
 *   - FBO (GL_EXT_framebuffer_object) & Occlusion Queries (GL_ARB_occlusion_query)
 *
 * SPDX-License-Identifier: MIT
 */
#include "viogpu_gl.h"

/* IVSHMEM VBL9 header (shared with win98-compositor & glide2x/3x) */
#define VGL_VBL_SHM_OFFSET 0x00F04020u
#define VGL_VBL_MAGIC      0x394C4256u /* 'VBL9' */

/* Extra VirGL constants */
#ifndef PIPE_PRIM_LINE_LOOP
#define PIPE_PRIM_LINE_LOOP 2u
#endif
#ifndef PIPE_TEXTURE_1D
#define PIPE_TEXTURE_1D     1u
#endif
#ifndef PIPE_TEXTURE_2D
#define PIPE_TEXTURE_2D     2u
#endif
#ifndef PIPE_TEXTURE_CUBE
#define PIPE_TEXTURE_CUBE   4u
#endif
#ifndef PIPE_BUFFER
#define PIPE_BUFFER         0u
#endif

#define VGL_BIND_DEPTH_STENCIL  (1u << 0)
#define VGL_BIND_RENDER_TARGET  (1u << 1)
#define VGL_BIND_SAMPLER_VIEW   (1u << 3)
#define VGL_BIND_VERTEX_BUFFER  (1u << 4)
#define VGL_BIND_INDEX_BUFFER   (1u << 5)
#define VGL_BIND_SCANOUT        (1u << 18)

/* =========================================================================
 * Freestanding CRT, Heap & Math Helpers
 * ========================================================================= */
void vgl_memset(void *dst, uint8_t val, uint32_t n) {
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

void vgl_memcpy(void *dst, const void *src, uint32_t n) {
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

void vgl_memmove(void *dst, const void *src, uint32_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d == s || n == 0u) return;
    if (d < s) { while (n--) *d++ = *s++; }
    else { d += n; s += n; while (n--) *--d = *--s; }
}

uint32_t vgl_strlen(const char *s) {
    uint32_t n = 0u;
    if (!s) return 0u;
    while (s[n]) n++;
    return n;
}

int vgl_strcmp(const char *a, const char *b) {
    while (*a && (*a == *b)) { a++; b++; }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

void *vgl_alloc(uint32_t bytes) {
    if (bytes == 0u) bytes = 1u;
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes);
}

void *vgl_realloc(void *ptr, uint32_t bytes) {
    if (!ptr) return vgl_alloc(bytes);
    if (bytes == 0u) { vgl_free(ptr); return NULL; }
    return HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, ptr, bytes);
}

void vgl_free(void *ptr) {
    if (ptr) HeapFree(GetProcessHeap(), 0, ptr);
}

float vgl_sqrtf(float x) {
    float res;
    if (x <= 0.0f) return 0.0f;
    __asm__ __volatile__ ("sqrtss %1, %0" : "=x"(res) : "x"(x));
    return res;
}

float vgl_sinf(float x) {
    const float TWO_PI = 6.2831853071795864769f;
    const float PI     = 3.1415926535897932385f;
    const float HALF_PI = 1.5707963267948966192f;
    int k = (int)(x / TWO_PI);
    float r = x - (float)k * TWO_PI;
    float r2;
    if (r > PI) r -= TWO_PI;
    else if (r < -PI) r += TWO_PI;
    if (r > HALF_PI) r = PI - r;
    else if (r < -HALF_PI) r = -PI - r;
    r2 = r * r;
    return r * (1.0f + r2 * (-0.16666667f + r2 * (0.0083333310f + r2 * (-0.0001984090f + r2 * 0.0000027526f))));
}

float vgl_cosf(float x) {
    return vgl_sinf(x + 1.5707963267948966192f);
}

float vgl_expf(float x) {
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

static float vgl_logf(float x) {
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

float vgl_powf(float base, float e) {
    if (base <= 0.0f) return (e == 0.0f) ? 1.0f : 0.0f;
    return vgl_expf(e * vgl_logf(base));
}

void vgl_dbg(vgl_ctx_t *c, const char *s) {
    DWORD br = 0;
    uint32_t n;
    if (!c || !s || c->hDev == INVALID_HANDLE_VALUE || c->hDev == NULL) return;
    n = vgl_strlen(s) + 1u;
    if (n > 256u) n = 256u;
    DeviceIoControl(c->hDev, IOCTL_VIOGPU_DBG_LOG, (LPVOID)s, n, NULL, 0, &br, NULL);
}

/* =========================================================================
 * Low-Level VxD IOCTL & Command Buffer Helpers
 * ========================================================================= */
static int vxd_create_res(vgl_ctx_t *c, uint32_t target, uint32_t fmt, uint32_t bind,
                          uint32_t w, uint32_t h, uint32_t array_sz, uint32_t last_level,
                          uint32_t backing_sz, viogpu_res_info_t *out) {
    viogpu_res_create_3d_t req;
    viogpu_ctx_res_t att;
    DWORD br = 0;
    vgl_memset(&req, 0, sizeof(req));
    req.target       = target;
    req.format       = fmt;
    req.bind         = bind;
    req.width        = w;
    req.height       = h;
    req.depth        = 1u;
    req.array_size   = array_sz ? array_sz : 1u;
    req.last_level   = last_level;
    req.nr_samples   = 0u;
    req.flags        = 0u;
    req.backing_size = backing_sz;
    vgl_memset(out, 0, sizeof(*out));
    if (!DeviceIoControl(c->hDev, IOCTL_VIOGPU_RES_CREATE_3D,
                         &req, sizeof(req), out, sizeof(*out), &br, NULL) || out->res_id == 0u) {
        return 0;
    }
    att.ctx_id = c->virgl_ctx_id;
    att.res_id = out->res_id;
    if (!DeviceIoControl(c->hDev, IOCTL_VIOGPU_CTX_ATTACH, &att, sizeof(att), NULL, 0, &br, NULL)) {
        uint32_t rid = out->res_id;
        DeviceIoControl(c->hDev, IOCTL_VIOGPU_RES_UNREF, &rid, sizeof(rid), NULL, 0, &br, NULL);
        out->res_id = 0u;
        return 0;
    }
    return 1;
}

static void vxd_destroy_res_now(vgl_ctx_t *c, uint32_t res_id) {
    viogpu_ctx_res_t det;
    DWORD br = 0;
    if (!res_id || !c || c->hDev == INVALID_HANDLE_VALUE || c->hDev == NULL) return;
    det.ctx_id = c->virgl_ctx_id;
    det.res_id = res_id;
    DeviceIoControl(c->hDev, IOCTL_VIOGPU_CTX_DETACH, &det, sizeof(det), NULL, 0, &br, NULL);
    DeviceIoControl(c->hDev, IOCTL_VIOGPU_RES_UNREF, &res_id, sizeof(res_id), NULL, 0, &br, NULL);
}

static void vxd_defer_destroy(vgl_ctx_t *c, uint32_t res_id) {
    if (!res_id) return;
    if (c->zombie_n >= VGL_ZOMBIE_MAX) {
        vgl_hw_flush(c, 1);
        for (uint32_t i = 0u; i < c->zombie_n; i++) vxd_destroy_res_now(c, c->zombies[i].res_id);
        c->zombie_n = 0u;
    }
    c->zombies[c->zombie_n].res_id = res_id;
    c->zombies[c->zombie_n].epoch  = c->pres_epoch;
    c->zombie_n++;
}

static void vxd_reap_zombies(vgl_ctx_t *c, int force_all) {
    uint32_t i, keep = 0u, reaped = 0u;
    if (c->zombie_n == 0u) return;
    for (i = 0u; i < c->zombie_n; i++) {
        if (force_all || (reaped < 4u && (c->pres_epoch - c->zombies[i].epoch) >= 3u)) {
            vxd_destroy_res_now(c, c->zombies[i].res_id);
            reaped++;
        } else {
            c->zombies[keep++] = c->zombies[i];
        }
    }
    c->zombie_n = keep;
}

static inline void cb_push(vgl_ctx_t *c, uint32_t v) {
    c->cb[c->cb_dw++] = v;
}

static void cb_ensure(vgl_ctx_t *c, uint32_t need_dw) {
    if (c->cb_dw + need_dw >= VGL_CB_MAX_DW) {
        vgl_hw_flush(c, 0);
    }
}

static void cb_destroy_obj(vgl_ctx_t *c, uint32_t obj_type, uint32_t handle) {
    if (!handle) return;
    cb_ensure(c, 2u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_DESTROY_OBJECT, obj_type, 1u));
    cb_push(c, handle);
}

static void cb_create_surface(vgl_ctx_t *c, uint32_t handle, uint32_t res_id, uint32_t fmt, uint32_t level, uint32_t layer) {
    cb_ensure(c, 6u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, 5u));
    cb_push(c, handle);
    cb_push(c, res_id);
    cb_push(c, fmt);
    cb_push(c, level);
    cb_push(c, (layer & 0xFFFFu) | ((layer & 0xFFFFu) << 16));
}

static HANDLE g_shared_hdev = INVALID_HANDLE_VALUE;
static LONG   g_shared_hdev_refs = 0;

static HANDLE vxd_open_raw(void) {
    HANDLE h = CreateFileA("\\\\.\\VIOGPU9", GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        h = CreateFileA("\\\\.\\VIOGPU9.VXD", GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    }
    return h;
}

int vgl_hw_probe_virgl(void) {
    HANDLE h;
    viogpu_info_t info;
    DWORD br = 0;
    int ok = 0;
    if (g_shared_hdev != INVALID_HANDLE_VALUE) {
        vgl_memset(&info, 0, sizeof(info));
        if (DeviceIoControl(g_shared_hdev, IOCTL_VIOGPU_GET_INFO, NULL, 0, &info, sizeof(info), &br, NULL) &&
            (info.flags & VIOGPU_FLAG_VIRGL)) {
            return 1;
        }
    }
    h = vxd_open_raw();
    if (h == INVALID_HANDLE_VALUE) return 0;
    vgl_memset(&info, 0, sizeof(info));
    if (DeviceIoControl(h, IOCTL_VIOGPU_GET_INFO, NULL, 0, &info, sizeof(info), &br, NULL) &&
        (info.flags & VIOGPU_FLAG_VIRGL)) {
        ok = 1;
    }
    CloseHandle(h);
    return ok;
}

static HANDLE vxd_acquire_shared_dev(void) {
    if (g_shared_hdev == INVALID_HANDLE_VALUE) {
        HANDLE h = vxd_open_raw();
        if (h == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
        g_shared_hdev = h;
    }
    InterlockedIncrement(&g_shared_hdev_refs);
    return g_shared_hdev;
}

static void vxd_release_shared_dev(HANDLE h) {
    if (h == INVALID_HANDLE_VALUE || h == NULL) return;
    if (h == g_shared_hdev) {
        if (InterlockedDecrement(&g_shared_hdev_refs) <= 0) {
            g_shared_hdev_refs = 0;
            g_shared_hdev = INVALID_HANDLE_VALUE;
            CloseHandle(h);
        }
    } else {
        CloseHandle(h);
    }
}

static void cb_create_sview(vgl_ctx_t *c, uint32_t handle, uint32_t res_id, uint32_t fmt,
                            uint32_t target, uint32_t first_lvl, uint32_t last_lvl,
                            uint32_t last_layer, uint32_t swz0, uint32_t swz1, uint32_t swz2, uint32_t swz3) {
    /* Verified vs virglrenderer-1.1.0 vrend_renderer.c:2733-2736:
     *   val0 = first_layer | (last_layer << 16)
     *   val1 = first_level | (last_level << 8) */
    uint32_t fmt_word = (fmt & 0xFFFFFFu) | ((target & 0xFFu) << 24);
    uint32_t swz = (swz0 & 7u) | ((swz1 & 7u) << 3) | ((swz2 & 7u) << 6) | ((swz3 & 7u) << 9);
    cb_ensure(c, 7u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_VIEW, 6u));
    cb_push(c, handle);
    cb_push(c, res_id);
    cb_push(c, fmt_word);
    cb_push(c, (0u & 0xFFFFu) | ((last_layer & 0xFFFFu) << 16));
    cb_push(c, (first_lvl & 0xFFu) | ((last_lvl & 0xFFu) << 8));
    cb_push(c, swz);
}

static void cb_create_shader(vgl_ctx_t *c, uint32_t handle, uint32_t type, const char *tgsi) {
    uint32_t slen = vgl_strlen(tgsi) + 1u;
    uint32_t text_dw = (slen + 3u) >> 2;
    uint32_t i;
    cb_ensure(c, 6u + text_dw);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SHADER, 5u + text_dw));
    cb_push(c, handle);
    cb_push(c, type);
    cb_push(c, slen);
    cb_push(c, 2048u);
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

/* Emit prefix COPY_TRANSFER3D commands right BEFORE c->cb for dirty VB/IB slices */
static uint32_t cb_prepend_ring_transfers(vgl_ctx_t *c, uint32_t *out_vb_mask, uint32_t *out_ib_mask) {
    uint32_t slots = 0u, i;
    uint32_t vmask = 0u, imask = 0u;
    for (i = 0u; i < VGL_VB_RING_COUNT; i++) {
        if (c->vb_off[i] > c->vb_sent[i]) { vmask |= (1u << i); slots++; }
        if (c->ib_off[i] > c->ib_sent[i]) { imask |= (1u << i); slots++; }
    }
    *out_vb_mask = vmask;
    *out_ib_mask = imask;
    if (slots == 0u) return 0u;
    {
        uint32_t prefix_dw = slots * 15u;
        uint32_t *p = c->cb - prefix_dw;
        for (i = 0u; i < VGL_VB_RING_COUNT; i++) {
            if (vmask & (1u << i)) {
                uint32_t off = c->vb_sent[i];
                uint32_t len = c->vb_off[i] - off;
                *p++ = VIRGL_CMD0(VIRGL_CCMD_COPY_TRANSFER3D, 0u, 14u);
                *p++ = c->vb_res[i];
                *p++ = 0u; *p++ = 0u; *p++ = len; *p++ = 0u; /* level, usage, stride, layer_stride */
                *p++ = off; *p++ = 0u; *p++ = 0u;            /* x, y, z */
                *p++ = len; *p++ = 1u; *p++ = 1u;            /* w, h, d */
                *p++ = c->vb_res[i];                         /* src_res_handle */
                *p++ = off;                                  /* src_res_offset */
                *p++ = VIRGL_COPY_TRANSFER3D_FLAGS_SYNCHRONIZED;
            }
            if (imask & (1u << i)) {
                uint32_t off = c->ib_sent[i];
                uint32_t len = c->ib_off[i] - off;
                *p++ = VIRGL_CMD0(VIRGL_CCMD_COPY_TRANSFER3D, 0u, 14u);
                *p++ = c->ib_res[i];
                *p++ = 0u; *p++ = 0u; *p++ = len; *p++ = 0u; /* level, usage, stride, layer_stride */
                *p++ = off; *p++ = 0u; *p++ = 0u;            /* x, y, z */
                *p++ = len; *p++ = 1u; *p++ = 1u;            /* w, h, d */
                *p++ = c->ib_res[i];                         /* src_res_handle */
                *p++ = off;                                  /* src_res_offset */
                *p++ = VIRGL_COPY_TRANSFER3D_FLAGS_SYNCHRONIZED;
            }
        }
        return prefix_dw;
    }
}

static void cb_commit_ring_transfers(vgl_ctx_t *c, uint32_t vmask, uint32_t imask) {
    uint32_t i;
    for (i = 0u; i < VGL_VB_RING_COUNT; i++) {
        if (vmask & (1u << i)) c->vb_sent[i] = c->vb_off[i];
        if (imask & (1u << i)) c->ib_sent[i] = c->ib_off[i];
    }
}

void vgl_hw_flush(vgl_ctx_t *c, int sync) {
    uint32_t vmask = 0u, imask = 0u, prefix_dw, total_dw;
    viogpu_submit_3d_t *hdr;
    DWORD br = 0;
    if (!c || c->hDev == INVALID_HANDLE_VALUE || !c->cb) return;
    prefix_dw = cb_prepend_ring_transfers(c, &vmask, &imask);
    total_dw = prefix_dw + c->cb_dw;
    if (total_dw == 0u && !sync) return;

    hdr = (viogpu_submit_3d_t *)((uint8_t *)(c->cb - prefix_dw) - sizeof(viogpu_submit_3d_t));
    hdr->ctx_id = c->virgl_ctx_id | (sync ? VIOGPU_SUBMIT_F_SYNC : 0u);
    hdr->size   = total_dw * 4u;
    DeviceIoControl(c->hDev, IOCTL_VIOGPU_SUBMIT_3D,
                    hdr, sizeof(*hdr) + hdr->size, NULL, 0, &br, NULL);
    cb_commit_ring_transfers(c, vmask, imask);
    c->cb_dw = 0u;
}

/* =========================================================================
 * TGSI String Builder (Heap/Static Buffer — Zero Stack Bloat!)
 * ========================================================================= */
typedef struct tgsi_buf {
    char    *p;
    uint32_t len;
    uint32_t cap;
} tgsi_buf_t;

#define VGL_TGSI_SCRATCH_SZ 32768u

static void tb_init(vgl_ctx_t *c, tgsi_buf_t *tb) {
    tb->p = c->tgsi_scratch;
    tb->len = 0u;
    tb->cap = VGL_TGSI_SCRATCH_SZ - 1u;
    tb->p[0] = '\0';
}

static void tb_str(tgsi_buf_t *tb, const char *s) {
    while (*s && tb->len < tb->cap) tb->p[tb->len++] = *s++;
    tb->p[tb->len] = '\0';
}

static void tb_uint(tgsi_buf_t *tb, uint32_t v) {
    char tmp[12];
    int n = 0;
    if (v == 0u) { tb_str(tb, "0"); return; }
    while (v > 0u) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (n > 0) {
        if (tb->len < tb->cap) tb->p[tb->len++] = tmp[--n];
    }
    tb->p[tb->len] = '\0';
}

static void tb_reg(tgsi_buf_t *tb, const char *kind, uint32_t idx, const char *swz) {
    tb_str(tb, kind); tb_str(tb, "["); tb_uint(tb, idx); tb_str(tb, "]");
    if (swz && swz[0]) { tb_str(tb, "."); tb_str(tb, swz); }
}

/* =========================================================================
 * Procedural Fixed-Function TGSI Vertex Shader Compiler
 *
 * Inputs:
 *   IN[0] = pos (x,y,z,w)
 *   IN[1] = normal.xyz, fog_coord.w
 *   IN[2] = color (r,g,b,a)
 *   IN[3] = secondary_color (r,g,b,a)
 *   IN[4..7] = tc0..tc3 (s,t,r,q)
 *
 * VS Constant Buffer (CONST[0..101]):
 *   0..3   : MVP rows 0..3
 *   4..7   : MV rows 0..3
 *   8..10  : NormalMatrix rows 0..2 (.w of 8 = rescale_factor)
 *   11..26 : TexMat[0..3] rows 0..3
 *   27..32 : ClipPlanes[0..5] (eye space)
 *   33     : scene_ambient (rgb), 0
 *   34     : mat_ambient (rgba)
 *   35     : mat_diffuse (rgba)
 *   36     : mat_specular (rgb), shininess (w)
 *   37     : mat_emission (rgba)
 *   38..85 : Lights 0..7 (6 vec4s each: amb, diff, spec, pos, spot_dir+coscut, atten+spotexp)
 *   86..101: TexGen planes (4 units x 4 coords)
 * ========================================================================= */
/* Exact constant vector count needed by VS (prevents host vrend uniform buffer over-read!) */
static uint32_t vgl_vs_const_count(const vgl_vs_key_t *key) {
    if ((key->flags & (1u << 0)) && (key->flags & (1u << 4))) return 106u; /* two-sided lighting mat[1] at 102..105 */
    if (key->tex_gen_key[0] != 0u || key->tex_gen_key[1] != 0u) return 102u;
    if (key->flags & (1u << 0)) return 86u;
    if ((key->flags >> 9) & 0x3Fu) return 33u;
    if (key->tex_mat_mask != 0u) return 27u;
    return 11u;
}

static void emit_lighting_pass(tgsi_buf_t *tb, const vgl_vs_key_t *key,
                               int is_back, uint32_t mat_base, int use_cmat,
                               uint32_t out_prim_idx, int sep_spec, uint32_t out_scol_idx) {
    uint32_t l;
    const char *nrm_src = is_back ? "-TEMP[2]" : "TEMP[2]";

    tb_str(tb, "MOV TEMP[10], "); tb_reg(tb, "CONST", mat_base + 0u, NULL); tb_str(tb, "\n");
    tb_str(tb, "MOV TEMP[11], "); tb_reg(tb, "CONST", mat_base + 1u, NULL); tb_str(tb, "\n");
    tb_str(tb, "MOV TEMP[12], "); tb_reg(tb, "CONST", mat_base + 2u, NULL); tb_str(tb, "\n");
    tb_str(tb, "MOV TEMP[13], "); tb_reg(tb, "CONST", mat_base + 3u, NULL); tb_str(tb, "\n");
    if (use_cmat) {
        if (key->cmat_mode == 0u || key->cmat_mode == 1u) tb_str(tb, "MOV TEMP[10], IN[2]\n");
        if (key->cmat_mode == 0u || key->cmat_mode == 2u) tb_str(tb, "MOV TEMP[11], IN[2]\n");
        if (key->cmat_mode == 3u) tb_str(tb, "MOV TEMP[12].xyz, IN[2]\n");
        if (key->cmat_mode == 4u) tb_str(tb, "MOV TEMP[13], IN[2]\n");
    }
    tb_str(tb, "MAD TEMP[4].xyz, TEMP[10], CONST[33], TEMP[13]\n");
    tb_str(tb, "MOV TEMP[4].w, TEMP[11].wwww\n");
    tb_str(tb, "MOV TEMP[5], IMM[0].xxxx\n");

    for (l = 0u; l < VGL_MAX_LIGHTS; l++) {
        uint32_t lb;
        int is_pos, is_spot;
        if (!(key->light_mask & (1u << l))) continue;
        lb = 38u + l * 6u;
        is_pos  = (key->light_mask & (1u << (8u + l))) != 0u;
        is_spot = (key->light_mask & (1u << (16u + l))) != 0u;

        if (!is_pos) {
            tb_str(tb, "MOV TEMP[7].xyz, "); tb_reg(tb, "CONST", lb + 3u, NULL); tb_str(tb, "\n");
            tb_str(tb, "MOV TEMP[8].x, IMM[0].yyyy\n");
        } else {
            tb_str(tb, "SUB TEMP[7].xyz, "); tb_reg(tb, "CONST", lb + 3u, NULL); tb_str(tb, ", TEMP[1]\n");
            tb_str(tb, "DP3 TEMP[3].x, TEMP[7], TEMP[7]\n");
            tb_str(tb, "MAX TEMP[3].x, TEMP[3].xxxx, IMM[1].xxxx\n");
            tb_str(tb, "RSQ TEMP[3].y, TEMP[3].xxxx\n");
            tb_str(tb, "MUL TEMP[7].xyz, TEMP[7], TEMP[3].yyyy\n");
            tb_str(tb, "MUL TEMP[3].z, TEMP[3].xxxx, TEMP[3].yyyy\n");
            tb_str(tb, "MAD TEMP[8].x, "); tb_reg(tb, "CONST", lb + 5u, "zzzz"); tb_str(tb, ", TEMP[3].xxxx, ");
            tb_reg(tb, "CONST", lb + 5u, "xxxx"); tb_str(tb, "\n");
            tb_str(tb, "MAD TEMP[8].x, "); tb_reg(tb, "CONST", lb + 5u, "yyyy"); tb_str(tb, ", TEMP[3].zzzz, TEMP[8].xxxx\n");
            tb_str(tb, "MAX TEMP[8].x, TEMP[8].xxxx, IMM[1].xxxx\n");
            tb_str(tb, "RCP TEMP[8].x, TEMP[8].xxxx\n");
            if (is_spot) {
                tb_str(tb, "DP3 TEMP[3].w, -TEMP[7], "); tb_reg(tb, "CONST", lb + 4u, NULL); tb_str(tb, "\n");
                tb_str(tb, "SGE TEMP[3].z, TEMP[3].wwww, "); tb_reg(tb, "CONST", lb + 4u, "wwww"); tb_str(tb, "\n");
                tb_str(tb, "MAX TEMP[3].w, TEMP[3].wwww, IMM[1].xxxx\n");
                tb_str(tb, "POW TEMP[3].w, TEMP[3].wwww, "); tb_reg(tb, "CONST", lb + 5u, "wwww"); tb_str(tb, "\n");
                tb_str(tb, "MUL TEMP[3].w, TEMP[3].wwww, TEMP[3].zzzz\n");
                tb_str(tb, "MUL TEMP[8].x, TEMP[8].xxxx, TEMP[3].wwww\n");
            }
        }

        /* N dot L -> TEMP[8].y */
        tb_str(tb, "DP3 TEMP[8].y, "); tb_str(tb, nrm_src); tb_str(tb, ", TEMP[7]\n");
        tb_str(tb, "MAX TEMP[8].y, TEMP[8].yyyy, IMM[0].xxxx\n");

        /* Half-vector H = normalize(L + V) -> TEMP[9], N dot H -> TEMP[8].z (clamped >= 1e-5 to avoid pow(0,0) NaN!) */
        tb_str(tb, "ADD TEMP[9].xyz, TEMP[7], TEMP[6]\n");
        tb_str(tb, "DP3 TEMP[3].x, TEMP[9], TEMP[9]\n");
        tb_str(tb, "MAX TEMP[3].x, TEMP[3].xxxx, IMM[1].xxxx\n");
        tb_str(tb, "RSQ TEMP[3].x, TEMP[3].xxxx\n");
        tb_str(tb, "MUL TEMP[9].xyz, TEMP[9], TEMP[3].xxxx\n");
        tb_str(tb, "DP3 TEMP[8].z, "); tb_str(tb, nrm_src); tb_str(tb, ", TEMP[9]\n");
        tb_str(tb, "MAX TEMP[8].z, TEMP[8].zzzz, IMM[1].xxxx\n");
        tb_str(tb, "SLT TEMP[8].w, IMM[0].xxxx, TEMP[8].yyyy\n");
        tb_str(tb, "POW TEMP[3].y, TEMP[8].zzzz, TEMP[12].wwww\n");
        tb_str(tb, "MUL TEMP[8].z, TEMP[3].yyyy, TEMP[8].wwww\n");

        tb_str(tb, "MUL TEMP[9].xyz, TEMP[10], "); tb_reg(tb, "CONST", lb + 0u, NULL); tb_str(tb, "\n");
        tb_str(tb, "MUL TEMP[3].xyz, TEMP[11], "); tb_reg(tb, "CONST", lb + 1u, NULL); tb_str(tb, "\n");
        tb_str(tb, "MAD TEMP[9].xyz, TEMP[3], TEMP[8].yyyy, TEMP[9]\n");
        tb_str(tb, "MAD TEMP[4].xyz, TEMP[9], TEMP[8].xxxx, TEMP[4]\n");

        tb_str(tb, "MUL TEMP[3].xyz, TEMP[12], "); tb_reg(tb, "CONST", lb + 2u, NULL); tb_str(tb, "\n");
        tb_str(tb, "MUL TEMP[3].xyz, TEMP[3], TEMP[8].zzzz\n");
        if (sep_spec && !is_back) {
            tb_str(tb, "MAD TEMP[5].xyz, TEMP[3], TEMP[8].xxxx, TEMP[5]\n");
        } else {
            tb_str(tb, "MAD TEMP[4].xyz, TEMP[3], TEMP[8].xxxx, TEMP[4]\n");
        }
    }

    tb_str(tb, "MOV_SAT "); tb_reg(tb, "OUT", out_prim_idx, NULL); tb_str(tb, ", TEMP[4]\n");
    if (sep_spec && !is_back) {
        tb_str(tb, "MOV_SAT "); tb_reg(tb, "OUT", out_scol_idx, NULL); tb_str(tb, ", TEMP[5]\n");
    }
}

static uint32_t vgl_get_vs(vgl_ctx_t *c, const vgl_vs_key_t *key) {
    uint32_t i, best = 0u, best_lru = 0xFFFFFFFFu;
    tgsi_buf_t tb;
    int need_lighting   = (key->flags & (1u << 0)) != 0u;
    int need_norm       = (key->flags & (1u << 1)) != 0u;
    int need_rescale    = (key->flags & (1u << 2)) != 0u;
    int local_viewer    = (key->flags & (1u << 3)) != 0u;
    int two_side        = (key->flags & (1u << 4)) != 0u;
    int sep_spec        = (key->flags & (1u << 5)) != 0u;
    int color_mat_front = (key->flags & (1u << 6)) != 0u;
    int color_mat_back  = (key->flags & (1u << 15)) != 0u;
    int need_fog        = (key->flags & (1u << 7)) != 0u;
    int use_fog_coord   = (key->flags & (1u << 8)) != 0u;
    uint32_t clip_mask  = (key->flags >> 9) & 0x3Fu;
    int has_texgen      = (key->tex_gen_key[0] != 0u || key->tex_gen_key[1] != 0u);
    int need_eye_pos    = need_lighting || (need_fog && !use_fog_coord) || (clip_mask != 0u) || has_texgen;
    int need_eye_norm   = need_lighting || has_texgen;
    uint32_t out_idx = 0u, vs_const_n = vgl_vs_const_count(key);
    uint32_t out_pos, out_col, out_bcol = 0u, out_scol = 0u, out_tc[VGL_MAX_TEX_UNITS], out_fog = 0u, out_clip0 = 0u, out_clip1 = 0u;
    uint32_t u, cc;

    for (i = 0u; i < VGL_VS_CACHE_SIZE; i++) {
        if (c->vs_cache[i].used &&
            c->vs_cache[i].key.flags          == key->flags &&
            c->vs_cache[i].key.light_mask     == key->light_mask &&
            c->vs_cache[i].key.cmat_mode      == key->cmat_mode &&
            c->vs_cache[i].key.tex_gen_key[0] == key->tex_gen_key[0] &&
            c->vs_cache[i].key.tex_gen_key[1] == key->tex_gen_key[1] &&
            c->vs_cache[i].key.tex_active     == key->tex_active &&
            c->vs_cache[i].key.tex_mat_mask   == key->tex_mat_mask) {
            c->vs_cache[i].lru = ++c->lru_clock;
            return c->vs_cache[i].handle;
        }
        if (!c->vs_cache[i].used) { best = i; best_lru = 0u; }
        else if (c->vs_cache[i].lru < best_lru) { best_lru = c->vs_cache[i].lru; best = i; }
    }

    if (c->vs_cache[best].used) {
        if (c->cur_vs_h == c->vs_cache[best].handle) c->cur_vs_h = 0u;
        cb_destroy_obj(c, VIRGL_OBJECT_SHADER, c->vs_cache[best].handle);
    }

    tb_init(c, &tb);
    tb_str(&tb, "VERT\n");
    for (i = 0u; i < 8u; i++) { tb_str(&tb, "DCL IN["); tb_uint(&tb, i); tb_str(&tb, "]\n"); }

    out_pos = out_idx++; tb_str(&tb, "DCL OUT["); tb_uint(&tb, out_pos); tb_str(&tb, "], POSITION\n");
    out_col = out_idx++; tb_str(&tb, "DCL OUT["); tb_uint(&tb, out_col); tb_str(&tb, "], COLOR\n");
    if (need_lighting && two_side) {
        out_bcol = out_idx++;
        tb_str(&tb, "DCL OUT["); tb_uint(&tb, out_bcol); tb_str(&tb, "], BCOLOR\n");
    }
    if (sep_spec) {
        out_scol = out_idx++;
        tb_str(&tb, "DCL OUT["); tb_uint(&tb, out_scol); tb_str(&tb, "], GENERIC[4]\n");
    }
    for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) {
        out_tc[u] = 0u;
        if (key->tex_active & (1u << u)) {
            out_tc[u] = out_idx++;
            tb_str(&tb, "DCL OUT["); tb_uint(&tb, out_tc[u]); tb_str(&tb, "], GENERIC["); tb_uint(&tb, u); tb_str(&tb, "]\n");
        }
    }
    if (need_fog) {
        out_fog = out_idx++;
        tb_str(&tb, "DCL OUT["); tb_uint(&tb, out_fog); tb_str(&tb, "], GENERIC[5]\n");
    }
    /* Always declare CLIPDIST[0] whenever ANY clip plane (including 4 or 5) is enabled! */
    if (clip_mask != 0u) {
        out_clip0 = out_idx++;
        tb_str(&tb, "DCL OUT["); tb_uint(&tb, out_clip0); tb_str(&tb, "], CLIPDIST[0]\n");
    }
    if (clip_mask & 0x30u) {
        out_clip1 = out_idx++;
        tb_str(&tb, "DCL OUT["); tb_uint(&tb, out_clip1); tb_str(&tb, "], CLIPDIST[1]\n");
    }

    tb_str(&tb, "DCL CONST[0.."); tb_uint(&tb, vs_const_n - 1u); tb_str(&tb, "]\n");
    tb_str(&tb, "DCL TEMP[0..15]\n");
    tb_str(&tb, "IMM[0] FLT32 { 0.0, 1.0, 0.5, 2.0 }\n");
    tb_str(&tb, "IMM[1] FLT32 { 0.00001, 128.0, 0.0, 1.0 }\n");

    /* TEMP[0] = clip pos = MVP * IN[0] */
    tb_str(&tb, "DP4 TEMP[0].x, IN[0], CONST[0]\n");
    tb_str(&tb, "DP4 TEMP[0].y, IN[0], CONST[1]\n");
    tb_str(&tb, "DP4 TEMP[0].z, IN[0], CONST[2]\n");
    tb_str(&tb, "DP4 TEMP[0].w, IN[0], CONST[3]\n");
    tb_str(&tb, "MOV OUT[0], TEMP[0]\n");

    /* TEMP[1] = eye pos = MV * IN[0] */
    if (need_eye_pos) {
        tb_str(&tb, "DP4 TEMP[1].x, IN[0], CONST[4]\n");
        tb_str(&tb, "DP4 TEMP[1].y, IN[0], CONST[5]\n");
        tb_str(&tb, "DP4 TEMP[1].z, IN[0], CONST[6]\n");
        tb_str(&tb, "DP4 TEMP[1].w, IN[0], CONST[7]\n");
    }

    /* TEMP[2].xyz = eye normal */
    if (need_eye_norm) {
        tb_str(&tb, "DP3 TEMP[2].x, IN[1], CONST[8]\n");
        tb_str(&tb, "DP3 TEMP[2].y, IN[1], CONST[9]\n");
        tb_str(&tb, "DP3 TEMP[2].z, IN[1], CONST[10]\n");
        tb_str(&tb, "MOV TEMP[2].w, IMM[0].xxxx\n");
        if (need_norm) {
            tb_str(&tb, "DP3 TEMP[3].x, TEMP[2], TEMP[2]\n");
            tb_str(&tb, "MAX TEMP[3].x, TEMP[3].xxxx, IMM[1].xxxx\n");
            tb_str(&tb, "RSQ TEMP[3].x, TEMP[3].xxxx\n");
            tb_str(&tb, "MUL TEMP[2].xyz, TEMP[2], TEMP[3].xxxx\n");
        } else if (need_rescale) {
            tb_str(&tb, "MUL TEMP[2].xyz, TEMP[2], CONST[8].wwww\n");
        }
    }

    /* Primary & Secondary (& Back) Color */
    if (!need_lighting) {
        tb_str(&tb, "MOV OUT[1], IN[2]\n");
        if (sep_spec) {
            tb_str(&tb, "MOV "); tb_reg(&tb, "OUT", out_scol, NULL); tb_str(&tb, ", IN[3]\n");
        }
    } else {
        /* TEMP[6].xyz = eye vector V (normalized -peye for local_viewer, else (0,0,1)) */
        if (local_viewer) {
            tb_str(&tb, "MOV TEMP[6].xyz, -TEMP[1]\n");
            tb_str(&tb, "DP3 TEMP[3].x, TEMP[6], TEMP[6]\n");
            tb_str(&tb, "MAX TEMP[3].x, TEMP[3].xxxx, IMM[1].xxxx\n");
            tb_str(&tb, "RSQ TEMP[3].x, TEMP[3].xxxx\n");
            tb_str(&tb, "MUL TEMP[6].xyz, TEMP[6], TEMP[3].xxxx\n");
        } else {
            tb_str(&tb, "MOV TEMP[6].xyz, IMM[0].xxyx\n"); /* (0,0,1) */
        }
        emit_lighting_pass(&tb, key, 0, 34u, color_mat_front, out_col, sep_spec, out_scol);
        if (two_side) {
            emit_lighting_pass(&tb, key, 1, 102u, color_mat_back, out_bcol, 0, 0u);
        }
    }

    /* Texture Coordinates + TexGen + Texture Matrix */
    for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) {
        uint32_t tgk;
        if (!(key->tex_active & (1u << u))) continue;
        tgk = (key->tex_gen_key[u >> 1] >> ((u & 1u) * 16u)) & 0xFFFFu;
        tb_str(&tb, "MOV TEMP[14], "); tb_reg(&tb, "IN", 4u + u, NULL); tb_str(&tb, "\n");
        if (tgk != 0u) {
            /* Precompute reflection vector in TEMP[15] if any coord uses SPHERE or REFLECTION_MAP */
            int need_refl = 0;
            for (cc = 0u; cc < 4u; cc++) {
                uint32_t gm = (tgk >> (cc * 4u)) & 0xFu;
                if (gm == 3u || gm == 4u) need_refl = 1;
            }
            if (need_refl) {
                /* u_eye = normalize(TEMP[1].xyz), r = u - 2*dot(n,u)*n -> TEMP[15] */
                tb_str(&tb, "DP3 TEMP[3].x, TEMP[1], TEMP[1]\n");
                tb_str(&tb, "MAX TEMP[3].x, TEMP[3].xxxx, IMM[1].xxxx\n");
                tb_str(&tb, "RSQ TEMP[3].x, TEMP[3].xxxx\n");
                tb_str(&tb, "MUL TEMP[15].xyz, TEMP[1], TEMP[3].xxxx\n");
                tb_str(&tb, "DP3 TEMP[3].y, TEMP[2], TEMP[15]\n");
                tb_str(&tb, "MUL TEMP[3].y, TEMP[3].yyyy, IMM[0].wwww\n");
                tb_str(&tb, "MAD TEMP[15].xyz, -TEMP[2], TEMP[3].yyyy, TEMP[15]\n");
                /* Sphere-map m = 2*sqrt(rx^2 + ry^2 + (rz+1)^2) -> TEMP[15].w */
                tb_str(&tb, "MOV TEMP[3].xyz, TEMP[15]\n");
                tb_str(&tb, "ADD TEMP[3].z, TEMP[3].zzzz, IMM[0].yyyy\n");
                tb_str(&tb, "DP3 TEMP[3].w, TEMP[3], TEMP[3]\n");
                tb_str(&tb, "MAX TEMP[3].w, TEMP[3].wwww, IMM[1].xxxx\n");
                tb_str(&tb, "RSQ TEMP[3].w, TEMP[3].wwww\n");
                tb_str(&tb, "MUL TEMP[15].w, TEMP[3].wwww, IMM[0].zzzz\n"); /* 1 / m = 0.5 * rsq */
            }
            for (cc = 0u; cc < 4u; cc++) {
                static const char *cm[4] = { "x", "y", "z", "w" };
                static const char *s4[4] = { "xxxx", "yyyy", "zzzz", "wwww" };
                uint32_t gm = (tgk >> (cc * 4u)) & 0xFu;
                uint32_t pconst = 86u + u * 4u + cc;
                if (gm == 1u) { /* OBJECT_LINEAR */
                    tb_str(&tb, "DP4 TEMP[14]."); tb_str(&tb, cm[cc]); tb_str(&tb, ", IN[0], ");
                    tb_reg(&tb, "CONST", pconst, NULL); tb_str(&tb, "\n");
                } else if (gm == 2u) { /* EYE_LINEAR */
                    tb_str(&tb, "DP4 TEMP[14]."); tb_str(&tb, cm[cc]); tb_str(&tb, ", TEMP[1], ");
                    tb_reg(&tb, "CONST", pconst, NULL); tb_str(&tb, "\n");
                } else if (gm == 3u && cc < 2u) { /* SPHERE_MAP */
                    tb_str(&tb, "MAD TEMP[14]."); tb_str(&tb, cm[cc]); tb_str(&tb, ", TEMP[15].");
                    tb_str(&tb, s4[cc]); tb_str(&tb, ", TEMP[15].wwww, IMM[0].zzzz\n");
                } else if (gm == 4u && cc < 3u) { /* REFLECTION_MAP */
                    tb_str(&tb, "MOV TEMP[14]."); tb_str(&tb, cm[cc]); tb_str(&tb, ", TEMP[15].");
                    tb_str(&tb, s4[cc]); tb_str(&tb, "\n");
                } else if (gm == 5u && cc < 3u) { /* NORMAL_MAP */
                    tb_str(&tb, "MOV TEMP[14]."); tb_str(&tb, cm[cc]); tb_str(&tb, ", TEMP[2].");
                    tb_str(&tb, s4[cc]); tb_str(&tb, "\n");
                }
            }
        }
        if (key->tex_mat_mask & (1u << u)) {
            uint32_t mb = 11u + u * 4u;
            tb_str(&tb, "DP4 "); tb_reg(&tb, "OUT", out_tc[u], "x"); tb_str(&tb, ", TEMP[14], "); tb_reg(&tb, "CONST", mb + 0u, NULL); tb_str(&tb, "\n");
            tb_str(&tb, "DP4 "); tb_reg(&tb, "OUT", out_tc[u], "y"); tb_str(&tb, ", TEMP[14], "); tb_reg(&tb, "CONST", mb + 1u, NULL); tb_str(&tb, "\n");
            tb_str(&tb, "DP4 "); tb_reg(&tb, "OUT", out_tc[u], "z"); tb_str(&tb, ", TEMP[14], "); tb_reg(&tb, "CONST", mb + 2u, NULL); tb_str(&tb, "\n");
            tb_str(&tb, "DP4 "); tb_reg(&tb, "OUT", out_tc[u], "w"); tb_str(&tb, ", TEMP[14], "); tb_reg(&tb, "CONST", mb + 3u, NULL); tb_str(&tb, "\n");
        } else {
            tb_str(&tb, "MOV "); tb_reg(&tb, "OUT", out_tc[u], NULL); tb_str(&tb, ", TEMP[14]\n");
        }
    }

    /* Fog distance */
    if (need_fog) {
        if (use_fog_coord) {
            tb_str(&tb, "MOV "); tb_reg(&tb, "OUT", out_fog, "x"); tb_str(&tb, ", |IN[1].wwww|\n");
        } else {
            tb_str(&tb, "MOV "); tb_reg(&tb, "OUT", out_fog, "x"); tb_str(&tb, ", |TEMP[1].zzzz|\n");
        }
        tb_str(&tb, "MOV "); tb_reg(&tb, "OUT", out_fog, "yzw"); tb_str(&tb, ", IMM[0].xxxx\n");
    }

    /* User Clip Planes 0..5 */
    if (clip_mask != 0u) {
        static const char *cm[4] = { "x", "y", "z", "w" };
        for (i = 0u; i < 4u; i++) {
            if (clip_mask & (1u << i)) {
                tb_str(&tb, "DP4 "); tb_reg(&tb, "OUT", out_clip0, cm[i]);
                tb_str(&tb, ", TEMP[1], "); tb_reg(&tb, "CONST", 27u + i, NULL); tb_str(&tb, "\n");
            } else {
                tb_str(&tb, "MOV "); tb_reg(&tb, "OUT", out_clip0, cm[i]); tb_str(&tb, ", IMM[0].yyyy\n");
            }
        }
    }
    if (clip_mask & 0x30u) {
        static const char *cm[2] = { "x", "y" };
        for (i = 0u; i < 2u; i++) {
            if (clip_mask & (1u << (4u + i))) {
                tb_str(&tb, "DP4 "); tb_reg(&tb, "OUT", out_clip1, cm[i]);
                tb_str(&tb, ", TEMP[1], "); tb_reg(&tb, "CONST", 31u + i, NULL); tb_str(&tb, "\n");
            } else {
                tb_str(&tb, "MOV "); tb_reg(&tb, "OUT", out_clip1, cm[i]); tb_str(&tb, ", IMM[0].yyyy\n");
            }
        }
        tb_str(&tb, "MOV "); tb_reg(&tb, "OUT", out_clip1, "zw"); tb_str(&tb, ", IMM[0].yyyy\n");
    }

    tb_str(&tb, "END\n");

    c->vs_cache[best].used   = 1u;
    c->vs_cache[best].lru    = ++c->lru_clock;
    c->vs_cache[best].key    = *key;
    c->vs_cache[best].handle = ++c->next_obj_h;
    cb_create_shader(c, c->vs_cache[best].handle, PIPE_SHADER_VERTEX, tb.p);
    return c->vs_cache[best].handle;
}

/* =========================================================================
 * Procedural Fixed-Function TGSI Fragment Shader Compiler
 *
 * FS Constant Buffer (CONST[0..7]):
 *   0..3 : env_color[0..3]
 *   4    : fog_color
 *   5    : (fog_end, 1/(fog_end-fog_start), fog_density, 1.44269504)
 *   6    : (0.0, 0.5, 1.0, 2.0)
 *   7    : (4.0, -0.5, 0.0, 1.0)
 *
 * Temps:
 *   TEMP[0]    : current running color (PREVIOUS)
 *   TEMP[1..4] : sampled texels for units 0..3
 *   TEMP[5..7] : combine arg0, arg1, arg2
 *   TEMP[8]    : scratch
 * ========================================================================= */
static void emit_combine_arg(tgsi_buf_t *tb, uint32_t dst_tmp, uint32_t unit,
                             uint8_t src_code, uint8_t op_code, int alpha_only) {
    const char *src_reg = "TEMP[0]";
    char sbuf[16];
    /* src_code: 0=TEXTURE, 1=CONSTANT, 2=PRIMARY, 3=PREVIOUS, 4..7=TEXTURE0..3 */
    if (src_code == 0u) {
        sbuf[0]='T';sbuf[1]='E';sbuf[2]='M';sbuf[3]='P';sbuf[4]='[';sbuf[5]=(char)('1'+unit);sbuf[6]=']';sbuf[7]='\0';
        src_reg = sbuf;
    } else if (src_code == 1u) {
        sbuf[0]='C';sbuf[1]='O';sbuf[2]='N';sbuf[3]='S';sbuf[4]='T';sbuf[5]='[';sbuf[6]=(char)('0'+unit);sbuf[7]=']';sbuf[8]='\0';
        src_reg = sbuf;
    } else if (src_code == 2u) {
        src_reg = "IN[0]";
    } else if (src_code == 3u) {
        src_reg = "TEMP[0]";
    } else if (src_code >= 4u && src_code <= 7u) {
        uint32_t su = src_code - 4u;
        sbuf[0]='T';sbuf[1]='E';sbuf[2]='M';sbuf[3]='P';sbuf[4]='[';sbuf[5]=(char)('1'+su);sbuf[6]=']';sbuf[7]='\0';
        src_reg = sbuf;
    }

    /* op_code: 0=SRC_COLOR, 1=ONE_MINUS_SRC_COLOR, 2=SRC_ALPHA, 3=ONE_MINUS_SRC_ALPHA */
    if (alpha_only) {
        if (op_code == 3u) {
            tb_str(tb, "SUB "); tb_reg(tb, "TEMP", dst_tmp, "w"); tb_str(tb, ", CONST[6].zzzz, ");
            tb_str(tb, src_reg); tb_str(tb, ".wwww\n");
        } else {
            tb_str(tb, "MOV "); tb_reg(tb, "TEMP", dst_tmp, "w"); tb_str(tb, ", ");
            tb_str(tb, src_reg); tb_str(tb, ".wwww\n");
        }
    } else {
        if (op_code == 0u) {
            tb_str(tb, "MOV "); tb_reg(tb, "TEMP", dst_tmp, "xyz"); tb_str(tb, ", "); tb_str(tb, src_reg); tb_str(tb, "\n");
        } else if (op_code == 1u) {
            tb_str(tb, "SUB "); tb_reg(tb, "TEMP", dst_tmp, "xyz"); tb_str(tb, ", CONST[6].zzzz, "); tb_str(tb, src_reg); tb_str(tb, "\n");
        } else if (op_code == 2u) {
            tb_str(tb, "MOV "); tb_reg(tb, "TEMP", dst_tmp, "xyz"); tb_str(tb, ", "); tb_str(tb, src_reg); tb_str(tb, ".wwww\n");
        } else {
            tb_str(tb, "SUB "); tb_reg(tb, "TEMP", dst_tmp, "xyz"); tb_str(tb, ", CONST[6].zzzz, "); tb_str(tb, src_reg); tb_str(tb, ".wwww\n");
        }
    }
}

static uint32_t vgl_get_fs(vgl_ctx_t *c, const vgl_fs_key_t *key) {
    uint32_t i, u, best = 0u, best_lru = 0xFFFFFFFFu;
    tgsi_buf_t tb;
    uint32_t in_idx = 0u, in_tc[VGL_MAX_TEX_UNITS], in_scol = 0u, in_fog = 0u;

    for (i = 0u; i < VGL_FS_CACHE_SIZE; i++) {
        if (c->fs_cache[i].used) {
            const uint8_t *a = (const uint8_t *)&c->fs_cache[i].key;
            const uint8_t *b = (const uint8_t *)key;
            uint32_t k;
            for (k = 0u; k < sizeof(vgl_fs_key_t) && a[k] == b[k]; k++) {}
            if (k == sizeof(vgl_fs_key_t)) {
                c->fs_cache[i].lru = ++c->lru_clock;
                return c->fs_cache[i].handle;
            }
            if (c->fs_cache[i].lru < best_lru) { best_lru = c->fs_cache[i].lru; best = i; }
        } else {
            best = i; best_lru = 0u;
        }
    }

    if (c->fs_cache[best].used) {
        if (c->cur_fs_h == c->fs_cache[best].handle) c->cur_fs_h = 0u;
        cb_destroy_obj(c, VIRGL_OBJECT_SHADER, c->fs_cache[best].handle);
    }

    tb_init(c, &tb);
    tb_str(&tb, "FRAG\n");
    tb_str(&tb, "DCL IN[0], COLOR, COLOR\n");
    in_idx = 1u;
    if (key->sep_spec) {
        in_scol = in_idx++;
        tb_str(&tb, "DCL IN["); tb_uint(&tb, in_scol); tb_str(&tb, "], GENERIC[4], COLOR\n");
    }
    for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) {
        in_tc[u] = 0u;
        if (key->tex_kind[u] != 0u) {
            in_tc[u] = in_idx++;
            tb_str(&tb, "DCL IN["); tb_uint(&tb, in_tc[u]); tb_str(&tb, "], GENERIC["); tb_uint(&tb, u); tb_str(&tb, "], PERSPECTIVE\n");
            tb_str(&tb, "DCL SAMP["); tb_uint(&tb, u); tb_str(&tb, "]\n");
        }
    }
    if (key->fog_mode != 0u) {
        in_fog = in_idx++;
        tb_str(&tb, "DCL IN["); tb_uint(&tb, in_fog); tb_str(&tb, "], GENERIC[5], PERSPECTIVE\n");
    }
    tb_str(&tb, "DCL OUT[0], COLOR\n");
    tb_str(&tb, "DCL CONST[0..7]\n");
    tb_str(&tb, "DCL TEMP[0..9]\n");

    /* Start with primary color */
    tb_str(&tb, "MOV TEMP[0], IN[0]\n");

    /* Sample all active texture units into TEMP[1..4] */
    for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) {
        if (key->tex_kind[u] == 0u) continue;
        if (key->tex_kind[u] == 1u) {
            tb_str(&tb, "TXP "); tb_reg(&tb, "TEMP", 1u + u, NULL); tb_str(&tb, ", ");
            tb_reg(&tb, "IN", in_tc[u], NULL); tb_str(&tb, ", SAMP["); tb_uint(&tb, u); tb_str(&tb, "], 1D\n");
        } else if (key->tex_kind[u] == 3u) {
            tb_str(&tb, "TEX "); tb_reg(&tb, "TEMP", 1u + u, NULL); tb_str(&tb, ", ");
            tb_reg(&tb, "IN", in_tc[u], NULL); tb_str(&tb, ", SAMP["); tb_uint(&tb, u); tb_str(&tb, "], CUBE\n");
        } else {
            tb_str(&tb, "TXP "); tb_reg(&tb, "TEMP", 1u + u, NULL); tb_str(&tb, ", ");
            tb_reg(&tb, "IN", in_tc[u], NULL); tb_str(&tb, ", SAMP["); tb_uint(&tb, u); tb_str(&tb, "], 2D\n");
        }
    }

    /* Apply TexEnv per active unit in order 0..3 */
    for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) {
        uint8_t em = key->env_mode[u];
        uint8_t fk = key->tex_fmt_kind[u]; /* 0=RGBA,1=RGB,2=ALPHA,3=LUM,4=LUM_A,5=INTENSITY */
        if (key->tex_kind[u] == 0u) continue;

        if (em == 0u) { /* GL_MODULATE */
            if (fk == 2u) { /* ALPHA: C = Cp, A = Ap * At */
                tb_str(&tb, "MUL TEMP[0].w, TEMP[0].wwww, "); tb_reg(&tb, "TEMP", 1u + u, "wwww"); tb_str(&tb, "\n");
            } else if (fk == 1u || fk == 3u) { /* RGB / LUM: C = Cp * Ct, A = Ap */
                tb_str(&tb, "MUL TEMP[0].xyz, TEMP[0], "); tb_reg(&tb, "TEMP", 1u + u, NULL); tb_str(&tb, "\n");
            } else { /* RGBA / LUM_A / INTENSITY */
                tb_str(&tb, "MUL TEMP[0], TEMP[0], "); tb_reg(&tb, "TEMP", 1u + u, NULL); tb_str(&tb, "\n");
            }
        } else if (em == 3u) { /* GL_REPLACE */
            if (fk == 2u) {
                tb_str(&tb, "MOV TEMP[0].w, "); tb_reg(&tb, "TEMP", 1u + u, "wwww"); tb_str(&tb, "\n");
            } else if (fk == 1u || fk == 3u) {
                tb_str(&tb, "MOV TEMP[0].xyz, "); tb_reg(&tb, "TEMP", 1u + u, NULL); tb_str(&tb, "\n");
            } else {
                tb_str(&tb, "MOV TEMP[0], "); tb_reg(&tb, "TEMP", 1u + u, NULL); tb_str(&tb, "\n");
            }
        } else if (em == 1u) { /* GL_DECAL */
            if (fk == 1u) {
                tb_str(&tb, "MOV TEMP[0].xyz, "); tb_reg(&tb, "TEMP", 1u + u, NULL); tb_str(&tb, "\n");
            } else {
                tb_str(&tb, "LRP TEMP[0].xyz, "); tb_reg(&tb, "TEMP", 1u + u, "wwww"); tb_str(&tb, ", ");
                tb_reg(&tb, "TEMP", 1u + u, NULL); tb_str(&tb, ", TEMP[0]\n");
            }
        } else if (em == 2u) { /* GL_BLEND */
            if (fk == 2u) {
                tb_str(&tb, "MUL TEMP[0].w, TEMP[0].wwww, "); tb_reg(&tb, "TEMP", 1u + u, "wwww"); tb_str(&tb, "\n");
            } else {
                tb_str(&tb, "LRP TEMP[0].xyz, "); tb_reg(&tb, "TEMP", 1u + u, NULL); tb_str(&tb, ", ");
                tb_reg(&tb, "CONST", u, NULL); tb_str(&tb, ", TEMP[0]\n");
                if (fk == 5u) {
                    tb_str(&tb, "LRP TEMP[0].w, "); tb_reg(&tb, "TEMP", 1u + u, "wwww"); tb_str(&tb, ", ");
                    tb_reg(&tb, "CONST", u, "wwww"); tb_str(&tb, ", TEMP[0].wwww\n");
                } else if (fk == 0u || fk == 4u) {
                    tb_str(&tb, "MUL TEMP[0].w, TEMP[0].wwww, "); tb_reg(&tb, "TEMP", 1u + u, "wwww"); tb_str(&tb, "\n");
                }
            }
        } else if (em == 4u) { /* GL_ADD */
            if (fk == 2u) {
                tb_str(&tb, "MUL TEMP[0].w, TEMP[0].wwww, "); tb_reg(&tb, "TEMP", 1u + u, "wwww"); tb_str(&tb, "\n");
            } else if (fk == 5u) {
                tb_str(&tb, "ADD_SAT TEMP[0], TEMP[0], "); tb_reg(&tb, "TEMP", 1u + u, NULL); tb_str(&tb, "\n");
            } else {
                tb_str(&tb, "ADD_SAT TEMP[0].xyz, TEMP[0], "); tb_reg(&tb, "TEMP", 1u + u, NULL); tb_str(&tb, "\n");
                if (fk == 0u || fk == 4u) {
                    tb_str(&tb, "MUL TEMP[0].w, TEMP[0].wwww, "); tb_reg(&tb, "TEMP", 1u + u, "wwww"); tb_str(&tb, "\n");
                }
            }
        } else if (em == 5u) { /* GL_COMBINE (GL_ARB_texture_env_combine) */
            uint8_t cr = key->comb_rgb[u], ca = key->comb_a[u];
            /* Evaluate RGB into TEMP[8].xyz, Alpha into TEMP[8].w, then commit to TEMP[0] */
            emit_combine_arg(&tb, 5u, u, key->src_rgb[u][0], key->op_rgb[u][0], 0);
            if (cr != 0u) emit_combine_arg(&tb, 6u, u, key->src_rgb[u][1], key->op_rgb[u][1], 0);
            if (cr == 4u) emit_combine_arg(&tb, 7u, u, key->src_rgb[u][2], key->op_rgb[u][2], 0);

            /* cr: 0=REPLACE, 1=MODULATE, 2=ADD, 3=ADD_SIGNED, 4=INTERPOLATE, 5=SUBTRACT, 6=DOT3_RGB, 7=DOT3_RGBA */
            if (cr == 0u)      tb_str(&tb, "MOV TEMP[8].xyz, TEMP[5]\n");
            else if (cr == 1u) tb_str(&tb, "MUL TEMP[8].xyz, TEMP[5], TEMP[6]\n");
            else if (cr == 2u) tb_str(&tb, "ADD TEMP[8].xyz, TEMP[5], TEMP[6]\n");
            else if (cr == 3u) { tb_str(&tb, "ADD TEMP[8].xyz, TEMP[5], TEMP[6]\n"); tb_str(&tb, "SUB TEMP[8].xyz, TEMP[8], CONST[6].yyyy\n"); }
            else if (cr == 4u) tb_str(&tb, "LRP TEMP[8].xyz, TEMP[7], TEMP[5], TEMP[6]\n");
            else if (cr == 5u) tb_str(&tb, "SUB TEMP[8].xyz, TEMP[5], TEMP[6]\n");
            else { /* DOT3_RGB or DOT3_RGBA */
                tb_str(&tb, "ADD TEMP[5].xyz, TEMP[5], CONST[7].yyyy\n");
                tb_str(&tb, "ADD TEMP[6].xyz, TEMP[6], CONST[7].yyyy\n");
                tb_str(&tb, "DP3 TEMP[8].x, TEMP[5], TEMP[6]\n");
                tb_str(&tb, "MUL TEMP[8].xyz, TEMP[8].xxxx, CONST[7].xxxx\n");
                if (cr == 7u) tb_str(&tb, "MOV TEMP[8].w, TEMP[8].xxxx\n");
            }
            if (key->scale_rgb[u] == 1u)      tb_str(&tb, "MUL TEMP[8].xyz, TEMP[8], CONST[6].wwww\n");
            else if (key->scale_rgb[u] == 2u) tb_str(&tb, "MUL TEMP[8].xyz, TEMP[8], CONST[7].xxxx\n");

            if (cr != 7u) {
                emit_combine_arg(&tb, 5u, u, key->src_a[u][0], key->op_a[u][0], 1);
                if (ca != 0u) emit_combine_arg(&tb, 6u, u, key->src_a[u][1], key->op_a[u][1], 1);
                if (ca == 4u) emit_combine_arg(&tb, 7u, u, key->src_a[u][2], key->op_a[u][2], 1);
                if (ca == 0u)      tb_str(&tb, "MOV TEMP[8].w, TEMP[5].wwww\n");
                else if (ca == 1u) tb_str(&tb, "MUL TEMP[8].w, TEMP[5].wwww, TEMP[6].wwww\n");
                else if (ca == 2u) tb_str(&tb, "ADD TEMP[8].w, TEMP[5].wwww, TEMP[6].wwww\n");
                else if (ca == 3u) { tb_str(&tb, "ADD TEMP[8].w, TEMP[5].wwww, TEMP[6].wwww\n"); tb_str(&tb, "SUB TEMP[8].w, TEMP[8].wwww, CONST[6].yyyy\n"); }
                else if (ca == 4u) tb_str(&tb, "LRP TEMP[8].w, TEMP[7].wwww, TEMP[5].wwww, TEMP[6].wwww\n");
                else               tb_str(&tb, "SUB TEMP[8].w, TEMP[5].wwww, TEMP[6].wwww\n");
                if (key->scale_a[u] == 1u)      tb_str(&tb, "MUL TEMP[8].w, TEMP[8].wwww, CONST[6].wwww\n");
                else if (key->scale_a[u] == 2u) tb_str(&tb, "MUL TEMP[8].w, TEMP[8].wwww, CONST[7].xxxx\n");
            }
            tb_str(&tb, "MOV_SAT TEMP[0], TEMP[8]\n");
        }
    }

    /* Separate Specular / Color Sum (applied AFTER texturing, BEFORE fog) */
    if (key->sep_spec) {
        tb_str(&tb, "ADD_SAT TEMP[0].xyz, TEMP[0], "); tb_reg(&tb, "IN", in_scol, NULL); tb_str(&tb, "\n");
    }

    /* Fog (applied AFTER texturing & separate specular) */
    if (key->fog_mode != 0u) {
        if (key->fog_mode == 1u) { /* LINEAR: f = clamp((end - z) / (end - start), 0, 1) */
            tb_str(&tb, "SUB TEMP[9].x, CONST[5].xxxx, "); tb_reg(&tb, "IN", in_fog, "xxxx"); tb_str(&tb, "\n");
            tb_str(&tb, "MUL_SAT TEMP[9].x, TEMP[9].xxxx, CONST[5].yyyy\n");
        } else if (key->fog_mode == 2u) { /* EXP: f = exp(-density * z) = 2^(-density*z*log2(e)) */
            tb_str(&tb, "MUL TEMP[9].x, CONST[5].zzzz, "); tb_reg(&tb, "IN", in_fog, "xxxx"); tb_str(&tb, "\n");
            tb_str(&tb, "MUL TEMP[9].x, -TEMP[9].xxxx, CONST[5].wwww\n");
            tb_str(&tb, "EX2 TEMP[9].x, TEMP[9].xxxx\n");
            tb_str(&tb, "MOV_SAT TEMP[9].x, TEMP[9].xxxx\n");
        } else { /* EXP2: f = exp(-(density*z)^2) */
            tb_str(&tb, "MUL TEMP[9].x, CONST[5].zzzz, "); tb_reg(&tb, "IN", in_fog, "xxxx"); tb_str(&tb, "\n");
            tb_str(&tb, "MUL TEMP[9].x, TEMP[9].xxxx, TEMP[9].xxxx\n");
            tb_str(&tb, "MUL TEMP[9].x, -TEMP[9].xxxx, CONST[5].wwww\n");
            tb_str(&tb, "EX2 TEMP[9].x, TEMP[9].xxxx\n");
            tb_str(&tb, "MOV_SAT TEMP[9].x, TEMP[9].xxxx\n");
        }
        tb_str(&tb, "LRP TEMP[0].xyz, TEMP[9].xxxx, TEMP[0], CONST[4]\n");
    }

    tb_str(&tb, "MOV OUT[0], TEMP[0]\n");
    tb_str(&tb, "END\n");

    c->fs_cache[best].used   = 1u;
    c->fs_cache[best].lru    = ++c->lru_clock;
    c->fs_cache[best].key    = *key;
    c->fs_cache[best].handle = ++c->next_obj_h;
    cb_create_shader(c, c->fs_cache[best].handle, PIPE_SHADER_FRAGMENT, tb.p);
    return c->fs_cache[best].handle;
}

/* =========================================================================
 * GL -> Gallium Enum Translators & State Object Caches
 * ========================================================================= */
static uint32_t gl_to_pipe_func(GLenum f) {
    switch (f) {
        case GL_NEVER:    return PIPE_FUNC_NEVER;
        case GL_LESS:     return PIPE_FUNC_LESS;
        case GL_EQUAL:    return PIPE_FUNC_EQUAL;
        case GL_LEQUAL:   return PIPE_FUNC_LEQUAL;
        case GL_GREATER:  return PIPE_FUNC_GREATER;
        case GL_NOTEQUAL: return PIPE_FUNC_NOTEQUAL;
        case GL_GEQUAL:   return PIPE_FUNC_GEQUAL;
        default:          return PIPE_FUNC_ALWAYS;
    }
}

static uint32_t gl_to_pipe_blend_factor(GLenum f) {
    switch (f) {
        case GL_ZERO:                     return PIPE_BLENDFACTOR_ZERO;
        case GL_ONE:                      return PIPE_BLENDFACTOR_ONE;
        case GL_SRC_COLOR:                return PIPE_BLENDFACTOR_SRC_COLOR;
        case GL_ONE_MINUS_SRC_COLOR:      return PIPE_BLENDFACTOR_INV_SRC_COLOR;
        case GL_SRC_ALPHA:                return PIPE_BLENDFACTOR_SRC_ALPHA;
        case GL_ONE_MINUS_SRC_ALPHA:      return PIPE_BLENDFACTOR_INV_SRC_ALPHA;
        case GL_DST_ALPHA:                return PIPE_BLENDFACTOR_DST_ALPHA;
        case GL_ONE_MINUS_DST_ALPHA:      return PIPE_BLENDFACTOR_INV_DST_ALPHA;
        case GL_DST_COLOR:                return PIPE_BLENDFACTOR_DST_COLOR;
        case GL_ONE_MINUS_DST_COLOR:      return PIPE_BLENDFACTOR_INV_DST_COLOR;
        case GL_SRC_ALPHA_SATURATE:       return PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE;
        case GL_CONSTANT_COLOR:           return PIPE_BLENDFACTOR_CONST_COLOR;
        case GL_ONE_MINUS_CONSTANT_COLOR: return PIPE_BLENDFACTOR_INV_CONST_COLOR;
        case GL_CONSTANT_ALPHA:           return PIPE_BLENDFACTOR_CONST_ALPHA;
        case GL_ONE_MINUS_CONSTANT_ALPHA: return PIPE_BLENDFACTOR_INV_CONST_ALPHA;
        default:                          return PIPE_BLENDFACTOR_ONE;
    }
}

static uint32_t gl_to_pipe_blend_eq(GLenum e) {
    switch (e) {
        case GL_FUNC_SUBTRACT:         return PIPE_BLEND_SUBTRACT;
        case GL_FUNC_REVERSE_SUBTRACT: return PIPE_BLEND_REVERSE_SUBTRACT;
        case GL_MIN:                   return PIPE_BLEND_MIN;
        case GL_MAX:                   return PIPE_BLEND_MAX;
        default:                       return PIPE_BLEND_ADD;
    }
}

static uint32_t gl_to_pipe_stencil_op(GLenum op) {
    switch (op) {
        case GL_KEEP:      return 0u;
        case GL_ZERO:      return 1u;
        case GL_REPLACE:   return 2u;
        case GL_INCR:      return 3u;
        case GL_DECR:      return 4u;
        case GL_INCR_WRAP: return 5u;
        case GL_DECR_WRAP: return 6u;
        case GL_INVERT:    return 7u;
        default:           return 0u;
    }
}

static uint32_t gl_to_pipe_wrap(GLenum w) {
    switch (w) {
        case GL_CLAMP:           return PIPE_TEX_WRAP_CLAMP_TO_EDGE;
        case GL_CLAMP_TO_EDGE:   return PIPE_TEX_WRAP_CLAMP_TO_EDGE;
        case GL_CLAMP_TO_BORDER: return PIPE_TEX_WRAP_CLAMP_TO_BORDER;
        case GL_MIRRORED_REPEAT: return PIPE_TEX_WRAP_MIRROR_REPEAT;
        default:                 return PIPE_TEX_WRAP_REPEAT;
    }
}

static uint32_t gl_to_pipe_poly_mode(GLenum m) {
    if (m == GL_POINT) return PIPE_POLYGON_MODE_POINT;
    if (m == GL_LINE)  return PIPE_POLYGON_MODE_LINE;
    return PIPE_POLYGON_MODE_FILL;
}

static uint32_t gl_to_pipe_logicop(GLenum op) {
    /* Verified against virglrenderer-1.1.0 p_defines.h:85-102 */
    switch (op) {
        case GL_CLEAR:         return 0u;
        case GL_NOR:           return 1u;
        case GL_AND_INVERTED:  return 2u;
        case GL_COPY_INVERTED: return 3u;
        case GL_AND_REVERSE:   return 4u;
        case GL_INVERT:        return 5u;
        case GL_XOR:           return 6u;
        case GL_NAND:          return 7u;
        case GL_AND:           return 8u;
        case GL_EQUIV:         return 9u;
        case GL_NOOP:          return 10u;
        case GL_OR_INVERTED:   return 11u;
        case GL_COPY:          return 12u;
        case GL_OR_REVERSE:    return 13u;
        case GL_OR:            return 14u;
        case GL_SET:           return 15u;
        default:               return 12u;
    }
}

static uint32_t vgl_get_blend_ex(vgl_ctx_t *c, uint32_t s0, uint32_t s1, uint32_t s2) {
    uint32_t i, best = 0u, best_lru = 0xFFFFFFFFu;
    for (i = 0u; i < VGL_BLEND_CACHE_SIZE; i++) {
        if (c->blend_cache[i].used && c->blend_cache[i].s0 == s0 &&
            c->blend_cache[i].s1 == s1 && c->blend_cache[i].s2 == s2) {
            c->blend_cache[i].lru = ++c->lru_clock;
            return c->blend_cache[i].handle;
        }
        if (!c->blend_cache[i].used) { best = i; best_lru = 0u; }
        else if (c->blend_cache[i].lru < best_lru) { best_lru = c->blend_cache[i].lru; best = i; }
    }
    if (c->blend_cache[best].used) {
        if (c->cur_blend_h == c->blend_cache[best].handle) c->cur_blend_h = 0u;
        cb_destroy_obj(c, VIRGL_OBJECT_BLEND, c->blend_cache[best].handle);
    }
    c->blend_cache[best].used   = 1u;
    c->blend_cache[best].lru    = ++c->lru_clock;
    c->blend_cache[best].s0     = s0;
    c->blend_cache[best].s1     = s1;
    c->blend_cache[best].s2     = s2;
    c->blend_cache[best].handle = ++c->next_obj_h;
    cb_ensure(c, 12u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_BLEND, 11u));
    cb_push(c, c->blend_cache[best].handle);
    cb_push(c, s0);
    cb_push(c, s1);
    for (i = 0u; i < 8u; i++) cb_push(c, s2);
    return c->blend_cache[best].handle;
}

static uint32_t vgl_get_blend(vgl_ctx_t *c) {
    const vgl_state_t *s = &c->st;
    uint32_t s0 = ((uint32_t)(s->logicop_en ? 1u : 0u) << 1) | ((uint32_t)(s->dither_en ? 1u : 0u) << 2);
    uint32_t s1 = gl_to_pipe_logicop(s->logicop_mode);
    uint32_t cmask = (s->draw_buffer == GL_NONE) ? 0u :
                     ((s->color_mask[0] ? 1u : 0u) | (s->color_mask[1] ? 2u : 0u) |
                      (s->color_mask[2] ? 4u : 0u) | (s->color_mask[3] ? 8u : 0u));
    uint32_t s2 = VGL_BLEND_S2(s->blend_en ? 1u : 0u,
                               gl_to_pipe_blend_eq(s->blend_eq_rgb),
                               gl_to_pipe_blend_factor(s->blend_src_rgb),
                               gl_to_pipe_blend_factor(s->blend_dst_rgb),
                               gl_to_pipe_blend_eq(s->blend_eq_a),
                               gl_to_pipe_blend_factor(s->blend_src_a),
                               gl_to_pipe_blend_factor(s->blend_dst_a),
                               cmask);
    return vgl_get_blend_ex(c, s0, s1, s2);
}

static uint32_t vgl_pack_stencil_word(const vgl_state_t *s, int side) {
    if (!s->stencil_test) return 0u;
    return 1u |
           ((gl_to_pipe_func(s->stencil_func[side]) & 7u) << 1) |
           ((gl_to_pipe_stencil_op(s->stencil_sfail[side]) & 7u) << 4) |
           ((gl_to_pipe_stencil_op(s->stencil_dppass[side]) & 7u) << 7) |
           ((gl_to_pipe_stencil_op(s->stencil_dpfail[side]) & 7u) << 10) |
           ((s->stencil_mask[side] & 0xFFu) << 13) |
           ((s->stencil_wmask[side] & 0xFFu) << 21);
}

static uint32_t vgl_get_dsa_ex(vgl_ctx_t *c, uint32_t s0, uint32_t s1, uint32_t s2, uint32_t aref) {
    uint32_t i, best = 0u, best_lru = 0xFFFFFFFFu;
    for (i = 0u; i < VGL_DSA_CACHE_SIZE; i++) {
        if (c->dsa_cache[i].used && c->dsa_cache[i].s0 == s0 && c->dsa_cache[i].s1 == s1 &&
            c->dsa_cache[i].s2 == s2 && c->dsa_cache[i].alpha_ref_u32 == aref) {
            c->dsa_cache[i].lru = ++c->lru_clock;
            return c->dsa_cache[i].handle;
        }
        if (!c->dsa_cache[i].used) { best = i; best_lru = 0u; }
        else if (c->dsa_cache[i].lru < best_lru) { best_lru = c->dsa_cache[i].lru; best = i; }
    }
    if (c->dsa_cache[best].used) {
        if (c->cur_dsa_h == c->dsa_cache[best].handle) c->cur_dsa_h = 0u;
        cb_destroy_obj(c, VIRGL_OBJECT_DSA, c->dsa_cache[best].handle);
    }
    c->dsa_cache[best].used = 1u;
    c->dsa_cache[best].lru  = ++c->lru_clock;
    c->dsa_cache[best].s0 = s0; c->dsa_cache[best].s1 = s1;
    c->dsa_cache[best].s2 = s2; c->dsa_cache[best].alpha_ref_u32 = aref;
    c->dsa_cache[best].handle = ++c->next_obj_h;
    cb_ensure(c, 6u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_DSA, 5u));
    cb_push(c, c->dsa_cache[best].handle);
    cb_push(c, s0); cb_push(c, s1); cb_push(c, s2); cb_push(c, aref);
    return c->dsa_cache[best].handle;
}

static uint32_t vgl_get_dsa(vgl_ctx_t *c) {
    const vgl_state_t *s = &c->st;
    uint32_t s0 = VGL_DSA_S0(s->depth_test ? 1u : 0u,
                             s->depth_mask ? 1u : 0u,
                             gl_to_pipe_func(s->depth_func),
                             s->alpha_test ? 1u : 0u,
                             gl_to_pipe_func(s->alpha_func));
    uint32_t s1 = vgl_pack_stencil_word(s, 0);
    uint32_t s2 = vgl_pack_stencil_word(s, 1);
    uint32_t aref = vgl_f2u(s->alpha_ref);
    return vgl_get_dsa_ex(c, s0, s1, s2, aref);
}

static uint32_t vgl_get_rs_ex(vgl_ctx_t *c, uint32_t s0, uint32_t s3, uint32_t ps,
                              uint32_t lw, uint32_t ou, uint32_t os, uint32_t sp) {
    uint32_t i, best = 0u, best_lru = 0xFFFFFFFFu;
    for (i = 0u; i < VGL_RS_CACHE_SIZE; i++) {
        vgl_rs_entry_t *e = &c->rs_cache[i];
        if (e->used && e->s0 == s0 && e->s3 == s3 && e->ps_u32 == ps &&
            e->lw_u32 == lw && e->ou_u32 == ou && e->os_u32 == os && e->sprite_en == sp) {
            e->lru = ++c->lru_clock;
            return e->handle;
        }
        if (!e->used) { best = i; best_lru = 0u; }
        else if (e->lru < best_lru) { best_lru = e->lru; best = i; }
    }
    if (c->rs_cache[best].used) {
        if (c->cur_rs_h == c->rs_cache[best].handle) c->cur_rs_h = 0u;
        cb_destroy_obj(c, VIRGL_OBJECT_RASTERIZER, c->rs_cache[best].handle);
    }
    {
        vgl_rs_entry_t *e = &c->rs_cache[best];
        e->used = 1u; e->lru = ++c->lru_clock;
        e->s0 = s0; e->s3 = s3; e->ps_u32 = ps; e->lw_u32 = lw;
        e->ou_u32 = ou; e->os_u32 = os; e->sprite_en = sp;
        e->handle = ++c->next_obj_h;
        cb_ensure(c, 10u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_RASTERIZER, 9u));
        cb_push(c, e->handle);
        cb_push(c, s0);
        cb_push(c, ps);
        cb_push(c, sp);
        cb_push(c, s3);
        cb_push(c, lw);
        cb_push(c, ou);
        cb_push(c, os);
        cb_push(c, 0u); /* offset_clamp */
        return e->handle;
    }
}

static uint32_t vgl_get_rs(vgl_ctx_t *c, int is_fbo) {
    const vgl_state_t *s = &c->st;
    uint32_t cull = PIPE_FACE_NONE;
    uint32_t front_ccw;
    uint32_t clip_mask = 0u, s0, s3, ps, lw, ou, os, sp, i;

    if (s->cull_en) {
        if (s->cull_mode == GL_FRONT) cull = PIPE_FACE_FRONT;
        else if (s->cull_mode == GL_BACK) cull = PIPE_FACE_BACK;
        else cull = PIPE_FACE_FRONT | PIPE_FACE_BACK;
    }
    /* Verified vs vrend_renderer.c: default RT renders top-down (scale_y < 0),
     * FBO RT renders bottom-up (scale_y > 0) and vrend XORs front_ccw by 1. */
    front_ccw = (s->front_face == GL_CCW) ? 1u : 0u;
    if (is_fbo) front_ccw ^= 1u;

    for (i = 0u; i < VGL_MAX_CLIP_PLANES; i++) {
        if (s->clip_en[i]) clip_mask |= (1u << i);
    }

    /* NOTE: flatshade_first (bit 4) MUST be 0 for OpenGL (last provoking vertex)!
     * Only set light_twoside (bit 5) when lighting_en && light_two_side (VS emits BCOLOR)! */
    s0 = ((s->shade_model == GL_FLAT) ? 1u : 0u) |
         VIRGL_RS_S0_DEPTH_CLIP |
         (((s->lighting_en && s->light_two_side) ? 1u : 0u) << 5) |
         ((s->point_sprite_en ? 1u : 0u) << 7) |
         ((cull & 3u) << 8) |
         ((gl_to_pipe_poly_mode(s->poly_mode[0]) & 3u) << 10) |
         ((gl_to_pipe_poly_mode(s->poly_mode[1]) & 3u) << 12) |
         (1u << 14) /* scissor always enabled; set to full RT when scissor_en==0 */ |
         ((front_ccw & 1u) << 15) |
         VIRGL_RS_S0_CLAMP_VERTEX_COLOR |
         VIRGL_RS_S0_CLAMP_FRAGMENT_COLOR |
         ((s->poly_off_line ? 1u : 0u) << 18) |
         ((s->poly_off_point ? 1u : 0u) << 19) |
         ((s->poly_off_fill ? 1u : 0u) << 20) |
         ((s->poly_stipple_en ? 1u : 0u) << 22) |
         ((s->point_smooth ? 1u : 0u) << 23) |
         ((s->line_smooth ? 1u : 0u) << 26) |
         ((s->line_stipple_en ? 1u : 0u) << 27);

    s3 = ((uint32_t)s->line_stipple_pat & 0xFFFFu) |
         (((uint32_t)(s->line_stipple_factor > 0 ? s->line_stipple_factor - 1 : 0) & 0xFFu) << 16) |
         ((clip_mask & 0xFFu) << 24);
    ps = vgl_f2u(s->point_size);
    lw = vgl_f2u(s->line_width);
    ou = vgl_f2u(s->poly_off_units);
    os = vgl_f2u(s->poly_off_factor);
    sp = (s->point_sprite_en && s->point_sprite_replace) ? 0xFu : 0u;
    return vgl_get_rs_ex(c, s0, s3, ps, lw, ou, os, sp);
}

static uint32_t vgl_get_sampler(vgl_ctx_t *c, const vgl_tex_obj_t *t, float unit_lod_bias) {
    uint32_t ws = gl_to_pipe_wrap(t->wrap_s);
    uint32_t wt = gl_to_pipe_wrap(t->wrap_t);
    uint32_t wr = gl_to_pipe_wrap(t->wrap_r);
    uint32_t minf = PIPE_TEX_FILTER_NEAREST, mipf = PIPE_TEX_MIPFILTER_NONE;
    uint32_t magf = (t->mag_filter == GL_LINEAR) ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
    uint32_t aniso = (t->max_aniso > 1.0f) ? (uint32_t)t->max_aniso : 0u;
    uint32_t s0, lb, minl, maxl, bc[4], i, best = 0u, best_lru = 0xFFFFFFFFu;

    if (aniso > 16u) aniso = 16u;
    switch (t->min_filter) {
        case GL_NEAREST:                minf = PIPE_TEX_FILTER_NEAREST; mipf = PIPE_TEX_MIPFILTER_NONE; break;
        case GL_LINEAR:                 minf = PIPE_TEX_FILTER_LINEAR;  mipf = PIPE_TEX_MIPFILTER_NONE; break;
        case GL_NEAREST_MIPMAP_NEAREST: minf = PIPE_TEX_FILTER_NEAREST; mipf = PIPE_TEX_MIPFILTER_NEAREST; break;
        case GL_LINEAR_MIPMAP_NEAREST:  minf = PIPE_TEX_FILTER_LINEAR;  mipf = PIPE_TEX_MIPFILTER_NEAREST; break;
        case GL_NEAREST_MIPMAP_LINEAR:  minf = PIPE_TEX_FILTER_NEAREST; mipf = PIPE_TEX_MIPFILTER_LINEAR; break;
        case GL_LINEAR_MIPMAP_LINEAR:   minf = PIPE_TEX_FILTER_LINEAR;  mipf = PIPE_TEX_MIPFILTER_LINEAR; break;
        default: break;
    }
    /* If texture only has mip level 0 loaded, avoid incomplete mipmap sampling! */
    if (t->max_level_loaded == 0u) mipf = PIPE_TEX_MIPFILTER_NONE;

    s0   = VGL_SAMP_S0_EX(ws, wt, wr, minf, mipf, magf, aniso);
    lb   = vgl_f2u(t->lod_bias + unit_lod_bias);
    minl = vgl_f2u(t->min_lod);
    maxl = vgl_f2u(t->max_lod);
    for (i = 0u; i < 4u; i++) bc[i] = vgl_f2u(t->border_color[i]);

    for (i = 0u; i < VGL_SAMP_CACHE_SIZE; i++) {
        vgl_samp_entry_t *e = &c->samp_cache[i];
        if (e->used && e->s0 == s0 && e->lod_bias_u32 == lb &&
            e->min_lod_u32 == minl && e->max_lod_u32 == maxl &&
            e->bc[0] == bc[0] && e->bc[1] == bc[1] && e->bc[2] == bc[2] && e->bc[3] == bc[3]) {
            e->lru = ++c->lru_clock;
            return e->handle;
        }
        if (!e->used) { best = i; best_lru = 0u; }
        else if (e->lru < best_lru) { best_lru = e->lru; best = i; }
    }
    if (c->samp_cache[best].used) {
        for (i = 0u; i < VGL_MAX_TEX_UNITS; i++) {
            if (c->cur_samp_h[i] == c->samp_cache[best].handle) c->cur_samp_h[i] = 0u;
        }
        cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_STATE, c->samp_cache[best].handle);
    }
    {
        vgl_samp_entry_t *e = &c->samp_cache[best];
        e->used = 1u; e->lru = ++c->lru_clock;
        e->s0 = s0; e->lod_bias_u32 = lb; e->min_lod_u32 = minl; e->max_lod_u32 = maxl;
        for (i = 0u; i < 4u; i++) e->bc[i] = bc[i];
        e->handle = ++c->next_obj_h;
        cb_ensure(c, 10u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_STATE, 9u));
        cb_push(c, e->handle);
        cb_push(c, s0);
        cb_push(c, lb);
        cb_push(c, minl);
        cb_push(c, maxl);
        cb_push(c, bc[0]); cb_push(c, bc[1]); cb_push(c, bc[2]); cb_push(c, bc[3]);
        return e->handle;
    }
}

/* =========================================================================
 * Framebuffer, Window Resize & Fullscreen Scanout Management
 * ========================================================================= */
void vgl_hw_get_fb_dims(vgl_ctx_t *c, uint32_t *out_w, uint32_t *out_h, int *out_is_fbo) {
    if (c->bound_fbo && c->fbos) {
        uint32_t i;
        for (i = 0u; i < VGL_MAX_FBOS; i++) {
            if (c->fbos[i].used && c->fbos[i].name == c->bound_fbo) {
                *out_w = c->fbos[i].width ? c->fbos[i].width : 1u;
                *out_h = c->fbos[i].height ? c->fbos[i].height : 1u;
                *out_is_fbo = 1;
                return;
            }
        }
    }
    *out_w = c->rt_w ? c->rt_w : 1u;
    *out_h = c->rt_h ? c->rt_h : 1u;
    *out_is_fbo = 0;
}

static void vgl_free_default_rt(vgl_ctx_t *c) {
    if (c->rt_surf_h)   { cb_destroy_obj(c, VIRGL_OBJECT_SURFACE, c->rt_surf_h); c->rt_surf_h = 0u; }
    if (c->rt_sview_h)  { cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_VIEW, c->rt_sview_h); c->rt_sview_h = 0u; }
    if (c->ds_surf_h)   { cb_destroy_obj(c, VIRGL_OBJECT_SURFACE, c->ds_surf_h); c->ds_surf_h = 0u; }
    if (c->scan_surf_h) { cb_destroy_obj(c, VIRGL_OBJECT_SURFACE, c->scan_surf_h); c->scan_surf_h = 0u; }
    c->cur_fb_col_h = 0u;
    c->cur_fb_ds_h  = 0u;
    vgl_hw_flush(c, 1);
    if (c->rt_res_id)   { vxd_destroy_res_now(c, c->rt_res_id); c->rt_res_id = 0u; c->rt_backing = NULL; }
    if (c->ds_res_id)   { vxd_destroy_res_now(c, c->ds_res_id); c->ds_res_id = 0u; }
    if (c->scan_res_id) { vxd_destroy_res_now(c, c->scan_res_id); c->scan_res_id = 0u; }
    c->rt_w = 0u; c->rt_h = 0u;
}

void vgl_hw_ensure_rt(vgl_ctx_t *c) {
    uint32_t w = c->win_w, h = c->win_h;
    viogpu_res_info_t ri;
    if (c->hwnd && IsWindow(c->hwnd)) {
        RECT rc;
        if (GetClientRect(c->hwnd, &rc)) {
            uint32_t rw = (rc.right > rc.left) ? (uint32_t)(rc.right - rc.left) : 0u;
            uint32_t rh = (rc.bottom > rc.top) ? (uint32_t)(rc.bottom - rc.top) : 0u;
            if (rw > 0u && rh > 0u) { w = rw; h = rh; }
        }
    }
    if (w < 1u) w = 1u;
    if (h < 1u) h = 1u;
    if (w > 3840u) w = 3840u;
    if (h > 2160u) h = 2160u;
    c->win_w = w; c->win_h = h;

    if (c->rt_res_id && c->rt_w == w && c->rt_h == h) return;

    if (c->scanout_bound) vgl_hw_restore_desktop_scanout(c);
    vgl_free_default_rt(c);

    if (!vxd_create_res(c, PIPE_TEXTURE_2D, PIPE_FORMAT_B8G8R8A8_UNORM,
                        VGL_BIND_RENDER_TARGET | VGL_BIND_SAMPLER_VIEW | VGL_BIND_SCANOUT,
                        w, h, 1u, 0u, w * h * 4u, &ri)) {
        return;
    }
    c->rt_res_id     = ri.res_id;
    c->rt_backing    = (uint8_t *)(uintptr_t)ri.backing_linear;
    c->rt_backing_sz = ri.backing_size;
    c->rt_surf_h     = ++c->next_obj_h;
    cb_create_surface(c, c->rt_surf_h, c->rt_res_id, PIPE_FORMAT_B8G8R8A8_UNORM, 0u, 0u);
    c->rt_sview_h    = ++c->next_obj_h;
    cb_create_sview(c, c->rt_sview_h, c->rt_res_id, PIPE_FORMAT_B8G8R8A8_UNORM,
                    PIPE_TEXTURE_2D, 0u, 0u, 0u, 0u, 1u, 2u, 3u);

    if (c->has_depth || c->has_stencil) {
        if (vxd_create_res(c, PIPE_TEXTURE_2D, PIPE_FORMAT_S8_UINT_Z24_UNORM,
                           VGL_BIND_DEPTH_STENCIL, w, h, 1u, 0u, 0u, &ri)) {
            c->ds_res_id = ri.res_id;
            c->ds_surf_h = ++c->next_obj_h;
            cb_create_surface(c, c->ds_surf_h, c->ds_res_id, PIPE_FORMAT_S8_UINT_Z24_UNORM, 0u, 0u);
        }
    }
    if (vxd_create_res(c, PIPE_TEXTURE_2D, PIPE_FORMAT_B8G8R8A8_UNORM,
                       VGL_BIND_RENDER_TARGET | VGL_BIND_SAMPLER_VIEW | VGL_BIND_SCANOUT,
                       w, h, 1u, 0u, 0u, &ri)) {
        c->scan_res_id = ri.res_id;
        c->scan_surf_h = ++c->next_obj_h;
        cb_create_surface(c, c->scan_surf_h, c->scan_res_id, PIPE_FORMAT_B8G8R8A8_UNORM, 0u, 0u);
    }

    c->rt_w = w; c->rt_h = h;
    c->dirty_fb = 1u;
    c->dirty_vp = 1u;
    c->dirty_scissor = 1u;
}

void vgl_hw_set_drawable(vgl_ctx_t *c, HDC hdc, HWND hwnd) {
    int first = (c->rt_res_id == 0u);
    c->hdc  = hdc;
    c->hwnd = hwnd;
    vgl_hw_ensure_rt(c);
    if (first && c->rt_w > 0u && c->rt_h > 0u) {
        c->st.vp_x = 0; c->st.vp_y = 0;
        c->st.vp_w = (GLint)c->rt_w; c->st.vp_h = (GLint)c->rt_h;
        c->st.sc_x = 0; c->st.sc_y = 0;
        c->st.sc_w = (GLint)c->rt_w; c->st.sc_h = (GLint)c->rt_h;
    }
    c->dirty_fb = 1u;
    c->dirty_vp = 1u;
    c->dirty_scissor = 1u;
}

void vgl_hw_restore_desktop_scanout(vgl_ctx_t *c) {
    viogpu_scanout_req_t sreq;
    viogpu_info_t info;
    DWORD br = 0;
    if (!c || !c->scanout_bound || c->hDev == INVALID_HANDLE_VALUE) return;
    vgl_hw_flush(c, 1);
    vgl_memset(&info, 0, sizeof(info));
    if (DeviceIoControl(c->hDev, IOCTL_VIOGPU_GET_INFO, NULL, 0, &info, sizeof(info), &br, NULL) &&
        info.fb_res_id != 0u) {
        sreq.scanout_id = 0u;
        sreq.res_id     = info.fb_res_id;
        sreq.x = 0u; sreq.y = 0u;
        sreq.width  = info.cur_w;
        sreq.height = info.cur_h;
        DeviceIoControl(c->hDev, IOCTL_VIOGPU_PRESENT_3D, &sreq, sizeof(sreq), NULL, 0, &br, NULL);
    }
    c->scanout_bound = 0;
    c->fullscreen_active = 0;
}

static int vgl_detect_fullscreen(vgl_ctx_t *c) {
    RECT rcc;
    POINT pt;
    viogpu_info_t info;
    DWORD br = 0;
    HWND fg;
    if (!c->hwnd || !IsWindow(c->hwnd) || !IsWindowVisible(c->hwnd)) return 0;
    fg = GetForegroundWindow();
    if (fg != c->hwnd) return 0;
    if (!GetClientRect(c->hwnd, &rcc)) return 0;
    pt.x = rcc.left; pt.y = rcc.top;
    if (!ClientToScreen(c->hwnd, &pt)) return 0;
    if (pt.x != 0 || pt.y != 0) return 0;

    vgl_memset(&info, 0, sizeof(info));
    if (!DeviceIoControl(c->hDev, IOCTL_VIOGPU_GET_INFO, NULL, 0, &info, sizeof(info), &br, NULL)) return 0;
    c->disp_w = info.cur_w;
    c->disp_h = info.cur_h;
    c->fb_res_id_2d = info.fb_res_id;

    if ((uint32_t)(rcc.right - rcc.left) == info.cur_w &&
        (uint32_t)(rcc.bottom - rcc.top) == info.cur_h) {
        /* Only use direct scanout if the window has NO caption/border (true fullscreen) */
        LONG style = GetWindowLongA(c->hwnd, GWL_STYLE);
        if ((style & WS_CAPTION) == 0) return 1;
    }
    return 0;
}

static void vgl_wait_vblank(vgl_ctx_t *c) {
    int iv = c->swap_interval;
    if (iv <= 0 || !c->vbl_shm) return;
    if (c->vbl_shm[0] != VGL_VBL_MAGIC) return;
    {
        uint32_t cur = c->vbl_shm[1];
        uint32_t target = (c->last_vbl_seq == 0u || (cur - c->last_vbl_seq) >= (uint32_t)iv)
                        ? (cur + 1u)
                        : (c->last_vbl_seq + (uint32_t)iv);
        DWORD t0 = GetTickCount();
        while ((int32_t)(c->vbl_shm[1] - target) < 0) {
            if ((GetTickCount() - t0) > 60u) break;
            Sleep(0);
        }
        c->last_vbl_seq = c->vbl_shm[1];
    }
}

typedef BOOL (WINAPI *PFN_VGL_GETGAMMA)(HDC, LPVOID);
static PFN_VGL_GETGAMMA g_pfn_get_gamma = NULL;
static int g_pfn_get_gamma_checked = 0;

static void vgl_ensure_helper_shaders(vgl_ctx_t *c);
static uint32_t alloc_vb_space(vgl_ctx_t *c, uint32_t bytes, uint32_t *out_res, uint8_t **out_ptr);

static int vgl_poll_gamma_ramp(vgl_ctx_t *c, HDC hdc) {
    HDC gdc = hdc ? hdc : c->hdc;
    int owned_dc = 0;
    uint32_t ch, i;
    int non_id = 0, changed = !c->gamma_valid;

    if (!g_pfn_get_gamma_checked) {
        HMODULE hGdi = GetModuleHandleA("GDI32.DLL");
        if (hGdi) g_pfn_get_gamma = (PFN_VGL_GETGAMMA)(uintptr_t)GetProcAddress(hGdi, "GetDeviceGammaRamp");
        g_pfn_get_gamma_checked = 1;
    }
    if (!g_pfn_get_gamma) return 0;

    if (!gdc) { gdc = GetDC(NULL); owned_dc = 1; }
    if (!gdc) return 0;
    if (!g_pfn_get_gamma(gdc, c->gamma_poll)) {
        if (owned_dc) ReleaseDC(NULL, gdc);
        c->gamma_non_identity = 0u;
        return 0;
    }
    if (owned_dc) ReleaseDC(NULL, gdc);

    for (ch = 0u; ch < 3u; ch++) {
        for (i = 0u; i < 256u; i++) {
            uint16_t v = c->gamma_poll[ch][i];
            if ((v >> 8) != i) non_id = 1;
            if (v != c->gamma_ramp[ch][i]) changed = 1;
        }
    }
    if (changed) {
        for (ch = 0u; ch < 3u; ch++) {
            for (i = 0u; i < 256u; i++) {
                uint16_t v = c->gamma_poll[ch][i];
                c->gamma_ramp[ch][i] = v;
                c->gamma_lut8[ch][i] = (uint8_t)(v >> 8);
            }
        }
        for (i = 0u; i < 256u; i++) {
            c->gamma_lut32[i] = 0xFF000000u |
                                ((uint32_t)c->gamma_lut8[0][i] << 16) |
                                ((uint32_t)c->gamma_lut8[1][i] << 8) |
                                 (uint32_t)c->gamma_lut8[2][i];
        }
        c->gamma_valid = 1u;
        if (non_id && c->gamma_lut_res) {
            cb_ensure(c, 12u + 256u);
            cb_push(c, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + 256u));
            cb_push(c, c->gamma_lut_res);
            cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 256u * 4u); cb_push(c, 0u);
            cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
            cb_push(c, 256u); cb_push(c, 1u); cb_push(c, 1u);
            for (i = 0u; i < 256u; i++) cb_push(c, c->gamma_lut32[i]);
        }
    }
    c->gamma_non_identity = (uint8_t)non_id;
    return non_id;
}

/* Fullscreen 1-kick hardware gamma LUT pass: rt_sview_h + gamma_lut_sview -> scan_surf_h */
static int vgl_present_with_gamma(vgl_ctx_t *c) {
    uint32_t i, bh, dh, rh, vb_res = 0u, vb_off;
    uint8_t *vb_dst = NULL;
    vgl_vertex_t qv[4];

    if (!c->rt_sview_h || !c->scan_surf_h) return 0;

    if (!c->gamma_lut_res) {
        viogpu_res_info_t ri;
        if (!vxd_create_res(c, PIPE_TEXTURE_2D, PIPE_FORMAT_B8G8R8A8_UNORM, VGL_BIND_SAMPLER_VIEW,
                            256u, 1u, 1u, 0u, 0u, &ri)) {
            return 0;
        }
        c->gamma_lut_res = ri.res_id;
        c->gamma_lut_sview = ++c->next_obj_h;
        cb_create_sview(c, c->gamma_lut_sview, c->gamma_lut_res, PIPE_FORMAT_B8G8R8A8_UNORM,
                        PIPE_TEXTURE_2D, 0u, 0u, 0u, 0u, 1u, 2u, 3u);
        cb_ensure(c, 12u + 256u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + 256u));
        cb_push(c, c->gamma_lut_res);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 256u * 4u); cb_push(c, 0u);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, 256u); cb_push(c, 1u); cb_push(c, 1u);
        for (i = 0u; i < 256u; i++) cb_push(c, c->gamma_lut32[i]);
    }
    if (!c->gamma_samp_h) {
        c->gamma_samp_h = ++c->next_obj_h;
        cb_ensure(c, 10u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_STATE, 9u));
        cb_push(c, c->gamma_samp_h);
        cb_push(c, VGL_SAMP_S0_EX(PIPE_TEX_WRAP_CLAMP_TO_EDGE, PIPE_TEX_WRAP_CLAMP_TO_EDGE,
                                  PIPE_TEX_WRAP_CLAMP_TO_EDGE, PIPE_TEX_FILTER_LINEAR,
                                  PIPE_TEX_MIPFILTER_NONE, PIPE_TEX_FILTER_LINEAR, 0u));
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
    }
    vgl_ensure_helper_shaders(c);
    if (!c->gamma_fs_h) {
        static const char k_gamma_fs[] =
            "FRAG\n"
            "DCL IN[0], COLOR, COLOR\n"
            "DCL IN[1], GENERIC[0], PERSPECTIVE\n"
            "DCL SAMP[0]\n"
            "DCL SAMP[1]\n"
            "DCL OUT[0], COLOR\n"
            "DCL TEMP[0..2]\n"
            "IMM[0] FLT32 { 0.99609375, 0.001953125, 0.5, 1.0 }\n"
            "TEX TEMP[0], IN[1], SAMP[0], 2D\n"
            "MAD TEMP[0].xyz, TEMP[0].xyzz, IMM[0].xxxx, IMM[0].yyyy\n"
            "MOV TEMP[1].x, TEMP[0].xxxx\n"
            "MOV TEMP[1].yzw, IMM[0].zzzw\n"
            "TEX TEMP[2], TEMP[1], SAMP[1], 2D\n"
            "MOV TEMP[1].x, TEMP[0].yyyy\n"
            "MOV TEMP[1].yzw, IMM[0].zzzw\n"
            "TEX TEMP[1], TEMP[1], SAMP[1], 2D\n"
            "MOV TEMP[2].y, TEMP[1].yyyy\n"
            "MOV TEMP[1].x, TEMP[0].zzzz\n"
            "MOV TEMP[1].yzw, IMM[0].zzzw\n"
            "TEX TEMP[1], TEMP[1], SAMP[1], 2D\n"
            "MOV TEMP[2].z, TEMP[1].zzzz\n"
            "MOV TEMP[2].w, TEMP[0].wwww\n"
            "MOV OUT[0], TEMP[2]\n"
            "END\n";
        c->gamma_fs_h = ++c->next_obj_h;
        cb_create_shader(c, c->gamma_fs_h, PIPE_SHADER_FRAGMENT, k_gamma_fs);
    }

    bh = vgl_get_blend_ex(c, 0u, 12u, VGL_BLEND_S2(0u, 0u, 1u, 0u, 0u, 1u, 0u, 0xFu));
    dh = vgl_get_dsa_ex(c, 0u, 0u, 0u, 0u);
    rh = vgl_get_rs_ex(c, VIRGL_RS_S0_DEPTH_CLIP | (1u << 14), 0u,
                       vgl_f2u(1.0f), vgl_f2u(1.0f), 0u, 0u, 0u);

    vgl_memset(qv, 0, sizeof(qv));
    /* Top-down RT -> Top-down scanout: NDC (-1,+1)->(0,0), (+1,-1)->(1,1) with sy = -rt_h*0.5 */
    qv[0].pos[0] = -1.0f; qv[0].pos[1] =  1.0f; qv[0].pos[3] = 1.0f; qv[0].tc[0][0] = 0.0f; qv[0].tc[0][1] = 0.0f; qv[0].tc[0][3] = 1.0f;
    qv[1].pos[0] =  1.0f; qv[1].pos[1] =  1.0f; qv[1].pos[3] = 1.0f; qv[1].tc[0][0] = 1.0f; qv[1].tc[0][1] = 0.0f; qv[1].tc[0][3] = 1.0f;
    qv[2].pos[0] =  1.0f; qv[2].pos[1] = -1.0f; qv[2].pos[3] = 1.0f; qv[2].tc[0][0] = 1.0f; qv[2].tc[0][1] = 1.0f; qv[2].tc[0][3] = 1.0f;
    qv[3].pos[0] = -1.0f; qv[3].pos[1] = -1.0f; qv[3].pos[3] = 1.0f; qv[3].tc[0][0] = 0.0f; qv[3].tc[0][1] = 1.0f; qv[3].tc[0][3] = 1.0f;

    vb_off = alloc_vb_space(c, sizeof(qv), &vb_res, &vb_dst);
    if (vb_off == 0xFFFFFFFFu) return 0;
    vgl_memcpy(vb_dst, qv, sizeof(qv));

    cb_ensure(c, 64u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 3u));
    cb_push(c, 1u); cb_push(c, 0u); cb_push(c, c->scan_surf_h);
    c->cur_fb_col_h = c->scan_surf_h; c->cur_fb_ds_h = 0u; c->dirty_fb = 1u;

    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_VIEWPORT_STATE, 0u, 7u));
    cb_push(c, 0u);
    cb_push(c, vgl_f2u((float)c->rt_w * 0.5f));
    cb_push(c, vgl_f2u(-(float)c->rt_h * 0.5f));
    cb_push(c, vgl_f2u(0.5f));
    cb_push(c, vgl_f2u((float)c->rt_w * 0.5f));
    cb_push(c, vgl_f2u((float)c->rt_h * 0.5f));
    cb_push(c, vgl_f2u(0.5f));
    c->dirty_vp = 1u;

    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_SCISSOR_STATE, 0u, 3u));
    cb_push(c, 0u); cb_push(c, 0u);
    cb_push(c, (c->rt_w & 0xFFFFu) | ((c->rt_h & 0xFFFFu) << 16));
    c->dirty_scissor = 1u;

    if (c->cur_blend_h != bh) { cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_BLEND, 1u)); cb_push(c, bh); c->cur_blend_h = bh; }
    if (c->cur_dsa_h   != dh) { cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_DSA, 1u));   cb_push(c, dh); c->cur_dsa_h   = dh; }
    if (c->cur_rs_h    != rh) { cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_RASTERIZER, 1u)); cb_push(c, rh); c->cur_rs_h = rh; }
    if (c->cur_ve_h != c->ve_h) { cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u)); cb_push(c, c->ve_h); c->cur_ve_h = c->ve_h; }
    if (c->cur_vs_h != c->clear_vs_h) { cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u)); cb_push(c, c->clear_vs_h); cb_push(c, PIPE_SHADER_VERTEX); c->cur_vs_h = c->clear_vs_h; }
    if (c->cur_fs_h != c->gamma_fs_h) { cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u)); cb_push(c, c->gamma_fs_h); cb_push(c, PIPE_SHADER_FRAGMENT); c->cur_fs_h = c->gamma_fs_h; }

    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 4u));
    cb_push(c, PIPE_SHADER_FRAGMENT); cb_push(c, 0u); cb_push(c, c->rt_sview_h); cb_push(c, c->gamma_lut_sview);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SAMPLER_STATES, 0u, 4u));
    cb_push(c, PIPE_SHADER_FRAGMENT); cb_push(c, 0u); cb_push(c, c->dummy_samp_h); cb_push(c, c->gamma_samp_h);
    c->cur_samp_h[0] = c->dummy_samp_h; c->cur_samp_h[1] = c->gamma_samp_h;
    c->cur_samp_h[2] = 0u; c->cur_samp_h[3] = 0u;

    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_VERTEX_BUFFERS, 0u, 3u));
    cb_push(c, sizeof(vgl_vertex_t)); cb_push(c, vb_off); cb_push(c, vb_res);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u));
    cb_push(c, 0u); cb_push(c, 4u); cb_push(c, PIPE_PRIM_TRIANGLE_FAN); cb_push(c, 0u);
    cb_push(c, 1u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
    cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 3u); cb_push(c, 0u);

    /* Unbind rt_sview_h immediately so next frame's render to rt_surf_h has zero texture-feedback hazard! */
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 3u));
    cb_push(c, PIPE_SHADER_FRAGMENT); cb_push(c, 0u); cb_push(c, c->dummy_tex_sview);
    c->cur_sview_h[0] = c->dummy_tex_sview;
    c->cur_sview_h[1] = 0u; c->cur_sview_h[2] = 0u; c->cur_sview_h[3] = 0u;
    return 1;
}

void vgl_hw_swap_buffers(vgl_ctx_t *c, HDC hdc) {
    int fs, has_gamma;
    if (!c || c->hDev == INVALID_HANDLE_VALUE) return;
    vgl_hw_ensure_rt(c);
    if (!c->rt_res_id) return;

    has_gamma = vgl_poll_gamma_ramp(c, hdc);
    fs = vgl_detect_fullscreen(c);
    if (fs && c->scan_res_id) {
        /* Fullscreen Zero-Readback 1-Kick Present (single fixed scan_res_id avoids QEMU DMA-BUF
         * re-export stall; applies inline GPU Gamma LUT pass when ramp is non-identity)! */
        uint32_t vmask = 0u, imask = 0u, prefix_dw, total_dw;
        viogpu_submit_present_3d_t *hdr;
        DWORD br = 0;

        if (!has_gamma || !vgl_present_with_gamma(c)) {
            cb_ensure(c, 15u);
            cb_push(c, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_COPY_REGION, 0u, 13u));
            cb_push(c, c->scan_res_id);
            cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
            cb_push(c, c->rt_res_id);
            cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
            cb_push(c, c->rt_w); cb_push(c, c->rt_h); cb_push(c, 1u);
        }

        vgl_wait_vblank(c);

        prefix_dw = cb_prepend_ring_transfers(c, &vmask, &imask);
        total_dw  = prefix_dw + c->cb_dw;
        hdr = (viogpu_submit_present_3d_t *)((uint8_t *)(c->cb - prefix_dw) - sizeof(viogpu_submit_present_3d_t));
        hdr->ctx_id     = c->virgl_ctx_id;
        hdr->size       = total_dw * 4u;
        hdr->scanout_id = 0u;
        hdr->res_id     = c->scan_res_id;
        hdr->x = 0u; hdr->y = 0u;
        hdr->width  = c->rt_w;
        hdr->height = c->rt_h;
        DeviceIoControl(c->hDev, IOCTL_VIOGPU_SUBMIT_AND_PRESENT_3D,
                        hdr, sizeof(*hdr) + hdr->size, NULL, 0, &br, NULL);
        cb_commit_ring_transfers(c, vmask, imask);
        c->cb_dw = 0u;
        c->scanout_bound = 1;
        c->fullscreen_active = 1;
    } else {
        /* Windowed GDI Present (natively clipped to overlapping Win98 windows!) */
        viogpu_xfer_3d_t xfer;
        BITMAPINFO bmi;
        DWORD br = 0;
        HDC target_dc = hdc ? hdc : c->hdc;
        int owned_dc = 0;

        if (c->scanout_bound) vgl_hw_restore_desktop_scanout(c);
        vgl_wait_vblank(c);
        vgl_hw_flush(c, 0);

        if (c->rt_backing) {
            vgl_memset(&xfer, 0, sizeof(xfer));
            xfer.ctx_id = c->virgl_ctx_id;
            xfer.res_id = c->rt_res_id;
            xfer.w      = c->rt_w;
            xfer.h      = c->rt_h;
            xfer.d      = 1u;
            xfer.stride = c->rt_w * 4u;
            DeviceIoControl(c->hDev, IOCTL_VIOGPU_TRANSFER_FROM_3D,
                            &xfer, sizeof(xfer), NULL, 0, &br, NULL);

            if (has_gamma) {
                uint32_t npix = c->rt_w * c->rt_h, k;
                uint8_t *p = c->rt_backing;
                for (k = 0u; k < npix; k++, p += 4) {
                    p[0] = c->gamma_lut8[2][p[0]]; /* B */
                    p[1] = c->gamma_lut8[1][p[1]]; /* G */
                    p[2] = c->gamma_lut8[0][p[2]]; /* R */
                }
            }

            if (!target_dc && c->hwnd) { target_dc = GetDC(c->hwnd); owned_dc = 1; }
            if (target_dc) {
                vgl_memset(&bmi, 0, sizeof(bmi));
                bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
                bmi.bmiHeader.biWidth       = (LONG)c->rt_w;
                bmi.bmiHeader.biHeight      = -(LONG)c->rt_h; /* top-down DIB */
                bmi.bmiHeader.biPlanes      = 1;
                bmi.bmiHeader.biBitCount    = 32;
                bmi.bmiHeader.biCompression = BI_RGB;
                SetDIBitsToDevice(target_dc, 0, 0, c->rt_w, c->rt_h, 0, 0,
                                  0, c->rt_h, c->rt_backing, &bmi, DIB_RGB_COLORS);
                if (owned_dc) ReleaseDC(c->hwnd, target_dc);
            }
        }
    }

    c->pres_epoch++;
    /* Advance VB/IB ring cleanly every frame */
    c->vb_idx = (c->vb_idx + 1u) % VGL_VB_RING_COUNT;
    c->vb_off[c->vb_idx]  = 0u;
    c->vb_sent[c->vb_idx] = 0u;
    c->ib_idx = (c->ib_idx + 1u) % VGL_VB_RING_COUNT;
    c->ib_off[c->ib_idx]  = 0u;
    c->ib_sent[c->ib_idx] = 0u;
    vxd_reap_zombies(c, 0);
}

/* =========================================================================
 * Hardware Init & Teardown
 * ========================================================================= */
int vgl_hw_init(vgl_ctx_t *c) {
    viogpu_info_t info;
    viogpu_ctx_create_t creq;
    viogpu_res_info_t ri;
    viogpu_portal_shm_t pshm;
    DWORD br = 0;
    uint32_t i, ctx_id = 0u;

    c->hDev = vxd_acquire_shared_dev();
    if (c->hDev == INVALID_HANDLE_VALUE) return 0;

    vgl_memset(&info, 0, sizeof(info));
    if (!DeviceIoControl(c->hDev, IOCTL_VIOGPU_GET_INFO, NULL, 0, &info, sizeof(info), &br, NULL) ||
        !(info.flags & VIOGPU_FLAG_VIRGL)) {
        vxd_release_shared_dev(c->hDev); c->hDev = INVALID_HANDLE_VALUE;
        return 0;
    }
    c->disp_w = info.cur_w;
    c->disp_h = info.cur_h;
    c->fb_res_id_2d = info.fb_res_id;

    vgl_memset(&creq, 0, sizeof(creq));
    creq.name[0]='v';creq.name[1]='i';creq.name[2]='o';creq.name[3]='g';
    creq.name[4]='p';creq.name[5]='u';creq.name[6]='g';creq.name[7]='l';
    if (!DeviceIoControl(c->hDev, IOCTL_VIOGPU_CTX_CREATE, &creq, sizeof(creq), &ctx_id, sizeof(ctx_id), &br, NULL) ||
        ctx_id == 0u) {
        vxd_release_shared_dev(c->hDev); c->hDev = INVALID_HANDLE_VALUE;
        return 0;
    }
    c->virgl_ctx_id = ctx_id;

    c->tgsi_scratch = (char *)vgl_alloc(VGL_TGSI_SCRATCH_SZ);
    c->vs_consts    = (float *)vgl_alloc(106u * 4u * sizeof(float));
    /* Command buffer with headroom before c->cb for submit header + ring COPY_TRANSFER3D prefixes */
    c->cb_raw = (uint32_t *)vgl_alloc((VGL_CB_MAX_DW + 256u) * 4u);
    if (!c->cb_raw || !c->tgsi_scratch || !c->vs_consts) { vgl_hw_destroy(c); return 0; }
    c->cb = c->cb_raw + 192u;
    c->cb_dw = 0u;

    /* Map IVSHMEM VBL9 hardware VSync counter if available */
    vgl_memset(&pshm, 0, sizeof(pshm));
    if (DeviceIoControl(c->hDev, IOCTL_VIOGPU_MAP_PORTAL_SHM, NULL, 0, &pshm, sizeof(pshm), &br, NULL) &&
        pshm.linear_addr && pshm.size_bytes >= (VGL_VBL_SHM_OFFSET + 32u)) {
        c->vbl_shm = (volatile uint32_t *)(uintptr_t)(pshm.linear_addr + VGL_VBL_SHM_OFFSET);
    }

    /* Triple-buffered streaming VB & IB rings */
    for (i = 0u; i < VGL_VB_RING_COUNT; i++) {
        if (!vxd_create_res(c, PIPE_BUFFER, PIPE_FORMAT_R8_UNORM, VGL_BIND_VERTEX_BUFFER,
                            VGL_VB_RING_BYTES, 1u, 1u, 0u, VGL_VB_RING_BYTES, &ri)) {
            vgl_hw_destroy(c); return 0;
        }
        c->vb_res[i] = ri.res_id;
        c->vb_mem[i] = (uint8_t *)(uintptr_t)ri.backing_linear;

        if (!vxd_create_res(c, PIPE_BUFFER, PIPE_FORMAT_R8_UNORM, VGL_BIND_INDEX_BUFFER,
                            VGL_IB_RING_BYTES, 1u, 1u, 0u, VGL_IB_RING_BYTES, &ri)) {
            vgl_hw_destroy(c); return 0;
        }
        c->ib_res[i] = ri.res_id;
        c->ib_mem[i] = (uint8_t *)(uintptr_t)ri.backing_linear;
    }

    /* 1x1 white dummy texture */
    if (vxd_create_res(c, PIPE_TEXTURE_2D, PIPE_FORMAT_R8G8B8A8_UNORM, VGL_BIND_SAMPLER_VIEW,
                       1u, 1u, 1u, 0u, 4u, &ri)) {
        viogpu_xfer_3d_t xfer;
        c->dummy_tex_res = ri.res_id;
        if (ri.backing_linear) *(uint32_t *)(uintptr_t)ri.backing_linear = 0xFFFFFFFFu;
        vgl_memset(&xfer, 0, sizeof(xfer));
        xfer.ctx_id = c->virgl_ctx_id; xfer.res_id = c->dummy_tex_res;
        xfer.w = 1u; xfer.h = 1u; xfer.d = 1u; xfer.stride = 4u;
        DeviceIoControl(c->hDev, IOCTL_VIOGPU_TRANSFER_TO_3D, &xfer, sizeof(xfer), NULL, 0, &br, NULL);
        c->dummy_tex_sview = ++c->next_obj_h;
        cb_create_sview(c, c->dummy_tex_sview, c->dummy_tex_res, PIPE_FORMAT_R8G8B8A8_UNORM,
                        PIPE_TEXTURE_2D, 0u, 0u, 0u, 0u, 1u, 2u, 3u);
    }

    /* Default dummy sampler state for sparse multi-texture binds */
    c->dummy_samp_h = ++c->next_obj_h;
    cb_ensure(c, 10u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_STATE, 9u));
    cb_push(c, c->dummy_samp_h);
    cb_push(c, VGL_SAMP_S0_EX(PIPE_TEX_WRAP_CLAMP_TO_EDGE, PIPE_TEX_WRAP_CLAMP_TO_EDGE,
                              PIPE_TEX_WRAP_CLAMP_TO_EDGE, PIPE_TEX_FILTER_NEAREST,
                              PIPE_TEX_MIPFILTER_NONE, PIPE_TEX_FILTER_NEAREST, 0u));
    cb_push(c, 0u);
    cb_push(c, vgl_f2u(-1000.0f));
    cb_push(c, vgl_f2u(1000.0f));
    cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);

    /* Single static Vertex Elements descriptor for packed 128-byte vgl_vertex_t */
    c->ve_h = ++c->next_obj_h;
    cb_ensure(c, 2u + 8u * 4u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u + 8u * 4u));
    cb_push(c, c->ve_h);
    for (i = 0u; i < 8u; i++) {
        cb_push(c, i * 16u);                           /* src_offset */
        cb_push(c, 0u);                                /* instance_divisor */
        cb_push(c, 0u);                                /* vertex_buffer_index */
        cb_push(c, PIPE_FORMAT_R32G32B32A32_FLOAT);    /* src_format */
    }
    vgl_hw_flush(c, 0);
    return 1;
}

void vgl_hw_destroy(vgl_ctx_t *c) {
    uint32_t i;
    DWORD br = 0;
    if (!c || c->hDev == INVALID_HANDLE_VALUE || c->hDev == NULL) return;

    vgl_hw_restore_desktop_scanout(c);
    vgl_free_default_rt(c);
    if (c->scratch_res_id) { vxd_destroy_res_now(c, c->scratch_res_id); c->scratch_res_id = 0u; }
    if (c->gamma_lut_res)  { vxd_destroy_res_now(c, c->gamma_lut_res);  c->gamma_lut_res  = 0u; }
    if (c->dummy_tex_res)  { vxd_destroy_res_now(c, c->dummy_tex_res);  c->dummy_tex_res  = 0u; }
    for (i = 0u; i < VGL_VB_RING_COUNT; i++) {
        if (c->vb_res[i]) { vxd_destroy_res_now(c, c->vb_res[i]); c->vb_res[i] = 0u; }
        if (c->ib_res[i]) { vxd_destroy_res_now(c, c->ib_res[i]); c->ib_res[i] = 0u; }
    }
    vxd_reap_zombies(c, 1);

    if (c->virgl_ctx_id) {
        uint32_t cid = c->virgl_ctx_id;
        DeviceIoControl(c->hDev, IOCTL_VIOGPU_CTX_DESTROY, &cid, sizeof(cid), NULL, 0, &br, NULL);
        c->virgl_ctx_id = 0u;
    }
    vxd_release_shared_dev(c->hDev);
    c->hDev = INVALID_HANDLE_VALUE;
    if (c->cb_raw)       { vgl_free(c->cb_raw);       c->cb_raw = NULL; c->cb = NULL; }
    if (c->tgsi_scratch) { vgl_free(c->tgsi_scratch); c->tgsi_scratch = NULL; }
    if (c->vs_consts)    { vgl_free(c->vs_consts);    c->vs_consts = NULL; }
}

/* =========================================================================
 * State Emission (Framebuffer, Viewport, Scissor, Shaders, Constants, Textures)
 * ========================================================================= */
static void vgl_emit_fb(vgl_ctx_t *c, uint32_t *out_w, uint32_t *out_h, int *out_is_fbo) {
    uint32_t col_h = c->rt_surf_h, ds_h = c->ds_surf_h;
    int is_fbo = 0;
    uint32_t w = c->rt_w, h = c->rt_h;

    if (c->bound_fbo && c->fbos) {
        uint32_t i;
        for (i = 0u; i < VGL_MAX_FBOS; i++) {
            if (c->fbos[i].used && c->fbos[i].name == c->bound_fbo) {
                vgl_hw_fbo_update(c, &c->fbos[i]);
                col_h = c->fbos[i].col_surf_h;
                ds_h  = c->fbos[i].ds_surf_h;
                w     = c->fbos[i].width ? c->fbos[i].width : 1u;
                h     = c->fbos[i].height ? c->fbos[i].height : 1u;
                is_fbo = 1;
                break;
            }
        }
    }

    if (c->dirty_fb || c->cur_fb_col_h != col_h || c->cur_fb_ds_h != ds_h) {
        uint32_t nr = col_h ? 1u : 0u;
        cb_ensure(c, 3u + nr);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 2u + nr));
        cb_push(c, nr);
        cb_push(c, ds_h);
        if (nr) cb_push(c, col_h);
        c->cur_fb_col_h = col_h;
        c->cur_fb_ds_h  = ds_h;
        c->dirty_fb     = 0u;
        c->dirty_vp     = 1u;
        c->dirty_scissor = 1u;
    }
    *out_w = w; *out_h = h; *out_is_fbo = is_fbo;
}

static void vgl_emit_vp_and_scissor(vgl_ctx_t *c, uint32_t fb_w, uint32_t fb_h, int is_fbo) {
    const vgl_state_t *s = &c->st;
    if (c->dirty_vp) {
        float vx = (float)s->vp_x;
        float vw = (float)(s->vp_w > 0 ? s->vp_w : 1);
        float vh = (float)(s->vp_h > 0 ? s->vp_h : 1);
        float sy, ty;
        float dn = (float)s->depth_near, df = (float)s->depth_far;
        if (!is_fbo) {
            float vy_top = (float)((int32_t)fb_h - (s->vp_y + s->vp_h));
            sy = -vh * 0.5f;
            ty = vy_top + vh * 0.5f;
        } else {
            sy = vh * 0.5f;
            ty = (float)s->vp_y + vh * 0.5f;
        }
        cb_ensure(c, 8u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_VIEWPORT_STATE, 0u, 7u));
        cb_push(c, 0u);
        cb_push(c, vgl_f2u(vw * 0.5f));
        cb_push(c, vgl_f2u(sy));
        cb_push(c, vgl_f2u((df - dn) * 0.5f));
        cb_push(c, vgl_f2u(vx + vw * 0.5f));
        cb_push(c, vgl_f2u(ty));
        cb_push(c, vgl_f2u((df + dn) * 0.5f));
        c->dirty_vp = 0u;
    }

    if (c->dirty_scissor) {
        int32_t x0 = 0, y0 = 0, x1 = (int32_t)fb_w, y1 = (int32_t)fb_h;
        if (s->scissor_en) {
            x0 = s->sc_x;
            x1 = s->sc_x + s->sc_w;
            if (!is_fbo) {
                y0 = (int32_t)fb_h - (s->sc_y + s->sc_h);
                y1 = (int32_t)fb_h - s->sc_y;
            } else {
                y0 = s->sc_y;
                y1 = s->sc_y + s->sc_h;
            }
            if (x0 < 0) x0 = 0;
            if (x0 > (int32_t)fb_w) x0 = (int32_t)fb_w;
            if (x1 < x0) x1 = x0;
            if (x1 > (int32_t)fb_w) x1 = (int32_t)fb_w;
            if (y0 < 0) y0 = 0;
            if (y0 > (int32_t)fb_h) y0 = (int32_t)fb_h;
            if (y1 < y0) y1 = y0;
            if (y1 > (int32_t)fb_h) y1 = (int32_t)fb_h;
        }
        cb_ensure(c, 4u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_SCISSOR_STATE, 0u, 3u));
        cb_push(c, 0u);
        cb_push(c, ((uint32_t)x0 & 0xFFFFu) | (((uint32_t)y0 & 0xFFFFu) << 16));
        cb_push(c, ((uint32_t)x1 & 0xFFFFu) | (((uint32_t)y1 & 0xFFFFu) << 16));
        c->dirty_scissor = 0u;
    }
}

static uint8_t encode_comb_fn(GLenum fn) {
    switch (fn) {
        case GL_REPLACE:     return 0u;
        case GL_MODULATE:    return 1u;
        case GL_ADD:         return 2u;
        case GL_ADD_SIGNED:  return 3u;
        case GL_INTERPOLATE: return 4u;
        case GL_SUBTRACT:    return 5u;
        case GL_DOT3_RGB:
        case GL_DOT3_RGB_EXT:  return 6u;
        case GL_DOT3_RGBA:
        case GL_DOT3_RGBA_EXT: return 7u;
        default:             return 1u;
    }
}

static uint8_t encode_comb_src(GLenum src) {
    if (src == GL_TEXTURE)       return 0u;
    if (src == GL_CONSTANT)      return 1u;
    if (src == GL_PRIMARY_COLOR) return 2u;
    if (src == GL_PREVIOUS)      return 3u;
    if (src >= GL_TEXTURE0 && src < GL_TEXTURE0 + VGL_MAX_TEX_UNITS) return (uint8_t)(4u + (src - GL_TEXTURE0));
    return 0u;
}

static uint8_t encode_comb_op(GLenum op) {
    if (op == GL_ONE_MINUS_SRC_COLOR) return 1u;
    if (op == GL_SRC_ALPHA)           return 2u;
    if (op == GL_ONE_MINUS_SRC_ALPHA) return 3u;
    return 0u;
}

static uint8_t classify_tex_fmt(GLenum ifmt) {
    switch (ifmt) {
        case GL_ALPHA: case GL_ALPHA4: case GL_ALPHA8: case GL_ALPHA12: case GL_ALPHA16:
            return 2u;
        case GL_LUMINANCE: case GL_LUMINANCE4: case GL_LUMINANCE8: case GL_LUMINANCE12: case GL_LUMINANCE16: case 1:
            return 3u;
        case GL_LUMINANCE_ALPHA: case GL_LUMINANCE4_ALPHA4: case GL_LUMINANCE8_ALPHA8: case 2:
            return 4u;
        case GL_INTENSITY: case GL_INTENSITY4: case GL_INTENSITY8: case GL_INTENSITY12: case GL_INTENSITY16:
            return 5u;
        case GL_RGB: case GL_RGB4: case GL_RGB5: case GL_RGB8: case GL_RGB10: case GL_RGB12: case GL_RGB16:
        case GL_R3_G3_B2: case GL_COMPRESSED_RGB_S3TC_DXT1_EXT: case GL_COMPRESSED_RGB_ARB: case 3:
            return 1u;
        default:
            return 0u; /* RGBA */
    }
}

static int mat_is_identity(const float m[16]) {
    return (m[0]==1.0f && m[5]==1.0f && m[10]==1.0f && m[15]==1.0f &&
            m[1]==0.0f && m[2]==0.0f && m[3]==0.0f && m[4]==0.0f &&
            m[6]==0.0f && m[7]==0.0f && m[8]==0.0f && m[9]==0.0f &&
            m[11]==0.0f && m[12]==0.0f && m[13]==0.0f && m[14]==0.0f);
}

static void store_mat_rowmajor(float *dst16, const float colm[16]) {
    int r, k;
    for (r = 0; r < 4; r++)
        for (k = 0; k < 4; k++)
            dst16[r * 4 + k] = colm[k * 4 + r];
}

static void get_tex_swizzle(GLenum ifmt, uint32_t sw[4]);
static uint32_t calc_mip_count(uint32_t w, uint32_t h);

static void vgl_invalidate_sviews_for_res(vgl_ctx_t *c, uint32_t res_id) {
    uint32_t i, u;
    if (!c || !res_id) return;
    for (i = 0u; i < VGL_SVIEW_CACHE_SIZE; i++) {
        vgl_sview_entry_t *e = &c->sview_cache[i];
        if (e->used && e->res_id == res_id) {
            for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) {
                if (c->cur_sview_h[u] == e->handle) c->cur_sview_h[u] = 0u;
            }
            if (c->cb) cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_VIEW, e->handle);
            e->used = 0u;
            e->handle = 0u;
            e->res_id = 0u;
        }
    }
}

static uint32_t vgl_get_sview(vgl_ctx_t *c, const vgl_tex_obj_t *t) {
    uint32_t target, last_layer, max_res, first_lvl, last_lvl;
    uint32_t i, best = 0u, best_lru = 0xFFFFFFFFu;
    uint32_t sw[4];
    viogpu_ctx_res_t att;
    DWORD br = 0;

    if (!c || !t || !t->res_id) return c ? c->dummy_tex_sview : 0u;

    target     = t->res_target ? t->res_target :
                 ((t->target_kind == 3u) ? PIPE_TEXTURE_CUBE :
                  (t->target_kind == 1u) ? PIPE_TEXTURE_1D : PIPE_TEXTURE_2D);
    last_layer = (target == PIPE_TEXTURE_CUBE) ? 5u : 0u;
    max_res    = t->res_last_lvl;
    first_lvl  = (t->base_level <= max_res) ? t->base_level : max_res;
    last_lvl   = t->max_level;
    if (last_lvl > t->max_level_loaded) last_lvl = t->max_level_loaded;
    if (last_lvl > max_res)             last_lvl = max_res;
    if (last_lvl < first_lvl)           last_lvl = first_lvl;

    for (i = 0u; i < VGL_SVIEW_CACHE_SIZE; i++) {
        vgl_sview_entry_t *e = &c->sview_cache[i];
        if (e->used && e->res_id == t->res_id && e->pipe_fmt == t->pipe_fmt &&
            e->target == target && e->ifmt == t->internal_fmt &&
            e->first_lvl == first_lvl && e->last_lvl == last_lvl && e->last_layer == last_layer) {
            e->lru = ++c->lru_clock;
            return e->handle;
        }
        if (!e->used) { best = i; best_lru = 0u; }
        else if (e->lru < best_lru) { best_lru = e->lru; best = i; }
    }

    if (c->sview_cache[best].used) {
        uint32_t u;
        for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) {
            if (c->cur_sview_h[u] == c->sview_cache[best].handle) c->cur_sview_h[u] = 0u;
        }
        cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_VIEW, c->sview_cache[best].handle);
    }

    /* Idempotent CTX_ATTACH guarantees DrvShareLists textures work on every context! */
    att.ctx_id = c->virgl_ctx_id;
    att.res_id = t->res_id;
    DeviceIoControl(c->hDev, IOCTL_VIOGPU_CTX_ATTACH, &att, sizeof(att), NULL, 0, &br, NULL);

    get_tex_swizzle(t->internal_fmt, sw);
    {
        vgl_sview_entry_t *e = &c->sview_cache[best];
        e->used       = 1u;
        e->lru        = ++c->lru_clock;
        e->handle     = ++c->next_obj_h;
        e->res_id     = t->res_id;
        e->pipe_fmt   = t->pipe_fmt;
        e->target     = target;
        e->ifmt       = t->internal_fmt;
        e->first_lvl  = first_lvl;
        e->last_lvl   = last_lvl;
        e->last_layer = last_layer;
        cb_create_sview(c, e->handle, t->res_id, t->pipe_fmt, target,
                        first_lvl, last_lvl, last_layer, sw[0], sw[1], sw[2], sw[3]);
        return e->handle;
    }
}

static void vgl_ensure_helper_shaders(vgl_ctx_t *c) {
    if (!c->clear_vs_h) {
        static const char k_clear_vs[] =
            "VERT\n"
            "DCL IN[0]\n"
            "DCL IN[1]\n"
            "DCL IN[2]\n"
            "DCL IN[3]\n"
            "DCL IN[4]\n"
            "DCL OUT[0], POSITION\n"
            "DCL OUT[1], COLOR\n"
            "DCL OUT[2], GENERIC[0]\n"
            "MOV OUT[0], IN[0]\n"
            "MOV OUT[1], IN[2]\n"
            "MOV OUT[2], IN[4]\n"
            "END\n";
        c->clear_vs_h = ++c->next_obj_h;
        cb_create_shader(c, c->clear_vs_h, PIPE_SHADER_VERTEX, k_clear_vs);
    }
    if (!c->clear_fs_h) {
        static const char k_clear_fs[] =
            "FRAG\n"
            "DCL IN[0], COLOR, COLOR\n"
            "DCL OUT[0], COLOR\n"
            "MOV OUT[0], IN[0]\n"
            "END\n";
        c->clear_fs_h = ++c->next_obj_h;
        cb_create_shader(c, c->clear_fs_h, PIPE_SHADER_FRAGMENT, k_clear_fs);
    }
    if (!c->bmp_fs_h) {
        static const char k_bmp_fs[] =
            "FRAG\n"
            "DCL IN[0], COLOR, COLOR\n"
            "DCL IN[1], GENERIC[0], PERSPECTIVE\n"
            "DCL SAMP[0]\n"
            "DCL OUT[0], COLOR\n"
            "DCL TEMP[0]\n"
            "TEX TEMP[0], IN[1], SAMP[0], 2D\n"
            "MOV OUT[0], TEMP[0]\n"
            "END\n";
        c->bmp_fs_h = ++c->next_obj_h;
        cb_create_shader(c, c->bmp_fs_h, PIPE_SHADER_FRAGMENT, k_bmp_fs);
    }
}

static void vgl_emit_draw_state(vgl_ctx_t *c) {
    const vgl_state_t *s = &c->st;
    float *vs_c = c->vs_consts;
    float *fs_c = c->fs_consts;
    uint32_t fb_w = 1u, fb_h = 1u, u, i, h;
    int is_fbo = 0;
    vgl_vs_key_t vkey;
    vgl_fs_key_t fkey;
    uint32_t sviews[VGL_MAX_TEX_UNITS];
    uint32_t samps[VGL_MAX_TEX_UNITS];
    uint32_t max_active_u = 0u;
    float mvp[16], mv_inv[16];
    const float *mv   = s->mv_stack[s->mv_top];
    const float *proj = s->proj_stack[s->proj_top];

    if (!vs_c) return;

    vgl_hw_ensure_rt(c);
    vgl_emit_fb(c, &fb_w, &fb_h, &is_fbo);
    vgl_emit_vp_and_scissor(c, fb_w, fb_h, is_fbo);

    /* Blend / DSA / RS objects */
    h = vgl_get_blend(c);
    if (c->cur_blend_h != h) {
        cb_ensure(c, 2u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_BLEND, 1u));
        cb_push(c, h);
        c->cur_blend_h = h;
    }
    if (c->dirty_blend_col) {
        cb_ensure(c, 5u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_BLEND_COLOR, 0u, 4u));
        for (i = 0u; i < 4u; i++) cb_push(c, vgl_f2u(s->blend_color[i]));
        c->dirty_blend_col = 0u;
    }

    h = vgl_get_dsa(c);
    if (c->cur_dsa_h != h) {
        cb_ensure(c, 2u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_DSA, 1u));
        cb_push(c, h);
        c->cur_dsa_h = h;
    }
    if (c->dirty_stencil_ref) {
        cb_ensure(c, 2u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_STENCIL_REF, 0u, 1u));
        cb_push(c, ((uint32_t)s->stencil_ref[0] & 0xFFu) | (((uint32_t)s->stencil_ref[1] & 0xFFu) << 8));
        c->dirty_stencil_ref = 0u;
    }

    h = vgl_get_rs(c, is_fbo);
    if (c->cur_rs_h != h) {
        cb_ensure(c, 2u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_RASTERIZER, 1u));
        cb_push(c, h);
        c->cur_rs_h = h;
    }

    if (c->cur_ve_h != c->ve_h) {
        cb_ensure(c, 2u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u));
        cb_push(c, c->ve_h);
        c->cur_ve_h = c->ve_h;
    }

    /* Resolve active textures, sampler views & sampler states */
    vgl_memset(&vkey, 0, sizeof(vkey));
    vgl_memset(&fkey, 0, sizeof(fkey));
    for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) {
        const vgl_tex_unit_t *tu = &s->tu[u];
        GLenum tgt = 0u;
        uint8_t kind = 0u;
        vgl_tex_obj_t *tobj = NULL;
        sviews[u] = c->dummy_tex_sview;
        samps[u]  = 0u;

        /* OpenGL target priority: CUBE > 2D > 1D */
        if (tu->en_cube)    { tgt = GL_TEXTURE_CUBE_MAP; kind = 3u; }
        else if (tu->en_2d) { tgt = GL_TEXTURE_2D;       kind = 2u; }
        else if (tu->en_1d) { tgt = GL_TEXTURE_1D;       kind = 1u; }

        if (kind != 0u) {
            tobj = vgl_get_bound_tex(c, u, tgt);
            if (tobj && tobj->res_id) {
                uint32_t sv = vgl_get_sview(c, tobj);
                if (sv) {
                    sviews[u] = sv;
                    samps[u]  = vgl_get_sampler(c, tobj, tu->lod_bias);
                    fkey.tex_kind[u]     = kind;
                    fkey.tex_fmt_kind[u] = classify_tex_fmt(tobj->internal_fmt);
                    vkey.tex_active |= (uint8_t)(1u << u);
                    max_active_u = u + 1u;
                }
            }
        }

        if (fkey.tex_kind[u]) {
            switch (tu->env_mode) {
                case GL_MODULATE: fkey.env_mode[u] = 0u; break;
                case GL_DECAL:    fkey.env_mode[u] = 1u; break;
                case GL_BLEND:    fkey.env_mode[u] = 2u; break;
                case GL_REPLACE:  fkey.env_mode[u] = 3u; break;
                case GL_ADD:      fkey.env_mode[u] = 4u; break;
                case GL_COMBINE:  fkey.env_mode[u] = 5u; break;
                default:          fkey.env_mode[u] = 0u; break;
            }
            if (fkey.env_mode[u] == 5u) {
                uint32_t k;
                fkey.comb_rgb[u] = encode_comb_fn(tu->comb_rgb);
                fkey.comb_a[u]   = encode_comb_fn(tu->comb_alpha);
                for (k = 0u; k < 3u; k++) {
                    fkey.src_rgb[u][k] = encode_comb_src(tu->src_rgb[k]);
                    fkey.src_a[u][k]   = encode_comb_src(tu->src_alpha[k]);
                    fkey.op_rgb[u][k]  = encode_comb_op(tu->op_rgb[k]);
                    fkey.op_a[u][k]    = encode_comb_op(tu->op_alpha[k]);
                }
                fkey.scale_rgb[u] = (tu->rgb_scale > 3.0f) ? 2u : (tu->rgb_scale > 1.5f ? 1u : 0u);
                fkey.scale_a[u]   = (tu->alpha_scale > 3.0f) ? 2u : (tu->alpha_scale > 1.5f ? 1u : 0u);
            }
            if (!mat_is_identity(tu->mat_stack[tu->mat_top])) {
                vkey.tex_mat_mask |= (uint8_t)(1u << u);
            }
            for (i = 0u; i < 4u; i++) {
                if (tu->gen_en[i]) {
                    uint32_t gm = 1u;
                    if (tu->gen_mode[i] == GL_EYE_LINEAR)          gm = 2u;
                    else if (tu->gen_mode[i] == GL_SPHERE_MAP)     gm = 3u;
                    else if (tu->gen_mode[i] == GL_REFLECTION_MAP) gm = 4u;
                    else if (tu->gen_mode[i] == GL_NORMAL_MAP)     gm = 5u;
                    vkey.tex_gen_key[u >> 1] |= (gm << ((u & 1u) * 16u + i * 4u));
                }
            }
        }
    }

    if (max_active_u > 0u) {
        int sv_chg = 0, ss_chg = 0;
        for (u = 0u; u < max_active_u; u++) {
            if (c->cur_sview_h[u] != sviews[u]) sv_chg = 1;
            if (samps[u] && c->cur_samp_h[u] != samps[u]) ss_chg = 1;
        }
        if (sv_chg) {
            cb_ensure(c, 3u + max_active_u);
            cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 2u + max_active_u));
            cb_push(c, PIPE_SHADER_FRAGMENT);
            cb_push(c, 0u);
            for (u = 0u; u < max_active_u; u++) { cb_push(c, sviews[u]); c->cur_sview_h[u] = sviews[u]; }
            for (u = max_active_u; u < VGL_MAX_TEX_UNITS; u++) c->cur_sview_h[u] = 0u;
        }
        if (ss_chg) {
            cb_ensure(c, 3u + max_active_u);
            cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SAMPLER_STATES, 0u, 2u + max_active_u));
            cb_push(c, PIPE_SHADER_FRAGMENT);
            cb_push(c, 0u);
            for (u = 0u; u < max_active_u; u++) {
                uint32_t sh = samps[u] ? samps[u] : (c->cur_samp_h[u] ? c->cur_samp_h[u] : c->dummy_samp_h);
                cb_push(c, sh);
                c->cur_samp_h[u] = sh;
            }
            for (u = max_active_u; u < VGL_MAX_TEX_UNITS; u++) c->cur_samp_h[u] = 0u;
        }
    }

    /* Assemble VS/FS keys */
    if (s->lighting_en)        vkey.flags |= (1u << 0);
    if (s->normalize_en)       vkey.flags |= (1u << 1);
    if (s->rescale_normal_en)  vkey.flags |= (1u << 2);
    if (s->light_local_viewer) vkey.flags |= (1u << 3);
    if (s->light_two_side)     vkey.flags |= (1u << 4);
    if (s->sep_specular || s->color_sum_en) { vkey.flags |= (1u << 5); fkey.sep_spec = 1u; }
    if (s->color_mat_en) {
        if (s->color_mat_face != GL_BACK)  vkey.flags |= (1u << 6);  /* front ColorMaterial */
        if (s->color_mat_face != GL_FRONT) vkey.flags |= (1u << 15); /* back ColorMaterial */
        switch (s->color_mat_mode) {
            case GL_AMBIENT:  vkey.cmat_mode = 1u; break;
            case GL_DIFFUSE:  vkey.cmat_mode = 2u; break;
            case GL_SPECULAR: vkey.cmat_mode = 3u; break;
            case GL_EMISSION: vkey.cmat_mode = 4u; break;
            default:          vkey.cmat_mode = 0u; break;
        }
    }
    if (s->fog_en) {
        vkey.flags |= (1u << 7);
        if (s->fog_coord_src == GL_FOG_COORD) vkey.flags |= (1u << 8);
        fkey.fog_mode = (s->fog_mode == GL_EXP) ? 2u : (s->fog_mode == GL_EXP2 ? 3u : 1u);
    }
    for (i = 0u; i < VGL_MAX_CLIP_PLANES; i++) {
        if (s->clip_en[i]) vkey.flags |= (1u << (9u + i));
    }
    if (s->lighting_en) {
        for (i = 0u; i < VGL_MAX_LIGHTS; i++) {
            if (s->lights[i].enabled) {
                vkey.light_mask |= (1u << i);
                if (s->lights[i].position[3] != 0.0f) {
                    vkey.light_mask |= (1u << (8u + i));
                    if (s->lights[i].spot_cutoff < 180.0f) vkey.light_mask |= (1u << (16u + i));
                }
            }
        }
    }

    h = vgl_get_vs(c, &vkey);
    if (c->cur_vs_h != h) {
        cb_ensure(c, 3u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u));
        cb_push(c, h);
        cb_push(c, PIPE_SHADER_VERTEX);
        c->cur_vs_h = h;
    }
    h = vgl_get_fs(c, &fkey);
    if (c->cur_fs_h != h) {
        cb_ensure(c, 3u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u));
        cb_push(c, h);
        cb_push(c, PIPE_SHADER_FRAGMENT);
        c->cur_fs_h = h;
    }

    /* Upload VS Constants (count matches vgl_vs_const_count(&vkey) EXACTLY!) */
    vgl_mat_mul(mvp, proj, mv);
    store_mat_rowmajor(&vs_c[0], mvp);
    store_mat_rowmajor(&vs_c[16], mv);
    if (vgl_mat_invert(mv_inv, mv)) {
        /* NormalMatrix = transpose(inverse(MV)) -> row-major = inverse(MV) column-major! */
        for (i = 0u; i < 3u; i++) {
            vs_c[(8u + i) * 4u + 0u] = mv_inv[i * 4u + 0u];
            vs_c[(8u + i) * 4u + 1u] = mv_inv[i * 4u + 1u];
            vs_c[(8u + i) * 4u + 2u] = mv_inv[i * 4u + 2u];
            vs_c[(8u + i) * 4u + 3u] = 0.0f;
        }
    } else {
        for (i = 0u; i < 3u; i++) {
            vs_c[(8u + i) * 4u + 0u] = mv[0 * 4 + i];
            vs_c[(8u + i) * 4u + 1u] = mv[1 * 4 + i];
            vs_c[(8u + i) * 4u + 2u] = mv[2 * 4 + i];
            vs_c[(8u + i) * 4u + 3u] = 0.0f;
        }
    }
    {
        float f = vgl_sqrtf(vs_c[8*4+2]*vs_c[8*4+2] + vs_c[9*4+2]*vs_c[9*4+2] + vs_c[10*4+2]*vs_c[10*4+2]);
        vs_c[8u * 4u + 3u] = (f > 1e-6f) ? (1.0f / f) : 1.0f;
    }

    for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) {
        if (vkey.tex_mat_mask & (1u << u)) {
            store_mat_rowmajor(&vs_c[(11u + u * 4u) * 4u], s->tu[u].mat_stack[s->tu[u].mat_top]);
        }
    }
    for (i = 0u; i < VGL_MAX_CLIP_PLANES; i++) {
        vgl_memcpy(&vs_c[(27u + i) * 4u], s->clip_plane[i], 16u);
    }

    {
        uint32_t vs_vecs = vgl_vs_const_count(&vkey);

        if (s->lighting_en) {
            vgl_memcpy(&vs_c[33u * 4u], s->light_ambient, 16u);
            vgl_memcpy(&vs_c[34u * 4u], s->mat[0].ambient, 16u);
            vgl_memcpy(&vs_c[35u * 4u], s->mat[0].diffuse, 16u);
            vgl_memcpy(&vs_c[36u * 4u], s->mat[0].specular, 12u);
            vs_c[36u * 4u + 3u] = s->mat[0].shininess;
            vgl_memcpy(&vs_c[37u * 4u], s->mat[0].emission, 16u);
            for (i = 0u; i < VGL_MAX_LIGHTS; i++) {
                const vgl_light_t *lt = &s->lights[i];
                uint32_t lb = (38u + i * 6u) * 4u;
                if (!lt->enabled) continue;
                vgl_memcpy(&vs_c[lb + 0u], lt->ambient, 16u);
                vgl_memcpy(&vs_c[lb + 4u], lt->diffuse, 16u);
                vgl_memcpy(&vs_c[lb + 8u], lt->specular, 16u);
                if (lt->position[3] == 0.0f) {
                    float len = vgl_sqrtf(lt->position[0]*lt->position[0] + lt->position[1]*lt->position[1] + lt->position[2]*lt->position[2]);
                    float inv = (len > 1e-6f) ? (1.0f / len) : 1.0f;
                    vs_c[lb + 12u] = lt->position[0] * inv;
                    vs_c[lb + 13u] = lt->position[1] * inv;
                    vs_c[lb + 14u] = lt->position[2] * inv;
                    vs_c[lb + 15u] = 0.0f;
                } else {
                    vgl_memcpy(&vs_c[lb + 12u], lt->position, 16u);
                }
                {
                    float len = vgl_sqrtf(lt->spot_dir[0]*lt->spot_dir[0] + lt->spot_dir[1]*lt->spot_dir[1] + lt->spot_dir[2]*lt->spot_dir[2]);
                    float inv = (len > 1e-6f) ? (1.0f / len) : 1.0f;
                    vs_c[lb + 16u] = lt->spot_dir[0] * inv;
                    vs_c[lb + 17u] = lt->spot_dir[1] * inv;
                    vs_c[lb + 18u] = lt->spot_dir[2] * inv;
                    vs_c[lb + 19u] = lt->spot_cos_cutoff;
                }
                vs_c[lb + 20u] = lt->atten_const;
                vs_c[lb + 21u] = lt->atten_linear;
                vs_c[lb + 22u] = lt->atten_quad;
                vs_c[lb + 23u] = lt->spot_exp;
            }
            if (s->light_two_side) {
                vgl_memcpy(&vs_c[102u * 4u], s->mat[1].ambient, 16u);
                vgl_memcpy(&vs_c[103u * 4u], s->mat[1].diffuse, 16u);
                vgl_memcpy(&vs_c[104u * 4u], s->mat[1].specular, 12u);
                vs_c[104u * 4u + 3u] = s->mat[1].shininess;
                vgl_memcpy(&vs_c[105u * 4u], s->mat[1].emission, 16u);
            }
        }
        if (vkey.tex_gen_key[0] != 0u || vkey.tex_gen_key[1] != 0u) {
            for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) {
                for (i = 0u; i < 4u; i++) {
                    const float *pl = (s->tu[u].gen_mode[i] == GL_EYE_LINEAR)
                                    ? s->tu[u].gen_eye[i] : s->tu[u].gen_obj[i];
                    vgl_memcpy(&vs_c[(86u + u * 4u + i) * 4u], pl, 16u);
                }
            }
        }

        cb_ensure(c, 3u + vs_vecs * 4u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER, 0u, 2u + vs_vecs * 4u));
        cb_push(c, PIPE_SHADER_VERTEX);
        cb_push(c, 0u);
        for (i = 0u; i < vs_vecs * 4u; i++) cb_push(c, vgl_f2u(vs_c[i]));
    }

    /* Upload FS Constants (8 vec4s = 32 dwords) */
    for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) vgl_memcpy(&fs_c[u * 4u], s->tu[u].env_color, 16u);
    vgl_memcpy(&fs_c[4u * 4u], s->fog_color, 16u);
    {
        float denom = s->fog_end - s->fog_start;
        fs_c[5u * 4u + 0u] = s->fog_end;
        fs_c[5u * 4u + 1u] = (denom != 0.0f) ? (1.0f / denom) : 1.0f;
        fs_c[5u * 4u + 2u] = s->fog_density;
        fs_c[5u * 4u + 3u] = 1.4426950408889634f;
    }
    fs_c[6u * 4u + 0u] = 0.0f; fs_c[6u * 4u + 1u] = 0.5f;
    fs_c[6u * 4u + 2u] = 1.0f; fs_c[6u * 4u + 3u] = 2.0f;
    fs_c[7u * 4u + 0u] = 4.0f; fs_c[7u * 4u + 1u] = -0.5f;
    fs_c[7u * 4u + 2u] = 0.0f; fs_c[7u * 4u + 3u] = 1.0f;

    cb_ensure(c, 3u + 32u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER, 0u, 2u + 32u));
    cb_push(c, PIPE_SHADER_FRAGMENT);
    cb_push(c, 0u);
    for (i = 0u; i < 32u; i++) cb_push(c, vgl_f2u(fs_c[i]));

    c->dirty_state = 0u;
}

/* =========================================================================
 * Clear & Draw Primitives
 * ========================================================================= */
void vgl_hw_clear(vgl_ctx_t *c, GLbitfield mask) {
    const vgl_state_t *s;
    uint32_t fb_w = 1u, fb_h = 1u, buffers = 0u;
    int is_fbo = 0;
    int do_col, do_dep, do_stn;
    int sc_clipped = 0, partial_col, partial_stn;
    union { double d; uint32_t u[2]; } du;

    if (!c || c->hDev == INVALID_HANDLE_VALUE) return;
    s = &c->st;
    vgl_hw_ensure_rt(c);
    vgl_emit_fb(c, &fb_w, &fb_h, &is_fbo);
    vgl_emit_vp_and_scissor(c, fb_w, fb_h, is_fbo);

    do_col = ((mask & GL_COLOR_BUFFER_BIT) && c->cur_fb_col_h && s->draw_buffer != GL_NONE &&
              (s->color_mask[0] || s->color_mask[1] || s->color_mask[2] || s->color_mask[3]));
    do_dep = ((mask & GL_DEPTH_BUFFER_BIT) && c->cur_fb_ds_h && s->depth_mask);
    do_stn = ((mask & GL_STENCIL_BUFFER_BIT) && c->cur_fb_ds_h && ((s->stencil_wmask[0] & 0xFFu) != 0u));
    if (!do_col && !do_dep && !do_stn) return;

    if (s->scissor_en) {
        if (s->sc_w <= 0 || s->sc_h <= 0 ||
            s->sc_x >= (int32_t)fb_w || s->sc_y >= (int32_t)fb_h ||
            (s->sc_x + s->sc_w) <= 0 || (s->sc_y + s->sc_h) <= 0) {
            return; /* Empty scissor box: nothing to clear */
        }
        if (s->sc_x > 0 || s->sc_y > 0 ||
            (s->sc_x + s->sc_w) < (int32_t)fb_w || (s->sc_y + s->sc_h) < (int32_t)fb_h) {
            sc_clipped = 1;
        }
    }
    partial_col = do_col && !(s->color_mask[0] && s->color_mask[1] && s->color_mask[2] && s->color_mask[3]);
    partial_stn = do_stn && ((s->stencil_wmask[0] & 0xFFu) != 0xFFu);

    /* VIRGL_CCMD_CLEAR ignores scissor, colorMask, depthMask & stencilMask -> use quad clear when clipped/masked! */
    if (sc_clipped || partial_col || partial_stn) {
        uint32_t cmask = do_col ? ((s->color_mask[0] ? 1u : 0u) | (s->color_mask[1] ? 2u : 0u) |
                                   (s->color_mask[2] ? 4u : 0u) | (s->color_mask[3] ? 8u : 0u)) : 0u;
        uint32_t bh = vgl_get_blend_ex(c, 0u, 12u, VGL_BLEND_S2(0u, 0u, 1u, 0u, 0u, 1u, 0u, cmask));
        uint32_t ds0 = VGL_DSA_S0(do_dep ? 1u : 0u, do_dep ? 1u : 0u, PIPE_FUNC_ALWAYS, 0u, PIPE_FUNC_ALWAYS);
        uint32_t ds1 = do_stn ? (1u | (PIPE_FUNC_ALWAYS << 1) | (2u << 4) | (2u << 7) | (2u << 10) |
                                 (0xFFu << 13) | ((s->stencil_wmask[0] & 0xFFu) << 21)) : 0u;
        uint32_t dh = vgl_get_dsa_ex(c, ds0, ds1, ds1, 0u);
        uint32_t rh = vgl_get_rs_ex(c, VIRGL_RS_S0_DEPTH_CLIP | (1u << 14), 0u,
                                    vgl_f2u(1.0f), vgl_f2u(1.0f), 0u, 0u, 0u);
        uint32_t vb_res = 0u, vb_off;
        uint8_t *vb_dst = NULL;
        vgl_vertex_t qv[4];
        float z_ndc = 2.0f * vgl_clampf((float)s->clear_depth, 0.0f, 1.0f) - 1.0f;
        float sy = is_fbo ? ((float)fb_h * 0.5f) : (-(float)fb_h * 0.5f);
        uint32_t i;

        vgl_ensure_helper_shaders(c);

        /* Full-FB viewport with [0,1] depth range so NDC quad maps 1:1 to framebuffer & clear_depth */
        cb_ensure(c, 32u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_VIEWPORT_STATE, 0u, 7u));
        cb_push(c, 0u);
        cb_push(c, vgl_f2u((float)fb_w * 0.5f));
        cb_push(c, vgl_f2u(sy));
        cb_push(c, vgl_f2u(0.5f));
        cb_push(c, vgl_f2u((float)fb_w * 0.5f));
        cb_push(c, vgl_f2u((float)fb_h * 0.5f));
        cb_push(c, vgl_f2u(0.5f));
        c->dirty_vp = 1u;

        if (c->cur_blend_h != bh) { cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_BLEND, 1u)); cb_push(c, bh); c->cur_blend_h = bh; }
        if (c->cur_dsa_h   != dh) { cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_DSA, 1u));   cb_push(c, dh); c->cur_dsa_h   = dh; }
        if (c->cur_rs_h    != rh) { cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_RASTERIZER, 1u)); cb_push(c, rh); c->cur_rs_h = rh; }
        if (c->cur_ve_h != c->ve_h) { cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u)); cb_push(c, c->ve_h); c->cur_ve_h = c->ve_h; }
        if (do_stn) {
            uint32_t sr = (uint32_t)s->clear_stencil & 0xFFu;
            cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_STENCIL_REF, 0u, 1u));
            cb_push(c, sr | (sr << 8));
            c->dirty_stencil_ref = 1u;
        }
        if (c->cur_vs_h != c->clear_vs_h) {
            cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u));
            cb_push(c, c->clear_vs_h); cb_push(c, PIPE_SHADER_VERTEX);
            c->cur_vs_h = c->clear_vs_h;
        }
        if (c->cur_fs_h != c->clear_fs_h) {
            cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u));
            cb_push(c, c->clear_fs_h); cb_push(c, PIPE_SHADER_FRAGMENT);
            c->cur_fs_h = c->clear_fs_h;
        }

        vgl_memset(qv, 0, sizeof(qv));
        qv[0].pos[0] = -1.0f; qv[0].pos[1] = -1.0f;
        qv[1].pos[0] =  1.0f; qv[1].pos[1] = -1.0f;
        qv[2].pos[0] =  1.0f; qv[2].pos[1] =  1.0f;
        qv[3].pos[0] = -1.0f; qv[3].pos[1] =  1.0f;
        for (i = 0u; i < 4u; i++) {
            qv[i].pos[2] = z_ndc; qv[i].pos[3] = 1.0f;
            qv[i].col[0] = s->clear_color[0]; qv[i].col[1] = s->clear_color[1];
            qv[i].col[2] = s->clear_color[2]; qv[i].col[3] = s->clear_color[3];
        }

        vb_off = alloc_vb_space(c, sizeof(qv), &vb_res, &vb_dst);
        if (vb_off == 0xFFFFFFFFu) return;
        vgl_memcpy(vb_dst, qv, sizeof(qv));

        cb_ensure(c, 18u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_VERTEX_BUFFERS, 0u, 3u));
        cb_push(c, sizeof(vgl_vertex_t)); cb_push(c, vb_off); cb_push(c, vb_res);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u));
        cb_push(c, 0u); cb_push(c, 4u); cb_push(c, PIPE_PRIM_TRIANGLE_FAN); cb_push(c, 0u);
        cb_push(c, 1u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 3u); cb_push(c, 0u);
        return;
    }

    if (do_col) buffers |= PIPE_CLEAR_COLOR0;
    if (do_dep) buffers |= PIPE_CLEAR_DEPTH;
    if (do_stn) buffers |= PIPE_CLEAR_STENCIL;

    du.d = s->clear_depth;
    cb_ensure(c, 9u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CLEAR, 0u, 8u));
    cb_push(c, buffers);
    cb_push(c, vgl_f2u(s->clear_color[0]));
    cb_push(c, vgl_f2u(s->clear_color[1]));
    cb_push(c, vgl_f2u(s->clear_color[2]));
    cb_push(c, vgl_f2u(s->clear_color[3]));
    cb_push(c, du.u[0]);
    cb_push(c, du.u[1]);
    cb_push(c, (uint32_t)(s->clear_stencil & 0xFF));
}

static uint32_t alloc_vb_space(vgl_ctx_t *c, uint32_t bytes, uint32_t *out_res, uint8_t **out_ptr) {
    uint32_t off;
    if (bytes > VGL_VB_RING_BYTES) return 0xFFFFFFFFu;
    if (c->vb_off[c->vb_idx] + bytes > VGL_VB_RING_BYTES) {
        vgl_hw_flush(c, 0);
        c->vb_idx = (c->vb_idx + 1u) % VGL_VB_RING_COUNT;
        if (c->vb_off[c->vb_idx] > 0u) vgl_hw_flush(c, 1);
        c->vb_off[c->vb_idx]  = 0u;
        c->vb_sent[c->vb_idx] = 0u;
    }
    off = c->vb_off[c->vb_idx];
    c->vb_off[c->vb_idx] = (off + bytes + 15u) & ~15u;
    *out_res = c->vb_res[c->vb_idx];
    *out_ptr = c->vb_mem[c->vb_idx] + off;
    return off;
}

static uint32_t alloc_ib_space(vgl_ctx_t *c, uint32_t bytes, uint32_t *out_res, uint8_t **out_ptr) {
    uint32_t off;
    if (bytes > VGL_IB_RING_BYTES) return 0xFFFFFFFFu;
    if (c->ib_off[c->ib_idx] + bytes > VGL_IB_RING_BYTES) {
        vgl_hw_flush(c, 0);
        c->ib_idx = (c->ib_idx + 1u) % VGL_VB_RING_COUNT;
        if (c->ib_off[c->ib_idx] > 0u) vgl_hw_flush(c, 1);
        c->ib_off[c->ib_idx]  = 0u;
        c->ib_sent[c->ib_idx] = 0u;
    }
    off = c->ib_off[c->ib_idx];
    c->ib_off[c->ib_idx] = (off + bytes + 15u) & ~15u;
    *out_res = c->ib_res[c->ib_idx];
    *out_ptr = c->ib_mem[c->ib_idx] + off;
    return off;
}

void vgl_hw_draw_vertices(vgl_ctx_t *c, GLenum gl_mode, const vgl_vertex_t *verts, uint32_t vcount,
                          const uint32_t *indices, uint32_t icount) {
    uint32_t pipe_prim = PIPE_PRIM_TRIANGLES;
    uint32_t vb_res = 0u, vb_off, ib_res = 0u, ib_off = 0u;
    uint8_t *vb_dst = NULL, *ib_dst = NULL;
    uint32_t draw_count = indices ? icount : vcount;
    int use_idx = (indices != NULL);

    if (!c || !verts || vcount == 0u || draw_count == 0u) return;

    /* Emit full GL state before uploading vertices (prevents mid-draw flush losing VB offset!) */
    vgl_emit_draw_state(c);

    /* Convert non-Gallium primitives (QUADS, QUAD_STRIP, LINE_LOOP) into indexed triangles/strips!
     * Always populate VB BEFORE calling alloc_ib_space (IB wrap can flush dirty VB slice!). */
    if (gl_mode == GL_QUADS) {
        uint32_t nq = draw_count / 4u, q;
        uint32_t out_n = nq * 6u;
        uint32_t *idst;
        if (nq == 0u) return;
        vb_off = alloc_vb_space(c, vcount * sizeof(vgl_vertex_t), &vb_res, &vb_dst);
        if (vb_off == 0xFFFFFFFFu) return;
        vgl_memcpy(vb_dst, verts, vcount * sizeof(vgl_vertex_t));
        ib_off = alloc_ib_space(c, out_n * 4u, &ib_res, &ib_dst);
        if (ib_off == 0xFFFFFFFFu) return;
        idst = (uint32_t *)ib_dst;
        for (q = 0u; q < nq; q++) {
            uint32_t i0 = indices ? indices[q*4u+0u] : (q*4u+0u);
            uint32_t i1 = indices ? indices[q*4u+1u] : (q*4u+1u);
            uint32_t i2 = indices ? indices[q*4u+2u] : (q*4u+2u);
            uint32_t i3 = indices ? indices[q*4u+3u] : (q*4u+3u);
            /* Both tris end on i3 -> spec-exact OpenGL flat-shade provoking vertex! */
            *idst++ = i0; *idst++ = i1; *idst++ = i3;
            *idst++ = i1; *idst++ = i2; *idst++ = i3;
        }
        pipe_prim = PIPE_PRIM_TRIANGLES;
        use_idx = 1;
        draw_count = out_n;
    } else if (gl_mode == GL_QUAD_STRIP) {
        uint32_t nq = (draw_count >= 4u) ? ((draw_count - 2u) / 2u) : 0u, q;
        uint32_t out_n = nq * 6u;
        uint32_t *idst;
        if (nq == 0u) return;
        vb_off = alloc_vb_space(c, vcount * sizeof(vgl_vertex_t), &vb_res, &vb_dst);
        if (vb_off == 0xFFFFFFFFu) return;
        vgl_memcpy(vb_dst, verts, vcount * sizeof(vgl_vertex_t));
        ib_off = alloc_ib_space(c, out_n * 4u, &ib_res, &ib_dst);
        if (ib_off == 0xFFFFFFFFu) return;
        idst = (uint32_t *)ib_dst;
        for (q = 0u; q < nq; q++) {
            uint32_t i0 = indices ? indices[q*2u+0u] : (q*2u+0u);
            uint32_t i1 = indices ? indices[q*2u+1u] : (q*2u+1u);
            uint32_t i2 = indices ? indices[q*2u+2u] : (q*2u+2u);
            uint32_t i3 = indices ? indices[q*2u+3u] : (q*2u+3u);
            *idst++ = i0; *idst++ = i1; *idst++ = i3;
            *idst++ = i0; *idst++ = i3; *idst++ = i2;
        }
        pipe_prim = PIPE_PRIM_TRIANGLES;
        use_idx = 1;
        draw_count = out_n;
    } else if (gl_mode == GL_LINE_LOOP) {
        uint32_t out_n = draw_count + 1u, k;
        uint32_t *idst;
        if (draw_count < 2u) return;
        vb_off = alloc_vb_space(c, vcount * sizeof(vgl_vertex_t), &vb_res, &vb_dst);
        if (vb_off == 0xFFFFFFFFu) return;
        vgl_memcpy(vb_dst, verts, vcount * sizeof(vgl_vertex_t));
        ib_off = alloc_ib_space(c, out_n * 4u, &ib_res, &ib_dst);
        if (ib_off == 0xFFFFFFFFu) return;
        idst = (uint32_t *)ib_dst;
        for (k = 0u; k < draw_count; k++) *idst++ = indices ? indices[k] : k;
        *idst++ = indices ? indices[0] : 0u;
        pipe_prim = PIPE_PRIM_LINE_STRIP;
        use_idx = 1;
        draw_count = out_n;
    } else {
        switch (gl_mode) {
            case GL_POINTS:         pipe_prim = PIPE_PRIM_POINTS; break;
            case GL_LINES:          pipe_prim = PIPE_PRIM_LINES; break;
            case GL_LINE_STRIP:     pipe_prim = PIPE_PRIM_LINE_STRIP; break;
            case GL_TRIANGLES:      pipe_prim = PIPE_PRIM_TRIANGLES; break;
            case GL_TRIANGLE_STRIP: pipe_prim = PIPE_PRIM_TRIANGLE_STRIP; break;
            case GL_TRIANGLE_FAN:
            case GL_POLYGON:        pipe_prim = PIPE_PRIM_TRIANGLE_FAN; break;
            default: return;
        }
        vb_off = alloc_vb_space(c, vcount * sizeof(vgl_vertex_t), &vb_res, &vb_dst);
        if (vb_off == 0xFFFFFFFFu) return;
        vgl_memcpy(vb_dst, verts, vcount * sizeof(vgl_vertex_t));
        if (use_idx) {
            ib_off = alloc_ib_space(c, icount * 4u, &ib_res, &ib_dst);
            if (ib_off == 0xFFFFFFFFu) return;
            vgl_memcpy(ib_dst, indices, icount * 4u);
        }
    }

    /* Bind VB (+ IB if indexed) and emit DRAW_VBO */
    cb_ensure(c, 22u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_VERTEX_BUFFERS, 0u, 3u));
    cb_push(c, sizeof(vgl_vertex_t));
    cb_push(c, vb_off);
    cb_push(c, vb_res);

    if (use_idx) {
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_INDEX_BUFFER, 0u, 3u));
        cb_push(c, ib_res);
        cb_push(c, 4u); /* 32-bit uint indices */
        cb_push(c, ib_off);
    }

    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u));
    cb_push(c, 0u);          /* start */
    cb_push(c, draw_count);  /* count */
    cb_push(c, pipe_prim);   /* mode */
    cb_push(c, use_idx ? 1u : 0u); /* indexed */
    cb_push(c, 1u);          /* instance_count */
    cb_push(c, 0u);          /* index_bias */
    cb_push(c, 0u);          /* start_instance */
    cb_push(c, 0u);          /* primitive_restart */
    cb_push(c, 0u);          /* restart_index */
    cb_push(c, 0u);          /* min_index */
    cb_push(c, vcount > 0u ? (vcount - 1u) : 0u); /* max_index */
    cb_push(c, 0u);          /* cso */
}

/* =========================================================================
 * Texture Resources, Uploads, CopyTexSubImage, ReadPixels, DrawPixels
 * ========================================================================= */
static void get_tex_swizzle(GLenum ifmt, uint32_t sw[4]) {
    uint8_t fk = classify_tex_fmt(ifmt);
    if (fk == 1u)      { sw[0]=0; sw[1]=1; sw[2]=2; sw[3]=5; } /* RGB -> (r,g,b,1) */
    else if (fk == 2u) { sw[0]=4; sw[1]=4; sw[2]=4; sw[3]=3; } /* ALPHA -> (0,0,0,a) */
    else if (fk == 3u) { sw[0]=0; sw[1]=0; sw[2]=0; sw[3]=5; } /* LUM -> (l,l,l,1) */
    else if (fk == 4u) { sw[0]=0; sw[1]=0; sw[2]=0; sw[3]=3; } /* LUM_A -> (l,l,l,a) */
    else if (fk == 5u) { sw[0]=0; sw[1]=0; sw[2]=0; sw[3]=0; } /* INTENSITY -> (i,i,i,i) */
    else               { sw[0]=0; sw[1]=1; sw[2]=2; sw[3]=3; } /* RGBA */
}

void vgl_hw_destroy_tex(vgl_ctx_t *c, vgl_tex_obj_t *t) {
    uint32_t f, l;
    if (!t) return;
    if (t->res_id && c) {
        vgl_invalidate_sviews_for_res(c, t->res_id);
        vxd_defer_destroy(c, t->res_id);
    }
    t->res_id       = 0u;
    t->res_w        = 0u;
    t->res_h        = 0u;
    t->res_target   = 0u;
    t->res_pipe_fmt = 0u;
    t->res_last_lvl = 0u;
    for (f = 0u; f < 6u; f++) {
        for (l = 0u; l < VGL_MAX_MIP_LEVELS; l++) {
            if (t->level_data[f][l]) { vgl_free(t->level_data[f][l]); t->level_data[f][l] = NULL; }
            t->level_w[f][l] = 0u; t->level_h[f][l] = 0u; t->level_bytes[f][l] = 0u;
        }
    }
}

static uint32_t calc_mip_count(uint32_t w, uint32_t h) {
    uint32_t m = (w > h) ? w : h, lvls = 1u;
    while (m > 1u && lvls < VGL_MAX_MIP_LEVELS) { m >>= 1; lvls++; }
    return lvls;
}

static void vgl_upload_box_to_res(vgl_ctx_t *c, uint32_t res_id, uint32_t pipe_fmt,
                                  uint32_t face, uint32_t level, uint32_t x, uint32_t y,
                                  uint32_t w, uint32_t h, const uint8_t *data, uint32_t data_bytes,
                                  int is_compressed) {
    viogpu_res_info_t stg;
    viogpu_xfer_3d_t xfer;
    DWORD br = 0;
    uint32_t stride;

    if (!res_id || !data || data_bytes == 0u) return;

    /* For small updates (<= 32 KB), use VIRGL_CCMD_RESOURCE_INLINE_WRITE (0 extra IOCTLs!) */
    if (!is_compressed && data_bytes <= 32768u && (data_bytes & 3u) == 0u) {
        uint32_t dw = data_bytes >> 2;
        uint32_t i;
        const uint32_t *src32 = (const uint32_t *)data;
        cb_ensure(c, 12u + dw);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + dw));
        cb_push(c, res_id);
        cb_push(c, level);
        cb_push(c, 0u); /* usage */
        cb_push(c, w * 4u); /* stride */
        cb_push(c, 0u); /* layer_stride */
        cb_push(c, x); cb_push(c, y); cb_push(c, face);
        cb_push(c, w); cb_push(c, h); cb_push(c, 1u);
        for (i = 0u; i < dw; i++) cb_push(c, src32[i]);
        return;
    }

    /* Larger or compressed upload: staging buffer + COPY_TRANSFER3D (SYNCHRONIZED reads guest backing directly) */
    if (!vxd_create_res(c, PIPE_BUFFER, PIPE_FORMAT_R8_UNORM, VIRGL_BIND_CUSTOM,
                        data_bytes, 1u, 1u, 0u, data_bytes, &stg)) {
        return;
    }
    if (stg.backing_linear) vgl_memcpy((void *)(uintptr_t)stg.backing_linear, data, data_bytes);
    (void)xfer; (void)br;

    if (is_compressed) {
        uint32_t bw = (w + 3u) >> 2;
        uint32_t bsz = (pipe_fmt == PIPE_FORMAT_DXT1_RGB || pipe_fmt == PIPE_FORMAT_DXT1_RGBA) ? 8u : 16u;
        stride = bw * bsz;
    } else {
        stride = w * 4u;
    }

    cb_ensure(c, 15u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_COPY_TRANSFER3D, 0u, 14u));
    cb_push(c, res_id);
    cb_push(c, level);
    cb_push(c, 0u);     /* usage */
    cb_push(c, stride);
    cb_push(c, 0u);     /* layer_stride */
    cb_push(c, x); cb_push(c, y); cb_push(c, face);
    cb_push(c, w); cb_push(c, h); cb_push(c, 1u);
    cb_push(c, stg.res_id);
    cb_push(c, 0u);     /* src_res_offset */
    cb_push(c, VIRGL_COPY_TRANSFER3D_FLAGS_SYNCHRONIZED);

    vxd_defer_destroy(c, stg.res_id);
}

void vgl_hw_upload_tex_level(vgl_ctx_t *c, vgl_tex_obj_t *t, uint32_t face, uint32_t level,
                             uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                             const uint8_t *data, uint32_t data_bytes, int is_sub) {
    uint32_t target = (t->target_kind == 3u) ? PIPE_TEXTURE_CUBE :
                      (t->target_kind == 1u) ? PIPE_TEXTURE_1D : PIPE_TEXTURE_2D;
    uint32_t array_sz = (t->target_kind == 3u) ? 6u : 1u;
    int need_recreate = 0;

    if (!c || !t || face >= array_sz || level >= VGL_MAX_MIP_LEVELS) return;

    if (!is_sub && level == 0u) {
        if (!t->res_id || t->res_w != w || t->res_h != h ||
            t->res_target != target || t->res_pipe_fmt != t->pipe_fmt) {
            need_recreate = 1;
        }
    } else if (!t->res_id && t->width > 0u && t->height > 0u) {
        need_recreate = 1;
    }

    if (need_recreate) {
        viogpu_res_info_t ri;
        uint32_t bw = (level == 0u && !is_sub) ? w : t->width;
        uint32_t bh = (level == 0u && !is_sub) ? h : t->height;
        uint32_t last_lvl = calc_mip_count(bw, bh) - 1u;
        uint32_t bind = VGL_BIND_SAMPLER_VIEW;
        if (t->pipe_fmt == PIPE_FORMAT_S8_UINT_Z24_UNORM) bind |= VGL_BIND_DEPTH_STENCIL;
        else if (!t->compressed)                         bind |= VGL_BIND_RENDER_TARGET;

        if (t->res_id) {
            vgl_invalidate_sviews_for_res(c, t->res_id);
            vxd_defer_destroy(c, t->res_id);
            t->res_id = 0u;
        }

        if (!vxd_create_res(c, target, t->pipe_fmt, bind, bw, bh, array_sz, last_lvl, 0u, &ri)) {
            return;
        }
        t->res_id           = ri.res_id;
        t->width            = bw;
        t->height           = bh;
        t->res_w            = bw;
        t->res_h            = bh;
        t->res_target       = target;
        t->res_pipe_fmt     = t->pipe_fmt;
        t->res_last_lvl     = last_lvl;
        t->max_level_loaded = 0u;
    }

    if (!t->res_id) return;
    if (level > t->res_last_lvl) return;
    if (level > t->max_level_loaded) t->max_level_loaded = level;

    if (data && data_bytes > 0u) {
        vgl_upload_box_to_res(c, t->res_id, t->pipe_fmt, face, level, x, y, w, h, data, data_bytes, t->compressed);

        /* Auto-generate mipmaps if GL_GENERATE_MIPMAP is enabled and level 0 received real data */
        if (!t->compressed && t->pipe_fmt != PIPE_FORMAT_S8_UINT_Z24_UNORM &&
            t->gen_mipmap && level == 0u && (t->res_w > 1u || t->res_h > 1u)) {
            uint32_t mw = t->res_w, mh = t->res_h, lv = 0u;
            uint32_t max_lv = t->res_last_lvl;
            while (lv < max_lv) {
                uint32_t nw = (mw > 1u) ? (mw >> 1) : 1u;
                uint32_t nh = (mh > 1u) ? (mh >> 1) : 1u;
                cb_ensure(c, 22u);
                cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BLIT, 0u, 21u));
                cb_push(c, PIPE_MASK_RGBA | (PIPE_TEX_FILTER_LINEAR << 8));
                cb_push(c, 0u); cb_push(c, 0u); /* scissor */
                cb_push(c, t->res_id); cb_push(c, lv + 1u); cb_push(c, t->pipe_fmt);
                cb_push(c, 0u); cb_push(c, 0u); cb_push(c, face);
                cb_push(c, nw); cb_push(c, nh); cb_push(c, 1u);
                cb_push(c, t->res_id); cb_push(c, lv); cb_push(c, t->pipe_fmt);
                cb_push(c, 0u); cb_push(c, 0u); cb_push(c, face);
                cb_push(c, mw); cb_push(c, mh); cb_push(c, 1u);
                mw = nw; mh = nh; lv++;
            }
            t->max_level_loaded = max_lv;
        }
    }
}

void vgl_hw_gen_mipmaps(vgl_ctx_t *c, vgl_tex_obj_t *t) {
    uint32_t faces, face, max_lv;
    if (!c || !t || !t->res_id || t->compressed ||
        t->pipe_fmt == PIPE_FORMAT_S8_UINT_Z24_UNORM ||
        (t->res_w <= 1u && t->res_h <= 1u)) return;
    faces = (t->res_target == PIPE_TEXTURE_CUBE) ? 6u : 1u;
    max_lv = t->res_last_lvl;
    for (face = 0u; face < faces; face++) {
        uint32_t mw = t->res_w, mh = t->res_h, lv = 0u;
        while (lv < max_lv) {
            uint32_t nw = (mw > 1u) ? (mw >> 1) : 1u;
            uint32_t nh = (mh > 1u) ? (mh >> 1) : 1u;
            cb_ensure(c, 22u);
            cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BLIT, 0u, 21u));
            cb_push(c, PIPE_MASK_RGBA | (PIPE_TEX_FILTER_LINEAR << 8));
            cb_push(c, 0u); cb_push(c, 0u);
            cb_push(c, t->res_id); cb_push(c, lv + 1u); cb_push(c, t->pipe_fmt);
            cb_push(c, 0u); cb_push(c, 0u); cb_push(c, face);
            cb_push(c, nw); cb_push(c, nh); cb_push(c, 1u);
            cb_push(c, t->res_id); cb_push(c, lv); cb_push(c, t->pipe_fmt);
            cb_push(c, 0u); cb_push(c, 0u); cb_push(c, face);
            cb_push(c, mw); cb_push(c, mh); cb_push(c, 1u);
            mw = nw; mh = nh; lv++;
        }
    }
    t->max_level_loaded = max_lv;
}

void vgl_hw_copy_tex_sub_image(vgl_ctx_t *c, vgl_tex_obj_t *t, uint32_t face, uint32_t level,
                               int dx, int dy, int sx, int sy, int w, int h) {
    uint32_t fb_w = 1u, fb_h = 1u, src_res = c->rt_res_id, src_lvl = 0u, src_layer = 0u;
    int is_fbo = 0;
    int32_t src_y0, src_y1;
    if (!c || !t || !t->res_id || w <= 0 || h <= 0 || level > t->res_last_lvl) return;

    vgl_hw_ensure_rt(c);
    vgl_hw_get_fb_dims(c, &fb_w, &fb_h, &is_fbo);
    if (is_fbo && c->fbos) {
        uint32_t i;
        for (i = 0u; i < VGL_MAX_FBOS; i++) {
            if (c->fbos[i].used && c->fbos[i].name == c->bound_fbo) {
                vgl_hw_fbo_update(c, &c->fbos[i]);
                src_res   = c->fbos[i].col_surf_res;
                src_lvl   = c->fbos[i].col_surf_lvl;
                src_layer = c->fbos[i].col_surf_layer;
                break;
            }
        }
    }
    if (!src_res) return;

    /* Default RT is top-down while GL textures have row 0 = bottom -> Y-flip via GPU BLIT! */
    if (!is_fbo) {
        src_y0 = (int32_t)fb_h - sy;
        src_y1 = (int32_t)fb_h - (sy + h);
    } else {
        src_y0 = sy;
        src_y1 = sy + h;
    }
    cb_ensure(c, 22u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BLIT, 0u, 21u));
    cb_push(c, PIPE_MASK_RGBA | (PIPE_TEX_FILTER_NEAREST << 8));
    cb_push(c, 0u); cb_push(c, 0u);
    cb_push(c, t->res_id); cb_push(c, level); cb_push(c, t->pipe_fmt);
    cb_push(c, (uint32_t)dx); cb_push(c, (uint32_t)dy); cb_push(c, face);
    cb_push(c, (uint32_t)w);  cb_push(c, (uint32_t)h);  cb_push(c, 1u);
    cb_push(c, src_res); cb_push(c, src_lvl); cb_push(c, is_fbo ? PIPE_FORMAT_R8G8B8A8_UNORM : PIPE_FORMAT_B8G8R8A8_UNORM);
    cb_push(c, (uint32_t)sx); cb_push(c, (uint32_t)src_y0); cb_push(c, src_layer);
    cb_push(c, (uint32_t)w);  cb_push(c, (uint32_t)(src_y1 - src_y0)); cb_push(c, 1u);

    if (level > t->max_level_loaded) t->max_level_loaded = level;
    if (t->gen_mipmap && level == 0u) vgl_hw_gen_mipmaps(c, t);
}

void vgl_hw_read_pixels(vgl_ctx_t *c, int x, int y, int w, int h, GLenum fmt, GLenum type, void *dst) {
    uint32_t fb_w = 1u, fb_h = 1u, src_res = c->rt_res_id;
    int is_fbo = 0, row, col;
    int is_ds = (fmt == GL_DEPTH_COMPONENT || fmt == GL_STENCIL_INDEX);
    uint8_t *src_base = c->rt_backing;
    int is_bgra = 1;
    viogpu_xfer_3d_t xfer;
    DWORD br = 0;
    uint32_t dst_bpp, row_stride;

    if (!c || !dst || w <= 0 || h <= 0) return;
    vgl_hw_ensure_rt(c);
    vgl_hw_flush(c, 1);
    vgl_hw_get_fb_dims(c, &fb_w, &fb_h, &is_fbo);

    if (is_ds || is_fbo) {
        uint32_t copy_src = 0u, copy_lvl = 0u, copy_layer = 0u;
        uint32_t need_fmt  = is_ds ? PIPE_FORMAT_S8_UINT_Z24_UNORM : PIPE_FORMAT_R8G8B8A8_UNORM;
        uint32_t need_bind = is_ds ? VGL_BIND_DEPTH_STENCIL : VGL_BIND_RENDER_TARGET;
        if (is_fbo) {
            uint32_t i;
            for (i = 0u; i < VGL_MAX_FBOS; i++) {
                if (c->fbos[i].used && c->fbos[i].name == c->bound_fbo) {
                    vgl_hw_fbo_update(c, &c->fbos[i]);
                    if (is_ds) {
                        copy_src   = c->fbos[i].ds_surf_res;
                        copy_lvl   = c->fbos[i].ds_surf_lvl;
                        copy_layer = c->fbos[i].ds_surf_layer;
                    } else {
                        copy_src   = c->fbos[i].col_surf_res;
                        copy_lvl   = c->fbos[i].col_surf_lvl;
                        copy_layer = c->fbos[i].col_surf_layer;
                    }
                    break;
                }
            }
        } else {
            copy_src = c->ds_res_id;
        }
        if (!copy_src) return;

        if (!c->scratch_res_id || c->scratch_w != fb_w || c->scratch_h != fb_h || c->scratch_fmt != need_fmt) {
            viogpu_res_info_t ri;
            if (c->scratch_res_id) { vxd_destroy_res_now(c, c->scratch_res_id); c->scratch_res_id = 0u; c->scratch_backing = NULL; }
            if (!vxd_create_res(c, PIPE_TEXTURE_2D, need_fmt, need_bind,
                                fb_w, fb_h, 1u, 0u, fb_w * fb_h * 4u, &ri)) return;
            c->scratch_res_id  = ri.res_id;
            c->scratch_backing = (uint8_t *)(uintptr_t)ri.backing_linear;
            c->scratch_w = fb_w; c->scratch_h = fb_h; c->scratch_fmt = need_fmt;
        }
        cb_ensure(c, 15u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_COPY_REGION, 0u, 13u));
        cb_push(c, c->scratch_res_id); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, copy_src); cb_push(c, copy_lvl); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, copy_layer);
        cb_push(c, fb_w); cb_push(c, fb_h); cb_push(c, 1u);
        vgl_hw_flush(c, 1);
        src_res = c->scratch_res_id;
        src_base = c->scratch_backing;
        is_bgra = 0;
    }

    if (!src_res || !src_base) return;
    vgl_memset(&xfer, 0, sizeof(xfer));
    xfer.ctx_id = c->virgl_ctx_id;
    xfer.res_id = src_res;
    xfer.w = fb_w; xfer.h = fb_h; xfer.d = 1u;
    xfer.stride = fb_w * 4u;
    DeviceIoControl(c->hDev, IOCTL_VIOGPU_TRANSFER_FROM_3D, &xfer, sizeof(xfer), NULL, 0, &br, NULL);

    /* Pack rows bottom-up per OpenGL spec */
    if (is_ds) {
        dst_bpp = (type == GL_FLOAT || type == GL_UNSIGNED_INT || type == GL_INT) ? 4u :
                  (type == GL_UNSIGNED_SHORT || type == GL_SHORT) ? 2u : 1u;
    } else {
        dst_bpp = (fmt == GL_RGB || fmt == GL_BGR) ? 3u :
                  (fmt == GL_ALPHA || fmt == GL_RED || fmt == GL_LUMINANCE) ? 1u : 4u;
        if (type == GL_FLOAT) dst_bpp *= 4u;
    }
    {
        uint32_t align = (c->cst.pack.alignment > 0) ? (uint32_t)c->cst.pack.alignment : 4u;
        uint32_t rpix  = (c->cst.pack.row_length > 0) ? (uint32_t)c->cst.pack.row_length : (uint32_t)w;
        row_stride = (rpix * dst_bpp + align - 1u) & ~(align - 1u);
    }

    for (row = 0; row < h; row++) {
        int gl_y = y + row;
        int fb_y = is_fbo ? gl_y : ((int)fb_h - 1 - gl_y);
        uint8_t *drow = (uint8_t *)dst + (uint32_t)(row + c->cst.pack.skip_rows) * row_stride +
                        (uint32_t)c->cst.pack.skip_pixels * dst_bpp;
        if (fb_y < 0 || fb_y >= (int)fb_h) continue;
        for (col = 0; col < w; col++) {
            int fb_x = x + col;
            if (is_ds) {
                uint32_t w32 = 0u;
                uint8_t *dp = drow + (uint32_t)col * dst_bpp;
                if (fb_x >= 0 && fb_x < (int)fb_w) {
                    w32 = *(const uint32_t *)(src_base + ((uint32_t)fb_y * fb_w + (uint32_t)fb_x) * 4u);
                }
                if (fmt == GL_DEPTH_COMPONENT) {
                    /* VIRGL_FORMAT_S8_UINT_Z24_UNORM -> GL_UNSIGNED_INT_24_8: bits[31:8]=Z24, bits[7:0]=S8 */
                    uint32_t z24 = (w32 >> 8) & 0x00FFFFFFu;
                    if (type == GL_FLOAT)               *(float *)dp    = (float)z24 / 16777215.0f;
                    else if (type == GL_UNSIGNED_INT)   *(uint32_t *)dp = (z24 << 8) | (z24 >> 16);
                    else if (type == GL_UNSIGNED_SHORT) *(uint16_t *)dp = (uint16_t)(z24 >> 8);
                    else                                *dp             = (uint8_t)(z24 >> 16);
                } else {
                    uint8_t sv = (uint8_t)(w32 & 0xFFu);
                    if (type == GL_FLOAT)                                   *(float *)dp    = (float)sv;
                    else if (type == GL_UNSIGNED_INT || type == GL_INT)     *(uint32_t *)dp = sv;
                    else if (type == GL_UNSIGNED_SHORT || type == GL_SHORT) *(uint16_t *)dp = sv;
                    else                                                    *dp             = sv;
                }
            } else {
                uint8_t r = 0, g = 0, b = 0, a = 255;
                if (fb_x >= 0 && fb_x < (int)fb_w) {
                    const uint8_t *sp = src_base + ((uint32_t)fb_y * fb_w + (uint32_t)fb_x) * 4u;
                    if (is_bgra) { b = sp[0]; g = sp[1]; r = sp[2]; a = sp[3]; }
                    else         { r = sp[0]; g = sp[1]; b = sp[2]; a = sp[3]; }
                }
                if (type == GL_FLOAT) {
                    float *fp = (float *)(drow + (uint32_t)col * dst_bpp);
                    if (fmt == GL_RGBA)      { fp[0]=r/255.f; fp[1]=g/255.f; fp[2]=b/255.f; fp[3]=a/255.f; }
                    else if (fmt == GL_BGRA) { fp[0]=b/255.f; fp[1]=g/255.f; fp[2]=r/255.f; fp[3]=a/255.f; }
                    else if (fmt == GL_RGB)  { fp[0]=r/255.f; fp[1]=g/255.f; fp[2]=b/255.f; }
                    else if (fmt == GL_BGR)  { fp[0]=b/255.f; fp[1]=g/255.f; fp[2]=r/255.f; }
                    else if (fmt == GL_ALPHA){ fp[0]=a/255.f; }
                    else                     { fp[0]=r/255.f; }
                } else {
                    uint8_t *dp = drow + (uint32_t)col * dst_bpp;
                    if (fmt == GL_RGBA)      { dp[0]=r; dp[1]=g; dp[2]=b; dp[3]=a; }
                    else if (fmt == GL_BGRA) { dp[0]=b; dp[1]=g; dp[2]=r; dp[3]=a; }
                    else if (fmt == GL_RGB)  { dp[0]=r; dp[1]=g; dp[2]=b; }
                    else if (fmt == GL_BGR)  { dp[0]=b; dp[1]=g; dp[2]=r; }
                    else if (fmt == GL_ALPHA){ dp[0]=a; }
                    else                     { dp[0]=r; }
                }
            }
        }
    }
}

void vgl_hw_draw_bitmap(vgl_ctx_t *c, int w, int h, float xorig, float yorig, const uint8_t *rgba) {
    const vgl_state_t *s;
    viogpu_res_info_t ri;
    uint32_t fb_w = 1u, fb_h = 1u;
    int is_fbo = 0;
    uint32_t tmp_sv, bh, ds0, ds1, ds2, dh, rh, vb_res = 0u, vb_off, u;
    uint8_t *vb_dst = NULL;
    vgl_vertex_t qv[4];
    float bx0, by0, nx0, nx1, ny0, ny1, nz, sy;

    if (!c || !rgba || w <= 0 || h <= 0 || c->hDev == INVALID_HANDLE_VALUE) return;
    s = &c->st;
    vgl_hw_ensure_rt(c);
    vgl_emit_fb(c, &fb_w, &fb_h, &is_fbo);
    vgl_emit_vp_and_scissor(c, fb_w, fb_h, is_fbo);

    if (!vxd_create_res(c, PIPE_TEXTURE_2D, PIPE_FORMAT_R8G8B8A8_UNORM, VGL_BIND_SAMPLER_VIEW,
                        (uint32_t)w, (uint32_t)h, 1u, 0u, 0u, &ri)) {
        return;
    }
    vgl_upload_box_to_res(c, ri.res_id, PIPE_FORMAT_R8G8B8A8_UNORM, 0u, 0u, 0u, 0u,
                          (uint32_t)w, (uint32_t)h, rgba, (uint32_t)w * (uint32_t)h * 4u, 0);

    tmp_sv = ++c->next_obj_h;
    cb_create_sview(c, tmp_sv, ri.res_id, PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_TEXTURE_2D,
                    0u, 0u, 0u, 0u, 1u, 2u, 3u);

    vgl_ensure_helper_shaders(c);

    bh  = vgl_get_blend(c);
    ds0 = VGL_DSA_S0(s->depth_test ? 1u : 0u, s->depth_mask ? 1u : 0u,
                     gl_to_pipe_func(s->depth_func), 1u, PIPE_FUNC_GREATER);
    ds1 = vgl_pack_stencil_word(s, 0);
    ds2 = vgl_pack_stencil_word(s, 1);
    dh  = vgl_get_dsa_ex(c, ds0, ds1, ds2, vgl_f2u(0.5f));
    rh  = vgl_get_rs_ex(c, VIRGL_RS_S0_DEPTH_CLIP | (1u << 14), 0u,
                        vgl_f2u(1.0f), vgl_f2u(1.0f), 0u, 0u, 0u);

    sy = is_fbo ? ((float)fb_h * 0.5f) : (-(float)fb_h * 0.5f);
    cb_ensure(c, 40u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_VIEWPORT_STATE, 0u, 7u));
    cb_push(c, 0u);
    cb_push(c, vgl_f2u((float)fb_w * 0.5f));
    cb_push(c, vgl_f2u(sy));
    cb_push(c, vgl_f2u(0.5f));
    cb_push(c, vgl_f2u((float)fb_w * 0.5f));
    cb_push(c, vgl_f2u((float)fb_h * 0.5f));
    cb_push(c, vgl_f2u(0.5f));
    c->dirty_vp = 1u;

    if (c->cur_blend_h != bh) { cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_BLEND, 1u)); cb_push(c, bh); c->cur_blend_h = bh; }
    if (c->cur_dsa_h   != dh) { cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_DSA, 1u));   cb_push(c, dh); c->cur_dsa_h   = dh; }
    if (c->cur_rs_h    != rh) { cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_RASTERIZER, 1u)); cb_push(c, rh); c->cur_rs_h = rh; }
    if (c->cur_ve_h != c->ve_h) { cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u)); cb_push(c, c->ve_h); c->cur_ve_h = c->ve_h; }
    if (c->dirty_stencil_ref) {
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_STENCIL_REF, 0u, 1u));
        cb_push(c, ((uint32_t)s->stencil_ref[0] & 0xFFu) | (((uint32_t)s->stencil_ref[1] & 0xFFu) << 8));
        c->dirty_stencil_ref = 0u;
    }
    if (c->cur_vs_h != c->clear_vs_h) {
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u));
        cb_push(c, c->clear_vs_h); cb_push(c, PIPE_SHADER_VERTEX);
        c->cur_vs_h = c->clear_vs_h;
    }
    if (c->cur_fs_h != c->bmp_fs_h) {
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u));
        cb_push(c, c->bmp_fs_h); cb_push(c, PIPE_SHADER_FRAGMENT);
        c->cur_fs_h = c->bmp_fs_h;
    }
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 3u));
    cb_push(c, PIPE_SHADER_FRAGMENT); cb_push(c, 0u); cb_push(c, tmp_sv);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BIND_SAMPLER_STATES, 0u, 3u));
    cb_push(c, PIPE_SHADER_FRAGMENT); cb_push(c, 0u); cb_push(c, c->dummy_samp_h);
    c->cur_samp_h[0] = c->dummy_samp_h;
    for (u = 1u; u < VGL_MAX_TEX_UNITS; u++) { c->cur_sview_h[u] = 0u; c->cur_samp_h[u] = 0u; }

    bx0 = s->rpos[0] - xorig;
    by0 = s->rpos[1] - yorig;
    nx0 = (bx0 / (float)fb_w) * 2.0f - 1.0f;
    nx1 = ((bx0 + (float)w) / (float)fb_w) * 2.0f - 1.0f;
    ny0 = (by0 / (float)fb_h) * 2.0f - 1.0f;
    ny1 = ((by0 + (float)h) / (float)fb_h) * 2.0f - 1.0f;
    nz  = 2.0f * vgl_clampf(s->rpos[2], 0.0f, 1.0f) - 1.0f;

    vgl_memset(qv, 0, sizeof(qv));
    qv[0].pos[0] = nx0; qv[0].pos[1] = ny0; qv[0].pos[2] = nz; qv[0].pos[3] = 1.0f; qv[0].tc[0][0] = 0.0f; qv[0].tc[0][1] = 0.0f; qv[0].tc[0][3] = 1.0f;
    qv[1].pos[0] = nx1; qv[1].pos[1] = ny0; qv[1].pos[2] = nz; qv[1].pos[3] = 1.0f; qv[1].tc[0][0] = 1.0f; qv[1].tc[0][1] = 0.0f; qv[1].tc[0][3] = 1.0f;
    qv[2].pos[0] = nx1; qv[2].pos[1] = ny1; qv[2].pos[2] = nz; qv[2].pos[3] = 1.0f; qv[2].tc[0][0] = 1.0f; qv[2].tc[0][1] = 1.0f; qv[2].tc[0][3] = 1.0f;
    qv[3].pos[0] = nx0; qv[3].pos[1] = ny1; qv[3].pos[2] = nz; qv[3].pos[3] = 1.0f; qv[3].tc[0][0] = 0.0f; qv[3].tc[0][1] = 1.0f; qv[3].tc[0][3] = 1.0f;

    vb_off = alloc_vb_space(c, sizeof(qv), &vb_res, &vb_dst);
    if (vb_off != 0xFFFFFFFFu) {
        vgl_memcpy(vb_dst, qv, sizeof(qv));
        cb_ensure(c, 24u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_VERTEX_BUFFERS, 0u, 3u));
        cb_push(c, sizeof(vgl_vertex_t)); cb_push(c, vb_off); cb_push(c, vb_res);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u));
        cb_push(c, 0u); cb_push(c, 4u); cb_push(c, PIPE_PRIM_TRIANGLE_FAN); cb_push(c, 0u);
        cb_push(c, 1u); cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 3u); cb_push(c, 0u);
    }

    /* Unbind tmp_sv before destroying it */
    cb_ensure(c, 6u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 3u));
    cb_push(c, PIPE_SHADER_FRAGMENT); cb_push(c, 0u); cb_push(c, c->dummy_tex_sview);
    c->cur_sview_h[0] = c->dummy_tex_sview;
    cb_destroy_obj(c, VIRGL_OBJECT_SAMPLER_VIEW, tmp_sv);
    vxd_defer_destroy(c, ri.res_id);
}

void vgl_hw_draw_pixels(vgl_ctx_t *c, int w, int h, GLenum fmt, GLenum type, const void *src) {
    /* DrawPixels via fast temporary RGBA texture + GPU BLIT at current raster pos */
    uint8_t *tmp;
    viogpu_res_info_t ri;
    uint32_t fb_w = 1u, fb_h = 1u, dst_res = c->rt_res_id;
    int is_fbo = 0, row, col;
    uint32_t sbpp = (fmt == GL_RGB || fmt == GL_BGR) ? 3u : (fmt == GL_ALPHA || fmt == GL_LUMINANCE) ? 1u : 4u;
    uint32_t align, rpix, sstride;

    if (!c || !src || w <= 0 || h <= 0 || !c->st.rpos_valid) return;
    if (fmt == GL_DEPTH_COMPONENT || fmt == GL_STENCIL_INDEX) return;
    vgl_hw_ensure_rt(c);
    vgl_hw_get_fb_dims(c, &fb_w, &fb_h, &is_fbo);
    if (is_fbo) {
        uint32_t i;
        for (i = 0u; i < VGL_MAX_FBOS; i++) if (c->fbos[i].used && c->fbos[i].name == c->bound_fbo) dst_res = c->fbos[i].col_surf_res;
    }
    if (!dst_res) return;

    tmp = (uint8_t *)vgl_alloc((uint32_t)w * (uint32_t)h * 4u);
    if (!tmp) return;
    align = (c->cst.unpack.alignment > 0) ? (uint32_t)c->cst.unpack.alignment : 4u;
    rpix  = (c->cst.unpack.row_length > 0) ? (uint32_t)c->cst.unpack.row_length : (uint32_t)w;
    sstride = (rpix * sbpp * (type == GL_FLOAT ? 4u : 1u) + align - 1u) & ~(align - 1u);

    for (row = 0; row < h; row++) {
        const uint8_t *srow = (const uint8_t *)src + (uint32_t)(row + c->cst.unpack.skip_rows) * sstride +
                              (uint32_t)c->cst.unpack.skip_pixels * sbpp * (type == GL_FLOAT ? 4u : 1u);
        uint8_t *drow = tmp + (uint32_t)row * (uint32_t)w * 4u;
        for (col = 0; col < w; col++) {
            uint8_t r=255, g=255, b=255, a=255;
            if (type == GL_FLOAT) {
                const float *fp = (const float *)(srow + (uint32_t)col * sbpp * 4u);
                if (fmt == GL_RGBA)      { r=(uint8_t)(vgl_clampf(fp[0],0,1)*255.f); g=(uint8_t)(vgl_clampf(fp[1],0,1)*255.f); b=(uint8_t)(vgl_clampf(fp[2],0,1)*255.f); a=(uint8_t)(vgl_clampf(fp[3],0,1)*255.f); }
                else if (fmt == GL_BGRA) { b=(uint8_t)(vgl_clampf(fp[0],0,1)*255.f); g=(uint8_t)(vgl_clampf(fp[1],0,1)*255.f); r=(uint8_t)(vgl_clampf(fp[2],0,1)*255.f); a=(uint8_t)(vgl_clampf(fp[3],0,1)*255.f); }
                else if (fmt == GL_RGB)  { r=(uint8_t)(vgl_clampf(fp[0],0,1)*255.f); g=(uint8_t)(vgl_clampf(fp[1],0,1)*255.f); b=(uint8_t)(vgl_clampf(fp[2],0,1)*255.f); }
                else                     { r=g=b=(uint8_t)(vgl_clampf(fp[0],0,1)*255.f); }
            } else {
                const uint8_t *sp = srow + (uint32_t)col * sbpp;
                if (fmt == GL_RGBA)      { r=sp[0]; g=sp[1]; b=sp[2]; a=sp[3]; }
                else if (fmt == GL_BGRA) { b=sp[0]; g=sp[1]; r=sp[2]; a=sp[3]; }
                else if (fmt == GL_RGB)  { r=sp[0]; g=sp[1]; b=sp[2]; }
                else if (fmt == GL_BGR)  { b=sp[0]; g=sp[1]; r=sp[2]; }
                else if (fmt == GL_ALPHA){ r=g=b=0; a=sp[0]; }
                else                     { r=g=b=sp[0]; }
            }
            drow[col*4+0] = r; drow[col*4+1] = g; drow[col*4+2] = b; drow[col*4+3] = a;
        }
    }

    if (vxd_create_res(c, PIPE_TEXTURE_2D, PIPE_FORMAT_R8G8B8A8_UNORM, VGL_BIND_SAMPLER_VIEW,
                       (uint32_t)w, (uint32_t)h, 1u, 0u, 0u, &ri)) {
        int dx0 = (int)c->st.rpos[0];
        int dy0 = (int)c->st.rpos[1];
        int dw  = (int)((float)w * c->st.pixel_zoom_x);
        int dh  = (int)((float)h * c->st.pixel_zoom_y);
        int dst_y0 = is_fbo ? dy0 : ((int)fb_h - dy0);
        int dst_dh = is_fbo ? dh  : -dh;
        vgl_upload_box_to_res(c, ri.res_id, PIPE_FORMAT_R8G8B8A8_UNORM, 0u, 0u, 0u, 0u,
                              (uint32_t)w, (uint32_t)h, tmp, (uint32_t)w * (uint32_t)h * 4u, 0);
        cb_ensure(c, 22u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BLIT, 0u, 21u));
        cb_push(c, PIPE_MASK_RGBA | (PIPE_TEX_FILTER_NEAREST << 8));
        cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, dst_res); cb_push(c, 0u); cb_push(c, is_fbo ? PIPE_FORMAT_R8G8B8A8_UNORM : PIPE_FORMAT_B8G8R8A8_UNORM);
        cb_push(c, (uint32_t)dx0); cb_push(c, (uint32_t)dst_y0); cb_push(c, 0u);
        cb_push(c, (uint32_t)dw);  cb_push(c, (uint32_t)dst_dh); cb_push(c, 1u);
        cb_push(c, ri.res_id); cb_push(c, 0u); cb_push(c, PIPE_FORMAT_R8G8B8A8_UNORM);
        cb_push(c, 0u); cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, (uint32_t)w); cb_push(c, (uint32_t)h); cb_push(c, 1u);
        vxd_defer_destroy(c, ri.res_id);
    }
    vgl_free(tmp);
}

void vgl_hw_copy_pixels(vgl_ctx_t *c, int sx, int sy, int w, int h, GLenum type) {
    uint32_t fb_w = 1u, fb_h = 1u, res = c->rt_res_id;
    int is_fbo = 0;
    if (!c || w <= 0 || h <= 0 || !c->st.rpos_valid || type != GL_COLOR) return;
    vgl_hw_ensure_rt(c);
    vgl_hw_get_fb_dims(c, &fb_w, &fb_h, &is_fbo);
    if (is_fbo) {
        uint32_t i;
        for (i = 0u; i < VGL_MAX_FBOS; i++) if (c->fbos[i].used && c->fbos[i].name == c->bound_fbo) res = c->fbos[i].col_surf_res;
    }
    if (!res) return;
    {
        int dx = (int)c->st.rpos[0], dy = (int)c->st.rpos[1];
        int src_y = is_fbo ? sy : ((int)fb_h - (sy + h));
        int dst_y = is_fbo ? dy : ((int)fb_h - (dy + h));
        uint32_t pfmt = is_fbo ? PIPE_FORMAT_R8G8B8A8_UNORM : PIPE_FORMAT_B8G8R8A8_UNORM;
        cb_ensure(c, 22u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BLIT, 0u, 21u));
        cb_push(c, PIPE_MASK_RGBA | (PIPE_TEX_FILTER_NEAREST << 8));
        cb_push(c, 0u); cb_push(c, 0u);
        cb_push(c, res); cb_push(c, 0u); cb_push(c, pfmt);
        cb_push(c, (uint32_t)dx); cb_push(c, (uint32_t)dst_y); cb_push(c, 0u);
        cb_push(c, (uint32_t)w);  cb_push(c, (uint32_t)h);     cb_push(c, 1u);
        cb_push(c, res); cb_push(c, 0u); cb_push(c, pfmt);
        cb_push(c, (uint32_t)sx); cb_push(c, (uint32_t)src_y); cb_push(c, 0u);
        cb_push(c, (uint32_t)w);  cb_push(c, (uint32_t)h);     cb_push(c, 1u);
    }
}

/* =========================================================================
 * Renderbuffers, Framebuffer Objects & Occlusion Queries
 * ========================================================================= */
void vgl_hw_rbo_free(vgl_ctx_t *c, vgl_rbo_obj_t *rbo) {
    if (!rbo) return;
    if (rbo->res_id && c) vxd_defer_destroy(c, rbo->res_id);
    rbo->res_id = 0u;
}

void vgl_hw_rbo_alloc(vgl_ctx_t *c, vgl_rbo_obj_t *rbo) {
    viogpu_res_info_t ri;
    uint32_t bind;
    vgl_hw_rbo_free(c, rbo);
    if (!c || !rbo || rbo->width == 0u || rbo->height == 0u) return;
    bind = rbo->is_depth ? VGL_BIND_DEPTH_STENCIL : (VGL_BIND_RENDER_TARGET | VGL_BIND_SAMPLER_VIEW);
    if (vxd_create_res(c, PIPE_TEXTURE_2D, rbo->pipe_fmt, bind, rbo->width, rbo->height, 1u, 0u, 0u, &ri)) {
        rbo->res_id = ri.res_id;
    }
}

void vgl_hw_fbo_update(vgl_ctx_t *c, vgl_fbo_obj_t *fbo) {
    uint32_t target_col_res = 0u, target_col_fmt = PIPE_FORMAT_R8G8B8A8_UNORM;
    uint32_t target_col_lvl = 0u, target_col_layer = 0u;
    uint32_t target_ds_res  = 0u, target_ds_fmt  = PIPE_FORMAT_S8_UINT_Z24_UNORM;
    uint32_t target_ds_lvl  = 0u, target_ds_layer = 0u;
    uint32_t w = 0u, h = 0u, i;

    if (!c || !fbo || !c->share) return;

    if (fbo->col_id) {
        if (fbo->col_is_tex) {
            for (i = 0u; i < VGL_MAX_TEXTURES; i++) {
                if (c->share->tex[i].used && c->share->tex[i].name == fbo->col_id) {
                    target_col_res   = c->share->tex[i].res_id;
                    target_col_fmt   = c->share->tex[i].pipe_fmt;
                    target_col_lvl   = fbo->col_level;
                    target_col_layer = fbo->col_layer;
                    w = c->share->tex[i].width >> fbo->col_level;
                    h = c->share->tex[i].height >> fbo->col_level;
                    if (!w) w = 1u;
                    if (!h) h = 1u;
                    break;
                }
            }
        } else {
            for (i = 0u; i < VGL_MAX_RBOS; i++) {
                if (c->share->rbo[i].used && c->share->rbo[i].name == fbo->col_id) {
                    target_col_res = c->share->rbo[i].res_id;
                    target_col_fmt = c->share->rbo[i].pipe_fmt;
                    w = c->share->rbo[i].width; h = c->share->rbo[i].height;
                    break;
                }
            }
        }
    }

    if (fbo->ds_id) {
        if (fbo->ds_is_tex) {
            for (i = 0u; i < VGL_MAX_TEXTURES; i++) {
                if (c->share->tex[i].used && c->share->tex[i].name == fbo->ds_id) {
                    target_ds_res   = c->share->tex[i].res_id;
                    target_ds_fmt   = c->share->tex[i].pipe_fmt;
                    target_ds_lvl   = fbo->ds_level;
                    target_ds_layer = fbo->ds_layer;
                    if (!w) {
                        w = c->share->tex[i].width >> fbo->ds_level;
                        h = c->share->tex[i].height >> fbo->ds_level;
                        if (!w) w = 1u;
                        if (!h) h = 1u;
                    }
                    break;
                }
            }
        } else {
            for (i = 0u; i < VGL_MAX_RBOS; i++) {
                if (c->share->rbo[i].used && c->share->rbo[i].name == fbo->ds_id) {
                    target_ds_res = c->share->rbo[i].res_id;
                    target_ds_fmt = c->share->rbo[i].pipe_fmt;
                    if (!w) { w = c->share->rbo[i].width; h = c->share->rbo[i].height; }
                    break;
                }
            }
        }
    }

    if (fbo->col_surf_res != target_col_res || fbo->col_surf_lvl != target_col_lvl || fbo->col_surf_layer != target_col_layer) {
        if (fbo->col_surf_h) {
            if (c->cur_fb_col_h == fbo->col_surf_h) c->cur_fb_col_h = 0u;
            cb_destroy_obj(c, VIRGL_OBJECT_SURFACE, fbo->col_surf_h);
            fbo->col_surf_h = 0u;
        }
        fbo->col_surf_res   = target_col_res;
        fbo->col_surf_lvl   = target_col_lvl;
        fbo->col_surf_layer = target_col_layer;
        if (target_col_res) {
            viogpu_ctx_res_t att;
            DWORD br = 0;
            att.ctx_id = c->virgl_ctx_id; att.res_id = target_col_res;
            DeviceIoControl(c->hDev, IOCTL_VIOGPU_CTX_ATTACH, &att, sizeof(att), NULL, 0, &br, NULL);
            fbo->col_surf_h = ++c->next_obj_h;
            cb_create_surface(c, fbo->col_surf_h, target_col_res, target_col_fmt, target_col_lvl, target_col_layer);
        }
        c->dirty_fb = 1u;
    }
    if (fbo->ds_surf_res != target_ds_res || fbo->ds_surf_lvl != target_ds_lvl || fbo->ds_surf_layer != target_ds_layer) {
        if (fbo->ds_surf_h) {
            if (c->cur_fb_ds_h == fbo->ds_surf_h) c->cur_fb_ds_h = 0u;
            cb_destroy_obj(c, VIRGL_OBJECT_SURFACE, fbo->ds_surf_h);
            fbo->ds_surf_h = 0u;
        }
        fbo->ds_surf_res   = target_ds_res;
        fbo->ds_surf_lvl   = target_ds_lvl;
        fbo->ds_surf_layer = target_ds_layer;
        if (target_ds_res) {
            viogpu_ctx_res_t att;
            DWORD br = 0;
            att.ctx_id = c->virgl_ctx_id; att.res_id = target_ds_res;
            DeviceIoControl(c->hDev, IOCTL_VIOGPU_CTX_ATTACH, &att, sizeof(att), NULL, 0, &br, NULL);
            fbo->ds_surf_h = ++c->next_obj_h;
            cb_create_surface(c, fbo->ds_surf_h, target_ds_res, target_ds_fmt, target_ds_lvl, target_ds_layer);
        }
        c->dirty_fb = 1u;
    }
    fbo->width  = w;
    fbo->height = h;
}

void vgl_hw_query_begin(vgl_ctx_t *c, vgl_query_obj_t *q) {
    if (!c || !q) return;
    if (!q->res_id) {
        viogpu_res_info_t ri, qri;
        if (!vxd_create_res(c, PIPE_BUFFER, PIPE_FORMAT_R8_UNORM, VIRGL_BIND_CUSTOM,
                            64u, 1u, 1u, 0u, 64u, &ri)) return;
        if (!vxd_create_res(c, PIPE_BUFFER, PIPE_FORMAT_R8_UNORM, VIRGL_BIND_QUERY_BUFFER,
                            64u, 1u, 1u, 0u, 64u, &qri)) {
            vxd_destroy_res_now(c, ri.res_id);
            return;
        }
        q->res_id      = ri.res_id;
        q->qbo_res_id  = qri.res_id;
        q->qbo_backing = (uint32_t *)(uintptr_t)qri.backing_linear;
        q->virgl_h     = ++c->next_obj_h;
        cb_ensure(c, 5u);
        cb_push(c, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_QUERY, 4u));
        cb_push(c, q->virgl_h);
        cb_push(c, PIPE_QUERY_OCCLUSION_COUNTER);
        cb_push(c, 0u);
        cb_push(c, q->res_id);
    }
    cb_ensure(c, 2u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_BEGIN_QUERY, 0u, 1u));
    cb_push(c, q->virgl_h);
    q->active = 1u;
    q->submitted = 0u;
}

void vgl_hw_query_end(vgl_ctx_t *c, vgl_query_obj_t *q) {
    if (!c || !q || !q->virgl_h || !q->qbo_res_id) return;
    cb_ensure(c, 9u);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_END_QUERY, 0u, 1u));
    cb_push(c, q->virgl_h);
    cb_push(c, VIRGL_CMD0(VIRGL_CCMD_GET_QUERY_RESULT_QBO, 0u, 6u));
    cb_push(c, q->virgl_h);
    cb_push(c, q->qbo_res_id);
    cb_push(c, 1u); /* wait = 1 */
    cb_push(c, PIPE_QUERY_TYPE_U32);
    cb_push(c, 0u); /* offset */
    cb_push(c, 0u); /* index */
    q->active = 0u;
    q->submitted = 1u;
}

void vgl_hw_query_get(vgl_ctx_t *c, vgl_query_obj_t *q, uint32_t *out_res, int *out_avail, int wait) {
    viogpu_xfer_3d_t xfer;
    DWORD br = 0;
    if (!c || !q || !q->qbo_res_id || !q->qbo_backing) {
        if (out_res) *out_res = 0u;
        if (out_avail) *out_avail = 1;
        return;
    }
    if (wait || q->submitted) vgl_hw_flush(c, 1);
    vgl_memset(&xfer, 0, sizeof(xfer));
    xfer.ctx_id = c->virgl_ctx_id;
    xfer.res_id = q->qbo_res_id;
    xfer.w = 8u; xfer.h = 1u; xfer.d = 1u;
    DeviceIoControl(c->hDev, IOCTL_VIOGPU_TRANSFER_FROM_3D, &xfer, sizeof(xfer), NULL, 0, &br, NULL);
    q->result = q->qbo_backing[0];
    if (out_res) *out_res = q->result;
    if (out_avail) *out_avail = 1;
}

void vgl_hw_query_free(vgl_ctx_t *c, vgl_query_obj_t *q) {
    if (!q) return;
    if (q->virgl_h && c && c->cb) cb_destroy_obj(c, VIRGL_OBJECT_QUERY, q->virgl_h);
    q->virgl_h = 0u;
    if (q->res_id && c)     vxd_defer_destroy(c, q->res_id);
    if (q->qbo_res_id && c) vxd_defer_destroy(c, q->qbo_res_id);
    q->res_id = 0u; q->qbo_res_id = 0u; q->qbo_backing = NULL;
}
