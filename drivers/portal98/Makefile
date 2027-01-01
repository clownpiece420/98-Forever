# Makefile for Win98SE <-> Linux Host App Portal (Stage 1, Stage 2 IVSHMEM, Stage 3 GPU DMA-BUF)
CC      := gcc
MINGW   := i686-w64-mingw32-gcc
WINDRES := i686-w64-mingw32-windres

.PHONY: all host guest clean compositor

all: portal-hostd libwin98_nv550_sync.so portal98.exe win98bridge.exe portal_open.exe tray98.exe 98media.cpl hostcmd.exe virtio98.exe

host: win98-compositor portal-hostd win98-fuse libwin98_nv550_sync.so libVkLayer_win98_nv550_sync.so

guest: portal98.exe win98bridge.exe portal_open.exe tray98.exe 98media.cpl hostcmd.exe virtio98.exe

libwin98_nv550_sync.so: nv550_sync_shim.c
	$(CC) -O2 -Wall -Wextra -shared -fPIC -o $@ nv550_sync_shim.c -ldl -lpthread

libVkLayer_win98_nv550_sync.so: vk_nv550_sync_layer.c
	$(CC) -O2 -Wall -Wextra -shared -fPIC -fvisibility=hidden -o $@ vk_nv550_sync_layer.c -lpthread

portal-hostd: portal_hostd.c xwm_clipboard.c xwm_clipboard.h portal_proto.h stage3_ipc.h viotime_host.h
	$(CC) -O2 -Wall -Wextra -o $@ portal_hostd.c xwm_clipboard.c -lX11 -lXext -lXtst -lXfixes -lpng -lz -ldl

portal98.exe: portal98.c portal_proto.h stage3_ipc.h
	$(MINGW) -Os -fno-builtin -Wall -Wextra -mwindows -nostdlib -e _WinMainCRTStartup@0 -o $@ portal98.c -lkernel32 -luser32 -lgdi32 -lcomdlg32 -lshell32 -lole32 -lws2_32

win98bridge.exe: win98bridge.c bridge_proto.h
	$(MINGW) -Os -fno-builtin -Wall -Wextra -mwindows -nostdlib -e _WinMainCRTStartup@0 -o $@ win98bridge.c -lkernel32 -luser32 -lshell32 -ladvapi32 -lws2_32

portal_open.exe: portal_open.c portal_proto.h
	$(MINGW) -Os -s -fno-builtin -Wall -Wextra -mwindows -nostdlib -e _WinMainCRTStartup@0 -o $@ portal_open.c -lkernel32 -lws2_32

tray98.exe: tray98.c tray_proto.h
	$(MINGW) -Os -fno-builtin -Wall -Wextra -mwindows -nostdlib -e _WinMainCRTStartup@0 -o $@ tray98.c -lkernel32 -luser32 -lgdi32 -lshell32 -ladvapi32 -lcomctl32 -lcomdlg32 -lmpr -lws2_32

media_cpl.res: media_cpl.rc media_cpl.ico
	$(WINDRES) -O coff -i media_cpl.rc -o $@

98media.cpl: media_cpl.c media_cpl.def media_cpl.res
	$(MINGW) -Os -s -fno-builtin -Wall -Wextra -shared -nostdlib -e _DllMain@12 -Wl,--enable-stdcall-fixup,--kill-at -o $@ media_cpl.c media_cpl.def media_cpl.res -lkernel32 -luser32

hostcmd.res: hostcmd.rc hostcmd.ico
	$(WINDRES) -O coff -i hostcmd.rc -o $@

hostcmd.exe: hostcmd.c filecmd_proto.h hostcmd.res
	$(MINGW) -Os -s -fno-builtin -Wall -Wextra -mwindows -nostdlib -e _WinMainCRTStartup@0 -o $@ hostcmd.c hostcmd.res -lkernel32 -luser32 -lgdi32 -lcomctl32 -lws2_32

virtio98.exe: virtio98.c
	$(MINGW) -Os -fno-builtin -Wall -Wextra -mwindows -nostdlib -e _WinMainCRTStartup@0 -o $@ virtio98.c -lkernel32 -luser32 -lgdi32 -ladvapi32 -lwinmm -lws2_32

win98-fuse: win98_fuse.c bridge_proto.h
	$(CC) -O2 -Wall -Wextra -o $@ win98_fuse.c $$(pkg-config --cflags --libs fuse3) -lpthread

compositor: win98-compositor

