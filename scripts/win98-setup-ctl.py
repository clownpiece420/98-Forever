#!/usr/bin/env python3
"""
/usr/local/bin/win98-setup-ctl
Localhost-only (127.0.0.1:9897 -> Win98 SLiRP 10.0.2.2:9897) appliance health &
setup control bridge for Windows 98 SE's native VIRTIO98.EXE setup wizard.

Allows Windows 98 SE to:
  1. Query live host mode (setup vs runtime), Stage-3 vs Stage-2 status, host
     GPU/audio/FUSE/tray/portal status, and the exact safe max guest RAM ceiling.
  2. Queue a safe `FINISH_INSTALL <ram_mb>` or `RAISE_RAM <ram_mb>` transition
     before triggering a clean Win98 shutdown — zero SSH or TTY2 commands needed!
"""
import os
import signal
import socket
import sys
import threading

BIND_HOST = "127.0.0.1"
BIND_PORT = int(os.environ.get("WIN98_SETUP_CTL_PORT", "9897"))
MODE = os.environ.get("WIN98_CTL_MODE", "runtime")
ACTIVE_RAM_MB = int(os.environ.get("WIN98_ACTIVE_RAM_MB", "512"))
DATA_DIR = os.environ.get("WIN98_DATA_DIR") or os.path.expanduser("~") or "/var/lib/win98"
CONF_FILE = os.environ.get("WIN98_CONF", "/etc/win98-appliance.conf")
RUN_DIR = "/run/win98-appliance"


def read_kv(path):
    res = {}
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            for line in f:
                line = line.strip()
                if "=" in line and not line.startswith("#"):
                    k, v = line.split("=", 1)
                    res[k.strip()] = v.strip().strip('"').strip("'")
    except OSError:
        pass
    return res


def get_host_ram_mb():
    try:
        with open("/proc/meminfo", "r", encoding="utf-8") as f:
            for line in f:
                if line.startswith("MemTotal:"):
                    return int(line.split()[1]) // 1024
    except Exception:
        pass
    return 8192


def get_max_safe_ram_mb(host_ram_mb):
    avail = max(512, host_ram_mb - 1280)
    capped = min(3072, avail)
    # Round down to clean 64 MB boundary (min 512)
    return max(512, (capped // 64) * 64)


def pid_alive(pid_str):
    try:
        pid = int(pid_str)
        if pid <= 0:
            return False
        os.kill(pid, 0)
        return True
    except Exception:
        return False


def tcp_open(port):
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=0.15):
            return True
    except OSError:
        return False


def build_status():
    conf = read_kv(CONF_FILE)
    state = read_kv(os.path.join(RUN_DIR, "state.env"))
    host_ram = get_host_ram_mb()
    max_safe = get_max_safe_ram_mb(host_ram)
    conf_ram = conf.get("WIN98_RAM_MB", str(ACTIVE_RAM_MB))
    gpu_name = state.get("GPU_NAME", "")
    if not gpu_name:
        try:
            with open(os.path.join(RUN_DIR, "host-gpu.txt"), "r", encoding="utf-8") as f:
                gpu_name = f.readline().strip()
        except OSError:
            gpu_name = "Host GPU"

    if MODE == "setup":
        stage3 = 0
        portal_up = 0
        fuse_up = 0
        tray_up = 0
    else:
        stage3 = 1 if state.get("USE_STAGE3") == "1" else 0
        portal_up = 1 if (pid_alive(state.get("PORTAL_PID", "0")) or tcp_open(int(conf.get("WIN98_PORTAL_PORT", "9898")))) else 0
        fuse_up = 1 if pid_alive(state.get("FUSE_PID", "0")) else 0
        tray_up = 1 if pid_alive(state.get("TRAYD_PID", "0")) else 0
    audio_drv = state.get("AUDIO_DRV", "setup" if MODE == "setup" else "unknown")
    gpu_drv = state.get("GPU_DRIVER", "setup" if MODE == "setup" else "unknown")

    lines = [
        f"MODE={MODE}",
        f"HOST_RAM_MB={host_ram}",
        f"CONF_RAM_MB={conf_ram}",
        f"ACTIVE_RAM_MB={ACTIVE_RAM_MB}",
        f"MAX_SAFE_RAM_MB={max_safe}",
        f"STAGE3={stage3}",
        f"PORTAL_UP={portal_up}",
        f"FUSE_UP={fuse_up}",
        f"TRAY_UP={tray_up}",
        f"GPU_DRIVER={gpu_drv}",
        f"GPU_NAME={gpu_name}",
        f"AUDIO_DRV={audio_drv}",
        "END",
    ]
    return ("\n".join(lines) + "\n").encode("ascii", errors="replace")


def write_action(action, ram_mb):
    host_ram = get_host_ram_mb()
    max_safe = get_max_safe_ram_mb(host_ram)
    clamped = max(512, min(max_safe, int(ram_mb)))
    act_path = os.path.join(DATA_DIR, ".pending-appliance-action")
    tmp_path = act_path + ".tmp"
    with open(tmp_path, "w", encoding="ascii") as f:
        f.write(f"ACTION={action}\nTARGET_RAM={clamped}\n")
    os.replace(tmp_path, act_path)
    return clamped


def handle_client(conn):
    try:
        conn.settimeout(3.0)
        data = b""
        while b"\n" not in data and len(data) < 512:
            chunk = conn.recv(512)
            if not chunk:
                break
            data += chunk
        line = data.decode("ascii", errors="ignore").strip()
        if not line or line == "STATUS":
            conn.sendall(build_status())
        elif line.startswith("FINISH_INSTALL"):
            parts = line.split()
            ram = int(parts[1]) if len(parts) > 1 and parts[1].isdigit() else 512
            clamped = write_action("finish-install", ram)
            conn.sendall(f"OK FINISH_INSTALL {clamped}\n".encode("ascii"))
        elif line.startswith("RAISE_RAM"):
            parts = line.split()
            ram = int(parts[1]) if len(parts) > 1 and parts[1].isdigit() else 3072
            clamped = write_action("raise-ram", ram)
            conn.sendall(f"OK RAISE_RAM {clamped}\n".encode("ascii"))
        else:
            conn.sendall(b"ERR UNKNOWN_CMD\n")
    except Exception as exc:
        try:
            conn.sendall(f"ERR {exc}\n".encode("ascii", errors="replace"))
        except Exception:
            pass
    finally:
        try:
            conn.close()
        except Exception:
            pass


def main():
    stop_ev = threading.Event()
    signal.signal(signal.SIGTERM, lambda *_: stop_ev.set())
    signal.signal(signal.SIGINT, lambda *_: stop_ev.set())

    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((BIND_HOST, BIND_PORT))
    srv.listen(8)
    srv.settimeout(0.5)

    while not stop_ev.is_set():
        try:
            conn, _ = srv.accept()
        except socket.timeout:
            continue
        except OSError:
            break
        threading.Thread(target=handle_client, args=(conn,), daemon=True).start()

    try:
        srv.close()
    except Exception:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
