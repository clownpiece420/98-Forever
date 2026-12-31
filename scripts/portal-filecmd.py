#!/usr/bin/env python3
r"""
/usr/local/bin/portal-filecmd - Host-Side Native File Transfer Engine for Win98 HOSTCMD.EXE

Listens on TCP 127.0.0.1:9901 (Win98 QEMU SLiRP: 10.0.2.2:9901) and executes
directory listings, O(1) renames, FICLONE reflinks, kernel-space copy_file_range()
transfers, recursive moves/deletes, and 64-bit >4 GB file operations directly on
the Linux micro-host — zero file bytes ever traverse VirtIO-9P or Windows 98!
"""
import errno
import fcntl
import json
import os
import pwd
import grp
import re
import secrets
import shutil
import socket
import stat
import struct
import subprocess
import sys
import threading
import time

# =============================================================================
# Wire Protocol Constants (must match drivers/portal98/filecmd_proto.h)
# =============================================================================
FCMD_MAGIC = 0x444D4346  # 'FCMD'
FCMD_PORT = int(os.environ.get("WIN98_FILECMD_PORT", "9901"))
FCMD_MAX_PAYLOAD = 4 * 1024 * 1024

RUN_DIR = "/run/win98-appliance"
HOST_DRIVES_JSON = os.path.join(RUN_DIR, "host-drives.json")
TRAY_SOCK = os.path.join(RUN_DIR, "portal-tray.sock")
BRIDGE_SOCK = os.path.join(RUN_DIR, "win98-bridge.sock")

FMSG_HELLO = 1
FMSG_LIST_ROOTS = 2
FMSG_LIST_DIR = 3
FMSG_START_OP = 4
FMSG_CONFLICT_REPLY = 5
FMSG_CANCEL_OP = 6
FMSG_MKDIR = 7
FMSG_RENAME = 8
FMSG_OPEN_ITEM = 9
FMSG_STAT_ITEM = 10

FMSG_ROOTS_RESP = 101
FMSG_DIR_RESP = 102
FMSG_OP_PROGRESS = 103
FMSG_OP_CONFLICT = 104
FMSG_SIMPLE_RESP = 105
FMSG_STAT_RESP = 106

FOP_COPY = 1
FOP_MOVE = 2
FOP_DELETE = 3

FSTATE_SCANNING = 0
FSTATE_RUNNING = 1
FSTATE_DONE = 2
FSTATE_ERROR = 3
FSTATE_CANCELLED = 4

FPROG_REFLINK = 0x0001
FPROG_FAST_RENAME = 0x0002

FCONFLICT_OVERWRITE = 1
FCONFLICT_OVERWRITE_ALL = 2
FCONFLICT_SKIP = 3
FCONFLICT_SKIP_ALL = 4
FCONFLICT_CANCEL = 5

FOPEN_DEFAULT = 0
FOPEN_EXPLORER = 1
FOPEN_TERMINAL = 2
FOPEN_DRIVES_CPL = 3

FENT_DIR = 0x0001
FENT_SYMLINK = 0x0002
FENT_HIDDEN = 0x0004
FENT_READONLY = 0x0008
FENT_EXEC = 0x0010

FROOT_READONLY = 0x0001
FROOT_WIN98_C = 0x0002
FROOT_HOME_L = 0x0004
FROOT_HOST_DRIVE = 0x0008
FROOT_LINUX_ROOT = 0x0010

HDR_FMT = "<IHHII"
ROOT_FMT = "<4s32s16s88sQQI"
DIR_RESP_FMT = "<BBHIQQHHHH"
ENTRY_HDR_FMT = "<QqHHHH"
START_OP_FMT = "<BBHHH"
CONFLICT_REPLY_FMT = "<IB3s"
OP_PROGRESS_FMT = "<IBBHQQQQIIII160s160s160s"
OP_CONFLICT_FMT = "<IB3sQqQq160s160s"
SIMPLE_RESP_FMT = "<BBH192s"
STAT_RESP_FMT = "<B3s768s"

assert struct.calcsize(HDR_FMT) == 16
assert struct.calcsize(ROOT_FMT) == 160
assert struct.calcsize(DIR_RESP_FMT) == 32
assert struct.calcsize(ENTRY_HDR_FMT) == 24
assert struct.calcsize(START_OP_FMT) == 8
assert struct.calcsize(CONFLICT_REPLY_FMT) == 8
assert struct.calcsize(OP_PROGRESS_FMT) == 536
assert struct.calcsize(OP_CONFLICT_FMT) == 360
assert struct.calcsize(SIMPLE_RESP_FMT) == 196
assert struct.calcsize(STAT_RESP_FMT) == 772

FICLONE = 0x40049409
COPY_CHUNK = 4 * 1024 * 1024  # 4 MiB chunks -> multi-GB/s NVMe throughput + responsive cancel


def cp1252_bytes(s: str) -> bytes:
    if not s:
        return b""
    s = (s.replace("\u2014", "-").replace("\u2013", "-")
          .replace("\u2018", "'").replace("\u2019", "'")
          .replace("\u201c", '"').replace("\u201d", '"')
          .replace("\u2026", "..."))
    return s.encode("cp1252", errors="replace")


def cp1252_fixed(s: str, size: int) -> bytes:
    b = cp1252_bytes(s)[: size - 1]
    return b + b"\x00" * (size - len(b))


def utf8_fixed(s: str, size: int) -> bytes:
    b = (s or "").encode("utf-8", errors="surrogateescape")[: size - 1]
    return b + b"\x00" * (size - len(b))


def fmt_size(n: int) -> str:
    if n >= 1024 ** 4:
        return f"{n / (1024 ** 4):.2f} TB"
    if n >= 1024 ** 3:
        return f"{n / (1024 ** 3):.2f} GB"
    if n >= 1024 ** 2:
        return f"{n / (1024 ** 2):.1f} MB"
    if n >= 1024:
        return f"{n / 1024:.1f} KB"
    return f"{n} B"


def send_unix_cmd(sock_path: str, cmd: str, timeout: float = 2.0) -> str | None:
    if not os.path.exists(sock_path):
        return None
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(timeout)
            s.connect(sock_path)
            s.sendall(cmd.encode("utf-8"))
            return s.recv(512).decode("utf-8", errors="replace").strip()
    except OSError:
        return None


