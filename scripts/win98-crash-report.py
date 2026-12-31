#!/usr/bin/env python3
"""
/usr/local/bin/win98-crash-report - Zero-Infrastructure Crash & Log Handler for 98-Forever

Features:
  - Collects privacy-scrubbed .zip crash bundles (GitHub Issues drag-and-drop compatible)
    into /var/log/win98-appliance/crashes/ and ~/CrashReports/ (Win98 L:\\CrashReports\\).
  - Explicit user-triggered upload of scrubbed crash logs to zero-auth HTTPS paste services
    (dpaste.org -> paste.rs -> dpaste.com fallback chain).
  - Generates compact pre-filled GitHub New Issue URLs containing version, hardware,
    crash signature, and paste link.
  - Built-in pure-Python ISO/IEC 18004 QR Code encoder (Versions 1..14, zero pip deps)
    rendering crisp UTF-8 half-block QR codes on tty1/SSH and raw 0/1 matrices for
    CIRNO-9 BIOS's 720x400 VGA framebuffer — works even when Windows 98 SE is completely dead!

License: MIT (98-Forever Project)
"""

import argparse
import glob
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
import zipfile
from typing import Dict, List, Optional, Tuple

CONF_PATH = "/etc/win98-appliance.conf"
DEFAULT_LOG_DIR = "/var/log/win98-appliance"
DEFAULT_REPO = "clownpiece420/98-Forever"
MAX_BUNDLES = 15
MAX_LOG_TAIL_BYTES = 256 * 1024
MAX_PASTE_BYTES = 200 * 1024
HTTP_TIMEOUT = 15


# =============================================================================
# Configuration & Hardware Helpers
# =============================================================================

def read_conf_var(key: str, default: str = "", conf_path: str = CONF_PATH) -> str:
    if not conf_path or not os.path.isfile(conf_path):
        return default
    val = default
    try:
        with open(conf_path, "r", encoding="utf-8", errors="ignore") as f:
            for raw in f:
                line = raw.strip()
                if not line or line.startswith("#"):
                    continue
                if line.startswith("export "):
                    line = line[7:].lstrip()
                if line.startswith(key + "="):
                    v = line[len(key) + 1:].strip()
                    if len(v) >= 2 and ((v[0] == '"' and v[-1] == '"') or (v[0] == "'" and v[-1] == "'")):
                        v = v[1:-1]
                    val = v
    except OSError:
        pass
    return val or default


def get_update_repo(conf_path: str = CONF_PATH) -> str:
    repo = read_conf_var("WIN98_UPDATE_REPO", DEFAULT_REPO, conf_path).strip()
    if re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", repo):
        return repo
    return DEFAULT_REPO


def get_installed_version() -> str:
    try:
        out = subprocess.check_output(
            ["dpkg-query", "-W", "-f=${Version}", "win98-virtio-appliance"],
            stderr=subprocess.DEVNULL,
            timeout=3,
        ).decode("utf-8", "ignore").strip()
        if out:
            return out
    except Exception:
        pass
    for p in ("/usr/share/win98-appliance/VERSION", "/etc/win98-appliance/VERSION"):
        try:
            with open(p, "r", encoding="utf-8") as f:
                v = f.read().strip()
                if v:
                    return v
        except OSError:
            pass
    return "dev"


def get_guest_driver_version(c_mount: str = "/mnt/win98/C") -> str:
    for rel in ("DRIVERS/VERSION.TXT", "DRIVERS/version.txt", "drivers/version.txt"):
        p = os.path.join(c_mount, rel)
        try:
            if os.path.isfile(p):
                with open(p, "r", encoding="utf-8", errors="ignore") as f:
                    v = f.read().strip().splitlines()[0].strip()
                    if v:
                        return v
        except Exception:
            pass
    return "unknown"


def get_service_home(conf_path: str = CONF_PATH) -> str:
    svc_user = read_conf_var("WIN98_USER", "", conf_path)
    if svc_user:
        try:
            import pwd
            return pwd.getpwnam(svc_user).pw_dir
        except Exception:
            pass
    return os.environ.get("HOME", "/var/lib/win98")


def run_cmd_capture(argv: List[str], timeout: float = 4.0) -> str:
    try:
        out = subprocess.check_output(argv, stderr=subprocess.STDOUT, timeout=timeout)
        return out.decode("utf-8", "ignore").strip()
    except Exception:
        return ""


def read_tail_text(path: str, max_bytes: int = MAX_LOG_TAIL_BYTES) -> str:
    if not path or not os.path.isfile(path) or os.path.islink(path):
        return ""
    try:
        sz = os.path.getsize(path)
        with open(path, "rb") as f:
            if sz > max_bytes:
                f.seek(sz - max_bytes)
                raw = f.read(max_bytes)
                nl = raw.find(b"\n")
                if nl >= 0:
                    raw = raw[nl + 1:]
                prefix = f"[... truncated {sz - len(raw)} bytes ...]\n"
            else:
                raw = f.read()
                prefix = ""
        return prefix + raw.decode("utf-8", "ignore").replace("\r", "")
    except OSError:
        return ""


# =============================================================================
# Privacy Scrubber
# =============================================================================

_PRIVKEY_RE = re.compile(
    r"-----BEGIN [A-Z0-9 ]*PRIVATE KEY-----[\s\S]*?-----END [A-Z0-9 ]*PRIVATE KEY-----",
    re.MULTILINE,
)
_SECRET_KV_RE = re.compile(
    r"(?i)\b(password|passwd|psk|passphrase|secret|api[_-]?key|access[_-]?token|auth[_-]?token|authorization)"
    r"(\s*[:=]\s*)([^\s\"',;]+|\"[^\"]*\"|'[^']*')"
)
_GH_TOKEN_RE = re.compile(r"\b(?:ghp|gho|ghu|ghs|ghr)_[A-Za-z0-9]{20,}\b|\bgithub_pat_[A-Za-z0-9_]{20,}\b")
_HOME_PATH_RE = re.compile(r"/home/[A-Za-z0-9._-]+(?=/|\b)")
_WIN98_USER_RE = re.compile(r"(?m)^(WIN98_USER\s*=\s*)(\"?[^\"\r\n]+\"?)")
_MAC_RE = re.compile(r"\b([0-9a-fA-F]{2}(?::[0-9a-fA-F]{2}){5})\b")
_IPV4_RE = re.compile(r"(?<![\d.])(\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3})(?![\d.])")
_ANSI_RE = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")


