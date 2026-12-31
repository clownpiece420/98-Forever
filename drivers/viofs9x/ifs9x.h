/*
 * ifs9x.h - Binary-verified Windows 98 SE IFSMgr Ring-0 FSD ABI
 *
 * Every struct offset, union alias, constant, and VxD service ordinal verified
 * against Windows 98 SE IFSMgr v0x22, WINUDF, and compiled VBoxSF.vxd (98 DDK).
 */
#ifndef VIOFS9_IFS9X_H
#define VIOFS9_IFS9X_H

#include "virtio_modern.h"
#include "vmm9x.h"

typedef signed short s16;

#define IFS_VERSION                 0x030Au
#define IFS_REVISION                0x10u
#define IFSMGR_VERSION_98           0x22u
#define VIOFS_NET_ID                0x00250000UL  /* WNNC_NET_RDR2SAMPLE */

#define NUM_VOLFUNC                 15u
#define NUM_HNDLMISC                8u

/* Resource types (FS_ConnectNetResource / FS_QueryResourceInfo ir_flags) */
#define RESTYPE_WILD                0x00u
#define RESTYPE_DISK                0x01u
#define RESTYPE_SPOOL               0x02u
#define RESTYPE_CHARDEV             0x03u
#define RESTYPE_IPC                 0x04u

/* Resource connect options (FS_ConnectNetResource ir_options) */
#define RESOPT_NO_CREATE            0x0010u
#define RESSTAT_OK                  0x0000u

/* Volume attributes (FS_QueryResourceInfo level 2 ir_options) */
#define FS_CASE_IS_PRESERVED        0x0002u
#define FS_UNICODE_STORED_ON_DISK   0x0004u
#define FS_VOL_SUPPORTS_LONG_NAMES  0x4000u

/* Path parsing flags in ir_attr / ir_attr2 */
#define FILE_FLAG_WILDCARDS         0x80000000UL
#define FILE_FLAG_HAS_STAR          0x40000000UL
#define FILE_FLAG_LONG_PATH         0x20000000UL
#define FILE_FLAG_KEEP_CASE         0x10000000UL
#define FILE_FLAG_HAS_DOT           0x08000000UL
#define FILE_FLAG_IS_LFN            0x04000000UL

/* DOS file attributes */
#define FA_READONLY                 0x01u
#define FA_HIDDEN                   0x02u
#define FA_SYSTEM                   0x04u
#define FA_LABEL                    0x08u
#define FA_DIRECTORY                0x10u
#define FA_ARCHIVE                  0x20u
#define FA_MUSTMATCH_MASK           0x3F00u

/* FS_Dir subfunctions (ir_flags) */
#define CREATE_DIR                  0u
#define DELETE_DIR                  1u
#define CHECK_DIR                   2u
#define QUERY83_DIR                 3u
#define QUERYLONG_DIR               4u

/* FS_FileAttributes subfunctions (ir_flags) */
#define GET_ATTRIBUTES              0u
#define SET_ATTRIBUTES              1u
#define GET_ATTRIB_COMP_FILESIZE    2u
#define SET_ATTRIB_MODIFY_DATETIME  3u
#define GET_ATTRIB_MODIFY_DATETIME  4u
#define SET_ATTRIB_LAST_ACCESS_DT   5u
#define GET_ATTRIB_LAST_ACCESS_DT   6u
#define SET_ATTRIB_CREATION_DT      7u
#define GET_ATTRIB_CREATION_DT      8u
#define GET_ATTRIB_FIRST_CLUST      9u

/* FS_OpenFile access / share / action flags */
#define ACCESS_MODE_MASK            0x0007u
#define ACCESS_READONLY             0x0000u
#define ACCESS_WRITEONLY            0x0001u
#define ACCESS_READWRITE            0x0002u
#define ACCESS_EXECUTE              0x0003u

#define ACTION_MASK                 0x00FFu
#define ACTION_EXISTS_OPEN          0x0001u
#define ACTION_TRUNCATE             0x0002u
#define ACTION_NEXISTS_CREATE       0x0010u

