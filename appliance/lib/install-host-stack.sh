#!/usr/bin/env bash
# appliance/lib/install-host-stack.sh
# Single source of truth for Debian 13 (Trixie) runtime/build packages,
# native compilation of all 5 Stage-3 host daemons/layers, and PipeWire/Xorg/Polkit tuning.
# Sourced by install-on-debian.sh, build-deb.sh, build-installer-iso.sh,
# build-live-iso.sh, and build-appliance-image.sh.

WIN98_APPLIANCE_VERSION="${WIN98_APPLIANCE_VERSION:-1.2.0}"

WIN98_RUNTIME_PKGS=(
  qemu-system-x86 qemu-system-gui qemu-system-modules-opengl qemu-utils
  libvirglrenderer1 libgl1-mesa-dri libegl-mesa0 mesa-vulkan-drivers mesa-utils
  mesa-va-drivers intel-media-va-driver vainfo
  xserver-xorg-core xserver-xorg-legacy xserver-xorg-input-libinput
  xserver-xorg-video-amdgpu xserver-xorg-video-ati
  xserver-xorg-video-nouveau xserver-xorg-video-fbdev xserver-xorg-video-vesa
  xinit x11-xserver-utils xwayland cage seatd xvfb
  libwayland-server0 libegl1 libgles2 libglib2.0-0t64
  libx11-6 libxext6 libxtst6 libxfixes3 libxrender1 libxrandr2 libxi6 libxcursor1
  libxcb1 libxcb-present0 libdrm2 libpng16-16t64 zlib1g libfuse3-4
  pipewire pipewire-pulse pipewire-alsa wireplumber alsa-utils
  xterm libvte-2.91-0 chromium adwaita-icon-theme
  fonts-dejavu-core fonts-noto-core fonts-noto-cjk fonts-noto-color-emoji
  samba socat novnc websockify python3 fuse3 xdg-utils librsvg2-2 libcairo2 usbutils
  cifs-utils nfs-common
  gnome-keyring dosfstools mtools xorriso cabextract
)

WIN98_BUILD_PKGS=(
  gcc make pkg-config libc6-dev
  libwayland-bin wayland-protocols libwayland-dev
  libegl-dev libgles-dev libglib2.0-dev libfuse3-dev
  libx11-dev libxext-dev libxtst-dev libxfixes-dev
  libxrender-dev libxrandr-dev libxi-dev libxcursor-dev
  libdrm-dev libpng-dev zlib1g-dev libvulkan-dev
)

win98_stage_host_sources() {
  local lab_root="$1"
  local dst_dir="$2"
  mkdir -p "${dst_dir}"
  cp \
    "${lab_root}/drivers/portal98/Makefile" \
    "${lab_root}/drivers/portal98/portal_proto.h" \
    "${lab_root}/drivers/portal98/stage3_ipc.h" \
    "${lab_root}/drivers/portal98/viotime_host.h" \
    "${lab_root}/drivers/portal98/bridge_proto.h" \
    "${lab_root}/drivers/portal98/portal_hostd.c" \
    "${lab_root}/drivers/portal98/xwm_clipboard.h" \
    "${lab_root}/drivers/portal98/xwm_clipboard.c" \
    "${lab_root}/drivers/portal98/win98_compositor.c" \
    "${lab_root}/drivers/portal98/wl_syncobj_merger.h" \
    "${lab_root}/drivers/portal98/wl_syncobj_merger.c" \
    "${lab_root}/drivers/portal98/wl_seat_cursor_cache.h" \
    "${lab_root}/drivers/portal98/wl_seat_cursor_cache.c" \
    "${lab_root}/drivers/portal98/nv550_sync_shim.c" \
    "${lab_root}/drivers/portal98/vk_nv550_sync_layer.c" \
    "${lab_root}/drivers/portal98/VkLayer_win98_nv550_sync.json" \
    "${lab_root}/drivers/portal98/win98_fuse.c" \
    "${dst_dir}/"
  mkdir -p "${dst_dir}/bios"
  cp \
    "${lab_root}/appliance/bios/Makefile" \
    "${lab_root}/appliance/bios/bios_schema.h" \
    "${lab_root}/appliance/bios/bios_config.c" \
    "${lab_root}/appliance/bios/bios_sysinfo.h" \
    "${lab_root}/appliance/bios/bios_sysinfo.c" \
    "${lab_root}/appliance/bios/bios_backup.h" \
    "${lab_root}/appliance/bios/bios_backup.c" \
    "${lab_root}/appliance/bios/bios_logs.h" \
    "${lab_root}/appliance/bios/bios_logs.c" \
    "${lab_root}/appliance/bios/bios_ui.h" \
    "${lab_root}/appliance/bios/bios_ui.c" \
    "${lab_root}/appliance/bios/bios_vga.h" \
    "${lab_root}/appliance/bios/bios_vga.c" \
    "${lab_root}/appliance/bios/bios_io.h" \
    "${lab_root}/appliance/bios/bios_io.c" \
    "${lab_root}/appliance/bios/bios_assets.h" \
    "${lab_root}/appliance/bios/cirno_bios_main.c" \
    "${dst_dir}/bios/"
}

