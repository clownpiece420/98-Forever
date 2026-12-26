/*
 * bios_config.c - Declarative schema, line-preserving parser & atomic CMOS saver
 */
#define _POSIX_C_SOURCE 200809L

#include "bios_schema.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#define BIOS_MAX_CONF_LINE 65536
#define BIOS_MAX_STAGED_SZ 16384

static const bios_cat_spec_t k_bios_cats[BIOS_CAT_COUNT] = {
    [BIOS_CAT_BOOT] = {
        .title       = "Boot & Virtual Media",
        .short_title = "BOOT & POWER",
        .desc_line1  = "Configure POST boot delay, disk persistence/snapshot mode,",
        .desc_line2  = "host auto-poweroff, and VirtIO-SCSI CD-ROM passthrough.",
    },
    [BIOS_CAT_CPU_KVM] = {
        .title       = "CPU, Memory & KVM Tuning",
        .short_title = "CPU & KVM",
        .desc_line1  = "Configure Guest RAM, 2MB Hugepages, QEMU CPU model (+invtsc),",
        .desc_line2  = "multi-core/SMT vCPU pinning, HPET, and SCSI IOThread.",
    },
    [BIOS_CAT_VIDEO] = {
        .title       = "Video & GPU Acceleration",
        .short_title = "VIDEO & GPU",
        .desc_line1  = "Configure Kiosk/Headless mode, VirGL 3D, Stage-3 DMA-BUF,",
        .desc_line2  = "GPU scaling (XRandR sync), and monitor refresh rate cap.",
    },
    [BIOS_CAT_INPUT] = {
        .title       = "Input & Peripherals",
        .short_title = "INPUT & USB",
        .desc_line1  = "Configure host libinput flat/adaptive mouse curve, pointer",
        .desc_line2  = "speed, Win98 mouse coalescing Hz, and idle USB controllers.",
    },
    [BIOS_CAT_AUDIO_STORAGE] = {
        .title       = "Audio, Storage & Debug",
        .short_title = "AUDIO & MISC",
        .desc_line1  = "Configure QEMU audio backend, Win98 C:\\WINDOWS\\SYSTEM FUSE",
        .desc_line2  = "write protection, and verbose diagnostic logging.",
    },
};

