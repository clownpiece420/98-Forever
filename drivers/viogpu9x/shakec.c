/*
 * shakec.c - Win98SE Direct3D 7 & DirectDraw 7 Track C Verification Suite
 *
 * Pure zero-CRT (-nostdlib) Win32 + DirectDraw 7 + Direct3D 7 (TnLHal) suite
 * verifying all Track C features [2.7], [2.8], [2.9] of viogpu9x / viogpudd.dll:
 *   1. Caps & FourCC Discovery   (2.7/2.8/2.9: ClipPlanes>=6, Border, FogTbl/WFog/LodBias,
 *                                 DDCAPS_BLTFOURCC/COPYFOURCC, YUY2/UYVY/YV12/I420)
 *   2. User Clip Planes          (2.7: 6 planes box + 2 diagonals via D3DSBT_VERTEXSTATE)
 *   3. Border Texture Address    (2.8: D3DTADDRESS_BORDER + D3DTSS_BORDERCOLOR magenta)
 *   4. Per-Pixel FOGTABLEMODE    (2.8: W-Fog Linear + Exp2 on single Z=2..42 quad)
 *   5. Unlit Vertex Specular     (2.8: XYZRHW DIFFUSE+SPECULAR, SPECULARENABLE OFF vs ON)
 *   6. WRAP0 + PointFill + CKB   (2.8: D3DWRAP_U seam, D3DFILL_POINT, COLORKEYBLENDENABLE)
 *   7. Windowed 3D Clipping      (2.9: IDirectDrawClipper + overlapping yellow sibling)
 *   8. DirectDraw YUV FourCC Blt (2.9: YUY2/UYVY/YV12/I420 BT.601 bars 1:1 & 2x stretch)
 *
 * Writes automated diagnostic report to C:\SHAKEC.TXT and displays a dark-themed
 * 960x660 visual dashboard with captured GPU/screen thumbnails & PASS/FAIL cards.
 * Pass /auto on the command line for non-interactive automated exit.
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

/* FourCC codes */
#define FOURCC_YUY2 MAKEFOURCC('Y','U','Y','2')
#define FOURCC_UYVY MAKEFOURCC('U','Y','V','Y')
#define FOURCC_YV12 MAKEFOURCC('Y','V','1','2')
#define FOURCC_I420 MAKEFOURCC('I','4','2','0')

/* Dashboard geometry (960x660 client area) */
#define WND_CLIENT_W   960
#define WND_CLIENT_H   660

#define GRID_X          12
#define GRID_Y          84
#define CARD_W         228
#define CARD_H         249
#define CARD_GAP_X       8
#define CARD_GAP_Y      10

#define THUMB_W        240
#define THUMB_H        160
#define THUMB_DISP_W   216
#define THUMB_DISP_H   144

#define NUM_TESTS        8
#define NUM_THUMBS       7

/* Vertex formats */
typedef struct {
    float x, y, z;
    DWORD color;
} xyzc_t;
#define FVF_XYZC (D3DFVF_XYZ | D3DFVF_DIFFUSE)

typedef struct {
    float x, y, z, rhw;
    DWORD color;
    float u, v;
} tlv_t;
#define FVF_TLV  (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1)

typedef struct {
    float x, y, z, rhw;
    DWORD diffuse;
    DWORD specular;
} tlvs_t;
#define FVF_TLVS (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR)

typedef struct {
    char name[48];
    char card_title[24];
    int  passed;
    char line1[44];
    char line2[44];
    char line3[44];
    char log_detail[192];
} test_result_t;

/* Global state (all large arrays live in static BSS -> zero stack pressure!) */
static test_result_t  g_tests[NUM_TESTS];
static int            g_tests_done   = 0;
static int            g_pass_count   = 0;
static int            g_report_ok    = 0;
static int            g_auto_exit    = 0;
static int            g_used_tnlhal  = 0;

/* Queried capabilities */
static D3DDEVICEDESC7 g_d3d_caps;
static DDCAPS         g_dd_caps;
static DDCAPS         g_hel_caps;
static DDPIXELFORMAT  g_pfBack;
static DDPIXELFORMAT  g_best_zfmt;
static int            g_have_zfmt    = 0;

static DWORD          g_fourcc_list[64];
static DWORD          g_num_fourcc   = 0;
static int            g_has_yuy2     = 0;
static int            g_has_uyvy     = 0;
static int            g_has_yv12     = 0;
static int            g_has_i420     = 0;
static int            g_cap_clip     = 0;
static int            g_cap_border   = 0;
static int            g_cap_fogtbl   = 0;
static int            g_cap_wfog     = 0;
static int            g_cap_lodbias  = 0;
static int            g_cap_blt4cc   = 0;
static int            g_cap_copy4cc  = 0;

/* DirectDraw 7 + Direct3D 7 objects */
static HMODULE              g_hDDraw    = NULL;
static PFN_DDCREATEEX       g_pDDCreate = NULL;
static LPDIRECTDRAW7        g_lpDD7     = NULL;
static LPDIRECT3D7          g_lpD3D7    = NULL;
static LPDIRECTDRAWSURFACE7 g_lpPrimary = NULL;
static LPDIRECTDRAWSURFACE7 g_lpBack    = NULL;
static LPDIRECTDRAWSURFACE7 g_lpZBuf    = NULL;
static LPDIRECT3DDEVICE7    g_lpDev7    = NULL;

/* Captured bottom-up 32-bpp BGRX thumbnails for Tests 2..8 (indices 0..6) */
static uint32_t g_thumbs[NUM_THUMBS][THUMB_W * THUMB_H];
static int      g_thumb_valid[NUM_THUMBS];

/* Test 8 per-format pass flags for visual overlay */
static int g_yuv_fmt_ok[4] = { 0, 0, 0, 0 };

/* Plain-text report buffer in BSS */
static char g_report_buf[16384];

/* GDI fonts */
static HFONT g_fTitle = NULL;
static HFONT g_fSub   = NULL;
static HFONT g_fBold  = NULL;
static HFONT g_fSmall = NULL;
static HFONT g_fTiny  = NULL;

/* ============================================================================
 * Minimal Zero-CRT Memory, String & Formatting Helpers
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
    if (maxn <= 0) return;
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
    if (v == 0u) { scat(d, "0", maxn); return; }
    while (v > 0u && i < 15) { tmp[i++] = (char)('0' + (v % 10u)); v /= 10u; }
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

static void scat_rgb(char *d, uint32_t px, int maxn) {
    scat(d, "(", maxn);
    scat_u32(d, (px >> 16) & 0xFFu, maxn);
    scat(d, ",", maxn);
    scat_u32(d, (px >> 8) & 0xFFu, maxn);
    scat(d, ",", maxn);
    scat_u32(d, px & 0xFFu, maxn);
    scat(d, ")", maxn);
}

static void scat_fourcc(char *d, DWORD fcc, int maxn) {
    char tmp[5];
    int i;
    for (i = 0; i < 4; i++) {
        uint8_t c = (uint8_t)((fcc >> (i * 8)) & 0xFFu);
        tmp[i] = (c >= 32u && c <= 126u) ? (char)c : '?';
    }
    tmp[4] = '\0';
    scat(d, tmp, maxn);
}

static DWORD f2dw(float f) {
    union { float f; DWORD d; } u;
    u.f = f;
    return u.d;
}

static int abs_i(int v) { return (v < 0) ? -v : v; }

static uint32_t read_pixel_rgb(const DDSURFACEDESC2 *ld, uint32_t x, uint32_t y) {
    const uint8_t *row = (const uint8_t *)ld->lpSurface + y * (uint32_t)ld->lPitch;
    if (ld->ddpfPixelFormat.dwRGBBitCount == 16u) {
        uint16_t p = ((const uint16_t *)row)[x];
        if (ld->ddpfPixelFormat.dwGBitMask == 0x03E0u) {
            uint32_t r = (p >> 10) & 0x1Fu;
            uint32_t g = (p >>  5) & 0x1Fu;
            uint32_t b =  p        & 0x1Fu;
            return (((r << 3) | (r >> 2)) << 16) |
                   (((g << 3) | (g >> 2)) <<  8) |
                    ((b << 3) | (b >> 2));
        } else {
            uint32_t r = (p >> 11) & 0x1Fu;
            uint32_t g = (p >>  5) & 0x3Fu;
            uint32_t b =  p        & 0x1Fu;
            return (((r << 3) | (r >> 2)) << 16) |
                   (((g << 2) | (g >> 4)) <<  8) |
                    ((b << 3) | (b >> 2));
        }
    }
    if (ld->ddpfPixelFormat.dwRGBBitCount == 24u) {
        const uint8_t *p = row + x * 3u;
        return ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[0];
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

static void capture_thumb_from_lock(int thumb_idx, const DDSURFACEDESC2 *ld) {
    uint32_t x, y;
    uint32_t *dst;
    if (thumb_idx < 0 || thumb_idx >= NUM_THUMBS) return;
    dst = g_thumbs[thumb_idx];
    for (y = 0; y < THUMB_H; y++) {
        uint32_t *drow = dst + (THUMB_H - 1u - y) * THUMB_W;
        for (x = 0; x < THUMB_W; x++) {
            drow[x] = read_pixel_rgb(ld, x, y);
        }
    }
    g_thumb_valid[thumb_idx] = 1;
}

static void fill_thumb_solid(int thumb_idx, uint32_t rgb) {
    uint32_t i;
    if (thumb_idx < 0 || thumb_idx >= NUM_THUMBS) return;
    for (i = 0; i < (uint32_t)(THUMB_W * THUMB_H); i++) {
        g_thumbs[thumb_idx][i] = rgb & 0x00FFFFFFu;
    }
    g_thumb_valid[thumb_idx] = 1;
}

static void set_test(int idx, const char *name, const char *card_title, int passed,
                     const char *l1, const char *l2, const char *l3, const char *logd) {
    scpy(g_tests[idx].name, name, sizeof(g_tests[idx].name));
    scpy(g_tests[idx].card_title, card_title, sizeof(g_tests[idx].card_title));
    g_tests[idx].passed = passed;
    scpy(g_tests[idx].line1, l1 ? l1 : "", sizeof(g_tests[idx].line1));
    scpy(g_tests[idx].line2, l2 ? l2 : "", sizeof(g_tests[idx].line2));
    scpy(g_tests[idx].line3, l3 ? l3 : "", sizeof(g_tests[idx].line3));
    scpy(g_tests[idx].log_detail, logd ? logd : (l1 ? l1 : ""), sizeof(g_tests[idx].log_detail));
}

static void mat_ident(D3DMATRIX *m) {
    zmem(m, sizeof(*m));
    m->_11 = 1.0f; m->_22 = 1.0f; m->_33 = 1.0f; m->_44 = 1.0f;
}

static void mat_translate(D3DMATRIX *m, float tx, float ty, float tz) {
    mat_ident(m);
    m->_41 = tx; m->_42 = ty; m->_43 = tz;
}

static void mat_persp_custom(D3DMATRIX *m, float sx, float sy, float zn, float zf) {
    float q = zf / (zf - zn);
    zmem(m, sizeof(*m));
    m->_11 = sx;
    m->_22 = sy;
    m->_33 = q;
    m->_34 = 1.0f;
    m->_43 = -q * zn;
}

/* ============================================================================
 * Direct3D 7 Enumeration, State Reset & Texture Helpers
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

static void reset_device_states(LPDIRECT3DDEVICE7 dev) {
    D3DVIEWPORT7 vp = { 0, 0, THUMB_W, THUMB_H, 0.0f, 1.0f };
    D3DMATRIX mI;
    DWORD s;

    mat_ident(&mI);
    IDirect3DDevice7_SetViewport(dev, &vp);
    IDirect3DDevice7_SetTransform(dev, D3DTRANSFORMSTATE_WORLD, &mI);
    IDirect3DDevice7_SetTransform(dev, D3DTRANSFORMSTATE_VIEW, &mI);
    IDirect3DDevice7_SetTransform(dev, D3DTRANSFORMSTATE_PROJECTION, &mI);

    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_CLIPPING, TRUE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_CLIPPLANEENABLE, 0u);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_LIGHTING, FALSE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_ZENABLE, D3DZB_FALSE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_ZWRITEENABLE, TRUE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_ZFUNC, D3DCMP_LESSEQUAL);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_ALPHATESTENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_STENCILENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_FOGENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_FOGTABLEMODE, D3DFOG_NONE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_FOGVERTEXMODE, D3DFOG_NONE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_RANGEFOGENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_SPECULARENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_COLORKEYENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_COLORKEYBLENDENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_SHADEMODE, D3DSHADE_GOURAUD);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_FILLMODE, D3DFILL_SOLID);
    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_WRAP0, 0u);

    for (s = 0; s < 4u; s++) {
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
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_BORDERCOLOR, 0u);
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_MAGFILTER, D3DTFG_POINT);
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_MINFILTER, D3DTFN_POINT);
        IDirect3DDevice7_SetTextureStageState(dev, s, D3DTSS_MIPFILTER, D3DTFP_NONE);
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

static LPDIRECTDRAWSURFACE7 create_rgb565_tex(uint32_t w, uint32_t h) {
    DDSURFACEDESC2 ddsd;
    LPDIRECTDRAWSURFACE7 surf = NULL;
    zmem(&ddsd, sizeof(ddsd));
    ddsd.dwSize  = sizeof(ddsd);
    ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    ddsd.ddsCaps.dwCaps = DDSCAPS_TEXTURE | DDSCAPS_VIDEOMEMORY;
    ddsd.dwWidth  = w;
    ddsd.dwHeight = h;
    ddsd.ddpfPixelFormat.dwSize        = sizeof(DDPIXELFORMAT);
    ddsd.ddpfPixelFormat.dwFlags       = DDPF_RGB;
    ddsd.ddpfPixelFormat.dwRGBBitCount = 16u;
    ddsd.ddpfPixelFormat.dwRBitMask    = 0xF800u;
    ddsd.ddpfPixelFormat.dwGBitMask    = 0x07E0u;
    ddsd.ddpfPixelFormat.dwBBitMask    = 0x001Fu;
    if (FAILED(IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &surf, NULL))) return NULL;
    return surf;
}

static void pump_messages(void) {
    MSG msg;
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
}

/* ============================================================================
 * TEST 1: Caps & FourCC Discovery (2.7 / 2.8 / 2.9)
 * ============================================================================ */
