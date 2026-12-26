#!/usr/bin/env bash
# End-to-end Baka-Proof Backup Manager test against real /usr/bin/qemu-img
# compiled with AddressSanitizer + UndefinedBehaviorSanitizer.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BIOS_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
TEST_BIN="${BIOS_DIR}/test_bios"

if ! command -v qemu-img >/dev/null 2>&1; then
  echo "=== Baka-Proof Backup qemu-img E2E: SKIPPED (qemu-img not installed) ==="
  exit 0
fi

TMPDIR="$(mktemp -d)"
trap 'rm -rf "${TMPDIR}"' EXIT

echo "=== Baka-Proof Backup Manager Real qemu-img E2E Test (ASan/UBSan) ==="
qemu-img create -f qcow2 "${TMPDIR}/win98-golden.qcow2.bak" 4M >/dev/null
chmod 0444 "${TMPDIR}/win98-golden.qcow2.bak"
(cd "${TMPDIR}" && qemu-img create -f qcow2 -b "win98-golden.qcow2.bak" -F qcow2 "win98.qcow2" >/dev/null)

"${TEST_BIN}" --qemu-img-e2e "${TMPDIR}"

# Verify restored COW disk actually backs onto relative win98-golden.qcow2.bak!
INFO="$(qemu-img info "${TMPDIR}/win98.qcow2")"
if ! grep -Fq "win98-golden.qcow2.bak" <<< "${INFO}"; then
  echo "  [FAIL] Restored COW disk does not reference win98-golden.qcow2.bak!" >&2
  exit 1
fi
echo "  [PASS] Restored COW backing chain verified cleanly via qemu-img info"
