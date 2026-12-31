#!/usr/bin/env bash
# appliance/build-appliance-image.sh
#
# Reproducibly builds a bootable hybrid BIOS + UEFI x86_64 Debian 13 (Trixie) Stable
# micro-host disk image containing the complete Stage-3 Direct-Flip Compositor,
# Portal XWM, FUSE3 bridge, NV550 sync layers, PipeWire RT tuning, and optional
# embedded Windows 98 SE disk or BYO-Win98 first-boot setup.
#
# Usage:
#   sudo ./appliance/build-appliance-image.sh \
#     [--disk <win98.qcow2>] [--deploy-iso <deploy.iso>] \
#     [--ssh-pubkey <file.pub>] [--admin-pass <pw>] [--dev-debug] \
#     [--size 8G] [--out <file.qcow2>]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LAB_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
# shellcheck source=lib/install-host-stack.sh
source "${SCRIPT_DIR}/lib/install-host-stack.sh"

SRC_DISK=""
DEPLOY_ISO=""
SSH_PUBKEY=""
ADMIN_PASS=""
DEV_DEBUG=0
OUT_IMG="${SCRIPT_DIR}/out/win98-debian-appliance.qcow2"
IMG_SIZE="8G"
DEBIAN_SUITE="trixie"
DEBIAN_MIRROR="http://deb.debian.org/debian"
NBD_DEV="/dev/nbd3"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --disk)       SRC_DISK="$2"; shift 2 ;;
    --deploy-iso) DEPLOY_ISO="$2"; shift 2 ;;
    --ssh-pubkey) SSH_PUBKEY="$2"; shift 2 ;;
    --admin-pass) ADMIN_PASS="$2"; shift 2 ;;
    --dev-debug)  DEV_DEBUG=1; shift ;;
    --out)        OUT_IMG="$2"; shift 2 ;;
    --size)       IMG_SIZE="$2"; shift 2 ;;
    --suite)      DEBIAN_SUITE="$2"; shift 2 ;;
    --nbd)        NBD_DEV="$2"; shift 2 ;;
    -h|--help)
      cat <<EOF
Usage: sudo $0 [options]
  --disk <win98.qcow2>      Optional: embed your own Win98SE golden qcow2 (omitting builds BYO-Win98 image)
  --deploy-iso <deploy.iso> Optional: embed open-source Pure-VirtIO guest drivers ISO
  --ssh-pubkey <file.pub>   Optional: authorize SSH public key for root & win98 users
  --admin-pass <password>   Optional: set local TTY2 login password for 'win98' user (default: locked unless set)
  --dev-debug               Development convenience: enables password SSH & root/win98 password 'win98'
  --size <8G>               Target qcow2 disk size (default: 8G)
  --out <out.qcow2>         Output image path (default: appliance/out/win98-debian-appliance.qcow2)
EOF
      exit 0 ;;
    *) echo "Unknown arg: $1" >&2; exit 1 ;;
  esac
done

if [[ "$(id -u)" -ne 0 ]]; then
  echo "ERROR: Run as root (sudo $0 ...)" >&2
  exit 1
fi

for cmd in mmdebstrap parted mkfs.fat mkfs.ext4 qemu-img qemu-nbd; do
  command -v "${cmd}" >/dev/null 2>&1 || { echo "ERROR: Missing required tool: ${cmd}" >&2; exit 1; }
done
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

mkdir -p "$(dirname "${OUT_IMG}")"
MNT="/tmp/win98-appliance-build-mnt"
RAW_TMP="${OUT_IMG}.tmp.qcow2"
rm -f "${RAW_TMP}"

cleanup() {
  set +e
  for sub in dev/pts dev proc sys run boot/efi; do
    mountpoint -q "${MNT}/${sub}" && umount -lf "${MNT}/${sub}"
  done
  mountpoint -q "${MNT}" && umount -lf "${MNT}"
  rmdir "${MNT}" 2>/dev/null || true
  qemu-nbd -d "${NBD_DEV}" >/dev/null 2>&1 || true
}
trap cleanup EXIT INT TERM

echo "=== [1/7] Creating ${IMG_SIZE} Hybrid BIOS+UEFI GPT Disk Image ==="
qemu-img create -f qcow2 "${RAW_TMP}" "${IMG_SIZE}"
modprobe nbd max_part=8 2>/dev/null || true
qemu-nbd -d "${NBD_DEV}" >/dev/null 2>&1 || true
qemu-nbd -c "${NBD_DEV}" "${RAW_TMP}"
sleep 0.4

parted -s "${NBD_DEV}" \
  mklabel gpt \
  mkpart primary 1MiB 3MiB \
  set 1 bios_grub on \
  mkpart primary fat32 3MiB 131MiB \
  set 2 esp on \
  mkpart primary ext4 131MiB 100%

partprobe "${NBD_DEV}" 2>/dev/null || true
sleep 0.5

mkfs.fat -F 32 -n WIN98EFI "${NBD_DEV}p2"
mkfs.ext4 -q -F -L WIN98HOST "${NBD_DEV}p3"

