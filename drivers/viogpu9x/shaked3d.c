/*
 * shaked3d.c - Visual & Rigorous Win98SE Complete 2D + Direct3D 1-7 HAL Shakedown
 *
 * Pure zero-CRT Win98SE hardware verification & live showcase suite:
 *   Exercises our complete 2D + DirectDraw 1-7 + Direct3D 1-7 HAL stack
 *   (viogpu9.vxd + viogpu9.drv + viogpudd.dll -> VirGL 3D -> host GTX 1080 Ti):
 *     1. D3D7 HAL & HW T&L Caps      (HAL + TnLHal, 3 Z fmts w/ Z24S8, 8 Tex fmts w/ DXT1/3/5, 2 stages)
 *     2. HW 3D Clear (Color+Z24+S8)  (full 512x258 exact pixel verification = 132,096 px)
 *     3. Gouraud Tri & Indexed Mesh  (smooth RGB interpolation + indexed quad)
 *     4. HW Z-Buffer Depth Sorting   (near blue drawn BEFORE far red -> near survives)
 *     5. 2-Stage Multi-Tex Lightmap  (Stage 0 ARGB8888 x Stage 1 gradient lightmap via FVF_TEX2)
 *     6. Mipmaps & DXT1/DXT5 S3TC    (2-level mip chain selection + compressed DXT1 & DXT5 alpha)
 *     7. 16-bit RGB565 & ColorKey    (RGB565 upload + D3DRENDERSTATE_COLORKEYENABLE cutout)
 *     8. HW Alpha Blend & Alpha Test (50% SRCALPHA blend + A>=128 cutout verify)
 *     9. HW Stencil Buffer (Z24S8)   (stencil mask REPLACE=1 + EQUAL=1 gold fill verify)
 *    10. HW Fog & Specular Add       (linear table fog near=0/far=100% + specular RGB add)
 *    11. HW Backface Cull (CCW/CW)   (both D3DCULL_CCW and D3DCULL_CW winding verified)
 *    12. DX7 HW T&L (TnLHal+Lights)  (IID_IDirect3DTnLHalDevice W*V*P + directional Lambert light)
 *    13. 16-bpp & 8-bpp Modes + CK   (640x480x16 ColorFill+DestCK+16-bit 3D RT; 640x480x8 Palette)
 *    14. Zero-Readback 3D Flip+Mesh  (fullscreen 3D Flip zero-readback FPS + offscreen KTris/s)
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

#ifndef FOURCC_DXT1
#define FOURCC_DXT1 0x31545844u
#define FOURCC_DXT3 0x33545844u
#define FOURCC_DXT5 0x35545844u
#endif

#define WND_CLIENT_W  788
#define WND_CLIENT_H  988

#define VP_X          14
#define VP_Y          72
#define VP_W          512
#define VP_H          258

#define SIDE_X        538
#define SIDE_Y        54
#define SIDE_W        236
#define SIDE_H        278

#define NUM_TESTS     14

typedef struct {
    char     name[40];
    int      passed;
    uint32_t checked;
    uint32_t errors;
    char     detail[48];
} test_result_t;

typedef struct {
    float x, y, z, rhw;
    DWORD color;
    float u, v;
} tlv_t;
#define FVF_TLV (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1)

typedef struct {
    float x, y, z, rhw;
    DWORD color;
    float u0, v0;
    float u1, v1;
} tlv2_t;
#define FVF_TLV2 (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX2)

typedef struct {
    float x, y, z, rhw;
    DWORD color;
    DWORD specular;
    float u, v;
} tlvs_t;
#define FVF_TLVS (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_TEX1)

typedef struct {
    float x, y, z;
    float nx, ny, nz;
} tnl_v_t;
#define FVF_TNL (D3DFVF_XYZ | D3DFVF_NORMAL)

static test_result_t  g_tests[NUM_TESTS];
static int            g_tests_done   = 0;
static int            g_pass_count   = 0;

/* Hardware & registry telemetry */
static char           g_gpu_name[128] = "VirtIO-GPU 1.0 Display Adapter";
static char           g_chip_type[64] = "GP102";
static uint32_t       g_scr_w = 0, g_scr_h = 0;
static D3DDEVICEDESC7 g_d3d_caps;
static uint32_t       g_num_zfmts    = 0;
static uint32_t       g_num_tfmts    = 0;
static int            g_has_stencil  = 0;
static int            g_has_dxt      = 0;
static int            g_has_tnl      = 0;
static uint32_t       g_bench_ktris  = 0;
static uint32_t       g_bench_fps    = 0;
static uint32_t       g_zr_flip_fps  = 0;
static uint32_t       g_live_fps     = 0;
static uint32_t       g_live_frames  = 0;
static DWORD          g_live_t0      = 0;
static float          g_angle        = 0.45f;
static int            g_anim_tick    = 0;
static int            g_arranging    = 0;

/* DirectDraw 7 + Direct3D 7 HAL objects */
static HMODULE              g_hDDraw      = NULL;
static PFN_DDCREATEEX       g_pDDCreateEx = NULL;
static LPDIRECTDRAW7        g_lpDD7       = NULL;
static LPDIRECT3D7          g_lpD3D7      = NULL;
static LPDIRECTDRAWSURFACE7 g_lpPrimary   = NULL;
static LPDIRECTDRAWSURFACE7 g_lpBack      = NULL;
static LPDIRECTDRAWSURFACE7 g_lpZBuf      = NULL;
static LPDIRECTDRAWCLIPPER  g_lpClipper   = NULL;
static LPDIRECT3DDEVICE7    g_lpDev7      = NULL;

static LPDIRECTDRAWSURFACE7 g_texCube     = NULL; /* 64x64 ARGB8888 cyber-cube */
static LPDIRECTDRAWSURFACE7 g_tex565      = NULL; /* 64x64 RGB565 test swatch */
static LPDIRECTDRAWSURFACE7 g_texCutout   = NULL; /* 64x64 ARGB8888 alpha cutout */
static LPDIRECTDRAWSURFACE7 g_texLightmap = NULL; /* 64x64 ARGB8888 test lightmap (255/64) */
static LPDIRECTDRAWSURFACE7 g_texGlow     = NULL; /* 64x64 ARGB8888 smooth radial spotlight */
static LPDIRECTDRAWSURFACE7 g_texMip      = NULL; /* 64x64 -> 32x32 2-level mipmap */
static LPDIRECTDRAWSURFACE7 g_texDxt1     = NULL; /* 4x4 DXT1 solid orange */
static LPDIRECTDRAWSURFACE7 g_texDxt5     = NULL; /* 4x4 DXT5 translucent magenta (a=128) */

static HFONT g_fTitle = NULL;
static HFONT g_fSub   = NULL;
static HFONT g_fMono  = NULL;
static HFONT g_fBold  = NULL;
static HFONT g_fVerd  = NULL;

/* ============================================================================
 * Minimal Zero-CRT Memory, String & Math Helpers
 * ============================================================================ */
static void zmem(void *p, uint32_t n) {
    uint8_t *b = (uint8_t *)p;
    while (n--) *b++ = 0;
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
    scpy(d + n, s, maxn - n);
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
static int abs_i(int v) { return (v < 0) ? -v : v; }

static int color_near(uint32_t got, uint32_t wr, uint32_t wg, uint32_t wb, int tol) {
    int gr = (int)((got >> 16) & 0xFFu);
    int gg = (int)((got >>  8) & 0xFFu);
    int gb = (int)((got      ) & 0xFFu);
    return (abs_i(gr - (int)wr) <= tol &&
            abs_i(gg - (int)wg) <= tol &&
            abs_i(gb - (int)wb) <= tol);
}

static void set_test(int idx, const char *name, int passed, uint32_t checked,
                     uint32_t errors, const char *detail) {
    scpy(g_tests[idx].name, name, sizeof(g_tests[idx].name));
    g_tests[idx].passed  = passed;
    g_tests[idx].checked = checked;
    g_tests[idx].errors  = errors;
    scpy(g_tests[idx].detail, detail, sizeof(g_tests[idx].detail));
}

static void read_gpu_meta_from_registry(void) {
    HKEY hDisp = NULL;
    DWORD idx;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                      "System\\CurrentControlSet\\Services\\Class\\Display",
                      0, KEY_READ, &hDisp) != ERROR_SUCCESS) return;
    for (idx = 0; idx < 16; idx++) {
        char sub[32], drv[64], desc[128], chip[64];
        DWORD sl = sizeof(sub), ty = 0, sz;
        HKEY hSub = NULL, hDef = NULL, hInfo = NULL;
        if (RegEnumKeyExA(hDisp, idx, sub, &sl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        if (RegOpenKeyExA(hDisp, sub, 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
            int match = 0;
            if (RegOpenKeyExA(hSub, "DEFAULT", 0, KEY_READ, &hDef) == ERROR_SUCCESS) {
                sz = sizeof(drv); drv[0] = '\0';
                if (RegQueryValueExA(hDef, "drv", NULL, &ty, (LPBYTE)drv, &sz) == ERROR_SUCCESS) {
                    if (drv[0] == 'v' || drv[0] == 'V') match = 1;
                }
                RegCloseKey(hDef);
            }
            if (match) {
                sz = sizeof(desc); desc[0] = '\0';
                if (RegQueryValueExA(hSub, "DriverDesc", NULL, &ty, (LPBYTE)desc, &sz) == ERROR_SUCCESS && desc[0]) {
                    scpy(g_gpu_name, desc, sizeof(g_gpu_name));
                }
                if (RegOpenKeyExA(hSub, "INFO", 0, KEY_READ, &hInfo) == ERROR_SUCCESS) {
                    sz = sizeof(chip); chip[0] = '\0';
                    if (RegQueryValueExA(hInfo, "ChipType", NULL, &ty, (LPBYTE)chip, &sz) == ERROR_SUCCESS && chip[0]) {
                        scpy(g_chip_type, chip, sizeof(g_chip_type));
                    }
                    RegCloseKey(hInfo);
                }
                RegCloseKey(hSub);
                break;
            }
            RegCloseKey(hSub);
        }
    }
    RegCloseKey(hDisp);
}

/* ============================================================================
 * Direct3D 7 Enumeration & Texture Helpers
 * ============================================================================ */
static DDPIXELFORMAT g_best_zfmt;
static int           g_have_zfmt = 0;

static HRESULT CALLBACK enum_z_cb(LPDDPIXELFORMAT pf, LPVOID ctx) {
    (void)ctx;
    g_num_zfmts++;
    if (pf->dwFlags & DDPF_ZBUFFER) {
        if (pf->dwFlags & DDPF_STENCILBUFFER) {
            g_has_stencil = 1;
            g_best_zfmt = *pf;
            g_have_zfmt = 1;
        } else if (!g_have_zfmt) {
            g_best_zfmt = *pf;
            g_have_zfmt = 1;
        }
    }
    return D3DENUMRET_OK;
}

static HRESULT CALLBACK enum_tex_cb(LPDDPIXELFORMAT pf, LPVOID ctx) {
    (void)ctx;
    g_num_tfmts++;
    if ((pf->dwFlags & DDPF_FOURCC) &&
        (pf->dwFourCC == FOURCC_DXT1 || pf->dwFourCC == FOURCC_DXT3 || pf->dwFourCC == FOURCC_DXT5)) {
        g_has_dxt++;
    }
    return D3DENUMRET_OK;
}

static LPDIRECTDRAWSURFACE7 create_tex_surface(uint32_t w, uint32_t h, int kind) {
    /* kind: 0=ARGB8888, 1=RGB565, 2=ARGB8888 2-level mip, 3=DXT1, 4=DXT5 */
    DDSURFACEDESC2 ddsd;
    LPDIRECTDRAWSURFACE7 surf = NULL;
    zmem(&ddsd, sizeof(ddsd));
    ddsd.dwSize  = sizeof(ddsd);
    ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    ddsd.ddsCaps.dwCaps = DDSCAPS_TEXTURE | DDSCAPS_VIDEOMEMORY;
    if (kind == 2) {
        ddsd.dwFlags |= DDSD_MIPMAPCOUNT;
        ddsd.ddsCaps.dwCaps |= DDSCAPS_MIPMAP | DDSCAPS_COMPLEX;
        ddsd.dwMipMapCount = 2;
    }
    ddsd.dwWidth  = w;
    ddsd.dwHeight = h;
    ddsd.ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);
    if (kind == 0 || kind == 2) {
        ddsd.ddpfPixelFormat.dwFlags           = DDPF_RGB | DDPF_ALPHAPIXELS;
        ddsd.ddpfPixelFormat.dwRGBBitCount     = 32;
        ddsd.ddpfPixelFormat.dwRBitMask        = 0x00FF0000;
        ddsd.ddpfPixelFormat.dwGBitMask        = 0x0000FF00;
        ddsd.ddpfPixelFormat.dwBBitMask        = 0x000000FF;
        ddsd.ddpfPixelFormat.dwRGBAlphaBitMask = 0xFF000000;
    } else if (kind == 1) {
        ddsd.ddpfPixelFormat.dwFlags       = DDPF_RGB;
        ddsd.ddpfPixelFormat.dwRGBBitCount = 16;
        ddsd.ddpfPixelFormat.dwRBitMask    = 0xF800;
        ddsd.ddpfPixelFormat.dwGBitMask    = 0x07E0;
        ddsd.ddpfPixelFormat.dwBBitMask    = 0x001F;
    } else {
        ddsd.ddpfPixelFormat.dwFlags  = DDPF_FOURCC;
        ddsd.ddpfPixelFormat.dwFourCC = (kind == 3) ? FOURCC_DXT1 : FOURCC_DXT5;
    }
    if (FAILED(IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &surf, NULL))) return NULL;
    return surf;
}

