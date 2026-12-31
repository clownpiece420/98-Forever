#!/usr/bin/env bash
# End-to-end integration test verifying that every CIRNO-9 BIOS QEMU tunable
# saved to win98-appliance.conf produces the exact expected QEMU command line
# in appliance/bin/win98-session --print-qemu-args.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BIOS_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
APP_ROOT="$(cd "${BIOS_DIR}/../.." && pwd)"
SESSION="${APP_ROOT}/appliance/bin/win98-session"
CIRNO_BIOS="${BIOS_DIR}/cirno-bios"

TMPDIR="$(mktemp -d)"
trap 'rm -rf "${TMPDIR}"' EXIT

PASS=0
FAIL=0

run_dry() {
  local conf="$1"
  shift
  env -i PATH="$PATH" HOME="$TMPDIR" \
    WIN98_CONF="$conf" \
    WIN98_DRY_RUN_MODE="kiosk" \
    WIN98_DRY_RUN_KVM="1" \
    WIN98_DRY_RUN_UDMABUF="1" \
    WIN98_DRY_RUN_HOST_RAM_MB="16384" \
    WIN98_DRY_RUN_AVAIL_MB="12000" \
    WIN98_DRY_RUN_OC_HP="2048" \
    WIN98_DRY_RUN_FREE_HP="0" \
    "$@" \
    bash "${SESSION}" --print-qemu-args
}

assert_has() {
  local name="$1" out="$2" pat="$3"
  if grep -Fq -- "$pat" <<< "$out"; then
    PASS=$((PASS + 1))
  else
    echo "  [FAIL] ${name}: expected QEMU arg containing '${pat}'" >&2
    FAIL=$((FAIL + 1))
  fi
}

assert_not_has() {
  local name="$1" out="$2" pat="$3"
  if ! grep -Fq -- "$pat" <<< "$out"; then
    PASS=$((PASS + 1))
  else
    echo "  [FAIL] ${name}: unexpected QEMU arg containing '${pat}'" >&2
    FAIL=$((FAIL + 1))
  fi
}

echo "=== CIRNO-9 BIOS -> win98-session QEMU Args Integration Tests ==="

# Case 0: Stock appliance/config/win98-appliance.conf validates with 0 warnings!
if "${CIRNO_BIOS}" --check-conf --conf "${APP_ROOT}/appliance/config/win98-appliance.conf" >/dev/null; then
  PASS=$((PASS + 1))
else
  echo "  [FAIL] stock win98-appliance.conf had --check-conf warnings!" >&2
  FAIL=$((FAIL + 1))
fi

# Case 1: Optimized defaults
cat > "${TMPDIR}/c1.conf" <<'EOF'
WIN98_RAM_MB="3072"
WIN98_HUGEPAGES="auto"
WIN98_CPU_MODEL="host"
WIN98_HPET="off"
WIN98_SCSI_IOTHREAD="off"
WIN98_USB_MODE="always"
WIN98_DISK_MODE="persist"
WIN98_GL_MODE="auto"
WIN98_STAGE3="auto"
WIN98_BLOB="1"
WIN98_AUDIO_BACKEND="pipewire"
WIN98_HOST_CDROM="none"
EOF
OUT="$(run_dry "${TMPDIR}/c1.conf")"
assert_has     "default ram"      "$OUT" "size=3072M,share=on,hugetlb=on,hugetlbsize=2M,prealloc=on"
assert_has     "default hpet=off" "$OUT" "pc,acpi=on,vmport=on,hpet=off,memory-backend=ram0"
assert_has     "default cpu=host" "$OUT" "host"
assert_has     "default blob"     "$OUT" "virtio-vga-gl,id=vga0,addr=0x2,blob=true"
assert_has     "default stage3"   "$OUT" "dbus,addr=unix:path="
assert_has     "default usb ehci" "$OUT" "usb-ehci,id=ehci"
assert_has     "default usb uhci" "$OUT" "piix3-usb-uhci,id=uhci"
assert_not_has "default no snap"  "$OUT" "-snapshot"
assert_not_has "default no ioth"  "$OUT" "iothread=ioth0"
assert_has     "default audio"    "$OUT" "pipewire,id=snd0,timer-period=5000,out.frequency=48000,out.latency=21334,out.buffer-length=32001"
assert_has     "default 9p remap" "$OUT" "local,id=fsdev0,path="
assert_has     "default multidevs" "$OUT" "security_model=none,multidevs=remap"
assert_has     "default floppy0"  "$OUT" "if=floppy,index=0"

