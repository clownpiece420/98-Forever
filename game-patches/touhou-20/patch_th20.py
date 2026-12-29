#!/usr/bin/env python3
"""
Patch Touhou 20 ~ Fossilized Wonders (th20.exe & custom.exe) for native
Windows 98 SE execution without KernelEx:
  - Backs up untouched originals to <exe>.orig (never overwrites existing .orig)
  - Sets PE OptionalHeader OS/Subsystem versions to 4.0, clears CheckSum & DllChars
  - Rewrites exact-length import table DLL names in-place:
      * d3dx9_43.dll -> d3dx9_31.dll (12 chars)
      * KERNEL32.dll -> th20_k32.dll (12 chars)
      * USER32.dll   -> th20u3.dll   (10 chars)
      * GDI32.dll    -> th20g.dll    (9 chars)
      * WINMM.dll    -> th20w.dll    (9 chars)
"""
import os, shutil, struct, sys

REPLACEMENTS = {
    b"d3dx9_43.dll": b"d3dx9_31.dll",
    b"kernel32.dll": b"th20_k32.dll",
    b"user32.dll":   b"th20u3.dll",
    b"gdi32.dll":    b"th20g.dll",
    b"winmm.dll":    b"th20w.dll",
}

# MSVC 2019/2022 UCRT inline NT-PEB helpers (fs:[0x18]->[+0x30] assumes NT PEB,
# which crashes on Win98SE's 9x PDB!). Replace with `xor eax, eax; ret`.
NT_PEB_PATTERNS = [
    # mov eax, fs:0x18; mov eax, [eax+0x30]; mov eax, [eax+0x68]; shr eax, 8; and al, 1; ret
    (
        bytes.fromhex("64 a1 18 00 00 00 8b 40 30 8b 40 68 c1 e8 08 24 01 c3"),
        "UCRT_PEB_NtGlobalFlag",
    ),
    # mov eax, fs:0x18; mov eax, [eax+0x30]; mov eax, [eax+0x10]; mov eax, [eax+0x08]; shr eax, 31; ret
    (
        bytes.fromhex("64 a1 18 00 00 00 8b 40 30 8b 40 10 8b 40 08 c1 e8 1f c3"),
        "UCRT_PEB_ProcessParameters_Flags",
    ),
]

def patch_pe(path):
    orig = path + ".orig"
    if not os.path.exists(orig):
        shutil.copy2(path, orig)
    with open(orig, "rb") as f:
        data = bytearray(f.read())

    if data[:2] != b"MZ":
        raise RuntimeError(f"{path}: not an MZ executable")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe+4] != b"PE\0\0":
        raise RuntimeError(f"{path}: missing PE signature")
    _, nsec, _, _, _, opt_sz, _ = struct.unpack_from("<HHIIIHH", data, pe + 4)
    opt = pe + 24
    if struct.unpack_from("<H", data, opt)[0] != 0x10B:
        raise RuntimeError(f"{path}: not a PE32 (32-bit) binary")

    struct.pack_into("<HH", data, opt + 40, 4, 0)
    struct.pack_into("<HH", data, opt + 48, 4, 0)
    struct.pack_into("<I",  data, opt + 64, 0)
    struct.pack_into("<H",  data, opt + 70, 0)

    secs = []
    so = opt + opt_sz
    for i in range(nsec):
        o = so + i * 40
        vsz, va, rsz, ra = struct.unpack_from("<IIII", data, o + 8)
        secs.append((va, max(vsz, rsz), ra))

    def r2o(rva):
        for va, vsz, ra in secs:
            if va <= rva < va + vsz:
                return ra + (rva - va)
        return None

    imp_rva, _ = struct.unpack_from("<II", data, opt + 96 + 8)
    o = r2o(imp_rva)
    changed = []
    while o is not None:
        ilt, td, fc, name_rva, iat = struct.unpack_from("<IIIII", data, o)
        if ilt == 0 and name_rva == 0 and iat == 0:
            break
        no = r2o(name_rva)
        end = data.find(b"\0", no)
        old_name = bytes(data[no:end])
        key = old_name.lower()
        if key in REPLACEMENTS:
            new_name = REPLACEMENTS[key]
            assert len(new_name) == len(old_name), (old_name, new_name)
            data[no:end] = new_name
            changed.append((old_name.decode(), new_name.decode()))
        o += 20

    peb_patched = []
    for pat, label in NT_PEB_PATTERNS:
        pos = 0
        while True:
            idx = data.find(pat, pos)
            if idx < 0:
                break
            repl = b"\x33\xc0\xc3" + b"\x90" * (len(pat) - 3)
            data[idx:idx+len(pat)] = repl
            peb_patched.append((label, hex(idx)))
            pos = idx + len(pat)

    with open(path, "wb") as f:
        f.write(data)
    print(f"Patched {path}: OS/Subsys=4.0, imports={changed}, peb_patches={peb_patched}")

if __name__ == "__main__":
    if len(sys.argv) < 2:
        print(f"Usage: {sys.argv[0]} <th20.exe> [custom.exe ...]", file=sys.stderr)
        sys.exit(1)
    for p in sys.argv[1:]:
        patch_pe(p)
