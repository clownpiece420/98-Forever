#!/usr/bin/env bash
# End-to-end VirtIO-Net v0.2.0 throughput, multi-thread bidirectional integrity & clean-shutdown stress suite.
# Runs on a disposable scratch overlay (100% pure VirtIO: VirtIO-SCSI C: + VirtIO-Net addr=0x5, ZERO IDE, ZERO pcnet!).
set -euo pipefail

LAB="${LAB:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
DRV_DIR="$LAB/drivers/vionet9x"
BASE="$LAB/images/tier1-golden-vioscsi-v021.qcow2.bak"
OS_OV=/tmp/vn-stress-os.qcow2
DBG=/tmp/vn-stress-dbg.log
SER=/tmp/vn-stress-ser.log
TRC=/tmp/vn-stress-trc.log
MON=/tmp/vn-stress-mon.sock
SRV_LOG=/tmp/vn-stress-srv.log

make -C "$DRV_DIR" all >/dev/null
rm -f "$OS_OV" "$DBG" "$SER" "$TRC" "$MON" "$SRV_LOG"

qemu-img create -f qcow2 -b "$BASE" -F qcow2 "$OS_OV" >/dev/null
mkdir -p /tmp/vs-mnt
sudo umount /tmp/vs-mnt 2>/dev/null || true
sudo qemu-nbd --disconnect /dev/nbd2 2>/dev/null || true
sleep 0.3
sudo qemu-nbd --connect=/dev/nbd2 "$OS_OV"
sleep 0.5; sudo partprobe /dev/nbd2 2>/dev/null || true; sleep 0.4
sudo mount -t vfat -o rw,uid=$(id -u),gid=$(id -g),shortname=mixed /dev/nbd2p1 /tmp/vs-mnt

# Stage vionet9.inf in C:\WINDOWS\INF\, vionet9.sys in C:\WIN98\ (auto-copy!), and vionetbench.exe
cp "$DRV_DIR/vionet9.inf" /tmp/vs-mnt/WINDOWS/INF/VIONET9.INF
cp "$DRV_DIR/vionet9.sys" /tmp/vs-mnt/WIN98/VIONET9.SYS
cp "$DRV_DIR/vionetbench.exe" /tmp/vs-mnt/NETBENCH.EXE
printf '/SHUTDOWN\r\n' > /tmp/vs-mnt/NETBENCH.CFG
sync
sudo umount /tmp/vs-mnt
sudo qemu-nbd --disconnect /dev/nbd2 >/dev/null
sleep 0.3

# Start localhost TCP benchmark server (guest connects to 10.0.2.2:19898)
python3 "$DRV_DIR/host-netserver.py" 19898 > "$SRV_LOG" 2>&1 &
SRV_PID=$!

cleanup() {
  kill "$SRV_PID" 2>/dev/null || true
  if [[ -n "${QPID:-}" ]] && kill -0 "$QPID" 2>/dev/null; then
    printf 'quit\n' | socat -t 1 - "UNIX-CONNECT:$MON" >/dev/null 2>&1 || true
    sleep 0.5
    kill "$QPID" 2>/dev/null || true
    wait "$QPID" 2>/dev/null || true
  fi
}
trap cleanup EXIT

# Boot #1: Let Win98 PnP auto-install vionet9.sys cleanly, then shut down cleanly
sg kvm -c "qemu-system-i386 -enable-kvm -machine pc,acpi=on,vmport=on -m 512 -cpu host \
  -rtc base=localtime -boot menu=on -vga std -display none \
  -device virtio-scsi-pci,id=vscsi0,addr=0x4,disable-legacy=off,disable-modern=on \
  -drive file=$OS_OV,if=none,id=osdisk0,format=qcow2 \
  -device scsi-hd,bus=vscsi0.0,scsi-id=0,drive=osdisk0,bootindex=1 \
  -netdev user,id=vnet0 \
  -device virtio-net-pci,netdev=vnet0,addr=0x5,mac=52:54:00:98:12:34,disable-legacy=off,disable-modern=on \
  -chardev file,id=dbg,path=$DBG -device isa-debugcon,iobase=0xe9,chardev=dbg \
  -monitor unix:$MON,server,nowait" 2>/dev/null &
QPID=$!

for i in $(seq 1 40); do
  if grep -q "MiniportInitialize SUCCESS" "$DBG" 2>/dev/null; then
    echo "[ok] Boot #1: vionet9.sys installed & initialized live at ${i}s! Waiting 8s for DHCP + Restart prompt..."
    sleep 8
    break
  fi
  sleep 1
done
# Accept "Restart now?" dialog if shown (Wait: let's just let Boot #1 reboot cleanly or quit after flush)
printf 'sendkey ret\n' | socat -t 1 - "UNIX-CONNECT:$MON" >/dev/null 2>&1 || true
for i in $(seq 1 20); do
  if grep -q "MiniportHalt" "$DBG" 2>/dev/null; then
    echo "[ok] Boot #1 cleanly halted vionet9 & rebooting!"
    sleep 2
    break
  fi
  sleep 1
