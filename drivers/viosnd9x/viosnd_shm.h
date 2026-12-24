/*
 * viosnd_shm.h - Shared IVSHMEM Host Audio Control Page (Win98SE viosnd9 <-> Host PipeWire)
 *
 * Lives at dedicated 4 KB offset 0x00F01000 inside the existing 16 MB IVSHMEM BAR2
 * (PCI 1AF4:1110, past the 3 x 5 MB portal video slots which end at 0x00F01000).
 *
 * Populated by host win98-audio-sync BEFORE QEMU boots so viosnd9.vxd + viosnd9.drv
 * expose every real host audio output device with its real hardware name and live
 * bidirectional PipeWire volume, L/R balance, mute, and default-sink switching from T=0!
 */
#ifndef VIOSND9_SHM_H
#define VIOSND9_SHM_H

#define VIOSND_SHM_OFFSET      0x00F01000UL
#define VIOSND_SHM_MAGIC       0x534E4439UL  /* 'SND9' */
#define VIOSND_SHM_VERSION     1u
#define VIOSND_MAX_HOST_SINKS  8u
#define VIOSND_CMD_RING_SIZE   8u

#define VIOSND_SINK_F_DEFAULT  0x0001u
#define VIOSND_SINK_F_MUTED    0x0002u
#define VIOSND_SINK_F_ACTIVE   0x0004u

/* Guest -> Host commands (cmds[] lock-free SPSC ring) */
#define VIOSND_CMD_NONE        0u
#define VIOSND_CMD_SET_MASTER  1u  /* sink_idx, vol_l, vol_r, mute -> PipeWire sink vol/balance/mute */
#define VIOSND_CMD_SET_DEFAULT 2u  /* sink_idx -> wpctl set-default <pw_id> */
#define VIOSND_CMD_SET_APPS    3u  /* vol_l, vol_r, mute -> Linux portal app playback streams */

/* Mixer Control IDs exposed per device in Win98 mxdMessage */
#define VIOSND_CTRL_MASTER_VOL   0u
#define VIOSND_CTRL_MASTER_MUTE  1u
#define VIOSND_CTRL_WAVE_VOL     2u
#define VIOSND_CTRL_WAVE_MUTE    3u
#define VIOSND_CTRL_APPS_VOL     4u
#define VIOSND_CTRL_APPS_MUTE    5u
#define VIOSND_CTRL_COUNT        6u

#pragma pack(push, 1)

typedef struct viosnd_cmd_slot {
    u32 cmd;            /* VIOSND_CMD_* */
    u32 sink_idx;       /* 0..sink_count-1 */
    u16 vol_l;          /* 0..65535 */
    u16 vol_r;          /* 0..65535 */
    u16 mute;           /* 0 or 1 */
    u16 pad;
} viosnd_cmd_slot_t;    /* 16 bytes */

typedef struct viosnd_host_sink {
    u32  pw_id;         /* Host PipeWire node ID */
    u16  flags;         /* VIOSND_SINK_F_* */
    u16  vol_l;         /* 0..65535 linear perceptual volume */
    u16  vol_r;         /* 0..65535 linear perceptual volume */
    u16  reserved;
    char name[32];      /* Real hardware name <=31 chars + NUL (Win98 szPname) */
    char long_name[64]; /* Full host description <=63 chars + NUL */
} viosnd_host_sink_t;   /* 108 bytes */

typedef struct viosnd_shm_page {
    volatile u32 magic;           /* +0x000: VIOSND_SHM_MAGIC ('SND9') */
    volatile u32 version;         /* +0x004: VIOSND_SHM_VERSION (1) */
    volatile u32 host_seq;        /* +0x008: bumped by host on PipeWire updates */
    volatile u32 sink_count;      /* +0x00C: 1..VIOSND_MAX_HOST_SINKS */
    volatile u32 default_sink;    /* +0x010: index of host @DEFAULT_AUDIO_SINK@ */

    volatile u16 apps_vol_l;      /* +0x014: Linux portal apps volume L (0..65535) */
    volatile u16 apps_vol_r;      /* +0x016: Linux portal apps volume R (0..65535) */
    volatile u16 apps_mute;       /* +0x018: Linux portal apps mute (0/1) */
    volatile u16 apps_count;      /* +0x01A: active non-QEMU playback streams */

    volatile u32 cmd_write_idx;   /* +0x01C: guest monotonic producer index */
    volatile u32 cmd_read_idx;    /* +0x020: host monotonic consumer index */

    u32 reserved[8];              /* +0x024..0x043 */

    viosnd_cmd_slot_t  cmds[VIOSND_CMD_RING_SIZE];   /* +0x044..0x0C3 (128 bytes) */
    viosnd_host_sink_t sinks[VIOSND_MAX_HOST_SINKS]; /* +0x0C4..0x423 (864 bytes) */
} viosnd_shm_page_t;              /* 1060 bytes total */

#pragma pack(pop)

#endif /* VIOSND9_SHM_H */
