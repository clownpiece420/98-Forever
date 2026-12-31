#!/usr/bin/env python3
"""
/usr/local/bin/portal-open - Unified Bidirectional Cross-OS File & URI Router (#22 / #39)

Makes Windows 98 SE's live registry (HKCR, edited via stock Folder Options ->
File Types and auto-populated native Open With shims in C:\\TOOLS\\APPS\\) the
single source of truth for BOTH Windows 98 SE and Linux Stage-3 apps:

  1. Linux -> Win98 (Chromium/Discord/Steam/xdg-open/OpenURI):
     - Translates /mnt/win98/C/... -> C:\\... AND $WIN98_DATA_DIR/... -> L:\\...
       (with lossless viofs9.vxd ~uXXXXXXXX_<prefix>.<ext> Unicode aliasing).
     - --reveal / directories open native Windows 98 Explorer (L:\\ or C:\\).
     - Native Win98 executables (.exe/.com/.bat/.msi/.hlp/.chm/.reg/.lnk/.scr)
       launch directly inside Win98 SE from either C:\\ or L:\\!
     - Any other file queries live Win98 HKCR via QUERY_ASSOC over
       win98-bridge.sock:
         * Win98-native app (Winamp, Notepad, Paint, ...) -> SHELL_EXEC in Win98!
         * Linux app shim (C:\\TOOLS\\APPS\\<slug>.exe)    -> launches/reuses that
           exact Linux Stage-3 app directly (zero bounce / zero loop!).
         * PORTALOP.EXE (auto) -> routes via installed Linux MIME/ext handler.
         * Unassociated unknown file on C:\\/L:\\ -> pops Win98's native
           "Open With" dialog (already populated with Win98 + Linux apps!).
  2. Non-file URI schemes (http, https, steam, discord, magnet, mailto, ...):
     - Respects Win98 HKCR scheme overrides (e.g. custom browser or Win98 mailto/irc).
     - Reuses running Stage-3 browser slots (opens a new tab + raises Win98 window!)
       or running single-instance scheme apps (Steam, Discord, Firefox, etc.).
     - Resolves x-scheme-handler/<scheme> from installed Linux .desktop apps.
  3. Win98 -> Linux (PORTALOP.EXE & C:\\TOOLS\\APPS\\<slug>.exe shims):
     - Only accepts @app:<slug>\\t<target> / @win98\\t<target> when invoked with
       --from-win98 (set by portal-hostd on PMSG_OPEN_URI) and strictly requires
       <slug> to exist in apps-index.json / built-in allowlist.
     - Passes long/non-ASCII/special args via @argfile: so portal_hello_t's
       192-byte url field never truncates long Discord/OAuth/CDN URLs!
"""
import glob
import json
import mimetypes
import os
import re
import secrets
import shutil
import socket
import subprocess
import sys
import time
import urllib.parse

RUN_DIR = "/run/win98-appliance"
BRIDGE_SOCK = os.path.join(RUN_DIR, "win98-bridge.sock")
TRAY_SOCK = os.path.join(RUN_DIR, "portal-tray.sock")
HOST_DRIVES_JSON = os.path.join(RUN_DIR, "host-drives.json")
WIN98_C_MNT = os.environ.get("WIN98_C_MOUNT", "/mnt/win98/C")
WIN98_HOME = os.environ.get("WIN98_DATA_DIR") or os.path.expanduser("~") or "/var/lib/win98"
WIN98_SHARED = (
    os.environ.get("PORTAL_SHARED_DIR")
    or os.environ.get("WIN98_SHARED_DIR")
    or os.path.join(WIN98_HOME, "shared")
)
APPS_INDEX_PATHS = (
    os.path.join(RUN_DIR, "apps-index.json"),
    os.path.join(WIN98_HOME, ".config", "win98-portal", "apps-index.json"),
)

WIN98_NATIVE_EXTS = {
    ".exe", ".com", ".bat", ".cmd", ".msi", ".hlp", ".chm", ".reg", ".lnk", ".scr"
}
VIDEO_EXTS = {".mp4", ".mkv", ".webm", ".avi", ".mov", ".m4v", ".ts", ".flv"}
AUDIO_EXTS = {".flac", ".ogg", ".opus", ".mp3", ".wav", ".m4a", ".aac"}
WEB_VIEW_EXTS = {".html", ".htm", ".xhtml", ".pdf", ".webp", ".svg", ".png", ".jpg", ".jpeg", ".gif"}

CP1252_HI = frozenset({
    0x20AC, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030,
    0x0160, 0x2039, 0x0152, 0x017D, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
    0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x017E, 0x0178,
})
RESERVED_DOS_BASES = frozenset({
    "CON", "PRN", "AUX", "NUL",
    "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
    "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9",
})
DOS_SPECIAL_CHARS = frozenset("!#$%&'()-@^_`{}~")
BLOCKED_ROOT_EXTS = (".qcow2", ".qcow2.bak", ".vmdk", ".vdi", ".img", ".raw")
BROWSER_TOKENS = (
    "browser", "chromium", "chromium-browser", "falkon", "firefox", "firefox-esr",
    "brave", "brave-browser", "google-chrome", "vivaldi", "librewolf", "waterfox",
    "epiphany", "opera",
)
SINGLE_INSTANCE_TOKENS = (
    "steam", "discord", "discord-portal", "code", "vscodium", "qbittorrent",
    "transmission", "transmission-gtk", "thunderbird", "spotify", "telegram",
    "telegram-desktop", "slack", "element", "element-desktop",
)
PORTAL98_CLI_FLAG_PREFIXES = (
    "host=", "port=", "app=", "url=", "test=", "noshm", "nostage3", "@argfile:",
)


