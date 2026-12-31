# Windows 98 SE Pure-VirtIO Debian 13 Micro-Host Appliance

A minimal, hardware-agnostic **Debian 13 (`trixie`) Stable** micro-host that boots directly into **Windows 98 SE** in the foreground with **100% Pure VirtIO** guest drivers, a custom **Stage-3 Direct-Flip GLES3/Wayland GPU Compositor** (zero Linux WM/DE), and **CIRNO-9 (`⑨-BIOS`)** early-boot setup & snapshot management.

## Architecture

| Subsystem | Guest Driver / Agent (Win98SE) | Host Layer (Debian 13 Stable) |
|---|---|---|
| **Storage (HDD + CD-ROM)** | `vioscsi9.mpd` (VirtIO-SCSI, 155+ GiB & ATAPI CD) | QEMU `virtio-scsi-pci` → any NVMe / SATA / USB SSD + live ISO/CD |
| **Network** | `vionet9.sys` (NDIS 4.0) | QEMU `virtio-net-pci` → any Linux NIC / Wi-Fi |
| **2D + DX1–DX9.0c 3D** | `viogpu9.vxd` + `viogpu9.drv` + `viogpudd.dll` | QEMU `virtio-vga-gl` + VirGL 3D → AMD / Intel / NVIDIA |
| **3dfx Glide 2.x / 3.x** | `glide2x.dll` + `glide3x.dll` | `\\.\VIOGPU9` VirGL 3D + IVSHMEM `VBL9` VSync |
| **OpenGL 1.5 ICD** | `viogpugl.dll` (via stock `OPENGL32.DLL`) | `\\.\VIOGPU9` VirGL 3D + GPU gamma LUT + `VBL9` VSync |
| **Audio + Mixer** | `viosnd9.vxd` + `viosnd9.drv` (VirtIO-Sound) | PipeWire / WirePlumber + `win98-audio-sync` IVSHMEM |
| **Native 9P + FUSE3** | `viofs9.vxd` (`L:\`) + `win98bridge.exe` | QEMU `virtio-9p-pci` + `win98-fuse` (`/mnt/win98/C`) |
| **Mouse** | `vmmous9.vxd` + `vmmous9d.exe` | XInput2 `XI_RawMotion` + IVSHMEM 360° FPS mouselook |
| **Modern Linux Apps** | `portal98.exe` + `tray98.exe` (Tray + SysMon) + `portal_open.exe` | `win98-compositor` + `portal-hostd` + `portal-trayd` + `portal-appsync` |
| **Display & Early Boot** | Fullscreen Win98SE on `tty1` | `cirno-bios` (initramfs POST/Setup/Backups) → Bare Xorg Direct-Flip `win98-compositor` |

## Option 1 (Primary): Official Debian 13 Installer ISO (`d-i`)

Uses the genuine **Debian 13 (`trixie`) Installer** (Graphical & Text, full partitioning, LUKS/LVM, UEFI/BIOS, Wi-Fi, and locale/user setup) with a native `debconf` Win98 Appliance section for **guest disk size**, **Win98SE media** (auto-scanning attached USB/drives and physical CD/DVD drives — **original, unmodified Microsoft Windows 98 SE Full Retail or bootable OEM CDs/ISOs are supported**; custom/slipstreamed/Upgrade/FE ISOs are out of scope), **guest RAM**, **auto-detected NVIDIA driver**, **kiosk/headless mode**, and **MIT `patcher9x`**.

```bash
# 1. Build the Debian 13 ABI-matched .deb package (includes Stage-3 stack + CIRNO-9 BIOS + deploy.iso + MIT patcher9x):
sudo ./appliance/build-deb.sh --deploy-iso ./images/deploy.iso --with-patcher9x

# 2. Repack the official Debian 13 netinst ISO (~760 MB, hybrid BIOS + UEFI, Ventoy/Rufus/dd ready):
./appliance/build-installer-iso.sh

# Optional: add --offline to bundle Debian runtime .deb dependencies for air-gapped installs:
sudo ./appliance/build-installer-iso.sh --offline
```

On first boot after Debian finishes installing:
- **Where to stage your Windows 98 SE ISO:** Place `win98se.iso` (or an existing `.qcow2`) on any `FAT32`/`exFAT`/`NTFS`/`ext4` USB stick (in the root or `/win98/`, `/Win98/`, `/ISOs/`, `/isos/`, `/ISO/`) — including alongside `win98-debian-installer.iso` on the same Ventoy USB — or insert a physical Win98 SE CD-ROM *(note: 25+ year old optical media can be scratched or degraded; ripping to a verified `.iso` first is more reliable)*.
- If you provided a `win98se.iso` (or CD-ROM), the host boots straight into **Win98 SE Setup Mode** fullscreen (`512 MB` safe RAM, `C:\WIN98\` + `C:\DRIVERS\` pre-staged, `patcher9x-boot.ima` on `A:\`). Note that Setup Mode intentionally runs under **legacy emulation** (standard VGA, legacy BIOS/IDE disk path, PS/2 mouse) until Windows 98 finishes installing; once you reach the desktop, install the Pure-VirtIO drivers from `C:\DRIVERS\` (**update the VirtIO video driver `viogpu9` first** — it greatly improves responsiveness for the remaining driver installs), then run `C:\DRIVERS\VIRTIO98.EXE` (or `sudo win98-ctl finish-install`) to switch to full-speed Pure-VirtIO Stage-3. *(Tip for the VirtIO network driver: when Windows 98 asks for the CD-ROM / driver disk during `vionet9` install, just point it back to `C:\DRIVERS\`, or `C:\WIN98\` if it asks for a stock Win98 file.)*
- If you imported an existing VirtIO-ready `.qcow2`, it boots directly into Stage-3 Win98SE.

## Option 2: Zero-Touch Portable / Hardware-Test Live USB ISO

Boots Debian 13 + Win98SE entirely in RAM without touching internal SSDs — ideal for testing bare-metal GPUs (AMD/Intel/NVIDIA) on your main PC or carrying a personal `--disk` USB:

```bash
# Public BYO-Win98 Live USB (reuses the prebuilt .deb with zero recompilation):
sudo ./appliance/build-live-iso.sh --ssh-pubkey ~/.ssh/id_ed25519.pub

# Personal Golden Live USB (embeds your own Win98SE qcow2):
sudo ./appliance/build-live-iso.sh \
  --disk /path/to/win98-golden.qcow2 \
  --ssh-pubkey ~/.ssh/id_ed25519.pub
```

## Option 3: Install onto Any Existing Debian 13 Stable PC

```bash
# Fastest (from prebuilt .deb):
sudo apt install ./appliance/out/win98-virtio-appliance_*_amd64.deb

# Or compile from source on Debian 13:
sudo ./appliance/install-on-debian.sh --deploy-iso ./images/deploy.iso

# Then stage your Windows 98 SE ISO (uses WIN98_DISK_SIZE=32G by default):
sudo win98-ctl install-win98 /path/to/win98se.iso
```

## Option 4: Build a Direct-Flashable Hybrid Disk Image (`qcow2` / raw)

```bash
sudo ./appliance/build-appliance-image.sh \
  --disk /path/to/win98-golden.qcow2 \
  --deploy-iso ./images/deploy.iso \
  --ssh-pubkey ~/.ssh/id_ed25519.pub \
  --out ./appliance/out/win98-debian-appliance.qcow2
```

## Host Management (`Ctrl+Alt+F2` on `tty2` or SSH)

- `win98-ctl status` — show GPU driver/render node, Stage-3 status, audio stack, bridges, and LAN IP.
- `win98-ctl diag` — dump kernel, KVM, PCI GPU/NIC/audio, and recent `debugcon.log` / `session.log`.
- `win98-ctl mode <kiosk|headless|auto|persist|snapshot|gl-auto|gl-sw|gl-off|stage3-on|stage3-off>` — toggle modes.
- `win98-ctl install-win98 <win98se.iso|/dev/sr0|cdrom> [size]` — stage your Win98SE ISO or physical CD-ROM, pre-stage `C:\WIN98\` + `C:\DRIVERS\` + `C:\SETUP98.BAT` (zero `OAKCDROM.SYS` PIO), and boot Setup Mode with full VirtIO PCI topology.
- `win98-ctl finish-install` — leave Setup Mode, seal `win98-golden.qcow2.bak`, and start Pure-VirtIO Stage-3.
- `win98-ctl cd-insert <disc.iso|/dev/sr0|cdrom>` / `win98-ctl cd-eject` — live-swap ISOs or physical CDs into Win98SE's VirtIO-SCSI optical drive.
- `win98-ctl fetch-patcher9x` — download & SHA-256 verify MIT `JHRobotics/patcher9x` (CPU speed/TLB & >512 MB RAM fix).
- `win98-ctl enable-nvidia` — install Debian 13 proprietary NVIDIA driver + `nvidia-vaapi-driver` + low-latency Direct-Flip Xorg config.
- `win98-ctl usb-list` / `win98-ctl usb-attach <vid:pid>` — hot-plug host USB hardware into Win98SE.
- `win98-ctl sync-apps` — refresh Linux `.desktop` apps into the Windows 98 Start Menu.
- `win98-ctl reset-golden` — restore `win98.qcow2` cleanly from `win98-golden.qcow2.bak`.
- `win98-ctl check-update` / `sudo win98-ctl update` / `sudo win98-ctl rollback` — check GitHub Releases, apply SHA-256 verified host + Win98 guest driver updates with automatic QCOW2 pre-update snapshot, or roll back.
- `win98-ctl bugreport [--open | --upload --qr]` — collect a privacy-scrubbed crash bundle (`.zip` in `L:\CrashReports\`) and optionally open a pre-filled GitHub Issue or display a scannable phone QR code.
- `win98-ctl logs` — tail live Ring-0 Port `0xE9` driver logs and session output.
