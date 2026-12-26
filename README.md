# 98-Forever

Boot directly into **Windows 98 SE (`4.10.2222A`)** on modern bare-metal x86_64 hardware — powered by a **100% custom Pure-VirtIO 1.0 Windows 98 driver suite** and a **zero-WM/DE Linux Wayland/GLES3 Stage-3 GPU compositor** that runs modern Linux apps (Steam/Proton, Chromium, Discord, Minecraft) natively inside the Windows 98 desktop.

| 3DMark2001 SE Nature (562 FPS Peak — Native DX8.1 VirGL HAL) | Stage-3 GPU Portal (Zero Linux WM/DE) |
|---|---|
| ![3DMark2001 SE Nature](docs/images/3dmark2001-nature-562fps.png) | ![Stage-3 GPU Portal](docs/images/win98-stage3-minecraft-gensokyo.png) |

---

## Key Technical Points

- **Fits on a single 1998 floppy disk (~1.26 MB uncompressed):** All 14 compiled Win98SE Ring-0/DirectX guest binaries (~772 KB) plus all 5 native Linux Stage-3 compositor/portal C binaries (~487 KB) — zero Electron, zero WDMSTUB, zero SciTech SNAP, zero legacy IDE/VGA/AC97/PCnet during runtime.
- **100% Pure-VirtIO Windows 98 SE Driver Stack (written from scratch):**
  - `vioscsi9.mpd` (20 KB) — Native VirtIO-SCSI `SCSIPORT` miniport (`qsize=256/1024`, 155+ GiB disks).
  - `viogpu9.vxd` + `viogpu9.drv` + `viogpudd.dll` (435 KB) — VirtIO-GPU 1.0 2D up to **4K (3840×2160)**, hardware `cursorq` (with automatic DIBENG software cursor fallback during setup), native **DirectX 1–8.1 VirGL 3D HAL** with **double-buffered async `SUBMIT_3D`/`PRESENT_3D`**, and a **Ring-0 Invariant-TSC `VTD` timer accelerator** (0-VMEXIT `RDTSC` `QueryPerformanceCounter` + 0.5 ms coalesced `timeGetTime`, cutting 3DMark KVM exits by **88%** alongside dynamic **2 MB Huge Pages** with zero host kernel/QEMU patches).
  - `vionet9.sys` (18 KB) — Native NDIS 4.0 VirtIO-Net NIC driver.
  - `viosnd9.vxd` + `viosnd9.drv` (23 KB) — Native VirtIO-Sound WaveOut/Mixer driver.
  - `vmmous9.vxd` + `vmmous9d.exe` (13 KB) — Seamless absolute desktop pointer + raw unclamped `XI_RawMotion` 360° FPS mouselook over IVSHMEM.
- **Zero Linux WM/DE — Custom Stage-3 GPU-to-GPU Compositor & Portal (`win98-compositor` + `portal-hostd` + `portal98.exe`):**
  - Sole X11 Direct-Flip kiosk client (`override_redirect=1`) hosting an embedded headless Wayland server (`wl_compositor v5`, `zwp_linux_dmabuf_v1 v4`, `xwayland_shell_v1`, `wp_linux_drm_syncobj_v1`, `wp_viewporter`, `wp_tearing_control_v1`, `wl_seat v5`, `zwp_relative_pointer_v1`, `zwp_pointer_constraints_v1`).
  - **C1 Hybrid GLES3 Pipeline:** 1-fetch fullscreen game bypass (`prog_fs`), pixel-exact `128×128` dark low-luminance phase-key for windowed portal apps (0 ms Start Menu / Win98 Z-order), IVSHMEM v2 `SYSRGN` clip-rects + premultiplied `ARGB8888` alpha for popups/toasts, Staged Open, and 100 ms Tombstone Holds.
  - **0-Hop Unified Native Cursors:** 865 pre-hashed Linux standard cursors mapped onto Win98's live `HCURSOR` bitmaps, while preserving custom game cursors natively.
  - **Vendor-Agnostic GPU Sync:** AMD (`amdgpu`), Intel (`i915`/`xe`), and NVIDIA 555+ use native `wp_linux_drm_syncobj_v1` explicit sync; NVIDIA 550 implicit-sync workarounds are strictly runtime-gated; 2D-only GPUs automatically fall back to Stage-2 IVSHMEM.
- **Automated Bare-Metal Debian 13 Installer:** Repacks official Debian 13 (`trixie`) `d-i` with a native `debconf` wizard, locally builds an ephemeral MS-DOS 7.10 Phase-1 boot floppy from the user's own Win98SE media over VirtIO-SCSI DMA, auto-hands off to IDE (`ESDI_506.PDR`) for Phase 2, and ships `VIRTIO98.EXE` for live verification, MIT `patcher9x` (up to 3 GB RAM), and Pure-VirtIO cutover.

