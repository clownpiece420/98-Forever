/*
 * bios_backup.c - Zero-shell-injection QCOW2 snapshot, golden restore & check engine
 */
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "bios_backup.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_QMP_SOCK "/run/win98-appliance/qmp.sock"
#define MAX_CMD_OUT      65536

bool bios_snap_tag_is_safe(const char *tag) {
    if (!tag || tag[0] == '\0' || tag[0] == '-') return false;
    size_t len = strlen(tag);
    if (len > 40) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)tag[i];
        if (!(isalnum(c) || c == '_' || c == '-' || c == '.')) return false;
    }
    return true;
}

static bool path_arg_is_safe(const char *p) {
    return (p && p[0] != '\0' && p[0] != '-');
}

void bios_backup_make_auto_tag(char *out, size_t sz) {
    static time_t last_sec = 0;
    static unsigned seq = 0;
    time_t now = time(NULL);
    if (now == last_sec) {
        seq++;
    } else {
        last_sec = now;
        seq = 0;
    }
    struct tm t;
    if (localtime_r(&now, &t)) {
        if (seq == 0) {
            snprintf(out, sz, "bios-%04u%02u%02u-%02u%02u%02u",
                     (unsigned)(t.tm_year + 1900) % 10000u,
                     (unsigned)(t.tm_mon + 1) % 100u,
                     (unsigned)t.tm_mday % 100u,
                     (unsigned)t.tm_hour % 100u,
                     (unsigned)t.tm_min % 100u,
                     (unsigned)t.tm_sec % 100u);
        } else {
            snprintf(out, sz, "bios-%04u%02u%02u-%02u%02u%02u-%u",
                     (unsigned)(t.tm_year + 1900) % 10000u,
                     (unsigned)(t.tm_mon + 1) % 100u,
                     (unsigned)t.tm_mday % 100u,
                     (unsigned)t.tm_hour % 100u,
                     (unsigned)t.tm_min % 100u,
                     (unsigned)t.tm_sec % 100u,
                     seq % 1000u);
        }
    } else {
        snprintf(out, sz, "bios-snapshot-%u", seq % 1000u);
    }
}

bool bios_backup_is_vm_running(const char *qmp_sock_path) {
    const char *sp = qmp_sock_path;
    if (!sp || !sp[0]) {
        sp = getenv("WIN98_QMP_SOCK");
        if (!sp || !sp[0]) sp = DEFAULT_QMP_SOCK;
    }
    struct stat st;
    if (lstat(sp, &st) != 0 || !S_ISSOCK(st.st_mode)) return false;

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return true; /* Fail closed when socket exists */
    struct sockaddr_un sun;
    memset(&sun, 0, sizeof(sun));
    sun.sun_family = AF_UNIX;
    if (strlen(sp) >= sizeof(sun.sun_path)) {
        close(fd);
        return true;
    }
    snprintf(sun.sun_path, sizeof(sun.sun_path), "%s", sp);
    int rc = connect(fd, (struct sockaddr *)&sun, sizeof(sun));
    int e  = errno;
    close(fd);
    if (rc == 0) return true;
    /* Fail closed on transient/permission errors; only dead/missing sockets mean VM stopped */
    if (e == EINPROGRESS || e == EAGAIN || e == EACCES || e == EPERM) return true;
    return false;
}

static void close_fds_from_3_in_child(void) {
    DIR *d = opendir("/proc/self/fd");
    if (d) {
        int dfd = dirfd(d);
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (!isdigit((unsigned char)de->d_name[0])) continue;
            int fd = atoi(de->d_name);
            if (fd >= 3 && fd != dfd) close(fd);
        }
        closedir(d);
        return;
    }
    long maxfd = sysconf(_SC_OPEN_MAX);
    if (maxfd < 3 || maxfd > 4096) maxfd = 1024;
    for (int fd = 3; fd < (int)maxfd; fd++) close(fd);
}