/* FS_OpenFile returned action in ir_options */
#define ACTION_OPENED               1u
#define ACTION_CREATED              2u
#define ACTION_REPLACED             3u

/* Read/Write paging flags in ir_options */
#define R0_SWAPPER_CALL             0x1000u
#define R0_MM_READ_WRITE            0x8000u

/* FS_FileSeek origins (ir_flags) */
#define IFS_FILE_BEGIN              0u
#define IFS_FILE_END                2u

/* FS_CloseFile flags */
#define CLOSE_HANDLE                0u
#define CLOSE_FOR_PROCESS           1u
#define CLOSE_FINAL                 2u

/* FS_FileDateTime subfunctions (ir_flags) */
#define GET_MODIFY_DATETIME         0u
#define SET_MODIFY_DATETIME         1u
#define GET_LAST_ACCESS_DATETIME    4u
#define SET_LAST_ACCESS_DATETIME    5u
#define GET_CREATION_DATETIME       6u
#define SET_CREATION_DATETIME       7u

/* FS_LockFile subfunctions */
#define LOCK_REGION                 0u
#define UNLOCK_REGION               1u

/* FS_EnumerateHandle subfunctions */
#define ENUMH_GETFILEINFO           0u
#define ENUMH_GETFILENAME           1u

/* FS_SearchFile subfunctions */
#define SEARCH_FIRST                0u
#define SEARCH_NEXT                 1u

/* IFSMgr_MetaMatch flags */
#define UFLG_META                   0x01
#define UFLG_NT                     0x02
#define UFLG_NT_DOS                 0x04
#define UFLG_DOS                    0x00

/* Character sets for UniToBCS / BCSToUni */
#define BCS_WANSI                   0u
#define BCS_OEM                     1u

/* Win32 / DOS error codes returned in ir_error */
#define IFS_NO_ERROR                0
#define IFS_ERR_INVALID_FUNCTION    1
#define IFS_ERR_FILE_NOT_FOUND      2
#define IFS_ERR_PATH_NOT_FOUND      3
#define IFS_ERR_TOO_MANY_OPEN_FILES 4
#define IFS_ERR_ACCESS_DENIED       5
#define IFS_ERR_INVALID_HANDLE      6
#define IFS_ERR_NOT_ENOUGH_MEMORY   8
#define IFS_ERR_NOT_SAME_DEVICE     17
#define IFS_ERR_NO_MORE_FILES       18
#define IFS_ERR_WRITE_PROTECT       19
#define IFS_ERR_NOT_READY           21
#define IFS_ERR_GEN_FAILURE         31
#define IFS_ERR_SHARING_VIOLATION   32
#define IFS_ERR_LOCK_VIOLATION      33
#define IFS_ERR_NOT_SUPPORTED       50
#define IFS_ERR_BAD_NETPATH         53
#define IFS_ERR_UNEXP_NET_ERR       59
#define IFS_ERR_BAD_NET_NAME        67
#define IFS_ERR_FILE_EXISTS         80
#define IFS_ERR_INVALID_PARAMETER   87
#define IFS_ERR_DISK_FULL           112
#define IFS_ERR_INVALID_NAME        123
#define IFS_ERR_NEGATIVE_SEEK       131
#define IFS_ERR_DIR_NOT_EMPTY       145
#define IFS_ERR_ALREADY_EXISTS      183

#define HEAPZEROINIT                0x00000001UL

#pragma pack(push, 1)

typedef struct ifs_dos_time {
    u16 dt_time;
    u16 dt_date;
} ifs_dos_time_t;

typedef struct ifs_filetime {
    u32 dwLowDateTime;
    u32 dwHighDateTime;
} ifs_filetime_t;

typedef struct ifs_pe {
    u16 pe_length;          /* byte length including this u16 (2 + 2*cwc) */
    u16 pe_unichars[1];     /* UTF-16LE characters (NOT NUL-terminated) */
} ifs_pe_t;

