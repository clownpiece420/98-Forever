/*
 * hostcmd.c - Native Windows 98 SE Dual-Pane Host File Commander (C:\TOOLS\HOSTCMD.EXE)
 *
 * Total Commander / Norton Commander style zero-CRT Win32 application where 100%
 * of file I/O (copy_file_range / FICLONE reflink / O(1) rename / >4GB 64-bit
 * transfers / lossless UTF-8 filenames) executes natively on the Linux micro-host
 * via TCP 10.0.2.2:9901 (portal-filecmd) — zero bytes cross VirtIO-9P or Win98!
 *
 * Build (MinGW i686, zero CRT):
 *   i686-w64-mingw32-gcc -Os -fno-builtin -Wall -Wextra -mwindows -nostdlib \
 *     -e _WinMainCRTStartup@0 -o hostcmd.exe hostcmd.c hostcmd.res \
 *     -lkernel32 -luser32 -lgdi32 -lcomctl32 -lws2_32
 */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <commctrl.h>
#include <stdint.h>
#include "filecmd_proto.h"

/* Compile-time wire layout checks (match scripts/portal-filecmd.py bit-for-bit!) */
typedef char _chk_fcmd_hdr_sz[(sizeof(fcmd_hdr_t) == 16) ? 1 : -1];
typedef char _chk_fcmd_root_sz[(sizeof(fcmd_root_t) == 160) ? 1 : -1];
typedef char _chk_fcmd_dir_sz[(sizeof(fcmd_dir_resp_t) == 32) ? 1 : -1];
typedef char _chk_fcmd_ent_sz[(sizeof(fcmd_entry_hdr_t) == 24) ? 1 : -1];
typedef char _chk_fcmd_op_sz[(sizeof(fcmd_start_op_req_t) == 8) ? 1 : -1];
typedef char _chk_fcmd_prog_sz[(sizeof(fcmd_op_progress_t) == 536) ? 1 : -1];
typedef char _chk_fcmd_conf_sz[(sizeof(fcmd_op_conflict_t) == 360) ? 1 : -1];
typedef char _chk_fcmd_simp_sz[(sizeof(fcmd_simple_resp_t) == 196) ? 1 : -1];
typedef char _chk_fcmd_stat_sz[(sizeof(fcmd_stat_resp_t) == 772) ? 1 : -1];

#ifndef TCP_NODELAY
#define TCP_NODELAY 1
#endif
#ifndef DT_END_ELLIPSIS
#define DT_END_ELLIPSIS 0x00008000
#endif

#define IDI_HOSTCMD          101

#define WM_APP_NETMSG        (WM_APP + 1)
#define WM_APP_NETCONN       (WM_APP + 2)
#define WM_APP_NETDISC       (WM_APP + 3)

/* Control IDs */
#define IDC_DRV_CMB_0        100
#define IDC_DRV_CMB_1        101
#define IDC_BTN_ROOT_0       102
#define IDC_BTN_ROOT_1       103
#define IDC_BTN_UP_0         104
#define IDC_BTN_UP_1         105
#define IDC_FREE_LBL_0       106
#define IDC_FREE_LBL_1       107
#define IDC_LV_0             108
#define IDC_LV_1             109
#define IDC_INFO_0           110
#define IDC_INFO_1           111
#define IDC_STATUS           112

#define IDC_FN_BASE          120  /* 120..126: F2, F3, F5, F6, F7, F8, F9 */
#define NUM_FN_BTNS          7

/* Menu command IDs */
#define IDM_FILE_OPEN        201
#define IDM_FILE_EXPLORER    202
#define IDM_FILE_TERM        203
#define IDM_FILE_COPY        204
#define IDM_FILE_MOVE        205
#define IDM_FILE_RENAME      206
#define IDM_FILE_MKDIR       207
#define IDM_FILE_DELETE      208
#define IDM_FILE_PROPS       209
#define IDM_FILE_EXIT        210
#define IDM_MARK_ALL         220
#define IDM_MARK_NONE        221
#define IDM_MARK_INVERT      222
#define IDM_CMD_SWAP         230
#define IDM_CMD_SAME         231
#define IDM_CMD_REFRESH      232
#define IDM_CMD_GOTO         233
#define IDM_CMD_DRIVES       234
#define IDM_SHOW_HIDDEN      240
#define IDM_SORT_NAME        241
#define IDM_SORT_EXT         242
#define IDM_SORT_SIZE        243
#define IDM_SORT_DATE        244
#define IDM_HELP_ABOUT       250

/* Progress dialog controls */
#define IDC_PR_TITLE         301
#define IDC_PR_FILE          302
#define IDC_PR_DST           303
#define IDC_PR_BAR_FILE      304
#define IDC_PR_BAR_TOT       305
#define IDC_PR_STATS         306
#define IDC_PR_SPEED         307
#define IDC_PR_CANCEL        308

/* Conflict dialog controls */
#define IDC_CF_MSG           320
#define IDC_CF_SRC           321
#define IDC_CF_DST           322
#define IDC_CF_OVERWRITE     323
#define IDC_CF_OVERWRITE_ALL 324
#define IDC_CF_SKIP          325
#define IDC_CF_SKIP_ALL      326
#define IDC_CF_CANCEL        327

/* Input dialog controls */
#define IDC_IN_LBL           340
#define IDC_IN_EDIT          341
#define IDC_IN_OK            342
#define IDC_IN_CANCEL        343

/* Properties dialog controls */
#define IDC_PP_TEXT          360
#define IDC_PP_CLOSE         361

#define MAX_ROOTS            24
#define SORT_COL_NAME        0
#define SORT_COL_EXT         1
#define SORT_COL_SIZE        2
#define SORT_COL_DATE        3

#define ICO_PARENT           0
#define ICO_DIR              1
#define ICO_DIR_LINK         2
#define ICO_FILE             3
#define ICO_EXEC             4

/* =========================================================================
 * Zero-CRT Utility Helpers (zero libgcc 64-bit division dependencies!)
 * ========================================================================= */
static void m_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    while (n--) *p++ = 0;
}

static void m_copy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) *d++ = *s++;
}

static size_t s_len(const char *s) {
    size_t n = 0;
    while (s && s[n]) n++;
    return n;
}

static void s_copy(char *dst, const char *src, size_t cap) {
    size_t i = 0;
    if (!cap) return;
    while (src && src[i] && i + 1 < cap) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static void s_cat(char *dst, const char *src, size_t cap) {
    size_t n = s_len(dst), i = 0;
    if (n >= cap) return;
    while (src && src[i] && n + i + 1 < cap) { dst[n + i] = src[i]; i++; }
    dst[n + i] = '\0';
}

static int s_icmp(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + ('a' - 'A'));
        if (ca != cb) return (int)(unsigned char)ca - (int)(unsigned char)cb;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static int s_istarts(const char *s, const char *pfx) {
    while (*pfx) {
        char a = *s++, b = *pfx++;
        if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
        if (a != b) return 0;
    }
    return 1;
}

static void u32_to_str(uint32_t v, char *out) {
    char tmp[16];
    int n = 0, i = 0;
    if (v == 0u) { out[0] = '0'; out[1] = '\0'; return; }
    while (v > 0u && n < 15) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (n > 0) out[i++] = tmp[--n];
    out[i] = '\0';
}

static void s_cat_u32(char *dst, uint32_t v, size_t cap) {
    char tmp[16];
    u32_to_str(v, tmp);
    s_cat(dst, tmp, cap);
}

static void s_cat_2d(char *dst, uint32_t v, size_t cap) {
    char t[3];
    t[0] = (char)('0' + ((v / 10u) % 10u));
    t[1] = (char)('0' + (v % 10u));
    t[2] = '\0';
    s_cat(dst, t, cap);
}

/* Format arbitrary 64-bit byte count using ONLY shifts + 32-bit math (no __udivdi3!) */
static void fmt_bytes64(uint64_t b, char *out, size_t cap) {
    uint32_t whole, tenths;
    const char *unit;
    if (b >= ((uint64_t)1u << 40)) {
        whole  = (uint32_t)(b >> 40);
        tenths = (uint32_t)((((b >> 30) & 0x3FFu) * 10u + 512u) >> 10);
        unit   = " TB";
    } else if (b >= ((uint64_t)1u << 30)) {
        whole  = (uint32_t)(b >> 30);
        tenths = (uint32_t)((((b >> 20) & 0x3FFu) * 10u + 512u) >> 10);
        unit   = " GB";
    } else if (b >= ((uint64_t)1u << 20)) {
        whole  = (uint32_t)(b >> 20);
        tenths = (uint32_t)((((b >> 10) & 0x3FFu) * 10u + 512u) >> 10);
        unit   = " MB";
    } else if (b >= 1024u) {
        whole  = (uint32_t)(b >> 10);
        tenths = (uint32_t)(((b & 0x3FFu) * 10u + 512u) >> 10);
        unit   = " KB";
    } else {
        out[0] = '\0';
        s_cat_u32(out, (uint32_t)b, cap);
        s_cat(out, " B", cap);
        return;
    }
    if (tenths >= 10u) { whole++; tenths = 0u; }
    out[0] = '\0';
    s_cat_u32(out, whole, cap);
    if (whole < 100u) {
        s_cat(out, ".", cap);
        s_cat_u32(out, tenths, cap);
    }
    s_cat(out, unit, cap);
}

/* Format Unix epoch seconds -> "YYYY-MM-DD HH:MM" (pure 32-bit Gregorian math) */
static void fmt_unix_time(int64_t ts, char *out, size_t cap) {
    static const uint8_t mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    TIME_ZONE_INFORMATION tzi;
    int32_t bias_sec = 0;
    uint32_t t, days, rem, yr, mo, hr, mn;

    if (ts <= 0) { s_copy(out, "-", cap); return; }
    if (GetTimeZoneInformation(&tzi) != TIME_ZONE_ID_INVALID) {
        bias_sec = (int32_t)(tzi.Bias * 60);
    }
    if (ts > (int64_t)bias_sec) ts -= (int64_t)bias_sec;
    t = (uint32_t)ts;
    days = t / 86400u;
    rem  = t % 86400u;
    hr   = rem / 3600u;
    mn   = (rem % 3600u) / 60u;

    yr = 1970u;
    for (;;) {
        uint32_t ydays = ((yr % 4u == 0u && yr % 100u != 0u) || (yr % 400u == 0u)) ? 366u : 365u;
        if (days < ydays) break;
        days -= ydays;
        yr++;
    }
    mo = 0u;
    for (;;) {
        uint32_t dm = mdays[mo];
        if (mo == 1u && ((yr % 4u == 0u && yr % 100u != 0u) || (yr % 400u == 0u))) dm = 29u;
        if (days < dm) break;
        days -= dm;
        mo++;
    }
    out[0] = '\0';
    s_cat_u32(out, yr, cap);
    s_cat(out, "-", cap);
    s_cat_2d(out, mo + 1u, cap);
    s_cat(out, "-", cap);
    s_cat_2d(out, days + 1u, cap);
    s_cat(out, " ", cap);
    s_cat_2d(out, hr, cap);
    s_cat(out, ":", cap);
    s_cat_2d(out, mn, cap);
}

/* Compute percentage (0..1000) of 64-bit done/total with zero __udivdi3! */
static uint32_t pct1000_u64(uint64_t done, uint64_t total) {
    if (total == 0u) return 0u;
    if (done >= total) return 1000u;
    while (total > 0x001FFFFFu) {
        done  >>= 1;
        total >>= 1;
    }
    if (total == 0u) return 1000u;
    return ((uint32_t)done * 1000u) / (uint32_t)total;
}

static const char *find_ext(const char *name, uint16_t flags) {
    const char *dot = NULL;
    const char *p = name;
    if ((flags & FENT_DIR) || !name || !name[0]) return "";
    if (*p == '.') p++; /* Skip leading dot on hidden files */
    while (*p) {
        if (*p == '.') dot = p + 1;
        p++;
    }
    return dot ? dot : "";
}

/* =========================================================================
 * Application State
 * ========================================================================= */
typedef struct pane_entry {
    char    *utf8_name;
    char    *disp_name;
    const char *ext;
    uint64_t size;
    int64_t  mtime;
    uint16_t flags;
    uint16_t is_parent;
} pane_entry_t;

typedef struct pane_state {
    HWND          hcmb;
    HWND          hbtn_root;
    HWND          hbtn_up;
    HWND          hlbl_free;
    HWND          hlv;
    HWND          hinfo;
    RECT          rc_hdr;       /* Painted active/inactive path header bar */
    char          path_utf8[1024];
    char          path_disp[512];
    uint64_t      total_bytes;
    uint64_t      free_bytes;
    int           sort_col;
    int           sort_asc;
    pane_entry_t *entries;
    uint32_t      count;
    uint32_t      file_cnt;
    uint32_t      dir_cnt;
    char          pending_focus_utf8[260];
} pane_state_t;

typedef struct net_pkt {
    uint16_t type;
    uint32_t req_id;
    uint32_t len;
    uint8_t  data[1];
} net_pkt_t;

static HINSTANCE         g_hinst = NULL;
static HWND              g_main_hwnd = NULL;
static HFONT             g_font_ui = NULL;
static HFONT             g_font_bold = NULL;
static HFONT             g_font_mono = NULL;
static HIMAGELIST        g_iml = NULL;
static WNDPROC           g_orig_lv_proc = NULL;

static CRITICAL_SECTION  g_tx_cs;
static SOCKET            g_sock = INVALID_SOCKET;
static volatile int      g_quit = 0;
static int               g_connected = 0;
static uint32_t          g_req_seq = 1;

static fcmd_root_t       g_roots[MAX_ROOTS];
static uint16_t          g_root_cnt = 0;
static pane_state_t      g_panes[2];
static int               g_active_pane = 0;
static int               g_show_hidden = 0;
static HWND              g_fn_btns[NUM_FN_BTNS];
static HWND              g_status_hwnd = NULL;
static char              g_init_path[2][512];

/* Active transfer progress & modal sub-dialogs */
static HWND              g_prog_hwnd = NULL;
static uint32_t          g_active_job_id = 0;
static uint8_t           g_active_job_op = 0;
static HWND              g_conf_hwnd = NULL;
static uint32_t          g_conf_job_id = 0;
static HWND              g_prop_hwnd = NULL;

/* Reusable modal input box state */
static int               g_in_done = 0;
static int               g_in_ok = 0;
static char              g_in_buf[512];

static void request_dir(int pane, const char *path_utf8);
static void request_roots(void);
static void start_file_op(uint8_t op);
static void do_open_selected(int pane, uint8_t mode);
static void do_rename_selected(int pane);
static void do_mkdir_dialog(int pane);
static void do_goto_dialog(int pane);
static void do_props_selected(int pane);
static void pane_go_up(int pane);
static void pane_go_root(int pane);
static void set_active_pane(int pane);

/* =========================================================================
 * Network TX / RX Helpers
 * ========================================================================= */
static int send_all(SOCKET s, const void *buf, uint32_t len) {
    const char *p = (const char *)buf;
    uint32_t done = 0;
    while (done < len) {
        int n = send(s, p + done, (int)(len - done), 0);
        if (n <= 0) return 0;
        done += (uint32_t)n;
    }
    return 1;
}

static int recv_all(SOCKET s, void *buf, uint32_t len) {
    char *p = (char *)buf;
    uint32_t done = 0;
    while (done < len) {
        int n = recv(s, p + done, (int)(len - done), 0);
        if (n <= 0) return 0;
        done += (uint32_t)n;
    }
    return 1;
}

static int send_host_msg(uint16_t type, const void *payload, uint32_t len) {
    fcmd_hdr_t h;
    int ok = 0;
    h.magic  = FCMD_MAGIC;
    h.type   = type;
    h.flags  = 0;
    h.req_id = g_req_seq++;
    h.len    = len;
    EnterCriticalSection(&g_tx_cs);
    if (g_sock != INVALID_SOCKET) {
        ok = send_all(g_sock, &h, sizeof(h));
        if (ok && len > 0 && payload) {
            ok = send_all(g_sock, payload, len);
        }
    }
    LeaveCriticalSection(&g_tx_cs);
    return ok;
}

static DWORD WINAPI net_thread_proc(LPVOID unused) {
    (void)unused;
    while (!g_quit) {
        SOCKET s;
        struct sockaddr_in sa;
        int opt = 1;
        fcmd_hello_t hel;

        s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) { Sleep(1000); continue; }
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&opt, sizeof(opt));
        setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, (const char *)&opt, sizeof(opt));

        m_zero(&sa, sizeof(sa));
        sa.sin_family      = AF_INET;
        sa.sin_port        = htons(FCMD_DEFAULT_PORT);
        sa.sin_addr.s_addr = inet_addr("10.0.2.2");

        if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
            closesocket(s);
            Sleep(1200);
            continue;
        }

        EnterCriticalSection(&g_tx_cs);
        g_sock = s;
        LeaveCriticalSection(&g_tx_cs);

        hel.version = 1;
        hel.flags   = 0;
        send_host_msg(FMSG_HELLO, &hel, sizeof(hel));
        if (g_main_hwnd) PostMessageA(g_main_hwnd, WM_APP_NETCONN, 0, 0);

        while (!g_quit) {
            fcmd_hdr_t h;
            net_pkt_t *pkt;
            if (!recv_all(s, &h, sizeof(h))) break;
            if (h.magic != FCMD_MAGIC || h.len > FCMD_MAX_PAYLOAD) break;
            pkt = (net_pkt_t *)HeapAlloc(GetProcessHeap(), 0, sizeof(net_pkt_t) + h.len);
            if (!pkt) break;
            pkt->type   = h.type;
            pkt->req_id = h.req_id;
            pkt->len    = h.len;
            if (h.len > 0 && !recv_all(s, pkt->data, h.len)) {
                HeapFree(GetProcessHeap(), 0, pkt);
                break;
            }
            if (!PostMessageA(g_main_hwnd, WM_APP_NETMSG, 0, (LPARAM)pkt)) {
                HeapFree(GetProcessHeap(), 0, pkt);
            }
        }

        EnterCriticalSection(&g_tx_cs);
        if (g_sock == s) g_sock = INVALID_SOCKET;
        LeaveCriticalSection(&g_tx_cs);
        closesocket(s);
        if (!g_quit && g_main_hwnd) PostMessageA(g_main_hwnd, WM_APP_NETDISC, 0, 0);
        Sleep(1200);
    }
    return 0;
}

