; vxdentry.asm - Windows 98 SE VxD DDB, Control Proc, PM API & VMM Service Thunks
; Assembled with Open Watcom wasm (-3s flat 32-bit OMF).
;
; Matches verified Win98SE LE VxD structure (sizeof(DDB) == 0x50, ordinal @1 export).

.386p

_TEXT SEGMENT PARA PUBLIC USE32 'CODE'
_TEXT ENDS

_DATA SEGMENT DWORD PUBLIC USE32 'DATA'
_DATA ENDS

CONST SEGMENT DWORD PUBLIC USE32 'DATA'
CONST ENDS

_BSS  SEGMENT DWORD PUBLIC USE32 'BSS'
_BSS  ENDS

DGROUP GROUP _DATA, CONST, _BSS

EXTRN _viogpu_control:NEAR
EXTRN _viogpu_pm_api:NEAR
EXTRN _viogpu_on_flush_timeout:NEAR
EXTRN _viogpu_on_hw_irq:NEAR

; ============================================================================
; VxD Device Descriptor Block (DDB) - exported as ordinal @1 in LE Entry Table
; ============================================================================
_DATA SEGMENT
    ALIGN 4
PUBLIC VIOGPU9_DDB
VIOGPU9_DDB LABEL BYTE
    dd 0                    ; +0x00 DDB_Next
    dw 0400h                ; +0x04 DDB_SDK_Version (Win95/98 4.00)
    dw 4756h                ; +0x06 DDB_Req_Device_Number ('VG' = VIOGPU9_DEV_ID)
    db 04h                  ; +0x08 DDB_Dev_Major_Version
    db 00h                  ; +0x09 DDB_Dev_Minor_Version
    dw 0000h                ; +0x0A DDB_Flags
    db 'VIOGPU9', 0         ; +0x0C DDB_Name (8 bytes, NUL-padded like QEMUVXD)
    dd 28000000h            ; +0x14 DDB_Init_Order (after VDD_Init_Order 0x20000000)
    dd OFFSET _viogpu_control_proc  ; +0x18 DDB_Control_Proc
    dd 0                    ; +0x1C DDB_V86_API_Proc
    dd OFFSET _viogpu_pm_api_proc   ; +0x20 DDB_PM_API_Proc
    dd 0                    ; +0x24 DDB_V86_API_CSIP
    dd 0                    ; +0x28 DDB_PM_API_CSIP
    dd 0                    ; +0x2C DDB_Reference_Data
    dd 0                    ; +0x30 DDB_Service_Table_Ptr
    dd 0                    ; +0x34 DDB_Service_Table_Size
    dd 0                    ; +0x38 DDB_Win32_Service_Table
    dd 50726576h            ; +0x3C DDB_Prev ('Prev' -> 76 65 72 50)
    dd 00000050h            ; +0x40 DDB_Size (80 bytes)
    dd 52737631h            ; +0x44 DDB_Reserved1 ('Rsv1')
    dd 52737632h            ; +0x48 DDB_Reserved2 ('Rsv2')
    dd 52737633h            ; +0x4C DDB_Reserved3 ('Rsv3')
_DATA ENDS

; ============================================================================
; Control Proc, PM API Proc, VMM Service Thunks & Port I/O Helpers
; ============================================================================
_TEXT SEGMENT
ASSUME CS:_TEXT, DS:FLAT, ES:FLAT, SS:FLAT

; ----------------------------------------------------------------------------
; _viogpu_control_proc:
;   In:  EAX = Control message, EBX = VM handle, ESI/EDX = message args
;   Out: CF=0 on success, CF=1 on error. For W32_DEVICEIOCONTROL (0x23),
;        EAX = Win32 error code (0 = NO_ERROR), CF = 0.
;   Preserves EBX, ESI, EDI, EBP.
; ----------------------------------------------------------------------------
    ALIGN 16
_viogpu_control_proc PROC NEAR
    push ebx
    push esi
    push edi
    push ebp
    push eax                ; save original msg id on stack

    push edx                ; arg4: edx_arg
    push esi                ; arg3: esi_arg
    push ebx                ; arg2: vm
    push eax                ; arg1: msg
    call _viogpu_control
    add  esp, 16

    pop  ecx                ; original msg id
    cmp  ecx, 0023h         ; W32_DEVICEIOCONTROL?
    je   short ctrl_dioc_ret

    test eax, eax
    jnz  short ctrl_fail
    clc
    jmp  short ctrl_done

