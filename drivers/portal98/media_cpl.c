/*
 * media_cpl.c - Genuine Windows 98 SE Control Panel Applet (C:\WINDOWS\SYSTEM\98MEDIA.CPL)
 *
 * Appears natively inside Start -> Settings -> Control Panel as "Drives & Media".
 * Zero-CRT MinGW i686 DLL exporting CPlApplet: double-clicking asks tray98.exe
 * to open/focus the native Drives & Media property sheet (or launches tray98.exe --media).
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cpl.h>
#include <stdint.h>

#define IDI_MEDIA_CPL       101
#define IDS_MEDIA_NAME      102
#define IDS_MEDIA_INFO      103
#define WM_APP_OPEN_MEDIA   (WM_APP + 4)

static HINSTANCE g_hinst = NULL;

static void s_copy(char *dst, const char *src, size_t cap) {
    size_t i = 0;
    if (!cap) return;
    while (src && src[i] && i + 1 < cap) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static void m_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    while (n--) *p++ = 0;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_hinst = hinst;
        DisableThreadLibraryCalls(hinst);
    }
    return TRUE;
}

LONG WINAPI CPlApplet(HWND hwndCPl, UINT uMsg, LPARAM lParam1, LPARAM lParam2) {
    (void)lParam1;
    switch (uMsg) {
        case CPL_INIT:
            return TRUE;

        case CPL_GETCOUNT:
            return 1;

        case CPL_INQUIRE: {
            LPCPLINFO info = (LPCPLINFO)lParam2;
            if (info) {
                info->idIcon = IDI_MEDIA_CPL;
                info->idName = IDS_MEDIA_NAME;
                info->idInfo = IDS_MEDIA_INFO;
                info->lData  = 0;
            }
            return 0;
        }

        case CPL_NEWINQUIRE: {
            LPNEWCPLINFOA ni = (LPNEWCPLINFOA)lParam2;
            if (ni) {
                m_zero(ni, sizeof(*ni));
                ni->dwSize = sizeof(NEWCPLINFOA);
                ni->hIcon  = LoadIconA(g_hinst, MAKEINTRESOURCEA(IDI_MEDIA_CPL));
                s_copy(ni->szName, "Drives and Media", sizeof(ni->szName));
                s_copy(ni->szInfo, "Mount ISO disc images, floppy disks, opt-in host drives, network shares, and virtual hard disks.", sizeof(ni->szInfo));
            }
            return 0;
        }

        case CPL_DBLCLK: {
            HWND hTray = FindWindowA("Win98PortalTrayMain", NULL);
            if (hTray) {
                PostMessageA(hTray, WM_APP_OPEN_MEDIA, 0, 0);
            } else {
                STARTUPINFOA si;
                PROCESS_INFORMATION pi;
                char cmd[128];
                m_zero(&si, sizeof(si));
                m_zero(&pi, sizeof(pi));
                si.cb = sizeof(si);
                s_copy(cmd, "C:\\TOOLS\\TRAY98.EXE --media", sizeof(cmd));
                if (CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, "C:\\TOOLS", &si, &pi)) {
                    CloseHandle(pi.hThread);
                    CloseHandle(pi.hProcess);
                } else {
                    MessageBoxA(hwndCPl,
                                "Could not contact C:\\TOOLS\\TRAY98.EXE.\nMake sure the 98-Forever guest tools are installed.",
                                "Drives & Media", MB_OK | MB_ICONWARNING);
                }
            }
            return 0;
        }

        case CPL_STOP:
        case CPL_EXIT:
            return 0;
    }
    return 0;
}
