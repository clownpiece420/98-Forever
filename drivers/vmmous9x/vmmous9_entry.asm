; vmmous9_entry.asm - Windows 98 SE Native VMOUSE + QEMU vmmouse Absolute + DirectInput VxD
;
; Keeps Windows 98 SE's 100% native mouse.drv + VMOUSE.VXD + MSMOUSE.VXD + DINPUT.VXD
; Ring-0 DirectInput stack intact while draining QEMU vmmouse 4-word packets on PS/2 IRQ 12:
;   - Wakes vmmous9d.exe instantaneously via _VWIN32_SetWin32Event (zero polling)
;   - Exposes W32_DEVICEIOCONTROL (\\.\VMMOUS9.VXD) for draining events & posting
;     compensated relative moves + buttons + IntelliMouse wheel to VMD_Post_Pointer_Message
;   - Falls back cleanly to Ring-0 relative mode whenever vmmous9d.exe is not connected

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

EXTRN _vmmous_control:NEAR
EXTRN _vmmous_on_pm_api:NEAR
EXTRN _vmmous_handle_irq:NEAR
EXTRN _g_prev_post:DWORD
EXTRN _g_prev_pm_api:DWORD
EXTRN _g_vmmouse_enabled:DWORD
EXTRN _g_in_hook:DWORD

; ============================================================================
; VxD Device Descriptor Block (DDB) - exported as ordinal @1
; ============================================================================
_DATA SEGMENT
    ALIGN 4
PUBLIC VMMOUS9_DDB
VMMOUS9_DDB LABEL BYTE
    dd 0                    ; +0x00 DDB_Next
    dw 0400h                ; +0x04 DDB_SDK_Version (Win95/98 4.00)
    dw 0000h                ; +0x06 DDB_Req_Device_Number (Undefined_Device_ID)
    db 01h                  ; +0x08 DDB_Dev_Major_Version
    db 00h                  ; +0x09 DDB_Dev_Minor_Version
    dw 0000h                ; +0x0A DDB_Flags
    db 'VMMOUS9', 0         ; +0x0C DDB_Name (8 bytes)
    dd 80000000h            ; +0x14 DDB_Init_Order (after VMOUSE 0x34000000!)
    dd OFFSET _vmmous_control_proc  ; +0x18 DDB_Control_Proc
    dd 0                    ; +0x1C DDB_V86_API_Proc
    dd 0                    ; +0x20 DDB_PM_API_Proc
    dd 0                    ; +0x24 DDB_V86_API_CSIP
    dd 0                    ; +0x28 DDB_PM_API_CSIP
    dd 0                    ; +0x2C DDB_Reference_Data
    dd 0                    ; +0x30 DDB_Service_Table_Ptr
    dd 0                    ; +0x34 DDB_Service_Table_Size
    dd 0                    ; +0x38 DDB_Win32_Service_Table
    dd 50726576h            ; +0x3C DDB_Prev ('Prev')
    dd 00000050h            ; +0x40 DDB_Size (80 bytes)
    dd 52737631h            ; +0x44 DDB_Reserved1
    dd 52737632h            ; +0x48 DDB_Reserved2
    dd 52737633h            ; +0x4C DDB_Reserved3
_DATA ENDS

_TEXT SEGMENT
ASSUME CS:_TEXT, DS:FLAT, ES:FLAT, SS:FLAT

; ----------------------------------------------------------------------------
; _vmmous_control_proc: VxD System Control Dispatcher
;   For W32_DEVICEIOCONTROL (0x23): returns Win32 status in EAX with CF=0!
; ----------------------------------------------------------------------------
    ALIGN 16
_vmmous_control_proc PROC NEAR
    push ebx
    push esi
    push edi
    push ebp
    push eax                ; save original msg id

    push edx                ; arg4: edx_arg
    push esi                ; arg3: esi_arg (DIOCParams* for W32_DEVICEIOCONTROL)
    push ebx                ; arg2: vm
    push eax                ; arg1: msg
    call _vmmous_control
    add  esp, 16

    pop  ecx                ; original msg id
    cmp  ecx, 0023h         ; W32_DEVICEIOCONTROL?
    je   short ctrl_dioc_ret

    test eax, eax
    jnz  short ctrl_fail
    clc
    jmp  short ctrl_ret

