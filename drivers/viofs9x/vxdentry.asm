; vxdentry.asm - Windows 98 SE Native VirtIO-9P IFSMgr Network FSD VxD (VIOFS9)
; Assembled with Open Watcom wasm (-3r -mf flat 32-bit OMF).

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

EXTRN _viofs_control:NEAR

; ============================================================================
; VxD Device Descriptor Block (DDB) - exported as ordinal @1
; ============================================================================
_DATA SEGMENT
    ALIGN 4
PUBLIC VIOFS9_DDB
VIOFS9_DDB LABEL BYTE
    dd 0                            ; +0x00 DDB_Next
    dw 0400h                        ; +0x04 DDB_SDK_Version (Win95/98 4.00)
    dw 4656h                        ; +0x06 DDB_Req_Device_Number ('VF')
    db 04h                          ; +0x08 DDB_Dev_Major_Version
    db 00h                          ; +0x09 DDB_Dev_Minor_Version
    dw 0000h                        ; +0x0A DDB_Flags
    db 'VIOFS9  '                   ; +0x0C DDB_Name (8 bytes, space-padded)
    dd 0A0010200h                   ; +0x14 DDB_Init_Order (FSD_Init_Order, right after IFSMgr)
    dd OFFSET _viofs_control_proc   ; +0x18 DDB_Control_Proc
    dd 0                            ; +0x1C DDB_V86_API_Proc
    dd 0                            ; +0x20 DDB_PM_API_Proc
    dd 0                            ; +0x24 DDB_V86_API_CSIP
    dd 0                            ; +0x28 DDB_PM_API_CSIP
    dd 0                            ; +0x2C DDB_Reference_Data
    dd 0                            ; +0x30 DDB_Service_Table_Ptr
    dd 0                            ; +0x34 DDB_Service_Table_Size
    dd 0                            ; +0x38 DDB_Win32_Service_Table
    dd 50726576h                    ; +0x3C DDB_Prev ('Prev')
    dd 00000050h                    ; +0x40 DDB_Size (80 bytes)
    dd 52737631h                    ; +0x44 DDB_Reserved1 ('Rsv1')
    dd 52737632h                    ; +0x48 DDB_Reserved2 ('Rsv2')
    dd 52737633h                    ; +0x4C DDB_Reserved3 ('Rsv3')
_DATA ENDS

_TEXT SEGMENT
ASSUME CS:_TEXT, DS:FLAT, ES:FLAT, SS:FLAT

    ALIGN 16
_viofs_control_proc PROC NEAR
    push ebx
    push esi
    push edi
    push ebp
    push eax

    push edx
    push esi
    push ebx
    push eax
    call _viofs_control
    add  esp, 16

    pop  ecx
    cmp  ecx, 0023h                 ; W32_DEVICEIOCONTROL
    je   short ctrl_dioc_ret

    test eax, eax
    jnz  short ctrl_fail
    clc
    jmp  short ctrl_done

ctrl_dioc_ret:
    clc
    jmp  short ctrl_done

ctrl_fail:
    stc

ctrl_done:
    pop  ebp
    pop  edi
    pop  esi
    pop  ebx
    ret
_viofs_control_proc ENDP

; ============================================================================
; VMM Service Tail-Jump Thunks (VxDJmp: bit 15 = 0x8000)
; ============================================================================
    ALIGN 16
PUBLIC _vmm_HeapAllocate
_vmm_HeapAllocate PROC NEAR
    int  20h
    dd   0001804Fh
_vmm_HeapAllocate ENDP

    ALIGN 16
PUBLIC _vmm_HeapFree
_vmm_HeapFree PROC NEAR
    int  20h
    dd   00018051h
_vmm_HeapFree ENDP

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
PUBLIC _vmm_LinPageLock
_vmm_LinPageLock PROC NEAR
    int  20h
    dd   00018063h
_vmm_LinPageLock ENDP

    ALIGN 16
PUBLIC _vmm_LinPageUnLock
_vmm_LinPageUnLock PROC NEAR
    int  20h
    dd   00018064h
_vmm_LinPageUnLock ENDP

    ALIGN 16
PUBLIC _vmm_MapPhysToLinear
_vmm_MapPhysToLinear PROC NEAR
    int  20h
    dd   0001806Ch
_vmm_MapPhysToLinear ENDP

    ALIGN 16
PUBLIC _vmm_CreateMutex
_vmm_CreateMutex PROC NEAR
    int  20h
    dd   00018101h
