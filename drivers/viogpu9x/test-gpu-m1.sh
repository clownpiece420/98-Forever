#!/usr/bin/env bash
# test-gpu-m1.sh - Live Win98SE Milestone 1 Bring-Up:
#   Ring-0 viogpu9.vxd (VirtIO 1.0 Modern) + virtio-gpu-gl-pci (2D + VirGL 3D)
#   Runs on a disposable scratch overlay (leaves live VM & golden images untouched).
set -euo pipefail

LAB="${LAB:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
DRV=$LAB/drivers/viogpu9x
GOLDEN=$LAB/images/tier1-golden-virtio-storage-net.qcow2.bak
SCRATCH=/tmp/viogpu-m1-disk.qcow2
MNT=/tmp/viogpu-m1-mnt
MON=/tmp/viogpu-m1-mon.sock
DBG=/tmp/viogpu-m1-debugcon.log
TRC=/tmp/viogpu-m1-trace.log
PPM=/tmp/viogpu-m1-scanout.ppm
PNG=/tmp/viogpu-m1-scanout.png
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

echo "=== [1/5] Preparing disposable scratch overlay ==="
rm -f "$SCRATCH" "$DBG" "$TRC" "$PPM" "$PNG" "$MON"
mkdir -p "$MNT"
qemu-img create -f qcow2 -F qcow2 -b "$GOLDEN" "$SCRATCH" >/dev/null

sudo modprobe nbd max_part=8
sudo qemu-nbd -d "$NBD" 2>/dev/null || true
sudo qemu-nbd -c "$NBD" "$SCRATCH"
sleep 0.5
sudo mount -t vfat -o uid=$(id -u),gid=$(id -g),shortname=winnt "${NBD}p1" "$MNT"

cp -f "$DRV/viogpu9.vxd" "$MNT/WINDOWS/SYSTEM/VIOGPU9.VXD"
mkdir -p "$MNT/WIN98" "$MNT/WINDOWS/INF" "$MNT/TOOLS"
cp -f "$DRV/viogpu9.vxd" "$MNT/WIN98/VIOGPU9.VXD"
cat > "$MNT/WINDOWS/INF/VIOGPU9M.INF" <<'EOF'
[Version]
Signature="$CHICAGO$"
Class=System
ClassGUID={4D36E97D-E325-11CE-BFC1-08002BE10318}
Provider=%Mfg%
DriverVer=12/16/2026,0.1.0.0

[Manufacturer]
%Mfg%=VirtIO

[VirtIO]
%DevDesc%=VioGpuM1, PCI\VEN_1AF4&DEV_1050

[VioGpuM1]
CopyFiles=VioGpuM1.Copy

[VioGpuM1.Copy]
viogpu9.vxd,,,0x00000004

[DestinationDirs]
DefaultDestDir=11

[SourceDisksNames]
1="VirtIO-GPU Win98 Driver","",1

[SourceDisksFiles]
viogpu9.vxd=1

[Strings]
Mfg="Win98 VirtIO Lab"
DevDesc="VirtIO-GPU 1.0 2D/VirGL 3D Accelerator"
EOF
cp -f "$DRV/viogputest.exe" "$MNT/TOOLS/VIOGPUT.EXE"
printf 'hold=6\r\nshut=1\r\n' > "$MNT/VIOGPU.CFG"
rm -f "$MNT/VIOGPU.LOG"

# Wire WIN.INI run= to launch C:\TOOLS\VIOGPUT.EXE automatically on desktop startup
python3 - "$MNT/WINDOWS/WIN.INI" <<'PY'
import sys, re
p = sys.argv[1]
txt = open(p, "rb").read().decode("latin1")
if re.search(r'(?im)^run=.*$', txt):
    txt = re.sub(r'(?im)^run=.*$', lambda m: 'run=C:\\TOOLS\\VIOGPUT.EXE', txt, count=1)
else:
    txt = txt.replace("[windows]\r\n", "[windows]\r\nrun=C:\\TOOLS\\VIOGPUT.EXE\r\n", 1)
open(p, "wb").write(txt.encode("latin1"))
PY

sync
sudo umount "$MNT"
sudo qemu-nbd -d "$NBD"

echo "=== [2/5] Booting Win98SE (Pure VirtIO SCSI + Net + virtio-gpu-gl-pci) ==="
# Ensure vgem render node is present & accessible for headless VirGL 3D
if [ ! -e /dev/dri/renderD128 ]; then
    sudo modprobe vgem
