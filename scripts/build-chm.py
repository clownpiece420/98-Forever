#!/usr/bin/env python3
"""
build-chm.py - Zero-Dependency Pure-Python Microsoft HTML Help (.CHM) Compiler (MIT)

Compiles a directory of HTML/CSS/asset pages + a manifest.json (table of contents
and keyword index) into a standard Microsoft ITSF v3 Uncompressed HTML Help (.chm)
file compatible with Windows 98 SE HH.EXE (ITSS.DLL / HHCTRL.OCX 4.72+) through
modern Windows 11 and 7-Zip.

Format reference:
  - ITSF v3 header (96 B) + Header Section 0 (24 B) + ITSP v1 directory (84 B)
  - 4096-byte PMGL listing chunks (and optional PMGI index root if > 1 chunk)
    with case-insensitive sorted UTF-8 paths and density=2 quickref tables
  - ::DataSpace/NameList declaring Section 0 ("Uncompressed")
  - /#SYSTEM v3 metadata (Contents .hhc, Index .hhk, Default Topic, Window Title)
  - Standard HTML Sitemap /toc.hhc (Contents tree) and /index.hhk (Keyword Index)
"""
from __future__ import annotations

import html
import json
import os
import struct
import sys
from typing import Any


ITSF_GUID1 = bytes.fromhex("10fd017caa7bd0119e0c00a0c922e6ec")
ITSF_GUID2 = bytes.fromhex("11fd017caa7bd0119e0c00a0c922e6ec")
ITSP_GUID  = bytes.fromhex("6a92025d2e21d0119df900a0c922e6ec")

CHUNK_SIZE = 4096
QUICKREF_DENSITY = 2
QUICKREF_STEP = 1 + (1 << QUICKREF_DENSITY)  # 5


def encint(val: int) -> bytes:
    """Encode non-negative integer as ITSF big-endian 7-bit ENCINT."""
    if val < 0:
        raise ValueError(f"Negative ENCINT: {val}")
    out = [val & 0x7F]
    val >>= 7
    while val:
        out.append((val & 0x7F) | 0x80)
        val >>= 7
    out.reverse()
    return bytes(out)


def build_namelist_uncompressed() -> bytes:
    """Build ::DataSpace/NameList with Section 0 = 'Uncompressed'."""
    name = "Uncompressed"
    u16 = name.encode("utf-16-le") + b"\x00\x00"
    # Total length in 16-bit WORDs: header (2 words) + length word (1) + chars+NUL
    total_words = 2 + 1 + len(u16) // 2
    return struct.pack("<HHH", total_words, 1, len(name)) + u16


def build_system_stream(
    title: str,
    default_topic: str,
    toc_file: str,
    index_file: str,
    base_name: str,
) -> bytes:
    """Build /#SYSTEM v3 stream for Windows 98 SE HH.EXE (Compatibility 1.1)."""
    def entry(code: int, payload: bytes) -> bytes:
        return struct.pack("<HH", code, len(payload)) + payload

    def zstr(s: str) -> bytes:
        return s.encode("cp1252", errors="replace") + b"\x00"

    # Deterministic Win32 FILETIME & compile timestamp (2026-12-31)
    filetime = 134116992000000000
    ts_u32 = 0x6955A000

    # Code 4 (36 bytes): LCID=0x0409 (en-US), dbcs=0, fts=0, klinks=0, alinks=0, filetime, 0, 0
    code4 = struct.pack("<IIIIIQII", 0x0409, 0, 0, 0, 0, filetime, 0, 0)

    parts = [
        struct.pack("<I", 3),  # #SYSTEM version 3 (HTML Help 1.1)
        entry(10, struct.pack("<I", ts_u32)),
        entry(9, b"HHA Version 4.74.8702\x00"),
        entry(4, code4),
        entry(2, zstr(default_topic)),
        entry(3, zstr(title)),
        entry(6, zstr(base_name)),
        entry(0, zstr(toc_file)),
    ]
    if index_file:
        parts.append(entry(1, zstr(index_file)))
    parts.append(entry(12, struct.pack("<I", 0)))
    parts.append(entry(15, struct.pack("<I", 0)))
    return b"".join(parts)


