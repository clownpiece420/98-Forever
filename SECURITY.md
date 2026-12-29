# Security Policy & Appliance Hardening Notes

## Default Security Posture (Public Builds)
- **No baked SSH keys or default root passwords:** Public builds produced by
  `appliance/build-installer-iso.sh`, `appliance/build-live-iso.sh`, and
  `appliance/build-appliance-image.sh` do **not** embed any SSH keys, disable SSH password authentication
  (`PasswordAuthentication no`, `PermitRootLogin prohibit-password`), and lock
  the `root` account unless explicitly overridden with `--ssh-pubkey`,
  `--admin-pass`, or `--dev-debug`.
- **Localhost-only host bridges:** `portal-hostd` (`127.0.0.1:9898`),
  `win98-fuse` (`127.0.0.1:9899`), `portal-trayd` (`127.0.0.1:9900`), and
  `win98-smb-bridge` (`127.0.0.1:4139`) bind strictly to `127.0.0.1`.
- **Ring-0 9P root protection:** `viofs9.vxd` (`L:\`) filters host dotfiles
  (`.ssh`, `.config`, `.local`, etc.) and VM disk images (`*.qcow2*`, `*.img`,
  `*.raw`) from the root directory listing.
- **Process privilege drop:** Linux portal apps spawned by `portal-hostd`
  clear ambient Linux capabilities (`PR_CAP_AMBIENT_CLEAR_ALL`) so user
  namespaces (`bwrap`, Steam `pressure-vessel`, Proton) run unprivileged.
- **Optional `C:\WINDOWS\SYSTEM` protection:** Set `WIN98_PROTECT_SYSTEM="1"`
  in `/etc/win98-appliance.conf` to mount Windows system folders read-only in
  `/mnt/win98/C`.

## Reporting Vulnerabilities
Please open a private security advisory on GitHub (or avoid posting live
credentials/exploit details publicly) for any host escape, privilege
escalation, or IPC boundary issue.
