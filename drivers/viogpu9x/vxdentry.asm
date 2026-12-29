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
EXTRN _g_prev_vtd_rt:DWORD
EXTRN _g_viotime_active:DWORD
EXTRN _g_vt_base_tsc_lo:DWORD
EXTRN _g_vt_base_tsc_hi:DWORD
EXTRN _g_vt_base_tick_lo:DWORD
EXTRN _g_vt_base_tick_hi:DWORD
EXTRN _g_vt_last_tick_lo:DWORD
EXTRN _g_vt_last_tick_hi:DWORD
EXTRN _g_vt_mult:DWORD
EXTRN _g_vt_shift_m32:DWORD
EXTRN _g_prev_vtd_usc:DWORD
EXTRN _g_vt_usc_last_lo:DWORD
EXTRN _g_vt_usc_last_hi:DWORD
EXTRN _g_vt_usc_min_cyc:DWORD
EXTRN _g_vt_sys_base_tsc_lo:DWORD
EXTRN _g_vt_sys_base_tsc_hi:DWORD
EXTRN _g_vt_base_sys_ms:DWORD
EXTRN _g_vt_ms_mult:DWORD
EXTRN _g_vt_ms_shift_m32:DWORD
EXTRN _g_vt_in_usc:DWORD
EXTRN _g_vt_usc_catchup_ms:DWORD
EXTRN _g_prev_vmm_usc:DWORD
EXTRN _g_vt_in_vmm_usc:DWORD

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

; Register-based ASYNC VMM service: Get_Last_Updated_System_Time (0x000100CF) -> EAX = ms
    ALIGN 16
PUBLIC _vmm_GetLastUpdatedSystemTime
_vmm_GetLastUpdatedSystemTime PROC NEAR
    int  20h
    dd   000100CFh
    ret
_vmm_GetLastUpdatedSystemTime ENDP

; Register-based ASYNC VMM service: Update_System_Clock (0x000100C0, ECX = delta_ms)
; MUST be called with CLI! Preserves all GPRs.
    ALIGN 16
PUBLIC _vmm_UpdateSystemClock
_vmm_UpdateSystemClock PROC NEAR
    push ecx
    mov  ecx, dword ptr [esp+8]     ; arg1: delta_ms -> ECX
    call _vmm_UpdateSystemClock_raw
    pop  ecx
    ret
_vmm_UpdateSystemClock ENDP

    ALIGN 16
_vmm_UpdateSystemClock_raw PROC NEAR
    push eax
    push ebx
    push ecx
    push edx
    push esi
    push edi
    push ebp
    int  20h
    dd   00010001h                  ; VMM Get_Cur_VM_Handle -> EBX = hVM (pre-snapped at init)
    int  20h
    dd   000100C0h                  ; VMM Update_System_Clock (ECX = msElapsed, EBX = hVM, CLI)
    pop  ebp
    pop  edi
    pop  esi
    pop  edx
    pop  ecx
    pop  ebx
    pop  eax
    ret
_vmm_UpdateSystemClock_raw ENDP

; Register-based ASYNC VMM service: Get_VMM_Reenter_Count (0x00010006) -> ECX = count
    ALIGN 16
PUBLIC _vmm_GetVmmReenterCount
_vmm_GetVmmReenterCount PROC NEAR
    int  20h
    dd   00010006h
    mov  eax, ecx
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
    pushfd
    cld
    push eax                        ; arg1: irq_handle
    call _viogpu_on_hw_irq
    add  esp, 4
    popfd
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

; ============================================================================
; Ring-0 Invariant-TSC VTD_Get_Real_Time (0x00050007) Accelerator
; Eliminates 8254 PIT (0x43/0x40) VMEXIT storms from QueryPerformanceCounter().
; ============================================================================

; u32 __cdecl vmm_HookDeviceService(u32 svc_id, u32 hook_proc) -> prev handler (0 on fail)
    ALIGN 16
PUBLIC _vmm_HookDeviceService
_vmm_HookDeviceService PROC NEAR
    push esi
    mov  eax, dword ptr [esp+8]     ; svc_id
    mov  esi, dword ptr [esp+12]    ; hook_proc (preceded by 8-byte Hook_Proc preamble)
    int  20h
    dd   00010090h                  ; VMM_Hook_Device_Service -> ESI=prev, CF=err
    jc   short hds_fail
    mov  eax, esi
    pop  esi
    ret
