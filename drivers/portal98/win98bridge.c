/*
 * win98bridge.c - Windows 98 SE Native Filesystem, L:\ Mount & App Launch Broker
 *
 * Tiny zero-CRT Win32 background daemon (C:\TOOLS\WIN98BRG.EXE, auto-started
 * via HKLM\...\Run) that:
 *   1) Auto-mounts the native Ring-0 VirtIO-9P drive L:\ -> \\VIOFS\LINUX
 *      via \\.\IFSMGR INT 21h 5F03h (and notifies Explorer / My Computer)
 *   2) Connects outbound to host win98-fuse (10.0.2.2:9899) to serve live,
 *      cache-coherent C:\ VFAT/VCACHE filesystem operations (/mnt/win98/C)
 *   3) Executes host-requested Win98 portal launches (BOP_LAUNCH_PORTAL),
 *      native Win98 ShellExecuteA launches (BOP_SHELL_EXEC), and Explorer
 *      icon/folder refreshes (BOP_SH_NOTIFY) for #39, #22, and #8.
 *
 * Build (MinGW i686, zero CRT):
 *   i686-w64-mingw32-gcc -Os -fno-builtin -Wall -Wextra -mwindows -nostdlib \
 *     -e _WinMainCRTStartup@0 -o win98bridge.exe win98bridge.c \
 *     -lkernel32 -luser32 -lshell32 -ladvapi32 -lws2_32
 */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdint.h>
#include "bridge_proto.h"

#ifndef TCP_NODELAY
#define TCP_NODELAY 1
#endif
#ifndef DBT_DEVICEARRIVAL
#define DBT_DEVICEARRIVAL 0x8000
#endif
#ifndef DBT_DEVNODES_CHANGED
#define DBT_DEVNODES_CHANGED 0x0007
#endif
#ifndef DBT_DEVTYP_VOLUME
#define DBT_DEVTYP_VOLUME 0x00000002
#endif

typedef struct {
    DWORD dbcv_size;
    DWORD dbcv_devicetype;
    DWORD dbcv_reserved;
    DWORD dbcv_unitmask;
    WORD  dbcv_flags;
} MY_DEV_BROADCAST_VOLUME;

/* IFS_IOCTL_21 structure for \\.\IFSMGR INT 21h 5F02h/5F03h/5F04h */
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

static char to_up(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c; }

static int s_ieq(const char *a, const char *b) {
    while (*a && *b) {
        if (to_up(*a) != to_up(*b)) return 0;
        a++; b++;
    }
    return (*a == *b);
}

static int s_istarts(const char *s, const char *pfx) {
    while (*pfx) {
        if (to_up(*s) != to_up(*pfx)) return 0;
        s++; pfx++;
    }
    return 1;
}

static int s_icontains(const char *hay, const char *needle) {
    size_t i, j;
    if (!hay || !needle || !needle[0]) return 0;
    for (i = 0; hay[i]; i++) {
        for (j = 0; needle[j]; j++) {
            if (!hay[i + j]) return 0;
            if (to_up(hay[i + j]) != to_up(needle[j])) break;
        }
        if (!needle[j]) return 1;
    }
    return 0;
}

static int is_safe_slug(const char *s) {
    size_t n = 0;
    if (!s || !s[0]) return 0;
    while (s[n]) {
        char c = s[n];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'))
            return 0;
        if (++n > 48u) return 0;
    }
    if (s[0] == '.' || s[n - 1u] == '.') return 0;
    return 1;
}

static int is_safe_ext_or_scheme(const char *s) {
    size_t n = 0;
    if (!s || !s[0]) return 0;
    while (s[n]) {
        char c = s[n];
        if (c == '\\' || c == '/' || c == '\t' || c == '\r' || c == '\n' ||
            (unsigned char)c < 0x20u)
            return 0;
        if (++n > 63u) return 0;
    }
    if (s_ieq(s, ".") || s_ieq(s, "..")) return 0;
    return 1;
}

static uint8_t g_assoc_out[BRIDGE_MAX_ASSOC_RESP];
static char g_enum_name[256];
static char g_assoc_progid[256];
static char g_assoc_cmd[768];
static char g_reg_s1[260], g_reg_s2[260], g_reg_s3[260], g_reg_s4[320];

static int send_reply(SOCKET s, uint16_t op, uint32_t seq, const void *payload, uint32_t len);
static int send_status(SOCKET s, uint16_t op, uint32_t seq, int32_t st);
static void reg_set_sz(HKEY root, const char *subkey, const char *val_name, const char *data);
static int reg_del_tree_simple(HKEY root, const char *subkey, int depth);
static int reg_get_sz(HKEY root, const char *subkey, const char *val_name, char *out, DWORD cap);
static void reg_set_bin(HKEY root, const char *subkey, const char *val_name, const BYTE *data, DWORD len);
static int resolve_hkcr_assoc(const char *key, char *progid_out, size_t pid_cap,
                              char *cmd_out, size_t cmd_cap);

static void sanitize_wire_field(char *dst, const char *src, size_t cap) {
    size_t i = 0;
    if (!cap) return;
    while (src && src[i] && i + 1 < cap) {
        char c = src[i];
        if (c == '\r' || c == '\n' || c == '\t') c = ' ';
        dst[i] = c;
        i++;
    }
    dst[i] = '\0';
}

static int is_safe_ico_path(const char *p) {
    const char *base;
    size_t len, i;
    if (!p || !p[0]) return 1; /* empty icon path is allowed */
    if (!s_istarts(p, "C:\\TOOLS\\ICONS\\")) return 0;
    base = p + 15;
    len = s_len(base);
    if (len < 5 || len > 64) return 0;
    if (!s_ieq(base + len - 4, ".ico")) return 0;
    for (i = 0; i < len; i++) {
        char c = base[i];
        if (c == '\\' || c == '/' || c == '"' || c == ',' || c == ':' || (unsigned char)c < 0x20u)
            return 0;
        if (c == '.' && i + 1 < len && base[i + 1] == '.') return 0;
    }
    return 1;
}

typedef struct {
    char tgt[512];
    char prm[512];
    char wd[260];
    volatile int ok;
} shell_exec_job_t;

static DWORD WINAPI shell_exec_worker(LPVOID lp) {
    shell_exec_job_t *j = (shell_exec_job_t *)lp;
    SHELLEXECUTEINFOA sei;
    m_zero(&sei, sizeof(sei));
    sei.cbSize       = sizeof(sei);
    sei.fMask        = SEE_MASK_FLAG_NO_UI | SEE_MASK_DOENVSUBST;
    sei.lpVerb       = NULL; /* Honor Win98 default verb (e.g. Winamp "Play")! */
    sei.lpFile       = j->tgt;
    sei.lpParameters = j->prm[0] ? j->prm : NULL;
    sei.lpDirectory  = j->wd[0]  ? j->wd  : NULL;
    sei.nShow        = SW_SHOWNORMAL;
    if (ShellExecuteExA(&sei)) {
        j->ok = 1;
    } else {
        /* Fallback to explicit "open" verb only if NULL verb failed */
        sei.lpVerb = "open";
        j->ok = ShellExecuteExA(&sei) ? 1 : 0;
    }
    return 0;
}

/* __attribute__((noinline)) keeps handle_rpc stack frame well under Win98 4 KB guard page! */
static __attribute__((noinline)) int handle_shell_exec_rpc(SOCKET s, const bridge_hdr_t *hdr, const uint8_t *in) {
    const char *tgt = (hdr->len > 0) ? (const char *)in : "";
    size_t l1 = s_len(tgt);
    const char *prm = (l1 + 1 < hdr->len) ? (tgt + l1 + 1) : "";
    size_t l2 = s_len(prm);
    const char *wd  = (l1 + 1 + l2 + 1 < hdr->len) ? (prm + l2 + 1) : "";
    shell_exec_job_t *job;
    HANDLE hTh;
    int ok = 0;

    if (!tgt[0]) return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
    job = (shell_exec_job_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*job));
    if (!job) return send_status(s, hdr->op, hdr->seq, BERR_ENOMEM);
    s_copy(job->tgt, tgt, sizeof(job->tgt));
    s_copy(job->prm, prm, sizeof(job->prm));
    s_copy(job->wd,  wd,  sizeof(job->wd));

    /* Run on a short-lived worker thread so slow DDE handshakes (>8s) never wedge
     * FUSE I/O or trip win98-fuse's SO_RCVTIMEO; wait up to 1.5s for fast status. */
    hTh = CreateThread(NULL, 65536, shell_exec_worker, job, 0, NULL);
    if (!hTh) {
        shell_exec_worker(job);
        ok = job->ok;
        HeapFree(GetProcessHeap(), 0, job);
        return send_status(s, hdr->op, hdr->seq, ok ? BERR_OK : BERR_ENOENT);
    }
    if (WaitForSingleObject(hTh, 1500) == WAIT_OBJECT_0) {
        ok = job->ok;
        CloseHandle(hTh);
        HeapFree(GetProcessHeap(), 0, job);
        return send_status(s, hdr->op, hdr->seq, ok ? BERR_OK : BERR_ENOENT);
    }
    /* Still running (e.g., slow cold-start or DDE): detach cleanly, don't free job while worker uses it */
    CloseHandle(hTh);
    return send_status(s, hdr->op, hdr->seq, BERR_OK);
}

