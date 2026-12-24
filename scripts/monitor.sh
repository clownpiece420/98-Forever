#!/usr/bin/env bash
# Interactive or one-shot QEMU HMP monitor client.
# Examples:
#   ./scripts/monitor.sh                  # interactive monitor shell
#   ./scripts/monitor.sh "info pci"       # one-shot PCI dump
#   ./scripts/monitor.sh "info irq"       # IRQ counts
#   ./scripts/monitor.sh "savevm desktop" # save VM state snapshot

set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"

if [[ ! -S "${MONITOR_SOCK}" ]]; then
  echo "ERROR: QEMU monitor socket not found at ${MONITOR_SOCK}. Is the VM running?" >&2
  exit 1
fi

if [[ $# -gt 0 ]]; then
  printf '%s\n' "$*" | socat - "UNIX-CONNECT:${MONITOR_SOCK}"
else
  exec socat -,raw,echo=0 "UNIX-CONNECT:${MONITOR_SOCK}"
fi
