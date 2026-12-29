MINGW_CC ?= i686-w64-mingw32-gcc
CFLAGS  := -O2 -Wall -Wextra -ffreestanding -fno-builtin \
           -fno-tree-loop-distribute-patterns -fno-stack-protector \
           -mno-stack-arg-probe -march=i586 -mno-sse -mno-sse2 -mno-avx
LDFLAGS := -nostdlib -shared -Wl,--entry,_DllMain@12 \
           -Wl,--kill-at \
           -Wl,--major-os-version,4 -Wl,--minor-os-version,0 \
           -Wl,--major-subsystem-version,4 -Wl,--minor-subsystem-version,0

TARGETS := th20_k32.dll th20u3.dll th20g.dll th20w.dll XINPUT1_4.dll gdiplus.dll

.PHONY: all clean

all: $(TARGETS)

th20_k32.dll: th20_k32.c th20_k32.def
	$(MINGW_CC) $(CFLAGS) $(LDFLAGS) -Wl,--image-base,0x68800000 $^ -lkernel32 -o $@

th20u3.dll: th20u3.c th20u3.def
	$(MINGW_CC) $(CFLAGS) $(LDFLAGS) -Wl,--image-base,0x68840000 $^ -luser32 -lkernel32 -o $@

th20g.dll: th20g.c th20g.def
	$(MINGW_CC) $(CFLAGS) $(LDFLAGS) -Wl,--image-base,0x68860000 $^ -lgdi32 -lkernel32 -o $@

th20w.dll: th20w.c th20w.def
	$(MINGW_CC) $(CFLAGS) $(LDFLAGS) -Wl,--image-base,0x68880000 $^ -lwinmm -lkernel32 -o $@

XINPUT1_4.dll: xinput1_4.c xinput1_4.def
	$(MINGW_CC) $(CFLAGS) $(LDFLAGS) -Wl,--image-base,0x688a0000 $^ -lkernel32 -o $@

gdiplus.dll: gdiplus_stub.c gdiplus.def
	$(MINGW_CC) $(CFLAGS) $(LDFLAGS) -Wl,--image-base,0x688c0000 $^ -lkernel32 -o $@

clean:
	rm -f $(TARGETS)
