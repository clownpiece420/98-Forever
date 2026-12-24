/*
 * showcase.c - Win98SE 4K Desktop Automation & Control Helper (Zero CRT)
 *
 * Commands (CLI or line-by-line via "script <path>"):
 *   modes
 *   res <W> <H>              (temporary CDS mode switch)
 *   resreg <W> <H>           (CDS_UPDATEREGISTRY - resizes Explorer taskbar!)
 *   del <path>               (DeleteFileA)
 *   run <cwd> <cmdline...>   (CreateProcessA; use "-" for NULL cwd)
 *   sleep <ms>
 *   list
 *   move <substr> <x> <y> <w> <h> [client]
 *   top <substr>
 *   close <substr>
 *   startmenu
 *   script <path>
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>

static void m_memset(void *d, uint8_t v, size_t n) {
    uint8_t *p = (uint8_t *)d;
    while (n--) *p++ = v;
}

static size_t m_strlen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

static char to_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int m_streqi(const char *a, const char *b) {
    while (*a && *b) {
        if (to_lower(*a) != to_lower(*b)) return 0;
        a++; b++;
    }
    return (*a == 0 && *b == 0);
}

static int m_containsi(const char *hay, const char *ndl) {
    if (!*ndl) return 1;
    for (; *hay; hay++) {
        const char *h = hay, *n = ndl;
        while (*h && *n && to_lower(*h) == to_lower(*n)) { h++; n++; }
        if (!*n) return 1;
    }
    return 0;
}

static int m_atoi(const char *s) {
    int neg = 0, v = 0;
    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        s++;
    }
    return neg ? -v : v;
}

static HANDLE g_log = INVALID_HANDLE_VALUE;

static void log_open(void) {
    g_log = CreateFileA("\\\\linuxhost\\shared\\sc.log", GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_log == INVALID_HANDLE_VALUE) {
        g_log = CreateFileA("C:\\sc.log", GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    }
    if (g_log != INVALID_HANDLE_VALUE) {
        SetFilePointer(g_log, 0, NULL, FILE_END);
    }
}

static void log_str(const char *s) {
    if (g_log == INVALID_HANDLE_VALUE) return;
    DWORD wr = 0;
    WriteFile(g_log, s, (DWORD)m_strlen(s), &wr, NULL);
    FlushFileBuffers(g_log);
}

static void log_int(int v) {
    char buf[24];
    int p = 0;
    if (v < 0) { buf[p++] = '-'; v = -v; }
    char tmp[16];
    int n = 0;
    if (v == 0) tmp[n++] = '0';
    else while (v > 0 && n < 15) { tmp[n++] = (char)('0' + (v % 10)); v /= 10; }
    while (n > 0) buf[p++] = tmp[--n];
    buf[p] = '\0';
    log_str(buf);
}

static void log_hex(uint32_t v) {
    static const char hx[] = "0123456789ABCDEF";
    char buf[12];
    buf[0] = '0'; buf[1] = 'x';
    for (int i = 0; i < 8; i++) buf[2 + i] = hx[(v >> (28 - i * 4)) & 0xFu];
    buf[10] = '\0';
    log_str(buf);
}

static int parse_tokens(const char *line, char argv[][256], int max_args) {
    int argc = 0;
    while (*line && argc < max_args) {
        while (*line == ' ' || *line == '\t' || *line == '\r' || *line == '\n') line++;
        if (!*line || *line == '#') break;
        int n = 0;
        if (*line == '"') {
            line++;
            while (*line && *line != '"' && n < 255) argv[argc][n++] = *line++;
            if (*line == '"') line++;
        } else {
            while (*line && *line != ' ' && *line != '\t' && *line != '\r' && *line != '\n' && n < 255) {
                argv[argc][n++] = *line++;
            }
        }
        argv[argc][n] = '\0';
        argc++;
    }
    return argc;
}

typedef struct {
    const char *substr;
    HWND found;
    int list_mode;
} find_ctx_t;

static BOOL CALLBACK enum_cb(HWND hwnd, LPARAM lp) {
    find_ctx_t *ctx = (find_ctx_t *)lp;
    if (!IsWindowVisible(hwnd)) return TRUE;
    char title[256];
    char cls[128];
    title[0] = '\0';
    cls[0] = '\0';
    GetWindowTextA(hwnd, title, sizeof(title));
    GetClassNameA(hwnd, cls, sizeof(cls));
    if (ctx->list_mode) {
        RECT r = {0, 0, 0, 0};
        GetWindowRect(hwnd, &r);
        if (title[0] || m_containsi(cls, "Shell_TrayWnd")) {
            log_str("  HWND="); log_hex((uint32_t)(uintptr_t)hwnd);
            log_str(" cls=["); log_str(cls);
            log_str("] title=["); log_str(title);
            log_str("] rect=("); log_int(r.left); log_str(","); log_int(r.top);
            log_str(","); log_int(r.right - r.left); log_str("x"); log_int(r.bottom - r.top);
            log_str(")\r\n");
        }
        return TRUE;
    }
    if (title[0] && m_containsi(title, ctx->substr)) {
        ctx->found = hwnd;
        return FALSE;
    }
    if (cls[0] && m_containsi(cls, ctx->substr)) {
        ctx->found = hwnd;
        return FALSE;
    }
    return TRUE;
}

static HWND find_win(const char *substr) {
    find_ctx_t ctx;
    ctx.substr = substr;
    ctx.found = NULL;
    ctx.list_mode = 0;
    EnumWindows(enum_cb, (LPARAM)&ctx);
    return ctx.found;
}

static void exec_cmd(int argc, char argv[][256]) {
    if (argc < 1) return;
    const char *cmd = argv[0];

    if (m_streqi(cmd, "modes")) {
        log_str("=== Display Modes ===\r\n");
        DEVMODEA dm;
        for (DWORD i = 0; i < 256; i++) {
            m_memset(&dm, 0, sizeof(dm));
            dm.dmSize = sizeof(dm);
            if (!EnumDisplaySettingsA(NULL, i, &dm)) break;
            if (dm.dmBitsPerPel >= 24) {
                log_str("  "); log_int((int)dm.dmPelsWidth); log_str("x");
                log_int((int)dm.dmPelsHeight); log_str("x");
                log_int((int)dm.dmBitsPerPel); log_str("\r\n");
            }
        }
    } else if ((m_streqi(cmd, "res") || m_streqi(cmd, "resreg")) && argc >= 3) {
        int w = m_atoi(argv[1]);
        int h = m_atoi(argv[2]);
        DWORD flags = m_streqi(cmd, "resreg") ? CDS_UPDATEREGISTRY : 0;
        DEVMODEA dm;
        m_memset(&dm, 0, sizeof(dm));
        dm.dmSize = sizeof(dm);
        dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
        dm.dmPelsWidth = (DWORD)w;
        dm.dmPelsHeight = (DWORD)h;
        dm.dmBitsPerPel = 32;
        LONG rc = ChangeDisplaySettingsA(&dm, flags);
        log_str(cmd); log_str(" "); log_int(w); log_str("x"); log_int(h);
        log_str(" rc="); log_int((int)rc);
        log_str(" sm="); log_int(GetSystemMetrics(SM_CXSCREEN));
        log_str("x"); log_int(GetSystemMetrics(SM_CYSCREEN));
        log_str("\r\n");
    } else if (m_streqi(cmd, "del") && argc >= 2) {
        BOOL ok = DeleteFileA(argv[1]);
        log_str("del ["); log_str(argv[1]); log_str("] ok="); log_int(ok ? 1 : 0); log_str("\r\n");
    } else if (m_streqi(cmd, "sleep") && argc >= 2) {
        Sleep((DWORD)m_atoi(argv[1]));
    } else if (m_streqi(cmd, "run") && argc >= 3) {
        const char *cwd = m_streqi(argv[1], "-") ? NULL : argv[1];
        char cmdline[512];
        int p = 0;
        for (int i = 2; i < argc; i++) {
            if (i > 2 && p < 510) cmdline[p++] = ' ';
            /* Re-quote token if it contains spaces */
            int has_sp = 0;
            for (const char *q = argv[i]; *q; q++) if (*q == ' ') { has_sp = 1; break; }
            if (has_sp && p < 510) cmdline[p++] = '"';
            for (const char *q = argv[i]; *q && p < 510; q++) cmdline[p++] = *q;
            if (has_sp && p < 510) cmdline[p++] = '"';
        }
        cmdline[p] = '\0';
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        m_memset(&si, 0, sizeof(si));
        m_memset(&pi, 0, sizeof(pi));
        si.cb = sizeof(si);
        BOOL ok = CreateProcessA(NULL, cmdline, NULL, NULL, FALSE, 0, NULL, cwd, &si, &pi);
        log_str("run ["); log_str(cmdline); log_str("] ok="); log_int(ok ? 1 : 0);
        if (ok) {
            log_str(" pid="); log_int((int)pi.dwProcessId);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        } else {
            log_str(" err="); log_int((int)GetLastError());
        }
        log_str("\r\n");
    } else if (m_streqi(cmd, "list")) {
        log_str("=== Visible Windows ===\r\n");
        find_ctx_t ctx = { "", NULL, 1 };
        EnumWindows(enum_cb, (LPARAM)&ctx);
    } else if (m_streqi(cmd, "move") && argc >= 6) {
        HWND hwnd = find_win(argv[1]);
        int x = m_atoi(argv[2]);
        int y = m_atoi(argv[3]);
        int w = m_atoi(argv[4]);
        int h = m_atoi(argv[5]);
        int is_client = (argc >= 7 && m_streqi(argv[6], "client"));
        if (!hwnd) {
            log_str("move NOT FOUND: "); log_str(argv[1]); log_str("\r\n");
        } else {
            if (IsIconic(hwnd) || IsZoomed(hwnd)) {
                ShowWindow(hwnd, SW_RESTORE);
            }
            if (is_client) {
                DWORD style = (DWORD)GetWindowLongA(hwnd, GWL_STYLE);
                DWORD exstyle = (DWORD)GetWindowLongA(hwnd, GWL_EXSTYLE);
                BOOL has_menu = (GetMenu(hwnd) != NULL);
                RECT r = { 0, 0, w, h };
                AdjustWindowRectEx(&r, style, has_menu, exstyle);
                w = r.right - r.left;
                h = r.bottom - r.top;
            }
            SetWindowPos(hwnd, HWND_TOP, x, y, w, h, SWP_SHOWWINDOW);
            InvalidateRect(hwnd, NULL, TRUE);
            UpdateWindow(hwnd);
            RECT wr = {0,0,0,0}, cr = {0,0,0,0};
            GetWindowRect(hwnd, &wr);
            GetClientRect(hwnd, &cr);
            log_str("move OK ["); log_str(argv[1]); log_str("] win=(");
            log_int(wr.left); log_str(","); log_int(wr.top); log_str(",");
            log_int(wr.right - wr.left); log_str("x"); log_int(wr.bottom - wr.top);
            log_str(") client=("); log_int(cr.right); log_str("x"); log_int(cr.bottom);
            log_str(")\r\n");
        }
    } else if (m_streqi(cmd, "top") && argc >= 2) {
        HWND hwnd = find_win(argv[1]);
        if (hwnd) {
            SetForegroundWindow(hwnd);
            SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            log_str("top OK ["); log_str(argv[1]); log_str("]\r\n");
        } else {
            log_str("top NOT FOUND ["); log_str(argv[1]); log_str("]\r\n");
        }
    } else if (m_streqi(cmd, "close") && argc >= 2) {
        HWND hwnd = find_win(argv[1]);
        if (hwnd) {
            PostMessageA(hwnd, WM_CLOSE, 0, 0);
            log_str("close OK ["); log_str(argv[1]); log_str("]\r\n");
        } else {
            log_str("close NOT FOUND ["); log_str(argv[1]); log_str("]\r\n");
        }
    } else if (m_streqi(cmd, "startmenu")) {
        HWND tray = FindWindowA("Shell_TrayWnd", NULL);
        if (tray) {
            HWND btn = FindWindowExA(tray, NULL, "Button", NULL);
            if (btn) {
                SetForegroundWindow(tray);
                SendMessageA(btn, BM_CLICK, 0, 0);
                log_str("startmenu BM_CLICK OK\r\n");
            } else {
                PostMessageA(tray, WM_SYSCOMMAND, SC_TASKLIST, 0);
                log_str("startmenu SC_TASKLIST OK\r\n");
            }
        }
    }
}

static void run_script(const char *path) {
    HANDLE hf = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) {
        log_str("script OPEN FAILED: "); log_str(path); log_str("\r\n");
        return;
    }
    static char buf[32768];
    DWORD rd = 0;
    ReadFile(hf, buf, sizeof(buf) - 1, &rd, NULL);
    CloseHandle(hf);
    buf[rd] = '\0';

    char *p = buf;
    while (*p) {
        char *eol = p;
        while (*eol && *eol != '\n') eol++;
        char saved = *eol;
        *eol = '\0';
        char sargv[12][256];
        int sargc = parse_tokens(p, sargv, 12);
        if (sargc > 0) exec_cmd(sargc, sargv);
        if (!saved) break;
        p = eol + 1;
    }
}

void __stdcall WinMainCRTStartup(void) {
    char argv[12][256];
    int argc = parse_tokens(GetCommandLineA(), argv, 12);
    log_open();

    if (argc < 2) {
        log_str("No command\r\n");
        if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
        ExitProcess(1);
    }

    if (m_streqi(argv[1], "script") && argc >= 3) {
        run_script(argv[2]);
    } else {
        exec_cmd(argc - 1, &argv[1]);
    }

    if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
    ExitProcess(0);
}
