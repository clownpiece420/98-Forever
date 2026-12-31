/*
 * bios_ui.c - Pure Award v4.51PG POST & CMOS Setup state machine + 80x25 renderer
 */
#define _POSIX_C_SOURCE 200809L
#include "bios_ui.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* Left-column entries on the 2-column Award Main Menu */
enum {
    LEFT_BOOT = 0,
    LEFT_CPU_KVM,
    LEFT_VIDEO,
    LEFT_INPUT,
    LEFT_AUDIO,
    LEFT_BACKUP,
    LEFT_ITEM_COUNT
};

/* Right-column entries on the 2-column Award Main Menu */
enum {
    RIGHT_PORTAL = 0,
    RIGHT_HEALTH,
    RIGHT_NETWORK,
    RIGHT_OPT_DEFAULTS,
    RIGHT_SAFE_DEFAULTS,
    RIGHT_SHELL,
    RIGHT_SAVE_EXIT,
    RIGHT_EXIT_NOSAVE,
    RIGHT_ITEM_COUNT
};

static const char *const k_right_labels[RIGHT_ITEM_COUNT] = {
    "Portal & GPU Quirks",
    "PC Health & Log Viewer",
    "Network, Wi-Fi & SSH",
    "Load Optimized Defaults",
    "Load Safe (Stage-2) Defaults",
    "Drop to Linux Shell",
    "Save & Exit Setup",
    "Exit Without Saving",
};

static const char *const k_right_help[RIGHT_ITEM_COUNT][2] = {
    { "Tune NVIDIA 550 sync shim, tearing, Steam CEF GPU, bwrap caps,",
      "Xwayland Glamor, CSD frames, icon priority, and debug logging." },
    { "Inspect live CPU/GPU temps, topology, 2MB hugepages, KVM/Stage-3,",
      "and browse debugcon / compositor / session / portal logs on tty1." },
    { "Inspect live Ethernet/Wi-Fi interfaces, LAN IPv4 addresses,",
      "hostname, SSH port 22 listener, and remote management hints." },
    { "Restore high-performance defaults (3072MB RAM, Stage-3, VTD TSC,",
      "2MB Hugepages, SMT CPU pinning, Flat 1:1 mouse, PipeWire 1024)." },
    { "Load maximum-compatibility diagnostic defaults (512MB, 2D VGA,",
      "Stage-2 GTK, PIT timer, 4K pages, PipeWire 2048, verbose logs)." },
    { "Exit CIRNO-9 BIOS to an interactive Linux root/service recovery",
      "shell on this terminal (does not start Windows 98 SE)." },
    { "Write validated changes atomically to CMOS configuration",
      "(/etc/win98-appliance.conf) and boot Windows 98 SE." },
    { "Discard all unsaved edits in this session and immediately",
      "continue booting Windows 98 SE." },
};

static const char *const k_backup_help[2] = {
    "Create, roll back, or delete QCOW2 snapshots, verify disk health,",
    "or one-key restore the immutable Golden Win98SE backup image."
};

static void grid_clear(bios_grid_t *g, uint8_t fg, uint8_t bg) {
    for (int r = 0; r < BIOS_ROWS; r++) {
        for (int c = 0; c < BIOS_COLS; c++) {
            g->cells[r][c].ch = ' ';
            g->cells[r][c].fg = fg;
            g->cells[r][c].bg = bg;
        }
    }
    g->draw_post_sprites = false;
    g->draw_qr = false;
    g->qr_size = 0;
}

static void grid_put_ch(bios_grid_t *g, int r, int c, uint8_t ch, uint8_t fg, uint8_t bg) {
    if (r < 0 || r >= BIOS_ROWS || c < 0 || c >= BIOS_COLS) return;
    g->cells[r][c].ch = ch;
    g->cells[r][c].fg = fg;
    g->cells[r][c].bg = bg;
}

static void grid_puts(bios_grid_t *g, int r, int c, const char *s, uint8_t fg, uint8_t bg) {
    if (!s || r < 0 || r >= BIOS_ROWS) return;
    while (*s && c < BIOS_COLS) {
        if (c >= 0) {
            g->cells[r][c].ch = (uint8_t)*s;
            g->cells[r][c].fg = fg;
            g->cells[r][c].bg = bg;
        }
        c++;
        s++;
    }
}

static void grid_puts_n(bios_grid_t *g, int r, int c, int max_w,
                        const char *s, uint8_t fg, uint8_t bg) {
    if (!s || r < 0 || r >= BIOS_ROWS || max_w <= 0) return;
    int i = 0;
    while (s[i] && i < max_w && (c + i) < BIOS_COLS) {
        if (c + i >= 0) {
            g->cells[r][c + i].ch = (uint8_t)s[i];
            g->cells[r][c + i].fg = fg;
            g->cells[r][c + i].bg = bg;
        }
        i++;
    }
}

static void grid_fill_rect(bios_grid_t *g, int r0, int c0, int h, int w,
                           uint8_t ch, uint8_t fg, uint8_t bg) {
    for (int r = r0; r < r0 + h; r++) {
        for (int c = c0; c < c0 + w; c++) {
            grid_put_ch(g, r, c, ch, fg, bg);
        }
    }
}

static void grid_draw_double_box(bios_grid_t *g, int r0, int c0, int h, int w,
                                 uint8_t fg, uint8_t bg) {
    int r1 = r0 + h - 1;
    int c1 = c0 + w - 1;
    grid_put_ch(g, r0, c0, CP437_DUL, fg, bg);
    grid_put_ch(g, r0, c1, CP437_DUR, fg, bg);
    grid_put_ch(g, r1, c0, CP437_DLL, fg, bg);
    grid_put_ch(g, r1, c1, CP437_DLR, fg, bg);
    for (int c = c0 + 1; c < c1; c++) {
        grid_put_ch(g, r0, c, CP437_DHLINE, fg, bg);
        grid_put_ch(g, r1, c, CP437_DHLINE, fg, bg);
    }
    for (int r = r0 + 1; r < r1; r++) {
        grid_put_ch(g, r, c0, CP437_DVLINE, fg, bg);
        grid_put_ch(g, r, c1, CP437_DVLINE, fg, bg);
    }
}

static void grid_draw_hsep(bios_grid_t *g, int r, int c0, int w, uint8_t fg, uint8_t bg) {
    grid_put_ch(g, r, c0, CP437_DVL, fg, bg);
    for (int c = c0 + 1; c < c0 + w - 1; c++) {
        grid_put_ch(g, r, c, CP437_HLINE, fg, bg);
    }
    grid_put_ch(g, r, c0 + w - 1, CP437_DVR, fg, bg);
}

static void parse_post_delay(const bios_config_t *cfg, int *delay_sec, bool *wait_key) {
    *delay_sec = 5;
    *wait_key  = false;
    int idx = bios_find_item_by_key("WIN98_BIOS_POST_DELAY");
    if (idx < 0) return;
    const char *v = bios_config_get_value(cfg, idx);
    if (strcmp(v, "wait") == 0) {
        *delay_sec = -1;
        *wait_key  = true;
    } else {
        int s = atoi(v);
        if (s < 0) s = 0;
        if (s > 30) s = 30;
        *delay_sec = s;
    }
}

static const bios_backup_ops_t *get_backup_ops(const bios_state_t *st) {
    return st->rt.backup_ops ? st->rt.backup_ops : bios_backup_default_ops();
}

static const char *get_disk_path(const bios_state_t *st) {
    return (st->rt.disk_path && st->rt.disk_path[0])
               ? st->rt.disk_path
               : "/var/lib/win98-disks/win98.qcow2";
}

static const char *get_golden_path(const bios_state_t *st) {
    return (st->rt.golden_path && st->rt.golden_path[0])
               ? st->rt.golden_path
               : "/var/lib/win98-disks/win98-golden.qcow2.bak";
}

static const char *get_resync_path(const bios_state_t *st) {
    return (st->rt.resync_flag_path && st->rt.resync_flag_path[0])
               ? st->rt.resync_flag_path
               : "/var/lib/win98-disks/.portal-resync-needed";
}

static const char *get_log_dir(const bios_state_t *st) {
    return (st->rt.log_dir && st->rt.log_dir[0])
               ? st->rt.log_dir
               : "/var/log/win98-appliance";
}

void bios_ui_init(bios_state_t *st, const bios_config_t *loaded_cfg,
                  const bios_sysinfo_t *sys, bool start_in_post) {
    memset(st, 0, sizeof(*st));
    if (loaded_cfg) {
        st->cfg          = *loaded_cfg;
        st->snapshot_cfg = *loaded_cfg;
    } else {
        bios_config_init_defaults(&st->cfg);
        st->snapshot_cfg = st->cfg;
    }
    if (sys) {
        st->sys = *sys;
    }
    parse_post_delay(&st->cfg, &st->post_delay_sec, &st->post_wait_key);
    st->screen        = start_in_post ? BSCR_POST : BSCR_MAIN;
    st->return_screen = BSCR_MAIN;
}

void bios_ui_set_runtime(bios_state_t *st, const bios_runtime_ctx_t *rt) {
    if (!st) return;
    if (rt) {
        st->rt = *rt;
    } else {
        memset(&st->rt, 0, sizeof(st->rt));
    }
}

void bios_ui_show_message(bios_state_t *st, const char *title,
                          const char *body, bool is_error) {
    if (st->screen != BSCR_MESSAGE) {
        /* Preserve return_screen already captured by BSCR_CONFIRM_* (e.g. F10 from BSCR_CATEGORY!) */
        if (st->screen == BSCR_CONFIRM_SAVE || st->screen == BSCR_CONFIRM_DISCARD ||
            st->screen == BSCR_CONFIRM_OPTIMIZED || st->screen == BSCR_CONFIRM_SAFE) {
            if (st->return_screen != BSCR_CATEGORY && st->return_screen != BSCR_MAIN) {
                st->return_screen = BSCR_MAIN;
            }
        } else if (st->screen == BSCR_CONFIRM_SNAP_APPLY ||
                   st->screen == BSCR_CONFIRM_SNAP_DEL ||
                   st->screen == BSCR_CONFIRM_GOLDEN) {
            st->return_screen = BSCR_BACKUP;
        } else {
            st->return_screen = st->screen;
        }
    }
    snprintf(st->msg_title, sizeof(st->msg_title), "%s", title ? title : "Notice");
    snprintf(st->msg_body, sizeof(st->msg_body), "%s", body ? body : "");
    st->msg_is_error = is_error;
    st->screen       = BSCR_MESSAGE;
}

static void refresh_backups(bios_state_t *st) {
    const bios_backup_ops_t *ops = get_backup_ops(st);
    if (ops && ops->list) {
        (void)ops->list(get_disk_path(st), get_golden_path(st), &st->backups);
    }
    if (st->backup_cursor >= st->backups.count) {
        st->backup_cursor = (st->backups.count > 0) ? (st->backups.count - 1) : 0;
    }
    if (st->backup_cursor < 0) st->backup_cursor = 0;
    const int vis = 10;
    int max_scroll = (st->backups.count > vis) ? (st->backups.count - vis) : 0;
    if (st->backup_scroll > max_scroll) st->backup_scroll = max_scroll;
    if (st->backup_scroll > st->backup_cursor) st->backup_scroll = st->backup_cursor;
    if (st->backup_scroll < 0) st->backup_scroll = 0;
    struct stat dst;
    if (stat(get_disk_path(st), &dst) == 0 && S_ISREG(dst.st_mode)) {
        st->sys.disk_size_mb = (uint64_t)dst.st_size / (1024ULL * 1024ULL);
    }
}

void bios_ui_open_backup(bios_state_t *st) {
    st->backup_cursor        = 0;
    st->backup_scroll        = 0;
    st->backup_status[0]     = '\0';
    st->backup_status_err    = false;
    refresh_backups(st);
    st->screen = BSCR_BACKUP;
}

static void load_log_tab(bios_state_t *st, int tab) {
    if (tab < 0) tab = 0;
    if (tab >= BIOS_LOG_TAB_COUNT) tab = BIOS_LOG_TAB_COUNT - 1;
    st->log_tab = tab;
    if (st->rt.log_load) {
        (void)st->rt.log_load(get_log_dir(st), tab, &st->log_buf);
    } else {
        char path[320];
        snprintf(path, sizeof(path), "%s/%s", get_log_dir(st), bios_log_tab_filename(tab));
        (void)bios_log_load_tail(path, &st->log_buf);
    }
    /* Auto-scroll to bottom (most recent log entries) */
    const int view_rows = 15;
    st->log_scroll = (st->log_buf.count > view_rows) ? (st->log_buf.count - view_rows) : 0;
}