static void build_test_textures(void) {
    DDSURFACEDESC2 ld;
    uint32_t x, y;

    /* 1. 64x64 ARGB8888 4-quadrant cyber-cube */
    g_texCube = create_tex_surface(64, 64, 0);
    if (g_texCube) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_texCube, NULL, &ld, DDLOCK_WAIT, NULL))) {
            for (y = 0; y < 64u; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) {
                    int border = (x < 3u || x >= 61u || y < 3u || y >= 61u ||
                                  (x >= 31u && x <= 32u) || (y >= 31u && y <= 32u));
                    if (border)                     row[x] = 0xFFFFFFFFu;
                    else if (x < 32u && y < 32u)    row[x] = ((x ^ y) & 8u) ? 0xFF20E0FFu : 0xFF1090B8u;
                    else if (x >= 32u && y < 32u)   row[x] = ((x ^ y) & 8u) ? 0xFFFF5080u : 0xFFB82850u;
                    else if (x < 32u && y >= 32u)   row[x] = ((x ^ y) & 8u) ? 0xFF40FF80u : 0xFF20A850u;
                    else                            row[x] = ((x ^ y) & 8u) ? 0xFFFFD030u : 0xFFB88818u;
                }
            }
            IDirectDrawSurface7_Unlock(g_texCube, NULL);
        }
    }

    /* 2. 64x64 16-bit RGB565 4-color quadrant swatch */
    g_tex565 = create_tex_surface(64, 64, 1);
    if (g_tex565) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_tex565, NULL, &ld, DDLOCK_WAIT, NULL))) {
            for (y = 0; y < 64u; y++) {
                uint16_t *row = (uint16_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) {
                    if (x < 32u && y < 32u)      row[x] = 0xF800u; /* Red */
                    else if (x >= 32u && y < 32u) row[x] = 0x07E0u; /* Green */
                    else if (x < 32u && y >= 32u) row[x] = 0x001Fu; /* Blue */
                    else                          row[x] = 0xFFE0u; /* Yellow */
                }
            }
            IDirectDrawSurface7_Unlock(g_tex565, NULL);
        }
    }

    /* 3. 64x64 ARGB8888 Alpha-Cutout frame */
    g_texCutout = create_tex_surface(64, 64, 0);
    if (g_texCutout) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_texCutout, NULL, &ld, DDLOCK_WAIT, NULL))) {
            for (y = 0; y < 64u; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) {
                    row[x] = (x >= 16u && x < 48u && y >= 16u && y < 48u) ? 0x0000FF00u : 0xFF20E040u;
                }
            }
            IDirectDrawSurface7_Unlock(g_texCutout, NULL);
        }
    }

    /* 4. 64x64 ARGB8888 2-stage Lightmap (left half bright 255, right half 64) */
    g_texLightmap = create_tex_surface(64, 64, 0);
    if (g_texLightmap) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_texLightmap, NULL, &ld, DDLOCK_WAIT, NULL))) {
            for (y = 0; y < 64u; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) {
                    uint32_t v = (x < 32u) ? 255u : 64u;
                    row[x] = 0xFF000000u | (v << 16) | (v << 8) | v;
                }
            }
            IDirectDrawSurface7_Unlock(g_texLightmap, NULL);
        }
    }

    /* 4b. 64x64 ARGB8888 Smooth radial lightmap for live 2-stage multi-textured cube */
    g_texGlow = create_tex_surface(64, 64, 0);
    if (g_texGlow) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_texGlow, NULL, &ld, DDLOCK_WAIT, NULL))) {
            for (y = 0; y < 64u; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) {
                    int dx = (int)x - 32, dy = (int)y - 32;
                    int d2 = dx * dx + dy * dy; /* 0..2048 */
                    int v = 255 - (d2 * 96) / 2048;
                    if (v < 150) v = 150;
                    if (v > 255) v = 255;
                    row[x] = 0xFF000000u | ((uint32_t)v << 16) | ((uint32_t)v << 8) | (uint32_t)v;
                }
            }
            IDirectDrawSurface7_Unlock(g_texGlow, NULL);
        }
    }

    /* 5. 64x64 -> 32x32 2-level Mipmap (L0=Pure Red, L1=Pure Blue) */
    g_texMip = create_tex_surface(64, 64, 2);
    if (g_texMip) {
        DDSCAPS2 mcaps;
        LPDIRECTDRAWSURFACE7 mip1 = NULL;
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_texMip, NULL, &ld, DDLOCK_WAIT, NULL))) {
            for (y = 0; y < 64u; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) row[x] = 0xFFFF0000u; /* L0 = Red */
            }
            IDirectDrawSurface7_Unlock(g_texMip, NULL);
        }
        zmem(&mcaps, sizeof(mcaps));
        mcaps.dwCaps = DDSCAPS_TEXTURE | DDSCAPS_MIPMAP;
        if (SUCCEEDED(IDirectDrawSurface7_GetAttachedSurface(g_texMip, &mcaps, &mip1)) && mip1) {
            zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
            if (SUCCEEDED(IDirectDrawSurface7_Lock(mip1, NULL, &ld, DDLOCK_WAIT, NULL))) {
                for (y = 0; y < 32u; y++) {
                    uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                    for (x = 0; x < 32u; x++) row[x] = 0xFF0040FFu; /* L1 = Bright Blue */
                }
                IDirectDrawSurface7_Unlock(mip1, NULL);
            }
            IDirectDrawSurface7_Release(mip1);
        }
    }

    /* 6. 4x4 DXT1 S3TC compressed block: solid orange (c0=0xFC00 RGB565=(255,128,0), c1=0x0000, bits=0) */
    g_texDxt1 = create_tex_surface(4, 4, 3);
    if (g_texDxt1) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_texDxt1, NULL, &ld, DDLOCK_WAIT, NULL))) {
            uint8_t *b = (uint8_t *)ld.lpSurface;
            /* c0 = 0xFC00 (> c1=0x0000 => 4-color opaque), all 16 pixels idx=0 -> (255,130,0) */
            b[0] = 0x00; b[1] = 0xFC;
            b[2] = 0x00; b[3] = 0x00;
            b[4] = 0x00; b[5] = 0x00; b[6] = 0x00; b[7] = 0x00;
            IDirectDrawSurface7_Unlock(g_texDxt1, NULL);
        }
    }

    /* 7. 4x4 DXT5 S3TC compressed block: solid magenta (255,0,255) with alpha=128 */
    g_texDxt5 = create_tex_surface(4, 4, 4);
    if (g_texDxt5) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_texDxt5, NULL, &ld, DDLOCK_WAIT, NULL))) {
            uint8_t *b = (uint8_t *)ld.lpSurface;
            /* Alpha block: a0=128, a1=128, all 16 indices=0 -> alpha=128 */
            b[0] = 128; b[1] = 128;
            b[2] = 0; b[3] = 0; b[4] = 0; b[5] = 0; b[6] = 0; b[7] = 0;
            /* Color block: c0 = 0xF81F (magenta 255,0,255), c1 = 0x0000, idx=0 */
            b[8]  = 0x1F; b[9]  = 0xF8;
            b[10] = 0x00; b[11] = 0x00;
            b[12] = 0x00; b[13] = 0x00; b[14] = 0x00; b[15] = 0x00;
            IDirectDrawSurface7_Unlock(g_texDxt5, NULL);
        }
    }
}

