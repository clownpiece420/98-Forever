/*
 * shakedb.c - Win98SE Direct3D 7 Track B Visual Showcase & Automated Verifier
 *
 * Pure zero-CRT (-nostdlib) Win32 + DirectDraw 7 + Direct3D 7 (TnLHal) suite
 * verifying all Track B features of viogpu9x / viogpudd.dll:
 *   1. Caps & Texture Format Enumeration (4+ stages, EMBM ops, Cubemap, V8U8/L6V5U5/X8L8V8U8)
 *   2. 4-Stage Multi-Texturing           (TL 320x240: 4 textures, 1-pass ValidateDevice + pixel verify)
 *   3. 3-Stage 1-Pass Emboss Check       (SELECTARG1 -> ADDSIGNED+COMPLEMENT -> MODULATE2X)
 *   4. EMBM V8U8 / L6V5U5 / X8L8V8U8     (TR 320x240: valid/reject checks + flat zero-drift + ripple+lum)
 *   5. 6-Face Cubemap Reflective Sphere  (BL 320x240: TnLHal + CAMERASPACEREFLECTIONVECTOR + TEX0 COUNT3)
 *   6. 2D GPU RTT + Main Z Preservation  (BR 320x240: 256x256 RTT+Z -> live quad + main Z-buffer survival)
 *   7. RTT Lazy Lock() CPU Readback      (direct CPU Lock() pixel check of GPU-rendered RTT corners+center)
 *   8. Dynamic Cubemap Face RTT          (64x64 6-face 3DDEVICE cubemap Clear + GPU sampling + Lock check)
 *
 * Writes automated plain-text report to C:\SHAKEDB.TXT immediately after frame 1.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ddraw.h>
#include <d3d.h>
#include <stdint.h>

typedef HRESULT (WINAPI *PFN_DDCREATEEX)(GUID *, LPVOID *, REFIID, IUnknown *);

static const GUID MY_IID_IDirectDraw7 =
    { 0x15E65EC0, 0x3B9C, 0x11D2, { 0xB9, 0x2F, 0x00, 0x60, 0x97, 0x97, 0xEA, 0x5B } };
static const GUID MY_IID_IDirect3D7 =
    { 0xF5049E77, 0x4861, 0x11D2, { 0xA4, 0x07, 0x00, 0xA0, 0xC9, 0x06, 0x29, 0xA8 } };
static const GUID MY_IID_IDirect3DHALDevice =
    { 0x84E63DE0, 0x46AA, 0x11CF, { 0x81, 0x6F, 0x00, 0x00, 0xC0, 0x20, 0x15, 0x6E } };
static const GUID MY_IID_IDirect3DTnLHalDevice =
    { 0xF5049E78, 0x4861, 0x11D2, { 0xA4, 0x07, 0x00, 0xA0, 0xC9, 0x06, 0x29, 0xA8 } };

/* Layout for 800x640 client area: 640x480 2x2 live showcase + right & bottom panels */
#define WND_CLIENT_W  800
#define WND_CLIENT_H  640

#define VP_X          8
#define VP_Y          42
#define VP_W          640
#define VP_H          480
#define QUAD_W        320
#define QUAD_H        240

#define SIDE_X        656
#define SIDE_Y        42
#define SIDE_W        136
#define SIDE_H        480

#define BOT_X         8
#define BOT_Y         528
#define BOT_W         784
#define BOT_H         106

#define NUM_TESTS     8

/* Sphere mesh constants (stored in static globals -> zero stack usage) */
#define SPHERE_STACKS  16
#define SPHERE_SLICES  24
#define SPHERE_VERTS   ((SPHERE_STACKS + 1) * (SPHERE_SLICES + 1))
#define SPHERE_INDICES (SPHERE_STACKS * SPHERE_SLICES * 6)

/* Vertex formats */
typedef struct {
    float x, y, z, rhw;
    DWORD color;
    float u, v;
} tlv_t;
#define FVF_TLV  (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1)

typedef struct {
    float x, y, z, rhw;
    DWORD color;
    float u0, v0;
    float u1, v1;
    float u2, v2;
} tlv3_t;
#define FVF_TLV3 (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX3)

typedef struct {
    float x, y, z, rhw;
    DWORD color;
    float u0, v0;
    float u1, v1;
    float u2, v2;
    float u3, v3;
} tlv4_t;
#define FVF_TLV4 (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX4)

typedef struct {
    float x, y, z, rhw;
    DWORD color;
    float u, v, w;
} tlvc_t;
#define FVF_TLVC (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE3(0))

typedef struct {
    float x, y, z;
    float nx, ny, nz;
} tnl_v_t;
#define FVF_TNL  (D3DFVF_XYZ | D3DFVF_NORMAL)

typedef struct {
    float x, y, z;
    DWORD color;
} xyzc_t;
#define FVF_XYZC (D3DFVF_XYZ | D3DFVF_DIFFUSE)

typedef struct {
    float x, y, z;
    float u, v;
} xyzt_t;
#define FVF_XYZT (D3DFVF_XYZ | D3DFVF_TEX1)

typedef struct {
    char     name[36];
    char     short_name[16];
    int      passed;
    char     detail[64];
    char     log_detail[128];
} test_result_t;

/* Global state */
static test_result_t  g_tests[NUM_TESTS];
static int            g_tests_done   = 0;
static int            g_pass_count   = 0;
static int            g_report_ok    = 0;

static D3DDEVICEDESC7 g_d3d_caps;
static DDPIXELFORMAT  g_best_zfmt;
static int            g_have_zfmt    = 0;
static DDPIXELFORMAT  g_pfBack;
static uint32_t       g_num_tfmts    = 0;
static int            g_has_v8u8     = 0;
static int            g_has_l6v5u5   = 0;
static int            g_has_x8l8v8u8 = 0;
static DDPIXELFORMAT  g_pfV8U8;
static DDPIXELFORMAT  g_pfL6V5U5;
static DDPIXELFORMAT  g_pfX8L8V8U8;

static float          g_angle        = 0.0f;
static uint32_t       g_anim_tick    = 0;
static uint32_t       g_live_frames  = 0;
static uint32_t       g_live_fps     = 0;
static DWORD          g_live_t0      = 0;

/* DirectDraw 7 + Direct3D 7 objects */
static HMODULE              g_hDDraw       = NULL;
static PFN_DDCREATEEX       g_pDDCreateEx  = NULL;
static LPDIRECTDRAW7        g_lpDD7        = NULL;
static LPDIRECT3D7          g_lpD3D7       = NULL;
static LPDIRECTDRAWSURFACE7 g_lpPrimary    = NULL;
static LPDIRECTDRAWSURFACE7 g_lpBack       = NULL;
static LPDIRECTDRAWSURFACE7 g_lpZBuf       = NULL;
static LPDIRECTDRAWCLIPPER  g_lpClipper    = NULL;
static LPDIRECT3DDEVICE7    g_lpDev7       = NULL;

/* Test 2: 4-stage multi-texturing */
static LPDIRECTDRAWSURFACE7 g_tex4s[4]     = { NULL, NULL, NULL, NULL };

/* Test 4: EMBM textures */
static LPDIRECTDRAWSURFACE7 g_texEmbBase   = NULL;
static LPDIRECTDRAWSURFACE7 g_texEnvMap    = NULL;
static LPDIRECTDRAWSURFACE7 g_texBumpV8    = NULL;
static LPDIRECTDRAWSURFACE7 g_texBumpL6    = NULL;
static LPDIRECTDRAWSURFACE7 g_texBumpX8    = NULL;

/* Test 5: 6-face cubemap + tessellated sphere */
static LPDIRECTDRAWSURFACE7 g_texCubeMap   = NULL;
static int                  g_cube_faces_ok = 0;
static tnl_v_t              g_sphere_v[SPHERE_VERTS];
static WORD                 g_sphere_i[SPHERE_INDICES];

/* Test 6 & 7: 256x256 GPU RTT + its own Z-buffer */
static LPDIRECTDRAWSURFACE7 g_rttSurf      = NULL;
static LPDIRECTDRAWSURFACE7 g_rttZBuf      = NULL;

/* Test 8: 64x64 Dynamic Cubemap Face RTT */
static LPDIRECTDRAWSURFACE7 g_dynCube      = NULL;
static LPDIRECTDRAWSURFACE7 g_dynFace[6]   = { NULL, NULL, NULL, NULL, NULL, NULL };
static int                  g_dyn_faces_ok = 0;

/* Report buffer in BSS (never on stack!) */
static char                 g_report_buf[8192];

/* GDI fonts */
static HFONT g_fTitle = NULL;
static HFONT g_fSub   = NULL;
static HFONT g_fBold  = NULL;
static HFONT g_fSmall = NULL;

/* Cubemap face flags & vivid test colors */
static const DWORD g_cube_face_flags[6] = {
    DDSCAPS2_CUBEMAP_POSITIVEX,
    DDSCAPS2_CUBEMAP_NEGATIVEX,
    DDSCAPS2_CUBEMAP_POSITIVEY,
    DDSCAPS2_CUBEMAP_NEGATIVEY,
    DDSCAPS2_CUBEMAP_POSITIVEZ,
    DDSCAPS2_CUBEMAP_NEGATIVEZ
};

static const DWORD g_cube_face_cols[6] = {
    0xFFF52424u, /* +X Red     (245,  36,  36) */
    0xFF18EBF5u, /* -X Cyan    ( 24, 235, 245) */
    0xFF20EB40u, /* +Y Green   ( 32, 235,  64) */
    0xFFEB28E1u, /* -Y Magenta (235,  40, 225) */
    0xFF2860FAu, /* +Z Blue    ( 40,  96, 250) */
    0xFFF8E420u  /* -Z Yellow  (248, 228,  32) */
};

static const DWORD g_dyn_face_cols[6] = {
    0xFFE83030u, /* +X Red     (232,  48,  48) */
    0xFF20D8E8u, /* -X Cyan    ( 32, 216, 232) */
    0xFF30E050u, /* +Y Green   ( 48, 224,  80) */
    0xFFE030D8u, /* -Y Magenta (224,  48, 216) */
    0xFF3870F8u, /* +Z Blue    ( 56, 112, 248) */
    0xFFF0D828u  /* -Z Yellow  (240, 216,  40) */
};

/* ============================================================================
 * Minimal Zero-CRT Memory, String & Pure Inline Math Helpers
 * ============================================================================ */
static void zmem(void *p, uint32_t n) {
    uint8_t *b = (uint8_t *)p;
    while (n--) *b++ = 0;
}

static void mcpy(void *dst, const void *src, uint32_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) *d++ = *s++;
}

