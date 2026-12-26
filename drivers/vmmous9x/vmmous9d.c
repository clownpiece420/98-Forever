/*
 * vmmous9d.c - Zero-polling seamless absolute pointer companion for VMMOUS9.VXD
 *
 * Wakes instantaneously via _VWIN32_SetWin32Event on every QEMU vmmouse packet:
 *   1. Feeds Win98 acceleration-compensated relative (dx, dy) to VMOUSE/DINPUT.VXD
 *      via VMMOUS9.VXD (so DirectInput & fullscreen games get true Ring-0 deltas)
 *   2. Snaps the Win98 desktop pointer to exact (0..65535) host coords via
 *      mouse_event(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE, ax, ay, 0, 0)
 *   3. Fires button transitions & scroll wheel via VMD_Post_Pointer_Message AFTER
 *      snapping, guaranteeing 100% pixel-accurate clicks + native DirectInput!
 */

#include <windows.h>
#include <stdlib.h>
#include "vmmous9_ioctl.h"

/* Zero-Latency IVSHMEM Raw Relative FPS Mouse Page (#44, mapped via \\.\VIOGPU9 IOCTL 0x30) */
#define IOCTL_VIOGPU_MAP_PORTAL_SHM 0x30u
#define VMMOUS_SHM_OFFSET           0x00F03000u
#define VMMOUS_SHM_MAGIC            0x564D524Du

#pragma pack(push, 1)
typedef struct {
    DWORD linear_addr;
    DWORD size_bytes;
    DWORD phys_addr;
    DWORD pci_bdf;
} viogpu_portal_shm_t;

typedef struct {
    volatile DWORD magic;
    volatile DWORD version;
    volatile DWORD rel_active;
    volatile DWORD seq;
    volatile LONG  accum_dx;
    volatile LONG  accum_dy;
    volatile DWORD reserved[2];
} vmmous_rel_shm_t;
#pragma pack(pop)

