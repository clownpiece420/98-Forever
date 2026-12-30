/*
 * bios_ui.h - Pure, deterministic Award v4.51PG POST & CMOS Setup state machine
 *
 * Completely decoupled from framebuffer/TTY I/O; backup, log, and media hooks
 * are injectable via bios_runtime_ctx_t so every interactive screen, modal,
 * confirmation guard, and 80x25 CP437 render can be exhaustively unit-tested.
 */
#ifndef CIRNO_BIOS_UI_H
#define CIRNO_BIOS_UI_H

#include "bios_backup.h"
#include "bios_logs.h"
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
#define CP437_FULL   0xDBu  /* █ */
#define CP437_LOWER  0xDCu  /* ▄ */
#define CP437_UPPER  0xDFu  /* ▀ */

#define BIOS_QR_MAX_SIZE 73

typedef struct {
    uint8_t ch;
    uint8_t fg;
    uint8_t bg;
} bios_cell_t;

typedef struct {
    bios_cell_t cells[BIOS_ROWS][BIOS_COLS];
    bool        draw_post_sprites; /* True on BSCR_POST -> VGA renderer blits emblem + EPA badge */
    bool        draw_qr;           /* True on BSCR_CRASH_QR -> VGA renderer blits pixel-sharp QR */
    uint8_t     qr_size;
    uint8_t     qr_bits[BIOS_QR_MAX_SIZE][BIOS_QR_MAX_SIZE];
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
    BKEY_TAB,
    BKEY_BACKSPACE,
    BKEY_DEL,
    BKEY_HOME,
    BKEY_END,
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
    BKEY_C,
    BKEY_R,
    BKEY_D,
    BKEY_G,
    BKEY_K,
    BKEY_L,
    BKEY_U,
    BKEY_I,
    BKEY_1,
    BKEY_2,
    BKEY_3,
    BKEY_4,
    BKEY_5,
    BKEY_OTHER,
} bios_key_t;

typedef enum {
    BSCR_POST = 0,
    BSCR_MAIN,
    BSCR_CATEGORY,
    BSCR_MEDIA,
    BSCR_BACKUP,
    BSCR_HEALTH,
    BSCR_LOGVIEW,
    BSCR_NETWORK,
    BSCR_CRASH_QR,
    BSCR_CONFIRM_SAVE,
    BSCR_CONFIRM_DISCARD,
    BSCR_CONFIRM_OPTIMIZED,
    BSCR_CONFIRM_SAFE,
    BSCR_CONFIRM_SNAP_APPLY,
    BSCR_CONFIRM_SNAP_DEL,
    BSCR_CONFIRM_GOLDEN,
    BSCR_CONFIRM_UPLOAD,
    BSCR_CONFIRM_UPDATE,
    BSCR_MESSAGE,
} bios_screen_t;

typedef struct {
    bool    ok;
    char    paste_url[96];
    char    provider[32];
    char    issue_url[384];
    char    zip_path[160];
    char    signature[64];
    char    error_msg[128];
    uint8_t qr_size;
    uint8_t qr_bits[BIOS_QR_MAX_SIZE][BIOS_QR_MAX_SIZE];
} bios_qr_result_t;

typedef enum {
    BACT_NONE = 0,
    BACT_BOOT,           /* Continue booting Win98SE normally */
    BACT_SAVE_AND_BOOT,  /* Caller must persist cfg, then boot (or show error via bios_ui_show_message) */
    BACT_DROP_SHELL,     /* Drop to emergency Linux shell */
} bios_action_t;

typedef struct {
    const char              *disk_path;
    const char              *golden_path;
    const char              *resync_flag_path;
    const char              *log_dir;
    const bios_backup_ops_t *backup_ops;
    /* Optional mockable hooks (NULL -> default real implementations) */
    int (*media_scan)(bios_item_kind_t kind, bios_media_list_t *out);
    int (*log_load)(const char *log_dir, int tab, bios_log_buf_t *out);
    void (*refresh_sysinfo)(bios_sysinfo_t *sys, int guest_ram_mb,
                            const char *disk_path, const char *golden_path);
    int (*upload_crash)(const char *log_dir, bios_qr_result_t *out);
    int (*check_update)(char *msg_buf, size_t msg_sz, bool *avail_out,
                        char *latest_out, size_t latest_sz);
    int (*apply_update)(char *msg_buf, size_t msg_sz);
} bios_runtime_ctx_t;

typedef struct {
    bios_screen_t      screen;
    bios_screen_t      return_screen;   /* Screen behind modal confirm/message dialog */
    bios_config_t      cfg;             /* Working config */
    bios_config_t      snapshot_cfg;    /* Baseline for F5 (Previous Values) & discard */
    bios_sysinfo_t     sys;
    bios_runtime_ctx_t rt;

    /* POST animation & timer */
    uint32_t           post_elapsed_ms;
    uint32_t           post_ready_ms;   /* Elapsed ms since host drivers became ready */
    int                post_delay_sec;  /* 0=immediate, >0=seconds, -1=wait for keypress */
    bool               post_wait_key;
    bool               post_hold_boot;       /* Hold POST while initramfs/host GPU initializes */
    bool               post_wait_config;     /* Show WAIT for Memory Test until real rootfs conf is loaded */
    bool               post_entering_setup;  /* Visual "[Entering SETUP...]" ack during early boot */

    /* Main menu 2-column cursor: col 0 (0..5) | col 1 (0..7) */
    int                main_col;
    int                main_row;

    /* Category submenu */
    bios_cat_t         active_cat;
    int                cat_cursor;
    int                cat_scroll;

    /* Virtual Media picker (BSCR_MEDIA) */
    int                media_item_idx;
    bios_media_list_t  media_list;
    int                media_cursor;
    int                media_scroll;

    /* Baka-Proof Backup Manager (BSCR_BACKUP) */
    bios_backup_list_t backups;
    int                backup_cursor;
    int                backup_scroll;
    char               backup_status[80];
    bool               backup_status_err;

    /* Built-in 5-Tab Log Viewer (BSCR_LOGVIEW) & Crash QR Screen (BSCR_CRASH_QR) */
    int                log_tab;
    int                log_scroll;
    bios_log_buf_t     log_buf;
    bios_qr_result_t   crash_qr;

    /* Network / Update status line on BSCR_NETWORK */
    char               net_status[80];
    bool               net_status_err;

    /* Modal status/error message */
    char               msg_title[48];
    char               msg_body[160];
    bool               msg_is_error;
} bios_state_t;

void          bios_ui_init(bios_state_t *st, const bios_config_t *loaded_cfg,
                           const bios_sysinfo_t *sys, bool start_in_post);
void          bios_ui_set_runtime(bios_state_t *st, const bios_runtime_ctx_t *rt);
bios_action_t bios_ui_tick(bios_state_t *st, uint32_t dt_ms);
bios_action_t bios_ui_handle_key(bios_state_t *st, bios_key_t key);
void          bios_ui_show_message(bios_state_t *st, const char *title,
                                   const char *body, bool is_error);
void          bios_ui_render(const bios_state_t *st, bios_grid_t *grid);

/* Helpers to open/refresh interactive screens (also used by --dump-ppm & tests) */
void          bios_ui_open_backup(bios_state_t *st);
void          bios_ui_open_logview(bios_state_t *st, int tab);
void          bios_ui_open_media_picker(bios_state_t *st, int item_idx);

#endif /* CIRNO_BIOS_UI_H */