hds_fail:
    xor  eax, eax
    pop  esi
    ret
_vmm_HookDeviceService ENDP

; u32 __cdecl cpu_has_rdtsc(void) -> 1 if CPUID leaf 1 EDX bit 4 (TSC) is present
    ALIGN 16
PUBLIC _cpu_has_rdtsc
_cpu_has_rdtsc PROC NEAR
    push ebx
    pushfd
    pop  eax
    mov  ecx, eax
    xor  eax, 00200000h             ; toggle EFLAGS.ID (bit 21)
    push eax
    popfd
    pushfd
    pop  eax
    push ecx
    popfd
    xor  eax, ecx
    test eax, 00200000h
    jz   short cpu_no_rdtsc
    xor  eax, eax
    db   0Fh, 0A2h                  ; cpuid (leaf 0)
    cmp  eax, 1
    jb   short cpu_no_rdtsc
    mov  eax, 1
    db   0Fh, 0A2h                  ; cpuid (leaf 1)
    mov  eax, edx
    shr  eax, 4
    and  eax, 1
    pop  ebx
    ret
cpu_no_rdtsc:
    xor  eax, eax
    pop  ebx
    ret
_cpu_has_rdtsc ENDP

; void __cdecl viotime_seed_baseline(void)
; MUST be called with CLI and _g_prev_vtd_rt != 0!
; Samples stock VTD_Get_Real_Time + VMM_System_Time + RDTSC atomically for continuity.
    ALIGN 16
PUBLIC _viotime_seed_baseline
_viotime_seed_baseline PROC NEAR
    call dword ptr [_g_prev_vtd_rt] ; EDX:EAX = stock 1,193,180 Hz PIT ticks
    mov  dword ptr [_g_vt_base_tick_lo], eax
    mov  dword ptr [_g_vt_base_tick_hi], edx
    mov  dword ptr [_g_vt_last_tick_lo], eax
    mov  dword ptr [_g_vt_last_tick_hi], edx
    call _vmm_GetLastUpdatedSystemTime ; EAX = current VMM_System_Time (ms)
    mov  dword ptr [_g_vt_base_sys_ms], eax
    db   0Fh, 31h                   ; rdtsc -> EDX:EAX
    mov  dword ptr [_g_vt_base_tsc_lo], eax
    mov  dword ptr [_g_vt_base_tsc_hi], edx
    mov  dword ptr [_g_vt_sys_base_tsc_lo], eax
    mov  dword ptr [_g_vt_sys_base_tsc_hi], edx
    ret
_viotime_seed_baseline ENDP

; _viotime_vtd_hook: Hook_Proc for VTD_Get_Real_Time (0x00050007)
;   Exact Win9x VMM BeginProc Name, Hook_Proc PrevVar 8-byte preamble BEFORE Name:
;     [Name - 8]: EB 06           jmp short Name
;     [Name - 6]: FF 25 <addr>    jmp dword ptr [_g_prev_vtd_rt]
;   Out: EDX:EAX = 64-bit monotonic 1,193,180 Hz ticks.
;   Preserves: EBX, ECX, ESI, EDI, EBP, and ALL EFLAGS (including IF/CF/ZF).
    ALIGN 16
_viotime_vtd_preamble:
    db 0EBh, 06h
    db 0FFh, 25h
    dd OFFSET _g_prev_vtd_rt
