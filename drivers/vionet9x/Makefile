CC      := i686-w64-mingw32-gcc
OBJCOPY := i686-w64-mingw32-objcopy
OBJDUMP := i686-w64-mingw32-objdump

TARGET  := vionet9.sys
DEBUG   := vionet9.debug

CFLAGS  := -O2 -g -Wall -Wextra -Werror \
           -march=i586 -m32 \
           -ffreestanding -fno-builtin -fno-stack-protector -mno-stack-arg-probe \
           -fno-asynchronous-unwind-tables -fno-ident

LDFLAGS := -nostdlib -shared \
           -Wl,--subsystem,native:4.0 \
           -Wl,--entry,_DriverEntry@8 \
           -Wl,--image-base,0x10000 \
           -Wl,--file-alignment,0x200 \
           -Wl,--section-alignment,0x1000 \
           -Wl,--major-os-version,4 \
           -Wl,--minor-os-version,0 \
           -Wl,--kill-at

all: $(TARGET) vionetbench.exe

vionetbench.exe: vionetbench.c
	$(CC) -O2 -Wall -Wextra -Werror -march=i586 -m32 \
	  -fno-builtin -fno-stack-protector -mno-stack-arg-probe -fno-asynchronous-unwind-tables \
	  -nostdlib -mconsole -Wl,--entry,_netbench_entry@0 \
	  -Wl,--major-os-version,4 -Wl,--minor-os-version,0 \
	  -Wl,--major-subsystem-version,4 -Wl,--minor-subsystem-version,0 \
	  -o $@ $< -lwsock32 -lkernel32

vionet9.o: vionet9.c ndis9x.h ../vioscsi9x/virtio.h
	$(CC) $(CFLAGS) -c -o $@ $<

$(TARGET): vionet9.o fix_pe_ndis.py
	$(CC) $(LDFLAGS) -o $(DEBUG) vionet9.o -lndis
	$(OBJCOPY) --strip-debug --strip-unneeded $(DEBUG) $(TARGET)
	python3 fix_pe_ndis.py $(TARGET)
	$(OBJDUMP) -p $(TARGET) | grep -A 35 "The Import Tables"

deploy: $(TARGET) vionet9.inf vionetbench.exe
	mkdir -p ../../deploy/vionet9
	cp $(TARGET) vionet9.inf vionetbench.exe ../../deploy/vionet9/
	../../scripts/pack-deploy.sh

clean:
	rm -f vionet9.o $(TARGET) $(DEBUG) vionetbench.exe

.PHONY: all deploy clean
