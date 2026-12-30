/*
 * bios_sysinfo.h - Live hardware, CPU topology, multi-GPU, network & backup telemetry
 */
#ifndef CIRNO_BIOS_SYSINFO_H
#define CIRNO_BIOS_SYSINFO_H

#include <stdbool.h>
#include <stdint.h>

#define BIOS_MAX_CPUS      32
#define BIOS_MAX_GPUS      4
#define BIOS_MAX_NET_IF    6

typedef struct {
    int  cpu_id;        /* Linux logical CPU number */
    int  core_id;       /* Physical core ID */
    int  smt_sibling;   /* Primary SMT sibling CPU ID, or -1 if none */
    int  max_mhz;       /* Max clock MHz from cpufreq (0 if unknown) */
    int  cppc_perf;     /* ACPI CPPC highest_perf rank (0 if unknown) */
    char core_type;     /* 'P' = P-Core, 'E' = E-Core, ' ' = Uniform */
} bios_cpu_core_t;

typedef struct {
    char node[16];      /* e.g. "renderD128" */
    char driver[24];    /* e.g. "nvidia", "amdgpu", "i915" */
    char model[48];     /* e.g. "NVIDIA GeForce GTX 1080 Ti" */
    bool is_vgem;
} bios_gpu_node_t;

typedef struct {
    char name[24];      /* e.g. "enp3s0", "wlan0" */
    char ipv4[24];      /* e.g. "10.0.0.248" or "(no IPv4)" */
    bool is_wifi;
    bool is_vpn;
    bool is_up;
} bios_net_iface_t;

typedef struct {
    char     cpu_model[64];
    int      cpu_cores;
    int      phys_cores;
    bool     has_hybrid_cores;
    bios_cpu_core_t cpus[BIOS_MAX_CPUS];

    uint64_t host_ram_kb;
    uint64_t guest_ram_kb;
    uint32_t hugepages_free;
    uint32_t hugepages_overcommit;

    char     gpu_name[48];
    char     gpu_driver[24];
    int      gpu_count;
    bios_gpu_node_t gpus[BIOS_MAX_GPUS];

    char     hostname[48];
    char     lan_ip[32];
    int      net_count;
    bios_net_iface_t net_ifaces[BIOS_MAX_NET_IF];
    bool     ssh_listening;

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

    char     appliance_ver[24];  /* Installed 98-Forever version (e.g. "1.0.0") */
    bool     update_available;   /* Cached status from /var/cache/win98-appliance/updates/status.json */
    char     update_latest[24];
    char     update_checked[32];
    bool     has_crash_log;      /* True if last-crash.log exists & non-empty */
} bios_sysinfo_t;

void bios_sysinfo_probe(bios_sysinfo_t *info, int guest_ram_mb,
                        const char *disk_path, const char *golden_path);

#endif /* CIRNO_BIOS_SYSINFO_H */
