/*
 * tray98.c - Native Windows 98 SE System Tray, Wi-Fi Picker, Notification Toasts
 *            & Host System Monitor Agent (C:\TOOLS\TRAY98.EXE)
 *
 * Pure zero-CRT Win32 C (KERNEL32 + USER32 + GDI32 + SHELL32 + WS2_32).
 * Connects outbound to host portal-trayd (10.0.2.2:9900) and implements:
 *   #27 - Native Shell_NotifyIconA tray icons (Network/Wi-Fi, Audio Switcher,
 *         USB Safely Remove, Host SysMon, Linux SNI apps) + native Win98 popup
 *         menus (CreatePopupMenu / TrackPopupMenu) & Network/Wi-Fi Picker dialog
 *   #29 - Classic Win98-styled stacked notification toasts above clock tray
 *   #32 - Native Win98 Host System Monitor (live green oscilloscope + CPU/RAM/GPU
 *         bars + Linux process manager with Focus / End Task / Force Kill)
 *   #65 - Native Win98 Setup Wizard for seamless .deb installation & removal
 *
 * Build (MinGW i686, zero CRT):
 *   i686-w64-mingw32-gcc -Os -fno-builtin -Wall -Wextra -mwindows -nostdlib \
 *     -e _WinMainCRTStartup@0 -o tray98.exe tray98.c \
 *     -lkernel32 -luser32 -lgdi32 -lshell32 -lws2_32
 */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commctrl.h>
#include <commdlg.h>
#include <winnetwk.h>
#include <stdint.h>
#include "tray_proto.h"

#ifndef OPENFILENAME_SIZE_VERSION_400A
#define OPENFILENAME_SIZE_VERSION_400A 76u
#endif
#ifndef SHCNE_DRIVEADD
#define SHCNE_DRIVEADD     0x00000100L
#endif
#ifndef SHCNE_DRIVEREMOVED
#define SHCNE_DRIVEREMOVED 0x00000080L
#endif
#ifndef SHCNE_UPDATEITEM
#define SHCNE_UPDATEITEM   0x00002000L
#endif
#ifndef SHCNE_ASSOCCHANGED
#define SHCNE_ASSOCCHANGED 0x08000000L
#endif
#ifndef SHCNF_IDLIST
#define SHCNF_IDLIST       0x0000u
#endif
#ifndef SHCNF_PATHA
#define SHCNF_PATHA        0x0001u
#endif
#ifndef WM_DEVICECHANGE
#define WM_DEVICECHANGE    0x0219u
#endif
#ifndef DBT_DEVNODES_CHANGED
#define DBT_DEVNODES_CHANGED 0x0007u
#endif
#ifndef ERROR_ALREADY_ASSIGNED
#define ERROR_ALREADY_ASSIGNED 85u
#endif
#ifndef ERROR_NOT_CONNECTED
#define ERROR_NOT_CONNECTED 2250u
#endif
#ifndef ERROR_INVALID_DRIVE
#define ERROR_INVALID_DRIVE 15u
#endif

/* IFS_IOCTL_21 structure for \\.\IFSMGR INT 21h 5F03h/5F04h (pure Ring-0 viofs9.vxd!) */
#define IFS_IOCTL_21 100u
typedef struct {
    DWORD dwProvider;
    DWORD dwEax;
    DWORD dwEbx;
    DWORD dwEcx;
    DWORD dwEdx;
    DWORD dwEsi;
    DWORD dwEdi;
    DWORD dwEbp;
    WORD  wError;
    WORD  wPad;
} IFS_INT21_REQ;

typedef char _chk_tray_sysmon_data_sz[(sizeof(tray_sysmon_data_t) == 196) ? 1 : -1];
typedef char _chk_tray_proc_info_sz[(sizeof(tray_proc_info_t) == 128) ? 1 : -1];
typedef char _chk_tray_deb_info_sz[(sizeof(tray_deb_info_t) == 904) ? 1 : -1];
typedef char _chk_tray_deb_prog_sz[(sizeof(tray_deb_progress_t) == 204) ? 1 : -1];
typedef char _chk_tray_deb_req_sz[(sizeof(tray_deb_req_t) == 104) ? 1 : -1];
typedef char _chk_tray_media_hd_sz[(sizeof(tray_media_hdrive_t) == 112) ? 1 : -1];
typedef char _chk_tray_media_vd_sz[(sizeof(tray_media_vdisk_t) == 212) ? 1 : -1];
typedef char _chk_tray_media_nd_sz[(sizeof(tray_media_ndrive_t) == 200) ? 1 : -1];
typedef char _chk_tray_media_st_sz[(sizeof(tray_media_state_t) == 492) ? 1 : -1];
typedef char _chk_tray_media_req_sz[(sizeof(tray_media_req_t) == 492) ? 1 : -1];
typedef char _chk_tray_time_msg_sz[(sizeof(tray_time_msg_t) == 8) ? 1 : -1];
typedef char _chk_tray_power_state_sz[(sizeof(tray_power_state_t) == 4) ? 1 : -1];
typedef char _chk_tray_power_sync_sz[(sizeof(tray_power_sync_t) == 12) ? 1 : -1];
typedef char _chk_tray_fp_req_sz[(sizeof(tray_file_pick_req_t) == 492) ? 1 : -1];
typedef char _chk_tray_fp_cancel_sz[(sizeof(tray_file_pick_cancel_t) == 4) ? 1 : -1];
typedef char _chk_tray_fp_res_sz[(sizeof(tray_file_pick_res_t) == 12) ? 1 : -1];

#ifndef SPI_GETSCREENSAVETIMEOUT
#define SPI_GETSCREENSAVETIMEOUT   0x000E
#endif
#ifndef SPI_SETSCREENSAVETIMEOUT
#define SPI_SETSCREENSAVETIMEOUT   0x000F
#endif
#ifndef SPI_GETSCREENSAVEACTIVE
#define SPI_GETSCREENSAVEACTIVE    0x0010
#endif
#ifndef SPI_GETPOWEROFFTIMEOUT
#define SPI_GETPOWEROFFTIMEOUT     0x0050
#endif
#ifndef SPI_GETPOWEROFFACTIVE
#define SPI_GETPOWEROFFACTIVE      0x0054
#endif
#ifndef SPI_GETSCREENSAVERRUNNING
#define SPI_GETSCREENSAVERRUNNING  0x0072
#endif
#ifndef ES_SYSTEM_REQUIRED
#define ES_SYSTEM_REQUIRED         0x00000001u
#endif
#ifndef ES_DISPLAY_REQUIRED
#define ES_DISPLAY_REQUIRED        0x00000002u
#endif
#ifndef ES_CONTINUOUS
#define ES_CONTINUOUS              0x80000000u
#endif
#ifndef SC_MONITORPOWER
#define SC_MONITORPOWER            0xF170u
#endif

#ifndef TCP_NODELAY
#define TCP_NODELAY 1
#endif
#ifndef SPI_GETWORKAREA
#define SPI_GETWORKAREA 48
#endif
#ifndef SW_SHOWNOACTIVATE
#define SW_SHOWNOACTIVATE 4
#endif
#ifndef DT_END_ELLIPSIS
#define DT_END_ELLIPSIS 0x00008000
#endif

#define WM_TRAY_CB      (WM_APP + 1)
#define WM_APP_NETMSG   (WM_APP + 2)
#define WM_APP_NETDISC    (WM_APP + 3)
#define WM_APP_OPEN_MEDIA (WM_APP + 4)
#define WM_APP_NETCONN    (WM_APP + 5)

#define MAX_TRAY_ICONS  32
#define MAX_TOASTS      4
#define HIST_SAMPLES    60

/* Wi-Fi Picker Control IDs */
#define IDC_WIFI_ETH_LBL    101
#define IDC_WIFI_STA_LBL    102
#define IDC_WIFI_LIST       103
#define IDC_WIFI_PASS       104
#define IDC_WIFI_SHOWPW     105
#define IDC_WIFI_SCAN       106
#define IDC_WIFI_CONNECT    107
#define IDC_WIFI_DISCONN    108
#define IDC_WIFI_FORGET     109
#define IDC_WIFI_POWER      110
#define IDC_WIFI_CLOSE      111
#define IDC_WIFI_STATUS     112

/* Host System Monitor Control IDs */
#define IDC_SM_LIST         201
#define IDC_SM_FOCUS        202
#define IDC_SM_TERM         203
#define IDC_SM_KILL         204
#define IDC_SM_OPEN_TERM    205
#define IDC_SM_REFRESH      206
#define IDC_SM_CLOSE        207
#define IDC_SM_STATUS       208
#define IDC_SM_PIN_OFF      209
#define IDC_SM_PIN_ON       210
#define IDC_SM_NICE0_ON     211
#define IDC_SM_NICE0_OFF    212
#define IDC_SM_GRP_PIN      213
#define IDC_SM_GRP_NICE     214
#define TIMER_SYSMON_POLL     10
#define TIMER_TOAST_EXPIRE    20
#define TIMER_TIME_DEBOUNCE   30
#define TIMER_POWER_KEEPALIVE 31
#define TIMER_POWER_POLL      32
#define TIMER_POWER_DEBOUNCE  33

#define SM_NUM_COLS         8
#define SM_COL_PID          0
#define SM_COL_CPU          1
#define SM_COL_RAM          2
#define SM_COL_NICE         3
#define SM_COL_CPUS         4
#define SM_COL_PORTAL       5
#define SM_COL_NAME         6
#define SM_COL_CMD          7

/* Debian Package Setup Wizard Control IDs (#65) */
#define IDC_DEB_DESC        301
#define IDC_DEB_RAD_INSTALL 302
#define IDC_DEB_RAD_REMOVE  303
#define IDC_DEB_GRP_SM      304
#define IDC_DEB_CHK_SM      305
#define IDC_DEB_LBL_SM      306
#define IDC_DEB_CMB_SM      307
#define IDC_DEB_SM_PREVIEW  308
#define IDC_DEB_GRP_DESK    309
#define IDC_DEB_CHK_DESK    310
#define IDC_DEB_LBL_DESK    311
#define IDC_DEB_OPT_NOTE    312
#define IDC_DEB_PROG_STATUS 313
#define IDC_DEB_PROGRESS    314
#define IDC_DEB_LBL_LOG     315
#define IDC_DEB_LOG         316
#define IDC_DEB_FIN_BODY    317
#define IDC_DEB_CHK_LAUNCH  318
#define IDC_DEB_BACK        319
#define IDC_DEB_NEXT        320
#define IDC_DEB_CANCEL      321
#define IDC_DEB_BTN_REBOOT  322

#define DEB_PAGE_WELCOME    0
#define DEB_PAGE_OPTIONS    1
#define DEB_PAGE_INSTALL    2
#define DEB_PAGE_FINISH     3
#define DEB_CLIENT_W        500
#define DEB_CLIENT_H        356
#define DEB_LOG_MAX_CHARS   24000u

/* Drives & Media Control Panel Control IDs (#71) */
#define IDC_MD_TAB          401
#define IDC_MD_STATUS       402
#define IDC_MD_REFRESH      403
#define IDC_MD_CLOSE        404
/* Tab 0: CD/DVD (D:) */
#define IDC_MD_CD_GRP       410
#define IDC_MD_CD_LBL       411
#define IDC_MD_CD_CUR       412
#define IDC_MD_CD_MOUNT     413
#define IDC_MD_CD_PHYS      414
#define IDC_MD_CD_EJECT     415
#define IDC_MD_CD_OPEN      416
#define IDC_MD_CD_PHYSLBL   417
#define IDC_MD_CD_TIP       418
/* Tab 1: Floppy (A:) */
#define IDC_MD_FLP_GRP      420
#define IDC_MD_FLP_LBL      421
#define IDC_MD_FLP_CUR      422
#define IDC_MD_FLP_RO       423
#define IDC_MD_FLP_MOUNT    424
#define IDC_MD_FLP_EJECT    425
#define IDC_MD_FLP_OPEN     426
#define IDC_MD_FLP_TIP      427
/* Tab 2: Host Drives (Opt-In M:..Z:) */
#define IDC_MD_HD_NOTE      430
#define IDC_MD_HD_LIST      431
#define IDC_MD_HD_RO        432
#define IDC_MD_HD_MOUNT     433
#define IDC_MD_HD_EJECT     434
#define IDC_MD_HD_OPEN      435
#define IDC_MD_HD_REFRESH   436
/* Tab 3: Network Drives (SMB / NFS with Auth) */
#define IDC_MD_ND_LIST      460
#define IDC_MD_ND_EJECT     461
#define IDC_MD_ND_OPEN      462
#define IDC_MD_ND_REFRESH   463
#define IDC_MD_ND_AVAIL     464
#define IDC_MD_ND_GRP       465
#define IDC_MD_ND_LBL_PROTO 466
#define IDC_MD_ND_PROTO     467
#define IDC_MD_ND_LBL_DRV   468
#define IDC_MD_ND_DRV       469
#define IDC_MD_ND_RO        470
#define IDC_MD_ND_LBL_PATH  471
#define IDC_MD_ND_PATH      472
#define IDC_MD_ND_LBL_USER  473
#define IDC_MD_ND_USER      474
#define IDC_MD_ND_LBL_PASS  475
#define IDC_MD_ND_PASS      476
#define IDC_MD_ND_LBL_DOM   477
#define IDC_MD_ND_DOM       478
#define IDC_MD_ND_HINT      479
#define IDC_MD_ND_CONNECT   480
/* Tab 4: Virtual Disks (SCSI 2..7) */
#define IDC_MD_VD_LIST      440
#define IDC_MD_VD_RO        441
#define IDC_MD_VD_ATTACH    442
#define IDC_MD_VD_DETACH    443
#define IDC_MD_VD_REBOOT    444
#define IDC_MD_VD_GRP_NEW   445
#define IDC_MD_VD_LBL_NAME  446
#define IDC_MD_VD_NAME      447
#define IDC_MD_VD_LBL_SIZE  448
#define IDC_MD_VD_SIZE      449
#define IDC_MD_VD_CREATE    450
#define IDC_MD_VD_HINT      451
#define IDC_MD_VD_NOTE      452

#define MEDIA_CLIENT_W      556
#define MEDIA_CLIENT_H      398

/* =========================================================================
 * Zero-CRT Utility Helpers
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

static void u32_to_str(uint32_t v, char *out) {
    char tmp[16];
    int n = 0, i = 0;
    if (v == 0) { out[0] = '0'; out[1] = '\0'; return; }
    while (v > 0 && n < 15) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (n > 0) out[i++] = tmp[--n];
    out[i] = '\0';
}

static void s_cat_u32(char *dst, uint32_t v, size_t cap) {
    char tmp[16];
    u32_to_str(v, tmp);
    s_cat(dst, tmp, cap);
}

static void i32_to_str(int32_t v, char *out) {
    if (v < 0) {
        out[0] = '-';
        u32_to_str((uint32_t)(-v), out + 1);
    } else {
        u32_to_str((uint32_t)v, out);
    }
}

static int s_cmp(const char *a, const char *b) {
    while (*a && *b && *a == *b) { a++; b++; }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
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

static void format_cpu_mask(uint32_t mask, char *out, size_t cap) {
    int c = 0;
    int first = 1;
    out[0] = '\0';
    if (mask == 0u) {
        s_copy(out, "-", cap);
        return;
    }
    while (c < 32) {
        if (mask & (1u << c)) {
            int start = c;
            while (c + 1 < 32 && (mask & (1u << (c + 1)))) c++;
            if (!first) s_cat(out, ",", cap);
            first = 0;
            s_cat_u32(out, (uint32_t)start, cap);
            if (c > start + 1) {
                s_cat(out, "-", cap);
                s_cat_u32(out, (uint32_t)c, cap);
            } else if (c == start + 1) {
                s_cat(out, ",", cap);
                s_cat_u32(out, (uint32_t)c, cap);
            }
        }
        c++;
    }
}

static uint32_t popcount32(uint32_t v) {
    uint32_t n = 0;
    while (v) { n += (v & 1u); v >>= 1; }
    return n;
}

static void s_cat_pad_left(char *dst, const char *src, size_t width, size_t cap) {
    size_t l = s_len(src);
    while (l < width) { s_cat(dst, " ", cap); l++; }
    s_cat(dst, src, cap);
}

static void s_cat_pad_right(char *dst, const char *src, size_t width, size_t cap) {
    size_t l = s_len(src);
    if (l > width) {
        size_t n = s_len(dst), i;
        for (i = 0; i < width && n + i + 1 < cap; i++) dst[n + i] = src[i];
        dst[n + i] = '\0';
    } else {
        s_cat(dst, src, cap);
        while (l < width) { s_cat(dst, " ", cap); l++; }
    }
}

/* =========================================================================
 * Global State
 * ========================================================================= */
typedef struct tray_slot {
    int      used;
    uint32_t id;
    uint8_t  kind;
    HICON    hicon;
    char     tooltip[64];
} tray_slot_t;

typedef struct toast_slot {
    int      used;
    uint32_t nid;
    HWND     hwnd;
    HICON    hicon;
    char     app[48];
    char     title[96];
    char     body[256];
} toast_slot_t;

static HINSTANCE         g_hinst = NULL;
static HWND              g_hwnd = NULL;
static UINT              g_wm_taskbar_created = 0;
static HFONT             g_font_ui = NULL;
static HFONT             g_font_bold = NULL;
static HFONT             g_font_title = NULL;
static HFONT             g_font_mono = NULL;

static CRITICAL_SECTION  g_tx_cs;
static SOCKET            g_sock = INVALID_SOCKET;
static volatile int      g_quit = 0;

static tray_slot_t       g_icons[MAX_TRAY_ICONS];
static toast_slot_t      g_toasts[MAX_TOASTS];

/* Wi-Fi Picker State */
static HWND              g_wifi_hwnd = NULL;
static tray_wifi_state_t g_wifi_state;
static tray_wifi_net_t   g_wifi_nets[24];
static uint8_t           g_wifi_net_cnt = 0;

/* Host System Monitor State */
static HWND               g_sm_hwnd = NULL;
static tray_sysmon_data_t g_sm_data;
static tray_proc_info_t   g_sm_procs[TSYSMON_MAX_PROCS];
static uint16_t           g_sm_proc_cnt = 0;
static uint8_t            g_cpu_hist[HIST_SAMPLES];
static uint8_t            g_gpu_hist[HIST_SAMPLES];
static int                g_hist_count = 0;
static int                g_sm_sort_col = SM_COL_CPU;
static int                g_sm_sort_asc = 0;  /* 0 = descending, 1 = ascending */
static uint32_t           g_sm_sel_pid = 0;
static int                g_sm_refreshing = 0;
static int                g_sm_lv_rows = 0;
static DWORD              g_sm_sched_hold_until = 0;
static char               g_sm_cells[TSYSMON_MAX_PROCS][SM_NUM_COLS][76];

/* Debian Package Setup Wizard State (#65) */
static HWND               g_deb_hwnd = NULL;
static tray_deb_info_t    g_deb_info;
static char               g_deb_folders[TDEB_MAX_SM_FOLDERS][TDEB_FOLDER_LEN];
static uint8_t            g_deb_folder_cnt = 0;
static HICON              g_deb_icon = NULL;
static int                g_deb_icon_owned = 0;
static int                g_deb_page = DEB_PAGE_WELCOME;
static int                g_deb_running = 0;
static int                g_deb_confirming = 0;
static int                g_menu_open = 0;
static int                g_deb_done_ok = 0;
static int                g_deb_is_remove = 0;
static int                g_deb_can_launch = 0;
static int                g_deb_needs_reboot = 0;
static int                g_deb_rebooting = 0;
static int                g_deb_want_desktop = 1;
static int                g_deb_want_startmenu = 1;
static char               g_deb_chosen_folder[TDEB_FOLDER_LEN];
static char               g_deb_launch_slug[32];
static char               g_deb_launch_name[64];
static char               g_deb_last_status[96];
static uint32_t           g_deb_log_chars = 0;

/* =========================================================================
 * Socket TX/RX Helpers
 * ========================================================================= */
static int send_all(SOCKET s, const void *buf, uint32_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t sent = 0;
    while (sent < len) {
        int r = send(s, (const char *)(p + sent), (int)(len - sent), 0);
        if (r <= 0) return 0;
        sent += (uint32_t)r;
    }
    return 1;
}

static int recv_all(SOCKET s, void *buf, uint32_t len) {
    uint8_t *p = (uint8_t *)buf;
    uint32_t got = 0;
    while (got < len) {
        int r = recv(s, (char *)(p + got), (int)(len - got), 0);
        if (r <= 0) return 0;
        got += (uint32_t)r;
    }
    return 1;
}

static int send_host_msg(uint16_t type, const void *payload, uint32_t len) {
    tray_hdr_t h;
    int ok = 0;
    h.magic = TRAY_MAGIC;
    h.type  = type;
    h.flags = 0;
    h.len   = len;
    EnterCriticalSection(&g_tx_cs);
    if (g_sock != INVALID_SOCKET) {
        if (send_all(g_sock, &h, sizeof(h)) &&
            (len == 0u || send_all(g_sock, payload, len))) {
            ok = 1;
        } else {
            closesocket(g_sock);
            g_sock = INVALID_SOCKET;
        }
    }
    LeaveCriticalSection(&g_tx_cs);
    return ok;
}

/* =========================================================================
 * Crisp Win98 HICON Builder from Top-Down BGRA Pixels (16x16 or 32x32)
 * ========================================================================= */
static HICON create_hicon_from_bgra(const uint8_t *bgra, int sz) {
    BITMAPINFO bi;
    void *bits = NULL;
    HDC hdc;
    HBITMAP hbm_color, hbm_mask;
    uint8_t mask_buf[32 * 4]; /* max 32x32 1bpp = 128 bytes */
    int mask_stride = ((sz + 15) / 16) * 2; /* WORD-aligned per CreateBitmap */
    int x, y;
    ICONINFO ii;
    HICON hi;

    if (sz != 16 && sz != 32) return NULL;
    m_zero(&bi, sizeof(bi));
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = sz;
    bi.bmiHeader.biHeight      = sz; /* bottom-up DIB for Win98 GDI */
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    hdc = GetDC(NULL);
    hbm_color = CreateDIBSection(hdc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, hdc);
    if (!hbm_color || !bits) return NULL;

    m_zero(mask_buf, sizeof(mask_buf));
    for (y = 0; y < sz; y++) {
        uint8_t *dst_row = (uint8_t *)bits + (sz - 1 - y) * sz * 4;
        const uint8_t *src_row = bgra + y * sz * 4;
        for (x = 0; x < sz; x++) {
            uint8_t b = src_row[x * 4 + 0];
            uint8_t g = src_row[x * 4 + 1];
            uint8_t r = src_row[x * 4 + 2];
            uint8_t a = src_row[x * 4 + 3];
            if (a < 96u) {
                mask_buf[y * mask_stride + (x >> 3)] |= (uint8_t)(0x80u >> (x & 7));
                dst_row[x * 4 + 0] = 0;
                dst_row[x * 4 + 1] = 0;
                dst_row[x * 4 + 2] = 0;
                dst_row[x * 4 + 3] = 0;
            } else {
                dst_row[x * 4 + 0] = b;
                dst_row[x * 4 + 1] = g;
                dst_row[x * 4 + 2] = r;
                dst_row[x * 4 + 3] = 255;
            }
        }
    }

    hbm_mask = CreateBitmap(sz, sz, 1, 1, mask_buf);
    if (!hbm_mask) {
        DeleteObject(hbm_color);
        return NULL;
    }

    m_zero(&ii, sizeof(ii));
    ii.fIcon    = TRUE;
    ii.hbmMask  = hbm_mask;
    ii.hbmColor = hbm_color;
    hi = CreateIconIndirect(&ii);

    DeleteObject(hbm_color);
    DeleteObject(hbm_mask);
    return hi;
}

/* =========================================================================
 * System Tray Icon Management (#27)
 * ========================================================================= */
static void tray_apply_slot(tray_slot_t *sl, DWORD msg) {
    NOTIFYICONDATAA nid;
    m_zero(&nid, sizeof(nid));
    nid.cbSize           = sizeof(nid);
    nid.hWnd             = g_hwnd;
    nid.uID              = sl->id;
    nid.uFlags           = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY_CB;
    nid.hIcon            = sl->hicon;
    s_copy(nid.szTip, sl->tooltip, sizeof(nid.szTip));
    Shell_NotifyIconA(msg, &nid);
}

static void tray_handle_icon_set(const uint8_t *buf, uint32_t len) {
    const tray_icon_set_t *req = (const tray_icon_set_t *)buf;
    tray_slot_t *sl = NULL;
    int i, is_new = 0;
    HICON new_icon = NULL;

    if (len < sizeof(*req)) return;
    if (req->has_pixels && len >= sizeof(*req) + 1024u) {
        new_icon = create_hicon_from_bgra(buf + sizeof(*req), 16);
    }
    if (!new_icon) new_icon = LoadIconA(NULL, IDI_APPLICATION);

    for (i = 0; i < MAX_TRAY_ICONS; i++) {
        if (g_icons[i].used && g_icons[i].id == req->id) { sl = &g_icons[i]; break; }
    }
    if (!sl) {
        for (i = 0; i < MAX_TRAY_ICONS; i++) {
            if (!g_icons[i].used) { sl = &g_icons[i]; is_new = 1; break; }
        }
    }
    if (!sl) {
        if (new_icon) DestroyIcon(new_icon);
        return;
    }

    if (sl->hicon) DestroyIcon(sl->hicon);
    sl->used  = 1;
    sl->id    = req->id;
    sl->kind  = req->kind;
    sl->hicon = new_icon;
    s_copy(sl->tooltip, req->tooltip, sizeof(sl->tooltip));

    if (is_new) {
        tray_apply_slot(sl, NIM_ADD);
    } else {
        NOTIFYICONDATAA nid;
        m_zero(&nid, sizeof(nid));
        nid.cbSize           = sizeof(nid);
        nid.hWnd             = g_hwnd;
        nid.uID              = sl->id;
        nid.uFlags           = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        nid.uCallbackMessage = WM_TRAY_CB;
        nid.hIcon            = sl->hicon;
        s_copy(nid.szTip, sl->tooltip, sizeof(nid.szTip));
        if (!Shell_NotifyIconA(NIM_MODIFY, &nid)) {
            Shell_NotifyIconA(NIM_ADD, &nid);
        }
    }
}

static void tray_handle_icon_del(uint32_t id) {
    int i;
    for (i = 0; i < MAX_TRAY_ICONS; i++) {
        if (g_icons[i].used && g_icons[i].id == id) {
            NOTIFYICONDATAA nid;
            m_zero(&nid, sizeof(nid));
            nid.cbSize = sizeof(nid);
            nid.hWnd   = g_hwnd;
            nid.uID    = id;
            Shell_NotifyIconA(NIM_DELETE, &nid);
            if (g_icons[i].hicon) DestroyIcon(g_icons[i].hicon);
            m_zero(&g_icons[i], sizeof(g_icons[i]));
            break;
        }
    }
}

static void tray_readd_all(void) {
    int i;
    for (i = 0; i < MAX_TRAY_ICONS; i++) {
        if (g_icons[i].used) tray_apply_slot(&g_icons[i], NIM_ADD);
    }
}

static void tray_remove_all(void) {
    int i;
    for (i = 0; i < MAX_TRAY_ICONS; i++) {
        if (g_icons[i].used) tray_handle_icon_del(g_icons[i].id);
    }
}

/* Escape single '&' -> '&&' so Win32 AppendMenuA renders literal '&' instead of '_' */
static void copy_menu_escaped(char *dst, const char *src, size_t cap) {
    size_t i = 0, o = 0;
    if (!cap) return;
    while (src && src[i] && o + 1u < cap) {
        if (src[i] == '&') {
            if (o + 2u >= cap) break;
            dst[o++] = '&';
            dst[o++] = '&';
        } else {
            dst[o++] = src[i];
        }
        i++;
    }
    dst[o] = '\0';
}

/* Recursive popup menu builder (handles submenus & separators cleanly, depth-capped!) */
static HMENU build_menu_level(const tray_menu_item_t *items, uint16_t count, uint32_t parent_id, int depth) {
    HMENU hm;
    uint16_t i;
    if (depth > 8) return NULL;
    hm = CreatePopupMenu();
    if (!hm) return NULL;
    for (i = 0; i < count; i++) {
        char lbl[128];
        if (items[i].parent_id != parent_id) continue;
        if (items[i].flags & TMENU_SEP) {
            AppendMenuA(hm, MF_SEPARATOR, 0, NULL);
        } else if (items[i].flags & TMENU_SUBMENU) {
            HMENU sub;
            UINT fl;
            if (items[i].item_id == parent_id) continue;
            sub = build_menu_level(items, count, items[i].item_id, depth + 1);
            if (!sub) continue;
            copy_menu_escaped(lbl, items[i].label, sizeof(lbl));
            fl = MF_STRING | MF_POPUP;
            if (items[i].flags & TMENU_DISABLED) fl |= MF_GRAYED;
            if (!AppendMenuA(hm, fl, (UINT_PTR)sub, lbl)) {
                DestroyMenu(sub);
            }
        } else {
            UINT fl = MF_STRING;
            copy_menu_escaped(lbl, items[i].label, sizeof(lbl));
            if (items[i].flags & TMENU_DISABLED) fl |= MF_GRAYED;
            if (items[i].flags & TMENU_CHECKED)  fl |= MF_CHECKED;
            AppendMenuA(hm, fl, (UINT_PTR)items[i].item_id, lbl);
        }
    }
    return hm;
}

static void tray_handle_menu_show(const uint8_t *buf, uint32_t len) {
    const tray_menu_show_t *req = (const tray_menu_show_t *)buf;
    const tray_menu_item_t *items;
    HMENU hm;
    POINT pt;
    UINT sel;

    if (g_menu_open) return;
    if (len < sizeof(*req)) return;
    if (len < sizeof(*req) + (uint32_t)req->count * sizeof(tray_menu_item_t)) return;
    items = (const tray_menu_item_t *)(buf + sizeof(*req));

    hm = build_menu_level(items, req->count, 0, 0);
    if (!hm) return;

    pt.x = req->x;
    pt.y = req->y;
    if (pt.x == 0 && pt.y == 0) GetCursorPos(&pt);

    g_menu_open = 1;
    SetForegroundWindow(g_hwnd);
    sel = (UINT)TrackPopupMenu(hm, TPM_RIGHTALIGN | TPM_BOTTOMALIGN | TPM_RETURNCMD | TPM_RIGHTBUTTON,
                               pt.x, pt.y, 0, g_hwnd, NULL);
    PostMessageA(g_hwnd, WM_NULL, 0, 0);
    DestroyMenu(hm);
    g_menu_open = 0;

    if (sel != 0) {
        tray_menu_select_t resp;
        resp.icon_id = req->icon_id;
        resp.item_id = (uint32_t)sel;
        send_host_msg(TMSG_MENU_SELECT, &resp, sizeof(resp));
    }
}

/* =========================================================================
 * Classic Win98 Notification Toasts (#29)
 * ========================================================================= */
#define TOAST_W 316
#define TOAST_H 88

static void toast_reposition_all(void) {
    RECT wa;
    int i, slot_idx = 0;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0);
    for (i = 0; i < MAX_TOASTS; i++) {
        if (g_toasts[i].used && g_toasts[i].hwnd) {
            int x = wa.right - TOAST_W - 8;
            int y = wa.bottom - (slot_idx + 1) * (TOAST_H + 6) - 2;
            SetWindowPos(g_toasts[i].hwnd, HWND_TOPMOST, x, y, TOAST_W, TOAST_H,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW);
            slot_idx++;
        }
    }
}