def statvfs_space(path: str) -> tuple[int, int]:
    try:
        sv = os.statvfs(path)
        total = sv.f_blocks * sv.f_frsize
        free = sv.f_bavail * sv.f_frsize
        return total, free
    except OSError:
        return 0, 0


def detect_fs_type(path: str) -> str:
    try:
        rp = os.path.realpath(path)
        best_mp = ""
        best_fs = ""
        with open("/proc/self/mountinfo", "r", encoding="utf-8", errors="ignore") as mf:
            for ln in mf:
                parts = ln.split()
                if "-" not in parts:
                    continue
                di = parts.index("-")
                if len(parts) < 5 or di + 1 >= len(parts):
                    continue
                mp = re.sub(r"\\([0-7]{3})", lambda m: chr(int(m.group(1), 8)), parts[4])
                fs = parts[di + 1]
                if rp == mp or rp.startswith(mp.rstrip("/") + "/") or mp == "/":
                    if len(mp) >= len(best_mp):
                        best_mp = mp
                        best_fs = fs
        return best_fs[:15]
    except OSError:
        return ""


class HostPathContext:
    def __init__(self):
        self.data_dir = os.path.realpath(os.environ.get("WIN98_DATA_DIR") or os.path.expanduser("~") or "/var/lib/win98")
        self.c_mount = os.path.normpath(os.environ.get("WIN98_C_MOUNT", "/mnt/win98/C"))
        self.disk_dir = os.path.normpath(os.environ.get("WIN98_DISK_DIR", "/var/lib/win98-disks"))

    @staticmethod
    def load_host_drives() -> dict[str, dict]:
        try:
            with open(HOST_DRIVES_JSON, "r", encoding="utf-8") as f:
                d = json.load(f)
            if isinstance(d, dict):
                return d
        except Exception:
            pass
        return {}

    def get_roots(self) -> list[dict]:
        roots: list[dict] = []
        # 1) C: (Win98 disk via FUSE, only if mounted & populated)
        if os.path.isdir(self.c_mount) and (
            os.path.isdir(os.path.join(self.c_mount, "WINDOWS"))
            or os.path.isdir(os.path.join(self.c_mount, "windows"))
        ):
            tot, free = statvfs_space(self.c_mount)
            roots.append({
                "letter": "C:",
                "label": "Win98 C:",
                "fs": "fat32-fuse",
                "linux_path": self.c_mount,
                "total_bytes": tot,
                "free_bytes": free,
                "flags": FROOT_WIN98_C,
            })

        # 2) L: (Linux Home)
        if os.path.isdir(self.data_dir):
            tot, free = statvfs_space(self.data_dir)
            roots.append({
                "letter": "L:",
                "label": "Linux Home",
                "fs": detect_fs_type(self.data_dir) or "linux",
                "linux_path": self.data_dir,
                "total_bytes": tot,
                "free_bytes": free,
                "flags": FROOT_HOME_L,
            })

        # 3) Mounted opt-in Host Drives (M:, N:, ...)
        hmap = self.load_host_drives()
        for letter in sorted(hmap.keys()):
            rec = hmap.get(letter)
            if not isinstance(rec, dict) or len(letter) != 1:
                continue
            mp = str(rec.get("mountpoint") or "").strip()
            if not mp or not os.path.isdir(mp):
                continue
            tot, free = statvfs_space(mp)
            fl = FROOT_HOST_DRIVE | (FROOT_READONLY if rec.get("readonly") else 0)
            roots.append({
                "letter": f"{letter.upper()}:",
                "label": str(rec.get("label") or rec.get("dev") or letter)[:31],
                "fs": str(rec.get("fstype") or detect_fs_type(mp) or "host")[:15],
                "linux_path": mp,
                "total_bytes": tot,
                "free_bytes": free,
                "flags": fl,
            })

        # 4) / (Host Linux Root — unprivileged user perms)
        tot, free = statvfs_space("/")
        roots.append({
            "letter": "/",
            "label": "Host Linux /",
            "fs": detect_fs_type("/") or "linux",
            "linux_path": "/",
            "total_bytes": tot,
            "free_bytes": free,
            "flags": FROOT_LINUX_ROOT,
        })
        return roots

    def resolve_input_path(self, raw: str) -> str:
        """Accept Linux UTF-8 paths OR Win98 drive paths (L:\\..., M:\\..., C:\\...) cleanly."""
        s = (raw or "").strip()
        if not s:
            return self.data_dir
        if s.startswith("/"):
            return os.path.normpath(s)
        sl = s.lower().replace("/", "\\")
        if sl.startswith("l:\\") or sl == "l:":
            rel = s[3:].replace("\\", "/").lstrip("/") if len(s) > 3 else ""
            return os.path.normpath(os.path.join(self.data_dir, rel)) if rel else self.data_dir
        if sl.startswith("c:\\") or sl == "c:":
            rel = s[3:].replace("\\", "/").lstrip("/") if len(s) > 3 else ""
            return os.path.normpath(os.path.join(self.c_mount, rel)) if rel else self.c_mount
        if len(sl) >= 2 and sl[1] == ":" and "e" <= sl[0] <= "z" and (len(sl) == 2 or sl[2] == "\\"):
            rec = self.load_host_drives().get(sl[0].upper())
            if isinstance(rec, dict):
                mp = str(rec.get("mountpoint") or "").strip()
                if mp and os.path.isdir(mp):
                    rel = s[3:].replace("\\", "/").lstrip("/") if len(s) > 3 else ""
                    return os.path.normpath(os.path.join(mp, rel)) if rel else mp
        return os.path.normpath(os.path.join(self.data_dir, s.replace("\\", "/")))

    def to_display_path(self, linux_path: str) -> str:
        norm = os.path.normpath(linux_path or "/")
        if norm == self.c_mount:
            return "C:\\"
        if norm.startswith(self.c_mount + "/"):
            return "C:\\" + norm[len(self.c_mount) + 1:].replace("/", "\\")
        hmap = self.load_host_drives()
        for letter, rec in sorted(hmap.items()):
            if not isinstance(rec, dict) or len(letter) != 1:
                continue
            mp = os.path.normpath(str(rec.get("mountpoint") or ""))
            if not mp or mp == "/":
                continue
            if norm == mp:
                return f"{letter.upper()}:\\"
            if norm.startswith(mp + "/"):
                return f"{letter.upper()}:\\" + norm[len(mp) + 1:].replace("/", "\\")
        if norm == self.data_dir:
            return "L:\\"
        if norm.startswith(self.data_dir + "/"):
            rel = norm[len(self.data_dir) + 1:]
            if not rel.startswith(".win98-drives"):
                return "L:\\" + rel.replace("/", "\\")
        return norm

    def protected_delete_roots(self) -> set[str]:
        prot = {"/", "/home", "/var", "/var/lib", "/etc", "/usr", "/boot",
                self.data_dir, os.path.realpath(self.data_dir),
                self.c_mount, self.disk_dir,
                os.path.join(self.data_dir, ".win98-drives")}
        for rec in self.load_host_drives().values():
            if isinstance(rec, dict) and rec.get("mountpoint"):
                mp = os.path.normpath(str(rec["mountpoint"]))
                prot.add(mp)
                prot.add(os.path.realpath(mp))
        return prot


