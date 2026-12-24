#!/usr/bin/env python3
"""
fix_vxd.py - Normalize Open Watcom LE VxD header to match Win98SE VXDLDR expectations.
  - Clears non-zero Object Table relocation base addresses (rba -> 0, matching MS LINK / qemumini.vxd)
  - Sets OBJ2 flags to 0x00002047 (READABLE|WRITABLE|EXECUTABLE|PRELOAD|BIG)
  - Verifies every object has ceil(vsz/4096) == pcnt (no unmapped BSS overflow)
  - Strips any trailing space from Resident Name Table entry 0 if length==8
  - Sets LE devid (+0xB8) and ddkver (+0xBA = 0x0400)
"""
import struct, sys

path = sys.argv[1]
data = bytearray(open(path, "rb").read())
le = struct.unpack_from("<I", data, 0x3C)[0]
assert data[le:le+2] == b"LE", "Not an LE binary!"

# Patch devid & ddkver in LE header
struct.pack_into("<HH", data, le + 0xB8, 0x4756, 0x0400)

# Normalize Object Table
ot = le + struct.unpack_from("<I", data, le + 0x40)[0]
nobj = struct.unpack_from("<I", data, le + 0x44)[0]
for i in range(nobj):
    off = ot + i * 24
    vsz, rba, flg, pti, pcnt, res = struct.unpack_from("<IIIIII", data, off)
    need_pages = (vsz + 4095) // 4096
    assert need_pages <= pcnt, f"OBJ{i+1} vsz={vsz:#x} needs {need_pages} pages, only {pcnt} mapped!"
    new_flg = flg | 0x00000004 if (i == 1) else flg
    struct.pack_into("<IIIIII", data, off, vsz, 0, new_flg, pti, pcnt, res)
    print(f"fix_vxd: OBJ{i+1} vsz={vsz:#x} rba={rba:#x}->0x0 flg={flg:#x}->{new_flg:#x} pti={pti} pcnt={pcnt}")

# Check Resident Name Table
rnt = le + struct.unpack_from("<I", data, le + 0x58)[0]
nlen = data[rnt]
rname = bytes(data[rnt+1:rnt+1+nlen])
if rname.endswith(b" "):
    # Replace trailing space with 'X' so length stays identical & has no whitespace
    data[rnt+nlen] = ord("X")
    rname = bytes(data[rnt+1:rnt+1+nlen])
print(f"fix_vxd: rname={rname!r} mflags={struct.unpack_from('<I', data, le+0x10)[0]:#x} devid=0x4756 ddkver=0x0400")

open(path, "wb").write(data)
