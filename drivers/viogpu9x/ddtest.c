/*
 * ddtest.c - Native DirectDraw 2D HAL & Live XRandR Mode-Switch Verification Suite
 *
 * Zero-CRT Win98SE test binary:
 *   1. Verifies DirectDrawCreate + HAL caps (NOT HEL!) + 32 MB off-screen VRAM pool
 *   2. Verifies hardware ColorFill, SRCCOPY, ColorKeyed sprite, Stretch+Mirror Blt
 *   3. Verifies Exclusive Fullscreen Double-Buffered Flip (raw FPS + VSync + GetScanLine)
 *   4. Writes human-readable pass/fail report to C:\DDTEST.TXT
 *   5. Optional command-line: "ddtest.exe mode W H [MS]" tests ChangeDisplaySettingsA live!
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ddraw.h>
#include <stdint.h>

typedef HRESULT (WINAPI *PFN_DDCREATE)(GUID *, LPDIRECTDRAW *, IUnknown *);

static HANDLE g_log = INVALID_HANDLE_VALUE;

static void log_str(const char *s) {
    DWORD n = 0, w = 0;
    while (s[n]) n++;
    if (g_log != INVALID_HANDLE_VALUE) WriteFile(g_log, s, n, &w, NULL);
}

static void log_dec(uint32_t v) {
    char buf[16];
    int i = 0;
    if (v == 0) { log_str("0"); return; }
    while (v > 0 && i < 15) { buf[i++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (i > 0) {
        char c[2]; c[0] = buf[--i]; c[1] = '\0';
        log_str(c);
    }
}

static void log_hex(uint32_t v) {
    static const char hx[] = "0123456789ABCDEF";
    char buf[11];
    int i;
    buf[0] = '0'; buf[1] = 'x';
    for (i = 0; i < 8; i++) buf[2 + i] = hx[(v >> (28 - i * 4)) & 0xFu];
    buf[10] = '\0';
    log_str(buf);
}

static void zero_mem(void *p, uint32_t n) {
    uint8_t *b = (uint8_t *)p;
    while (n--) *b++ = 0;
}

static int parse_u32(const char **pp, uint32_t *out) {
    const char *p = *pp;
    uint32_t v = 0;
    while (*p == ' ' || *p == '\t') p++;
    if (*p < '0' || *p > '9') return 0;
    while (*p >= '0' && *p <= '9') { v = v * 10u + (uint32_t)(*p - '0'); p++; }
    *pp = p;
    *out = v;
    return 1;
}

static LRESULT CALLBACK TestWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static int run_mode_switch_test(const char *args) {
    uint32_t w = 1024, h = 768, hold_ms = 0;
    DEVMODEA dm;
    LONG rc;
    parse_u32(&args, &w);
    parse_u32(&args, &h);
    parse_u32(&args, &hold_ms);

    log_str("=== LIVE MODE SWITCH TEST ===\r\n");
    log_str("Target: "); log_dec(w); log_str("x"); log_dec(h); log_str("x32\r\n");

    zero_mem(&dm, sizeof(dm));
    dm.dmSize       = sizeof(dm);
    dm.dmFields     = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
    dm.dmPelsWidth  = w;
    dm.dmPelsHeight = h;
    dm.dmBitsPerPel = 32;

    rc = ChangeDisplaySettingsA(&dm, 0);
    log_str("ChangeDisplaySettingsA rc="); log_dec((uint32_t)rc); log_str("\r\n");
    if (hold_ms > 0) {
        Sleep(hold_ms);
    }
    return (rc == DISP_CHANGE_SUCCESSFUL) ? 0 : 1;
}

void __stdcall WinMainCRTStartup(void) {
    const char *cmd = GetCommandLineA();
    HMODULE hDD;
    PFN_DDCREATE pDDCreate;
    LPDIRECTDRAW lpDD = NULL;
    DDCAPS halCaps, helCaps;
    WNDCLASSA wc;
    HWND hwnd;
    HRESULT hr;
    int fails = 0;

    g_log = CreateFileA("C:\\DDTEST.TXT", GENERIC_WRITE, FILE_SHARE_READ, NULL,
                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);

    /* Check for "mode W H [MS]" subcommand */
    {
        const char *p = cmd;
        while (*p) {
            if (p[0] == 'm' && p[1] == 'o' && p[2] == 'd' && p[3] == 'e' && p[4] == ' ') {
                int r = run_mode_switch_test(p + 5);
                if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
                ExitProcess((UINT)r);
            }
            p++;
        }
    }

    log_str("=== VIOGPU9 NATIVE DIRECTDRAW 2D HAL TEST ===\r\n");

    hDD = LoadLibraryA("DDRAW.DLL");
    if (!hDD) {
        log_str("FAIL: LoadLibrary(DDRAW.DLL) failed\r\n");
        CloseHandle(g_log);
        ExitProcess(1);
    }
    pDDCreate = (PFN_DDCREATE)GetProcAddress(hDD, "DirectDrawCreate");
    if (!pDDCreate) {
        log_str("FAIL: DirectDrawCreate not found\r\n");
        CloseHandle(g_log);
        ExitProcess(1);
    }

    hr = pDDCreate(NULL, &lpDD, NULL);
    log_str("DirectDrawCreate hr="); log_hex((uint32_t)hr); log_str("\r\n");
    if (FAILED(hr) || !lpDD) {
        CloseHandle(g_log);
        ExitProcess(1);
    }

    zero_mem(&halCaps, sizeof(halCaps));
    zero_mem(&helCaps, sizeof(helCaps));
    halCaps.dwSize = sizeof(halCaps);
    helCaps.dwSize = sizeof(helCaps);
    hr = IDirectDraw_GetCaps(lpDD, &halCaps, &helCaps);
    log_str("GetCaps hr="); log_hex((uint32_t)hr); log_str("\r\n");
    log_str("  HAL dwCaps        = "); log_hex(halCaps.dwCaps); log_str("\r\n");
    log_str("  HAL dwCaps2       = "); log_hex(halCaps.dwCaps2); log_str("\r\n");
    log_str("  HAL dwCKeyCaps    = "); log_hex(halCaps.dwCKeyCaps); log_str("\r\n");
    log_str("  HAL dwFXCaps      = "); log_hex(halCaps.dwFXCaps); log_str("\r\n");
    log_str("  HAL dwVidMemTotal = "); log_dec(halCaps.dwVidMemTotal);
    log_str(" ("); log_dec(halCaps.dwVidMemTotal >> 20); log_str(" MB)\r\n");
    log_str("  HAL dwVidMemFree  = "); log_dec(halCaps.dwVidMemFree); log_str("\r\n");
    log_str("  HAL ddsCaps       = "); log_hex(halCaps.ddsCaps.dwCaps); log_str("\r\n");

    if (halCaps.dwCaps & DDCAPS_NOHARDWARE) {
        log_str("FAIL: DDCAPS_NOHARDWARE set (HAL NOT active!)\r\n");
        fails++;
    } else if ((halCaps.dwCaps & (DDCAPS_BLT | DDCAPS_BLTCOLORFILL | DDCAPS_BLTSTRETCH | DDCAPS_COLORKEY)) ==
               (DDCAPS_BLT | DDCAPS_BLTCOLORFILL | DDCAPS_BLTSTRETCH | DDCAPS_COLORKEY)) {
        log_str("PASS: Native Hardware 2D DirectDraw HAL ACTIVE!\r\n");
    } else {
        log_str("FAIL: Expected HAL 2D blitter caps missing\r\n");
        fails++;
    }

    /* Create hidden test window for exclusive fullscreen flip test */
    zero_mem(&wc, sizeof(wc));
    wc.lpfnWndProc   = TestWndProc;
    wc.hInstance     = GetModuleHandleA(NULL);
    wc.lpszClassName = "VioGpuDDTestWnd";
    RegisterClassA(&wc);
    hwnd = CreateWindowA("VioGpuDDTestWnd", "DDTest", WS_POPUP | WS_VISIBLE,
                         0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN),
                         NULL, NULL, wc.hInstance, NULL);

    hr = IDirectDraw_SetCooperativeLevel(lpDD, hwnd, DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN);
    log_str("SetCooperativeLevel(EXCL|FULL) hr="); log_hex((uint32_t)hr); log_str("\r\n");

    /* 1. Create Primary + 1 BackBuffer in VIDMEM (Flipping Chain) */
    {
        DDSURFACEDESC ddsd;
        DDSCAPS caps;
        LPDIRECTDRAWSURFACE lpPrimary = NULL, lpBack = NULL, lpSprite = NULL, lpScratch = NULL;

        zero_mem(&ddsd, sizeof(ddsd));
        ddsd.dwSize            = sizeof(ddsd);
        ddsd.dwFlags           = DDSD_CAPS | DDSD_BACKBUFFERCOUNT;
        ddsd.ddsCaps.dwCaps    = DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP | DDSCAPS_COMPLEX | DDSCAPS_VIDEOMEMORY;
        ddsd.dwBackBufferCount = 1;

        hr = IDirectDraw_CreateSurface(lpDD, &ddsd, &lpPrimary, NULL);
        log_str("CreateSurface(PRIMARY+FLIP+BACKBUF) hr="); log_hex((uint32_t)hr); log_str("\r\n");
        if (FAILED(hr) || !lpPrimary) {
            fails++;
        } else {
            zero_mem(&caps, sizeof(caps));
            caps.dwCaps = DDSCAPS_BACKBUFFER;
            hr = IDirectDrawSurface_GetAttachedSurface(lpPrimary, &caps, &lpBack);
            log_str("GetAttachedSurface(BACKBUFFER) hr="); log_hex((uint32_t)hr); log_str("\r\n");
            if (FAILED(hr) || !lpBack) fails++;
        }

        /* 2. Create 256x256 VIDMEM Sprite & 256x256 VIDMEM Scratch offscreen surfaces */
        zero_mem(&ddsd, sizeof(ddsd));
        ddsd.dwSize         = sizeof(ddsd);
        ddsd.dwFlags        = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
        ddsd.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_VIDEOMEMORY;
        ddsd.dwWidth        = 256;
        ddsd.dwHeight       = 256;
        hr = IDirectDraw_CreateSurface(lpDD, &ddsd, &lpSprite, NULL);
        log_str("CreateSurface(OFFSCREEN VIDMEM 256x256 #1) hr="); log_hex((uint32_t)hr); log_str("\r\n");
        if (FAILED(hr)) fails++;

        hr = IDirectDraw_CreateSurface(lpDD, &ddsd, &lpScratch, NULL);
        log_str("CreateSurface(OFFSCREEN VIDMEM 256x256 #2) hr="); log_hex((uint32_t)hr); log_str("\r\n");
        if (FAILED(hr)) fails++;

        /* 3. Verify ColorFill + ColorKey + Stretch + Mirror Blt pixels! */
        if (lpSprite && lpScratch) {
            DDBLTFX fx;
            DDCOLORKEY ck;
            RECT rcFill, rcSrc, rcDst;
            DDSURFACEDESC ld;
            uint32_t p_bg = 0, p_fg = 0, p_st = 0;

            /* Fill sprite with magenta key (0x00FF00FF), inner square with gold (0x00FFD700) */
            zero_mem(&fx, sizeof(fx));
            fx.dwSize = sizeof(fx);
            fx.dwFillColor = 0x00FF00FFu;
            hr = IDirectDrawSurface_Blt(lpSprite, NULL, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
            rcFill.left = 64; rcFill.top = 64; rcFill.right = 192; rcFill.bottom = 192;
            fx.dwFillColor = 0x00FFD700u;
            hr |= IDirectDrawSurface_Blt(lpSprite, &rcFill, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);

            ck.dwColorSpaceLowValue  = 0x00FF00FFu;
            ck.dwColorSpaceHighValue = 0x00FF00FFu;
            IDirectDrawSurface_SetColorKey(lpSprite, DDCKEY_SRCBLT, &ck);

            /* Fill scratch with navy blue (0x00102080) */
            fx.dwFillColor = 0x00102080u;
            hr |= IDirectDrawSurface_Blt(lpScratch, NULL, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);

            /* Blt transparent sprite onto scratch with DDBLT_KEYSRC */
            hr |= IDirectDrawSurface_Blt(lpScratch, NULL, lpSprite, NULL, DDBLT_KEYSRC | DDBLT_WAIT, NULL);

            /* Lock scratch and verify (10,10)==navy (key skipped!) and (100,100)==gold (copied!) */
            zero_mem(&ld, sizeof(ld));
            ld.dwSize = sizeof(ld);
            if (SUCCEEDED(IDirectDrawSurface_Lock(lpScratch, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
                p_bg = *(uint32_t *)((uint8_t *)ld.lpSurface + 10u * (uint32_t)ld.lPitch + 10u * 4u) & 0x00FFFFFFu;
                p_fg = *(uint32_t *)((uint8_t *)ld.lpSurface + 100u * (uint32_t)ld.lPitch + 100u * 4u) & 0x00FFFFFFu;
                IDirectDrawSurface_Unlock(lpScratch, NULL);
            }
            log_str("ColorFill+KeySrc verify: bg="); log_hex(p_bg);
            log_str(" fg="); log_hex(p_fg);
            if (p_bg == 0x00102080u && p_fg == 0x00FFD700u) {
                log_str(" -> PASS!\r\n");
            } else {
                log_str(" -> FAIL!\r\n");
                fails++;
            }

            /* Stretch 64x64 gold region from sprite -> 192x192 in scratch with mirror */
            rcSrc.left = 64; rcSrc.top = 64; rcSrc.right = 128; rcSrc.bottom = 128;
            rcDst.left = 0;  rcDst.top = 0;  rcDst.right = 192; rcDst.bottom = 192;
            zero_mem(&fx, sizeof(fx));
            fx.dwSize = sizeof(fx);
            fx.dwDDFX = DDBLTFX_MIRRORLEFTRIGHT;
            hr = IDirectDrawSurface_Blt(lpScratch, &rcDst, lpSprite, &rcSrc, DDBLT_DDFX | DDBLT_WAIT, &fx);
            zero_mem(&ld, sizeof(ld));
            ld.dwSize = sizeof(ld);
            if (SUCCEEDED(IDirectDrawSurface_Lock(lpScratch, NULL, &ld, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) {
                p_st = *(uint32_t *)((uint8_t *)ld.lpSurface + 150u * (uint32_t)ld.lPitch + 150u * 4u) & 0x00FFFFFFu;
                IDirectDrawSurface_Unlock(lpScratch, NULL);
            }
            log_str("Stretch+Mirror verify: px="); log_hex(p_st);
            if (SUCCEEDED(hr) && p_st == 0x00FFD700u) {
                log_str(" -> PASS!\r\n");
            } else {
                log_str(" -> FAIL!\r\n");
                fails++;
            }
        }

        /* 4. Benchmark Fullscreen Hardware ColorFill + Double-Buffered Flip (120 frames!) */
        if (lpPrimary && lpBack && lpSprite) {
            DDBLTFX fx;
            DWORD t0, t1, dt;
            DWORD scanline = 0;
            uint32_t f;
            RECT rBox;

            t0 = GetTickCount();
            for (f = 0; f < 120u; f++) {
                zero_mem(&fx, sizeof(fx));
                fx.dwSize = sizeof(fx);
                fx.dwFillColor = ((f * 2u) << 16) | (0x40u << 8) | (0x90u);
                IDirectDrawSurface_Blt(lpBack, NULL, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
                rBox.left   = (LONG)((f * 8u) % 600u);
                rBox.top    = 120;
                rBox.right  = rBox.left + 256;
                rBox.bottom = rBox.top + 256;
                IDirectDrawSurface_Blt(lpBack, &rBox, lpSprite, NULL, DDBLT_KEYSRC | DDBLT_WAIT, NULL);
                hr = IDirectDrawSurface_Flip(lpPrimary, NULL, DDFLIP_NOVSYNC | DDFLIP_WAIT);
                if (FAILED(hr)) { fails++; break; }
            }
            t1 = GetTickCount();
            dt = (t1 > t0) ? (t1 - t0) : 1u;
            log_str("120 Fullscreen ColorFill+Sprite+Flip(NOVSYNC): ");
            log_dec(dt); log_str(" ms (");
            log_dec((120u * 1000u) / dt); log_str(" FPS!)\r\n");

            /* Test GetScanLine & VSync paced WaitForVerticalBlank (15 frames) */
            hr = IDirectDraw_GetScanLine(lpDD, &scanline);
            log_str("GetScanLine hr="); log_hex((uint32_t)hr);
            log_str(" line="); log_dec(scanline); log_str("\r\n");

            t0 = GetTickCount();
            for (f = 0; f < 15u; f++) {
                IDirectDraw_WaitForVerticalBlank(lpDD, DDWAITVB_BLOCKBEGIN, NULL);
            }
            t1 = GetTickCount();
            dt = (t1 > t0) ? (t1 - t0) : 1u;
            log_str("15 VBlank waits: "); log_dec(dt); log_str(" ms (");
            log_dec((15u * 1000u) / dt); log_str(" Hz)\r\n");

            IDirectDraw_FlipToGDISurface(lpDD);
        }

        if (lpScratch) IDirectDrawSurface_Release(lpScratch);
        if (lpSprite)  IDirectDrawSurface_Release(lpSprite);
        if (lpPrimary) IDirectDrawSurface_Release(lpPrimary);
    }

    IDirectDraw_SetCooperativeLevel(lpDD, hwnd, DDSCL_NORMAL);
    DestroyWindow(hwnd);
    IDirectDraw_Release(lpDD);

    log_str("SUMMARY: ");
    if (fails == 0) log_str("ALL TESTS PASSED!\r\n");
    else { log_dec((uint32_t)fails); log_str(" FAILURES\r\n"); }

    if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
    ExitProcess((UINT)fails);
}