static const bios_item_spec_t k_bios_items[] = {
    /* ==================== 1. Boot & Virtual Media ==================== */
    {
        .key         = "WIN98_BIOS_POST_DELAY",
        .label       = "POST Boot Delay",
        .cat         = BIOS_CAT_BOOT,
        .opt_count   = 5,
        .opts        = {
            { "0",    "0s (Immediate)" },
            { "2",    "2 Seconds" },
            { "5",    "5 Seconds" },
            { "10",   "10 Seconds" },
            { "wait", "Wait for Key" },
        },
        .default_idx = 1,
        .safe_idx    = 2,
        .help        = {
            "How long POST waits for",
            "DEL before booting Win98.",
            "Enter/Space skips delay.",
            "0s boots as soon as host",
            "subsystems are ready.",
            NULL,
        },
    },
    {
        .key         = "WIN98_DISK_MODE",
        .label       = "Disk Persistence Mode",
        .cat         = BIOS_CAT_BOOT,
        .opt_count   = 2,
        .opts        = {
            { "persist",  "Persistent (Normal)" },
            { "snapshot", "Ephemeral (-snapshot)" },
        },
        .default_idx = 0,
        .safe_idx    = 0,
        .help        = {
            "Persistent saves writes",
            "to win98.qcow2 normally.",
            "Snapshot discards all",
            "disk writes on shutdown",
            "using QEMU -snapshot.",
            NULL,
        },
    },
    {
        .key         = "WIN98_AUTO_POWEROFF",
        .label       = "Win98 Shut Down Action",
        .cat         = BIOS_CAT_BOOT,
        .opt_count   = 2,
        .opts        = {
            { "1", "Power Off Host PC" },
            { "0", "Keep Host Running" },
        },
        .default_idx = 0,
        .safe_idx    = 1,
        .help        = {
            "Controls what happens",
            "when Win98 shuts down",
            "cleanly via Start Menu.",
            "Keep Host Running stays",
            "online for SSH/service.",
            NULL,
        },
    },
    {
        .key         = "WIN98_HOST_CDROM",
        .label       = "Host Optical CD-ROM",
        .cat         = BIOS_CAT_BOOT,
        .opt_count   = 2,
        .opts        = {
            { "auto", "Auto (/dev/sr0)" },
            { "none", "Virtual Tray Only" },
        },
        .default_idx = 0,
        .safe_idx    = 1,
        .help        = {
            "Auto passes through a",
            "physical /dev/sr0 drive",
            "into VirtIO-SCSI ID 1.",
            "Virtual Tray keeps tray",
            "empty for ISO inserts.",
            NULL,
        },
    },

    /* ==================== 2. CPU, Memory & KVM ==================== */
    {
        .key         = "WIN98_RAM_MB",
        .label       = "Guest RAM Allocation",
        .cat         = BIOS_CAT_CPU_KVM,
        .opt_count   = 6,
        .opts        = {
            { "512",  "512 MB (Safe)" },
            { "1024", "1024 MB" },
            { "1536", "1536 MB" },
            { "2048", "2048 MB" },
            { "2560", "2560 MB" },
            { "3072", "3072 MB (Max)" },
        },
        .default_idx = 5,
        .safe_idx    = 0,
        .help        = {
            "RAM given to Windows 98.",
            "512 MB is stock-safe.",
            "Up to 3072 MB requires",
            "patcher9x / HIMEM patch.",
            "Auto-capped on 4GB host.",
            NULL,
        },
    },
    {
        .key         = "WIN98_HUGEPAGES",
        .label       = "Guest RAM 2MB Hugepages",
        .cat         = BIOS_CAT_CPU_KVM,
        .opt_count   = 3,
        .opts        = {
            { "auto", "Auto (2M hugetlb)" },
            { "on",   "Force On (2M)" },
            { "off",  "Disabled (4K)" },
        },
        .default_idx = 0,
        .safe_idx    = 2,
        .help        = {
            "Backs QEMU memfd RAM",
            "with 2MB hugepages to",
            "shrink EPT tables 512x.",
            "Auto skips on <=4GB RAM",
            "hosts automatically.",
            NULL,
        },
    },
    {
        .key         = "WIN98_CPU_MODEL",
        .label       = "QEMU CPU Model",
        .cat         = BIOS_CAT_CPU_KVM,
        .opt_count   = 3,
        .opts        = {
            { "host",        "Host (Default)" },
            { "host-invtsc", "Host +invtsc/Cache" },
            { "pentium3",    "Pentium III (Compat)" },
        },
        .default_idx = 0,
        .safe_idx    = 2,
        .help        = {
            "Host passes native CPU.",
            "+invtsc adds invariant",
            "TSC & L1/L2/L3 cache",
            "info (migratable=no).",
            "Pentium III = max compat",
            NULL,
        },
    },
    {
        .key         = "WIN98_CPU_PIN",
        .label       = "vCPU Core Pinning",
        .cat         = BIOS_CAT_CPU_KVM,
        .opt_count   = 2,
        .opts        = {
            { "auto", "Auto (SMT-Aware)" },
            { "off",  "Off (Linux CFS)" },
        },
        .default_idx = 0,
        .safe_idx    = 1,
        .help        = {
            "Pins Win98 vCPU to CPU0",
            "and isolates VirGL +",
            "compositor on other",
            "physical cores (avoids",
            "SMT sibling contention).",
            NULL,
        },
    },
    {
        .key         = "WIN98_HPET",
        .label       = "QEMU Emulated HPET",
        .cat         = BIOS_CAT_CPU_KVM,
        .opt_count   = 2,
        .opts        = {
            { "off", "Disabled (Faster)" },
            { "on",  "Enabled (Legacy)" },
        },
        .default_idx = 0,
        .safe_idx    = 0,
        .help        = {
            "Win98 does not use HPET.",
            "Disabling removes unused",
            "ACPI HPET device and",
            "saves host KVM timer",
            "polling overhead.",
            NULL,
        },
    },
    {
        .key         = "WIN98_SCSI_IOTHREAD",
        .label       = "VirtIO-SCSI IOThread",
        .cat         = BIOS_CAT_CPU_KVM,
        .opt_count   = 2,
        .opts        = {
            { "off", "Off (Main Loop)" },
            { "on",  "On (Dedicated Thread)" },
        },
        .default_idx = 0,
        .safe_idx    = 0,
        .help        = {
            "Offloads virtio-scsi-pci",
            "disk I/O onto a separate",
            "QEMU iothread so storage",
            "bursts do not stall the",
            "VirGL render main loop.",
            NULL,
        },
    },

    /* ==================== 3. Video & GPU ==================== */
    {
        .key         = "WIN98_MODE",
        .label       = "Display Session Mode",
        .cat         = BIOS_CAT_VIDEO,
        .opt_count   = 3,
        .opts        = {
            { "auto",     "Auto (Monitor Detect)" },
            { "kiosk",    "Bare-Metal Kiosk" },
            { "headless", "Headless LAN VNC" },
        },
        .default_idx = 0,
        .safe_idx    = 0,
        .help        = {
            "Auto uses fullscreen",
            "kiosk if a monitor is",
            "connected, else falls",
            "back to headless LAN",
            "VNC + noVNC + WebAudio.",
            NULL,
        },
    },
    {
        .key         = "WIN98_GL_MODE",
        .label       = "VirGL 3D Acceleration",
        .cat         = BIOS_CAT_VIDEO,
        .opt_count   = 4,
        .opts        = {
            { "auto", "Auto (HW -> SW)" },
            { "hw",   "Force Hardware GPU" },
            { "sw",   "Software (llvmpipe)" },
            { "off",  "Off (2D Only)" },
        },
        .default_idx = 0,
        .safe_idx    = 3,
        .help        = {
            "Controls virtio-vga-gl",
            "OpenGL/VirGL 3D engine.",
            "Off uses plain 2D",
            "virtio-vga for safe",
            "diagnostics.",
            NULL,
        },
    },
    {
        .key         = "WIN98_STAGE3",
        .label       = "Stage-3 GPU Compositor",
        .cat         = BIOS_CAT_VIDEO,
        .opt_count   = 3,
        .opts        = {
            { "auto", "Auto (Zero-Copy)" },
            { "1",    "Force Stage-3" },
            { "0",    "Off (Stage-2 GTK)" },
        },
        .default_idx = 0,
        .safe_idx    = 2,
        .help        = {
            "Zero-copy GPU DMA-BUF",
            "compositor on bare Xorg.",
            "Set Off to fall back to",
            "Stage-2 IVSHMEM + QEMU",
            "GTK window mode.",
            NULL,
        },
    },
    {
        .key         = "WIN98_BLOB",
        .label       = "VirtIO-GPU Blob Memfd",
        .cat         = BIOS_CAT_VIDEO,
        .opt_count   = 2,
        .opts        = {
            { "1", "Enabled (udmabuf)" },
            { "0", "Disabled (Legacy)" },
        },
        .default_idx = 0,
        .safe_idx    = 1,
        .help        = {
            "Enables blob=true on",
            "virtio-vga-gl backed by",
            "shared memfd + udmabuf.",
            "Required for 2MB",
            "hugepage guest RAM.",
            NULL,
        },
    },
    {
        .key         = "WIN98_SYNC_HOST_MODE",
        .label       = "Monitor Mode Sync",
        .cat         = BIOS_CAT_VIDEO,
        .opt_count   = 2,
        .opts        = {
            { "1", "XRandR Native Sync" },
            { "0", "GPU Scale (Fixed)" },
        },
        .default_idx = 0,
        .safe_idx    = 1,
        .help        = {
            "Native Sync switches",
            "monitor timing to match",
            "Win98 modes. GPU Scale",
            "locks native EDID mode",
            "with zero blanking.",
            NULL,
        },
    },
    {
        .key         = "WIN98_MAX_HOST_HZ",
        .label       = "Monitor Max Refresh Cap",
        .cat         = BIOS_CAT_VIDEO,
        .opt_count   = 5,
        .opts        = {
            { "0",   "Uncapped (Native)" },
            { "60",  "60 Hz Cap" },
            { "75",  "75 Hz Cap" },
            { "120", "120 Hz Cap" },
            { "144", "144 Hz Cap" },
        },
        .default_idx = 0,
        .safe_idx    = 1,
        .help        = {
            "Caps XRandR mode sync",
            "refresh rate. Set 60 Hz",
            "for displays/capture",
            "cards that reject 75 Hz",
            "legacy VESA timings.",
            NULL,
        },
    },

    /* ==================== 4. Input & Peripherals ==================== */
    {
        .key         = "WIN98_USB_MODE",
        .label       = "USB Controllers (UHCI/EHCI)",
        .cat         = BIOS_CAT_INPUT,
        .opt_count   = 2,
        .opts        = {
            { "always", "Enabled (USB 1.1+2.0)" },
            { "off",    "Disabled (Save CPU)" },
        },
        .default_idx = 0,
        .safe_idx    = 1,
        .help        = {
            "Controls QEMU piix3-uhci",
            "and usb-ehci devices.",
            "Disabled eliminates",
            "1 kHz idle USB polling",
            "overhead on 2-core CPUs.",
            NULL,
        },
    },
    {
        .key         = "WIN98_MOUSE_ACCEL",
        .label       = "Mouse Accel Profile",
        .cat         = BIOS_CAT_INPUT,
        .opt_count   = 2,
        .opts        = {
            { "flat",     "Flat 1:1 (No Accel)" },
            { "adaptive", "Adaptive (libinput)" },
        },
        .default_idx = 0,
        .safe_idx    = 0,
        .help        = {
            "Host Xorg libinput curve.",
            "Flat 1:1 disables accel",
            "for crisp high-DPI mice.",
            "Adaptive uses velocity",
            "acceleration curve.",
            NULL,
        },
    },
    {
        .key         = "WIN98_MOUSE_SPEED",
        .label       = "Mouse Pointer Speed",
        .cat         = BIOS_CAT_INPUT,
        .opt_count   = 6,
        .opts        = {
            { "-0.50", "-0.50 (Slow)" },
            { "-0.30", "-0.30 (Calm)" },
            { "-0.15", "-0.15 (Mild)" },
            { "0.00",  " 0.00 (Default 1:1)" },
            { "0.25",  "+0.25 (Fast)" },
            { "0.50",  "+0.50 (Faster)" },
        },
        .default_idx = 3,
        .safe_idx    = 3,
        .help        = {
            "Host libinput AccelSpeed",
            "multiplier (-1.0..1.0).",
            "Negative values slow",
            "high-DPI mice cleanly on",
            "1024p/1200p displays.",
            NULL,
        },
    },
    {
        .key         = "WIN98_GUEST_MOUSE_HZ",
        .label       = "Win98 Mouse Coalesce",
        .cat         = BIOS_CAT_INPUT,
        .opt_count   = 3,
        .opts        = {
            { "125", "125 Hz (8ms Default)" },
            { "250", "250 Hz (4ms Snappy)" },
            { "60",  "60 Hz (16ms Low-CPU)" },
        },
        .default_idx = 0,
        .safe_idx    = 0,
        .help        = {
            "Caps Win98 desktop mouse",
            "updates (clicks always",
            "flush immediately). Low",
            "values cut KVM IRQ12",
            "overhead for 8kHz mice.",
            NULL,
        },
    },

    /* ==================== 5. Audio, Storage & Debug ==================== */
    {
        .key         = "WIN98_AUDIO_BACKEND",
        .label       = "QEMU Audio Backend",
        .cat         = BIOS_CAT_AUDIO_STORAGE,
        .opt_count   = 6,
        .opts        = {
            { "auto",     "Auto (PipeWire)" },
            { "pipewire", "PipeWire" },
            { "pa",       "PulseAudio" },
            { "alsa",     "ALSA Direct" },
            { "webaudio", "LAN WebAudio" },
            { "none",     "Disabled (Silent)" },
        },
        .default_idx = 0,
        .safe_idx    = 0,
        .help        = {
            "Host audio backend for",
            "VirtIO-Sound (viosnd9).",
            "Auto picks PipeWire on",
            "bare metal or WebAudio",
            "in headless LAN mode.",
            NULL,
        },
    },
    {
        .key         = "WIN98_PROTECT_SYSTEM",
        .label       = "Protect C:\\WINDOWS\\SYS",
        .cat         = BIOS_CAT_AUDIO_STORAGE,
        .opt_count   = 2,
        .opts        = {
            { "0", "Off (Full R/W)" },
            { "1", "Read-Only from Linux" },
        },
        .default_idx = 0,
        .safe_idx    = 1,
        .help        = {
            "Makes C:\\WINDOWS\\SYSTEM",
            "read-only over the Linux",
            "/mnt/win98/C FUSE mount",
            "to guard against stray",
            "host edits.",
            NULL,
        },
    },
    {
        .key         = "WIN98_DEBUG",
        .label       = "Verbose Debug Logging",
        .cat         = BIOS_CAT_AUDIO_STORAGE,
        .opt_count   = 2,
        .opts        = {
            { "0", "Off (Normal)" },
            { "1", "On (Verbose Logs)" },
        },
        .default_idx = 0,
        .safe_idx    = 1,
        .help        = {
            "Enables extra diagnostic",
            "tracing in session.log",
            "and host appliance tools.",
            "Useful when profiling or",
            "debugging boot issues.",
            NULL,
        },
    },
};

