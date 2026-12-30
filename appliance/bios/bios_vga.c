/*
 * bios_vga.c - Exact 720x400 IBM VGA 9x16 text + EPA sprite rasterizer & integer scaler
 */
#include "bios_vga.h"
#include "bios_assets.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static void blit_4bpp_sprite(bios_vga_fb_t *fb, int dst_x, int dst_y,
                             int w, int h, const uint8_t *packed, bool key_black) {
    int row_bytes = w / 2;
    for (int y = 0; y < h; y++) {
        int py = dst_y + y;
        if (py < 0 || py >= BIOS_VGA_H) continue;
        uint32_t *out = &fb->pixels[py * BIOS_VGA_W];
        const uint8_t *row = packed + y * row_bytes;
        for (int x = 0; x < w; x++) {
            int px = dst_x + x;
            if (px < 0 || px >= BIOS_VGA_W) continue;
            uint8_t b = row[x >> 1];
            uint8_t idx = (x & 1) ? (b & 0x0Fu) : (uint8_t)(b >> 4);
            if (key_black && idx == 0) continue;
            out[px] = k_vga16_rgb[idx];
        }
    }
}

void bios_vga_rasterize(const bios_grid_t *grid, bios_vga_fb_t *fb) {
    for (int row = 0; row < BIOS_ROWS; row++) {
        for (int col = 0; col < BIOS_COLS; col++) {
            bios_cell_t cell = grid->cells[row][col];
            uint32_t fg = k_vga16_rgb[cell.fg & 0x0Fu];
            uint32_t bg = k_vga16_rgb[cell.bg & 0x0Fu];
            const uint8_t *glyph = k_vga_font8x16[cell.ch];
            /* Authentic IBM VGA 9th-column replication for line-drawing range 0xC0..0xDF */
            bool dup9 = (cell.ch >= 0xC0u && cell.ch <= 0xDFu);

            int base_y = row * 16;
            int base_x = col * 9;
            for (int gy = 0; gy < 16; gy++) {
                uint8_t bits = glyph[gy];
                uint32_t *dst = &fb->pixels[(base_y + gy) * BIOS_VGA_W + base_x];
                dst[0] = (bits & 0x80u) ? fg : bg;
                dst[1] = (bits & 0x40u) ? fg : bg;
                dst[2] = (bits & 0x20u) ? fg : bg;
                dst[3] = (bits & 0x10u) ? fg : bg;
                dst[4] = (bits & 0x08u) ? fg : bg;
                dst[5] = (bits & 0x04u) ? fg : bg;
                dst[6] = (bits & 0x02u) ? fg : bg;
                dst[7] = (bits & 0x01u) ? fg : bg;
                dst[8] = (dup9 && (bits & 0x01u)) ? fg : bg;
            }
        }
    }

    if (grid->draw_post_sprites) {
        /* Top-left 24x28 Award-style ice-blue '9' emblem at (10, 2) */
        blit_4bpp_sprite(fb, 10, 2, CIRNO_EMBLEM_W, CIRNO_EMBLEM_H,
                         &k_cirno_emblem_4bpp[0][0], true);
        /* Top-right 136x84 IBM VGA16 Cirno EPA badge flush at (720 - 136 - 8, 4) */
        blit_4bpp_sprite(fb, BIOS_VGA_W - CIRNO_EPA_W - 8, 4,
                         CIRNO_EPA_W, CIRNO_EPA_H,
                         &k_cirno_epa_4bpp[0][0], false);
    }

    if (grid->draw_qr && grid->qr_size >= 21 && grid->qr_size <= BIOS_QR_MAX_SIZE) {
        /* Clear right pane (rows 4..20, cols 44..78) to Award blue so TUI fallback cells
         * never peek out behind the pixel-exact ISO/IEC 18004 QR code. */
        int pane_x = 396, pane_w = 314;
        int pane_y = 64,  pane_h = 272;
        uint32_t blue = k_vga16_rgb[VGA_BLUE];
        for (int py = pane_y; py < pane_y + pane_h; py++) {
            uint32_t *out = &fb->pixels[py * BIOS_VGA_W];
            for (int px = pane_x; px < pane_x + pane_w; px++) {
                out[px] = blue;
            }
        }

        /* Blit pixel-sharp ISO/IEC 18004 QR code with 4-module white quiet zone. */
        int n = (int)grid->qr_size;
        int quiet = 4;
        int mods = n + 2 * quiet;
        int scale = pane_h / mods;
        if (pane_w / mods < scale) scale = pane_w / mods;
        if (scale < 2) scale = 2;
        int total = mods * scale;
        int x0 = pane_x + (pane_w - total) / 2;
        int y0 = pane_y + (pane_h - total) / 2;

        /* White quiet-zone background */
        for (int py = y0; py < y0 + total; py++) {
            if (py < 0 || py >= BIOS_VGA_H) continue;
            uint32_t *out = &fb->pixels[py * BIOS_VGA_W];
            for (int px = x0; px < x0 + total; px++) {
                if (px >= 0 && px < BIOS_VGA_W) out[px] = 0xFFFFFFu;
            }
        }
        /* Black QR modules */
        int mx0 = x0 + quiet * scale;
        int my0 = y0 + quiet * scale;
        for (int r = 0; r < n; r++) {
            for (int c = 0; c < n; c++) {
                if (!grid->qr_bits[r][c]) continue;
                int bx = mx0 + c * scale;
                int by = my0 + r * scale;
                for (int dy = 0; dy < scale; dy++) {
                    int py = by + dy;
                    if (py < 0 || py >= BIOS_VGA_H) continue;
                    uint32_t *out = &fb->pixels[py * BIOS_VGA_W];
                    for (int dx = 0; dx < scale; dx++) {
                        int px = bx + dx;
                        if (px >= 0 && px < BIOS_VGA_W) out[px] = 0x000000u;
                    }
                }
            }
        }
    }
}