mkdir -p "${MNT}"
mount "${NBD_DEV}p3" "${MNT}"
mkdir -p "${MNT}/boot/efi"
mount "${NBD_DEV}p2" "${MNT}/boot/efi"

echo "=== [2/7] Bootstrapping Minimal Debian ${DEBIAN_SUITE} Stable RootFS via mmdebstrap ==="
BASE_PKGS=(
  linux-image-amd64
  systemd-sysv systemd-resolved udev dbus polkitd kmod
  grub-pc-bin grub-efi-amd64-bin grub2-common
  iproute2 iputils-ping openssh-server sudo ca-certificates
  avahi-daemon libnss-mdns iwd rfkill
  firmware-nvidia-graphics firmware-misc-nonfree firmware-realtek
  firmware-iwlwifi firmware-intel-graphics firmware-amd-graphics firmware-atheros
)
ALL_PKGS=("${BASE_PKGS[@]}" "${WIN98_RUNTIME_PKGS[@]}" "${WIN98_BUILD_PKGS[@]}")
PKG_CSV="$(IFS=,; echo "${ALL_PKGS[*]}")"

mmdebstrap --variant=minbase --arch=amd64 --skip=check/empty \
  --components="main,contrib,non-free-firmware" \
  --include="${PKG_CSV}" \
  "${DEBIAN_SUITE}" "${MNT}" "${DEBIAN_MIRROR}"

echo "=== [3/7] Configuring Base System, Fstab, Networking & Appliance Files ==="
ROOT_UUID="$(blkid -s UUID -o value "${NBD_DEV}p3")"
EFI_UUID="$(blkid -s UUID -o value "${NBD_DEV}p2")"

cat > "${MNT}/etc/fstab" <<EOF
UUID=${ROOT_UUID}  /          ext4  errors=remount-ro,noatime  0  1
UUID=${EFI_UUID}   /boot/efi  vfat  umask=0077                 0  2
EOF

echo "win98host" > "${MNT}/etc/hostname"
cat > "${MNT}/etc/hosts" <<'EOF'
127.0.0.1 localhost
127.0.1.1 win98host
EOF

mkdir -p "${MNT}/etc/systemd/network" "${MNT}/etc/ssh/sshd_config.d" "${MNT}/etc/X11" \
         "${MNT}/etc/modprobe.d" "${MNT}/usr/share/win98-appliance"

cat > "${MNT}/etc/systemd/network/20-wired.network" <<'EOF'
[Match]
Name=en* eth*

[Network]
DHCP=yes
MulticastDNS=yes
EOF

cat > "${MNT}/etc/systemd/network/25-wireless.network" <<'EOF'
[Match]
Name=wl*

[Network]
DHCP=yes
MulticastDNS=yes
EOF

cat > "${MNT}/etc/X11/Xwrapper.config" <<'EOF'
allowed_users=anybody
needs_root_rights=auto
EOF

cat > "${MNT}/etc/modprobe.d/nvidia-modeset.conf" <<'EOF'
options nvidia-drm modeset=1 fbdev=1
EOF

if [[ "${DEV_DEBUG}" == "1" ]]; then
  cat > "${MNT}/etc/ssh/sshd_config.d/99-win98-appliance.conf" <<'EOF'
PermitRootLogin yes
PubkeyAuthentication yes
PasswordAuthentication yes
EOF
else
  cat > "${MNT}/etc/ssh/sshd_config.d/99-win98-appliance.conf" <<'EOF'
PermitRootLogin prohibit-password
PubkeyAuthentication yes
PasswordAuthentication no
EOF
fi

win98_stage_host_sources "${LAB_ROOT}" "${MNT}/tmp/portal-src"
cp "${SCRIPT_DIR}/lib/install-host-stack.sh" "${MNT}/tmp/portal-src/install-host-stack.sh"
win98_install_host_scripts "${LAB_ROOT}" "${MNT}" 0
win98_install_host_tuning "${MNT}"

mount --bind /dev "${MNT}/dev"
mount --bind /dev/pts "${MNT}/dev/pts"
mount -t proc proc "${MNT}/proc"
mount -t sysfs sysfs "${MNT}/sys"

echo "=== [4/7] Compiling Stage-3 Host Stack Natively & Enabling Services ==="
chroot "${MNT}" env DEV_DEBUG="${DEV_DEBUG}" ADMIN_PASS="${ADMIN_PASS}" /bin/bash -euo pipefail <<'CHROOT_EOF'
export DEBIAN_FRONTEND=noninteractive
export LC_ALL=C
source /tmp/portal-src/install-host-stack.sh

win98_build_and_install_daemons /tmp/portal-src 1
rm -rf /tmp/portal-src
fc-cache -f || true