static int slen(const char *s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

static void scpy(char *d, const char *s, int maxn) {
    int i = 0;
    while (s[i] && i < maxn - 1) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static void scat(char *d, const char *s, int maxn) {
    int n = slen(d);
    if (n < maxn) scpy(d + n, s, maxn - n);
}

static void scat_u32(char *d, uint32_t v, int maxn) {
    char tmp[16];
    int i = 0, pos = slen(d);
    if (v == 0) { scat(d, "0", maxn); return; }
    while (v > 0 && i < 15) { tmp[i++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (i > 0 && pos < maxn - 1) d[pos++] = tmp[--i];
    d[pos] = '\0';
}

static void scat_hex(char *d, uint32_t v, int maxn) {
    static const char hx[] = "0123456789ABCDEF";
    char tmp[11];
    int i;
    tmp[0] = '0'; tmp[1] = 'x';
    for (i = 0; i < 8; i++) tmp[2 + i] = hx[(v >> (28 - i * 4)) & 0xFu];
    tmp[10] = '\0';
    scat(d, tmp, maxn);
}

static DWORD f2dw(float f) {
    union { float f; DWORD d; } u;
    u.f = f;
    return u.d;
}

static int abs_i(int v) { return (v < 0) ? -v : v; }

static float my_sinf(float x) {
    const float PI = 3.14159265f;
    const float TWO_PI = 6.28318531f;
    float x2, x3, x5, x7;
    while (x >  PI) x -= TWO_PI;
    while (x < -PI) x += TWO_PI;
    if (x >  1.57079633f) x =  PI - x;
    if (x < -1.57079633f) x = -PI - x;
    x2 = x * x;
    x3 = x2 * x;
    x5 = x3 * x2;
    x7 = x5 * x2;
    return x - x3 * 0.16666667f + x5 * 0.008333333f - x7 * 0.0001984127f;
}

static float my_cosf(float x) { return my_sinf(x + 1.57079633f); }

static float my_sqrtf(float x) {
    union { float f; uint32_t u; } v;
    float y;
    int i;
    if (x <= 0.0f) return 0.0f;
    v.f = x;
    v.u = 0x1FBD1DF5u + (v.u >> 1);
    y = v.f;
    for (i = 0; i < 4; i++) y = 0.5f * (y + x / y);
    return y;
}

static uint32_t read_pixel_rgb(const DDSURFACEDESC2 *ld, uint32_t x, uint32_t y) {
    const uint8_t *row = (const uint8_t *)ld->lpSurface + y * (uint32_t)ld->lPitch;
    if (ld->ddpfPixelFormat.dwRGBBitCount == 16u) {
        uint16_t p = ((const uint16_t *)row)[x];
        uint32_t r = (p >> 11) & 0x1Fu;
        uint32_t g = (p >>  5) & 0x3Fu;
        uint32_t b =  p        & 0x1Fu;
        r = (r << 3) | (r >> 2);
        g = (g << 2) | (g >> 4);
        b = (b << 3) | (b >> 2);
        return (r << 16) | (g << 8) | b;
    }
    return ((const uint32_t *)row)[x] & 0x00FFFFFFu;
}

static int color_near(uint32_t got, uint32_t wr, uint32_t wg, uint32_t wb, int tol) {
    int gr = (int)((got >> 16) & 0xFFu);
    int gg = (int)((got >>  8) & 0xFFu);
    int gb = (int)((got      ) & 0xFFu);
    return (abs_i(gr - (int)wr) <= tol &&
            abs_i(gg - (int)wg) <= tol &&
            abs_i(gb - (int)wb) <= tol);
}

static void set_test(int idx, const char *name, const char *short_name,
                     int passed, const char *detail, const char *log_detail) {
    scpy(g_tests[idx].name, name, sizeof(g_tests[idx].name));
    scpy(g_tests[idx].short_name, short_name, sizeof(g_tests[idx].short_name));
    g_tests[idx].passed = passed;
    scpy(g_tests[idx].detail, detail, sizeof(g_tests[idx].detail));
    scpy(g_tests[idx].log_detail, log_detail ? log_detail : detail, sizeof(g_tests[idx].log_detail));
}

/* ============================================================================
 * 3D Matrix Builders (D3D7 Left-Handed Row-Vector Conventions)
 * ============================================================================ */
static void mat_ident(D3DMATRIX *m) {
    zmem(m, sizeof(*m));
    m->_11 = 1.0f; m->_22 = 1.0f; m->_33 = 1.0f; m->_44 = 1.0f;
}

static void mat_translate(D3DMATRIX *m, float tx, float ty, float tz) {
    mat_ident(m);
    m->_41 = tx; m->_42 = ty; m->_43 = tz;
}

static void mat_persp_lh(D3DMATRIX *m, float aspect, float zn, float zf) {
    /* 60-degree vertical FOV: cot(30 deg) = 1.7320508f */
    float h = 1.7320508f;
    float w = h / aspect;
    float q = zf / (zf - zn);
    zmem(m, sizeof(*m));
    m->_11 = w;
    m->_22 = h;
    m->_33 = q;
    m->_34 = 1.0f;
    m->_43 = -q * zn;
}

static void mat_rot_yx(D3DMATRIX *m, float yaw, float pitch) {
    float cy = my_cosf(yaw),   sy = my_sinf(yaw);
    float cx = my_cosf(pitch), sx = my_sinf(pitch);
    /* R = Ry(yaw) * Rx(pitch) for row-vectors */
    zmem(m, sizeof(*m));
    m->_11 =  cy;      m->_12 =  sy * sx; m->_13 =  sy * cx;
    m->_21 =  0.0f;    m->_22 =  cx;      m->_23 = -sx;
    m->_31 = -sy;      m->_32 =  cy * sx; m->_33 =  cy * cx;
    m->_44 =  1.0f;
}

/* ============================================================================
 * Direct3D 7 Enumeration & State Reset Helpers
 * ============================================================================ */
static HRESULT CALLBACK enum_z_cb(LPDDPIXELFORMAT pf, LPVOID ctx) {
    (void)ctx;
    if (pf->dwFlags & DDPF_ZBUFFER) {
        if (pf->dwFlags & DDPF_STENCILBUFFER) {
            mcpy(&g_best_zfmt, pf, sizeof(DDPIXELFORMAT));
            g_have_zfmt = 1;
        } else if (!g_have_zfmt) {
            mcpy(&g_best_zfmt, pf, sizeof(DDPIXELFORMAT));
            g_have_zfmt = 1;
        }
    }
    return D3DENUMRET_OK;
}

static HRESULT CALLBACK enum_tex_cb(LPDDPIXELFORMAT pf, LPVOID ctx) {
    (void)ctx;
    g_num_tfmts++;
    if (pf->dwFlags & DDPF_BUMPDUDV) {
        if (!(pf->dwFlags & DDPF_BUMPLUMINANCE) &&
            pf->dwBumpBitCount == 16u &&
            pf->dwBumpDuBitMask == 0x00FFu &&
            pf->dwBumpDvBitMask == 0xFF00u) {
            g_has_v8u8 = 1;
            mcpy(&g_pfV8U8, pf, sizeof(DDPIXELFORMAT));
        } else if ((pf->dwFlags & DDPF_BUMPLUMINANCE) &&
                   pf->dwBumpBitCount == 16u &&
                   pf->dwBumpDuBitMask == 0x001Fu &&
                   pf->dwBumpDvBitMask == 0x03E0u &&
                   pf->dwBumpLuminanceBitMask == 0xFC00u) {
            g_has_l6v5u5 = 1;
            mcpy(&g_pfL6V5U5, pf, sizeof(DDPIXELFORMAT));
        } else if ((pf->dwFlags & DDPF_BUMPLUMINANCE) &&
                   pf->dwBumpBitCount == 32u &&
                   pf->dwBumpDuBitMask == 0x000000FFu &&
                   pf->dwBumpDvBitMask == 0x0000FF00u &&
                   pf->dwBumpLuminanceBitMask == 0x00FF0000u) {
            g_has_x8l8v8u8 = 1;
            mcpy(&g_pfX8L8V8U8, pf, sizeof(DDPIXELFORMAT));
        }
    }
    return D3DENUMRET_OK;
}

static void reset_device_states(LPDIRECT3DDEVICE7 dev) {
    DWORD s;
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_LIGHTING, FALSE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_ZENABLE, D3DZB_TRUE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_ZWRITEENABLE, TRUE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_ZFUNC, D3DCMP_LESSEQUAL);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_ALPHATESTENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_STENCILENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_FOGENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_SPECULARENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_COLORKEYENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_SHADEMODE, D3DSHADE_GOURAUD);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_FILLMODE, D3DFILL_SOLID);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_NORMALIZENORMALS, FALSE);
    for (s = 0; s < 8u; s++) {
        IDirect3DDevice7_SetTexture(dev, s, NULL);
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_COLOROP,
            (s == 0u) ? D3DTOP_SELECTARG2 : D3DTOP_DISABLE);
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_COLORARG2,
            (s == 0u) ? D3DTA_DIFFUSE : D3DTA_CURRENT);
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_ALPHAOP,
            (s == 0u) ? D3DTOP_SELECTARG2 : D3DTOP_DISABLE);
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_ALPHAARG2,
            (s == 0u) ? D3DTA_DIFFUSE : D3DTA_CURRENT);
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_TEXCOORDINDEX, s);
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_ADDRESSU, D3DTADDRESS_WRAP);
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_ADDRESSV, D3DTADDRESS_WRAP);
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_MAGFILTER, D3DTFG_POINT);
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_MINFILTER, D3DTFN_POINT);
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_MIPFILTER, D3DTFP_NONE);
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_BUMPENVMAT00, f2dw(0.0f));
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_BUMPENVMAT01, f2dw(0.0f));
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_BUMPENVMAT10, f2dw(0.0f));
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_BUMPENVMAT11, f2dw(0.0f));
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_BUMPENVLSCALE, f2dw(1.0f));
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_BUMPENVLOFFSET, f2dw(0.0f));
    }
}

static LPDIRECTDRAWSURFACE7 create_argb8888_tex(uint32_t w, uint32_t h) {
    DDSURFACEDESC2 ddsd;
    LPDIRECTDRAWSURFACE7 surf = NULL;
    zmem(&ddsd, sizeof(ddsd));
    ddsd.dwSize  = sizeof(ddsd);
    ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    ddsd.ddsCaps.dwCaps = DDSCAPS_TEXTURE | DDSCAPS_VIDEOMEMORY;
    ddsd.dwWidth  = w;
    ddsd.dwHeight = h;
    ddsd.ddpfPixelFormat.dwSize            = sizeof(DDPIXELFORMAT);
    ddsd.ddpfPixelFormat.dwFlags           = DDPF_RGB | DDPF_ALPHAPIXELS;
    ddsd.ddpfPixelFormat.dwRGBBitCount     = 32u;
    ddsd.ddpfPixelFormat.dwRBitMask        = 0x00FF0000u;
    ddsd.ddpfPixelFormat.dwGBitMask        = 0x0000FF00u;
    ddsd.ddpfPixelFormat.dwBBitMask        = 0x000000FFu;
    ddsd.ddpfPixelFormat.dwRGBAlphaBitMask = 0xFF000000u;
    if (FAILED(IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &surf, NULL))) return NULL;
    return surf;
}

static LPDIRECTDRAWSURFACE7 create_pf_tex(uint32_t w, uint32_t h, const DDPIXELFORMAT *pf) {
    DDSURFACEDESC2 ddsd;
    LPDIRECTDRAWSURFACE7 surf = NULL;
    zmem(&ddsd, sizeof(ddsd));
    ddsd.dwSize  = sizeof(ddsd);
    ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    ddsd.ddsCaps.dwCaps = DDSCAPS_TEXTURE | DDSCAPS_VIDEOMEMORY;
    ddsd.dwWidth  = w;
    ddsd.dwHeight = h;
    mcpy(&ddsd.ddpfPixelFormat, pf, sizeof(DDPIXELFORMAT));
    ddsd.ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);
    if (FAILED(IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &surf, NULL))) return NULL;
    return surf;
}

/* ============================================================================
 * Texture & Mesh Generators for Tests 2, 4, 5, 6, 7, 8
 * ============================================================================ */

/* Exact analytical reference for Test 2's 4-stage multi-texture formula at texel (x, y) */
static void eval_4stage_texel(uint32_t x, uint32_t y, uint32_t *or_, uint32_t *og_, uint32_t *ob_) {
    uint32_t r0, g0, b0;
    uint32_t r1, g1, b1;
    uint32_t r2, g2, b2;
    uint32_t r3 = 0, g3 = 0, b3 = 0;
    uint32_t c1r, c1g, c1b;
    uint32_t c2r, c2g, c2b;
    uint32_t c3r, c3g, c3b;
    int dx, dy, d2;

    /* Stage 0: 8x8 checkerboard */
    if (((x >> 3) ^ (y >> 3)) & 1u) { r0 = 40;  g0 = 60;  b0 = 90;  }
    else                            { r0 = 180; g0 = 210; b0 = 240; }

    /* Stage 1: warm tint horizontal gradient */
    r1 = (x * 110u) / 63u;
    g1 = (x *  55u) / 63u;
    b1 = 0u;

    /* Stage 2: diagonal stripes */
    if (((x + y) & 15u) < 8u) { r2 = 255; g2 = 255; b2 = 255; }
    else                      { r2 = 110; g2 = 130; b2 = 150; }

    /* Stage 3: circular radial highlight centered at (32, 32) */
    dx = (int)x - 32;
    dy = (int)y - 32;
    d2 = dx * dx + dy * dy;
    if (d2 < 576) {
        uint32_t k = (uint32_t)(576 - d2);
        r3 = (96u  * k) / 576u;
        g3 = (112u * k) / 576u;
        b3 = (48u  * k) / 576u;
    }

    /* Pipeline: S0(MODULATE*white) -> S1(ADD) -> S2(MODULATE) -> S3(ADD) */
    c1r = r0 + r1; if (c1r > 255u) c1r = 255u;
    c1g = g0 + g1; if (c1g > 255u) c1g = 255u;
    c1b = b0 + b1; if (c1b > 255u) c1b = 255u;

    c2r = (c1r * r2) / 255u;
    c2g = (c1g * g2) / 255u;
    c2b = (c1b * b2) / 255u;

    c3r = c2r + r3; if (c3r > 255u) c3r = 255u;
    c3g = c2g + g3; if (c3g > 255u) c3g = 255u;
    c3b = c2b + b3; if (c3b > 255u) c3b = 255u;

    *or_ = c3r; *og_ = c3g; *ob_ = c3b;
}

static void build_4stage_textures(void) {
    DDSURFACEDESC2 ld;
    uint32_t x, y;

    /* Stage 0: checkerboard */
    g_tex4s[0] = create_argb8888_tex(64, 64);
    if (g_tex4s[0]) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_tex4s[0], NULL, &ld, DDLOCK_WAIT, NULL))) {
            for (y = 0; y < 64u; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) {
                    row[x] = (((x >> 3) ^ (y >> 3)) & 1u) ? 0xFF283C5Au : 0xFFB4D2F0u;
                }
            }
            IDirectDrawSurface7_Unlock(g_tex4s[0], NULL);
        }
    }

    /* Stage 1: warm tint gradient */
    g_tex4s[1] = create_argb8888_tex(64, 64);
    if (g_tex4s[1]) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_tex4s[1], NULL, &ld, DDLOCK_WAIT, NULL))) {
            for (y = 0; y < 64u; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) {
                    uint32_t r = (x * 110u) / 63u;
                    uint32_t g = (x *  55u) / 63u;
                    row[x] = 0xFF000000u | (r << 16) | (g << 8);
                }
            }
            IDirectDrawSurface7_Unlock(g_tex4s[1], NULL);
        }
    }

    /* Stage 2: diagonal stripes */
    g_tex4s[2] = create_argb8888_tex(64, 64);
    if (g_tex4s[2]) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_tex4s[2], NULL, &ld, DDLOCK_WAIT, NULL))) {
            for (y = 0; y < 64u; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) {
                    row[x] = (((x + y) & 15u) < 8u) ? 0xFFFFFFFFu : 0xFF6E8296u;
                }
            }
            IDirectDrawSurface7_Unlock(g_tex4s[2], NULL);
        }
    }

    /* Stage 3: circular vignette/highlight */
    g_tex4s[3] = create_argb8888_tex(64, 64);
    if (g_tex4s[3]) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_tex4s[3], NULL, &ld, DDLOCK_WAIT, NULL))) {
            for (y = 0; y < 64u; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) {
                    int dx = (int)x - 32, dy = (int)y - 32;
                    int d2 = dx * dx + dy * dy;
                    if (d2 < 576) {
                        uint32_t k = (uint32_t)(576 - d2);
                        uint32_t r = (96u  * k) / 576u;
                        uint32_t g = (112u * k) / 576u;
                        uint32_t b = (48u  * k) / 576u;
                        row[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
                    } else {
                        row[x] = 0xFF000000u;
                    }
                }
            }
            IDirectDrawSurface7_Unlock(g_tex4s[3], NULL);
        }
    }
}

/* Vibrant high-contrast environment map for Test 4:
 * Every texel has R+G+B >= 290 so luminance modulation (< 0.5) is unambiguously detectable! */
static uint32_t eval_envmap_rgb(uint32_t x, uint32_t y) {
    if (y < 32u) {
        if (y >= 12u && y < 20u) return 0x00D2B414u; /* Gold sun-band:   (210, 180,  20) sum=410 */
        if ((x >= 16u && x < 24u) || (x >= 40u && x < 48u))
            return 0x00BE28AAu;                       /* Magenta pillar:  (190,  40, 170) sum=400 */
        return 0x001496D2u;                           /* Sky-cyan:        ( 20, 150, 210) sum=380 */
    } else {
        if (y >= 44u && y < 52u) return 0x00D75A19u; /* Coral horizon:   (215,  90,  25) sum=330 */
        if ((x >= 16u && x < 24u) || (x >= 40u && x < 48u))
            return 0x003C46D8u;                       /* Indigo pillar:   ( 60,  70, 216) sum=346 */
        return 0x0014AF5Fu;                           /* Emerald teal:    ( 20, 175,  95) sum=290 */
    }
}

