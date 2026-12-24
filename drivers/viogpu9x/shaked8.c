/*
 * shaked8.c - Win98SE DirectX 8.1 Visual + Pixel-Verified Shakedown Suite (shaked8.exe)
 *
 * Pure zero-CRT (-nostdlib -fno-builtin) Win32 + Direct3D 8.1 (dynamically loaded
 * d3d8.dll) verification suite covering Touhou 7 XYZRHW clipping regression plus all
 * DX8 Phases 1-4 hardware features in a 4x3 (800x600, 200x200 tiles) visual grid:
 *
 *   T1:  D3DCAPS8 & Formats Audit (Caps + CheckDeviceFormat Volume & Index32)
 *   T2:  ColorWriteEnable + BlendOp (REVSUBTRACT & SUBTRACT) + 32-bit Index Buffer
 *   T3:  XYZRHW Negative-Z (-0.08) & Far-Z (1.05) Regression (Touhou 7 fix)
 *   T4:  Multi-Stream D3DVSD (3 Streams: FLOAT3 + D3DCOLOR + SHORT2)
 *   T5:  Hardware Point Sprites (POINTSPRITEENABLE + D3DFVF_PSIZE + POINTSCALEENABLE)
 *   T6:  DX8 Fixed-Function Combiners (MULTIPLYADD + LERP + D3DTA_TEMP)
 *   T7:  Indexed Matrix Palette Skinning (INDEXEDVERTEXBLEND + UBYTE4 + NORMALIZENORMALS)
 *   T8:  16x Anisotropic Filtering (D3DTEXF_ANISOTROPIC + MAXANISOTROPY=16)
 *   T9:  3D Volume Texture (CreateVolumeTexture + LockBox + ADDRESSW)
 *   T10: Programmable vs_1_1 Vertex Shader (m4x4, dp3, mad, lit, a0.x relative const)
 *   T11: Programmable ps_1_1 Pixel Shader (tex, texkill, co-issue, lrp, cnd_x2_sat)
 *   T12: Programmable ps_1_4 Pixel Shader (def, texcrd, add, phase, texld, cmp+bx2)
 *
 * Writes automated diagnostic report with sampled RGB hex to C:\shaked8.log.
 * Supports -auto / /auto CLI flag: runs all 12 tests, logs, displays grid 1.5s,
 * and exits 0 if 12/12 PASS (else 1). Without -auto, stays open until ESC/close.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d8.h>
#include <stdint.h>

typedef IDirect3D8 *(WINAPI *PFN_DIRECT3DCREATE8)(UINT);

/* ============================================================================
 * Layout Constants (800x600 = 4x3 grid of 200x200 tiles)
 * ============================================================================ */
#define WND_W          800
#define WND_H          600
#define TILE_W         200
#define TILE_H         200
#define GRID_COLS      4
#define GRID_ROWS      3
#define NUM_TESTS      12
#define RGB_TOL        12

/* ============================================================================
 * Vertex Structures & FVF Codes
 * ============================================================================ */
typedef struct {
    float x, y, z, rhw;
    DWORD color;
} tlvc_t;
#define FVF_TLVC  (D3DFVF_XYZRHW | D3DFVF_DIFFUSE)

typedef struct {
    float x, y, z, rhw;
    DWORD color;
    float u, v;
} tlv_t;
#define FVF_TLV   (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1)

typedef struct {
    float x, y, z, rhw;
    DWORD color;
    float u, v, w;
} tlv3d_t;
#define FVF_TLV3D (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE3(0))

typedef struct {
    float x, y, z, rhw;
    DWORD color;
    float u0, v0;
    float u1, v1, w1;
} tlv_t11_t;
#define FVF_TLV_T11 (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX2 | D3DFVF_TEXCOORDSIZE2(0) | D3DFVF_TEXCOORDSIZE3(1))

typedef struct {
    float x, y, z;
    float psize;
    DWORD color;
} ps_v_t;
#define FVF_PS_V  (D3DFVF_XYZ | D3DFVF_PSIZE | D3DFVF_DIFFUSE)

typedef struct {
    float x, y, z;
    DWORD color;
} xyzc_t;
#define FVF_XYZC  (D3DFVF_XYZ | D3DFVF_DIFFUSE)

typedef struct {
    float x, y, z;
    float u, v;
} xyzt_t;
#define FVF_XYZT  (D3DFVF_XYZ | D3DFVF_TEX1)

typedef struct {
    float x, y, z;
    float weight0;
    DWORD indices;
    DWORD color;
} skin_v_t;
#define FVF_SKIN  (D3DFVF_XYZB2 | D3DFVF_LASTBETA_UBYTE4 | D3DFVF_DIFFUSE)

typedef struct {
    float x, y, z;
    float idx;
    float nx, ny, nz;
    float u, v;
} vs11_v_t;

typedef struct {
    char title[28];
    char footer[36];
    char log_line[224];
    int  passed;
} test_result_t;

/* ============================================================================
 * Global State (All Large Buffers in BSS -> Zero Stack Pressure)
 * ============================================================================ */
static HMODULE              g_hD3D8       = NULL;
static IDirect3D8          *g_pD3D        = NULL;
static IDirect3DDevice8    *g_pDev        = NULL;
static D3DDISPLAYMODE       g_disp_mode;
static D3DFORMAT            g_bb_fmt      = D3DFMT_X8R8G8B8;
static D3DFORMAT            g_ds_fmt      = D3DFMT_D16;
static D3DCAPS8             g_caps;
static D3DADAPTER_IDENTIFIER8 g_ident;
static int                  g_hw_vp       = 0;
static int                  g_auto_mode   = 0;
static int                  g_tests_done  = 0;
static int                  g_pass_count  = 0;
static int                  g_log_ok      = 0;
static char                 g_init_err[128];

static test_result_t        g_tests[NUM_TESTS];
static uint32_t             g_tile_px[TILE_W * TILE_H];
static char                 g_log_buf[16384];
static uint32_t             g_log_len     = 0;

/* Scratch buffers in BSS for mipmap generation / vertex setup */
static uint32_t             g_mip_prev[64 * 64];
static uint32_t             g_mip_curr[64 * 64];

/* GDI fonts */
static HFONT                g_fBold       = NULL;
static HFONT                g_fSmall      = NULL;
static HFONT                g_fBig        = NULL;

/* ============================================================================
 * Zero-CRT Memory, String, Formatting & Pure Inline Math Helpers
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
    int i = 0, j;
    if (v == 0u) {
        tmp[i++] = '0';
    } else {
        while (v > 0u && i < 15) {
            tmp[i++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    for (j = 0; j < i / 2; j++) {
        char c = tmp[j];
        tmp[j] = tmp[i - 1 - j];
        tmp[i - 1 - j] = c;
    }
    tmp[i] = '\0';
    scat(d, tmp, maxn);
}

static void scat_hex(char *d, uint32_t v, int digits, int maxn) {
    static const char hx[] = "0123456789ABCDEF";
    char tmp[12];
    int i;
    if (digits > 8) digits = 8;
    for (i = 0; i < digits; i++) {
        tmp[digits - 1 - i] = hx[(v >> (i * 4)) & 0xFu];
    }
    tmp[digits] = '\0';
    scat(d, tmp, maxn);
}

static void scat_rgb(char *d, uint32_t rgb, int maxn) {
    scat_hex(d, rgb & 0x00FFFFFFu, 6, maxn);
}

static void scat_hr(char *d, HRESULT hr, int maxn) {
    scat(d, "0x", maxn);
    scat_hex(d, (uint32_t)hr, 8, maxn);
}

static void log_str(const char *s) {
    while (*s && g_log_len + 1u < sizeof(g_log_buf)) {
        g_log_buf[g_log_len++] = *s++;
    }
    g_log_buf[g_log_len] = '\0';
}

static void log_u32(uint32_t v) {
    char tmp[16];
    tmp[0] = '\0';
    scat_u32(tmp, v, sizeof(tmp));
    log_str(tmp);
}

static void log_hex8(uint32_t v) {
    char tmp[12];
    scpy(tmp, "0x", sizeof(tmp));
    scat_hex(tmp, v, 8, sizeof(tmp));
    log_str(tmp);
}

static DWORD f2dw(float f) {
    union { float f; DWORD d; } u;
    u.f = f;
    return u.d;
}

static float f_sqrt(float x) {
    float r;
    int i;
    if (x <= 0.0f) return 0.0f;
    r = (x > 1.0f) ? x * 0.5f : 1.0f;
    for (i = 0; i < 12; i++) {
        r = 0.5f * (r + x / r);
    }
    return r;
}

static void mat_identity(D3DMATRIX *m) {
    zmem(m, sizeof(*m));
    m->_11 = 1.0f;
    m->_22 = 1.0f;
    m->_33 = 1.0f;
    m->_44 = 1.0f;
}

static void mat_translate(D3DMATRIX *m, float tx, float ty, float tz) {
    mat_identity(m);
    m->_41 = tx;
    m->_42 = ty;
    m->_43 = tz;
}

static void mat_scale_trans(D3DMATRIX *m, float sx, float sy, float sz,
                            float tx, float ty, float tz) {
    zmem(m, sizeof(*m));
    m->_11 = sx;
    m->_22 = sy;
    m->_33 = sz;
    m->_41 = tx;
    m->_42 = ty;
    m->_43 = tz;
    m->_44 = 1.0f;
}

static void mat_persp_lh(D3DMATRIX *m, float yScale, float aspect, float zn, float zf) {
    zmem(m, sizeof(*m));
    m->_11 = yScale / aspect;
    m->_22 = yScale;
    m->_33 = zf / (zf - zn);
    m->_34 = 1.0f;
    m->_43 = (-zn * zf) / (zf - zn);
}

static void mat_lookat_lh(D3DMATRIX *m,
                          float ex, float ey, float ez,
                          float ax, float ay, float az,
                          float ux, float uy, float uz) {
    float zx = ax - ex, zy = ay - ey, zz = az - ez;
    float zl = f_sqrt(zx * zx + zy * zy + zz * zz);
    float xx, xy, xz, xl;
    float yx, yy, yz;
    if (zl > 1e-6f) { zx /= zl; zy /= zl; zz /= zl; }
    xx = uy * zz - uz * zy;
    xy = uz * zx - ux * zz;
    xz = ux * zy - uy * zx;
    xl = f_sqrt(xx * xx + xy * xy + xz * xz);
    if (xl > 1e-6f) { xx /= xl; xy /= xl; xz /= xl; }
    yx = zy * xz - zz * xy;
    yy = zz * xx - zx * xz;
    yz = zx * xy - zy * xx;

    mat_identity(m);
    m->_11 = xx; m->_12 = yx; m->_13 = zx;
    m->_21 = xy; m->_22 = yy; m->_23 = zy;
    m->_31 = xz; m->_32 = yz; m->_33 = zz;
    m->_41 = -(xx * ex + xy * ey + xz * ez);
    m->_42 = -(yx * ex + yy * ey + yz * ez);
    m->_43 = -(zx * ex + zy * ey + zz * ez);
}

/* ============================================================================
 * Pixel Color Comparison & Backbuffer Tile Readback
 * ============================================================================ */
static int ch_near(int a, int b, int tol) {
    int d = a - b;
    return (d < 0 ? -d : d) <= tol;
}

static int rgb_near(uint32_t px, int er, int eg, int eb, int tol) {
    int r = (int)((px >> 16) & 0xFFu);
    int g = (int)((px >> 8) & 0xFFu);
    int b = (int)(px & 0xFFu);
    return ch_near(r, er, tol) && ch_near(g, eg, tol) && ch_near(b, eb, tol);
}

static int px_luma(uint32_t px) {
    int r = (int)((px >> 16) & 0xFFu);
    int g = (int)((px >> 8) & 0xFFu);
    int b = (int)(px & 0xFFu);
    return (r * 77 + g * 150 + b * 29) >> 8;
}

static uint32_t tile_px(int lx, int ly) {
    if (lx < 0) lx = 0;
    if (lx >= TILE_W) lx = TILE_W - 1;
    if (ly < 0) ly = 0;
    if (ly >= TILE_H) ly = TILE_H - 1;
    return g_tile_px[ly * TILE_W + lx];
}

static uint32_t decode_row_px(const uint8_t *row, int x, D3DFORMAT fmt) {
    if (fmt == D3DFMT_R5G6B5) {
        uint16_t v = ((const uint16_t *)row)[x];
        uint32_t r = (((uint32_t)(v >> 11) & 31u) * 255u) / 31u;
        uint32_t g = (((uint32_t)(v >> 5)  & 63u) * 255u) / 63u;
        uint32_t b = (((uint32_t)v         & 31u) * 255u) / 31u;
        return (r << 16) | (g << 8) | b;
    }
    if (fmt == D3DFMT_X1R5G5B5 || fmt == D3DFMT_A1R5G5B5) {
        uint16_t v = ((const uint16_t *)row)[x];
        uint32_t r = (((uint32_t)(v >> 10) & 31u) * 255u) / 31u;
        uint32_t g = (((uint32_t)(v >> 5)  & 31u) * 255u) / 31u;
        uint32_t b = (((uint32_t)v         & 31u) * 255u) / 31u;
        return (r << 16) | (g << 8) | b;
    }
    if (fmt == D3DFMT_R8G8B8) {
        const uint8_t *p = row + x * 3;
        return ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[0];
    }
    /* D3DFMT_X8R8G8B8 / D3DFMT_A8R8G8B8 */
    return ((const uint32_t *)row)[x] & 0x00FFFFFFu;
}

static int readback_tile(int tx, int ty) {
    IDirect3DSurface8 *bb = NULL;
    IDirect3DSurface8 *img = NULL;
    D3DLOCKED_RECT lr;
    RECT rc;
    HRESULT hr;
    int x, y;

    zmem(g_tile_px, sizeof(g_tile_px));
    if (!g_pDev) return 0;

    hr = IDirect3DDevice8_GetBackBuffer(g_pDev, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    if (FAILED(hr) || !bb) return 0;

    rc.left = tx;
    rc.top = ty;
    rc.right = tx + TILE_W;
    rc.bottom = ty + TILE_H;

    hr = IDirect3DSurface8_LockRect(bb, &lr, &rc, D3DLOCK_READONLY);
    if (SUCCEEDED(hr) && lr.pBits) {
        for (y = 0; y < TILE_H; y++) {
            const uint8_t *row = (const uint8_t *)lr.pBits + y * lr.Pitch;
            for (x = 0; x < TILE_W; x++) {
                g_tile_px[y * TILE_W + x] = decode_row_px(row, x, g_bb_fmt);
            }
        }
        IDirect3DSurface8_UnlockRect(bb);
        IDirect3DSurface8_Release(bb);
        return 1;
    }

    /* Fallback: CreateImageSurface + CopyRects + LockRect */
    hr = IDirect3DDevice8_CreateImageSurface(g_pDev, TILE_W, TILE_H, g_bb_fmt, &img);
    if (SUCCEEDED(hr) && img) {
        POINT pt;
        pt.x = 0;
        pt.y = 0;
        hr = IDirect3DDevice8_CopyRects(g_pDev, bb, &rc, 1, img, &pt);
        if (SUCCEEDED(hr)) {
            hr = IDirect3DSurface8_LockRect(img, &lr, NULL, D3DLOCK_READONLY);
            if (SUCCEEDED(hr) && lr.pBits) {
                for (y = 0; y < TILE_H; y++) {
                    const uint8_t *row = (const uint8_t *)lr.pBits + y * lr.Pitch;
                    for (x = 0; x < TILE_W; x++) {
                        g_tile_px[y * TILE_W + x] = decode_row_px(row, x, g_bb_fmt);
                    }
                }
                IDirect3DSurface8_UnlockRect(img);
                IDirect3DSurface8_Release(img);
                IDirect3DSurface8_Release(bb);
                return 1;
            }
        }
        IDirect3DSurface8_Release(img);
    }

    IDirect3DSurface8_Release(bb);
    return 0;
}

/* ============================================================================
 * Strict Per-Test Device State Reset & Quad Drawing Helpers
 * ============================================================================ */
static void reset_tile_state(int tx, int ty, int tw, int th) {
    D3DVIEWPORT8 vp;
    D3DMATRIX id;
    DWORD st;

    vp.X = (DWORD)tx;
    vp.Y = (DWORD)ty;
    vp.Width = (DWORD)tw;
    vp.Height = (DWORD)th;
    vp.MinZ = 0.0f;
    vp.MaxZ = 1.0f;
    IDirect3DDevice8_SetViewport(g_pDev, &vp);

    IDirect3DDevice8_SetPixelShader(g_pDev, 0);
    IDirect3DDevice8_SetVertexShader(g_pDev, FVF_TLVC);
    for (st = 0; st < 4u; st++) {
        IDirect3DDevice8_SetStreamSource(g_pDev, st, NULL, 0);
    }
    IDirect3DDevice8_SetIndices(g_pDev, NULL, 0);

    for (st = 0; st < 8u; st++) {
        IDirect3DDevice8_SetTexture(g_pDev, st, NULL);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_COLOROP,
                                              (st == 0u) ? D3DTOP_MODULATE : D3DTOP_DISABLE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_COLORARG2, D3DTA_CURRENT);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_COLORARG0, D3DTA_CURRENT);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_ALPHAOP,
                                              (st == 0u) ? D3DTOP_SELECTARG1 : D3DTOP_DISABLE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_ALPHAARG2, D3DTA_CURRENT);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_ALPHAARG0, D3DTA_CURRENT);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_RESULTARG, D3DTA_CURRENT);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_TEXCOORDINDEX, st);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_MINFILTER, D3DTEXF_POINT);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_MAGFILTER, D3DTEXF_POINT);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_MIPFILTER, D3DTEXF_NONE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_MAXANISOTROPY, 1u);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_ADDRESSU, D3DTADDRESS_WRAP);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_ADDRESSV, D3DTADDRESS_WRAP);
        IDirect3DDevice8_SetTextureStageState(g_pDev, st, D3DTSS_ADDRESSW, D3DTADDRESS_WRAP);
    }

    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_ZENABLE, D3DZB_FALSE);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_ZWRITEENABLE, TRUE);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_CLIPPING, TRUE);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_ALPHABLENDENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_SRCBLEND, D3DBLEND_ONE);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_DESTBLEND, D3DBLEND_ZERO);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_BLENDOP, D3DBLENDOP_ADD);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_ALPHATESTENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_FOGENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_SPECULARENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_COLORWRITEENABLE,
                                    D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN |
                                    D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_TEXTUREFACTOR, 0xFFFFFFFFu);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_SHADEMODE, D3DSHADE_GOURAUD);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_FILLMODE, D3DFILL_SOLID);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_POINTSPRITEENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_POINTSCALEENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_POINTSIZE, f2dw(1.0f));
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_POINTSIZE_MIN, f2dw(1.0f));
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_POINTSIZE_MAX, f2dw(64.0f));
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_POINTSCALE_A, f2dw(1.0f));
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_POINTSCALE_B, f2dw(0.0f));
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_POINTSCALE_C, f2dw(0.0f));
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_INDEXEDVERTEXBLENDENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_VERTEXBLEND, D3DVBF_DISABLE);
    IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_NORMALIZENORMALS, FALSE);

    mat_identity(&id);
    IDirect3DDevice8_SetTransform(g_pDev, D3DTS_WORLD, &id);
    IDirect3DDevice8_SetTransform(g_pDev, D3DTS_VIEW, &id);
    IDirect3DDevice8_SetTransform(g_pDev, D3DTS_PROJECTION, &id);
}

