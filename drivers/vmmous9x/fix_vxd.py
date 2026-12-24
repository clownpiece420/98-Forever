#!/usr/bin/env python3
"""Normalize Open Watcom LE VxD header for Win98SE VXDLDR."""
import struct, sys

path = sys.argv[1]
data = bytearray(open(path, "rb").read())
le = struct.unpack_from("<I", data, 0x3C)[0]
assert data[le:le+2] == b"LE", "Not an LE binary!"

# Undefined_Device_ID = 0x0000, DDK ver = 0x0400
struct.pack_into("<HH", data, le + 0xB8, 0x0000, 0x0400)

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

rnt = le + struct.unpack_from("<I", data, le + 0x58)[0]
nlen = data[rnt]
rname = bytes(data[rnt+1:rnt+1+nlen])
if rname.endswith(b" "):
    data[rnt+nlen] = ord("X")
    rname = bytes(data[rnt+1:rnt+1+nlen])
print(f"fix_vxd: rname={rname!r} mflags={struct.unpack_from('<I', data, le+0x10)[0]:#x}")

open(path, "wb").write(data)
