/*
 * vmmous9.c - Windows 98 SE Native VMOUSE + QEMU vmmouse Absolute + DirectInput VxD
 *
 * Keeps Win98SE's native mouse.drv + VMOUSE.VXD + MSMOUSE.VXD + DINPUT.VXD Ring-0
 * DirectInput stack 100% active (fixing 3DMark2000 "Unable to use mouse" and all
 * DirectInput games) while delivering zero-drift seamless QEMU vmmouse absolute
 * positioning + scroll wheel via vmmous9d.exe (and automatic Ring-0 relative fallback).
 */

#include "vmmous9_ioctl.h"

typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned long  u32;
typedef signed char    s8;
typedef signed short   s16;
typedef signed long    s32;

/* VMM Control Messages */
#define DEVICE_INIT         0x0001u
#define INIT_COMPLETE       0x0002u
#define SYS_VM_INIT         0x0003u
#define SYS_VM_TERMINATE    0x0004u
#define SYSTEM_EXIT         0x0005u
#define SYS_CRITICAL_EXIT   0x0006u
#define W32_DEVICEIOCONTROL 0x0023u

/* DIOC built-in codes */
#define DIOC_OPEN           0u
#define DIOC_CLOSEHANDLE    0xFFFFFFFFu

/* Win32 error codes */
#define WIN32_NO_ERROR            0u
#define WIN32_ERROR_NOT_SUPPORTED 50u
#define WIN32_ERROR_INVALID_PARAM 87u

/* VMD (VMOUSE.VXD) IDs & Services */
#define VMD_DEVICE_ID                  0x000Cu
#define VMD_POST_POINTER_MESSAGE       0x000C0003u
#define VMDAPI_SET_MOUSE_EVENT_CB      0x0003u

/* QEMU / VMware Backdoor vmmouse protocol */
#define VMWARE_CMD_GETVERSION          10u
#define VMWARE_CMD_ABSPOINTER_DATA     39u
#define VMWARE_CMD_ABSPOINTER_STATUS   40u
#define VMWARE_CMD_ABSPOINTER_COMMAND  41u

#define VMWARE_ABS_ENABLE              0x45414552u
#define VMWARE_ABS_DISABLE             0x000000F5u
#define VMWARE_ABS_REQ_RELATIVE        0x4C455252u
#define VMWARE_ABS_REQ_ABSOLUTE        0x53424152u

#define VMWARE_STATUS_ERR_MASK         0xFFFF0000u
#define VMWARE_STATUS_DATA_MASK        0x0000FFFFu

#define VMWARE_DATA_RELATIVE           0x00010000u
#define VMWARE_DATA_BTN_LEFT           0x00000020u
#define VMWARE_DATA_BTN_RIGHT          0x00000010u
#define VMWARE_DATA_BTN_MIDDLE         0x00000008u

#pragma pack(push, 1)
typedef struct {
    u32 Client_EDI;
    u32 Client_ESI;
    u32 Client_EBP;
    u32 Client_res0;
    u32 Client_EBX;
    u32 Client_EDX;
    u32 Client_ECX;
    u32 Client_EAX;
} client_reg_t;

typedef struct {
    u32 Internal1;
    u32 VMHandle;
    u32 Internal2;
    u32 dwIoControlCode;
    u32 lpvInBuffer;
    u32 cbInBuffer;
    u32 lpvOutBuffer;
    u32 cbOutBuffer;
    u32 lpcbBytesReturned;
    u32 lpoOverlapped;
    u32 hDevice;
    u32 tagProcess;
} dioc_params_t;
#pragma pack(pop)

/* ASM thunks & hooks in vmmous9_entry.asm */
extern u32  __cdecl vmm_get_sys_vm(void);
extern u32  __cdecl vmd_get_mouse_owner(void);
extern u32  __cdecl vmm_hook_pm_api(u32 dev_id, u32 handler);
extern int  __cdecl vmm_hook_service(u32 svc_id, u32 hook_proc);
extern void __cdecl vwin32_set_event(u32 r0_event_handle);
extern u32  __cdecl irq_cli_save(void);
extern void __cdecl irq_restore(u32 flags);
extern void __cdecl vmmous_call_prev_post(s32 dx, s32 dy, u32 btn, s32 wheel, u32 pmi);
extern u32  __cdecl vmw_backdoor_eax(u32 cmd, u32 ebx_in);
extern void __cdecl dbg_outb(u8 ch);
extern void __cdecl vmmous_pm_api_hook(void);
extern void __cdecl vmmous_post_hook(void);