static __attribute__((noinline)) int handle_query_assoc_rpc(SOCKET s, const bridge_hdr_t *hdr, const uint8_t *in) {
    const char *key = (hdr->len > 0) ? (const char *)in : "";
    bridge_status_resp_t *sr = (bridge_status_resp_t *)g_assoc_out;
    char *dst = (char *)(g_assoc_out + sizeof(*sr));
    size_t cap = sizeof(g_assoc_out) - sizeof(*sr);
    if (!is_safe_ext_or_scheme(key))
        return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
    g_assoc_progid[0] = '\0';
    g_assoc_cmd[0] = '\0';
    if (!resolve_hkcr_assoc(key, g_assoc_progid, sizeof(g_assoc_progid),
                            g_assoc_cmd, sizeof(g_assoc_cmd)))
        return send_status(s, hdr->op, hdr->seq, BERR_ENOENT);
    sanitize_wire_field(g_reg_s1, g_assoc_progid, sizeof(g_reg_s1));
    sanitize_wire_field(g_reg_s4, g_assoc_cmd, sizeof(g_reg_s4));
    sr->status = BERR_OK;
    s_copy(dst, g_reg_s1, cap);
    s_cat(dst, "\t", cap);
    s_cat(dst, g_reg_s4, cap);
    return send_reply(s, hdr->op, hdr->seq, g_assoc_out,
                      (uint32_t)(sizeof(*sr) + s_len(dst) + 1u));
}

static __attribute__((noinline)) int handle_reg_assoc_rpc(SOCKET s, const bridge_hdr_t *hdr, const uint8_t *in) {
    /* Narrowly scoped HKCR\Portal98App.* & Linux-override sync commands:
     *   APP_SET\t<slug>\t<exe_path>\t<ico_path>
     *   APP_DEL\t<slug>
     *   LIST_APPS
     *   LIST_LINUX_ASSOCS
     *   RESTORE_EXT\t<ext_or_scheme>\t<slug>\t<exe_path>
     */
    const char *req = (hdr->len > 0) ? (const char *)in : "";
    bridge_status_resp_t *sr = (bridge_status_resp_t *)g_assoc_out;
    char *out = (char *)(g_assoc_out + sizeof(*sr));
    size_t ocap = sizeof(g_assoc_out) - sizeof(*sr);
    out[0] = '\0';

    if (s_istarts(req, "APP_SET\t")) {
        char slug[64], kbase[96], ksub[160];
        const char *p = req + 8;
        size_t i = 0;
        static const BYTE fta_exclude[4] = { 0x01, 0x00, 0x00, 0x00 };
        while (*p && *p != '\t' && i + 1 < sizeof(slug)) slug[i++] = *p++;
        slug[i] = '\0';
        if (*p != '\t' || !is_safe_slug(slug))
            return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
        p++;
        i = 0;
        while (*p && *p != '\t' && i + 1 < sizeof(g_reg_s1)) g_reg_s1[i++] = *p++;
        g_reg_s1[i] = '\0';
        if (*p != '\t' && *p != '\0')
            return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
        /* Construct canonical exe path from validated slug (zero traversal/quote injection!) */
        s_copy(g_reg_s2, "C:\\TOOLS\\APPS\\", sizeof(g_reg_s2));
        s_cat(g_reg_s2, slug, sizeof(g_reg_s2));
        s_cat(g_reg_s2, ".exe", sizeof(g_reg_s2));
        if (!s_ieq(g_reg_s1, g_reg_s2))
            return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
        g_reg_s3[0] = '\0';
        if (*p == '\t') {
            p++;
            i = 0;
            while (*p && *p != '\t' && *p != '\r' && *p != '\n' && i + 1 < sizeof(g_reg_s3))
                g_reg_s3[i++] = *p++;
            g_reg_s3[i] = '\0';
            if (*p != '\0' && *p != '\r' && *p != '\n')
                return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
        }
        if (!is_safe_ico_path(g_reg_s3))
            return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);

        s_copy(kbase, "Portal98App.", sizeof(kbase));
        s_cat(kbase, slug, sizeof(kbase));
        /* Empty default desc + FTA_Exclude keeps Folder Options -> File Types tidy
         * while Win98 SHELL32 OpenAs_RunDLL still populates the Open With dialog! */
        reg_set_sz(HKEY_CLASSES_ROOT, kbase, "", "");
        reg_set_bin(HKEY_CLASSES_ROOT, kbase, "EditFlags", fta_exclude, sizeof(fta_exclude));
        if (g_reg_s3[0]) {
            s_copy(ksub, kbase, sizeof(ksub));
            s_cat(ksub, "\\DefaultIcon", sizeof(ksub));
            s_copy(g_reg_s4, g_reg_s3, sizeof(g_reg_s4));
            s_cat(g_reg_s4, ",0", sizeof(g_reg_s4));
            reg_set_sz(HKEY_CLASSES_ROOT, ksub, "", g_reg_s4);
        }
        s_copy(ksub, kbase, sizeof(ksub));
        s_cat(ksub, "\\shell", sizeof(ksub));
        reg_set_sz(HKEY_CLASSES_ROOT, ksub, "", "open");
        s_copy(ksub, kbase, sizeof(ksub));
        s_cat(ksub, "\\shell\\open\\command", sizeof(ksub));
        s_copy(g_reg_s4, "\"", sizeof(g_reg_s4));
        s_cat(g_reg_s4, g_reg_s2, sizeof(g_reg_s4));
        s_cat(g_reg_s4, "\" \"%1\"", sizeof(g_reg_s4));
        reg_set_sz(HKEY_CLASSES_ROOT, ksub, "", g_reg_s4);
        return send_status(s, hdr->op, hdr->seq, BERR_OK);
    } else if (s_istarts(req, "APP_DEL\t")) {
        char slug[64], kbase[96];
        s_copy(slug, req + 8, sizeof(slug));
        if (!is_safe_slug(slug))
            return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
        s_copy(kbase, "Portal98App.", sizeof(kbase));
        s_cat(kbase, slug, sizeof(kbase));
        reg_del_tree_simple(HKEY_CLASSES_ROOT, kbase, 0);
        return send_status(s, hdr->op, hdr->seq, BERR_OK);
    } else if (s_ieq(req, "LIST_APPS")) {
        DWORD idx = 0;
        size_t o = 0;
        for (;;) {
            DWORD nlen = sizeof(g_enum_name);
            LONG rc = RegEnumKeyExA(HKEY_CLASSES_ROOT, idx++, g_enum_name, &nlen, NULL, NULL, NULL, NULL);
            if (rc == ERROR_NO_MORE_ITEMS) break;
            if (rc == ERROR_MORE_DATA) continue;
            if (rc != ERROR_SUCCESS) break;
            g_enum_name[nlen < sizeof(g_enum_name) ? nlen : sizeof(g_enum_name) - 1u] = '\0';
            if (s_istarts(g_enum_name, "Portal98App.")) {
                const char *sl = g_enum_name + 12;
                size_t slen = s_len(sl);
                if (o + slen + 2u < ocap) {
                    m_copy(out + o, sl, slen);
                    o += slen;
                    out[o++] = '\n';
                    out[o] = '\0';
                }
            }
        }
        sr->status = BERR_OK;
        return send_reply(s, hdr->op, hdr->seq, g_assoc_out,
                          (uint32_t)(sizeof(*sr) + o + 1u));
    } else if (s_ieq(req, "LIST_LINUX_ASSOCS")) {
        DWORD idx = 0;
        size_t o = 0;
        /* Scan all .ext keys plus URL Protocol keys for commands pointing to C:\TOOLS\APPS\ */
        for (;;) {
            DWORD nlen = sizeof(g_enum_name);
            int want = 0;
            LONG rc = RegEnumKeyExA(HKEY_CLASSES_ROOT, idx++, g_enum_name, &nlen, NULL, NULL, NULL, NULL);
            if (rc == ERROR_NO_MORE_ITEMS) break;
            if (rc == ERROR_MORE_DATA) continue;
            if (rc != ERROR_SUCCESS) break;
            g_enum_name[nlen < sizeof(g_enum_name) ? nlen : sizeof(g_enum_name) - 1u] = '\0';
            if (g_enum_name[0] == '.' && nlen > 1u && nlen < 32u) {
                want = 1;
            } else if (nlen >= 2u && nlen < 32u && !s_istarts(g_enum_name, "Portal98")) {
                HKEY hk = NULL;
                if (RegOpenKeyExA(HKEY_CLASSES_ROOT, g_enum_name, 0, KEY_READ, &hk) == ERROR_SUCCESS) {
                    if (RegQueryValueExA(hk, "URL Protocol", NULL, NULL, NULL, NULL) == ERROR_SUCCESS)
                        want = 1;
                    RegCloseKey(hk);
                }
            }
            if (!want) continue;
            g_assoc_progid[0] = '\0';
            g_assoc_cmd[0] = '\0';
            if (resolve_hkcr_assoc(g_enum_name, g_assoc_progid, sizeof(g_assoc_progid),
                                   g_assoc_cmd, sizeof(g_assoc_cmd))) {
                if (s_icontains(g_assoc_cmd, "\\TOOLS\\APPS\\")) {
                    size_t l1, l2, l3;
                    sanitize_wire_field(g_reg_s1, g_enum_name, sizeof(g_reg_s1));
                    sanitize_wire_field(g_reg_s2, g_assoc_progid, sizeof(g_reg_s2));
                    sanitize_wire_field(g_reg_s4, g_assoc_cmd, sizeof(g_reg_s4));
                    l1 = s_len(g_reg_s1); l2 = s_len(g_reg_s2); l3 = s_len(g_reg_s4);
                    if (o + l1 + l2 + l3 + 4u < ocap) {
                        m_copy(out + o, g_reg_s1, l1); o += l1;
                        out[o++] = '\t';
                        m_copy(out + o, g_reg_s2, l2); o += l2;
                        out[o++] = '\t';
                        m_copy(out + o, g_reg_s4, l3); o += l3;
                        out[o++] = '\n';
                        out[o] = '\0';
                    }
                }
            }
        }
        sr->status = BERR_OK;
        return send_reply(s, hdr->op, hdr->seq, g_assoc_out,
                          (uint32_t)(sizeof(*sr) + o + 1u));
    } else if (s_istarts(req, "RESTORE_EXT\t")) {
        /* RESTORE_EXT\t<ext_or_scheme>\t<slug>\t<exe_path>
         * Only restores onto unassigned or default PORTALOP.EXE / IE entries;
         * NEVER clobbers a user's Win98-native app (even if edited on Portal98.*)! */
        char ext[64], slug[64];
        const char *p = req + 12;
        size_t i = 0;
        int is_default_or_empty;
        while (*p && *p != '\t' && i + 1 < sizeof(ext)) ext[i++] = *p++;
        ext[i] = '\0';
        if (*p != '\t' || !is_safe_ext_or_scheme(ext))
            return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
        p++;
        i = 0;
        while (*p && *p != '\t' && i + 1 < sizeof(slug)) slug[i++] = *p++;
        slug[i] = '\0';
        if (*p != '\t' || !is_safe_slug(slug))
            return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
        p++;
        i = 0;
        while (*p && *p != '\t' && *p != '\r' && *p != '\n' && i + 1 < sizeof(g_reg_s1))
            g_reg_s1[i++] = *p++;
        g_reg_s1[i] = '\0';
        if (*p != '\0' && *p != '\r' && *p != '\n')
            return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);

        s_copy(g_reg_s2, "C:\\TOOLS\\APPS\\", sizeof(g_reg_s2));
        s_cat(g_reg_s2, slug, sizeof(g_reg_s2));
        s_cat(g_reg_s2, ".exe", sizeof(g_reg_s2));
        if (!s_ieq(g_reg_s1, g_reg_s2))
            return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);

        g_assoc_progid[0] = '\0';
        g_assoc_cmd[0] = '\0';
        resolve_hkcr_assoc(ext, g_assoc_progid, sizeof(g_assoc_progid),
                           g_assoc_cmd, sizeof(g_assoc_cmd));
        is_default_or_empty = (!g_assoc_cmd[0]) ||
            s_icontains(g_assoc_cmd, "PORTALOP.EXE") ||
            s_icontains(g_assoc_cmd, "iexplore.exe");
        if (!is_default_or_empty) {
            return send_status(s, hdr->op, hdr->seq, BERR_EEXIST);
        }

        s_copy(g_reg_s4, "\"", sizeof(g_reg_s4));
        s_cat(g_reg_s4, g_reg_s2, sizeof(g_reg_s4));
        s_cat(g_reg_s4, "\" \"%1\"", sizeof(g_reg_s4));

        if (ext[0] == '.') {
            /* Create a dedicated editable ProgID (NO FTA_Exclude!) so the restored
             * extension stays visible and editable in Folder Options -> File Types! */
            char pid[96], ksub[160], desc[96];
            const char *nodot = ext + 1;
            if (!is_safe_slug(nodot)) return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
            s_copy(pid, "Portal98Ext.", sizeof(pid));
            s_cat(pid, nodot, sizeof(pid));
            s_copy(desc, nodot, sizeof(desc));
            for (i = 0; desc[i]; i++) desc[i] = to_up(desc[i]);
            s_cat(desc, " File (Linux Portal)", sizeof(desc));
            reg_set_sz(HKEY_CLASSES_ROOT, pid, "", desc);
            s_copy(ksub, pid, sizeof(ksub)); s_cat(ksub, "\\DefaultIcon", sizeof(ksub));
            s_copy(g_reg_s3, g_reg_s2, sizeof(g_reg_s3)); s_cat(g_reg_s3, ",0", sizeof(g_reg_s3));
            reg_set_sz(HKEY_CLASSES_ROOT, ksub, "", g_reg_s3);
            s_copy(ksub, pid, sizeof(ksub)); s_cat(ksub, "\\shell", sizeof(ksub));
            reg_set_sz(HKEY_CLASSES_ROOT, ksub, "", "open");
            s_copy(ksub, pid, sizeof(ksub)); s_cat(ksub, "\\shell\\open\\command", sizeof(ksub));
            reg_set_sz(HKEY_CLASSES_ROOT, ksub, "", g_reg_s4);
            reg_set_sz(HKEY_CLASSES_ROOT, ext, "", pid);
        } else {
            /* Custom or http/https URL scheme */
            char ksh[96], kcmd[96], kdde[96];
            if (!is_safe_slug(ext)) return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
            s_copy(ksh,  ext, sizeof(ksh));  s_cat(ksh,  "\\shell", sizeof(ksh));
            s_copy(kcmd, ext, sizeof(kcmd)); s_cat(kcmd, "\\shell\\open\\command", sizeof(kcmd));
            s_copy(kdde, ext, sizeof(kdde)); s_cat(kdde, "\\shell\\open\\ddeexec", sizeof(kdde));
            reg_set_sz(HKEY_CLASSES_ROOT, ext, "URL Protocol", "");
            reg_set_sz(HKEY_CLASSES_ROOT, ksh, "", "open");
            reg_set_sz(HKEY_CLASSES_ROOT, kcmd, "", g_reg_s4);
            reg_del_tree_simple(HKEY_CLASSES_ROOT, kdde, 0);
        }
        return send_status(s, hdr->op, hdr->seq, BERR_OK);
    }
    return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
}

