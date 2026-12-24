#!/usr/bin/env bash
# test-gpu-desk3d.sh - Grand Coexistence Verification:
#   1024x768x32 Pure-VirtIO Win98SE Desktop (virtio-vga-gl + virtio-scsi + virtio-net)
#   running real-time animated VirGL 3D shader window (VIRGL3D.EXE) + clean shutdown!
set -euo pipefail

LAB="${LAB:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
DRV=$LAB/drivers/viogpu9x
GOLDEN=$LAB/images/tier1-golden-virtio-storage-net.qcow2.bak
SCRATCH=/tmp/viogpu-d3d-disk.qcow2
MNT=/tmp/viogpu-d3d-mnt
MON=/tmp/viogpu-d3d-mon.sock
DBG=/tmp/viogpu-d3d-dbg.log
TRC=/tmp/viogpu-d3d-trace.log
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

rm -f "$SCRATCH" "$DBG" "$TRC" "$MON" /tmp/viogpu-desk3d.png
mkdir -p "$MNT"
qemu-img create -f qcow2 -F qcow2 -b "$GOLDEN" "$SCRATCH" >/dev/null

sudo modprobe nbd max_part=8
sudo qemu-nbd -d "$NBD" 2>/dev/null || true
sudo qemu-nbd -c "$NBD" "$SCRATCH"
sleep 0.5
sudo mount -t vfat -o uid=$(id -u),gid=$(id -g),shortname=winnt "${NBD}p1" "$MNT"

cp -f "$DRV/viogpu9.vxd" "$MNT/WINDOWS/SYSTEM/VIOGPU9.VXD"
cp -f "$DRV/viogpu9.drv" "$MNT/WINDOWS/SYSTEM/VIOGPU9.DRV"
mkdir -p "$MNT/TOOLS"
cp -f "$DRV/virgltest.exe" "$MNT/TOOLS/VIRGL3D.EXE"
printf 'win=4\r\nshut=1\r\n' > "$MNT/VIOGPU.CFG"
rm -f "$MNT/VIRGL3D.LOG" "$MNT/DESK3D.BMP"

python3 - "$MNT/WINDOWS/SYSTEM.INI" "$MNT/WINDOWS/WIN.INI" <<'PY'
import sys, re
sysini, winini = sys.argv[1], sys.argv[2]
txt = open(sysini, "rb").read().decode("latin1")
txt = re.sub(r'(?im)^display\.drv=.*\r?\n?', '', txt)
txt = re.sub(r'(?im)^(\[boot\]\r?\n)', r'\1display.drv=viogpu9.drv\r\n', txt, count=1)
txt = re.sub(r'(?im)^device=viogpu9\.vxd\s*\r?\n?', '', txt)
if re.search(r'(?im)^\[386Enh\]', txt):
    txt = re.sub(r'(?im)^(\[386Enh\][^\r\n]*\r?\n)', r'\1device=viogpu9.vxd\r\n', txt, count=1)
else:
    txt += "\r\n[386Enh]\r\ndevice=viogpu9.vxd\r\n"
if re.search(r'(?im)^\[display\]', txt):
    txt = re.sub(r'(?im)^(\[display\]\r?\n)', r'\1x_resolution=1024\r\ny_resolution=768\r\nbpp=32\r\ndpi=96\r\n', txt, count=1)
else:
    txt += "\r\n[display]\r\nx_resolution=1024\r\ny_resolution=768\r\nbpp=32\r\ndpi=96\r\n"
open(sysini, "wb").write(txt.encode("latin1"))

wtxt = open(winini, "rb").read().decode("latin1")
if re.search(r'(?im)^run=.*$', wtxt):
    wtxt = re.sub(r'(?im)^run=.*$', lambda m: 'run=C:\\TOOLS\\VIRGL3D.EXE', wtxt, count=1)
else:
    wtxt = wtxt.replace("[windows]\r\n", "[windows]\r\nrun=C:\\TOOLS\\VIRGL3D.EXE\r\n", 1)
open(winini, "wb").write(wtxt.encode("latin1"))
PY

sync
sudo umount "$MNT"
sudo qemu-nbd -d "$NBD"

if [ ! -e /dev/dri/renderD128 ]; then sudo modprobe vgem; fi
sudo chmod 666 /dev/dri/renderD128

sg kvm -c "LIBGL_ALWAYS_SOFTWARE=1 qemu-system-i386 \
    -machine pc-i440fx-8.2,accel=kvm \
    -cpu pentium3 \
    -m 256 \
    -rtc base=localtime \
    -display egl-headless,rendernode=/dev/dri/renderD128 \
    -vga none \
    -device virtio-vga-gl,id=vga0,bus=pci.0,addr=0x2 \
    -device virtio-scsi-pci,id=scsi0,bus=pci.0,addr=0x4,disable-modern=on \
    -drive file=\"$SCRATCH\",if=none,id=hd0,format=qcow2 \
    -device scsi-hd,bus=scsi0.0,scsi-id=0,drive=hd0,bootindex=1 \
    -netdev user,id=net0 \
    -device virtio-net-pci,netdev=net0,bus=pci.0,addr=0x5,disable-modern=on \
    -debugcon file:\"$DBG\" -global isa-debugcon.iobase=0xe9 \
    -trace \"virtio_gpu*\" \
    -D \"$TRC\" \
    -monitor unix:\"$MON\",server,nowait \
    -no-reboot" \
    >/tmp/viogpu-d3d-qemu.out 2>&1 &
QPID=$!

DISMISSED=0
for sec in $(seq 1 60); do
    if ! kill -0 "$QPID" 2>/dev/null; then
        echo "QEMU shut down cleanly at ${sec}s!"
        break
    fi
    if [ "$DISMISSED" -eq 0 ] && [ -f "$DBG" ] && grep -q "Desktop scanout ACTIVE" "$DBG"; then
        sleep 2
        printf 'sendkey esc\n' | socat - UNIX-CONNECT:"$MON" >/dev/null 2>&1 || true
        sleep 1
        printf 'sendkey esc\n' | socat - UNIX-CONNECT:"$MON" >/dev/null 2>&1 || true
        DISMISSED=1
    fi
    sleep 1
done
if kill -0 "$QPID" 2>/dev/null; then
    printf 'quit\n' | socat - UNIX-CONNECT:"$MON" >/dev/null 2>&1 || true
    sleep 2
fi
wait "$QPID" 2>/dev/null || true
QPID=""

sudo qemu-nbd -c "$NBD" "$SCRATCH"
sleep 0.5
sudo mount -t vfat -o ro "${NBD}p1" "$MNT"
echo "--- C:\\VIRGL3D.LOG ---"
cat "$MNT/VIRGL3D.LOG" 2>/dev/null || echo "(MISSING)"
if [ -f "$MNT/DESK3D.BMP" ]; then
    cp -f "$MNT/DESK3D.BMP" /tmp/viogpu-desk3d.bmp
    python3 -c 'from PIL import Image; im=Image.open("/tmp/viogpu-desk3d.bmp"); im.save("/tmp/viogpu-desk3d.png"); print("Saved /tmp/viogpu-desk3d.png", im.size)'
fi
sudo umount "$MNT"
sudo fsck.vfat -n "${NBD}p1" | tail -n 5 || true
sudo qemu-nbd -d "$NBD"
echo "--- QEMU stderr ---"
cat /tmp/viogpu-d3d-qemu.out || true
echo "--- Trace lines ---"
wc -l "$TRC" || true
