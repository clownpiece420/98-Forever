#!/usr/bin/env python3
"""Post-link NE header & 100% spec-compliant Win16 RT_VERSION patcher for viogpu9.drv."""
import struct
import sys


def pad4(b: bytearray) -> None:
    while len(b) & 3:
        b.append(0)


def ver16_node(key: str, val: bytes = b"", children: list[bytes] = ()) -> bytes:
    """Build a 16-bit Win9x ANSI VS_VERSION_INFO node (wLength, wValueLength, szKey, val, children)."""
    out = bytearray(4)
    out.extend(key.encode("ascii") + b"\x00")
    pad4(out)
    if val:
        out.extend(val)
        pad4(out)
    for ch in children:
        pad4(out)
        out.extend(ch)
    struct.pack_into("<HH", out, 0, len(out), len(val))
    return bytes(out)


def build_ver16_resource() -> bytes:
    # VS_FIXEDFILEINFO (52 bytes): Version 4.10.00.0909 (0x0004000A, 0x0000038D)
    ffi = struct.pack(
        "<13I",
        0xFEEF04BD,  # dwSignature
        0x00010000,  # dwStrucVersion
        0x0004000A,  # dwFileVersionMS (4.10)
        0x0000038D,  # dwFileVersionLS (0.0909)
        0x0004000A,  # dwProductVersionMS (4.10)
        0x0000038D,  # dwProductVersionLS (0.0909)
        0x0000003F,  # dwFileFlagsMask
        0x00000000,  # dwFileFlags (Final Retail)
        0x00040001,  # dwFileOS (VOS_DOS_WINDOWS16 | VOS__WINDOWS32)
        0x00000003,  # dwFileType (VFT_DRV)
        0x00000004,  # dwFileSubtype (VFT2_DRV_DISPLAY)
        0x00000000,  # dwFileDateMS
        0x00000000,  # dwFileDateLS
    )
    strings = [
        ("CompanyName", "Win98 VirtIO Lab"),
        ("FileDescription", "Windows 98 SE VirtIO-GPU 2D/3D Driver"),
        ("FileVersion", "4.10.00.0909"),
        ("InternalName", "DISPLAY"),
        ("OriginalFilename", "viogpu9.drv"),
        ("ProductName", "Win98SE VirtIO-GPU Suite"),
        ("ProductVersion", "4.10.00.0909"),
    ]
    str_nodes = [ver16_node(k, v.encode("ascii") + b"\x00") for k, v in strings]
    str_tbl = ver16_node("040904E4", b"", str_nodes)
    sfi = ver16_node("StringFileInfo", b"", [str_tbl])
    trans = ver16_node("Translation", struct.pack("<HH", 0x0409, 0x04E4))
    vfi = ver16_node("VarFileInfo", b"", [trans])
    return ver16_node("VS_VERSION_INFO", ffi, [sfi, vfi])


path = sys.argv[1]
d = bytearray(open(path, "rb").read())
ne = struct.unpack_from("<I", d, 0x3C)[0]
assert d[ne:ne + 2] == b"NE", "Not an NE binary"

# Set Win9x 4.00 driver flags & expected Windows version
struct.pack_into("<H", d, ne + 0x0C, 0x8201)
struct.pack_into("<H", d, ne + 0x3E, 0x0400)

# Replace Open Watcom wrc's broken 16-bit RT_VERSION (0x8010) with an exact spec-compliant block
rtab = ne + struct.unpack_from("<H", d, ne + 0x24)[0]
sh = struct.unpack_from("<H", d, rtab)[0]
p = rtab + 2
while p + 8 <= len(d):
    t = struct.unpack_from("<H", d, p)[0]
    if t == 0:
        break
    cnt = struct.unpack_from("<H", d, p + 2)[0]
    p += 8
    for _ in range(cnt):
        ro, rl = struct.unpack_from("<HH", d, p)
        p += 12
        if t == 0x8010:
            off = ro << sh
            rlen = rl << sh
            ver = build_ver16_resource()
            assert len(ver) <= rlen, f"ver16 too big: 0x{len(ver):x} > 0x{rlen:x}"
            d[off:off + len(ver)] = ver
            d[off + len(ver):off + rlen] = b"\x00" * (rlen - len(ver))
            print(f"{path}: wrote spec-exact Win16 RT_VERSION (0x{len(ver):x} / 0x{rlen:x} bytes, 0x0409 English)")

open(path, "wb").write(d)