static void build_embm_textures(void) {
    DDSURFACEDESC2 ld;
    DDPIXELFORMAT pf;
    uint32_t x, y;

    /* Base dark metallic slate (24, 28, 36) */
    g_texEmbBase = create_argb8888_tex(64, 64);
    if (g_texEmbBase) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_texEmbBase, NULL, &ld, DDLOCK_WAIT, NULL))) {
            for (y = 0; y < 64u; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) row[x] = 0xFF181C24u;
            }
            IDirectDrawSurface7_Unlock(g_texEmbBase, NULL);
        }
    }

    /* Vibrant environment map */
    g_texEnvMap = create_argb8888_tex(64, 64);
    if (g_texEnvMap) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_texEnvMap, NULL, &ld, DDLOCK_WAIT, NULL))) {
            for (y = 0; y < 64u; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) row[x] = 0xFF000000u | eval_envmap_rgb(x, y);
            }
            IDirectDrawSurface7_Unlock(g_texEnvMap, NULL);
        }
    }

    /* 1. V8U8 bump texture (left half flat zero, right half smooth radial ripple) */
    if (g_has_v8u8) {
        mcpy(&pf, &g_pfV8U8, sizeof(pf));
    } else {
        zmem(&pf, sizeof(pf));
        pf.dwSize = sizeof(pf);
        pf.dwFlags = DDPF_BUMPDUDV;
        pf.dwBumpBitCount = 16u;
        pf.dwBumpDuBitMask = 0x00FFu;
        pf.dwBumpDvBitMask = 0xFF00u;
    }
    g_texBumpV8 = create_pf_tex(64, 64, &pf);
    if (g_texBumpV8) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_texBumpV8, NULL, &ld, DDLOCK_WAIT, NULL))) {
            for (y = 0; y < 64u; y++) {
                uint16_t *row = (uint16_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) {
                    if (x < 32u) {
                        row[x] = 0x0000u;
                    } else {
                        float dx = (float)x - 48.0f, dy = (float)y - 32.0f;
                        float r = my_sqrtf(dx * dx + dy * dy);
                        float invr = 1.0f / (r + 1.5f);
                        float w = my_cosf(r * 0.48f);
                        int du = (int)(dx * invr * w * 112.0f);
                        int dv = (int)(dy * invr * w * 112.0f);
                        if (du < -120) du = -120;
                        if (du >  120) du =  120;
                        if (dv < -120) dv = -120;
                        if (dv >  120) dv =  120;
                        row[x] = (uint16_t)(((uint16_t)(uint8_t)(int8_t)dv << 8) |
                                             (uint16_t)(uint8_t)(int8_t)du);
                    }
                }
            }
            IDirectDrawSurface7_Unlock(g_texBumpV8, NULL);
        }
    }

    /* 2. L6V5U5 bump+luminance texture */
    if (g_has_l6v5u5) {
        mcpy(&pf, &g_pfL6V5U5, sizeof(pf));
    } else {
        zmem(&pf, sizeof(pf));
        pf.dwSize = sizeof(pf);
        pf.dwFlags = DDPF_BUMPDUDV | DDPF_BUMPLUMINANCE;
        pf.dwBumpBitCount = 16u;
        pf.dwBumpDuBitMask = 0x001Fu;
        pf.dwBumpDvBitMask = 0x03E0u;
        pf.dwBumpLuminanceBitMask = 0xFC00u;
    }
    g_texBumpL6 = create_pf_tex(64, 64, &pf);
    if (g_texBumpL6) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_texBumpL6, NULL, &ld, DDLOCK_WAIT, NULL))) {
            for (y = 0; y < 64u; y++) {
                uint16_t *row = (uint16_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) {
                    if (x < 32u) {
                        row[x] = (uint16_t)(63u << 10); /* du=0, dv=0, L=63/63 */
                    } else {
                        float dx = (float)x - 48.0f, dy = (float)y - 32.0f;
                        float r = my_sqrtf(dx * dx + dy * dy);
                        float invr = 1.0f / (r + 1.5f);
                        float w = my_cosf(r * 0.48f);
                        int du = (int)(dx * invr * w * 13.0f);
                        int dv = (int)(dy * invr * w * 13.0f);
                        int lm = 34 + (int)(my_sinf(r * 0.48f) * 26.0f);
                        if (du < -15) du = -15;
                        if (du >  15) du =  15;
                        if (dv < -15) dv = -15;
                        if (dv >  15) dv =  15;
                        if (lm <   8) lm =   8;
                        if (lm >  63) lm =  63;
                        row[x] = (uint16_t)((((uint32_t)lm & 0x3Fu) << 10) |
                                            (((uint32_t)dv & 0x1Fu) <<  5) |
                                             ((uint32_t)du & 0x1Fu));
                    }
                }
            }
            IDirectDrawSurface7_Unlock(g_texBumpL6, NULL);
        }
    }

    /* 3. X8L8V8U8 bump+luminance texture (used for visual showcase & readback verify) */
    if (g_has_x8l8v8u8) {
        mcpy(&pf, &g_pfX8L8V8U8, sizeof(pf));
    } else {
        zmem(&pf, sizeof(pf));
        pf.dwSize = sizeof(pf);
        pf.dwFlags = DDPF_BUMPDUDV | DDPF_BUMPLUMINANCE;
        pf.dwBumpBitCount = 32u;
        pf.dwBumpDuBitMask = 0x000000FFu;
        pf.dwBumpDvBitMask = 0x0000FF00u;
        pf.dwBumpLuminanceBitMask = 0x00FF0000u;
    }
    g_texBumpX8 = create_pf_tex(64, 64, &pf);
    if (g_texBumpX8) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_texBumpX8, NULL, &ld, DDLOCK_WAIT, NULL))) {
            for (y = 0; y < 64u; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) {
                    if (x < 32u) {
                        row[x] = 0x00FF0000u; /* du=0, dv=0, L=255 */
                    } else {
                        float dx = (float)x - 48.0f, dy = (float)y - 32.0f;
                        float r = my_sqrtf(dx * dx + dy * dy);
                        float invr = 1.0f / (r + 1.5f);
                        float w = my_cosf(r * 0.48f);
                        int du = (int)(dx * invr * w * 112.0f);
                        int dv = (int)(dy * invr * w * 112.0f);
                        int lm = 140 + (int)(my_sinf(r * 0.48f) * 108.0f);
                        if (du < -120) du = -120;
                        if (du >  120) du =  120;
                        if (dv < -120) dv = -120;
                        if (dv >  120) dv =  120;
                        if (lm <   30) lm =   30;
                        if (lm >  250) lm =  250;
                        row[x] = (((uint32_t)lm & 0xFFu) << 16) |
                                 ((uint32_t)(uint8_t)(int8_t)dv << 8) |
                                  (uint32_t)(uint8_t)(int8_t)du;
                    }
                }
            }
            IDirectDrawSurface7_Unlock(g_texBumpX8, NULL);
        }
    }
}

static void build_cubemap_and_sphere(void) {
    DDSURFACEDESC2 ddsd, ld;
    int f, st, sl;
    uint32_t x, y, vi = 0, ii = 0;
    const float PI = 3.14159265f;

    /* 1. Tessellate unit sphere with outward normals and CW front-facing triangles */
    for (st = 0; st <= SPHERE_STACKS; st++) {
        float phi = PI * (float)st / (float)SPHERE_STACKS;
        float sp = my_sinf(phi), cp = my_cosf(phi);
        for (sl = 0; sl <= SPHERE_SLICES; sl++) {
            float theta = (2.0f * PI) * (float)sl / (float)SPHERE_SLICES;
            float nx =  sp * my_sinf(theta);
            float ny =  cp;
            float nz = -sp * my_cosf(theta);
            g_sphere_v[vi].x  = nx; g_sphere_v[vi].y  = ny; g_sphere_v[vi].z  = nz;
            g_sphere_v[vi].nx = nx; g_sphere_v[vi].ny = ny; g_sphere_v[vi].nz = nz;
            vi++;
        }
    }
    for (st = 0; st < SPHERE_STACKS; st++) {
        for (sl = 0; sl < SPHERE_SLICES; sl++) {
            WORD i00 = (WORD)(st * (SPHERE_SLICES + 1) + sl);
            WORD i01 = (WORD)(i00 + 1);
            WORD i10 = (WORD)(i00 + (SPHERE_SLICES + 1));
            WORD i11 = (WORD)(i10 + 1);
            g_sphere_i[ii++] = i00; g_sphere_i[ii++] = i01; g_sphere_i[ii++] = i11;
            g_sphere_i[ii++] = i00; g_sphere_i[ii++] = i11; g_sphere_i[ii++] = i10;
        }
    }

    /* 2. Create 64x64 6-face ARGB8888 cubemap */
    g_cube_faces_ok = 0;
    zmem(&ddsd, sizeof(ddsd));
    ddsd.dwSize  = sizeof(ddsd);
    ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    ddsd.ddsCaps.dwCaps  = DDSCAPS_TEXTURE | DDSCAPS_COMPLEX | DDSCAPS_VIDEOMEMORY;
    ddsd.ddsCaps.dwCaps2 = DDSCAPS2_CUBEMAP | DDSCAPS2_CUBEMAP_ALLFACES;
    ddsd.dwWidth  = 64u;
    ddsd.dwHeight = 64u;
    ddsd.ddpfPixelFormat.dwSize            = sizeof(DDPIXELFORMAT);
    ddsd.ddpfPixelFormat.dwFlags           = DDPF_RGB | DDPF_ALPHAPIXELS;
    ddsd.ddpfPixelFormat.dwRGBBitCount     = 32u;
    ddsd.ddpfPixelFormat.dwRBitMask        = 0x00FF0000u;
    ddsd.ddpfPixelFormat.dwGBitMask        = 0x0000FF00u;
    ddsd.ddpfPixelFormat.dwBBitMask        = 0x000000FFu;
    ddsd.ddpfPixelFormat.dwRGBAlphaBitMask = 0xFF000000u;

    if (FAILED(IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &g_texCubeMap, NULL)) || !g_texCubeMap) {
        g_texCubeMap = NULL;
        return;
    }

    /* Fill all 6 faces with distinct vivid colors + crisp white border & dark crosshair */
    for (f = 0; f < 6; f++) {
        LPDIRECTDRAWSURFACE7 face = NULL;
        if (f == 0) {
            face = g_texCubeMap; /* +X is the root surface in DirectDraw 7 */
        } else {
            DDSCAPS2 caps;
            zmem(&caps, sizeof(caps));
            caps.dwCaps2 = DDSCAPS2_CUBEMAP | g_cube_face_flags[f];
            if (FAILED(IDirectDrawSurface7_GetAttachedSurface(g_texCubeMap, &caps, &face))) {
                face = NULL;
            }
        }
        if (face) {
            zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
            if (SUCCEEDED(IDirectDrawSurface7_Lock(face, NULL, &ld, DDLOCK_WAIT, NULL))) {
                DWORD base = g_cube_face_cols[f];
                for (y = 0; y < 64u; y++) {
                    uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                    for (x = 0; x < 64u; x++) {
                        int border = (x < 3u || x >= 61u || y < 3u || y >= 61u);
                        int cross  = ((x >= 31u && x <= 32u) || (y >= 31u && y <= 32u));
                        int center = (x >= 28u && x <= 35u && y >= 28u && y <= 35u);
                        if (border)      row[x] = 0xFFFFFFFFu;
                        else if (center) row[x] = 0xFF181C24u;
                        else if (cross)  row[x] = 0xFF282E3Cu;
                        else             row[x] = base;
                    }
                }
                IDirectDrawSurface7_Unlock(face, NULL);
                g_cube_faces_ok++;
            }
            if (f > 0) IDirectDrawSurface7_Release(face);
        }
    }
}

static void build_rtt_surfaces(void) {
    DDSURFACEDESC2 ddsd;
    int f;

    /* 1. 256x256 2D GPU RTT texture + dedicated 256x256 Z-buffer */
    zmem(&ddsd, sizeof(ddsd));
    ddsd.dwSize  = sizeof(ddsd);
    ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    ddsd.ddsCaps.dwCaps = DDSCAPS_TEXTURE | DDSCAPS_3DDEVICE | DDSCAPS_VIDEOMEMORY;
    ddsd.dwWidth  = 256u;
    ddsd.dwHeight = 256u;
    mcpy(&ddsd.ddpfPixelFormat, &g_pfBack, sizeof(DDPIXELFORMAT));
    ddsd.ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);

    if (FAILED(IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &g_rttSurf, NULL))) {
        /* Fallback omitting explicit pixel format so DDraw matches primary */
        ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
        if (FAILED(IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &g_rttSurf, NULL))) {
            g_rttSurf = NULL;
        }
    }

    if (g_rttSurf && g_have_zfmt) {
        zmem(&ddsd, sizeof(ddsd));
        ddsd.dwSize  = sizeof(ddsd);
        ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
        ddsd.ddsCaps.dwCaps = DDSCAPS_ZBUFFER | DDSCAPS_VIDEOMEMORY;
        ddsd.dwWidth  = 256u;
        ddsd.dwHeight = 256u;
        mcpy(&ddsd.ddpfPixelFormat, &g_best_zfmt, sizeof(DDPIXELFORMAT));
        if (SUCCEEDED(IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &g_rttZBuf, NULL)) && g_rttZBuf) {
            IDirectDrawSurface7_AddAttachedSurface(g_rttSurf, g_rttZBuf);
        }
    }

    /* 2. 64x64 6-face Dynamic Cubemap Face RTT surface */
    g_dyn_faces_ok = 0;
    zmem(&ddsd, sizeof(ddsd));
    ddsd.dwSize  = sizeof(ddsd);
    ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    ddsd.ddsCaps.dwCaps  = DDSCAPS_TEXTURE | DDSCAPS_COMPLEX | DDSCAPS_3DDEVICE | DDSCAPS_VIDEOMEMORY;
    ddsd.ddsCaps.dwCaps2 = DDSCAPS2_CUBEMAP | DDSCAPS2_CUBEMAP_ALLFACES;
    ddsd.dwWidth  = 64u;
    ddsd.dwHeight = 64u;
    mcpy(&ddsd.ddpfPixelFormat, &g_pfBack, sizeof(DDPIXELFORMAT));
    ddsd.ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);

    if (FAILED(IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &g_dynCube, NULL))) {
        ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
        if (FAILED(IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &g_dynCube, NULL))) {
            g_dynCube = NULL;
        }
    }

    if (g_dynCube) {
        g_dynFace[0] = g_dynCube;
        g_dyn_faces_ok = 1;
        for (f = 1; f < 6; f++) {
            DDSCAPS2 caps;
            zmem(&caps, sizeof(caps));
            caps.dwCaps2 = DDSCAPS2_CUBEMAP | g_cube_face_flags[f];
            if (SUCCEEDED(IDirectDrawSurface7_GetAttachedSurface(g_dynCube, &caps, &g_dynFace[f])) && g_dynFace[f]) {
                g_dyn_faces_ok++;
            } else {
                g_dynFace[f] = NULL;
            }
        }
    }
}

/* ============================================================================
 * 4-Quadrant Live 3D Showcase Renderers (Each Renders its 320x240 Viewport!)
 * ============================================================================ */

/* Quadrant 0 (Top-Left 0,0,320,240): Test 2 - 4-Stage Multi-Texturing */
static void setup_4stage_tss(int linear_filter) {
    DWORD flt_mag = linear_filter ? D3DTFG_LINEAR : D3DTFG_POINT;
    DWORD flt_min = linear_filter ? D3DTFN_LINEAR : D3DTFN_POINT;
    DWORD s;

    reset_device_states(g_lpDev7);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ZENABLE, D3DZB_FALSE);
    for (s = 0; s < 4u; s++) {
        IDirect3DDevice7_SetTexture(g_lpDev7, s, g_tex4s[s]);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, s, D3DTSS_TEXCOORDINDEX, s);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, s, D3DTSS_MAGFILTER, flt_mag);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, s, D3DTSS_MINFILTER, flt_min);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, s, D3DTSS_ADDRESSU, D3DTADDRESS_WRAP);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, s, D3DTSS_ADDRESSV, D3DTADDRESS_WRAP);
    }
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);

    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLOROP, D3DTOP_ADD);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLORARG2, D3DTA_CURRENT);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_ALPHAARG2, D3DTA_CURRENT);

    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_COLOROP, D3DTOP_MODULATE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_COLORARG2, D3DTA_CURRENT);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_ALPHAARG2, D3DTA_CURRENT);

    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 3, D3DTSS_COLOROP, D3DTOP_ADD);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 3, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 3, D3DTSS_COLORARG2, D3DTA_CURRENT);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 3, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 3, D3DTSS_ALPHAARG2, D3DTA_CURRENT);

    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 4, D3DTSS_COLOROP, D3DTOP_DISABLE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 4, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
}

