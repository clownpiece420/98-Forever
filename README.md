# 98-Forever

Bare-metal Debian 13 appliance that boots directly into Windows 98 SE (`4.10.2222A`) under KVM/QEMU using custom VirtIO 1.0 guest drivers, VirGL hardware 3D (DirectX 1–9.0c, 3dfx Glide 2.x/3.x, OpenGL 1.5), and a DMA-BUF compositor (`win98-compositor`) that runs Linux applications inside Win98 windows without a Linux desktop environment.

| 3DMark2001 SE Nature (83,789 / 1,351 FPS, VirGL HAL) | Stage-3 Linux Portal inside Windows 98 SE |
|---|---|
| ![3DMark2001 SE Nature](docs/images/3dmark2001-nature-562fps.png) | ![Stage-3 GPU Portal](docs/images/win98-stage3-minecraft-gensokyo.png) |

## Overview

- **Guest drivers:** Open-source Ring-0 VirtIO 1.0 drivers for storage, networking, 2D/3D graphics, audio (playback, capture, DirectSound HAL), 9P host filesystem, and mouse. Compiled without a C runtime (Open Watcom 2.0 for VxD/Win16, MinGW `-nostdlib` for Win32). No IDE, NE2000, SB16, or VBE emulation is used after initial setup.
- **Compositor (`win98-compositor`):** Single-client EGL/GLES3 X11 compositor hosting an embedded headless Wayland server (`zwp_linux_dmabuf_v1 v4`, `xwayland_shell_v1`, `wp_linux_drm_syncobj_v1`). Merges the Win98 scanout and up to 12 Linux surfaces on the GPU with two threads so monitor VSync never stalls QEMU. Uses a 1-fetch bypass for fullscreen Linux games, a dark phase-key mask for windowed apps, and `SYSRGN` clip-rects with premultiplied alpha for popups/toasts. Falls back to IVSHMEM (Stage-2) or TCP (Stage-1) on 2D-only GPUs.
- **Host integration:** A 16 MB IVSHMEM region (`1AF4:1110`) and local control daemons handle live `C:\` FUSE mounting (`/mnt/win98/C`), `L:\` Linux home mounting, bidirectional text/image clipboard and drag-and-drop, Start Menu app sync, cross-OS `HKCR` file/URI routing, system tray mirroring (SNI/XEmbed + notifications), host-side file transfers (`HOSTCMD.EXE`), ISO/disk management (`98MEDIA.CPL`), native Win32 terminal chrome wrapping `libvte`, `.deb` package installation from Win98, and composited `PrintScreen` capture.
- **VM & timing:** Replaces Win98's 8254 PIT `VTD`/`QueryPerformanceCounter` path with Ring-0 `RDTSC` calibrated against host Invariant TSC, exposes a live compositor VBlank counter (`VBL9`) for VSync pacing, uses MIT `patcher9x` for up to 3 GB guest RAM, enables 2 MB hugepages when available, and boots through `CIRNO-9` (early-boot TUI BIOS and QCOW2 snapshot manager).
- **Documentation:** Ships two native Win98 HTML Help manuals in `C:\TOOLS\`: `98HELP.CHM` (user manual and hotkeys) and `98TECH.CHM` (architecture, driver, IVSHMEM, protocol, and compositor reference).

## Guest Drivers

| Subsystem | Binaries | Details |
|---|---|---|
| Storage (HDD + CD-ROM) | `vioscsi9.mpd` (21 KB) | `SCSIPORT` VirtIO-SCSI miniport (`qsize=256/1024`), 155+ GiB disks, scatter-gather DMA, ATAPI virtual CD-ROM (2048 B sectors, `READ_TOC`, runtime ISO swap via `98MEDIA.CPL` / `win98-ctl`). |
| Networking | `vionet9.sys` (18 KB) | NDIS 4.0 VirtIO-Net miniport (`virtio-net-pci`), TCP/IP and SMB LAN support. |
| Audio & Mixer | `viosnd9.vxd` (28 KB)<br>`viosnd9.drv` (13 KB) | VirtIO-Sound 1.2 driver with Ring-0 DirectSound HAL (`DSOUND.VXD` `0x357E`, 32 KB `PR_SHARED` primary buffer), Win16 `wodMessage`/`mxdMessage` WaveOut (5.8 ms periods), on-demand `widMessage` WaveIn microphone capture, and live PipeWire mixer sync over IVSHMEM (`SND9`). |
| Host Filesystem (`L:\`) | `viofs9.vxd` (28 KB)<br>`win98bridge.exe` (39 KB) | Ring-0 `IFSMgr` VirtIO-9P network FSD mounting Linux home as `L:\` with lossless UTF-8/CP1252 aliasing; paired with `win98-fuse` exposing live Win98 `C:\` at `/mnt/win98/C`. |
| Mouse | `vmmous9.vxd` (6 KB)<br>`vmmous9d.exe` (7.5 KB) | 1:1 absolute desktop pointer and unclamped XInput2 `XI_RawMotion` relative FPS mouselook over IVSHMEM (`VMRM`). |
| Display 2D & Cursor | `viogpu9.vxd` (58 KB)<br>`viogpu9.drv` (16 KB) | VirtIO-GPU 1.0 2D up to `3840x2160` in 8/16/32-bpp, hardware `cursorq`, `DDIGammaRamp`, `OPENGL_GETINFO` ICD handshake, and DMA-BUF scanout. |

## Hardware 3D Stack (`viogpu9x` -> VirGL)

All three APIs submit command streams directly to `\\.\VIOGPU9` with single-kick fullscreen presentation (`IOCTL_VIOGPU_SUBMIT_AND_PRESENT_3D`), GPU gamma LUT, and `VBL9` VSync pacing.

| API | Binary | Status | Verified Tests & Benchmarks |
|---|---|---|---|
| DirectDraw / DX1–6 | `viogpudd.dll` (683 KB) | Mature | Wine `ddraw:visual`: 273/273 pass; `ddtest`, `shakec`, `shaked3d` |
| DirectX 7 (HW T&L) | `viogpudd.dll` | Mature | 3DMark2000 Pro: 34,111 (22/22 tests, 1024x768x16 HW T&L) |
| DirectX 8 / 8.1 | `viogpudd.dll` | Mature | 3DMark2001 SE: 83,789 (Nature 1,351.2 FPS); Wine `d3d8:visual`: 144,252/144,252 pass; *Halo CE*, *Touhou 7* |
| DirectX 9.0c (SM 2.0/3.0) | `viogpudd.dll` | Working / Burn-in | 3DMark03: 81,275 (GPU-fenced, 0 VirGL errors); Wine `d3d9:stateblock`: 14,738/14,738 pass; *Touhou 12 / 15 / 20* |
| 3dfx Glide 2.x & 3.x | `glide2x.dll` (149 KB)<br>`glide3x.dll` (145 KB) | Working / Burn-in | 74/74 3dfx SDK tests pass (32/32 Glide 2 + 42/42 Glide 3); `sbench` ~900K tris/s; *Unreal Tournament (1999)* 1600x1200 locked 59.81 FPS |
| OpenGL 1.5 ICD | `viogpugl.dll` (286 KB) | Preliminary | 18/18 `gltest` + 27/27 WGL/GL 1.5 tests pass (0 VirGL errors); *Quake III Arena* `demo001` 382 FPS at 1600x1200x32 max |

*Measured on bare-metal Debian 13, Celeron G5905, GTX 1080 Ti.*

<details>
<summary><b>3D feature coverage and known gaps</b></summary>

#### DirectDraw & DirectX 1–6 (`viogpudd.dll`)
- **Implemented:** `Blt32` (colorkey/stretch/`IDirectDrawClipper`), `Flip32`, `Lock32`, `WaitForVerticalBlank`, `GetScanLine`, 8-bit `IDirectDrawPalette`, `DDIGammaRamp`, BT.601 YUV FourCC blits (`YUY2`/`UYVY`/`YV12`/`I420`/`IYUV`), DX5/DX6 RS aliases (`WRAPU/V`, `BORDERCOLOR`, `MIPMAPLODBIAS`), `D3DFILL_POINT`, `COLORKEYBLENDENABLE` + `LASTPIXEL`, per-pixel Z/W table fog, pre-DP2 `ExecuteBuffer`.
- **Missing:** Hardware video overlays (`DDSCAPS_OVERLAY` / `UpdateOverlay32`), native W-buffer depth storage (uses Z-buffer with W-fog), `D3DRENDERSTATE_STIPPLEDALPHA`, `D3DRENDERSTATE_EDGEANTIALIAS`.

#### DirectX 7 (`viogpudd.dll`)
- **Implemented:** GPU HW T&L (`vs_cache[256]` TGSI generator: 4-matrix skinning, 8 lights, Blinn-Phong specular, TexGen), 6 user clip planes, 64 MB VRAM static VB/IB pool, 8-stage multi-texturing, cubemaps, EMBM (`V8U8`/`L6V5U5`/`X8L8V8U8`), GPU RTT (2D/mipmapped/dynamic cubemap + `Z24S8`), `StateBlocks`, 16x anisotropic filtering, `DXT1`–`DXT5`, 8-bit palettized textures, `BORDER` + `MIPMAPLODBIAS`, `WRAP0..7`, zero-readback fullscreen 3D flip.
- **Missing:** Hardware MSAA (`D3DRS_MULTISAMPLEANTIALIAS`), resource priority hints (`D3DDP2OP_SETPRIORITY`).

#### DirectX 8 / 8.1 (`viogpudd.dll`)
- **Implemented:** `GetDriverInfo2` (`D3DCAPS8`, 30+ `D3DFORMAT`s, uncapped `PRESENT_INTERVAL_IMMEDIATE`), 16 HW vertex streams (`D3DVSD_*`), 16/32-bit HW index buffers, `vs_1_1` -> TGSI compiler (all opcodes, 96 constants, `a0.x` relative indexing, `DCL`/`DEF`, clip planes), `ps_1_0`..`ps_1_4` -> TGSI compiler (co-issue, `phase`, `texbem`/`texm3x3*`/`texkill`/`texdepth`, 2,048-shader pool), HW point sprites (`MaxPointSize=64`), 16-matrix indexed vertex blending and tweening, 3D volume textures (`VOLUMEBLT`/`ADDDIRTYBOX`), `COLORWRITEENABLE`, `BLENDOP`, `MULTIPLYADD`/`LERP`/`D3DTA_TEMP`, `BUFFERBLT`, signed bump/normal formats (`Q8W8V8U8`/`V16U16`/`W11V11U10`), extended formats (`A2B10G10R10`/`G16R16`/`D15S1`/`D24X4S4`), GPU `DDIGammaRamp` LUT pass, zero-readback `D3DSWAPEFFECT_COPY` present.
- **Missing:** Higher-order surface tessellation (RectPatch/TriPatch/N-Patches parsed and skipped), hardware MSAA.

#### DirectX 9.0c (`viogpudd.dll`)
- **Implemented:** `DXVERSION 9` handshake and `GETD3DCAPS9`, flexible vertex declarations, `vs_2_0`/`vs_3_0` (VTF `texldl`, dynamic flow control, `vPos`/`vFace`, int/bool constants) and `ps_2_0`/`ps_3_0` -> TGSI compilers, MRT (`SETRENDERTARGET2` targets 0..3 + `NULL` RT), `SETSCISSORRECT`, `SETSTREAMSOURCEFREQ` instancing, `SRGBWRITEENABLE` and sRGB sampler views, FP16/FP32 render targets, two-sided stencil, `COLORFILL`, `STRETCHRECT`/`SURFACEBLT`, `GENERATEMIPSUBLEVELS`, and `EVENT`/`OCCLUSION`/`TIMESTAMP` queries (`VIRGL_OBJECT_QUERY`).
- **Missing:** Broader SM 3.0 title testing (*Far Cry* HDR, *Half-Life 2*, *Splinter Cell: Chaos Theory*, *F.E.A.R.*), hardware MSAA (`GETMULTISAMPLEQUALITYLEVELS` + `PIPE_BLIT` resolve), niche FourCCs (`INTZ`/`ATI2`).

#### 3dfx Glide 2.x & 3.x (`glide2x.dll`, `glide3x.dll`)
- **Implemented:** All 121 Glide 2.x and 94 Glide 3.x entrypoints (MSVC `_gr*@N` + undecorated), procedural TGSI fragment compiler + LRU cache, dual-TMU and CCU/ACU combiners, 64-entry piecewise-log fog table + `FOGCOORD`, chromakey / `CHROMARANGE` / `TEXCHROMA`, dual-source `SRC1_COLOR` pre-fog blending (`GR_FOG_MULT2` / `GR_BLEND_PREFOG_COLOR`), per-pixel W-buffer depth, 14 texture formats (`P_8`, `AP_88`, `YIQ_422`, `AYIQ_8422`, `PALETTE6666`, multibase), 1024-entry hash texture cache with Voodoo2 palette/NCC TMU broadcast, clipped quad clear, LFB lock/readback/upload (565/555/1555/888/8888/`*_DEPTH`/`ZA16`/32-bit `RLE16`), GPU gamma LUT, `VBL9` VSync (`FX_GLIDE_SWAPINTERVAL`).
- **Missing:** Broader title testing (*Diablo II*, *Unreal*, *Need for Speed*, *Quake II 3dfx*).

#### OpenGL 1.5 ICD (`viogpugl.dll`)
- **Implemented:** All 18 `Drv*` ICD exports + 336-slot Win98 SE `GLCLTPROCTABLE`, fallback to Microsoft software GL when `virgl=off` (`DrvValidateVersion`), procedural fixed-function TGSI VS/FS compiler + LRU caches, 8 lights + two-sided `BCOLOR` lighting + `ColorMaterial`, 6 user clip planes, linear/exp/exp2 fog + `FogCoord`, 4 multitexture units + texture matrices + `TexGen`, GL 1.1 `TexEnv` + `ARB_texture_env_combine`/`DOT3`, `ARB_vertex_buffer_object`, `EXT_compiled_vertex_array`, `EXT_texture_compression_s3tc` (`DXT1/3/5`), `EXT_framebuffer_object`, `ARB_occlusion_query`, two-sided stencil, alpha test, `PIPE_LOGICOP`, scissored/masked quad clears, `glBitmap` + display lists, depth/stencil `glReadPixels`, `wglShareLists`, `WGL_EXT_swap_control` (`VBL9`), `WGL_ARB_pixel_format`, `WGL_ARB_create_context`, GPU gamma LUT (`SetDeviceGammaRamp`), fullscreen 1-kick present, clipped windowed GDI present.
- **Missing:** Broader title testing (*Half-Life*, *Quake II*, *GLQuake*, *Return to Castle Wolfenstein*, *Jedi Outcast*), GL 2.0/GLSL shaders.

#### Open / Future Work
- Animated `.ani` cursors over Portal98 windows, VGA `0xB8000` scanout handoff on Ring-0 BSODs, high-refresh (`240 Hz+`) and hybrid core tuning, legacy PCI passthrough in CIRNO-9, and VirtIO-GPU Venus/Vulkan research.

</details>

## Screenshots & Benchmarks

| Glide 2.60: *Unreal Tournament (1999)* Facing Worlds (`1600x1200`) | Glide 2.60: *Unreal Tournament (1999)* Dual-TMU Lightmaps (`1600x1200`) |
|---|---|
| ![UT99 Facing Worlds on glide2x.dll](docs/images/ut99-facing-worlds-glide.jpg) | ![UT99 Indoor Lighting on glide2x.dll](docs/images/ut99-indoor-glide.jpg) |

| OpenGL 1.5 ICD: *Quake III Arena* (`1600x1200x32`) | OpenGL 1.5 ICD: *Quake III Arena* Driver Info (`viogpugl.dll`) |
|---|---|
| ![Quake III Arena on OpenGL 1.5 ICD](docs/images/q3-opengl-icd-gameplay.jpg) | ![Quake III Arena OpenGL 1.5 ICD Driver Info](docs/images/q3-opengl-driver-info.png) |

| DirectX 8.1: *Halo: Combat Evolved* Blood Gulch (`1600x1200`) | DirectX 9.0c: *Touhou 20* Windowed on Win98 SE (`60.1 FPS`) |
|---|---|
| ![Halo CE Blood Gulch on DirectX 8.1 HAL](docs/images/halo-ce-blood-gulch-dx8.jpg) | ![Touhou 20 windowed on Windows 98 SE](docs/images/touhou20-win98-dx9.jpg) |

| CIRNO-9 Early-Boot POST | CIRNO-9 CMOS Setup & Snapshot Manager |
|---|---|
| ![CIRNO-9 Early-Boot BIOS POST](docs/images/cirno-bios-post.png) | ![CIRNO-9 CMOS Setup Utility](docs/images/cirno-bios-setup.png) |

*3DMark2001 SE progression from 7,970 to 83,789 (Celeron G5905 + GTX 1080 Ti):*

![3DMark2001 SE Historical Progression (7,970 to 83,789)](docs/images/3dmark2001se-progression-83k.png)

*3DMark03 Professional Edition (DirectX 9.0c SM 2.0) on Windows 98 SE (80,592 shown; 81,275 peak):*

![3DMark03 Professional Score on Windows 98 SE](docs/images/3dmark03-win98-dx9-score.jpg)

## Quick Start

> [!IMPORTANT]
> **Install on bare metal, not inside another VM.** Nested virtualization causes heavy PIO VMEXIT overhead during Win98 setup and breaks zero-copy GPU scanout. Requires an x86_64 CPU with VT-x or AMD-V.

### Requirements

- **Win98 SE only:** Dual-core x86_64 CPU (VT-x / AMD-V), 4 GB host RAM (keep Win98 guest RAM at 1–2 GB so Linux, Xorg, and VirGL have headroom), GPU with Mesa or NVIDIA OpenGL drivers.
- **Win98 SE + Linux Portal apps (Steam/Proton, Chromium, Discord):** Quad-core+ CPU and 8 GB+ RAM (16 GB recommended alongside a 3 GB Win98 guest).
- Guest RAM remains dedicated to Win98 for the duration of the session and is not reclaimed by Linux.
- **Windows 98 SE media:** Not included. Provide an unmodified **Microsoft Windows 98 Second Edition Full** CD or ISO (Retail Full or bootable OEM Full; Upgrade, First Edition, and slipstreamed ISOs are unsupported).

### Option 1: Bare-Metal Installer ISO (Recommended)

1. **Write the ISO to USB:** Download `win98-debian-installer.iso` from [GitHub Releases](../../releases) (BIOS + UEFI hybrid) and write it with Ventoy, Rufus, BalenaEtcher, or `dd`:
   ```bash
   sudo dd if=win98-debian-installer.iso of=/dev/sdX bs=4M status=progress oflag=sync
   ```
   The installer uses Debian 13 `netinst`. Connect Ethernet or Wi-Fi during setup so Debian packages and GPU drivers/firmware can download.

2. **Stage your Windows 98 SE ISO or CD:**
   - **USB/Drive ISO (recommended):** Copy `win98se.iso` (or an existing VirtIO `.qcow2`) to the root or `/win98/`, `/Win98/`, `/ISOs/`, `/isos/`, `/ISO/` on any FAT32, exFAT, NTFS, or ext4 drive. The wizard scans attached drives automatically. On Ventoy, `win98se.iso` can sit beside `win98-debian-installer.iso` on the same stick. You can also pass an HTTP/HTTPS URL, or skip and run `sudo win98-ctl install-win98 /path/to/win98se.iso` after reboot.
   - **Physical CD-ROM (`/dev/sr0`):** Supported automatically, though 25+ year old optical media often has read errors. Ripping to an `.iso` beforehand is faster and more reliable.

3. **Install and finish setup:**
   - Boot the USB stick and select **Graphical install (Win98SE)** (or Text).
   - Finish the Debian 13 prompts on a dedicated disk/machine. The appliance wizard runs at the end to pick disk size (default `32G`), Win98 media, RAM (`512 MB` safe default during setup, raised up to `3072 MB` after `patcher9x`), GPU drivers, and `patcher9x`.
   - Reboot into CIRNO-9 -> Windows 98 SE Setup Mode (`C:\WIN98\` and `C:\DRIVERS\` are pre-staged).
   - **Setup Mode runs under legacy emulation** (standard VGA, BIOS disk I/O, PS/2 mouse, `512 MB` RAM) because the 1998 installer lacks VirtIO drivers. Once Win98 reaches the desktop, point the Found New Hardware prompts to `C:\DRIVERS\`.
   - **Install the video driver (`viogpu9`) first** to leave legacy VGA and make the remaining driver installs much more responsive.
   - **Network driver (`vionet9`) note:** When Win98 prompts for the CD-ROM during network driver install, point it back to `C:\DRIVERS\` (or `C:\WIN98\` if it requests a stock Win98 file).
   - Run `C:\DRIVERS\VIRTIO98.EXE` (or `sudo win98-ctl finish-install` from `Ctrl+Alt+F2`/SSH) to seal the Golden backup and switch to Pure-VirtIO + Stage-3 acceleration.

### Option 2: Existing Debian 13 Host

```bash
sudo apt install ./win98-virtio-appliance_*_amd64.deb
sudo win98-ctl install-win98 /path/to/win98se.iso   # or: sudo win98-ctl install-win98 cdrom
```

### Option 3: Build from Source

```bash
# 1. Build open-source Win98 guest drivers & pack images/deploy.iso
./scripts/fetch-watcom.sh
make deploy-iso

