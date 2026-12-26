/*
 * bios_vga.h - Exact 720x400 virtual IBM VGA rasterizer & integer nearest-neighbor scaler
 */
#ifndef CIRNO_BIOS_VGA_H
#define CIRNO_BIOS_VGA_H

#include "bios_ui.h"

#include <stddef.h>
#include <stdint.h>

#define BIOS_VGA_W 720
#define BIOS_VGA_H 400

typedef struct {
    uint32_t pixels[BIOS_VGA_H * BIOS_VGA_W]; /* 0x00RRGGBB */
} bios_vga_fb_t;

/* Rasterize 80x25 CP437 grid (+ POST emblem & 136x84 Cirno EPA badge) to 720x400 */
void bios_vga_rasterize(const bios_grid_t *grid, bios_vga_fb_t *fb);

/* Nearest-neighbor integer-scaled blit onto an arbitrary target framebuffer.
 * Supports 32bpp (XRGB8888 / BGRX via shift/len) and 16bpp (RGB565). */
typedef struct {
    uint8_t *base;
    int      width;
    int      height;
    int      stride_bytes;
    int      bpp;            /* 32 or 16 */
    int      r_off, g_off, b_off;
} bios_fb_target_t;

void bios_vga_present_to_target(const bios_vga_fb_t *src, const bios_fb_target_t *dst);

/* Dump 720x400 virtual VGA canvas to a binary P6 PPM image (for automated visual tests) */
int bios_vga_write_ppm(const bios_vga_fb_t *fb, const char *path);

#endif /* CIRNO_BIOS_VGA_H */
