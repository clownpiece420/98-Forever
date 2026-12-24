#!/usr/bin/env bash
# test-gpu-desktop.sh - Direct 100% Pure-VirtIO Win98SE 800x600x32 Desktop Test
#   Boots Windows 98 SE with ZERO IDE, ZERO legacy NIC, ZERO -vga std:
#     - virtio-vga-gl   (viogpu9.vxd + viogpu9.drv 16-bit DIBENG 32bpp + VirGL 3D!)
#     - virtio-scsi-pci (vioscsi9.mpd)
#     - virtio-net-pci  (vionet9.sys)
set -euo pipefail

LAB="${LAB:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
DRV=$LAB/drivers/viogpu9x
GOLDEN=$LAB/images/tier1-golden-virtio-storage-net.qcow2.bak
SCRATCH=/tmp/viogpu-desk-disk.qcow2
MNT=/tmp/viogpu-desk-mnt
MON=/tmp/viogpu-desk-mon.sock
DBG=/tmp/viogpu-desk-dbg.log
TRC=/tmp/viogpu-desk-trace.log
PPM=/tmp/viogpu-desk.ppm
PNG=/tmp/viogpu-desk.png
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

echo "=== [1/4] Preparing scratch overlay (viogpu9.drv + viogpu9.vxd via SYSTEM.INI) ==="
rm -f "$SCRATCH" "$DBG" "$TRC" "$PPM" "$PNG" "$MON" /tmp/viogpu-desk-final.ppm
mkdir -p "$MNT"
qemu-img create -f qcow2 -F qcow2 -b "$GOLDEN" "$SCRATCH" >/dev/null

sudo modprobe nbd max_part=8
sudo qemu-nbd -d "$NBD" 2>/dev/null || true
sudo qemu-nbd -c "$NBD" "$SCRATCH"
sleep 0.5
sudo mount -t vfat -o uid=$(id -u),gid=$(id -g),shortname=winnt "${NBD}p1" "$MNT"

cp -f "$DRV/viogpu9.vxd" "$MNT/WINDOWS/SYSTEM/VIOGPU9.VXD"
cp -f "$DRV/viogpu9.drv" "$MNT/WINDOWS/SYSTEM/VIOGPU9.DRV"
mkdir -p "$MNT/WIN98" "$MNT/WINDOWS/INF" "$MNT/TOOLS"
cp -f "$DRV/viogpu9.vxd" "$MNT/WIN98/VIOGPU9.VXD"
cp -f "$DRV/viogpu9.drv" "$MNT/WIN98/VIOGPU9.DRV"
cp -f "$DRV/viogpu9.inf" "$MNT/WINDOWS/INF/VIOGPU9.INF"
cp -f "$DRV/viogputest.exe" "$MNT/TOOLS/VIOGPUT.EXE"
cp -f "$DRV/virgltest.exe"  "$MNT/TOOLS/VIRGL3D.EXE"
printf 'desk=1\r\nhold=5\r\nshut=1\r\n' > "$MNT/VIOGPU.CFG"
rm -f "$MNT/VIOGPU.LOG"

# Explicitly insert display.drv=viogpu9.drv under [boot], device=viogpu9.vxd under [386Enh],
# and [display] 800x600x32 into SYSTEM.INI!
python3 - "$MNT/WINDOWS/SYSTEM.INI" "$MNT/WINDOWS/WIN.INI" <<'PY'
import sys, re

sysini, winini = sys.argv[1], sys.argv[2]
txt = open(sysini, "rb").read().decode("latin1")

# Remove any existing display.drv= line and insert directly under [boot]
txt = re.sub(r'(?im)^display\.drv=.*\r?\n?', '', txt)
txt = re.sub(r'(?im)^(\[boot\]\r?\n)', r'\1display.drv=viogpu9.drv\r\n', txt, count=1)

# Insert device=viogpu9.vxd directly under [386Enh] (or create section if missing)
txt = re.sub(r'(?im)^device=viogpu9\.vxd\s*\r?\n?', '', txt)
if re.search(r'(?im)^\[386Enh\]', txt):
    txt = re.sub(r'(?im)^(\[386Enh\][^\r\n]*\r?\n)', r'\1device=viogpu9.vxd\r\n', txt, count=1)
else:
    txt += "\r\n[386Enh]\r\ndevice=viogpu9.vxd\r\n"

# Set [display] 800x600x32
if re.search(r'(?im)^\[display\]', txt):
    txt = re.sub(r'(?im)^(\[display\]\r?\n)', r'\1x_resolution=800\r\ny_resolution=600\r\nbpp=32\r\ndpi=96\r\n', txt, count=1)