ctrl_dioc_ret:
    clc                     ; EAX = Win32 status (0 = NO_ERROR)
    jmp  short ctrl_ret

ctrl_fail:
    stc

ctrl_ret:
    pop  ebp
    pop  edi
    pop  esi
    pop  ebx
    ret
_vmmous_control_proc ENDP

; ----------------------------------------------------------------------------
; _vmmous_pm_api_hook: Hooks VMOUSE (0x000C) PM API to enable/disable vmmouse
;   Entry: EBX = VM handle, EBP -> Client_Reg_Struc
; ----------------------------------------------------------------------------
    ALIGN 16
PUBLIC _vmmous_pm_api_hook
_vmmous_pm_api_hook PROC NEAR
    pushad
    pushfd
    push ebp                ; Client_Reg_Struc*
    push ebx                ; VM handle
    call _vmmous_on_pm_api
    add  esp, 8
    popfd
    popad
    jmp  dword ptr [_g_prev_pm_api]
_vmmous_pm_api_hook ENDP

; ----------------------------------------------------------------------------
; _vmmous_post_hook: Hook_Proc for VMD_Post_Pointer_Message (0x000C0003)
;   Exact Win9x VMM BeginProc Name, Hook_Proc PrevVar 8-byte preamble BEFORE Name:
;     [Name - 8]: EB 06           jmp short Name
;     [Name - 6]: FF 25 <addr>    jmp dword ptr [_g_prev_post]
;   Entry: AL=buttons, ESI=dx, EDI=dy, EBX=0, ECX=wheel, EDX=pMI
; ----------------------------------------------------------------------------
    ALIGN 16
_vmmous_post_preamble:
    db 0EBh, 06h
    db 0FFh, 25h
    dd OFFSET _g_prev_post
PUBLIC _vmmous_post_hook
_vmmous_post_hook PROC NEAR
    pushfd
    cmp  dword ptr [_g_vmmouse_enabled], 0
    je   short post_passthrough
    cmp  dword ptr [_g_in_hook], 0
    jne  short post_passthrough

    cld
    pushad
    push edx                ; arg1: Mouse_Instance (pMI)
    call _vmmous_handle_irq
    add  esp, 4
    popad
    popfd
    ret

post_passthrough:
    popfd
    jmp  dword ptr [_g_prev_post]
_vmmous_post_hook ENDP

; ----------------------------------------------------------------------------
; void __cdecl vmmous_call_prev_post(int dx, int dy, u32 btn, int wheel, u32 pmi)
;   Calls original VMOUSE VMD_Post_Pointer_Message with interrupts disabled!
; ----------------------------------------------------------------------------
    ALIGN 16
PUBLIC _vmmous_call_prev_post
_vmmous_call_prev_post PROC NEAR
    push ebx
    push esi
    push edi
    push ebp
    mov  esi, [esp + 20]    ; dx
    mov  edi, [esp + 24]    ; dy
    mov  eax, [esp + 28]    ; Win98 VMOUSE AL bits (0x20=L, 0x10=R, 0x04=M, 0x01=wheel)
    mov  ecx, [esp + 32]    ; wheel delta (+1=up, -1=down)
    mov  edx, [esp + 36]    ; Mouse_Instance (pMI)
    xor  ebx, ebx
    pushfd
    cli
    mov  dword ptr [_g_in_hook], 1
    call dword ptr [_g_prev_post]
    cli
    mov  dword ptr [_g_in_hook], 0
    popfd
    pop  ebp
    pop  edi
    pop  esi
    pop  ebx
    ret
_vmmous_call_prev_post ENDP

; ----------------------------------------------------------------------------
; VMM / VMD / VWIN32 & VMware Backdoor Helpers (cdecl)
; ----------------------------------------------------------------------------
    ALIGN 16
