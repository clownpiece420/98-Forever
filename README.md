# Windows 98 SE Pure-VirtIO & Debian 13 Micro-Host Appliance

Boot directly into **Windows 98 SE (`4.10.2222A`)** on modern bare-metal x86_64 hardware — backed by **100% custom Pure-VirtIO Windows 98 drivers** (Storage, Network, 2D + Native DirectX 1–8.1 VirGL 3D GPU, PipeWire-synced Audio, Native 9P Filesystem, Raw 360° FPS Mouse) and a **custom zero-WM/DE Linux Wayland/GLES3 GPU compositor** that seamlessly integrates modern Linux apps (Steam/Proton, Discord, Chromium, Falkon) straight into the native Windows 98 shell.

![Architecture Overview](docs/images/win98-architecture.png)

## Highlights

- **Pure-VirtIO Windows 98 SE Driver Suite (built from scratch, zero WDMSTUB):**
  - **Storage (`vioscsi9.mpd`):** Native VirtIO-SCSI `SCSIPORT` miniport (155+ GiB disks, `qsize=256/1024`).
  - **Network (`vionet9.sys`):** Native NDIS 4.0 VirtIO-Net NIC driver.
  - **2D + Native DX1–DX8.1 3D GPU (`viogpu9.vxd`, `viogpu9.drv`, `viogpudd.dll`):**
    - Up to **4K (3840×2160)** 8/16/32-bpp desktop + VirtIO hardware cursor (`cursorq`).
    - Authentic Microsoft `d3d8.dll` runs natively over our VirGL 3D HAL — **no DX8→DX9 wrapper DLLs**: hardware T&L, 16-stream `D3DVSD`, `vs_1_1` + `ps_1_0..1_4` bytecode-to-TGSI compilers, 8-stage multi-texturing, EMBM, cubemaps, 3D volume textures, 16× anisotropic filtering, zero-readback fullscreen 3D flip.
    - Verified on **3DMark2000 Pro (34,111)**, **3DMark2001 SE (38,184, 21/21 tests, Nature @ 562 FPS)**, **Touhou 7 (60.0 FPS locked)**, and **Halo: Combat Evolved**.
  - **Audio (`viosnd9.vxd`, `viosnd9.drv`):** VirtIO-Sound with bidirectional IVSHMEM PipeWire volume/mute/stereo-balance sync and real host sink enumeration inside native Win98 `SNDVOL32.EXE`.
  - **Filesystem (`viofs9.vxd` + `win98-fuse`):** Native Ring-0 `IFSMgr` VirtIO-9P drive `L:\` (lossless UTF-8 ↔ CP1252 aliasing) + live FUSE3 mount of Win98 `C:\` at `/mnt/win98/C` + cross-OS drag-and-drop (`CF_HDROP` ↔ `XDND v5`).
  - **Mouse (`vmmous9.vxd` + `vmmous9d.exe`):** Seamless absolute desktop pointer + raw unclamped `XI_RawMotion` 360° FPS mouselook over IVSHMEM.
- **Stage-3 Custom GPU Compositor (`win98-compositor` + `portal-hostd` + `portal98.exe`):**
  - **Zero Linux WM or DE:** Bare Xorg Direct-Flip fullscreen kiosk hosting our embedded Wayland server (`wl_compositor v5`, `zwp_linux_dmabuf_v1 v4`, `xwayland_shell_v1`, `wp_linux_drm_syncobj_v1`, `wp_viewporter`, `wp_tearing_control_v1`, `wl_seat v5`, `zwp_relative_pointer_v1`, `zwp_pointer_constraints_v1`).
  - **C1 Hybrid Compositing:** 1-fetch fullscreen game bypass (`prog_fs`), pixel-exact `128×128` dark low-luminance phase-key for windowed apps (0 ms Start Menu / Win98 Z-order), IVSHMEM v2 `SYSRGN` clip-rects + premultiplied `ARGB8888` alpha for popups/toasts, Staged Open, and 100 ms Tombstone Holds.
  - **Deep Win98 Shell Integration:** Unified 0-hop native Win98 cursors (865 pre-hashed Linux standard cursors mapped to Win98's live `HCURSOR` bitmaps + custom game cursors), full CSD (`_MOTIF_WM_HINTS` / `_NET_WM_MOVERESIZE`), in-process X11 clipboard (`CF_UNICODETEXT`/`CF_TEXT`/`CF_DIB` ↔ `UTF8_STRING`/`image/png` + `INCR`), `.desktop` → Win98 Start Menu auto-sync, native Win98 system tray (`StatusNotifierItem` + Wi-Fi Picker + PipeWire Switcher + USB passthrough + Host System Monitor), and `org.freedesktop.Notifications` → Win98 toasts.
  - **Vendor-Agnostic GPU Support:** All NVIDIA 550 implicit-sync workarounds are strictly runtime-gated; AMD (`amdgpu`/Mesa), Intel (`i915`/`xe`), and NVIDIA 555+ run native `wp_linux_drm_syncobj_v1` explicit sync.

| 4K Pure-VirtIO Desktop | 3DMark2001 SE Nature (562 FPS, Native DX8.1 VirGL HAL) | Stage-3 GPU Portal (6 Concurrent Apps @ 60 FPS) |
|---|---|---|
| ![4K Showcase](docs/images/win98-4k-showcase.png) | ![3DMark2001 SE Nature](docs/images/3dmark2001-nature-562fps.png) | ![Stage-3 Minecraft + Steam + Discord + Chromium](docs/images/win98-stage3-minecraft-gensokyo.png) |

---

## Quick Start

> **Media & Legal Note:** Microsoft Windows 98 SE is proprietary software and is **not** included in this repository or in public appliance ISOs. Bring your own **original, unmodified Microsoft Windows 98 Second Edition Full** media (Retail Full or bootable OEM Full CDs/ISOs — custom, slipstreamed, Upgrade, or First Edition ISOs are out of scope) or a pre-installed `win98.qcow2`.

### Option 1 (Primary): Bare-Metal Debian 13 Installer ISO (`d-i`)

Uses the official **Debian 13 (`trixie`) Installer** (Graphical & Text, standard partitioning/LUKS/LVM/Wi-Fi/UEFI+BIOS) with a native `debconf` Win98 Appliance screen for **guest disk size**, **Win98SE ISO / physical CD / `.qcow2`** (auto-scanning attached USB/drives and optical drives — retail or bootable CDs supported), **RAM**, **auto-detected NVIDIA driver**, **kiosk/headless mode**, and **MIT `patcher9x`**:

```bash
# 1. Build all open-source Win98 guest drivers & pack images/deploy.iso
./scripts/fetch-watcom.sh
make deploy-iso