done
printf 'quit\n' | socat -t 1 - "UNIX-CONNECT:$MON" >/dev/null 2>&1 || true
wait "$QPID" 2>/dev/null || true
unset QPID

# Wire WIN.INI run=C:\NETBENCH.EXE on the freshly-installed overlay so Boot #2 runs full TCP benchmark!
sudo qemu-nbd --connect=/dev/nbd2 "$OS_OV"
sleep 0.5; sudo partprobe /dev/nbd2 2>/dev/null || true; sleep 0.4
sudo fsck.vfat -a /dev/nbd2p1 >/dev/null 2>&1 || true
sudo mount -t vfat -o rw,uid=$(id -u),gid=$(id -g),shortname=mixed /dev/nbd2p1 /tmp/vs-mnt
python3 -c '
p = "/tmp/vs-mnt/WINDOWS/WIN.INI"
d = open(p, "r", encoding="latin-1").read()
out = ["run=C:\\NETBENCH.EXE\r\n" if l.lower().startswith("run=") else l for l in d.splitlines(True)]
open(p, "w", encoding="latin-1").write("".join(out))
'
sync
sudo umount /tmp/vs-mnt
sudo qemu-nbd --disconnect /dev/nbd2 >/dev/null
sleep 0.3

# Boot #2: Full TCP TX/RX/Echo/RPC stress test + clean shutdown!
: > "$DBG"; : > "$SER"; : > "$TRC"; rm -f "$MON"
sg kvm -c "qemu-system-i386 -enable-kvm -machine pc,acpi=on,vmport=on -m 512 -cpu host \
  -rtc base=localtime -boot menu=on -vga std -display none \
  -device virtio-scsi-pci,id=vscsi0,addr=0x4,disable-legacy=off,disable-modern=on \
  -drive file=$OS_OV,if=none,id=osdisk0,format=qcow2 \
  -device scsi-hd,bus=vscsi0.0,scsi-id=0,drive=osdisk0,bootindex=1 \
  -netdev user,id=vnet0 \
  -device virtio-net-pci,netdev=vnet0,addr=0x5,mac=52:54:00:98:12:34,disable-legacy=off,disable-modern=on \
  -chardev file,id=dbg,path=$DBG -device isa-debugcon,iobase=0xe9,chardev=dbg \
  -serial file:$SER \
  -trace 'virtio*' -D $TRC \
  -monitor unix:$MON,server,nowait" 2>/dev/null &
QPID=$!

PASSED=0
for i in $(seq 1 180); do
  if ! kill -0 "$QPID" 2>/dev/null; then
    echo "[ok] QEMU exited cleanly at ${i}s!"
    break
  fi
  if grep -q "VIONETBENCH RESULT: FAILED" "$SER" 2>/dev/null; then
    echo "[FAIL] vionetbench reported failure at ${i}s!"
    break
  fi
  if grep -q "VIONETBENCH RESULT: ALL PASS" "$SER" 2>/dev/null; then
    if [[ "$PASSED" == "0" ]]; then
      echo "[WIN!!] VIONETBENCH ALL PASS at ${i}s! Waiting up to 12s for clean shutdown..."
      PASSED=1
    fi
    if grep -q "MiniportShutdown" "$DBG" 2>/dev/null && grep -q "Restored SeaBIOS" "$DBG" 2>/dev/null; then
      sleep 2
      break
    fi
  fi
  sleep 1
done

if kill -0 "$QPID" 2>/dev/null; then
  echo "=== MONITOR INFO IRQ ==="
  printf 'info irq\n' | socat -t 1 - "UNIX-CONNECT:$MON" 2>/dev/null | grep -v " 0$" | grep -E 'IRQ|^[[:space:]]*[0-9]+:' || true
  printf 'quit\n' | socat -t 1 - "UNIX-CONNECT:$MON" >/dev/null 2>&1 || true
  wait "$QPID" 2>/dev/null || true
fi
unset QPID

echo "=== COM1 VIONETBENCH OUTPUT ==="
cat "$SER" || true
echo "=== RING-0 PORT 0xE9 LOG (vionet9 + key shutdown) ==="
grep -E 'vionet9|Restored SeaBIOS|HwAdapterState|qemouse' "$DBG" || true
echo "=== HOST SERVER LOG ==="
cat "$SRV_LOG" || true
echo "=== VIRTIO TRACE SUMMARY ==="
TERR=$(grep -iE 'error|invalid|fail|bad_' "$TRC" | grep -cv 'tag=0x' || true)
echo "Total VirtIO trace lines: $(wc -l < "$TRC") | Real errors: ${TERR}"

sudo qemu-nbd --connect=/dev/nbd2 "$OS_OV"
sleep 0.4; sudo partprobe /dev/nbd2 2>/dev/null || true; sleep 0.4
echo "=== fsck.vfat C: ==="
sudo fsck.vfat -n /dev/nbd2p1 || true
sudo qemu-nbd --disconnect /dev/nbd2 >/dev/null
sleep 0.3

rm -f "$OS_OV" "$DBG" "$SER" "$TRC" "$MON" "$SRV_LOG"
[[ "$PASSED" == "1" && "$TERR" == "0" ]]
