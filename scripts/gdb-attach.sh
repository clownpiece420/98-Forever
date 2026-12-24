#!/usr/bin/env bash
# Attach GDB to the running QEMU guest on 127.0.0.1:1234.
# Usage:
#   ./scripts/gdb-attach.sh
#   ./scripts/gdb-attach.sh build/virtio_net.debug 0xC1234000

set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"

GDB_ARGS=(
  -ex "set architecture i386"
  -ex "set disassembly-flavor intel"
  -ex "target remote 127.0.0.1:${GDB_PORT}"
)

if [[ $# -ge 2 ]]; then
  SYM_FILE="$1"
  LOAD_ADDR="$2"
  GDB_ARGS+=(-ex "add-symbol-file ${SYM_FILE} ${LOAD_ADDR}")
elif [[ $# -eq 1 ]]; then
  GDB_ARGS+=(-ex "file $1")
fi

exec gdb "${GDB_ARGS[@]}"
