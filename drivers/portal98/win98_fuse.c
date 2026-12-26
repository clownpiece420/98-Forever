/*
 * win98_fuse.c - Host Linux FUSE3 Daemon (/mnt/win98/C) & Win98 Guest Broker
 *
 * Listens on 127.0.0.1:9899 for the outbound Win98SE win98bridge.exe agent,
 * mounts Win98's live C:\ filesystem (via Win98 VFAT/VCACHE — 100% cache-coherent,
 * zero dual-mount FAT32 corruption!) at /mnt/win98/C using libfuse3, and exposes
 * a Unix control socket (/run/win98-appliance/win98-bridge.sock) so portal-open,
 * portal-hostd, and portal-appsync can trigger guest launches & Explorer refreshes.
 *
 * Features:
 *   - Full CP1252 <-> UTF-8 bidirectional filename translation
 *   - FAT32-safe write sanitization for non-CP1252 / illegal characters (: * ? < > |)
 *   - Optional read-only guard on C:\WINDOWS\SYSTEM (--protect-system)
 *   - Clean disconnected behavior (empty root while Win98 is booting; zero hangs)
 *   - Fast 400 ms stat cache invalidated immediately on any write/rename/delete
 *
 * Build on Debian 13:
 *   gcc -O2 -Wall -Wextra -o win98-fuse win98_fuse.c $(pkg-config --cflags --libs fuse3) -lpthread
 */
#define _GNU_SOURCE
#define FUSE_USE_VERSION 31

#include <fuse3/fuse.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "bridge_proto.h"

/* =========================================================================
 * CP1252 <-> UTF-8 Bidirectional Filename Translation & FAT32 Sanitization
 * ========================================================================= */
static const uint16_t k_cp1252_80_9f[32] = {
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
    0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178
};

static void cp1252_to_utf8(const char *src, size_t slen, char *dst, size_t cap) {
    size_t i, o = 0;
    for (i = 0; i < slen; i++) {
        uint8_t b = (uint8_t)src[i];
        uint32_t cp = (b >= 0x80 && b <= 0x9F) ? k_cp1252_80_9f[b - 0x80] : (uint32_t)b;
        if (cp < 0x80) {
            if (o + 1 >= cap) break;
            dst[o++] = (char)cp;
        } else if (cp < 0x800) {
            if (o + 2 >= cap) break;
            dst[o++] = (char)(0xC0 | (cp >> 6));
            dst[o++] = (char)(0x80 | (cp & 0x3F));
        } else {
            if (o + 3 >= cap) break;
            dst[o++] = (char)(0xE0 | (cp >> 12));
            dst[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            dst[o++] = (char)(0x80 | (cp & 0x3F));
        }
    }
    if (cap) dst[o] = '\0';
}

static uint8_t unicode_to_cp1252(uint32_t cp) {
    if (cp < 0x80) return (uint8_t)cp;
    if (cp >= 0xA0 && cp <= 0xFF) return (uint8_t)cp;
    for (int i = 0; i < 32; i++) {
        if (k_cp1252_80_9f[i] == cp) return (uint8_t)(0x80 + i);
    }
    return 0;
}

/* Convert general UTF-8 string (e.g. Win98 path/URL/args for SHELL_EXEC) -> Win98 CP1252
 * preserving slashes, quotes, spaces, and punctuation cleanly. */
static void utf8_str_to_cp1252(const char *src, char *out, size_t cap) {
    const uint8_t *p = (const uint8_t *)src;
    size_t o = 0;
    if (!cap) return;
    while (p && *p && o + 1 < cap) {
        uint32_t cp = 0;
        if (*p < 0x80) {
            cp = *p++;
        } else if ((*p & 0xE0) == 0xC0 && p[1]) {
            cp = ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F);
            p += 2;
        } else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) {
            cp = ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            p += 3;
        } else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
            cp = ((uint32_t)(p[0] & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) |
                 ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
            p += 4;
        } else {
            p++;
            cp = '?';
        }
        uint8_t c = unicode_to_cp1252(cp);
        out[o++] = (char)(c ? c : '?');
    }
    out[o] = '\0';
}

/* Convert Linux FUSE UTF-8 path ("/WINDOWS/Desktop/foo.txt") -> Win98 CP1252 relative path.
 * When sanitize_new != 0, illegal FAT32 characters (: * ? " < > |) or non-CP1252 Unicode
 * are sanitized cleanly to '_' so Linux saves onto C:\ never fail. */
static void utf8_path_to_win98(const char *fuse_path, char *out, size_t cap, int sanitize_new) {
    const uint8_t *p = (const uint8_t *)fuse_path;
    size_t o = 0;
    while (*p == '/') p++;
    while (*p && o + 2 < cap) {
        uint32_t cp = 0;
        if (*p < 0x80) {
            cp = *p++;
        } else if ((*p & 0xE0) == 0xC0 && p[1]) {
            cp = ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F);
            p += 2;
        } else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) {
            cp = ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            p += 3;
        } else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
            cp = ((uint32_t)(p[0] & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) |
                 ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
            p += 4;
        } else {
            p++;
            cp = '_';
        }

        if (cp == '/') {
            /* Trim trailing space/dot on component before backslash if sanitizing */
            if (sanitize_new) {
                while (o > 0 && (out[o - 1] == ' ' || out[o - 1] == '.') && out[o - 1] != '\\')
                    o--;
            }
            out[o++] = '\\';
            continue;
        }

        uint8_t c = unicode_to_cp1252(cp);
        if (c == 0) {
            c = '_';
        } else if (sanitize_new && (c < 0x20 || c == '<' || c == '>' || c == ':' ||
                                    c == '"' || c == '|' || c == '?' || c == '*')) {
            c = '_';
        }
        out[o++] = (char)c;
    }
    if (sanitize_new) {
        while (o > 0 && (out[o - 1] == ' ' || out[o - 1] == '.') && out[o - 1] != '\\')
            o--;
    }
    out[o] = '\0';
}

