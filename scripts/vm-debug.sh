#!/usr/bin/env bash
# Main Windows 98 VirtIO driver development & debugging launcher.
# Runs crash-safe (-snapshot) by default, streams Port 0xE9 Ring-0 logs live,
# exposes VNC + browser noVNC, GDB stub, HMP/QMP monitor, and VirtIO tracepoints.

set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"

TIER=1
PERSIST=0
USE_KVM=1
CPU_MODEL=""
FREEZE=0
ENABLE_NOVNC=1
ENABLE_TRACE=0
TRACE_PATTERN="virtio*"
WDEB386=0
EXTRA_CDROM=""
EXTRA_FLOPPY=""
LIVE_DEBUGCON=1

ATTACH_VIRTIO_NET=0
ATTACH_VIRTIO_SCSI=0
VIRTIO_BOOT=0
ATTACH_VIRTIO_BLK=0
ATTACH_VIRTIO_GPU=0
ATTACH_VIRTIO_GPU_GL=1
ATTACH_VIRTIO_GPU_2ND=0
RENDER_NODE=""
LEGACY_NET=1
USE_USB_TABLET=0
ATTACH_USB=0
USB_DISK=""
ENABLE_PORTAL=0
PORTAL_PORT=9898
PORTAL_SHM=""
ENABLE_SMB=0
SMB_PORT=4139
ENABLE_AUDIO=0
AUDIO_DEV="virtio-sound"
AUDIO_PORT=6081
AUDIO_FIFO="/tmp/win98-audio-${AUDIO_PORT}.fifo"

