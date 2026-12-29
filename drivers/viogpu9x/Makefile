# Makefile for viogpu9x (Windows 98 SE VirtIO-GPU 2D & VirGL 3D Driver Suite)
WATCOM   ?= $(abspath $(CURDIR)/../../toolchain/watcom)
WBIN     := $(WATCOM)/binl64
WCC      := $(WBIN)/wcc
WCC386   := $(WBIN)/wcc386
WASM     := $(WBIN)/wasm
WLINK    := $(WBIN)/wlink
WRC      := $(WBIN)/wrc
WDUMP    := $(WBIN)/wdump
MINGW    := i686-w64-mingw32-gcc

export WATCOM

WCC386_FLAGS := -3s -ecc -s -zl -zld -zc -os -wx -zq -bt=nt -mf -zp1
WCC16_FLAGS  := -3 -bd -ms -zu -s -zl -zld -os -wx -zq -bt=windows -zp1

.PHONY: all clean inspect

all: viogpu9.vxd viogpu9.drv viogpudd.dll glide2x.dll glide3x.dll viogpugl.dll hostgpu.exe ddtest.exe shakedwn.exe shaked3d.exe shakedb.exe shakec.exe shaked8.exe viogputest.exe virgltest.exe

vxdentry.obj: vxdentry.asm
	$(WASM) -3r -mf -zq -fo=$@ $<

viogpu9.obj: viogpu9.c virtio_modern.h virtio_gpu.h viogpu_ioctl.h vmm9x.h
	$(WCC386) $(WCC386_FLAGS) -fo=$@ viogpu9.c

viogpu9.vxd: vxdentry.obj viogpu9.obj viogpu9.lnk fix_vxd.py
	$(WLINK) @viogpu9.lnk
	python3 fix_vxd.py $@

drv_thunks.obj: drv_thunks.asm
	$(WASM) -ms -zq -fo=$@ $<

viogpu9_drv.obj: viogpu9_drv.c viogpu_ioctl.h viogpu_ddhal.h virtio_modern.h
	$(WCC) $(WCC16_FLAGS) -fo=$@ viogpu9_drv.c

viogpu9_drv.res: viogpu9_drv.rc
	$(WRC) -q -r -bt=windows -fo=$@ $<

viogpu9.drv: drv_thunks.obj viogpu9_drv.obj viogpu9_drv.res viogpu9_drv.lnk fix_drv.py
	$(WLINK) @viogpu9_drv.lnk
	$(WRC) -q -bt=windows viogpu9_drv.res $@
	python3 fix_drv.py $@

VIOGPUDD_CFLAGS := -O2 -msse2 -mfpmath=sse -mpreferred-stack-boundary=2 -mtune=skylake $(EXTRA_CFLAGS) -Wall -Wextra -Wstack-usage=2000 -fno-builtin
VIOGPUDD_HDRS   := viogpu_ioctl.h viogpu_ddhal.h viogpu_d3d.h viogpu_d3d8_ddi.h viogpu_d3d9_ddi.h viogpu_d3d_int.h viogpu_dx9.h viogpu_vs8.h viogpu_ps8.h viogpu_vs9.h viogpu_ps9.h virtio_modern.h virgl_gl.h
VIOGPUDD_OBJS   := viogpudd.o viogpud3d.o viogpu_vs8.o viogpu_ps8.o viogpu_vs9.o viogpu_ps9.o viogpu_dx9.o

viogpudd.o: viogpudd.c viogpu_ioctl.h viogpu_ddhal.h viogpu_d3d.h viogpu_d3d8_ddi.h viogpu_d3d9_ddi.h virtio_modern.h
	$(MINGW) $(VIOGPUDD_CFLAGS) -c -o $@ $<

viogpud3d.o: viogpud3d.c $(VIOGPUDD_HDRS)
	$(MINGW) $(VIOGPUDD_CFLAGS) -c -o $@ $<

viogpu_vs8.o: viogpu_vs8.c viogpu_vs8.h viogpu_d3d8_ddi.h virgl_gl.h
	$(MINGW) $(VIOGPUDD_CFLAGS) -c -o $@ $<

viogpu_ps8.o: viogpu_ps8.c viogpu_ps8.h viogpu_d3d8_ddi.h virgl_gl.h
	$(MINGW) $(VIOGPUDD_CFLAGS) -c -o $@ $<