/* =========================================================================
 * Crisp Win98 16x16 Built-In ImageList Icons (Parent, Folder, Link, File, Exec)
 * ========================================================================= */
static void put_px(uint8_t *rgb, uint8_t *msk, int x, int y, COLORREF c) {
    if (x < 0 || x >= 16 || y < 0 || y >= 16) return;
    int off = ((15 - y) * 16 + x) * 3;
    rgb[off + 0] = GetBValue(c);
    rgb[off + 1] = GetGValue(c);
    rgb[off + 2] = GetRValue(c);
    msk[(15 - y) * 2 + (x >> 3)] &= (uint8_t)~(0x80u >> (x & 7));
}

static void draw_rect_px(uint8_t *rgb, uint8_t *msk, int x0, int y0, int x1, int y1, COLORREF fill, COLORREF border) {
    int x, y;
    for (y = y0; y <= y1; y++) {
        for (x = x0; x <= x1; x++) {
            COLORREF c = (x == x0 || x == x1 || y == y0 || y == y1) ? border : fill;
            put_px(rgb, msk, x, y, c);
        }
    }
}

static void draw_shortcut_badge(uint8_t *rgb, uint8_t *msk) {
    draw_rect_px(rgb, msk, 1, 9, 7, 15, RGB(255, 255, 255), RGB(0, 0, 0));
    put_px(rgb, msk, 3, 13, RGB(0, 0, 0));
    put_px(rgb, msk, 4, 12, RGB(0, 0, 0));
    put_px(rgb, msk, 5, 11, RGB(0, 0, 0));
    put_px(rgb, msk, 4, 11, RGB(0, 0, 0));
    put_px(rgb, msk, 5, 12, RGB(0, 0, 0));
}

static void add_icon_to_iml(HIMAGELIST iml, int kind) {
    uint8_t rgb[16 * 16 * 3];
    uint8_t msk[16 * 2];
    BITMAPINFO bi;
    HDC hdc;
    HBITMAP hbm_col, hbm_msk;
    int i;

    m_zero(rgb, sizeof(rgb));
    for (i = 0; i < (int)sizeof(msk); i++) msk[i] = 0xFFu;

    if (kind == ICO_PARENT) {
        /* Yellow folder with crisp blue up-arrow */
        draw_rect_px(rgb, msk, 1, 3, 6, 5, RGB(255, 224, 112), RGB(128, 96, 16));
        draw_rect_px(rgb, msk, 1, 5, 14, 14, RGB(255, 212, 92), RGB(128, 96, 16));
        for (i = 4; i <= 11; i++) put_px(rgb, msk, 8, i, RGB(0, 0, 160));
        put_px(rgb, msk, 7, 5, RGB(0, 0, 160)); put_px(rgb, msk, 9, 5, RGB(0, 0, 160));
        put_px(rgb, msk, 6, 6, RGB(0, 0, 160)); put_px(rgb, msk, 10, 6, RGB(0, 0, 160));
        for (i = 5; i <= 8; i++) put_px(rgb, msk, i, 11, RGB(0, 0, 160));
    } else if (kind == ICO_DIR || kind == ICO_DIR_LINK) {
        draw_rect_px(rgb, msk, 1, 2, 7, 5, RGB(255, 232, 130), RGB(132, 98, 20));
        draw_rect_px(rgb, msk, 1, 4, 14, 13, RGB(255, 210, 88), RGB(132, 98, 20));
        for (i = 2; i <= 13; i++) put_px(rgb, msk, i, 5, RGB(255, 244, 180));
        if (kind == ICO_DIR_LINK) draw_shortcut_badge(rgb, msk);
    } else if (kind == ICO_FILE) {
        draw_rect_px(rgb, msk, 2, 1, 13, 14, RGB(255, 255, 255), RGB(64, 64, 80));
        draw_rect_px(rgb, msk, 10, 1, 13, 4, RGB(208, 214, 224), RGB(64, 64, 80));
        for (i = 4; i <= 11; i++) {
            put_px(rgb, msk, i, 6, RGB(128, 136, 150));
            put_px(rgb, msk, i, 9, RGB(128, 136, 150));
            put_px(rgb, msk, i, 12, RGB(128, 136, 150));
        }
    } else {
        /* Executable / app window icon */
        draw_rect_px(rgb, msk, 1, 2, 14, 13, RGB(232, 236, 242), RGB(32, 40, 64));
        draw_rect_px(rgb, msk, 2, 3, 13, 5, RGB(0, 64, 160), RGB(0, 48, 128));
        put_px(rgb, msk, 12, 4, RGB(255, 255, 255));
        draw_rect_px(rgb, msk, 4, 7, 11, 11, RGB(64, 160, 96), RGB(24, 96, 48));
    }

    m_zero(&bi, sizeof(bi));
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = 16;
    bi.bmiHeader.biHeight      = 16;
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 24;
    bi.bmiHeader.biCompression = BI_RGB;

    hdc = GetDC(NULL);
    hbm_col = CreateDIBitmap(hdc, &bi.bmiHeader, CBM_INIT, rgb, &bi, DIB_RGB_COLORS);
    ReleaseDC(NULL, hdc);
    hbm_msk = CreateBitmap(16, 16, 1, 1, msk);
    if (hbm_col && hbm_msk) {
        ImageList_Add(iml, hbm_col, hbm_msk);
    }
    if (hbm_col) DeleteObject(hbm_col);
    if (hbm_msk) DeleteObject(hbm_msk);
}

static HIMAGELIST create_commander_imagelist(void) {
    HIMAGELIST iml = ImageList_Create(16, 16, ILC_COLOR24 | ILC_MASK, 5, 1);
    if (!iml) return NULL;
    add_icon_to_iml(iml, ICO_PARENT);
    add_icon_to_iml(iml, ICO_DIR);
    add_icon_to_iml(iml, ICO_DIR_LINK);
    add_icon_to_iml(iml, ICO_FILE);
    add_icon_to_iml(iml, ICO_EXEC);
    return iml;
}

/* =========================================================================
 * Pane Data Management, Sorting & UI Refresh
 * ========================================================================= */
static void free_pane_entries(pane_state_t *ps) {
    uint32_t i;
    if (ps->entries) {
        for (i = 0; i < ps->count; i++) {
            if (ps->entries[i].utf8_name) HeapFree(GetProcessHeap(), 0, ps->entries[i].utf8_name);
            if (ps->entries[i].disp_name) HeapFree(GetProcessHeap(), 0, ps->entries[i].disp_name);
        }
        HeapFree(GetProcessHeap(), 0, ps->entries);
        ps->entries = NULL;
    }
    ps->count = 0;
    ps->file_cnt = 0;
    ps->dir_cnt = 0;
}

static int cmp_entries(const pane_entry_t *a, const pane_entry_t *b, int col, int asc) {
    int ad = (a->flags & FENT_DIR) ? 1 : 0;
    int bd = (b->flags & FENT_DIR) ? 1 : 0;
    int r = 0;
    if (a->is_parent != b->is_parent) return a->is_parent ? -1 : 1;
    if (ad != bd) return ad ? -1 : 1; /* Always keep folders above files */

    if (col == SORT_COL_EXT) {
        r = s_icmp(a->ext, b->ext);
        if (r == 0) r = s_icmp(a->disp_name, b->disp_name);
    } else if (col == SORT_COL_SIZE) {
        if (a->size < b->size) r = -1;
        else if (a->size > b->size) r = 1;
        else r = s_icmp(a->disp_name, b->disp_name);
    } else if (col == SORT_COL_DATE) {
        if (a->mtime < b->mtime) r = -1;
        else if (a->mtime > b->mtime) r = 1;
        else r = s_icmp(a->disp_name, b->disp_name);
    } else {
        r = s_icmp(a->disp_name, b->disp_name);
    }
    return asc ? r : -r;
}

static void sort_pane_entries(pane_state_t *ps) {
    /* In-place heapsort (O(n log n) worst-case, zero recursion stack risk on Win98!) */
    uint32_t n = ps->count;
    uint32_t start, end;
    if (n < 2u) return;
    start = n / 2u;
    while (start > 0u) {
        uint32_t root = --start;
        for (;;) {
            uint32_t child = root * 2u + 1u;
            if (child >= n) break;
            if (child + 1u < n && cmp_entries(&ps->entries[child], &ps->entries[child + 1u], ps->sort_col, ps->sort_asc) < 0)
                child++;
            if (cmp_entries(&ps->entries[root], &ps->entries[child], ps->sort_col, ps->sort_asc) < 0) {
                pane_entry_t tmp = ps->entries[root];
                ps->entries[root] = ps->entries[child];
                ps->entries[child] = tmp;
                root = child;
            } else {
                break;
            }
        }
    }
    end = n;
    while (end > 1u) {
        uint32_t root = 0u;
        pane_entry_t tmp = ps->entries[0];
        end--;
        ps->entries[0] = ps->entries[end];
        ps->entries[end] = tmp;
        for (;;) {
            uint32_t child = root * 2u + 1u;
            if (child >= end) break;
            if (child + 1u < end && cmp_entries(&ps->entries[child], &ps->entries[child + 1u], ps->sort_col, ps->sort_asc) < 0)
                child++;
            if (cmp_entries(&ps->entries[root], &ps->entries[child], ps->sort_col, ps->sort_asc) < 0) {
                pane_entry_t sw = ps->entries[root];
                ps->entries[root] = ps->entries[child];
                ps->entries[child] = sw;
                root = child;
            } else {
                break;
            }
        }
    }
}