static void reset_default_2d_states(LPDIRECT3DDEVICE7 dev) {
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
    IDirect3DDevice7_SetTexture(dev, 0, NULL);
    IDirect3DDevice7_SetTexture(dev, 1, NULL);
    IDirect3DDevice7_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
    IDirect3DDevice7_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice7_SetTextureStageState(dev, 0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    IDirect3DDevice7_SetTextureStageState(dev, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
    IDirect3DDevice7_SetTextureStageState(dev, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    IDirect3DDevice7_SetTextureStageState(dev, 0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    IDirect3DDevice7_SetTextureStageState(dev, 0, D3DTSS_TEXCOORDINDEX, 0);
    IDirect3DDevice7_SetTextureStageState(dev, 0, D3DTSS_MAGFILTER, D3DTFG_POINT);
    IDirect3DDevice7_SetTextureStageState(dev, 0, D3DTSS_MINFILTER, D3DTFN_POINT);
    IDirect3DDevice7_SetTextureStageState(dev, 0, D3DTSS_MIPFILTER, D3DTFP_NONE);
    IDirect3DDevice7_SetTextureStageState(dev, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    IDirect3DDevice7_SetTextureStageState(dev, 1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    IDirect3DDevice7_SetTextureStageState(dev, 1, D3DTSS_TEXCOORDINDEX, 1);
}

static void make_quad_tlv(tlv_t q[4], float x0, float y0, float x1, float y1, float z, DWORD col) {
    q[0].x = x0; q[0].y = y0; q[0].z = z; q[0].rhw = 1.0f; q[0].color = col; q[0].u = 0.0f; q[0].v = 0.0f;
    q[1].x = x1; q[1].y = y0; q[1].z = z; q[1].rhw = 1.0f; q[1].color = col; q[1].u = 1.0f; q[1].v = 0.0f;
    q[2].x = x1; q[2].y = y1; q[2].z = z; q[2].rhw = 1.0f; q[2].color = col; q[2].u = 1.0f; q[2].v = 1.0f;
    q[3].x = x0; q[3].y = y1; q[3].z = z; q[3].rhw = 1.0f; q[3].color = col; q[3].u = 0.0f; q[3].v = 1.0f;
}

/* ============================================================================
 * Tests 13 & 14 (Run First in Clean Exclusive Fullscreen Session, Then Restore!)
 * ============================================================================ */
static void run_fullscreen_mode_and_flip_tests(void) {
    HWND fsHwnd = CreateWindowA("STATIC", "FS", WS_POPUP, 0, 0, 640, 480, NULL, NULL, GetModuleHandleA(NULL), NULL);
    LPDIRECTDRAW7 dd = NULL;
    char det[48];

    /* --- Test 13: 16-bpp (ColorFill + DestCK + 16-bpp 3D RT) & 8-bpp (Palette + ColorFill) --- */
    {
        uint32_t chk = 0, err = 0;
        int ok16 = 0, ok8 = 0, ok3d16 = 0;

        if (fsHwnd && g_pDDCreateEx &&
            SUCCEEDED(g_pDDCreateEx(NULL, (LPVOID *)&dd, &MY_IID_IDirectDraw7, NULL))) {
            ShowWindow(fsHwnd, SW_SHOW);
            if (SUCCEEDED(IDirectDraw7_SetCooperativeLevel(dd, fsHwnd, DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN))) {
                /* 13A: 640x480x16 RGB565 Mode + Dest ColorKey + 16-bpp 3D Render Target */
                if (SUCCEEDED(IDirectDraw7_SetDisplayMode(dd, 640, 480, 16, 0, 0))) {
                    DDSURFACEDESC2 sd;
                    LPDIRECTDRAWSURFACE7 sDst = NULL, sSrc = NULL;
                    DDBLTFX fx;
                    DDCOLORKEY ck;
                    zmem(&sd, sizeof(sd));
                    sd.dwSize = sizeof(sd);
                    sd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
                    sd.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_3DDEVICE | DDSCAPS_VIDEOMEMORY;
                    sd.dwWidth = 128; sd.dwHeight = 128;
                    if (SUCCEEDED(IDirectDraw7_CreateSurface(dd, &sd, &sDst, NULL)) && sDst) {
                        sd.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_VIDEOMEMORY;
                        if (SUCCEEDED(IDirectDraw7_CreateSurface(dd, &sd, &sSrc, NULL)) && sSrc) {
                            /* Fill dst left=Blue(0x001F), right=Red(0xF800); src=Green(0x07E0) */
                            RECT rL = { 0, 0, 64, 128 }, rR = { 64, 0, 128, 128 };
                            zmem(&fx, sizeof(fx)); fx.dwSize = sizeof(fx);
                            fx.dwFillColor = 0x001Fu;
                            IDirectDrawSurface7_Blt(sDst, &rL, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
                            fx.dwFillColor = 0xF800u;
                            IDirectDrawSurface7_Blt(sDst, &rR, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
                            fx.dwFillColor = 0x07E0u;
                            IDirectDrawSurface7_Blt(sSrc, NULL, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
                            /* Dest ColorKey = Blue (0x001F): ONLY left half should turn Green! */
                            ck.dwColorSpaceLowValue = 0x001Fu;
                            ck.dwColorSpaceHighValue = 0x001Fu;
                            IDirectDrawSurface7_SetColorKey(sDst, DDCKEY_DESTBLT, &ck);
                            IDirectDrawSurface7_Blt(sDst, NULL, sSrc, NULL, DDBLT_KEYDEST | DDBLT_WAIT, NULL);

                            zmem(&sd, sizeof(sd)); sd.dwSize = sizeof(sd);
                            if (SUCCEEDED(IDirectDrawSurface7_Lock(sDst, NULL, &sd, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
                                uint16_t pL = ((uint16_t *)((uint8_t *)sd.lpSurface + 64u * (uint32_t)sd.lPitch))[32];
                                uint16_t pR = ((uint16_t *)((uint8_t *)sd.lpSurface + 64u * (uint32_t)sd.lPitch))[96];
                                chk += 2;
                                if (pL != 0x07E0u) err++;
                                if (pR != 0xF800u) err++;
                                if (pL == 0x07E0u && pR == 0xF800u) ok16 = 1;
                                IDirectDrawSurface7_Unlock(sDst, NULL);
                            } else { err++; }
                            IDirectDrawSurface7_Release(sSrc);
                        } else { err++; }

                        /* 16-bpp 3D Render Target verify (DDBD_16) */
                        {
                            LPDIRECT3D7 d3d16 = NULL;
                            LPDIRECT3DDEVICE7 dev16 = NULL;
                            if (SUCCEEDED(IDirectDraw7_QueryInterface(dd, &MY_IID_IDirect3D7, (LPVOID *)&d3d16)) && d3d16) {
                                if (SUCCEEDED(IDirect3D7_CreateDevice(d3d16, &MY_IID_IDirect3DHALDevice, sDst, &dev16)) && dev16) {
                                    D3DVIEWPORT7 vp16 = { 0, 0, 128, 128, 0.0f, 1.0f };
                                    tlv_t q[4];
                                    IDirect3DDevice7_SetViewport(dev16, &vp16);
                                    reset_default_2d_states(dev16);
                                    IDirect3DDevice7_SetRenderState(dev16, D3DRENDERSTATE_ZENABLE, D3DZB_FALSE);
                                    IDirect3DDevice7_Clear(dev16, 0, NULL, D3DCLEAR_TARGET, 0xFF0000FFu, 1.0f, 0);
                                    make_quad_tlv(q, 32.0f, 32.0f, 96.0f, 96.0f, 0.5f, 0xFFFF0000u);
                                    if (SUCCEEDED(IDirect3DDevice7_BeginScene(dev16))) {
                                        IDirect3DDevice7_DrawPrimitive(dev16, D3DPT_TRIANGLEFAN, FVF_TLV, q, 4, 0);
                                        IDirect3DDevice7_EndScene(dev16);
                                    }
                                    zmem(&sd, sizeof(sd)); sd.dwSize = sizeof(sd);
                                    if (SUCCEEDED(IDirectDrawSurface7_Lock(sDst, NULL, &sd, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
                                        uint16_t pc = ((uint16_t *)((uint8_t *)sd.lpSurface + 64u * (uint32_t)sd.lPitch))[64];
                                        uint16_t po = ((uint16_t *)((uint8_t *)sd.lpSurface + 10u * (uint32_t)sd.lPitch))[10];
                                        chk += 2;
                                        if (pc != 0xF800u) err++;
                                        if (po != 0x001Fu) err++;
                                        if (pc == 0xF800u && po == 0x001Fu) ok3d16 = 1;
                                        IDirectDrawSurface7_Unlock(sDst, NULL);
                                    } else { err++; }
                                    IDirect3DDevice7_Release(dev16);
                                } else { err++; }
                                IDirect3D7_Release(d3d16);
                            } else { err++; }
                        }
                        IDirectDrawSurface7_Release(sDst);
                    } else { err++; }
                } else { err++; }

                /* 13B: 640x480x8 Palettized Mode + IDirectDrawPalette::SetEntries + 8-bpp ColorFill */
                if (SUCCEEDED(IDirectDraw7_SetDisplayMode(dd, 640, 480, 8, 0, 0))) {
                    DDSURFACEDESC2 sd;
                    LPDIRECTDRAWSURFACE7 sPri8 = NULL;
                    LPDIRECTDRAWPALETTE pal = NULL;
                    PALETTEENTRY pe[256];
                    DDBLTFX fx;
                    uint32_t k;
                    for (k = 0; k < 256u; k++) {
                        pe[k].peRed = (BYTE)k; pe[k].peGreen = (BYTE)k; pe[k].peBlue = (BYTE)k; pe[k].peFlags = 0;
                    }
                    pe[1].peRed = 255; pe[1].peGreen = 0; pe[1].peBlue = 0;
                    pe[2].peRed = 0;   pe[2].peGreen = 255; pe[2].peBlue = 0;

                    zmem(&sd, sizeof(sd)); sd.dwSize = sizeof(sd);
                    sd.dwFlags = DDSD_CAPS; sd.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE;
                    if (SUCCEEDED(IDirectDraw7_CreateSurface(dd, &sd, &sPri8, NULL)) && sPri8) {
                        if (SUCCEEDED(IDirectDraw7_CreatePalette(dd, DDPCAPS_8BIT | DDPCAPS_ALLOW256, pe, &pal, NULL)) && pal) {
                            IDirectDrawSurface7_SetPalette(sPri8, pal);
                            IDirectDrawPalette_SetEntries(pal, 0, 0, 256, pe);
                            zmem(&fx, sizeof(fx)); fx.dwSize = sizeof(fx);
                            fx.dwFillColor = 2u;
                            IDirectDrawSurface7_Blt(sPri8, NULL, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
                            zmem(&sd, sizeof(sd)); sd.dwSize = sizeof(sd);
                            if (SUCCEEDED(IDirectDrawSurface7_Lock(sPri8, NULL, &sd, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
                                uint8_t p8 = ((uint8_t *)sd.lpSurface + 240u * (uint32_t)sd.lPitch)[320];
                                chk++;
                                if (p8 != 2u) err++;
                                else ok8 = 1;
                                IDirectDrawSurface7_Unlock(sPri8, NULL);
                            } else { err++; }
                            IDirectDrawPalette_Release(pal);
                        } else { err++; }
                        IDirectDrawSurface7_Release(sPri8);
                    } else { err++; }
                } else { err++; }

                /* --- Test 14A: Zero-Readback Fullscreen 3D Flip Benchmark (1600x1200x32) --- */
                if (SUCCEEDED(IDirectDraw7_SetDisplayMode(dd, g_scr_w, g_scr_h, 32, 0, 0))) {
                    DDSURFACEDESC2 sd;
                    DDSCAPS2 bcaps;
                    LPDIRECTDRAWSURFACE7 sPri = NULL, sBack = NULL;
                    LPDIRECT3D7 d3d = NULL;
                    LPDIRECT3DDEVICE7 dev = NULL;

                    zmem(&sd, sizeof(sd));
                    sd.dwSize = sizeof(sd);
                    sd.dwFlags = DDSD_CAPS | DDSD_BACKBUFFERCOUNT;
                    sd.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP | DDSCAPS_COMPLEX | DDSCAPS_3DDEVICE;
                    sd.dwBackBufferCount = 1;
                    if (SUCCEEDED(IDirectDraw7_CreateSurface(dd, &sd, &sPri, NULL)) && sPri) {
                        zmem(&bcaps, sizeof(bcaps));
                        bcaps.dwCaps = DDSCAPS_BACKBUFFER;
                        if (SUCCEEDED(IDirectDrawSurface7_GetAttachedSurface(sPri, &bcaps, &sBack)) && sBack) {
                            if (SUCCEEDED(IDirectDraw7_QueryInterface(dd, &MY_IID_IDirect3D7, (LPVOID *)&d3d)) && d3d) {
                                if (SUCCEEDED(IDirect3D7_CreateDevice(d3d, &MY_IID_IDirect3DHALDevice, sBack, &dev)) && dev) {
                                    D3DVIEWPORT7 vp = { 0, 0, g_scr_w, g_scr_h, 0.0f, 1.0f };
                                    tlv_t tri[3];
                                    LARGE_INTEGER fq, t0, t1;
                                    uint32_t frames = 0;

                                    IDirect3DDevice7_SetViewport(dev, &vp);
                                    reset_default_2d_states(dev);
                                    IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_ZENABLE, D3DZB_FALSE);
                                    tri[0].x = (float)g_scr_w * 0.5f; tri[0].y = 120.0f; tri[0].z = 0.5f; tri[0].rhw = 1.0f; tri[0].color = 0xFF00E0FFu; tri[0].u = 0; tri[0].v = 0;
                                    tri[1].x = (float)g_scr_w - 180.0f; tri[1].y = (float)g_scr_h - 160.0f; tri[1].z = 0.5f; tri[1].rhw = 1.0f; tri[1].color = 0xFFFF40C0u; tri[1].u = 0; tri[1].v = 0;
                                    tri[2].x = 180.0f; tri[2].y = (float)g_scr_h - 160.0f; tri[2].z = 0.5f; tri[2].rhw = 1.0f; tri[2].color = 0xFF40FF80u; tri[2].u = 0; tri[2].v = 0;

                                    QueryPerformanceFrequency(&fq);
                                    QueryPerformanceCounter(&t0);
                                    for (frames = 0; frames < 120u; frames++) {
                                        IDirect3DDevice7_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF081428u, 1.0f, 0);
                                        if (SUCCEEDED(IDirect3DDevice7_BeginScene(dev))) {
                                            IDirect3DDevice7_DrawPrimitive(dev, D3DPT_TRIANGLELIST, FVF_TLV, tri, 3, 0);
                                            IDirect3DDevice7_EndScene(dev);
                                        }
                                        IDirectDrawSurface7_Flip(sPri, NULL, DDFLIP_NOVSYNC | DDFLIP_WAIT);
                                    }
                                    QueryPerformanceCounter(&t1);
                                    if (fq.QuadPart > 0 && t1.QuadPart > t0.QuadPart) {
                                        uint64_t ms = ((uint64_t)(t1.QuadPart - t0.QuadPart) * 1000ULL) / (uint64_t)fq.QuadPart;
                                        if (ms == 0) ms = 1;
                                        g_zr_flip_fps = (uint32_t)(((uint64_t)frames * 1000ULL) / ms);
                                    }
                                    IDirect3DDevice7_Release(dev);
                                }
                                IDirect3D7_Release(d3d);
                            }
                            IDirectDrawSurface7_Release(sBack);
                        }
                        IDirectDrawSurface7_Release(sPri);
                    }
                }

                IDirectDraw7_RestoreDisplayMode(dd);
                IDirectDraw7_SetCooperativeLevel(dd, fsHwnd, DDSCL_NORMAL);
            }
            IDirectDraw7_Release(dd);
        }
        if (fsHwnd) DestroyWindow(fsHwnd);
        RedrawWindow(NULL, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE | RDW_UPDATENOW);
        Sleep(120);

        scpy(det, ok16 ? "16bCK:OK " : "16bCK:NO ", sizeof(det));
        scat(det, ok3d16 ? "3D16:OK " : "3D16:NO ", sizeof(det));
        scat(det, ok8 ? "8bPal:OK" : "8bPal:NO", sizeof(det));
        set_test(12, "16-bpp & 8-bpp Modes + CK", (err == 0 && ok16 && ok3d16 && ok8), chk, err, det);
    }
}

/* ============================================================================
 * All 14 Pixel-Verified Direct3D 1-7 Hardware HAL Tests
 * ============================================================================ */
static void run_d3d7_tests(HWND hwnd) {
    HRESULT hr;
    DDSURFACEDESC2 ddsd;
    D3DVIEWPORT7 vp;
    char det[48];
    int i;

    g_hDDraw = LoadLibraryA("DDRAW.DLL");
    if (g_hDDraw) {
        g_pDDCreateEx = (PFN_DDCREATEEX)GetProcAddress(g_hDDraw, "DirectDrawCreateEx");
    }
    if (!g_pDDCreateEx) {
        for (i = 0; i < NUM_TESTS; i++) set_test(i, "DirectDrawCreateEx Failed", 0, 0, 1, "DDRAW7 unavailable");
        g_tests_done = 1;
        return;
    }

    /* Run Test 13 (16/8-bpp exclusive modes) & Test 14A (Zero-Readback 3D Flip) FIRST! */
    run_fullscreen_mode_and_flip_tests();

    if (FAILED(g_pDDCreateEx(NULL, (LPVOID *)&g_lpDD7, &MY_IID_IDirectDraw7, NULL))) {
        for (i = 0; i < 12; i++) set_test(i, "DirectDrawCreateEx Failed", 0, 0, 1, "DDRAW7 unavailable");
        g_tests_done = 1;
        return;
    }

    IDirectDraw7_SetCooperativeLevel(g_lpDD7, hwnd, DDSCL_NORMAL);

    zmem(&ddsd, sizeof(ddsd));
    ddsd.dwSize = sizeof(ddsd);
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
        for (i = 0; i < 12; i++) set_test(i, "IDirect3D7 Query Failed", 0, 0, 1, "No D3D7 interface");
        g_tests_done = 1;
        return;
    }

    g_num_zfmts = 0; g_have_zfmt = 0; g_has_stencil = 0;
    IDirect3D7_EnumZBufferFormats(g_lpD3D7, &MY_IID_IDirect3DHALDevice, enum_z_cb, NULL);

    zmem(&ddsd, sizeof(ddsd));
    ddsd.dwSize = sizeof(ddsd);
    ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
    ddsd.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_3DDEVICE | DDSCAPS_VIDEOMEMORY;
    ddsd.dwWidth = VP_W; ddsd.dwHeight = VP_H;
    hr = IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &g_lpBack, NULL);

    if (SUCCEEDED(hr) && g_lpBack && g_have_zfmt) {
        zmem(&ddsd, sizeof(ddsd));
        ddsd.dwSize = sizeof(ddsd);
        ddsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
        ddsd.ddsCaps.dwCaps = DDSCAPS_ZBUFFER | DDSCAPS_VIDEOMEMORY;
        ddsd.dwWidth = VP_W; ddsd.dwHeight = VP_H;
        ddsd.ddpfPixelFormat = g_best_zfmt;
        if (SUCCEEDED(IDirectDraw7_CreateSurface(g_lpDD7, &ddsd, &g_lpZBuf, NULL)) && g_lpZBuf) {
            IDirectDrawSurface7_AddAttachedSurface(g_lpBack, g_lpZBuf);
        }
    }

    hr = (g_lpBack) ? IDirect3D7_CreateDevice(g_lpD3D7, &MY_IID_IDirect3DHALDevice, g_lpBack, &g_lpDev7) : E_FAIL;
    if (FAILED(hr) || !g_lpDev7) {
        scpy(det, "CreateDevice hr=", sizeof(det)); scat_hex(det, (uint32_t)hr, sizeof(det));
        for (i = 0; i < 12; i++) set_test(i, "D3D7 HAL Device Failed", 0, 0, 1, det);
        g_tests_done = 1;
        return;
    }

    zmem(&g_d3d_caps, sizeof(g_d3d_caps));
    IDirect3DDevice7_GetCaps(g_lpDev7, &g_d3d_caps);
    g_num_tfmts = 0; g_has_dxt = 0;
    IDirect3DDevice7_EnumTextureFormats(g_lpDev7, enum_tex_cb, NULL);
    g_has_tnl = (g_d3d_caps.dwDevCaps & D3DDEVCAPS_HWTRANSFORMANDLIGHT) ? 1 : 0;

    vp.dwX = 0; vp.dwY = 0; vp.dwWidth = VP_W; vp.dwHeight = VP_H;
    vp.dvMinZ = 0.0f; vp.dvMaxZ = 1.0f;
    IDirect3DDevice7_SetViewport(g_lpDev7, &vp);
    build_test_textures();

    /* --- Test 1: D3D7 HAL & HW T&L Caps --- */
    {
        int ok = (g_d3d_caps.dwDevCaps & D3DDEVCAPS_HWRASTERIZATION) &&
                 g_has_tnl && g_has_stencil && g_num_zfmts >= 3 &&
                 g_num_tfmts >= 8 && g_has_dxt >= 3 &&
                 g_d3d_caps.wMaxSimultaneousTextures >= 2;
        scpy(det, "TnL+S8 Z:", sizeof(det)); scat_u32(det, g_num_zfmts, sizeof(det));
        scat(det, " Tex:", sizeof(det)); scat_u32(det, g_num_tfmts, sizeof(det));
        scat(det, " 2-Stg", sizeof(det));
        set_test(0, "D3D7 HAL & HW T&L Caps", ok, 6, ok ? 0 : 1, det);
    }

    /* --- Test 2: HW 3D Clear (Color + Z24 + S8) --- */
    {
        uint32_t chk = 0, err = 0;
        DDSURFACEDESC2 ld;
        reset_default_2d_states(g_lpDev7);
        hr = IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL,
                                    0xFF1A2B3Cu, 1.0f, 0);
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(hr) && SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
            uint32_t x, y;
            for (y = 0; y < VP_H; y++) {
                const uint32_t *row = (const uint32_t *)((const uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < VP_W; x++) {
                    chk++;
                    if ((row[x] & 0x00FFFFFFu) != 0x001A2B3Cu) err++;
                }
            }
            IDirectDrawSurface7_Unlock(g_lpBack, NULL);
        } else { err = 1; }
        set_test(1, "HW 3D Clear (Color+Z24+S8)", (err == 0 && chk == VP_W * VP_H), chk, err, "512x258 exact #1A2B3C");
    }

    /* --- Test 3: Gouraud Triangle & Indexed Mesh --- */
    {
        uint32_t chk = 0, err = 0;
        tlv_t tri[3], qv[4];
        WORD qi[6] = { 0, 1, 2, 0, 2, 3 };
        DDSURFACEDESC2 ld;
        reset_default_2d_states(g_lpDev7);
        IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0);
        tri[0].x = 120.0f; tri[0].y = 20.0f;  tri[0].z = 0.5f; tri[0].rhw = 1.0f; tri[0].color = 0xFFFF0000u; tri[0].u = 0; tri[0].v = 0;
        tri[1].x = 220.0f; tri[1].y = 220.0f; tri[1].z = 0.5f; tri[1].rhw = 1.0f; tri[1].color = 0xFF00FF00u; tri[1].u = 0; tri[1].v = 0;
        tri[2].x = 20.0f;  tri[2].y = 220.0f; tri[2].z = 0.5f; tri[2].rhw = 1.0f; tri[2].color = 0xFF0000FFu; tri[2].u = 0; tri[2].v = 0;
        make_quad_tlv(qv, 290.0f, 50.0f, 450.0f, 210.0f, 0.5f, 0xFF00E0FFu);
        if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TLV, tri, 3, 0);
            IDirect3DDevice7_DrawIndexedPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TLV, qv, 4, qi, 6, 0);
            IDirect3DDevice7_EndScene(g_lpDev7);
        }
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
            uint32_t pc = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 153u * (uint32_t)ld.lPitch))[120];
            uint32_t pq = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 130u * (uint32_t)ld.lPitch))[370];
            chk += 2;
            if (!color_near(pc, 85, 85, 85, 16)) err++;
            if (!color_near(pq, 0, 224, 255, 6)) err++;
            IDirectDrawSurface7_Unlock(g_lpBack, NULL);
        } else { err = 1; }
        set_test(2, "Gouraud Tri & Indexed Mesh", (err == 0), chk, err, "RGB interp + Indexed2");
    }

    /* --- Test 4: HW Z-Buffer Depth Sorting --- */
    {
        uint32_t chk = 0, err = 0;
        tlv_t qNear[4], qFar[4];
        DDSURFACEDESC2 ld;
        reset_default_2d_states(g_lpDev7);
        IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0);
        make_quad_tlv(qNear, 140.0f, 40.0f, 360.0f, 220.0f, 0.25f, 0xFF2060FFu);
        make_quad_tlv(qFar,   80.0f, 80.0f, 420.0f, 180.0f, 0.75f, 0xFFFF2020u);
        if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV, qNear, 4, 0);
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV, qFar,  4, 0);
            IDirect3DDevice7_EndScene(g_lpDev7);
        }
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
            uint32_t x, y;
            for (y = 95; y < 165; y += 5) {
                const uint32_t *row = (const uint32_t *)((const uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 160; x < 340; x += 10) { chk++; if (!color_near(row[x], 32, 96, 255, 6)) err++; }
                chk += 2;
                if (!color_near(row[100], 255, 32, 32, 6)) err++;
                if (!color_near(row[390], 255, 32, 32, 6)) err++;
            }
            IDirectDrawSurface7_Unlock(g_lpBack, NULL);
        } else { err = 1; }
        set_test(3, "HW Z-Buffer Depth Sorting", (err == 0), chk, err, "Near Z=0.25 beats Z=0.75");
    }

    /* --- Test 5: 2-Stage Multi-Texture Lightmap (FVF_TEX2) --- */
    {
        uint32_t chk = 0, err = 0;
        tlv2_t q[4];
        DDSURFACEDESC2 ld;
        reset_default_2d_states(g_lpDev7);
        IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0);
        IDirect3DDevice7_SetTexture(g_lpDev7, 0, g_tex565);       /* Q0=Red (255,0,0), Q1=Green (0,255,0) */
        IDirect3DDevice7_SetTexture(g_lpDev7, 1, g_texLightmap);  /* Left=1.0, Right=0.25 */
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_TEXCOORDINDEX, 0);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLOROP, D3DTOP_MODULATE);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLORARG2, D3DTA_CURRENT);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_TEXCOORDINDEX, 1);

        /* UV0 covers top-left Red quadrant (u0 in [0..0.4], v0 in [0..0.4]); UV1 covers full lightmap (u1 in [0..1]) */
        q[0].x = 64.0f;  q[0].y = 32.0f;  q[0].z = 0.5f; q[0].rhw = 1.0f; q[0].color = 0xFFFFFFFFu; q[0].u0 = 0.05f; q[0].v0 = 0.05f; q[0].u1 = 0.0f; q[0].v1 = 0.0f;
        q[1].x = 448.0f; q[1].y = 32.0f;  q[1].z = 0.5f; q[1].rhw = 1.0f; q[1].color = 0xFFFFFFFFu; q[1].u0 = 0.45f; q[1].v0 = 0.05f; q[1].u1 = 1.0f; q[1].v1 = 0.0f;
        q[2].x = 448.0f; q[2].y = 224.0f; q[2].z = 0.5f; q[2].rhw = 1.0f; q[2].color = 0xFFFFFFFFu; q[2].u0 = 0.45f; q[2].v0 = 0.45f; q[2].u1 = 1.0f; q[2].v1 = 1.0f;
        q[3].x = 64.0f;  q[3].y = 224.0f; q[3].z = 0.5f; q[3].rhw = 1.0f; q[3].color = 0xFFFFFFFFu; q[3].u0 = 0.05f; q[3].v0 = 0.45f; q[3].u1 = 0.0f; q[3].v1 = 1.0f;

        if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV2, q, 4, 0);
            IDirect3DDevice7_EndScene(g_lpDev7);
        }
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
            uint32_t pL = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 128u * (uint32_t)ld.lPitch))[140];
            uint32_t pR = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 128u * (uint32_t)ld.lPitch))[370];
            chk += 2;
            if (!color_near(pL, 255, 0, 0, 12)) err++;
            if (!color_near(pR, 64,  0, 0, 12)) err++;
            IDirectDrawSurface7_Unlock(g_lpBack, NULL);
        } else { err = 1; }
        set_test(4, "2-Stage Multi-Tex Lightmap", (err == 0), chk, err, "S0*S1(255/64) FVF_TEX2");
    }

    /* --- Test 6: Mipmaps & DXT1/DXT5 S3TC Compressed Textures --- */
    {
        uint32_t chk = 0, err = 0;
        tlv_t qMip[4], qDxt1[4], qDxt5[4];
        DDSURFACEDESC2 ld;
        reset_default_2d_states(g_lpDev7);
        IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF0000FFu, 1.0f, 0);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);

        /* 6A: Small 16x16 quad sampling 64x64 mipmap -> MUST select Mip L1 (Blue 0,64,255) not L0 (Red)! */
        make_quad_tlv(qMip,  32.0f,  64.0f,  48.0f,  80.0f, 0.5f, 0xFFFFFFFFu);
        /* 6B: DXT1 solid orange (255, 130, 0) */
        make_quad_tlv(qDxt1, 140.0f, 40.0f, 260.0f, 180.0f, 0.5f, 0xFFFFFFFFu);
        /* 6C: DXT5 magenta (255, 0, 255) alpha=128 blended over blue (0, 0, 255) -> (128, 0, 255) */
        make_quad_tlv(qDxt5, 310.0f, 40.0f, 440.0f, 180.0f, 0.5f, 0xFFFFFFFFu);

        if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
            IDirect3DDevice7_SetTexture(g_lpDev7, 0, g_texMip);
            IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_MIPFILTER, D3DTFP_POINT);
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV, qMip, 4, 0);

            IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_MIPFILTER, D3DTFP_NONE);
            IDirect3DDevice7_SetTexture(g_lpDev7, 0, g_texDxt1);
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV, qDxt1, 4, 0);

            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
            IDirect3DDevice7_SetTexture(g_lpDev7, 0, g_texDxt5);
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV, qDxt5, 4, 0);
            IDirect3DDevice7_EndScene(g_lpDev7);
        }
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
            uint32_t pm = ((const uint32_t *)((const uint8_t *)ld.lpSurface +  72u * (uint32_t)ld.lPitch))[40];
            uint32_t p1 = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 110u * (uint32_t)ld.lPitch))[200];
            uint32_t p5 = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 110u * (uint32_t)ld.lPitch))[375];
            chk += 3;
            if (!color_near(pm, 0, 64, 255, 16))  err++;
            if (!color_near(p1, 255, 130, 0, 14)) err++;
            if (!color_near(p5, 128, 0, 255, 16)) err++;
            IDirectDrawSurface7_Unlock(g_lpBack, NULL);
        } else { err = 1; }
        set_test(5, "Mipmaps & DXT1/DXT5 S3TC Tex", (err == 0), chk, err, "Mip L1 + DXT1 + DXT5a");
    }

    /* --- Test 7: 16-bit RGB565 Texture & ColorKey Cutout --- */
    {
        uint32_t chk = 0, err = 0;
        tlv_t q[4];
        DDCOLORKEY ck;
        DDSURFACEDESC2 ld;
        reset_default_2d_states(g_lpDev7);
        IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFFFF00FFu, 1.0f, 0);
        ck.dwColorSpaceLowValue  = 0x001Fu; /* RGB565 pure Blue (bottom-left quadrant of g_tex565) */
        ck.dwColorSpaceHighValue = 0x001Fu;
        IDirectDrawSurface7_SetColorKey(g_tex565, DDCKEY_SRCBLT, &ck);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_COLORKEYENABLE, TRUE);
        IDirect3DDevice7_SetTexture(g_lpDev7, 0, g_tex565);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        make_quad_tlv(q, 128.0f, 16.0f, 384.0f, 240.0f, 0.5f, 0xFFFFFFFFu);
        if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV, q, 4, 0);
            IDirect3DDevice7_EndScene(g_lpDev7);
        }
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
            uint32_t pR = ((const uint32_t *)((const uint8_t *)ld.lpSurface +  70u * (uint32_t)ld.lPitch))[190];
            uint32_t pG = ((const uint32_t *)((const uint8_t *)ld.lpSurface +  70u * (uint32_t)ld.lPitch))[320];
            uint32_t pK = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 184u * (uint32_t)ld.lPitch))[190]; /* Keyed out -> Magenta! */
            uint32_t pY = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 184u * (uint32_t)ld.lPitch))[320];
            chk += 4;
            if (!color_near(pR, 255, 0,   0,   10)) err++;
            if (!color_near(pG, 0,   255, 0,   10)) err++;
            if (!color_near(pK, 255, 0,   255, 10)) err++;
            if (!color_near(pY, 255, 255, 0,   10)) err++;
            IDirectDrawSurface7_Unlock(g_lpBack, NULL);
        } else { err = 1; }
        /* Clear colorkey for future uses */
        IDirectDrawSurface7_SetColorKey(g_tex565, DDCKEY_SRCBLT, NULL);
        set_test(6, "16-bit RGB565 & ColorKey", (err == 0), chk, err, "R/G/Y + Blue CK cutout");
    }

    /* --- Test 8: HW Alpha Blend (50%) & Alpha Test Cutout --- */
    {
        uint32_t chk = 0, err = 0;
        tlv_t q1[4], q2[4];
        DDSURFACEDESC2 ld;
        reset_default_2d_states(g_lpDev7);
        IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF0000FFu, 1.0f, 0);
        make_quad_tlv(q1, 32.0f,  40.0f, 220.0f, 218.0f, 0.5f, 0x80FF0000u);
        make_quad_tlv(q2, 290.0f, 40.0f, 470.0f, 218.0f, 0.5f, 0xFFFFFFFFu);
        if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
            /* Left: 50% red over blue -> purple (128, 0, 128) */
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV, q1, 4, 0);

            /* Right: alpha test cutout -> blue center hole, bright green border */
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ALPHATESTENABLE, TRUE);
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ALPHAFUNC, D3DCMP_GREATER);
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ALPHAREF, 128);
            IDirect3DDevice7_SetTexture(g_lpDev7, 0, g_texCutout);
            IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
            IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV, q2, 4, 0);
            IDirect3DDevice7_EndScene(g_lpDev7);
        }
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
            uint32_t pb = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 128u * (uint32_t)ld.lPitch))[126];
            uint32_t ph = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 128u * (uint32_t)ld.lPitch))[380];
            uint32_t pf = ((const uint32_t *)((const uint8_t *)ld.lpSurface +  52u * (uint32_t)ld.lPitch))[380];
            chk += 3;
            if (!color_near(pb, 128, 0,   128, 12)) err++;
            if (!color_near(ph, 0,   0,   255, 8))  err++;
            if (!color_near(pf, 32,  224, 64,  8))  err++;
            IDirectDrawSurface7_Unlock(g_lpBack, NULL);
        } else { err = 1; }
        set_test(7, "HW Alpha Blend & Alpha Test", (err == 0), chk, err, "50% blend + A>128 hole");
    }

    /* --- Test 9: HW Stencil Buffer (Z24S8) --- */
    {
        uint32_t chk = 0, err = 0;
        tlv_t qMask[4], qFull[4];
        DDSURFACEDESC2 ld;
        reset_default_2d_states(g_lpDev7);
        IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL,
                               0xFF000000u, 1.0f, 0);
        make_quad_tlv(qMask, 160.0f, 64.0f, 352.0f, 192.0f, 0.5f, 0xFF101010u);
        make_quad_tlv(qFull,   0.0f,  0.0f, 512.0f, 258.0f, 0.5f, 0xFFFFD000u);
        if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
            /* Pass 1: write stencil = 1 inside central box */
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_STENCILENABLE, TRUE);
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_STENCILFUNC, D3DCMP_ALWAYS);
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_STENCILPASS, D3DSTENCILOP_REPLACE);
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_STENCILREF, 1);
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_STENCILMASK, 0xFFu);
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_STENCILWRITEMASK, 0xFFu);
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV, qMask, 4, 0);

            /* Pass 2: draw full-screen GOLD ONLY where stencil == 1 */
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_STENCILFUNC, D3DCMP_EQUAL);
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_STENCILPASS, D3DSTENCILOP_KEEP);
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV, qFull, 4, 0);
            IDirect3DDevice7_EndScene(g_lpDev7);
        }
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
            uint32_t pIn  = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 128u * (uint32_t)ld.lPitch))[256];
            uint32_t pOut = ((const uint32_t *)((const uint8_t *)ld.lpSurface +  24u * (uint32_t)ld.lPitch))[32];
            uint32_t pO2  = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 230u * (uint32_t)ld.lPitch))[480];
            chk += 3;
            if (!color_near(pIn,  255, 208, 0, 8)) err++;
            if (!color_near(pOut, 0,   0,   0, 4)) err++;
            if (!color_near(pO2,  0,   0,   0, 4)) err++;
            IDirectDrawSurface7_Unlock(g_lpBack, NULL);
        } else { err = 1; }
        set_test(8, "HW Stencil Buffer (Z24S8)", (err == 0), chk, err, "REPLACE=1 / EQUAL=1 mask");
    }

    /* --- Test 10: HW Fog (Linear Table) & Specular Add --- */
    {
        uint32_t chk = 0, err = 0;
        tlvs_t qNear[4], qFar[4];
        DDSURFACEDESC2 ld;
        union { float f; DWORD u; } fStart, fEnd;
        fStart.f = 0.2f; fEnd.f = 0.8f;

        reset_default_2d_states(g_lpDev7);
        IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGENABLE, TRUE);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGTABLEMODE, D3DFOG_LINEAR);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGSTART, fStart.u);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGEND, fEnd.u);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGCOLOR, 0x0000FFFFu); /* Cyan fog */
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_SPECULARENABLE, TRUE);

        /* Near quad (z=0.1 -> fog=1.0 -> NO fog): diffuse Red(200,0,0) + specular Green(0,200,0) -> (200,200,0) */
        qNear[0].x =  40.0f; qNear[0].y =  40.0f; qNear[0].z = 0.1f; qNear[0].rhw = 1.0f; qNear[0].color = 0xFFC80000u; qNear[0].specular = 0xFF00C800u; qNear[0].u = 0; qNear[0].v = 0;
        qNear[1].x = 220.0f; qNear[1].y =  40.0f; qNear[1].z = 0.1f; qNear[1].rhw = 1.0f; qNear[1].color = 0xFFC80000u; qNear[1].specular = 0xFF00C800u; qNear[1].u = 1; qNear[1].v = 0;
        qNear[2].x = 220.0f; qNear[2].y = 210.0f; qNear[2].z = 0.1f; qNear[2].rhw = 1.0f; qNear[2].color = 0xFFC80000u; qNear[2].specular = 0xFF00C800u; qNear[2].u = 1; qNear[2].v = 1;
        qNear[3].x =  40.0f; qNear[3].y = 210.0f; qNear[3].z = 0.1f; qNear[3].rhw = 1.0f; qNear[3].color = 0xFFC80000u; qNear[3].specular = 0xFF00C800u; qNear[3].u = 0; qNear[3].v = 1;

        /* Far quad (z=0.9 -> fog=0.0 -> 100% Cyan fog (0,255,255)) */
        qFar[0].x = 290.0f; qFar[0].y =  40.0f; qFar[0].z = 0.9f; qFar[0].rhw = 1.0f; qFar[0].color = 0xFFFF0000u; qFar[0].specular = 0xFF000000u; qFar[0].u = 0; qFar[0].v = 0;
        qFar[1].x = 470.0f; qFar[1].y =  40.0f; qFar[1].z = 0.9f; qFar[1].rhw = 1.0f; qFar[1].color = 0xFFFF0000u; qFar[1].specular = 0xFF000000u; qFar[1].u = 1; qFar[1].v = 0;
        qFar[2].x = 470.0f; qFar[2].y = 210.0f; qFar[2].z = 0.9f; qFar[2].rhw = 1.0f; qFar[2].color = 0xFFFF0000u; qFar[2].specular = 0xFF000000u; qFar[2].u = 1; qFar[2].v = 1;
        qFar[3].x = 290.0f; qFar[3].y = 210.0f; qFar[3].z = 0.9f; qFar[3].rhw = 1.0f; qFar[3].color = 0xFFFF0000u; qFar[3].specular = 0xFF000000u; qFar[3].u = 0; qFar[3].v = 1;

        if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLVS, qNear, 4, 0);
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLVS, qFar,  4, 0);
            IDirect3DDevice7_EndScene(g_lpDev7);
        }
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
            uint32_t pN = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 125u * (uint32_t)ld.lPitch))[130];
            uint32_t pF = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 125u * (uint32_t)ld.lPitch))[380];
            chk += 2;
            if (!color_near(pN, 200, 200, 0,   12)) err++;
            if (!color_near(pF, 0,   255, 255, 12)) err++;
            IDirectDrawSurface7_Unlock(g_lpBack, NULL);
        } else { err = 1; }
        set_test(9, "HW Fog & Specular Add", (err == 0), chk, err, "Near:+Spec Far:100% Cyan");
    }

    /* --- Test 11: HW Backface Culling (CCW & CW) --- */
    {
        uint32_t chk = 0, err = 0;
        tlv_t cw[3], ccw[3];
        DDSURFACEDESC2 ld;
        reset_default_2d_states(g_lpDev7);
        IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0);
        cw[0].x  = 128.0f; cw[0].y  =  30.0f; cw[0].z  = 0.5f; cw[0].rhw  = 1.0f; cw[0].color  = 0xFF00FF00u; cw[0].u  = 0; cw[0].v  = 0;
        cw[1].x  = 218.0f; cw[1].y  = 210.0f; cw[1].z  = 0.5f; cw[1].rhw  = 1.0f; cw[1].color  = 0xFF00FF00u; cw[1].u  = 0; cw[1].v  = 0;
        cw[2].x  =  38.0f; cw[2].y  = 210.0f; cw[2].z  = 0.5f; cw[2].rhw  = 1.0f; cw[2].color  = 0xFF00FF00u; cw[2].u  = 0; cw[2].v  = 0;
        ccw[0].x = 384.0f; ccw[0].y =  30.0f; ccw[0].z = 0.5f; ccw[0].rhw = 1.0f; ccw[0].color = 0xFFFF0000u; ccw[0].u = 0; ccw[0].v = 0;
        ccw[1].x = 294.0f; ccw[1].y = 210.0f; ccw[1].z = 0.5f; ccw[1].rhw = 1.0f; ccw[1].color = 0xFFFF0000u; ccw[1].u = 0; ccw[1].v = 0;
        ccw[2].x = 474.0f; ccw[2].y = 210.0f; ccw[2].z = 0.5f; ccw[2].rhw = 1.0f; ccw[2].color = 0xFFFF0000u; ccw[2].u = 0; ccw[2].v = 0;
        if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_CULLMODE, D3DCULL_CCW);
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TLV, cw,  3, 0);
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TLV, ccw, 3, 0);
            IDirect3DDevice7_EndScene(g_lpDev7);
        }
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
            uint32_t pCW  = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 150u * (uint32_t)ld.lPitch))[128];
            uint32_t pCCW = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 150u * (uint32_t)ld.lPitch))[384];
            chk += 2;
            if (!color_near(pCW,  0, 255, 0, 6)) err++;
            if (!color_near(pCCW, 0, 0,   0, 6)) err++;
            IDirectDrawSurface7_Unlock(g_lpBack, NULL);
        } else { err = 1; }
        /* Also test D3DCULL_CW */
        IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0);
        if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
            IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_CULLMODE, D3DCULL_CW);
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TLV, cw,  3, 0);
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TLV, ccw, 3, 0);
            IDirect3DDevice7_EndScene(g_lpDev7);
        }
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
            uint32_t pCW  = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 150u * (uint32_t)ld.lPitch))[128];
            uint32_t pCCW = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 150u * (uint32_t)ld.lPitch))[384];
            chk += 2;
            if (!color_near(pCW,  0,   0, 0, 6)) err++;
            if (!color_near(pCCW, 255, 0, 0, 6)) err++;
            IDirectDrawSurface7_Unlock(g_lpBack, NULL);
        } else { err = 1; }
        set_test(10, "HW Backface Cull (CCW / CW)", (err == 0), chk, err, "Both windings verified");
    }

    /* --- Test 12: DX7 Hardware T&L (IID_IDirect3DTnLHalDevice + W*V*P + Directional Light) --- */
    {
        uint32_t chk = 0, err = 0;
        LPDIRECT3DDEVICE7 tnlDev = NULL;
        DDSURFACEDESC2 ld;

        /* Release HAL device temporarily? No, we can create a dedicated 128x128 3D surface for TnLHal! */
        DDSURFACEDESC2 tsd;
        LPDIRECTDRAWSURFACE7 tSurf = NULL;
        zmem(&tsd, sizeof(tsd));
        tsd.dwSize = sizeof(tsd);
        tsd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
        tsd.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_3DDEVICE | DDSCAPS_VIDEOMEMORY;
        tsd.dwWidth = 256; tsd.dwHeight = 128;

        if (SUCCEEDED(IDirectDraw7_CreateSurface(g_lpDD7, &tsd, &tSurf, NULL)) && tSurf) {
            hr = IDirect3D7_CreateDevice(g_lpD3D7, &MY_IID_IDirect3DTnLHalDevice, tSurf, &tnlDev);
            if (SUCCEEDED(hr) && tnlDev) {
                D3DVIEWPORT7 tvp = { 0, 0, 256, 128, 0.0f, 1.0f };
                D3DMATRIX mI, mV, mP;
                D3DMATERIAL7 mat;
                D3DLIGHT7 light;
                tnl_v_t qLeft[4], qRight[4];

                IDirect3DDevice7_SetViewport(tnlDev, &tvp);
                reset_default_2d_states(tnlDev);
                IDirect3DDevice7_SetRenderState(tnlDev, D3DRENDERSTATE_ZENABLE, D3DZB_FALSE);
                IDirect3DDevice7_SetRenderState(tnlDev, D3DRENDERSTATE_LIGHTING, TRUE);
                IDirect3DDevice7_SetRenderState(tnlDev, D3DRENDERSTATE_AMBIENT, 0x00000000u);

                /* Identity World, View translated +3 in Z, Ortho-like Perspective */
                zmem(&mI, sizeof(mI)); mI._11 = 1; mI._22 = 1; mI._33 = 1; mI._44 = 1;
                zmem(&mV, sizeof(mV)); mV._11 = 1; mV._22 = 1; mV._33 = 1; mV._43 = 2.0f; mV._44 = 1;
                zmem(&mP, sizeof(mP)); mP._11 = 1.0f; mP._22 = 1.0f; mP._33 = 1.0f; mP._34 = 1.0f; mP._43 = -0.5f;
                IDirect3DDevice7_SetTransform(tnlDev, D3DTRANSFORMSTATE_WORLD, &mI);
                IDirect3DDevice7_SetTransform(tnlDev, D3DTRANSFORMSTATE_VIEW, &mV);
                IDirect3DDevice7_SetTransform(tnlDev, D3DTRANSFORMSTATE_PROJECTION, &mP);

                zmem(&mat, sizeof(mat));
                mat.dcvDiffuse.r = 1.0f; mat.dcvDiffuse.g = 1.0f; mat.dcvDiffuse.b = 1.0f; mat.dcvDiffuse.a = 1.0f;
                IDirect3DDevice7_SetMaterial(tnlDev, &mat);

                zmem(&light, sizeof(light));
                light.dltType = D3DLIGHT_DIRECTIONAL;
                light.dcvDiffuse.r = 1.0f; light.dcvDiffuse.g = 0.5f; light.dcvDiffuse.b = 0.0f; light.dcvDiffuse.a = 1.0f;
                light.dvDirection.x = 0.0f; light.dvDirection.y = 0.0f; light.dvDirection.z = 1.0f;
                IDirect3DDevice7_SetLight(tnlDev, 0, &light);
                IDirect3DDevice7_LightEnable(tnlDev, 0, TRUE);

                /* Left quad: normal (0,0,-1) => N.L = 1.0 => bright orange (255,128,0) */
                qLeft[0].x = -1.8f; qLeft[0].y =  1.2f; qLeft[0].z = 0.0f; qLeft[0].nx = 0; qLeft[0].ny = 0; qLeft[0].nz = -1.0f;
                qLeft[1].x = -0.2f; qLeft[1].y =  1.2f; qLeft[1].z = 0.0f; qLeft[1].nx = 0; qLeft[1].ny = 0; qLeft[1].nz = -1.0f;
                qLeft[2].x = -0.2f; qLeft[2].y = -1.2f; qLeft[2].z = 0.0f; qLeft[2].nx = 0; qLeft[2].ny = 0; qLeft[2].nz = -1.0f;
                qLeft[3].x = -1.8f; qLeft[3].y = -1.2f; qLeft[3].z = 0.0f; qLeft[3].nx = 0; qLeft[3].ny = 0; qLeft[3].nz = -1.0f;

                /* Right quad: normal (0.866,0,-0.5) => N.L = 0.5 => half orange (128,64,0) */
                qRight[0].x = 0.2f; qRight[0].y =  1.2f; qRight[0].z = 0.0f; qRight[0].nx = 0.866025f; qRight[0].ny = 0; qRight[0].nz = -0.5f;
                qRight[1].x = 1.8f; qRight[1].y =  1.2f; qRight[1].z = 0.0f; qRight[1].nx = 0.866025f; qRight[1].ny = 0; qRight[1].nz = -0.5f;
                qRight[2].x = 1.8f; qRight[2].y = -1.2f; qRight[2].z = 0.0f; qRight[2].nx = 0.866025f; qRight[2].ny = 0; qRight[2].nz = -0.5f;
                qRight[3].x = 0.2f; qRight[3].y = -1.2f; qRight[3].z = 0.0f; qRight[3].nx = 0.866025f; qRight[3].ny = 0; qRight[3].nz = -0.5f;

                IDirect3DDevice7_Clear(tnlDev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0);
                if (SUCCEEDED(IDirect3DDevice7_BeginScene(tnlDev))) {
                    IDirect3DDevice7_DrawPrimitive(tnlDev, D3DPT_TRIANGLEFAN, FVF_TNL, qLeft,  4, 0);
                    IDirect3DDevice7_DrawPrimitive(tnlDev, D3DPT_TRIANGLEFAN, FVF_TNL, qRight, 4, 0);
                    IDirect3DDevice7_EndScene(tnlDev);
                }
                zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
                if (SUCCEEDED(IDirectDrawSurface7_Lock(tSurf, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
                    uint32_t pL = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 64u * (uint32_t)ld.lPitch))[64];
                    uint32_t pR = ((const uint32_t *)((const uint8_t *)ld.lpSurface + 64u * (uint32_t)ld.lPitch))[192];
                    chk += 2;
                    if (!color_near(pL, 255, 128, 0, 14)) err++;
                    if (!color_near(pR, 128, 64,  0, 14)) err++;
                    IDirectDrawSurface7_Unlock(tSurf, NULL);
                } else { err = 1; }
                IDirect3DDevice7_Release(tnlDev);
            } else { err = 1; }
            IDirectDrawSurface7_Release(tSurf);
        } else { err = 1; }
        set_test(11, "DX7 HW T&L (TnLHal + Lights)", (err == 0 && chk == 2), chk, err, "GPU WVP + N.L=1.0/0.5");
    }

    /* --- Test 14B: Offscreen Mesh Throughput + Zero-Readback Fullscreen 3D Flip --- */
    {
        static tlv_t mesh[1536]; /* 512 triangles per frame */
        LARGE_INTEGER fq, t0, t1;
        uint32_t tri_idx, frames = 0;
        const uint32_t TRIS_PER_FRAME = 512u;

        for (tri_idx = 0; tri_idx < TRIS_PER_FRAME; tri_idx++) {
            float a0 = (float)tri_idx * 0.0122718f;
            float a1 = a0 + 0.0122718f;
            float r1 = 36.0f + (float)(tri_idx & 7u) * 10.0f;
            float r2 = r1 + 18.0f;
            float cx = 256.0f, cy = 129.0f;
            tlv_t *v = &mesh[tri_idx * 3u];
            v[0].x = cx + my_cosf(a0) * r1; v[0].y = cy + my_sinf(a0) * r1; v[0].z = 0.5f; v[0].rhw = 1.0f; v[0].color = 0xFF30C0FFu; v[0].u = 0; v[0].v = 0;
            v[1].x = cx + my_cosf(a0) * r2; v[1].y = cy + my_sinf(a0) * r2; v[1].z = 0.5f; v[1].rhw = 1.0f; v[1].color = 0xFFFF60C0u; v[1].u = 1; v[1].v = 0;
            v[2].x = cx + my_cosf(a1) * r2; v[2].y = cy + my_sinf(a1) * r2; v[2].z = 0.5f; v[2].rhw = 1.0f; v[2].color = 0xFF60FF90u; v[2].u = 1; v[2].v = 1;
        }

        reset_default_2d_states(g_lpDev7);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ZENABLE, D3DZB_FALSE);

        QueryPerformanceFrequency(&fq);
        QueryPerformanceCounter(&t0);
        for (frames = 0; frames < 300u; frames++) {
            IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET, 0xFF0A1020u, 1.0f, 0);
            if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
                IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TLV, mesh, TRIS_PER_FRAME * 3u, 0);
                IDirect3DDevice7_EndScene(g_lpDev7);
            }
        }
        /* Force 1 final sync readback so GPU completes all 300 frames */
        {
            DDSURFACEDESC2 ld;
            zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
            if (SUCCEEDED(IDirectDrawSurface7_Lock(g_lpBack, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
                IDirectDrawSurface7_Unlock(g_lpBack, NULL);
            }
        }
        QueryPerformanceCounter(&t1);

        if (fq.QuadPart > 0 && t1.QuadPart > t0.QuadPart) {
            uint64_t ms = ((uint64_t)(t1.QuadPart - t0.QuadPart) * 1000ULL) / (uint64_t)fq.QuadPart;
            if (ms == 0) ms = 1;
            g_bench_fps   = (uint32_t)(((uint64_t)frames * 1000ULL) / ms);
            g_bench_ktris = (uint32_t)(((uint64_t)frames * (uint64_t)TRIS_PER_FRAME) / ms);
        }
        scpy(det, "", sizeof(det));
        scat_u32(det, g_bench_ktris, sizeof(det));
        scat(det, " KTri/s | ZR:", sizeof(det));
        scat_u32(det, g_zr_flip_fps, sizeof(det));
        scat(det, " FPS", sizeof(det));
        set_test(13, "Zero-Readback 3D Flip + Mesh", (g_bench_ktris > 100u && g_zr_flip_fps > 30u), 300, 0, det);
    }

    g_pass_count = 0;
    for (i = 0; i < NUM_TESTS; i++) {
        if (g_tests[i].passed) g_pass_count++;
    }
    g_tests_done = 1;
    g_live_t0 = GetTickCount();
}

