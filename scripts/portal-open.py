#!/usr/bin/env python3
"""
/usr/local/bin/portal-open - Unified Cross-OS URI & Application Router (#39 & #22)

Routes URLs and files cleanly between Windows 98 SE and Linux Portal windows:
  1. Reuse-if-running: if a matching portal session (e.g. Chromium browser) is
     already active, opens the URL/file as a new tab in that running instance
     and raises/focuses its Win98 portal98.exe window (PMSG_RAISE).
  2. Spawn-new-window: if no matching portal session is running, asks Win98's
     win98bridge.exe (via /run/win98-appliance/win98-bridge.sock) to launch a
     fresh native Stage-3 GPU portal98.exe window!
  3. Linux -> Win98: native Windows executables/docs under /mnt/win98/C/...
     launch directly inside Windows 98 SE via ShellExecuteA!
  4. Bidirectional Win98 <-> Linux path translation including lossless
     ~uXXXXXXXX_<prefix>.<ext> Unicode alias decoding matching viofs9.vxd.
"""
import glob
import os
import re
import shutil
import socket
import sys
import urllib.parse

RUN_DIR = "/run/win98-appliance"
BRIDGE_SOCK = os.path.join(RUN_DIR, "win98-bridge.sock")
WIN98_C_MNT = "/mnt/win98/C"
WIN98_HOME = os.environ.get("WIN98_DATA_DIR") or os.path.expanduser("~") or "/var/lib/win98"
WIN98_SHARED = os.environ.get("PORTAL_SHARED_DIR", os.path.join(WIN98_HOME, "shared"))

WIN98_NATIVE_EXTS = {
    ".exe", ".com", ".bat", ".cmd", ".msi", ".hlp", ".chm", ".reg", ".lnk", ".scr"
}

VIDEO_EXTS = {".mp4", ".mkv", ".webm", ".avi", ".mov", ".m4v"}
AUDIO_EXTS = {".flac", ".ogg", ".opus", ".mp3", ".wav", ".m4a"}
WEB_VIEW_EXTS = {".html", ".htm", ".xhtml", ".pdf", ".webp", ".svg", ".png", ".jpg", ".jpeg", ".gif"}


def fnv1a_32(data: bytes) -> int:
    h = 2166136261
    for b in data:
        h ^= b
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def linux_name_alias_hash(name: str) -> str:
    return f"~u{fnv1a_32(name.encode('utf-8')):08x}_"


def resolve_viofs_component(parent_dir: str, comp: str) -> str:
    """Resolve a Win98 L:\\ component (case-insensitive or ~uXXXXXXXX alias) to real Linux UTF-8 name."""
    direct = os.path.join(parent_dir, comp)
    if os.path.exists(direct):
        return comp
    if not os.path.isdir(parent_dir):
        return comp
    cl = comp.lower()
    is_ualias = len(cl) >= 11 and cl.startswith("~u") and cl[10] == "_"
    try:
        entries = os.listdir(parent_dir)
    except OSError:
        return comp
    if is_ualias:
        prefix = cl[:11]
        for e in entries:
            if linux_name_alias_hash(e) == prefix:
                return e
    for e in entries:
        if e.lower() == cl:
            return e
    return comp


def resolve_viofs_path(base_dir: str, rel_parts: list[str]) -> str:
    cur = base_dir
    for p in rel_parts:
        if not p or p == ".":
            continue
        real = resolve_viofs_component(cur, p)
        cur = os.path.join(cur, real)
    return cur


def win98_to_linux_path(raw: str) -> str:
    """Translate Win98 C:\\, L:\\, \\\\LINUXHOST\\SHARED\\, \\\\VIOFS\\LINUX\\ -> Linux path."""
    s = raw.strip()
    if len(s) >= 2 and s[0] == '"' and s[-1] == '"':
        s = s[1:-1]
    sl = s.lower()
    if sl.startswith("c:\\") or sl == "c:":
        rest = s[3:] if len(s) > 3 else ""
        parts = [p for p in rest.replace("\\", "/").split("/") if p]
        return os.path.join(WIN98_C_MNT, *parts) if parts else WIN98_C_MNT
    if sl.startswith("l:\\") or sl == "l:":
        rest = s[3:] if len(s) > 3 else ""
        parts = [p for p in rest.replace("\\", "/").split("/") if p]
        return resolve_viofs_path(WIN98_HOME, parts)
    if sl.startswith("\\\\linuxhost\\shared\\") or sl == "\\\\linuxhost\\shared":
        rest = s[len("\\\\linuxhost\\shared"):].lstrip("\\")
        parts = [p for p in rest.replace("\\", "/").split("/") if p]
        return resolve_viofs_path(WIN98_SHARED, parts)
    if sl.startswith("\\\\viofs\\linux\\") or sl == "\\\\viofs\\linux":
        rest = s[len("\\\\viofs\\linux"):].lstrip("\\")
        parts = [p for p in rest.replace("\\", "/").split("/") if p]
        return resolve_viofs_path(WIN98_HOME, parts)
    return s