static void clear_tile(int tx, int ty, DWORD color, float z) {
    D3DRECT rc;
    rc.x1 = tx;
    rc.y1 = ty;
    rc.x2 = tx + TILE_W;
    rc.y2 = ty + TILE_H;
    IDirect3DDevice8_Clear(g_pDev, 1, &rc, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, color, z, 0);
}

static void draw_quad_tlvc(float x0, float y0, float x1, float y1, float z, DWORD color) {
    tlvc_t v[4];
    v[0].x = x0; v[0].y = y0; v[0].z = z; v[0].rhw = 1.0f; v[0].color = color;
    v[1].x = x1; v[1].y = y0; v[1].z = z; v[1].rhw = 1.0f; v[1].color = color;
    v[2].x = x0; v[2].y = y1; v[2].z = z; v[2].rhw = 1.0f; v[2].color = color;
    v[3].x = x1; v[3].y = y1; v[3].z = z; v[3].rhw = 1.0f; v[3].color = color;
    IDirect3DDevice8_DrawPrimitiveUP(g_pDev, D3DPT_TRIANGLESTRIP, 2, v, sizeof(tlvc_t));
}

static void tile_origin(int idx, int *tx, int *ty) {
    *tx = (idx % GRID_COLS) * TILE_W;
    *ty = (idx / GRID_COLS) * TILE_H;
}

/* ============================================================================
 * T1: D3DCAPS8 & Formats Audit (Tile 0)
 * ============================================================================ */
static void run_test_1_caps(int idx) {
    int tx, ty, i;
    int checks[14];
    int ok_cnt = 0;
    HRESULT hr_vol, hr_ib32;
    IDirect3DIndexBuffer8 *tmp_ib = NULL;
    int ib32_ok = 0;
    int rb_ok;
    uint32_t p_bar;
    test_result_t *tr = &g_tests[idx];

    scpy(tr->title, "T1: Caps & Formats", sizeof(tr->title));
    tile_origin(idx, &tx, &ty);
    reset_tile_state(tx, ty, TILE_W, TILE_H);

    hr_vol = IDirect3D8_CheckDeviceFormat(g_pD3D, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL,
                                          g_disp_mode.Format, 0,
                                          D3DRTYPE_VOLUMETEXTURE, D3DFMT_A8R8G8B8);
    hr_ib32 = IDirect3D8_CheckDeviceFormat(g_pD3D, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL,
                                           g_disp_mode.Format, 0,
                                           D3DRTYPE_INDEXBUFFER, D3DFMT_INDEX32);
    if (SUCCEEDED(hr_ib32)) {
        ib32_ok = 1;
    } else if (hr_ib32 == D3DERR_INVALIDCALL && g_caps.MaxVertexIndex > 0xFFFFu) {
        /* Real DX8.1 d3d8.dll rejects D3DRTYPE_INDEXBUFFER in CheckDeviceFormat
         * and checks MaxVertexIndex > 0xFFFF + CreateIndexBuffer(INDEX32) instead. */
        if (SUCCEEDED(IDirect3DDevice8_CreateIndexBuffer(g_pDev, 16, D3DUSAGE_WRITEONLY,
                                                         D3DFMT_INDEX32, D3DPOOL_DEFAULT, &tmp_ib)) && tmp_ib) {
            ib32_ok = 1;
            IDirect3DIndexBuffer8_Release(tmp_ib);
        }
    }

    checks[0]  = (g_caps.MaxStreams >= 4u);
    checks[1]  = (g_caps.MaxPointSize >= 64.0f);
    checks[2]  = (g_caps.MaxAnisotropy >= 16u);
    checks[3]  = (g_caps.MaxVolumeExtent >= 64u);
    checks[4]  = (g_caps.MaxVertexBlendMatrixIndex >= 8u);
    checks[5]  = (g_caps.VertexShaderVersion >= D3DVS_VERSION(1, 1));
    checks[6]  = (g_caps.MaxVertexShaderConst >= 96u);
    checks[7]  = (g_caps.PixelShaderVersion >= D3DPS_VERSION(1, 4));
    checks[8]  = ((g_caps.PrimitiveMiscCaps &
                   (D3DPMISCCAPS_COLORWRITEENABLE | D3DPMISCCAPS_BLENDOP | D3DPMISCCAPS_TSSARGTEMP)) ==
                  (D3DPMISCCAPS_COLORWRITEENABLE | D3DPMISCCAPS_BLENDOP | D3DPMISCCAPS_TSSARGTEMP));
    checks[9]  = ((g_caps.TextureOpCaps &
                   (D3DTEXOPCAPS_MULTIPLYADD | D3DTEXOPCAPS_LERP)) ==
                  (D3DTEXOPCAPS_MULTIPLYADD | D3DTEXOPCAPS_LERP));
    checks[10] = ((g_caps.TextureCaps & D3DPTEXTURECAPS_VOLUMEMAP) != 0u);
    checks[11] = ((g_caps.VertexProcessingCaps & D3DVTXPCAPS_NO_VSDT_UBYTE4) == 0u);
    checks[12] = SUCCEEDED(hr_vol);
    checks[13] = (ib32_ok && g_hw_vp);

    for (i = 0; i < 14; i++) ok_cnt += checks[i];

    clear_tile(tx, ty, D3DCOLOR_XRGB(20, 28, 44), 1.0f);
    if (SUCCEEDED(IDirect3DDevice8_BeginScene(g_pDev))) {
        IDirect3DDevice8_SetVertexShader(g_pDev, FVF_TLVC);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);

        /* 14 mini caps bars across top half */
        for (i = 0; i < 14; i++) {
            float x0 = (float)(tx + 12 + i * 12 + 1);
            float x1 = x0 + 9.0f;
            DWORD col = checks[i] ? D3DCOLOR_XRGB(40, 224, 96) : D3DCOLOR_XRGB(232, 48, 48);
            draw_quad_tlvc(x0, (float)(ty + 34), x1, (float)(ty + 86), 0.5f, col);
        }

        /* Main status bar */
        draw_quad_tlvc((float)(tx + 16), (float)(ty + 102),
                       (float)(tx + 184), (float)(ty + 138), 0.5f,
                       (ok_cnt == 14) ? D3DCOLOR_XRGB(32, 200, 96) : D3DCOLOR_XRGB(220, 48, 48));

        IDirect3DDevice8_EndScene(g_pDev);
    }

    rb_ok = readback_tile(tx, ty);
    p_bar = tile_px(100, 120);
    tr->passed = (ok_cnt == 14) && rb_ok && rgb_near(p_bar, 32, 200, 96, RGB_TOL);

    scpy(tr->footer, "Caps ", sizeof(tr->footer));
    scat_u32(tr->footer, (uint32_t)ok_cnt, sizeof(tr->footer));
    scat(tr->footer, "/14 VS=", sizeof(tr->footer));
    scat_u32(tr->footer, D3DSHADER_VERSION_MAJOR(g_caps.VertexShaderVersion), sizeof(tr->footer));
    scat(tr->footer, ".", sizeof(tr->footer));
    scat_u32(tr->footer, D3DSHADER_VERSION_MINOR(g_caps.VertexShaderVersion), sizeof(tr->footer));
    scat(tr->footer, " PS=", sizeof(tr->footer));
    scat_u32(tr->footer, D3DSHADER_VERSION_MAJOR(g_caps.PixelShaderVersion), sizeof(tr->footer));
    scat(tr->footer, ".", sizeof(tr->footer));
    scat_u32(tr->footer, D3DSHADER_VERSION_MINOR(g_caps.PixelShaderVersion), sizeof(tr->footer));

    scpy(tr->log_line, "ok=", sizeof(tr->log_line));
    scat_u32(tr->log_line, (uint32_t)ok_cnt, sizeof(tr->log_line));
    scat(tr->log_line, "/14 Strm=", sizeof(tr->log_line));
    scat_u32(tr->log_line, g_caps.MaxStreams, sizeof(tr->log_line));
    scat(tr->log_line, " Pt=", sizeof(tr->log_line));
    scat_u32(tr->log_line, (uint32_t)g_caps.MaxPointSize, sizeof(tr->log_line));
    scat(tr->log_line, " Ani=", sizeof(tr->log_line));
    scat_u32(tr->log_line, g_caps.MaxAnisotropy, sizeof(tr->log_line));
    scat(tr->log_line, " Vol=", sizeof(tr->log_line));
    scat_u32(tr->log_line, g_caps.MaxVolumeExtent, sizeof(tr->log_line));
    scat(tr->log_line, " Pal=", sizeof(tr->log_line));
    scat_u32(tr->log_line, g_caps.MaxVertexBlendMatrixIndex, sizeof(tr->log_line));
    scat(tr->log_line, " VSC=", sizeof(tr->log_line));
    scat_u32(tr->log_line, g_caps.MaxVertexShaderConst, sizeof(tr->log_line));
    scat(tr->log_line, " VolFmt=", sizeof(tr->log_line));
    scat_hr(tr->log_line, hr_vol, sizeof(tr->log_line));
    scat(tr->log_line, " IB32=", sizeof(tr->log_line));
    scat_hr(tr->log_line, hr_ib32, sizeof(tr->log_line));
    scat(tr->log_line, " bar=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_bar, sizeof(tr->log_line));
}

/* ============================================================================
 * T2: ColorWriteEnable + BlendOp + 32-bit Index Buffer (Tile 1)
 * ============================================================================ */
