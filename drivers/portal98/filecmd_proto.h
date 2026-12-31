/*
 * filecmd_proto.h - Wire Protocol between Win98 HOSTCMD.EXE and Host portal-filecmd
 *
 * Dual-pane Total Commander style native Win98 file manager where 100% of file
 * I/O (copy_file_range / FICLONE reflink / O(1) rename / >4GB 64-bit transfers)
 * executes natively on the Linux micro-host without pushing bytes through Win98
 * or VirtIO-9P.
 *
 * Transport: TCP localhost 127.0.0.1:9901 (Win98 QEMU SLiRP: 10.0.2.2:9901)
 * Byte order: Little-endian, 1-byte packed.
 */
#ifndef FILECMD_PROTO_H
#define FILECMD_PROTO_H

#include <stdint.h>

#define FCMD_MAGIC          0x444D4346u  /* 'FCMD' */
#define FCMD_DEFAULT_PORT   9901u
#define FCMD_MAX_PAYLOAD    (4u * 1024u * 1024u)

/* Client (Win98) -> Host */
#define FMSG_HELLO          1u
#define FMSG_LIST_ROOTS     2u
#define FMSG_LIST_DIR       3u
#define FMSG_START_OP       4u
#define FMSG_CONFLICT_REPLY 5u
#define FMSG_CANCEL_OP      6u
#define FMSG_MKDIR          7u
#define FMSG_RENAME         8u
#define FMSG_OPEN_ITEM      9u
#define FMSG_STAT_ITEM      10u

/* Host -> Client (Win98) */
#define FMSG_ROOTS_RESP     101u
#define FMSG_DIR_RESP       102u
#define FMSG_OP_PROGRESS    103u
#define FMSG_OP_CONFLICT    104u
#define FMSG_SIMPLE_RESP    105u
#define FMSG_STAT_RESP      106u

/* File operation types */
#define FOP_COPY            1u
#define FOP_MOVE            2u
#define FOP_DELETE          3u

/* Operation progress states */
#define FSTATE_SCANNING     0u
#define FSTATE_RUNNING      1u
#define FSTATE_DONE         2u
#define FSTATE_ERROR        3u
#define FSTATE_CANCELLED    4u

/* Operation progress flags */
#define FPROG_REFLINK       0x0001u
#define FPROG_FAST_RENAME   0x0002u

/* Conflict resolution actions */
#define FCONFLICT_OVERWRITE     1u
#define FCONFLICT_OVERWRITE_ALL 2u
#define FCONFLICT_SKIP          3u
#define FCONFLICT_SKIP_ALL      4u
#define FCONFLICT_CANCEL        5u

/* Open item modes */
#define FOPEN_DEFAULT       0u  /* portal-open (Win98 HKCR / Portal app / mount .iso / install .deb) */
#define FOPEN_EXPLORER      1u  /* Open folder in native Windows 98 Explorer */
#define FOPEN_TERMINAL      2u  /* Open Linux Terminal in folder */
#define FOPEN_DRIVES_CPL    3u  /* Open Drives & Media Control Panel */

/* Directory entry flags */
#define FENT_DIR            0x0001u
#define FENT_SYMLINK        0x0002u
#define FENT_HIDDEN         0x0004u
#define FENT_READONLY       0x0008u
#define FENT_EXEC           0x0010u

/* Root drive flags */
#define FROOT_READONLY      0x0001u
#define FROOT_WIN98_C       0x0002u
#define FROOT_HOME_L        0x0004u
#define FROOT_HOST_DRIVE    0x0008u
#define FROOT_LINUX_ROOT    0x0010u

#pragma pack(push, 1)

typedef struct fcmd_hdr {
    uint32_t magic;
    uint16_t type;
    uint16_t flags;
    uint32_t req_id;
    uint32_t len;
} fcmd_hdr_t;                   /* 16 bytes */

typedef struct fcmd_hello {
    uint32_t version;
    uint32_t flags;
} fcmd_hello_t;                 /* 8 bytes */

typedef struct fcmd_root {
    char     letter[4];         /* "L:", "M:", "C:", "/" */
    char     label[32];         /* Friendly label ("Linux Home", "GamesSSD", "Win98 C:", "Host /") */
    char     fs[16];            /* Filesystem type ("ext4", "ntfs", "exfat", "fuse") */
    char     linux_path[88];    /* UTF-8 host root path */
    uint64_t total_bytes;
    uint64_t free_bytes;
    uint32_t flags;             /* FROOT_* */
} fcmd_root_t;                  /* 4+32+16+88 + 8+8+4 = 160 bytes */

typedef struct fcmd_roots_resp {
    uint16_t count;
    uint16_t pad;
    /* Followed by count * fcmd_root_t */
} fcmd_roots_resp_t;            /* 4 bytes */

typedef struct fcmd_list_dir_req {
    uint8_t  pane;              /* 0 = left, 1 = right */
    uint8_t  show_hidden;       /* 1 = include dotfiles */
    uint16_t path_len;          /* UTF-8 path bytes following */
    /* Followed by char path_utf8[path_len] */
} fcmd_list_dir_req_t;          /* 4 bytes */