def render_hhc(toc_nodes: list[dict[str, Any]]) -> bytes:
    """Render HTML Help Table of Contents sitemap (.hhc) in CP1252."""
    lines = [
        "<!DOCTYPE HTML PUBLIC \"-//IETF//DTD HTML//EN\">",
        "<HTML>",
        "<HEAD>",
        "<meta name=\"GENERATOR\" content=\"98-Forever CHM Builder\">",
        "</HEAD><BODY>",
        "<OBJECT type=\"text/site properties\">",
        "\t<param name=\"ImageType\" value=\"Folder\">",
        "</OBJECT>",
        "<UL>",
    ]

    def emit_nodes(nodes: list[dict[str, Any]], indent: str) -> None:
        for node in nodes:
            name = html.escape(str(node["name"]), quote=True)
            local = node.get("local")
            lines.append(f"{indent}<LI> <OBJECT type=\"text/sitemap\">")
            lines.append(f"{indent}\t<param name=\"Name\" value=\"{name}\">")
            if local:
                loc_esc = html.escape(str(local), quote=True)
                lines.append(f"{indent}\t<param name=\"Local\" value=\"{loc_esc}\">")
            lines.append(f"{indent}\t</OBJECT>")
            children = node.get("children") or []
            if children:
                lines.append(f"{indent}<UL>")
                emit_nodes(children, indent + "\t")
                lines.append(f"{indent}</UL>")

    emit_nodes(toc_nodes, "\t")
    lines.extend(["</UL>", "</BODY></HTML>", ""])
    return "\r\n".join(lines).encode("cp1252", errors="replace")


def render_hhk(keywords: list[dict[str, Any]]) -> bytes:
    """Render HTML Help Keyword Index sitemap (.hhk) in CP1252, sorted alphabetically."""
    lines = [
        "<!DOCTYPE HTML PUBLIC \"-//IETF//DTD HTML//EN\">",
        "<HTML>",
        "<HEAD>",
        "<meta name=\"GENERATOR\" content=\"98-Forever CHM Builder\">",
        "</HEAD><BODY>",
        "<UL>",
    ]
    sorted_kw = sorted(keywords, key=lambda k: str(k["name"]).lower())
    for kw in sorted_kw:
        name = html.escape(str(kw["name"]), quote=True)
        local = html.escape(str(kw["local"]), quote=True)
        lines.append("\t<LI> <OBJECT type=\"text/sitemap\">")
        lines.append(f"\t\t<param name=\"Name\" value=\"{name}\">")
        lines.append(f"\t\t<param name=\"Local\" value=\"{local}\">")
        lines.append("\t\t</OBJECT>")
    lines.extend(["</UL>", "</BODY></HTML>", ""])
    return "\r\n".join(lines).encode("cp1252", errors="replace")


