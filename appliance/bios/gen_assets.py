#!/usr/bin/env python3
"""
Generate appliance/bios/bios_assets.h:
  1. k_vga_font8x16[256][16] - Public-domain IBM VGA 8x16 CP437 bitmap font
     (extracted from console-setup Uni2-VGA16.psf.gz, plus exact geometric
     CP437 box-drawing glyphs where needed so 9th-column replication is seamless).
  2. k_cirno_epa_136x84[84][136] - 4-bit IBM VGA16 palette-indexed Cirno EPA badge.
  3. k_cirno_emblem_24x28[28][24] - Award-style ice-blue ribbon emblem with pixel '9'.
"""
import gzip
import os
import struct
import sys

VGA16 = [
    (0x00, 0x00, 0x00),  # 0  Black
    (0x00, 0x00, 0xAA),  # 1  Blue
    (0x00, 0xAA, 0x00),  # 2  Green
    (0x00, 0xAA, 0xAA),  # 3  Cyan
    (0xAA, 0x00, 0x00),  # 4  Red
    (0xAA, 0x00, 0xAA),  # 5  Magenta
    (0xAA, 0x55, 0x00),  # 6  Brown
    (0xAA, 0xAA, 0xAA),  # 7  Light Gray
    (0x55, 0x55, 0x55),  # 8  Dark Gray
    (0x55, 0x55, 0xFF),  # 9  Bright Blue
    (0x55, 0xFF, 0x55),  # 10 Bright Green
    (0x55, 0xFF, 0xFF),  # 11 Bright Cyan
    (0xFF, 0x55, 0x55),  # 12 Bright Red
    (0xFF, 0x55, 0xFF),  # 13 Bright Magenta
    (0xFF, 0xFF, 0x55),  # 14 Yellow
    (0xFF, 0xFF, 0xFF),  # 15 White
]

# Standard CP437 -> Unicode mapping for control arrows/triangles + 0x80..0xFF
CP437_UNI = {
    0x10: 0x25BA,  # ►
    0x11: 0x25C4,  # ◄
    0x18: 0x2191,  # ↑
    0x19: 0x2193,  # ↓
    0x1A: 0x2192,  # →
    0x1B: 0x2190,  # ←
    0x1E: 0x25B2,  # ▲
    0x1F: 0x25BC,  # ▼
    0xB0: 0x2591,  # ░
    0xB1: 0x2592,  # ▒
    0xB2: 0x2593,  # ▓
    0xB3: 0x2502,  # │
    0xB4: 0x2524,  # ┤
    0xB5: 0x2561,  # ╡
    0xB6: 0x2562,  # ╢
    0xB9: 0x2563,  # ╣
    0xBA: 0x2551,  # ║
    0xBB: 0x2557,  # ╗
    0xBC: 0x255D,  # ╝
    0xBF: 0x2510,  # ┐
    0xC0: 0x2514,  # └
    0xC1: 0x2534,  # ┴
    0xC2: 0x252C,  # ┬
    0xC3: 0x251C,  # ├
    0xC4: 0x2500,  # ─
    0xC5: 0x253C,  # ┼
    0xC7: 0x255F,  # ╟
    0xC8: 0x255A,  # ╚
    0xC9: 0x2554,  # ╔
    0xCA: 0x2569,  # ╩
    0xCB: 0x2566,  # ╦
    0xCC: 0x2560,  # ╠
    0xCD: 0x2550,  # ═
    0xCE: 0x256C,  # ╬
    0xCF: 0x2567,  # ╧
    0xD1: 0x2564,  # ╤
    0xD9: 0x2518,  # ┘
    0xDA: 0x250C,  # ┌
    0xDB: 0x2588,  # █
    0xDC: 0x2584,  # ▄
    0xDD: 0x258C,  # ▌
    0xDE: 0x2590,  # ▐
    0xDF: 0x2580,  # ▀
    0xF9: 0x00B7,  # ·
    0xFA: 0x00B7,  # ·
    0xFE: 0x25A0,  # ■
}