PUBLIC _vmm_get_sys_vm
_vmm_get_sys_vm PROC NEAR
    push ebx
    int  20h
    dd   00010003h          ; VMM_Get_Sys_VM_Handle -> EBX
    mov  eax, ebx
    pop  ebx
    ret
_vmm_get_sys_vm ENDP

    ALIGN 16
PUBLIC _vmd_get_mouse_owner
_vmd_get_mouse_owner PROC NEAR
    push ebx
    int  20h
    dd   000C0002h          ; VMD_Get_Mouse_Owner -> EBX (verified in VMOUSE.VXD OBJ3+0x10E!)
    mov  eax, ebx
    pop  ebx
    ret
_vmd_get_mouse_owner ENDP

; u32 __cdecl vmm_hook_pm_api(u32 dev_id, u32 handler) -> prev_handler (0 on fail)
    ALIGN 16
PUBLIC _vmm_hook_pm_api
_vmm_hook_pm_api PROC NEAR
    push esi
    mov  eax, [esp + 8]
    mov  esi, [esp + 12]
    int  20h
    dd   00010092h          ; VMM_Hook_Device_PM_API -> ESI=prev, CF=err
    jc   short hpm_fail
    mov  eax, esi
    pop  esi
    ret
hpm_fail:
    xor  eax, eax
    pop  esi
    ret
_vmm_hook_pm_api ENDP

; int __cdecl vmm_hook_service(u32 svc_id, u32 hook_proc) -> 1 on success, 0 on fail
    ALIGN 16
PUBLIC _vmm_hook_service
_vmm_hook_service PROC NEAR
    push esi
    mov  eax, [esp + 8]
    mov  esi, [esp + 12]
    int  20h
    dd   00010090h          ; VMM_Hook_Device_Service -> ESI=prev, CF=err
    jc   short hsv_fail
    cmp  dword ptr [_g_prev_post], 0
    jne  short hsv_ok
    mov  dword ptr [_g_prev_post], esi
hsv_ok:
    mov  eax, 1
    pop  esi
    ret
hsv_fail:
    xor  eax, eax
    pop  esi
    ret
_vmm_hook_service ENDP

; void __cdecl vwin32_set_event(u32 r0_event_handle)
;   VWIN32 _VWIN32_SetWin32Event (0x002A000E): hEvent passed in EAX!
;   Async-safe at hardware interrupt time.
    ALIGN 16
PUBLIC _vwin32_set_event
_vwin32_set_event PROC NEAR
    push ebx
    push esi
    push edi
    mov  eax, [esp + 16]
    test eax, eax
    jz   short sve_done
    int  20h
    dd   002A000Eh          ; _VWIN32_SetWin32Event (EAX = R0 event handle)
sve_done:
    pop  edi
    pop  esi
    pop  ebx
    ret
_vwin32_set_event ENDP

; u32 __cdecl irq_cli_save(void) / void __cdecl irq_restore(u32 flags)
    ALIGN 16
PUBLIC _irq_cli_save
_irq_cli_save PROC NEAR
    pushfd
    pop  eax
    cli
    ret
_irq_cli_save ENDP

    ALIGN 16
PUBLIC _irq_restore
_irq_restore PROC NEAR
    push dword ptr [esp + 4]
    popfd
    ret
_irq_restore ENDP

; u32 __cdecl vmw_backdoor_eax(u32 cmd, u32 ebx_in) -> returns EAX
    ALIGN 16
PUBLIC _vmw_backdoor_eax
_vmw_backdoor_eax PROC NEAR
    push ebx
    mov  eax, 564D5868h     ; VMWARE_MAGIC
    mov  ecx, [esp + 8]     ; cmd
    mov  ebx, [esp + 12]    ; ebx_in
    mov  edx, 00005658h     ; VMWARE_PORT
    in   eax, dx
    pop  ebx
    ret
_vmw_backdoor_eax ENDP

; void __cdecl dbg_outb(u8 ch)
    ALIGN 16
PUBLIC _dbg_outb
_dbg_outb PROC NEAR
    mov  al, byte ptr [esp + 4]
    mov  dx, 00E9h
    out  dx, al
    ret
_dbg_outb ENDP

_TEXT ENDS
END
