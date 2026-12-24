#!/usr/bin/env bash
# scripts/fetch-patcher9x.sh
# Downloads & SHA-256 verifies JHRobotics/patcher9x (MIT License) for Win98SE:
#   - Modern CPU TLB invalidation & >2.1 GHz speed-limit fixes
#   - Integrated open-source PATCHMEM + vmm4gfix (>512 MB -> 3 GB RAM support)
#
# Usage:
#   ./scripts/fetch-patcher9x.sh [dest_dir]
set -euo pipefail

LAB_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="${1:-${LAB_ROOT}/deploy/patcher9x}"

VER="0.9.91"
BASE_URL="https://github.com/JHRobotics/patcher9x/releases/download/v${VER}"

BOOT_IMA="patcher9x-${VER}-boot.ima"
BOOT_SHA="ca4fddeb6ad44f63f42f50c668b5e9e1587f9686b21d5a68c3beac1f5781ed03"

WIN32_ZIP="patcher9x-${VER}-win32.zip"
WIN32_SHA="6218b2da6a655103e0d06a6f65abce0072a78600080fabe6d5c0a1bd8e850c0e"

fetch_verified() {
  local name="$1" expected="$2" out="$3"
  if [[ -f "${out}" ]] && echo "${expected}  ${out}" | sha256sum -c - >/dev/null 2>&1; then
    echo "[ok] Cached & verified: ${name}"
    return 0
  fi
  echo "Downloading ${name} (JHRobotics/patcher9x v${VER}, MIT)..."
  if command -v curl >/dev/null 2>&1; then
    curl -fsSL "${BASE_URL}/${name}" -o "${out}"
  elif command -v wget >/dev/null 2>&1; then
    wget -qO "${out}" "${BASE_URL}/${name}"
  else
    echo "ERROR: Need curl or wget to download patcher9x." >&2
    exit 1
  fi
  if ! echo "${expected}  ${out}" | sha256sum -c - >/dev/null 2>&1; then
    echo "ERROR: SHA-256 mismatch for ${name}!" >&2
    rm -f "${out}"
    exit 1
  fi
  echo "[ok] Verified SHA-256: ${name}"
}

mkdir -p "${DEST}"
TMP="$(mktemp -d)"
trap 'rm -rf "${TMP}"' EXIT

fetch_verified "${BOOT_IMA}" "${BOOT_SHA}" "${DEST}/patcher9x-boot.ima"
fetch_verified "${WIN32_ZIP}" "${WIN32_SHA}" "${TMP}/${WIN32_ZIP}"

if command -v unzip >/dev/null 2>&1; then
  unzip -qo "${TMP}/${WIN32_ZIP}" -d "${DEST}/win32"
else
  python3 -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])' \
    "${TMP}/${WIN32_ZIP}" "${DEST}/win32"
fi

cat > "${DEST}/README.TXT" <<EOF
JHRobotics/patcher9x v${VER} (MIT License)
Upstream: https://github.com/JHRobotics/patcher9x

Contents:
  patcher9x-boot.ima  - Bootable FreeDOS floppy image for patching Win98SE VMM32.VXD
  win32\              - Win32 CLI binary (run inside Win98 Safe Mode or DOS)

Fixes modern CPU TLB invalidation, >2.1 GHz CPU speed limits, and includes
open-source PATCHMEM + vmm4gfix support for >512 MB -> 3 GB RAM.
EOF

echo "[ok] Staged JHRobotics/patcher9x v${VER} into ${DEST}"