/* =========================================================================
 * Timestamp Conversion (Win32 FILETIME <-> Unix seconds)
 * ========================================================================= */
static uint64_t u64_div_u32_c(uint64_t n, uint32_t d) {
    uint32_t hi = (uint32_t)(n >> 32);
    uint32_t lo = (uint32_t)(n & 0xFFFFFFFFULL);
    uint32_t qhi, qlo, rem;
    __asm__ volatile (
        "xorl %%edx, %%edx\n\t"
        "divl %4\n\t"
        "movl %%eax, %0\n\t"
        "movl %3, %%eax\n\t"
        "divl %4\n\t"
        "movl %%eax, %1\n\t"
        : "=&r"(qhi), "=&r"(qlo), "=&d"(rem)
        : "rm"(lo), "rm"(d), "a"(hi)
        : "cc"
    );
    return ((uint64_t)qhi << 32) | (uint64_t)qlo;
}

static int64_t filetime_to_unix(const FILETIME *ft) {
    uint64_t v = ((uint64_t)ft->dwHighDateTime << 32) | (uint64_t)ft->dwLowDateTime;
    const uint64_t epoch_100ns = 116444736000000000ULL;
    if (v <= epoch_100ns) return 0;
    return (int64_t)u64_div_u32_c(v - epoch_100ns, 10000000u);
}

static void unix_to_filetime(int64_t sec, FILETIME *ft) {
    uint64_t v = ((uint64_t)(sec > 0 ? sec : 0) * 10000000ULL) + 116444736000000000ULL;
    ft->dwLowDateTime  = (DWORD)(v & 0xFFFFFFFFULL);
    ft->dwHighDateTime = (DWORD)(v >> 32);
}

static int32_t winerr_to_berr(DWORD e) {
    switch (e) {
        case ERROR_SUCCESS:             return BERR_OK;
        case ERROR_FILE_NOT_FOUND:      return BERR_ENOENT;
        case ERROR_PATH_NOT_FOUND:      return BERR_ENOENT;
        case ERROR_TOO_MANY_OPEN_FILES: return BERR_EMFILE;
        case ERROR_ACCESS_DENIED:       return BERR_EACCES;
        case ERROR_INVALID_HANDLE:      return BERR_EBADF;
        case ERROR_NOT_ENOUGH_MEMORY:
        case ERROR_OUTOFMEMORY:         return BERR_ENOMEM;
        case ERROR_WRITE_PROTECT:       return BERR_EROFS;
        case ERROR_SHARING_VIOLATION:
        case ERROR_LOCK_VIOLATION:      return BERR_EBUSY;
        case ERROR_FILE_EXISTS:
        case ERROR_ALREADY_EXISTS:      return BERR_EEXIST;
        case ERROR_DISK_FULL:
        case ERROR_HANDLE_DISK_FULL:    return BERR_ENOSPC;
        case ERROR_DIR_NOT_EMPTY:       return BERR_ENOTEMPTY;
        case ERROR_DIRECTORY:           return BERR_ENOTDIR;
        case ERROR_FILENAME_EXCED_RANGE:return BERR_ENAMETOOLONG;
        case ERROR_INVALID_NAME:
        case ERROR_INVALID_PARAMETER:   return BERR_EINVAL;
        default:                        return BERR_EIO;
    }
}