---

## DirectX Support (`viogpu9x` -> VirGL 3D HAL)

Authentic Microsoft DirectX DLLs (`ddraw.dll`, `d3dim700.dll`, `d3d8.dll`) run directly on our native `viogpudd.dll` VirGL HAL — **no DX8→DX9 wrapper DLLs**.

| API | Features Implemented | Tested |
|---|---|---|
| **DirectDraw / DX1–6** | **11 / 15** (73%) | `ddtest`, `shakec`, `shaked3d` |
| **DirectX 7 (HW T&L)** | **14 / 16** (88%) | **3DMark2000**, `shakedb`, `shaked3d` |
| **DirectX 8 / 8.1** | **16 / 18** (89%) | **3DMark2001 SE**, **Halo CE**, **Touhou 7**, `shaked8` |
| **DirectX 9 / OpenGL** | **0** (Planned) | — |

<details>
<summary><b>DirectX feature checklist & remaining functions</b></summary>

#### DirectDraw & DirectX 1–6 (11 / 15)
- **Implemented (11):** `Blt32` (colorkey/stretch/`IDirectDrawClipper`), `Flip32`, `Lock32`, `WaitForVerticalBlank`, 8-bit `IDirectDrawPalette`, `DDIGammaRamp`, BT.601 YUV FourCC blits (`YUY2`/`UYVY`/`YV12`/`I420`/`IYUV`), legacy DX5/DX6 RS aliases (`WRAPU/V`, `BORDERCOLOR`, `MIPMAPLODBIAS`), `D3DFILL_POINT`, `COLORKEYBLENDENABLE` + `LASTPIXEL`, per-pixel Z/W table fog & pre-DP2 `ExecuteBuffer` path.
- **Left to implement (4):**
  - Hardware video overlays (`DDSCAPS_OVERLAY` / `UpdateOverlay32`)
  - Native W-buffer depth storage (`D3DPRASTERCAPS_WBUFFER`; currently Z-buffered with W-fog)
  - `D3DRENDERSTATE_STIPPLEDALPHA`
  - `D3DRENDERSTATE_EDGEANTIALIAS`

#### DirectX 7 — Hardware T&L (14 / 16)
- **Implemented (14):** GPU Hardware T&L (`vs_cache[256]` TGSI generator: 4-matrix skinning, 8 lights, Blinn-Phong specular, TexGen), 6 hardware user clip planes, persistent 64 MB VRAM static VB/IB pool, 8-stage multi-texturing, 6-face cubemaps, EMBM (`V8U8`/`L6V5U5`/`X8L8V8U8`), GPU RTT (2D/mipmapped/dynamic cubemap + `Z24S8`), `StateBlocks`, 16× anisotropic filtering, `DXT1`–`DXT5`, 8-bit palettized textures, `BORDER` + `MIPMAPLODBIAS`, `WRAP0..7`, zero-readback fullscreen 3D flip.
- **Left to implement (2):**
  - Hardware MSAA / FSAA (`D3DRS_MULTISAMPLEANTIALIAS`)
  - Hardware resource priority hints (`D3DDP2OP_SETPRIORITY`)
- **Benchmark:** **3DMark2000 Pro** — 34,111 3D marks (22/22 tests, 1024×768×16 HW T&L).

#### DirectX 8 / 8.1 — Native `d3d8.dll` HAL (16 / 18)
- **Implemented (16):** `GetDriverInfo2` (`D3DCAPS8`, 30+ `D3DFORMAT`s, uncapped `PRESENT_INTERVAL_IMMEDIATE`), 16 HW vertex streams (`D3DVSD_*`), 16/32-bit HW index buffers, native `vs_1_1` → TGSI compiler (all opcodes, 96 constants, `a0.x` relative indexing, `DCL`/`DEF`, clip planes), native `ps_1_0`..`ps_1_4` → TGSI compiler (co-issue, `phase`, `texbem`/`texm3x3*`/`texkill`/`texdepth`, 2,048-shader pool), HW point sprites (`MaxPointSize=64`), 16-matrix indexed vertex blending & tweening, 3D volume textures (`VOLUMEBLT`/`ADDDIRTYBOX`), `COLORWRITEENABLE`, `BLENDOP` (`ADD`/`SUB`/`REVSUB`/`MIN`/`MAX`), `MULTIPLYADD`/`LERP`/`D3DTA_TEMP`, `BUFFERBLT`, signed bump/normal formats (`Q8W8V8U8`/`V16U16`/`W11V11U10`), extended formats (`A2B10G10R10`/`G16R16`/`D15S1`/`D24X4S4`), `DDIGammaRamp`, zero-readback `D3DSWAPEFFECT_COPY` fullscreen present.
- **Left to implement (2):**
  - Higher-order surface tessellation (`D3DDP2OP_DRAWRECTPATCH`, `D3DDP2OP_DRAWTRIPATCH`, `D3DRS_PATCHSEGMENTS` / N-Patches — currently safely parsed and skipped)
  - Hardware MSAA (`D3DRS_MULTISAMPLEANTIALIAS`, `D3DRS_MULTISAMPLEMASK`)