/* =========================================================================
 * Global Bridge Connection State & Read-Only Guard
 * ========================================================================= */
static pthread_mutex_t g_rpc_mu = PTHREAD_MUTEX_INITIALIZER;
static int      g_guest_fd = -1;
static uint32_t g_seq = 1;
static int      g_protect_system = 0;
static volatile sig_atomic_t g_stop = 0;
static uid_t    g_uid = 1000;
static gid_t    g_gid = 1000;
static int      g_port = BRIDGE_DEFAULT_PORT;
static char     g_ctrl_sock_path[256] = BRIDGE_CTRL_SOCK;

/* Tiny 400 ms stat cache to make GTK/Qt file dialogs snappy */
#define STAT_CACHE_SIZE 128
typedef struct {
    char     path[512];
    struct stat st;
    int      err;
    uint64_t ts_ms;
} stat_cache_ent_t;
static stat_cache_ent_t g_scache[STAT_CACHE_SIZE];
static pthread_mutex_t  g_scache_mu = PTHREAD_MUTEX_INITIALIZER;

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static void scache_invalidate_all(void) {
    pthread_mutex_lock(&g_scache_mu);
    memset(g_scache, 0, sizeof(g_scache));
    pthread_mutex_unlock(&g_scache_mu);
}

static int scache_lookup(const char *path, struct stat *st_out, int *err_out) {
    uint64_t t = now_ms();
    pthread_mutex_lock(&g_scache_mu);
    for (int i = 0; i < STAT_CACHE_SIZE; i++) {
        if (g_scache[i].ts_ms && (t - g_scache[i].ts_ms) < 400 &&
            strcmp(g_scache[i].path, path) == 0) {
            *st_out = g_scache[i].st;
            *err_out = g_scache[i].err;
            pthread_mutex_unlock(&g_scache_mu);
            return 1;
        }
    }
    pthread_mutex_unlock(&g_scache_mu);
    return 0;
}

static void scache_put(const char *path, const struct stat *st, int err) {
    uint64_t t = now_ms();
    int slot = 0;
    uint64_t oldest = UINT64_MAX;
    pthread_mutex_lock(&g_scache_mu);
    for (int i = 0; i < STAT_CACHE_SIZE; i++) {
        if (strcmp(g_scache[i].path, path) == 0) { slot = i; break; }
        if (g_scache[i].ts_ms < oldest) { oldest = g_scache[i].ts_ms; slot = i; }
    }
    snprintf(g_scache[slot].path, sizeof(g_scache[slot].path), "%s", path);
    g_scache[slot].st = *st;
    g_scache[slot].err = err;
    g_scache[slot].ts_ms = t;
    pthread_mutex_unlock(&g_scache_mu);
}

static int is_protected_system_path(const char *fuse_path) {
    if (!g_protect_system) return 0;
    if (strncasecmp(fuse_path, "/WINDOWS/SYSTEM", 15) == 0 &&
        (fuse_path[15] == '\0' || fuse_path[15] == '/'))
        return 1;
    if (strncasecmp(fuse_path, "/WINDOWS/SYSTEM32", 17) == 0 &&
        (fuse_path[17] == '\0' || fuse_path[17] == '/'))
        return 1;
    return 0;
}

static int read_exact(int fd, void *buf, size_t n) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < n) {
        ssize_t r = recv(fd, p + got, n - got, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

static int write_exact(int fd, const void *buf, size_t n) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < n) {
        ssize_t r = send(fd, p + sent, n - sent, MSG_NOSIGNAL);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        sent += (size_t)r;
    }
    return 0;
}

/* Serialized synchronous RPC call to guest win98bridge.exe.
 * Returns 0 on transport success (with reply payload length in *out_len),
 * or -ENOTCONN / -EIO on transport failure. */
static int bridge_rpc(uint16_t op, const void *req, uint32_t req_len,
                      void *resp, uint32_t resp_cap, uint32_t *out_len) {
    bridge_hdr_t hdr, rhdr;
    int rc = 0;

    pthread_mutex_lock(&g_rpc_mu);
    if (g_guest_fd < 0) {
        pthread_mutex_unlock(&g_rpc_mu);
        return -ENOTCONN;
    }

    hdr.magic = BRIDGE_MAGIC;
    hdr.op    = op;
    hdr.flags = 0;
    hdr.seq   = g_seq++;
    hdr.len   = req_len;

    if (write_exact(g_guest_fd, &hdr, sizeof(hdr)) < 0 ||
        (req_len > 0 && write_exact(g_guest_fd, req, req_len) < 0) ||
        read_exact(g_guest_fd, &rhdr, sizeof(rhdr)) < 0 ||
        rhdr.magic != BRIDGE_MAGIC || rhdr.seq != hdr.seq ||
        rhdr.op != hdr.op || rhdr.len > resp_cap) {
        close(g_guest_fd);
        g_guest_fd = -1;
        scache_invalidate_all();
        rc = -EIO;
    } else if (rhdr.len > 0 && read_exact(g_guest_fd, resp, rhdr.len) < 0) {
        close(g_guest_fd);
        g_guest_fd = -1;
        scache_invalidate_all();
        rc = -EIO;
    } else if (out_len) {
        *out_len = rhdr.len;
    }
    pthread_mutex_unlock(&g_rpc_mu);
    return rc;
}