win98-compositor: win98_compositor.c wl_syncobj_merger.c wl_syncobj_merger.h wl_seat_cursor_cache.c wl_seat_cursor_cache.h stage3_ipc.h viotime_host.h
	WL_PROTO=$$(pkg-config --variable=pkgdatadir wayland-protocols) && \
	wayland-scanner server-header "$$WL_PROTO/stable/xdg-shell/xdg-shell.xml" xdg-shell-server-protocol.h && \
	wayland-scanner private-code  "$$WL_PROTO/stable/xdg-shell/xdg-shell.xml" xdg-shell-protocol.c && \
	wayland-scanner server-header "$$WL_PROTO/unstable/linux-dmabuf/linux-dmabuf-unstable-v1.xml" linux-dmabuf-unstable-v1-server-protocol.h && \
	wayland-scanner private-code  "$$WL_PROTO/unstable/linux-dmabuf/linux-dmabuf-unstable-v1.xml" linux-dmabuf-unstable-v1-protocol.c && \
	wayland-scanner server-header "$$WL_PROTO/staging/xwayland-shell/xwayland-shell-v1.xml" xwayland-shell-v1-server-protocol.h && \
	wayland-scanner private-code  "$$WL_PROTO/staging/xwayland-shell/xwayland-shell-v1.xml" xwayland-shell-v1-protocol.c && \
	wayland-scanner server-header "$$WL_PROTO/staging/linux-drm-syncobj/linux-drm-syncobj-v1.xml" linux-drm-syncobj-v1-server-protocol.h && \
	wayland-scanner private-code  "$$WL_PROTO/staging/linux-drm-syncobj/linux-drm-syncobj-v1.xml" linux-drm-syncobj-v1-protocol.c && \
	wayland-scanner server-header "$$WL_PROTO/stable/viewporter/viewporter.xml" viewporter-server-protocol.h && \
	wayland-scanner private-code  "$$WL_PROTO/stable/viewporter/viewporter.xml" viewporter-protocol.c && \
	wayland-scanner server-header "$$WL_PROTO/staging/tearing-control/tearing-control-v1.xml" tearing-control-v1-server-protocol.h && \
	wayland-scanner private-code  "$$WL_PROTO/staging/tearing-control/tearing-control-v1.xml" tearing-control-v1-protocol.c && \
	wayland-scanner server-header "$$WL_PROTO/unstable/xdg-output/xdg-output-unstable-v1.xml" xdg-output-unstable-v1-server-protocol.h && \
	wayland-scanner private-code  "$$WL_PROTO/unstable/xdg-output/xdg-output-unstable-v1.xml" xdg-output-unstable-v1-protocol.c && \
	wayland-scanner server-header "$$WL_PROTO/unstable/relative-pointer/relative-pointer-unstable-v1.xml" relative-pointer-unstable-v1-server-protocol.h && \
	wayland-scanner private-code  "$$WL_PROTO/unstable/relative-pointer/relative-pointer-unstable-v1.xml" relative-pointer-unstable-v1-protocol.c && \
	wayland-scanner server-header "$$WL_PROTO/unstable/pointer-constraints/pointer-constraints-unstable-v1.xml" pointer-constraints-unstable-v1-server-protocol.h && \
	wayland-scanner private-code  "$$WL_PROTO/unstable/pointer-constraints/pointer-constraints-unstable-v1.xml" pointer-constraints-unstable-v1-protocol.c && \
	$(CC) -O2 -Wall -Wextra -o $@ win98_compositor.c wl_syncobj_merger.c wl_seat_cursor_cache.c \
		xdg-shell-protocol.c linux-dmabuf-unstable-v1-protocol.c \
		xwayland-shell-v1-protocol.c linux-drm-syncobj-v1-protocol.c \
		viewporter-protocol.c tearing-control-v1-protocol.c xdg-output-unstable-v1-protocol.c \
		relative-pointer-unstable-v1-protocol.c pointer-constraints-unstable-v1-protocol.c \
		$$(pkg-config --cflags --libs gio-2.0 gio-unix-2.0 wayland-server egl glesv2 x11 xrender xrandr xi libdrm) -lm -lpthread -ldl

clean:
	rm -f portal-hostd win98-compositor win98-fuse \
		libwin98_nv550_sync.so libVkLayer_win98_nv550_sync.so \
		portal98.exe win98bridge.exe portal_open.exe tray98.exe 98media.cpl media_cpl.res hostcmd.exe hostcmd.res virtio98.exe \
		xdg-shell-*.c xdg-shell-*.h linux-dmabuf-*.c linux-dmabuf-*.h \
		xwayland-shell-*.c xwayland-shell-*.h linux-drm-syncobj-*.c linux-drm-syncobj-*.h \
		viewporter-*.c viewporter-*.h tearing-control-v1-*.c tearing-control-v1-*.h \
		xdg-output-unstable-v1-*.c xdg-output-unstable-v1-*.h \
		relative-pointer-unstable-v1-*.c relative-pointer-unstable-v1-*.h \
		pointer-constraints-unstable-v1-*.c pointer-constraints-unstable-v1-*.h
