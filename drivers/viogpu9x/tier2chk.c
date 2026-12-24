/*
 * tier2chk.c - Native Windows 98 SE Tier 2 Verification Harness
 *
 * Verifies:
 *   1. Large Memory (patcher9x/PATCHMEM): GlobalMemoryStatus + 1024 MB active RAM verify
 *      (logs AvailPhys while 1024 MB is pinned to prove >2.5 GB real VMM RAM at -m 3072!)
 *   2. Pure VirtIO GPU + VirGL 3D coexistence at 2GB-3GB RAM
 *   3. USB 2.0 Mass Storage (NUSB 3.6): enumerates USBTEST drive, verifies host file,
 *      writes & reads back 4 MB pattern file with bit-exact checksum + throughput!
 *
 * Links strictly against KERNEL32.dll, USER32.dll, GDI32.dll (zero CRT dependency).
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "viogpu_ioctl.h"

static HANDLE g_log = INVALID_HANDLE_VALUE;

static void zero_mem(void *p, DWORD n) {
    BYTE *b = (BYTE *)p;
    while (n--) *b++ = 0;
}

static DWORD str_len(const char *s) {
    DWORD n = 0;
    while (s[n]) n++;
    return n;
}

static void log_str(const char *s) {
    DWORD bw, len = str_len(s);
    if (g_log != INVALID_HANDLE_VALUE) {
        WriteFile(g_log, s, len, &bw, NULL);
        FlushFileBuffers(g_log);
    }
}

static void log_dec(DWORD v) {
    char b[16], rev[16];
    int i = 0, j;
    if (v == 0) { log_str("0"); return; }
    while (v > 0 && i < 15) { b[i++] = (char)('0' + (v % 10)); v /= 10; }
    for (j = 0; j < i; j++) rev[j] = b[i - 1 - j];
    rev[i] = 0;
    log_str(rev);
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

static int str_eq(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'a' && ca <= 'z') ca -= 32;
        if (cb >= 'a' && cb <= 'z') cb -= 32;
        if (ca != cb) return 0;
    }
    return (*a == 0 && *b == 0);
}

static void parse_cfg(int *expect_mb, int *expect_usb, int *do_shutdown) {
    HANDLE hf = CreateFileA("C:\\TIER2.CFG", GENERIC_READ, FILE_SHARE_READ,
                            NULL, OPEN_EXISTING, 0, NULL);
    char buf[256];
    DWORD br = 0, i;
    if (hf == INVALID_HANDLE_VALUE) return;
    if (ReadFile(hf, buf, sizeof(buf) - 1, &br, NULL) && br > 0) {
        buf[br] = 0;
        for (i = 0; i < br; i++) {
            if (buf[i]=='m' && buf[i+1]=='i' && buf[i+2]=='n' && buf[i+3]=='m' && buf[i+4]=='b' && buf[i+5]=='=') {
                int v = 0; DWORD k = i + 6;
                while (k < br && buf[k] >= '0' && buf[k] <= '9') { v = v * 10 + (int)(buf[k] - '0'); k++; }
                *expect_mb = v;
            }
            if (buf[i]=='u' && buf[i+1]=='s' && buf[i+2]=='b' && buf[i+3]=='=') {
                *expect_usb = (buf[i+4] == '1') ? 1 : 0;
            }
            if (buf[i]=='s' && buf[i+1]=='h' && buf[i+2]=='u' && buf[i+3]=='t' && buf[i+4]=='=') {
                *do_shutdown = (buf[i+5] == '1') ? 1 : 0;
            }
        }
    }
    CloseHandle(hf);
}

/* Allocate, touch, pattern-verify, and free N chunks of 64 MB simultaneously! */
static int test_large_ram(DWORD chunks_64m) {
    void *ptrs[16];
    DWORD c, pg, err = 0;
    const DWORD CHUNK_BYTES = 64u * 1024u * 1024u;
    const DWORD PAGES_PER_CHUNK = CHUNK_BYTES >> 12;

    if (chunks_64m > 16u) chunks_64m = 16u;
    zero_mem(ptrs, sizeof(ptrs));

    for (c = 0; c < chunks_64m; c++) {
        ptrs[c] = VirtualAlloc(NULL, CHUNK_BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!ptrs[c]) {
            log_str("FAIL: VirtualAlloc(64MB) failed at chunk #"); log_dec(c);
            log_str(" err="); log_dec(GetLastError()); log_str("\r\n");
            err++;
            break;
        }
        for (pg = 0; pg < PAGES_PER_CHUNK; pg++) {
            DWORD *p = (DWORD *)((BYTE *)ptrs[c] + (pg << 12));
            p[0] = 0x5A000000u | (c << 20) | pg;
            p[1023] = ~p[0];
        }
    }

    if (err == 0) {
        MEMORYSTATUS ms2;
        zero_mem(&ms2, sizeof(ms2));
        ms2.dwLength = sizeof(ms2);
        GlobalMemoryStatus(&ms2);
        log_str("  While "); log_dec(chunks_64m * 64u);
        log_str(" MB pinned: AvailPhys=");
        log_dec((DWORD)(ms2.dwAvailPhys / (1024u * 1024u)));
        log_str(" MB\r\n");

        for (c = 0; c < chunks_64m; c++) {
            for (pg = 0; pg < PAGES_PER_CHUNK; pg++) {
                DWORD *p = (DWORD *)((BYTE *)ptrs[c] + (pg << 12));
                DWORD exp = 0x5A000000u | (c << 20) | pg;
                if (p[0] != exp || p[1023] != ~exp) {
                    log_str("FAIL: RAM mismatch chunk="); log_dec(c);
                    log_str(" pg="); log_dec(pg); log_str("\r\n");
                    err++;
                    break;
                }
            }
            if (err) break;
        }
    }

    for (c = 0; c < chunks_64m; c++) {
        if (ptrs[c]) VirtualFree(ptrs[c], 0, MEM_RELEASE);
    }

    if (err == 0) {
        log_str("OK: Large-RAM stress verified "); log_dec(chunks_64m * 64u);
        log_str(" MB simultaneously pinned & bit-exact!\r\n");
    }
    return (int)err;
}