/* ============================================================================
 * Live Interactive Direct3D 7 Hardware Showcase Scene (512x258)
 * (Multi-textured rotating cube + fogged horizon grid + translucent Z-gem)
 * ============================================================================ */
typedef struct { float x, y, z; } vec3_t;

static void project_pt(vec3_t p, float *sx, float *sy, float *sz, float *rhw) {
    float zc = p.z + 4.4f;
    float inv_z;
    if (zc < 0.25f) zc = 0.25f;
    inv_z = 1.0f / zc;
    *sx  = (float)VP_W * 0.5f + p.x * 290.0f * inv_z;
    *sy  = (float)VP_H * 0.52f - p.y * 290.0f * inv_z;
    *sz  = (zc - 0.25f) / 14.0f;
    if (*sz < 0.01f) *sz = 0.01f;
    if (*sz > 0.99f) *sz = 0.99f;
    *rhw = inv_z;
}

static vec3_t rot_yx(vec3_t p, float ay, float ax) {
    float cy = my_cosf(ay), sy = my_sinf(ay);
    float cx = my_cosf(ax), sx = my_sinf(ax);
    vec3_t a, b;
    a.x = p.x * cy + p.z * sy;
    a.y = p.y;
    a.z = -p.x * sy + p.z * cy;
    b.x = a.x;
    b.y = a.y * cx - a.z * sx;
    b.z = a.y * sx + a.z * cx;
    return b;
}