/* Safe fork()+execvp("qemu-img", argv) with bounded stdout/stderr capture */
static int run_qemu_img(const char *workdir, char *const argv[], bool protect_sigint,
                        char *out_buf, size_t out_sz, int *exit_code) {
    if (out_buf && out_sz > 0) out_buf[0] = '\0';
    if (exit_code) *exit_code = -1;

    int pfd[2];
    if (pipe(pfd) != 0) return -errno;
    (void)fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(pfd[1], F_SETFD, FD_CLOEXEC);

    pid_t pid = fork();
    if (pid < 0) {
        int e = errno;
        close(pfd[0]);
        close(pfd[1]);
        return -e;
    }
    if (pid == 0) {
        if (protect_sigint) {
            /* Never let Ctrl+C abort a mutating qemu-img write mid-flight */
            signal(SIGINT, SIG_IGN);
            signal(SIGQUIT, SIG_IGN);
        } else {
            signal(SIGINT, SIG_DFL);
            signal(SIGQUIT, SIG_DFL);
        }
        signal(SIGTERM, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);

        close(pfd[0]);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            if (devnull > 2) close(devnull);
        }
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        if (pfd[1] > 2) close(pfd[1]);

        if (workdir && workdir[0]) {
            if (chdir(workdir) != 0) _exit(126);
        }
        close_fds_from_3_in_child();

        execvp("qemu-img", argv);
        _exit(127);
    }

    close(pfd[1]);
    size_t pos = 0;
    char drain[512];
    for (;;) {
        char *dst = (out_buf && out_sz > 1 && pos + 1 < out_sz) ? (out_buf + pos) : drain;
        size_t cap = (out_buf && out_sz > 1 && pos + 1 < out_sz) ? (out_sz - 1 - pos) : sizeof(drain);
        ssize_t r = read(pfd[0], dst, cap);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        if (dst != drain) pos += (size_t)r;
    }
    if (out_buf && out_sz > 0) out_buf[pos] = '\0';
    close(pfd[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -errno;
    }
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128;
    if (exit_code) *exit_code = code;
    return 0;
}

static bool is_all_digits(const char *s) {
    if (!s || !s[0]) return false;
    for (const char *p = s; *p; p++) {
        if (!isdigit((unsigned char)*p)) return false;
    }
    return true;
}

static bool is_size_unit(const char *s) {
    return (strcmp(s, "B") == 0 || strcmp(s, "KiB") == 0 || strcmp(s, "MiB") == 0 ||
            strcmp(s, "GiB") == 0 || strcmp(s, "TiB") == 0 ||
            strcmp(s, "K") == 0 || strcmp(s, "M") == 0 || strcmp(s, "G") == 0);
}

static bool is_iso_date_tok(const char *s) {
    return strlen(s) == 10 &&
           isdigit((unsigned char)s[0]) && isdigit((unsigned char)s[1]) &&
           isdigit((unsigned char)s[2]) && isdigit((unsigned char)s[3]) &&
           s[4] == '-' &&
           isdigit((unsigned char)s[5]) && isdigit((unsigned char)s[6]) &&
           s[7] == '-' &&
           isdigit((unsigned char)s[8]) && isdigit((unsigned char)s[9]);
}

