/*
 * virtio_snd.h - VirtIO 1.2 Sound Device Protocol & viosnd9 PM API Definitions
 */
#ifndef VIOSND9_VIRTIO_SND_H
#define VIOSND9_VIRTIO_SND_H

#ifndef VIOGPU_VIRTIO_MODERN_H
typedef unsigned char      u8;
typedef unsigned short     u16;
typedef unsigned long      u32;
typedef signed long        s32;
#endif
typedef signed short       s16;

#ifndef VIRTIO_PCI_VENDOR_ID
#define VIRTIO_PCI_VENDOR_ID        0x1AF4u
#endif
#define VIRTIO_PCI_DEV_SND_MODERN   0x1059u  /* 0x1040 + 25 (virtio-sound-pci) */

/* Virtqueue indices */
#define VIRTIO_SND_VQ_CONTROL       0u
#define VIRTIO_SND_VQ_EVENT         1u
#define VIRTIO_SND_VQ_TX            2u
#define VIRTIO_SND_VQ_RX            3u

/* Control request codes */
#define VIRTIO_SND_R_PCM_INFO       0x0100u
#define VIRTIO_SND_R_PCM_SET_PARAMS 0x0101u
#define VIRTIO_SND_R_PCM_PREPARE    0x0102u
#define VIRTIO_SND_R_PCM_RELEASE    0x0103u
#define VIRTIO_SND_R_PCM_START      0x0104u
#define VIRTIO_SND_R_PCM_STOP       0x0105u

/* Status codes */
#define VIRTIO_SND_S_OK             0x8000u
#define VIRTIO_SND_S_BAD_MSG        0x8001u
#define VIRTIO_SND_S_NOT_SUPP       0x8002u
#define VIRTIO_SND_S_IO_ERR         0x8003u

/* Stream directions */
#define VIRTIO_SND_D_OUTPUT         0u
#define VIRTIO_SND_D_INPUT          1u

/* PCM sample formats */
#define VIRTIO_SND_PCM_FMT_S8       3u
#define VIRTIO_SND_PCM_FMT_U8       4u
#define VIRTIO_SND_PCM_FMT_S16      5u

/* PCM sample rates */
#define VIRTIO_SND_PCM_RATE_8000    1u
#define VIRTIO_SND_PCM_RATE_11025   2u
#define VIRTIO_SND_PCM_RATE_16000   3u
#define VIRTIO_SND_PCM_RATE_22050   4u
#define VIRTIO_SND_PCM_RATE_32000   5u
#define VIRTIO_SND_PCM_RATE_44100   6u
#define VIRTIO_SND_PCM_RATE_48000   7u

#pragma pack(push, 1)

typedef struct virtio_snd_config {
    u32 jacks;
    u32 streams;
    u32 chmaps;
} virtio_snd_config_t;

typedef struct virtio_snd_hdr {
    u32 code;
} virtio_snd_hdr_t;

typedef struct virtio_snd_query_info {
    virtio_snd_hdr_t hdr;
    u32 start_id;
    u32 count;
    u32 size;
} virtio_snd_query_info_t;

typedef struct virtio_snd_info {
    u32 hda_fn_nid;
} virtio_snd_info_t;

typedef struct virtio_snd_pcm_info {
    virtio_snd_info_t hdr;
    u32 features;
    u32 formats_lo;
    u32 formats_hi;
    u32 rates_lo;
    u32 rates_hi;
    u8  direction;
    u8  channels_min;
    u8  channels_max;
    u8  padding[5];
} virtio_snd_pcm_info_t;

typedef struct virtio_snd_pcm_hdr {
    virtio_snd_hdr_t hdr;
    u32 stream_id;
} virtio_snd_pcm_hdr_t;

typedef struct virtio_snd_pcm_set_params {
    virtio_snd_pcm_hdr_t hdr;
    u32 buffer_bytes;
    u32 period_bytes;
    u32 features;
    u8  channels;
    u8  format;
    u8  rate;
    u8  padding;
} virtio_snd_pcm_set_params_t;

typedef struct virtio_snd_pcm_xfer {
    u32 stream_id;
} virtio_snd_pcm_xfer_t;

typedef struct virtio_snd_pcm_status {
    u32 status;
    u32 latency_bytes;
} virtio_snd_pcm_status_t;