/* Shared state referenced by vmmous9_entry.asm */
u32 g_prev_post       = 0;
u32 g_prev_pm_api     = 0;
u32 g_vmmouse_enabled = 0;
u32 g_in_hook         = 0;

/* Internal state */
static u32 g_sys_vm      = 0;
static u32 g_has_vmmouse = 0;
static u32 g_hooked_post = 0;
static u32 g_r0_event    = 0;
static u32 g_daemon_tag  = 0;
static u32 g_daemon_hdev = 0;
static u32 g_last_pmi    = 0;

/* Ring buffer of queued absolute/button/wheel events for vmmous9d.exe */
static vmmous_evt_t g_ring[VMMOUS_RING_MAX];
static u32 g_ring_head        = 0;
static u32 g_ring_tail        = 0;
static u32 g_last_drained_btn = 0;

/* Fallback relative tracking when vmmous9d.exe is not attached */
static u32 g_have_last   = 0;
static u32 g_last_x      = 0;
static u32 g_last_y      = 0;
static s32 g_rem_x       = 0;
static s32 g_rem_y       = 0;

static void dbg_puts(const char *s) {
    while (*s) dbg_outb((u8)*s++);
}

static void dbg_hex(u32 v) {
    static const char hx[] = "0123456789ABCDEF";
    int i;
    dbg_puts("0x");
    for (i = 28; i >= 0; i -= 4) dbg_outb((u8)hx[(v >> i) & 0xFu]);
}

static void vmmouse_drain_queue(void) {
    int guard = 64;
    while (guard-- > 0) {
        u32 st = vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_STATUS, 0u);
        u32 avail = st & VMWARE_STATUS_DATA_MASK;
        if ((st & VMWARE_STATUS_ERR_MASK) == VMWARE_STATUS_ERR_MASK) break;
        if (avail == 0u) break;
        while (avail-- > 0 && guard-- > 0) {
            (void)vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_DATA, 1u);
        }
    }
}

static int vmmouse_probe(void) {
    u32 ver = vmw_backdoor_eax(VMWARE_CMD_GETVERSION, ~0x564D5868u);
    u32 st;
    if (ver > 6u) return 0;
    vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_COMMAND, VMWARE_ABS_DISABLE);
    vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_COMMAND, VMWARE_ABS_ENABLE);
    st = vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_STATUS, 0u);
    vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_COMMAND, VMWARE_ABS_REQ_RELATIVE);
    vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_COMMAND, VMWARE_ABS_DISABLE);
    if ((st & VMWARE_STATUS_ERR_MASK) == VMWARE_STATUS_ERR_MASK) return 0;
    return 1;
}

static int vmmouse_enable_abs(void) {
    u32 st;
    u32 fl;
    int preserved = 0;
    vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_COMMAND, VMWARE_ABS_DISABLE);
    vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_COMMAND, VMWARE_ABS_ENABLE);
    st = vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_STATUS, 0u);
    if ((st & VMWARE_STATUS_ERR_MASK) == VMWARE_STATUS_ERR_MASK) {
        vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_COMMAND, VMWARE_ABS_DISABLE);
        g_vmmouse_enabled = 0;
        return 0;
    }
    vmmouse_drain_queue();
    vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_COMMAND, VMWARE_ABS_REQ_ABSOLUTE);

    fl = irq_cli_save();
    g_have_last = 0;
    g_rem_x = 0;
    g_rem_y = 0;
    if (g_ring_head != g_ring_tail) {
        /* Compact queued ring entries in-place to preserve all button transitions
         * (e.g. a queued button-up before a VMWARE_STATUS_ERR_MASK device reset)
         * while discarding stale pre-reset pure motion. */
        u32 src = g_ring_head;
        u32 dst = g_ring_head;
        u32 prev_btn = g_last_drained_btn;
        while (src != g_ring_tail) {
            u32 btn = g_ring[src].btn;
            if (btn != prev_btn) {
                if (dst != src) {
                    g_ring[dst].ax  = g_ring[src].ax;
                    g_ring[dst].ay  = g_ring[src].ay;
                    g_ring[dst].btn = btn;
                }
                g_ring[dst].wz = 0;
                dst = (dst + 1u) & (VMMOUS_RING_MAX - 1u);
                prev_btn = btn;
            }
            src = (src + 1u) & (VMMOUS_RING_MAX - 1u);
        }
        if (dst == g_ring_head) {
            g_ring_head = 0u;
            g_ring_tail = 0u;
        } else {
            g_ring_tail = dst;
            preserved = 1;
        }
    } else {
        g_ring_head = 0u;
        g_ring_tail = 0u;
    }
    g_vmmouse_enabled = 1;
    irq_restore(fl);

    if (preserved && g_r0_event != 0u) {
        vwin32_set_event(g_r0_event);
    }
    return 1;
}

