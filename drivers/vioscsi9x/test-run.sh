#!/usr/bin/env bash
# Fast automated bring-up test harness for vioscsi9.mpd against tier1-golden-pci.qcow2.bak.
# Compiles vioscsi9.mpd, injects it into a disposable overlay, boots Win98SE under KVM,
# and prints Port 0xE9 Ring-0 logs + QEMU VirtIO traces + IRQ 11 + blockstats.

set -euo pipefail
LAB="${LAB:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
DRV_DIR="$LAB/drivers/vioscsi9x"
BASE="$LAB/images/tier1-golden-pci.qcow2.bak"
SCRATCH=/tmp/vioscsi-iter.qcow2
MNT=/tmp/vioscsi-iter-mnt
DBG=/tmp/vioscsi-iter-dbg.log
TRC=/tmp/vioscsi-iter-trc.log
ERR=/tmp/vioscsi-iter-err.log
MON=/tmp/vioscsi-iter-mon.sock

make -C "$DRV_DIR" all

rm -rf "$SCRATCH" "$MNT" "$DBG" "$TRC" "$ERR" "$MON"
mkdir -p "$MNT"
qemu-img create -f qcow2 -b "$BASE" -F qcow2 "$SCRATCH" >/dev/null

sudo qemu-nbd --disconnect /dev/nbd1 2>/dev/null || true
sudo qemu-nbd --connect=/dev/nbd1 "$SCRATCH"
sleep 0.5
sudo partprobe /dev/nbd1 2>/dev/null || true
sleep 0.5
sudo mount -t vfat -o rw,uid=$(id -u),gid=$(id -g),shortname=mixed /dev/nbd1p1 "$MNT"
cp "$DRV_DIR/vioscsi9.mpd" "$MNT/WINDOWS/SYSTEM/IOSUBSYS/VIOSCSI9.MPD"
sync
sudo umount "$MNT"
sudo qemu-nbd --disconnect /dev/nbd1 >/dev/null
sleep 0.3
rmdir "$MNT"

sg kvm -c "qemu-system-i386 -enable-kvm -machine pc,acpi=on,vmport=on -m 512 -cpu host \
  -drive file=$SCRATCH,if=ide,index=0,format=qcow2 \
  -drive file=$LAB/images/deploy.iso,if=none,id=cd0,media=cdrom,readonly=on \
  -device ide-cd,bus=ide.1,unit=0,drive=cd0 \
  -netdev user,id=legnet0 -device pcnet,netdev=legnet0 \
  -device virtio-scsi-pci,id=vscsi0,disable-legacy=off,disable-modern=on \
  -drive file=$LAB/images/virtio-test.qcow2,if=none,id=vscsidisk0,format=qcow2,snapshot=on \
  -device scsi-hd,bus=vscsi0.0,drive=vscsidisk0 \
  -vga std -display none \
  -chardev file,id=dbg,path=$DBG -device isa-debugcon,iobase=0xe9,chardev=dbg \
  -trace 'virtio_scsi*' -trace 'virtio_set_status' -trace 'virtio_pci_notify*' -trace 'virtio_notify' -D $TRC \
  -monitor unix:$MON,server,nowait" \
  2>"$ERR" &
QPID=$!
cleanup() {
  printf 'quit\n' | socat - "UNIX-CONNECT:$MON" >/dev/null 2>&1 || true
  wait "$QPID" 2>/dev/null || true
  rm -f "$SCRATCH" "$MON"
}
trap cleanup EXIT

for i in $(seq 1 45); do
  if grep -q "patched vmmouse absolute enabled" "$DBG" 2>/dev/null; then
    echo "[ok] Desktop reached at ${i}s! Waiting 4s for volume mount..."
    sleep 4
    break
  fi
  sleep 1
done

echo "=== PORT 0xE9 RING-0 LOG ==="
cat "$DBG" || true
echo ""
echo "=== IRQ COUNTS ==="
printf 'info irq\n' | socat - "UNIX-CONNECT:$MON" 2>/dev/null | grep -v " 0$" | head -n 18 || true
echo "=== BLOCKSTATS ==="
printf 'info blockstats\n' | socat - "UNIX-CONNECT:$MON" 2>/dev/null | grep -E "ide0-hd0|vscsidisk0" || true
echo "=== QEMU VIRTIO TRACE (non-zero tags or status transitions!) ==="
grep -E "virtio_set_status|tag=0x[1-9a-fA-F]" "$TRC" | head -n 50 || true
echo "=== QEMU STDERR ==="
cat "$ERR" | grep -v "pw\.conf" || true

printf 'screendump /tmp/vioscsi-iter.ppm\n' | socat - "UNIX-CONNECT:$MON" >/dev/null 2>&1 || true
python3 -c 'from PIL import Image; Image.open("/tmp/vioscsi-iter.ppm").save("/tmp/vioscsi-iter.png")' 2>/dev/null || true
rm -f /tmp/vioscsi-iter.ppm "$DBG" "$TRC" "$ERR"