def load_psf_font(path):
    data = gzip.open(path, "rb").read() if path.endswith(".gz") else open(path, "rb").read()
    magic4 = struct.unpack_from("<I", data, 0)[0]
    glyphs = []
    uni_map = {}
    if magic4 == 0x864AB572:  # PSF2
        ver, hdr_sz, flags, length, charsize, height, width = struct.unpack_from("<7I", data, 4)
        assert height == 16 and width == 8 and charsize == 16
        off = hdr_sz
        for i in range(length):
            glyphs.append(list(data[off : off + 16]))
            off += 16
        if flags & 1:
            g = 0
            while off < len(data) and g < length:
                b = data[off]
                off += 1
                if b == 0xFF:
                    g += 1
                    continue
                if b == 0xFE:
                    # Skip sequence until 0xFF
                    while off < len(data) and data[off] != 0xFF:
                        off += 1
                    continue
                # Decode UTF-8 codepoint starting at off-1
                start = off - 1
                if b < 0x80:
                    cp = b
                elif (b & 0xE0) == 0xC0:
                    cp = ((b & 0x1F) << 6) | (data[off] & 0x3F)
                    off += 1
                elif (b & 0xF0) == 0xE0:
                    cp = ((b & 0x0F) << 12) | ((data[off] & 0x3F) << 6) | (data[off + 1] & 0x3F)
                    off += 2
                else:
                    cp = ((b & 0x07) << 18) | ((data[off] & 0x3F) << 12) | ((data[off + 1] & 0x3F) << 6) | (data[off + 2] & 0x3F)
                    off += 3
                if cp not in uni_map:
                    uni_map[cp] = g
    elif data[0] == 0x36 and data[1] == 0x04:  # PSF1
        mode, charsize = data[2], data[3]
        assert charsize == 16
        length = 512 if (mode & 1) else 256
        off = 4
        for i in range(length):
            glyphs.append(list(data[off : off + 16]))
            off += 16
        if mode & 2:
            g = 0
            while off + 1 < len(data) and g < length:
                cp = struct.unpack_from("<H", data, off)[0]
                off += 2
                if cp == 0xFFFF:
                    g += 1
                    continue
                if cp == 0xFFFE:
                    while off + 1 < len(data) and struct.unpack_from("<H", data, off)[0] != 0xFFFF:
                        off += 2
                    continue
                if cp not in uni_map:
                    uni_map[cp] = g
    else:
        raise ValueError(f"Unsupported PSF format: {path}")
    return glyphs, uni_map