static void run_test1_caps(void) {
    DWORD i, n = 0;
    HRESULT hrD3D, hrDD, hrFCC;
    char l1[44], l2[44], l3[44], logd[192];
    int ok;

    zmem(&g_d3d_caps, sizeof(g_d3d_caps));
    hrD3D = IDirect3DDevice7_GetCaps(g_lpDev7, &g_d3d_caps);

    zmem(&g_dd_caps, sizeof(g_dd_caps));
    g_dd_caps.dwSize = sizeof(DDCAPS);
    zmem(&g_hel_caps, sizeof(g_hel_caps));
    g_hel_caps.dwSize = sizeof(DDCAPS);
    hrDD = IDirectDraw7_GetCaps(g_lpDD7, &g_dd_caps, &g_hel_caps);

    g_num_fourcc = 0;
    g_has_yuy2 = 0; g_has_uyvy = 0; g_has_yv12 = 0; g_has_i420 = 0;
    hrFCC = IDirectDraw7_GetFourCCCodes(g_lpDD7, &n, NULL);
    if (SUCCEEDED(hrFCC) && n > 0u) {
        if (n > 64u) n = 64u;
        if (SUCCEEDED(IDirectDraw7_GetFourCCCodes(g_lpDD7, &n, g_fourcc_list))) {
            g_num_fourcc = n;
            for (i = 0; i < n; i++) {
                if (g_fourcc_list[i] == FOURCC_YUY2) g_has_yuy2 = 1;
                if (g_fourcc_list[i] == FOURCC_UYVY) g_has_uyvy = 1;
                if (g_fourcc_list[i] == FOURCC_YV12) g_has_yv12 = 1;
                if (g_fourcc_list[i] == FOURCC_I420) g_has_i420 = 1;
            }
        }
    }

    g_cap_clip    = (SUCCEEDED(hrD3D) && g_d3d_caps.wMaxUserClipPlanes >= 6u);
    g_cap_border  = (SUCCEEDED(hrD3D) && (g_d3d_caps.dpcTriCaps.dwTextureAddressCaps & D3DPTADDRESSCAPS_BORDER) != 0u);
    g_cap_fogtbl  = (SUCCEEDED(hrD3D) && (g_d3d_caps.dpcTriCaps.dwRasterCaps & D3DPRASTERCAPS_FOGTABLE) != 0u);
    g_cap_wfog    = (SUCCEEDED(hrD3D) && (g_d3d_caps.dpcTriCaps.dwRasterCaps & D3DPRASTERCAPS_WFOG) != 0u);
    g_cap_lodbias = (SUCCEEDED(hrD3D) && (g_d3d_caps.dpcTriCaps.dwRasterCaps & D3DPRASTERCAPS_MIPMAPLODBIAS) != 0u);
    g_cap_blt4cc  = (SUCCEEDED(hrDD)  && (g_dd_caps.dwCaps  & DDCAPS_BLTFOURCC) != 0u);
    g_cap_copy4cc = (SUCCEEDED(hrDD)  && (g_dd_caps.dwCaps2 & DDCAPS2_COPYFOURCC) != 0u);

    ok = g_cap_clip && g_cap_border && g_cap_fogtbl && g_cap_wfog && g_cap_lodbias &&
         g_cap_blt4cc && g_cap_copy4cc &&
         g_has_yuy2 && g_has_uyvy && g_has_yv12 && g_has_i420;

    scpy(l1, "Clip:", sizeof(l1)); scat_u32(l1, g_d3d_caps.wMaxUserClipPlanes, sizeof(l1));
    scat(l1, " Brd:", sizeof(l1)); scat(l1, g_cap_border ? "Y" : "N", sizeof(l1));
    scat(l1, " FogT/W/L:", sizeof(l1));
    scat(l1, g_cap_fogtbl ? "Y" : "N", sizeof(l1));
    scat(l1, g_cap_wfog ? "Y" : "N", sizeof(l1));
    scat(l1, g_cap_lodbias ? "Y" : "N", sizeof(l1));

    scpy(l2, "DD Blt4CC:", sizeof(l2)); scat(l2, g_cap_blt4cc ? "Y" : "N", sizeof(l2));
    scat(l2, " Copy4CC:", sizeof(l2));  scat(l2, g_cap_copy4cc ? "Y" : "N", sizeof(l2));
    scat(l2, " N=", sizeof(l2));        scat_u32(l2, g_num_fourcc, sizeof(l2));

    scpy(l3, "4CC YUY2/UYVY/YV12/I420: ", sizeof(l3));
    scat_u32(l3, (uint32_t)(g_has_yuy2 + g_has_uyvy + g_has_yv12 + g_has_i420), sizeof(l3));
    scat(l3, "/4", sizeof(l3));

    scpy(logd, "ClipPlanes=", sizeof(logd)); scat_u32(logd, g_d3d_caps.wMaxUserClipPlanes, sizeof(logd));
    scat(logd, " AddrCaps=", sizeof(logd));  scat_hex(logd, g_d3d_caps.dpcTriCaps.dwTextureAddressCaps, sizeof(logd));
    scat(logd, " RasterCaps=", sizeof(logd)); scat_hex(logd, g_d3d_caps.dpcTriCaps.dwRasterCaps, sizeof(logd));
    scat(logd, " DDCaps=", sizeof(logd));    scat_hex(logd, g_dd_caps.dwCaps, sizeof(logd));
    scat(logd, " DDCaps2=", sizeof(logd));   scat_hex(logd, g_dd_caps.dwCaps2, sizeof(logd));
    scat(logd, " 4CC(", sizeof(logd));       scat_u32(logd, g_num_fourcc, sizeof(logd));
    scat(logd, ")=", sizeof(logd));
    scat(logd, g_has_yuy2 ? "YUY2," : "noYUY2,", sizeof(logd));
    scat(logd, g_has_uyvy ? "UYVY," : "noUYVY,", sizeof(logd));
    scat(logd, g_has_yv12 ? "YV12," : "noYV12,", sizeof(logd));
    scat(logd, g_has_i420 ? "I420"  : "noI420",  sizeof(logd));

    set_test(0, "1. Caps & FourCC Discovery", "1. Caps & FourCC", ok, l1, l2, l3, logd);
}

/* ============================================================================
 * TEST 2: User Clip Planes (2.7, 6-Plane Box + Diagonals via D3DSBT_VERTEXSTATE)
 * ============================================================================ */
static void run_test2_clip_planes(void) {
    /* World space quad x in [-2, 2], y in [-2, 2], z = 0, bright cyan (0, 235, 255) */
    static const xyzc_t quad[6] = {
        { -2.0f,  2.0f, 0.0f, 0xFF00EBFFu },
        {  2.0f,  2.0f, 0.0f, 0xFF00EBFFu },
        {  2.0f, -2.0f, 0.0f, 0xFF00EBFFu },
        { -2.0f,  2.0f, 0.0f, 0xFF00EBFFu },
        {  2.0f, -2.0f, 0.0f, 0xFF00EBFFu },
        { -2.0f, -2.0f, 0.0f, 0xFF00EBFFu }
    };
    /* 6 clip planes: Ax + By + Cz + D >= 0 is visible */
    float planes[6][4] = {
        {  1.0f,  0.0f, 0.0f, 0.8f }, /* x >= -0.8 */
        { -1.0f,  0.0f, 0.0f, 0.8f }, /* x <= +0.8 */
        {  0.0f,  1.0f, 0.0f, 0.8f }, /* y >= -0.8 */
        {  0.0f, -1.0f, 0.0f, 0.8f }, /* y <= +0.8 */
        { -1.0f, -1.0f, 0.0f, 1.1f }, /* x + y <= 1.1 */
        {  1.0f,  1.0f, 0.0f, 1.1f }  /* -x - y <= 1.1 */
    };
    float dummy_plane[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    D3DMATRIX mW, mV, mP;
    DWORD sb = 0;
    HRESULT hrSet = S_OK, hrSB = S_OK, hrCap = S_OK, hrApp = S_OK;
    DDSURFACEDESC2 ld;
    uint32_t pxCtr = 0, pxUnc1 = 0, pxUnc2 = 0;
    uint32_t pxL = 0, pxR = 0, pxT = 0, pxB = 0, pxD1 = 0, pxD2 = 0;
    int ctr_ok = 0, box_ok = 0, diag_ok = 0, sb_ok = 0, ok;
    int i;
    char l1[44], l2[44], l3[44], logd[192];

    reset_device_states(g_lpDev7);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_CLIPPING, TRUE);

    /* Clear to dark navy (10, 15, 35) = 0xFF0A0F23 */
    IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET, 0xFF0A0F23u, 1.0f, 0);

    /* Camera at (0,0,-4) looking +Z -> px = 120 + 36*x, py = 80 - 36*y */
    mat_ident(&mW);
    mat_translate(&mV, 0.0f, 0.0f, 4.0f);
    mat_persp_custom(&mP, 1.2f, 1.8f, 1.0f, 20.0f);
    IDirect3DDevice7_SetTransform(g_lpDev7, D3DTRANSFORMSTATE_WORLD, &mW);
    IDirect3DDevice7_SetTransform(g_lpDev7, D3DTRANSFORMSTATE_VIEW, &mV);
    IDirect3DDevice7_SetTransform(g_lpDev7, D3DTRANSFORMSTATE_PROJECTION, &mP);

    /* 1. Record all 6 clip planes + CLIPPLANEENABLE into an explicit StateBlock
     *    (per DX7 spec, D3DSBT_ALL & BeginStateBlock/EndStateBlock record clip planes;
     *    D3DSBT_VERTEXSTATE only records CLIPPLANEENABLE RS, not plane equations!). */
    hrSB = IDirect3DDevice7_BeginStateBlock(g_lpDev7);
    if (SUCCEEDED(hrSB)) {
        for (i = 0; i < 6; i++) {
            HRESULT h = IDirect3DDevice7_SetClipPlane(g_lpDev7, (DWORD)i, planes[i]);
            if (FAILED(h) && SUCCEEDED(hrSet)) hrSet = h;
        }
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_CLIPPLANEENABLE,
            D3DCLIPPLANE0 | D3DCLIPPLANE1 | D3DCLIPPLANE2 |
            D3DCLIPPLANE3 | D3DCLIPPLANE4 | D3DCLIPPLANE5);
        hrCap = IDirect3DDevice7_EndStateBlock(g_lpDev7, &sb);
    } else {
        hrCap = E_FAIL;
    }

    if (SUCCEEDED(hrCap) && sb != 0u) {
        /* 2. Clobber clip planes & disable mask to PROVE ApplyStateBlock restores them! */
        for (i = 0; i < 6; i++) {
            IDirect3DDevice7_SetClipPlane(g_lpDev7, (DWORD)i, dummy_plane);
        }
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_CLIPPLANEENABLE, 0u);

        /* 3. ApplyStateBlock must restore all 6 clip planes + enable bits */
        hrApp = IDirect3DDevice7_ApplyStateBlock(g_lpDev7, sb);
    } else {
        hrApp = E_FAIL;
    }

    if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
        IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_XYZC, (LPVOID)quad, 6, 0);
        IDirect3DDevice7_EndScene(g_lpDev7);
    }

    if (sb != 0u) IDirect3DDevice7_DeleteStateBlock(g_lpDev7, sb);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_CLIPPLANEENABLE, 0u);

    zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
    if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
        capture_thumb_from_lock(0, &ld);
        /* Unclipped interior: center (0,0)=(120,80) + unclipped corners (0.6,-0.6)=(142,102), (-0.6,0.6)=(98,58) */
        pxCtr  = read_pixel_rgb(&ld, 120u,  80u);
        pxUnc1 = read_pixel_rgb(&ld, 142u, 102u);
        pxUnc2 = read_pixel_rgb(&ld,  98u,  58u);
        /* Clipped outer box sides: x=±1.4 -> (70,80), (170,80); y=±1.4 -> (120,30), (120,130) */
        pxL = read_pixel_rgb(&ld,  70u,  80u);
        pxR = read_pixel_rgb(&ld, 170u,  80u);
        pxT = read_pixel_rgb(&ld, 120u,  30u);
        pxB = read_pixel_rgb(&ld, 120u, 130u);
        /* Clipped diagonal corners: (0.75, 0.75)=(147,53) and (-0.75,-0.75)=(93,107) */
        pxD1 = read_pixel_rgb(&ld, 147u,  53u);
        pxD2 = read_pixel_rgb(&ld,  93u, 107u);
        IDirectDrawSurface7_Unlock(g_lpBack, NULL);

        if (color_near(pxCtr,  0, 235, 255, 22) &&
            color_near(pxUnc1, 0, 235, 255, 22) &&
            color_near(pxUnc2, 0, 235, 255, 22)) ctr_ok = 1;
        if (color_near(pxL, 10, 15, 35, 16)) box_ok++;
        if (color_near(pxR, 10, 15, 35, 16)) box_ok++;
        if (color_near(pxT, 10, 15, 35, 16)) box_ok++;
        if (color_near(pxB, 10, 15, 35, 16)) box_ok++;
        if (color_near(pxD1, 10, 15, 35, 16)) diag_ok++;
        if (color_near(pxD2, 10, 15, 35, 16)) diag_ok++;
    } else {
        fill_thumb_solid(0, 0x00401010u);
    }

    sb_ok = (SUCCEEDED(hrSet) && SUCCEEDED(hrSB) && SUCCEEDED(hrCap) && SUCCEEDED(hrApp));
    ok = (sb_ok && ctr_ok && box_ok == 4 && diag_ok == 2);

    scpy(l1, "StateBlk:", sizeof(l1)); scat(l1, sb_ok ? "OK" : "FAIL", sizeof(l1));
    scat(l1, " Ctr:", sizeof(l1));     scat(l1, ctr_ok ? "CYAN" : "MISS", sizeof(l1));

    scpy(l2, "Box4:", sizeof(l2));     scat_u32(l2, (uint32_t)box_ok, sizeof(l2));
    scat(l2, "/4  Diag2:", sizeof(l2)); scat_u32(l2, (uint32_t)diag_ok, sizeof(l2));
    scat(l2, "/2", sizeof(l2));

    scpy(l3, "C=", sizeof(l3)); scat_rgb(l3, pxCtr, sizeof(l3));
    scat(l3, " D=", sizeof(l3)); scat_rgb(l3, pxD1, sizeof(l3));

    scpy(logd, "SB(Set/Cre/Cap/App)=", sizeof(logd));
    scat_u32(logd, (uint32_t)sb_ok, sizeof(logd));
    scat(logd, " Ctr=", sizeof(logd));  scat_rgb(logd, pxCtr, sizeof(logd));
    scat(logd, " Box=", sizeof(logd));  scat_u32(logd, (uint32_t)box_ok, sizeof(logd));
    scat(logd, "/4 Diag=", sizeof(logd)); scat_u32(logd, (uint32_t)diag_ok, sizeof(logd));
    scat(logd, "/2 L=", sizeof(logd));  scat_rgb(logd, pxL, sizeof(logd));
    scat(logd, " D1=", sizeof(logd));   scat_rgb(logd, pxD1, sizeof(logd));
    scat(logd, " D2=", sizeof(logd));   scat_rgb(logd, pxD2, sizeof(logd));

    set_test(1, "2. User Clip Planes (6-Plane + SB)", "2. Clip Planes (6)", ok, l1, l2, l3, logd);
}