void bios_ui_open_logview(bios_state_t *st, int tab) {
    load_log_tab(st, tab);
    st->screen = BSCR_LOGVIEW;
}

void bios_ui_open_media_picker(bios_state_t *st, int item_idx) {
    const bios_item_spec_t *it = bios_get_item(item_idx);
    if (!it || it->kind == BIOS_KIND_ENUM) return;
    st->media_item_idx = item_idx;
    st->media_cursor   = 0;
    st->media_scroll   = 0;
    if (st->rt.media_scan) {
        (void)st->rt.media_scan(it->kind, &st->media_list);
    } else {
        (void)bios_media_scan(NULL, 0, it->kind, &st->media_list);
    }
    const char *cur = bios_config_get_value(&st->cfg, item_idx);
    for (int i = 0; i < st->media_list.count; i++) {
        if (strcmp(st->media_list.entries[i].path, cur) == 0) {
            st->media_cursor = i;
            break;
        }
    }
    if (st->media_cursor >= 13) st->media_scroll = st->media_cursor - 12;
    st->screen = BSCR_MEDIA;
}

static void run_quick_snapshot(bios_state_t *st) {
    const bios_backup_ops_t *ops = get_backup_ops(st);
    char tag[48], msg[160] = { 0 };
    bios_backup_make_auto_tag(tag, sizeof(tag));
    if (!ops || !ops->create_snap) {
        bios_ui_show_message(st, "QUICK SNAPSHOT FAILED", "Backup engine unavailable", true);
        return;
    }
    int rc = ops->create_snap(get_disk_path(st), tag, msg, sizeof(msg));
    if (rc == 0) {
        bios_ui_show_message(st, "F9 QUICK SNAPSHOT SAVED", msg, false);
    } else {
        bios_ui_show_message(st, "QUICK SNAPSHOT FAILED", msg, true);
    }
}

bios_action_t bios_ui_tick(bios_state_t *st, uint32_t dt_ms) {
    if (st->screen != BSCR_POST) return BACT_NONE;
    if (UINT32_MAX - st->post_elapsed_ms < dt_ms) {
        st->post_elapsed_ms = UINT32_MAX;
    } else {
        st->post_elapsed_ms += dt_ms;
    }
    if (st->post_hold_boot) return BACT_NONE;
    if (UINT32_MAX - st->post_ready_ms < dt_ms) {
        st->post_ready_ms = UINT32_MAX;
    } else {
        st->post_ready_ms += dt_ms;
    }
    if (st->post_wait_key) return BACT_NONE;
    uint32_t target_ms = (st->post_delay_sec <= 0)
                             ? 450u
                             : (uint32_t)st->post_delay_sec * 1000u;
    if (st->post_ready_ms >= target_ms) {
        return BACT_BOOT;
    }
    return BACT_NONE;
}

static bios_action_t handle_key_post(bios_state_t *st, bios_key_t key) {
    switch (key) {
    case BKEY_DEL:
    case BKEY_F2:
    case BKEY_F12:
        if (st->post_hold_boot) {
            /* Queue Setup until host GPU/network/storage finish loading (no mid-Setup flash!) */
            st->post_entering_setup = true;
            return BACT_NONE;
        }
        st->screen   = BSCR_MAIN;
        st->main_col = 0;
        st->main_row = 0;
        return BACT_NONE;
    case BKEY_ENTER:
    case BKEY_SPACE:
    case BKEY_ESC:
        if (st->post_hold_boot) return BACT_NONE;
        return BACT_BOOT;
    default:
        if (!st->post_hold_boot && st->post_wait_key && key != BKEY_NONE) {
            return BACT_BOOT;
        }
        return BACT_NONE;
    }
}

static bios_action_t handle_key_main(bios_state_t *st, bios_key_t key) {
    int left_n  = LEFT_ITEM_COUNT;
    int right_n = RIGHT_ITEM_COUNT;
    int cur_max = (st->main_col == 0) ? left_n : right_n;

    switch (key) {
    case BKEY_UP:
        st->main_row = (st->main_row - 1 + cur_max) % cur_max;
        return BACT_NONE;
    case BKEY_DOWN:
        st->main_row = (st->main_row + 1) % cur_max;
        return BACT_NONE;
    case BKEY_LEFT:
    case BKEY_RIGHT:
        st->main_col = 1 - st->main_col;
        cur_max = (st->main_col == 0) ? left_n : right_n;
        if (st->main_row >= cur_max) st->main_row = cur_max - 1;
        return BACT_NONE;
    case BKEY_F9:
        run_quick_snapshot(st);
        return BACT_NONE;
    case BKEY_F10:
        st->return_screen = BSCR_MAIN;
        st->screen = BSCR_CONFIRM_SAVE;
        return BACT_NONE;
    case BKEY_ESC:
    case BKEY_Q:
        if (bios_config_is_dirty(&st->cfg)) {
            st->return_screen = BSCR_MAIN;
            st->screen = BSCR_CONFIRM_DISCARD;
            return BACT_NONE;
        }
        return BACT_BOOT;
    case BKEY_ENTER:
    case BKEY_SPACE:
        if (st->main_col == 0) {
            if (st->main_row == LEFT_BACKUP) {
                bios_ui_open_backup(st);
                return BACT_NONE;
            }
            st->active_cat = (bios_cat_t)st->main_row;
            st->cat_cursor = 0;
            st->cat_scroll = 0;
            st->screen     = BSCR_CATEGORY;
            return BACT_NONE;
        }
        switch (st->main_row) {
        case RIGHT_PORTAL:
            st->active_cat = BIOS_CAT_PORTAL;
            st->cat_cursor = 0;
            st->cat_scroll = 0;
            st->screen     = BSCR_CATEGORY;
            return BACT_NONE;
        case RIGHT_HEALTH:
            st->screen = BSCR_HEALTH;
            return BACT_NONE;
        case RIGHT_NETWORK:
            st->screen = BSCR_NETWORK;
            return BACT_NONE;
        case RIGHT_OPT_DEFAULTS:
            st->return_screen = BSCR_MAIN;
            st->screen = BSCR_CONFIRM_OPTIMIZED;
            return BACT_NONE;
        case RIGHT_SAFE_DEFAULTS:
            st->return_screen = BSCR_MAIN;
            st->screen = BSCR_CONFIRM_SAFE;
            return BACT_NONE;
        case RIGHT_SHELL:
            return BACT_DROP_SHELL;
        case RIGHT_SAVE_EXIT:
            st->return_screen = BSCR_MAIN;
            st->screen = BSCR_CONFIRM_SAVE;
            return BACT_NONE;
        case RIGHT_EXIT_NOSAVE:
            if (bios_config_is_dirty(&st->cfg)) {
                st->return_screen = BSCR_MAIN;
                st->screen = BSCR_CONFIRM_DISCARD;
                return BACT_NONE;
            }
            return BACT_BOOT;
        default:
            return BACT_NONE;
        }
    default:
        return BACT_NONE;
    }
}

static bios_action_t handle_key_category(bios_state_t *st, bios_key_t key) {
    int idxs[BIOS_MAX_ITEMS];
    int n = bios_items_in_category(st->active_cat, idxs, BIOS_MAX_ITEMS);
    if (n <= 0) {
        st->screen = BSCR_MAIN;
        return BACT_NONE;
    }
    if (st->cat_cursor < 0) st->cat_cursor = 0;
    if (st->cat_cursor >= n) st->cat_cursor = n - 1;
    int item_idx = idxs[st->cat_cursor];
    const bios_item_spec_t *it = bios_get_item(item_idx);

    switch (key) {
    case BKEY_UP:
        st->cat_cursor = (st->cat_cursor - 1 + n) % n;
        break;
    case BKEY_DOWN:
        st->cat_cursor = (st->cat_cursor + 1) % n;
        break;
    case BKEY_ENTER:
    case BKEY_SPACE:
        if (it && it->kind != BIOS_KIND_ENUM) {
            bios_ui_open_media_picker(st, item_idx);
            return BACT_NONE;
        }
        bios_config_cycle(&st->cfg, item_idx, +1);
        return BACT_NONE;
    case BKEY_RIGHT:
    case BKEY_PLUS:
    case BKEY_PGDN:
        if (it && it->kind != BIOS_KIND_ENUM) {
            bios_ui_open_media_picker(st, item_idx);
            return BACT_NONE;
        }
        bios_config_cycle(&st->cfg, item_idx, +1);
        return BACT_NONE;
    case BKEY_LEFT:
    case BKEY_MINUS:
    case BKEY_PGUP:
    case BKEY_DEL:
    case BKEY_BACKSPACE:
        if (it && it->kind != BIOS_KIND_ENUM) {
            (void)bios_config_set_path(&st->cfg, item_idx, "");
            return BACT_NONE;
        }
        if (key == BKEY_LEFT || key == BKEY_MINUS || key == BKEY_PGUP) {
            bios_config_cycle(&st->cfg, item_idx, -1);
        }
        return BACT_NONE;
    case BKEY_F5:
        for (int i = 0; i < n; i++) {
            int k = idxs[i];
            st->cfg.val_idx[k]   = st->snapshot_cfg.val_idx[k];
            st->cfg.custom[k]    = st->snapshot_cfg.custom[k];
            st->cfg.sanitized[k] = st->snapshot_cfg.sanitized[k];
            st->cfg.dirty[k]     = st->snapshot_cfg.dirty[k];
            memcpy(st->cfg.custom_raw[k], st->snapshot_cfg.custom_raw[k],
                   sizeof(st->cfg.custom_raw[k]));
        }
        return BACT_NONE;
    case BKEY_F7:
        for (int i = 0; i < n; i++) {
            const bios_item_spec_t *ci = bios_get_item(idxs[i]);
            if (!ci) continue;
            if (ci->kind == BIOS_KIND_ENUM) {
                bios_config_set_idx(&st->cfg, idxs[i], ci->default_idx);
            } else {
                (void)bios_config_set_path(&st->cfg, idxs[i], "");
            }
        }
        return BACT_NONE;
    case BKEY_F10:
        st->return_screen = BSCR_CATEGORY;
        st->screen = BSCR_CONFIRM_SAVE;
        return BACT_NONE;
    case BKEY_ESC:
        st->screen = BSCR_MAIN;
        return BACT_NONE;
    default:
        return BACT_NONE;
    }

    /* Maintain 12-row scroll window */
    const int visible = 12;
    if (st->cat_cursor < st->cat_scroll) st->cat_scroll = st->cat_cursor;
    if (st->cat_cursor >= st->cat_scroll + visible) st->cat_scroll = st->cat_cursor - visible + 1;
    return BACT_NONE;
}

static bios_action_t handle_key_media(bios_state_t *st, bios_key_t key) {
    int n = st->media_list.count;
    if (n <= 0) {
        st->screen = BSCR_CATEGORY;
        return BACT_NONE;
    }
    const int vis = 13;
    switch (key) {
    case BKEY_UP:
        st->media_cursor = (st->media_cursor - 1 + n) % n;
        break;
    case BKEY_DOWN:
        st->media_cursor = (st->media_cursor + 1) % n;
        break;
    case BKEY_PGUP:
        st->media_cursor -= vis;
        if (st->media_cursor < 0) st->media_cursor = 0;
        break;
    case BKEY_PGDN:
        st->media_cursor += vis;
        if (st->media_cursor >= n) st->media_cursor = n - 1;
        break;
    case BKEY_HOME:
        st->media_cursor = 0;
        break;
    case BKEY_END:
        st->media_cursor = n - 1;
        break;
    case BKEY_ENTER:
    case BKEY_SPACE:
        (void)bios_config_set_path(&st->cfg, st->media_item_idx,
                                   st->media_list.entries[st->media_cursor].path);
        st->screen = BSCR_CATEGORY;
        return BACT_NONE;
    case BKEY_ESC:
        st->screen = BSCR_CATEGORY;
        return BACT_NONE;
    default:
        return BACT_NONE;
    }

    if (st->media_cursor < st->media_scroll) st->media_scroll = st->media_cursor;
    if (st->media_cursor >= st->media_scroll + vis) st->media_scroll = st->media_cursor - vis + 1;
    return BACT_NONE;
}