def _scrub_ipv4(match: re.Match) -> str:
    ip = match.group(1)
    parts = ip.split(".")
    try:
        octets = [int(p) for p in parts]
    except ValueError:
        return ip
    if any(o < 0 or o > 255 for o in octets):
        return ip
    # Keep loopback, unspecified, QEMU SLIRP virtual subnet, and broadcast
    if ip in ("127.0.0.1", "0.0.0.0", "255.255.255.255") or ip.startswith("10.0.2."):
        return ip
    # Avoid mangling Win98 / driver version strings like 4.10.2222 -> 2222 already >255,
    # also keep 0.x.y.z / 1.x.y.z / 4.x.y.z unless clearly RFC1918 or preceded by IP label
    a, b, _, _ = octets
    if a == 10 or (a == 172 and 16 <= b <= 31) or (a == 192 and b == 168):
        return "<LAN_IP>"
    if a == 169 and b == 254:
        return "<LINK_LOCAL_IP>"
    # Public IPs only if first octet is in standard routable range and not a small version tuple
    if a >= 11 and a not in (127,):
        return "<IP>"
    return ip


def _scrub_mac(match: re.Match) -> str:
    mac = match.group(1)
    if mac.lower() in ("52:54:00:98:12:34", "00:00:00:00:00:00", "ff:ff:ff:ff:ff:ff"):
        return mac
    return "<MAC>"


def scrub_text(text: str, extra_tokens: Optional[List[str]] = None) -> str:
    if not text:
        return ""
    s = _ANSI_RE.sub("", text)
    s = _PRIVKEY_RE.sub("<REDACTED_PRIVATE_KEY>", s)
    s = _GH_TOKEN_RE.sub("<REDACTED_TOKEN>", s)
    s = _SECRET_KV_RE.sub(r"\1\2<REDACTED>", s)
    s = _HOME_PATH_RE.sub("/home/<user>", s)
    s = _WIN98_USER_RE.sub(r'\1"<user>"', s)
    s = _MAC_RE.sub(_scrub_mac, s)
    s = _IPV4_RE.sub(_scrub_ipv4, s)
    if extra_tokens:
        for tok in extra_tokens:
            if tok and len(tok) >= 3 and tok not in ("win98", "root", "localhost", "debian", "win98host"):
                s = re.sub(r"\b" + re.escape(tok) + r"\b", "<redacted>", s)
    return s


# =============================================================================
# Hardware & Crash Diagnostics Collection
# =============================================================================