#define K_NUM_ITEMS ((int)(sizeof(k_bios_items) / sizeof(k_bios_items[0])))

const bios_cat_spec_t *bios_get_category(bios_cat_t cat) {
    if (cat < 0 || cat >= BIOS_CAT_COUNT) return NULL;
    return &k_bios_cats[cat];
}

int bios_item_count(void) {
    return K_NUM_ITEMS;
}

const bios_item_spec_t *bios_get_item(int idx) {
    if (idx < 0 || idx >= K_NUM_ITEMS) return NULL;
    return &k_bios_items[idx];
}

int bios_find_item_by_key(const char *key) {
    if (!key) return -1;
    for (int i = 0; i < K_NUM_ITEMS; i++) {
        if (strcmp(k_bios_items[i].key, key) == 0) return i;
    }
    return -1;
}

int bios_find_opt_by_value(const bios_item_spec_t *item, const char *val) {
    if (!item || !val) return -1;
    for (int i = 0; i < item->opt_count; i++) {
        if (strcmp(item->opts[i].value, val) == 0) return i;
    }
    return -1;
}

int bios_items_in_category(bios_cat_t cat, int *out_indices, int max_out) {
    int n = 0;
    for (int i = 0; i < K_NUM_ITEMS; i++) {
        if (k_bios_items[i].cat == cat) {
            if (out_indices && n < max_out) out_indices[n] = i;
            n++;
        }
    }
    return n;
}