static bios_action_t handle_key_backup(bios_state_t *st, bios_key_t key) {
    const bios_backup_ops_t *ops = get_backup_ops(st);
    const int vis = 10;
    int n = st->backups.count;

    switch (key) {
    case BKEY_UP:
        if (n > 0) st->backup_cursor = (st->backup_cursor - 1 + n) % n;
        break;
    case BKEY_DOWN:
        if (n > 0) st->backup_cursor = (st->backup_cursor + 1) % n;
        break;
    case BKEY_C:
    case BKEY_F9: {
        char tag[48], msg[160] = { 0 };
        bios_backup_make_auto_tag(tag, sizeof(tag));
        int rc = (ops && ops->create_snap)
                     ? ops->create_snap(get_disk_path(st), tag, msg, sizeof(msg))
                     : -ENOSYS;
        snprintf(st->backup_status, sizeof(st->backup_status), "%.79s", msg);
        st->backup_status_err = (rc != 0);
        refresh_backups(st);
        return BACT_NONE;
    }
    case BKEY_R:
    case BKEY_ENTER:
        if (n > 0 && st->backup_cursor >= 0 && st->backup_cursor < n) {
            st->return_screen = BSCR_BACKUP;
            st->screen        = BSCR_CONFIRM_SNAP_APPLY;
        } else {
            snprintf(st->backup_status, sizeof(st->backup_status),
                     "No snapshot selected. Press [C] to create one.");
            st->backup_status_err = true;
        }
        return BACT_NONE;
    case BKEY_D:
    case BKEY_DEL:
        if (n > 0 && st->backup_cursor >= 0 && st->backup_cursor < n) {
            st->return_screen = BSCR_BACKUP;
            st->screen        = BSCR_CONFIRM_SNAP_DEL;
        } else {
            snprintf(st->backup_status, sizeof(st->backup_status), "No snapshot selected to delete.");
            st->backup_status_err = true;
        }
        return BACT_NONE;
    case BKEY_G:
        if (!st->backups.golden_exists) {
            snprintf(st->backup_status, sizeof(st->backup_status),
                     "Golden image not sealed yet (run 'win98-ctl finish-install').");
            st->backup_status_err = true;
            return BACT_NONE;
        }
        st->return_screen = BSCR_BACKUP;
        st->screen        = BSCR_CONFIRM_GOLDEN;
        return BACT_NONE;
    case BKEY_K: {
        char msg[160] = { 0 };
        int rc = (ops && ops->check_disk)
                     ? ops->check_disk(get_disk_path(st), msg, sizeof(msg))
                     : -ENOSYS;
        snprintf(st->backup_status, sizeof(st->backup_status), "%.79s", msg);
        st->backup_status_err = (rc != 0);
        return BACT_NONE;
    }
    case BKEY_ESC:
        st->screen = BSCR_MAIN;
        return BACT_NONE;
    default:
        return BACT_NONE;
    }

    if (st->backup_cursor < st->backup_scroll) st->backup_scroll = st->backup_cursor;
    if (st->backup_cursor >= st->backup_scroll + vis) st->backup_scroll = st->backup_cursor - vis + 1;
    return BACT_NONE;
}

static int run_helper_capture(char *const argv[], char *out, size_t out_sz) {
    int pfd[2];
    if (pipe(pfd) != 0) return -errno;
    pid_t pid = fork();
    if (pid < 0) {
        int e = errno;
        close(pfd[0]);
        close(pfd[1]);
        return -e;
    }
    if (pid == 0) {
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            if (dn > 2) close(dn);
        }
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[0]);
        close(pfd[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);
    size_t pos = 0;
    while (pos + 1 < out_sz) {
        ssize_t r = read(pfd[0], out + pos, out_sz - 1 - pos);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        pos += (size_t)r;
    }
    out[pos] = '\0';
    close(pfd[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -errno;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 128;
}

static void ui_json_str(const char *json, const char *key, char *out, size_t out_sz) {
    if (!json || !key || !out || out_sz == 0) return;
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == ':' || *p == '\n' || *p == '\r') p++;
    if (*p != '"') return;
    p++;
    size_t n = 0;
    while (*p && *p != '"' && n + 1 < out_sz) {
        if (*p == '\\' && p[1]) p++;
        out[n++] = *p++;
    }
    out[n] = '\0';
}

static bool ui_json_bool(const char *json, const char *key) {
    if (!json || !key) return false;
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == ':' || *p == '\n' || *p == '\r') p++;
    return strncmp(p, "true", 4) == 0;
}

static int default_upload_crash(const char *log_dir, bios_qr_result_t *out) {
    memset(out, 0, sizeof(*out));
    if (access("/usr/local/bin/win98-crash-report", X_OK) != 0) {
        snprintf(out->error_msg, sizeof(out->error_msg),
                 "/usr/local/bin/win98-crash-report is not installed");
        return -ENOENT;
    }
    char *argv[] = {
        "/usr/local/bin/win98-crash-report", "upload", "--matrix",
        "--log-dir", (char *)(log_dir && log_dir[0] ? log_dir : "/var/log/win98-appliance"),
        NULL
    };
    char *buf = calloc(1, 16384);
    if (!buf) {
        snprintf(out->error_msg, sizeof(out->error_msg), "Out of memory");
        return -ENOMEM;
    }
    int rc = run_helper_capture(argv, buf, 16384);
    if (rc != 0) {
        const char *last = buf;
        for (char *p = buf; *p; p++) {
            if (*p == '\n' && p[1]) last = p + 1;
        }
        snprintf(out->error_msg, sizeof(out->error_msg),
                 "Upload failed (rc=%d): %.80s", rc, last);
        free(buf);
        return -EIO;
    }
    int qr_row = 0;
    bool reading_qr = false;
    char *savep = NULL;
    for (char *ln = strtok_r(buf, "\r\n", &savep); ln; ln = strtok_r(NULL, "\r\n", &savep)) {
        if (reading_qr && qr_row < (int)out->qr_size && qr_row < BIOS_QR_MAX_SIZE) {
            for (int c = 0; c < (int)out->qr_size && ln[c]; c++) {
                out->qr_bits[qr_row][c] = (ln[c] == '1') ? 1u : 0u;
            }
            qr_row++;
        } else if (strncmp(ln, "PASTE_URL=", 10) == 0) {
            snprintf(out->paste_url, sizeof(out->paste_url), "%.95s", ln + 10);
        } else if (strncmp(ln, "PROVIDER=", 9) == 0) {
            snprintf(out->provider, sizeof(out->provider), "%.31s", ln + 9);
        } else if (strncmp(ln, "ISSUE_URL=", 10) == 0) {
            snprintf(out->issue_url, sizeof(out->issue_url), "%.383s", ln + 10);
        } else if (strncmp(ln, "ZIP_PATH=", 9) == 0) {
            snprintf(out->zip_path, sizeof(out->zip_path), "%.159s", ln + 9);
        } else if (strncmp(ln, "SIGNATURE=", 10) == 0) {
            snprintf(out->signature, sizeof(out->signature), "%.63s", ln + 10);
        } else if (strncmp(ln, "QR_SIZE=", 8) == 0) {
            int sz = atoi(ln + 8);
            if (sz >= 21 && sz <= BIOS_QR_MAX_SIZE) {
                out->qr_size = (uint8_t)sz;
                reading_qr = true;
                qr_row = 0;
            }
        }
    }
    free(buf);
    if (out->qr_size >= 21 && qr_row == (int)out->qr_size && out->issue_url[0]) {
        out->ok = true;
        return 0;
    }
    snprintf(out->error_msg, sizeof(out->error_msg), "Invalid QR payload from win98-crash-report");
    return -EIO;
}

static int default_check_update(char *msg_buf, size_t msg_sz, bool *avail_out,
                                char *latest_out, size_t latest_sz) {
    if (avail_out) *avail_out = false;
    if (latest_out && latest_sz > 0) latest_out[0] = '\0';
    if (access("/usr/local/bin/win98-updater", X_OK) != 0) {
        snprintf(msg_buf, msg_sz, "win98-updater is not installed.");
        return -ENOENT;
    }
    char *argv[] = { "/usr/local/bin/win98-updater", "check", "--json", NULL };
    char buf[4096];
    int rc = run_helper_capture(argv, buf, sizeof(buf));
    if (rc != 0 && buf[0] != '{') {
        snprintf(msg_buf, msg_sz, "Update check failed (check network).");
        return -EIO;
    }
    if (ui_json_bool(buf, "offline")) {
        char err[64] = { 0 };
        ui_json_str(buf, "error", err, sizeof(err));
        snprintf(msg_buf, msg_sz, "Offline: %.60s", err[0] ? err : "cannot reach GitHub");
        return -EHOSTUNREACH;
    }
    bool avail = ui_json_bool(buf, "update_available");
    char inst[24] = { 0 }, lat[24] = { 0 };
    ui_json_str(buf, "installed", inst, sizeof(inst));
    ui_json_str(buf, "latest", lat, sizeof(lat));
    if (avail_out) *avail_out = avail;
    if (latest_out && latest_sz > 0) snprintf(latest_out, latest_sz, "%s", lat);
    if (avail) {
        snprintf(msg_buf, msg_sz, "Update v%s available! (installed v%s) Press [I] to install.",
                 lat, inst[0] ? inst : "?");
    } else {
        snprintf(msg_buf, msg_sz, "Up to date: 98-Forever v%s is the latest release.",
                 inst[0] ? inst : (lat[0] ? lat : "1.0.0"));
    }
    return 0;
}

static int default_apply_update(char *msg_buf, size_t msg_sz) {
    char *argv[] = {
        "/usr/bin/sudo", "-n", "/usr/local/bin/win98-ctl",
        "update", "--yes", "--no-restart", NULL
    };
    char buf[8192];
    int rc = run_helper_capture(argv, buf, sizeof(buf));
    if (rc == 0) {
        snprintf(msg_buf, msg_sz, "Update installed & QCOW2 snapshotted! Exit BIOS to boot.");
        return 0;
    }
    const char *last = buf;
    for (char *p = buf; *p; p++) {
        if (*p == '\n' && p[1]) last = p + 1;
    }
    snprintf(msg_buf, msg_sz, "Update failed (rc=%d): %.50s", rc, last);
    return -EIO;
}

static bios_action_t handle_key_logview(bios_state_t *st, bios_key_t key) {
    const int vis = 15;
    int max_scroll = (st->log_buf.count > vis) ? (st->log_buf.count - vis) : 0;

    switch (key) {
    case BKEY_1: load_log_tab(st, 0); return BACT_NONE;
    case BKEY_2: load_log_tab(st, 1); return BACT_NONE;
    case BKEY_3: load_log_tab(st, 2); return BACT_NONE;
    case BKEY_4: load_log_tab(st, 3); return BACT_NONE;
    case BKEY_5: load_log_tab(st, 4); return BACT_NONE;
    case BKEY_TAB:
    case BKEY_RIGHT:
        load_log_tab(st, (st->log_tab + 1) % BIOS_LOG_TAB_COUNT);
        return BACT_NONE;
    case BKEY_LEFT:
        load_log_tab(st, (st->log_tab - 1 + BIOS_LOG_TAB_COUNT) % BIOS_LOG_TAB_COUNT);
        return BACT_NONE;
    case BKEY_R:
        load_log_tab(st, st->log_tab);
        return BACT_NONE;
    case BKEY_U:
        st->return_screen = BSCR_LOGVIEW;
        st->screen        = BSCR_CONFIRM_UPLOAD;
        return BACT_NONE;
    case BKEY_UP:
        if (st->log_scroll > 0) st->log_scroll--;
        return BACT_NONE;
    case BKEY_DOWN:
        if (st->log_scroll < max_scroll) st->log_scroll++;
        return BACT_NONE;
    case BKEY_PGUP:
        st->log_scroll -= vis;
        if (st->log_scroll < 0) st->log_scroll = 0;
        return BACT_NONE;
    case BKEY_PGDN:
        st->log_scroll += vis;
        if (st->log_scroll > max_scroll) st->log_scroll = max_scroll;
        return BACT_NONE;
    case BKEY_HOME:
        st->log_scroll = 0;
        return BACT_NONE;
    case BKEY_END:
        st->log_scroll = max_scroll;
        return BACT_NONE;
    case BKEY_ESC:
    case BKEY_Q:
        st->screen = BSCR_HEALTH;
        return BACT_NONE;
    default:
        return BACT_NONE;
    }
}

