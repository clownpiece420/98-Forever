/*
 * cirno_bios_main.c - CIRNO-9 (⑨-BIOS) CLI, POST & CMOS Setup entry point
 *
 * Exit codes:
 *   0       - Continue normal Win98SE boot (or helper succeeded)
 *   10      - User selected "Drop to Linux Shell"
 *   128+sig - Terminated by signal (SIGINT/SIGTERM/SIGHUP/SIGQUIT)
 *   1       - Error
 */
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "bios_backup.h"
#include "bios_io.h"
#include "bios_logs.h"
#include "bios_schema.h"
#include "bios_sysinfo.h"
#include "bios_ui.h"
#include "bios_vga.h"

#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <linux/kd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_CONF_PATH    "/etc/win98-appliance.conf"
#define STAGED_PENDING_PATH  "/run/win98-appliance/bios-pending.conf"
#define EARLY_PID_NAME       "cirno-bios-early.pid"
#define EARLY_SETUP_NAME     "cirno-bios.enter-setup"
#define EARLY_MEM_DONE_NAME  "cirno-bios.mem-done"
#define EARLY_PID_PATH       "/run/" EARLY_PID_NAME
#define EARLY_SETUP_FLAG     "/run/" EARLY_SETUP_NAME
#define EARLY_MEM_DONE_FLAG  "/run/" EARLY_MEM_DONE_NAME
#define BIOS_EXIT_BOOT       0
#define BIOS_EXIT_SHELL      10

static volatile sig_atomic_t g_got_signal  = 0;
static volatile sig_atomic_t g_got_handoff = 0;

static void on_term_sig(int sig) {
    g_got_signal = sig ? sig : SIGTERM;
}

static void on_handoff_sig(int sig) {
    (void)sig;
    g_got_handoff = 1;
}

static void install_signals(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_term_sig;
    sigemptyset(&sa.sa_mask);
    /* No SA_RESTART so poll() wakes immediately on signal */
    sigaction(SIGINT,  &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP,  &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL);

    struct sigaction sa_h;
    memset(&sa_h, 0, sizeof(sa_h));
    sa_h.sa_handler = on_handoff_sig;
    sigemptyset(&sa_h.sa_mask);
    sigaction(SIGUSR1, &sa_h, NULL);

    signal(SIGTSTP, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
}

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static int run_sudo_apply_helper(char *err_buf, size_t err_sz) {
    pid_t pid = fork();
    if (pid < 0) {
        int e = errno;
        snprintf(err_buf, err_sz, "fork() failed: %s", strerror(e));
        return -e;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        char *argv[] = {
            "sudo", "-n", "/usr/local/bin/win98-ctl", "apply-bios-conf", NULL
        };
        execv("/usr/bin/sudo", argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            int e = errno;
            snprintf(err_buf, err_sz, "waitpid failed: %s", strerror(e));
            return -e;
        }
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        return 0;
    }
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128;
    snprintf(err_buf, err_sz, "sudo win98-ctl apply-bios-conf failed (rc=%d)", code);
    return -EACCES;
}

static int persist_config(bios_config_t *cfg, const char *conf_path,
                          char *err_buf, size_t err_sz) {
    if (!bios_config_is_dirty(cfg)) return 0;

    int rc = bios_config_save_atomic(cfg, conf_path, err_buf, err_sz);
    if (rc == 0) return 0;

    /* If unprivileged user cannot write /etc/win98-appliance.conf directly,
     * hand off validated staged diff via strictly scoped sudoers rule. */
    if ((rc == -EACCES || rc == -EPERM) && strcmp(conf_path, DEFAULT_CONF_PATH) == 0) {
        char st_err[160] = { 0 };
        int wrc = bios_config_write_staged(cfg, STAGED_PENDING_PATH, st_err, sizeof(st_err));
        if (wrc != 0) {
            snprintf(err_buf, err_sz, "Stage failed: %s", st_err);
            return wrc;
        }
        int hrc = run_sudo_apply_helper(err_buf, err_sz);
        unlink(STAGED_PENDING_PATH);
        if (hrc == 0) {
            bios_config_mark_saved(cfg);
            return 0;
        }
        return hrc;
    }
    return rc;
}

static void sleep_ms(int ms) {
    struct timespec ts;
    ts.tv_sec  = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {
        if (g_got_signal || g_got_handoff) break;
    }
}

static void write_pid_file_at(int dfd, const char *name) {
    int fd = openat(dfd, name, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) return;
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "%ld\n", (long)getpid());
    if (n > 0) {
        ssize_t wr = write(fd, buf, (size_t)n);
        (void)wr;
    }
    close(fd);
}