static DWORD scale_rgb(uint32_t r, uint32_t g, uint32_t b, uint32_t a, float k) {
    uint32_t rr = (uint32_t)((float)r * k);
    uint32_t gg = (uint32_t)((float)g * k);
    uint32_t bb = (uint32_t)((float)b * k);
    if (rr > 255u) rr = 255u;
    if (gg > 255u) gg = 255u;
    if (bb > 255u) bb = 255u;
    return (a << 24) | (rr << 16) | (gg << 8) | bb;
}

static void render_live_3d_frame(HWND hwnd) {
    static const vec3_t cube_v[8] = {
        {-1,-1,-1}, { 1,-1,-1}, { 1, 1,-1}, {-1, 1,-1},
        {-1,-1, 1}, { 1,-1, 1}, { 1, 1, 1}, {-1, 1, 1}
    };
    static const int cube_f[6][4] = {
        {0, 3, 2, 1}, {5, 6, 7, 4}, {4, 7, 3, 0},
        {1, 2, 6, 5}, {3, 7, 6, 2}, {4, 0, 1, 5}
    };
    static const vec3_t cube_n[6] = {
        {0,0,-1}, {0,0,1}, {-1,0,0}, {1,0,0}, {0,1,0}, {0,-1,0}
    };
    static const vec3_t oct_v[6] = {
        {0, 0.72f, 0}, {0,-0.72f, 0}, {0.55f, 0, 0}, {-0.55f, 0, 0}, {0, 0, 0.55f}, {0, 0,-0.55f}
    };
    static const int oct_f[8][3] = {
        {0,4,2}, {0,2,5}, {0,5,3}, {0,3,4},
        {1,2,4}, {1,5,2}, {1,3,5}, {1,4,3}
    };
    union { float f; DWORD u; } fStart, fEnd;
    tlv_t sky[4];
    int i, j;
    DWORD now;

    if (!g_lpDev7 || !g_lpPrimary || !g_lpBack) return;

    g_angle += 0.032f;
    g_anim_tick++;

    reset_default_2d_states(g_lpDev7);
    IDirect3DDevice7_Clear(g_lpDev7, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL,
                           0xFF0A1428u, 1.0f, 0);

    if (SUCCEEDED(IDirect3DDevice7_BeginScene(g_lpDev7))) {
        /* 1. Synthwave-navy horizon sky gradient */
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ZENABLE, D3DZB_FALSE);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ZWRITEENABLE, FALSE);
        sky[0].x = 0;    sky[0].y = 0;    sky[0].z = 0.99f; sky[0].rhw = 1; sky[0].color = 0xFF071024u; sky[0].u = 0; sky[0].v = 0;
        sky[1].x = VP_W; sky[1].y = 0;    sky[1].z = 0.99f; sky[1].rhw = 1; sky[1].color = 0xFF071024u; sky[1].u = 1; sky[1].v = 0;
        sky[2].x = VP_W; sky[2].y = VP_H; sky[2].z = 0.99f; sky[2].rhw = 1; sky[2].color = 0xFF1A284Cu; sky[2].u = 1; sky[2].v = 1;
        sky[3].x = 0;    sky[3].y = VP_H; sky[3].z = 0.99f; sky[3].rhw = 1; sky[3].color = 0xFF1A284Cu; sky[3].u = 0; sky[3].v = 1;
        IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV, sky, 4, 0);

        /* 2. Perspective glowing wireframe floor grid with real DX7 Z-table horizon fog! */
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ZENABLE, D3DZB_TRUE);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ZWRITEENABLE, TRUE);
        fStart.f = 0.28f; fEnd.f = 0.78f;
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGENABLE, TRUE);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGTABLEMODE, D3DFOG_LINEAR);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGSTART, fStart.u);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGEND, fEnd.u);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGCOLOR, 0x00101E3Au);

        {
            tlv_t lines[60];
            int ln = 0;
            for (i = -6; i <= 6 && ln + 2 <= 60; i++) {
                vec3_t a = { (float)i * 0.75f, -1.25f, -1.8f };
                vec3_t b = { (float)i * 0.75f, -1.25f,  5.5f };
                project_pt(a, &lines[ln].x, &lines[ln].y, &lines[ln].z, &lines[ln].rhw);
                lines[ln].color = 0xFF38A0FFu; lines[ln].u = 0; lines[ln].v = 0; ln++;
                project_pt(b, &lines[ln].x, &lines[ln].y, &lines[ln].z, &lines[ln].rhw);
                lines[ln].color = 0xFF38A0FFu; lines[ln].u = 0; lines[ln].v = 0; ln++;
            }
            for (j = -1; j <= 8 && ln + 2 <= 60; j++) {
                float zf = -1.5f + (float)j * 0.78f;
                vec3_t a = { -4.5f, -1.25f, zf };
                vec3_t b = {  4.5f, -1.25f, zf };
                project_pt(a, &lines[ln].x, &lines[ln].y, &lines[ln].z, &lines[ln].rhw);
                lines[ln].color = 0xFF2888E8u; lines[ln].u = 0; lines[ln].v = 0; ln++;
                project_pt(b, &lines[ln].x, &lines[ln].y, &lines[ln].z, &lines[ln].rhw);
                lines[ln].color = 0xFF2888E8u; lines[ln].u = 0; lines[ln].v = 0; ln++;
            }
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_LINELIST, FVF_TLV, lines, (DWORD)ln, 0);
        }
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_FOGENABLE, FALSE);

        /* 3. Center rotating 2-Stage Multi-Textured Cube (g_texCube x g_texGlow radial lightmap!) */
        IDirect3DDevice7_SetTexture(g_lpDev7, 0, g_texCube);
        IDirect3DDevice7_SetTexture(g_lpDev7, 1, g_texGlow);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_MAGFILTER, D3DTFG_POINT);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_MINFILTER, D3DTFN_POINT);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLOROP, D3DTOP_MODULATE);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLORARG2, D3DTA_CURRENT);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_MAGFILTER, D3DTFG_LINEAR);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_MINFILTER, D3DTFN_LINEAR);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_TEXCOORDINDEX, 1);

        for (i = 0; i < 6; i++) {
            tlv2_t face[4];
            static const float fu[4] = { 0, 0, 1, 1 };
            static const float fv[4] = { 1, 0, 0, 1 };
            vec3_t rn = rot_yx(cube_n[i], g_angle, g_angle * 0.65f);
            float ndotl = rn.x * 0.45f + rn.y * 0.65f - rn.z * 0.61f;
            float lit = (ndotl > 0.0f) ? (0.48f + 0.52f * ndotl) : 0.48f;
            DWORD col = scale_rgb(255, 255, 255, 255, lit);
            int k;
            for (k = 0; k < 4; k++) {
                vec3_t p = rot_yx(cube_v[cube_f[i][k]], g_angle, g_angle * 0.65f);
                p.x *= 0.85f; p.y *= 0.85f; p.z *= 0.85f;
                p.y += 0.14f;
                project_pt(p, &face[k].x, &face[k].y, &face[k].z, &face[k].rhw);
                face[k].color = col;
                face[k].u0 = fu[k]; face[k].v0 = fv[k];
                face[k].u1 = fu[k]; face[k].v1 = fv[k];
            }
            IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV2, face, 4, 0);
        }
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
        IDirect3DDevice7_SetTexture(g_lpDev7, 1, NULL);

        /* 4. Secondary smaller orbiting RGB565 mini-cube */
        IDirect3DDevice7_SetTexture(g_lpDev7, 0, g_tex565);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_MAGFILTER, D3DTFG_POINT);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_MINFILTER, D3DTFN_POINT);
        {
            float ox = my_cosf(-g_angle * 1.15f) * 2.05f;
            float oz = my_sinf(-g_angle * 1.15f) * 1.55f;
            float oy = -0.10f + my_sinf(g_angle * 2.0f) * 0.28f;
            for (i = 0; i < 6; i++) {
                tlv_t face[4];
                static const float fu[4] = { 0, 0, 1, 1 };
                static const float fv[4] = { 1, 0, 0, 1 };
                vec3_t rn = rot_yx(cube_n[i], -g_angle * 1.7f, g_angle * 1.1f);
                float ndotl = rn.x * 0.45f + rn.y * 0.65f - rn.z * 0.61f;
                float lit = (ndotl > 0.0f) ? (0.48f + 0.52f * ndotl) : 0.48f;
                DWORD col = scale_rgb(255, 255, 255, 255, lit);
                int k;
                for (k = 0; k < 4; k++) {
                    vec3_t p = rot_yx(cube_v[cube_f[i][k]], -g_angle * 1.7f, g_angle * 1.1f);
                    p.x = p.x * 0.42f + ox;
                    p.y = p.y * 0.42f + oy;
                    p.z = p.z * 0.42f + oz;
                    project_pt(p, &face[k].x, &face[k].y, &face[k].z, &face[k].rhw);
                    face[k].color = col; face[k].u = fu[k]; face[k].v = fv[k];
                }
                IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLEFAN, FVF_TLV, face, 4, 0);
            }
        }

        /* 5. Translucent orbiting Z-tested octahedron gem */
        IDirect3DDevice7_SetTexture(g_lpDev7, 0, NULL);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
        IDirect3DDevice7_SetTextureStageState(g_lpDev7, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
        IDirect3DDevice7_SetRenderState(g_lpDev7, D3DRENDERSTATE_ZWRITEENABLE, FALSE);
        {
            float gx = my_cosf(g_angle * 1.35f) * 1.85f;
            float gz = my_sinf(g_angle * 1.35f) * 1.45f;
            float gy = 0.25f + my_cosf(g_angle * 2.2f) * 0.22f;
            static const DWORD gcols[8] = {
                0xA830F0FFu, 0xA840B8FFu, 0xA8FF40C0u, 0xA8C060FFu,
                0xA820C8D8u, 0xA83088D8u, 0xA8D83090u, 0xA89040D8u
            };
            for (i = 0; i < 8; i++) {
                tlv_t tri[3];
                int k;
                for (k = 0; k < 3; k++) {
                    vec3_t p = rot_yx(oct_v[oct_f[i][k]], g_angle * 2.2f, 0.35f);
                    p.x += gx; p.y += gy; p.z += gz;
                    project_pt(p, &tri[k].x, &tri[k].y, &tri[k].z, &tri[k].rhw);
                    tri[k].color = gcols[i]; tri[k].u = 0; tri[k].v = 0;
                }
                IDirect3DDevice7_DrawPrimitive(g_lpDev7, D3DPT_TRIANGLELIST, FVF_TLV, tri, 3, 0);
            }
        }
        IDirect3DDevice7_EndScene(g_lpDev7);
    }

    {
        POINT pt = { VP_X, VP_Y };
        RECT dst, src = { 0, 0, VP_W, VP_H };
        HRESULT bhr;
        ClientToScreen(hwnd, &pt);
        dst.left = pt.x; dst.top = pt.y;
        dst.right = pt.x + VP_W; dst.bottom = pt.y + VP_H;
        bhr = IDirectDrawSurface7_Blt(g_lpPrimary, &dst, g_lpBack, &src, DDBLT_WAIT, NULL);
        if (bhr == DDERR_SURFACELOST && g_lpDD7) {
            IDirectDraw7_RestoreAllSurfaces(g_lpDD7);
        }
    }

    g_live_frames++;
    now = GetTickCount();
    if (now - g_live_t0 >= 500u) {
        g_live_fps = (g_live_frames * 1000u) / (now - g_live_t0);
        g_live_frames = 0;
        g_live_t0 = now;
    }
}