def linux_to_win98_c(path: str) -> str | None:
    norm = os.path.normpath(path)
    if norm == WIN98_C_MNT:
        return "C:\\"
    pref = WIN98_C_MNT + "/"
    if norm.startswith(pref):
        return "C:\\" + norm[len(pref):].replace("/", "\\")
    return None


def send_unix_cmd(sock_path: str, cmd: str, timeout: float = 3.0) -> str | None:
    if not os.path.exists(sock_path):
        return None
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(timeout)
            s.connect(sock_path)
            s.sendall(cmd.encode("utf-8"))
            data = s.recv(512)
            return data.decode("utf-8", errors="replace").strip()
    except OSError:
        return None


def find_running_portal_slot(want_app: str) -> str | None:
    for info_path in sorted(glob.glob(os.path.join(RUN_DIR, "portal-slot-*.info"))):
        kv = {}
        try:
            with open(info_path, "r", encoding="utf-8", errors="ignore") as f:
                for line in f:
                    if "=" in line:
                        k, v = line.strip().split("=", 1)
                        kv[k] = v
        except OSError:
            continue
        app = kv.get("app", "")
        pid = int(kv.get("pid", "0") or "0")
        if pid > 0 and not os.path.exists(f"/proc/{pid}"):
            continue
        if app == want_app:
            sock_path = info_path[:-5] + ".sock"
            if os.path.exists(sock_path):
                return sock_path
    return None


def pick_linux_app_for_target(target: str) -> tuple[str, str]:
    """Return (portal_app_name, normalized_arg) for a Linux path or URL."""
    tl = target.lower()
    if tl.startswith(("http://", "https://", "about:", "data:", "view-source:")):
        return ("browser", target)
    if tl.startswith("file://"):
        # Keep file:// URI for browser; decode path to inspect extension
        parsed = urllib.parse.urlparse(target)
        local_path = urllib.parse.unquote(parsed.path)
    else:
        local_path = target

    ext = os.path.splitext(local_path)[1].lower()
    if ext in VIDEO_EXTS or ext in AUDIO_EXTS:
        if shutil.which("mpv"):
            return ("exec mpv --force-window=yes", local_path)
        if shutil.which("vlc"):
            return ("exec vlc", local_path)
        # Chromium natively plays MP4/WebM/OGG/FLAC!
        return ("browser", "file://" + urllib.parse.quote(local_path))

    if ext in WEB_VIEW_EXTS:
        return ("browser", "file://" + urllib.parse.quote(local_path))

    if os.path.isdir(local_path):
        # Open directory in Chromium or Win98 Explorer if under C:\ / L:\
        return ("browser", "file://" + urllib.parse.quote(local_path))

    # Fallback: open local file in Chromium browser
    if local_path.startswith("/"):
        return ("browser", "file://" + urllib.parse.quote(local_path))
    return ("browser", target)


def main() -> int:
    args = sys.argv[1:]
    force_app = None
    force_win98 = False

    while args and args[0].startswith("--"):
        opt = args.pop(0)
        if opt == "--app" and args:
            force_app = args.pop(0)
        elif opt == "--win98":
            force_win98 = True
        elif opt == "--":
            break

    if not args:
        return 0

    raw = args[0].strip()
    if not raw:
        return 0

    # Decode Win98 paths (from portal_open.exe) or file:// URIs
    if raw.lower().startswith("file://"):
        local_check = urllib.parse.unquote(urllib.parse.urlparse(raw).path)
        target = raw
    else:
        translated = win98_to_linux_path(raw)
        local_check = translated
        target = translated

    # 1) Linux -> Win98 native app execution when targeting /mnt/win98/C/... native files
    if not force_app and local_check.startswith(WIN98_C_MNT):
        ext = os.path.splitext(local_check)[1].lower()
        if force_win98 or ext in WIN98_NATIVE_EXTS:
            win_path = linux_to_win98_c(local_check)
            if win_path:
                resp = send_unix_cmd(BRIDGE_SOCK, f"SHELL_EXEC {win_path}\t\t\n")
                if resp and resp.startswith("OK"):
                    return 0

    # 2) Determine target Linux portal app & normalized argument
    if force_app:
        app_name, open_arg = force_app, target
    else:
        app_name, open_arg = pick_linux_app_for_target(target)

    # 3) Reuse-if-running (e.g. open URL as new tab in active Chromium + PMSG_RAISE!)
    if app_name == "browser":
        slot_sock = find_running_portal_slot("browser")
        if slot_sock:
            resp = send_unix_cmd(slot_sock, f"OPEN_URL {open_arg}\n")
            if resp and resp.startswith("OK"):
                return 0

    # 4) Spawn a new native Win98 Stage-3 GPU portal98.exe window via win98bridge.exe!
    resp = send_unix_cmd(BRIDGE_SOCK, f"LAUNCH_PORTAL {app_name}\t{open_arg}\n")
    if resp and resp.startswith("OK"):
        return 0

    sys.stderr.write(f"[portal-open] Failed to route '{raw}' -> app='{app_name}' arg='{open_arg}' (resp={resp})\n")
    return 1


if __name__ == "__main__":
    sys.exit(main())