/* =========================================================================
 * Native VirtIO-9P L:\ Auto-Mount via \\.\IFSMGR INT 21h 5F03h
 * ========================================================================= */
static int g_viofs_loaded = 0;
static int g_l_mounted = 0;

static unsigned ifs_int21(HANDLE hIfs, IFS_INT21_REQ *req) {
    DWORD cb = 0;
    req->dwProvider = 0xFFFFFFFFu;
    if (!DeviceIoControl(hIfs, IFS_IOCTL_21, req, sizeof(*req), req, sizeof(*req), &cb, NULL)) {
        DWORD e = GetLastError();
        return e ? (unsigned)e : ERROR_GEN_FAILURE;
    }
    return req->wError;
}

static int ensure_l_drive_mounted(void) {
    HANDLE hVio, hIfs;
    IFS_INT21_REQ req;
    char szLocal[4];
    char szRemote[32];
    DWORD drives;
    unsigned err;

    /* Check if viofs9.vxd is present */
    hVio = CreateFileA("\\\\.\\VIOFS9", 0, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (hVio != INVALID_HANDLE_VALUE) {
        g_viofs_loaded = 1;
        CloseHandle(hVio);
    }

    drives = GetLogicalDrives();
    if (drives & (1u << ('L' - 'A'))) {
        if (GetFileAttributesA("L:\\") != 0xFFFFFFFFu) {
            g_l_mounted = 1;
            return 1;
        }
    }

    hIfs = CreateFileA("\\\\.\\IFSMGR", 0, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (hIfs == INVALID_HANDLE_VALUE) return 0;

    szLocal[0] = 'L'; szLocal[1] = ':'; szLocal[2] = '\0'; szLocal[3] = '\0';
    m_zero(szRemote, sizeof(szRemote));
    s_copy(szRemote, "\\\\VIOFS\\LINUX", sizeof(szRemote) - 1);
    /* Double-NUL terminated (empty password after remote name for INT 21h 5F03h) */
    szRemote[s_len(szRemote) + 1] = '\0';

    m_zero(&req, sizeof(req));
    req.dwEax = 0x5F03u;
    req.dwEbx = 4u; /* Disk device */
    req.dwEsi = (DWORD)szLocal;
    req.dwEdi = (DWORD)szRemote;
    err = ifs_int21(hIfs, &req);
    CloseHandle(hIfs);

    if (err == 0 || err == ERROR_ALREADY_ASSIGNED) {
        g_l_mounted = 1;
        /* Notify Win98 Explorer / My Computer asynchronously (never stall boot!) */
        SHChangeNotify(SHCNE_DRIVEADD, SHCNF_PATH, "L:\\", NULL);
        PostMessageA(HWND_BROADCAST, WM_DEVICECHANGE, DBT_DEVNODES_CHANGED, 0);
        return 1;
    }
    return 0;
}

/* =========================================================================
 * Open Handle Table & Path Helpers for Live Win98 C:\
 * ========================================================================= */
static HANDLE g_handles[BRIDGE_MAX_HANDLES];
static uint8_t g_inbuf[BRIDGE_MAX_PAYLOAD + 1];
static uint8_t g_outbuf[BRIDGE_MAX_PAYLOAD];

static void close_all_handles(void) {
    uint32_t i;
    for (i = 0; i < BRIDGE_MAX_HANDLES; i++) {
        if (g_handles[i] && g_handles[i] != INVALID_HANDLE_VALUE) {
            CloseHandle(g_handles[i]);
            g_handles[i] = INVALID_HANDLE_VALUE;
        }
    }
}

static uint32_t alloc_handle_slot(HANDLE h) {
    uint32_t i;
    for (i = 0; i < BRIDGE_MAX_HANDLES; i++) {
        if (g_handles[i] == INVALID_HANDLE_VALUE || g_handles[i] == NULL) {
            g_handles[i] = h;
            return i + 1u; /* 1-based wire handle */
        }
    }
    return 0;
}

static HANDLE get_handle_slot(uint32_t fh) {
    if (fh == 0 || fh > BRIDGE_MAX_HANDLES) return INVALID_HANDLE_VALUE;
    return g_handles[fh - 1u];
}

static void free_handle_slot(uint32_t fh) {
    if (fh == 0 || fh > BRIDGE_MAX_HANDLES) return;
    if (g_handles[fh - 1u] != INVALID_HANDLE_VALUE && g_handles[fh - 1u] != NULL)
        CloseHandle(g_handles[fh - 1u]);
    g_handles[fh - 1u] = INVALID_HANDLE_VALUE;
}

/* Build full "C:\..." path from wire relative path */
static int build_c_path(const char *rel, char *out, size_t cap) {
    size_t o = 0, i = 0;
    if (cap < 8) return 0;
    out[o++] = 'C'; out[o++] = ':'; out[o++] = '\\';
    if (rel) {
        while (rel[i] == '/' || rel[i] == '\\') i++;
        while (rel[i] && o + 2 < cap) {
            char c = rel[i++];
            if (c == '/') c = '\\';
            out[o++] = c;
        }
    }
    /* Strip trailing backslash unless root "C:\" */
    while (o > 3 && out[o - 1] == '\\') o--;
    out[o] = '\0';
    return 1;
}

/* Skip Win98 locked swapfile & active registry hives so Linux tools never hang */
static int is_locked_sys_file(const char *dir_c, const char *fname) {
    if (s_ieq(fname, "WIN386.SWP") || s_ieq(fname, "PAGEFILE.SYS") ||
        s_ieq(fname, "386SPART.PAR"))
        return 1;
    if (s_ieq(dir_c, "C:\\WINDOWS") &&
        (s_ieq(fname, "SYSTEM.DAT") || s_ieq(fname, "USER.DAT") ||
         s_ieq(fname, "SYSTEM.DA0") || s_ieq(fname, "USER.DA0") ||
         s_ieq(fname, "WIN386.SWP")))
        return 1;
    return 0;
}

/* =========================================================================
 * Socket Helpers
 * ========================================================================= */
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

static int send_reply(SOCKET s, uint16_t op, uint32_t seq, const void *payload, uint32_t len) {
    bridge_hdr_t h;
    h.magic = BRIDGE_MAGIC;
    h.op    = op;
    h.flags = 0;
    h.seq   = seq;
    h.len   = len;
    if (!send_all(s, &h, sizeof(h))) return 0;
    if (len > 0 && !send_all(s, payload, len)) return 0;
    return 1;
}

static int send_status(SOCKET s, uint16_t op, uint32_t seq, int32_t st) {
    bridge_status_resp_t r;
    r.status = st;
    return send_reply(s, op, seq, &r, sizeof(r));
}

/* =========================================================================
 * RPC Request Dispatcher
 * ========================================================================= */
static int handle_rpc(SOCKET s, const bridge_hdr_t *hdr, const uint8_t *in) {
    char cpath[MAX_PATH + 32];

    switch (hdr->op) {
        case BOP_PING: {
            bridge_ping_resp_t r;
            r.status       = BERR_OK;
            r.l_mounted    = (uint32_t)g_l_mounted;
            r.drives_mask  = GetLogicalDrives();
            r.viofs_loaded = (uint32_t)g_viofs_loaded;
            return send_reply(s, hdr->op, hdr->seq, &r, sizeof(r));
        }

        case BOP_MOUNT_L: {
            int ok = ensure_l_drive_mounted();
            return send_status(s, hdr->op, hdr->seq, ok ? BERR_OK : BERR_ENOENT);
        }

        case BOP_GETATTR: {
            bridge_stat_resp_t r;
            const char *rel = (hdr->len > 0) ? (const char *)in : "";
            m_zero(&r, sizeof(r));
            build_c_path(rel, cpath, sizeof(cpath));
            if (s_ieq(cpath, "C:\\")) {
                r.status    = BERR_OK;
                r.win_attr  = FILE_ATTRIBUTE_DIRECTORY;
                r.mtime_sec = 946684800; /* 2000-01-01 */
                r.atime_sec = r.mtime_sec;
                r.ctime_sec = r.mtime_sec;
            } else {
                WIN32_FIND_DATAA fd;
                HANDLE hf = FindFirstFileA(cpath, &fd);
                if (hf == INVALID_HANDLE_VALUE) {
                    DWORD attr = GetFileAttributesA(cpath);
                    if (attr == 0xFFFFFFFFu) {
                        r.status = winerr_to_berr(GetLastError());
                    } else {
                        r.status   = BERR_OK;
                        r.win_attr = attr;
                    }
                } else {
                    FindClose(hf);
                    r.status    = BERR_OK;
                    r.win_attr  = fd.dwFileAttributes;
                    r.size_lo   = fd.nFileSizeLow;
                    r.size_hi   = fd.nFileSizeHigh;
                    r.mtime_sec = filetime_to_unix(&fd.ftLastWriteTime);
                    r.atime_sec = filetime_to_unix(&fd.ftLastAccessTime);
                    r.ctime_sec = filetime_to_unix(&fd.ftCreationTime);
                }
            }
            return send_reply(s, hdr->op, hdr->seq, &r, sizeof(r));
        }

        case BOP_READDIR: {
            const char *rel = (hdr->len > 0) ? (const char *)in : "";
            char pattern[MAX_PATH + 36];
            WIN32_FIND_DATAA fd;
            HANDLE hf;
            bridge_readdir_resp_t *resp = (bridge_readdir_resp_t *)g_outbuf;
            uint32_t out_off = sizeof(*resp), count = 0;

            build_c_path(rel, cpath, sizeof(cpath));
            s_copy(pattern, cpath, sizeof(pattern));
            if (pattern[s_len(pattern) - 1] != '\\') s_cat(pattern, "\\", sizeof(pattern));
            s_cat(pattern, "*", sizeof(pattern));

            hf = FindFirstFileA(pattern, &fd);
            if (hf == INVALID_HANDLE_VALUE) {
                DWORD e = GetLastError();
                if (e == ERROR_FILE_NOT_FOUND || e == ERROR_NO_MORE_FILES) {
                    resp->status = BERR_OK;
                    resp->count  = 0;
                    return send_reply(s, hdr->op, hdr->seq, g_outbuf, sizeof(*resp));
                }
                return send_status(s, hdr->op, hdr->seq, winerr_to_berr(e));
            }
            do {
                size_t nlen = s_len(fd.cFileName);
                bridge_dirent_wire_t ent;
                if (fd.cFileName[0] == '.' &&
                    (fd.cFileName[1] == '\0' || (fd.cFileName[1] == '.' && fd.cFileName[2] == '\0')))
                    continue;
                if (fd.dwFileAttributes & 0x08u) continue; /* Volume label */
                if (is_locked_sys_file(cpath, fd.cFileName)) continue;
                if (out_off + sizeof(ent) + nlen > sizeof(g_outbuf)) break;

                ent.win_attr  = fd.dwFileAttributes;
                ent.size_lo   = fd.nFileSizeLow;
                ent.size_hi   = fd.nFileSizeHigh;
                ent.mtime_sec = filetime_to_unix(&fd.ftLastWriteTime);
                ent.atime_sec = filetime_to_unix(&fd.ftLastAccessTime);
                ent.ctime_sec = filetime_to_unix(&fd.ftCreationTime);
                ent.name_len  = (uint16_t)nlen;
                m_copy(g_outbuf + out_off, &ent, sizeof(ent));
                out_off += sizeof(ent);
                m_copy(g_outbuf + out_off, fd.cFileName, nlen);
                out_off += (uint32_t)nlen;
                count++;
            } while (FindNextFileA(hf, &fd));
            FindClose(hf);

            resp->status = BERR_OK;
            resp->count  = count;
            return send_reply(s, hdr->op, hdr->seq, g_outbuf, out_off);
        }

        case BOP_OPEN:
        case BOP_CREATE: {
            bridge_open_resp_t r;
            const bridge_open_req_t *req = (const bridge_open_req_t *)in;
            const char *rel;
            DWORD access = GENERIC_READ, disp = OPEN_EXISTING;
            HANDLE h;
            uint32_t slot;
            m_zero(&r, sizeof(r));
            if (hdr->len <= sizeof(*req)) return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
            rel = (const char *)(in + sizeof(*req));
            build_c_path(rel, cpath, sizeof(cpath));

            if ((req->flags & BOPEN_ACCMODE) == BOPEN_WRONLY) access = GENERIC_WRITE;
            else if ((req->flags & BOPEN_ACCMODE) == BOPEN_RDWR) access = GENERIC_READ | GENERIC_WRITE;
            else access = GENERIC_READ;

            if (hdr->op == BOP_CREATE || (req->flags & BOPEN_CREAT)) {
                if (req->flags & BOPEN_EXCL) disp = CREATE_NEW;
                else if (req->flags & BOPEN_TRUNC) disp = CREATE_ALWAYS;
                else disp = OPEN_ALWAYS;
                access |= GENERIC_WRITE;
            } else if (req->flags & BOPEN_TRUNC) {
                disp = TRUNCATE_EXISTING;
                access |= GENERIC_WRITE;
            }

            h = CreateFileA(cpath, access, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, disp, FILE_ATTRIBUTE_NORMAL, NULL);
            if (h == INVALID_HANDLE_VALUE) {
                r.status = winerr_to_berr(GetLastError());
            } else {
                slot = alloc_handle_slot(h);
                if (!slot) {
                    CloseHandle(h);
                    r.status = BERR_EMFILE;
                } else {
                    r.status = BERR_OK;
                    r.fh     = slot;
                }
            }
            return send_reply(s, hdr->op, hdr->seq, &r, sizeof(r));
        }

        case BOP_RELEASE: {
            const bridge_release_req_t *req = (const bridge_release_req_t *)in;
            if (hdr->len >= sizeof(*req)) free_handle_slot(req->fh);
            return send_status(s, hdr->op, hdr->seq, BERR_OK);
        }

        case BOP_READ: {
            const bridge_read_req_t *req = (const bridge_read_req_t *)in;
            bridge_read_resp_t *resp = (bridge_read_resp_t *)g_outbuf;
            HANDLE h;
            DWORD got = 0;
            uint32_t want;
            if (hdr->len < sizeof(*req)) return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
            h = get_handle_slot(req->fh);
            if (h == INVALID_HANDLE_VALUE) return send_status(s, hdr->op, hdr->seq, BERR_EBADF);
            want = req->size > BRIDGE_MAX_IO ? BRIDGE_MAX_IO : req->size;
            if (SetFilePointer(h, (LONG)(req->offset & 0xFFFFFFFFULL), NULL, FILE_BEGIN) == 0xFFFFFFFFu &&
                GetLastError() != NO_ERROR) {
                return send_status(s, hdr->op, hdr->seq, winerr_to_berr(GetLastError()));
            }
            if (!ReadFile(h, g_outbuf + sizeof(*resp), want, &got, NULL)) {
                return send_status(s, hdr->op, hdr->seq, winerr_to_berr(GetLastError()));
            }
            resp->status = BERR_OK;
            resp->got    = got;
            return send_reply(s, hdr->op, hdr->seq, g_outbuf, sizeof(*resp) + got);
        }

        case BOP_WRITE: {
            const bridge_write_req_t *req = (const bridge_write_req_t *)in;
            bridge_write_resp_t r;
            HANDLE h;
            DWORD put = 0;
            uint32_t cnt;
            if (hdr->len < sizeof(*req)) return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
            h = get_handle_slot(req->fh);
            if (h == INVALID_HANDLE_VALUE) return send_status(s, hdr->op, hdr->seq, BERR_EBADF);
            cnt = req->size;
            if (cnt > hdr->len - sizeof(*req)) cnt = hdr->len - sizeof(*req);
            if (SetFilePointer(h, (LONG)(req->offset & 0xFFFFFFFFULL), NULL, FILE_BEGIN) == 0xFFFFFFFFu &&
                GetLastError() != NO_ERROR) {
                return send_status(s, hdr->op, hdr->seq, winerr_to_berr(GetLastError()));
            }
            if (!WriteFile(h, in + sizeof(*req), cnt, &put, NULL)) {
                return send_status(s, hdr->op, hdr->seq, winerr_to_berr(GetLastError()));
            }
            r.status  = BERR_OK;
            r.written = put;
            return send_reply(s, hdr->op, hdr->seq, &r, sizeof(r));
        }

        case BOP_TRUNCATE: {
            const bridge_truncate_req_t *req = (const bridge_truncate_req_t *)in;
            HANDLE h;
            int32_t st = BERR_OK;
            if (hdr->len <= sizeof(*req)) return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
            build_c_path((const char *)(in + sizeof(*req)), cpath, sizeof(cpath));
            h = CreateFileA(cpath, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (h == INVALID_HANDLE_VALUE) {
                st = winerr_to_berr(GetLastError());
            } else {
                if (SetFilePointer(h, (LONG)(req->size & 0xFFFFFFFFULL), NULL, FILE_BEGIN) == 0xFFFFFFFFu &&
                    GetLastError() != NO_ERROR)
                    st = winerr_to_berr(GetLastError());
                else if (!SetEndOfFile(h))
                    st = winerr_to_berr(GetLastError());
                CloseHandle(h);
            }
            return send_status(s, hdr->op, hdr->seq, st);
        }

        case BOP_UNLINK: {
            build_c_path((const char *)in, cpath, sizeof(cpath));
            if (!DeleteFileA(cpath)) {
                DWORD e = GetLastError();
                if (e == ERROR_ACCESS_DENIED) {
                    /* Retry after clearing RO attribute if file */
                    DWORD a = GetFileAttributesA(cpath);
                    if (a != 0xFFFFFFFFu && !(a & FILE_ATTRIBUTE_DIRECTORY) && (a & FILE_ATTRIBUTE_READONLY)) {
                        SetFileAttributesA(cpath, a & ~FILE_ATTRIBUTE_READONLY);
                        if (DeleteFileA(cpath)) return send_status(s, hdr->op, hdr->seq, BERR_OK);
                    }
                }
                return send_status(s, hdr->op, hdr->seq, winerr_to_berr(e));
            }
            return send_status(s, hdr->op, hdr->seq, BERR_OK);
        }

        case BOP_MKDIR: {
            build_c_path((const char *)in, cpath, sizeof(cpath));
            if (!CreateDirectoryA(cpath, NULL))
                return send_status(s, hdr->op, hdr->seq, winerr_to_berr(GetLastError()));
            return send_status(s, hdr->op, hdr->seq, BERR_OK);
        }

        case BOP_RMDIR: {
            build_c_path((const char *)in, cpath, sizeof(cpath));
            if (!RemoveDirectoryA(cpath))
                return send_status(s, hdr->op, hdr->seq, winerr_to_berr(GetLastError()));
            return send_status(s, hdr->op, hdr->seq, BERR_OK);
        }

        case BOP_RENAME: {
            const char *p1 = (const char *)in;
            size_t l1 = s_len(p1);
            char dst_c[MAX_PATH + 32];
            if (l1 + 1 >= hdr->len) return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
            build_c_path(p1, cpath, sizeof(cpath));
            build_c_path(p1 + l1 + 1, dst_c, sizeof(dst_c));
            if (!MoveFileA(cpath, dst_c)) {
                DWORD e = GetLastError();
                if (e == ERROR_ALREADY_EXISTS || e == ERROR_FILE_EXISTS) {
                    DWORD da = GetFileAttributesA(dst_c);
                    if (da != 0xFFFFFFFFu && !(da & FILE_ATTRIBUTE_DIRECTORY)) {
                        DeleteFileA(dst_c);
                        if (MoveFileA(cpath, dst_c))
                            return send_status(s, hdr->op, hdr->seq, BERR_OK);
                        e = GetLastError();
                    }
                }
                return send_status(s, hdr->op, hdr->seq, winerr_to_berr(e));
            }
            return send_status(s, hdr->op, hdr->seq, BERR_OK);
        }

        case BOP_UTIMENS: {
            const bridge_utimens_req_t *req = (const bridge_utimens_req_t *)in;
            HANDLE h;
            FILETIME fta, ftm;
            if (hdr->len <= sizeof(*req)) return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
            build_c_path((const char *)(in + sizeof(*req)), cpath, sizeof(cpath));
            h = CreateFileA(cpath, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (h == INVALID_HANDLE_VALUE)
                return send_status(s, hdr->op, hdr->seq, winerr_to_berr(GetLastError()));
            if (req->atime_sec >= 0) unix_to_filetime(req->atime_sec, &fta);
            if (req->mtime_sec >= 0) unix_to_filetime(req->mtime_sec, &ftm);
            SetFileTime(h, NULL,
                        req->atime_sec >= 0 ? &fta : NULL,
                        req->mtime_sec >= 0 ? &ftm : NULL);
            CloseHandle(h);
            return send_status(s, hdr->op, hdr->seq, BERR_OK);
        }

        case BOP_CHMOD: {
            const bridge_chmod_req_t *req = (const bridge_chmod_req_t *)in;
            DWORD a;
            if (hdr->len <= sizeof(*req)) return send_status(s, hdr->op, hdr->seq, BERR_EINVAL);
            build_c_path((const char *)(in + sizeof(*req)), cpath, sizeof(cpath));
            a = GetFileAttributesA(cpath);
            if (a == 0xFFFFFFFFu)
                return send_status(s, hdr->op, hdr->seq, winerr_to_berr(GetLastError()));
            if (req->readonly) a |= FILE_ATTRIBUTE_READONLY;
            else a &= ~FILE_ATTRIBUTE_READONLY;
            SetFileAttributesA(cpath, a);
            return send_status(s, hdr->op, hdr->seq, BERR_OK);
        }

        case BOP_STATFS: {
            bridge_statfs_resp_t r;
            ULARGE_INTEGER avail, total, freeb;
            m_zero(&r, sizeof(r));
            avail.QuadPart = 0; total.QuadPart = 0; freeb.QuadPart = 0;
            if (GetDiskFreeSpaceExA("C:\\", &avail, &total, &freeb)) {
                r.status = BERR_OK;
                r.bsize  = 4096u;
                r.blocks = total.QuadPart >> 12;
                r.bfree  = freeb.QuadPart >> 12;
                r.bavail = avail.QuadPart >> 12;
            } else {
                DWORD spc = 8, bps = 512, fc = 0, tc = 0;
                if (GetDiskFreeSpaceA("C:\\", &spc, &bps, &fc, &tc)) {
                    r.status = BERR_OK;
                    r.bsize  = spc * bps;
                    r.blocks = tc;
                    r.bfree  = fc;
                    r.bavail = fc;
                } else {
                    r.status = winerr_to_berr(GetLastError());
                }
            }
            return send_reply(s, hdr->op, hdr->seq, &r, sizeof(r));
        }

        case BOP_LAUNCH_PORTAL: {
            /* Payload: app\0arg\0 -> launch C:\TOOLS\PORTAL98.EXE <app> "<arg>" */
            const char *app = (hdr->len > 0) ? (const char *)in : "browser";
            size_t alen = s_len(app);
            const char *arg = (alen + 1 < hdr->len) ? (app + alen + 1) : "";
            char cmd[1024];
            STARTUPINFOA si;
            PROCESS_INFORMATION pi;
            m_zero(&si, sizeof(si));
            m_zero(&pi, sizeof(pi));
            si.cb = sizeof(si);
            if (alen + (arg[0] ? s_len(arg) + 3u : 0u) + 30u >= sizeof(cmd))
                return send_status(s, hdr->op, hdr->seq, BERR_ENAMETOOLONG);
            s_copy(cmd, "C:\\TOOLS\\PORTAL98.EXE \"", sizeof(cmd));
            s_cat(cmd, app, sizeof(cmd));
            s_cat(cmd, "\"", sizeof(cmd));
            if (arg[0]) {
                s_cat(cmd, " \"", sizeof(cmd));
                s_cat(cmd, arg, sizeof(cmd));
                s_cat(cmd, "\"", sizeof(cmd));
            }
            if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, "C:\\TOOLS", &si, &pi)) {
                return send_status(s, hdr->op, hdr->seq, winerr_to_berr(GetLastError()));
            }
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return send_status(s, hdr->op, hdr->seq, BERR_OK);
        }

        case BOP_SHELL_EXEC:
            return handle_shell_exec_rpc(s, hdr, in);

        case BOP_SH_NOTIFY: {
            const char *rel = (hdr->len > 0) ? (const char *)in : "";
            if (rel[0]) {
                build_c_path(rel, cpath, sizeof(cpath));
                SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATH, cpath, NULL);
            } else {
                SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATH, "C:\\WINDOWS\\Desktop", NULL);
                SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATH, "C:\\WINDOWS\\Start Menu\\Programs", NULL);
                SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
            }
            return send_status(s, hdr->op, hdr->seq, BERR_OK);
        }

        case BOP_QUERY_ASSOC:
            return handle_query_assoc_rpc(s, hdr, in);

        case BOP_REG_ASSOC:
            return handle_reg_assoc_rpc(s, hdr, in);

        default:
            return send_status(s, hdr->op, hdr->seq, BERR_ENOSYS);
    }
}