# =============================================================================
# Lossless Win98 <-> Linux Path Translation (matches viofs9.c bit-for-bit)
# =============================================================================
def fnv1a_32(data: bytes) -> int:
    h = 2166136261
    for b in data:
        h ^= b
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def linux_name_alias_hash(name: str) -> str:
    return f"~u{fnv1a_32(os.fsencode(name)):08x}_"


def _cp_is_cp1252_win_safe(cp: int) -> bool:
    if cp < 0x20 or cp == 0x7F:
        return False
    if cp in (ord("<"), ord(">"), ord(":"), ord('"'), ord("/"), ord("\\"), ord("|"), ord("?"), ord("*")):
        return False
    if cp <= 0x7E or (0xA0 <= cp <= 0xFF) or cp in CP1252_HI:
        return True
    return False


def _is_reserved_dos_name(name: str) -> bool:
    base = name.split(".", 1)[0].upper()
    return base in RESERVED_DOS_BASES


def _is_dos_char(ch: str) -> bool:
    return ("A" <= ch <= "Z") or ("0" <= ch <= "9") or (ch in DOS_SPECIAL_CHARS)


def _is_83_alias_shape(name: str) -> bool:
    """Matches viofs9.c:is_83_alias_shape (XXHHHH~1[.EXT])."""
    n = len(name)
    if n < 8 or n > 12 or (n > 8 and name[8] != ".") or name[6] != "~" or name[7] != "1":
        return False
    return all(c in "0123456789abcdefABCDEF" for c in name[2:6])


def _make_short_83(win_name: str) -> str:
    """Matches viofs9.c:make_short_83 for resolving 8.3 short paths on L:\\."""
    hx = "0123456789ABCDEF"
    h = 2166136261
    idot = len(win_name)
    for i, ch in enumerate(win_name):
        wc = ord(ch.upper()) if ("a" <= ch <= "z") else ord(ch)
        h = ((h ^ (wc & 0xFF)) * 16777619) & 0xFFFFFFFF
        h = ((h ^ ((wc >> 8) & 0xFF)) * 16777619) & 0xFFFFFFFF
        if ch == ".":
            idot = i
    h = (h ^ (h >> 16)) & 0xFFFF
    if idot == 0:
        idot = len(win_name)
    out = []
    for ch in win_name[:idot]:
        if len(out) >= 2:
            break
        if ch not in (" ", "."):
            u = ch.upper() if ("a" <= ch <= "z") else ch
            out.append(u if _is_dos_char(u) else "_")
    while len(out) < 2:
        out.append("_")
    out.extend([hx[(h >> 12) & 0xF], hx[(h >> 8) & 0xF], hx[(h >> 4) & 0xF], hx[h & 0xF], "~", "1"])
    cext = 0
    for ch in win_name[idot + 1:]:
        if cext >= 3:
            break
        if ch not in (" ", "."):
            if cext == 0:
                out.append(".")
            u = ch.upper() if ("a" <= ch <= "z") else ch
            out.append(u if _is_dos_char(u) else "_")
            cext += 1
    return "".join(out)


def linux_name_to_win98(name: str) -> str:
    """Deterministic Linux UTF-8/raw-bytes component -> Win98 viofs9.vxd name."""
    if name in ("", ".", ".."):
        return name
    raw = os.fsencode(name)
    safe = True
    try:
        dec = raw.decode("utf-8")
    except UnicodeDecodeError:
        dec = ""
        safe = False

    if safe:
        if (len(raw) > 220 or dec.endswith(".") or dec.endswith(" ")
                or _is_reserved_dos_name(dec)
                or (len(dec) >= 2 and dec[0] == "~" and dec[1] in ("u", "U"))):
            safe = False
        if safe:
            for ch in dec:
                if not _cp_is_cp1252_win_safe(ord(ch)):
                    safe = False
                    break
    if safe:
        return dec

    h = fnv1a_32(raw)
    dot = raw.rfind(b".")
    if dot <= 0 or dot == len(raw) - 1:
        dot = len(raw)
    has_ext = False
    if dot < len(raw) and (len(raw) - dot - 1) <= 12:
        ext_b = raw[dot + 1:]
        if all((65 <= c <= 90) or (97 <= c <= 122) or (48 <= c <= 57) or c in (45, 95) for c in ext_b):
            has_ext = True

    prefix = []
    for c in raw[:dot]:
        if len(prefix) >= 16:
            break
        if (65 <= c <= 90) or (97 <= c <= 122) or (48 <= c <= 57) or c in (45, 95):
            prefix.append(chr(c))
        elif c == 32 and prefix and prefix[-1] != "_":
            prefix.append("_")
    pstr = "".join(prefix) if prefix else "utf8"
    ext_s = "." + raw[dot + 1:].decode("ascii") if has_ext else ""
    return f"~u{h:08x}_{pstr}{ext_s}"


