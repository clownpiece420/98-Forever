#!/usr/bin/env bash
# appliance/build-deb.sh
#
# Builds a clean, Debian 13 (Trixie) ABI-matched Debian package:
#   appliance/out/win98-virtio-appliance_<ver>_amd64.deb
#
# Contains all 5 native Stage-3 host binaries (win98-compositor, portal-hostd,
# win98-fuse, libwin98_nv550_sync.so, libVkLayer_win98_nv550_sync.so), appliance
# scripts/daemons, PipeWire RT & Xorg configs, systemd service, optional open-source
# Pure-VirtIO guest drivers ISO (deploy.iso), and optional MIT JHRobotics/patcher9x.
#
# Can be consumed directly by:
#   - Any existing Debian 13 host:  sudo apt install ./win98-virtio-appliance_*.deb
#   - appliance/build-installer-iso.sh (Official Debian 13 d-i bare-metal installer ISO)
#   - appliance/build-live-iso.sh      (Portable / hardware-test Live USB ISO)
#
# Usage:
#   sudo ./appliance/build-deb.sh \
#     [--deploy-iso <deploy.iso>] [--with-patcher9x] [--native] [--out <file.deb>]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LAB_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
# shellcheck source=lib/install-host-stack.sh
source "${SCRIPT_DIR}/lib/install-host-stack.sh"

DEPLOY_ISO=""
WITH_PATCHER9X=0
NATIVE_BUILD=0
DEBIAN_SUITE="trixie"
DEBIAN_MIRROR="http://deb.debian.org/debian"
VERSION="${WIN98_APPLIANCE_VERSION}"
OUT_DEB="${SCRIPT_DIR}/out/win98-virtio-appliance_${VERSION}_amd64.deb"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --deploy-iso)     DEPLOY_ISO="$2"; shift 2 ;;
    --with-patcher9x) WITH_PATCHER9X=1; shift ;;
    --native)         NATIVE_BUILD=1; shift ;;
    --version)        VERSION="$2"; OUT_DEB="${SCRIPT_DIR}/out/win98-virtio-appliance_${VERSION}_amd64.deb"; shift 2 ;;
    --suite)          DEBIAN_SUITE="$2"; shift 2 ;;
    --out)            OUT_DEB="$2"; shift 2 ;;
    -h|--help)
      cat <<EOF
Usage: sudo $0 [options]
  --deploy-iso <deploy.iso>  Embed Pure-VirtIO guest drivers ISO (auto-detects images/deploy.iso)
  --with-patcher9x           Fetch & bundle MIT JHRobotics/patcher9x floppy/win32 helper
  --native                   Compile directly on host (only use when host IS Debian 13 trixie)
  --version <ver>            Package version (default: ${VERSION})
  --out <file.deb>           Output .deb path (default: appliance/out/win98-virtio-appliance_${VERSION}_amd64.deb)
EOF
      exit 0 ;;
    *) echo "Unknown arg: $1" >&2; exit 1 ;;
  esac
done

if [[ "${NATIVE_BUILD}" == "0" && "$(id -u)" -ne 0 ]]; then
  echo "ERROR: Building inside a clean Debian 13 chroot requires root (sudo $0 ...), or pass --native on Debian 13." >&2
  exit 1
fi
command -v dpkg-deb >/dev/null 2>&1 || { echo "ERROR: Missing dpkg-deb" >&2; exit 1; }
if [[ "${NATIVE_BUILD}" == "0" ]]; then
  command -v mmdebstrap >/dev/null 2>&1 || { echo "ERROR: Missing mmdebstrap" >&2; exit 1; }
fi
if [[ -n "${DEPLOY_ISO}" && ! -f "${DEPLOY_ISO}" ]]; then
  echo "ERROR: deploy.iso not found: ${DEPLOY_ISO}" >&2
  exit 1
fi
if [[ -z "${DEPLOY_ISO}" && -f "${LAB_ROOT}/images/deploy.iso" ]]; then
  DEPLOY_ISO="${LAB_ROOT}/images/deploy.iso"
