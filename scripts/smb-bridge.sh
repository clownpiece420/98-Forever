#!/usr/bin/env bash
# Starts an unprivileged localhost-only Samba 4 SMB1/LANMAN1 server on 127.0.0.1:4139
# serving the shared directory to Win98SE via QEMU guestfwd (\\10.0.2.4\SHARED).
set -euo pipefail
LAB_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SHARE_DIR="${1:-${LAB_ROOT}/shared}"
PORT="${2:-4139}"
RUN_DIR="/tmp/win98-smb-bridge-${PORT}"

mkdir -p "${SHARE_DIR}/Downloads" "${RUN_DIR}/priv" "${RUN_DIR}/lock" "${RUN_DIR}/state" "${RUN_DIR}/cache" "${RUN_DIR}/ncalrpc"

cat > "${RUN_DIR}/smb.conf" <<EOF
[global]
workgroup = WORKGROUP
netbios name = LINUXHOST
server string = Win98 Host Shared Folder
interfaces = 127.0.0.1
bind interfaces only = yes
smb ports = ${PORT}
server min protocol = LANMAN1
lanman auth = yes
ntlm auth = yes
security = user
map to guest = Bad User
guest account = $(id -un)
load printers = no
printing = bsd
disable spoolss = yes
usershare max shares = 0
private dir = ${RUN_DIR}/priv
pid directory = ${RUN_DIR}
lock directory = ${RUN_DIR}/lock
state directory = ${RUN_DIR}/state
cache directory = ${RUN_DIR}/cache
ncalrpc dir = ${RUN_DIR}/ncalrpc
log file = ${RUN_DIR}/smbd.log

[SHARED]
path = ${SHARE_DIR}
read only = no
guest ok = yes
EOF

exec /usr/sbin/smbd -F --no-process-group -s "${RUN_DIR}/smb.conf"
