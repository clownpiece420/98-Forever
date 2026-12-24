/*
 * viogputest.c - Native Windows 98 SE VirtIO-GPU 2D & VirGL Probe Test Harness
 *
 * Compiled with i686-w64-mingw32-gcc, links strictly against KERNEL32.dll & USER32.dll
 * (zero MSVCRT runtime dependency so it runs on stock Win98SE out of the box).
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "viogpu_ioctl.h"

static void zero_mem(void *p, DWORD n) {
    BYTE *b = (BYTE *)p;
    while (n--) *b++ = 0;
}

static HANDLE g_log = INVALID_HANDLE_VALUE;

static void log_raw(const char *s, DWORD len) {
    DWORD bw;
    if (g_log != INVALID_HANDLE_VALUE) {
        WriteFile(g_log, s, len, &bw, NULL);
        FlushFileBuffers(g_log);
    }
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, len, &bw, NULL);
}

static void log_str(const char *s) {
    DWORD n = 0;
    while (s[n]) n++;
    log_raw(s, n);
}

static void log_hex(DWORD v) {
    static const char hx[] = "0123456789ABCDEF";
    char b[11];
    int i;
    b[0] = '0'; b[1] = 'x';
    for (i = 0; i < 8; i++) b[2 + i] = hx[(v >> (28 - i * 4)) & 0xF];
    b[10] = 0;
    log_str(b);
}

static void log_dec(DWORD v) {
    char b[16];
    int i = 0, j;
    char rev[16];
    if (v == 0) { log_str("0"); return; }
    while (v > 0 && i < 15) { b[i++] = (char)('0' + (v % 10)); v /= 10; }
    for (j = 0; j < i; j++) rev[j] = b[i - 1 - j];
    rev[i] = 0;
    log_str(rev);
}

static void log_reg_str(HKEY root, const char *sub, const char *val) {
    HKEY hk = NULL;
    char buf[128];
    DWORD sz = sizeof(buf) - 1, typ = 0;
    if (RegOpenKeyExA(root, sub, 0, KEY_READ, &hk) == ERROR_SUCCESS) {
        if (RegQueryValueExA(hk, val, NULL, &typ, (LPBYTE)buf, &sz) == ERROR_SUCCESS) {
            buf[sz] = 0;
            log_str("  REG "); log_str(sub); log_str("\\"); log_str(val);
            log_str(" = "); log_str(buf); log_str("\r\n");
        }
        RegCloseKey(hk);
    }
}

static void parse_cfg(DWORD *hold_ms, int *do_shutdown, int *desk_mode) {
    HANDLE hf = CreateFileA("C:\\VIOGPU.CFG", GENERIC_READ, FILE_SHARE_READ,
                            NULL, OPEN_EXISTING, 0, NULL);
    char buf[256];
    DWORD br = 0, i;
    if (hf == INVALID_HANDLE_VALUE) return;
    if (ReadFile(hf, buf, sizeof(buf) - 1, &br, NULL) && br > 0) {
        buf[br] = 0;
        for (i = 0; i < br; i++) {
            if (buf[i] == 'h' && buf[i+1] == 'o' && buf[i+2] == 'l' && buf[i+3] == 'd' && buf[i+4] == '=') {
                DWORD sec = 0;
                DWORD k = i + 5;
                while (k < br && buf[k] >= '0' && buf[k] <= '9') {
                    sec = sec * 10 + (DWORD)(buf[k] - '0');
                    k++;
                }
                if (sec > 0 && sec <= 60) *hold_ms = sec * 1000;
            }
            if (buf[i] == 's' && buf[i+1] == 'h' && buf[i+2] == 'u' && buf[i+3] == 't' && buf[i+4] == '=') {
                *do_shutdown = (buf[i+5] == '1') ? 1 : 0;
            }
            if (buf[i] == 'd' && buf[i+1] == 'e' && buf[i+2] == 's' && buf[i+3] == 'k' && buf[i+4] == '=') {
                *desk_mode = (buf[i+5] == '1') ? 1 : 0;
            }
        }
    }
    CloseHandle(hf);
}

static viogpu_cursor_req_t g_cur;
static BYTE g_capset_buf[2048];

void WINAPI WinMainCRTStartup(void) {
    HANDLE hDev;
    DWORD br = 0;
    viogpu_info_t info;
    viogpu_mode_req_t mreq;
    viogpu_mode_resp_t mresp;
    viogpu_rect_req_t rreq;
    viogpu_cursor_move_t cmove;
    DWORD hold_ms = 5000;
    int do_shutdown = 0;
    int desk_mode = 0;
    DWORD i, x, y;
    int errors = 0;

    g_log = CreateFileA("C:\\VIOGPU.LOG", GENERIC_WRITE, FILE_SHARE_READ,
                        NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    parse_cfg(&hold_ms, &do_shutdown, &desk_mode);

    log_str("=== Win98SE VirtIO-GPU Test Harness ===\r\n");

    if (desk_mode) {
        HDC hdc = GetDC(NULL);
        int sw = GetSystemMetrics(SM_CXSCREEN);
        int sh = GetSystemMetrics(SM_CYSCREEN);
        int bpp = hdc ? GetDeviceCaps(hdc, BITSPIXEL) : 0;
        if (hdc) ReleaseDC(NULL, hdc);
        log_str("DESKTOP GDI: "); log_dec((DWORD)sw); log_str("x"); log_dec((DWORD)sh);
        log_str("x"); log_dec((DWORD)bpp); log_str("bpp\r\n");
        log_reg_str(HKEY_CURRENT_CONFIG, "Display\\Settings", "BitsPerPixel");
        log_reg_str(HKEY_CURRENT_CONFIG, "Display\\Settings", "Resolution");
        log_reg_str(HKEY_LOCAL_MACHINE, "System\\CurrentControlSet\\Services\\Class\\Display\\0000\\DEFAULT", "drv");
        log_reg_str(HKEY_LOCAL_MACHINE, "System\\CurrentControlSet\\Services\\Class\\Display\\0000\\DEFAULT", "minivdd");
        log_reg_str(HKEY_LOCAL_MACHINE, "System\\CurrentControlSet\\Services\\Class\\Display\\0001\\DEFAULT", "drv");
        log_reg_str(HKEY_LOCAL_MACHINE, "System\\CurrentControlSet\\Services\\Class\\Display\\0001\\DEFAULT", "minivdd");
        log_reg_str(HKEY_LOCAL_MACHINE, "System\\CurrentControlSet\\Services\\Class\\Display\\0002\\DEFAULT", "drv");
        log_reg_str(HKEY_LOCAL_MACHINE, "System\\CurrentControlSet\\Services\\Class\\Display\\0002\\DEFAULT", "minivdd");
        if (sw < 640 || sh < 480 || bpp != 32) {
            log_str("FAIL: Expected 32bpp desktop!\r\n");
            errors++;
        }
        /* Open already-loaded static/mini-VDD VIOGPU9 without FILE_FLAG_DELETE_ON_CLOSE */
        hDev = CreateFileA("\\\\.\\VIOGPU9", 0, 0, NULL, 0, 0, NULL);
        if (hDev == INVALID_HANDLE_VALUE) {
            hDev = CreateFileA("\\\\.\\VIOGPU9.VXD", 0, 0, NULL, 0, 0, NULL);
        }
        if (hDev == INVALID_HANDLE_VALUE) {
            log_str("FAIL: Open static VIOGPU9 err="); log_dec(GetLastError()); log_str("\r\n");
            errors++;
            goto done;
        }
        zero_mem(&info, sizeof(info));
        if (!DeviceIoControl(hDev, IOCTL_VIOGPU_GET_INFO, NULL, 0,
                             &info, sizeof(info), &br, NULL)) {
            log_str("FAIL: GET_INFO err="); log_dec(GetLastError()); log_str("\r\n");
            errors++;
        } else {
            log_str("INFO: flags="); log_hex(info.flags);
            log_str(" cur="); log_dec(info.cur_w); log_str("x"); log_dec(info.cur_h);
            log_str("x"); log_dec(info.cur_bpp);
            log_str(" capsets="); log_dec(info.num_capsets);
            log_str(" cmds="); log_dec(info.cmd_count);
            log_str(" errs="); log_dec(info.err_count);
            log_str("\r\n");
            if (info.err_count != 0 || !(info.flags & VIOGPU_FLAG_SCANOUT_ACTIVE)) errors++;
        }
        Sleep(2000);
        if (info.fb_linear && info.cur_w && info.cur_h) {
            HANDLE hbmp = CreateFileA("C:\\DESKTOP.BMP", GENERIC_WRITE, 0, NULL,
                                      CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            if (hbmp != INVALID_HANDLE_VALUE) {
                BYTE hdr[54];
                DWORD bw2 = 0, isz = info.cur_w * info.cur_h * 4u;
                zero_mem(hdr, sizeof(hdr));
                hdr[0] = 'B'; hdr[1] = 'M';
                *(DWORD *)(hdr + 2)  = 54u + isz;
                *(DWORD *)(hdr + 10) = 54u;
                *(DWORD *)(hdr + 14) = 40u;
                *(LONG  *)(hdr + 18) = (LONG)info.cur_w;
                *(LONG  *)(hdr + 22) = -(LONG)info.cur_h;
                *(WORD  *)(hdr + 26) = 1u;
                *(WORD  *)(hdr + 28) = 32u;
                *(DWORD *)(hdr + 34) = isz;
                WriteFile(hbmp, hdr, 54u, &bw2, NULL);
                WriteFile(hbmp, (const void *)info.fb_linear, isz, &bw2, NULL);
                FlushFileBuffers(hbmp);
                CloseHandle(hbmp);
                log_str("OK: Saved live 800x600x32 desktop to C:\\DESKTOP.BMP\r\n");
            }
        }
        Sleep(hold_ms);
        CloseHandle(hDev);
        goto done;
    }

    hDev = CreateFileA("\\\\.\\VIOGPU9.VXD", 0, 0, NULL, 0,
                       FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (hDev == INVALID_HANDLE_VALUE) {
        DWORD e1 = GetLastError();
        log_str("WARN: CreateFile(\\\\.\\VIOGPU9.VXD) err=");
        log_dec(e1);
        log_str(", trying full path...\r\n");
        hDev = CreateFileA("\\\\.\\C:\\WINDOWS\\SYSTEM\\VIOGPU9.VXD", 0, 0, NULL, 0,
                           FILE_FLAG_DELETE_ON_CLOSE, NULL);
        if (hDev == INVALID_HANDLE_VALUE) {
            DWORD e2 = GetLastError();
            log_str("FAIL: CreateFile(full path) err=");
            log_dec(e2);
            log_str("\r\n");
            /* Control check on VWIN32 */
            {
                HANDLE hc = CreateFileA("\\\\.\\VWIN32", 0, 0, NULL, 0, 0, NULL);
                log_str("CTRL: CreateFile(\\\\.\\VWIN32) ");
                if (hc != INVALID_HANDLE_VALUE) {
                    log_str("OK\r\n");
                    CloseHandle(hc);
                } else {
                    log_str("FAIL err="); log_dec(GetLastError()); log_str("\r\n");
                }
            }
            errors++;
            goto done;
        }
    }
    log_str("OK: Opened \\\\.\\VIOGPU9.VXD dynamically!\r\n");

    /* 1. Query Device Info */
    zero_mem(&info, sizeof(info));
    if (!DeviceIoControl(hDev, IOCTL_VIOGPU_GET_INFO, NULL, 0,
                         &info, sizeof(info), &br, NULL)) {
        log_str("FAIL: IOCTL_VIOGPU_GET_INFO err=");
        log_dec(GetLastError()); log_str("\r\n");
        errors++;
        goto cleanup;
    }

    log_str("INFO: abi="); log_hex(info.abi_version);
    log_str(" flags="); log_hex(info.flags);
    log_str(" bdf="); log_hex(info.pci_bdf);
    log_str(" irq="); log_dec(info.irq_line);
    log_str("\r\n");
    log_str("FEAT: lo="); log_hex(info.feat_lo);
    log_str(" hi="); log_hex(info.feat_hi);
    log_str(" scanouts="); log_dec(info.num_scanouts);
    log_str(" capsets="); log_dec(info.num_capsets);
    log_str(" pref="); log_dec(info.display_w); log_str("x"); log_dec(info.display_h);
    log_str("\r\n");

    /* 2. Probe VirGL Capsets if VIRTIO_GPU_F_VIRGL is enabled */
    if ((info.flags & VIOGPU_FLAG_VIRGL) && info.num_capsets > 0) {
        log_str("VIRGL: 3D acceleration advertised by host!\r\n");
        for (i = 0; i < info.num_capsets && i < 8; i++) {
            viogpu_capset_info_t ci;
            viogpu_capset_req_t creq;
            zero_mem(&ci, sizeof(ci));
            if (DeviceIoControl(hDev, IOCTL_VIOGPU_GET_CAPSET_INFO, &i, sizeof(i),
                                &ci, sizeof(ci), &br, NULL)) {
                log_str("  CAPSET["); log_dec(i);
                log_str("]: id="); log_dec(ci.capset_id);
                log_str(" max_ver="); log_dec(ci.max_version);
                log_str(" max_sz="); log_dec(ci.max_size);
                log_str("\r\n");

                if (ci.max_size > 0 && ci.max_size <= sizeof(g_capset_buf)) {
                    creq.capset_id = ci.capset_id;
                    creq.capset_version = ci.max_version;
                    zero_mem(g_capset_buf, sizeof(g_capset_buf));
                    if (DeviceIoControl(hDev, IOCTL_VIOGPU_GET_CAPSET, &creq, sizeof(creq),
                                        g_capset_buf, ci.max_size, &br, NULL)) {
                        /* First two DWORDs of virgl_caps_v1/v2 are max_version & prim_mask,
                           and glsl_level is at offset 0x4C in v1/v2 */
                        DWORD d0 = *(DWORD *)(g_capset_buf + 0);
                        DWORD d1 = *(DWORD *)(g_capset_buf + 4);
                        DWORD d2 = *(DWORD *)(g_capset_buf + 8);
                        log_str("    GET_CAPSET OK bytes="); log_dec(br);
                        log_str(" hdr=["); log_hex(d0); log_str(", ");
                        log_hex(d1); log_str(", "); log_hex(d2); log_str("]\r\n");
                    } else {
                        log_str("    GET_CAPSET FAIL err="); log_dec(GetLastError()); log_str("\r\n");
                        errors++;
                    }
                }
            } else {
                log_str("  CAPSET_INFO FAIL err="); log_dec(GetLastError()); log_str("\r\n");
                errors++;
            }
        }
    } else {
        log_str("VIRGL: not offered on this device (2D mode)\r\n");
    }

    /* 3. Set 800x600x32 Mode & Verify PR_SHARED Ring-3 Framebuffer Access */
    mreq.width = 800; mreq.height = 600; mreq.bpp = 32; mreq.flags = 0;
    zero_mem(&mresp, sizeof(mresp));
    if (!DeviceIoControl(hDev, IOCTL_VIOGPU_SET_MODE, &mreq, sizeof(mreq),
                         &mresp, sizeof(mresp), &br, NULL)) {
        log_str("FAIL: IOCTL_VIOGPU_SET_MODE err="); log_dec(GetLastError()); log_str("\r\n");
        errors++;
        goto cleanup;
    }
    log_str("OK: SET_MODE 800x600x32 fb_linear="); log_hex(mresp.fb_linear);
    log_str(" fb_size="); log_dec(mresp.fb_size);
    log_str(" res_id="); log_dec(mresp.res_id);
    log_str("\r\n");

    /* 4. Draw Ring-0 Test Pattern */
    i = 0;
    if (!DeviceIoControl(hDev, IOCTL_VIOGPU_DRAW_TEST_PATTERN, &i, sizeof(i),
                         NULL, 0, &br, NULL)) {
        log_str("FAIL: IOCTL_VIOGPU_DRAW_TEST_PATTERN err="); log_dec(GetLastError()); log_str("\r\n");
        errors++;
    } else {
        log_str("OK: Ring-0 test pattern rendered & flushed!\r\n");
    }

    /* 5. Direct Ring-3 Zero-Copy Framebuffer Write + Dirty-Rect Flush! */
    if (mresp.fb_linear >= 0x80000000UL && mresp.fb_linear < 0xC0000000UL) {
        volatile DWORD *fb = (volatile DWORD *)mresp.fb_linear;
        /* Draw a bright lime-green bordered Ring-3 badge in bottom-right corner */
        for (y = 536; y < 584; y++) {
            for (x = 560; x < 760; x++) {
                if (x < 564 || x >= 756 || y < 540 || y >= 580)
                    fb[y * 800 + x] = 0x0000FF40UL;
                else
                    fb[y * 800 + x] = 0x00103818UL;
            }
        }
        /* Diagonal neon stripes inside badge to prove direct Ring-3 pixel writes */
        for (y = 544; y < 576; y++) {
            for (x = 568; x < 752; x++) {
                if (((x + y) & 15) < 4)
                    fb[y * 800 + x] = 0x0040FF80UL;
            }
        }
        rreq.x = 560; rreq.y = 536; rreq.width = 200; rreq.height = 48;
        if (!DeviceIoControl(hDev, IOCTL_VIOGPU_FLUSH_2D, &rreq, sizeof(rreq),
                             NULL, 0, &br, NULL)) {
            log_str("FAIL: Ring-3 dirty-rect FLUSH_2D err="); log_dec(GetLastError()); log_str("\r\n");
            errors++;
        } else {
            log_str("OK: Direct Ring-3 PR_SHARED framebuffer write + partial flush!\r\n");
        }
    } else {
        log_str("FAIL: fb_linear not in PR_SHARED arena!\r\n");
        errors++;
    }

    /* 6. Hardware Cursor via cursorq (VQ 1) */
    zero_mem(&g_cur, sizeof(g_cur));
    g_cur.hot_x = 16; g_cur.hot_y = 16;
    g_cur.x = 400; g_cur.y = 300; g_cur.visible = 1;
    for (y = 0; y < 33; y++) {
        for (x = 0; x < 33; x++) {
            if (x == 16 || y == 16)
                g_cur.pixels[y * 64 + x] = 0xFFFF2040UL; /* opaque bright red crosshair */
            else if (x == 15 || x == 17 || y == 15 || y == 17)
                g_cur.pixels[y * 64 + x] = 0xFFFFFFFFUL; /* white outline */
        }
    }
    if (!DeviceIoControl(hDev, IOCTL_VIOGPU_CURSOR_SET, &g_cur, sizeof(g_cur),
                         NULL, 0, &br, NULL)) {
        log_str("FAIL: CURSOR_SET err="); log_dec(GetLastError()); log_str("\r\n");
        errors++;
    } else {
        cmove.x = 420; cmove.y = 260; cmove.visible = 1;
        if (!DeviceIoControl(hDev, IOCTL_VIOGPU_CURSOR_MOVE, &cmove, sizeof(cmove),
                             NULL, 0, &br, NULL)) {
            log_str("FAIL: CURSOR_MOVE err="); log_dec(GetLastError()); log_str("\r\n");
            errors++;
        } else {
            log_str("OK: Hardware cursorq UPDATE + MOVE succeeded!\r\n");
        }
    }

    /* Re-query final counters */
    if (DeviceIoControl(hDev, IOCTL_VIOGPU_GET_INFO, NULL, 0,
                        &info, sizeof(info), &br, NULL)) {
        log_str("STATS: cmd_count="); log_dec(info.cmd_count);
        log_str(" err_count="); log_dec(info.err_count);
        log_str("\r\n");
        if (info.err_count != 0) errors++;
    }

    /* Hold scanout live so QEMU screendump captures the rendered 2D/cursor frame */
    log_str("HOLDING SCANOUT FOR SCREENDUMP...\r\n");
    Sleep(hold_ms);

cleanup:
    CloseHandle(hDev);
    log_str("OK: Closed VIOGPU9.VXD cleanly.\r\n");

done:
    if (errors == 0)
        log_str("RESULT: PASS (0 errors)\r\n");
    else {
        log_str("RESULT: FAIL (errors="); log_dec((DWORD)errors); log_str(")\r\n");
    }
    if (g_log != INVALID_HANDLE_VALUE) {
        CloseHandle(g_log);
        g_log = INVALID_HANDLE_VALUE;
    }

    if (do_shutdown) {
        ExitWindowsEx(EWX_SHUTDOWN | EWX_FORCE, 0);
    }
    ExitProcess((UINT)errors);
}