def pack_pmgl_chunks(dir_entries: list[tuple[str, int, int, int]]) -> tuple[list[bytes], list[str]]:
    """
    Pack sorted (name, section, offset, length) tuples into 4096-byte PMGL chunks.
    Returns (list_of_chunks, first_entry_name_per_chunk).
    """
    # Pre-encode every entry
    encoded: list[tuple[str, bytes]] = []
    for name, sec, off, length in dir_entries:
        nb = name.encode("utf-8")
        rec = encint(len(nb)) + nb + encint(sec) + encint(off) + encint(length)
        encoded.append((name, rec))

    # Split into chunks ensuring room for 20-byte header + entries + quickref tail
    groups: list[list[tuple[str, bytes]]] = []
    cur: list[tuple[str, bytes]] = []
    cur_data_len = 0

    for item in encoded:
        rec_len = len(item[1])
        next_count = len(cur) + 1
        next_qr = (next_count - 1) // QUICKREF_STEP
        tail_bytes = 2 + next_qr * 2
        if cur and (20 + cur_data_len + rec_len + tail_bytes > CHUNK_SIZE):
            groups.append(cur)
            cur = []
            cur_data_len = 0
        if 20 + rec_len + 2 > CHUNK_SIZE:
            raise ValueError(f"CHM entry too large for PMGL chunk: {item[0]}")
        cur.append(item)
        cur_data_len += rec_len

    if cur:
        groups.append(cur)

    chunks: list[bytes] = []
    first_names: list[str] = []
    n_groups = len(groups)
    for idx, grp in enumerate(groups):
        buf = bytearray(CHUNK_SIZE)
        pos = 20
        offsets: list[int] = []
        for _name, rec in grp:
            offsets.append(pos - 20)
            buf[pos : pos + len(rec)] = rec
            pos += len(rec)

        num_entries = len(grp)
        free_space = CHUNK_SIZE - pos
        prev_idx = idx - 1 if idx > 0 else -1
        next_idx = idx + 1 if idx + 1 < n_groups else -1
        struct.pack_into("<4sIIii", buf, 0, b"PMGL", free_space, 0, prev_idx, next_idx)

        # Quickref table grows backwards from end of 4096-byte chunk
        struct.pack_into("<H", buf, CHUNK_SIZE - 2, num_entries)
        qr_slot = CHUNK_SIZE - 4
        for entry_i in range(QUICKREF_STEP, num_entries, QUICKREF_STEP):
            struct.pack_into("<H", buf, qr_slot, offsets[entry_i])
            qr_slot -= 2

        chunks.append(bytes(buf))
        first_names.append(grp[0][0])

    return chunks, first_names


def pack_pmgi_chunk(first_names: list[str]) -> bytes:
    """Build a single 4096-byte PMGI root index chunk pointing to PMGL chunks 0..N-1."""
    buf = bytearray(CHUNK_SIZE)
    pos = 8
    offsets: list[int] = []
    for chunk_idx, name in enumerate(first_names):
        nb = name.encode("utf-8")
        rec = encint(len(nb)) + nb + encint(chunk_idx)
        offsets.append(pos - 8)
        buf[pos : pos + len(rec)] = rec
        pos += len(rec)

    num_entries = len(first_names)
    free_space = CHUNK_SIZE - pos
    struct.pack_into("<4sI", buf, 0, b"PMGI", free_space)
    struct.pack_into("<H", buf, CHUNK_SIZE - 2, num_entries)
    qr_slot = CHUNK_SIZE - 4
    for entry_i in range(QUICKREF_STEP, num_entries, QUICKREF_STEP):
        struct.pack_into("<H", buf, qr_slot, offsets[entry_i])
        qr_slot -= 2
    return bytes(buf)