/* =========================================================================
 * Idempotent Win98 Registry Setup (HKLM\...\Run + #22 URL/File Handlers)
 * ========================================================================= */
static void reg_set_sz(HKEY root, const char *subkey, const char *val_name, const char *data) {
    HKEY hk = NULL;
    if (RegCreateKeyExA(root, subkey, 0, NULL, 0, KEY_SET_VALUE, NULL, &hk, NULL) == ERROR_SUCCESS) {
        RegSetValueExA(hk, val_name, 0, REG_SZ, (const BYTE *)data, (DWORD)(s_len(data) + 1u));
        RegCloseKey(hk);
    }
}

static void reg_set_bin(HKEY root, const char *subkey, const char *val_name, const BYTE *data, DWORD len) {
    HKEY hk = NULL;
    if (RegCreateKeyExA(root, subkey, 0, NULL, 0, KEY_SET_VALUE, NULL, &hk, NULL) == ERROR_SUCCESS) {
        RegSetValueExA(hk, val_name, 0, REG_BINARY, data, len);
        RegCloseKey(hk);
    }
}

/* Tri-state registry string reader:
 *   1  = read non-empty string (expands REG_EXPAND_SZ cleanly)
 *   0  = key/value missing or empty string
 *  -1  = value exists and is >= cap bytes (ERROR_MORE_DATA — NEVER treat as empty!) */