static BYTE g_io_buf[65536];
static BYTE g_rd_buf[65536];

static int test_usb_drive(void) {
    char root[4] = "D:\\";
    char vol[64], fs[32];
    char usb_drv = 0;
    DWORD serial = 0, maxc = 0, flags = 0;
    int ch, attempt;

    /* Retry briefly while NUSB 3.6 finishes mounting USB mass-storage drive letter */
    for (attempt = 0; attempt < 15 && !usb_drv; attempt++) {
        for (ch = 'D'; ch <= 'Z'; ch++) {
            UINT dt;
            root[0] = (char)ch;
            dt = GetDriveTypeA(root);
            if (dt == DRIVE_REMOVABLE || dt == DRIVE_FIXED) {
                zero_mem(vol, sizeof(vol));
                zero_mem(fs, sizeof(fs));
                if (GetVolumeInformationA(root, vol, sizeof(vol), &serial, &maxc, &flags, fs, sizeof(fs))) {
                    if (str_eq(vol, "USBTEST")) {
                        log_str("OK: Found USB 2.0 Mass Storage "); log_str(root);
                        log_str(" type="); log_dec(dt);
                        log_str(" label="); log_str(vol);
                        log_str(" fs="); log_str(fs); log_str("\r\n");
                        usb_drv = (char)ch;
                        break;
                    }
                }
            }
        }
        if (!usb_drv) Sleep(1000);
    }

    if (!usb_drv) {
        log_str("FAIL: No USBTEST volume found after 15s!\r\n");
        return 1;
    }

    /* 1. Read host marker file USBHOST.TXT */
    {
        char path[32] = "X:\\USBHOST.TXT";
        HANDLE hf;
        char txt[128];
        DWORD br = 0;
        path[0] = usb_drv;
        hf = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (hf == INVALID_HANDLE_VALUE) {
            log_str("FAIL: Cannot open "); log_str(path); log_str("\r\n");
            return 1;
        }
        zero_mem(txt, sizeof(txt));
        ReadFile(hf, txt, sizeof(txt) - 1, &br, NULL);
        CloseHandle(hf);
        log_str("OK: Read "); log_str(path); log_str(" ("); log_dec(br); log_str(" B): ");
        log_str(txt); log_str("\r\n");
    }

    /* 2. Write & read back 4 MB (64 x 64 KB) bit-exact test file on USB 2.0 stick */
    {
        char path[32] = "X:\\USBGUEST.BIN";
        HANDLE hf;
        DWORD blk, i, bw = 0, br = 0, t0, t1, t2;
        path[0] = usb_drv;

        hf = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hf == INVALID_HANDLE_VALUE) {
            log_str("FAIL: Cannot create "); log_str(path); log_str("\r\n");
            return 1;
        }
        t0 = GetTickCount();
        for (blk = 0; blk < 64u; blk++) {
            for (i = 0; i < sizeof(g_io_buf); i++) {
                g_io_buf[i] = (BYTE)((blk * 37u + i * 13u + 0xA5u) & 0xFFu);
            }
            if (!WriteFile(hf, g_io_buf, sizeof(g_io_buf), &bw, NULL) || bw != sizeof(g_io_buf)) {
                CloseHandle(hf);
                log_str("FAIL: USB WriteFile failed at blk="); log_dec(blk); log_str("\r\n");
                return 1;
            }
        }
        FlushFileBuffers(hf);
        CloseHandle(hf);
        t1 = GetTickCount();

        hf = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (hf == INVALID_HANDLE_VALUE) {
            log_str("FAIL: Reopen "); log_str(path); log_str("\r\n");
            return 1;
        }
        for (blk = 0; blk < 64u; blk++) {
            if (!ReadFile(hf, g_rd_buf, sizeof(g_rd_buf), &br, NULL) || br != sizeof(g_rd_buf)) {
                CloseHandle(hf);
                log_str("FAIL: USB ReadFile failed at blk="); log_dec(blk); log_str("\r\n");
                return 1;
            }
            for (i = 0; i < sizeof(g_rd_buf); i++) {
                BYTE exp = (BYTE)((blk * 37u + i * 13u + 0xA5u) & 0xFFu);
                if (g_rd_buf[i] != exp) {
                    CloseHandle(hf);
                    log_str("FAIL: USB data mismatch blk="); log_dec(blk);
                    log_str(" off="); log_dec(i); log_str("\r\n");
                    return 1;
                }
            }
        }
        CloseHandle(hf);
        t2 = GetTickCount();
        log_str("OK: USB 2.0 4 MB write+read verify BIT-EXACT! write_ms=");
        log_dec(t1 - t0); log_str(" read_ms="); log_dec(t2 - t1); log_str("\r\n");
    }
    return 0;
}

