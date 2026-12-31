# 98-Forever, High-performance 3D Accelerated Virtualization for Windows 98

Boot directly into **Windows 98 SE (`4.10.2222A`)** on modern bare-metal x86_64 hardware — powered by a **100% custom Pure-VirtIO 1.0 Windows 98 driver suite** (Storage, Network, Audio, 9P Filesystem, Mouse, and **2D + DirectX 1–9.0c + 3dfx Glide 2.x/3.x + OpenGL 1.5** hardware 3D), a **zero-WM/DE Linux Wayland/GLES3 Stage-3 GPU compositor** that runs modern Linux apps (Steam/Proton, Chromium, Discord, Minecraft) natively inside the Windows 98 desktop, and **CIRNO-9 (`⑨-BIOS`)** early-boot setup & snapshot management.

| 3DMark2001 SE Nature (Now 83,789 / 1,351 FPS Peak — Native VirGL HAL) | Stage-3 GPU Portal (Zero Linux WM/DE) |
|---|---|
| ![3DMark2001 SE Nature](docs/images/3dmark2001-nature-562fps.png) | ![Stage-3 GPU Portal](docs/images/win98-stage3-minecraft-gensokyo.png) |

---

## Key Technical Highlights

- **Entire 13-binary Win98 SE driver suite fits on one 1998 floppy disk (`1.41 MB`):** Every Ring-0 VirtIO driver plus DirectX 1–9.0c, 3dfx Glide 2.x/3.x, and OpenGL 1.5 ICD — zero Electron, zero WDMSTUB, zero SciTech SNAP, zero wrapper DLLs, and zero legacy IDE/VGA/AC97/PCnet emulation during runtime.
- **All Three Golden-Era 3D APIs Accelerated Natively on VirGL 3D:**
  - **DirectDraw & Direct3D 1–9.0c (`viogpudd.dll`, 684 KB):** Authentic Microsoft `ddraw.dll` / `d3dim700.dll` / `d3d8.dll` / `d3d9.dll` run directly on our VirGL HAL with native `vs_1_1..3_0` & `ps_1_0..3_0` → TGSI compilers.
  - **3dfx Glide 2.x & 3.x (`glide2x.dll` 149 KB + `glide3x.dll` 146 KB):** Clean-room MIT implementation of all 121 Glide 2.x and 94 Glide 3.x exports directly on `\\.\VIOGPU9`.
  - **OpenGL 1.5 Hardware ICD (`viogpugl.dll`, 286 KB):** Registered natively via `viogpu9.drv` (`OPENGL_GETINFO`) so stock Win98 SE `OPENGL32.DLL` loads hardware acceleration automatically.
- **Ring-0 Timing, Pacing & Stability:**
  - Invariant-TSC `VTD` timer accelerator (`0`-VMEXIT `RDTSC` `QueryPerformanceCounter` + `VMM_System_Time` drift-lock eliminating KVM `i8254` PIT tick loss).
  - 2-deep pre-submit hardware GPU fence queue (`MaxFrameLatency = 2`), IVSHMEM `VBL9` hardware VBlank counter for 1:1 monitor-locked VSync, dynamic **2 MB Huge Pages**, and Ring-0 triple-fault hardening across all 6 kernel drivers.
