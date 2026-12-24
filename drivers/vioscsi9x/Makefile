CC      := i686-w64-mingw32-gcc
LD      := i686-w64-mingw32-ld
OBJCOPY := i686-w64-mingw32-objcopy
OBJDUMP := i686-w64-mingw32-objdump
DLLTOOL := i686-w64-mingw32-dlltool

TARGET  := vioscsi9.mpd
DEBUG   := vioscsi9.debug

CFLAGS  := -O2 -g -Wall -Wextra -Werror \
           -march=i586 -m32 \
           -ffreestanding -fno-builtin -fno-stack-protector -mno-stack-arg-probe \
           -fno-asynchronous-unwind-tables -fno-ident \
           -I/usr/i686-w64-mingw32/include/ddk

# Link as a relocatable NT native PE image importing strictly from SCSIPORT.SYS.
# Using --shared emits a complete .reloc table; fix_pe.py then clears IMAGE_FILE_DLL,
# marks kernel sections IMAGE_SCN_MEM_NOT_PAGED, verifies SCSIPORT.SYS-only imports,
# and updates the PE checksum.
LDFLAGS := -nostdlib -shared \
           -Wl,--subsystem,native:1.0 \
           -Wl,--entry,_DriverEntry@8 \
           -Wl,--image-base,0x10000 \
           -Wl,--file-alignment,0x200 \
           -Wl,--section-alignment,0x1000 \
           -Wl,--major-os-version,4 \
           -Wl,--minor-os-version,0 \
           -Wl,--kill-at

all: $(TARGET) viostress.exe

viostress.exe: viostress.c
	$(CC) -O2 -Wall -Wextra -Werror -march=i586 -m32 \
	  -fno-builtin -fno-stack-protector -mno-stack-arg-probe -fno-asynchronous-unwind-tables \
	  -nostdlib -mconsole -Wl,--entry,_stress_entry@0 \
	  -Wl,--major-os-version,4 -Wl,--minor-os-version,0 \
	  -Wl,--major-subsystem-version,4 -Wl,--minor-subsystem-version,0 \
	  -o $@ $< -lkernel32

vioscsi9.o: vioscsi9.c virtio.h
	$(CC) $(CFLAGS) -c -o $@ $<

$(TARGET): vioscsi9.o fix_pe.py
	$(CC) $(LDFLAGS) -o $(DEBUG) vioscsi9.o -lscsiport
	$(OBJCOPY) --strip-debug --strip-unneeded $(DEBUG) $(TARGET)
	python3 fix_pe.py $(TARGET)
	$(OBJDUMP) -p $(TARGET) | grep -A 25 "The Import Tables"

deploy: $(TARGET) vioscsi9.inf viostress.exe
	mkdir -p ../../deploy/vioscsi9
	cp $(TARGET) vioscsi9.inf viostress.exe ../../deploy/vioscsi9/
	../../scripts/pack-deploy.sh

clean:
	rm -f vioscsi9.o $(TARGET) $(DEBUG) viostress.exe

.PHONY: all deploy clean