/* ============================================================================
 * TEST 3: D3DTADDRESS_BORDER + D3DTSS_BORDERCOLOR (2.8)
 * ============================================================================ */
static void run_test3_border_addr(void) {
    LPDIRECTDRAWSURFACE7 tex = NULL;
    DDSURFACEDESC2 ld;
    tlv_t q[6];
    uint32_t x, y;
    uint32_t pxC = 0, pxL = 0, pxR = 0, pxT = 0, pxB = 0;
    int ctr_ok = 0, brd_ok = 0, ok = 0;
    char l1[44], l2[44], l3[44], logd[192];

    tex = create_argb8888_tex(64u, 64u);
    if (!tex) {
        fill_thumb_solid(1, 0x00401010u);
        set_test(2, "3. D3DTADDRESS_BORDER + Color", "3. Border Address", 0,
                 "Tex CreateSurface failed", "", "", "Failed creating 64x64 ARGB8888 green texture");
        return;
    }

    /* Fill solid bright green (0, 224, 64) = 0xFF00E040 */
    zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
    if (SUCCEEDED(IDirectDrawSurface7_Lock(tex, NULL, &ld, DDLOCK_WAIT, NULL))) {
        for (y = 0; y < 64u; y++) {
            uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
            for (x = 0; x < 64u; x++) row[x] = 0xFF00E040u;
        }
        IDirectDrawSurface7_Unlock(tex, NULL);
    }

    reset_device_states(g_lpDev7);
    IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET, 0xFF101018u, 1.0f, 0);

    IDirect3DDevice7_SetTexture(g_lpDev7, 0, tex);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ADDRESSU, D3DTADDRESS_BORDER);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ADDRESSV, D3DTADDRESS_BORDER);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_BORDERCOLOR, 0xFFFF5018u);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_MAGFILTER, D3DTFG_POINT);
    IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_MINFILTER, D3DTFN_POINT);

    /* Quad with UVs spanning [-0.5, 1.5] across 240x160 viewport */
    q[0].x = 0.0f;           q[0].y = 0.0f;           q[0].z = 0.5f; q[0].rhw = 1.0f; q[0].color = 0xFFFFFFFFu; q[0].u = -0.5f; q[0].v = -0.5f;
    q[1].x = (float)THUMB_W; q[1].y = 0.0f;           q[1].z = 0.5f; q[1].rhw = 1.0f; q[1].color = 0xFFFFFFFFu; q[1].u =  1.5f; q[1].v = -0.5f;
    q[2].x = (float)THUMB_W; q[2].y = (float)THUMB_H; q[2].z = 0.5f; q[2].rhw = 1.0f; q[2].color = 0xFFFFFFFFu; q[2].u =  1.5f; q[2].v =  1.5f;
    q[3] = q[0];
    q[4] = q[2];
    q[5].x = 0.0f;           q[5].y = (float)THUMB_H; q[5].z = 0.5f; q[5].rhw = 1.0f; q[5].color = 0xFFFFFFFFu; q[5].u = -0.5f; q[5].v =  1.5f;

    if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
        IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TLV, q, 6, 0);
        IDirect3DDevice7_EndScene(g_lpDev7);
    }

    IDirect3DDevice7_SetTexture(g_lpDev7, 0, NULL);
    IDirectDrawSurface7_Release(tex);

    zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
    if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
        capture_thumb_from_lock(1, &ld);
        /* Center (u=0.5,v=0.5) -> (120,80) */
        pxC = read_pixel_rgb(&ld, 120u,  80u);
        /* Outer border margins: u=-0.25 (30,80), u=1.25 (210,80), v=-0.25 (120,20), v=1.25 (120,140) */
        pxL = read_pixel_rgb(&ld,  30u,  80u);
        pxR = read_pixel_rgb(&ld, 210u,  80u);
        pxT = read_pixel_rgb(&ld, 120u,  20u);
        pxB = read_pixel_rgb(&ld, 120u, 140u);
        IDirectDrawSurface7_Unlock(g_lpBack, NULL);

        ctr_ok = color_near(pxC, 0, 224, 64, 24);
        {
            uint32_t bp[4] = { pxL, pxR, pxT, pxB };
            int i;
            for (i = 0; i < 4; i++) {
                uint32_t r = (bp[i] >> 16) & 0xFFu;
                uint32_t g = (bp[i] >>  8) & 0xFFu;
                uint32_t b =  bp[i]        & 0xFFu;
                if (r > 220u && g >= 55u && g <= 105u && b < 45u) brd_ok++;
            }
        }
    } else {
        fill_thumb_solid(1, 0x00401010u);
    }

    ok = (ctr_ok && brd_ok == 4);

    scpy(l1, "Center(0.5):", sizeof(l1)); scat(l1, ctr_ok ? "GREEN" : "FAIL", sizeof(l1));
    scat(l1, " Brd:", sizeof(l1));        scat_u32(l1, (uint32_t)brd_ok, sizeof(l1));
    scat(l1, "/4", sizeof(l1));

    scpy(l2, "Ctr=", sizeof(l2)); scat_rgb(l2, pxC, sizeof(l2));
    scpy(l3, "L/T=", sizeof(l3)); scat_rgb(l3, pxL, sizeof(l3));

    scpy(logd, "Ctr(0.5,0.5)=", sizeof(logd)); scat_rgb(logd, pxC, sizeof(logd));
    scat(logd, " Borders=", sizeof(logd));     scat_u32(logd, (uint32_t)brd_ok, sizeof(logd));
    scat(logd, "/4 L=", sizeof(logd));         scat_rgb(logd, pxL, sizeof(logd));
    scat(logd, " R=", sizeof(logd));           scat_rgb(logd, pxR, sizeof(logd));
    scat(logd, " T=", sizeof(logd));           scat_rgb(logd, pxT, sizeof(logd));
    scat(logd, " B=", sizeof(logd));           scat_rgb(logd, pxB, sizeof(logd));

    set_test(2, "3. D3DTADDRESS_BORDER + Color", "3. Border Address", ok, l1, l2, l3, logd);
}

/* ============================================================================
 * TEST 4: Per-Pixel FOGTABLEMODE (2.8, W-Fog Linear + Exp2 on Single Large Quad)
 * ============================================================================ */
static void run_test4_table_fog(void) {
    /*
     * Single 2-triangle planar quad spanning Z = 2.0 (bottom) to Z = 42.0 (top):
     *   y(z) = 1.3482 * z - 17.986  (with WORLD=VIEW=I, PROJ sx=sy=1, zn=1, zf=100)
     *   y_ndc(z) = 1.3482 - 17.986 / z -> py = 80 * (1 - y_ndc(z))
     * Exact perspective-true depths at sample rows (160px tall):
     *   py = 141 -> z =  8.5 (< FOGSTART 10.0) : Linear f=1.00 (pure red), Exp2 f=0.80
     *   py =  44 -> z = 19.9 (~ midpoint 20.0) : Linear f=0.50 (purple),   Exp2 f=0.30
     *   py =  12 -> z = 35.7 (> FOGEND   30.0) : Linear f=0.00 (pure blue),Exp2 f=0.02
     * Left half: D3DFOG_LINEAR (Start=10, End=30). Right half: D3DFOG_EXP2 (Density=0.055).
     */
    static const xyzc_t qLin[6] = {
        { -0.94f *  2.0f, -15.2896f,  2.0f, 0xFFFF2020u },
        { -0.05f *  2.0f, -15.2896f,  2.0f, 0xFFFF2020u },
        { -0.05f * 42.0f,  38.6384f, 42.0f, 0xFFFF2020u },
        { -0.94f *  2.0f, -15.2896f,  2.0f, 0xFFFF2020u },
        { -0.05f * 42.0f,  38.6384f, 42.0f, 0xFFFF2020u },
        { -0.94f * 42.0f,  38.6384f, 42.0f, 0xFFFF2020u }
    };
    static const xyzc_t qExp2[6] = {
        {  0.05f *  2.0f, -15.2896f,  2.0f, 0xFFFF2020u },
        {  0.94f *  2.0f, -15.2896f,  2.0f, 0xFFFF2020u },
        {  0.94f * 42.0f,  38.6384f, 42.0f, 0xFFFF2020u },
        {  0.05f *  2.0f, -15.2896f,  2.0f, 0xFFFF2020u },
        {  0.94f * 42.0f,  38.6384f, 42.0f, 0xFFFF2020u },
        {  0.05f * 42.0f,  38.6384f, 42.0f, 0xFFFF2020u }
    };
    D3DMATRIX mI, mP;
    DDSURFACEDESC2 ld;
    uint32_t linN = 0, linM = 0, linF = 0;
    uint32_t expN = 0, expM = 0, expF = 0;
    int lin_ok = 0, exp_ok = 0, ok = 0;
    char l1[44], l2[44], l3[44], logd[192];

    reset_device_states(g_lpDev7);
    IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET, 0xFF0C1220u, 1.0f, 0);

    mat_ident(&mI);
    mat_persp_custom(&mP, 1.0f, 1.0f, 1.0f, 100.0f);
    IDirect3DDevice7_SetTransform(g_lpDev7, D3DTRANSFORMSTATE_WORLD, &mI);
    IDirect3DDevice7_SetTransform(g_lpDev7, D3DTRANSFORMSTATE_VIEW, &mI);
    IDirect3DDevice7_SetTransform(g_lpDev7, D3DTRANSFORMSTATE_PROJECTION, &mP);

    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGENABLE, TRUE);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGCOLOR, 0xFF2040E0u);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGVERTEXMODE, D3DFOG_NONE);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_RANGEFOGENABLE, FALSE);

    if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
        /* Left quad: Per-pixel Linear W-Fog [10..30] */
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGTABLEMODE, D3DFOG_LINEAR);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGSTART, f2dw(10.0f));
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGEND, f2dw(30.0f));
        IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_XYZC, (LPVOID)qLin, 6, 0);

        /* Right quad: Per-pixel Exp2 W-Fog (density=0.055) */
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGTABLEMODE, D3DFOG_EXP2);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGDENSITY, f2dw(0.055f));
        IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_XYZC, (LPVOID)qExp2, 6, 0);

        IDirect3DDevice7_EndScene(g_lpDev7);
    }

    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGTABLEMODE, D3DFOG_NONE);

    zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
    if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
        uint32_t r, b;
        capture_thumb_from_lock(2, &ld);

        /* Linear samples (left quad, x=60) */
        linN = read_pixel_rgb(&ld, 60u, 141u);
        linM = read_pixel_rgb(&ld, 60u,  44u);
        linF = read_pixel_rgb(&ld, 60u,  12u);

        r = (linN >> 16) & 0xFFu; b = linN & 0xFFu;
        if (r > 220u && b < 60u) lin_ok++;
        r = (linM >> 16) & 0xFFu; b = linM & 0xFFu;
        if (r >= 90u && r <= 180u && b >= 90u && b <= 180u) lin_ok++;
        r = (linF >> 16) & 0xFFu; b = linF & 0xFFu;
        if (r < 60u && b > 200u) lin_ok++;

        /* Exp2 samples (right quad, x=180) */
        expN = read_pixel_rgb(&ld, 180u, 141u);
        expM = read_pixel_rgb(&ld, 180u,  44u);
        expF = read_pixel_rgb(&ld, 180u,  12u);

        r = (expN >> 16) & 0xFFu; b = expN & 0xFFu;
        if (r > 180u && b < 100u) exp_ok++;
        r = (expM >> 16) & 0xFFu; b = expM & 0xFFu;
        if (r >= 65u && r <= 140u && b >= 130u && b <= 205u) exp_ok++;
        r = (expF >> 16) & 0xFFu; b = expF & 0xFFu;
        if (r < 65u && b > 195u) exp_ok++;

        IDirectDrawSurface7_Unlock(g_lpBack, NULL);
    } else {
        fill_thumb_solid(2, 0x00401010u);
    }

    ok = (lin_ok == 3 && exp_ok == 3);

    scpy(l1, "Lin(N/M/F):", sizeof(l1)); scat_u32(l1, (uint32_t)lin_ok, sizeof(l1));
    scat(l1, "/3  Exp2:", sizeof(l1));   scat_u32(l1, (uint32_t)exp_ok, sizeof(l1));
    scat(l1, "/3", sizeof(l1));

    scpy(l2, "LinMid=", sizeof(l2)); scat_rgb(l2, linM, sizeof(l2));
    scpy(l3, "ExpMid=", sizeof(l3)); scat_rgb(l3, expM, sizeof(l3));

    scpy(logd, "Lin=", sizeof(logd));   scat_u32(logd, (uint32_t)lin_ok, sizeof(logd));
    scat(logd, "/3 N=", sizeof(logd));  scat_rgb(logd, linN, sizeof(logd));
    scat(logd, " M=", sizeof(logd));    scat_rgb(logd, linM, sizeof(logd));
    scat(logd, " F=", sizeof(logd));    scat_rgb(logd, linF, sizeof(logd));
    scat(logd, " | Exp2=", sizeof(logd)); scat_u32(logd, (uint32_t)exp_ok, sizeof(logd));
    scat(logd, "/3 N=", sizeof(logd));  scat_rgb(logd, expN, sizeof(logd));
    scat(logd, " M=", sizeof(logd));    scat_rgb(logd, expM, sizeof(logd));
    scat(logd, " F=", sizeof(logd));    scat_rgb(logd, expF, sizeof(logd));

    set_test(3, "4. Per-Pixel W-Fog (Lin + Exp2)", "4. W-Fog Lin+Exp2", ok, l1, l2, l3, logd);
}

/* ============================================================================
 * TEST 5: Unlit Vertex Specular (2.8, SPECULARENABLE OFF vs ON)
 * ============================================================================ */
