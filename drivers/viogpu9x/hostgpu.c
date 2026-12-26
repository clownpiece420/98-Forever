/*
 * hostgpu.c - Silent Win98SE Host GPU & Monitor Metadata Sync (HOSTGPU.EXE)
 *
 * Reads real host hardware identity written by win98-session to
 * L:\shared\.host-gpu.ini (VirtIO-9P \\VIOFS\LINUX\shared\.host-gpu.ini,
 * with legacy SMB1 \\LINUXHOST\SHARED\.host-gpu.ini fallback):
 *   NAME=NVIDIA GeForce GTX 1080 Ti (VirtIO-GPU)
 *   CHIP=GP102
 *   DAC=Integrated RAMDAC
 *   MONITOR=EIZO GX2MP
 * and syncs Win98 Display Properties, Device Manager, and DxDiag Display fields!
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef struct {
    char name[192];
    char chip[64];
    char dac[64];
    char monitor[128];
    char maxres[32];
} host_gpu_meta_t;

static int my_strlen(const char *s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

static int my_strcmp(const char *a, const char *b) {
    while (*a && (*a == *b)) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

static void my_strcpy(char *d, const char *s, int maxn) {
    int i = 0;
    while (s[i] && i < maxn - 1) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static int my_starts_with(const char *s, const char *pfx) {
    while (*pfx) {
        if (*s != *pfx) return 0;
        s++; pfx++;
    }
    return 1;
}

static int my_stricmp_sub(const char *hay, const char *needle) {
    int i, j;
    for (i = 0; hay[i]; i++) {
        for (j = 0; needle[j]; j++) {
            char c1 = hay[i + j];
            char c2 = needle[j];
            if (!c1) return 0;
            if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
            if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
            if (c1 != c2) break;
        }
        if (!needle[j]) return 1;
    }
    return 0;
}

static void parse_meta_buf(const char *buf, host_gpu_meta_t *m) {
    const char *p = buf;
    m->name[0] = '\0';
    m->chip[0] = '\0';
    my_strcpy(m->dac, "Integrated RAMDAC", sizeof(m->dac));
    m->monitor[0] = '\0';
    m->maxres[0] = '\0';

    while (*p) {
        char line[256];
        int n = 0;
        while (*p && *p != '\r' && *p != '\n' && n < 255) line[n++] = *p++;
        while (*p == '\r' || *p == '\n') p++;
        while (n > 0 && (line[n - 1] == ' ' || line[n - 1] == '\t')) n--;
        line[n] = '\0';
        if (n == 0) continue;

        if (my_starts_with(line, "NAME=")) {
            my_strcpy(m->name, line + 5, sizeof(m->name));
        } else if (my_starts_with(line, "CHIP=")) {
            my_strcpy(m->chip, line + 5, sizeof(m->chip));
        } else if (my_starts_with(line, "DAC=")) {
            my_strcpy(m->dac, line + 4, sizeof(m->dac));
        } else if (my_starts_with(line, "MONITOR=")) {
            my_strcpy(m->monitor, line + 8, sizeof(m->monitor));
        } else if (my_starts_with(line, "MAXRES=")) {
            my_strcpy(m->maxres, line + 7, sizeof(m->maxres));
        } else if (!m->name[0]) {
            my_strcpy(m->name, line, sizeof(m->name));
        }
    }
}

static int read_host_meta(host_gpu_meta_t *m) {
    /* Prefer native VirtIO-9P (L:\ and \\VIOFS\LINUX) first; delay legacy SMB1
     * (\\LINUXHOST) probes so Pure-VirtIO boots never stall on NetBIOS timeouts
     * while WIN98BRG.EXE finishes mounting L:\. */
    static const char *paths[8] = {
        "L:\\shared\\.host-gpu.ini",
        "\\\\VIOFS\\LINUX\\shared\\.host-gpu.ini",
        "L:\\shared\\.host-gpu.txt",
        "\\\\VIOFS\\LINUX\\shared\\.host-gpu.txt",
        "\\\\LINUXHOST\\SHARED\\.host-gpu.ini",
        "\\\\LINUXHOST\\SHARED\\.host-gpu.txt",
        "C:\\WINDOWS\\HOSTGPU.INI",
        "C:\\WINDOWS\\HOSTGPU.TXT"
    };
    char buf[1024];
    int attempt, p;
    for (attempt = 0; attempt < 24; attempt++) {
        for (p = 0; p < 8; p++) {
            HANDLE h;
            if (p >= 4 && p < 6 && attempt < 6) continue;  /* wait for 9P before SMB1 */
            if (p >= 6 && attempt < 16) continue;          /* prefer live 9P/SMB first */
            h = CreateFileA(paths[p], GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (h != INVALID_HANDLE_VALUE) {
                DWORD nr = 0;
                BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &nr, NULL);
                CloseHandle(h);
                if (ok && nr > 0) {
                    buf[nr] = '\0';
                    parse_meta_buf(buf, m);
                    if (m->name[0]) {
                        if (p < 6) {
                            HANDLE hc = CreateFileA("C:\\WINDOWS\\HOSTGPU.INI", GENERIC_WRITE, 0, NULL,
                                                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
                            if (hc != INVALID_HANDLE_VALUE) {
                                DWORD nw = 0;
                                WriteFile(hc, buf, nr, &nw, NULL);
                                CloseHandle(hc);
                            }
                        }
                        return 1;
                    }
                }
            }
        }
        Sleep(500);
    }
    return 0;
}