/* =========================================================================
 * TCP Listener Thread (accepts outbound win98bridge.exe connection)
 * ========================================================================= */
static void *tcp_accept_thread(void *arg) {
    (void)arg;
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) { perror("win98-fuse: socket"); return NULL; }
    int opt = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family      = AF_INET;
    sa.sin_port        = htons((uint16_t)g_port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (bind(lfd, (struct sockaddr *)&sa, sizeof(sa)) < 0 || listen(lfd, 4) < 0) {
        perror("win98-fuse: bind/listen");
        close(lfd);
        return NULL;
    }
    fprintf(stderr, "[win98-fuse] Listening on 127.0.0.1:%d for Win98 win98bridge.exe\n", g_port);

    while (!g_stop) {
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            usleep(100000);
            continue;
        }
        int nodelay = 1;
        setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        struct timeval tv = { .tv_sec = 8, .tv_usec = 0 };
        setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

        pthread_mutex_lock(&g_rpc_mu);
        if (g_guest_fd >= 0) close(g_guest_fd);
        g_guest_fd = cfd;
        pthread_mutex_unlock(&g_rpc_mu);
        scache_invalidate_all();
        fprintf(stderr, "[win98-fuse] Win98 win98bridge.exe connected (fd=%d)!\n", cfd);
    }
    close(lfd);
    return NULL;
}

/* =========================================================================
 * Unix Control Socket Thread (/run/win98-appliance/win98-bridge.sock)
 * ========================================================================= */
static void send_all_unix(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t w = send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            break;
        }
        sent += (size_t)w;
    }
}

static ssize_t recv_line_unix(int fd, char *buf, size_t cap) {
    size_t got = 0;
    while (got + 1 < cap) {
        ssize_t r = recv(fd, buf + got, cap - 1 - got, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            return (got > 0) ? (ssize_t)got : -1;
        }
        if (r == 0) break;
        got += (size_t)r;
        if (memchr(buf, '\n', got) != NULL) break;
    }
    buf[got] = '\0';
    return (ssize_t)got;
}