static void run_test5_unlit_specular(void) {
    static const tlvs_t qLeft[6] = {
        {  16.0f,  20.0f, 0.5f, 1.0f, 0xFFC00000u, 0xFF00E000u },
        { 112.0f,  20.0f, 0.5f, 1.0f, 0xFFC00000u, 0xFF00E000u },
        { 112.0f, 140.0f, 0.5f, 1.0f, 0xFFC00000u, 0xFF00E000u },
        {  16.0f,  20.0f, 0.5f, 1.0f, 0xFFC00000u, 0xFF00E000u },
        { 112.0f, 140.0f, 0.5f, 1.0f, 0xFFC00000u, 0xFF00E000u },
        {  16.0f, 140.0f, 0.5f, 1.0f, 0xFFC00000u, 0xFF00E000u }
    };
    static const tlvs_t qRight[6] = {
        { 128.0f,  20.0f, 0.5f, 1.0f, 0xFFC00000u, 0xFF00E000u },
        { 224.0f,  20.0f, 0.5f, 1.0f, 0xFFC00000u, 0xFF00E000u },
        { 224.0f, 140.0f, 0.5f, 1.0f, 0xFFC00000u, 0xFF00E000u },
        { 128.0f,  20.0f, 0.5f, 1.0f, 0xFFC00000u, 0xFF00E000u },
        { 224.0f, 140.0f, 0.5f, 1.0f, 0xFFC00000u, 0xFF00E000u },
        { 128.0f, 140.0f, 0.5f, 1.0f, 0xFFC00000u, 0xFF00E000u }
    };
    DDSURFACEDESC2 ld;
    uint32_t pxL = 0, pxR = 0;
    int off_ok = 0, on_ok = 0, ok = 0;
    char l1[44], l2[44], l3[44], logd[192];

    reset_device_states(g_lpDev7);
    IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET, 0xFF141820u, 1.0f, 0);

    if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
        /* Left quad: SPECULARENABLE = FALSE -> pure red (192, 0, 0) */
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_SPECULARENABLE, FALSE);
        IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TLVS, (LPVOID)qLeft, 6, 0);

        /* Right quad: SPECULARENABLE = TRUE -> yellow (192, 224, 0) */
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_SPECULARENABLE, TRUE);
        IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TLVS, (LPVOID)qRight, 6, 0);

        IDirect3DDevice7_EndScene(g_lpDev7);
    }

    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_SPECULARENABLE, FALSE);

    zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
    if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
        uint32_t r, g, b;
        capture_thumb_from_lock(3, &ld);

        pxL = read_pixel_rgb(&ld,  64u, 80u);
        pxR = read_pixel_rgb(&ld, 176u, 80u);
        IDirectDrawSurface7_Unlock(g_lpBack, NULL);

        r = (pxL >> 16) & 0xFFu; g = (pxL >> 8) & 0xFFu; b = pxL & 0xFFu;
        off_ok = (r > 170u && g < 25u && b < 25u);

        r = (pxR >> 16) & 0xFFu; g = (pxR >> 8) & 0xFFu; b = pxR & 0xFFu;
        on_ok = (r > 170u && g > 190u && b < 25u);
    } else {
        fill_thumb_solid(3, 0x00401010u);
    }

    ok = (off_ok && on_ok);

    scpy(l1, "OFF:", sizeof(l1)); scat(l1, off_ok ? "RED" : "FAIL", sizeof(l1));
    scat(l1, "   ON:", sizeof(l1)); scat(l1, on_ok ? "YELLOW" : "FAIL", sizeof(l1));
    scpy(l2, "L(OFF)=", sizeof(l2)); scat_rgb(l2, pxL, sizeof(l2));
    scpy(l3, "R(ON) =", sizeof(l3)); scat_rgb(l3, pxR, sizeof(l3));

    scpy(logd, "SpecOFF=", sizeof(logd)); scat_rgb(logd, pxL, sizeof(logd));
    scat(logd, off_ok ? "(OK)" : "(FAIL)", sizeof(logd));
    scat(logd, " SpecON=", sizeof(logd)); scat_rgb(logd, pxR, sizeof(logd));
    scat(logd, on_ok ? "(OK)" : "(FAIL)", sizeof(logd));

    set_test(4, "5. Unlit Vertex Specular (OFF/ON)", "5. Unlit Specular", ok, l1, l2, l3, logd);
}

/* ============================================================================
 * TEST 6: Cylindrical WRAP0 + D3DFILL_POINT + COLORKEYBLENDENABLE (2.8)
 * ============================================================================ */
static int find_bright_white_near(const DDSURFACEDESC2 *ld, int cx, int cy) {
    int dx, dy;
    for (dy = -2; dy <= 2; dy++) {
        int y = cy + dy;
        if (y < 0 || y >= THUMB_H) continue;
        for (dx = -2; dx <= 2; dx++) {
            int x = cx + dx;
            uint32_t px, r, g, b;
            if (x < 0 || x >= THUMB_W) continue;
            px = read_pixel_rgb(ld, (uint32_t)x, (uint32_t)y);
            r = (px >> 16) & 0xFFu; g = (px >> 8) & 0xFFu; b = px & 0xFFu;
            if (r > 220u && g > 220u && b > 220u) return 1;
        }
    }
    return 0;
}

static void run_test6_wrap_point_ckb(void) {
    LPDIRECTDRAWSURFACE7 texWrap = NULL;
    LPDIRECTDRAWSURFACE7 texCK   = NULL;
    DDSURFACEDESC2 ld;
    DDCOLORKEY ck;
    tlv_t qTop[6], qBot[6], qCK[6], ptTri[3];
    uint32_t x, y;
    uint32_t pxNoWrap = 0, pxWrap = 0, pxPtMid = 0, pxCKOut = 0, pxCKIn = 0;
    HRESULT hrPt = E_FAIL;
    int nowrap_ok = 0, wrap_ok = 0, pt_verts = 0, pt_hollow = 0, ckb_ok = 0, ok = 0;
    char l1[44], l2[44], l3[44], logd[192];

    texWrap = create_argb8888_tex(64u, 64u);
    texCK   = create_rgb565_tex(32u, 32u);
    if (!texWrap || !texCK) {
        if (texWrap) IDirectDrawSurface7_Release(texWrap);
        if (texCK)   IDirectDrawSurface7_Release(texCK);
        fill_thumb_solid(4, 0x00401010u);
        set_test(5, "6. WRAP0 + PointFill + CKBlend", "6. Wrap0+Pt+CKB", 0,
                 "Texture create failed", "", "", "Failed creating WRAP0 / CK textures");
        return;
    }

    /* Horizontal stripe texture: u in [0..0.2) & (0.8..1] = cyan, u in [0.3..0.7] = red */
    zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
    if (SUCCEEDED(IDirectDrawSurface7_Lock(texWrap, NULL, &ld, DDLOCK_WAIT, NULL))) {
        for (y = 0; y < 64u; y++) {
            uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
            for (x = 0; x < 64u; x++) {
                if (x < 13u || x >= 51u)      row[x] = 0xFF00E8FFu; /* Bright cyan */
                else if (x >= 19u && x < 45u) row[x] = 0xFFFF2020u; /* Bright red */
                else                          row[x] = 0xFFE0B020u; /* Transition band */
            }
        }
        IDirectDrawSurface7_Unlock(texWrap, NULL);
    }

    /* RGB565 colorkey cutout texture: magenta (0xF81F) border, gold (0xFEC0) inner 16x16 */
    zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
    if (SUCCEEDED(IDirectDrawSurface7_Lock(texCK, NULL, &ld, DDLOCK_WAIT, NULL))) {
        for (y = 0; y < 32u; y++) {
            uint16_t *row = (uint16_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
            for (x = 0; x < 32u; x++) {
                int inside = (x >= 8u && x < 24u && y >= 8u && y < 24u);
                row[x] = inside ? 0xFEC0u : 0xF81Fu;
            }
        }
        IDirectDrawSurface7_Unlock(texCK, NULL);
    }
    ck.dwColorSpaceLowValue  = 0xF81Fu;
    ck.dwColorSpaceHighValue = 0xF81Fu;
    IDirectDrawSurface7_SetColorKey(texCK, DDCKEY_SRCBLT, &ck);

    /* Top-left quad: WRAP0=0, u0=0.90 -> u1=0.10 (samples u=0.5 RED at center) */
    qTop[0].x =  10.0f; qTop[0].y =  12.0f; qTop[0].z = 0.5f; qTop[0].rhw = 1.0f; qTop[0].color = 0xFFFFFFFFu; qTop[0].u = 0.90f; qTop[0].v = 0.0f;
    qTop[1].x = 154.0f; qTop[1].y =  12.0f; qTop[1].z = 0.5f; qTop[1].rhw = 1.0f; qTop[1].color = 0xFFFFFFFFu; qTop[1].u = 0.10f; qTop[1].v = 0.0f;
    qTop[2].x = 154.0f; qTop[2].y =  74.0f; qTop[2].z = 0.5f; qTop[2].rhw = 1.0f; qTop[2].color = 0xFFFFFFFFu; qTop[2].u = 0.10f; qTop[2].v = 1.0f;
    qTop[3] = qTop[0]; qTop[4] = qTop[2];
    qTop[5].x =  10.0f; qTop[5].y =  74.0f; qTop[5].z = 0.5f; qTop[5].rhw = 1.0f; qTop[5].color = 0xFFFFFFFFu; qTop[5].u = 0.90f; qTop[5].v = 1.0f;

    /* Bottom-left quad: WRAP0=D3DWRAP_U, u0=0.90 -> u1=0.10 (samples u=0.0 CYAN at center!) */
    qBot[0].x =  10.0f; qBot[0].y =  86.0f; qBot[0].z = 0.5f; qBot[0].rhw = 1.0f; qBot[0].color = 0xFFFFFFFFu; qBot[0].u = 0.90f; qBot[0].v = 0.0f;
    qBot[1].x = 154.0f; qBot[1].y =  86.0f; qBot[1].z = 0.5f; qBot[1].rhw = 1.0f; qBot[1].color = 0xFFFFFFFFu; qBot[1].u = 0.10f; qBot[1].v = 0.0f;
    qBot[2].x = 154.0f; qBot[2].y = 148.0f; qBot[2].z = 0.5f; qBot[2].rhw = 1.0f; qBot[2].color = 0xFFFFFFFFu; qBot[2].u = 0.10f; qBot[2].v = 1.0f;
    qBot[3] = qBot[0]; qBot[4] = qBot[2];
    qBot[5].x =  10.0f; qBot[5].y = 148.0f; qBot[5].z = 0.5f; qBot[5].rhw = 1.0f; qBot[5].color = 0xFFFFFFFFu; qBot[5].u = 0.90f; qBot[5].v = 1.0f;

    /* Top-right bright white D3DFILL_POINT triangle */
    ptTri[0].x = 198.0f; ptTri[0].y = 22.0f; ptTri[0].z = 0.5f; ptTri[0].rhw = 1.0f; ptTri[0].color = 0xFFFFFFFFu; ptTri[0].u = 0.0f; ptTri[0].v = 0.0f;
    ptTri[1].x = 224.0f; ptTri[1].y = 64.0f; ptTri[1].z = 0.5f; ptTri[1].rhw = 1.0f; ptTri[1].color = 0xFFFFFFFFu; ptTri[1].u = 0.0f; ptTri[1].v = 0.0f;
    ptTri[2].x = 172.0f; ptTri[2].y = 64.0f; ptTri[2].z = 0.5f; ptTri[2].rhw = 1.0f; ptTri[2].color = 0xFFFFFFFFu; ptTri[2].u = 0.0f; ptTri[2].v = 0.0f;

    /* Bottom-right COLORKEYBLENDENABLE quad */
    qCK[0].x = 168.0f; qCK[0].y =  88.0f; qCK[0].z = 0.5f; qCK[0].rhw = 1.0f; qCK[0].color = 0xFFFFFFFFu; qCK[0].u = 0.0f; qCK[0].v = 0.0f;
    qCK[1].x = 228.0f; qCK[1].y =  88.0f; qCK[1].z = 0.5f; qCK[1].rhw = 1.0f; qCK[1].color = 0xFFFFFFFFu; qCK[1].u = 1.0f; qCK[1].v = 0.0f;
    qCK[2].x = 228.0f; qCK[2].y = 148.0f; qCK[2].z = 0.5f; qCK[2].rhw = 1.0f; qCK[2].color = 0xFFFFFFFFu; qCK[2].u = 1.0f; qCK[2].v = 1.0f;
    qCK[3] = qCK[0]; qCK[4] = qCK[2];
    qCK[5].x = 168.0f; qCK[5].y = 148.0f; qCK[5].z = 0.5f; qCK[5].rhw = 1.0f; qCK[5].color = 0xFFFFFFFFu; qCK[5].u = 0.0f; qCK[5].v = 1.0f;

    reset_device_states(g_lpDev7);
    IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET, 0xFF101824u, 1.0f, 0);

    if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
        /* 1. WRAP0 = 0 reference vs WRAP0 = D3DWRAP_U */
        IDirect3DDevice7_SetTexture(g_lpDev7, 0, texWrap);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ADDRESSU, D3DTADDRESS_WRAP);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ADDRESSV, D3DTADDRESS_WRAP);

        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_WRAP0, 0u);
        IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TLV, qTop, 6, 0);

        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_WRAP0, D3DWRAP_U);
        IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TLV, qBot, 6, 0);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_WRAP0, 0u);

        /* 2. D3DFILL_POINT white triangle on top-right */
        IDirect3DDevice7_SetTexture(g_lpDev7, 0, NULL);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FILLMODE, D3DFILL_POINT);
        hrPt = IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TLV, ptTri, 3, 0);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FILLMODE, D3DFILL_SOLID);

        /* 3. COLORKEYBLENDENABLE cutout on bottom-right over a vivid blue backdrop
         *    with ALPHABLENDENABLE=FALSE (genuinely tests driver COLORKEYBLENDENABLE path!) */
        {
            tlv_t qBg[6];
            qBg[0].x = 166.0f; qBg[0].y =  86.0f; qBg[0].z = 0.5f; qBg[0].rhw = 1.0f; qBg[0].color = 0xFF003CDCu; qBg[0].u = 0.0f; qBg[0].v = 0.0f;
            qBg[1].x = 230.0f; qBg[1].y =  86.0f; qBg[1].z = 0.5f; qBg[1].rhw = 1.0f; qBg[1].color = 0xFF003CDCu; qBg[1].u = 0.0f; qBg[1].v = 0.0f;
            qBg[2].x = 230.0f; qBg[2].y = 150.0f; qBg[2].z = 0.5f; qBg[2].rhw = 1.0f; qBg[2].color = 0xFF003CDCu; qBg[2].u = 0.0f; qBg[2].v = 0.0f;
            qBg[3] = qBg[0]; qBg[4] = qBg[2];
            qBg[5].x = 166.0f; qBg[5].y = 150.0f; qBg[5].z = 0.5f; qBg[5].rhw = 1.0f; qBg[5].color = 0xFF003CDCu; qBg[5].u = 0.0f; qBg[5].v = 0.0f;
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TLV, qBg, 6, 0);
        }
        IDirect3DDevice7_SetTexture(g_lpDev7, 0, texCK);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_MAGFILTER, D3DTFG_LINEAR);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_MINFILTER, D3DTFN_LINEAR);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_SRCBLEND, D3DBLEND_ONE);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_DESTBLEND, D3DBLEND_ZERO);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_COLORKEYENABLE, TRUE);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_COLORKEYBLENDENABLE, TRUE);
        IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TLV, qCK, 6, 0);

        IDirect3DDevice7_EndScene(g_lpDev7);
    }

    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_COLORKEYBLENDENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_COLORKEYENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FILLMODE, D3DFILL_SOLID);
    IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_WRAP0, 0u);
    IDirect3DDevice7_SetTexture(g_lpDev7, 0, NULL);
    IDirectDrawSurface7_Release(texWrap);
    IDirectDrawSurface7_Release(texCK);

    zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
    if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
        uint32_t r, g, b;
        capture_thumb_from_lock(4, &ld);

        pxNoWrap = read_pixel_rgb(&ld,  82u,  43u);
        pxWrap   = read_pixel_rgb(&ld,  82u, 117u);
        pxPtMid  = read_pixel_rgb(&ld, 198u,  50u);
        pxCKOut  = read_pixel_rgb(&ld, 174u,  94u);
        pxCKIn   = read_pixel_rgb(&ld, 198u, 118u);

        r = (pxNoWrap >> 16) & 0xFFu; g = (pxNoWrap >> 8) & 0xFFu; b = pxNoWrap & 0xFFu;
        nowrap_ok = (r > 210u && g < 60u && b < 60u);

        r = (pxWrap >> 16) & 0xFFu; g = (pxWrap >> 8) & 0xFFu; b = pxWrap & 0xFFu;
        wrap_ok = (r < 40u && g > 190u && b > 210u);

        pt_verts += find_bright_white_near(&ld, 198, 22);
        pt_verts += find_bright_white_near(&ld, 224, 64);
        pt_verts += find_bright_white_near(&ld, 172, 64);
        pt_hollow = color_near(pxPtMid, 16, 24, 36, 18);

        {
            int out_bg = color_near(pxCKOut, 0, 60, 220, 28);
            uint32_t cr = (pxCKIn >> 16) & 0xFFu;
            uint32_t cg = (pxCKIn >>  8) & 0xFFu;
            uint32_t cb =  pxCKIn        & 0xFFu;
            int seam_blend = 0;
            uint32_t sx;
            for (sx = 180u; sx <= 186u; sx++) {
                uint32_t sp = read_pixel_rgb(&ld, sx, 118u);
                uint32_t sr = (sp >> 16) & 0xFFu;
                uint32_t sb =  sp        & 0xFFu;
                /* Blended fringe mixes gold R > 30 with blue backdrop B > 45 (impossible without SRCALPHA blend!) */
                if (sr > 30u && sr < 220u && sb > 45u && sb < 195u) {
                    seam_blend = 1;
                    break;
                }
            }
            ckb_ok = (out_bg && cr > 200u && cg > 165u && cb < 50u && seam_blend);
        }

        IDirectDrawSurface7_Unlock(g_lpBack, NULL);
    } else {
        fill_thumb_solid(4, 0x00401010u);
    }

    ok = (nowrap_ok && wrap_ok && SUCCEEDED(hrPt) && pt_verts == 3 && pt_hollow && ckb_ok);

    scpy(l1, "WrapU:", sizeof(l1));  scat(l1, wrap_ok ? "CYAN" : "FAIL", sizeof(l1));
    scat(l1, " Ref:", sizeof(l1));   scat(l1, nowrap_ok ? "RED" : "FAIL", sizeof(l1));

    scpy(l2, "PtFill:", sizeof(l2)); scat_u32(l2, (uint32_t)pt_verts, sizeof(l2));
    scat(l2, "/3 Hol:", sizeof(l2)); scat(l2, pt_hollow ? "Y" : "N", sizeof(l2));
    scat(l2, " CKB:", sizeof(l2));   scat(l2, ckb_ok ? "OK" : "NO", sizeof(l2));

    scpy(l3, "Wrap=", sizeof(l3));   scat_rgb(l3, pxWrap, sizeof(l3));

    scpy(logd, "NoWrap=", sizeof(logd)); scat_rgb(logd, pxNoWrap, sizeof(logd));
    scat(logd, " WrapU=", sizeof(logd)); scat_rgb(logd, pxWrap, sizeof(logd));
    scat(logd, " Pt=", sizeof(logd));    scat_u32(logd, (uint32_t)pt_verts, sizeof(logd));
    scat(logd, "/3 Hol=", sizeof(logd)); scat_u32(logd, (uint32_t)pt_hollow, sizeof(logd));
    scat(logd, " CKOut=", sizeof(logd)); scat_rgb(logd, pxCKOut, sizeof(logd));
    scat(logd, " CKIn=", sizeof(logd));  scat_rgb(logd, pxCKIn, sizeof(logd));

    set_test(5, "6. WRAP0 + PointFill + CKBlend", "6. Wrap0+Pt+CKB", ok, l1, l2, l3, logd);
}