def detect_hardware_summary() -> Dict[str, str]:
    info: Dict[str, str] = {
        "version": get_installed_version(),
        "guest_version": get_guest_driver_version(),
        "kernel": run_cmd_capture(["uname", "-r"]) or "unknown",
        "cpu": "unknown",
        "ram_mb": "unknown",
        "gpu": "unknown",
        "gpu_driver": "unknown",
        "qemu": "unknown",
        "virgl": "unknown",
    }
    try:
        with open("/proc/cpuinfo", "r", encoding="utf-8", errors="ignore") as f:
            for ln in f:
                if ln.startswith("model name"):
                    info["cpu"] = ln.split(":", 1)[1].strip()
                    break
    except OSError:
        pass
    try:
        with open("/proc/meminfo", "r", encoding="utf-8", errors="ignore") as f:
            for ln in f:
                if ln.startswith("MemTotal:"):
                    kb = int(ln.split()[1])
                    info["ram_mb"] = str(kb // 1024)
                    break
    except Exception:
        pass
    for p in ("/run/win98-appliance/host-gpu.txt",):
        if os.path.isfile(p):
            try:
                g = open(p, "r", encoding="utf-8", errors="ignore").read().strip()
                if g:
                    info["gpu"] = g
            except OSError:
                pass
    if info["gpu"] == "unknown":
        lspci = run_cmd_capture(["lspci"])
        for ln in lspci.splitlines():
            if any(k in ln for k in ("VGA compatible", "3D controller", "Display controller")):
                info["gpu"] = ln.split(":", 2)[-1].strip()
                break
    if os.path.isfile("/run/win98-appliance/state.env"):
        gd = read_conf_var("GPU_DRIVER", "", "/run/win98-appliance/state.env")
        if gd:
            info["gpu_driver"] = gd
    qver = run_cmd_capture(["qemu-system-i386", "--version"])
    if qver:
        info["qemu"] = qver.splitlines()[0].strip()
    vver = run_cmd_capture(["dpkg-query", "-W", "-f=${Version}", "libvirglrenderer1"])
    if vver:
        info["virgl"] = vver
    return info


def extract_crash_signature(last_crash_txt: str, reason: str) -> str:
    if last_crash_txt:
        m = re.search(r"Resolved linear:\s*(EIP=0x[0-9A-Fa-f]+\s+CR2=0x[0-9A-Fa-f]+)", last_crash_txt)
        if m:
            return f"{reason} ({m.group(1)})"
    return reason or "manual-report"


def collect_crash_bundle(
    reason: str = "manual",
    log_dir: str = DEFAULT_LOG_DIR,
    out_dir: Optional[str] = None,
    user_dir: Optional[str] = None,
    conf_path: str = CONF_PATH,
    mark_unacked: Optional[bool] = None,
) -> Dict[str, object]:
    crash_dir = out_dir or os.path.join(log_dir, "crashes")
    os.makedirs(crash_dir, exist_ok=True)

    ts = time.strftime("%Y%m%d-%H%M%S")
    ts_human = time.strftime("%Y-%m-%d %H:%M:%S %Z")
    bundle_id = f"98forever-crash-{ts}"
    zip_path = os.path.join(crash_dir, f"{bundle_id}.zip")
    txt_path = os.path.join(crash_dir, f"{bundle_id}.txt")

    extra_scrub: List[str] = []
    svc_user = read_conf_var("WIN98_USER", "", conf_path)
    if svc_user:
        extra_scrub.append(svc_user)
    try:
        hn = socket.gethostname()
        if hn:
            extra_scrub.append(hn)
    except Exception:
        pass

    hw = detect_hardware_summary()
    last_crash_raw = read_tail_text(os.path.join(log_dir, "last-crash.log"), 65536)
    crash_sig = extract_crash_signature(last_crash_raw, reason)

    log_files = [
        "last-crash.log",
        "debugcon.log",
        "debugcon.prev.log",
        "compositor.log",
        "compositor.prev.log",
        "qemu-stage3.log",
        "qemu-stage3.prev.log",
        "session.log",
        "session-debug.log",
        "portal-hostd.log",
        "portal-hostd.prev.log",
        "portal-trayd.log",
        "portal-trayd.prev.log",
        "portal-filecmd.log",
        "portal-filecmd.prev.log",
        "win98-fuse.log",
        "xorg-kiosk.log",
        "qmp-watcher.log",
        "audio-sync.log",
    ]

    collected_logs: Dict[str, str] = {}
    for fname in log_files:
        p = os.path.join(log_dir, fname)
        if os.path.isfile(p) and os.path.getsize(p) > 0:
            collected_logs[fname] = scrub_text(read_tail_text(p, MAX_LOG_TAIL_BYTES), extra_scrub)

    # Best-effort kernel GPU / DRM / firmware log lines (works when dmesg or journalctl -k is readable)
    raw_klog = run_cmd_capture(["dmesg", "--notime"]) or run_cmd_capture(["journalctl", "-k", "-b", "--no-pager", "-n", "400"])
    klog_gpu = "\n".join(
        [
            ln for ln in raw_klog.splitlines()
            if any(k in ln.lower() for k in ("drm", "amdgpu", "radeon", "nvidia", "i915", "xe ", "firmware", "nvrm", "kvm"))
        ][-40:]
    )[:4096]

    # Hardware & system snapshot
    hw_sections = [
        f"=== 98-Forever Crash Bundle ({ts_human}) ===",
        f"Appliance Version : {hw['version']}",
        f"Guest Drivers     : {hw['guest_version']}",
        f"Reason            : {reason}",
        f"Signature         : {crash_sig}",
        f"Kernel            : {run_cmd_capture(['uname', '-a']) or hw['kernel']}",
        f"CPU               : {hw['cpu']}",
        f"Host RAM (MB)     : {hw['ram_mb']}",
        f"GPU               : {hw['gpu']} (driver={hw['gpu_driver']})",
        f"QEMU              : {hw['qemu']}",
        f"libvirglrenderer1 : {hw['virgl']}",
        "",
        "=== Packages ===",
        run_cmd_capture([
            "dpkg-query", "-W", "-f=${Package}\t${Version}\n",
            "win98-virtio-appliance", "qemu-system-x86", "libvirglrenderer1",
            "libgl1-mesa-dri", "nvidia-driver", "pipewire", "xserver-xorg-core",
            "firmware-amd-graphics", "firmware-intel-graphics",
            "firmware-nvidia-graphics", "firmware-misc-nonfree",
        ]) or "(dpkg-query unavailable)",
        "",
        "=== Kernel GPU / DRM / Firmware Messages ===",
        klog_gpu or "(kernel log restricted or empty)",
        "",
        "=== PCI Devices (GPU / Audio / NIC) ===",
        "\n".join(
            ln for ln in run_cmd_capture(["lspci", "-nnk"]).splitlines()
            if any(k in ln.lower() for k in ("vga", "3d", "display", "audio", "network", "ethernet", "kernel driver", "subsystem"))
        )[:8192],
        "",
        "=== /etc/win98-appliance.conf (scrubbed) ===",
        read_tail_text(conf_path, 32768) if os.path.isfile(conf_path) else "(not present)",
        "",
        "=== /run/win98-appliance/state.env (scrubbed) ===",
        read_tail_text("/run/win98-appliance/state.env", 8192) if os.path.isfile("/run/win98-appliance/state.env") else "(not running)",
    ]
    hardware_txt = scrub_text("\n".join(hw_sections), extra_scrub)

    # Concise Markdown summary for GitHub Issue body
    dbg_tail_lines = (collected_logs.get("debugcon.log") or collected_logs.get("debugcon.prev.log") or "").splitlines()[-25:]
    err_lines: List[str] = []
    for k in ("session.log", "compositor.log", "qemu-stage3.log", "portal-hostd.log"):
        for ln in (collected_logs.get(k) or "").splitlines():
            if any(w in ln for w in ("ERROR", "FATAL", "CRASH", "SIGSEGV", "SIGABRT", "ASSERT", "virgl", "vrend")):
                err_lines.append(f"[{k}] {ln}")
    err_lines = err_lines[-20:]

    summary_lines = [
        f"## 98-Forever Crash / Diagnostic Summary",
        f"- **Version:** `v{hw['version']}` (Guest drivers: `{hw['guest_version']}`)",
        f"- **Timestamp:** {ts_human}",
        f"- **Trigger:** `{crash_sig}`",
        f"- **Hardware:** `{hw['cpu']}` | `{hw['ram_mb']} MB` RAM | `{hw['gpu']}` (`{hw['gpu_driver']}`)",
        f"- **Host Stack:** Kernel `{hw['kernel']}` | `{hw['qemu']}` | virgl `{hw['virgl']}`",
        "",
    ]
    if last_crash_raw:
        summary_lines += [
            "### Ring-0 Crash Header",
            "```",
            "\n".join(scrub_text(last_crash_raw, extra_scrub).splitlines()[:25]),
            "```",
            "",
        ]
    if err_lines:
        summary_lines += [
            "### Notable Error Lines",
            "```",
            "\n".join(err_lines),
            "```",
            "",
        ]
    if dbg_tail_lines:
        summary_lines += [
            "### Recent Ring-0 Debugcon Tail",
            "```",
            "\n".join(dbg_tail_lines),
            "```",
            "",
        ]
    summary_md = scrub_text("\n".join(summary_lines), extra_scrub)

    # Write GitHub-compatible .zip bundle
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        zf.writestr("summary.md", summary_md)
        zf.writestr("hardware.txt", hardware_txt)
        for fname, content in collected_logs.items():
            zf.writestr(f"logs/{fname}", content)

    # Build combined single-file scrubbed text report for paste upload (bounded <= MAX_PASTE_BYTES)
    paste_parts = [summary_md, "\n" + "=" * 72 + "\n", hardware_txt]
    priority_logs = [
        ("last-crash.log", 24000),
        ("debugcon.log", 32000),
        ("debugcon.prev.log", 16000),
        ("session.log", 24000),
        ("session-debug.log", 6000),
        ("compositor.log", 24000),
        ("compositor.prev.log", 12000),
        ("qemu-stage3.log", 20000),
        ("qemu-stage3.prev.log", 10000),
        ("portal-hostd.log", 12000),
        ("portal-trayd.log", 10000),
        ("xorg-kiosk.log", 8000),
        ("qmp-watcher.log", 6000),
    ]
    for fname, cap in priority_logs:
        body = collected_logs.get(fname, "")
        if body:
            if len(body) > cap:
                body = f"[... tail {cap} chars of {fname} ...]\n" + body[-cap:]
            paste_parts.append(f"\n{'=' * 72}\n=== {fname} ===\n{'=' * 72}\n{body}")
    combined_txt = "\n".join(paste_parts)
    if len(combined_txt.encode("utf-8")) > MAX_PASTE_BYTES:
        combined_txt = combined_txt[:MAX_PASTE_BYTES - 128] + "\n\n[... truncated for paste limit ...]\n"
    with open(txt_path, "w", encoding="utf-8") as tf:
        tf.write(combined_txt)

    # Copy .zip to ~/CrashReports/ so Win98 users immediately see it at L:\CrashReports\
    user_zip_path = ""
    win98_path = ""
    target_user_dir = user_dir
    if target_user_dir is None:
        svc_home = get_service_home(conf_path)
        if svc_home and os.path.isdir(svc_home):
            target_user_dir = os.path.join(svc_home, "CrashReports")
    if target_user_dir:
        try:
            os.makedirs(target_user_dir, exist_ok=True)
            user_zip_path = os.path.join(target_user_dir, f"{bundle_id}.zip")
            shutil.copy2(zip_path, user_zip_path)
            win98_path = f"L:\\CrashReports\\{bundle_id}.zip"
            # Prune old user copies too
            old_u = sorted(glob.glob(os.path.join(target_user_dir, "98forever-crash-*.zip")))
            for p in old_u[:-MAX_BUNDLES]:
                try:
                    os.unlink(p)
                except OSError:
                    pass
        except OSError:
            user_zip_path = ""

    # Prune old archives in crash_dir
    for ext in ("*.zip", "*.txt"):
        old = sorted(glob.glob(os.path.join(crash_dir, f"98forever-crash-{ext}")))
        for p in old[:-MAX_BUNDLES]:
            try:
                os.unlink(p)
            except OSError:
                pass

    is_real_crash = (reason not in ("manual", "user-bugreport"))
    unacked = is_real_crash if mark_unacked is None else bool(mark_unacked)

    meta: Dict[str, object] = {
        "id": bundle_id,
        "timestamp": ts,
        "timestamp_human": ts_human,
        "reason": reason,
        "signature": crash_sig,
        "version": hw["version"],
        "gpu": hw["gpu"],
        "cpu": hw["cpu"],
        "zip_path": zip_path,
        "txt_path": txt_path,
        "user_zip_path": user_zip_path,
        "win98_path": win98_path,
        "unacked": unacked,
        "paste_url": "",
        "issue_url": "",
        "repo": get_update_repo(conf_path),
    }

    latest_path = os.path.join(crash_dir, "latest.json")
    tmp_latest = latest_path + ".tmp"
    with open(tmp_latest, "w", encoding="utf-8") as mf:
        json.dump(meta, mf, indent=2)
    os.replace(tmp_latest, latest_path)
    return meta


# =============================================================================
# Zero-Infrastructure Paste Uploader & GitHub Pre-Filled Issue Builder
# =============================================================================

def _validate_https_url(url: str) -> str:
    u = url.strip().splitlines()[0].strip()
    if u.startswith("https://") or u.startswith("http://127.0.0.1:") or u.startswith("http://localhost:"):
        if len(u) < 256 and not any(c.isspace() for c in u):
            return u
    raise ValueError(f"Unexpected paste response URL: {u[:80]!r}")


def upload_to_paste(content: str, custom_endpoint: str = "") -> Tuple[str, str]:
    """
    Upload scrubbed plain-text crash bundle to a zero-auth HTTPS paste provider.
    Returns (paste_url, provider_name).
    """
    ua = f"98-Forever/{get_installed_version()} (crash-report)"
    data_bytes = content.encode("utf-8", "replace")
    if len(data_bytes) > MAX_PASTE_BYTES:
        data_bytes = data_bytes[:MAX_PASTE_BYTES]

    if custom_endpoint:
        req = urllib.request.Request(
            custom_endpoint,
            data=data_bytes,
            headers={"User-Agent": ua, "Content-Type": "text/plain; charset=utf-8"},
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=HTTP_TIMEOUT) as resp:
            body = resp.read(4096).decode("utf-8", "ignore")
            return _validate_https_url(body), "custom"

    errors: List[str] = []

    # Provider 1: dpaste.org (30-day expiry, clean short URL)
    try:
        form = urllib.parse.urlencode({
            "content": data_bytes.decode("utf-8", "replace"),
            "lexer": "_code",
            "format": "url",
            "expires": "2592000",
        }).encode("utf-8")
        req = urllib.request.Request(
            "https://dpaste.org/api/",
            data=form,
            headers={"User-Agent": ua, "Content-Type": "application/x-www-form-urlencoded"},
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=HTTP_TIMEOUT) as resp:
            url = _validate_https_url(resp.read(4096).decode("utf-8", "ignore"))
            return url, "dpaste.org"
    except Exception as e:
        errors.append(f"dpaste.org: {e}")

    # Provider 2: paste.rs (ultra-minimal raw POST)
    try:
        req = urllib.request.Request(
            "https://paste.rs/",
            data=data_bytes,
            headers={"User-Agent": ua, "Content-Type": "text/plain; charset=utf-8"},
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=HTTP_TIMEOUT) as resp:
            url = _validate_https_url(resp.read(4096).decode("utf-8", "ignore"))
            return url, "paste.rs"
    except Exception as e:
        errors.append(f"paste.rs: {e}")

    # Provider 3: dpaste.com API v2 (30-day expiry)
    try:
        form = urllib.parse.urlencode({
            "content": data_bytes.decode("utf-8", "replace"),
            "syntax": "text",
            "expiry_days": "30",
        }).encode("utf-8")
        req = urllib.request.Request(
            "https://dpaste.com/api/v2/",
            data=form,
            headers={"User-Agent": ua, "Content-Type": "application/x-www-form-urlencoded"},
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=HTTP_TIMEOUT) as resp:
            url = _validate_https_url(resp.read(4096).decode("utf-8", "ignore"))
            return url, "dpaste.com"
    except Exception as e:
        errors.append(f"dpaste.com: {e}")

    raise RuntimeError("All paste providers failed: " + "; ".join(errors))


def build_github_issue_url(
    repo: str,
    version: str,
    signature: str,
    gpu: str,
    paste_url: str = "",
    compact_for_qr: bool = True,
    win98_zip_path: str = "",
) -> str:
    """
    Build a pre-filled GitHub New Issue URL.
    When compact_for_qr=True, keeps the entire URL under ~240 bytes so the QR code
    stays Version 7-9 (45x45..53x53) and scans effortlessly on any smartphone camera.
    """
    short_sig = re.sub(r"\s+", " ", signature).strip()[:48]
    short_gpu = re.sub(r"\s+", " ", gpu).strip()
    short_gpu = re.sub(r"\s*\(rev [^)]+\)$", "", short_gpu)
    short_gpu = re.sub(r"^Advanced Micro Devices, Inc\.\s*\[AMD/ATI\]\s*", "AMD ", short_gpu)
    short_gpu = re.sub(r"^Advanced Micro Devices, Inc\.\s*", "AMD ", short_gpu)
    short_gpu = re.sub(r"^NVIDIA Corporation\s*", "NVIDIA ", short_gpu)
    short_gpu = re.sub(r"^Intel Corporation\s*", "Intel ", short_gpu)
    short_gpu = short_gpu[:40]
    title = f"[Crash] v{version}: {short_sig}"

    if compact_for_qr:
        body_parts = [
            f"98-Forever v{version}",
            f"GPU: {short_gpu}",
            f"Trigger: {short_sig}",
        ]
        if paste_url:
            body_parts.append(f"Logs: {paste_url}")
        body_parts.append("\nWhat were you doing when this happened?\n")
        body = "\n".join(body_parts)
    else:
        body_parts = [
            "### Environment",
            f"- **98-Forever Version:** `v{version}`",
            f"- **GPU:** `{short_gpu}`",
            f"- **Trigger:** `{short_sig}`",
        ]
        if paste_url:
            body_parts.append(f"- **Scrubbed Crash Logs:** {paste_url}")
        if win98_zip_path:
            body_parts.append(f"- **Local Crash Bundle:** `{win98_zip_path}` *(drag & drop this `.zip` file into this box)*")
        body_parts += [
            "",
            "### What happened?",
            "<!-- Briefly describe what game/app you were running when this occurred -->",
            "",
        ]
        body = "\n".join(body_parts)

    qs = urllib.parse.urlencode({
        "labels": "crash",
        "title": title,
        "body": body,
    }, quote_via=urllib.parse.quote)
    return f"https://github.com/{repo}/issues/new?{qs}"


# =============================================================================
# Pure-Python ISO/IEC 18004 QR Code Encoder (Byte Mode, Versions 1..14, ECC-L/M)
# Zero external dependencies — MIT clean-room implementation
# =============================================================================

# GF(256) with primitive polynomial x^8 + x^4 + x^3 + x^2 + 1 (0x11D)
_GF_EXP = [0] * 512
_GF_LOG = [0] * 256
_x = 1
for _i in range(255):
    _GF_EXP[_i] = _x
    _GF_LOG[_x] = _i
    _x <<= 1
    if _x & 0x100:
        _x ^= 0x11D
for _i in range(255, 512):
    _GF_EXP[_i] = _GF_EXP[_i - 255]


def _gf_mul(a: int, b: int) -> int:
    if a == 0 or b == 0:
        return 0
    return _GF_EXP[_GF_LOG[a] + _GF_LOG[b]]


def _rs_gen_poly(degree: int) -> List[int]:
    poly = [1]
    for i in range(degree):
        root = _GF_EXP[i]
        nxt = [0] * (len(poly) + 1)
        for j, coef in enumerate(poly):
            nxt[j] ^= coef
            nxt[j + 1] ^= _gf_mul(coef, root)
        poly = nxt
    return poly


def _rs_encode(data: List[int], ec_len: int) -> List[int]:
    gen = _rs_gen_poly(ec_len)
    rem = list(data) + [0] * ec_len
    for i in range(len(data)):
        factor = rem[i]
        if factor != 0:
            for j in range(1, len(gen)):
                rem[i + j] ^= _gf_mul(gen[j], factor)
    return rem[len(data):]


# Alignment pattern centers for Versions 1..14 (ISO/IEC 18004 Table E.1)
_ALIGN_POS: Dict[int, List[int]] = {
    1: [],
    2: [6, 18],
    3: [6, 22],
    4: [6, 26],
    5: [6, 30],
    6: [6, 34],
    7: [6, 22, 38],
    8: [6, 24, 42],
    9: [6, 26, 46],
    10: [6, 28, 50],
    11: [6, 30, 54],
    12: [6, 32, 58],
    13: [6, 34, 62],
    14: [6, 26, 46, 66],
}

# ECC-L block specs for Versions 1..14:
# (total_data_cw, ec_cw_per_block, g1_blocks, g1_data_cw, g2_blocks, g2_data_cw)
_ECC_L_SPEC: Dict[int, Tuple[int, int, int, int, int, int]] = {
    1:  (19,  7,  1, 19, 0, 0),
    2:  (34,  10, 1, 34, 0, 0),
    3:  (55,  15, 1, 55, 0, 0),
    4:  (80,  20, 1, 80, 0, 0),
    5:  (108, 26, 1, 108, 0, 0),
    6:  (136, 18, 2, 68, 0, 0),
    7:  (156, 20, 2, 78, 0, 0),
    8:  (194, 24, 2, 97, 0, 0),
    9:  (232, 30, 2, 116, 0, 0),
    10: (274, 18, 2, 68, 2, 69),
    11: (324, 20, 4, 81, 0, 0),
    12: (370, 24, 2, 92, 2, 93),
    13: (428, 26, 4, 107, 0, 0),
    14: (461, 30, 3, 115, 1, 116),
}


def _format_bits_ecc_l(mask_id: int) -> int:
    # ECC-L indicator = 01 (2 bits) + mask_id (3 bits) -> 5-bit data
    data = (0b01 << 3) | (mask_id & 7)
    rem = data << 10
    poly = 0b10100110111
    for bit in range(14, 9, -1):
        if rem & (1 << bit):
            rem ^= poly << (bit - 10)
    return ((data << 10) | rem) ^ 0b101010000010010


def _version_bits(ver: int) -> int:
    rem = ver << 12
    poly = 0b1111100100101
    for bit in range(17, 11, -1):
        if rem & (1 << bit):
            rem ^= poly << (bit - 12)
    return (ver << 12) | rem


def qr_encode_matrix(text: str) -> List[List[int]]:
    """
    Encode UTF-8 text into a QR Code boolean matrix (0=light, 1=dark), ECC Level L,
    automatically choosing the smallest Version (1..14).
    """
    payload = text.encode("utf-8")
    ver = 0
    for v in range(1, 15):
        total_dcw = _ECC_L_SPEC[v][0]
        # Mode (4 bits) + Char count (8 bits for v1..9, 16 bits for v10..14) + payload bits
        cnt_bits = 8 if v <= 9 else 16
        max_bytes = (total_dcw * 8 - 4 - cnt_bits) // 8
        if len(payload) <= max_bytes:
            ver = v
            break
    if ver == 0:
        raise ValueError(f"QR payload too long ({len(payload)} bytes > 458 max)")

    total_dcw, ec_per_blk, g1_cnt, g1_dcw, g2_cnt, g2_dcw = _ECC_L_SPEC[ver]
    cnt_bits = 8 if ver <= 9 else 16

    # 1. Build bit stream: Byte mode (0100) + length + payload + terminator + pad
    bits: List[int] = []

    def push_bits(val: int, n: int) -> None:
        for sh in range(n - 1, -1, -1):
            bits.append((val >> sh) & 1)

    push_bits(0b0100, 4)
    push_bits(len(payload), cnt_bits)
    for b in payload:
        push_bits(b, 8)
    rem_bits = total_dcw * 8 - len(bits)
    push_bits(0, min(4, rem_bits))
    while len(bits) % 8 != 0:
        bits.append(0)
    data_cw: List[int] = []
    for i in range(0, len(bits), 8):
        byte_v = 0
        for j in range(8):
            byte_v = (byte_v << 1) | bits[i + j]
        data_cw.append(byte_v)
    pad_bytes = (0xEC, 0x11)
    pi = 0
    while len(data_cw) < total_dcw:
        data_cw.append(pad_bytes[pi & 1])
        pi += 1

    # 2. Split into Reed-Solomon blocks & interleave
    data_blocks: List[List[int]] = []
    ec_blocks: List[List[int]] = []
    off = 0
    for _ in range(g1_cnt):
        blk = data_cw[off:off + g1_dcw]
        off += g1_dcw
        data_blocks.append(blk)
        ec_blocks.append(_rs_encode(blk, ec_per_blk))
    for _ in range(g2_cnt):
        blk = data_cw[off:off + g2_dcw]
        off += g2_dcw
        data_blocks.append(blk)
        ec_blocks.append(_rs_encode(blk, ec_per_blk))

    final_cw: List[int] = []
    max_dcw = max(len(b) for b in data_blocks)
    for i in range(max_dcw):
        for blk in data_blocks:
            if i < len(blk):
                final_cw.append(blk[i])
    for i in range(ec_per_blk):
        for blk in ec_blocks:
            final_cw.append(blk[i])

    # 3. Build function module template
    size = 17 + 4 * ver
    grid = [[0] * size for _ in range(size)]
    is_func = [[False] * size for _ in range(size)]

    def set_func(r: int, c: int, val: int) -> None:
        if 0 <= r < size and 0 <= c < size:
            grid[r][c] = val
            is_func[r][c] = True

    # Finder patterns + separators
    for fr, fc in ((0, 0), (0, size - 7), (size - 7, 0)):
        for dr in range(-1, 8):
            for dc in range(-1, 8):
                r, c = fr + dr, fc + dc
                if 0 <= r < size and 0 <= c < size:
                    if 0 <= dr <= 6 and 0 <= dc <= 6:
                        dark = (
                            dr in (0, 6) or dc in (0, 6)
                            or (2 <= dr <= 4 and 2 <= dc <= 4)
                        )
                        set_func(r, c, 1 if dark else 0)
                    else:
                        set_func(r, c, 0)

    # Alignment patterns
    centers = _ALIGN_POS[ver]
    for ar in centers:
        for ac in centers:
            if is_func[ar][ac]:
                continue
            for dr in range(-2, 3):
                for dc in range(-2, 3):
                    dark = max(abs(dr), abs(dc)) != 1
                    set_func(ar + dr, ac + dc, 1 if dark else 0)

    # Timing patterns
    for i in range(8, size - 8):
        set_func(6, i, 1 if (i % 2 == 0) else 0)
        set_func(i, 6, 1 if (i % 2 == 0) else 0)

    # Dark module + reserve format info areas (7 vertical bits bottom-left + 8 horizontal bits top-right)
    set_func(size - 8, 8, 1)
    for i in range(9):
        if not is_func[8][i]:
            set_func(8, i, 0)
        if not is_func[i][8]:
            set_func(i, 8, 0)
    for i in range(8):
        set_func(8, size - 1 - i, 0)
    for i in range(7):
        set_func(size - 1 - i, 8, 0)

    # Version info (Versions >= 7)
    if ver >= 7:
        vbits = _version_bits(ver)
        for i in range(18):
            bit = (vbits >> i) & 1
            r = i // 3
            c = size - 11 + (i % 3)
            set_func(r, c, bit)
            set_func(c, r, bit)

    # 4. Place data codewords in zig-zag columns
    code_bits: List[int] = []
    for cw in final_cw:
        for sh in range(7, -1, -1):
            code_bits.append((cw >> sh) & 1)

    bi = 0
    col = size - 1
    upward = True
    while col > 0:
        if col == 6:
            col -= 1
        rows = range(size - 1, -1, -1) if upward else range(size)
        for r in rows:
            for dc in (0, -1):
                c = col + dc
                if not is_func[r][c]:
                    grid[r][c] = code_bits[bi] if bi < len(code_bits) else 0
                    bi += 1
        col -= 2
        upward = not upward

    # 5. Evaluate all 8 mask patterns & pick lowest penalty
    def mask_cond(mid: int, r: int, c: int) -> bool:
        if mid == 0: return (r + c) % 2 == 0
        if mid == 1: return r % 2 == 0
        if mid == 2: return c % 3 == 0
        if mid == 3: return (r + c) % 3 == 0
        if mid == 4: return ((r // 2) + (c // 3)) % 2 == 0
        if mid == 5: return ((r * c) % 2) + ((r * c) % 3) == 0
        if mid == 6: return (((r * c) % 2) + ((r * c) % 3)) % 2 == 0
        return (((r + c) % 2) + ((r * c) % 3)) % 2 == 0

    def place_format(mat: List[List[int]], mid: int) -> None:
        fb = _format_bits_ecc_l(mid)
        # Copy 1 around top-left finder
        coords1 = [
            (8, 0), (8, 1), (8, 2), (8, 3), (8, 4), (8, 5), (8, 7), (8, 8),
            (7, 8), (5, 8), (4, 8), (3, 8), (2, 8), (1, 8), (0, 8),
        ]
        # Copy 2 split bottom-left & top-right
        coords2 = [
            (size - 1, 8), (size - 2, 8), (size - 3, 8), (size - 4, 8),
            (size - 5, 8), (size - 6, 8), (size - 7, 8),
            (8, size - 8), (8, size - 7), (8, size - 6), (8, size - 5),
            (8, size - 4), (8, size - 3), (8, size - 2), (8, size - 1),
        ]
        for idx in range(15):
            bit = (fb >> (14 - idx)) & 1
            r1, c1 = coords1[idx]
            r2, c2 = coords2[idx]
            mat[r1][c1] = bit
            mat[r2][c2] = bit

    def penalty(mat: List[List[int]]) -> int:
        score = 0
        # Rule 1: 5+ consecutive same-color modules
        for r in range(size):
            run = 1
            for c in range(1, size):
                if mat[r][c] == mat[r][c - 1]:
                    run += 1
                    if run == 5: score += 3
                    elif run > 5: score += 1
                else:
                    run = 1
        for c in range(size):
            run = 1
            for r in range(1, size):
                if mat[r][c] == mat[r - 1][c]:
                    run += 1
                    if run == 5: score += 3
                    elif run > 5: score += 1
                else:
                    run = 1
        # Rule 2: 2x2 blocks
        for r in range(size - 1):
            for c in range(size - 1):
                v = mat[r][c]
                if v == mat[r][c + 1] == mat[r + 1][c] == mat[r + 1][c + 1]:
                    score += 3
        # Rule 3: Finder-like 1:1:3:1:1 patterns
        p1 = [1, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0]
        p2 = [0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1]
        for r in range(size):
            row = mat[r]
            for c in range(size - 10):
                seg = row[c:c + 11]
                if seg == p1 or seg == p2:
                    score += 40
        for c in range(size):
            col_vals = [mat[r][c] for r in range(size)]
            for r in range(size - 10):
                seg = col_vals[r:r + 11]
                if seg == p1 or seg == p2:
                    score += 40
        # Rule 4: Dark balance
        dark = sum(sum(row) for row in mat)
        pct = (dark * 100) // (size * size)
        score += (abs(pct - 50) // 5) * 10
        return score

    best_mat = None
    best_pen = 10**9
    for mid in range(8):
        cand = [
            [grid[r][c] ^ (1 if (not is_func[r][c] and mask_cond(mid, r, c)) else 0) for c in range(size)]
            for r in range(size)
        ]
        place_format(cand, mid)
        pen = penalty(cand)
        if pen < best_pen:
            best_pen = pen
            best_mat = cand
    assert best_mat is not None
    return best_mat


def render_qr_utf8(matrix: List[List[int]], quiet: int = 2) -> str:
    """
    Render QR matrix using inverted UTF-8 half-blocks so black modules sit on a bright
    white background (scannable on dark tty1/SSH terminals!).
    """
    n = len(matrix)
    full = n + 2 * quiet
    padded = [[0] * full for _ in range(full)]
    for r in range(n):
        for c in range(n):
            padded[r + quiet][c + quiet] = matrix[r][c]
    lines: List[str] = []
    # 0 = light (white), 1 = dark (black). ANSI: black fg (30) on white bg (47)
    for r in range(0, full, 2):
        row_chars: List[str] = []
        for c in range(full):
            top = padded[r][c]
            bot = padded[r + 1][c] if (r + 1 < full) else 0
            if top and bot:
                row_chars.append("█")
            elif top and not bot:
                row_chars.append("▀")
            elif not top and bot:
                row_chars.append("▄")
            else:
                row_chars.append(" ")
        lines.append("\x1b[30;47m" + "".join(row_chars) + "\x1b[0m")
    return "\n".join(lines)


def render_qr_matrix_lines(matrix: List[List[int]]) -> List[str]:
    return ["".join("1" if v else "0" for v in row) for row in matrix]


# =============================================================================
# CLI Entrypoints
# =============================================================================

def load_latest_meta(log_dir: str = DEFAULT_LOG_DIR) -> Optional[Dict[str, object]]:
    p = os.path.join(log_dir, "crashes", "latest.json")
    if not os.path.isfile(p):
        return None
    try:
        with open(p, "r", encoding="utf-8") as f:
            return json.load(f)
    except Exception:
        return None


def save_latest_meta(meta: Dict[str, object], log_dir: str = DEFAULT_LOG_DIR) -> None:
    crash_dir = os.path.join(log_dir, "crashes")
    os.makedirs(crash_dir, exist_ok=True)
    p = os.path.join(crash_dir, "latest.json")
    tmp = p + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(meta, f, indent=2)
    os.replace(tmp, p)


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="98-Forever Crash & Log Handler")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_col = sub.add_parser("collect", help="Collect a privacy-scrubbed crash .zip bundle")
    p_col.add_argument("--reason", default="manual")
    p_col.add_argument("--log-dir", default=DEFAULT_LOG_DIR)
    p_col.add_argument("--out-dir", default=None)
    p_col.add_argument("--user-dir", default=None)
    p_col.add_argument("--conf", default=CONF_PATH)
    p_col.add_argument("--quiet", action="store_true")
    p_col.add_argument("--json", action="store_true")

    p_up = sub.add_parser("upload", help="Upload scrubbed crash log to paste & build GitHub Issue QR")
    p_up.add_argument("--log-dir", default=DEFAULT_LOG_DIR)
    p_up.add_argument("--bundle", default=None, help="Specific .txt path (default: latest or fresh collect)")
    p_up.add_argument("--reason", default="manual")
    p_up.add_argument("--fresh", action="store_true", help="Collect a fresh bundle before uploading")
    p_up.add_argument("--force", action="store_true", help="Re-upload even if latest bundle already has paste_url")
    p_up.add_argument("--qr", action="store_true", help="Print scannable UTF-8 QR code to terminal")
    p_up.add_argument("--matrix", action="store_true", help="Output structured metadata + 0/1 QR matrix for CIRNO-9 BIOS")
    p_up.add_argument("--json", action="store_true")
    p_up.add_argument("--paste-endpoint", default="", help="Override paste endpoint (testing)")
    p_up.add_argument("--conf", default=CONF_PATH)

    p_open = sub.add_parser("open", help="Collect bundle and open pre-filled GitHub Issue in browser")
    p_open.add_argument("--log-dir", default=DEFAULT_LOG_DIR)
    p_open.add_argument("--reason", default="manual")
    p_open.add_argument("--upload", action="store_true", help="Also upload scrubbed logs to paste")
    p_open.add_argument("--conf", default=CONF_PATH)

    p_st = sub.add_parser("status", help="Show latest crash bundle status")
    p_st.add_argument("--log-dir", default=DEFAULT_LOG_DIR)
    p_st.add_argument("--json", action="store_true")

    p_ack = sub.add_parser("ack", help="Mark latest crash as acknowledged")
    p_ack.add_argument("--log-dir", default=DEFAULT_LOG_DIR)

    p_qr = sub.add_parser("qr", help="Render QR code for an arbitrary URL/string")
    p_qr.add_argument("text")
    p_qr.add_argument("--matrix", action="store_true")

    args = ap.parse_args(argv)

    if args.cmd == "qr":
        mat = qr_encode_matrix(args.text)
        if args.matrix:
            print(f"QR_SIZE={len(mat)}")
            for row in render_qr_matrix_lines(mat):
                print(row)
        else:
            print(render_qr_utf8(mat))
        return 0

    if args.cmd == "status":
        meta = load_latest_meta(args.log_dir)
        if args.json:
            print(json.dumps(meta or {}))
        elif not meta:
            print("No crash bundles recorded.")
        else:
            print(f"Latest: {meta.get('id')} ({meta.get('signature')}) unacked={meta.get('unacked')}")
            print(f"  ZIP:   {meta.get('zip_path')}")
            if meta.get("win98_path"):
                print(f"  Win98: {meta.get('win98_path')}")
            if meta.get("paste_url"):
                print(f"  Paste: {meta.get('paste_url')}")
            if meta.get("issue_url"):
                print(f"  Issue: {meta.get('issue_url')}")
        return 0

    if args.cmd == "ack":
        meta = load_latest_meta(args.log_dir)
        if meta:
            meta["unacked"] = False
            save_latest_meta(meta, args.log_dir)
        return 0

    if args.cmd == "collect":
        meta = collect_crash_bundle(
            reason=args.reason,
            log_dir=args.log_dir,
            out_dir=args.out_dir,
            user_dir=args.user_dir,
            conf_path=args.conf,
        )
        if args.json:
            print(json.dumps(meta, indent=2))
        elif not args.quiet:
            print(f"Crash bundle saved: {meta['zip_path']}")
            if meta.get("win98_path"):
                print(f"Win98 path:         {meta['win98_path']}")
            print(f"Signature:          {meta['signature']}")
        return 0

    if args.cmd == "upload":
        meta = None if args.fresh else load_latest_meta(args.log_dir)
        # If last-crash.log is newer than the latest collected bundle, recollect fresh!
        last_crash_p = os.path.join(args.log_dir, "last-crash.log")
        latest_json_p = os.path.join(args.log_dir, "crashes", "latest.json")
        if (meta and not args.bundle and os.path.isfile(last_crash_p)
                and os.path.isfile(latest_json_p)
                and os.path.getmtime(last_crash_p) > os.path.getmtime(latest_json_p) + 1.0):
            meta = None

        txt_path = args.bundle
        if txt_path and os.path.isfile(txt_path):
            if not meta or meta.get("txt_path") != txt_path:
                meta = {
                    "id": os.path.splitext(os.path.basename(txt_path))[0],
                    "reason": args.reason,
                    "signature": args.reason,
                    "version": get_installed_version(),
                    "gpu": detect_hardware_summary()["gpu"],
                    "txt_path": txt_path,
                    "zip_path": "",
                    "win98_path": "",
                    "repo": get_update_repo(args.conf),
                }
        elif not meta or not os.path.isfile(str(meta.get("txt_path", ""))):
            meta = collect_crash_bundle(reason=args.reason, log_dir=args.log_dir, conf_path=args.conf)
            txt_path = str(meta["txt_path"])
        else:
            txt_path = str(meta["txt_path"])

        paste_url = str(meta.get("paste_url") or "")
        provider = str(meta.get("paste_provider") or "cached")
        if args.force or not paste_url:
            with open(txt_path, "r", encoding="utf-8", errors="ignore") as f:
                body = f.read()
            paste_url, provider = upload_to_paste(body, custom_endpoint=args.paste_endpoint)
            meta["paste_url"] = paste_url
            meta["paste_provider"] = provider

        issue_url = build_github_issue_url(
            repo=str(meta.get("repo") or get_update_repo(args.conf)),
            version=str(meta.get("version") or get_installed_version()),
            signature=str(meta.get("signature") or meta.get("reason") or "crash"),
            gpu=str(meta.get("gpu") or "unknown"),
            paste_url=paste_url,
            compact_for_qr=True,
            win98_zip_path=str(meta.get("win98_path") or ""),
        )
        meta["issue_url"] = issue_url
        save_latest_meta(meta, args.log_dir)

        mat = qr_encode_matrix(issue_url)
        if args.matrix:
            print(f"PASTE_URL={paste_url}")
            print(f"PROVIDER={provider}")
            print(f"ISSUE_URL={issue_url}")
            print(f"ZIP_PATH={meta.get('zip_path', '')}")
            print(f"SIGNATURE={meta.get('signature', '')}")
            print(f"QR_SIZE={len(mat)}")
            for row in render_qr_matrix_lines(mat):
                print(row)
        elif args.json:
            out = dict(meta)
            out["qr_size"] = len(mat)
            print(json.dumps(out, indent=2))
        else:
            print(f"Uploaded scrubbed logs ({provider}): {paste_url}")
            print(f"GitHub Issue URL: {issue_url}")
            if meta.get("zip_path"):
                print(f"Local ZIP bundle: {meta['zip_path']}")
            if args.qr:
                print("")
                print("Scan this QR code with your phone to open the pre-filled GitHub Issue:")
                print(render_qr_utf8(mat))
        return 0

    if args.cmd == "open":
        meta = load_latest_meta(args.log_dir)
        if not meta or not meta.get("unacked") or not os.path.isfile(str(meta.get("zip_path", ""))):
            meta = collect_crash_bundle(reason=args.reason, log_dir=args.log_dir, conf_path=args.conf)
        paste_url = str(meta.get("paste_url") or "")
        if args.upload and not paste_url:
            try:
                with open(str(meta["txt_path"]), "r", encoding="utf-8", errors="ignore") as f:
                    paste_url, provider = upload_to_paste(f.read())
                meta["paste_url"] = paste_url
                meta["paste_provider"] = provider
            except Exception as e:
                print(f"WARN: Paste upload failed ({e}); opening browser with local ZIP instructions.", file=sys.stderr)
        issue_url = build_github_issue_url(
            repo=str(meta.get("repo") or get_update_repo(args.conf)),
            version=str(meta.get("version") or get_installed_version()),
            signature=str(meta.get("signature") or meta.get("reason") or "manual"),
            gpu=str(meta.get("gpu") or "unknown"),
            paste_url=paste_url,
            compact_for_qr=False,
            win98_zip_path=str(meta.get("win98_path") or meta.get("zip_path") or ""),
        )
        meta["issue_url"] = issue_url
        meta["unacked"] = False
        save_latest_meta(meta, args.log_dir)

        opener = "/usr/local/bin/portal-open" if os.path.isfile("/usr/local/bin/portal-open") else shutil.which("xdg-open")
        if opener:
            try:
                subprocess.Popen([opener, issue_url], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            except Exception as e:
                print(f"WARN: Could not launch browser ({e})", file=sys.stderr)
        print(f"Crash bundle: {meta.get('win98_path') or meta.get('zip_path')}")
        if paste_url:
            print(f"Paste URL:    {paste_url}")
        print(f"GitHub URL:   {issue_url}")
        return 0

    return 1


if __name__ == "__main__":
    sys.exit(main())