static void handle_ctrl_client(int cfd) {
    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    char line[2048];
    ssize_t n = recv_line_unix(cfd, line, sizeof(line));
    if (n <= 0) return;
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';

    char reply[2560];
    if (strcmp(line, "PING") == 0) {
        bridge_ping_resp_t pr;
        uint32_t rlen = 0;
        memset(&pr, 0, sizeof(pr));
        int rc = bridge_rpc(BOP_PING, NULL, 0, &pr, sizeof(pr), &rlen);
        if (rc == 0 && rlen >= sizeof(pr) && pr.status == 0) {
            snprintf(reply, sizeof(reply), "OK connected=1 l_mounted=%u viofs=%u drives=0x%x\n",
                     pr.l_mounted, pr.viofs_loaded, pr.drives_mask);
        } else {
            snprintf(reply, sizeof(reply), "OK connected=0 l_mounted=0\n");
        }
    } else if (strncmp(line, "LAUNCH_PORTAL ", 14) == 0) {
        char *app = line + 14;
        char *tab = strchr(app, '\t');
        char *arg = "";
        if (tab) { *tab = '\0'; arg = tab + 1; }
        uint8_t buf[992];
        size_t l1 = strlen(app), l2 = strlen(arg);
        if (l1 + l2 + 2 > sizeof(buf)) {
            snprintf(reply, sizeof(reply), "ERR too_long\n");
        } else {
            memcpy(buf, app, l1 + 1);
            memcpy(buf + l1 + 1, arg, l2 + 1);
            bridge_status_resp_t sr;
            uint32_t rlen = 0;
            int rc = bridge_rpc(BOP_LAUNCH_PORTAL, buf, (uint32_t)(l1 + l2 + 2), &sr, sizeof(sr), &rlen);
            if (rc == 0 && rlen >= sizeof(sr) && sr.status == 0) snprintf(reply, sizeof(reply), "OK\n");
            else snprintf(reply, sizeof(reply), "ERR rc=%d st=%d\n", rc, rlen >= 4 ? sr.status : -1);
        }
    } else if (strncmp(line, "SHELL_EXEC ", 11) == 0) {
        char *tgt = line + 11;
        char *t1 = strchr(tgt, '\t');
        char *prm = "", *wd = "";
        if (t1) {
            *t1 = '\0'; prm = t1 + 1;
            char *t2 = strchr(prm, '\t');
            if (t2) { *t2 = '\0'; wd = t2 + 1; }
        }
        char wtgt[512], wprm[512], wwd[260];
        utf8_str_to_cp1252(tgt, wtgt, sizeof(wtgt));
        utf8_str_to_cp1252(prm, wprm, sizeof(wprm));
        utf8_str_to_cp1252(wd,  wwd,  sizeof(wwd));
        uint8_t buf[1536];
        size_t l1 = strlen(wtgt), l2 = strlen(wprm), l3 = strlen(wwd);
        if (l1 + l2 + l3 + 3 > sizeof(buf)) {
            snprintf(reply, sizeof(reply), "ERR too_long\n");
        } else {
            memcpy(buf, wtgt, l1 + 1);
            memcpy(buf + l1 + 1, wprm, l2 + 1);
            memcpy(buf + l1 + 1 + l2 + 1, wwd, l3 + 1);
            bridge_status_resp_t sr;
            uint32_t rlen = 0;
            int rc = bridge_rpc(BOP_SHELL_EXEC, buf, (uint32_t)(l1 + l2 + l3 + 3), &sr, sizeof(sr), &rlen);
            if (rc == 0 && rlen >= sizeof(sr) && sr.status == 0) snprintf(reply, sizeof(reply), "OK\n");
            else snprintf(reply, sizeof(reply), "ERR rc=%d st=%d\n", rc, rlen >= 4 ? sr.status : -1);
        }
    } else if (strncmp(line, "SH_NOTIFY", 9) == 0) {
        const char *path = (line[9] == ' ') ? (line + 10) : "";
        char wpath[512];
        utf8_path_to_win98(path, wpath, sizeof(wpath), 0);
        bridge_status_resp_t sr;
        uint32_t rlen = 0;
        int rc = bridge_rpc(BOP_SH_NOTIFY, wpath, (uint32_t)strlen(wpath) + 1, &sr, sizeof(sr), &rlen);
        if (rc == 0 && rlen >= sizeof(sr) && sr.status == 0) snprintf(reply, sizeof(reply), "OK\n");
        else snprintf(reply, sizeof(reply), "ERR rc=%d\n", rc);
    } else if (strcmp(line, "MOUNT_L") == 0) {
        bridge_status_resp_t sr;
        uint32_t rlen = 0;
        int rc = bridge_rpc(BOP_MOUNT_L, NULL, 0, &sr, sizeof(sr), &rlen);
        if (rc == 0 && rlen >= sizeof(sr) && sr.status == 0) snprintf(reply, sizeof(reply), "OK\n");
        else snprintf(reply, sizeof(reply), "ERR rc=%d st=%d\n", rc, rlen >= 4 ? sr.status : -1);
    } else if (strncmp(line, "QUERY_ASSOC ", 12) == 0) {
        const char *key = line + 12;
        uint8_t rbuf[1600];
        uint32_t rlen = 0;
        size_t klen = strlen(key);
        if (klen == 0 || klen > 63) {
            snprintf(reply, sizeof(reply), "ERR bad_key\n");
        } else {
            memset(rbuf, 0, sizeof(rbuf));
            int rc = bridge_rpc(BOP_QUERY_ASSOC, key, (uint32_t)(klen + 1), rbuf, sizeof(rbuf) - 1, &rlen);
            if (rc == 0 && rlen >= sizeof(bridge_status_resp_t)) {
                int32_t st = ((bridge_status_resp_t *)rbuf)->status;
                if (st == BERR_OK && rlen > sizeof(bridge_status_resp_t)) {
                    rbuf[rlen] = '\0';
                    const char *raw = (const char *)(rbuf + sizeof(bridge_status_resp_t));
                    char utf8_val[2400];
                    cp1252_to_utf8(raw, strlen(raw), utf8_val, sizeof(utf8_val));
                    snprintf(reply, sizeof(reply), "OK %s\n", utf8_val);
                } else if (st == BERR_ENOENT) {
                    snprintf(reply, sizeof(reply), "NONE\n");
                } else {
                    snprintf(reply, sizeof(reply), "ERR st=%d\n", st);
                }
            } else {
                snprintf(reply, sizeof(reply), "ERR rc=%d\n", rc);
            }
        }
    } else if (strncmp(line, "REG_ASSOC ", 10) == 0) {
        const char *payload = line + 10;
        size_t plen = strlen(payload);
        if (plen == 0 || plen > 1536) {
            snprintf(reply, sizeof(reply), "ERR bad_req\n");
        } else {
            char wpay[1540];
            utf8_str_to_cp1252(payload, wpay, sizeof(wpay));
            uint8_t *rbuf = malloc(BRIDGE_MAX_ASSOC_RESP + 1);
            if (!rbuf) {
                snprintf(reply, sizeof(reply), "ERR oom\n");
            } else {
                uint32_t rlen = 0;
                int rc = bridge_rpc(BOP_REG_ASSOC, wpay, (uint32_t)(strlen(wpay) + 1),
                                    rbuf, BRIDGE_MAX_ASSOC_RESP, &rlen);
                if (rc == 0 && rlen >= sizeof(bridge_status_resp_t)) {
                    int32_t st = ((bridge_status_resp_t *)rbuf)->status;
                    if (st == BERR_OK) {
                        rbuf[rlen] = '\0';
                        send_all_unix(cfd, "OK\n", 3);
                        if (rlen > sizeof(bridge_status_resp_t)) {
                            const char *body = (const char *)(rbuf + sizeof(bridge_status_resp_t));
                            size_t blen = strlen(body);
                            if (blen > 0) {
                                char *ubuf = malloc(blen * 3 + 4);
                                if (ubuf) {
                                    cp1252_to_utf8(body, blen, ubuf, blen * 3 + 4);
                                    send_all_unix(cfd, ubuf, strlen(ubuf));
                                    free(ubuf);
                                } else {
                                    send_all_unix(cfd, body, blen);
                                }
                            }
                        }
                        free(rbuf);
                        return;
                    } else {
                        snprintf(reply, sizeof(reply), "ERR st=%d\n", st);
                    }
                } else {
                    snprintf(reply, sizeof(reply), "ERR rc=%d\n", rc);
                }
                free(rbuf);
            }
        }
    } else {
        snprintf(reply, sizeof(reply), "ERR unknown_cmd\n");
    }
    send_all_unix(cfd, reply, strlen(reply));
}