typedef struct fcmd_dir_resp {
    uint8_t  pane;
    uint8_t  ok;
    uint16_t pad;
    uint32_t count;             /* Number of entries following */
    uint64_t total_bytes;
    uint64_t free_bytes;
    uint16_t path_utf8_len;
    uint16_t path_disp_len;
    uint16_t err_len;
    uint16_t pad2;
    /* Followed by:
     *   char path_utf8[path_utf8_len]
     *   char path_disp[path_disp_len]  (CP1252 display path, e.g. "M:\Games")
     *   char err_msg[err_len]          (CP1252 error string when ok == 0)
     *   count * (fcmd_entry_hdr_t + utf8_name[utf8_len] + disp_name[disp_len])
     */
} fcmd_dir_resp_t;              /* 4+4+8+8+8 = 32 bytes */

typedef struct fcmd_entry_hdr {
    uint64_t size;
    int64_t  mtime;             /* Unix epoch seconds */
    uint16_t flags;             /* FENT_* */
    uint16_t utf8_len;          /* Exact Linux UTF-8 entry name length */
    uint16_t disp_len;          /* Win98 CP1252 display name length */
    uint16_t pad;
    /* Followed by utf8_name[utf8_len], disp_name[disp_len] */
} fcmd_entry_hdr_t;             /* 24 bytes */

typedef struct fcmd_start_op_req {
    uint8_t  op;                /* FOP_* */
    uint8_t  src_pane;
    uint16_t item_count;
    uint16_t src_dir_len;
    uint16_t dst_dir_len;
    /* Followed by:
     *   src_dir_utf8[src_dir_len]
     *   dst_dir_utf8[dst_dir_len]
     *   item_count * (uint16_t name_len + name_utf8[name_len])
     */
} fcmd_start_op_req_t;          /* 8 bytes */

typedef struct fcmd_conflict_reply {
    uint32_t job_id;
    uint8_t  action;            /* FCONFLICT_* */
    uint8_t  pad[3];
} fcmd_conflict_reply_t;        /* 8 bytes */

typedef struct fcmd_cancel_op {
    uint32_t job_id;
} fcmd_cancel_op_t;             /* 4 bytes */

typedef struct fcmd_op_progress {
    uint32_t job_id;
    uint8_t  op;
    uint8_t  state;             /* FSTATE_* */
    uint16_t flags;             /* FPROG_* */
    uint64_t total_bytes;
    uint64_t done_bytes;
    uint64_t file_bytes;
    uint64_t file_done;
    uint32_t total_files;
    uint32_t done_files;
    uint32_t speed_kbps;        /* Instant/smoothed KiB/s */
    uint32_t eta_sec;           /* Estimated remaining seconds */
    char     cur_file[160];     /* CP1252 current filename */
    char     dst_path[160];     /* CP1252 destination display path */
    char     status_msg[160];   /* CP1252 status / completion / error summary */
} fcmd_op_progress_t;           /* 8 + 32 + 16 + 480 = 536 bytes */

typedef struct fcmd_op_conflict {
    uint32_t job_id;
    uint8_t  is_dir;
    uint8_t  pad[3];
    uint64_t src_size;
    int64_t  src_mtime;
    uint64_t dst_size;
    int64_t  dst_mtime;
    char     name[160];
    char     dst_dir[160];
} fcmd_op_conflict_t;           /* 8 + 32 + 320 = 360 bytes */

typedef struct fcmd_mkdir_req {
    uint8_t  pane;
    uint8_t  pad;
    uint16_t dir_len;
    uint16_t name_len;
    uint16_t pad2;
    /* Followed by dir_utf8[dir_len], name_utf8[name_len] */
} fcmd_mkdir_req_t;             /* 8 bytes */

typedef struct fcmd_rename_req {
    uint8_t  pane;
    uint8_t  pad;
    uint16_t dir_len;
    uint16_t old_len;
    uint16_t new_len;
    /* Followed by dir_utf8[dir_len], old_utf8[old_len], new_utf8[new_len] */
} fcmd_rename_req_t;            /* 8 bytes */

typedef struct fcmd_open_req {
    uint8_t  mode;              /* FOPEN_* */
    uint8_t  pad;
    uint16_t path_len;
    /* Followed by path_utf8[path_len] */
} fcmd_open_req_t;              /* 4 bytes */

typedef struct fcmd_stat_req {
    uint16_t path_len;
    uint16_t pad;
    /* Followed by path_utf8[path_len] */
} fcmd_stat_req_t;              /* 4 bytes */

typedef struct fcmd_simple_resp {
    uint8_t  ok;
    uint8_t  pane;
    uint16_t pad;
    char     msg[192];
} fcmd_simple_resp_t;           /* 196 bytes */

typedef struct fcmd_stat_resp {
    uint8_t  ok;
    uint8_t  pad[3];
    char     text[768];
} fcmd_stat_resp_t;             /* 772 bytes */

#pragma pack(pop)

#endif /* FILECMD_PROTO_H */
