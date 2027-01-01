#!/usr/bin/env bash
# scripts/stage-deploy.sh
# Copies freshly built open-source Windows 98 SE Pure-VirtIO drivers and agents
# from drivers/ into deploy/ ready for ./scripts/pack-deploy.sh (images/deploy.iso).
set -euo pipefail

LAB_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEPLOY="${LAB_ROOT}/deploy"

mkdir -p "${DEPLOY}"/{vioscsi9,vionet9,viogpu9,viosnd9,viofs9,vmmous9,portal98}

cp "${LAB_ROOT}/drivers/vioscsi9x/vioscsi9.mpd" \
   "${LAB_ROOT}/drivers/vioscsi9x/vioscsi9.inf" \
   "${LAB_ROOT}/drivers/vioscsi9x/viostress.exe" \
   "${DEPLOY}/vioscsi9/"

cp "${LAB_ROOT}/drivers/vionet9x/vionet9.sys" \
   "${LAB_ROOT}/drivers/vionet9x/vionet9.inf" \
   "${LAB_ROOT}/drivers/vionet9x/vionetbench.exe" \
   "${DEPLOY}/vionet9/"

cp "${LAB_ROOT}/drivers/viogpu9x/viogpu9.vxd" \
   "${LAB_ROOT}/drivers/viogpu9x/viogpu9.drv" \
   "${LAB_ROOT}/drivers/viogpu9x/viogpudd.dll" \
   "${LAB_ROOT}/drivers/viogpu9x/glide2x.dll" \
   "${LAB_ROOT}/drivers/viogpu9x/glide3x.dll" \
   "${LAB_ROOT}/drivers/viogpu9x/viogpugl.dll" \
   "${LAB_ROOT}/drivers/viogpu9x/viogpu9.inf" \
   "${LAB_ROOT}/drivers/viogpu9x/hostgpu.exe" \
   "${LAB_ROOT}/drivers/viogpu9x/shaked3d.exe" \
   "${LAB_ROOT}/drivers/viogpu9x/shakedb.exe" \
   "${LAB_ROOT}/drivers/viogpu9x/shakec.exe" \
   "${LAB_ROOT}/drivers/viogpu9x/shaked8.exe" \
   "${DEPLOY}/viogpu9/"

cp "${LAB_ROOT}/drivers/viosnd9x/viosnd9.vxd" \
   "${LAB_ROOT}/drivers/viosnd9x/viosnd9.drv" \
   "${LAB_ROOT}/drivers/viosnd9x/viosnd9.inf" \
   "${DEPLOY}/viosnd9/"

cp "${LAB_ROOT}/drivers/viofs9x/viofs9.vxd" \
   "${LAB_ROOT}/drivers/viofs9x/viofs9.inf" \
   "${DEPLOY}/viofs9/"

cp "${LAB_ROOT}/drivers/vmmous9x/vmmous9.vxd" \
   "${LAB_ROOT}/drivers/vmmous9x/vmmous9d.exe" \
   "${DEPLOY}/vmmous9/"

cp "${LAB_ROOT}/drivers/portal98/portal98.exe" \
   "${LAB_ROOT}/drivers/portal98/win98bridge.exe" \
   "${LAB_ROOT}/drivers/portal98/portal_open.exe" \
   "${LAB_ROOT}/drivers/portal98/tray98.exe" \
   "${LAB_ROOT}/drivers/portal98/98media.cpl" \
   "${LAB_ROOT}/drivers/portal98/hostcmd.exe" \
   "${LAB_ROOT}/drivers/portal98/virtio98.exe" \
   "${LAB_ROOT}/drivers/portal98/vioportal.inf" \
   "${DEPLOY}/portal98/"
cp "${LAB_ROOT}/drivers/portal98/virtio98.exe" "${DEPLOY}/VIRTIO98.EXE"

if [[ -f "${LAB_ROOT}/scripts/build-chm.py" && -f "${LAB_ROOT}/docs/chm/manifest.json" ]]; then
  python3 "${LAB_ROOT}/scripts/build-chm.py" "${LAB_ROOT}/docs/chm" "${DEPLOY}/portal98/98help.chm"
  cp "${DEPLOY}/portal98/98help.chm" "${DEPLOY}/98HELP.CHM"
