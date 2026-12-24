#!/usr/bin/env python3
"""
Render a high-resolution, publication-grade architecture diagram PNG
explaining the Pure-VirtIO Windows 98 SE + Stage-3 GPU Linux Portal stack.

Renders at 2x supersampling (4800x3080) and downscales via LANCZOS to 2400x1540
for crisp vector-grade anti-aliased shapes, arrows, and typography.
"""

import math
from PIL import Image, ImageDraw, ImageFont

S = 2  # 2x supersampling
W, H = 2400, 1540

# Palette (modern dark engineering blueprint + retro Win98 teal + GPU accents)
BG         = (11, 16, 27)
CARD_BG    = (18, 26, 42)
CARD_DARK  = (14, 20, 34)
CARD_SUB   = (24, 35, 56)

TEAL       = (0, 194, 186)
TEAL_BG    = (13, 32, 39)
WIN98_BLUE = (18, 62, 148)
WIN98_GRAY = (192, 192, 192)
WIN98_TEAL = (0, 128, 128)

CYAN       = (34, 211, 238)
CYAN_BG    = (12, 34, 48)

AMBER      = (251, 191, 36)
AMBER_BG   = (42, 33, 18)

PURPLE     = (167, 139, 250)
INDIGO     = (99, 102, 241)
INDIGO_BG  = (22, 26, 56)

GREEN      = (118, 185, 0)
GREEN_BR   = (148, 226, 54)
GREEN_BG   = (22, 36, 22)

PINK       = (244, 114, 182)

TXT_HI     = (241, 245, 249)
TXT_MID    = (186, 200, 220)
TXT_DIM    = (132, 148, 174)
BORDER_SUB = (46, 62, 92)

FONT_B   = "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf"
FONT_R   = "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf"
FONT_M   = "/usr/share/fonts/truetype/liberation/LiberationMono-Bold.ttf"
FONT_SYM = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"

_fcache = {}
def font(path, sz):
    key = (path, sz)
    if key not in _fcache:
        _fcache[key] = ImageFont.truetype(path, int(sz * S))
    return _fcache[key]

def p(v):
    return int(round(v * S))

def rrect(draw, box, r=14, fill=None, outline=None, width=2):
    x0, y0, x1, y1 = [p(v) for v in box]
    draw.rounded_rectangle([x0, y0, x1, y1], radius=p(r), fill=fill, outline=outline, width=p(width) if outline else 0)

def text(draw, xy, s, fpath, sz, fill=TXT_HI, anchor="la"):
    draw.text((p(xy[0]), p(xy[1])), s, font=font(fpath, sz), fill=fill, anchor=anchor)

def pill(draw, x, y, label, fg, bg, border=None, sz=13):
    f = font(FONT_B, sz)
    bb = draw.textbbox((0, 0), label, font=f)
    tw = (bb[2] - bb[0]) / S
    th = (bb[3] - bb[1]) / S
    pad_x, pad_y = 12, 6
    w = tw + pad_x * 2
    h = th + pad_y * 2
    rrect(draw, (x, y, x + w, y + h), r=h/2, fill=bg, outline=border or fg, width=1.5)
    text(draw, (x + w/2, y + h/2), label, FONT_B, sz, fill=fg, anchor="mm")
    return w

def draw_arrow_head(draw, x, y, angle, size, color):
    a1 = angle + math.pi * 0.80
    a2 = angle - math.pi * 0.80
    pts = [
        (p(x), p(y)),
        (p(x + size * math.cos(a1)), p(y + size * math.sin(a1))),
        (p(x + size * math.cos(a2)), p(y + size * math.sin(a2))),
    ]
    draw.polygon(pts, fill=color)

def draw_polyline_arrow(draw, pts, color, width=3, dashed=False, arrow_end=True, arrow_start=False, head=11):
    for i in range(len(pts) - 1):
        x0, y0 = pts[i]
        x1, y1 = pts[i + 1]
        if not dashed:
            draw.line([p(x0), p(y0), p(x1), p(y1)], fill=color, width=p(width))
        else:
            dx, dy = x1 - x0, y1 - y0
            dist = math.hypot(dx, dy)
            if dist < 1:
                continue
            ux, uy = dx / dist, dy / dist
            dash, gap = 9, 6
            d = 0.0
            while d < dist:
                d2 = min(d + dash, dist)
                draw.line([p(x0 + ux * d), p(y0 + uy * d), p(x0 + ux * d2), p(y0 + uy * d2)],
                          fill=color, width=p(width))
                d += dash + gap
    if arrow_end and len(pts) >= 2:
        x0, y0 = pts[-2]
        x1, y1 = pts[-1]
        ang = math.atan2(y1 - y0, x1 - x0)
        draw_arrow_head(draw, x1, y1, ang, head, color)
    if arrow_start and len(pts) >= 2:
        x0, y0 = pts[1]
        x1, y1 = pts[0]
        ang = math.atan2(y1 - y0, x1 - x0)
        draw_arrow_head(draw, x1, y1, ang, head, color)