static void render_quad_tl(float anim_t, int linear_filter) {
    D3DVIEWPORT7 vp = { 0, 0, QUAD_W, QUAD_H, 0.0f, 1.0f };
    tlv4_t q[4];
    float s2 = anim_t * 0.14f;
    float s3x = my_sinf(anim_t * 0.9f) * 0.12f;
    float s3y = my_cosf(anim_t * 0.7f) * 0.10f;

    IDirect3DDevice7_SetViewport(g_lpDev7, &vp);
    IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0);
    setup_4stage_tss(linear_filter);
    if (anim_t != 0.0f) {
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 3, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 3, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
    }

    q[0].x = 0.0f;           q[0].y = 0.0f;           q[0].z = 0.5f; q[0].rhw = 1.0f; q[0].color = 0xFFFFFFFFu;
    q[1].x = (float)QUAD_W;  q[1].y = 0.0f;           q[1].z = 0.5f; q[1].rhw = 1.0f; q[1].color = 0xFFFFFFFFu;
    q[2].x = (float)QUAD_W;  q[2].y = (float)QUAD_H;  q[2].z = 0.5f; q[2].rhw = 1.0f; q[2].color = 0xFFFFFFFFu;
    q[3].x = 0.0f;           q[3].y = (float)QUAD_H;  q[3].z = 0.5f; q[3].rhw = 1.0f; q[3].color = 0xFFFFFFFFu;

    q[0].u0 = 0.0f; q[0].v0 = 0.0f;  q[0].u1 = 0.0f; q[0].v1 = 0.0f;  q[0].u2 = 0.0f + s2; q[0].v2 = 0.0f;  q[0].u3 = 0.0f + s3x; q[0].v3 = 0.0f + s3y;
    q[1].u0 = 1.0f; q[1].v0 = 0.0f;  q[1].u1 = 1.0f; q[1].v1 = 0.0f;  q[1].u2 = 1.0f + s2; q[1].v2 = 0.0f;  q[1].u3 = 1.0f + s3x; q[1].v3 = 0.0f + s3y;
    q[2].u0 = 1.0f; q[2].v0 = 1.0f;  q[2].u1 = 1.0f; q[2].v1 = 1.0f;  q[2].u2 = 1.0f + s2; q[2].v2 = 1.0f;  q[2].u3 = 1.0f + s3x; q[2].v3 = 1.0f + s3y;
    q[3].u0 = 0.0f; q[3].v0 = 1.0f;  q[3].u1 = 0.0f; q[3].v1 = 1.0f;  q[3].u2 = 0.0f + s2; q[3].v2 = 1.0f;  q[3].u3 = 0.0f + s3x; q[3].v3 = 1.0f + s3y;

    if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
        IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV4, q, 4, 0);
        IDirect3DDevice7_EndScene(g_lpDev7);
    }
}

/* Quadrant 1 (Top-Right 320,0,320,240): Test 4 - 3-Stage X8L8V8U8 BUMPENVMAPLUMINANCE */
static void setup_embm_3stage_tss(LPDIRECTDRAWSURFACE7 bumpTex, float anim_t) {
    float amp = 0.22f;
    float c = (anim_t == 0.0f) ? 1.0f : my_cosf(anim_t * 1.4f);
    float s = (anim_t == 0.0f) ? 0.0f : my_sinf(anim_t * 1.4f);

    reset_device_states(g_lpDev7);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ZENABLE, D3DZB_FALSE);

    /* Stage 0: Base metallic slate */
    IDirect3DDevice7_SetTexture(g_lpDev7, 0, g_texEmbBase);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_TEXCOORDINDEX, 0);

    /* Stage 1: X8L8V8U8 / L6V5U5 BUMPENVMAPLUMINANCE */
    IDirect3DDevice7_SetTexture(g_lpDev7, 1, bumpTex);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLOROP, D3DTOP_BUMPENVMAPLUMINANCE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLORARG2, D3DTA_CURRENT);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_TEXCOORDINDEX, 1);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_MAGFILTER, D3DTFG_LINEAR);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_MINFILTER, D3DTFN_LINEAR);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_BUMPENVMAT00, f2dw( amp * c));
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_BUMPENVMAT01, f2dw( amp * s));
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_BUMPENVMAT10, f2dw(-amp * s));
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_BUMPENVMAT11, f2dw( amp * c));
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_BUMPENVLSCALE, f2dw(1.0f));
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_BUMPENVLOFFSET, f2dw(0.0f));

    /* Stage 2: Vibrant Environment Map ADDed onto Base after L' scaling */
    IDirect3DDevice7_SetTexture(g_lpDev7, 2, g_texEnvMap);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_COLOROP, D3DTOP_ADD);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_COLORARG2, D3DTA_CURRENT);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_TEXCOORDINDEX, 2);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_ADDRESSU, D3DTADDRESS_WRAP);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_ADDRESSV, D3DTADDRESS_WRAP);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_MAGFILTER, D3DTFG_LINEAR);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_MINFILTER, D3DTFN_LINEAR);

    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 3, D3DTSS_COLOROP, D3DTOP_DISABLE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 3, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
}

static void render_quad_tr(float anim_t) {
    D3DVIEWPORT7 vp = { QUAD_W, 0, QUAD_W, QUAD_H, 0.0f, 1.0f };
    tlv3_t q[4];

    IDirect3DDevice7_SetViewport(g_lpDev7, &vp);
    IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0);
    if (!g_texEmbBase || !g_texBumpX8 || !g_texEnvMap) return;

    setup_embm_3stage_tss(g_texBumpX8, anim_t);

    q[0].x = (float)QUAD_W;          q[0].y = 0.0f;          q[0].z = 0.5f; q[0].rhw = 1.0f; q[0].color = 0xFFFFFFFFu;
    q[1].x = (float)(QUAD_W * 2);    q[1].y = 0.0f;          q[1].z = 0.5f; q[1].rhw = 1.0f; q[1].color = 0xFFFFFFFFu;
    q[2].x = (float)(QUAD_W * 2);    q[2].y = (float)QUAD_H; q[2].z = 0.5f; q[2].rhw = 1.0f; q[2].color = 0xFFFFFFFFu;
    q[3].x = (float)QUAD_W;          q[3].y = (float)QUAD_H; q[3].z = 0.5f; q[3].rhw = 1.0f; q[3].color = 0xFFFFFFFFu;

    q[0].u0 = 0.0f; q[0].v0 = 0.0f;  q[0].u1 = 0.0f; q[0].v1 = 0.0f;  q[0].u2 = 0.0f; q[0].v2 = 0.0f;
    q[1].u0 = 1.0f; q[1].v0 = 0.0f;  q[1].u1 = 1.0f; q[1].v1 = 0.0f;  q[1].u2 = 1.0f; q[1].v2 = 0.0f;
    q[2].u0 = 1.0f; q[2].v0 = 1.0f;  q[2].u1 = 1.0f; q[2].v1 = 1.0f;  q[2].u2 = 1.0f; q[2].v2 = 1.0f;
    q[3].u0 = 0.0f; q[3].v0 = 1.0f;  q[3].u1 = 0.0f; q[3].v1 = 1.0f;  q[3].u2 = 0.0f; q[3].v2 = 1.0f;

    if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
        IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV3, q, 4, 0);
        IDirect3DDevice7_EndScene(g_lpDev7);
    }
}

/* Draw the 6 dynamic cubemap face RTT preview swatches at bottom of BL quadrant */
static void draw_dyn_cubemap_swatches(void) {
    static const float dirs[6][3] = {
        {  1.0f,  0.0f,  0.0f }, /* +X */
        { -1.0f,  0.0f,  0.0f }, /* -X */
        {  0.0f,  1.0f,  0.0f }, /* +Y */
        {  0.0f, -1.0f,  0.0f }, /* -Y */
        {  0.0f,  0.0f,  1.0f }, /* +Z */
        {  0.0f,  0.0f, -1.0f }  /* -Z */
    };
    D3DVIEWPORT7 vp = { 0, QUAD_H, QUAD_W, QUAD_H, 0.0f, 1.0f };
    tlvc_t q[4];
    int f;

    if (!g_dynCube) return;
    IDirect3DDevice7_SetViewport(g_lpDev7, &vp);
    reset_device_states(g_lpDev7);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ZENABLE, D3DZB_FALSE);
    IDirect3DDevice7_SetTexture(g_lpDev7, 0, g_dynCube);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_TEXCOORDINDEX, 0);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_MAGFILTER, D3DTFG_POINT);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_MINFILTER, D3DTFN_POINT);

    if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
        for (f = 0; f < 6; f++) {
            float x0 = 68.0f + (float)f * 32.0f;
            float y0 = (float)QUAD_H + 214.0f;
            float x1 = x0 + 24.0f;
            float y1 = y0 + 18.0f;
            int k;
            q[0].x = x0; q[0].y = y0;
            q[1].x = x1; q[1].y = y0;
            q[2].x = x1; q[2].y = y1;
            q[3].x = x0; q[3].y = y1;
            for (k = 0; k < 4; k++) {
                q[k].z = 0.5f; q[k].rhw = 1.0f; q[k].color = 0xFFFFFFFFu;
                q[k].u = dirs[f][0]; q[k].v = dirs[f][1]; q[k].w = dirs[f][2];
            }
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLVC, q, 4, 0);
        }
        IDirect3DDevice7_EndScene(g_lpDev7);
    }
}

/* Quadrant 2 (Bottom-Left 0,240,320,240): Test 5 - 6-Face Reflective Cubemap Sphere */
static void render_quad_bl(float anim_t, int include_dyn_swatches) {
    D3DVIEWPORT7 vp = { 0, QUAD_H, QUAD_W, QUAD_H, 0.0f, 1.0f };
    D3DMATRIX mW, mV, mP, mTex;

    IDirect3DDevice7_SetViewport(g_lpDev7, &vp);
    IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF0A1020u, 1.0f, 0);
    if (!g_texCubeMap) return;

    reset_device_states(g_lpDev7);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ZENABLE, D3DZB_TRUE);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ZWRITEENABLE, TRUE);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_CULLMODE, D3DCULL_CCW);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_LIGHTING, FALSE);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_NORMALIZENORMALS, TRUE);

    mat_ident(&mW);
    mat_translate(&mV, 0.0f, 0.12f, 2.85f);
    mat_persp_lh(&mP, (float)QUAD_W / (float)QUAD_H, 0.5f, 20.0f);
    mat_rot_yx(&mTex, 0.65f + anim_t, 0.48f + 0.35f * my_sinf(anim_t * 0.7f));

    IDirect3DDevice7_SetTransform(g_lpDev7, D3DTRANSFORMSTATE_WORLD, &mW);
    IDirect3DDevice7_SetTransform(g_lpDev7, D3DTRANSFORMSTATE_VIEW, &mV);
    IDirect3DDevice7_SetTransform(g_lpDev7, D3DTRANSFORMSTATE_PROJECTION, &mP);
    IDirect3DDevice7_SetTransform(g_lpDev7, D3DTRANSFORMSTATE_TEXTURE0, &mTex);

    IDirect3DDevice7_SetTexture(g_lpDev7, 0, g_texCubeMap);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_TEXCOORDINDEX,
                                          D3DTSS_TCI_CAMERASPACEREFLECTIONVECTOR);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT3);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_MAGFILTER, D3DTFG_LINEAR);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_MINFILTER, D3DTFN_LINEAR);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);

    if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
        IDirect3DDevice7_DrawIndexedPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TNL,
                                              g_sphere_v, SPHERE_VERTS,
                                              g_sphere_i, SPHERE_INDICES, 0);
        IDirect3DDevice7_EndScene(g_lpDev7);
    }

    if (include_dyn_swatches && g_dynCube) {
        draw_dyn_cubemap_swatches();
    }
}

