; vxdentry.asm - Windows 98 SE Native VirtIO-Sound VxD (VIOSND9)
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

EXTRN _viosnd_control:NEAR
EXTRN _viosnd_pm_api:NEAR
EXTRN _viosnd_on_ring0_timeout:NEAR

; ============================================================================
; VxD Device Descriptor Block (DDB) - exported as ordinal @1
; ============================================================================
_DATA SEGMENT
    ALIGN 4
PUBLIC VIOSND9_DDB
VIOSND9_DDB LABEL BYTE
    dd 0                            ; +0x00 DDB_Next
    dw 0400h                        ; +0x04 DDB_SDK_Version (Win95/98 4.00)
    dw 5356h                        ; +0x06 DDB_Req_Device_Number ('VS')
    db 04h                          ; +0x08 DDB_Dev_Major_Version
    db 00h                          ; +0x09 DDB_Dev_Minor_Version
    dw 0000h                        ; +0x0A DDB_Flags
    db 'VIOSND9', 0                 ; +0x0C DDB_Name (8 bytes)
    dd 29000000h                    ; +0x14 DDB_Init_Order (right after viogpu9)
    dd OFFSET _viosnd_control_proc  ; +0x18 DDB_Control_Proc
    dd 0                            ; +0x1C DDB_V86_API_Proc
    dd OFFSET _viosnd_pm_api_proc   ; +0x20 DDB_PM_API_Proc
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
_viosnd_control_proc PROC NEAR
    push ebx
    push esi
    push edi
    push ebp
    push eax

    push edx
    push esi
    push ebx
    push eax
    call _viosnd_control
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
_viosnd_control_proc ENDP

    ALIGN 16
_viosnd_pm_api_proc PROC NEAR
    push ebx
    push esi
    push edi
    push ebp

    push ebp
    push ebx
    call _viosnd_pm_api
    add  esp, 8

    pop  ebp
    pop  edi
    pop  esi
    pop  ebx
    ret
_viosnd_pm_api_proc ENDP

; VMM Service Tail-Jump Thunks (VxDJmp)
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
PUBLIC _vmm_GetSystemTime
_vmm_GetSystemTime PROC NEAR
    int  20h
    dd   0001003Fh
    ret
_vmm_GetSystemTime ENDP

    ALIGN 16
PUBLIC _vmm_GetLastUpdatedSystemTime
_vmm_GetLastUpdatedSystemTime PROC NEAR
    int  20h
    dd   000100CFh
    ret
_vmm_GetLastUpdatedSystemTime ENDP

    ALIGN 16
PUBLIC _vmm_GetVmmReenterCount
_vmm_GetVmmReenterCount PROC NEAR
    int  20h
    dd   00010006h
    mov  eax, ecx
    ret
_vmm_GetVmmReenterCount ENDP

    ALIGN 16
PUBLIC _vmm_GetDDB
_vmm_GetDDB PROC NEAR
    push edi
    mov  eax, dword ptr [esp+8]     ; Device_ID
    mov  edi, dword ptr [esp+12]    ; 8-byte DDB name ptr
    int  20h
    dd   00010146h                  ; VMM Get_DDB -> ECX = DDB ptr
    mov  eax, ecx
    pop  edi
    ret
_vmm_GetDDB ENDP

    ALIGN 16
PUBLIC _vmm_SetGlobalTimeOut
_vmm_SetGlobalTimeOut PROC NEAR
    push ebx
    push esi
    push edi
    mov  eax, dword ptr [esp+16]    ; ms
    mov  edx, dword ptr [esp+20]    ; refdata
    mov  esi, dword ptr [esp+24]    ; callback
    int  20h
    dd   0001003Ch                  ; Set_Global_Time_Out -> ESI = handle
    mov  eax, esi
    pop  edi
    pop  esi
    pop  ebx
    ret
_vmm_SetGlobalTimeOut ENDP

    ALIGN 16
PUBLIC _vmm_CancelTimeOut
_vmm_CancelTimeOut PROC NEAR
    push ebx
    push esi
    push edi
    mov  esi, dword ptr [esp+16]    ; handle
    int  20h
    dd   0001003Eh                  ; Cancel_Time_Out
    pop  edi
    pop  esi
    pop  ebx
    ret
_vmm_CancelTimeOut ENDP

; Ring-0 VMM Global Timeout callback wrapper -> calls cdecl _viosnd_on_ring0_timeout
    ALIGN 16
PUBLIC _viosnd_ring0_timer_cb
_viosnd_ring0_timer_cb PROC NEAR
    pushad
    call _viosnd_on_ring0_timeout
    popad
    ret
_viosnd_ring0_timer_cb ENDP

; u32 __cdecl vxdldr_LoadDevice(const char *filename)
; Calls VXDLDR_LoadDevice (0x00270001): EAX=1 (VXDLDR_INIT_DEVICE), EDX=filename
; Returns 0 on success (CF=0 or EAX=5 already loaded), non-zero error code otherwise.
    ALIGN 16
PUBLIC _vxdldr_LoadDevice
_vxdldr_LoadDevice PROC NEAR
    push ebx
    push esi
    push edi
    push ebp
    mov  eax, 1
    mov  edx, dword ptr [esp+20]
    int  20h
    dd   00270001h                  ; VXDLDR_LoadDevice
    jnc  short vld_ok
    cmp  eax, 5                     ; VXDLDR_ERR_DEVICE_ALREADY_LOADED
    je   short vld_ok
    jmp  short vld_done
vld_ok:
    xor  eax, eax
vld_done:
    pop  ebp
    pop  edi
    pop  esi
    pop  ebx
    ret
_vxdldr_LoadDevice ENDP

; Port I/O & Memory Barrier Helpers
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

_TEXT ENDS
END