bool bios_value_is_safe(const char *val) {
    if (!val || val[0] == '\0') return false;
    size_t len = strlen(val);
    if (len >= BIOS_MAX_VAL_LEN) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)val[i];
        if (!(isalnum(c) || c == '_' || c == '-' || c == '.' || c == '/')) {
            return false;
        }
    }
    return true;
}

void bios_config_init_defaults(bios_config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    for (int i = 0; i < K_NUM_ITEMS; i++) {
        cfg->val_idx[i] = k_bios_items[i].default_idx;
    }
}

void bios_config_load_optimized(bios_config_t *cfg) {
    for (int i = 0; i < K_NUM_ITEMS; i++) {
        if (cfg->val_idx[i] != k_bios_items[i].default_idx ||
            cfg->custom[i] || cfg->sanitized[i]) {
            cfg->val_idx[i] = k_bios_items[i].default_idx;
            cfg->custom[i]  = false;
            cfg->custom_raw[i][0] = '\0';
            cfg->dirty[i]   = true;
        }
    }
}

void bios_config_load_safe(bios_config_t *cfg) {
    for (int i = 0; i < K_NUM_ITEMS; i++) {
        if (cfg->val_idx[i] != k_bios_items[i].safe_idx ||
            cfg->custom[i] || cfg->sanitized[i]) {
            cfg->val_idx[i] = k_bios_items[i].safe_idx;
            cfg->custom[i]  = false;
            cfg->custom_raw[i][0] = '\0';
            cfg->dirty[i]   = true;
        }
    }
}

bool bios_config_is_dirty(const bios_config_t *cfg) {
    for (int i = 0; i < K_NUM_ITEMS; i++) {
        if (cfg->dirty[i]) return true;
    }
    return false;
}

int bios_config_dirty_count(const bios_config_t *cfg) {
    int n = 0;
    for (int i = 0; i < K_NUM_ITEMS; i++) {
        if (cfg->dirty[i]) n++;
    }
    return n;
}

void bios_config_set_idx(bios_config_t *cfg, int item_idx, int opt_idx) {
    const bios_item_spec_t *it = bios_get_item(item_idx);
    if (!it || opt_idx < 0 || opt_idx >= it->opt_count) return;
    if (cfg->val_idx[item_idx] != opt_idx || cfg->custom[item_idx]) {
        cfg->val_idx[item_idx] = opt_idx;
        cfg->custom[item_idx]  = false;
        cfg->custom_raw[item_idx][0] = '\0';
        cfg->dirty[item_idx]   = true;
    }
}

void bios_config_cycle(bios_config_t *cfg, int item_idx, int delta) {
    const bios_item_spec_t *it = bios_get_item(item_idx);
    if (!it || it->opt_count <= 0) return;
    int cur = cfg->val_idx[item_idx];
    int next = (cur + delta) % it->opt_count;
    if (next < 0) next += it->opt_count;
    bios_config_set_idx(cfg, item_idx, next);
}

const char *bios_config_get_value(const bios_config_t *cfg, int item_idx) {
    const bios_item_spec_t *it = bios_get_item(item_idx);
    if (!it) return "";
    if (cfg->custom[item_idx]) return cfg->custom_raw[item_idx];
    int oi = cfg->val_idx[item_idx];
    if (oi < 0 || oi >= it->opt_count) oi = it->default_idx;
    return it->opts[oi].value;
}

const char *bios_config_get_label(const bios_config_t *cfg, int item_idx) {
    const bios_item_spec_t *it = bios_get_item(item_idx);
    if (!it) return "";
    if (cfg->custom[item_idx]) return cfg->custom_raw[item_idx];
    int oi = cfg->val_idx[item_idx];
    if (oi < 0 || oi >= it->opt_count) oi = it->default_idx;
    return it->opts[oi].label;
}

/* Parse status for KEY=VAL assignment lines */
typedef enum {
    PARSE_NOT_ASSIGN = 0, /* Blank, comment, or not an assignment */
    PARSE_OK,             /* Valid key and extracted value */
    PARSE_BAD_VALUE,      /* Valid KEY= prefix, but malformed/overlong RHS value */
} parse_rc_t;

/* Parse a single KEY=VAL shell assignment line (handles quoted + inline # comments). */
static parse_rc_t parse_conf_line(const char *line, char *key_out, size_t key_sz,
                                  char *val_out, size_t val_sz) {
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '\0' || *p == '#' || *p == '\r' || *p == '\n') return PARSE_NOT_ASSIGN;

    /* Optional leading "export " */
    if (strncmp(p, "export", 6) == 0 && (p[6] == ' ' || p[6] == '\t')) {
        p += 6;
        while (*p == ' ' || *p == '\t') p++;
    }

    const char *kstart = p;
    if (!(isalpha((unsigned char)*p) || *p == '_')) return PARSE_NOT_ASSIGN;
    while (isalnum((unsigned char)*p) || *p == '_') p++;
    size_t klen = (size_t)(p - kstart);
    if (klen == 0 || klen >= key_sz) return PARSE_NOT_ASSIGN;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '=') return PARSE_NOT_ASSIGN;
    p++;
    while (*p == ' ' || *p == '\t') p++;

    memcpy(key_out, kstart, klen);
    key_out[klen] = '\0';
    if (val_sz > 0) val_out[0] = '\0';

    /* Strip trailing newline/CR/spaces */
    size_t rlen = strlen(p);
    while (rlen > 0 && (p[rlen - 1] == '\n' || p[rlen - 1] == '\r' ||
                        p[rlen - 1] == ' '  || p[rlen - 1] == '\t')) {
        rlen--;
    }

    if (rlen > 0 && (p[0] == '"' || p[0] == '\'')) {
        /* Quoted value: scan for matching closing quote; allow trailing whitespace + # comment */
        char q = p[0];
        size_t close_pos = 0;
        bool found_close = false;
        for (size_t i = 1; i < rlen; i++) {
            if (p[i] == q) {
                close_pos = i;
                found_close = true;
                break;
            }
        }
        if (!found_close) return PARSE_BAD_VALUE;
        /* Verify nothing but whitespace or a # comment follows closing quote */
        size_t tail = close_pos + 1;
        while (tail < rlen && (p[tail] == ' ' || p[tail] == '\t')) tail++;
        if (tail < rlen && p[tail] != '#') return PARSE_BAD_VALUE;

        size_t vlen = close_pos - 1;
        if (vlen >= val_sz) return PARSE_BAD_VALUE;
        memcpy(val_out, p + 1, vlen);
        val_out[vlen] = '\0';
        return PARSE_OK;
    }

    /* Unquoted value: strip trailing inline comment starting with whitespace + '#' */
    for (size_t i = 0; i < rlen; i++) {
        if (p[i] == '#' && i > 0 && (p[i - 1] == ' ' || p[i - 1] == '\t')) {
            rlen = i;
            while (rlen > 0 && (p[rlen - 1] == ' ' || p[rlen - 1] == '\t')) rlen--;
            break;
        }
    }
    if (rlen >= val_sz) return PARSE_BAD_VALUE;
    memcpy(val_out, p, rlen);
    val_out[rlen] = '\0';
    return PARSE_OK;
}

