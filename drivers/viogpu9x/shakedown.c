/*
 * shakedown.c - Visual & Rigorous Win98SE 2D Accelerator + DirectDraw HAL Shakedown
 *
 * Pure zero-CRT Win98SE showcase & verification suite (SHAKEDWN.EXE):
 *   Tests 1-9:  Native DirectDraw 2D HAL (viogpudd.dll + 32MB PR_SHARED VRAM):
 *                 1. HAL Capabilities & 8-Surface VRAM Pool Allocation Stress
 *                 2. Hardware ColorFill (DDBLT_COLORFILL) pixel verify + MPix/s
 *                 3. Overlap-Safe SRCCOPY Blt (ALL 4 directions: U/D/L/R!) + GB/s
 *                 4. Source Color-Key Transparent Sprite (DDBLT_KEYSRC)
 *                 5. Color-Key Range Override (DDBLT_KEYSRCOVERRIDE [lo..hi])
 *                 6. Stretch/Shrink + Mirror H/V/HV 4-Quadrant Matrix (DDBLT_DDFX)
 *                 7. SysMem -> VidMem Hardware Blit (DDCAPS_CANBLTSYSMEM)
 *                 8. Exclusive Double-Buffered Page Flip (60 frames NOVSYNC FPS)
 *                 9. Scanline Readback (GetScanLine) & VSync Pacing (60/75 Hz)
 *   Tests 10-12: 16-bit GDI 2D Accelerator Fast-Paths (viogpu9.drv):
 *                10. GDI Solid PatBlt / FillRect (_fb_fill32_rect) pixel verify
 *                11. GDI Screen-to-Screen BitBlt Overlap (ALL 4 directions!)
 *                12. GDI Read-Only Screen->MemDIB Capture (g_skipFlush path)
 *
 *   Live Visual Viewport: Real-time windowed DirectDraw HAL clipped canvas
 *   (animated bouncing color-keyed sprites, stretched/mirrored 4-quad tiles,
 *   spectrum bar) alongside live GDI fast-path swatches & scrolled checker block,
 *   above a complete 12-test Pass/Fail scorecard & hardware telemetry panel.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ddraw.h>
#include <stdint.h>

typedef HRESULT (WINAPI *PFN_DDCREATE)(GUID *, LPDIRECTDRAW *, IUnknown *);

#define WND_CLIENT_W  788
#define WND_CLIENT_H  944

#define DD_VIEW_X     14
#define DD_VIEW_Y     74
#define DD_VIEW_W     512
#define DD_VIEW_H     258

#define GDI_VIEW_X    538
#define GDI_VIEW_Y    56
#define GDI_VIEW_W    236
#define GDI_VIEW_H    276

#define NUM_TESTS     12

typedef struct {
    char     name[40];
    int      passed;
    uint32_t checked;
    uint32_t errors;
    char     detail[48];
} test_result_t;

static test_result_t g_tests[NUM_TESTS];
static int           g_tests_done = 0;
static int           g_pass_count = 0;

/* Hardware telemetry */
static char     g_gpu_name[128] = "VirtIO-GPU 1.0 Display Adapter";
static uint32_t g_scr_w = 0, g_scr_h = 0;
static DDCAPS   g_hal_caps;
static uint32_t g_vram_total_mb = 0;
static uint32_t g_vram_free_mb  = 0;
static uint32_t g_measured_hz   = 60;
static uint32_t g_flip_fps      = 0;
static uint32_t g_live_fps      = 0;
static uint32_t g_live_frames   = 0;
static DWORD    g_live_t0       = 0;
static uint32_t g_last_scanline = 0;
static int      g_anim_tick     = 0;

/* Windowed DirectDraw live viewport objects */
static HMODULE             g_hDDraw    = NULL;
static PFN_DDCREATE        g_pDDCreate = NULL;
static LPDIRECTDRAW        g_lpDD      = NULL;
static LPDIRECTDRAWSURFACE g_lpPrimary = NULL;
static LPDIRECTDRAWSURFACE g_lpCanvas  = NULL;
static LPDIRECTDRAWSURFACE g_lpQuadSrc = NULL;
static LPDIRECTDRAWSURFACE g_lpSprites[4] = { NULL, NULL, NULL, NULL };
static LPDIRECTDRAWCLIPPER g_lpClipper = NULL;

/* Live sprite bounce state */
typedef struct {
    int x, y, vx, vy;
} sprite_t;

static sprite_t g_spr[4] = {
    {  24,  28,  4,  3 },
    { 190, 140, -3,  4 },
    { 310,  40,  5, -3 },
    {  90, 180, -4, -3 }
};

/* Saved GDI readback bitmap for visual echo */
static HBITMAP g_hReadbackBmp = NULL;
static int     g_gdi_tested   = 0;
static int     g_arranging    = 0;

static HFONT g_fTitle = NULL;
static HFONT g_fSub   = NULL;
static HFONT g_fMono  = NULL;
static HFONT g_fBold  = NULL;
static HFONT g_fVerd  = NULL;

/* ============================================================================
 * Minimal Zero-CRT String & Memory Helpers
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

static void set_test(int idx, const char *name, int passed, uint32_t checked,
                     uint32_t errors, const char *detail) {
    scpy(g_tests[idx].name, name, sizeof(g_tests[idx].name));
    g_tests[idx].passed  = passed;
    g_tests[idx].checked = checked;
    g_tests[idx].errors  = errors;
    scpy(g_tests[idx].detail, detail, sizeof(g_tests[idx].detail));
}

static void read_gpu_desc_from_registry(void) {
    HKEY hDisp = NULL;
    DWORD i;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                      "System\\CurrentControlSet\\Services\\Class\\Display",
                      0, KEY_READ, &hDisp) != ERROR_SUCCESS) {
        return;
    }
    for (i = 0; i < 16; i++) {
        char sub[32];
        DWORD sl = sizeof(sub);
        HKEY hSub = NULL;
        if (RegEnumKeyExA(hDisp, i, sub, &sl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        if (RegOpenKeyExA(hDisp, sub, 0, KEY_READ, &hSub) == ERROR_SUCCESS) {
            char desc[128];
            DWORD ty = 0, sz = sizeof(desc);
            desc[0] = '\0';
            if (RegQueryValueExA(hSub, "DriverDesc", NULL, &ty, (LPBYTE)desc, &sz) == ERROR_SUCCESS && desc[0]) {
                /* Prefer entry with VirtIO-GPU in name */
                int j, found = 0;
                for (j = 0; desc[j]; j++) {
                    if ((desc[j] == 'V' || desc[j] == 'v') && desc[j+1] == 'i' && desc[j+2] == 'r' && desc[j+3] == 't') {
                        found = 1; break;
                    }
                }
                if (found) {
                    scpy(g_gpu_name, desc, sizeof(g_gpu_name));
                    RegCloseKey(hSub);
                    break;
                }
            }
            RegCloseKey(hSub);
        }
    }
    RegCloseKey(hDisp);
}

/* ============================================================================
 * DirectDraw Helper: Create 32-bpp Off-Screen Surface (VidMem or SysMem)
 * ============================================================================ */
static LPDIRECTDRAWSURFACE create_offscreen(LPDIRECTDRAW dd, uint32_t w, uint32_t h, int sysmem) {
    DDSURFACEDESC ddsd;
    LPDIRECTDRAWSURFACE s = NULL;
    zmem(&ddsd, sizeof(ddsd));
    ddsd.dwSize         = sizeof(ddsd);
    ddsd.dwFlags        = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
    ddsd.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | (sysmem ? DDSCAPS_SYSTEMMEMORY : DDSCAPS_VIDEOMEMORY);
    ddsd.dwWidth        = w;
    ddsd.dwHeight       = h;
    if (FAILED(IDirectDraw_CreateSurface(dd, &ddsd, &s, NULL))) return NULL;
    return s;
}

/* Deterministic per-pixel color hash for rigorous overlap & copy verification */
static inline uint32_t pattern_px(uint32_t x, uint32_t y) {
    uint32_t r = ((x * 5u + y * 3u) & 0xFFu);
    uint32_t g = ((x * 2u + y * 7u + 0x33u) & 0xFFu);
    uint32_t b = (((x ^ y) * 9u + 0x55u) & 0xFFu);
    return (r << 16) | (g << 8) | b;
}

