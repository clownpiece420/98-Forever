/*
 * bios_io.c - Direct /dev/fb0 framebuffer (pwrite + mmap fallback), KD_GRAPHICS,
 *             ANSI UTF-8 TUI, and raw termios keyboard
 */
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "bios_io.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <linux/vt.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

static struct termios g_saved_tio;
static int            g_saved_tty_fd   = -1;
static int            g_saved_out_fd   = STDOUT_FILENO;
static int            g_saved_kd_fd    = -1;
static bool           g_have_saved_tio = false;
static bool           g_in_alt_screen  = false;
static bool           g_cursor_hidden  = false;
static bool           g_kd_graphics    = false;

static void write_all_fd(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t wr = write(fd, buf + off, len - off);
        if (wr <= 0) {
            if (wr < 0 && errno == EINTR) continue;
            break;
        }
        off += (size_t)wr;
    }
}

static void restore_tty_atexit(void) {
    if (g_kd_graphics && g_saved_kd_fd >= 0) {
        (void)ioctl(g_saved_kd_fd, KDSETMODE, KD_TEXT);
        g_kd_graphics = false;
        g_saved_kd_fd = -1;
    }
    int out_fd = (g_saved_out_fd >= 0) ? g_saved_out_fd : STDOUT_FILENO;
    if (g_in_alt_screen) {
        const char *rst = "\x1b[0m\x1b[?25h\x1b[?1049l";
        write_all_fd(out_fd, rst, strlen(rst));
        g_in_alt_screen = false;
        g_cursor_hidden = false;
    } else if (g_cursor_hidden) {
        const char *show = "\x1b[0m\x1b[?25h";
        write_all_fd(out_fd, show, strlen(show));
        g_cursor_hidden = false;
    }
    if (g_have_saved_tio && g_saved_tty_fd >= 0) {
        (void)tcsetattr(g_saved_tty_fd, TCSANOW, &g_saved_tio);
        g_have_saved_tio = false;
    }
}

static void resolve_tty_out(bios_io_t *io, const char *tty_path) {
    if (tty_path && tty_path[0]) {
        int fd = open(tty_path, O_RDWR | O_NOCTTY | O_CLOEXEC);
        if (fd >= 0) {
            io->tty_fd       = fd;
            io->tty_out_fd   = fd;
            io->owns_tty_fd  = true;
            io->owns_tty_out = false;
            g_saved_out_fd   = fd;
            return;
        }
    }
    io->tty_fd      = STDIN_FILENO;
    io->owns_tty_fd = false;
    if (isatty(STDOUT_FILENO)) {
        io->tty_out_fd   = STDOUT_FILENO;
        io->owns_tty_out = false;
    } else {
        /* When systemd StandardOutput=journal+console, stdout is NOT the TTY!
         * Open controlling /dev/tty directly so cursor hiding & TUI fallback paint tty1. */
        int fd = open("/dev/tty", O_WRONLY | O_CLOEXEC);
        if (fd >= 0) {
            io->tty_out_fd   = fd;
            io->owns_tty_out = true;
        } else {
            io->tty_out_fd   = STDOUT_FILENO;
            io->owns_tty_out = false;
        }
    }
    g_saved_out_fd = io->tty_out_fd;
}

static bool is_linux_vt_console(int fd) {
    if (getenv("SSH_TTY")) return false;
    struct vt_stat vts;
    if (fd >= 0 && ioctl(fd, VT_GETSTATE, &vts) == 0) return true;
    const char *tn = (fd >= 0) ? ttyname(fd) : NULL;
    if (tn && strncmp(tn, "/dev/tty", 8) == 0 && tn[8] >= '1' && tn[8] <= '9') return true;
    const char *term = getenv("TERM");
    return (term && strcmp(term, "linux") == 0);
}