def resolve_viofs_component(parent_dir: str, comp: str) -> str:
    """Resolve a Win98 L:\\ component (LFN, ~uXXXXXXXX alias, or XXHHHH~1 8.3 alias) -> Linux name."""
    direct = os.path.join(parent_dir, comp)
    if os.path.exists(direct):
        return comp
    if not os.path.isdir(parent_dir):
        return comp
    cl = comp.lower()
    cu = comp.upper()
    is_ualias = len(cl) >= 11 and cl.startswith("~u") and cl[10] == "_"
    is_s83 = _is_83_alias_shape(comp)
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
    if is_s83:
        for e in entries:
            if _make_short_83(linux_name_to_win98(e)).upper() == cu:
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


def load_host_drives_map() -> dict[str, dict]:
    """Load active opt-in host-drive letter mappings written by portal-trayd."""
    try:
        with open(HOST_DRIVES_JSON, "r", encoding="utf-8") as f:
            data = json.load(f)
        if isinstance(data, dict):
            return data
    except Exception:
        pass
    return {}


def win98_to_linux_path(raw: str) -> str:
    """Translate Win98 C:\\, L:\\, opt-in M:\\..Z:\\, \\\\LINUXHOST\\SHARED\\, \\\\VIOFS\\* -> Linux path."""
    s = raw.strip()
    if len(s) >= 2 and s[0] == '"' and s[-1] == '"':
        s = s[1:-1]
    sl = s.lower().replace("/", "\\")
    if sl.startswith("c:\\") or sl == "c:":
        rest = s[3:] if len(s) > 3 else ""
        parts = [p for p in rest.replace("\\", "/").split("/") if p]
        return os.path.join(WIN98_C_MNT, *parts) if parts else WIN98_C_MNT
    if sl.startswith("l:\\") or sl == "l:":
        rest = s[3:] if len(s) > 3 else ""
        parts = [p for p in rest.replace("\\", "/").split("/") if p]
        return resolve_viofs_path(WIN98_HOME, parts)
    if len(sl) >= 2 and sl[1] == ":" and "e" <= sl[0] <= "z" and (len(sl) == 2 or sl[2] == "\\"):
        drv_key = sl[0].upper()
        hmap = load_host_drives_map()
        rec = hmap.get(drv_key)
        if isinstance(rec, dict):
            mp = str(rec.get("mountpoint", "")).strip()
            if mp and os.path.isdir(mp):
                rest = s[3:] if len(s) > 3 else ""
                parts = [p for p in rest.replace("\\", "/").split("/") if p]
                return resolve_viofs_path(mp, parts)
    if sl.startswith("\\\\linuxhost\\shared\\") or sl == "\\\\linuxhost\\shared":
        rest = s[len("\\\\linuxhost\\shared"):].lstrip("\\/")
        parts = [p for p in rest.replace("\\", "/").split("/") if p]
        return resolve_viofs_path(WIN98_SHARED, parts)
    if sl.startswith("\\\\viofs\\linux\\") or sl == "\\\\viofs\\linux":
        rest = s[len("\\\\viofs\\linux"):].lstrip("\\/")
        parts = [p for p in rest.replace("\\", "/").split("/") if p]
        return resolve_viofs_path(WIN98_HOME, parts)
    if sl.startswith("\\\\viofs\\drv_"):
        tail = s[len("\\\\viofs\\"):].replace("/", "\\")
        segs = [p for p in tail.split("\\") if p]
        if segs and segs[0].lower().startswith("drv_"):
            lbl = segs[0][4:]
            mp = os.path.join(WIN98_HOME, ".win98-drives", lbl)
            if lbl and os.path.isdir(mp):
                return resolve_viofs_path(mp, segs[1:])
    return s


def linux_to_win98_path(path: str) -> str | None:
    """Translate Linux /mnt/win98/C/... -> C:\\..., mounted host drives -> M:\\..., or $WIN98_DATA_DIR/... -> L:\\..."""
    if not path:
        return None
    norm = os.path.abspath(path)
    c_root = os.path.normpath(WIN98_C_MNT)
    if norm == c_root:
        return "C:\\"
    if norm.startswith(c_root + "/"):
        rel = norm[len(c_root) + 1:]
        return "C:\\" + rel.replace("/", "\\")

    # Check active opt-in host drives BEFORE WIN98_HOME (since mountpoints live in .win98-drives/)
    hmap = load_host_drives_map()
    for drv_letter, rec in sorted(hmap.items()):
        if not isinstance(rec, dict) or len(drv_letter) != 1:
            continue
        mp = os.path.normpath(str(rec.get("mountpoint", "")))
        if not mp or mp == "/":
            continue
        if norm == mp:
            return f"{drv_letter.upper()}:\\"
        if norm.startswith(mp + "/"):
            rel = norm[len(mp) + 1:]
            parts = [p for p in rel.split("/") if p]
            wparts = [linux_name_to_win98(p) for p in parts]
            return f"{drv_letter.upper()}:\\" + "\\".join(wparts)

    h_root = os.path.normpath(WIN98_HOME)
    if norm == h_root:
        return "L:\\"
    if norm.startswith(h_root + "/"):
        rel = norm[len(h_root) + 1:]
        parts = [p for p in rel.split("/") if p]
        if not parts:
            return "L:\\"
        # Respect viofs9.vxd root safety filter (root dotfiles & VM disk images are hidden from Win98)
        top = parts[0]
        if top.startswith(".") or top.lower().endswith(BLOCKED_ROOT_EXTS):
            return None
        wparts = [linux_name_to_win98(p) for p in parts]
        return "L:\\" + "\\".join(wparts)
    return None


