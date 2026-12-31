#!/usr/bin/env bash
# appliance/build-live-iso.sh
#
# Builds a zero-touch Portable / Hardware-Test Live ISO (Ventoy / Rufus / dd ready,
# hybrid BIOS + UEFI) running Debian 13 (Trixie) in RAM without touching internal drives.
# Ideal for:
#   - Testing bare-metal GPUs (AMD / Intel / NVIDIA) on your main PC without wiping SSDs
#   - Carrying a personal portable USB with your own --disk <win98.qcow2> baked in
#
# For permanent bare-metal installations to SSD/NVMe, use the primary official Debian
# Installer ISO built by: ./appliance/build-installer-iso.sh
#
# Consumes a prebuilt --deb <win98-virtio-appliance.deb> (fast, zero recompilation),
# or compiles from source inside the Debian 13 chroot if --deb is omitted.
#
# Usage:
#   sudo ./appliance/build-live-iso.sh \
#     [--deb <win98-virtio-appliance.deb>] [--disk <win98.qcow2>] \
#     [--deploy-iso <deploy.iso>] [--ssh-pubkey <file.pub>] \
#     [--admin-pass <pw>] [--dev-debug] [--out <file.iso>]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LAB_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
# shellcheck source=lib/install-host-stack.sh
source "${SCRIPT_DIR}/lib/install-host-stack.sh"

DEB_PKG=""
SRC_DISK=""
DEPLOY_ISO=""
SSH_PUBKEY=""
ADMIN_PASS=""
DEV_DEBUG=0
OUT_ISO="${SCRIPT_DIR}/out/win98-debian-live.iso"
DEBIAN_SUITE="trixie"
DEBIAN_MIRROR="http://deb.debian.org/debian"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --deb)        DEB_PKG="$2"; shift 2 ;;
    --disk)       SRC_DISK="$2"; shift 2 ;;
    --deploy-iso) DEPLOY_ISO="$2"; shift 2 ;;
    --ssh-pubkey) SSH_PUBKEY="$2"; shift 2 ;;
    --admin-pass) ADMIN_PASS="$2"; shift 2 ;;
    --dev-debug)  DEV_DEBUG=1; shift ;;
    --out)        OUT_ISO="$2"; shift 2 ;;
    --suite)      DEBIAN_SUITE="$2"; shift 2 ;;
    -h|--help)
      cat <<EOF
