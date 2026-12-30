/*
 * bios_logs.c - Bounded ANSI-stripped Log Viewer & safe Virtual Media Scanner
 */
#define _POSIX_C_SOURCE 200809L

#include "bios_logs.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define LOG_TAIL_MAX_BYTES 65536

static const char *const k_tab_names[BIOS_LOG_TAB_COUNT] = {
    "debugcon.log",
    "compositor.log",
    "session.log",
    "portal-hostd.log",
    "last-crash.log",
};

static const char *const k_tab_short_names[BIOS_LOG_TAB_COUNT] = {
    "debugcon",
    "comp",
    "session",
    "portal",
    "crash",
};

const char *bios_log_tab_name(int tab) {
    if (tab < 0 || tab >= BIOS_LOG_TAB_COUNT) return "log";
    return k_tab_names[tab];
}

const char *bios_log_tab_short_name(int tab) {
    if (tab < 0 || tab >= BIOS_LOG_TAB_COUNT) return "log";
    return k_tab_short_names[tab];
}

const char *bios_log_tab_filename(int tab) {
    return bios_log_tab_name(tab);
}

static void push_ring_line(char ring[BIOS_MAX_LOG_LINES][BIOS_LOG_LINE_W + 1],
                           int *head, int *count, bool *evicted,
                           const char *line, size_t len) {
    int slot = (*head + *count) % BIOS_MAX_LOG_LINES;
    if (*count == BIOS_MAX_LOG_LINES) {
        *head = (*head + 1) % BIOS_MAX_LOG_LINES;
        if (evicted) *evicted = true;
    } else {
        (*count)++;
    }
    if (len > BIOS_LOG_LINE_W) len = BIOS_LOG_LINE_W;
    memcpy(ring[slot], line, len);
    ring[slot][len] = '\0';
}

