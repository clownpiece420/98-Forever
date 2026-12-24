#!/usr/bin/env bash
# Comprehensive automated stress & hardening test suite for vioscsi9.mpd v0.2.0.
# Runs disposable scratch overlays headlessly so golden images and any live VM stay untouched.
#
# Scenarios:
#   A : Pure VirtIO-SCSI (0 IDE devices: scsi-hd C:, scsi-hd D:, scsi-cd E:) full multithread stress + clean shutdown
#   B : >137 GiB (32-bit LBA > 2^28) sparse 155 GiB VirtIO-SCSI disk with FAT32 partition starting at 140 GiB
#   C : Low-RAM (64 MB) pure VirtIO-SCSI stress
#   D : High-RAM (1024 MB with MaxFileCache=262144) pure VirtIO-SCSI stress (high physical DMA addresses)
#   E : Warm reboot cycle on pure VirtIO-SCSI (verifies HwAdapterState BIOS handoff & second boot!)

set -euo pipefail

LAB="${LAB:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
DRV_DIR="$LAB/drivers/vioscsi9x"
BASE_OS="$LAB/images/tier1-golden-vioscsi.qcow2.bak"
BASE_TEST="$LAB/images/virtio-test.qcow2"
DEPLOY_ISO="$LAB/images/deploy.iso"
NBD=/dev/nbd2

SCENARIO="${1:-A}"

make -C "$DRV_DIR" all >/dev/null

# Ensure deploy.iso exists for scsi-cd testing
if [[ ! -f "$DEPLOY_ISO" ]]; then
  "$LAB/scripts/pack-deploy.sh" >/dev/null
fi

nbd_disconnect() {
  sudo umount /tmp/vs-mnt 2>/dev/null || true
  sudo qemu-nbd --disconnect "$NBD" 2>/dev/null || true
  sleep 0.4
}

# Prepare a disposable C: overlay with vioscsi9.mpd v0.2.0, viostress.exe, and direct WIN.INI run=
prep_os_overlay() {
  local out_img="$1"
  local run_cmd="$2"
  local extra_sysini="${3:-}"

  rm -f "$out_img"
  qemu-img create -f qcow2 -b "$BASE_OS" -F qcow2 "$out_img" >/dev/null
  mkdir -p /tmp/vs-mnt
  nbd_disconnect
  sudo qemu-nbd --connect="$NBD" "$out_img"
  sleep 0.5
  sudo partprobe "$NBD" 2>/dev/null || true
  sleep 0.5
  sudo mount -t vfat -o rw,uid=$(id -u),gid=$(id -g),shortname=mixed "${NBD}p1" /tmp/vs-mnt

  # Inject newly built vioscsi9.mpd v0.2.0 + viostress.exe + C:\VIOSTRES.CFG
  cp "$DRV_DIR/vioscsi9.mpd" /tmp/vs-mnt/WINDOWS/SYSTEM/IOSUBSYS/VIOSCSI9.MPD
  cp "$DRV_DIR/viostress.exe" /tmp/vs-mnt/VIOSTRES.EXE
  printf '%s\r\n' "$run_cmd" > /tmp/vs-mnt/VIOSTRES.CFG

  # Wire WIN.INI run=C:\VIOSTRES.EXE (WIN.INI run= is space-delimited, so args live in VIOSTRES.CFG)
  python3 -c '
p = "/tmp/vs-mnt/WINDOWS/WIN.INI"
data = open(p, "r", encoding="latin-1").read()
lines = data.splitlines(True)
out = []
done = False
for l in lines:
    if l.lower().startswith("run="):
        out.append("run=C:\\VIOSTRES.EXE\r\n")
        done = True
    else:
        out.append(l)
if not done:
    out2 = []
    for l in out:
        out2.append(l)
        if l.strip().lower() == "[windows]":
            out2.append("run=C:\\VIOSTRES.EXE\r\n")
    out = out2
open(p, "w", encoding="latin-1").write("".join(out))
'

  # Optional SYSTEM.INI patch (e.g. MaxFileCache for 1024 MB RAM test)
  if [[ -n "$extra_sysini" ]]; then
    python3 -c '
import sys
p = "/tmp/vs-mnt/WINDOWS/SYSTEM.INI"
data = open(p, "r", encoding="latin-1").read()
if "[vcache]" in data.lower():
    lines = data.splitlines(True)
    out = []
    for l in lines:
        out.append(l)
        if l.strip().lower() == "[vcache]":
            out.append("MaxFileCache=262144\r\n")
    data = "".join(out)
else:
    data += "\r\n[vcache]\r\nMaxFileCache=262144\r\n"
open(p, "w", encoding="latin-1").write(data)
'
  fi

  sync
  sudo umount /tmp/vs-mnt
  nbd_disconnect
}