#pragma pack(pop)

/* ============================================================================
 * Win98SE viosnd9.vxd <-> viosnd9.drv Protected-Mode API (INT 2Fh AX=1684h)
 * ============================================================================ */
#define VIOSND9_DEV_ID          0x5356u  /* 'VS' */
#define VIOSND9_MAX_CLIENTS     4u
#define VIOSND9_IN_OWNER_SLOT   0xFEu    /* Owner tag for PAGEMAPGLOBAL WaveIn capture locks */

/* Function codes passed in AX to PM API entry */
#define VIOSND_API_GET_INFO     0x0001u  /* Out: AX=1 if ready, BX=max_clients, CX=rate */
#define VIOSND_API_OPEN         0x0002u  /* In: BX=rate, CX=channels, DX=bits; Out: AX=0 ok, BX=slot */
#define VIOSND_API_CLOSE        0x0003u  /* In: BX=slot; Out: AX=0 */
#define VIOSND_API_WRITE        0x0004u  /* In: BX=slot, CX=src_hi, DX=src_lo, SI=len; Out: AX=bytes_accepted */
#define VIOSND_API_PUMP         0x0005u  /* In: BX=slot; Out: DX:AX=bytes_played */
#define VIOSND_API_RESET        0x0006u  /* In: BX=slot; Out: DX:AX=bytes_played */
#define VIOSND_API_PAUSE        0x0007u  /* In: BX=slot, CX=paused(1/0); Out: AX=0 */
#define VIOSND_API_SET_VOLUME       0x0008u  /* In: BX=slot, CX=vol_left, DX=vol_right; Out: AX=0 */
#define VIOSND_API_GET_VOLUME       0x0009u  /* In: BX=slot; Out: CX=vol_left, DX=vol_right */
#define VIOSND_API_GET_SINK_COUNT   0x000Au  /* Out: AX=count(1..8), BX=default_idx, CX=shm_active */
#define VIOSND_API_GET_SINK_NAME    0x000Bu  /* In: BX=idx|(is_long<<8), CX:DX=lin_dst, SI=maxlen; Out: AX=len */
#define VIOSND_API_MIX_GET          0x000Cu  /* In: BX=sink|(ctrl<<8); Out: CX=val_l/mute, DX=val_r */
#define VIOSND_API_MIX_SET          0x000Du  /* In: BX=sink|(ctrl<<8), CX=val_l/mute, DX=val_r; Out: AX=0 */
#define VIOSND_API_SET_DEFAULT_SINK 0x000Eu  /* In: BX=sink_idx; Out: AX=0 */
#define VIOSND_API_POLL_HOST_SEQ    0x000Fu  /* Out: DX:AX=host_seq */
#define VIOSND_API_LOCK_BUF         0x0010u  /* In: BX=slot, CX:DX=user_lin, SI=npages; Out: DX:AX=global_lin */
#define VIOSND_API_DEFER_UNLOCK     0x0011u  /* In: BX=slot, CX:DX=global_lin, SI=npages; Out: AX=0 (IRQ-safe) */
#define VIOSND_API_WRITE_SYNC       0x0012u  /* In: BX=slot, CX:DX=user_lin, SI=len; Out: AX=bytes_accepted (task-time) */
#define VIOSND_API_IN_CAPS          0x0013u  /* Out: AX=1 if RX capture stream available, 0 otherwise */
#define VIOSND_API_IN_OPEN          0x0014u  /* In: BX=rate, CX=channels, DX=bits; Out: AX=0 ok */
#define VIOSND_API_IN_CLOSE         0x0015u  /* Out: AX=0 */
#define VIOSND_API_IN_START         0x0016u  /* Out: AX=0 */
#define VIOSND_API_IN_STOP          0x0017u  /* Out: AX=0 */
#define VIOSND_API_IN_READ          0x0018u  /* In: CX:DX=global_dst_lin, SI=max_bytes; Out: AX=bytes_written */
#define VIOSND_API_IN_GETPOS        0x0019u  /* Out: DX:AX=bytes_recorded */
#define VIOSND_API_IN_RESET         0x001Au  /* Out: AX=0 */

#endif /* VIOSND9_VIRTIO_SND_H */
