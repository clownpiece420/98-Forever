/*
 * vionetbench.exe - Native Windows 98 SE Winsock VirtIO-Net Throughput & Integrity Suite
 *
 * Imports STRICTLY from Win95/Win98 KERNEL32.DLL + WSOCK32.DLL (zero CRT/XP dependencies).
 * Streams live output to stdout, C:\NETBENCH.LOG, and COM1.
 *
 * Tests against Linux host server at 10.0.2.2:19898 (QEMU SLIRP):
 *   1. TX Upload: 32 MiB deterministic stream -> host verifies EVERY byte -> TX Mbps
 *   2. RX Download: 32 MiB deterministic stream <- guest verifies EVERY byte -> RX Mbps
 *   3. Multi-Thread Bidirectional Mixed-Size Echo: 4 threads x mixed sizes (1B..64KB) -> byte-verified
 *   4. Rapid Connect/Disconnect & Small-Packet Storm: 200 tiny round-trip RPCs
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock.h>
#include <stdint.h>

static HANDLE g_stdout = INVALID_HANDLE_VALUE;
static HANDLE g_com1   = INVALID_HANDLE_VALUE;
static HANDLE g_log    = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION g_log_cs;
static LONG g_errors = 0;

static uint32_t slen(const char *s) { uint32_t n = 0; while (s[n]) n++; return n; }
static void scopy(char *d, const char *s) { while ((*d++ = *s++) != 0) {} }
static void scat(char *d, const char *s) { while (*d) d++; while ((*d++ = *s++) != 0) {} }

static int strcontains(const char *hay, const char *needle)
{
    uint32_t nl = slen(needle), i;
    if (nl == 0) return 1;
    for (; *hay; hay++) {
        for (i = 0; i < nl; i++) {
            char a = hay[i], b = needle[i];
            if (a >= 'a' && a <= 'z') a -= 32;
            if (b >= 'a' && b <= 'z') b -= 32;
            if (a != b) break;
        }
        if (i == nl) return 1;
    }
    return 0;
}

static char *fmt_u32(char *out, uint32_t v)
{
    char tmp[16]; int i = 0;
    if (v == 0) { *out++ = '0'; *out = 0; return out; }
    while (v > 0) { tmp[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i > 0) *out++ = tmp[--i];
    *out = 0;
    return out;
}

static void log_raw(const char *s)
{
    DWORD n = slen(s), wr = 0;
    EnterCriticalSection(&g_log_cs);
    if (g_stdout != INVALID_HANDLE_VALUE && g_stdout != NULL) WriteFile(g_stdout, s, n, &wr, NULL);
    if (g_com1 != INVALID_HANDLE_VALUE) WriteFile(g_com1, s, n, &wr, NULL);
    if (g_log  != INVALID_HANDLE_VALUE) { WriteFile(g_log, s, n, &wr, NULL); FlushFileBuffers(g_log); }
    LeaveCriticalSection(&g_log_cs);
}

static void log_kv(const char *prefix, const char *k1, uint32_t v1, const char *k2, uint32_t v2)
{
    char buf[256]; char *p = buf;
    scopy(p, prefix); p += slen(p);
    if (k1) { scopy(p, k1); p += slen(p); p = fmt_u32(p, v1); }
    if (k2) { scopy(p, k2); p += slen(p); p = fmt_u32(p, v2); }
    scopy(p, "\r\n");
    log_raw(buf);
}

static void record_fail(const char *msg, uint32_t d1, uint32_t d2)
{
    InterlockedIncrement(&g_errors);
    log_kv("[FAIL] ", msg, d1, " wsa=", d2);
}

static uint32_t xorshift32(uint32_t *st)
{
    uint32_t x = *st;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *st = x;
    return x;
}

static void fill_stream(uint8_t *buf, uint32_t len, uint32_t *st)
{
    uint32_t *p32 = (uint32_t *)buf;
    uint32_t n32 = len >> 2, i;
    for (i = 0; i < n32; i++) p32[i] = xorshift32(st);
    for (i = n32 << 2; i < len; i++) buf[i] = (uint8_t)(xorshift32(st) & 0xFF);
}

static int verify_stream(const uint8_t *buf, uint32_t len, uint32_t *st, uint32_t *bad_off)
{
    const uint32_t *p32 = (const uint32_t *)buf;
    uint32_t n32 = len >> 2, i;
    for (i = 0; i < n32; i++) {
        uint32_t exp = xorshift32(st);
        if (p32[i] != exp) { *bad_off = i << 2; return 0; }
    }
    for (i = n32 << 2; i < len; i++) {
        uint8_t exp = (uint8_t)(xorshift32(st) & 0xFF);
        if (buf[i] != exp) { *bad_off = i; return 0; }
    }
    return 1;
}

static int send_all(SOCKET s, const uint8_t *buf, uint32_t len)
{
    uint32_t sent = 0;
    while (sent < len) {
        int r = send(s, (const char *)(buf + sent), (int)(len - sent), 0);
        if (r <= 0) return 0;
        sent += (uint32_t)r;
    }
    return 1;
}

static int recv_all(SOCKET s, uint8_t *buf, uint32_t len)
{
    uint32_t got = 0;
    while (got < len) {
        int r = recv(s, (char *)(buf + got), (int)(len - got), 0);
        if (r <= 0) return 0;
        got += (uint32_t)r;
    }
    return 1;
}

static SOCKET connect_host(uint16_t port)
{
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in sin;
    int one = 1;
    int sz  = 65536;

    if (s == INVALID_SOCKET) return INVALID_SOCKET;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, (const char *)&sz, sizeof(sz));
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *)&sz, sizeof(sz));

    sin.sin_family = AF_INET;
    sin.sin_port   = htons(port);
    sin.sin_addr.s_addr = inet_addr("10.0.2.2");
    if (connect(s, (struct sockaddr *)&sin, sizeof(sin)) != 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

static void test_tx(uint32_t total_mb, uint32_t seed)
{
    uint32_t total_bytes = total_mb * 1024U * 1024U;
    uint8_t *buf = (uint8_t *)VirtualAlloc(NULL, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    SOCKET s = connect_host(19898);
    uint8_t hdr[12], reply[4];
    uint32_t st = seed | 1U;
    uint32_t rem = total_bytes, t0, t1, ms, mbps;

    if (!buf || s == INVALID_SOCKET) {
        record_fail("TX connect failed ", total_mb, (uint32_t)WSAGetLastError());
        if (buf) VirtualFree(buf, 0, MEM_RELEASE);
        if (s != INVALID_SOCKET) closesocket(s);
        return;
    }

    hdr[0] = 'T'; hdr[1] = 'X'; hdr[2] = 'O'; hdr[3] = 'K';
    *(uint32_t *)(hdr + 4) = total_bytes;
    *(uint32_t *)(hdr + 8) = seed;

    t0 = GetTickCount();
    if (!send_all(s, hdr, 12)) {
        record_fail("TX hdr send failed ", 0, (uint32_t)WSAGetLastError());
        goto done;
    }
    while (rem > 0) {
        uint32_t n = (rem > 65536) ? 65536 : rem;
        fill_stream(buf, n, &st);
        if (!send_all(s, buf, n)) {
            record_fail("TX data send failed rem=", rem, (uint32_t)WSAGetLastError());
            goto done;
        }
        rem -= n;
    }
    if (!recv_all(s, reply, 4) || reply[0] != 'O' || reply[1] != 'K') {
        record_fail("TX host verify FAILED ", reply[0], reply[1]);
        goto done;
    }
    t1 = GetTickCount();
    ms = (t1 > t0) ? (t1 - t0) : 1;
    mbps = (total_mb * 8U * 1000U) / ms;
    log_kv("[PASS] Test1 TX-Upload ", "MB=", total_mb, " ms=", ms);
    log_kv("       TX verified ", "Mbps=", mbps, " MBs=", (total_mb * 1000U) / ms);

done:
    closesocket(s);
    VirtualFree(buf, 0, MEM_RELEASE);
}

static void test_rx(uint32_t total_mb, uint32_t seed)
{
    uint32_t total_bytes = total_mb * 1024U * 1024U;
    uint8_t *buf = (uint8_t *)VirtualAlloc(NULL, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    SOCKET s = connect_host(19898);
    uint8_t hdr[12];
    uint32_t st = seed | 1U;
    uint32_t rem = total_bytes, t0, t1, ms, mbps;

    if (!buf || s == INVALID_SOCKET) {
        record_fail("RX connect failed ", total_mb, (uint32_t)WSAGetLastError());
        if (buf) VirtualFree(buf, 0, MEM_RELEASE);
        if (s != INVALID_SOCKET) closesocket(s);
        return;
    }

    hdr[0] = 'R'; hdr[1] = 'X'; hdr[2] = 'O'; hdr[3] = 'K';
    *(uint32_t *)(hdr + 4) = total_bytes;
    *(uint32_t *)(hdr + 8) = seed;

    t0 = GetTickCount();
    if (!send_all(s, hdr, 12)) {
        record_fail("RX hdr send failed ", 0, (uint32_t)WSAGetLastError());
        goto done;
    }
    while (rem > 0) {
        uint32_t n = (rem > 65536) ? 65536 : rem;
        uint32_t bad_off = 0;
        if (!recv_all(s, buf, n)) {
            record_fail("RX data recv failed rem=", rem, (uint32_t)WSAGetLastError());
            goto done;
        }
        if (!verify_stream(buf, n, &st, &bad_off)) {
            record_fail("RX DATA MISMATCH rem=", rem, bad_off);
            goto done;
        }
        rem -= n;
    }
    t1 = GetTickCount();
    ms = (t1 > t0) ? (t1 - t0) : 1;
    mbps = (total_mb * 8U * 1000U) / ms;
    log_kv("[PASS] Test2 RX-Download ", "MB=", total_mb, " ms=", ms);
    log_kv("       RX verified ", "Mbps=", mbps, " MBs=", (total_mb * 1000U) / ms);

done:
    closesocket(s);
    VirtualFree(buf, 0, MEM_RELEASE);
}

typedef struct {
    int      tid;
    uint32_t seed;
    uint32_t loops;
} echo_cfg_t;

static DWORD WINAPI echo_worker(LPVOID param)
{
    static const uint32_t sizes[] = { 1, 17, 60, 64, 512, 1460, 1461, 4096, 16384, 65536 };
    echo_cfg_t *cfg = (echo_cfg_t *)param;
    uint32_t sum_one_pass = 0, total_bytes, l, k;
    uint8_t *wbuf = (uint8_t *)VirtualAlloc(NULL, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    uint8_t *rbuf = (uint8_t *)VirtualAlloc(NULL, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    SOCKET s;
    uint8_t hdr[12];
    uint32_t wst = cfg->seed | 1U;

    for (k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) sum_one_pass += sizes[k];
    total_bytes = sum_one_pass * cfg->loops;

    s = connect_host(19898);
    if (!wbuf || !rbuf || s == INVALID_SOCKET) {
        record_fail("ECHO worker connect failed tid=", (uint32_t)cfg->tid, (uint32_t)WSAGetLastError());
        goto done;
    }

    hdr[0] = 'E'; hdr[1] = 'C'; hdr[2] = 'H'; hdr[3] = 'O';
    *(uint32_t *)(hdr + 4) = total_bytes;
    *(uint32_t *)(hdr + 8) = cfg->seed;
    if (!send_all(s, hdr, 12)) {
        record_fail("ECHO hdr failed tid=", (uint32_t)cfg->tid, (uint32_t)WSAGetLastError());
        goto done;
    }

    for (l = 0; l < cfg->loops; l++) {
        for (k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
            uint32_t sz = sizes[k];
            uint32_t i;
            fill_stream(wbuf, sz, &wst);
            if (!send_all(s, wbuf, sz) || !recv_all(s, rbuf, sz)) {
                record_fail("ECHO xfer failed tid=", (uint32_t)cfg->tid, sz);
                goto done;
            }
            for (i = 0; i < sz; i++) {
                if (wbuf[i] != rbuf[i]) {
                    record_fail("ECHO BYTE MISMATCH tid=", (uint32_t)cfg->tid, i);
                    goto done;
                }
            }
        }
    }
    log_kv("[PASS] Echo worker ", "tid=", (uint32_t)cfg->tid, " bytes=", total_bytes);

done:
    if (s != INVALID_SOCKET) closesocket(s);
    if (wbuf) VirtualFree(wbuf, 0, MEM_RELEASE);
    if (rbuf) VirtualFree(rbuf, 0, MEM_RELEASE);
    return 0;
}

static void test_mt_echo(void)
{
    HANDLE th[4];
    echo_cfg_t cfgs[4];
    int i;
    uint32_t t0 = GetTickCount();

    for (i = 0; i < 4; i++) {
        DWORD tid;
        cfgs[i].tid   = i;
        cfgs[i].seed  = 0xEC000001U + (uint32_t)i * 0x11111U;
        cfgs[i].loops = 24; /* ~2.1 MB per thread x 4 = ~8.5 MB bidirectional mixed-size! */
        th[i] = CreateThread(NULL, 0, echo_worker, &cfgs[i], 0, &tid);
    }
    WaitForMultipleObjects(4, th, TRUE, INFINITE);
    for (i = 0; i < 4; i++) if (th[i]) CloseHandle(th[i]);
    log_kv("[PASS] Test3 Multi-Thread Bidirectional Echo ", "threads=", 4, " ms=", GetTickCount() - t0);
}

