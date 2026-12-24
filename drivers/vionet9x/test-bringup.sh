#!/usr/bin/env bash
# Headless automated bring-up test for vionet9.sys (VirtIO-Net NDIS 4.0 miniport).
# Uses disposable scratch overlay off tier1-golden-vioscsi-v021.qcow2.bak — leaves golden & live VM untouched.
set -euo pipefail

LAB="${LAB:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
DRV_DIR="$LAB/drivers/vionet9x"
BASE="$LAB/images/tier1-golden-vioscsi-v021.qcow2.bak"
OS_OV=/tmp/vn-test-os.qcow2
DBG=/tmp/vn-test-dbg.log
TRC=/tmp/vn-test-trc.log
MON=/tmp/vn-test-mon.sock

make -C "$DRV_DIR" all >/dev/null
rm -f "$OS_OV" "$DBG" "$TRC" "$MON" /tmp/vn-test-*.ppm /tmp/vn-test-*.png
qemu-img create -f qcow2 -b "$BASE" -F qcow2 "$OS_OV" >/dev/null

mkdir -p /tmp/vs-mnt
sudo umount /tmp/vs-mnt 2>/dev/null || true
sudo qemu-nbd --disconnect /dev/nbd2 2>/dev/null || true
sleep 0.3
sudo qemu-nbd --connect=/dev/nbd2 "$OS_OV"
sleep 0.5; sudo partprobe /dev/nbd2 2>/dev/null || true; sleep 0.4
sudo mount -t vfat -o rw,uid=$(id -u),gid=$(id -g),shortname=mixed /dev/nbd2p1 /tmp/vs-mnt

# Stage vionet9.inf in C:\WINDOWS\INF\ (so PnP discovers it immediately) & vionet9.sys in C:\WINDOWS\SYSTEM\
mkdir -p /tmp/vs-mnt/WINDOWS/INF/OTHER
cp "$DRV_DIR/vionet9.inf" /tmp/vs-mnt/WINDOWS/INF/VIONET9.INF
cp "$DRV_DIR/vionet9.sys" /tmp/vs-mnt/WINDOWS/SYSTEM/VIONET9.SYS
# Also place copies at C:\VIONET9\ in case PnP prompts for driver source disk
mkdir -p /tmp/vs-mnt/VIONET9
cp "$DRV_DIR/vionet9.inf" "$DRV_DIR/vionet9.sys" /tmp/vs-mnt/VIONET9/
sync
sudo umount /tmp/vs-mnt
sudo qemu-nbd --disconnect /dev/nbd2 >/dev/null
sleep 0.3

# Boot with ONLY virtio-net-pci (addr=0x5, Legacy 0.9.5) + pure VirtIO-SCSI C: (ZERO legacy pcnet!)
sg kvm -c "qemu-system-i386 -enable-kvm -machine pc,acpi=on,vmport=on -m 512 -cpu host \
  -rtc base=localtime -boot menu=on -vga std -display none \
  -device virtio-scsi-pci,id=vscsi0,addr=0x4,disable-legacy=off,disable-modern=on \
  -drive file=$OS_OV,if=none,id=osdisk0,format=qcow2 \
  -device scsi-hd,bus=vscsi0.0,scsi-id=0,drive=osdisk0,bootindex=1 \
  -netdev user,id=vnet0 \
  -device virtio-net-pci,netdev=vnet0,addr=0x5,mac=52:54:00:98:12:34,disable-legacy=off,disable-modern=on \
  -chardev file,id=dbg,path=$DBG -device isa-debugcon,iobase=0xe9,chardev=dbg \
  -trace 'virtio*' -D $TRC \
  -monitor unix:$MON,server,nowait" 2>/dev/null &
QPID=$!
trap 'printf "quit\n" | socat -t 1 - UNIX-CONNECT:$MON >/dev/null 2>&1 || true; wait $QPID 2>/dev/null || true' EXIT

for i in $(seq 1 40); do
  if grep -q "patched vmmouse absolute enabled" "$DBG" 2>/dev/null; then
    echo "[ok] Desktop/GUI reached at ${i}s! Waiting 12s for PnP enumeration..."
    sleep 12
    break
  fi
  sleep 1
done

printf 'screendump /tmp/vn-test-1.ppm\n' | socat -t 2 - "UNIX-CONNECT:$MON" >/dev/null 2>&1 || true
sleep 0.5
printf 'info irq\n' | socat -t 1 - "UNIX-CONNECT:$MON" 2>/dev/null | grep -v " 0$" | grep -E 'IRQ|^[[:space:]]*[0-9]+:' || true
printf 'info pci\n' | socat -t 1 - "UNIX-CONNECT:$MON" 2>/dev/null | grep -A 8 -iE 'Ethernet|1af4:1000' || true
printf 'quit\n' | socat -t 1 - "UNIX-CONNECT:$MON" >/dev/null 2>&1 || true
wait "$QPID" 2>/dev/null || true
trap - EXIT

echo "=== RING-0 PORT 0xE9 LOG ==="
grep -E 'vionet9|qemouse|vioscsi9.*DRIVER_OK' "$DBG" || true
echo "=== TRACE VIONET EVENTS ==="
grep -i 'virtio_net\|virtio_set_status' "$TRC" | head -n 30 || true

if [[ -f /tmp/vn-test-1.ppm ]]; then
  python3 -c 'from PIL import Image; Image.open("/tmp/vn-test-1.ppm").save("/tmp/vn-test-1.png"); print("Saved /tmp/vn-test-1.png")'
  rm -f /tmp/vn-test-1.ppm
fi
rm -f "$OS_OV" "$DBG" "$TRC" "$MON"
