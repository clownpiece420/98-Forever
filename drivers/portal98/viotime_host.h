/*
 * viotime_host.h - Host Invariant-TSC Calibration Publisher for Win98SE VTD Accelerator
 *
 * Calibrates the host CPU's Invariant TSC against CLOCK_MONOTONIC_RAW and publishes
 * exact 1,193,180 Hz fixed-point (mult, shift) parameters into IVSHMEM BAR2 +0x00F04000
 * ('TSC9') so viogpu9.vxd can accelerate Win98 SE's VTD_Get_Real_Time (0x00050007 /
 * QueryPerformanceCounter) via zero-VMEXIT Ring-0 RDTSC.
 */
#ifndef VIOTIME_HOST_H
#define VIOTIME_HOST_H

#include <errno.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(__i386__) || defined(__x86_64__)
#include <cpuid.h>
#include <x86intrin.h>
#endif
#include "stage3_ipc.h"

static inline uint64_t viotime_mono_raw_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

#if defined(__i386__) || defined(__x86_64__)
/* Preemption-immune (CLOCK_MONOTONIC_RAW, RDTSC) pair sampler (<1 us bracket). */
static inline int viotime_sample_pair(uint64_t *out_ns, uint64_t *out_tsc) {
    uint64_t best_dt  = UINT64_MAX;
    uint64_t best_ns  = 0;
    uint64_t best_tsc = 0;
    for (int i = 0; i < 16; i++) {
        uint64_t t_a = viotime_mono_raw_ns();
        uint64_t c   = __rdtsc();
        uint64_t t_b = viotime_mono_raw_ns();
        uint64_t dt  = (t_b >= t_a) ? (t_b - t_a) : UINT64_MAX;
        if (dt < best_dt) {
            best_dt  = dt;
            best_ns  = t_a + (dt >> 1);
            best_tsc = c;
            if (dt < 1000ULL) break; /* <1 us bracket => zero scheduler preemption */
        }
    }
    if (best_dt > 50000ULL) return 0; /* >50 us skew => retry */
    *out_ns  = best_ns;
    *out_tsc = best_tsc;
    return 1;
}
#endif