usage() {
  cat <<EOF
Usage: $0 [options]

Target & Snapshot Mode:
  --tier 1|2             Select tier1-base.qcow2 (default) or tier2-maxed.qcow2
  --maxed                Tier 2 maxed preset: --tier 2 --full-virtio --usb --portal --smb --audio --ram 3072
  --persist              Write changes directly to the tier image (disables -snapshot)
  --ram <MB>             Guest RAM in MB (default: ${RAM_MB})

Execution & Debugging:
  --tcg                  Disable KVM (enables unlimited GDB software breakpoints & -d int)
  --cpu <model>          Override -cpu (default: host for KVM, pentium3 for TCG)
  --freeze               Start paused (-S) until GDB connects and runs 'continue'
  --trace                Enable QEMU VirtIO tracepoints to logs/qemu-trace.log
  --trace-pattern <glob> Custom QEMU trace glob (implies --trace, default: virtio*)
  --wdeb386              Expose COM1 on tcp:127.0.0.1:${SERIAL_TCP_PORT} for WDEB386
  --no-tail              Do not tail logs/debugcon.log to stdout

VirtIO Devices Under Test:
  --full-virtio          100% Pure VirtIO: Storage + Net + VirtIO-VGA-GL (2D + VirGL 3D)
  --pure-virtio          Pure VirtIO storage + net (--virtio-boot --virtio-net --no-legacy-net)
  --virtio-boot          Boot Win98 C: directly off virtio-scsi-pci (zero IDE HDD/CD!)
  --virtio-net           Attach Legacy 0.9.5 virtio-net-pci on user network
  --no-legacy-net        Do not attach fallback pcnet NIC
  --virtio-scsi          Attach Legacy 0.9.5 virtio-scsi-pci + virtio-test.qcow2
  --virtio-blk           Attach Legacy 0.9.5 virtio-blk-pci + virtio-test.qcow2
  --virtio-gpu           Replace primary -vga std with virtio-vga-gl (2D + VirGL 3D)
  --virtio-gpu-2d        Replace primary -vga std with 2D-only virtio-vga (no EGL)
  --virtio-gpu-2nd       Keep -vga std primary AND attach secondary virtio-gpu-gl-pci
  --rendernode <path>    DRM render node for VirGL 3D (e.g. /dev/dri/renderD128)

Media & Viewer:
  --usb                  Attach USB 2.0 EHCI (addr=0x6) + USB 1.1 UHCI (addr=0x7) for NUSB 3.6
  --usb-disk <path>      Attach a raw USB Mass Storage disk image on EHCI (implies --usb)
  --portal               Start Linux App Portal host daemon on 127.0.0.1:9898 (guest 10.0.2.2:9898)
  --no-portal            Disable Linux App Portal host daemon (overrides --maxed)
  --smb                  Expose shared/ folder to Win98 at \\\\LINUXHOST\\SHARED (localhost SMB1 bridge)
  --no-smb               Disable host SMB bridge (overrides --maxed)
  --audio                Attach Pure VirtIO-Sound 1.0 (PipeWire/PA/ALSA local, or LAN WebAudio on :6081)
  --no-audio             Disable audio device (overrides --maxed)
  --cdrom <path>         Mount custom ISO on ide1-cd0 (default: images/deploy.iso)
  --floppy <path>        Mount custom floppy on A: (default: images/deploy.flp if present)
  --usb-tablet           Attach usb-tablet (not recommended for Win98; default uses vmmouse/QEMouse)
  --vnc-bind <ip>        Bind IP for VNC/noVNC (default: ${VNC_BIND})
  --no-novnc             Do not launch browser noVNC bridge
  -h, --help             Show this help
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --tier)           TIER="$2"; shift 2 ;;
    --maxed)          TIER=2; VIRTIO_BOOT=1; ATTACH_VIRTIO_NET=1; LEGACY_NET=0; ATTACH_VIRTIO_GPU=1; ATTACH_VIRTIO_GPU_GL=1; ATTACH_USB=1; ENABLE_PORTAL=1; ENABLE_SMB=1; ENABLE_AUDIO=1; RAM_MB=3072; shift ;;
    --persist)        PERSIST=1; shift ;;
    --ram)            RAM_MB="$2"; shift 2 ;;
    --tcg)            USE_KVM=0; shift ;;
    --cpu)            CPU_MODEL="$2"; shift 2 ;;
    --freeze)         FREEZE=1; shift ;;
    --trace)          ENABLE_TRACE=1; shift ;;
    --trace-pattern)  ENABLE_TRACE=1; TRACE_PATTERN="$2"; shift 2 ;;
    --wdeb386)        WDEB386=1; shift ;;
    --no-tail)        LIVE_DEBUGCON=0; shift ;;
    --full-virtio)    VIRTIO_BOOT=1; ATTACH_VIRTIO_NET=1; LEGACY_NET=0; ATTACH_VIRTIO_GPU=1; ATTACH_VIRTIO_GPU_GL=1; shift ;;
    --pure-virtio)    VIRTIO_BOOT=1; ATTACH_VIRTIO_NET=1; LEGACY_NET=0; shift ;;
    --virtio-boot)    VIRTIO_BOOT=1; shift ;;
    --virtio-net)     ATTACH_VIRTIO_NET=1; shift ;;
    --no-legacy-net)  LEGACY_NET=0; shift ;;
    --virtio-scsi)    ATTACH_VIRTIO_SCSI=1; shift ;;
    --virtio-blk)     ATTACH_VIRTIO_BLK=1; shift ;;
    --virtio-gpu)     ATTACH_VIRTIO_GPU=1; ATTACH_VIRTIO_GPU_GL=1; shift ;;
    --virtio-gpu-2d)  ATTACH_VIRTIO_GPU=1; ATTACH_VIRTIO_GPU_GL=0; shift ;;
    --virtio-gpu-2nd) ATTACH_VIRTIO_GPU_2ND=1; shift ;;
    --rendernode)     RENDER_NODE="$2"; shift 2 ;;
    --usb)            ATTACH_USB=1; shift ;;
    --usb-disk)       ATTACH_USB=1; USB_DISK="$2"; shift 2 ;;
    --portal)         ENABLE_PORTAL=1; shift ;;
    --no-portal)      ENABLE_PORTAL=0; shift ;;
    --smb)            ENABLE_SMB=1; shift ;;
    --no-smb)         ENABLE_SMB=0; shift ;;
    --audio)          ENABLE_AUDIO=1; shift ;;
    --no-audio)       ENABLE_AUDIO=0; shift ;;
    --cdrom)          EXTRA_CDROM="$2"; shift 2 ;;
    --floppy)         EXTRA_FLOPPY="$2"; shift 2 ;;
    --usb-tablet)     USE_USB_TABLET=1; shift ;;
    --vnc-bind)       VNC_BIND="$2"; shift 2 ;;
    --no-novnc)       ENABLE_NOVNC=0; shift ;;
    -h|--help)        usage; exit 0 ;;
    *)                echo "Unknown argument: $1" >&2; usage; exit 1 ;;
  esac
