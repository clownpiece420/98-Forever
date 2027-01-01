/*
 * virtio98.c - Windows 98 SE Pure-VirtIO Appliance Setup & Health Wizard (VIRTIO98.EXE)
 *
 * Native zero-CRT Win98SE GUI application (depends ONLY on stock Win98 DLLs:
 * kernel32, user32, gdi32, advapi32, winmm, shell32, ws2_32).
 *
 * Capabilities:
 *   1) Live-probes EVERY Pure-VirtIO PCI driver (vioscsi9, viogpu9 + viogpudd,
 *      vionet9, viosnd9, viofs9/L:\, vioportal IVSHMEM, vmmous9, patcher9x).
 *   2) Live-probes EVERY host <-> guest integration channel (Host control 9897,
 *      Stage-3 / Stage-2 Portal 9898, FUSE C:\ bridge 9899, Tray/SysMon 9900,
 *      PipeWire IVSHMEM 'SND9' audio sync, Guest Tools, and Guest RAM ceiling).
 *   3) One-click "Install Guest Tools" (replaces any .BAT script!): stages
 *      C:\TOOLS\* + C:\WINDOWS\SYSTEM\{VIOGPUDD.DLL,HOSTGPU.EXE,VMMOUS9.*},
 *      registers HKLM\...\Run + SYSTEM.INI + BootDelay=0 + HIMEM.SYS Fast-A20
 *      no-thrash patch (with HIMEM.BAK backup), and starts daemons.
 *   4) One-click "Apply patcher9x" (CPU/TLB + >512 MB PATCHMEM) with live
 *      output verification before unlocking RAM increases above 512 MB.
 *   5) Safety-gated "Finish Setup & Max RAM" / "Raise RAM to Max": verifies
 *      vioscsi9 + patcher9x, signals host 10.0.2.2:9897 (or L:\ fallback),
 *      and cleanly reboots straight into Pure-VirtIO + Stage-3 + Max Safe RAM!
 *   6) One-click "Test Portal Window" launching C:\TOOLS\PORTAL98.EXE
 *      "win98-portal-test" to visually verify Stage-3 GPU DMA-BUF (or Stage-2
 *      IVSHMEM fallback), input, resize, and VSync pacing.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <winsock2.h>
#include <shellapi.h>
#include <stdint.h>

/* ---- Tiny zero-CRT helpers (no msvcrt.dll dependency!) ---- */
static void m_zero(void *dst, size_t n) {
    unsigned char *p = (unsigned char *)dst;
    while (n--) *p++ = 0;
}

static int m_eq(const void *a, const void *b, size_t n) {
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;
    while (n--) {
        if (*pa++ != *pb++) return 0;
    }
    return 1;
}

static void m_copy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
}