PUBLIC _viotime_vtd_hook
_viotime_vtd_hook PROC NEAR
    pushfd
    cmp  dword ptr [_g_viotime_active], 0
    je   short vt_passthrough

    push ebx
    push ecx
    push esi
    cli

    db   0Fh, 31h                   ; rdtsc -> EDX:EAX (0 VMEXITs!)
    sub  eax, dword ptr [_g_vt_base_tsc_lo]
    sbb  edx, dword ptr [_g_vt_base_tsc_hi]
    jc   short vt_clamp_last

    ; Exact 64x32 -> 96-bit unsigned multiply keeping upper 64 bits (implicit >> 32).
    ; Overflow-free for all 64-bit deltas because mult <= 0x7FFFFFFF -> d_hi*mult + p0_hi < 2^63.
    mov  esi, dword ptr [_g_vt_mult]
    mov  ebx, edx                   ; EBX = d_hi
    mul  esi                        ; EDX:EAX = d_lo * mult (EDX = p0_hi)
    mov  ecx, edx                   ; ECX = p0_hi
    mov  eax, ebx                   ; EAX = d_hi
    mul  esi                        ; EDX:EAX = d_hi * mult = (p1_hi : p1_lo)
    add  eax, ecx                   ; EAX = p1_lo + p0_hi
    adc  edx, 0                     ; EDX = p1_hi + carry

    ; Remaining right-shift (shift - 32, in [0..16])
    mov  ecx, dword ptr [_g_vt_shift_m32]
    shrd eax, edx, cl
    shr  edx, cl

    ; Add pre-hook baseline ticks
    add  eax, dword ptr [_g_vt_base_tick_lo]
    adc  edx, dword ptr [_g_vt_base_tick_hi]

    ; Strict monotonicity guard
    cmp  edx, dword ptr [_g_vt_last_tick_hi]
    ja   short vt_store_last
    jb   short vt_clamp_last
    cmp  eax, dword ptr [_g_vt_last_tick_lo]
    jb   short vt_clamp_last

vt_store_last:
    mov  dword ptr [_g_vt_last_tick_lo], eax
    mov  dword ptr [_g_vt_last_tick_hi], edx
    pop  esi
    pop  ecx
    pop  ebx
    popfd
    ret

vt_clamp_last:
    mov  eax, dword ptr [_g_vt_last_tick_lo]
    mov  edx, dword ptr [_g_vt_last_tick_hi]
    pop  esi
    pop  ecx
    pop  ebx
    popfd
    ret

vt_passthrough:
    popfd
    jmp  dword ptr [_g_prev_vtd_rt]
_viotime_vtd_hook ENDP

; _viotime_vmm_usc_hook: Hook_Proc for VMM!Update_System_Clock (0x000100C0)
;   Tracks live execution inside VMM!Update_System_Clock (including direct calls from
;   hardware PIT IRQ 0 VTD!PitHwIntProc -> UpdtWinClock) so _viotime_usc_hook NEVER
;   re-enters VMM!Update_System_Clock while VMM is mutating its timeout lists under CLI!
;   Preserves ALL GPRs (EAX..EBP) and ALL EFLAGS.
    ALIGN 16
_viotime_vmm_usc_preamble:
    db 0EBh, 06h
    db 0FFh, 25h
    dd OFFSET _g_prev_vmm_usc
PUBLIC _viotime_vmm_usc_hook
_viotime_vmm_usc_hook PROC NEAR
    pushfd
    cli
    inc  dword ptr [_g_vt_in_vmm_usc]
    popfd
    call dword ptr [_g_prev_vmm_usc]
    pushfd
    cli
    dec  dword ptr [_g_vt_in_vmm_usc]
    popfd
    ret
_viotime_vmm_usc_hook ENDP

; _viotime_usc_hook: Hook_Proc for VTD_Update_System_Clock (0x00050001)
;   1) Coalesces sub-0.50ms VTD_Update_System_Clock storms via 0-VMEXIT RDTSC.
;   2) Calls stock VTD_Update_System_Clock to keep VTD's PIT latch drained.
;   3) Reconciles VMM_System_Time against Host Invariant TSC via VMM Update_System_Clock
;      so KVM PIT tick loss during QEMU BQL stalls (UHCI/pcspk/VirGL) NEVER causes
;      GetTickCount()/timeGetTime()/GetLocalTime() slowdown or slow-motion games!
;   Preserves ALL GPRs (EAX..EBP) and ALL EFLAGS.
    ALIGN 16
_viotime_usc_preamble:
    db 0EBh, 06h
    db 0FFh, 25h
    dd OFFSET _g_prev_vtd_usc
PUBLIC _viotime_usc_hook
_viotime_usc_hook PROC NEAR
    pushfd
    cmp  dword ptr [_g_viotime_active], 0
    je   usc_passthrough

    push eax
    push edx
    cli

    ; Reentrancy guards: NEVER recurse into stock VTD OR VMM!Update_System_Clock
    ; (including when hardware PIT IRQ 0 VTD!PitHwIntProc is currently inside 0x000100C0!)
    cmp  dword ptr [_g_vt_in_usc], 0
    jne  short usc_fast_ret
    cmp  dword ptr [_g_vt_in_vmm_usc], 0
    jne  short usc_fast_ret

    db   0Fh, 31h                   ; rdtsc -> EDX:EAX (0 VMEXITs!)
    sub  eax, dword ptr [_g_vt_usc_last_lo]
    sbb  edx, dword ptr [_g_vt_usc_last_hi]
    jc   short usc_do_sync
    test edx, edx
    jnz  short usc_do_sync
    cmp  eax, dword ptr [_g_vt_usc_min_cyc]
    jae  short usc_do_sync

