/*
 * bios_sysinfo.c - Safe, zero-crash hardware, CPU topology, GPU & network probe for ⑨-BIOS
 */
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "bios_sysinfo.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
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

/* Check whether a Linux cpulist string (e.g. "0-7,12,14-15") contains cpu_id */
static bool cpulist_contains(const char *list, int cpu_id) {
    if (!list || !list[0] || cpu_id < 0) return false;
    const char *p = list;
    while (*p) {
        while (*p == ' ' || *p == ',') p++;
        if (!isdigit((unsigned char)*p)) break;
        char *ep = NULL;
        long a = strtol(p, &ep, 10);
        if (ep == p) break;
        p = ep;
        long b = a;
        if (*p == '-') {
            p++;
            b = strtol(p, &ep, 10);
            if (ep == p) break;
            p = ep;
        }
        if (cpu_id >= a && cpu_id <= b) return true;
    }
    return false;
}

/* Return first sibling CPU != cpu_id from thread_siblings_list, or -1 if none */
static int find_smt_sibling(const char *list, int cpu_id) {
    if (!list || !list[0]) return -1;
    const char *p = list;
    while (*p) {
        while (*p == ' ' || *p == ',') p++;
        if (!isdigit((unsigned char)*p)) break;
        char *ep = NULL;
        long a = strtol(p, &ep, 10);
        if (ep == p) break;
        p = ep;
        long b = a;
        if (*p == '-') {
            p++;
            b = strtol(p, &ep, 10);
            if (ep == p) break;
            p = ep;
        }
        for (long c = a; c <= b && c < 1024; c++) {
            if ((int)c != cpu_id) return (int)c;
        }
    }
    return -1;
}

