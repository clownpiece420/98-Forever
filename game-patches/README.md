# Optional Game Compatibility Patches (Win98 SE)

Clean-room MIT compatibility shims and non-destructive PE32 patchers for running select post-Win98 DirectX 9 games natively on **Windows 98 SE** without KernelEx.

All shim DLLs are freestanding Win98 PE32 binaries (OS/Subsystem `4.0`, zero `msvcrt.dll`/`libgcc` runtime dependencies, linking only stock Win98 SE system DLLs).

> [!IMPORTANT]
> - **Targeted game shims only:** Place built DLLs **only inside the target game's directory** — never copy them into `C:\WINDOWS\SYSTEM`.
> - **Bring your own game & DirectX 9.0c media:** No game files and no Microsoft DLLs are included here. These patches require **DirectX 9.0c** (`directx_dec2006_redist.exe` — the last Win98-compatible release) with **`d3dx9_31.dll`** installed in `C:\WINDOWS\SYSTEM` (or alongside the game `.exe`).
> - **Host-side Python 3 patchers:** The `patch_*.py` scripts run with Python 3 on the Linux host (for example against `/mnt/win98/C/...`) or any modern PC — they are not meant to run inside Win98. Each script preserves an untouched `<exe>.orig` backup before modifying the executable.

---

## Building

Requires 32-bit MinGW-w64 (`gcc-mingw-w64-i686`):

```bash
# From repository root:
make game-patches

# Or build a single patch set directly:
make -C game-patches/touhou-12-15
make -C game-patches/touhou-20
```

---

## Available Patches

### 1. Touhou 12 (*Undefined Fantastic Object*) & Touhou 15 (*Legacy of Lunatic Kingdom*) — `touhou-12-15/`

Targets MSVC 2008–2013 Touhou DX9 executables that require XP/2000+ `KERNEL32` APIs and Unicode (`*W`) thunks on Win98 SE.

**What it does:**
- `patch_touhou.py`: Backs up `<exe>.orig`, sets PE OS/Subsystem versions to `4.0`, clears `CheckSum` and modern `DllCharacteristics`, and rewrites exact-length import names in place:
  - `d3dx9_40.dll` / `d3dx9_43.dll` → `d3dx9_31.dll`
  - `KERNEL32.dll` → `th98_k32.dll`
- `th98_k32.dll`: Provides 28 shimmed XP/2000+ and `*W` APIs (`EncodePointer`/`DecodePointer`, `SetFilePointerEx`, `GetModuleHandleExW`, `IsProcessorFeaturePresent` SSE/SSE2 via `CPUID`, `APPDATA` fallback to `C:\WINDOWS\Application Data`, locale/console/file `*W` thunks) and forwards 106 APIs directly to real Win98 SE `KERNEL32.DLL`.

**Usage:**
```bash
make -C game-patches/touhou-12-15
cp game-patches/touhou-12-15/th98_k32.dll "/mnt/win98/C/path/to/Touhou 12/"
python3 game-patches/touhou-12-15/patch_touhou.py \
  "/mnt/win98/C/path/to/Touhou 12/th12.exe" \
  "/mnt/win98/C/path/to/Touhou 12/custom.exe"
```
*(Same steps for Touhou 15: patch `th15.exe` and `custom.exe` and place `th98_k32.dll` beside them.)*

---

### 2. Touhou 20 (*Fossilized Wonders*) — `touhou-20/`

Targets the MSVC 2022 statically-linked UCRT DX9 build of Touhou 20 (`th20.exe` and `custom.exe`).

**What it does:**
- `patch_th20.py`: Backs up `<exe>.orig`, sets PE OS/Subsystem versions to `4.0`, clears `CheckSum` and `DllCharacteristics`, rewrites exact-length import names in place (`d3dx9_43.dll` → `d3dx9_31.dll`, `KERNEL32.dll` → `th20_k32.dll`, `USER32.dll` → `th20u3.dll`, `GDI32.dll` → `th20g.dll`, `WINMM.dll` → `th20w.dll`), and patches two standard MSVC 2019/2022 UCRT inline NT-PEB helper sequences (`fs:[0x18]->[+0x30]`, which otherwise fault on Win9x's PDB) to `xor eax, eax; ret`.
- **6 freestanding shim DLLs:**
  - `th20_k32.dll` — 58 Vista/Win7/UCRT + `*W` shims (FLS backed by TLS, SRWLock, ConditionVariable, InitOnce, UTF-8 `MultiByteToWideChar`/`WideCharToMultiByte`, `GetFileInformationByHandleEx`, `LCMapStringEx`/`GetLocaleInfoEx`, `SystemFunction036` non-crypto RNG for CRT `rand_s`, `APPDATA` fallback, plus a 128-slot `HeapFree` quarantine ring working around Touhou 20's intrusive `LinkInf` post-delete use-after-free on Win98's heap) + 58 direct `KERNEL32` forwarders.
  - `th20u3.dll` — 15 `USER32` `*W` + XP RawInput shims + 34 direct `USER32` forwarders.
  - `th20g.dll` — `CreateFontW`, `EnumFontFamiliesExW`, `GetTextExtentPoint32W`, `TextOutW` + `GDI32` forwarders.
  - `th20w.dll` — `joyGetDevCapsW` + `WINMM` forwarders.
  - `XINPUT1_4.dll` — Minimal stub returning `ERROR_DEVICE_NOT_CONNECTED` so Touhou 20 falls back cleanly to keyboard + DirectInput8.
  - `gdiplus.dll` — Minimal stub where startup/shutdown succeed cleanly and bitmap save returns an error (in-game PNG screenshots are gracefully skipped).

**Usage:**
```bash
make -C game-patches/touhou-20
cp game-patches/touhou-20/*.dll "/mnt/win98/C/path/to/Touhou 20/"
python3 game-patches/touhou-20/patch_th20.py \
  "/mnt/win98/C/path/to/Touhou 20/th20.exe" \
  "/mnt/win98/C/path/to/Touhou 20/custom.exe"
```

### Known Caveats
- **In-game PNG screenshots (Touhou 20):** Disabled by the minimal `gdiplus.dll` stub; use host/compositor screenshots instead.
- **Gamepad input (Touhou 20):** `XINPUT1_4.dll` intentionally reports no XInput controller so DirectInput8 / keyboard input is used.
- **Non-ASCII paths & locales:** Win98 SE uses ANSI (`CP_ACP`) internally; install games into ASCII paths (e.g. `C:\Games\th20\`) for best results.
- **Restoring originals:** Delete the patched `.exe` and rename `<exe>.orig` back to `<exe>`.