usc_fast_ret:
    pop  edx
    pop  eax
    popfd
    ret

usc_do_sync:
    mov  dword ptr [_g_vt_in_usc], 1
    db   0Fh, 31h                   ; refresh TSC baseline before stock VTD sync
    mov  dword ptr [_g_vt_usc_last_lo], eax
    mov  dword ptr [_g_vt_usc_last_hi], edx

    push ebx
    push ecx
    push esi
    push edi
    push ebp
    call dword ptr [_g_prev_vtd_usc]
    cli                             ; guarantee CLI for Update_System_Clock

    cmp  dword ptr [_g_vt_ms_mult], 0
    je   usc_done
    cmp  dword ptr [_g_vt_in_vmm_usc], 0
    jne  usc_done

    ; cur_ms = Get_Last_Updated_System_Time() (0 VMEXITs, no recursion)
    call _vmm_GetLastUpdatedSystemTime
    mov  esi, eax                   ; ESI = cur_ms

    ; expected_ms = g_vt_base_sys_ms + ((now_tsc - g_vt_sys_base_tsc) * ms_mult) >> ms_shift
    db   0Fh, 31h                   ; EDX:EAX = now_tsc
    push edx                        ; [esp+4] = now_tsc_hi
    push eax                        ; [esp+0] = now_tsc_lo
    sub  eax, dword ptr [_g_vt_sys_base_tsc_lo]
    sbb  edx, dword ptr [_g_vt_sys_base_tsc_hi]
    jc   short usc_reanchor

    ; Exact overflow-free 64x32 -> upper 64 bits (mult <= 0x7FFFFFFF)
    mov  ecx, dword ptr [_g_vt_ms_mult]
    mov  ebx, edx                   ; EBX = d_hi
    mul  ecx                        ; EDX:EAX = d_lo * ms_mult (EDX = p0_hi)
    push edx                        ; save p0_hi
    mov  eax, ebx                   ; EAX = d_hi
    mul  ecx                        ; EDX:EAX = d_hi * ms_mult
    pop  ebx                        ; EBX = p0_hi
    add  eax, ebx
    adc  edx, 0

    mov  ecx, dword ptr [_g_vt_ms_shift_m32]
    shrd eax, edx, cl               ; EAX = elapsed_ms (mod 2^32)

    add  eax, dword ptr [_g_vt_base_sys_ms] ; EAX = expected_ms
    sub  eax, esi                   ; EAX = signed deficit = expected_ms - cur_ms

    ; Re-anchor on massive jumps (>30s, e.g. VM pause / host suspend)
    cmp  eax, 30000
    jg   short usc_reanchor
    cmp  eax, -30000
    jl   short usc_reanchor
    ; Only catch up when behind by >= 2 ms (inject deficit - 1 -> 0..1ms margin, zero overshoot)
    cmp  eax, 2
    jl   short usc_pop_done

    lea  ecx, [eax - 1]
    add  dword ptr [_g_vt_usc_catchup_ms], ecx
    call _vmm_UpdateSystemClock_raw
    jmp  short usc_pop_done

usc_reanchor:
    pop  eax                        ; now_tsc_lo
    pop  edx                        ; now_tsc_hi
    mov  dword ptr [_g_vt_sys_base_tsc_lo], eax
    mov  dword ptr [_g_vt_sys_base_tsc_hi], edx
    mov  dword ptr [_g_vt_base_sys_ms], esi
    jmp  short usc_done

usc_pop_done:
    add  esp, 8                     ; discard saved now_tsc_lo/hi

usc_done:
    pop  ebp
    pop  edi
    pop  esi
    pop  ecx
    pop  ebx
    mov  dword ptr [_g_vt_in_usc], 0
    pop  edx
    pop  eax
    popfd
    ret

usc_passthrough:
    popfd
    jmp  dword ptr [_g_prev_vtd_usc]
_viotime_usc_hook ENDP

_TEXT ENDS
END
