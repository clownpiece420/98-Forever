#!/usr/bin/env python3
"""
Post-link PE fixer & verifier for Windows 98 SE NDIS 4.0 .SYS miniport binaries.
Matches shipping Microsoft Win98SE NDIS .SYS binaries (e.g. pcntn4m.sys):
  - Clears IMAGE_FILE_DLL (0x2000) & RELOCS_STRIPPED (0x0001), sets EXECUTABLE + 32BIT
  - Sets Subsystem == 1 (NT native), OS/Subsystem version 4.0, DllCharacteristics = 0
  - Clears empty Export Directory emitted by --shared
  - Marks kernel sections IMAGE_SCN_MEM_NOT_PAGED (0x08000000)
  - Verifies non-empty .reloc table
  - Verifies the ONLY imported DLL is uppercase NDIS.SYS
  - Recomputes PE OptionalHeader CheckSum
"""
import struct
import sys


def pe_checksum(data: bytes, csum_offset: int) -> int:
    total = 0
    length = len(data)
    for i in range(0, length - (length % 2), 2):
        if i == csum_offset or i == csum_offset + 2:
            continue
        word = data[i] | (data[i + 1] << 8)
        total += word
        total = (total & 0xFFFF) + (total >> 16)
    if length % 2:
        total += data[-1]
        total = (total & 0xFFFF) + (total >> 16)
    total = (total & 0xFFFF) + (total >> 16)
    return (total + length) & 0xFFFFFFFF


def rva_to_offset(rva: int, sections):
    for name, vsize, vaddr, rsize, roff, _ in sections:
        span = max(vsize, rsize)
        if vaddr <= rva < vaddr + span:
            return roff + (rva - vaddr)
    return None


def main():
    if len(sys.argv) != 2:
        sys.exit(f"Usage: {sys.argv[0]} <file.sys>")

    path = sys.argv[1]
    buf = bytearray(open(path, "rb").read())

    e_lfanew = struct.unpack_from("<I", buf, 0x3C)[0]
    assert buf[e_lfanew:e_lfanew + 4] == b"PE\0\0", "Not a PE image"

    coff_off = e_lfanew + 4
    machine, nsec, _, _, _, opt_sz, chars = struct.unpack_from("<HHIIIHH", buf, coff_off)
    assert machine == 0x014C, f"Expected i386 (0x014C), got 0x{machine:04X}"

    chars = (chars & ~0x2001) | 0x0102
    struct.pack_into("<H", buf, coff_off + 18, chars)

    opt_off = coff_off + 20
    assert struct.unpack_from("<H", buf, opt_off)[0] == 0x010B, "Not PE32"

    # OS 4.0, Subsystem 1 (Native), Subsystem version 4.0, DllCharacteristics = 0
    struct.pack_into("<HH", buf, opt_off + 40, 4, 0)
    struct.pack_into("<HH", buf, opt_off + 48, 4, 0)
    struct.pack_into("<H", buf, opt_off + 68, 1)
    struct.pack_into("<H", buf, opt_off + 70, 0)

    dd_off = opt_off + 96
    struct.pack_into("<II", buf, dd_off + 0 * 8, 0, 0)

    imp_rva, imp_sz = struct.unpack_from("<II", buf, dd_off + 1 * 8)
    rel_rva, rel_sz = struct.unpack_from("<II", buf, dd_off + 5 * 8)
    assert imp_rva and imp_sz, "Missing Import Directory!"
    assert rel_rva and rel_sz, "Missing .reloc Directory!"

    sec_off = opt_off + opt_sz
    sections = []
    non_paged_names = {b".text", b".rdata", b".data", b".idata", b".bss"}
    for i in range(nsec):
        so = sec_off + i * 40
        raw_name = bytes(buf[so:so + 8]).rstrip(b"\0")
        vsize, vaddr, rsize, roff = struct.unpack_from("<IIII", buf, so + 8)
        schars = struct.unpack_from("<I", buf, so + 36)[0]
        if raw_name in non_paged_names:
            schars |= 0x08000000  # IMAGE_SCN_MEM_NOT_PAGED
            struct.pack_into("<I", buf, so + 36, schars)
        sections.append((raw_name, vsize, vaddr, rsize, roff, schars))

    imp_off = rva_to_offset(imp_rva, sections)
    assert imp_off is not None, "Cannot resolve Import Directory RVA"
    dlls = []
    cur = imp_off
    while True:
        orig_ft, ts, fwd, name_rva, ft = struct.unpack_from("<IIIII", buf, cur)
        if orig_ft == 0 and name_rva == 0 and ft == 0:
            break
        noff = rva_to_offset(name_rva, sections)
        end = buf.index(0, noff)
        dll_name = bytes(buf[noff:end])
        if dll_name.upper() == b"NDIS.SYS":
            buf[noff:end] = b"NDIS.SYS"
            dll_name = b"NDIS.SYS"
        dlls.append(dll_name.decode("ascii", "replace"))
        cur += 20

    assert dlls == ["NDIS.SYS"], f"Unexpected imports (must import ONLY NDIS.SYS): {dlls}"

    csum_off = opt_off + 64
    csum = pe_checksum(bytes(buf), csum_off)
    struct.pack_into("<I", buf, csum_off, csum)

    open(path, "wb").write(buf)
    print(f"[fix_pe_ndis ok] {path}: {len(buf)} bytes, reloc={rel_sz}B, imports={dlls}, checksum=0x{csum:08X}")


if __name__ == "__main__":
    main()