fi

if [[ "${WITH_PATCHER9X}" == "1" ]]; then
  bash "${LAB_ROOT}/scripts/fetch-patcher9x.sh" "${LAB_ROOT}/deploy/patcher9x"
fi

WORK_DIR="${SCRIPT_DIR}/out/.deb-work"
PKG_ROOT="${WORK_DIR}/pkg"
CHROOT_DIR="${WORK_DIR}/trixie-chroot"
mkdir -p "$(dirname "${OUT_DEB}")"

cleanup() {
  set +e
  if [[ -d "${CHROOT_DIR}" ]]; then
    for sub in dev/pts dev proc sys; do
      mountpoint -q "${CHROOT_DIR}/${sub}" && umount -lf "${CHROOT_DIR}/${sub}"
    done
  fi
  rm -rf "${WORK_DIR}"
}
trap cleanup EXIT INT TERM

rm -rf "${WORK_DIR}"
mkdir -p "${PKG_ROOT}/DEBIAN" "${PKG_ROOT}/usr/share/win98-appliance"

echo "=== [1/3] Compiling Stage-3 Host Stack (Debian ${DEBIAN_SUITE} ABI) ==="
if [[ "${NATIVE_BUILD}" == "1" ]]; then
  SRC_STAGE="${WORK_DIR}/src"
  win98_stage_host_sources "${LAB_ROOT}" "${SRC_STAGE}"
  make -C "${SRC_STAGE}" host
  if [[ -f "${SRC_STAGE}/bios/Makefile" ]]; then
    make -C "${SRC_STAGE}/bios" cirno-bios
  fi
  mkdir -p "${PKG_ROOT}/usr/local/bin" "${PKG_ROOT}/usr/local/lib" \
           "${PKG_ROOT}/usr/lib/x86_64-linux-gnu" "${PKG_ROOT}/usr/share/vulkan/implicit_layer.d"
  install -m 0755 "${SRC_STAGE}/win98-compositor"               "${PKG_ROOT}/usr/local/bin/win98-compositor"
  install -m 0755 "${SRC_STAGE}/portal-hostd"                   "${PKG_ROOT}/usr/local/bin/portal-hostd"
  install -m 0755 "${SRC_STAGE}/win98-fuse"                     "${PKG_ROOT}/usr/local/bin/win98-fuse"
  if [[ -x "${SRC_STAGE}/bios/cirno-bios" ]]; then
    install -m 0755 "${SRC_STAGE}/bios/cirno-bios"              "${PKG_ROOT}/usr/local/bin/cirno-bios"
  fi
  install -m 0755 "${SRC_STAGE}/libwin98_nv550_sync.so"         "${PKG_ROOT}/usr/lib/x86_64-linux-gnu/libwin98_nv550_sync.so"
  ln -sf /usr/lib/x86_64-linux-gnu/libwin98_nv550_sync.so       "${PKG_ROOT}/usr/local/lib/libwin98_nv550_sync.so"
  install -m 0755 "${SRC_STAGE}/libVkLayer_win98_nv550_sync.so" "${PKG_ROOT}/usr/lib/x86_64-linux-gnu/libVkLayer_win98_nv550_sync.so"
  install -m 0644 "${SRC_STAGE}/VkLayer_win98_nv550_sync.json"  "${PKG_ROOT}/usr/share/vulkan/implicit_layer.d/VkLayer_win98_nv550_sync.json"
  strip \
    "${PKG_ROOT}/usr/local/bin/win98-compositor" \
    "${PKG_ROOT}/usr/local/bin/portal-hostd" \
    "${PKG_ROOT}/usr/local/bin/win98-fuse" \
    "${PKG_ROOT}/usr/lib/x86_64-linux-gnu/libwin98_nv550_sync.so" \
    "${PKG_ROOT}/usr/lib/x86_64-linux-gnu/libVkLayer_win98_nv550_sync.so"
  [[ -x "${PKG_ROOT}/usr/local/bin/cirno-bios" ]] && strip "${PKG_ROOT}/usr/local/bin/cirno-bios" || true