static void vmmouse_disable_abs(void) {
    u32 fl = irq_cli_save();
    if (g_vmmouse_enabled) {
        vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_COMMAND, VMWARE_ABS_REQ_RELATIVE);
        vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_COMMAND, VMWARE_ABS_DISABLE);
        g_vmmouse_enabled = 0;
        g_have_last = 0;
    }
    irq_restore(fl);
}

/* Push event into lock-free IRQ->R3 ring buffer, coalescing consecutive pure moves */
static void ring_push_irq(u32 ax, u32 ay, u32 btn, s32 wz) {
    u32 fl = irq_cli_save();
    u32 cnt = (g_ring_tail - g_ring_head) & (VMMOUS_RING_MAX - 1u);
    if (cnt > 0u && wz == 0) {
        u32 prev_idx = (g_ring_tail - 1u) & (VMMOUS_RING_MAX - 1u);
        if (g_ring[prev_idx].btn == btn && g_ring[prev_idx].wz == 0) {
            g_ring[prev_idx].ax = ax;
            g_ring[prev_idx].ay = ay;
            irq_restore(fl);
            return;
        }
    }
    if (cnt >= (VMMOUS_RING_MAX - 1u)) {
        /* Drop oldest entry if ring ever filled */
        g_ring_head = (g_ring_head + 1u) & (VMMOUS_RING_MAX - 1u);
    }
    g_ring[g_ring_tail].ax  = ax;
    g_ring[g_ring_tail].ay  = ay;
    g_ring[g_ring_tail].btn = btn;
    g_ring[g_ring_tail].wz  = wz;
    g_ring_tail = (g_ring_tail + 1u) & (VMMOUS_RING_MAX - 1u);
    irq_restore(fl);
}

/* Called from _vmmous_pm_api_hook whenever MOUSE.DRV registers/unregisters USER callback */
void __cdecl vmmous_on_pm_api(u32 vm, client_reg_t *crs) {
    u32 fn;
    (void)vm;
    if (!crs) return;
    fn = crs->Client_EAX & 0xFFFFu;
    if (fn == VMDAPI_SET_MOUSE_EVENT_CB) {
        u32 seg = crs->Client_ECX & 0xFFFFu;
        if (seg != 0u && g_has_vmmouse && g_hooked_post && g_prev_pm_api) {
            if (vmmouse_enable_abs()) {
                dbg_puts("[vmmous9] GUI mouse active -> vmmouse ABS + Ring-0 DirectInput ON!\r\n");
            }
        } else if (seg == 0u) {
            vmmouse_disable_abs();
        }
    }
}