viogpu_vs9.o: viogpu_vs9.c viogpu_vs9.h
	$(MINGW) $(VIOGPUDD_CFLAGS) -c -o $@ $<

viogpu_ps9.o: viogpu_ps9.c viogpu_ps9.h
	$(MINGW) $(VIOGPUDD_CFLAGS) -c -o $@ $<

viogpu_dx9.o: viogpu_dx9.c $(VIOGPUDD_HDRS)
	$(MINGW) $(VIOGPUDD_CFLAGS) -c -o $@ $<

viogpudd.dll: $(VIOGPUDD_OBJS) viogpudd.def
	$(MINGW) -shared -nostdlib -e _DllMain@12 -Wl,--kill-at,--disable-dynamicbase,--disable-nxcompat,--subsystem,windows,--image-base,0xB0100000 -o $@ $(VIOGPUDD_OBJS) viogpudd.def -lkernel32 -lgcc
	python3 -c 'import struct; d=bytearray(open("$@","rb").read()); pe=struct.unpack_from("<I",d,0x3C)[0]; nsec=struct.unpack_from("<H",d,pe+6)[0]; optsz=struct.unpack_from("<H",d,pe+20)[0]; ib=struct.unpack_from("<I",d,pe+52)[0]; assert ib>=0x80000000; sec=pe+24+optsz; [struct.pack_into("<I",d,sec+i*40+36, struct.unpack_from("<I",d,sec+i*40+36)[0]|0x10000000) for i in range(nsec)]; open("$@","wb").write(d); print(f"viogpudd.dll: ImageBase=0x{ib:08X} patched {nsec} sections IMAGE_SCN_MEM_SHARED")'

GLIDE_CFLAGS := -O2 -msse2 -mfpmath=sse -mpreferred-stack-boundary=2 -fno-builtin -fno-stack-protector -mno-stack-arg-probe -Wall -Wextra -Wstack-usage=2000
GLIDE_HDRS   := viogpu_glide_core.h viogpu_ioctl.h virtio_gpu.h virtio_modern.h virgl_gl.h
GLIDE_CORE_OBJS := viogpu_glide_virgl.o viogpu_glide_core.o

viogpu_glide_virgl.o: viogpu_glide_virgl.c $(GLIDE_HDRS)
	$(MINGW) $(GLIDE_CFLAGS) -c -o $@ $<

viogpu_glide_core.o: viogpu_glide_core.c $(GLIDE_HDRS)
	$(MINGW) $(GLIDE_CFLAGS) -c -o $@ $<

glide2x.o: glide2x.c $(GLIDE_HDRS)
	$(MINGW) $(GLIDE_CFLAGS) -c -o $@ $<

glide3x.o: glide3x.c $(GLIDE_HDRS)
	$(MINGW) $(GLIDE_CFLAGS) -c -o $@ $<

glide2x.dll: $(GLIDE_CORE_OBJS) glide2x.o glide2x.def
	$(MINGW) -shared -nostdlib -e _DllMain@12 -Wl,--disable-dynamicbase,--disable-nxcompat,--major-os-version,4,--minor-os-version,0,--major-subsystem-version,4,--minor-subsystem-version,0,--subsystem,windows,--image-base,0x68900000 -o $@ $(GLIDE_CORE_OBJS) glide2x.o glide2x.def -lkernel32 -luser32 -lgdi32 -lgcc

glide3x.dll: $(GLIDE_CORE_OBJS) glide3x.o glide3x.def
	$(MINGW) -shared -nostdlib -e _DllMain@12 -Wl,--disable-dynamicbase,--disable-nxcompat,--major-os-version,4,--minor-os-version,0,--major-subsystem-version,4,--minor-subsystem-version,0,--subsystem,windows,--image-base,0x68980000 -o $@ $(GLIDE_CORE_OBJS) glide3x.o glide3x.def -lkernel32 -luser32 -lgdi32 -lgcc

OGL_CFLAGS := -O2 -msse2 -mfpmath=sse -mpreferred-stack-boundary=2 -fno-builtin -fno-stack-protector -mno-stack-arg-probe -Wall -Wextra -Wstack-usage=2000
OGL_HDRS   := viogpu_gl.h viogpu_ioctl.h virtio_gpu.h virtio_modern.h virgl_gl.h
OGL_OBJS   := viogpu_gl_icd.o viogpu_gl_virgl.o viogpu_gl_tex.o viogpu_gl_state.o