bios_action_t bios_ui_handle_key(bios_state_t *st, bios_key_t key) {
    if (key == BKEY_NONE) return BACT_NONE;
    const bios_backup_ops_t *ops = get_backup_ops(st);

    switch (st->screen) {
    case BSCR_POST:
        return handle_key_post(st, key);
    case BSCR_MAIN:
        return handle_key_main(st, key);
    case BSCR_CATEGORY:
        return handle_key_category(st, key);
    case BSCR_MEDIA:
        return handle_key_media(st, key);
    case BSCR_BACKUP:
        return handle_key_backup(st, key);
    case BSCR_HEALTH:
        if (key == BKEY_L || key == BKEY_ENTER || key == BKEY_SPACE) {
            bios_ui_open_logview(st, 0);
        } else if (key == BKEY_U) {
            st->return_screen = BSCR_HEALTH;
            st->screen        = BSCR_CONFIRM_UPLOAD;
        } else if (key == BKEY_ESC || key == BKEY_Q) {
            st->screen = BSCR_MAIN;
        }
        return BACT_NONE;
    case BSCR_LOGVIEW:
        return handle_key_logview(st, key);
    case BSCR_CRASH_QR:
        if (key == BKEY_ESC || key == BKEY_ENTER || key == BKEY_SPACE || key == BKEY_Q) {
            st->screen = (st->return_screen == BSCR_LOGVIEW) ? BSCR_LOGVIEW : BSCR_HEALTH;
        }
        return BACT_NONE;
    case BSCR_NETWORK:
        if (key == BKEY_R) {
            int ram_idx = bios_find_item_by_key("WIN98_RAM_MB");
            int rmb = (ram_idx >= 0) ? atoi(bios_config_get_value(&st->cfg, ram_idx)) : 3072;
            if (st->rt.refresh_sysinfo) {
                st->rt.refresh_sysinfo(&st->sys, rmb, get_disk_path(st), get_golden_path(st));
            } else {
                bios_sysinfo_probe(&st->sys, rmb, get_disk_path(st), get_golden_path(st));
            }
            snprintf(st->net_status, sizeof(st->net_status), "Network status refreshed.");
            st->net_status_err = false;
        } else if (key == BKEY_U) {
            char msg[128] = { 0 };
            char lat[24]  = { 0 };
            bool avail    = false;
            int rc = st->rt.check_update
                         ? st->rt.check_update(msg, sizeof(msg), &avail, lat, sizeof(lat))
                         : default_check_update(msg, sizeof(msg), &avail, lat, sizeof(lat));
            snprintf(st->net_status, sizeof(st->net_status), "%.79s", msg);
            st->net_status_err = (rc != 0);
            if (rc == 0) {
                st->sys.update_available = avail;
                if (lat[0]) snprintf(st->sys.update_latest, sizeof(st->sys.update_latest), "%.23s", lat);
            }
        } else if (key == BKEY_I) {
            if (st->sys.update_available) {
                st->return_screen = BSCR_NETWORK;
                st->screen        = BSCR_CONFIRM_UPDATE;
            } else {
                snprintf(st->net_status, sizeof(st->net_status),
                         "No pending update. Press [U] to check GitHub Releases first.");
                st->net_status_err = false;
            }
        } else if (key == BKEY_ESC || key == BKEY_ENTER || key == BKEY_SPACE || key == BKEY_Q) {
            st->screen = BSCR_MAIN;
        }
        return BACT_NONE;
    case BSCR_CONFIRM_SAVE:
        if (key == BKEY_Y || key == BKEY_ENTER) return BACT_SAVE_AND_BOOT;
        if (key == BKEY_N || key == BKEY_ESC) st->screen = st->return_screen;
        return BACT_NONE;
    case BSCR_CONFIRM_DISCARD:
        if (key == BKEY_Y || key == BKEY_ENTER) {
            st->cfg = st->snapshot_cfg;
            return BACT_BOOT;
        }
        if (key == BKEY_N || key == BKEY_ESC) st->screen = st->return_screen;
        return BACT_NONE;
    case BSCR_CONFIRM_OPTIMIZED:
        if (key == BKEY_Y || key == BKEY_ENTER) {
            bios_config_load_optimized(&st->cfg);
            st->screen = st->return_screen;
        } else if (key == BKEY_N || key == BKEY_ESC) {
            st->screen = st->return_screen;
        }
        return BACT_NONE;
    case BSCR_CONFIRM_SAFE:
        if (key == BKEY_Y || key == BKEY_ENTER) {
            bios_config_load_safe(&st->cfg);
            st->screen = st->return_screen;
        } else if (key == BKEY_N || key == BKEY_ESC) {
            st->screen = st->return_screen;
        }
        return BACT_NONE;
    case BSCR_CONFIRM_SNAP_APPLY:
        if (key == BKEY_Y || key == BKEY_ENTER) {
            char msg[160] = { 0 };
            int rc = -EINVAL;
            if (st->backup_cursor >= 0 && st->backup_cursor < st->backups.count &&
                ops && ops->apply_snap) {
                rc = ops->apply_snap(get_disk_path(st),
                                     st->backups.entries[st->backup_cursor].tag,
                                     msg, sizeof(msg));
            }
            snprintf(st->backup_status, sizeof(st->backup_status), "%.79s", msg);
            st->backup_status_err = (rc != 0);
            refresh_backups(st);
            st->screen = BSCR_BACKUP;
        } else if (key == BKEY_N || key == BKEY_ESC) {
            st->screen = BSCR_BACKUP;
        }
        return BACT_NONE;
    case BSCR_CONFIRM_SNAP_DEL:
        if (key == BKEY_Y || key == BKEY_ENTER) {
            char msg[160] = { 0 };
            int rc = -EINVAL;
            if (st->backup_cursor >= 0 && st->backup_cursor < st->backups.count &&
                ops && ops->delete_snap) {
                rc = ops->delete_snap(get_disk_path(st),
                                      st->backups.entries[st->backup_cursor].tag,
                                      msg, sizeof(msg));
            }
            snprintf(st->backup_status, sizeof(st->backup_status), "%.79s", msg);
            st->backup_status_err = (rc != 0);
            refresh_backups(st);
            st->screen = BSCR_BACKUP;
        } else if (key == BKEY_N || key == BKEY_ESC) {
            st->screen = BSCR_BACKUP;
        }
        return BACT_NONE;
    case BSCR_CONFIRM_GOLDEN:
        if (key == BKEY_Y || key == BKEY_ENTER) {
            char msg[160] = { 0 };
            int rc = (ops && ops->restore_golden)
                         ? ops->restore_golden(get_disk_path(st), get_golden_path(st),
                                               get_resync_path(st), msg, sizeof(msg))
                         : -ENOSYS;
            snprintf(st->backup_status, sizeof(st->backup_status), "%.79s", msg);
            st->backup_status_err = (rc != 0);
            refresh_backups(st);
            st->screen = BSCR_BACKUP;
        } else if (key == BKEY_N || key == BKEY_ESC) {
            st->screen = BSCR_BACKUP;
        }
        return BACT_NONE;
    case BSCR_CONFIRM_UPLOAD:
        if (key == BKEY_Y || key == BKEY_ENTER) {
            const char *ldir = (st->rt.log_dir && st->rt.log_dir[0]) ? st->rt.log_dir : "/var/log/win98-appliance";
            int rc = st->rt.upload_crash
                         ? st->rt.upload_crash(ldir, &st->crash_qr)
                         : default_upload_crash(ldir, &st->crash_qr);
            if (rc == 0 && st->crash_qr.ok) {
                st->screen = BSCR_CRASH_QR;
            } else {
                st->screen = st->return_screen;
                bios_ui_show_message(st, "LOG UPLOAD FAILED",
                                     st->crash_qr.error_msg[0] ? st->crash_qr.error_msg : "Check network connection.",
                                     true);
            }
        } else if (key == BKEY_N || key == BKEY_ESC) {
            st->screen = st->return_screen;
        }
        return BACT_NONE;
    case BSCR_CONFIRM_UPDATE:
        if (key == BKEY_Y || key == BKEY_ENTER) {
            char msg[128] = { 0 };
            int rc = st->rt.apply_update
                         ? st->rt.apply_update(msg, sizeof(msg))
                         : default_apply_update(msg, sizeof(msg));
            snprintf(st->net_status, sizeof(st->net_status), "%.79s", msg);
            st->net_status_err = (rc != 0);
            if (rc == 0) {
                st->sys.update_available = false;
                if (st->sys.update_latest[0]) {
                    snprintf(st->sys.appliance_ver, sizeof(st->sys.appliance_ver),
                             "%.23s", st->sys.update_latest);
                }
            }
            st->screen = BSCR_NETWORK;
        } else if (key == BKEY_N || key == BKEY_ESC) {
            st->screen = BSCR_NETWORK;
        }
        return BACT_NONE;
    case BSCR_MESSAGE:
        if (key == BKEY_ENTER || key == BKEY_ESC || key == BKEY_SPACE) {
            st->screen = st->return_screen;
        }
        return BACT_NONE;
    }
    return BACT_NONE;
}

/* ========================= 80x25 Award v4.51PG Renderer ========================= */

static void render_post(const bios_state_t *st, bios_grid_t *g) {
    grid_clear(g, VGA_LGRAY, VGA_BLACK);
    g->draw_post_sprites = true;

    grid_puts(g, 0, 5, "CIRNO-9 Modular BIOS v9.99PG, An Ice-Fairy Ally", VGA_LGRAY, VGA_BLACK);
    grid_puts(g, 1, 5, "Copyright (C) 1998-2026, 98-Forever Project", VGA_LGRAY, VGA_BLACK);
    grid_puts(g, 3, 1, "98 Forever + Debian 13 QEMU/KVM", VGA_LGRAY, VGA_BLACK);

    char buf[96];
    snprintf(buf, sizeof(buf), "%.52s (%dT)", st->sys.cpu_model, st->sys.cpu_cores);
    grid_puts_n(g, 5, 1, 60, buf, VGA_LGRAY, VGA_BLACK);

    if (st->post_wait_config) {
        grid_puts(g, 6, 1, "Memory Test     : ", VGA_LGRAY, VGA_BLACK);
        grid_puts(g, 6, 19, "WAIT", VGA_YELLOW, VGA_BLACK);
        grid_puts(g, 7, 1, "Extended Memory : ", VGA_LGRAY, VGA_BLACK);
        grid_puts(g, 7, 19, "WAIT", VGA_YELLOW, VGA_BLACK);
    } else {
        uint64_t gkb = st->sys.guest_ram_kb ? st->sys.guest_ram_kb : 3145728ULL;
        uint64_t hkb = st->sys.host_ram_kb  ? st->sys.host_ram_kb  : 8388608ULL;
        uint64_t shown_gkb = gkb;
        uint64_t shown_hkb = hkb;
        if (st->post_elapsed_ms < 220u) {
            shown_gkb = (gkb * (uint64_t)(st->post_elapsed_ms + 30u)) / 250u;
            shown_gkb = (shown_gkb / 16384ULL) * 16384ULL;
            if (shown_gkb > gkb) shown_gkb = gkb;
            shown_hkb = 0;
        } else if (st->post_elapsed_ms < 420u) {
            uint64_t frac = st->post_elapsed_ms - 220u;
            shown_hkb = (hkb * (frac + 20u)) / 220u;
            shown_hkb = (shown_hkb / 65536ULL) * 65536ULL;
            if (shown_hkb > hkb) shown_hkb = hkb;
        }

        const char *himem_tag = (gkb <= 524288ULL) ? "[HIMEM Safe Mode]" : "[HIMEM Enabled]";
        if (shown_gkb >= gkb) {
            snprintf(buf, sizeof(buf), "Memory Test     : %8lluK ", (unsigned long long)gkb);
            grid_puts(g, 6, 1, buf, VGA_LGRAY, VGA_BLACK);
            int col = 1 + (int)strlen(buf);
            grid_puts(g, 6, col, "OK", VGA_LGREEN, VGA_BLACK);
            grid_puts(g, 6, col + 4, himem_tag, VGA_LGRAY, VGA_BLACK);
        } else {
            snprintf(buf, sizeof(buf), "Memory Test     : %8lluK", (unsigned long long)shown_gkb);
            grid_puts(g, 6, 1, buf, VGA_LGRAY, VGA_BLACK);
        }

        if (shown_hkb >= hkb) {
            snprintf(buf, sizeof(buf), "Extended Memory : %8lluK ", (unsigned long long)hkb);
            grid_puts(g, 7, 1, buf, VGA_LGRAY, VGA_BLACK);
            grid_puts(g, 7, 1 + (int)strlen(buf), "OK", VGA_LGREEN, VGA_BLACK);
        } else if (shown_hkb > 0) {
            snprintf(buf, sizeof(buf), "Extended Memory : %8lluK", (unsigned long long)shown_hkb);
            grid_puts(g, 7, 1, buf, VGA_LGRAY, VGA_BLACK);
        }
    }

    grid_puts(g, 9, 1, "VirtIO Paravirtual BIOS Extension v1.0", VGA_LGRAY, VGA_BLACK);
    grid_puts(g, 10, 1, "Initialize VirtIO Driver Stack... ", VGA_LGRAY, VGA_BLACK);
    if (st->sys.setup_phase == 1) {
        grid_puts(g, 10, 35, "WARN (Setup Phase 1)", VGA_YELLOW, VGA_BLACK);
    } else if (st->sys.setup_phase == 2) {
        grid_puts(g, 10, 35, "WARN (Setup Phase 2)", VGA_YELLOW, VGA_BLACK);
    } else if (!st->sys.kvm_ok && st->post_hold_boot) {
        grid_puts(g, 10, 35, "WAIT", VGA_YELLOW, VGA_BLACK);
    } else if (!st->sys.kvm_ok) {
        grid_puts(g, 10, 35, "WARN (No KVM / TCG)", VGA_YELLOW, VGA_BLACK);
    } else {
        grid_puts(g, 10, 35, "OK", VGA_LGREEN, VGA_BLACK);
    }

    if (st->sys.stage3_ready) {
        snprintf(buf, sizeof(buf), "Stage-3 GPU Portal Ready (%.45s)", st->sys.gpu_name);
        grid_puts_n(g, 11, 1, 78, buf, VGA_LGRAY, VGA_BLACK);
    } else if (st->post_hold_boot) {
        grid_puts(g, 11, 1, "Initialize Stage-3 GPU Portal...  ", VGA_LGRAY, VGA_BLACK);
        grid_puts(g, 11, 35, "WAIT", VGA_YELLOW, VGA_BLACK);
    } else {
        grid_puts(g, 11, 1, "Stage-2 2D Fallback Active", VGA_YELLOW, VGA_BLACK);
    }

    bool blink = ((st->post_elapsed_ms / 400u) & 1u) == 0u;
    if (st->sys.golden_backup_ok) {
        grid_puts(g, 13, 1, blink ? "Baka-Proof Backup(R) On Guard_" : "Baka-Proof Backup(R) On Guard ",
                  VGA_LGRAY, VGA_BLACK);
    } else if (st->post_hold_boot) {
        grid_puts(g, 13, 1, blink ? "Baka-Proof Backup(R) Probing Storage_" : "Baka-Proof Backup(R) Probing Storage ",
                  VGA_LGRAY, VGA_BLACK);
    } else {
        grid_puts(g, 13, 1, "Baka-Proof Backup(R) Standby (No Golden Image)", VGA_LGRAY, VGA_BLACK);
    }

    grid_puts(g, 23, 1, "Press ", VGA_LGRAY, VGA_BLACK);
    grid_puts(g, 23, 7, "DEL", VGA_WHITE, VGA_BLACK);
    grid_puts(g, 23, 10, " to enter SETUP", VGA_LGRAY, VGA_BLACK);
    if (st->post_entering_setup) {
        grid_puts(g, 23, 56, "[Entering SETUP...]", VGA_LCYAN, VGA_BLACK);
    } else if (st->post_hold_boot) {
        grid_puts(g, 23, 47, "[Initializing Host Drivers...]", VGA_LGRAY, VGA_BLACK);
    } else if (st->post_wait_key) {
        grid_puts(g, 23, 48, "[Press any key to boot Win98SE]", VGA_LGRAY, VGA_BLACK);
    } else if (st->post_delay_sec > 0) {
        int rem = st->post_delay_sec - (int)(st->post_ready_ms / 1000u);
        if (rem < 0) rem = 0;
        snprintf(buf, sizeof(buf), "[Booting Win98SE in %ds...]", rem);
        grid_puts(g, 23, 52, buf, VGA_LGRAY, VGA_BLACK);
    }

    snprintf(buf, sizeof(buf), "%.15s-i440FX-PIIX3-<<98-FOREVER>>",
             st->sys.build_date[0] ? st->sys.build_date : "12/26/2026");
    grid_puts(g, 24, 1, buf, VGA_LGRAY, VGA_BLACK);
}