def build_chm(src_dir: str, out_path: str) -> dict[str, int]:
    manifest_path = os.path.join(src_dir, "manifest.json")
    with open(manifest_path, "r", encoding="utf-8") as f:
        manifest = json.load(f)

    title = str(manifest["title"])
    default_topic = str(manifest["default_topic"]).lstrip("/")
    base_name = os.path.splitext(os.path.basename(out_path))[0].lower()
    toc_file = "toc.hhc"
    index_file = "index.hhk"

    # Collect all section-0 files (path -> bytes)
    # Leading '/' for content & system files; '::DataSpace/...' has NO leading '/'
    files: dict[str, bytes] = {}
    files["/"] = b""
    files["::DataSpace/NameList"] = build_namelist_uncompressed()
    files["/#SYSTEM"] = build_system_stream(title, default_topic, toc_file, index_file, base_name)
    files[f"/{toc_file}"] = render_hhc(manifest["toc"])
    files[f"/{index_file}"] = render_hhk(manifest.get("index", []))

    # Load all content files (HTML, CSS, GIF, BMP, PNG, ICO) from src_dir
    content_exts = {".html", ".htm", ".css", ".gif", ".bmp", ".png", ".jpg", ".jpeg", ".ico"}
    file_count = 0
    for root, _dirs, filenames in os.walk(src_dir):
        for fn in sorted(filenames):
            ext = os.path.splitext(fn)[1].lower()
            if ext not in content_exts:
                continue
            full = os.path.join(root, fn)
            rel = os.path.relpath(full, src_dir).replace(os.sep, "/")
            with open(full, "rb") as f:
                raw = f.read()
            files[f"/{rel}"] = raw
            file_count += 1

    if f"/{default_topic}" not in files:
        raise FileNotFoundError(f"Default topic '/{default_topic}' not found in {src_dir}")

    # Assign sequential offsets in Section 0 (Uncompressed content area)
    # Place ::DataSpace/NameList first at offset 0 (matches Microsoft ITSS convention)
    sec0_blob = bytearray()
    dir_entries: list[tuple[str, int, int, int]] = []

    ordered_keys = sorted(files.keys(), key=lambda s: s.lower())
    offsets_map: dict[str, tuple[int, int]] = {}

    # Write ::DataSpace/NameList at offset 0 first, then remaining non-empty streams
    write_order = ["::DataSpace/NameList"] + [
        k for k in ordered_keys if k != "::DataSpace/NameList"
    ]
    for k in write_order:
        payload = files[k]
        if len(payload) == 0:
            offsets_map[k] = (0, 0)
        else:
            off = len(sec0_blob)
            sec0_blob.extend(payload)
            offsets_map[k] = (off, len(payload))

    for k in ordered_keys:
        off, length = offsets_map[k]
        dir_entries.append((k, 0, off, length))

    pmgl_chunks, first_names = pack_pmgl_chunks(dir_entries)
    if len(pmgl_chunks) == 1:
        all_chunks = pmgl_chunks
        index_depth = 1
        root_idx = 0xFFFFFFFF
        first_pmgl = 0
        last_pmgl = 0
    else:
        pmgi = pack_pmgi_chunk(first_names)
        all_chunks = pmgl_chunks + [pmgi]
        index_depth = 2
        root_idx = len(pmgl_chunks)
        first_pmgl = 0
        last_pmgl = len(pmgl_chunks) - 1

    num_chunks = len(all_chunks)
    itsp_len = 84
    sec0_hdr_off = 96
    sec0_hdr_len = 24
    sec1_dir_off = sec0_hdr_off + sec0_hdr_len  # 120 (0x78)
    sec1_dir_len = itsp_len + num_chunks * CHUNK_SIZE
    content_off = sec1_dir_off + sec1_dir_len
    total_size = content_off + len(sec0_blob)

    itsf_hdr = (
        struct.pack("<4sIIIII", b"ITSF", 3, 96, 1, 0x6955A02A, 0x0409)
        + ITSF_GUID1
        + ITSF_GUID2
        + struct.pack("<QQQQQ", sec0_hdr_off, sec0_hdr_len, sec1_dir_off, sec1_dir_len, content_off)
    )
    assert len(itsf_hdr) == 96

    hdr_sec0 = struct.pack("<QQQ", 0x01FE, total_size, 0)
    assert len(hdr_sec0) == 24

    itsp_hdr = (
        struct.pack(
            "<4sIIIIIIIIIIII",
            b"ITSP",
            1,
            itsp_len,
            10,
            CHUNK_SIZE,
            QUICKREF_DENSITY,
            index_depth,
            root_idx,
            first_pmgl,
            last_pmgl,
            0xFFFFFFFF,
            num_chunks,
            0x0409,
        )
        + ITSP_GUID
        + struct.pack("<IIII", itsp_len, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF)
    )
    assert len(itsp_hdr) == 84

    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(itsf_hdr)
        f.write(hdr_sec0)
        f.write(itsp_hdr)
        for ch in all_chunks:
            f.write(ch)
        f.write(sec0_blob)

    return {
        "files": file_count,
        "entries": len(dir_entries),
        "chunks": num_chunks,
        "bytes": total_size,
    }


def main() -> int:
    if len(sys.argv) != 3 or sys.argv[1] in ("-h", "--help"):
        sys.stdout.write("Usage: build-chm.py <src_dir_with_manifest_json> <output.chm>\n")
        return 0 if (len(sys.argv) >= 2 and sys.argv[1] in ("-h", "--help")) else 2
    stats = build_chm(sys.argv[1], sys.argv[2])
    sys.stdout.write(
        f"[ok] Built {sys.argv[2]} ({stats['bytes']} bytes, "
        f"{stats['files']} content files, {stats['entries']} ITSF entries, "
        f"{stats['chunks']} dir chunk(s))\n"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
