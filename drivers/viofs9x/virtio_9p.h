/*
 * virtio_9p.h - VirtIO-9P (9P2000.L) Protocol & Device Definitions
 *
 * Reference: OASIS VirtIO 1.2 (VirtIO 9P transport) & Linux fs/9p/9p.h (9P2000.L).
 */
#ifndef VIOFS9_VIRTIO_9P_H
#define VIOFS9_VIRTIO_9P_H

#include "virtio_modern.h"

/* PCI Device IDs for virtio-9p-pci */
#define VIRTIO_PCI_DEV_9P_TRANS     0x1009u  /* Transitional virtio-9p-pci */
#define VIRTIO_PCI_DEV_9P_MODERN    0x1049u  /* Modern 1.0 virtio-9p-pci */

/* VirtIO-9P feature bits (low 32 bits) */
#define VIRTIO_9P_F_MOUNT_TAG       (1UL << 0)

/* 9P2000.L Message Types */
#define P9_TLERROR          6u
#define P9_RLERROR          7u
#define P9_TSTATFS          8u
#define P9_RSTATFS          9u
#define P9_TLOPEN           12u
#define P9_RLOPEN           13u
#define P9_TLCREATE         14u
#define P9_RLCREATE         15u
#define P9_TSYMLINK         16u
#define P9_RSYMLINK         17u
#define P9_TREADLINK        22u
#define P9_RREADLINK        23u
#define P9_TGETATTR         24u
#define P9_RGETATTR         25u
#define P9_TSETATTR         26u
#define P9_RSETATTR         27u
#define P9_TREADDIR         40u
#define P9_RREADDIR         41u
#define P9_TFSYNC           50u
#define P9_RFSYNC           51u
#define P9_TLOCK            52u
#define P9_RLOCK            53u
#define P9_TMKDIR           72u
#define P9_RMKDIR           73u
#define P9_TRENAMEAT        74u
#define P9_RRENAMEAT        75u
#define P9_TUNLINKAT        76u
#define P9_RUNLINKAT        77u
#define P9_TVERSION         100u
#define P9_RVERSION         101u
#define P9_TATTACH          104u
#define P9_RATTACH          105u
#define P9_TWALK            110u
#define P9_RWALK            111u
#define P9_TREAD            116u
#define P9_RREAD            117u
#define P9_TWRITE           118u
#define P9_RWRITE           119u
#define P9_TCLUNK           120u
#define P9_RCLUNK           121u

#define P9_NOTAG            0xFFFFu
#define P9_NOFID            0xFFFFFFFFUL
#define P9_ROOT_FID         1UL

/* 9P2000.L Linux open flags (dotl) */
#define P9_DOTL_RDONLY      00000000UL
#define P9_DOTL_WRONLY      00000001UL
#define P9_DOTL_RDWR        00000002UL
#define P9_DOTL_CREAT       00000100UL
#define P9_DOTL_EXCL        00000200UL
#define P9_DOTL_TRUNC       00001000UL
#define P9_DOTL_APPEND      00002000UL
#define P9_DOTL_DIRECTORY   00200000UL

/* 9P2000.L getattr mask bits */
#define P9_GETATTR_MODE     0x00000001UL
#define P9_GETATTR_NLINK    0x00000002UL
#define P9_GETATTR_UID      0x00000004UL
#define P9_GETATTR_GID      0x00000008UL
#define P9_GETATTR_RDEV     0x00000010UL
#define P9_GETATTR_ATIME    0x00000020UL
#define P9_GETATTR_MTIME    0x00000040UL
#define P9_GETATTR_CTIME    0x00000080UL
#define P9_GETATTR_INO      0x00000100UL
#define P9_GETATTR_SIZE     0x00000200UL
#define P9_GETATTR_BLOCKS   0x00000400UL
#define P9_GETATTR_BASIC    0x000007FFUL

/* 9P2000.L setattr mask bits */
#define P9_SETATTR_MODE      0x00000001UL
#define P9_SETATTR_UID       0x00000002UL
#define P9_SETATTR_GID       0x00000004UL
#define P9_SETATTR_SIZE      0x00000008UL
#define P9_SETATTR_ATIME     0x00000010UL
#define P9_SETATTR_MTIME     0x00000020UL
#define P9_SETATTR_CTIME     0x00000040UL
#define P9_SETATTR_ATIME_SET 0x00000080UL
#define P9_SETATTR_MTIME_SET 0x00000100UL

/* 9P2000.L unlinkat flags */
#define P9_AT_REMOVEDIR     0x00000200UL

/* POSIX S_IFMT file mode bits */
#define P9_S_IFMT           0170000UL
#define P9_S_IFDIR          0040000UL
#define P9_S_IFREG          0100000UL
#define P9_S_IFLNK          0120000UL
#define P9_S_IWUSR          0000200UL

/* Linux errno values returned in Rlerror */
#define LINUX_EPERM         1u
#define LINUX_ENOENT        2u
#define LINUX_EIO           5u
#define LINUX_EBADF         9u
#define LINUX_ENOMEM        12u
#define LINUX_EACCES        13u
#define LINUX_EBUSY         16u
#define LINUX_EEXIST        17u
#define LINUX_EXDEV         18u
#define LINUX_EXDEV         18u
#define LINUX_ENOTDIR       20u
#define LINUX_EISDIR        21u
#define LINUX_EINVAL        22u
#define LINUX_EMFILE        24u
#define LINUX_ENOSPC        28u
#define LINUX_EROFS         30u
#define LINUX_ENAMETOOLONG  36u
#define LINUX_ENOTEMPTY     39u
#define LINUX_ENOTSUP       95u

#pragma pack(push, 1)

typedef struct virtio_9p_config {
    u16 tag_len;
    u8  tag[64];
} virtio_9p_config_t;

typedef struct p9_qid {
    u8  type;
    u32 version;
    u64 path;
} p9_qid_t;

typedef struct p9_attr {
    u32 mode;
    u64 size;
    u64 ino;
    u64 nlink;
    u64 atime_sec;
    u64 mtime_sec;
    u64 ctime_sec;
} p9_attr_t;

#pragma pack(pop)

VIO_STATIC_ASSERT(sizeof(p9_qid_t) == 13, p9_qid_sz);

#endif /* VIOFS9_VIRTIO_9P_H */
