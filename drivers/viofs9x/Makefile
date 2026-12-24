# Makefile for viofs9x (Native Windows 98 SE Pure VirtIO-9P IFSMgr FSD VxD)
WATCOM   ?= $(abspath $(CURDIR)/../../toolchain/watcom)
WBIN     := $(WATCOM)/binl64
WCC386   := $(WBIN)/wcc386
WASM     := $(WBIN)/wasm
WLINK    := $(WBIN)/wlink
WDUMP    := $(WBIN)/wdump

export WATCOM

WCC386_FLAGS := -3s -ecc -s -zl -zld -os -wx -zq -bt=nt -mf -zp1 -I../viogpu9x

.PHONY: all clean inspect

all: viofs9.vxd

vxdentry.obj: vxdentry.asm
	$(WASM) -3r -mf -zq -fo=$@ $<

viofs9.obj: viofs9.c ifs9x.h virtio_9p.h ../viogpu9x/virtio_modern.h ../viogpu9x/vmm9x.h
	$(WCC386) $(WCC386_FLAGS) -fo=$@ viofs9.c

viofs9.vxd: vxdentry.obj viofs9.obj viofs9.lnk fix_vxd.py
	$(WLINK) @viofs9.lnk
	python3 fix_vxd.py $@

inspect: viofs9.vxd
	$(WDUMP) -q -e viofs9.vxd

clean:
	rm -f *.obj *.vxd *.map *.err