static void render_main_menu(const bios_state_t *st, bios_grid_t *g) {
    grid_clear(g, VGA_YELLOW, VGA_BLUE);

    grid_puts(g, 0, 15, "CMOS Setup Utility - CIRNO-9 Modular BIOS v9.99PG", VGA_WHITE, VGA_BLUE);

    grid_draw_double_box(g, 1, 0, 24, 80, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 1, 39, CP437_DTT, VGA_WHITE, VGA_BLUE);
    for (int r = 2; r <= 17; r++) {
        grid_put_ch(g, r, 39, CP437_VLINE, VGA_WHITE, VGA_BLUE);
    }
    grid_draw_hsep(g, 18, 0, 80, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 18, 39, CP437_SBT, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 21, 0, 80, VGA_WHITE, VGA_BLUE);

    /* Left column: 5 primary CMOS categories + Baka-Proof Backup Manager (rows 2,4,6,8,10,12) */
    for (int i = 0; i < LEFT_ITEM_COUNT; i++) {
        const char *title = (i == LEFT_BACKUP)
                                ? "Baka-Proof Backup Manager"
                                : bios_get_category((bios_cat_t)i)->title;
        int row = 2 + i * 2;
        bool sel = (st->main_col == 0 && st->main_row == i);
        uint8_t fg = sel ? VGA_WHITE : VGA_YELLOW;
        uint8_t bg = sel ? VGA_RED   : VGA_BLUE;
        if (sel) grid_fill_rect(g, row, 2, 1, 35, ' ', fg, bg);
        grid_put_ch(g, row, 3, CP437_RTRI, VGA_YELLOW, bg);
        grid_puts_n(g, row, 5, 31, title, fg, bg);
    }

    /* Left column bottom telemetry (rows 15..16) */
    char info_l[40];
    int iso_idx = bios_find_item_by_key("WIN98_BOOT_ISO");
    if (iso_idx >= 0 && bios_config_get_value(&st->cfg, iso_idx)[0] != '\0') {
        snprintf(info_l, sizeof(info_l), "ISO: %.30s", bios_config_get_label(&st->cfg, iso_idx));
        grid_puts_n(g, 15, 3, 35, info_l, VGA_WHITE, VGA_BLUE);
    } else {
        snprintf(info_l, sizeof(info_l), "LAN: %.18s  SSH:%s",
                 st->sys.lan_ip[0] ? st->sys.lan_ip : "offline",
                 st->sys.ssh_listening ? "ON" : "OFF");
        grid_puts_n(g, 15, 3, 35, info_l, VGA_LGRAY, VGA_BLUE);
    }

    int dcnt = bios_config_dirty_count(&st->cfg);
    if (dcnt > 0) {
        char dbuf[40];
        snprintf(dbuf, sizeof(dbuf), "* %d unsaved CMOS change(s)", dcnt);
        grid_puts_n(g, 16, 3, 35, dbuf, VGA_LCYAN, VGA_BLUE);
    } else if (st->cfg.load_warnings > 0) {
        char wbuf[40];
        snprintf(wbuf, sizeof(wbuf), "! %d invalid value(s) reset", st->cfg.load_warnings);
        grid_puts_n(g, 16, 3, 35, wbuf, VGA_YELLOW, VGA_BLUE);
    } else {
        grid_puts_n(g, 16, 3, 35,
                    st->sys.golden_backup_ok ? "Golden Backup: SEALED" : "Golden Backup: STANDBY",
                    st->sys.golden_backup_ok ? VGA_LGREEN : VGA_LGRAY, VGA_BLUE);
    }

    /* Right column: Portal Quirks, PC Health, Network, Presets, Shell, Save/Exit (rows 2,4..16) */
    for (int i = 0; i < RIGHT_ITEM_COUNT; i++) {
        int row = 2 + i * 2;
        bool sel = (st->main_col == 1 && st->main_row == i);
        uint8_t fg = sel ? VGA_WHITE : VGA_YELLOW;
        uint8_t bg = sel ? VGA_RED   : VGA_BLUE;
        if (sel) grid_fill_rect(g, row, 41, 1, 37, ' ', fg, bg);
        if (i <= RIGHT_NETWORK) {
            grid_put_ch(g, row, 42, CP437_RTRI, VGA_YELLOW, bg);
        }
        grid_puts_n(g, row, 44, 33, k_right_labels[i], fg, bg);
    }

    /* Hotkey legend (rows 19..20) */
    grid_puts(g, 19, 2, "Esc : Quit (Boot Win98SE)", VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 19, 42, CP437_UP, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 19, 44, CP437_DOWN, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 19, 46, CP437_LEFT, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 19, 48, CP437_RIGHT, VGA_WHITE, VGA_BLUE);
    grid_puts(g, 19, 51, ": Select Item", VGA_WHITE, VGA_BLUE);

    grid_puts(g, 20, 2, "F9  : Quick QCOW2 Snapshot", VGA_LCYAN, VGA_BLUE);
    grid_puts(g, 20, 42, "F10      : Save to CMOS & Exit", VGA_WHITE, VGA_BLUE);

    /* 2-line contextual help (rows 22..23) */
    const char *h1 = "", *h2 = "";
    if (st->main_col == 0) {
        if (st->main_row == LEFT_BACKUP) {
            h1 = k_backup_help[0];
            h2 = k_backup_help[1];
        } else {
            const bios_cat_spec_t *cs = bios_get_category((bios_cat_t)st->main_row);
            if (cs) { h1 = cs->desc_line1; h2 = cs->desc_line2; }
        }
    } else if (st->main_row >= 0 && st->main_row < RIGHT_ITEM_COUNT) {
        h1 = k_right_help[st->main_row][0];
        h2 = k_right_help[st->main_row][1];
    }
    grid_puts_n(g, 22, 2, 76, h1, VGA_LCYAN, VGA_BLUE);
    grid_puts_n(g, 23, 2, 76, h2, VGA_LCYAN, VGA_BLUE);
}