viogpu_gl_icd.o: viogpu_gl_icd.c $(OGL_HDRS)
	$(MINGW) $(OGL_CFLAGS) -c -o $@ $<

viogpu_gl_virgl.o: viogpu_gl_virgl.c $(OGL_HDRS)
	$(MINGW) $(OGL_CFLAGS) -c -o $@ $<

viogpu_gl_tex.o: viogpu_gl_tex.c $(OGL_HDRS)
	$(MINGW) $(OGL_CFLAGS) -c -o $@ $<

viogpu_gl_state.o: viogpu_gl_state.c $(OGL_HDRS)
	$(MINGW) $(OGL_CFLAGS) -c -o $@ $<

viogpugl.dll: $(OGL_OBJS) viogpugl.def
	$(MINGW) -shared -nostdlib -e _DllMain@12 -Wl,--disable-dynamicbase,--disable-nxcompat,--major-os-version,4,--minor-os-version,0,--major-subsystem-version,4,--minor-subsystem-version,0,--subsystem,windows,--image-base,0x68800000 -o $@ $(OGL_OBJS) viogpugl.def -lkernel32 -luser32 -lgdi32 -lgcc

hostgpu.exe: hostgpu.c
	$(MINGW) -Os -fno-builtin -Wall -Wextra -mwindows -nostdlib -e _WinMainCRTStartup@0 -o $@ hostgpu.c -lkernel32 -ladvapi32

ddtest.exe: ddtest.c
	$(MINGW) -Os -fno-builtin -Wall -Wextra -mwindows -nostdlib -e _WinMainCRTStartup@0 -o $@ ddtest.c -lkernel32 -luser32

shakedwn.exe: shakedown.c
	$(MINGW) -Os -fno-builtin -Wall -Wextra -mwindows -nostdlib -e _WinMainCRTStartup@0 -o $@ shakedown.c -lkernel32 -luser32 -lgdi32 -ladvapi32 -lgcc

shaked3d.exe: shaked3d.c
	$(MINGW) -Os -fno-builtin -Wall -Wextra -mwindows -nostdlib -e _WinMainCRTStartup@0 -o $@ shaked3d.c -lkernel32 -luser32 -lgdi32 -ladvapi32 -lgcc

shakedb.exe: shakedb.c
	$(MINGW) -Os -fno-builtin -Wall -Wextra -Wstack-usage=2000 -mwindows -nostdlib -e _WinMainCRTStartup@0 -o $@ shakedb.c -lkernel32 -luser32 -lgdi32 -lgcc

shakec.exe: shakec.c
	$(MINGW) -Os -fno-builtin -Wall -Wextra -Wstack-usage=2000 -mwindows -nostdlib -e _WinMainCRTStartup@0 -o $@ shakec.c -lkernel32 -luser32 -lgdi32 -lgcc

shaked8.exe: shaked8.c
	$(MINGW) -Os -fno-builtin -Wall -Wextra -Wstack-usage=2000 -mwindows -nostdlib -e _WinMainCRTStartup@0 -o $@ shaked8.c -lkernel32 -luser32 -lgdi32 -lgcc

viogputest.exe: viogputest.c viogpu_ioctl.h virtio_modern.h
	$(MINGW) -Os -fno-builtin -Wall -Wextra -mwindows -nostdlib -e _WinMainCRTStartup@0 -o $@ viogputest.c -lkernel32 -luser32 -lgdi32 -ladvapi32

virgltest.exe: virgltest.c virtio_gpu.h viogpu_ioctl.h virtio_modern.h
	$(MINGW) -Os -fno-builtin -Wall -Wextra -mwindows -nostdlib -e _WinMainCRTStartup@0 -o $@ virgltest.c -lkernel32 -luser32 -lgdi32

inspect: viogpu9.vxd viogpu9.drv
	$(WDUMP) -q -e viogpu9.vxd
	$(WDUMP) -q -e viogpu9.drv

clean:
	rm -f *.o *.obj *.vxd *.drv *.dll *.res *.map *.err *.exe