typedef struct ifs_ppath {
    u16 pp_totalLength;     /* total bytes including 4-byte header, excl trailing 0-word */
    u16 pp_prefixLength;    /* byte offset of last PathElement from start of pp */
    ifs_pe_t pp_elements[1];
} ifs_ppath_t;

struct ifs_ioreq;
typedef int (__cdecl *ifs_fn_t)(struct ifs_ioreq *pir);

typedef struct ifs_volfunc {
    u16 vfn_version;
    u8  vfn_revision;
    u8  vfn_size;
    ifs_fn_t vfn_func[NUM_VOLFUNC];
} ifs_volfunc_t;

typedef struct ifs_hndlmisc {
    u16 hm_version;
    u8  hm_revision;
    u8  hm_size;
    ifs_fn_t hm_func[NUM_HNDLMISC];
} ifs_hndlmisc_t;

typedef struct ifs_hfunc {
    ifs_fn_t hf_read;
    ifs_fn_t hf_write;
    const ifs_hndlmisc_t *hf_misc;
} ifs_hfunc_t;

/* Exact 116-byte IFSMgr ioreq structure */
typedef struct ifs_ioreq {
    u32  ir_length;         /* +0x00: ir_length / ir_attr / ir_pathSkip */
    u8   ir_flags;          /* +0x04: RESTYPE_* / subfunction / access+share */
    u8   ir_user;           /* +0x05 */
    u16  ir_sfn;            /* +0x06 */
    u32  ir_pid;            /* +0x08 */
    ifs_ppath_t *ir_ppath;  /* +0x0C */
    u32  ir_aux1;           /* +0x10: ir_vfunc / ir_hfunc / ir_ppath2 / ir_volh */
    u8  *ir_data;           /* +0x14 */
    u16  ir_options;        /* +0x18: ir_options / ir_sectors / RESOPT_* / ACTION_* */
    s16  ir_error;          /* +0x1A */
    void *ir_rh;            /* +0x1C */
    void *ir_fh;            /* +0x20 */
    u32  ir_pos;            /* +0x24: ir_pos / ir_size / ir_attr2 */
    u32  ir_aux2;           /* +0x28: ir_dostime / ir_numfree / ir_uFName / ir_locklen */
    u32  ir_aux3;           /* +0x2C: ir_upath / ir_firstclus */
    void *ir_pev;           /* +0x30 */
    u32  ir_fsd[16];        /* +0x34 */
} ifs_ioreq_t;

/* Win98 IFSMgr _WIN32_FIND_DATA (UTF-16LE names, 592 bytes) */
typedef struct ifs_find_data {
    u32 dwFileAttributes;           /* +0x00 */
    ifs_filetime_t ftCreationTime;  /* +0x04 */
    ifs_filetime_t ftLastAccessTime;/* +0x0C */
    ifs_filetime_t ftLastWriteTime; /* +0x14 */
    u32 nFileSizeHigh;              /* +0x1C */
    u32 nFileSizeLow;               /* +0x20 */
    u32 dwReserved0;                /* +0x24 */
    u32 dwReserved1;                /* +0x28 */
    u16 cFileName[260];             /* +0x2C */
    u16 cAlternateFileName[14];     /* +0x234 */
} ifs_find_data_t;

/* Win98 IFSMgr _BY_HANDLE_FILE_INFORMATION (52 bytes) */
typedef struct ifs_bhfi {
    u32 dwFileAttributes;           /* +0x00 */
    ifs_filetime_t ftCreationTime;  /* +0x04 */
    ifs_filetime_t ftLastAccessTime;/* +0x0C */
    ifs_filetime_t ftLastWriteTime; /* +0x14 */
    u32 dwVolumeSerialNumber;       /* +0x1C */
    u32 nFileSizeHigh;              /* +0x20 */
    u32 nFileSizeLow;               /* +0x24 */
    u32 nNumberOfLinks;             /* +0x28 */
    u32 nFileIndexHigh;             /* +0x2C */
    u32 nFileIndexLow;              /* +0x30 */
} ifs_bhfi_t;

