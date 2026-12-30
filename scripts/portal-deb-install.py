#!/usr/bin/env python3
"""
/usr/local/bin/portal-deb-install - Seamless .deb Package Installer Launcher (#65)

Invoked automatically when a user double-clicks a .deb file inside Windows 98 SE
(via HKCR\\.deb -> PORTALOP.EXE -> portal-open) or clicks a downloaded .deb in a
Linux browser (Chromium -> xdg-open -> portal-open), or directly from the terminal.

Validates the Debian package archive and hands it to portal-trayd so the native
Windows 98 SE Setup Wizard opens with package info, Desktop shortcut checkbox,
Start Menu folder picker, live APT progress, and one-click Launch on Finish.
Falls back to an interactive terminal installer when run from a TTY without tray98.
"""
import os
import shutil
import socket
import subprocess
import sys
import urllib.parse

RUN_DIR = "/run/win98-appliance"
TRAY_SOCK = os.path.join(RUN_DIR, "portal-tray.sock")
STAGED_DEB = os.path.join(RUN_DIR, "pending-install.deb")


def _send_tray_cmd(cmd: str, timeout: float = 3.0) -> str | None:
    if not os.path.exists(TRAY_SOCK):
        return None
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(timeout)
            s.connect(TRAY_SOCK)
            s.sendall(cmd.encode("utf-8"))
            return s.recv(512).decode("utf-8", errors="replace").strip()
    except OSError:
        return None


def _normalize_path(raw: str) -> str:
    s = (raw or "").strip()
    if s.startswith("file://"):
        parsed = urllib.parse.urlparse(s)
        s = urllib.parse.unquote(parsed.path)
    return s


def _validate_deb(path: str) -> tuple[bool, str, str]:
    orig = _normalize_path(path)
    if not orig:
        return False, "", "No .deb package path specified."
    if not orig.lower().endswith(".deb"):
        return False, "", f"Not a .deb file: {orig}"
    if not os.path.exists(orig):
        return False, "", f"Package file not found: {orig}"
    real = os.path.realpath(orig)
    if not os.path.isfile(real):
        return False, "", f"Not a regular file: {orig}"
    try:
        with open(real, "rb") as f:
            magic = f.read(8)
        if magic != b"!<arch>\n":
            return False, "", f"Invalid Debian package archive (bad header): {os.path.basename(orig)}"
    except OSError as e:
        return False, "", f"Cannot read package file: {e}"
    return True, real, orig


def _tty_fallback_install(real_path: str) -> int:
    print(f"=== 98-Forever Debian Package Installer ===")
    p = subprocess.run(["dpkg-deb", "--info", real_path], text=True)
    if p.returncode != 0:
        print("ERROR: Failed to inspect .deb archive.", file=sys.stderr)
        return 1
    try:
        ans = input("\nInstall this package via Debian APT and sync Win98 shortcuts? [y/N]: ").strip().lower()
    except (EOFError, KeyboardInterrupt):
        return 1
    if ans not in ("y", "yes"):
        print("Cancelled.")
        return 0

    os.makedirs(RUN_DIR, exist_ok=True)
    tmp_stage = f"{STAGED_DEB}.tmp.{os.getpid()}"
    try:
        shutil.copyfile(real_path, tmp_stage)
        os.chmod(tmp_stage, 0o644)
        os.replace(tmp_stage, STAGED_DEB)
    except OSError as e:
        print(f"ERROR: Could not stage package: {e}", file=sys.stderr)
        try:
            os.unlink(tmp_stage)
        except OSError:
            pass
        return 1

    cmd = ["/usr/local/bin/win98-ctl", "install-staged-deb"]
    if os.geteuid() != 0:
        cmd = ["sudo", "-n"] + cmd
    rc = subprocess.call(cmd)
    if rc == 0 and os.path.isfile("/usr/local/bin/portal-appsync"):
        subprocess.call(["/usr/local/bin/portal-appsync", "--force"])
    return rc


def main(argv: list[str]) -> int:
    if len(argv) < 2 or argv[1] in ("-h", "--help"):
        print("Usage: portal-deb-install <package.deb>", file=sys.stderr)
        return 0 if len(argv) >= 2 else 2

    ok, real_path, orig_or_err = _validate_deb(argv[1])
    if not ok:
        print(f"[portal-deb-install] {orig_or_err}", file=sys.stderr)
        _send_tray_cmd(f"NOTIFY Package Setup\tCannot Open Package\t{orig_or_err[:180]}\n")
        return 1

    safe_real = real_path.replace("\t", " ").replace("\n", "")
    safe_orig = orig_or_err.replace("\t", " ").replace("\n", "")
    resp = _send_tray_cmd(f"DEB_OPEN {safe_real}\t{safe_orig}\n", timeout=4.0)
    if resp and resp.startswith("OK"):
        return 0

    if resp and "busy" in resp:
        print("[portal-deb-install] Another package installation is already in progress.", file=sys.stderr)
        return 1

    if sys.stdin.isatty() and sys.stdout.isatty():
        return _tty_fallback_install(real_path)

    if resp and "old_tray" in resp:
        _send_tray_cmd(
            "NOTIFY Package Setup\tSetup Wizard Requires Updated tray98.exe\t"
            "Update C:\\TOOLS\\TRAY98.EXE or install via Linux Terminal.\n"
        )
    else:
        print(f"[portal-deb-install] Win98 Setup Wizard unavailable ({resp or 'no tray daemon'}).", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