/* Quadrant 3 (Bottom-Right 320,240,320,240): Test 6 - 2D GPU RTT + Main Z Preservation */
static void render_quad_br(float anim_t, int do_z_probe) {
    static const xyzc_t pyr[18] = {
        /* Front face: bright GOLD (255, 220, 32) */
        {  0.0f,  0.78f,  0.0f, 0xFFFFDC20u },
        {  0.72f, -0.62f, -0.72f, 0xFFFFDC20u },
        { -0.72f, -0.62f, -0.72f, 0xFFFFDC20u },
        /* Right face: bright EMERALD GREEN (40, 242, 96) */
        {  0.0f,  0.78f,  0.0f, 0xFF28F260u },
        {  0.72f, -0.62f,  0.72f, 0xFF28F260u },
        {  0.72f, -0.62f, -0.72f, 0xFF28F260u },
        /* Back face: warm AMBER-GOLD (255, 190, 24) */
        {  0.0f,  0.78f,  0.0f, 0xFFFFBE18u },
        { -0.72f, -0.62f,  0.72f, 0xFFFFBE18u },
        {  0.72f, -0.62f,  0.72f, 0xFFFFBE18u },
        /* Left face: LIME GREEN (96, 245, 56) */
        {  0.0f,  0.78f,  0.0f, 0xFF60F538u },
        { -0.72f, -0.62f, -0.72f, 0xFF60F538u },
        { -0.72f, -0.62f,  0.72f, 0xFF60F538u },
        /* Base tri 1 */
        { -0.72f, -0.62f, -0.72f, 0xFFF0C820u },
        {  0.72f, -0.62f, -0.72f, 0xFFF0C820u },
        {  0.72f, -0.62f,  0.72f, 0xFFF0C820u },
        /* Base tri 2 */
        { -0.72f, -0.62f, -0.72f, 0xFFF0C820u },
        {  0.72f, -0.62f,  0.72f, 0xFFF0C820u },
        { -0.72f, -0.62f,  0.72f, 0xFFF0C820u }
    };
    static const xyzt_t rtt_quad[4] = {
        { -0.88f,  0.88f, 0.0f, 0.0f, 0.0f },
        {  0.88f,  0.88f, 0.0f, 1.0f, 0.0f },
        {  0.88f, -0.88f, 0.0f, 1.0f, 1.0f },
        { -0.88f, -0.88f, 0.0f, 0.0f, 1.0f }
    };
    D3DVIEWPORT7 vpMain = { QUAD_W, QUAD_H, QUAD_W, QUAD_H, 0.0f, 1.0f };
    D3DVIEWPORT7 vpRtt  = { 0, 0, 256, 256, 0.0f, 1.0f };
    D3DMATRIX mW, mV, mP;
    tlv_t qBlue[4], qProbe[4];

    /* 1. Draw far blue backdrop quad at z=0.88 into main_bb using main Z */
    IDirect3DDevice7_SetRenderTarget(g_lpDev7, g_lpBack, 0);
    IDirect3DDevice7_SetViewport(g_lpDev7, &vpMain);
    reset_device_states(g_lpDev7);
    IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF0A1224u, 1.0f, 0);

    qBlue[0].x = (float)QUAD_W + 14.0f; qBlue[0].y = (float)QUAD_H + 14.0f; qBlue[0].z = 0.88f; qBlue[0].rhw = 1.0f; qBlue[0].color = 0xFF1446DCu; qBlue[0].u = 0; qBlue[0].v = 0;
    qBlue[1].x = (float)(QUAD_W*2)-14.0f; qBlue[1].y = (float)QUAD_H + 14.0f; qBlue[1].z = 0.88f; qBlue[1].rhw = 1.0f; qBlue[1].color = 0xFF1446DCu; qBlue[1].u = 1; qBlue[1].v = 0;
    qBlue[2].x = (float)(QUAD_W*2)-14.0f; qBlue[2].y = (float)(QUAD_H*2)-14.0f; qBlue[2].z = 0.88f; qBlue[2].rhw = 1.0f; qBlue[2].color = 0xFF1446DCu; qBlue[2].u = 1; qBlue[2].v = 1;
    qBlue[3].x = (float)QUAD_W + 14.0f; qBlue[3].y = (float)(QUAD_H*2)-14.0f; qBlue[3].z = 0.88f; qBlue[3].rhw = 1.0f; qBlue[3].color = 0xFF1446DCu; qBlue[3].u = 0; qBlue[3].v = 1;

    if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
        IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV, qBlue, 4, 0);
        IDirect3DDevice7_EndScene(g_lpDev7);
    }

    if (!g_rttSurf) return;

    /* 2. Switch SetRenderTarget(g_rttSurf) -> clear deep purple + draw 3D golden/green pyramid */
    if (SUCCEEDED(IDirect3DDevice7_SetRenderTarget(g_lpDev7, g_rttSurf, 0))) {
        IDirect3DDevice7_SetViewport(g_lpDev7, &vpRtt);
        reset_device_states(g_lpDev7);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ZENABLE, g_rttZBuf ? D3DZB_TRUE : D3DZB_FALSE);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ZWRITEENABLE, g_rttZBuf ? TRUE : FALSE);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);

        IDirect3DDevice7_Clear(g_lpDev7, 0, NULL,
                               D3DCLEAR_TARGET | (g_rttZBuf ? D3DCLEAR_ZBUFFER : 0u),
                               0xFF581888u, 1.0f, 0);

        mat_rot_yx(&mW, 0.42f + anim_t * 1.5f, 0.22f);
        mat_translate(&mV, 0.0f, -0.04f, 2.55f);
        mat_persp_lh(&mP, 1.0f, 0.5f, 12.0f);
        IDirect3DDevice7_SetTransform(g_lpDev7, D3DTRANSFORMSTATE_WORLD, &mW);
        IDirect3DDevice7_SetTransform(g_lpDev7, D3DTRANSFORMSTATE_VIEW, &mV);
        IDirect3DDevice7_SetTransform(g_lpDev7, D3DTRANSFORMSTATE_PROJECTION, &mP);

        if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_XYZC,
                                           (LPVOID)pyr, 18, 0);
            IDirect3DDevice7_EndScene(g_lpDev7);
        }
    }

    /* 3. Switch back SetRenderTarget(g_lpBack) WITHOUT clearing main Z! */
    IDirect3DDevice7_SetRenderTarget(g_lpDev7, g_lpBack, 0);
    IDirect3DDevice7_SetViewport(g_lpDev7, &vpMain);
    reset_device_states(g_lpDev7);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ZENABLE, D3DZB_TRUE);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ZWRITEENABLE, TRUE);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ZFUNC, D3DCMP_LESSEQUAL);

    if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
        /* Optional Z-preservation probe: deeper RED quad at z=0.95 behind blue quad (z=0.88)!
         * Must be rejected by preserved main Z-buffer! */
        if (do_z_probe) {
            qProbe[0].x = (float)QUAD_W + 22.0f; qProbe[0].y = (float)QUAD_H + 22.0f; qProbe[0].z = 0.95f; qProbe[0].rhw = 1.0f; qProbe[0].color = 0xFFFF2020u; qProbe[0].u = 0; qProbe[0].v = 0;
            qProbe[1].x = (float)QUAD_W + 62.0f; qProbe[1].y = (float)QUAD_H + 22.0f; qProbe[1].z = 0.95f; qProbe[1].rhw = 1.0f; qProbe[1].color = 0xFFFF2020u; qProbe[1].u = 1; qProbe[1].v = 0;
            qProbe[2].x = (float)QUAD_W + 62.0f; qProbe[2].y = (float)QUAD_H + 62.0f; qProbe[2].z = 0.95f; qProbe[2].rhw = 1.0f; qProbe[2].color = 0xFFFF2020u; qProbe[2].u = 1; qProbe[2].v = 1;
            qProbe[3].x = (float)QUAD_W + 22.0f; qProbe[3].y = (float)QUAD_H + 62.0f; qProbe[3].z = 0.95f; qProbe[3].rhw = 1.0f; qProbe[3].color = 0xFFFF2020u; qProbe[3].u = 0; qProbe[3].v = 1;
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV, qProbe, 4, 0);
        }

        /* Bind g_rttSurf as Stage 0 texture and draw onto a spinning 3D quad (z_ndc ~ 0.48..0.73 < 0.88!) */
        IDirect3DDevice7_SetTexture(g_lpDev7, 0, g_rttSurf);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_TEXCOORDINDEX, 0);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_MAGFILTER, D3DTFG_LINEAR);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_MINFILTER, D3DTFN_LINEAR);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);

        mat_rot_yx(&mW, (anim_t == 0.0f) ? 0.0f : (my_sinf(anim_t * 0.9f) * 0.55f),
                        (anim_t == 0.0f) ? 0.0f : (my_cosf(anim_t * 0.6f) * 0.25f));
        mat_translate(&mV, 0.0f, 0.0f, 2.75f);
        mat_persp_lh(&mP, (float)QUAD_W / (float)QUAD_H, 1.2f, 12.0f);
        IDirect3DDevice7_SetTransform(g_lpDev7, D3DTRANSFORMSTATE_WORLD, &mW);
        IDirect3DDevice7_SetTransform(g_lpDev7, D3DTRANSFORMSTATE_VIEW, &mV);
        IDirect3DDevice7_SetTransform(g_lpDev7, D3DTRANSFORMSTATE_PROJECTION, &mP);

        IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_XYZT,
                                       (LPVOID)rtt_quad, 4, 0);
        IDirect3DDevice7_EndScene(g_lpDev7);
    }
    IDirect3DDevice7_SetTexture(g_lpDev7, 0, NULL);
}

static void render_quadrant_dividers(void) {
    D3DVIEWPORT7 vp = { 0, 0, VP_W, VP_H, 0.0f, 1.0f };
    tlv_t lines[4];
    int i;

    IDirect3DDevice7_SetViewport(g_lpDev7, &vp);
    reset_device_states(g_lpDev7);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ZENABLE, D3DZB_FALSE);

    lines[0].x = (float)QUAD_W; lines[0].y = 0.0f;
    lines[1].x = (float)QUAD_W; lines[1].y = (float)VP_H;
    lines[2].x = 0.0f;          lines[2].y = (float)QUAD_H;
    lines[3].x = (float)VP_W;   lines[3].y = (float)QUAD_H;
    for (i = 0; i < 4; i++) {
        lines[i].z = 0.1f; lines[i].rhw = 1.0f; lines[i].color = 0xFF6088C8u; lines[i].u = 0; lines[i].v = 0;
    }

    if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
        IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_LINELIST, FVF_TLV, lines, 4, 0);
        IDirect3DDevice7_EndScene(g_lpDev7);
    }
}

/* ============================================================================
 * 8 Automated & Pixel-Verified Track B Tests
 * ============================================================================ */

static void run_test1_caps(void) {
    char det[64], logd[128];
    int ok_stg  = (g_d3d_caps.wMaxTextureBlendStages >= 4);
    int ok_sim  = (g_d3d_caps.wMaxSimultaneousTextures >= 4);
    int ok_b1   = ((g_d3d_caps.dwTextureOpCaps & D3DTEXOPCAPS_BUMPENVMAP) != 0);
    int ok_b2   = ((g_d3d_caps.dwTextureOpCaps & D3DTEXOPCAPS_BUMPENVMAPLUMINANCE) != 0);
    int ok_cube = ((g_d3d_caps.dpcTriCaps.dwTextureCaps & D3DPTEXTURECAPS_CUBEMAP) != 0);
    int ok = ok_stg && ok_sim && ok_b1 && ok_b2 && ok_cube &&
             g_has_v8u8 && g_has_l6v5u5 && g_has_x8l8v8u8;

    scpy(det, "Stg:", sizeof(det)); scat_u32(det, g_d3d_caps.wMaxTextureBlendStages, sizeof(det));
    scat(det, "/", sizeof(det));    scat_u32(det, g_d3d_caps.wMaxSimultaneousTextures, sizeof(det));
    scat(det, " Bmp:", sizeof(det)); scat_u32(det, (uint32_t)(g_has_v8u8 + g_has_l6v5u5 + g_has_x8l8v8u8), sizeof(det));
    scat(det, "/3 Cube:", sizeof(det)); scat(det, ok_cube ? "Y" : "N", sizeof(det));

    scpy(logd, "BlendStages=", sizeof(logd)); scat_u32(logd, g_d3d_caps.wMaxTextureBlendStages, sizeof(logd));
    scat(logd, " SimTex=", sizeof(logd));     scat_u32(logd, g_d3d_caps.wMaxSimultaneousTextures, sizeof(logd));
    scat(logd, " BumpOp=", sizeof(logd));     scat_u32(logd, (uint32_t)(ok_b1 + ok_b2), sizeof(logd));
    scat(logd, "/2 Cube=", sizeof(logd));     scat_u32(logd, (uint32_t)ok_cube, sizeof(logd));
    scat(logd, " V8/L6/X8=", sizeof(logd));   scat_u32(logd, (uint32_t)g_has_v8u8, sizeof(logd));
    scat(logd, "/", sizeof(logd));            scat_u32(logd, (uint32_t)g_has_l6v5u5, sizeof(logd));
    scat(logd, "/", sizeof(logd));            scat_u32(logd, (uint32_t)g_has_x8l8v8u8, sizeof(logd));

    set_test(0, "1. Caps & Tex Formats", "1.Caps/Fmts", ok, det, logd);
}

static void run_test2_multitex4(void) {
    /* 5 analytical sample points isolating EVERY one of the 4 stages */
    static const uint32_t pts[5][2] = {
        {  2u,  2u }, /* P0: bright checker, low warm, bright stripe, no highlight */
        {  4u,  4u }, /* P1: bright checker, low warm, DIM stripe (proves Stage 2!) */
        { 10u,  2u }, /* P2: DARK checker, low warm, dim stripe (proves Stage 0!) */
        { 58u,  2u }, /* P3: dark checker, HIGH warm, dim stripe (proves Stage 1!) */
        { 34u, 26u }  /* P4: dark checker, mid warm, dim stripe, CENTER highlight (proves Stage 3!) */
    };
    DWORD dwPasses = 0;
    HRESULT hrVal;
    DDSURFACEDESC2 ld;
    uint32_t got[5] = { 0, 0, 0, 0, 0 };
    uint32_t err = 0;
    int i, ok_tex = (g_tex4s[0] && g_tex4s[1] && g_tex4s[2] && g_tex4s[3]);
    int ok_val = 0, ok_var = 0;
    char det[64], logd[128];

    if (!ok_tex) {
        set_test(1, "2. 4-Stage MultiTex (TL)", "2.4-Stage", 0, "Texture create failed", "CreateSurface failed for 4-stage textures");
        return;
    }

    setup_4stage_tss(0);
    hrVal = IDirect3DDevice7_ValidateDevice(g_lpDev7, &dwPasses);
    ok_val = (hrVal == D3D_OK && dwPasses == 1u);

    render_quad_tl(0.0f, 0);

    zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
    if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
        for (i = 0; i < 5; i++) {
            uint32_t tx = pts[i][0], ty = pts[i][1];
            uint32_t sx = (tx * (uint32_t)QUAD_W + (uint32_t)(QUAD_W / 2)) / 64u;
            uint32_t sy = (ty * (uint32_t)QUAD_H + (uint32_t)(QUAD_H / 2)) / 64u;
            uint32_t er, eg, eb;
            got[i] = read_pixel_rgb(&ld, sx, sy);
            eval_4stage_texel(tx, ty, &er, &eg, &eb);
            if (!color_near(got[i], er, eg, eb, 18)) err++;
        }
        IDirectDrawSurface7_Unlock(g_lpBack, NULL);

        /* Verify all 4 stage-isolation deltas are distinct and non-black */
        {
            int r0 = (int)((got[0] >> 16) & 0xFFu);
            int r1 = (int)((got[1] >> 16) & 0xFFu);
            int r2 = (int)((got[2] >> 16) & 0xFFu);
            int r3 = (int)((got[3] >> 16) & 0xFFu);
            int g4 = (int)((got[4] >>  8) & 0xFFu);
            ok_var = (r0 > r1 + 50) && (r1 > r2 + 30) && (r3 > r2 + 20) && (g4 > 110);
        }
    } else {
        err = 5u;
    }

    scpy(det, ok_val ? "Val:1p " : "Val:NO ", sizeof(det));
    scat(det, "px:", sizeof(det)); scat_u32(det, 5u - err, sizeof(det));
    scat(det, "/5 var:", sizeof(det)); scat(det, ok_var ? "OK" : "NO", sizeof(det));

    scpy(logd, "Validate=", sizeof(logd)); scat_hex(logd, (uint32_t)hrVal, sizeof(logd));
    scat(logd, " passes=", sizeof(logd));   scat_u32(logd, dwPasses, sizeof(logd));
    scat(logd, " match=", sizeof(logd));    scat_u32(logd, 5u - err, sizeof(logd));
    scat(logd, "/5 P0=", sizeof(logd));     scat_hex(logd, got[0], sizeof(logd));
    scat(logd, " P4=", sizeof(logd));       scat_hex(logd, got[4], sizeof(logd));

    set_test(1, "2. 4-Stage MultiTex (TL)", "2.4-Stage", (ok_val && err == 0 && ok_var), det, logd);
}

static void run_test3_emboss3(void) {
    DWORD dwPasses = 0;
    HRESULT hrVal;
    int ok;
    char det[64], logd[128];

    reset_device_states(g_lpDev7);
    IDirect3DDevice7_SetTexture(g_lpDev7, 0, g_tex4s[0]);
    IDirect3DDevice7_SetTexture(g_lpDev7, 1, g_tex4s[1]);
    IDirect3DDevice7_SetTexture(g_lpDev7, 2, g_tex4s[2]);

    /* Stage 0: SELECTARG1(TEXTURE) */
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);

    /* Stage 1: ADDSIGNED(TEXTURE | COMPLEMENT, CURRENT) */
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLOROP, D3DTOP_ADDSIGNED);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLORARG1, D3DTA_TEXTURE | D3DTA_COMPLEMENT);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLORARG2, D3DTA_CURRENT);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_ALPHAARG2, D3DTA_CURRENT);

    /* Stage 2: MODULATE2X(TEXTURE, CURRENT) */
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_COLOROP, D3DTOP_MODULATE2X);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_COLORARG2, D3DTA_CURRENT);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_ALPHAARG2, D3DTA_CURRENT);

    /* Stage 3: DISABLE */
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 3, D3DTSS_COLOROP, D3DTOP_DISABLE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 3, D3DTSS_ALPHAOP, D3DTOP_DISABLE);

    hrVal = IDirect3DDevice7_ValidateDevice(g_lpDev7, &dwPasses);
    ok = (hrVal == D3D_OK && dwPasses == 1u);

    scpy(det, ok ? "S_OK (1 pass)" : "FAIL ", sizeof(det));
    if (!ok) scat_hex(det, (uint32_t)hrVal, sizeof(det));

    scpy(logd, "hr=", sizeof(logd)); scat_hex(logd, (uint32_t)hrVal, sizeof(logd));
    scat(logd, " dwNumPasses=", sizeof(logd)); scat_u32(logd, dwPasses, sizeof(logd));

    set_test(2, "3. 3-Stage 1-Pass Emboss", "3.Emboss3", ok, det, logd);
}