static void *ctrl_sock_thread(void *arg) {
    (void)arg;
    unlink(g_ctrl_sock_path);
    int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (lfd < 0) return NULL;
    struct sockaddr_un su;
    memset(&su, 0, sizeof(su));
    su.sun_family = AF_UNIX;
    snprintf(su.sun_path, sizeof(su.sun_path), "%.107s", g_ctrl_sock_path);
    if (bind(lfd, (struct sockaddr *)&su, sizeof(su)) < 0 || listen(lfd, 8) < 0) {
        perror("win98-fuse: ctrl bind");
        close(lfd);
        return NULL;
    }
    chmod(g_ctrl_sock_path, 0660);
    while (!g_stop) {
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            usleep(100000);
            continue;
        }
        handle_ctrl_client(cfd);
        close(cfd);
    }
    close(lfd);
    unlink(g_ctrl_sock_path);
    return NULL;
}

/* =========================================================================
 * FUSE3 Filesystem Operations (/mnt/win98/C)
 * ========================================================================= */
static void fill_stat_from_win(struct stat *st, uint32_t win_attr, uint32_t sz_lo, uint32_t sz_hi,
                               int64_t mtime, int64_t atime, int64_t ctime, int ro_guard) {
    memset(st, 0, sizeof(*st));
    st->st_uid = g_uid;
    st->st_gid = g_gid;
    if (win_attr & 0x10u) { /* FILE_ATTRIBUTE_DIRECTORY */
        st->st_mode  = S_IFDIR | (ro_guard ? 0555 : 0755);
        st->st_nlink = 2;
        st->st_size  = 4096;
    } else {
        int ro = ro_guard || ((win_attr & 0x01u) != 0);
        st->st_mode  = S_IFREG | (ro ? 0444 : 0644);
        st->st_nlink = 1;
        st->st_size  = (off_t)(((uint64_t)sz_hi << 32) | (uint64_t)sz_lo);
        st->st_blocks = (st->st_size + 511) / 512;
    }
    st->st_mtime = mtime > 0 ? (time_t)mtime : (time_t)946684800;
    st->st_atime = atime > 0 ? (time_t)atime : st->st_mtime;
    st->st_ctime = ctime > 0 ? (time_t)ctime : st->st_mtime;
}

static int w98_getattr(const char *path, struct stat *stbuf, struct fuse_file_info *fi) {
    (void)fi;
    if (strcmp(path, "/") == 0) {
        memset(stbuf, 0, sizeof(*stbuf));
        stbuf->st_mode  = S_IFDIR | 0755;
        stbuf->st_nlink = 2;
        stbuf->st_uid   = g_uid;
        stbuf->st_gid   = g_gid;
        stbuf->st_size  = 4096;
        stbuf->st_mtime = stbuf->st_atime = stbuf->st_ctime = time(NULL);
        return 0;
    }

    int cached_err = 0;
    if (scache_lookup(path, stbuf, &cached_err)) return cached_err;

    char wpath[512];
    utf8_path_to_win98(path, wpath, sizeof(wpath), 0);
    bridge_stat_resp_t resp;
    uint32_t rlen = 0;
    int rc = bridge_rpc(BOP_GETATTR, wpath, (uint32_t)strlen(wpath) + 1, &resp, sizeof(resp), &rlen);
    if (rc == -ENOTCONN) return -ENOENT;
    if (rc < 0) return rc;
    if (rlen < sizeof(resp)) return -EIO;
    if (resp.status == -ENOENT) {
        char wpath_san[512];
        utf8_path_to_win98(path, wpath_san, sizeof(wpath_san), 1);
        if (strcmp(wpath_san, wpath) != 0) {
            rlen = 0;
            rc = bridge_rpc(BOP_GETATTR, wpath_san, (uint32_t)strlen(wpath_san) + 1, &resp, sizeof(resp), &rlen);
            if (rc < 0) return rc;
            if (rlen < sizeof(resp)) return -EIO;
        }
    }
    if (resp.status != 0) {
        struct stat empty = {0};
        scache_put(path, &empty, resp.status);
        return resp.status;
    }
    fill_stat_from_win(stbuf, resp.win_attr, resp.size_lo, resp.size_hi,
                       resp.mtime_sec, resp.atime_sec, resp.ctime_sec,
                       is_protected_system_path(path));
    scache_put(path, stbuf, 0);
    return 0;
}