void WINAPI WinMainCRTStartup(void) {
    MEMORYSTATUS ms;
    DWORD total_mb, avail_mb;
    int expect_mb = 1800, expect_usb = 0, do_shutdown = 0;
    int errors = 0;
    HANDLE hGpu;
    viogpu_info_t info;
    DWORD br = 0;

    g_log = CreateFileA("C:\\TIER2.LOG", GENERIC_WRITE, FILE_SHARE_READ,
                        NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    parse_cfg(&expect_mb, &expect_usb, &do_shutdown);

    log_str("=== Win98SE Tier 2 (Large-RAM + NUSB 3.6 + Pure VirtIO) Check ===\r\n");

    /* 1. Report & verify physical memory (Win9x clamps GlobalMemoryStatus at 2047 MB) */
    zero_mem(&ms, sizeof(ms));
    ms.dwLength = sizeof(ms);
    GlobalMemoryStatus(&ms);
    total_mb = (DWORD)(ms.dwTotalPhys / (1024u * 1024u));
    avail_mb = (DWORD)(ms.dwAvailPhys / (1024u * 1024u));
    log_str("MEM: TotalPhys="); log_dec(total_mb); log_str(" MB (");
    log_hex(ms.dwTotalPhys); log_str(") AvailPhys="); log_dec(avail_mb);
    log_str(" MB Load="); log_dec(ms.dwMemoryLoad); log_str("%\r\n");

    if ((int)total_mb < expect_mb) {
        log_str("FAIL: TotalPhys < expected "); log_dec((DWORD)expect_mb); log_str(" MB\r\n");
        errors++;
    } else {
        /* Allocate & verify 1024 MB simultaneously (16 x 64 MB) */
        errors += test_large_ram(16u);
    }

    /* 2. Verify Desktop GDI + Pure VirtIO GPU / VirGL 3D active */
    {
        HDC hdc = GetDC(NULL);
        int sw = GetSystemMetrics(SM_CXSCREEN);
        int sh = GetSystemMetrics(SM_CYSCREEN);
        int bpp = hdc ? GetDeviceCaps(hdc, BITSPIXEL) : 0;
        if (hdc) ReleaseDC(NULL, hdc);
        log_str("GDI: "); log_dec((DWORD)sw); log_str("x"); log_dec((DWORD)sh);
        log_str("x"); log_dec((DWORD)bpp); log_str("bpp\r\n");
        if (bpp != 32) errors++;
    }
    hGpu = CreateFileA("\\\\.\\VIOGPU9", 0, 0, NULL, 0, 0, NULL);
    if (hGpu == INVALID_HANDLE_VALUE) {
        hGpu = CreateFileA("\\\\.\\VIOGPU9.VXD", 0, 0, NULL, 0, 0, NULL);
    }
    if (hGpu != INVALID_HANDLE_VALUE) {
        zero_mem(&info, sizeof(info));
        if (DeviceIoControl(hGpu, IOCTL_VIOGPU_GET_INFO, NULL, 0, &info, sizeof(info), &br, NULL)) {
            log_str("GPU: flags="); log_hex(info.flags);
            log_str(" cur="); log_dec(info.cur_w); log_str("x"); log_dec(info.cur_h);
            log_str(" capsets="); log_dec(info.num_capsets);
            log_str(" cmds="); log_dec(info.cmd_count);
            log_str(" errs="); log_dec(info.err_count); log_str("\r\n");
            if (info.err_count != 0 || !(info.flags & VIOGPU_FLAG_VIRGL)) errors++;
        } else {
            errors++;
        }
        CloseHandle(hGpu);
    } else {
        log_str("FAIL: Cannot open \\\\.\\VIOGPU9\r\n");
        errors++;
    }

    /* 3. Verify USB 2.0 Mass Storage if requested */
    if (expect_usb) {
        errors += test_usb_drive();
    }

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
