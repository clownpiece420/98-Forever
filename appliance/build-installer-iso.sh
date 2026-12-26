#!/usr/bin/env bash
# appliance/build-installer-iso.sh
#
# Builds the PRIMARY bare-metal Installer ISO by repacking the official
# Debian 13 (Trixie) netinst ISO (hybrid BIOS + UEFI, Graphical + Text d-i)
# with:
#   - Prebuilt win98-virtio-appliance_<ver>_amd64.deb (Stage-3 compositor,
#     portal-hostd, win98-fuse, NV550 sync layers, scripts, and deploy.iso)
#   - Native Debian Installer (d-i) cdebconf wizard (10win98-appliance) prompting
#     for guest disk size, Win98SE ISO/qcow2 path (with automatic USB/disk scan),
#     RAM, GPU driver (auto-detecting NVIDIA), kiosk/headless mode, and patches
#   - Standard unmodified Debian 13 partitioning, LUKS/LVM, UEFI/BIOS, Wi-Fi &
#     locale/user setup — zero wheel-reinvention!
#
# Usage:
#   ./appliance/build-installer-iso.sh \
#     [--deb <win98-virtio-appliance.deb>] \
#     [--debian-iso <debian-13-amd64-netinst.iso>] \
#     [--win98-media <win98se.iso|win98.qcow2>] \
#     [--ssh-pubkey <file.pub>] [--debug] \
#     [--offline] [--out <out.iso>]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LAB_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
# shellcheck source=lib/install-host-stack.sh
source "${SCRIPT_DIR}/lib/install-host-stack.sh"

DEBIAN_CD_BASE="https://cdimage.debian.org/debian-cd/current/amd64/iso-cd"
CACHE_DIR="${SCRIPT_DIR}/out/cache"
DEBIAN_ISO=""
DEB_PKG=""
WIN98_MEDIA=""
SSH_PUBKEY=""
DEBUG_MODE=0
OFFLINE_POOL=0
OUT_ISO="${SCRIPT_DIR}/out/win98-debian-installer.iso"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --deb)         DEB_PKG="$2"; shift 2 ;;
    --debian-iso)  DEBIAN_ISO="$2"; shift 2 ;;
    --win98-media) WIN98_MEDIA="$2"; shift 2 ;;
    --ssh-pubkey)  SSH_PUBKEY="$2"; shift 2 ;;
    --debug)       DEBUG_MODE=1; shift ;;
    --offline)     OFFLINE_POOL=1; shift ;;
    --out)         OUT_ISO="$2"; shift 2 ;;
    -h|--help)
      cat <<EOF
Usage: $0 [options]
  --deb <file.deb>          Prebuilt win98-virtio-appliance .deb (auto-detects appliance/out/win98-virtio-appliance_*.deb)
  --debian-iso <file.iso>   Local official Debian 13 amd64 netinst ISO (auto-downloads & SHA-256 verifies if omitted)
  --win98-media <file>      Optional personal build: embed a local win98se.iso or win98.qcow2 under /win98-media/
  --ssh-pubkey <file.pub>   Optional personal/debug build: pre-authorize SSH public key for root, user & win98
  --debug                   Optional debug build: pre-enable WIN98_DEBUG=1 verbose session logging on installed host
  --offline                 Also bundle Debian 13 runtime .deb dependencies into /win98-appliance/pool/ (requires sudo)
  --out <file.iso>          Output ISO path (default: appliance/out/win98-debian-installer.iso)
EOF
      exit 0 ;;
    *) echo "Unknown arg: $1" >&2; exit 1 ;;
  esac
done

command -v xorriso >/dev/null 2>&1 || { echo "ERROR: Missing required tool: xorriso" >&2; exit 1; }

if [[ -z "${DEB_PKG}" ]]; then
  DEB_PKG="$(ls -1t "${SCRIPT_DIR}"/out/win98-virtio-appliance_*_amd64.deb 2>/dev/null | head -n 1 || true)"
fi
if [[ -z "${DEB_PKG}" || ! -f "${DEB_PKG}" ]]; then
  echo "ERROR: win98-virtio-appliance .deb not found. Build it first with: sudo ./appliance/build-deb.sh" >&2
  exit 1
fi
if [[ -n "${WIN98_MEDIA}" && ! -f "${WIN98_MEDIA}" ]]; then
  echo "ERROR: --win98-media file not found: ${WIN98_MEDIA}" >&2
  exit 1
fi
if [[ -n "${SSH_PUBKEY}" && ! -f "${SSH_PUBKEY}" ]]; then
  echo "ERROR: --ssh-pubkey file not found: ${SSH_PUBKEY}" >&2
  exit 1