ctrl_dioc_ret:
    clc                     ; EAX holds Win32 status (0 = NO_ERROR)
    jmp  short ctrl_done

ctrl_fail:
    stc

ctrl_done:
    pop  ebp
    pop  edi
    pop  esi
    pop  ebx
    ret
_viogpu_control_proc ENDP

; ----------------------------------------------------------------------------
; _viogpu_pm_api_proc:
;   In:  EBX = VM handle, EBP = Client_Reg_Struc pointer
;   Preserves EBX, ESI, EDI, EBP.
; ----------------------------------------------------------------------------
    ALIGN 16
_viogpu_pm_api_proc PROC NEAR
    push ebx
    push esi
    push edi
    push ebp

    push ebp                ; arg2: Client_Reg_Struc *crs
    push ebx                ; arg1: vm
    call _viogpu_pm_api
    add  esp, 8

    pop  ebp
    pop  edi
    pop  esi
    pop  ebx
    ret
_viogpu_pm_api_proc ENDP

; ----------------------------------------------------------------------------
; VMM C-Service Tail-Jump Thunks (VxDJmp: bit 15 = 1 => 0x00018xxx)
; Stack already has [ret_eip][args...] from cdecl caller!
; ----------------------------------------------------------------------------
    ALIGN 16
PUBLIC _vmm_PageAllocate
_vmm_PageAllocate PROC NEAR
    int  20h
    dd   00018053h
_vmm_PageAllocate ENDP

    ALIGN 16
PUBLIC _vmm_PageFree
_vmm_PageFree PROC NEAR
    int  20h
    dd   00018055h
_vmm_PageFree ENDP

    ALIGN 16
PUBLIC _vmm_CopyPageTable
_vmm_CopyPageTable PROC NEAR
    int  20h
    dd   00018061h
_vmm_CopyPageTable ENDP

    ALIGN 16
PUBLIC _vmm_MapPhysToLinear
_vmm_MapPhysToLinear PROC NEAR
    int  20h
    dd   0001806Ch
_vmm_MapPhysToLinear ENDP

    ALIGN 16
PUBLIC _vmm_PageReserve
_vmm_PageReserve PROC NEAR
    int  20h
    dd   0001811Dh
_vmm_PageReserve ENDP

    ALIGN 16
PUBLIC _vmm_PageCommit
_vmm_PageCommit PROC NEAR
    int  20h
    dd   0001811Eh
_vmm_PageCommit ENDP

    ALIGN 16
PUBLIC _vmm_PageDecommit
_vmm_PageDecommit PROC NEAR
    int  20h
    dd   0001811Fh
_vmm_PageDecommit ENDP

    ALIGN 16
PUBLIC _vmm_PageCommitPhys
_vmm_PageCommitPhys PROC NEAR
    int  20h
    dd   00018128h
_vmm_PageCommitPhys ENDP

; Register-based VMM service: Get_System_Time (0x0001003F) -> returns ms in EAX
    ALIGN 16
PUBLIC _vmm_GetSystemTime
_vmm_GetSystemTime PROC NEAR
    int  20h
    dd   0001003Fh
    ret
_vmm_GetSystemTime ENDP

; Register-based ASYNC VMM service: Get_VMM_Reenter_Count (0x00010006) -> EAX = count
    ALIGN 16
PUBLIC _vmm_GetVmmReenterCount
_vmm_GetVmmReenterCount PROC NEAR
    int  20h
    dd   00010006h
    ret
_vmm_GetVmmReenterCount ENDP

; Register-based VMM service: Set_Global_Time_Out (0x0001003C)
; cdecl: u32 vmm_SetGlobalTimeOut(u32 ms, u32 refdata, u32 callback) -> EAX = handle
    ALIGN 16
PUBLIC _vmm_SetGlobalTimeOut
_vmm_SetGlobalTimeOut PROC NEAR
    push ebx
    push esi
    push edi
    mov  eax, dword ptr [esp+16]    ; arg1: ms
    mov  edx, dword ptr [esp+20]    ; arg2: refdata
    mov  esi, dword ptr [esp+24]    ; arg3: callback
    int  20h
    dd   0001003Ch                  ; Set_Global_Time_Out -> ESI = handle
    mov  eax, esi
    pop  edi
    pop  esi
    pop  ebx
    ret
