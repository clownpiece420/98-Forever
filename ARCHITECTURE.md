# System Architecture

## 1. Pure-VirtIO Guest Stack (Windows 98 SE, 4.10.2222A)

Windows 98 SE runs under KVM (`qemu-system-i386 -enable-kvm -cpu host`) with zero legacy emulated IDE, RTL8139/PCNet, AC97/SB16, or VGA/SVGA devices during normal operation:

- **PCI `00:02.0` (`virtio-vga-gl`):**
  - `viogpu9.vxd` (Ring-0 VxD): VirtIO-GPU 1.0 `ctrlq`/`cursorq` transport, 2-deep pre-submit hardware GPU fence queue (`MaxFrameLatency = 2`), Ring-0 Invariant-TSC `VTD` timer accelerator (`0`-VMEXIT `RDTSC` `QueryPerformanceCounter` + `VMM_System_Time` drift-lock), and crash/CloseHandle resource reaping.
  - `viogpu9.drv` (16-bit DIBENGINE display driver): 8/16/32-bpp 2D up to 4K (`3840×2160`), `cursorq` hardware cursor, `DDIGammaRamp`, `DCICOMMAND` DirectDraw HAL handshake, and `OPENGL_GETINFO (0x1101)` ICD discovery (`VIOGPU`).
  - `viogpudd.dll` (32-bit shared-arena `0xB0100000`): Native DirectDraw + Direct3D 1–9.0c HAL compiling `vs_1_1..3_0` & `ps_1_0..3_0` (including VTF, MRT, instancing, hardware queries) directly to VirGL TGSI.
  - `glide2x.dll` & `glide3x.dll` (freestanding Win98 PE32): Clean-room MIT 3dfx Glide 2.x (121 exports) & Glide 3.x (94 exports) directly on `\\.\VIOGPU9` with procedural dual-TMU/CCU/ACU TGSI shaders, 64-entry fog table, W-buffer, 1024-entry O(1) hash texture cache, LFB, GPU gamma LUT, and `VBL9` VSync.
  - `viogpugl.dll` (freestanding Win98 PE32): Clean-room MIT OpenGL 1.5 Hardware ICD (18 `Drv*` exports + exact 336-slot `GLCLTPROCTABLE`) loaded natively by stock `OPENGL32.DLL` with procedural fixed-function TGSI VS/FS, 8 lights + two-sided `BCOLOR`, 4-unit multitex/combine/DOT3, VBO, CVA, S3TC, FBO, QBO occlusion queries, GPU gamma LUT, and `VBL9` VSync.
- **PCI `00:04.0` (`virtio-scsi-pci`):** `vioscsi9.mpd` (`SCSIPORT.SYS` miniport supporting 155+ GiB HDDs and ATAPI virtual CD-ROMs with 2048-byte sectors & `READ_TOC`).
- **PCI `00:05.0` (`virtio-net-pci`):** `vionet9.sys` (NDIS 4.0 miniport).
- **PCI `00:06.0`/`07.0` (`usb-ehci` / `piix3-usb-uhci`):** Host USB passthrough for flash drives & gamepads.
- **PCI `00:08.0` (`virtio-sound-pci`):** `viosnd9.vxd` + `viosnd9.drv` (Win16 `wodMessage` / `mxdMessage` with circular looping `WAVEHDR` support, synced bidirectionally to PipeWire via IVSHMEM `+0xF01000`).
- **PCI `00:09.0` (`ivshmem-plain`, 16 MB BAR2):**
  - `+0x00000000..0x00F00FFF`: Stage-2 fallback framebuffers.
  - `+0x00F01000`: `viosnd_shm_page_t` (`'SND9'`) PipeWire audio sync page.
  - `+0x00F02000`: `stage3_shm_page_t` (`'S3RT'` v2, 12 × 256-byte cache-line-aligned slots with seqlock, epoch, Z-order, and up to 24 Win98 `SYSRGN` clip-rects).
  - `+0x00F03000`: `vmmous_rel_shm_t` (`'VMRM'`) raw unclamped `XI_RawMotion` accumulator for native Win98 3D FPS games.
  - `+0x00F04020`: `'VBL9'` hardware VBlank sequence & period counter published by `win98-compositor` for 1:1 monitor-locked Glide and OpenGL VSync.