int bios_backup_parse_snapshot_list(const char *text, bios_backup_list_t *out) {
    if (!text || !out) return 0;
    out->count = 0;

    const char *p = text;
    while (*p && out->count < BIOS_MAX_SNAPS) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        char line[256];
        if (llen >= sizeof(line)) llen = sizeof(line) - 1;
        memcpy(line, p, llen);
        line[llen] = '\0';
        p = nl ? nl + 1 : p + strlen(p);

        char *toks[16];
        int ntok = 0;
        char *cur = line;
        while (*cur && ntok < 16) {
            while (*cur == ' ' || *cur == '\t' || *cur == '\r') cur++;
            if (!*cur) break;
            toks[ntok++] = cur;
            while (*cur && *cur != ' ' && *cur != '\t' && *cur != '\r') cur++;
            if (*cur) *cur++ = '\0';
        }
        if (ntok < 5) continue;
        if (!is_all_digits(toks[0])) continue;

        int date_i = -1;
        for (int i = 2; i < ntok; i++) {
            if (is_iso_date_tok(toks[i])) {
                date_i = i;
                break;
            }
        }
        if (date_i < 3) continue;

        /* Determine start of VM_SIZE (1 or 2 tokens immediately before DATE) */
        int size_start = date_i - 1;
        if (size_start > 2 && is_size_unit(toks[date_i - 1])) {
            size_start = date_i - 2;
        }
        /* Reject multi-word/whitespace tags that cannot be safely targeted */
        if (size_start != 2) continue;

        bios_snap_entry_t *e = &out->entries[out->count++];
        memset(e, 0, sizeof(*e));
        snprintf(e->id,  sizeof(e->id),  "%.15s", toks[0]);
        snprintf(e->tag, sizeof(e->tag), "%.40s", toks[1]);

        size_t spos = 0;
        for (int i = size_start; i < date_i; i++) {
            int wn = snprintf(e->vm_size + spos, sizeof(e->vm_size) - spos,
                              "%s%s", (i > size_start) ? " " : "", toks[i]);
            if (wn < 0 || spos + (size_t)wn >= sizeof(e->vm_size)) break;
            spos += (size_t)wn;
        }
        if (date_i + 1 < ntok) {
            snprintf(e->date, sizeof(e->date), "%.10s %.8s", toks[date_i], toks[date_i + 1]);
        } else {
            snprintf(e->date, sizeof(e->date), "%.10s", toks[date_i]);
        }
    }
    return out->count;
}

static void summarize_err(const char *raw, char *msg, size_t msg_sz, const char *fallback) {
    if (!msg || msg_sz == 0) return;
    if (raw && raw[0]) {
        const char *p = raw;
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
        size_t i = 0;
        while (p[i] && p[i] != '\n' && p[i] != '\r' && i + 1 < msg_sz) {
            msg[i] = (p[i] >= 0x20 && p[i] <= 0x7E) ? p[i] : ' ';
            i++;
        }
        msg[i] = '\0';
        if (i > 0) return;
    }
    snprintf(msg, msg_sz, "%s", fallback);
}

