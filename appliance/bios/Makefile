CC       := gcc
CFLAGS   := -O2 -std=c11 -Wall -Wextra -Werror
SANFLAGS := -O1 -g -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer

CORE_SRCS := bios_config.c bios_sysinfo.c bios_backup.c bios_logs.c bios_ui.c bios_vga.c bios_io.c
HEADERS   := bios_schema.h bios_sysinfo.h bios_backup.h bios_logs.h bios_ui.h bios_vga.h bios_io.h bios_assets.h

.PHONY: all test clean

all: cirno-bios

cirno-bios: cirno_bios_main.c $(CORE_SRCS) $(HEADERS)
	$(CC) $(CFLAGS) -o $@ cirno_bios_main.c $(CORE_SRCS)

test_bios: tests/test_bios.c $(CORE_SRCS) $(HEADERS)
	$(CC) $(SANFLAGS) -I. -o $@ tests/test_bios.c $(CORE_SRCS)

test: test_bios cirno-bios
	./test_bios
	./tests/test_session_args.sh
	./tests/test_backup_qemu_img.sh

clean:
	rm -f cirno-bios test_bios
