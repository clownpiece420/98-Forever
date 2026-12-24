#!/usr/bin/env bash
# Initialize the 3-tier QCOW2 disk hierarchy and VirtIO test disk.

set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"

CREATE_TIER2=0
FORCE=0

usage() {
  cat <<EOF
Usage: $0 [options]
  --create-tier2   Create images/tier2-maxed.qcow2 backed by tier1-base.qcow2
                   (run this AFTER installing clean Win98SE + patcher9x into Tier 1)
  --force          Overwrite existing target image(s)
  -h, --help       Show this help
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --create-tier2) CREATE_TIER2=1; shift ;;
    --force)        FORCE=1; shift ;;
    -h|--help)      usage; exit 0 ;;
    *)              echo "Unknown argument: $1" >&2; usage; exit 1 ;;
  esac
done

TIER1="${IMAGES_DIR}/tier1-base.qcow2"
TIER2="${IMAGES_DIR}/tier2-maxed.qcow2"
VTEST="${IMAGES_DIR}/virtio-test.qcow2"

if [[ "${CREATE_TIER2}" == "1" ]]; then
  if [[ ! -f "${TIER1}" ]]; then
    echo "ERROR: ${TIER1} does not exist yet. Run $0 first and install Win98SE." >&2
    exit 1
  fi
  if [[ -f "${TIER2}" && "${FORCE}" != "1" ]]; then
    echo "[skip] ${TIER2} already exists (use --force to recreate)."
  else
    rm -f "${TIER2}"
    qemu-img create -f qcow2 -b "${TIER1}" -F qcow2 "${TIER2}"
    echo "[ok] Created Tier 2 overlay: ${TIER2} (backed by ${TIER1})"
  fi
  exit 0
fi

if [[ -f "${TIER1}" && "${FORCE}" != "1" ]]; then
  echo "[skip] ${TIER1} already exists (use --force to recreate)."
else
  rm -f "${TIER1}"
  qemu-img create -f qcow2 "${TIER1}" "${TIER1_DISK_SIZE}"
  echo "[ok] Created Tier 1 base disk: ${TIER1} (${TIER1_DISK_SIZE})"
fi

if [[ -f "${VTEST}" && "${FORCE}" != "1" ]]; then
  echo "[skip] ${VTEST} already exists (use --force to recreate)."
else
  rm -f "${VTEST}"
  qemu-img create -f qcow2 "${VTEST}" "${VIRTIO_TEST_DISK_SIZE}"
  echo "[ok] Created secondary VirtIO test disk: ${VTEST} (${VIRTIO_TEST_DISK_SIZE})"
fi

"${SCRIPT_DIR}/pack-deploy.sh"
echo "[done] Images ready in ${IMAGES_DIR}"