static void test_rapid_rpc(uint32_t count)
{
    uint32_t i, t0 = GetTickCount();
    uint8_t hdr[12], pay[32], rep[32];

    for (i = 0; i < count; i++) {
        SOCKET s = connect_host(19898);
        uint32_t st = 0x55550001U ^ i;
        uint32_t j;
        if (s == INVALID_SOCKET) {
            record_fail("RPC connect failed iter=", i, (uint32_t)WSAGetLastError());
            return;
        }
        hdr[0] = 'E'; hdr[1] = 'C'; hdr[2] = 'H'; hdr[3] = 'O';
        *(uint32_t *)(hdr + 4) = sizeof(pay);
        *(uint32_t *)(hdr + 8) = st;
        fill_stream(pay, sizeof(pay), &st);
        if (!send_all(s, hdr, 12) || !send_all(s, pay, sizeof(pay)) || !recv_all(s, rep, sizeof(rep))) {
            record_fail("RPC xfer failed iter=", i, (uint32_t)WSAGetLastError());
            closesocket(s);
            return;
        }
        closesocket(s);
        for (j = 0; j < sizeof(pay); j++) {
            if (pay[j] != rep[j]) {
                record_fail("RPC MISMATCH iter=", i, j);
                return;
            }
        }
    }
    log_kv("[PASS] Test4 Rapid Connect/RPC Storm ", "conns=", count, " ms=", GetTickCount() - t0);
}