# 2. Build the Debian 13 ABI-matched .deb (bundles Stage-3 stack + deploy.iso + MIT patcher9x)
make deb

# 3. Repack official Debian 13 netinst ISO -> appliance/out/win98-debian-installer.iso
make installer-iso
```

### Option 2: Zero-Touch Portable / Hardware-Test Live USB ISO

Boot on any PC (e.g., testing AMD/Intel/NVIDIA hardware on your main machine) completely in RAM without touching internal drives:

```bash
# Public BYO-Win98 Live USB (reuses the prebuilt .deb):
sudo ./appliance/build-live-iso.sh --ssh-pubkey ~/.ssh/id_ed25519.pub

# Personal Golden Live USB (embeds your own Win98SE qcow2):
sudo ./appliance/build-live-iso.sh \
  --disk /path/to/your-win98-golden.qcow2 \
  --ssh-pubkey ~/.ssh/id_ed25519.pub
```

### Option 3: Install onto an Existing Debian 13 (`trixie`) PC

```bash
sudo apt install ./appliance/out/win98-virtio-appliance_*_amd64.deb
sudo win98-ctl install-win98 /path/to/win98se.iso
```

See [BUILDING.md](BUILDING.md), [ARCHITECTURE.md](ARCHITECTURE.md), and [appliance/README.md](appliance/README.md) for full build instructions, toolchain setup, and host administration commands.

## Repository Layout

- `drivers/vioscsi9x/` — VirtIO-SCSI storage miniport (`vioscsi9.mpd`)
- `drivers/vionet9x/` — VirtIO-Net NDIS 4.0 driver (`vionet9.sys`)
- `drivers/viogpu9x/` — VirtIO-GPU 2D + DirectDraw + DX1–DX8.1 VirGL 3D HAL (`viogpu9.vxd`, `viogpu9.drv`, `viogpudd.dll`, `hostgpu.exe`, `shaked*.exe`)
- `drivers/viosnd9x/` — VirtIO-Sound + PipeWire bidirectional mixer (`viosnd9.vxd`, `viosnd9.drv`)
- `drivers/viofs9x/` — VirtIO-9P Ring-0 `IFSMgr` network drive `L:\` (`viofs9.vxd`)
- `drivers/vmmous9x/` — Seamless absolute & raw 360° FPS relative mouse VxD + agent (`vmmous9.vxd`, `vmmous9d.exe`)
- `drivers/portal98/` — Stage-3 compositor (`win98_compositor.c`), authoritative XWM (`portal_hostd.c`, `xwm_clipboard.c`), Win98 portal/tray/bridge agents (`portal98.c`, `tray98.c`, `win98bridge.c`, `portal_open.c`), FUSE3 host bridge (`win98_fuse.c`), and NVIDIA 550 sync shims
- `appliance/` — Debian 13 micro-host runtime (`win98-session`, `win98-ctl`), systemd unit, shared host builder (`lib/install-host-stack.sh`), and ISO/image/in-place installers
- `scripts/` — Host daemons (`portal-appsync.py`, `portal-trayd.py`, `portal-open.py`, `portal-xdg-openuri.py`, `win98-audio-sync.py`, `smb-bridge.sh`, `audio-bridge.py`) and QEMU lab helpers
- `smoke-test/` — 512-byte x86 boot sector for testing KVM + VirtIO PCI + Port `0xE9`

## License

All code in this repository is original and released under the **MIT License** ([LICENSE](LICENSE)). See [NOTICE.md](NOTICE.md) for external third-party software notes.