fi
if [[ "${OFFLINE_POOL}" == "1" && "$(id -u)" -ne 0 ]]; then
  echo "ERROR: --offline requires root (uses mmdebstrap to populate a Debian 13 runtime APT pool)." >&2
  exit 1
fi

mkdir -p "${CACHE_DIR}" "$(dirname "${OUT_ISO}")"

echo "=== [1/4] Locating Official Debian 13 (Trixie) netinst Base ISO ==="
if [[ -z "${DEBIAN_ISO}" ]]; then
  # Reuse cached verified netinst ISO if present, otherwise fetch latest official current release
  CACHED="$(ls -1t "${CACHE_DIR}"/debian-13.*-amd64-netinst.iso 2>/dev/null | head -n 1 || true)"
  if [[ -n "${CACHED}" && -f "${CACHED}" ]]; then
    DEBIAN_ISO="${CACHED}"
    echo "  Using cached Debian 13 netinst ISO: ${DEBIAN_ISO}"
  else
    command -v curl >/dev/null 2>&1 || { echo "ERROR: Need curl to download official Debian 13 netinst ISO" >&2; exit 1; }
    SUM_LINE="$(curl -fsSL "${DEBIAN_CD_BASE}/SHA256SUMS" | awk '$2 ~ /^debian-13\.[0-9.]+-amd64-netinst\.iso$/ {print; exit}')"
    if [[ -z "${SUM_LINE}" ]]; then
      echo "ERROR: Could not parse debian-13.*-amd64-netinst.iso from ${DEBIAN_CD_BASE}/SHA256SUMS" >&2
      exit 1
    fi
    EXPECTED_SHA="$(awk '{print $1}' <<< "${SUM_LINE}")"
    ISO_NAME="$(awk '{print $2}' <<< "${SUM_LINE}")"
    DEBIAN_ISO="${CACHE_DIR}/${ISO_NAME}"
    echo "  Downloading ${ISO_NAME} from cdimage.debian.org..."
    curl -fL --progress-bar "${DEBIAN_CD_BASE}/${ISO_NAME}" -o "${DEBIAN_ISO}"
    echo "${EXPECTED_SHA}  ${DEBIAN_ISO}" | sha256sum -c -
  fi
elif [[ ! -f "${DEBIAN_ISO}" ]]; then
  echo "ERROR: Debian base ISO not found: ${DEBIAN_ISO}" >&2
  exit 1
fi

WORK_DIR="${SCRIPT_DIR}/out/.inst-work"
STAGE="${WORK_DIR}/overlay"
rm -rf "${WORK_DIR}"
mkdir -p "${STAGE}/win98-appliance" "${STAGE}/boot/grub" "${STAGE}/isolinux"

cleanup() {
  set +e
  if [[ -d "${WORK_DIR}/pool-chroot" ]]; then
    for sub in dev/pts dev proc sys; do
      mountpoint -q "${WORK_DIR}/pool-chroot/${sub}" && umount -lf "${WORK_DIR}/pool-chroot/${sub}"
    done
  fi
  rm -rf "${WORK_DIR}"
}
trap cleanup EXIT INT TERM

echo "=== [2/4] Preparing Win98SE Appliance Preseed, Debconf Wizard & Boot Menus ==="
cp "${DEB_PKG}"                                      "${STAGE}/win98-appliance/"
cp "${SCRIPT_DIR}/installer/preseed.cfg"             "${STAGE}/win98-appliance/preseed.cfg"
cp "${SCRIPT_DIR}/installer/win98.templates"         "${STAGE}/win98-appliance/win98.templates"
cp "${SCRIPT_DIR}/installer/10win98-appliance"       "${STAGE}/win98-appliance/10win98-appliance"
chmod 0755 "${STAGE}/win98-appliance/10win98-appliance"

if [[ -n "${WIN98_MEDIA}" ]]; then
  mkdir -p "${STAGE}/win98-media"
  cp "${WIN98_MEDIA}" "${STAGE}/win98-media/$(basename "${WIN98_MEDIA}")"
  echo "  Embedded personal Win98 media into /win98-media/$(basename "${WIN98_MEDIA}")"
fi
if [[ -n "${SSH_PUBKEY}" ]]; then
  install -m 0644 "${SSH_PUBKEY}" "${STAGE}/win98-appliance/authorized_keys"
  echo "========================================================================" >&2
  echo " NOTE: --ssh-pubkey BAKED INTO ISO (PERSONAL / DEBUG BUILD ONLY)" >&2
  echo "   Key: ${SSH_PUBKEY}" >&2
  echo "   Pre-authorizes key-only SSH login for root, created user, and win98." >&2
  echo "   Do NOT publish this ISO as a public release!" >&2
  echo "========================================================================" >&2