static int op_list(const char *disk_path, const char *golden_path, bios_backup_list_t *out) {
    memset(out, 0, sizeof(*out));
    out->vm_running = bios_backup_is_vm_running(NULL);

    struct stat st;
    out->disk_exists   = (path_arg_is_safe(disk_path) &&
                          lstat(disk_path, &st) == 0 && S_ISREG(st.st_mode));
    out->golden_exists = (path_arg_is_safe(golden_path) &&
                          lstat(golden_path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0);

    if (!out->disk_exists) {
        snprintf(out->err_msg, sizeof(out->err_msg), "Disk image not found");
        return -ENOENT;
    }

    char *buf = calloc(1, MAX_CMD_OUT);
    if (!buf) return -ENOMEM;

    char *argv[] = { "qemu-img", "snapshot", "-l", "--", (char *)disk_path, NULL };
    int code = -1;
    int rc = run_qemu_img(NULL, argv, false, buf, MAX_CMD_OUT, &code);
    if (rc == 0 && code == 0) {
        bios_backup_parse_snapshot_list(buf, out);
    } else if (rc == 0 && code != 0) {
        char *argv_u[] = { "qemu-img", "snapshot", "-U", "-l", "--", (char *)disk_path, NULL };
        int code_u = -1;
        if (run_qemu_img(NULL, argv_u, false, buf, MAX_CMD_OUT, &code_u) == 0 && code_u == 0) {
            bios_backup_parse_snapshot_list(buf, out);
        } else {
            summarize_err(buf, out->err_msg, sizeof(out->err_msg), "qemu-img snapshot -l failed");
            rc = -EIO;
        }
    } else {
        snprintf(out->err_msg, sizeof(out->err_msg), "Failed to launch qemu-img");
    }
    free(buf);
    return rc;
}

static int op_snap_mut(const char *flag, const char *disk_path, const char *tag,
                       const char *ok_verb, char *msg, size_t msg_sz) {
    if (!path_arg_is_safe(disk_path) || !bios_snap_tag_is_safe(tag)) {
        snprintf(msg, msg_sz, "Invalid disk path or snapshot tag");
        return -EINVAL;
    }
    if (bios_backup_is_vm_running(NULL)) {
        snprintf(msg, msg_sz, "Stop Win98 VM before modifying disk!");
        return -EBUSY;
    }
    struct stat st;
    if (lstat(disk_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        snprintf(msg, msg_sz, "Win98 disk image missing or not regular file");
        return -ENOENT;
    }

    char out[4096];
    char *argv[] = { "qemu-img", "snapshot", (char *)flag, (char *)tag, "--", (char *)disk_path, NULL };
    int code = -1;
    int rc = run_qemu_img(NULL, argv, true, out, sizeof(out), &code);
    if (rc != 0) {
        snprintf(msg, msg_sz, "Cannot execute qemu-img (%s)", strerror(-rc));
        return rc;
    }
    if (code != 0) {
        summarize_err(out, msg, msg_sz, "qemu-img snapshot command failed");
        return -EIO;
    }
    snprintf(msg, msg_sz, "%s snapshot '%s'", ok_verb, tag);
    return 0;
}

static int op_create_snap(const char *disk_path, const char *tag, char *msg, size_t msg_sz) {
    return op_snap_mut("-c", disk_path, tag, "Created", msg, msg_sz);
}

static int op_apply_snap(const char *disk_path, const char *tag, char *msg, size_t msg_sz) {
    return op_snap_mut("-a", disk_path, tag, "Rolled back to", msg, msg_sz);
}

static int op_delete_snap(const char *disk_path, const char *tag, char *msg, size_t msg_sz) {
    return op_snap_mut("-d", disk_path, tag, "Deleted", msg, msg_sz);
}

static int op_restore_golden(const char *disk_path, const char *golden_path,
                             const char *resync_flag, char *msg, size_t msg_sz) {
    if (!path_arg_is_safe(disk_path) || !path_arg_is_safe(golden_path)) {
        snprintf(msg, msg_sz, "Missing or invalid disk/golden path");
        return -EINVAL;
    }
    if (bios_backup_is_vm_running(NULL)) {
        snprintf(msg, msg_sz, "Stop Win98 VM before restoring golden image!");
        return -EBUSY;
    }

    struct stat gst;
    if (lstat(golden_path, &gst) != 0 || !S_ISREG(gst.st_mode) || gst.st_size <= 0) {
        snprintf(msg, msg_sz, "Immutable golden image not found!");
        return -ENOENT;
    }
    struct stat dst;
    bool have_dst = false;
    if (lstat(disk_path, &dst) == 0) {
        if (!S_ISREG(dst.st_mode)) {
            snprintf(msg, msg_sz, "Refusing non-regular target disk");
            return -EINVAL;
        }
        have_dst = true;
    } else if (errno != ENOENT) {
        snprintf(msg, msg_sz, "Cannot stat target disk: %s", strerror(errno));
        return -errno;
    }

    /* Validate golden image format & extract exact virtual size (bytes) via read-only qemu-img info */
    char vsize_str[32] = { 0 };
    {
        char info_out[2048];
        int icode = -1;
        char *iargv[] = { "qemu-img", "info", "-U", "--", (char *)golden_path, NULL };
        if (run_qemu_img(NULL, iargv, false, info_out, sizeof(info_out), &icode) != 0 || icode != 0) {
            summarize_err(info_out, msg, msg_sz, "Golden image failed qemu-img info check");
            return -EIO;
        }
        /* Parse "virtual size: 32 GiB (34359738368 bytes)" -> exact byte size for create -u */
        const char *vs = strstr(info_out, "virtual size:");
        const char *lp = vs ? strchr(vs, '(') : NULL;
        if (lp) {
            char *ep = NULL;
            unsigned long long bytes = strtoull(lp + 1, &ep, 10);
            if (bytes > 0ULL && ep && strncmp(ep, " bytes)", 7) == 0) {
                snprintf(vsize_str, sizeof(vsize_str), "%llu", bytes);
            }
        }
        if (!vsize_str[0]) {
            snprintf(msg, msg_sz, "Cannot determine golden image virtual size");
            return -EIO;
        }
    }

    char *d1 = strdup(disk_path);
    char *d2 = strdup(disk_path);
    char *g1 = strdup(golden_path);
    char *g2 = strdup(golden_path);
    if (!d1 || !d2 || !g1 || !g2) {
        free(d1); free(d2); free(g1); free(g2);
        snprintf(msg, msg_sz, "Out of memory");
        return -ENOMEM;
    }
    char *disk_dir    = dirname(d1);
    char *disk_base   = basename(d2);
    char *golden_dir  = dirname(g1);
    char *golden_base = basename(g2);
    const char *backing_arg = (strcmp(disk_dir, golden_dir) == 0) ? golden_base : golden_path;

    int dirfd = open(disk_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dirfd < 0) {
        int e = errno;
        free(d1); free(d2); free(g1); free(g2);
        snprintf(msg, msg_sz, "Cannot open disk dir: %s", strerror(e));
        return -e;
    }
    while (flock(dirfd, LOCK_EX) != 0) {
        if (errno == EINTR) continue;
        break;
    }

    struct stat dir_st;
    uid_t target_uid = have_dst ? dst.st_uid : gst.st_uid;
    gid_t target_gid = have_dst ? dst.st_gid : gst.st_gid;
    if (target_uid == 0 && fstat(dirfd, &dir_st) == 0 && dir_st.st_uid != 0) {
        target_uid = dir_st.st_uid;
        target_gid = dir_st.st_gid;
    }

    /* Security: stage inside a private 0700 mkdtemp() directory so no other UID can
     * plant symlinks between filename creation, qemu-img create, fchmod/fchown, and renameat! */
    char stage_dir[512];
    int sn = snprintf(stage_dir, sizeof(stage_dir), "%s/.win98-restore.XXXXXX", disk_dir);
    if (sn < 0 || (size_t)sn >= sizeof(stage_dir) || !mkdtemp(stage_dir)) {
        int e = errno ? errno : ENAMETOOLONG;
        close(dirfd);
        free(d1); free(d2); free(g1); free(g2);
        snprintf(msg, msg_sz, "Cannot create private staging dir: %s", strerror(e));
        return -e;
    }
    int stage_dfd = open(stage_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (stage_dfd < 0) {
        int e = errno;
        rmdir(stage_dir);
        close(dirfd);
        free(d1); free(d2); free(g1); free(g2);
        snprintf(msg, msg_sz, "Cannot open staging dir: %s", strerror(e));
        return -e;
    }

    char out[4096];
    /* -u records exact backing_arg (relative golden basename when in same dir) safely inside 0700 stage_dir */
    char *argv[] = {
        "qemu-img", "create", "-f", "qcow2", "-u",
        "-b", (char *)backing_arg, "-F", "qcow2",
        "--", "new.qcow2", vsize_str, NULL
    };
    int code = -1;
    int rc = run_qemu_img(stage_dir, argv, true, out, sizeof(out), &code);
    if (rc != 0 || code != 0) {
        unlinkat(stage_dfd, "new.qcow2", 0);
        close(stage_dfd);
        rmdir(stage_dir);
        close(dirfd);
        free(d1); free(d2); free(g1); free(g2);
        summarize_err(out, msg, msg_sz, "qemu-img create COW overlay failed");
        return (rc != 0) ? rc : -EIO;
    }

    int nfd = openat(stage_dfd, "new.qcow2", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    struct stat nst;
    if (nfd < 0 || fstat(nfd, &nst) != 0 || !S_ISREG(nst.st_mode)) {
        if (nfd >= 0) close(nfd);
        unlinkat(stage_dfd, "new.qcow2", 0);
        close(stage_dfd);
        rmdir(stage_dir);
        close(dirfd);
        free(d1); free(d2); free(g1); free(g2);
        snprintf(msg, msg_sz, "Staged QCOW2 verification failed");
        return -EIO;
    }
    (void)fchmod(nfd, 0644);
    if (geteuid() == 0) {
        if (fchown(nfd, target_uid, target_gid) != 0) {
            /* Non-fatal on filesystems without chown */
        }
    }
    (void)fsync(nfd);
    close(nfd);

    /* Re-verify VM did not start concurrently right before atomic replacement */
    if (bios_backup_is_vm_running(NULL)) {
        unlinkat(stage_dfd, "new.qcow2", 0);
        close(stage_dfd);
        rmdir(stage_dir);
        close(dirfd);
        free(d1); free(d2); free(g1); free(g2);
        snprintf(msg, msg_sz, "Stop Win98 VM before restoring golden image!");
        return -EBUSY;
    }

    if (renameat(stage_dfd, "new.qcow2", dirfd, disk_base) != 0) {
        int e = errno;
        unlinkat(stage_dfd, "new.qcow2", 0);
        close(stage_dfd);
        rmdir(stage_dir);
        close(dirfd);
        free(d1); free(d2); free(g1); free(g2);
        snprintf(msg, msg_sz, "Atomic disk replace failed: %s", strerror(e));
        return -e;
    }

    /* Atomically stage & install resync flag with matching owner so portal-appsync can unlink it */
    if (resync_flag && resync_flag[0]) {
        char *r1 = strdup(resync_flag);
        char *r2 = strdup(resync_flag);
        if (r1 && r2) {
            char *rdir  = dirname(r1);
            char *rbase = basename(r2);
            int rdfd = (strcmp(rdir, disk_dir) == 0)
                           ? dirfd
                           : open(rdir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (rdfd >= 0) {
                int rfd = openat(stage_dfd, "resync.flag",
                                 O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
                if (rfd >= 0) {
                    const char *note = "golden-restored\n";
                    ssize_t wr = write(rfd, note, strlen(note));
                    (void)wr;
                    (void)fchmod(rfd, 0644);
                    if (geteuid() == 0) {
                        if (fchown(rfd, target_uid, target_gid) != 0) {}
                    }
                    close(rfd);
                    if (renameat(stage_dfd, "resync.flag", rdfd, rbase) != 0) {
                        unlinkat(stage_dfd, "resync.flag", 0);
                    }
                }
                if (rdfd != dirfd) close(rdfd);
            }
        }
        free(r1);
        free(r2);
    }

    (void)fsync(dirfd);
    close(stage_dfd);
    rmdir(stage_dir);
    close(dirfd);
    free(d1);
    free(d2);
    free(g1);
    free(g2);

    snprintf(msg, msg_sz, "Restored clean Golden Win98SE (app shims will auto-resync)");
    return 0;
}

static int op_check_disk(const char *disk_path, char *msg, size_t msg_sz) {
    if (!path_arg_is_safe(disk_path)) {
        snprintf(msg, msg_sz, "Missing or invalid disk path");
        return -EINVAL;
    }
    struct stat st;
    if (lstat(disk_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        snprintf(msg, msg_sz, "Win98 disk image missing or not regular file");
        return -ENOENT;
    }

    char out[8192];
    int code = -1;
    char *argv_ro[] = { "qemu-img", "check", "-U", "--", (char *)disk_path, NULL };
    int rc = run_qemu_img(NULL, argv_ro, false, out, sizeof(out), &code);
    if (rc != 0) {
        snprintf(msg, msg_sz, "Cannot execute qemu-img (%s)", strerror(-rc));
        return rc;
    }
    if (code == 0 && strstr(out, "No errors were found") != NULL) {
        snprintf(msg, msg_sz, "QCOW2 Disk OK: No errors were found on the image.");
        return 0;
    }
    if (code == 0) {
        snprintf(msg, msg_sz, "QCOW2 Check Clean (rc=0)");
        return 0;
    }
    summarize_err(out, msg, msg_sz, "QCOW2 disk check reported issues");
    return -EIO;
}

static const bios_backup_ops_t k_default_ops = {
    .list           = op_list,
    .create_snap    = op_create_snap,
    .apply_snap     = op_apply_snap,
    .delete_snap    = op_delete_snap,
    .restore_golden = op_restore_golden,
    .check_disk     = op_check_disk,
};

const bios_backup_ops_t *bios_backup_default_ops(void) {
    return &k_default_ops;
}