static void enable_raw_tty(bios_io_t *io) {
    if (io->tty_fd < 0 || !isatty(io->tty_fd)) return;
    if (tcgetattr(io->tty_fd, &g_saved_tio) != 0) return;
    g_saved_tty_fd   = io->tty_fd;
    g_have_saved_tio = true;
    atexit(restore_tty_atexit);

    struct termios raw = g_saved_tio;
    raw.c_iflag &= (tcflag_t)~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
    raw.c_lflag &= (tcflag_t)~(ECHO | ECHONL | ICANON | IEXTEN);
    raw.c_cc[VMIN]  = 0;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(io->tty_fd, TCSANOW, &raw) == 0) {
        io->raw_active = true;
    }
}

void bios_io_ensure_raw_tty(bios_io_t *io) {
    if (!io || !io->raw_active || io->tty_fd < 0) return;
    struct termios cur;
    if (tcgetattr(io->tty_fd, &cur) != 0) return;
    if ((cur.c_lflag & (ECHO | ICANON)) != 0) {
        cur.c_iflag &= (tcflag_t)~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
        cur.c_lflag &= (tcflag_t)~(ECHO | ECHONL | ICANON | IEXTEN);
        cur.c_cc[VMIN]  = 0;
        cur.c_cc[VTIME] = 0;
        (void)tcsetattr(io->tty_fd, TCSANOW, &cur);
    }
}

static int pwrite_all_fb(int fd, const uint8_t *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t wr = pwrite(fd, buf + off, len - off, (off_t)off);
        if (wr < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        if (wr == 0) return -EIO;
        off += (size_t)wr;
    }
    return 0;
}

static int try_open_fb(bios_io_t *io, const char *fb_dev) {
    const char *dev = (fb_dev && fb_dev[0]) ? fb_dev : "/dev/fb0";
    int fd = open(dev, O_RDWR | O_CLOEXEC);
    if (fd < 0) return -errno;

    struct stat fst;
    if (fstat(fd, &fst) != 0) {
        int e = errno ? errno : EIO;
        close(fd);
        return -e;
    }

    struct fb_var_screeninfo vinfo;
    struct fb_fix_screeninfo finfo;
    if (ioctl(fd, FBIOGET_VSCREENINFO, &vinfo) != 0 ||
        ioctl(fd, FBIOGET_FSCREENINFO, &finfo) != 0) {
        int e = errno ? errno : EIO;
        close(fd);
        return -e;
    }
    if (vinfo.bits_per_pixel != 32 && vinfo.bits_per_pixel != 16) {
        close(fd);
        return -ENOTSUP;
    }
    if (vinfo.xres == 0 || vinfo.yres == 0 || finfo.line_length == 0 ||
        vinfo.xres > 16384 || vinfo.yres > 16384) {
        close(fd);
        return -EINVAL;
    }
    if (vinfo.bits_per_pixel == 32 &&
        (vinfo.red.offset > 24 || vinfo.green.offset > 24 || vinfo.blue.offset > 24)) {
        close(fd);
        return -EINVAL;
    }
    size_t row_bytes = (size_t)vinfo.xres * (size_t)(vinfo.bits_per_pixel / 8u);
    if (row_bytes > (size_t)finfo.line_length) {
        close(fd);
        return -EINVAL;
    }
    /* Reject geometries whose framebuffer exceeds smem_len (prevents OOB writes!) */
    if ((size_t)finfo.line_length > SIZE_MAX / (size_t)vinfo.yres) {
        close(fd);
        return -EINVAL;
    }
    size_t map_len = (size_t)finfo.line_length * (size_t)vinfo.yres;
    if (map_len == 0 || map_len > (size_t)finfo.smem_len) {
        close(fd);
        return -EINVAL;
    }

    /* Best-effort unblank so sleeping/blanked consoles wake immediately */
    (void)ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK);

    uint8_t *shadow = calloc(1, map_len);
    if (!shadow) {
        close(fd);
        return -ENOMEM;
    }

    /* Optional mmap fallback if pwrite() is unsupported on an exotic fb driver */
    uint8_t *map = mmap(NULL, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        map = NULL;
    }

    if (!io->vga_buf) {
        io->vga_buf = calloc(1, sizeof(*io->vga_buf));
        if (!io->vga_buf) {
            if (map) munmap(map, map_len);
            free(shadow);
            close(fd);
            return -ENOMEM;
        }
    }

    io->fb_fd                  = fd;
    io->fb_map                 = map;
    io->fb_shadow              = shadow;
    io->fb_map_len             = map_len;
    io->fb_use_pwrite          = true;
    io->fb_rdev                = (uint64_t)fst.st_rdev;
    memcpy(io->fb_id, finfo.id, sizeof(io->fb_id));
    io->fb_target.base         = shadow;
    io->fb_target.width        = (int)vinfo.xres;
    io->fb_target.height       = (int)vinfo.yres;
    io->fb_target.stride_bytes = (int)finfo.line_length;
    io->fb_target.bpp          = (int)vinfo.bits_per_pixel;
    io->fb_target.r_off        = (int)vinfo.red.offset;
    io->fb_target.g_off        = (int)vinfo.green.offset;
    io->fb_target.b_off        = (int)vinfo.blue.offset;
    io->active_mode            = BIO_MODE_FB;
    return 0;
}

