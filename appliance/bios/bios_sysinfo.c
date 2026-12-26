/*
 * bios_sysinfo.c - Safe, zero-crash hardware & subsystem probe for ⑨-BIOS
 */
#define _POSIX_C_SOURCE 200809L

#include "bios_sysinfo.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static void read_first_line(const char *path, char *buf, size_t sz) {
    buf[0] = '\0';
    FILE *fp = fopen(path, "r");
    if (!fp) return;
    if (fgets(buf, (int)sz, fp)) {
        size_t l = strlen(buf);
        while (l > 0 && (buf[l - 1] == '\n' || buf[l - 1] == '\r' || buf[l - 1] == ' ')) {
            buf[--l] = '\0';
        }
    }
    fclose(fp);
}

static void probe_cpu(bios_sysinfo_t *info) {
    snprintf(info->cpu_model, sizeof(info->cpu_model), "x86_64 Host CPU");
    info->cpu_cores = 1;

    FILE *fp = fopen("/proc/cpuinfo", "r");
    if (!fp) return;
    char line[256];
    int cores = 0;
    bool got_model = false;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "processor", 9) == 0) {
            cores++;
        } else if (!got_model && strncmp(line, "model name", 10) == 0) {
            const char *c = strchr(line, ':');
            if (c) {
                c++;
                while (*c == ' ' || *c == '\t') c++;
                /* Collapse repeated spaces cleanly */
                size_t o = 0;
                bool prev_sp = false;
                while (*c && *c != '\n' && *c != '\r' && o + 1 < sizeof(info->cpu_model)) {
                    if (*c == ' ' || *c == '\t') {
                        if (!prev_sp) info->cpu_model[o++] = ' ';
                        prev_sp = true;
                    } else {
                        info->cpu_model[o++] = *c;
                        prev_sp = false;
                    }
                    c++;
                }
                while (o > 0 && info->cpu_model[o - 1] == ' ') o--;
                info->cpu_model[o] = '\0';
                got_model = true;
            }
        }
    }
    fclose(fp);
    if (cores > 0) info->cpu_cores = cores;
}

static void probe_mem(bios_sysinfo_t *info) {
    info->host_ram_kb = 0;
    FILE *fp = fopen("/proc/meminfo", "r");
    if (!fp) return;
    char line[128];
    while (fgets(line, sizeof(line), fp)) {
        unsigned long long kb = 0;
        if (sscanf(line, "MemTotal: %llu kB", &kb) == 1) {
            info->host_ram_kb = (uint64_t)kb;
            break;
        }
    }
    fclose(fp);
}

static void probe_gpu(bios_sysinfo_t *info) {
    snprintf(info->gpu_driver, sizeof(info->gpu_driver), "none");
    snprintf(info->gpu_name, sizeof(info->gpu_name), "Standard VGA");
    info->render_ok = false;

    /* Check /sys/class/drm/renderD128..131 (skip vgem unless no real GPU exists) */
    int fallback_vgem_id = -1;
    for (int pass = 0; pass < 2; pass++) {
        for (int id = 128; id <= 131; id++) {
            if (pass == 1 && id != fallback_vgem_id) continue;
            char dev[64];
            snprintf(dev, sizeof(dev), "/dev/dri/renderD%d", id);
            if (access(dev, R_OK | W_OK) != 0) continue;

            char linkp[128], target[256], drv[24] = "unknown";
            snprintf(linkp, sizeof(linkp), "/sys/class/drm/renderD%d/device/driver", id);
            ssize_t n = readlink(linkp, target, sizeof(target) - 1);
            if (n > 0) {
                target[n] = '\0';
                const char *base = strrchr(target, '/');
                snprintf(drv, sizeof(drv), "%.23s", base ? base + 1 : target);
            }
            if (pass == 0 && strcmp(drv, "vgem") == 0) {
                if (fallback_vgem_id < 0) fallback_vgem_id = id;
                continue;
            }

            info->render_ok = true;
            snprintf(info->gpu_driver, sizeof(info->gpu_driver), "%.23s", drv);

            char vend[32], devid[32];
            char vp[128], dp[128];
            snprintf(vp, sizeof(vp), "/sys/class/drm/renderD%d/device/vendor", id);
            snprintf(dp, sizeof(dp), "/sys/class/drm/renderD%d/device/device", id);
            read_first_line(vp, vend, sizeof(vend));
            read_first_line(dp, devid, sizeof(devid));

            /* Prefer NVIDIA /proc/driver/nvidia/gpus/0/information if present */
            if (strcmp(info->gpu_driver, "nvidia") == 0) {
                DIR *nd = opendir("/proc/driver/nvidia/gpus");
                if (nd) {
                    struct dirent *de;
                    while ((de = readdir(nd)) != NULL) {
                        if (de->d_name[0] == '.') continue;
                        char ipath[320];
                        snprintf(ipath, sizeof(ipath), "/proc/driver/nvidia/gpus/%s/information", de->d_name);
                        FILE *fp = fopen(ipath, "r");
                        if (fp) {
                            char l[128];
                            while (fgets(l, sizeof(l), fp)) {
                                if (strncmp(l, "Model:", 6) == 0) {
                                    const char *m = l + 6;
                                    while (*m == ' ' || *m == '\t') m++;
                                    size_t ml = strlen(m);
                                    while (ml > 0 && (m[ml - 1] == '\n' || m[ml - 1] == '\r')) ml--;
                                    if (ml > 0) {
                                        snprintf(info->gpu_name, sizeof(info->gpu_name), "%.*s", (int)ml, m);
                                    }
                                    break;
                                }
                            }
                            fclose(fp);
                            break;
                        }
                    }
                    closedir(nd);
                }
                if (strcmp(info->gpu_name, "Standard VGA") == 0) {
                    snprintf(info->gpu_name, sizeof(info->gpu_name), "NVIDIA GPU (%.16s)", devid);
                }
            } else if (strcmp(vend, "0x1002") == 0) {
                snprintf(info->gpu_name, sizeof(info->gpu_name), "AMD Radeon (%.16s)", devid);
            } else if (strcmp(vend, "0x8086") == 0) {
                snprintf(info->gpu_name, sizeof(info->gpu_name), "Intel Graphics (%.16s)", devid);
            } else {
                snprintf(info->gpu_name, sizeof(info->gpu_name), "DRM GPU (%.23s)", info->gpu_driver);
            }
            pass = 2; /* Done */
            break;
        }
    }

    info->stage3_ready = info->render_ok && (access("/usr/local/bin/win98-compositor", X_OK) == 0);
}