static bool is_valid_custom_cdrom(const char *val) {
    /* Allow untouched /dev/sr[0-9]+ custom optical paths */
    if (strncmp(val, "/dev/sr", 7) != 0 || val[7] == '\0') return false;
    for (const char *p = val + 7; *p; p++) {
        if (!isdigit((unsigned char)*p)) return false;
    }
    return true;
}

int bios_config_load(bios_config_t *cfg, const char *conf_path) {
    bios_config_init_defaults(cfg);
    if (!conf_path || conf_path[0] == '\0') return -EINVAL;

    FILE *fp = fopen(conf_path, "r");
    if (!fp) {
        if (errno == ENOENT) return 0; /* Fresh/missing conf -> clean defaults */
        return -errno;
    }

    char *line = NULL;
    size_t lcap = 0;
    ssize_t llen;
    char key[BIOS_MAX_KEY_LEN];
    char val[BIOS_MAX_VAL_LEN];
    while ((llen = getline(&line, &lcap, fp)) != -1) {
        if (llen > BIOS_MAX_CONF_LINE) {
            free(line);
            fclose(fp);
            return -E2BIG;
        }
        parse_rc_t pr = parse_conf_line(line, key, sizeof(key), val, sizeof(val));
        if (pr == PARSE_NOT_ASSIGN) continue;
        int idx = bios_find_item_by_key(key);
        if (idx < 0) continue; /* Unmanaged key: ignored on load, preserved on save */

        const bios_item_spec_t *it = &k_bios_items[idx];
        cfg->present[idx] = true;
        int oi = (pr == PARSE_OK) ? bios_find_opt_by_value(it, val) : -1;
        if (oi >= 0) {
            cfg->val_idx[idx]   = oi;
            cfg->custom[idx]    = false;
            cfg->sanitized[idx] = false;
            cfg->custom_raw[idx][0] = '\0';
        } else if (pr == PARSE_OK && strcmp(it->key, "WIN98_HOST_CDROM") == 0 &&
                   is_valid_custom_cdrom(val)) {
            cfg->val_idx[idx]   = it->default_idx;
            cfg->custom[idx]    = true;
            cfg->sanitized[idx] = false;
            snprintf(cfg->custom_raw[idx], sizeof(cfg->custom_raw[idx]), "%s", val);
        } else {
            /* Invalid/corrupt/overlong value -> sanitize cleanly to default & count warning */
            cfg->val_idx[idx]   = it->default_idx;
            cfg->custom[idx]    = false;
            cfg->sanitized[idx] = true;
            cfg->custom_raw[idx][0] = '\0';
            cfg->load_warnings++;
        }
    }

    free(line);
    fclose(fp);
    return 0;
}

/* Dynamic line array for lossless round-trip file editing */
typedef struct {
    char **lines;
    size_t count;
    size_t cap;
} line_vec_t;

static void line_vec_free(line_vec_t *v) {
    for (size_t i = 0; i < v->count; i++) free(v->lines[i]);
    free(v->lines);
    v->lines = NULL;
    v->count = 0;
    v->cap   = 0;
}

static int line_vec_push(line_vec_t *v, const char *s) {
    if (v->count == v->cap) {
        size_t ncap = v->cap ? v->cap * 2 : 64;
        char **nl = realloc(v->lines, ncap * sizeof(char *));
        if (!nl) return -ENOMEM;
        v->lines = nl;
        v->cap   = ncap;
    }
    char *dup = strdup(s);
    if (!dup) return -ENOMEM;
    v->lines[v->count++] = dup;
    return 0;
}

static void set_err(char *err_buf, size_t err_sz, const char *msg, int errnum) {
    if (!err_buf || err_sz == 0) return;
    if (errnum > 0) {
        snprintf(err_buf, err_sz, "%s: %s", msg, strerror(errnum));
    } else {
        snprintf(err_buf, err_sz, "%s", msg);
    }
}