static void release_fb_mapping(bios_io_t *io, bool clear_fb) {
    if (clear_fb && io->fb_shadow && io->fb_map_len > 0) {
        memset(io->fb_shadow, 0, io->fb_map_len);
        if (io->fb_fd >= 0 && io->fb_use_pwrite) {
            if (pwrite_all_fb(io->fb_fd, io->fb_shadow, io->fb_map_len) != 0 && io->fb_map) {
                memcpy(io->fb_map, io->fb_shadow, io->fb_map_len);
            }
        } else if (io->fb_map) {
            memcpy(io->fb_map, io->fb_shadow, io->fb_map_len);
        }
    }
    if (io->fb_map) {
        munmap(io->fb_map, io->fb_map_len);
        io->fb_map = NULL;
    }
    if (io->fb_shadow) {
        free(io->fb_shadow);
        io->fb_shadow = NULL;
    }
    io->fb_map_len = 0;
    if (io->fb_fd >= 0) {
        close(io->fb_fd);
        io->fb_fd = -1;
    }
    io->fb_target.base = NULL;
    memset(io->fb_id, 0, sizeof(io->fb_id));
    io->fb_rdev = 0;
}

bool bios_io_check_fb_reopen(bios_io_t *io, const char *fb_dev) {
    if (!io || io->active_mode != BIO_MODE_FB) return false;
    const char *dev = (fb_dev && fb_dev[0]) ? fb_dev : "/dev/fb0";

    bool had_fb = (io->fb_shadow != NULL && io->fb_fd >= 0);
    bool need_reopen = !had_fb;
    if (!need_reopen) {
        struct stat st;
        struct fb_var_screeninfo vinfo;
        struct fb_fix_screeninfo finfo;
        if (stat(dev, &st) != 0 || (uint64_t)st.st_rdev != io->fb_rdev ||
            ioctl(io->fb_fd, FBIOGET_VSCREENINFO, &vinfo) != 0 ||
            ioctl(io->fb_fd, FBIOGET_FSCREENINFO, &finfo) != 0) {
            need_reopen = true;
        } else if (memcmp(finfo.id, io->fb_id, sizeof(io->fb_id)) != 0 ||
                   (int)vinfo.xres != io->fb_target.width ||
                   (int)vinfo.yres != io->fb_target.height ||
                   (int)finfo.line_length != io->fb_target.stride_bytes ||
                   (int)vinfo.bits_per_pixel != io->fb_target.bpp ||
                   (int)vinfo.red.offset != io->fb_target.r_off ||
                   (int)vinfo.green.offset != io->fb_target.g_off ||
                   (int)vinfo.blue.offset != io->fb_target.b_off) {
            need_reopen = true;
        }
    }
    if (!need_reopen) return false;

    release_fb_mapping(io, false);
    if (try_open_fb(io, fb_dev) == 0) {
        return true;
    }
    /* Transitioned from active /dev/fb0 -> unavailable during DRM handoff: clear VT & force ANSI repaint */
    if (had_fb && !io->kd_graphics && io->tty_out_fd >= 0) {
        const char *clr = "\x1b[2J\x1b[H";
        write_all_fd(io->tty_out_fd, clr, strlen(clr));
        return true;
    }
    return false;
}