def build_cp437_font(psf_path):
    glyphs, uni_map = load_psf_font(psf_path)
    font = [[0] * 16 for _ in range(256)]
    for ch in range(0x20, 0x7F):
        if ch in uni_map:
            font[ch] = glyphs[uni_map[ch]][:]
    for cp437, uni in CP437_UNI.items():
        if uni in uni_map:
            font[cp437] = glyphs[uni_map[uni]][:]

    # Synthesize crisp IBM VGA geometric glyphs for arrows/triangles & box drawing
    # so 9th-column replication (0xC0..0xDF) joins with zero gaps!
    def box(top=0, bot=0, left=0, right=0):
        # 0=none, 1=single, 2=double; center x=3 (bit 4=0x10), double x=2,4 (0x28); y=7, double y=6,8
        rows = [0] * 16
        if top == 1:
            for y in range(0, 8): rows[y] |= 0x10
        elif top == 2:
            for y in range(0, 7): rows[y] |= 0x28
        if bot == 1:
            for y in range(7, 16): rows[y] |= 0x10
        elif bot == 2:
            for y in range(8, 16): rows[y] |= 0x28
        if left == 1:
            rows[7] |= 0xF0
        elif left == 2:
            rows[6] |= 0xF0; rows[8] |= 0xF0
        if right == 1:
            rows[7] |= 0x1F
        elif right == 2:
            rows[6] |= 0x1F; rows[8] |= 0x1F
        # Clean corners for double/double and mixed junctions
        if top == 2 and left == 2 and bot == 0 and right == 0:  # ╝
            rows[6] = 0xE8; rows[7] = 0x08; rows[8] = 0xF8
        elif top == 2 and right == 2 and bot == 0 and left == 0:  # ╚
            rows[6] = 0x2F; rows[7] = 0x20; rows[8] = 0x3F
        elif bot == 2 and right == 2 and top == 0 and left == 0:  # ╔
            rows[6] = 0x3F; rows[7] = 0x20; rows[8] = 0x2F
        elif bot == 2 and left == 2 and top == 0 and right == 0:  # ╗
            rows[6] = 0xF8; rows[7] = 0x08; rows[8] = 0xE8
        elif top == 2 and bot == 2 and left == 0 and right == 0:  # ║
            rows = [0x28] * 16
        elif left == 2 and right == 2 and top == 0 and bot == 0:  # ═
            rows = [0]*6 + [0xFF, 0x00, 0xFF] + [0]*7
        elif top == 2 and bot == 2 and right == 1 and left == 0:  # ╟
            rows = [0x28]*7 + [0x2F] + [0x28]*8
        elif top == 2 and bot == 2 and left == 1 and right == 0:  # ╢
            rows = [0x28]*7 + [0xE8] + [0x28]*8
        elif left == 2 and right == 2 and bot == 1 and top == 0:  # ╤
            rows = [0]*6 + [0xFF, 0x00, 0xFF] + [0x10]*7
        elif left == 2 and right == 2 and top == 1 and bot == 0:  # ╧
            rows = [0x10]*6 + [0xFF, 0x00, 0xFF] + [0]*7
        elif top == 1 and bot == 1 and left == 1 and right == 1:  # ┼
            rows = [0x10]*7 + [0xFF] + [0x10]*8
        elif top == 1 and bot == 1 and left == 0 and right == 0:  # │
            rows = [0x10]*16
        elif left == 1 and right == 1 and top == 0 and bot == 0:  # ─
            rows = [0]*7 + [0xFF] + [0]*8
        return rows

    font[0xB3] = box(top=1, bot=1)
    font[0xB4] = box(top=1, bot=1, left=1)
    font[0xB6] = box(top=2, bot=2, left=1)
    font[0xBA] = box(top=2, bot=2)
    font[0xBB] = box(bot=2, left=2)
    font[0xBC] = box(top=2, left=2)
    font[0xBF] = box(bot=1, left=1)
    font[0xC0] = box(top=1, right=1)
    font[0xC1] = box(top=1, left=1, right=1)
    font[0xC2] = box(bot=1, left=1, right=1)
    font[0xC3] = box(top=1, bot=1, right=1)
    font[0xC4] = box(left=1, right=1)
    font[0xC5] = box(top=1, bot=1, left=1, right=1)
    font[0xC7] = box(top=2, bot=2, right=1)
    font[0xC8] = box(top=2, right=2)
    font[0xC9] = box(bot=2, right=2)
    font[0xCD] = box(left=2, right=2)
    font[0xCF] = box(top=1, left=2, right=2)
    font[0xD1] = box(bot=1, left=2, right=2)
    font[0xD9] = box(top=1, left=1)
    font[0xDA] = box(bot=1, right=1)
    font[0xDB] = [0xFF] * 16
    font[0xDC] = [0x00] * 8 + [0xFF] * 8
    font[0xDF] = [0xFF] * 8 + [0x00] * 8
    # Crisp ► ◄ ↑ ↓ → ←
    font[0x10] = [0,0,0,0x40,0x60,0x70,0x78,0x7C,0x78,0x70,0x60,0x40,0,0,0,0]
    font[0x11] = [0,0,0,0x04,0x0C,0x1C,0x3C,0x7C,0x3C,0x1C,0x0C,0x04,0,0,0,0]
    font[0x18] = [0,0,0x18,0x3C,0x7E,0xDB,0x18,0x18,0x18,0x18,0x18,0x18,0,0,0,0]
    font[0x19] = [0,0,0x18,0x18,0x18,0x18,0x18,0x18,0xDB,0x7E,0x3C,0x18,0,0,0,0]
    font[0x1A] = [0,0,0,0,0x08,0x0C,0xFE,0xFF,0xFE,0x0C,0x08,0,0,0,0,0]
    font[0x1B] = [0,0,0,0,0x10,0x30,0x7F,0xFF,0x7F,0x30,0x10,0,0,0,0,0]
    return font


def nearest_vga16(rgb):
    r, g, b = rgb
    best_i = 0
    best_d = 10**9
    for i, (vr, vg, vb) in enumerate(VGA16):
        d = (r - vr) ** 2 + (g - vg) ** 2 + (b - vb) ** 2
        if d < best_d:
            best_d = d
            best_i = i
    return best_i


def load_epa_indexed(png_path):
    from PIL import Image
    im = Image.open(png_path).convert("RGB")
    w, h = im.size
    assert (w, h) == (136, 84), f"Expected 136x84 EPA PNG, got {w}x{h}"
    px = im.load()
    rows = []
    for y in range(h):
        rows.append([nearest_vga16(px[x, y]) for x in range(w)])
    return rows