_vmm_SetGlobalTimeOut ENDP

; Register-based VMM service: Cancel_Time_Out (0x0001003E)
; cdecl: void vmm_CancelTimeOut(u32 handle)
    ALIGN 16
PUBLIC _vmm_CancelTimeOut
_vmm_CancelTimeOut PROC NEAR
    push ebx
    push esi
    push edi
    mov  esi, dword ptr [esp+16]    ; arg1: handle
    int  20h
    dd   0001003Eh                  ; Cancel_Time_Out
    pop  edi
    pop  esi
    pop  ebx
    ret
_vmm_CancelTimeOut ENDP

; VMM Global Timeout Callback wrapper -> calls cdecl _viogpu_on_flush_timeout
    ALIGN 16
PUBLIC _viogpu_flush_timer_cb
_viogpu_flush_timer_cb PROC NEAR
    push ebx
    push esi
    push edi
    push ebp
    call _viogpu_on_flush_timeout
    pop  ebp
    pop  edi
    pop  esi
    pop  ebx
    ret
_viogpu_flush_timer_cb ENDP

; ----------------------------------------------------------------------------
; VPICD Shared Hardware IRQ Virtualization Thunks (Device 0x0003)
; ----------------------------------------------------------------------------
; u32 __cdecl vpicd_VirtualizeIRQ(vpicd_irq_desc_t *desc) -> EAX = handle (0 on error)
    ALIGN 16
PUBLIC _vpicd_VirtualizeIRQ
_vpicd_VirtualizeIRQ PROC NEAR
    push ebx
    push esi
    push edi
    mov  edi, dword ptr [esp+16]    ; arg1: VPICD_IRQ_Descriptor *desc
    int  20h
    dd   00030001h                  ; VPICD_Virtualize_IRQ
    jnc  short vpicd_virt_ok
    xor  eax, eax
vpicd_virt_ok:
    pop  edi
    pop  esi
    pop  ebx
    ret
_vpicd_VirtualizeIRQ ENDP

; void __cdecl vpicd_PhysEOI(u32 irq_handle)
    ALIGN 16
PUBLIC _vpicd_PhysEOI
_vpicd_PhysEOI PROC NEAR
    mov  eax, dword ptr [esp+4]
    int  20h
    dd   00030004h                  ; VPICD_Phys_EOI
    ret
_vpicd_PhysEOI ENDP

; void __cdecl vpicd_PhysicallyMask(u32 irq_handle)
    ALIGN 16
PUBLIC _vpicd_PhysicallyMask
_vpicd_PhysicallyMask PROC NEAR
    mov  eax, dword ptr [esp+4]
    int  20h
    dd   00030008h                  ; VPICD_Physically_Mask
    ret
_vpicd_PhysicallyMask ENDP

; void __cdecl vpicd_PhysicallyUnmask(u32 irq_handle)
    ALIGN 16
PUBLIC _vpicd_PhysicallyUnmask
_vpicd_PhysicallyUnmask PROC NEAR
    mov  eax, dword ptr [esp+4]
    int  20h
    dd   00030009h                  ; VPICD_Physically_Unmask
    ret
_vpicd_PhysicallyUnmask ENDP

; void __cdecl vpicd_ForceDefaultBehavior(u32 irq_handle)
    ALIGN 16
PUBLIC _vpicd_ForceDefaultBehavior
_vpicd_ForceDefaultBehavior PROC NEAR
    mov  eax, dword ptr [esp+4]
    int  20h
    dd   00030011h                  ; VPICD_Force_Default_Behavior
    ret
_vpicd_ForceDefaultBehavior ENDP

; VPICD VID_Hw_Int_Proc callback -> calls cdecl int _viogpu_on_hw_irq(u32 irq_handle)
; Preserves all GPRs; returns CLC if serviced (eax != 0), STC if not ours (chain!)
    ALIGN 16
PUBLIC _viogpu_hw_irq_cb
_viogpu_hw_irq_cb PROC NEAR
    push eax
    push ebx
    push ecx
    push edx
    push esi
    push edi
    push ebp
    push eax                        ; arg1: irq_handle
    call _viogpu_on_hw_irq
    add  esp, 4
    test eax, eax
    pop  ebp
    pop  edi
    pop  esi
    pop  edx
    pop  ecx
    pop  ebx
    pop  eax
    jz   short hw_irq_not_ours
    clc
    ret