win98_install_host_scripts() {
  local lab_root="$1"
  local rootfs="$2"
  local keep_existing_conf="${3:-0}"

  mkdir -p "${rootfs}/usr/local/bin" "${rootfs}/usr/local/share/win98-appliance" \
           "${rootfs}/usr/share/win98-appliance" \
           "${rootfs}/usr/share/themes/Win98-Classic/gtk-3.0" \
           "${rootfs}/etc/fonts" "${rootfs}/etc/win98-appliance" \
           "${rootfs}/etc/systemd/system" "${rootfs}/usr/share/doc/win98-appliance" \
           "${rootfs}/etc/initramfs-tools/hooks" "${rootfs}/etc/initramfs-tools/scripts/init-top"

  install -m 0755 "${lab_root}/scripts/portal-open.py"               "${rootfs}/usr/local/bin/portal-open"
  install -m 0755 "${lab_root}/scripts/portal-term.py"               "${rootfs}/usr/local/bin/portal-term"
  install -m 0755 "${lab_root}/scripts/portal-deb-install.py"        "${rootfs}/usr/local/bin/portal-deb-install"
  install -m 0755 "${lab_root}/scripts/xdg-open"                     "${rootfs}/usr/local/bin/xdg-open"
  install -m 0755 "${lab_root}/scripts/portal-xdg-openuri.py"        "${rootfs}/usr/local/bin/portal-xdg-openuri"
  install -m 0755 "${lab_root}/scripts/portal-appsync.py"            "${rootfs}/usr/local/bin/portal-appsync"
  if [[ -f "${lab_root}/drivers/portal98/portal_open.exe" ]]; then
    install -m 0644 "${lab_root}/drivers/portal98/portal_open.exe"   "${rootfs}/usr/local/share/win98-appliance/portal_open.exe"
  fi
  install -m 0755 "${lab_root}/scripts/portal-trayd.py"              "${rootfs}/usr/local/bin/portal-trayd"
  install -m 0755 "${lab_root}/scripts/portal-filecmd.py"            "${rootfs}/usr/local/bin/portal-filecmd"
  install -m 0755 "${lab_root}/scripts/smb-bridge.sh"                "${rootfs}/usr/local/bin/win98-smb-bridge"
  install -m 0755 "${lab_root}/scripts/audio-bridge.py"              "${rootfs}/usr/local/bin/win98-audio-bridge"
  install -m 0755 "${lab_root}/scripts/win98-audio-sync.py"          "${rootfs}/usr/local/bin/win98-audio-sync"
  install -m 0755 "${lab_root}/scripts/win98-kiosk-fullscreen.py"    "${rootfs}/usr/local/bin/win98-kiosk-fullscreen"
  install -m 0755 "${lab_root}/scripts/win98-portal-test.py"         "${rootfs}/usr/local/bin/win98-portal-test"
  install -m 0755 "${lab_root}/scripts/win98-setup-ctl.py"           "${rootfs}/usr/local/bin/win98-setup-ctl"
  install -m 0755 "${lab_root}/scripts/win98-crash-report.py"        "${rootfs}/usr/local/bin/win98-crash-report"
  install -m 0755 "${lab_root}/scripts/win98-updater.py"             "${rootfs}/usr/local/bin/win98-updater"
  printf '%s\n' "${WIN98_APPLIANCE_VERSION}" > "${rootfs}/usr/share/win98-appliance/VERSION"
  chmod 0644 "${rootfs}/usr/share/win98-appliance/VERSION"
  install -m 0755 "${lab_root}/appliance/bin/cirno-bios-boot"        "${rootfs}/usr/local/bin/cirno-bios-boot"
  install -m 0755 "${lab_root}/appliance/bin/win98-session"          "${rootfs}/usr/local/bin/win98-session"
  install -m 0755 "${lab_root}/appliance/bin/win98-ctl"              "${rootfs}/usr/local/bin/win98-ctl"
  install -m 0755 "${lab_root}/appliance/bin/win98-prepare-disk"     "${rootfs}/usr/local/bin/win98-prepare-disk"
  install -m 0755 "${lab_root}/appliance/bin/discord-portal"         "${rootfs}/usr/local/bin/discord-portal"
  install -m 0644 "${lab_root}/appliance/config/fonts-local.conf"    "${rootfs}/etc/fonts/local.conf"
  install -m 0644 "${lab_root}/appliance/config/win98-classic-gtk.css" "${rootfs}/usr/share/themes/Win98-Classic/gtk-3.0/gtk.css"
  install -m 0644 "${lab_root}/appliance/systemd/cirno-bios.service" "${rootfs}/etc/systemd/system/cirno-bios.service"
  install -m 0644 "${lab_root}/appliance/systemd/win98-appliance.service" "${rootfs}/etc/systemd/system/win98-appliance.service"
  install -m 0755 "${lab_root}/appliance/initramfs/cirno-bios-hook"  "${rootfs}/etc/initramfs-tools/hooks/cirno-bios"
  install -m 0755 "${lab_root}/appliance/initramfs/cirno-bios-top"   "${rootfs}/etc/initramfs-tools/scripts/init-top/cirno-bios"
  install -m 0644 "${lab_root}/appliance/README.md"                  "${rootfs}/usr/share/doc/win98-appliance/README.md" 2>/dev/null || true

  if [[ "${keep_existing_conf}" != "1" || ! -f "${rootfs}/etc/win98-appliance.conf" ]]; then
    install -m 0644 "${lab_root}/appliance/config/win98-appliance.conf" "${rootfs}/etc/win98-appliance.conf"
  fi
}

