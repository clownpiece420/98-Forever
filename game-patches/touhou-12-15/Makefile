MINGW_CC ?= i686-w64-mingw32-gcc
CFLAGS  := -O2 -Wall -Wextra -ffreestanding -fno-builtin \
           -fno-tree-loop-distribute-patterns -fno-stack-protector \
           -mno-stack-arg-probe -march=i586 -mno-sse -mno-sse2 -mno-avx
LDFLAGS := -nostdlib -shared -Wl,--entry,_DllMain@12 \
           -Wl,--kill-at \
           -Wl,--major-os-version,4 -Wl,--minor-os-version,0 \
           -Wl,--major-subsystem-version,4 -Wl,--minor-subsystem-version,0

.PHONY: all clean

all: th98_k32.dll

th98_k32.dll: th98_k32.c th98_k32.def
	$(MINGW_CC) $(CFLAGS) $(LDFLAGS) -Wl,--image-base,0x68800000 $^ -lkernel32 -o $@

clean:
	rm -f th98_k32.dll
