# Third-Party Notices & Attributions

This repository contains 100% original open-source Windows 98 SE VirtIO
drivers, a custom Linux Wayland/GLES3 zero-copy compositor, and Debian 13
micro-host orchestration scripts (licensed under the MIT License in `LICENSE`).

## External Software Not Distributed Here
Public builds and this repository intentionally exclude all proprietary and
third-party redistributable binaries. Users supply their own copies when
installing Windows 98 SE:
- **Microsoft Windows 98 Second Edition (4.10.2222A)** retail installation media
- **Microsoft DirectX 9.0c (Dec 2006, Win98/Me)** runtime (`d3d8.dll`, `d3d9.dll`, etc.)
- **JHRobotics/patcher9x** (MIT License, https://github.com/JHRobotics/patcher9x — CPU speed/TLB & integrated open-source `PATCHMEM` / `vmm4gfix` >512 MB RAM patch; optionally fetched & SHA-256 verified by `scripts/fetch-patcher9x.sh` or `build-deb.sh --with-patcher9x`, not checked into git)
- **NUSB 3.6** (optional Windows 98 SE USB 2.0 mass-storage drivers)
- **QEMouse** (`qemouse.drv`, GPL-2.0, optional legacy Win16 mouse fallback;
  our native `vmmous9.vxd` + `vmmous9d.exe` handles absolute & raw 360° FPS
  mouselook directly)
- **Open Watcom V2** compiler toolchain (fetchable via `scripts/fetch-watcom.sh`)

## Architectural References
The Stage-3 compositor (`win98_compositor.c`), explicit sync merger, and
X11/Wayland portal bridge (`portal_hostd.c`, `xwm_clipboard.c`) follow
standard Wayland, ICCCM, EWMH, DRM syncobj, and Xwayland protocols, informed
by upstream public behavior in `wlroots`, `gamescope`, `picom`, `LookingGlass`,
`sommelier`, `xserver` (Xwayland), and `qemu`.