int bios_log_load_tail(const char *path, bios_log_buf_t *out) {
    if (!out) return -EINVAL;
    memset(out, 0, sizeof(*out));
    if (!path || !path[0]) return -EINVAL;
    snprintf(out->source_path, sizeof(out->source_path), "%.255s", path);

    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -errno;

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return -EINVAL;
    }
    out->file_found = true;

    off_t start = 0;
    if (st.st_size > LOG_TAIL_MAX_BYTES) {
        start = st.st_size - LOG_TAIL_MAX_BYTES;
        out->truncated = true;
        if (lseek(fd, start, SEEK_SET) < 0) start = 0;
    }

    char *raw = calloc(1, LOG_TAIL_MAX_BYTES + 2);
    if (!raw) {
        close(fd);
        return -ENOMEM;
    }
    size_t got = 0;
    while (got < LOG_TAIL_MAX_BYTES) {
        ssize_t r = read(fd, raw + got, LOG_TAIL_MAX_BYTES - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    /* If file shrank concurrently after fstat(), retry from offset 0 */
    if (got == 0 && start > 0 && lseek(fd, 0, SEEK_SET) == 0) {
        start = 0;
        out->truncated = false;
        while (got < LOG_TAIL_MAX_BYTES) {
            ssize_t r = read(fd, raw + got, LOG_TAIL_MAX_BYTES - got);
            if (r < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (r == 0) break;
            got += (size_t)r;
        }
    }
    close(fd);
    raw[got] = '\0';

    /* If we seeked mid-file, skip the partial first line ONLY if a newline exists */
    size_t i = 0;
    if (start > 0) {
        char *first_nl = memchr(raw, '\n', got);
        if (first_nl) {
            i = (size_t)(first_nl - raw) + 1u;
        }
    }

    char (*ring)[BIOS_LOG_LINE_W + 1] = calloc(BIOS_MAX_LOG_LINES, BIOS_LOG_LINE_W + 1);
    if (!ring) {
        free(raw);
        return -ENOMEM;
    }
    int head = 0, cnt = 0;
    bool evicted = false;
    char cur[BIOS_LOG_LINE_W + 1];
    size_t clen = 0;

    while (i < got) {
        unsigned char ch = (unsigned char)raw[i++];
        if (ch == 0x1Bu) {
            if (i < got && raw[i] == '[') {
                /* CSI: stop at ECMA-48 final byte or newline so corrupt escapes never eat next line */
                i++;
                while (i < got && raw[i] != '\n' && raw[i] != '\r' &&
                       !((unsigned char)raw[i] >= 0x40u && (unsigned char)raw[i] <= 0x7Eu)) {
                    i++;
                }
                if (i < got && raw[i] != '\n' && raw[i] != '\r') i++;
            } else if (i < got && raw[i] == ']') {
                /* OSC: terminate on BEL (\a), ST (ESC \), or newline */
                i++;
                while (i < got && raw[i] != '\a' && raw[i] != '\n') {
                    if (raw[i] == 0x1Bu && i + 1 < got && raw[i + 1] == '\\') {
                        i += 2;
                        break;
                    }
                    i++;
                }
                if (i < got && raw[i] == '\a') i++;
            } else if (i < got && (raw[i] == '(' || raw[i] == ')' || raw[i] == '*' || raw[i] == '+')) {
                /* 3-byte G0..G3 charset designation, e.g. ESC ( B */
                i++;
                if (i < got && raw[i] != '\n') i++;
            } else if (i < got && raw[i] != '\n') {
                i++;
            }
            continue;
        }
        if (ch == '\r') continue;
        if (ch == '\n') {
            push_ring_line(ring, &head, &cnt, &evicted, cur, clen);
            clen = 0;
            continue;
        }
        if (ch == '\t') {
            int spaces = 4 - (int)(clen % 4);
            for (int s = 0; s < spaces; s++) {
                if (clen >= BIOS_LOG_LINE_W) {
                    push_ring_line(ring, &head, &cnt, &evicted, cur, clen);
                    clen = 0;
                }
                cur[clen++] = ' ';
            }
            continue;
        }
        if (ch < 0x20u || ch > 0x7Eu) continue;
        if (clen >= BIOS_LOG_LINE_W) {
            push_ring_line(ring, &head, &cnt, &evicted, cur, clen);
            clen = 0;
        }
        cur[clen++] = (char)ch;
    }
    if (clen > 0) {
        push_ring_line(ring, &head, &cnt, &evicted, cur, clen);
    }

    if (evicted) out->truncated = true;
    for (int k = 0; k < cnt; k++) {
        memcpy(out->lines[k], ring[(head + k) % BIOS_MAX_LOG_LINES], BIOS_LOG_LINE_W + 1);
    }
    out->count = cnt;

    free(ring);
    free(raw);
    return 0;
}

static int cmp_media_entries(const void *a, const void *b) {
    const bios_media_entry_t *ea = (const bios_media_entry_t *)a;
    const bios_media_entry_t *eb = (const bios_media_entry_t *)b;
    return strcmp(ea->path, eb->path);
}

/* Safe fd-based depth-2 directory scanner using O_DIRECTORY|O_NOFOLLOW at every level */
static void scan_dir_fd_rec(int dfd, const char *dir_path, int depth,
                            bios_item_kind_t kind, bios_media_list_t *out) {
    if (dfd < 0 || depth > 2 || out->count >= BIOS_MAX_MEDIA) {
        if (dfd >= 0) close(dfd);
        return;
    }

    DIR *d = fdopendir(dfd);
    if (!d) {
        close(dfd);
        return;
    }

    struct dirent *de;
    while ((de = readdir(d)) != NULL && out->count < BIOS_MAX_MEDIA) {
        if (de->d_name[0] == '.') continue;
        char full[512];
        size_t dl = strlen(dir_path);
        int n = snprintf(full, sizeof(full), "%s%s%s",
                         dir_path, (dl > 0 && dir_path[dl - 1] == '/') ? "" : "/", de->d_name);
        if (n < 0 || (size_t)n >= sizeof(full)) continue;

        struct stat st;
        if (fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        if (S_ISLNK(st.st_mode)) continue; /* Never follow symlinks */

        if (S_ISDIR(st.st_mode)) {
            if (depth < 2) {
                int cfd = openat(dirfd(d), de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
                if (cfd >= 0) scan_dir_fd_rec(cfd, full, depth + 1, kind, out);
            }
            continue;
        }
        if (!S_ISREG(st.st_mode)) continue;
        if (!bios_path_is_valid_media(full, kind)) continue;

        bool dup = false;
        for (int i = 0; i < out->count; i++) {
            if (strcmp(out->entries[i].path, full) == 0) { dup = true; break; }
        }
        if (dup) continue;

        bios_media_entry_t *e = &out->entries[out->count++];
        snprintf(e->path, sizeof(e->path), "%.255s", full);
        snprintf(e->display, sizeof(e->display), "%.47s", de->d_name);
        e->size_bytes = (uint64_t)st.st_size;
    }
    closedir(d);
}

static void scan_root(const char *root, bios_item_kind_t kind, bios_media_list_t *out) {
    if (!root || !root[0] || out->count >= BIOS_MAX_MEDIA) return;
    /* Normalize any trailing slashes on root */
    char clean[256];
    snprintf(clean, sizeof(clean), "%.255s", root);
    size_t l = strlen(clean);
    while (l > 1 && clean[l - 1] == '/') clean[--l] = '\0';

    int dfd = open(clean, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0) return;
    scan_dir_fd_rec(dfd, clean, 0, kind, out);
}

int bios_media_scan(const char *const *roots, int nroots,
                    bios_item_kind_t kind, bios_media_list_t *out) {
    if (!out) return -EINVAL;
    memset(out, 0, sizeof(*out));

    /* Entry 0 is always Eject / None */
    out->entries[0].path[0] = '\0';
    snprintf(out->entries[0].display, sizeof(out->entries[0].display), "[Eject / None]");
    out->entries[0].size_bytes = 0;
    out->count = 1;

    if (roots && nroots > 0) {
        for (int i = 0; i < nroots && out->count < BIOS_MAX_MEDIA; i++) {
            scan_root(roots[i], kind, out);
        }
    } else {
        const char *home = getenv("HOME");
        char home_clean[200] = { 0 };
        char home_dl[256]    = { 0 };
        char home_sh[256]    = { 0 };
        if (home && strncmp(home, "/home/", 6) == 0) {
            snprintf(home_clean, sizeof(home_clean), "%.199s", home);
            size_t hl = strlen(home_clean);
            while (hl > 1 && home_clean[hl - 1] == '/') home_clean[--hl] = '\0';
            int n1 = snprintf(home_dl, sizeof(home_dl), "%s/Downloads", home_clean);
            if (n1 < 0 || (size_t)n1 >= sizeof(home_dl)) home_dl[0] = '\0';
            int n2 = snprintf(home_sh, sizeof(home_sh), "%s/shared", home_clean);
            if (n2 < 0 || (size_t)n2 >= sizeof(home_sh)) home_sh[0] = '\0';
        }
        const char *defaults[] = {
            "/var/lib/win98-disks/isos",
            "/usr/share/win98-appliance",
            "/var/lib/win98/shared",
            "/var/lib/win98/Downloads",
            home_dl[0] ? home_dl : NULL,
            home_sh[0] ? home_sh : NULL,
            "/media",
            "/mnt",
            "/run/media",
        };
        for (size_t i = 0; i < sizeof(defaults) / sizeof(defaults[0]) && out->count < BIOS_MAX_MEDIA; i++) {
            if (defaults[i]) scan_root(defaults[i], kind, out);
        }
    }

    if (out->count > 2) {
        qsort(&out->entries[1], (size_t)(out->count - 1),
              sizeof(out->entries[0]), cmp_media_entries);
    }
    return out->count;
}