- **Zero Linux WM/DE — Stage-3 GPU-to-GPU Compositor & Portal (`win98-compositor` + `portal-hostd` + `portal98.exe`):**
  - Sole X11 Direct-Flip kiosk client (`override_redirect=1`, `EGL_CONTEXT_PRIORITY_HIGH_IMG`) hosting an embedded headless Wayland server (`wl_compositor v5`, `zwp_linux_dmabuf_v1 v4`, `xwayland_shell_v1`, `wp_linux_drm_syncobj_v1`, `wp_viewporter`, `wp_tearing_control_v1`, `wl_seat v5`, `zwp_relative_pointer_v1`, `zwp_pointer_constraints_v1`).
  - **C1 Hybrid GLES3 Pipeline:** 1-fetch fullscreen game bypass (`prog_fs`), pixel-exact `128×128` dark low-luminance phase-key for windowed portal apps (0 ms Start Menu / Win98 Z-order), IVSHMEM v2 `SYSRGN` clip-rects + premultiplied `ARGB8888` alpha for popups/toasts, VSync-latched GL cursor, and 0-hop unified native Win98 cursors.
  - **Shell & System Integration:** Unified Win98 `HKCR` file-association bridge, auto-populated Start Menu shortcuts, Stage-3 aware `Print Screen` / `Alt+Print Screen` composited PNG + clipboard capture (`L:\Pictures\Screenshots`), and a native Win98 **Host System Monitor** with live CPU pinning and priority controls.
  - **Vendor-Agnostic GPU Sync:** AMD (`amdgpu`), Intel (`i915`/`xe`), and NVIDIA 555+ use native `wp_linux_drm_syncobj_v1` explicit sync; NVIDIA 550 implicit-sync workarounds are strictly runtime-gated; 2D-only GPUs fall back cleanly to Stage-2 IVSHMEM.
- **CIRNO-9 (`⑨-BIOS`) & Automated Bare-Metal Debian 13 Installer:**
  - Early-boot initramfs POST menu with 40-tunable CMOS Setup, Baka-Proof Backup Manager (`qcow2` snapshot/rollback/golden restore), and QMP crash black-box logging.
  - Repacks official Debian 13 (`trixie`) `d-i` with a native `debconf` wizard, builds an ephemeral MS-DOS 7.10 Phase-1 boot floppy from the user's own Win98SE media, and ships `VIRTIO98.EXE` for verification, MIT `patcher9x` (up to 3 GB RAM), and Pure-VirtIO cutover.

---

## Pure-VirtIO 1.0 Device Driver Capabilities