# Create sparse 155 GiB qcow2 with a 2 GiB FAT32 partition starting at 140 GiB (LBA > 2^28!)
create_big150g_disk() {
  local img="$1"
  rm -f "$img"
  qemu-img create -f qcow2 "$img" 155G >/dev/null
  nbd_disconnect
  sudo qemu-nbd --connect="$NBD" "$img"
  sleep 0.5
  # Sector 293601280 = 140 GiB (strictly > 268,435,455 = 2^28 - 1 = 128 GiB!)
  # Size 4194304 sectors = 2 GiB, type 0x0c (W95 FAT32 LBA)
  printf 'label: dos\nunit: sectors\n293601280,4194304,c\n' | sudo sfdisk "$NBD" >/dev/null
  sudo partprobe "$NBD" 2>/dev/null || true
  sleep 0.5
  sudo mkfs.vfat -F 32 -n BIG150G "${NBD}p1" >/dev/null
  sync
  nbd_disconnect
}

check_fat_overlay() {
  local img="$1"
  local label="$2"
  nbd_disconnect
  sudo qemu-nbd --connect="$NBD" "$img"
  sleep 0.4
  sudo partprobe "$NBD" 2>/dev/null || true
  sleep 0.4
  echo "--- fsck.vfat ($label) ---"
  sudo fsck.vfat -n "${NBD}p1" || true
  nbd_disconnect
}