static void render_category(const bios_state_t *st, bios_grid_t *g) {
    grid_clear(g, VGA_YELLOW, VGA_BLUE);

    const bios_cat_spec_t *cs = bios_get_category(st->active_cat);
    char hdr[80];
    snprintf(hdr, sizeof(hdr), "CMOS Setup Utility - CIRNO-9 BIOS v9.99PG  (%s)",
             cs ? cs->short_title : "SETUP");
    int hcol = (80 - (int)strlen(hdr)) / 2;
    if (hcol < 0) hcol = 0;
    grid_puts(g, 0, hcol, hdr, VGA_WHITE, VGA_BLUE);

    grid_draw_double_box(g, 1, 0, 24, 80, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 1, 52, CP437_DTT, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 3, 0, 80, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 3, 52, CP437_CROSS, VGA_WHITE, VGA_BLUE);
    for (int r = 2; r <= 20; r++) {
        if (r != 3) grid_put_ch(g, r, 52, CP437_VLINE, VGA_WHITE, VGA_BLUE);
    }
    grid_draw_hsep(g, 21, 0, 80, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 21, 52, CP437_SBT, VGA_WHITE, VGA_BLUE);

    grid_puts_n(g, 2, 2, 48, cs ? cs->title : "", VGA_LCYAN, VGA_BLUE);
    grid_puts(g, 2, 61, "Item Help", VGA_WHITE, VGA_BLUE);

    int idxs[BIOS_MAX_ITEMS];
    int n = bios_items_in_category(st->active_cat, idxs, BIOS_MAX_ITEMS);
    int cur = st->cat_cursor;
    if (cur < 0) cur = 0;
    if (cur >= n && n > 0) cur = n - 1;

    const int vis = 12;
    int scroll = st->cat_scroll;
    if (scroll > cur) scroll = cur;
    if (cur >= scroll + vis) scroll = cur - vis + 1;
    if (scroll < 0) scroll = 0;

    if (scroll > 0) grid_put_ch(g, 4, 50, CP437_UP, VGA_LCYAN, VGA_BLUE);
    if (scroll + vis < n) grid_put_ch(g, 17, 50, CP437_DOWN, VGA_LCYAN, VGA_BLUE);

    for (int vi = 0; vi < vis && (scroll + vi) < n; vi++) {
        int i = scroll + vi;
        int item_idx = idxs[i];
        const bios_item_spec_t *it = bios_get_item(item_idx);
        int row = 5 + vi;
        bool sel = (i == cur);
        uint8_t bg = sel ? VGA_RED : VGA_BLUE;

        if (sel) {
            grid_fill_rect(g, row, 1, 1, 51, ' ', VGA_WHITE, VGA_RED);
            grid_put_ch(g, row, 2, CP437_RTRI, VGA_YELLOW, VGA_RED);
        } else if (st->cfg.dirty[item_idx]) {
            grid_put_ch(g, row, 2, '*', VGA_LCYAN, VGA_BLUE);
        }
        grid_puts_n(g, row, 4, 24, it->label, VGA_YELLOW, bg);

        char vbuf[24];
        snprintf(vbuf, sizeof(vbuf), "[%-19.19s]", bios_config_get_label(&st->cfg, item_idx));
        grid_puts_n(g, row, 29, 22, vbuf, VGA_WHITE, bg);
    }

    char hsum[64];
    snprintf(hsum, sizeof(hsum), "Host: %.26s | %dT | %lluMB",
             st->sys.cpu_model, st->sys.cpu_cores,
             (unsigned long long)(st->sys.host_ram_kb / 1024ULL));
    grid_puts_n(g, 19, 2, 49, hsum, VGA_LCYAN, VGA_BLUE);

    /* Right pane: Item Help + Dynamic Telemetry or Options list */
    if (n > 0) {
        int item_idx = idxs[cur];
        const bios_item_spec_t *it = bios_get_item(item_idx);
        grid_puts(g, 4, 54, "Menu Level ", VGA_LCYAN, VGA_BLUE);
        grid_put_ch(g, 4, 65, CP437_RTRI, VGA_LCYAN, VGA_BLUE);

        int hr = 6;
        for (int j = 0; j < 6 && it->help[j] && hr < 12; j++, hr++) {
            grid_puts_n(g, hr, 54, 24, it->help[j], VGA_WHITE, VGA_BLUE);
        }

        if (it->kind != BIOS_KIND_ENUM) {
            const char *curp = bios_config_get_value(&st->cfg, item_idx);
            grid_puts(g, 13, 54, "Mounted Image:", VGA_YELLOW, VGA_BLUE);
            if (curp && curp[0]) {
                grid_puts_n(g, 14, 54, 24, curp, VGA_LCYAN, VGA_BLUE);
                if (strlen(curp) > 24) {
                    grid_puts_n(g, 15, 54, 24, curp + 24, VGA_LCYAN, VGA_BLUE);
                }
            } else {
                grid_puts(g, 14, 54, "(None / Ejected)", VGA_LGRAY, VGA_BLUE);
            }
            grid_puts(g, 17, 54, "Enter : Browse Media", VGA_WHITE, VGA_BLUE);
            grid_puts(g, 18, 54, "-/Del : Eject Image", VGA_LGRAY, VGA_BLUE);
        } else if (strcmp(it->key, "WIN98_CPU_PIN_CORE") == 0) {
            grid_puts(g, 13, 54, "Host CPU Topology:", VGA_YELLOW, VGA_BLUE);
            int cur_core = st->cfg.val_idx[item_idx];
            int ccnt = st->sys.cpu_cores;
            if (ccnt > BIOS_MAX_CPUS) ccnt = BIOS_MAX_CPUS;
            int start = (cur_core >= 6) ? (cur_core - 5) : 0;
            if (start + 7 > ccnt) start = (ccnt > 7) ? (ccnt - 7) : 0;
            if (start < 0) start = 0;
            for (int r = 0; r < 7 && (start + r) < ccnt; r++) {
                const bios_cpu_core_t *c = &st->sys.cpus[start + r];
                bool act = (c->cpu_id == cur_core);
                char cb[32];
                if (c->max_mhz > 0 && c->smt_sibling >= 0) {
                    snprintf(cb, sizeof(cb), "C%-2d%c %dM s%d",
                             c->cpu_id, c->core_type, c->max_mhz, c->smt_sibling);
                } else if (c->max_mhz > 0) {
                    snprintf(cb, sizeof(cb), "C%-2d%c %dMHz", c->cpu_id, c->core_type, c->max_mhz);
                } else {
                    snprintf(cb, sizeof(cb), "CPU %-2d (core %d)", c->cpu_id, c->core_id);
                }
                grid_put_ch(g, 14 + r, 54, act ? CP437_RTRI : ' ', VGA_LCYAN, VGA_BLUE);
                grid_puts_n(g, 14 + r, 56, 22, cb, act ? VGA_LCYAN : VGA_LGRAY, VGA_BLUE);
            }
        } else if (strcmp(it->key, "WIN98_GPU_NODE") == 0 && st->sys.gpu_count > 0) {
            grid_puts(g, 13, 54, "Detected DRM GPUs:", VGA_YELLOW, VGA_BLUE);
            for (int gi = 0; gi < st->sys.gpu_count && gi < 4; gi++) {
                char gb[32];
                snprintf(gb, sizeof(gb), "%.10s: %.10s",
                         st->sys.gpus[gi].node, st->sys.gpus[gi].driver);
                grid_puts_n(g, 14 + gi, 54, 24, gb, VGA_LCYAN, VGA_BLUE);
            }
        } else {
            grid_puts(g, 13, 54, "Options:", VGA_YELLOW, VGA_BLUE);
            int cur_oi = st->cfg.val_idx[item_idx];
            int start = 0;
            if (it->opt_count > 7 && cur_oi >= 6) {
                start = cur_oi - 5;
                if (start + 7 > it->opt_count) start = it->opt_count - 7;
            }
            for (int r = 0; r < 7 && (start + r) < it->opt_count; r++) {
                int oi = start + r;
                bool active = (!st->cfg.custom[item_idx] && oi == cur_oi);
                grid_put_ch(g, 14 + r, 54, active ? CP437_RTRI : ' ', VGA_LCYAN, VGA_BLUE);
                grid_puts_n(g, 14 + r, 56, 22, it->opts[oi].label,
                            active ? VGA_LCYAN : VGA_LGRAY, VGA_BLUE);
            }
        }
    }

    grid_put_ch(g, 22, 2, CP437_UP, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 22, 3, CP437_DOWN, VGA_WHITE, VGA_BLUE);
    grid_puts(g, 22, 4, ":Move  Enter/+/-:Value  F5:Prev  F7:Defaults", VGA_WHITE, VGA_BLUE);
    grid_puts(g, 23, 2, "F10:Save to CMOS & Exit   ESC:Back to Main Menu", VGA_LCYAN, VGA_BLUE);
}

static void format_size(uint64_t bytes, char *out, size_t sz) {
    if (bytes == 0) {
        snprintf(out, sz, "      -");
    } else if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        snprintf(out, sz, "%5.1f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ULL * 1024ULL) {
        snprintf(out, sz, "%5llu MB", (unsigned long long)(bytes / (1024ULL * 1024ULL)));
    } else {
        snprintf(out, sz, "%5llu KB", (unsigned long long)((bytes + 1023ULL) / 1024ULL));
    }
}

static void render_media(const bios_state_t *st, bios_grid_t *g) {
    grid_clear(g, VGA_YELLOW, VGA_BLUE);
    const bios_item_spec_t *it = bios_get_item(st->media_item_idx);
    bool is_iso = (it && it->kind == BIOS_KIND_PATH_ISO);

    grid_puts(g, 0, 12,
              is_iso ? "CIRNO-9 BIOS - Virtual CD-ROM (.ISO) Media Picker"
                     : "CIRNO-9 BIOS - Virtual Floppy (.IMG/.IMA) Media Picker",
              VGA_WHITE, VGA_BLUE);
    grid_draw_double_box(g, 1, 0, 24, 80, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 3, 0, 80, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 18, 0, 80, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 21, 0, 80, VGA_WHITE, VGA_BLUE);

    char sub[76];
    snprintf(sub, sizeof(sub), "Found %d image(s) in local/shared/USB storage",
             st->media_list.count > 0 ? st->media_list.count - 1 : 0);
    grid_puts_n(g, 2, 2, 74, sub, VGA_LCYAN, VGA_BLUE);

    const int vis = 13;
    int n = st->media_list.count;
    int scroll = st->media_scroll;
    if (scroll > st->media_cursor) scroll = st->media_cursor;
    if (st->media_cursor >= scroll + vis) scroll = st->media_cursor - vis + 1;
    if (scroll < 0) scroll = 0;

    for (int vi = 0; vi < vis && (scroll + vi) < n; vi++) {
        int i = scroll + vi;
        const bios_media_entry_t *e = &st->media_list.entries[i];
        int row = 4 + vi;
        bool sel = (i == st->media_cursor);
        uint8_t bg = sel ? VGA_RED : VGA_BLUE;
        if (sel) grid_fill_rect(g, row, 1, 1, 78, ' ', VGA_WHITE, VGA_RED);
        if (sel) grid_put_ch(g, row, 2, CP437_RTRI, VGA_YELLOW, bg);

        grid_puts_n(g, row, 4, 58, e->display, sel ? VGA_WHITE : VGA_YELLOW, bg);
        char sbuf[16];
        format_size(e->size_bytes, sbuf, sizeof(sbuf));
        grid_puts_n(g, row, 66, 11, sbuf, sel ? VGA_YELLOW : VGA_LCYAN, bg);
    }

    if (n > 0 && st->media_cursor >= 0 && st->media_cursor < n) {
        const char *p = st->media_list.entries[st->media_cursor].path;
        char pbuf[80];
        snprintf(pbuf, sizeof(pbuf), "Path: %.68s", p[0] ? p : "(Eject virtual drive)");
        grid_puts_n(g, 19, 2, 76, pbuf, VGA_WHITE, VGA_BLUE);
    }

    grid_puts(g, 22, 2, "Enter: Mount Selected Image   ESC: Cancel & Return", VGA_WHITE, VGA_BLUE);
    grid_puts(g, 23, 2, "Scanned: /var/lib/win98-disks/isos, ~/Downloads, /media, /mnt", VGA_LCYAN, VGA_BLUE);
}

static void render_backup(const bios_state_t *st, bios_grid_t *g) {
    grid_clear(g, VGA_YELLOW, VGA_BLUE);
    grid_puts(g, 0, 12, "CMOS Setup Utility - Baka-Proof Backup(R) Manager", VGA_WHITE, VGA_BLUE);
    grid_draw_double_box(g, 1, 0, 24, 80, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 4, 0, 80, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 17, 0, 80, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 21, 0, 80, VGA_WHITE, VGA_BLUE);

    char hdr1[80];
    snprintf(hdr1, sizeof(hdr1), "Disk: %.46s (%llu MB)",
             get_disk_path(st), (unsigned long long)st->sys.disk_size_mb);
    grid_puts_n(g, 2, 2, 76, hdr1, VGA_WHITE, VGA_BLUE);

    grid_puts(g, 3, 2, "Golden Image: ", VGA_LGRAY, VGA_BLUE);
    grid_puts(g, 3, 16, st->backups.golden_exists ? "SEALED (Ready)" : "NOT SEALED",
              st->backups.golden_exists ? VGA_LGREEN : VGA_YELLOW, VGA_BLUE);
    if (st->backups.vm_running) {
        grid_puts(g, 3, 44, "!! VM RUNNING (WRITE LOCKED) !!", VGA_WHITE, VGA_RED);
    } else {
        char sc[32];
        snprintf(sc, sizeof(sc), "Snapshots: %d", st->backups.count);
        grid_puts(g, 3, 56, sc, VGA_LCYAN, VGA_BLUE);
    }

    /* Table header */
    grid_puts(g, 5, 3, "ID   TAG                              VM SIZE     DATE", VGA_LCYAN, VGA_BLUE);

    const int vis = 10;
    int n = st->backups.count;
    if (n == 0) {
        const char *empty_msg = st->backups.disk_exists
                                    ? "(No QCOW2 snapshots yet - press [C] to create one)"
                                    : "(Win98 disk image not found)";
        grid_puts_n(g, 8, 6, 70, empty_msg, VGA_LGRAY, VGA_BLUE);
    } else {
        int scroll = st->backup_scroll;
        if (scroll > st->backup_cursor) scroll = st->backup_cursor;
        if (st->backup_cursor >= scroll + vis) scroll = st->backup_cursor - vis + 1;
        if (scroll < 0) scroll = 0;

        for (int vi = 0; vi < vis && (scroll + vi) < n; vi++) {
            int i = scroll + vi;
            const bios_snap_entry_t *e = &st->backups.entries[i];
            int row = 6 + vi;
            bool sel = (i == st->backup_cursor);
            uint8_t bg = sel ? VGA_RED : VGA_BLUE;
            if (sel) {
                grid_fill_rect(g, row, 1, 1, 78, ' ', VGA_WHITE, VGA_RED);
                grid_put_ch(g, row, 2, CP437_RTRI, VGA_YELLOW, VGA_RED);
            }
            char line[80];
            snprintf(line, sizeof(line), "%-4.4s %-32.32s %-11.11s %-19.19s",
                     e->id, e->tag, e->vm_size, e->date);
            grid_puts_n(g, row, 3, 74, line, sel ? VGA_WHITE : VGA_YELLOW, bg);
        }
    }

    /* Status output area (rows 18..20) */
    if (st->backup_status[0]) {
        grid_puts_n(g, 19, 2, 76, st->backup_status,
                    st->backup_status_err ? VGA_LRED : VGA_LGREEN, VGA_BLUE);
    } else if (st->backups.err_msg[0]) {
        grid_puts_n(g, 19, 2, 76, st->backups.err_msg, VGA_YELLOW, VGA_BLUE);
    } else {
        grid_puts(g, 19, 2, "Tip: Golden Restore recreates a fresh COW disk & auto-resyncs apps.",
                  VGA_LGRAY, VGA_BLUE);
    }

    grid_puts(g, 22, 2, "[C] Create Snap  [R/Enter] Rollback  [D] Delete  [K] Check Disk", VGA_WHITE, VGA_BLUE);
    grid_puts(g, 23, 2, "[G] Restore Golden Win98SE Image     [ESC] Back to Main Menu", VGA_LCYAN, VGA_BLUE);
}