static void run_test4_embm(void) {
    /* Flat left-half check points in unperturbed envmap bands:
     * (8,4)=Sky-cyan(20,150,210), (8,16)=Gold(210,180,20), (8,40)=Emerald(20,175,95) + Base(24,28,36) */
    static const uint32_t flat_pts[3][2] = {
        { 8u,  4u },
        { 8u, 16u },
        { 8u, 40u }
    };
    DWORD dwP = 0;
    HRESULT hrV8 = E_FAIL, hrL6 = E_FAIL, hrX8 = E_FAIL;
    HRESULT hrBadTex = S_OK, hrBadLast = S_OK;
    int val_ok = 0, rej_ok = 0;
    uint32_t flat_ok = 0, rip_hits = 0, lum_hits = 0;
    DDSURFACEDESC2 ld;
    char det[64], logd[128];

    if (!g_texEmbBase || !g_texEnvMap || !g_texBumpV8 || !g_texBumpL6 || !g_texBumpX8) {
        scpy(det, "TexFail V8/L6/X8=", sizeof(det));
        scat_u32(det, (uint32_t)(g_texBumpV8 != NULL), sizeof(det));
        scat(det, "/", sizeof(det));
        scat_u32(det, (uint32_t)(g_texBumpL6 != NULL), sizeof(det));
        scat(det, "/", sizeof(det));
        scat_u32(det, (uint32_t)(g_texBumpX8 != NULL), sizeof(det));
        set_test(3, "4. EMBM V8/L6/X8 (TR)", "4.EMBM", 0, det, det);
        return;
    }

    /* Valid 1: 2-stage BUMPENVMAP (V8U8 -> env map) */
    reset_device_states(g_lpDev7);
    IDirect3DDevice7_SetTexture(g_lpDev7, 0, g_texBumpV8);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_BUMPENVMAP);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_BUMPENVMAT00, f2dw(0.20f));
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_BUMPENVMAT11, f2dw(0.20f));
    IDirect3DDevice7_SetTexture(g_lpDev7, 1, g_texEnvMap);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_COLOROP, D3DTOP_DISABLE);
    hrV8 = IDirect3DDevice7_ValidateDevice(g_lpDev7, &dwP);
    if (hrV8 == D3D_OK && dwP == 1u) val_ok++;

    /* Valid 2: 3-stage BUMPENVMAPLUMINANCE (base -> L6V5U5 -> env map) */
    setup_embm_3stage_tss(g_texBumpL6, 0.0f);
    dwP = 0;
    hrL6 = IDirect3DDevice7_ValidateDevice(g_lpDev7, &dwP);
    if (hrL6 == D3D_OK && dwP == 1u) val_ok++;

    /* Valid 3: 3-stage BUMPENVMAPLUMINANCE (base -> X8L8V8U8 -> env map) */
    setup_embm_3stage_tss(g_texBumpX8, 0.0f);
    dwP = 0;
    hrX8 = IDirect3DDevice7_ValidateDevice(g_lpDev7, &dwP);
    if (hrX8 == D3D_OK && dwP == 1u) val_ok++;

    /* Invalid 1: BUMPENVMAP with non-bump ARGB8888 texture -> MUST REJECT */
    reset_device_states(g_lpDev7);
    IDirect3DDevice7_SetTexture(g_lpDev7, 0, g_tex4s[0]);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_BUMPENVMAP);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    IDirect3DDevice7_SetTexture(g_lpDev7, 1, g_texEnvMap);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_COLOROP, D3DTOP_DISABLE);
    dwP = 0;
    hrBadTex = IDirect3DDevice7_ValidateDevice(g_lpDev7, &dwP);
    if (FAILED(hrBadTex)) rej_ok++;

    /* Invalid 2: BUMPENVMAP at last stage (Stage 3, Stage 4 DISABLE) -> MUST REJECT */
    reset_device_states(g_lpDev7);
    IDirect3DDevice7_SetTexture(g_lpDev7, 0, g_tex4s[0]);
    IDirect3DDevice7_SetTexture(g_lpDev7, 1, g_tex4s[1]);
    IDirect3DDevice7_SetTexture(g_lpDev7, 2, g_tex4s[2]);
    IDirect3DDevice7_SetTexture(g_lpDev7, 3, g_texBumpV8);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLOROP, D3DTOP_MODULATE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 2, D3DTSS_COLOROP, D3DTOP_ADD);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 3, D3DTSS_COLOROP, D3DTOP_BUMPENVMAP);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 4, D3DTSS_COLOROP, D3DTOP_DISABLE);
    dwP = 0;
    hrBadLast = IDirect3DDevice7_ValidateDevice(g_lpDev7, &dwP);
    if (FAILED(hrBadLast)) rej_ok++;

    /* Render 3-stage X8L8V8U8 quad into Top-Right quadrant (left=flat, right=rippled) */
    render_quad_tr(0.0f);

    /* Pixel readback verification */
    zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
    if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
        int i;
        uint32_t sx, sy;

        /* 1. Left half: zero flat-surface drift check */
        for (i = 0; i < 3; i++) {
            uint32_t tx = flat_pts[i][0], ty = flat_pts[i][1];
            uint32_t px_x = (uint32_t)QUAD_W + (tx * (uint32_t)QUAD_W + (uint32_t)(QUAD_W / 2)) / 64u;
            uint32_t px_y = (ty * (uint32_t)QUAD_H + (uint32_t)(QUAD_H / 2)) / 64u;
            uint32_t got  = read_pixel_rgb(&ld, px_x, px_y);
            uint32_t env  = eval_envmap_rgb(tx, ty);
            uint32_t er = 24u + ((env >> 16) & 0xFFu); if (er > 255u) er = 255u;
            uint32_t eg = 28u + ((env >>  8) & 0xFFu); if (eg > 255u) eg = 255u;
            uint32_t eb = 36u + ( env        & 0xFFu); if (eb > 255u) eb = 255u;
            if (color_near(got, er, eg, eb, 20)) flat_ok++;
        }

        /* 2. Right half: scan interior grid for UV perturbation & luminance dimming */
        for (sy = 12u; sy < (uint32_t)(QUAD_H - 12); sy += 4u) {
            uint32_t ty = (sy * 64u) / (uint32_t)QUAD_H;
            for (sx = (uint32_t)QUAD_W + 172u; sx < (uint32_t)(QUAD_W * 2 - 12); sx += 4u) {
                uint32_t tx = ((sx - (uint32_t)QUAD_W) * 64u) / (uint32_t)QUAD_W;
                uint32_t got = read_pixel_rgb(&ld, sx, sy);
                uint32_t gr = (got >> 16) & 0xFFu;
                uint32_t gg = (got >>  8) & 0xFFu;
                uint32_t gb =  got        & 0xFFu;
                uint32_t unp_r = (eval_envmap_rgb(tx, ty) >> 16) & 0xFFu;

                /* Unperturbed sky-cyan/emerald has EnvR=20 -> max BaseR+EnvR*L = 44;
                 * gotR >= 95 proves UV (du,dv) shifted sample into gold/magenta/coral band! */
                if (unp_r <= 25u && gr >= 95u) rip_hits++;

                /* Every envmap texel has R+G+B >= 290 -> Base+Env(L=1) >= 378;
                 * sum <= 265 proves luminance modulation L' < 0.6 attenuated env sample! */
                if ((gr + gg + gb) <= 265u) lum_hits++;
            }
        }
        IDirectDrawSurface7_Unlock(g_lpBack, NULL);
    }

    {
        int ok = (val_ok == 3 && rej_ok == 2 && flat_ok == 3u && rip_hits >= 15u && lum_hits >= 25u);
        scpy(det, "V:", sizeof(det));    scat_u32(det, (uint32_t)val_ok, sizeof(det));
        scat(det, "/3 R:", sizeof(det)); scat_u32(det, (uint32_t)rej_ok, sizeof(det));
        scat(det, "/2 F:", sizeof(det)); scat_u32(det, flat_ok, sizeof(det));
        scat(det, "/3 P/L:", sizeof(det)); scat_u32(det, rip_hits, sizeof(det));
        scat(det, "/", sizeof(det));     scat_u32(det, lum_hits, sizeof(det));

        scpy(logd, "Val(V8/L6/X8)=", sizeof(logd)); scat_u32(logd, (uint32_t)val_ok, sizeof(logd));
        scat(logd, "/3 Rej=", sizeof(logd));        scat_u32(logd, (uint32_t)rej_ok, sizeof(logd));
        scat(logd, "/2 FlatZeroDrift=", sizeof(logd)); scat_u32(logd, flat_ok, sizeof(logd));
        scat(logd, "/3 UVPerturbHits=", sizeof(logd)); scat_u32(logd, rip_hits, sizeof(logd));
        scat(logd, " LumModHits=", sizeof(logd));      scat_u32(logd, lum_hits, sizeof(logd));

        set_test(3, "4. EMBM V8/L6/X8 (TR)", "4.EMBM", ok, det, logd);
    }
}

static void run_test5_cubemap(void) {
    DDSURFACEDESC2 ld;
    uint32_t bucket[6] = { 0, 0, 0, 0, 0, 0 };
    uint32_t non_bg = 0, distinct = 0;
    int i, ok;
    char det[64], logd[128];

    if (!g_texCubeMap || g_cube_faces_ok != 6) {
        scpy(det, "Cube create faces=", sizeof(det));
        scat_u32(det, (uint32_t)g_cube_faces_ok, sizeof(det));
        set_test(4, "5. 6-Face Cubemap (BL)", "5.Cubemap", 0, det, det);
        return;
    }

    render_quad_bl(0.0f, 0);

    zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
    if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
        uint32_t x, y;
        /* Scan sphere region centered near (160, 348) inside BL quadrant */
        for (y = (uint32_t)QUAD_H + 28u; y < (uint32_t)QUAD_H + 196u; y += 3u) {
            for (x = 76u; x < 244u; x += 3u) {
                uint32_t px = read_pixel_rgb(&ld, x, y);
                uint32_t r = (px >> 16) & 0xFFu;
                uint32_t g = (px >>  8) & 0xFFu;
                uint32_t b =  px        & 0xFFu;
                if (color_near(px, 10, 16, 32, 16)) continue; /* dark background */
                non_bg++;
                if      (r > 160u && g <  90u && b <  90u) bucket[0]++; /* +X Red */
                else if (r <  90u && g > 160u && b > 160u) bucket[1]++; /* -X Cyan */
                else if (r <  90u && g > 160u && b < 110u) bucket[2]++; /* +Y Green */
                else if (r > 160u && g <  90u && b > 150u) bucket[3]++; /* -Y Magenta */
                else if (r < 100u && g < 140u && b > 170u) bucket[4]++; /* +Z Blue */
                else if (r > 170u && g > 160u && b <  90u) bucket[5]++; /* -Z Yellow */
            }
        }
        IDirectDrawSurface7_Unlock(g_lpBack, NULL);
    }

    for (i = 0; i < 6; i++) {
        if (bucket[i] >= 10u) distinct++;
    }
    ok = (g_cube_faces_ok == 6 && distinct >= 4u && non_bg >= 200u);

    scpy(det, "Faces:6/6 Seen:", sizeof(det)); scat_u32(det, distinct, sizeof(det));
    scat(det, "/6 px:", sizeof(det));          scat_u32(det, non_bg, sizeof(det));

    scpy(logd, "Created=6/6 SphereFaceColors=", sizeof(logd)); scat_u32(logd, distinct, sizeof(logd));
    scat(logd, "/6 NonBgPx=", sizeof(logd));                   scat_u32(logd, non_bg, sizeof(logd));
    scat(logd, " R/C/G/M/B/Y=", sizeof(logd));
    for (i = 0; i < 6; i++) {
        if (i) scat(logd, "/", sizeof(logd));
        scat_u32(logd, bucket[i], sizeof(logd));
    }

    set_test(4, "5. 6-Face Cubemap (BL)", "5.Cubemap", ok, det, logd);
}

static void run_test6_rtt(void) {
    DDSURFACEDESC2 ld;
    uint32_t purple_hits = 0, fg_hits = 0;
    uint32_t z_px = 0;
    int main_z_ok = 0, ok;
    char det[64], logd[128];

    if (!g_rttSurf) {
        set_test(5, "6. GPU RTT + Main Z (BR)", "6.GPU RTT", 0, "RTT CreateSurface failed", "CreateSurface failed for 256x256 RTT");
        return;
    }

    render_quad_br(0.0f, 1);

    zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
    if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
        uint32_t x, y;
        /* 1. Verify main Z-buffer survived RTT switch: probe area (360, 280) MUST remain blue (20,70,220), NOT red! */
        z_px = read_pixel_rgb(&ld, (uint32_t)QUAD_W + 42u, (uint32_t)QUAD_H + 42u);
        main_z_ok = color_near(z_px, 20, 70, 220, 24);

        /* 2. Scan central spinning RTT quad region for BOTH purple RTT bg AND golden/green RTT fg */
        for (y = (uint32_t)QUAD_H + 44u; y < (uint32_t)QUAD_H + 196u; y += 3u) {
            for (x = (uint32_t)QUAD_W + 84u; x < (uint32_t)QUAD_W + 236u; x += 3u) {
                uint32_t px = read_pixel_rgb(&ld, x, y);
                uint32_t r = (px >> 16) & 0xFFu;
                uint32_t g = (px >>  8) & 0xFFu;
                uint32_t b =  px        & 0xFFu;
                if (color_near(px, 88, 24, 136, 26)) {
                    purple_hits++;
                } else if ((r > 180u && g > 145u && b < 105u) ||
                           (g > 165u && r < 145u && b < 135u)) {
                    fg_hits++;
                }
            }
        }
        IDirectDrawSurface7_Unlock(g_lpBack, NULL);
    }

    ok = (main_z_ok && purple_hits >= 40u && fg_hits >= 40u);

    scpy(det, "Z:", sizeof(det));    scat(det, main_z_ok ? "OK" : "NO", sizeof(det));
    scat(det, " Bg:", sizeof(det));  scat_u32(det, purple_hits, sizeof(det));
    scat(det, " Fg:", sizeof(det));  scat_u32(det, fg_hits, sizeof(det));

    scpy(logd, "MainZ=", sizeof(logd));    scat(logd, main_z_ok ? "OK" : "FAIL", sizeof(logd));
    scat(logd, " ZPx=", sizeof(logd));     scat_hex(logd, z_px, sizeof(logd));
    scat(logd, " RttPurp=", sizeof(logd)); scat_u32(logd, purple_hits, sizeof(logd));
    scat(logd, " RttGoldGrn=", sizeof(logd)); scat_u32(logd, fg_hits, sizeof(logd));

    set_test(5, "6. GPU RTT + Main Z (BR)", "6.GPU RTT", ok, det, logd);
}