/* ============================================================================
 * TEST 7: Windowed 3D Clipping (2.9, IDirectDrawClipper + Yellow Sibling)
 * ============================================================================ */
static LRESULT CALLBACK T7OcclWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_ERASEBKGND) {
        RECT rc;
        HBRUSH br = CreateSolidBrush(RGB(255, 255, 0));
        GetClientRect(hwnd, &rc);
        FillRect((HDC)wp, &rc, br);
        DeleteObject(br);
        return 1;
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        RECT rc;
        HDC hdc = BeginPaint(hwnd, &ps);
        HBRUSH br = CreateSolidBrush(RGB(255, 255, 0));
        GetClientRect(hwnd, &rc);
        FillRect(hdc, &rc, br);
        DeleteObject(br);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK T7HostWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_ERASEBKGND) {
        RECT rc;
        HBRUSH br = CreateSolidBrush(RGB(24, 24, 32));
        GetClientRect(hwnd, &rc);
        FillRect((HDC)wp, &rc, br);
        DeleteObject(br);
        return 1;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static void run_test7_windowed_clipper(void) {
    static const tlv_t tri[3] = {
        { 115.0f,  26.0f, 0.5f, 1.0f, 0xFF20F040u, 0.0f, 0.0f },
        { 198.0f, 134.0f, 0.5f, 1.0f, 0xFF20F040u, 0.0f, 0.0f },
        {  42.0f, 134.0f, 0.5f, 1.0f, 0xFF20F040u, 0.0f, 0.0f }
    };
    WNDCLASSA wcH, wcO;
    HINSTANCE hInst = GetModuleHandleA(NULL);
    HWND hostWnd = NULL, occlWnd = NULL;
    LPDIRECTDRAWCLIPPER clipper = NULL;
    RECT rcHost = { 80, 80, 80 + THUMB_W, 80 + THUMB_H };
    DDSURFACEDESC2 ld;
    HRESULT hrBlt = E_FAIL;
    uint32_t pxBlue1 = 0, pxBlue2 = 0, pxBlue3 = 0, pxTri = 0, pxYelSample = 0, pxLeak = 0;
    uint32_t blue_ok = 0, yel_tot = 0, yel_ok = 0;
    int tri_ok = 0, read_ok = 0, ok = 0;
    char l1[44], l2[44], l3[44], logd[192];

    if (!g_lpPrimary || !g_lpBack || !g_lpDev7) {
        fill_thumb_solid(5, 0x00401010u);
        set_test(6, "7. Windowed 3D Clipping (Clipper)", "7. Windowed Clipper", 0,
                 "Primary/Back/Dev missing", "", "", "Missing primary/backbuffer/device");
        return;
    }

    zmem(&wcH, sizeof(wcH));
    wcH.lpfnWndProc   = T7HostWndProc;
    wcH.hInstance     = hInst;
    wcH.lpszClassName = "VioGpuT7Host";
    RegisterClassA(&wcH);

    zmem(&wcO, sizeof(wcO));
    wcO.lpfnWndProc   = T7OcclWndProc;
    wcO.hInstance     = hInst;
    wcO.lpszClassName = "VioGpuT7Occl";
    RegisterClassA(&wcO);

    /* Create dedicated 240x160 host window and 120x160 topmost yellow sibling covering RIGHT half */
    hostWnd = CreateWindowExA(WS_EX_TOPMOST, "VioGpuT7Host", "",
                              WS_POPUP | WS_VISIBLE,
                              rcHost.left, rcHost.top, THUMB_W, THUMB_H,
                              NULL, NULL, hInst, NULL);
    occlWnd = CreateWindowExA(WS_EX_TOPMOST, "VioGpuT7Occl", "",
                              WS_POPUP | WS_VISIBLE,
                              rcHost.left + (THUMB_W / 2), rcHost.top, THUMB_W / 2, THUMB_H,
                              NULL, NULL, hInst, NULL);

    if (hostWnd && occlWnd) {
        /* Guarantee occlWnd is strictly above hostWnd in Z-order, both topmost */
        SetWindowPos(occlWnd, HWND_TOPMOST,
                     rcHost.left + (THUMB_W / 2), rcHost.top, THUMB_W / 2, THUMB_H,
                     SWP_SHOWWINDOW | SWP_NOACTIVATE);
        SetWindowPos(hostWnd, occlWnd,
                     rcHost.left, rcHost.top, THUMB_W, THUMB_H,
                     SWP_SHOWWINDOW | SWP_NOACTIVATE);

        UpdateWindow(hostWnd);
        UpdateWindow(occlWnd);
        pump_messages();
        Sleep(70);
        UpdateWindow(occlWnd);
        pump_messages();
        GdiFlush();

        /* Render vivid blue 3D backbuffer + green triangle spanning across midpoint */
        reset_device_states(g_lpDev7);
        IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET, 0xFF1040FFu, 1.0f, 0);
        if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TLV, (LPVOID)tri, 3, 0);
            IDirect3DDevice7_EndScene(g_lpDev7);
        }

        /* Attach IDirectDrawClipper bound to hostWnd onto Primary and Blt */
        if (SUCCEEDED(IDirectDraw7_CreateClipper(g_lpDD7, 0, &clipper, NULL)) && clipper) {
            IDirectDrawClipper_SetHWnd(clipper, 0, hostWnd);
            IDirectDrawSurface7_SetClipper(g_lpPrimary, clipper);
            hrBlt = IDirectDrawSurface7_Blt(g_lpPrimary, &rcHost, g_lpBack, NULL, DDBLT_WAIT, NULL);
            IDirectDrawSurface7_SetClipper(g_lpPrimary, NULL);
            IDirectDrawClipper_Release(clipper);
            clipper = NULL;
        }

        /* Read back composite desktop/primary pixels inside rcHost */
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpPrimary, &rcHost, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
            uint32_t sx, sy;
            read_ok = 1;
            capture_thumb_from_lock(5, &ld);

            pxBlue1 = read_pixel_rgb(&ld,  24u,  30u);
            pxBlue2 = read_pixel_rgb(&ld,  24u, 130u);
            pxBlue3 = read_pixel_rgb(&ld,  96u,  20u);
            pxTri   = read_pixel_rgb(&ld,  96u, 104u);
            pxYelSample = read_pixel_rgb(&ld, 180u, 80u);

            int has_leak = 0;
            for (sy = 10u; sy <= 150u; sy += 14u) {
                for (sx = 126u; sx <= 234u; sx += 12u) {
                    uint32_t px = read_pixel_rgb(&ld, sx, sy);
                    uint32_t r = (px >> 16) & 0xFFu;
                    uint32_t g = (px >>  8) & 0xFFu;
                    uint32_t b =  px        & 0xFFu;
                    yel_tot++;
                    if (r > 230u && g > 230u && b < 30u) {
                        yel_ok++;
                    } else if (!has_leak) {
                        pxLeak = px;
                        has_leak = 1;
                    }
                }
            }
            IDirectDrawSurface7_Unlock(g_lpPrimary, &rcHost);
        } else {
            /* Fallback via GetDC(NULL) if primary sub-rect lock is unavailable */
            HDC scrDC = GetDC(NULL);
            if (scrDC) {
                uint32_t sx, sy;
                read_ok = 1;
                for (sy = 0; sy < THUMB_H; sy++) {
                    uint32_t *drow = g_thumbs[5] + (THUMB_H - 1u - sy) * THUMB_W;
                    for (sx = 0; sx < THUMB_W; sx++) {
                        COLORREF c = GetPixel(scrDC, rcHost.left + (int)sx, rcHost.top + (int)sy);
                        drow[sx] = ((uint32_t)GetRValue(c) << 16) |
                                   ((uint32_t)GetGValue(c) <<  8) |
                                    (uint32_t)GetBValue(c);
                    }
                }
                g_thumb_valid[5] = 1;
                ReleaseDC(NULL, scrDC);

                pxBlue1 = g_thumbs[5][(THUMB_H - 1u -  30u) * THUMB_W +  24u];
                pxBlue2 = g_thumbs[5][(THUMB_H - 1u - 130u) * THUMB_W +  24u];
                pxBlue3 = g_thumbs[5][(THUMB_H - 1u -  20u) * THUMB_W +  96u];
                pxTri   = g_thumbs[5][(THUMB_H - 1u - 104u) * THUMB_W +  96u];
                pxYelSample = g_thumbs[5][(THUMB_H - 1u - 80u) * THUMB_W + 180u];

                {
                    int has_leak = 0;
                    for (sy = 10u; sy <= 150u; sy += 14u) {
                        for (sx = 126u; sx <= 234u; sx += 12u) {
                            uint32_t px = g_thumbs[5][(THUMB_H - 1u - sy) * THUMB_W + sx];
                            uint32_t r = (px >> 16) & 0xFFu;
                            uint32_t g = (px >>  8) & 0xFFu;
                            uint32_t b =  px        & 0xFFu;
                            yel_tot++;
                            if (r > 230u && g > 230u && b < 30u) {
                                yel_ok++;
                            } else if (!has_leak) {
                                pxLeak = px;
                                has_leak = 1;
                            }
                        }
                    }
                }
            }
        }
    }

    if (occlWnd) DestroyWindow(occlWnd);
    if (hostWnd) DestroyWindow(hostWnd);
    pump_messages();

    if (read_ok) {
        uint32_t bp[3] = { pxBlue1, pxBlue2, pxBlue3 };
        int i;
        for (i = 0; i < 3; i++) {
            uint32_t r = (bp[i] >> 16) & 0xFFu;
            uint32_t b =  bp[i]        & 0xFFu;
            if (b > 200u && r < 50u) blue_ok++;
        }
        {
            uint32_t r = (pxTri >> 16) & 0xFFu;
            uint32_t g = (pxTri >>  8) & 0xFFu;
            uint32_t b =  pxTri        & 0xFFu;
            tri_ok = (g > 180u && r < 70u && b < 90u);
        }
    } else {
        fill_thumb_solid(5, 0x00401010u);
    }

    ok = (SUCCEEDED(hrBlt) && read_ok && blue_ok == 3u && tri_ok &&
          yel_tot > 0u && yel_ok == yel_tot);

    scpy(l1, "Left3D:", sizeof(l1));  scat_u32(l1, blue_ok, sizeof(l1));
    scat(l1, "/3 Tri:", sizeof(l1));  scat(l1, tri_ok ? "GRN" : "NO", sizeof(l1));

    scpy(l2, "RightYel:", sizeof(l2)); scat_u32(l2, yel_ok, sizeof(l2));
    scat(l2, "/", sizeof(l2));         scat_u32(l2, yel_tot, sizeof(l2));
    scat(l2, (yel_ok == yel_tot && yel_tot > 0u) ? " 0-LEAK" : " LEAK!", sizeof(l2));

    scpy(l3, "L=", sizeof(l3)); scat_rgb(l3, pxBlue1, sizeof(l3));
    scat(l3, " R=", sizeof(l3)); scat_rgb(l3, pxYelSample, sizeof(l3));

    scpy(logd, "Blt=", sizeof(logd));    scat_hex(logd, (uint32_t)hrBlt, sizeof(logd));
    scat(logd, " LeftBlue=", sizeof(logd)); scat_u32(logd, blue_ok, sizeof(logd));
    scat(logd, "/3 Tri=", sizeof(logd)); scat_rgb(logd, pxTri, sizeof(logd));
    scat(logd, " OcclYel=", sizeof(logd)); scat_u32(logd, yel_ok, sizeof(logd));
    scat(logd, "/", sizeof(logd));       scat_u32(logd, yel_tot, sizeof(logd));
    scat(logd, " L=", sizeof(logd));     scat_rgb(logd, pxBlue1, sizeof(logd));
    scat(logd, " R=", sizeof(logd));     scat_rgb(logd, pxYelSample, sizeof(logd));
    if (yel_ok != yel_tot) {
        scat(logd, " FirstLeak=", sizeof(logd));
        scat_rgb(logd, pxLeak, sizeof(logd));
    }

    set_test(6, "7. Windowed 3D Clipping (Clipper)", "7. Windowed Clipper", ok, l1, l2, l3, logd);
}