fi
if [[ -f "${LAB_ROOT}/scripts/build-chm.py" && -f "${LAB_ROOT}/docs/chm-tech/manifest.json" ]]; then
  python3 "${LAB_ROOT}/scripts/build-chm.py" "${LAB_ROOT}/docs/chm-tech" "${DEPLOY}/portal98/98tech.chm"
  cp "${DEPLOY}/portal98/98tech.chm" "${DEPLOY}/98TECH.CHM"
fi

# Also place a flat copy of all 6 INF driver sets directly at deploy/ root (C:\DRIVERS\)
# so Windows 98 SE Device Manager ("Specify a location" does not recurse subdirectories!)
# can install every single Pure-VirtIO driver from C:\DRIVERS without hunting subfolders!
cp "${LAB_ROOT}/drivers/vioscsi9x/vioscsi9.inf" \
   "${LAB_ROOT}/drivers/vioscsi9x/vioscsi9.mpd" \
   "${LAB_ROOT}/drivers/vionet9x/vionet9.inf" \
   "${LAB_ROOT}/drivers/vionet9x/vionet9.sys" \
   "${LAB_ROOT}/drivers/viogpu9x/viogpu9.inf" \
   "${LAB_ROOT}/drivers/viogpu9x/viogpu9.vxd" \
   "${LAB_ROOT}/drivers/viogpu9x/viogpu9.drv" \
   "${LAB_ROOT}/drivers/viogpu9x/viogpudd.dll" \
   "${LAB_ROOT}/drivers/viogpu9x/glide2x.dll" \
   "${LAB_ROOT}/drivers/viogpu9x/glide3x.dll" \
   "${LAB_ROOT}/drivers/viogpu9x/viogpugl.dll" \
   "${LAB_ROOT}/drivers/viosnd9x/viosnd9.inf" \
   "${LAB_ROOT}/drivers/viosnd9x/viosnd9.vxd" \
   "${LAB_ROOT}/drivers/viosnd9x/viosnd9.drv" \
   "${LAB_ROOT}/drivers/viofs9x/viofs9.inf" \
   "${LAB_ROOT}/drivers/viofs9x/viofs9.vxd" \
   "${LAB_ROOT}/drivers/portal98/vioportal.inf" \
   "${DEPLOY}/"

if [[ -f "${DEPLOY}/patcher9x/patcher9x-boot.ima" ]]; then
  echo "[ok] Including staged JHRobotics/patcher9x (MIT) in deploy/"
fi

cat > "${DEPLOY}/README.TXT" <<'EOF'
Windows 98 SE Pure-VirtIO Open-Source Driver Pack
=================================================
  VIRTIO98.EXE - Native Win98 Appliance Setup, Driver/Channel Verifier, Safe RAM Raiser & Portal Tester!
  98HELP.CHM   - Native Windows 98 SE HTML Help User Manual (host integration & global hotkeys)
  98TECH.CHM   - Native Windows 98 SE HTML Help Technical Reference (drivers, IVSHMEM, IPC, timers, compositor, terminal)
  vioscsi9\    - VirtIO-SCSI storage miniport (vioscsi9.mpd)
  vionet9\   - VirtIO-Net NDIS 4.0 NIC driver (vionet9.sys; if Win98 asks for the CD-ROM during install, point it back to C:\DRIVERS\ — or C:\WIN98\ for stock Win98 files)
  viogpu9\   - VirtIO-GPU 2D + Native DX1-DX9.0c, Glide 2.x/3.x & OpenGL 1.5 ICD VirGL 3D (viogpu9.vxd/.drv + viogpudd/glide2x/glide3x/viogpugl.dll) — TIP: install/update the video driver FIRST to greatly improve responsiveness during the remaining driver installs!
  viosnd9\   - VirtIO-Sound + PipeWire bidirectional mixer (viosnd9.vxd/.drv)
  viofs9\    - VirtIO-9P IFSMgr network drive L:\ (viofs9.vxd)
  vmmous9\   - Seamless absolute & raw 360-degree FPS relative mouse VxD/agent (vmmous9.vxd + vmmous9d.exe)
  portal98\  - Stage-3 Linux App Portal, C:\ FUSE bridge, System Tray & URI helpers
  patcher9x\ - Optional JHRobotics/patcher9x (MIT) CPU speed/TLB & >512MB RAM patcher (if fetched)

Note: Proprietary Microsoft redistributables (DirectX 9.0c Dec 2006) are NOT
bundled here — see BUILDING.md or run win98-ctl for optional install steps.
EOF

echo "[ok] Staged all Pure-VirtIO guest drivers into ${DEPLOY}/"