done

if [[ "${TIER}" == "1" ]]; then
  DISK_IMAGE="${IMAGES_DIR}/tier1-base.qcow2"
elif [[ "${TIER}" == "2" ]]; then
  DISK_IMAGE="${IMAGES_DIR}/tier2-maxed.qcow2"
else
  echo "ERROR: --tier must be 1 or 2" >&2
  exit 1
fi

if [[ ! -f "${DISK_IMAGE}" ]]; then
  echo "ERROR: Disk image not found: ${DISK_IMAGE}" >&2
  echo "Run ./scripts/init-images.sh (or --create-tier2 for Tier 2) first." >&2
  exit 1
fi

if [[ "${ATTACH_VIRTIO_SCSI}" == "1" && "${ATTACH_VIRTIO_BLK}" == "1" ]]; then
  echo "ERROR: Use either --virtio-scsi or --virtio-blk at a time (they share virtio-test.qcow2)." >&2
  exit 1
fi

if [[ -z "${CPU_MODEL}" ]]; then
  if [[ "${USE_KVM}" == "1" ]]; then
    CPU_MODEL="host"
  else
    CPU_MODEL="pentium3"
  fi
fi

# Refresh deploy media automatically if no custom cdrom was specified
if [[ -z "${EXTRA_CDROM}" ]]; then
  "${SCRIPT_DIR}/pack-deploy.sh" >/dev/null
  EXTRA_CDROM="${IMAGES_DIR}/deploy.iso"
fi
if [[ -z "${EXTRA_FLOPPY}" && -f "${IMAGES_DIR}/deploy.flp" ]]; then
  EXTRA_FLOPPY="${IMAGES_DIR}/deploy.flp"
fi

rm -f "${MONITOR_SOCK}" "${QMP_SOCK}"
: > "${DEBUGCON_LOG}"
: > "${TRACE_LOG}"
: > "${SERIAL_LOG}"

TAIL_PID=""
PORTAL_PID=""
SMB_PID=""
AUDIO_BRIDGE_PID=""
cleanup() {
  if [[ -n "${TAIL_PID}" ]] && kill -0 "${TAIL_PID}" 2>/dev/null; then
    kill "${TAIL_PID}" 2>/dev/null || true
    wait "${TAIL_PID}" 2>/dev/null || true
  fi
  if [[ -n "${PORTAL_PID}" ]] && kill -0 "${PORTAL_PID}" 2>/dev/null; then
    kill "${PORTAL_PID}" 2>/dev/null || true
    wait "${PORTAL_PID}" 2>/dev/null || true
  fi
  if [[ -n "${SMB_PID}" ]] && kill -0 "${SMB_PID}" 2>/dev/null; then
    kill -TERM -- -"${SMB_PID}" 2>/dev/null || kill "${SMB_PID}" 2>/dev/null || true
    wait "${SMB_PID}" 2>/dev/null || true
  fi
  if [[ -n "${AUDIO_BRIDGE_PID}" ]] && kill -0 "${AUDIO_BRIDGE_PID}" 2>/dev/null; then
    kill "${AUDIO_BRIDGE_PID}" 2>/dev/null || true
    wait "${AUDIO_BRIDGE_PID}" 2>/dev/null || true
  fi
  rm -f "${AUDIO_FIFO}"
  [[ -n "${PORTAL_SHM}" ]] && rm -f "${PORTAL_SHM}"
  stop_novnc
  rm -f "${MONITOR_SOCK}" "${QMP_SOCK}"
}
trap cleanup EXIT INT TERM

if [[ "${ENABLE_SMB}" == "1" ]]; then
  if [[ -x "${SCRIPT_DIR}/smb-bridge.sh" && -x /usr/sbin/smbd && -x /usr/bin/socat ]]; then
    setsid "${SCRIPT_DIR}/smb-bridge.sh" "${LAB_ROOT}/shared" "${SMB_PORT}" >"${LOGS_DIR}/smb-bridge.log" 2>&1 &
    SMB_PID=$!
    sleep 0.3
  else
    echo "[warn] smb-bridge.sh / smbd / socat missing; skipping --smb" >&2
    ENABLE_SMB=0
  fi