static void toast_close_slot(int idx, int send_action, uint8_t action) {
    if (idx < 0 || idx >= MAX_TOASTS || !g_toasts[idx].used) return;
    if (send_action) {
        tray_notify_click_t ck;
        ck.nid    = g_toasts[idx].nid;
        ck.action = action;
        m_zero(ck.pad, sizeof(ck.pad));
        send_host_msg(TMSG_NOTIFY_CLICK, &ck, sizeof(ck));
    }
    if (g_toasts[idx].hwnd) {
        KillTimer(g_toasts[idx].hwnd, TIMER_TOAST_EXPIRE);
        DestroyWindow(g_toasts[idx].hwnd);
    }
    if (g_toasts[idx].hicon) DestroyIcon(g_toasts[idx].hicon);
    m_zero(&g_toasts[idx], sizeof(g_toasts[idx]));
    toast_reposition_all();
}

static LRESULT CALLBACK toast_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    int idx = (int)GetWindowLongA(hwnd, GWL_USERDATA);

    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc, cap, cls_r, tr, br;
            HBRUSH hbr_face, hbr_cap;
            HFONT oldf;

            GetClientRect(hwnd, &rc);
            hbr_face = GetSysColorBrush(COLOR_3DFACE);
            FillRect(hdc, &rc, hbr_face);
            DrawEdge(hdc, &rc, EDGE_RAISED, BF_RECT);

            /* Classic Win98 navy-blue mini titlebar */
            cap.left = 3; cap.top = 3; cap.right = rc.right - 3; cap.bottom = 22;
            hbr_cap = GetSysColorBrush(COLOR_ACTIVECAPTION);
            FillRect(hdc, &cap, hbr_cap);

            SetBkMode(hdc, TRANSPARENT);
            if (idx >= 0 && idx < MAX_TOASTS && g_toasts[idx].used) {
                RECT ct = cap;
                ct.left += 5; ct.right -= 20;
                oldf = (HFONT)SelectObject(hdc, g_font_bold);
                SetTextColor(hdc, GetSysColor(COLOR_CAPTIONTEXT));
                DrawTextA(hdc, g_toasts[idx].app, -1, &ct,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

                /* Classic 3D raised [x] close button */
                cls_r.left = cap.right - 16; cls_r.top = cap.top + 2;
                cls_r.right = cap.right - 2; cls_r.bottom = cap.bottom - 2;
                FillRect(hdc, &cls_r, hbr_face);
                DrawEdge(hdc, &cls_r, EDGE_RAISED, BF_RECT);
                SetTextColor(hdc, RGB(0, 0, 0));
                DrawTextA(hdc, "x", 1, &cls_r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

                /* 32x32 notification icon */
                if (g_toasts[idx].hicon) {
                    DrawIconEx(hdc, 10, 34, g_toasts[idx].hicon, 32, 32, 0, NULL, DI_NORMAL);
                }

                /* Bold summary + wrapped body */
                tr.left = 52; tr.top = 28; tr.right = rc.right - 10; tr.bottom = 45;
                SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
                DrawTextA(hdc, g_toasts[idx].title, -1, &tr,
                          DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);

                SelectObject(hdc, g_font_ui);
                br.left = 52; br.top = 46; br.right = rc.right - 10; br.bottom = rc.bottom - 6;
                DrawTextA(hdc, g_toasts[idx].body, -1, &br,
                          DT_LEFT | DT_TOP | DT_WORDBREAK | DT_END_ELLIPSIS);
                SelectObject(hdc, oldf);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_LBUTTONUP: {
            int x = (int)(short)LOWORD(lp);
            int y = (int)(short)HIWORD(lp);
            RECT rc;
            GetClientRect(hwnd, &rc);
            if (x >= rc.right - 22 && y <= 24) {
                toast_close_slot(idx, 1, 1); /* Dismiss */
            } else {
                toast_close_slot(idx, 1, 0); /* Click body -> focus source app */
            }
            return 0;
        }

        case WM_TIMER:
            if (wp == TIMER_TOAST_EXPIRE) {
                toast_close_slot(idx, 1, 1);
            }
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static void handle_notify_msg(const uint8_t *buf, uint32_t len) {
    const tray_notify_t *req = (const tray_notify_t *)buf;
    int i, slot = -1;
    HICON hi = NULL;

    if (len < sizeof(*req)) return;
    if (req->has_icon && len >= sizeof(*req) + 4096u) {
        hi = create_hicon_from_bgra(buf + sizeof(*req), 32);
    }
    if (!hi) hi = LoadIconA(NULL, IDI_INFORMATION);

    /* Replace matching nid or pick free slot (or evict oldest slot 0) */
    for (i = 0; i < MAX_TOASTS; i++) {
        if (g_toasts[i].used && g_toasts[i].nid == req->nid) {
            toast_close_slot(i, 0, 0);
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        for (i = 0; i < MAX_TOASTS; i++) {
            if (!g_toasts[i].used) { slot = i; break; }
        }
    }
    if (slot < 0) {
        toast_close_slot(0, 0, 0);
        slot = 0;
    }

    g_toasts[slot].used  = 1;
    g_toasts[slot].nid   = req->nid;
    g_toasts[slot].hicon = hi;
    s_copy(g_toasts[slot].app,   req->app,   sizeof(g_toasts[slot].app));
    s_copy(g_toasts[slot].title, req->title, sizeof(g_toasts[slot].title));
    s_copy(g_toasts[slot].body,  req->body,  sizeof(g_toasts[slot].body));

    g_toasts[slot].hwnd = CreateWindowExA(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        "Win98PortalToastWnd", "",
        WS_POPUP,
        0, 0, TOAST_W, TOAST_H,
        NULL, NULL, g_hinst, NULL
    );
    if (g_toasts[slot].hwnd) {
        SetWindowLongA(g_toasts[slot].hwnd, GWL_USERDATA, (LONG)slot);
        SetTimer(g_toasts[slot].hwnd, TIMER_TOAST_EXPIRE,
                 req->timeout_ms ? req->timeout_ms : 5500u, NULL);
        toast_reposition_all();
        InvalidateRect(g_toasts[slot].hwnd, NULL, TRUE);
    }
}

/* =========================================================================
 * Native Win98 Network & Wi-Fi Picker Dialog (#27)
 * ========================================================================= */
static void wifi_refresh_ui(void) {
    char line[160], num[16];
    HWND hl;
    int i, prev_sel;

    if (!g_wifi_hwnd || !IsWindow(g_wifi_hwnd)) return;

    /* Ethernet summary */
    s_copy(line, "Ethernet: ", sizeof(line));
    if (g_wifi_state.eth_up && g_wifi_state.eth_ip[0]) {
        s_cat(line, "Connected (", sizeof(line));
        s_cat(line, g_wifi_state.eth_iface, sizeof(line));
        s_cat(line, ")  IP: ", sizeof(line));
        s_cat(line, g_wifi_state.eth_ip, sizeof(line));
    } else if (g_wifi_state.eth_iface[0]) {
        s_cat(line, "Disconnected (", sizeof(line));
        s_cat(line, g_wifi_state.eth_iface, sizeof(line));
        s_cat(line, ")", sizeof(line));
    } else {
        s_cat(line, "None detected", sizeof(line));
    }
    SetDlgItemTextA(g_wifi_hwnd, IDC_WIFI_ETH_LBL, line);

    /* Wi-Fi summary */
    s_copy(line, "Wi-Fi:    ", sizeof(line));
    if (!g_wifi_state.wifi_present) {
        s_cat(line, "No wireless adapter detected", sizeof(line));
    } else if (!g_wifi_state.wifi_powered) {
        s_cat(line, "Radio Off (", sizeof(line));
        s_cat(line, g_wifi_state.wifi_iface, sizeof(line));
        s_cat(line, ")", sizeof(line));
    } else if (g_wifi_state.wifi_connected) {
        s_cat(line, "Connected to \"", sizeof(line));
        s_cat(line, g_wifi_state.wifi_ssid, sizeof(line));
        s_cat(line, "\"", sizeof(line));
        if (g_wifi_state.wifi_ip[0]) {
            s_cat(line, "  IP: ", sizeof(line));
            s_cat(line, g_wifi_state.wifi_ip, sizeof(line));
        }
    } else {
        s_cat(line, "Disconnected (", sizeof(line));
        s_cat(line, g_wifi_state.wifi_iface, sizeof(line));
        s_cat(line, ", Ready)", sizeof(line));
    }
    SetDlgItemTextA(g_wifi_hwnd, IDC_WIFI_STA_LBL, line);
    SetDlgItemTextA(g_wifi_hwnd, IDC_WIFI_POWER, g_wifi_state.wifi_powered ? "Radio Off" : "Radio On");
    if (g_wifi_state.status_text[0]) {
        SetDlgItemTextA(g_wifi_hwnd, IDC_WIFI_STATUS, g_wifi_state.status_text);
    }

    hl = GetDlgItem(g_wifi_hwnd, IDC_WIFI_LIST);
    prev_sel = (int)SendMessageA(hl, LB_GETCURSEL, 0, 0);
    SendMessageA(hl, WM_SETREDRAW, FALSE, 0);
    SendMessageA(hl, LB_RESETCONTENT, 0, 0);
    for (i = 0; i < (int)g_wifi_net_cnt; i++) {
        const tray_wifi_net_t *n = &g_wifi_nets[i];
        const char *bars = (n->signal >= 80) ? "[||||]" :
                           (n->signal >= 60) ? "[||| ]" :
                           (n->signal >= 40) ? "[||  ]" : "[|   ]";
        line[0] = '\0';
        s_cat(line, n->connected ? "[*] " : (n->known ? "[+] " : "    "), sizeof(line));
        s_cat_pad_right(line, n->ssid, 24, sizeof(line));
        s_cat(line, " ", sizeof(line));
        s_cat_pad_right(line, n->security, 10, sizeof(line));
        s_cat(line, " ", sizeof(line));
        s_cat(line, bars, sizeof(line));
        s_cat(line, " ", sizeof(line));
        u32_to_str(n->signal, num);
        s_cat_pad_left(line, num, 3, sizeof(line));
        s_cat(line, "%", sizeof(line));
        SendMessageA(hl, LB_ADDSTRING, 0, (LPARAM)line);
    }
    if (g_wifi_net_cnt == 0) {
        SendMessageA(hl, LB_ADDSTRING, 0, (LPARAM)"(Click 'Scan' to search for Wi-Fi networks)");
    } else if (prev_sel >= 0 && prev_sel < (int)g_wifi_net_cnt) {
        SendMessageA(hl, LB_SETCURSEL, (WPARAM)prev_sel, 0);
    } else {
        SendMessageA(hl, LB_SETCURSEL, 0, 0);
    }
    SendMessageA(hl, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(hl, NULL, TRUE);
}

static void wifi_send_req(uint8_t op) {
    tray_wifi_req_t req;
    int sel;
    m_zero(&req, sizeof(req));
    req.op = op;
    if (g_wifi_hwnd) {
        sel = (int)SendDlgItemMessageA(g_wifi_hwnd, IDC_WIFI_LIST, LB_GETCURSEL, 0, 0);
        if (sel >= 0 && sel < (int)g_wifi_net_cnt) {
            s_copy(req.ssid, g_wifi_nets[sel].ssid, sizeof(req.ssid));
        }
        GetDlgItemTextA(g_wifi_hwnd, IDC_WIFI_PASS, req.passphrase, sizeof(req.passphrase));
        if (op == TWIFI_SCAN) SetDlgItemTextA(g_wifi_hwnd, IDC_WIFI_STATUS, "Scanning Wi-Fi networks...");
        else if (op == TWIFI_CONNECT) SetDlgItemTextA(g_wifi_hwnd, IDC_WIFI_STATUS, "Connecting...");
    }
    send_host_msg(TMSG_WIFI_REQ, &req, sizeof(req));
}

static LRESULT CALLBACK wifi_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_COMMAND: {
            WORD id = LOWORD(wp);
            if (id == IDC_WIFI_SCAN)        { wifi_send_req(TWIFI_SCAN); return 0; }
            if (id == IDC_WIFI_CONNECT)     { wifi_send_req(TWIFI_CONNECT); return 0; }
            if (id == IDC_WIFI_DISCONN)     { wifi_send_req(TWIFI_DISCONNECT); return 0; }
            if (id == IDC_WIFI_FORGET)      { wifi_send_req(TWIFI_FORGET); return 0; }
            if (id == IDC_WIFI_POWER)       { wifi_send_req(TWIFI_TOGGLE_POWER); return 0; }
            if (id == IDC_WIFI_CLOSE)       { ShowWindow(hwnd, SW_HIDE); return 0; }
            if (id == IDC_WIFI_SHOWPW) {
                LRESULT chk = SendDlgItemMessageA(hwnd, IDC_WIFI_SHOWPW, BM_GETCHECK, 0, 0);
                SendDlgItemMessageA(hwnd, IDC_WIFI_PASS, EM_SETPASSWORDCHAR, chk ? 0 : '*', 0);
                InvalidateRect(GetDlgItem(hwnd, IDC_WIFI_PASS), NULL, TRUE);
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            ShowWindow(hwnd, SW_HIDE);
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

static void show_wifi_dialog(void) {
    if (!g_wifi_hwnd) {
        int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
        int dw = 468, dh = 390;
        g_wifi_hwnd = CreateWindowExA(
            0, "Win98PortalWifiDlg", "Host Network & Wi-Fi Picker",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
            (sw - dw) / 2, (sh - dh) / 2, dw, dh,
            NULL, NULL, g_hinst, NULL
        );
        if (!g_wifi_hwnd) return;

        add_ctrl(g_wifi_hwnd, 0, "BUTTON", "Host Network Status", BS_GROUPBOX, 10, 8, 442, 62, 0, g_font_ui);
        add_ctrl(g_wifi_hwnd, 0, "STATIC", "Ethernet: checking...", SS_LEFT, 20, 26, 422, 16, IDC_WIFI_ETH_LBL, g_font_ui);
        add_ctrl(g_wifi_hwnd, 0, "STATIC", "Wi-Fi: checking...",    SS_LEFT, 20, 45, 422, 16, IDC_WIFI_STA_LBL, g_font_ui);

        add_ctrl(g_wifi_hwnd, 0, "BUTTON", "Available Wi-Fi Networks  ([*] Connected  [+] Saved)", BS_GROUPBOX, 10, 76, 442, 178, 0, g_font_ui);
        add_ctrl(g_wifi_hwnd, WS_EX_CLIENTEDGE, "LISTBOX", "", LBS_NOTIFY | WS_VSCROLL | WS_TABSTOP, 20, 96, 422, 148, IDC_WIFI_LIST, g_font_mono);

        add_ctrl(g_wifi_hwnd, 0, "STATIC", "Passphrase:", SS_LEFT, 12, 265, 68, 16, 0, g_font_ui);
        add_ctrl(g_wifi_hwnd, WS_EX_CLIENTEDGE, "EDIT", "", ES_AUTOHSCROLL | ES_PASSWORD | WS_TABSTOP, 82, 262, 304, 21, IDC_WIFI_PASS, g_font_ui);
        add_ctrl(g_wifi_hwnd, 0, "BUTTON", "Show", BS_AUTOCHECKBOX | WS_TABSTOP, 394, 264, 56, 18, IDC_WIFI_SHOWPW, g_font_ui);

        add_ctrl(g_wifi_hwnd, 0, "BUTTON", "Scan",       BS_PUSHBUTTON | WS_TABSTOP, 10,  294, 68, 25, IDC_WIFI_SCAN, g_font_ui);
        add_ctrl(g_wifi_hwnd, 0, "BUTTON", "Connect",    BS_DEFPUSHBUTTON | WS_TABSTOP, 84, 294, 76, 25, IDC_WIFI_CONNECT, g_font_bold);
        add_ctrl(g_wifi_hwnd, 0, "BUTTON", "Disconnect", BS_PUSHBUTTON | WS_TABSTOP, 166, 294, 80, 25, IDC_WIFI_DISCONN, g_font_ui);
        add_ctrl(g_wifi_hwnd, 0, "BUTTON", "Forget",     BS_PUSHBUTTON | WS_TABSTOP, 252, 294, 62, 25, IDC_WIFI_FORGET, g_font_ui);
        add_ctrl(g_wifi_hwnd, 0, "BUTTON", "Radio Off",  BS_PUSHBUTTON | WS_TABSTOP, 320, 294, 68, 25, IDC_WIFI_POWER, g_font_ui);
        add_ctrl(g_wifi_hwnd, 0, "BUTTON", "Close",      BS_PUSHBUTTON | WS_TABSTOP, 394, 294, 58, 25, IDC_WIFI_CLOSE, g_font_ui);

        add_ctrl(g_wifi_hwnd, 0, "STATIC", "Ready", SS_SUNKEN | SS_LEFT, 10, 330, 442, 20, IDC_WIFI_STATUS, g_font_ui);
    }
    wifi_refresh_ui();
    ShowWindow(g_wifi_hwnd, SW_SHOW);
    SetForegroundWindow(g_wifi_hwnd);
}

/* =========================================================================
 * Native Win98 Host System Monitor & Process Manager Dialog (#32)
 * ========================================================================= */
static void draw_meter_bar(HDC hdc, int x, int y, int w, int h, int pct, COLORREF col) {
    RECT r = { x, y, x + w, y + h };
    RECT f;
    HBRUSH hbr_bg = CreateSolidBrush(RGB(24, 28, 32));
    HBRUSH hbr_fg = CreateSolidBrush(col);
    FillRect(hdc, &r, hbr_bg);
    DrawEdge(hdc, &r, EDGE_SUNKEN, BF_RECT);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    f.left   = x + 2;
    f.top    = y + 2;
    f.right  = x + 2 + ((w - 4) * pct) / 100;
    f.bottom = y + h - 2;
    if (f.right > f.left) FillRect(hdc, &f, hbr_fg);
    DeleteObject(hbr_bg);
    DeleteObject(hbr_fg);
}

static void sysmon_paint_telemetry(HDC hdc) {
    RECT gr = { 12, 12, 272, 166 };
    HBRUSH hbr_blk = CreateSolidBrush(RGB(0, 0, 0));
    HPEN pen_grid  = CreatePen(PS_SOLID, 1, RGB(0, 72, 0));
    HPEN pen_cpu   = CreatePen(PS_SOLID, 1, RGB(0, 255, 0));
    HPEN pen_gpu   = CreatePen(PS_SOLID, 1, RGB(0, 216, 255));
    HPEN oldp;
    HFONT oldf;
    int gx, gy, i, gw, gh;
    char line[128], num[16];
    int ram_pct = (g_sm_data.ram_total_mb > 0) ? (int)((g_sm_data.ram_used_mb * 100u) / g_sm_data.ram_total_mb) : 0;
    int vram_pct = (g_sm_data.vram_total_mb > 0) ? (int)((g_sm_data.vram_used_mb * 100u) / g_sm_data.vram_total_mb) : 0;

    /* 1) Classic Win98 green oscilloscope graph */
    FillRect(hdc, &gr, hbr_blk);
    DrawEdge(hdc, &gr, EDGE_SUNKEN, BF_RECT);
    gw = (gr.right - gr.left) - 4;
    gh = (gr.bottom - gr.top) - 4;
    oldp = (HPEN)SelectObject(hdc, pen_grid);
    for (gy = gr.top + 16; gy < gr.bottom - 2; gy += 16) {
        MoveToEx(hdc, gr.left + 2, gy, NULL);
        LineTo(hdc, gr.right - 2, gy);
    }
    for (gx = gr.left + 20; gx < gr.right - 2; gx += 20) {
        MoveToEx(hdc, gx, gr.top + 2, NULL);
        LineTo(hdc, gx, gr.bottom - 2);
    }
    if (g_hist_count >= 2) {
        /* GPU trace (cyan) */
        SelectObject(hdc, pen_gpu);
        for (i = 0; i < g_hist_count; i++) {
            int px = gr.left + 2 + (i * gw) / (HIST_SAMPLES - 1);
            int py = gr.bottom - 3 - ((int)g_gpu_hist[i] * (gh - 2)) / 100;
            if (i == 0) MoveToEx(hdc, px, py, NULL);
            else LineTo(hdc, px, py);
        }
        /* CPU trace (lime green) */
        SelectObject(hdc, pen_cpu);
        for (i = 0; i < g_hist_count; i++) {
            int px = gr.left + 2 + (i * gw) / (HIST_SAMPLES - 1);
            int py = gr.bottom - 3 - ((int)g_cpu_hist[i] * (gh - 2)) / 100;
            if (i == 0) MoveToEx(hdc, px, py, NULL);
            else LineTo(hdc, px, py);
        }
    }
    SelectObject(hdc, oldp);
    DeleteObject(hbr_blk);
    DeleteObject(pen_grid);
    DeleteObject(pen_cpu);
    DeleteObject(pen_gpu);

    SetBkMode(hdc, TRANSPARENT);
    oldf = (HFONT)SelectObject(hdc, g_font_ui);
    SetTextColor(hdc, RGB(0, 255, 0));
    TextOutA(hdc, gr.left + 6, gr.top + 4, "CPU", 3);
    SetTextColor(hdc, RGB(0, 216, 255));
    TextOutA(hdc, gr.left + 34, gr.top + 4, "GPU", 3);

    /* 2) Right-side telemetry meters */
    SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
    /* CPU */
    s_copy(line, "CPU: ", sizeof(line));
    u32_to_str(g_sm_data.cpu_pct_x10 / 10u, num); s_cat(line, num, sizeof(line));
    s_cat(line, ".", sizeof(line));
    u32_to_str(g_sm_data.cpu_pct_x10 % 10u, num); s_cat(line, num, sizeof(line));
    s_cat(line, "%  (", sizeof(line));
    s_cat(line, g_sm_data.cpu_model[0] ? g_sm_data.cpu_model : "Host CPU", sizeof(line));
    s_cat(line, ")", sizeof(line));
    {
        RECT tr = { 284, 12, 622, 27 };
        DrawTextA(hdc, line, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    draw_meter_bar(hdc, 284, 28, 338, 14, (int)(g_sm_data.cpu_pct_x10 / 10u), RGB(0, 200, 48));

    /* RAM */
    s_copy(line, "Host RAM: ", sizeof(line));
    s_cat_u32(line, g_sm_data.ram_used_mb, sizeof(line));
    s_cat(line, " / ", sizeof(line));
    s_cat_u32(line, g_sm_data.ram_total_mb, sizeof(line));
    s_cat(line, " MB (", sizeof(line));
    s_cat_u32(line, (uint32_t)ram_pct, sizeof(line));
    s_cat(line, "%)", sizeof(line));
    {
        RECT tr = { 284, 48, 622, 63 };
        DrawTextA(hdc, line, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    draw_meter_bar(hdc, 284, 64, 338, 14, ram_pct, RGB(40, 140, 255));

    /* GPU */
    s_copy(line, "GPU: ", sizeof(line));
    s_cat_u32(line, g_sm_data.gpu_pct, sizeof(line));
    s_cat(line, "%  ", sizeof(line));
    s_cat_u32(line, g_sm_data.gpu_temp_c, sizeof(line));
    s_cat(line, "C  ", sizeof(line));
    s_cat_u32(line, g_sm_data.gpu_power_w, sizeof(line));
    s_cat(line, "W  ", sizeof(line));
    s_cat(line, g_sm_data.gpu_model, sizeof(line));
    {
        RECT tr = { 284, 84, 622, 99 };
        DrawTextA(hdc, line, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    draw_meter_bar(hdc, 284, 100, 338, 14, (int)g_sm_data.gpu_pct, RGB(0, 195, 220));

    /* VRAM */
    s_copy(line, "GPU VRAM: ", sizeof(line));
    s_cat_u32(line, g_sm_data.vram_used_mb, sizeof(line));
    s_cat(line, " / ", sizeof(line));
    s_cat_u32(line, g_sm_data.vram_total_mb, sizeof(line));
    s_cat(line, " MB (", sizeof(line));
    s_cat_u32(line, (uint32_t)vram_pct, sizeof(line));
    s_cat(line, "%)", sizeof(line));
    {
        RECT tr = { 284, 120, 622, 135 };
        DrawTextA(hdc, line, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    draw_meter_bar(hdc, 284, 136, 338, 14, vram_pct, RGB(150, 80, 240));

    /* Host Info summary */
    s_copy(line, "LAN: ", sizeof(line));
    s_cat(line, g_sm_data.lan_ip[0] ? g_sm_data.lan_ip : "127.0.0.1", sizeof(line));
    s_cat(line, "   Portals: ", sizeof(line));
    s_cat_u32(line, g_sm_data.portal_count, sizeof(line));
    s_cat(line, "   Host Up: ", sizeof(line));
    s_cat_u32(line, g_sm_data.uptime_sec / 3600u, sizeof(line));
    s_cat(line, "h ", sizeof(line));
    s_cat_u32(line, (g_sm_data.uptime_sec % 3600u) / 60u, sizeof(line));
    s_cat(line, "m", sizeof(line));
    {
        RECT tr = { 284, 154, 622, 169 };
        DrawTextA(hdc, line, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    SelectObject(hdc, oldf);
}

static const char *k_sm_col_titles[SM_NUM_COLS] = {
    "PID", "CPU%", "RAM", "NI", "CPUs", "Portal", "Process", "Command"
};

static const int k_sm_col_widths[SM_NUM_COLS] = {
    48, 56, 62, 34, 46, 48, 104, 192
};

static int sysmon_cmp_proc(const tray_proc_info_t *a, const tray_proc_info_t *b, int col, int asc) {
    int cmp = 0;
    switch (col) {
        case SM_COL_PID:
            cmp = (a->pid < b->pid) ? -1 : (a->pid > b->pid ? 1 : 0);
            break;
        case SM_COL_CPU:
            cmp = (a->cpu_x10 < b->cpu_x10) ? -1 : (a->cpu_x10 > b->cpu_x10 ? 1 : 0);
            break;
        case SM_COL_RAM:
            cmp = (a->mem_mb < b->mem_mb) ? -1 : (a->mem_mb > b->mem_mb ? 1 : 0);
            break;
        case SM_COL_NICE:
            cmp = (a->nice_val < b->nice_val) ? -1 : (a->nice_val > b->nice_val ? 1 : 0);
            break;
        case SM_COL_CPUS: {
            uint32_t pa = popcount32(a->cpu_mask), pb = popcount32(b->cpu_mask);
            if (pa != pb) cmp = (pa < pb) ? -1 : 1;
            else cmp = (a->cpu_mask < b->cpu_mask) ? -1 : (a->cpu_mask > b->cpu_mask ? 1 : 0);
            break;
        }
        case SM_COL_PORTAL: {
            int sa = (a->is_portal && a->slot_id >= 0) ? (int)a->slot_id : (a->is_portal ? 99 : 1000);
            int sb = (b->is_portal && b->slot_id >= 0) ? (int)b->slot_id : (b->is_portal ? 99 : 1000);
            cmp = (sa < sb) ? -1 : (sa > sb ? 1 : 0);
            break;
        }
        case SM_COL_NAME:
            cmp = s_icmp(a->name, b->name);
            break;
        case SM_COL_CMD:
            cmp = s_icmp(a->desc, b->desc);
            break;
    }
    if (cmp != 0) return asc ? cmp : -cmp;
    /* Deterministic PID tie-breaker so equal rows never jitter/swap on refresh */
    return (a->pid < b->pid) ? -1 : (a->pid > b->pid ? 1 : 0);
}

static void sysmon_sort_procs(void) {
    int i, j;
    for (i = 1; i < (int)g_sm_proc_cnt; i++) {
        tray_proc_info_t key = g_sm_procs[i];
        j = i - 1;
        while (j >= 0 && sysmon_cmp_proc(&key, &g_sm_procs[j], g_sm_sort_col, g_sm_sort_asc) < 0) {
            g_sm_procs[j + 1] = g_sm_procs[j];
            j--;
        }
        g_sm_procs[j + 1] = key;
    }
}

static void sysmon_update_col_headers(HWND hlv) {
    int c;
    for (c = 0; c < SM_NUM_COLS; c++) {
        char title[24];
        LVCOLUMNA lvc;
        s_copy(title, k_sm_col_titles[c], sizeof(title));
        if (c == g_sm_sort_col) {
            s_cat(title, g_sm_sort_asc ? " ^" : " v", sizeof(title));
        }
        m_zero(&lvc, sizeof(lvc));
        lvc.mask    = LVCF_TEXT;
        lvc.pszText = title;
        SendMessageA(hlv, LVM_SETCOLUMNA, (WPARAM)c, (LPARAM)&lvc);
    }
}

static void sysmon_sync_sched_radios(void) {
    char grp[72];
    if (!g_sm_hwnd || !IsWindow(g_sm_hwnd)) return;
    CheckRadioButton(g_sm_hwnd, IDC_SM_PIN_OFF, IDC_SM_PIN_ON,
                     (g_sm_data.sched_flags & TSCHED_PIN_PORTAL) ? IDC_SM_PIN_ON : IDC_SM_PIN_OFF);
    CheckRadioButton(g_sm_hwnd, IDC_SM_NICE0_ON, IDC_SM_NICE0_OFF,
                     (g_sm_data.sched_flags & TSCHED_NICE0_PORTAL) ? IDC_SM_NICE0_ON : IDC_SM_NICE0_OFF);

    s_copy(grp, "Portal App CPU Affinity (", sizeof(grp));
    s_cat_u32(grp, g_sm_data.ncpus ? g_sm_data.ncpus : 1u, sizeof(grp));
    s_cat(grp, " CPUs", sizeof(grp));
    if ((g_sm_data.sched_flags & TSCHED_VCPU_PINNED) && g_sm_data.vcpu_core != 0xFFu) {
        s_cat(grp, ", Win98=CPU ", sizeof(grp));
        s_cat_u32(grp, g_sm_data.vcpu_core, sizeof(grp));
    }
    s_cat(grp, ")", sizeof(grp));
    SetDlgItemTextA(g_sm_hwnd, IDC_SM_GRP_PIN, grp);
}

static void sysmon_format_row(const tray_proc_info_t *p, char cells[SM_NUM_COLS][76]) {
    char num[16];
    u32_to_str(p->pid, cells[SM_COL_PID]);

    u32_to_str(p->cpu_x10 / 10u, cells[SM_COL_CPU]);
    s_cat(cells[SM_COL_CPU], ".", 76);
    u32_to_str(p->cpu_x10 % 10u, num);
    s_cat(cells[SM_COL_CPU], num, 76);
    s_cat(cells[SM_COL_CPU], "%", 76);

    u32_to_str(p->mem_mb, cells[SM_COL_RAM]);
    s_cat(cells[SM_COL_RAM], " MB", 76);

    if (p->nice_val > 0) {
        cells[SM_COL_NICE][0] = '+';
        u32_to_str((uint32_t)p->nice_val, cells[SM_COL_NICE] + 1);
    } else {
        i32_to_str((int32_t)p->nice_val, cells[SM_COL_NICE]);
    }

    format_cpu_mask(p->cpu_mask, cells[SM_COL_CPUS], 76);

    if (p->is_portal && p->slot_id >= 0) {
        s_copy(cells[SM_COL_PORTAL], "S3-", 76);
        s_cat_u32(cells[SM_COL_PORTAL], (uint32_t)p->slot_id, 76);
    } else if (p->is_portal) {
        s_copy(cells[SM_COL_PORTAL], "S3", 76);
    } else {
        s_copy(cells[SM_COL_PORTAL], "-", 76);
    }

    s_copy(cells[SM_COL_NAME], p->name, 76);
    s_copy(cells[SM_COL_CMD], p->desc, 76);
}

static void sysmon_refresh_ui(void) {
    HWND hlv;
    int i, c, new_sel = -1;
    char cells[SM_NUM_COLS][76];

    if (!g_sm_hwnd || !IsWindow(g_sm_hwnd)) return;

    {
        RECT tr = { 8, 8, 628, 172 };
        InvalidateRect(g_sm_hwnd, &tr, TRUE);
    }
    sysmon_sync_sched_radios();

    hlv = GetDlgItem(g_sm_hwnd, IDC_SM_LIST);
    if (!hlv) return;

    sysmon_sort_procs();

    g_sm_refreshing = 1;
    SendMessageA(hlv, WM_SETREDRAW, FALSE, 0);

    for (i = 0; i < (int)g_sm_proc_cnt; i++) {
        const tray_proc_info_t *p = &g_sm_procs[i];
        sysmon_format_row(p, cells);
        if (g_sm_sel_pid != 0u && p->pid == g_sm_sel_pid) {
            new_sel = i;
        }
        if (i >= g_sm_lv_rows) {
            LVITEMA lvi;
            m_zero(&lvi, sizeof(lvi));
            lvi.mask    = LVIF_TEXT | LVIF_PARAM;
            lvi.iItem   = i;
            lvi.iSubItem = 0;
            lvi.pszText = cells[0];
            lvi.lParam  = (LPARAM)p->pid;
            SendMessageA(hlv, LVM_INSERTITEMA, 0, (LPARAM)&lvi);
            s_copy(g_sm_cells[i][0], cells[0], 76);
            for (c = 1; c < SM_NUM_COLS; c++) {
                LVITEMA sub;
                m_zero(&sub, sizeof(sub));
                sub.iSubItem = c;
                sub.pszText  = cells[c];
                SendMessageA(hlv, LVM_SETITEMTEXTA, (WPARAM)i, (LPARAM)&sub);
                s_copy(g_sm_cells[i][c], cells[c], 76);
            }
            g_sm_lv_rows++;
        } else {
            for (c = 0; c < SM_NUM_COLS; c++) {
                if (s_cmp(g_sm_cells[i][c], cells[c]) != 0) {
                    LVITEMA sub;
                    m_zero(&sub, sizeof(sub));
                    sub.iSubItem = c;
                    sub.pszText  = cells[c];
                    SendMessageA(hlv, LVM_SETITEMTEXTA, (WPARAM)i, (LPARAM)&sub);
                    s_copy(g_sm_cells[i][c], cells[c], 76);
                }
            }
        }
    }

    while (g_sm_lv_rows > (int)g_sm_proc_cnt) {
        g_sm_lv_rows--;
        SendMessageA(hlv, LVM_DELETEITEM, (WPARAM)g_sm_lv_rows, 0);
        for (c = 0; c < SM_NUM_COLS; c++) g_sm_cells[g_sm_lv_rows][c][0] = '\0';
    }

    /* Update selection state without scrolling the viewport (zero jump on refresh!) */
    for (i = 0; i < g_sm_lv_rows; i++) {
        UINT cur_st = (UINT)SendMessageA(hlv, LVM_GETITEMSTATE, (WPARAM)i, (LPARAM)(LVIS_SELECTED | LVIS_FOCUSED));
        UINT want_st = (i == new_sel) ? (LVIS_SELECTED | LVIS_FOCUSED) : 0u;
        if (cur_st != want_st) {
            LVITEMA st;
            m_zero(&st, sizeof(st));
            st.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
            st.state     = want_st;
            SendMessageA(hlv, LVM_SETITEMSTATE, (WPARAM)i, (LPARAM)&st);
        }
    }

    SendMessageA(hlv, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(hlv, NULL, FALSE);
    g_sm_refreshing = 0;
}

static void sysmon_send_req(uint8_t op, uint32_t target) {
    tray_sysmon_req_t req;
    m_zero(&req, sizeof(req));
    req.op         = op;
    req.target_pid = target;
    send_host_msg(TMSG_SYSMON_REQ, &req, sizeof(req));
}

static int sysmon_get_selected_idx(HWND hwnd) {
    HWND hlv = GetDlgItem(hwnd, IDC_SM_LIST);
    if (!hlv) return -1;
    return (int)SendMessageA(hlv, LVM_GETNEXTITEM, (WPARAM)-1, (LPARAM)LVNI_SELECTED);
}

static LRESULT CALLBACK sysmon_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            sysmon_paint_telemetry(hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_TIMER:
            if (wp == TIMER_SYSMON_POLL && IsWindowVisible(hwnd)) {
                sysmon_send_req(TSYSMON_POLL, 0);
            }
            return 0;
        case WM_NOTIFY: {
            NMHDR *nm = (NMHDR *)lp;
            if (nm && nm->idFrom == IDC_SM_LIST) {
                if (nm->code == LVN_COLUMNCLICK) {
                    NMLISTVIEW *nmlv = (NMLISTVIEW *)lp;
                    int col = nmlv->iSubItem;
                    if (col >= 0 && col < SM_NUM_COLS) {
                        if (col == g_sm_sort_col) {
                            g_sm_sort_asc = !g_sm_sort_asc;
                        } else {
                            g_sm_sort_col = col;
                            /* Numeric load cols default descending; name/nice/cpus/portal ascending */
                            g_sm_sort_asc = (col == SM_COL_CPU || col == SM_COL_RAM || col == SM_COL_PID) ? 0 : 1;
                        }
                        sysmon_update_col_headers(nm->hwndFrom);
                        sysmon_refresh_ui();
                    }
                    return 0;
                }
                if (nm->code == LVN_ITEMCHANGED && !g_sm_refreshing) {
                    NMLISTVIEW *nmlv = (NMLISTVIEW *)lp;
                    if ((nmlv->uChanged & LVIF_STATE) && (nmlv->uNewState & LVIS_SELECTED)) {
                        if (nmlv->iItem >= 0 && nmlv->iItem < (int)g_sm_proc_cnt) {
                            g_sm_sel_pid = g_sm_procs[nmlv->iItem].pid;
                        }
                    }
                    return 0;
                }
                if (nm->code == NM_DBLCLK) {
                    int sel = sysmon_get_selected_idx(hwnd);
                    if (sel >= 0 && sel < (int)g_sm_proc_cnt && g_sm_procs[sel].slot_id >= 0) {
                        sysmon_send_req(TSYSMON_FOCUS_SLOT, (uint32_t)g_sm_procs[sel].slot_id);
                    }
                    return 0;
                }
            }
            break;
        }
        case WM_COMMAND: {
            WORD id = LOWORD(wp);
            WORD code = HIWORD(wp);
            if (id == IDC_SM_REFRESH)   { sysmon_send_req(TSYSMON_POLL, 0); return 0; }
            if (id == IDC_SM_OPEN_TERM) { sysmon_send_req(TSYSMON_OPEN_TERM, 0); return 0; }
            if (id == IDC_SM_CLOSE)     { ShowWindow(hwnd, SW_HIDE); return 0; }
            if (code == BN_CLICKED &&
                (id == IDC_SM_PIN_OFF || id == IDC_SM_PIN_ON ||
                 id == IDC_SM_NICE0_ON || id == IDC_SM_NICE0_OFF)) {
                uint32_t flags = 0u;
                if (IsDlgButtonChecked(hwnd, IDC_SM_PIN_ON) == BST_CHECKED) {
                    flags |= TSCHED_PIN_PORTAL;
                }
                if (IsDlgButtonChecked(hwnd, IDC_SM_NICE0_ON) == BST_CHECKED) {
                    flags |= TSCHED_NICE0_PORTAL;
                }
                g_sm_data.sched_flags = (uint8_t)((g_sm_data.sched_flags & ~3u) | (flags & 3u));
                g_sm_sched_hold_until = GetTickCount() + 1500u;
                SetDlgItemTextA(hwnd, IDC_SM_STATUS, "Applying host scheduling policy...");
                sysmon_send_req(TSYSMON_SET_SCHED, flags);
                return 0;
            }
            {
                int sel = sysmon_get_selected_idx(hwnd);
                if (sel >= 0 && sel < (int)g_sm_proc_cnt) {
                    const tray_proc_info_t *p = &g_sm_procs[sel];
                    if (id == IDC_SM_FOCUS) {
                        if (p->slot_id >= 0) sysmon_send_req(TSYSMON_FOCUS_SLOT, (uint32_t)p->slot_id);
                        else SetDlgItemTextA(hwnd, IDC_SM_STATUS, "Selected process has no Stage-3 portal window");
                        return 0;
                    }
                    if (id == IDC_SM_TERM) { sysmon_send_req(TSYSMON_KILL_TERM, p->pid); return 0; }
                    if (id == IDC_SM_KILL) { sysmon_send_req(TSYSMON_KILL_KILL, p->pid); return 0; }
                }
            }
            break;
        }
        case WM_CLOSE:
            ShowWindow(hwnd, SW_HIDE);
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static void show_sysmon_dialog(void) {
    if (!g_sm_hwnd) {
        int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
        int dw = 640, dh = 528;
        HWND hlv;
        int c;
        g_sm_hwnd = CreateWindowExA(
            0, "Win98PortalSysMonDlg", "Linux Host System Monitor & Process Manager",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
            (sw - dw) / 2, (sh - dh) / 2, dw, dh,
            NULL, NULL, g_hinst, NULL
        );
        if (!g_sm_hwnd) return;

        /* Live Portal98 Scheduling Policy Controls (2 independent radio groups) */
        add_ctrl(g_sm_hwnd, 0, "BUTTON", "Portal App CPU Affinity",
                 BS_GROUPBOX, 12, 174, 300, 48, IDC_SM_GRP_PIN, g_font_ui);
        add_ctrl(g_sm_hwnd, 0, "BUTTON", "All CPUs (Unpinned)",
                 BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, 22, 194, 134, 20, IDC_SM_PIN_OFF, g_font_ui);
        add_ctrl(g_sm_hwnd, 0, "BUTTON", "Enforce Pinning",
                 BS_AUTORADIOBUTTON | WS_TABSTOP, 162, 194, 140, 20, IDC_SM_PIN_ON, g_font_ui);

        add_ctrl(g_sm_hwnd, 0, "BUTTON", "Portal App Priority (Nice)",
                 BS_GROUPBOX, 320, 174, 302, 48, IDC_SM_GRP_NICE, g_font_ui);
        add_ctrl(g_sm_hwnd, 0, "BUTTON", "Enforce Nice 0",
                 BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, 332, 194, 124, 20, IDC_SM_NICE0_ON, g_font_ui);
        add_ctrl(g_sm_hwnd, 0, "BUTTON", "Inherit (-5 High)",
                 BS_AUTORADIOBUTTON | WS_TABSTOP, 464, 194, 146, 20, IDC_SM_NICE0_OFF, g_font_ui);

        /* Native Win98 Report ListView with clickable sortable column headers */
        hlv = add_ctrl(g_sm_hwnd, WS_EX_CLIENTEDGE, WC_LISTVIEWA, "",
                       LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP,
                       12, 228, 610, 204, IDC_SM_LIST, g_font_ui);
        if (hlv) {
            SendMessageA(hlv, LVM_SETEXTENDEDLISTVIEWSTYLE, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
            for (c = 0; c < SM_NUM_COLS; c++) {
                LVCOLUMNA lvc;
                m_zero(&lvc, sizeof(lvc));
                lvc.mask    = LVCF_FMT | LVCF_WIDTH | LVCF_TEXT | LVCF_SUBITEM;
                lvc.fmt     = (c <= SM_COL_NICE) ? LVCFMT_RIGHT : LVCFMT_LEFT;
                lvc.cx      = k_sm_col_widths[c];
                lvc.pszText = (char *)k_sm_col_titles[c];
                lvc.iSubItem = c;
                SendMessageA(hlv, LVM_INSERTCOLUMNA, (WPARAM)c, (LPARAM)&lvc);
            }
            sysmon_update_col_headers(hlv);
        }
        g_sm_lv_rows = 0;
        m_zero(g_sm_cells, sizeof(g_sm_cells));

        add_ctrl(g_sm_hwnd, 0, "BUTTON", "Focus Window",   BS_PUSHBUTTON | WS_TABSTOP, 12,  440, 94, 25, IDC_SM_FOCUS, g_font_ui);
        add_ctrl(g_sm_hwnd, 0, "BUTTON", "End Task",       BS_PUSHBUTTON | WS_TABSTOP, 112, 440, 78, 25, IDC_SM_TERM, g_font_ui);
        add_ctrl(g_sm_hwnd, 0, "BUTTON", "Force Kill",     BS_PUSHBUTTON | WS_TABSTOP, 196, 440, 78, 25, IDC_SM_KILL, g_font_ui);
        add_ctrl(g_sm_hwnd, 0, "BUTTON", "Linux Terminal", BS_PUSHBUTTON | WS_TABSTOP, 280, 440, 102, 25, IDC_SM_OPEN_TERM, g_font_ui);
        add_ctrl(g_sm_hwnd, 0, "BUTTON", "Refresh",        BS_PUSHBUTTON | WS_TABSTOP, 480, 440, 68, 25, IDC_SM_REFRESH, g_font_ui);
        add_ctrl(g_sm_hwnd, 0, "BUTTON", "Close",          BS_PUSHBUTTON | WS_TABSTOP, 554, 440, 68, 25, IDC_SM_CLOSE, g_font_ui);

        add_ctrl(g_sm_hwnd, 0, "STATIC", "Connected to Debian micro-host telemetry (click column headers to sort)",
                 SS_SUNKEN | SS_LEFT, 12, 472, 610, 20, IDC_SM_STATUS, g_font_ui);

        SetTimer(g_sm_hwnd, TIMER_SYSMON_POLL, 1500, NULL);
    }
    sysmon_refresh_ui();
    ShowWindow(g_sm_hwnd, SW_SHOW);
    SetForegroundWindow(g_sm_hwnd);
    sysmon_send_req(TSYSMON_POLL, 0);
}

/* =========================================================================
 * Stage-3 Composited Screenshot Clipboard & Active Window Rect (#50)
 * ========================================================================= */
static int str_eq_ci(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + 32);
        if (ca != cb) return 0;
    }
    return (*a == '\0' && *b == '\0');
}

static void tray_handle_clip_img(const uint8_t *buf, uint32_t len) {
    const tray_clip_img_t *ih;
    uint16_t w, h, y;
    uint32_t src_stride, dst_stride, img_bytes, total_size, pad;
    HGLOBAL hg;
    uint8_t *mem, *dst_pix;
    const uint8_t *bgr;
    BITMAPINFOHEADER *bih;
    int attempt;

    if (len < sizeof(*ih)) return;
    ih = (const tray_clip_img_t *)buf;
    w = ih->width;
    h = ih->height;
    if (w == 0u || h == 0u || w > 2048u || h > 2048u) return;
    src_stride = (uint32_t)w * 3u;
    if (len < sizeof(*ih) + src_stride * (uint32_t)h) return;

    dst_stride = (src_stride + 3u) & ~3u;
    img_bytes  = dst_stride * (uint32_t)h;
    total_size = (uint32_t)sizeof(BITMAPINFOHEADER) + img_bytes;

    hg = GlobalAlloc(GMEM_MOVEABLE, total_size);
    if (!hg) return;
    mem = (uint8_t *)GlobalLock(hg);
    if (!mem) { GlobalFree(hg); return; }

    bih = (BITMAPINFOHEADER *)mem;
    m_zero(bih, sizeof(*bih));
    bih->biSize        = sizeof(BITMAPINFOHEADER);
    bih->biWidth       = (LONG)w;
    bih->biHeight      = (LONG)h; /* Positive = bottom-up 24-bit CF_DIB */
    bih->biPlanes      = 1;
    bih->biBitCount    = 24;
    bih->biCompression = BI_RGB;
    bih->biSizeImage   = img_bytes;

    bgr = buf + sizeof(*ih);
    dst_pix = mem + sizeof(BITMAPINFOHEADER);
    for (y = 0u; y < h; y++) {
        uint8_t *drow = dst_pix + (size_t)(h - 1u - y) * dst_stride;
        m_copy(drow, bgr + (size_t)y * src_stride, src_stride);
        for (pad = src_stride; pad < dst_stride; pad++) drow[pad] = 0u;
    }
    GlobalUnlock(hg);

    for (attempt = 0; attempt < 3; attempt++) {
        if (OpenClipboard(g_hwnd)) {
            EmptyClipboard();
            if (!SetClipboardData(CF_DIB, hg)) {
                GlobalFree(hg);
            }
            CloseClipboard();
            return;
        }
        Sleep(20);
    }
    GlobalFree(hg);
}

static void tray_handle_get_fg_rect(const uint8_t *buf, uint32_t len) {
    tray_fg_rect_resp_t resp;
    HWND fg;
    RECT rc;
    char cls[64];
    int sw, sh;
    DWORD style;

    if (len < sizeof(tray_fg_rect_req_t)) return;
    m_zero(&resp, sizeof(resp));
    resp.req_id = ((const tray_fg_rect_req_t *)buf)->req_id;

    fg = GetForegroundWindow();
    if (fg && IsWindow(fg) && IsWindowVisible(fg) && GetWindowRect(fg, &rc)) {
        cls[0] = '\0';
        GetClassNameA(fg, cls, sizeof(cls));
        if (!str_eq_ci(cls, "Progman") && !str_eq_ci(cls, "Shell_TrayWnd") &&
            !str_eq_ci(cls, "Win98PortalToastWnd")) {
            sw = GetSystemMetrics(SM_CXSCREEN);
            sh = GetSystemMetrics(SM_CYSCREEN);
            style = (DWORD)GetWindowLongA(fg, GWL_STYLE);
            resp.left   = (int16_t)rc.left;
            resp.top    = (int16_t)rc.top;
            resp.right  = (int16_t)rc.right;
            resp.bottom = (int16_t)rc.bottom;
            if (rc.right > rc.left + 8 && rc.bottom > rc.top + 8) {
                resp.valid = 1u;
            }
            if (sw > 0 && sh > 0 &&
                rc.left <= 0 && rc.top <= 0 && rc.right >= sw && rc.bottom >= sh &&
                (style & WS_CAPTION) != WS_CAPTION) {
                resp.is_fullscreen = 1u;
            }
        }
    }
    send_host_msg(TMSG_FG_RECT, &resp, sizeof(resp));
}

/* =========================================================================
 * Native Win98 Classic .deb Setup Wizard (#65)
 * ========================================================================= */
static void deb_format_size_kb(uint32_t kb, char *out, size_t cap) {
    if (kb == 0u) {
        s_copy(out, "Unknown", cap);
    } else if (kb >= 1024u) {
        uint32_t mb10 = (kb * 10u) / 1024u;
        out[0] = '\0';
        s_cat_u32(out, mb10 / 10u, cap);
        s_cat(out, ".", cap);
        s_cat_u32(out, mb10 % 10u, cap);
        s_cat(out, " MB", cap);
    } else {
        out[0] = '\0';
        s_cat_u32(out, kb, cap);
        s_cat(out, " KB", cap);
    }
}

static void deb_trim_folder(const char *in, char *out, size_t cap) {
    size_t i = 0, j = 0, len;
    if (!cap) return;
    while (in && (in[i] == ' ' || in[i] == '\t' || in[i] == '\\' || in[i] == '/')) i++;
    while (in && in[i] && j + 1 < cap) {
        char ch = in[i++];
        if (ch == '/') ch = '\\';
        out[j++] = ch;
    }
    out[j] = '\0';
    len = s_len(out);
    while (len > 0 && (out[len - 1] == ' ' || out[len - 1] == '\t' || out[len - 1] == '\\')) {
        out[--len] = '\0';
    }
    if (s_icmp(out, "(Programs Root)") == 0 || s_icmp(out, "(Root)") == 0) {
        out[0] = '\0';
    }
}

static void deb_read_selected_folder(HWND hwnd, int from_selchange, char *out, size_t cap) {
    char raw[TDEB_FOLDER_LEN];
    HWND hcb = GetDlgItem(hwnd, IDC_DEB_CMB_SM);
    raw[0] = '\0';
    if (hcb) {
        if (from_selchange) {
            int sel = (int)SendMessageA(hcb, CB_GETCURSEL, 0, 0);
            if (sel != CB_ERR) {
                LRESULT tlen = SendMessageA(hcb, CB_GETLBTEXTLEN, (WPARAM)sel, 0);
                if (tlen >= 0 && (size_t)tlen < sizeof(raw)) {
                    SendMessageA(hcb, CB_GETLBTEXT, (WPARAM)sel, (LPARAM)raw);
                }
            }
        } else {
            GetWindowTextA(hcb, raw, (int)sizeof(raw));
        }
    }
    deb_trim_folder(raw, out, cap);
}

static void deb_update_sm_preview(HWND hwnd, int from_selchange) {
    int sm_on;
    char folder[TDEB_FOLDER_LEN];
    char line[160];
    HWND hcb;

    if (!hwnd || !IsWindow(hwnd)) return;
    sm_on = (IsDlgButtonChecked(hwnd, IDC_DEB_CHK_SM) == BST_CHECKED);
    hcb = GetDlgItem(hwnd, IDC_DEB_CMB_SM);
    if (hcb) EnableWindow(hcb, sm_on ? TRUE : FALSE);

    if (!sm_on) {
        SetDlgItemTextA(hwnd, IDC_DEB_SM_PREVIEW, "Location: (No Start Menu shortcut will be created)");
        return;
    }
    deb_read_selected_folder(hwnd, from_selchange, folder, sizeof(folder));
    s_copy(line, "Location: C:\\WINDOWS\\Start Menu\\Programs", sizeof(line));
    if (folder[0]) {
        s_cat(line, "\\", sizeof(line));
        s_cat(line, folder, sizeof(line));
    } else {
        s_cat(line, "\\", sizeof(line));
    }
    SetDlgItemTextA(hwnd, IDC_DEB_SM_PREVIEW, line);
}

static int deb_send_req(uint8_t op, uint8_t flags, const char *folder, const char *launch_slug) {
    tray_deb_req_t req;
    m_zero(&req, sizeof(req));
    req.session_id = g_deb_info.session_id;
    req.op         = op;
    req.flags      = flags;
    if (folder) s_copy(req.start_menu_folder, folder, sizeof(req.start_menu_folder));
    if (launch_slug) s_copy(req.launch_slug, launch_slug, sizeof(req.launch_slug));
    return send_host_msg(TMSG_DEB_REQ, &req, sizeof(req));
}

static void deb_set_ctrl_vis(HWND hwnd, int id, int vis) {
    HWND hc = GetDlgItem(hwnd, id);
    if (hc) ShowWindow(hc, vis ? SW_SHOW : SW_HIDE);
}

static int deb_is_appliance_pkg(void) {
    return (s_icmp(g_deb_info.pkg_name, "win98-virtio-appliance") == 0);
}

static void deb_update_welcome_next_label(HWND hwnd) {
    int want_rm = (g_deb_info.installed_ver[0] != '\0' && !deb_is_appliance_pkg() &&
                   IsDlgButtonChecked(hwnd, IDC_DEB_RAD_REMOVE) == BST_CHECKED);
    if (deb_is_appliance_pkg()) {
        SetDlgItemTextA(hwnd, IDC_DEB_NEXT,
                        g_deb_info.installed_ver[0] ? "Upgrade" : "Install");
    } else {
        SetDlgItemTextA(hwnd, IDC_DEB_NEXT, want_rm ? "Remove >" : "Next >");
    }
}

static void deb_apply_page(HWND hwnd, int page) {
    int is_inst_exist = (g_deb_info.installed_ver[0] != '\0');
    int show_rm_radio = (is_inst_exist && !deb_is_appliance_pkg());
    int show_reboot   = (page == DEB_PAGE_FINISH && g_deb_done_ok && g_deb_needs_reboot && !g_deb_is_remove);
    HWND hdesc;

    g_deb_page = page;

    /* Page 0 controls */
    deb_set_ctrl_vis(hwnd, IDC_DEB_DESC, page == DEB_PAGE_WELCOME);
    deb_set_ctrl_vis(hwnd, IDC_DEB_RAD_INSTALL, page == DEB_PAGE_WELCOME && show_rm_radio);
    deb_set_ctrl_vis(hwnd, IDC_DEB_RAD_REMOVE,  page == DEB_PAGE_WELCOME && show_rm_radio);
    hdesc = GetDlgItem(hwnd, IDC_DEB_DESC);
    if (hdesc && page == DEB_PAGE_WELCOME) {
        MoveWindow(hdesc, 176, 170, 310, show_rm_radio ? 76 : 126, TRUE);
    }

    /* Page 1 controls */
    deb_set_ctrl_vis(hwnd, IDC_DEB_GRP_SM,     page == DEB_PAGE_OPTIONS);
    deb_set_ctrl_vis(hwnd, IDC_DEB_CHK_SM,     page == DEB_PAGE_OPTIONS);
    deb_set_ctrl_vis(hwnd, IDC_DEB_LBL_SM,     page == DEB_PAGE_OPTIONS);
    deb_set_ctrl_vis(hwnd, IDC_DEB_CMB_SM,     page == DEB_PAGE_OPTIONS);
    deb_set_ctrl_vis(hwnd, IDC_DEB_SM_PREVIEW, page == DEB_PAGE_OPTIONS);
    deb_set_ctrl_vis(hwnd, IDC_DEB_GRP_DESK,   page == DEB_PAGE_OPTIONS);
    deb_set_ctrl_vis(hwnd, IDC_DEB_CHK_DESK,   page == DEB_PAGE_OPTIONS);
    deb_set_ctrl_vis(hwnd, IDC_DEB_LBL_DESK,   page == DEB_PAGE_OPTIONS);
    deb_set_ctrl_vis(hwnd, IDC_DEB_OPT_NOTE,   page == DEB_PAGE_OPTIONS);

    /* Page 2 controls */
    deb_set_ctrl_vis(hwnd, IDC_DEB_PROG_STATUS, page == DEB_PAGE_INSTALL);
    deb_set_ctrl_vis(hwnd, IDC_DEB_PROGRESS,    page == DEB_PAGE_INSTALL);
    deb_set_ctrl_vis(hwnd, IDC_DEB_LBL_LOG,     page == DEB_PAGE_INSTALL);
    deb_set_ctrl_vis(hwnd, IDC_DEB_LOG,         page == DEB_PAGE_INSTALL);

    /* Page 3 controls */
    deb_set_ctrl_vis(hwnd, IDC_DEB_FIN_BODY,   page == DEB_PAGE_FINISH);
    deb_set_ctrl_vis(hwnd, IDC_DEB_CHK_LAUNCH,
                     page == DEB_PAGE_FINISH && g_deb_done_ok && g_deb_can_launch && !g_deb_needs_reboot && !g_deb_is_remove);
    deb_set_ctrl_vis(hwnd, IDC_DEB_BTN_REBOOT, show_reboot);
    if (show_reboot) {
        EnableWindow(GetDlgItem(hwnd, IDC_DEB_BTN_REBOOT), g_deb_rebooting ? FALSE : TRUE);
        SetDlgItemTextA(hwnd, IDC_DEB_BTN_REBOOT, g_deb_rebooting ? "Restarting..." : "Restart Host Now");
    }

    /* Bottom wizard navigation buttons */
    if (page == DEB_PAGE_WELCOME) {
        EnableWindow(GetDlgItem(hwnd, IDC_DEB_BACK), FALSE);
        EnableWindow(GetDlgItem(hwnd, IDC_DEB_NEXT), TRUE);
        EnableWindow(GetDlgItem(hwnd, IDC_DEB_CANCEL), TRUE);
        SetDlgItemTextA(hwnd, IDC_DEB_CANCEL, "Cancel");
        deb_update_welcome_next_label(hwnd);
    } else if (page == DEB_PAGE_OPTIONS) {
        EnableWindow(GetDlgItem(hwnd, IDC_DEB_BACK), TRUE);
        EnableWindow(GetDlgItem(hwnd, IDC_DEB_NEXT), TRUE);
        EnableWindow(GetDlgItem(hwnd, IDC_DEB_CANCEL), TRUE);
        SetDlgItemTextA(hwnd, IDC_DEB_NEXT, "Install");
        SetDlgItemTextA(hwnd, IDC_DEB_CANCEL, "Cancel");
        deb_update_sm_preview(hwnd, 0);
    } else if (page == DEB_PAGE_INSTALL) {
        EnableWindow(GetDlgItem(hwnd, IDC_DEB_BACK), FALSE);
        EnableWindow(GetDlgItem(hwnd, IDC_DEB_NEXT), g_deb_running ? FALSE : TRUE);
        EnableWindow(GetDlgItem(hwnd, IDC_DEB_CANCEL), FALSE);
        SetDlgItemTextA(hwnd, IDC_DEB_NEXT, g_deb_running ? "Next >" : "Summary >");
        SetDlgItemTextA(hwnd, IDC_DEB_CANCEL, "Cancel");
    } else {
        /* Finish page: allow < Back on error so user can review full APT output */
        EnableWindow(GetDlgItem(hwnd, IDC_DEB_BACK), (!g_deb_done_ok && !g_deb_rebooting) ? TRUE : FALSE);
        EnableWindow(GetDlgItem(hwnd, IDC_DEB_NEXT), g_deb_rebooting ? FALSE : TRUE);
        EnableWindow(GetDlgItem(hwnd, IDC_DEB_CANCEL), FALSE);
        SetDlgItemTextA(hwnd, IDC_DEB_NEXT, show_reboot ? "Restart Later" : "Finish");
        SetDlgItemTextA(hwnd, IDC_DEB_CANCEL, "Cancel");
    }

    InvalidateRect(hwnd, NULL, TRUE);
}

static void deb_paint_sidebar(HDC hdc, int h) {
    const int sw = 162;
    const int bands = 64;
    int i;
    RECT r;
    HBRUSH hbr;
    HFONT oldf;

    /* Classic Win98 InstallShield navy-to-royal-blue vertical gradient */
    for (i = 0; i < bands; i++) {
        int y0 = (i * h) / bands;
        int y1 = ((i + 1) * h) / bands;
        int rv = 8  + (i * 28) / bands;
        int gv = 24 + (i * 92) / bands;
        int bv = 92 + (i * 108) / bands;
        r.left = 0; r.top = y0; r.right = sw; r.bottom = y1;
        hbr = CreateSolidBrush(RGB(rv, gv, bv));
        FillRect(hdc, &r, hbr);
        DeleteObject(hbr);
    }

    /* Subtle retro vertical highlight strip on the left edge */
    r.left = 10; r.top = 0; r.right = 12; r.bottom = h;
    hbr = CreateSolidBrush(RGB(74, 152, 232));
    FillRect(hdc, &r, hbr);
    DeleteObject(hbr);

    /* Crisp white framed icon box */
    r.left = 26; r.top = 22; r.right = 74; r.bottom = 70;
    hbr = CreateSolidBrush(RGB(255, 255, 255));
    FillRect(hdc, &r, hbr);
    DeleteObject(hbr);
    DrawEdge(hdc, &r, EDGE_RAISED, BF_RECT);
    if (g_deb_icon) {
        DrawIconEx(hdc, 34, 30, g_deb_icon, 32, 32, 0, NULL, DI_NORMAL);
    }

    SetBkMode(hdc, TRANSPARENT);
    oldf = (HFONT)SelectObject(hdc, g_font_title ? g_font_title : g_font_bold);
    SetTextColor(hdc, RGB(255, 255, 255));
    {
        RECT tr = { 24, 84, sw - 12, 136 };
        DrawTextA(hdc, "98-Forever\nSetup Wizard", -1, &tr, DT_LEFT | DT_WORDBREAK);
    }
    SelectObject(hdc, g_font_ui);
    SetTextColor(hdc, RGB(196, 224, 255));
    {
        RECT tr = { 24, 140, sw - 12, 200 };
        DrawTextA(hdc, "Seamless Debian\nPackage Installer\nfor Windows 98 SE", -1, &tr, DT_LEFT | DT_WORDBREAK);
    }
    {
        RECT tr = { 24, h - 38, sw - 12, h - 10 };
        SetTextColor(hdc, RGB(160, 200, 240));
        DrawTextA(hdc, "Debian APT + Portal98", -1, &tr, DT_LEFT | DT_SINGLELINE);
    }
    SelectObject(hdc, oldf);

    /* Right etched border separating sidebar from content */
    r.left = sw; r.top = 0; r.right = sw + 2; r.bottom = h;
    DrawEdge(hdc, &r, EDGE_ETCHED, BF_LEFT);
}

static void deb_paint_header(HDC hdc, int w, const char *title, const char *subtitle) {
    RECT hdr = { 0, 0, w, 58 };
    RECT div = { 0, 58, w, 60 };
    HFONT oldf;

    FillRect(hdc, &hdr, GetSysColorBrush(COLOR_WINDOW));
    DrawEdge(hdc, &div, EDGE_ETCHED, BF_TOP);

    SetBkMode(hdc, TRANSPARENT);
    oldf = (HFONT)SelectObject(hdc, g_font_bold);
    SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
    {
        RECT tr = { 18, 10, w - 64, 28 };
        DrawTextA(hdc, title, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    SelectObject(hdc, g_font_ui);
    {
        RECT sr = { 28, 30, w - 64, 52 };
        DrawTextA(hdc, subtitle, -1, &sr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    SelectObject(hdc, oldf);

    if (g_deb_icon) {
        DrawIconEx(hdc, w - 48, 13, g_deb_icon, 32, 32, 0, NULL, DI_NORMAL);
    }
}

static void deb_paint_chrome(HWND hwnd, HDC hdc) {
    RECT rc, div;
    HFONT oldf;
    char title[128], line[192], szbuf[32];
    const char *app_name = g_deb_info.app_title[0] ? g_deb_info.app_title : g_deb_info.pkg_name;

    GetClientRect(hwnd, &rc);
    div.left = 0; div.top = 310; div.right = rc.right; div.bottom = 312;
    DrawEdge(hdc, &div, EDGE_ETCHED, BF_TOP);

    if (g_deb_page == DEB_PAGE_WELCOME) {
        RECT box = { 176, 86, 486, 162 };
        deb_paint_sidebar(hdc, 310);

        SetBkMode(hdc, TRANSPARENT);
        oldf = (HFONT)SelectObject(hdc, g_font_title ? g_font_title : g_font_bold);
        SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
        s_copy(title, "Welcome to the ", sizeof(title));
        s_cat(title, app_name[0] ? app_name : "Debian Package", sizeof(title));
        s_cat(title, " Setup Wizard", sizeof(title));
        {
            RECT tr = { 176, 12, 488, 50 };
            DrawTextA(hdc, title, -1, &tr, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
        }

        SelectObject(hdc, g_font_ui);
        {
            RECT sr = { 176, 52, 488, 82 };
            const char *sub = (g_deb_info.installed_ver[0] != '\0')
                ? "This package is already installed. Choose whether to upgrade/reinstall or remove it."
                : "This wizard will install this Linux package via Debian APT and add shortcuts to Windows 98.";
            DrawTextA(hdc, sub, -1, &sr, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
        }

        /* Sunken metadata summary panel */
        FillRect(hdc, &box, GetSysColorBrush(COLOR_WINDOW));
        DrawEdge(hdc, &box, EDGE_SUNKEN, BF_RECT);

        /* Package + Arch */
        s_copy(line, "Package:  ", sizeof(line));
        s_cat(line, g_deb_info.pkg_name, sizeof(line));
        if (g_deb_info.pkg_arch[0]) {
            s_cat(line, " (", sizeof(line));
            s_cat(line, g_deb_info.pkg_arch, sizeof(line));
            s_cat(line, ")", sizeof(line));
        }
        {
            RECT r1 = { 184, 92, 480, 108 };
            DrawTextA(hdc, line, -1, &r1, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }

        /* Version (+ installed status) */
        s_copy(line, "Version:  ", sizeof(line));
        s_cat(line, g_deb_info.pkg_ver, sizeof(line));
        if (g_deb_info.installed_ver[0]) {
            s_cat(line, "  [Installed: ", sizeof(line));
            s_cat(line, g_deb_info.installed_ver, sizeof(line));
            s_cat(line, "]", sizeof(line));
        }
        {
            RECT r2 = { 184, 109, 480, 125 };
            DrawTextA(hdc, line, -1, &r2, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }

        /* Installed size + Maintainer */
        deb_format_size_kb(g_deb_info.installed_size_kb, szbuf, sizeof(szbuf));
        s_copy(line, "Size:     ", sizeof(line));
        s_cat(line, szbuf, sizeof(line));
        if (g_deb_info.maintainer[0]) {
            s_cat(line, "   Publisher: ", sizeof(line));
            s_cat(line, g_deb_info.maintainer, sizeof(line));
        }
        {
            RECT r3 = { 184, 126, 480, 142 };
            DrawTextA(hdc, line, -1, &r3, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }

        /* Source file path */
        s_copy(line, "File:     ", sizeof(line));
        s_cat(line, g_deb_info.deb_display, sizeof(line));
        {
            RECT r4 = { 184, 143, 480, 159 };
            DrawTextA(hdc, line, -1, &r4, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
        SelectObject(hdc, oldf);
    } else if (g_deb_page == DEB_PAGE_OPTIONS) {
        s_copy(line, "Choose where Setup should place shortcuts for ", sizeof(line));
        s_cat(line, app_name[0] ? app_name : "this program", sizeof(line));
        s_cat(line, " in Windows 98.", sizeof(line));
        deb_paint_header(hdc, rc.right, "Shortcuts & Start Menu Location", line);
    } else if (g_deb_page == DEB_PAGE_INSTALL) {
        s_copy(title, g_deb_is_remove ? "Removing " : "Installing ", sizeof(title));
        s_cat(title, app_name[0] ? app_name : "Debian Package", sizeof(title));
        deb_paint_header(hdc, rc.right, title,
                         g_deb_is_remove
                             ? "Please wait while Debian APT removes the package and cleans up shortcuts."
                             : "Please wait while Debian APT resolves dependencies and configures shortcuts.");
    } else {
        deb_paint_sidebar(hdc, 310);
        SetBkMode(hdc, TRANSPARENT);
        oldf = (HFONT)SelectObject(hdc, g_font_title ? g_font_title : g_font_bold);
        SetTextColor(hdc, g_deb_done_ok ? GetSysColor(COLOR_WINDOWTEXT) : RGB(160, 0, 0));
        if (g_deb_done_ok) {
            s_copy(title, "Completing the ", sizeof(title));
            s_cat(title, app_name[0] ? app_name : "Package", sizeof(title));
            s_cat(title, " Setup Wizard", sizeof(title));
        } else {
            s_copy(title, g_deb_is_remove ? "Package Removal Failed" : "Package Setup Failed", sizeof(title));
        }
        {
            RECT tr = { 176, 16, 488, 60 };
            DrawTextA(hdc, title, -1, &tr, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
        }
        SelectObject(hdc, oldf);
    }
}

static void deb_append_log(HWND hwnd, const char *text, uint16_t text_len) {
    HWND hlog;
    char *tmp;
    int cur_len;

    if (!hwnd || !text || text_len == 0u) return;
    hlog = GetDlgItem(hwnd, IDC_DEB_LOG);
    if (!hlog) return;

    tmp = (char *)HeapAlloc(GetProcessHeap(), 0, (size_t)text_len + 1u);
    if (!tmp) return;
    m_copy(tmp, text, text_len);
    tmp[text_len] = '\0';

    /* Prevent hitting Win98's 30KB standard EDIT text limit */
    if (g_deb_log_chars + (uint32_t)text_len > DEB_LOG_MAX_CHARS) {
        SendMessageA(hlog, EM_SETSEL, 0, (LPARAM)8192);
        SendMessageA(hlog, EM_REPLACESEL, FALSE, (LPARAM)"...[earlier output trimmed]...\r\n");
        g_deb_log_chars = (uint32_t)GetWindowTextLengthA(hlog);
    }
    cur_len = GetWindowTextLengthA(hlog);
    SendMessageA(hlog, EM_SETSEL, (WPARAM)cur_len, (LPARAM)cur_len);
    SendMessageA(hlog, EM_REPLACESEL, FALSE, (LPARAM)tmp);
    SendMessageA(hlog, EM_SCROLLCARET, 0, 0);
    g_deb_log_chars += (uint32_t)text_len;
    HeapFree(GetProcessHeap(), 0, tmp);
}

static void deb_populate_finish_summary(HWND hwnd);

static void deb_start_operation(HWND hwnd, int is_remove) {
    uint8_t flags = 0u;
    g_deb_running = 1;
    g_deb_done_ok = 0;
    g_deb_is_remove = is_remove;
    g_deb_can_launch = 0;
    g_deb_needs_reboot = 0;
    g_deb_rebooting = 0;
    g_deb_launch_slug[0] = '\0';
    g_deb_launch_name[0] = '\0';
    g_deb_log_chars = 0;

    if (!is_remove) {
        g_deb_want_desktop = (IsDlgButtonChecked(hwnd, IDC_DEB_CHK_DESK) == BST_CHECKED);
        g_deb_want_startmenu = (IsDlgButtonChecked(hwnd, IDC_DEB_CHK_SM) == BST_CHECKED);
        deb_read_selected_folder(hwnd, 0, g_deb_chosen_folder, sizeof(g_deb_chosen_folder));
        if (g_deb_want_desktop) flags |= TDEB_FLAG_DESKTOP;
        if (g_deb_want_startmenu) flags |= TDEB_FLAG_STARTMENU;
    }

    SetDlgItemTextA(hwnd, IDC_DEB_LOG, "");
    SetDlgItemTextA(hwnd, IDC_DEB_PROG_STATUS,
                    is_remove ? "Preparing package removal..." : "Preparing package installation...");
    SendDlgItemMessageA(hwnd, IDC_DEB_PROGRESS, PBM_SETPOS, 4, 0);
    deb_apply_page(hwnd, DEB_PAGE_INSTALL);

    if (!deb_send_req(is_remove ? TDEB_OP_REMOVE : TDEB_OP_INSTALL,
                      flags,
                      is_remove ? "" : g_deb_chosen_folder,
                      "")) {
        g_deb_running = 0;
        g_deb_done_ok = 0;
        s_copy(g_deb_last_status, "Not connected to host daemon (portal-trayd). Please try again.", sizeof(g_deb_last_status));
        SetDlgItemTextA(hwnd, IDC_DEB_PROG_STATUS, g_deb_last_status);
        deb_append_log(hwnd, "ERROR: Lost connection to host portal-trayd before request could be sent.\r\n", 74);
        deb_populate_finish_summary(hwnd);
        deb_apply_page(hwnd, DEB_PAGE_FINISH);
    }
}

static void deb_handle_net_disconnect(void) {
    if (!g_deb_running || !g_deb_hwnd || !IsWindow(g_deb_hwnd)) return;
    g_deb_running = 0;
    g_deb_done_ok = 0;
    s_copy(g_deb_last_status,
           "Connection to host daemon was interrupted; check package status or retry.",
           sizeof(g_deb_last_status));
    SetDlgItemTextA(g_deb_hwnd, IDC_DEB_PROG_STATUS, g_deb_last_status);
    deb_append_log(g_deb_hwnd,
                   "\r\n[Disconnected from host portal-trayd; operation status unknown]\r\n", 67);
    deb_populate_finish_summary(g_deb_hwnd);
    deb_apply_page(g_deb_hwnd, DEB_PAGE_FINISH);
}

static void deb_populate_finish_summary(HWND hwnd) {
    char body[512];
    const char *app_name = g_deb_info.app_title[0] ? g_deb_info.app_title : g_deb_info.pkg_name;

    body[0] = '\0';
    if (g_deb_done_ok) {
        if (g_deb_is_remove) {
            s_copy(body, app_name, sizeof(body));
            s_cat(body, " has been removed from your Linux host and its Windows 98 shortcuts have been cleaned up.\r\n\r\nClick Finish to close Setup.", sizeof(body));
        } else if (g_deb_needs_reboot) {
            s_copy(body, app_name, sizeof(body));
            if (g_deb_info.pkg_ver[0]) {
                s_cat(body, " (", sizeof(body));
                s_cat(body, g_deb_info.pkg_ver, sizeof(body));
                s_cat(body, ")", sizeof(body));
            }
            s_cat(body, " has been successfully installed.\r\n\r\n", sizeof(body));
            if (deb_is_appliance_pkg()) {
                s_cat(body, "Updated Windows 98 guest files have been staged automatically.\r\n", sizeof(body));
            }
            s_cat(body, "A host restart is required to activate the updated system components.\r\n\r\n", sizeof(body));
            s_cat(body, "Click \"Restart Host Now\" to shut down Windows 98 SE cleanly and reboot, or click \"Restart Later\".", sizeof(body));
        } else {
            s_copy(body, app_name, sizeof(body));
            if (g_deb_info.pkg_ver[0]) {
                s_cat(body, " (", sizeof(body));
                s_cat(body, g_deb_info.pkg_ver, sizeof(body));
                s_cat(body, ")", sizeof(body));
            }
            s_cat(body, " has been successfully installed.\r\n\r\n", sizeof(body));
            if (g_deb_want_startmenu) {
                s_cat(body, "Start Menu: C:\\WINDOWS\\Start Menu\\Programs\\", sizeof(body));
                if (g_deb_chosen_folder[0]) s_cat(body, g_deb_chosen_folder, sizeof(body));
                s_cat(body, "\r\n", sizeof(body));
            } else {
                s_cat(body, "Start Menu: Not created\r\n", sizeof(body));
            }
            s_cat(body, g_deb_want_desktop ? "Desktop shortcut: Created\r\n" : "Desktop shortcut: Not created\r\n", sizeof(body));
            s_cat(body, "\r\nClick Finish to exit Setup.", sizeof(body));
        }
    } else {
        s_copy(body, g_deb_is_remove
               ? "Setup could not remove the package.\r\n\r\n"
               : "Setup could not complete the installation.\r\n\r\n", sizeof(body));
        if (g_deb_last_status[0]) {
            s_cat(body, "Details: ", sizeof(body));
            s_cat(body, g_deb_last_status, sizeof(body));
            s_cat(body, "\r\n\r\n", sizeof(body));
        }
        s_cat(body, "Click '< Back' to inspect the full APT log output, or click Finish to close Setup.", sizeof(body));
    }
    SetDlgItemTextA(hwnd, IDC_DEB_FIN_BODY, body);

    if (g_deb_done_ok && g_deb_can_launch && !g_deb_is_remove) {
        char lbl[96];
        s_copy(lbl, "Launch ", sizeof(lbl));
        s_cat(lbl, g_deb_launch_name[0] ? g_deb_launch_name : app_name, sizeof(lbl));
        s_cat(lbl, " now", sizeof(lbl));
        SetDlgItemTextA(hwnd, IDC_DEB_CHK_LAUNCH, lbl);
        CheckDlgButton(hwnd, IDC_DEB_CHK_LAUNCH, BST_CHECKED);
    }
}

static LRESULT CALLBACK deb_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            deb_paint_chrome(hwnd, hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_COMMAND: {
            WORD id = LOWORD(wp);
            WORD code = HIWORD(wp);

            if (id == IDC_DEB_RAD_INSTALL || id == IDC_DEB_RAD_REMOVE) {
                deb_update_welcome_next_label(hwnd);
                return 0;
            }
            if (id == IDC_DEB_CHK_SM) {
                deb_update_sm_preview(hwnd, 0);
                return 0;
            }
            if (id == IDC_DEB_CMB_SM) {
                if (code == CBN_SELCHANGE) deb_update_sm_preview(hwnd, 1);
                else if (code == CBN_EDITCHANGE) deb_update_sm_preview(hwnd, 0);
                return 0;
            }
            if (id == IDC_DEB_BACK) {
                if (g_deb_page == DEB_PAGE_OPTIONS) {
                    deb_apply_page(hwnd, DEB_PAGE_WELCOME);
                } else if (g_deb_page == DEB_PAGE_FINISH && !g_deb_done_ok) {
                    deb_apply_page(hwnd, DEB_PAGE_INSTALL);
                }
                return 0;
            }
            if (id == IDC_DEB_BTN_REBOOT) {
                if (!g_deb_running && !g_deb_rebooting && g_deb_page == DEB_PAGE_FINISH &&
                    g_deb_done_ok && g_deb_needs_reboot && !g_deb_is_remove) {
                    g_deb_rebooting = 1;
                    SetDlgItemTextA(hwnd, IDC_DEB_BTN_REBOOT, "Restarting...");
                    EnableWindow(GetDlgItem(hwnd, IDC_DEB_BTN_REBOOT), FALSE);
                    EnableWindow(GetDlgItem(hwnd, IDC_DEB_NEXT), FALSE);
                    SetDlgItemTextA(hwnd, IDC_DEB_FIN_BODY,
                                    "Arming clean host restart...\r\n\r\nWindows 98 SE will shut down cleanly and reboot the host.");
                    if (!deb_send_req(TDEB_OP_REBOOT, 0, "", "")) {
                        g_deb_rebooting = 0;
                        EnableWindow(GetDlgItem(hwnd, IDC_DEB_BTN_REBOOT), TRUE);
                        EnableWindow(GetDlgItem(hwnd, IDC_DEB_NEXT), TRUE);
                        SetDlgItemTextA(hwnd, IDC_DEB_BTN_REBOOT, "Restart Host Now");
                        SetDlgItemTextA(hwnd, IDC_DEB_FIN_BODY,
                                        "Could not reach host daemon (portal-trayd). Please restart manually.");
                    }
                }
                return 0;
            }
            if (id == IDC_DEB_NEXT || id == IDOK) {
                if (g_deb_running || g_deb_rebooting) return 0;
                if (g_deb_page == DEB_PAGE_WELCOME) {
                    int want_rm = (g_deb_info.installed_ver[0] != '\0' && !deb_is_appliance_pkg() &&
                                   IsDlgButtonChecked(hwnd, IDC_DEB_RAD_REMOVE) == BST_CHECKED);
                    if (want_rm) {
                        char q[192];
                        int mb_res;
                        s_copy(q, "Remove Debian package '", sizeof(q));
                        s_cat(q, g_deb_info.pkg_name, sizeof(q));
                        s_cat(q, "' and its Windows 98 shortcuts?", sizeof(q));
                        g_deb_confirming = 1;
                        mb_res = MessageBoxA(hwnd, q, "Confirm Package Removal", MB_YESNO | MB_ICONQUESTION);
                        g_deb_confirming = 0;
                        if (mb_res == IDYES) {
                            deb_start_operation(hwnd, 1);
                        }
                    } else if (deb_is_appliance_pkg()) {
                        deb_start_operation(hwnd, 0);
                    } else {
                        deb_apply_page(hwnd, DEB_PAGE_OPTIONS);
                    }
                } else if (g_deb_page == DEB_PAGE_OPTIONS) {
                    deb_start_operation(hwnd, 0);
                } else if (g_deb_page == DEB_PAGE_INSTALL && !g_deb_running) {
                    deb_apply_page(hwnd, DEB_PAGE_FINISH);
                } else if (g_deb_page == DEB_PAGE_FINISH) {
                    if (g_deb_done_ok && g_deb_can_launch && !g_deb_needs_reboot && !g_deb_is_remove &&
                        IsDlgButtonChecked(hwnd, IDC_DEB_CHK_LAUNCH) == BST_CHECKED &&
                        g_deb_launch_slug[0] != '\0') {
                        deb_send_req(TDEB_OP_LAUNCH, 0, "", g_deb_launch_slug);
                    }
                    ShowWindow(hwnd, SW_HIDE);
                }
                return 0;
            }
            if (id == IDC_DEB_CANCEL || id == IDCANCEL) {
                if (!g_deb_running && !g_deb_rebooting) {
                    deb_send_req(TDEB_OP_CANCEL, 0, "", "");
                    ShowWindow(hwnd, SW_HIDE);
                }
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            if (!g_deb_running && !g_deb_rebooting) {
                deb_send_req(TDEB_OP_CANCEL, 0, "", "");
                ShowWindow(hwnd, SW_HIDE);
            }
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static void ensure_deb_wizard_window(void) {
    RECT wr;
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    int sw, sh, dw, dh;
    HWND hprog;

    if (g_deb_hwnd && IsWindow(g_deb_hwnd)) return;

    wr.left = 0; wr.top = 0; wr.right = DEB_CLIENT_W; wr.bottom = DEB_CLIENT_H;
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    dw = wr.right - wr.left;
    dh = wr.bottom - wr.top;
    sw = GetSystemMetrics(SM_CXSCREEN);
    sh = GetSystemMetrics(SM_CYSCREEN);

    g_deb_hwnd = CreateWindowExA(
        0, "Win98PortalDebWizDlg", "Debian Package Setup Wizard",
        style, (sw - dw) / 2, (sh - dh) / 2, dw, dh,
        NULL, NULL, g_hinst, NULL
    );
    if (!g_deb_hwnd) return;

    /* Page 0: Welcome / Metadata / Description + optional Install-vs-Remove radios */
    add_ctrl(g_deb_hwnd, WS_EX_CLIENTEDGE, "EDIT", "",
             ES_MULTILINE | ES_READONLY | WS_VSCROLL | WS_TABSTOP,
             176, 170, 310, 126, IDC_DEB_DESC, g_font_ui);
    add_ctrl(g_deb_hwnd, 0, "BUTTON", "Upgrade / Reinstall package",
             BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP,
             176, 252, 310, 20, IDC_DEB_RAD_INSTALL, g_font_ui);
    add_ctrl(g_deb_hwnd, 0, "BUTTON", "Remove (uninstall) this package",
             BS_AUTORADIOBUTTON | WS_TABSTOP,
             176, 274, 310, 20, IDC_DEB_RAD_REMOVE, g_font_ui);

    /* Page 1: Shortcuts & Start Menu Folder */
    add_ctrl(g_deb_hwnd, 0, "BUTTON", "Start Menu Location",
             BS_GROUPBOX, 18, 70, 464, 114, IDC_DEB_GRP_SM, g_font_ui);
    add_ctrl(g_deb_hwnd, 0, "BUTTON", "Create Start Menu shortcut(s)",
             BS_AUTOCHECKBOX | WS_TABSTOP, 30, 89, 280, 18, IDC_DEB_CHK_SM, g_font_bold);
    add_ctrl(g_deb_hwnd, 0, "STATIC", "Select an existing Start Menu folder or type a new folder path:",
             SS_LEFT, 30, 110, 438, 16, IDC_DEB_LBL_SM, g_font_ui);
    add_ctrl(g_deb_hwnd, 0, "COMBOBOX", "",
             CBS_DROPDOWN | CBS_AUTOHSCROLL | WS_VSCROLL | WS_TABSTOP,
             30, 128, 438, 150, IDC_DEB_CMB_SM, g_font_ui);
    add_ctrl(g_deb_hwnd, 0, "STATIC", "Location: C:\\WINDOWS\\Start Menu\\Programs\\Linux Apps",
             SS_LEFT | SS_NOPREFIX, 30, 158, 438, 18, IDC_DEB_SM_PREVIEW, g_font_ui);

    add_ctrl(g_deb_hwnd, 0, "BUTTON", "Desktop Icon",
             BS_GROUPBOX, 18, 192, 464, 68, IDC_DEB_GRP_DESK, g_font_ui);
    add_ctrl(g_deb_hwnd, 0, "BUTTON", "Create a Desktop shortcut",
             BS_AUTOCHECKBOX | WS_TABSTOP, 30, 212, 280, 18, IDC_DEB_CHK_DESK, g_font_bold);
    add_ctrl(g_deb_hwnd, 0, "STATIC", "Places a native Windows 98 shortcut on your Desktop (C:\\WINDOWS\\Desktop).",
             SS_LEFT | SS_NOPREFIX, 48, 233, 420, 18, IDC_DEB_LBL_DESK, g_font_ui);

    add_ctrl(g_deb_hwnd, 0, "STATIC", "",
             SS_LEFT | SS_NOPREFIX, 18, 268, 464, 34, IDC_DEB_OPT_NOTE, g_font_ui);

    /* Page 2: Installing / Progress Bar + Live APT Output */
    add_ctrl(g_deb_hwnd, 0, "STATIC", "Installing...",
             SS_LEFT | SS_NOPREFIX, 18, 70, 464, 18, IDC_DEB_PROG_STATUS, g_font_bold);
    hprog = add_ctrl(g_deb_hwnd, 0, PROGRESS_CLASSA, "",
                     PBS_SMOOTH, 18, 92, 464, 20, IDC_DEB_PROGRESS, NULL);
    if (hprog) {
        SendMessageA(hprog, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
        SendMessageA(hprog, PBM_SETPOS, 0, 0);
    }
    add_ctrl(g_deb_hwnd, 0, "STATIC", "Installation log (Debian APT):",
             SS_LEFT, 18, 118, 260, 16, IDC_DEB_LBL_LOG, g_font_ui);
    {
        HWND hlog = add_ctrl(g_deb_hwnd, WS_EX_CLIENTEDGE, "EDIT", "",
                             ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_HSCROLL | WS_TABSTOP,
                             18, 136, 464, 162, IDC_DEB_LOG, g_font_mono);
        if (hlog) SendMessageA(hlog, EM_LIMITTEXT, 65535, 0);
    }

    /* Page 3: Finish Summary + Optional Launch Checkbox / Host Restart Button */
    add_ctrl(g_deb_hwnd, 0, "STATIC", "",
             SS_LEFT | SS_NOPREFIX, 176, 66, 310, 166, IDC_DEB_FIN_BODY, g_font_ui);
    add_ctrl(g_deb_hwnd, 0, "BUTTON", "Launch application now",
             BS_AUTOCHECKBOX | WS_TABSTOP, 176, 240, 310, 22, IDC_DEB_CHK_LAUNCH, g_font_bold);
    add_ctrl(g_deb_hwnd, 0, "BUTTON", "Restart Host Now",
             BS_DEFPUSHBUTTON | WS_TABSTOP, 176, 238, 152, 26, IDC_DEB_BTN_REBOOT, g_font_bold);

    /* Persistent Bottom Wizard Navigation Bar */
    add_ctrl(g_deb_hwnd, 0, "BUTTON", "< Back",  BS_PUSHBUTTON | WS_TABSTOP,    242, 321, 78, 24, IDC_DEB_BACK, g_font_ui);
    add_ctrl(g_deb_hwnd, 0, "BUTTON", "Next >",  BS_DEFPUSHBUTTON | WS_TABSTOP, 324, 321, 80, 24, IDC_DEB_NEXT, g_font_bold);
    add_ctrl(g_deb_hwnd, 0, "BUTTON", "Cancel",  BS_PUSHBUTTON | WS_TABSTOP,    412, 321, 76, 24, IDC_DEB_CANCEL, g_font_ui);
}

static void tray_handle_deb_info(const uint8_t *buf, uint32_t len) {
    const tray_deb_info_t *di;
    uint8_t fcnt;
    uint32_t fbytes, icon_off;
    char wtitle[96], rtxt[128];
    const char *app_name;
    HWND hcb;
    int i;

    if (g_deb_running || g_deb_confirming) return;
    if (len < sizeof(*di)) return;
    di = (const tray_deb_info_t *)buf;
    fcnt = di->folder_count;
    if (fcnt > TDEB_MAX_SM_FOLDERS) fcnt = TDEB_MAX_SM_FOLDERS;
    fbytes = (uint32_t)fcnt * TDEB_FOLDER_LEN;
    if (len < sizeof(*di) + fbytes) return;

    m_copy(&g_deb_info, di, sizeof(*di));
    g_deb_info.pkg_name[sizeof(g_deb_info.pkg_name) - 1] = '\0';
    g_deb_info.app_title[sizeof(g_deb_info.app_title) - 1] = '\0';
    g_deb_info.pkg_ver[sizeof(g_deb_info.pkg_ver) - 1] = '\0';
    g_deb_info.pkg_arch[sizeof(g_deb_info.pkg_arch) - 1] = '\0';
    g_deb_info.installed_ver[sizeof(g_deb_info.installed_ver) - 1] = '\0';
    g_deb_info.maintainer[sizeof(g_deb_info.maintainer) - 1] = '\0';
    g_deb_info.deb_display[sizeof(g_deb_info.deb_display) - 1] = '\0';
    g_deb_info.default_sm_folder[sizeof(g_deb_info.default_sm_folder) - 1] = '\0';
    g_deb_info.description[sizeof(g_deb_info.description) - 1] = '\0';

    g_deb_folder_cnt = fcnt;
    for (i = 0; i < (int)fcnt; i++) {
        m_copy(g_deb_folders[i], buf + sizeof(*di) + (size_t)i * TDEB_FOLDER_LEN, TDEB_FOLDER_LEN);
        g_deb_folders[i][TDEB_FOLDER_LEN - 1] = '\0';
    }

    if (g_deb_icon && g_deb_icon_owned) {
        DestroyIcon(g_deb_icon);
    }
    g_deb_icon = NULL;
    g_deb_icon_owned = 0;
    icon_off = (uint32_t)sizeof(*di) + fbytes;
    if (di->has_icon && len >= icon_off + 4096u) {
        g_deb_icon = create_hicon_from_bgra(buf + icon_off, 32);
        if (g_deb_icon) g_deb_icon_owned = 1;
    }
    if (!g_deb_icon) g_deb_icon = LoadIconA(NULL, IDI_APPLICATION);

    g_deb_running = 0;
    g_deb_done_ok = 0;
    g_deb_is_remove = 0;
    g_deb_can_launch = 0;
    g_deb_needs_reboot = 0;
    g_deb_rebooting = 0;
    g_deb_last_status[0] = '\0';

    ensure_deb_wizard_window();
    if (!g_deb_hwnd) return;

    app_name = g_deb_info.app_title[0] ? g_deb_info.app_title : g_deb_info.pkg_name;
    s_copy(wtitle, app_name[0] ? app_name : "Debian Package", sizeof(wtitle));
    s_cat(wtitle, " Setup", sizeof(wtitle));
    SetWindowTextA(g_deb_hwnd, wtitle);
    if (g_deb_icon) {
        SendMessageA(g_deb_hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_deb_icon);
        SendMessageA(g_deb_hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_deb_icon);
    }

    SetDlgItemTextA(g_deb_hwnd, IDC_DEB_DESC, g_deb_info.description);

    if (g_deb_info.installed_ver[0]) {
        if (g_deb_info.action_hint == TDEB_ACT_REINSTALL) {
            s_copy(rtxt, "Reinstall ", sizeof(rtxt));
        } else {
            s_copy(rtxt, "Upgrade ", sizeof(rtxt));
        }
        s_cat(rtxt, g_deb_info.pkg_name, sizeof(rtxt));
        s_cat(rtxt, " (", sizeof(rtxt));
        s_cat(rtxt, g_deb_info.pkg_ver, sizeof(rtxt));
        s_cat(rtxt, ")", sizeof(rtxt));
        SetDlgItemTextA(g_deb_hwnd, IDC_DEB_RAD_INSTALL, rtxt);

        s_copy(rtxt, "Remove (uninstall) ", sizeof(rtxt));
        s_cat(rtxt, g_deb_info.pkg_name, sizeof(rtxt));
        s_cat(rtxt, " from this computer", sizeof(rtxt));
        SetDlgItemTextA(g_deb_hwnd, IDC_DEB_RAD_REMOVE, rtxt);
        CheckRadioButton(g_deb_hwnd, IDC_DEB_RAD_INSTALL, IDC_DEB_RAD_REMOVE, IDC_DEB_RAD_INSTALL);
    }

    /* Populate Start Menu Folder combo box and checkboxes */
    CheckDlgButton(g_deb_hwnd, IDC_DEB_CHK_SM,   g_deb_info.default_startmenu ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_deb_hwnd, IDC_DEB_CHK_DESK, g_deb_info.default_desktop   ? BST_CHECKED : BST_UNCHECKED);

    hcb = GetDlgItem(g_deb_hwnd, IDC_DEB_CMB_SM);
    if (hcb) {
        SendMessageA(hcb, CB_RESETCONTENT, 0, 0);
        for (i = 0; i < (int)g_deb_folder_cnt; i++) {
            const char *entry = g_deb_folders[i][0] ? g_deb_folders[i] : "(Programs Root)";
            SendMessageA(hcb, CB_ADDSTRING, 0, (LPARAM)entry);
        }
        if (g_deb_info.default_sm_folder[0]) {
            SetWindowTextA(hcb, g_deb_info.default_sm_folder);
        } else {
            SetWindowTextA(hcb, "(Programs Root)");
        }
    }

    SetDlgItemTextA(g_deb_hwnd, IDC_DEB_OPT_NOTE,
                    g_deb_info.has_gui_app
                        ? "Click Install to install via Debian APT (dependencies resolved automatically) and create your selected shortcuts."
                        : "Note: No GUI (.desktop) launcher was found inside this .deb; shortcuts only apply if post-install creates one.");

    deb_apply_page(g_deb_hwnd, DEB_PAGE_WELCOME);
    ShowWindow(g_deb_hwnd, SW_SHOWNORMAL);
    SetForegroundWindow(g_deb_hwnd);
}

static void tray_handle_deb_progress(const uint8_t *buf, uint32_t len) {
    const tray_deb_progress_t *pr;
    uint16_t l_len;

    if (len < sizeof(*pr)) return;
    pr = (const tray_deb_progress_t *)buf;
    if (!g_deb_hwnd || !IsWindow(g_deb_hwnd)) return;
    if (pr->session_id != g_deb_info.session_id) return;

    l_len = pr->log_len;
    if (len < sizeof(*pr) + (uint32_t)l_len) {
        l_len = (uint16_t)(len - sizeof(*pr));
    }

    if (pr->status_line[0]) {
        s_copy(g_deb_last_status, pr->status_line, sizeof(g_deb_last_status));
        SetDlgItemTextA(g_deb_hwnd, IDC_DEB_PROG_STATUS, g_deb_last_status);
    }
    SendDlgItemMessageA(g_deb_hwnd, IDC_DEB_PROGRESS, PBM_SETPOS,
                        (WPARAM)(pr->pct > 100u ? 100u : pr->pct), 0);

    if (l_len > 0u) {
        deb_append_log(g_deb_hwnd, (const char *)(buf + sizeof(*pr)), l_len);
    }

    if (pr->stage == TDEB_STAGE_REBOOTING) {
        g_deb_rebooting = 1;
        SetDlgItemTextA(g_deb_hwnd, IDC_DEB_FIN_BODY,
                        "Shutting down Windows 98 SE cleanly and restarting host...");
        if (!ExitWindowsEx(EWX_SHUTDOWN | EWX_POWEROFF, 0)) {
            g_deb_rebooting = 0;
            EnableWindow(GetDlgItem(g_deb_hwnd, IDC_DEB_BTN_REBOOT), TRUE);
            EnableWindow(GetDlgItem(g_deb_hwnd, IDC_DEB_NEXT), TRUE);
            SetDlgItemTextA(g_deb_hwnd, IDC_DEB_BTN_REBOOT, "Restart Host Now");
            SetDlgItemTextA(g_deb_hwnd, IDC_DEB_FIN_BODY,
                            "Windows 98 SE could not start shutdown automatically. Please use Start -> Shut Down to reboot the host.");
        }
        return;
    }

    if (pr->stage == TDEB_STAGE_DONE_OK || pr->stage == TDEB_STAGE_DONE_ERR) {
        g_deb_running = 0;
        g_deb_done_ok = (pr->stage == TDEB_STAGE_DONE_OK);
        g_deb_is_remove = (pr->is_remove != 0u);
        g_deb_can_launch = (pr->can_launch != 0u);
        g_deb_needs_reboot = ((pr->extra_flags & TDEB_PFLAG_NEEDS_REBOOT) != 0u);
        g_deb_rebooting = 0;
        s_copy(g_deb_launch_slug, pr->launch_slug, sizeof(g_deb_launch_slug));
        s_copy(g_deb_launch_name, pr->launch_name, sizeof(g_deb_launch_name));
        deb_populate_finish_summary(g_deb_hwnd);
        deb_apply_page(g_deb_hwnd, DEB_PAGE_FINISH);
        SetForegroundWindow(g_deb_hwnd);
        if (g_deb_done_ok && g_deb_needs_reboot && !g_deb_is_remove) {
            SetFocus(GetDlgItem(g_deb_hwnd, IDC_DEB_BTN_REBOOT));
        }
    }
}

/* =========================================================================
 * Native Win98 Drives & Media Control Panel Dialog (#71)
 * ========================================================================= */
static HWND                 g_media_hwnd = NULL;
static int                  g_media_tab  = 0;
static HWND                 g_media_pages[5] = { NULL, NULL, NULL, NULL, NULL };
static int                  g_media_open_on_hello = 0;
static tray_media_state_t   g_media_state;
static tray_media_hdrive_t  g_media_hdrives[TMEDIA_MAX_HDRIVES];
static uint8_t              g_media_hdrive_cnt = 0;
static tray_media_vdisk_t   g_media_vdisks[TMEDIA_MAX_VDISKS];
static uint8_t              g_media_vdisk_cnt  = 0;
static tray_media_ndrive_t  g_media_ndrives[TMEDIA_MAX_NDRIVES];
static uint8_t              g_media_ndrive_cnt = 0;
static DWORD                g_net_icon_mask    = 0u;
static int                  g_net_icon_inited  = 0;

static const uint32_t k_vdisk_sizes_gb[] = { 2u, 4u, 8u, 16u, 32u, 64u, 128u };

static void media_format_size_mb(uint32_t mb, char *out, size_t cap) {
    char num[16];
    out[0] = '\0';
    if (mb >= 1024u) {
        uint32_t gb10 = (mb * 10u + 512u) / 1024u;
        u32_to_str(gb10 / 10u, num);
        s_copy(out, num, cap);
        if ((gb10 % 10u) != 0u && gb10 < 1000u) {
            s_cat(out, ".", cap);
            u32_to_str(gb10 % 10u, num);
            s_cat(out, num, cap);
        }
        s_cat(out, " GB", cap);
    } else {
        u32_to_str(mb, num);
        s_copy(out, num, cap);
        s_cat(out, " MB", cap);
    }
}

static int media_send_req_auth(uint8_t op, uint8_t flags, uint32_t param, const char *arg,
                               const char *path, const char *user, const char *pass, const char *dom) {
    tray_media_req_t req;
    m_zero(&req, sizeof(req));
    req.op    = op;
    req.flags = flags;
    req.param = param;
    if (arg)  s_copy(req.arg,    arg,  sizeof(req.arg));
    if (path) s_copy(req.path,   path, sizeof(req.path));
    if (user) s_copy(req.user,   user, sizeof(req.user));
    if (pass) s_copy(req.pass,   pass, sizeof(req.pass));
    if (dom)  s_copy(req.domain, dom,  sizeof(req.domain));
    return send_host_msg(TMSG_MEDIA_REQ, &req, sizeof(req));
}

static int media_send_req(uint8_t op, uint8_t flags, uint32_t param, const char *arg, const char *path) {
    return media_send_req_auth(op, flags, param, arg, path, NULL, NULL, NULL);
}

static void reg_set_default_sz(const char *subkey, const char *val) {
    HKEY hk = NULL;
    if (RegCreateKeyExA(HKEY_LOCAL_MACHINE, subkey, 0, NULL, 0, KEY_WRITE, NULL, &hk, NULL) == ERROR_SUCCESS) {
        RegSetValueExA(hk, "", 0, REG_SZ, (const BYTE *)val, (DWORD)(s_len(val) + 1u));
        RegCloseKey(hk);
    }
}

/* Scan existing DriveIcons\E..Z once so stale network icons from a previous boot clean up */
static void media_init_net_icon_mask(void) {
    char c;
    if (g_net_icon_inited) return;
    g_net_icon_inited = 1;
    for (c = 'E'; c <= 'Z'; c++) {
        char key_ico[128], val[128], ltr_s[2];
        HKEY hk = NULL;
        DWORD typ = 0, cb = sizeof(val) - 1u;
        ltr_s[0] = c; ltr_s[1] = '\0';
        s_copy(key_ico, "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\DriveIcons\\", sizeof(key_ico));
        s_cat(key_ico, ltr_s, sizeof(key_ico));
        s_cat(key_ico, "\\DefaultIcon", sizeof(key_ico));
        if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, key_ico, 0, KEY_READ, &hk) == ERROR_SUCCESS) {
            m_zero(val, sizeof(val));
            if (RegQueryValueExA(hk, "", NULL, &typ, (BYTE *)val, &cb) == ERROR_SUCCESS &&
                (typ == REG_SZ || typ == REG_EXPAND_SZ)) {
                size_t len = s_len(val);
                if (len >= 13u && val[len - 2u] == ',' && val[len - 1u] == '9') {
                    g_net_icon_mask |= (1u << (c - 'A'));
                }
            }
            RegCloseKey(hk);
        }
    }
}

/* Assign Windows 98 SE Explorer's authentic Network Drive icon (SHELL32.DLL,9) + label */
static void media_set_net_drive_icon(char letter, const char *proto, const char *target) {
    char key_base[112], key_ico[128], key_lbl[128], ico_val[160], lbl[96];
    char ltr_s[2];
    UINT n;
    if (letter < 'E' || letter > 'Z') return;
    ltr_s[0] = letter; ltr_s[1] = '\0';
    s_copy(key_base, "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\DriveIcons\\", sizeof(key_base));
    s_cat(key_base, ltr_s, sizeof(key_base));
    s_copy(key_ico, key_base, sizeof(key_ico));
    s_cat(key_ico, "\\DefaultIcon", sizeof(key_ico));
    s_copy(key_lbl, key_base, sizeof(key_lbl));
    s_cat(key_lbl, "\\DefaultLabel", sizeof(key_lbl));

    ico_val[0] = '\0';
    n = GetSystemDirectoryA(ico_val, sizeof(ico_val) - 20u);
    if (n == 0u || n >= sizeof(ico_val) - 20u) {
        s_copy(ico_val, "C:\\WINDOWS\\SYSTEM", sizeof(ico_val));
    }
    s_cat(ico_val, "\\SHELL32.DLL,9", sizeof(ico_val));
    reg_set_default_sz(key_ico, ico_val);
    if (target && target[0]) {
        s_copy(lbl, target, sizeof(lbl));
        if (proto && proto[0]) {
            s_cat(lbl, " (", sizeof(lbl));
            s_cat(lbl, proto, sizeof(lbl));
            s_cat(lbl, ")", sizeof(lbl));
        }
        reg_set_default_sz(key_lbl, lbl);
    }
    g_net_icon_mask |= (1u << (letter - 'A'));
}

static void media_clear_net_drive_icon(char letter) {
    char key_base[112], key_ico[128], key_lbl[128];
    char ltr_s[2];
    if (letter < 'E' || letter > 'Z') return;
    ltr_s[0] = letter; ltr_s[1] = '\0';
    s_copy(key_base, "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\DriveIcons\\", sizeof(key_base));
    s_cat(key_base, ltr_s, sizeof(key_base));
    s_copy(key_ico, key_base, sizeof(key_ico));
    s_cat(key_ico, "\\DefaultIcon", sizeof(key_ico));
    s_copy(key_lbl, key_base, sizeof(key_lbl));
    s_cat(key_lbl, "\\DefaultLabel", sizeof(key_lbl));

    RegDeleteKeyA(HKEY_LOCAL_MACHINE, key_ico);
    RegDeleteKeyA(HKEY_LOCAL_MACHINE, key_lbl);
    RegDeleteKeyA(HKEY_LOCAL_MACHINE, key_base);
    g_net_icon_mask &= ~(1u << (letter - 'A'));
}

static char media_pick_free_drive_letter(void) {
    DWORD mask = GetLogicalDrives();
    char c;
    /* Prefer M..Z first, then E..K (never A, B, C, D, L) */
    for (c = 'M'; c <= 'Z'; c++) {
        if ((mask & (1u << (c - 'A'))) == 0u) return c;
    }
    for (c = 'E'; c <= 'K'; c++) {
        if ((mask & (1u << (c - 'A'))) == 0u) return c;
    }
    return 0;
}

static unsigned ifs_int21_call(HANDLE hIfs, IFS_INT21_REQ *req) {
    DWORD cb = 0;
    req->dwProvider = 0xFFFFFFFFu;
    if (!DeviceIoControl(hIfs, IFS_IOCTL_21, req, sizeof(*req), req, sizeof(*req), &cb, NULL)) {
        DWORD e = GetLastError();
        return e ? (unsigned)e : ERROR_GEN_FAILURE;
    }
    return req->wError;
}

static unsigned ifs_connect_viofs_drive(char letter, const char *share_name) {
    HANDLE hIfs;
    IFS_INT21_REQ req;
    char szLocal[4];
    char szRemote[96];
    unsigned err;
    size_t rlen;

    hIfs = CreateFileA("\\\\.\\IFSMGR", 0, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (hIfs == INVALID_HANDLE_VALUE) return ERROR_GEN_FAILURE;

    szLocal[0] = letter; szLocal[1] = ':'; szLocal[2] = '\0'; szLocal[3] = '\0';
    m_zero(szRemote, sizeof(szRemote));
    s_copy(szRemote, "\\\\VIOFS\\", sizeof(szRemote) - 2u);
    s_cat(szRemote, share_name, sizeof(szRemote) - 2u);
    rlen = s_len(szRemote);
    /* Double-NUL terminated (empty password after UNC share name for INT 21h 5F03h) */
    szRemote[rlen] = '\0';
    szRemote[rlen + 1u] = '\0';

    m_zero(&req, sizeof(req));
    req.dwEax = 0x5F03u;
    req.dwEbx = 4u; /* Disk device */
    req.dwEsi = (DWORD)szLocal;
    req.dwEdi = (DWORD)szRemote;
    err = ifs_int21_call(hIfs, &req);
    CloseHandle(hIfs);
    return err;
}

static unsigned ifs_disconnect_viofs_drive(char letter) {
    HANDLE hIfs;
    IFS_INT21_REQ req;
    char szLocal[4];
    unsigned err;

    hIfs = CreateFileA("\\\\.\\IFSMGR", 0, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (hIfs == INVALID_HANDLE_VALUE) return ERROR_GEN_FAILURE;

    szLocal[0] = letter; szLocal[1] = ':'; szLocal[2] = '\0'; szLocal[3] = '\0';
    m_zero(&req, sizeof(req));
    req.dwEax = 0x5F04u;
    req.dwEsi = (DWORD)szLocal;
    err = ifs_int21_call(hIfs, &req);
    CloseHandle(hIfs);
    return err;
}

static void media_sync_host_drive_letters(void) {
    uint8_t i;
    DWORD drives = GetLogicalDrives();
    DWORD active_net_mask = 0u;
    int any_net_icon_changed = 0;

    media_init_net_icon_mask();

    for (i = 0; i < g_media_hdrive_cnt; i++) {
        const tray_media_hdrive_t *d = &g_media_hdrives[i];
        char local[4], root_p[4];
        unsigned rc;
        if (!d->mounted || d->drive_letter < 'E' || d->drive_letter > 'Z' || !d->share[0]) {
            continue;
        }
        local[0] = d->drive_letter; local[1] = ':'; local[2] = '\0';
        root_p[0] = d->drive_letter; root_p[1] = ':'; root_p[2] = '\\'; root_p[3] = '\0';

        if (g_net_icon_mask & (1u << (d->drive_letter - 'A'))) {
            media_clear_net_drive_icon(d->drive_letter);
            any_net_icon_changed = 1;
        }

        if ((drives & (1u << (d->drive_letter - 'A'))) != 0u &&
            GetFileAttributesA(root_p) != 0xFFFFFFFFu) {
            continue; /* Already mapped & reachable */
        }

        rc = ifs_connect_viofs_drive(d->drive_letter, d->share);
        if (rc == 0u || rc == ERROR_ALREADY_ASSIGNED) {
            SHChangeNotify(SHCNE_DRIVEADD, SHCNF_PATHA, root_p, NULL);
            PostMessageA(HWND_BROADCAST, WM_DEVICECHANGE, DBT_DEVNODES_CHANGED, 0);
        } else if (g_media_hwnd && IsWindow(g_media_hwnd)) {
            char msg[128];
            s_copy(msg, "Host mounted ", sizeof(msg));
            s_cat(msg, d->label, sizeof(msg));
            s_cat(msg, ", but mapping ", sizeof(msg));
            s_cat(msg, local, sizeof(msg));
            s_cat(msg, " failed (IFSMgr err ", sizeof(msg));
            s_cat_u32(msg, rc, sizeof(msg));
            s_cat(msg, ").", sizeof(msg));
            SetDlgItemTextA(g_media_hwnd, IDC_MD_STATUS, msg);
        }
    }

    for (i = 0; i < g_media_ndrive_cnt; i++) {
        const tray_media_ndrive_t *nd = &g_media_ndrives[i];
        char local[4], root_p[4];
        unsigned rc;
        int newly_tagged = 0;
        if (!nd->mounted || nd->drive_letter < 'E' || nd->drive_letter > 'Z' || !nd->share[0]) {
            continue;
        }
        active_net_mask |= (1u << (nd->drive_letter - 'A'));
        local[0] = nd->drive_letter; local[1] = ':'; local[2] = '\0';
        root_p[0] = nd->drive_letter; root_p[1] = ':'; root_p[2] = '\\'; root_p[3] = '\0';

        if ((g_net_icon_mask & (1u << (nd->drive_letter - 'A'))) == 0u) {
            media_set_net_drive_icon(nd->drive_letter, nd->proto, nd->target);
            newly_tagged = 1;
            any_net_icon_changed = 1;
        }

        if ((drives & (1u << (nd->drive_letter - 'A'))) != 0u &&
            GetFileAttributesA(root_p) != 0xFFFFFFFFu) {
            if (newly_tagged) {
                SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHA, root_p, NULL);
            }
            continue;
        }

        rc = ifs_connect_viofs_drive(nd->drive_letter, nd->share);
        if (rc == 0u || rc == ERROR_ALREADY_ASSIGNED) {
            SHChangeNotify(SHCNE_DRIVEADD, SHCNF_PATHA, root_p, NULL);
            SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHA, root_p, NULL);
            PostMessageA(HWND_BROADCAST, WM_DEVICECHANGE, DBT_DEVNODES_CHANGED, 0);
        } else if (g_media_hwnd && IsWindow(g_media_hwnd)) {
            char msg[144];
            s_copy(msg, "Mounted ", sizeof(msg));
            s_cat(msg, nd->target, sizeof(msg));
            s_cat(msg, ", but mapping ", sizeof(msg));
            s_cat(msg, local, sizeof(msg));
            s_cat(msg, " failed (IFSMgr err ", sizeof(msg));
            s_cat_u32(msg, rc, sizeof(msg));
            s_cat(msg, ").", sizeof(msg));
            SetDlgItemTextA(g_media_hwnd, IDC_MD_STATUS, msg);
        }
    }

    /* Clean up Explorer network drive icons for any previously tagged letters now unmounted */
    if (g_net_icon_mask & ~active_net_mask) {
        char c;
        for (c = 'E'; c <= 'Z'; c++) {
            DWORD bit = (1u << (c - 'A'));
            if ((g_net_icon_mask & bit) && !(active_net_mask & bit)) {
                media_clear_net_drive_icon(c);
                any_net_icon_changed = 1;
            }
        }
    }
    if (any_net_icon_changed) {
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    }
}

static int media_pick_open_file(HWND owner, const char *title, const char *filter,
                                const char *init_dir, char *out_path, DWORD out_cap) {
    OPENFILENAMEA ofn;
    if (!out_path || out_cap < 4u) return 0;
    out_path[0] = '\0';
    m_zero(&ofn, sizeof(ofn));
    ofn.lStructSize     = OPENFILENAME_SIZE_VERSION_400A;
    ofn.hwndOwner       = owner;
    ofn.lpstrFilter     = filter;
    ofn.nFilterIndex    = 1;
    ofn.lpstrFile       = out_path;
    ofn.nMaxFile        = out_cap;
    ofn.lpstrInitialDir = init_dir;
    ofn.lpstrTitle      = title;
    ofn.Flags           = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    return GetOpenFileNameA(&ofn) ? 1 : 0;
}

static HWND media_ctrl(int id) {
    HWND h;
    int i;
    if (!g_media_hwnd) return NULL;
    h = GetDlgItem(g_media_hwnd, id);
    if (h) return h;
    for (i = 0; i < 5; i++) {
        if (g_media_pages[i]) {
            h = GetDlgItem(g_media_pages[i], id);
            if (h) return h;
        }
    }
    return NULL;
}

static void media_set_text(int id, const char *s) {
    HWND h = media_ctrl(id);
    if (h) SetWindowTextA(h, s ? s : "");
}

static void media_get_text(int id, char *buf, int cap) {
    HWND h = media_ctrl(id);
    if (!buf || cap <= 0) return;
    buf[0] = '\0';
    if (h) GetWindowTextA(h, buf, cap);
}

static int media_is_checked(int id) {
    HWND h = media_ctrl(id);
    return (h && SendMessageA(h, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
}

static LRESULT CALLBACK media_page_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_COMMAND || msg == WM_NOTIFY) {
        HWND parent = GetParent(hwnd);
        if (parent) return SendMessageA(parent, msg, wp, lp);
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static void media_update_hd_buttons(HWND hwnd) {
    HWND hlv = media_ctrl(IDC_MD_HD_LIST);
    int sel = hlv ? (int)SendMessageA(hlv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED) : -1;
    int valid = (sel >= 0 && sel < (int)g_media_hdrive_cnt);
    int mounted = (valid && g_media_hdrives[sel].mounted != 0u);
    (void)hwnd;
    EnableWindow(media_ctrl(IDC_MD_HD_MOUNT), valid && !mounted);
    EnableWindow(media_ctrl(IDC_MD_HD_EJECT), mounted);
    EnableWindow(media_ctrl(IDC_MD_HD_OPEN),  mounted && g_media_hdrives[sel].drive_letter >= 'E');
}

static void media_update_nd_buttons(HWND hwnd) {
    HWND hlv = media_ctrl(IDC_MD_ND_LIST);
    HWND hproto = media_ctrl(IDC_MD_ND_PROTO);
    int sel = hlv ? (int)SendMessageA(hlv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED) : -1;
    int valid = (sel >= 0 && sel < (int)g_media_ndrive_cnt && g_media_ndrives[sel].mounted != 0u);
    int is_nfs = (hproto && (int)SendMessageA(hproto, CB_GETCURSEL, 0, 0) == 1);
    (void)hwnd;

    EnableWindow(media_ctrl(IDC_MD_ND_EJECT), valid);
    EnableWindow(media_ctrl(IDC_MD_ND_OPEN),  valid && g_media_ndrives[sel].drive_letter >= 'E');
    EnableWindow(media_ctrl(IDC_MD_ND_USER),  !is_nfs);
    EnableWindow(media_ctrl(IDC_MD_ND_PASS),  !is_nfs);
    EnableWindow(media_ctrl(IDC_MD_ND_DOM),   !is_nfs);
    EnableWindow(media_ctrl(IDC_MD_ND_CONNECT), g_media_ndrive_cnt < TMEDIA_MAX_NDRIVES);

    if (is_nfs) {
        media_set_text(IDC_MD_ND_HINT,
                       "NFS format: server:/export/path (mounts with soft timeouts; auth uses NFS export rules).");
    } else {
        media_set_text(IDC_MD_ND_HINT,
                       "SMB format: \\\\server\\share (leave User blank for guest access; passwords are never saved).");
    }
}

static void media_update_vd_buttons(HWND hwnd) {
    HWND hlv = media_ctrl(IDC_MD_VD_LIST);
    int sel = hlv ? (int)SendMessageA(hlv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED) : -1;
    int valid = (sel >= 0 && sel < (int)g_media_vdisk_cnt);
    (void)hwnd;
    EnableWindow(media_ctrl(IDC_MD_VD_DETACH), valid);
    EnableWindow(media_ctrl(IDC_MD_VD_ATTACH), g_media_vdisk_cnt < TMEDIA_MAX_VDISKS);
    EnableWindow(media_ctrl(IDC_MD_VD_CREATE), g_media_vdisk_cnt < TMEDIA_MAX_VDISKS);
    ShowWindow(media_ctrl(IDC_MD_VD_REBOOT),
               (g_media_tab == 4 && g_media_state.vdisk_reboot_req) ? SW_SHOW : SW_HIDE);
}

static void media_apply_tab(HWND hwnd, int tab) {
    HWND htab;
    int i;
    if (tab < 0 || tab > 4) tab = 0;
    g_media_tab = tab;
    htab = GetDlgItem(hwnd, IDC_MD_TAB);
    if (htab) SendMessageA(htab, TCM_SETCURSEL, (WPARAM)tab, 0);

    /* Each tab is an opaque child page container placed strictly inside TCM_ADJUSTRECT above htab */
    for (i = 0; i < 5; i++) {
        if (g_media_pages[i]) {
            ShowWindow(g_media_pages[i], (i == tab) ? SW_SHOW : SW_HIDE);
        }
    }
    if (htab) {
        SetWindowPos(htab, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }

    media_update_hd_buttons(hwnd);
    media_update_nd_buttons(hwnd);
    media_update_vd_buttons(hwnd);

    if (g_media_pages[tab]) {
        RedrawWindow(g_media_pages[tab], NULL, NULL,
                     RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    }
}

static void media_refresh_ui(void) {
    HWND hlv;
    char buf[224], szs[32];
    int i, prev_hd = -1, prev_vd = -1;

    if (!g_media_hwnd || !IsWindow(g_media_hwnd)) return;

    /* Tab 0: CD/DVD (D:) */
    if (g_media_state.cd_inserted && g_media_state.cd_label[0]) {
        media_set_text(IDC_MD_CD_CUR, g_media_state.cd_label);
    } else {
        media_set_text(IDC_MD_CD_CUR, "(Empty - no disc inserted)");
    }
    EnableWindow(media_ctrl(IDC_MD_CD_PHYS),  g_media_state.cd_phys_avail != 0u);
    EnableWindow(media_ctrl(IDC_MD_CD_EJECT), g_media_state.cd_inserted != 0u);
    EnableWindow(media_ctrl(IDC_MD_CD_OPEN),  g_media_state.cd_inserted != 0u);
    if (g_media_state.cd_phys_avail && g_media_state.cd_phys_dev[0]) {
        s_copy(buf, "Host physical optical drive detected: ", sizeof(buf));
        s_cat(buf, g_media_state.cd_phys_dev, sizeof(buf));
        media_set_text(IDC_MD_CD_PHYSLBL, buf);
    } else {
        media_set_text(IDC_MD_CD_PHYSLBL, "No physical host CD/DVD drive (/dev/sr*) detected.");
    }

    /* Tab 1: Floppy (A:) */
    if (g_media_state.flp_inserted && g_media_state.flp_label[0]) {
        s_copy(buf, g_media_state.flp_label, sizeof(buf));
        s_cat(buf, g_media_state.flp_ro ? "  [Read-Only]" : "  [Read-Write]", sizeof(buf));
        media_set_text(IDC_MD_FLP_CUR, buf);
    } else {
        media_set_text(IDC_MD_FLP_CUR, "(Empty - no floppy inserted)");
    }
    EnableWindow(media_ctrl(IDC_MD_FLP_EJECT), g_media_state.flp_inserted != 0u);
    EnableWindow(media_ctrl(IDC_MD_FLP_OPEN),  g_media_state.flp_inserted != 0u);

    /* Tab 2: Host Drives */
    hlv = media_ctrl(IDC_MD_HD_LIST);
    if (hlv) {
        prev_hd = (int)SendMessageA(hlv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
        SendMessageA(hlv, WM_SETREDRAW, FALSE, 0);
        SendMessageA(hlv, LVM_DELETEALLITEMS, 0, 0);
        for (i = 0; i < (int)g_media_hdrive_cnt; i++) {
            const tray_media_hdrive_t *d = &g_media_hdrives[i];
            LVITEMA lvi;
            char col_drv[8], col_dev[36], col_st[64];
            if (d->mounted && d->drive_letter >= 'E' && d->drive_letter <= 'Z') {
                col_drv[0] = d->drive_letter; col_drv[1] = ':'; col_drv[2] = '\0';
            } else {
                s_copy(col_drv, "-", sizeof(col_drv));
            }
            s_copy(col_dev, d->dev, sizeof(col_dev));
            if (d->removable) s_cat(col_dev, " [USB]", sizeof(col_dev));
            media_format_size_mb(d->size_mb, szs, sizeof(szs));
            s_copy(col_st, szs, sizeof(col_st));
            if (d->mounted) {
                s_cat(col_st, d->readonly ? "  Mounted (RO)" : "  Mounted (RW)", sizeof(col_st));
            } else {
                s_cat(col_st, "  Not mounted", sizeof(col_st));
            }

            m_zero(&lvi, sizeof(lvi));
            lvi.mask    = LVIF_TEXT;
            lvi.iItem   = i;
            lvi.pszText = col_drv;
            SendMessageA(hlv, LVM_INSERTITEMA, 0, (LPARAM)&lvi);

            lvi.iSubItem = 1; lvi.pszText = col_dev;
            SendMessageA(hlv, LVM_SETITEMTEXTA, (WPARAM)i, (LPARAM)&lvi);
            lvi.iSubItem = 2; lvi.pszText = (char *)d->label;
            SendMessageA(hlv, LVM_SETITEMTEXTA, (WPARAM)i, (LPARAM)&lvi);
            lvi.iSubItem = 3; lvi.pszText = (char *)d->fs;
            SendMessageA(hlv, LVM_SETITEMTEXTA, (WPARAM)i, (LPARAM)&lvi);
            lvi.iSubItem = 4; lvi.pszText = col_st;
            SendMessageA(hlv, LVM_SETITEMTEXTA, (WPARAM)i, (LPARAM)&lvi);
        }
        if (prev_hd >= 0 && prev_hd < (int)g_media_hdrive_cnt) {
            LVITEMA sel_i;
            m_zero(&sel_i, sizeof(sel_i));
            sel_i.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
            sel_i.state     = LVIS_SELECTED | LVIS_FOCUSED;
            SendMessageA(hlv, LVM_SETITEMSTATE, (WPARAM)prev_hd, (LPARAM)&sel_i);
        }
        SendMessageA(hlv, WM_SETREDRAW, TRUE, 0);
        RedrawWindow(hlv, NULL, NULL, RDW_ERASE | RDW_FRAME | RDW_INVALIDATE | RDW_ALLCHILDREN);
    }

    /* Tab 3: Network Drives (SMB / NFS) */
    hlv = media_ctrl(IDC_MD_ND_LIST);
    if (hlv) {
        int prev_nd = (int)SendMessageA(hlv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
        SendMessageA(hlv, WM_SETREDRAW, FALSE, 0);
        SendMessageA(hlv, LVM_DELETEALLITEMS, 0, 0);
        for (i = 0; i < (int)g_media_ndrive_cnt; i++) {
            const tray_media_ndrive_t *nd = &g_media_ndrives[i];
            LVITEMA lvi;
            char col_drv[8], col_st[32];
            if (nd->mounted && nd->drive_letter >= 'E' && nd->drive_letter <= 'Z') {
                col_drv[0] = nd->drive_letter; col_drv[1] = ':'; col_drv[2] = '\0';
            } else {
                s_copy(col_drv, "-", sizeof(col_drv));
            }
            s_copy(col_st, nd->readonly ? "Connected (RO)" : "Connected (RW)", sizeof(col_st));

            m_zero(&lvi, sizeof(lvi));
            lvi.mask    = LVIF_TEXT;
            lvi.iItem   = i;
            lvi.pszText = col_drv;
            SendMessageA(hlv, LVM_INSERTITEMA, 0, (LPARAM)&lvi);

            lvi.iSubItem = 1; lvi.pszText = (char *)nd->proto;
            SendMessageA(hlv, LVM_SETITEMTEXTA, (WPARAM)i, (LPARAM)&lvi);
            lvi.iSubItem = 2; lvi.pszText = (char *)nd->target;
            SendMessageA(hlv, LVM_SETITEMTEXTA, (WPARAM)i, (LPARAM)&lvi);
            lvi.iSubItem = 3; lvi.pszText = col_st;
            SendMessageA(hlv, LVM_SETITEMTEXTA, (WPARAM)i, (LPARAM)&lvi);
        }
        if (prev_nd >= 0 && prev_nd < (int)g_media_ndrive_cnt) {
            LVITEMA sel_i;
            m_zero(&sel_i, sizeof(sel_i));
            sel_i.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
            sel_i.state     = LVIS_SELECTED | LVIS_FOCUSED;
            SendMessageA(hlv, LVM_SETITEMSTATE, (WPARAM)prev_nd, (LPARAM)&sel_i);
        }
        SendMessageA(hlv, WM_SETREDRAW, TRUE, 0);
        RedrawWindow(hlv, NULL, NULL, RDW_ERASE | RDW_FRAME | RDW_INVALIDATE | RDW_ALLCHILDREN);
    }
    if (g_media_state.cifs_avail && g_media_state.nfs_avail) {
        media_set_text(IDC_MD_ND_AVAIL, "Host mount helpers: SMB (cifs) + NFS ready");
    } else if (g_media_state.cifs_avail) {
        media_set_text(IDC_MD_ND_AVAIL, "SMB ready (install nfs-common for NFS)");
    } else if (g_media_state.nfs_avail) {
        media_set_text(IDC_MD_ND_AVAIL, "NFS ready (install cifs-utils for SMB)");
    } else {
        media_set_text(IDC_MD_ND_AVAIL, "Install cifs-utils / nfs-common on host");
    }

    /* Tab 4: Virtual Hard Disks */
    hlv = media_ctrl(IDC_MD_VD_LIST);
    if (hlv) {
        prev_vd = (int)SendMessageA(hlv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
        SendMessageA(hlv, WM_SETREDRAW, FALSE, 0);
        SendMessageA(hlv, LVM_DELETEALLITEMS, 0, 0);
        for (i = 0; i < (int)g_media_vdisk_cnt; i++) {
            const tray_media_vdisk_t *v = &g_media_vdisks[i];
            LVITEMA lvi;
            char col_id[16], col_st[40];
            s_copy(col_id, "ID ", sizeof(col_id));
            s_cat_u32(col_id, v->scsi_id, sizeof(col_id));
            media_format_size_mb(v->size_mb, szs, sizeof(szs));
            s_copy(col_st, v->active_in_vm ? "Active" : "Pending Restart", sizeof(col_st));
            if (v->readonly) s_cat(col_st, " (RO)", sizeof(col_st));

            m_zero(&lvi, sizeof(lvi));
            lvi.mask    = LVIF_TEXT;
            lvi.iItem   = i;
            lvi.pszText = col_id;
            SendMessageA(hlv, LVM_INSERTITEMA, 0, (LPARAM)&lvi);

            lvi.iSubItem = 1; lvi.pszText = (char *)v->path;
            SendMessageA(hlv, LVM_SETITEMTEXTA, (WPARAM)i, (LPARAM)&lvi);
            lvi.iSubItem = 2; lvi.pszText = (char *)v->format;
            SendMessageA(hlv, LVM_SETITEMTEXTA, (WPARAM)i, (LPARAM)&lvi);
            lvi.iSubItem = 3; lvi.pszText = szs;
            SendMessageA(hlv, LVM_SETITEMTEXTA, (WPARAM)i, (LPARAM)&lvi);
            lvi.iSubItem = 4; lvi.pszText = col_st;
            SendMessageA(hlv, LVM_SETITEMTEXTA, (WPARAM)i, (LPARAM)&lvi);
        }
        if (prev_vd >= 0 && prev_vd < (int)g_media_vdisk_cnt) {
            LVITEMA sel_i;
            m_zero(&sel_i, sizeof(sel_i));
            sel_i.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
            sel_i.state     = LVIS_SELECTED | LVIS_FOCUSED;
            SendMessageA(hlv, LVM_SETITEMSTATE, (WPARAM)prev_vd, (LPARAM)&sel_i);
        }
        SendMessageA(hlv, WM_SETREDRAW, TRUE, 0);
        RedrawWindow(hlv, NULL, NULL, RDW_ERASE | RDW_FRAME | RDW_INVALIDATE | RDW_ALLCHILDREN);
    }

    if (g_media_state.default_disk_dir[0]) {
        s_copy(buf, "Saved in host disk directory: ", sizeof(buf));
        s_cat(buf, g_media_state.default_disk_dir, sizeof(buf));
        media_set_text(IDC_MD_VD_HINT, buf);
    }
    if (g_media_state.vdisk_reboot_req) {
        media_set_text(IDC_MD_VD_NOTE,
                       "Pending virtual disk change detected! Click \"Restart Win98 Now\" so Windows 98 detects the updated SCSI disks.");
    } else {
        media_set_text(IDC_MD_VD_NOTE,
                       "Extra virtual hard disks attach on VirtIO-SCSI targets 2..7 (restart Win98 after adding/removing; partition new disks with FDISK).");
    }

    media_update_hd_buttons(g_media_hwnd);
    media_update_nd_buttons(g_media_hwnd);
    media_update_vd_buttons(g_media_hwnd);
}

static void media_handle_state(const uint8_t *buf, uint32_t len) {
    const tray_media_state_t *st;
    uint8_t hc, vc, nc;
    uint32_t need;

    if (len < sizeof(tray_media_state_t)) return;
    st = (const tray_media_state_t *)buf;
    hc = st->hdrive_count;
    vc = st->vdisk_count;
    nc = st->ndrive_count;
    if (hc > TMEDIA_MAX_HDRIVES) hc = TMEDIA_MAX_HDRIVES;
    if (vc > TMEDIA_MAX_VDISKS)  vc = TMEDIA_MAX_VDISKS;
    if (nc > TMEDIA_MAX_NDRIVES) nc = TMEDIA_MAX_NDRIVES;
    need = (uint32_t)sizeof(tray_media_state_t) +
           (uint32_t)hc * (uint32_t)sizeof(tray_media_hdrive_t) +
           (uint32_t)vc * (uint32_t)sizeof(tray_media_vdisk_t) +
           (uint32_t)nc * (uint32_t)sizeof(tray_media_ndrive_t);
    if (len < need) return;

    m_copy(&g_media_state, st, sizeof(g_media_state));
    g_media_hdrive_cnt = hc;
    g_media_vdisk_cnt  = vc;
    g_media_ndrive_cnt = nc;
    if (hc > 0) {
        m_copy(g_media_hdrives, buf + sizeof(tray_media_state_t),
               (size_t)hc * sizeof(tray_media_hdrive_t));
    }
    if (vc > 0) {
        m_copy(g_media_vdisks,
               buf + sizeof(tray_media_state_t) + (size_t)hc * sizeof(tray_media_hdrive_t),
               (size_t)vc * sizeof(tray_media_vdisk_t));
    }
    if (nc > 0) {
        m_copy(g_media_ndrives,
               buf + sizeof(tray_media_state_t) +
               (size_t)hc * sizeof(tray_media_hdrive_t) +
               (size_t)vc * sizeof(tray_media_vdisk_t),
               (size_t)nc * sizeof(tray_media_ndrive_t));
    }

    media_sync_host_drive_letters();
    media_refresh_ui();
}

static LRESULT CALLBACK media_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_NOTIFY: {
            const NMHDR *nh = (const NMHDR *)lp;
            if (nh && nh->idFrom == IDC_MD_TAB && nh->code == TCN_SELCHANGE) {
                int sel = (int)SendDlgItemMessageA(hwnd, IDC_MD_TAB, TCM_GETCURSEL, 0, 0);
                media_apply_tab(hwnd, sel);
                return 0;
            }
            if (nh && nh->idFrom == IDC_MD_HD_LIST) {
                if (nh->code == LVN_ITEMCHANGED) {
                    media_update_hd_buttons(hwnd);
                    return 0;
                }
                if (nh->code == NM_DBLCLK) {
                    HWND hlv = media_ctrl(IDC_MD_HD_LIST);
                    int sel = hlv ? (int)SendMessageA(hlv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED) : -1;
                    if (sel >= 0 && sel < (int)g_media_hdrive_cnt &&
                        g_media_hdrives[sel].mounted && g_media_hdrives[sel].drive_letter >= 'E') {
                        char root_p[4];
                        root_p[0] = g_media_hdrives[sel].drive_letter;
                        root_p[1] = ':'; root_p[2] = '\\'; root_p[3] = '\0';
                        ShellExecuteA(NULL, "open", root_p, NULL, NULL, SW_SHOWNORMAL);
                    }
                    return 0;
                }
            }
            if (nh && nh->idFrom == IDC_MD_ND_LIST) {
                if (nh->code == LVN_ITEMCHANGED) {
                    media_update_nd_buttons(hwnd);
                    return 0;
                }
                if (nh->code == NM_DBLCLK) {
                    HWND hlv = media_ctrl(IDC_MD_ND_LIST);
                    int sel = hlv ? (int)SendMessageA(hlv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED) : -1;
                    if (sel >= 0 && sel < (int)g_media_ndrive_cnt &&
                        g_media_ndrives[sel].mounted && g_media_ndrives[sel].drive_letter >= 'E') {
                        char root_p[4];
                        root_p[0] = g_media_ndrives[sel].drive_letter;
                        root_p[1] = ':'; root_p[2] = '\\'; root_p[3] = '\0';
                        ShellExecuteA(NULL, "open", root_p, NULL, NULL, SW_SHOWNORMAL);
                    }
                    return 0;
                }
            }
            if (nh && nh->idFrom == IDC_MD_VD_LIST && nh->code == LVN_ITEMCHANGED) {
                media_update_vd_buttons(hwnd);
                return 0;
            }
            break;
        }
        case WM_COMMAND: {
            WORD id = LOWORD(wp);
            if (id == IDC_MD_CLOSE || id == IDCANCEL) {
                ShowWindow(hwnd, SW_HIDE);
                return 0;
            }
            if (id == IDC_MD_REFRESH || id == IDC_MD_HD_REFRESH || id == IDC_MD_ND_REFRESH) {
                SetDlgItemTextA(hwnd, IDC_MD_STATUS, "Refreshing drives & media...");
                media_send_req(TMEDIA_REFRESH, 0, 0, "", "");
                return 0;
            }
            if (id == IDC_MD_ND_PROTO && HIWORD(wp) == CBN_SELCHANGE) {
                media_update_nd_buttons(hwnd);
                return 0;
            }
            /* Tab 0: CD/DVD */
            if (id == IDC_MD_CD_MOUNT) {
                char path[260];
                if (media_pick_open_file(hwnd, "Select CD/DVD Disc Image (.iso)",
                                         "Disc Images (*.iso)\0*.iso\0All Files (*.*)\0*.*\0",
                                         "L:\\", path, sizeof(path))) {
                    SetDlgItemTextA(hwnd, IDC_MD_STATUS, "Mounting disc image to Virtual CD (D:)...");
                    media_send_req(TMEDIA_CD_MOUNT, 0, 0, "", path);
                }
                return 0;
            }
            if (id == IDC_MD_CD_PHYS) {
                SetDlgItemTextA(hwnd, IDC_MD_STATUS, "Attaching host physical CD/DVD drive...");
                media_send_req(TMEDIA_CD_PHYS, 0, 0, "", "");
                return 0;
            }
            if (id == IDC_MD_CD_EJECT) {
                SetDlgItemTextA(hwnd, IDC_MD_STATUS, "Ejecting Virtual CD (D:)...");
                media_send_req(TMEDIA_CD_EJECT, 0, 0, "", "");
                return 0;
            }
            if (id == IDC_MD_CD_OPEN) {
                ShellExecuteA(NULL, "open", "D:\\", NULL, NULL, SW_SHOWNORMAL);
                return 0;
            }
            /* Tab 1: Floppy */
            if (id == IDC_MD_FLP_MOUNT) {
                char path[260];
                if (media_pick_open_file(hwnd, "Select Floppy Disk Image (.img / .ima / .flp)",
                                         "Floppy Images (*.img;*.ima;*.flp)\0*.img;*.ima;*.flp\0All Files (*.*)\0*.*\0",
                                         "L:\\", path, sizeof(path))) {
                    uint8_t fl = media_is_checked(IDC_MD_FLP_RO) ? TMEDIA_FLAG_RO : 0u;
                    SetDlgItemTextA(hwnd, IDC_MD_STATUS, "Inserting floppy image into A:...");
                    media_send_req(TMEDIA_FLP_MOUNT, fl, 0, "", path);
                }
                return 0;
            }
            if (id == IDC_MD_FLP_EJECT) {
                SetDlgItemTextA(hwnd, IDC_MD_STATUS, "Ejecting Floppy (A:)...");
                media_send_req(TMEDIA_FLP_EJECT, 0, 0, "", "");
                return 0;
            }
            if (id == IDC_MD_FLP_OPEN) {
                ShellExecuteA(NULL, "open", "A:\\", NULL, NULL, SW_SHOWNORMAL);
                return 0;
            }
            /* Tab 2: Host Drives */
            if (id == IDC_MD_HD_MOUNT) {
                HWND hlv = media_ctrl(IDC_MD_HD_LIST);
                int sel = hlv ? (int)SendMessageA(hlv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED) : -1;
                if (sel >= 0 && sel < (int)g_media_hdrive_cnt && !g_media_hdrives[sel].mounted) {
                    char ltr = media_pick_free_drive_letter();
                    uint8_t fl = media_is_checked(IDC_MD_HD_RO) ? TMEDIA_FLAG_RO : 0u;
                    if (!ltr) {
                        SetDlgItemTextA(hwnd, IDC_MD_STATUS, "No free Windows 98 drive letters available.");
                        return 0;
                    }
                    SetDlgItemTextA(hwnd, IDC_MD_STATUS, "Mounting host partition...");
                    media_send_req(TMEDIA_HDRV_MOUNT, fl, (uint32_t)(unsigned char)ltr,
                                   g_media_hdrives[sel].dev, g_media_hdrives[sel].label);
                }
                return 0;
            }
            if (id == IDC_MD_HD_EJECT) {
                HWND hlv = media_ctrl(IDC_MD_HD_LIST);
                int sel = hlv ? (int)SendMessageA(hlv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED) : -1;
                if (sel >= 0 && sel < (int)g_media_hdrive_cnt && g_media_hdrives[sel].mounted) {
                    const tray_media_hdrive_t *d = &g_media_hdrives[sel];
                    if (d->drive_letter >= 'E' && d->drive_letter <= 'Z') {
                        char local[4], root_p[4];
                        unsigned rc;
                        local[0] = d->drive_letter; local[1] = ':'; local[2] = '\0';
                        root_p[0] = d->drive_letter; root_p[1] = ':'; root_p[2] = '\\'; root_p[3] = '\0';
                        rc = ifs_disconnect_viofs_drive(d->drive_letter);
                        if (rc != 0u && rc != ERROR_NOT_CONNECTED && rc != ERROR_INVALID_DRIVE &&
                            rc != ERROR_FILE_NOT_FOUND) {
                            char err[160];
                            s_copy(err, "Cannot disconnect ", sizeof(err));
                            s_cat(err, local, sizeof(err));
                            s_cat(err, "\\ - close open files or folders on that drive first.", sizeof(err));
                            SetDlgItemTextA(hwnd, IDC_MD_STATUS, err);
                            return 0;
                        }
                        SHChangeNotify(SHCNE_DRIVEREMOVED, SHCNF_PATHA, root_p, NULL);
                        PostMessageA(HWND_BROADCAST, WM_DEVICECHANGE, DBT_DEVNODES_CHANGED, 0);
                    }
                    SetDlgItemTextA(hwnd, IDC_MD_STATUS, "Flushing & safely ejecting host drive...");
                    media_send_req(TMEDIA_HDRV_UNMOUNT, 0, 0, d->share[0] ? d->share : d->dev, "");
                }
                return 0;
            }
            if (id == IDC_MD_HD_OPEN) {
                HWND hlv = media_ctrl(IDC_MD_HD_LIST);
                int sel = hlv ? (int)SendMessageA(hlv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED) : -1;
                if (sel >= 0 && sel < (int)g_media_hdrive_cnt &&
                    g_media_hdrives[sel].mounted && g_media_hdrives[sel].drive_letter >= 'E') {
                    char root_p[4];
                    root_p[0] = g_media_hdrives[sel].drive_letter;
                    root_p[1] = ':'; root_p[2] = '\\'; root_p[3] = '\0';
                    ShellExecuteA(NULL, "open", root_p, NULL, NULL, SW_SHOWNORMAL);
                }
                return 0;
            }
            /* Tab 3: Network Drives (SMB / NFS) */
            if (id == IDC_MD_ND_CONNECT) {
                char path[260], user[64], pass[64], dom[32], dtxt[16];
                HWND hproto = media_ctrl(IDC_MD_ND_PROTO);
                HWND hdrv   = media_ctrl(IDC_MD_ND_DRV);
                int is_nfs = (hproto && (int)SendMessageA(hproto, CB_GETCURSEL, 0, 0) == 1);
                int dsel   = hdrv ? (int)SendMessageA(hdrv, CB_GETCURSEL, 0, 0) : 0;
                uint8_t fl = media_is_checked(IDC_MD_ND_RO) ? TMEDIA_FLAG_RO : 0u;
                char ltr = 0;

                if (is_nfs) fl |= TMEDIA_FLAG_NFS;
                path[0] = user[0] = pass[0] = dom[0] = '\0';
                media_get_text(IDC_MD_ND_PATH, path, sizeof(path));
                if (!path[0]) {
                    SetDlgItemTextA(hwnd, IDC_MD_STATUS,
                                    is_nfs ? "Enter an NFS export path (e.g. 10.0.0.5:/export/share)."
                                           : "Enter an SMB share path (e.g. \\\\10.0.0.5\\Media).");
                    return 0;
                }
                if (!is_nfs) {
                    media_get_text(IDC_MD_ND_USER, user, sizeof(user));
                    media_get_text(IDC_MD_ND_PASS, pass, sizeof(pass));
                    media_get_text(IDC_MD_ND_DOM,  dom,  sizeof(dom));
                }
                if (dsel > 0 && hdrv) {
                    dtxt[0] = '\0';
                    SendMessageA(hdrv, CB_GETLBTEXT, (WPARAM)dsel, (LPARAM)dtxt);
                    if (dtxt[0] >= 'E' && dtxt[0] <= 'Z') ltr = dtxt[0];
                }
                if (!ltr) ltr = media_pick_free_drive_letter();
                if (!ltr) {
                    SetDlgItemTextA(hwnd, IDC_MD_STATUS, "No free Windows 98 drive letters available.");
                    return 0;
                }
                SetDlgItemTextA(hwnd, IDC_MD_STATUS,
                                is_nfs ? "Connecting NFS network share..." : "Connecting SMB network share...");
                media_send_req_auth(TMEDIA_NDRV_MOUNT, fl, (uint32_t)(unsigned char)ltr,
                                    "", path, user, pass, dom);
                /* Clear password field from Win32 edit control immediately */
                media_set_text(IDC_MD_ND_PASS, "");
                m_zero(pass, sizeof(pass));
                return 0;
            }
            if (id == IDC_MD_ND_EJECT) {
                HWND hlv = media_ctrl(IDC_MD_ND_LIST);
                int sel = hlv ? (int)SendMessageA(hlv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED) : -1;
                if (sel >= 0 && sel < (int)g_media_ndrive_cnt && g_media_ndrives[sel].mounted) {
                    const tray_media_ndrive_t *nd = &g_media_ndrives[sel];
                    if (nd->drive_letter >= 'E' && nd->drive_letter <= 'Z') {
                        char local[4], root_p[4];
                        unsigned rc;
                        local[0] = nd->drive_letter; local[1] = ':'; local[2] = '\0';
                        root_p[0] = nd->drive_letter; root_p[1] = ':'; root_p[2] = '\\'; root_p[3] = '\0';
                        rc = ifs_disconnect_viofs_drive(nd->drive_letter);
                        if (rc != 0u && rc != ERROR_NOT_CONNECTED && rc != ERROR_INVALID_DRIVE &&
                            rc != ERROR_FILE_NOT_FOUND) {
                            char err[160];
                            s_copy(err, "Cannot disconnect ", sizeof(err));
                            s_cat(err, local, sizeof(err));
                            s_cat(err, "\\ - close open files or folders on that network drive first.", sizeof(err));
                            SetDlgItemTextA(hwnd, IDC_MD_STATUS, err);
                            return 0;
                        }
                        media_clear_net_drive_icon(nd->drive_letter);
                        SHChangeNotify(SHCNE_DRIVEREMOVED, SHCNF_PATHA, root_p, NULL);
                        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
                        PostMessageA(HWND_BROADCAST, WM_DEVICECHANGE, DBT_DEVNODES_CHANGED, 0);
                    }
                    SetDlgItemTextA(hwnd, IDC_MD_STATUS, "Disconnecting network share...");
                    media_send_req(TMEDIA_NDRV_UNMOUNT, 0, 0, nd->share, "");
                }
                return 0;
            }
            if (id == IDC_MD_ND_OPEN) {
                HWND hlv = media_ctrl(IDC_MD_ND_LIST);
                int sel = hlv ? (int)SendMessageA(hlv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED) : -1;
                if (sel >= 0 && sel < (int)g_media_ndrive_cnt &&
                    g_media_ndrives[sel].mounted && g_media_ndrives[sel].drive_letter >= 'E') {
                    char root_p[4];
                    root_p[0] = g_media_ndrives[sel].drive_letter;
                    root_p[1] = ':'; root_p[2] = '\\'; root_p[3] = '\0';
                    ShellExecuteA(NULL, "open", root_p, NULL, NULL, SW_SHOWNORMAL);
                }
                return 0;
            }
            /* Tab 4: Virtual Disks */
            if (id == IDC_MD_VD_ATTACH) {
                char path[260];
                if (media_pick_open_file(hwnd, "Attach Existing Virtual Hard Disk",
                                         "Virtual Disks (*.qcow2;*.raw;*.img;*.vhd;*.vmdk)\0*.qcow2;*.raw;*.img;*.vhd;*.vmdk\0All Files (*.*)\0*.*\0",
                                         "L:\\", path, sizeof(path))) {
                    uint8_t fl = media_is_checked(IDC_MD_VD_RO) ? TMEDIA_FLAG_RO : 0u;
                    SetDlgItemTextA(hwnd, IDC_MD_STATUS, "Attaching virtual hard disk...");
                    media_send_req(TMEDIA_VDISK_ATTACH, fl, 0, "", path);
                }
                return 0;
            }
            if (id == IDC_MD_VD_DETACH) {
                HWND hlv = media_ctrl(IDC_MD_VD_LIST);
                int sel = hlv ? (int)SendMessageA(hlv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED) : -1;
                if (sel >= 0 && sel < (int)g_media_vdisk_cnt) {
                    SetDlgItemTextA(hwnd, IDC_MD_STATUS, "Detaching virtual hard disk...");
                    media_send_req(TMEDIA_VDISK_DETACH, 0, (uint32_t)sel, "", "");
                }
                return 0;
            }
            if (id == IDC_MD_VD_CREATE) {
                char dname[128];
                HWND hsz = media_ctrl(IDC_MD_VD_SIZE);
                int sidx = hsz ? (int)SendMessageA(hsz, CB_GETCURSEL, 0, 0) : 3;
                uint32_t gb = (sidx >= 0 && sidx < (int)(sizeof(k_vdisk_sizes_gb) / sizeof(k_vdisk_sizes_gb[0])))
                              ? k_vdisk_sizes_gb[sidx] : 16u;
                media_get_text(IDC_MD_VD_NAME, dname, sizeof(dname));
                if (!dname[0]) {
                    SetDlgItemTextA(hwnd, IDC_MD_STATUS, "Please enter a name for the new virtual disk.");
                    return 0;
                }
                SetDlgItemTextA(hwnd, IDC_MD_STATUS, "Creating new QCOW2 virtual hard disk...");
                media_send_req(TMEDIA_VDISK_CREATE, 0, gb, "", dname);
                return 0;
            }
            if (id == IDC_MD_VD_REBOOT) {
                if (MessageBoxA(hwnd,
                                "Restart Windows 98 SE now to activate the updated virtual hard disks?",
                                "Drives & Media", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                    ExitWindowsEx(EWX_REBOOT, 0);
                }
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            ShowWindow(hwnd, SW_HIDE);
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static void add_lv_col(HWND hlv, int idx, const char *title, int width) {
    LVCOLUMNA lvc;
    m_zero(&lvc, sizeof(lvc));
    lvc.mask    = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
    lvc.fmt     = LVCFMT_LEFT;
    lvc.cx      = width;
    lvc.pszText = (char *)title;
    SendMessageA(hlv, LVM_INSERTCOLUMNA, (WPARAM)idx, (LPARAM)&lvc);
}

static void show_media_dialog(void) {
    if (!g_media_hwnd || !IsWindow(g_media_hwnd)) {
        RECT wr, trc;
        DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
        int sw, sh, dw, dh, px, py, pw, ph;
        HWND htab, hlv, hcmb, pg;
        TCITEMA tci;
        size_t i;
        char c;
        static const char *k_tabs[5] = {
            "CD/DVD (D:)", "Floppy (A:)", "Host Drives", "Network Drives", "Virtual Disks"
        };
        static const char *k_sz_labels[] = { "2 GB", "4 GB", "8 GB", "16 GB", "32 GB", "64 GB", "128 GB" };

        wr.left = 0; wr.top = 0; wr.right = MEDIA_CLIENT_W; wr.bottom = MEDIA_CLIENT_H;
        AdjustWindowRectEx(&wr, style, FALSE, 0);
        dw = wr.right - wr.left;
        dh = wr.bottom - wr.top;
        sw = GetSystemMetrics(SM_CXSCREEN);
        sh = GetSystemMetrics(SM_CYSCREEN);

        g_media_hwnd = CreateWindowExA(
            0, "Win98PortalMediaDlg", "Drives & Media Properties",
            style, (sw - dw) / 2, (sh - dh) / 2, dw, dh,
            NULL, NULL, g_hinst, NULL
        );
        if (!g_media_hwnd) return;

        /* Tab Control (pushed to HWND_BOTTOM behind opaque per-tab page containers) */
        htab = add_ctrl(g_media_hwnd, 0, WC_TABCONTROLA, "",
                        TCS_TABS | WS_CLIPSIBLINGS | WS_TABSTOP,
                        10, 10, 536, 324, IDC_MD_TAB, g_font_ui);
        for (i = 0; i < 5; i++) {
            m_zero(&tci, sizeof(tci));
            tci.mask    = TCIF_TEXT;
            tci.pszText = (char *)k_tabs[i];
            SendMessageA(htab, TCM_INSERTITEMA, (WPARAM)i, (LPARAM)&tci);
        }

        /* Compute exact interior page rect inside Tab Control so 3D tab frame is untouched */
        trc.left = 10; trc.top = 10; trc.right = 10 + 536; trc.bottom = 10 + 324;
        SendMessageA(htab, TCM_ADJUSTRECT, FALSE, (LPARAM)&trc);
        px = trc.left;
        py = trc.top;
        pw = trc.right - trc.left;
        ph = trc.bottom - trc.top;

        /* Create 5 opaque PropertySheet-style child page containers ABOVE htab in Z-order.
         * Because htab is at HWND_BOTTOM with WS_CLIPSIBLINGS and each page is opaque with
         * WS_CLIPSIBLINGS, htab NEVER overpaints ListViews, sunken borders, or groupboxes! */
        for (i = 0; i < 5; i++) {
            g_media_pages[i] = CreateWindowExA(
                WS_EX_CONTROLPARENT, "Win98PortalMediaPage", "",
                WS_CHILD | WS_CLIPSIBLINGS,
                px, py, pw, ph,
                g_media_hwnd, (HMENU)(INT_PTR)(500 + (int)i), g_hinst, NULL
            );
        }

        /* Tab 0: CD/DVD (D:) */
        pg = g_media_pages[0];
        add_ctrl(pg, 0, "BUTTON", "Virtual CD/DVD Drive (D:)", BS_GROUPBOX,
                 8, 8, 510, 152, IDC_MD_CD_GRP, g_font_ui);
        add_ctrl(pg, 0, "STATIC", "Current Media:", SS_LEFT | SS_NOPREFIX,
                 22, 30, 120, 16, IDC_MD_CD_LBL, g_font_ui);
        add_ctrl(pg, WS_EX_CLIENTEDGE, "EDIT", "(Empty - no disc inserted)",
                 ES_READONLY | ES_AUTOHSCROLL,
                 22, 48, 482, 22, IDC_MD_CD_CUR, g_font_ui);
        add_ctrl(pg, 0, "BUTTON", "Mount ISO...", BS_PUSHBUTTON | WS_TABSTOP,
                 22, 82, 108, 25, IDC_MD_CD_MOUNT, g_font_bold);
        add_ctrl(pg, 0, "BUTTON", "Physical CD/DVD", BS_PUSHBUTTON | WS_TABSTOP,
                 138, 82, 130, 25, IDC_MD_CD_PHYS, g_font_ui);
        add_ctrl(pg, 0, "BUTTON", "Eject", BS_PUSHBUTTON | WS_TABSTOP,
                 276, 82, 82, 25, IDC_MD_CD_EJECT, g_font_ui);
        add_ctrl(pg, 0, "BUTTON", "Open D:\\", BS_PUSHBUTTON | WS_TABSTOP,
                 366, 82, 90, 25, IDC_MD_CD_OPEN, g_font_ui);
        add_ctrl(pg, 0, "STATIC", "Checking physical CD/DVD drives...", SS_LEFT | SS_NOPREFIX,
                 22, 120, 482, 30, IDC_MD_CD_PHYSLBL, g_font_ui);
        add_ctrl(pg, 0, "STATIC",
                 "Tip: Double-click or right-click any .ISO file in Windows Explorer to mount it live to Virtual CD (D:) without restarting Windows 98. "
                 "ISO images stored on L:\\ or mounted host drives mount zero-copy; images on C:\\ are staged safely on the host.",
                 SS_LEFT | SS_NOPREFIX, 10, 174, 506, 84, IDC_MD_CD_TIP, g_font_ui);

        /* Tab 1: Floppy (A:) */
        pg = g_media_pages[1];
        add_ctrl(pg, 0, "BUTTON", "Virtual 3.5\" Floppy Drive (A:)", BS_GROUPBOX,
                 8, 8, 510, 162, IDC_MD_FLP_GRP, g_font_ui);
        add_ctrl(pg, 0, "STATIC", "Current Floppy Image:", SS_LEFT | SS_NOPREFIX,
                 22, 30, 140, 16, IDC_MD_FLP_LBL, g_font_ui);
        add_ctrl(pg, WS_EX_CLIENTEDGE, "EDIT", "(Empty - no floppy inserted)",
                 ES_READONLY | ES_AUTOHSCROLL,
                 22, 48, 482, 22, IDC_MD_FLP_CUR, g_font_ui);
        add_ctrl(pg, 0, "BUTTON", "Insert as Read-Only (Write-Protected)",
                 BS_AUTOCHECKBOX | WS_TABSTOP,
                 22, 78, 260, 18, IDC_MD_FLP_RO, g_font_ui);
        add_ctrl(pg, 0, "BUTTON", "Insert Floppy...", BS_PUSHBUTTON | WS_TABSTOP,
                 22, 108, 120, 25, IDC_MD_FLP_MOUNT, g_font_bold);
        add_ctrl(pg, 0, "BUTTON", "Eject", BS_PUSHBUTTON | WS_TABSTOP,
                 150, 108, 82, 25, IDC_MD_FLP_EJECT, g_font_ui);
        add_ctrl(pg, 0, "BUTTON", "Open A:\\", BS_PUSHBUTTON | WS_TABSTOP,
                 240, 108, 90, 25, IDC_MD_FLP_OPEN, g_font_ui);
        add_ctrl(pg, 0, "STATIC",
                 "Floppy images (.img, .ima, .flp) are hot-swapped live via QEMU floppy0. "
                 "For Read-Write access, keep the floppy image on L:\\ or a mounted host drive.",
                 SS_LEFT | SS_NOPREFIX, 10, 184, 506, 74, IDC_MD_FLP_TIP, g_font_ui);

        /* Tab 2: Host Drives (Explicit Opt-In) */
        pg = g_media_pages[2];
        add_ctrl(pg, 0, "STATIC",
                 "Host drives are NOT mounted by default (except L:\\). Select a partition to mount as its own drive letter (M:, N:, ...). Host OS and VM disk partitions are hidden.",
                 SS_LEFT | SS_NOPREFIX, 8, 6, 510, 30, IDC_MD_HD_NOTE, g_font_ui);
        hlv = add_ctrl(pg, WS_EX_CLIENTEDGE, WC_LISTVIEWA, "",
                       LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP,
                       8, 40, 510, 206, IDC_MD_HD_LIST, g_font_ui);
        SendMessageA(hlv, LVM_SETEXTENDEDLISTVIEWSTYLE, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
        add_lv_col(hlv, 0, "Drive",         48);
        add_lv_col(hlv, 1, "Device",        92);
        add_lv_col(hlv, 2, "Label",        126);
        add_lv_col(hlv, 3, "FS",            66);
        add_lv_col(hlv, 4, "Size / Status", 174);
        add_ctrl(pg, 0, "BUTTON", "Mount Read-Only", BS_AUTOCHECKBOX | WS_TABSTOP,
                 8, 258, 126, 18, IDC_MD_HD_RO, g_font_ui);
        add_ctrl(pg, 0, "BUTTON", "Mount", BS_PUSHBUTTON | WS_TABSTOP,
                 168, 254, 82, 25, IDC_MD_HD_MOUNT, g_font_bold);
        add_ctrl(pg, 0, "BUTTON", "Safely Eject", BS_PUSHBUTTON | WS_TABSTOP,
                 258, 254, 94, 25, IDC_MD_HD_EJECT, g_font_ui);
        add_ctrl(pg, 0, "BUTTON", "Open", BS_PUSHBUTTON | WS_TABSTOP,
                 360, 254, 74, 25, IDC_MD_HD_OPEN, g_font_ui);
        add_ctrl(pg, 0, "BUTTON", "Rescan", BS_PUSHBUTTON | WS_TABSTOP,
                 442, 254, 76, 25, IDC_MD_HD_REFRESH, g_font_ui);

        /* Tab 3: Network Drives (SMB / NFS with Auth) */
        pg = g_media_pages[3];
        hlv = add_ctrl(pg, WS_EX_CLIENTEDGE, WC_LISTVIEWA, "",
                       LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP,
                       8, 6, 510, 108, IDC_MD_ND_LIST, g_font_ui);
        SendMessageA(hlv, LVM_SETEXTENDEDLISTVIEWSTYLE, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
        add_lv_col(hlv, 0, "Drive",           46);
        add_lv_col(hlv, 1, "Type",            48);
        add_lv_col(hlv, 2, "Server / Share", 294);
        add_lv_col(hlv, 3, "Status",         118);
        add_ctrl(pg, 0, "BUTTON", "Disconnect", BS_PUSHBUTTON | WS_TABSTOP,
                 8, 120, 86, 24, IDC_MD_ND_EJECT, g_font_ui);
        add_ctrl(pg, 0, "BUTTON", "Open", BS_PUSHBUTTON | WS_TABSTOP,
                 100, 120, 66, 24, IDC_MD_ND_OPEN, g_font_ui);
        add_ctrl(pg, 0, "BUTTON", "Refresh", BS_PUSHBUTTON | WS_TABSTOP,
                 172, 120, 68, 24, IDC_MD_ND_REFRESH, g_font_ui);
        add_ctrl(pg, 0, "STATIC", "", SS_RIGHT | SS_NOPREFIX,
                 246, 125, 272, 16, IDC_MD_ND_AVAIL, g_font_ui);

        add_ctrl(pg, 0, "BUTTON", "Connect Network Share (SMB / NFS)", BS_GROUPBOX,
                 8, 150, 510, 134, IDC_MD_ND_GRP, g_font_ui);
        add_ctrl(pg, 0, "STATIC", "Protocol:", SS_LEFT | SS_NOPREFIX,
                 20, 173, 48, 16, IDC_MD_ND_LBL_PROTO, g_font_ui);
        hcmb = add_ctrl(pg, 0, "COMBOBOX", "",
                        CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                        72, 169, 150, 90, IDC_MD_ND_PROTO, g_font_ui);
        SendMessageA(hcmb, CB_ADDSTRING, 0, (LPARAM)"SMB (Windows/Samba)");
        SendMessageA(hcmb, CB_ADDSTRING, 0, (LPARAM)"NFS (Linux/Unix)");
        SendMessageA(hcmb, CB_SETCURSEL, 0, 0);
        add_ctrl(pg, 0, "STATIC", "Drive:", SS_LEFT | SS_NOPREFIX,
                 234, 173, 36, 16, IDC_MD_ND_LBL_DRV, g_font_ui);
        hcmb = add_ctrl(pg, 0, "COMBOBOX", "",
                        CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                        272, 169, 72, 160, IDC_MD_ND_DRV, g_font_ui);
        SendMessageA(hcmb, CB_ADDSTRING, 0, (LPARAM)"Auto");
        for (c = 'N'; c <= 'Z'; c++) {
            char dl[4]; dl[0] = c; dl[1] = ':'; dl[2] = '\0';
            SendMessageA(hcmb, CB_ADDSTRING, 0, (LPARAM)dl);
        }
        SendMessageA(hcmb, CB_ADDSTRING, 0, (LPARAM)"M:");
        for (c = 'E'; c <= 'K'; c++) {
            char dl[4]; dl[0] = c; dl[1] = ':'; dl[2] = '\0';
            SendMessageA(hcmb, CB_ADDSTRING, 0, (LPARAM)dl);
        }
        SendMessageA(hcmb, CB_SETCURSEL, 0, 0);
        add_ctrl(pg, 0, "BUTTON", "Read-Only", BS_AUTOCHECKBOX | WS_TABSTOP,
                 358, 172, 84, 18, IDC_MD_ND_RO, g_font_ui);

        add_ctrl(pg, 0, "STATIC", "Path:", SS_LEFT | SS_NOPREFIX,
                 20, 201, 48, 16, IDC_MD_ND_LBL_PATH, g_font_ui);
        add_ctrl(pg, WS_EX_CLIENTEDGE, "EDIT", "",
                 ES_AUTOHSCROLL | WS_TABSTOP,
                 72, 197, 434, 22, IDC_MD_ND_PATH, g_font_ui);

        add_ctrl(pg, 0, "STATIC", "User:", SS_LEFT | SS_NOPREFIX,
                 20, 229, 48, 16, IDC_MD_ND_LBL_USER, g_font_ui);
        add_ctrl(pg, WS_EX_CLIENTEDGE, "EDIT", "",
                 ES_AUTOHSCROLL | WS_TABSTOP,
                 72, 225, 114, 22, IDC_MD_ND_USER, g_font_ui);
        add_ctrl(pg, 0, "STATIC", "Pass:", SS_LEFT | SS_NOPREFIX,
                 194, 229, 34, 16, IDC_MD_ND_LBL_PASS, g_font_ui);
        add_ctrl(pg, WS_EX_CLIENTEDGE, "EDIT", "",
                 ES_PASSWORD | ES_AUTOHSCROLL | WS_TABSTOP,
                 230, 225, 122, 22, IDC_MD_ND_PASS, g_font_ui);
        add_ctrl(pg, 0, "STATIC", "Domain:", SS_LEFT | SS_NOPREFIX,
                 360, 229, 44, 16, IDC_MD_ND_LBL_DOM, g_font_ui);
        add_ctrl(pg, WS_EX_CLIENTEDGE, "EDIT", "",
                 ES_AUTOHSCROLL | WS_TABSTOP,
                 406, 225, 100, 22, IDC_MD_ND_DOM, g_font_ui);

        add_ctrl(pg, 0, "STATIC",
                 "SMB format: \\\\server\\share (leave User blank for guest access; passwords are never saved).",
                 SS_LEFT | SS_NOPREFIX, 20, 254, 384, 26, IDC_MD_ND_HINT, g_font_ui);
        add_ctrl(pg, 0, "BUTTON", "Connect", BS_PUSHBUTTON | WS_TABSTOP,
                 412, 253, 94, 25, IDC_MD_ND_CONNECT, g_font_bold);

        /* Tab 4: Virtual Disks (SCSI 2..7) */
        pg = g_media_pages[4];
        hlv = add_ctrl(pg, WS_EX_CLIENTEDGE, WC_LISTVIEWA, "",
                       LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP,
                       8, 8, 510, 124, IDC_MD_VD_LIST, g_font_ui);
        SendMessageA(hlv, LVM_SETEXTENDEDLISTVIEWSTYLE, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
        add_lv_col(hlv, 0, "SCSI",         46);
        add_lv_col(hlv, 1, "Image File",  220);
        add_lv_col(hlv, 2, "Format",       54);
        add_lv_col(hlv, 3, "Size",         68);
        add_lv_col(hlv, 4, "Status",      118);
        add_ctrl(pg, 0, "BUTTON", "Read-Only", BS_AUTOCHECKBOX | WS_TABSTOP,
                 8, 142, 82, 18, IDC_MD_VD_RO, g_font_ui);
        add_ctrl(pg, 0, "BUTTON", "Attach Existing...", BS_PUSHBUTTON | WS_TABSTOP,
                 98, 138, 118, 24, IDC_MD_VD_ATTACH, g_font_ui);
        add_ctrl(pg, 0, "BUTTON", "Detach", BS_PUSHBUTTON | WS_TABSTOP,
                 224, 138, 74, 24, IDC_MD_VD_DETACH, g_font_ui);
        add_ctrl(pg, 0, "BUTTON", "Restart Win98 Now", BS_PUSHBUTTON | WS_TABSTOP,
                 376, 138, 142, 24, IDC_MD_VD_REBOOT, g_font_bold);

        add_ctrl(pg, 0, "BUTTON", "Create New Virtual Hard Disk (QCOW2)", BS_GROUPBOX,
                 8, 170, 510, 74, IDC_MD_VD_GRP_NEW, g_font_ui);
        add_ctrl(pg, 0, "STATIC", "Name:", SS_LEFT | SS_NOPREFIX,
                 20, 194, 40, 16, IDC_MD_VD_LBL_NAME, g_font_ui);
        add_ctrl(pg, WS_EX_CLIENTEDGE, "EDIT", "Games",
                 ES_AUTOHSCROLL | WS_TABSTOP,
                 64, 190, 174, 22, IDC_MD_VD_NAME, g_font_ui);
        add_ctrl(pg, 0, "STATIC", "Size:", SS_LEFT | SS_NOPREFIX,
                 248, 194, 34, 16, IDC_MD_VD_LBL_SIZE, g_font_ui);
        hcmb = add_ctrl(pg, 0, "COMBOBOX", "",
                        CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                        284, 190, 92, 130, IDC_MD_VD_SIZE, g_font_ui);
        for (i = 0; i < sizeof(k_sz_labels) / sizeof(k_sz_labels[0]); i++) {
            SendMessageA(hcmb, CB_ADDSTRING, 0, (LPARAM)k_sz_labels[i]);
        }
        SendMessageA(hcmb, CB_SETCURSEL, 3, 0); /* Default 16 GB */
        add_ctrl(pg, 0, "BUTTON", "Create && Attach", BS_PUSHBUTTON | WS_TABSTOP,
                 386, 189, 120, 24, IDC_MD_VD_CREATE, g_font_bold);
        add_ctrl(pg, 0, "STATIC", "Saved in /var/lib/win98-disks", SS_LEFT | SS_NOPREFIX,
                 20, 219, 482, 16, IDC_MD_VD_HINT, g_font_ui);
        add_ctrl(pg, 0, "STATIC",
                 "Extra virtual hard disks attach on VirtIO-SCSI targets 2..7 (restart Win98 after adding/removing; partition new disks with FDISK).",
                 SS_LEFT | SS_NOPREFIX, 8, 250, 510, 30, IDC_MD_VD_NOTE, g_font_ui);

        /* Bottom status bar + Refresh / Close buttons */
        add_ctrl(g_media_hwnd, 0, "STATIC", "Ready", SS_SUNKEN | SS_LEFT | SS_NOPREFIX | WS_CLIPSIBLINGS,
                 10, 340, 536, 19, IDC_MD_STATUS, g_font_ui);
        add_ctrl(g_media_hwnd, 0, "BUTTON", "Refresh", BS_PUSHBUTTON | WS_TABSTOP | WS_CLIPSIBLINGS,
                 386, 365, 76, 24, IDC_MD_REFRESH, g_font_ui);
        add_ctrl(g_media_hwnd, 0, "BUTTON", "Close", BS_PUSHBUTTON | WS_TABSTOP | WS_CLIPSIBLINGS,
                 470, 365, 76, 24, IDC_MD_CLOSE, g_font_ui);

        /* Place Tab Control strictly behind all 5 page containers in Z-order */
        SetWindowPos(htab, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        media_apply_tab(g_media_hwnd, 0);
    }

    media_refresh_ui();
    ShowWindow(g_media_hwnd, SW_SHOW);
    if (IsIconic(g_media_hwnd)) ShowWindow(g_media_hwnd, SW_RESTORE);
    SetForegroundWindow(g_media_hwnd);
    media_send_req(TMEDIA_REFRESH, 0, 0, "", "");
}

/* =========================================================================
 * Main Hidden Window Procedure & Network Receiver Thread
 * ========================================================================= */
typedef struct net_msg_pkt {
    uint16_t type;
    uint32_t len;
    uint8_t  data[1];
} net_msg_pkt_t;

static DWORD g_ignore_timechange_until = 0u;

static void tray_handle_time_sync(const uint8_t *buf, uint32_t len) {
    const tray_time_msg_t *tm;
    SYSTEMTIME want, cur;
    FILETIME ft_w, ft_c;
    ULARGE_INTEGER uw, uc;
    uint64_t diff;

    if (len < sizeof(tray_time_msg_t)) return;
    tm = (const tray_time_msg_t *)buf;
    if (tm->year < 1998u || tm->year > 2099u ||
        tm->month < 1u || tm->month > 12u ||
        tm->day < 1u || tm->day > 31u ||
        tm->hour > 23u || tm->minute > 59u || tm->second > 59u) {
        return;
    }

    m_zero(&want, sizeof(want));
    want.wYear   = tm->year;
    want.wMonth  = tm->month;
    want.wDay    = tm->day;
    want.wHour   = tm->hour;
    want.wMinute = tm->minute;
    want.wSecond = tm->second;

    GetLocalTime(&cur);
    if (SystemTimeToFileTime(&want, &ft_w) && SystemTimeToFileTime(&cur, &ft_c)) {
        uw.LowPart  = ft_w.dwLowDateTime; uw.HighPart = ft_w.dwHighDateTime;
        uc.LowPart  = ft_c.dwLowDateTime; uc.HighPart = ft_c.dwHighDateTime;
        diff = (uw.QuadPart >= uc.QuadPart) ? (uw.QuadPart - uc.QuadPart) : (uc.QuadPart - uw.QuadPart);
        /* Skip SetLocalTime when already within +/-2 seconds (zero unnecessary WM_TIMECHANGE!) */
        if (diff <= 20000000ULL) return;
    }

    g_ignore_timechange_until = GetTickCount() + 4000u;
    SetLocalTime(&want);
}

/* ==========================================================================
 * Monitor Sleep / DPMS & Screensaver Inhibit Sync (#30)
 * ========================================================================== */
typedef DWORD (WINAPI *pfn_stes_t)(DWORD);
typedef BOOLEAN (WINAPI *pfn_get_active_pwr_t)(UINT *);
typedef BOOLEAN (WINAPI *pfn_read_pwr_scheme_t)(UINT, void *);
typedef UINT (WINAPI *pfn_joy_num_devs_t)(void);
typedef UINT (WINAPI *pfn_joy_get_pos_ex_t)(UINT, void *);

typedef struct {
    DWORD dwSize;
    DWORD dwFlags;
    DWORD dwXpos;
    DWORD dwYpos;
    DWORD dwZpos;
    DWORD dwRpos;
    DWORD dwUpos;
    DWORD dwVpos;
    DWORD dwButtons;
    DWORD dwButtonNumber;
    DWORD dwPOV;
    DWORD dwReserved1;
    DWORD dwReserved2;
} win98_joyinfoex_t;

static int      g_power_inhibit = 0;
static int      g_power_sync_valid = 0;
static uint32_t g_last_mon_off_sec = 0u;
static uint32_t g_last_ss_sec = 0u;
static uint8_t  g_last_ss_run = 0u;

static int      g_pwr_api_init = 0;
static pfn_stes_t            g_pfn_stes = NULL;
static pfn_get_active_pwr_t  g_pfn_get_pwr_scheme = NULL;
static pfn_read_pwr_scheme_t g_pfn_read_pwr_scheme = NULL;
static pfn_joy_num_devs_t    g_pfn_joy_num = NULL;
static pfn_joy_get_pos_ex_t  g_pfn_joy_pos = NULL;

static int      g_joy_prev_valid[2] = {0, 0};
static DWORD    g_joy_prev_btn[2]   = {0u, 0u};
static DWORD    g_joy_prev_axes[2][4];

static void power_init_apis(void) {
    HMODULE hm;
    if (g_pwr_api_init) return;
    g_pwr_api_init = 1;

    hm = GetModuleHandleA("KERNEL32.DLL");
    if (hm) {
        g_pfn_stes = (pfn_stes_t)GetProcAddress(hm, "SetThreadExecutionState");
    }
    hm = LoadLibraryA("POWRPROF.DLL");
    if (hm) {
        g_pfn_get_pwr_scheme  = (pfn_get_active_pwr_t)(void *)GetProcAddress(hm, "GetActivePwrScheme");
        g_pfn_read_pwr_scheme = (pfn_read_pwr_scheme_t)(void *)GetProcAddress(hm, "ReadPwrScheme");
    }
    hm = LoadLibraryA("WINMM.DLL");
    if (hm) {
        g_pfn_joy_num = (pfn_joy_num_devs_t)(void *)GetProcAddress(hm, "joyGetNumDevs");
        g_pfn_joy_pos = (pfn_joy_get_pos_ex_t)(void *)GetProcAddress(hm, "joyGetPosEx");
    }
}

static void power_pulse_screensave_reset(void) {
    BOOL ss_act = FALSE;
    UINT ss_sec = 0u;
    if (g_pfn_stes) {
        g_pfn_stes(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
    }
    /* Reloading the current timeout with fWinIni=0 resets Win98's screensaver
     * idle timer without moving the cursor or mutating registry/WIN.INI. */
    if (SystemParametersInfoA(SPI_GETSCREENSAVEACTIVE, 0, &ss_act, 0) && ss_act) {
        if (SystemParametersInfoA(SPI_GETSCREENSAVETIMEOUT, 0, &ss_sec, 0) && ss_sec > 0u) {
            SystemParametersInfoA(SPI_SETSCREENSAVETIMEOUT, ss_sec, NULL, 0);
        }
    }
}

static void tray_set_power_inhibit(int inhibit, int force_wake) {
    power_init_apis();
    if (inhibit) {
        g_power_inhibit = 1;
        power_pulse_screensave_reset();
        if (g_hwnd) {
            SetTimer(g_hwnd, TIMER_POWER_KEEPALIVE, 25000u, NULL);
        }
    } else {
        if (g_hwnd) {
            KillTimer(g_hwnd, TIMER_POWER_KEEPALIVE);
        }
        if (g_power_inhibit && g_pfn_stes) {
            g_pfn_stes(ES_CONTINUOUS);
        }
        g_power_inhibit = 0;
    }

    if (force_wake) {
        BOOL ss_run = FALSE;
        power_pulse_screensave_reset();
        if (!inhibit && g_pfn_stes) {
            g_pfn_stes(ES_CONTINUOUS);
        }
        if (SystemParametersInfoA(SPI_GETSCREENSAVERRUNNING, 0, &ss_run, 0) && ss_run) {
            HWND fg = GetForegroundWindow();
            if (fg && fg != g_hwnd) {
                PostMessageA(fg, WM_CLOSE, 0, 0);
            }
        }
    }
}

static void tray_handle_power_state(const uint8_t *buf, uint32_t len) {
    const tray_power_state_t *ps;
    if (len < sizeof(tray_power_state_t)) return;
    ps = (const tray_power_state_t *)buf;
    tray_set_power_inhibit(ps->inhibit ? 1 : 0, ps->force_wake ? 1 : 0);
}

static uint32_t power_read_monitor_off_sec(void) {
    BOOL po_act = FALSE;
    UINT po_sec = 0u;
    power_init_apis();

    if (g_pfn_get_pwr_scheme && g_pfn_read_pwr_scheme) {
        UINT idx = 0u;
        uint32_t pp_buf[128]; /* 512 bytes: plenty of headroom for Win98 POWER_POLICY */
        m_zero(pp_buf, sizeof(pp_buf));
        if (g_pfn_get_pwr_scheme(&idx) && g_pfn_read_pwr_scheme(idx, pp_buf)) {
            /* USER_POWER_POLICY: Revision at +0 (==1), VideoTimeoutAc at +56 (u32[14]) */
            if (pp_buf[0] == 1u) {
                uint32_t v = pp_buf[14];
                if (v > 86400u) v = 86400u;
                return v;
            }
        }
    }

    if (SystemParametersInfoA(SPI_GETPOWEROFFACTIVE, 0, &po_act, 0) && po_act) {
        if (SystemParametersInfoA(SPI_GETPOWEROFFTIMEOUT, 0, &po_sec, 0)) {
            if (po_sec > 86400u) po_sec = 86400u;
            return (uint32_t)po_sec;
        }
    }
    return 0u;
}

static uint8_t power_poll_guest_gamepad(void) {
    UINT n, i;
    uint8_t active = 0u;
    power_init_apis();
    if (!g_pfn_joy_num || !g_pfn_joy_pos) return 0u;
    n = g_pfn_joy_num();
    if (n == 0u) return 0u;
    if (n > 2u) n = 2u;

    for (i = 0u; i < n; i++) {
        win98_joyinfoex_t ji;
        m_zero(&ji, sizeof(ji));
        ji.dwSize  = sizeof(ji);
        ji.dwFlags = 0x000000FFu; /* JOY_RETURNALL */
        if (g_pfn_joy_pos(i, &ji) == 0u) {
            DWORD ax[4];
            ax[0] = ji.dwXpos;
            ax[1] = ji.dwYpos;
            ax[2] = ji.dwZpos;
            ax[3] = ji.dwRpos;
            if (g_joy_prev_valid[i]) {
                int k;
                if (ji.dwButtons != g_joy_prev_btn[i] || ji.dwButtons != 0u) {
                    active = 1u;
                }
                for (k = 0; k < 4; k++) {
                    DWORD diff = (ax[k] >= g_joy_prev_axes[i][k])
                        ? (ax[k] - g_joy_prev_axes[i][k])
                        : (g_joy_prev_axes[i][k] - ax[k]);
                    if (diff > 6000u) active = 1u;
                }
            }
            g_joy_prev_valid[i] = 1;
            g_joy_prev_btn[i]   = ji.dwButtons;
            g_joy_prev_axes[i][0] = ax[0];
            g_joy_prev_axes[i][1] = ax[1];
            g_joy_prev_axes[i][2] = ax[2];
            g_joy_prev_axes[i][3] = ax[3];
        } else {
            g_joy_prev_valid[i] = 0;
        }
    }
    return active;
}

static void tray_sync_power_state(uint8_t extra_flags, int force_send) {
    BOOL ss_act = FALSE, ss_run = FALSE;
    UINT ss_sec_u = 0u;
    uint32_t mon_sec = power_read_monitor_off_sec();
    uint32_t ss_sec = 0u;
    uint8_t ss_running = 0u;
    uint8_t gp_act = 0u;
    uint8_t flags = extra_flags;

    if (SystemParametersInfoA(SPI_GETSCREENSAVEACTIVE, 0, &ss_act, 0) && ss_act) {
        if (SystemParametersInfoA(SPI_GETSCREENSAVETIMEOUT, 0, &ss_sec_u, 0)) {
            ss_sec = (uint32_t)ss_sec_u;
        }
    }
    if (SystemParametersInfoA(SPI_GETSCREENSAVERRUNNING, 0, &ss_run, 0) && ss_run) {
        ss_running = 1u;
        flags |= TPWR_FLAG_SS_RUNNING;
    }
    if (extra_flags == 0u) {
        gp_act = power_poll_guest_gamepad();
        if (gp_act) flags |= TPWR_FLAG_GAMEPAD_ACT;
    }

    if (force_send || !g_power_sync_valid || extra_flags != 0u || gp_act != 0u ||
        mon_sec != g_last_mon_off_sec || ss_sec != g_last_ss_sec || ss_running != g_last_ss_run) {
        tray_power_sync_t ps;
        m_zero(&ps, sizeof(ps));
        ps.monitor_off_sec = mon_sec;
        ps.screensave_sec  = ss_sec;
        ps.flags           = flags;
        if (send_host_msg(TMSG_POWER_SYNC, &ps, sizeof(ps))) {
            g_power_sync_valid = 1;
            g_last_mon_off_sec = mon_sec;
            g_last_ss_sec      = ss_sec;
            g_last_ss_run      = ss_running;
        }
    }
}

/* ==========================================================================
 * Native Windows 98 SE XDG FileChooser Portal Worker (proto v8+)
 * ========================================================================== */
#ifndef OFN_ENABLESIZING
#define OFN_ENABLESIZING 0x00800000u
#endif

static CRITICAL_SECTION g_fp_cs;
static uint32_t         g_fp_active_req  = 0u;
static HWND             g_fp_active_hwnd = NULL;
static int              g_fp_cancelled   = 0;

/* Register Win98 SE's native Thumbnail View ({8BEBB290-52D0-11d0-B7F4-00C04FD706EC})
 * globally for all folders so right-click -> View -> Thumbnails works everywhere
 * in Explorer and inside GetOpenFileNameA / GetSaveFileNameA without per-folder
 * desktop.ini files. */
static void fp_reg_set_sz(HKEY hk, const char *name, const char *val) {
    DWORD len = (DWORD)s_len(val);
    RegSetValueExA(hk, name, 0, REG_SZ, (const BYTE *)val, len + 1u);
}

static void fp_enable_win98_thumbnails(void) {
    static const char kThumbGuid[] = "{8BEBB290-52D0-11d0-B7F4-00C04FD706EC}";
    HKEY hk = NULL;
    DWORD attr = 0x60000000u;

    if (RegCreateKeyExA(HKEY_LOCAL_MACHINE,
            "Software\\Microsoft\\Windows\\CurrentVersion\\ExtShellViews\\{8BEBB290-52D0-11d0-B7F4-00C04FD706EC}",
            0, NULL, 0, KEY_WRITE, NULL, &hk, NULL) == ERROR_SUCCESS) {
        fp_reg_set_sz(hk, "MenuName",    "T&humbnails");
        fp_reg_set_sz(hk, "HelpText",    "Displays items using thumbnail view.");
        fp_reg_set_sz(hk, "TooltipText", "Thumbnails");
        RegCloseKey(hk);
    }
    if (RegCreateKeyExA(HKEY_CLASSES_ROOT,
            "Folder\\shellex\\ExtShellFolderViews\\{8BEBB290-52D0-11d0-B7F4-00C04FD706EC}",
            0, NULL, 0, KEY_WRITE, NULL, &hk, NULL) == ERROR_SUCCESS) {
        RegSetValueExA(hk, "Attributes", 0, REG_DWORD, (const BYTE *)&attr, sizeof(attr));
        RegCloseKey(hk);
    }
    if (RegCreateKeyExA(HKEY_CLASSES_ROOT,
            "Folder\\shellex\\ExtShellFolderViews\\{8BEBB290-52D0-11d0-B7F4-00C04FD706EC}\\ISV",
            0, NULL, 0, KEY_WRITE, NULL, &hk, NULL) == ERROR_SUCCESS) {
        fp_reg_set_sz(hk, NULL, kThumbGuid);
        RegCloseKey(hk);
    }
}

typedef struct file_pick_job {
    tray_file_pick_req_t hdr;
    char                 filter_buf[TFILE_MAX_FILTER_BYTES + 4u];
} file_pick_job_t;

static void fp_bring_to_front(HWND hwnd) {
    HWND fg;
    DWORD cur_tid, fg_tid;
    RECT wr, wa;
    int w, h, x, y;
    if (!hwnd || !IsWindow(hwnd)) return;
    /* Center cleanly on the Win98 work area so hwndOwner=NULL dialogs never jam at (0,0) */
    if (GetWindowRect(hwnd, &wr) && SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0)) {
        w = wr.right - wr.left;
        h = wr.bottom - wr.top;
        x = wa.left + ((wa.right - wa.left) - w) / 2;
        y = wa.top  + ((wa.bottom - wa.top) - h) / 2;
        if (x < wa.left) x = wa.left;
        if (y < wa.top)  y = wa.top;
        SetWindowPos(hwnd, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    fg = GetForegroundWindow();
    cur_tid = GetCurrentThreadId();
    fg_tid  = fg ? GetWindowThreadProcessId(fg, NULL) : 0u;
    if (fg_tid && fg_tid != cur_tid) {
        AttachThreadInput(fg_tid, cur_tid, TRUE);
    }
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    SetActiveWindow(hwnd);
    if (fg_tid && fg_tid != cur_tid) {
        AttachThreadInput(fg_tid, cur_tid, FALSE);
    }
}

static void CALLBACK fp_deferred_resize(HWND hwnd, UINT uMsg, UINT idEvent, DWORD dwTime) {
    RECT wr, wa;
    (void)uMsg;
    (void)dwTime;
    KillTimer(hwnd, idEvent);
    if (!IsWindow(hwnd)) return;
    /* Deferring MoveWindow past CDN_INITDONE lets COMDLG32.DLL initialize its
     * OFN_ENABLESIZING layout anchors first, so SHELLDLL_DefView and the bottom
     * controls expand edge-to-edge cleanly without empty gray margins. */
    if (GetWindowRect(hwnd, &wr) && SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0)) {
        int cw = wr.right - wr.left;
        int ch = wr.bottom - wr.top;
        int max_w = (wa.right - wa.left) - 48;
        int max_h = (wa.bottom - wa.top) - 48;
        int tw = (cw < 460) ? 460 : cw;
        int th = (ch < 340) ? 340 : ch;
        int x, y;
        if (tw > max_w && max_w > cw) tw = max_w;
        if (th > max_h && max_h > ch) th = max_h;
        x = wa.left + ((wa.right - wa.left) - tw) / 2;
        y = wa.top  + ((wa.bottom - wa.top) - th) / 2;
        if (x < wa.left) x = wa.left;
        if (y < wa.top)  y = wa.top;
        MoveWindow(hwnd, x, y, tw, th, TRUE);
    }
}

static UINT CALLBACK fp_ofn_hook(HWND hdlg, UINT msg, WPARAM wp, LPARAM lp) {
    (void)wp;
    if (msg == WM_NOTIFY) {
        const NMHDR *nh = (const NMHDR *)lp;
        if (nh && nh->code == CDN_INITDONE) {
            HWND top = GetParent(hdlg);
            if (!top) top = hdlg;
            EnterCriticalSection(&g_fp_cs);
            g_fp_active_hwnd = top;
            if (g_fp_cancelled) {
                PostMessageA(top, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
                PostMessageA(top, WM_CLOSE, 0, 0);
            }
            LeaveCriticalSection(&g_fp_cs);
            fp_bring_to_front(top);
            SetTimer(top, 701u, 20u, fp_deferred_resize);
        }
    }
    return 0;
}

static int CALLBACK fp_bff_cb(HWND hwnd, UINT uMsg, LPARAM lParam, LPARAM lpData) {
    (void)lParam;
    if (uMsg == BFFM_INITIALIZED) {
        const char *init_dir = (const char *)lpData;
        if (init_dir && init_dir[0]) {
            SendMessageA(hwnd, BFFM_SETSELECTIONA, TRUE, (LPARAM)init_dir);
        }
        EnterCriticalSection(&g_fp_cs);
        g_fp_active_hwnd = hwnd;
        if (g_fp_cancelled) {
            PostMessageA(hwnd, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
            PostMessageA(hwnd, WM_CLOSE, 0, 0);
        }
        LeaveCriticalSection(&g_fp_cs);
        fp_bring_to_front(hwnd);
    }
    return 0;
}

static void fp_send_result(uint32_t req_id, uint8_t status, uint16_t count,
                           const char *paths_buf, uint32_t data_len) {
    uint32_t tot = (uint32_t)sizeof(tray_file_pick_res_t) + data_len;
    uint8_t *pkt = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, tot);
    tray_file_pick_res_t *res;
    if (!pkt) return;
    res = (tray_file_pick_res_t *)pkt;
    m_zero(res, sizeof(*res));
    res->req_id     = req_id;
    res->status     = status;
    res->path_count = count;
    res->data_len   = data_len;
    if (data_len > 0u && paths_buf) {
        m_copy(pkt + sizeof(tray_file_pick_res_t), paths_buf, data_len);
    }
    send_host_msg(TMSG_FILE_PICK_RES, pkt, tot);
    HeapFree(GetProcessHeap(), 0, pkt);
}

static void fp_sanitize_filename(char *dst, const char *src, size_t cap) {
    size_t i = 0, o = 0;
    if (!cap) return;
    while (src && src[i] && o + 1u < cap) {
        unsigned char c = (unsigned char)src[i++];
        if (c < 32u || c == '\\' || c == '/' || c == ':' || c == '*' ||
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            continue;
        }
        dst[o++] = (char)c;
    }
    dst[o] = '\0';
}

static void fp_resolve_init_dir(char *out, size_t cap, const char *req_dir) {
    DWORD attr;
    if (req_dir && req_dir[0]) {
        attr = GetFileAttributesA(req_dir);
        if (attr != 0xFFFFFFFFu && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            s_copy(out, req_dir, cap);
            return;
        }
    }
    attr = GetFileAttributesA("L:\\");
    if (attr != 0xFFFFFFFFu && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        s_copy(out, "L:\\", cap);
        return;
    }
    s_copy(out, "C:\\", cap);
}

static DWORD WINAPI fp_worker_proc(LPVOID lp) {
    file_pick_job_t *job = (file_pick_job_t *)lp;
    char init_dir[260];
    char *file_buf = NULL;
    char *out_buf  = NULL;
    uint32_t out_len = 0u;
    uint16_t path_cnt = 0u;
    uint8_t status = TFILE_RES_CANCEL;

    if (!job) return 0;

    fp_resolve_init_dir(init_dir, sizeof(init_dir), job->hdr.init_dir);

    if (job->hdr.op == TFILE_OP_DIR) {
        BROWSEINFOA bi;
        char disp[MAX_PATH];
        char picked[MAX_PATH];
        LPITEMIDLIST pidl;

        m_zero(&bi, sizeof(bi));
        m_zero(disp, sizeof(disp));
        m_zero(picked, sizeof(picked));
        bi.hwndOwner      = NULL;
        bi.pszDisplayName = disp;
        bi.lpszTitle      = job->hdr.title[0] ? job->hdr.title : "Select Folder";
        bi.ulFlags        = BIF_RETURNONLYFSDIRS;
        bi.lpfn           = fp_bff_cb;
        bi.lParam         = (LPARAM)init_dir;

        pidl = SHBrowseForFolderA(&bi);
        if (pidl) {
            if (SHGetPathFromIDListA(pidl, picked) && picked[0]) {
                uint32_t plen = (uint32_t)s_len(picked) + 1u;
                out_buf = (char *)HeapAlloc(GetProcessHeap(), 0, plen);
                if (out_buf) {
                    m_copy(out_buf, picked, plen);
                    out_len  = plen;
                    path_cnt = 1u;
                    status   = TFILE_RES_OK;
                } else {
                    status = TFILE_RES_ERR;
                }
            }
            {
                IMalloc *pm = NULL;
                if (SUCCEEDED(SHGetMalloc(&pm)) && pm) {
                    pm->lpVtbl->Free(pm, pidl);
                    pm->lpVtbl->Release(pm);
                }
            }
        }
    } else {
        OPENFILENAMEA ofn;
        char def_ext[16];
        BOOL ok;
        const char *flt = (job->hdr.filter_len >= 4u)
                          ? job->filter_buf
                          : "All Files (*.*)\0*.*\0";

        file_buf = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, TFILE_MAX_RES_BYTES);
        out_buf  = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, TFILE_MAX_RES_BYTES);
        if (!file_buf || !out_buf) {
            status = TFILE_RES_ERR;
        } else {
            m_zero(def_ext, sizeof(def_ext));
            if (job->hdr.init_name[0]) {
                fp_sanitize_filename(file_buf, job->hdr.init_name, 128u);
                if (job->hdr.op == TFILE_OP_SAVE) {
                    /* Extract default extension (up to 10 alnum chars) for Save As auto-append */
                    size_t nlen = s_len(file_buf);
                    size_t j = nlen;
                    while (j > 0u && file_buf[j - 1u] != '.') j--;
                    if (j > 1u && j < nlen && (nlen - j) <= 10u) {
                        size_t k, valid_ext = 1u;
                        for (k = j; k < nlen; k++) {
                            char ch = file_buf[k];
                            if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                                  (ch >= '0' && ch <= '9'))) {
                                valid_ext = 0u;
                                break;
                            }
                        }
                        if (valid_ext) s_copy(def_ext, file_buf + j, sizeof(def_ext));
                    }
                }
            }

            m_zero(&ofn, sizeof(ofn));
            ofn.lStructSize     = OPENFILENAME_SIZE_VERSION_400A;
            ofn.hwndOwner       = NULL;
            ofn.lpstrFilter     = flt;
            ofn.nFilterIndex    = 1;
            ofn.lpstrFile       = file_buf;
            ofn.nMaxFile        = TFILE_MAX_RES_BYTES - 2u;
            ofn.lpstrInitialDir = init_dir;
            ofn.lpstrTitle      = job->hdr.title[0]
                                  ? job->hdr.title
                                  : ((job->hdr.op == TFILE_OP_SAVE) ? "Save As" : "Open");
            ofn.lpfnHook        = fp_ofn_hook;
            if (def_ext[0]) ofn.lpstrDefExt = def_ext;

            if (job->hdr.op == TFILE_OP_SAVE) {
                ofn.Flags = OFN_EXPLORER | OFN_ENABLESIZING | OFN_ENABLEHOOK |
                            OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
                if (job->hdr.flags & TFILE_FLAG_OVERWRITE) {
                    ofn.Flags |= OFN_OVERWRITEPROMPT;
                }
                ok = GetSaveFileNameA(&ofn);
            } else {
                ofn.Flags = OFN_EXPLORER | OFN_ENABLESIZING | OFN_ENABLEHOOK |
                            OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST |
                            OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
                if (job->hdr.flags & TFILE_FLAG_MULTIPLE) {
                    ofn.Flags |= OFN_ALLOWMULTISELECT;
                }
                ok = GetOpenFileNameA(&ofn);
            }

            if (ok && file_buf[0]) {
                size_t first_len = s_len(file_buf);
                if ((job->hdr.op == TFILE_OP_OPEN) &&
                    (job->hdr.flags & TFILE_FLAG_MULTIPLE) &&
                    file_buf[first_len + 1u] != '\0') {
                    /* Expand Win32 Explorer multi-select: dir\0f1\0f2\0\0 -> full NUL-separated paths */
                    const char *dir = file_buf;
                    const char *p   = file_buf + first_len + 1u;
                    int need_slash  = (first_len > 0u && dir[first_len - 1u] != '\\');
                    while (*p) {
                        size_t fl = s_len(p);
                        uint32_t entry_len = (uint32_t)(first_len + (need_slash ? 1u : 0u) + fl + 1u);
                        if (out_len + entry_len > TFILE_MAX_RES_BYTES) break;
                        m_copy(out_buf + out_len, dir, first_len);
                        out_len += (uint32_t)first_len;
                        if (need_slash) out_buf[out_len++] = '\\';
                        m_copy(out_buf + out_len, p, fl + 1u);
                        out_len += (uint32_t)(fl + 1u);
                        path_cnt++;
                        p += fl + 1u;
                    }
                    status = (path_cnt > 0u) ? TFILE_RES_OK : TFILE_RES_CANCEL;
                } else {
                    uint32_t entry_len = (uint32_t)first_len + 1u;
                    if (entry_len <= TFILE_MAX_RES_BYTES) {
                        m_copy(out_buf, file_buf, entry_len);
                        out_len  = entry_len;
                        path_cnt = 1u;
                        status   = TFILE_RES_OK;
                    } else {
                        status = TFILE_RES_ERR;
                    }
                }
            } else {
                DWORD cderr = CommDlgExtendedError();
                status = (cderr != 0u && !g_fp_cancelled) ? TFILE_RES_ERR : TFILE_RES_CANCEL;
            }
        }
    }

    EnterCriticalSection(&g_fp_cs);
    if (g_fp_cancelled) {
        status   = TFILE_RES_CANCEL;
        path_cnt = 0u;
        out_len  = 0u;
    }
    if (g_fp_active_req == job->hdr.req_id) {
        g_fp_active_req  = 0u;
        g_fp_active_hwnd = NULL;
        g_fp_cancelled   = 0;
    }
    LeaveCriticalSection(&g_fp_cs);

    fp_send_result(job->hdr.req_id, status, path_cnt, out_buf, out_len);

    if (file_buf) HeapFree(GetProcessHeap(), 0, file_buf);
    if (out_buf)  HeapFree(GetProcessHeap(), 0, out_buf);
    HeapFree(GetProcessHeap(), 0, job);
    return 0;
}

static void tray_handle_file_pick_req(const uint8_t *buf, uint32_t len) {
    const tray_file_pick_req_t *req;
    file_pick_job_t *job;
    uint32_t flen;
    HANDLE hthr;
    DWORD tid = 0;

    if (len < sizeof(tray_file_pick_req_t)) return;
    req = (const tray_file_pick_req_t *)buf;

    EnterCriticalSection(&g_fp_cs);
    if (g_fp_active_req != 0u) {
        LeaveCriticalSection(&g_fp_cs);
        fp_send_result(req->req_id, TFILE_RES_ERR, 0u, NULL, 0u);
        return;
    }
    g_fp_active_req  = req->req_id;
    g_fp_active_hwnd = NULL;
    g_fp_cancelled   = 0;
    LeaveCriticalSection(&g_fp_cs);

    job = (file_pick_job_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(file_pick_job_t));
    if (!job) {
        EnterCriticalSection(&g_fp_cs);
        if (g_fp_active_req == req->req_id) g_fp_active_req = 0u;
        LeaveCriticalSection(&g_fp_cs);
        fp_send_result(req->req_id, TFILE_RES_ERR, 0u, NULL, 0u);
        return;
    }

    m_copy(&job->hdr, req, sizeof(tray_file_pick_req_t));
    job->hdr.title[sizeof(job->hdr.title) - 1u]         = '\0';
    job->hdr.init_dir[sizeof(job->hdr.init_dir) - 1u]   = '\0';
    job->hdr.init_name[sizeof(job->hdr.init_name) - 1u] = '\0';

    flen = req->filter_len;
    if (flen > TFILE_MAX_FILTER_BYTES) flen = TFILE_MAX_FILTER_BYTES;
    if (sizeof(tray_file_pick_req_t) + flen > len) {
        flen = len - (uint32_t)sizeof(tray_file_pick_req_t);
    }
    if (flen > 0u) {
        m_copy(job->filter_buf, buf + sizeof(tray_file_pick_req_t), flen);
    }
    job->hdr.filter_len = (uint16_t)flen;
    job->filter_buf[flen]      = '\0';
    job->filter_buf[flen + 1u] = '\0';

    hthr = CreateThread(NULL, 0, fp_worker_proc, job, 0, &tid);
    if (hthr) {
        CloseHandle(hthr);
    } else {
        EnterCriticalSection(&g_fp_cs);
        if (g_fp_active_req == req->req_id) g_fp_active_req = 0u;
        LeaveCriticalSection(&g_fp_cs);
        HeapFree(GetProcessHeap(), 0, job);
        fp_send_result(req->req_id, TFILE_RES_ERR, 0u, NULL, 0u);
    }
}

static void tray_handle_file_pick_cancel(uint32_t req_id) {
    EnterCriticalSection(&g_fp_cs);
    if (g_fp_active_req != 0u && (req_id == 0u || g_fp_active_req == req_id)) {
        g_fp_cancelled = 1;
        if (g_fp_active_hwnd && IsWindow(g_fp_active_hwnd)) {
            PostMessageA(g_fp_active_hwnd, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
            PostMessageA(g_fp_active_hwnd, WM_CLOSE, 0, 0);
        }
    }
    LeaveCriticalSection(&g_fp_cs);
}

static void dispatch_host_msg(uint16_t type, const uint8_t *buf, uint32_t len) {
    switch (type) {
        case TMSG_ICON_SET:
            tray_handle_icon_set(buf, len);
            break;
        case TMSG_ICON_DEL:
            if (len >= sizeof(tray_icon_del_t)) {
                tray_handle_icon_del(((const tray_icon_del_t *)buf)->id);
            }
            break;
        case TMSG_MENU_SHOW:
            tray_handle_menu_show(buf, len);
            break;
        case TMSG_NOTIFY:
            handle_notify_msg(buf, len);
            break;
        case TMSG_WIFI_STATE:
            if (len >= sizeof(tray_wifi_state_t)) {
                const tray_wifi_state_t *st = (const tray_wifi_state_t *)buf;
                uint8_t cnt = st->net_count;
                if (cnt > 24u) cnt = 24u;
                if (len >= sizeof(*st) + (uint32_t)cnt * sizeof(tray_wifi_net_t)) {
                    m_copy(&g_wifi_state, st, sizeof(*st));
                    g_wifi_net_cnt = cnt;
                    if (cnt > 0) m_copy(g_wifi_nets, buf + sizeof(*st), (size_t)cnt * sizeof(tray_wifi_net_t));
                    wifi_refresh_ui();
                }
            }
            break;
        case TMSG_SYSMON_DATA:
            if (len >= sizeof(tray_sysmon_data_t)) {
                const tray_sysmon_data_t *sm = (const tray_sysmon_data_t *)buf;
                uint16_t cnt = sm->proc_count;
                if (cnt > TSYSMON_MAX_PROCS) cnt = TSYSMON_MAX_PROCS;
                if (len >= sizeof(*sm) + (uint32_t)cnt * sizeof(tray_proc_info_t)) {
                    uint8_t c_pct = (uint8_t)(sm->cpu_pct_x10 / 10u);
                    uint8_t g_pct = (uint8_t)(sm->gpu_pct > 100u ? 100u : sm->gpu_pct);
                    if (c_pct > 100u) c_pct = 100u;
                    uint8_t saved_sched = g_sm_data.sched_flags;
                    m_copy(&g_sm_data, sm, sizeof(*sm));
                    if (g_sm_sched_hold_until != 0u &&
                        (int32_t)(g_sm_sched_hold_until - GetTickCount()) > 0) {
                        g_sm_data.sched_flags = (uint8_t)((g_sm_data.sched_flags & ~3u) | (saved_sched & 3u));
                    } else {
                        g_sm_sched_hold_until = 0u;
                    }
                    g_sm_proc_cnt = cnt;
                    if (cnt > 0) m_copy(g_sm_procs, buf + sizeof(*sm), (size_t)cnt * sizeof(tray_proc_info_t));
                    if (g_hist_count < HIST_SAMPLES) {
                        g_cpu_hist[g_hist_count] = c_pct;
                        g_gpu_hist[g_hist_count] = g_pct;
                        g_hist_count++;
                    } else {
                        int k;
                        for (k = 0; k < HIST_SAMPLES - 1; k++) {
                            g_cpu_hist[k] = g_cpu_hist[k + 1];
                            g_gpu_hist[k] = g_gpu_hist[k + 1];
                        }
                        g_cpu_hist[HIST_SAMPLES - 1] = c_pct;
                        g_gpu_hist[HIST_SAMPLES - 1] = g_pct;
                    }
                    sysmon_refresh_ui();
                }
            }
            break;
        case TMSG_ACTION_RESULT:
            if (len >= sizeof(tray_action_result_t)) {
                const tray_action_result_t *ar = (const tray_action_result_t *)buf;
                if (ar->target == TRES_WIFI && g_wifi_hwnd) {
                    SetDlgItemTextA(g_wifi_hwnd, IDC_WIFI_STATUS, ar->msg);
                } else if (ar->target == TRES_SYSMON && g_sm_hwnd) {
                    g_sm_sched_hold_until = 0u;
                    SetDlgItemTextA(g_sm_hwnd, IDC_SM_STATUS, ar->msg);
                } else if (ar->target == TRES_MEDIA && g_media_hwnd) {
                    SetDlgItemTextA(g_media_hwnd, IDC_MD_STATUS, ar->msg);
                }
            }
            break;
        case TMSG_OPEN_DIALOG:
            if (len >= sizeof(tray_open_dialog_t)) {
                uint8_t did = ((const tray_open_dialog_t *)buf)->dialog_id;
                if (did == TDLG_WIFI) show_wifi_dialog();
                else if (did == TDLG_SYSMON) show_sysmon_dialog();
                else if (did == TDLG_MEDIA) show_media_dialog();
            }
            break;
        case TMSG_MEDIA_STATE:
            media_handle_state(buf, len);
            break;
        case TMSG_TIME_SYNC:
            tray_handle_time_sync(buf, len);
            break;
        case TMSG_POWER_STATE:
            tray_handle_power_state(buf, len);
            break;
        case TMSG_FILE_PICK_REQ:
            tray_handle_file_pick_req(buf, len);
            break;
        case TMSG_FILE_PICK_CANCEL:
            if (len >= sizeof(tray_file_pick_cancel_t)) {
                tray_handle_file_pick_cancel(((const tray_file_pick_cancel_t *)buf)->req_id);
            }
            break;
        case TMSG_CLIP_IMG:
            tray_handle_clip_img(buf, len);
            break;
        case TMSG_GET_FG_RECT:
            tray_handle_get_fg_rect(buf, len);
            break;
        case TMSG_DEB_INFO:
            tray_handle_deb_info(buf, len);
            break;
        case TMSG_DEB_PROGRESS:
            tray_handle_deb_progress(buf, len);
            break;
        case TMSG_GUEST_SHUTDOWN:
            ExitWindowsEx(EWX_SHUTDOWN | EWX_POWEROFF, 0);
            break;
    }
}

static LRESULT CALLBACK main_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_wm_taskbar_created && msg == g_wm_taskbar_created) {
        tray_readd_all();
        return 0;
    }

    switch (msg) {
        case WM_TRAY_CB: {
            UINT ev = (UINT)lp;
            if (ev == WM_LBUTTONUP || ev == WM_RBUTTONUP || ev == WM_LBUTTONDBLCLK) {
                POINT pt;
                tray_icon_click_t ck;
                GetCursorPos(&pt);
                m_zero(&ck, sizeof(ck));
                ck.id     = (uint32_t)wp;
                ck.button = (ev == WM_RBUTTONUP) ? TCLICK_RIGHT :
                            (ev == WM_LBUTTONDBLCLK ? TCLICK_DBLCLICK : TCLICK_LEFT);
                ck.x      = (int16_t)pt.x;
                ck.y      = (int16_t)pt.y;
                send_host_msg(TMSG_ICON_CLICK, &ck, sizeof(ck));
            }
            return 0;
        }

        case WM_APP_NETMSG: {
            net_msg_pkt_t *pkt = (net_msg_pkt_t *)lp;
            if (pkt) {
                dispatch_host_msg(pkt->type, pkt->data, pkt->len);
                HeapFree(GetProcessHeap(), 0, pkt);
            }
            return 0;
        }

        case WM_APP_NETDISC:
            deb_handle_net_disconnect();
            tray_set_power_inhibit(0, 0);
            tray_handle_file_pick_cancel(0u);
            g_power_sync_valid = 0;
            return 0;

        case WM_APP_NETCONN:
            g_power_sync_valid = 0;
            tray_sync_power_state(0u, 1);
            return 0;

        case WM_APP_OPEN_MEDIA:
            show_media_dialog();
            return 0;

        case WM_SETTINGCHANGE:
            SetTimer(hwnd, TIMER_POWER_DEBOUNCE, 400u, NULL);
            return 0;

        case WM_SYSCOMMAND:
            if (((UINT)wp & 0xFFF0u) == SC_MONITORPOWER) {
                if (lp == 2 || lp == 1) {
                    tray_sync_power_state(TPWR_FLAG_FORCE_OFF, 1);
                } else if (lp == -1) {
                    tray_sync_power_state(TPWR_FLAG_FORCE_ON, 1);
                }
            }
            break;

        case WM_TIMECHANGE:
            if (g_ignore_timechange_until == 0u ||
                (int32_t)(g_ignore_timechange_until - GetTickCount()) <= 0) {
                SetTimer(hwnd, TIMER_TIME_DEBOUNCE, 400, NULL);
            }
            return 0;

        case WM_TIMER:
            if (wp == TIMER_TIME_DEBOUNCE) {
                KillTimer(hwnd, TIMER_TIME_DEBOUNCE);
                if (g_ignore_timechange_until == 0u ||
                    (int32_t)(g_ignore_timechange_until - GetTickCount()) <= 0) {
                    SYSTEMTIME st;
                    tray_time_msg_t tm;
                    GetLocalTime(&st);
                    if (st.wYear >= 1998u && st.wYear <= 2099u) {
                        tm.year   = st.wYear;
                        tm.month  = (uint8_t)st.wMonth;
                        tm.day    = (uint8_t)st.wDay;
                        tm.hour   = (uint8_t)st.wHour;
                        tm.minute = (uint8_t)st.wMinute;
                        tm.second = (uint8_t)st.wSecond;
                        tm.flags  = 0u;
                        send_host_msg(TMSG_TIME_SET, &tm, sizeof(tm));
                    }
                }
            } else if (wp == TIMER_POWER_KEEPALIVE) {
                if (g_power_inhibit) {
                    power_pulse_screensave_reset();
                } else {
                    KillTimer(hwnd, TIMER_POWER_KEEPALIVE);
                }
            } else if (wp == TIMER_POWER_DEBOUNCE) {
                KillTimer(hwnd, TIMER_POWER_DEBOUNCE);
                tray_sync_power_state(0u, 0);
            } else if (wp == TIMER_POWER_POLL) {
                tray_sync_power_state(0u, 0);
            }
            return 0;

        case WM_DESTROY:
            tray_set_power_inhibit(0, 0);
            KillTimer(hwnd, TIMER_POWER_POLL);
            KillTimer(hwnd, TIMER_POWER_DEBOUNCE);
            g_quit = 1;
            EnterCriticalSection(&g_tx_cs);
            if (g_sock != INVALID_SOCKET) {
                closesocket(g_sock);
                g_sock = INVALID_SOCKET;
            }
            LeaveCriticalSection(&g_tx_cs);
            tray_remove_all();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static DWORD WINAPI net_thread_proc(LPVOID unused) {
    (void)unused;
    while (!g_quit) {
        SOCKET s;
        struct sockaddr_in sa;
        int opt = 1;
        tray_hello_t hel;

        s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) { Sleep(1500); continue; }
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&opt, sizeof(opt));
        setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, (const char *)&opt, sizeof(opt));

        m_zero(&sa, sizeof(sa));
        sa.sin_family      = AF_INET;
        sa.sin_port        = htons(TRAY_DEFAULT_PORT);
        sa.sin_addr.s_addr = inet_addr("10.0.2.2");

        if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
            closesocket(s);
            Sleep(1500);
            continue;
        }

        EnterCriticalSection(&g_tx_cs);
        g_sock = s;
        LeaveCriticalSection(&g_tx_cs);

        hel.version = 8;
        hel.flags   = 0;
        send_host_msg(TMSG_HELLO, &hel, sizeof(hel));
        if (g_hwnd) {
            PostMessageA(g_hwnd, WM_APP_NETCONN, 0, 0);
        }
        if (g_media_open_on_hello && g_hwnd) {
            g_media_open_on_hello = 0;
            PostMessageA(g_hwnd, WM_APP_OPEN_MEDIA, 0, 0);
        }

        while (!g_quit) {
            tray_hdr_t h;
            net_msg_pkt_t *pkt;
            uint32_t max_len;
            if (!recv_all(s, &h, sizeof(h))) break;
            max_len = (h.type == TMSG_CLIP_IMG) ? TRAY_MAX_CLIP_BYTES : TRAY_MAX_PAYLOAD;
            if (h.magic != TRAY_MAGIC || h.len > max_len) break;
            pkt = (net_msg_pkt_t *)HeapAlloc(GetProcessHeap(), 0, sizeof(net_msg_pkt_t) + h.len);
            if (!pkt) break;
            pkt->type = h.type;
            pkt->len  = h.len;
            if (h.len > 0 && !recv_all(s, pkt->data, h.len)) {
                HeapFree(GetProcessHeap(), 0, pkt);
                break;
            }
            if (!PostMessageA(g_hwnd, WM_APP_NETMSG, 0, (LPARAM)pkt)) {
                HeapFree(GetProcessHeap(), 0, pkt);
            }
        }

        EnterCriticalSection(&g_tx_cs);
        if (g_sock == s) g_sock = INVALID_SOCKET;
        LeaveCriticalSection(&g_tx_cs);
        closesocket(s);
        if (!g_quit && g_hwnd) {
            PostMessageA(g_hwnd, WM_APP_NETDISC, 0, 0);
        }
        Sleep(1500);
    }
    return 0;
}

static void register_service_process(void) {
    typedef DWORD (WINAPI *pfn_rsp_t)(DWORD, DWORD);
    HMODULE hk = GetModuleHandleA("KERNEL32.DLL");
    if (hk) {
        pfn_rsp_t fn = (pfn_rsp_t)GetProcAddress(hk, "RegisterServiceProcess");
        if (fn) fn(0, 1);
    }
}

static int str_contains(const char *hay, const char *needle) {
    size_t i, j;
    if (!hay || !needle || !needle[0]) return 0;
    for (i = 0; hay[i]; i++) {
        for (j = 0; needle[j] && hay[i + j] == needle[j]; j++) {}
        if (!needle[j]) return 1;
    }
    return 0;
}

void __stdcall WinMainCRTStartup(void) {
    WSADATA wsa;
    HANDLE hMutex, hThread;
    WNDCLASSA wc;
    MSG msg;
    DWORD tid = 0;
    const char *cmdline = GetCommandLineA();

    if (str_contains(cmdline, "--quit") || str_contains(cmdline, "--replace")) {
        HWND old = FindWindowA("Win98PortalTrayMain", NULL);
        if (old) {
            int tries;
            PostMessageA(old, WM_CLOSE, 0, 0);
            for (tries = 0; tries < 25 && IsWindow(old); tries++) Sleep(100);
        }
        if (str_contains(cmdline, "--quit")) ExitProcess(0);
    }

    if (str_contains(cmdline, "--media")) {
        HWND cur = FindWindowA("Win98PortalTrayMain", NULL);
        if (cur) {
            PostMessageA(cur, WM_APP_OPEN_MEDIA, 0, 0);
            ExitProcess(0);
        }
        g_media_open_on_hello = 1;
    }

    hMutex = CreateMutexA(NULL, FALSE, "Win98PortalTraySingleInstance");
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(hMutex);
        ExitProcess(0);
    }

    register_service_process();
    fp_enable_win98_thumbnails();
    g_hinst = GetModuleHandleA(NULL);
    InitializeCriticalSection(&g_tx_cs);
    InitializeCriticalSection(&g_fp_cs);
    WSAStartup(MAKEWORD(2, 2), &wsa);
    InitCommonControls();

    g_font_ui   = CreateFontA(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              DEFAULT_QUALITY, DEFAULT_PITCH | FF_SWISS, "MS Sans Serif");
    g_font_bold = CreateFontA(-11, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                              ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              DEFAULT_QUALITY, DEFAULT_PITCH | FF_SWISS, "MS Sans Serif");
    g_font_title = CreateFontA(-15, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                               ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               DEFAULT_QUALITY, DEFAULT_PITCH | FF_SWISS, "MS Sans Serif");
    g_font_mono = CreateFontA(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              DEFAULT_QUALITY, FIXED_PITCH | FF_MODERN, "Courier New");

    m_zero(&wc, sizeof(wc));
    wc.lpfnWndProc   = main_wndproc;
    wc.hInstance     = g_hinst;
    wc.lpszClassName = "Win98PortalTrayMain";
    RegisterClassA(&wc);

    m_zero(&wc, sizeof(wc));
    wc.lpfnWndProc   = toast_wndproc;
    wc.hInstance     = g_hinst;
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_3DFACE);
    wc.lpszClassName = "Win98PortalToastWnd";
    RegisterClassA(&wc);

    m_zero(&wc, sizeof(wc));
    wc.lpfnWndProc   = wifi_wndproc;
    wc.hInstance     = g_hinst;
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hIcon         = LoadIconA(NULL, IDI_APPLICATION);
    wc.hbrBackground = GetSysColorBrush(COLOR_3DFACE);
    wc.lpszClassName = "Win98PortalWifiDlg";
    RegisterClassA(&wc);

    m_zero(&wc, sizeof(wc));
    wc.lpfnWndProc   = sysmon_wndproc;
    wc.hInstance     = g_hinst;
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hIcon         = LoadIconA(NULL, IDI_APPLICATION);
    wc.hbrBackground = GetSysColorBrush(COLOR_3DFACE);
    wc.lpszClassName = "Win98PortalSysMonDlg";
    RegisterClassA(&wc);

    m_zero(&wc, sizeof(wc));
    wc.lpfnWndProc   = deb_wndproc;
    wc.hInstance     = g_hinst;
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hIcon         = LoadIconA(NULL, IDI_APPLICATION);
    wc.hbrBackground = GetSysColorBrush(COLOR_3DFACE);
    wc.lpszClassName = "Win98PortalDebWizDlg";
    RegisterClassA(&wc);

    m_zero(&wc, sizeof(wc));
    wc.lpfnWndProc   = media_wndproc;
    wc.hInstance     = g_hinst;
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hIcon         = LoadIconA(NULL, IDI_APPLICATION);
    wc.hbrBackground = GetSysColorBrush(COLOR_3DFACE);
    wc.lpszClassName = "Win98PortalMediaDlg";
    RegisterClassA(&wc);

    m_zero(&wc, sizeof(wc));
    wc.lpfnWndProc   = media_page_wndproc;
    wc.hInstance     = g_hinst;
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_3DFACE);
    wc.lpszClassName = "Win98PortalMediaPage";
    RegisterClassA(&wc);

    g_wm_taskbar_created = RegisterWindowMessageA("TaskbarCreated");

    g_hwnd = CreateWindowExA(0, "Win98PortalTrayMain", "Portal98Tray", 0,
                             0, 0, 0, 0, NULL, NULL, g_hinst, NULL);
    if (!g_hwnd) ExitProcess(1);

    SetTimer(g_hwnd, TIMER_POWER_POLL, 10000u, NULL);
    hThread = CreateThread(NULL, 0, net_thread_proc, NULL, 0, &tid);

    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        if ((g_wifi_hwnd  && IsWindowVisible(g_wifi_hwnd)  && IsDialogMessageA(g_wifi_hwnd,  &msg)) ||
            (g_sm_hwnd    && IsWindowVisible(g_sm_hwnd)    && IsDialogMessageA(g_sm_hwnd,    &msg)) ||
            (g_deb_hwnd   && IsWindowVisible(g_deb_hwnd)   && IsDialogMessageA(g_deb_hwnd,   &msg)) ||
            (g_media_hwnd && IsWindowVisible(g_media_hwnd) && IsDialogMessageA(g_media_hwnd, &msg))) {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    g_quit = 1;
    if (hThread) {
        WaitForSingleObject(hThread, 1000);
        CloseHandle(hThread);
    }
    WSACleanup();
    DeleteCriticalSection(&g_fp_cs);
    DeleteCriticalSection(&g_tx_cs);
    ExitProcess(0);
}