# 2. Build Debian 13 .deb (compositor, CIRNO-9 BIOS, deploy.iso, patcher9x)
make deb

# 3. Build bare-metal Debian 13 Installer ISO -> appliance/out/win98-debian-installer.iso
make installer-iso
```

### Updates & Crash Reports

- **Updates:** Run `win98-ctl check-update` / `sudo win98-ctl update` (or use the System Monitor tray menu / CIRNO-9 BIOS). Downloads SHA-256 verified GitHub Releases, snapshots the QCOW2 image first, stages guest driver updates via `WININIT.INI`, and supports `sudo win98-ctl rollback`.
- **Crash / bug reports:** Run `win98-ctl bugreport --open` (or `--upload --qr`, or press `U` in CIRNO-9 BIOS / TTY1 recovery). Writes a scrubbed `.zip` to `L:\CrashReports\` and can display a GitHub Issue QR code if Win98 fails to boot.

See [BUILDING.md](BUILDING.md), [ARCHITECTURE.md](ARCHITECTURE.md), and [appliance/README.md](appliance/README.md) for toolchain setup and host commands.

## Repository Layout

- `drivers/vioscsi9x/` - VirtIO-SCSI storage & ATAPI CD-ROM miniport (`vioscsi9.mpd`)
- `drivers/vionet9x/` - VirtIO-Net NDIS 4.0 miniport (`vionet9.sys`)
- `drivers/viogpu9x/` - VirtIO-GPU 2D/3D (`viogpu9.vxd`, `viogpu9.drv`, `viogpudd.dll`, `glide2x.dll`, `glide3x.dll`, `viogpugl.dll`)
- `drivers/viosnd9x/` - VirtIO-Sound playback, capture & DirectSound HAL (`viosnd9.vxd`, `viosnd9.drv`)
- `drivers/viofs9x/` - VirtIO-9P `IFSMgr` network FSD (`viofs9.vxd`, mounts Linux home as `L:\`)
- `drivers/vmmous9x/` - Absolute & raw relative FPS mouse driver/agent (`vmmous9.vxd`, `vmmous9d.exe`)
- `drivers/portal98/` - Stage-3 compositor (`win98_compositor.c`), portal daemon (`portal_hostd.c`), `win98-fuse`, Win98 guest apps (`portal98.c`, `tray98.c`, `hostcmd.c`, `98media.c`, `virtio98.c`), and sync shims
- `appliance/` - Debian 13 runtime (`win98-session`, `win98-ctl`, `win98-prepare-disk`), `CIRNO-9` BIOS (`appliance/bios/`), and ISO builders
- `docs/chm/` & `docs/chm-tech/` - Native Win98 HTML Help sources (`98HELP.CHM` user manual, `98TECH.CHM` technical reference)
- `game-patches/` - Optional clean-room Win98 SE compatibility patches for post-Win98 DX9 games
- `scripts/` - Build, CHM compiler, tray/app-sync/terminal daemons, and updater scripts
- `smoke-test/` - 512-byte x86 boot sector for KVM + VirtIO PCI + Port `0xE9` bring-up

## License

All original code in this repository is released under the MIT License ([LICENSE](LICENSE)). See [NOTICE.md](NOTICE.md) for third-party software notes.

## Disclaimer / Reality Check

As you might have noticed, this is AI-assisted. I'm not shying away from that. While I believe this could be the holy grail of pre-NT virtualization, this is still the culmination of one guy slightly over his head with an obsession — I offer no guarantees, no warranty, and it might not even install on your system.

Expect bugs from code that didn't exist 2 weeks ago when this was made public, and expect bugs from almost 30 years ago. As designed, this is a 28-year-old OS given the reins to control a lot of the underlying host; this presents unique security and stability implications. I believe this can be refined into a usable daily OS, but it's not there yet — please install on a separate system or drive.

I welcome contributions, ideas, and bug reports, but the SLA will ultimately be when I feel like it and get to it.

Explore this codebase as you like — break it, fork it, learn from it, or just run it. In the end, have fun as I did making it.
