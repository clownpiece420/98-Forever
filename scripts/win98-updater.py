#!/usr/bin/env python3
"""
/usr/local/bin/win98-updater - Zero-Infrastructure GitHub Releases Updater & Win98 Driver Sync

Features:
  - Checks GitHub Releases API (default: clownpiece420/98-Forever) over HTTPS
    for newer releases (supports stable & prerelease channels).
  - Downloads win98-virtio-appliance_<ver>_amd64.deb + SHA256SUMS.txt and enforces
    strict SHA-256 verification before touching host or guest.
  - Takes an automatic Baka-Proof QCOW2 pre-update snapshot before upgrading.
  - Extracts updated Pure-VirtIO Win98 SE guest drivers/tools from deploy.iso
    inside the verified .deb and stages changed binaries into C:\\98UPD\\ +
    C:\\WINDOWS\\WININIT.INI (8.3 short paths) over live /mnt/win98/C so ONE reboot
    updates BOTH the Linux host stack AND all locked Ring-0 Win98 drivers/DLLs!
  - Also supports deferred post-boot guest sync (`sync-guest`) if the host was
    updated while Win98 was stopped, and `rollback` to previous cached .deb + snapshot.

License: MIT (98-Forever Project)
"""

import argparse
import glob
import hashlib
import json
import os
import pwd
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request
from typing import Dict, List, Optional, Tuple

CONF_PATH = "/etc/win98-appliance.conf"
DEFAULT_REPO = "clownpiece420/98-Forever"
DEFAULT_CACHE_DIR = "/var/cache/win98-appliance/updates"
DEFAULT_STATUS_FILE = "/var/lib/win98-disks/.update-status.json"
DEFAULT_DEPLOY_ISO = "/usr/share/win98-appliance/deploy.iso"
DEFAULT_C_MOUNT = "/mnt/win98/C"
QMP_SOCK = "/run/win98-appliance/qmp.sock"
HTTP_TIMEOUT = 20

# Strict 8.3 destination mapping for every Pure-VirtIO Win98 SE guest binary.
# Only files whose SHA-256 differs from the live Win98 C:\ copy are staged.
# (iso_candidates, fuse_rel_path, win98_83_path, staging_83_name)
GUEST_BINARY_MAP: List[Tuple[Tuple[str, ...], str, str, str]] = [
    (("viogpu9/viogpu9.vxd", "viogpu9.vxd"),           "WINDOWS/SYSTEM/VIOGPU9.VXD",           r"C:\WINDOWS\SYSTEM\VIOGPU9.VXD",           "VIOGPU9.VXD"),
    (("viogpu9/viogpu9.drv", "viogpu9.drv"),           "WINDOWS/SYSTEM/VIOGPU9.DRV",           r"C:\WINDOWS\SYSTEM\VIOGPU9.DRV",           "VIOGPU9.DRV"),
    (("viogpu9/viogpudd.dll", "viogpudd.dll"),         "WINDOWS/SYSTEM/VIOGPUDD.DLL",          r"C:\WINDOWS\SYSTEM\VIOGPUDD.DLL",          "VIOGPUDD.DLL"),
    (("viogpu9/viogpugl.dll", "viogpugl.dll"),         "WINDOWS/SYSTEM/VIOGPUGL.DLL",          r"C:\WINDOWS\SYSTEM\VIOGPUGL.DLL",          "VIOGPUGL.DLL"),
    (("viogpu9/glide2x.dll", "glide2x.dll"),           "WINDOWS/SYSTEM/GLIDE2X.DLL",           r"C:\WINDOWS\SYSTEM\GLIDE2X.DLL",           "GLIDE2X.DLL"),
    (("viogpu9/glide3x.dll", "glide3x.dll"),           "WINDOWS/SYSTEM/GLIDE3X.DLL",           r"C:\WINDOWS\SYSTEM\GLIDE3X.DLL",           "GLIDE3X.DLL"),
    (("viosnd9/viosnd9.vxd", "viosnd9.vxd"),           "WINDOWS/SYSTEM/VIOSND9.VXD",           r"C:\WINDOWS\SYSTEM\VIOSND9.VXD",           "VIOSND9.VXD"),
    (("viosnd9/viosnd9.drv", "viosnd9.drv"),           "WINDOWS/SYSTEM/VIOSND9.DRV",           r"C:\WINDOWS\SYSTEM\VIOSND9.DRV",           "VIOSND9.DRV"),
    (("vionet9/vionet9.sys", "vionet9.sys"),           "WINDOWS/SYSTEM/VIONET9.SYS",           r"C:\WINDOWS\SYSTEM\VIONET9.SYS",           "VIONET9.SYS"),
    (("viofs9/viofs9.vxd", "viofs9.vxd"),              "WINDOWS/SYSTEM/VIOFS9.VXD",            r"C:\WINDOWS\SYSTEM\VIOFS9.VXD",            "VIOFS9.VXD"),
    (("vmmous9/vmmous9.vxd", "vmmous9.vxd"),           "WINDOWS/SYSTEM/VMMOUS9.VXD",           r"C:\WINDOWS\SYSTEM\VMMOUS9.VXD",           "VMMOUS9.VXD"),
    (("vmmous9/vmmous9d.exe", "vmmous9d.exe"),         "WINDOWS/SYSTEM/VMMOUS9D.EXE",          r"C:\WINDOWS\SYSTEM\VMMOUS9D.EXE",          "VMMOUS9D.EXE"),
    (("vioscsi9/vioscsi9.mpd", "vioscsi9.mpd"),        "WINDOWS/SYSTEM/IOSUBSYS/VIOSCSI9.MPD", r"C:\WINDOWS\SYSTEM\IOSUBSYS\VIOSCSI9.MPD", "VIOSCSI9.MPD"),
    (("portal98/tray98.exe", "tray98.exe"),            "TOOLS/TRAY98.EXE",                     r"C:\TOOLS\TRAY98.EXE",                     "TRAY98.EXE"),
    (("portal98/98media.cpl", "98media.cpl"),          "WINDOWS/SYSTEM/98MEDIA.CPL",           r"C:\WINDOWS\SYSTEM\98MEDIA.CPL",           "98MEDIA.CPL"),
    (("portal98/hostcmd.exe", "hostcmd.exe"),          "TOOLS/HOSTCMD.EXE",                    r"C:\TOOLS\HOSTCMD.EXE",                    "HOSTCMD.EXE"),
    (("portal98/98help.chm", "98HELP.CHM"),            "TOOLS/98HELP.CHM",                     r"C:\TOOLS\98HELP.CHM",                     "98HELP.CHM"),
    (("portal98/98tech.chm", "98TECH.CHM"),            "TOOLS/98TECH.CHM",                     r"C:\TOOLS\98TECH.CHM",                     "98TECH.CHM"),
    (("portal98/portal98.exe", "portal98.exe"),        "TOOLS/PORTAL98.EXE",                   r"C:\TOOLS\PORTAL98.EXE",                   "PORTAL98.EXE"),
    (("portal98/portal_open.exe", "portal_open.exe"),  "TOOLS/PORTALOP.EXE",                   r"C:\TOOLS\PORTALOP.EXE",                   "PORTALOP.EXE"),
    (("portal98/win98bridge.exe", "win98bridge.exe"),  "TOOLS/WIN98BRG.EXE",                   r"C:\TOOLS\WIN98BRG.EXE",                   "WIN98BRG.EXE"),
    (("portal98/virtio98.exe", "VIRTIO98.EXE"),        "TOOLS/VIRTIO98.EXE",                   r"C:\TOOLS\VIRTIO98.EXE",                   "VIRTIO98.EXE"),
]