fi

if [[ "${ENABLE_PORTAL}" == "1" ]]; then
  PORTAL_BIN="${LAB_ROOT}/drivers/portal98/portal-hostd"
  if [[ -x "${PORTAL_BIN}" ]]; then
    PORTAL_SHM="/dev/shm/win98-portal-${PORTAL_PORT}.shm"
    truncate -s 16M "${PORTAL_SHM}"
    chmod 666 "${PORTAL_SHM}" 2>/dev/null || true
    pkill -x portal-hostd 2>/dev/null || true
    PORTAL_SHM_PATH="${PORTAL_SHM}" "${PORTAL_BIN}" "${PORTAL_PORT}" >"${LOGS_DIR}/portal-hostd.log" 2>&1 &
    PORTAL_PID=$!
    sleep 0.15
  else
    echo "[warn] portal-hostd not found at ${PORTAL_BIN}; skipping --portal" >&2
  fi
fi

if [[ "${ENABLE_NOVNC}" == "1" ]]; then
  start_novnc "${VNC_BIND}" "${VNC_PORT}" "${NOVNC_PORT}"
fi

# Audio backend auto-detection: local PipeWire/PA/ALSA on bare-metal, or LAN WebAudio FIFO bridge on headless server
AUDIO_DRV="none"
AUDIO_EXTRA_OPTS=""
if [[ "${ENABLE_AUDIO}" == "1" ]]; then
  if [[ -S "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/pipewire-0" ]]; then
    AUDIO_DRV="pipewire"
  elif [[ -S "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/pulse/native" ]]; then
    AUDIO_DRV="pa"
  elif [[ -e /dev/snd/pcmC0D0p ]]; then
    AUDIO_DRV="alsa"
  elif [[ "${ENABLE_NOVNC}" == "1" && -f "${SCRIPT_DIR}/audio-bridge.py" ]]; then
    AUDIO_DRV="wav"
    AUDIO_EXTRA_OPTS=",path=${AUDIO_FIFO},out.frequency=44100,out.channels=2,out.format=s16"
    pkill -u "$(id -un)" -f "[a]udio-bridge.py ${VNC_BIND} ${AUDIO_PORT}" 2>/dev/null || true
    python3 "${SCRIPT_DIR}/audio-bridge.py" "${VNC_BIND}" "${AUDIO_PORT}" "${NOVNC_PORT}" "${AUDIO_FIFO}" >"${LOGS_DIR}/audio-bridge.log" 2>&1 &
    AUDIO_BRIDGE_PID=$!
    for _ in $(seq 1 20); do [[ -p "${AUDIO_FIFO}" ]] && break; sleep 0.05; done
  fi
fi

MODE_LABEL="Tier ${TIER}"
[[ "${VIRTIO_BOOT}" == "1" ]] && MODE_LABEL+=" [VIRTIO-BOOT]"
[[ "${ATTACH_VIRTIO_GPU}" == "1" && "${ATTACH_VIRTIO_GPU_GL}" == "1" ]] && MODE_LABEL+=" [VIRTIO-VGA-GL]"
[[ "${ATTACH_VIRTIO_GPU}" == "1" && "${ATTACH_VIRTIO_GPU_GL}" == "0" ]] && MODE_LABEL+=" [VIRTIO-VGA-2D]"
[[ "${ATTACH_USB}" == "1" ]] && MODE_LABEL+=" [USB2-EHCI/UHCI]"
[[ "${ENABLE_PORTAL}" == "1" ]] && MODE_LABEL+=" [PORTAL]"
[[ "${ENABLE_SMB}" == "1" ]] && MODE_LABEL+=" [SMB]"
[[ "${ENABLE_AUDIO}" == "1" ]] && MODE_LABEL+=" [AUDIO]"
MODE_LABEL+=" [${RAM_MB}MB]"
[[ "${PERSIST}" == "1" ]] && MODE_LABEL+=" [PERSISTENT]" || MODE_LABEL+=" [SNAPSHOT/SAFE]"
[[ "${USE_KVM}" == "1" ]] && MODE_LABEL+=" [KVM]" || MODE_LABEL+=" [TCG]"