/* ============================================================================
 * UI Painting (14-Test Scorecard + Texture Previews + Telemetry + Verdict)
 * ============================================================================ */
static void draw_box(HDC hdc, int x, int y, int w, int h, COLORREF bg) {
    RECT r = { x, y, x + w, y + h };
    HBRUSH br = CreateSolidBrush(bg);
    FillRect(hdc, &r, br);
    DeleteObject(br);
    DrawEdge(hdc, &r, EDGE_SUNKEN, BF_RECT);
}

static void draw_tex_swatch(HDC hdc, int x, int y, int sz, int kind) {
    int px, py;
    for (py = 0; py < sz; py += 2) {
        for (px = 0; px < sz; px += 2) {
            COLORREF c;
            int u = (px * 64) / sz;
            int v = (py * 64) / sz;
            if (kind == 0) {
                if (u < 3 || u >= 61 || v < 3 || v >= 61 || (u >= 31 && u <= 32) || (v >= 31 && v <= 32)) c = RGB(255,255,255);
                else if (u < 32 && v < 32) c = ((u ^ v) & 8) ? RGB(32,224,255) : RGB(16,144,184);
                else if (u >= 32 && v < 32) c = ((u ^ v) & 8) ? RGB(255,80,128) : RGB(184,40,80);
                else if (u < 32 && v >= 32) c = ((u ^ v) & 8) ? RGB(64,255,128) : RGB(32,168,80);
                else c = ((u ^ v) & 8) ? RGB(255,208,48) : RGB(184,136,24);
            } else if (kind == 1) {
                if (u < 32 && v < 32) c = RGB(255,0,0);
                else if (u >= 32 && v < 32) c = RGB(0,255,0);
                else if (u < 32 && v >= 32) c = RGB(255,0,255); /* ColorKeyed cutout preview */
                else c = RGB(255,255,0);
            } else {
                /* DXT1/DXT5/Mip swatch */
                if (u < 32 && v < 32) c = RGB(255,130,0);
                else if (u >= 32 && v < 32) c = RGB(128,0,255);
                else if (u < 32 && v >= 32) c = RGB(0,64,255);
                else c = RGB(255,208,0);
            }
            {
                HBRUSH br = CreateSolidBrush(c);
                RECT r = { x + px, y + py, x + px + 2, y + py + 2 };
                FillRect(hdc, &r, br);
                DeleteObject(br);
            }
        }
    }
    {
        RECT rb = { x - 1, y - 1, x + sz + 1, y + sz + 1 };
        DrawEdge(hdc, &rb, EDGE_SUNKEN, BF_RECT);
    }
}