static void run_test_2_cwe_blendop_ib32(int idx) {
    int tx, ty;
    IDirect3DVertexBuffer8 *vb = NULL;
    IDirect3DIndexBuffer8  *ib = NULL;
    BYTE *pData = NULL;
    HRESULT hr_vb, hr_ib;
    uint32_t p_cwe, p_rev, p_sub;
    int ok_cwe, ok_rev, ok_sub;
    test_result_t *tr = &g_tests[idx];

    scpy(tr->title, "T2: CWE+BlendOp+IB32", sizeof(tr->title));
    tile_origin(idx, &tx, &ty);
    reset_tile_state(tx, ty, TILE_W, TILE_H);
    clear_tile(tx, ty, D3DCOLOR_XRGB(0x20, 0x20, 0x20), 1.0f);

    /* 5 quads = 20 vertices, 30 32-bit indices:
     *   Quad 0 (verts  0.. 3): Left  CWE white quad
     *   Quad 1 (verts  4.. 7): UR    REVSUBTRACT dst (0xC0, 0x80, 0x40)
     *   Quad 2 (verts  8..11): UR    REVSUBTRACT src (0x40, 0x60, 0x80) -> dst-src = (0x80, 0x20, 0x00)
     *   Quad 3 (verts 12..15): LR    SUBTRACT    dst (0x30, 0x80, 0x20)
     *   Quad 4 (verts 16..19): LR    SUBTRACT    src (0xD0, 0x40, 0xE0) -> src-dst = (0xA0, 0x00, 0xC0)
     */
    hr_vb = IDirect3DDevice8_CreateVertexBuffer(g_pDev, 20 * sizeof(tlvc_t),
                                                D3DUSAGE_WRITEONLY, FVF_TLVC,
                                                D3DPOOL_DEFAULT, &vb);
    hr_ib = IDirect3DDevice8_CreateIndexBuffer(g_pDev, 30 * sizeof(uint32_t),
                                               D3DUSAGE_WRITEONLY, D3DFMT_INDEX32,
                                               D3DPOOL_DEFAULT, &ib);
    if (SUCCEEDED(hr_vb) && SUCCEEDED(hr_ib) && vb && ib) {
        if (SUCCEEDED(IDirect3DVertexBuffer8_Lock(vb, 0, 0, &pData, 0)) && pData) {
            tlvc_t *v = (tlvc_t *)pData;
            float qx0[5], qy0[5], qx1[5], qy1[5];
            DWORD qcol[5];
            int q;
            qx0[0] = (float)(tx + 12);  qy0[0] = (float)(ty + 30);  qx1[0] = (float)(tx + 94);  qy1[0] = (float)(ty + 170); qcol[0] = D3DCOLOR_XRGB(0xFF, 0xFF, 0xFF);
            qx0[1] = (float)(tx + 104); qy0[1] = (float)(ty + 30);  qx1[1] = (float)(tx + 188); qy1[1] = (float)(ty + 96);  qcol[1] = D3DCOLOR_XRGB(0xC0, 0x80, 0x40);
            qx0[2] = (float)(tx + 104); qy0[2] = (float)(ty + 30);  qx1[2] = (float)(tx + 188); qy1[2] = (float)(ty + 96);  qcol[2] = D3DCOLOR_XRGB(0x40, 0x60, 0x80);
            qx0[3] = (float)(tx + 104); qy0[3] = (float)(ty + 104); qx1[3] = (float)(tx + 188); qy1[3] = (float)(ty + 170); qcol[3] = D3DCOLOR_XRGB(0x30, 0x80, 0x20);
            qx0[4] = (float)(tx + 104); qy0[4] = (float)(ty + 104); qx1[4] = (float)(tx + 188); qy1[4] = (float)(ty + 170); qcol[4] = D3DCOLOR_XRGB(0xD0, 0x40, 0xE0);
            for (q = 0; q < 5; q++) {
                tlvc_t *p = &v[q * 4];
                p[0].x = qx0[q]; p[0].y = qy0[q]; p[0].z = 0.5f; p[0].rhw = 1.0f; p[0].color = qcol[q];
                p[1].x = qx1[q]; p[1].y = qy0[q]; p[1].z = 0.5f; p[1].rhw = 1.0f; p[1].color = qcol[q];
                p[2].x = qx1[q]; p[2].y = qy1[q]; p[2].z = 0.5f; p[2].rhw = 1.0f; p[2].color = qcol[q];
                p[3].x = qx0[q]; p[3].y = qy1[q]; p[3].z = 0.5f; p[3].rhw = 1.0f; p[3].color = qcol[q];
            }
            IDirect3DVertexBuffer8_Unlock(vb);
        }

        if (SUCCEEDED(IDirect3DIndexBuffer8_Lock(ib, 0, 0, &pData, 0)) && pData) {
            uint32_t *ix = (uint32_t *)pData;
            uint32_t q;
            for (q = 0; q < 5u; q++) {
                uint32_t b = q * 4u;
                ix[q * 6u + 0u] = b + 0u;
                ix[q * 6u + 1u] = b + 1u;
                ix[q * 6u + 2u] = b + 2u;
                ix[q * 6u + 3u] = b + 0u;
                ix[q * 6u + 4u] = b + 2u;
                ix[q * 6u + 5u] = b + 3u;
            }
            IDirect3DIndexBuffer8_Unlock(ib);
        }

        if (SUCCEEDED(IDirect3DDevice8_BeginScene(g_pDev))) {
            IDirect3DDevice8_SetVertexShader(g_pDev, FVF_TLVC);
            IDirect3DDevice8_SetStreamSource(g_pDev, 0, vb, sizeof(tlvc_t));
            IDirect3DDevice8_SetIndices(g_pDev, ib, 0);
            IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
            IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);

            /* Left: COLORWRITEENABLE = RED | BLUE on (0x20,0x20,0x20) background */
            IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_ALPHABLENDENABLE, FALSE);
            IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_COLORWRITEENABLE,
                                            D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_BLUE);
            IDirect3DDevice8_DrawIndexedPrimitive(g_pDev, D3DPT_TRIANGLELIST, 0, 4, 0, 2);

            /* Restore full color write mask */
            IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_COLORWRITEENABLE,
                                            D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN |
                                            D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);

            /* Upper-right: REVSUBTRACT (Dst - Src) */
            IDirect3DDevice8_DrawIndexedPrimitive(g_pDev, D3DPT_TRIANGLELIST, 4, 4, 6, 2);
            IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_ALPHABLENDENABLE, TRUE);
            IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_SRCBLEND, D3DBLEND_ONE);
            IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_DESTBLEND, D3DBLEND_ONE);
            IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_BLENDOP, D3DBLENDOP_REVSUBTRACT);
            IDirect3DDevice8_DrawIndexedPrimitive(g_pDev, D3DPT_TRIANGLELIST, 8, 4, 12, 2);

            /* Lower-right: SUBTRACT (Src - Dst) */
            IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_ALPHABLENDENABLE, FALSE);
            IDirect3DDevice8_DrawIndexedPrimitive(g_pDev, D3DPT_TRIANGLELIST, 12, 4, 18, 2);
            IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_ALPHABLENDENABLE, TRUE);
            IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_BLENDOP, D3DBLENDOP_SUBTRACT);
            IDirect3DDevice8_DrawIndexedPrimitive(g_pDev, D3DPT_TRIANGLELIST, 16, 4, 24, 2);

            IDirect3DDevice8_EndScene(g_pDev);
        }
    }

    if (ib) IDirect3DIndexBuffer8_Release(ib);
    if (vb) IDirect3DVertexBuffer8_Release(vb);

    readback_tile(tx, ty);
    p_cwe = tile_px(53, 100);
    p_rev = tile_px(146, 63);
    p_sub = tile_px(146, 137);

    ok_cwe = rgb_near(p_cwe, 0xFF, 0x20, 0xFF, RGB_TOL);
    ok_rev = rgb_near(p_rev, 0x80, 0x20, 0x00, RGB_TOL);
    ok_sub = rgb_near(p_sub, 0xA0, 0x00, 0xC0, RGB_TOL);
    tr->passed = SUCCEEDED(hr_vb) && SUCCEEDED(hr_ib) && ok_cwe && ok_rev && ok_sub;

    scpy(tr->footer, "C=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_cwe, sizeof(tr->footer));
    scat(tr->footer, " R=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_rev, sizeof(tr->footer));
    scat(tr->footer, " S=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_sub, sizeof(tr->footer));

    scpy(tr->log_line, "CWE=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_cwe, sizeof(tr->log_line));
    scat(tr->log_line, "(exp FF20FF) REV=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_rev, sizeof(tr->log_line));
    scat(tr->log_line, "(exp 802000) SUB=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_sub, sizeof(tr->log_line));
    scat(tr->log_line, "(exp A000C0)", sizeof(tr->log_line));
}

/* ============================================================================
 * T3: XYZRHW Negative-Z (-0.08) & Far-Z (1.05) - Touhou 7 Regression (Tile 2)
 * ============================================================================ */
static void run_test_3_xyzrhw_z(int idx) {
    int tx, ty;
    uint32_t p_neg, p_mid, p_far;
    int ok_neg, ok_mid, ok_far;
    test_result_t *tr = &g_tests[idx];

    scpy(tr->title, "T3: XYZRHW Neg/Far Z", sizeof(tr->title));
    tile_origin(idx, &tx, &ty);
    reset_tile_state(tx, ty, TILE_W, TILE_H);
    clear_tile(tx, ty, D3DCOLOR_XRGB(20, 20, 32), 0.75f);

    if (SUCCEEDED(IDirect3DDevice8_BeginScene(g_pDev))) {
        IDirect3DDevice8_SetVertexShader(g_pDev, FVF_TLVC);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);

        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_ZENABLE, D3DZB_TRUE);
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_ZWRITEENABLE, FALSE);
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_CLIPPING, TRUE);

        /* Left: z = -0.08f (exact Touhou 7 Demo Mode value) -> RED */
        draw_quad_tlvc((float)(tx + 12), (float)(ty + 30), (float)(tx + 66), (float)(ty + 170),
                       -0.08f, D3DCOLOR_XRGB(255, 40, 40));

        /* Middle: z = 0.50f -> GREEN */
        draw_quad_tlvc((float)(tx + 73), (float)(ty + 30), (float)(tx + 127), (float)(ty + 170),
                       0.50f, D3DCOLOR_XRGB(40, 255, 40));

        /* Right: z = 1.05f with ZFUNC = ALWAYS -> BLUE (must not far-clip!) */
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_ZFUNC, D3DCMP_ALWAYS);
        draw_quad_tlvc((float)(tx + 134), (float)(ty + 30), (float)(tx + 188), (float)(ty + 170),
                       1.05f, D3DCOLOR_XRGB(40, 120, 255));

        IDirect3DDevice8_EndScene(g_pDev);
    }

    readback_tile(tx, ty);
    p_neg = tile_px(39, 100);
    p_mid = tile_px(100, 100);
    p_far = tile_px(161, 100);

    ok_neg = rgb_near(p_neg, 255, 40, 40, RGB_TOL);
    ok_mid = rgb_near(p_mid, 40, 255, 40, RGB_TOL);
    ok_far = rgb_near(p_far, 40, 120, 255, RGB_TOL);
    tr->passed = ok_neg && ok_mid && ok_far;

    scpy(tr->footer, "N=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_neg, sizeof(tr->footer));
    scat(tr->footer, " M=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_mid, sizeof(tr->footer));
    scat(tr->footer, " F=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_far, sizeof(tr->footer));

    scpy(tr->log_line, "z=-0.08:", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_neg, sizeof(tr->log_line));
    scat(tr->log_line, "(FF2828) z=0.50:", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_mid, sizeof(tr->log_line));
    scat(tr->log_line, "(28FF28) z=1.05:", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_far, sizeof(tr->log_line));
    scat(tr->log_line, "(2878FF)", sizeof(tr->log_line));
}

/* ============================================================================
 * T4: Multi-Stream D3DVSD (3 Streams: FLOAT3 + D3DCOLOR + SHORT2) (Tile 3)
 * ============================================================================ */
static void run_test_4_multistream(int idx) {
    static const DWORD decl_short2[] = {
        D3DVSD_STREAM(0),
        D3DVSD_REG(D3DVSDE_POSITION,  D3DVSDT_FLOAT3),
        D3DVSD_STREAM(1),
        D3DVSD_REG(D3DVSDE_DIFFUSE,   D3DVSDT_D3DCOLOR),
        D3DVSD_STREAM(2),
        D3DVSD_REG(D3DVSDE_TEXCOORD0, D3DVSDT_SHORT2),
        D3DVSD_END()
    };
    static const DWORD decl_float2[] = {
        D3DVSD_STREAM(0),
        D3DVSD_REG(D3DVSDE_POSITION,  D3DVSDT_FLOAT3),
        D3DVSD_STREAM(1),
        D3DVSD_REG(D3DVSDE_DIFFUSE,   D3DVSDT_D3DCOLOR),
        D3DVSD_STREAM(2),
        D3DVSD_REG(D3DVSDE_TEXCOORD0, D3DVSDT_FLOAT2),
        D3DVSD_END()
    };
    /* Minimal passthrough vs_1_1 used only if d3d8.dll rejects SHORT2 in FF decl:
     *   mov oPos, v0
     *   mov oD0,  v5
     *   mov oT0,  v7
     */
    static const DWORD vs_pass_short2[] = {
        D3DVS_VERSION(1, 1),
        D3DSIO_MOV, 0x80000000u | D3DSPR_RASTOUT   | D3DSP_WRITEMASK_ALL | D3DSRO_POSITION,
                    0x80000000u | D3DSPR_INPUT     | D3DVS_NOSWIZZLE     | 0u,
        D3DSIO_MOV, 0x80000000u | D3DSPR_ATTROUT   | D3DSP_WRITEMASK_ALL | 0u,
                    0x80000000u | D3DSPR_INPUT     | D3DVS_NOSWIZZLE     | 5u,
        D3DSIO_MOV, 0x80000000u | D3DSPR_TEXCRDOUT | D3DSP_WRITEMASK_ALL | 0u,
                    0x80000000u | D3DSPR_INPUT     | D3DVS_NOSWIZZLE     | 7u,
        D3DVS_END()
    };

    int tx, ty, x, y;
    IDirect3DTexture8      *tex = NULL;
    IDirect3DVertexBuffer8 *vb0 = NULL, *vb1 = NULL, *vb2s = NULL, *vb2f = NULL;
    DWORD hDecl = 0, hDeclFF = 0, hDeclVS = 0;
    HRESULT hr_decl;
    int split_mode = 0;
    D3DLOCKED_RECT lr;
    BYTE *pData = NULL;
    uint32_t p_tl, p_tr, p_bl, p_br;
    int ok_all = 0;
    test_result_t *tr = &g_tests[idx];

    scpy(tr->title, "T4: 3-Stream D3DVSD", sizeof(tr->title));
    tile_origin(idx, &tx, &ty);
    reset_tile_state(tx, ty, TILE_W, TILE_H);
    clear_tile(tx, ty, D3DCOLOR_XRGB(18, 22, 32), 1.0f);

    /* Create 32x32 4-quadrant texture:
     *   TL = WHITE   (255, 255, 255)   TR = MAGENTA (255,   0, 255)
     *   BL = CYAN    (  0, 255, 255)   BR = YELLOW  (255, 255,   0)
     */
    if (SUCCEEDED(IDirect3DDevice8_CreateTexture(g_pDev, 32, 32, 1, 0,
                                                 D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex)) && tex) {
        if (SUCCEEDED(IDirect3DTexture8_LockRect(tex, 0, &lr, NULL, 0)) && lr.pBits) {
            for (y = 0; y < 32; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
                for (x = 0; x < 32; x++) {
                    if (y < 16) {
                        row[x] = (x < 16) ? D3DCOLOR_ARGB(255, 255, 255, 255)
                                          : D3DCOLOR_ARGB(255, 255,   0, 255);
                    } else {
                        row[x] = (x < 16) ? D3DCOLOR_ARGB(255,   0, 255, 255)
                                          : D3DCOLOR_ARGB(255, 255, 255,   0);
                    }
                }
            }
            IDirect3DTexture8_UnlockRect(tex, 0);
        }
    }

    /* Try primary decl-only fixed-function 3-stream with SHORT2 */
    hr_decl = IDirect3DDevice8_CreateVertexShader(g_pDev, decl_short2, NULL, &hDecl, 0);
    if (FAILED(hr_decl)) {
        /* If Microsoft d3d8.dll rejects SHORT2 with NULL function, test BOTH:
         * left half = 3-stream FF (FLOAT2) and right half = 3-stream SHORT2 (VS) */
        split_mode = 1;
        IDirect3DDevice8_CreateVertexShader(g_pDev, decl_float2, NULL, &hDeclFF, 0);
        IDirect3DDevice8_CreateVertexShader(g_pDev, decl_short2, vs_pass_short2, &hDeclVS, 0);
    }

    IDirect3DDevice8_CreateVertexBuffer(g_pDev, 8 * 3 * sizeof(float), D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &vb0);
    IDirect3DDevice8_CreateVertexBuffer(g_pDev, 8 * sizeof(DWORD),     D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &vb1);
    IDirect3DDevice8_CreateVertexBuffer(g_pDev, 8 * 2 * sizeof(int16_t), D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &vb2s);
    if (split_mode) {
        IDirect3DDevice8_CreateVertexBuffer(g_pDev, 4 * 2 * sizeof(float), D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &vb2f);
    }

    if (vb0 && SUCCEEDED(IDirect3DVertexBuffer8_Lock(vb0, 0, 0, &pData, 0)) && pData) {
        float *p = (float *)pData;
        if (!split_mode) {
            /* Single quad covering NDC [-0.85..+0.85] x [-0.70..+0.70] -> lx=15..185, ly=30..170 */
            p[0] = -0.85f; p[1] =  0.70f; p[2] = 0.5f;
            p[3] =  0.85f; p[4] =  0.70f; p[5] = 0.5f;
            p[6] = -0.85f; p[7] = -0.70f; p[8] = 0.5f;
            p[9] =  0.85f; p[10] = -0.70f; p[11] = 0.5f;
        } else {
            /* Left half (0..3): lx=12..94, ly=30..170 */
            p[0] = -0.88f; p[1] =  0.70f; p[2] = 0.5f;
            p[3] = -0.06f; p[4] =  0.70f; p[5] = 0.5f;
            p[6] = -0.88f; p[7] = -0.70f; p[8] = 0.5f;
            p[9] = -0.06f; p[10] = -0.70f; p[11] = 0.5f;
            /* Right half (4..7): lx=106..188, ly=30..170 */
            p[12] =  0.06f; p[13] =  0.70f; p[14] = 0.5f;
            p[15] =  0.88f; p[16] =  0.70f; p[17] = 0.5f;
            p[18] =  0.06f; p[19] = -0.70f; p[20] = 0.5f;
            p[21] =  0.88f; p[22] = -0.70f; p[23] = 0.5f;
        }
        IDirect3DVertexBuffer8_Unlock(vb0);
    }

    /* Stream 1: D3DCOLOR tint = (192, 255, 128) */
    if (vb1 && SUCCEEDED(IDirect3DVertexBuffer8_Lock(vb1, 0, 0, &pData, 0)) && pData) {
        DWORD *c = (DWORD *)pData;
        int i;
        for (i = 0; i < 8; i++) c[i] = D3DCOLOR_ARGB(255, 192, 255, 128);
        IDirect3DVertexBuffer8_Unlock(vb1);
    }

    /* Stream 2 (SHORT2): (0,0), (1,0), (0,1), (1,1) */
    if (vb2s && SUCCEEDED(IDirect3DVertexBuffer8_Lock(vb2s, 0, 0, &pData, 0)) && pData) {
        int16_t *uv = (int16_t *)pData;
        uv[0] = 0; uv[1] = 0;
        uv[2] = 1; uv[3] = 0;
        uv[4] = 0; uv[5] = 1;
        uv[6] = 1; uv[7] = 1;
        uv[8] = 0; uv[9] = 0;
        uv[10] = 1; uv[11] = 0;
        uv[12] = 0; uv[13] = 1;
        uv[14] = 1; uv[15] = 1;
        IDirect3DVertexBuffer8_Unlock(vb2s);
    }

    if (vb2f && SUCCEEDED(IDirect3DVertexBuffer8_Lock(vb2f, 0, 0, &pData, 0)) && pData) {
        float *uv = (float *)pData;
        uv[0] = 0.0f; uv[1] = 0.0f;
        uv[2] = 1.0f; uv[3] = 0.0f;
        uv[4] = 0.0f; uv[5] = 1.0f;
        uv[6] = 1.0f; uv[7] = 1.0f;
        IDirect3DVertexBuffer8_Unlock(vb2f);
    }

    if (tex && vb0 && vb1 && vb2s && SUCCEEDED(IDirect3DDevice8_BeginScene(g_pDev))) {
        IDirect3DDevice8_SetTexture(g_pDev, 0, (IDirect3DBaseTexture8 *)tex);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_MINFILTER, D3DTEXF_POINT);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_MAGFILTER, D3DTEXF_POINT);

        IDirect3DDevice8_SetStreamSource(g_pDev, 0, vb0, 3 * sizeof(float));
        IDirect3DDevice8_SetStreamSource(g_pDev, 1, vb1, sizeof(DWORD));

        if (!split_mode && hDecl) {
            IDirect3DDevice8_SetStreamSource(g_pDev, 2, vb2s, 2 * sizeof(int16_t));
            IDirect3DDevice8_SetVertexShader(g_pDev, hDecl);
            IDirect3DDevice8_DrawPrimitive(g_pDev, D3DPT_TRIANGLESTRIP, 0, 2);
        } else if (split_mode) {
            if (hDeclFF && vb2f) {
                IDirect3DDevice8_SetStreamSource(g_pDev, 2, vb2f, 2 * sizeof(float));
                IDirect3DDevice8_SetVertexShader(g_pDev, hDeclFF);
                IDirect3DDevice8_DrawPrimitive(g_pDev, D3DPT_TRIANGLESTRIP, 0, 2);
            }
            if (hDeclVS) {
                IDirect3DDevice8_SetStreamSource(g_pDev, 2, vb2s, 2 * sizeof(int16_t));
                IDirect3DDevice8_SetVertexShader(g_pDev, hDeclVS);
                IDirect3DDevice8_DrawPrimitive(g_pDev, D3DPT_TRIANGLESTRIP, 4, 2);
            }
        }
        IDirect3DDevice8_EndScene(g_pDev);
    }

    IDirect3DDevice8_SetVertexShader(g_pDev, FVF_TLVC);
    if (hDecl)   IDirect3DDevice8_DeleteVertexShader(g_pDev, hDecl);
    if (hDeclFF) IDirect3DDevice8_DeleteVertexShader(g_pDev, hDeclFF);
    if (hDeclVS) IDirect3DDevice8_DeleteVertexShader(g_pDev, hDeclVS);
    if (vb2f)    IDirect3DVertexBuffer8_Release(vb2f);
    if (vb2s)    IDirect3DVertexBuffer8_Release(vb2s);
    if (vb1)     IDirect3DVertexBuffer8_Release(vb1);
    if (vb0)     IDirect3DVertexBuffer8_Release(vb0);
    if (tex)     IDirect3DTexture8_Release(tex);

    readback_tile(tx, ty);
    if (!split_mode) {
        p_tl = tile_px(58, 65);
        p_tr = tile_px(142, 65);
        p_bl = tile_px(58, 135);
        p_br = tile_px(142, 135);
        ok_all = rgb_near(p_tl, 192, 255, 128, RGB_TOL) &&
                 rgb_near(p_tr, 192,   0, 128, RGB_TOL) &&
                 rgb_near(p_bl,   0, 255, 128, RGB_TOL) &&
                 rgb_near(p_br, 192, 255,   0, RGB_TOL);
    } else {
        uint32_t l_tl = tile_px(32, 65), l_br = tile_px(74, 135);
        p_tl = tile_px(126, 65);
        p_tr = tile_px(168, 65);
        p_bl = tile_px(126, 135);
        p_br = tile_px(168, 135);
        ok_all = rgb_near(l_tl, 192, 255, 128, RGB_TOL) &&
                 rgb_near(l_br, 192, 255,   0, RGB_TOL) &&
                 rgb_near(p_tl, 192, 255, 128, RGB_TOL) &&
                 rgb_near(p_tr, 192,   0, 128, RGB_TOL) &&
                 rgb_near(p_bl,   0, 255, 128, RGB_TOL) &&
                 rgb_near(p_br, 192, 255,   0, RGB_TOL);
    }

    tr->passed = ok_all;

    scpy(tr->footer, split_mode ? "S2V " : "S2F ", sizeof(tr->footer));
    scat_rgb(tr->footer, p_tl, sizeof(tr->footer));
    scat(tr->footer, "/", sizeof(tr->footer));
    scat_rgb(tr->footer, p_tr, sizeof(tr->footer));
    scat(tr->footer, "/", sizeof(tr->footer));
    scat_rgb(tr->footer, p_br, sizeof(tr->footer));

    scpy(tr->log_line, split_mode ? "mode=FF+VS_SHORT2(ff_hr=" : "mode=FF_SHORT2(hr=", sizeof(tr->log_line));
    scat_hr(tr->log_line, hr_decl, sizeof(tr->log_line));
    scat(tr->log_line, ") TL=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_tl, sizeof(tr->log_line));
    scat(tr->log_line, " TR=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_tr, sizeof(tr->log_line));
    scat(tr->log_line, " BL=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_bl, sizeof(tr->log_line));
    scat(tr->log_line, " BR=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_br, sizeof(tr->log_line));
}

/* ============================================================================
 * T5: Hardware Point Sprites (POINTSPRITE + PSIZE + POINTSCALE) (Tile 4)
 * ============================================================================ */
static void run_test_5_pointsprites(int idx) {
    int tx, ty, x, y;
    IDirect3DTexture8 *tex = NULL;
    D3DLOCKED_RECT lr;
    ps_v_t v_left;
    xyzc_t v_right;
    D3DMATRIX proj;
    uint32_t pl_c, pl_e, pl_o, pr_c, pr_e, pr_o;
    int ok_l, ok_r;
    test_result_t *tr = &g_tests[idx];

    scpy(tr->title, "T5: Point Sprites", sizeof(tr->title));
    tile_origin(idx, &tx, &ty);
    reset_tile_state(tx, ty, TILE_W, TILE_H);
    clear_tile(tx, ty, D3DCOLOR_XRGB(16, 20, 32), 1.0f);

    /* Create 32x32 bullseye texture:
     *   Outer 8 texels border -> RED    (240,  32,  32)
     *   Inner 16x16 core      -> YELLOW (255, 240,  20)
     */
    if (SUCCEEDED(IDirect3DDevice8_CreateTexture(g_pDev, 32, 32, 1, 0,
                                                 D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex)) && tex) {
        if (SUCCEEDED(IDirect3DTexture8_LockRect(tex, 0, &lr, NULL, 0)) && lr.pBits) {
            for (y = 0; y < 32; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
                for (x = 0; x < 32; x++) {
                    if (x >= 8 && x < 24 && y >= 8 && y < 24) {
                        row[x] = D3DCOLOR_ARGB(255, 255, 240, 20);
                    } else {
                        row[x] = D3DCOLOR_ARGB(255, 240, 32, 32);
                    }
                }
            }
            IDirect3DTexture8_UnlockRect(tex, 0);
        }
    }

    if (tex && SUCCEEDED(IDirect3DDevice8_BeginScene(g_pDev))) {
        IDirect3DDevice8_SetTexture(g_pDev, 0, (IDirect3DBaseTexture8 *)tex);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_MINFILTER, D3DTEXF_POINT);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_MAGFILTER, D3DTEXF_POINT);

        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_POINTSPRITEENABLE, TRUE);
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_POINTSIZE_MIN, f2dw(1.0f));
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_POINTSIZE_MAX, f2dw(64.0f));

        /* Left sprite: POINTSCALEENABLE=FALSE, per-vertex D3DFVF_PSIZE = 48.0f
         * NDC (-0.48, 0.0, 0.5) -> tile pixel (52, 100), spans 28..76 x 76..124 */
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_POINTSCALEENABLE, FALSE);
        v_left.x = -0.48f; v_left.y = 0.0f; v_left.z = 0.5f;
        v_left.psize = 48.0f;
        v_left.color = 0xFFFFFFFFu;
        IDirect3DDevice8_SetVertexShader(g_pDev, FVF_PS_V);
        IDirect3DDevice8_DrawPrimitiveUP(g_pDev, D3DPT_POINTLIST, 1, &v_left, sizeof(ps_v_t));

        /* Right sprite: POINTSCALEENABLE=TRUE (DX8 formula: Ss = Vh * Si * rsqrt(A + B*De + C*De^2))
         * With Vh=200, Si=0.32, A=0, B=0, C=1, eye pos=(0,0,2.0) -> De=2.0 -> Ss = 200*0.32/2 = 32px!
         * Skewed perspective projection puts eye (0,0,2) at NDC x=+0.48 -> tile pixel (148, 100). */
        mat_persp_lh(&proj, 1.0f, 1.0f, 0.5f, 10.0f);
        proj._31 = 0.48f;
        IDirect3DDevice8_SetTransform(g_pDev, D3DTS_PROJECTION, &proj);
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_POINTSCALEENABLE, TRUE);
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_POINTSCALE_A, f2dw(0.0f));
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_POINTSCALE_B, f2dw(0.0f));
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_POINTSCALE_C, f2dw(1.0f));
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_POINTSIZE, f2dw(0.32f));

        v_right.x = 0.0f; v_right.y = 0.0f; v_right.z = 2.0f;
        v_right.color = 0xFFFFFFFFu;
        IDirect3DDevice8_SetVertexShader(g_pDev, FVF_XYZC);
        IDirect3DDevice8_DrawPrimitiveUP(g_pDev, D3DPT_POINTLIST, 1, &v_right, sizeof(xyzc_t));

        IDirect3DDevice8_EndScene(g_pDev);
    }

    if (tex) IDirect3DTexture8_Release(tex);

    readback_tile(tx, ty);
    /* Left 48x48 sprite centered at (52, 100): yellow core +-12, red border 12..24, bg >24 */
    pl_c = tile_px(52, 100);
    pl_e = tile_px(70, 100);
    pl_o = tile_px(84, 100);
    /* Right 32x32 scaled sprite centered at (148, 100): yellow core +-8, red border 8..16, bg >16 */
    pr_c = tile_px(148, 100);
    pr_e = tile_px(160, 100);
    pr_o = tile_px(174, 100);

    ok_l = rgb_near(pl_c, 255, 240, 20, RGB_TOL) &&
           rgb_near(pl_e, 240,  32, 32, RGB_TOL) &&
           rgb_near(pl_o,  16,  20, 32, RGB_TOL);
    ok_r = rgb_near(pr_c, 255, 240, 20, RGB_TOL) &&
           rgb_near(pr_e, 240,  32, 32, RGB_TOL) &&
           rgb_near(pr_o,  16,  20, 32, RGB_TOL);
    tr->passed = ok_l && ok_r;

    scpy(tr->footer, "L=", sizeof(tr->footer));
    scat_rgb(tr->footer, pl_c, sizeof(tr->footer));
    scat(tr->footer, "/", sizeof(tr->footer));
    scat_rgb(tr->footer, pl_e, sizeof(tr->footer));
    scat(tr->footer, " R=", sizeof(tr->footer));
    scat_rgb(tr->footer, pr_c, sizeof(tr->footer));

    scpy(tr->log_line, "L(48px) c=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, pl_c, sizeof(tr->log_line));
    scat(tr->log_line, " e=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, pl_e, sizeof(tr->log_line));
    scat(tr->log_line, " o=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, pl_o, sizeof(tr->log_line));
    scat(tr->log_line, " R(32px) c=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, pr_c, sizeof(tr->log_line));
    scat(tr->log_line, " e=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, pr_e, sizeof(tr->log_line));
    scat(tr->log_line, " o=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, pr_o, sizeof(tr->log_line));
}

/* ============================================================================
 * T6: DX8 Fixed-Function Combiners (MULTIPLYADD, LERP, D3DTA_TEMP) (Tile 5)
 * ============================================================================ */
static void run_test_6_combiners(int idx) {
    int tx, ty, x, y;
    IDirect3DTexture8 *tex_red = NULL;
    D3DLOCKED_RECT lr;
    uint32_t p_mad, p_lrp;
    int ok_mad, ok_lrp;
    test_result_t *tr = &g_tests[idx];

    scpy(tr->title, "T6: MADD+LERP+TEMP", sizeof(tr->title));
    tile_origin(idx, &tx, &ty);
    reset_tile_state(tx, ty, TILE_W, TILE_H);
    clear_tile(tx, ty, D3DCOLOR_XRGB(18, 22, 32), 1.0f);

    /* Solid RED 4x4 texture for LERP ARG1 */
    if (SUCCEEDED(IDirect3DDevice8_CreateTexture(g_pDev, 4, 4, 1, 0,
                                                 D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex_red)) && tex_red) {
        if (SUCCEEDED(IDirect3DTexture8_LockRect(tex_red, 0, &lr, NULL, 0)) && lr.pBits) {
            for (y = 0; y < 4; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
                for (x = 0; x < 4; x++) row[x] = D3DCOLOR_ARGB(255, 255, 0, 0);
            }
            IDirect3DTexture8_UnlockRect(tex_red, 0);
        }
    }

    if (tex_red && SUCCEEDED(IDirect3DDevice8_BeginScene(g_pDev))) {
        tlv_t q[4];
        IDirect3DDevice8_SetVertexShader(g_pDev, FVF_TLVC);

        /* Left half: Stage 0 writes TFACTOR (0x40,0xC0,0x20) into D3DTA_TEMP;
         * Stage 1 computes MULTIPLYADD = TEMP + DIFFUSE(0x80,0x40,0x80) * TFACTOR.a(0x80~0.5)
         * Result = (64+64, 192+32, 32+64) = (128, 224, 96) = 0x80E060 */
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_TEXTUREFACTOR,
                                        D3DCOLOR_ARGB(0x80, 0x40, 0xC0, 0x20));
        IDirect3DDevice8_SetTexture(g_pDev, 0, NULL);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLORARG1, D3DTA_TFACTOR);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_ALPHAARG1, D3DTA_TFACTOR);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_RESULTARG, D3DTA_TEMP);

        IDirect3DDevice8_SetTexture(g_pDev, 1, NULL);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 1, D3DTSS_COLOROP, D3DTOP_MULTIPLYADD);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 1, D3DTSS_COLORARG0, D3DTA_TEMP);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 1, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 1, D3DTSS_COLORARG2,
                                              D3DTA_TFACTOR | D3DTA_ALPHAREPLICATE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 1, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 1, D3DTSS_RESULTARG, D3DTA_CURRENT);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 2, D3DTSS_COLOROP, D3DTOP_DISABLE);

        draw_quad_tlvc((float)(tx + 12), (float)(ty + 30), (float)(tx + 94), (float)(ty + 170),
                       0.5f, D3DCOLOR_ARGB(0xFF, 0x80, 0x40, 0x80));

        /* Right half: D3DTOP_LERP: ARG0=0.25 (TFACTOR 0x40), ARG1=RED (TEX), ARG2=BLUE (DIFFUSE)
         * Result = 0.25*(255,0,0) + 0.75*(0,0,255) = (64, 0, 191) = 0x4000BF */
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_TEXTUREFACTOR,
                                        D3DCOLOR_ARGB(0x40, 0x40, 0x40, 0x40));
        IDirect3DDevice8_SetTexture(g_pDev, 0, (IDirect3DBaseTexture8 *)tex_red);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_RESULTARG, D3DTA_CURRENT);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLOROP, D3DTOP_LERP);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLORARG0, D3DTA_TFACTOR);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);

        IDirect3DDevice8_SetVertexShader(g_pDev, FVF_TLV);
        q[0].x = (float)(tx + 106); q[0].y = (float)(ty + 30);  q[0].z = 0.5f; q[0].rhw = 1.0f; q[0].color = D3DCOLOR_XRGB(0, 0, 255); q[0].u = 0.0f; q[0].v = 0.0f;
        q[1].x = (float)(tx + 188); q[1].y = (float)(ty + 30);  q[1].z = 0.5f; q[1].rhw = 1.0f; q[1].color = D3DCOLOR_XRGB(0, 0, 255); q[1].u = 1.0f; q[1].v = 0.0f;
        q[2].x = (float)(tx + 106); q[2].y = (float)(ty + 170); q[2].z = 0.5f; q[2].rhw = 1.0f; q[2].color = D3DCOLOR_XRGB(0, 0, 255); q[2].u = 0.0f; q[2].v = 1.0f;
        q[3].x = (float)(tx + 188); q[3].y = (float)(ty + 170); q[3].z = 0.5f; q[3].rhw = 1.0f; q[3].color = D3DCOLOR_XRGB(0, 0, 255); q[3].u = 1.0f; q[3].v = 1.0f;
        IDirect3DDevice8_DrawPrimitiveUP(g_pDev, D3DPT_TRIANGLESTRIP, 2, q, sizeof(tlv_t));

        IDirect3DDevice8_EndScene(g_pDev);
    }

    if (tex_red) IDirect3DTexture8_Release(tex_red);

    readback_tile(tx, ty);
    p_mad = tile_px(53, 100);
    p_lrp = tile_px(147, 100);

    ok_mad = rgb_near(p_mad, 0x80, 0xE0, 0x60, RGB_TOL);
    ok_lrp = rgb_near(p_lrp, 0x40, 0x00, 0xBF, RGB_TOL);
    tr->passed = ok_mad && ok_lrp;

    scpy(tr->footer, "M=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_mad, sizeof(tr->footer));
    scat(tr->footer, " L=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_lrp, sizeof(tr->footer));

    scpy(tr->log_line, "MADD+TEMP=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_mad, sizeof(tr->log_line));
    scat(tr->log_line, "(exp 80E060) LERP=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_lrp, sizeof(tr->log_line));
    scat(tr->log_line, "(exp 4000BF)", sizeof(tr->log_line));
}

/* ============================================================================
 * T7: Indexed Matrix Palette Skinning (UBYTE4 + NORMALIZENORMALS) (Tile 6)
 * ============================================================================ */
static void run_test_7_palette_skinning(int idx) {
    int tx, ty;
    D3DMATRIX m0, m2, m5;
    skin_v_t v[4];
    DWORD idx_2_5;
    uint32_t p_hit, p_orig, p_m0, p_m2, p_m5;
    int ok_hit, ok_bg;
    test_result_t *tr = &g_tests[idx];

    scpy(tr->title, "T7: Matrix Palette", sizeof(tr->title));
    tile_origin(idx, &tx, &ty);
    reset_tile_state(tx, ty, TILE_W, TILE_H);
    clear_tile(tx, ty, D3DCOLOR_XRGB(18, 22, 34), 1.0f);

    /* M0 = translate left-down (-0.6, -0.4) -> trap!
     * M2 = translate right     (+0.6,  0.0)
     * M5 = scale 1.5 + up      ( 0.0, +0.6)
     * 50/50 blend of M2 and M5 on [-0.2..+0.2]^2 -> [+0.05..+0.55] x [+0.05..+0.55]
     * Tile pixels: lx in [105..155], ly in [45..95], center (130, 70)! */
    mat_translate(&m0, -0.60f, -0.40f, 0.0f);
    mat_translate(&m2,  0.60f,  0.00f, 0.0f);
    mat_scale_trans(&m5, 1.50f, 1.50f, 1.0f, 0.0f, 0.60f, 0.0f);

    idx_2_5 = (2u) | (5u << 8) | (0u << 16) | (0u << 24);

    v[0].x = -0.20f; v[0].y =  0.20f; v[0].z = 0.5f; v[0].weight0 = 0.5f; v[0].indices = idx_2_5; v[0].color = D3DCOLOR_XRGB(40, 230, 255);
    v[1].x =  0.20f; v[1].y =  0.20f; v[1].z = 0.5f; v[1].weight0 = 0.5f; v[1].indices = idx_2_5; v[1].color = D3DCOLOR_XRGB(40, 230, 255);
    v[2].x = -0.20f; v[2].y = -0.20f; v[2].z = 0.5f; v[2].weight0 = 0.5f; v[2].indices = idx_2_5; v[2].color = D3DCOLOR_XRGB(40, 230, 255);
    v[3].x =  0.20f; v[3].y = -0.20f; v[3].z = 0.5f; v[3].weight0 = 0.5f; v[3].indices = idx_2_5; v[3].color = D3DCOLOR_XRGB(40, 230, 255);

    if (SUCCEEDED(IDirect3DDevice8_BeginScene(g_pDev))) {
        IDirect3DDevice8_SetTransform(g_pDev, D3DTS_WORLDMATRIX(0), &m0);
        IDirect3DDevice8_SetTransform(g_pDev, D3DTS_WORLDMATRIX(2), &m2);
        IDirect3DDevice8_SetTransform(g_pDev, D3DTS_WORLDMATRIX(5), &m5);

        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_INDEXEDVERTEXBLENDENABLE, TRUE);
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_VERTEXBLEND, D3DVBF_1WEIGHTS);
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_NORMALIZENORMALS, TRUE);
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_LIGHTING, FALSE);

        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);

        IDirect3DDevice8_SetVertexShader(g_pDev, FVF_SKIN);
        IDirect3DDevice8_DrawPrimitiveUP(g_pDev, D3DPT_TRIANGLESTRIP, 2, v, sizeof(skin_v_t));

        IDirect3DDevice8_EndScene(g_pDev);
    }

    readback_tile(tx, ty);
    p_hit  = tile_px(130, 70);  /* midpoint of M2 and M5 */
    p_orig = tile_px(100, 100); /* origin */
    p_m0   = tile_px(40, 140);  /* M0 trap */
    p_m2   = tile_px(165, 100); /* pure M2 */
    p_m5   = tile_px(100, 35);  /* pure M5 */

    ok_hit = rgb_near(p_hit, 40, 230, 255, RGB_TOL);
    ok_bg  = rgb_near(p_orig, 18, 22, 34, RGB_TOL) &&
             rgb_near(p_m0,   18, 22, 34, RGB_TOL) &&
             rgb_near(p_m2,   18, 22, 34, RGB_TOL) &&
             rgb_near(p_m5,   18, 22, 34, RGB_TOL);
    tr->passed = ok_hit && ok_bg;

    scpy(tr->footer, "H=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_hit, sizeof(tr->footer));
    scat(tr->footer, " O=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_orig, sizeof(tr->footer));
    scat(tr->footer, " M0=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_m0, sizeof(tr->footer));

    scpy(tr->log_line, "mid(130,70)=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_hit, sizeof(tr->log_line));
    scat(tr->log_line, "(exp 28E6FF) orig=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_orig, sizeof(tr->log_line));
    scat(tr->log_line, " M0=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_m0, sizeof(tr->log_line));
    scat(tr->log_line, " M2=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_m2, sizeof(tr->log_line));
    scat(tr->log_line, " M5=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_m5, sizeof(tr->log_line));
}

/* ============================================================================
 * T8: 16x Anisotropic Filtering (D3DTEXF_ANISOTROPIC + MAXANISO=16) (Tile 7)
 * ============================================================================ */
static void run_test_8_aniso16(int idx) {
    int tx, ty, x, y;
    IDirect3DTexture8 *tex = NULL;
    DWORD levels, lvl, w, h;
    D3DLOCKED_RECT lr;
    D3DMATRIX view, proj;
    xyzt_t floor_v[4];
    uint32_t p_sky, p_near_hi = 0, p_far_hi = 0;
    int near_min = 255, near_max = 0, far_min = 255, far_max = 0;
    int ok_sky, ok_near, ok_far;
    test_result_t *tr = &g_tests[idx];

    scpy(tr->title, "T8: 16x Anisotropic", sizeof(tr->title));
    tile_origin(idx, &tx, &ty);
    reset_tile_state(tx, ty, TILE_W, TILE_H);
    clear_tile(tx, ty, D3DCOLOR_XRGB(24, 36, 64), 1.0f);

    /* Create 64x64 full mip chain (7 levels) checkerboard with box-filtered mips */
    if (SUCCEEDED(IDirect3DDevice8_CreateTexture(g_pDev, 64, 64, 0, 0,
                                                 D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex)) && tex) {
        levels = IDirect3DTexture8_GetLevelCount(tex);
        for (y = 0; y < 64; y++) {
            for (x = 0; x < 64; x++) {
                int chk = ((x >> 3) ^ (y >> 3)) & 1;
                g_mip_prev[y * 64 + x] = chk ? D3DCOLOR_ARGB(255, 245, 245, 250)
                                             : D3DCOLOR_ARGB(255,  20,  28,  44);
            }
        }
        w = 64; h = 64;
        for (lvl = 0; lvl < levels; lvl++) {
            if (SUCCEEDED(IDirect3DTexture8_LockRect(tex, lvl, &lr, NULL, 0)) && lr.pBits) {
                for (y = 0; y < (int)h; y++) {
                    uint32_t *dst = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
                    for (x = 0; x < (int)w; x++) {
                        dst[x] = g_mip_prev[y * (int)w + x];
                    }
                }
                IDirect3DTexture8_UnlockRect(tex, lvl);
            }
            if (w > 1u || h > 1u) {
                DWORD nw = (w > 1u) ? (w >> 1) : 1u;
                DWORD nh = (h > 1u) ? (h >> 1) : 1u;
                for (y = 0; y < (int)nh; y++) {
                    int y0 = (y * 2 < (int)h) ? y * 2 : (int)h - 1;
                    int y1 = (y0 + 1 < (int)h) ? y0 + 1 : y0;
                    for (x = 0; x < (int)nw; x++) {
                        int x0 = (x * 2 < (int)w) ? x * 2 : (int)w - 1;
                        int x1 = (x0 + 1 < (int)w) ? x0 + 1 : x0;
                        uint32_t c00 = g_mip_prev[y0 * (int)w + x0];
                        uint32_t c10 = g_mip_prev[y0 * (int)w + x1];
                        uint32_t c01 = g_mip_prev[y1 * (int)w + x0];
                        uint32_t c11 = g_mip_prev[y1 * (int)w + x1];
                        uint32_t r = (((c00 >> 16) & 0xFFu) + ((c10 >> 16) & 0xFFu) +
                                      ((c01 >> 16) & 0xFFu) + ((c11 >> 16) & 0xFFu)) >> 2;
                        uint32_t g = (((c00 >>  8) & 0xFFu) + ((c10 >>  8) & 0xFFu) +
                                      ((c01 >>  8) & 0xFFu) + ((c11 >>  8) & 0xFFu)) >> 2;
                        uint32_t b = ((c00 & 0xFFu) + (c10 & 0xFFu) +
                                      (c01 & 0xFFu) + (c11 & 0xFFu)) >> 2;
                        g_mip_curr[y * (int)nw + x] = D3DCOLOR_ARGB(255, r, g, b);
                    }
                }
                mcpy(g_mip_prev, g_mip_curr, nw * nh * sizeof(uint32_t));
                w = nw; h = nh;
            }
        }
    }

    mat_lookat_lh(&view, 0.0f, 1.0f, 0.0f, 0.0f, 0.2f, 6.0f, 0.0f, 1.0f, 0.0f);
    mat_persp_lh(&proj, 1.7320508f, 1.0f, 0.2f, 50.0f);

    floor_v[0].x = -24.0f; floor_v[0].y = 0.0f; floor_v[0].z = 28.0f; floor_v[0].u =  0.0f; floor_v[0].v = 14.0f;
    floor_v[1].x =  24.0f; floor_v[1].y = 0.0f; floor_v[1].z = 28.0f; floor_v[1].u = 24.0f; floor_v[1].v = 14.0f;
    floor_v[2].x = -24.0f; floor_v[2].y = 0.0f; floor_v[2].z =  0.6f; floor_v[2].u =  0.0f; floor_v[2].v =  0.0f;
    floor_v[3].x =  24.0f; floor_v[3].y = 0.0f; floor_v[3].z =  0.6f; floor_v[3].u = 24.0f; floor_v[3].v =  0.0f;

    if (tex && SUCCEEDED(IDirect3DDevice8_BeginScene(g_pDev))) {
        IDirect3DDevice8_SetTransform(g_pDev, D3DTS_VIEW, &view);
        IDirect3DDevice8_SetTransform(g_pDev, D3DTS_PROJECTION, &proj);
        IDirect3DDevice8_SetTexture(g_pDev, 0, (IDirect3DBaseTexture8 *)tex);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_MINFILTER, D3DTEXF_ANISOTROPIC);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_MAGFILTER, D3DTEXF_LINEAR);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_MIPFILTER, D3DTEXF_LINEAR);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_MAXANISOTROPY, 16u);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_ADDRESSU, D3DTADDRESS_WRAP);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_ADDRESSV, D3DTADDRESS_WRAP);
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_ZENABLE, D3DZB_TRUE);

        IDirect3DDevice8_SetVertexShader(g_pDev, FVF_XYZT);
        IDirect3DDevice8_DrawPrimitiveUP(g_pDev, D3DPT_TRIANGLESTRIP, 2, floor_v, sizeof(xyzt_t));
        IDirect3DDevice8_EndScene(g_pDev);
    }

    if (tex) IDirect3DTexture8_Release(tex);

    readback_tile(tx, ty);
    p_sky = tile_px(100, 40);
    for (x = 16; x <= 184; x++) {
        uint32_t pn = tile_px(x, 152);
        uint32_t pf = tile_px(x, 96);
        int ln = px_luma(pn);
        int lf = px_luma(pf);
        if (ln < near_min) near_min = ln;
        if (ln > near_max) { near_max = ln; p_near_hi = pn; }
        if (lf < far_min)  far_min = lf;
        if (lf > far_max)  { far_max = lf; p_far_hi = pf; }
    }

    ok_sky  = rgb_near(p_sky, 24, 36, 64, RGB_TOL);
    ok_near = (near_max >= 180) && (near_min <= 70) && ((near_max - near_min) >= 120);
    ok_far  = !rgb_near(p_far_hi, 24, 36, 64, RGB_TOL) && ((far_max - far_min) >= 40);
    tr->passed = ok_sky && ok_near && ok_far;

    scpy(tr->footer, "N=", sizeof(tr->footer));
    scat_u32(tr->footer, (uint32_t)near_min, sizeof(tr->footer));
    scat(tr->footer, "..", sizeof(tr->footer));
    scat_u32(tr->footer, (uint32_t)near_max, sizeof(tr->footer));
    scat(tr->footer, " F=", sizeof(tr->footer));
    scat_u32(tr->footer, (uint32_t)far_min, sizeof(tr->footer));
    scat(tr->footer, "..", sizeof(tr->footer));
    scat_u32(tr->footer, (uint32_t)far_max, sizeof(tr->footer));

    scpy(tr->log_line, "sky=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_sky, sizeof(tr->log_line));
    scat(tr->log_line, " nearLuma=", sizeof(tr->log_line));
    scat_u32(tr->log_line, (uint32_t)near_min, sizeof(tr->log_line));
    scat(tr->log_line, "..", sizeof(tr->log_line));
    scat_u32(tr->log_line, (uint32_t)near_max, sizeof(tr->log_line));
    scat(tr->log_line, " farLuma=", sizeof(tr->log_line));
    scat_u32(tr->log_line, (uint32_t)far_min, sizeof(tr->log_line));
    scat(tr->log_line, "..", sizeof(tr->log_line));
    scat_u32(tr->log_line, (uint32_t)far_max, sizeof(tr->log_line));
    scat(tr->log_line, " hi=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_near_hi, sizeof(tr->log_line));
    scat(tr->log_line, "/", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_far_hi, sizeof(tr->log_line));
}

/* ============================================================================
 * T9: 3D Volume Texture (CreateVolumeTexture + LockBox + ADDRESSW) (Tile 8)
 * ============================================================================ */
static void run_test_9_volume_tex(int idx) {
    int tx, ty, x, y, z;
    IDirect3DVolumeTexture8 *vol = NULL;
    D3DLOCKED_BOX lb;
    HRESULT hr_vol;
    uint32_t p_r, p_g, p_b;
    int ok_r, ok_g, ok_b;
    test_result_t *tr = &g_tests[idx];

    scpy(tr->title, "T9: 3D Volume Tex", sizeof(tr->title));
    tile_origin(idx, &tx, &ty);
    reset_tile_state(tx, ty, TILE_W, TILE_H);
    clear_tile(tx, ty, D3DCOLOR_XRGB(18, 22, 32), 1.0f);

    hr_vol = IDirect3DDevice8_CreateVolumeTexture(g_pDev, 16, 16, 8, 1, 0,
                                                  D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &vol);
    if (SUCCEEDED(hr_vol) && vol) {
        if (SUCCEEDED(IDirect3DVolumeTexture8_LockBox(vol, 0, &lb, NULL, 0)) && lb.pBits) {
            for (z = 0; z < 8; z++) {
                DWORD slice_col;
                if (z <= 1)      slice_col = D3DCOLOR_ARGB(255, 240,  32,  32); /* RED */
                else if (z <= 4) slice_col = D3DCOLOR_ARGB(255,  32, 232,  48); /* GREEN */
                else             slice_col = D3DCOLOR_ARGB(255,  36, 112, 250); /* BLUE */
                for (y = 0; y < 16; y++) {
                    uint32_t *row = (uint32_t *)((uint8_t *)lb.pBits + z * lb.SlicePitch + y * lb.RowPitch);
                    for (x = 0; x < 16; x++) row[x] = slice_col;
                }
            }
            IDirect3DVolumeTexture8_UnlockBox(vol, 0);
        }

        if (SUCCEEDED(IDirect3DDevice8_BeginScene(g_pDev))) {
            static const float ws[3] = { 0.10f, 0.50f, 0.90f };
            static const int xs0[3] = { 12, 73, 134 };
            static const int xs1[3] = { 66, 127, 188 };
            int b;

            IDirect3DDevice8_SetTexture(g_pDev, 0, (IDirect3DBaseTexture8 *)vol);
            IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
            IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
            IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
            IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
            IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_ADDRESSW, D3DTADDRESS_CLAMP);
            IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_MINFILTER, D3DTEXF_POINT);
            IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_MAGFILTER, D3DTEXF_POINT);
            IDirect3DDevice8_SetVertexShader(g_pDev, FVF_TLV3D);

            for (b = 0; b < 3; b++) {
                tlv3d_t q[4];
                float x0 = (float)(tx + xs0[b]);
                float x1 = (float)(tx + xs1[b]);
                float y0 = (float)(ty + 30);
                float y1 = (float)(ty + 170);
                q[0].x = x0; q[0].y = y0; q[0].z = 0.5f; q[0].rhw = 1.0f; q[0].color = 0xFFFFFFFFu; q[0].u = 0.2f; q[0].v = 0.2f; q[0].w = ws[b];
                q[1].x = x1; q[1].y = y0; q[1].z = 0.5f; q[1].rhw = 1.0f; q[1].color = 0xFFFFFFFFu; q[1].u = 0.8f; q[1].v = 0.2f; q[1].w = ws[b];
                q[2].x = x0; q[2].y = y1; q[2].z = 0.5f; q[2].rhw = 1.0f; q[2].color = 0xFFFFFFFFu; q[2].u = 0.2f; q[2].v = 0.8f; q[2].w = ws[b];
                q[3].x = x1; q[3].y = y1; q[3].z = 0.5f; q[3].rhw = 1.0f; q[3].color = 0xFFFFFFFFu; q[3].u = 0.8f; q[3].v = 0.8f; q[3].w = ws[b];
                IDirect3DDevice8_DrawPrimitiveUP(g_pDev, D3DPT_TRIANGLESTRIP, 2, q, sizeof(tlv3d_t));
            }
            IDirect3DDevice8_EndScene(g_pDev);
        }
        IDirect3DVolumeTexture8_Release(vol);
    }

    readback_tile(tx, ty);
    p_r = tile_px(39, 100);
    p_g = tile_px(100, 100);
    p_b = tile_px(161, 100);

    ok_r = rgb_near(p_r, 240,  32,  32, RGB_TOL);
    ok_g = rgb_near(p_g,  32, 232,  48, RGB_TOL);
    ok_b = rgb_near(p_b,  36, 112, 250, RGB_TOL);
    tr->passed = SUCCEEDED(hr_vol) && ok_r && ok_g && ok_b;

    scpy(tr->footer, "R=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_r, sizeof(tr->footer));
    scat(tr->footer, " G=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_g, sizeof(tr->footer));
    scat(tr->footer, " B=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_b, sizeof(tr->footer));

    scpy(tr->log_line, "hr=", sizeof(tr->log_line));
    scat_hr(tr->log_line, hr_vol, sizeof(tr->log_line));
    scat(tr->log_line, " w=0.1:", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_r, sizeof(tr->log_line));
    scat(tr->log_line, " w=0.5:", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_g, sizeof(tr->log_line));
    scat(tr->log_line, " w=0.9:", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_b, sizeof(tr->log_line));
}

/* ============================================================================
 * T10: Programmable vs_1_1 Vertex Shader (m4x4, dp3, mad, lit, a0.x) (Tile 9)
 * ============================================================================ */
static void run_test_10_vs11(int idx) {
    static const DWORD decl_vs11[] = {
        D3DVSD_STREAM(0),
        D3DVSD_REG(0, D3DVSDT_FLOAT3), /* v0 = position */
        D3DVSD_REG(1, D3DVSDT_FLOAT1), /* v1 = palette index (0, 1, 2) */
        D3DVSD_REG(2, D3DVSDT_FLOAT3), /* v2 = normal */
        D3DVSD_REG(3, D3DVSDT_FLOAT2), /* v3 = texcoord */
        D3DVSD_END()
    };

    /* Hand-encoded vs_1_1 (0xFFFE0101) binary token stream:
     *   m4x4 oPos, v0, c0         ; clip pos (oPos.z = 0.25, oPos.w = 1.0 -> tests D3D->GL Z remap!)
     *   mov  a0.x, v1.x           ; relative address index
     *   mov  r0,   c[a0.x + 10]   ; load palette color (c10=RED, c11=GREEN, c12=CYAN)
     *   dp3  r2.x, v2, c4         ; N.L = 0.60
     *   mov  r2.yzw, c5           ; r2.y=0, r2.z=0, r2.w=16
     *   lit  r1,   r2             ; r1.y = max(0, N.L) = 0.60
     *   mad  r1.y, r1.y, c6.x, c6.y ; r1.y = 0.60 * 1.0 + 0.20 = 0.80
     *   mul  oD0,  r0, r1.y       ; lit palette color
     *   mov  oT0,  v3             ; pass UV = (0.75, 0.5) to sample white half of texture
     */
    static const DWORD vs_t10[] = {
        D3DVS_VERSION(1, 1),        /* 0xFFFE0101 */

        /* m4x4 oPos, v0, c0 */
        D3DSIO_M4x4,                /* 0x00000014 */
        0xC00F0000u,                /* dst: oPos.xyzw */
        0x90E40000u,                /* src0: v0.xyzw */
        0xA0E40000u,                /* src1: c0.xyzw */

        /* mov a0.x, v1.x */
        D3DSIO_MOV,                 /* 0x00000001 */
        0xB0010000u,                /* dst: a0.x */
        0x90000001u,                /* src0: v1.xxxx */

        /* mov r0, c[a0.x + 10] */
        D3DSIO_MOV,                 /* 0x00000001 */
        0x800F0000u,                /* dst: r0.xyzw */
        0xA0E4200Au,                /* src0: c[a0.x + 10].xyzw (D3DVS_ADDRMODE_RELATIVE = 0x2000) */

        /* dp3 r2.x, v2, c4 */
        D3DSIO_DP3,                 /* 0x00000008 */
        0x80010002u,                /* dst: r2.x */
        0x90E40002u,                /* src0: v2.xyzw */
        0xA0E40004u,                /* src1: c4.xyzw */

        /* mov r2.yzw, c5 */
        D3DSIO_MOV,                 /* 0x00000001 */
        0x800E0002u,                /* dst: r2.yzw */
        0xA0E40005u,                /* src0: c5.xyzw */

        /* lit r1, r2 */
        D3DSIO_LIT,                 /* 0x00000010 */
        0x800F0001u,                /* dst: r1.xyzw */
        0x80E40002u,                /* src0: r2.xyzw */

        /* mad r1.y, r1.y, c6.x, c6.y */
        D3DSIO_MAD,                 /* 0x00000004 */
        0x80020001u,                /* dst: r1.y */
        0x80550001u,                /* src0: r1.yyyy */
        0xA0000006u,                /* src1: c6.xxxx */
        0xA0550006u,                /* src2: c6.yyyy */

        /* mul oD0, r0, r1.y */
        D3DSIO_MUL,                 /* 0x00000005 */
        0xD00F0000u,                /* dst: oD0.xyzw */
        0x80E40000u,                /* src0: r0.xyzw */
        0x80550001u,                /* src1: r1.yyyy */

        /* mov oT0, v3 */
        D3DSIO_MOV,                 /* 0x00000001 */
        0xE00F0000u,                /* dst: oT0.xyzw */
        0x90E40003u,                /* src0: v3.xyzw */

        D3DVS_END()                 /* 0x0000FFFF */
    };

    int tx, ty, x, y;
    DWORD hVS = 0;
    HRESULT hr_vs;
    IDirect3DTexture8 *tex = NULL;
    IDirect3DVertexBuffer8 *vb = NULL;
    D3DLOCKED_RECT lr;
    BYTE *pData = NULL;
    uint32_t p0, p1, p2;
    int ok0, ok1, ok2;
    test_result_t *tr = &g_tests[idx];

    scpy(tr->title, "T10: vs_1_1 Shader", sizeof(tr->title));
    tile_origin(idx, &tx, &ty);
    reset_tile_state(tx, ty, TILE_W, TILE_H);
    /* Clear Z = 0.50f; shader outputs oPos.z = 0.25f -> passes LESSEQUAL only if D3D->GL Z remap works! */
    clear_tile(tx, ty, D3DCOLOR_XRGB(18, 22, 32), 0.50f);

    /* 4x4 texture: left half BLACK (x<2), right half WHITE (x>=2).
     * Vertices pass u=0.75 -> samples WHITE only if oT0 is correctly emitted! */
    if (SUCCEEDED(IDirect3DDevice8_CreateTexture(g_pDev, 4, 4, 1, 0,
                                                 D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex)) && tex) {
        if (SUCCEEDED(IDirect3DTexture8_LockRect(tex, 0, &lr, NULL, 0)) && lr.pBits) {
            for (y = 0; y < 4; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
                for (x = 0; x < 4; x++) {
                    row[x] = (x < 2) ? D3DCOLOR_ARGB(255, 0, 0, 0) : D3DCOLOR_ARGB(255, 255, 255, 255);
                }
            }
            IDirect3DTexture8_UnlockRect(tex, 0);
        }
    }

    hr_vs = IDirect3DDevice8_CreateVertexShader(g_pDev, decl_vs11, vs_t10, &hVS, 0);
    IDirect3DDevice8_CreateVertexBuffer(g_pDev, 18 * sizeof(vs11_v_t), D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &vb);

    if (vb && SUCCEEDED(IDirect3DVertexBuffer8_Lock(vb, 0, 0, &pData, 0)) && pData) {
        static const float bx0[3] = { -0.88f, -0.27f,  0.34f };
        static const float bx1[3] = { -0.34f,  0.27f,  0.88f };
        vs11_v_t *v = (vs11_v_t *)pData;
        int b;
        for (b = 0; b < 3; b++) {
            float l = bx0[b], r = bx1[b], top = 0.70f, bot = -0.70f;
            float fid = (float)b;
            vs11_v_t *p = &v[b * 6];
            /* Tri 1: TL, TR, BR */
            p[0].x = l; p[0].y = top; p[0].z = 0.5f; p[0].idx = fid; p[0].nx = 0; p[0].ny = 0; p[0].nz = 1; p[0].u = 0.75f; p[0].v = 0.5f;
            p[1].x = r; p[1].y = top; p[1].z = 0.5f; p[1].idx = fid; p[1].nx = 0; p[1].ny = 0; p[1].nz = 1; p[1].u = 0.75f; p[1].v = 0.5f;
            p[2].x = r; p[2].y = bot; p[2].z = 0.5f; p[2].idx = fid; p[2].nx = 0; p[2].ny = 0; p[2].nz = 1; p[2].u = 0.75f; p[2].v = 0.5f;
            /* Tri 2: TL, BR, BL */
            p[3] = p[0];
            p[4] = p[2];
            p[5].x = l; p[5].y = bot; p[5].z = 0.5f; p[5].idx = fid; p[5].nx = 0; p[5].ny = 0; p[5].nz = 1; p[5].u = 0.75f; p[5].v = 0.5f;
        }
        IDirect3DVertexBuffer8_Unlock(vb);
    }

    if (SUCCEEDED(hr_vs) && hVS && tex && vb && SUCCEEDED(IDirect3DDevice8_BeginScene(g_pDev))) {
        static const float c_wvp[16] = {
            1.0f, 0.0f, 0.0f, 0.0f, /* c0 */
            0.0f, 1.0f, 0.0f, 0.0f, /* c1 */
            0.0f, 0.0f, 0.5f, 0.0f, /* c2: z = 0.5 * 0.5 = 0.25 */
            0.0f, 0.0f, 0.0f, 1.0f  /* c3 */
        };
        static const float c_light[4] = { 0.0f, 0.8f, 0.6f, 0.0f };  /* c4: N.L = 0.60 */
        static const float c_spec[4]  = { 0.0f, 0.0f, 0.0f, 16.0f }; /* c5 */
        static const float c_mad[4]   = { 1.0f, 0.20f, 0.0f, 1.0f }; /* c6: scale=1, bias=+0.20 -> 0.80 */
        static const float c_pal[12]  = {
            1.0f, 0.1f, 0.1f, 1.0f, /* c10: RED  * 0.8 = (204,  20,  20) */
            0.1f, 1.0f, 0.1f, 1.0f, /* c11: GRN  * 0.8 = ( 20, 204,  20) */
            0.1f, 0.9f, 1.0f, 1.0f  /* c12: CYAN * 0.8 = ( 20, 184, 204) */
        };

        IDirect3DDevice8_SetVertexShaderConstant(g_pDev, 0, c_wvp, 4);
        IDirect3DDevice8_SetVertexShaderConstant(g_pDev, 4, c_light, 1);
        IDirect3DDevice8_SetVertexShaderConstant(g_pDev, 5, c_spec, 1);
        IDirect3DDevice8_SetVertexShaderConstant(g_pDev, 6, c_mad, 1);
        IDirect3DDevice8_SetVertexShaderConstant(g_pDev, 10, c_pal, 3);

        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_ZENABLE, D3DZB_TRUE);
        IDirect3DDevice8_SetRenderState(g_pDev, D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
        IDirect3DDevice8_SetTexture(g_pDev, 0, (IDirect3DBaseTexture8 *)tex);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_MINFILTER, D3DTEXF_POINT);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_MAGFILTER, D3DTEXF_POINT);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);

        IDirect3DDevice8_SetStreamSource(g_pDev, 0, vb, sizeof(vs11_v_t));
        IDirect3DDevice8_SetVertexShader(g_pDev, hVS);
        IDirect3DDevice8_DrawPrimitive(g_pDev, D3DPT_TRIANGLELIST, 0, 6);
        IDirect3DDevice8_EndScene(g_pDev);
    }

    IDirect3DDevice8_SetVertexShader(g_pDev, FVF_TLVC);
    if (hVS) IDirect3DDevice8_DeleteVertexShader(g_pDev, hVS);
    if (vb)  IDirect3DVertexBuffer8_Release(vb);
    if (tex) IDirect3DTexture8_Release(tex);

    readback_tile(tx, ty);
    p0 = tile_px(39, 100);
    p1 = tile_px(100, 100);
    p2 = tile_px(161, 100);

    ok0 = rgb_near(p0, 204,  20,  20, RGB_TOL);
    ok1 = rgb_near(p1,  20, 204,  20, RGB_TOL);
    ok2 = rgb_near(p2,  20, 184, 204, RGB_TOL);
    tr->passed = SUCCEEDED(hr_vs) && ok0 && ok1 && ok2;

    scpy(tr->footer, "", sizeof(tr->footer));
    scat_rgb(tr->footer, p0, sizeof(tr->footer));
    scat(tr->footer, " ", sizeof(tr->footer));
    scat_rgb(tr->footer, p1, sizeof(tr->footer));
    scat(tr->footer, " ", sizeof(tr->footer));
    scat_rgb(tr->footer, p2, sizeof(tr->footer));

    scpy(tr->log_line, "hr=", sizeof(tr->log_line));
    scat_hr(tr->log_line, hr_vs, sizeof(tr->log_line));
    scat(tr->log_line, " c10=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p0, sizeof(tr->log_line));
    scat(tr->log_line, "(CC1414) c11=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p1, sizeof(tr->log_line));
    scat(tr->log_line, "(14CC14) c12=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p2, sizeof(tr->log_line));
    scat(tr->log_line, "(14B8CC)", sizeof(tr->log_line));
}

/* ============================================================================
 * T11: Programmable ps_1_1 Pixel Shader (tex, texkill, co-issue, lrp, cnd) (Tile 10)
 * ============================================================================ */
static void run_test_11_ps11(int idx) {
    /* Hand-encoded ps_1_1 (0xFFFF0101) binary token stream:
     *   tex t0                         ; sample stage 0
     *   texkill t1                     ; discard where t1.x < 0
     *   lrp r0.rgb, c0, t0, v0         ; c0*t0 + (1-c0)*v0
     * + mov r0.a, c0.a                 ; co-issued alpha load
     *   cnd_x2_sat r0, r0.a, r0, c1    ; (r0.a > 0.5 ? r0 : c1) * 2 clamped [0,1]
     */
    static const DWORD ps_t11[] = {
        D3DPS_VERSION(1, 1),            /* 0xFFFF0101 */

        /* tex t0 */
        D3DSIO_TEX,                     /* 0x00000042 */
        0xB00F0000u,                    /* dst: t0.xyzw */

        /* texkill t1 */
        D3DSIO_TEXKILL,                 /* 0x00000041 */
        0xB00F0001u,                    /* dst: t1.xyzw */

        /* lrp r0.rgb, c0, t0, v0 */
        D3DSIO_LRP,                     /* 0x00000012 */
        0x80070000u,                    /* dst: r0.rgb */
        0xA0E40000u,                    /* src0: c0.xyzw */
        0xB0E40000u,                    /* src1: t0.xyzw */
        0x90E40000u,                    /* src2: v0.xyzw */

        /* + mov r0.a, c0.a */
        D3DSIO_MOV | D3DSI_COISSUE,     /* 0x40000001 */
        0x80080000u,                    /* dst: r0.a */
        0xA0FF0000u,                    /* src0: c0.aaaa */

        /* cnd_x2_sat r0, r0.a, r0, c1 */
        D3DSIO_CND,                     /* 0x00000050 */
        0x811F0000u,                    /* dst: r0.xyzw_x2_sat (shift=1<<24, sat=1<<20) */
        0x80FF0000u,                    /* src0: r0.aaaa (mandatory in ps_1_1) */
        0x80E40000u,                    /* src1: r0.xyzw */
        0xA0E40001u,                    /* src2: c1.xyzw */

        D3DPS_END()                     /* 0x0000FFFF */
    };

    int tx, ty, x, y;
    DWORD hPS = 0;
    HRESULT hr_ps;
    IDirect3DTexture8 *tex = NULL;
    D3DLOCKED_RECT lr;
    uint32_t p_kill, p_lrp_l, p_lrp_r, p_c1;
    int ok_kill, ok_lrp, ok_c1;
    test_result_t *tr = &g_tests[idx];

    scpy(tr->title, "T11: ps_1_1 Shader", sizeof(tr->title));
    tile_origin(idx, &tx, &ty);
    reset_tile_state(tx, ty, TILE_W, TILE_H);
    clear_tile(tx, ty, D3DCOLOR_XRGB(20, 24, 40), 1.0f);

    /* Solid texture t0 = (0.60, 0.20, 0.10) = (153, 51, 26) */
    if (SUCCEEDED(IDirect3DDevice8_CreateTexture(g_pDev, 8, 8, 1, 0,
                                                 D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex)) && tex) {
        if (SUCCEEDED(IDirect3DTexture8_LockRect(tex, 0, &lr, NULL, 0)) && lr.pBits) {
            for (y = 0; y < 8; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
                for (x = 0; x < 8; x++) row[x] = D3DCOLOR_ARGB(255, 153, 51, 26);
            }
            IDirect3DTexture8_UnlockRect(tex, 0);
        }
    }

    hr_ps = IDirect3DDevice8_CreatePixelShader(g_pDev, ps_t11, &hPS);
    if (SUCCEEDED(hr_ps) && hPS && tex && SUCCEEDED(IDirect3DDevice8_BeginScene(g_pDev))) {
        static const float c0_hi[4] = { 0.50f, 0.50f, 0.50f, 0.75f }; /* r0.a=0.75 > 0.5 -> lrp*2 */
        static const float c0_lo[4] = { 0.50f, 0.50f, 0.50f, 0.25f }; /* r0.a=0.25 <= 0.5 -> c1*2_sat */
        static const float c1_col[4] = { 0.10f, 0.35f, 0.80f, 1.0f }; /* *2_sat = (51, 178, 255) */
        DWORD v0_col = D3DCOLOR_ARGB(255, 51, 102, 77); /* (0.20, 0.40, 0.30) */
        tlv_t11_t fan[6];
        tlv_t11_t strip[4];

        IDirect3DDevice8_SetTexture(g_pDev, 0, (IDirect3DBaseTexture8 *)tex);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_MINFILTER, D3DTEXF_POINT);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_MAGFILTER, D3DTEXF_POINT);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);

        IDirect3DDevice8_SetPixelShader(g_pDev, hPS);
        IDirect3DDevice8_SetPixelShaderConstant(g_pDev, 1, c1_col, 1);
        IDirect3DDevice8_SetVertexShader(g_pDev, FVF_TLV_T11);

        /* Draw 1: Left 4-triangle fan with diamond texkill cutout at (74, 100)
         * c0.a = 0.75 -> lrp = (0.40,0.30,0.20) -> _x2_sat = (0.80,0.60,0.40) = (204,153,102) */
        IDirect3DDevice8_SetPixelShaderConstant(g_pDev, 0, c0_hi, 1);
        fan[0].x = (float)(tx +  74); fan[0].y = (float)(ty + 100); fan[0].z = 0.5f; fan[0].rhw = 1.0f; fan[0].color = v0_col; fan[0].u0 = 0.5f; fan[0].v0 = 0.5f; fan[0].u1 = -1.0f; fan[0].v1 = 1.0f; fan[0].w1 = 1.0f;
        fan[1].x = (float)(tx +  12); fan[1].y = (float)(ty +  30); fan[1].z = 0.5f; fan[1].rhw = 1.0f; fan[1].color = v0_col; fan[1].u0 = 0.0f; fan[1].v0 = 0.0f; fan[1].u1 =  1.0f; fan[1].v1 = 1.0f; fan[1].w1 = 1.0f;
        fan[2].x = (float)(tx + 136); fan[2].y = (float)(ty +  30); fan[2].z = 0.5f; fan[2].rhw = 1.0f; fan[2].color = v0_col; fan[2].u0 = 1.0f; fan[2].v0 = 0.0f; fan[2].u1 =  1.0f; fan[2].v1 = 1.0f; fan[2].w1 = 1.0f;
        fan[3].x = (float)(tx + 136); fan[3].y = (float)(ty + 170); fan[3].z = 0.5f; fan[3].rhw = 1.0f; fan[3].color = v0_col; fan[3].u0 = 1.0f; fan[3].v0 = 1.0f; fan[3].u1 =  1.0f; fan[3].v1 = 1.0f; fan[3].w1 = 1.0f;
        fan[4].x = (float)(tx +  12); fan[4].y = (float)(ty + 170); fan[4].z = 0.5f; fan[4].rhw = 1.0f; fan[4].color = v0_col; fan[4].u0 = 0.0f; fan[4].v0 = 1.0f; fan[4].u1 =  1.0f; fan[4].v1 = 1.0f; fan[4].w1 = 1.0f;
        fan[5] = fan[1];
        IDirect3DDevice8_DrawPrimitiveUP(g_pDev, D3DPT_TRIANGLEFAN, 4, fan, sizeof(tlv_t11_t));

        /* Draw 2: Right strip with c0.a = 0.25 -> cnd picks c1 -> _x2_sat = (51, 178, 255) */
        IDirect3DDevice8_SetPixelShaderConstant(g_pDev, 0, c0_lo, 1);
        strip[0].x = (float)(tx + 144); strip[0].y = (float)(ty +  30); strip[0].z = 0.5f; strip[0].rhw = 1.0f; strip[0].color = v0_col; strip[0].u0 = 0.0f; strip[0].v0 = 0.0f; strip[0].u1 = 1.0f; strip[0].v1 = 1.0f; strip[0].w1 = 1.0f;
        strip[1].x = (float)(tx + 188); strip[1].y = (float)(ty +  30); strip[1].z = 0.5f; strip[1].rhw = 1.0f; strip[1].color = v0_col; strip[1].u0 = 1.0f; strip[1].v0 = 0.0f; strip[1].u1 = 1.0f; strip[1].v1 = 1.0f; strip[1].w1 = 1.0f;
        strip[2].x = (float)(tx + 144); strip[2].y = (float)(ty + 170); strip[2].z = 0.5f; strip[2].rhw = 1.0f; strip[2].color = v0_col; strip[2].u0 = 0.0f; strip[2].v0 = 1.0f; strip[2].u1 = 1.0f; strip[2].v1 = 1.0f; strip[2].w1 = 1.0f;
        strip[3].x = (float)(tx + 188); strip[3].y = (float)(ty + 170); strip[3].z = 0.5f; strip[3].rhw = 1.0f; strip[3].color = v0_col; strip[3].u0 = 1.0f; strip[3].v0 = 1.0f; strip[3].u1 = 1.0f; strip[3].v1 = 1.0f; strip[3].w1 = 1.0f;
        IDirect3DDevice8_DrawPrimitiveUP(g_pDev, D3DPT_TRIANGLESTRIP, 2, strip, sizeof(tlv_t11_t));

        IDirect3DDevice8_EndScene(g_pDev);
    }

    IDirect3DDevice8_SetPixelShader(g_pDev, 0);
    if (hPS) IDirect3DDevice8_DeletePixelShader(g_pDev, hPS);
    if (tex) IDirect3DTexture8_Release(tex);

    readback_tile(tx, ty);
    p_kill  = tile_px(74, 100);
    p_lrp_l = tile_px(28, 100);
    p_lrp_r = tile_px(120, 100);
    p_c1    = tile_px(166, 100);

    ok_kill = rgb_near(p_kill,   20,  24,  40, RGB_TOL);
    ok_lrp  = rgb_near(p_lrp_l, 204, 153, 102, RGB_TOL) &&
              rgb_near(p_lrp_r, 204, 153, 102, RGB_TOL);
    ok_c1   = rgb_near(p_c1,     51, 178, 255, RGB_TOL);
    tr->passed = SUCCEEDED(hr_ps) && ok_kill && ok_lrp && ok_c1;

    scpy(tr->footer, "K=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_kill, sizeof(tr->footer));
    scat(tr->footer, " L=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_lrp_l, sizeof(tr->footer));
    scat(tr->footer, " C=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_c1, sizeof(tr->footer));

    scpy(tr->log_line, "hr=", sizeof(tr->log_line));
    scat_hr(tr->log_line, hr_ps, sizeof(tr->log_line));
    scat(tr->log_line, " kill=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_kill, sizeof(tr->log_line));
    scat(tr->log_line, "(141828) lrp=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_lrp_l, sizeof(tr->log_line));
    scat(tr->log_line, "/", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_lrp_r, sizeof(tr->log_line));
    scat(tr->log_line, "(CC9966) cndC1=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_c1, sizeof(tr->log_line));
    scat(tr->log_line, "(33B2FF)", sizeof(tr->log_line));
}

/* ============================================================================
 * T12: Programmable ps_1_4 Pixel Shader (def, texcrd, phase, texld, cmp) (Tile 11)
 * ============================================================================ */
static void run_test_12_ps14(int idx) {
    /* Hand-encoded ps_1_4 (0xFFFF0104) binary token stream:
     *   def c0, 0.25, 0.0, 0.0, 1.0   ; Phase 1 UV shift (+0.25 on U)
     *   def c1, 0.0,  0.0, 1.0, 1.0   ; BLUE fallback color
     *   texcrd r1.rgb, t0             ; copy interpolated UV into r1.rgb
     *   add r1.rg, r1, c0             ; shift U by +0.25 in Phase 1
     *   phase                         ; enter Phase 2
     *   texld r2, r1                  ; dependent read from Stage 2 using Phase-1 r1
     *   cmp r0, v0_bx2, r2, c1        ; v0 >= 0.5 -> r2, v0 < 0.5 -> c1 (BLUE)
     */
    static const DWORD ps_t12[] = {
        D3DPS_VERSION(1, 4),            /* 0xFFFF0104 */

        /* def c0, 0.25, 0.0, 0.0, 1.0 */
        D3DSIO_DEF,                     /* 0x00000051 */
        0xA00F0000u,                    /* dst: c0.xyzw */
        0x3E800000u,                    /* 0.25f */
        0x00000000u,                    /* 0.0f */
        0x00000000u,                    /* 0.0f */
        0x3F800000u,                    /* 1.0f */

        /* def c1, 0.0, 0.0, 1.0, 1.0 */
        D3DSIO_DEF,                     /* 0x00000051 */
        0xA00F0001u,                    /* dst: c1.xyzw */
        0x00000000u,                    /* 0.0f */
        0x00000000u,                    /* 0.0f */
        0x3F800000u,                    /* 1.0f */
        0x3F800000u,                    /* 1.0f */

        /* texcrd r1.rgb, t0 */
        D3DSIO_TEXCOORD,                /* 0x00000040 */
        0x80070001u,                    /* dst: r1.rgb */
        0xB0E40000u,                    /* src0: t0.xyzw */

        /* add r1.rg, r1, c0 */
        D3DSIO_ADD,                     /* 0x00000002 */
        0x80030001u,                    /* dst: r1.rg */
        0x80E40001u,                    /* src0: r1.xyzw */
        0xA0E40000u,                    /* src1: c0.xyzw */

        /* phase */
        D3DSIO_PHASE,                   /* 0x0000FFFD */

        /* texld r2, r1 (samples texture stage 2!) */
        D3DSIO_TEX,                     /* 0x00000042 */
        0x800F0002u,                    /* dst: r2.xyzw */
        0x80E40001u,                    /* src0: r1.xyzw */

        /* cmp r0, v0_bx2, r2, c1 */
        D3DSIO_CMP,                     /* 0x00000058 */
        0x800F0000u,                    /* dst: r0.xyzw */
        0x94E40000u,                    /* src0: v0_bx2 (D3DSPSM_SIGN = 4 << 24) */
        0x80E40002u,                    /* src1: r2.xyzw */
        0xA0E40001u,                    /* src2: c1.xyzw */

        D3DPS_END()                     /* 0x0000FFFF */
    };

    int tx, ty, x, y;
    DWORD hPS = 0;
    HRESULT hr_ps;
    IDirect3DTexture8 *tex = NULL;
    D3DLOCKED_RECT lr;
    uint32_t p_left, p_ur, p_lr;
    int ok_left, ok_ur, ok_lr;
    test_result_t *tr = &g_tests[idx];

    scpy(tr->title, "T12: ps_1_4 Shader", sizeof(tr->title));
    tile_origin(idx, &tx, &ty);
    reset_tile_state(tx, ty, TILE_W, TILE_H);
    clear_tile(tx, ty, D3DCOLOR_XRGB(18, 22, 32), 1.0f);

    /* 32x32 4-band texture bound to Stage 2:
     *   u in [0.00..0.25) -> RED     (240,  32,  32)
     *   u in [0.25..0.50) -> GREEN   ( 32, 232,  48)
     *   u in [0.50..0.75) -> YELLOW  (245, 225,  32)
     *   u in [0.75..1.00) -> MAGENTA (235,  40, 235)
     */
    if (SUCCEEDED(IDirect3DDevice8_CreateTexture(g_pDev, 32, 32, 1, 0,
                                                 D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex)) && tex) {
        if (SUCCEEDED(IDirect3DTexture8_LockRect(tex, 0, &lr, NULL, 0)) && lr.pBits) {
            for (y = 0; y < 32; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
                for (x = 0; x < 32; x++) {
                    if (x < 8)       row[x] = D3DCOLOR_ARGB(255, 240,  32,  32);
                    else if (x < 16) row[x] = D3DCOLOR_ARGB(255,  32, 232,  48);
                    else if (x < 24) row[x] = D3DCOLOR_ARGB(255, 245, 225,  32);
                    else             row[x] = D3DCOLOR_ARGB(255, 235,  40, 235);
                }
            }
            IDirect3DTexture8_UnlockRect(tex, 0);
        }
    }

    hr_ps = IDirect3DDevice8_CreatePixelShader(g_pDev, ps_t12, &hPS);
    if (SUCCEEDED(hr_ps) && hPS && tex && SUCCEEDED(IDirect3DDevice8_BeginScene(g_pDev))) {
        tlv_t q[4];
        DWORD col_lo = D3DCOLOR_ARGB(0x20, 0x20, 0x20, 0x20); /* < 0.5 -> bx2 < 0 -> c1 BLUE */
        DWORD col_hi = D3DCOLOR_ARGB(0xE0, 0xE0, 0xE0, 0xE0); /* >=0.5 -> bx2 >=0 -> r2 shifted */

        /* texld r2, r1 reads Stage 2 */
        IDirect3DDevice8_SetTexture(g_pDev, 2, (IDirect3DBaseTexture8 *)tex);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 2, D3DTSS_MINFILTER, D3DTEXF_POINT);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 2, D3DTSS_MAGFILTER, D3DTEXF_POINT);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 2, D3DTSS_MIPFILTER, D3DTEXF_NONE);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 2, D3DTSS_ADDRESSU, D3DTADDRESS_WRAP);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 2, D3DTSS_ADDRESSV, D3DTADDRESS_WRAP);

        IDirect3DDevice8_SetPixelShader(g_pDev, hPS);
        IDirect3DDevice8_SetVertexShader(g_pDev, FVF_TLV);

        /* Left half: v0 < 0.5 -> BLUE c1 = (0, 0, 255) */
        q[0].x = (float)(tx +  12); q[0].y = (float)(ty +  30); q[0].z = 0.5f; q[0].rhw = 1.0f; q[0].color = col_lo; q[0].u = 0.125f; q[0].v = 0.5f;
        q[1].x = (float)(tx +  96); q[1].y = (float)(ty +  30); q[1].z = 0.5f; q[1].rhw = 1.0f; q[1].color = col_lo; q[1].u = 0.125f; q[1].v = 0.5f;
        q[2].x = (float)(tx +  12); q[2].y = (float)(ty + 170); q[2].z = 0.5f; q[2].rhw = 1.0f; q[2].color = col_lo; q[2].u = 0.125f; q[2].v = 0.5f;
        q[3].x = (float)(tx +  96); q[3].y = (float)(ty + 170); q[3].z = 0.5f; q[3].rhw = 1.0f; q[3].color = col_lo; q[3].u = 0.125f; q[3].v = 0.5f;
        IDirect3DDevice8_DrawPrimitiveUP(g_pDev, D3DPT_TRIANGLESTRIP, 2, q, sizeof(tlv_t));

        /* Upper-right: v0 >= 0.5, u=0.125 -> shifted +0.25 = 0.375 -> GREEN (32, 232, 48) */
        q[0].x = (float)(tx + 104); q[0].y = (float)(ty +  30); q[0].z = 0.5f; q[0].rhw = 1.0f; q[0].color = col_hi; q[0].u = 0.125f; q[0].v = 0.5f;
        q[1].x = (float)(tx + 188); q[1].y = (float)(ty +  30); q[1].z = 0.5f; q[1].rhw = 1.0f; q[1].color = col_hi; q[1].u = 0.125f; q[1].v = 0.5f;
        q[2].x = (float)(tx + 104); q[2].y = (float)(ty +  96); q[2].z = 0.5f; q[2].rhw = 1.0f; q[2].color = col_hi; q[2].u = 0.125f; q[2].v = 0.5f;
        q[3].x = (float)(tx + 188); q[3].y = (float)(ty +  96); q[3].z = 0.5f; q[3].rhw = 1.0f; q[3].color = col_hi; q[3].u = 0.125f; q[3].v = 0.5f;
        IDirect3DDevice8_DrawPrimitiveUP(g_pDev, D3DPT_TRIANGLESTRIP, 2, q, sizeof(tlv_t));

        /* Lower-right: v0 >= 0.5, u=0.375 -> shifted +0.25 = 0.625 -> YELLOW (245, 225, 32) */
        q[0].x = (float)(tx + 104); q[0].y = (float)(ty + 104); q[0].z = 0.5f; q[0].rhw = 1.0f; q[0].color = col_hi; q[0].u = 0.375f; q[0].v = 0.5f;
        q[1].x = (float)(tx + 188); q[1].y = (float)(ty + 104); q[1].z = 0.5f; q[1].rhw = 1.0f; q[1].color = col_hi; q[1].u = 0.375f; q[1].v = 0.5f;
        q[2].x = (float)(tx + 104); q[2].y = (float)(ty + 170); q[2].z = 0.5f; q[2].rhw = 1.0f; q[2].color = col_hi; q[2].u = 0.375f; q[2].v = 0.5f;
        q[3].x = (float)(tx + 188); q[3].y = (float)(ty + 170); q[3].z = 0.5f; q[3].rhw = 1.0f; q[3].color = col_hi; q[3].u = 0.375f; q[3].v = 0.5f;
        IDirect3DDevice8_DrawPrimitiveUP(g_pDev, D3DPT_TRIANGLESTRIP, 2, q, sizeof(tlv_t));

        IDirect3DDevice8_EndScene(g_pDev);
    }

    IDirect3DDevice8_SetPixelShader(g_pDev, 0);
    IDirect3DDevice8_SetTexture(g_pDev, 2, NULL);
    if (hPS) IDirect3DDevice8_DeletePixelShader(g_pDev, hPS);
    if (tex) IDirect3DTexture8_Release(tex);

    readback_tile(tx, ty);
    p_left = tile_px(54, 100);
    p_ur   = tile_px(146, 63);
    p_lr   = tile_px(146, 137);

    ok_left = rgb_near(p_left,   0,   0, 255, RGB_TOL);
    ok_ur   = rgb_near(p_ur,    32, 232,  48, RGB_TOL);
    ok_lr   = rgb_near(p_lr,   245, 225,  32, RGB_TOL);
    tr->passed = SUCCEEDED(hr_ps) && ok_left && ok_ur && ok_lr;

    scpy(tr->footer, "L=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_left, sizeof(tr->footer));
    scat(tr->footer, " R=", sizeof(tr->footer));
    scat_rgb(tr->footer, p_ur, sizeof(tr->footer));
    scat(tr->footer, "/", sizeof(tr->footer));
    scat_rgb(tr->footer, p_lr, sizeof(tr->footer));

    scpy(tr->log_line, "hr=", sizeof(tr->log_line));
    scat_hr(tr->log_line, hr_ps, sizeof(tr->log_line));
    scat(tr->log_line, " left(c1)=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_left, sizeof(tr->log_line));
    scat(tr->log_line, "(0000FF) ur(u+0.25)=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_ur, sizeof(tr->log_line));
    scat(tr->log_line, "(20E830) lr(u+0.25)=", sizeof(tr->log_line));
    scat_rgb(tr->log_line, p_lr, sizeof(tr->log_line));
    scat(tr->log_line, "(F5E120)", sizeof(tr->log_line));
}

/* ============================================================================
 * Tile Borders in D3D8 + GDI Text Overlay + Report Logger
 * ============================================================================ */
static void draw_tile_borders_d3d(void) {
    int i;
    if (!g_pDev) return;

    reset_tile_state(0, 0, WND_W, WND_H);
    if (SUCCEEDED(IDirect3DDevice8_BeginScene(g_pDev))) {
        IDirect3DDevice8_SetVertexShader(g_pDev, FVF_TLVC);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        IDirect3DDevice8_SetTextureStageState(g_pDev, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);

        for (i = 0; i < NUM_TESTS; i++) {
            int tx, ty;
            DWORD col = g_tests[i].passed ? D3DCOLOR_XRGB(0, 224, 64)
                                          : D3DCOLOR_XRGB(235, 36, 36);
            tile_origin(i, &tx, &ty);
            /* Crisp 3px border on all 4 sides */
            draw_quad_tlvc((float)tx,              (float)ty,              (float)(tx + TILE_W), (float)(ty + 3),      0.1f, col);
            draw_quad_tlvc((float)tx,              (float)(ty + TILE_H-3), (float)(tx + TILE_W), (float)(ty + TILE_H), 0.1f, col);
            draw_quad_tlvc((float)tx,              (float)ty,              (float)(tx + 3),      (float)(ty + TILE_H), 0.1f, col);
            draw_quad_tlvc((float)(tx + TILE_W-3), (float)ty,              (float)(tx + TILE_W), (float)(ty + TILE_H), 0.1f, col);
        }
        IDirect3DDevice8_EndScene(g_pDev);
    }
}

static void paint_gdi_overlay(HDC hdc) {
    int i;
    HBRUSH bBar, bPass, bFail;
    char buf[64];

    if (!g_tests_done) {
        RECT r = { 0, 0, WND_W, WND_H };
        bBar = CreateSolidBrush(RGB(20, 24, 36));
        FillRect(hdc, &r, bBar);
        DeleteObject(bBar);
        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, g_fBig);
        SetTextColor(hdc, RGB(255, 96, 96));
        TextOutA(hdc, 24, 24, "shaked8.exe - DirectX 8.1 Initialization Failed:", 48);
        SelectObject(hdc, g_fBold);
        SetTextColor(hdc, RGB(230, 236, 248));
        TextOutA(hdc, 24, 54, g_init_err, slen(g_init_err));
        return;
    }

    bBar  = CreateSolidBrush(RGB(14, 18, 28));
    bPass = CreateSolidBrush(RGB(18, 124, 52));
    bFail = CreateSolidBrush(RGB(156, 28, 28));
    SetBkMode(hdc, TRANSPARENT);

    for (i = 0; i < NUM_TESTS; i++) {
        int tx, ty;
        RECT rTop, rBot, rTitle;
        tile_origin(i, &tx, &ty);

        /* Top title bar */
        rTop.left = tx + 3; rTop.top = ty + 3; rTop.right = tx + TILE_W - 3; rTop.bottom = ty + 20;
        FillRect(hdc, &rTop, bBar);

        rTitle.left = tx + 6; rTitle.top = ty + 4; rTitle.right = tx + TILE_W - 38; rTitle.bottom = ty + 19;
        SelectObject(hdc, g_fBold);
        SetTextColor(hdc, RGB(236, 242, 252));
        ExtTextOutA(hdc, tx + 6, ty + 4, ETO_CLIPPED, &rTitle,
                    g_tests[i].title, (UINT)slen(g_tests[i].title), NULL);

        SetTextColor(hdc, g_tests[i].passed ? RGB(72, 255, 118) : RGB(255, 84, 84));
        TextOutA(hdc, tx + TILE_W - 36, ty + 4, g_tests[i].passed ? "PASS" : "FAIL", 4);

        /* Bottom metric/RGB bar */
        rBot.left = tx + 3; rBot.top = ty + TILE_H - 18; rBot.right = tx + TILE_W - 3; rBot.bottom = ty + TILE_H - 3;
        FillRect(hdc, &rBot, bBar);
        SelectObject(hdc, g_fSmall);
        SetTextColor(hdc, RGB(255, 224, 136));
        ExtTextOutA(hdc, tx + 6, ty + TILE_H - 16, ETO_CLIPPED, &rBot,
                    g_tests[i].footer, (UINT)slen(g_tests[i].footer), NULL);
    }

    /* Overall PASS/FAIL summary badge inside Tile 1 lower panel */
    {
        RECT rSum = { 14, 148, 186, 174 };
        FillRect(hdc, &rSum, (g_pass_count == NUM_TESTS) ? bPass : bFail);
        DrawEdge(hdc, &rSum, EDGE_RAISED, BF_RECT);
        SelectObject(hdc, g_fBold);
        SetTextColor(hdc, RGB(255, 255, 255));
        scpy(buf, "TOTAL: ", sizeof(buf));
        scat_u32(buf, (uint32_t)g_pass_count, sizeof(buf));
        scat(buf, "/12 ", sizeof(buf));
        scat(buf, (g_pass_count == NUM_TESTS) ? "PASS" : "FAIL", sizeof(buf));
        DrawTextA(hdc, buf, -1, &rSum, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    DeleteObject(bFail);
    DeleteObject(bPass);
    DeleteObject(bBar);
}

static void write_log_file(void) {
    HANDLE hFile;
    DWORD written = 0;
    int i;

    g_log_len = 0;
    g_log_buf[0] = '\0';

    log_str("=== shaked8.exe - DirectX 8.1 Shakedown Report ===\r\n");
    if (!g_tests_done) {
        log_str("INIT ERROR: ");
        log_str(g_init_err);
        log_str("\r\nVERDICT: FAIL\r\n");
    } else {
        log_str("Driver:      "); log_str(g_ident.Driver); log_str("\r\n");
        log_str("Description: "); log_str(g_ident.Description); log_str("\r\n");
        log_str("Mode:        "); log_u32(g_disp_mode.Width); log_str("x");
        log_u32(g_disp_mode.Height); log_str(" fmt="); log_u32((uint32_t)g_disp_mode.Format);
        log_str(" bbFmt="); log_u32((uint32_t)g_bb_fmt);
        log_str(" dsFmt="); log_u32((uint32_t)g_ds_fmt);
        log_str(" hwVP="); log_u32((uint32_t)g_hw_vp); log_str("\r\n");

        log_str("Caps:        VS="); log_hex8(g_caps.VertexShaderVersion);
        log_str(" PS="); log_hex8(g_caps.PixelShaderVersion);
        log_str(" VSC="); log_u32(g_caps.MaxVertexShaderConst);
        log_str(" Strm="); log_u32(g_caps.MaxStreams);
        log_str(" Pt="); log_u32((uint32_t)g_caps.MaxPointSize);
        log_str(" Aniso="); log_u32(g_caps.MaxAnisotropy);
        log_str(" Vol="); log_u32(g_caps.MaxVolumeExtent);
        log_str(" Pal="); log_u32(g_caps.MaxVertexBlendMatrixIndex);
        log_str("\r\n");
        log_str("CapsFlags:   Misc="); log_hex8(g_caps.PrimitiveMiscCaps);
        log_str(" TexOp="); log_hex8(g_caps.TextureOpCaps);
        log_str(" Tex="); log_hex8(g_caps.TextureCaps);
        log_str(" VtxP="); log_hex8(g_caps.VertexProcessingCaps);
        log_str(" MaxIdx="); log_hex8(g_caps.MaxVertexIndex);
        log_str("\r\n\r\n");

        for (i = 0; i < NUM_TESTS; i++) {
            log_str(g_tests[i].passed ? "[PASS] " : "[FAIL] ");
            log_str(g_tests[i].title);
            log_str(" | ");
            log_str(g_tests[i].log_line);
            log_str("\r\n");
        }

        log_str("\r\nSUMMARY: ");
        log_u32((uint32_t)g_pass_count);
        log_str("/");
        log_u32(NUM_TESTS);
        log_str(" PASSED\r\nVERDICT: ");
        log_str((g_pass_count == NUM_TESTS) ? "PASS\r\n" : "FAIL\r\n");
    }

    hFile = CreateFileA("C:\\shaked8.log", GENERIC_WRITE, FILE_SHARE_READ,
                        NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile != INVALID_HANDLE_VALUE) {
        WriteFile(hFile, g_log_buf, g_log_len, &written, NULL);
        CloseHandle(hFile);
        g_log_ok = (written == g_log_len) ? 1 : 0;
    }
}

/* ============================================================================
 * Direct3D 8.1 Device Init, Run All 12 Tests, Cleanup
 * ============================================================================ */
static D3DFORMAT pick_depth_format(D3DFORMAT disp_fmt, D3DFORMAT bb_fmt) {
    static const D3DFORMAT cands[3] = { D3DFMT_D24S8, D3DFMT_D24X8, D3DFMT_D16 };
    int i;
    for (i = 0; i < 3; i++) {
        if (SUCCEEDED(IDirect3D8_CheckDeviceFormat(g_pD3D, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL,
                                                   disp_fmt, D3DUSAGE_DEPTHSTENCIL,
                                                   D3DRTYPE_SURFACE, cands[i])) &&
            SUCCEEDED(IDirect3D8_CheckDepthStencilMatch(g_pD3D, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL,
                                                        disp_fmt, bb_fmt, cands[i]))) {
            return cands[i];
        }
    }
    return D3DFMT_D16;
}

static void init_and_run_all(HWND hwnd) {
    PFN_DIRECT3DCREATE8 pCreate8;
    D3DPRESENT_PARAMETERS pp;
    HRESULT hr;
    int i;
    char wtitle[96];

    g_hD3D8 = LoadLibraryA("d3d8.dll");
    if (!g_hD3D8) {
        scpy(g_init_err, "LoadLibraryA(d3d8.dll) failed", sizeof(g_init_err));
        return;
    }

    pCreate8 = (PFN_DIRECT3DCREATE8)(uintptr_t)GetProcAddress(g_hD3D8, "Direct3DCreate8");
    if (!pCreate8) {
        scpy(g_init_err, "GetProcAddress(Direct3DCreate8) failed", sizeof(g_init_err));
        return;
    }

    g_pD3D = pCreate8(D3D_SDK_VERSION);
    if (!g_pD3D) {
        scpy(g_init_err, "Direct3DCreate8(D3D_SDK_VERSION=220) returned NULL", sizeof(g_init_err));
        return;
    }

    zmem(&g_disp_mode, sizeof(g_disp_mode));
    hr = IDirect3D8_GetAdapterDisplayMode(g_pD3D, D3DADAPTER_DEFAULT, &g_disp_mode);
    if (FAILED(hr)) {
        scpy(g_init_err, "GetAdapterDisplayMode failed: ", sizeof(g_init_err));
        scat_hr(g_init_err, hr, sizeof(g_init_err));
        return;
    }

    zmem(&g_ident, sizeof(g_ident));
    IDirect3D8_GetAdapterIdentifier(g_pD3D, D3DADAPTER_DEFAULT, 0, &g_ident);

    g_bb_fmt = (g_disp_mode.Format != D3DFMT_UNKNOWN) ? g_disp_mode.Format : D3DFMT_X8R8G8B8;
    g_ds_fmt = pick_depth_format(g_disp_mode.Format, g_bb_fmt);

    zmem(&pp, sizeof(pp));
    pp.BackBufferWidth        = WND_W;
    pp.BackBufferHeight       = WND_H;
    pp.BackBufferFormat       = g_bb_fmt;
    pp.BackBufferCount        = 1;
    pp.MultiSampleType        = D3DMULTISAMPLE_NONE;
    pp.SwapEffect             = D3DSWAPEFFECT_COPY;
    pp.hDeviceWindow          = hwnd;
    pp.Windowed               = TRUE;
    pp.EnableAutoDepthStencil = TRUE;
    pp.AutoDepthStencilFormat = g_ds_fmt;
    pp.Flags                  = D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;

    hr = IDirect3D8_CreateDevice(g_pD3D, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
                                 D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &g_pDev);
    if (SUCCEEDED(hr) && g_pDev) {
        g_hw_vp = 1;
    } else {
        /* Fallback to software VP only for diagnostics; T1 still marks FAIL if !g_hw_vp */
        hr = IDirect3D8_CreateDevice(g_pD3D, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
                                     D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &g_pDev);
        if (FAILED(hr) || !g_pDev) {
            scpy(g_init_err, "CreateDevice(HAL) failed: ", sizeof(g_init_err));
            scat_hr(g_init_err, hr, sizeof(g_init_err));
            return;
        }
        g_hw_vp = 0;
    }

    zmem(&g_caps, sizeof(g_caps));
    IDirect3DDevice8_GetDeviceCaps(g_pDev, &g_caps);

    /* Run all 12 DX8.1 verification tests */
    run_test_1_caps(0);
    run_test_2_cwe_blendop_ib32(1);
    run_test_3_xyzrhw_z(2);
    run_test_4_multistream(3);
    run_test_5_pointsprites(4);
    run_test_6_combiners(5);
    run_test_7_palette_skinning(6);
    run_test_8_aniso16(7);
    run_test_9_volume_tex(8);
    run_test_10_vs11(9);
    run_test_11_ps11(10);
    run_test_12_ps14(11);

    g_pass_count = 0;
    for (i = 0; i < NUM_TESTS; i++) {
        if (g_tests[i].passed) g_pass_count++;
    }
    g_tests_done = 1;

    draw_tile_borders_d3d();

    scpy(wtitle, "shaked8.exe - DirectX 8.1 Shakedown [", sizeof(wtitle));
    scat_u32(wtitle, (uint32_t)g_pass_count, sizeof(wtitle));
    scat(wtitle, "/12 ", sizeof(wtitle));
    scat(wtitle, (g_pass_count == NUM_TESTS) ? "PASS]" : "FAIL]", sizeof(wtitle));
    SetWindowTextA(hwnd, wtitle);
}

static void present_with_overlay(HWND hwnd) {
    HDC hdc;
    if (g_pDev && g_tests_done) {
        IDirect3DDevice8_Present(g_pDev, NULL, NULL, NULL, NULL);
    }
    hdc = GetDC(hwnd);
    if (hdc) {
        paint_gdi_overlay(hdc);
        ReleaseDC(hwnd, hdc);
    }
}

static void cleanup_d3d(void) {
    if (g_pDev)  { IDirect3DDevice8_Release(g_pDev); g_pDev = NULL; }
    if (g_pD3D)  { IDirect3D8_Release(g_pD3D);       g_pD3D = NULL; }
    if (g_hD3D8) { FreeLibrary(g_hD3D8);             g_hD3D8 = NULL; }
}

/* ============================================================================
 * Win32 Window Procedure & Zero-CRT Entry Point
 * ============================================================================ */
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            EndPaint(hwnd, &ps);
            present_with_overlay(hwnd);
            return 0;
        }

        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) PostMessageA(hwnd, WM_CLOSE, 0, 0);
            return 0;

        case WM_DESTROY:
            cleanup_d3d();
            if (g_fBig)   { DeleteObject(g_fBig);   g_fBig = NULL; }
            if (g_fBold)  { DeleteObject(g_fBold);  g_fBold = NULL; }
            if (g_fSmall) { DeleteObject(g_fSmall); g_fSmall = NULL; }
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static int parse_auto_flag(const char *cmd) {
    while (*cmd) {
        if ((cmd[0] == '-' || cmd[0] == '/') &&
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
    DWORD t0;

    g_auto_mode = parse_auto_flag(GetCommandLineA());

    old = FindWindowA("VioGpuShakeD8Wnd", NULL);
    if (old) { PostMessageA(old, WM_CLOSE, 0, 0); Sleep(250); }

    g_fBig   = CreateFontA(-16, 0, 0, 0, FW_BOLD,   0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");
    g_fBold  = CreateFontA(-12, 0, 0, 0, FW_BOLD,   0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");
    g_fSmall = CreateFontA(-11, 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");

    zmem(&wc, sizeof(wc));
    wc.style         = CS_OWNDC;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = GetModuleHandleA(NULL);
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = "VioGpuShakeD8Wnd";
    RegisterClassA(&wc);

    rc.left = 0; rc.top = 0; rc.right = WND_W; rc.bottom = WND_H;
    AdjustWindowRect(&rc, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);
    ww = rc.right - rc.left;
    wh = rc.bottom - rc.top;

    scrW = GetSystemMetrics(SM_CXSCREEN);
    scrH = GetSystemMetrics(SM_CYSCREEN);
    wx = (scrW > ww) ? ((scrW - ww) / 2) : 8;
    wy = (scrH > wh) ? ((scrH - wh) / 2) : 8;

    hwnd = CreateWindowA("VioGpuShakeD8Wnd",
                         "shaked8.exe - DirectX 8.1 Shakedown",
                         WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                         wx, wy, ww, wh,
                         NULL, NULL, wc.hInstance, NULL);

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    init_and_run_all(hwnd);
    write_log_file();
    present_with_overlay(hwnd);

    if (g_auto_mode) {
        t0 = GetTickCount();
        while ((GetTickCount() - t0) < 1500u) {
            while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) goto done;
                TranslateMessage(&msg);
                DispatchMessageA(&msg);
            }
            Sleep(25);
        }
        DestroyWindow(hwnd);
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    } else {
        while (GetMessageA(&msg, NULL, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }

done:
    cleanup_d3d();
    ExitProcess((g_tests_done && g_pass_count == NUM_TESTS) ? 0u : 1u);
}