# =============================================================================
# Bridge & Portal Slot IPC Helpers
# =============================================================================
def send_unix_cmd(sock_path: str, cmd: str, timeout: float = 3.0) -> str | None:
    if not os.path.exists(sock_path):
        return None
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(timeout)
            s.connect(sock_path)
            s.sendall(cmd.encode("utf-8"))
            chunks = []
            while True:
                data = s.recv(4096)
                if not data:
                    break
                chunks.append(data)
                if b"\n" in data and not cmd.startswith("REG_ASSOC "):
                    break
            return b"".join(chunks).decode("utf-8", errors="replace").strip()
    except OSError:
        return None


def query_win98_assoc(key: str) -> tuple[str, str] | None:
    """Query live Win98 HKCR open command for '.ext' or 'scheme' via win98-bridge.sock."""
    if not key or len(key) > 63 or "\\" in key or "/" in key:
        return None
    resp = send_unix_cmd(BRIDGE_SOCK, f"QUERY_ASSOC {key}\n", timeout=1.5)
    if not resp or not resp.startswith("OK "):
        return None
    body = resp[3:]
    if "\t" in body:
        pid, cmd = body.split("\t", 1)
    else:
        pid, cmd = "", body
    return (pid.strip(), cmd.strip())


def classify_win98_cmd(cmd: str) -> tuple[str, str | None]:
    """Classify a Win98 HKCR command string -> ('shim', slug) | ('portalop', None) | ('win98', cmd) | ('none', None)."""
    if not cmd or not cmd.strip():
        return ("none", None)
    m = re.search(r"\\tools\\apps\\([a-z0-9._-]+)\.exe", cmd, re.IGNORECASE)
    if m:
        return ("shim", m.group(1).lower())
    if "portalop.exe" in cmd.lower():
        ma = re.search(r"--app(?:=|\s+)[\"']?([a-z0-9._-]+)[\"']?", cmd, re.IGNORECASE)
        if ma:
            return ("shim", ma.group(1).lower())
        return ("portalop", None)
    return ("win98", cmd)


def load_apps_index() -> dict:
    for path in APPS_INDEX_PATHS:
        if os.path.isfile(path):
            try:
                with open(path, "r", encoding="utf-8") as f:
                    data = json.load(f)
                if isinstance(data, dict) and "apps" in data:
                    return data
            except Exception:
                pass
    return {"apps": []}


def steam_portal_cmd() -> str:
    """Resolve Steam launch command honoring CIRNO-9 BIOS WIN98_STEAM_CEF_GPU (auto|disable|hw)."""
    steam_bin = shutil.which("steam") or "/usr/games/steam"
    mode = (os.environ.get("WIN98_STEAM_CEF_GPU") or "auto").strip().lower()
    if mode == "hw":
        return f"exec {steam_bin}"
    if mode == "disable":
        return f"exec {steam_bin} -cef-disable-gpu-compositing"
    # Auto: disable CEF GPU compositing only on NVIDIA <=550 (when /sys/module/nvidia_drm exists
    # and driver version < 555); keep hardware CEF on AMD/Intel/NVIDIA 555+.
    disable_cef = False
    if os.path.isdir("/sys/module/nvidia_drm"):
        disable_cef = True
        try:
            with open("/sys/module/nvidia/version", encoding="utf-8", errors="ignore") as vf:
                ver_txt = vf.read().strip()
            maj = int(ver_txt.split(".", 1)[0])
            if maj >= 555:
                disable_cef = False
        except Exception:
            pass
    return f"exec {steam_bin} -cef-disable-gpu-compositing" if disable_cef else f"exec {steam_bin}"


def find_app_by_slug(index: dict, slug: str) -> dict | None:
    sl = slug.strip().lower()
    if not sl:
        return None
    for app in index.get("apps", []):
        if app.get("slug", "").lower() == sl or app.get("id", "").lower() == sl:
            return app
    if sl in ("browser", "chromium", "chromium-browser"):
        for app in index.get("apps", []):
            if app.get("portal_app") == "browser":
                return app
        return {"slug": "chromium", "portal_app": "browser", "is_browser": True}
    if sl in ("falkon", "org.kde.falkon"):
        return {"slug": "falkon", "portal_app": "falkon", "is_browser": True}
    if sl in ("term", "xterm"):
        return {"slug": "xterm", "portal_app": "term", "is_browser": False}
    if sl in ("discord", "discord-portal"):
        return {"slug": "discord", "portal_app": "exec discord-portal", "is_browser": False}
    if sl == "steam":
        return {"slug": "steam", "portal_app": steam_portal_cmd(), "is_browser": False}
    return None