/* ============================================================================
 * TEST 8: DirectDraw YUV FourCC Blt (2.9: YUY2, UYVY, YV12, I420 1:1 & 2x)
 * ============================================================================ */
static void fill_yuv_bars(const DDSURFACEDESC2 *ld, DWORD fcc) {
    /* BT.601 studio-swing 4 vertical bars: Red, Green, Blue, White */
    static const uint8_t barY[4] = {  81u, 145u,  41u, 235u };
    static const uint8_t barU[4] = {  90u,  54u, 240u, 128u };
    static const uint8_t barV[4] = { 240u,  34u, 110u, 128u };
    uint8_t *base = (uint8_t *)ld->lpSurface;
    uint32_t pitch = (ld->lPitch > 0) ? (uint32_t)ld->lPitch : ((fcc == FOURCC_YUY2 || fcc == FOURCC_UYVY) ? 128u : 64u);
    uint32_t x, y;

    if (fcc == FOURCC_YUY2 || fcc == FOURCC_UYVY) {
        for (y = 0; y < 64u; y++) {
            uint8_t *row = base + y * pitch;
            for (x = 0; x < 64u; x += 2u) {
                uint32_t b = x >> 4;
                if (fcc == FOURCC_YUY2) {
                    row[x * 2u + 0u] = barY[b];
                    row[x * 2u + 1u] = barU[b];
                    row[x * 2u + 2u] = barY[b];
                    row[x * 2u + 3u] = barV[b];
                } else {
                    row[x * 2u + 0u] = barU[b];
                    row[x * 2u + 1u] = barY[b];
                    row[x * 2u + 2u] = barV[b];
                    row[x * 2u + 3u] = barY[b];
                }
            }
        }
    } else {
        /* Planar 4:2:0: Y (64x64), then V+U (YV12) or U+V (I420) at chroma stride = pitch/2 */
        uint32_t uv_pitch = pitch / 2u;
        uint8_t *p1 = base + pitch * 64u;
        uint8_t *p2 = p1 + uv_pitch * 32u;
        uint8_t *u_plane = (fcc == FOURCC_I420) ? p1 : p2;
        uint8_t *v_plane = (fcc == FOURCC_YV12) ? p1 : p2;

        for (y = 0; y < 64u; y++) {
            uint8_t *yrow = base + y * pitch;
            for (x = 0; x < 64u; x++) {
                yrow[x] = barY[x >> 4];
            }
        }
        for (y = 0; y < 32u; y++) {
            uint8_t *urow = u_plane + y * uv_pitch;
            uint8_t *vrow = v_plane + y * uv_pitch;
            for (x = 0; x < 32u; x++) {
                uint32_t b = x >> 3;
                urow[x] = barU[b];
                vrow[x] = barV[b];
            }
        }
    }
}

static void clear_rgb_surface(LPDIRECTDRAWSURFACE7 surf) {
    DDBLTFX fx;
    zmem(&fx, sizeof(fx));
    fx.dwSize = sizeof(fx);
    fx.dwFillColor = 0u;
    if (FAILED(IDirectDrawSurface7_Blt(surf, NULL, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx))) {
        DDSURFACEDESC2 ld;
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(surf, NULL, &ld, DDLOCK_WAIT, NULL))) {
            uint32_t y;
            for (y = 0; y < ld.dwHeight; y++) {
                zmem((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch,
                     ld.dwWidth * (ld.ddpfPixelFormat.dwRGBBitCount / 8u));
            }
            IDirectDrawSurface7_Unlock(surf, NULL);
        }
    }
}

static void run_test8_yuv_fourcc(void) {
    static const DWORD fccs[4] = { FOURCC_YUY2, FOURCC_UYVY, FOURCC_YV12, FOURCC_I420 };
    static const uint32_t expRGB[4][3] = {
        { 255u,   0u,   0u }, /* Red */
        {   0u, 255u,   0u }, /* Green */
        {   0u,   0u, 255u }, /* Blue */
        { 255u, 255u, 255u }  /* White */
    };
    LPDIRECTDRAWSURFACE7 rgbDst = NULL;
    DDSURFACEDESC2 ddsd, ld;
    uint32_t total_ok = 0, total_1x = 0, total_2x = 0;
    int fmts_passed = 0;
    int f;
    char l1[44], l2[44], l3[44], logd[192];

    fill_thumb_solid(6, 0x00141820u);

    /* Create 128x64 RGB offscreen destination matching desktop pixel format */
    zmem(&ddsd, sizeof(ddsd));
    ddsd.dwSize  = sizeof(ddsd);
    ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
    ddsd.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_VIDEOMEMORY;
    ddsd.dwWidth  = 128u;
    ddsd.dwHeight =  64u;
    if (FAILED(IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &rgbDst, NULL)) || !rgbDst) {
        set_test(7, "8. DirectDraw YUV FourCC Blt", "8. YUV FourCC Blt", 0,
                 "RGB dst create failed", "", "", "Failed creating 128x64 RGB destination");
        return;
    }

    logd[0] = '\0';
    for (f = 0; f < 4; f++) {
        LPDIRECTDRAWSURFACE7 yuv = NULL;
        RECT rSrc  = { 0, 0,  64, 64 };
        RECT rDst1 = { 0, 0,  64, 64 };
        RECT rDst2 = { 0, 0, 128, 64 };
        uint32_t ok1 = 0, ok2 = 0;
        HRESULT hrCre, hrB1 = E_FAIL, hrB2 = E_FAIL;
        uint32_t strip_y0 = (uint32_t)f * 40u;

        g_yuv_fmt_ok[f] = 0;

        zmem(&ddsd, sizeof(ddsd));
        ddsd.dwSize  = sizeof(ddsd);
        ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
        ddsd.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_VIDEOMEMORY;
        ddsd.dwWidth  = 64u;
        ddsd.dwHeight = 64u;
        ddsd.ddpfPixelFormat.dwSize   = sizeof(DDPIXELFORMAT);
        ddsd.ddpfPixelFormat.dwFlags  = DDPF_FOURCC;
        ddsd.ddpfPixelFormat.dwFourCC = fccs[f];

        hrCre = IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &yuv, NULL);
        if (SUCCEEDED(hrCre) && yuv) {
            zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
            if (SUCCEEDED(IDirectDrawSurface7_Lock(yuv, NULL, &ld, DDLOCK_WAIT, NULL))) {
                fill_yuv_bars(&ld, fccs[f]);
                IDirectDrawSurface7_Unlock(yuv, NULL);
            }

            /* 1:1 Blt (64x64) */
            clear_rgb_surface(rgbDst);
            hrB1 = IDirectDrawSurface7_Blt(rgbDst, &rDst1, yuv, &rSrc, DDBLT_WAIT, NULL);
            if (SUCCEEDED(hrB1)) {
                zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
                if (SUCCEEDED(IDirectDrawSurface7_Lock(rgbDst, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
                    int b;
                    for (b = 0; b < 4; b++) {
                        uint32_t px = read_pixel_rgb(&ld, (uint32_t)(b * 16 + 8), 32u);
                        if (color_near(px, expRGB[b][0], expRGB[b][1], expRGB[b][2], 12)) ok1++;
                    }
                    IDirectDrawSurface7_Unlock(rgbDst, NULL);
                }
            }

            /* 2x Stretched Blt (128x64) */
            clear_rgb_surface(rgbDst);
            hrB2 = IDirectDrawSurface7_Blt(rgbDst, &rDst2, yuv, &rSrc, DDBLT_WAIT, NULL);
            if (SUCCEEDED(hrB2)) {
                zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
                if (SUCCEEDED(IDirectDrawSurface7_Lock(rgbDst, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
                    int b;
                    uint32_t tx, ty;
                    for (b = 0; b < 4; b++) {
                        uint32_t px = read_pixel_rgb(&ld, (uint32_t)(b * 32 + 16), 32u);
                        if (color_near(px, expRGB[b][0], expRGB[b][1], expRGB[b][2], 12)) ok2++;
                    }
                    /* Composite converted 128x64 strip into Test 8 dashboard thumbnail */
                    for (ty = 0; ty < 38u; ty++) {
                        uint32_t sy = (ty * 64u) / 38u;
                        uint32_t *drow = g_thumbs[6] + (THUMB_H - 1u - (strip_y0 + ty)) * THUMB_W;
                        for (tx = 0; tx < THUMB_W; tx++) {
                            uint32_t sx = (tx * 128u) / THUMB_W;
                            drow[tx] = read_pixel_rgb(&ld, sx, sy);
                        }
                    }
                    IDirectDrawSurface7_Unlock(rgbDst, NULL);
                }
            } else {
                uint32_t tx, ty;
                for (ty = 0; ty < 38u; ty++) {
                    uint32_t *drow = g_thumbs[6] + (THUMB_H - 1u - (strip_y0 + ty)) * THUMB_W;
                    for (tx = 0; tx < THUMB_W; tx++) drow[tx] = 0x00581414u;
                }
            }

            IDirectDrawSurface7_Release(yuv);
        } else {
            uint32_t tx, ty;
            for (ty = 0; ty < 38u; ty++) {
                uint32_t *drow = g_thumbs[6] + (THUMB_H - 1u - (strip_y0 + ty)) * THUMB_W;
                for (tx = 0; tx < THUMB_W; tx++) drow[tx] = 0x00581414u;
            }
        }

        total_1x += ok1;
        total_2x += ok2;
        total_ok += ok1 + ok2;
        if (ok1 == 4u && ok2 == 4u) {
            g_yuv_fmt_ok[f] = 1;
            fmts_passed++;
        }

        if (f > 0) scat(logd, " | ", sizeof(logd));
        scat_fourcc(logd, fccs[f], sizeof(logd));
        scat(logd, ":", sizeof(logd));
        if (FAILED(hrCre)) {
            scat(logd, "CreFail", sizeof(logd));
        } else {
            scat_u32(logd, ok1, sizeof(logd));
            scat(logd, "/4,2x=", sizeof(logd));
            scat_u32(logd, ok2, sizeof(logd));
            scat(logd, "/4", sizeof(logd));
        }
    }

    IDirectDrawSurface7_Release(rgbDst);

    scpy(l1, "Fmts:", sizeof(l1));    scat_u32(l1, (uint32_t)fmts_passed, sizeof(l1));
    scat(l1, "/4  Bars:", sizeof(l1)); scat_u32(l1, total_ok, sizeof(l1));
    scat(l1, "/32", sizeof(l1));

    scpy(l2, "1:1=", sizeof(l2));     scat_u32(l2, total_1x, sizeof(l2));
    scat(l2, "/16  2x=", sizeof(l2)); scat_u32(l2, total_2x, sizeof(l2));
    scat(l2, "/16", sizeof(l2));

    scpy(l3, "YUY2:", sizeof(l3)); scat(l3, g_yuv_fmt_ok[0] ? "OK " : "NO ", sizeof(l3));
    scat(l3, "UYVY:", sizeof(l3)); scat(l3, g_yuv_fmt_ok[1] ? "OK " : "NO ", sizeof(l3));
    scat(l3, "YV12:", sizeof(l3)); scat(l3, g_yuv_fmt_ok[2] ? "OK " : "NO ", sizeof(l3));
    scat(l3, "I420:", sizeof(l3)); scat(l3, g_yuv_fmt_ok[3] ? "OK"  : "NO",  sizeof(l3));

    set_test(7, "8. DirectDraw YUV FourCC Blt", "8. YUV FourCC Blt",
             (fmts_passed == 4 && total_ok == 32u), l1, l2, l3, logd);
}

/* ============================================================================
 * Master Initialization, Runner, Cleanup & Report Writer (C:\SHAKEC.TXT)
 * ============================================================================ */
static void cleanup_ddraw_d3d(void) {
    if (g_lpDev7)    { IDirect3DDevice7_Release(g_lpDev7);     g_lpDev7    = NULL; }
    if (g_lpZBuf)    { IDirectDrawSurface7_Release(g_lpZBuf);  g_lpZBuf    = NULL; }
    if (g_lpBack)    { IDirectDrawSurface7_Release(g_lpBack);  g_lpBack    = NULL; }
    if (g_lpPrimary) { IDirectDrawSurface7_Release(g_lpPrimary); g_lpPrimary = NULL; }
    if (g_lpD3D7)    { IDirect3D7_Release(g_lpD3D7);           g_lpD3D7    = NULL; }
    if (g_lpDD7)     { IDirectDraw7_Release(g_lpDD7);          g_lpDD7     = NULL; }
    if (g_hDDraw)    { FreeLibrary(g_hDDraw);                  g_hDDraw    = NULL; }
}

static void init_and_run_all_tests(HWND hwnd) {
    DDSURFACEDESC2 ddsd;
    HRESULT hr;
    int i;

    g_hDDraw = LoadLibraryA("DDRAW.DLL");
    if (g_hDDraw) {
        g_pDDCreate = (PFN_DDCREATEEX)GetProcAddress(g_hDDraw, "DirectDrawCreateEx");
    }
    if (!g_pDDCreate ||
        FAILED(g_pDDCreate(NULL, (LPVOID *)&g_lpDD7, &MY_IID_IDirectDraw7, NULL))) {
        for (i = 0; i < NUM_TESTS; i++) {
            set_test(i, "DirectDrawCreateEx Failed", "InitErr", 0,
                     "DDRAW7 unavailable", "", "", "DirectDrawCreateEx failed");
        }
        g_tests_done = 1;
        return;
    }

    IDirectDraw7_SetCooperativeLevel(g_lpDD7, hwnd, DDSCL_NORMAL);

    /* Primary surface (used in Test 7 with dedicated IDirectDrawClipper) */
    zmem(&ddsd, sizeof(ddsd));
    ddsd.dwSize  = sizeof(ddsd);
    ddsd.dwFlags = DDSD_CAPS;
    ddsd.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE;
    IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &g_lpPrimary, NULL);

    hr = IDirectDraw7_QueryInterface(g_lpDD7, &MY_IID_IDirect3D7, (LPVOID *)&g_lpD3D7);
    if (FAILED(hr) || !g_lpD3D7) {
        for (i = 0; i < NUM_TESTS; i++) {
            set_test(i, "IDirect3D7 Query Failed", "InitErr", 0,
                     "No IDirect3D7", "", "", "QueryInterface IID_IDirect3D7 failed");
        }
        g_tests_done = 1;
        return;
    }

    g_have_zfmt = 0;
    IDirect3D7_EnumZBufferFormats(g_lpD3D7, &MY_IID_IDirect3DTnLHalDevice, enum_z_cb, NULL);
    if (!g_have_zfmt) {
        IDirect3D7_EnumZBufferFormats(g_lpD3D7, &MY_IID_IDirect3DHALDevice, enum_z_cb, NULL);
    }

    /* 240x160 3D offscreen backbuffer + Z-buffer */
    zmem(&ddsd, sizeof(ddsd));
    ddsd.dwSize  = sizeof(ddsd);
    ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
    ddsd.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_3DDEVICE | DDSCAPS_VIDEOMEMORY;
    ddsd.dwWidth  = THUMB_W;
    ddsd.dwHeight = THUMB_H;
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
            ddsd.dwWidth  = THUMB_W;
            ddsd.dwHeight = THUMB_H;
            mcpy(&ddsd.ddpfPixelFormat, &g_best_zfmt, sizeof(DDPIXELFORMAT));
            if (SUCCEEDED(IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &g_lpZBuf, NULL)) && g_lpZBuf) {
                IDirectDrawSurface7_AddAttachedSurface(g_lpBack, g_lpZBuf);
            }
        }
    }

    /* Create Direct3D 7 TnLHal Device */
    hr = g_lpBack ? IDirect3D7_CreateDevice(g_lpD3D7, &MY_IID_IDirect3DTnLHalDevice, g_lpBack, &g_lpDev7) : E_FAIL;
    if (SUCCEEDED(hr) && g_lpDev7) {
        g_used_tnlhal = 1;
    } else if (g_lpBack) {
        hr = IDirect3D7_CreateDevice(g_lpD3D7, &MY_IID_IDirect3DHALDevice, g_lpBack, &g_lpDev7);
        g_used_tnlhal = 0;
    }

    if (FAILED(hr) || !g_lpDev7) {
        char det[64];
        scpy(det, "CreateDevice hr=", sizeof(det));
        scat_hex(det, (uint32_t)hr, sizeof(det));
        for (i = 0; i < NUM_TESTS; i++) {
            set_test(i, "D3D7 CreateDevice Failed", "DevErr", 0, det, "", "", det);
        }
        g_tests_done = 1;
        return;
    }

    /* Run all 8 Track C tests */
    run_test1_caps();
    run_test2_clip_planes();
    run_test3_border_addr();
    run_test4_table_fog();
    run_test5_unlit_specular();
    run_test6_wrap_point_ckb();
    run_test7_windowed_clipper();
    run_test8_yuv_fourcc();

    g_pass_count = 0;
    for (i = 0; i < NUM_TESTS; i++) {
        if (g_tests[i].passed) g_pass_count++;
    }
    g_tests_done = 1;

    /* Release DDraw/D3D cleanly now that all thumbnails & results are captured */
    cleanup_ddraw_d3d();
}