static inline uint32_t pack_rgb32(uint32_t rgb, int ro, int go, int bo) {
    uint32_t r = (rgb >> 16) & 0xFFu;
    uint32_t g = (rgb >> 8)  & 0xFFu;
    uint32_t b = rgb & 0xFFu;
    return (r << (unsigned)ro) | (g << (unsigned)go) | (b << (unsigned)bo);
}

static inline uint16_t pack_rgb565(uint32_t rgb) {
    uint16_t r = (uint16_t)((rgb >> 19) & 0x1Fu);
    uint16_t g = (uint16_t)((rgb >> 10) & 0x3Fu);
    uint16_t b = (uint16_t)((rgb >> 3)  & 0x1Fu);
    return (uint16_t)((r << 11) | (g << 5) | b);
}

void bios_vga_present_to_target(const bios_vga_fb_t *src, const bios_fb_target_t *dst) {
    if (!src || !dst || !dst->base || dst->width <= 0 || dst->height <= 0 || dst->stride_bytes <= 0) {
        return;
    }
    if (dst->bpp != 32 && dst->bpp != 16) return;
    if (dst->bpp == 32) {
        if (dst->r_off < 0 || dst->r_off > 24 ||
            dst->g_off < 0 || dst->g_off > 24 ||
            dst->b_off < 0 || dst->b_off > 24) {
            return;
        }
    }

    size_t px_bytes  = (size_t)(dst->bpp / 8);
    size_t row_bytes = (size_t)dst->width * px_bytes;
    if (row_bytes > (size_t)dst->stride_bytes) return;

    /* Clear target to pure black (crisp letterbox around integer-scaled 720x400 canvas) */
    for (int y = 0; y < dst->height; y++) {
        memset(dst->base + (size_t)y * (size_t)dst->stride_bytes, 0, row_bytes);
    }

    int scale_x = dst->width  / BIOS_VGA_W;
    int scale_y = dst->height / BIOS_VGA_H;
    int scale   = (scale_x < scale_y) ? scale_x : scale_y;

    if (scale >= 1) {
        /* Exact integer nearest-neighbor 1:1 square pixel scaling (unaligned-safe via memcpy) */
        int out_w = BIOS_VGA_W * scale;
        int out_h = BIOS_VGA_H * scale;
        int ox    = (dst->width  - out_w) / 2;
        int oy    = (dst->height - out_h) / 2;

        for (int sy = 0; sy < BIOS_VGA_H; sy++) {
            const uint32_t *srow = &src->pixels[sy * BIOS_VGA_W];
            for (int ry = 0; ry < scale; ry++) {
                uint8_t *dline = dst->base + (size_t)(oy + sy * scale + ry) * (size_t)dst->stride_bytes;
                uint8_t *dp    = dline + (size_t)ox * px_bytes;
                if (dst->bpp == 32) {
                    for (int sx = 0; sx < BIOS_VGA_W; sx++) {
                        uint32_t px = pack_rgb32(srow[sx], dst->r_off, dst->g_off, dst->b_off);
                        for (int rx = 0; rx < scale; rx++) {
                            memcpy(dp, &px, sizeof(px));
                            dp += 4;
                        }
                    }
                } else {
                    for (int sx = 0; sx < BIOS_VGA_W; sx++) {
                        uint16_t px = pack_rgb565(srow[sx]);
                        for (int rx = 0; rx < scale; rx++) {
                            memcpy(dp, &px, sizeof(px));
                            dp += 2;
                        }
                    }
                }
            }
        }
    } else {
        /* Tiny fallback framebuffer (<720x400, e.g. 640x480): crisp nearest-neighbor downscale */
        int64_t ow = dst->width;
        int64_t oh = ((int64_t)dst->width * (int64_t)BIOS_VGA_H) / (int64_t)BIOS_VGA_W;
        if (oh > dst->height) {
            oh = dst->height;
            ow = ((int64_t)dst->height * (int64_t)BIOS_VGA_W) / (int64_t)BIOS_VGA_H;
        }
        if (ow <= 0 || oh <= 0) return;
        int out_w = (int)ow;
        int out_h = (int)oh;
        int ox    = (dst->width  - out_w) / 2;
        int oy    = (dst->height - out_h) / 2;

        for (int dy = 0; dy < out_h; dy++) {
            int sy = (int)(((int64_t)dy * (int64_t)BIOS_VGA_H) / (int64_t)out_h);
            const uint32_t *srow = &src->pixels[sy * BIOS_VGA_W];
            uint8_t *dline = dst->base + (size_t)(oy + dy) * (size_t)dst->stride_bytes;
            uint8_t *dp    = dline + (size_t)ox * px_bytes;
            if (dst->bpp == 32) {
                for (int dx = 0; dx < out_w; dx++) {
                    int sx = (int)(((int64_t)dx * (int64_t)BIOS_VGA_W) / (int64_t)out_w);
                    uint32_t px = pack_rgb32(srow[sx], dst->r_off, dst->g_off, dst->b_off);
                    memcpy(dp, &px, sizeof(px));
                    dp += 4;
                }
            } else {
                for (int dx = 0; dx < out_w; dx++) {
                    int sx = (int)(((int64_t)dx * (int64_t)BIOS_VGA_W) / (int64_t)out_w);
                    uint16_t px = pack_rgb565(srow[sx]);
                    memcpy(dp, &px, sizeof(px));
                    dp += 2;
                }
            }
        }
    }
}

int bios_vga_write_ppm(const bios_vga_fb_t *fb, const char *path) {
    if (!fb || !path) return -EINVAL;
    FILE *fp = fopen(path, "wb");
    if (!fp) return -errno;
    fprintf(fp, "P6\n%d %d\n255\n", BIOS_VGA_W, BIOS_VGA_H);
    uint8_t row[BIOS_VGA_W * 3];
    for (int y = 0; y < BIOS_VGA_H; y++) {
        const uint32_t *src = &fb->pixels[y * BIOS_VGA_W];
        for (int x = 0; x < BIOS_VGA_W; x++) {
            row[x * 3 + 0] = (uint8_t)((src[x] >> 16) & 0xFFu);
            row[x * 3 + 1] = (uint8_t)((src[x] >> 8)  & 0xFFu);
            row[x * 3 + 2] = (uint8_t)(src[x] & 0xFFu);
        }
        if (fwrite(row, 1, sizeof(row), fp) != sizeof(row)) {
            int e = errno ? errno : EIO;
            fclose(fp);
            return -e;
        }
    }
    if (fclose(fp) != 0) return -errno;
    return 0;
}