def badge_label(draw, cx, cy, label, fg, bg=BG, border=None, sz=12.5):
    f = font(FONT_B, sz)
    bb = draw.textbbox((0, 0), label, font=f)
    tw = (bb[2] - bb[0]) / S
    th = (bb[3] - bb[1]) / S
    pad_x, pad_y = 9, 4
    w, h = tw + pad_x * 2, th + pad_y * 2
    rrect(draw, (cx - w/2, cy - h/2, cx + w/2, cy + h/2), r=6, fill=bg, outline=border or fg, width=1.4)
    text(draw, (cx, cy), label, FONT_B, sz, fill=fg, anchor="mm")

def draw_mini_win98_window(draw, x, y, w, h, title, fill_body, body_lines=None):
    draw.rectangle([p(x), p(y), p(x+w), p(y+h)], fill=WIN98_GRAY, outline=(235, 235, 235), width=p(1.5))
    draw.line([p(x), p(y+h), p(x+w), p(y+h)], fill=(64, 64, 64), width=p(2))
    draw.line([p(x+w), p(y), p(x+w), p(y+h)], fill=(64, 64, 64), width=p(2))
    tb_h = 22
    draw.rectangle([p(x+3), p(y+3), p(x+w-3), p(y+3+tb_h)], fill=WIN98_BLUE)
    text(draw, (x + 8, y + 3 + tb_h/2), title, FONT_B, 11, fill=(255, 255, 255), anchor="lm")
    for idx, ch in enumerate(["_", "o", "x"]):
        bx = x + w - 48 + idx * 14
        by = y + 6
        draw.rectangle([p(bx), p(by), p(bx+12), p(by+15)], fill=WIN98_GRAY, outline=(80, 80, 80), width=p(1))
        text(draw, (bx + 6, by + 7.5), ch, FONT_B, 9, fill=(20, 20, 20), anchor="mm")
    draw.rectangle([p(x+4), p(y+3+tb_h+2), p(x+w-4), p(y+h-4)], fill=fill_body, outline=(96, 96, 96), width=p(1))
    if body_lines:
        cy = y + 3 + tb_h + 18
        for line, col, sz in body_lines:
            text(draw, (x + w/2, cy), line, FONT_M, sz, fill=col, anchor="mm")
            cy += sz + 8

