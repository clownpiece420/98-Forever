/*
 * vmm9x.h - Windows 98 SE Ring-0 VMM / VxD Interfaces for Open Watcom (wcc386 -3s)
 */
#ifndef VIOGPU_VMM9X_H
#define VIOGPU_VMM9X_H

#include "virtio_modern.h"

/* Win98SE VMM Control Messages */
#define SYS_CRITICAL_INIT           0x0000u
#define DEVICE_INIT                 0x0001u
#define INIT_COMPLETE               0x0002u
#define SYS_VM_INIT                 0x0003u
#define SYS_VM_TERMINATE            0x0004u
#define SYSTEM_EXIT                 0x0005u
#define SYS_CRITICAL_EXIT           0x0006u
#define CREATE_VM                   0x0007u
#define DESTROY_VM                  0x000Cu
#define SYS_DYNAMIC_DEVICE_INIT     0x001Bu
#define SYS_DYNAMIC_DEVICE_EXIT     0x001Cu
#define W32_DEVICEIOCONTROL         0x0023u

/* W32_DEVICEIOCONTROL standard control codes */
#define DIOC_OPEN                   0x00000000UL
#define DIOC_CLOSEHANDLE            0xFFFFFFFFUL

/* Win32 error codes returned from W32_DEVICEIOCONTROL */
#define WIN32_NO_ERROR              0UL
#define WIN32_ERROR_INVALID_FUNC    1UL
#define WIN32_ERROR_OUTOFMEMORY     14UL
#define WIN32_ERROR_GEN_FAILURE     31UL
#define WIN32_ERROR_NOT_SUPPORTED   50UL
#define WIN32_ERROR_INVALID_PARAM   87UL
#define WIN32_ERROR_INSUFFICIENT_BUF 122UL

/* _PageAllocate constants */
#define PG_VM                       0UL
#define PG_SYS                      1UL
#define PAGEZEROINIT                0x00000001UL
#define PAGEUSEALIGN                0x00000002UL
#define PAGECONTIG                  0x00000004UL
#define PAGEFIXED                   0x00000008UL
#define PAGELOCKED                  0x00000080UL

/* _PageReserve / _PageCommit constants */
#define PR_PRIVATE                  0x80000400UL
#define PR_SHARED                   0x80060000UL
#define PR_SYSTEM                   0x80080000UL
#define PR_FIXED                    0x00000008UL

#define PD_ZEROINIT                 0x00000001UL
#define PD_NOINIT                   0x00000002UL
#define PD_FIXEDZERO                0x00000003UL
#define PD_FIXED                    0x00000004UL

#define PC_FIXED                    0x00000008UL
#define PC_LOCKED                   0x00000080UL
#define PC_WRITEABLE                0x00020000UL
#define PC_USER                     0x00040000UL
#define PC_INCR                     0x40000000UL

#pragma pack(push, 1)

/* DIOCParams passed in ESI on W32_DEVICEIOCONTROL */
typedef struct dioc_params {
    u32 Internal1;
    u32 VMHandle;
    u32 Internal2;
    u32 dwIoControlCode;
    u32 lpvInBuffer;
    u32 cbInBuffer;
    u32 lpvOutBuffer;
    u32 cbOutBuffer;
    u32 lpcbBytesReturned;
    u32 lpoOverlapped;
    u32 hDevice;
    u32 tagProcess;
} dioc_params_t;

/* Win9x Client_Reg_Struc (passed in EBP to PM_API_Proc) */
typedef struct client_reg_struc {
    u32 Client_EDI;
    u32 Client_ESI;
    u32 Client_EBP;
    u32 Client_res0;
    u32 Client_EBX;
    u32 Client_EDX;
    u32 Client_ECX;
    u32 Client_EAX;
    u32 Client_Error;
    u32 Client_EIP;
    u16 Client_CS;
    u16 Client_res1;
    u32 Client_EFlags;
    u32 Client_ESP;
    u16 Client_SS;
    u16 Client_res2;
    u16 Client_ES;
    u16 Client_res3;
    u16 Client_DS;
    u16 Client_res4;
    u16 Client_FS;
    u16 Client_res5;
    u16 Client_GS;
    u16 Client_res6;
} client_reg_struc_t;