- **Benchmarks & Games:** **3DMark2001 SE** — **49,000** 3D marks on a dual-core Celeron G5905 (21/21 tests, Nature @ 562+ FPS); **Halo CE**; **Touhou 7** (60.0 FPS locked).

#### DirectX 9 & OpenGL (Planned)
- **Left to implement:**
  - Native DirectX 9.0c DDI (`D3DGDI2_TYPE_GETD3DCAPS9`, `vs_2_0`/`vs_3_0`, `ps_2_0`/`ps_3_0`, MRT, occlusion queries `D3DDP2OP_CREATEQUERY`/`ISSUEQUERY`)
  - VirGL-backed Win98 `opengl32.dll` ICD

</details>

---

## Quick Start

> [!IMPORTANT]
> **Run on real hardware, not inside a VM:** Installing or running this inside another virtual machine is extremely painful due to legacy PIO emulation and nested VM exits. Best experienced on decently modern bare-metal x86_64 hardware with virtualization support (VT-x / AMD-V).

### Hardware Requirements
- **Windows 98 SE only:** Dual-core x86_64 CPU (VT-x / AMD-V), **4 GB RAM** *(limit Win98 guest RAM to **1–2 GB** on 4 GB hosts so Linux, Xorg, and VirGL have headroom)*, GPU with OpenGL/Mesa or NVIDIA drivers. Developed and tuned on a dual-core Celeron.
- **Windows 98 SE + Stage-3 Linux apps (Steam/Proton, Chromium, Discord):** **Quad-core+ CPU** and **8 GB+ RAM** *(16 GB recommended if running modern games + browser/Discord alongside a 3 GB Win98 guest)*.
- *Note: RAM allocated to Windows 98 SE stays dedicated to the guest for the duration of the session (not dynamically reclaimed by Linux).*

> **Media & Legal Note:** Microsoft Windows 98 SE is proprietary and is **not** included in this repository or any builds. Bring your own **original, unmodified Microsoft Windows 98 Second Edition Full** CD/ISO (Retail Full or bootable OEM Full — custom, slipstreamed, Upgrade, or First Edition ISOs are out of scope).

```bash
# 1. Build all open-source Win98 guest drivers & pack images/deploy.iso
./scripts/fetch-watcom.sh
make deploy-iso

# 2. Build Debian 13 ABI-matched .deb (Stage-3 compositor + deploy.iso + MIT patcher9x)
make deb

# 3. Build bare-metal Debian 13 Installer ISO -> appliance/out/win98-debian-installer.iso
make installer-iso
```

Or install onto an existing Debian 13 (`trixie`) host:

```bash
sudo apt install ./appliance/out/win98-virtio-appliance_*_amd64.deb
sudo win98-ctl install-win98 /path/to/win98se.iso
```

See [BUILDING.md](BUILDING.md), [ARCHITECTURE.md](ARCHITECTURE.md), and [appliance/README.md](appliance/README.md) for toolchain setup, Live USB builds, and host commands.

## Repository Layout

- `drivers/vioscsi9x/` — VirtIO-SCSI storage miniport (`vioscsi9.mpd`)
- `drivers/vionet9x/` — VirtIO-Net NDIS 4.0 driver (`vionet9.sys`)
- `drivers/viogpu9x/` — VirtIO-GPU 2D + DirectDraw + DX1–DX8.1 VirGL 3D HAL (`viogpu9.vxd`, `viogpu9.drv`, `viogpudd.dll`)
- `drivers/viosnd9x/` — VirtIO-Sound driver (`viosnd9.vxd`, `viosnd9.drv`)
- `drivers/vmmous9x/` — Seamless absolute & raw 360° FPS mouse VxD/agent (`vmmous9.vxd`, `vmmous9d.exe`)
- `drivers/portal98/` — Stage-3 GPU compositor (`win98_compositor.c`), portal XWM (`portal_hostd.c`), Win98 portal/setup wizard (`portal98.c`, `virtio98.c`), and NVIDIA 550 sync shims
- `appliance/` — Debian 13 micro-host runtime (`win98-session`, `win98-ctl`, `win98-prepare-disk`) and installer/live ISO builders
- `scripts/` — Build, staging, and runtime helper scripts
- `smoke-test/` — 512-byte x86 boot sector for KVM + VirtIO PCI + Port `0xE9` bring-up

## License

All code in this repository is original and released under the **MIT License** ([LICENSE](LICENSE)). See [NOTICE.md](NOTICE.md) for external third-party software notes.