def find_app_for_mime(index: dict, mime: str) -> dict | None:
    if not mime:
        return None
    ml = mime.strip().lower()
    browser_hit = None
    for app in index.get("apps", []):
        mimes = [m.lower() for m in app.get("mime_types", [])]
        if ml in mimes:
            if app.get("is_browser") and not ml.startswith("x-scheme-handler/http"):
                if browser_hit is None:
                    browser_hit = app
                continue
            return app
    return browser_hit


def _extract_cmd_tokens(text: str) -> set[str]:
    """Extract normalized executable basenames from a command string (word-boundary safe)."""
    out = set()
    for part in re.split(r"[\s\"']+", (text or "").strip().lower()):
        if not part or part.startswith("-") or "=" in part or part in ("exec", "env"):
            continue
        base = os.path.basename(part)
        if base:
            out.add(base)
    return out


def _app_matches_tokens(text: str, tokens: tuple[str, ...]) -> str | None:
    bases = _extract_cmd_tokens(text)
    for t in tokens:
        if t in bases:
            return t
    return None


def _iter_live_portal_slots() -> list[tuple[dict, str]]:
    out = []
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
        pid = int(kv.get("pid", "0") or "0")
        if pid > 0 and not os.path.exists(f"/proc/{pid}"):
            continue
        sock_path = info_path[:-5] + ".sock"
        if os.path.exists(sock_path):
            out.append((kv, sock_path))
    return out


def find_running_portal_slot(want_app: str, is_browser: bool = False,
                             browser_hint: str = "") -> str | None:
    """Only reuse running slots for browsers or known single-instance apps (never multi-instance mpv!)."""
    slots = _iter_live_portal_slots()
    wl = (want_app or "").strip().lower()
    bh = (browser_hint or "").strip().lower()

    # 1) Browsers: honor explicit browser family (chromium vs falkon vs firefox);
    #    generic "browser" reuses any running browser slot!
    if wl == "browser" or is_browser:
        want_fam = bh or _app_matches_tokens(wl, BROWSER_TOKENS) or ""
        if want_fam and want_fam != "browser":
            for kv, sock_path in slots:
                slot_b = kv.get("browser", "").strip().lower() if kv.get("app") == "browser" else ""
                toks = _extract_cmd_tokens(kv.get("app", "")) | _extract_cmd_tokens(kv.get("raw_app", ""))
                if slot_b == want_fam or want_fam in toks:
                    return sock_path
            # Explicit browser requested (e.g. chromium.exe or falkon.exe) -> do not hijack a different browser
            if bh or wl != "browser":
                return None
        # Generic default browser -> reuse any running browser slot
        for kv, sock_path in slots:
            if kv.get("app") == "browser" or _app_matches_tokens(kv.get("raw_app", ""), BROWSER_TOKENS):
                return sock_path
        return None

    # 2) Known single-instance apps (Steam, Discord, VS Code, qBittorrent, Thunderbird...)
    si_tok = _app_matches_tokens(wl, SINGLE_INSTANCE_TOKENS)
    if si_tok:
        for kv, sock_path in slots:
            toks = _extract_cmd_tokens(kv.get("app", "")) | _extract_cmd_tokens(kv.get("raw_app", ""))
            if si_tok in toks:
                return sock_path
    return None


def cleanup_stale_argfiles() -> None:
    now = time.time()
    for p in glob.glob(os.path.join(RUN_DIR, "arg-*.txt")):
        try:
            if now - os.path.getmtime(p) > 300.0:
                os.unlink(p)
        except OSError:
            pass