# Purge build-only headers while preserving every WIN98_RUNTIME_PKGS library
apt-mark manual "${WIN98_RUNTIME_PKGS[@]}" >/dev/null
apt-get purge -y --auto-remove "${WIN98_BUILD_PKGS[@]}" >/dev/null
apt-get clean
rm -rf /var/lib/apt/lists/*

# Verify zero missing shared libraries after purging build headers
for bin in /usr/local/bin/win98-compositor /usr/local/bin/portal-hostd /usr/local/bin/win98-fuse; do
  if ldd "${bin}" | grep -q "not found"; then
    echo "ERROR: Missing shared library in ${bin}:" >&2
    ldd "${bin}" >&2
    exit 1
  fi
done

useradd -m -d /var/lib/win98 -s /bin/bash -G kvm,video,render,audio,input,plugdev,netdev,sudo win98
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
  passwd -l root
  passwd -l win98
fi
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

WIN98_UID="$(id -u win98)"
sed -i "s|XDG_RUNTIME_DIR=/run/user/1000|XDG_RUNTIME_DIR=/run/user/${WIN98_UID}|g" \
  /etc/systemd/system/win98-appliance.service

mkdir -p /var/lib/win98/shared/Downloads /var/lib/win98/Downloads /var/lib/win98/Documents \
         /var/lib/win98/Pictures /var/lib/win98/Desktop /var/lib/win98-disks/isos /mnt/win98/C \
         /var/log/win98-appliance/crashes /var/cache/win98-appliance/updates /run/win98-appliance
chown -R win98:win98 /var/lib/win98 /var/lib/win98-disks /mnt/win98/C /var/log/win98-appliance /var/cache/win98-appliance
chmod 750 /var/lib/win98-disks

cat > /etc/default/grub <<'GRUBCFG'
GRUB_DEFAULT=0
GRUB_TIMEOUT=0
GRUB_TIMEOUT_STYLE=hidden
GRUB_DISTRIBUTOR="Win98SE Pure-VirtIO Appliance"
GRUB_CMDLINE_LINUX_DEFAULT="quiet loglevel=3 vt.global_cursor_default=0"
GRUB_CMDLINE_LINUX="console=tty0 console=ttyS0,115200n8"
GRUB_TERMINAL="console serial"
GRUB_SERIAL_COMMAND="serial --speed=115200 --unit=0 --word=8 --parity=no --stop=1"
GRUBCFG

systemctl disable smbd nmbd 2>/dev/null || true
systemctl enable systemd-networkd systemd-resolved avahi-daemon iwd seatd ssh cirno-bios.service win98-appliance.service 2>/dev/null || true
CHROOT_EOF

if [[ -n "${SSH_PUBKEY}" ]]; then
  echo "  Authorizing SSH key: ${SSH_PUBKEY}"
  mkdir -p "${MNT}/root/.ssh" "${MNT}/var/lib/win98/.ssh"
  cp "${SSH_PUBKEY}" "${MNT}/root/.ssh/authorized_keys"
  cp "${SSH_PUBKEY}" "${MNT}/var/lib/win98/.ssh/authorized_keys"
  chmod 700 "${MNT}/root/.ssh" "${MNT}/var/lib/win98/.ssh"
  chmod 600 "${MNT}/root/.ssh/authorized_keys" "${MNT}/var/lib/win98/.ssh/authorized_keys"
  chroot "${MNT}" chown -R win98:win98 /var/lib/win98/.ssh
fi

echo "=== [5/7] Installing Dual BIOS + UEFI GRUB Bootloader ==="
chroot "${MNT}" grub-install --target=i386-pc --recheck "${NBD_DEV}"
chroot "${MNT}" grub-install --target=x86_64-efi --efi-directory=/boot/efi --bootloader-id=WIN98HOST --removable --no-nvram
chroot "${MNT}" update-grub

echo "=== [6/7] Staging Optional Win98SE Disk & Open-Source Drivers ISO ==="
if [[ -n "${DEPLOY_ISO}" ]]; then
  install -m 0644 "${DEPLOY_ISO}" "${MNT}/usr/share/win98-appliance/deploy.iso"
elif [[ -f "${LAB_ROOT}/images/deploy.iso" ]]; then
  install -m 0644 "${LAB_ROOT}/images/deploy.iso" "${MNT}/usr/share/win98-appliance/deploy.iso"
fi

if [[ -n "${SRC_DISK}" ]]; then
  mkdir -p "${MNT}/var/lib/win98-disks"
  chmod 750 "${MNT}/var/lib/win98-disks"
  cp "${SRC_DISK}" "${MNT}/var/lib/win98-disks/win98-golden.qcow2.bak"
  chmod 444 "${MNT}/var/lib/win98-disks/win98-golden.qcow2.bak"
  (cd "${MNT}/var/lib/win98-disks" && qemu-img create -f qcow2 -b win98-golden.qcow2.bak -F qcow2 win98.qcow2 >/dev/null)
  chroot "${MNT}" chown -R win98:win98 /var/lib/win98 /var/lib/win98-disks
  echo "Staged immutable golden image + COW working disk inside appliance."
else
  echo "Built clean BYO-Win98 appliance image (no proprietary Windows image embedded)."
fi

echo "=== [7/7] Finalizing Appliance Image ==="
sync
cleanup
trap - EXIT INT TERM

for _ in $(seq 1 20); do pgrep -f "qemu-nbd.*${NBD_DEV}" >/dev/null 2>&1 || break; sleep 0.1; done
mv -f "${RAW_TMP}" "${OUT_IMG}"
qemu-img check "${OUT_IMG}"
ls -lh "${OUT_IMG}"