# Case 2: Performance tuning (+invtsc, iothread, usb=off, hugepages=off, snapshot, 2048MB)
cat > "${TMPDIR}/c2.conf" <<'EOF'
WIN98_RAM_MB="2048"
WIN98_HUGEPAGES="off"
WIN98_CPU_MODEL="host-invtsc"
WIN98_HPET="on"
WIN98_SCSI_IOTHREAD="on"
WIN98_USB_MODE="off"
WIN98_DISK_MODE="snapshot"
WIN98_AUDIO_BACKEND="none"
WIN98_HOST_CDROM="none"
EOF
OUT="$(run_dry "${TMPDIR}/c2.conf")"
assert_has     "tuned ram 2048"   "$OUT" "size=2048M,share=on"
assert_not_has "tuned hp off"     "$OUT" "hugetlb=on"
assert_has     "tuned invtsc"     "$OUT" "host,migratable=no,host-cache-info=on"
assert_has     "tuned hpet=on"    "$OUT" "pc,acpi=on,vmport=on,hpet=on,memory-backend=ram0"
assert_has     "tuned iothread"   "$OUT" "iothread,id=ioth0"
assert_has     "tuned scsi ioth"  "$OUT" "virtqueue_size=256,iothread=ioth0"
assert_not_has "tuned usb off 1"  "$OUT" "usb-ehci"
assert_not_has "tuned usb off 2"  "$OUT" "piix3-usb-uhci"
assert_has     "tuned snapshot"   "$OUT" "-snapshot"
assert_has     "tuned audio none" "$OUT" "none,id=snd0"

# Case 3: Safe (Stage-2 / 2D / 512MB / pentium3 / no blob)
cat > "${TMPDIR}/c3.conf" <<'EOF'
WIN98_RAM_MB="512"
WIN98_HUGEPAGES="off"
WIN98_CPU_MODEL="pentium3"
WIN98_GL_MODE="off"
WIN98_STAGE3="0"
WIN98_BLOB="0"
WIN98_HOST_CDROM="none"
EOF
OUT="$(run_dry "${TMPDIR}/c3.conf")"
assert_has     "safe ram 512"     "$OUT" "512"
assert_has     "safe cpu p3"      "$OUT" "pentium3"
assert_has     "safe 2d vga"      "$OUT" "virtio-vga,id=vga0,addr=0x2"
assert_not_has "safe no blob"     "$OUT" "blob=true"
assert_not_has "safe no dbus"     "$OUT" "dbus,addr="

# Case 4: Full cirno-bios --apply-staged -> win98-session round-trip (including ISO/Floppy/GPU node!)
cp "${TMPDIR}/c1.conf" "${TMPDIR}/c4.conf"
cat > "${TMPDIR}/staged.conf" <<'EOF'
WIN98_RAM_MB="1536"
WIN98_CPU_MODEL="host-invtsc"
WIN98_SCSI_IOTHREAD="on"
WIN98_USB_MODE="off"
WIN98_GPU_NODE="renderD129"
WIN98_BOOT_TARGET="cdrom"
WIN98_BOOT_ISO="/var/lib/win98-disks/isos/th07.iso"
WIN98_BOOT_FLOPPY="/usr/share/win98-appliance/patcher9x/patcher9x-boot.ima"
WIN98_VTD_TSC="pit"
WIN98_SCALE_MODE="integer"
WIN98_PW_MIN_QUANTUM="2048"
WIN98_NV550_SYNC="off"
WIN98_SHUTDOWN_ACTION="bios"
EOF
chmod 0600 "${TMPDIR}/staged.conf"
"${CIRNO_BIOS}" --apply-staged "${TMPDIR}/staged.conf" --conf "${TMPDIR}/c4.conf" >/dev/null
"${CIRNO_BIOS}" --check-conf --conf "${TMPDIR}/c4.conf" >/dev/null
OUT="$(run_dry "${TMPDIR}/c4.conf")"
assert_has     "roundtrip ram"      "$OUT" "size=1536M"
assert_has     "roundtrip invtsc"   "$OUT" "host,migratable=no,host-cache-info=on"
assert_has     "roundtrip ioth"     "$OUT" "iothread=ioth0"
assert_not_has "roundtrip no usb"   "$OUT" "usb-ehci"
assert_has     "roundtrip gpu 129"  "$OUT" "rendernode=/dev/dri/renderD129"
assert_has     "roundtrip boot cd"  "$OUT" "order=dc,menu=on"
assert_has     "roundtrip cd bidx"  "$OUT" "scsi-cd,bus=vscsi0.0,scsi-id=1,id=cdrom0,drive=hostcd0,bootindex=1"
assert_has     "roundtrip hd bidx2" "$OUT" "scsi-hd,bus=vscsi0.0,scsi-id=0,drive=osdisk0,bootindex=2"
assert_has     "roundtrip iso drv"  "$OUT" "file=/var/lib/win98-disks/isos/th07.iso,format=raw,if=none,id=hostcd0,media=cdrom,readonly=on"
assert_has     "roundtrip flp drv"  "$OUT" "file=/usr/share/win98-appliance/patcher9x/patcher9x-boot.ima,format=raw,if=floppy,readonly=on"

