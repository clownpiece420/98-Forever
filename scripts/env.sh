#!/usr/bin/env bash
# Central configuration for the Windows 98 VirtIO debugging lab.
# Override any variable via environment before calling scripts.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LAB_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

ISOS_DIR="${LAB_ROOT}/isos"
IMAGES_DIR="${LAB_ROOT}/images"
DEPLOY_DIR="${LAB_ROOT}/deploy"
LOGS_DIR="${LAB_ROOT}/logs"
SMOKE_DIR="${LAB_ROOT}/smoke-test"

QEMU_BIN="${QEMU_BIN:-qemu-system-i386}"
RAM_MB="${RAM_MB:-512}"
TIER1_DISK_SIZE="${TIER1_DISK_SIZE:-8G}"
VIRTIO_TEST_DISK_SIZE="${VIRTIO_TEST_DISK_SIZE:-2G}"

# Auto-detect private 10.x.x.x LAN IPv4 for remote viewing from Windows.
# Never defaults to 0.0.0.0 so unauthenticated VNC/noVNC is never exposed publicly.
detect_default_vnc_bind() {
  local lan_ip=""
  if command -v ip >/dev/null 2>&1; then
    lan_ip="$(ip -4 -o addr show scope global 2>/dev/null | awk '{print $4}' | cut -d/ -f1 | grep -E '^10\.' | head -n1 || true)"
  fi
  if [[ -n "${lan_ip}" ]]; then
    echo "${lan_ip}"
  else
    echo "127.0.0.1"
  fi
}

VNC_BIND="${VNC_BIND:-$(detect_default_vnc_bind)}"
VNC_DISPLAY="${VNC_DISPLAY:-0}"
VNC_PORT=$((5900 + VNC_DISPLAY))
NOVNC_PORT="${NOVNC_PORT:-6080}"
NOVNC_WEBROOT="${NOVNC_WEBROOT:-/usr/share/novnc}"

GDB_PORT="${GDB_PORT:-1234}"
SERIAL_TCP_PORT="${SERIAL_TCP_PORT:-4445}"

MONITOR_SOCK="${LOGS_DIR}/monitor.sock"
QMP_SOCK="${LOGS_DIR}/qmp.sock"
DEBUGCON_LOG="${LOGS_DIR}/debugcon.log"
TRACE_LOG="${LOGS_DIR}/qemu-trace.log"
SERIAL_LOG="${LOGS_DIR}/serial.log"
NOVNC_LOG="${LOGS_DIR}/novnc.log"

mkdir -p "${ISOS_DIR}" "${IMAGES_DIR}" "${DEPLOY_DIR}" "${LOGS_DIR}"

# Silence PipeWire warnings on headless Linux servers unless audio is explicitly enabled.
export QEMU_AUDIO_DRV="${QEMU_AUDIO_DRV:-none}"

# Run a command with KVM group access even if the current login session predates usermod -aG kvm.
exec_with_kvm_if_needed() {
  local use_kvm="$1"
  shift
  if [[ "${use_kvm}" == "1" ]]; then
    if [[ -r /dev/kvm && -w /dev/kvm ]]; then
      "$@"
    elif getent group kvm | grep -qw "$(id -un)"; then
      local quoted
      quoted="$(printf '%q ' "$@")"
      sg kvm -c "${quoted}"
    else
      echo "ERROR: Cannot access /dev/kvm. Run: sudo usermod -aG kvm $(id -un)" >&2
      return 1
    fi
  else
    "$@"
  fi
}

NOVNC_PID=""
start_novnc() {
  local bind_ip="$1"
  local vnc_port="$2"
  local novnc_port="$3"

  if [[ ! -d "${NOVNC_WEBROOT}" ]] || ! command -v websockify >/dev/null 2>&1; then
    echo "[warn] novnc/websockify not found; skipping browser VNC bridge." >&2
    return 0
  fi

  websockify --web="${NOVNC_WEBROOT}" \
    "${bind_ip}:${novnc_port}" "${bind_ip}:${vnc_port}" \
    >"${NOVNC_LOG}" 2>&1 &
  NOVNC_PID=$!
}

stop_novnc() {
  if [[ -n "${NOVNC_PID}" ]] && kill -0 "${NOVNC_PID}" 2>/dev/null; then
    kill "${NOVNC_PID}" 2>/dev/null || true
    wait "${NOVNC_PID}" 2>/dev/null || true
  fi
  NOVNC_PID=""
}

print_connection_banner() {
  local mode="$1"
  local bind_ip="$2"
  local vnc_port="$3"
  local novnc_port="$4"
  local novnc_enabled="$5"

  echo "======================================================================"
  echo " Win98 VirtIO Debug Lab (${mode})"
  echo "======================================================================"
  echo " Native VNC (TigerVNC/RealVNC): ${bind_ip}:${vnc_port}"
  if [[ "${novnc_enabled}" == "1" ]]; then
    echo " Browser Viewer (noVNC):        http://${bind_ip}:${novnc_port}/vnc.html?autoconnect=true&resize=scale"
  fi
  if [[ "${bind_ip}" == "127.0.0.1" ]]; then
    echo " SSH Tunnel from Windows:       ssh -L ${vnc_port}:127.0.0.1:${vnc_port} -L ${novnc_port}:127.0.0.1:${novnc_port} $(id -un)@$(hostname)"
  fi
  echo " GDB Stub (local only):         127.0.0.1:${GDB_PORT}  (./scripts/gdb-attach.sh)"
  echo " QEMU Monitor (local socket):   ./scripts/monitor.sh"
  echo " Ring-0 Port 0xE9 Log:          ${DEBUGCON_LOG}"
  echo "======================================================================"
}