win98_install_host_tuning() {
  local rootfs="$1"

  mkdir -p "${rootfs}/etc/security/limits.d" \
           "${rootfs}/etc/pipewire/pipewire.conf.d" \
           "${rootfs}/etc/pipewire/pipewire-pulse.conf.d" \
           "${rootfs}/etc/systemd/user/pipewire.service.d" \
           "${rootfs}/etc/systemd/user/pipewire-pulse.service.d" \
           "${rootfs}/etc/X11/xorg.conf.d" \
           "${rootfs}/etc/polkit-1/rules.d" \
           "${rootfs}/etc/tmpfiles.d"

  cat > "${rootfs}/etc/security/limits.d/99-win98-audio.conf" <<'EOF'
@audio  -   rtprio   95
@audio  -   nice    -19
@audio  -   memlock  unlimited
EOF

  for svc in pipewire pipewire-pulse; do
    cat > "${rootfs}/etc/systemd/user/${svc}.service.d/10-win98-rt.conf" <<'EOF'
[Service]
LimitRTPRIO=95
LimitNICE=-19
LimitMEMLOCK=infinity
EOF
  done

  cat > "${rootfs}/etc/pipewire/pipewire.conf.d/10-win98-smooth.conf" <<'EOF'
context.properties = {
    default.clock.rate        = 48000
    default.clock.quantum     = 512
    default.clock.min-quantum = 256
    default.clock.max-quantum = 2048
}
EOF

  cat > "${rootfs}/etc/pipewire/pipewire-pulse.conf.d/10-win98-smooth.conf" <<'EOF'
pulse.properties = {
    pulse.min.req     = 512/48000
    pulse.default.req = 512/48000
    pulse.min.quantum = 256/48000
}
EOF

  # Strictly matched to nvidia-drm so AMD (amdgpu) and Intel (i915/xe) ignore it cleanly
  cat > "${rootfs}/etc/X11/xorg.conf.d/20-win98-nvidia-lowlat.conf" <<'EOF'
Section "OutputClass"
    Identifier "win98-nvidia-lowlat"
    MatchDriver "nvidia-drm"
    Driver "nvidia"
    Option "TripleBuffer" "off"
    Option "NoFlip" "false"
EndSection
EOF

  # Strictly matched to amdgpu so NVIDIA and Intel (modesetting) ignore it cleanly:
  # disables TearFree shadow-buffer copy and forces DRI3 + KMS PageFlip for minimum latency.
  cat > "${rootfs}/etc/X11/xorg.conf.d/20-win98-amdgpu-lowlat.conf" <<'EOF'
Section "OutputClass"
    Identifier "win98-amdgpu-lowlat"
    MatchDriver "amdgpu"
    Driver "amdgpu"
    Option "TearFree" "false"
    Option "EnablePageFlip" "true"
    Option "DRI" "3"
EndSection
EOF

  # Default physical pointer devices (mice/trackballs, not touchpads) to flat 1:1
  # tracking so high-DPI / high-polling mice don't suffer libinput adaptive accel drift.
  cat > "${rootfs}/etc/X11/xorg.conf.d/50-win98-mouse-flat.conf" <<'EOF'
Section "InputClass"
    Identifier "win98-mouse-flat"
    MatchIsPointer "on"
    MatchDevicePath "/dev/input/event*"
    Driver "libinput"
    Option "AccelProfile" "flat"
EndSection
EOF

  cat > "${rootfs}/etc/polkit-1/rules.d/49-win98-poweroff.rules" <<'EOF'
polkit.addRule(function(action, subject) {
    if ((action.id == "org.freedesktop.login1.power-off" ||
         action.id == "org.freedesktop.login1.power-off-multiple-sessions") &&
        (subject.user == "win98" || subject.isInGroup("win98"))) {
        return polkit.Result.YES;
    }
});
EOF

  # Enable dynamic 2 MB Huge Pages (zero static RAM reservation!) for QEMU's
  # memory-backend-memfd (hugetlb=on,prealloc=on) and shmem/displaysurface THP.
  # Shrinks 3 GB Win98 KVM EPT table from 768,000 x 4 KB -> 1,536 x 2 MB (512x less TLB pressure).
  cat > "${rootfs}/etc/tmpfiles.d/win98-hugepages.conf" <<'EOF'
w /sys/kernel/mm/transparent_hugepage/shmem_enabled - - - - within_size
w /sys/kernel/mm/hugepages/hugepages-2048kB/nr_overcommit_hugepages - - - - 2048
EOF

  mkdir -p "${rootfs}/etc/sysctl.d" "${rootfs}/etc/X11" "${rootfs}/etc/modprobe.d"
  cat > "${rootfs}/etc/sysctl.d/99-win98-userns.conf" <<'EOF'
# Allow unprivileged user namespaces for Steam/Proton/Chromium/Electron sandboxes
kernel.unprivileged_userns_clone = 1
EOF

  cat > "${rootfs}/etc/X11/Xwrapper.config" <<'EOF'
allowed_users=anybody
needs_root_rights=auto
EOF

  cat > "${rootfs}/etc/modprobe.d/nvidia-modeset.conf" <<'EOF'
options nvidia-drm modeset=1 fbdev=1
EOF
}