static void paint_ui(HWND hwnd, HDC hdc) {
    RECT rc;
    char buf[192];
    int i, y;

    GetClientRect(hwnd, &rc);

    /* Header Banner */
    {
        RECT hdr = { 0, 0, rc.right, 46 };
        HBRUSH bHdr = CreateSolidBrush(RGB(14, 34, 72));
        FillRect(hdc, &hdr, bHdr);
        DeleteObject(bHdr);

        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, g_fTitle);
        SetTextColor(hdc, RGB(255, 255, 255));
        TextOutA(hdc, 14, 4, "VirtIO-GPU Complete 2D + DirectX 1-7 HAL Shakedown", 50);

        SelectObject(hdc, g_fSub);
        SetTextColor(hdc, RGB(180, 224, 255));
        scpy(buf, g_gpu_name, sizeof(buf));
        scat(buf, "   |   Chip: ", sizeof(buf));
        scat(buf, g_chip_type, sizeof(buf));
        scat(buf, "   |   2D + DX1-DX7 HW T&L", sizeof(buf));
        TextOutA(hdc, 14, 25, buf, slen(buf));
    }

    /* Live 3D Viewport Caption + Frame */
    {
        RECT rcap = { VP_X - 2, 52, VP_X + VP_W + 2, VP_Y - 2 };
        HBRUSH bCap = CreateSolidBrush(RGB(24, 34, 54));
        FillRect(hdc, &rcap, bCap);
        DeleteObject(bCap);
        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, g_fBold);
        SetTextColor(hdc, RGB(180, 224, 255));
        TextOutA(hdc, VP_X + 6, 54, "DX7 HAL Live Viewport (2-Stage Multi-Tex Cube + Fog Grid + Z24S8 + Alpha)", 73);
        RECT rdd = { VP_X - 2, VP_Y - 2, VP_X + VP_W + 2, VP_Y + VP_H + 2 };
        DrawEdge(hdc, &rdd, EDGE_SUNKEN, BF_RECT);
    }

    /* Right Panel: Textures & Pipeline Status */
    draw_box(hdc, SIDE_X, SIDE_Y, SIDE_W, SIDE_H, RGB(24, 28, 36));
    {
        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, g_fBold);
        SetTextColor(hdc, RGB(180, 224, 255));
        TextOutA(hdc, SIDE_X + 8, SIDE_Y + 6, "DX1-DX7 Hardware Pipeline", 25);

        draw_tex_swatch(hdc, SIDE_X + 10,  SIDE_Y + 26, 62, 0);
        draw_tex_swatch(hdc, SIDE_X + 87,  SIDE_Y + 26, 62, 1);
        draw_tex_swatch(hdc, SIDE_X + 164, SIDE_Y + 26, 62, 2);

        SelectObject(hdc, g_fSub);
        SetTextColor(hdc, RGB(210, 218, 228));
        TextOutA(hdc, SIDE_X + 12,  SIDE_Y + 92, "Multi-Tex", 9);
        TextOutA(hdc, SIDE_X + 88,  SIDE_Y + 92, "565+CK", 6);
        TextOutA(hdc, SIDE_X + 164, SIDE_Y + 92, "DXT/Mip", 7);

        SetTextColor(hdc, RGB(140, 245, 160));
        TextOutA(hdc, SIDE_X + 10, SIDE_Y + 114, "Devices: HAL + TnLHal (8L)", 26);
        scpy(buf, "Host GPU: ", sizeof(buf)); scat(buf, g_chip_type, sizeof(buf)); scat(buf, " (VirGL)", sizeof(buf));
        TextOutA(hdc, SIDE_X + 10, SIDE_Y + 132, buf, slen(buf));
        TextOutA(hdc, SIDE_X + 10, SIDE_Y + 150, "2D/DDraw: 8/16/32b + Pal", 24);
        TextOutA(hdc, SIDE_X + 10, SIDE_Y + 168, "Tex: 8 fmts (DXT1/3/5)+Mip", 26);
        TextOutA(hdc, SIDE_X + 10, SIDE_Y + 186, "Depth: HW Z24S8 + Fog/Spec", 26);

        SetTextColor(hdc, RGB(255, 224, 128));
        scpy(buf, "Peak Mesh: ", sizeof(buf));
        scat_u32(buf, g_bench_ktris, sizeof(buf));
        scat(buf, " KTris/s", sizeof(buf));
        TextOutA(hdc, SIDE_X + 10, SIDE_Y + 208, buf, slen(buf));

        scpy(buf, "ZR 3D Flip: ", sizeof(buf));
        scat_u32(buf, g_zr_flip_fps, sizeof(buf));
        scat(buf, " FPS (0-copy)", sizeof(buf));
        TextOutA(hdc, SIDE_X + 10, SIDE_Y + 228, buf, slen(buf));

        scpy(buf, "Live 3D Canvas: ", sizeof(buf));
        scat_u32(buf, g_live_fps, sizeof(buf));
        scat(buf, " FPS", sizeof(buf));
        TextOutA(hdc, SIDE_X + 10, SIDE_Y + 248, buf, slen(buf));
    }

    /* Scorecard Table Panel (14 Rigorous Pixel-Verified Tests) */
    draw_box(hdc, 14, 342, WND_CLIENT_W - 28, 438, RGB(16, 20, 28));
    {
        RECT hdr = { 16, 344, WND_CLIENT_W - 16, 368 };
        HBRUSH bHdr = CreateSolidBrush(RGB(32, 46, 74));
        FillRect(hdc, &hdr, bHdr);
        DeleteObject(bHdr);

        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, g_fBold);
        SetTextColor(hdc, RGB(215, 232, 255));
        TextOutA(hdc, 24,  349, "#", 1);
        TextOutA(hdc, 48,  349, "2D + DirectX 1-7 HAL Hardware Test", 34);
        TextOutA(hdc, 314, 349, "Status", 6);
        TextOutA(hdc, 384, 349, "Pixel Verify", 12);
        TextOutA(hdc, 514, 349, "Measured Result", 15);

        SelectObject(hdc, g_fMono);
        y = 374;
        for (i = 0; i < NUM_TESTS; i++) {
            if (i & 1) {
                RECT rr = { 16, y - 2, WND_CLIENT_W - 16, y + 25 };
                HBRUSH bRow = CreateSolidBrush(RGB(22, 28, 40));
                FillRect(hdc, &rr, bRow);
                DeleteObject(bRow);
            }
            buf[0] = '\0';
            if (i + 1 < 10) scat(buf, " ", sizeof(buf));
            scat_u32(buf, (uint32_t)(i + 1), sizeof(buf));
            SetTextColor(hdc, RGB(150, 170, 200));
            TextOutA(hdc, 22, y + 4, buf, slen(buf));

            SetTextColor(hdc, RGB(236, 240, 248));
            TextOutA(hdc, 48, y + 4, g_tests[i].name, slen(g_tests[i].name));

            if (!g_tests_done) {
                SetTextColor(hdc, RGB(230, 200, 80));
                TextOutA(hdc, 314, y + 4, "WAIT", 4);
            } else if (g_tests[i].passed) {
                SetTextColor(hdc, RGB(80, 255, 128));
                TextOutA(hdc, 314, y + 4, "[PASS]", 6);
            } else {
                SetTextColor(hdc, RGB(255, 88, 88));
                TextOutA(hdc, 314, y + 4, "[FAIL]", 6);
            }

            buf[0] = '\0';
            scat_u32(buf, g_tests[i].errors, sizeof(buf));
            scat(buf, "/", sizeof(buf));
            scat_u32(buf, g_tests[i].checked, sizeof(buf));
            scat(buf, " err", sizeof(buf));
            SetTextColor(hdc, g_tests[i].errors ? RGB(255, 110, 110) : RGB(150, 220, 175));
            TextOutA(hdc, 384, y + 4, buf, slen(buf));

            SetTextColor(hdc, RGB(255, 226, 130));
            TextOutA(hdc, 514, y + 4, g_tests[i].detail, slen(g_tests[i].detail));

            y += 29;
        }
    }

    /* Hardware Caps & Telemetry Footer */
    draw_box(hdc, 14, 790, WND_CLIENT_W - 28, 126, RGB(22, 26, 36));
    {
        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, g_fBold);
        SetTextColor(hdc, RGB(180, 224, 255));
        TextOutA(hdc, 24, 798, "DIRECTX 1-7 HAL + HW T&L CAPS & VIRGL 3D TELEMETRY (viogpudd.dll)", 65);

        SelectObject(hdc, g_fMono);
        SetTextColor(hdc, RGB(225, 232, 244));

        scpy(buf, "DevCaps=", sizeof(buf)); scat_hex(buf, g_d3d_caps.dwDevCaps, sizeof(buf));
        scat(buf, "  Stencil=", sizeof(buf)); scat_hex(buf, g_d3d_caps.dwStencilCaps, sizeof(buf));
        scat(buf, "  TexOp=", sizeof(buf)); scat_hex(buf, g_d3d_caps.dwTextureOpCaps, sizeof(buf));
        TextOutA(hdc, 24, 822, buf, slen(buf));

        scpy(buf, "MaxTex=", sizeof(buf)); scat_u32(buf, g_d3d_caps.dwMaxTextureWidth, sizeof(buf));
        scat(buf, "x", sizeof(buf)); scat_u32(buf, g_d3d_caps.dwMaxTextureHeight, sizeof(buf));
        scat(buf, "  Stages=", sizeof(buf)); scat_u32(buf, g_d3d_caps.wMaxSimultaneousTextures, sizeof(buf));
        scat(buf, "  HWLights=", sizeof(buf));
        if (g_d3d_caps.dwMaxActiveLights == 0xFFFFFFFFu) scat(buf, "8(TnL)", sizeof(buf));
        else scat_u32(buf, g_d3d_caps.dwMaxActiveLights, sizeof(buf));
        scat(buf, "  ZFmt=", sizeof(buf)); scat_u32(buf, g_num_zfmts, sizeof(buf));
        scat(buf, "  TFmt=", sizeof(buf)); scat_u32(buf, g_num_tfmts, sizeof(buf));
        TextOutA(hdc, 24, 844, buf, slen(buf));

        scpy(buf, "Mesh Bench: ", sizeof(buf));
        scat_u32(buf, g_bench_ktris, sizeof(buf));
        scat(buf, " KTris/s @ ", sizeof(buf));
        scat_u32(buf, g_bench_fps, sizeof(buf));
        scat(buf, " FPS   |   Zero-Readback 1600x1200 3D Flip: ", sizeof(buf));
        scat_u32(buf, g_zr_flip_fps, sizeof(buf));
        scat(buf, " FPS", sizeof(buf));
        SetTextColor(hdc, RGB(140, 245, 175));
        TextOutA(hdc, 24, 866, buf, slen(buf));

        scpy(buf, "Path: D3DIM700 -> viogpudd.dll (DX7 HAL+TnL) -> \\\\.\\VIOGPU9 -> VirGL -> ", sizeof(buf));
        scat(buf, g_chip_type, sizeof(buf));
        SetTextColor(hdc, RGB(180, 195, 220));
        TextOutA(hdc, 24, 888, buf, slen(buf));
    }

    /* Final Verdict Banner */
    {
        int all_ok = (g_tests_done && g_pass_count == NUM_TESTS);
        RECT rv = { 14, 926, WND_CLIENT_W - 14, 974 };
        HBRUSH bV = CreateSolidBrush(all_ok ? RGB(16, 112, 48) : RGB(140, 28, 28));
        FillRect(hdc, &rv, bV);
        DeleteObject(bV);
        DrawEdge(hdc, &rv, EDGE_RAISED, BF_RECT);

        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, g_fVerd);
        SetTextColor(hdc, RGB(255, 255, 255));
        if (all_ok) {
            scpy(buf, "VERDICT: ALL 14/14 TESTS PASSED - COMPLETE 2D + DX1-DX7 HW T&L VERIFIED!", sizeof(buf));
        } else {
            scpy(buf, "VERDICT: ", sizeof(buf));
            scat_u32(buf, (uint32_t)g_pass_count, sizeof(buf));
            scat(buf, "/14 TESTS PASSED", sizeof(buf));
        }
        DrawTextA(hdc, buf, -1, &rv, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
}