| Subsystem | Guest Binaries (Size) | Status & Verified Capabilities |
|---|---|---|
| **Storage (HDD + CD-ROM)** | `vioscsi9.mpd` (21 KB) | Native `SCSIPORT` VirtIO-SCSI miniport (`qsize=256/1024`, 155+ GiB disks, DMA scatter-gather, ATAPI virtual CD-ROM with 2048-byte sectors, `READ_TOC`, and live `win98-ctl cd-insert`/`cd-eject`). |
| **Networking** | `vionet9.sys` (18 KB) | Native NDIS 4.0 VirtIO-Net miniport (`virtio-net-pci`), full TCP/IP & SMB LAN support, Ring-0 hardened TX/RX rings. |
| **Audio & Mixer** | `viosnd9.vxd` (23 KB)<br>`viosnd9.drv` (9 KB) | Native VirtIO-Sound **Ring-0 DirectSound VxD HAL** (`DSOUND.VXD` `0x357E`, `EMUL=0`, 32 KB `PR_SHARED` circular primary buffer, ~45 ms write-lead) + Win16 `wodMessage`/`mxdMessage` WaveOut (5.8 ms periods, 8/16-bit PCM, looping `WAVEHDR`), bidirectional PipeWire mixer & mute sync over IVSHMEM `'SND9'`. |
| **Host Filesystem (`L:\`)** | `viofs9.vxd` (28 KB)<br>`win98bridge.exe` | Ring-0 `IFSMgr` VirtIO-9P Network FSD mounting Linux home directly as `L:\` with lossless UTF-8 ↔ CP1252 filename aliasing; paired with `win98-fuse` exposing Win98 `C:\` to Linux at `/mnt/win98/C`. |
| **Mouse & FPS Mouselook** | `vmmous9.vxd` (6 KB)<br>`vmmous9d.exe` (7.5 KB) | Seamless 1:1 absolute desktop pointer plus raw unclamped XInput2 `XI_RawMotion` 360° FPS relative mouselook over IVSHMEM `'VMRM'`. |
| **Display 2D & Cursor** | `viogpu9.vxd` (58 KB)<br>`viogpu9.drv` (17 KB) | VirtIO-GPU 1.0 2D up to **4K (`3840×2160`)** in 8/16/32-bpp, hardware `cursorq` (with automatic DIBENG software fallback during setup), hardware `DDIGammaRamp`, `OPENGL_GETINFO` ICD handshake, and zero-copy DMA-BUF scanout. |

---

## Hardware 3D Graphics Stack (`viogpu9x` → VirGL 3D)

All three APIs run directly against our `\\.\VIOGPU9` VirGL 3D transport with zero-readback 1-kick fullscreen presentation (`IOCTL_VIOGPU_SUBMIT_AND_PRESENT_3D`), hardware GPU gamma LUT, and IVSHMEM `VBL9` monitor-locked VSync.

| API | Driver Binary | Maturity | Verified Benchmarks, Conformance & Games |
|---|---|---|---|
| **DirectDraw / DX1–6** | `viogpudd.dll` | Mature | Wine `ddraw:visual`: **273 / 273 PASS**; `ddtest`, `shakec`, `shaked3d` |
| **DirectX 7 (HW T&L)** | `viogpudd.dll` | Mature | **3DMark2000 Pro:** **34,111** (22/22 tests, 1024×768×16 HW T&L) |
| **DirectX 8 / 8.1** | `viogpudd.dll` | Mature | **3DMark2001 SE:** **83,789** (Nature **1,351.2 FPS**); Wine `d3d8:visual`: **144,252 / 144,252 PASS**; *Halo CE*, *Touhou 7* |
| **DirectX 9.0c (SM 2.0 / 3.0)** | `viogpudd.dll` | Working / Burn-in | **3DMark03:** **81,275** (real-time GPU-fenced, 0 VirGL errors); Wine `d3d9:stateblock`: **14,738 / 14,738 PASS**; *Touhou 12 / 15 / 20* |
| **3dfx Glide 2.x & 3.x** | `glide2x.dll`<br>`glide3x.dll` | Working / Burn-in | **74 / 74** official 3dfx SDK tests PASS (32/32 Glide 2 + 42/42 Glide 3); `sbench` ~900K tris/sec; *Unreal Tournament (1999)* 1600×1200 locked **59.81 FPS** (0 hitches / 13K frames) |
| **OpenGL 1.5 Hardware ICD** | `viogpugl.dll` | Preliminary | **18 / 18** `gltest` + **27 / 27** WGL/GL 1.5 conformance tests PASS (0 VirGL errors); *Quake III Arena* `demo001` **382 FPS** @ 1600×1200×32 max |

*All live figures above were measured on bare-metal Debian 13 with a dual-core Celeron G5905 and GTX 1080 Ti.*

<details>
<summary><b>Detailed 3D feature breakdown & known remaining gaps</b></summary>

#### DirectDraw & DirectX 1–6 (`viogpudd.dll`)
- **Implemented:** `Blt32` (colorkey/stretch/`IDirectDrawClipper`), `Flip32`, `Lock32`, `WaitForVerticalBlank`, `GetScanLine`, 8-bit `IDirectDrawPalette`, `DDIGammaRamp`, BT.601 YUV FourCC blits (`YUY2`/`UYVY`/`YV12`/`I420`/`IYUV`), legacy DX5/DX6 RS aliases (`WRAPU/V`, `BORDERCOLOR`, `MIPMAPLODBIAS`), `D3DFILL_POINT`, `COLORKEYBLENDENABLE` + `LASTPIXEL`, per-pixel Z/W table fog, and pre-DP2 `ExecuteBuffer`.
- **Remaining:** Hardware video overlays (`DDSCAPS_OVERLAY` / `UpdateOverlay32`), native W-buffer depth storage (currently Z-buffered with W-fog), `D3DRENDERSTATE_STIPPLEDALPHA`, `D3DRENDERSTATE_EDGEANTIALIAS`.

#### DirectX 7 — Hardware T&L (`viogpudd.dll`)
- **Implemented:** GPU Hardware T&L (`vs_cache[256]` TGSI generator: 4-matrix skinning, 8 lights, Blinn-Phong specular, TexGen), 6 hardware user clip planes, persistent 64 MB VRAM static VB/IB pool, 8-stage multi-texturing, 6-face cubemaps, EMBM (`V8U8`/`L6V5U5`/`X8L8V8U8`), GPU RTT (2D/mipmapped/dynamic cubemap + `Z24S8`), `StateBlocks`, 16× anisotropic filtering, `DXT1`–`DXT5`, 8-bit palettized textures, `BORDER` + `MIPMAPLODBIAS`, `WRAP0..7`, zero-readback fullscreen 3D flip.
- **Remaining:** Hardware MSAA (`D3DRS_MULTISAMPLEANTIALIAS`), resource priority hints (`D3DDP2OP_SETPRIORITY`).

#### DirectX 8 / 8.1 (`viogpudd.dll`)
- **Implemented:** `GetDriverInfo2` (`D3DCAPS8`, 30+ `D3DFORMAT`s, uncapped `PRESENT_INTERVAL_IMMEDIATE`), 16 HW vertex streams (`D3DVSD_*`), 16/32-bit HW index buffers, native `vs_1_1` → TGSI compiler (all opcodes, 96 constants, `a0.x` relative indexing, `DCL`/`DEF`, clip planes), native `ps_1_0`..`ps_1_4` → TGSI compiler (co-issue, `phase`, `texbem`/`texm3x3*`/`texkill`/`texdepth`, 2,048-shader pool), HW point sprites (`MaxPointSize=64`), 16-matrix indexed vertex blending & tweening, 3D volume textures (`VOLUMEBLT`/`ADDDIRTYBOX`), `COLORWRITEENABLE`, `BLENDOP`, `MULTIPLYADD`/`LERP`/`D3DTA_TEMP`, `BUFFERBLT`, signed bump/normal formats (`Q8W8V8U8`/`V16U16`/`W11V11U10`), extended formats (`A2B10G10R10`/`G16R16`/`D15S1`/`D24X4S4`), GPU `DDIGammaRamp` LUT pass, zero-readback `D3DSWAPEFFECT_COPY` fullscreen present.
- **Remaining:** Higher-order surface tessellation (RectPatch/TriPatch/N-Patches — currently safely parsed and skipped), hardware MSAA.

#### DirectX 9.0c (`viogpudd.dll`)
- **Implemented:** Full `DXVERSION 9` handshake & `GETD3DCAPS9`, flexible vertex declarations, native `vs_2_0`/`vs_3_0` (including Vertex Texture Fetch `texldl`, dynamic flow control, `vPos`/`vFace`, int/bool constants) and `ps_2_0`/`ps_3_0` → TGSI compilers, MRT (`SETRENDERTARGET2` targets 0..3 + `NULL` RT), `SETSCISSORRECT`, `SETSTREAMSOURCEFREQ` hardware instancing, `SRGBWRITEENABLE` & sRGB sampler views, FP16/FP32 render targets, two-sided stencil, `COLORFILL`, `STRETCHRECT`/`SURFACEBLT`, `GENERATEMIPSUBLEVELS`, and hardware `EVENT` / `OCCLUSION` / `TIMESTAMP` queries (`VIRGL_OBJECT_QUERY`).
- **Remaining:** Broader SM 3.0 real-title burn-in (*Far Cry* HDR, *Half-Life 2*, *Splinter Cell: Chaos Theory*, *F.E.A.R.*), hardware MSAA (`GETMULTISAMPLEQUALITYLEVELS` + `PIPE_BLIT` resolve), niche FourCCs (`INTZ`/`ATI2`).

#### 3dfx Glide 2.x & 3.x (`glide2x.dll`, `glide3x.dll`)
- **Implemented:** All 121 Glide 2.x and 94 Glide 3.x entrypoints (MSVC `_gr*@N` + undecorated exports), freestanding Win98 PE32 (`KERNEL32`/`USER32`/`GDI32` only), procedural TGSI fragment shader compiler + LRU cache, dual-TMU & CCU/ACU combiners, 64-entry piecewise-log fog table + `FOGCOORD`, chromakey / `CHROMARANGE` / `TEXCHROMA`, dual-source `SRC1_COLOR` pre-fog blending (`GR_FOG_MULT2` / `GR_BLEND_PREFOG_COLOR`), per-pixel W-buffer depth, 14 texture formats (`P_8`, `AP_88`, `YIQ_422`, `AYIQ_8422`, `PALETTE6666`, multibase), 1024-entry O(1) hash texture cache with authentic Voodoo2 palette/NCC TMU broadcast, clipped quad clear, LFB lock/readback/upload (565/555/1555/888/8888/`*_DEPTH`/`ZA16`/32-bit `RLE16`), GPU gamma LUT, and 1:1 IVSHMEM `VBL9` VSync (`FX_GLIDE_SWAPINTERVAL`).
- **Remaining:** Broader classic Glide game burn-in (*Diablo II*, *Unreal*, *Need for Speed*, *Quake II 3dfx*).

#### OpenGL 1.5 Hardware ICD (`viogpugl.dll`)
- **Implemented:** All 18 undecorated `Drv*` ICD exports + exact 336-slot Win98 SE `GLCLTPROCTABLE`, automatic fallback to Microsoft software GL on `virgl=off` VMs (`DrvValidateVersion`), procedural fixed-function TGSI VS/FS compiler + LRU caches, 8 hardware lights + two-sided `BCOLOR` lighting + `ColorMaterial`, 6 user clip planes, linear/exp/exp2 fog + `FogCoord`, 4 multitexture units + texture matrices + `TexGen` (`OBJECT/EYE_LINEAR`, `SPHERE_MAP`, `REFLECTION_MAP`, `NORMAL_MAP`), GL 1.1 `TexEnv` + `ARB_texture_env_combine` / `DOT3`, `ARB_vertex_buffer_object`, `EXT_compiled_vertex_array`, `EXT_texture_compression_s3tc` (`DXT1/3/5`), `EXT_framebuffer_object`, `ARB_occlusion_query` (QBO), two-sided stencil, alpha test, exact `PIPE_LOGICOP`, scissored/masked quad clears, transparent `glBitmap` + display lists, depth/stencil `glReadPixels`, refcounted cross-context `wglShareLists`, `WGL_EXT_swap_control` (IVSHMEM `VBL9`), `WGL_ARB_pixel_format`, `WGL_ARB_create_context`, GPU hardware gamma LUT (`SetDeviceGammaRamp`), fullscreen 1-kick present, and natively clipped windowed GDI present.
- **Remaining:** Broader OpenGL game burn-in (*Half-Life*, *Quake II*, *GLQuake*, *Return to Castle Wolfenstein*, *Jedi Outcast*), optional GL 2.0/GLSL shader support later.

#### Planned / Experimental Beyond Current Capabilities
- Animated `.ani` Win98 cursors over Portal98 Linux windows, legacy VGA `0xB8000` scanout handoff on Ring-0 BSODs, high-refresh (`240 Hz`+) & hybrid CPPC/ITMT preferred-core tuning, and experimental VirtIO-GPU Vulkan/Venus backend R&D.

</details>

---

## Screenshots & Benchmarks

| 3dfx Glide 2.60 — *Unreal Tournament (1999)* Facing Worlds (`1600×1200`) | 3dfx Glide 2.60 — *Unreal Tournament (1999)* Dual-TMU Lightmaps (`1600×1200`) |
|---|---|
| ![UT99 Facing Worlds on native glide2x.dll](docs/images/ut99-facing-worlds-glide.jpg) | ![UT99 Indoor Lighting on native glide2x.dll](docs/images/ut99-indoor-glide.jpg) |

| OpenGL 1.5 ICD — *Quake III Arena* (`1600×1200×32`) | OpenGL 1.5 ICD — *Quake III Arena* Driver Info (`viogpugl.dll`) |
|---|---|
| ![Quake III Arena on native OpenGL 1.5 ICD](docs/images/q3-opengl-icd-gameplay.jpg) | ![Quake III Arena 98-Forever OpenGL 1.5 ICD Driver Info](docs/images/q3-opengl-driver-info.png) |

| DirectX 8.1 HAL — *Halo: Combat Evolved* Blood Gulch (`1600×1200`) | DirectX 9.0c HAL — *Touhou 20* (2025) Windowed on Win98 SE (`60.1 FPS`) |
|---|---|
| ![Halo CE Blood Gulch on native DirectX 8.1 HAL](docs/images/halo-ce-blood-gulch-dx8.jpg) | ![Touhou 20 running windowed on Windows 98 SE at 60 FPS](docs/images/touhou20-win98-dx9.jpg) |

| CIRNO-9 (`⑨-BIOS`) Early-Boot POST | CIRNO-9 CMOS Setup Utility (40+ Tunables & Snapshot Manager) |
|---|---|
| ![CIRNO-9 Early-Boot BIOS POST](docs/images/cirno-bios-post.png) | ![CIRNO-9 CMOS Setup Utility](docs/images/cirno-bios-setup.png) |

### 3D Benchmark Highlights

*3DMark2001 SE optimization progression from **7,970 → 83,789** (`10.51×`) on bare-metal Celeron G5905 + GTX 1080 Ti (vs ~28K real 2004 Win98 peak hardware):*

![3DMark2001 SE Historical Progression (7,970 to 83,789)](docs/images/3dmark2001se-progression-83k.png)

*3DMark03 Professional Edition (DirectX 9.0c SM 2.0) running on Windows 98 SE (`80,592` run shown; `81,275` peak after final tuning):*

![3DMark03 Professional Score on Windows 98 SE](docs/images/3dmark03-win98-dx9-score.jpg)

---

## Quick Start

> [!IMPORTANT]
> **Run on real hardware, not inside a VM:** Installing or running this inside another virtual machine is extremely painful due to legacy PIO emulation and nested VM exits. Best experienced on decently modern bare-metal x86_64 hardware with virtualization support (VT-x / AMD-V).

### Hardware Requirements
- **Windows 98 SE only:** Dual-core x86_64 CPU (VT-x / AMD-V), **4 GB RAM** *(limit Win98 guest RAM to **1–2 GB** on 4 GB hosts so Linux, Xorg, and VirGL have headroom)*, GPU with OpenGL/Mesa or NVIDIA drivers. Developed and tuned on a dual-core Celeron.
- **Windows 98 SE + Stage-3 Linux apps (Steam/Proton, Chromium, Discord):** **Quad-core+ CPU** and **8 GB+ RAM** *(16 GB recommended if running modern games + browser/Discord alongside a 3 GB Win98 guest)*.
- *Note: RAM allocated to Windows 98 SE stays dedicated to the guest for the duration of the session (not dynamically reclaimed by Linux).*

> **Media & Legal Note:** Microsoft Windows 98 SE is proprietary and is **not** included in this repository or any builds. Bring your own **original, unmodified Microsoft Windows 98 Second Edition Full** CD/ISO (Retail Full or bootable OEM Full — custom, slipstreamed, Upgrade, or First Edition ISOs are out of scope).

### Installing from the Release ISO (Recommended)

1. **Flash the Installer ISO:** Download `win98-debian-installer.iso` from [GitHub Releases](../../releases) (hybrid BIOS + UEFI) and write it to a USB drive with **Ventoy**, **Rufus**, **BalenaEtcher**, or `dd`:
   ```bash
   sudo dd if=win98-debian-installer.iso of=/dev/sdX bs=4M status=progress oflag=sync
   ```
   *(Uses Debian 13 `netinst` under the hood — connect Ethernet or Wi-Fi during setup so Debian runtime packages and AMD/Intel/NVIDIA GPU firmware/drivers can install cleanly.)*

2. **Prepare your Windows 98 SE ISO (or real CD-ROM):**
   - **USB / Drive ISO (Recommended):** Copy your `win98se.iso` (or an existing VirtIO `.qcow2`) onto any `FAT32`, `exFAT`, `NTFS`, or `ext4` USB drive — either in the **root folder** or inside `/win98/`, `/Win98/`, `/ISOs/`, `/isos/`, or `/ISO/`. The installer automatically scans attached drives and lists every matching `.iso` / `.qcow2` for you to pick.
     - *Ventoy tip:* You can drop `win98-debian-installer.iso` and `win98se.iso` side-by-side on the same Ventoy USB stick — the wizard auto-detects your Win98 ISO and ignores the Debian installer ISO.
     - You can also enter an `http://` / `https://` URL, or choose **Skip for now** and stage your ISO after reboot with `sudo win98-ctl install-win98 /path/to/win98se.iso`.
   - **Physical Windows 98 SE CD-ROM (`/dev/sr0`):** The installer automatically detects connected optical drives and reads the exact ISO9660 volume length. **Be mindful of 25+ year old optical media** — scratched, degraded, or disc-rotted 1998 CDs can stall or fail mid-read. Ripping your CD to a verified `.iso` on another machine first is faster and far more reliable.

3. **Run the Installer & First Boot:**
   - Boot the USB drive on your target machine and select **Graphical install (Win98SE)** (or Text).
   - Complete the standard Debian 13 prompts (locale, network, user account, disk partitioning — **install on a dedicated drive/system**).
   - At the end of Debian setup, the **98-Forever Appliance Wizard** launches automatically: pick your virtual disk size (default `32G`), select your Windows 98 SE ISO / CD / `.qcow2`, RAM (`512 MB` safe default for Setup; raised up to `3072 MB` after `patcher9x`), GPU option (NVIDIA is auto-detected; AMD/Intel Mesa + firmware are installed automatically), and MIT `patcher9x`.
   - Reboot → **CIRNO-9 BIOS** runs → Windows 98 SE **Setup Mode** starts automatically with `C:\WIN98\` and `C:\DRIVERS\` pre-staged.
     - *Note on Setup Mode:* Windows 98 SE Setup intentionally runs under **legacy emulation** (standard VGA, BIOS/real-mode disk I/O, PS/2 mouse, `512 MB` safe RAM) because the 1998 installer only ships with legacy drivers. Setup will look low-res and feel slower than normal — once you reach the Win98 desktop, point the hardware wizard prompts to `C:\DRIVERS\` (**update the VirtIO video driver `viogpu9` first** — this immediately gets you off legacy VGA and greatly improves responsiveness for the rest of the driver installs) and run `C:\DRIVERS\VIRTIO98.EXE` (or `sudo win98-ctl finish-install` from `Ctrl+Alt+F2` / SSH) to seal your Golden backup and switch to full-speed Pure-VirtIO + Stage-3 GPU acceleration.
     - *Note on the VirtIO Network Driver (`vionet9`):* When Windows 98 SE prompts to insert the CD-ROM / driver disk during network driver installation, just point it back to `C:\DRIVERS\` (or `C:\WIN98\` if it asks for a stock Windows 98 SE file).

### Installing on an Existing Debian 13 Host or Building from Source

Install the prebuilt `.deb` from [GitHub Releases](../../releases) onto an existing Debian 13 (`trixie`) host:

```bash
sudo apt install ./win98-virtio-appliance_*_amd64.deb
sudo win98-ctl install-win98 /path/to/win98se.iso   # or: sudo win98-ctl install-win98 cdrom
```

Or build everything from source (guest drivers, `.deb`, and Installer ISO):

```bash
# 1. Build all open-source Win98 guest drivers & pack images/deploy.iso
./scripts/fetch-watcom.sh
make deploy-iso

# 2. Build Debian 13 ABI-matched .deb (Stage-3 compositor + CIRNO-9 BIOS + deploy.iso + MIT patcher9x)
make deb

# 3. Build bare-metal Debian 13 Installer ISO -> appliance/out/win98-debian-installer.iso
make installer-iso
```

### Updates & Crash Reporting

- **Updates:** `win98-ctl check-update` / `sudo win98-ctl update` (or via Win98 System Monitor tray menu / CIRNO-9 BIOS) — downloads SHA-256 verified GitHub Releases, takes an automatic Baka-Proof QCOW2 pre-update snapshot, stages updated Win98 guest drivers via `WININIT.INI`, and supports `sudo win98-ctl rollback`.
- **Crash / Bug Reports:** `win98-ctl bugreport --open` (or `--upload --qr` / CIRNO-9 BIOS `U` key / TTY1 recovery hold) — collects a privacy-scrubbed `.zip` to `L:\CrashReports\` and optionally generates a phone-scannable GitHub Issue QR code even when Windows 98 will not boot.

See [BUILDING.md](BUILDING.md), [ARCHITECTURE.md](ARCHITECTURE.md), and [appliance/README.md](appliance/README.md) for toolchain setup, Live USB builds, and host commands.

## Repository Layout

- `drivers/vioscsi9x/` — VirtIO-SCSI storage & ATAPI CD-ROM miniport (`vioscsi9.mpd`)
- `drivers/vionet9x/` — VirtIO-Net NDIS 4.0 driver (`vionet9.sys`)
- `drivers/viogpu9x/` — VirtIO-GPU 2D + DirectDraw + DX1–DX9.0c (`viogpudd.dll`), 3dfx Glide 2.x/3.x (`glide2x.dll`, `glide3x.dll`), and OpenGL 1.5 Hardware ICD (`viogpugl.dll`) + `viogpu9.vxd` / `viogpu9.drv`
- `drivers/viosnd9x/` — VirtIO-Sound driver (`viosnd9.vxd`, `viosnd9.drv`)
- `drivers/viofs9x/` — VirtIO-9P `IFSMgr` network filesystem driver (`viofs9.vxd`, mounts Linux home as `L:\`)
- `drivers/vmmous9x/` — Seamless absolute & raw 360° FPS mouse VxD/agent (`vmmous9.vxd`, `vmmous9d.exe`)
- `drivers/portal98/` — Stage-3 GPU compositor (`win98_compositor.c`), portal XWM (`portal_hostd.c`), Win98 portal/tray/system monitor/setup wizard (`portal98.c`, `tray98.c`, `virtio98.c`), `win98-fuse`, and NVIDIA 550 sync shims
- `appliance/` — Debian 13 micro-host runtime (`win98-session`, `win98-ctl`, `win98-prepare-disk`), **CIRNO-9 (`⑨-BIOS`)** (`appliance/bios/`), and installer/live ISO builders
- `game-patches/` — Optional clean-room Win98 SE compatibility shims & PE32 patchers for post-Win98 DX9 games (Touhou 12, 15, 20)
- `scripts/` — Build, staging, and runtime helper scripts
- `smoke-test/` — 512-byte x86 boot sector for KVM + VirtIO PCI + Port `0xE9` bring-up

## License

All code in this repository is original and released under the **MIT License** ([LICENSE](LICENSE)). See [NOTICE.md](NOTICE.md) for external third-party software notes.

## Disclaimer / Reality Check

As you might have noticed, this is AI-assisted. I'm not shying away from that. While I believe this could be the holy grail of pre-NT virtualization, this is still the culmination of one guy slightly over his head with an obsession — I offer no guarantees, no warranty, and it might not even install on your system.

Expect bugs from code that didn't exist 2 weeks ago when this was made public, and expect bugs from almost 30 years ago. As designed, this is a 28-year-old OS given the reins to control a lot of the underlying host; this presents unique security and stability implications. I believe this can be refined into a usable daily OS, but it's not there yet — please install on a separate system or drive.

I welcome contributions, ideas, and bug reports, but the SLA will ultimately be when I feel like it and get to it.

Explore this codebase as you like — break it, fork it, learn from it, or just run it. In the end, have fun as I did making it.
