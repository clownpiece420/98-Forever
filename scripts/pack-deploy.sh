#!/usr/bin/env bash
# Pack everything in deploy/ into images/deploy.iso (for CD-ROM D:)
# and images/deploy.flp (1.44 MB FAT12 floppy for A: when contents fit).
# Requires no root or loop mounts.

set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"

DEPLOY_ISO="${IMAGES_DIR}/deploy.iso"
DEPLOY_FLP="${IMAGES_DIR}/deploy.flp"

# Ensure deploy/ isn't completely empty so ISO creation always succeeds cleanly
if [[ -z "$(ls -A "${DEPLOY_DIR}" 2>/dev/null)" ]]; then
  cat > "${DEPLOY_DIR}/README.TXT" <<'EOF'
Drop compiled Windows 98 drivers (.SYS, .MPD, .VXD, .DRV, .INF)
and tools (like patcher9x) into deploy/ on the Linux host, then run:
  ./scripts/pack-deploy.sh
or hot-reload while the VM is running:
  ./scripts/reload-deploy.sh
EOF
fi

# 1. Build Joliet + Rock Ridge ISO (read-only inside guest, safe across BSODs, hot-swappable)
# Exclude patcher9x/ from deploy.iso since win98-prepare-disk stages it cleanly to C:\PATCH9X\
xorriso -as mkisofs \
  -quiet \
  -V "WIN98DEPLOY" \
  -J -R -l \
  -m patcher9x \
  -o "${DEPLOY_ISO}" \
  "${DEPLOY_DIR}"
echo "[ok] Packed ${DEPLOY_ISO}"

# 2. Build 1.44 MB floppy image if deploy/ fits within 1.4 MB (great for Win98 "Have Disk -> A:\")
total_bytes="$(du -sb "${DEPLOY_DIR}" | awk '{print $1}')"
if (( total_bytes <= 1400000 )); then
  rm -f "${DEPLOY_FLP}"
  mkfs.vfat -C -F 12 -n "DEPLOY" "${DEPLOY_FLP}" 1440 >/dev/null
  shopt -s dotglob nullglob
  items=("${DEPLOY_DIR}"/*)
  if (( ${#items[@]} > 0 )); then
    mcopy -i "${DEPLOY_FLP}" -s -o "${items[@]}" ::/
  fi
  shopt -u dotglob nullglob
  echo "[ok] Packed ${DEPLOY_FLP} (${total_bytes} bytes)"
else
  echo "[info] deploy/ is ${total_bytes} bytes (>1.4 MB); skipping floppy image, use ${DEPLOY_ISO}"
fi
