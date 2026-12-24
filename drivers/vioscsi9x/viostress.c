/*
 * viostress.exe - Native Windows 98 SE Multithreaded VirtIO-SCSI Stress & Integrity Suite
 *
 * Imports STRICTLY from Win95/Win98-compatible KERNEL32.DLL (zero CRT/XP dependencies).
 * Streams live output to stdout, C:\STRESS.LOG, and COM1 (for host automation capture).
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>

static HANDLE g_stdout = INVALID_HANDLE_VALUE;
static HANDLE g_com1   = INVALID_HANDLE_VALUE;
static HANDLE g_log    = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION g_log_cs;
static LONG g_errors = 0;

/* -------------------------------------------------------------------------
 * Minimal Zero-CRT String & Formatting Helpers
 * ------------------------------------------------------------------------- */
static uint32_t slen(const char *s)
{
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

static void scopy(char *dst, const char *src)
{
    while ((*dst++ = *src++) != 0) {}
}

static void scat(char *dst, const char *src)
{
    while (*dst) dst++;
    while ((*dst++ = *src++) != 0) {}
}

static int strieq(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'a' && ca <= 'z') ca -= 32;
        if (cb >= 'a' && cb <= 'z') cb -= 32;
        if (ca != cb) return 0;
    }
    return (*a == 0 && *b == 0);
}

static int strcontains(const char *hay, const char *needle)
{
    uint32_t nl = slen(needle);
    uint32_t i;
    if (nl == 0) return 1;
    for (; *hay; hay++) {
        for (i = 0; i < nl; i++) {
            char ca = hay[i], cb = needle[i];
            if (ca >= 'a' && ca <= 'z') ca -= 32;
            if (cb >= 'a' && cb <= 'z') cb -= 32;
            if (ca != cb) break;
        }
        if (i == nl) return 1;
    }
    return 0;
}