print_connection_banner "${MODE_LABEL}" "${VNC_BIND}" "${VNC_PORT}" "${NOVNC_PORT}" "${ENABLE_NOVNC}"
if [[ "${ENABLE_TRACE}" == "1" ]]; then
  echo " VirtIO Trace Log (${TRACE_PATTERN}): ${TRACE_LOG}"
fi
if [[ "${ENABLE_PORTAL}" == "1" ]]; then
  echo " Linux App Portal (localhost):  127.0.0.1:${PORTAL_PORT} (Win98: 10.0.2.2:${PORTAL_PORT}, Zero-Copy SHM: ${PORTAL_SHM:-off})"
fi
if [[ "${ENABLE_SMB}" == "1" ]]; then
  echo " Host Shared Folder (SMB):      \\\\LINUXHOST\\SHARED -> ${LAB_ROOT}/shared (127.0.0.1:${SMB_PORT})"
fi
if [[ "${WDEB386}" == "1" ]]; then
  echo " WDEB386 COM1 TCP (local):      127.0.0.1:${SERIAL_TCP_PORT}"
fi
if [[ "${ENABLE_AUDIO}" == "1" && "${AUDIO_DRV}" == "wav" ]]; then
  echo " Browser Viewer + Live Audio:   http://${VNC_BIND}:${AUDIO_PORT}/  (LAN-only WebAudio 44.1kHz)"
elif [[ "${ENABLE_AUDIO}" == "1" ]]; then
  echo " Host Audio Backend:            ${AUDIO_DRV} (${AUDIO_DEV})"
fi
echo ""

QEMU_ARGS=(
  "${QEMU_BIN}"
  -machine pc,acpi=on,vmport=on,hpet=off
  -m "${RAM_MB}"
  -cpu "${CPU_MODEL}"
  -rtc base=localtime
  -boot order=c,menu=on
  -vnc "${VNC_BIND}:${VNC_DISPLAY}"
  -chardev "file,id=dbg,path=${DEBUGCON_LOG}"
  -device isa-debugcon,iobase=0xe9,chardev=dbg
  -monitor "unix:${MONITOR_SOCK},server,nowait"
  -qmp "unix:${QMP_SOCK},server,nowait"
  -gdb "tcp:127.0.0.1:${GDB_PORT}"
)

if [[ "${VIRTIO_BOOT}" != "1" ]]; then
  QEMU_ARGS+=(
    -drive "file=${DISK_IMAGE},if=ide,index=0,media=disk,format=qcow2"
    -drive "file=${EXTRA_CDROM},if=none,id=cd0,media=cdrom,readonly=on"
    -device ide-cd,bus=ide.1,unit=0,drive=cd0,id=ide1-cd0
  )
fi

if [[ "${USE_USB_TABLET}" == "1" ]]; then
  QEMU_ARGS+=(-usb -device usb-tablet)
fi

if [[ -n "${EXTRA_FLOPPY}" && -f "${EXTRA_FLOPPY}" ]]; then
  QEMU_ARGS+=(-drive "file=${EXTRA_FLOPPY},if=floppy,index=0,format=raw")
fi

if [[ "${USE_KVM}" == "1" ]]; then
  QEMU_ARGS+=(-enable-kvm)
fi

if [[ "${PERSIST}" != "1" ]]; then
  QEMU_ARGS+=(-snapshot)
fi

if [[ "${FREEZE}" == "1" ]]; then
  QEMU_ARGS+=(-S)
fi

if [[ "${WDEB386}" == "1" ]]; then
  QEMU_ARGS+=(-serial "tcp:127.0.0.1:${SERIAL_TCP_PORT},server,nowait")
else
  QEMU_ARGS+=(-serial "file:${SERIAL_LOG}")
fi

# Display configuration
NEED_EGL=0
if [[ "${ATTACH_VIRTIO_GPU}" == "1" && "${ATTACH_VIRTIO_GPU_GL}" == "1" ]]; then
  NEED_EGL=1
elif [[ "${ATTACH_VIRTIO_GPU_2ND}" == "1" && "${ATTACH_VIRTIO_GPU_GL}" == "1" ]]; then
  NEED_EGL=1
fi

