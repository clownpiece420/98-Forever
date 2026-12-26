/*
 * cirno_bios_main.c - CIRNO-9 (⑨-BIOS) CLI, POST & CMOS Setup entry point
 *
 * Exit codes:
 *   0       - Continue normal Win98SE boot (or helper succeeded)
 *   10      - User selected "Drop to Linux Shell"
 *   128+sig - Terminated by signal (SIGINT/SIGTERM/SIGHUP/SIGQUIT)
 *   1       - Error
 */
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
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_CONF_PATH   "/etc/win98-appliance.conf"
#define STAGED_PENDING_PATH "/run/win98-appliance/bios-pending.conf"
#define BIOS_EXIT_BOOT      0
#define BIOS_EXIT_SHELL     10

static volatile sig_atomic_t g_got_signal = 0;

static void on_term_sig(int sig) {
    g_got_signal = sig ? sig : SIGTERM;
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
            int n = bios_item_count();
            for (int i = 0; i < n; i++) {
                if (cfg->dirty[i]) {
                    cfg->present[i]   = true;
                    cfg->dirty[i]     = false;
                    cfg->sanitized[i] = false;
                }
            }
            return 0;
        }
        return hrc;
    }
    return rc;
}

static void print_usage(void) {
    fprintf(stderr,
            "Usage: cirno-bios [--post | --menu] [--tui | --fb] [--conf PATH]\n"
            "       cirno-bios --apply-staged <file> [--conf PATH]\n"
            "       cirno-bios --check-conf [--conf PATH]\n"
            "       cirno-bios --dump-ppm <post|main|boot|cpu|video|input|audio|quirks|backup|media|health|logview|network> <out.ppm> [--conf PATH]\n");
}

int main(int argc, char **argv) {
    const char    *conf_path    = NULL;
    bios_io_mode_t io_mode      = BIO_MODE_AUTO;
    bool           start_post   = false;
    bool           check_conf   = false;
    const char    *staged_path  = NULL;
    const char    *dump_screen  = NULL;
    const char    *dump_out     = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--post") == 0) {
            start_post = true;
        } else if (strcmp(argv[i], "--menu") == 0) {
            start_post = false;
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
    int lrc = bios_config_load(&cfg, conf_path);
    if (lrc != 0) {
        fprintf(stderr, "cirno-bios: warning: could not read %s (%s); using defaults\n",
                conf_path, strerror(-lrc));
        bios_config_init_defaults(&cfg);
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

    const char *fb_dev = getenv("WIN98_FB_DEV");
    bios_io_t io;
    if (bios_io_open(&io, io_mode, fb_dev) != 0) {
        fprintf(stderr, "cirno-bios: failed to open display backend\n");
        return 1;
    }

    bios_state_t st;
    bios_ui_init(&st, &cfg, &sys, start_post);
    bios_ui_set_runtime(&st, &rt);

    bios_grid_t grid, prev_grid;
    memset(&prev_grid, 0, sizeof(prev_grid));
    bool first_frame = true;
    uint64_t last_ms  = mono_ms();
    uint64_t last_probe_ms = last_ms;
    int exit_rc = BIOS_EXIT_BOOT;

    while (!g_got_signal && !io.eof) {
        /* Early-boot simpledrm -> real DRM mode-switch check on ALL screens & progressive POST probe */
        uint64_t t_now = mono_ms();
        if (t_now - last_probe_ms >= 250ULL) {
            last_probe_ms = t_now;
            if (io.active_mode == BIO_MODE_FB && (!io.fb_map || st.screen == BSCR_POST)) {
                if (bios_io_check_fb_reopen(&io, fb_dev)) {
                    first_frame = true;
                }
            }
            if (st.screen == BSCR_POST) {
                bios_sysinfo_probe(&st.sys, guest_ram_mb, disk_path, golden_path);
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
        if (g_got_signal || io.eof) break;

        uint64_t now = mono_ms();
        uint32_t dt  = (now >= last_ms) ? (uint32_t)(now - last_ms) : 0u;
        last_ms = now;

        bios_action_t act = BACT_NONE;
        if (key != BKEY_NONE) {
            act = bios_ui_handle_key(&st, key);
        }
        if (act == BACT_NONE) {
            act = bios_ui_tick(&st, dt);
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

    bios_io_close(&io);
    if (g_got_signal) {
        return 128 + (int)g_got_signal;
    }
    return exit_rc;
}