static char *fmt_u32(char *out, uint32_t v)
{
    char tmp[16];
    int i = 0;
    if (v == 0) {
        *out++ = '0';
        *out = 0;
        return out;
    }
    while (v > 0) {
        tmp[i++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (i > 0) {
        *out++ = tmp[--i];
    }
    *out = 0;
    return out;
}

static char *fmt_hex32(char *out, uint32_t v)
{
    static const char hex[] = "0123456789ABCDEF";
    int i;
    for (i = 28; i >= 0; i -= 4) {
        *out++ = hex[(v >> i) & 0xF];
    }
    *out = 0;
    return out;
}

static void log_raw(const char *s)
{
    DWORD n = slen(s), wr = 0;
    EnterCriticalSection(&g_log_cs);
    if (g_stdout != INVALID_HANDLE_VALUE && g_stdout != NULL) {
        WriteFile(g_stdout, s, n, &wr, NULL);
    }
    if (g_com1 != INVALID_HANDLE_VALUE) {
        WriteFile(g_com1, s, n, &wr, NULL);
    }
    if (g_log != INVALID_HANDLE_VALUE) {
        WriteFile(g_log, s, n, &wr, NULL);
        FlushFileBuffers(g_log);
    }
    LeaveCriticalSection(&g_log_cs);
}

static void log_kv(const char *prefix, const char *s1, uint32_t v1, const char *s2, uint32_t v2)
{
    char buf[256];
    char *p = buf;
    scopy(p, prefix); p += slen(p);
    if (s1) {
        scopy(p, s1); p += slen(p);
        p = fmt_u32(p, v1);
    }
    if (s2) {
        scopy(p, s2); p += slen(p);
        p = fmt_u32(p, v2);
    }
    scopy(p, "\r\n");
    log_raw(buf);
}

static void record_fail(const char *msg, uint32_t detail1, uint32_t detail2)
{
    char buf[256];
    char *p = buf;
    InterlockedIncrement(&g_errors);
    scopy(p, "[FAIL] "); p += slen(p);
    scopy(p, msg); p += slen(p);
    scopy(p, " d1=0x"); p += slen(p);
    p = fmt_hex32(p, detail1);
    scopy(p, " d2=0x"); p += slen(p);
    p = fmt_hex32(p, detail2);
    scopy(p, " gle="); p += slen(p);
    p = fmt_u32(p, GetLastError());
    scopy(p, "\r\n");
    log_raw(buf);
}

/* -------------------------------------------------------------------------
 * Deterministic Pattern Generator & CRC32
 * ------------------------------------------------------------------------- */
static uint32_t xorshift32(uint32_t *st)
{
    uint32_t x = *st;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *st = x;
    return x;
}

static void fill_pattern(uint8_t *buf, uint32_t len, uint32_t seed, uint32_t block_id)
{
    uint32_t st = (seed ^ (block_id * 2654435761U)) | 1U;
    uint32_t *p32 = (uint32_t *)buf;
    uint32_t n32 = len >> 2;
    uint32_t i;
    for (i = 0; i < n32; i++) {
        p32[i] = xorshift32(&st);
    }
    for (i = n32 << 2; i < len; i++) {
        buf[i] = (uint8_t)(xorshift32(&st) & 0xFF);
    }
}

static int verify_pattern(const uint8_t *buf, uint32_t len, uint32_t seed, uint32_t block_id, uint32_t *bad_off)
{
    uint32_t st = (seed ^ (block_id * 2654435761U)) | 1U;
    const uint32_t *p32 = (const uint32_t *)buf;
    uint32_t n32 = len >> 2;
    uint32_t i;
    for (i = 0; i < n32; i++) {
        uint32_t exp = xorshift32(&st);
        if (p32[i] != exp) {
            *bad_off = i << 2;
            return 0;
        }
    }
    for (i = n32 << 2; i < len; i++) {
        uint8_t exp = (uint8_t)(xorshift32(&st) & 0xFF);
        if (buf[i] != exp) {
            *bad_off = i;
            return 0;
        }
    }
    return 1;
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *data, uint32_t len)
{
    uint32_t i, b;
    crc = ~crc;
    for (i = 0; i < len; i++) {
        crc ^= data[i];
        for (b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
        }
    }
    return ~crc;
}

/* -------------------------------------------------------------------------
 * TEST 1: Large Sequential Unbuffered DMA (128KB blocks -> max transfer + SG coalescing)
 * ------------------------------------------------------------------------- */
static void test_seq_dma(const char *path, uint32_t total_mb, uint32_t chunk_sz, uint32_t seed, const char *label)
{
    HANDLE h;
    uint8_t *wbuf, *rbuf;
    uint32_t blocks = (total_mb * 1024U * 1024U) / chunk_sz;
    uint32_t i, t0, t1, t2, wr_ms, rd_ms;
    DWORD xfer;

    wbuf = (uint8_t *)VirtualAlloc(NULL, chunk_sz, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    rbuf = (uint8_t *)VirtualAlloc(NULL, chunk_sz, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!wbuf || !rbuf) {
        record_fail("seq_dma VirtualAlloc failed", chunk_sz, 0);
        if (wbuf) VirtualFree(wbuf, 0, MEM_RELEASE);
        if (rbuf) VirtualFree(rbuf, 0, MEM_RELEASE);
        return;
    }

    h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_FLAG_NO_BUFFERING, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        record_fail("seq_dma CreateFileA write failed", total_mb, chunk_sz);
        VirtualFree(wbuf, 0, MEM_RELEASE);
        VirtualFree(rbuf, 0, MEM_RELEASE);
        return;
    }

    t0 = GetTickCount();
    for (i = 0; i < blocks; i++) {
        fill_pattern(wbuf, chunk_sz, seed, i);
        if (!WriteFile(h, wbuf, chunk_sz, &xfer, NULL) || xfer != chunk_sz) {
            record_fail("seq_dma WriteFile failed", i, xfer);
            CloseHandle(h);
            DeleteFileA(path);
            VirtualFree(wbuf, 0, MEM_RELEASE);
            VirtualFree(rbuf, 0, MEM_RELEASE);
            return;
        }
    }
    FlushFileBuffers(h);
    t1 = GetTickCount();
    CloseHandle(h);

    h = CreateFileA(path, GENERIC_READ, 0, NULL, OPEN_EXISTING,
                    FILE_FLAG_NO_BUFFERING, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        record_fail("seq_dma CreateFileA read failed", total_mb, 0);
        DeleteFileA(path);
        VirtualFree(wbuf, 0, MEM_RELEASE);
        VirtualFree(rbuf, 0, MEM_RELEASE);
        return;
    }

    for (i = 0; i < blocks; i++) {
        uint32_t bad_off = 0;
        if (!ReadFile(h, rbuf, chunk_sz, &xfer, NULL) || xfer != chunk_sz) {
            record_fail("seq_dma ReadFile failed", i, xfer);
            break;
        }
        if (!verify_pattern(rbuf, chunk_sz, seed, i, &bad_off)) {
            record_fail("seq_dma DATA MISMATCH", i, bad_off);
            break;
        }
    }
    t2 = GetTickCount();
    CloseHandle(h);
    DeleteFileA(path);

    VirtualFree(wbuf, 0, MEM_RELEASE);
    VirtualFree(rbuf, 0, MEM_RELEASE);

    wr_ms = (t1 > t0) ? (t1 - t0) : 1;
    rd_ms = (t2 > t1) ? (t2 - t1) : 1;
    {
        char msg[128];
        scopy(msg, "[PASS] ");
        scat(msg, label);
        log_kv(msg, " wr_ms=", wr_ms, " rd_ms=", rd_ms);
        log_kv("       throughput ", "wr_MBs=", (total_mb * 1000U) / wr_ms,
               " rd_MBs=", (total_mb * 1000U) / rd_ms);
    }
}

/* -------------------------------------------------------------------------
 * TEST 2: Random Unaligned Mixed-Size SG Torture against In-RAM Mirror
 * ------------------------------------------------------------------------- */
static void test_random_sg(const char *path, uint32_t file_mb, uint32_t ops, uint32_t seed, const char *label)
{
    static const uint32_t sizes[] = {
        512, 1536, 4096, 4097, 8192, 13337, 24576, 32768, 37111, 65536, 65537, 131072
    };
    uint32_t fsize = file_mb * 1024U * 1024U;
    uint8_t *mirror, *iobuf;
    HANDLE h;
    uint32_t prng = seed | 1U;
    uint32_t i, off, sz, pos;
    DWORD xfer;

    mirror = (uint8_t *)VirtualAlloc(NULL, fsize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    iobuf  = (uint8_t *)VirtualAlloc(NULL, 131072 + 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mirror || !iobuf) {
        record_fail("random_sg VirtualAlloc failed", fsize, 0);
        if (mirror) VirtualFree(mirror, 0, MEM_RELEASE);
        if (iobuf)  VirtualFree(iobuf, 0, MEM_RELEASE);
        return;
    }

    fill_pattern(mirror, fsize, seed, 0xCAFE);

    h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        record_fail("random_sg CreateFileA failed", fsize, 0);
        VirtualFree(mirror, 0, MEM_RELEASE);
        VirtualFree(iobuf, 0, MEM_RELEASE);
        return;
    }

    /* Seed initial file contents */
    for (pos = 0; pos < fsize; pos += 65536) {
        uint32_t n = (fsize - pos > 65536) ? 65536 : (fsize - pos);
        if (!WriteFile(h, mirror + pos, n, &xfer, NULL) || xfer != n) {
            record_fail("random_sg initial write failed", pos, xfer);
            goto done;
        }
    }
    FlushFileBuffers(h);

    for (i = 0; i < ops; i++) {
        uint32_t unalign = (xorshift32(&prng) % 4093);
        uint8_t *buf = iobuf + unalign; /* intentionally misaligned buffer pointer! */
        sz = sizes[xorshift32(&prng) % (sizeof(sizes) / sizeof(sizes[0]))];
        off = xorshift32(&prng) % (fsize - sz);

        if (SetFilePointer(h, (LONG)off, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER) {
            record_fail("random_sg seek failed", i, off);
            goto done;
        }

        if ((i & 1) == 0) {
            /* Random write + update RAM mirror */
            fill_pattern(buf, sz, seed ^ i, off);
            if (!WriteFile(h, buf, sz, &xfer, NULL) || xfer != sz) {
                record_fail("random_sg WriteFile failed", i, sz);
                goto done;
            }
            {
                uint32_t k;
                for (k = 0; k < sz; k++) mirror[off + k] = buf[k];
            }
            if ((i % 64) == 0) {
                FlushFileBuffers(h);
            }
        } else {
            /* Random read + verify against RAM mirror */
            uint32_t k;
            if (!ReadFile(h, buf, sz, &xfer, NULL) || xfer != sz) {
                record_fail("random_sg ReadFile failed", i, sz);
                goto done;
            }
            for (k = 0; k < sz; k++) {
                if (buf[k] != mirror[off + k]) {
                    record_fail("random_sg READ MISMATCH", off + k, ((uint32_t)buf[k] << 8) | mirror[off + k]);
                    goto done;
                }
            }
        }
    }

    /* Full end-to-end verification after flush & reopen */
    FlushFileBuffers(h);
    CloseHandle(h);
    h = CreateFileA(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        record_fail("random_sg reopen failed", 0, 0);
        goto done;
    }
    for (pos = 0; pos < fsize; pos += 65536) {
        uint32_t k;
        if (!ReadFile(h, iobuf, 65536, &xfer, NULL) || xfer != 65536) {
            record_fail("random_sg final read failed", pos, xfer);
            goto done;
        }
        for (k = 0; k < 65536; k++) {
            if (iobuf[k] != mirror[pos + k]) {
                record_fail("random_sg FINAL MISMATCH", pos + k, ((uint32_t)iobuf[k] << 8) | mirror[pos + k]);
                goto done;
            }
        }
    }

    {
        char msg[128];
        scopy(msg, "[PASS] ");
        scat(msg, label);
        log_kv(msg, " file_MB=", file_mb, " ops=", ops);
    }

done:
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    DeleteFileA(path);
    VirtualFree(mirror, 0, MEM_RELEASE);
    VirtualFree(iobuf, 0, MEM_RELEASE);
}

/* -------------------------------------------------------------------------
 * TEST 3: Multi-Threaded Concurrent I/O across C:, D:, and VirtIO scsi-cd (E:)
 * ------------------------------------------------------------------------- */
typedef struct {
    int      tid;
    char     drive;
    int      is_cdrom;
    uint32_t mb;
    uint32_t seed;
} worker_cfg_t;

static uint32_t scan_cd_crc(char drive, uint32_t *files_out, uint32_t *bytes_out)
{
    char pat[16];
    WIN32_FIND_DATAA fd;
    HANDLE hf;
    uint32_t crc = 0;
    uint32_t files = 0, total_bytes = 0;
    uint8_t *buf = (uint8_t *)VirtualAlloc(NULL, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!buf) return 0;

    pat[0] = drive; pat[1] = ':'; pat[2] = '\\'; pat[3] = '*'; pat[4] = 0;
    hf = FindFirstFileA(pat, &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (fd.cFileName[0] == '.') continue;
                /* Also scan 1 level deep (e.g. \vioscsi9\*, \patcher9x\*) */
                char subpat[260];
                WIN32_FIND_DATAA sfd;
                HANDLE shf;
                subpat[0] = drive; subpat[1] = ':'; subpat[2] = '\\'; subpat[3] = 0;
                scat(subpat, fd.cFileName);
                scat(subpat, "\\*");
                shf = FindFirstFileA(subpat, &sfd);
                if (shf != INVALID_HANDLE_VALUE) {
                    do {
                        if (!(sfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                            char fp[260];
                            HANDLE f;
                            DWORD rd = 0;
                            fp[0] = drive; fp[1] = ':'; fp[2] = '\\'; fp[3] = 0;
                            scat(fp, fd.cFileName);
                            scat(fp, "\\");
                            scat(fp, sfd.cFileName);
                            f = CreateFileA(fp, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
                            if (f != INVALID_HANDLE_VALUE) {
                                files++;
                                while (ReadFile(f, buf, 65536, &rd, NULL) && rd > 0) {
                                    crc = crc32_update(crc, buf, rd);
                                    total_bytes += rd;
                                }
                                CloseHandle(f);
                            }
                        }
                    } while (FindNextFileA(shf, &sfd));
                    FindClose(shf);
                }
            } else {
                char fp[260];
                HANDLE f;
                DWORD rd = 0;
                fp[0] = drive; fp[1] = ':'; fp[2] = '\\'; fp[3] = 0;
                scat(fp, fd.cFileName);
                f = CreateFileA(fp, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
                if (f != INVALID_HANDLE_VALUE) {
                    files++;
                    while (ReadFile(f, buf, 65536, &rd, NULL) && rd > 0) {
                        crc = crc32_update(crc, buf, rd);
                        total_bytes += rd;
                    }
                    CloseHandle(f);
                }
            }
        } while (FindNextFileA(hf, &fd));
        FindClose(hf);
    }

    VirtualFree(buf, 0, MEM_RELEASE);
    *files_out = files;
    *bytes_out = total_bytes;
    return crc;
}

static DWORD WINAPI worker_thread(LPVOID param)
{
    worker_cfg_t *cfg = (worker_cfg_t *)param;

    if (cfg->is_cdrom) {
        uint32_t pass, base_crc = 0, base_files = 0, base_bytes = 0;
        for (pass = 0; pass < 4; pass++) {
            uint32_t f = 0, b = 0;
            uint32_t c = scan_cd_crc(cfg->drive, &f, &b);
            if (f == 0 || b == 0) {
                record_fail("CDROM worker saw 0 files/bytes", (uint32_t)cfg->drive, pass);
                return 1;
            }
            if (pass == 0) {
                base_crc = c; base_files = f; base_bytes = b;
            } else if (c != base_crc || f != base_files || b != base_bytes) {
                record_fail("CDROM CRC/size mismatch across passes", c, base_crc);
                return 1;
            }
        }
        log_kv("[PASS] CDROM worker", " files=", base_files, " bytes=", base_bytes);
        return 0;
    }

    /* Disk worker: concurrent unbuffered write+verify + chunked random reads */
    {
        char path[64];
        char *p = path;
        *p++ = cfg->drive; *p++ = ':'; *p++ = '\\';
        scopy(p, "MT_"); p += 3;
        p = fmt_u32(p, (uint32_t)cfg->tid);
        scopy(p, ".TMP");

        uint32_t chunk = (cfg->tid & 1) ? 65536 : 131072;
        uint32_t blocks = (cfg->mb * 1024U * 1024U) / chunk;
        uint8_t *wbuf = (uint8_t *)VirtualAlloc(NULL, chunk, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        uint8_t *rbuf = (uint8_t *)VirtualAlloc(NULL, chunk, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        HANDLE h;
        uint32_t round, i;
        DWORD xfer;

        if (!wbuf || !rbuf) {
            record_fail("MT worker VirtualAlloc failed", (uint32_t)cfg->tid, 0);
            return 1;
        }

        for (round = 0; round < 2; round++) {
            uint32_t rseed = cfg->seed ^ (round * 0x9E3779B9U);
            h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                            FILE_FLAG_NO_BUFFERING, NULL);
            if (h == INVALID_HANDLE_VALUE) {
                record_fail("MT worker create failed", (uint32_t)cfg->tid, round);
                break;
            }
            for (i = 0; i < blocks; i++) {
                fill_pattern(wbuf, chunk, rseed, i);
                if (!WriteFile(h, wbuf, chunk, &xfer, NULL) || xfer != chunk) {
                    record_fail("MT worker write failed", (uint32_t)cfg->tid, i);
                    break;
                }
            }
            FlushFileBuffers(h);
            CloseHandle(h);

            h = CreateFileA(path, GENERIC_READ, 0, NULL, OPEN_EXISTING,
                            FILE_FLAG_NO_BUFFERING, NULL);
            if (h == INVALID_HANDLE_VALUE) {
                record_fail("MT worker open read failed", (uint32_t)cfg->tid, round);
                break;
            }
            for (i = 0; i < blocks; i++) {
                uint32_t bad_off = 0;
                if (!ReadFile(h, rbuf, chunk, &xfer, NULL) || xfer != chunk) {
                    record_fail("MT worker read failed", (uint32_t)cfg->tid, i);
                    break;
                }
                if (!verify_pattern(rbuf, chunk, rseed, i, &bad_off)) {
                    record_fail("MT worker DATA MISMATCH", (uint32_t)cfg->tid, (i << 16) | (bad_off & 0xFFFF));
                    break;
                }
            }
            CloseHandle(h);
        }

        DeleteFileA(path);
        VirtualFree(wbuf, 0, MEM_RELEASE);
        VirtualFree(rbuf, 0, MEM_RELEASE);
        log_kv("[PASS] MT disk worker", " tid=", (uint32_t)cfg->tid, " MBx2=", cfg->mb * 2);
    }
    return 0;
}

static void test_multithread(char drv_c, char drv_d, char drv_cd, int quick)
{
    HANDLE th[6];
    worker_cfg_t cfgs[6];
    int n = 0, i;
    uint32_t t0 = GetTickCount(), t1;

    cfgs[n].tid = 0; cfgs[n].drive = drv_c; cfgs[n].is_cdrom = 0; cfgs[n].mb = quick ? 2 : 8;  cfgs[n].seed = 0x11112222; n++;
    cfgs[n].tid = 1; cfgs[n].drive = drv_c; cfgs[n].is_cdrom = 0; cfgs[n].mb = quick ? 2 : 8;  cfgs[n].seed = 0x33334444; n++;
    cfgs[n].tid = 2; cfgs[n].drive = drv_d; cfgs[n].is_cdrom = 0; cfgs[n].mb = quick ? 4 : 16; cfgs[n].seed = 0x55556666; n++;
    cfgs[n].tid = 3; cfgs[n].drive = drv_d; cfgs[n].is_cdrom = 0; cfgs[n].mb = quick ? 4 : 16; cfgs[n].seed = 0x77778888; n++;
    if (drv_cd) {
        cfgs[n].tid = 4; cfgs[n].drive = drv_cd; cfgs[n].is_cdrom = 1; cfgs[n].mb = 0; cfgs[n].seed = 0x9999AAAA; n++;
        cfgs[n].tid = 5; cfgs[n].drive = drv_cd; cfgs[n].is_cdrom = 1; cfgs[n].mb = 0; cfgs[n].seed = 0xBBBBCCCC; n++;
    }

    log_kv("[INFO] Launching concurrent workers", " count=", (uint32_t)n, " cd_present=", drv_cd ? 1 : 0);
    for (i = 0; i < n; i++) {
        DWORD tid;
        th[i] = CreateThread(NULL, 0, worker_thread, &cfgs[i], 0, &tid);
        if (!th[i]) {
            record_fail("CreateThread failed", (uint32_t)i, 0);
        }
    }
    WaitForMultipleObjects((DWORD)n, th, TRUE, INFINITE);
    for (i = 0; i < n; i++) {
        if (th[i]) CloseHandle(th[i]);
    }
    t1 = GetTickCount();
    log_kv("[PASS] Multi-thread concurrent storm complete", " threads=", (uint32_t)n, " ms=", t1 - t0);
}

/* -------------------------------------------------------------------------
 * TEST 4: Small-Files Metadata & Rename/Delete Storm
 * ------------------------------------------------------------------------- */
static void test_metadata_storm(char drive, uint32_t num_files)
{
    char root[32], dir[64], p1[96], p2[96];
    uint8_t *wbuf = (uint8_t *)VirtualAlloc(NULL, 32768, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    uint8_t *rbuf = (uint8_t *)VirtualAlloc(NULL, 32768, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    uint32_t i, d;
    uint32_t t0 = GetTickCount();
    DWORD xfer;

    if (!wbuf || !rbuf) {
        record_fail("metadata VirtualAlloc failed", 0, 0);
        return;
    }

    root[0] = drive; root[1] = ':'; root[2] = '\\'; scopy(root + 3, "MSTRESS");
    CreateDirectoryA(root, NULL);
    for (d = 0; d < 10; d++) {
        char *p = dir;
        scopy(p, root); p += slen(p);
        scopy(p, "\\D"); p += 2;
        fmt_u32(p, d);
        CreateDirectoryA(dir, NULL);
    }

    /* Create & write files */
    for (i = 0; i < num_files; i++) {
        uint32_t sz = 17 + ((i * 1973) % 19983);
        char *p = p1;
        HANDLE h;
        scopy(p, root); p += slen(p);
        scopy(p, "\\D"); p += 2;
        p = fmt_u32(p, i % 10);
        scopy(p, "\\F"); p += 2;
        p = fmt_u32(p, i);
        scopy(p, ".DAT");

        fill_pattern(wbuf, sz, 0xFACE0001U, i);
        h = CreateFileA(p1, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            record_fail("meta create failed", i, sz);
            goto cleanup;
        }
        if (!WriteFile(h, wbuf, sz, &xfer, NULL) || xfer != sz) {
            record_fail("meta write failed", i, xfer);
            CloseHandle(h);
            goto cleanup;
        }
        if ((i % 50) == 0) FlushFileBuffers(h);
        CloseHandle(h);
    }

    /* Rename even-numbered files */
    for (i = 0; i < num_files; i += 2) {
        char *p = p1;
        scopy(p, root); p += slen(p);
        scopy(p, "\\D"); p += 2;
        p = fmt_u32(p, i % 10);
        scopy(p, "\\F"); p += 2;
        p = fmt_u32(p, i);
        scopy(p, ".DAT");

        p = p2;
        scopy(p, root); p += slen(p);
        scopy(p, "\\D"); p += 2;
        p = fmt_u32(p, i % 10);
        scopy(p, "\\R"); p += 2;
        p = fmt_u32(p, i);
        scopy(p, ".DAT");

        if (!MoveFileA(p1, p2)) {
            record_fail("meta rename failed", i, 0);
            goto cleanup;
        }
    }

    /* Verify every single file byte-for-byte */
    for (i = 0; i < num_files; i++) {
        uint32_t sz = 17 + ((i * 1973) % 19983);
        uint32_t bad_off = 0;
        char *p = p1;
        HANDLE h;
        scopy(p, root); p += slen(p);
        scopy(p, "\\D"); p += 2;
        p = fmt_u32(p, i % 10);
        scopy(p, (i & 1) ? "\\F" : "\\R"); p += 2;
        p = fmt_u32(p, i);
        scopy(p, ".DAT");

        h = CreateFileA(p1, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            record_fail("meta open verify failed", i, 0);
            goto cleanup;
        }
        if (!ReadFile(h, rbuf, sz, &xfer, NULL) || xfer != sz) {
            record_fail("meta read verify failed", i, xfer);
            CloseHandle(h);
            goto cleanup;
        }
        CloseHandle(h);
        if (!verify_pattern(rbuf, sz, 0xFACE0001U, i, &bad_off)) {
            record_fail("meta DATA MISMATCH", i, bad_off);
            goto cleanup;
        }
        DeleteFileA(p1);
    }

    log_kv("[PASS] Metadata storm", " files=", num_files, " ms=", GetTickCount() - t0);

cleanup:
    for (i = 0; i < num_files; i++) {
        char *p = p1;
        scopy(p, root); p += slen(p);
        scopy(p, "\\D"); p += 2;
        p = fmt_u32(p, i % 10);
        scopy(p, "\\F"); p += 2;
        p = fmt_u32(p, i);
        scopy(p, ".DAT");
        DeleteFileA(p1);
        p = p2;
        scopy(p, root); p += slen(p);
        scopy(p, "\\D"); p += 2;
        p = fmt_u32(p, i % 10);
        scopy(p, "\\R"); p += 2;
        p = fmt_u32(p, i);
        scopy(p, ".DAT");
        DeleteFileA(p2);
    }
    for (d = 0; d < 10; d++) {
        char *p = dir;
        scopy(p, root); p += slen(p);
        scopy(p, "\\D"); p += 2;
        fmt_u32(p, d);
        RemoveDirectoryA(dir);
    }
    RemoveDirectoryA(root);
    VirtualFree(wbuf, 0, MEM_RELEASE);
    VirtualFree(rbuf, 0, MEM_RELEASE);
}

/* -------------------------------------------------------------------------
 * Entry Point
 * ------------------------------------------------------------------------- */
void WINAPI stress_entry(void)
{
    MEMORYSTATUS ms;
    DWORD drives;
    char drv_d = 0, drv_cd = 0, drv_big = 0;
    char cmdline_copy[256];
    int quick = 0;
    int d;
    uint32_t t_start = GetTickCount();

    InitializeCriticalSection(&g_log_cs);
    g_stdout = GetStdHandle(STD_OUTPUT_HANDLE);
    g_com1   = CreateFileA("COM1", GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (g_com1 != INVALID_HANDLE_VALUE) {
        COMMTIMEOUTS ct = {0, 0, 0, 10, 500};
        SetCommTimeouts(g_com1, &ct);
    }
    g_log    = CreateFileA("C:\\STRESS.LOG", GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);

    scopy(cmdline_copy, GetCommandLineA());
    {
        /* Also read optional flags from C:\VIOSTRES.CFG (WIN.INI run= does not pass args) */
        HANDLE hcfg = CreateFileA("C:\\VIOSTRES.CFG", GENERIC_READ, FILE_SHARE_READ, NULL,
                                  OPEN_EXISTING, 0, NULL);
        if (hcfg != INVALID_HANDLE_VALUE) {
            char cfgbuf[128];
            DWORD rd = 0;
            if (ReadFile(hcfg, cfgbuf, sizeof(cfgbuf) - 1, &rd, NULL) && rd > 0) {
                cfgbuf[rd] = 0;
                scat(cmdline_copy, " ");
                scat(cmdline_copy, cfgbuf);
            }
            CloseHandle(hcfg);
        }
    }
    if (strcontains(cmdline_copy, "/QUICK") || strcontains(cmdline_copy, "/REBOOTTEST")) {
        quick = 1;
    }

    ms.dwLength = sizeof(ms);
    GlobalMemoryStatus(&ms);
    if (ms.dwTotalPhys < (100U * 1024U * 1024U)) {
        quick = 1; /* Auto-scale buffers for 64MB low-RAM test */
    }

    log_raw("=== VIOSTRESS v0.2 START ===\r\n");
    log_kv("[INFO] System RAM", " total_MB=", (uint32_t)(ms.dwTotalPhys / (1024U * 1024U)),
           " quick_mode=", (uint32_t)quick);

    /* Discover available VirtIO drives */
    drives = GetLogicalDrives();
    for (d = 2; d < 26; d++) {
        if (!(drives & (1U << d))) continue;
        char root[4] = { (char)('A' + d), ':', '\\', 0 };
        UINT dtype = GetDriveTypeA(root);
        char vol[64] = {0}, fs[32] = {0};
        DWORD serial = 0, maxcomp = 0, flags = 0;

        GetVolumeInformationA(root, vol, sizeof(vol), &serial, &maxcomp, &flags, fs, sizeof(fs));
        {
            char line[160];
            scopy(line, "[INFO] Drive ");
            scat(line, root);
            scat(line, " type=");
            fmt_u32(line + slen(line), dtype);
            scat(line, " vol='");
            scat(line, vol);
            scat(line, "' fs='");
            scat(line, fs);
            scat(line, "'\r\n");
            log_raw(line);
        }

        if (dtype == DRIVE_FIXED && d > 2) {
            if (strieq(vol, "BIG150G")) {
                drv_big = (char)('A' + d);
            } else if (!drv_d) {
                drv_d = (char)('A' + d);
            }
        } else if (dtype == DRIVE_CDROM && !drv_cd) {
            drv_cd = (char)('A' + d);
        }
    }

    if (!drv_d) {
        log_raw("[WARN] No secondary fixed disk found; targeting C: for all disk tests\r\n");
        drv_d = 'C';
    }

    /* 1. Large sequential 128KB direct DMA throughput & integrity */
    {
        char p[32] = { drv_d, ':', '\\', 'S', 'E', 'Q', '6', '4', 'M', '.', 'B', 'I', 'N', 0 };
        test_seq_dma(p, quick ? 16 : 64, 131072, 0xA5A51234U, "Test1 Seq128K-DMA");
    }

    /* 2. Random unaligned mixed-size scatter-gather torture */
    {
        char p[32] = { drv_d, ':', '\\', 'R', 'N', 'D', 'S', 'G', '.', 'B', 'I', 'N', 0 };
        test_random_sg(p, quick ? 4 : 16, quick ? 250 : 800, 0x5A5A4321U, "Test2 RandomSG");
    }

    /* 3. Multi-threaded concurrent I/O across C:, D:, and VirtIO CD-ROM */
    test_multithread('C', drv_d, drv_cd, quick);

    /* 4. Small-files metadata & rename storm */
    test_metadata_storm(drv_d, quick ? 100 : 300);

    /* 5. >137GB (32-bit LBA > 2^28) partition verification if BIG150G volume is present */
    if (drv_big) {
        char p1[32] = { drv_big, ':', '\\', 'B', 'I', 'G', 'S', 'E', 'Q', '.', 'B', 'I', 'N', 0 };
        char p2[32] = { drv_big, ':', '\\', 'B', 'I', 'G', 'R', 'N', 'D', '.', 'B', 'I', 'N', 0 };
        log_raw("[INFO] Detected >137GB BIG150G volume! Running 32-bit LBA verification...\r\n");
        test_seq_dma(p1, quick ? 8 : 16, 131072, 0x13700001U, "Test5a >137GB-Seq128K");
        test_random_sg(p2, 4, 250, 0x13700002U, "Test5b >137GB-RandomSG");
    }

    log_kv("[INFO] Total elapsed", " ms=", GetTickCount() - t_start, " errors=", (uint32_t)g_errors);
    if (g_errors == 0) {
        log_raw("=== VIOSTRESS RESULT: ALL PASS ===\r\n");
    } else {
        log_raw("=== VIOSTRESS RESULT: FAILED ===\r\n");
    }

    int reboot_cycle = strcontains(cmdline_copy, "/REBOOTTEST");
    int do_shutdown  = strcontains(cmdline_copy, "/SHUTDOWN");
    int do_reboot    = strcontains(cmdline_copy, "/REBOOT");
    int is_boot2     = 0;

    if (reboot_cycle) {
        quick = 1;
        if (GetFileAttributesA("C:\\BOOT1.OK") != 0xFFFFFFFFU) {
            is_boot2 = 1;
            log_raw("[INFO] REBOOTTEST mode: BOOT #2 detected after warm reboot!\r\n");
        } else {
            log_raw("[INFO] REBOOTTEST mode: BOOT #1 starting...\r\n");
        }
    }

    if (g_log != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(g_log);
        CloseHandle(g_log);
        g_log = INVALID_HANDLE_VALUE;
    }

    if (g_errors == 0 && reboot_cycle) {
        if (!is_boot2) {
            HANDLE hm = CreateFileA("C:\\BOOT1.OK", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, NULL);
            if (hm != INVALID_HANDLE_VALUE) {
                DWORD wr = 0;
                WriteFile(hm, "OK\r\n", 4, &wr, NULL);
                FlushFileBuffers(hm);
                CloseHandle(hm);
            }
            do_reboot = 1;
            do_shutdown = 0;
        } else {
            DeleteFileA("C:\\BOOT1.OK");
            do_reboot = 0;
            do_shutdown = 1;
        }
    }

    if (g_errors == 0 && (do_shutdown || do_reboot)) {
        typedef BOOL (WINAPI *pfn_ExitWindowsEx)(UINT, DWORD);
        HMODULE u32 = LoadLibraryA("USER32.DLL");
        if (u32) {
            pfn_ExitWindowsEx fn = (pfn_ExitWindowsEx)GetProcAddress(u32, "ExitWindowsEx");
            if (fn) {
                if (do_reboot) {
                    log_raw("[INFO] Triggering Win98 ExitWindowsEx(EWX_REBOOT | EWX_FORCE)...\r\n");
                } else {
                    log_raw("[INFO] Triggering Win98 ExitWindowsEx(EWX_SHUTDOWN | EWX_POWEROFF | EWX_FORCE)...\r\n");
                }
                if (g_com1 != INVALID_HANDLE_VALUE) {
                    CloseHandle(g_com1);
                    g_com1 = INVALID_HANDLE_VALUE;
                }
                FreeConsole();
                fn(do_reboot ? (EWX_REBOOT | EWX_FORCE) : (EWX_SHUTDOWN | EWX_POWEROFF | EWX_FORCE), 0);
            }
        }
    }

    if (g_com1 != INVALID_HANDLE_VALUE) CloseHandle(g_com1);
    DeleteCriticalSection(&g_log_cs);
    ExitProcess(g_errors == 0 ? 0 : 1);
}