static void pane_update_headers(int pane) {
    static const char *k_cols[4] = { "Name", "Ext", "Size", "Modified" };
    pane_state_t *ps = &g_panes[pane];
    int c;
    for (c = 0; c < 4; c++) {
        char buf[24];
        LVCOLUMNA lvc;
        s_copy(buf, k_cols[c], sizeof(buf));
        if (c == ps->sort_col) s_cat(buf, ps->sort_asc ? " ^" : " v", sizeof(buf));
        m_zero(&lvc, sizeof(lvc));
        lvc.mask    = LVCF_TEXT;
        lvc.pszText = buf;
        SendMessageA(ps->hlv, LVM_SETCOLUMNA, (WPARAM)c, (LPARAM)&lvc);
    }
}

static void pane_update_sel_summary(int pane) {
    pane_state_t *ps = &g_panes[pane];
    int idx = -1;
    uint32_t sel_cnt = 0;
    uint64_t sel_bytes = 0;
    char msg[128], szs[32];

    while ((idx = (int)SendMessageA(ps->hlv, LVM_GETNEXTITEM, (WPARAM)idx, LVNI_SELECTED)) != -1) {
        if ((uint32_t)idx < ps->count && !ps->entries[idx].is_parent) {
            sel_cnt++;
            if (!(ps->entries[idx].flags & FENT_DIR)) {
                sel_bytes += ps->entries[idx].size;
            }
        }
    }
    msg[0] = '\0';
    if (sel_cnt > 0u) {
        s_cat_u32(msg, sel_cnt, sizeof(msg));
        s_cat(msg, " selected (", sizeof(msg));
        fmt_bytes64(sel_bytes, szs, sizeof(szs));
        s_cat(msg, szs, sizeof(msg));
        s_cat(msg, ")  |  ", sizeof(msg));
    }
    s_cat_u32(msg, ps->file_cnt, sizeof(msg));
    s_cat(msg, " file(s), ", sizeof(msg));
    s_cat_u32(msg, ps->dir_cnt, sizeof(msg));
    s_cat(msg, " dir(s)", sizeof(msg));
    SetWindowTextA(ps->hinfo, msg);
}

static void pane_sync_drive_combo(int pane) {
    pane_state_t *ps = &g_panes[pane];
    int best = -1;
    size_t best_len = 0;
    uint16_t i;
    for (i = 0; i < g_root_cnt; i++) {
        size_t rl = s_len(g_roots[i].linux_path);
        if (rl == 0) continue;
        if (s_istarts(ps->path_utf8, g_roots[i].linux_path)) {
            char next = ps->path_utf8[rl];
            if (rl == 1 || next == '\0' || next == '/') {
                if (rl >= best_len) {
                    best_len = rl;
                    best = (int)i;
                }
            }
        }
    }
    if (best >= 0) {
        SendMessageA(ps->hcmb, CB_SETCURSEL, (WPARAM)best, 0);
    }
}

static void pane_populate_lv(int pane) {
    pane_state_t *ps = &g_panes[pane];
    uint32_t i;
    int focus_row = 0;
    char sz_str[32], dt_str[32], free_str[64], s1[24], s2[24];

    sort_pane_entries(ps);
    pane_update_headers(pane);

    SendMessageA(ps->hlv, WM_SETREDRAW, FALSE, 0);
    SendMessageA(ps->hlv, LVM_DELETEALLITEMS, 0, 0);

    for (i = 0; i < ps->count; i++) {
        const pane_entry_t *e = &ps->entries[i];
        LVITEMA lvi;
        int img;

        if (e->is_parent) {
            img = ICO_PARENT;
        } else if (e->flags & FENT_DIR) {
            img = (e->flags & FENT_SYMLINK) ? ICO_DIR_LINK : ICO_DIR;
        } else if (e->flags & FENT_EXEC) {
            img = ICO_EXEC;
        } else {
            img = ICO_FILE;
        }

        if (ps->pending_focus_utf8[0] && s_icmp(e->utf8_name, ps->pending_focus_utf8) == 0) {
            focus_row = (int)i;
        }

        m_zero(&lvi, sizeof(lvi));
        lvi.mask    = LVIF_TEXT | LVIF_IMAGE;
        lvi.iItem   = (int)i;
        lvi.pszText = e->disp_name;
        lvi.iImage  = img;
        SendMessageA(ps->hlv, LVM_INSERTITEMA, 0, (LPARAM)&lvi);

        lvi.mask = LVIF_TEXT;
        lvi.iSubItem = 1;
        lvi.pszText = (char *)e->ext;
        SendMessageA(ps->hlv, LVM_SETITEMTEXTA, (WPARAM)i, (LPARAM)&lvi);

        if (e->is_parent) {
            s_copy(sz_str, "<UP>", sizeof(sz_str));
            s_copy(dt_str, "", sizeof(dt_str));
        } else if (e->flags & FENT_DIR) {
            s_copy(sz_str, (e->flags & FENT_SYMLINK) ? "<LNK>" : "<DIR>", sizeof(sz_str));
            fmt_unix_time(e->mtime, dt_str, sizeof(dt_str));
        } else {
            fmt_bytes64(e->size, sz_str, sizeof(sz_str));
            fmt_unix_time(e->mtime, dt_str, sizeof(dt_str));
        }
        lvi.iSubItem = 2;
        lvi.pszText = sz_str;
        SendMessageA(ps->hlv, LVM_SETITEMTEXTA, (WPARAM)i, (LPARAM)&lvi);

        lvi.iSubItem = 3;
        lvi.pszText = dt_str;
        SendMessageA(ps->hlv, LVM_SETITEMTEXTA, (WPARAM)i, (LPARAM)&lvi);
    }

    ps->pending_focus_utf8[0] = '\0';
    if (ps->count > 0u) {
        LVITEMA fs;
        m_zero(&fs, sizeof(fs));
        fs.stateMask = LVIS_FOCUSED | LVIS_SELECTED;
        fs.state     = LVIS_FOCUSED | LVIS_SELECTED;
        SendMessageA(ps->hlv, LVM_SETITEMSTATE, (WPARAM)focus_row, (LPARAM)&fs);
        SendMessageA(ps->hlv, LVM_ENSUREVISIBLE, (WPARAM)focus_row, FALSE);
    }

    SendMessageA(ps->hlv, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(ps->hlv, NULL, TRUE);

    if (ps->total_bytes > 0u) {
        fmt_bytes64(ps->free_bytes, s1, sizeof(s1));
        fmt_bytes64(ps->total_bytes, s2, sizeof(s2));
        s_copy(free_str, s1, sizeof(free_str));
        s_cat(free_str, " free / ", sizeof(free_str));
        s_cat(free_str, s2, sizeof(free_str));
    } else {
        s_copy(free_str, "", sizeof(free_str));
    }
    SetWindowTextA(ps->hlbl_free, free_str);
    pane_sync_drive_combo(pane);
    pane_update_sel_summary(pane);
    InvalidateRect(g_main_hwnd, &ps->rc_hdr, FALSE);
}

static void populate_drive_combos(void) {
    int p;
    uint16_t i;
    for (p = 0; p < 2; p++) {
        HWND hc = g_panes[p].hcmb;
        SendMessageA(hc, CB_RESETCONTENT, 0, 0);
        for (i = 0; i < g_root_cnt; i++) {
            char line[64];
            s_copy(line, g_roots[i].letter, sizeof(line));
            s_cat(line, " [", sizeof(line));
            s_cat(line, g_roots[i].label, sizeof(line));
            if (g_roots[i].flags & FROOT_READONLY) s_cat(line, " RO", sizeof(line));
            s_cat(line, "]", sizeof(line));
            SendMessageA(hc, CB_ADDSTRING, 0, (LPARAM)line);
        }
        pane_sync_drive_combo(p);
    }
}

/* =========================================================================
 * Wire Request Senders
 * ========================================================================= */
static void request_roots(void) {
    send_host_msg(FMSG_LIST_ROOTS, NULL, 0);
}

static void request_dir(int pane, const char *path_utf8) {
    uint16_t plen = (uint16_t)s_len(path_utf8);
    uint8_t *buf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, sizeof(fcmd_list_dir_req_t) + plen);
    fcmd_list_dir_req_t *rq;
    if (!buf) return;
    rq = (fcmd_list_dir_req_t *)buf;
    rq->pane        = (uint8_t)pane;
    rq->show_hidden = (uint8_t)(g_show_hidden ? 1u : 0u);
    rq->path_len    = plen;
    if (plen > 0) m_copy(buf + sizeof(*rq), path_utf8, plen);
    send_host_msg(FMSG_LIST_DIR, buf, (uint32_t)(sizeof(*rq) + plen));
    HeapFree(GetProcessHeap(), 0, buf);
}

static void request_open_item(uint8_t mode, const char *path_utf8) {
    uint16_t plen = (uint16_t)s_len(path_utf8);
    uint8_t *buf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, sizeof(fcmd_open_req_t) + plen);
    fcmd_open_req_t *rq;
    if (!buf) return;
    rq = (fcmd_open_req_t *)buf;
    rq->mode     = mode;
    rq->pad      = 0;
    rq->path_len = plen;
    if (plen > 0) m_copy(buf + sizeof(*rq), path_utf8, plen);
    send_host_msg(FMSG_OPEN_ITEM, buf, (uint32_t)(sizeof(*rq) + plen));
    HeapFree(GetProcessHeap(), 0, buf);
}

/* =========================================================================
 * Modal Input Prompt Dialog (MkDir, Rename, Go To Path)
 * ========================================================================= */
