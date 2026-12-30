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
#include <commctrl.h>
#include <stdint.h>
#include "tray_proto.h"

typedef char _chk_tray_sysmon_data_sz[(sizeof(tray_sysmon_data_t) == 196) ? 1 : -1];
typedef char _chk_tray_proc_info_sz[(sizeof(tray_proc_info_t) == 128) ? 1 : -1];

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
#define TIMER_SYSMON_POLL   10
#define TIMER_TOAST_EXPIRE  20

#define SM_NUM_COLS         8
#define SM_COL_PID          0
#define SM_COL_CPU          1
#define SM_COL_RAM          2
#define SM_COL_NICE         3
#define SM_COL_CPUS         4
#define SM_COL_PORTAL       5
#define SM_COL_NAME         6
#define SM_COL_CMD          7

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

static void send_host_msg(uint16_t type, const void *payload, uint32_t len) {
    tray_hdr_t h;
    h.magic = TRAY_MAGIC;
    h.type  = type;
    h.flags = 0;
    h.len   = len;
    EnterCriticalSection(&g_tx_cs);
    if (g_sock != INVALID_SOCKET) {
        if (!send_all(g_sock, &h, sizeof(h)) ||
            (len > 0 && !send_all(g_sock, payload, len))) {
            closesocket(g_sock);
            g_sock = INVALID_SOCKET;
        }
    }
    LeaveCriticalSection(&g_tx_cs);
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

/* Recursive popup menu builder (handles submenus & separators cleanly!) */
static HMENU build_menu_level(const tray_menu_item_t *items, uint16_t count, uint32_t parent_id) {
    HMENU hm = CreatePopupMenu();
    uint16_t i;
    if (!hm) return NULL;
    for (i = 0; i < count; i++) {
        if (items[i].parent_id != parent_id) continue;
        if (items[i].flags & TMENU_SEP) {
            AppendMenuA(hm, MF_SEPARATOR, 0, NULL);
        } else if (items[i].flags & TMENU_SUBMENU) {
            HMENU sub = build_menu_level(items, count, items[i].item_id);
            UINT fl = MF_STRING | MF_POPUP;
            if (items[i].flags & TMENU_DISABLED) fl |= MF_GRAYED;
            AppendMenuA(hm, fl, (UINT_PTR)sub, items[i].label);
        } else {
            UINT fl = MF_STRING;
            if (items[i].flags & TMENU_DISABLED) fl |= MF_GRAYED;
            if (items[i].flags & TMENU_CHECKED)  fl |= MF_CHECKED;
            AppendMenuA(hm, fl, (UINT_PTR)items[i].item_id, items[i].label);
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

    if (len < sizeof(*req)) return;
    if (len < sizeof(*req) + (uint32_t)req->count * sizeof(tray_menu_item_t)) return;
    items = (const tray_menu_item_t *)(buf + sizeof(*req));

    hm = build_menu_level(items, req->count, 0);
    if (!hm) return;

    pt.x = req->x;
    pt.y = req->y;
    if (pt.x == 0 && pt.y == 0) GetCursorPos(&pt);

    SetForegroundWindow(g_hwnd);
    sel = (UINT)TrackPopupMenu(hm, TPM_RIGHTALIGN | TPM_BOTTOMALIGN | TPM_RETURNCMD | TPM_RIGHTBUTTON,
                               pt.x, pt.y, 0, g_hwnd, NULL);
    PostMessageA(g_hwnd, WM_NULL, 0, 0);
    DestroyMenu(hm);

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
 * Main Hidden Window Procedure & Network Receiver Thread
 * ========================================================================= */
typedef struct net_msg_pkt {
    uint16_t type;
    uint32_t len;
    uint8_t  data[1];
} net_msg_pkt_t;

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
                }
            }
            break;
        case TMSG_OPEN_DIALOG:
            if (len >= sizeof(tray_open_dialog_t)) {
                uint8_t did = ((const tray_open_dialog_t *)buf)->dialog_id;
                if (did == TDLG_WIFI) show_wifi_dialog();
                else if (did == TDLG_SYSMON) show_sysmon_dialog();
            }
            break;
        case TMSG_CLIP_IMG:
            tray_handle_clip_img(buf, len);
            break;
        case TMSG_GET_FG_RECT:
            tray_handle_get_fg_rect(buf, len);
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

        case WM_DESTROY:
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

        hel.version = 3;
        hel.flags   = 0;
        send_host_msg(TMSG_HELLO, &hel, sizeof(hel));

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

    hMutex = CreateMutexA(NULL, FALSE, "Win98PortalTraySingleInstance");
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(hMutex);
        ExitProcess(0);
    }

    register_service_process();
    g_hinst = GetModuleHandleA(NULL);
    InitializeCriticalSection(&g_tx_cs);
    WSAStartup(MAKEWORD(2, 2), &wsa);
    InitCommonControls();

    g_font_ui   = CreateFontA(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              DEFAULT_QUALITY, DEFAULT_PITCH | FF_SWISS, "MS Sans Serif");
    g_font_bold = CreateFontA(-11, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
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

    g_wm_taskbar_created = RegisterWindowMessageA("TaskbarCreated");

    g_hwnd = CreateWindowExA(0, "Win98PortalTrayMain", "Portal98Tray", 0,
                             0, 0, 0, 0, NULL, NULL, g_hinst, NULL);
    if (!g_hwnd) ExitProcess(1);

    hThread = CreateThread(NULL, 0, net_thread_proc, NULL, 0, &tid);

    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        if ((g_wifi_hwnd && IsWindowVisible(g_wifi_hwnd) && IsDialogMessageA(g_wifi_hwnd, &msg)) ||
            (g_sm_hwnd   && IsWindowVisible(g_sm_hwnd)   && IsDialogMessageA(g_sm_hwnd, &msg))) {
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
    DeleteCriticalSection(&g_tx_cs);
    ExitProcess(0);
}
