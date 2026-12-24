#!/usr/bin/env bash
# scripts/fetch-watcom.sh
# Downloads and extracts Open Watcom V2 (64-bit Linux host) into toolchain/watcom
# for building Windows 98 SE 32-bit VxD and 16-bit NE .DRV drivers.
set -euo pipefail

LAB_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="${1:-${LAB_ROOT}/toolchain/watcom}"
URL="${OPEN_WATCOM_URL:-https://github.com/open-watcom/open-watcom-v2/releases/download/Current-build/open-watcom-2_0-c-linux-x64}"

if [[ -x "${DEST}/binl64/wcc386" ]]; then
  echo "[ok] Open Watcom already installed at ${DEST}"
  exit 0
fi

command -v curl >/dev/null 2>&1 || command -v wget >/dev/null 2>&1 || {
  echo "ERROR: Need curl or wget to download Open Watcom." >&2
  exit 1
}
command -v unzip >/dev/null 2>&1 || {
  echo "ERROR: Need unzip to extract Open Watcom." >&2
  exit 1
}

TMP="$(mktemp -d)"
trap 'rm -rf "${TMP}"' EXIT

echo "Downloading Open Watcom V2 (Linux x86_64)..."
if command -v curl >/dev/null 2>&1; then
  curl -fL "${URL}" -o "${TMP}/watcom.zip"
else
  wget -O "${TMP}/watcom.zip" "${URL}"
fi

mkdir -p "${DEST}"
unzip -q -o "${TMP}/watcom.zip" -d "${DEST}"
chmod +x "${DEST}"/binl64/* 2>/dev/null || true
echo "[ok] Installed Open Watcom into ${DEST}"