if [[ "${NEED_EGL}" == "1" ]]; then
  # Auto-detect real hardware render node first; fall back to vgem + Mesa llvmpipe
  if [[ -z "${RENDER_NODE}" ]]; then
    for rn in /dev/dri/renderD*; do
      [[ -e "${rn}" ]] || continue
      if ! readlink -f "/sys/class/drm/$(basename "${rn}")/device" 2>/dev/null | grep -q vgem; then
        RENDER_NODE="${rn}"
        break
      fi
    done
  fi
  if [[ -z "${RENDER_NODE}" ]]; then
    if [[ ! -e /dev/dri/renderD128 ]]; then
      sudo modprobe vgem 2>/dev/null || true
    fi
    if [[ -e /dev/dri/renderD128 ]]; then
      sudo chmod 666 /dev/dri/renderD128 2>/dev/null || true
      RENDER_NODE="/dev/dri/renderD128"
      export LIBGL_ALWAYS_SOFTWARE=1
    fi
  fi
  if [[ -n "${RENDER_NODE}" ]]; then
    QEMU_ARGS+=(-display "egl-headless,rendernode=${RENDER_NODE}")
  else
    echo "[warn] No DRM render node available; falling back to 2D-only virtio-vga" >&2
    ATTACH_VIRTIO_GPU_GL=0
  fi
fi

if [[ "${ATTACH_VIRTIO_GPU}" == "1" ]]; then
  if [[ "${ATTACH_VIRTIO_GPU_GL}" == "1" ]]; then
    QEMU_ARGS+=(-vga none -device virtio-vga-gl,id=vga0,addr=0x2)
  else
    QEMU_ARGS+=(-vga none -device virtio-vga,id=vga0,addr=0x2)
  fi
else
  QEMU_ARGS+=(-vga std)
fi
if [[ "${ATTACH_VIRTIO_GPU_2ND}" == "1" ]]; then
  GPU2_ADDR="0x6"
  [[ "${ATTACH_USB}" == "1" ]] && GPU2_ADDR="0x8"
  if [[ "${ATTACH_VIRTIO_GPU_GL}" == "1" ]]; then
    QEMU_ARGS+=(-device "virtio-gpu-gl-pci,id=gpu0,addr=${GPU2_ADDR}")
  else
    QEMU_ARGS+=(-device "virtio-gpu-pci,id=gpu0,addr=${GPU2_ADDR}")
  fi
fi

# USB 2.0 EHCI + USB 1.1 UHCI (for Tier 2 NUSB 3.6)
if [[ "${ATTACH_USB}" == "1" ]]; then
  QEMU_ARGS+=(
    -device usb-ehci,id=ehci,bus=pci.0,addr=0x6
    -device piix3-usb-uhci,id=uhci,bus=pci.0,addr=0x7
  )
  if [[ -n "${USB_DISK}" ]]; then
    if [[ ! -f "${USB_DISK}" ]]; then
      echo "ERROR: USB disk image not found: ${USB_DISK}" >&2
      exit 1
    fi
    QEMU_ARGS+=(
      -drive "file=${USB_DISK},if=none,id=usb0,format=raw"
      -device usb-storage,bus=ehci.0,drive=usb0
    )
  fi
fi

# Networking
USERNET_OPTS="user,id=vnet0"
if [[ "${ENABLE_SMB}" == "1" ]]; then
  USERNET_OPTS+=",guestfwd=tcp:10.0.2.4:139-cmd:socat STDIO TCP:127.0.0.1:${SMB_PORT},guestfwd=tcp:10.0.2.4:445-cmd:socat STDIO TCP:127.0.0.1:${SMB_PORT}"
fi
if [[ "${LEGACY_NET}" == "1" ]]; then
  QEMU_ARGS+=(-netdev user,id=legnet0 -device pcnet,netdev=legnet0,addr=0x3)
fi
if [[ "${ATTACH_VIRTIO_NET}" == "1" ]]; then
  QEMU_ARGS+=(-netdev "${USERNET_OPTS}" -device virtio-net-pci,netdev=vnet0,addr=0x5,mac=52:54:00:98:12:34,disable-legacy=off,disable-modern=on)
fi

