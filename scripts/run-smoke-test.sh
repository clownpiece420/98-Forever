#!/usr/bin/env bash
# Build and launch the 512-byte VirtIO + VNC/noVNC + Port 0xE9 + Trace smoke test.
# Lets you immediately test your Windows VNC/browser viewer and GDB/Monitor/Trace
# pipeline before installing Windows 98 SE.

set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"

USE_KVM=1
ENABLE_NOVNC=1
TIMEOUT_SECS=""

while [[ $# -gt 0 ]]; do
  case "$1" in
    --tcg)      USE_KVM=0; shift ;;
    --vnc-bind) VNC_BIND="$2"; shift 2 ;;
    --no-novnc) ENABLE_NOVNC=0; shift ;;
    --timeout)  TIMEOUT_SECS="$2"; shift 2 ;;
    -h|--help)
      echo "Usage: $0 [--tcg] [--vnc-bind <ip>] [--no-novnc] [--timeout <sec>]"
      exit 0 ;;
    *) echo "Unknown argument: $1" >&2; exit 1 ;;
  esac
done

make -C "${SMOKE_DIR}" >/dev/null

rm -f "${MONITOR_SOCK}" "${QMP_SOCK}"
: > "${DEBUGCON_LOG}"
: > "${TRACE_LOG}"

cleanup() {
  stop_novnc
  rm -f "${MONITOR_SOCK}" "${QMP_SOCK}"
}
trap cleanup EXIT INT TERM

if [[ "${ENABLE_NOVNC}" == "1" ]]; then
  start_novnc "${VNC_BIND}" "${VNC_PORT}" "${NOVNC_PORT}"
fi

print_connection_banner "SMOKE TEST (VirtIO PCI + VNC + 0xE9 + Trace)" "${VNC_BIND}" "${VNC_PORT}" "${NOVNC_PORT}" "${ENABLE_NOVNC}"
echo " VirtIO Trace Log: ${TRACE_LOG}"
echo ""

QEMU_ARGS=(
  "${QEMU_BIN}"
  -machine pc
  -m 64
  -drive "file=${SMOKE_DIR}/smoke.img,if=floppy,index=0,format=raw,readonly=on"
  -boot order=a
  -vga std
  -netdev user,id=vnet0
  -device virtio-net-pci,netdev=vnet0,disable-legacy=off,disable-modern=off
  -vnc "${VNC_BIND}:${VNC_DISPLAY}"
  -chardev "file,id=dbg,path=${DEBUGCON_LOG}"
  -device isa-debugcon,iobase=0xe9,chardev=dbg
  -monitor "unix:${MONITOR_SOCK},server,nowait"
  -qmp "unix:${QMP_SOCK},server,nowait"
  -gdb "tcp:127.0.0.1:${GDB_PORT}"
  -trace "virtio_set_status"
  -trace "virtio_pci*"
  -D "${TRACE_LOG}"
)

if [[ "${USE_KVM}" == "1" ]]; then
  QEMU_ARGS+=(-enable-kvm -cpu host)
fi

if [[ -n "${TIMEOUT_SECS}" ]]; then
  exec_with_kvm_if_needed "${USE_KVM}" timeout "${TIMEOUT_SECS}" "${QEMU_ARGS[@]}" || true
else
  exec_with_kvm_if_needed "${USE_KVM}" "${QEMU_ARGS[@]}"
fi