/* Win9x VPICD_IRQ_Descriptor (for VPICD_Virtualize_IRQ 0x00030001) */
#define VPICD_OPT_READ_HW_IRR       0x0001u
#define VPICD_OPT_CAN_SHARE         0x0002u

typedef struct vpicd_irq_desc {
    u16 IRQ_Number;
    u16 Options;
    u32 Hw_Int_Proc;
    u32 Virt_Int_Proc;
    u32 EOI_Proc;
    u32 Mask_Change_Proc;
    u32 IRET_Proc;
    u32 IRET_Time_Out;
    u32 Hw_Int_Ref;
} vpicd_irq_desc_t;

#pragma pack(pop)

/* VMM & Port I/O thunks implemented in vxdentry.asm (cdecl / -3s) */
extern u32  __cdecl vmm_PageAllocate(u32 nPages, u32 pType, u32 VM, u32 AlignMask,
                                     u32 minPhys, u32 maxPhys, u32 *PhysAddr, u32 flags);
extern u32  __cdecl vmm_PageFree(u32 hMem, u32 flags);
extern u32  __cdecl vmm_CopyPageTable(u32 LinPgNum, u32 nPages, u32 *pPageBuf, u32 flags);
extern u32  __cdecl vmm_MapPhysToLinear(u32 PhysAddr, u32 nBytes, u32 flags);
extern u32  __cdecl vmm_PageReserve(u32 page, u32 nPages, u32 flags);
extern u32  __cdecl vmm_PageCommit(u32 LinPgNum, u32 nPages, u32 hpd, u32 pagerdata, u32 flags);
extern u32  __cdecl vmm_PageDecommit(u32 LinPgNum, u32 nPages, u32 flags);
extern u32  __cdecl vmm_PageCommitPhys(u32 LinPgNum, u32 nPages, u32 PhysPgNum, u32 flags);
extern u32  __cdecl vmm_GetSystemTime(void);
extern u32  __cdecl vmm_GetLastUpdatedSystemTime(void);
extern void __cdecl vmm_UpdateSystemClock(u32 delta_ms);
extern u32  __cdecl vmm_GetVmmReenterCount(void);
extern u32  __cdecl vmm_GetDDB(u32 dev_id, const char *name8);
extern u32  __cdecl vmm_HookDeviceService(u32 svc_id, u32 hook_proc);
extern u32  __cdecl vmm_SetGlobalTimeOut(u32 ms, u32 refdata, u32 callback);
extern void __cdecl vmm_CancelTimeOut(u32 handle);
extern void __cdecl viogpu_flush_timer_cb(void);
extern u32  __cdecl vpicd_VirtualizeIRQ(vpicd_irq_desc_t *desc);
extern void __cdecl vpicd_PhysEOI(u32 irq_handle);
extern void __cdecl vpicd_PhysicallyMask(u32 irq_handle);
extern void __cdecl vpicd_PhysicallyUnmask(u32 irq_handle);
extern void __cdecl vpicd_ForceDefaultBehavior(u32 irq_handle);
extern void __cdecl viogpu_hw_irq_cb(void);
extern u32  __cdecl vdd_RegisterMiniVdd(void);
extern u32  __cdecl cpu_has_rdtsc(void);
extern void __cdecl viotime_seed_baseline(void);
extern void __cdecl viotime_vtd_hook(void);
extern void __cdecl viotime_usc_hook(void);
extern void __cdecl viotime_vmm_usc_hook(void);

extern void __cdecl io_outb(u16 port, u8 val);
extern u8   __cdecl io_inb(u16 port);
extern void __cdecl io_outw(u16 port, u16 val);
extern u16  __cdecl io_inw(u16 port);
extern void __cdecl io_outl(u16 port, u32 val);
extern u32  __cdecl io_inl(u16 port);
extern void __cdecl cpu_pause(void);
extern void __cdecl cpu_mb(void);

/* C entry points called from vxdentry.asm */
extern u32  __cdecl viogpu_control(u32 msg, u32 vm, u32 esi_arg, u32 edx_arg);
extern void __cdecl viogpu_pm_api(u32 vm, client_reg_struc_t *crs);
extern void __cdecl viogpu_on_flush_timeout(void);
extern int  __cdecl viogpu_on_hw_irq(u32 irq_handle);

#endif /* VIOGPU_VMM9X_H */