static int w98_readdir(const char *path, void *buf, fuse_fill_dir_t filler,
                       off_t offset, struct fuse_file_info *fi, enum fuse_readdir_flags flags) {
    (void)offset; (void)fi; (void)flags;
    filler(buf, ".", NULL, 0, 0);
    filler(buf, "..", NULL, 0, 0);

    char wpath[512];
    utf8_path_to_win98(path, wpath, sizeof(wpath), 0);
    uint8_t *rbuf = malloc(BRIDGE_MAX_PAYLOAD);
    if (!rbuf) return -ENOMEM;

    uint32_t rlen = 0;
    int rc = bridge_rpc(BOP_READDIR, wpath, (uint32_t)strlen(wpath) + 1, rbuf, BRIDGE_MAX_PAYLOAD, &rlen);
    if (rc == -ENOTCONN) {
        free(rbuf);
        return 0; /* Empty root while Win98 is booting */
    }
    if (rc < 0 || rlen < sizeof(bridge_readdir_resp_t)) {
        free(rbuf);
        return rc < 0 ? rc : -EIO;
    }

    bridge_readdir_resp_t *resp = (bridge_readdir_resp_t *)rbuf;
    if (resp->status != 0) {
        int st = resp->status;
        free(rbuf);
        return st;
    }

    uint32_t off = sizeof(*resp);
    for (uint32_t i = 0; i < resp->count; i++) {
        if (off + sizeof(bridge_dirent_wire_t) > rlen) break;
        bridge_dirent_wire_t ent;
        memcpy(&ent, rbuf + off, sizeof(ent));
        off += sizeof(ent);
        if (off + ent.name_len > rlen) break;

        char uname[512], fullpath[1024];
        cp1252_to_utf8((const char *)(rbuf + off), ent.name_len, uname, sizeof(uname));
        off += ent.name_len;

        if (strcmp(path, "/") == 0) snprintf(fullpath, sizeof(fullpath), "/%s", uname);
        else snprintf(fullpath, sizeof(fullpath), "%s/%s", path, uname);

        struct stat st;
        fill_stat_from_win(&st, ent.win_attr, ent.size_lo, ent.size_hi,
                           ent.mtime_sec, ent.atime_sec, ent.ctime_sec,
                           is_protected_system_path(fullpath));
        scache_put(fullpath, &st, 0);
        filler(buf, uname, &st, 0, FUSE_FILL_DIR_PLUS);
    }
    free(rbuf);
    return 0;
}

static uint32_t posix_flags_to_wire(int flags) {
    uint32_t wf = 0;
    int acc = flags & O_ACCMODE;
    if (acc == O_WRONLY) wf |= BOPEN_WRONLY;
    else if (acc == O_RDWR) wf |= BOPEN_RDWR;
    if (flags & O_CREAT)  wf |= BOPEN_CREAT;
    if (flags & O_EXCL)   wf |= BOPEN_EXCL;
    if (flags & O_TRUNC)  wf |= BOPEN_TRUNC;
    if (flags & O_APPEND) wf |= BOPEN_APPEND;
    return wf;
}

static int w98_open_common(const char *path, int flags, mode_t mode, struct fuse_file_info *fi, int is_create) {
    int acc = flags & O_ACCMODE;
    if ((is_create || acc != O_RDONLY || (flags & (O_CREAT | O_TRUNC))) && is_protected_system_path(path))
        return -EROFS;

    char wpath[512];
    utf8_path_to_win98(path, wpath, sizeof(wpath), is_create || (flags & O_CREAT));
    uint8_t reqbuf[sizeof(bridge_open_req_t) + 512];
    bridge_open_req_t *req = (bridge_open_req_t *)reqbuf;
    req->flags = posix_flags_to_wire(flags);
    req->mode  = (uint32_t)mode;
    size_t plen = strlen(wpath) + 1;
    memcpy(reqbuf + sizeof(*req), wpath, plen);

    bridge_open_resp_t resp;
    uint32_t rlen = 0;
    int rc = bridge_rpc(is_create ? BOP_CREATE : BOP_OPEN, reqbuf,
                        (uint32_t)(sizeof(*req) + plen), &resp, sizeof(resp), &rlen);
    if (rc < 0) return rc;
    if (rlen < sizeof(resp)) return -EIO;
    if (resp.status != 0) return resp.status;

    fi->fh = resp.fh;
    fi->direct_io = 1; /* Always coherent with Win98 VFAT/VCACHE! */
    if (is_create || (flags & (O_CREAT | O_TRUNC))) scache_invalidate_all();
    return 0;
}

static int w98_open(const char *path, struct fuse_file_info *fi) {
    return w98_open_common(path, fi->flags, 0644, fi, 0);
}

static int w98_create(const char *path, mode_t mode, struct fuse_file_info *fi) {
    return w98_open_common(path, fi->flags | O_CREAT, mode, fi, 1);
}

static int w98_release(const char *path, struct fuse_file_info *fi) {
    (void)path;
    bridge_release_req_t req = { .fh = (uint32_t)fi->fh };
    bridge_status_resp_t resp;
    uint32_t rlen = 0;
    (void)bridge_rpc(BOP_RELEASE, &req, sizeof(req), &resp, sizeof(resp), &rlen);
    return 0;
}

