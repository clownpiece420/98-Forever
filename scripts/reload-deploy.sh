#!/usr/bin/env bash
# Rebuild deploy.iso and hot-swap it into the running VM's CD-ROM drive (D:)
# without rebooting Windows 98!

set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"

"${SCRIPT_DIR}/pack-deploy.sh"

if [[ ! -S "${MONITOR_SOCK}" ]]; then
  echo "[info] VM is not running; updated ${IMAGES_DIR}/deploy.iso for next boot."
  exit 0
fi

"${SCRIPT_DIR}/monitor.sh" "change ide1-cd0 ${IMAGES_DIR}/deploy.iso" >/dev/null
echo "[ok] Hot-swapped ${IMAGES_DIR}/deploy.iso into running VM (ide1-cd0)."