static int reg_get_sz(HKEY root, const char *subkey, const char *val_name, char *out, DWORD cap) {
    HKEY hk = NULL;
    DWORD ty = 0, sz;
    LONG rc;
    if (!out || cap < 2) return 0;
    out[0] = '\0';
    if (RegOpenKeyExA(root, subkey, 0, KEY_READ, &hk) != ERROR_SUCCESS) return 0;
    sz = cap - 1u;
    rc = RegQueryValueExA(hk, val_name, NULL, &ty, (LPBYTE)out, &sz);
    RegCloseKey(hk);
    if (rc == ERROR_MORE_DATA && (ty == REG_SZ || ty == REG_EXPAND_SZ)) {
        out[0] = '\0';
        return -1;
    }
    if (rc == ERROR_SUCCESS && (ty == REG_SZ || ty == REG_EXPAND_SZ) && sz > 0) {
        if (sz >= cap) sz = cap - 1u;
        out[sz] = '\0';
        if (ty == REG_EXPAND_SZ && out[0] && s_icontains(out, "%")) {
            static char exp_buf[768];
            DWORD elen = ExpandEnvironmentStringsA(out, exp_buf, sizeof(exp_buf));
            if (elen > 0 && elen < sizeof(exp_buf)) {
                s_copy(out, exp_buf, cap);
            }
        }
        return out[0] != '\0' ? 1 : 0;
    }
    out[0] = '\0';
    return 0;
}