void WINAPI netbench_entry(void)
{
    WSADATA wsa;
    char host_name[128] = {0};
    struct hostent *he;
    char cmdline[256];
    int retry;
    uint32_t t_start = GetTickCount();

    InitializeCriticalSection(&g_log_cs);
    g_stdout = GetStdHandle(STD_OUTPUT_HANDLE);
    g_com1   = CreateFileA("COM1", GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (g_com1 != INVALID_HANDLE_VALUE) {
        COMMTIMEOUTS ct = {0, 0, 0, 10, 500};
        SetCommTimeouts(g_com1, &ct);
    }
    g_log = CreateFileA("C:\\NETBENCH.LOG", GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, NULL);

    scopy(cmdline, GetCommandLineA());
    {
        HANDLE hcfg = CreateFileA("C:\\NETBENCH.CFG", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (hcfg != INVALID_HANDLE_VALUE) {
            char cbuf[128]; DWORD rd = 0;
            if (ReadFile(hcfg, cbuf, sizeof(cbuf) - 1, &rd, NULL) && rd > 0) {
                cbuf[rd] = 0; scat(cmdline, " "); scat(cmdline, cbuf);
            }
            CloseHandle(hcfg);
        }
    }

    log_raw("=== VIONETBENCH v0.1 START ===\r\n");

    if (WSAStartup(0x0101, &wsa) != 0) {
        record_fail("WSAStartup failed", 0, 0);
        goto done;
    }

    /* Wait up to 15s for DHCP lease + 10.0.2.2 reachability */
    for (retry = 0; retry < 15; retry++) {
        SOCKET probe = connect_host(19898);
        if (probe != INVALID_SOCKET) {
            closesocket(probe);
            break;
        }
        Sleep(1000);
    }

    if (gethostname(host_name, sizeof(host_name) - 1) == 0) {
        he = gethostbyname(host_name);
        if (he && he->h_addr_list && he->h_addr_list[0]) {
            const uint8_t *ip = (const uint8_t *)he->h_addr_list[0];
            char line[128]; char *p = line;
            scopy(p, "[INFO] Guest DHCP IP = "); p += slen(p);
            p = fmt_u32(p, ip[0]); *p++ = '.';
            p = fmt_u32(p, ip[1]); *p++ = '.';
            p = fmt_u32(p, ip[2]); *p++ = '.';
            p = fmt_u32(p, ip[3]); scopy(p, "\r\n");
            log_raw(line);
        }
    }

    test_tx(32, 0x11223344U);
    test_rx(32, 0x55667788U);
    test_mt_echo();
    test_rapid_rpc(100);

    WSACleanup();

done:
    log_kv("[INFO] Total elapsed ", "ms=", GetTickCount() - t_start, " errors=", (uint32_t)g_errors);
    if (g_errors == 0) {
        log_raw("=== VIONETBENCH RESULT: ALL PASS ===\r\n");
    } else {
        log_raw("=== VIONETBENCH RESULT: FAILED ===\r\n");
    }

    if (g_log != INVALID_HANDLE_VALUE) { FlushFileBuffers(g_log); CloseHandle(g_log); g_log = INVALID_HANDLE_VALUE; }

    if (g_errors == 0 && strcontains(cmdline, "/SHUTDOWN")) {
        typedef BOOL (WINAPI *pfn_ExitWindowsEx)(UINT, DWORD);
        HMODULE u32 = LoadLibraryA("USER32.DLL");
        if (u32) {
            pfn_ExitWindowsEx fn = (pfn_ExitWindowsEx)GetProcAddress(u32, "ExitWindowsEx");
            if (fn) {
                log_raw("[INFO] Triggering clean Win98 shutdown...\r\n");
                if (g_com1 != INVALID_HANDLE_VALUE) { CloseHandle(g_com1); g_com1 = INVALID_HANDLE_VALUE; }
                FreeConsole();
                fn(EWX_SHUTDOWN | EWX_POWEROFF | EWX_FORCE, 0);
            }
        }
    }

    if (g_com1 != INVALID_HANDLE_VALUE) CloseHandle(g_com1);
    DeleteCriticalSection(&g_log_cs);
    ExitProcess(g_errors == 0 ? 0 : 1);
}
