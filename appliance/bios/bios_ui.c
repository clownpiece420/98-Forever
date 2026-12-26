/*
 * bios_ui.c - Pure Award v4.51PG POST & CMOS Setup state machine + 80x25 renderer
 */
#include "bios_ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Right-column entries on the 2-column Award Main Menu */
enum {
    RIGHT_HEALTH = 0,
    RIGHT_OPT_DEFAULTS,
    RIGHT_SAFE_DEFAULTS,
    RIGHT_SHELL,
    RIGHT_SAVE_EXIT,
    RIGHT_EXIT_NOSAVE,
    RIGHT_ITEM_COUNT
};

static const char *const k_right_labels[RIGHT_ITEM_COUNT] = {
    "PC Health & Diagnostics",
    "Load Optimized Defaults",
    "Load Safe (Stage-2) Defaults",
    "Drop to Linux Shell",
    "Save & Exit Setup",
    "Exit Without Saving",
};

static const char *const k_right_help[RIGHT_ITEM_COUNT][2] = {
    { "Inspect live Host CPU/GPU temperatures, RAM, KVM/udmabuf",
      "readiness, and Baka-Proof Backup(R) golden image status." },
    { "Restore high-performance defaults (3072MB RAM, Stage-3,",
      "2MB Hugepages, SMT CPU pinning, Flat 1:1 mouse)." },
    { "Load maximum-compatibility diagnostic defaults (512MB,",
      "2D VGA, Stage-2 GTK, 4K pages, verbose logging)." },
    { "Exit CIRNO-9 BIOS to an interactive Linux root/service",
      "recovery shell on this terminal (does not start Win98)." },
    { "Write validated changes atomically to CMOS configuration",
      "(/etc/win98-appliance.conf) and boot Windows 98 SE." },
    { "Discard all unsaved edits in this session and immediately",
      "continue booting Windows 98 SE." },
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
    *delay_sec = 2;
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

void bios_ui_init(bios_state_t *st, const bios_config_t *loaded_cfg,
                  const bios_sysinfo_t *sys, bool start_in_post) {
    memset(st, 0, sizeof(*st));
    if (loaded_cfg) {
        st->cfg = *loaded_cfg;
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

void bios_ui_show_message(bios_state_t *st, const char *title,
                          const char *body, bool is_error) {
    if (st->screen != BSCR_MESSAGE) {
        st->return_screen = (st->screen == BSCR_CONFIRM_SAVE) ? BSCR_MAIN : st->screen;
    }
    snprintf(st->msg_title, sizeof(st->msg_title), "%s", title ? title : "Notice");
    snprintf(st->msg_body, sizeof(st->msg_body), "%s", body ? body : "");
    st->msg_is_error = is_error;
    st->screen = BSCR_MESSAGE;
}

bios_action_t bios_ui_tick(bios_state_t *st, uint32_t dt_ms) {
    if (st->screen != BSCR_POST) return BACT_NONE;
    st->post_elapsed_ms += dt_ms;
    if (st->post_wait_key) return BACT_NONE;
    uint32_t target_ms = (st->post_delay_sec <= 0)
                             ? 450u /* brief instant POST flash for 0s */
                             : (uint32_t)st->post_delay_sec * 1000u;
    if (st->post_elapsed_ms >= target_ms) {
        return BACT_BOOT;
    }
    return BACT_NONE;
}

static bios_action_t handle_key_post(bios_state_t *st, bios_key_t key) {
    switch (key) {
    case BKEY_DEL:
    case BKEY_F2:
    case BKEY_F12:
        st->screen   = BSCR_MAIN;
        st->main_col = 0;
        st->main_row = 0;
        return BACT_NONE;
    case BKEY_ENTER:
    case BKEY_SPACE:
    case BKEY_ESC:
        return BACT_BOOT;
    default:
        if (st->post_wait_key && key != BKEY_NONE) {
            return BACT_BOOT;
        }
        return BACT_NONE;
    }
}

static bios_action_t handle_key_main(bios_state_t *st, bios_key_t key) {
    int left_n  = BIOS_CAT_COUNT;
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
            st->active_cat = (bios_cat_t)st->main_row;
            st->cat_cursor = 0;
            st->screen     = BSCR_CATEGORY;
            return BACT_NONE;
        }
        switch (st->main_row) {
        case RIGHT_HEALTH:
            st->screen = BSCR_HEALTH;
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

    switch (key) {
    case BKEY_UP:
        st->cat_cursor = (st->cat_cursor - 1 + n) % n;
        return BACT_NONE;
    case BKEY_DOWN:
        st->cat_cursor = (st->cat_cursor + 1) % n;
        return BACT_NONE;
    case BKEY_RIGHT:
    case BKEY_PLUS:
    case BKEY_PGDN:
    case BKEY_ENTER:
    case BKEY_SPACE:
        bios_config_cycle(&st->cfg, item_idx, +1);
        return BACT_NONE;
    case BKEY_LEFT:
    case BKEY_MINUS:
    case BKEY_PGUP:
        bios_config_cycle(&st->cfg, item_idx, -1);
        return BACT_NONE;
    case BKEY_F5:
        /* Restore previous values for all items in this category */
        for (int i = 0; i < n; i++) {
            int k = idxs[i];
            st->cfg.val_idx[k] = st->snapshot_cfg.val_idx[k];
            st->cfg.custom[k]  = st->snapshot_cfg.custom[k];
            st->cfg.dirty[k]   = st->snapshot_cfg.dirty[k];
            memcpy(st->cfg.custom_raw[k], st->snapshot_cfg.custom_raw[k],
                   sizeof(st->cfg.custom_raw[k]));
        }
        return BACT_NONE;
    case BKEY_F7:
        /* Load optimized defaults for all items in this category */
        for (int i = 0; i < n; i++) {
            const bios_item_spec_t *it = bios_get_item(idxs[i]);
            if (it) bios_config_set_idx(&st->cfg, idxs[i], it->default_idx);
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
}

bios_action_t bios_ui_handle_key(bios_state_t *st, bios_key_t key) {
    if (key == BKEY_NONE) return BACT_NONE;

    switch (st->screen) {
    case BSCR_POST:
        return handle_key_post(st, key);
    case BSCR_MAIN:
        return handle_key_main(st, key);
    case BSCR_CATEGORY:
        return handle_key_category(st, key);
    case BSCR_HEALTH:
        if (key == BKEY_ESC || key == BKEY_ENTER || key == BKEY_SPACE) {
            st->screen = BSCR_MAIN;
        }
        return BACT_NONE;
    case BSCR_CONFIRM_SAVE:
        if (key == BKEY_Y || key == BKEY_ENTER) {
            return BACT_SAVE_AND_BOOT;
        }
        if (key == BKEY_N || key == BKEY_ESC) {
            st->screen = st->return_screen;
        }
        return BACT_NONE;
    case BSCR_CONFIRM_DISCARD:
        if (key == BKEY_Y || key == BKEY_ENTER) {
            st->cfg = st->snapshot_cfg;
            return BACT_BOOT;
        }
        if (key == BKEY_N || key == BKEY_ESC) {
            st->screen = st->return_screen;
        }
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

    /* Rows 0..1: Award header to the right of the 24x28 emblem (cols 0..3) */
    grid_puts(g, 0, 5, "CIRNO-9 Modular BIOS v9.99PG, An Ice-Fairy Ally", VGA_LGRAY, VGA_BLACK);
    grid_puts(g, 1, 5, "Copyright (C) 1998-2026, 98-Forever Project", VGA_LGRAY, VGA_BLACK);

    /* Row 3: Board/host line */
    grid_puts(g, 3, 1, "98 Forever + Debian 13 QEMU/KVM", VGA_LGRAY, VGA_BLACK);

    /* Rows 5..7: Host CPU + animated Guest & Host RAM count-up */
    char buf[96];
    snprintf(buf, sizeof(buf), "%s (%dT)", st->sys.cpu_model, st->sys.cpu_cores);
    grid_puts_n(g, 5, 1, 60, buf, VGA_LGRAY, VGA_BLACK);

    /* Fast Award-style memory count-up over first 350 ms */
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

    /* Rows 9..11: VirtIO & Stage-3 GPU summary */
    grid_puts(g, 9, 1, "VirtIO Paravirtual BIOS Extension v1.0", VGA_LGRAY, VGA_BLACK);

    grid_puts(g, 10, 1, "Initialize VirtIO Driver Stack... ", VGA_LGRAY, VGA_BLACK);
    if (st->sys.setup_phase == 1) {
        grid_puts(g, 10, 35, "WARN (Setup Phase 1)", VGA_YELLOW, VGA_BLACK);
    } else if (st->sys.setup_phase == 2) {
        grid_puts(g, 10, 35, "WARN (Setup Phase 2)", VGA_YELLOW, VGA_BLACK);
    } else if (!st->sys.kvm_ok) {
        grid_puts(g, 10, 35, "WARN (No KVM / TCG)", VGA_YELLOW, VGA_BLACK);
    } else {
        grid_puts(g, 10, 35, "OK", VGA_LGREEN, VGA_BLACK);
    }

    if (st->sys.stage3_ready) {
        snprintf(buf, sizeof(buf), "Stage-3 GPU Portal Ready (%s)", st->sys.gpu_name);
        grid_puts_n(g, 11, 1, 78, buf, VGA_LGRAY, VGA_BLACK);
    } else {
        grid_puts(g, 11, 1, "Stage-2 2D Fallback Active", VGA_YELLOW, VGA_BLACK);
    }

    /* Row 13: Locked Baka-Proof Backup(R) line with blinking cursor */
    bool blink = ((st->post_elapsed_ms / 400u) & 1u) == 0u;
    if (st->sys.golden_backup_ok) {
        grid_puts(g, 13, 1, blink ? "Baka-Proof Backup(R) On Guard_" : "Baka-Proof Backup(R) On Guard ",
                  VGA_LGRAY, VGA_BLACK);
    } else {
        grid_puts(g, 13, 1, "Baka-Proof Backup(R) Standby (No Golden Image)", VGA_LGRAY, VGA_BLACK);
    }

    /* Rows 23..24: Classic Award footer */
    grid_puts(g, 23, 1, "Press ", VGA_LGRAY, VGA_BLACK);
    grid_puts(g, 23, 7, "DEL", VGA_WHITE, VGA_BLACK);
    grid_puts(g, 23, 10, " to enter SETUP", VGA_LGRAY, VGA_BLACK);
    if (st->post_wait_key) {
        grid_puts(g, 23, 48, "[Press any key to boot Win98SE]", VGA_LGRAY, VGA_BLACK);
    } else if (st->post_delay_sec > 0) {
        int rem = st->post_delay_sec - (int)(st->post_elapsed_ms / 1000u);
        if (rem < 0) rem = 0;
        snprintf(buf, sizeof(buf), "[Booting Win98SE in %ds...]", rem);
        grid_puts(g, 23, 52, buf, VGA_LGRAY, VGA_BLACK);
    }

    snprintf(buf, sizeof(buf), "%s-i440FX-PIIX3-<<98-FOREVER>>",
             st->sys.build_date[0] ? st->sys.build_date : "12/26/2026");
    grid_puts(g, 24, 1, buf, VGA_LGRAY, VGA_BLACK);
}

static void render_main_menu(const bios_state_t *st, bios_grid_t *g) {
    grid_clear(g, VGA_YELLOW, VGA_BLUE);

    /* Title bar */
    grid_puts(g, 0, 15, "CMOS Setup Utility - CIRNO-9 Modular BIOS v9.99PG", VGA_WHITE, VGA_BLUE);

    /* Main 2-column Award frame (rows 1..24) */
    grid_draw_double_box(g, 1, 0, 24, 80, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 1, 39, CP437_DTT, VGA_WHITE, VGA_BLUE);
    for (int r = 2; r <= 17; r++) {
        grid_put_ch(g, r, 39, CP437_VLINE, VGA_WHITE, VGA_BLUE);
    }
    grid_draw_hsep(g, 18, 0, 80, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 18, 39, CP437_SBT, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 21, 0, 80, VGA_WHITE, VGA_BLUE);

    /* Left column: Categories */
    for (int i = 0; i < BIOS_CAT_COUNT; i++) {
        const bios_cat_spec_t *cs = bios_get_category((bios_cat_t)i);
        int row = 3 + i * 2;
        bool sel = (st->main_col == 0 && st->main_row == i);
        uint8_t fg = sel ? VGA_WHITE : VGA_YELLOW;
        uint8_t bg = sel ? VGA_RED   : VGA_BLUE;
        if (sel) grid_fill_rect(g, row, 2, 1, 35, ' ', fg, bg);
        grid_put_ch(g, row, 3, CP437_RTRI, sel ? VGA_YELLOW : VGA_YELLOW, bg);
        grid_puts_n(g, row, 5, 31, cs->title, fg, bg);
    }

    /* Dirty status indicator on left column bottom */
    int dcnt = bios_config_dirty_count(&st->cfg);
    if (dcnt > 0) {
        char dbuf[36];
        snprintf(dbuf, sizeof(dbuf), "* %d unsaved CMOS change(s)", dcnt);
        grid_puts(g, 16, 3, dbuf, VGA_LCYAN, VGA_BLUE);
    } else if (st->cfg.load_warnings > 0) {
        char wbuf[36];
        snprintf(wbuf, sizeof(wbuf), "! %d invalid value(s) reset", st->cfg.load_warnings);
        grid_puts(g, 16, 3, wbuf, VGA_YELLOW, VGA_BLUE);
    }

    /* Right column: Utilities & Exit actions */
    for (int i = 0; i < RIGHT_ITEM_COUNT; i++) {
        int row = 3 + i * 2;
        bool sel = (st->main_col == 1 && st->main_row == i);
        uint8_t fg = sel ? VGA_WHITE : VGA_YELLOW;
        uint8_t bg = sel ? VGA_RED   : VGA_BLUE;
        if (sel) grid_fill_rect(g, row, 41, 1, 37, ' ', fg, bg);
        if (i == RIGHT_HEALTH) {
            grid_put_ch(g, row, 42, CP437_RTRI, VGA_YELLOW, bg);
            grid_puts_n(g, row, 44, 33, k_right_labels[i], fg, bg);
        } else {
            grid_puts_n(g, row, 44, 33, k_right_labels[i], fg, bg);
        }
    }

    /* Hotkey legend (rows 19..20) */
    grid_puts(g, 19, 2, "Esc : Quit (Boot Win98SE)", VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 19, 42, CP437_UP, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 19, 44, CP437_DOWN, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 19, 46, CP437_LEFT, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 19, 48, CP437_RIGHT, VGA_WHITE, VGA_BLUE);
    grid_puts(g, 19, 51, ": Select Item", VGA_WHITE, VGA_BLUE);

    grid_puts(g, 20, 2, "Enter : Open / Run Item", VGA_LCYAN, VGA_BLUE);
    grid_puts(g, 20, 42, "F10      : Save to CMOS & Exit", VGA_WHITE, VGA_BLUE);

    /* 2-line contextual help (rows 22..23) */
    const char *h1 = "";
    const char *h2 = "";
    if (st->main_col == 0) {
        const bios_cat_spec_t *cs = bios_get_category((bios_cat_t)st->main_row);
        if (cs) { h1 = cs->desc_line1; h2 = cs->desc_line2; }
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

    /* Outer Phoenix-Award 2-pane frame (split at col 52) */
    grid_draw_double_box(g, 1, 0, 24, 80, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 1, 52, CP437_DTT, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 3, 0, 80, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 3, 52, CP437_CROSS, VGA_WHITE, VGA_BLUE);
    for (int r = 2; r <= 20; r++) {
        if (r != 3) grid_put_ch(g, r, 52, CP437_VLINE, VGA_WHITE, VGA_BLUE);
    }
    grid_draw_hsep(g, 21, 0, 80, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 21, 52, CP437_SBT, VGA_WHITE, VGA_BLUE);

    /* Pane headers */
    grid_puts_n(g, 2, 2, 48, cs ? cs->title : "", VGA_LCYAN, VGA_BLUE);
    grid_puts(g, 2, 61, "Item Help", VGA_WHITE, VGA_BLUE);

    int idxs[BIOS_MAX_ITEMS];
    int n = bios_items_in_category(st->active_cat, idxs, BIOS_MAX_ITEMS);
    int cur = st->cat_cursor;
    if (cur < 0) cur = 0;
    if (cur >= n && n > 0) cur = n - 1;

    /* Left pane items (up to 12 rows starting at row 5) */
    for (int i = 0; i < n && i < 12; i++) {
        int item_idx = idxs[i];
        const bios_item_spec_t *it = bios_get_item(item_idx);
        int row = 5 + i;
        bool sel = (i == cur);
        uint8_t bg = sel ? VGA_RED : VGA_BLUE;
        uint8_t lfg = sel ? VGA_YELLOW : VGA_YELLOW;
        uint8_t vfg = sel ? VGA_WHITE  : VGA_WHITE;

        if (sel) {
            grid_fill_rect(g, row, 1, 1, 51, ' ', VGA_WHITE, VGA_RED);
            grid_put_ch(g, row, 2, CP437_RTRI, VGA_YELLOW, VGA_RED);
        } else if (st->cfg.dirty[item_idx]) {
            grid_put_ch(g, row, 2, '*', VGA_LCYAN, VGA_BLUE);
        }
        grid_puts_n(g, row, 4, 24, it->label, lfg, bg);

        char vbuf[24];
        snprintf(vbuf, sizeof(vbuf), "[%-19.19s]", bios_config_get_label(&st->cfg, item_idx));
        grid_puts_n(g, row, 29, 22, vbuf, vfg, bg);
    }

    /* Live host summary line at row 19 of left pane */
    char hsum[64];
    snprintf(hsum, sizeof(hsum), "Host: %.26s | %dT | %lluMB",
             st->sys.cpu_model, st->sys.cpu_cores,
             (unsigned long long)(st->sys.host_ram_kb / 1024ULL));
    grid_puts_n(g, 19, 2, 49, hsum, VGA_LCYAN, VGA_BLUE);

    /* Right pane: Item Help + Options list for currently selected item */
    if (n > 0) {
        int item_idx = idxs[cur];
        const bios_item_spec_t *it = bios_get_item(item_idx);
        grid_puts(g, 4, 54, "Menu Level ", VGA_LCYAN, VGA_BLUE);
        grid_put_ch(g, 4, 65, CP437_RTRI, VGA_LCYAN, VGA_BLUE);

        int hr = 6;
        for (int j = 0; j < 6 && it->help[j] && hr < 13; j++, hr++) {
            grid_puts_n(g, hr, 54, 24, it->help[j], VGA_WHITE, VGA_BLUE);
        }

        grid_puts(g, 13, 54, "Options:", VGA_YELLOW, VGA_BLUE);
        int cur_oi = st->cfg.val_idx[item_idx];
        for (int oi = 0; oi < it->opt_count && (14 + oi) <= 20; oi++) {
            bool active = (!st->cfg.custom[item_idx] && oi == cur_oi);
            grid_put_ch(g, 14 + oi, 54, active ? CP437_RTRI : ' ', VGA_LCYAN, VGA_BLUE);
            grid_puts_n(g, 14 + oi, 56, 22, it->opts[oi].label,
                        active ? VGA_LCYAN : VGA_LGRAY, VGA_BLUE);
        }
    }

    /* Bottom hotkey bar (rows 22..23) */
    grid_put_ch(g, 22, 2, CP437_UP, VGA_WHITE, VGA_BLUE);
    grid_put_ch(g, 22, 3, CP437_DOWN, VGA_WHITE, VGA_BLUE);
    grid_puts(g, 22, 4, ":Move  Enter/+/-:Value  F5:Prev  F7:Defaults", VGA_WHITE, VGA_BLUE);
    grid_puts(g, 23, 2, "F10:Save to CMOS & Exit   ESC:Back to Main Menu", VGA_LCYAN, VGA_BLUE);
}

static void render_health(const bios_state_t *st, bios_grid_t *g) {
    grid_clear(g, VGA_YELLOW, VGA_BLUE);
    grid_puts(g, 0, 14, "CMOS Setup Utility - CIRNO-9 BIOS  (PC Health)", VGA_WHITE, VGA_BLUE);
    grid_draw_double_box(g, 1, 0, 24, 80, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 3, 0, 80, VGA_WHITE, VGA_BLUE);
    grid_draw_hsep(g, 21, 0, 80, VGA_WHITE, VGA_BLUE);

    grid_puts(g, 2, 2, "PC Health Status & Hardware Telemetry", VGA_LCYAN, VGA_BLUE);

    char buf[160];
    snprintf(buf, sizeof(buf), "Host Processor        : %.42s (%d Threads)", st->sys.cpu_model, st->sys.cpu_cores);
    grid_puts_n(g, 5, 3, 74, buf, VGA_WHITE, VGA_BLUE);

    snprintf(buf, sizeof(buf), "Host Physical Memory  : %llu MB", (unsigned long long)(st->sys.host_ram_kb / 1024ULL));
    grid_puts_n(g, 6, 3, 74, buf, VGA_WHITE, VGA_BLUE);

    snprintf(buf, sizeof(buf), "Guest Win98 Memory    : %llu MB", (unsigned long long)(st->sys.guest_ram_kb / 1024ULL));
    grid_puts_n(g, 7, 3, 74, buf, VGA_WHITE, VGA_BLUE);

    snprintf(buf, sizeof(buf), "Active GPU / Driver   : %.40s [%.16s]", st->sys.gpu_name, st->sys.gpu_driver);
    grid_puts_n(g, 9, 3, 74, buf, VGA_WHITE, VGA_BLUE);

    snprintf(buf, sizeof(buf), "KVM Hardware Accel    : %s", st->sys.kvm_ok ? "ENABLED (/dev/kvm)" : "UNAVAILABLE (TCG)");
    grid_puts_n(g, 10, 3, 74, buf, st->sys.kvm_ok ? VGA_LGREEN : VGA_YELLOW, VGA_BLUE);

    snprintf(buf, sizeof(buf), "Zero-Copy udmabuf     : %s", st->sys.udmabuf_ok ? "READY (/dev/udmabuf)" : "UNAVAILABLE");
    grid_puts_n(g, 11, 3, 74, buf, st->sys.udmabuf_ok ? VGA_LGREEN : VGA_YELLOW, VGA_BLUE);

    snprintf(buf, sizeof(buf), "Stage-3 Compositor    : %s", st->sys.stage3_ready ? "READY (DMA-BUF GLES3)" : "FALLBACK (Stage-2)");
    grid_puts_n(g, 12, 3, 74, buf, st->sys.stage3_ready ? VGA_LGREEN : VGA_YELLOW, VGA_BLUE);

    snprintf(buf, sizeof(buf), "Baka-Proof Backup(R)  : %s",
             st->sys.golden_backup_ok ? "ON GUARD (Golden Image Sealed)" : "NOT SEALED YET");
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

    grid_puts(g, 22, 3, "Press ESC or Enter to return to Main Menu.", VGA_WHITE, VGA_BLUE);
}

static void render_modal_box(bios_grid_t *g, const char *title, const char *line1,
                             const char *line2, uint8_t bg) {
    int w = 52;
    int h = (line2 && line2[0]) ? 7 : 6;
    int r0 = (BIOS_ROWS - h) / 2;
    int c0 = (BIOS_COLS - w) / 2;
    /* Drop shadow */
    grid_fill_rect(g, r0 + 1, c0 + 2, h, w, ' ', VGA_BLACK, VGA_BLACK);
    /* Box body */
    grid_fill_rect(g, r0, c0, h, w, ' ', VGA_WHITE, bg);
    grid_draw_double_box(g, r0, c0, h, w, VGA_YELLOW, bg);
    if (title && title[0]) {
        int tc = c0 + (w - (int)strlen(title)) / 2;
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
    case BSCR_POST:
        render_post(st, grid);
        return;
    case BSCR_MAIN:
        render_main_menu(st, grid);
        return;
    case BSCR_CATEGORY:
        render_category(st, grid);
        return;
    case BSCR_HEALTH:
        render_health(st, grid);
        return;
    case BSCR_CONFIRM_SAVE:
    case BSCR_CONFIRM_DISCARD:
    case BSCR_CONFIRM_OPTIMIZED:
    case BSCR_CONFIRM_SAFE:
    case BSCR_MESSAGE:
        if (st->return_screen == BSCR_CATEGORY) {
            render_category(st, grid);
        } else {
            render_main_menu(st, grid);
        }
        break;
    }

    if (st->screen == BSCR_CONFIRM_SAVE) {
        char sub[48];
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
                         "3072MB, Stage-3, 2M Hugepages, Flat Mouse",
                         "[Y / Enter] Load   [N / Esc] Cancel", VGA_RED);
    } else if (st->screen == BSCR_CONFIRM_SAFE) {
        render_modal_box(grid, "Load Safe (Stage-2) Defaults (Y/N)?",
                         "512MB, 2D VGA, Stage-2 GTK, Verbose Logs",
                         "[Y / Enter] Load   [N / Esc] Cancel", VGA_RED);
    } else if (st->screen == BSCR_MESSAGE) {
        render_modal_box(grid, st->msg_title, st->msg_body,
                         "Press Enter or ESC to continue",
                         st->msg_is_error ? VGA_RED : VGA_CYAN);
    }
}