static void update_reg_str(HKEY hk, const char *val_name, const char *new_val) {
    char cur[256];
    DWORD ty = 0, sz = sizeof(cur);
    if (!new_val || !new_val[0]) return;
    if (RegQueryValueExA(hk, val_name, NULL, &ty, (LPBYTE)cur, &sz) == ERROR_SUCCESS &&
        ty == REG_SZ && my_strcmp(cur, new_val) == 0) {
        return;
    }
    RegSetValueExA(hk, val_name, 0, REG_SZ, (const BYTE *)new_val, (DWORD)(my_strlen(new_val) + 1));
}

static void sync_class_display(const host_gpu_meta_t *m) {
    HKEY hDisp = NULL;
    DWORD idx;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                      "System\\CurrentControlSet\\Services\\Class\\Display",
                      0, KEY_READ, &hDisp) != ERROR_SUCCESS) {
        return;
    }
    for (idx = 0; idx < 32; idx++) {
        char sub[64];
        DWORD slen = sizeof(sub);
        HKEY hSub = NULL;
        if (RegEnumKeyExA(hDisp, idx, sub, &slen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        if (RegOpenKeyExA(hDisp, sub, 0, KEY_READ | KEY_WRITE, &hSub) == ERROR_SUCCESS) {
            char desc[256], drv[128];
            DWORD ty = 0, sz;
            int match = 0;

            sz = sizeof(desc); desc[0] = '\0';
            if (RegQueryValueExA(hSub, "DriverDesc", NULL, &ty, (LPBYTE)desc, &sz) == ERROR_SUCCESS &&
                my_stricmp_sub(desc, "VirtIO-GPU")) {
                match = 1;
            }
            if (!match) {
                HKEY hDef = NULL;
                if (RegOpenKeyExA(hSub, "DEFAULT", 0, KEY_READ, &hDef) == ERROR_SUCCESS) {
                    sz = sizeof(drv); drv[0] = '\0';
                    if (RegQueryValueExA(hDef, "drv", NULL, &ty, (LPBYTE)drv, &sz) == ERROR_SUCCESS &&
                        my_stricmp_sub(drv, "viogpu9")) {
                        match = 1;
                    }
                    RegCloseKey(hDef);
                }
            }
            if (match) {
                HKEY hInfo = NULL;
                DWORD disp = 0;
                update_reg_str(hSub, "DriverDesc", m->name);
                if (RegCreateKeyExA(hSub, "INFO", 0, NULL, 0, KEY_READ | KEY_WRITE,
                                    NULL, &hInfo, &disp) == ERROR_SUCCESS) {
                    update_reg_str(hInfo, "ChipType", m->chip[0] ? m->chip : "VirtIO-GPU");
                    update_reg_str(hInfo, "DACType",  m->dac);
                    RegDeleteValueA(hInfo, "Revision");
                    RegCloseKey(hInfo);
                }
                /* Ensure 16-bpp & 8-bpp MODES subkeys exist so ChangeDisplaySettings / DDraw SetDisplayMode work! */
                {
                    static const char *m16[] = {
                        "MODES\\16\\640,480",  "MODES\\16\\800,600",   "MODES\\16\\1024,768",
                        "MODES\\16\\1152,864", "MODES\\16\\1280,720",  "MODES\\16\\1280,800",
                        "MODES\\16\\1280,1024","MODES\\16\\1440,900",  "MODES\\16\\1600,900",
                        "MODES\\16\\1600,1200",
                        "MODES\\8\\640,480",   "MODES\\8\\800,600",    "MODES\\8\\1024,768",
                        "MODES\\8\\1280,1024"
                    };
                    int mi;
                    for (mi = 0; mi < (int)(sizeof(m16) / sizeof(m16[0])); mi++) {
                        HKEY hM = NULL;
                        DWORD md = 0;
                        if (RegCreateKeyExA(hSub, m16[mi], 0, NULL, 0, KEY_WRITE,
                                            NULL, &hM, &md) == ERROR_SUCCESS) {
                            RegCloseKey(hM);
                        }
                    }
                }
            }
            RegCloseKey(hSub);
        }
    }
    RegCloseKey(hDisp);
}

static void sync_enum_pci(const host_gpu_meta_t *m) {
    HKEY hPci = NULL;
    DWORD i, j;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "Enum\\PCI", 0, KEY_READ, &hPci) != ERROR_SUCCESS) return;
    for (i = 0; i < 64; i++) {
        char dev[128];
        DWORD dlen = sizeof(dev);
        HKEY hDev = NULL;
        if (RegEnumKeyExA(hPci, i, dev, &dlen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        if (!my_stricmp_sub(dev, "VEN_1AF4&DEV_1050")) continue;
        if (RegOpenKeyExA(hPci, dev, 0, KEY_READ, &hDev) == ERROR_SUCCESS) {
            for (j = 0; j < 16; j++) {
                char inst[128];
                DWORD ilen = sizeof(inst);
                HKEY hInst = NULL;
                if (RegEnumKeyExA(hDev, j, inst, &ilen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
                if (RegOpenKeyExA(hDev, inst, 0, KEY_READ | KEY_WRITE, &hInst) == ERROR_SUCCESS) {
                    update_reg_str(hInst, "DeviceDesc", m->name);
                    RegCloseKey(hInst);
                }
            }
            RegCloseKey(hDev);
        }
    }
    RegCloseKey(hPci);
}

static void sync_monitor_name(const host_gpu_meta_t *m) {
    HKEY hRoot = NULL;
    DWORD i, j;
    if (!m->monitor[0]) return;

    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                      "System\\CurrentControlSet\\Services\\Class\\Monitor",
                      0, KEY_READ, &hRoot) == ERROR_SUCCESS) {
        for (i = 0; i < 16; i++) {
            char sub[64];
            DWORD sl = sizeof(sub);
            HKEY hSub = NULL;
            if (RegEnumKeyExA(hRoot, i, sub, &sl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
            if (RegOpenKeyExA(hRoot, sub, 0, KEY_READ | KEY_WRITE, &hSub) == ERROR_SUCCESS) {
                update_reg_str(hSub, "DriverDesc", m->monitor);
                RegCloseKey(hSub);
            }
        }
        RegCloseKey(hRoot);
    }

    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "Enum\\MONITOR", 0, KEY_READ, &hRoot) == ERROR_SUCCESS) {
        for (i = 0; i < 16; i++) {
            char dev[128];
            DWORD dl = sizeof(dev);
            HKEY hDev = NULL;
            if (RegEnumKeyExA(hRoot, i, dev, &dl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
            if (RegOpenKeyExA(hRoot, dev, 0, KEY_READ, &hDev) == ERROR_SUCCESS) {
                for (j = 0; j < 16; j++) {
                    char inst[128];
                    DWORD il = sizeof(inst);
                    HKEY hInst = NULL;
                    if (RegEnumKeyExA(hDev, j, inst, &il, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
                    if (RegOpenKeyExA(hDev, inst, 0, KEY_READ | KEY_WRITE, &hInst) == ERROR_SUCCESS) {
                        update_reg_str(hInst, "DeviceDesc", m->monitor);
                        if (m->maxres[0]) update_reg_str(hInst, "MaxResolution", m->maxres);
                        RegCloseKey(hInst);
                    }
                }
                RegCloseKey(hDev);
            }
        }
        RegCloseKey(hRoot);
    }
}

static void ensure_boot_autorun(void) {
    HKEY hRun = NULL;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                      "Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_READ | KEY_WRITE, &hRun) == ERROR_SUCCESS) {
        update_reg_str(hRun, "HostGPU", "C:\\WINDOWS\\SYSTEM\\HOSTGPU.EXE");
        RegDeleteValueA(hRun, "HostGpuSync");
        RegCloseKey(hRun);
    }
}

void __stdcall WinMainCRTStartup(void) {
    host_gpu_meta_t meta;
    ensure_boot_autorun();
    if (read_host_meta(&meta)) {
        sync_class_display(&meta);
        sync_enum_pci(&meta);
        sync_monitor_name(&meta);
    }
    ExitProcess(0);
}