run_scenario() {
  local sc="$1"
  local ram="512"
  local stress_args=""
  local extra_sysini=""
  local attach_cd=1
  local attach_big=0
  local do_reboot=0
  local timeout_s=150

  case "$sc" in
    A)
      echo "====================================================================="
      echo " SCENARIO A: Pure VirtIO (0 IDE!), 512MB RAM, C:+D:+scsi-cd E: FULL STRESS"
      echo "====================================================================="
      ;;
    B)
      echo "====================================================================="
      echo " SCENARIO B: >137 GiB (32-bit LBA @ 140 GiB) BIG150G Verification"
      echo "====================================================================="
      attach_big=1
      stress_args="/QUICK"
      ;;
    C)
      echo "====================================================================="
      echo " SCENARIO C: Low-RAM (64 MB) Pure VirtIO-SCSI Stress"
      echo "====================================================================="
      ram="64"
      stress_args="/QUICK"
      ;;
    D)
      echo "====================================================================="
      echo " SCENARIO D: High-RAM (1024 MB) Pure VirtIO-SCSI Stress (DMA >512MB)"
      echo "====================================================================="
      ram="1024"
      extra_sysini="1"
      stress_args="/QUICK"
      ;;
    E)
      echo "====================================================================="
      echo " SCENARIO E: Warm Reboot Cycle on Pure VirtIO-SCSI (HwAdapterState)"
      echo "====================================================================="
      do_reboot=1
      stress_args="/QUICK"
      timeout_s=160
      ;;
    *)
      echo "Unknown scenario: $sc (use A|B|C|D|E)" >&2
      exit 1
      ;;
  esac

  local os_ov="/tmp/vs-${sc}-os.qcow2"
  local dt_ov="/tmp/vs-${sc}-d.qcow2"
  local big_img="/tmp/vs-${sc}-big150g.qcow2"
  local dbg="/tmp/vs-${sc}-dbg.log"
  local ser="/tmp/vs-${sc}-ser.log"
  local trc="/tmp/vs-${sc}-trc.log"
  local err="/tmp/vs-${sc}-err.log"
  local mon="/tmp/vs-${sc}-mon.sock"

  rm -f "$os_ov" "$dt_ov" "$big_img" "$dbg" "$ser" "$trc" "$err" "$mon"
  qemu-img create -f qcow2 -b "$BASE_TEST" -F qcow2 "$dt_ov" >/dev/null

  local run_cmd
  if [[ "$do_reboot" == "1" ]]; then
    run_cmd="/REBOOTTEST"
  elif [[ -n "$stress_args" ]]; then
    run_cmd="${stress_args} /SHUTDOWN"
  else
    run_cmd="/SHUTDOWN"
  fi

  prep_os_overlay "$os_ov" "$run_cmd" "$extra_sysini"

  if [[ "$attach_big" == "1" ]]; then
    create_big150g_disk "$big_img"
  fi

  local qargs=(
    qemu-system-i386 -enable-kvm
    -machine pc,acpi=on,vmport=on
    -m "$ram"
    -cpu host
    -rtc base=localtime
    -boot menu=on
    -vga std -display none
    -netdev user,id=legnet0 -device pcnet,netdev=legnet0,addr=0x3
    -device virtio-scsi-pci,id=vscsi0,addr=0x4,disable-legacy=off,disable-modern=on
    -drive "file=${os_ov},if=none,id=osdisk0,format=qcow2"
    -device scsi-hd,bus=vscsi0.0,scsi-id=0,drive=osdisk0,bootindex=1
    -drive "file=${dt_ov},if=none,id=vscsidisk0,format=qcow2"
    -device scsi-hd,bus=vscsi0.0,scsi-id=1,drive=vscsidisk0
    -chardev "file,id=dbg,path=${dbg}"
    -device isa-debugcon,iobase=0xe9,chardev=dbg
    -serial "file:${ser}"
    -trace "virtio*" -D "${trc}"
    -monitor "unix:${mon},server,nowait"
  )

  if [[ "$attach_cd" == "1" ]]; then
    qargs+=(
      -drive "file=${DEPLOY_ISO},if=none,id=vcd0,media=cdrom,readonly=on"
      -device scsi-cd,bus=vscsi0.0,scsi-id=2,drive=vcd0
    )
  fi

  if [[ "$attach_big" == "1" ]]; then
    qargs+=(
      -drive "file=${big_img},if=none,id=bigdisk0,format=qcow2"
      -device scsi-hd,bus=vscsi0.0,scsi-id=3,drive=bigdisk0
    )
  fi

  # Launch QEMU via sg kvm (inherits kvm group cleanly)
  local qcmd
  qcmd=$(printf '%q ' "${qargs[@]}")
  sg kvm -c "$qcmd" 2>"$err" &
  local qpid=$!

  cleanup_vm() {
    if kill -0 "$qpid" 2>/dev/null; then
      printf 'quit\n' | socat - "UNIX-CONNECT:${mon}" >/dev/null 2>&1 || true
      sleep 0.5
      kill "$qpid" 2>/dev/null || true
    fi
    wait "$qpid" 2>/dev/null || true
  }
  trap cleanup_vm EXIT

  local target_passes=1
  [[ "$do_reboot" == "1" ]] && target_passes=2

  local passed=0
  local done_wait=0
  local start_ts
  start_ts=$(date +%s)

  while true; do
    local now
    now=$(date +%s)
    local elapsed=$((now - start_ts))

    if ! kill -0 "$qpid" 2>/dev/null; then
      echo "[info] QEMU exited cleanly at ${elapsed}s!"
      break
    fi

    local pcount=0
    local fcount=0
    if [[ -f "$ser" ]]; then
      pcount=$(grep -c "VIOSTRESS RESULT: ALL PASS" "$ser" 2>/dev/null || true)
      fcount=$(grep -c "VIOSTRESS RESULT: FAILED" "$ser" 2>/dev/null || true)
    fi

    if [[ "$fcount" -gt 0 ]]; then
      echo "[FAIL] viostress reported failure at ${elapsed}s!"
      break
    fi

    if [[ "$pcount" -ge "$target_passes" ]]; then
      if [[ "$done_wait" == "0" ]]; then
        echo "[ok] Observed ${pcount}/${target_passes} ALL PASS on COM1 at ${elapsed}s! Waiting up to 12s for clean shutdown..."
        passed=1
        done_wait=1
        local shut_deadline=$((elapsed + 12))
      fi
      # Also stop waiting once HwAdapterState SaveState=0 or shutdown stats appear + 2s grace
      if grep -q "HwAdapterState SaveState=0" "$dbg" 2>/dev/null && [[ "$elapsed" -ge $((shut_deadline - 9)) ]]; then
        sleep 1
        break
      fi
      if [[ "$elapsed" -ge "$shut_deadline" ]]; then
        echo "[info] Shutdown grace elapsed at ${elapsed}s; sampling final stats..."
        break
      fi
    fi

    if [[ "$elapsed" -ge "$timeout_s" ]]; then
      echo "[TIMEOUT] Scenario ${sc} timed out at ${timeout_s}s!"
      break
    fi
    sleep 1
  done

  # Capture monitor stats & screenshot before quitting if still alive
  if kill -0 "$qpid" 2>/dev/null; then
    echo "=== MONITOR INFO IRQ ==="
    printf 'info irq\n' | socat - "UNIX-CONNECT:${mon}" 2>/dev/null | grep -v " 0$" | grep -E 'IRQ|^[[:space:]]*[0-9]+:' || true
    echo "=== MONITOR INFO BLOCKSTATS ==="
    printf 'info blockstats\n' | socat - "UNIX-CONNECT:${mon}" 2>/dev/null | grep -E 'osdisk0|vscsidisk0|vcd0|bigdisk0' || true
    printf 'screendump /tmp/vs-%s.ppm\n' "$sc" | socat - "UNIX-CONNECT:${mon}" >/dev/null 2>&1 || true
    printf 'quit\n' | socat - "UNIX-CONNECT:${mon}" >/dev/null 2>&1 || true
    wait "$qpid" 2>/dev/null || true
  fi
  trap - EXIT

  echo "=== COM1 VIOSTRESS OUTPUT ==="
  cat "$ser" || true

  echo "=== RING-0 PORT 0xE9 LOG ==="
  cat "$dbg" || true

  echo "=== VIRTIO TRACE SUMMARY ==="
  local tlines terrors
  tlines=$(wc -l < "$trc" 2>/dev/null || echo 0)
  terrors=$(grep -iE 'error|invalid|fail|bad_' "$trc" 2>/dev/null | grep -cv 'tag=0x' || true)
  echo "Total VirtIO trace lines: ${tlines} | Real VirtIO trace errors: ${terrors}"
  if [[ "$terrors" -gt 0 ]]; then
    echo "--- Matching trace lines (first 15) ---"
    grep -iE 'error|invalid|fail|bad_' "$trc" | grep -v 'tag=0x' | head -n 15 || true
  fi

  echo "=== QEMU STDERR ==="
  grep -v "pw\.conf" "$err" 2>/dev/null || true

  # Also verify C:\STRESS.LOG & fsck on overlays
  check_fat_overlay "$os_ov" "C: os_ov"
  check_fat_overlay "$dt_ov" "D: dt_ov"
  if [[ "$attach_big" == "1" ]]; then
    check_fat_overlay "$big_img" "BIG150G @ 140 GiB"
    echo "--- BIG150G qcow2 actual host disk usage (proves sparse & >140GiB writes) ---"
    qemu-img info "$big_img" | grep -E 'virtual size|disk size'
  fi

  local final_pcount=0
  local final_fcount=0
  if [[ -f "$ser" ]]; then
    final_pcount=$(grep -c "VIOSTRESS RESULT: ALL PASS" "$ser" 2>/dev/null || true)
    final_fcount=$(grep -c "VIOSTRESS RESULT: FAILED" "$ser" 2>/dev/null || true)
  fi
  # Clean up large temp files
  rm -f "$os_ov" "$dt_ov" "$big_img" "$dbg" "$ser" "$trc" "$err" "$mon" "/tmp/vs-${sc}.ppm"

  if [[ "$final_pcount" -lt "$target_passes" || "$final_fcount" -gt 0 || "$terrors" != "0" ]]; then
    echo ">>> SCENARIO ${sc}: FAILED (passes=${final_pcount}/${target_passes}, fails=${final_fcount}, trace_hits=${terrors}) <<<"
    return 1
  fi
  echo ">>> SCENARIO ${sc}: PASSED <<<"
  return 0
}

run_scenario "$SCENARIO"