else
  # Minimal Debian 13 build chroot (fast: only runtime shared libs + build headers)
  CHROOT_LIBS=(
    libwayland-server0 libegl1 libgles2 libglib2.0-0t64
    libx11-6 libxext6 libxtst6 libxfixes3 libxrender1 libxrandr2 libxi6 libxcursor1
    libxcb1 libxcb-present0 libdrm2 libpng16-16t64 zlib1g libfuse3-4
  )
  CHROOT_PKGS=("${CHROOT_LIBS[@]}" "${WIN98_BUILD_PKGS[@]}")
  PKG_CSV="$(IFS=,; echo "${CHROOT_PKGS[*]}")"

  mmdebstrap --variant=minbase --arch=amd64 --skip=check/empty \
    --components="main,contrib,non-free-firmware" \
    --include="${PKG_CSV}" \
    "${DEBIAN_SUITE}" "${CHROOT_DIR}" "${DEBIAN_MIRROR}"

  win98_stage_host_sources "${LAB_ROOT}" "${CHROOT_DIR}/tmp/portal-src"
  cp "${SCRIPT_DIR}/lib/install-host-stack.sh" "${CHROOT_DIR}/tmp/portal-src/install-host-stack.sh"

  mount --bind /dev "${CHROOT_DIR}/dev"
  mount -t proc proc "${CHROOT_DIR}/proc"
  mount -t sysfs sysfs "${CHROOT_DIR}/sys"

  chroot "${CHROOT_DIR}" /bin/bash -euo pipefail <<'CHROOT_EOF'
export DEBIAN_FRONTEND=noninteractive
export LC_ALL=C
source /tmp/portal-src/install-host-stack.sh
win98_build_and_install_daemons /tmp/portal-src 1

# Verify shared library linkage against Debian 13 runtime libs (after purging -dev headers!)
apt-mark manual \
  libwayland-server0 libegl1 libgles2 libglib2.0-0t64 \
  libx11-6 libxext6 libxtst6 libxfixes3 libxrender1 libxrandr2 libxi6 libxcursor1 \
  libxcb1 libxcb-present0 libdrm2 libpng16-16t64 zlib1g libfuse3-4 >/dev/null
apt-get purge -y --auto-remove "${WIN98_BUILD_PKGS[@]}" >/dev/null
for bin in /usr/local/bin/win98-compositor /usr/local/bin/portal-hostd /usr/local/bin/win98-fuse /usr/local/bin/cirno-bios; do
  if [ -x "${bin}" ] && ldd "${bin}" | grep -q "not found"; then
    echo "ERROR: Missing shared library in ${bin}:" >&2
    ldd "${bin}" >&2
    exit 1
  fi
done
CHROOT_EOF

  for sub in dev proc sys; do
    mountpoint -q "${CHROOT_DIR}/${sub}" && umount -lf "${CHROOT_DIR}/${sub}"
  done

  mkdir -p "${PKG_ROOT}/usr/local/bin" "${PKG_ROOT}/usr/local/lib" \
           "${PKG_ROOT}/usr/lib/x86_64-linux-gnu" "${PKG_ROOT}/usr/share/vulkan/implicit_layer.d"
  cp -a "${CHROOT_DIR}/usr/local/bin/win98-compositor"               "${PKG_ROOT}/usr/local/bin/"
  cp -a "${CHROOT_DIR}/usr/local/bin/portal-hostd"                   "${PKG_ROOT}/usr/local/bin/"
  cp -a "${CHROOT_DIR}/usr/local/bin/win98-fuse"                     "${PKG_ROOT}/usr/local/bin/"
  if [[ -x "${CHROOT_DIR}/usr/local/bin/cirno-bios" ]]; then
    cp -a "${CHROOT_DIR}/usr/local/bin/cirno-bios"                   "${PKG_ROOT}/usr/local/bin/"
  fi
  cp -a "${CHROOT_DIR}/usr/lib/x86_64-linux-gnu/libwin98_nv550_sync.so" "${PKG_ROOT}/usr/lib/x86_64-linux-gnu/"
  ln -sf /usr/lib/x86_64-linux-gnu/libwin98_nv550_sync.so            "${PKG_ROOT}/usr/local/lib/libwin98_nv550_sync.so"
  cp -a "${CHROOT_DIR}/usr/lib/x86_64-linux-gnu/libVkLayer_win98_nv550_sync.so" "${PKG_ROOT}/usr/lib/x86_64-linux-gnu/"
  cp -a "${CHROOT_DIR}/usr/share/vulkan/implicit_layer.d/VkLayer_win98_nv550_sync.json" "${PKG_ROOT}/usr/share/vulkan/implicit_layer.d/"