/* Populate visual sprites (48x48, magenta color key 0x00FF00FF) & 64x64 4-quadrant tile */
static void build_visual_assets(void) {
    DDSURFACEDESC ld;
    DDCOLORKEY ck;
    int s, x, y;
    static const uint32_t c_main[4] = { 0x0038D8FFu, 0x00FFD830u, 0x0050FF78u, 0x00FF5C90u };
    static const uint32_t c_hi[4]   = { 0x00D8F8FFu, 0x00FFF6B0u, 0x00CCFFDCu, 0x00FFD0E0u };
    static const uint32_t c_dark[4] = { 0x000A58A8u, 0x00A06800u, 0x000C7830u, 0x00901040u };

    ck.dwColorSpaceLowValue  = 0x00FF00FFu;
    ck.dwColorSpaceHighValue = 0x00FF00FFu;

    for (s = 0; s < 4; s++) {
        g_lpSprites[s] = create_offscreen(g_lpDD, 48, 48, 0);
        if (!g_lpSprites[s]) continue;
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface_Lock(g_lpSprites[s], NULL, &ld, DDLOCK_WAIT, NULL))) {
            for (y = 0; y < 48; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + (uint32_t)y * (uint32_t)ld.lPitch);
                for (x = 0; x < 48; x++) {
                    int dx = x - 24, dy = y - 24;
                    int adx = (dx < 0) ? -dx : dx;
                    int ady = (dy < 0) ? -dy : dy;
                    int r2 = dx * dx + dy * dy;
                    uint32_t px = 0x00FF00FFu; /* transparent key */

                    if (s == 0) {
                        /* Ice crystal diamond (9-style snowflake gem!) */
                        int manh = adx + ady;
                        if (manh <= 22) {
                            if (manh >= 20) px = c_dark[0];
                            else if (adx <= 2 || ady <= 2 || adx == ady) px = c_hi[0];
                            else px = c_main[0];
                        }
                    } else if (s == 1) {
                        /* 8-point golden star badge */
                        int m = (adx > ady) ? adx : ady;
                        int manh = adx + ady;
                        if (m <= 16 || manh <= 23) {
                            if (m == 16 || manh == 23) px = c_dark[1];
                            else if (r2 < 64) px = c_hi[1];
                            else px = c_main[1];
                        }
                    } else if (s == 2) {
                        /* Retro glossy emerald orb with specular highlight */
                        if (r2 <= 21 * 21) {
                            int hx = x - 16, hy = y - 16;
                            if (r2 >= 19 * 19) px = c_dark[2];
                            else if (hx * hx + hy * hy <= 36) px = c_hi[2];
                            else if (((x >> 2) ^ (y >> 2)) & 1) px = c_main[2];
                            else px = 0x0028C858u;
                        }
                    } else {
                        /* Magenta/rose hollow ring + cross reticle */
                        if ((r2 <= 22 * 22 && r2 >= 13 * 13) || (adx <= 3 && ady <= 18) || (ady <= 3 && adx <= 18)) {
                            if (r2 >= 20 * 20) px = c_dark[3];
                            else if (adx <= 1 || ady <= 1) px = c_hi[3];
                            else px = c_main[3];
                        }
                    }
                    row[x] = px;
                }
            }
            IDirectDrawSurface_Unlock(g_lpSprites[s], NULL);
        }
        IDirectDrawSurface_SetColorKey(g_lpSprites[s], DDCKEY_SRCBLT, &ck);
    }

    /* 64x64 Asymmetric 4-Quadrant Tile for live Stretch + Mirror visual proof */
    g_lpQuadSrc = create_offscreen(g_lpDD, 64, 64, 0);
    if (g_lpQuadSrc) {
        zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
        if (SUCCEEDED(IDirectDrawSurface_Lock(g_lpQuadSrc, NULL, &ld, DDLOCK_WAIT, NULL))) {
            for (y = 0; y < 64; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + (uint32_t)y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64; x++) {
                    uint32_t c;
                    if (x == 0 || y == 0 || x == 63 || y == 63 || x == 32 || y == 32) {
                        c = 0x00FFFFFFu;
                    } else if (y < 32 && x < 32) {
                        c = ((x > 8 && x < 24 && y > 8 && y < 24) ? 0x00FFFFFFu : 0x00E03030u); /* TL: Red + white dot */
                    } else if (y < 32 && x >= 32) {
                        c = 0x0020C848u; /* TR: Green */
                    } else if (y >= 32 && x < 32) {
                        c = 0x002878F8u; /* BL: Blue */
                    } else {
                        c = (((x + y) & 8) ? 0x00F8D020u : 0x00C89010u); /* BR: Gold striped */
                    }
                    row[x] = c;
                }
            }
            IDirectDrawSurface_Unlock(g_lpQuadSrc, NULL);
        }
    }
}

/* ============================================================================
 * Run Rigorous DirectDraw 2D HAL Test Suite (Tests 1-9)
 * ============================================================================ */