static void render_health(const bios_state_t *st, bios_grid_t *g) {
    grid_clear(g, VGA_YELLOW, VGA_BLUE);
    grid_puts(g, 0, 14, "CMOS Setup Utility - CIRNO-9 BIOS  (PC Health)", VGA_WHITE, VGA_BLUE);
    grid_draw_double_box(g, 1, 0, 24, 80, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 3, 0, 80, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 21, 0, 80, VGA_WHITE, VGA_BLUE);

    grid_puts(g, 2, 2, "PC Health Status & Hardware Telemetry", VGA_LCYAN, VGA_BLUE);

    char buf[160];
    snprintf(buf, sizeof(buf), "Host Processor        : %.36s (%dC/%dT%s)",
             st->sys.cpu_model, st->sys.phys_cores ? st->sys.phys_cores : st->sys.cpu_cores,
             st->sys.cpu_cores, st->sys.has_hybrid_cores ? " Hybrid" : "");
    grid_puts_n(g, 5, 3, 74, buf, VGA_WHITE, VGA_BLUE);

    snprintf(buf, sizeof(buf), "Host / Guest Memory   : %llu MB Host  |  %llu MB Win98",
             (unsigned long long)(st->sys.host_ram_kb / 1024ULL),
             (unsigned long long)(st->sys.guest_ram_kb / 1024ULL));
    grid_puts_n(g, 6, 3, 74, buf, VGA_WHITE, VGA_BLUE);

    snprintf(buf, sizeof(buf), "2MB Hugepages Pool    : %u free / %u overcommit",
             st->sys.hugepages_free, st->sys.hugepages_overcommit);
    grid_puts_n(g, 7, 3, 74, buf, VGA_WHITE, VGA_BLUE);

    snprintf(buf, sizeof(buf), "Active GPU / Driver   : %.38s [%.14s]", st->sys.gpu_name, st->sys.gpu_driver);
    grid_puts_n(g, 9, 3, 74, buf, VGA_WHITE, VGA_BLUE);

    snprintf(buf, sizeof(buf), "KVM Hardware Accel    : %s",
             st->sys.kvm_ok ? "ENABLED (/dev/kvm)" : "UNAVAILABLE (TCG)");
    grid_puts_n(g, 10, 3, 74, buf, st->sys.kvm_ok ? VGA_LGREEN : VGA_YELLOW, VGA_BLUE);

    snprintf(buf, sizeof(buf), "Zero-Copy udmabuf     : %s",
             st->sys.udmabuf_ok ? "READY (/dev/udmabuf)" : "UNAVAILABLE");
    grid_puts_n(g, 11, 3, 74, buf, st->sys.udmabuf_ok ? VGA_LGREEN : VGA_YELLOW, VGA_BLUE);

    snprintf(buf, sizeof(buf), "Stage-3 Compositor    : %s",
             st->sys.stage3_ready ? "READY (DMA-BUF GLES3)" : "FALLBACK (Stage-2)");
    grid_puts_n(g, 12, 3, 74, buf, st->sys.stage3_ready ? VGA_LGREEN : VGA_YELLOW, VGA_BLUE);

    snprintf(buf, sizeof(buf), "Baka-Proof Backup(R)  : %s (%llu MB disk)",
             st->sys.golden_backup_ok ? "ON GUARD (Golden Sealed)" : "STANDBY (Not Sealed)",
             (unsigned long long)st->sys.disk_size_mb);
    grid_puts_n(g, 14, 3, 74, buf, st->sys.golden_backup_ok ? VGA_LGREEN : VGA_YELLOW, VGA_BLUE);

    if (st->sys.cpu_temp_c >= 0) {
        snprintf(buf, sizeof(buf), "CPU Temperature       : %d C", st->sys.cpu_temp_c);
    } else {
        snprintf(buf, sizeof(buf), "CPU Temperature       : N/A");
    }
    grid_puts_n(g, 16, 3, 74, buf, VGA_LCYAN, VGA_BLUE);

    if (st->sys.gpu_temp_c >= 0) {
        snprintf(buf, sizeof(buf), "GPU Temperature       : %d C", st->sys.gpu_temp_c);
    } else {
        snprintf(buf, sizeof(buf), "GPU Temperature       : N/A");
    }
    grid_puts_n(g, 17, 3, 74, buf, VGA_LCYAN, VGA_BLUE);

    snprintf(buf, sizeof(buf), "Crash Black-Box Log   : %s",
             st->sys.has_crash_log ? "CAPTURED (Press [U] to Upload & Show QR)" : "None recorded");
    grid_puts_n(g, 19, 3, 74, buf, st->sys.has_crash_log ? VGA_YELLOW : VGA_LGRAY, VGA_BLUE);

    grid_puts(g, 22, 3, "[L/Enter] Log Viewer   [U] Upload Logs & QR   [ESC] Back to Main Menu", VGA_WHITE, VGA_BLUE);
}

static void render_logview(const bios_state_t *st, bios_grid_t *g) {
    grid_clear(g, VGA_YELLOW, VGA_BLUE);
    grid_puts(g, 0, 15, "CIRNO-9 BIOS - Built-In Appliance Log Viewer", VGA_WHITE, VGA_BLUE);
    grid_draw_double_box(g, 1, 0, 24, 80, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 3, 0, 80, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 21, 0, 80, VGA_WHITE, VGA_BLUE);

    /* Tab bar on row 2 */
    int col = 2;
    for (int t = 0; t < BIOS_LOG_TAB_COUNT; t++) {
        bool act = (t == st->log_tab);
        char tb[20];
        snprintf(tb, sizeof(tb), " %d:%s ", t + 1, bios_log_tab_short_name(t));
        grid_puts_n(g, 2, col, 78 - col, tb, act ? VGA_WHITE : VGA_LGRAY, act ? VGA_RED : VGA_BLUE);
        col += (int)strlen(tb) + 1;
    }

    /* Source path + scroll position on row 4 */
    const int vis = 15;
    int max_sc = (st->log_buf.count > vis) ? (st->log_buf.count - vis) : 0;
    int sc = st->log_scroll;
    if (sc < 0) sc = 0;
    if (sc > max_sc) sc = max_sc;
    char meta[80];
    if (!st->log_buf.file_found) {
        snprintf(meta, sizeof(meta), "File: %.56s (Not Found)", st->log_buf.source_path);
    } else if (st->log_buf.count == 0) {
        snprintf(meta, sizeof(meta), "File: %.56s (Empty)", st->log_buf.source_path);
    } else {
        int last = sc + vis;
        if (last > st->log_buf.count) last = st->log_buf.count;
        snprintf(meta, sizeof(meta), "%.48s [%d-%d/%d%s]",
                 st->log_buf.source_path, sc + 1, last, st->log_buf.count,
                 st->log_buf.truncated ? " tail]" : "]");
    }
    grid_puts_n(g, 4, 2, 76, meta, VGA_LCYAN, VGA_BLUE);

    if (!st->log_buf.file_found) {
        grid_puts(g, 10, 18, "(Log file does not exist yet on this host)", VGA_LGRAY, VGA_BLUE);
    } else if (st->log_buf.count == 0) {
        grid_puts(g, 10, 26, "(Log file is currently empty)", VGA_LGRAY, VGA_BLUE);
    } else {
        for (int vi = 0; vi < vis && (sc + vi) < st->log_buf.count; vi++) {
            const char *ln = st->log_buf.lines[sc + vi];
            uint8_t fg = VGA_WHITE;
            if (strstr(ln, "ERROR") || strstr(ln, "FAIL") || strstr(ln, "FATAL")) {
                fg = VGA_LRED;
            } else if (strstr(ln, "WARN")) {
                fg = VGA_YELLOW;
            }
            grid_puts_n(g, 5 + vi, 2, 75, ln, fg, VGA_BLUE);
        }
    }

    grid_puts(g, 22, 2, "[1-5/Tab] Switch Log  Up/Dn/PgUp/PgDn/Home/End: Scroll  [R] Reload", VGA_WHITE, VGA_BLUE);
    grid_puts(g, 23, 2, "[U] Upload Scrubbed Logs & Show GitHub Issue QR   [ESC] Return", VGA_LCYAN, VGA_BLUE);
}

static void render_crash_qr(const bios_state_t *st, bios_grid_t *g) {
    grid_clear(g, VGA_YELLOW, VGA_BLUE);
    grid_puts(g, 0, 14, "CIRNO-9 BIOS - Crash Report Uploaded (Scan QR)", VGA_WHITE, VGA_BLUE);
    grid_draw_double_box(g, 1, 0, 24, 80, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 3, 0, 80, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 21, 0, 80, VGA_WHITE, VGA_BLUE);

    grid_puts(g, 2, 2, "Scan QR code with your phone to file a pre-filled GitHub Issue!", VGA_LCYAN, VGA_BLUE);

    /* Left pane (cols 2..42): scrubbed paste metadata */
    char buf[96];
    snprintf(buf, sizeof(buf), "Trigger: %.32s",
             st->crash_qr.signature[0] ? st->crash_qr.signature : "crash");
    grid_puts_n(g, 5, 2, 41, buf, VGA_WHITE, VGA_BLUE);

    snprintf(buf, sizeof(buf), "Host   : %.32s",
             st->crash_qr.provider[0] ? st->crash_qr.provider : "paste");
    grid_puts_n(g, 6, 2, 41, buf, VGA_LGRAY, VGA_BLUE);

    grid_puts(g, 8, 2, "Scrubbed Logs URL:", VGA_YELLOW, VGA_BLUE);
    grid_puts_n(g, 9, 2, 40, st->crash_qr.paste_url, VGA_LGREEN, VGA_BLUE);
    if (strlen(st->crash_qr.paste_url) > 40) {
        grid_puts_n(g, 10, 2, 40, st->crash_qr.paste_url + 40, VGA_LGREEN, VGA_BLUE);
    }

    grid_puts(g, 12, 2, "Local Crash Bundle (.zip):", VGA_YELLOW, VGA_BLUE);
    grid_puts_n(g, 13, 2, 40,
                st->crash_qr.zip_path[0] ? st->crash_qr.zip_path : "(none)",
                VGA_LCYAN, VGA_BLUE);
    if (strlen(st->crash_qr.zip_path) > 40) {
        grid_puts_n(g, 14, 2, 40, st->crash_qr.zip_path + 40, VGA_LCYAN, VGA_BLUE);
    }

    grid_puts(g, 16, 2, "Privacy: Passwords, tokens, keys,", VGA_LGRAY, VGA_BLUE);
    grid_puts(g, 17, 2, "and LAN IPs were scrubbed locally.", VGA_LGRAY, VGA_BLUE);
    grid_puts(g, 19, 2, "Point phone camera at right ->", VGA_WHITE, VGA_BLUE);

    /* Right pane: VGA framebuffer blits pixel-exact QR; TUI draws CP437 half-blocks if <=33 mods */
    if (st->crash_qr.qr_size >= 21 && st->crash_qr.qr_size <= BIOS_QR_MAX_SIZE) {
        g->draw_qr = true;
        g->qr_size = st->crash_qr.qr_size;
        memcpy(g->qr_bits, st->crash_qr.qr_bits, sizeof(g->qr_bits));

        int n = (int)st->crash_qr.qr_size;
        if (n <= 33) {
            int quiet = 1;
            int tot = n + 2 * quiet;
            int c0 = 44 + (34 - tot) / 2;
            int r0 = 4 + (17 - (tot + 1) / 2) / 2;
            for (int r = 0; r < tot; r += 2) {
                for (int c = 0; c < tot; c++) {
                    int mr0 = r - quiet, mr1 = r + 1 - quiet, mc = c - quiet;
                    bool top = (mr0 >= 0 && mr0 < n && mc >= 0 && mc < n) ? (st->crash_qr.qr_bits[mr0][mc] != 0) : false;
                    bool bot = (mr1 >= 0 && mr1 < n && mc >= 0 && mc < n) ? (st->crash_qr.qr_bits[mr1][mc] != 0) : false;
                    uint8_t ch = ' ';
                    if (top && bot) ch = CP437_FULL;
                    else if (top)   ch = CP437_UPPER;
                    else if (bot)   ch = CP437_LOWER;
                    grid_put_ch(g, r0 + r / 2, c0 + c, ch, VGA_BLACK, VGA_WHITE);
                }
            }
        } else {
            /* VGA /dev/fb0 overwrites this box with pixel-perfect QR; SSH TUI sees clear hint */
            grid_draw_double_box(g, 6, 45, 11, 32, VGA_WHITE, VGA_BLACK);
            grid_puts(g, 8, 48, "VGA QR CODE ACTIVE ON /dev/fb0", VGA_LGREEN, VGA_BLACK);
            grid_puts(g, 10, 48, "On SSH/TUI, run for tall QR:", VGA_LGRAY, VGA_BLACK);
            grid_puts(g, 12, 47, "win98-ctl bugreport --qr", VGA_YELLOW, VGA_BLACK);
            grid_puts(g, 14, 48, "Or open Paste URL at left.", VGA_LCYAN, VGA_BLACK);
        }
    }

    grid_puts(g, 22, 2, "[Enter / ESC] Return to Diagnostics", VGA_WHITE, VGA_BLUE);
    grid_puts(g, 23, 2, "Tip: No GitHub login needed on this host - scan with your phone!", VGA_LCYAN, VGA_BLUE);
}