static void probe_cpu(bios_sysinfo_t *info) {
    snprintf(info->cpu_model, sizeof(info->cpu_model), "x86_64 Host CPU");
    info->cpu_cores = 1;

    FILE *fp = fopen("/proc/cpuinfo", "r");
    if (fp) {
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

    char pcore_list[128] = { 0 };
    char ecore_list[128] = { 0 };
    read_first_line("/sys/devices/cpu_core/cpus", pcore_list, sizeof(pcore_list));
    read_first_line("/sys/devices/cpu_atom/cpus", ecore_list, sizeof(ecore_list));

    int n = info->cpu_cores;
    if (n > BIOS_MAX_CPUS) n = BIOS_MAX_CPUS;

    int seen_pkg[BIOS_MAX_CPUS];
    int seen_core[BIOS_MAX_CPUS];
    int n_phys = 0;
    int min_mhz = 0, max_mhz = 0;

    for (int i = 0; i < n; i++) {
        bios_cpu_core_t *c = &info->cpus[i];
        c->cpu_id      = i;
        c->core_id     = i;
        c->smt_sibling = -1;
        c->max_mhz     = 0;
        c->cppc_perf   = 0;
        c->core_type   = ' ';

        char p[160], tmp[64];
        int pkg_id = 0;
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/topology/physical_package_id", i);
        read_first_line(p, tmp, sizeof(tmp));
        if (tmp[0]) pkg_id = atoi(tmp);

        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/topology/core_id", i);
        read_first_line(p, tmp, sizeof(tmp));
        if (tmp[0]) c->core_id = atoi(tmp);

        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", i);
        read_first_line(p, tmp, sizeof(tmp));
        if (tmp[0]) c->smt_sibling = find_smt_sibling(tmp, i);

        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", i);
        read_first_line(p, tmp, sizeof(tmp));
        if (tmp[0]) {
            c->max_mhz = atoi(tmp) / 1000;
            if (c->max_mhz > 0) {
                if (min_mhz == 0 || c->max_mhz < min_mhz) min_mhz = c->max_mhz;
                if (c->max_mhz > max_mhz) max_mhz = c->max_mhz;
            }
        }

        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/acpi_cppc/highest_perf", i);
        read_first_line(p, tmp, sizeof(tmp));
        if (tmp[0]) c->cppc_perf = atoi(tmp);

        if (pcore_list[0] && cpulist_contains(pcore_list, i)) {
            c->core_type = 'P';
            info->has_hybrid_cores = true;
        } else if (ecore_list[0] && cpulist_contains(ecore_list, i)) {
            c->core_type = 'E';
            info->has_hybrid_cores = true;
        }

        bool dup_core = false;
        for (int j = 0; j < n_phys; j++) {
            if (seen_pkg[j] == pkg_id && seen_core[j] == c->core_id) {
                dup_core = true;
                break;
            }
        }
        if (!dup_core && n_phys < BIOS_MAX_CPUS) {
            seen_pkg[n_phys]  = pkg_id;
            seen_core[n_phys] = c->core_id;
            n_phys++;
        }
    }

    if (!info->has_hybrid_cores && min_mhz > 0 && max_mhz - min_mhz >= 300) {
        int mid = (min_mhz + max_mhz) / 2;
        info->has_hybrid_cores = true;
        for (int i = 0; i < n; i++) {
            if (info->cpus[i].max_mhz > 0) {
                info->cpus[i].core_type = (info->cpus[i].max_mhz >= mid) ? 'P' : 'E';
            }
        }
    }

    info->phys_cores = (n_phys > 0) ? n_phys : info->cpu_cores;
}

static void probe_mem(bios_sysinfo_t *info) {
    info->host_ram_kb = 0;
    FILE *fp = fopen("/proc/meminfo", "r");
    if (fp) {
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

    char tmp[32];
    read_first_line("/sys/kernel/mm/hugepages/hugepages-2048kB/free_hugepages", tmp, sizeof(tmp));
    if (tmp[0]) info->hugepages_free = (uint32_t)strtoul(tmp, NULL, 10);
    read_first_line("/sys/kernel/mm/hugepages/hugepages-2048kB/nr_overcommit_hugepages", tmp, sizeof(tmp));
    if (tmp[0]) info->hugepages_overcommit = (uint32_t)strtoul(tmp, NULL, 10);
}

static bool read_nvidia_info_model(const char *ipath, char *out, size_t out_sz) {
    FILE *fp = fopen(ipath, "r");
    if (!fp) return false;
    char l[128];
    bool ok = false;
    while (fgets(l, sizeof(l), fp)) {
        if (strncmp(l, "Model:", 6) == 0) {
            const char *m = l + 6;
            while (*m == ' ' || *m == '\t') m++;
            size_t ml = strlen(m);
            while (ml > 0 && (m[ml - 1] == '\n' || m[ml - 1] == '\r')) ml--;
            if (ml > 0) {
                snprintf(out, out_sz, "%.*s", (int)ml, m);
                ok = true;
            }
            break;
        }
    }
    fclose(fp);
    return ok;
}

static void resolve_gpu_model(int render_id, const char *drv, char *out, size_t out_sz) {
    char vend[32], devid[32], vp[128], dp[128];
    snprintf(vp, sizeof(vp), "/sys/class/drm/renderD%u/device/vendor", (unsigned)render_id % 1000u);
    snprintf(dp, sizeof(dp), "/sys/class/drm/renderD%u/device/device", (unsigned)render_id % 1000u);
    read_first_line(vp, vend, sizeof(vend));
    read_first_line(dp, devid, sizeof(devid));

    if (strcmp(drv, "nvidia") == 0) {
        /* Prefer exact PCI BDF match from /sys/class/drm/renderD<id>/device symlink */
        char devlnk[128], devtgt[256];
        snprintf(devlnk, sizeof(devlnk), "/sys/class/drm/renderD%u/device", (unsigned)render_id % 1000u);
        ssize_t dn = readlink(devlnk, devtgt, sizeof(devtgt) - 1);
        if (dn > 0) {
            devtgt[dn] = '\0';
            const char *bdf = strrchr(devtgt, '/');
            bdf = bdf ? bdf + 1 : devtgt;
            char exact[320];
            snprintf(exact, sizeof(exact), "/proc/driver/nvidia/gpus/%.48s/information", bdf);
            if (read_nvidia_info_model(exact, out, out_sz)) return;
        }
        DIR *nd = opendir("/proc/driver/nvidia/gpus");
        if (nd) {
            struct dirent *de;
            while ((de = readdir(nd)) != NULL) {
                if (de->d_name[0] == '.') continue;
                char ipath[320];
                snprintf(ipath, sizeof(ipath), "/proc/driver/nvidia/gpus/%s/information", de->d_name);
                if (read_nvidia_info_model(ipath, out, out_sz)) {
                    closedir(nd);
                    return;
                }
            }
            closedir(nd);
        }
        snprintf(out, out_sz, "NVIDIA GPU (%.16s)", devid[0] ? devid : "PCI");
    } else if (strcmp(vend, "0x1002") == 0) {
        snprintf(out, out_sz, "AMD Radeon (%.16s)", devid[0] ? devid : "PCI");
    } else if (strcmp(vend, "0x8086") == 0) {
        snprintf(out, out_sz, "Intel Graphics (%.16s)", devid[0] ? devid : "PCI");
    } else if (strcmp(drv, "vgem") == 0) {
        snprintf(out, out_sz, "Virtual GEM (Software)");
    } else {
        snprintf(out, out_sz, "DRM GPU (%.23s)", drv);
    }
}

static void probe_gpu(bios_sysinfo_t *info) {
    snprintf(info->gpu_driver, sizeof(info->gpu_driver), "none");
    snprintf(info->gpu_name, sizeof(info->gpu_name), "Standard VGA");
    info->render_ok = false;
    info->gpu_count = 0;

    int primary_idx = -1;
    int vgem_idx    = -1;

    for (int id = 128; id <= 131 && info->gpu_count < BIOS_MAX_GPUS; id++) {
        char dev[64];
        snprintf(dev, sizeof(dev), "/dev/dri/renderD%u", (unsigned)id % 1000u);
        if (access(dev, F_OK) != 0) continue;

        bios_gpu_node_t *g = &info->gpus[info->gpu_count];
        snprintf(g->node, sizeof(g->node), "renderD%u", (unsigned)id % 1000u);
        snprintf(g->driver, sizeof(g->driver), "unknown");

        char linkp[128], target[256];
        snprintf(linkp, sizeof(linkp), "/sys/class/drm/renderD%u/device/driver", (unsigned)id % 1000u);
        ssize_t n = readlink(linkp, target, sizeof(target) - 1);
        if (n > 0) {
            target[n] = '\0';
            const char *base = strrchr(target, '/');
            snprintf(g->driver, sizeof(g->driver), "%.23s", base ? base + 1 : target);
        }
        g->is_vgem = (strcmp(g->driver, "vgem") == 0);
        char drv_copy[24];
        snprintf(drv_copy, sizeof(drv_copy), "%.23s", g->driver);
        resolve_gpu_model(id, drv_copy, g->model, sizeof(g->model));

        bool rw = (access(dev, R_OK | W_OK) == 0);
        if (rw) {
            if (!g->is_vgem && primary_idx < 0) primary_idx = info->gpu_count;
            if (g->is_vgem && vgem_idx < 0)     vgem_idx    = info->gpu_count;
        }
        info->gpu_count++;
    }

    int chosen = (primary_idx >= 0) ? primary_idx : vgem_idx;
    if (chosen >= 0) {
        info->render_ok = true;
        snprintf(info->gpu_driver, sizeof(info->gpu_driver), "%.23s", info->gpus[chosen].driver);
        snprintf(info->gpu_name,   sizeof(info->gpu_name),   "%.47s", info->gpus[chosen].model);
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

static bool proc_tcp_port22_listening(const char *proc_path, bool is_v6) {
    FILE *fp = fopen(proc_path, "r");
    if (!fp) return false;
    char line[256];
    bool found = false;
    if (fgets(line, sizeof(line), fp)) {
        while (fgets(line, sizeof(line), fp)) {
            char local_addr[64], rem_addr[64];
            unsigned int state = 0;
            if (sscanf(line, " %*d: %63s %63s %x", local_addr, rem_addr, &state) == 3) {
                if (state == 0x0Au) { /* TCP_LISTEN */
                    char *colon = strrchr(local_addr, ':');
                    if (colon && strtoul(colon + 1, NULL, 16) == 22ul) {
                        *colon = '\0';
                        /* Ignore loopback-only bindings (127.0.0.1 / ::1) */
                        if (!is_v6 && strcasecmp(local_addr, "0100007F") == 0) continue;
                        if (is_v6 && strcasecmp(local_addr, "00000000000000000000000001000000") == 0) continue;
                        found = true;
                        break;
                    }
                }
            }
        }
    }
    fclose(fp);
    return found;
}

static bool is_vpn_iface(const char *name) {
    return (strncmp(name, "tailscale", 9) == 0 ||
            strncmp(name, "wg", 2) == 0 ||
            strncmp(name, "tun", 3) == 0 ||
            strncmp(name, "tap", 3) == 0);
}

static bool is_container_virtual_iface(const char *name) {
    return (strncmp(name, "veth", 4) == 0 ||
            strncmp(name, "docker", 6) == 0 ||
            strncmp(name, "podman", 6) == 0 ||
            strncmp(name, "virbr", 5) == 0 ||
            strncmp(name, "br-", 3) == 0);
}

static bool is_tailscale_or_virtual_if(const char *name, const char *ip) {
    if (is_vpn_iface(name) || is_container_virtual_iface(name)) return true;
    if (ip && strncmp(ip, "100.", 4) == 0) {
        int b2 = atoi(ip + 4);
        if (b2 >= 64 && b2 <= 127) return true;
    }
    return false;
}

static void probe_network(bios_sysinfo_t *info) {
    if (gethostname(info->hostname, sizeof(info->hostname)) != 0 || !info->hostname[0]) {
        snprintf(info->hostname, sizeof(info->hostname), "win98host");
    }
    info->hostname[sizeof(info->hostname) - 1] = '\0';
    snprintf(info->lan_ip, sizeof(info->lan_ip), "offline");
    info->net_count     = 0;
    info->ssh_listening = proc_tcp_port22_listening("/proc/net/tcp", false) ||
                          proc_tcp_port22_listening("/proc/net/tcp6", true);

    struct ifaddrs *ifaddr = NULL;
    if (getifaddrs(&ifaddr) != 0 || !ifaddr) return;

    char fallback_ip[32] = { 0 };
    for (struct ifaddrs *ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
        if (!ifa->ifa_name || strcmp(ifa->ifa_name, "lo") == 0) continue;

        /* ALWAYS capture primary LAN IPv4 regardless of display table slot count */
        char ipstr[INET_ADDRSTRLEN] = { 0 };
        bool has_ipv4 = false;
        if (ifa->ifa_addr && ifa->ifa_addr->sa_family == AF_INET) {
            struct sockaddr_in *sin = (struct sockaddr_in *)ifa->ifa_addr;
            if (inet_ntop(AF_INET, &sin->sin_addr, ipstr, sizeof(ipstr))) {
                has_ipv4 = true;
                if (!is_tailscale_or_virtual_if(ifa->ifa_name, ipstr)) {
                    if (strcmp(info->lan_ip, "offline") == 0) {
                        snprintf(info->lan_ip, sizeof(info->lan_ip), "%.31s", ipstr);
                    }
                } else if (!fallback_ip[0]) {
                    snprintf(fallback_ip, sizeof(fallback_ip), "%.31s", ipstr);
                }
            }
        }

        /* Skip container/bridge noise from the 6-row UI table so real NICs + VPN always show */
        if (is_container_virtual_iface(ifa->ifa_name)) continue;

        int slot = -1;
        for (int i = 0; i < info->net_count; i++) {
            if (strcmp(info->net_ifaces[i].name, ifa->ifa_name) == 0) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            if (info->net_count >= BIOS_MAX_NET_IF) continue;
            slot = info->net_count++;
            bios_net_iface_t *ni = &info->net_ifaces[slot];
            snprintf(ni->name, sizeof(ni->name), "%.23s", ifa->ifa_name);
            snprintf(ni->ipv4, sizeof(ni->ipv4), "(no IPv4)");

            char wp[128], op[128], ost[32];
            snprintf(wp, sizeof(wp), "/sys/class/net/%.23s/wireless", ni->name);
            ni->is_wifi = (access(wp, F_OK) == 0);
            ni->is_vpn  = is_vpn_iface(ni->name);
            snprintf(op, sizeof(op), "/sys/class/net/%.23s/operstate", ni->name);
            read_first_line(op, ost, sizeof(ost));
            ni->is_up = (strcmp(ost, "up") == 0) ||
                        ((ifa->ifa_flags & IFF_RUNNING) != 0u);
        }

        if (has_ipv4) {
            snprintf(info->net_ifaces[slot].ipv4, sizeof(info->net_ifaces[slot].ipv4),
                     "%.23s", ipstr);
            if ((ifa->ifa_flags & IFF_RUNNING) != 0u) {
                info->net_ifaces[slot].is_up = true;
            }
        }
    }
    freeifaddrs(ifaddr);

    if (strcmp(info->lan_ip, "offline") == 0 && fallback_ip[0]) {
        snprintf(info->lan_ip, sizeof(info->lan_ip), "%.31s", fallback_ip);
    }
}

static void json_extract_str(const char *json, const char *key, char *out, size_t out_sz) {
    if (!json || !key || !out || out_sz == 0) return;
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == ':' || *p == '\n' || *p == '\r') p++;
    if (*p != '"') return;
    p++;
    size_t n = 0;
    while (*p && *p != '"' && n + 1 < out_sz) {
        if (*p == '\\' && p[1]) p++;
        out[n++] = *p++;
    }
    out[n] = '\0';
}

static bool json_extract_bool(const char *json, const char *key) {
    if (!json || !key) return false;
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == ':' || *p == '\n' || *p == '\r') p++;
    return strncmp(p, "true", 4) == 0;
}

static void probe_update_and_crash(bios_sysinfo_t *info) {
    snprintf(info->appliance_ver, sizeof(info->appliance_ver), "1.0.0");
    FILE *vf = fopen("/usr/share/win98-appliance/VERSION", "r");
    if (vf) {
        char buf[32] = { 0 };
        if (fgets(buf, sizeof(buf), vf)) {
            size_t len = strlen(buf);
            while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' || buf[len - 1] == ' ')) {
                buf[--len] = '\0';
            }
            if (len > 0) {
                snprintf(info->appliance_ver, sizeof(info->appliance_ver), "%.23s", buf);
            }
        }
        fclose(vf);
    }

    FILE *sf = fopen("/var/cache/win98-appliance/updates/status.json", "r");
    if (sf) {
        char jbuf[4096];
        size_t rd = fread(jbuf, 1, sizeof(jbuf) - 1, sf);
        jbuf[rd] = '\0';
        fclose(sf);
        info->update_available = json_extract_bool(jbuf, "update_available");
        json_extract_str(jbuf, "latest", info->update_latest, sizeof(info->update_latest));
        json_extract_str(jbuf, "checked_at", info->update_checked, sizeof(info->update_checked));
    }

    const char *log_dir = getenv("WIN98_LOG_DIR");
    if (!log_dir || !log_dir[0]) log_dir = "/var/log/win98-appliance";
    char cpath[320];
    snprintf(cpath, sizeof(cpath), "%.280s/last-crash.log", log_dir);
    struct stat cst;
    info->has_crash_log = (stat(cpath, &cst) == 0 && S_ISREG(cst.st_mode) && cst.st_size > 0);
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
    probe_network(info);
    probe_update_and_crash(info);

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
}
