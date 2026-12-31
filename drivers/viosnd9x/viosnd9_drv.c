/*
 * viosnd9_drv.c - 16-bit Windows 98 SE Native VirtIO-Sound WaveOut Driver (viosnd9.drv)
 *
 * Registered in SYSTEM.INI [drivers] as: wave=viosnd9.drv
 * Supports MMSYSTEM waveOut + DirectSound / DirectSound8 (via DSOUND.DLL WaveOut path).
 * All code & data live in PRELOAD FIXED segments for interrupt-safe timeSetEvent callbacks.
 */

#include "virtio_snd.h"
#include "viosnd_shm.h"

typedef unsigned char  BYTE;
typedef unsigned short WORD;
typedef unsigned short UINT;
typedef unsigned long  DWORD;
typedef signed long    LONG;
typedef int            BOOL;

#define FAR            __far
#define PASCAL         __pascal
#define LOADDS         __loadds

typedef void FAR *LPVOID;
typedef BYTE FAR *LPBYTE;
typedef char FAR *LPSTR;
typedef DWORD FAR *LPDWORD;

/* Win16 Imports (resolved via viosnd9_drv.lnk) */
extern DWORD FAR PASCAL GETSELECTORBASE(WORD sel);
extern LONG  FAR PASCAL DEFDRIVERPROC(DWORD dwDriverID, UINT hDriver, UINT wMsg, LONG lParam1, LONG lParam2);
extern BOOL  FAR PASCAL DRIVERCALLBACK(DWORD dwCallback, UINT uFlags, UINT hDevice, UINT uMsg,
                                       DWORD dwUser, DWORD dwParam1, DWORD dwParam2);
extern UINT  FAR PASCAL TIMESETEVENT(UINT uDelay, UINT uResolution, LPVOID lpTimeProc, DWORD dwUser, UINT uFlags);
extern UINT  FAR PASCAL TIMEKILLEVENT(UINT uTimerID);
extern UINT  FAR PASCAL TIMEBEGINPERIOD(UINT uPeriod);
extern UINT  FAR PASCAL TIMEENDPERIOD(UINT uPeriod);

/* 16-bit ASM thunks in drv_thunks.asm */
extern void  __cdecl dbg16_outb(BYTE ch);
extern DWORD __cdecl vxd_get_pm_api(WORD dev_id);
extern DWORD __cdecl viosnd_pm_call(DWORD api, WORD fn, WORD bx_v, WORD cx_v, WORD dx_v, WORD si_v);
extern DWORD __cdecl viosnd_pm_call_cx_dx(DWORD api, WORD fn, WORD bx_v);
extern WORD  __cdecl drv_try_lock(volatile BYTE *flag);

/* Win16 Multimedia Constants */
#define DRV_LOAD                0x0001u
#define DRV_ENABLE              0x0002u
#define DRV_OPEN                0x0003u
#define DRV_CLOSE               0x0004u
#define DRV_DISABLE             0x0005u
#define DRV_FREE                0x0006u
#define DRV_CONFIGURE           0x0007u
#define DRV_QUERYCONFIGURE      0x0008u
#define DRV_INSTALL             0x0009u
#define DRV_REMOVE              0x000Au

#define MMSYSERR_NOERROR        0u
#define MMSYSERR_ERROR          1u
#define MMSYSERR_BADDEVICEID    2u
#define MMSYSERR_ALLOCATED      4u
#define MMSYSERR_INVALHANDLE    5u
#define MMSYSERR_NOMEM          7u
#define MMSYSERR_NOTSUPPORTED   8u
#define MMSYSERR_INVALPARAM     11u
#define WAVERR_BADFORMAT        32u
#define WAVERR_STILLPLAYING     33u
#define WAVERR_UNPREPARED       34u

#define WODM_GETNUMDEVS         3u
#define WODM_GETDEVCAPS         4u
#define WODM_OPEN               5u
#define WODM_CLOSE              6u
#define WODM_PREPARE            7u
#define WODM_UNPREPARE          8u
#define WODM_WRITE              9u
#define WODM_PAUSE              10u
#define WODM_RESTART            11u
#define WODM_RESET              12u
#define WODM_GETPOS             13u
#define WODM_GETVOLUME          16u
#define WODM_SETVOLUME          17u
#define WODM_INIT               100u

#define WOM_OPEN                0x03BBu
#define WOM_CLOSE               0x03BCu
#define WOM_DONE                0x03BDu

#define WIDM_GETNUMDEVS         50u
#define WIDM_GETDEVCAPS         51u
#define WIDM_OPEN               52u
#define WIDM_CLOSE              53u
#define WIDM_PREPARE            54u
#define WIDM_UNPREPARE          55u
#define WIDM_ADDBUFFER          56u
#define WIDM_START              57u
#define WIDM_STOP               58u
#define WIDM_RESET              59u
#define WIDM_GETPOS             60u
#define WIDM_INIT               100u

#define WIM_OPEN                0x03BEu
#define WIM_CLOSE               0x03BFu
#define WIM_DATA                0x03C0u

#define WAVE_FORMAT_PCM         1u
#define WAVE_FORMAT_QUERY       0x0001u
#define CALLBACK_TYPEMASK       0x00070000UL

#define WHDR_DONE               0x0001UL
#define WHDR_PREPARED           0x0002UL
#define WHDR_BEGINLOOP          0x0004UL
#define WHDR_ENDLOOP            0x0008UL
#define WHDR_INQUEUE            0x0010UL

#define TIME_MS                 0x0001u
#define TIME_SAMPLES            0x0002u
#define TIME_BYTES              0x0004u
#define TIME_PERIODIC           0x0001u

#define WAVECAPS_VOLUME         0x0004UL
#define WAVECAPS_LRVOLUME       0x0008UL
#define ALL_PCM_FORMATS         0x0FFFUL

/* Win16 Mixer API Constants (verified against Wine mmsystem16.h & mmddk.h) */
#define MXDM_INIT               100u
#define MXDM_GETNUMDEVS         1u
#define MXDM_GETDEVCAPS         2u
#define MXDM_OPEN               3u
#define MXDM_CLOSE              4u
#define MXDM_GETLINEINFO        5u
#define MXDM_GETLINECONTROLS    6u
#define MXDM_GETCONTROLDETAILS  7u
#define MXDM_SETCONTROLDETAILS  8u

#define MM_MIXM_LINE_CHANGE     0x03D0u
#define MM_MIXM_CONTROL_CHANGE  0x03D1u

#define MIXERR_INVALLINE        1024u
#define MIXERR_INVALCONTROL     1025u
#define MIXERR_INVALVALUE       1026u

#define MIXERLINE_LINEF_ACTIVE               0x00000001UL
#define MIXERLINE_LINEF_SOURCE               0x80000000UL
#define MIXERLINE_COMPONENTTYPE_DST_SPEAKERS 0x00000004UL
#define MIXERLINE_COMPONENTTYPE_SRC_LINE     0x00001002UL
#define MIXERLINE_COMPONENTTYPE_SRC_WAVEOUT  0x00001008UL
#define MIXERLINE_TARGETTYPE_UNDEFINED       0UL
#define MIXERLINE_TARGETTYPE_WAVEOUT         1UL

#define MIXER_GETLINEINFOF_DESTINATION       0UL
#define MIXER_GETLINEINFOF_SOURCE            1UL
#define MIXER_GETLINEINFOF_LINEID            2UL
#define MIXER_GETLINEINFOF_COMPONENTTYPE     3UL
#define MIXER_GETLINEINFOF_TARGETTYPE        4UL
#define MIXER_GETLINEINFOF_QUERYMASK         0x0FUL

#define MIXERCONTROL_CONTROLF_UNIFORM        0x00000001UL
#define MIXERCONTROL_CONTROLTYPE_MUTE        0x20010002UL
#define MIXERCONTROL_CONTROLTYPE_VOLUME      0x50030001UL

#define MIXER_GETLINECONTROLSF_ALL           0UL
#define MIXER_GETLINECONTROLSF_ONEBYID       1UL
#define MIXER_GETLINECONTROLSF_ONEBYTYPE     2UL
#define MIXER_GETLINECONTROLSF_QUERYMASK     0x0FUL

#define MIXER_GETCONTROLDETAILSF_VALUE       0UL
#define MIXER_GETCONTROLDETAILSF_QUERYMASK   0x0FUL

#define LINE_ID_DST_SPEAKERS                 0xFFFF0000UL
#define LINE_ID_SRC_WAVE                     0x00000000UL
#define LINE_ID_SRC_APPS                     0x00010000UL
#define MAX_MIX_CLIENTS                      8u

#pragma pack(push, 1)

typedef struct {
    WORD  wMid;
    WORD  wPid;
    WORD  vDriverVersion;
    char  szPname[32];
    DWORD dwFormats;
    WORD  wChannels;
    DWORD dwSupport;
} WAVEOUTCAPS16;

typedef struct {
    WORD  wMid;
    WORD  wPid;
    WORD  vDriverVersion;
    char  szPname[32];
    DWORD dwFormats;
    WORD  wChannels;
} WAVEINCAPS16;

typedef struct {
    WORD  wFormatTag;
    WORD  nChannels;
    DWORD nSamplesPerSec;
    DWORD nAvgBytesPerSec;
    WORD  nBlockAlign;
    WORD  wBitsPerSample;
} PCMWAVEFORMAT16;

typedef struct {
    UINT hWave;
    PCMWAVEFORMAT16 FAR *lpFormat;
    DWORD dwCallback;
    DWORD dwInstance;
} WAVEOPENDESC16;

typedef struct wavehdr16_tag {
    LPSTR lpData;
    DWORD dwBufferLength;
    DWORD dwBytesRecorded;
    DWORD dwUser;
    DWORD dwFlags;
    DWORD dwLoops;
    struct wavehdr16_tag FAR *lpNext;
    DWORD reserved;
} WAVEHDR16;

typedef struct {
    UINT wType;
    union {
        DWORD ms;
        DWORD sample;
        DWORD cb;
    } u;
} MMTIME16;

typedef struct {
    WORD  wMid;
    WORD  wPid;
    WORD  vDriverVersion;
    char  szPname[32];
    DWORD fdwSupport;
    DWORD cDestinations;
} MIXERCAPS16;

typedef struct {
    UINT   hmx;
    LPVOID pReserved0;
    DWORD  dwCallback;
    DWORD  dwInstance;
} MIXEROPENDESC16;

typedef struct {
    DWORD cbStruct;
    DWORD dwDestination;
    DWORD dwSource;
    DWORD dwLineID;
    DWORD fdwLine;
    DWORD dwUser;
    DWORD dwComponentType;
    DWORD cChannels;
    DWORD cConnections;
    DWORD cControls;
    char  szShortName[16];
    char  szName[64];
    struct {
        DWORD dwType;
        DWORD dwDeviceID;
        WORD  wMid;
        WORD  wPid;
        WORD  vDriverVersion;
        char  szPname[32];
    } Target;
} MIXERLINE16;

typedef struct {
    DWORD cbStruct;
    DWORD dwControlID;
    DWORD dwControlType;
    DWORD fdwControl;
    DWORD cMultipleItems;
    char  szShortName[16];
    char  szName[64];
    DWORD Bounds[6];
    DWORD Metrics[6];
} MIXERCONTROL16;

typedef struct {
    DWORD cbStruct;
    DWORD dwLineID;
    DWORD dwCtrlOrType;
    DWORD cControls;
    DWORD cbmxctrl;
    MIXERCONTROL16 FAR *pamxctrl;
} MIXERLINECONTROLS16;

typedef struct {
    DWORD  cbStruct;
    DWORD  dwControlID;
    DWORD  cChannels;
    DWORD  cMultipleItems;
    DWORD  cbDetails;
    LPVOID paDetails;
} MIXERCONTROLDETAILS16;

typedef struct {
    DWORD dwValue;
} MIXERCONTROLDETAILS_UNSIGNED16;