static void reg_set_sz_if_empty(HKEY root, const char *subkey, const char *val_name, const char *data) {
    char cur[256];
    if (reg_get_sz(root, subkey, val_name, cur, sizeof(cur)) == 0) {
        reg_set_sz(root, subkey, val_name, data);
    }
}

static int resolve_shell_cmd_under(const char *base_key, char *cmd_out, size_t cmd_cap) {
    static char k[384], verb_list[256], verb[128];
    s_copy(k, base_key, sizeof(k));
    s_cat(k, "\\shell", sizeof(k));
    if (reg_get_sz(HKEY_CLASSES_ROOT, k, "", verb_list, sizeof(verb_list)) > 0 && verb_list[0]) {
        /* Handle single or comma-separated default verbs (e.g., Winamp "Play" or "play,open") */
        const char *p = verb_list;
        while (*p) {
            size_t o = 0;
            while (*p == ' ' || *p == '\t' || *p == ',') p++;
            while (*p && *p != ',' && o + 1 < sizeof(verb)) verb[o++] = *p++;
            while (o > 0 && (verb[o - 1] == ' ' || verb[o - 1] == '\t')) o--;
            verb[o] = '\0';
            if (verb[0] && !s_icontains(verb, "\\")) {
                s_copy(k, base_key, sizeof(k));
                s_cat(k, "\\shell\\", sizeof(k));
                s_cat(k, verb, sizeof(k));
                s_cat(k, "\\command", sizeof(k));
                if (reg_get_sz(HKEY_CLASSES_ROOT, k, "", cmd_out, (DWORD)cmd_cap) > 0)
                    return 1;
            }
        }
    }
    s_copy(k, base_key, sizeof(k));
    s_cat(k, "\\shell\\open\\command", sizeof(k));
    if (reg_get_sz(HKEY_CLASSES_ROOT, k, "", cmd_out, (DWORD)cmd_cap) > 0)
        return 1;
    /* Fallback: iterate verbs under <base_key>\shell skipping print/printto/find */
    s_copy(k, base_key, sizeof(k));
    s_cat(k, "\\shell", sizeof(k));
    {
        HKEY hSh = NULL;
        if (RegOpenKeyExA(HKEY_CLASSES_ROOT, k, 0, KEY_READ, &hSh) == ERROR_SUCCESS) {
            DWORD idx = 0;
            for (;;) {
                DWORD vlen = sizeof(verb);
                LONG rc = RegEnumKeyExA(hSh, idx++, verb, &vlen, NULL, NULL, NULL, NULL);
                if (rc == ERROR_NO_MORE_ITEMS) break;
                if (rc == ERROR_MORE_DATA) continue;
                if (rc != ERROR_SUCCESS) break;
                verb[vlen < sizeof(verb) ? vlen : sizeof(verb) - 1u] = '\0';
                if (s_ieq(verb, "print") || s_ieq(verb, "printto") || s_ieq(verb, "find"))
                    continue;
                s_copy(k, base_key, sizeof(k));
                s_cat(k, "\\shell\\", sizeof(k));
                s_cat(k, verb, sizeof(k));
                s_cat(k, "\\command", sizeof(k));
                if (reg_get_sz(HKEY_CLASSES_ROOT, k, "", cmd_out, (DWORD)cmd_cap) > 0) {
                    RegCloseKey(hSh);
                    return 1;
                }
            }
            RegCloseKey(hSh);
        }
    }
    return 0;
}

static int resolve_hkcr_assoc(const char *key, char *progid_out, size_t pid_cap,
                              char *cmd_out, size_t cmd_cap) {
    static char pid[256], curver[256], cvk[300];
    if (progid_out && pid_cap) progid_out[0] = '\0';
    if (cmd_out && cmd_cap) cmd_out[0] = '\0';
    pid[0] = '\0';

    /* 1) Extension -> ProgID (-> optional CurVer) -> <ProgID>\shell\<verb>\command */
    if (key[0] == '.') {
        if (reg_get_sz(HKEY_CLASSES_ROOT, key, "", pid, sizeof(pid)) > 0) {
            if (progid_out) s_copy(progid_out, pid, pid_cap);
            if (resolve_shell_cmd_under(pid, cmd_out, cmd_cap))
                return 1;
            /* Follow COM/Office <ProgID>\CurVer indirection once */
            s_copy(cvk, pid, sizeof(cvk));
            s_cat(cvk, "\\CurVer", sizeof(cvk));
            if (reg_get_sz(HKEY_CLASSES_ROOT, cvk, "", curver, sizeof(curver)) > 0 &&
                !s_icontains(curver, "\\")) {
                if (progid_out) s_copy(progid_out, curver, pid_cap);
                if (resolve_shell_cmd_under(curver, cmd_out, cmd_cap))
                    return 1;
            }
        }
        /* Direct .ext\shell\<verb>\command fallback */
        if (resolve_shell_cmd_under(key, cmd_out, cmd_cap)) {
            if (progid_out && !progid_out[0]) s_copy(progid_out, key, pid_cap);
            return 1;
        }
        return 0;
    }

    /* 2) URL scheme: MUST carry "URL Protocol" value so arbitrary ProgIDs (exefile:) never match! */
    {
        HKEY hk = NULL;
        int is_proto = 0;
        if (RegOpenKeyExA(HKEY_CLASSES_ROOT, key, 0, KEY_READ, &hk) == ERROR_SUCCESS) {
            if (RegQueryValueExA(hk, "URL Protocol", NULL, NULL, NULL, NULL) == ERROR_SUCCESS)
                is_proto = 1;
            RegCloseKey(hk);
        }
        if (!is_proto) return 0;
    }
    if (resolve_shell_cmd_under(key, cmd_out, cmd_cap)) {
        if (progid_out && !progid_out[0]) s_copy(progid_out, key, pid_cap);
        return 1;
    }
    return 0;
}

static int reg_del_tree_simple(HKEY root, const char *subkey, int depth) {
    HKEY hk = NULL;
    if (depth > 16) return 0;
    if (RegOpenKeyExA(root, subkey, 0, KEY_ALL_ACCESS, &hk) == ERROR_SUCCESS) {
        char child[256];
        DWORD idx = 0;
        for (;;) {
            DWORD clen = sizeof(child);
            LONG rc = RegEnumKeyExA(hk, idx, child, &clen, NULL, NULL, NULL, NULL);
            if (rc == ERROR_NO_MORE_ITEMS) break;
            if (rc == ERROR_MORE_DATA) { idx++; continue; }
            if (rc != ERROR_SUCCESS) break;
            child[clen < sizeof(child) ? clen : sizeof(child) - 1u] = '\0';
            if (!reg_del_tree_simple(hk, child, depth + 1)) {
                idx++; /* Avoid infinite loop if a child cannot be deleted */
            }
        }
        RegCloseKey(hk);
    }
    return RegDeleteKeyA(root, subkey) == ERROR_SUCCESS;
}

static void seed_progid_once(const char *progid, const char *desc, const char *ico, const char *cmd) {
    char k[160];
    reg_set_sz_if_empty(HKEY_CLASSES_ROOT, progid, "", desc);
    s_copy(k, progid, sizeof(k)); s_cat(k, "\\DefaultIcon", sizeof(k));
    reg_set_sz_if_empty(HKEY_CLASSES_ROOT, k, "", ico);
    s_copy(k, progid, sizeof(k)); s_cat(k, "\\shell", sizeof(k));
    reg_set_sz_if_empty(HKEY_CLASSES_ROOT, k, "", "open");
    s_copy(k, progid, sizeof(k)); s_cat(k, "\\shell\\open\\command", sizeof(k));
    reg_set_sz_if_empty(HKEY_CLASSES_ROOT, k, "", cmd);
}

static void seed_ext_if_unassigned(const char *ext, const char *progid) {
    char cur[256];
    int rc = reg_get_sz(HKEY_CLASSES_ROOT, ext, "", cur, sizeof(cur));
    /* Seed if unassigned OR migrate once from legacy single-bucket "Portal98File";
     * NEVER clobber user changes (or oversized rc == -1 values)! */
    if (rc == 0 || (rc > 0 && s_ieq(cur, "Portal98File"))) {
        reg_set_sz(HKEY_CLASSES_ROOT, ext, "", progid);
    }
}