static volatile vmmous_rel_shm_t *map_vmmous_rel_shm(HANDLE *out_gpu) {
    HANDLE hGpu = CreateFileA("\\\\.\\VIOGPU9", 0, 0, NULL, 0, 0, NULL);
    if (hGpu == INVALID_HANDLE_VALUE) {
        hGpu = CreateFileA("\\\\.\\VIOGPU9.VXD", 0, 0, NULL, 0, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    }
    if (hGpu == INVALID_HANDLE_VALUE) return NULL;

    viogpu_portal_shm_t info;
    DWORD br = 0;
    info.linear_addr = 0;
    info.size_bytes  = 0;
    info.phys_addr   = 0;
    info.pci_bdf     = 0;
    if (!DeviceIoControl(hGpu, IOCTL_VIOGPU_MAP_PORTAL_SHM, NULL, 0,
                         &info, sizeof(info), &br, NULL) ||
        info.linear_addr == 0 || info.size_bytes < (VMMOUS_SHM_OFFSET + 4096u)) {
        CloseHandle(hGpu);
        return NULL;
    }
    *out_gpu = hGpu;
    return (volatile vmmous_rel_shm_t *)(info.linear_addr + VMMOUS_SHM_OFFSET);
}

typedef HANDLE (WINAPI *PFN_OpenVxDHandle)(HANDLE);
typedef DWORD  (WINAPI *PFN_RegisterServiceProcess)(DWORD, DWORD);
typedef UINT   (WINAPI *pfn_timePeriod_t)(UINT);

typedef struct {
    DWORD            prev_rel_epoch;
    int              have_pos;
    DWORD            last_accum_dx;
    DWORD            last_accum_dy;
    BOOL             timer_boosted;
    pfn_timePeriod_t pTimeBeginPeriod;
    pfn_timePeriod_t pTimeEndPeriod;
} rel_mode_state_t;

static BOOL read_rel_shm_accum(volatile vmmous_rel_shm_t *shm,
                               DWORD *out_dx, DWORD *out_dy, DWORD *out_epoch) {
    int tries;
    if (!shm) return FALSE;
    for (tries = 0; tries < 64; tries++) {
        DWORD s1 = shm->seq;
        DWORD dx, dy, epoch, s2;
        if (s1 & 1u) {
            __asm__ __volatile__("pause");
            continue;
        }
        __asm__ __volatile__("" ::: "memory");
        dx    = (DWORD)shm->accum_dx;
        dy    = (DWORD)shm->accum_dy;
        epoch = shm->reserved[0];
        __asm__ __volatile__("" ::: "memory");
        s2 = shm->seq;
        if (s1 == s2) {
            *out_dx    = dx;
            *out_dy    = dy;
            *out_epoch = epoch;
            return TRUE;
        }
        __asm__ __volatile__("pause");
    }
    return FALSE;
}

static int sync_rel_mode(volatile vmmous_rel_shm_t *rel_shm, rel_mode_state_t *st) {
    DWORD cur_epoch = 0u;
    int cur_active;
    int prev_active = (st->prev_rel_epoch != 0u) ? 1 : 0;

    if (rel_shm && rel_shm->magic == VMMOUS_SHM_MAGIC) {
        cur_epoch = rel_shm->rel_active;
        __asm__ __volatile__("" ::: "memory");
    }
    cur_active = (cur_epoch != 0u) ? 1 : 0;

    if (cur_active && !prev_active) {
        if (!st->timer_boosted && st->pTimeBeginPeriod && st->pTimeEndPeriod) {
            if (st->pTimeBeginPeriod(1u) == 0u) {
                st->timer_boosted = TRUE;
            }
        }
    } else if (!cur_active && prev_active) {
        st->have_pos = 0;
        if (st->timer_boosted && st->pTimeEndPeriod) {
            st->pTimeEndPeriod(1u);
            st->timer_boosted = FALSE;
        }
    }

    if (cur_epoch != st->prev_rel_epoch) {
        /* Host zeroes accum_dx/accum_dy and writes reserved[0]=epoch under seqlock
         * BEFORE publishing rel_active=epoch (and pokes QEMU mouse to wake hEvent).
         * Reset baseline on ANY epoch change (including rapid 1->0->1 toggles!). */
        st->last_accum_dx  = 0u;
        st->last_accum_dy  = 0u;
        st->prev_rel_epoch = cur_epoch;
    }
    return cur_active;
}

static void compensate_accel(LONG *pdx, LONG *pdy) {
    int aMouse[3];
    LONG ax = *pdx < 0 ? -*pdx : *pdx;
    LONG ay = *pdy < 0 ? -*pdy : *pdy;
    LONG m = ax > ay ? ax : ay;
    LONG limit;

    if (!SystemParametersInfoA(SPI_GETMOUSE, 0, aMouse, 0) || !aMouse[2] || m <= aMouse[0])
        return;

    if (aMouse[2] >= 2 && (m / 4) > aMouse[0] && (m / 4) > aMouse[1]) {
        *pdx /= 4;
        *pdy /= 4;
        return;
    }
    if ((m / 2) > aMouse[0] && (aMouse[2] < 2 || (m / 2) <= aMouse[1])) {
        *pdx /= 2;
        *pdy /= 2;
        return;
    }
    limit = aMouse[0];
    if (aMouse[2] >= 2 && aMouse[1] > aMouse[0] && 2 * (LONG)aMouse[1] <= m)
        limit = aMouse[1];
    if (m > 0) {
        *pdx = MulDiv(*pdx, limit, m);
        *pdy = MulDiv(*pdy, limit, m);
    }
}

static DWORD run_daemon(void) {
    HANDLE hMutex, hVxD, hEvent, hR0Ev;
    HANDLE hGpu = INVALID_HANDLE_VALUE;
    HMODULE hWinmm = NULL;
    volatile vmmous_rel_shm_t *rel_shm = NULL;
    rel_mode_state_t rms;
    DWORD last_shm_try = 0;
    HMODULE hK32;
    PFN_OpenVxDHandle pOpenVxDHandle;
    PFN_RegisterServiceProcess pRegSvc;
    DWORD br = 0;
    vmmous_drain_out_t out;
    DWORD last_ax = 0, last_ay = 0, last_btn = 0;
    LONG last_xPx = 0, last_yPx = 0;
    int last_cx = 0, last_cy = 0;
    int retry;

    rms.prev_rel_epoch   = 0u;
    rms.have_pos         = 0;
    rms.last_accum_dx    = 0u;
    rms.last_accum_dy    = 0u;
    rms.timer_boosted    = FALSE;
    rms.pTimeBeginPeriod = NULL;
    rms.pTimeEndPeriod   = NULL;

    hMutex = CreateMutexA(NULL, TRUE, "VMMOUS9D_SINGLETON");
    if (!hMutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (hMutex) CloseHandle(hMutex);
        return 0;
    }

    hK32 = GetModuleHandleA("KERNEL32.DLL");
    pRegSvc = (PFN_RegisterServiceProcess)(void *)GetProcAddress(hK32, "RegisterServiceProcess");
    if (pRegSvc) pRegSvc(0, 1); /* Hide from Ctrl+Alt+Del & allow instant Win98 shutdown */

    pOpenVxDHandle = (PFN_OpenVxDHandle)(void *)GetProcAddress(hK32, "OpenVxDHandle");
    if (!pOpenVxDHandle) {
        CloseHandle(hMutex);
        return 1;
    }

    hVxD = INVALID_HANDLE_VALUE;
    for (retry = 0; retry < 20; retry++) {
        hVxD = CreateFileA(VMMOUS9_DEV_NAME, 0, 0, NULL, 0, 0, NULL);
        if (hVxD != INVALID_HANDLE_VALUE) break;
        Sleep(250);
    }
    if (hVxD == INVALID_HANDLE_VALUE) {
        CloseHandle(hMutex);
        return 2;
    }

    hEvent = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (!hEvent) {
        CloseHandle(hVxD);
        CloseHandle(hMutex);
        return 3;
    }

    hR0Ev = pOpenVxDHandle(hEvent);
    if (!hR0Ev) {
        CloseHandle(hEvent);
        CloseHandle(hVxD);
        CloseHandle(hMutex);
        return 4;
    }

    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

    {
        DWORD r0 = (DWORD)hR0Ev;
        if (!DeviceIoControl(hVxD, IOCTL_VMMOUS_REGISTER, &r0, sizeof(r0), NULL, 0, &br, NULL)) {
            CloseHandle(hEvent);
            CloseHandle(hVxD);
            CloseHandle(hMutex);
            return 5;
        }
    }

    /* Dynamically resolve winmm timer resolution APIs (graceful no-op in Safe Mode) */
    hWinmm = LoadLibraryA("winmm.dll");
    if (hWinmm) {
        rms.pTimeBeginPeriod = (pfn_timePeriod_t)(void *)GetProcAddress(hWinmm, "timeBeginPeriod");
        rms.pTimeEndPeriod   = (pfn_timePeriod_t)(void *)GetProcAddress(hWinmm, "timeEndPeriod");
        if (!rms.pTimeBeginPeriod || !rms.pTimeEndPeriod) {
            rms.pTimeBeginPeriod = NULL;
            rms.pTimeEndPeriod   = NULL;
        }
    }

    rel_shm = map_vmmous_rel_shm(&hGpu);
    last_shm_try = GetTickCount();

    for (;;) {
        int rel_mode;
        DWORD wr;

        if (!rel_shm) {
            DWORD now = GetTickCount();
            if ((now - last_shm_try) >= 2000u) {
                last_shm_try = now;
                rel_shm = map_vmmous_rel_shm(&hGpu);
            }
        }

        rel_mode = sync_rel_mode(rel_shm, &rms);

        wr = WaitForSingleObject(hEvent, rel_mode ? 2u : 500u);
        if (wr == WAIT_FAILED) break;

        /* Re-sync immediately after wakeup: catches host 0->1 poke on the exact
         * waking iteration so the poke is not treated as an abs move and zero
         * initial relative motion is delayed or dropped. */
        rel_mode = sync_rel_mode(rel_shm, &rms);

        /* Drain IOCTL_VMMOUS_DRAIN FIRST so last_btn is up-to-date and any
         * button/wheel transitions are posted before relative motion! */
        if (!DeviceIoControl(hVxD, IOCTL_VMMOUS_DRAIN, NULL, 0, &out, sizeof(out), &br, NULL))
            break;

        if (out.count > 0) {
            int cx = 640, cy = 480;
            unsigned long i;
            if (!rel_mode) {
                cx = GetSystemMetrics(SM_CXSCREEN);
                cy = GetSystemMetrics(SM_CYSCREEN);
                if (cx <= 0) cx = 640;
                if (cy <= 0) cy = 480;
            }

            for (i = 0; i < out.count; i++) {
                DWORD ax  = out.evts[i].ax;
                DWORD ay  = out.evts[i].ay;
                DWORD btn = out.evts[i].btn;
                LONG  wz  = out.evts[i].wz;

                if (!rel_mode) {
                    /* QEMU ui-dbus passes max_in=w (not w-1) into qemu_input_queue_abs ->
                     * vmmouse emits ax = floor(floor(gx * 32767 / cx) * 65535 / 32767).
                     * Recover exact pixel index with half-step rounding, then remap to Win98's
                     * 0..65535 absolute space via ceil(xPx * 65535 / (cx - 1)) so every pixel
                     * 0..(cx-1) lands with 0 px error across all resolutions. */
                    if (ax > 65535u) ax = 65535u;
                    if (ay > 65535u) ay = 65535u;
                    LONG xPx = (LONG)((ax * (DWORD)cx + 32767u) / 65535u);
                    LONG yPx = (LONG)((ay * (DWORD)cy + 32767u) / 65535u);
                    if (xPx >= cx) xPx = cx - 1;
                    if (yPx >= cy) yPx = cy - 1;
                    int moved = (!rms.have_pos || ax != last_ax || ay != last_ay ||
                                 cx != last_cx || cy != last_cy);
                    if (moved) {
                        if (rms.have_pos && cx == last_cx && cy == last_cy) {
                            LONG dx = xPx - last_xPx;
                            LONG dy = yPx - last_yPx;
                            if (dx != 0 || dy != 0) {
                                vmmous_rel_in_t rel;
                                compensate_accel(&dx, &dy);
                                rel.dx    = dx;
                                rel.dy    = dy;
                                rel.btn   = last_btn;
                                rel.wheel = 0;
                                DeviceIoControl(hVxD, IOCTL_VMMOUS_POST_REL, &rel, sizeof(rel), NULL, 0, &br, NULL);
                            }
                        }
                        if (out.is_sys_vm) {
                            DWORD ax_win = (cx > 1) ? (((DWORD)xPx * 65535u + (DWORD)(cx - 2)) / (DWORD)(cx - 1)) : 0u;
                            DWORD ay_win = (cy > 1) ? (((DWORD)yPx * 65535u + (DWORD)(cy - 2)) / (DWORD)(cy - 1)) : 0u;
                            if (ax_win > 65535u) ax_win = 65535u;
                            if (ay_win > 65535u) ay_win = 65535u;
                            mouse_event(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE, ax_win, ay_win, 0, 0);
                        }
                        last_ax  = ax;
                        last_ay  = ay;
                        last_xPx = xPx;
                        last_yPx = yPx;
                        last_cx  = cx;
                        last_cy  = cy;
                        rms.have_pos = 1;
                    }
                }

                if (btn != last_btn || wz != 0) {
                    vmmous_rel_in_t rel;
                    rel.dx    = 0;
                    rel.dy    = 0;
                    rel.btn   = btn | (wz != 0 ? 0x01u : 0u);
                    rel.wheel = wz;
                    DeviceIoControl(hVxD, IOCTL_VMMOUS_POST_REL, &rel, sizeof(rel), NULL, 0, &br, NULL);
                    last_btn = btn;
                }
            }
        }

        if (rel_mode && rel_shm && rel_shm->magic == VMMOUS_SHM_MAGIC && rel_shm->rel_active != 0u) {
            DWORD cur_dx = 0u, cur_dy = 0u, shm_epoch = 0u;
            __asm__ __volatile__("" ::: "memory");
            if (read_rel_shm_accum(rel_shm, &cur_dx, &cur_dy, &shm_epoch) && shm_epoch != 0u) {
                LONG rem_x, rem_y;
                if (shm_epoch != rms.prev_rel_epoch) {
                    rms.last_accum_dx  = 0u;
                    rms.last_accum_dy  = 0u;
                    rms.prev_rel_epoch = shm_epoch;
                }
                rem_x = (LONG)(cur_dx - rms.last_accum_dx);
                rem_y = (LONG)(cur_dy - rms.last_accum_dy);
                rms.last_accum_dx = cur_dx;
                rms.last_accum_dy = cur_dy;
                while (rem_x != 0 || rem_y != 0) {
                    vmmous_rel_in_t rel;
                    LONG step_x = rem_x > 120 ? 120 : (rem_x < -120 ? -120 : rem_x);
                    LONG step_y = rem_y > 120 ? 120 : (rem_y < -120 ? -120 : rem_y);
                    rel.dx    = step_x;
                    rel.dy    = step_y;
                    rel.btn   = last_btn;
                    rel.wheel = 0;
                    DeviceIoControl(hVxD, IOCTL_VMMOUS_POST_REL, &rel, sizeof(rel), NULL, 0, &br, NULL);
                    rem_x -= step_x;
                    rem_y -= step_y;
                }
            }
        }
    }

    if (rms.timer_boosted && rms.pTimeEndPeriod) {
        rms.pTimeEndPeriod(1u);
        rms.timer_boosted = FALSE;
    }
    if (hWinmm) FreeLibrary(hWinmm);
    if (hGpu != INVALID_HANDLE_VALUE) CloseHandle(hGpu);

    CloseHandle(hEvent);
    CloseHandle(hVxD);
    CloseHandle(hMutex);
    return 0;
}

void WINAPI WinMainCRTStartup(void) {
    ExitProcess(run_daemon());
}
