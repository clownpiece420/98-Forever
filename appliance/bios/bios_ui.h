/*
 * bios_ui.h - Pure, deterministic Award v4.51PG POST & CMOS Setup state machine
 *
 * Completely decoupled from framebuffer/TTY/filesystem I/O so every navigation
 * path, confirmation modal, dirty check, and 80x25 CP437 screen render can be
 * exhaustively unit-tested in-process.
 */
#ifndef CIRNO_BIOS_UI_H
#define CIRNO_BIOS_UI_H

#include "bios_schema.h"
#include "bios_sysinfo.h"

#include <stdbool.h>
#include <stdint.h>

#define BIOS_COLS 80
#define BIOS_ROWS 25

/* IBM VGA 16-color indices */
enum {
    VGA_BLACK     = 0,
    VGA_BLUE      = 1,
    VGA_GREEN     = 2,
    VGA_CYAN      = 3,
    VGA_RED       = 4,
    VGA_MAGENTA   = 5,
    VGA_BROWN     = 6,
    VGA_LGRAY     = 7,
    VGA_DGRAY     = 8,
    VGA_LBLUE     = 9,
    VGA_LGREEN    = 10,
    VGA_LCYAN     = 11,
    VGA_LRED      = 12,
    VGA_LMAGENTA  = 13,
    VGA_YELLOW    = 14,
    VGA_WHITE     = 15,
};

/* CP437 glyph codes used by the Award UI */
#define CP437_RTRI   0x10u  /* ► */
#define CP437_LTRI   0x11u  /* ◄ */
#define CP437_UP     0x18u  /* ↑ */
#define CP437_DOWN   0x19u  /* ↓ */
#define CP437_RIGHT  0x1Au  /* → */
#define CP437_LEFT   0x1Bu  /* ← */
#define CP437_VLINE  0xB3u  /* │ */
#define CP437_DVLINE 0xBAu  /* ║ */
#define CP437_DUR    0xBBu  /* ╗ */
#define CP437_DLR    0xBCu  /* ╝ */
#define CP437_HLINE  0xC4u  /* ─ */
#define CP437_CROSS  0xC5u  /* ┼ */
#define CP437_DVL    0xC7u  /* ╟ */
#define CP437_DVR    0xB6u  /* ╢ */
#define CP437_DLL    0xC8u  /* ╚ */
#define CP437_DUL    0xC9u  /* ╔ */
#define CP437_DHLINE 0xCDu  /* ═ */
#define CP437_DTT    0xD1u  /* ╤ */
#define CP437_DBT    0xCFu  /* ╧ */
#define CP437_SBT    0xC1u  /* ┴ */
#define CP437_UL     0xDAu  /* ┌ */
#define CP437_UR     0xBFu  /* ┐ */
#define CP437_LL     0xC0u  /* └ */
#define CP437_LR     0xD9u  /* ┘ */

typedef struct {
    uint8_t ch;
    uint8_t fg;
    uint8_t bg;
} bios_cell_t;

typedef struct {
    bios_cell_t cells[BIOS_ROWS][BIOS_COLS];
    bool        draw_post_sprites; /* True on SCR_POST -> VGA renderer blits emblem + EPA badge */
} bios_grid_t;

typedef enum {
    BKEY_NONE = 0,
    BKEY_UP,
    BKEY_DOWN,
    BKEY_LEFT,
    BKEY_RIGHT,
    BKEY_ENTER,
    BKEY_ESC,
    BKEY_SPACE,
    BKEY_DEL,
    BKEY_PLUS,
    BKEY_MINUS,
    BKEY_PGUP,
    BKEY_PGDN,
    BKEY_F2,
    BKEY_F5,
    BKEY_F7,
    BKEY_F9,
    BKEY_F10,
    BKEY_F12,
    BKEY_Y,
    BKEY_N,
    BKEY_Q,
    BKEY_OTHER,
} bios_key_t;

typedef enum {
    BSCR_POST = 0,
    BSCR_MAIN,
    BSCR_CATEGORY,
    BSCR_HEALTH,
    BSCR_CONFIRM_SAVE,
    BSCR_CONFIRM_DISCARD,
    BSCR_CONFIRM_OPTIMIZED,
    BSCR_CONFIRM_SAFE,
    BSCR_MESSAGE,
} bios_screen_t;

typedef enum {
    BACT_NONE = 0,
    BACT_BOOT,           /* Continue booting Win98SE normally */
    BACT_SAVE_AND_BOOT,  /* Caller must persist cfg, then boot (or show error via bios_ui_show_message) */
    BACT_DROP_SHELL,     /* Drop to emergency Linux shell */
} bios_action_t;

typedef struct {
    bios_screen_t  screen;
    bios_screen_t  return_screen;   /* Screen behind modal confirm/message dialog */
    bios_config_t  cfg;             /* Working config */
    bios_config_t  snapshot_cfg;    /* Baseline for F5 (Previous Values) & discard */
    bios_sysinfo_t sys;

    /* POST animation & timer */
    uint32_t       post_elapsed_ms;
    int            post_delay_sec;  /* 0=immediate, >0=seconds, -1=wait for keypress */
    bool           post_wait_key;

    /* Main menu 2-column cursor: col 0 (0..4) | col 1 (0..5) */
    int            main_col;
    int            main_row;

    /* Category submenu */
    bios_cat_t     active_cat;
    int            cat_cursor;

    /* Modal status/error message */
    char           msg_title[48];
    char           msg_body[160];
    bool           msg_is_error;
} bios_state_t;

void          bios_ui_init(bios_state_t *st, const bios_config_t *loaded_cfg,
                           const bios_sysinfo_t *sys, bool start_in_post);
bios_action_t bios_ui_tick(bios_state_t *st, uint32_t dt_ms);
bios_action_t bios_ui_handle_key(bios_state_t *st, bios_key_t key);
void          bios_ui_show_message(bios_state_t *st, const char *title,
                                   const char *body, bool is_error);
void          bios_ui_render(const bios_state_t *st, bios_grid_t *grid);

#endif /* CIRNO_BIOS_UI_H */