int bios_io_open_tty(bios_io_t *io, bios_io_mode_t req_mode,
                     const char *fb_dev, const char *tty_path) {
    memset(io, 0, sizeof(*io));
    io->fb_fd      = -1;
    io->tty_fd     = STDIN_FILENO;
    io->tty_out_fd = STDOUT_FILENO;
    resolve_tty_out(io, tty_path);

    bool want_fb = false;
    if (req_mode == BIO_MODE_FB) {
        want_fb = true;
    } else if (req_mode == BIO_MODE_AUTO) {
        if (is_linux_vt_console(io->tty_out_fd) || is_linux_vt_console(io->tty_fd)) {
            want_fb = true;
        }
    }

    if (want_fb) {
        if (try_open_fb(io, fb_dev) == 0) {
            enable_raw_tty(io);
            int vt_fd = (io->tty_out_fd >= 0 && is_linux_vt_console(io->tty_out_fd))
                            ? io->tty_out_fd
                            : ((io->tty_fd >= 0 && is_linux_vt_console(io->tty_fd)) ? io->tty_fd : -1);
            if (vt_fd >= 0) {
                /* Lock VT into KD_GRAPHICS so kernel fbcon/systemd text never overwrites /dev/fb0 */
                if (ioctl(vt_fd, KDSETMODE, KD_GRAPHICS) == 0) {
                    io->kd_graphics = true;
                    g_kd_graphics   = true;
                    g_saved_kd_fd   = vt_fd;
                } else {
                    const char *hide = "\x1b[?25l";
                    write_all_fd(vt_fd, hide, strlen(hide));
                    g_cursor_hidden = true;
                }
            }
            return 0;
        }
        if (req_mode == BIO_MODE_FB) {
            if (io->owns_tty_out && io->tty_out_fd >= 0) {
                close(io->tty_out_fd);
                io->tty_out_fd   = -1;
                io->owns_tty_out = false;
                g_saved_out_fd   = STDOUT_FILENO;
            }
            if (io->owns_tty_fd && io->tty_fd >= 0) {
                close(io->tty_fd);
                io->tty_fd      = -1;
                io->owns_tty_fd = false;
            }
            return -EIO;
        }
    }

    io->active_mode = BIO_MODE_TUI;
    enable_raw_tty(io);
    const char *enter = "\x1b[?1049h\x1b[?25l\x1b[2J";
    write_all_fd(io->tty_out_fd, enter, strlen(enter));
    io->alt_screen  = true;
    g_in_alt_screen = true;
    g_cursor_hidden = true;
    return 0;
}

int bios_io_open(bios_io_t *io, bios_io_mode_t req_mode, const char *fb_dev) {
    return bios_io_open_tty(io, req_mode, fb_dev, NULL);
}

void bios_io_close(bios_io_t *io) {
    if (!io) return;
    bool preserve = io->preserve_fb_on_close;
    release_fb_mapping(io, !preserve);
    free(io->vga_buf);
    io->vga_buf = NULL;

    if (preserve) {
        /* Zero-flicker handoff: leave KD_GRAPHICS & framebuffer intact for next owner */
        g_kd_graphics = false;
        g_saved_kd_fd = -1;
        io->kd_graphics = false;
        if (g_have_saved_tio && g_saved_tty_fd >= 0) {
            (void)tcsetattr(g_saved_tty_fd, TCSANOW, &g_saved_tio);
            g_have_saved_tio = false;
        }
    } else {
        if (io->kd_graphics && g_saved_kd_fd >= 0) {
            (void)ioctl(g_saved_kd_fd, KDSETMODE, KD_TEXT);
            io->kd_graphics = false;
            g_kd_graphics   = false;
            g_saved_kd_fd   = -1;
        }
        if (io->active_mode == BIO_MODE_FB && io->tty_out_fd >= 0) {
            const char *clr = "\x1b[2J\x1b[H\x1b[?25h";
            write_all_fd(io->tty_out_fd, clr, strlen(clr));
            g_cursor_hidden = false;
        }
        restore_tty_atexit();
    }

    if (io->owns_tty_out && io->tty_out_fd >= 0) {
        close(io->tty_out_fd);
        io->tty_out_fd   = -1;
        io->owns_tty_out = false;
        g_saved_out_fd   = STDOUT_FILENO;
    }
    if (io->owns_tty_fd && io->tty_fd >= 0) {
        if (io->tty_out_fd == io->tty_fd) {
            io->tty_out_fd = -1;
            g_saved_out_fd = STDOUT_FILENO;
        }
        close(io->tty_fd);
        io->tty_fd      = -1;
        io->owns_tty_fd = false;
        g_saved_tty_fd  = -1;
    }
}

