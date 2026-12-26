#!/usr/bin/env bash
# Launch Windows 98 SE installation targeting images/tier1-base.qcow2.

set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"

ISO_PATH="${ISOS_DIR}/win98se.iso"
FLOPPY_PATH=""
USE_KVM=1
CPU_MODEL=""
ENABLE_NOVNC=1
BOOT_ORDER="dc"

if [[ -f "${ISOS_DIR}/win98se-boot.img" ]]; then
  FLOPPY_PATH="${ISOS_DIR}/win98se-boot.img"
  BOOT_ORDER="adc"
fi

usage() {
  cat <<EOF
Usage: $0 [options]
  --iso <path>       Path to Windows 98 SE ISO (default: isos/win98se.iso)
  --floppy <path>    Optional boot floppy image (sets boot order to floppy first)
  --tcg              Run under TCG instead of KVM (useful if unpatched Win98 setup
                     hits the >2.1 GHz timing bug before patcher9x is applied)
  --cpu <model>      Override QEMU -cpu model (default: host for KVM, pentium3 for TCG)
  --ram <MB>         RAM size in MB (default: ${RAM_MB})
  --vnc-bind <ip>    Bind IP for VNC/noVNC (default: ${VNC_BIND})
  --no-novnc         Do not launch browser noVNC bridge
  -h, --help         Show this help
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --iso)      ISO_PATH="$2"; shift 2 ;;
    --floppy)   FLOPPY_PATH="$2"; BOOT_ORDER="adc"; shift 2 ;;
    --tcg)      USE_KVM=0; shift ;;
    --cpu)      CPU_MODEL="$2"; shift 2 ;;
    --ram)      RAM_MB="$2"; shift 2 ;;
    --vnc-bind) VNC_BIND="$2"; shift 2 ;;
    --no-novnc) ENABLE_NOVNC=0; shift ;;
    -h|--help)  usage; exit 0 ;;
    *)          echo "Unknown argument: $1" >&2; usage; exit 1 ;;
  esac
done

TIER1="${IMAGES_DIR}/tier1-base.qcow2"
if [[ ! -f "${TIER1}" ]]; then
  "${SCRIPT_DIR}/init-images.sh"
fi

if [[ ! -f "${ISO_PATH}" ]]; then
  echo "ERROR: Windows 98 SE ISO not found at: ${ISO_PATH}" >&2
  echo "Copy your Win98SE ISO to ${ISOS_DIR}/win98se.iso (or pass --iso /path/to.iso)." >&2
  exit 1
fi

if [[ -z "${CPU_MODEL}" ]]; then
  if [[ "${USE_KVM}" == "1" ]]; then
    CPU_MODEL="host"
  else
    CPU_MODEL="pentium3"
  fi
fi

rm -f "${MONITOR_SOCK}" "${QMP_SOCK}"
: > "${DEBUGCON_LOG}"

cleanup() {
  stop_novnc
  rm -f "${MONITOR_SOCK}" "${QMP_SOCK}"
}
trap cleanup EXIT INT TERM

if [[ "${ENABLE_NOVNC}" == "1" ]]; then
  start_novnc "${VNC_BIND}" "${VNC_PORT}" "${NOVNC_PORT}"
fi

print_connection_banner "INSTALL -> tier1-base.qcow2" "${VNC_BIND}" "${VNC_PORT}" "${NOVNC_PORT}" "${ENABLE_NOVNC}"

QEMU_ARGS=(
  "${QEMU_BIN}"
  -machine pc,acpi=on,vmport=on,hpet=off
  -m "${RAM_MB}"
  -cpu "${CPU_MODEL}"
  -rtc base=localtime
  -boot "order=${BOOT_ORDER},menu=on"
  -drive "file=${TIER1},if=ide,index=0,media=disk,format=qcow2"
  -drive "file=${ISO_PATH},if=ide,index=2,media=cdrom,readonly=on"
  -vga std
  -netdev user,id=net0
  -device pcnet,netdev=net0
  -vnc "${VNC_BIND}:${VNC_DISPLAY}"
  -chardev "file,id=dbg,path=${DEBUGCON_LOG}"
  -device isa-debugcon,iobase=0xe9,chardev=dbg
  -monitor "unix:${MONITOR_SOCK},server,nowait"
  -qmp "unix:${QMP_SOCK},server,nowait"
  -gdb "tcp:127.0.0.1:${GDB_PORT}"
)

if [[ "${USE_KVM}" == "1" ]]; then
  QEMU_ARGS+=(-enable-kvm)
fi

if [[ -n "${FLOPPY_PATH}" ]]; then
  QEMU_ARGS+=(-drive "file=${FLOPPY_PATH},if=floppy,index=0,format=raw")
elif [[ -f "${IMAGES_DIR}/deploy.flp" ]]; then
  QEMU_ARGS+=(-drive "file=${IMAGES_DIR}/deploy.flp,if=floppy,index=0,format=raw")
fi

exec_with_kvm_if_needed "${USE_KVM}" "${QEMU_ARGS[@]}"