static void write_report_file(void) {
    HANDLE hFile;
    DWORD written = 0;
    DWORD i;
    int t;
    const int cap = (int)sizeof(g_report_buf);

    g_report_buf[0] = '\0';
    scat(g_report_buf, "VirtIO-GPU Direct3D 7 & DirectDraw 7 Track C Verification Report (shakec.exe)\r\n", cap);
    scat(g_report_buf, "=============================================================================\r\n", cap);
    scat(g_report_buf, "Device: ", cap);
    scat(g_report_buf, g_used_tnlhal ? "IID_IDirect3DTnLHalDevice" : "IID_IDirect3DHALDevice", cap);
    scat(g_report_buf, "  BackBuffer: 240x160x", cap);
    scat_u32(g_report_buf, g_pfBack.dwRGBBitCount, cap);
    scat(g_report_buf, "\r\n", cap);

    scat(g_report_buf, "D3D7 Caps: wMaxUserClipPlanes=", cap);
    scat_u32(g_report_buf, g_d3d_caps.wMaxUserClipPlanes, cap);
    scat(g_report_buf, " dwTextureAddressCaps=", cap);
    scat_hex(g_report_buf, g_d3d_caps.dpcTriCaps.dwTextureAddressCaps, cap);
    scat(g_report_buf, " dwRasterCaps=", cap);
    scat_hex(g_report_buf, g_d3d_caps.dpcTriCaps.dwRasterCaps, cap);
    scat(g_report_buf, "\r\n", cap);

    scat(g_report_buf, "DDraw7 Caps: dwCaps=", cap);
    scat_hex(g_report_buf, g_dd_caps.dwCaps, cap);
    scat(g_report_buf, " dwCaps2=", cap);
    scat_hex(g_report_buf, g_dd_caps.dwCaps2, cap);
    scat(g_report_buf, " NumFourCC=", cap);
    scat_u32(g_report_buf, g_num_fourcc, cap);
    if (g_num_fourcc > 0u) {
        scat(g_report_buf, " [", cap);
        for (i = 0; i < g_num_fourcc; i++) {
            if (i > 0u) scat(g_report_buf, " ", cap);
            scat_fourcc(g_report_buf, g_fourcc_list[i], cap);
        }
        scat(g_report_buf, "]", cap);
    }
    scat(g_report_buf, "\r\n\r\n", cap);

    for (t = 0; t < NUM_TESTS; t++) {
        scat(g_report_buf, "TEST ", cap);
        scat_u32(g_report_buf, (uint32_t)(t + 1), cap);
        scat(g_report_buf, g_tests[t].passed ? " [PASS] " : " [FAIL] ", cap);
        scat(g_report_buf, g_tests[t].name, cap);
        scat(g_report_buf, " : ", cap);
        scat(g_report_buf, g_tests[t].log_detail, cap);
        scat(g_report_buf, "\r\n", cap);
    }

    scat(g_report_buf, "\r\nSUMMARY: ", cap);
    scat_u32(g_report_buf, (uint32_t)g_pass_count, cap);
    scat(g_report_buf, "/", cap);
    scat_u32(g_report_buf, NUM_TESTS, cap);
    scat(g_report_buf, " PASSED\r\nVERDICT: ", cap);
    scat(g_report_buf, (g_tests_done && g_pass_count == NUM_TESTS) ? "PASS\r\n" : "FAIL\r\n", cap);

    hFile = CreateFileA("C:\\SHAKEC.TXT", GENERIC_WRITE, FILE_SHARE_READ, NULL,
                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile != INVALID_HANDLE_VALUE) {
        if (WriteFile(hFile, g_report_buf, (DWORD)slen(g_report_buf), &written, NULL)) {
            g_report_ok = 1;
        }
        CloseHandle(hFile);
    }
}

/* ============================================================================
 * Dark-Themed 960x660 GDI Visual Dashboard
 * ============================================================================ */
static void fill_solid_rect(HDC hdc, int x, int y, int w, int h, COLORREF col) {
    RECT r = { x, y, x + w, y + h };
    HBRUSH br = CreateSolidBrush(col);
    FillRect(hdc, &r, br);
    DeleteObject(br);
}

static void frame_rect_1px(HDC hdc, int x, int y, int w, int h, COLORREF col) {
    RECT r = { x, y, x + w, y + h };
    HBRUSH br = CreateSolidBrush(col);
    FrameRect(hdc, &r, br);
    DeleteObject(br);
}

static void draw_cap_row(HDC hdc, int x, int y, const char *label, int ok, const char *val) {
    SelectObject(hdc, g_fTiny);
    SetTextColor(hdc, ok ? RGB(85, 245, 138) : RGB(255, 92, 92));
    TextOutA(hdc, x, y, ok ? "[OK]" : "[NO]", 4);

    SetTextColor(hdc, RGB(214, 224, 242));
    TextOutA(hdc, x + 28, y, label, slen(label));

    if (val && val[0]) {
        SetTextColor(hdc, ok ? RGB(150, 232, 255) : RGB(255, 170, 120));
        TextOutA(hdc, x + 174, y, val, slen(val));
    }
}