Usage: sudo $0 [options]
  --deb <file.deb>          Optional: install prebuilt win98-virtio-appliance .deb (auto-detects appliance/out/*.deb)
  --disk <win98.qcow2>      Optional: embed your own Win98SE golden qcow2 for a portable personal USB
  --deploy-iso <deploy.iso> Optional: embed Pure-VirtIO guest drivers ISO (if not already inside --deb)
  --ssh-pubkey <file.pub>   Optional: authorize SSH public key for root & win98 users
  --admin-pass <password>   Optional: set local TTY2 login password for 'win98' user (default: 'live')
  --dev-debug               Development convenience: enables password SSH & root/win98 password 'win98'
  --out <out.iso>           Output ISO path (default: appliance/out/win98-debian-live.iso)
EOF
      exit 0 ;;
    *) echo "Unknown arg: $1" >&2; exit 1 ;;
  esac
done

if [[ "$(id -u)" -ne 0 ]]; then
  echo "ERROR: Run as root (sudo $0 ...)" >&2
  exit 1
fi

for cmd in mmdebstrap mksquashfs qemu-img; do
  command -v "${cmd}" >/dev/null 2>&1 || { echo "ERROR: Missing required tool: ${cmd}" >&2; exit 1; }
done
if [[ -z "${DEB_PKG}" ]]; then
  DEB_PKG="$(ls -1t "${SCRIPT_DIR}"/out/win98-virtio-appliance_*_amd64.deb 2>/dev/null | head -n 1 || true)"
fi
if [[ -n "${DEB_PKG}" && ! -f "${DEB_PKG}" ]]; then
  echo "ERROR: .deb package not found: ${DEB_PKG}" >&2
  exit 1
fi
if [[ -n "${SRC_DISK}" && ! -f "${SRC_DISK}" ]]; then
  echo "ERROR: Win98 disk not found: ${SRC_DISK}" >&2
  exit 1
fi
if [[ -n "${DEPLOY_ISO}" && ! -f "${DEPLOY_ISO}" ]]; then
  echo "ERROR: deploy.iso not found: ${DEPLOY_ISO}" >&2
  exit 1
fi
if [[ -n "${SSH_PUBKEY}" && ! -f "${SSH_PUBKEY}" ]]; then
  echo "ERROR: SSH pubkey not found: ${SSH_PUBKEY}" >&2
  exit 1
fi

WORK_DIR="${SCRIPT_DIR}/out/.live-work"
ROOTFS="${WORK_DIR}/rootfs"
ISO_STAGE="${WORK_DIR}/iso"
mkdir -p "$(dirname "${OUT_ISO}")"

cleanup() {
  set +e
  for sub in dev/pts dev proc sys tmp/iso-stage tmp/iso-out; do
    mountpoint -q "${ROOTFS}/${sub}" && umount -lf "${ROOTFS}/${sub}"
  done
  rm -rf "${WORK_DIR}"
}
trap cleanup EXIT INT TERM

rm -rf "${WORK_DIR}"
mkdir -p "${ROOTFS}" "${ISO_STAGE}/live" "${ISO_STAGE}/boot/grub"

echo "=== [1/6] Bootstrapping Debian ${DEBIAN_SUITE} Live RootFS (Zero-Touch Hardware Test ISO) ==="
LIVE_BASE_PKGS=(
  linux-image-amd64
  live-boot live-boot-initramfs-tools squashfs-tools zstd
  systemd-sysv systemd-resolved udev dbus polkitd kmod
  pciutils mtools xorriso
  grub-pc-bin grub-efi-amd64-bin grub2-common
  iproute2 iputils-ping openssh-server sudo ca-certificates
  avahi-daemon libnss-mdns iwd rfkill
  firmware-nvidia-graphics firmware-misc-nonfree firmware-realtek
  firmware-iwlwifi firmware-intel-graphics firmware-amd-graphics firmware-atheros
)

if [[ -n "${DEB_PKG}" ]]; then
  echo "  Using prebuilt appliance package: ${DEB_PKG} (fast path, no compiler needed!)"
  ALL_PKGS=("${LIVE_BASE_PKGS[@]}" "${WIN98_RUNTIME_PKGS[@]}")
else
  echo "  No prebuilt .deb found -> compiling Stage-3 host daemons inside Debian ${DEBIAN_SUITE} chroot"
  ALL_PKGS=("${LIVE_BASE_PKGS[@]}" "${WIN98_RUNTIME_PKGS[@]}" "${WIN98_BUILD_PKGS[@]}")
fi
PKG_CSV="$(IFS=,; echo "${ALL_PKGS[*]}")"

mmdebstrap --variant=minbase --arch=amd64 --skip=check/empty \
  --components="main,contrib,non-free-firmware" \
  --include="${PKG_CSV}" \
  "${DEBIAN_SUITE}" "${ROOTFS}" "${DEBIAN_MIRROR}"

echo "=== [2/6] Configuring Networking, mDNS, SSH Policy & Appliance Stack ==="
echo "win98host-live" > "${ROOTFS}/etc/hostname"
cat > "${ROOTFS}/etc/hosts" <<'EOF'
127.0.0.1 localhost
127.0.1.1 win98host-live
EOF

mkdir -p "${ROOTFS}/etc/systemd/network" "${ROOTFS}/etc/ssh/sshd_config.d" "${ROOTFS}/usr/share/win98-appliance"

cat > "${ROOTFS}/etc/systemd/network/20-wired.network" <<'EOF'
[Match]
Name=en* eth*

[Network]
DHCP=yes
MulticastDNS=yes
EOF

cat > "${ROOTFS}/etc/systemd/network/25-wireless.network" <<'EOF'
[Match]
Name=wl*

[Network]
DHCP=yes
MulticastDNS=yes
EOF

if [[ "${DEV_DEBUG}" == "1" ]]; then
  cat > "${ROOTFS}/etc/ssh/sshd_config.d/99-win98-appliance.conf" <<'EOF'
PermitRootLogin yes
PubkeyAuthentication yes
PasswordAuthentication yes
EOF
else
  cat > "${ROOTFS}/etc/ssh/sshd_config.d/99-win98-appliance.conf" <<'EOF'
PermitRootLogin prohibit-password
PubkeyAuthentication yes
PasswordAuthentication no
EOF
fi

cat > "${ROOTFS}/etc/issue" <<'EOF'

======================================================================
 Windows 98 SE Pure-VirtIO Debian 13 Live USB (Zero-Touch Test Mode)
 Hostname: \n.local    LAN IPv4: \4
 Commands: win98-ctl status | diag | install-win98 | logs
 Return to Win98 Kiosk: Ctrl+Alt+F1
======================================================================

EOF

if [[ -n "${DEB_PKG}" ]]; then
  cp "${DEB_PKG}" "${ROOTFS}/tmp/win98-virtio-appliance.deb"
else
  win98_stage_host_sources "${LAB_ROOT}" "${ROOTFS}/tmp/portal-src"
  cp "${SCRIPT_DIR}/lib/install-host-stack.sh" "${ROOTFS}/tmp/portal-src/install-host-stack.sh"
  win98_install_host_scripts "${LAB_ROOT}" "${ROOTFS}" 0
  win98_install_host_tuning "${ROOTFS}"
fi

mount --bind /dev "${ROOTFS}/dev"
mount --bind /dev/pts "${ROOTFS}/dev/pts"
mount -t proc proc "${ROOTFS}/proc"
mount -t sysfs sysfs "${ROOTFS}/sys"

echo "=== [3/6] Installing Appliance Package / Daemons, User Setup & Initramfs ==="
chroot "${ROOTFS}" env DEV_DEBUG="${DEV_DEBUG}" ADMIN_PASS="${ADMIN_PASS}" HAS_DEB="$( [[ -n "${DEB_PKG}" ]] && echo 1 || echo 0 )" /bin/bash -euo pipefail <<'CHROOT_EOF'
export DEBIAN_FRONTEND=noninteractive
export LC_ALL=C

if [[ "${HAS_DEB}" == "1" ]]; then
  dpkg -i /tmp/win98-virtio-appliance.deb
  rm -f /tmp/win98-virtio-appliance.deb
else
  source /tmp/portal-src/install-host-stack.sh
  win98_build_and_install_daemons /tmp/portal-src 1
  rm -rf /tmp/portal-src
  fc-cache -f || true
  apt-mark manual "${WIN98_RUNTIME_PKGS[@]}" >/dev/null
  apt-get purge -y --auto-remove "${WIN98_BUILD_PKGS[@]}" >/dev/null

  useradd -m -d /var/lib/win98 -s /bin/bash -G kvm,video,render,audio,input,plugdev,netdev,cdrom,sudo win98
  WIN98_UID="$(id -u win98)"
  sed -i "s|XDG_RUNTIME_DIR=/run/user/[0-9]*|XDG_RUNTIME_DIR=/run/user/${WIN98_UID}|g" \
    /etc/systemd/system/win98-appliance.service
  mkdir -p /var/lib/win98/shared/Downloads /var/lib/win98/Downloads /var/lib/win98/Documents \
           /var/lib/win98/Pictures /var/lib/win98/Desktop /var/lib/win98-disks/isos /mnt/win98/C \
           /var/log/win98-appliance/crashes /var/cache/win98-appliance/updates /run/win98-appliance
  chown -R win98:win98 /var/lib/win98 /var/lib/win98-disks /mnt/win98/C /var/log/win98-appliance /var/cache/win98-appliance
  chmod 750 /var/lib/win98-disks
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
fi

# On Live ISO default, keep auto-poweroff OFF so TTY2/SSH survives Win98 shutdown
sed -i -e 's/^WIN98_SHUTDOWN_ACTION=.*/WIN98_SHUTDOWN_ACTION="stay"/' \
       -e 's/^WIN98_AUTO_POWEROFF=.*/WIN98_AUTO_POWEROFF="0"/' /etc/win98-appliance.conf

# Verify zero missing shared libraries
for bin in /usr/local/bin/win98-compositor /usr/local/bin/portal-hostd /usr/local/bin/win98-fuse; do
  if ldd "${bin}" | grep -q "not found"; then
    echo "ERROR: Missing shared library in ${bin}:" >&2
    ldd "${bin}" >&2
    exit 1
  fi
done

usermod -aG sudo win98 || true
if [[ "${DEV_DEBUG}" == "1" ]]; then
  echo "======================================================================" >&2
  echo " WARNING: --dev-debug ENABLED (WEAK DEFAULT PASSWORDS — DO NOT SHIP!)" >&2
  echo "======================================================================" >&2
  echo "root:win98" | chpasswd
  echo "win98:win98" | chpasswd
elif [[ -n "${ADMIN_PASS}" ]]; then
  printf 'win98:%s\n' "${ADMIN_PASS}" | chpasswd
  passwd -l root
else
  # Live TTY2 console local login (SSH password auth stays disabled!)
  echo "win98:live" | chpasswd
  passwd -l root
fi

apt-get clean
rm -rf /var/lib/apt/lists/*
ssh-keygen -A

systemctl disable smbd nmbd 2>/dev/null || true
systemctl enable systemd-networkd systemd-resolved avahi-daemon iwd seatd ssh cirno-bios.service win98-appliance.service 2>/dev/null || true
update-initramfs -u -k all
CHROOT_EOF

if [[ -n "${SSH_PUBKEY}" ]]; then
  echo "  Authorizing SSH key: ${SSH_PUBKEY}"
  mkdir -p "${ROOTFS}/root/.ssh" "${ROOTFS}/var/lib/win98/.ssh"
  cp "${SSH_PUBKEY}" "${ROOTFS}/root/.ssh/authorized_keys"
  cp "${SSH_PUBKEY}" "${ROOTFS}/var/lib/win98/.ssh/authorized_keys"
  chmod 700 "${ROOTFS}/root/.ssh" "${ROOTFS}/var/lib/win98/.ssh"
  chmod 600 "${ROOTFS}/root/.ssh/authorized_keys" "${ROOTFS}/var/lib/win98/.ssh/authorized_keys"
  chroot "${ROOTFS}" chown -R win98:win98 /var/lib/win98/.ssh
fi

echo "=== [4/6] Staging Optional Win98SE Disk, Drivers ISO & Extracting Kernel/Initrd ==="
if [[ -n "${DEPLOY_ISO}" ]]; then
  install -m 0644 "${DEPLOY_ISO}" "${ROOTFS}/usr/share/win98-appliance/deploy.iso"
  echo "  Embedded Pure-VirtIO guest drivers ISO: ${DEPLOY_ISO}"
elif [[ ! -f "${ROOTFS}/usr/share/win98-appliance/deploy.iso" && -f "${LAB_ROOT}/images/deploy.iso" ]]; then
  install -m 0644 "${LAB_ROOT}/images/deploy.iso" "${ROOTFS}/usr/share/win98-appliance/deploy.iso"
  echo "  Embedded Pure-VirtIO guest drivers ISO: ${LAB_ROOT}/images/deploy.iso"
fi

if [[ -n "${SRC_DISK}" ]]; then
  mkdir -p "${ROOTFS}/var/lib/win98-disks"
  chmod 750 "${ROOTFS}/var/lib/win98-disks"
  cp "${SRC_DISK}" "${ROOTFS}/var/lib/win98-disks/win98-golden.qcow2.bak"
  chmod 444 "${ROOTFS}/var/lib/win98-disks/win98-golden.qcow2.bak"
  chroot "${ROOTFS}" chown -R win98:win98 /var/lib/win98-disks
  echo "  Embedded personal Win98SE golden image: ${SRC_DISK}"
else
  echo "  BYO-Win98 public Live ISO mode: no proprietary Windows disk image embedded."
fi

VMLINUZ="$(ls -1 "${ROOTFS}"/boot/vmlinuz-* | sort -V | tail -n1)"
INITRD="$(ls -1 "${ROOTFS}"/boot/initrd.img-* | sort -V | tail -n1)"
cp "${VMLINUZ}" "${ISO_STAGE}/live/vmlinuz"
cp "${INITRD}"  "${ISO_STAGE}/live/initrd.img"

for sub in dev/pts dev proc sys; do
  mountpoint -q "${ROOTFS}/${sub}" && umount -lf "${ROOTFS}/${sub}"
done

echo "=== [5/6] Compressing Live RootFS -> filesystem.squashfs (zstd) ==="
mksquashfs "${ROOTFS}" "${ISO_STAGE}/live/filesystem.squashfs" \
  -comp zstd -Xcompression-level 9 -b 1M -noappend -no-progress \
  -e boot/vmlinuz-* boot/initrd.img-*

ls -lh "${ISO_STAGE}/live/filesystem.squashfs"

echo "=== [6/6] Building Hybrid BIOS + UEFI Bootable Live ISO (grub-mkrescue) ==="
cat > "${ISO_STAGE}/boot/grub/grub.cfg" <<'GRUBCFG'
set timeout=5
set default=0

insmod all_video
insmod gfxterm
terminal_output console

menuentry "Windows 98 SE Pure-VirtIO Live USB (Auto GPU - Zero-Touch RAM)" {
    linux /live/vmlinuz boot=live components quiet nvidia-drm.modeset=1
    initrd /live/initrd.img
}

menuentry "Windows 98 SE Live USB (Safe Graphics / nomodeset)" {
    linux /live/vmlinuz boot=live components nomodeset
    initrd /live/initrd.img
}

menuentry "Windows 98 SE Live USB (Software VirGL 3D - Nouveau Safe)" {
    linux /live/vmlinuz boot=live components win98.gl=sw
    initrd /live/initrd.img
}

menuentry "Windows 98 SE Live USB (Headless LAN VNC/WebAudio + SSH)" {
    linux /live/vmlinuz boot=live components win98.mode=headless console=tty0 console=ttyS0,115200n8
    initrd /live/initrd.img
}

menuentry "Debian 13 Live Debug Shell (SSH + Serial Console, Win98 Stopped)" {
    linux /live/vmlinuz boot=live components systemd.mask=win98-appliance.service console=tty0 console=ttyS0,115200n8
    initrd /live/initrd.img
}
GRUBCFG

for sub in dev dev/pts proc sys; do
  if [[ "${sub}" == "proc" ]]; then mount -t proc proc "${ROOTFS}/proc"
  elif [[ "${sub}" == "sys" ]]; then mount -t sysfs sysfs "${ROOTFS}/sys"
  else mount --bind "/${sub}" "${ROOTFS}/${sub}"; fi
done
mkdir -p "${ROOTFS}/tmp/iso-stage" "${ROOTFS}/tmp/iso-out"
mount --bind "${ISO_STAGE}" "${ROOTFS}/tmp/iso-stage"
mount --bind "$(dirname "${OUT_ISO}")" "${ROOTFS}/tmp/iso-out"

ISO_BASENAME="$(basename "${OUT_ISO}")"
chroot "${ROOTFS}" grub-mkrescue -o "/tmp/iso-out/${ISO_BASENAME}" /tmp/iso-stage -- -volid WIN98LIVEUSB

chown "$(stat -c '%u:%g' "${SCRIPT_DIR}")" "${OUT_ISO}" 2>/dev/null || true
chmod 644 "${OUT_ISO}"
ls -lh "${OUT_ISO}"
file "${OUT_ISO}"
echo "LIVE_ISO_BUILT_OK: ${OUT_ISO}"