static int w98_read(const char *path, char *buf, size_t size, off_t offset, struct fuse_file_info *fi) {
    (void)path;
    uint8_t *rbuf = malloc(sizeof(bridge_read_resp_t) + BRIDGE_MAX_IO);
    if (!rbuf) return -ENOMEM;

    size_t done = 0;
    while (done < size) {
        uint32_t chunk = (size - done) > BRIDGE_MAX_IO ? BRIDGE_MAX_IO : (uint32_t)(size - done);
        bridge_read_req_t req = {
            .fh = (uint32_t)fi->fh,
            .offset = (uint64_t)(offset + (off_t)done),
            .size = chunk
        };
        uint32_t rlen = 0;
        int rc = bridge_rpc(BOP_READ, &req, sizeof(req), rbuf,
                            (uint32_t)(sizeof(bridge_read_resp_t) + chunk), &rlen);
        if (rc < 0 || rlen < sizeof(bridge_read_resp_t)) {
            free(rbuf);
            return done ? (int)done : (rc < 0 ? rc : -EIO);
        }
        bridge_read_resp_t *resp = (bridge_read_resp_t *)rbuf;
        if (resp->status != 0) {
            int st = resp->status;
            free(rbuf);
            return done ? (int)done : st;
        }
        uint32_t got = resp->got;
        if (got > rlen - sizeof(*resp)) got = rlen - sizeof(*resp);
        if (got > chunk) got = chunk;
        if (got) memcpy(buf + done, rbuf + sizeof(*resp), got);
        done += got;
        if (got < chunk) break;
    }
    free(rbuf);
    return (int)done;
}

static int w98_write(const char *path, const char *buf, size_t size, off_t offset, struct fuse_file_info *fi) {
    if (is_protected_system_path(path)) return -EROFS;
    uint8_t *wbuf = malloc(sizeof(bridge_write_req_t) + BRIDGE_MAX_IO);
    if (!wbuf) return -ENOMEM;

    size_t done = 0;
    while (done < size) {
        uint32_t chunk = (size - done) > BRIDGE_MAX_IO ? BRIDGE_MAX_IO : (uint32_t)(size - done);
        bridge_write_req_t *req = (bridge_write_req_t *)wbuf;
        req->fh     = (uint32_t)fi->fh;
        req->offset = (uint64_t)(offset + (off_t)done);
        req->size   = chunk;
        memcpy(wbuf + sizeof(*req), buf + done, chunk);

        bridge_write_resp_t resp;
        uint32_t rlen = 0;
        int rc = bridge_rpc(BOP_WRITE, wbuf, (uint32_t)(sizeof(*req) + chunk),
                            &resp, sizeof(resp), &rlen);
        if (rc < 0 || rlen < sizeof(resp)) {
            free(wbuf);
            scache_invalidate_all();
            return done ? (int)done : (rc < 0 ? rc : -EIO);
        }
        if (resp.status != 0) {
            free(wbuf);
            scache_invalidate_all();
            return done ? (int)done : resp.status;
        }
        done += resp.written;
        if (resp.written < chunk) break;
    }
    free(wbuf);
    scache_invalidate_all();
    return (int)done;
}

static int w98_truncate(const char *path, off_t size, struct fuse_file_info *fi) {
    (void)fi;
    if (is_protected_system_path(path)) return -EROFS;
    char wpath[512];
    utf8_path_to_win98(path, wpath, sizeof(wpath), 0);
    uint8_t reqbuf[sizeof(bridge_truncate_req_t) + 512];
    bridge_truncate_req_t *req = (bridge_truncate_req_t *)reqbuf;
    req->size = (uint64_t)(size > 0 ? size : 0);
    size_t plen = strlen(wpath) + 1;
    memcpy(reqbuf + sizeof(*req), wpath, plen);

    bridge_status_resp_t resp;
    uint32_t rlen = 0;
    int rc = bridge_rpc(BOP_TRUNCATE, reqbuf, (uint32_t)(sizeof(*req) + plen), &resp, sizeof(resp), &rlen);
    scache_invalidate_all();
    if (rc < 0) return rc;
    return (rlen >= sizeof(resp)) ? resp.status : -EIO;
}

static int w98_simple_path_op(uint16_t op, const char *path, int sanitize) {
    if (is_protected_system_path(path)) return -EROFS;
    char wpath[512];
    utf8_path_to_win98(path, wpath, sizeof(wpath), sanitize);
    bridge_status_resp_t resp;
    uint32_t rlen = 0;
    int rc = bridge_rpc(op, wpath, (uint32_t)strlen(wpath) + 1, &resp, sizeof(resp), &rlen);
    scache_invalidate_all();
    if (rc < 0) return rc;
    return (rlen >= sizeof(resp)) ? resp.status : -EIO;
}

static int w98_unlink(const char *path) { return w98_simple_path_op(BOP_UNLINK, path, 0); }
static int w98_mkdir(const char *path, mode_t mode) { (void)mode; return w98_simple_path_op(BOP_MKDIR, path, 1); }
static int w98_rmdir(const char *path) { return w98_simple_path_op(BOP_RMDIR, path, 0); }

static int w98_rename(const char *from, const char *to, unsigned int flags) {
    (void)flags;
    if (is_protected_system_path(from) || is_protected_system_path(to)) return -EROFS;
    char w1[512], w2[512];
    utf8_path_to_win98(from, w1, sizeof(w1), 0);
    utf8_path_to_win98(to,   w2, sizeof(w2), 1);
    uint8_t reqbuf[1024];
    size_t l1 = strlen(w1) + 1, l2 = strlen(w2) + 1;
    memcpy(reqbuf, w1, l1);
    memcpy(reqbuf + l1, w2, l2);

    bridge_status_resp_t resp;
    uint32_t rlen = 0;
    int rc = bridge_rpc(BOP_RENAME, reqbuf, (uint32_t)(l1 + l2), &resp, sizeof(resp), &rlen);
    scache_invalidate_all();
    if (rc < 0) return rc;
    return (rlen >= sizeof(resp)) ? resp.status : -EIO;
}