def main():
    img = Image.new("RGB", (W * S, H * S), BG)
    draw = ImageDraw.Draw(img)

    # Subtle background blueprint grid
    grid_col = (18, 26, 44)
    for gx in range(0, W, 40):
        draw.line([p(gx), 0, p(gx), p(H)], fill=grid_col, width=1)
    for gy in range(0, H, 40):
        draw.line([0, p(gy), p(W), p(gy)], fill=grid_col, width=1)

    # =========================================================================
    # HEADER (y=24..122)
    # =========================================================================
    rrect(draw, (44, 24, W - 44, 122), r=16, fill=(16, 23, 38), outline=(50, 70, 108), width=2)
    text(draw, (74, 52), "HOW IT WORKS:  Pure-VirtIO Windows 98 SE + Stage-3 GPU Linux Portal",
         FONT_B, 28, fill=TXT_HI, anchor="lm")
    text(draw, (74, 92),
         "Real, unmodified Windows 98 SE running at 4K on modern bare metal — custom VirtIO drivers, VirGL 3D games, & zero-copy GPU-composited Linux apps",
         FONT_R, 16, fill=TXT_MID, anchor="lm")

    px = W - 74
    for lbl, fg, bg in reversed([
        ("Real Win98SE Kernel", TEAL, TEAL_BG),
        ("0% CPU Portal Video", CYAN, CYAN_BG),
        ("Hardware Cursor", GREEN_BR, GREEN_BG),
        ("60 FPS VSync", AMBER, AMBER_BG),
    ]):
        f = font(FONT_B, 13)
        bb = draw.textbbox((0, 0), lbl, font=f)
        tw = (bb[2] - bb[0]) / S + 24
        px -= tw
        pill(draw, px, 38, lbl, fg, bg, sz=13)
        px -= 10

    # =========================================================================
    # LEFT CONTAINER: REAL WINDOWS 98 SE GUEST (x=44..1430, y=148..862)
    # =========================================================================
    rrect(draw, (44, 148, 1430, 862), r=18, fill=TEAL_BG, outline=TEAL, width=2.5)
    rrect(draw, (60, 164, 1414, 206), r=8, fill=WIN98_BLUE)
    text(draw, (78, 185), "GUEST VM:  Real Windows 98 SE (4.10.2222A, 3 GB RAM)  —  Running on KVM / QEMU i386",
         FONT_B, 18, fill=(255, 255, 255), anchor="lm")
    pill(draw, 1152, 172, "NO IDE / NO VGA / NO SB16", (255, 232, 163), (38, 42, 84), border=AMBER, sz=12)

    # --- Tier 1: Win98 Applications (y=224..446) ---
    # Box 1A: Classic Win98 Apps
    rrect(draw, (64, 224, 456, 446), r=12, fill=CARD_BG, outline=(56, 132, 140), width=2)
    text(draw, (82, 246), "Native Win98 Apps & Shell", FONT_B, 16, fill=TEAL, anchor="lm")
    text(draw, (82, 268), "Explorer, Start Menu, MS Paint, Win16/32", FONT_R, 12.5, fill=TXT_DIM, anchor="lm")
    draw_mini_win98_window(draw, 84, 286, 172, 142, "cirno - Paint", (255, 255, 255), [
        ("Classic Win98", (20, 20, 20), 11.5),
        ("2D GDI / DIBENG", (0, 100, 100), 10.5),
        ("Up to 4K", (50, 50, 50), 11),
        ("3840 x 2160", (50, 50, 50), 10.5),
    ])
    draw_mini_win98_window(draw, 268, 286, 170, 142, "Start Menu", (212, 208, 200), [
        ("Real Win98", (15, 15, 15), 11.5),
        ("Z-Order, Alt-Tab,", (35, 35, 35), 10.5),
        ("Taskbar, Window", (35, 35, 35), 10.5),
        ("Borders & Clip", (35, 35, 35), 10.5),
    ])

    # Box 1B: 3D Games (Direct3D 8 -> VirGL)
    rrect(draw, (474, 224, 886, 446), r=12, fill=CARD_BG, outline=AMBER, width=2)
    text(draw, (492, 246), "Native Win98 3D Games", FONT_B, 16, fill=AMBER, anchor="lm")
    text(draw, (492, 268), "Touhou 7: Perfect Cherry Blossom (Direct3D 8)", FONT_R, 12.5, fill=TXT_DIM, anchor="lm")
    rrect(draw, (492, 288, 868, 358), r=9, fill=AMBER_BG, outline=AMBER, width=1.5)
    text(draw, (680, 310), "Custom d3d8.dll  (d3d8virgl)", FONT_B, 15, fill=AMBER, anchor="mm")
    text(draw, (680, 336), "Translates D3D8 draw calls -> VirGL Gallium3D streams", FONT_R, 12.5, fill=TXT_MID, anchor="mm")
    rrect(draw, (492, 374, 868, 430), r=9, fill=CARD_SUB, outline=BORDER_SUB, width=1.2)
    text(draw, (680, 393), "Monotonic 2 MB VB Ring  +  60 Hz QPC Pacing", FONT_M, 11.5, fill=TXT_HI, anchor="mm")
    text(draw, (680, 414), "Hardware-rendered on Host GPU via \\\\.\\VIOGPU9 IOCTLs", FONT_R, 11.5, fill=TXT_DIM, anchor="mm")

    # Box 1C: Portal98.exe Chroma-Key Shells
    rrect(draw, (904, 224, 1412, 446), r=12, fill=CARD_BG, outline=CYAN, width=2.2)
    text(draw, (922, 246), "portal98.exe  (Win98 Chroma-Key Shells)", FONT_B, 16, fill=CYAN, anchor="lm")
    text(draw, (922, 268), "Real Win98 windows — client area is just a flat color key!", FONT_R, 12.5, fill=TXT_DIM, anchor="lm")
    draw_mini_win98_window(draw, 922, 286, 224, 142, "Falkon [Stage-3]", (14, 26, 46), [
        ("Chroma-Key Fill:", CYAN, 11.5),
        ("RGB(1, 2, 3+slot)", AMBER, 12.5),
        ("0 pixel bytes in Win98!", GREEN_BR, 11.5),
        ("0% Guest CPU load", TXT_MID, 10.5),
    ])
    rrect(draw, (1158, 286, 1396, 428), r=9, fill=CYAN_BG, outline=(44, 142, 170), width=1.5)
    text(draw, (1277, 308), "What Win98 handles:", FONT_B, 13, fill=CYAN, anchor="mm")
    for idx, ln in enumerate([
        "- Move / Resize / Minimize",
        "- Taskbar & Alt-Tab",
        "- Real Z-order occlusion",
        "  (Start Menu on top!)",
        "- Sends tiny input/rect",
        "  packets over VirtIO-Net",
    ]):
        text(draw, (1172, 332 + idx * 16), ln, FONT_R, 12, fill=TXT_MID, anchor="lm")

    # --- Tier 2: Custom Pure-VirtIO Ring-0 Win9x Driver Suite (y=486..658) ---
    rrect(draw, (64, 486, 1412, 658), r=12, fill=CARD_DARK, outline=PURPLE, width=2)
    text(draw, (84, 508), "Custom Pure-VirtIO Windows 9x Driver Suite", FONT_B, 16, fill=PURPLE, anchor="lm")
    text(draw, (458, 508), "(Written from scratch in C / Watcom 16-bit & 32-bit Ring-0 VxD / MPD / NDIS)", FONT_R, 12.5, fill=TXT_DIM, anchor="lm")

    drivers = [
        ("viogpu9.drv + .vxd", TEAL,    ["2D 4K Scanout (3840x2160)", "8 ms Dirty-Rect Coalescing", "VirGL 3D Bridge (IOCTLs)", "64x64 BGRA HW cursorq"]),
        ("vioscsi9.mpd",       PURPLE,  ["VirtIO-SCSI 1.0 Miniport", "NVMe-class Disk I/O", "Replaces legacy IDE", "Queue size 1024"]),
        ("vionet9.sys",        CYAN,    ["VirtIO-Net NDIS 3.1", "TCP_NODELAY Portal Link", "SMB1 Shared Folder", "Replaces NE2000/PCnet"]),
        ("viosnd9.drv + .vxd", GREEN_BR,["VirtIO-Sound 1.0 PCM", "WaveOut Ring-0 Audio", "Zero SB16/AC97 emulation", "Mixed into PipeWire"]),
        ("qemouse.drv",        AMBER,   ["Patched VMMouse Abs", "Exact 1:1 Pointer Mapping", "No acceleration drift", "Drives HW cursorq"]),
    ]
    dx = 80
    dw = 254
    for name, col, bullets in drivers:
        rrect(draw, (dx, 528, dx + dw, 642), r=9, fill=CARD_SUB, outline=col, width=1.6)
        text(draw, (dx + dw/2, 546), name, FONT_M, 13, fill=col, anchor="mm")
        draw.line([p(dx + 12), p(560), p(dx + dw - 12), p(560)], fill=BORDER_SUB, width=p(1))
        for bi, b in enumerate(bullets):
            text(draw, (dx + 12, 576 + bi * 17), "• " + b, FONT_R, 11.5, fill=TXT_MID, anchor="lm")
        dx += dw + 12

    # --- Tier 3: QEMU + KVM Virtualization Engine (y=698..844) ---
    rrect(draw, (64, 698, 1412, 844), r=12, fill=(20, 24, 44), outline=INDIGO, width=2)
    text(draw, (84, 720), "KVM + QEMU (qemu-system-i386)", FONT_B, 16, fill=(140, 158, 255), anchor="lm")
    text(draw, (370, 720), "Native x86 CPU execution via KVM  +  Paravirtual VirtIO PCI devices", FONT_R, 12.5, fill=TXT_DIM, anchor="lm")

    qboxes = [
        ("virtio-vga-gl + virglrenderer", AMBER, "Executes Win98 VirGL 3D & 2D scanout directly on Host GPU\nExports Win98 VRAM DMA-BUF + cursorq via D-Bus"),
        ("virtio-scsi-pci  /  virtio-sound-pci", PURPLE, "qcow2 on NVMe SSD  |  PipeWire Audio\nUSB EHCI/UHCI (NUSB 3.6)  |  ivshmem fallback"),
        ("virtio-net-pci (user-net)", CYAN, "Forwards Win98 10.0.2.2:9898 -> host portal-hostd\n+ SMB1 bridge (\\\\linuxhost\\shared)"),
    ]
    qx = 80
    qws = [512, 412, 370]
    for (qtitle, qcol, qdesc), qw in zip(qboxes, qws):
        rrect(draw, (qx, 740, qx + qw, 828), r=9, fill=CARD_SUB, outline=qcol, width=1.6)
        text(draw, (qx + qw/2, 760), qtitle, FONT_M, 13, fill=qcol, anchor="mm")
        lines = qdesc.split("\n")
        text(draw, (qx + qw/2, 786), lines[0], FONT_R, 11.8, fill=TXT_MID, anchor="mm")
        text(draw, (qx + qw/2, 806), lines[1], FONT_R, 11.8, fill=TXT_DIM, anchor="mm")
        qx += qw + 12

    # Internal arrows inside Guest (Apps -> Drivers -> QEMU)
    draw_polyline_arrow(draw, [(260, 446), (260, 486)], TEAL, width=2.8)
    draw_polyline_arrow(draw, [(680, 446), (680, 466), (206, 466), (206, 486)], AMBER, width=2.8)
    draw_polyline_arrow(draw, [(1158, 446), (1158, 466), (738, 466), (738, 486)], CYAN, width=2.5, dashed=True, arrow_start=True)
    # Drivers -> QEMU
    draw_polyline_arrow(draw, [(207, 658), (207, 698)], AMBER, width=3)
    draw_polyline_arrow(draw, [(473, 658), (473, 678), (740, 678), (740, 698)], PURPLE, width=2.5, arrow_start=True)
    draw_polyline_arrow(draw, [(1005, 658), (1005, 678), (870, 678), (870, 698)], GREEN_BR, width=2.5)
    draw_polyline_arrow(draw, [(739, 658), (739, 671), (1210, 671), (1210, 698)], CYAN, width=2.5, dashed=True, arrow_start=True)
    draw_polyline_arrow(draw, [(1271, 658), (1271, 698)], AMBER, width=2.2, dashed=True, arrow_start=True)

    # =========================================================================
    # RIGHT CONTAINER: MODERN LINUX APPS ON HOST (x=1544..2356, y=148..862)
    # =========================================================================
    rrect(draw, (1544, 148, 2356, 862), r=18, fill=CYAN_BG, outline=CYAN, width=2.5)
    rrect(draw, (1560, 164, 2340, 206), r=8, fill=(14, 92, 118))
    text(draw, (1578, 185), "LINUX HOST APPS:  Native 64-bit Debian 13 Apps (Full Modern GPU)",
         FONT_B, 17, fill=(255, 255, 255), anchor="lm")

    # Modern app cards (y=224..446)
    lapps = [
        ("Falkon Browser", "QtWebEngine / Chromium", "Modern HTTPS, TLS 1.3,", "YouTube, WebGL, JS", CYAN),
        ("Linux Terminal", "xterm / Debian 13 bash", "Full 64-bit Linux tools,", "nvidia-smi, SSH, git", GREEN_BR),
        ("3D / Steam / GL", "glxgears, OpenGL, Vulkan", "Native 64-bit Linux", "GPU apps & games", PINK),
    ]
    lx = 1564
    lw = 246
    for title, sub, l1, l2, col in lapps:
        rrect(draw, (lx, 224, lx + lw, 446), r=12, fill=CARD_BG, outline=col, width=2)
        text(draw, (lx + lw/2, 250), title, FONT_B, 16, fill=col, anchor="mm")
        text(draw, (lx + lw/2, 272), sub, FONT_M, 11.2, fill=TXT_DIM, anchor="mm")
        rrect(draw, (lx + 12, 290, lx + lw - 12, 430), r=8, fill=CARD_DARK, outline=BORDER_SUB, width=1.2)
        text(draw, (lx + lw/2, 328), l1, FONT_R, 13, fill=TXT_HI, anchor="mm")
        text(draw, (lx + lw/2, 352), l2, FONT_R, 13, fill=TXT_HI, anchor="mm")
        pill(draw, lx + 38, 384, "Hardware GPU Accel", col, CARD_SUB, sz=11.5)
        lx += lw + 16

    # Isolated Xwayland (y=486..658)
    rrect(draw, (1564, 486, 2336, 658), r=12, fill=CARD_BG, outline=CYAN, width=2)
    text(draw, (1584, 510), "Isolated Headless Xwayland Instances (Glamor GPU)", FONT_B, 16, fill=CYAN, anchor="lm")
    text(draw, (1584, 532), "One private X11/Wayland display per portal window (:98, :99, :100, ...) — zero window bleed", FONT_R, 12, fill=TXT_DIM, anchor="lm")
    for idx, (disp, appname, slot) in enumerate([
        ("Xwayland :98", "Falkon (Slot 0)", "Key #010203"),
        ("Xwayland :99", "glxgears (Slot 1)", "Key #010204"),
        ("Xwayland :100", "xterm (Slot 2)", "Key #010205"),
    ]):
        sx = 1582 + idx * 248
        rrect(draw, (sx, 550, sx + 236, 642), r=9, fill=CARD_SUB, outline=(52, 152, 180), width=1.5)
        text(draw, (sx + 118, 570), disp, FONT_M, 13, fill=CYAN, anchor="mm")
        text(draw, (sx + 118, 594), appname, FONT_B, 13, fill=TXT_HI, anchor="mm")
        text(draw, (sx + 118, 620), "GPU VRAM DMA-BUF (" + slot + ")", FONT_R, 10.8, fill=TXT_DIM, anchor="mm")

    # portal-hostd (narrowed slightly on right to leave dedicated clean cyan DMA-BUF bus lane at x=2316!)
    rrect(draw, (1564, 698, 2292, 844), r=12, fill=CARD_DARK, outline=(62, 168, 210), width=2)
    text(draw, (1582, 722), "portal-hostd  (Session & Input Broker on 127.0.0.1:9898)", FONT_B, 15.5, fill=CYAN, anchor="lm")
    for idx, line in enumerate([
        "• Spawns each app's private Xwayland + passes Wayland socket via SCM_RIGHTS",
        "• Receives Win98 keys, mouse, wheel, resize, clipboard & window rect over TCP",
        "• Injects input into Xwayland (XTest) & tells compositor exact Win98 bounds",
        "• ZERO pixel bytes ever cross TCP or enter the Windows 98 VM in Stage-3!",
    ]):
        text(draw, (1582, 750 + idx * 22), line, FONT_R, 12.5, fill=TXT_MID, anchor="lm")

    # Arrows inside Right column
    draw_polyline_arrow(draw, [(1687, 446), (1687, 486)], CYAN, width=2.8)
    draw_polyline_arrow(draw, [(1949, 446), (1949, 486)], CYAN, width=2.8)
    draw_polyline_arrow(draw, [(2211, 446), (2211, 486)], CYAN, width=2.8)
    draw_polyline_arrow(draw, [(1928, 698), (1928, 658)], CYAN, width=2.5, dashed=True, arrow_start=True)

    # Cross-boundary TCP Control Arrow (QEMU virtio-net <-> portal-hostd) — 100% OPEN CHANNEL!
    draw_polyline_arrow(draw, [(1412, 784), (1564, 784)], CYAN, width=3, dashed=True, arrow_start=True)
    badge_label(draw, 1487, 752, "TCP Control", CYAN, bg=(10, 20, 34), sz=11.5)
    badge_label(draw, 1487, 816, "No Pixels!", GREEN_BR, bg=(14, 28, 18), sz=11.5)

    # =========================================================================
    # MIDDLE MERGE BAND: win98-compositor (x=44..2356, y=976..1246)
    # =========================================================================
    rrect(draw, (44, 976, 2356, 1246), r=18, fill=INDIGO_BG, outline=(129, 140, 248), width=2.8)
    text(draw, (72, 1004), "THE MAGIC MERGE LAYER:  win98-compositor  (Custom EGL / GLES 3.0 GPU Compositor + Embedded Wayland Server)",
         FONT_B, 19, fill=TXT_HI, anchor="lm")
    pill(draw, 1846, 988, "< 0.2 ms GPU Pass  |  2 MiB VRAM  |  ~2% CPU", GREEN_BR, GREEN_BG, sz=12.5)

    # Step 1: Win98 Scanout DMA-BUF
    rrect(draw, (72, 1036, 566, 1224), r=12, fill=CARD_BG, outline=TEAL, width=2)
    text(draw, (92, 1058), "1. Win98 Scanout (GPU DMA-BUF)", FONT_B, 15, fill=TEAL, anchor="lm")
    draw.rectangle([p(92), p(1076), p(546), p(1206)], fill=WIN98_TEAL, outline=(90, 180, 180), width=p(1.5))
    draw.rectangle([p(92), p(1190), p(546), p(1206)], fill=WIN98_GRAY)
    draw.rectangle([p(94), p(1192), p(134), p(1204)], fill=WIN98_GRAY, outline=(40, 40, 40), width=p(1))
    text(draw, (114, 1198), "Start", FONT_B, 9, fill=(0, 0, 0), anchor="mm")
    draw.rectangle([p(146), p(1084), p(371), p(1180)], fill=(8, 16, 30), outline=WIN98_GRAY, width=p(2))
    draw.rectangle([p(146), p(1084), p(371), p(1098)], fill=WIN98_BLUE)
    text(draw, (258, 1136), "Chroma-Key Hole #010203", FONT_M, 11, fill=CYAN, anchor="mm")
    text(draw, (258, 1154), "(empty solid color in Win98)", FONT_R, 10.5, fill=TXT_DIM, anchor="mm")
    draw.rectangle([p(96), p(1128), p(178), p(1190)], fill=WIN98_GRAY, outline=(60, 60, 60), width=p(1.5))
    draw.rectangle([p(98), p(1130), p(110), p(1188)], fill=WIN98_BLUE)
    text(draw, (144, 1159), "Start\nMenu", FONT_B, 10, fill=(10, 10, 10), anchor="mm")
    draw.rectangle([p(386), p(1096), p(532), p(1180)], fill=(96, 40, 74), outline=AMBER, width=p(1.5))
    text(draw, (459, 1130), "Touhou 7", FONT_B, 11, fill=AMBER, anchor="mm")
    text(draw, (459, 1148), "VirGL 3D", FONT_R, 10, fill=TXT_HI, anchor="mm")

    text(draw, (596, 1130), "+", FONT_SYM, 36, fill=CYAN, anchor="mm")

    # Step 2: Linux DMA-BUF Textures
    rrect(draw, (626, 1036, 1068, 1224), r=12, fill=CARD_BG, outline=CYAN, width=2)
    text(draw, (646, 1058), "2. Linux App VRAM DMA-BUFs", FONT_B, 15, fill=CYAN, anchor="lm")
    rrect(draw, (646, 1078, 1048, 1118), r=7, fill=CARD_SUB, outline=CYAN, width=1.4)
    text(draw, (847, 1098), "Slot 0 DMA-BUF:  Falkon (Wikipedia / YouTube)", FONT_M, 12, fill=TXT_HI, anchor="mm")
    rrect(draw, (646, 1126, 1048, 1166), r=7, fill=CARD_SUB, outline=GREEN_BR, width=1.4)
    text(draw, (847, 1146), "Slot 1 DMA-BUF:  Linux Terminal (nvidia-smi)", FONT_M, 12, fill=TXT_HI, anchor="mm")
    rrect(draw, (646, 1174, 1048, 1212), r=7, fill=CARD_SUB, outline=PINK, width=1.4)
    text(draw, (847, 1193), "Slot 2 DMA-BUF:  glxgears (Hardware OpenGL)", FONT_M, 12, fill=TXT_HI, anchor="mm")

    text(draw, (1098, 1130), "=", FONT_SYM, 36, fill=GREEN_BR, anchor="mm")

    # Step 3: Single-Pass GLES 3.0 Chroma-Key Shader
    rrect(draw, (1128, 1036, 1796, 1224), r=12, fill=CARD_BG, outline=GREEN_BR, width=2.2)
    text(draw, (1148, 1058), "3. Single GLES 3.0 Shader Pass (In GPU VRAM!)", FONT_B, 15, fill=GREEN_BR, anchor="lm")
    rrect(draw, (1148, 1078, 1776, 1166), r=8, fill=(11, 18, 30), outline=BORDER_SUB, width=1.2)
    text(draw, (1164, 1098), "if (pixel == slot_chroma_key && inside_win98_client_rect)", FONT_M, 12.5, fill=CYAN, anchor="lm")
    text(draw, (1184, 1120), "fragColor = sample(linux_dmabuf_texture[slot]);", FONT_M, 12.5, fill=GREEN_BR, anchor="lm")
    text(draw, (1164, 1142), "else  fragColor = win98_scanout_pixel;  // Start Menu, Paint, Touhou!", FONT_M, 12.5, fill=AMBER, anchor="lm")
    text(draw, (1152, 1186), "Because Win98's GDI naturally paints overlapping menus/windows OVER the chroma-key,", FONT_R, 12.5, fill=TXT_MID, anchor="lm")
    text(draw, (1152, 1206), "Win98 Z-order clipping works pixel-perfectly on hardware-accelerated Linux apps!", FONT_B, 12.5, fill=TXT_HI, anchor="lm")

    # Step 4: Dedicated Hardware Cursor Plane Card
    rrect(draw, (1822, 1036, 2328, 1224), r=12, fill=GREEN_BG, outline=GREEN_BR, width=2)
    text(draw, (1842, 1058), "4. Native Hardware Cursor Plane", FONT_B, 15, fill=GREEN_BR, anchor="lm")
    text(draw, (1842, 1086), "QEMU D-Bus CursorDefine + MouseSet", FONT_M, 12, fill=AMBER, anchor="lm")
    text(draw, (1842, 1112), "• Uploads Win98 64x64 BGRA cursor directly", FONT_R, 12.5, fill=TXT_MID, anchor="lm")
    text(draw, (1842, 1132), "  to GPU cursor plane (XRenderCreateCursor)", FONT_R, 12.5, fill=TXT_MID, anchor="lm")
    text(draw, (1842, 1158), "• 0 ms physical cursor move lag", FONT_B, 12.5, fill=GREEN_BR, anchor="lm")
    text(draw, (1842, 1180), "• 0 Win98 framebuffer flushes on mouse move", FONT_B, 12.5, fill=GREEN_BR, anchor="lm")
    text(draw, (1842, 1202), "• Crisp white-haloed I-beam over dark/light UI", FONT_R, 12.5, fill=TXT_MID, anchor="lm")

    # Clean, non-overlapping bus lanes between Tier 3 (y=844/862) and win98-compositor (y=976)!
    # 1) QEMU virtio-vga-gl -> Win98 Scanout DMA-BUF (straight vertical drop at x=306)
    draw_polyline_arrow(draw, [(306, 844), (306, 976)], AMBER, width=4)
    badge_label(draw, 306, 916, "QEMU D-Bus: Win98 VRAM DMA-BUF (ScanoutDMABUF)", AMBER, bg=(26, 22, 14), sz=12)

    # 2) QEMU cursorq -> Hardware Cursor Plane (clean upper horizontal lane at y=896)
    draw_polyline_arrow(draw, [(536, 844), (536, 896), (2074, 896), (2074, 976)], GREEN_BR, width=3)
    badge_label(draw, 1270, 896, "QEMU D-Bus: cursorq CursorDefine / MouseSet (64x64 ARGB HW Cursor)", GREEN_BR, bg=(14, 28, 16), sz=12)

    # 3) Xwayland -> Linux DMA-BUF Textures (dedicated vertical lane at x=2316 down to lower lane y=942 -> x=847!)
    draw_polyline_arrow(draw, [(2316, 658), (2316, 942), (847, 942), (847, 976)], CYAN, width=4)
    badge_label(draw, 1520, 942, "Embedded Wayland (zwp_linux_dmabuf_v1): Zero-Copy GPU DMA-BUFs (0 CPU copies!)", CYAN, bg=(10, 26, 38), sz=12)

    # =========================================================================
    # BOTTOM HARDWARE LAYER: BARE-METAL HOST (x=44..2356, y=1306..1464)
    # Ordered directly beneath the exact matching compositor outputs!
    # =========================================================================
    rrect(draw, (44, 1306, 2356, 1464), r=16, fill=(15, 24, 18), outline=GREEN, width=2.5)
    text(draw, (72, 1334), "MODERN BARE-METAL HARDWARE  (Debian 13 Micro-Host — Any Modern PC / GPU)",
         FONT_B, 17, fill=GREEN_BR, anchor="lm")

    hw_cards = [
        ("Modern GPU (NVIDIA GTX 1080 Ti / AMD / Intel)", GREEN_BR,
         "Runs Win98 VirGL 3D + Linux OpenGL/Vulkan + Chroma-Key Shader + 60 Hz VSync Scanout (Xorg)", 996),
        ("NVMe SSD + LAN / Wi-Fi", PURPLE,
         "Full NVMe speed via vioscsi9\nGigabit / Wi-Fi via vionet9", 356),
        ("Host Audio (PipeWire)", CYAN,
         "Seamlessly mixes Win98 viosnd9\n+ Linux browser / game audio", 356),
        ("Physical Monitor & HID (Mouse / Keyboard)", TEAL,
         "1:1 Sharp Scanout + Native GPU HW Cursor Plane\nKeyboard & Mouse -> Compositor -> QEMU", 506),
    ]
    hx = 72
    for htitle, hcol, hdesc, hw_w in hw_cards:
        rrect(draw, (hx, 1356, hx + hw_w, 1446), r=10, fill=CARD_BG, outline=hcol, width=1.8)
        text(draw, (hx + hw_w/2, 1378), htitle, FONT_B, 14, fill=hcol, anchor="mm")
        lines = hdesc.split("\n")
        if len(lines) == 1:
            text(draw, (hx + hw_w/2, 1413), lines[0], FONT_R, 12.5, fill=TXT_MID, anchor="mm")
        else:
            text(draw, (hx + hw_w/2, 1404), lines[0], FONT_R, 12, fill=TXT_MID, anchor="mm")
            text(draw, (hx + hw_w/2, 1424), lines[1], FONT_R, 12, fill=TXT_DIM, anchor="mm")
        hx += hw_w + 14

    # Straight vertical arrows directly into the matching hardware blocks!
    draw_polyline_arrow(draw, [(570, 1246), (570, 1306)], GREEN_BR, width=4)
    badge_label(draw, 570, 1276, "eglSwapBuffers (60 Hz VSync, 0 Tearing)", GREEN_BR, bg=(14, 28, 16), sz=12)

    draw_polyline_arrow(draw, [(2074, 1246), (2074, 1306)], TEAL, width=3.5, arrow_start=True)
    badge_label(draw, 2074, 1276, "Display Scanout + GPU HW Cursor  <->  Mouse / Keyboard", TEAL, bg=(12, 28, 34), sz=12)

    # =========================================================================
    # FOOTER LEGEND (y=1484..1524)
    # =========================================================================
    lx = 56
    ly = 1504
    text(draw, (lx, ly), "DATA PATHS:", FONT_B, 13, fill=TXT_DIM, anchor="lm")
    lx += 110
    legend = [
        (CYAN,     False, "Zero-Copy GPU VRAM DMA-BUF (0 CPU pixel copies)"),
        (AMBER,    False, "VirtIO-GPU 2D / VirGL 3D Commands"),
        (GREEN_BR, False, "Hardware Cursor Plane & Physical VSync Scanout"),
        (CYAN,     True,  "Lightweight Control / Input / Resize Events (No Pixels)"),
    ]
    for col, dash, lbl in legend:
        draw_polyline_arrow(draw, [(lx, ly), (lx + 54, ly)], col, width=3, dashed=dash, head=8)
        text(draw, (lx + 64, ly), lbl, FONT_R, 13, fill=TXT_MID, anchor="lm")
        f = font(FONT_R, 13)
        bb = draw.textbbox((0, 0), lbl, font=f)
        lx += 64 + (bb[2] - bb[0]) / S + 44

    # Downscale 2x -> 1x with Lanczos for silky-smooth anti-aliased final PNG
    out = img.resize((W, H), Image.Resampling.LANCZOS)
    import os
    out_path = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "docs", "images", "win98-architecture.png")
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    out.save(out_path, "PNG", optimize=True)
    print("Saved:", out_path, out.size)

if __name__ == "__main__":
    main()