#pragma pack(pop)

#define MAX_PENDING_HDRS 64u

typedef struct {
    WAVEHDR16 FAR *lpHdr;
    DWORD lin_base;     /* PAGEMAPGLOBAL system-arena linear addr when is_global=1 */
    DWORD pushed;       /* bytes pushed (or current byte offset inside buffer when is_loop=1) */
    DWORD total;        /* lpHdr->dwBufferLength */
    DWORD end_byte;     /* stream byte offset when this hdr finishes playing */
    DWORD loops_rem;    /* remaining loop iterations (0xFFFFFFFF = infinite circular buffer) */
    WORD  lock_pages;   /* page count passed to _LinPageLock(..., PAGEMAPGLOBAL) */
    BYTE  is_loop;      /* 1 while WHDR_BEGINLOOP|WHDR_ENDLOOP active */
    BYTE  end_valid;    /* 1 once all bytes pushed and end_byte is armed */
    BYTE  is_global;    /* 1 if lin_base is locked/aliased via PAGEMAPGLOBAL */
    BYTE  pad0;
} pending_hdr_t;

typedef struct {
    BYTE  in_use;
    BYTE  vxd_slot;
    BYTE  resetting;
    BYTE  pad_c0;
    UINT  hWave;
    DWORD dwCallback;
    DWORD dwInstance;
    DWORD dwOpenFlags;
    WORD  sample_rate;
    WORD  frame_bytes;
    DWORD bytes_pushed; /* cumulative bytes pushed into viosnd9.vxd */
    WORD  q_head;
    WORD  q_tail;
    WORD  q_count;
    pending_hdr_t q[MAX_PENDING_HDRS];
} drv_client_t;

typedef struct {
    WAVEHDR16 FAR *lpHdr;
    DWORD lin_base;     /* PAGEMAPGLOBAL system-arena linear addr */
    DWORD filled;       /* bytes recorded into this buffer so far */
    DWORD total;        /* lpHdr->dwBufferLength */
    WORD  lock_pages;   /* page count passed to VIOSND_API_LOCK_BUF */
    BYTE  is_global;
    BYTE  pad0;
} pending_in_hdr_t;

typedef struct {
    BYTE  in_use;
    BYTE  running;
    UINT  hWave;
    DWORD dwCallback;
    DWORD dwInstance;
    DWORD dwOpenFlags;
    WORD  sample_rate;
    WORD  frame_bytes;
    WORD  q_head;
    WORD  q_tail;
    WORD  q_count;
    pending_in_hdr_t q[MAX_PENDING_HDRS];
} wavein_client_t;

typedef struct {
    BYTE  in_use;
    BYTE  dev_id;
    UINT  hmx;
    DWORD dwCallback;
    DWORD dwInstance;
    DWORD dwOpenFlags;
} mix_client_t;

static DWORD g_vxd_api = 0;
static BYTE  g_vxd_ready = 0;
static UINT  g_timer_id = 0;
static UINT  g_mix_timer_id = 0;
static WORD  g_open_count = 0;
static WORD  g_in_open = 0;
static WORD  g_mix_open_count = 0;
static DWORD g_last_host_seq = 0;
static volatile BYTE g_out_lock = 0;
static volatile BYTE g_in_lock = 0;
static volatile BYTE g_in_mix_timer = 0;
static drv_client_t g_clients[VIOSND9_MAX_CLIENTS];
static wavein_client_t g_in_cl;
static mix_client_t g_mix_clients[MAX_MIX_CLIENTS];

static void dbg_str(const char *s) {
    while (*s) dbg16_outb((BYTE)*s++);
}

static void notify_raw(DWORD cb, DWORD flags, UINT hWave, UINT msg, DWORD inst, DWORD p1) {
    if (cb && (flags & CALLBACK_TYPEMASK)) {
        DRIVERCALLBACK(cb, (UINT)((flags & CALLBACK_TYPEMASK) >> 16),
                       hWave, msg, inst, p1, 0UL);
    }
}

static void notify_client(drv_client_t *cl, UINT msg, DWORD p1) {
    notify_raw(cl->dwCallback, cl->dwOpenFlags, cl->hWave, msg, cl->dwInstance, p1);
}

static void notify_in_client(wavein_client_t *cl, UINT msg, DWORD p1) {
    notify_raw(cl->dwCallback, cl->dwOpenFlags, cl->hWave, msg, cl->dwInstance, p1);
}

static void init_vxd_link(void) {
    DWORD res;
    if (g_vxd_api) return;
    g_vxd_api = vxd_get_pm_api(VIOSND9_DEV_ID);
    if (g_vxd_api) {
        res = viosnd_pm_call(g_vxd_api, VIOSND_API_GET_INFO, 0, 0, 0, 0);
        if ((WORD)(res & 0xFFFFu) == 1u) {
            g_vxd_ready = 1;
            dbg_str("[viosnd9.drv] Linked to VIOSND9.VXD (VirtIO-Sound 1.0 ready!)\r\n");
        }
    }
}

static DWORD u32_div(DWORD num, DWORD den) {
    DWORD q = 0, r = 0;
    int i;
    if (den == 0) return 0;
    for (i = 31; i >= 0; i--) {
        r = (r << 1) | ((num >> i) & 1UL);
        if (r >= den) { r -= den; q |= (1UL << i); }
    }
    return q;
}

static DWORD u32_mul(DWORD a, DWORD b) {
    DWORD res = 0;
    while (b) {
        if (b & 1UL) res += a;
        a <<= 1;
        b >>= 1;
    }
    return res;
}

/* Push pending WAVEHDR PCM data into viosnd9.vxd's 64 KB ring.
 * Supports both normal one-shot headers AND WHDR_BEGINLOOP|WHDR_ENDLOOP
 * circular streaming buffers (used by Unreal/UT99 Galaxy WinMM, etc.),
 * throttling read-ahead on looping buffers to ~100 ms ahead of played so
 * the app's live mixer always writes fresh PCM before we read it!
 * When from_timer != 0, refuses to touch non-global private-arena (<0x80000000)
 * pointers so Ring-0 never faults across Win32 CR3 switches. */
static void feed_client_vxd(drv_client_t *cl, DWORD played, BYTE from_timer) {
    WORD idx = cl->q_head;
    WORD rem = cl->q_count;
    if (!g_vxd_api || !g_vxd_ready) return;
    while (rem > 0) {
        pending_hdr_t *ph = &cl->q[idx];
        if (ph->is_loop) {
            DWORD bps = u32_mul((DWORD)cl->sample_rate, (DWORD)cl->frame_bytes);
            DWORD max_ahead = u32_div(bps, 20UL); /* ~50 ms lead for crisp looping audio */
            DWORD min_ahead = u32_mul((DWORD)cl->frame_bytes, 256UL);
            DWORD in_vxd;
            if (from_timer && !ph->is_global && ph->lin_base < 0x80000000UL) {
                return; /* Wait for task-time CR3 / PAGEMAPGLOBAL lock */
            }
            if (max_ahead < min_ahead) max_ahead = min_ahead;
            if (max_ahead > 16384UL)   max_ahead = 16384UL;
            if (cl->frame_bytes > 1u)  max_ahead &= ~(DWORD)(cl->frame_bytes - 1u);

            in_vxd = ((LONG)(cl->bytes_pushed - played) > 0L)
                         ? (cl->bytes_pushed - played) : 0UL;

            while (in_vxd < max_ahead && ph->is_loop) {
                DWORD want = max_ahead - in_vxd;
                DWORD left = ph->total - ph->pushed;
                WORD chunk, accepted;
                DWORD src_lin, res;
                if (want > left) want = left;
                if (want > 16384UL) want = 16384UL;
                chunk = (WORD)want;
                if (chunk == 0u) break;
                src_lin = ph->lin_base + ph->pushed;
                res = viosnd_pm_call(g_vxd_api, VIOSND_API_WRITE,
                                     (WORD)cl->vxd_slot,
                                     (WORD)(src_lin >> 16),
                                     (WORD)(src_lin & 0xFFFFu),
                                     chunk);
                accepted = (WORD)(res & 0xFFFFu);
                ph->pushed       += (DWORD)accepted;
                cl->bytes_pushed += (DWORD)accepted;
                in_vxd           += (DWORD)accepted;
                if (ph->pushed >= ph->total) {
                    ph->pushed = 0UL;
                    if (ph->loops_rem != 0xFFFFFFFFUL) {
                        if (ph->loops_rem > 1UL) {
                            ph->loops_rem--;
                        } else {
                            ph->is_loop   = 0;
                            ph->pushed    = ph->total;
                            ph->end_byte  = cl->bytes_pushed;
                            ph->end_valid = 1;
                            break;
                        }
                    }
                }
                if (accepted < chunk) {
                    return; /* VxD ring full for now */
                }
            }
            if (ph->is_loop) {
                return; /* Active loop blocks subsequent queued headers until done */
            }
        } else if (!ph->end_valid) {
            if (from_timer && !ph->is_global && ph->lin_base < 0x80000000UL) {
                return;
            }
            while (ph->pushed < ph->total) {
                DWORD left = ph->total - ph->pushed;
                WORD chunk = (left > 16384UL) ? 16384u : (WORD)left;
                DWORD src_lin = ph->lin_base + ph->pushed;
                DWORD res = viosnd_pm_call(g_vxd_api, VIOSND_API_WRITE,
                                           (WORD)cl->vxd_slot,
                                           (WORD)(src_lin >> 16),
                                           (WORD)(src_lin & 0xFFFFu),
                                           chunk);
                WORD accepted = (WORD)(res & 0xFFFFu);
                ph->pushed       += (DWORD)accepted;
                cl->bytes_pushed += (DWORD)accepted;
                if (accepted < chunk) {
                    return; /* VxD ring full for now; next 10ms tick will continue */
                }
            }
            ph->end_byte  = cl->bytes_pushed;
            ph->end_valid = 1;
        }
        idx = (WORD)((idx + 1u) % MAX_PENDING_HDRS);
        rem--;
    }
}

/* Pump VirtIO txq and collect completed headers WITHOUT firing WOM_DONE yet.
 * Must be called with g_in_timer == 1; caller MUST clear g_in_timer = 0 BEFORE
 * invoking notify_client(WOM_DONE) so re-entrant waveOutWrite() from inside
 * an app's WOM_DONE callback can immediately acquire g_in_timer! */
static WORD pump_client_collect(drv_client_t *cl, BYTE from_timer,
                                WAVEHDR16 FAR * FAR *done_hdrs, WORD max_done) {
    DWORD played;
    WORD n_done = 0u;
    if (!cl->in_use || !g_vxd_api || !g_vxd_ready) return 0u;
    played = viosnd_pm_call(g_vxd_api, VIOSND_API_PUMP, (WORD)cl->vxd_slot, 0, 0, 0);
    feed_client_vxd(cl, played, from_timer);
    played = viosnd_pm_call(g_vxd_api, VIOSND_API_PUMP, (WORD)cl->vxd_slot, 0, 0, 0);
    while (cl->q_count > 0 && n_done < max_done) {
        pending_hdr_t *ph = &cl->q[cl->q_head];
        if (!ph->is_loop && ph->end_valid && (LONG)(played - ph->end_byte) >= 0) {
            WAVEHDR16 FAR *hdr = ph->lpHdr;
            DWORD glin = ph->is_global ? ph->lin_base : 0UL;
            WORD  lpgs = ph->is_global ? ph->lock_pages : 0u;
            ph->is_global  = 0;
            ph->lock_pages = 0;
            ph->lpHdr      = 0;
            cl->q_head = (WORD)((cl->q_head + 1u) % MAX_PENDING_HDRS);
            cl->q_count--;
            if (glin && lpgs) {
                viosnd_pm_call(g_vxd_api, VIOSND_API_DEFER_UNLOCK,
                               (WORD)cl->vxd_slot,
                               (WORD)(glin >> 16), (WORD)(glin & 0xFFFFu), lpgs);
            }
            if (hdr) {
                hdr->dwFlags &= ~WHDR_INQUEUE;
                hdr->dwFlags |= WHDR_DONE;
                done_hdrs[n_done++] = hdr;
            }
        } else {
            break;
        }
    }
    return n_done;
}