fi

echo "=== [2/3] Staging Appliance Scripts, Configs, Pure-VirtIO deploy.iso & Maintainer Hooks ==="
WIN98_APPLIANCE_VERSION="${VERSION}" win98_install_host_scripts "${LAB_ROOT}" "${PKG_ROOT}" 0
win98_install_host_tuning "${PKG_ROOT}"

if [[ -n "${DEPLOY_ISO}" ]]; then
  install -m 0644 "${DEPLOY_ISO}" "${PKG_ROOT}/usr/share/win98-appliance/deploy.iso"
  echo "  Bundled Pure-VirtIO guest drivers ISO: ${DEPLOY_ISO}"
else
  echo "  Note: no deploy.iso found (build with 'make deploy-iso' to bundle guest drivers)."
fi

if [[ -f "${LAB_ROOT}/deploy/patcher9x/patcher9x-boot.ima" ]]; then
  mkdir -p "${PKG_ROOT}/usr/share/win98-appliance/patcher9x"
  install -m 0644 "${LAB_ROOT}/deploy/patcher9x/patcher9x-boot.ima" \
    "${PKG_ROOT}/usr/share/win98-appliance/patcher9x/patcher9x-boot.ima"
  if [[ -d "${LAB_ROOT}/deploy/patcher9x/win32" ]]; then
    cp -a "${LAB_ROOT}/deploy/patcher9x/win32" "${PKG_ROOT}/usr/share/win98-appliance/patcher9x/"
  fi
  if [[ -f "${LAB_ROOT}/deploy/patcher9x/README.TXT" ]]; then
    install -m 0644 "${LAB_ROOT}/deploy/patcher9x/README.TXT" \
      "${PKG_ROOT}/usr/share/win98-appliance/patcher9x/README.TXT"
  fi
  echo "  Bundled MIT JHRobotics/patcher9x helper."
fi

INSTALLED_KB="$(du -sk "${PKG_ROOT}" | awk '{print $1}')"
DEPS_CSV="$(win98_deb_depends_csv)"

cat > "${PKG_ROOT}/DEBIAN/control" <<EOF
Package: win98-virtio-appliance
Version: ${VERSION}
Section: misc
Priority: optional
Architecture: amd64
Maintainer: Win98 Pure-VirtIO Appliance Maintainers <noreply@localhost>
Installed-Size: ${INSTALLED_KB}
Depends: ${DEPS_CSV}, sudo, pciutils, ca-certificates
Recommends: avahi-daemon, libnss-mdns, iwd, rfkill, firmware-amd-graphics, firmware-intel-graphics, firmware-nvidia-graphics, firmware-misc-nonfree
Description: Windows 98 SE Pure-VirtIO Debian 13 Micro-Host Appliance
 Runs Windows 98 SE over 100% Pure-VirtIO (storage, network, 2D/VirGL 3D GPU,
 PipeWire sound, VirtIO-9P, and seamless/raw FPS mouse) with a custom Stage-3
 GPU-to-GPU Direct-Flip GLES3/Wayland compositor and native Linux App Portal.
EOF

cat > "${PKG_ROOT}/DEBIAN/conffiles" <<'EOF'
/etc/win98-appliance.conf
EOF

cat > "${PKG_ROOT}/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e

