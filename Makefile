# Top-level Makefile for Windows 98 SE Pure-VirtIO Drivers & Debian 13 Micro-Host Appliance
WATCOM ?= $(abspath $(CURDIR)/toolchain/watcom)
export WATCOM

.PHONY: all guest-drivers guest-mingw guest-watcom host-daemons game-patches deploy-iso deb installer-iso live-iso check clean help

help:
	@echo "Win98SE Pure-VirtIO & Debian 13 Micro-Host Build Targets:"
	@echo "  make guest-drivers  - Build ALL Windows 98 SE guest drivers & agents (MinGW + Open Watcom)"
	@echo "  make guest-mingw    - Build MinGW-only Win98 drivers/agents (vioscsi9, vionet9, portal98, d3d/tools)"
	@echo "  make guest-watcom   - Build Open Watcom Win98 VxD/16-bit DRV drivers (viogpu9, viosnd9, viofs9, vmmous9)"
	@echo "  make host-daemons   - Build Debian 13 Linux host binaries (win98-compositor, portal-hostd, win98-fuse, cirno-bios, NV550 layers)"
	@echo "  make game-patches   - Build optional clean-room Win98 SE game compatibility shims (game-patches/)"
	@echo "  make deploy-iso     - Build guest drivers & pack open-source images/deploy.iso"
	@echo "  make deb            - Build Debian 13 ABI-matched appliance/out/win98-virtio-appliance_*.deb (requires sudo)"
	@echo "  make installer-iso  - Build primary Debian 13 d-i bare-metal Installer ISO (win98-debian-installer.iso)"
	@echo "  make live-iso       - Build zero-touch Portable/Hardware-Test Live USB ISO (win98-debian-live.iso, requires sudo)"
	@echo "  make check          - Run syntax checks (bash -n, sh -n, py_compile) and release hygiene checks"
	@echo "  make clean          - Remove all compiled build artifacts across drivers/"

all: guest-drivers host-daemons

guest-mingw:
	$(MAKE) -C drivers/vioscsi9x all
	$(MAKE) -C drivers/vionet9x all
	$(MAKE) -C drivers/portal98 guest

guest-watcom:
	@if [ ! -x "$(WATCOM)/binl64/wcc386" ]; then \
		echo "ERROR: Open Watcom not found at WATCOM=$(WATCOM). Run ./scripts/fetch-watcom.sh or pass WATCOM=/path/to/watcom" >&2; \
		exit 1; \
	fi
	$(MAKE) -C drivers/viogpu9x WATCOM="$(WATCOM)" all
	$(MAKE) -C drivers/viosnd9x WATCOM="$(WATCOM)" all
	$(MAKE) -C drivers/viofs9x  WATCOM="$(WATCOM)" all
	$(MAKE) -C drivers/vmmous9x WATCOM="$(WATCOM)" all

guest-drivers: guest-mingw guest-watcom

host-daemons:
	$(MAKE) -C drivers/portal98 host
	$(MAKE) -C appliance/bios cirno-bios

game-patches:
	$(MAKE) -C game-patches all

deploy-iso: guest-drivers
	./scripts/stage-deploy.sh
	./scripts/pack-deploy.sh

deb:
	sudo ./appliance/build-deb.sh --with-patcher9x

installer-iso:
	./appliance/build-installer-iso.sh

live-iso:
	sudo ./appliance/build-live-iso.sh

check:
	@echo "=== Shell Syntax Check (bash -n / sh -n) ==="
	@for f in appliance/*.sh appliance/bin/win98-session appliance/bin/win98-ctl appliance/bin/win98-prepare-disk appliance/lib/*.sh scripts/*.sh drivers/*/*.sh; do \
		[ -f "$$f" ] || continue; \
		bash -n "$$f" || exit 1; \
	done
	@sh -n appliance/bin/discord-portal
	@sh -n appliance/installer/10win98-appliance
	@echo "=== Python Syntax Check ==="
	@python3 -B -c 'import sys; [compile(open(f, encoding="utf-8").read(), f, "exec") for f in sys.argv[1:]]' scripts/*.py tools/*.py drivers/*/*.py appliance/bios/*.py game-patches/*/*.py
	@echo "=== CIRNO-9 BIOS Unit & Session Tests (ASan/UBSan) ==="
	@$(MAKE) -s -C appliance/bios test
	@echo "=== Public Hygiene Audit ==="
	@if grep -rnIE '10\.0\.0\.(139|246)|/home/[a-zA-Z0-9._-]+/win98-virtio-lab|win98_debug_ed25519' \
		--exclude='TODO*.txt' --exclude='Makefile' --exclude-dir='.git' --exclude-dir='deploy' \
		--exclude-dir='images' --exclude-dir='out' --exclude-dir='ssh' --exclude-dir='qemouse' \
		appliance drivers scripts tools game-patches smoke-test docs README.md BUILDING.md ARCHITECTURE.md NOTICE.md SECURITY.md 2>/dev/null; then \
		echo "ERROR: Found personal IP/path/key reference in public tree!" >&2; \
		exit 1; \
	fi
	@echo "ALL CHECKS PASSED!"

clean:
	$(MAKE) -C drivers/vioscsi9x clean
	$(MAKE) -C drivers/vionet9x  clean
	$(MAKE) -C drivers/viogpu9x  clean
	$(MAKE) -C drivers/viosnd9x  clean
	$(MAKE) -C drivers/viofs9x   clean
	$(MAKE) -C drivers/vmmous9x  clean
	$(MAKE) -C drivers/portal98  clean
	$(MAKE) -C appliance/bios    clean
	$(MAKE) -C game-patches      clean
	rm -f smoke-test/smoke.img
	rm -rf scripts/__pycache__ tools/__pycache__ drivers/*/__pycache__