# Audio (Pure VirtIO-Sound 1.0 at addr=0x8 by default)
if [[ "${ENABLE_AUDIO}" == "1" ]]; then
  if [[ "${AUDIO_DEV}" == "virtio-sound" ]]; then
    QEMU_ARGS+=(-audiodev "${AUDIO_DRV},id=snd0${AUDIO_EXTRA_OPTS}" -device "virtio-sound-pci,audiodev=snd0,addr=0x8")
  elif [[ "${AUDIO_DEV}" == "usb-audio" && "${ATTACH_USB}" == "1" ]]; then
    QEMU_ARGS+=(-audiodev "${AUDIO_DRV},id=snd0${AUDIO_EXTRA_OPTS}" -device "usb-audio,bus=uhci.0,audiodev=snd0")
  else
    QEMU_ARGS+=(-audiodev "${AUDIO_DRV},id=snd0${AUDIO_EXTRA_OPTS}" -device "sb16,audiodev=snd0")
  fi
fi

# Stage-2 Zero-Copy Portal IVSHMEM (16 MB shared framebuffer at PCI 1AF4:1110 addr=0x9)
if [[ "${ENABLE_PORTAL}" == "1" && -n "${PORTAL_SHM}" && -f "${PORTAL_SHM}" ]]; then
  QEMU_ARGS+=(
    -object "memory-backend-file,id=portalmem,share=on,mem-path=${PORTAL_SHM},size=16M"
    -device "ivshmem-plain,memdev=portalmem,addr=0x9"
  )
fi

# VirtIO Storage under test (Legacy 0.9.5 avoids 64-bit PCI BAR4; pinned to addr=0x4 to match Win98 PnP node)
VTEST="${IMAGES_DIR}/virtio-test.qcow2"
if [[ "${VIRTIO_BOOT}" == "1" ]]; then
  [[ -f "${VTEST}" ]] || qemu-img create -f qcow2 "${VTEST}" "${VIRTIO_TEST_DISK_SIZE}" >/dev/null
  QEMU_ARGS+=(
    -device virtio-scsi-pci,id=vscsi0,addr=0x4,disable-legacy=off,disable-modern=on,virtqueue_size=256
    -drive "file=${DISK_IMAGE},if=none,id=osdisk0,format=qcow2"
    -device scsi-hd,bus=vscsi0.0,scsi-id=0,drive=osdisk0,bootindex=1
    -drive "file=${VTEST},if=none,id=vscsidisk0,format=qcow2"
    -device scsi-hd,bus=vscsi0.0,scsi-id=1,drive=vscsidisk0
    -drive "file=${EXTRA_CDROM},if=none,id=vcd0,media=cdrom,readonly=on"
    -device scsi-cd,bus=vscsi0.0,scsi-id=2,drive=vcd0
  )
elif [[ "${ATTACH_VIRTIO_SCSI}" == "1" ]]; then
  [[ -f "${VTEST}" ]] || qemu-img create -f qcow2 "${VTEST}" "${VIRTIO_TEST_DISK_SIZE}" >/dev/null
  QEMU_ARGS+=(
    -device virtio-scsi-pci,id=vscsi0,addr=0x4,disable-legacy=off,disable-modern=on,virtqueue_size=256
    -drive "file=${VTEST},if=none,id=vscsidisk0,format=qcow2"
    -device scsi-hd,bus=vscsi0.0,drive=vscsidisk0
  )
fi
if [[ "${ATTACH_VIRTIO_BLK}" == "1" ]]; then
  [[ -f "${VTEST}" ]] || qemu-img create -f qcow2 "${VTEST}" "${VIRTIO_TEST_DISK_SIZE}" >/dev/null
  QEMU_ARGS+=(
    -drive "file=${VTEST},if=none,id=vblkdisk0,format=qcow2"
    -device virtio-blk-pci,drive=vblkdisk0,disable-legacy=off,disable-modern=on
  )
fi

# Hardware-side VirtIO tracing
if [[ "${ENABLE_TRACE}" == "1" ]]; then
  QEMU_ARGS+=(-trace "${TRACE_PATTERN}" -D "${TRACE_LOG}")
fi

if [[ "${LIVE_DEBUGCON}" == "1" ]]; then
  tail -f "${DEBUGCON_LOG}" &
  TAIL_PID=$!
fi

exec_with_kvm_if_needed "${USE_KVM}" "${QEMU_ARGS[@]}"