hw_irq_not_ours:
    stc
    ret
_viogpu_hw_irq_cb ENDP

; Mini-VDD no-op callback (returns CLC / EAX=0 for VDD bank/register hooks)
    ALIGN 16
_vdd_noop_cb PROC NEAR
    xor  eax, eax
    clc
    ret
_vdd_noop_cb ENDP

; Register minimal Mini-VDD dispatch hooks with VDD.VXD (0x000A000E)
; Safe to call even if VDD is not installed (returns 0 if ECX < 5).
    ALIGN 16
PUBLIC _vdd_RegisterMiniVdd
_vdd_RegisterMiniVdd PROC NEAR
    push ebx
    push esi
    push edi
    xor  edi, edi
    xor  ecx, ecx
    int  20h
    dd   000A000Eh          ; VDD_Get_Mini_Dispatch_Table -> EDI=table, ECX=count
    test edi, edi
    jz   short vdd_reg_fail
    cmp  ecx, 5
    jb   short vdd_reg_fail
    ; Install safe CLC no-op hooks for slots 0..4 (RegisterDisplayDriver, Bank, PreHiresToVGA)
    mov  dword ptr [edi+00h], OFFSET _vdd_noop_cb
    mov  dword ptr [edi+04h], OFFSET _vdd_noop_cb
    mov  dword ptr [edi+08h], OFFSET _vdd_noop_cb
    mov  dword ptr [edi+0Ch], OFFSET _vdd_noop_cb
    mov  dword ptr [edi+10h], OFFSET _vdd_noop_cb
    mov  eax, ecx
    pop  edi
    pop  esi
    pop  ebx
    ret
vdd_reg_fail:
    xor  eax, eax
    pop  edi
    pop  esi
    pop  ebx
    ret
_vdd_RegisterMiniVdd ENDP

; ----------------------------------------------------------------------------
; Port I/O & Memory Barrier Helpers (cdecl)
; ----------------------------------------------------------------------------
    ALIGN 16
PUBLIC _io_outb
_io_outb PROC NEAR
    mov  dx, word ptr [esp+4]
    mov  al, byte ptr [esp+8]
    out  dx, al
    ret
_io_outb ENDP

    ALIGN 16
PUBLIC _io_inb
_io_inb PROC NEAR
    mov  dx, word ptr [esp+4]
    xor  eax, eax
    in   al, dx
    ret
_io_inb ENDP

    ALIGN 16
PUBLIC _io_outw
_io_outw PROC NEAR
    mov  dx, word ptr [esp+4]
    mov  ax, word ptr [esp+8]
    out  dx, ax
    ret
_io_outw ENDP

    ALIGN 16
PUBLIC _io_inw
_io_inw PROC NEAR
    mov  dx, word ptr [esp+4]
    xor  eax, eax
    in   ax, dx
    ret
_io_inw ENDP

    ALIGN 16
PUBLIC _io_outl
_io_outl PROC NEAR
    mov  dx, word ptr [esp+4]
    mov  eax, dword ptr [esp+8]
    out  dx, eax
    ret
_io_outl ENDP

    ALIGN 16
PUBLIC _io_inl
_io_inl PROC NEAR
    mov  dx, word ptr [esp+4]
    in   eax, dx
    ret
_io_inl ENDP

    ALIGN 16
PUBLIC _cpu_pause
_cpu_pause PROC NEAR
    db   0F3h, 90h          ; PAUSE
    ret
_cpu_pause ENDP

    ALIGN 16
PUBLIC _vmm_GetDDB
_vmm_GetDDB PROC NEAR
    push edi
    mov  eax, dword ptr [esp+8]     ; Device_ID (0 = lookup by 8-byte name)
    mov  edi, dword ptr [esp+12]    ; pointer to 8-byte DDB name
    int  20h
    dd   00010146h                  ; VMM Get_DDB -> ECX = DDB ptr (0 if not found)
    mov  eax, ecx
    pop  edi
    ret
_vmm_GetDDB ENDP

    ALIGN 16
PUBLIC _cpu_mb
_cpu_mb PROC NEAR
    lock add dword ptr [esp], 0
    ret
_cpu_mb ENDP

_TEXT ENDS
END