static void run_test7_rtt_lock(void) {
    static const uint32_t corners[4][2] = {
        {  12u,  12u }, { 244u,  12u },
        {  12u, 244u }, { 244u, 244u }
    };
    DDSURFACEDESC2 ld;
    uint32_t corner_ok = 0, fg_hits = 0;
    uint32_t px_corner = 0, px_center = 0;
    int lock_ok = 0, ok;
    char det[64], logd[128];

    if (!g_rttSurf) {
        set_test(6, "7. RTT Lazy Lock() CPU", "7.RTT Lock", 0, "No RTT surface", "g_rttSurf is NULL");
        return;
    }

    /* Immediately Lock() g_rttSurf on CPU after Test 6 GPU rendering! */
    IDirect3DDevice7_SetTexture(g_lpDev7, 0, NULL);
    zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
    if (SUCCEEDED(IDirectDrawSurface7_Lock(g_rttSurf, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
        int i;
        uint32_t x, y;
        lock_ok = 1;
        for (i = 0; i < 4; i++) {
            uint32_t px = read_pixel_rgb(&ld, corners[i][0], corners[i][1]);
            if (i == 0) px_corner = px;
            if (color_near(px, 88, 24, 136, 22)) corner_ok++;
        }
        px_center = read_pixel_rgb(&ld, 128u, 128u);
        for (y = 96u; y <= 160u; y += 8u) {
            for (x = 96u; x <= 160u; x += 8u) {
                uint32_t px = read_pixel_rgb(&ld, x, y);
                uint32_t r = (px >> 16) & 0xFFu;
                uint32_t g = (px >>  8) & 0xFFu;
                uint32_t b =  px        & 0xFFu;
                if ((r > 180u && g > 145u && b < 105u) ||
                    (g > 165u && r < 145u && b < 135u)) {
                    fg_hits++;
                }
            }
        }
        IDirectDrawSurface7_Unlock(g_rttSurf, NULL);
    }

    ok = (lock_ok && corner_ok == 4u && fg_hits >= 15u);

    scpy(det, "Crn:", sizeof(det)); scat_u32(det, corner_ok, sizeof(det));
    scat(det, "/4 Cfg:", sizeof(det)); scat_u32(det, fg_hits, sizeof(det));

    scpy(logd, "Lock=", sizeof(logd));    scat(logd, lock_ok ? "OK" : "FAIL", sizeof(logd));
    scat(logd, " Corners=", sizeof(logd)); scat_u32(logd, corner_ok, sizeof(logd));
    scat(logd, "/4 CtrFG=", sizeof(logd)); scat_u32(logd, fg_hits, sizeof(logd));
    scat(logd, " C0=", sizeof(logd));     scat_hex(logd, px_corner, sizeof(logd));
    scat(logd, " Mid=", sizeof(logd));    scat_hex(logd, px_center, sizeof(logd));

    set_test(6, "7. RTT Lazy Lock() CPU", "7.RTT Lock", ok, det, logd);
}

static void run_test8_dyn_cubemap(void) {
    D3DVIEWPORT7 vpFace = { 0, 0, 64, 64, 0.0f, 1.0f };
    DDSURFACEDESC2 ld;
    uint32_t rt_ok = 0, sample_ok = 0, lock_ok = 0;
    uint32_t px_px = 0, px_nx = 0, lk_px = 0, lk_nx = 0;
    int f, ok;
    char det[64], logd[128];

    if (!g_dynCube || g_dyn_faces_ok != 6) {
        scpy(det, "Create faces=", sizeof(det)); scat_u32(det, (uint32_t)g_dyn_faces_ok, sizeof(det));
        set_test(7, "8. Dynamic Cubemap RTT", "8.DynCube", 0, det, det);
        return;
    }

    /* Render a distinct solid color into each of the 6 faces via SetRenderTarget + Clear */
    for (f = 0; f < 6; f++) {
        if (g_dynFace[f] && SUCCEEDED(IDirect3DDevice7_SetRenderTarget(g_lpDev7, g_dynFace[f], 0))) {
            IDirect3DDevice7_SetViewport(g_lpDev7, &vpFace);
            if (SUCCEEDED(IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET, g_dyn_face_cols[f], 1.0f, 0))) {
                rt_ok++;
            }
        }
    }

    /* Switch back to main backbuffer and sample all 6 faces onto preview swatches */
    IDirect3DDevice7_SetRenderTarget(g_lpDev7, g_lpBack, 0);
    draw_dyn_cubemap_swatches();
    IDirect3DDevice7_SetTexture(g_lpDev7, 0, NULL);

    /* Verify sampled pixels on main backbuffer for all 6 faces (+X, -X, +Y, -Y, +Z, -Z) */
    zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
    if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
        for (f = 0; f < 6; f++) {
            uint32_t sx = 80u + (uint32_t)f * 32u;
            uint32_t sy = (uint32_t)QUAD_H + 223u;
            uint32_t got = read_pixel_rgb(&ld, sx, sy);
            DWORD want = g_dyn_face_cols[f];
            if (f == 0) px_px = got;
            if (f == 1) px_nx = got;
            if (color_near(got, (want >> 16) & 0xFFu, (want >> 8) & 0xFFu, want & 0xFFu, 22)) {
                sample_ok++;
            }
        }
        IDirectDrawSurface7_Unlock(g_lpBack, NULL);
    }

    /* Also check CPU Lock() readback on face +X (0) and face -X (1) */
    for (f = 0; f < 2; f++) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (g_dynFace[f] && SUCCEEDED(IDirectDrawSurface7_Lock(g_dynFace[f], NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
            uint32_t got = read_pixel_rgb(&ld, 32u, 32u);
            DWORD want = g_dyn_face_cols[f];
            if (f == 0) lk_px = got;
            if (f == 1) lk_nx = got;
            if (color_near(got, (want >> 16) & 0xFFu, (want >> 8) & 0xFFu, want & 0xFFu, 22)) {
                lock_ok++;
            }
            IDirectDrawSurface7_Unlock(g_dynFace[f], NULL);
        }
    }

    ok = (rt_ok == 6u && sample_ok == 6u && lock_ok == 2u && px_px != px_nx);

    scpy(det, "RT:", sizeof(det));    scat_u32(det, rt_ok, sizeof(det));
    scat(det, "/6 Sm:", sizeof(det)); scat_u32(det, sample_ok, sizeof(det));
    scat(det, "/6 Lk:", sizeof(det)); scat_u32(det, lock_ok, sizeof(det));
    scat(det, "/2", sizeof(det));

    scpy(logd, "RT=", sizeof(logd));       scat_u32(logd, rt_ok, sizeof(logd));
    scat(logd, "/6 Sample=", sizeof(logd)); scat_u32(logd, sample_ok, sizeof(logd));
    scat(logd, "/6 Lock=", sizeof(logd));  scat_u32(logd, lock_ok, sizeof(logd));
    scat(logd, "/2 +X=", sizeof(logd));    scat_hex(logd, px_px, sizeof(logd));
    scat(logd, " -X=", sizeof(logd));      scat_hex(logd, px_nx, sizeof(logd));
    scat(logd, " Lk+X=", sizeof(logd));    scat_hex(logd, lk_px, sizeof(logd));
    scat(logd, " Lk-X=", sizeof(logd));    scat_hex(logd, lk_nx, sizeof(logd));

    set_test(7, "8. Dynamic Cubemap RTT", "8.DynCube", ok, det, logd);
}

/* ============================================================================
 * Master Initialization, Test Runner, Live Showcase & Report Writer
 * ============================================================================ */
static void init_and_run_all_tests(HWND hwnd) {
    HRESULT hr;
    DDSURFACEDESC2 ddsd;
    int i;

    g_hDDraw = LoadLibraryA("DDRAW.DLL");
    if (g_hDDraw) {
        g_pDDCreateEx = (PFN_DDCREATEEX)GetProcAddress(g_hDDraw, "DirectDrawCreateEx");
    }
    if (!g_pDDCreateEx ||
        FAILED(g_pDDCreateEx(NULL, (LPVOID *)&g_lpDD7, &MY_IID_IDirectDraw7, NULL))) {
        for (i = 0; i < NUM_TESTS; i++) {
            set_test(i, "DirectDrawCreateEx Failed", "InitErr", 0, "DDRAW7 unavailable", "DDRAW7 unavailable");
        }
        g_tests_done = 1;
        return;
    }

    IDirectDraw7_SetCooperativeLevel(g_lpDD7, hwnd, DDSCL_NORMAL);

    zmem(&ddsd, sizeof(ddsd));
    ddsd.dwSize  = sizeof(ddsd);
    ddsd.dwFlags = DDSD_CAPS;
    ddsd.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE;
    if (SUCCEEDED(IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &g_lpPrimary, NULL))) {
        if (SUCCEEDED(IDirectDraw7_CreateClipper(g_lpDD7, 0, &g_lpClipper, NULL))) {
            IDirectDrawClipper_SetHWnd(g_lpClipper, 0, hwnd);
            IDirectDrawSurface7_SetClipper(g_lpPrimary, g_lpClipper);
        }
    }

    hr = IDirectDraw7_QueryInterface(g_lpDD7, &MY_IID_IDirect3D7, (LPVOID *)&g_lpD3D7);
    if (FAILED(hr) || !g_lpD3D7) {
        for (i = 0; i < NUM_TESTS; i++) {
            set_test(i, "IDirect3D7 Query Failed", "InitErr", 0, "No D3D7", "IDirect3D7 QueryInterface failed");
        }
        g_tests_done = 1;
        return;
    }

    g_have_zfmt = 0;
    IDirect3D7_EnumZBufferFormats(g_lpD3D7, &MY_IID_IDirect3DTnLHalDevice, enum_z_cb, NULL);
    if (!g_have_zfmt) {
        IDirect3D7_EnumZBufferFormats(g_lpD3D7, &MY_IID_IDirect3DHALDevice, enum_z_cb, NULL);
    }

    /* Main 640x480 3D backbuffer + Z-buffer */
    zmem(&ddsd, sizeof(ddsd));
    ddsd.dwSize  = sizeof(ddsd);
    ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
    ddsd.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_3DDEVICE | DDSCAPS_VIDEOMEMORY;
    ddsd.dwWidth  = VP_W;
    ddsd.dwHeight = VP_H;
    hr = IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &g_lpBack, NULL);

    if (SUCCEEDED(hr) && g_lpBack) {
        zmem(&g_pfBack, sizeof(g_pfBack));
        g_pfBack.dwSize = sizeof(g_pfBack);
        IDirectDrawSurface7_GetPixelFormat(g_lpBack, &g_pfBack);

        if (g_have_zfmt) {
            zmem(&ddsd, sizeof(ddsd));
            ddsd.dwSize  = sizeof(ddsd);
            ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
            ddsd.ddsCaps.dwCaps = DDSCAPS_ZBUFFER | DDSCAPS_VIDEOMEMORY;
            ddsd.dwWidth  = VP_W;
            ddsd.dwHeight = VP_H;
            mcpy(&ddsd.ddpfPixelFormat, &g_best_zfmt, sizeof(DDPIXELFORMAT));
            if (SUCCEEDED(IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &g_lpZBuf, NULL)) && g_lpZBuf) {
                IDirectDrawSurface7_AddAttachedSurface(g_lpBack, g_lpZBuf);
            }
        }
    }

    /* Create Direct3D 7 TnLHal Device */
    hr = g_lpBack ? IDirect3D7_CreateDevice(g_lpD3D7, &MY_IID_IDirect3DTnLHalDevice, g_lpBack, &g_lpDev7) : E_FAIL;
    if (FAILED(hr) || !g_lpDev7) {
        char det[64];
        scpy(det, "TnLHal CreateDevice hr=", sizeof(det));
        scat_hex(det, (uint32_t)hr, sizeof(det));
        for (i = 0; i < NUM_TESTS; i++) {
            set_test(i, "TnLHal CreateDevice Failed", "DevErr", 0, det, det);
        }
        g_tests_done = 1;
        return;
    }

    /* Query caps & enumerate texture formats */
    zmem(&g_d3d_caps, sizeof(g_d3d_caps));
    IDirect3DDevice7_GetCaps(g_lpDev7, &g_d3d_caps);
    g_num_tfmts = 0;
    g_has_v8u8 = 0; g_has_l6v5u5 = 0; g_has_x8l8v8u8 = 0;
    IDirect3DDevice7_EnumTextureFormats(g_lpDev7, enum_tex_cb, NULL);

    /* Build all Track B textures, cubemaps, sphere mesh, and RTT surfaces */
    build_4stage_textures();
    build_embm_textures();
    build_cubemap_and_sphere();
    build_rtt_surfaces();

    /* Run all 8 Track B verification tests */
    run_test1_caps();
    run_test2_multitex4();
    run_test3_emboss3();
    run_test4_embm();
    run_test5_cubemap();
    run_test6_rtt();
    run_test7_rtt_lock();
    run_test8_dyn_cubemap();

    g_pass_count = 0;
    for (i = 0; i < NUM_TESTS; i++) {
        if (g_tests[i].passed) g_pass_count++;
    }
    g_tests_done = 1;
    g_live_t0 = GetTickCount();
}

static void render_live_showcase(HWND hwnd) {
    DWORD now;
    if (!g_lpDev7 || !g_lpPrimary || !g_lpBack) return;

    render_quad_tl(g_angle, 1);
    render_quad_tr(g_angle);
    render_quad_bl(g_angle, 1);
    render_quad_br(g_angle, 0);
    render_quadrant_dividers();

    {
        POINT pt = { VP_X, VP_Y };
        RECT dst, src = { 0, 0, VP_W, VP_H };
        HRESULT bhr;
        ClientToScreen(hwnd, &pt);
        dst.left   = pt.x;
        dst.top    = pt.y;
        dst.right  = pt.x + VP_W;
        dst.bottom = pt.y + VP_H;
        bhr = IDirectDrawSurface7_Blt(g_lpPrimary, &dst, g_lpBack, &src, DDBLT_WAIT, NULL);
        if (bhr == DDERR_SURFACELOST && g_lpDD7) {
            IDirectDraw7_RestoreAllSurfaces(g_lpDD7);
        }
    }

    g_angle += 0.030f;
    g_anim_tick++;
    g_live_frames++;
    now = GetTickCount();
    if (now - g_live_t0 >= 500u) {
        g_live_fps = (g_live_frames * 1000u) / (now - g_live_t0);
        g_live_frames = 0;
        g_live_t0 = now;
    }
}

static void write_report_file(void) {
    HANDLE hFile;
    DWORD written = 0;
    int i;
    const int cap = (int)sizeof(g_report_buf);

    g_report_buf[0] = '\0';
    scat(g_report_buf, "VirtIO-GPU Direct3D 7 Track B Verification Report (shakedb.exe)\r\n", cap);
    scat(g_report_buf, "===============================================================\r\n", cap);
    scat(g_report_buf, "Device: IID_IDirect3DTnLHalDevice  BackBuffer: 640x480x", cap);
    scat_u32(g_report_buf, g_pfBack.dwRGBBitCount, cap);
    scat(g_report_buf, "\r\n", cap);

    scat(g_report_buf, "Caps: BlendStages=", cap);
    scat_u32(g_report_buf, g_d3d_caps.wMaxTextureBlendStages, cap);
    scat(g_report_buf, " SimTex=", cap);
    scat_u32(g_report_buf, g_d3d_caps.wMaxSimultaneousTextures, cap);
    scat(g_report_buf, " TexOp=", cap);
    scat_hex(g_report_buf, g_d3d_caps.dwTextureOpCaps, cap);
    scat(g_report_buf, " TexCaps=", cap);
    scat_hex(g_report_buf, g_d3d_caps.dpcTriCaps.dwTextureCaps, cap);
    scat(g_report_buf, "\r\n", cap);

    scat(g_report_buf, "BumpFormats: V8U8=", cap);
    scat_u32(g_report_buf, (uint32_t)g_has_v8u8, cap);
    scat(g_report_buf, " L6V5U5=", cap);
    scat_u32(g_report_buf, (uint32_t)g_has_l6v5u5, cap);
    scat(g_report_buf, " X8L8V8U8=", cap);
    scat_u32(g_report_buf, (uint32_t)g_has_x8l8v8u8, cap);
    scat(g_report_buf, " TotalTexFmts=", cap);
    scat_u32(g_report_buf, g_num_tfmts, cap);
    scat(g_report_buf, "\r\n\r\n", cap);

    for (i = 0; i < NUM_TESTS; i++) {
        scat(g_report_buf, "TEST ", cap);
        scat_u32(g_report_buf, (uint32_t)(i + 1), cap);
        scat(g_report_buf, g_tests[i].passed ? " [PASS] " : " [FAIL] ", cap);
        scat(g_report_buf, g_tests[i].name, cap);
        scat(g_report_buf, " : ", cap);
        scat(g_report_buf, g_tests[i].log_detail, cap);
        scat(g_report_buf, "\r\n", cap);
    }

    scat(g_report_buf, "\r\nSUMMARY: ", cap);
    scat_u32(g_report_buf, (uint32_t)g_pass_count, cap);
    scat(g_report_buf, "/", cap);
    scat_u32(g_report_buf, NUM_TESTS, cap);
    scat(g_report_buf, " PASSED\r\nVERDICT: ", cap);
    scat(g_report_buf, (g_tests_done && g_pass_count == NUM_TESTS) ? "PASS\r\n" : "FAIL\r\n", cap);

    hFile = CreateFileA("C:\\SHAKEDB.TXT", GENERIC_WRITE, FILE_SHARE_READ, NULL,
                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile != INVALID_HANDLE_VALUE) {
        if (WriteFile(hFile, g_report_buf, (DWORD)slen(g_report_buf), &written, NULL)) {
            g_report_ok = 1;
        }
        CloseHandle(hFile);
    }
}