# Case 5: Low-RAM (4GB) host auto-caps guest RAM safely & skips hugepages
OUT="$(run_dry "${TMPDIR}/c1.conf" WIN98_DRY_RUN_HOST_RAM_MB="4096" WIN98_DRY_RUN_AVAIL_MB="3000")"
assert_has     "4GB host ram cap" "$OUT" "size=2816M,share=on"
assert_not_has "4GB no hugepages" "$OUT" "hugetlb=on"

# Case 6: Odd HOST_RAM_MB (4095 MB) rounds MAX_SAFE_MB down to even (2814 MB) so forced hugepages work!
cat > "${TMPDIR}/c6.conf" <<'EOF'
WIN98_RAM_MB="3072"
WIN98_HUGEPAGES="on"
WIN98_HOST_CDROM="none"
EOF
OUT="$(run_dry "${TMPDIR}/c6.conf" WIN98_DRY_RUN_HOST_RAM_MB="4095" WIN98_DRY_RUN_AVAIL_MB="3000")"
assert_has     "odd host even cap" "$OUT" "size=2814M,share=on,hugetlb=on,hugetlbsize=2M,prealloc=on"

# Case 7: Corrupt non-numeric WIN98_RAM_MB never crashes set -euo pipefail -> safe 3072M fallback
cat > "${TMPDIR}/c7.conf" <<'EOF'
WIN98_RAM_MB="potato"
WIN98_HOST_CDROM="none"
EOF
OUT="$(run_dry "${TMPDIR}/c7.conf")"
assert_has     "bad ram fallback" "$OUT" "size=3072M,share=on"

# Case 8: Headless mode + WebAudio + Software GL
cat > "${TMPDIR}/c8.conf" <<'EOF'
WIN98_MODE="headless"
WIN98_GL_MODE="sw"
WIN98_AUDIO_BACKEND="webaudio"
WIN98_HOST_CDROM="none"
EOF
OUT="$(run_dry "${TMPDIR}/c8.conf" WIN98_DRY_RUN_MODE="headless")"
assert_has     "headless vnc"      "$OUT" "-vnc"
assert_has     "headless webaudio" "$OUT" "wav,id=snd0,path="
assert_has     "headless egl"      "$OUT" "egl-headless,rendernode="

# Case 9: GRUB nomodeset cmdline override forces 2D VGA even if conf asks for auto GL
OUT="$(run_dry "${TMPDIR}/c1.conf" WIN98_DRY_RUN_CMDLINE="quiet nomodeset")"
assert_has     "nomodeset 2d vga"  "$OUT" "virtio-vga,id=vga0,addr=0x2"
assert_not_has "nomodeset no gl"   "$OUT" "virtio-vga-gl"

# Case 10: Boot Target = safe-2d forces 2D VGA + Stage-2 without changing GL_MODE; floppy boot order
cat > "${TMPDIR}/c10.conf" <<'EOF'
WIN98_BOOT_TARGET="safe-2d"
WIN98_GL_MODE="auto"
WIN98_STAGE3="auto"
WIN98_HOST_CDROM="none"
EOF
OUT="$(run_dry "${TMPDIR}/c10.conf")"
assert_has     "safe-2d 2d vga"   "$OUT" "virtio-vga,id=vga0,addr=0x2"
assert_not_has "safe-2d no gl"    "$OUT" "virtio-vga-gl"
assert_not_has "safe-2d no dbus"  "$OUT" "dbus,addr="

cat > "${TMPDIR}/c11.conf" <<'EOF'
WIN98_BOOT_TARGET="floppy"
WIN98_BOOT_ISO="/home/test/bad,comma.iso"
WIN98_BOOT_FLOPPY="/usr/share/win98-appliance/patcher9x/patcher9x-boot.ima"
WIN98_RAM_MB="0800"
WIN98_PW_MIN_QUANTUM="0512"
WIN98_HOST_CDROM="none"
EOF
OUT="$(run_dry "${TMPDIR}/c11.conf")"
assert_has     "floppy order=ac"      "$OUT" "order=ac,menu=on"
assert_has     "floppy bootindexA=1"  "$OUT" "isa-fdc.bootindexA=1"
assert_has     "floppy hd bootindex2" "$OUT" "scsi-hd,bus=vscsi0.0,scsi-id=0,drive=osdisk0,bootindex=2"
assert_has     "octal-safe ram 800"   "$OUT" "size=800M,share=on"
assert_not_has "comma iso blocked"    "$OUT" "bad,comma.iso"

