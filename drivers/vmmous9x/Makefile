WATCOM ?= $(abspath $(CURDIR)/../../toolchain/watcom)
export WATCOM
WASM   = $(WATCOM)/binl64/wasm
WCC386 = $(WATCOM)/binl64/wcc386
WLINK  = $(WATCOM)/binl64/wlink
MINGW  = i686-w64-mingw32-gcc

all: vmmous9.vxd vmmous9d.exe

vmmous9_entry.obj: vmmous9_entry.asm
	$(WASM) -3r -mf -zq -fo=$@ $<

vmmous9.obj: vmmous9.c vmmous9_ioctl.h
	$(WCC386) -3s -ecc -s -zl -zld -os -wx -zq -bt=nt -mf -zp1 -fo=$@ $<

vmmous9.vxd: vmmous9_entry.obj vmmous9.obj vmmous9.lnk fix_vxd.py
	$(WLINK) @vmmous9.lnk
	python3 fix_vxd.py vmmous9.vxd

vmmous9d.exe: vmmous9d.c vmmous9_ioctl.h
	$(MINGW) -O2 -Wall -Wextra -s -nostdlib -fno-builtin -Wl,--subsystem,windows:4.0 -e _WinMainCRTStartup@0 vmmous9d.c -o vmmous9d.exe -luser32 -lkernel32

clean:
	rm -f *.obj *.map vmmous9.vxd vmmous9d.exe