/* Drain live RX capture audio from viosnd9.vxd into queued WaveIn WAVEHDRs.
 * Must be called with g_in_timer == 1; caller MUST clear g_in_timer = 0 BEFORE
 * firing WIM_DATA so re-entrant waveInAddBuffer() succeeds! */
static WORD pump_in_collect(WAVEHDR16 FAR * FAR *done_hdrs, WORD max_done) {
    WORD n_done = 0u;
    if (!g_in_cl.in_use || !g_vxd_api || !g_vxd_ready) return 0u;
    if (g_in_cl.q_count == 0u) {
        /* Still harvest/repost VirtIO RX descriptors into VxD ring while running */
        if (g_in_cl.running) {
            viosnd_pm_call(g_vxd_api, VIOSND_API_IN_READ, 0u, 0u, 0u, 0u);
        }
        return 0u;
    }
    while (g_in_cl.q_count > 0u && n_done < max_done) {
        pending_in_hdr_t *ph = &g_in_cl.q[g_in_cl.q_head];
        WORD made_progress = 0u;
        while (ph->filled < ph->total) {
            DWORD left = ph->total - ph->filled;
            WORD chunk = (left > 8192UL) ? 8192u : (WORD)left;
            DWORD dst_lin = ph->lin_base + ph->filled;
            DWORD res = viosnd_pm_call(g_vxd_api, VIOSND_API_IN_READ,
                                       0u,
                                       (WORD)(dst_lin >> 16),
                                       (WORD)(dst_lin & 0xFFFFu),
                                       chunk);
            WORD got = (WORD)(res & 0xFFFFu);
            if (got == 0u) break;
            ph->filled += (DWORD)got;
            if (ph->lpHdr) ph->lpHdr->dwBytesRecorded = ph->filled;
            made_progress = 1u;
            if (got < chunk) break;
        }
        if (ph->filled >= ph->total) {
            WAVEHDR16 FAR *hdr = ph->lpHdr;
            DWORD glin = ph->is_global ? ph->lin_base : 0UL;
            WORD  lpgs = ph->is_global ? ph->lock_pages : 0u;
            ph->is_global  = 0;
            ph->lock_pages = 0;
            ph->lpHdr      = 0;
            g_in_cl.q_head = (WORD)((g_in_cl.q_head + 1u) % MAX_PENDING_HDRS);
            g_in_cl.q_count--;
            if (glin && lpgs) {
                viosnd_pm_call(g_vxd_api, VIOSND_API_DEFER_UNLOCK,
                               VIOSND9_IN_OWNER_SLOT,
                               (WORD)(glin >> 16), (WORD)(glin & 0xFFFFu), lpgs);
            }
            if (hdr) {
                hdr->dwFlags &= ~WHDR_INQUEUE;
                hdr->dwFlags |= WHDR_DONE;
                done_hdrs[n_done++] = hdr;
            }
        } else {
            (void)made_progress;
            break;
        }
    }
    return n_done;
}

void LOADDS FAR PASCAL viosnd_timer_cb(UINT uID, UINT uMsg, DWORD dwUser, DWORD dw1, DWORD dw2) {
    WORD i, k, n;
    WAVEHDR16 FAR *done_hdrs[8];
    (void)uID; (void)uMsg; (void)dwUser; (void)dw1; (void)dw2;
    if (!g_vxd_api || !g_vxd_ready) return;

    /* Pump WaveOut clients one at a time using a single 32-byte stack batch */
    for (i = 0; i < VIOSND9_MAX_CLIENTS; i++) {
        if (g_clients[i].in_use && !g_clients[i].resetting) {
            if (drv_try_lock(&g_out_lock)) {
                UINT hw = g_clients[i].hWave;
                n = (g_clients[i].in_use && !g_clients[i].resetting)
                        ? pump_client_collect(&g_clients[i], 1, done_hdrs, 8u) : 0u;
                g_out_lock = 0;
                for (k = 0; k < n; k++) {
                    if (!g_clients[i].in_use || g_clients[i].hWave != hw) break;
                    notify_client(&g_clients[i], WOM_DONE, (DWORD)done_hdrs[k]);
                }
            }
        }
    }

    /* Pump WaveIn capture client independently on its own lock */
    if (g_in_cl.in_use && g_in_cl.running) {
        if (drv_try_lock(&g_in_lock)) {
            UINT hw = g_in_cl.hWave;
            n = (g_in_cl.in_use && g_in_cl.running)
                    ? pump_in_collect(done_hdrs, 8u) : 0u;
            g_in_lock = 0;
            for (k = 0; k < n; k++) {
                if (!g_in_cl.in_use || g_in_cl.hWave != hw) break;
                notify_in_client(&g_in_cl, WIM_DATA, (DWORD)done_hdrs[k]);
            }
        }
    }
}

static void start_timer_if_needed(void) {
    if (!g_timer_id) {
        TIMEBEGINPERIOD(5u);
        g_timer_id = TIMESETEVENT(5u, 2u, (LPVOID)viosnd_timer_cb, 0UL, TIME_PERIODIC);
        if (!g_timer_id) {
            TIMEENDPERIOD(5u);
        }
    }
}

static void stop_timer_if_idle(void) {
    if (g_open_count == 0 && g_in_open == 0 && g_timer_id) {
        TIMEKILLEVENT(g_timer_id);
        TIMEENDPERIOD(5u);
        g_timer_id = 0;
    }
}

static void drv_force_cleanup(void) {
    WORD i;
    if (g_timer_id) {
        TIMEKILLEVENT(g_timer_id);
        TIMEENDPERIOD(5u);
        g_timer_id = 0;
    }
    if (g_mix_timer_id) {
        TIMEKILLEVENT(g_mix_timer_id);
        g_mix_timer_id = 0;
    }
    if (g_in_cl.in_use) {
        g_in_cl.running = 0;
        g_in_cl.in_use  = 0;
        g_in_cl.q_head  = 0;
        g_in_cl.q_tail  = 0;
        g_in_cl.q_count = 0;
        if (g_vxd_api && g_vxd_ready) {
            viosnd_pm_call(g_vxd_api, VIOSND_API_IN_CLOSE, 0u, 0u, 0u, 0u);
        }
    }
    for (i = 0; i < VIOSND9_MAX_CLIENTS; i++) {
        if (g_clients[i].in_use) {
            BYTE vslot = g_clients[i].vxd_slot;
            g_clients[i].in_use  = 0;
            g_clients[i].q_head  = 0;
            g_clients[i].q_tail  = 0;
            g_clients[i].q_count = 0;
            if (g_vxd_api && g_vxd_ready) {
                viosnd_pm_call(g_vxd_api, VIOSND_API_CLOSE, (WORD)vslot, 0, 0, 0);
            }
        }
    }
    g_open_count     = 0;
    g_in_open        = 0;
    g_mix_open_count = 0;
    g_out_lock       = 0;
    g_in_lock        = 0;
}

static drv_client_t *get_client(DWORD dwUser) {
    if (dwUser < 1UL || dwUser > VIOSND9_MAX_CLIENTS) return 0;
    if (!g_clients[dwUser - 1u].in_use) return 0;
    return &g_clients[dwUser - 1u];
}