static LRESULT CALLBACK input_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_COMMAND: {
            WORD id = LOWORD(wp);
            if (id == IDC_IN_OK || id == IDOK) {
                GetDlgItemTextA(hwnd, IDC_IN_EDIT, g_in_buf, sizeof(g_in_buf));
                g_in_ok = 1;
                g_in_done = 1;
                return 0;
            }
            if (id == IDC_IN_CANCEL || id == IDCANCEL) {
                g_in_ok = 0;
                g_in_done = 1;
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            g_in_ok = 0;
            g_in_done = 1;
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static HWND add_ctrl(HWND parent, DWORD ex, const char *cls, const char *txt,
                     DWORD style, int x, int y, int w, int h, int id, HFONT font) {
    HWND hc = CreateWindowExA(ex, cls, txt, WS_CHILD | WS_VISIBLE | style,
                              x, y, w, h, parent, (HMENU)(INT_PTR)id, g_hinst, NULL);
    if (hc && font) SendMessageA(hc, WM_SETFONT, (WPARAM)font, FALSE);
    return hc;
}

static int run_input_dialog(const char *title, const char *prompt, const char *init_val,
                            char *out_buf, size_t out_cap) {
    RECT pr, wr;
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    int dw, dh, x, y;
    HWND hdlg, hedit;
    MSG msg;

    wr.left = 0; wr.top = 0; wr.right = 380; wr.bottom = 112;
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    dw = wr.right - wr.left;
    dh = wr.bottom - wr.top;
    GetWindowRect(g_main_hwnd, &pr);
    x = pr.left + (pr.right - pr.left - dw) / 2;
    y = pr.top  + (pr.bottom - pr.top - dh) / 2;

    g_in_done = 0;
    g_in_ok = 0;
    s_copy(g_in_buf, init_val ? init_val : "", sizeof(g_in_buf));

    hdlg = CreateWindowExA(WS_EX_DLGMODALFRAME, "Win98HostCmdInputDlg", title, style,
                           x, y, dw, dh, g_main_hwnd, NULL, g_hinst, NULL);
    if (!hdlg) return 0;

    add_ctrl(hdlg, 0, "STATIC", prompt, SS_LEFT, 12, 12, 356, 18, IDC_IN_LBL, g_font_ui);
    hedit = add_ctrl(hdlg, WS_EX_CLIENTEDGE, "EDIT", g_in_buf,
                     ES_AUTOHSCROLL | WS_TABSTOP, 12, 34, 356, 22, IDC_IN_EDIT, g_font_ui);
    add_ctrl(hdlg, 0, "BUTTON", "OK", BS_DEFPUSHBUTTON | WS_TABSTOP, 206, 74, 76, 24, IDC_IN_OK, g_font_bold);
    add_ctrl(hdlg, 0, "BUTTON", "Cancel", BS_PUSHBUTTON | WS_TABSTOP, 292, 74, 76, 24, IDC_IN_CANCEL, g_font_ui);

    EnableWindow(g_main_hwnd, FALSE);
    ShowWindow(hdlg, SW_SHOW);
    SetFocus(hedit);
    SendMessageA(hedit, EM_SETSEL, 0, -1);

    while (!g_in_done && GetMessageA(&msg, NULL, 0, 0) > 0) {
        if (IsDialogMessageA(hdlg, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    EnableWindow(g_main_hwnd, TRUE);
    DestroyWindow(hdlg);
    SetForegroundWindow(g_main_hwnd);
    if (g_in_ok) {
        s_copy(out_buf, g_in_buf, out_cap);
        return 1;
    }
    return 0;
}

/* =========================================================================
 * Transfer Progress, Overwrite Conflict & Properties Dialogs
 * ========================================================================= */
static LRESULT CALLBACK prog_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_COMMAND:
            if (LOWORD(wp) == IDC_PR_CANCEL || LOWORD(wp) == IDCANCEL) {
                fcmd_cancel_op_t c;
                c.job_id = g_active_job_id;
                send_host_msg(FMSG_CANCEL_OP, &c, sizeof(c));
                SetDlgItemTextA(hwnd, IDC_PR_TITLE, "Cancelling operation...");
                EnableWindow(GetDlgItem(hwnd, IDC_PR_CANCEL), FALSE);
                return 0;
            }
            break;
        case WM_CLOSE: {
            fcmd_cancel_op_t c;
            c.job_id = g_active_job_id;
            send_host_msg(FMSG_CANCEL_OP, &c, sizeof(c));
            return 0;
        }
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static void show_progress_dialog(uint8_t op) {
    const char *cap = (op == FOP_MOVE) ? "Host Move (Native Linux I/O)"
                    : (op == FOP_DELETE) ? "Host Delete (Native Linux I/O)"
                    : "Host Copy (Native Linux I/O)";
    if (!g_prog_hwnd || !IsWindow(g_prog_hwnd)) {
        RECT pr, wr;
        DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
        int dw, dh, x, y;
        HWND hb1, hb2;
        wr.left = 0; wr.top = 0; wr.right = 440; wr.bottom = 192;
        AdjustWindowRectEx(&wr, style, FALSE, 0);
        dw = wr.right - wr.left; dh = wr.bottom - wr.top;
        GetWindowRect(g_main_hwnd, &pr);
        x = pr.left + (pr.right - pr.left - dw) / 2;
        y = pr.top  + (pr.bottom - pr.top - dh) / 2;

        g_prog_hwnd = CreateWindowExA(WS_EX_DLGMODALFRAME, "Win98HostCmdProgDlg", cap, style,
                                      x, y, dw, dh, g_main_hwnd, NULL, g_hinst, NULL);
        if (!g_prog_hwnd) return;
        add_ctrl(g_prog_hwnd, 0, "STATIC", "Preparing...", SS_LEFT | SS_NOPREFIX,
                 12, 10, 416, 16, IDC_PR_TITLE, g_font_bold);
        add_ctrl(g_prog_hwnd, 0, "STATIC", "", SS_LEFT | SS_NOPREFIX,
                 12, 30, 416, 16, IDC_PR_FILE, g_font_ui);
        add_ctrl(g_prog_hwnd, 0, "STATIC", "", SS_LEFT | SS_NOPREFIX,
                 12, 48, 416, 16, IDC_PR_DST, g_font_ui);
        hb1 = add_ctrl(g_prog_hwnd, 0, PROGRESS_CLASSA, "", PBS_SMOOTH,
                       12, 70, 416, 16, IDC_PR_BAR_FILE, NULL);
        hb2 = add_ctrl(g_prog_hwnd, 0, PROGRESS_CLASSA, "", PBS_SMOOTH,
                       12, 92, 416, 18, IDC_PR_BAR_TOT, NULL);
        SendMessageA(hb1, PBM_SETRANGE32, 0, 1000);
        SendMessageA(hb2, PBM_SETRANGE32, 0, 1000);
        add_ctrl(g_prog_hwnd, 0, "STATIC", "", SS_LEFT | SS_NOPREFIX,
                 12, 118, 416, 16, IDC_PR_STATS, g_font_ui);
        add_ctrl(g_prog_hwnd, 0, "STATIC", "", SS_LEFT | SS_NOPREFIX,
                 12, 136, 416, 16, IDC_PR_SPEED, g_font_ui);
        add_ctrl(g_prog_hwnd, 0, "BUTTON", "Cancel", BS_PUSHBUTTON | WS_TABSTOP,
                 178, 160, 84, 24, IDC_PR_CANCEL, g_font_ui);
    }
    SetWindowTextA(g_prog_hwnd, cap);
    EnableWindow(GetDlgItem(g_prog_hwnd, IDC_PR_CANCEL), TRUE);
    SendDlgItemMessageA(g_prog_hwnd, IDC_PR_BAR_FILE, PBM_SETPOS, 0, 0);
    SendDlgItemMessageA(g_prog_hwnd, IDC_PR_BAR_TOT, PBM_SETPOS, 0, 0);
    ShowWindow(g_prog_hwnd, SW_SHOW);
    SetForegroundWindow(g_prog_hwnd);
}

static void hide_progress_dialog(void) {
    if (g_prog_hwnd && IsWindow(g_prog_hwnd)) ShowWindow(g_prog_hwnd, SW_HIDE);
}

static void send_conflict_action(uint8_t act) {
    fcmd_conflict_reply_t r;
    m_zero(&r, sizeof(r));
    r.job_id = g_conf_job_id;
    r.action = act;
    send_host_msg(FMSG_CONFLICT_REPLY, &r, sizeof(r));
    if (g_conf_hwnd && IsWindow(g_conf_hwnd)) ShowWindow(g_conf_hwnd, SW_HIDE);
}

static LRESULT CALLBACK conf_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDC_CF_OVERWRITE:     send_conflict_action(FCONFLICT_OVERWRITE); return 0;
                case IDC_CF_OVERWRITE_ALL: send_conflict_action(FCONFLICT_OVERWRITE_ALL); return 0;
                case IDC_CF_SKIP:          send_conflict_action(FCONFLICT_SKIP); return 0;
                case IDC_CF_SKIP_ALL:      send_conflict_action(FCONFLICT_SKIP_ALL); return 0;
                case IDC_CF_CANCEL:
                case IDCANCEL:             send_conflict_action(FCONFLICT_CANCEL); return 0;
            }
            break;
        case WM_CLOSE:
            send_conflict_action(FCONFLICT_CANCEL);
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static void show_conflict_dialog(const fcmd_op_conflict_t *cf) {
    char msg[260], sline[128], dline[128], sz[32], dt[32];
    g_conf_job_id = cf->job_id;
    if (!g_conf_hwnd || !IsWindow(g_conf_hwnd)) {
        RECT pr, wr;
        DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
        int dw, dh, x, y;
        wr.left = 0; wr.top = 0; wr.right = 468; wr.bottom = 148;
        AdjustWindowRectEx(&wr, style, FALSE, 0);
        dw = wr.right - wr.left; dh = wr.bottom - wr.top;
        GetWindowRect(g_main_hwnd, &pr);
        x = pr.left + (pr.right - pr.left - dw) / 2;
        y = pr.top  + (pr.bottom - pr.top - dh) / 2;
        g_conf_hwnd = CreateWindowExA(WS_EX_DLGMODALFRAME, "Win98HostCmdConfDlg",
                                      "Confirm File Overwrite", style,
                                      x, y, dw, dh,
                                      (g_prog_hwnd && IsWindowVisible(g_prog_hwnd)) ? g_prog_hwnd : g_main_hwnd,
                                      NULL, g_hinst, NULL);
        if (!g_conf_hwnd) { send_conflict_action(FCONFLICT_CANCEL); return; }
        add_ctrl(g_conf_hwnd, 0, "STATIC", "", SS_LEFT | SS_NOPREFIX, 12, 10, 444, 34, IDC_CF_MSG, g_font_bold);
        add_ctrl(g_conf_hwnd, 0, "STATIC", "", SS_LEFT | SS_NOPREFIX, 12, 50, 444, 18, IDC_CF_SRC, g_font_ui);
        add_ctrl(g_conf_hwnd, 0, "STATIC", "", SS_LEFT | SS_NOPREFIX, 12, 70, 444, 18, IDC_CF_DST, g_font_ui);
        add_ctrl(g_conf_hwnd, 0, "BUTTON", "Overwrite",     BS_DEFPUSHBUTTON | WS_TABSTOP, 12,  108, 84, 26, IDC_CF_OVERWRITE, g_font_bold);
        add_ctrl(g_conf_hwnd, 0, "BUTTON", "Overwrite All", BS_PUSHBUTTON | WS_TABSTOP,   102,  108, 96, 26, IDC_CF_OVERWRITE_ALL, g_font_ui);
        add_ctrl(g_conf_hwnd, 0, "BUTTON", "Skip",          BS_PUSHBUTTON | WS_TABSTOP,   204,  108, 76, 26, IDC_CF_SKIP, g_font_ui);
        add_ctrl(g_conf_hwnd, 0, "BUTTON", "Skip All",      BS_PUSHBUTTON | WS_TABSTOP,   286,  108, 80, 26, IDC_CF_SKIP_ALL, g_font_ui);
        add_ctrl(g_conf_hwnd, 0, "BUTTON", "Cancel",        BS_PUSHBUTTON | WS_TABSTOP,   372,  108, 84, 26, IDC_CF_CANCEL, g_font_ui);
    }
    s_copy(msg, "File already exists in ", sizeof(msg));
    s_cat(msg, cf->dst_dir, sizeof(msg));
    s_cat(msg, ":\r\n", sizeof(msg));
    s_cat(msg, cf->name, sizeof(msg));
    SetDlgItemTextA(g_conf_hwnd, IDC_CF_MSG, msg);

    fmt_bytes64(cf->src_size, sz, sizeof(sz));
    fmt_unix_time(cf->src_mtime, dt, sizeof(dt));
    s_copy(sline, "Source:   ", sizeof(sline));
    s_cat(sline, sz, sizeof(sline));
    s_cat(sline, "   (", sizeof(sline));
    s_cat(sline, dt, sizeof(sline));
    s_cat(sline, ")", sizeof(sline));
    SetDlgItemTextA(g_conf_hwnd, IDC_CF_SRC, sline);

    fmt_bytes64(cf->dst_size, sz, sizeof(sz));
    fmt_unix_time(cf->dst_mtime, dt, sizeof(dt));
    s_copy(dline, "Existing: ", sizeof(dline));
    s_cat(dline, sz, sizeof(dline));
    s_cat(dline, "   (", sizeof(dline));
    s_cat(dline, dt, sizeof(dline));
    s_cat(dline, ")", sizeof(dline));
    SetDlgItemTextA(g_conf_hwnd, IDC_CF_DST, dline);

    ShowWindow(g_conf_hwnd, SW_SHOW);
    SetForegroundWindow(g_conf_hwnd);
}

static LRESULT CALLBACK prop_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_COMMAND && (LOWORD(wp) == IDC_PP_CLOSE || LOWORD(wp) == IDCANCEL || LOWORD(wp) == IDOK)) {
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    }
    if (msg == WM_CLOSE) {
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static void show_props_dialog(const char *text) {
    if (!g_prop_hwnd || !IsWindow(g_prop_hwnd)) {
        RECT pr, wr;
        DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
        int dw, dh, x, y;
        wr.left = 0; wr.top = 0; wr.right = 440; wr.bottom = 224;
        AdjustWindowRectEx(&wr, style, FALSE, 0);
        dw = wr.right - wr.left; dh = wr.bottom - wr.top;
        GetWindowRect(g_main_hwnd, &pr);
        x = pr.left + (pr.right - pr.left - dw) / 2;
        y = pr.top  + (pr.bottom - pr.top - dh) / 2;
        g_prop_hwnd = CreateWindowExA(WS_EX_DLGMODALFRAME, "Win98HostCmdPropDlg",
                                      "Host File Properties", style,
                                      x, y, dw, dh, g_main_hwnd, NULL, g_hinst, NULL);
        if (!g_prop_hwnd) return;
        add_ctrl(g_prop_hwnd, WS_EX_CLIENTEDGE, "EDIT", "",
                 ES_MULTILINE | ES_READONLY | WS_VSCROLL | ES_AUTOHSCROLL,
                 10, 10, 420, 172, IDC_PP_TEXT, g_font_mono);
        add_ctrl(g_prop_hwnd, 0, "BUTTON", "Close", BS_DEFPUSHBUTTON | WS_TABSTOP,
                 354, 190, 76, 24, IDC_PP_CLOSE, g_font_ui);
    }
    SetDlgItemTextA(g_prop_hwnd, IDC_PP_TEXT, text);
    ShowWindow(g_prop_hwnd, SW_SHOW);
    SetForegroundWindow(g_prop_hwnd);
}

/* =========================================================================
 * File Actions (Open, Copy, Move, Delete, Rename, MkDir, Go Up, Properties)
 * ========================================================================= */
static int get_focused_or_selected_idx(int pane) {
    HWND hlv = g_panes[pane].hlv;
    int idx = (int)SendMessageA(hlv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
    if (idx < 0) idx = (int)SendMessageA(hlv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_FOCUSED);
    if (idx >= 0 && (uint32_t)idx < g_panes[pane].count) return idx;
    return -1;
}

static void build_child_utf8(const char *dir, const char *name, char *out, size_t cap) {
    s_copy(out, dir, cap);
    if (s_len(out) > 1 || (s_len(out) == 1 && out[0] != '/')) {
        s_cat(out, "/", cap);
    }
    s_cat(out, name, cap);
}

static void pane_go_up(int pane) {
    pane_state_t *ps = &g_panes[pane];
    char parent[1024];
    size_t len = s_len(ps->path_utf8);
    size_t i;
    if (len <= 1u) return;
    s_copy(parent, ps->path_utf8, sizeof(parent));
    while (len > 1u && parent[len - 1u] == '/') parent[--len] = '\0';
    i = len;
    while (i > 0u && parent[i - 1u] != '/') i--;
    s_copy(ps->pending_focus_utf8, parent + i, sizeof(ps->pending_focus_utf8));
    if (i <= 1u) {
        parent[0] = '/'; parent[1] = '\0';
    } else {
        parent[i - 1u] = '\0';
    }
    request_dir(pane, parent);
}

static void pane_go_root(int pane) {
    pane_state_t *ps = &g_panes[pane];
    int sel = (int)SendMessageA(ps->hcmb, CB_GETCURSEL, 0, 0);
    if (sel >= 0 && sel < (int)g_root_cnt) {
        request_dir(pane, g_roots[sel].linux_path);
    } else {
        request_dir(pane, "/");
    }
}

static void do_open_selected(int pane, uint8_t mode) {
    pane_state_t *ps = &g_panes[pane];
    char full[1280];
    int idx;

    if (mode == FOPEN_DRIVES_CPL) {
        request_open_item(FOPEN_DRIVES_CPL, "");
        return;
    }
    if (mode == FOPEN_TERMINAL) {
        request_open_item(FOPEN_TERMINAL, ps->path_utf8);
        return;
    }
    idx = get_focused_or_selected_idx(pane);
    if (idx < 0) {
        if (mode == FOPEN_EXPLORER) request_open_item(FOPEN_EXPLORER, ps->path_utf8);
        return;
    }
    if (ps->entries[idx].is_parent) {
        if (mode == FOPEN_DEFAULT) pane_go_up(pane);
        else request_open_item(mode, ps->path_utf8);
        return;
    }
    build_child_utf8(ps->path_utf8, ps->entries[idx].utf8_name, full, sizeof(full));
    if (mode == FOPEN_DEFAULT && (ps->entries[idx].flags & FENT_DIR)) {
        request_dir(pane, full);
        return;
    }
    request_open_item(mode, full);
}

static void start_file_op(uint8_t op) {
    int src_p = g_active_pane;
    int dst_p = 1 - src_p;
    pane_state_t *ps = &g_panes[src_p];
    pane_state_t *pd = &g_panes[dst_p];
    int idx = -1;
    uint16_t cnt = 0;
    uint32_t names_bytes = 0;
    uint16_t slen, dlen;
    uint8_t *buf, *wp;
    fcmd_start_op_req_t *rq;
    char q[320], first_name[128];

    if (!g_connected) {
        SetWindowTextA(g_status_hwnd, "Not connected to host transfer engine (portal-filecmd).");
        return;
    }
    if (g_active_job_id != 0u) {
        SetWindowTextA(g_status_hwnd, "A host transfer is already in progress.");
        return;
    }

    first_name[0] = '\0';
    while ((idx = (int)SendMessageA(ps->hlv, LVM_GETNEXTITEM, (WPARAM)idx, LVNI_SELECTED)) != -1) {
        if ((uint32_t)idx < ps->count && !ps->entries[idx].is_parent) {
            uint16_t nl = (uint16_t)s_len(ps->entries[idx].utf8_name);
            if (cnt == 0u) s_copy(first_name, ps->entries[idx].disp_name, sizeof(first_name));
            cnt++;
            names_bytes += 2u + (uint32_t)nl;
        }
    }
    if (cnt == 0u) {
        SetWindowTextA(g_status_hwnd, "Select one or more files/folders first.");
        return;
    }

    if (op == FOP_DELETE) {
        s_copy(q, "Permanently delete ", sizeof(q));
        if (cnt == 1u) {
            s_cat(q, "'", sizeof(q)); s_cat(q, first_name, sizeof(q)); s_cat(q, "'", sizeof(q));
        } else {
            s_cat_u32(q, cnt, sizeof(q)); s_cat(q, " selected items", sizeof(q));
        }
        s_cat(q, " on the host filesystem?\r\n\r\nThis cannot be undone.", sizeof(q));
        if (MessageBoxA(g_main_hwnd, q, "Confirm Host Delete", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) {
            return;
        }
    } else {
        s_copy(q, (op == FOP_MOVE) ? "Move " : "Copy ", sizeof(q));
        if (cnt == 1u) {
            s_cat(q, "'", sizeof(q)); s_cat(q, first_name, sizeof(q)); s_cat(q, "'", sizeof(q));
        } else {
            s_cat_u32(q, cnt, sizeof(q)); s_cat(q, " selected items", sizeof(q));
        }
        s_cat(q, " natively on host to:\r\n", sizeof(q));
        s_cat(q, pd->path_disp, sizeof(q));
        if (MessageBoxA(g_main_hwnd, q, (op == FOP_MOVE) ? "Confirm Host Move (F6)" : "Confirm Host Copy (F5)",
                        MB_OKCANCEL | MB_ICONQUESTION) != IDOK) {
            return;
        }
    }

    slen = (uint16_t)s_len(ps->path_utf8);
    dlen = (op == FOP_DELETE) ? 0u : (uint16_t)s_len(pd->path_utf8);
    buf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, sizeof(fcmd_start_op_req_t) + slen + dlen + names_bytes);
    if (!buf) return;
    rq = (fcmd_start_op_req_t *)buf;
    rq->op          = op;
    rq->src_pane    = (uint8_t)src_p;
    rq->item_count  = cnt;
    rq->src_dir_len = slen;
    rq->dst_dir_len = dlen;
    wp = buf + sizeof(*rq);
    if (slen > 0) { m_copy(wp, ps->path_utf8, slen); wp += slen; }
    if (dlen > 0) { m_copy(wp, pd->path_utf8, dlen); wp += dlen; }

    idx = -1;
    while ((idx = (int)SendMessageA(ps->hlv, LVM_GETNEXTITEM, (WPARAM)idx, LVNI_SELECTED)) != -1) {
        if ((uint32_t)idx < ps->count && !ps->entries[idx].is_parent) {
            uint16_t nl = (uint16_t)s_len(ps->entries[idx].utf8_name);
            m_copy(wp, &nl, 2); wp += 2;
            m_copy(wp, ps->entries[idx].utf8_name, nl); wp += nl;
        }
    }

    g_active_job_op = op;
    show_progress_dialog(op);
    send_host_msg(FMSG_START_OP, buf, (uint32_t)(wp - buf));
    HeapFree(GetProcessHeap(), 0, buf);
}

static void do_mkdir_dialog(int pane) {
    char name[260];
    if (!run_input_dialog("New Folder (F7)", "Enter name for the new folder:", "", name, sizeof(name))) return;
    if (!name[0]) return;
    {
        uint16_t dlen = (uint16_t)s_len(g_panes[pane].path_utf8);
        uint16_t nlen = (uint16_t)s_len(name);
        uint8_t *buf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, sizeof(fcmd_mkdir_req_t) + dlen + nlen);
        fcmd_mkdir_req_t *rq;
        if (!buf) return;
        rq = (fcmd_mkdir_req_t *)buf;
        rq->pane = (uint8_t)pane; rq->pad = 0; rq->dir_len = dlen; rq->name_len = nlen; rq->pad2 = 0;
        m_copy(buf + sizeof(*rq), g_panes[pane].path_utf8, dlen);
        m_copy(buf + sizeof(*rq) + dlen, name, nlen);
        s_copy(g_panes[pane].pending_focus_utf8, name, sizeof(g_panes[pane].pending_focus_utf8));
        send_host_msg(FMSG_MKDIR, buf, (uint32_t)(sizeof(*rq) + dlen + nlen));
        HeapFree(GetProcessHeap(), 0, buf);
    }
}

static void do_rename_selected(int pane) {
    pane_state_t *ps = &g_panes[pane];
    int idx = get_focused_or_selected_idx(pane);
    char new_name[260];
    if (idx < 0 || ps->entries[idx].is_parent) return;
    if (!run_input_dialog("Rename (F2)", "Enter new name:", ps->entries[idx].disp_name, new_name, sizeof(new_name)))
        return;
    if (!new_name[0]) return;
    {
        uint16_t dlen = (uint16_t)s_len(ps->path_utf8);
        uint16_t olen = (uint16_t)s_len(ps->entries[idx].utf8_name);
        uint16_t nlen = (uint16_t)s_len(new_name);
        uint8_t *buf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, sizeof(fcmd_rename_req_t) + dlen + olen + nlen);
        fcmd_rename_req_t *rq;
        if (!buf) return;
        rq = (fcmd_rename_req_t *)buf;
        rq->pane = (uint8_t)pane; rq->pad = 0; rq->dir_len = dlen; rq->old_len = olen; rq->new_len = nlen;
        m_copy(buf + sizeof(*rq), ps->path_utf8, dlen);
        m_copy(buf + sizeof(*rq) + dlen, ps->entries[idx].utf8_name, olen);
        m_copy(buf + sizeof(*rq) + dlen + olen, new_name, nlen);
        s_copy(ps->pending_focus_utf8, new_name, sizeof(ps->pending_focus_utf8));
        send_host_msg(FMSG_RENAME, buf, (uint32_t)(sizeof(*rq) + dlen + olen + nlen));
        HeapFree(GetProcessHeap(), 0, buf);
    }
}

static void do_goto_dialog(int pane) {
    char pbuf[512];
    if (!run_input_dialog("Go to Folder (Ctrl+L)",
                          "Enter Win98 (L:\\..., M:\\..., C:\\...) or Linux (/...) path:",
                          g_panes[pane].path_disp, pbuf, sizeof(pbuf)))
        return;
    if (pbuf[0]) request_dir(pane, pbuf);
}

static void do_props_selected(int pane) {
    pane_state_t *ps = &g_panes[pane];
    int idx = get_focused_or_selected_idx(pane);
    char full[1280];
    uint16_t plen;
    uint8_t *buf;
    fcmd_stat_req_t *rq;
    if (idx < 0 || ps->entries[idx].is_parent) {
        s_copy(full, ps->path_utf8, sizeof(full));
    } else {
        build_child_utf8(ps->path_utf8, ps->entries[idx].utf8_name, full, sizeof(full));
    }
    plen = (uint16_t)s_len(full);
    buf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, sizeof(fcmd_stat_req_t) + plen);
    if (!buf) return;
    rq = (fcmd_stat_req_t *)buf;
    rq->path_len = plen; rq->pad = 0;
    m_copy(buf + sizeof(*rq), full, plen);
    send_host_msg(FMSG_STAT_ITEM, buf, (uint32_t)(sizeof(*rq) + plen));
    HeapFree(GetProcessHeap(), 0, buf);
}

static void pane_mark_op(int pane, int mode) {
    pane_state_t *ps = &g_panes[pane];
    uint32_t i;
    LVITEMA lvi;
    for (i = 0; i < ps->count; i++) {
        if (ps->entries[i].is_parent) continue;
        m_zero(&lvi, sizeof(lvi));
        lvi.stateMask = LVIS_SELECTED;
        if (mode == 0) {
            lvi.state = LVIS_SELECTED;
        } else if (mode == 1) {
            lvi.state = 0;
        } else {
            UINT cur = (UINT)SendMessageA(ps->hlv, LVM_GETITEMSTATE, (WPARAM)i, LVIS_SELECTED);
            lvi.state = (cur & LVIS_SELECTED) ? 0 : LVIS_SELECTED;
        }
        SendMessageA(ps->hlv, LVM_SETITEMSTATE, (WPARAM)i, (LPARAM)&lvi);
    }
    pane_update_sel_summary(pane);
}

static void set_active_pane(int pane) {
    if (pane < 0 || pane > 1) return;
    g_active_pane = pane;
    if (g_panes[pane].hlv) SetFocus(g_panes[pane].hlv);
    InvalidateRect(g_main_hwnd, &g_panes[0].rc_hdr, FALSE);
    InvalidateRect(g_main_hwnd, &g_panes[1].rc_hdr, FALSE);
}

/* =========================================================================
 * Incoming Host Message Dispatcher
 * ========================================================================= */
static void handle_dir_resp(const uint8_t *buf, uint32_t len) {
    const fcmd_dir_resp_t *dr;
    pane_state_t *ps;
    uint32_t off, i, n_add, out_i = 0;
    int has_parent;
    const uint8_t *p;

    if (len < sizeof(fcmd_dir_resp_t)) return;
    dr = (const fcmd_dir_resp_t *)buf;
    if (dr->pane > 1u) return;
    ps = &g_panes[dr->pane];

    off = (uint32_t)sizeof(*dr);
    if (off + dr->path_utf8_len + dr->path_disp_len + dr->err_len > len) return;

    {
        uint32_t ul = dr->path_utf8_len < sizeof(ps->path_utf8) - 1 ? dr->path_utf8_len : (uint32_t)sizeof(ps->path_utf8) - 1;
        uint32_t dl = dr->path_disp_len < sizeof(ps->path_disp) - 1 ? dr->path_disp_len : (uint32_t)sizeof(ps->path_disp) - 1;
        if (!dr->ok) {
            char err[256];
            uint32_t el = dr->err_len < sizeof(err) - 1 ? dr->err_len : (uint32_t)sizeof(err) - 1;
            m_copy(err, buf + off + dr->path_utf8_len + dr->path_disp_len, el);
            err[el] = '\0';
            SetWindowTextA(g_status_hwnd, err[0] ? err : "Failed to list directory.");
            return;
        }
        m_copy(ps->path_utf8, buf + off, ul); ps->path_utf8[ul] = '\0';
        m_copy(ps->path_disp, buf + off + dr->path_utf8_len, dl); ps->path_disp[dl] = '\0';
    }
    off += (uint32_t)dr->path_utf8_len + (uint32_t)dr->path_disp_len + (uint32_t)dr->err_len;

    free_pane_entries(ps);
    ps->total_bytes = dr->total_bytes;
    ps->free_bytes  = dr->free_bytes;

    has_parent = (s_len(ps->path_utf8) > 1u) ? 1 : 0;
    n_add = dr->count + (uint32_t)has_parent;
    if (n_add > 0u) {
        ps->entries = (pane_entry_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n_add * sizeof(pane_entry_t));
        if (!ps->entries) return;
    }

    if (has_parent) {
        char *u = (char *)HeapAlloc(GetProcessHeap(), 0, 3);
        char *d = (char *)HeapAlloc(GetProcessHeap(), 0, 3);
        if (u && d) {
            s_copy(u, "..", 3);
            s_copy(d, "..", 3);
            ps->entries[out_i].utf8_name = u;
            ps->entries[out_i].disp_name = d;
            ps->entries[out_i].ext       = "";
            ps->entries[out_i].flags     = FENT_DIR;
            ps->entries[out_i].is_parent = 1;
            out_i++;
        }
    }

    p = buf + off;
    for (i = 0; i < dr->count; i++) {
        const fcmd_entry_hdr_t *eh;
        char *u, *d;
        if ((uint32_t)(p - buf) + sizeof(*eh) > len) break;
        eh = (const fcmd_entry_hdr_t *)p;
        p += sizeof(*eh);
        if ((uint32_t)(p - buf) + eh->utf8_len + eh->disp_len > len) break;

        u = (char *)HeapAlloc(GetProcessHeap(), 0, (size_t)eh->utf8_len + 1u);
        d = (char *)HeapAlloc(GetProcessHeap(), 0, (size_t)eh->disp_len + 1u);
        if (!u || !d) {
            if (u) HeapFree(GetProcessHeap(), 0, u);
            if (d) HeapFree(GetProcessHeap(), 0, d);
            break;
        }
        m_copy(u, p, eh->utf8_len); u[eh->utf8_len] = '\0'; p += eh->utf8_len;
        m_copy(d, p, eh->disp_len); d[eh->disp_len] = '\0'; p += eh->disp_len;

        ps->entries[out_i].utf8_name = u;
        ps->entries[out_i].disp_name = d;
        ps->entries[out_i].ext       = find_ext(d, eh->flags);
        ps->entries[out_i].size      = eh->size;
        ps->entries[out_i].mtime     = eh->mtime;
        ps->entries[out_i].flags     = eh->flags;
        ps->entries[out_i].is_parent = 0;
        if (eh->flags & FENT_DIR) ps->dir_cnt++;
        else ps->file_cnt++;
        out_i++;
    }
    ps->count = out_i;
    pane_populate_lv(dr->pane);
}

static void handle_op_progress(const fcmd_op_progress_t *pr) {
    char sbuf[160], spbuf[128], b1[32], b2[32];
    uint32_t fpct, tpct;

    if (pr->job_id != 0u && (pr->state == FSTATE_SCANNING || pr->state == FSTATE_RUNNING)) {
        g_active_job_id = pr->job_id;
    }

    if (g_prog_hwnd && IsWindow(g_prog_hwnd)) {
        SetDlgItemTextA(g_prog_hwnd, IDC_PR_TITLE, pr->status_msg);
        s_copy(sbuf, "File: ", sizeof(sbuf));
        s_cat(sbuf, pr->cur_file[0] ? pr->cur_file : "-", sizeof(sbuf));
        SetDlgItemTextA(g_prog_hwnd, IDC_PR_FILE, sbuf);

        s_copy(sbuf, "To:   ", sizeof(sbuf));
        s_cat(sbuf, pr->dst_path[0] ? pr->dst_path : "-", sizeof(sbuf));
        SetDlgItemTextA(g_prog_hwnd, IDC_PR_DST, sbuf);

        fpct = pct1000_u64(pr->file_done, pr->file_bytes);
        tpct = (pr->total_bytes > 0u) ? pct1000_u64(pr->done_bytes, pr->total_bytes)
                                      : pct1000_u64(pr->done_files, pr->total_files);
        SendDlgItemMessageA(g_prog_hwnd, IDC_PR_BAR_FILE, PBM_SETPOS, (WPARAM)fpct, 0);
        SendDlgItemMessageA(g_prog_hwnd, IDC_PR_BAR_TOT, PBM_SETPOS, (WPARAM)tpct, 0);

        fmt_bytes64(pr->done_bytes, b1, sizeof(b1));
        fmt_bytes64(pr->total_bytes, b2, sizeof(b2));
        s_copy(sbuf, "Items: ", sizeof(sbuf));
        s_cat_u32(sbuf, pr->done_files, sizeof(sbuf));
        s_cat(sbuf, " / ", sizeof(sbuf));
        s_cat_u32(sbuf, pr->total_files, sizeof(sbuf));
        s_cat(sbuf, "    (", sizeof(sbuf));
        s_cat(sbuf, b1, sizeof(sbuf));
        s_cat(sbuf, " / ", sizeof(sbuf));
        s_cat(sbuf, b2, sizeof(sbuf));
        s_cat(sbuf, ")", sizeof(sbuf));
        SetDlgItemTextA(g_prog_hwnd, IDC_PR_STATS, sbuf);

        spbuf[0] = '\0';
        if (pr->speed_kbps >= 1024u) {
            uint32_t mbs = pr->speed_kbps / 1024u;
            uint32_t dec = ((pr->speed_kbps % 1024u) * 10u) / 1024u;
            s_copy(spbuf, "Host Speed: ", sizeof(spbuf));
            s_cat_u32(spbuf, mbs, sizeof(spbuf));
            s_cat(spbuf, ".", sizeof(spbuf));
            s_cat_u32(spbuf, dec, sizeof(spbuf));
            s_cat(spbuf, " MB/s", sizeof(spbuf));
        } else if (pr->speed_kbps > 0u) {
            s_copy(spbuf, "Host Speed: ", sizeof(spbuf));
            s_cat_u32(spbuf, pr->speed_kbps, sizeof(spbuf));
            s_cat(spbuf, " KB/s", sizeof(spbuf));
        } else if (pr->flags & FPROG_REFLINK) {
            s_copy(spbuf, "Host Speed: Instant CoW Reflink", sizeof(spbuf));
        } else if (pr->flags & FPROG_FAST_RENAME) {
            s_copy(spbuf, "Host Speed: Instant O(1) Rename", sizeof(spbuf));
        }
        if (pr->eta_sec > 0u) {
            s_cat(spbuf, "    ETA: ", sizeof(spbuf));
            s_cat_2d(spbuf, pr->eta_sec / 60u, sizeof(spbuf));
            s_cat(spbuf, ":", sizeof(spbuf));
            s_cat_2d(spbuf, pr->eta_sec % 60u, sizeof(spbuf));
        }
        SetDlgItemTextA(g_prog_hwnd, IDC_PR_SPEED, spbuf);
    }

    if (pr->state == FSTATE_DONE || pr->state == FSTATE_ERROR || pr->state == FSTATE_CANCELLED) {
        g_active_job_id = 0u;
        if (g_conf_hwnd && IsWindow(g_conf_hwnd)) ShowWindow(g_conf_hwnd, SW_HIDE);
        hide_progress_dialog();
        SetWindowTextA(g_status_hwnd, pr->status_msg);
        if (pr->state == FSTATE_ERROR) {
            MessageBoxA(g_main_hwnd, pr->status_msg, "Host File Commander", MB_OK | MB_ICONERROR);
        }
        request_roots();
        request_dir(0, g_panes[0].path_utf8);
        request_dir(1, g_panes[1].path_utf8);
    }
}

static void dispatch_host_msg(uint16_t type, const uint8_t *buf, uint32_t len) {
    if (type == FMSG_ROOTS_RESP && len >= sizeof(fcmd_roots_resp_t)) {
        const fcmd_roots_resp_t *rr = (const fcmd_roots_resp_t *)buf;
        uint16_t cnt = rr->count;
        int first_load = (g_root_cnt == 0u && !g_panes[0].path_utf8[0]);
        if (cnt > MAX_ROOTS) cnt = MAX_ROOTS;
        if (len >= sizeof(*rr) + (uint32_t)cnt * sizeof(fcmd_root_t)) {
            g_root_cnt = cnt;
            if (cnt > 0u) m_copy(g_roots, buf + sizeof(*rr), (size_t)cnt * sizeof(fcmd_root_t));
            populate_drive_combos();
            if (first_load) {
                const char *p0 = g_init_path[0][0] ? g_init_path[0] : "L:";
                const char *p1 = g_init_path[1][0] ? g_init_path[1] : "L:";
                /* If a host drive M:..Z: is mounted and no CLI path was passed, open it in right pane! */
                if (!g_init_path[1][0]) {
                    uint16_t i;
                    for (i = 0; i < g_root_cnt; i++) {
                        if (g_roots[i].flags & FROOT_HOST_DRIVE) {
                            p1 = g_roots[i].linux_path;
                            break;
                        }
                    }
                }
                request_dir(0, p0);
                request_dir(1, p1);
            }
        }
    } else if (type == FMSG_DIR_RESP) {
        handle_dir_resp(buf, len);
    } else if (type == FMSG_OP_PROGRESS && len >= sizeof(fcmd_op_progress_t)) {
        handle_op_progress((const fcmd_op_progress_t *)buf);
    } else if (type == FMSG_OP_CONFLICT && len >= sizeof(fcmd_op_conflict_t)) {
        show_conflict_dialog((const fcmd_op_conflict_t *)buf);
    } else if (type == FMSG_SIMPLE_RESP && len >= sizeof(fcmd_simple_resp_t)) {
        const fcmd_simple_resp_t *sr = (const fcmd_simple_resp_t *)buf;
        SetWindowTextA(g_status_hwnd, sr->msg);
        if (sr->ok && sr->pane <= 1u) {
            request_dir(0, g_panes[0].path_utf8);
            request_dir(1, g_panes[1].path_utf8);
        } else if (!sr->ok) {
            MessageBoxA(g_main_hwnd, sr->msg, "Host File Commander", MB_OK | MB_ICONWARNING);
        }
    } else if (type == FMSG_STAT_RESP && len >= sizeof(fcmd_stat_resp_t)) {
        const fcmd_stat_resp_t *st = (const fcmd_stat_resp_t *)buf;
        if (st->ok) show_props_dialog(st->text);
        else SetWindowTextA(g_status_hwnd, st->text);
    }
}

/* =========================================================================
 * Subclassed ListView (Total Commander Keyboard UX + Context Menu)
 * ========================================================================= */
static LRESULT CALLBACK lv_sub_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    int pane = (hwnd == g_panes[1].hlv) ? 1 : 0;

    if (msg == WM_SETFOCUS) {
        if (g_active_pane != pane) {
            g_active_pane = pane;
            InvalidateRect(g_main_hwnd, &g_panes[0].rc_hdr, FALSE);
            InvalidateRect(g_main_hwnd, &g_panes[1].rc_hdr, FALSE);
        }
    } else if (msg == WM_KEYDOWN) {
        int ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (wp == VK_TAB) {
            set_active_pane(1 - pane);
            return 0;
        }
        if (wp == VK_RETURN) {
            if (GetKeyState(VK_MENU) & 0x8000) do_props_selected(pane);
            else do_open_selected(pane, FOPEN_DEFAULT);
            return 0;
        }
        if (wp == VK_BACK) {
            pane_go_up(pane);
            return 0;
        }
        if (wp == VK_SPACE || wp == VK_INSERT) {
            /* Classic Total Commander Space/Insert: toggle current row & advance cursor */
            int cur = (int)SendMessageA(hwnd, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_FOCUSED);
            if (cur >= 0 && (uint32_t)cur < g_panes[pane].count) {
                LVITEMA lvi;
                if (!g_panes[pane].entries[cur].is_parent) {
                    UINT st = (UINT)SendMessageA(hwnd, LVM_GETITEMSTATE, (WPARAM)cur, LVIS_SELECTED);
                    m_zero(&lvi, sizeof(lvi));
                    lvi.stateMask = LVIS_SELECTED;
                    lvi.state     = (st & LVIS_SELECTED) ? 0 : LVIS_SELECTED;
                    SendMessageA(hwnd, LVM_SETITEMSTATE, (WPARAM)cur, (LPARAM)&lvi);
                }
                if ((uint32_t)(cur + 1) < g_panes[pane].count) {
                    m_zero(&lvi, sizeof(lvi));
                    lvi.stateMask = LVIS_FOCUSED;
                    lvi.state     = 0;
                    SendMessageA(hwnd, LVM_SETITEMSTATE, (WPARAM)cur, (LPARAM)&lvi);
                    lvi.state     = LVIS_FOCUSED;
                    SendMessageA(hwnd, LVM_SETITEMSTATE, (WPARAM)(cur + 1), (LPARAM)&lvi);
                    SendMessageA(hwnd, LVM_ENSUREVISIBLE, (WPARAM)(cur + 1), FALSE);
                }
                pane_update_sel_summary(pane);
            }
            return 0;
        }
        if (wp == VK_F2) { do_rename_selected(pane); return 0; }
        if (wp == VK_F3) { do_open_selected(pane, FOPEN_DEFAULT); return 0; }
        if (wp == VK_F5) { start_file_op(FOP_COPY); return 0; }
        if (wp == VK_F6) { start_file_op(FOP_MOVE); return 0; }
        if (wp == VK_F7) { do_mkdir_dialog(pane); return 0; }
        if (wp == VK_F8 || wp == VK_DELETE) { start_file_op(FOP_DELETE); return 0; }
        if (wp == VK_F9) { do_open_selected(pane, FOPEN_DRIVES_CPL); return 0; }
        if (ctrl && wp == 'A') { pane_mark_op(pane, 0); return 0; }
        if (ctrl && wp == 'H') { PostMessageA(g_main_hwnd, WM_COMMAND, IDM_SHOW_HIDDEN, 0); return 0; }
        if (ctrl && wp == 'L') { do_goto_dialog(pane); return 0; }
        if (ctrl && wp == 'R') { PostMessageA(g_main_hwnd, WM_COMMAND, IDM_CMD_REFRESH, 0); return 0; }
        if (ctrl && wp == 'U') { PostMessageA(g_main_hwnd, WM_COMMAND, IDM_CMD_SWAP, 0); return 0; }
    } else if (msg == WM_SYSKEYDOWN && wp == VK_RETURN) {
        do_props_selected(pane);
        return 0;
    } else if (msg == WM_CHAR && wp == '\t') {
        return 0; /* Suppress default beep on Tab */
    }
    return CallWindowProcA(g_orig_lv_proc, hwnd, msg, wp, lp);
}

/* =========================================================================
 * Main Window Layout, Painting & Event Handling
 * ========================================================================= */
static void layout_main_window(HWND hwnd) {
    RECT rc;
    int cw, ch, gap = 6, margin = 6;
    int pw, p, x, y_drv = 6, y_hdr = 34, y_lv = 58, lv_h, y_info, y_fn, y_st;
    int fn_w, i;

    GetClientRect(hwnd, &rc);
    cw = rc.right - rc.left;
    ch = rc.bottom - rc.top;
    if (cw < 320 || ch < 240) return;

    pw     = (cw - margin * 2 - gap) / 2;
    y_st   = ch - 22;
    y_fn   = y_st - 28;
    y_info = y_fn - 22;
    lv_h   = y_info - y_lv - 2;
    if (lv_h < 60) lv_h = 60;

    for (p = 0; p < 2; p++) {
        pane_state_t *ps = &g_panes[p];
        int name_w;
        x = margin + p * (pw + gap);

        MoveWindow(ps->hcmb, x, y_drv, 134, 180, TRUE);
        MoveWindow(ps->hbtn_root, x + 138, y_drv, 22, 22, TRUE);
        MoveWindow(ps->hbtn_up,   x + 162, y_drv, 24, 22, TRUE);
        MoveWindow(ps->hlbl_free, x + 192, y_drv + 3, pw - 192, 18, TRUE);

        ps->rc_hdr.left   = x;
        ps->rc_hdr.top    = y_hdr;
        ps->rc_hdr.right  = x + pw;
        ps->rc_hdr.bottom = y_hdr + 22;

        MoveWindow(ps->hlv, x, y_lv, pw, lv_h, TRUE);
        MoveWindow(ps->hinfo, x, y_info, pw, 19, TRUE);

        name_w = pw - (52 + 74 + 108 + 22);
        if (name_w < 96) name_w = 96;
        SendMessageA(ps->hlv, LVM_SETCOLUMNWIDTH, 0, (LPARAM)name_w);
    }

    fn_w = (cw - margin * 2 - (NUM_FN_BTNS - 1) * 4) / NUM_FN_BTNS;
    for (i = 0; i < NUM_FN_BTNS; i++) {
        int bx = margin + i * (fn_w + 4);
        int bw = (i == NUM_FN_BTNS - 1) ? (cw - margin - bx) : fn_w;
        MoveWindow(g_fn_btns[i], bx, y_fn, bw, 24, TRUE);
    }
    MoveWindow(g_status_hwnd, margin, y_st, cw - margin * 2, 19, TRUE);
    InvalidateRect(hwnd, NULL, TRUE);
}

static void paint_pane_headers(HDC hdc) {
    int p;
    HFONT oldf = (HFONT)SelectObject(hdc, g_font_bold);
    SetBkMode(hdc, TRANSPARENT);
    for (p = 0; p < 2; p++) {
        pane_state_t *ps = &g_panes[p];
        RECT r = ps->rc_hdr, tr;
        int act = (p == g_active_pane);
        HBRUSH hbr = GetSysColorBrush(act ? COLOR_ACTIVECAPTION : COLOR_INACTIVECAPTION);
        FillRect(hdc, &r, hbr);
        DrawEdge(hdc, &r, EDGE_SUNKEN, BF_RECT);
        SetTextColor(hdc, GetSysColor(act ? COLOR_CAPTIONTEXT : COLOR_INACTIVECAPTIONTEXT));
        tr = r;
        tr.left += 6; tr.right -= 6;
        DrawTextA(hdc, ps->path_disp[0] ? ps->path_disp : "(connecting...)", -1, &tr,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    SelectObject(hdc, oldf);
}

static void show_pane_context_menu(int pane) {
    HMENU hm = CreatePopupMenu();
    POINT pt;
    UINT sel;
    if (!hm) return;
    AppendMenuA(hm, MF_STRING, IDM_FILE_OPEN,     "Open (Enter)");
    AppendMenuA(hm, MF_STRING, IDM_FILE_EXPLORER, "Open in Windows 98 Explorer");
    AppendMenuA(hm, MF_STRING, IDM_FILE_TERM,     "Open Linux Terminal Here");
    AppendMenuA(hm, MF_SEPARATOR, 0, NULL);
    AppendMenuA(hm, MF_STRING, IDM_FILE_COPY,     "Copy to Other Pane (F5)");
    AppendMenuA(hm, MF_STRING, IDM_FILE_MOVE,     "Move to Other Pane (F6)");
    AppendMenuA(hm, MF_STRING, IDM_FILE_RENAME,   "Rename (F2)");
    AppendMenuA(hm, MF_STRING, IDM_FILE_MKDIR,    "New Folder (F7)");
    AppendMenuA(hm, MF_STRING, IDM_FILE_DELETE,   "Delete (F8)");
    AppendMenuA(hm, MF_SEPARATOR, 0, NULL);
    AppendMenuA(hm, MF_STRING, IDM_FILE_PROPS,    "Properties (Alt+Enter)");
    GetCursorPos(&pt);
    set_active_pane(pane);
    sel = (UINT)TrackPopupMenu(hm, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_main_hwnd, NULL);
    DestroyMenu(hm);
    if (sel) PostMessageA(g_main_hwnd, WM_COMMAND, sel, 0);
}

static HMENU create_commander_menu(void) {
    HMENU mbar = CreateMenu();
    HMENU mf = CreatePopupMenu();
    HMENU mm = CreatePopupMenu();
    HMENU mc = CreatePopupMenu();
    HMENU ms = CreatePopupMenu();
    HMENU mh = CreatePopupMenu();

    AppendMenuA(mf, MF_STRING, IDM_FILE_OPEN,     "&Open\tEnter");
    AppendMenuA(mf, MF_STRING, IDM_FILE_EXPLORER, "Open in Win98 &Explorer");
    AppendMenuA(mf, MF_STRING, IDM_FILE_TERM,     "Open Linux &Terminal Here");
    AppendMenuA(mf, MF_SEPARATOR, 0, NULL);
    AppendMenuA(mf, MF_STRING, IDM_FILE_COPY,     "&Copy to Other Pane...\tF5");
    AppendMenuA(mf, MF_STRING, IDM_FILE_MOVE,     "&Move to Other Pane...\tF6");
    AppendMenuA(mf, MF_STRING, IDM_FILE_RENAME,   "&Rename...\tF2");
    AppendMenuA(mf, MF_STRING, IDM_FILE_MKDIR,    "&New Folder...\tF7");
    AppendMenuA(mf, MF_STRING, IDM_FILE_DELETE,   "&Delete...\tF8");
    AppendMenuA(mf, MF_SEPARATOR, 0, NULL);
    AppendMenuA(mf, MF_STRING, IDM_FILE_PROPS,    "&Properties\tAlt+Enter");
    AppendMenuA(mf, MF_SEPARATOR, 0, NULL);
    AppendMenuA(mf, MF_STRING, IDM_FILE_EXIT,     "E&xit\tAlt+F4");

    AppendMenuA(mm, MF_STRING, IDM_MARK_ALL,      "Select &All\tCtrl+A");
    AppendMenuA(mm, MF_STRING, IDM_MARK_NONE,     "&Unselect All");
    AppendMenuA(mm, MF_STRING, IDM_MARK_INVERT,   "&Invert Selection");

    AppendMenuA(mc, MF_STRING, IDM_CMD_SWAP,      "&Swap Left <-> Right Panels\tCtrl+U");
    AppendMenuA(mc, MF_STRING, IDM_CMD_SAME,      "&Target = Source");
    AppendMenuA(mc, MF_STRING, IDM_CMD_GOTO,      "&Go to Path...\tCtrl+L");
    AppendMenuA(mc, MF_STRING, IDM_CMD_REFRESH,   "&Refresh Both Panels\tCtrl+R");
    AppendMenuA(mc, MF_SEPARATOR, 0, NULL);
    AppendMenuA(mc, MF_STRING, IDM_CMD_DRIVES,    "&Drives && Media Control Panel...\tF9");

    AppendMenuA(ms, MF_STRING, IDM_SHOW_HIDDEN,   "Show &Hidden Files (.*)\tCtrl+H");
    AppendMenuA(ms, MF_SEPARATOR, 0, NULL);
    AppendMenuA(ms, MF_STRING, IDM_SORT_NAME,     "Sort by &Name");
    AppendMenuA(ms, MF_STRING, IDM_SORT_EXT,      "Sort by &Extension");
    AppendMenuA(ms, MF_STRING, IDM_SORT_SIZE,     "Sort by &Size");
    AppendMenuA(ms, MF_STRING, IDM_SORT_DATE,     "Sort by &Date");

    AppendMenuA(mh, MF_STRING, IDM_HELP_ABOUT,    "&Keyboard Shortcuts && About...");

    AppendMenuA(mbar, MF_POPUP, (UINT_PTR)mf, "&File");
    AppendMenuA(mbar, MF_POPUP, (UINT_PTR)mm, "&Mark");
    AppendMenuA(mbar, MF_POPUP, (UINT_PTR)mc, "&Commands");
    AppendMenuA(mbar, MF_POPUP, (UINT_PTR)ms, "&Show");
    AppendMenuA(mbar, MF_POPUP, (UINT_PTR)mh, "&Help");
    return mbar;
}

static LRESULT CALLBACK main_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE:
            layout_main_window(hwnd);
            return 0;

        case WM_GETMINMAXINFO: {
            MINMAXINFO *mmi = (MINMAXINFO *)lp;
            mmi->ptMinTrackSize.x = 640;
            mmi->ptMinTrackSize.y = 420;
            return 0;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            paint_pane_headers(hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            POINT pt;
            int p;
            pt.x = (int)(int16_t)LOWORD(lp);
            pt.y = (int)(int16_t)HIWORD(lp);
            for (p = 0; p < 2; p++) {
                if (PtInRect(&g_panes[p].rc_hdr, pt)) {
                    set_active_pane(p);
                    if (msg == WM_LBUTTONDBLCLK) do_goto_dialog(p);
                    return 0;
                }
            }
            break;
        }

        case WM_NOTIFY: {
            const NMHDR *nh = (const NMHDR *)lp;
            if (nh && (nh->idFrom == IDC_LV_0 || nh->idFrom == IDC_LV_1)) {
                int pane = (nh->idFrom == IDC_LV_1) ? 1 : 0;
                if (nh->code == NM_DBLCLK) {
                    set_active_pane(pane);
                    do_open_selected(pane, FOPEN_DEFAULT);
                    return 0;
                }
                if (nh->code == NM_RCLICK) {
                    show_pane_context_menu(pane);
                    return 0;
                }
                if (nh->code == LVN_ITEMCHANGED) {
                    pane_update_sel_summary(pane);
                    return 0;
                }
                if (nh->code == LVN_COLUMNCLICK) {
                    const NMLISTVIEW *nmv = (const NMLISTVIEW *)lp;
                    pane_state_t *ps = &g_panes[pane];
                    if (ps->sort_col == nmv->iSubItem) ps->sort_asc = !ps->sort_asc;
                    else { ps->sort_col = nmv->iSubItem; ps->sort_asc = (nmv->iSubItem == SORT_COL_NAME || nmv->iSubItem == SORT_COL_EXT) ? 1 : 0; }
                    pane_populate_lv(pane);
                    return 0;
                }
            }
            break;
        }

        case WM_COMMAND: {
            WORD id = LOWORD(wp);
            WORD code = HIWORD(wp);

            if ((id == IDC_DRV_CMB_0 || id == IDC_DRV_CMB_1)) {
                int pane = (id == IDC_DRV_CMB_1) ? 1 : 0;
                if (code == CBN_DROPDOWN) {
                    request_roots();
                    return 0;
                }
                if (code == CBN_SELCHANGE) {
                    int sel = (int)SendMessageA(g_panes[pane].hcmb, CB_GETCURSEL, 0, 0);
                    if (sel >= 0 && sel < (int)g_root_cnt) {
                        set_active_pane(pane);
                        request_dir(pane, g_roots[sel].linux_path);
                    }
                    return 0;
                }
            }
            if (id == IDC_BTN_ROOT_0) { set_active_pane(0); pane_go_root(0); return 0; }
            if (id == IDC_BTN_ROOT_1) { set_active_pane(1); pane_go_root(1); return 0; }
            if (id == IDC_BTN_UP_0)   { set_active_pane(0); pane_go_up(0);   return 0; }
            if (id == IDC_BTN_UP_1)   { set_active_pane(1); pane_go_up(1);   return 0; }

            switch (id) {
                case IDC_FN_BASE + 0:
                case IDM_FILE_RENAME:   do_rename_selected(g_active_pane); return 0;
                case IDC_FN_BASE + 1:
                case IDM_FILE_OPEN:     do_open_selected(g_active_pane, FOPEN_DEFAULT); return 0;
                case IDM_FILE_EXPLORER: do_open_selected(g_active_pane, FOPEN_EXPLORER); return 0;
                case IDM_FILE_TERM:     do_open_selected(g_active_pane, FOPEN_TERMINAL); return 0;
                case IDC_FN_BASE + 2:
                case IDM_FILE_COPY:     start_file_op(FOP_COPY); return 0;
                case IDC_FN_BASE + 3:
                case IDM_FILE_MOVE:     start_file_op(FOP_MOVE); return 0;
                case IDC_FN_BASE + 4:
                case IDM_FILE_MKDIR:    do_mkdir_dialog(g_active_pane); return 0;
                case IDC_FN_BASE + 5:
                case IDM_FILE_DELETE:   start_file_op(FOP_DELETE); return 0;
                case IDC_FN_BASE + 6:
                case IDM_CMD_DRIVES:    do_open_selected(g_active_pane, FOPEN_DRIVES_CPL); return 0;
                case IDM_FILE_PROPS:    do_props_selected(g_active_pane); return 0;
                case IDM_FILE_EXIT:     PostMessageA(hwnd, WM_CLOSE, 0, 0); return 0;
                case IDM_MARK_ALL:      pane_mark_op(g_active_pane, 0); return 0;
                case IDM_MARK_NONE:     pane_mark_op(g_active_pane, 1); return 0;
                case IDM_MARK_INVERT:   pane_mark_op(g_active_pane, 2); return 0;
                case IDM_CMD_SWAP: {
                    char tmp[1024];
                    s_copy(tmp, g_panes[0].path_utf8, sizeof(tmp));
                    request_dir(0, g_panes[1].path_utf8);
                    request_dir(1, tmp);
                    return 0;
                }
                case IDM_CMD_SAME:
                    request_dir(1 - g_active_pane, g_panes[g_active_pane].path_utf8);
                    return 0;
                case IDM_CMD_GOTO:
                    do_goto_dialog(g_active_pane);
                    return 0;
                case IDM_CMD_REFRESH:
                    request_roots();
                    request_dir(0, g_panes[0].path_utf8);
                    request_dir(1, g_panes[1].path_utf8);
                    SetWindowTextA(g_status_hwnd, "Refreshed both panels.");
                    return 0;
                case IDM_SHOW_HIDDEN:
                    g_show_hidden = !g_show_hidden;
                    CheckMenuItem(GetMenu(hwnd), IDM_SHOW_HIDDEN, MF_BYCOMMAND | (g_show_hidden ? MF_CHECKED : MF_UNCHECKED));
                    request_dir(0, g_panes[0].path_utf8);
                    request_dir(1, g_panes[1].path_utf8);
                    return 0;
                case IDM_SORT_NAME:
                case IDM_SORT_EXT:
                case IDM_SORT_SIZE:
                case IDM_SORT_DATE: {
                    int col = (int)(id - IDM_SORT_NAME);
                    pane_state_t *ps = &g_panes[g_active_pane];
                    if (ps->sort_col == col) ps->sort_asc = !ps->sort_asc;
                    else { ps->sort_col = col; ps->sort_asc = (col <= SORT_COL_EXT) ? 1 : 0; }
                    pane_populate_lv(g_active_pane);
                    return 0;
                }
                case IDM_HELP_ABOUT:
                    MessageBoxA(
                        hwnd,
                        "Host File Commander (98-Forever)\r\n"
                        "Native Win98 Dual-Pane Manager for Host-Side File Transfers\r\n\r\n"
                        "All copies, moves, and deletes run directly on the Linux host\r\n"
                        "(copy_file_range / FICLONE reflink / O(1) rename / >4 GB / UTF-8)\r\n"
                        "without pushing file data through Windows 98 or VirtIO-9P.\r\n\r\n"
                        "Shortcuts:\r\n"
                        "  Tab / Enter / Backspace : Switch pane / Open / Parent dir\r\n"
                        "  Space / Insert / Ctrl+A : Select files\r\n"
                        "  F2 Rename   F3 Open   F5 Copy   F6 Move\r\n"
                        "  F7 MkDir    F8 Delete F9 Drives & Media\r\n"
                        "  Ctrl+U Swap Panels   Ctrl+L Go to Path\r\n"
                        "  Ctrl+H Hidden Files  Ctrl+R Refresh  Alt+Enter Properties",
                        "About Host File Commander",
                        MB_OK | MB_ICONINFORMATION
                    );
                    return 0;
            }
            break;
        }

        case WM_APP_NETCONN:
            g_connected = 1;
            SetWindowTextA(g_status_hwnd, "Connected to host transfer engine (native zero-9P I/O).");
            return 0;

        case WM_APP_NETDISC:
            g_connected = 0;
            if (g_active_job_id != 0u) {
                g_active_job_id = 0u;
                if (g_conf_hwnd && IsWindow(g_conf_hwnd)) ShowWindow(g_conf_hwnd, SW_HIDE);
                hide_progress_dialog();
            }
            SetWindowTextA(g_status_hwnd, "Disconnected from portal-filecmd — reconnecting...");
            return 0;

        case WM_APP_NETMSG: {
            net_pkt_t *pkt = (net_pkt_t *)lp;
            if (pkt) {
                dispatch_host_msg(pkt->type, pkt->data, pkt->len);
                HeapFree(GetProcessHeap(), 0, pkt);
            }
            return 0;
        }

        case WM_DESTROY:
            g_quit = 1;
            EnterCriticalSection(&g_tx_cs);
            if (g_sock != INVALID_SOCKET) {
                closesocket(g_sock);
                g_sock = INVALID_SOCKET;
            }
            LeaveCriticalSection(&g_tx_cs);
            free_pane_entries(&g_panes[0]);
            free_pane_entries(&g_panes[1]);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static void add_lv_col(HWND hlv, int idx, const char *title, int width, int right_align) {
    LVCOLUMNA lvc;
    m_zero(&lvc, sizeof(lvc));
    lvc.mask    = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
    lvc.fmt     = right_align ? LVCFMT_RIGHT : LVCFMT_LEFT;
    lvc.cx      = width;
    lvc.pszText = (char *)title;
    SendMessageA(hlv, LVM_INSERTCOLUMNA, (WPARAM)idx, (LPARAM)&lvc);
}

static void parse_cmdline_paths(const char *cmd) {
    int arg = 0;
    const char *p = cmd;
    /* Skip argv[0] */
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '"') { p++; while (*p && *p != '"') p++; if (*p == '"') p++; }
    else { while (*p && *p != ' ' && *p != '\t') p++; }

    while (*p && arg < 2) {
        size_t o = 0;
        int quoted = 0;
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (*p == '"') { quoted = 1; p++; }
        while (*p && o + 1 < sizeof(g_init_path[arg])) {
            if (quoted && *p == '"') { p++; break; }
            if (!quoted && (*p == ' ' || *p == '\t')) break;
            g_init_path[arg][o++] = *p++;
        }
        g_init_path[arg][o] = '\0';
        arg++;
    }
}

void __stdcall WinMainCRTStartup(void) {
    WSADATA wsa;
    WNDCLASSA wc;
    MSG msg;
    HANDLE hThread;
    DWORD tid = 0;
    int sw, sh, ww = 860, wh = 560, p, i;
    static const char *k_fn_labels[NUM_FN_BTNS] = {
        "F2 Rename", "F3 View", "F5 Copy", "F6 Move", "F7 MkDir", "F8 Delete", "F9 Drives"
    };

    g_hinst = GetModuleHandleA(NULL);
    InitializeCriticalSection(&g_tx_cs);
    WSAStartup(MAKEWORD(2, 2), &wsa);
    InitCommonControls();
    parse_cmdline_paths(GetCommandLineA());

    g_font_ui   = CreateFontA(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              DEFAULT_QUALITY, DEFAULT_PITCH | FF_SWISS, "MS Sans Serif");
    g_font_bold = CreateFontA(-11, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                              ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              DEFAULT_QUALITY, DEFAULT_PITCH | FF_SWISS, "MS Sans Serif");
    g_font_mono = CreateFontA(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              DEFAULT_QUALITY, FIXED_PITCH | FF_MODERN, "Courier New");
    g_iml = create_commander_imagelist();

    m_zero(&wc, sizeof(wc));
    wc.style         = CS_DBLCLKS;
    wc.lpfnWndProc   = main_wndproc;
    wc.hInstance     = g_hinst;
    wc.hIcon         = LoadIconA(g_hinst, MAKEINTRESOURCEA(IDI_HOSTCMD));
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_3DFACE);
    wc.lpszClassName = "Win98HostCmdMain";
    RegisterClassA(&wc);

    m_zero(&wc, sizeof(wc));
    wc.lpfnWndProc   = prog_dlg_proc;
    wc.hInstance     = g_hinst;
    wc.hIcon         = LoadIconA(g_hinst, MAKEINTRESOURCEA(IDI_HOSTCMD));
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_3DFACE);
    wc.lpszClassName = "Win98HostCmdProgDlg";
    RegisterClassA(&wc);

    m_zero(&wc, sizeof(wc));
    wc.lpfnWndProc   = conf_dlg_proc;
    wc.hInstance     = g_hinst;
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_3DFACE);
    wc.lpszClassName = "Win98HostCmdConfDlg";
    RegisterClassA(&wc);

    m_zero(&wc, sizeof(wc));
    wc.lpfnWndProc   = input_dlg_proc;
    wc.hInstance     = g_hinst;
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_3DFACE);
    wc.lpszClassName = "Win98HostCmdInputDlg";
    RegisterClassA(&wc);

    m_zero(&wc, sizeof(wc));
    wc.lpfnWndProc   = prop_dlg_proc;
    wc.hInstance     = g_hinst;
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_3DFACE);
    wc.lpszClassName = "Win98HostCmdPropDlg";
    RegisterClassA(&wc);

    sw = GetSystemMetrics(SM_CXSCREEN);
    sh = GetSystemMetrics(SM_CYSCREEN);
    if (ww > sw - 32) ww = sw - 32;
    if (wh > sh - 60) wh = sh - 60;

    g_main_hwnd = CreateWindowExA(
        0, "Win98HostCmdMain", "Host File Commander",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        (sw - ww) / 2, (sh - wh) / 2, ww, wh,
        NULL, create_commander_menu(), g_hinst, NULL
    );
    if (!g_main_hwnd) ExitProcess(1);

    for (p = 0; p < 2; p++) {
        pane_state_t *ps = &g_panes[p];
        ps->sort_col = SORT_COL_NAME;
        ps->sort_asc = 1;
        ps->hcmb = add_ctrl(g_main_hwnd, 0, "COMBOBOX", "",
                            CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                            0, 0, 120, 160, IDC_DRV_CMB_0 + p, g_font_ui);
        ps->hbtn_root = add_ctrl(g_main_hwnd, 0, "BUTTON", "\\",
                                 BS_PUSHBUTTON, 0, 0, 22, 22, IDC_BTN_ROOT_0 + p, g_font_bold);
        ps->hbtn_up   = add_ctrl(g_main_hwnd, 0, "BUTTON", "..",
                                 BS_PUSHBUTTON, 0, 0, 24, 22, IDC_BTN_UP_0 + p, g_font_bold);
        ps->hlbl_free = add_ctrl(g_main_hwnd, 0, "STATIC", "",
                                 SS_LEFT | SS_NOPREFIX, 0, 0, 120, 18, IDC_FREE_LBL_0 + p, g_font_ui);
        ps->hlv = add_ctrl(g_main_hwnd, WS_EX_CLIENTEDGE, WC_LISTVIEWA, "",
                           LVS_REPORT | LVS_SHOWSELALWAYS | WS_TABSTOP,
                           0, 0, 300, 300, IDC_LV_0 + p, g_font_ui);
        SendMessageA(ps->hlv, LVM_SETEXTENDEDLISTVIEWSTYLE, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
        if (g_iml) SendMessageA(ps->hlv, LVM_SETIMAGELIST, LVSIL_SMALL, (LPARAM)g_iml);
        add_lv_col(ps->hlv, 0, "Name",     180, 0);
        add_lv_col(ps->hlv, 1, "Ext",       52, 0);
        add_lv_col(ps->hlv, 2, "Size",      74, 1);
        add_lv_col(ps->hlv, 3, "Modified", 108, 0);
        g_orig_lv_proc = (WNDPROC)SetWindowLongA(ps->hlv, GWL_WNDPROC, (LONG_PTR)lv_sub_proc);

        ps->hinfo = add_ctrl(g_main_hwnd, 0, "STATIC", "",
                             SS_SUNKEN | SS_LEFT | SS_NOPREFIX, 0, 0, 300, 19, IDC_INFO_0 + p, g_font_ui);
    }

    for (i = 0; i < NUM_FN_BTNS; i++) {
        g_fn_btns[i] = add_ctrl(g_main_hwnd, 0, "BUTTON", k_fn_labels[i],
                                BS_PUSHBUTTON, 0, 0, 80, 24, IDC_FN_BASE + i,
                                (i == 2 || i == 3) ? g_font_bold : g_font_ui);
    }
    g_status_hwnd = add_ctrl(g_main_hwnd, 0, "STATIC", "Connecting to host transfer engine (10.0.2.2:9901)...",
                             SS_SUNKEN | SS_LEFT | SS_NOPREFIX, 0, 0, 400, 19, IDC_STATUS, g_font_ui);

    layout_main_window(g_main_hwnd);
    ShowWindow(g_main_hwnd, SW_SHOW);
    UpdateWindow(g_main_hwnd);
    set_active_pane(0);

    hThread = CreateThread(NULL, 0, net_thread_proc, NULL, 0, &tid);

    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        if ((g_conf_hwnd && IsWindowVisible(g_conf_hwnd) && IsDialogMessageA(g_conf_hwnd, &msg)) ||
            (g_prog_hwnd && IsWindowVisible(g_prog_hwnd) && IsDialogMessageA(g_prog_hwnd, &msg)) ||
            (g_prop_hwnd && IsWindowVisible(g_prop_hwnd) && IsDialogMessageA(g_prop_hwnd, &msg))) {
            continue;
        }
        /* Global Total Commander F2..F9 & Tab shortcuts even when focus is on drive bar/buttons */
        if (msg.message == WM_KEYDOWN &&
            !(g_prog_hwnd && IsWindowVisible(g_prog_hwnd)) &&
            !(g_conf_hwnd && IsWindowVisible(g_conf_hwnd)) &&
            !(g_prop_hwnd && IsWindowVisible(g_prop_hwnd)) &&
            (msg.hwnd == g_main_hwnd || GetParent(msg.hwnd) == g_main_hwnd) &&
            msg.hwnd != g_panes[0].hlv && msg.hwnd != g_panes[1].hlv) {
            if (msg.wParam == VK_TAB) { set_active_pane(1 - g_active_pane); continue; }
            if (msg.wParam == VK_F2)  { do_rename_selected(g_active_pane); continue; }
            if (msg.wParam == VK_F3)  { do_open_selected(g_active_pane, FOPEN_DEFAULT); continue; }
            if (msg.wParam == VK_F5)  { start_file_op(FOP_COPY); continue; }
            if (msg.wParam == VK_F6)  { start_file_op(FOP_MOVE); continue; }
            if (msg.wParam == VK_F7)  { do_mkdir_dialog(g_active_pane); continue; }
            if (msg.wParam == VK_F8)  { start_file_op(FOP_DELETE); continue; }
            if (msg.wParam == VK_F9)  { do_open_selected(g_active_pane, FOPEN_DRIVES_CPL); continue; }
        }
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    g_quit = 1;
    if (hThread) {
        WaitForSingleObject(hThread, 1000);
        CloseHandle(hThread);
    }
    if (g_iml) ImageList_Destroy(g_iml);
    WSACleanup();
    DeleteCriticalSection(&g_tx_cs);
    ExitProcess(0);
}