case "$1" in
  configure)
    if ! id -u win98 >/dev/null 2>&1; then
      useradd -m -d /var/lib/win98 -s /bin/bash -G kvm,video,render,audio,input,plugdev,netdev,cdrom win98
    else
      usermod -aG kvm,video,render,audio,input,plugdev,netdev,cdrom win98 || true
    fi

    # Preserve configured appliance runtime user (e.g. desktop user created during Debian install)
    SVC_USER="win98"
    SVC_HOME="/var/lib/win98"
    if [ -f /etc/win98-appliance.conf ]; then
      CONF_USER="$(awk -F= '$1=="WIN98_USER"{gsub(/"|\x27/,"",$2); print $2; exit}' /etc/win98-appliance.conf 2>/dev/null || true)"
      if [ -n "${CONF_USER}" ] && id -u "${CONF_USER}" >/dev/null 2>&1; then
        SVC_USER="${CONF_USER}"
        SVC_HOME="$(getent passwd "${SVC_USER}" | cut -d: -f6)"
        [ -n "${SVC_HOME}" ] || SVC_HOME="/home/${SVC_USER}"
        usermod -aG kvm,video,render,audio,input,plugdev,netdev,cdrom "${SVC_USER}" || true
      fi
    fi

    SVC_UID="$(id -u "${SVC_USER}")"
    mkdir -p "${SVC_HOME}/shared/Downloads" \
             "${SVC_HOME}/Downloads" \
             "${SVC_HOME}/Documents" \
             "${SVC_HOME}/Pictures" \
             "${SVC_HOME}/Desktop" \
             /var/lib/win98-disks/isos \
             /mnt/win98 \
             /var/log/win98-appliance/crashes \
             /var/cache/win98-appliance/updates \
             /run/win98-appliance \
             /usr/share/win98-appliance
    chown -R "${SVC_USER}:${SVC_USER}" "${SVC_HOME}/shared" /var/lib/win98-disks /var/log/win98-appliance /var/cache/win98-appliance
    # On package upgrade (dpkg passes previous version in $2), flag deferred Win98 guest driver sync
    if [ -n "${2:-}" ] && [ -f /usr/share/win98-appliance/deploy.iso ]; then
      printf '{"target_version": "%s"}\n' "$(cat /usr/share/win98-appliance/VERSION 2>/dev/null || echo 1.0.0)" \
        > /var/cache/win98-appliance/updates/pending-guest-sync.json
      chown "${SVC_USER}:${SVC_USER}" /var/cache/win98-appliance/updates/pending-guest-sync.json || true
    fi
    chown "${SVC_USER}:${SVC_USER}" "${SVC_HOME}/Downloads" "${SVC_HOME}/Documents" "${SVC_HOME}/Pictures" "${SVC_HOME}/Desktop" 2>/dev/null || true
    if [ "${SVC_USER}" = "win98" ]; then
      chown -R win98:win98 /var/lib/win98
    fi
    if ! grep -qs ' /mnt/win98/C ' /proc/mounts; then
      mkdir -p /mnt/win98/C
      chown "${SVC_USER}:${SVC_USER}" /mnt/win98 /mnt/win98/C
    else
      chown "${SVC_USER}:${SVC_USER}" /mnt/win98 || true
    fi
    chmod 750 /var/lib/win98-disks

    if [ -f /etc/systemd/system/win98-appliance.service ]; then
      sed -i \
        -e "s|^User=.*|User=${SVC_USER}|g" \
        -e "s|^Group=.*|Group=${SVC_USER}|g" \
        -e "s|^Environment=HOME=.*|Environment=HOME=${SVC_HOME}|g" \
        -e "s|XDG_RUNTIME_DIR=/run/user/[0-9]*|XDG_RUNTIME_DIR=/run/user/${SVC_UID}|g" \
        /etc/systemd/system/win98-appliance.service
    fi

    mkdir -p /etc/sudoers.d
    cat > /etc/sudoers.d/win98-appliance <<SUDOEOF