static void str_copy_far(char FAR *dst, const char *src, WORD maxlen) {
    WORD i = 0;
    if (!dst || maxlen == 0u) return;
    while (src[i] && i + 1u < maxlen) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static WORD get_host_sink_count(void) {
    DWORD res;
    WORD cnt;
    init_vxd_link();
    if (!g_vxd_ready) return 0u;
    res = viosnd_pm_call(g_vxd_api, VIOSND_API_GET_SINK_COUNT, 0, 0, 0, 0);
    cnt = (WORD)(res & 0xFFFFu);
    if (cnt < 1u) cnt = 1u;
    if (cnt > VIOSND_MAX_HOST_SINKS) cnt = VIOSND_MAX_HOST_SINKS;
    return cnt;
}

static void get_host_sink_name(WORD dev_id, WORD is_long, char FAR *dst, WORD maxlen) {
    DWORD sel_base, lin;
    WORD sel, off;
    if (!dst || maxlen == 0u) return;
    dst[0] = '\0';
    init_vxd_link();
    if (!g_vxd_ready) {
        str_copy_far(dst, "VirtIO-Sound 1.0 Audio", maxlen);
        return;
    }
    sel = (WORD)((DWORD)dst >> 16);
    off = (WORD)((DWORD)dst & 0xFFFFu);
    sel_base = GETSELECTORBASE(sel);
    lin = sel_base + (DWORD)off;
    viosnd_pm_call(g_vxd_api, VIOSND_API_GET_SINK_NAME,
                   (WORD)((dev_id & 0xFFu) | (is_long ? 0x0100u : 0u)),
                   (WORD)(lin >> 16), (WORD)(lin & 0xFFFFu), maxlen);
    if (dst[0] == '\0') {
        str_copy_far(dst, "VirtIO-Sound 1.0 Audio", maxlen);
    }
}

static void notify_mixer_ctrl(WORD dev_id, DWORD ctrl_id) {
    WORD i;
    for (i = 0; i < MAX_MIX_CLIENTS; i++) {
        mix_client_t *mc = &g_mix_clients[i];
        if (mc->in_use && (dev_id == 0xFFFFu || (WORD)mc->dev_id == dev_id) &&
            mc->dwCallback && (mc->dwOpenFlags & CALLBACK_TYPEMASK)) {
            DRIVERCALLBACK(mc->dwCallback, (UINT)(mc->dwOpenFlags >> 16),
                           mc->hmx, MM_MIXM_CONTROL_CHANGE,
                           mc->dwInstance, ctrl_id, 0UL);
        }
    }
}

void LOADDS FAR PASCAL viosnd_mix_timer_cb(UINT uID, UINT uMsg, DWORD dwUser, DWORD dw1, DWORD dw2) {
    DWORD seq;
    (void)uID; (void)uMsg; (void)dwUser; (void)dw1; (void)dw2;
    if (!g_vxd_api || !g_vxd_ready || g_mix_open_count == 0u) return;
    if (!drv_try_lock(&g_in_mix_timer)) return;
    seq = viosnd_pm_call(g_vxd_api, VIOSND_API_POLL_HOST_SEQ, 0, 0, 0, 0);
    if (seq != 0UL && seq != g_last_host_seq) {
        g_last_host_seq = seq;
        notify_mixer_ctrl(0xFFFFu, VIOSND_CTRL_MASTER_VOL);
        notify_mixer_ctrl(0xFFFFu, VIOSND_CTRL_MASTER_MUTE);
        notify_mixer_ctrl(0xFFFFu, VIOSND_CTRL_APPS_VOL);
        notify_mixer_ctrl(0xFFFFu, VIOSND_CTRL_APPS_MUTE);
    }
    g_in_mix_timer = 0;
}

static void start_mix_timer_if_needed(void) {
    if (!g_mix_timer_id && g_vxd_ready) {
        g_last_host_seq = viosnd_pm_call(g_vxd_api, VIOSND_API_POLL_HOST_SEQ, 0, 0, 0, 0);
        g_mix_timer_id = TIMESETEVENT(250u, 50u, (LPVOID)viosnd_mix_timer_cb, 0UL, TIME_PERIODIC);
    }
}

static void stop_mix_timer_if_idle(void) {
    if (g_mix_open_count == 0u && g_mix_timer_id) {
        TIMEKILLEVENT(g_mix_timer_id);
        g_mix_timer_id = 0;
    }
}

/* ============================================================================
 * Exported Win16 MMSYSTEM Entry Points: WEP, DriverProc, wodMessage, mxdMessage, widMessage
 * ============================================================================ */
WORD LOADDS FAR PASCAL WEP(WORD nParam) {
    (void)nParam;
    drv_force_cleanup();
    return 1;
}

LONG LOADDS FAR PASCAL DriverProc(DWORD dwDriverID, UINT hDriver, UINT wMsg, LONG lParam1, LONG lParam2) {
    switch (wMsg) {
    case DRV_LOAD:
        init_vxd_link();
        return 1L;
    case DRV_ENABLE:
        init_vxd_link();
        return 1L;
    case DRV_OPEN:
        init_vxd_link();
        return 1L;
    case DRV_CLOSE:
        return 1L;
    case DRV_DISABLE:
        stop_timer_if_idle();
        stop_mix_timer_if_idle();
        return 1L;
    case DRV_FREE:
        drv_force_cleanup();
        return 1L;
    case DRV_QUERYCONFIGURE:
        return 0L;
    case DRV_CONFIGURE:
        return 0L;
    case DRV_INSTALL:
    case DRV_REMOVE:
        return 1L;
    default:
        return DEFDRIVERPROC(dwDriverID, hDriver, wMsg, lParam1, lParam2);
    }
}

static DWORD wod_get_devcaps(UINT uDeviceID, DWORD dwParam1, DWORD dwParam2) {
    WAVEOUTCAPS16 caps;
    WORD i, copy_sz, cnt;
    LPBYTE dst = (LPBYTE)dwParam1;
    LPBYTE src = (LPBYTE)&caps;
    cnt = get_host_sink_count();
    if (uDeviceID >= cnt || !dst) return MMSYSERR_BADDEVICEID;
    for (i = 0; i < sizeof(caps); i++) src[i] = 0;
    caps.wMid = 1u;
    caps.wPid = 0x1059u;
    caps.vDriverVersion = 0x0200u;
    get_host_sink_name(uDeviceID, 0u, (char FAR *)caps.szPname, 32u);
    caps.dwFormats = ALL_PCM_FORMATS;
    caps.wChannels = 2u;
    caps.dwSupport = WAVECAPS_VOLUME | WAVECAPS_LRVOLUME;
    copy_sz = (dwParam2 < sizeof(caps)) ? (WORD)dwParam2 : (WORD)sizeof(caps);
    for (i = 0; i < copy_sz; i++) dst[i] = src[i];
    return MMSYSERR_NOERROR;
}

static DWORD wod_reset_client(drv_client_t *cl) {
    WAVEHDR16 FAR *batch[8];
    UINT hw = cl->hWave;
    WORD rem_to_reset;
    if (!drv_try_lock(&g_out_lock)) return MMSYSERR_ERROR;
    cl->resetting = 1u;
    if (g_vxd_api && g_vxd_ready) {
        cl->bytes_pushed = viosnd_pm_call(g_vxd_api, VIOSND_API_RESET, (WORD)cl->vxd_slot, 0, 0, 0);
    }
    rem_to_reset = cl->q_count;
    while (rem_to_reset > 0u && cl->q_count > 0u) {
        WORD n = 0u, k;
        while (rem_to_reset > 0u && cl->q_count > 0u && n < 8u) {
            pending_hdr_t *ph = &cl->q[cl->q_head];
            WAVEHDR16 FAR *hdr = ph->lpHdr;
            ph->is_global  = 0;
            ph->lock_pages = 0;
            ph->is_loop    = 0;
            ph->end_valid  = 0;
            ph->lpHdr      = 0;
            cl->q_head = (WORD)((cl->q_head + 1u) % MAX_PENDING_HDRS);
            cl->q_count--;
            rem_to_reset--;
            if (hdr) {
                hdr->dwFlags &= ~WHDR_INQUEUE;
                hdr->dwFlags |= WHDR_DONE;
                batch[n++] = hdr;
            }
        }
        if (cl->q_count == 0u) {
            cl->q_head = 0;
            cl->q_tail = 0;
        }
        if (rem_to_reset == 0u || cl->q_count == 0u) {
            cl->resetting = 0u;
        }
        g_out_lock = 0;
        for (k = 0; k < n; k++) {
            if (!cl->in_use || cl->hWave != hw) break;
            notify_client(cl, WOM_DONE, (DWORD)batch[k]);
        }
        if (rem_to_reset == 0u || !cl->in_use || cl->hWave != hw) return MMSYSERR_NOERROR;
        if (!drv_try_lock(&g_out_lock)) {
            cl->resetting = 0u;
            return MMSYSERR_NOERROR;
        }
    }
    cl->resetting = 0u;
    g_out_lock = 0;
    return MMSYSERR_NOERROR;
}

DWORD LOADDS FAR PASCAL wodMessage(UINT uDeviceID, UINT uMsg, DWORD dwUser, DWORD dwParam1, DWORD dwParam2) {
    drv_client_t *cl;

    switch (uMsg) {
    case WODM_INIT:
        init_vxd_link();
        return MMSYSERR_NOERROR;

    case WODM_GETNUMDEVS:
        return (DWORD)get_host_sink_count();

    case WODM_GETDEVCAPS:
        return wod_get_devcaps(uDeviceID, dwParam1, dwParam2);

    case WODM_OPEN: {
        WAVEOPENDESC16 FAR *desc = (WAVEOPENDESC16 FAR *)dwParam1;
        PCMWAVEFORMAT16 FAR *wf;
        WORD slot, i, cnt;
        DWORD res;
        cnt = get_host_sink_count();
        if (uDeviceID >= cnt) return MMSYSERR_BADDEVICEID;
        if (!g_vxd_ready) return MMSYSERR_ERROR;
        if (!desc || !desc->lpFormat) return MMSYSERR_INVALPARAM;

        wf = desc->lpFormat;
        if (wf->wFormatTag != WAVE_FORMAT_PCM ||
            (wf->nChannels != 1u && wf->nChannels != 2u) ||
            (wf->wBitsPerSample != 8u && wf->wBitsPerSample != 16u) ||
            wf->nSamplesPerSec < 4000UL || wf->nSamplesPerSec > 48000UL) {
            return WAVERR_BADFORMAT;
        }
        if (dwParam2 & WAVE_FORMAT_QUERY) {
            return MMSYSERR_NOERROR;
        }
        if (!dwUser) return MMSYSERR_INVALPARAM;

        /* Route host PipeWire default sink to match whichever Win98 audio device was opened! */
        viosnd_pm_call(g_vxd_api, VIOSND_API_SET_DEFAULT_SINK, uDeviceID, 0, 0, 0);

        slot = VIOSND9_MAX_CLIENTS;
        for (i = 0; i < VIOSND9_MAX_CLIENTS; i++) {
            if (!g_clients[i].in_use) { slot = i; break; }
        }
        if (slot >= VIOSND9_MAX_CLIENTS) return MMSYSERR_ALLOCATED;

        /* Open stream in viosnd9.vxd (returns AX=0 ok, DX=vxd_slot) */
        res = viosnd_pm_call(g_vxd_api, VIOSND_API_OPEN,
                             (WORD)wf->nSamplesPerSec, wf->nChannels, wf->wBitsPerSample, 0);
        if ((WORD)(res & 0xFFFFu) != 0u) return MMSYSERR_ALLOCATED;

        cl = &g_clients[slot];
        if (!drv_try_lock(&g_out_lock)) {
            viosnd_pm_call(g_vxd_api, VIOSND_API_CLOSE, (WORD)(res >> 16), 0, 0, 0);
            return MMSYSERR_ERROR;
        }
        cl->vxd_slot         = (BYTE)(res >> 16);
        cl->resetting        = 0;
        cl->hWave            = desc->hWave;
        cl->dwCallback       = desc->dwCallback;
        cl->dwInstance       = desc->dwInstance;
        cl->dwOpenFlags      = dwParam2;
        cl->sample_rate      = (WORD)wf->nSamplesPerSec;
        cl->frame_bytes      = (WORD)(wf->nChannels * (wf->wBitsPerSample >> 3));
        cl->bytes_pushed     = 0;
        cl->q_head           = 0;
        cl->q_tail           = 0;
        cl->q_count          = 0;
        cl->in_use           = 1; /* Publish AFTER all fields are initialized! */
        g_out_lock           = 0;

        /* Store exact client id into caller's *dwUser */
        *(LPDWORD)dwUser = (DWORD)(slot + 1u);
        g_open_count++;
        start_timer_if_needed();
        notify_client(cl, WOM_OPEN, 0UL);
        return MMSYSERR_NOERROR;
    }

    case WODM_CLOSE: {
        BYTE vslot;
        DWORD cb, fl, inst;
        UINT hw;
        cl = get_client(dwUser);
        if (!cl) return MMSYSERR_INVALHANDLE;
        if (!drv_try_lock(&g_out_lock)) return WAVERR_STILLPLAYING;
        if (cl->q_count > 0) {
            g_out_lock = 0;
            return WAVERR_STILLPLAYING;
        }
        vslot = cl->vxd_slot;
        cb    = cl->dwCallback;
        fl    = cl->dwOpenFlags;
        hw    = cl->hWave;
        inst  = cl->dwInstance;
        cl->in_use = 0; /* Hide from timer BEFORE closing VxD slot! */
        g_out_lock = 0;
        if (g_vxd_api && g_vxd_ready) {
            viosnd_pm_call(g_vxd_api, VIOSND_API_CLOSE, (WORD)vslot, 0, 0, 0);
        }
        if (g_open_count > 0) g_open_count--;
        stop_timer_if_idle();
        notify_raw(cb, fl, hw, WOM_CLOSE, inst, 0UL);
        return MMSYSERR_NOERROR;
    }

    case WODM_PREPARE:
    case WODM_UNPREPARE:
        return MMSYSERR_NOTSUPPORTED; /* Let MMSYSTEM lock/unlock pages automatically */

    case WODM_WRITE: {
        WAVEHDR16 FAR *hdr = (WAVEHDR16 FAR *)dwParam1;
        WAVEHDR16 FAR *done_hdrs[8];
        pending_hdr_t *ph;
        DWORD sel_base = 0UL, user_lin = 0UL, glin = 0UL;
        DWORD pushed = 0UL, end_byte = 0UL;
        WORD sel, off, npages = 0u, n_done, k;
        BYTE want_loop = 0, end_valid = 0, is_global = 0;
        UINT hw;
        cl = get_client(dwUser);
        if (!cl) return MMSYSERR_INVALHANDLE;
        if (!hdr) return MMSYSERR_INVALPARAM;
        if (!g_vxd_api || !g_vxd_ready) return MMSYSERR_ERROR;
        if (!(hdr->dwFlags & WHDR_PREPARED)) return WAVERR_UNPREPARED;
        if (hdr->dwFlags & WHDR_INQUEUE) return WAVERR_STILLPLAYING;
        if (cl->q_count >= MAX_PENDING_HDRS) return MMSYSERR_NOMEM;

        if (hdr->dwBufferLength > 0UL) {
            if (hdr->dwBufferLength > 0x00FFF000UL) return MMSYSERR_NOMEM;
            sel = (WORD)((DWORD)hdr->lpData >> 16);
            off = (WORD)((DWORD)hdr->lpData & 0xFFFFu);
            if (sel == 0u) return MMSYSERR_INVALPARAM;
            sel_base = GETSELECTORBASE(sel);
            if (sel_base == 0UL) return MMSYSERR_INVALPARAM;
            user_lin = sel_base + (DWORD)off;
            if (user_lin < 0x10000UL || (user_lin + hdr->dwBufferLength) < user_lin) {
                return MMSYSERR_INVALPARAM;
            }
        }

        if ((hdr->dwFlags & (WHDR_BEGINLOOP | WHDR_ENDLOOP)) == (WHDR_BEGINLOOP | WHDR_ENDLOOP) &&
            hdr->dwLoops > 1UL && hdr->dwBufferLength > 0UL) {
            want_loop = 1;
        }

        /* Fast path for small one-shot buffers at task time (outside g_out_lock so
         * vmm_LinPageLock page-in never stalls timers or other WaveOut streams!) */
        if (hdr->dwBufferLength == 0UL) {
            end_valid = 1;
            end_byte  = cl->bytes_pushed;
        } else if (!want_loop && hdr->dwBufferLength <= 32768UL && cl->q_count == 0u) {
            DWORD left = hdr->dwBufferLength;
            while (pushed < hdr->dwBufferLength) {
                WORD chunk = (left > 16384UL) ? 16384u : (WORD)left;
                DWORD src_lin = user_lin + pushed;
                DWORD res = viosnd_pm_call(g_vxd_api, VIOSND_API_WRITE_SYNC,
                                           (WORD)cl->vxd_slot,
                                           (WORD)(src_lin >> 16),
                                           (WORD)(src_lin & 0xFFFFu),
                                           chunk);
                WORD accepted = (WORD)(res & 0xFFFFu);
                pushed           += (DWORD)accepted;
                cl->bytes_pushed += (DWORD)accepted;
                left             -= (DWORD)accepted;
                if (accepted < chunk) break;
            }
            if (pushed >= hdr->dwBufferLength) {
                end_byte  = cl->bytes_pushed;
                end_valid = 1;
            }
        }

        /* Looping buffers (e.g. UT99 Galaxy) and multi-chunk buffers MUST be globally mapped
         * via PAGEMAPGLOBAL BEFORE acquiring g_out_lock so 5ms timer never faults across CR3s! */
        if (want_loop || (!end_valid && pushed < hdr->dwBufferLength)) {
            DWORD span = (user_lin & 0xFFFu) + hdr->dwBufferLength + 0xFFFu;
            DWORD pg_cnt = span >> 12;
            if (pg_cnt == 0UL || pg_cnt > 4096UL) return MMSYSERR_NOMEM;
            npages = (WORD)pg_cnt;
            glin = viosnd_pm_call(g_vxd_api, VIOSND_API_LOCK_BUF,
                                  (WORD)cl->vxd_slot,
                                  (WORD)(user_lin >> 16),
                                  (WORD)(user_lin & 0xFFFFu),
                                  npages);
            if (!glin) return MMSYSERR_NOMEM;
            is_global = 1;
            if (want_loop) {
                dbg_str("[viosnd9.drv] Looping circular WAVEHDR active (PAGEMAPGLOBAL)\r\n");
            }
        }

        if (!drv_try_lock(&g_out_lock)) {
            if (is_global && glin && npages) {
                viosnd_pm_call(g_vxd_api, VIOSND_API_DEFER_UNLOCK,
                               (WORD)cl->vxd_slot,
                               (WORD)(glin >> 16), (WORD)(glin & 0xFFFFu), npages);
            }
            return MMSYSERR_ERROR;
        }
        if (!cl->in_use || cl->q_count >= MAX_PENDING_HDRS) {
            g_out_lock = 0;
            if (is_global && glin && npages) {
                viosnd_pm_call(g_vxd_api, VIOSND_API_DEFER_UNLOCK,
                               (WORD)cl->vxd_slot,
                               (WORD)(glin >> 16), (WORD)(glin & 0xFFFFu), npages);
            }
            return MMSYSERR_NOMEM;
        }

        ph = &cl->q[cl->q_tail];
        ph->lpHdr      = hdr;
        ph->lin_base   = is_global ? glin : user_lin;
        ph->pushed     = pushed;
        ph->total      = hdr->dwBufferLength;
        ph->end_byte   = end_byte;
        ph->end_valid  = end_valid;
        ph->lock_pages = is_global ? npages : 0u;
        ph->is_global  = is_global;
        ph->is_loop    = want_loop;
        ph->loops_rem  = want_loop ? hdr->dwLoops : 0UL;

        hdr->dwFlags &= ~WHDR_DONE;
        hdr->dwFlags |= WHDR_INQUEUE;

        cl->q_tail = (WORD)((cl->q_tail + 1u) % MAX_PENDING_HDRS);
        cl->q_count++;

        hw = cl->hWave;
        n_done = pump_client_collect(cl, 0, done_hdrs, 8u);
        g_out_lock = 0;
        for (k = 0; k < n_done; k++) {
            if (!cl->in_use || cl->hWave != hw) break;
            notify_client(cl, WOM_DONE, (DWORD)done_hdrs[k]);
        }
        return MMSYSERR_NOERROR;
    }

    case WODM_PAUSE:
        cl = get_client(dwUser);
        if (!cl) return MMSYSERR_INVALHANDLE;
        if (g_vxd_api && g_vxd_ready) {
            viosnd_pm_call(g_vxd_api, VIOSND_API_PAUSE, (WORD)cl->vxd_slot, 1u, 0, 0);
        }
        return MMSYSERR_NOERROR;

    case WODM_RESTART:
        cl = get_client(dwUser);
        if (!cl) return MMSYSERR_INVALHANDLE;
        if (g_vxd_api && g_vxd_ready) {
            viosnd_pm_call(g_vxd_api, VIOSND_API_PAUSE, (WORD)cl->vxd_slot, 0u, 0, 0);
        }
        return MMSYSERR_NOERROR;

    case WODM_RESET:
        cl = get_client(dwUser);
        if (!cl) return MMSYSERR_INVALHANDLE;
        return wod_reset_client(cl);

    case WODM_GETPOS: {
        MMTIME16 FAR *mmt = (MMTIME16 FAR *)dwParam1;
        DWORD played = 0UL;
        WORD had_lock;
        cl = get_client(dwUser);
        if (!cl) return MMSYSERR_INVALHANDLE;
        if (!mmt) return MMSYSERR_INVALPARAM;
        if (!g_vxd_api || !g_vxd_ready) return MMSYSERR_ERROR;
        had_lock = drv_try_lock(&g_out_lock);
        played = viosnd_pm_call(g_vxd_api, VIOSND_API_PUMP, (WORD)cl->vxd_slot, 0, 0, 0);
        if (had_lock) {
            if (cl->q_count > 0 && cl->q[cl->q_head].is_loop) {
                feed_client_vxd(cl, played, 0);
            }
            g_out_lock = 0;
        }
        if (mmt->wType == TIME_SAMPLES && cl->frame_bytes) {
            mmt->u.sample = u32_div(played, (DWORD)cl->frame_bytes);
        } else if (mmt->wType == TIME_MS && cl->frame_bytes && cl->sample_rate) {
            DWORD samples = u32_div(played, (DWORD)cl->frame_bytes);
            DWORD secs    = u32_div(samples, (DWORD)cl->sample_rate);
            DWORD rem     = samples - u32_mul(secs, (DWORD)cl->sample_rate);
            mmt->u.ms     = u32_mul(secs, 1000UL) + u32_div(u32_mul(rem, 1000UL), (DWORD)cl->sample_rate);
        } else {
            mmt->wType = TIME_BYTES;
            mmt->u.cb  = played;
        }
        return MMSYSERR_NOERROR;
    }

    case WODM_GETVOLUME: {
        LPDWORD lpVol = (LPDWORD)dwParam1;
        WORD slot = 0;
        if (!lpVol) return MMSYSERR_INVALPARAM;
        if (!g_vxd_api || !g_vxd_ready) { *lpVol = 0xFFFFFFFFUL; return MMSYSERR_NOERROR; }
        cl = get_client(dwUser);
        if (cl) slot = cl->vxd_slot;
        *lpVol = viosnd_pm_call_cx_dx(g_vxd_api, VIOSND_API_GET_VOLUME, slot);
        return MMSYSERR_NOERROR;
    }

    case WODM_SETVOLUME: {
        WORD vl = (WORD)(dwParam1 & 0xFFFFu);
        WORD vr = (WORD)(dwParam1 >> 16);
        if (!g_vxd_api || !g_vxd_ready) return MMSYSERR_NOERROR;
        cl = get_client(dwUser);
        if (cl) {
            viosnd_pm_call(g_vxd_api, VIOSND_API_SET_VOLUME, (WORD)cl->vxd_slot, vl, vr, 0);
        } else {
            WORD i;
            for (i = 0; i < VIOSND9_MAX_CLIENTS; i++) {
                viosnd_pm_call(g_vxd_api, VIOSND_API_SET_VOLUME, i, vl, vr, 0);
            }
        }
        return MMSYSERR_NOERROR;
    }

    default:
        return MMSYSERR_NOTSUPPORTED;
    }
}

/* ============================================================================
 * Win16 Mixer API (mxdMessage) - Real Host PipeWire Audio Control + Wave + Linux Apps
 * ============================================================================ */
static mix_client_t *get_mix_client(DWORD dwUser) {
    if (dwUser < 1UL || dwUser > MAX_MIX_CLIENTS) return 0;
    if (!g_mix_clients[dwUser - 1u].in_use) return 0;
    return &g_mix_clients[dwUser - 1u];
}

static void fill_mixer_line(WORD dev_id, DWORD line_id, MIXERLINE16 FAR *ml) {
    WORD i;
    LPBYTE p = (LPBYTE)ml;
    DWORD saved_cb = ml->cbStruct;
    for (i = 0; i < sizeof(MIXERLINE16); i++) p[i] = 0;
    ml->cbStruct = saved_cb ? saved_cb : (DWORD)sizeof(MIXERLINE16);
    ml->dwLineID = line_id;

    if (line_id == LINE_ID_DST_SPEAKERS) {
        ml->dwDestination   = 0UL;
        ml->dwSource        = 0UL;
        ml->fdwLine         = MIXERLINE_LINEF_ACTIVE;
        ml->dwComponentType = MIXERLINE_COMPONENTTYPE_DST_SPEAKERS;
        ml->cChannels       = 2UL;
        ml->cConnections    = 2UL;
        ml->cControls       = 2UL;
        str_copy_far(ml->szShortName, "Volume Control", 16u);
        str_copy_far(ml->szName,      "Volume Control", 64u);
        ml->Target.dwType   = MIXERLINE_TARGETTYPE_UNDEFINED;
    } else if (line_id == LINE_ID_SRC_WAVE) {
        ml->dwDestination   = 0UL;
        ml->dwSource        = 0UL;
        ml->fdwLine         = MIXERLINE_LINEF_ACTIVE | MIXERLINE_LINEF_SOURCE;
        ml->dwComponentType = MIXERLINE_COMPONENTTYPE_SRC_WAVEOUT;
        ml->cChannels       = 2UL;
        ml->cConnections    = 0UL;
        ml->cControls       = 2UL;
        str_copy_far(ml->szShortName, "Wave", 16u);
        str_copy_far(ml->szName,      "Wave", 64u);
        ml->Target.dwType         = MIXERLINE_TARGETTYPE_WAVEOUT;
        ml->Target.dwDeviceID     = (DWORD)dev_id;
        ml->Target.wMid           = 1u;
        ml->Target.wPid           = 0x1059u;
        ml->Target.vDriverVersion = 0x0200u;
        get_host_sink_name(dev_id, 0u, (char FAR *)ml->Target.szPname, 32u);
    } else {
        ml->dwDestination   = 0UL;
        ml->dwSource        = 1UL;
        ml->fdwLine         = MIXERLINE_LINEF_ACTIVE | MIXERLINE_LINEF_SOURCE;
        ml->dwComponentType = MIXERLINE_COMPONENTTYPE_SRC_LINE;
        ml->cChannels       = 2UL;
        ml->cConnections    = 0UL;
        ml->cControls       = 2UL;
        str_copy_far(ml->szShortName, "Linux Apps", 16u);
        str_copy_far(ml->szName,      "Linux Portal Apps", 64u);
        ml->Target.dwType   = MIXERLINE_TARGETTYPE_UNDEFINED;
    }
}

static void fill_mixer_control(DWORD ctrl_id, MIXERCONTROL16 FAR *mc) {
    WORD i;
    LPBYTE p = (LPBYTE)mc;
    for (i = 0; i < sizeof(MIXERCONTROL16); i++) p[i] = 0;
    mc->cbStruct    = (DWORD)sizeof(MIXERCONTROL16);
    mc->dwControlID = ctrl_id;

    switch (ctrl_id) {
    case VIOSND_CTRL_MASTER_VOL:
        mc->dwControlType = MIXERCONTROL_CONTROLTYPE_VOLUME;
        mc->fdwControl    = 0UL;
        mc->Bounds[0]     = 0UL;
        mc->Bounds[1]     = 65535UL;
        mc->Metrics[0]    = 192UL;
        str_copy_far(mc->szShortName, "Master Vol", 16u);
        str_copy_far(mc->szName,      "Master Volume", 64u);
        break;
    case VIOSND_CTRL_MASTER_MUTE:
        mc->dwControlType = MIXERCONTROL_CONTROLTYPE_MUTE;
        mc->fdwControl    = MIXERCONTROL_CONTROLF_UNIFORM;
        mc->Bounds[0]     = 0UL;
        mc->Bounds[1]     = 1UL;
        str_copy_far(mc->szShortName, "Master Mute", 16u);
        str_copy_far(mc->szName,      "Mute All", 64u);
        break;
    case VIOSND_CTRL_WAVE_VOL:
        mc->dwControlType = MIXERCONTROL_CONTROLTYPE_VOLUME;
        mc->fdwControl    = 0UL;
        mc->Bounds[0]     = 0UL;
        mc->Bounds[1]     = 65535UL;
        mc->Metrics[0]    = 192UL;
        str_copy_far(mc->szShortName, "Wave Vol", 16u);
        str_copy_far(mc->szName,      "Wave Volume", 64u);
        break;
    case VIOSND_CTRL_WAVE_MUTE:
        mc->dwControlType = MIXERCONTROL_CONTROLTYPE_MUTE;
        mc->fdwControl    = MIXERCONTROL_CONTROLF_UNIFORM;
        mc->Bounds[0]     = 0UL;
        mc->Bounds[1]     = 1UL;
        str_copy_far(mc->szShortName, "Wave Mute", 16u);
        str_copy_far(mc->szName,      "Wave Mute", 64u);
        break;
    case VIOSND_CTRL_APPS_VOL:
        mc->dwControlType = MIXERCONTROL_CONTROLTYPE_VOLUME;
        mc->fdwControl    = 0UL;
        mc->Bounds[0]     = 0UL;
        mc->Bounds[1]     = 65535UL;
        mc->Metrics[0]    = 192UL;
        str_copy_far(mc->szShortName, "Apps Vol", 16u);
        str_copy_far(mc->szName,      "Linux Apps Volume", 64u);
        break;
    case VIOSND_CTRL_APPS_MUTE:
    default:
        mc->dwControlType = MIXERCONTROL_CONTROLTYPE_MUTE;
        mc->fdwControl    = MIXERCONTROL_CONTROLF_UNIFORM;
        mc->Bounds[0]     = 0UL;
        mc->Bounds[1]     = 1UL;
        str_copy_far(mc->szShortName, "Apps Mute", 16u);
        str_copy_far(mc->szName,      "Linux Apps Mute", 64u);
        break;
    }
}

DWORD LOADDS FAR PASCAL mxdMessage(UINT uDeviceID, UINT uMsg, DWORD dwUser, DWORD dwParam1, DWORD dwParam2) {
    mix_client_t *mc;
    WORD dev_id, cnt;

    switch (uMsg) {
    case MXDM_INIT:
        init_vxd_link();
        return MMSYSERR_NOERROR;

    case MXDM_GETNUMDEVS:
        return (DWORD)get_host_sink_count();

    case MXDM_GETDEVCAPS: {
        MIXERCAPS16 caps;
        WORD i, copy_sz;
        LPBYTE dst = (LPBYTE)dwParam1;
        LPBYTE src = (LPBYTE)&caps;
        cnt = get_host_sink_count();
        if (uDeviceID >= cnt || !dst) return MMSYSERR_BADDEVICEID;
        for (i = 0; i < sizeof(caps); i++) src[i] = 0;
        caps.wMid           = 1u;
        caps.wPid           = 0x1059u;
        caps.vDriverVersion = 0x0200u;
        get_host_sink_name(uDeviceID, 0u, (char FAR *)caps.szPname, 32u);
        caps.fdwSupport     = 0UL;
        caps.cDestinations  = 1UL;
        copy_sz = (dwParam2 < sizeof(caps)) ? (WORD)dwParam2 : (WORD)sizeof(caps);
        for (i = 0; i < copy_sz; i++) dst[i] = src[i];
        return MMSYSERR_NOERROR;
    }

    case MXDM_OPEN: {
        MIXEROPENDESC16 FAR *desc = (MIXEROPENDESC16 FAR *)dwParam1;
        WORD slot, i;
        cnt = get_host_sink_count();
        if (uDeviceID >= cnt) return MMSYSERR_BADDEVICEID;
        if (!dwUser || !desc) return MMSYSERR_INVALPARAM;
        slot = MAX_MIX_CLIENTS;
        for (i = 0; i < MAX_MIX_CLIENTS; i++) {
            if (!g_mix_clients[i].in_use) { slot = i; break; }
        }
        if (slot >= MAX_MIX_CLIENTS) return MMSYSERR_ALLOCATED;

        mc = &g_mix_clients[slot];
        {
            WORD had_lock = drv_try_lock(&g_in_mix_timer);
            mc->dev_id      = (BYTE)uDeviceID;
            mc->hmx         = desc->hmx;
            mc->dwCallback  = desc->dwCallback;
            mc->dwInstance  = desc->dwInstance;
            mc->dwOpenFlags = dwParam2;
            mc->in_use      = 1u; /* Publish AFTER all fields are initialized! */
            if (had_lock) g_in_mix_timer = 0;
        }
        *(LPDWORD)dwUser = (DWORD)(slot + 1u);
        g_mix_open_count++;
        start_mix_timer_if_needed();
        return MMSYSERR_NOERROR;
    }

    case MXDM_CLOSE: {
        WORD had_lock;
        mc = get_mix_client(dwUser);
        if (!mc) return MMSYSERR_INVALHANDLE;
        had_lock = drv_try_lock(&g_in_mix_timer);
        mc->in_use = 0u;
        if (had_lock) g_in_mix_timer = 0;
        if (g_mix_open_count > 0u) g_mix_open_count--;
        stop_mix_timer_if_idle();
        return MMSYSERR_NOERROR;
    }

    case MXDM_GETLINEINFO: {
        MIXERLINE16 FAR *ml = (MIXERLINE16 FAR *)dwParam1;
        DWORD q = dwParam2 & MIXER_GETLINEINFOF_QUERYMASK;
        mc = get_mix_client(dwUser);
        dev_id = mc ? (WORD)mc->dev_id : uDeviceID;
        cnt = get_host_sink_count();
        if (dev_id >= cnt) return MMSYSERR_BADDEVICEID;
        if (!ml || ml->cbStruct < sizeof(MIXERLINE16)) return MMSYSERR_INVALPARAM;

        if (q == MIXER_GETLINEINFOF_DESTINATION) {
            if (ml->dwDestination != 0UL) return MIXERR_INVALLINE;
            fill_mixer_line(dev_id, LINE_ID_DST_SPEAKERS, ml);
            return MMSYSERR_NOERROR;
        }
        if (q == MIXER_GETLINEINFOF_SOURCE) {
            if (ml->dwDestination != 0UL) return MIXERR_INVALLINE;
            if (ml->dwSource == 0UL) {
                fill_mixer_line(dev_id, LINE_ID_SRC_WAVE, ml);
                return MMSYSERR_NOERROR;
            }
            if (ml->dwSource == 1UL) {
                fill_mixer_line(dev_id, LINE_ID_SRC_APPS, ml);
                return MMSYSERR_NOERROR;
            }
            return MIXERR_INVALLINE;
        }
        if (q == MIXER_GETLINEINFOF_LINEID) {
            if (ml->dwLineID == LINE_ID_DST_SPEAKERS ||
                ml->dwLineID == LINE_ID_SRC_WAVE ||
                ml->dwLineID == LINE_ID_SRC_APPS) {
                fill_mixer_line(dev_id, ml->dwLineID, ml);
                return MMSYSERR_NOERROR;
            }
            return MIXERR_INVALLINE;
        }
        if (q == MIXER_GETLINEINFOF_COMPONENTTYPE) {
            if (ml->dwComponentType == MIXERLINE_COMPONENTTYPE_DST_SPEAKERS) {
                fill_mixer_line(dev_id, LINE_ID_DST_SPEAKERS, ml);
                return MMSYSERR_NOERROR;
            }
            if (ml->dwComponentType == MIXERLINE_COMPONENTTYPE_SRC_WAVEOUT) {
                fill_mixer_line(dev_id, LINE_ID_SRC_WAVE, ml);
                return MMSYSERR_NOERROR;
            }
            if (ml->dwComponentType == MIXERLINE_COMPONENTTYPE_SRC_LINE) {
                fill_mixer_line(dev_id, LINE_ID_SRC_APPS, ml);
                return MMSYSERR_NOERROR;
            }
            return MIXERR_INVALLINE;
        }
        if (q == MIXER_GETLINEINFOF_TARGETTYPE) {
            if (ml->Target.dwType == MIXERLINE_TARGETTYPE_WAVEOUT) {
                fill_mixer_line(dev_id, LINE_ID_SRC_WAVE, ml);
                return MMSYSERR_NOERROR;
            }
            return MIXERR_INVALLINE;
        }
        return MMSYSERR_INVALPARAM;
    }

    case MXDM_GETLINECONTROLS: {
        MIXERLINECONTROLS16 FAR *mlc = (MIXERLINECONTROLS16 FAR *)dwParam1;
        DWORD q = dwParam2 & MIXER_GETLINECONTROLSF_QUERYMASK;
        DWORD base_ctrl = 0xFFFFFFFFUL;
        mc = get_mix_client(dwUser);
        dev_id = mc ? (WORD)mc->dev_id : uDeviceID;
        cnt = get_host_sink_count();
        if (dev_id >= cnt) return MMSYSERR_BADDEVICEID;
        if (!mlc || !mlc->pamxctrl || mlc->cbmxctrl < sizeof(MIXERCONTROL16)) return MMSYSERR_INVALPARAM;

        if (q == MIXER_GETLINECONTROLSF_ONEBYID) {
            if (mlc->dwCtrlOrType >= VIOSND_CTRL_COUNT) return MIXERR_INVALCONTROL;
            fill_mixer_control(mlc->dwCtrlOrType, mlc->pamxctrl);
            return MMSYSERR_NOERROR;
        }

        if (mlc->dwLineID == LINE_ID_DST_SPEAKERS) base_ctrl = VIOSND_CTRL_MASTER_VOL;
        else if (mlc->dwLineID == LINE_ID_SRC_WAVE) base_ctrl = VIOSND_CTRL_WAVE_VOL;
        else if (mlc->dwLineID == LINE_ID_SRC_APPS) base_ctrl = VIOSND_CTRL_APPS_VOL;
        else return MIXERR_INVALLINE;

        if (q == MIXER_GETLINECONTROLSF_ALL) {
            if (mlc->cControls < 2UL) return MMSYSERR_INVALPARAM;
            fill_mixer_control(base_ctrl + 0UL, &mlc->pamxctrl[0]);
            fill_mixer_control(base_ctrl + 1UL, &mlc->pamxctrl[1]);
            return MMSYSERR_NOERROR;
        }
        if (q == MIXER_GETLINECONTROLSF_ONEBYTYPE) {
            if (mlc->dwCtrlOrType == MIXERCONTROL_CONTROLTYPE_VOLUME) {
                fill_mixer_control(base_ctrl + 0UL, mlc->pamxctrl);
                return MMSYSERR_NOERROR;
            }
            if (mlc->dwCtrlOrType == MIXERCONTROL_CONTROLTYPE_MUTE) {
                fill_mixer_control(base_ctrl + 1UL, mlc->pamxctrl);
                return MMSYSERR_NOERROR;
            }
            return MIXERR_INVALCONTROL;
        }
        return MMSYSERR_INVALPARAM;
    }

    case MXDM_GETCONTROLDETAILS: {
        MIXERCONTROLDETAILS16 FAR *mcd = (MIXERCONTROLDETAILS16 FAR *)dwParam1;
        MIXERCONTROLDETAILS_UNSIGNED16 FAR *vals;
        DWORD raw;
        WORD vl, vr;
        mc = get_mix_client(dwUser);
        dev_id = mc ? (WORD)mc->dev_id : uDeviceID;
        cnt = get_host_sink_count();
        if (dev_id >= cnt) return MMSYSERR_BADDEVICEID;
        if (!mcd || !mcd->paDetails || mcd->cbDetails < 4UL) return MMSYSERR_INVALPARAM;
        if (mcd->dwControlID >= VIOSND_CTRL_COUNT) return MIXERR_INVALCONTROL;

        vals = (MIXERCONTROLDETAILS_UNSIGNED16 FAR *)mcd->paDetails;
        if (!g_vxd_api || !g_vxd_ready) return MMSYSERR_ERROR;
        raw = viosnd_pm_call_cx_dx(g_vxd_api, VIOSND_API_MIX_GET,
                                   (WORD)((dev_id & 0xFFu) | ((WORD)mcd->dwControlID << 8)));
        vl = (WORD)(raw & 0xFFFFu);
        vr = (WORD)(raw >> 16);

        if (mcd->dwControlID == VIOSND_CTRL_MASTER_MUTE ||
            mcd->dwControlID == VIOSND_CTRL_WAVE_MUTE ||
            mcd->dwControlID == VIOSND_CTRL_APPS_MUTE) {
            vals[0].dwValue = vl ? 1UL : 0UL;
            if (mcd->cChannels >= 2UL) vals[1].dwValue = vals[0].dwValue;
        } else {
            if (mcd->cChannels <= 1UL) {
                vals[0].dwValue = (vl >= vr) ? (DWORD)vl : (DWORD)vr;
            } else {
                vals[0].dwValue = (DWORD)vl;
                vals[1].dwValue = (DWORD)vr;
            }
        }
        return MMSYSERR_NOERROR;
    }

    case MXDM_SETCONTROLDETAILS: {
        MIXERCONTROLDETAILS16 FAR *mcd = (MIXERCONTROLDETAILS16 FAR *)dwParam1;
        MIXERCONTROLDETAILS_UNSIGNED16 FAR *vals;
        WORD vl, vr;
        mc = get_mix_client(dwUser);
        dev_id = mc ? (WORD)mc->dev_id : uDeviceID;
        cnt = get_host_sink_count();
        if (dev_id >= cnt) return MMSYSERR_BADDEVICEID;
        if (!mcd || !mcd->paDetails || mcd->cbDetails < 4UL) return MMSYSERR_INVALPARAM;
        if (mcd->dwControlID >= VIOSND_CTRL_COUNT) return MIXERR_INVALCONTROL;

        vals = (MIXERCONTROLDETAILS_UNSIGNED16 FAR *)mcd->paDetails;
        if (!g_vxd_api || !g_vxd_ready) return MMSYSERR_ERROR;
        if (mcd->dwControlID == VIOSND_CTRL_MASTER_MUTE ||
            mcd->dwControlID == VIOSND_CTRL_WAVE_MUTE ||
            mcd->dwControlID == VIOSND_CTRL_APPS_MUTE) {
            vl = vals[0].dwValue ? 1u : 0u;
            vr = vl;
        } else if (mcd->cChannels <= 1UL) {
            /* Uniform taskbar slider: preserve existing L/R balance ratio! */
            DWORD cur = viosnd_pm_call_cx_dx(g_vxd_api, VIOSND_API_MIX_GET,
                                             (WORD)((dev_id & 0xFFu) | ((WORD)mcd->dwControlID << 8)));
            WORD old_l = (WORD)(cur & 0xFFFFu);
            WORD old_r = (WORD)(cur >> 16);
            DWORD nv = (vals[0].dwValue > 65535UL) ? 65535UL : vals[0].dwValue;
            WORD old_max = (old_l >= old_r) ? old_l : old_r;
            if (old_max == 0u || old_l == old_r) {
                vl = (WORD)nv;
                vr = (WORD)nv;
            } else {
                vl = (WORD)u32_div(u32_mul(nv, (DWORD)old_l), (DWORD)old_max);
                vr = (WORD)u32_div(u32_mul(nv, (DWORD)old_r), (DWORD)old_max);
            }
        } else {
            vl = (vals[0].dwValue > 65535UL) ? 65535u : (WORD)vals[0].dwValue;
            vr = (vals[1].dwValue > 65535UL) ? 65535u : (WORD)vals[1].dwValue;
        }

        viosnd_pm_call(g_vxd_api, VIOSND_API_MIX_SET,
                       (WORD)((dev_id & 0xFFu) | ((WORD)mcd->dwControlID << 8)),
                       vl, vr, 0u);
        notify_mixer_ctrl(dev_id, mcd->dwControlID);
        return MMSYSERR_NOERROR;
    }

    default:
        return MMSYSERR_NOTSUPPORTED;
    }
}

/* ============================================================================
 * Win16 WaveIn Capture API (widMessage) - VirtIO-Sound 1.2 Host Microphone
 * ============================================================================ */
static WORD get_wavein_dev_count(void) {
    DWORD res;
    init_vxd_link();
    if (!g_vxd_ready) return 0u;
    res = viosnd_pm_call(g_vxd_api, VIOSND_API_IN_CAPS, 0, 0, 0, 0);
    return ((WORD)(res & 0xFFFFu)) ? 1u : 0u;
}

static wavein_client_t *get_in_client(DWORD dwUser) {
    if (dwUser != 1UL || !g_in_cl.in_use) return 0;
    return &g_in_cl;
}

static DWORD wid_get_devcaps(UINT uDeviceID, DWORD dwParam1, DWORD dwParam2) {
    WAVEINCAPS16 caps;
    WORD i, copy_sz;
    LPBYTE dst = (LPBYTE)dwParam1;
    LPBYTE src = (LPBYTE)&caps;
    if (uDeviceID >= get_wavein_dev_count() || !dst) return MMSYSERR_BADDEVICEID;
    for (i = 0; i < sizeof(caps); i++) src[i] = 0;
    caps.wMid           = 1u;
    caps.wPid           = 0x1059u;
    caps.vDriverVersion = 0x0200u;
    str_copy_far((char FAR *)caps.szPname, "VirtIO-Sound 1.0 Microphone", 32u);
    caps.dwFormats      = ALL_PCM_FORMATS;
    caps.wChannels      = 2u;
    copy_sz = (dwParam2 < sizeof(caps)) ? (WORD)dwParam2 : (WORD)sizeof(caps);
    for (i = 0; i < copy_sz; i++) dst[i] = src[i];
    return MMSYSERR_NOERROR;
}

static DWORD wid_stop_client(wavein_client_t *cl) {
    WAVEHDR16 FAR *batch[8];
    UINT hw = cl->hWave;
    WORD total_notified = 0u;
    if (!cl->running) return MMSYSERR_NOERROR;
    if (!drv_try_lock(&g_in_lock)) return MMSYSERR_ERROR;
    if (g_vxd_api && g_vxd_ready) {
        viosnd_pm_call(g_vxd_api, VIOSND_API_IN_STOP, 0u, 0u, 0u, 0u);
    }
    cl->running = 0u;
    /* Drain all completely-filled buffers in small stack batches, then return any
     * partially-filled current buffer (per Microsoft waveInStop spec). */
    while (total_notified < MAX_PENDING_HDRS) {
        WORD n = pump_in_collect(batch, 8u);
        WORD k;
        if (n == 0u) {
            if (cl->q_count > 0u && cl->q[cl->q_head].filled > 0UL) {
                pending_in_hdr_t *ph = &cl->q[cl->q_head];
                WAVEHDR16 FAR *hdr = ph->lpHdr;
                DWORD glin = ph->is_global ? ph->lin_base : 0UL;
                WORD  lpgs = ph->is_global ? ph->lock_pages : 0u;
                ph->is_global  = 0;
                ph->lock_pages = 0;
                ph->lpHdr      = 0;
                cl->q_head = (WORD)((cl->q_head + 1u) % MAX_PENDING_HDRS);
                cl->q_count--;
                if (glin && lpgs) {
                    viosnd_pm_call(g_vxd_api, VIOSND_API_DEFER_UNLOCK,
                                   VIOSND9_IN_OWNER_SLOT,
                                   (WORD)(glin >> 16), (WORD)(glin & 0xFFFFu), lpgs);
                }
                if (hdr) {
                    hdr->dwFlags &= ~WHDR_INQUEUE;
                    hdr->dwFlags |= WHDR_DONE;
                    batch[n++] = hdr;
                }
            }
            g_in_lock = 0;
            for (k = 0; k < n; k++) {
                if (!cl->in_use || cl->hWave != hw) break;
                notify_in_client(cl, WIM_DATA, (DWORD)batch[k]);
            }
            return MMSYSERR_NOERROR;
        }
        g_in_lock = 0;
        for (k = 0; k < n; k++) {
            if (!cl->in_use || cl->hWave != hw) return MMSYSERR_NOERROR;
            notify_in_client(cl, WIM_DATA, (DWORD)batch[k]);
        }
        total_notified += n;
        if (!cl->in_use || cl->hWave != hw || cl->running) return MMSYSERR_NOERROR;
        if (!drv_try_lock(&g_in_lock)) return MMSYSERR_NOERROR;
    }
    g_in_lock = 0;
    return MMSYSERR_NOERROR;
}

static DWORD wid_reset_client(wavein_client_t *cl) {
    WAVEHDR16 FAR *batch[8];
    UINT hw = cl->hWave;
    WORD rem_to_reset;
    if (!drv_try_lock(&g_in_lock)) return MMSYSERR_ERROR;
    cl->running = 0u;
    if (g_vxd_api && g_vxd_ready) {
        viosnd_pm_call(g_vxd_api, VIOSND_API_IN_RESET, 0u, 0u, 0u, 0u);
    }
    rem_to_reset = cl->q_count;
    while (rem_to_reset > 0u && cl->q_count > 0u) {
        WORD n = 0u, k;
        while (rem_to_reset > 0u && cl->q_count > 0u && n < 8u) {
            pending_in_hdr_t *ph = &cl->q[cl->q_head];
            WAVEHDR16 FAR *hdr = ph->lpHdr;
            ph->is_global  = 0;
            ph->lock_pages = 0;
            ph->lpHdr      = 0;
            cl->q_head = (WORD)((cl->q_head + 1u) % MAX_PENDING_HDRS);
            cl->q_count--;
            rem_to_reset--;
            if (hdr) {
                hdr->dwFlags &= ~WHDR_INQUEUE;
                hdr->dwFlags |= WHDR_DONE;
                batch[n++] = hdr;
            }
        }
        if (cl->q_count == 0u) {
            cl->q_head = 0;
            cl->q_tail = 0;
        }
        g_in_lock = 0;
        for (k = 0; k < n; k++) {
            if (!cl->in_use || cl->hWave != hw) return MMSYSERR_NOERROR;
            notify_in_client(cl, WIM_DATA, (DWORD)batch[k]);
        }
        if (rem_to_reset == 0u || !cl->in_use || cl->hWave != hw || cl->running) return MMSYSERR_NOERROR;
        if (!drv_try_lock(&g_in_lock)) return MMSYSERR_NOERROR;
    }
    g_in_lock = 0;
    return MMSYSERR_NOERROR;
}

DWORD LOADDS FAR PASCAL widMessage(UINT uDeviceID, UINT uMsg, DWORD dwUser, DWORD dwParam1, DWORD dwParam2) {
    wavein_client_t *cl;

    switch (uMsg) {
    case WIDM_INIT:
        init_vxd_link();
        return MMSYSERR_NOERROR;

    case WIDM_GETNUMDEVS:
        return (DWORD)get_wavein_dev_count();

    case WIDM_GETDEVCAPS:
        return wid_get_devcaps(uDeviceID, dwParam1, dwParam2);

    case WIDM_OPEN: {
        WAVEOPENDESC16 FAR *desc = (WAVEOPENDESC16 FAR *)dwParam1;
        PCMWAVEFORMAT16 FAR *wf;
        DWORD res;
        if (uDeviceID >= get_wavein_dev_count()) return MMSYSERR_BADDEVICEID;
        if (!g_vxd_ready) return MMSYSERR_ERROR;
        if (!desc || !desc->lpFormat) return MMSYSERR_INVALPARAM;

        wf = desc->lpFormat;
        if (wf->wFormatTag != WAVE_FORMAT_PCM ||
            (wf->nChannels != 1u && wf->nChannels != 2u) ||
            (wf->wBitsPerSample != 8u && wf->wBitsPerSample != 16u) ||
            wf->nSamplesPerSec < 4000UL || wf->nSamplesPerSec > 48000UL) {
            return WAVERR_BADFORMAT;
        }
        if (dwParam2 & WAVE_FORMAT_QUERY) {
            return MMSYSERR_NOERROR;
        }
        if (!dwUser) return MMSYSERR_INVALPARAM;
        if (g_in_cl.in_use) return MMSYSERR_ALLOCATED;

        res = viosnd_pm_call(g_vxd_api, VIOSND_API_IN_OPEN,
                             (WORD)wf->nSamplesPerSec, wf->nChannels, wf->wBitsPerSample, 0u);
        if ((WORD)(res & 0xFFFFu) != 0u) return MMSYSERR_ALLOCATED;

        if (!drv_try_lock(&g_in_lock)) {
            viosnd_pm_call(g_vxd_api, VIOSND_API_IN_CLOSE, 0u, 0u, 0u, 0u);
            return MMSYSERR_ERROR;
        }
        g_in_cl.running     = 0;
        g_in_cl.hWave       = desc->hWave;
        g_in_cl.dwCallback  = desc->dwCallback;
        g_in_cl.dwInstance  = desc->dwInstance;
        g_in_cl.dwOpenFlags = dwParam2;
        g_in_cl.sample_rate = (WORD)wf->nSamplesPerSec;
        g_in_cl.frame_bytes = (WORD)(wf->nChannels * (wf->wBitsPerSample >> 3));
        g_in_cl.q_head      = 0;
        g_in_cl.q_tail      = 0;
        g_in_cl.q_count     = 0;
        g_in_cl.in_use      = 1;
        g_in_lock           = 0;

        *(LPDWORD)dwUser = 1UL;
        g_in_open = 1u;
        start_timer_if_needed();
        notify_in_client(&g_in_cl, WIM_OPEN, 0UL);
        return MMSYSERR_NOERROR;
    }

    case WIDM_CLOSE: {
        DWORD cb, fl, inst;
        UINT hw;
        cl = get_in_client(dwUser);
        if (!cl) return MMSYSERR_INVALHANDLE;
        if (!drv_try_lock(&g_in_lock)) return WAVERR_STILLPLAYING;
        if (cl->q_count > 0u) {
            g_in_lock = 0;
            return WAVERR_STILLPLAYING;
        }
        cb   = cl->dwCallback;
        fl   = cl->dwOpenFlags;
        hw   = cl->hWave;
        inst = cl->dwInstance;
        cl->running = 0;
        cl->in_use  = 0;
        g_in_lock   = 0;
        if (g_vxd_api && g_vxd_ready) {
            viosnd_pm_call(g_vxd_api, VIOSND_API_IN_CLOSE, 0u, 0u, 0u, 0u);
        }
        g_in_open = 0u;
        stop_timer_if_idle();
        notify_raw(cb, fl, hw, WIM_CLOSE, inst, 0UL);
        return MMSYSERR_NOERROR;
    }

    case WIDM_PREPARE:
    case WIDM_UNPREPARE:
        return MMSYSERR_NOTSUPPORTED; /* Let MMSYSTEM lock/unlock pages automatically */

    case WIDM_ADDBUFFER: {
        WAVEHDR16 FAR *hdr = (WAVEHDR16 FAR *)dwParam1;
        WAVEHDR16 FAR *done_hdrs[8];
        pending_in_hdr_t *ph;
        DWORD sel_base = 0UL, user_lin = 0UL, glin = 0UL, eff_total;
        WORD sel, off, npages = 0u, n_done = 0u, k;
        UINT hw;
        cl = get_in_client(dwUser);
        if (!cl) return MMSYSERR_INVALHANDLE;
        if (!hdr) return MMSYSERR_INVALPARAM;
        if (!g_vxd_api || !g_vxd_ready) return MMSYSERR_ERROR;
        if (!(hdr->dwFlags & WHDR_PREPARED)) return WAVERR_UNPREPARED;
        if (hdr->dwFlags & WHDR_INQUEUE) return WAVERR_STILLPLAYING;
        if (cl->q_count >= MAX_PENDING_HDRS) return MMSYSERR_NOMEM;

        /* Align capture target down to whole PCM frames so rx_read_resampled()
         * can NEVER stall on a trailing sub-frame remainder (e.g. 4410 % 4 = 2)! */
        eff_total = hdr->dwBufferLength;
        if (cl->frame_bytes > 1u) {
            eff_total &= ~(DWORD)(cl->frame_bytes - 1u);
        }
        if (eff_total > 0x00FFF000UL) return MMSYSERR_NOMEM;

        if (eff_total > 0UL) {
            DWORD span, pg_cnt;
            sel = (WORD)((DWORD)hdr->lpData >> 16);
            off = (WORD)((DWORD)hdr->lpData & 0xFFFFu);
            if (sel == 0u) return MMSYSERR_INVALPARAM;
            sel_base = GETSELECTORBASE(sel);
            if (sel_base == 0UL) return MMSYSERR_INVALPARAM;
            user_lin = sel_base + (DWORD)off;
            if (user_lin < 0x10000UL || (user_lin + eff_total) < user_lin) {
                return MMSYSERR_INVALPARAM;
            }
            span = (user_lin & 0xFFFu) + eff_total + 0xFFFu;
            pg_cnt = span >> 12;
            if (pg_cnt == 0UL || pg_cnt > 4096UL) return MMSYSERR_NOMEM;
            npages = (WORD)pg_cnt;
            glin = viosnd_pm_call(g_vxd_api, VIOSND_API_LOCK_BUF,
                                  VIOSND9_IN_OWNER_SLOT,
                                  (WORD)(user_lin >> 16),
                                  (WORD)(user_lin & 0xFFFFu),
                                  npages);
            if (!glin) return MMSYSERR_NOMEM;
        }

        if (!drv_try_lock(&g_in_lock)) {
            if (glin && npages) {
                viosnd_pm_call(g_vxd_api, VIOSND_API_DEFER_UNLOCK,
                               VIOSND9_IN_OWNER_SLOT,
                               (WORD)(glin >> 16), (WORD)(glin & 0xFFFFu), npages);
            }
            return MMSYSERR_ERROR;
        }
        if (!cl->in_use || cl->q_count >= MAX_PENDING_HDRS) {
            g_in_lock = 0;
            if (glin && npages) {
                viosnd_pm_call(g_vxd_api, VIOSND_API_DEFER_UNLOCK,
                               VIOSND9_IN_OWNER_SLOT,
                               (WORD)(glin >> 16), (WORD)(glin & 0xFFFFu), npages);
            }
            return MMSYSERR_NOMEM;
        }

        if (eff_total == 0UL && cl->q_count == 0u) {
            g_in_lock = 0;
            hdr->dwBytesRecorded = 0UL;
            hdr->dwFlags &= ~WHDR_INQUEUE;
            hdr->dwFlags |= WHDR_DONE;
            notify_in_client(cl, WIM_DATA, (DWORD)hdr);
            return MMSYSERR_NOERROR;
        }

        ph = &cl->q[cl->q_tail];
        ph->lpHdr      = hdr;
        ph->lin_base   = glin;
        ph->filled     = 0UL;
        ph->total      = eff_total;
        ph->lock_pages = npages;
        ph->is_global  = (glin && npages) ? 1u : 0u;

        hdr->dwBytesRecorded = 0UL;
        hdr->dwFlags &= ~WHDR_DONE;
        hdr->dwFlags |= WHDR_INQUEUE;

        cl->q_tail = (WORD)((cl->q_tail + 1u) % MAX_PENDING_HDRS);
        cl->q_count++;

        hw = cl->hWave;
        if (cl->running) {
            n_done = pump_in_collect(done_hdrs, 8u);
        }
        g_in_lock = 0;
        for (k = 0; k < n_done; k++) {
            if (!cl->in_use || cl->hWave != hw) break;
            notify_in_client(cl, WIM_DATA, (DWORD)done_hdrs[k]);
        }
        return MMSYSERR_NOERROR;
    }

    case WIDM_START: {
        DWORD res;
        cl = get_in_client(dwUser);
        if (!cl) return MMSYSERR_INVALHANDLE;
        if (!g_vxd_api || !g_vxd_ready) return MMSYSERR_ERROR;
        if (cl->running) return MMSYSERR_NOERROR;
        if (!drv_try_lock(&g_in_lock)) return MMSYSERR_ERROR;
        res = viosnd_pm_call(g_vxd_api, VIOSND_API_IN_START, 0u, 0u, 0u, 0u);
        if ((WORD)(res & 0xFFFFu) != 0u) {
            g_in_lock = 0;
            return MMSYSERR_ERROR;
        }
        cl->running = 1u;
        g_in_lock = 0;
        return MMSYSERR_NOERROR;
    }

    case WIDM_STOP:
        cl = get_in_client(dwUser);
        if (!cl) return MMSYSERR_INVALHANDLE;
        return wid_stop_client(cl);

    case WIDM_RESET:
        cl = get_in_client(dwUser);
        if (!cl) return MMSYSERR_INVALHANDLE;
        return wid_reset_client(cl);

    case WIDM_GETPOS: {
        MMTIME16 FAR *mmt = (MMTIME16 FAR *)dwParam1;
        DWORD recorded = 0UL;
        cl = get_in_client(dwUser);
        if (!cl) return MMSYSERR_INVALHANDLE;
        if (!mmt) return MMSYSERR_INVALPARAM;
        if (!g_vxd_api || !g_vxd_ready) return MMSYSERR_ERROR;
        recorded = viosnd_pm_call(g_vxd_api, VIOSND_API_IN_GETPOS, 0u, 0u, 0u, 0u);
        if (mmt->wType == TIME_SAMPLES && cl->frame_bytes) {
            mmt->u.sample = u32_div(recorded, (DWORD)cl->frame_bytes);
        } else if (mmt->wType == TIME_MS && cl->frame_bytes && cl->sample_rate) {
            DWORD samples = u32_div(recorded, (DWORD)cl->frame_bytes);
            DWORD secs    = u32_div(samples, (DWORD)cl->sample_rate);
            DWORD rem     = samples - u32_mul(secs, (DWORD)cl->sample_rate);
            mmt->u.ms     = u32_mul(secs, 1000UL) + u32_div(u32_mul(rem, 1000UL), (DWORD)cl->sample_rate);
        } else {
            mmt->wType = TIME_BYTES;
            mmt->u.cb  = recorded;
        }
        return MMSYSERR_NOERROR;
    }

    default:
        return MMSYSERR_NOTSUPPORTED;
    }
}