_vmm_CreateMutex ENDP

    ALIGN 16
PUBLIC _vmm_EnterMutex
_vmm_EnterMutex PROC NEAR
    int  20h
    dd   0001812Eh
_vmm_EnterMutex ENDP

    ALIGN 16
PUBLIC _vmm_LeaveMutex
_vmm_LeaveMutex PROC NEAR
    int  20h
    dd   0001812Fh
_vmm_LeaveMutex ENDP

    ALIGN 16
PUBLIC _vmm_GetSystemTime
_vmm_GetSystemTime PROC NEAR
    int  20h
    dd   0001003Fh
    ret
_vmm_GetSystemTime ENDP

; ============================================================================
; IFSMgr Service Tail-Jump Thunks (Device 0x0040, bit 15 = 0x8000 = VxDJmp)
; ============================================================================
    ALIGN 16
PUBLIC _ifs_GetVersion
_ifs_GetVersion PROC NEAR
    int  20h
    dd   00408000h
_ifs_GetVersion ENDP

    ALIGN 16
PUBLIC _ifs_RegisterNet
_ifs_RegisterNet PROC NEAR
    int  20h
    dd   00408002h
_ifs_RegisterNet ENDP

    ALIGN 16
PUBLIC _ifs_DosToWin32Time
_ifs_DosToWin32Time PROC NEAR
    int  20h
    dd   00408039h
_ifs_DosToWin32Time ENDP

    ALIGN 16
PUBLIC _ifs_Win32ToDosTime
_ifs_Win32ToDosTime PROC NEAR
    int  20h
    dd   0040803Ah
_ifs_Win32ToDosTime ENDP

    ALIGN 16
PUBLIC _ifs_MetaMatch
_ifs_MetaMatch PROC NEAR
    int  20h
    dd   0040803Dh
_ifs_MetaMatch ENDP

    ALIGN 16
PUBLIC _ifs_UniToBCS
_ifs_UniToBCS PROC NEAR
    int  20h
    dd   00408040h
_ifs_UniToBCS ENDP

    ALIGN 16
PUBLIC _ifs_BCSToUni
_ifs_BCSToUni PROC NEAR
    int  20h
    dd   00408042h
_ifs_BCSToUni ENDP

    ALIGN 16
PUBLIC _ifs_UniToUpper
_ifs_UniToUpper PROC NEAR
    int  20h
    dd   00408043h
_ifs_UniToUpper ENDP

; ============================================================================
; Port I/O & Memory Barrier Helpers
; ============================================================================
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
    db   0F3h, 90h
    ret
_cpu_pause ENDP

    ALIGN 16
PUBLIC _cpu_mb
_cpu_mb PROC NEAR
    lock add dword ptr [esp], 0
    ret
_cpu_mb ENDP

; void __cdecl u64_mul_u32(u32 lo, u32 hi, u32 fac, u32 *out_lo, u32 *out_hi)
    ALIGN 16
PUBLIC _u64_mul_u32
_u64_mul_u32 PROC NEAR
    push ebx
    mov  ecx, dword ptr [esp+16]    ; fac
    mov  eax, dword ptr [esp+8]     ; lo
    mul  ecx
    mov  ebx, dword ptr [esp+20]    ; out_lo
    mov  dword ptr [ebx], eax
    mov  ebx, edx                   ; carry
    mov  eax, dword ptr [esp+12]    ; hi
    mul  ecx
    add  eax, ebx
    mov  ecx, dword ptr [esp+24]    ; out_hi
    mov  dword ptr [ecx], eax
    pop  ebx
    ret
_u64_mul_u32 ENDP

; void __cdecl u64_div_u32(u32 lo, u32 hi, u32 divisor, u32 *out_lo, u32 *out_hi)
    ALIGN 16
PUBLIC _u64_div_u32
_u64_div_u32 PROC NEAR
    push ebx
    mov  ecx, dword ptr [esp+16]    ; divisor
    xor  edx, edx
    mov  eax, dword ptr [esp+12]    ; hi
    div  ecx
    mov  ebx, dword ptr [esp+24]    ; out_hi
    mov  dword ptr [ebx], eax
    mov  eax, dword ptr [esp+8]     ; lo
    div  ecx
    mov  ebx, dword ptr [esp+20]    ; out_lo
    mov  dword ptr [ebx], eax
    pop  ebx
    ret
_u64_div_u32 ENDP

_TEXT ENDS
END