- **PCI `00:0A.0` (`virtio-9p-pci`):** `viofs9.vxd` (Ring-0 `IFSMgr` Network FSD mounting Linux home as `L:\` with lossless UTF-8 ↔ CP1252 aliasing).

## 2. Host Stage-3 Direct-Flip Compositor (`win98-compositor`)

- Sole X11 client on `:0` (`override_redirect=True`, opaque `EGL_NATIVE_VISUAL_ID`, `EGL_CONTEXT_PRIORITY_HIGH_IMG`, zero Openbox/WM/DE) enabling NVIDIA Direct Page Flipping and low-queue tear-free presentation (`eglSwapInterval(1)` + `GL_TIME_ELAPSED` sawtooth late-latch + VSync-latched GL cursor).
- Receives Win98's scanout DMA-BUF from QEMU via `-display dbus,gl=on` (`org.qemu.Display1.Listener`), deferring `UpdateDMABUF` replies until GPU sampling finishes, and publishes physical VBlank ticks to IVSHMEM `'VBL9'`.
- Hosts an embedded headless Wayland server supporting up to 12 concurrent rootless Xwayland sessions (`wl_compositor v5`, `zwp_linux_dmabuf_v1 v4`, `xwayland_shell_v1`, `wp_linux_drm_syncobj_v1` + `wl_syncobj_merger`, `wp_viewporter`, `wp_tearing_control_v1`, `wl_output v4`, `zxdg_output_manager_v1`, `wl_seat v5`, `zwp_relative_pointer_v1`, `zwp_pointer_constraints_v1`).
- **C1 Hybrid 3-Pass GLES3 Pipeline:**
  1. `prog_fs` — 1-fetch bypass for steady unclipped fullscreen games (instantly drops to Mode 0 on Frame 0 if Win98 opens Start Menu/Alt-Tab/screensaver).
  2. `prog_base` — 1-fetch Win98 desktop base pass.
  3. `prog_slot` — 0-loop scissored per-slot pass: Mode 0 (`128×128` dark low-luminance phase-key, ±64 px drag unwrap, 100 ms tombstone holds) for windowed apps; Mode 1 (`SYSRGN` clip-rects + premultiplied `ARGB8888` alpha) for popups/toasts.

## 3. Portal XWM & Shell Integration (`portal-hostd` ↔ `portal98.exe`)

- `portal-hostd` acts as an authoritative ICCCM/EWMH X11 Window Manager for each rootless Xwayland display (uniform `CreateNotify` lifecycle, Sommelier single-in-flight `XSyncAlarm` configure barrier, `_MOTIF_WM_HINTS` CSD, `XShape`, in-process `CLIPBOARD` + `INCR`, `XDND v5`).
- `portal98.exe` creates matching native Win98 HWNDs, publishes live geometry/Z-order/clip-rects into IVSHMEM v2, extracts Win98's 12 live native `HCURSOR` bitmaps on connect for 0-hop unified host cursor rendering, bridges Win98 `HKCR` file associations to Linux apps, and integrates natively with the Win98 taskbar, Alt-Tab switcher, and Start Menu; `tray98.exe` bridges Linux system tray icons and provides the native Win98 Host System Monitor (live CPU pinning & nice-0 policy controls).

## 4. Early-Boot Setup, Backups & Diagnostics (`CIRNO-9 / ⑨-BIOS`)

- `cirno-bios` (`appliance/bios/`) runs on the Linux framebuffer during early initramfs POST (and on demand via `cirno-bios.service`), offering a classic Award-style CMOS Setup with 40 validated tunables (`win98-appliance.conf`), live media/ISO pickers, and a **Baka-Proof Backup Manager** (`qcow2` snapshot/rollback/golden restore).
- `win98-session` orchestrates vCPU pinning (isolating Win98 on a dedicated physical core), 2 MB Huge Pages, dynamic Portal98 scheduling, and a QMP crash black-box logger that captures CPU register dumps on unexpected guest resets/triple-faults.