/* DOS INT 21h 4Eh/4Fh DTA search entry (43 bytes) */
typedef struct ifs_srch_entry {
    u8  sk_drive;           /* +0x00 */
    char sk_pattern[11];    /* +0x01 */
    u8  sk_attr;            /* +0x0C */
    u8  sk_localFSD[4];     /* +0x0D */
    u8  sk_netFSD[2];       /* +0x11: [0]=slot, [1]=gen */
    u8  sk_ifs[2];          /* +0x13 */
    u8  se_attrib;          /* +0x15 */
    u16 se_time;            /* +0x16 */
    u16 se_date;            /* +0x18 */
    u32 se_size;            /* +0x1A */
    char se_name[13];       /* +0x1E */
} ifs_srch_entry_t;

#pragma pack(pop)

VIO_STATIC_ASSERT(sizeof(ifs_ioreq_t) == 116, ioreq_sz);
VIO_STATIC_ASSERT(sizeof(ifs_find_data_t) == 0x250, find_data_sz);
VIO_STATIC_ASSERT(sizeof(ifs_bhfi_t) == 0x34, bhfi_sz);
VIO_STATIC_ASSERT(sizeof(ifs_srch_entry_t) == 43, srch_entry_sz);

#define IFS_PE_CWC(pe)      (((pe)->pe_length - 2u) >> 1)
#define IFS_NEXT_PE(pe)     ((ifs_pe_t *)((u8 *)(pe) + (pe)->pe_length))
#define IFS_IS_ROOT(pp)     ((pp)->pp_totalLength <= 4u)
#define IFS_LAST_PE(pp)     ((ifs_pe_t *)((u8 *)(pp) + (pp)->pp_prefixLength))
#define IFS_PATH_SIZE(pp)   ((u32)(pp)->pp_totalLength + 2u)

/* VMM + IFSMgr thunks implemented in vxdentry.asm */
extern void *__cdecl vmm_HeapAllocate(u32 cb, u32 flags);
extern void  __cdecl vmm_HeapFree(void *pv, u32 flags);
extern u32   __cdecl vmm_LinPageLock(u32 linPage, u32 nPages, u32 flags);
extern u32   __cdecl vmm_LinPageUnLock(u32 linPage, u32 nPages, u32 flags);
extern void *__cdecl vmm_CreateMutex(u32 boost, u32 flags);
extern void  __cdecl vmm_EnterMutex(void *hMutex, u32 flags);
extern void  __cdecl vmm_LeaveMutex(void *hMutex);
extern u32   __cdecl ifs_GetVersion(void);
extern int   __cdecl ifs_RegisterNet(ifs_fn_t pfnConnect, u32 uIfsVersion, u32 uNetId);
extern u32   __cdecl ifs_Win32ToDosTime(u32 ft_lo, u32 ft_hi);
extern u64   __cdecl ifs_DosToWin32Time(u32 dostime);
extern u32   __cdecl ifs_MetaMatch(const u16 *pat, const u16 *name, int flags);
extern u32   __cdecl ifs_UniToBCS(u8 *dst, const u16 *src, u32 cbSrc, u32 cbDstMax, u32 charset);
extern u32   __cdecl ifs_BCSToUni(u16 *dst, const u8 *src, u32 cbSrc, u32 charset);
extern u32   __cdecl ifs_UniToUpper(u16 *dst, const u16 *src, u32 cbSrc);

/* C entry points called from vxdentry.asm */
extern u32 __cdecl viofs_control(u32 msg, u32 vm, u32 esi_arg, u32 edx_arg);

/* Win32 DeviceIoControl codes on \\.\VIOFS9 */
#define VIOFS_IOCTL_GET_STATUS  1UL

#endif /* VIOFS9_IFS9X_H */