win98_deb_depends_csv() {
  local IFS=,
  echo "${WIN98_RUNTIME_PKGS[*]}" | sed 's/,/, /g'
}

win98_build_and_install_daemons() {
  local src_dir="$1"
  local do_strip="${2:-0}"
  local bios_dir="${3:-${src_dir}/bios}"

  make -C "${src_dir}" host
  if [[ -f "${bios_dir}/Makefile" ]]; then
    make -C "${bios_dir}" cirno-bios
  fi

  mkdir -p /usr/local/bin /usr/local/lib /usr/lib/x86_64-linux-gnu /usr/share/vulkan/implicit_layer.d
  install -m 0755 "${src_dir}/win98-compositor"               /usr/local/bin/win98-compositor
  install -m 0755 "${src_dir}/portal-hostd"                   /usr/local/bin/portal-hostd
  install -m 0755 "${src_dir}/win98-fuse"                     /usr/local/bin/win98-fuse
  if [[ -x "${bios_dir}/cirno-bios" ]]; then
    install -m 0755 "${bios_dir}/cirno-bios"                  /usr/local/bin/cirno-bios
  fi
  install -m 0755 "${src_dir}/libwin98_nv550_sync.so"         /usr/lib/x86_64-linux-gnu/libwin98_nv550_sync.so
  ln -sf /usr/lib/x86_64-linux-gnu/libwin98_nv550_sync.so     /usr/local/lib/libwin98_nv550_sync.so
  install -m 0755 "${src_dir}/libVkLayer_win98_nv550_sync.so" /usr/lib/x86_64-linux-gnu/libVkLayer_win98_nv550_sync.so
  install -m 0644 "${src_dir}/VkLayer_win98_nv550_sync.json"  /usr/share/vulkan/implicit_layer.d/VkLayer_win98_nv550_sync.json

  if [[ "${do_strip}" == "1" ]]; then
    strip \
      /usr/local/bin/win98-compositor \
      /usr/local/bin/portal-hostd \
      /usr/local/bin/win98-fuse \
      /usr/lib/x86_64-linux-gnu/libwin98_nv550_sync.so \
      /usr/lib/x86_64-linux-gnu/libVkLayer_win98_nv550_sync.so
    [[ -x /usr/local/bin/cirno-bios ]] && strip /usr/local/bin/cirno-bios || true
  fi
  ldconfig || true
}
