#!/usr/bin/env bash
# appliance/install-on-debian.sh
# Converts any fresh Debian 13 (Trixie) Stable x86_64 host into a hardware-agnostic
# Windows 98 SE Pure-VirtIO Micro-Host Appliance (with Stage-3 Direct-Flip GPU Compositor).
#
# Usage:
#   sudo ./appliance/install-on-debian.sh [--deb /path/to/win98-virtio-appliance.deb] [--disk /path/to/win98.qcow2] [--deploy-iso /path/to/deploy.iso] [--headless|--kiosk]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LAB_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
# shellcheck source=lib/install-host-stack.sh
source "${SCRIPT_DIR}/lib/install-host-stack.sh"

DEB_PKG=""
SRC_DISK=""
DEPLOY_ISO=""
FORCE_MODE="auto"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --deb)        DEB_PKG="$2"; shift 2 ;;
    --disk)       SRC_DISK="$2"; shift 2 ;;
    --deploy-iso) DEPLOY_ISO="$2"; shift 2 ;;
    --headless)   FORCE_MODE="headless"; shift ;;
    --kiosk)      FORCE_MODE="kiosk"; shift ;;
    -h|--help)
      echo "Usage: sudo $0 [--deb <win98-virtio-appliance.deb>] [--disk <win98.qcow2>] [--deploy-iso <deploy.iso>] [--headless|--kiosk]"
      exit 0 ;;
    *) echo "Unknown arg: $1" >&2; exit 1 ;;
  esac
done

if [[ "$(id -u)" -ne 0 ]]; then
  echo "ERROR: Please run as root (sudo $0 ...)" >&2
  exit 1
fi

if [[ -n "${DEB_PKG}" ]]; then
  [[ -f "${DEB_PKG}" ]] || { echo "ERROR: .deb package not found: ${DEB_PKG}" >&2; exit 1; }
  echo "=== [1/4] Installing Prebuilt win98-virtio-appliance Package & Debian 13 Dependencies ==="
  export DEBIAN_FRONTEND=noninteractive
  apt-get update
  apt-get install -y --no-install-recommends "$(readlink -f "${DEB_PKG}")"
else
  echo "=== [1/6] Installing Debian 13 Micro-Host Runtime & Build Packages ==="
  export DEBIAN_FRONTEND=noninteractive
  apt-get update
  apt-get install -y --no-install-recommends "${WIN98_RUNTIME_PKGS[@]}" "${WIN98_BUILD_PKGS[@]}"
  # Best-effort bare-metal GPU firmware (available when non-free-firmware is enabled) for seamless GPU swaps
  apt-get install -y --no-install-recommends \
    firmware-misc-nonfree firmware-amd-graphics firmware-intel-graphics firmware-nvidia-graphics 2>/dev/null || true

  echo "=== [2/6] Building Stage-3 Compositor, Portal XWM, FUSE3, CIRNO-9 BIOS & NV550 Sync Layers ==="
  win98_build_and_install_daemons "${LAB_ROOT}/drivers/portal98" 0 "${LAB_ROOT}/appliance/bios"

  echo "=== [3/6] Creating Dedicated 'win98' Appliance User & Directories ==="
  if ! id -u win98 >/dev/null 2>&1; then
    useradd -m -d /var/lib/win98 -s /bin/bash -G kvm,video,render,audio,input,plugdev,netdev,cdrom win98
  else
    usermod -aG kvm,video,render,audio,input,plugdev,netdev,cdrom win98
  fi
  WIN98_UID="$(id -u win98)"
  mkdir -p /var/lib/win98/shared/Downloads /var/lib/win98/Downloads /var/lib/win98/Documents \
           /var/lib/win98/Pictures /var/lib/win98/Desktop /var/lib/win98-disks/isos /mnt/win98/C \
           /var/log/win98-appliance/crashes /var/cache/win98-appliance/updates /run/win98-appliance /usr/share/win98-appliance
  chown -R win98:win98 /var/lib/win98 /var/lib/win98-disks /mnt/win98/C /var/log/win98-appliance /var/cache/win98-appliance /run/win98-appliance
  chmod 750 /var/lib/win98-disks

  mkdir -p /etc/sudoers.d
  cat > /etc/sudoers.d/win98-appliance <<'SUDOEOF'