else:
    txt += "\r\n[display]\r\nx_resolution=800\r\ny_resolution=600\r\nbpp=32\r\ndpi=96\r\n"

open(sysini, "wb").write(txt.encode("latin1"))

wtxt = open(winini, "rb").read().decode("latin1")
if re.search(r'(?im)^run=.*$', wtxt):
    wtxt = re.sub(r'(?im)^run=.*$', lambda m: 'run=C:\\TOOLS\\VIOGPUT.EXE', wtxt, count=1)
else:
    wtxt = wtxt.replace("[windows]\r\n", "[windows]\r\nrun=C:\\TOOLS\\VIOGPUT.EXE\r\n", 1)
open(winini, "wb").write(wtxt.encode("latin1"))
PY

echo "--- Verified SYSTEM.INI injections ---"
grep -iE 'display\.drv|viogpu9|x_resolution' "$MNT/WINDOWS/SYSTEM.INI" || true

sync
sudo umount "$MNT"
sudo qemu-nbd -d "$NBD"

echo "=== [2/4] Booting 100% Pure-VirtIO Win98SE (-vga none -device virtio-vga-gl) ==="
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
    >/tmp/viogpu-desk-qemu.out 2>&1 &
QPID=$!

echo "=== [3/4] Waiting for [viogpu9.drv] Desktop scanout ACTIVE! ==="
CAPTURED=0
DISMISSED=0
for sec in $(seq 1 60); do
    if ! kill -0 "$QPID" 2>/dev/null; then
        echo "QEMU shut down cleanly at ${sec}s!"
        break
    fi
    if [ "$CAPTURED" -eq 0 ] && [ -f "$DBG" ] && grep -q "Desktop scanout ACTIVE" "$DBG"; then
        echo ">>> [viogpu9.drv] Desktop scanout ACTIVE at ${sec}s!"
        sleep 2
        printf 'sendkey esc\n' | socat - UNIX-CONNECT:"$MON" >/dev/null 2>&1 || true
        sleep 1
        printf 'sendkey esc\n' | socat - UNIX-CONNECT:"$MON" >/dev/null 2>&1 || true
        sleep 2
        printf 'screendump %s\n' "$PPM" | socat - UNIX-CONNECT:"$MON" >/dev/null 2>&1 || true
        sleep 1
        CAPTURED=1
    fi
    if [ "$sec" -eq 30 ] && [ "$CAPTURED" -eq 0 ]; then
        printf 'screendump %s\n' "$PPM" | socat - UNIX-CONNECT:"$MON" >/dev/null 2>&1 || true
        CAPTURED=1
    fi
    sleep 1
done

if kill -0 "$QPID" 2>/dev/null; then
    echo "WARN: timeout waiting for shutdown, capturing final screendump & quitting"
    printf 'screendump /tmp/viogpu-desk-final.ppm\nquit\n' | socat - UNIX-CONNECT:"$MON" >/dev/null 2>&1 || true
    sleep 2
fi
wait "$QPID" 2>/dev/null || true
QPID=""

echo "=== [4/4] Inspecting Results, Debugcon, Trace & Desktop PNG ==="
sudo qemu-nbd -c "$NBD" "$SCRATCH"
sleep 0.5
sudo mount -t vfat -o ro "${NBD}p1" "$MNT"
echo "--- C:\\VIOGPU.LOG ---"
cat "$MNT/VIOGPU.LOG" 2>/dev/null || echo "(MISSING)"
if [ -f "$MNT/DESKTOP.BMP" ]; then
    cp -f "$MNT/DESKTOP.BMP" /tmp/viogpu-desk-fb.bmp
    python3 -c 'from PIL import Image; im=Image.open("/tmp/viogpu-desk-fb.bmp"); im.save("/tmp/viogpu-desk-fb.png"); print("Saved /tmp/viogpu-desk-fb.png", im.size)'
fi
sudo umount "$MNT"
sudo fsck.vfat -n "${NBD}p1" | tail -n 5 || true
sudo qemu-nbd -d "$NBD"

echo "--- Port 0xE9 debugcon ([viogpu9] / [VD] lines) ---"
grep -aE 'viogpu9|\[VD\]' "$DBG" || echo "(none)"

echo "--- QEMU virtio_gpu trace summary ---"
wc -l "$TRC" || true
head -n 25 "$TRC" || true
echo "...tail..."
tail -n 12 "$TRC" || true

if [ -f "$PPM" ]; then
    python3 - "$PPM" "$PNG" <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1])
im.save(sys.argv[2])
print(f"Converted {sys.argv[1]} -> {sys.argv[2]} ({im.size})")
PY
fi