static const char *cp437_to_utf8(uint8_t ch, char ascii_buf[2]) {
    switch (ch) {
    case CP437_RTRI:   return "\xe2\x96\xba"; /* ► */
    case CP437_LTRI:   return "\xe2\x97\x84"; /* ◄ */
    case CP437_UP:     return "\xe2\x86\x91"; /* ↑ */
    case CP437_DOWN:   return "\xe2\x86\x93"; /* ↓ */
    case CP437_RIGHT:  return "\xe2\x86\x92"; /* → */
    case CP437_LEFT:   return "\xe2\x86\x90"; /* ← */
    case CP437_VLINE:  return "\xe2\x94\x82"; /* │ */
    case CP437_DVLINE: return "\xe2\x95\x91"; /* ║ */
    case CP437_DUR:    return "\xe2\x95\x97"; /* ╗ */
    case CP437_DLR:    return "\xe2\x95\x9d"; /* ╝ */
    case CP437_HLINE:  return "\xe2\x94\x80"; /* ─ */
    case CP437_CROSS:  return "\xe2\x94\xbc"; /* ┼ */
    case CP437_DVL:    return "\xe2\x95\x9f"; /* ╟ */
    case CP437_DVR:    return "\xe2\x95\xa2"; /* ╢ */
    case CP437_DLL:    return "\xe2\x95\x9a"; /* ╚ */
    case CP437_DUL:    return "\xe2\x95\x94"; /* ╔ */
    case CP437_DHLINE: return "\xe2\x95\x90"; /* ═ */
    case CP437_DTT:    return "\xe2\x95\xa4"; /* ╤ */
    case CP437_DBT:    return "\xe2\x95\xa7"; /* ╧ */
    case CP437_SBT:    return "\xe2\x94\xb4"; /* ┴ */
    case CP437_UL:     return "\xe2\x94\x8c"; /* ┌ */
    case CP437_UR:     return "\xe2\x94\x90"; /* ┐ */
    case CP437_LL:     return "\xe2\x94\x94"; /* └ */
    case CP437_LR:     return "\xe2\x94\x98"; /* ┘ */
    case CP437_FULL:   return "\xe2\x96\x88"; /* █ */
    case CP437_LOWER:  return "\xe2\x96\x84"; /* ▄ */
    case CP437_UPPER:  return "\xe2\x96\x80"; /* ▀ */
    default:
        ascii_buf[0] = (ch >= 0x20u && ch <= 0x7Eu) ? (char)ch : ' ';
        ascii_buf[1] = '\0';
        return ascii_buf;
    }
}

static const int k_ansi_fg[16] = {
    30, 34, 32, 36, 31, 35, 33, 37,
    90, 94, 92, 96, 91, 95, 93, 97,
};
static const int k_ansi_bg[16] = {
    40, 44, 42, 46, 41, 45, 43, 47,
    100, 104, 102, 106, 101, 105, 103, 107,
};

static void append_str(char *buf, size_t cap, size_t *pos, const char *s) {
    size_t len = strlen(s);
    if (*pos + len < cap) {
        memcpy(buf + *pos, s, len);
        *pos += len;
    }
}