/* Called from _vmmous_post_hook on PS/2 IRQ 12 when QEMU vmmouse wakes us up */
void __cdecl vmmous_handle_irq(u32 pmi) {
    int guard = 32;
    int queued = 0;

    g_last_pmi = pmi;

    while (guard-- > 0) {
        u32 st = vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_STATUS, 0u);
        u32 avail;
        u32 vstatus, vx, vy, vz;
        u32 btn = 0;
        s32 wz;

        if ((st & VMWARE_STATUS_ERR_MASK) == VMWARE_STATUS_ERR_MASK) {
            if (!vmmouse_enable_abs() && g_ring_head != g_ring_tail) {
                queued = 1;
            } else {
                queued = 0; /* vmmouse_enable_abs() already signaled if button events were preserved */
            }
            break;
        }
        avail = st & VMWARE_STATUS_DATA_MASK;
        if (avail < 4u) break;

        /* Read 4 words one-at-a-time via EAX (100% immune to KVM EBX/ECX/EDX loss) */
        vstatus = vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_DATA, 1u);
        vx      = vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_DATA, 1u);
        vy      = vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_DATA, 1u);
        vz      = vmw_backdoor_eax(VMWARE_CMD_ABSPOINTER_DATA, 1u);

        /* Exact Win98SE VMOUSE.VXD AL bitmask (verified in VMOUSE.VXD):
         *   0x20 = Left, 0x10 = Right, 0x04 = Middle, 0x01 = IntelliMouse wheel flag */
        if (vstatus & VMWARE_DATA_BTN_LEFT)   btn |= 0x20u;
        if (vstatus & VMWARE_DATA_BTN_RIGHT)  btn |= 0x10u;
        if (vstatus & VMWARE_DATA_BTN_MIDDLE) btn |= 0x04u;

        /* QEMU vmmouse z: -1=wheel up, +1=wheel down -> Win98 VMOUSE CX: +1=up, -1=down */
        wz = -(s32)(s8)(vz & 0xFFu);

        if (vstatus & VMWARE_DATA_RELATIVE) {
            s32 dx = (s32)(s16)(vx & 0xFFFFu);
            s32 dy = (s32)(s16)(vy & 0xFFFFu);
            u32 al = btn | ((wz != 0) ? 0x01u : 0u);
            g_have_last = 0;
            vmmous_call_prev_post(dx, dy, al, wz, pmi);
        } else if (g_r0_event != 0u) {
            /* Seamless daemon mode: queue event cleanly for vmmous9d.exe */
            ring_push_irq(vx & 0xFFFFu, vy & 0xFFFFu, btn, wz);
            queued = 1;
        } else {
            /* Safe fallback before vmmous9d.exe connects: smooth relative via VMOUSE */
            u32 ax = vx & 0xFFFFu;
            u32 ay = vy & 0xFFFFu;
            s32 dx = 0, dy = 0;
            u32 al = btn | ((wz != 0) ? 0x01u : 0u);
            if (g_have_last) {
                s32 tot_x = ((s32)ax - (s32)g_last_x) + g_rem_x;
                s32 tot_y = ((s32)ay - (s32)g_last_y) + g_rem_y;
                dx = tot_x / 64;
                dy = tot_y / 64;
                g_rem_x = tot_x - dx * 64;
                g_rem_y = tot_y - dy * 64;
            }
            g_last_x = ax;
            g_last_y = ay;
            g_have_last = 1u;
            vmmous_call_prev_post(dx, dy, al, wz, pmi);
        }
    }

    if (queued && g_r0_event != 0u) {
        vwin32_set_event(g_r0_event);
    }
}