def encode_portal_arg(arg: str) -> str:
    """Keep LAUNCH_PORTAL args safe from Win98 quoting, portal98 flags & portal_hello_t's 192B limit."""
    if not arg:
        return ""
    al = arg.lower()
    raw_b = arg.encode("utf-8", errors="ignore")
    needs_file = (
        len(raw_b) > 160
        or any(b >= 0x80 or b < 0x20 for b in raw_b)
        or any(c in arg for c in ('"', "\n", "\r", "\t"))
        or any(al.startswith(p) for p in PORTAL98_CLI_FLAG_PREFIXES)
    )
    if not needs_file:
        return arg
    cleanup_stale_argfiles()
    fname = f"arg-{os.getpid()}-{secrets.token_hex(6)}.txt"
    fpath = os.path.join(RUN_DIR, fname)
    try:
        fd = os.open(fpath, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write(arg)
        return f"@argfile:{fpath}"
    except OSError:
        safe = re.sub(r'["\t\r\n]', "", arg)
        return safe[:180]


def launch_or_reuse_linux_app(portal_app: str, open_arg: str, is_browser: bool = False,
                              browser_hint: str = "") -> int:
    if open_arg:
        slot_sock = find_running_portal_slot(portal_app, is_browser=is_browser, browser_hint=browser_hint)
        if slot_sock:
            arg_b = open_arg.encode("utf-8", errors="ignore")
            use_file = (
                len(arg_b) >= 3500
                or "\n" in open_arg
                or "\r" in open_arg
                or open_arg.startswith("@argfile:")
            )
            arg_wire = encode_portal_arg(open_arg) if use_file else open_arg
            resp = send_unix_cmd(slot_sock, f"OPEN_URL {arg_wire}\n")
            if resp and resp.startswith("OK"):
                return 0
    else:
        if _app_matches_tokens(portal_app, SINGLE_INSTANCE_TOKENS):
            slot_sock = find_running_portal_slot(portal_app, is_browser=False)
            if slot_sock:
                resp = send_unix_cmd(slot_sock, "RAISE\n")
                if resp and resp.startswith("OK"):
                    return 0

    arg_wire = encode_portal_arg(open_arg)
    resp = send_unix_cmd(BRIDGE_SOCK, f"LAUNCH_PORTAL {portal_app}\t{arg_wire}\n")
    if resp and resp.startswith("OK"):
        return 0
    sys.stderr.write(f"[portal-open] Failed LAUNCH_PORTAL app='{portal_app}' arg='{open_arg}' (resp={resp})\n")
    return 1


def _sanitize_bridge_str(s: str) -> str:
    return re.sub(r"[\t\r\n]+", " ", s or "")


def shell_exec_win98(target: str, params: str = "", workdir: str = "") -> bool:
    t = _sanitize_bridge_str(target)
    p = _sanitize_bridge_str(params)
    w = _sanitize_bridge_str(workdir)
    resp = send_unix_cmd(BRIDGE_SOCK, f"SHELL_EXEC {t}\t{p}\t{w}\n")
    return bool(resp and resp.startswith("OK"))


def pick_linux_app_for_file(index: dict, local_path: str) -> tuple[str, str, bool]:
    """Return (portal_app, open_arg, is_browser) for a local Linux file."""
    ext = os.path.splitext(local_path)[1].lower()
    mime, _ = mimetypes.guess_type(local_path)

    if ext in VIDEO_EXTS or ext in AUDIO_EXTS:
        if mime:
            mapp = find_app_for_mime(index, mime)
            if mapp and not mapp.get("is_browser"):
                return (mapp["portal_app"], local_path, False)
        if shutil.which("mpv"):
            return ("exec mpv --force-window=yes", local_path, False)
        if shutil.which("vlc"):
            return ("exec vlc", local_path, False)
        return ("browser", "file://" + urllib.parse.quote(local_path), True)

    if ext in WEB_VIEW_EXTS:
        return ("browser", "file://" + urllib.parse.quote(local_path), True)

    if mime:
        mapp = find_app_for_mime(index, mime)
        if mapp:
            is_b = bool(mapp.get("is_browser"))
            arg = ("file://" + urllib.parse.quote(local_path)) if is_b else local_path
            return (mapp["portal_app"], arg, is_b)

    if local_path.startswith("/"):
        return ("browser", "file://" + urllib.parse.quote(local_path), True)
    return ("browser", local_path, True)


def extract_uri_scheme(s: str) -> str | None:
    """Return lowercase URI scheme (http, https, steam, mailto, file, ...) or None for Win/Unix paths."""
    if not s or len(s) < 3:
        return None
    if len(s) >= 2 and s[0].isalpha() and s[1] == ":" and (len(s) == 2 or s[2] in ("\\", "/")):
        return None
    m = re.match(r"^([a-zA-Z][a-zA-Z0-9+.-]{1,31}):", s)
    return m.group(1).lower() if m else None


def print_usage(stream=None) -> None:
    out = stream if stream is not None else sys.stdout
    out.write(
        "Usage: portal-open [OPTIONS] [--] <TARGET>\n"
        "\n"
        "Unified bidirectional Windows 98 SE <-> Linux Portal file & URI router.\n"
        "\n"
        "Options:\n"
        "  -h, --help         Show this help message and exit\n"
        "  --app <slug>       Launch or reuse a specific Linux app (or browser/falkon/term)\n"
        "  --win98            Force opening a local C:\\ or L:\\ file inside Windows 98 SE\n"
        "  --reveal           Reveal a file or directory in Windows 98 Explorer\n"
        "  --from-win98       Internal flag used by portal-hostd for guest-initiated opens\n"
        "  --                 Stop option parsing (treat following argument literally)\n"
        "\n"
        "Examples:\n"
        "  portal-open https://example.com\n"
        "  portal-open ~/Downloads/game.iso\n"
        "  portal-open --reveal /mnt/win98/C/WINDOWS/WIN.INI\n"
        "  portal-open --app firefox https://example.com\n"
    )


def main() -> int:
    args = sys.argv[1:]
    force_app = None
    force_win98 = False
    from_win98 = False
    reveal = False

    while args:
        opt = args[0]
        if opt in ("-h", "--help"):
            print_usage(sys.stdout)
            return 0
        if opt == "--":
            args.pop(0)
            break
        if opt == "--app":
            args.pop(0)
            if not args:
                sys.stderr.write("[portal-open] Option '--app' requires an argument\n")
                print_usage(sys.stderr)
                return 2
            force_app = args.pop(0)
            if not force_app:
                sys.stderr.write("[portal-open] Option '--app' requires a non-empty value\n")
                return 2
        elif opt.startswith("--app="):
            args.pop(0)
            force_app = opt.split("=", 1)[1]
            if not force_app:
                sys.stderr.write("[portal-open] Option '--app=' requires a non-empty value\n")
                return 2
        elif opt == "--win98":
            args.pop(0)
            force_win98 = True
        elif opt == "--from-win98":
            args.pop(0)
            from_win98 = True
        elif opt == "--reveal":
            args.pop(0)
            reveal = True
        elif opt.startswith("--") or (opt.startswith("-") and len(opt) > 1 and not os.path.exists(opt)):
            sys.stderr.write(f"[portal-open] Unknown option: {opt} (use '--' before paths starting with '-')\n")
            print_usage(sys.stderr)
            return 2
        else:
            break

    if not args and not force_app:
        if not from_win98:
            print_usage(sys.stderr)
            return 2
        return 0

    raw = args[0].strip() if args else ""
    if not raw and not force_app:
        return 0

    # Defensively decode any Win98 CP1252 surrogateescape bytes if passed raw
    if from_win98 and any(0xDC80 <= ord(c) <= 0xDCFF for c in raw):
        raw = os.fsencode(raw).decode("cp1252", errors="replace")

    # ONLY trust @app: / @win98\t prefixes when invoked via portal-hostd (--from-win98)!
    app_from_win98 = False
    if from_win98 and raw.startswith("@app:"):
        rest = raw[5:]
        if "\t" in rest:
            force_app, raw = rest.split("\t", 1)
        else:
            force_app, raw = rest, ""
        force_app = force_app.strip()
        raw = raw.strip()
        app_from_win98 = True
    elif from_win98 and raw.startswith("@win98\t"):
        raw = raw[7:].strip()

    index = load_apps_index()

    # 1) Explicit Linux app launch (from C:\TOOLS\APPS\<slug>.exe shim or CLI --app <slug>)
    if force_app:
        app_rec = find_app_by_slug(index, force_app)
        if not app_rec:
            # Never synthesize arbitrary shell commands from untrusted Win98 @app: slugs!
            if app_from_win98 or from_win98:
                sys.stderr.write(f"[portal-open] Refused unknown Win98 app slug '{force_app}'\n")
                return 1
            if force_app in ("browser", "falkon", "term") or force_app.startswith("exec "):
                portal_app = force_app
            else:
                portal_app = f"exec {force_app}"
            is_browser = (
                portal_app in ("browser", "falkon")
                or _app_matches_tokens(portal_app, BROWSER_TOKENS) is not None
            )
            browser_hint = ""
        else:
            portal_app = app_rec["portal_app"]
            is_browser = bool(app_rec.get("is_browser"))
            browser_hint = app_rec.get("slug", "") if is_browser else ""

        open_arg = ""
        if raw:
            scheme = None if os.path.exists(raw) else extract_uri_scheme(raw)
            if scheme and scheme != "file":
                open_arg = raw
            elif scheme == "file":
                local_p = urllib.parse.unquote(urllib.parse.urlparse(raw).path)
                open_arg = raw if is_browser else local_p
            else:
                local_p = win98_to_linux_path(raw)
                if not local_p.startswith("/"):
                    local_p = os.path.abspath(local_p)
                open_arg = ("file://" + urllib.parse.quote(local_p)) if is_browser else local_p
        return launch_or_reuse_linux_app(portal_app, open_arg, is_browser=is_browser, browser_hint=browser_hint)

    if not raw:
        return 0

    # 2) URI schemes (check os.path.exists first so relative files like "10:30.txt" aren't schemes!)
    scheme = None if os.path.exists(raw) else extract_uri_scheme(raw)
    if scheme and scheme != "file":
        if scheme in ("http", "https"):
            if not from_win98:
                assoc = query_win98_assoc(scheme)
                if assoc:
                    kind, detail = classify_win98_cmd(assoc[1])
                    if kind == "win98":
                        if shell_exec_win98(raw):
                            return 0
                    elif kind == "shim" and detail:
                        app_rec = find_app_by_slug(index, detail)
                        if app_rec:
                            is_b = bool(app_rec.get("is_browser"))
                            return launch_or_reuse_linux_app(
                                app_rec["portal_app"], raw, is_browser=is_b,
                                browser_hint=app_rec.get("slug", "") if is_b else "",
                            )
            return launch_or_reuse_linux_app("browser", raw, is_browser=True)

        if scheme in ("about", "data", "view-source"):
            return launch_or_reuse_linux_app("browser", raw, is_browser=True)

        # Custom URI schemes (steam://, discord://, magnet:, mailto:, vscode://, ...)
        if not from_win98:
            assoc = query_win98_assoc(scheme)
            if assoc:
                kind, detail = classify_win98_cmd(assoc[1])
                if kind == "win98":
                    if shell_exec_win98(raw):
                        return 0
                elif kind == "shim" and detail:
                    app_rec = find_app_by_slug(index, detail)
                    if app_rec:
                        is_b = bool(app_rec.get("is_browser"))
                        return launch_or_reuse_linux_app(
                            app_rec["portal_app"], raw, is_browser=is_b,
                            browser_hint=app_rec.get("slug", "") if is_b else "",
                        )

        handler = find_app_for_mime(index, f"x-scheme-handler/{scheme}")
        if handler:
            is_b = bool(handler.get("is_browser"))
            return launch_or_reuse_linux_app(
                handler["portal_app"], raw, is_browser=is_b,
                browser_hint=handler.get("slug", "") if is_b else "",
            )
        if scheme == "steam" and (shutil.which("steam") or os.path.isfile("/usr/games/steam")):
            return launch_or_reuse_linux_app(steam_portal_cmd(), raw, is_browser=False)
        if scheme == "discord" and (shutil.which("discord-portal") or os.path.isfile("/usr/local/bin/discord-portal")):
            return launch_or_reuse_linux_app("exec discord-portal", raw, is_browser=False)
        sys.stderr.write(f"[portal-open] No handler registered for URI scheme '{scheme}:'\n")
        return 1

    # 3) Local file or directory path (from file:// URI, Win98 path, or absolute/relative Linux path)
    if scheme == "file":
        local_path = urllib.parse.unquote(urllib.parse.urlparse(raw).path)
    else:
        local_path = win98_to_linux_path(raw)
        if not local_path.startswith("/"):
            local_path = os.path.abspath(local_path)

    win_path = linux_to_win98_path(local_path)

    # 3a) "Show in folder" (--reveal) or directory open -> Native Windows 98 Explorer!
    if reveal or os.path.isdir(local_path):
        if win_path:
            if reveal and os.path.isfile(local_path):
                # Win98 explorer.exe treats ',' as a CLI delimiter -> open parent directly if path has ','
                if "," not in win_path and shell_exec_win98("explorer.exe", f'/select,"{win_path}"'):
                    return 0
                parent_win = linux_to_win98_path(os.path.dirname(local_path))
                if parent_win and shell_exec_win98(parent_win):
                    return 0
            else:
                # ShellExecuteEx(NULL, NULL, win_path) opens folders natively via DDE (comma-safe!)
                if shell_exec_win98(win_path) or shell_exec_win98("explorer.exe", f'"{win_path}"'):
                    return 0
        return launch_or_reuse_linux_app("browser", "file://" + urllib.parse.quote(local_path), is_browser=True)

    ext = os.path.splitext(local_path)[1].lower()

    # 3b) Debian packages (.deb): hand off to dedicated installer if present (#65)
    if ext == ".deb":
        if shutil.which("portal-deb-install"):
            try:
                subprocess.Popen(
                    ["portal-deb-install", local_path],
                    stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                    start_new_session=True,
                )
                return 0
            except OSError:
                pass
        return launch_or_reuse_linux_app("term", "", is_browser=False)

    # 3b2) CD/DVD Disc Images (.iso): mount to VirtIO-SCSI D: via portal-trayd (#71)
    if ext == ".iso" and os.path.isfile(local_path):
        resp = send_unix_cmd(TRAY_SOCK, f"MOUNT_ISO {local_path}\n", timeout=60.0)
        if resp and resp.startswith("OK"):
            return 0
        # Fallback to win98-ctl cd-insert ONLY if file is NOT on FUSE C:\ (prevents QEMU deadlock!)
        c_root = os.path.normpath(WIN98_C_MNT)
        norm_iso = os.path.normpath(os.path.abspath(local_path))
        if norm_iso != c_root and not norm_iso.startswith(c_root + "/"):
            if shutil.which("win98-ctl"):
                rc = subprocess.run(
                    ["win98-ctl", "cd-insert", local_path],
                    stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                ).returncode
                if rc == 0:
                    shell_exec_win98("D:\\")
                    return 0
        return 1

    # 3c) Linux -> Win98 routing via live Win98 HKCR authority (zero loops!)
    if not from_win98 and win_path:
        if force_win98 or ext in WIN98_NATIVE_EXTS:
            if shell_exec_win98(win_path):
                return 0

        if ext:
            assoc = query_win98_assoc(ext)
            if assoc:
                kind, detail = classify_win98_cmd(assoc[1])
                if kind == "win98":
                    if shell_exec_win98(win_path):
                        return 0
                elif kind == "shim" and detail:
                    app_rec = find_app_by_slug(index, detail)
                    if app_rec:
                        is_b = bool(app_rec.get("is_browser"))
                        arg = ("file://" + urllib.parse.quote(local_path)) if is_b else local_path
                        return launch_or_reuse_linux_app(
                            app_rec["portal_app"], arg, is_browser=is_b,
                            browser_hint=app_rec.get("slug", "") if is_b else "",
                        )
                elif kind == "portalop":
                    papp, oarg, is_b = pick_linux_app_for_file(index, local_path)
                    return launch_or_reuse_linux_app(papp, oarg, is_browser=is_b)
            else:
                # Unassociated in Win98: handle known web/media or Linux-MIME files on Linux;
                # for truly unknown file types on C:\ or L:\, pop Win98's native "Open With" dialog!
                mime, _ = mimetypes.guess_type(local_path)
                has_linux_mime = bool(mime and find_app_for_mime(index, mime))
                if ext not in VIDEO_EXTS and ext not in AUDIO_EXTS and ext not in WEB_VIEW_EXTS and not has_linux_mime:
                    if shell_exec_win98("rundll32.exe", f"shell32.dll,OpenAs_RunDLL {win_path}"):
                        return 0

    # 4) Open on Linux (from Win98 PORTALOP.EXE, or Linux-only path outside C:\ / L:\)
    papp, oarg, is_b = pick_linux_app_for_file(index, local_path)
    return launch_or_reuse_linux_app(papp, oarg, is_browser=is_b)


if __name__ == "__main__":
    sys.exit(main())
