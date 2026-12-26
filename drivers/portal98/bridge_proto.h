/*
 * bridge_proto.h - Shared Wire Protocol for Win98SE Guest Agent (win98bridge.exe)
 *                  <-> Host FUSE3 & App Broker Daemon (win98-fuse)
 *
 * Transport: Outbound TCP from Win98SE (10.0.2.2:9899) -> Host (127.0.0.1:9899).
 * Serves:
 *   1) Live cache-coherent Win98 C:\ VFAT/VCACHE filesystem over Linux FUSE3 (/mnt/win98/C)
 *   2) Host -> Win98 portal/native app launching (#39 / #22) & Explorer refresh (#8)
 *   3) Auto-mount of native VirtIO-9P L:\ drive (\\VIOFS\LINUX)
 */
#ifndef WIN98_BRIDGE_PROTO_H
#define WIN98_BRIDGE_PROTO_H

#include <stdint.h>

#define BRIDGE_MAGIC            0x42523938u  /* "89RB" */
#define BRIDGE_DEFAULT_PORT     9899u
#define BRIDGE_MAX_PAYLOAD      (256u * 1024u)
#define BRIDGE_MAX_IO           65536u
#define BRIDGE_MAX_HANDLES      64u
#define BRIDGE_MAX_ASSOC_RESP   32768u
#define BRIDGE_CTRL_SOCK        "/run/win98-appliance/win98-bridge.sock"

/* RPC Opcodes (Host -> Guest request; Guest replies with same op & seq) */
#define BOP_PING                1u
#define BOP_GETATTR             2u
#define BOP_READDIR             3u
#define BOP_OPEN                4u
#define BOP_CREATE              5u
#define BOP_RELEASE             6u
#define BOP_READ                7u
#define BOP_WRITE               8u
#define BOP_TRUNCATE            9u
#define BOP_UNLINK              10u
#define BOP_MKDIR               11u
#define BOP_RMDIR               12u
#define BOP_RENAME              13u
#define BOP_UTIMENS             14u
#define BOP_STATFS              15u
#define BOP_CHMOD               16u

/* Broker & Shell Control Opcodes */
#define BOP_LAUNCH_PORTAL       20u
#define BOP_SHELL_EXEC          21u
#define BOP_SH_NOTIFY           22u
#define BOP_MOUNT_L             23u
#define BOP_QUERY_ASSOC         24u  /* Query HKCR open command for .ext or URL scheme */
#define BOP_REG_ASSOC           25u  /* Sync/list/restore HKCR\Portal98App.* Open-With entries */

/* Open flags (platform-neutral wire bits matching POSIX subset) */
#define BOPEN_RDONLY            0x0000u
#define BOPEN_WRONLY            0x0001u
#define BOPEN_RDWR              0x0002u
#define BOPEN_ACCMODE           0x0003u
#define BOPEN_CREAT             0x0040u
#define BOPEN_EXCL              0x0080u
#define BOPEN_TRUNC             0x0200u
#define BOPEN_APPEND            0x0400u

/* Portable negative error codes returned in reply status */
#define BERR_OK                 0
#define BERR_EPERM             -1
#define BERR_ENOENT            -2
#define BERR_EIO               -5
#define BERR_EBADF             -9
#define BERR_ENOMEM            -12
#define BERR_EACCES            -13
#define BERR_EBUSY             -16
#define BERR_EEXIST            -17
#define BERR_EXDEV             -18
#define BERR_ENOTDIR           -20
#define BERR_EISDIR            -21
#define BERR_EINVAL            -22
#define BERR_EMFILE            -24
#define BERR_ENOSPC            -28
#define BERR_EROFS             -30
#define BERR_ENAMETOOLONG      -36
#define BERR_ENOTEMPTY         -39
#define BERR_ENOSYS            -38

#pragma pack(push, 1)

typedef struct bridge_hdr {
    uint32_t magic;
    uint16_t op;
    uint16_t flags;
    uint32_t seq;
    uint32_t len;
} bridge_hdr_t;

typedef struct bridge_status_resp {
    int32_t  status;
} bridge_status_resp_t;

typedef struct bridge_ping_resp {
    int32_t  status;
    uint32_t l_mounted;
    uint32_t drives_mask;
    uint32_t viofs_loaded;
} bridge_ping_resp_t;

typedef struct bridge_stat_resp {
    int32_t  status;
    uint32_t win_attr;
    uint32_t size_lo;
    uint32_t size_hi;
    int64_t  mtime_sec;
    int64_t  atime_sec;
    int64_t  ctime_sec;
} bridge_stat_resp_t;

typedef struct bridge_dirent_wire {
    uint32_t win_attr;
    uint32_t size_lo;
    uint32_t size_hi;
    int64_t  mtime_sec;
    int64_t  atime_sec;
    int64_t  ctime_sec;
    uint16_t name_len;
    /* followed by name_len bytes of CP1252 filename (not NUL-terminated) */
} bridge_dirent_wire_t;

typedef struct bridge_readdir_resp {
    int32_t  status;
    uint32_t count;
    /* followed by count variable-size bridge_dirent_wire_t entries */
} bridge_readdir_resp_t;

typedef struct bridge_open_req {
    uint32_t flags;
    uint32_t mode;
    /* followed by NUL-terminated CP1252 path */
} bridge_open_req_t;

typedef struct bridge_open_resp {
    int32_t  status;
    uint32_t fh;
} bridge_open_resp_t;

typedef struct bridge_release_req {
    uint32_t fh;
} bridge_release_req_t;

typedef struct bridge_read_req {
    uint32_t fh;
    uint64_t offset;
    uint32_t size;
} bridge_read_req_t;

typedef struct bridge_read_resp {
    int32_t  status;
    uint32_t got;
    /* followed by got raw bytes */
} bridge_read_resp_t;

typedef struct bridge_write_req {
    uint32_t fh;
    uint64_t offset;
    uint32_t size;
    /* followed by size raw bytes */
} bridge_write_req_t;

typedef struct bridge_write_resp {
    int32_t  status;
    uint32_t written;
} bridge_write_resp_t;

typedef struct bridge_truncate_req {
    uint64_t size;
    /* followed by NUL-terminated CP1252 path */
} bridge_truncate_req_t;

typedef struct bridge_utimens_req {
    int64_t  atime_sec;   /* < 0 = don't change */
    int64_t  mtime_sec;   /* < 0 = don't change */
    /* followed by NUL-terminated CP1252 path */
} bridge_utimens_req_t;

typedef struct bridge_chmod_req {
    uint32_t readonly;    /* 1 = set FILE_ATTRIBUTE_READONLY, 0 = clear */
    /* followed by NUL-terminated CP1252 path */
} bridge_chmod_req_t;

typedef struct bridge_statfs_resp {
    int32_t  status;
    uint32_t bsize;
    uint64_t blocks;
    uint64_t bfree;
    uint64_t bavail;
} bridge_statfs_resp_t;

#pragma pack(pop)

#endif /* WIN98_BRIDGE_PROTO_H */