# Strictly scoped privilege list for the Win98 appliance service account (${SVC_USER})
${SVC_USER} ALL=(root) NOPASSWD: \\
  /usr/local/bin/win98-ctl finish-install --no-start, \\
  /usr/local/bin/win98-ctl finish-install --no-start --ram [0-9][0-9][0-9], \\
  /usr/local/bin/win98-ctl finish-install --no-start --ram [0-9][0-9][0-9][0-9], \\
  /usr/local/bin/win98-ctl set-ram [0-9][0-9][0-9], \\
  /usr/local/bin/win98-ctl set-ram [0-9][0-9][0-9][0-9], \\
  /usr/local/bin/win98-ctl apply-bios-conf, \\
  /usr/local/bin/win98-ctl install-staged-deb, \\
  /usr/local/bin/win98-ctl remove-staged-pkg, \\
  /usr/local/bin/win98-ctl mount-host-drive, \\
  /usr/local/bin/win98-ctl mount-net-drive, \\
  /usr/local/bin/win98-ctl unmount-host-drive, \\
  /usr/local/bin/win98-ctl unmount-all-host-drives, \\
  /usr/local/bin/win98-ctl set-host-time, \\
  /usr/local/bin/win98-ctl update --yes, \\
  /usr/local/bin/win98-ctl update --yes --no-restart, \\
  /bin/systemctl poweroff, \\
  /bin/systemctl reboot, \\
  /bin/systemctl restart win98-appliance.service, \\
  /usr/bin/systemctl poweroff, \\
  /usr/bin/systemctl reboot, \\
  /usr/bin/systemctl restart win98-appliance.service
SUDOEOF
    chmod 440 /etc/sudoers.d/win98-appliance

    ldconfig >/dev/null 2>&1 || true
    fc-cache -f >/dev/null 2>&1 || true
    sysctl -p /etc/sysctl.d/99-win98-userns.conf >/dev/null 2>&1 || true
    if [ -w /sys/kernel/mm/transparent_hugepage/shmem_enabled ]; then
      echo within_size > /sys/kernel/mm/transparent_hugepage/shmem_enabled 2>/dev/null || true
    fi
    if [ -w /sys/kernel/mm/hugepages/hugepages-2048kB/nr_overcommit_hugepages ]; then
      echo 2048 > /sys/kernel/mm/hugepages/hugepages-2048kB/nr_overcommit_hugepages 2>/dev/null || true
    fi

    # Keep system smbd disabled so our unprivileged localhost-only win98-smb-bridge owns SMB1
    systemctl disable smbd nmbd >/dev/null 2>&1 || true
    systemctl enable seatd.service cirno-bios.service win98-appliance.service >/dev/null 2>&1 || true
    if command -v update-initramfs >/dev/null 2>&1; then
      update-initramfs -u >/dev/null 2>&1 || true
    fi
    if [ -d /run/systemd/system ]; then
      systemctl daemon-reload >/dev/null 2>&1 || true
    fi
    ;;
esac

exit 0
EOF
chmod 0755 "${PKG_ROOT}/DEBIAN/postinst"

cat > "${PKG_ROOT}/DEBIAN/prerm" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "remove" ] && [ -d /run/systemd/system ]; then
  systemctl stop win98-appliance.service cirno-bios.service >/dev/null 2>&1 || true
  systemctl disable win98-appliance.service cirno-bios.service >/dev/null 2>&1 || true
fi
exit 0
EOF
chmod 0755 "${PKG_ROOT}/DEBIAN/prerm"

echo "=== [3/3] Packing Debian Package -> ${OUT_DEB} ==="
dpkg-deb --build --root-owner-group "${PKG_ROOT}" "${OUT_DEB}"
chown "$(stat -c '%u:%g' "${SCRIPT_DIR}")" "${OUT_DEB}" 2>/dev/null || true
chmod 644 "${OUT_DEB}"

ls -lh "${OUT_DEB}"
dpkg-deb -I "${OUT_DEB}" | sed -n '1,20p'
echo "DEB_BUILT_OK: ${OUT_DEB}"
