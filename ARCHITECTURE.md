# System Architecture

## 1. Pure-VirtIO Guest Stack (Windows 98 SE, 4.10.2222A)

Windows 98 SE runs under KVM (`qemu-system-i386 -enable-kvm -cpu host`) with zero legacy emulated IDE, RTL8139/PCNet, AC97/SB16, or VGA/SVGA devices during normal operation:

- **PCI `00:02.0` (`virtio-vga-gl`):** `viogpu9.vxd` (Ring-0 VxD) + `viogpu9.drv` (16-bit DIBENGINE display driver with `cursorq` hardware cursor) + `viogpudd.dll` (32-bit shared-arena `0xB0100000` DirectDraw + Direct3D 1–8.1 HAL compiling `vs_1_1` & `ps_1_0..1_4` directly to VirGL TGSI).
- **PCI `00:04.0` (`virtio-scsi-pci`):** `vioscsi9.mpd` (`SCSIPORT.SYS` miniport).
- **PCI `00:05.0` (`virtio-net-pci`):** `vionet9.sys` (NDIS 4.0 miniport).
- **PCI `00:06.0`/`07.0` (`usb-ehci` / `piix3-usb-uhci`):** Host USB passthrough for flash drives & gamepads.
- **PCI `00:08.0` (`virtio-sound-pci`):** `viosnd9.vxd` + `viosnd9.drv` (Win16 `wodMessage` / `mxdMessage` synced bidirectionally to PipeWire via IVSHMEM `+0xF01000`).
- **PCI `00:09.0` (`ivshmem-plain`, 16 MB BAR2):**
  - `+0x00000000..0x00F00FFF`: Stage-2 fallback framebuffers.
  - `+0x00F01000`: `viosnd_shm_page_t` (`'SND9'`) PipeWire audio sync page.
  - `+0x00F02000`: `stage3_shm_page_t` (`'S3RT'` v2, 12 × 256-byte cache-line-aligned slots with seqlock, epoch, Z-order, and up to 24 Win98 `SYSRGN` clip-rects).
  - `+0x00F03000`: `vmmous_rel_shm_t` (`'VMRM'`) raw unclamped `XI_RawMotion` accumulator for native Win98 3D FPS games.
- **PCI `00:0A.0` (`virtio-9p-pci`):** `viofs9.vxd` (Ring-0 `IFSMgr` Network FSD mounting Linux home as `L:\` with lossless UTF-8 ↔ CP1252 aliasing).

## 2. Host Stage-3 Direct-Flip Compositor (`win98-compositor`)

- Sole X11 client on `:0` (`override_redirect=True`, opaque `EGL_NATIVE_VISUAL_ID`, zero Openbox/WM/DE) enabling NVIDIA Direct Page Flipping and low-queue tear-free presentation (`eglSwapInterval(1)` + `GL_TIME_ELAPSED` sawtooth late-latch).
- Receives Win98's scanout DMA-BUF from QEMU via `-display dbus,gl=on` (`org.qemu.Display1.Listener`), deferring `UpdateDMABUF` replies until GPU sampling finishes.
- Hosts an embedded headless Wayland server supporting up to 12 concurrent rootless Xwayland sessions (`wl_compositor v5`, `zwp_linux_dmabuf_v1 v4`, `xwayland_shell_v1`, `wp_linux_drm_syncobj_v1` + `wl_syncobj_merger`, `wp_viewporter`, `wp_tearing_control_v1`, `wl_output v4`, `zxdg_output_manager_v1`, `wl_seat v5`, `zwp_relative_pointer_v1`, `zwp_pointer_constraints_v1`).
- **C1 Hybrid 3-Pass GLES3 Pipeline:**
  1. `prog_fs` — 1-fetch bypass for steady unclipped fullscreen games (instantly drops to Mode 0 on Frame 0 if Win98 opens Start Menu/Alt-Tab/screensaver).
  2. `prog_base` — 1-fetch Win98 desktop base pass.
  3. `prog_slot` — 0-loop scissored per-slot pass: Mode 0 (`128×128` dark low-luminance phase-key, ±64 px drag unwrap, 100 ms tombstone holds) for windowed apps; Mode 1 (`SYSRGN` clip-rects + premultiplied `ARGB8888` alpha) for popups/toasts.

## 3. Portal XWM & Shell Integration (`portal-hostd` ↔ `portal98.exe`)

- `portal-hostd` acts as an authoritative ICCCM/EWMH X11 Window Manager for each rootless Xwayland display (uniform `CreateNotify` lifecycle, Sommelier single-in-flight `XSyncAlarm` configure barrier, `_MOTIF_WM_HINTS` CSD, `XShape`, in-process `CLIPBOARD` + `INCR`, `XDND v5`).
- `portal98.exe` creates matching native Win98 HWNDs, publishes live geometry/Z-order/clip-rects into IVSHMEM v2, extracts Win98's 12 live native `HCURSOR` bitmaps on connect for 0-hop unified host cursor rendering, and integrates natively with the Win98 taskbar, Alt-Tab switcher, and Start Menu.