fi
if [[ "${DEBUG_MODE}" == "1" ]]; then
  printf '1\n' > "${STAGE}/win98-appliance/debug.flag"
  echo "  Enabled default WIN98_DEBUG=1 verbose session logging (/win98-appliance/debug.flag)"
fi

# Extract original Debian boot configs & md5sum.txt
xorriso -osirrox on -indev "${DEBIAN_ISO}" \
  -extract /boot/grub/grub.cfg "${STAGE}/boot/grub/grub.cfg" \
  -extract /isolinux/gtk.cfg   "${STAGE}/isolinux/gtk.cfg" \
  -extract /isolinux/txt.cfg   "${STAGE}/isolinux/txt.cfg" \
  -extract /isolinux/menu.cfg  "${STAGE}/isolinux/menu.cfg" \
  -extract /md5sum.txt         "${WORK_DIR}/md5sum.orig" \
  >/dev/null 2>&1
chmod u+w "${STAGE}/boot/grub/grub.cfg" "${STAGE}/isolinux/gtk.cfg" \
          "${STAGE}/isolinux/txt.cfg" "${STAGE}/isolinux/menu.cfg" "${WORK_DIR}/md5sum.orig"

PRESEED_ARG="preseed/file=/cdrom/win98-appliance/preseed.cfg"

# Inject preseed/file into UEFI GRUB default Graphical & Text entries (keeping all Debian entries intact)
python3 - "${STAGE}/boot/grub/grub.cfg" "${PRESEED_ARG}" <<'PYEOF'
import sys
path, arg = sys.argv[1], sys.argv[2]
txt = open(path, "r", encoding="utf-8").read()

old_gui = """menuentry --hotkey=g 'Graphical install' {
    set background_color=black
    linux    /install.amd/vmlinuz vga=788 --- quiet 
    initrd   /install.amd/gtk/initrd.gz
}"""
new_gui = f"""menuentry --hotkey=g 'Graphical install (Win98SE)' {{
    set background_color=black
    linux    /install.amd/vmlinuz vga=788 {arg} --- quiet 
    initrd   /install.amd/gtk/initrd.gz
}}"""

old_txt = """menuentry --hotkey=i 'Install' {
    set background_color=black
    linux    /install.amd/vmlinuz vga=788 --- quiet 
    initrd   /install.amd/initrd.gz
}"""
new_txt = f"""menuentry --hotkey=i 'Install - Text (Win98SE)' {{
    set background_color=black
    linux    /install.amd/vmlinuz vga=788 {arg} --- quiet 
    initrd   /install.amd/initrd.gz
}}
menuentry --hotkey=d 'Debug Install - Verbose (Win98SE)' {{
    set background_color=black
    linux    /install.amd/vmlinuz vga=788 {arg} DEBCONF_DEBUG=5 win98.debug=1 --- 
    initrd   /install.amd/initrd.gz
}}
menuentry --hotkey=s 'Install - Serial ttyS0 (Win98SE)' {{
    set background_color=black
    linux    /install.amd/vmlinuz {arg} console=ttyS0,115200n8 DEBIAN_FRONTEND=text win98.debug=1 --- 
    initrd   /install.amd/initrd.gz
}}"""

# Handle trailing space differences cleanly
def replace_flex(src, old, new):
    if old in src:
        return src.replace(old, new, 1), True
    old_ns = old.replace("quiet \n", "quiet\n")
    if old_ns in src:
        return src.replace(old_ns, new, 1), True
    return src, False

txt, ok1 = replace_flex(txt, old_gui, new_gui)
txt, ok2 = replace_flex(txt, old_txt, new_txt)
assert ok1 and ok2, f"Failed to patch grub.cfg entries (ok1={ok1}, ok2={ok2})"
open(path, "w", encoding="utf-8").write(txt)
PYEOF

# Inject preseed/file into BIOS ISOLINUX menu entries (pure ASCII, fits 46-col menu bar cleanly!)
cat > "${STAGE}/isolinux/gtk.cfg" <<EOF
default installgui
label installgui
	menu label ^Graphical install (Win98SE Appliance)
	menu default
	kernel /install.amd/vmlinuz
	append vga=788 ${PRESEED_ARG} initrd=/install.amd/gtk/initrd.gz --- quiet 
EOF