static void present_ansi(int out_fd, const bios_grid_t *grid) {
    char out[32768];
    size_t pos = 0;
    int cur_fg = -1, cur_bg = -1;

    append_str(out, sizeof(out), &pos, "\x1b[H");
    for (int r = 0; r < BIOS_ROWS; r++) {
        for (int c = 0; c < BIOS_COLS; c++) {
            bios_cell_t cell = grid->cells[r][c];
            int fg = cell.fg & 0x0Fu;
            int bg = cell.bg & 0x0Fu;
            if (fg != cur_fg || bg != cur_bg) {
                char sgr[24];
                int n = snprintf(sgr, sizeof(sgr), "\x1b[%d;%dm", k_ansi_fg[fg], k_ansi_bg[bg]);
                if (n > 0 && (size_t)n < sizeof(sgr)) {
                    append_str(out, sizeof(out), &pos, sgr);
                }
                cur_fg = fg;
                cur_bg = bg;
            }
            char ab[2];
            append_str(out, sizeof(out), &pos, cp437_to_utf8(cell.ch, ab));
        }
        if (r + 1 < BIOS_ROWS) {
            append_str(out, sizeof(out), &pos, "\r\n");
        }
    }
    append_str(out, sizeof(out), &pos, "\x1b[0m");
    write_all_fd(out_fd, out, pos);
}

void bios_io_present(bios_io_t *io, const bios_grid_t *grid) {
    if (!io || !grid) return;
    if (io->active_mode == BIO_MODE_FB && io->vga_buf && io->fb_shadow && io->fb_fd >= 0) {
        bios_vga_rasterize(grid, io->vga_buf);
        bios_vga_present_to_target(io->vga_buf, &io->fb_target);
        /* pwrite() triggers drm_fb_helper_sys_write -> drm_fb_helper_damage_area
         * synchronously on nvidia-drmdrmfb / simpledrm / i915 / amdgpu! */
        if (io->fb_use_pwrite) {
            if (pwrite_all_fb(io->fb_fd, io->fb_shadow, io->fb_map_len) != 0) {
                io->fb_use_pwrite = false;
                if (io->fb_map) {
                    memcpy(io->fb_map, io->fb_shadow, io->fb_map_len);
                }
            }
        } else if (io->fb_map) {
            memcpy(io->fb_map, io->fb_shadow, io->fb_map_len);
        }
    } else if (!io->kd_graphics) {
        present_ansi(io->tty_out_fd >= 0 ? io->tty_out_fd : STDOUT_FILENO, grid);
    }
}

bios_key_t bios_io_parse_seq(const uint8_t *buf, size_t len) {
    if (!buf || len == 0) return BKEY_NONE;
    uint8_t b0 = buf[0];
    if (b0 != 0x1Bu) {
        switch (b0) {
        case '\r':
        case '\n': return BKEY_ENTER;
        case ' ':  return BKEY_SPACE;
        case '\t': return BKEY_TAB;
        case 0x7Fu:
        case '\b': return BKEY_BACKSPACE;
        case '+':
        case '=':  return BKEY_PLUS;
        case '-':
        case '_':  return BKEY_MINUS;
        case 'y':
        case 'Y':  return BKEY_Y;
        case 'n':
        case 'N':  return BKEY_N;
        case 'q':
        case 'Q':  return BKEY_Q;
        case 'c':
        case 'C':  return BKEY_C;
        case 'r':
        case 'R':  return BKEY_R;
        case 'd':
        case 'D':  return BKEY_D;
        case 'g':
        case 'G':  return BKEY_G;
        case 'k':
        case 'K':  return BKEY_K;
        case 'l':
        case 'L':  return BKEY_L;
        case 'u':
        case 'U':  return BKEY_U;
        case 'i':
        case 'I':  return BKEY_I;
        case '1':  return BKEY_1;
        case '2':  return BKEY_2;
        case '3':  return BKEY_3;
        case '4':  return BKEY_4;
        case '5':  return BKEY_5;
        default:
            /* Printable ASCII -> BKEY_OTHER so POST "Press any key" works */
            if (b0 >= 0x20u && b0 <= 0x7Eu) {
                return BKEY_OTHER;
            }
            return BKEY_NONE;
        }
    }
    if (len == 1) return BKEY_ESC;

    if (buf[1] == 'O' && len >= 3) {
        switch (buf[2]) {
        case 'A': return BKEY_UP;
        case 'B': return BKEY_DOWN;
        case 'C': return BKEY_RIGHT;
        case 'D': return BKEY_LEFT;
        case 'H': return BKEY_HOME;
        case 'F': return BKEY_END;
        case 'Q': return BKEY_F2;
        default:  return BKEY_NONE;
        }
    }
    if (buf[1] == '[' && len >= 3) {
        if (len == 3) {
            switch (buf[2]) {
            case 'A': return BKEY_UP;
            case 'B': return BKEY_DOWN;
            case 'C': return BKEY_RIGHT;
            case 'D': return BKEY_LEFT;
            case 'H': return BKEY_HOME;
            case 'F': return BKEY_END;
            default:  return BKEY_NONE;
            }
        }
        /* Linux console F1..F5: ESC [ [ A..E */
        if (buf[2] == '[' && len == 4) {
            if (buf[3] == 'B') return BKEY_F2;
            if (buf[3] == 'E') return BKEY_F5;
            return BKEY_NONE;
        }
        /* CSI <num> ~ sequences (bounded digit parse to prevent signed overflow UB) */
        if (buf[len - 1] == '~') {
            int num = 0;
            for (size_t i = 2; i < len - 1; i++) {
                if (buf[i] == ';') break;
                if (buf[i] >= '0' && buf[i] <= '9') {
                    if (num > 9999) return BKEY_NONE;
                    num = num * 10 + (buf[i] - '0');
                } else {
                    return BKEY_NONE;
                }
            }
            switch (num) {
            case 1:
            case 7:  return BKEY_HOME;
            case 3:  return BKEY_DEL;
            case 4:
            case 8:  return BKEY_END;
            case 5:  return BKEY_PGUP;
            case 6:  return BKEY_PGDN;
            case 12: return BKEY_F2;
            case 15: return BKEY_F5;
            case 18: return BKEY_F7;
            case 20: return BKEY_F9;
            case 21: return BKEY_F10;
            case 24: return BKEY_F12;
            default: return BKEY_NONE;
            }
        }
    }
    return BKEY_NONE;
}