int bios_config_save_atomic(bios_config_t *cfg, const char *conf_path,
                            char *err_buf, size_t err_sz) {
    if (!cfg || !conf_path || conf_path[0] == '\0') {
        set_err(err_buf, err_sz, "Invalid config path", 0);
        return -EINVAL;
    }

    /* Validate every value we intend to write BEFORE touching disk */
    for (int i = 0; i < K_NUM_ITEMS; i++) {
        if (cfg->dirty[i]) {
            const char *v = bios_config_get_value(cfg, i);
            if (!bios_value_is_safe(v)) {
                if (err_buf && err_sz) {
                    snprintf(err_buf, err_sz, "Refusing unsafe value for %s", k_bios_items[i].key);
                }
                return -EINVAL;
            }
        }
    }

    /* Open & flock parent directory to serialize concurrent saves cleanly (no lockfile clutter) */
    char *path_copy = strdup(conf_path);
    if (!path_copy) {
        set_err(err_buf, err_sz, "Out of memory", 0);
        return -ENOMEM;
    }
    char *dir = dirname(path_copy);
    char tmpl[512];
    int n = snprintf(tmpl, sizeof(tmpl), "%s/.win98-bios-conf.XXXXXX", dir);
    int dirfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    int dir_err = errno;
    free(path_copy);
    if (n < 0 || (size_t)n >= sizeof(tmpl)) {
        if (dirfd >= 0) close(dirfd);
        set_err(err_buf, err_sz, "Config path too long", 0);
        return -ENAMETOOLONG;
    }
    if (dirfd < 0) {
        set_err(err_buf, err_sz, "Cannot open config directory", dir_err);
        return -dir_err;
    }
    while (flock(dirfd, LOCK_EX) != 0) {
        if (errno == EINTR) continue;
        break; /* Non-fatal if filesystem lacks flock */
    }

    /* Security: lstat() target to refuse symlinks or non-regular files (directories/FIFOs) */
    struct stat orig_st;
    bool have_orig_st = false;
    if (lstat(conf_path, &orig_st) == 0) {
        if (S_ISLNK(orig_st.st_mode)) {
            close(dirfd);
            set_err(err_buf, err_sz, "Refusing symlink config target", 0);
            return -ELOOP;
        }
        if (!S_ISREG(orig_st.st_mode)) {
            close(dirfd);
            set_err(err_buf, err_sz, "Config target is not a regular file", 0);
            return -EINVAL;
        }
        have_orig_st = true;
    } else if (errno != ENOENT) {
        int e = errno;
        close(dirfd);
        set_err(err_buf, err_sz, "Cannot stat config target", e);
        return -e;
    }

    /* Pass 1: Read all existing lines losslessly via getline() (never splits long lines!) */
    line_vec_t raw_lines = { 0 };
    if (have_orig_st) {
        FILE *in = fopen(conf_path, "r");
        if (!in) {
            int e = errno;
            close(dirfd);
            set_err(err_buf, err_sz, "Cannot read config file", e);
            return -e;
        }
        char *line = NULL;
        size_t lcap = 0;
        ssize_t llen;
        while ((llen = getline(&line, &lcap, in)) != -1) {
            if (llen > BIOS_MAX_CONF_LINE) {
                free(line);
                fclose(in);
                line_vec_free(&raw_lines);
                close(dirfd);
                set_err(err_buf, err_sz, "Config line exceeds 64 KB safety limit", 0);
                return -E2BIG;
            }
            while (llen > 0 && (line[llen - 1] == '\n' || line[llen - 1] == '\r')) {
                line[--llen] = '\0';
            }
            if (line_vec_push(&raw_lines, line) != 0) {
                free(line);
                fclose(in);
                line_vec_free(&raw_lines);
                close(dirfd);
                set_err(err_buf, err_sz, "Out of memory", 0);
                return -ENOMEM;
            }
        }
        free(line);
        if (ferror(in)) {
            int e = errno ? errno : EIO;
            fclose(in);
            line_vec_free(&raw_lines);
            close(dirfd);
            set_err(err_buf, err_sz, "Read error on config file", e);
            return -e;
        }
        fclose(in);
    }

    /* Record the LAST occurrence of each managed key (matching bash `source` last-wins semantics!) */
    ssize_t last_occ[BIOS_MAX_ITEMS];
    for (int i = 0; i < BIOS_MAX_ITEMS; i++) last_occ[i] = -1;

    char key[BIOS_MAX_KEY_LEN];
    char val[BIOS_MAX_VAL_LEN];
    for (size_t li = 0; li < raw_lines.count; li++) {
        parse_rc_t pr = parse_conf_line(raw_lines.lines[li], key, sizeof(key), val, sizeof(val));
        if (pr != PARSE_NOT_ASSIGN) {
            int idx = bios_find_item_by_key(key);
            if (idx >= 0) last_occ[idx] = (ssize_t)li;
        }
    }

    /* Pass 2: Build output vector keeping comments/unmanaged lines & deduplicating to last occurrence */
    line_vec_t out = { 0 };
    bool written[BIOS_MAX_ITEMS];
    memset(written, 0, sizeof(written));

    if (!have_orig_st) {
        if (line_vec_push(&out, "# /etc/win98-appliance.conf - Saved by CIRNO-9 BIOS") != 0) {
            line_vec_free(&raw_lines);
            line_vec_free(&out);
            close(dirfd);
            set_err(err_buf, err_sz, "Out of memory", 0);
            return -ENOMEM;
        }
    } else {
        for (size_t li = 0; li < raw_lines.count; li++) {
            parse_rc_t pr = parse_conf_line(raw_lines.lines[li], key, sizeof(key), val, sizeof(val));
            if (pr != PARSE_NOT_ASSIGN) {
                int idx = bios_find_item_by_key(key);
                if (idx >= 0) {
                    if ((ssize_t)li != last_occ[idx]) {
                        /* Drop superseded earlier duplicate so bash last-wins value is preserved */
                        continue;
                    }
                    if (cfg->dirty[idx]) {
                        char repl[256];
                        snprintf(repl, sizeof(repl), "%s=\"%s\"",
                                 k_bios_items[idx].key, bios_config_get_value(cfg, idx));
                        if (line_vec_push(&out, repl) != 0) {
                            line_vec_free(&raw_lines);
                            line_vec_free(&out);
                            close(dirfd);
                            set_err(err_buf, err_sz, "Out of memory", 0);
                            return -ENOMEM;
                        }
                    } else {
                        if (line_vec_push(&out, raw_lines.lines[li]) != 0) {
                            line_vec_free(&raw_lines);
                            line_vec_free(&out);
                            close(dirfd);
                            set_err(err_buf, err_sz, "Out of memory", 0);
                            return -ENOMEM;
                        }
                    }
                    written[idx] = true;
                    continue;
                }
            }
            if (line_vec_push(&out, raw_lines.lines[li]) != 0) {
                line_vec_free(&raw_lines);
                line_vec_free(&out);
                close(dirfd);
                set_err(err_buf, err_sz, "Out of memory", 0);
                return -ENOMEM;
            }
        }
    }
    line_vec_free(&raw_lines);

    /* Append any newly modified schema keys that were not yet present in the file */
    bool added_header = false;
    for (int i = 0; i < K_NUM_ITEMS; i++) {
        if (cfg->dirty[i] && !written[i]) {
            if (!added_header && have_orig_st) {
                if (line_vec_push(&out, "") != 0 ||
                    line_vec_push(&out, "# CIRNO-9 BIOS Tunables") != 0) {
                    line_vec_free(&out);
                    close(dirfd);
                    set_err(err_buf, err_sz, "Out of memory", 0);
                    return -ENOMEM;
                }
                added_header = true;
            }
            char line[256];
            snprintf(line, sizeof(line), "%s=\"%s\"",
                     k_bios_items[i].key, bios_config_get_value(cfg, i));
            if (line_vec_push(&out, line) != 0) {
                line_vec_free(&out);
                close(dirfd);
                set_err(err_buf, err_sz, "Out of memory", 0);
                return -ENOMEM;
            }
            written[i] = true;
        }
    }

    int fd = mkstemp(tmpl);
    if (fd < 0) {
        int e = errno;
        line_vec_free(&out);
        close(dirfd);
        set_err(err_buf, err_sz, "Cannot write temp file", e);
        return -e;
    }

    /* Clamp permissions to max 0644 (never preserve group/world write or exec bits) */
    mode_t mode = have_orig_st ? (orig_st.st_mode & 0644) : 0644;
    if ((mode & 0600) != 0600) mode |= 0600;
    if (fchmod(fd, mode) != 0) {
        int e = errno;
        close(fd);
        unlink(tmpl);
        line_vec_free(&out);
        close(dirfd);
        set_err(err_buf, err_sz, "fchmod failed", e);
        return -e;
    }
    if (have_orig_st && geteuid() == 0) {
        if (fchown(fd, orig_st.st_uid, orig_st.st_gid) != 0) {
            /* Non-fatal on filesystems without chown */
        }
    }

    FILE *fp = fdopen(fd, "w");
    if (!fp) {
        int e = errno;
        close(fd);
        unlink(tmpl);
        line_vec_free(&out);
        close(dirfd);
        set_err(err_buf, err_sz, "fdopen failed", e);
        return -e;
    }

    bool write_ok = true;
    int saved_err = 0;
    for (size_t i = 0; i < out.count; i++) {
        if (fputs(out.lines[i], fp) == EOF || fputc('\n', fp) == EOF) {
            saved_err = errno ? errno : EIO;
            write_ok = false;
            break;
        }
    }
    if (write_ok && fflush(fp) != 0) {
        saved_err = errno ? errno : EIO;
        write_ok = false;
    }
    if (write_ok && fsync(fileno(fp)) != 0) {
        saved_err = errno ? errno : EIO;
        write_ok = false;
    }
    if (fclose(fp) != 0 && write_ok) {
        saved_err = errno ? errno : EIO;
        write_ok = false;
    }
    line_vec_free(&out);

    if (!write_ok) {
        unlink(tmpl);
        close(dirfd);
        set_err(err_buf, err_sz, "Write/fsync failed", saved_err);
        return -saved_err;
    }

    if (rename(tmpl, conf_path) != 0) {
        int e = errno;
        unlink(tmpl);
        close(dirfd);
        set_err(err_buf, err_sz, "Atomic rename failed", e);
        return -e;
    }

    (void)fsync(dirfd);
    close(dirfd);

    /* Clear dirty & sanitized flags on success */
    for (int i = 0; i < K_NUM_ITEMS; i++) {
        if (cfg->dirty[i]) {
            cfg->present[i]   = true;
            cfg->dirty[i]     = false;
            cfg->sanitized[i] = false;
        }
    }
    return 0;
}