static inline void viotime_publish_shm(volatile viotime_shm_t *vt, const char *tag) {
    if (!vt) return;

    /* CIRNO-9 BIOS toggle: WIN98_VTD_TSC=pit publishes a sticky disabled marker
     * (version=1, flags=0, magic='TSC9') so subsequent helper restarts stay on PIT! */
    const char *tsc_mode = getenv("WIN98_VTD_TSC");
    if (tsc_mode && (strcmp(tsc_mode, "pit") == 0 || strcmp(tsc_mode, "off") == 0 || strcmp(tsc_mode, "0") == 0)) {
        __atomic_store_n(&vt->magic, 0u, __ATOMIC_RELEASE);
        memset((void *)vt, 0, sizeof(*vt));
        __atomic_store_n(&vt->version, VIOTIME_SHM_VERSION, __ATOMIC_RELAXED);
        __atomic_store_n(&vt->flags,   0u,                  __ATOMIC_RELAXED);
        __atomic_store_n(&vt->magic,   VIOTIME_SHM_MAGIC,   __ATOMIC_RELEASE);
        fprintf(stderr, "[%s] WIN98_VTD_TSC=%s -> TSC9 disabled (sticky); Win98 VTD stays on legacy PIT\n",
                tag ? tag : "viotime", tsc_mode);
        return;
    }

    uint32_t cur_magic = __atomic_load_n(&vt->magic, __ATOMIC_ACQUIRE);
    uint32_t cur_ver   = __atomic_load_n(&vt->version, __ATOMIC_RELAXED);
    if (cur_magic == VIOTIME_SHM_MAGIC && cur_ver == VIOTIME_SHM_VERSION) {
        return;
    }

    __atomic_store_n(&vt->magic, 0u, __ATOMIC_RELEASE);
    memset((void *)vt, 0, sizeof(*vt));

#if defined(__i386__) || defined(__x86_64__)
    unsigned int a = 0, b = 0, c = 0, d = 0;
    unsigned int max_ext = __get_cpuid_max(0x80000000u, NULL);
    int invtsc = 0;
    if (max_ext >= 0x80000007u) {
        __get_cpuid(0x80000007u, &a, &b, &c, &d);
        invtsc = (int)((d >> 8) & 1u);
    }
    if (!invtsc) {
        __atomic_store_n(&vt->version, VIOTIME_SHM_VERSION, __ATOMIC_RELAXED);
        __atomic_store_n(&vt->flags,   0u,                  __ATOMIC_RELAXED);
        __atomic_store_n(&vt->magic,   VIOTIME_SHM_MAGIC,   __ATOMIC_RELEASE);
        fprintf(stderr, "[%s] Host CPU lacks Invariant TSC (CPUID 80000007h EDX.8=0); Win98 VTD stays on PIT\n",
                tag ? tag : "viotime");
        return;
    }

    uint64_t tsc_hz = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        uint64_t t0 = 0, c0 = 0, t1 = 0, c1 = 0;
        sched_yield();
        if (!viotime_sample_pair(&t0, &c0)) continue;
        struct timespec req = { 0, 50000000L }; /* 50 ms -> <20 ppm guaranteed */
        while (nanosleep(&req, &req) == -1 && errno == EINTR) {}
        if (!viotime_sample_pair(&t1, &c1)) continue;
        if (t1 > t0 + 25000000ULL && c1 > c0) {
            __uint128_t num = (__uint128_t)(c1 - c0) * 1000000000ULL + (t1 - t0) / 2u;
            uint64_t hz = (uint64_t)(num / (t1 - t0));
            if (hz >= 100000000ULL && hz <= 20000000000ULL) {
                tsc_hz = hz;
                break;
            }
        }
    }

    if (tsc_hz == 0) {
        fprintf(stderr, "[%s] WARN: Host TSC calibration failed; Win98 VTD stays on PIT\n",
                tag ? tag : "viotime");
        return;
    }

    /* Compute 31-bit fixed-point (mult, shift) so mult in [2^30, 2^31-1] and shift in [32, 48] */
    const uint32_t qpc_freq = VIOTIME_QPC_FREQ_HZ;
    uint32_t shift = 48u;
    uint32_t mult = 0u;
    while (shift >= 32u) {
        __uint128_t num = ((__uint128_t)qpc_freq << shift) + (tsc_hz / 2u);
        uint64_t q = (uint64_t)(num / tsc_hz);
        if (q >= 0x40000000ULL && q <= 0x7FFFFFFFULL) {
            mult = (uint32_t)q;
            break;
        }
        if (shift == 32u) break;
        shift--;
    }
    if (mult == 0u) {
        fprintf(stderr, "[%s] WARN: Host TSC freq %llu Hz out of fixed-point range\n",
                tag ? tag : "viotime", (unsigned long long)tsc_hz);
        return;
    }

    __atomic_store_n(&vt->version,   VIOTIME_SHM_VERSION, __ATOMIC_RELAXED);
    __atomic_store_n(&vt->flags,     VIOTIME_FLAG_INVARIANT | VIOTIME_FLAG_CALIBRATED, __ATOMIC_RELAXED);
    __atomic_store_n(&vt->qpc_freq,  qpc_freq, __ATOMIC_RELAXED);
    __atomic_store_n(&vt->tsc_hz_lo, (uint32_t)(tsc_hz & 0xFFFFFFFFULL), __ATOMIC_RELAXED);
    __atomic_store_n(&vt->tsc_hz_hi, (uint32_t)(tsc_hz >> 32), __ATOMIC_RELAXED);
    __atomic_store_n(&vt->mult,      mult, __ATOMIC_RELAXED);
    __atomic_store_n(&vt->shift,     shift, __ATOMIC_RELAXED);
    __atomic_store_n(&vt->magic,     VIOTIME_SHM_MAGIC, __ATOMIC_RELEASE);

    fprintf(stderr, "[%s] Published Invariant-TSC IVSHMEM (+0x%X): %.6f MHz -> QPC %u Hz (mult=0x%08X shift=%u)\n",
            tag ? tag : "viotime", (unsigned)VIOTIME_SHM_OFFSET,
            (double)tsc_hz / 1e6, (unsigned)qpc_freq, (unsigned)mult, (unsigned)shift);
#else
    (void)tag;
#endif
}

#endif /* VIOTIME_HOST_H */