def build_emblem_24x28():
    """Award-style 24x28 ice-blue/cyan shield/ribbon emblem with crisp pixel '9'."""
    # Palette indices: 0=black(transparent), 1=blue, 3=cyan, 9=bright blue, 11=bright cyan, 15=white
    art = [
        "........11111111........",
        "......119999999911......",
        "....1199BBBBBBBB9911....",
        "...199BBFFFFFFFFBB991...",
        "..19BBFF11111111FFBB91..",
        ".19BBF119999999911FBB91.",
        ".19BF199BBBBBBBB991FB91.",
        "19BB19BB99999999BB91BB91",
        "19BF19B99FFFFFF99B91FB91",
        "19BF19B9FFBBBBFF9B91FB91",
        "19BF19B9FF9999FF9B91FB91",
        "19BF19B9FF9999FF9B91FB91",
        "19BF19B9FFBBBBFF9B91FB91",
        "19BF19B99FFFFFFF9B91FB91",
        "19BF19B9999999FF9B91FB91",
        "19BF19B9999999FF9B91FB91",
        "19BF19B9FF9999FF9B91FB91",
        "19BB19B99FFFFFF99B91BB91",
        ".19BF199B999999B991FB91.",
        ".19BBF119999999911FBB91.",
        "..19BBFF11111111FFBB91..",
        "...199BBFFFFFFFFBB991...",
        "....1199BBBBBBBB9911....",
        "......119911119911......",
        "......19B1....1B91......",
        ".....19B1......1B91.....",
        "....19B1........1B91....",
        "....111..........111....",
    ]
    assert len(art) == 28 and all(len(r) == 24 for r in art)
    cmap = {".": 0, "1": 1, "3": 3, "9": 9, "B": 11, "F": 15}
    return [[cmap[c] for c in row] for row in art]


def main():
    psf = sys.argv[1] if len(sys.argv) > 1 else "/usr/share/consolefonts/Uni2-VGA16.psf.gz"
    epa_png = sys.argv[2]
    out_h = sys.argv[3]

    font = build_cp437_font(psf)
    epa = load_epa_indexed(epa_png)
    emb = build_emblem_24x28()

    with open(out_h, "w") as f:
        f.write("/* Auto-generated by gen_assets.py — DO NOT EDIT BY HAND */\n")
        f.write("#ifndef CIRNO_BIOS_ASSETS_H\n")
        f.write("#define CIRNO_BIOS_ASSETS_H\n\n")
        f.write("#include <stdint.h>\n\n")

        f.write("/* Authentic IBM VGA 16-color palette (0x00RRGGBB) */\n")
        f.write("static const uint32_t k_vga16_rgb[16] = {\n")
        for i, (r, g, b) in enumerate(VGA16):
            f.write(f"    0x00{r:02X}{g:02X}{b:02X}u, /* {i:2d} */\n")
        f.write("};\n\n")

        f.write("/* Public-domain 8x16 IBM VGA CP437 bitmap font */\n")
        f.write("static const uint8_t k_vga_font8x16[256][16] = {\n")
        for ch in range(256):
            vals = ", ".join(f"0x{b:02X}u" for b in font[ch])
            f.write(f"    {{ {vals} }}, /* 0x{ch:02X} */\n")
        f.write("};\n\n")

        f.write("/* 136x84 IBM VGA 16-color Cirno EPA badge (packed 2 pixels/byte: hi=even x, lo=odd x) */\n")
        f.write("#define CIRNO_EPA_W 136\n")
        f.write("#define CIRNO_EPA_H 84\n")
        f.write("static const uint8_t k_cirno_epa_4bpp[84][68] = {\n")
        for row in epa:
            packed = [(row[x] << 4) | row[x + 1] for x in range(0, 136, 2)]
            vals = ", ".join(f"0x{b:02X}u" for b in packed)
            f.write(f"    {{ {vals} }},\n")
        f.write("};\n\n")

        f.write("/* 24x28 Award-style ice-blue '9' emblem (packed 2 pixels/byte) */\n")
        f.write("#define CIRNO_EMBLEM_W 24\n")
        f.write("#define CIRNO_EMBLEM_H 28\n")
        f.write("static const uint8_t k_cirno_emblem_4bpp[28][12] = {\n")
        for row in emb:
            packed = [(row[x] << 4) | row[x + 1] for x in range(0, 24, 2)]
            vals = ", ".join(f"0x{b:02X}u" for b in packed)
            f.write(f"    {{ {vals} }},\n")
        f.write("};\n\n")

        f.write("#endif /* CIRNO_BIOS_ASSETS_H */\n")
    print(f"[ok] Generated {out_h} ({os.path.getsize(out_h)} bytes)")


if __name__ == "__main__":
    main()