int bios_config_write_staged(const bios_config_t *cfg, const char *staged_path,
                             char *err_buf, size_t err_sz) {
    if (!cfg || !staged_path || staged_path[0] == '\0') {
        set_err(err_buf, err_sz, "Invalid staged path", 0);
        return -EINVAL;
    }

    char *path_copy = strdup(staged_path);
    if (!path_copy) {
        set_err(err_buf, err_sz, "Out of memory", 0);
        return -ENOMEM;
    }
    char *dir = dirname(path_copy);
    char tmpl[512];
    int n = snprintf(tmpl, sizeof(tmpl), "%s/.bios-stage.XXXXXX", dir);
    free(path_copy);
    if (n < 0 || (size_t)n >= sizeof(tmpl)) {
        set_err(err_buf, err_sz, "Staged path too long", 0);
        return -ENAMETOOLONG;
    }

    int fd = mkstemp(tmpl);
    if (fd < 0) {
        int e = errno;
        set_err(err_buf, err_sz, "Stage create failed", e);
        return -e;
    }
    if (fchmod(fd, 0600) != 0) {
        int e = errno;
        close(fd);
        unlink(tmpl);
        set_err(err_buf, err_sz, "Stage chmod failed", e);
        return -e;
    }
    FILE *fp = fdopen(fd, "w");
    if (!fp) {
        int e = errno;
        close(fd);
        unlink(tmpl);
        set_err(err_buf, err_sz, "Stage fdopen failed", e);
        return -e;
    }

    bool ok = true;
    int saved_err = 0;
    for (int i = 0; i < K_NUM_ITEMS; i++) {
        if (!cfg->dirty[i]) continue;
        const char *v = bios_config_get_value(cfg, i);
        if (!bios_value_is_safe(v)) {
            saved_err = EINVAL;
            ok = false;
            break;
        }
        if (fprintf(fp, "%s=\"%s\"\n", k_bios_items[i].key, v) < 0) {
            saved_err = errno ? errno : EIO;
            ok = false;
            break;
        }
    }
    if (ok && fflush(fp) != 0) { saved_err = errno ? errno : EIO; ok = false; }
    if (ok && fsync(fileno(fp)) != 0) { saved_err = errno ? errno : EIO; ok = false; }
    if (fclose(fp) != 0 && ok) { saved_err = errno ? errno : EIO; ok = false; }

    if (!ok) {
        unlink(tmpl);
        set_err(err_buf, err_sz, "Stage write failed", saved_err);
        return -saved_err;
    }
    if (rename(tmpl, staged_path) != 0) {
        int e = errno;
        unlink(tmpl);
        set_err(err_buf, err_sz, "Stage rename failed", e);
        return -e;
    }
    return 0;
}