cat > "${STAGE}/isolinux/txt.cfg" <<EOF
label install
	menu label ^Install (Win98SE Appliance - Text)
	kernel /install.amd/vmlinuz
	append vga=788 ${PRESEED_ARG} initrd=/install.amd/initrd.gz --- quiet 
label debug
	menu label ^Debug Install (Verbose + Win98 Debug)
	kernel /install.amd/vmlinuz
	append vga=788 ${PRESEED_ARG} DEBCONF_DEBUG=5 win98.debug=1 initrd=/install.amd/initrd.gz --- 
label serial
	menu label ^Serial Console Install (ttyS0)
	kernel /install.amd/vmlinuz
	append ${PRESEED_ARG} console=ttyS0,115200n8 DEBIAN_FRONTEND=text win98.debug=1 initrd=/install.amd/initrd.gz --- 
EOF

sed -i 's/^menu title .*/menu title  Win98SE Pure-VirtIO - Debian 13 Installer/' \
  "${STAGE}/isolinux/menu.cfg"

# Optional offline APT pool for air-gapped installations
if [[ "${OFFLINE_POOL}" == "1" ]]; then
  echo "=== [3/4] Downloading Offline Debian 13 Runtime APT Pool ==="
  POOL_CHROOT="${WORK_DIR}/pool-chroot"
  mkdir -p "${STAGE}/win98-appliance/pool"
  mmdebstrap --variant=minbase --arch=amd64 --skip=check/empty \
    --components="main,contrib,non-free-firmware" \
    --include="apt-utils,ca-certificates" \
    "trixie" "${POOL_CHROOT}" "http://deb.debian.org/debian"
  mkdir -p "${POOL_CHROOT}/tmp/pool"
  chroot "${POOL_CHROOT}" apt-get update >/dev/null
  chroot "${POOL_CHROOT}" apt-get install -y --download-only --no-install-recommends \
    -o Dir::Cache::archives=/tmp/pool \
    "${WIN98_RUNTIME_PKGS[@]}" sudo pciutils ca-certificates avahi-daemon libnss-mdns iwd rfkill openssh-server >/dev/null
  cp "${POOL_CHROOT}"/tmp/pool/*.deb "${STAGE}/win98-appliance/pool/"
  chroot "${POOL_CHROOT}" sh -c 'cd /tmp/pool && apt-ftparchive packages . | gzip -9 > Packages.gz'
  cp "${POOL_CHROOT}/tmp/pool/Packages.gz" "${STAGE}/win98-appliance/pool/Packages.gz"
  ls -lh "${STAGE}/win98-appliance/pool/Packages.gz"
else
  echo "=== [3/4] Online netinst mode (runtime packages pulled cleanly via Debian 13 mirror) ==="
fi

# Update md5sum.txt for modified boot files
grep -vE '^\S+\s+\./(boot/grub/grub\.cfg|isolinux/(gtk|txt|menu)\.cfg)$' "${WORK_DIR}/md5sum.orig" > "${STAGE}/md5sum.txt"
(
  cd "${STAGE}"
  md5sum ./boot/grub/grub.cfg ./isolinux/gtk.cfg ./isolinux/txt.cfg ./isolinux/menu.cfg >> md5sum.txt
)

echo "=== [4/4] Repacking Hybrid BIOS + UEFI Debian 13 Installer ISO (xorriso) ==="
rm -f "${OUT_ISO}"
EXTRA_MAPS=()
if [[ -d "${STAGE}/win98-media" ]]; then
  EXTRA_MAPS+=(-map "${STAGE}/win98-media" /win98-media)
fi

xorriso \
  -indev "${DEBIAN_ISO}" \
  -outdev "${OUT_ISO}" \
  -volid "WIN98_DEBIAN_INST" \
  -map "${STAGE}/win98-appliance"        /win98-appliance \
  -map "${STAGE}/boot/grub/grub.cfg"     /boot/grub/grub.cfg \
  -map "${STAGE}/isolinux/gtk.cfg"       /isolinux/gtk.cfg \
  -map "${STAGE}/isolinux/txt.cfg"       /isolinux/txt.cfg \
  -map "${STAGE}/isolinux/menu.cfg"      /isolinux/menu.cfg \
  -map "${STAGE}/md5sum.txt"             /md5sum.txt \
  "${EXTRA_MAPS[@]}" \
  -boot_image any replay \
  >/dev/null 2>&1

chown "$(stat -c '%u:%g' "${SCRIPT_DIR}")" "${OUT_ISO}" 2>/dev/null || true
chmod 644 "${OUT_ISO}"

ls -lh "${OUT_ISO}"
file "${OUT_ISO}"
echo "INSTALLER_ISO_BUILT_OK: ${OUT_ISO}"