static void paint_caps_visual_card(HDC hdc, int x, int y, int w, int h) {
    char tmp[16];
    int ry = y + 6;

    fill_solid_rect(hdc, x, y, w, h, RGB(12, 16, 24));
    frame_rect_1px(hdc, x, y, w, h, RGB(44, 56, 78));

    tmp[0] = '\0';
    scat_u32(tmp, g_d3d_caps.wMaxUserClipPlanes, sizeof(tmp));
    draw_cap_row(hdc, x + 6, ry, "MaxUserClipPlanes>=6", g_cap_clip, tmp);       ry += 18;
    draw_cap_row(hdc, x + 6, ry, "D3DPTADDRESS_BORDER",  g_cap_border, g_cap_border ? "YES" : "NO"); ry += 18;
    draw_cap_row(hdc, x + 6, ry, "FOGTABLE | WFOG",      (g_cap_fogtbl && g_cap_wfog),
                 (g_cap_fogtbl && g_cap_wfog) ? "YES" : "NO");                     ry += 18;
    draw_cap_row(hdc, x + 6, ry, "MIPMAPLODBIAS",        g_cap_lodbias, g_cap_lodbias ? "YES" : "NO"); ry += 18;
    draw_cap_row(hdc, x + 6, ry, "DDCAPS_BLTFOURCC",     g_cap_blt4cc,  g_cap_blt4cc ? "YES" : "NO");  ry += 18;
    draw_cap_row(hdc, x + 6, ry, "DDCAPS2_COPYFOURCC",   g_cap_copy4cc, g_cap_copy4cc ? "YES" : "NO"); ry += 20;

    /* 4CC mini pill row */
    {
        static const char *names[4] = { "YUY2", "UYVY", "YV12", "I420" };
        int flags[4] = { g_has_yuy2, g_has_uyvy, g_has_yv12, g_has_i420 };
        int i;
        SelectObject(hdc, g_fTiny);
        for (i = 0; i < 4; i++) {
            int px = x + 6 + i * 52;
            RECT r = { px, ry, px + 48, ry + 18 };
            fill_solid_rect(hdc, px, ry, 48, 18,
                            flags[i] ? RGB(20, 96, 52) : RGB(124, 28, 28));
            frame_rect_1px(hdc, px, ry, 48, 18,
                           flags[i] ? RGB(64, 200, 112) : RGB(220, 72, 72));
            SetTextColor(hdc, RGB(255, 255, 255));
            DrawTextA(hdc, names[i], -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }
}

static void paint_thumb_dib(HDC hdc, int thumb_idx, int x, int y, int w, int h) {
    BITMAPINFO bi;
    zmem(&bi, sizeof(bi));
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = THUMB_W;
    bi.bmiHeader.biHeight      = THUMB_H; /* Positive = standard bottom-up DIB */
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    if (thumb_idx >= 0 && thumb_idx < NUM_THUMBS && g_thumb_valid[thumb_idx]) {
        SetStretchBltMode(hdc, COLORONCOLOR);
        StretchDIBits(hdc, x, y, w, h, 0, 0, THUMB_W, THUMB_H,
                      g_thumbs[thumb_idx], &bi, DIB_RGB_COLORS, SRCCOPY);
    } else {
        fill_solid_rect(hdc, x, y, w, h, RGB(24, 28, 38));
    }
    frame_rect_1px(hdc, x - 1, y - 1, w + 2, h + 2, RGB(52, 66, 92));
}

static void paint_ui(HWND hwnd, HDC hdc) {
    RECT rc;
    char buf[192];
    int i, all_ok;

    GetClientRect(hwnd, &rc);
    all_ok = (g_tests_done && g_pass_count == NUM_TESTS);

    /* Base dark background */
    fill_solid_rect(hdc, 0, 0, rc.right, rc.bottom, RGB(13, 17, 24));
    SetBkMode(hdc, TRANSPARENT);

    /* 1. Top Header Banner (y = 0..42) */
    fill_solid_rect(hdc, 0, 0, rc.right, 42, RGB(18, 34, 66));
    fill_solid_rect(hdc, 0, 41, rc.right, 2, RGB(48, 110, 195));

    SelectObject(hdc, g_fTitle);
    SetTextColor(hdc, RGB(255, 255, 255));
    TextOutA(hdc, 12, 4, "VirtIO-GPU Direct3D 7 & DirectDraw 7 - Track C Verification Suite", 65);

    SelectObject(hdc, g_fSub);
    SetTextColor(hdc, RGB(165, 215, 255));
    TextOutA(hdc, 12, 23, "2.7 User Clip Planes + StateBlocks  |  2.8 Border, W-Fog, Specular, Wrap0, PointFill, CKBlend  |  2.9 Clipper & YUV FourCC", 122);

    /* Top-right summary pill */
    {
        RECT rp = { rc.right - 122, 8, rc.right - 12, 34 };
        fill_solid_rect(hdc, rp.left, rp.top, rp.right - rp.left, rp.bottom - rp.top,
                        all_ok ? RGB(20, 132, 62) : RGB(165, 34, 34));
        frame_rect_1px(hdc, rp.left, rp.top, rp.right - rp.left, rp.bottom - rp.top,
                       all_ok ? RGB(92, 235, 145) : RGB(245, 108, 108));
        SelectObject(hdc, g_fBold);
        SetTextColor(hdc, RGB(255, 255, 255));
        scpy(buf, all_ok ? "8/8 PASS" : "", sizeof(buf));
        if (!all_ok) {
            scat_u32(buf, (uint32_t)g_pass_count, sizeof(buf));
            scat(buf, "/8 PASS", sizeof(buf));
        }
        DrawTextA(hdc, buf, -1, &rp, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    /* 2. Caps Summary Strip (y = 48..76) */
    fill_solid_rect(hdc, GRID_X, 48, WND_CLIENT_W - GRID_X * 2, 28, RGB(20, 26, 38));
    frame_rect_1px(hdc, GRID_X, 48, WND_CLIENT_W - GRID_X * 2, 28, RGB(46, 58, 82));
    {
        RECT rcCaps = { GRID_X + 10, 48, WND_CLIENT_W - GRID_X - 10, 76 };
        scpy(buf, "CAPS:  ClipPlanes=", sizeof(buf));
        scat_u32(buf, g_d3d_caps.wMaxUserClipPlanes, sizeof(buf));
        scat(buf, "  |  Border=", sizeof(buf));       scat(buf, g_cap_border ? "YES" : "NO", sizeof(buf));
        scat(buf, "  |  FogTbl/WFog/LodBias=", sizeof(buf));
        scat(buf, g_cap_fogtbl ? "Y/" : "N/", sizeof(buf));
        scat(buf, g_cap_wfog ? "Y/" : "N/", sizeof(buf));
        scat(buf, g_cap_lodbias ? "Y" : "N", sizeof(buf));
        scat(buf, "  |  Blt4CC/Copy4CC=", sizeof(buf));
        scat(buf, g_cap_blt4cc ? "Y/" : "N/", sizeof(buf));
        scat(buf, g_cap_copy4cc ? "Y" : "N", sizeof(buf));
        scat(buf, "  |  4CC(", sizeof(buf));          scat_u32(buf, g_num_fourcc, sizeof(buf));
        scat(buf, "): YUY2=", sizeof(buf));           scat(buf, g_has_yuy2 ? "Y" : "N", sizeof(buf));
        scat(buf, " UYVY=", sizeof(buf));             scat(buf, g_has_uyvy ? "Y" : "N", sizeof(buf));
        scat(buf, " YV12=", sizeof(buf));             scat(buf, g_has_yv12 ? "Y" : "N", sizeof(buf));
        scat(buf, " I420=", sizeof(buf));             scat(buf, g_has_i420 ? "Y" : "N", sizeof(buf));
        scat(buf, "  |  ", sizeof(buf));              scat_u32(buf, g_pfBack.dwRGBBitCount, sizeof(buf));
        scat(buf, "bpp", sizeof(buf));

        SelectObject(hdc, g_fSmall);
        SetTextColor(hdc, g_tests[0].passed ? RGB(130, 240, 175) : RGB(255, 200, 100));
        DrawTextA(hdc, buf, -1, &rcCaps, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    /* 3. 4x2 Grid of Test Cards */
    for (i = 0; i < NUM_TESTS; i++) {
        int col = i % 4;
        int row = i / 4;
        int cx  = GRID_X + col * (CARD_W + CARD_GAP_X);
        int cy  = GRID_Y + row * (CARD_H + CARD_GAP_Y);
        int pass = g_tests[i].passed;

        /* Card body + status-tinted 1px border */
        fill_solid_rect(hdc, cx, cy, CARD_W, CARD_H, RGB(20, 25, 36));
        fill_solid_rect(hdc, cx + 1, cy + 1, CARD_W - 2, 24, RGB(27, 34, 50));
        frame_rect_1px(hdc, cx, cy, CARD_W, CARD_H,
                       pass ? RGB(42, 138, 78) : RGB(178, 52, 52));

        /* Card Title */
        {
            RECT rTitle = { cx + 7, cy + 2, cx + 176, cy + 24 };
            SelectObject(hdc, g_fBold);
            SetTextColor(hdc, RGB(238, 244, 255));
            DrawTextA(hdc, g_tests[i].card_title, -1, &rTitle,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }

        /* PASS / FAIL pill badge */
        {
            RECT rBadge = { cx + 179, cy + 4, cx + 222, cy + 22 };
            fill_solid_rect(hdc, rBadge.left, rBadge.top,
                            rBadge.right - rBadge.left, rBadge.bottom - rBadge.top,
                            pass ? RGB(22, 128, 60) : RGB(168, 34, 34));
            SelectObject(hdc, g_fTiny);
            SetTextColor(hdc, RGB(255, 255, 255));
            DrawTextA(hdc, pass ? "PASS" : "FAIL", -1, &rBadge,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }

        /* Visual Area (216x144) */
        if (i == 0) {
            paint_caps_visual_card(hdc, cx + 6, cy + 30, THUMB_DISP_W, THUMB_DISP_H);
        } else {
            int tx = cx + 6;
            int ty = cy + 30;
            paint_thumb_dib(hdc, i - 1, tx, ty, THUMB_DISP_W, THUMB_DISP_H);

            /* Crisp tiny strip labels on Test 8 YUV thumbnail */
            if (i == 7) {
                static const char *ylbl[4] = { "YUY2", "UYVY", "YV12", "I420" };
                int s;
                SelectObject(hdc, g_fTiny);
                for (s = 0; s < 4; s++) {
                    int sy = ty + s * 36 + 2;
                    fill_solid_rect(hdc, tx + 2, sy, 34, 13, RGB(12, 16, 24));
                    SetTextColor(hdc, g_yuv_fmt_ok[s] ? RGB(110, 255, 160) : RGB(255, 100, 100));
                    TextOutA(hdc, tx + 5, sy + 1, ylbl[s], 4);
                }
            }
            /* Crisp tiny labels on Test 4 (Linear vs Exp2) & Test 5 (OFF vs ON) */
            if (i == 3) {
                SelectObject(hdc, g_fTiny);
                fill_solid_rect(hdc, tx + 14, ty + 128, 38, 13, RGB(12, 16, 24));
                SetTextColor(hdc, RGB(230, 240, 255));
                TextOutA(hdc, tx + 17, ty + 129, "LINEAR", 6);
                fill_solid_rect(hdc, tx + 124, ty + 128, 30, 13, RGB(12, 16, 24));
                TextOutA(hdc, tx + 127, ty + 129, "EXP2", 4);
            } else if (i == 4) {
                SelectObject(hdc, g_fTiny);
                fill_solid_rect(hdc, tx + 28, ty + 126, 52, 13, RGB(12, 16, 24));
                SetTextColor(hdc, RGB(255, 190, 190));
                TextOutA(hdc, tx + 31, ty + 127, "SPEC=OFF", 8);
                fill_solid_rect(hdc, tx + 132, ty + 126, 48, 13, RGB(12, 16, 24));
                SetTextColor(hdc, RGB(255, 245, 150));
                TextOutA(hdc, tx + 135, ty + 127, "SPEC=ON", 7);
            }
        }

        /* Card Diagnostic Footer (3 crisp clipped lines) */
        {
            RECT r1 = { cx + 7, cy + 180, cx + CARD_W - 7, cy + 196 };
            RECT r2 = { cx + 7, cy + 199, cx + CARD_W - 7, cy + 215 };
            RECT r3 = { cx + 7, cy + 218, cx + CARD_W - 7, cy + 236 };

            SelectObject(hdc, g_fSmall);
            SetTextColor(hdc, RGB(168, 222, 255));
            ExtTextOutA(hdc, r1.left, r1.top, ETO_CLIPPED, &r1,
                        g_tests[i].line1, (UINT)slen(g_tests[i].line1), NULL);

            SetTextColor(hdc, RGB(255, 224, 132));
            ExtTextOutA(hdc, r2.left, r2.top, ETO_CLIPPED, &r2,
                        g_tests[i].line2, (UINT)slen(g_tests[i].line2), NULL);

            SelectObject(hdc, g_fTiny);
            SetTextColor(hdc, RGB(178, 190, 212));
            ExtTextOutA(hdc, r3.left, r3.top, ETO_CLIPPED, &r3,
                        g_tests[i].line3, (UINT)slen(g_tests[i].line3), NULL);
        }
    }

    /* 4. Bottom Verdict Bar (y = 602..650) */
    {
        RECT rv  = { GRID_X, 602, WND_CLIENT_W - GRID_X, 650 };
        RECT rv1 = { GRID_X + 12, 606, WND_CLIENT_W - GRID_X - 12, 628 };
        RECT rv2 = { GRID_X + 12, 629, WND_CLIENT_W - GRID_X - 12, 646 };

        fill_solid_rect(hdc, rv.left, rv.top, rv.right - rv.left, rv.bottom - rv.top,
                        all_ok ? RGB(18, 108, 50) : RGB(148, 30, 30));
        frame_rect_1px(hdc, rv.left, rv.top, rv.right - rv.left, rv.bottom - rv.top,
                       all_ok ? RGB(86, 225, 138) : RGB(240, 100, 100));

        SelectObject(hdc, g_fTitle);
        SetTextColor(hdc, RGB(255, 255, 255));
        if (all_ok) {
            scpy(buf, "VERDICT: ALL 8/8 TRACK C TESTS PASSED!", sizeof(buf));
        } else {
            scpy(buf, "VERDICT: ", sizeof(buf));
            scat_u32(buf, (uint32_t)g_pass_count, sizeof(buf));
            scat(buf, "/8 TRACK C TESTS PASSED  (See C:\\SHAKEC.TXT for diagnostics)", sizeof(buf));
        }
        DrawTextA(hdc, buf, -1, &rv1, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

        SelectObject(hdc, g_fSmall);
        SetTextColor(hdc, RGB(225, 245, 232));
        scpy(buf, g_report_ok ? "Log: C:\\SHAKEC.TXT written OK" : "Log: C:\\SHAKEC.TXT write FAILED", sizeof(buf));
        scat(buf, "  |  Device: ", sizeof(buf));
        scat(buf, g_used_tnlhal ? "IDirect3DTnLHalDevice" : "IDirect3DHALDevice", sizeof(buf));
        scat(buf, "  |  Press ESC or Close to exit", sizeof(buf));
        DrawTextA(hdc, buf, -1, &rv2, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            paint_ui(hwnd, hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) PostMessageA(hwnd, WM_CLOSE, 0, 0);
            return 0;

        case WM_DESTROY:
            cleanup_ddraw_d3d();
            if (g_fTitle) DeleteObject(g_fTitle);
            if (g_fSub)   DeleteObject(g_fSub);
            if (g_fBold)  DeleteObject(g_fBold);
            if (g_fSmall) DeleteObject(g_fSmall);
            if (g_fTiny)  DeleteObject(g_fTiny);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static int parse_auto_flag(const char *cmd) {
    while (*cmd) {
        if ((cmd[0] == '/' || cmd[0] == '-') &&
            (cmd[1] == 'a' || cmd[1] == 'A') &&
            (cmd[2] == 'u' || cmd[2] == 'U') &&
            (cmd[3] == 't' || cmd[3] == 'T') &&
            (cmd[4] == 'o' || cmd[4] == 'O')) {
            return 1;
        }
        cmd++;
    }
    return 0;
}

void __stdcall WinMainCRTStartup(void) {
    WNDCLASSA wc;
    RECT rc;
    HWND hwnd, old;
    MSG msg;
    int scrW, scrH, wx, wy, ww, wh;

    g_auto_exit = parse_auto_flag(GetCommandLineA());

    old = FindWindowA("VioGpuShakeCWnd", NULL);
    if (old) { PostMessageA(old, WM_CLOSE, 0, 0); Sleep(250); }

    g_fTitle = CreateFontA(-15, 0, 0, 0, FW_BOLD,   0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");
    g_fSub   = CreateFontA(-11, 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");
    g_fBold  = CreateFontA(-12, 0, 0, 0, FW_BOLD,   0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");
    g_fSmall = CreateFontA(-11, 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");
    g_fTiny  = CreateFontA(-10, 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");

    zmem(&wc, sizeof(wc));
    wc.style         = CS_OWNDC;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = GetModuleHandleA(NULL);
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = "VioGpuShakeCWnd";
    RegisterClassA(&wc);

    rc.left = 0; rc.top = 0; rc.right = WND_CLIENT_W; rc.bottom = WND_CLIENT_H;
    AdjustWindowRect(&rc, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);
    ww = rc.right - rc.left;
    wh = rc.bottom - rc.top;

    scrW = GetSystemMetrics(SM_CXSCREEN);
    scrH = GetSystemMetrics(SM_CYSCREEN);
    wx = (scrW > ww) ? ((scrW - ww) / 2) : 8;
    wy = (scrH > wh) ? ((scrH - wh) / 2) : 8;

    /* Create dashboard hidden first so Test 7's topmost windows have an unobstructed screen */
    hwnd = CreateWindowA("VioGpuShakeCWnd",
                         "VirtIO-GPU Track C Verification Suite (shakec.exe)",
                         WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                         wx, wy, ww, wh,
                         NULL, NULL, wc.hInstance, NULL);

    /* Run all 8 Track C tests and immediately write C:\SHAKEC.TXT */
    init_and_run_all_tests(hwnd);
    write_report_file();

    /* Show the completed dark-themed visual dashboard */
    ShowWindow(hwnd, SW_SHOW);
    InvalidateRect(hwnd, NULL, TRUE);
    UpdateWindow(hwnd);

    if (g_auto_exit) {
        pump_messages();
        Sleep(250);
        DestroyWindow(hwnd);
        ExitProcess((g_tests_done && g_pass_count == NUM_TESTS) ? 0u : 1u);
    }

    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    ExitProcess((g_tests_done && g_pass_count == NUM_TESTS) ? 0u : 1u);
}
