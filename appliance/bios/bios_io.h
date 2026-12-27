/*
 * bios_io.h - Framebuffer (/dev/fb0), ANSI UTF-8 terminal, and raw keyboard I/O
 */
#ifndef CIRNO_BIOS_IO_H
#define CIRNO_BIOS_IO_H

#include "bios_ui.h"
#include "bios_vga.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    BIO_MODE_AUTO = 0,  /* Prefer /dev/fb0 if interactive Linux tty, else ANSI TUI */
    BIO_MODE_FB,        /* Force /dev/fb0 direct framebuffer */
    BIO_MODE_TUI,       /* Force ANSI 16-color UTF-8 terminal */
} bios_io_mode_t;

typedef struct {
    bios_io_mode_t   active_mode;
    int              fb_fd;
    uint8_t         *fb_map;
    uint8_t         *fb_shadow;
    size_t           fb_map_len;
    bool             fb_use_pwrite;
    char             fb_id[16];
    uint64_t         fb_rdev;
    bios_fb_target_t fb_target;
    bios_vga_fb_t   *vga_buf;
    int              tty_fd;
    int              tty_out_fd;
    bool             owns_tty_fd;
    bool             owns_tty_out;
    bool             kd_graphics;
    bool             preserve_fb_on_close;
    bool             raw_active;
    bool             alt_screen;
    bool             eof;
} bios_io_t;

int        bios_io_open(bios_io_t *io, bios_io_mode_t req_mode, const char *fb_dev);
int        bios_io_open_tty(bios_io_t *io, bios_io_mode_t req_mode,
                            const char *fb_dev, const char *tty_path);
void       bios_io_close(bios_io_t *io);
void       bios_io_present(bios_io_t *io, const bios_grid_t *grid);
bios_key_t bios_io_poll_key(bios_io_t *io, int timeout_ms);

/* Detect early-boot simpledrm -> real DRM /dev/fb0 resolution/stride mode switch
 * and cleanly reopen/remap the framebuffer. Returns true if geometry changed. */
bool       bios_io_check_fb_reopen(bios_io_t *io, const char *fb_dev);

/* Self-heal raw TTY mode if an external boot service (e.g. setupcon) resets ICANON/ECHO. */
void       bios_io_ensure_raw_tty(bios_io_t *io);

/* Pure escape-sequence decoder (exposed for unit tests) */
bios_key_t bios_io_parse_seq(const uint8_t *buf, size_t len);

#endif /* CIRNO_BIOS_IO_H */