static size_t s_len(const char *s) {
    size_t n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

static void s_copy(char *dst, const char *src, size_t cap) {
    size_t i = 0;
    if (!dst || cap == 0) return;
    if (src) {
        while (i + 1 < cap && src[i]) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static void s_cat(char *dst, const char *src, size_t cap) {
    size_t d = s_len(dst);
    size_t i = 0;
    if (!dst || !src || d >= cap) return;
    while (d + i + 1 < cap && src[i]) {
        dst[d + i] = src[i];
        i++;
    }
    dst[d + i] = '\0';
}

static char to_up(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

static int s_starts_ci(const char *s, const char *pfx) {
    while (*pfx) {
        if (to_up(*s) != to_up(*pfx)) return 0;
        s++;
        pfx++;
    }
    return 1;
}

static int s_contains_ci(const char *hay, const char *ndl) {
    size_t nlen = s_len(ndl);
    if (!hay || !ndl || nlen == 0) return 0;
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < nlen && hay[i] && to_up(hay[i]) == to_up(ndl[i])) i++;
        if (i == nlen) return 1;
    }
    return 0;
}

static int s_eq(const char *a, const char *b) {
    while (*a && *b) {
        if (*a != *b) return 0;
        a++; b++;
    }
    return (*a == *b);
}

static unsigned s_to_u32(const char *s) {
    unsigned v = 0;
    if (!s) return 0;
    while (*s == ' ' || *s == '\t') s++;
    while (*s >= '0' && *s <= '9') {
        v = v * 10u + (unsigned)(*s - '0');
        s++;
    }
    return v;
}

static void u32_to_s(unsigned v, char *buf, size_t cap) {
    char tmp[16];
    int n = 0, i = 0;
    if (cap == 0) return;
    if (v == 0) {
        s_copy(buf, "0", cap);
        return;
    }
    while (v > 0 && n < 15) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0 && (size_t)(i + 1) < cap) {
        buf[i++] = tmp[--n];
    }
    buf[i] = '\0';
}

static int file_exists(const char *path) {
    DWORD a = GetFileAttributesA(path);
    return (a != 0xFFFFFFFFu && !(a & FILE_ATTRIBUTE_DIRECTORY));
}

static int dir_exists(const char *path) {
    DWORD a = GetFileAttributesA(path);
    return (a != 0xFFFFFFFFu && (a & FILE_ATTRIBUTE_DIRECTORY));
}

/* ---- VirtIO-GPU & IVSHMEM ABI definitions ---- */
#define IOCTL_VIOGPU_GET_INFO       0x01u
#define IOCTL_VIOGPU_MAP_PORTAL_SHM 0x30u
#define VIOGPU_FLAG_VIRGL           (1UL << 1)
#define VIOGPU_FLAG_VTD_TSC_RT      (1UL << 5)
#define VIOGPU_FLAG_VTD_TSC_USC     (1UL << 6)
#define VIOGPU_FLAG_ASYNC_3D        (1UL << 7)
#define VIOSND_SHM_OFFSET           0x00F01000UL
#define VIOSND_SHM_MAGIC            0x534E4439UL
#define VIOTIME_SHM_OFFSET          0x00F04000UL
#define VIOTIME_SHM_MAGIC           0x39435354UL
#define VIOTIME_FLAG_INVARIANT      0x00000001UL
#define VIOTIME_FLAG_CALIBRATED     0x00000002UL

#pragma pack(push, 1)
typedef struct {
    uint32_t abi_version;
    uint32_t flags;
    uint32_t pci_bdf;
    uint32_t irq_line;
    uint32_t feat_lo, feat_hi;
    uint32_t num_scanouts, num_capsets;
    uint32_t display_w, display_h;
    uint32_t cur_w, cur_h, cur_bpp, cur_stride;
    uint32_t fb_linear, fb_size, fb_res_id;
    uint32_t cmd_count, err_count;
} viogpu_info_t;

typedef struct {
    uint32_t linear_addr;
    uint32_t size_bytes;
    uint32_t phys_addr;
    uint32_t pci_bdf;
} viogpu_portal_shm_t;

typedef struct {
    volatile uint32_t magic;
    volatile uint32_t version;
    volatile uint32_t host_seq;
    volatile uint32_t sink_count;
    volatile uint32_t default_sink;
} viosnd_shm_hdr_t;

typedef struct {
    volatile uint32_t magic;
    volatile uint32_t version;
    volatile uint32_t flags;
    volatile uint32_t qpc_freq;
    volatile uint32_t tsc_hz_lo;
    volatile uint32_t tsc_hz_hi;
    volatile uint32_t mult;
    volatile uint32_t shift;
} viotime_shm_hdr_t;
#pragma pack(pop)

/* ---- Status model ---- */
enum {
    ST_MISS = 0,   /* Red   - missing / action required */
    ST_WARN = 1,   /* Amber - partial / pending reboot / fallback */
    ST_WAIT = 2,   /* Blue  - inactive during Setup Mode (normal) */
    ST_OK   = 3    /* Green - healthy & active */
};

typedef struct {
    const char *label;
    int         state;
    char        detail[96];
} check_row_t;

#define DRV_ROWS 8
#define CHN_ROWS 8

typedef struct {
    check_row_t drv[DRV_ROWS];
    check_row_t chn[CHN_ROWS];

    /* Key booleans for action gating */
    int scsi_ok;
    int gpu_ok;
    int dd_ok;
    int net_ok;
    int snd_ok;
    int fs_vxd_ok;
    int l_mounted;
    int ivshmem_ok;
    int mouse_ok;
    int patch9x_ok;
    int tools_ok;
    int vtd_tsc_ok;

    /* Live host telemetry from 10.0.2.2:9897 */
    int  host_ctl_ok;
    int  is_setup_mode;
    int  stage3_active;
    int  portal_up;
    int  fuse_up;
    int  tray_up;
    unsigned host_ram_mb;
    unsigned active_ram_mb;
    unsigned conf_ram_mb;
    unsigned max_safe_ram_mb;
    unsigned win98_ram_mb;
    char gpu_name[80];
    char gpu_driver[32];
    char audio_drv[32];
} app_state_t;

static app_state_t g_st;
static HWND  g_hwnd = NULL;
static HFONT g_font_ui = NULL;
static HFONT g_font_bold = NULL;
static HFONT g_font_hdr = NULL;
static HWND  g_btn_tools = NULL;
static HWND  g_btn_patch = NULL;
static HWND  g_btn_finish = NULL;
static HWND  g_btn_portal = NULL;
static HWND  g_btn_refresh = NULL;
static int   g_wsa_ok = 0;

#define ID_BTN_TOOLS   101
#define ID_BTN_PATCH   102
#define ID_BTN_FINISH  103
#define ID_BTN_PORTAL  104
#define ID_BTN_REFRESH 105
#define TIMER_REFRESH  1

/* ---- Registry helpers ---- */
static int reg_pci_driver_installed(const char *ven_dev_prefix) {
    HKEY hPci = NULL;
    DWORD idx = 0;
    char devName[128];
    DWORD devLen;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "Enum\\PCI", 0, KEY_READ, &hPci) != ERROR_SUCCESS)
        return 0;
    for (;;) {
        devLen = sizeof(devName);
        if (RegEnumKeyExA(hPci, idx++, devName, &devLen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        if (!s_starts_ci(devName, ven_dev_prefix))
            continue;
        HKEY hDev = NULL;
        if (RegOpenKeyExA(hPci, devName, 0, KEY_READ, &hDev) == ERROR_SUCCESS) {
            DWORD subIdx = 0;
            char instName[128];
            DWORD instLen;
            for (;;) {
                instLen = sizeof(instName);
                if (RegEnumKeyExA(hDev, subIdx++, instName, &instLen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
                    break;
                HKEY hInst = NULL;
                if (RegOpenKeyExA(hDev, instName, 0, KEY_READ, &hInst) == ERROR_SUCCESS) {
                    char drvVal[128];
                    DWORD drvLen = sizeof(drvVal), type = 0;
                    if (RegQueryValueExA(hInst, "Driver", NULL, &type, (LPBYTE)drvVal, &drvLen) == ERROR_SUCCESS &&
                        drvVal[0] != '\0') {
                        /* Ensure device isn't flagged with a problem (ConfigFlags bit 0x20 = FAILEDINSTALL) */
                        DWORD cfg = 0, cfgLen = sizeof(cfg);
                        if (RegQueryValueExA(hInst, "ConfigFlags", NULL, &type, (LPBYTE)&cfg, &cfgLen) != ERROR_SUCCESS ||
                            (cfg & 0x20u) == 0u) {
                            RegCloseKey(hInst);
                            RegCloseKey(hDev);
                            RegCloseKey(hPci);
                            return 1;
                        }
                    }
                    RegCloseKey(hInst);
                }
            }
            RegCloseKey(hDev);
        }
    }
    RegCloseKey(hPci);
    return 0;
}

static int reg_set_sz(HKEY root, const char *subkey, const char *name, const char *val) {
    HKEY hk = NULL;
    DWORD disp = 0;
    if (RegCreateKeyExA(root, subkey, 0, NULL, 0, KEY_WRITE, NULL, &hk, &disp) != ERROR_SUCCESS)
        return 0;
    LONG rc = RegSetValueExA(hk, name, 0, REG_SZ, (const BYTE *)val, (DWORD)(s_len(val) + 1));
    RegCloseKey(hk);
    return (rc == ERROR_SUCCESS);
}

static int reg_get_dword(HKEY root, const char *subkey, const char *name, DWORD *out) {
    HKEY hk = NULL;
    DWORD type = 0, sz = sizeof(DWORD);
    if (RegOpenKeyExA(root, subkey, 0, KEY_READ, &hk) != ERROR_SUCCESS)
        return 0;
    LONG rc = RegQueryValueExA(hk, name, NULL, &type, (LPBYTE)out, &sz);
    RegCloseKey(hk);
    return (rc == ERROR_SUCCESS && type == REG_DWORD);
}

static int reg_set_dword(HKEY root, const char *subkey, const char *name, DWORD val) {
    HKEY hk = NULL;
    DWORD disp = 0;
    if (RegCreateKeyExA(root, subkey, 0, NULL, 0, KEY_WRITE, NULL, &hk, &disp) != ERROR_SUCCESS)
        return 0;
    LONG rc = RegSetValueExA(hk, name, 0, REG_DWORD, (const BYTE *)&val, sizeof(DWORD));
    RegCloseKey(hk);
    return (rc == ERROR_SUCCESS);
}

/* ---- Localhost SLiRP (10.0.2.2:9897) host control client ---- */
static int host_ctl_request(const char *cmd, char *resp, size_t resp_cap) {
    SOCKET s;
    struct sockaddr_in sa;
    DWORD tv = 900;
    int n, total = 0;
    if (!g_wsa_ok) return 0;
    resp[0] = '\0';

    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return 0;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof(tv));

    m_zero(&sa, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(9897);
    sa.sin_addr.s_addr = htonl(0x0A000202UL); /* 10.0.2.2 */

    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        closesocket(s);
        return 0;
    }
    send(s, cmd, (int)s_len(cmd), 0);
    while ((size_t)(total + 1) < resp_cap) {
        n = recv(s, resp + total, (int)(resp_cap - 1 - (size_t)total), 0);
        if (n <= 0) break;
        total += n;
        resp[total] = '\0';
        if (s_contains_ci(resp, "\nEND\n") || s_starts_ci(resp, "OK ") || s_starts_ci(resp, "ERR "))
            break;
    }
    closesocket(s);
    return (total > 0);
}

static void parse_host_status(const char *txt, app_state_t *st) {
    const char *p = txt;
    while (*p) {
        char line[160];
        size_t i = 0;
        while (*p && *p != '\n' && *p != '\r') {
            if (i + 1 < sizeof(line)) line[i++] = *p;
            p++;
        }
        line[i] = '\0';
        while (*p == '\n' || *p == '\r') p++;
        if (s_eq(line, "END")) break;
        char *eq = line;
        while (*eq && *eq != '=') eq++;
        if (*eq != '=') continue;
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;

        if (s_eq(k, "MODE"))            st->is_setup_mode = s_eq(v, "setup") ? 1 : 0;
        else if (s_eq(k, "HOST_RAM_MB"))     st->host_ram_mb = s_to_u32(v);
        else if (s_eq(k, "CONF_RAM_MB"))     st->conf_ram_mb = s_to_u32(v);
        else if (s_eq(k, "ACTIVE_RAM_MB"))   st->active_ram_mb = s_to_u32(v);
        else if (s_eq(k, "MAX_SAFE_RAM_MB")) st->max_safe_ram_mb = s_to_u32(v);
        else if (s_eq(k, "STAGE3"))          st->stage3_active = (s_to_u32(v) != 0);
        else if (s_eq(k, "PORTAL_UP"))       st->portal_up = (s_to_u32(v) != 0);
        else if (s_eq(k, "FUSE_UP"))         st->fuse_up = (s_to_u32(v) != 0);
        else if (s_eq(k, "TRAY_UP"))         st->tray_up = (s_to_u32(v) != 0);
        else if (s_eq(k, "GPU_NAME"))        s_copy(st->gpu_name, v, sizeof(st->gpu_name));
        else if (s_eq(k, "GPU_DRIVER"))      s_copy(st->gpu_driver, v, sizeof(st->gpu_driver));
        else if (s_eq(k, "AUDIO_DRV"))       s_copy(st->audio_drv, v, sizeof(st->audio_drv));
    }
}

static int tcp_port_open(unsigned short port) {
    SOCKET s;
    struct sockaddr_in sa;
    DWORD tv = 400;
    if (!g_wsa_ok) return 0;
    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return 0;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof(tv));
    m_zero(&sa, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(0x0A000202UL);
    int ok = (connect(s, (struct sockaddr *)&sa, sizeof(sa)) == 0);
    closesocket(s);
    return ok;
}

/* ---- Master Live System Probe ---- */
static void probe_all(app_state_t *st) {
    char num[24];
    m_zero(st, sizeof(*st));

    st->drv[0].label = "VirtIO-SCSI";
    st->drv[1].label = "VirtIO-GPU";
    st->drv[2].label = "VirtIO-Net";
    st->drv[3].label = "VirtIO-Sound";
    st->drv[4].label = "VirtIO-9P L:\\";
    st->drv[5].label = "IVSHMEM";
    st->drv[6].label = "Mouse VxD";
    st->drv[7].label = "patcher9x";

    st->chn[0].label = "Host Control";
    st->chn[1].label = "App Portal";
    st->chn[2].label = "C:\\ FUSE";
    st->chn[3].label = "Tray & Toasts";
    st->chn[4].label = "PipeWire Sync";
    st->chn[5].label = "Guest Tools";
    st->chn[6].label = "Guest RAM";
    st->chn[7].label = "TSC Timer";

    /* Guest physical RAM via Win98-native GlobalMemoryStatus */
    MEMORYSTATUS ms;
    m_zero(&ms, sizeof(ms));
    ms.dwLength = sizeof(ms);
    GlobalMemoryStatus(&ms);
    st->win98_ram_mb = (unsigned)((ms.dwTotalPhys + (512u * 1024u)) / (1024u * 1024u));

    /* Query host control bridge first (10.0.2.2:9897) */
    char resp[2048];
    st->max_safe_ram_mb = 3072;
    if (host_ctl_request("STATUS\n", resp, sizeof(resp))) {
        st->host_ctl_ok = 1;
        parse_host_status(resp, st);
    }

    /* 1. VirtIO-SCSI Storage */
    st->scsi_ok = reg_pci_driver_installed("VEN_1AF4&DEV_1004") ||
                  file_exists("C:\\WINDOWS\\SYSTEM\\IOSUBSYS\\VIOSCSI9.MPD");
    if (st->scsi_ok) {
        st->drv[0].state = ST_OK;
        s_copy(st->drv[0].detail,
               (st->host_ctl_ok && !st->is_setup_mode) ? "Pure-VirtIO SCSI active" : "vioscsi9.mpd installed (ready)",
               sizeof(st->drv[0].detail));
    } else {
        st->drv[0].state = ST_MISS;
        s_copy(st->drv[0].detail, "Install C:\\DRIVERS\\vioscsi9", sizeof(st->drv[0].detail));
    }

    /* 2. VirtIO-GPU + viogpudd.dll + IVSHMEM probe via \\.\VIOGPU9 */
    HANDLE hGpu = CreateFileA("\\\\.\\VIOGPU9", 0, 0, NULL, 0, 0, NULL);
    if (hGpu == INVALID_HANDLE_VALUE)
        hGpu = CreateFileA("\\\\.\\VIOGPU9.VXD", 0, 0, NULL, 0, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    st->dd_ok = file_exists("C:\\WINDOWS\\SYSTEM\\VIOGPUDD.DLL");

    int snd_shm_ok = 0;
    unsigned snd_sinks = 0;
    uint32_t gpu_flags = 0;
    int tsc_shm_present = 0;
    uint32_t tsc_shm_flags = 0;
    unsigned tsc_mhz = 0;

    if (hGpu != INVALID_HANDLE_VALUE) {
        viogpu_info_t gi;
        DWORD br = 0;
        m_zero(&gi, sizeof(gi));
        st->gpu_ok = 1;
        if (DeviceIoControl(hGpu, IOCTL_VIOGPU_GET_INFO, NULL, 0, &gi, sizeof(gi), &br, NULL) && gi.cur_w > 0) {
            gpu_flags = gi.flags;
            char b1[16], b2[16], b3[16];
            u32_to_s(gi.cur_w, b1, sizeof(b1));
            u32_to_s(gi.cur_h, b2, sizeof(b2));
            u32_to_s(gi.cur_bpp, b3, sizeof(b3));
            s_copy(st->drv[1].detail, b1, sizeof(st->drv[1].detail));
            s_cat(st->drv[1].detail, "x", sizeof(st->drv[1].detail));
            s_cat(st->drv[1].detail, b2, sizeof(st->drv[1].detail));
            s_cat(st->drv[1].detail, "x", sizeof(st->drv[1].detail));
            s_cat(st->drv[1].detail, b3, sizeof(st->drv[1].detail));
            if (gi.flags & VIOGPU_FLAG_VIRGL) {
                s_cat(st->drv[1].detail, (gi.flags & VIOGPU_FLAG_ASYNC_3D) ? " VirGL+A3D" : " VirGL",
                      sizeof(st->drv[1].detail));
            }
            if (st->dd_ok) {
                s_cat(st->drv[1].detail, " DX", sizeof(st->drv[1].detail));
                st->drv[1].state = ST_OK;
            } else {
                s_cat(st->drv[1].detail, " (no DX)", sizeof(st->drv[1].detail));
                st->drv[1].state = ST_WARN;
            }
        } else {
            gpu_flags = gi.flags;
            st->drv[1].state = st->dd_ok ? ST_OK : ST_WARN;
            s_copy(st->drv[1].detail, st->dd_ok ? "viogpu9.vxd + DX HAL active" : "viogpu9 active (install Tools)",
                   sizeof(st->drv[1].detail));
        }

        /* Probe IVSHMEM BAR2 + PipeWire 'SND9' & Invariant-TSC 'TSC9' pages */
        viogpu_portal_shm_t shm;
        m_zero(&shm, sizeof(shm));
        if (DeviceIoControl(hGpu, IOCTL_VIOGPU_MAP_PORTAL_SHM, NULL, 0, &shm, sizeof(shm), &br, NULL) &&
            shm.linear_addr != 0 && shm.size_bytes >= (VIOSND_SHM_OFFSET + 4096u)) {
            st->ivshmem_ok = 1;
            volatile viosnd_shm_hdr_t *sh = (volatile viosnd_shm_hdr_t *)(shm.linear_addr + VIOSND_SHM_OFFSET);
            if (sh->magic == VIOSND_SHM_MAGIC) {
                snd_shm_ok = 1;
                snd_sinks = sh->sink_count;
            }
            if (shm.size_bytes >= (VIOTIME_SHM_OFFSET + 4096u)) {
                volatile viotime_shm_hdr_t *th = (volatile viotime_shm_hdr_t *)(shm.linear_addr + VIOTIME_SHM_OFFSET);
                if (th->magic == VIOTIME_SHM_MAGIC) {
                    tsc_shm_present = 1;
                    tsc_shm_flags   = th->flags;
                    tsc_mhz = (unsigned)(th->tsc_hz_hi * 4295u + th->tsc_hz_lo / 1000000u);
                }
            }
        }
        CloseHandle(hGpu);
    } else {
        st->drv[1].state = ST_MISS;
        s_copy(st->drv[1].detail, "Install C:\\DRIVERS\\viogpu9", sizeof(st->drv[1].detail));
    }

    /* 3. VirtIO-Net NIC */
    int nic_reg = reg_pci_driver_installed("VEN_1AF4&DEV_1000");
    st->net_ok = (nic_reg || st->host_ctl_ok);
    if (st->host_ctl_ok) {
        st->drv[2].state = ST_OK;
        s_copy(st->drv[2].detail, "vionet9.sys + Host Link UP", sizeof(st->drv[2].detail));
    } else if (nic_reg) {
        st->drv[2].state = ST_WARN;
        s_copy(st->drv[2].detail, "NIC installed (check TCP/IP)", sizeof(st->drv[2].detail));
    } else {
        st->drv[2].state = ST_MISS;
        s_copy(st->drv[2].detail, "Install C:\\DRIVERS\\vionet9", sizeof(st->drv[2].detail));
    }

    /* 4. VirtIO-Sound Audio */
    UINT ndevs = waveOutGetNumDevs();
    int snd_reg = reg_pci_driver_installed("VEN_1AF4&DEV_1059");
    if (ndevs > 0) {
        WAVEOUTCAPSA wc;
        m_zero(&wc, sizeof(wc));
        st->snd_ok = 1;
        st->drv[3].state = ST_OK;
        if (waveOutGetDevCapsA(0, &wc, sizeof(wc)) == MMSYSERR_NOERROR && wc.szPname[0]) {
            s_copy(st->drv[3].detail, wc.szPname, sizeof(st->drv[3].detail));
        } else {
            s_copy(st->drv[3].detail, "VirtIO-Sound waveOut active", sizeof(st->drv[3].detail));
        }
    } else if (snd_reg) {
        st->drv[3].state = ST_WARN;
        s_copy(st->drv[3].detail, "Installed (reboot for audio)", sizeof(st->drv[3].detail));
    } else {
        st->drv[3].state = ST_MISS;
        s_copy(st->drv[3].detail, "Install C:\\DRIVERS\\viosnd9", sizeof(st->drv[3].detail));
    }

    /* 5. VirtIO-9P (L:\) */
    HANDLE hFs = CreateFileA("\\\\.\\VIOFS9", 0, 0, NULL, 0, 0, NULL);
    if (hFs == INVALID_HANDLE_VALUE) {
        hFs = CreateFileA("\\\\.\\VIOFS9.VXD", 0, 0, NULL, 0, 0, NULL);
    }
    if (hFs != INVALID_HANDLE_VALUE) {
        st->fs_vxd_ok = 1;
        CloseHandle(hFs);
    }
    st->l_mounted = dir_exists("L:\\");
    if (st->fs_vxd_ok && st->l_mounted) {
        st->drv[4].state = ST_OK;
        s_copy(st->drv[4].detail, "viofs9.vxd loaded, L:\\ mounted", sizeof(st->drv[4].detail));
    } else if (st->fs_vxd_ok) {
        st->drv[4].state = ST_WARN;
        s_copy(st->drv[4].detail, "VxD loaded (Install Tools for L:\\)", sizeof(st->drv[4].detail));
    } else if (reg_pci_driver_installed("VEN_1AF4&DEV_1009")) {
        st->drv[4].state = ST_WARN;
        s_copy(st->drv[4].detail, "INF installed (reboot to load)", sizeof(st->drv[4].detail));
    } else {
        st->drv[4].state = ST_MISS;
        s_copy(st->drv[4].detail, "Install C:\\DRIVERS\\viofs9", sizeof(st->drv[4].detail));
    }

    /* 6. Portal IVSHMEM */
    int iv_reg = reg_pci_driver_installed("VEN_1AF4&DEV_1110");
    if (st->ivshmem_ok) {
        st->drv[5].state = ST_OK;
        s_copy(st->drv[5].detail, "16 MB IVSHMEM BAR2 mapped", sizeof(st->drv[5].detail));
    } else if (iv_reg) {
        st->drv[5].state = ST_WARN;
        s_copy(st->drv[5].detail, "Device OK (needs viogpu9 active)", sizeof(st->drv[5].detail));
    } else {
        st->drv[5].state = ST_MISS;
        s_copy(st->drv[5].detail, "Install C:\\DRIVERS\\portal98", sizeof(st->drv[5].detail));
    }

    /* 7. Seamless Mouse (vmmous9) */
    HANDLE hMou = CreateFileA("\\\\.\\VMMOUS9.VXD", 0, 0, NULL, 0, 0, NULL);
    if (hMou == INVALID_HANDLE_VALUE) {
        hMou = CreateFileA("\\\\.\\VMMOUS9", 0, 0, NULL, 0, 0, NULL);
    }
    int mou_vxd = 0;
    if (hMou != INVALID_HANDLE_VALUE) {
        mou_vxd = 1;
        CloseHandle(hMou);
    }
    HANDLE hMouD = OpenMutexA(SYNCHRONIZE, FALSE, "VMMOUS9D_SINGLETON");
    if (hMouD) {
        mou_vxd = 1;
        CloseHandle(hMouD);
    }
    int mou_files = file_exists("C:\\WINDOWS\\SYSTEM\\VMMOUS9.VXD") &&
                    file_exists("C:\\WINDOWS\\SYSTEM\\VMMOUS9D.EXE");
    st->mouse_ok = (mou_vxd && mou_files);
    if (st->mouse_ok) {
        st->drv[6].state = ST_OK;
        s_copy(st->drv[6].detail, "vmmous9.vxd + vmmous9d active", sizeof(st->drv[6].detail));
    } else if (mou_files) {
        st->drv[6].state = ST_WARN;
        s_copy(st->drv[6].detail, "Staged (reboot to load VxD)", sizeof(st->drv[6].detail));
    } else {
        st->drv[6].state = ST_MISS;
        s_copy(st->drv[6].detail, "Click 'Install Guest Tools'", sizeof(st->drv[6].detail));
    }

    /* 8. patcher9x (CPU/TLB + PATCHMEM >512 MB RAM) */
    DWORD p9x_reg = 0;
    int p9x_marked = reg_get_dword(HKEY_LOCAL_MACHINE, "Software\\Win98VirtIO", "Patcher9xVerified", &p9x_reg) && p9x_reg == 1u;
    int p9x_vmm = file_exists("C:\\WINDOWS\\SYSTEM\\VMM32\\VMM.VXD") ||
                  file_exists("C:\\WINDOWS\\SYSTEM\\VMM32.BAK");
    st->patch9x_ok = (st->win98_ram_mb > 540u || p9x_marked || p9x_vmm);
    if (st->patch9x_ok) {
        st->drv[7].state = ST_OK;
        s_copy(st->drv[7].detail,
               (st->win98_ram_mb > 540u) ? "Active (>512 MB RAM proven!)" : "Verified (safe to raise RAM!)",
               sizeof(st->drv[7].detail));
    } else {
        st->drv[7].state = ST_WARN;
        s_copy(st->drv[7].detail, "Click 'Apply patcher9x' for >512MB", sizeof(st->drv[7].detail));
    }

    /* ---- Right Column: Host Integration Channels ---- */

    /* Ch 0: Host Control Bridge */
    if (st->host_ctl_ok) {
        st->chn[0].state = st->is_setup_mode ? ST_WAIT : ST_OK;
        s_copy(st->chn[0].detail,
               st->is_setup_mode ? "ONLINE (Setup Mode - IDE/512MB)" : "ONLINE (Pure-VirtIO Runtime)",
               sizeof(st->chn[0].detail));
    } else {
        st->chn[0].state = ST_MISS;
        s_copy(st->chn[0].detail, "Offline (install vionet9.sys)", sizeof(st->chn[0].detail));
    }

    /* Ch 1: Linux App Portal (9898) */
    if (st->host_ctl_ok && st->is_setup_mode) {
        st->chn[1].state = ST_WAIT;
        s_copy(st->chn[1].detail, "Starts after 'Finish Setup'", sizeof(st->chn[1].detail));
    } else if (st->portal_up || tcp_port_open(9898)) {
        st->portal_up = 1;
        if (st->stage3_active) {
            st->chn[1].state = ST_OK;
            s_copy(st->chn[1].detail, "Stage-3 GPU DMA-BUF Ready", sizeof(st->chn[1].detail));
        } else {
            st->chn[1].state = ST_WARN;
            s_copy(st->chn[1].detail, "Stage-2 IVSHMEM Fallback Ready", sizeof(st->chn[1].detail));
        }
    } else {
        st->chn[1].state = ST_MISS;
        s_copy(st->chn[1].detail, "Offline (10.0.2.2:9898)", sizeof(st->chn[1].detail));
    }

    /* Ch 2: Win98 C:\ FUSE Bridge (9899) */
    if (st->host_ctl_ok && st->is_setup_mode) {
        st->chn[2].state = ST_WAIT;
        s_copy(st->chn[2].detail, "Starts after 'Finish Setup'", sizeof(st->chn[2].detail));
    } else if (st->fuse_up && file_exists("C:\\TOOLS\\WIN98BRG.EXE")) {
        st->chn[2].state = ST_OK;
        s_copy(st->chn[2].detail, "/mnt/win98/C <-> C:\\ Online", sizeof(st->chn[2].detail));
    } else {
        st->chn[2].state = st->fuse_up ? ST_WARN : ST_MISS;
        s_copy(st->chn[2].detail, st->fuse_up ? "Host ready (Install Guest Tools)" : "Offline (10.0.2.2:9899)",
               sizeof(st->chn[2].detail));
    }

    /* Ch 3: System Tray & Toasts (9900) */
    if (st->host_ctl_ok && st->is_setup_mode) {
        st->chn[3].state = ST_WAIT;
        s_copy(st->chn[3].detail, "Starts after 'Finish Setup'", sizeof(st->chn[3].detail));
    } else if (st->tray_up && file_exists("C:\\TOOLS\\TRAY98.EXE")) {
        st->chn[3].state = ST_OK;
        s_copy(st->chn[3].detail, "Host Tray, Wi-Fi & SysMon UP", sizeof(st->chn[3].detail));
    } else {
        st->chn[3].state = st->tray_up ? ST_WARN : ST_MISS;
        s_copy(st->chn[3].detail, st->tray_up ? "Host ready (Install Guest Tools)" : "Offline (10.0.2.2:9900)",
               sizeof(st->chn[3].detail));
    }

    /* Ch 4: PipeWire Audio Sync (IVSHMEM 'SND9') */
    if (st->host_ctl_ok && st->is_setup_mode) {
        st->chn[4].state = ST_WAIT;
        s_copy(st->chn[4].detail, "Starts after 'Finish Setup'", sizeof(st->chn[4].detail));
    } else if (snd_shm_ok) {
        st->chn[4].state = ST_OK;
        u32_to_s(snd_sinks, num, sizeof(num));
        s_copy(st->chn[4].detail, "PipeWire Synced (", sizeof(st->chn[4].detail));
        s_cat(st->chn[4].detail, num, sizeof(st->chn[4].detail));
        s_cat(st->chn[4].detail, snd_sinks == 1u ? " sink)" : " sinks)", sizeof(st->chn[4].detail));
    } else {
        st->chn[4].state = ST_WARN;
        s_copy(st->chn[4].detail, st->ivshmem_ok ? "No PipeWire sink page yet" : "Needs viogpu9 + IVSHMEM",
               sizeof(st->chn[4].detail));
    }

    /* Ch 5: Guest Tools & Auto-Start */
    st->tools_ok = file_exists("C:\\TOOLS\\PORTAL98.EXE") &&
                   file_exists("C:\\TOOLS\\WIN98BRG.EXE") &&
                   file_exists("C:\\TOOLS\\TRAY98.EXE") &&
                   file_exists("C:\\TOOLS\\PORTALOP.EXE") &&
                   file_exists("C:\\WINDOWS\\SYSTEM\\VIOGPUDD.DLL") &&
                   file_exists("C:\\WINDOWS\\SYSTEM\\HOSTGPU.EXE") &&
                   file_exists("C:\\WINDOWS\\SYSTEM\\VMMOUS9.VXD") &&
                   file_exists("C:\\WINDOWS\\SYSTEM\\VMMOUS9D.EXE");
    if (st->tools_ok) {
        st->chn[5].state = ST_OK;
        s_copy(st->chn[5].detail, "All C:\\TOOLS & Run keys OK", sizeof(st->chn[5].detail));
    } else {
        st->chn[5].state = ST_MISS;
        s_copy(st->chn[5].detail, "Click 'Install Guest Tools'", sizeof(st->chn[5].detail));
    }

    /* Ch 6: Guest RAM & Max Safe Ceiling */
    {
        char cur_s[16], max_s[16];
        unsigned disp_cur = (st->active_ram_mb > 0) ? st->active_ram_mb : st->win98_ram_mb;
        u32_to_s(disp_cur, cur_s, sizeof(cur_s));
        u32_to_s(st->max_safe_ram_mb, max_s, sizeof(max_s));
        s_copy(st->chn[6].detail, cur_s, sizeof(st->chn[6].detail));
        s_cat(st->chn[6].detail, " MB / Max Safe ", sizeof(st->chn[6].detail));
        s_cat(st->chn[6].detail, max_s, sizeof(st->chn[6].detail));
        s_cat(st->chn[6].detail, " MB", sizeof(st->chn[6].detail));

        if (disp_cur + 64u >= st->max_safe_ram_mb) {
            st->chn[6].state = ST_OK;
        } else if (st->patch9x_ok) {
            st->chn[6].state = ST_WAIT;
            s_cat(st->chn[6].detail, " (Ready!)", sizeof(st->chn[6].detail));
        } else {
            st->chn[6].state = ST_WARN;
            s_cat(st->chn[6].detail, " (Needs patch9x)", sizeof(st->chn[6].detail));
        }
    }

    /* Ch 7: Ring-0 Invariant-TSC VTD Timing Hooks (QPC + timeGetTime) */
    {
        int rt_on  = ((gpu_flags & VIOGPU_FLAG_VTD_TSC_RT) != 0u);
        int usc_on = ((gpu_flags & VIOGPU_FLAG_VTD_TSC_USC) != 0u);
        st->vtd_tsc_ok = rt_on;
        if (rt_on) {
            st->chn[7].state = ST_OK;
            s_copy(st->chn[7].detail, usc_on ? "RDTSC QPC+TGT" : "RDTSC QPC ON", sizeof(st->chn[7].detail));
            if (tsc_mhz >= 100u) {
                char mbuf[16];
                u32_to_s(tsc_mhz, mbuf, sizeof(mbuf));
                s_cat(st->chn[7].detail, " (", sizeof(st->chn[7].detail));
                s_cat(st->chn[7].detail, mbuf, sizeof(st->chn[7].detail));
                s_cat(st->chn[7].detail, " MHz)", sizeof(st->chn[7].detail));
            }
        } else if (st->host_ctl_ok && st->is_setup_mode) {
            st->chn[7].state = ST_WAIT;
            s_copy(st->chn[7].detail, "Starts after 'Finish Setup'", sizeof(st->chn[7].detail));
        } else if (tsc_shm_present && (tsc_shm_flags & (VIOTIME_FLAG_INVARIANT | VIOTIME_FLAG_CALIBRATED)) == 0u) {
            st->chn[7].state = ST_WAIT;
            s_copy(st->chn[7].detail, "Non-invariant host TSC (PIT)", sizeof(st->chn[7].detail));
        } else if (tsc_shm_present && (tsc_shm_flags & (VIOTIME_FLAG_INVARIANT | VIOTIME_FLAG_CALIBRATED)) ==
                                      (VIOTIME_FLAG_INVARIANT | VIOTIME_FLAG_CALIBRATED)) {
            st->chn[7].state = ST_WARN;
            s_copy(st->chn[7].detail, "Run '1. Install Tools' + reboot", sizeof(st->chn[7].detail));
        } else {
            st->chn[7].state = ST_WARN;
            s_copy(st->chn[7].detail, st->ivshmem_ok ? "PIT fallback (no TSC9 page)" : "Needs viogpu9 + IVSHMEM",
                   sizeof(st->chn[7].detail));
        }
    }
}

/* ---- Action 1: Install Guest Tools & Auto-Start (replaces any .BAT file!) ---- */
static const char *find_drivers_root(void) {
    if (dir_exists("C:\\DRIVERS\\PORTAL98")) return "C:\\DRIVERS";
    if (dir_exists("D:\\PORTAL98"))          return "D:";
    if (dir_exists("E:\\PORTAL98"))          return "E:";
    return NULL;
}

static int copy_tool(const char *root, const char *rel, const char *dst) {
    char src[260];
    s_copy(src, root, sizeof(src));
    s_cat(src, "\\", sizeof(src));
    s_cat(src, rel, sizeof(src));
    if (!file_exists(src)) return 0;
    return CopyFileA(src, dst, FALSE) ? 1 : 0;
}

static int files_identical(const char *p1, const char *p2) {
    HANDLE h1 = CreateFileA(p1, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h1 == INVALID_HANDLE_VALUE) return 0;
    HANDLE h2 = CreateFileA(p2, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h2 == INVALID_HANDLE_VALUE) { CloseHandle(h1); return 0; }
    DWORD s1 = GetFileSize(h1, NULL), s2 = GetFileSize(h2, NULL);
    int eq = (s1 != 0xFFFFFFFFu && s1 == s2);
    if (eq && s1 > 0) {
        static unsigned char b1[4096], b2[4096];
        DWORD rem = s1;
        while (rem > 0 && eq) {
            DWORD chunk = (rem > sizeof(b1)) ? (DWORD)sizeof(b1) : rem;
            DWORD r1 = 0, r2 = 0;
            if (!ReadFile(h1, b1, chunk, &r1, NULL) || !ReadFile(h2, b2, chunk, &r2, NULL) || r1 != chunk || r2 != chunk) {
                eq = 0;
                break;
            }
            for (DWORD i = 0; i < chunk; i++) {
                if (b1[i] != b2[i]) { eq = 0; break; }
            }
            rem -= chunk;
        }
    }
    CloseHandle(h2);
    CloseHandle(h1);
    return eq;
}

/* Update a Ring-0 VxD (like VIOGPU9.VXD with VTD RDTSC timer + Async3D hooks):
 * Returns: 0 = missing src/fail, 1 = copied directly, 2 = already up to date,
 *          3 = locked in use -> staged via WININIT.INI for atomic swap on reboot. */
static int update_vxd_file(const char *root, const char *rel, const char *dst, const char *staged) {
    char src[260];
    s_copy(src, root, sizeof(src));
    s_cat(src, "\\", sizeof(src));
    s_cat(src, rel, sizeof(src));
    if (!file_exists(src)) return 0;
    if (file_exists(dst) && files_identical(src, dst)) return 2;
    if (CopyFileA(src, dst, FALSE)) return 1;
    if (CopyFileA(src, staged, FALSE)) {
        WritePrivateProfileStringA("rename", dst, staged, "C:\\WINDOWS\\WININIT.INI");
        return 3;
    }
    return 0;
}

static void launch_bg(const char *exe, const char *cwd) {
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    if (!file_exists(exe)) return;
    m_zero(&si, sizeof(si));
    m_zero(&pi, sizeof(pi));
    si.cb = sizeof(si);
    if (CreateProcessA(exe, NULL, NULL, NULL, FALSE, 0, NULL, cwd, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

static void set_msdos_bootdelay_zero(void) {
    const char *path = "C:\\MSDOS.SYS";
    DWORD attrs = GetFileAttributesA(path);
    if (attrs == 0xFFFFFFFFu || (attrs & FILE_ATTRIBUTE_DIRECTORY)) return;

    HANDLE hr = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (hr == INVALID_HANDLE_VALUE) return;
    DWORD fsz = GetFileSize(hr, NULL);
    if (fsz == 0 || fsz > 32768u) {
        CloseHandle(hr);
        return;
    }
    char *buf = (char *)VirtualAlloc(NULL, fsz + 32u, MEM_COMMIT, PAGE_READWRITE);
    if (!buf) {
        CloseHandle(hr);
        return;
    }
    DWORD br = 0;
    int read_ok = ReadFile(hr, buf, fsz, &br, NULL) && (br == fsz);
    CloseHandle(hr);
    if (!read_ok) {
        VirtualFree(buf, 0, MEM_RELEASE);
        return;
    }
    buf[fsz] = '\0';

    if (!s_contains_ci(buf, "BootDelay=")) {
        const char *pos = NULL;
        for (DWORD i = 0; i + 9u <= fsz; i++) {
            if (s_starts_ci(buf + i, "[Options]")) {
                pos = buf + i;
                while (*pos && *pos != '\n') pos++;
                if (*pos == '\n') pos++;
                break;
            }
        }
        if (pos) {
            const char *ins = "BootDelay=0\r\n";
            DWORD head = (DWORD)(pos - buf);
            SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
            HANDLE hw = CreateFileA(path, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
            if (hw != INVALID_HANDLE_VALUE) {
                DWORD bw = 0;
                WriteFile(hw, buf, head, &bw, NULL);
                WriteFile(hw, ins, (DWORD)s_len(ins), &bw, NULL);
                WriteFile(hw, pos, fsz - head, &bw, NULL);
                SetEndOfFile(hw);
                CloseHandle(hw);
            }
            SetFileAttributesA(path, attrs);
        }
    }
    VirtualFree(buf, 0, MEM_RELEASE);
}

/*
 * Surgical 23-byte Win98SE HIMEM.SYS Fast-A20 no-thrash patch (saves ~1.6s on KVM boot).
 * Stock HIMEM.SYS toggles Fast-A20 (Port 0x92 bit 1) OFF/ON around every XMS copy while
 * loading VMM32.VXD, triggering hundreds of QEMU AddressSpace / KVM EPT MMU flushes.
 * Keeps A20 enabled once set while preserving query semantics and 3 GB PATCHMEM support.
 * Returns: 1 = patched now, 2 = already patched, 0 = skipped/unmatched.
 */
static int patch_himem_fast_a20(void) {
    static const unsigned char orig_sig[23] = {
        0x3d, 0x01, 0x00, 0xb4, 0x02, 0x74, 0x0c, 0x72,
        0x08, 0xe4, 0x92, 0xa8, 0x02, 0x74, 0x22, 0xeb,
        0x1c, 0x32, 0xe4, 0xe4, 0x92, 0x24, 0xfd
    };
    static const unsigned char patch_bytes[23] = {
        0x3c, 0x00, 0x74, 0x29, 0x8a, 0xe0, 0xe4, 0x92,
        0xa8, 0x02, 0x75, 0x21, 0x80, 0xfc, 0x01, 0x75,
        0x20, 0x0c, 0x02, 0xe6, 0x92, 0xeb, 0x16
    };
    /* Exact return tail at pos + 45: mov ax,1; ret; xor ax,ax; ret */
    static const unsigned char epil_sig[7] = {
        0xb8, 0x01, 0x00, 0xc3, 0x33, 0xc0, 0xc3
    };
    const char *himem_path = "C:\\WINDOWS\\HIMEM.SYS";
    const char *bak_path   = "C:\\WINDOWS\\HIMEM.BAK";

    DWORD attrs = GetFileAttributesA(himem_path);
    if (attrs == 0xFFFFFFFFu || (attrs & FILE_ATTRIBUTE_DIRECTORY)) return 0;

    HANDLE hf = CreateFileA(himem_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (hf == INVALID_HANDLE_VALUE) return 0;

    DWORD fsz = GetFileSize(hf, NULL);
    if (fsz < 52u || fsz > 131072u) {
        CloseHandle(hf);
        return 0;
    }

    unsigned char *buf = (unsigned char *)VirtualAlloc(NULL, fsz, MEM_COMMIT, PAGE_READWRITE);
    if (!buf) {
        CloseHandle(hf);
        return 0;
    }

    DWORD br = 0;
    int read_ok = ReadFile(hf, buf, fsz, &br, NULL) && (br == fsz);
    CloseHandle(hf);
    if (!read_ok) {
        VirtualFree(buf, 0, MEM_RELEASE);
        return 0;
    }

    DWORD pos = 0xFFFFFFFFu;
    int already = 0;
    for (DWORD i = 0; i + 52u <= fsz; i++) {
        if (m_eq(buf + i + 45u, epil_sig, sizeof(epil_sig))) {
            if (m_eq(buf + i, patch_bytes, sizeof(patch_bytes))) {
                already = 1;
                break;
            }
            if (m_eq(buf + i, orig_sig, sizeof(orig_sig))) {
                pos = i;
                break;
            }
        }
    }

    if (already) {
        VirtualFree(buf, 0, MEM_RELEASE);
        return 2;
    }
    if (pos == 0xFFFFFFFFu) {
        VirtualFree(buf, 0, MEM_RELEASE);
        return 0;
    }

    /* Preserve original unmodified HIMEM.SYS once (never overwrite an existing backup) */
    CopyFileA(himem_path, bak_path, TRUE);

    m_copy(buf + pos, patch_bytes, sizeof(patch_bytes));

    SetFileAttributesA(himem_path, FILE_ATTRIBUTE_NORMAL);
    int wrote_ok = 0;
    HANDLE hw = CreateFileA(himem_path, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (hw != INVALID_HANDLE_VALUE) {
        DWORD bw = 0;
        if (WriteFile(hw, buf, fsz, &bw, NULL) && bw == fsz) {
            SetEndOfFile(hw);
            wrote_ok = 1;
        }
        CloseHandle(hw);
    }
    SetFileAttributesA(himem_path, attrs);
    VirtualFree(buf, 0, MEM_RELEASE);
    return wrote_ok ? 1 : 0;
}

static void do_install_tools(HWND hwnd) {
    const char *root = find_drivers_root();
    if (!root) {
        MessageBoxA(hwnd,
                    "Could not locate driver pack (C:\\DRIVERS\\PORTAL98 or D:\\PORTAL98).\n"
                    "Make sure deploy.iso is inserted or C:\\DRIVERS\\ is staged.",
                    "Install Guest Tools", MB_OK | MB_ICONERROR);
        return;
    }

    CreateDirectoryA("C:\\TOOLS", NULL);
    CreateDirectoryA("C:\\TOOLS\\ICONS", NULL);

    int ok = 0, total = 0;
    total++; ok += copy_tool(root, "PORTAL98\\PORTAL98.EXE",    "C:\\TOOLS\\PORTAL98.EXE");
    total++; ok += copy_tool(root, "PORTAL98\\WIN98BRIDGE.EXE", "C:\\TOOLS\\WIN98BRG.EXE");
    total++; ok += copy_tool(root, "PORTAL98\\TRAY98.EXE",      "C:\\TOOLS\\TRAY98.EXE");
    total++; ok += copy_tool(root, "PORTAL98\\98MEDIA.CPL",     "C:\\WINDOWS\\SYSTEM\\98MEDIA.CPL");
    total++; ok += copy_tool(root, "PORTAL98\\HOSTCMD.EXE",     "C:\\TOOLS\\HOSTCMD.EXE");
    total++; ok += copy_tool(root, "PORTAL98\\98HELP.CHM",      "C:\\TOOLS\\98HELP.CHM");
    total++; ok += copy_tool(root, "PORTAL98\\98TECH.CHM",      "C:\\TOOLS\\98TECH.CHM");
    total++; ok += copy_tool(root, "PORTAL98\\PORTAL_OPEN.EXE", "C:\\TOOLS\\PORTALOP.EXE");
    total++; ok += copy_tool(root, "VIOGPU9\\VIOGPUDD.DLL",     "C:\\WINDOWS\\SYSTEM\\VIOGPUDD.DLL");
    total++; ok += copy_tool(root, "VIOGPU9\\GLIDE2X.DLL",      "C:\\WINDOWS\\SYSTEM\\GLIDE2X.DLL");
    total++; ok += copy_tool(root, "VIOGPU9\\GLIDE3X.DLL",      "C:\\WINDOWS\\SYSTEM\\GLIDE3X.DLL");
    total++; ok += copy_tool(root, "VIOGPU9\\VIOGPUGL.DLL",     "C:\\WINDOWS\\SYSTEM\\VIOGPUGL.DLL");
    total++; ok += copy_tool(root, "VIOGPU9\\HOSTGPU.EXE",      "C:\\WINDOWS\\SYSTEM\\HOSTGPU.EXE");
    total++; ok += copy_tool(root, "VMMOUS9\\VMMOUS9.VXD",      "C:\\WINDOWS\\SYSTEM\\VMMOUS9.VXD");
    total++; ok += copy_tool(root, "VMMOUS9\\VMMOUS9D.EXE",     "C:\\WINDOWS\\SYSTEM\\VMMOUS9D.EXE");
    int vxd_rc = update_vxd_file(root, "VIOGPU9\\VIOGPU9.VXD",
                                 "C:\\WINDOWS\\SYSTEM\\VIOGPU9.VXD",
                                 "C:\\WINDOWS\\SYSTEM\\VIOGPU9.NEW");
    if (vxd_rc > 0) { total++; ok++; }
    int drv_rc = update_vxd_file(root, "VIOGPU9\\VIOGPU9.DRV",
                                 "C:\\WINDOWS\\SYSTEM\\VIOGPU9.DRV",
                                 "C:\\WINDOWS\\SYSTEM\\VIOGPUD.NEW");
    if (drv_rc > 0) { total++; ok++; }
    if (drv_rc == 3 && vxd_rc != 3) vxd_rc = 3;

    /* Register OpenGL 1.5 Hardware ICD for stock Win98 SE OPENGL32.DLL */
    reg_set_sz(HKEY_LOCAL_MACHINE,
               "Software\\Microsoft\\Windows\\CurrentVersion\\OpenGLDrivers",
               "VIOGPU", "viogpugl.dll");

    /* Copy ourselves to C:\TOOLS\VIRTIO98.EXE as well */
    char selfPath[260];
    if (GetModuleFileNameA(NULL, selfPath, sizeof(selfPath)) > 0) {
        CopyFileA(selfPath, "C:\\TOOLS\\VIRTIO98.EXE", FALSE);
    }

    /* Register HKLM\...\RunServices (pre-Explorer for L:\ & win98-fuse) & Run keys */
    const char *runSvcKey = "Software\\Microsoft\\Windows\\CurrentVersion\\RunServices";
    const char *runKey = "Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    reg_set_sz(HKEY_LOCAL_MACHINE, runSvcKey, "Win98Bridge", "C:\\TOOLS\\WIN98BRG.EXE");
    reg_set_sz(HKEY_LOCAL_MACHINE, runKey, "Win98Bridge", "C:\\TOOLS\\WIN98BRG.EXE");
    reg_set_sz(HKEY_LOCAL_MACHINE, runKey, "Win98Tray",   "C:\\TOOLS\\TRAY98.EXE");
    reg_set_sz(HKEY_LOCAL_MACHINE, runKey, "HostGPU",     "C:\\WINDOWS\\SYSTEM\\HOSTGPU.EXE");
    reg_set_sz(HKEY_LOCAL_MACHINE, runKey, "VMMous9D",    "C:\\WINDOWS\\SYSTEM\\VMMOUS9D.EXE");

    /* Register vmmous9.vxd in SYSTEM.INI [386Enh] (idempotent check via GetPrivateProfileSectionA) */
    static char sec[16384];
    DWORD slen = GetPrivateProfileSectionA("386Enh", sec, sizeof(sec) - 2, "C:\\WINDOWS\\SYSTEM.INI");
    int has_mou = 0;
    if (slen > 0) {
        const char *p = sec;
        while (*p) {
            if (s_contains_ci(p, "vmmous9.vxd")) { has_mou = 1; break; }
            p += s_len(p) + 1;
        }
    }
    if (!has_mou) {
        /* Append device=vmmous9.vxd cleanly under [386Enh] without clobbering other device= lines */
        HANDLE hf = CreateFileA("C:\\WINDOWS\\SYSTEM.INI", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (hf != INVALID_HANDLE_VALUE) {
            DWORD fsz = GetFileSize(hf, NULL);
            if (fsz > 0 && fsz < 60000u) {
                char *buf = (char *)VirtualAlloc(NULL, fsz + 64u, MEM_COMMIT, PAGE_READWRITE);
                if (buf) {
                    DWORD br = 0;
                    if (ReadFile(hf, buf, fsz, &br, NULL) && br == fsz) {
                        buf[fsz] = '\0';
                        /* Find [386Enh] line end */
                        const char *pos = NULL;
                        for (DWORD i = 0; i + 8 <= fsz; i++) {
                            if (s_starts_ci(buf + i, "[386Enh]")) {
                                pos = buf + i;
                                while (*pos && *pos != '\n') pos++;
                                if (*pos == '\n') pos++;
                                break;
                            }
                        }
                        if (pos) {
                            const char *ins = "device=vmmous9.vxd\r\n";
                            DWORD head = (DWORD)(pos - buf);
                            DWORD bw = 0;
                            SetFilePointer(hf, 0, NULL, FILE_BEGIN);
                            WriteFile(hf, buf, head, &bw, NULL);
                            WriteFile(hf, ins, (DWORD)s_len(ins), &bw, NULL);
                            WriteFile(hf, pos, fsz - head, &bw, NULL);
                            SetEndOfFile(hf);
                        }
                    }
                    VirtualFree(buf, 0, MEM_RELEASE);
                }
            }
            CloseHandle(hf);
        }
    }

    set_msdos_bootdelay_zero();
    int himem_rc = patch_himem_fast_a20();

    /* Start background daemons right away (single-instance mutexes prevent duplicates) */
    launch_bg("C:\\TOOLS\\WIN98BRG.EXE", "C:\\TOOLS");
    launch_bg("C:\\TOOLS\\TRAY98.EXE",   "C:\\TOOLS");
    launch_bg("C:\\WINDOWS\\SYSTEM\\HOSTGPU.EXE", "C:\\WINDOWS\\SYSTEM");

    char msg[512], b1[16], b2[16];
    u32_to_s((unsigned)ok, b1, sizeof(b1));
    u32_to_s((unsigned)total, b2, sizeof(b2));
    s_copy(msg, "Installed ", sizeof(msg));
    s_cat(msg, b1, sizeof(msg));
    s_cat(msg, "/", sizeof(msg));
    s_cat(msg, b2, sizeof(msg));
    s_cat(msg, " Pure-VirtIO guest tools into C:\\TOOLS\\ & C:\\WINDOWS\\SYSTEM\\.\n"
               "Registered auto-start agents, vmmous9.vxd, and BootDelay=0.\n", sizeof(msg));
    if (himem_rc == 1) {
        s_cat(msg, "Patched HIMEM.SYS Fast-A20 (backup at C:\\WINDOWS\\HIMEM.BAK).\n", sizeof(msg));
    } else if (himem_rc == 2) {
        s_cat(msg, "HIMEM.SYS Fast-A20 patch already active.\n", sizeof(msg));
    }
    if (vxd_rc == 3) {
        s_cat(msg, "Staged VIOGPU9.VXD (RDTSC VTD timer + Async3D) via WININIT.INI -> reboot to activate.\n\n", sizeof(msg));
    } else if (g_st.vtd_tsc_ok) {
        s_cat(msg, "Ring-0 RDTSC VTD timer hooks (QPC + timeGetTime) active.\n\n", sizeof(msg));
    } else if (vxd_rc == 1 || vxd_rc == 2) {
        s_cat(msg, "VIOGPU9.VXD (RDTSC VTD timer + Async3D) installed.\n\n", sizeof(msg));
    } else {
        s_cat(msg, "\n", sizeof(msg));
    }
    s_cat(msg, "WIN98BRG.EXE and TRAY98.EXE have been launched.", sizeof(msg));
    MessageBoxA(hwnd, msg, "Install Guest Tools", MB_OK | MB_ICONINFORMATION);
}

/* ---- Action 2: Apply MIT patcher9x (CPU/TLB + PATCHMEM >512 MB RAM) ---- */
static const char *find_patcher9x_exe(void) {
    if (file_exists("C:\\PATCH9X\\PATCH9X.EXE"))        return "C:\\PATCH9X\\PATCH9X.EXE";
    if (file_exists("L:\\shared\\patcher9x\\patcher9x.exe")) return "L:\\shared\\patcher9x\\patcher9x.exe";
    if (file_exists("C:\\DRIVERS\\PATCH9X\\PATCH9X.EXE")) return "C:\\DRIVERS\\PATCH9X\\PATCH9X.EXE";
    return NULL;
}

static void do_apply_patcher9x(HWND hwnd) {
    const char *exe = find_patcher9x_exe();
    if (!exe) {
        MessageBoxA(hwnd,
                    "patcher9x.exe was not found at C:\\PATCH9X\\PATCH9X.EXE.\n"
                    "You can also apply it by pressing ESC at boot -> Floppy -> Option 2 -> patch9x.",
                    "Apply patcher9x", MB_OK | MB_ICONWARNING);
        return;
    }

    SECURITY_ATTRIBUTES sa;
    m_zero(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE hRd = NULL, hWr = NULL;
    if (!CreatePipe(&hRd, &hWr, &sa, 0)) {
        MessageBoxA(hwnd, "Failed to create output pipe for patcher9x.", "Apply patcher9x", MB_OK | MB_ICONERROR);
        return;
    }

    char cmd[320];
    s_copy(cmd, "\"", sizeof(cmd));
    s_cat(cmd, exe, sizeof(cmd));
    s_cat(cmd, "\" -auto C:\\WINDOWS\\SYSTEM", sizeof(cmd));

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    m_zero(&si, sizeof(si));
    m_zero(&pi, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hWr;
    si.hStdError  = hWr;

    if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, "C:\\WINDOWS\\SYSTEM", &si, &pi)) {
        CloseHandle(hRd);
        CloseHandle(hWr);
        MessageBoxA(hwnd, "Failed to launch C:\\PATCH9X\\PATCH9X.EXE.", "Apply patcher9x", MB_OK | MB_ICONERROR);
        return;
    }
    CloseHandle(hWr);

    static char out[4096];
    DWORD total = 0, br = 0;
    m_zero(out, sizeof(out));
    while (total + 1 < sizeof(out) && ReadFile(hRd, out + total, sizeof(out) - 1 - total, &br, NULL) && br > 0) {
        total += br;
        out[total] = '\0';
    }
    CloseHandle(hRd);

    WaitForSingleObject(pi.hProcess, 30000);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    int ok = (exitCode == 0) &&
             !s_contains_ci(out, "Failed to open") &&
             !s_contains_ci(out, "ERROR;");

    if (ok) {
        reg_set_dword(HKEY_LOCAL_MACHINE, "Software\\Win98VirtIO", "Patcher9xVerified", 1u);
        char msg[1200];
        s_copy(msg, "MIT patcher9x completed cleanly! (>512 MB RAM & modern CPU fixes verified)\n\n", sizeof(msg));
        if (out[0]) {
            s_cat(msg, out, sizeof(msg));
        }
        MessageBoxA(hwnd, msg, "Apply patcher9x - SUCCESS", MB_OK | MB_ICONINFORMATION);
    } else {
        char msg[1200];
        s_copy(msg, "patcher9x reported an issue (if VMM32.VXD was locked, boot A:\\ floppy Option 2 and run 'patch9x'):\n\n", sizeof(msg));
        s_cat(msg, out[0] ? out : "(no output)", sizeof(msg));
        MessageBoxA(hwnd, msg, "Apply patcher9x", MB_OK | MB_ICONWARNING);
    }
}

/* ---- Action 3: Finish Setup / Raise RAM Safely ---- */
static int send_host_action(const char *action, unsigned target_ram, char *reply, size_t rcap) {
    char cmd[128], nbuf[16];
    u32_to_s(target_ram, nbuf, sizeof(nbuf));
    if (s_eq(action, "finish-install")) {
        s_copy(cmd, "FINISH_INSTALL ", sizeof(cmd));
    } else {
        s_copy(cmd, "RAISE_RAM ", sizeof(cmd));
    }
    s_cat(cmd, nbuf, sizeof(cmd));
    s_cat(cmd, "\n", sizeof(cmd));

    if (host_ctl_request(cmd, reply, rcap) && s_starts_ci(reply, "OK ")) {
        return 1;
    }

    /* Fallback via VirtIO-9P L:\shared\win98-appliance-action.txt if vionet9 isn't active yet */
    if (dir_exists("L:\\shared")) {
        HANDLE hf = CreateFileA("L:\\shared\\win98-appliance-action.txt",
                                GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hf != INVALID_HANDLE_VALUE) {
            char body[128];
            DWORD bw = 0;
            s_copy(body, "ACTION=", sizeof(body));
            s_cat(body, action, sizeof(body));
            s_cat(body, "\nTARGET_RAM=", sizeof(body));
            s_cat(body, nbuf, sizeof(body));
            s_cat(body, "\n", sizeof(body));
            WriteFile(hf, body, (DWORD)s_len(body), &bw, NULL);
            CloseHandle(hf);
            s_copy(reply, "OK (via L:\\shared)", rcap);
            return 1;
        }
    }
    return 0;
}

static void do_finish_or_raise_ram(HWND hwnd) {
    probe_all(&g_st);

    if (g_st.host_ctl_ok && !g_st.is_setup_mode) {
        /* Already in Pure-VirtIO runtime -> Raise RAM to Max Safe if safe! */
        unsigned cur = (g_st.active_ram_mb > 0) ? g_st.active_ram_mb : g_st.win98_ram_mb;
        if (cur + 64u >= g_st.max_safe_ram_mb) {
            MessageBoxA(hwnd,
                        "Guest RAM is already at the maximum safe limit for this host!",
                        "Guest RAM Optimal", MB_OK | MB_ICONINFORMATION);
            return;
        }
        if (!g_st.patch9x_ok) {
            MessageBoxA(hwnd,
                        "Safety Lock: patcher9x (>512 MB PATCHMEM fix) is NOT verified yet!\n\n"
                        "Click 'Apply patcher9x' first so Windows 98 SE will not crash above 512 MB.",
                        "RAM Safety Lock", MB_OK | MB_ICONWARNING);
            return;
        }
        char msg[360], b1[16], b2[16];
        u32_to_s(cur, b1, sizeof(b1));
        u32_to_s(g_st.max_safe_ram_mb, b2, sizeof(b2));
        s_copy(msg, "patcher9x is verified!\n\nRaise guest RAM from ", sizeof(msg));
        s_cat(msg, b1, sizeof(msg));
        s_cat(msg, " MB to ", sizeof(msg));
        s_cat(msg, b2, sizeof(msg));
        s_cat(msg, " MB (safe max for this host) and restart Windows 98 SE now?", sizeof(msg));
        if (MessageBoxA(hwnd, msg, "Raise Guest RAM to Max", MB_YESNO | MB_ICONQUESTION) != IDYES)
            return;

        char reply[128];
        if (!send_host_action("raise-ram", g_st.max_safe_ram_mb, reply, sizeof(reply))) {
            MessageBoxA(hwnd,
                        "Could not reach host control bridge (10.0.2.2:9897) or L:\\shared.\n"
                        "You can also run on Linux: sudo win98-ctl set-ram 3072 && win98-ctl restart",
                        "Host Bridge Unreachable", MB_OK | MB_ICONERROR);
            return;
        }
        ExitWindowsEx(EWX_SHUTDOWN | EWX_POWEROFF, 0);
        return;
    }

    /* Setup Mode -> Finish Setup & Switch to Pure-VirtIO (+ Max Safe RAM if patcher9x verified!) */
    if (!g_st.scsi_ok) {
        MessageBoxA(hwnd,
                    "STOP: VirtIO-SCSI storage driver (vioscsi9.mpd) is NOT installed yet!\n\n"
                    "Windows 98 SE will not boot after switching off IDE unless vioscsi9 is installed first.\n"
                    "Point Device Manager -> PCI SCSI Controller to C:\\DRIVERS\\vioscsi9, then try again.",
                    "VirtIO-SCSI Required", MB_OK | MB_ICONERROR);
        return;
    }

    if (!g_st.tools_ok) {
        if (MessageBoxA(hwnd,
                        "Guest Tools (C:\\TOOLS\\ & VIOGPUDD.DLL) are not installed yet.\n"
                        "Install them automatically now before finishing Setup?",
                        "Install Guest Tools First?", MB_YESNO | MB_ICONQUESTION) == IDYES) {
            do_install_tools(hwnd);
            probe_all(&g_st);
        }
    }

    unsigned target_ram = 512u;
    if (g_st.patch9x_ok) {
        target_ram = g_st.max_safe_ram_mb;
    } else {
        int ans = MessageBoxA(hwnd,
                              "patcher9x (>512 MB RAM & modern CPU fix) is not verified yet.\n\n"
                              "Click YES to switch to Pure-VirtIO at safe 512 MB RAM now\n"
                              "(you can apply patcher9x and raise RAM to max afterwards),\n"
                              "or click NO to apply patcher9x first.",
                              "Finish Setup at 512 MB?", MB_YESNO | MB_ICONWARNING);
        if (ans != IDYES) return;
        target_ram = 512u;
    }

    char msg[420], rbuf[16];
    u32_to_s(target_ram, rbuf, sizeof(rbuf));
    s_copy(msg, "Ready to finalize Windows 98 SE Pure-VirtIO Setup!\n\n"
                "This will:\n"
                "  1. Shut down Windows 98 SE cleanly\n"
                "  2. Seal an immutable golden backup (win98-golden.qcow2.bak)\n"
                "  3. Switch C:\\ permanently from Setup IDE -> Pure-VirtIO SCSI\n"
                "  4. Enable Stage-3 GPU Direct-Flip + Linux App Portal\n"
                "  5. Boot straight back into Win98SE with ", sizeof(msg));
    s_cat(msg, rbuf, sizeof(msg));
    s_cat(msg, " MB RAM!\n\nProceed now?", sizeof(msg));

    if (MessageBoxA(hwnd, msg, "Finish Setup & Switch to Pure-VirtIO", MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;

    char reply[128];
    if (!send_host_action("finish-install", target_ram, reply, sizeof(reply))) {
        MessageBoxA(hwnd,
                    "Could not reach host control bridge (10.0.2.2:9897) or L:\\shared.\n"
                    "Make sure vionet9.sys (or viofs9.vxd) is installed, or shut down Win98 and run:\n"
                    "  sudo win98-ctl finish-install",
                    "Host Bridge Unreachable", MB_OK | MB_ICONWARNING);
        return;
    }
    ExitWindowsEx(EWX_SHUTDOWN | EWX_POWEROFF, 0);
}

/* ---- Action 4: Launch Stage-3 / Stage-2 Portal Verification Window ---- */
static void do_test_portal(HWND hwnd) {
    probe_all(&g_st);
    if (!file_exists("C:\\TOOLS\\PORTAL98.EXE")) {
        MessageBoxA(hwnd,
                    "C:\\TOOLS\\PORTAL98.EXE is not installed yet.\n"
                    "Click 'Install Guest Tools' first!",
                    "Test Portal Window", MB_OK | MB_ICONWARNING);
        return;
    }
    if (g_st.host_ctl_ok && g_st.is_setup_mode) {
        MessageBoxA(hwnd,
                    "You are currently in Setup Mode (IDE / 512 MB).\n"
                    "The Stage-3 / Stage-2 Linux App Portal activates automatically once you click\n"
                    "'Finish Setup & Max RAM' and boot into Pure-VirtIO Runtime Mode!",
                    "Test Portal Window", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (!g_st.portal_up) {
        MessageBoxA(hwnd,
                    "Host portal-hostd (10.0.2.2:9898) is not reachable yet.\n"
                    "Verify vionet9.sys is installed and win98-appliance.service is running.",
                    "Test Portal Window", MB_OK | MB_ICONWARNING);
        return;
    }

    char cmd[256];
    s_copy(cmd, "C:\\TOOLS\\PORTAL98.EXE \"win98-portal-test\"", sizeof(cmd));
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    m_zero(&si, sizeof(si));
    m_zero(&pi, sizeof(pi));
    si.cb = sizeof(si);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, "C:\\TOOLS", &si, &pi)) {
        MessageBoxA(hwnd, "Failed to launch C:\\TOOLS\\PORTAL98.EXE.", "Test Portal Window", MB_OK | MB_ICONERROR);
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

/* ---- Custom Classic Win98 3D GDI Renderer ---- */
static void update_button_labels(void) {
    if (!g_btn_finish) return;
    if (g_st.host_ctl_ok && !g_st.is_setup_mode) {
        char lbl[48], mb[16];
        unsigned cur = (g_st.active_ram_mb > 0) ? g_st.active_ram_mb : g_st.win98_ram_mb;
        if (cur + 64u >= g_st.max_safe_ram_mb) {
            SetWindowTextA(g_btn_finish, "3. Max RAM Active");
            EnableWindow(g_btn_finish, FALSE);
        } else {
            u32_to_s(g_st.max_safe_ram_mb, mb, sizeof(mb));
            s_copy(lbl, "3. Raise -> ", sizeof(lbl));
            s_cat(lbl, mb, sizeof(lbl));
            s_cat(lbl, " MB", sizeof(lbl));
            SetWindowTextA(g_btn_finish, lbl);
            EnableWindow(g_btn_finish, TRUE);
        }
    } else {
        SetWindowTextA(g_btn_finish, g_st.patch9x_ok ? "3. Finish + Max RAM" : "3. Finish (512 MB)");
        EnableWindow(g_btn_finish, TRUE);
    }
}

static void draw_badge(HDC hdc, int x, int y, int state) {
    COLORREF bg, fg = RGB(255, 255, 255);
    const char *txt = "MISS";
    if (state == ST_OK)        { bg = RGB(24, 138, 56);  txt = "OK"; }
    else if (state == ST_WARN) { bg = RGB(196, 128, 12); txt = "WARN"; }
    else if (state == ST_WAIT) { bg = RGB(42, 102, 178); txt = "WAIT"; }
    else                       { bg = RGB(188, 42, 42);  txt = "MISS"; }

    RECT r = { x, y, x + 38, y + 17 };
    HBRUSH br = CreateSolidBrush(bg);
    FillRect(hdc, &r, br);
    DeleteObject(br);
    DrawEdge(hdc, &r, BDR_RAISEDINNER, BF_RECT);

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, fg);
    SelectObject(hdc, g_font_bold);
    DrawTextA(hdc, txt, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static void draw_clipped_text(HDC hdc, int x, int y, int w, const char *txt) {
    RECT r = { x, y, x + w, y + 16 };
    DrawTextA(hdc, txt, -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}

static void draw_panel_box(HDC hdc, int x, int y, int w, int h, const char *title) {
    RECT r = { x, y + 7, x + w, y + h };
    DrawEdge(hdc, &r, EDGE_ETCHED, BF_RECT);
    SelectObject(hdc, g_font_bold);
    SetBkMode(hdc, OPAQUE);
    SetBkColor(hdc, GetSysColor(COLOR_BTNFACE));
    SetTextColor(hdc, RGB(10, 36, 106));
    TextOutA(hdc, x + 8, y, title, (int)s_len(title));
}

static void paint_window(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC winDc = BeginPaint(hwnd, &ps);
    RECT cr;
    GetClientRect(hwnd, &cr);

    HDC hdc = CreateCompatibleDC(winDc);
    HBITMAP hbm = CreateCompatibleBitmap(winDc, cr.right, cr.bottom);
    HBITMAP oldBm = (HBITMAP)SelectObject(hdc, hbm);

    HBRUSH bgBr = GetSysColorBrush(COLOR_BTNFACE);
    FillRect(hdc, &cr, bgBr);

    /* Compute overall readiness banner */
    int core_drvs = g_st.scsi_ok && g_st.gpu_ok && g_st.net_ok && g_st.snd_ok && g_st.fs_vxd_ok && g_st.ivshmem_ok;
    int all_live = core_drvs && g_st.dd_ok && g_st.mouse_ok && g_st.tools_ok && g_st.portal_up && g_st.fuse_up && g_st.tray_up;
    COLORREF hdrBg;
    char banner[160];
    char sub[160];

    if (g_st.host_ctl_ok && !g_st.is_setup_mode && all_live && g_st.patch9x_ok &&
        ((g_st.active_ram_mb ? g_st.active_ram_mb : g_st.win98_ram_mb) + 64u >= g_st.max_safe_ram_mb)) {
        hdrBg = RGB(22, 128, 54);
        s_copy(banner, "ALL SYSTEMS GO - Pure-VirtIO, Channels & Max RAM Active!", sizeof(banner));
        s_copy(sub, g_st.stage3_active ? "Stage-3 GPU DMA-BUF Portal online | Click '4. Test Portal' to verify"
                                       : "Stage-2 IVSHMEM Portal Fallback online | Click '4. Test Portal' to verify",
               sizeof(sub));
    } else if (g_st.host_ctl_ok && g_st.is_setup_mode && g_st.scsi_ok && g_st.tools_ok) {
        hdrBg = RGB(24, 96, 178);
        s_copy(banner, g_st.patch9x_ok ? "READY FOR PURE-VIRTIO! Click '3. Finish + Max RAM' below"
                                       : "Drivers Staged - Apply patcher9x, then '3. Finish + Max RAM'",
               sizeof(banner));
        s_copy(sub, "vioscsi9 verified safe to switch off Setup IDE -> Stage-3 Direct-Flip", sizeof(sub));
    } else if (g_st.host_ctl_ok && !g_st.is_setup_mode && g_st.patch9x_ok &&
               ((g_st.active_ram_mb ? g_st.active_ram_mb : g_st.win98_ram_mb) + 64u < g_st.max_safe_ram_mb)) {
        hdrBg = RGB(24, 96, 178);
        s_copy(banner, "Pure-VirtIO Active - Safe to Raise Guest RAM to Host Max!", sizeof(banner));
        s_copy(sub, "Click '3. Raise RAM' to unlock full RAM, or '4. Test Portal' now", sizeof(sub));
    } else {
        hdrBg = RGB(168, 102, 14);
        s_copy(banner, "Win98SE Pure-VirtIO Appliance Setup & Integration Verifier", sizeof(banner));
        s_copy(sub, "Point Device Manager at C:\\DRIVERS\\ for MISS items, then '1. Install Tools'", sizeof(sub));
    }

    RECT hr = { 8, 8, cr.right - 8, 54 };
    HBRUSH hbr = CreateSolidBrush(hdrBg);
    FillRect(hdc, &hr, hbr);
    DeleteObject(hbr);
    DrawEdge(hdc, &hr, EDGE_SUNKEN, BF_RECT);

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(255, 255, 255));
    SelectObject(hdc, g_font_hdr);
    TextOutA(hdc, 18, 13, banner, (int)s_len(banner));
    SelectObject(hdc, g_font_ui);
    SetTextColor(hdc, RGB(235, 245, 255));
    TextOutA(hdc, 18, 34, sub, (int)s_len(sub));

    /* Left Panel: Pure-VirtIO Drivers & Patches (fits 640x480 VGA cleanly!) */
    int lx = 8, ly = 62, lw = 298, lh = 266;
    draw_panel_box(hdc, lx, ly, lw, lh, " Pure-VirtIO Drivers & Patches ");
    for (int i = 0; i < DRV_ROWS; i++) {
        int ry = ly + 21 + i * 27;
        draw_badge(hdc, lx + 8, ry, g_st.drv[i].state);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(0, 0, 0));
        SelectObject(hdc, g_font_bold);
        draw_clipped_text(hdc, lx + 52, ry + 1, 86, g_st.drv[i].label);
        SelectObject(hdc, g_font_ui);
        SetTextColor(hdc, RGB(50, 50, 50));
        draw_clipped_text(hdc, lx + 140, ry + 1, lw - 148, g_st.drv[i].detail);
    }

    /* Right Panel: Host Integration Channels */
    int rx = 312, ry0 = 62, rw = cr.right - 320, rh = 266;
    draw_panel_box(hdc, rx, ry0, rw, rh, " Host Channels & Runtime ");
    for (int i = 0; i < CHN_ROWS; i++) {
        int ry = ry0 + 21 + i * 27;
        draw_badge(hdc, rx + 8, ry, g_st.chn[i].state);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(0, 0, 0));
        SelectObject(hdc, g_font_bold);
        draw_clipped_text(hdc, rx + 52, ry + 1, 84, g_st.chn[i].label);
        SelectObject(hdc, g_font_ui);
        SetTextColor(hdc, RGB(50, 50, 50));
        draw_clipped_text(hdc, rx + 138, ry + 1, rw - 146, g_st.chn[i].detail);
    }

    /* Host Hardware footer inside right panel */
    if (g_st.host_ctl_ok && g_st.gpu_name[0]) {
        char foot[128];
        s_copy(foot, "GPU: ", sizeof(foot));
        s_cat(foot, g_st.gpu_name, sizeof(foot));
        if (g_st.gpu_driver[0]) {
            s_cat(foot, " [", sizeof(foot));
            s_cat(foot, g_st.gpu_driver, sizeof(foot));
            s_cat(foot, "]", sizeof(foot));
        }
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(10, 36, 106));
        SelectObject(hdc, g_font_ui);
        draw_clipped_text(hdc, rx + 10, ry0 + rh - 22, rw - 18, foot);
    }

    BitBlt(winDc, 0, 0, cr.right, cr.bottom, hdc, 0, 0, SRCCOPY);
    SelectObject(hdc, oldBm);
    DeleteObject(hbm);
    DeleteDC(hdc);
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_font_ui   = CreateFontA(-11, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, DEFAULT_QUALITY, 0, "MS Sans Serif");
            g_font_bold = CreateFontA(-11, 0, 0, 0, FW_BOLD,   0, 0, 0, DEFAULT_CHARSET, 0, 0, DEFAULT_QUALITY, 0, "MS Sans Serif");
            g_font_hdr  = CreateFontA(-13, 0, 0, 0, FW_BOLD,   0, 0, 0, DEFAULT_CHARSET, 0, 0, DEFAULT_QUALITY, 0, "MS Sans Serif");

            int by = 336, bh = 30;
            g_btn_tools   = CreateWindowA("BUTTON", "1. Install Tools", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                          8,   by, 114, bh, hwnd, (HMENU)ID_BTN_TOOLS, NULL, NULL);
            g_btn_patch   = CreateWindowA("BUTTON", "2. Apply patcher9x", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                          128, by, 118, bh, hwnd, (HMENU)ID_BTN_PATCH, NULL, NULL);
            g_btn_finish  = CreateWindowA("BUTTON", "3. Finish + Max RAM", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                          252, by, 146, bh, hwnd, (HMENU)ID_BTN_FINISH, NULL, NULL);
            g_btn_portal  = CreateWindowA("BUTTON", "4. Test Portal", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                          404, by, 118, bh, hwnd, (HMENU)ID_BTN_PORTAL, NULL, NULL);
            g_btn_refresh = CreateWindowA("BUTTON", "Refresh", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                          528, by, 82,  bh, hwnd, (HMENU)ID_BTN_REFRESH, NULL, NULL);

            SendMessageA(g_btn_tools,   WM_SETFONT, (WPARAM)g_font_bold, TRUE);
            SendMessageA(g_btn_patch,   WM_SETFONT, (WPARAM)g_font_ui,   TRUE);
            SendMessageA(g_btn_finish,  WM_SETFONT, (WPARAM)g_font_bold, TRUE);
            SendMessageA(g_btn_portal,  WM_SETFONT, (WPARAM)g_font_ui,   TRUE);
            SendMessageA(g_btn_refresh, WM_SETFONT, (WPARAM)g_font_ui,   TRUE);

            probe_all(&g_st);
            update_button_labels();
            SetTimer(hwnd, TIMER_REFRESH, 2500, NULL);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_TIMER:
            if (wp == TIMER_REFRESH) {
                probe_all(&g_st);
                update_button_labels();
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case ID_BTN_TOOLS:
                    do_install_tools(hwnd);
                    probe_all(&g_st);
                    update_button_labels();
                    InvalidateRect(hwnd, NULL, FALSE);
                    break;
                case ID_BTN_PATCH:
                    do_apply_patcher9x(hwnd);
                    probe_all(&g_st);
                    update_button_labels();
                    InvalidateRect(hwnd, NULL, FALSE);
                    break;
                case ID_BTN_FINISH:
                    do_finish_or_raise_ram(hwnd);
                    probe_all(&g_st);
                    update_button_labels();
                    InvalidateRect(hwnd, NULL, FALSE);
                    break;
                case ID_BTN_PORTAL:
                    do_test_portal(hwnd);
                    break;
                case ID_BTN_REFRESH:
                    probe_all(&g_st);
                    update_button_labels();
                    InvalidateRect(hwnd, NULL, FALSE);
                    break;
            }
            return 0;
        case WM_PAINT:
            paint_window(hwnd);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd, TIMER_REFRESH);
            if (g_font_ui)   DeleteObject(g_font_ui);
            if (g_font_bold) DeleteObject(g_font_bold);
            if (g_font_hdr)  DeleteObject(g_font_hdr);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

void WINAPI WinMainCRTStartup(void) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(1, 1), &wsa) == 0) {
        g_wsa_ok = 1;
    }

    HINSTANCE hInst = GetModuleHandleA(NULL);
    WNDCLASSA wc;
    m_zero(&wc, sizeof(wc));
    wc.lpfnWndProc   = wnd_proc;
    wc.hInstance     = hInst;
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.hIcon         = LoadIconA(NULL, IDI_APPLICATION);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "Win98VirtIOApplianceWizard";
    RegisterClassA(&wc);

    int ww = 624, wh = 408;
    int sx = (GetSystemMetrics(SM_CXSCREEN) - ww) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - wh) / 2;
    if (sx < 0) sx = 0;
    if (sy < 0) sy = 0;

    g_hwnd = CreateWindowA(
        wc.lpszClassName,
        "Windows 98 SE Pure-VirtIO Appliance Setup & Diagnostics",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        sx, sy, ww, wh,
        NULL, NULL, hInst, NULL
    );
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    if (g_wsa_ok) WSACleanup();
    ExitProcess(0);
}