class FileCmdSession:
    """One connected Win98 HOSTCMD.EXE client."""

    def __init__(self, conn: socket.socket, ctx: HostPathContext):
        self.conn = conn
        self.ctx = ctx
        self._tx_lock = threading.Lock()
        self._job_lock = threading.Lock()
        self._job_seq = 1
        self._active_job_id = 0
        self._cancel_ev = threading.Event()
        self._conflict_ev = threading.Event()
        self._conflict_action = FCONFLICT_CANCEL
        self._closed = False

    def send_msg(self, mtype: int, payload: bytes = b"", req_id: int = 0) -> bool:
        hdr = struct.pack(HDR_FMT, FCMD_MAGIC, mtype, 0, req_id & 0xFFFFFFFF, len(payload))
        with self._tx_lock:
            if self._closed:
                return False
            try:
                self.conn.sendall(hdr + payload)
                return True
            except OSError:
                self._closed = True
                return False

    def send_simple(self, ok: bool, pane: int, msg: str, req_id: int = 0) -> None:
        self.send_msg(
            FMSG_SIMPLE_RESP,
            struct.pack(SIMPLE_RESP_FMT, 1 if ok else 0, pane & 0xFF, 0, cp1252_fixed(msg, 192)),
            req_id=req_id,
        )

    def send_progress(
        self, job_id: int, op: int, state: int, flags: int,
        total_bytes: int, done_bytes: int, file_bytes: int, file_done: int,
        total_files: int, done_files: int, speed_kbps: int, eta_sec: int,
        cur_file: str, dst_path: str, status_msg: str,
    ) -> None:
        payload = struct.pack(
            OP_PROGRESS_FMT,
            job_id & 0xFFFFFFFF,
            op & 0xFF,
            state & 0xFF,
            flags & 0xFFFF,
            max(0, total_bytes),
            max(0, done_bytes),
            max(0, file_bytes),
            max(0, file_done),
            min(0xFFFFFFFF, max(0, total_files)),
            min(0xFFFFFFFF, max(0, done_files)),
            min(0xFFFFFFFF, max(0, speed_kbps)),
            min(0xFFFFFFFF, max(0, eta_sec)),
            cp1252_fixed(cur_file, 160),
            cp1252_fixed(dst_path, 160),
            cp1252_fixed(status_msg, 160),
        )
        self.send_msg(FMSG_OP_PROGRESS, payload)

    def ask_conflict(self, job_id: int, is_dir: bool, src_p: str, dst_p: str) -> int:
        try:
            st_s = os.lstat(src_p)
            src_sz, src_mt = st_s.st_size, int(st_s.st_mtime)
        except OSError:
            src_sz, src_mt = 0, 0
        try:
            st_d = os.lstat(dst_p)
            dst_sz, dst_mt = st_d.st_size, int(st_d.st_mtime)
        except OSError:
            dst_sz, dst_mt = 0, 0

        self._conflict_ev.clear()
        self._conflict_action = FCONFLICT_CANCEL
        payload = struct.pack(
            OP_CONFLICT_FMT,
            job_id & 0xFFFFFFFF,
            1 if is_dir else 0,
            b"\x00\x00\x00",
            max(0, src_sz),
            src_mt,
            max(0, dst_sz),
            dst_mt,
            cp1252_fixed(os.path.basename(dst_p), 160),
            cp1252_fixed(self.ctx.to_display_path(os.path.dirname(dst_p)), 160),
        )
        if not self.send_msg(FMSG_OP_CONFLICT, payload):
            return FCONFLICT_CANCEL
        while not self._closed and not self._cancel_ev.is_set():
            if self._conflict_ev.wait(0.2):
                return self._conflict_action
        return FCONFLICT_CANCEL

    def handle_list_roots(self, req_id: int) -> None:
        roots = self.ctx.get_roots()
        buf = bytearray(struct.pack("<HH", len(roots), 0))
        for r in roots:
            buf += struct.pack(
                ROOT_FMT,
                cp1252_fixed(r["letter"], 4),
                cp1252_fixed(r["label"], 32),
                cp1252_fixed(r["fs"], 16),
                utf8_fixed(r["linux_path"], 88),
                max(0, int(r["total_bytes"])),
                max(0, int(r["free_bytes"])),
                int(r["flags"]) & 0xFFFFFFFF,
            )
        self.send_msg(FMSG_ROOTS_RESP, bytes(buf), req_id=req_id)

    def handle_list_dir(self, payload: bytes, req_id: int) -> None:
        if len(payload) < 4:
            return
        pane, show_hidden, plen = struct.unpack("<BBH", payload[:4])
        raw_path = payload[4 : 4 + plen].decode("utf-8", errors="surrogateescape")
        target = self.ctx.resolve_input_path(raw_path)
        disp = self.ctx.to_display_path(target)
        u_path_b = target.encode("utf-8", errors="surrogateescape")
        d_path_b = cp1252_bytes(disp)

        if not os.path.isdir(target):
            err_b = cp1252_bytes(f"Directory not found: {disp}")
            hdr = struct.pack(DIR_RESP_FMT, pane, 0, 0, 0, 0, 0, len(u_path_b), len(d_path_b), len(err_b), 0)
            self.send_msg(FMSG_DIR_RESP, hdr + u_path_b + d_path_b + err_b, req_id=req_id)
            return

        tot_b, free_b = statvfs_space(target)
        entries_chunks = bytearray()
        count = 0
        try:
            with os.scandir(target) as it:
                for de in it:
                    name = de.name
                    if not show_hidden and name.startswith("."):
                        continue
                    try:
                        lst = de.stat(follow_symlinks=False)
                    except OSError:
                        continue
                    is_link = stat.S_ISLNK(lst.st_mode)
                    is_dir = stat.S_ISDIR(lst.st_mode)
                    sz = lst.st_size
                    mt = int(lst.st_mtime)
                    mode = lst.st_mode
                    if is_link:
                        try:
                            tst = os.stat(de.path)
                            if stat.S_ISDIR(tst.st_mode):
                                is_dir = True
                            else:
                                sz = tst.st_size
                        except OSError:
                            pass
                    fl = 0
                    if is_dir:
                        fl |= FENT_DIR
                    if is_link:
                        fl |= FENT_SYMLINK
                    if name.startswith("."):
                        fl |= FENT_HIDDEN
                    if not (mode & 0o222):
                        fl |= FENT_READONLY
                    if not is_dir and (mode & 0o111):
                        fl |= FENT_EXEC

                    u_name = name.encode("utf-8", errors="surrogateescape")
                    d_name = cp1252_bytes(name)
                    if len(u_name) > 1024 or len(d_name) > 1024:
                        continue
                    if len(entries_chunks) + 24 + len(u_name) + len(d_name) > FCMD_MAX_PAYLOAD - 4096:
                        break
                    entries_chunks += struct.pack(
                        ENTRY_HDR_FMT,
                        0 if is_dir else max(0, sz),
                        mt,
                        fl,
                        len(u_name),
                        len(d_name),
                        0,
                    )
                    entries_chunks += u_name
                    entries_chunks += d_name
                    count += 1
        except OSError as e:
            err_b = cp1252_bytes(f"Cannot read directory: {e.strerror or str(e)}")
            hdr = struct.pack(DIR_RESP_FMT, pane, 0, 0, 0, tot_b, free_b, len(u_path_b), len(d_path_b), len(err_b), 0)
            self.send_msg(FMSG_DIR_RESP, hdr + u_path_b + d_path_b + err_b, req_id=req_id)
            return

        hdr = struct.pack(DIR_RESP_FMT, pane, 1, 0, count, tot_b, free_b, len(u_path_b), len(d_path_b), 0, 0)
        self.send_msg(FMSG_DIR_RESP, hdr + u_path_b + d_path_b + bytes(entries_chunks), req_id=req_id)

    def handle_mkdir(self, payload: bytes, req_id: int) -> None:
        if len(payload) < 8:
            return
        pane, _, dlen, nlen, _ = struct.unpack("<BBHHH", payload[:8])
        off = 8
        base = self.ctx.resolve_input_path(payload[off : off + dlen].decode("utf-8", errors="surrogateescape"))
        off += dlen
        name = payload[off : off + nlen].decode("utf-8", errors="surrogateescape").strip()
        if not name or "/" in name or "\\" in name or name in (".", ".."):
            self.send_simple(False, pane, "Invalid folder name.", req_id=req_id)
            return
        dst = os.path.join(base, name)
        try:
            os.mkdir(dst)
            self.send_simple(True, pane, f"Created folder '{name}'", req_id=req_id)
        except OSError as e:
            self.send_simple(False, pane, f"Create folder failed: {e.strerror or str(e)}", req_id=req_id)

    def handle_rename(self, payload: bytes, req_id: int) -> None:
        if len(payload) < 8:
            return
        pane, _, dlen, olen, nlen = struct.unpack("<BBHHH", payload[:8])
        off = 8
        base = self.ctx.resolve_input_path(payload[off : off + dlen].decode("utf-8", errors="surrogateescape"))
        off += dlen
        old_name = payload[off : off + olen].decode("utf-8", errors="surrogateescape")
        off += olen
        new_name = payload[off : off + nlen].decode("utf-8", errors="surrogateescape").strip()
        if not old_name or not new_name or "/" in new_name or "\\" in new_name or new_name in (".", ".."):
            self.send_simple(False, pane, "Invalid new name.", req_id=req_id)
            return
        src = os.path.join(base, old_name)
        dst = os.path.join(base, new_name)
        if src == dst:
            self.send_simple(True, pane, "Name unchanged.", req_id=req_id)
            return
        if os.path.lexists(dst):
            self.send_simple(False, pane, f"'{new_name}' already exists.", req_id=req_id)
            return
        try:
            os.rename(src, dst)
            self.send_simple(True, pane, f"Renamed to '{new_name}'", req_id=req_id)
        except OSError as e:
            self.send_simple(False, pane, f"Rename failed: {e.strerror or str(e)}", req_id=req_id)

    def handle_open(self, payload: bytes, req_id: int) -> None:
        if len(payload) < 4:
            return
        mode, _, plen = struct.unpack("<BBH", payload[:4])
        raw_p = payload[4 : 4 + plen].decode("utf-8", errors="surrogateescape")
        lpath = self.ctx.resolve_input_path(raw_p) if raw_p else self.ctx.data_dir

        if mode == FOPEN_DRIVES_CPL:
            resp = send_unix_cmd(TRAY_SOCK, "OPEN_MEDIA\n")
            self.send_simple(bool(resp and resp.startswith("OK")), 0,
                             "Opened Drives & Media" if resp else "Could not reach portal-trayd", req_id=req_id)
            return
        if mode == FOPEN_TERMINAL:
            wd = lpath if os.path.isdir(lpath) else os.path.dirname(lpath)
            if not wd or not os.path.isdir(wd):
                wd = self.ctx.data_dir
            opener = "/usr/local/bin/portal-open" if os.path.isfile("/usr/local/bin/portal-open") else ""
            if opener:
                subprocess.Popen(
                    [opener, "--app", "term", wd],
                    cwd=wd, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                    start_new_session=True,
                )
                self.send_simple(True, 0, f"Opened terminal in {self.ctx.to_display_path(wd)}", req_id=req_id)
            else:
                send_unix_cmd(BRIDGE_SOCK, "LAUNCH_PORTAL term\t\n")
                self.send_simple(True, 0, "Opened Linux Terminal", req_id=req_id)
            return
        if mode == FOPEN_EXPLORER:
            opener = "/usr/local/bin/portal-open"
            if os.path.isfile(opener):
                subprocess.Popen(
                    [opener, "--reveal", lpath],
                    stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                    start_new_session=True,
                )
                self.send_simple(True, 0, "Opened in Windows 98 Explorer", req_id=req_id)
            else:
                self.send_simple(False, 0, "portal-open unavailable", req_id=req_id)
            return
        # Default open (Win98 HKCR / Linux Stage-3 Portal / .iso mount / .deb installer)
        opener = "/usr/local/bin/portal-open"
        if os.path.isfile(opener):
            subprocess.Popen(
                [opener, lpath],
                stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                start_new_session=True,
            )
            self.send_simple(True, 0, f"Opened {os.path.basename(lpath)}", req_id=req_id)
        else:
            self.send_simple(False, 0, "portal-open unavailable", req_id=req_id)

    def handle_stat(self, payload: bytes, req_id: int) -> None:
        if len(payload) < 4:
            return
        plen, _ = struct.unpack("<HH", payload[:4])
        lpath = self.ctx.resolve_input_path(payload[4 : 4 + plen].decode("utf-8", errors="surrogateescape"))
        try:
            lst = os.lstat(lpath)
        except OSError as e:
            self.send_msg(
                FMSG_STAT_RESP,
                struct.pack(STAT_RESP_FMT, 0, b"\x00\x00\x00", cp1252_fixed(str(e), 768)),
                req_id=req_id,
            )
            return
        kind = "File"
        link_line = ""
        if stat.S_ISLNK(lst.st_mode):
            kind = "Symbolic Link"
            try:
                link_line = f"Target:      {os.readlink(lpath)}\r\n"
            except OSError:
                pass
        elif stat.S_ISDIR(lst.st_mode):
            kind = "Folder"
        try:
            owner = pwd.getpwuid(lst.st_uid).pw_name
        except KeyError:
            owner = str(lst.st_uid)
        try:
            group = grp.getgrgid(lst.st_gid).gr_name
        except KeyError:
            group = str(lst.st_gid)
        perms = stat.filemode(lst.st_mode)
        mtime_s = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(lst.st_mtime))
        fs_s = detect_fs_type(lpath) or "unknown"
        lines = [
            f"Name:        {os.path.basename(lpath) or lpath}",
            f"Location:    {self.ctx.to_display_path(os.path.dirname(lpath))}",
            f"Host Path:   {lpath}",
            f"Type:        {kind} ({fs_s})",
            f"Size:        {fmt_size(lst.st_size)} ({lst.st_size:,} bytes)",
            f"Disk Usage:  {fmt_size(lst.st_blocks * 512)}",
            f"Modified:    {mtime_s}",
            f"Permissions: {perms} ({oct(lst.st_mode & 0o7777)[2:]})",
            f"Owner:       {owner}:{group}",
        ]
        txt = "\r\n".join(lines) + ("\r\n" + link_line if link_line else "")
        self.send_msg(
            FMSG_STAT_RESP,
            struct.pack(STAT_RESP_FMT, 1, b"\x00\x00\x00", cp1252_fixed(txt, 768)),
            req_id=req_id,
        )

    # -------------------------------------------------------------------------
    # Host-Native High-Speed Copy / Move / Delete Worker
    # -------------------------------------------------------------------------
    def handle_start_op(self, payload: bytes) -> None:
        if len(payload) < 8:
            return
        op, _src_pane, icnt, slen, dlen = struct.unpack(START_OP_FMT, payload[:8])
        off = 8
        src_dir = self.ctx.resolve_input_path(payload[off : off + slen].decode("utf-8", errors="surrogateescape"))
        off += slen
        dst_dir = self.ctx.resolve_input_path(payload[off : off + dlen].decode("utf-8", errors="surrogateescape")) if dlen else ""
        off += dlen
        names: list[str] = []
        for _ in range(icnt):
            if off + 2 > len(payload):
                break
            nl = struct.unpack("<H", payload[off : off + 2])[0]
            off += 2
            if off + nl > len(payload):
                break
            nm = payload[off : off + nl].decode("utf-8", errors="surrogateescape")
            off += nl
            if nm and nm not in (".", "..") and "/" not in nm:
                names.append(nm)

        with self._job_lock:
            if self._active_job_id != 0:
                self.send_progress(0, op, FSTATE_ERROR, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                   "", "", "Another transfer is already running.")
                return
            jid = self._job_seq
            self._job_seq += 1
            self._active_job_id = jid
            self._cancel_ev.clear()

        threading.Thread(
            target=self._run_op_worker,
            args=(jid, op, src_dir, dst_dir, names),
            daemon=True,
        ).start()

    def _scan_items(self, src_dir: str, names: list[str]) -> tuple[int, int]:
        total_files = 0
        total_bytes = 0
        for nm in names:
            if self._cancel_ev.is_set() or self._closed:
                break
            p = os.path.join(src_dir, nm)
            try:
                st = os.lstat(p)
            except OSError:
                continue
            if stat.S_ISDIR(st.st_mode) and not stat.S_ISLNK(st.st_mode):
                for root, _dirs, files in os.walk(p, followlinks=False):
                    if self._cancel_ev.is_set() or self._closed:
                        break
                    for fn in files:
                        fp = os.path.join(root, fn)
                        total_files += 1
                        try:
                            fst = os.lstat(fp)
                            if not stat.S_ISLNK(fst.st_mode):
                                total_bytes += max(0, fst.st_size)
                        except OSError:
                            pass
                    if not files:
                        total_files += 1
            else:
                total_files += 1
                if not stat.S_ISLNK(st.st_mode):
                    total_bytes += max(0, st.st_size)
        return total_files, total_bytes

    def _copy_regular_file(
        self, job_id: int, op: int, src: str, dst: str,
        st_src: os.stat_result, state: dict,
    ) -> tuple[bool, int]:
        """Copy single regular file using FICLONE reflink -> copy_file_range() -> 4MiB read/write."""
        fsize = max(0, st_src.st_size)
        dst_dir = os.path.dirname(dst)
        tmp_name = f"~hc{secrets.token_hex(4)}.tmp"
        tmp_dst = os.path.join(dst_dir, tmp_name)
        disp_dst = self.ctx.to_display_path(dst_dir)
        cur_name = os.path.basename(src)
        flags = 0

        src_fd = -1
        dst_fd = -1
        try:
            src_fd = os.open(src, os.O_RDONLY)
            dst_fd = os.open(tmp_dst, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o644)

            # 1) Try O(1) CoW reflink first (instant on Btrfs / XFS / bcachefs!)
            reflinked = False
            if fsize > 0:
                try:
                    fcntl.ioctl(dst_fd, FICLONE, src_fd)
                    reflinked = True
                    flags |= FPROG_REFLINK
                    state["done_bytes"] += fsize
                except OSError:
                    reflinked = False

            # 2) Kernel-space copy_file_range() in 4 MiB slices (fallback to read/write for FUSE/cross-fs)
            if not reflinked:
                copied = 0
                use_cfr = hasattr(os, "copy_file_range")
                while copied < fsize:
                    if self._cancel_ev.is_set() or self._closed:
                        return False, 0
                    want = min(COPY_CHUNK, fsize - copied)
                    n = 0
                    if use_cfr:
                        try:
                            n = os.copy_file_range(src_fd, dst_fd, want)
                        except OSError as e:
                            if e.errno in (errno.EXDEV, errno.ENOSYS, errno.EINVAL, errno.EOPNOTSUPP):
                                use_cfr = False
                            else:
                                raise
                    if not use_cfr:
                        buf = os.read(src_fd, want)
                        if not buf:
                            break
                        mv = memoryview(buf)
                        written = 0
                        while written < len(buf):
                            w = os.write(dst_fd, mv[written:])
                            if w <= 0:
                                raise OSError(errno.EIO, "Short write")
                            written += w
                        n = len(buf)
                    elif n == 0:
                        break

                    copied += n
                    state["done_bytes"] += n
                    now = time.monotonic()
                    if now - state["last_emit"] >= 0.08:
                        state["last_emit"] = now
                        dt = max(0.001, now - state["t0"])
                        bps = state["done_bytes"] / dt
                        rem = max(0, state["total_bytes"] - state["done_bytes"])
                        eta = int(rem / bps) if bps > 1.0 else 0
                        self.send_progress(
                            job_id, op, FSTATE_RUNNING, flags,
                            state["total_bytes"], state["done_bytes"],
                            fsize, copied,
                            state["total_files"], state["done_files"],
                            int(bps / 1024.0), eta,
                            cur_name, disp_dst,
                            f"{'Moving' if op == FOP_MOVE else 'Copying'} {cur_name}...",
                        )

            os.close(dst_fd)
            dst_fd = -1
            os.close(src_fd)
            src_fd = -1

            # Preserve timestamps & permissions (best-effort on FAT/exFAT/NTFS/FUSE)
            try:
                os.utime(tmp_dst, ns=(st_src.st_atime_ns, st_src.st_mtime_ns))
            except OSError:
                pass
            try:
                os.chmod(tmp_dst, stat.S_IMODE(st_src.st_mode))
            except OSError:
                pass

            os.replace(tmp_dst, dst)
            return True, flags
        finally:
            if dst_fd >= 0:
                try: os.close(dst_fd)
                except OSError: pass
            if src_fd >= 0:
                try: os.close(src_fd)
                except OSError: pass
            if os.path.lexists(tmp_dst):
                try: os.unlink(tmp_dst)
                except OSError: pass

    def _run_op_worker(self, job_id: int, op: int, src_dir: str, dst_dir: str, names: list[str]) -> None:
        try:
            if not names:
                self.send_progress(job_id, op, FSTATE_DONE, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                   "", "", "Nothing selected.")
                return

            disp_dst = self.ctx.to_display_path(dst_dir) if dst_dir else self.ctx.to_display_path(src_dir)
            self.send_progress(job_id, op, FSTATE_SCANNING, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                               "", disp_dst, "Scanning selected items...")

            # Guard against copying/moving into self or invalid destination
            if op in (FOP_COPY, FOP_MOVE):
                if not dst_dir or not os.path.isdir(dst_dir):
                    self.send_progress(job_id, op, FSTATE_ERROR, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                       "", disp_dst, "Destination folder does not exist.")
                    return
                r_dst = os.path.realpath(dst_dir)
                for nm in names:
                    sp = os.path.join(src_dir, nm)
                    rp = os.path.realpath(sp) if os.path.exists(sp) else sp
                    if os.path.isdir(sp) and not os.path.islink(sp):
                        if r_dst == rp or r_dst.startswith(rp.rstrip("/") + "/"):
                            self.send_progress(job_id, op, FSTATE_ERROR, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                               nm, disp_dst, f"Cannot {'move' if op == FOP_MOVE else 'copy'} '{nm}' into itself.")
                            return
                    if os.path.normpath(os.path.join(dst_dir, nm)) == os.path.normpath(sp):
                        self.send_progress(job_id, op, FSTATE_ERROR, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                           nm, disp_dst, "Source and destination are the same folder.")
                        return

            if op == FOP_DELETE:
                prot = self.ctx.protected_delete_roots()
                for nm in names:
                    sp = os.path.normpath(os.path.join(src_dir, nm))
                    if sp in prot or (os.path.exists(sp) and os.path.realpath(sp) in prot):
                        self.send_progress(job_id, op, FSTATE_ERROR, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                           nm, "", f"Refusing to delete protected root '{nm}'.")
                        return

            total_files, total_bytes = self._scan_items(src_dir, names)
            if self._cancel_ev.is_set() or self._closed:
                self.send_progress(job_id, op, FSTATE_CANCELLED, 0, total_bytes, 0, 0, 0,
                                   total_files, 0, 0, 0, "", disp_dst, "Operation cancelled.")
                return

            state = {
                "total_bytes": total_bytes,
                "done_bytes": 0,
                "total_files": total_files,
                "done_files": 0,
                "t0": time.monotonic(),
                "last_emit": 0.0,
                "policy": 0,  # 0 = ask, FCONFLICT_OVERWRITE_ALL, FCONFLICT_SKIP_ALL
                "any_flags": 0,
                "skipped": 0,
            }

            if op == FOP_DELETE:
                self._do_delete_items(job_id, src_dir, names, state)
            else:
                self._do_transfer_items(job_id, op, src_dir, dst_dir, names, state)

            if self._cancel_ev.is_set() or self._closed:
                self.send_progress(job_id, op, FSTATE_CANCELLED, state["any_flags"],
                                   state["total_bytes"], state["done_bytes"], 0, 0,
                                   state["total_files"], state["done_files"], 0, 0,
                                   "", disp_dst, "Operation cancelled.")
                return

            dt = max(0.001, time.monotonic() - state["t0"])
            avg_kbps = int((state["done_bytes"] / dt) / 1024.0) if state["done_bytes"] > 0 else 0
            if op == FOP_DELETE:
                summary = f"Deleted {state['done_files']} item(s)."
            else:
                verb = "Moved" if op == FOP_MOVE else "Copied"
                tag = ""
                if state["any_flags"] & FPROG_FAST_RENAME:
                    tag = " [instant rename]"
                elif state["any_flags"] & FPROG_REFLINK:
                    tag = " [instant reflink]"
                elif state["done_bytes"] > 0:
                    tag = f" ({avg_kbps / 1024.0:.1f} MB/s)" if avg_kbps >= 1024 else f" ({avg_kbps} KB/s)"
                skip_s = f", {state['skipped']} skipped" if state["skipped"] else ""
                summary = f"{verb} {state['done_files']} item(s) ({fmt_size(state['done_bytes'])}){skip_s}{tag}"

            self.send_progress(job_id, op, FSTATE_DONE, state["any_flags"],
                               state["total_bytes"], state["done_bytes"], 0, 0,
                               state["total_files"], state["done_files"], avg_kbps, 0,
                               "", disp_dst, summary)
        except OSError as e:
            self.send_progress(job_id, op, FSTATE_ERROR, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                               "", "", f"Host I/O error: {e.strerror or str(e)}")
        except Exception as e:
            self.send_progress(job_id, op, FSTATE_ERROR, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                               "", "", f"Error: {str(e)[:140]}")
        finally:
            with self._job_lock:
                if self._active_job_id == job_id:
                    self._active_job_id = 0

    def _do_delete_items(self, job_id: int, src_dir: str, names: list[str], state: dict) -> None:
        disp = self.ctx.to_display_path(src_dir)
        for nm in names:
            if self._cancel_ev.is_set() or self._closed:
                return
            p = os.path.join(src_dir, nm)
            try:
                st = os.lstat(p)
            except OSError:
                continue
            if stat.S_ISDIR(st.st_mode) and not stat.S_ISLNK(st.st_mode):
                for root, dirs, files in os.walk(p, topdown=False, followlinks=False):
                    for fn in files:
                        if self._cancel_ev.is_set() or self._closed:
                            return
                        fp = os.path.join(root, fn)
                        try:
                            fsz = os.lstat(fp).st_size
                        except OSError:
                            fsz = 0
                        os.unlink(fp)
                        state["done_files"] += 1
                        state["done_bytes"] += max(0, fsz)
                        now = time.monotonic()
                        if now - state["last_emit"] >= 0.08:
                            state["last_emit"] = now
                            self.send_progress(job_id, FOP_DELETE, FSTATE_RUNNING, 0,
                                               state["total_bytes"], state["done_bytes"], 0, 0,
                                               state["total_files"], state["done_files"], 0, 0,
                                               fn, disp, f"Deleting {fn}...")
                    for dn in dirs:
                        if self._cancel_ev.is_set() or self._closed:
                            return
                        dp = os.path.join(root, dn)
                        if os.path.islink(dp):
                            os.unlink(dp)
                        else:
                            os.rmdir(dp)
                os.rmdir(p)
            else:
                os.unlink(p)
                state["done_files"] += 1
                state["done_bytes"] += max(0, st.st_size)
                self.send_progress(job_id, FOP_DELETE, FSTATE_RUNNING, 0,
                                   state["total_bytes"], state["done_bytes"], 0, 0,
                                   state["total_files"], state["done_files"], 0, 0,
                                   nm, disp, f"Deleting {nm}...")

    def _resolve_conflict(self, job_id: int, is_dir: bool, src: str, dst: str, state: dict) -> str:
        """Returns 'overwrite' | 'skip' | 'cancel'."""
        if state["policy"] == FCONFLICT_OVERWRITE_ALL:
            return "overwrite"
        if state["policy"] == FCONFLICT_SKIP_ALL:
            return "skip"
        act = self.ask_conflict(job_id, is_dir, src, dst)
        if act == FCONFLICT_OVERWRITE_ALL:
            state["policy"] = FCONFLICT_OVERWRITE_ALL
            return "overwrite"
        if act == FCONFLICT_SKIP_ALL:
            state["policy"] = FCONFLICT_SKIP_ALL
            return "skip"
        if act == FCONFLICT_OVERWRITE:
            return "overwrite"
        if act == FCONFLICT_SKIP:
            return "skip"
        self._cancel_ev.set()
        return "cancel"

    def _do_transfer_items(self, job_id: int, op: int, src_dir: str, dst_dir: str, names: list[str], state: dict) -> None:
        try:
            dst_dev = os.stat(dst_dir).st_dev
        except OSError:
            dst_dev = -1

        for nm in names:
            if self._cancel_ev.is_set() or self._closed:
                return
            src = os.path.join(src_dir, nm)
            dst = os.path.join(dst_dir, nm)
            self._transfer_one(job_id, op, src, dst, dst_dev, state)

    def _transfer_one(self, job_id: int, op: int, src: str, dst: str, dst_dev: int, state: dict) -> bool:
        """Returns True if item fully transferred (safe for Move to remove src)."""
        if self._cancel_ev.is_set() or self._closed:
            return False
        st = os.lstat(src)
        is_link = stat.S_ISLNK(st.st_mode)
        is_dir = stat.S_ISDIR(st.st_mode) and not is_link

        # Instant O(1) Move fast-path on same filesystem when destination does not exist!
        if op == FOP_MOVE and st.st_dev == dst_dev and not os.path.lexists(dst):
            try:
                os.rename(src, dst)
                state["any_flags"] |= FPROG_FAST_RENAME
                if is_dir:
                    cnt, sz = self._scan_items(os.path.dirname(dst), [os.path.basename(dst)])
                    state["done_files"] += max(1, cnt)
                    state["done_bytes"] += sz
                else:
                    state["done_files"] += 1
                    state["done_bytes"] += 0 if is_link else max(0, st.st_size)
                return True
            except OSError:
                pass  # Fall through to recursive copy+unlink (e.g. EXDEV bind mount)

        if is_dir:
            if os.path.lexists(dst) and not os.path.isdir(dst):
                dec = self._resolve_conflict(job_id, True, src, dst, state)
                if dec != "overwrite":
                    state["skipped"] += 1
                    return False
                os.unlink(dst)
            if not os.path.exists(dst):
                os.mkdir(dst)
                try:
                    os.chmod(dst, stat.S_IMODE(st.st_mode))
                except OSError:
                    pass
            all_moved = True
            with os.scandir(src) as it:
                children = [de.name for de in it]
            if not children:
                state["done_files"] += 1
            for cname in children:
                if self._cancel_ev.is_set() or self._closed:
                    return False
                ok_c = self._transfer_one(job_id, op, os.path.join(src, cname), os.path.join(dst, cname), dst_dev, state)
                if not ok_c:
                    all_moved = False
            try:
                os.utime(dst, ns=(st.st_atime_ns, st.st_mtime_ns))
            except OSError:
                pass
            if op == FOP_MOVE and all_moved:
                try:
                    os.rmdir(src)
                except OSError:
                    pass
            return all_moved

        # Regular file or symlink
        if os.path.lexists(dst):
            if os.path.isdir(dst) and not os.path.islink(dst):
                raise OSError(errno.EISDIR, f"Cannot overwrite folder '{os.path.basename(dst)}' with a file")
            dec = self._resolve_conflict(job_id, False, src, dst, state)
            if dec != "overwrite":
                state["skipped"] += 1
                state["done_files"] += 1
                state["done_bytes"] += 0 if is_link else max(0, st.st_size)
                return False

        # Same-FS Move overwrite (file -> file) via instant atomic os.replace!
        if op == FOP_MOVE and st.st_dev == dst_dev:
            try:
                os.replace(src, dst)
                state["any_flags"] |= FPROG_FAST_RENAME
                state["done_files"] += 1
                state["done_bytes"] += 0 if is_link else max(0, st.st_size)
                return True
            except OSError:
                pass

        if is_link:
            target = os.readlink(src)
            if os.path.lexists(dst):
                os.unlink(dst)
            try:
                os.symlink(target, dst)
            except OSError:
                # Target FS (e.g. FAT32/exFAT) doesn't support symlinks -> dereference regular file if valid
                if os.path.isfile(src):
                    ok_f, fl = self._copy_regular_file(job_id, op, src, dst, os.stat(src), state)
                    if not ok_f:
                        return False
                    state["any_flags"] |= fl
                else:
                    raise
            state["done_files"] += 1
            if op == FOP_MOVE:
                os.unlink(src)
            return True

        # Emit start of file immediately so user sees active filename even for small/fast files
        now = time.monotonic()
        if now - state["last_emit"] >= 0.08 or st.st_size >= COPY_CHUNK:
            state["last_emit"] = now
            dt = max(0.001, now - state["t0"])
            bps = state["done_bytes"] / dt
            rem = max(0, state["total_bytes"] - state["done_bytes"])
            eta = int(rem / bps) if bps > 1.0 else 0
            self.send_progress(
                job_id, op, FSTATE_RUNNING, state["any_flags"],
                state["total_bytes"], state["done_bytes"],
                max(0, st.st_size), 0,
                state["total_files"], state["done_files"],
                int(bps / 1024.0), eta,
                os.path.basename(src), self.ctx.to_display_path(os.path.dirname(dst)),
                f"{'Moving' if op == FOP_MOVE else 'Copying'} {os.path.basename(src)}...",
            )

        ok_f, fl = self._copy_regular_file(job_id, op, src, dst, st, state)
        if not ok_f:
            return False
        state["any_flags"] |= fl
        state["done_files"] += 1
        if op == FOP_MOVE:
            os.unlink(src)
        return True

    # -------------------------------------------------------------------------
    # Main Client Reader Loop
    # -------------------------------------------------------------------------
    def _recv_exact(self, n: int) -> bytes | None:
        buf = bytearray()
        while len(buf) < n:
            chunk = self.conn.recv(n - len(buf))
            if not chunk:
                return None
            buf += chunk
        return bytes(buf)

    def serve(self) -> None:
        try:
            self.conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            self.conn.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
            while True:
                hdr_b = self._recv_exact(16)
                if not hdr_b:
                    break
                magic, mtype, _, req_id, mlen = struct.unpack(HDR_FMT, hdr_b)
                if magic != FCMD_MAGIC or mlen > FCMD_MAX_PAYLOAD:
                    break
                payload = self._recv_exact(mlen) if mlen > 0 else b""
                if payload is None:
                    break
                if mtype == FMSG_HELLO:
                    self.handle_list_roots(req_id)
                elif mtype == FMSG_LIST_ROOTS:
                    self.handle_list_roots(req_id)
                elif mtype == FMSG_LIST_DIR:
                    self.handle_list_dir(payload, req_id)
                elif mtype == FMSG_START_OP:
                    self.handle_start_op(payload)
                elif mtype == FMSG_CONFLICT_REPLY and len(payload) >= 8:
                    jid, act, _ = struct.unpack(CONFLICT_REPLY_FMT, payload[:8])
                    if jid == self._active_job_id:
                        self._conflict_action = act
                        self._conflict_ev.set()
                elif mtype == FMSG_CANCEL_OP and len(payload) >= 4:
                    jid = struct.unpack("<I", payload[:4])[0]
                    if jid == 0 or jid == self._active_job_id:
                        self._cancel_ev.set()
                        self._conflict_action = FCONFLICT_CANCEL
                        self._conflict_ev.set()
                elif mtype == FMSG_MKDIR:
                    self.handle_mkdir(payload, req_id)
                elif mtype == FMSG_RENAME:
                    self.handle_rename(payload, req_id)
                elif mtype == FMSG_OPEN_ITEM:
                    self.handle_open(payload, req_id)
                elif mtype == FMSG_STAT_ITEM:
                    self.handle_stat(payload, req_id)
        except OSError:
            pass
        finally:
            self._closed = True
            self._cancel_ev.set()
            self._conflict_ev.set()
            try:
                self.conn.close()
            except OSError:
                pass


def main() -> int:
    ctx = HostPathContext()
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", FCMD_PORT))
    srv.listen(8)
    sys.stderr.write(f"[portal-filecmd] Listening on 127.0.0.1:{FCMD_PORT} (home={ctx.data_dir}, c={ctx.c_mount})\n")
    sys.stderr.flush()
    while True:
        try:
            cli, _ = srv.accept()
            sess = FileCmdSession(cli, ctx)
            threading.Thread(target=sess.serve, daemon=True).start()
        except OSError:
            time.sleep(0.1)


if __name__ == "__main__":
    sys.exit(main())
