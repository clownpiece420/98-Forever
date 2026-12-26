/*
 * bios_sysinfo.h - Live hardware & appliance subsystem telemetry for POST & PC Health
 */
#ifndef CIRNO_BIOS_SYSINFO_H
#define CIRNO_BIOS_SYSINFO_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char     cpu_model[64];
    int      cpu_cores;
    uint64_t host_ram_kb;
    uint64_t guest_ram_kb;
    char     gpu_name[48];
    char     gpu_driver[24];
    char     lan_ip[32];
    char     build_date[16];     /* MM/DD/YYYY */

    bool     kvm_ok;
    bool     udmabuf_ok;
    bool     render_ok;
    bool     stage3_ready;
    bool     disk_present;
    bool     golden_backup_ok;
    int      setup_phase;        /* 0=Normal, 1=Setup Phase 1, 2=Setup Phase 2 */

    int      cpu_temp_c;         /* -1 if unavailable */
    int      gpu_temp_c;         /* -1 if unavailable */
    uint64_t disk_size_mb;
} bios_sysinfo_t;

void bios_sysinfo_probe(bios_sysinfo_t *info, int guest_ram_mb,
                        const char *disk_path, const char *golden_path);

#endif /* CIRNO_BIOS_SYSINFO_H */
