# Makefile for viosnd9x (Native Windows 98 SE Pure VirtIO-Sound 1.0 Driver Suite)
WATCOM   ?= $(abspath $(CURDIR)/../../toolchain/watcom)
WBIN     := $(WATCOM)/binl64
WCC      := $(WBIN)/wcc
WCC386   := $(WBIN)/wcc386
WASM     := $(WBIN)/wasm
WLINK    := $(WBIN)/wlink
WDUMP    := $(WBIN)/wdump

export WATCOM

WCC386_FLAGS := -3s -ecc -s -zl -zld -os -wx -zq -bt=nt -mf -zp1 -I../viogpu9x
WCC16_FLAGS  := -3 -bd -ms -zu -s -zl -zld -os -wx -zq -bt=windows -zp1

.PHONY: all clean inspect

all: viosnd9.vxd viosnd9.drv

vxdentry.obj: vxdentry.asm
	$(WASM) -3r -mf -zq -fo=$@ $<

viosnd9.obj: viosnd9.c virtio_snd.h viosnd_shm.h ../viogpu9x/virtio_modern.h ../viogpu9x/vmm9x.h
	$(WCC386) $(WCC386_FLAGS) -fo=$@ viosnd9.c

viosnd9.vxd: vxdentry.obj viosnd9.obj viosnd9.lnk fix_vxd.py
	$(WLINK) @viosnd9.lnk
	python3 fix_vxd.py $@

drv_thunks.obj: drv_thunks.asm
	$(WASM) -ms -zq -fo=$@ $<

viosnd9_drv.obj: viosnd9_drv.c virtio_snd.h viosnd_shm.h
	$(WCC) $(WCC16_FLAGS) -fo=$@ viosnd9_drv.c

viosnd9.drv: drv_thunks.obj viosnd9_drv.obj viosnd9_drv.lnk
	$(WLINK) @viosnd9_drv.lnk
	python3 -c 'import struct; d=bytearray(open("$@","rb").read()); ne=struct.unpack_from("<I",d,0x3C)[0]; struct.pack_into("<H",d,ne+0x0C,0x8201); struct.pack_into("<H",d,ne+0x3E,0x0400); open("$@","wb").write(d)'

inspect: viosnd9.vxd viosnd9.drv
	$(WDUMP) -q -e viosnd9.vxd
	$(WDUMP) -q -e viosnd9.drv

clean:
	rm -f *.obj *.vxd *.drv *.map *.err