static u32 vmmous_ioctl(dioc_params_t *dp) {
    u32 code;
    if (!dp) return WIN32_ERROR_INVALID_PARAM;
    code = dp->dwIoControlCode;

    if (code == DIOC_OPEN) {
        return WIN32_NO_ERROR;
    }
    if (code == DIOC_CLOSEHANDLE) {
        if (g_r0_event != 0u &&
            dp->tagProcess == g_daemon_tag && dp->hDevice == g_daemon_hdev) {
            u32 fl = irq_cli_save();
            g_r0_event = 0u;
            g_daemon_tag = 0u;
            g_daemon_hdev = 0u;
            g_ring_head = 0u;
            g_ring_tail = 0u;
            g_last_drained_btn = 0u;
            g_have_last = 0u;
            irq_restore(fl);
            dbg_puts("[vmmous9] Daemon disconnected (fallback relative active)\r\n");
        }
        return WIN32_NO_ERROR;
    }

    switch (code) {
    case IOCTL_VMMOUS_REGISTER: {
        u32 ev, fl;
        if (!dp->lpvInBuffer || dp->cbInBuffer < sizeof(u32))
            return WIN32_ERROR_INVALID_PARAM;
        ev = *(const u32 *)dp->lpvInBuffer;
        fl = irq_cli_save();
        g_r0_event = ev;
        g_daemon_tag = dp->tagProcess;
        g_daemon_hdev = dp->hDevice;
        g_ring_head = 0u;
        g_ring_tail = 0u;
        g_last_drained_btn = 0u;
        irq_restore(fl);
        dbg_puts("[vmmous9] Seamless daemon registered (r0_ev="); dbg_hex(ev); dbg_puts(")\r\n");
        /* Pre-snap _VWIN32_SetWin32Event (0x002A000E) at task time (IF=1) before IRQ 12 fires! */
        if (ev != 0u) vwin32_set_event(ev);
        if (dp->lpcbBytesReturned) *(u32 *)dp->lpcbBytesReturned = 0u;
        return WIN32_NO_ERROR;
    }

    case IOCTL_VMMOUS_DRAIN: {
        static vmmous_evt_t s_drain_tmp[VMMOUS_RING_MAX];
        vmmous_drain_out_t *out;
        u32 n = 0, i, fl;
        if (!dp->lpvOutBuffer || dp->cbOutBuffer < sizeof(vmmous_drain_out_t))
            return WIN32_ERROR_INVALID_PARAM;
        out = (vmmous_drain_out_t *)dp->lpvOutBuffer;
        /* Drain into locked Ring-0 buffer under CLI; NEVER touch pageable Ring-3 memory with IF=0! */
        fl = irq_cli_save();
        while (g_ring_head != g_ring_tail && n < VMMOUS_RING_MAX) {
            s_drain_tmp[n] = g_ring[g_ring_head];
            g_last_drained_btn = s_drain_tmp[n].btn;
            n++;
            g_ring_head = (g_ring_head + 1u) & (VMMOUS_RING_MAX - 1u);
        }
        irq_restore(fl);
        for (i = 0; i < n; i++) {
            out->evts[i] = s_drain_tmp[i];
        }
        out->count = n;
        out->is_sys_vm = (vmd_get_mouse_owner() == g_sys_vm) ? 1u : 0u;
        if (dp->lpcbBytesReturned) *(u32 *)dp->lpcbBytesReturned = sizeof(vmmous_drain_out_t);
        return WIN32_NO_ERROR;
    }

    case IOCTL_VMMOUS_POST_REL: {
        const vmmous_rel_in_t *in;
        s32 dx, dy, wheel;
        u32 btn, pmi;
        if (!dp->lpvInBuffer || dp->cbInBuffer < sizeof(vmmous_rel_in_t))
            return WIN32_ERROR_INVALID_PARAM;
        if (!g_prev_post)
            return WIN32_ERROR_NOT_SUPPORTED;
        /* NOTE: On Win98SE, MSMOUSE.VXD legitimately passes EDX (pMI) = 0 for the primary PS/2 mouse! */
        pmi   = g_last_pmi;
        in    = (const vmmous_rel_in_t *)dp->lpvInBuffer;
        dx    = in->dx;
        dy    = in->dy;
        btn   = in->btn;
        wheel = in->wheel;
        vmmous_call_prev_post(dx, dy, btn, wheel, pmi);
        if (dp->lpcbBytesReturned) *(u32 *)dp->lpcbBytesReturned = 0u;
        return WIN32_NO_ERROR;
    }

    default:
        return WIN32_ERROR_NOT_SUPPORTED;
    }
}

u32 __cdecl vmmous_control(u32 msg, u32 vm, u32 esi_arg, u32 edx_arg) {
    (void)vm; (void)edx_arg;
    switch (msg) {
    case DEVICE_INIT:
        g_sys_vm = vmm_get_sys_vm();
        g_has_vmmouse = (u32)vmmouse_probe();
        dbg_puts("[vmmous9] === Win98SE Native VMOUSE + vmmouse VxD Init (vmw=");
        dbg_outb(g_has_vmmouse ? '1' : '0');
        dbg_puts(") ===\r\n");
        if (g_has_vmmouse) {
            g_prev_pm_api = vmm_hook_pm_api(VMD_DEVICE_ID, (u32)vmmous_pm_api_hook);
            if (g_prev_pm_api) {
                dbg_puts("[vmmous9] Hooked VMD PM API (prev="); dbg_hex(g_prev_pm_api); dbg_puts(")\r\n");
            }
            if (vmm_hook_service(VMD_POST_POINTER_MESSAGE, (u32)vmmous_post_hook)) {
                g_hooked_post = 1u;
                dbg_puts("[vmmous9] Hooked VMD_Post_Pointer_Message (prev="); dbg_hex(g_prev_post); dbg_puts(")\r\n");
            } else {
                g_hooked_post = 0u;
                dbg_puts("[vmmous9] WARNING: Hook VMD_Post_Pointer_Message failed!\r\n");
            }
        }
        return 0;

    case W32_DEVICEIOCONTROL:
        return vmmous_ioctl((dioc_params_t *)esi_arg);

    case SYS_VM_TERMINATE:
    case SYSTEM_EXIT:
    case SYS_CRITICAL_EXIT:
        g_r0_event = 0u;
        vmmouse_disable_abs();
        return 0;

    default:
        return 0;
    }
}