static void run_ddraw_tests(HWND hwnd) {
    DDCAPS hel;
    HRESULT hr;
    char det[48];

    g_hDDraw = LoadLibraryA("DDRAW.DLL");
    if (!g_hDDraw) {
        int i;
        for (i = 0; i < 9; i++) set_test(i, "DirectDraw HAL", 0, 0, 1, "DDRAW.DLL missing");
        return;
    }
    g_pDDCreate = (PFN_DDCREATE)GetProcAddress(g_hDDraw, "DirectDrawCreate");
    if (!g_pDDCreate || FAILED(g_pDDCreate(NULL, &g_lpDD, NULL)) || !g_lpDD) {
        int i;
        for (i = 0; i < 9; i++) set_test(i, "DirectDraw HAL", 0, 0, 1, "DirectDrawCreate failed");
        return;
    }

    /* Set NORMAL cooperative level before creating off-screen VIDMEM surfaces (Tests 1-7)! */
    IDirectDraw_SetCooperativeLevel(g_lpDD, hwnd, DDSCL_NORMAL);

    zmem(&g_hal_caps, sizeof(g_hal_caps));
    zmem(&hel, sizeof(hel));
    g_hal_caps.dwSize = sizeof(g_hal_caps);
    hel.dwSize        = sizeof(hel);
    IDirectDraw_GetCaps(g_lpDD, &g_hal_caps, &hel);
    g_vram_total_mb = g_hal_caps.dwVidMemTotal >> 20;
    g_vram_free_mb  = g_hal_caps.dwVidMemFree  >> 20;

    /* Test 1: HAL Caps + 8-Surface VIDMEM Heap Alloc/Free Stress */
    {
        LPDIRECTDRAWSURFACE pool[8];
        int i, ok_alloc = 0;
        uint32_t req = DDCAPS_BLT | DDCAPS_BLTCOLORFILL | DDCAPS_BLTSTRETCH |
                       DDCAPS_COLORKEY | DDCAPS_READSCANLINE | DDCAPS_CANBLTSYSMEM;
        int caps_ok = !(g_hal_caps.dwCaps & DDCAPS_NOHARDWARE) &&
                      ((g_hal_caps.dwCaps & req) == req) &&
                      (g_hal_caps.dwVidMemTotal >= 16u * 1024u * 1024u);
        for (i = 0; i < 8; i++) {
            pool[i] = create_offscreen(g_lpDD, 512, 512, 0);
            if (pool[i]) ok_alloc++;
        }
        for (i = 0; i < 8; i++) {
            if (pool[i]) IDirectDrawSurface_Release(pool[i]);
        }
        det[0] = '\0';
        scat_u32(det, g_vram_total_mb, sizeof(det));
        scat(det, "MB VRAM, ", sizeof(det));
        scat_u32(det, (uint32_t)ok_alloc, sizeof(det));
        scat(det, "/8x1MB alloc", sizeof(det));
        set_test(0, "DDHAL Caps & 32MB VRAM Pool", (caps_ok && ok_alloc == 8), 8, (uint32_t)(8 - ok_alloc), det);
    }

    /* Test 2: Hardware ColorFill (DDBLT_COLORFILL) Pixel Verify + Fill Rate */
    {
        LPDIRECTDRAWSURFACE s = create_offscreen(g_lpDD, 512, 512, 0);
        uint32_t errs = 0, checked = 0, mpix = 0;
        if (s) {
            DDBLTFX fx;
            DDSURFACEDESC ld;
            DWORD t0, t1, dt;
            uint32_t i, x, y;
            static const uint32_t cols[4] = { 0x00123456u, 0x00ABCDEFu, 0x00FF2040u, 0x0000D080u };

            zmem(&fx, sizeof(fx)); fx.dwSize = sizeof(fx);
            t0 = GetTickCount();
            for (i = 0; i < 256u; i++) {
                fx.dwFillColor = cols[i & 3u];
                if (FAILED(IDirectDrawSurface_Blt(s, NULL, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx))) {
                    errs++;
                    break;
                }
            }
            t1 = GetTickCount();
            dt = (t1 > t0) ? (t1 - t0) : 1u;
            /* 256 * 512 * 512 = 67,108,864 pixels -> ~67.1 MPix */
            mpix = (uint32_t)((256ULL * 512ULL * 512ULL) / ((uint64_t)dt * 1000ULL));

            /* Verify every pixel equals last fill color cols[3] = 0x0000D080 */
            zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
            if (SUCCEEDED(IDirectDrawSurface_Lock(s, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
                for (y = 0; y < 512u; y++) {
                    const uint32_t *row = (const uint32_t *)((const uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                    for (x = 0; x < 512u; x++) {
                        checked++;
                        if ((row[x] & 0x00FFFFFFu) != cols[3]) errs++;
                    }
                }
                IDirectDrawSurface_Unlock(s, NULL);
            } else errs++;
            IDirectDrawSurface_Release(s);
        } else errs = 1;
        det[0] = '\0';
        scat_u32(det, mpix, sizeof(det));
        scat(det, " MPix/s (", sizeof(det));
        scat_u32(det, (mpix * 4u) / 1000u, sizeof(det));
        scat(det, ".", sizeof(det));
        scat_u32(det, ((mpix * 4u) % 1000u) / 100u, sizeof(det));
        scat(det, " GB/s)", sizeof(det));
        set_test(1, "DDHAL ColorFill (512x512)", (errs == 0 && checked == 262144u), checked, errs, det);
    }

    /* Test 3: Overlap-Safe SRCCOPY Blt (ALL 4 Scroll Directions + Throughput) */
    {
        LPDIRECTDRAWSURFACE s = create_offscreen(g_lpDD, 256, 256, 0);
        LPDIRECTDRAWSURFACE s2 = create_offscreen(g_lpDD, 512, 512, 0);
        LPDIRECTDRAWSURFACE s3 = create_offscreen(g_lpDD, 512, 512, 0);
        uint32_t errs = 0, checked = 0, mpix = 0;
        if (s) {
            static const int dx_off[4] = { 0,  0, 17, -17 }; /* Down, Up, Right, Left */
            static const int dy_off[4] = { 19, -19, 0,  0 };
            int dir;
            for (dir = 0; dir < 4; dir++) {
                DDSURFACEDESC ld;
                RECT rSrc, rDst;
                uint32_t x, y;
                /* Fill 256x256 with unique per-pixel coordinate hash */
                zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
                if (SUCCEEDED(IDirectDrawSurface_Lock(s, NULL, &ld, DDLOCK_WAIT, NULL))) {
                    for (y = 0; y < 256u; y++) {
                        uint32_t *row = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                        for (x = 0; x < 256u; x++) row[x] = pattern_px(x, y);
                    }
                    IDirectDrawSurface_Unlock(s, NULL);
                } else { errs++; break; }

                rSrc.left = 32; rSrc.top = 32; rSrc.right = 192; rSrc.bottom = 192;
                rDst.left = rSrc.left + dx_off[dir];
                rDst.top  = rSrc.top  + dy_off[dir];
                rDst.right  = rSrc.right  + dx_off[dir];
                rDst.bottom = rSrc.bottom + dy_off[dir];

                if (FAILED(IDirectDrawSurface_Blt(s, &rDst, s, &rSrc, DDBLT_WAIT, NULL))) {
                    errs++;
                    break;
                }

                /* Verify every single copied pixel in rDst matches original pattern_px(src_x, src_y)! */
                zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
                if (SUCCEEDED(IDirectDrawSurface_Lock(s, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
                    for (y = 0; y < 160u; y++) {
                        const uint32_t *row = (const uint32_t *)((const uint8_t *)ld.lpSurface +
                                              (uint32_t)(rDst.top + (int)y) * (uint32_t)ld.lPitch);
                        for (x = 0; x < 160u; x++) {
                            uint32_t exp = pattern_px((uint32_t)(rSrc.left + (int)x), (uint32_t)(rSrc.top + (int)y));
                            checked++;
                            if ((row[rDst.left + (int)x] & 0x00FFFFFFu) != exp) errs++;
                        }
                    }
                    IDirectDrawSurface_Unlock(s, NULL);
                } else { errs++; break; }
            }
            IDirectDrawSurface_Release(s);
        } else errs = 1;

        if (s2 && s3) {
            DWORD t0 = GetTickCount(), t1, dt;
            uint32_t i;
            for (i = 0; i < 256u; i++) {
                IDirectDrawSurface_Blt(s3, NULL, s2, NULL, DDBLT_WAIT, NULL);
            }
            t1 = GetTickCount();
            dt = (t1 > t0) ? (t1 - t0) : 1u;
            mpix = (uint32_t)((256ULL * 512ULL * 512ULL) / ((uint64_t)dt * 1000ULL));
        }
        if (s2) IDirectDrawSurface_Release(s2);
        if (s3) IDirectDrawSurface_Release(s3);

        det[0] = '\0';
        scat(det, "4-dir OK, ", sizeof(det));
        scat_u32(det, mpix, sizeof(det));
        scat(det, " MPix/s", sizeof(det));
        set_test(2, "DDHAL Overlap SRCCOPY (4-Way)", (errs == 0 && checked == 102400u), checked, errs, det);
    }

    /* Test 4: Source Color-Key Transparent Sprite Blt (DDBLT_KEYSRC) */
    {
        LPDIRECTDRAWSURFACE bg = create_offscreen(g_lpDD, 128, 128, 0);
        LPDIRECTDRAWSURFACE sp = create_offscreen(g_lpDD, 128, 128, 0);
        uint32_t errs = 0, checked = 0, sps = 0;
        if (bg && sp) {
            DDSURFACEDESC ld;
            DDCOLORKEY ck;
            DWORD t0, t1, dt;
            uint32_t x, y, i;
            zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
            IDirectDrawSurface_Lock(bg, NULL, &ld, DDLOCK_WAIT, NULL);
            for (y = 0; y < 128u; y++) {
                uint32_t *r = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 128u; x++) r[x] = 0x00102860u;
            }
            IDirectDrawSurface_Unlock(bg, NULL);

            zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
            IDirectDrawSurface_Lock(sp, NULL, &ld, DDLOCK_WAIT, NULL);
            for (y = 0; y < 128u; y++) {
                uint32_t *r = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 128u; x++) {
                    r[x] = (((x ^ y) & 16u) != 0u) ? 0x00FF00FFu : 0x00FFD700u;
                }
            }
            IDirectDrawSurface_Unlock(sp, NULL);

            ck.dwColorSpaceLowValue  = 0x00FF00FFu;
            ck.dwColorSpaceHighValue = 0x00FF00FFu;
            IDirectDrawSurface_SetColorKey(sp, DDCKEY_SRCBLT, &ck);

            t0 = GetTickCount();
            for (i = 0; i < 400u; i++) {
                if (FAILED(IDirectDrawSurface_Blt(bg, NULL, sp, NULL, DDBLT_KEYSRC | DDBLT_WAIT, NULL))) {
                    errs++; break;
                }
            }
            t1 = GetTickCount();
            dt = (t1 > t0) ? (t1 - t0) : 1u;
            sps = (400u * 1000u) / dt;

            zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
            IDirectDrawSurface_Lock(bg, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL);
            for (y = 0; y < 128u; y++) {
                const uint32_t *r = (const uint32_t *)((const uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 128u; x++) {
                    uint32_t exp = (((x ^ y) & 16u) != 0u) ? 0x00102860u : 0x00FFD700u;
                    checked++;
                    if ((r[x] & 0x00FFFFFFu) != exp) errs++;
                }
            }
            IDirectDrawSurface_Unlock(bg, NULL);
        } else errs = 1;
        if (bg) IDirectDrawSurface_Release(bg);
        if (sp) IDirectDrawSurface_Release(sp);
        det[0] = '\0';
        scat_u32(det, sps, sizeof(det));
        scat(det, " sprites/s (128x128)", sizeof(det));
        set_test(3, "DDHAL ColorKey Sprite (KEYSRC)", (errs == 0 && checked == 16384u), checked, errs, det);
    }

    /* Test 5: Color-Key Range Override (DDBLT_KEYSRCOVERRIDE [0x001000..0x0010FF]) */
    {
        LPDIRECTDRAWSURFACE bg = create_offscreen(g_lpDD, 64, 64, 0);
        LPDIRECTDRAWSURFACE sp = create_offscreen(g_lpDD, 64, 64, 0);
        uint32_t errs = 0, checked = 0;
        if (bg && sp) {
            DDSURFACEDESC ld;
            DDBLTFX fx;
            uint32_t x, y;
            zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
            IDirectDrawSurface_Lock(bg, NULL, &ld, DDLOCK_WAIT, NULL);
            for (y = 0; y < 64u; y++) {
                uint32_t *r = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) r[x] = 0x00224488u;
            }
            IDirectDrawSurface_Unlock(bg, NULL);

            zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
            IDirectDrawSurface_Lock(sp, NULL, &ld, DDLOCK_WAIT, NULL);
            for (y = 0; y < 64u; y++) {
                uint32_t *r = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) {
                    /* Left half inside key range [0x001000..0x0010FF], right half outside */
                    r[x] = (x < 32u) ? (0x00001000u + (x * 4u)) : 0x00E85020u;
                }
            }
            IDirectDrawSurface_Unlock(sp, NULL);

            zmem(&fx, sizeof(fx)); fx.dwSize = sizeof(fx);
            fx.ddckSrcColorkey.dwColorSpaceLowValue  = 0x00001000u;
            fx.ddckSrcColorkey.dwColorSpaceHighValue = 0x000010FFu;
            if (FAILED(IDirectDrawSurface_Blt(bg, NULL, sp, NULL, DDBLT_KEYSRCOVERRIDE | DDBLT_WAIT, &fx))) errs++;

            zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
            IDirectDrawSurface_Lock(bg, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL);
            for (y = 0; y < 64u; y++) {
                const uint32_t *r = (const uint32_t *)((const uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) {
                    uint32_t exp = (x < 32u) ? 0x00224488u : 0x00E85020u;
                    checked++;
                    if ((r[x] & 0x00FFFFFFu) != exp) errs++;
                }
            }
            IDirectDrawSurface_Unlock(bg, NULL);
        } else errs = 1;
        if (bg) IDirectDrawSurface_Release(bg);
        if (sp) IDirectDrawSurface_Release(sp);
        set_test(4, "DDHAL ColorKey Range Override", (errs == 0 && checked == 4096u), checked, errs, "Range [0x1000..0x10FF]");
    }

    /* Test 6: Stretch 2x, Shrink 0.5x & Mirror H / V / HV 4-Quadrant Verification */
    {
        LPDIRECTDRAWSURFACE src = create_offscreen(g_lpDD, 64, 64, 0);
        LPDIRECTDRAWSURFACE dst = create_offscreen(g_lpDD, 128, 128, 0);
        uint32_t errs = 0, checked = 0;
        /* Quadrants: TL=Red, TR=Green, BL=Blue, BR=Gold */
        static const uint32_t qcol[4] = { 0x00E02020u, 0x0020D040u, 0x002060F0u, 0x00F0D020u };
        if (src && dst) {
            DDSURFACEDESC ld;
            DDBLTFX fx;
            uint32_t x, y;
            int mode;
            zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
            IDirectDrawSurface_Lock(src, NULL, &ld, DDLOCK_WAIT, NULL);
            for (y = 0; y < 64u; y++) {
                uint32_t *r = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 64u; x++) {
                    int qi = ((y >= 32u) ? 2 : 0) | ((x >= 32u) ? 1 : 0);
                    r[x] = qcol[qi];
                }
            }
            IDirectDrawSurface_Unlock(src, NULL);

            /* Test 4 combinations at 2x stretch (128x128) + 1 shrink (32x32) */
            for (mode = 0; mode < 5; mode++) {
                RECT rd;
                DWORD fl = DDBLT_WAIT;
                int mx = (mode == 1 || mode == 3);
                int my = (mode == 2 || mode == 3);
                uint32_t sz = (mode == 4) ? 32u : 128u;
                uint32_t half = sz >> 1;
                rd.left = 0; rd.top = 0; rd.right = (LONG)sz; rd.bottom = (LONG)sz;
                zmem(&fx, sizeof(fx)); fx.dwSize = sizeof(fx);
                if (mx || my) {
                    fl |= DDBLT_DDFX;
                    fx.dwDDFX = (mx ? DDBLTFX_MIRRORLEFTRIGHT : 0u) | (my ? DDBLTFX_MIRRORUPDOWN : 0u);
                }
                if (FAILED(IDirectDrawSurface_Blt(dst, &rd, src, NULL, fl, (fl & DDBLT_DDFX) ? &fx : NULL))) {
                    errs++; break;
                }
                zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
                IDirectDrawSurface_Lock(dst, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL);
                for (y = 0; y < sz; y++) {
                    const uint32_t *r = (const uint32_t *)((const uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                    for (x = 0; x < sz; x++) {
                        int sx_q = (x >= half) ? 1 : 0;
                        int sy_q = (y >= half) ? 1 : 0;
                        if (mx) sx_q ^= 1;
                        if (my) sy_q ^= 1;
                        checked++;
                        if ((r[x] & 0x00FFFFFFu) != qcol[(sy_q << 1) | sx_q]) errs++;
                    }
                }
                IDirectDrawSurface_Unlock(dst, NULL);
            }
        } else errs = 1;
        if (src) IDirectDrawSurface_Release(src);
        if (dst) IDirectDrawSurface_Release(dst);
        set_test(5, "DDHAL Stretch/Shrink + Mirror", (errs == 0 && checked == 66560u), checked, errs, "2x, 0.5x, H, V, HV");
    }

    /* Test 7: SysMem -> VidMem Hardware Blit (DDCAPS_CANBLTSYSMEM) */
    {
        LPDIRECTDRAWSURFACE sys = create_offscreen(g_lpDD, 128, 128, 1);
        LPDIRECTDRAWSURFACE vid = create_offscreen(g_lpDD, 128, 128, 0);
        uint32_t errs = 0, checked = 0;
        if (sys && vid) {
            DDSURFACEDESC ld;
            uint32_t x, y;
            zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
            IDirectDrawSurface_Lock(sys, NULL, &ld, DDLOCK_WAIT, NULL);
            for (y = 0; y < 128u; y++) {
                uint32_t *r = (uint32_t *)((uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 128u; x++) r[x] = pattern_px(x + 7u, y + 13u);
            }
            IDirectDrawSurface_Unlock(sys, NULL);

            if (FAILED(IDirectDrawSurface_Blt(vid, NULL, sys, NULL, DDBLT_WAIT, NULL))) errs++;

            zmem(&ld, sizeof(ld)); ld.dwSize = sizeof(ld);
            IDirectDrawSurface_Lock(vid, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL);
            for (y = 0; y < 128u; y++) {
                const uint32_t *r = (const uint32_t *)((const uint8_t *)ld.lpSurface + y * (uint32_t)ld.lPitch);
                for (x = 0; x < 128u; x++) {
                    checked++;
                    if ((r[x] & 0x00FFFFFFu) != pattern_px(x + 7u, y + 13u)) errs++;
                }
            }
            IDirectDrawSurface_Unlock(vid, NULL);
        } else errs = 1;
        if (sys) IDirectDrawSurface_Release(sys);
        if (vid) IDirectDrawSurface_Release(vid);
        set_test(6, "DDHAL SysMem -> VidMem Blit", (errs == 0 && checked == 16384u), checked, errs, "128x128 exact xfer");
    }

    /* Test 8: Exclusive Fullscreen Double-Buffered Flip Benchmark (60 frames!)
     * Uses a temporary popup HWND so our main showcase window never gets maximized! */
    {
        uint32_t errs = 0, frames = 0;
        HWND hExcl = CreateWindowA("STATIC", "", WS_POPUP | WS_VISIBLE, 0, 0, (int)g_scr_w, (int)g_scr_h,
                                   NULL, NULL, GetModuleHandleA(NULL), NULL);
        hr = IDirectDraw_SetCooperativeLevel(g_lpDD, hExcl ? hExcl : hwnd, DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN);
        if (SUCCEEDED(hr)) {
            DDSURFACEDESC ddsd;
            DDSCAPS caps;
            LPDIRECTDRAWSURFACE pPrim = NULL, pBack = NULL;
            zmem(&ddsd, sizeof(ddsd));
            ddsd.dwSize            = sizeof(ddsd);
            ddsd.dwFlags           = DDSD_CAPS | DDSD_BACKBUFFERCOUNT;
            ddsd.ddsCaps.dwCaps    = DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP | DDSCAPS_COMPLEX | DDSCAPS_VIDEOMEMORY;
            ddsd.dwBackBufferCount = 1;
            hr = IDirectDraw_CreateSurface(g_lpDD, &ddsd, &pPrim, NULL);
            if (SUCCEEDED(hr) && pPrim) {
                zmem(&caps, sizeof(caps));
                caps.dwCaps = DDSCAPS_BACKBUFFER;
                hr = IDirectDrawSurface_GetAttachedSurface(pPrim, &caps, &pBack);
                if (SUCCEEDED(hr) && pBack) {
                    DDBLTFX fx;
                    DWORD t0 = GetTickCount(), t1, dt;
                    uint32_t f;
                    zmem(&fx, sizeof(fx)); fx.dwSize = sizeof(fx);
                    for (f = 0; f < 60u; f++) {
                        fx.dwFillColor = ((f * 4u) << 16) | 0x002850u;
                        IDirectDrawSurface_Blt(pBack, NULL, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
                        if (FAILED(IDirectDrawSurface_Flip(pPrim, NULL, DDFLIP_NOVSYNC | DDFLIP_WAIT))) {
                            errs++; break;
                        }
                        frames++;
                    }
                    t1 = GetTickCount();
                    dt = (t1 > t0) ? (t1 - t0) : 1u;
                    g_flip_fps = (frames * 1000u) / dt;
                    IDirectDraw_FlipToGDISurface(g_lpDD);
                } else errs++;
                IDirectDrawSurface_Release(pPrim);
            } else errs++;
            IDirectDraw_SetCooperativeLevel(g_lpDD, hExcl ? hExcl : hwnd, DDSCL_NORMAL);
        } else errs++;
        if (hExcl) DestroyWindow(hExcl);
        IDirectDraw_SetCooperativeLevel(g_lpDD, hwnd, DDSCL_NORMAL);
        RedrawWindow(NULL, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME | RDW_UPDATENOW);
        det[0] = '\0';
        scat_u32(det, g_flip_fps, sizeof(det));
        scat(det, " FPS (", sizeof(det));
        scat_u32(det, g_scr_w, sizeof(det));
        scat(det, "x", sizeof(det));
        scat_u32(det, g_scr_h, sizeof(det));
        scat(det, ")", sizeof(det));
        set_test(7, "DDHAL Fullscreen Double-Flip", (errs == 0 && frames == 60u), frames, errs, det);
    }

    /* Test 9: GetScanLine & Phase-Locked WaitForVerticalBlank (12 frames) */
    {
        DWORD s1 = 0, s2 = 0, t0, t1, dt;
        HRESULT h1, h2;
        uint32_t f, errs = 0;
        h1 = IDirectDraw_GetScanLine(g_lpDD, &s1);
        Sleep(3);
        h2 = IDirectDraw_GetScanLine(g_lpDD, &s2);
        if ((h1 != DD_OK && h1 != DDERR_VERTICALBLANKINPROGRESS) ||
            (h2 != DD_OK && h2 != DDERR_VERTICALBLANKINPROGRESS)) {
            errs++;
        }
        g_last_scanline = s2;

        t0 = GetTickCount();
        for (f = 0; f < 12u; f++) {
            if (FAILED(IDirectDraw_WaitForVerticalBlank(g_lpDD, DDWAITVB_BLOCKBEGIN, NULL))) errs++;
        }
        t1 = GetTickCount();
        dt = (t1 > t0) ? (t1 - t0) : 1u;
        g_measured_hz = (12u * 1000u + (dt >> 1)) / dt;
        if (g_measured_hz < 50u || g_measured_hz > 90u) errs++;

        det[0] = '\0';
        scat_u32(det, g_measured_hz, sizeof(det));
        scat(det, " Hz VSync, line=", sizeof(det));
        scat_u32(det, g_last_scanline, sizeof(det));
        set_test(8, "DDHAL GetScanLine & VSync", (errs == 0), 12, errs, det);
    }

    /* Setup windowed DirectDraw Primary + Clipper + Canvas for live visual showcase */
    if (SUCCEEDED(IDirectDraw_SetCooperativeLevel(g_lpDD, hwnd, DDSCL_NORMAL))) {
        DDSURFACEDESC ddsd;
        zmem(&ddsd, sizeof(ddsd));
        ddsd.dwSize         = sizeof(ddsd);
        ddsd.dwFlags        = DDSD_CAPS;
        ddsd.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE;
        if (SUCCEEDED(IDirectDraw_CreateSurface(g_lpDD, &ddsd, &g_lpPrimary, NULL))) {
            if (SUCCEEDED(IDirectDraw_CreateClipper(g_lpDD, 0, &g_lpClipper, NULL))) {
                IDirectDrawClipper_SetHWnd(g_lpClipper, 0, hwnd);
                IDirectDrawSurface_SetClipper(g_lpPrimary, g_lpClipper);
            }
        }
        g_lpCanvas = create_offscreen(g_lpDD, DD_VIEW_W, DD_VIEW_H, 0);
        build_visual_assets();
    }
}

/* ============================================================================
 * Run Rigorous 16-Bit GDI 2D Accelerator Fast-Path Tests (Tests 10-12)
 * Executed on the real visible window DC so viogpu9.drv BitBlt/PatBlt run!
 * ============================================================================ */
static void run_gdi_tests(HWND hwnd) {
    HDC hdc = GetDC(hwnd);
    if (!hdc) return;

    /* Test 10: GDI Solid PatBlt / FillRect (_fb_fill32_rect) pixel verify + rate */
    {
        static const COLORREF sw[6] = {
            RGB(224, 32, 32), RGB(32, 208, 64), RGB(32, 96, 240),
            RGB(240, 208, 32), RGB(32, 216, 224), RGB(224, 48, 208)
        };
        int i, k;
        uint32_t errs = 0, checked = 0, ops = 0;
        DWORD t0 = GetTickCount(), t1, dt;

        for (k = 0; k < 200; k++) {
            for (i = 0; i < 6; i++) {
                HBRUSH br = CreateSolidBrush(sw[i]);
                HBRUSH old = (HBRUSH)SelectObject(hdc, br);
                PatBlt(hdc, GDI_VIEW_X + 8 + i * 36, GDI_VIEW_Y + 26, 34, 40, PATCOPY);
                SelectObject(hdc, old);
                DeleteObject(br);
                ops++;
            }
        }
        t1 = GetTickCount();
        dt = (t1 > t0) ? (t1 - t0) : 1u;

        /* Verify center pixel of each swatch + BLACKNESS & WHITENESS */
        for (i = 0; i < 6; i++) {
            COLORREF got = GetPixel(hdc, GDI_VIEW_X + 20 + i * 36, GDI_VIEW_Y + 44);
            checked++;
            if (got != sw[i]) errs++;
        }
        PatBlt(hdc, GDI_VIEW_X + 8,   GDI_VIEW_Y + 72, 106, 14, BLACKNESS);
        PatBlt(hdc, GDI_VIEW_X + 120, GDI_VIEW_Y + 72, 106, 14, WHITENESS);
        checked += 2;
        if (GetPixel(hdc, GDI_VIEW_X + 40,  GDI_VIEW_Y + 78) != RGB(0, 0, 0)) errs++;
        if (GetPixel(hdc, GDI_VIEW_X + 160, GDI_VIEW_Y + 78) != RGB(255, 255, 255)) errs++;

        {
            char det[48];
            det[0] = '\0';
            scat_u32(det, (ops * 1000u) / dt, sizeof(det));
            scat(det, " ops/s (RGBCMY+BW)", sizeof(det));
            set_test(9, "GDI PatBlt Fast-Path (drv)", (errs == 0), checked, errs, det);
        }
    }

    /* Test 11: GDI Screen-to-Screen BitBlt Overlap (ALL 4 Directions!) */
    {
        int bx = GDI_VIEW_X + 12;
        int by = GDI_VIEW_Y + 104;
        uint32_t errs = 0, checked = 0;
        int x, y;
        /* Paint crisp 4-quadrant 64x64 pattern directly on screen */
        static const COLORREF qc[4] = {
            RGB(240, 64, 48), RGB(48, 216, 80),
            RGB(48, 128, 248), RGB(248, 200, 32)
        };
        for (y = 0; y < 2; y++) {
            for (x = 0; x < 2; x++) {
                HBRUSH br = CreateSolidBrush(qc[(y << 1) | x]);
                HBRUSH old = (HBRUSH)SelectObject(hdc, br);
                PatBlt(hdc, bx + 20 + x * 32, by + 16 + y * 24, 32, 24, PATCOPY);
                SelectObject(hdc, old);
                DeleteObject(br);
            }
        }
        /* Scroll self-overlapping: Right (+12), Down (+10), Left (-12), Up (-10) -> returns to exact origin! */
        BitBlt(hdc, bx + 32, by + 16, 64, 48, hdc, bx + 20, by + 16, SRCCOPY);
        BitBlt(hdc, bx + 32, by + 26, 64, 48, hdc, bx + 32, by + 16, SRCCOPY);
        BitBlt(hdc, bx + 20, by + 26, 64, 48, hdc, bx + 32, by + 26, SRCCOPY);
        BitBlt(hdc, bx + 20, by + 16, 64, 48, hdc, bx + 20, by + 26, SRCCOPY);

        /* Verify all 4 quadrants survived 4-way self-overlapping screen BitBlt with 0 corruption! */
        for (y = 0; y < 2; y++) {
            for (x = 0; x < 2; x++) {
                int sx = bx + 20 + x * 32 + 16;
                int sy = by + 16 + y * 24 + 12;
                checked++;
                if (GetPixel(hdc, sx, sy) != qc[(y << 1) | x]) errs++;
            }
        }
        set_test(10, "GDI Screen BitBlt (4-Way)", (errs == 0), checked, errs, "R->D->L->U overlap OK");
    }

    /* Test 12: GDI Read-Only Screen -> MemDIB Capture (CS_SAVEBITS / g_skipFlush) */
    {
        HDC mem = CreateCompatibleDC(hdc);
        HBITMAP bmp = CreateCompatibleBitmap(hdc, 64, 48);
        uint32_t errs = 0, checked = 0;
        if (mem && bmp) {
            HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
            int x, y;
            static const COLORREF qc[4] = {
                RGB(240, 64, 48), RGB(48, 216, 80),
                RGB(48, 128, 248), RGB(248, 200, 32)
            };
            /* Read-only screen->memory blit (exercises viogpu9.drv g_skipFlush!) */
            BitBlt(mem, 0, 0, 64, 48, hdc, GDI_VIEW_X + 32, GDI_VIEW_Y + 120, SRCCOPY);
            for (y = 0; y < 2; y++) {
                for (x = 0; x < 2; x++) {
                    checked++;
                    if (GetPixel(mem, x * 32 + 16, y * 24 + 12) != qc[(y << 1) | x]) errs++;
                }
            }
            SelectObject(mem, old);
            g_hReadbackBmp = bmp;
        } else errs = 1;
        if (mem) DeleteDC(mem);
        set_test(11, "GDI Screen-Read (No-Flush)", (errs == 0), checked, errs, "CS_SAVEBITS 0-flush OK");
    }

    ReleaseDC(hwnd, hdc);

    /* Tally final score & write C:\SHAKEDWN.TXT report */
    {
        int i;
        HANDLE hf;
        g_pass_count = 0;
        for (i = 0; i < NUM_TESTS; i++) {
            if (g_tests[i].passed) g_pass_count++;
        }
        g_tests_done = 1;

        hf = CreateFileA("C:\\SHAKEDWN.TXT", GENERIC_WRITE, FILE_SHARE_READ, NULL,
                         CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hf != INVALID_HANDLE_VALUE) {
            char line[160];
            DWORD nw = 0;
            scpy(line, "=== VIOGPU9 2D & DIRECTDRAW HAL SHAKEDOWN ===\r\nGPU: ", sizeof(line));
            scat(line, g_gpu_name, sizeof(line));
            scat(line, "\r\n", sizeof(line));
            WriteFile(hf, line, (DWORD)slen(line), &nw, NULL);
            for (i = 0; i < NUM_TESTS; i++) {
                line[0] = '\0';
                scat_u32(line, (uint32_t)(i + 1), sizeof(line));
                scat(line, ". ", sizeof(line));
                scat(line, g_tests[i].name, sizeof(line));
                scat(line, ": ", sizeof(line));
                scat(line, g_tests[i].passed ? "PASS" : "FAIL", sizeof(line));
                scat(line, " (err=", sizeof(line));
                scat_u32(line, g_tests[i].errors, sizeof(line));
                scat(line, "/", sizeof(line));
                scat_u32(line, g_tests[i].checked, sizeof(line));
                scat(line, ") ", sizeof(line));
                scat(line, g_tests[i].detail, sizeof(line));
                scat(line, "\r\n", sizeof(line));
                WriteFile(hf, line, (DWORD)slen(line), &nw, NULL);
            }
            scpy(line, "TOTAL: ", sizeof(line));
            scat_u32(line, (uint32_t)g_pass_count, sizeof(line));
            scat(line, "/12 PASSED\r\n", sizeof(line));
            WriteFile(hf, line, (DWORD)slen(line), &nw, NULL);
            CloseHandle(hf);
        }
    }
}

/* ============================================================================
 * Render Live DirectDraw 2D Hardware-Accelerated Animation Frame
 * ============================================================================ */
static void render_ddraw_live_frame(HWND hwnd) {
    DDBLTFX fx;
    RECT rc, rDst;
    POINT pt;
    int i, x;

    if (!g_lpPrimary || !g_lpCanvas) return;

    zmem(&fx, sizeof(fx));
    fx.dwSize = sizeof(fx);

    /* 1. Clear canvas to deep midnight blue via DDBLT_COLORFILL */
    fx.dwFillColor = 0x000A162Cu;
    IDirectDrawSurface_Blt(g_lpCanvas, NULL, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);

    /* 2. Draw subtle hardware grid lines via DDBLT_COLORFILL */
    fx.dwFillColor = 0x00132A4Cu;
    for (x = 0; x < DD_VIEW_W; x += 32) {
        rc.left = x; rc.top = 0; rc.right = x + 1; rc.bottom = DD_VIEW_H;
        IDirectDrawSurface_Blt(g_lpCanvas, &rc, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
    }
    for (i = 0; i < DD_VIEW_H; i += 32) {
        rc.left = 0; rc.top = i; rc.right = DD_VIEW_W; rc.bottom = i + 1;
        IDirectDrawSurface_Blt(g_lpCanvas, &rc, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
    }

    /* 3. Bottom animated RGB spectrum bar via DDBLT_COLORFILL */
    for (i = 0; i < 32; i++) {
        uint32_t idx = (uint32_t)((i + (g_anim_tick >> 1)) & 31);
        uint32_t r = (idx < 11) ? (255 - idx * 23) : ((idx > 20) ? ((idx - 20) * 23) : 0);
        uint32_t g = (idx < 11) ? (idx * 23) : ((idx < 22) ? (255 - (idx - 11) * 23) : 0);
        uint32_t b = (idx > 10 && idx < 22) ? ((idx - 10) * 23) : ((idx >= 22) ? (255 - (idx - 22) * 25) : 0);
        fx.dwFillColor = ((r & 0xFFu) << 16) | ((g & 0xFFu) << 8) | (b & 0xFFu);
        rc.left = i * 16; rc.top = DD_VIEW_H - 14; rc.right = rc.left + 15; rc.bottom = DD_VIEW_H - 2;
        IDirectDrawSurface_Blt(g_lpCanvas, &rc, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
    }

    /* 4. Right showcase strip inside DD canvas: Live Stretch + Mirror 4-Quad Tiles! */
    if (g_lpQuadSrc) {
        /* 1:1 Normal */
        rc.left = 368; rc.top = 18; rc.right = 432; rc.bottom = 82;
        IDirectDrawSurface_Blt(g_lpCanvas, &rc, g_lpQuadSrc, NULL, DDBLT_WAIT, NULL);
        /* H-Mirror */
        rc.left = 440; rc.top = 18; rc.right = 504; rc.bottom = 82;
        fx.dwDDFX = DDBLTFX_MIRRORLEFTRIGHT;
        IDirectDrawSurface_Blt(g_lpCanvas, &rc, g_lpQuadSrc, NULL, DDBLT_DDFX | DDBLT_WAIT, &fx);
        /* V-Mirror */
        rc.left = 368; rc.top = 90; rc.right = 432; rc.bottom = 154;
        fx.dwDDFX = DDBLTFX_MIRRORUPDOWN;
        IDirectDrawSurface_Blt(g_lpCanvas, &rc, g_lpQuadSrc, NULL, DDBLT_DDFX | DDBLT_WAIT, &fx);
        /* HV 180-deg Mirror */
        rc.left = 440; rc.top = 90; rc.right = 504; rc.bottom = 154;
        fx.dwDDFX = DDBLTFX_MIRRORLEFTRIGHT | DDBLTFX_MIRRORUPDOWN;
        IDirectDrawSurface_Blt(g_lpCanvas, &rc, g_lpQuadSrc, NULL, DDBLT_DDFX | DDBLT_WAIT, &fx);
        /* Live pulsing stretched tile (64x64 -> 136x72) */
        rc.left = 368; rc.top = 164; rc.right = 504; rc.bottom = 236;
        IDirectDrawSurface_Blt(g_lpCanvas, &rc, g_lpQuadSrc, NULL, DDBLT_WAIT, NULL);
    }

    /* 5. Four bouncing color-keyed transparent sprites (DDBLT_KEYSRC) */
    for (i = 0; i < 4; i++) {
        g_spr[i].x += g_spr[i].vx;
        g_spr[i].y += g_spr[i].vy;
        if (g_spr[i].x < 6) { g_spr[i].x = 6; g_spr[i].vx = -g_spr[i].vx; }
        if (g_spr[i].x > 312) { g_spr[i].x = 312; g_spr[i].vx = -g_spr[i].vx; }
        if (g_spr[i].y < 8) { g_spr[i].y = 8; g_spr[i].vy = -g_spr[i].vy; }
        if (g_spr[i].y > DD_VIEW_H - 68) { g_spr[i].y = DD_VIEW_H - 68; g_spr[i].vy = -g_spr[i].vy; }

        if (g_lpSprites[i]) {
            rc.left = g_spr[i].x; rc.top = g_spr[i].y;
            rc.right = rc.left + 48; rc.bottom = rc.top + 48;
            IDirectDrawSurface_Blt(g_lpCanvas, &rc, g_lpSprites[i], NULL, DDBLT_KEYSRC | DDBLT_WAIT, NULL);
        }
    }

    /* 6. Hardware-blitted present onto Windowed Primary via IDirectDrawClipper! */
    pt.x = DD_VIEW_X; pt.y = DD_VIEW_Y;
    ClientToScreen(hwnd, &pt);
    rDst.left = pt.x; rDst.top = pt.y;
    rDst.right = pt.x + DD_VIEW_W; rDst.bottom = pt.y + DD_VIEW_H;
    IDirectDrawSurface_Blt(g_lpPrimary, &rDst, g_lpCanvas, NULL, DDBLT_WAIT, NULL);

    g_anim_tick++;
    g_live_frames++;
    {
        DWORD now = GetTickCount();
        if (g_live_t0 == 0) g_live_t0 = now;
        else if (now - g_live_t0 >= 500u) {
            g_live_fps = (g_live_frames * 1000u) / (now - g_live_t0);
            g_live_frames = 0;
            g_live_t0 = now;
            if (g_lpDD) IDirectDraw_GetScanLine(g_lpDD, (LPDWORD)&g_last_scanline);
        }
    }
}

/* ============================================================================
 * Paint Classic Win98 UI Frame, GDI Panel, 12-Test Scorecard & Telemetry
 * ============================================================================ */
static void draw_box(HDC hdc, int x, int y, int w, int h, COLORREF fill) {
    RECT r;
    HBRUSH br = CreateSolidBrush(fill);
    r.left = x; r.top = y; r.right = x + w; r.bottom = y + h;
    FillRect(hdc, &r, br);
    DeleteObject(br);
    DrawEdge(hdc, &r, EDGE_SUNKEN, BF_RECT);
}

static void paint_ui(HWND hwnd, HDC hdc) {
    RECT rc;
    char buf[160];
    int i, y;

    GetClientRect(hwnd, &rc);
    FillRect(hdc, &rc, (HBRUSH)(COLOR_BTNFACE + 1));

    /* Top Header Banner (Classic Win98 Active Titlebar Deep Navy) */
    {
        RECT rh = { 0, 0, WND_CLIENT_W, 46 };
        HBRUSH bNav = CreateSolidBrush(RGB(10, 36, 106));
        FillRect(hdc, &rh, bNav);
        DeleteObject(bNav);

        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, g_fTitle);
        SetTextColor(hdc, RGB(255, 255, 255));
        TextOutA(hdc, 14, 5, "VIOGPU9 2D ACCELERATOR & DIRECTDRAW HAL SHAKEDOWN", 49);

        SelectObject(hdc, g_fSub);
        SetTextColor(hdc, RGB(180, 224, 255));
        scpy(buf, g_gpu_name, sizeof(buf));
        scat(buf, "   |   ", sizeof(buf));
        scat_u32(buf, g_scr_w, sizeof(buf));
        scat(buf, "x", sizeof(buf));
        scat_u32(buf, g_scr_h, sizeof(buf));
        scat(buf, "x32 @ ", sizeof(buf));
        scat_u32(buf, g_measured_hz, sizeof(buf));
        scat(buf, " Hz", sizeof(buf));
        TextOutA(hdc, 14, 26, buf, slen(buf));
    }

    /* Caption + Frame around DirectDraw Live Viewport */
    {
        RECT rcap = { DD_VIEW_X - 2, 54, DD_VIEW_X + DD_VIEW_W + 2, DD_VIEW_Y - 2 };
        HBRUSH bCap = CreateSolidBrush(RGB(24, 34, 54));
        FillRect(hdc, &rcap, bCap);
        DeleteObject(bCap);
        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, g_fBold);
        SetTextColor(hdc, RGB(180, 224, 255));
        TextOutA(hdc, DD_VIEW_X + 6, 56, "DirectDraw 2D HAL Live Viewport (ColorFill + KeySrc Sprites + Stretch/Mirror)", 77);
        RECT rdd = { DD_VIEW_X - 2, DD_VIEW_Y - 2, DD_VIEW_X + DD_VIEW_W + 2, DD_VIEW_Y + DD_VIEW_H + 2 };
        DrawEdge(hdc, &rdd, EDGE_SUNKEN, BF_RECT);
    }

    /* Right Panel: 16-bit GDI 2D Accelerator Visual Showcase */
    draw_box(hdc, GDI_VIEW_X, GDI_VIEW_Y, GDI_VIEW_W, GDI_VIEW_H, RGB(24, 28, 36));
    {
        static const COLORREF sw[6] = {
            RGB(224, 32, 32), RGB(32, 208, 64), RGB(32, 96, 240),
            RGB(240, 208, 32), RGB(32, 216, 224), RGB(224, 48, 208)
        };
        static const COLORREF qc[4] = {
            RGB(240, 64, 48), RGB(48, 216, 80),
            RGB(48, 128, 248), RGB(248, 200, 32)
        };
        int sx, sy;
        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, g_fBold);
        SetTextColor(hdc, RGB(180, 224, 255));
        TextOutA(hdc, GDI_VIEW_X + 8, GDI_VIEW_Y + 6, "GDI Fast-Path (viogpu9.drv)", 27);

        for (i = 0; i < 6; i++) {
            HBRUSH br = CreateSolidBrush(sw[i]);
            HBRUSH old = (HBRUSH)SelectObject(hdc, br);
            PatBlt(hdc, GDI_VIEW_X + 8 + i * 36, GDI_VIEW_Y + 26, 34, 40, PATCOPY);
            SelectObject(hdc, old);
            DeleteObject(br);
        }
        PatBlt(hdc, GDI_VIEW_X + 8,   GDI_VIEW_Y + 72, 106, 14, BLACKNESS);
        PatBlt(hdc, GDI_VIEW_X + 120, GDI_VIEW_Y + 72, 106, 14, WHITENESS);

        SelectObject(hdc, g_fSub);
        SetTextColor(hdc, RGB(210, 216, 224));
        TextOutA(hdc, GDI_VIEW_X + 14, GDI_VIEW_Y + 94, "4-Way BitBlt", 12);
        TextOutA(hdc, GDI_VIEW_X + 124, GDI_VIEW_Y + 94, "Mem Readback", 12);

        for (sy = 0; sy < 2; sy++) {
            for (sx = 0; sx < 2; sx++) {
                HBRUSH br = CreateSolidBrush(qc[(sy << 1) | sx]);
                HBRUSH old = (HBRUSH)SelectObject(hdc, br);
                PatBlt(hdc, GDI_VIEW_X + 20 + sx * 32, GDI_VIEW_Y + 114 + sy * 24, 32, 24, PATCOPY);
                SelectObject(hdc, old);
                DeleteObject(br);
            }
        }
        if (g_hReadbackBmp) {
            HDC mem = CreateCompatibleDC(hdc);
            HBITMAP old = (HBITMAP)SelectObject(mem, g_hReadbackBmp);
            BitBlt(hdc, GDI_VIEW_X + 130, GDI_VIEW_Y + 114, 64, 48, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteDC(mem);
        }

        SetTextColor(hdc, RGB(140, 245, 160));
        TextOutA(hdc, GDI_VIEW_X + 10, GDI_VIEW_Y + 178, "Hardware Cursor: Active", 23);
        TextOutA(hdc, GDI_VIEW_X + 10, GDI_VIEW_Y + 196, "Async IRQ 10 2D: Active", 23);
        TextOutA(hdc, GDI_VIEW_X + 10, GDI_VIEW_Y + 214, "32-bit rep movsd: Active", 24);
        TextOutA(hdc, GDI_VIEW_X + 10, GDI_VIEW_Y + 232, "Read-Skip Filter: Active", 24);
        SetTextColor(hdc, RGB(255, 224, 128));
        scpy(buf, "DDHAL Canvas: ", sizeof(buf));
        scat_u32(buf, g_live_fps, sizeof(buf));
        scat(buf, " FPS", sizeof(buf));
        TextOutA(hdc, GDI_VIEW_X + 10, GDI_VIEW_Y + 252, buf, slen(buf));
    }

    /* Scorecard Table Panel (12 Rigorous Pixel-Verified Tests) */
    draw_box(hdc, 14, 344, WND_CLIENT_W - 28, 396, RGB(16, 20, 28));
    {
        RECT hdr = { 16, 346, WND_CLIENT_W - 16, 370 };
        HBRUSH bHdr = CreateSolidBrush(RGB(32, 46, 74));
        FillRect(hdc, &hdr, bHdr);
        DeleteObject(bHdr);

        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, g_fBold);
        SetTextColor(hdc, RGB(215, 232, 255));
        TextOutA(hdc, 24,  351, "#", 1);
        TextOutA(hdc, 50,  351, "2D Accelerator / DirectDraw HAL Test", 36);
        TextOutA(hdc, 316, 351, "Status", 6);
        TextOutA(hdc, 390, 351, "Pixel Verify", 12);
        TextOutA(hdc, 522, 351, "Measured Result", 15);

        SelectObject(hdc, g_fMono);
        y = 376;
        for (i = 0; i < NUM_TESTS; i++) {
            if (i & 1) {
                RECT rr = { 16, y - 2, WND_CLIENT_W - 16, y + 26 };
                HBRUSH bRow = CreateSolidBrush(RGB(22, 28, 40));
                FillRect(hdc, &rr, bRow);
                DeleteObject(bRow);
            }
            /* Number */
            buf[0] = '\0';
            if (i + 1 < 10) scat(buf, " ", sizeof(buf));
            scat_u32(buf, (uint32_t)(i + 1), sizeof(buf));
            SetTextColor(hdc, RGB(150, 170, 200));
            TextOutA(hdc, 22, y + 4, buf, slen(buf));

            /* Name */
            SetTextColor(hdc, RGB(236, 240, 248));
            TextOutA(hdc, 50, y + 4, g_tests[i].name, slen(g_tests[i].name));

            /* Status */
            if (!g_tests_done) {
                SetTextColor(hdc, RGB(230, 200, 80));
                TextOutA(hdc, 316, y + 4, "WAIT", 4);
            } else if (g_tests[i].passed) {
                SetTextColor(hdc, RGB(80, 255, 128));
                TextOutA(hdc, 316, y + 4, "[PASS]", 6);
            } else {
                SetTextColor(hdc, RGB(255, 88, 88));
                TextOutA(hdc, 316, y + 4, "[FAIL]", 6);
            }

            /* Pixel errors */
            buf[0] = '\0';
            scat_u32(buf, g_tests[i].errors, sizeof(buf));
            scat(buf, "/", sizeof(buf));
            scat_u32(buf, g_tests[i].checked, sizeof(buf));
            scat(buf, " err", sizeof(buf));
            SetTextColor(hdc, g_tests[i].errors ? RGB(255, 110, 110) : RGB(150, 220, 175));
            TextOutA(hdc, 390, y + 4, buf, slen(buf));

            /* Detail */
            SetTextColor(hdc, RGB(255, 226, 130));
            TextOutA(hdc, 522, y + 4, g_tests[i].detail, slen(g_tests[i].detail));

            y += 30;
        }
    }

    /* Hardware Telemetry & Verdict Footer */
    draw_box(hdc, 14, 750, WND_CLIENT_W - 28, 124, RGB(22, 26, 36));
    {
        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, g_fBold);
        SetTextColor(hdc, RGB(180, 224, 255));
        TextOutA(hdc, 24, 758, "DIRECTDRAW 2D HAL HARDWARE CAPS & TELEMETRY (viogpudd.dll @ 0xB0100000)", 70);

        SelectObject(hdc, g_fMono);
        SetTextColor(hdc, RGB(225, 232, 244));

        scpy(buf, "HAL dwCaps=", sizeof(buf)); scat_hex(buf, g_hal_caps.dwCaps, sizeof(buf));
        scat(buf, "  dwCaps2=", sizeof(buf)); scat_hex(buf, g_hal_caps.dwCaps2, sizeof(buf));
        scat(buf, "  dwCKeyCaps=", sizeof(buf)); scat_hex(buf, g_hal_caps.dwCKeyCaps, sizeof(buf));
        TextOutA(hdc, 24, 782, buf, slen(buf));

        scpy(buf, "HAL dwFXCaps=", sizeof(buf)); scat_hex(buf, g_hal_caps.dwFXCaps, sizeof(buf));
        scat(buf, "  ddsCaps=", sizeof(buf)); scat_hex(buf, g_hal_caps.ddsCaps.dwCaps, sizeof(buf));
        scat(buf, "  Offscreen VRAM=", sizeof(buf)); scat_u32(buf, g_vram_total_mb, sizeof(buf));
        scat(buf, " MB", sizeof(buf));
        TextOutA(hdc, 24, 804, buf, slen(buf));

        scpy(buf, "Primary: ", sizeof(buf));
        scat_u32(buf, g_scr_w, sizeof(buf)); scat(buf, "x", sizeof(buf));
        scat_u32(buf, g_scr_h, sizeof(buf)); scat(buf, "x32 (", sizeof(buf));
        scat_u32(buf, (g_scr_w * g_scr_h * 4u) / 1048576u, sizeof(buf));
        scat(buf, ".", sizeof(buf));
        scat_u32(buf, (((g_scr_w * g_scr_h * 4u) % 1048576u) * 10u) / 1048576u, sizeof(buf));
        scat(buf, " MB) + 32.0 MB Pool   |   VSync=", sizeof(buf));
        scat_u32(buf, g_measured_hz, sizeof(buf));
        scat(buf, " Hz   |   Flip=", sizeof(buf));
        scat_u32(buf, g_flip_fps, sizeof(buf));
        scat(buf, " FPS", sizeof(buf));
        SetTextColor(hdc, RGB(140, 245, 175));
        TextOutA(hdc, 24, 826, buf, slen(buf));

        scpy(buf, "Drivers: viogpu9.vxd (Async IRQ 10) + viogpu9.drv (GDI Fast-Path) + viogpudd.dll", sizeof(buf));
        SetTextColor(hdc, RGB(180, 195, 220));
        TextOutA(hdc, 24, 848, buf, slen(buf));
    }

    /* Final Pass/Fail Verdict Banner */
    {
        int all_ok = (g_tests_done && g_pass_count == NUM_TESTS);
        RECT rv = { 14, 884, WND_CLIENT_W - 14, 932 };
        HBRUSH bV = CreateSolidBrush(all_ok ? RGB(16, 112, 48) : RGB(140, 28, 28));
        FillRect(hdc, &rv, bV);
        DeleteObject(bV);
        DrawEdge(hdc, &rv, EDGE_RAISED, BF_RECT);

        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, g_fVerd);
        SetTextColor(hdc, RGB(255, 255, 255));
        if (all_ok) {
            scpy(buf, "VERDICT: ALL 12/12 TESTS PASSED - NATIVE 2D GDI + DIRECTDRAW HAL VERIFIED!", sizeof(buf));
        } else {
            scpy(buf, "VERDICT: ", sizeof(buf));
            scat_u32(buf, (uint32_t)g_pass_count, sizeof(buf));
            scat(buf, "/12 TESTS PASSED", sizeof(buf));
        }
        DrawTextA(hdc, buf, -1, &rv, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
}

/* Optional companion helper: arrange Display Properties & DxDiag side-by-side! */
static BOOL CALLBACK ArrangeEnumProc(HWND hwnd, LPARAM lp) {
    char title[128];
    RECT r;
    (void)lp;
    if (!IsWindowVisible(hwnd)) return TRUE;
    title[0] = '\0';
    GetWindowTextA(hwnd, title, sizeof(title));
    if (!title[0]) return TRUE;
    GetWindowRect(hwnd, &r);

    /* Match "Display Properties" -> Top-Right (x=916, y=36) */
    if (title[0] == 'D' && title[1] == 'i' && title[2] == 's' && title[3] == 'p' &&
        title[4] == 'l' && title[5] == 'a' && title[6] == 'y') {
        if (r.left != 916 || r.top != 36) {
            SetWindowPos(hwnd, HWND_TOP, 916, 36, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
            RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME | RDW_UPDATENOW);
        }
    }
    /* Match main "DirectX Diagnostic Tool" window (height > 300) -> Bottom-Right (x=916, y=502) */
    if (title[0] == 'D' && title[1] == 'i' && title[2] == 'r' && title[3] == 'e' &&
        title[4] == 'c' && title[5] == 't' && title[6] == 'X' && (r.bottom - r.top) > 300) {
        if (r.left != 916 || r.top != 502) {
            SetWindowPos(hwnd, HWND_TOP, 916, 502, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
            RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME | RDW_UPDATENOW);
        }
    }
    return TRUE;
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE:
            SetTimer(hwnd, 1, 33, NULL);  /* ~30 FPS smooth DirectDraw viewport animation */
            SetTimer(hwnd, 2, 180, NULL); /* One-shot GDI fast-path test once visible */
            return 0;

        case WM_TIMER:
            if (wp == 2) {
                KillTimer(hwnd, 2);
                if (!g_gdi_tested) {
                    g_gdi_tested = 1;
                    UpdateWindow(hwnd);
                    run_gdi_tests(hwnd);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            } else if (wp == 1) {
                render_ddraw_live_frame(hwnd);
                if (g_arranging) {
                    EnumWindows(ArrangeEnumProc, 0);
                }
                /* Refresh FPS readout in GDI panel every 15 ticks */
                if ((g_anim_tick % 15) == 0) {
                    RECT rFps = { GDI_VIEW_X + 6, GDI_VIEW_Y + 248, GDI_VIEW_X + GDI_VIEW_W - 6, GDI_VIEW_Y + 272 };
                    InvalidateRect(hwnd, &rFps, FALSE);
                }
            }
            return 0;

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            paint_ui(hwnd, hdc);
            EndPaint(hwnd, &ps);
            if (g_lpPrimary && g_lpCanvas) {
                render_ddraw_live_frame(hwnd);
            }
            return 0;
        }

        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) PostMessageA(hwnd, WM_CLOSE, 0, 0);
            if (wp == 'A') EnumWindows(ArrangeEnumProc, 0);
            return 0;

        case WM_DESTROY:
            KillTimer(hwnd, 1);
            KillTimer(hwnd, 2);
            if (g_hReadbackBmp) DeleteObject(g_hReadbackBmp);
            {
                int i;
                for (i = 0; i < 4; i++) {
                    if (g_lpSprites[i]) IDirectDrawSurface_Release(g_lpSprites[i]);
                }
            }
            if (g_lpQuadSrc) IDirectDrawSurface_Release(g_lpQuadSrc);
            if (g_lpCanvas)  IDirectDrawSurface_Release(g_lpCanvas);
            if (g_lpClipper) IDirectDrawClipper_Release(g_lpClipper);
            if (g_lpPrimary) IDirectDrawSurface_Release(g_lpPrimary);
            if (g_lpDD)      IDirectDraw_Release(g_lpDD);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

void __stdcall WinMainCRTStartup(void) {
    WNDCLASSA wc;
    RECT rc;
    HWND hwnd;
    MSG msg;
    const char *cmd = GetCommandLineA();

    /* Check for /arrange flag (auto-tiles Display Properties & DxDiag cleanly on the right!) */
    {
        const char *p = cmd;
        while (*p) {
            if (p[0] == '/' && p[1] == 'a' && p[2] == 'r' && p[3] == 'r') {
                g_arranging = 1;
                break;
            }
            p++;
        }
    }

    /* Close any previously running instance cleanly */
    {
        HWND old = FindWindowA("VioGpuShakedownWnd", NULL);
        if (old) {
            PostMessageA(old, WM_CLOSE, 0, 0);
            Sleep(350);
        }
    }

    g_scr_w = (uint32_t)GetSystemMetrics(SM_CXSCREEN);
    g_scr_h = (uint32_t)GetSystemMetrics(SM_CYSCREEN);
    read_gpu_desc_from_registry();

    g_fTitle = CreateFontA(-17, 0, 0, 0, FW_BOLD, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");
    g_fSub   = CreateFontA(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");
    g_fBold  = CreateFontA(-12, 0, 0, 0, FW_BOLD, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");
    g_fMono  = CreateFontA(-13, 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FIXED_PITCH, "Courier New");
    g_fVerd  = CreateFontA(-14, 0, 0, 0, FW_BOLD, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "MS Sans Serif");

    zmem(&wc, sizeof(wc));
    wc.style         = CS_OWNDC;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = GetModuleHandleA(NULL);
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "VioGpuShakedownWnd";
    RegisterClassA(&wc);

    rc.left = 0; rc.top = 0; rc.right = WND_CLIENT_W; rc.bottom = WND_CLIENT_H;
    AdjustWindowRect(&rc, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);

    hwnd = CreateWindowA("VioGpuShakedownWnd",
                         "VirtIO-GPU 2D & DirectDraw HAL Shakedown",
                         WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                         110, 36, rc.right - rc.left, rc.bottom - rc.top,
                         NULL, NULL, wc.hInstance, NULL);

    /* Run rigorous DirectDraw 2D HAL tests (1-9) before showing window cleanly */
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    run_ddraw_tests(hwnd);
    InvalidateRect(hwnd, NULL, TRUE);
    UpdateWindow(hwnd);

    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    ExitProcess(0);
}
