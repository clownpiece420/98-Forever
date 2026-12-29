# Building from Source

## 1. Prerequisites

### Building Windows 98 SE Guest Drivers & Agents (on Linux x86_64)
- **MinGW-w64 (32-bit x86):** `gcc-mingw-w64-i686` (`i686-w64-mingw32-gcc`, `i686-w64-mingw32-windres`)
- **Open Watcom V2 (Linux x86_64):** required for 32-bit Ring-0 `.VXD` and 16-bit NE `.DRV` drivers (`viogpu9`, `viosnd9`, `viofs9`, `vmmous9`). Run:
  ```bash
  ./scripts/fetch-watcom.sh
  ```
- **Utilities:** `make`, `python3`, `xorriso`, `dosfstools`, `mtools` (optional, for `deploy.flp`)

### Building Debian 13 Linux Host Daemons & Compositor
Install the exact build dependencies on Debian 13 (`trixie`):
```bash
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  gcc make pkg-config libc6-dev \
  libwayland-bin wayland-protocols libwayland-dev \
  libegl-dev libgles-dev libglib2.0-dev libfuse3-dev \
  libx11-dev libxext-dev libxtst-dev libxfixes-dev \
  libxrender-dev libxrandr-dev libxi-dev libxcursor-dev \
  libdrm-dev libpng-dev zlib1g-dev libvulkan-dev
```

## 2. Build Commands

```bash
# Build ALL Windows 98 SE guest drivers & agents (MinGW + Open Watcom)
make guest-drivers

# Build ALL Debian 13 Linux host binaries (win98-compositor, portal-hostd,
# win98-fuse, cirno-bios, libwin98_nv550_sync.so, libVkLayer_win98_nv550_sync.so)
make host-daemons

# Build guest drivers and pack open-source images/deploy.iso
make deploy-iso

# Build optional clean-room Win98 SE game compatibility shims (game-patches/)
make game-patches

# Run syntax & public release hygiene checks
make check

# Clean all compiled artifacts
make clean
```

If Open Watcom is installed outside `./toolchain/watcom`, pass `WATCOM=/path/to/watcom`:
```bash
make guest-drivers WATCOM=/opt/watcom
```

## 3. Building the Debian Package, Bare-Metal Installer ISO, and Live USB ISO

Requires a Linux host with `mmdebstrap`, `xorriso`, `dpkg-deb`, `mksquashfs`, and `qemu-utils`:
```bash
# 1. Build the Debian 13 ABI-matched .deb package (includes Stage-3 stack + deploy.iso + MIT patcher9x)
sudo ./appliance/build-deb.sh --deploy-iso ./images/deploy.iso --with-patcher9x

# 2. Primary Bare-Metal Installer ISO (Official Debian 13 d-i + native Win98 debconf wizard)
./appliance/build-installer-iso.sh
# (Add --offline with sudo to bundle Debian 13 runtime .deb dependencies for air-gapped installs)

# 3. Zero-Touch Portable / Hardware-Test Live USB ISO (runs in RAM without touching internal SSDs)
sudo ./appliance/build-live-iso.sh --ssh-pubkey ~/.ssh/id_ed25519.pub

# 4. Personal Golden Live USB (embeds your own Win98SE qcow2 for portable testing)
sudo ./appliance/build-live-iso.sh \
  --disk /path/to/win98-golden.qcow2 \
  --ssh-pubkey ~/.ssh/id_ed25519.pub
```

## 4. Third-Party Win98 SE Setup Tools
- **`JHRobotics/patcher9x` (MIT License)** — fixes modern CPU/KVM TLB crashes, >2.1 GHz CPU speed limits, and integrates open-source `PATCHMEM` + `vmm4gfix` (>512 MB → 3 GB RAM). Automatically fetchable & SHA-256 verified via `./scripts/fetch-patcher9x.sh`, `build-deb.sh --with-patcher9x`, or inside the Debian Installer ISO.
- **DirectX 9.0c (December 2006 — `directx_dec2006_redist.exe`)** — optional Microsoft redistributable providing `d3d8.dll` and `d3d9.dll` for 3D games on `viogpudd.dll` (not bundled; bring your own copy or stage via `L:\shared\`). Stock Win98 SE `opengl32.dll` loads `viogpugl.dll` automatically with no extra runtime needed.
- **NUSB 3.6** — optional (not bundled and generally unnecessary since Linux mounts USB drives natively and shares files via `L:\`, while USB HID/gamepads work with stock Win98SE).