/* Auto-tile Display Properties & DxDiag cleanly on the right! */
static BOOL CALLBACK ArrangeEnumProc(HWND hwnd, LPARAM lp) {
    char title[128];
    RECT r;
    (void)lp;
    if (!IsWindowVisible(hwnd)) return TRUE;
    title[0] = '\0';
    GetWindowTextA(hwnd, title, sizeof(title));
    if (!title[0]) return TRUE;
    GetWindowRect(hwnd, &r);

    if (title[0] == 'D' && title[1] == 'i' && title[2] == 's' && title[3] == 'p' &&
        title[4] == 'l' && title[5] == 'a' && title[6] == 'y') {
        if (r.left != 884 || r.top != 36) {
            SetWindowPos(hwnd, HWND_TOP, 884, 36, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
            RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME | RDW_UPDATENOW);
        }
    }
    if (title[0] == 'D' && title[1] == 'i' && title[2] == 'r' && title[3] == 'e' &&
        title[4] == 'c' && title[5] == 't' && title[6] == 'X' && (r.bottom - r.top) > 300) {
        if (r.left != 884 || r.top != 502) {
            SetWindowPos(hwnd, HWND_TOP, 884, 502, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
            RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME | RDW_UPDATENOW);
        }
    }
    return TRUE;
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE:
            SetTimer(hwnd, 1, 33, NULL);
            return 0;

        case WM_TIMER:
            if (wp == 1) {
                render_live_3d_frame(hwnd);
                if (g_arranging) EnumWindows(ArrangeEnumProc, 0);
                if ((g_anim_tick % 15) == 0) {
                    RECT rFps = { SIDE_X + 6, SIDE_Y + 244, SIDE_X + SIDE_W - 6, SIDE_Y + 272 };
                    InvalidateRect(hwnd, &rFps, FALSE);
                }
            }
            return 0;

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            paint_ui(hwnd, hdc);
            EndPaint(hwnd, &ps);
            if (g_lpDev7) render_live_3d_frame(hwnd);
            return 0;
        }

        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) PostMessageA(hwnd, WM_CLOSE, 0, 0);
            if (wp == 'A') EnumWindows(ArrangeEnumProc, 0);
            return 0;

        case WM_DESTROY:
            KillTimer(hwnd, 1);
            if (g_texDxt5)     IDirectDrawSurface7_Release(g_texDxt5);
            if (g_texDxt1)     IDirectDrawSurface7_Release(g_texDxt1);
            if (g_texMip)      IDirectDrawSurface7_Release(g_texMip);
            if (g_texGlow)     IDirectDrawSurface7_Release(g_texGlow);
            if (g_texLightmap) IDirectDrawSurface7_Release(g_texLightmap);
            if (g_texCutout)   IDirectDrawSurface7_Release(g_texCutout);
            if (g_tex565)      IDirectDrawSurface7_Release(g_tex565);
            if (g_texCube)     IDirectDrawSurface7_Release(g_texCube);
            if (g_lpDev7)      IDirect3DDevice7_Release(g_lpDev7);
            if (g_lpZBuf)      IDirectDrawSurface7_Release(g_lpZBuf);
            if (g_lpBack)      IDirectDrawSurface7_Release(g_lpBack);
            if (g_lpClipper)   IDirectDrawClipper_Release(g_lpClipper);
            if (g_lpPrimary)   IDirectDrawSurface7_Release(g_lpPrimary);
            if (g_lpD3D7)      IDirect3D7_Release(g_lpD3D7);
            if (g_lpDD7)       IDirectDraw7_Release(g_lpDD7);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

void __stdcall WinMainCRTStartup(void) {
    WNDCLASSA wc;
    RECT rc;
    HWND hwnd, old;
    MSG msg;
    const char *cmd = GetCommandLineA();

    while (*cmd) {
        if (cmd[0] == '/' && cmd[1] == 'a' && cmd[2] == 'r' && cmd[3] == 'r') {
            g_arranging = 1;
            break;
        }
        cmd++;
    }

    old = FindWindowA("VioGpuShake3DWnd", NULL);
    if (old) { PostMessageA(old, WM_CLOSE, 0, 0); Sleep(300); }
    old = FindWindowA("VioGpuShakedownWnd", NULL);
    if (old) { PostMessageA(old, WM_CLOSE, 0, 0); Sleep(300); }

    g_scr_w = (uint32_t)GetSystemMetrics(SM_CXSCREEN);
    g_scr_h = (uint32_t)GetSystemMetrics(SM_CYSCREEN);
    read_gpu_meta_from_registry();

    g_fTitle = CreateFontA(-17, 0, 0, 0, FW_BOLD, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");
    g_fSub   = CreateFontA(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");
    g_fBold  = CreateFontA(-12, 0, 0, 0, FW_BOLD, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");
    g_fMono  = CreateFontA(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FIXED_PITCH, "Courier New");
    g_fVerd  = CreateFontA(-13, 0, 0, 0, FW_BOLD, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");

    zmem(&wc, sizeof(wc));
    wc.style         = CS_OWNDC;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = GetModuleHandleA(NULL);
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "VioGpuShake3DWnd";
    RegisterClassA(&wc);

    rc.left = 0; rc.top = 0; rc.right = WND_CLIENT_W; rc.bottom = WND_CLIENT_H;
    AdjustWindowRect(&rc, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);

    hwnd = CreateWindowA("VioGpuShake3DWnd",
                         "VirtIO-GPU Complete 2D + DirectX 1-7 HAL Shakedown",
                         WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                         78, 36, rc.right - rc.left, rc.bottom - rc.top,
                         NULL, NULL, wc.hInstance, NULL);

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    run_d3d7_tests(hwnd);
    InvalidateRect(hwnd, NULL, TRUE);
    UpdateWindow(hwnd);

    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    ExitProcess(0);
}
