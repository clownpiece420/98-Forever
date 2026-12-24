#!/usr/bin/env bash
# test-gpu-3d.sh - Live Win98SE VirGL 3D Shaded Triangle Render Test
#   Boots disposable scratch overlay with Pure VirtIO SCSI + Net + virtio-gpu-gl-pci,
#   runs C:\TOOLS\VIRGL3D.EXE, extracts C:\VIRGL3D.LOG and C:\VIRGL3D.BMP -> PNG!
set -euo pipefail

LAB="${LAB:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
DRV=$LAB/drivers/viogpu9x
GOLDEN=$LAB/images/tier1-golden-virtio-storage-net.qcow2.bak
SCRATCH=/tmp/viogpu-3d-disk.qcow2
MNT=/tmp/viogpu-3d-mnt
MON=/tmp/viogpu-3d-mon.sock
DBG=/tmp/viogpu-3d-debugcon.log
TRC=/tmp/viogpu-3d-trace.log
BMP=/tmp/viogpu-3d-output.bmp
PNG=/tmp/viogpu-3d-output.png
NBD=/dev/nbd2

cleanup() {
    set +e
    if [ -n "${QPID:-}" ] && kill -0 "$QPID" 2>/dev/null; then
        kill "$QPID" 2>/dev/null || true
        wait "$QPID" 2>/dev/null || true
    fi
    sudo umount "$MNT" 2>/dev/null || true
    sudo qemu-nbd -d "$NBD" 2>/dev/null || true
    rm -f "$MON" "$SCRATCH"
}
trap cleanup EXIT

echo "=== [1/4] Preparing disposable scratch overlay with VIRGL3D.EXE ==="
rm -f "$SCRATCH" "$DBG" "$TRC" "$BMP" "$PNG" "$MON"
mkdir -p "$MNT"
qemu-img create -f qcow2 -F qcow2 -b "$GOLDEN" "$SCRATCH" >/dev/null

sudo modprobe nbd max_part=8
sudo qemu-nbd -d "$NBD" 2>/dev/null || true
sudo qemu-nbd -c "$NBD" "$SCRATCH"
sleep 0.5
sudo mount -t vfat -o uid=$(id -u),gid=$(id -g),shortname=winnt "${NBD}p1" "$MNT"

cp -f "$DRV/viogpu9.vxd" "$MNT/WINDOWS/SYSTEM/VIOGPU9.VXD"
mkdir -p "$MNT/TOOLS"
cp -f "$DRV/virgltest.exe" "$MNT/TOOLS/VIRGL3D.EXE"
printf 'hold=2\r\nshut=1\r\n' > "$MNT/VIOGPU.CFG"
rm -f "$MNT/VIRGL3D.LOG" "$MNT/VIRGL3D.BMP"

python3 - "$MNT/WINDOWS/WIN.INI" <<'PY'
import sys, re
p = sys.argv[1]
txt = open(p, "rb").read().decode("latin1")
if re.search(r'(?im)^run=.*$', txt):
    txt = re.sub(r'(?im)^run=.*$', lambda m: 'run=C:\\TOOLS\\VIRGL3D.EXE', txt, count=1)
else:
    txt = txt.replace("[windows]\r\n", "[windows]\r\nrun=C:\\TOOLS\\VIRGL3D.EXE\r\n", 1)
open(p, "wb").write(txt.encode("latin1"))
PY

sync
sudo umount "$MNT"
sudo qemu-nbd -d "$NBD"

echo "=== [2/4] Booting Win98SE with virtio-gpu-gl-pci + VirGL 3D ==="
if [ ! -e /dev/dri/renderD128 ]; then sudo modprobe vgem; fi
sudo chmod 666 /dev/dri/renderD128

sg kvm -c "LIBGL_ALWAYS_SOFTWARE=1 qemu-system-i386 \
    -machine pc-i440fx-8.2,accel=kvm \
    -cpu pentium3 \
    -m 256 \
    -rtc base=localtime \
    -display egl-headless,rendernode=/dev/dri/renderD128 \
    -vga std \
    -device virtio-scsi-pci,id=scsi0,bus=pci.0,addr=0x4,disable-modern=on \
    -drive file=\"$SCRATCH\",if=none,id=hd0,format=qcow2 \
    -device scsi-hd,bus=scsi0.0,scsi-id=0,drive=hd0,bootindex=1 \
    -netdev user,id=net0 \
    -device virtio-net-pci,netdev=net0,bus=pci.0,addr=0x5,disable-modern=on \
    -device virtio-gpu-gl-pci,id=gpu0,bus=pci.0,addr=0x6 \
    -debugcon file:\"$DBG\" -global isa-debugcon.iobase=0xe9 \
    -trace \"virtio_gpu*\" \
    -D \"$TRC\" \
    -monitor unix:\"$MON\",server,nowait \
    -no-reboot" \
    >/tmp/viogpu-3d-qemu.out 2>&1 &
QPID=$!

echo "=== [3/4] Waiting for VirGL 3D render & clean Win98SE shutdown ==="
DISMISSED=0
for sec in $(seq 1 60); do
    if ! kill -0 "$QPID" 2>/dev/null; then
        echo "QEMU exited cleanly at ${sec}s!"
        break
    fi
    if [ "$DISMISSED" -eq 0 ] && [ -f "$DBG" ] && grep -q "qemouse" "$DBG"; then
        sleep 3
        printf 'sendkey esc\n' | socat - UNIX-CONNECT:"$MON" >/dev/null 2>&1 || true
        sleep 1
        printf 'sendkey esc\n' | socat - UNIX-CONNECT:"$MON" >/dev/null 2>&1 || true
        DISMISSED=1
    fi
    sleep 1
done

if kill -0 "$QPID" 2>/dev/null; then
    echo "WARN: timeout waiting for shutdown, sending quit"
    printf 'quit\n' | socat - UNIX-CONNECT:"$MON" >/dev/null 2>&1 || true
    sleep 2
fi
wait "$QPID" 2>/dev/null || true
QPID=""

echo "=== [4/4] Extracting C:\\VIRGL3D.LOG, C:\\VIRGL3D.BMP & QEMU Trace ==="
sudo qemu-nbd -c "$NBD" "$SCRATCH"
sleep 0.5
sudo mount -t vfat -o ro "${NBD}p1" "$MNT"
echo "--- C:\\VIRGL3D.LOG ---"
cat "$MNT/VIRGL3D.LOG" 2>/dev/null || echo "(MISSING)"
if [ -f "$MNT/VIRGL3D.BMP" ]; then
    cp -f "$MNT/VIRGL3D.BMP" "$BMP"
    python3 - "$BMP" "$PNG" <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1])
im.save(sys.argv[2])
print(f"Converted {sys.argv[1]} -> {sys.argv[2]} ({im.size})")
PY
fi
sudo umount "$MNT"
sudo fsck.vfat -n "${NBD}p1" | tail -n 5 || true
sudo qemu-nbd -d "$NBD"

echo "--- QEMU stderr (virglrenderer diagnostics) ---"
cat /tmp/viogpu-3d-qemu.out || true

echo "--- QEMU virtio_gpu 3D trace ---"
cat "$TRC" || true