bios_key_t bios_io_poll_key(bios_io_t *io, int timeout_ms) {
    int fd = (io && io->tty_fd >= 0) ? io->tty_fd : STDIN_FILENO;
    struct pollfd pfd = { .fd = fd, .events = POLLIN };
    int rc = poll(&pfd, 1, timeout_ms);
    if (rc < 0) {
        if (errno == EINTR) return BKEY_NONE;
        if (io) io->eof = true;
        return BKEY_NONE;
    }
    if (rc == 0) return BKEY_NONE;
    if (!(pfd.revents & POLLIN)) {
        if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) {
            if (io) io->eof = true;
        }
        return BKEY_NONE;
    }

    uint8_t buf[16];
    ssize_t n = read(fd, buf, 1);
    if (n == 0) {
        if (io) io->eof = true;
        return BKEY_NONE;
    }
    if (n < 0) {
        if (errno != EINTR && errno != EAGAIN && io) io->eof = true;
        return BKEY_NONE;
    }

    if (buf[0] == 0x1Bu) {
        /* Read 1 byte at a time so queued/repeated sequences (e.g. DEL held at POST
         * or arrow auto-repeat) are NEVER glued together into a single invalid buffer! */
        size_t total = 1;
        while (total < sizeof(buf)) {
            struct pollfd epfd = { .fd = fd, .events = POLLIN };
            int pr = poll(&epfd, 1, 20);
            if (pr <= 0 || !(epfd.revents & POLLIN)) break;
            ssize_t m = read(fd, buf + total, 1);
            if (m <= 0) break;
            total++;

            if (total == 2 && buf[1] != '[' && buf[1] != 'O') {
                break;
            }
            if (total == 3 && buf[1] == 'O') {
                break;
            }
            if (total == 4 && buf[1] == '[' && buf[2] == '[') {
                break;
            }
            if (total >= 3 && buf[1] == '[' && !(total == 3 && buf[2] == '[')) {
                if (buf[total - 1] >= 0x40u && buf[total - 1] <= 0x7Eu) {
                    break;
                }
            }
        }
        return bios_io_parse_seq(buf, total);
    }
    return bios_io_parse_seq(buf, 1);
}