# =============================================================================
# Config & Version Helpers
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


def get_update_channel(conf_path: str = CONF_PATH) -> str:
    ch = read_conf_var("WIN98_UPDATE_CHANNEL", "stable", conf_path).strip().lower()
    return "prerelease" if ch in ("prerelease", "beta") else "stable"


def get_installed_version(override: str = "") -> str:
    if override:
        return override.lstrip("vV").strip()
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
                v = f.read().strip().lstrip("vV")
                if v:
                    return v
        except OSError:
            pass
    return "1.0.0"


def normalize_ver(v: str) -> str:
    return v.strip().lstrip("vV")


def _parse_ver_tuple(v: str) -> Tuple[Tuple[int, ...], int, str]:
    """Fallback semver-like parser (numeric tuple, prerelease rank 0=pre/1=final, suffix)."""
    s = normalize_ver(v)
    m = re.match(r"^([0-9]+(?:\.[0-9]+)*)(.*)$", s)
    if not m:
        return ((0,), 0, s)
    nums = tuple(int(p) for p in m.group(1).split("."))
    rest = m.group(2).lstrip("-~+")
    is_final = 1 if not rest else 0
    return (nums, is_final, rest)


def version_gt(a: str, b: str) -> bool:
    """Return True iff version a > version b."""
    va, vb = normalize_ver(a), normalize_ver(b)
    if not va or not vb or va == vb:
        return False
    # Map semver prerelease hyphen (1.1.0-rc1) to Debian tilde (1.1.0~rc1) for dpkg
    da = re.sub(r"-([A-Za-z])", r"~\1", va)
    db = re.sub(r"-([A-Za-z])", r"~\1", vb)
    if shutil.which("dpkg"):
        try:
            rc = subprocess.call(
                ["dpkg", "--compare-versions", da, "gt", db],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            return rc == 0
        except Exception:
            pass
    return _parse_ver_tuple(va) > _parse_ver_tuple(vb)


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest().lower()


def assert_safe_url(url: str) -> None:
    if url.startswith("https://"):
        return
    if url.startswith("http://127.0.0.1:") or url.startswith("http://localhost:"):
        return
    raise ValueError(f"Refusing insecure non-HTTPS URL: {url}")


def _github_auth_headers(url: str, extra: Optional[Dict[str, str]] = None) -> Dict[str, str]:
    headers = dict(extra or {})
    tok = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN") or ""
    if tok and (url.startswith("https://api.github.com/") or url.startswith("https://github.com/")):
        headers["Authorization"] = f"Bearer {tok}"
    return headers


def http_get_json(url: str, ua: str) -> object:
    assert_safe_url(url)
    headers = _github_auth_headers(url, {
        "User-Agent": ua,
        "Accept": "application/vnd.github+json",
        "X-GitHub-Api-Version": "2022-11-28",
    })
    req = urllib.request.Request(url, headers=headers)
    with urllib.request.urlopen(req, timeout=HTTP_TIMEOUT) as resp:
        return json.loads(resp.read(2 * 1024 * 1024).decode("utf-8", "ignore"))


def http_get_text(url: str, ua: str) -> str:
    assert_safe_url(url)
    extra = {"User-Agent": ua}
    if url.startswith("https://api.github.com/"):
        extra["Accept"] = "application/octet-stream"
    req = urllib.request.Request(url, headers=_github_auth_headers(url, extra))
    with urllib.request.urlopen(req, timeout=HTTP_TIMEOUT) as resp:
        return resp.read(512 * 1024).decode("utf-8", "ignore")


def http_download_file(url: str, dst_path: str, ua: str) -> str:
    """Stream download to dst_path.part, return SHA-256 hex digest, and atomically rename."""
    assert_safe_url(url)
    os.makedirs(os.path.dirname(dst_path), exist_ok=True)
    part_path = dst_path + ".part"
    extra = {"User-Agent": ua}
    if url.startswith("https://api.github.com/"):
        extra["Accept"] = "application/octet-stream"
    req = urllib.request.Request(url, headers=_github_auth_headers(url, extra))
    h = hashlib.sha256()
    with urllib.request.urlopen(req, timeout=60) as resp, open(part_path, "wb") as out:
        while True:
            buf = resp.read(65536)
            if not buf:
                break
            h.update(buf)
            out.write(buf)
    os.replace(part_path, dst_path)
    return h.hexdigest().lower()


def parse_sha256sums(text: str) -> Dict[str, str]:
    out: Dict[str, str] = {}
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        m = re.match(r"^([0-9a-fA-F]{64})\s+\*?(.+)$", line)
        if m:
            digest = m.group(1).lower()
            fname = os.path.basename(m.group(2).strip())
            out[fname] = digest
    return out


# =============================================================================
# GitHub Releases Check & Download
# =============================================================================

def select_release(
    repo: str,
    channel: str = "stable",
    target_tag: str = "",
    api_base: str = "https://api.github.com",
    installed_ver: str = "",
) -> Dict[str, object]:
    ua = f"98-Forever/{installed_ver or '1.0.0'} (updater)"
    base = api_base.rstrip("/")
    if target_tag:
        tag_q = urllib.parse.quote(target_tag, safe="")
        rel = http_get_json(f"{base}/repos/{repo}/releases/tags/{tag_q}", ua)
    elif channel == "prerelease":
        rels = http_get_json(f"{base}/repos/{repo}/releases?per_page=10", ua)
        if not isinstance(rels, list):
            raise RuntimeError("Unexpected GitHub releases list payload")
        rel = None
        for r in rels:
            if isinstance(r, dict) and not r.get("draft"):
                rel = r
                break
        if rel is None:
            raise RuntimeError("No published releases found")
    else:
        rel = http_get_json(f"{base}/repos/{repo}/releases/latest", ua)

    if not isinstance(rel, dict):
        raise RuntimeError("Unexpected GitHub release payload")

    tag = str(rel.get("tag_name") or "").strip()
    latest_ver = normalize_ver(tag)
    assets = rel.get("assets") or []

    deb_asset = None
    sha_asset = None
    for a in assets:
        if not isinstance(a, dict):
            continue
        name = str(a.get("name") or "")
        if re.fullmatch(r"win98-virtio-appliance_[0-9A-Za-z._~+-]+_amd64\.deb", name):
            deb_asset = a
        elif name in ("SHA256SUMS.txt", "SHA256SUMS"):
            sha_asset = a

    inst = installed_ver or get_installed_version()
    avail = bool(latest_ver and version_gt(latest_ver, inst))
    body_text = str(rel.get("body") or "").strip()
    preview_lines = [ln.strip() for ln in body_text.splitlines() if ln.strip()][:6]

    use_api_dl = bool(os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN"))
    deb_dl_key = "url" if (use_api_dl and deb_asset and deb_asset.get("url")) else "browser_download_url"
    sha_dl_key = "url" if (use_api_dl and sha_asset and sha_asset.get("url")) else "browser_download_url"
    return {
        "checked_at": time.strftime("%Y-%m-%d %H:%M:%S %Z"),
        "checked_epoch": int(time.time()),
        "repo": repo,
        "channel": channel,
        "installed": inst,
        "latest": latest_ver,
        "tag": tag,
        "prerelease": bool(rel.get("prerelease")),
        "update_available": avail,
        "release_name": str(rel.get("name") or tag),
        "release_url": str(rel.get("html_url") or f"https://github.com/{repo}/releases/tag/{tag}"),
        "deb_name": str(deb_asset.get("name")) if deb_asset else "",
        "deb_url": str(deb_asset.get(deb_dl_key)) if deb_asset else "",
        "deb_size": int(deb_asset.get("size") or 0) if deb_asset else 0,
        "sha256_name": str(sha_asset.get("name")) if sha_asset else "",
        "sha256_url": str(sha_asset.get(sha_dl_key)) if sha_asset else "",
        "notes_preview": "\n".join(preview_lines),
        "offline": False,
        "error": "",
    }


def save_status_cache(status: Dict[str, object], path: str = DEFAULT_STATUS_FILE) -> None:
    try:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        tmp = path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(status, f, indent=2)
        os.replace(tmp, path)
    except OSError:
        pass


def load_status_cache(path: str = DEFAULT_STATUS_FILE) -> Optional[Dict[str, object]]:
    if not os.path.isfile(path):
        return None
    try:
        with open(path, "r", encoding="utf-8") as f:
            return json.load(f)
    except Exception:
        return None


def download_verified_deb(
    rel_info: Dict[str, object],
    cache_dir: str = DEFAULT_CACHE_DIR,
) -> str:
    deb_name = str(rel_info.get("deb_name") or "")
    deb_url = str(rel_info.get("deb_url") or "")
    sha_url = str(rel_info.get("sha256_url") or "")
    if not deb_name or not deb_url:
        raise RuntimeError(f"Release {rel_info.get('tag')} has no win98-virtio-appliance_*_amd64.deb asset")
    if not sha_url:
        raise RuntimeError(f"Release {rel_info.get('tag')} is missing SHA256SUMS.txt (refusing unverified update)")

    ua = f"98-Forever/{rel_info.get('installed', '1.0.0')} (updater)"
    sums_text = http_get_text(sha_url, ua)
    sums = parse_sha256sums(sums_text)
    expected_sha = sums.get(deb_name)
    if not expected_sha:
        raise RuntimeError(f"SHA256SUMS.txt does not contain an entry for {deb_name}")

    os.makedirs(cache_dir, exist_ok=True)
    deb_path = os.path.join(cache_dir, deb_name)
    if os.path.isfile(deb_path) and sha256_file(deb_path) == expected_sha:
        print(f"[updater] Using verified cached package: {deb_path}")
    else:
        print(f"[updater] Downloading {deb_name} ({int(rel_info.get('deb_size') or 0) / 1048576:.2f} MiB)...")
        got_sha = http_download_file(deb_url, deb_path, ua)
        if got_sha != expected_sha:
            try:
                os.unlink(deb_path)
            except OSError:
                pass
            raise RuntimeError(f"SHA-256 mismatch for {deb_name}: expected {expected_sha}, got {got_sha}")
        print(f"[updater] SHA-256 verified OK: {got_sha[:16]}...")

    # Sanity-check Debian archive metadata before touching system
    if shutil.which("dpkg-deb"):
        rc = subprocess.call(["dpkg-deb", "--info", deb_path], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if rc != 0:
            raise RuntimeError(f"Downloaded file is not a valid Debian package: {deb_path}")
    return deb_path


# =============================================================================
# Atomic Win98 SE Guest Driver Staging (C:\98UPD\ + C:\WINDOWS\WININIT.INI)
# =============================================================================

def _find_case_insensitive_file(root: str, rel_candidates: Tuple[str, ...]) -> Optional[str]:
    # Build lowercase map once if needed
    for cand in rel_candidates:
        direct = os.path.join(root, cand)
        if os.path.isfile(direct):
            return direct
    wanted = {c.lower() for c in rel_candidates}
    wanted_base = {os.path.basename(c).lower() for c in rel_candidates}
    for dirpath, _, filenames in os.walk(root):
        for fn in filenames:
            full = os.path.join(dirpath, fn)
            rel = os.path.relpath(full, root).replace("\\", "/").lower()
            if rel in wanted or fn.lower() in wanted_base:
                return full
    return None


def _resolve_existing_ci(root: str, rel_path: str) -> str:
    """Resolve case-insensitive path under FUSE/Linux dir, falling back to requested case."""
    cur = root
    parts = [p for p in rel_path.split("/") if p]
    for idx, part in enumerate(parts):
        cand = os.path.join(cur, part)
        if os.path.exists(cand):
            cur = cand
            continue
        matched = None
        if os.path.isdir(cur):
            try:
                for entry in os.listdir(cur):
                    if entry.lower() == part.lower():
                        matched = os.path.join(cur, entry)
                        break
            except OSError:
                pass
        if matched:
            cur = matched
        else:
            return os.path.join(cur, *parts[idx:])
    return cur


def extract_deploy_iso_from_deb(deb_path: str, out_iso_path: str) -> bool:
    """Extract usr/share/win98-appliance/deploy.iso from a verified .deb without installing it."""
    if not shutil.which("dpkg-deb") or not shutil.which("tar"):
        return False
    for member in ("./usr/share/win98-appliance/deploy.iso", "usr/share/win98-appliance/deploy.iso"):
        p1 = subprocess.Popen(["dpkg-deb", "--fsys-tarfile", deb_path], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        p2 = None
        try:
            with open(out_iso_path, "wb") as out:
                p2 = subprocess.Popen(["tar", "-xOf", "-", member], stdin=p1.stdout, stdout=out, stderr=subprocess.DEVNULL)
                assert p1.stdout is not None
                p1.stdout.close()
                rc2 = p2.wait()
                p1.wait()
            if rc2 == 0 and os.path.isfile(out_iso_path) and os.path.getsize(out_iso_path) > 32768:
                return True
        finally:
            for proc in (p2, p1):
                if proc is not None and proc.poll() is None:
                    try:
                        proc.kill()
                        proc.wait(timeout=2)
                    except Exception:
                        pass
    return False


def extract_iso_to_dir(iso_path: str, dst_dir: str) -> None:
    if not os.path.isfile(iso_path):
        raise FileNotFoundError(f"deploy.iso not found: {iso_path}")
    if shutil.which("xorriso"):
        rc = subprocess.call(
            ["xorriso", "-osirrox", "on", "-indev", iso_path, "-extract", "/", dst_dir],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        if rc == 0:
            return
    if shutil.which("bsdtar"):
        rc = subprocess.call(["bsdtar", "-xf", iso_path, "-C", dst_dir], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if rc == 0:
            return
    raise RuntimeError("Neither xorriso nor bsdtar could extract deploy.iso")


def stage_guest_drivers(
    iso_path: str,
    version: str,
    c_mount: str = DEFAULT_C_MOUNT,
    check_only: bool = False,
) -> Dict[str, object]:
    """
    Compare Pure-VirtIO binaries in deploy.iso against live Win98 C:\\ (/mnt/win98/C).
    Stages changed files into C:\\98UPD\\ and writes C:\\WINDOWS\\WININIT.INI [rename]
    (strict 8.3 short paths, CRLF) so Win98's WININIT.EXE atomically swaps all locked
    Ring-0 drivers/DLLs/EXEs before VMM32 loads on next boot!
    """
    win_dir = _resolve_existing_ci(c_mount, "WINDOWS")
    sys_dir = _resolve_existing_ci(c_mount, "WINDOWS/SYSTEM")
    if not (os.path.isdir(win_dir) and os.path.isdir(sys_dir)):
        return {"mounted": False, "staged_count": 0, "staged_files": [], "version": version}

    with tempfile.TemporaryDirectory(prefix="win98-iso-") as tmpdir:
        extract_iso_to_dir(iso_path, tmpdir)

        changed: List[Tuple[str, str, str, str]] = []
        for iso_cands, fuse_rel, win98_dst, stage_name in GUEST_BINARY_MAP:
            src_file = _find_case_insensitive_file(tmpdir, iso_cands)
            if not src_file:
                continue
            dst_file = _resolve_existing_ci(c_mount, fuse_rel)
            # Only update optional components if parent directory exists (e.g. TOOLS/)
            if not os.path.isdir(os.path.dirname(dst_file)):
                continue
            if os.path.isfile(dst_file):
                if sha256_file(src_file) == sha256_file(dst_file):
                    continue
            else:
                # For brand-new optional drivers (e.g. glide2x.dll, viogpugl.dll), install them too!
                pass
            changed.append((src_file, fuse_rel, win98_dst, stage_name))

        # Check VERSION.TXT
        ver_path = _resolve_existing_ci(c_mount, "DRIVERS/VERSION.TXT")
        cur_guest_ver = ""
        if os.path.isfile(ver_path):
            try:
                cur_guest_ver = open(ver_path, "r", encoding="utf-8", errors="ignore").read().strip()
            except OSError:
                pass

        if check_only:
            return {
                "mounted": True,
                "staged_count": len(changed),
                "staged_files": [x[3] for x in changed],
                "guest_version": cur_guest_ver,
                "target_version": version,
                "needs_sync": bool(changed),
            }

        if not changed:
            # Update VERSION.TXT directly if C:\DRIVERS exists
            drv_dir = _resolve_existing_ci(c_mount, "DRIVERS")
            if os.path.isdir(drv_dir) and cur_guest_ver != version:
                try:
                    with open(os.path.join(drv_dir, "VERSION.TXT"), "w", encoding="ascii", newline="\r\n") as vf:
                        vf.write(f"{version}\n")
                except OSError:
                    pass
            return {
                "mounted": True,
                "staged_count": 0,
                "staged_files": [],
                "guest_version": version,
                "target_version": version,
                "needs_reboot": False,
            }

        stage_dir = _resolve_existing_ci(c_mount, "98UPD")
        os.makedirs(stage_dir, exist_ok=True)
        # Clean any stale leftovers from previous updates
        for old_fn in os.listdir(stage_dir):
            try:
                os.unlink(os.path.join(stage_dir, old_fn))
            except OSError:
                pass

        rename_lines: List[str] = []
        staged_names: List[str] = []
        for src_file, _, win98_dst, stage_name in changed:
            dst_stage = os.path.join(stage_dir, stage_name)
            shutil.copyfile(src_file, dst_stage)
            rename_lines.append(f"{win98_dst}=C:\\98UPD\\{stage_name}")
            staged_names.append(stage_name)

        # Stage VERSION.TXT through WININIT.INI too so version only bumps once WININIT runs!
        drv_dir = _resolve_existing_ci(c_mount, "DRIVERS")
        if os.path.isdir(drv_dir):
            ver_stage = os.path.join(stage_dir, "VERSION.TXT")
            with open(ver_stage, "w", encoding="ascii", newline="\r\n") as vf:
                vf.write(f"{version}\n")
            rename_lines.append(r"C:\DRIVERS\VERSION.TXT=C:\98UPD\VERSION.TXT")

        # Merge cleanly with any existing C:\WINDOWS\WININIT.INI [rename] entries
        wininit_path = _resolve_existing_ci(win_dir, "WININIT.INI")
        preserved: List[str] = []
        if os.path.isfile(wininit_path):
            try:
                in_ren = False
                new_dsts = {ln.split("=", 1)[0].upper() for ln in rename_lines}
                for raw in open(wininit_path, "r", encoding="cp1252", errors="ignore"):
                    s = raw.strip()
                    if s.lower() == "[rename]":
                        in_ren = True
                        continue
                    if s.startswith("["):
                        in_ren = False
                        continue
                    if in_ren and "=" in s:
                        k = s.split("=", 1)[0].strip().upper()
                        if k not in new_dsts:
                            preserved.append(s)
            except OSError:
                pass

        with open(wininit_path, "wb") as wf:
            wf.write(b"[rename]\r\n")
            for ln in preserved + rename_lines:
                wf.write((ln + "\r\n").encode("ascii", errors="ignore"))

        return {
            "mounted": True,
            "staged_count": len(staged_names),
            "staged_files": staged_names,
            "wininit_path": wininit_path,
            "target_version": version,
            "needs_reboot": True,
        }


# =============================================================================
# Full Host + Guest Update & Rollback Workflow
# =============================================================================

def qmp_graceful_shutdown(timeout_sec: float = 20.0) -> bool:
    if not os.path.exists(QMP_SOCK):
        return False
    try:
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.settimeout(3.0)
        s.connect(QMP_SOCK)
        s.recv(4096)
        s.sendall(b'{"execute":"qmp_capabilities"}\n')
        s.recv(4096)
        s.sendall(b'{"execute":"system_powerdown"}\n')
        s.recv(4096)
        s.close()
    except Exception:
        return False
    deadline = time.time() + timeout_sec
    while time.time() < deadline:
        if not os.path.exists(QMP_SOCK):
            return True
        time.sleep(0.5)
    return False


def create_pre_update_snapshot(disk_path: str, old_ver: str, new_ver: str) -> str:
    if not disk_path or not os.path.isfile(disk_path):
        return ""
    if not shutil.which("qemu-img"):
        return ""
    ts = time.strftime("%Y%m%d-%H%M")
    safe_old = re.sub(r"[^0-9A-Za-z._-]", "", old_ver)[:16] or "prev"
    safe_new = re.sub(r"[^0-9A-Za-z._-]", "", new_ver)[:16] or "new"
    snap_name = f"pre-update-{safe_old}-to-{safe_new}-{ts}"
    print(f"[updater] Creating Baka-Proof QCOW2 snapshot: {snap_name}...")
    rc = subprocess.call(["qemu-img", "snapshot", "-c", snap_name, disk_path])
    if rc != 0:
        print("[updater] WARN: qemu-img snapshot returned non-zero (continuing safely).", file=sys.stderr)
        return ""
    return snap_name


def apply_update(args: argparse.Namespace) -> int:
    if os.geteuid() != 0 and not args.dry_run:
        print("ERROR: Applying host updates requires root (use: sudo win98-ctl update)", file=sys.stderr)
        return 1

    repo = get_update_repo(args.conf)
    channel = "prerelease" if args.prerelease else get_update_channel(args.conf)
    installed = get_installed_version(args.installed_version)

    print(f"[updater] Checking GitHub Releases ({repo}, channel={channel}, installed=v{installed})...")
    rel = select_release(
        repo=repo,
        channel=channel,
        target_tag=args.version or "",
        api_base=args.api_url,
        installed_ver=installed,
    )
    save_status_cache(rel, args.status_file)

    if not args.version and not rel["update_available"] and not args.force:
        print(f"[updater] Already up to date (installed v{installed}, latest v{rel['latest']}).")
        return 0

    print(f"[updater] Found release: {rel['release_name']} (v{rel['latest']})")
    if not args.yes and not args.dry_run:
        ans = input(f"Download and install v{rel['latest']} (with automatic QCOW2 snapshot)? [y/N]: ").strip().lower()
        if ans not in ("y", "yes"):
            print("[updater] Cancelled.")
            return 0

    deb_path = download_verified_deb(rel, cache_dir=args.cache_dir)

    if args.dry_run:
        print(f"[updater] DRY-RUN complete: verified {deb_path}")
        return 0

    svc_user = read_conf_var("WIN98_USER", "win98", args.conf)
    disk_dir = read_conf_var("WIN98_DISK_DIR", "/var/lib/win98-disks", args.conf)
    disk_path = read_conf_var("WIN98_DISK_IMAGE", os.path.join(disk_dir, "win98.qcow2"), args.conf)
    c_mount = read_conf_var("WIN98_C_MOUNT", DEFAULT_C_MOUNT, args.conf)

    # 1. If Win98 is live right now, pre-stage updated Win98 drivers via WININIT.INI
    #    BEFORE stopping the VM so ONE single reboot activates both host + guest!
    guest_staged = False
    was_active = (subprocess.call(["systemctl", "is-active", "--quiet", "win98-appliance.service"]) == 0)
    if was_active and os.path.ismount(c_mount):
        with tempfile.TemporaryDirectory(prefix="win98-deb-iso-") as tmpdir:
            tmp_iso = os.path.join(tmpdir, "deploy.iso")
            if extract_deploy_iso_from_deb(deb_path, tmp_iso):
                os.chmod(tmpdir, 0o755)
                os.chmod(tmp_iso, 0o644)
                print("[updater] Pre-staging updated Win98 guest drivers into C:\\98UPD\\ + WININIT.INI...")
                try:
                    out = subprocess.check_output(
                        ["sudo", "-u", svc_user, sys.executable, os.path.abspath(__file__),
                         "stage-guest", "--iso", tmp_iso, "--version", str(rel["latest"]),
                         "--c-mount", c_mount, "--json"],
                        stderr=subprocess.STDOUT,
                        timeout=45,
                    ).decode("utf-8", "ignore")
                    res = json.loads(out.strip().splitlines()[-1])
                    cnt = int(res.get("staged_count") or 0)
                    print(f"[updater] Staged {cnt} updated Win98 driver/tool binaries: {', '.join(res.get('staged_files') or []) or 'none (already current)'}")
                    guest_staged = True
                except Exception as e:
                    print(f"[updater] WARN: Online guest pre-stage skipped ({e}); will sync on next boot.", file=sys.stderr)

    # 2. Gracefully shut down Win98 & stop service so QCOW2 snapshot is 100% clean
    #    (Skip stopping service when invoked with --no-restart while VM is not running, e.g. from CIRNO-9 BIOS!)
    vm_running = os.path.exists("/run/win98-appliance/qmp.sock")
    stopped_service = False
    if was_active and (vm_running or not args.no_restart):
        print("[updater] Stopping Windows 98 SE cleanly...")
        qmp_graceful_shutdown(timeout_sec=18.0)
        subprocess.call(["systemctl", "stop", "win98-appliance.service"])
        stopped_service = True

    # 3. Take automatic Baka-Proof QCOW2 snapshot
    snap_name = create_pre_update_snapshot(disk_path, installed, str(rel["latest"]))

    # Record rollback metadata
    rb_meta = {
        "updated_at": time.strftime("%Y-%m-%d %H:%M:%S %Z"),
        "from_version": installed,
        "to_version": str(rel["latest"]),
        "snapshot": snap_name,
        "deb_path": deb_path,
        "guest_staged": guest_staged,
    }
    try:
        os.makedirs(args.cache_dir, exist_ok=True)
        with open(os.path.join(args.cache_dir, "last-update.json"), "w", encoding="utf-8") as mf:
            json.dump(rb_meta, mf, indent=2)
    except OSError:
        pass

    # 4. Install verified Debian package
    print(f"[updater] Installing {deb_path}...")
    env = dict(os.environ, DEBIAN_FRONTEND="noninteractive")
    rc = subprocess.call(["apt-get", "install", "-y", "--allow-downgrades", deb_path], env=env)
    if rc != 0:
        print(f"[updater] ERROR: apt-get install failed (rc={rc}). Previous snapshot: {snap_name or 'none'}", file=sys.stderr)
        return rc

    # If guest drivers weren't pre-staged online (e.g. VM was stopped or invoked from CIRNO-9 BIOS),
    # mark pending-guest-sync.json so portal-trayd stages them cleanly on next Win98 boot.
    pending_sync_path = os.path.join(args.cache_dir, "pending-guest-sync.json")
    try:
        if guest_staged:
            if os.path.exists(pending_sync_path):
                os.unlink(pending_sync_path)
        else:
            os.makedirs(args.cache_dir, exist_ok=True)
            with open(pending_sync_path, "w", encoding="utf-8") as pf:
                json.dump({"target_version": str(rel["latest"]), "created_at": time.strftime("%Y-%m-%d %H:%M:%S")}, pf)
            os.chmod(pending_sync_path, 0o666)
    except OSError:
        pass

    # Refresh cached status to show up-to-date
    rel["installed"] = str(rel["latest"])
    rel["update_available"] = False
    save_status_cache(rel, args.status_file)

    # 5. Restart appliance service (unless --no-restart)
    if stopped_service and not args.no_restart:
        print("[updater] Restarting win98-appliance.service...")
        subprocess.call(["systemctl", "start", "win98-appliance.service"])

    print(f"[updater] Successfully updated 98-Forever: v{installed} -> v{rel['latest']}!")
    if snap_name:
        print(f"[updater] Pre-update snapshot saved: {snap_name} (revert via CIRNO-9 BIOS or 'sudo win98-ctl rollback')")
    return 0


def rollback_update(args: argparse.Namespace) -> int:
    disk_dir = read_conf_var("WIN98_DISK_DIR", "/var/lib/win98-disks", args.conf)
    disk_path = read_conf_var("WIN98_DISK_IMAGE", os.path.join(disk_dir, "win98.qcow2"), args.conf)
    last_path = os.path.join(args.cache_dir, "last-update.json")
    rb = {}
    if os.path.isfile(last_path):
        try:
            rb = json.load(open(last_path, "r", encoding="utf-8"))
        except Exception:
            pass

    if args.list:
        print("=== Cached .deb packages ===")
        for p in sorted(glob.glob(os.path.join(args.cache_dir, "win98-virtio-appliance_*.deb"))):
            print(" ", os.path.basename(p))
        print("=== QCOW2 pre-update snapshots ===")
        if os.path.isfile(disk_path) and shutil.which("qemu-img"):
            out = subprocess.check_output(["qemu-img", "snapshot", "-l", disk_path]).decode("utf-8", "ignore")
            for ln in out.splitlines():
                if "pre-update-" in ln or ln.startswith("ID"):
                    print(" ", ln)
        if rb:
            print(f"=== Last update ===\n  v{rb.get('from_version')} -> v{rb.get('to_version')} (snap={rb.get('snapshot')})")
        return 0

    if os.geteuid() != 0:
        print("ERROR: Rollback requires root (use: sudo win98-ctl rollback)", file=sys.stderr)
        return 1

    snap = args.snapshot or str(rb.get("snapshot") or "")
    from_ver = str(rb.get("from_version") or "")
    prev_deb = os.path.join(args.cache_dir, f"win98-virtio-appliance_{from_ver}_amd64.deb") if from_ver else ""

    if not snap and not (prev_deb and os.path.isfile(prev_deb)):
        print("ERROR: No pre-update snapshot or cached previous .deb found.", file=sys.stderr)
        return 1

    was_active = (subprocess.call(["systemctl", "is-active", "--quiet", "win98-appliance.service"]) == 0)
    if was_active:
        print("[rollback] Stopping win98-appliance.service...")
        qmp_graceful_shutdown(timeout_sec=15.0)
        subprocess.call(["systemctl", "stop", "win98-appliance.service"])

    if snap and os.path.isfile(disk_path):
        print(f"[rollback] Applying QCOW2 snapshot: {snap}...")
        rc = subprocess.call(["qemu-img", "snapshot", "-a", snap, disk_path])
        if rc != 0:
            print(f"[rollback] ERROR: Failed to restore snapshot {snap}", file=sys.stderr)
            return rc

    if prev_deb and os.path.isfile(prev_deb):
        print(f"[rollback] Restoring cached package: {os.path.basename(prev_deb)}...")
        env = dict(os.environ, DEBIAN_FRONTEND="noninteractive")
        subprocess.call(["apt-get", "install", "-y", "--allow-downgrades", prev_deb], env=env)
    elif from_ver:
        print(f"[rollback] Note: previous .deb for v{from_ver} not cached locally; run 'sudo win98-ctl update --version v{from_ver}' if you also want to downgrade the host package.")

    if was_active and not args.no_restart:
        subprocess.call(["systemctl", "start", "win98-appliance.service"])
    print("[rollback] Rollback complete.")
    return 0


# =============================================================================
# CLI Entrypoint
# =============================================================================

def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="98-Forever GitHub Releases Updater")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_chk = sub.add_parser("check", help="Check GitHub Releases for newer 98-Forever version")
    p_chk.add_argument("--prerelease", action="store_true")
    p_chk.add_argument("--json", action="store_true")
    p_chk.add_argument("--conf", default=CONF_PATH)
    p_chk.add_argument("--status-file", default=DEFAULT_STATUS_FILE)
    p_chk.add_argument("--api-url", default="https://api.github.com")
    p_chk.add_argument("--installed-version", default="")

    p_app = sub.add_parser("apply", help="Download, SHA-256 verify, snapshot, and apply update")
    p_app.add_argument("--version", default="", help="Specific release tag (e.g. v1.0.1)")
    p_app.add_argument("--prerelease", action="store_true")
    p_app.add_argument("--yes", "-y", action="store_true")
    p_app.add_argument("--force", action="store_true", help="Reinstall even if already on latest")
    p_app.add_argument("--no-restart", action="store_true")
    p_app.add_argument("--dry-run", action="store_true")
    p_app.add_argument("--conf", default=CONF_PATH)
    p_app.add_argument("--cache-dir", default=DEFAULT_CACHE_DIR)
    p_app.add_argument("--status-file", default=DEFAULT_STATUS_FILE)
    p_app.add_argument("--api-url", default="https://api.github.com")
    p_app.add_argument("--installed-version", default="")

    p_sg = sub.add_parser("stage-guest", help="Stage updated Win98 guest drivers via C:\\98UPD\\ + WININIT.INI")
    p_sg.add_argument("--iso", default=DEFAULT_DEPLOY_ISO)
    p_sg.add_argument("--version", default="")
    p_sg.add_argument("--c-mount", default=DEFAULT_C_MOUNT)
    p_sg.add_argument("--check", action="store_true")
    p_sg.add_argument("--json", action="store_true")

    p_st = sub.add_parser("status", help="Show cached update status without network access")
    p_st.add_argument("--status-file", default=DEFAULT_STATUS_FILE)
    p_st.add_argument("--json", action="store_true")

    p_rb = sub.add_parser("rollback", help="Roll back to pre-update QCOW2 snapshot & cached .deb")
    p_rb.add_argument("--list", action="store_true")
    p_rb.add_argument("--snapshot", default="")
    p_rb.add_argument("--no-restart", action="store_true")
    p_rb.add_argument("--conf", default=CONF_PATH)
    p_rb.add_argument("--cache-dir", default=DEFAULT_CACHE_DIR)

    args = ap.parse_args(argv)

    if args.cmd == "status":
        st = load_status_cache(args.status_file) or {
            "installed": get_installed_version(),
            "latest": "",
            "update_available": False,
            "checked_at": "never",
        }
        if args.json:
            print(json.dumps(st, indent=2))
        else:
            print(f"Installed : v{st.get('installed')}")
            print(f"Latest    : {('v' + str(st['latest'])) if st.get('latest') else '(unchecked)'}")
            print(f"Status    : {'UPDATE AVAILABLE' if st.get('update_available') else 'Up to date'}")
            print(f"Checked   : {st.get('checked_at')}")
        return 0

    if args.cmd == "check":
        repo = get_update_repo(args.conf)
        channel = "prerelease" if args.prerelease else get_update_channel(args.conf)
        installed = get_installed_version(args.installed_version)
        try:
            st = select_release(repo, channel, api_base=args.api_url, installed_ver=installed)
            save_status_cache(st, args.status_file)
            if args.json:
                print(json.dumps(st, indent=2))
            else:
                if st["update_available"]:
                    print(f"Update available: v{st['installed']} -> v{st['latest']} ({st['release_url']})")
                else:
                    print(f"98-Forever is up to date (v{st['installed']}).")
            return 0
        except Exception as e:
            err_st = {
                "checked_at": time.strftime("%Y-%m-%d %H:%M:%S %Z"),
                "repo": repo,
                "channel": channel,
                "installed": installed,
                "latest": "",
                "update_available": False,
                "offline": True,
                "error": str(e),
            }
            if args.json:
                print(json.dumps(err_st, indent=2))
            else:
                print(f"Update check failed ({repo}): {e}", file=sys.stderr)
            return 2

    if args.cmd == "stage-guest":
        ver = args.version or get_installed_version()
        res = stage_guest_drivers(args.iso, ver, c_mount=args.c_mount, check_only=args.check)
        if args.json:
            print(json.dumps(res))
        else:
            if not res.get("mounted"):
                print("Win98 C:\\ is not currently mounted.")
            elif res.get("staged_count"):
                action = "Needs update" if args.check else "Staged via WININIT.INI"
                print(f"{action}: {res['staged_count']} files ({', '.join(res['staged_files'])})")
            else:
                print("Win98 guest drivers are already up to date.")
        return 0

    if args.cmd == "apply":
        return apply_update(args)

    if args.cmd == "rollback":
        return rollback_update(args)

    return 1


if __name__ == "__main__":
    sys.exit(main())