static void remove_own_pid_file_at(int dfd, const char *name) {
    int fd = openat(dfd, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return;
    char buf[32] = { 0 };
    ssize_t rd = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (rd > 0 && atol(buf) == (long)getpid()) {
        (void)unlinkat(dfd, name, 0);
    }
}

static void touch_flag_file_at(int dfd, const char *name) {
    int fd = openat(dfd, name, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd >= 0) close(fd);
}

static bool pid_is_cirno_bios(pid_t pid) {
    if (pid <= 1 || pid == getpid()) return false;
    char cpath[64];
    snprintf(cpath, sizeof(cpath), "/proc/%ld/comm", (long)pid);
    FILE *fp = fopen(cpath, "r");
    if (!fp) return false;
    char comm[32] = { 0 };
    bool match = (fgets(comm, sizeof(comm), fp) != NULL &&
                  strncmp(comm, "cirno-bios", 10) == 0);
    fclose(fp);
    return match;
}

static void handoff_stop_early_daemon(void) {
    FILE *fp = fopen(EARLY_PID_PATH, "r");
    if (!fp) return;
    long p = 0;
    int ok = (fscanf(fp, "%ld", &p) == 1);
    fclose(fp);
    if (!ok || p <= 1 || p == (long)getpid()) {
        (void)unlink(EARLY_PID_PATH);
        return;
    }
    pid_t pid = (pid_t)p;
    if (!pid_is_cirno_bios(pid)) {
        (void)unlink(EARLY_PID_PATH);
        return;
    }
    /* SIGUSR1 = zero-flicker handoff (early process exits without clearing fb0 or KD_TEXT) */
    (void)kill(pid, SIGUSR1);
    for (int i = 0; i < 25; i++) {
        if (kill(pid, 0) != 0 && errno == ESRCH) break;
        sleep_ms(20);
    }
    if (kill(pid, 0) == 0 && pid_is_cirno_bios(pid)) {
        (void)kill(pid, SIGTERM);
        for (int i = 0; i < 15; i++) {
            if (kill(pid, 0) != 0 && errno == ESRCH) break;
            sleep_ms(20);
        }
    }
    (void)unlink(EARLY_PID_PATH);
}

static bool consume_flag_file(const char *path) {
    struct stat st;
    if (lstat(path, &st) == 0 && S_ISREG(st.st_mode)) {
        (void)unlink(path);
        return true;
    }
    return false;
}

/* During --boot-handoff, wait for real DRM/GPU node (e.g. nvidia-drm) before starting
 * the final POST countdown, capped at 10s so 2D-only / headless / VM hosts never stall. */
static bool host_boot_gpu_ready(uint64_t elapsed_ms) {
    if (access("/dev/dri/renderD128", F_OK) == 0) return true;
    if (access("/dev/dri/renderD129", F_OK) == 0) return true;
    if (elapsed_ms >= 10000ULL) return true;
    if (elapsed_ms >= 1500ULL &&
        access("/etc/modules-load.d/nvidia-drm.conf", F_OK) != 0 &&
        access("/sys/module/nvidia", F_OK) != 0) {
        FILE *fp = fopen("/etc/modules", "r");
        bool has_nv = false;
        if (fp) {
            char line[128];
            while (fgets(line, sizeof(line), fp)) {
                if (strstr(line, "nvidia") != NULL && line[0] != '#') {
                    has_nv = true;
                    break;
                }
            }
            fclose(fp);
        }
        if (!has_nv) return true;
    }
    return false;
}

/* Estimate remaining monitor DVI/DP re-sync settle time (up to 1800 ms) when a DRM
 * driver (e.g. nvidia-drmdrmfb) just replaced efifb on /dev/fb0 moments ago. */
static uint32_t fb_resync_remaining_ms(const char *fb_dev) {
    const char *dev = (fb_dev && fb_dev[0]) ? fb_dev : "/dev/fb0";
    struct stat st;
    struct timespec now;
    if (stat(dev, &st) != 0) return 0u;
    if (clock_gettime(CLOCK_REALTIME, &now) != 0) return 0u;
    struct timespec ts = st.st_ctim;
    if (st.st_mtim.tv_sec > ts.tv_sec ||
        (st.st_mtim.tv_sec == ts.tv_sec && st.st_mtim.tv_nsec > ts.tv_nsec)) {
        ts = st.st_mtim;
    }
    long long diff_ms = (long long)(now.tv_sec - ts.tv_sec) * 1000LL +
                        (long long)(now.tv_nsec - ts.tv_nsec) / 1000000LL;
    /* Guard against NTP/RTC jumps in either direction */
    if (diff_ms < 0LL || diff_ms >= 1800LL) return 0u;
    return (uint32_t)(1800LL - diff_ms);
}

static void restore_vt_text_fallback(const char *tty_path) {
    int fd = open(tty_path ? tty_path : "/dev/tty1", O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (fd >= 0) {
        (void)ioctl(fd, KDSETMODE, KD_TEXT);
        close(fd);
    }
}

static void print_usage(void) {
    fprintf(stderr,
            "Usage: cirno-bios [--post | --menu | --early-boot | --boot-handoff] [--tui | --fb] [--conf PATH]\n"
            "       cirno-bios --apply-staged <file> [--conf PATH]\n"
            "       cirno-bios --check-conf [--conf PATH]\n"
            "       cirno-bios --dump-ppm <post|main|boot|cpu|video|input|audio|quirks|backup|media|health|logview|network|crashqr> <out.ppm> [--conf PATH]\n");
}

int main(int argc, char **argv) {
    const char    *conf_path    = NULL;
    bios_io_mode_t io_mode      = BIO_MODE_AUTO;
    bool           start_post   = false;
    bool           early_boot   = false;
    bool           boot_handoff = false;
    bool           check_conf   = false;
    const char    *staged_path  = NULL;
    const char    *dump_screen  = NULL;
    const char    *dump_out     = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--post") == 0) {
            start_post = true;
        } else if (strcmp(argv[i], "--menu") == 0) {
            start_post = false;
        } else if (strcmp(argv[i], "--early-boot") == 0) {
            early_boot = true;
            start_post = true;
            io_mode    = BIO_MODE_FB;
        } else if (strcmp(argv[i], "--boot-handoff") == 0) {
            boot_handoff = true;
            start_post   = true;
            io_mode      = BIO_MODE_FB;
        } else if (strcmp(argv[i], "--tui") == 0) {
            io_mode = BIO_MODE_TUI;
        } else if (strcmp(argv[i], "--fb") == 0) {
            io_mode = BIO_MODE_FB;
        } else if (strcmp(argv[i], "--conf") == 0 && i + 1 < argc) {
            conf_path = argv[++i];
        } else if (strcmp(argv[i], "--apply-staged") == 0 && i + 1 < argc) {
            staged_path = argv[++i];
        } else if (strcmp(argv[i], "--check-conf") == 0) {
            check_conf = true;
        } else if (strcmp(argv[i], "--dump-ppm") == 0 && i + 2 < argc) {
            dump_screen = argv[++i];
            dump_out    = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage();
            return 0;
        } else {
            fprintf(stderr, "cirno-bios: unknown option '%s'\n", argv[i]);
            print_usage();
            return 1;
        }
    }

    /* Security: NEVER trust WIN98_CONF env var in --apply-staged, setuid, or sudo root paths */
    if (!conf_path || !conf_path[0]) {
        if (!staged_path && !(geteuid() == 0 && (getuid() != 0 || getenv("SUDO_UID") != NULL))) {
            const char *env_conf = getenv("WIN98_CONF");
            if (env_conf && env_conf[0]) conf_path = env_conf;
        }
        if (!conf_path || !conf_path[0]) conf_path = DEFAULT_CONF_PATH;
    }

    if (staged_path) {
        bios_apply_result_t res;
        int rc = bios_config_apply_staged(staged_path, conf_path, &res);
        if (rc != 0) {
            fprintf(stderr, "cirno-bios: apply-staged failed: %s\n", res.error_msg);
            return 1;
        }
        fprintf(stdout, "Applied %d CMOS setting(s) to %s\n", res.applied_count, conf_path);
        return 0;
    }

    bios_config_t cfg;
    if (early_boot) {
        /* Rootfs /etc/win98-appliance.conf is not mounted yet during initramfs;
         * show WAIT for memory tests until --boot-handoff reads the live config. */
        bios_config_init_defaults(&cfg);
    } else {
        int lrc = bios_config_load(&cfg, conf_path);
        if (lrc != 0) {
            fprintf(stderr, "cirno-bios: warning: could not read %s (%s); using defaults\n",
                    conf_path, strerror(-lrc));
            bios_config_init_defaults(&cfg);
        }
    }

    if (check_conf) {
        printf("cirno-bios: %s loaded (%d items, %d warning(s))\n",
               conf_path, bios_item_count(), cfg.load_warnings);
        return cfg.load_warnings > 0 ? 2 : 0;
    }

    const char *disk_path   = getenv("WIN98_DISK_IMAGE");
    const char *golden_path = getenv("WIN98_GOLDEN_IMAGE");
    const char *log_dir     = getenv("WIN98_LOG_DIR");
    if (!disk_path || !disk_path[0])     disk_path   = "/var/lib/win98-disks/win98.qcow2";
    if (!golden_path || !golden_path[0]) golden_path = "/var/lib/win98-disks/win98-golden.qcow2.bak";
    if (!log_dir || !log_dir[0])         log_dir     = "/var/log/win98-appliance";

    char resync_path[512] = "/var/lib/win98-disks/.portal-resync-needed";
    {
        char *dc = strdup(disk_path);
        if (dc) {
            int rn = snprintf(resync_path, sizeof(resync_path), "%s/.portal-resync-needed", dirname(dc));
            if (rn < 0 || (size_t)rn >= sizeof(resync_path)) {
                snprintf(resync_path, sizeof(resync_path), "/var/lib/win98-disks/.portal-resync-needed");
            }
            free(dc);
        }
    }

    bios_runtime_ctx_t rt;
    memset(&rt, 0, sizeof(rt));
    rt.disk_path        = disk_path;
    rt.golden_path      = golden_path;
    rt.resync_flag_path = resync_path;
    rt.log_dir          = log_dir;
    rt.backup_ops       = bios_backup_default_ops();

    int ram_idx = bios_find_item_by_key("WIN98_RAM_MB");
    int guest_ram_mb = (ram_idx >= 0) ? atoi(bios_config_get_value(&cfg, ram_idx)) : 3072;
    bios_sysinfo_t sys;
    bios_sysinfo_probe(&sys, guest_ram_mb, disk_path, golden_path);

    if (dump_screen && dump_out) {
        bios_state_t st;
        bios_ui_init(&st, &cfg, &sys, strcmp(dump_screen, "post") == 0);
        bios_ui_set_runtime(&st, &rt);
        if (strcmp(dump_screen, "post") == 0) {
            st.post_elapsed_ms = 600u;
        } else if (strcmp(dump_screen, "main") == 0) {
            st.screen = BSCR_MAIN; st.main_col = 0; st.main_row = 1;
        } else if (strcmp(dump_screen, "boot") == 0) {
            st.screen = BSCR_CATEGORY; st.active_cat = BIOS_CAT_BOOT;
        } else if (strcmp(dump_screen, "cpu") == 0) {
            st.screen = BSCR_CATEGORY; st.active_cat = BIOS_CAT_CPU_KVM; st.cat_cursor = 4;
        } else if (strcmp(dump_screen, "video") == 0) {
            st.screen = BSCR_CATEGORY; st.active_cat = BIOS_CAT_VIDEO; st.cat_cursor = 1;
        } else if (strcmp(dump_screen, "input") == 0) {
            st.screen = BSCR_CATEGORY; st.active_cat = BIOS_CAT_INPUT; st.cat_cursor = 3;
        } else if (strcmp(dump_screen, "audio") == 0) {
            st.screen = BSCR_CATEGORY; st.active_cat = BIOS_CAT_AUDIO; st.cat_cursor = 1;
        } else if (strcmp(dump_screen, "quirks") == 0) {
            st.screen = BSCR_CATEGORY; st.active_cat = BIOS_CAT_PORTAL;
        } else if (strcmp(dump_screen, "backup") == 0) {
            bios_ui_open_backup(&st);
        } else if (strcmp(dump_screen, "media") == 0) {
            bios_ui_open_media_picker(&st, bios_find_item_by_key("WIN98_BOOT_ISO"));
        } else if (strcmp(dump_screen, "health") == 0) {
            st.screen = BSCR_HEALTH;
        } else if (strcmp(dump_screen, "logview") == 0) {
            bios_ui_open_logview(&st, 0);
        } else if (strcmp(dump_screen, "network") == 0) {
            st.screen = BSCR_NETWORK;
        } else if (strcmp(dump_screen, "crashqr") == 0) {
            st.screen = BSCR_CRASH_QR;
            st.crash_qr.ok = true;
            snprintf(st.crash_qr.provider, sizeof(st.crash_qr.provider), "dpaste.org");
            snprintf(st.crash_qr.paste_url, sizeof(st.crash_qr.paste_url), "https://dpaste.org/98Demo");
            snprintf(st.crash_qr.issue_url, sizeof(st.crash_qr.issue_url),
                     "https://github.com/clownpiece420/98-Forever/issues/new?title=Crash");
            snprintf(st.crash_qr.zip_path, sizeof(st.crash_qr.zip_path),
                     "/var/log/win98-appliance/crashes/crash-demo.zip");
            snprintf(st.crash_qr.signature, sizeof(st.crash_qr.signature),
                     "win98-guest-reset EIP=0xC0034A10");
            /* Build a deterministic 29x29 sample QR-like pattern (with 3 authentic 7x7 finders) */
            st.crash_qr.qr_size = 29;
            int n = 29;
            for (int r = 0; r < n; r++) {
                for (int c = 0; c < n; c++) {
                    st.crash_qr.qr_bits[r][c] = (uint8_t)(((r * 7 + c * 13) % 3) == 0);
                }
            }
            const int fo[3][2] = { {0, 0}, {0, n - 7}, {n - 7, 0} };
            for (int f = 0; f < 3; f++) {
                for (int dr = 0; dr < 7; dr++) {
                    for (int dc = 0; dc < 7; dc++) {
                        bool dark = (dr == 0 || dr == 6 || dc == 0 || dc == 6 ||
                                     (dr >= 2 && dr <= 4 && dc >= 2 && dc <= 4));
                        st.crash_qr.qr_bits[fo[f][0] + dr][fo[f][1] + dc] = dark ? 1u : 0u;
                    }
                }
            }
        }
        bios_grid_t grid;
        bios_vga_fb_t *vga = calloc(1, sizeof(*vga));
        if (!vga) return 1;
        bios_ui_render(&st, &grid);
        bios_vga_rasterize(&grid, vga);
        int wrc = bios_vga_write_ppm(vga, dump_out);
        free(vga);
        if (wrc != 0) {
            fprintf(stderr, "cirno-bios: failed to write %s: %s\n", dump_out, strerror(-wrc));
            return 1;
        }
        return 0;
    }

    install_signals();

    int run_dfd  = -1;
    int proc_dfd = -1;
    dev_t orig_root_dev = 0;
    bool followed_root  = false;

    const char *fb_dev = getenv("WIN98_FB_DEV");
    if (early_boot) {
        /* Standard systemd/Plymouth convention: leading '@' in argv[0] tells
         * systemd not to terminate our initramfs splash before --boot-handoff. */
        if (argc > 0 && argv[0] && argv[0][0]) {
            argv[0][0] = '@';
        }
        /* Pin dirfds to live /run and /proc superblocks BEFORE initramfs runs
         * `mount --move /run /root/run` and `switch_root`! */
        run_dfd  = open("/run",  O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        proc_dfd = open("/proc", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        struct stat orig_rst;
        if (stat("/", &orig_rst) == 0) {
            orig_root_dev = orig_rst.st_dev;
        }
        /* Wait briefly for efifb / simpledrm /dev/fb0 to register right after GRUB */
        const char *dev = (fb_dev && fb_dev[0]) ? fb_dev : "/dev/fb0";
        for (int i = 0; i < 50 && !g_got_signal && !g_got_handoff; i++) {
            if (access(dev, R_OK | W_OK) == 0) break;
            sleep_ms(50);
        }
        if (access(dev, R_OK | W_OK) != 0) {
            if (run_dfd >= 0) close(run_dfd);
            if (proc_dfd >= 0) close(proc_dfd);
            return 0; /* Headless / no framebuffer -> exit quietly */
        }
    }

    bool queued_setup = false;
    bool early_mem_done = false;
    if (boot_handoff) {
        /* Stop initramfs --early-boot FIRST (with SIGUSR1 so it preserves /dev/fb0 & KD_GRAPHICS
         * for zero flicker, while restoring clean canonical termios BEFORE we open & configure
         * raw mode on /dev/tty1 — eliminating the termios clobber race!). */
        handoff_stop_early_daemon();
        if (consume_flag_file(EARLY_SETUP_FLAG)) {
            queued_setup = true;
        }
        early_mem_done = consume_flag_file(EARLY_MEM_DONE_FLAG);
    }

    bios_io_t io;
    const char *tty_override = early_boot ? "/dev/tty1" : NULL;
    if (bios_io_open_tty(&io, io_mode, fb_dev, tty_override) != 0) {
        if (run_dfd >= 0) close(run_dfd);
        if (proc_dfd >= 0) close(proc_dfd);
        if (early_boot) return 0;
        if (boot_handoff) {
            restore_vt_text_fallback("/dev/tty1");
            return 0;
        }
        fprintf(stderr, "cirno-bios: failed to open display backend\n");
        return 1;
    }

    if (early_boot && run_dfd >= 0) {
        write_pid_file_at(run_dfd, EARLY_PID_NAME);
    }

    /* Re-probe fresh host telemetry right before rendering (all drivers/network/SSH now up!) */
    bool gpu_ready_now = (!early_boot && (!boot_handoff || host_boot_gpu_ready(0)));
    if (boot_handoff) {
        bios_sysinfo_probe(&sys, guest_ram_mb, disk_path, golden_path);
        if (queued_setup && gpu_ready_now) {
            start_post = false;
        }
    }

    bios_state_t st;
    bios_ui_init(&st, &cfg, &sys, start_post);
    bios_ui_set_runtime(&st, &rt);
    uint32_t fb_settle_ms = 0u;
    if (early_boot) {
        st.post_hold_boot   = true;
        st.post_wait_config = true;
    } else if (boot_handoff && start_post) {
        /* If --early-boot already played the real live memory count-up after local-bottom
         * mounted /, don't replay it; otherwise animate cleanly now with live rootfs conf. */
        st.post_elapsed_ms     = early_mem_done ? 500u : 0u;
        st.post_wait_config    = false;
        st.post_hold_boot      = !gpu_ready_now;
        st.post_entering_setup = queued_setup;
        if (gpu_ready_now && st.post_delay_sec > 0 && !st.post_wait_key) {
            fb_settle_ms = fb_resync_remaining_ms(fb_dev);
        }
    }

    bios_grid_t grid, prev_grid;
    memset(&prev_grid, 0, sizeof(prev_grid));
    bool first_frame = true;
    uint64_t start_ms      = mono_ms();
    uint64_t last_ms       = start_ms;
    uint64_t last_probe_ms = start_ms;
    int exit_rc = BIOS_EXIT_BOOT;

    while (!g_got_signal && !g_got_handoff && !io.eof) {
        /* Early-boot efifb/simpledrm -> real DRM mode-switch check on ALL screens & progressive POST probe */
        uint64_t t_now = mono_ms();
        if (early_boot && (t_now - start_ms) >= 60000ULL) {
            /* 60s initramfs safety watchdog so rescue prompts are never obscured on rootfs failure */
            break;
        }
        if (t_now - last_probe_ms >= 250ULL) {
            last_probe_ms = t_now;
            bios_io_ensure_raw_tty(&io);
            if (early_boot && !followed_root && proc_dfd >= 0) {
                /* Once run-init switches PID 1 into the real rootfs, follow PID 1 via
                 * pinned proc_dfd ("1/root") so /etc/win98-appliance.conf, /dev, /proc,
                 * /sys, and /var/lib/win98-disks become immediately live! */
                int nr = openat(proc_dfd, "1/root", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
                if (nr >= 0) {
                    struct stat nst;
                    if (fstat(nr, &nst) == 0 && nst.st_dev != orig_root_dev &&
                        faccessat(nr, "etc", F_OK, 0) == 0) {
                        if (fchdir(nr) == 0 && chroot(".") == 0) {
                            followed_root = true;
                            close(proc_dfd);
                            proc_dfd = -1;
                            bios_config_t live_cfg;
                            if (bios_config_load(&live_cfg, conf_path) == 0) {
                                int r_idx = bios_find_item_by_key("WIN98_RAM_MB");
                                if (r_idx >= 0) {
                                    guest_ram_mb = atoi(bios_config_get_value(&live_cfg, r_idx));
                                }
                                st.cfg = live_cfg;
                            }
                            st.post_wait_config = false;
                            st.post_elapsed_ms  = 0u; /* Run real live Award RAM count-up now! */
                            if (run_dfd >= 0) {
                                touch_flag_file_at(run_dfd, EARLY_MEM_DONE_NAME);
                            }
                        }
                    }
                    close(nr);
                }
            }
            if (io.active_mode == BIO_MODE_FB && (!early_boot || followed_root)) {
                if (bios_io_check_fb_reopen(&io, fb_dev)) {
                    first_frame = true;
                }
            }
            if (st.screen == BSCR_POST) {
                if (!early_boot || followed_root) {
                    bios_sysinfo_probe(&st.sys, guest_ram_mb, disk_path, golden_path);
                }
                if (boot_handoff && st.post_hold_boot && host_boot_gpu_ready(t_now - start_ms)) {
                    if (io.active_mode == BIO_MODE_FB && bios_io_check_fb_reopen(&io, fb_dev)) {
                        first_frame = true;
                    }
                    bios_sysinfo_probe(&st.sys, guest_ram_mb, disk_path, golden_path);
                    st.post_hold_boot = false;
                    st.post_ready_ms  = 0u;
                    if (st.post_entering_setup) {
                        st.post_entering_setup = false;
                        st.screen   = BSCR_MAIN;
                        st.main_col = 0;
                        st.main_row = 0;
                    } else if (st.post_delay_sec > 0 && !st.post_wait_key) {
                        fb_settle_ms = fb_resync_remaining_ms(fb_dev);
                    }
                }
            }
        }

        bios_ui_render(&st, &grid);
        if (first_frame || memcmp(&grid, &prev_grid, sizeof(grid)) != 0) {
            bios_io_present(&io, &grid);
            prev_grid   = grid;
            first_frame = false;
        }

        int poll_ms = (st.screen == BSCR_POST) ? 40 : 120;
        bios_key_t key = bios_io_poll_key(&io, poll_ms);
        if (g_got_signal || g_got_handoff || io.eof) break;

        uint64_t now = mono_ms();
        uint32_t dt  = (now >= last_ms) ? (uint32_t)(now - last_ms) : 0u;
        last_ms = now;

        if (early_boot) {
            if (key == BKEY_DEL || key == BKEY_F2 || key == BKEY_F12) {
                st.post_entering_setup = true;
                if (run_dfd >= 0) {
                    touch_flag_file_at(run_dfd, EARLY_SETUP_NAME);
                }
            }
            (void)bios_ui_tick(&st, dt);
            continue;
        }

        bios_action_t act = BACT_NONE;
        if (key != BKEY_NONE) {
            act = bios_ui_handle_key(&st, key);
        }
        if (act == BACT_NONE) {
            if (st.screen == BSCR_POST && !st.post_hold_boot && fb_settle_ms > 0u) {
                /* Keep blinking cursor alive while monitor finishes DVI/DP re-sync from
                 * efifb -> nvidia-drmdrmfb, without burning the user's POST Boot Delay. */
                if (UINT32_MAX - st.post_elapsed_ms >= dt) {
                    st.post_elapsed_ms += dt;
                }
                fb_settle_ms = (dt >= fb_settle_ms) ? 0u : (fb_settle_ms - dt);
            } else {
                act = bios_ui_tick(&st, dt);
            }
        }

        if (act == BACT_BOOT) {
            exit_rc = BIOS_EXIT_BOOT;
            break;
        }
        if (act == BACT_DROP_SHELL) {
            exit_rc = BIOS_EXIT_SHELL;
            break;
        }
        if (act == BACT_SAVE_AND_BOOT) {
            char err[160] = { 0 };
            if (persist_config(&st.cfg, conf_path, err, sizeof(err)) == 0) {
                exit_rc = BIOS_EXIT_BOOT;
                break;
            }
            bios_ui_show_message(&st, "CMOS SAVE FAILED", err, true);
        }
    }

    if (early_boot) {
        if (g_got_handoff) {
            io.preserve_fb_on_close = true;
        }
        if (run_dfd >= 0) {
            remove_own_pid_file_at(run_dfd, EARLY_PID_NAME);
        }
    }
    if (run_dfd >= 0) close(run_dfd);
    if (proc_dfd >= 0) close(proc_dfd);

    bios_io_close(&io);
    if (g_got_signal) {
        return 128 + (int)g_got_signal;
    }
    return exit_rc;
}