/* ============================================================================
 * 800x640 GDI Dashboard Painting (Never Overdraws 640x480 3D Blt Region!)
 * ============================================================================ */
static void draw_box(HDC hdc, int x, int y, int w, int h, COLORREF bg) {
    RECT r = { x, y, x + w, y + h };
    HBRUSH br = CreateSolidBrush(bg);
    FillRect(hdc, &r, br);
    DeleteObject(br);
    DrawEdge(hdc, &r, EDGE_SUNKEN, BF_RECT);
}

static void paint_ui(HWND hwnd, HDC hdc) {
    RECT rc;
    char buf[160];
    int i;

    GetClientRect(hwnd, &rc);

    /* 1. Top Header Banner (y = 0..34) */
    {
        RECT hdr = { 0, 0, rc.right, 36 };
        HBRUSH bHdr = CreateSolidBrush(RGB(14, 32, 68));
        FillRect(hdc, &hdr, bHdr);
        DeleteObject(bHdr);

        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, g_fTitle);
        SetTextColor(hdc, RGB(255, 255, 255));
        TextOutA(hdc, 10, 3, "VirtIO-GPU Direct3D 7 Track B Showcase & Verifier", 49);

        SelectObject(hdc, g_fSub);
        SetTextColor(hdc, RGB(170, 220, 255));
        TextOutA(hdc, 10, 20, "TnLHal  |  4-Stage MultiTex  |  EMBM (V8/L6/X8)  |  6-Face Cubemap  |  GPU RTT + Lock()", 87);
    }

    /* 2. Frame around 640x480 2x2 Showcase (do NOT FillRect interior to prevent flicker!) */
    {
        RECT rf = { VP_X - 2, VP_Y - 2, VP_X + VP_W + 2, VP_Y + VP_H + 2 };
        DrawEdge(hdc, &rf, EDGE_SUNKEN, BF_RECT);
    }

    /* 3. Right Panel (x = 656..792, y = 42..522): Quadrant Legend + Caps + Status + FPS */
    draw_box(hdc, SIDE_X, SIDE_Y, SIDE_W, SIDE_H, RGB(18, 22, 32));
    {
        int y = SIDE_Y + 8;
        SetBkMode(hdc, TRANSPARENT);

        SelectObject(hdc, g_fBold);
        SetTextColor(hdc, RGB(170, 220, 255));
        TextOutA(hdc, SIDE_X + 8, y, "2x2 LIVE VIEWPORTS", 18);
        y += 18;

        SelectObject(hdc, g_fSmall);
        SetTextColor(hdc, RGB(230, 236, 245));
        TextOutA(hdc, SIDE_X + 8, y, "TL: 4-Stage MultiTex", 20); y += 14;
        TextOutA(hdc, SIDE_X + 8, y, "TR: EMBM X8L8V8U8",    17); y += 14;
        TextOutA(hdc, SIDE_X + 8, y, "    Flat | Rippled",   18); y += 14;
        TextOutA(hdc, SIDE_X + 8, y, "BL: 6-Face Cubemap",   18); y += 14;
        TextOutA(hdc, SIDE_X + 8, y, "    + DynCube Swatch", 20); y += 14;
        TextOutA(hdc, SIDE_X + 8, y, "BR: GPU RTT + MainZ",  19); y += 22;

        SelectObject(hdc, g_fBold);
        SetTextColor(hdc, RGB(170, 220, 255));
        TextOutA(hdc, SIDE_X + 8, y, "TRACK B CAPS", 12);
        y += 18;

        SelectObject(hdc, g_fSmall);
        SetTextColor(hdc, RGB(145, 240, 170));
        scpy(buf, "Stages: ", sizeof(buf));
        scat_u32(buf, g_d3d_caps.wMaxTextureBlendStages, sizeof(buf));
        scat(buf, " / ", sizeof(buf));
        scat_u32(buf, g_d3d_caps.wMaxSimultaneousTextures, sizeof(buf));
        TextOutA(hdc, SIDE_X + 8, y, buf, slen(buf)); y += 15;

        scpy(buf, "V8/L6/X8: ", sizeof(buf));
        scat_u32(buf, (uint32_t)g_has_v8u8, sizeof(buf)); scat(buf, "/", sizeof(buf));
        scat_u32(buf, (uint32_t)g_has_l6v5u5, sizeof(buf)); scat(buf, "/", sizeof(buf));
        scat_u32(buf, (uint32_t)g_has_x8l8v8u8, sizeof(buf));
        TextOutA(hdc, SIDE_X + 8, y, buf, slen(buf)); y += 15;

        scpy(buf, "Cubemap: ", sizeof(buf));
        scat(buf, (g_d3d_caps.dpcTriCaps.dwTextureCaps & D3DPTEXTURECAPS_CUBEMAP) ? "YES" : "NO", sizeof(buf));
        TextOutA(hdc, SIDE_X + 8, y, buf, slen(buf)); y += 15;

        scpy(buf, "TexFmts: ", sizeof(buf));
        scat_u32(buf, g_num_tfmts, sizeof(buf));
        TextOutA(hdc, SIDE_X + 8, y, buf, slen(buf)); y += 22;

        SelectObject(hdc, g_fBold);
        SetTextColor(hdc, RGB(170, 220, 255));
        TextOutA(hdc, SIDE_X + 8, y, "TEST SUMMARY", 12);
        y += 18;

        SelectObject(hdc, g_fSmall);
        for (i = 0; i < NUM_TESTS; i++) {
            SetTextColor(hdc, RGB(215, 222, 236));
            TextOutA(hdc, SIDE_X + 8, y, g_tests[i].short_name, slen(g_tests[i].short_name));
            if (!g_tests_done) {
                SetTextColor(hdc, RGB(230, 200, 80));
                TextOutA(hdc, SIDE_X + 94, y, "WAIT", 4);
            } else if (g_tests[i].passed) {
                SetTextColor(hdc, RGB(80, 255, 128));
                TextOutA(hdc, SIDE_X + 92, y, "PASS", 4);
            } else {
                SetTextColor(hdc, RGB(255, 88, 88));
                TextOutA(hdc, SIDE_X + 92, y, "FAIL", 4);
            }
            y += 16;
        }

        y += 12;
        SetTextColor(hdc, RGB(255, 224, 128));
        scpy(buf, "Live 3D: ", sizeof(buf));
        scat_u32(buf, g_live_fps, sizeof(buf));
        scat(buf, " FPS", sizeof(buf));
        TextOutA(hdc, SIDE_X + 8, y, buf, slen(buf)); y += 16;

        SetTextColor(hdc, g_report_ok ? RGB(130, 235, 165) : RGB(240, 140, 120));
        TextOutA(hdc, SIDE_X + 8, y, g_report_ok ? "Log: C:\\SHAKEDB.TXT" : "Log: Write Error",
                 g_report_ok ? 19 : 16);
    }

    /* 4. Bottom Panel (x = 8..792, y = 528..634): 2x4 Detailed Scorecard + Verdict Banner */
    draw_box(hdc, BOT_X, BOT_Y, BOT_W, BOT_H, RGB(14, 18, 26));
    {
        SetBkMode(hdc, TRANSPARENT);
        for (i = 0; i < NUM_TESTS; i++) {
            int col = i / 4;
            int row = i % 4;
            int bx  = BOT_X + 8 + col * 388;
            int by  = BOT_Y + 6 + row * 17;
            RECT rName = { bx + 42,  by, bx + 188, by + 16 };
            RECT rDet  = { bx + 190, by, bx + 382, by + 16 };

            SelectObject(hdc, g_fBold);
            if (!g_tests_done) {
                SetTextColor(hdc, RGB(230, 200, 80));
                TextOutA(hdc, bx, by, "[WAIT]", 6);
            } else if (g_tests[i].passed) {
                SetTextColor(hdc, RGB(80, 255, 128));
                TextOutA(hdc, bx, by, "[PASS]", 6);
            } else {
                SetTextColor(hdc, RGB(255, 88, 88));
                TextOutA(hdc, bx, by, "[FAIL]", 6);
            }

            SelectObject(hdc, g_fSmall);
            SetTextColor(hdc, RGB(232, 238, 248));
            ExtTextOutA(hdc, bx + 42, by, ETO_CLIPPED, &rName,
                        g_tests[i].name, (UINT)slen(g_tests[i].name), NULL);

            SetTextColor(hdc, RGB(255, 224, 128));
            ExtTextOutA(hdc, bx + 190, by, ETO_CLIPPED, &rDet,
                        g_tests[i].detail, (UINT)slen(g_tests[i].detail), NULL);
        }

        /* Full-width Verdict Banner at bottom of panel */
        {
            int all_ok = (g_tests_done && g_pass_count == NUM_TESTS);
            RECT rv = { BOT_X + 6, BOT_Y + 76, BOT_X + BOT_W - 6, BOT_Y + BOT_H - 4 };
            HBRUSH bV = CreateSolidBrush(all_ok ? RGB(18, 118, 52) : RGB(146, 30, 30));
            FillRect(hdc, &rv, bV);
            DeleteObject(bV);
            DrawEdge(hdc, &rv, EDGE_RAISED, BF_RECT);

            SelectObject(hdc, g_fBold);
            SetTextColor(hdc, RGB(255, 255, 255));
            if (all_ok) {
                scpy(buf, "VERDICT: ALL 8/8 TRACK B TESTS PASSED!  (Report saved to C:\\SHAKEDB.TXT)", sizeof(buf));
            } else {
                scpy(buf, "VERDICT: ", sizeof(buf));
                scat_u32(buf, (uint32_t)g_pass_count, sizeof(buf));
                scat(buf, "/8 TRACK B TESTS PASSED  (See C:\\SHAKEDB.TXT for details)", sizeof(buf));
            }
            DrawTextA(hdc, buf, -1, &rv, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
    }
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE:
            SetTimer(hwnd, 1, 33, NULL);
            return 0;

        case WM_TIMER:
            if (wp == 1 && g_tests_done) {
                render_live_showcase(hwnd);
                if ((g_anim_tick % 15u) == 0u) {
                    RECT rFps = { SIDE_X + 4, SIDE_Y + 356, SIDE_X + SIDE_W - 4, SIDE_Y + 384 };
                    InvalidateRect(hwnd, &rFps, FALSE);
                }
            }
            return 0;

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            paint_ui(hwnd, hdc);
            EndPaint(hwnd, &ps);
            if (g_tests_done && g_lpDev7) render_live_showcase(hwnd);
            return 0;
        }

        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) PostMessageA(hwnd, WM_CLOSE, 0, 0);
            return 0;

        case WM_DESTROY: {
            int i;
            KillTimer(hwnd, 1);
            for (i = 1; i < 6; i++) {
                if (g_dynFace[i]) IDirectDrawSurface7_Release(g_dynFace[i]);
            }
            if (g_dynCube)    IDirectDrawSurface7_Release(g_dynCube);
            if (g_rttZBuf)    IDirectDrawSurface7_Release(g_rttZBuf);
            if (g_rttSurf)    IDirectDrawSurface7_Release(g_rttSurf);
            if (g_texCubeMap) IDirectDrawSurface7_Release(g_texCubeMap);
            if (g_texBumpX8)  IDirectDrawSurface7_Release(g_texBumpX8);
            if (g_texBumpL6)  IDirectDrawSurface7_Release(g_texBumpL6);
            if (g_texBumpV8)  IDirectDrawSurface7_Release(g_texBumpV8);
            if (g_texEnvMap)  IDirectDrawSurface7_Release(g_texEnvMap);
            if (g_texEmbBase) IDirectDrawSurface7_Release(g_texEmbBase);
            for (i = 0; i < 4; i++) {
                if (g_tex4s[i]) IDirectDrawSurface7_Release(g_tex4s[i]);
            }
            if (g_lpDev7)    IDirect3DDevice7_Release(g_lpDev7);
            if (g_lpZBuf)    IDirectDrawSurface7_Release(g_lpZBuf);
            if (g_lpBack)    IDirectDrawSurface7_Release(g_lpBack);
            if (g_lpClipper) IDirectDrawClipper_Release(g_lpClipper);
            if (g_lpPrimary) IDirectDrawSurface7_Release(g_lpPrimary);
            if (g_lpD3D7)    IDirect3D7_Release(g_lpD3D7);
            if (g_lpDD7)     IDirectDraw7_Release(g_lpDD7);
            if (g_fTitle) DeleteObject(g_fTitle);
            if (g_fSub)   DeleteObject(g_fSub);
            if (g_fBold)  DeleteObject(g_fBold);
            if (g_fSmall) DeleteObject(g_fSmall);
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

void __stdcall WinMainCRTStartup(void) {
    WNDCLASSA wc;
    RECT rc;
    HWND hwnd, old;
    MSG msg;

    old = FindWindowA("VioGpuShakeDBWnd", NULL);
    if (old) { PostMessageA(old, WM_CLOSE, 0, 0); Sleep(250); }

    g_fTitle = CreateFontA(-15, 0, 0, 0, FW_BOLD,   0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");
    g_fSub   = CreateFontA(-11, 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");
    g_fBold  = CreateFontA(-11, 0, 0, 0, FW_BOLD,   0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");
    g_fSmall = CreateFontA(-11, 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");

    zmem(&wc, sizeof(wc));
    wc.style         = CS_OWNDC;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = GetModuleHandleA(NULL);
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "VioGpuShakeDBWnd";
    RegisterClassA(&wc);

    rc.left = 0; rc.top = 0; rc.right = WND_CLIENT_W; rc.bottom = WND_CLIENT_H;
    AdjustWindowRect(&rc, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);

    hwnd = CreateWindowA("VioGpuShakeDBWnd",
                         "VirtIO-GPU Direct3D 7 Track B Showcase & Verifier",
                         WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                         40, 24, rc.right - rc.left, rc.bottom - rc.top,
                         NULL, NULL, wc.hInstance, NULL);

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    /* Always run all 8 Track B checks on startup, render first live showcase frame,
     * and write C:\SHAKEDB.TXT immediately! */
    init_and_run_all_tests(hwnd);
    render_live_showcase(hwnd);
    write_report_file();
    InvalidateRect(hwnd, NULL, TRUE);
    UpdateWindow(hwnd);

    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    ExitProcess(0);
}