# Strictly scoped privilege list for the unprivileged 'win98' service account
win98 ALL=(root) NOPASSWD: \
  /usr/local/bin/win98-ctl finish-install --no-start, \
  /usr/local/bin/win98-ctl finish-install --no-start --ram [0-9][0-9][0-9], \
  /usr/local/bin/win98-ctl finish-install --no-start --ram [0-9][0-9][0-9][0-9], \
  /usr/local/bin/win98-ctl set-ram [0-9][0-9][0-9], \
  /usr/local/bin/win98-ctl set-ram [0-9][0-9][0-9][0-9], \
  /usr/local/bin/win98-ctl apply-bios-conf, \
  /usr/local/bin/win98-ctl install-staged-deb, \
  /usr/local/bin/win98-ctl remove-staged-pkg, \
  /usr/local/bin/win98-ctl mount-host-drive, \
  /usr/local/bin/win98-ctl unmount-host-drive, \
  /usr/local/bin/win98-ctl unmount-all-host-drives, \
  /usr/local/bin/win98-ctl set-host-time, \
  /usr/local/bin/win98-ctl update --yes, \
  /usr/local/bin/win98-ctl update --yes --no-restart, \
  /bin/systemctl poweroff, \
  /bin/systemctl reboot, \
  /bin/systemctl restart win98-appliance.service, \
  /usr/bin/systemctl poweroff, \
  /usr/bin/systemctl reboot, \
  /usr/bin/systemctl restart win98-appliance.service
SUDOEOF
  chmod 440 /etc/sudoers.d/win98-appliance

  echo "=== [4/6] Installing Appliance Scripts, PipeWire RT Tuning & Xorg Config ==="
  win98_install_host_scripts "${LAB_ROOT}" "" 1
  win98_install_host_tuning ""
  fc-cache -f || true
  sed -i "s|XDG_RUNTIME_DIR=/run/user/[0-9]*|XDG_RUNTIME_DIR=/run/user/${WIN98_UID}|g" \
    /etc/systemd/system/win98-appliance.service
fi

sed -i "s/^WIN98_MODE=.*/WIN98_MODE=\"${FORCE_MODE}\"/" /etc/win98-appliance.conf
if [[ "${FORCE_MODE}" == "headless" ]]; then
  sed -i -e 's/^WIN98_SHUTDOWN_ACTION=.*/WIN98_SHUTDOWN_ACTION="stay"/' \
         -e 's/^WIN98_AUTO_POWEROFF=.*/WIN98_AUTO_POWEROFF="0"/' /etc/win98-appliance.conf
fi

# Disable system-wide smbd so our localhost-only unprivileged win98-smb-bridge owns SMB1 cleanly
systemctl disable --now smbd nmbd 2>/dev/null || true

echo "=== [5/6] Staging Windows 98 SE Disk & Open-Source Pure-VirtIO Driver Pack ==="
if [[ -n "${DEPLOY_ISO}" && -f "${DEPLOY_ISO}" ]]; then
  install -m 0644 "${DEPLOY_ISO}" /usr/share/win98-appliance/deploy.iso
elif [[ -f "${LAB_ROOT}/images/deploy.iso" ]]; then
  install -m 0644 "${LAB_ROOT}/images/deploy.iso" /usr/share/win98-appliance/deploy.iso
fi

if [[ -n "${SRC_DISK}" && -f "${SRC_DISK}" ]]; then
  mkdir -p /var/lib/win98-disks
  chmod 750 /var/lib/win98-disks
  if [[ ! -f /var/lib/win98-disks/win98-golden.qcow2.bak ]]; then
    cp "${SRC_DISK}" /var/lib/win98-disks/win98-golden.qcow2.bak
    chown win98:win98 /var/lib/win98-disks/win98-golden.qcow2.bak
    chmod 444 /var/lib/win98-disks/win98-golden.qcow2.bak
  fi
  if [[ ! -f /var/lib/win98-disks/win98.qcow2 ]]; then
    (cd /var/lib/win98-disks && qemu-img create -f qcow2 -b win98-golden.qcow2.bak -F qcow2 win98.qcow2 >/dev/null)
    chown win98:win98 /var/lib/win98-disks/win98.qcow2
    chmod 644 /var/lib/win98-disks/win98.qcow2
  fi
  chown win98:win98 /var/lib/win98-disks
else
  echo "[info] No --disk supplied (BYO-Win98 mode). Run 'win98-ctl install-win98 /path/to/win98se.iso'"
  echo "       or place an existing disk at /var/lib/win98-disks/win98.qcow2 before starting."
fi

echo "=== Enabling systemd Appliance & Early CIRNO-9 BIOS Services ==="
systemctl daemon-reload
systemctl enable seatd.service 2>/dev/null || true
systemctl enable cirno-bios.service 2>/dev/null || true
systemctl enable win98-appliance.service
if command -v update-initramfs >/dev/null 2>&1; then
  update-initramfs -u || true
fi

echo ""
echo "======================================================================"
echo " Win98SE Pure-VirtIO Debian Micro-Host Installed!"
echo "   Start now:     sudo systemctl start win98-appliance.service"
echo "   Install Win98: sudo win98-ctl install-win98 /path/to/win98se.iso"
echo "   Check state:   win98-ctl status"
echo "   Host shell:    Ctrl+Alt+F2 (tty2)"
echo "======================================================================"