# Case 11b: cdrom boot target with NO ISO/CD keeps bootindex=1 on HD; colon protocol ISO rejected
cat > "${TMPDIR}/c11b.conf" <<'EOF'
WIN98_BOOT_TARGET="cdrom"
WIN98_BOOT_ISO="nbd:127.0.0.1:10809/evil.iso"
WIN98_HOST_CDROM="none"
EOF
OUT="$(run_dry "${TMPDIR}/c11b.conf")"
assert_has     "empty cd hd bootindex1" "$OUT" "scsi-hd,bus=vscsi0.0,scsi-id=0,drive=osdisk0,bootindex=1"
assert_not_has "colon proto rejected"   "$OUT" "nbd:127.0.0.1"

# Case 12: PipeWire frequency=48000 & latency/buffer-length scale safely across 512 / 1024 / 2048 quanta
cat > "${TMPDIR}/c12a.conf" <<'EOF'
WIN98_AUDIO_BACKEND="pipewire"
WIN98_PW_MIN_QUANTUM="1024"
WIN98_HOST_CDROM="none"
EOF
OUT="$(run_dry "${TMPDIR}/c12a.conf")"
assert_has     "pw q1024 scaled"  "$OUT" "pipewire,id=snd0,timer-period=5000,out.frequency=48000,out.latency=42668,out.buffer-length=64002"
cat > "${TMPDIR}/c12b.conf" <<'EOF'
WIN98_AUDIO_BACKEND="pipewire"
WIN98_PW_MIN_QUANTUM="2048"
WIN98_HOST_CDROM="none"
EOF
OUT="$(run_dry "${TMPDIR}/c12b.conf")"
assert_has     "pw q2048 scaled"  "$OUT" "pipewire,id=snd0,timer-period=5000,out.frequency=48000,out.latency=85334,out.buffer-length=128001"

# Case 13: win98-ctl never executes shell payloads inside CONF (read_conf_var safety check)
PWN_MARK="${TMPDIR}/pwned"
cat > "${TMPDIR}/evil.conf" <<EOF
WIN98_USER="\$(touch ${PWN_MARK})"
\$(touch ${PWN_MARK})
EOF
sed "s|^CONF=.*|CONF=\"${TMPDIR}/evil.conf\"|" "${APP_ROOT}/appliance/bin/win98-ctl" > "${TMPDIR}/ctl_test.sh"
bash "${TMPDIR}/ctl_test.sh" help >/dev/null 2>&1 || true
if [[ ! -e "${PWN_MARK}" ]]; then
  PASS=$((PASS + 1))
else
  echo "  [FAIL] win98-ctl executed shell syntax from CONF!" >&2
  FAIL=$((FAIL + 1))
fi

# Case 14: Extra virtual hard disks (extra-disks.json -> vioscsi9 targets 2..7; filters bad/duplicate/OS paths)
mkdir -p "${TMPDIR}/disks"
touch "${TMPDIR}/disks/win98.qcow2" "${TMPDIR}/disks/games.qcow2" "${TMPDIR}/disks/archive.img"
cat > "${TMPDIR}/disks/extra-disks.json" <<EOF
[
  {"path": "${TMPDIR}/disks/games.qcow2", "format": "qcow2", "readonly": false},
  {"path": "${TMPDIR}/disks/archive.img", "format": "raw", "readonly": true},
  {"path": "${TMPDIR}/disks/win98.qcow2", "format": "qcow2", "readonly": false},
  {"path": "${TMPDIR}/disks/bad,comma.qcow2", "format": "qcow2", "readonly": false}
]
EOF
cat > "${TMPDIR}/c14.conf" <<EOF
WIN98_DISK_DIR="${TMPDIR}/disks"
WIN98_DISK_IMAGE="${TMPDIR}/disks/win98.qcow2"
WIN98_HOST_CDROM="none"
EOF
OUT="$(run_dry "${TMPDIR}/c14.conf")"
assert_has     "extradisk2 qcow2" "$OUT" "file=${TMPDIR}/disks/games.qcow2,format=qcow2,if=none,id=extradisk2"
assert_has     "extradisk2 scsi2" "$OUT" "scsi-hd,bus=vscsi0.0,scsi-id=2,id=hd2,drive=extradisk2"
assert_has     "extradisk3 ro"    "$OUT" "file=${TMPDIR}/disks/archive.img,format=raw,if=none,id=extradisk3,readonly=on"
assert_has     "extradisk3 scsi3" "$OUT" "scsi-hd,bus=vscsi0.0,scsi-id=3,id=hd3,drive=extradisk3"
assert_not_has "extradisk no dup" "$OUT" "id=extradisk4"
assert_not_has "extradisk no bad" "$OUT" "bad,comma.qcow2"

echo "Result: ${PASS} assertions passed, ${FAIL} failed"
[[ "${FAIL}" -eq 0 ]]