static void render_network(const bios_state_t *st, bios_grid_t *g) {
    grid_clear(g, VGA_YELLOW, VGA_BLUE);
    grid_puts(g, 0, 12, "CIRNO-9 BIOS - Network, SSH & 98-Forever Updates", VGA_WHITE, VGA_BLUE);
    grid_draw_double_box(g, 1, 0, 24, 80, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 3, 0, 80, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 15, 0, 80, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 21, 0, 80, VGA_WHITE, VGA_BLUE);

    grid_puts(g, 2, 2, "Live Host Network Interfaces & GitHub Releases Updates", VGA_LCYAN, VGA_BLUE);

    char buf[120];
    snprintf(buf, sizeof(buf), "Hostname        : %.44s", st->sys.hostname[0] ? st->sys.hostname : "win98host");
    grid_puts_n(g, 4, 3, 74, buf, VGA_WHITE, VGA_BLUE);

    snprintf(buf, sizeof(buf), "Primary LAN IP  : %.32s", st->sys.lan_ip[0] ? st->sys.lan_ip : "offline");
    grid_puts_n(g, 5, 3, 74, buf,
                (st->sys.lan_ip[0] && strcmp(st->sys.lan_ip, "offline") != 0) ? VGA_LGREEN : VGA_YELLOW,
                VGA_BLUE);

    snprintf(buf, sizeof(buf), "OpenSSH Daemon  : %s",
             st->sys.ssh_listening ? "LISTENING (TCP port 22)" : "NOT LISTENING");
    grid_puts_n(g, 6, 3, 74, buf, st->sys.ssh_listening ? VGA_LGREEN : VGA_YELLOW, VGA_BLUE);

    grid_puts(g, 8, 3, "INTERFACE            TYPE     STATE   IPV4 ADDRESS", VGA_LCYAN, VGA_BLUE);
    if (st->sys.net_count == 0) {
        grid_puts(g, 10, 5, "(No non-loopback network interfaces detected)", VGA_LGRAY, VGA_BLUE);
    } else {
        for (int i = 0; i < st->sys.net_count && i < 5; i++) {
            const bios_net_iface_t *ni = &st->sys.net_ifaces[i];
            const char *kind = ni->is_wifi ? "Wi-Fi" : (ni->is_vpn ? "VPN" : "LAN");
            snprintf(buf, sizeof(buf), "%-20.20s %-8s %-7s %.24s",
                     ni->name, kind, ni->is_up ? "UP" : "DOWN", ni->ipv4);
            grid_puts_n(g, 9 + i, 3, 74, buf, ni->is_up ? VGA_WHITE : VGA_LGRAY, VGA_BLUE);
        }
    }

    const char *ver = st->sys.appliance_ver[0] ? st->sys.appliance_ver : "1.0.0";
    if (st->sys.update_available && st->sys.update_latest[0]) {
        snprintf(buf, sizeof(buf), "98-Forever Ver  : v%.14s  [UPDATE v%.14s AVAILABLE - Press I]",
                 ver, st->sys.update_latest);
        grid_puts_n(g, 16, 3, 74, buf, VGA_LGREEN, VGA_BLUE);
    } else {
        snprintf(buf, sizeof(buf), "98-Forever Ver  : v%.14s  (GitHub Releases - Press [U] to check)",
                 ver);
        grid_puts_n(g, 16, 3, 74, buf, VGA_WHITE, VGA_BLUE);
    }

    if (st->net_status[0]) {
        grid_puts_n(g, 18, 3, 74, st->net_status,
                    st->net_status_err ? VGA_LRED : VGA_LGREEN, VGA_BLUE);
    } else {
        grid_puts(g, 18, 3, "Remote Setup    : ssh <user>@<LAN-IP>  then run 'win98-ctl bios'", VGA_LGRAY, VGA_BLUE);
    }
    grid_puts(g, 19, 3, "Wi-Fi Setup     : Drop to Linux Shell -> 'nmtui' or 'nmcli'", VGA_LCYAN, VGA_BLUE);

    grid_puts(g, 22, 3, "[U] Check Updates   [I] Install Update   [R] Refresh   [ESC] Back", VGA_WHITE, VGA_BLUE);
}

static void render_modal_box(bios_grid_t *g, const char *title, const char *line1,
                             const char *line2, uint8_t bg) {
    int w = 56;
    int h = (line2 && line2[0]) ? 7 : 6;
    int r0 = (BIOS_ROWS - h) / 2;
    int c0 = (BIOS_COLS - w) / 2;
    grid_fill_rect(g, r0 + 1, c0 + 2, h, w, ' ', VGA_BLACK, VGA_BLACK);
    grid_fill_rect(g, r0, c0, h, w, ' ', VGA_WHITE, bg);
    grid_draw_double_box(g, r0, c0, h, w, VGA_YELLOW, bg);
    if (title && title[0]) {
        int tc = c0 + (w - (int)strlen(title)) / 2;
        if (tc < c0 + 2) tc = c0 + 2;
        grid_puts_n(g, r0 + 1, tc, w - 4, title, VGA_YELLOW, bg);
    }
    if (line1 && line1[0]) {
        int lc = c0 + (w - (int)strlen(line1)) / 2;
        if (lc < c0 + 2) lc = c0 + 2;
        grid_puts_n(g, r0 + 3, lc, w - 4, line1, VGA_WHITE, bg);
    }
    if (line2 && line2[0]) {
        int lc = c0 + (w - (int)strlen(line2)) / 2;
        if (lc < c0 + 2) lc = c0 + 2;
        grid_puts_n(g, r0 + 4, lc, w - 4, line2, VGA_YELLOW, bg);
    }
}

void bios_ui_render(const bios_state_t *st, bios_grid_t *grid) {
    switch (st->screen) {
    case BSCR_POST:     render_post(st, grid); return;
    case BSCR_MAIN:     render_main_menu(st, grid); return;
    case BSCR_CATEGORY: render_category(st, grid); return;
    case BSCR_MEDIA:    render_media(st, grid); return;
    case BSCR_BACKUP:   render_backup(st, grid); return;
    case BSCR_HEALTH:   render_health(st, grid); return;
    case BSCR_LOGVIEW:  render_logview(st, grid); return;
    case BSCR_NETWORK:  render_network(st, grid); return;
    case BSCR_CRASH_QR: render_crash_qr(st, grid); return;
    case BSCR_CONFIRM_SAVE:
    case BSCR_CONFIRM_DISCARD:
    case BSCR_CONFIRM_OPTIMIZED:
    case BSCR_CONFIRM_SAFE:
    case BSCR_CONFIRM_SNAP_APPLY:
    case BSCR_CONFIRM_SNAP_DEL:
    case BSCR_CONFIRM_GOLDEN:
    case BSCR_CONFIRM_UPLOAD:
    case BSCR_CONFIRM_UPDATE:
    case BSCR_MESSAGE:
        if (st->return_screen == BSCR_CATEGORY) {
            render_category(st, grid);
        } else if (st->return_screen == BSCR_BACKUP) {
            render_backup(st, grid);
        } else if (st->return_screen == BSCR_HEALTH) {
            render_health(st, grid);
        } else if (st->return_screen == BSCR_LOGVIEW) {
            render_logview(st, grid);
        } else if (st->return_screen == BSCR_NETWORK) {
            render_network(st, grid);
        } else {
            render_main_menu(st, grid);
        }
        break;
    }

    if (st->screen == BSCR_CONFIRM_SAVE) {
        char sub[52];
        int d = bios_config_dirty_count(&st->cfg);
        snprintf(sub, sizeof(sub), "(%d modified setting(s))", d);
        render_modal_box(grid, "SAVE to CMOS and EXIT (Y/N)?", sub,
                         "[Y / Enter] Save   [N / Esc] Cancel", VGA_RED);
    } else if (st->screen == BSCR_CONFIRM_DISCARD) {
        render_modal_box(grid, "QUIT WITHOUT SAVING (Y/N)?",
                         "Unsaved CMOS edits will be lost.",
                         "[Y / Enter] Discard   [N / Esc] Cancel", VGA_RED);
    } else if (st->screen == BSCR_CONFIRM_OPTIMIZED) {
        render_modal_box(grid, "Load Optimized Defaults (Y/N)?",
                         "3072MB, Stage-3, VTD TSC, 2M Hugepages, Flat",
                         "[Y / Enter] Load   [N / Esc] Cancel", VGA_RED);
    } else if (st->screen == BSCR_CONFIRM_SAFE) {
        render_modal_box(grid, "Load Safe (Stage-2) Defaults (Y/N)?",
                         "512MB, 2D VGA, Stage-2 GTK, PIT, Verbose",
                         "[Y / Enter] Load   [N / Esc] Cancel", VGA_RED);
    } else if (st->screen == BSCR_CONFIRM_SNAP_APPLY) {
        char sub[52] = "Rollback to selected snapshot?";
        if (st->backup_cursor >= 0 && st->backup_cursor < st->backups.count) {
            snprintf(sub, sizeof(sub), "Snapshot: %.40s",
                     st->backups.entries[st->backup_cursor].tag);
        }
        render_modal_box(grid, "ROLL BACK DISK TO SNAPSHOT (Y/N)?", sub,
                         "[Y / Enter] Rollback   [N / Esc] Cancel", VGA_RED);
    } else if (st->screen == BSCR_CONFIRM_SNAP_DEL) {
        char sub[52] = "Delete selected snapshot?";
        if (st->backup_cursor >= 0 && st->backup_cursor < st->backups.count) {
            snprintf(sub, sizeof(sub), "Snapshot: %.40s",
                     st->backups.entries[st->backup_cursor].tag);
        }
        render_modal_box(grid, "DELETE SNAPSHOT PERMANENTLY (Y/N)?", sub,
                         "[Y / Enter] Delete   [N / Esc] Cancel", VGA_RED);
    } else if (st->screen == BSCR_CONFIRM_GOLDEN) {
        render_modal_box(grid, "RESTORE IMMUTABLE GOLDEN WIN98 (Y/N)?",
                         "Resets C:\\ to Golden & auto-resyncs Linux shims.",
                         "[Y / Enter] Restore   [N / Esc] Cancel", VGA_RED);
    } else if (st->screen == BSCR_CONFIRM_UPLOAD) {
        render_modal_box(grid, "UPLOAD SCRUBBED LOGS & SHOW QR (Y/N)?",
                         "Passwords, keys & LAN IPs are redacted locally.",
                         "[Y / Enter] Upload & Show QR   [N / Esc] Cancel", VGA_RED);
    } else if (st->screen == BSCR_CONFIRM_UPDATE) {
        char sub[52];
        snprintf(sub, sizeof(sub), "Download v%.16s + Auto-Snapshot QCOW2?",
                 st->sys.update_latest[0] ? st->sys.update_latest : "latest");
        render_modal_box(grid, "INSTALL 98-FOREVER UPDATE (Y/N)?",
                         sub,
                         "[Y / Enter] Install   [N / Esc] Cancel", VGA_RED);
    } else if (st->screen == BSCR_MESSAGE) {
        render_modal_box(grid, st->msg_title, st->msg_body,
                         "Press Enter or ESC to continue",
                         st->msg_is_error ? VGA_RED : VGA_CYAN);
    }
}