static int w98_utimens(const char *path, const struct timespec tv[2], struct fuse_file_info *fi) {
    (void)fi;
    if (is_protected_system_path(path)) return -EROFS;
    char wpath[512];
    utf8_path_to_win98(path, wpath, sizeof(wpath), 0);
    uint8_t reqbuf[sizeof(bridge_utimens_req_t) + 512];
    bridge_utimens_req_t *req = (bridge_utimens_req_t *)reqbuf;
    req->atime_sec = (tv && tv[0].tv_nsec != UTIME_OMIT) ? (tv[0].tv_nsec == UTIME_NOW ? time(NULL) : tv[0].tv_sec) : -1;
    req->mtime_sec = (tv && tv[1].tv_nsec != UTIME_OMIT) ? (tv[1].tv_nsec == UTIME_NOW ? time(NULL) : tv[1].tv_sec) : -1;
    size_t plen = strlen(wpath) + 1;
    memcpy(reqbuf + sizeof(*req), wpath, plen);

    bridge_status_resp_t resp;
    uint32_t rlen = 0;
    int rc = bridge_rpc(BOP_UTIMENS, reqbuf, (uint32_t)(sizeof(*req) + plen), &resp, sizeof(resp), &rlen);
    scache_invalidate_all();
    if (rc < 0) return rc;
    return (rlen >= sizeof(resp)) ? resp.status : -EIO;
}

static int w98_chmod(const char *path, mode_t mode, struct fuse_file_info *fi) {
    (void)fi;
    if (is_protected_system_path(path)) return -EROFS;
    char wpath[512];
    utf8_path_to_win98(path, wpath, sizeof(wpath), 0);
    uint8_t reqbuf[sizeof(bridge_chmod_req_t) + 512];
    bridge_chmod_req_t *req = (bridge_chmod_req_t *)reqbuf;
    req->readonly = ((mode & 0200) == 0) ? 1u : 0u;
    size_t plen = strlen(wpath) + 1;
    memcpy(reqbuf + sizeof(*req), wpath, plen);

    bridge_status_resp_t resp;
    uint32_t rlen = 0;
    int rc = bridge_rpc(BOP_CHMOD, reqbuf, (uint32_t)(sizeof(*req) + plen), &resp, sizeof(resp), &rlen);
    scache_invalidate_all();
    if (rc < 0) return rc;
    return (rlen >= sizeof(resp)) ? resp.status : -EIO;
}

static int w98_statfs(const char *path, struct statvfs *st) {
    (void)path;
    memset(st, 0, sizeof(*st));
    bridge_statfs_resp_t resp;
    uint32_t rlen = 0;
    int rc = bridge_rpc(BOP_STATFS, NULL, 0, &resp, sizeof(resp), &rlen);
    if (rc == 0 && rlen >= sizeof(resp) && resp.status == 0) {
        st->f_bsize   = resp.bsize;
        st->f_frsize  = resp.bsize;
        st->f_blocks  = resp.blocks;
        st->f_bfree   = resp.bfree;
        st->f_bavail  = resp.bavail;
        st->f_namemax = 255;
    } else {
        st->f_bsize = st->f_frsize = 4096;
        st->f_namemax = 255;
    }
    return 0;
}

static const struct fuse_operations w98_ops = {
    .getattr  = w98_getattr,
    .readdir  = w98_readdir,
    .open     = w98_open,
    .create   = w98_create,
    .release  = w98_release,
    .read     = w98_read,
    .write    = w98_write,
    .truncate = w98_truncate,
    .unlink   = w98_unlink,
    .mkdir    = w98_mkdir,
    .rmdir    = w98_rmdir,
    .rename   = w98_rename,
    .utimens  = w98_utimens,
    .chmod    = w98_chmod,
    .statfs   = w98_statfs,
};

int main(int argc, char **argv) {
    const char *mountpoint = "/mnt/win98/C";
    g_uid = getuid();
    g_gid = getgid();

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            g_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--ctrl-sock") == 0 && i + 1 < argc) {
            snprintf(g_ctrl_sock_path, sizeof(g_ctrl_sock_path), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--protect-system") == 0) {
            g_protect_system = 1;
        } else if (argv[i][0] != '-') {
            mountpoint = argv[i];
        }
    }

    signal(SIGPIPE, SIG_IGN);

    pthread_t th_tcp, th_ctrl;
    pthread_create(&th_tcp,  NULL, tcp_accept_thread, NULL);
    pthread_create(&th_ctrl, NULL, ctrl_sock_thread,  NULL);

    char *fuse_argv[] = {
        argv[0],
        "-f",
        "-o", "default_permissions,fsname=win98c,subtype=win98fs,attr_timeout=0,entry_timeout=0",
        (char *)mountpoint
    };
    int fuse_argc = (int)(sizeof(fuse_argv) / sizeof(fuse_argv[0]));
    fprintf(stderr, "[win98-fuse] Mounting Win98SE C:\\ at %s (uid=%u, protect_sys=%d)\n",
            mountpoint, (unsigned)g_uid, g_protect_system);
    int rc = fuse_main(fuse_argc, fuse_argv, &w98_ops, NULL);

    g_stop = 1;
    unlink(g_ctrl_sock_path);
    return rc;
}