static void probe_temps(bios_sysinfo_t *info) {
    info->cpu_temp_c = -1;
    info->gpu_temp_c = -1;

    DIR *d = opendir("/sys/class/hwmon");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char npath[320], tpath[320], name[64], tstr[32];
        snprintf(npath, sizeof(npath), "/sys/class/hwmon/%s/name", de->d_name);
        snprintf(tpath, sizeof(tpath), "/sys/class/hwmon/%s/temp1_input", de->d_name);
        read_first_line(npath, name, sizeof(name));
        read_first_line(tpath, tstr, sizeof(tstr));
        if (tstr[0] == '\0') continue;
        int mc = atoi(tstr);
        int deg = mc / 1000;
        if (deg <= 0 || deg > 130) continue;

        if (info->cpu_temp_c < 0 &&
            (strstr(name, "coretemp") || strstr(name, "k10temp") ||
             strstr(name, "zenpower") || strstr(name, "acpitz"))) {
            info->cpu_temp_c = deg;
        } else if (info->gpu_temp_c < 0 &&
                   (strstr(name, "amdgpu") || strstr(name, "nouveau") || strstr(name, "nvidia"))) {
            info->gpu_temp_c = deg;
        }
    }
    closedir(d);
}

void bios_sysinfo_probe(bios_sysinfo_t *info, int guest_ram_mb,
                        const char *disk_path, const char *golden_path) {
    memset(info, 0, sizeof(*info));
    info->cpu_temp_c = -1;
    info->gpu_temp_c = -1;

    time_t now = time(NULL);
    struct tm tm_now;
    if (localtime_r(&now, &tm_now)) {
        unsigned mm = (unsigned)(tm_now.tm_mon + 1) % 100u;
        unsigned dd = (unsigned)tm_now.tm_mday % 100u;
        unsigned yy = (unsigned)(tm_now.tm_year + 1900) % 10000u;
        snprintf(info->build_date, sizeof(info->build_date), "%02u/%02u/%04u", mm, dd, yy);
    } else {
        snprintf(info->build_date, sizeof(info->build_date), "12/26/2026");
    }

    probe_cpu(info);
    probe_mem(info);
    probe_gpu(info);
    probe_temps(info);

    if (guest_ram_mb < 512) guest_ram_mb = 512;
    info->guest_ram_kb = (uint64_t)guest_ram_mb * 1024ULL;
    info->kvm_ok       = (access("/dev/kvm", R_OK | W_OK) == 0);
    info->udmabuf_ok   = (access("/dev/udmabuf", R_OK | W_OK) == 0);

    const char *dp = (disk_path && disk_path[0]) ? disk_path : "/var/lib/win98-disks/win98.qcow2";
    const char *gp = (golden_path && golden_path[0]) ? golden_path : "/var/lib/win98-disks/win98-golden.qcow2.bak";

    struct stat st;
    if (stat(dp, &st) == 0) {
        info->disk_present = true;
        info->disk_size_mb = (uint64_t)st.st_size / (1024ULL * 1024ULL);
    }
    info->golden_backup_ok = (stat(gp, &st) == 0 && st.st_size > 0);

    if (access("/var/lib/win98-disks/.install-win98-pending", F_OK) == 0) {
        info->setup_phase = info->disk_present ? 2 : 1;
    } else {
        info->setup_phase = 0;
    }

    snprintf(info->lan_ip, sizeof(info->lan_ip), "local");
}