static void seed_url_scheme_if_default(const char *scheme, const char *desc, const char *cmd) {
    char kcmd[96], ksh[96], kdde[96];
    s_copy(ksh, scheme, sizeof(ksh)); s_cat(ksh, "\\shell", sizeof(ksh));
    s_copy(kcmd, scheme, sizeof(kcmd)); s_cat(kcmd, "\\shell\\open\\command", sizeof(kcmd));
    s_copy(kdde, scheme, sizeof(kdde)); s_cat(kdde, "\\shell\\open\\ddeexec", sizeof(kdde));

    reg_set_sz_if_empty(HKEY_CLASSES_ROOT, scheme, "", desc);
    reg_set_sz(HKEY_CLASSES_ROOT, scheme, "URL Protocol", "");
    g_assoc_progid[0] = '\0';
    g_assoc_cmd[0] = '\0';
    if (!resolve_hkcr_assoc(scheme, g_assoc_progid, sizeof(g_assoc_progid),
                            g_assoc_cmd, sizeof(g_assoc_cmd)) ||
        s_icontains(g_assoc_cmd, "iexplore.exe")) {
        reg_set_sz(HKEY_CLASSES_ROOT, ksh, "", "open");
        reg_set_sz(HKEY_CLASSES_ROOT, kcmd, "", cmd);
        reg_del_tree_simple(HKEY_CLASSES_ROOT, kdde, 0);
    }
}

static void ensure_registry_setup(void) {
    static const struct { const char *ext; const char *progid; } modern_exts[] = {
        { ".pdf",  "Portal98.PDF"   },
        { ".mp4",  "Portal98.Video" },
        { ".mkv",  "Portal98.Video" },
        { ".webm", "Portal98.Video" },
        { ".flac", "Portal98.Audio" },
        { ".ogg",  "Portal98.Audio" },
        { ".opus", "Portal98.Audio" },
        { ".webp", "Portal98.Image" },
        { ".svg",  "Portal98.Image" },
        { ".deb",  "Portal98.Deb"   },
        { ".iso",  "Portal98.ISO"   }
    };
    const char *open_cmd = "\"C:\\TOOLS\\PORTALOP.EXE\" \"%1\"";
    const char *def_ico  = "C:\\TOOLS\\ICONS\\browser_desk.ico,0";
    const char *deb_ico  = "C:\\TOOLS\\ICONS\\debpkg.ico,0";
    const char *iso_ico  = "C:\\TOOLS\\ICONS\\isodisc.ico,0";
    size_t i;

    /* 1) Auto-start win98bridge.exe early via RunServices (pre-Explorer so L:\ &
     *    win98-fuse are live BEFORE desktop appears!) + Run fallback, and tray98 via Run */
    reg_set_sz(HKEY_LOCAL_MACHINE,
               "Software\\Microsoft\\Windows\\CurrentVersion\\RunServices",
               "Win98Bridge",
               "C:\\TOOLS\\WIN98BRG.EXE");
    reg_set_sz(HKEY_LOCAL_MACHINE,
               "Software\\Microsoft\\Windows\\CurrentVersion\\Run",
               "Win98Bridge",
               "C:\\TOOLS\\WIN98BRG.EXE");
    reg_set_sz(HKEY_LOCAL_MACHINE,
               "Software\\Microsoft\\Windows\\CurrentVersion\\Run",
               "Win98Tray",
               "C:\\TOOLS\\TRAY98.EXE");
    /* Launch tray98.exe right away only if Explorer's taskbar already exists
     * (when started pre-Explorer via RunServices, HKLM\...\Run launches tray98 once desktop is up). */
    if (FindWindowA("Shell_TrayWnd", NULL) != NULL &&
        GetFileAttributesA("C:\\TOOLS\\TRAY98.EXE") != 0xFFFFFFFFu) {
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        m_zero(&si, sizeof(si));
        m_zero(&pi, sizeof(pi));
        si.cb = sizeof(si);
        if (CreateProcessA("C:\\TOOLS\\TRAY98.EXE", NULL, NULL, NULL, FALSE, 0, NULL, "C:\\TOOLS", &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }

    /* 2) #22: Seed http:// and https:// only if unassigned or stock IE (never clobber user choice!) */
    seed_url_scheme_if_default("http",  "URL:HyperText Transfer Protocol",          open_cmd);
    seed_url_scheme_if_default("https", "URL:HyperText Transfer Protocol (Secure)", open_cmd);

    /* 3) #22: Per-category ProgIDs so each media/document type can be edited independently
     *    in Win98's native Folder Options -> File Types without being clobbered on reboot! */
    seed_progid_once("Portal98.PDF",   "PDF Document (Linux Portal)",       def_ico, open_cmd);
    seed_progid_once("Portal98.Video", "Modern Video File (Linux Portal)",  def_ico, open_cmd);
    seed_progid_once("Portal98.Audio", "Modern Audio File (Linux Portal)",  def_ico, open_cmd);
    seed_progid_once("Portal98.Image", "Modern Image File (Linux Portal)",  def_ico, open_cmd);
    seed_progid_once("Portal98.Deb",   "Debian Linux Package",              deb_ico, open_cmd);
    {
        /* Upgrade legacy Portal98.Deb icon once from browser_desk.ico -> debpkg.ico without clobbering user picks */
        char cur_ico[256];
        if (reg_get_sz(HKEY_CLASSES_ROOT, "Portal98.Deb\\DefaultIcon", "", cur_ico, sizeof(cur_ico)) > 0 &&
            s_ieq(cur_ico, def_ico)) {
            reg_set_sz(HKEY_CLASSES_ROOT, "Portal98.Deb\\DefaultIcon", "", deb_ico);
        }
    }
    /* #71: Explorer double-click & right-click "Mount to Virtual CD (D:)" for .iso disc images */
    reg_set_sz_if_empty(HKEY_CLASSES_ROOT, "Portal98.ISO", "", "CD/DVD Disc Image");
    reg_set_sz_if_empty(HKEY_CLASSES_ROOT, "Portal98.ISO\\DefaultIcon", "", iso_ico);
    reg_set_sz_if_empty(HKEY_CLASSES_ROOT, "Portal98.ISO\\shell", "", "Mount");
    reg_set_sz_if_empty(HKEY_CLASSES_ROOT, "Portal98.ISO\\shell\\Mount", "", "Mount to Virtual CD (D:)");
    reg_set_sz_if_empty(HKEY_CLASSES_ROOT, "Portal98.ISO\\shell\\Mount\\command", "", open_cmd);
    seed_progid_once("Portal98File",   "Linux Portal Document/Media",       def_ico, open_cmd);

    for (i = 0; i < sizeof(modern_exts) / sizeof(modern_exts[0]); i++) {
        seed_ext_if_unassigned(modern_exts[i].ext, modern_exts[i].progid);
    }
}

/* =========================================================================
 * Main Daemon Loop (RegisterServiceProcess + L:\ Auto-Mount + TCP Client)
 * ========================================================================= */
static void register_service_process(void) {
    typedef DWORD (WINAPI *pfn_rsp_t)(DWORD, DWORD);
    HMODULE hk = GetModuleHandleA("KERNEL32.DLL");
    if (hk) {
        pfn_rsp_t fn = (pfn_rsp_t)GetProcAddress(hk, "RegisterServiceProcess");
        if (fn) fn(0, 1);
    }
}

void __stdcall WinMainCRTStartup(void) {
    WSADATA wsa;
    HANDLE hMutex;
    uint32_t i;
    int try_mount = 0;

    hMutex = CreateMutexA(NULL, FALSE, "Win98BridgeDaemonSingleInstance");
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(hMutex);
        ExitProcess(0);
    }

    register_service_process();
    for (i = 0; i < BRIDGE_MAX_HANDLES; i++)
        g_handles[i] = INVALID_HANDLE_VALUE;

    /* Mount L:\ -> \\VIOFS\LINUX IMMEDIATELY at startup (before registry setup / Explorer!) */
    for (try_mount = 0; try_mount < 10; try_mount++) {
        if (ensure_l_drive_mounted()) break;
        Sleep(100);
    }

    ensure_registry_setup();

    WSAStartup(MAKEWORD(2, 2), &wsa);

    for (;;) {
        SOCKET s;
        struct sockaddr_in sa;
        int opt = 1;

        if (!g_l_mounted) ensure_l_drive_mounted();

        s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) { Sleep(250); continue; }
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&opt, sizeof(opt));

        m_zero(&sa, sizeof(sa));
        sa.sin_family      = AF_INET;
        sa.sin_port        = htons(BRIDGE_DEFAULT_PORT);
        sa.sin_addr.s_addr = inet_addr("10.0.2.2");

        if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
            closesocket(s);
            Sleep(250);
            continue;
        }

        /* Connected! Serve RPCs until disconnect */
        for (;;) {
            bridge_hdr_t hdr;
            if (!recv_all(s, &hdr, sizeof(hdr))) break;
            if (hdr.magic != BRIDGE_MAGIC || hdr.len > BRIDGE_MAX_PAYLOAD) break;
            if (hdr.len > 0 && !recv_all(s, g_inbuf, hdr.len)) break;
            g_inbuf[hdr.len] = 0;
            if (!handle_rpc(s, &hdr, g_inbuf)) break;
        }

        closesocket(s);
        close_all_handles();
        Sleep(500);
    }
}