fi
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
    >/tmp/viogpu-m1-qemu.out 2>&1 &
QPID=$!

echo "=== [3/5] Waiting for [viogpu9] Test pattern flushed OK (up to 60s) ==="
CAPTURED=0
DISMISSED=0
for sec in $(seq 1 60); do
    if ! kill -0 "$QPID" 2>/dev/null; then
        echo "QEMU exited at ${sec}s"
        break
    fi
    if [ "$DISMISSED" -eq 0 ] && [ -f "$DBG" ] && grep -q "qemouse" "$DBG"; then
        sleep 3
        echo ">>> Desktop up at ${sec}s; pressing ESC to dismiss Add New Hardware Wizard..."
        printf 'sendkey esc\n' | socat - UNIX-CONNECT:"$MON" >/dev/null 2>&1 || true
        sleep 1
        printf 'sendkey esc\n' | socat - UNIX-CONNECT:"$MON" >/dev/null 2>&1 || true
        DISMISSED=1
    fi
    if [ "$sec" -eq 25 ] && [ "$CAPTURED" -eq 0 ]; then
        printf 'screendump /tmp/viogpu-m1-vga.ppm\n' | socat - UNIX-CONNECT:"$MON" >/dev/null 2>&1 || true
    fi
    if [ "$CAPTURED" -eq 0 ] && [ -f "$DBG" ] && grep -q "Test pattern flushed OK" "$DBG"; then
        echo ">>> Detected VirtIO-GPU scanout flush at ${sec}s! Sleeping 1s for Ring-3 + cursor, then capturing screendump..."
        sleep 1
        printf 'screendump %s gpu0 0\n' "$PPM" | socat - UNIX-CONNECT:"$MON" >/dev/null 2>&1 || true
        sleep 0.5
        CAPTURED=1
    fi
    sleep 1
done

echo "=== [4/5] Waiting for clean Win98SE shutdown ==="
for sec in $(seq 1 30); do
    if ! kill -0 "$QPID" 2>/dev/null; then
        echo "QEMU shut down cleanly!"
        break
    fi
    sleep 1
done
if kill -0 "$QPID" 2>/dev/null; then
    echo "WARN: QEMU still running after timeout, sending quit"
    printf 'quit\n' | socat - UNIX-CONNECT:"$MON" >/dev/null 2>&1 || true
    sleep 2
fi
wait "$QPID" 2>/dev/null || true
QPID=""

echo "=== [5/5] Inspecting Guest Log, Debugcon, Trace & Screendump ==="
sudo qemu-nbd -c "$NBD" "$SCRATCH"
sleep 0.5
sudo mount -t vfat -o ro "${NBD}p1" "$MNT"
echo "--- C:\\VIOGPU.LOG ---"
if [ -f "$MNT/VIOGPU.LOG" ]; then
    cat "$MNT/VIOGPU.LOG"
else
    echo "(MISSING C:\\VIOGPU.LOG!)"
fi
sudo umount "$MNT"
sudo fsck.vfat -n "${NBD}p1" | tail -n 5 || true
sudo qemu-nbd -d "$NBD"

echo "--- Port 0xE9 debugcon ([viogpu9] lines) ---"
grep -a 'viogpu9' "$DBG" || echo "(no viogpu9 lines in debugcon!)"

echo "--- QEMU virtio_gpu trace summary ---"
wc -l "$TRC" || true
head -n 30 "$TRC" || true

if [ -f "$PPM" ]; then
    python3 - "$PPM" "$PNG" <<'PY'
import sys
# Convert P6 PPM to PNG via PIL or pure python zlib
ppm, png = sys.argv[1], sys.argv[2]
try:
    from PIL import Image
    im = Image.open(ppm)
    im.save(png)
    print(f"Converted {ppm} -> {png} ({im.size})")
except ImportError:
    import zlib, struct
    f = open(ppm, "rb")
    magic = f.readline().strip()
    assert magic == b"P6", magic
    line = f.readline()
    while line.startswith(b"#"): line = f.readline()
    w, h = map(int, line.split())
    maxv = int(f.readline().strip())
    raw = f.read(w * h * 3)
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    rows = b"".join(b"\x00" + raw[y*w*3:(y+1)*w*3] for y in range(h))
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    out = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(rows, 6)) + chunk(b"IEND", b"")
    open(png, "wb").write(out)
    print(f"Converted {ppm} -> {png} ({w}x{h})")
PY
else
    echo "(NO SCREENDUMP CAPTURED!)"
fi