int bios_config_apply_staged(const char *staged_path, const char *target_conf_path,
                             bios_apply_result_t *res) {
    if (res) memset(res, 0, sizeof(*res));
    if (!staged_path || !target_conf_path || !staged_path[0] || !target_conf_path[0]) {
        if (res) snprintf(res->error_msg, sizeof(res->error_msg), "Invalid paths");
        return -EINVAL;
    }

    /* Security: open parent dir with O_DIRECTORY|O_NOFOLLOW, then openat() final component
     * with O_NOFOLLOW|O_NONBLOCK so neither symlinks nor FIFOs can redirect or hang root! */
    char *p1 = strdup(staged_path);
    char *p2 = strdup(staged_path);
    if (!p1 || !p2) {
        free(p1); free(p2);
        if (res) snprintf(res->error_msg, sizeof(res->error_msg), "Out of memory");
        return -ENOMEM;
    }
    char *dir  = dirname(p1);
    char *base = basename(p2);
    int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int d_err = errno;
    if (dfd < 0) {
        free(p1); free(p2);
        if (res) snprintf(res->error_msg, sizeof(res->error_msg),
                          "Cannot open staged dir: %s", strerror(d_err));
        return -d_err;
    }
    int fd = openat(dfd, base, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    int f_err = errno;
    struct stat dir_st;
    bool have_dir_st = (fstat(dfd, &dir_st) == 0);
    close(dfd);
    free(p1);
    free(p2);

    if (fd < 0) {
        if (res) snprintf(res->error_msg, sizeof(res->error_msg),
                          "Cannot open staged file: %s", strerror(f_err));
        return -f_err;
    }

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        if (res) snprintf(res->error_msg, sizeof(res->error_msg),
                          "Staged file must be a regular file");
        return -EINVAL;
    }
    if ((st.st_mode & 0022) != 0 || st.st_nlink != 1) {
        close(fd);
        if (res) snprintf(res->error_msg, sizeof(res->error_msg),
                          "Staged file must not be group/world-writable or hardlinked");
        return -EPERM;
    }
    if (geteuid() == 0) {
        const char *sudo_uid_s = getenv("SUDO_UID");
        bool uid_ok = (st.st_uid == 0);
        if (!uid_ok && sudo_uid_s && sudo_uid_s[0]) {
            char *ep = NULL;
            unsigned long suid = strtoul(sudo_uid_s, &ep, 10);
            if (ep && *ep == '\0' && (uid_t)suid == st.st_uid) uid_ok = true;
        }
        if (!uid_ok && have_dir_st && dir_st.st_uid != 0 && st.st_uid == dir_st.st_uid) {
            uid_ok = true;
        }
        if (!uid_ok) {
            close(fd);
            if (res) snprintf(res->error_msg, sizeof(res->error_msg),
                              "Unexpected owner uid=%lu on staged file", (unsigned long)st.st_uid);
            return -EPERM;
        }
    }

    /* Bounded read (prevents TOCTOU grow-after-fstat DoS) + reject embedded NUL bytes */
    char raw[BIOS_MAX_STAGED_SZ + 2];
    size_t total = 0;
    for (;;) {
        ssize_t r = read(fd, raw + total, sizeof(raw) - 1 - total);
        if (r < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            close(fd);
            if (res) snprintf(res->error_msg, sizeof(res->error_msg),
                              "Read staged file failed: %s", strerror(e));
            return -e;
        }
        if (r == 0) break;
        total += (size_t)r;
        if (total > BIOS_MAX_STAGED_SZ) {
            close(fd);
            if (res) snprintf(res->error_msg, sizeof(res->error_msg),
                              "Staged file exceeds 16 KB limit");
            return -EINVAL;
        }
    }
    close(fd);
    raw[total] = '\0';

    if (memchr(raw, '\0', total) != NULL) {
        if (res) snprintf(res->error_msg, sizeof(res->error_msg),
                          "Staged file contains illegal NUL byte");
        return -EINVAL;
    }

    bios_config_t cfg;
    int rc = bios_config_load(&cfg, target_conf_path);
    if (rc != 0) {
        if (res) snprintf(res->error_msg, sizeof(res->error_msg),
                          "Cannot load target config: %s", strerror(-rc));
        return rc;
    }

    char key[BIOS_MAX_KEY_LEN];
    char val[BIOS_MAX_VAL_LEN];
    int applied = 0, rejected = 0;

    char *cursor = raw;
    char *end    = raw + total;
    while (cursor < end) {
        char *nl = memchr(cursor, '\n', (size_t)(end - cursor));
        char *line = cursor;
        if (nl) {
            *nl = '\0';
            cursor = nl + 1;
        } else {
            cursor = end;
        }
        const char *trim = line;
        while (*trim == ' ' || *trim == '\t') trim++;
        if (*trim == '\0' || *trim == '\r' || *trim == '#') continue;

        if (parse_conf_line(line, key, sizeof(key), val, sizeof(val)) != PARSE_OK) {
            rejected++;
            continue;
        }
        int idx = bios_find_item_by_key(key);
        if (idx < 0) {
            rejected++;
            continue;
        }
        const bios_item_spec_t *it = &k_bios_items[idx];
        int oi = bios_find_opt_by_value(it, val);
        if (oi < 0) {
            rejected++;
            continue;
        }
        cfg.val_idx[idx]   = oi;
        cfg.custom[idx]    = false;
        cfg.sanitized[idx] = false;
        cfg.custom_raw[idx][0] = '\0';
        cfg.dirty[idx]     = true;
        applied++;
    }

    if (res) {
        res->applied_count  = applied;
        res->rejected_count = rejected;
    }
    if (rejected > 0) {
        if (res) snprintf(res->error_msg, sizeof(res->error_msg),
                          "Rejected %d invalid/unwhitelisted entry(s)", rejected);
        return -EINVAL;
    }
    if (applied == 0) return 0;

    char err[160] = { 0 };
    rc = bios_config_save_atomic(&cfg, target_conf_path, err, sizeof(err));
    if (rc != 0 && res) {
        snprintf(res->error_msg, sizeof(res->error_msg), "%s", err);
    }
    return rc;
}
