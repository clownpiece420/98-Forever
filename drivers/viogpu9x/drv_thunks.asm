; drv_thunks.asm - 16-bit Windows 98 SE DIBENG Display Driver Thunks & PM/DPMI Helpers
; Assembled with Open Watcom wasm (-3 -ms -bt=windows).
;
; Exports all 20 direct DIBENG jump thunks, all 11 DIBENG Ext wrappers,
; LibMain/WEP, and 386 PM-API / DPMI helpers for viogpu9.drv.

.286

_TEXT SEGMENT WORD PUBLIC USE16 'CODE'
_TEXT ENDS

_DATA SEGMENT WORD PUBLIC USE16 'DATA'
_DATA ENDS

CONST SEGMENT WORD PUBLIC USE16 'DATA'
CONST ENDS

CONST2 SEGMENT WORD PUBLIC USE16 'DATA'
CONST2 ENDS

_BSS SEGMENT WORD PUBLIC USE16 'BSS'
_BSS ENDS

DGROUP GROUP _DATA, CONST, CONST2, _BSS

; Imported from DIBENG.DLL as 16:16 FAR16 symbols (MUST be declared under .286!)
EXTRN DIB_BITBLT:FAR
EXTRN DIB_COLORINFO:FAR
EXTRN DIB_CONTROL:FAR
EXTRN DIB_ENABLE:FAR
EXTRN DIB_ENUMDFONTS:FAR
EXTRN DIB_OUTPUT:FAR
EXTRN DIB_PIXEL:FAR
EXTRN DIB_STRBLT:FAR
EXTRN DIB_SCANLR:FAR
EXTRN DIB_DEVICEMODE:FAR
EXTRN DIB_EXTTEXTOUT:FAR
EXTRN DIB_GETCHARWIDTH:FAR
EXTRN DIB_DEVICEBITMAP:FAR
EXTRN DIB_FASTBORDER:FAR
EXTRN DIB_SETATTRIBUTE:FAR
EXTRN DIB_CREATEDIBITMAP:FAR
EXTRN DIB_DIBTODEVICE:FAR
EXTRN DIB_STRETCHBLT:FAR
EXTRN DIB_STRETCHDIBITS:FAR
EXTRN DIB_SELECTBITMAP:FAR
EXTRN DIB_BITMAPBITS:FAR
EXTRN DIB_INQUIRE:FAR
EXTRN DIB_SETCURSOREXT:FAR
EXTRN DIB_MOVECURSOREXT:FAR
EXTRN DIB_CHECKCURSOREXT:FAR
EXTRN DIB_REALIZEOBJECTEXT:FAR
EXTRN DIB_DIBBLTEXT:FAR
EXTRN DIB_ENUMOBJEXT:FAR
EXTRN DIB_UPDATECOLORSEXT:FAR
EXTRN DIB_SETPALETTEEXT:FAR
EXTRN DIB_GETPALETTEEXT:FAR
EXTRN DIB_SETPALETTETRANSLATEEXT:FAR
EXTRN DIB_GETPALETTETRANSLATEEXT:FAR

; Shared globals in viogpu9_drv.c (DGROUP)
EXTRN _g_lpDriverPDevice:DWORD
EXTRN _g_wPalettized:WORD

_TEXT SEGMENT
ASSUME CS:_TEXT, DS:DGROUP

; ============================================================================
; 16-bit Windows DLL Entry Point (LibEntry) & WEP
; ============================================================================
PUBLIC LIBENTRY
PUBLIC __DLLstart_
LIBENTRY PROC FAR
__DLLstart_:
    mov  dx, 00E9h
    mov  al, '['
    out  dx, al
    mov  al, 'V'
    out  dx, al
    mov  al, 'D'
    out  dx, al
    mov  al, ']'
    out  dx, al
    mov  al, 0Ah
    out  dx, al
    mov  ax, 1              ; Success
    retf
LIBENTRY ENDP

PUBLIC WEP
WEP PROC FAR
    mov  ax, 1
    retf 2                  ; PASCAL WEP(WORD bSystemExit)
WEP ENDP

; ============================================================================
; Direct 5-byte FAR16 JMP Thunks to DIBENG.DLL (emits standard NE PTR relocs!)
; ============================================================================
JMP_THUNK MACRO Name, Target
PUBLIC Name
Name PROC FAR
    jmp  Target
Name ENDP
ENDM

; BITBLT is implemented in viogpu9_drv.c (fast 32-bit SRCCOPY/PATCOPY + read-only flush skip)
JMP_THUNK COLORINFO,        DIB_COLORINFO
JMP_THUNK ENUMDFONTS,       DIB_ENUMDFONTS
JMP_THUNK OUTPUT,           DIB_OUTPUT
JMP_THUNK PIXEL,            DIB_PIXEL
JMP_THUNK STRBLT,           DIB_STRBLT
JMP_THUNK SCANLR,           DIB_SCANLR
JMP_THUNK DEVICEMODE,       DIB_DEVICEMODE
JMP_THUNK EXTTEXTOUT,       DIB_EXTTEXTOUT
JMP_THUNK GETCHARWIDTH,     DIB_GETCHARWIDTH
JMP_THUNK DEVICEBITMAP,     DIB_DEVICEBITMAP
JMP_THUNK FASTBORDER,       DIB_FASTBORDER
JMP_THUNK SETATTRIBUTE,     DIB_SETATTRIBUTE
JMP_THUNK CREATEDIBITMAP,   DIB_CREATEDIBITMAP
JMP_THUNK DIBTODEVICE,      DIB_DIBTODEVICE
JMP_THUNK STRETCHBLT,       DIB_STRETCHBLT
JMP_THUNK STRETCHDIBITS,    DIB_STRETCHDIBITS
JMP_THUNK SELECTBITMAP,     DIB_SELECTBITMAP
JMP_THUNK BITMAPBITS,       DIB_BITMAPBITS
JMP_THUNK INQUIRE,          DIB_INQUIRE

; ============================================================================
; DIBENG Ext Wrappers (append g_lpDriverPDevice as final PASCAL argument)
; ============================================================================
EXT_PDEV_THUNK MACRO Name, Target
PUBLIC Name
Name PROC FAR
    mov  ax, DGROUP
    mov  es, ax
    pop  cx                                 ; pop return IP
    pop  dx                                 ; pop return CS
    push word ptr es:[_g_lpDriverPDevice+2] ; push extra lpPDevice seg
    push word ptr es:[_g_lpDriverPDevice+0] ; push extra lpPDevice off
    push dx                                 ; restore return CS
    push cx                                 ; restore return IP
    jmp  Target
Name ENDP
ENDM

EXT_PDEV_THUNK ENUMOBJ,             DIB_ENUMOBJEXT
EXT_PDEV_THUNK REALIZEOBJECT,       DIB_REALIZEOBJECTEXT
; SETPALETTE is implemented in viogpu9_drv.c to also sync 8-bpp palette to VIOGPU9.VXD!
EXT_PDEV_THUNK GETPALETTE,          DIB_GETPALETTEEXT
EXT_PDEV_THUNK SETPALETTETRANSLATE, DIB_SETPALETTETRANSLATEEXT
EXT_PDEV_THUNK GETPALETTETRANSLATE, DIB_GETPALETTETRANSLATEEXT
EXT_PDEV_THUNK UPDATECOLORS,        DIB_UPDATECOLORSEXT
; SETCURSOR, MOVECURSOR, CHECKCURSOR are implemented in viogpu9_drv.c to flush cursor rects!

; DibBlt appends WORD g_wPalettized instead of lpPDevice
PUBLIC DIBBLT
DIBBLT PROC FAR
    mov  ax, DGROUP
    mov  es, ax
    pop  cx
    pop  dx
    push word ptr es:[_g_wPalettized]
    push dx
    push cx
    jmp  DIB_DIBBLTEXT
DIBBLT ENDP

.386

; ============================================================================
; 16-bit Protected Mode Helpers called from viogpu9_drv.c (cdecl, small model)
; ============================================================================

; void __cdecl dbg16_outb(unsigned char ch)
PUBLIC _dbg16_outb
_dbg16_outb PROC NEAR
    push bp
    mov  bp, sp
    mov  dx, 00E9h
    mov  al, byte ptr [bp+4]
    out  dx, al
    pop  bp
    ret
_dbg16_outb ENDP

; unsigned long __cdecl vxd_get_pm_api(unsigned short dev_id)
; Returns ES:DI (seg in DX, off in AX) or 0 if not loaded.
PUBLIC _vxd_get_pm_api
_vxd_get_pm_api PROC NEAR
    push bp
    mov  bp, sp
    push di
    push es
    xor  di, di
    mov  es, di
    mov  ax, 1684h
    mov  bx, word ptr [bp+4]
    int  2Fh
    mov  dx, es
    mov  ax, di
    pop  es
    pop  di
    pop  bp
    ret
_vxd_get_pm_api ENDP

; void __cdecl int2f_notify(unsigned short ax_val)
PUBLIC _int2f_notify
_int2f_notify PROC NEAR
    push bp
    mov  bp, sp
    mov  ax, word ptr [bp+4]
    int  2Fh
    pop  bp
    ret
_int2f_notify ENDP

; void __cdecl int10_set_text3(void)
PUBLIC _int10_set_text3
_int10_set_text3 PROC NEAR
    mov  ax, 0003h
    int  10h
    ret
_int10_set_text3 ENDP

; int __cdecl vdd_get_disp_cfg(unsigned long vdd_api, unsigned short seg_di, unsigned short off_di, unsigned short sz)
; Calls VDD PM API AX=0085h (VDD_GET_DISPLAY_CONFIG) -> returns EAX (0 = success)
PUBLIC _vdd_get_disp_cfg
_vdd_get_disp_cfg PROC NEAR
    push bp
    mov  bp, sp
    push ebx
    push ecx
    push edx
    push esi
    push edi
    push es

    ; Get current VM handle via INT 2Fh AX=1683h -> BX
    mov  ax, 1683h
    int  2Fh
    movzx ebx, bx

    mov  eax, 00000085h     ; VDD_GET_DISPLAY_CONFIG (0x85!)
    xor  edx, edx           ; EDX=0 per Win9x DDK
    movzx ecx, word ptr [bp+12]
    mov  es, word ptr [bp+8]
    movzx edi, word ptr [bp+10]
    call dword ptr [bp+4]

    pop  es
    pop  edi
    pop  esi
    pop  edx
    pop  ecx
    pop  ebx
    pop  bp
    ret
_vdd_get_disp_cfg ENDP

; void __cdecl vdd_driver_unreg(unsigned long vdd_api)
PUBLIC _vdd_driver_unreg
_vdd_driver_unreg PROC NEAR
    push bp
    mov  bp, sp
    push ebx
    push eax
    mov  ax, 1683h
    int  2Fh
    movzx ebx, bx
    mov  eax, 00000081h     ; VDD_DRIVER_UNREGISTER
    call dword ptr [bp+4]
    pop  eax
    pop  ebx
    pop  bp
    ret
_vdd_driver_unreg ENDP

; int __cdecl viogpu_pm_setmode(unsigned long api, unsigned short w, unsigned short h,
;                               unsigned short bpp, unsigned long *out_fb,
;                               unsigned long *out_stride, unsigned long *out_size)
; Returns 0 on success (CF=0), -1 on error (CF=1).
PUBLIC _viogpu_pm_setmode
_viogpu_pm_setmode PROC NEAR
    push bp
    mov  bp, sp
    push ebx
    push ecx
    push edx
    push esi
    push edi

    mov  eax, 00000001h     ; VIOGPU_PM_SET_MODE
    movzx ebx, word ptr [bp+8]
    movzx ecx, word ptr [bp+10]
    movzx edx, word ptr [bp+12]
    call dword ptr [bp+4]
    jc   short pm_sm_fail

    mov  bx, word ptr [bp+14]
    mov  dword ptr [bx], eax    ; *out_fb
    mov  bx, word ptr [bp+16]
    mov  dword ptr [bx], edx    ; *out_stride
    mov  bx, word ptr [bp+18]
    mov  dword ptr [bx], ecx    ; *out_size

    xor  ax, ax
    jmp  short pm_sm_done
pm_sm_fail:
    mov  ax, 0FFFFh
pm_sm_done:
    pop  edi
    pop  esi
    pop  edx
    pop  ecx
    pop  ebx
    pop  bp
    ret
_viogpu_pm_setmode ENDP

; int __cdecl viogpu_pm_flush(unsigned long api, unsigned short x, unsigned short y,
;                             unsigned short w, unsigned short h)
; Preserves full 32-bit EBX/ECX/EDX/ESI/EDI and upper 16 bits of EAX (IRQ-safe for MoveCursor).
PUBLIC _viogpu_pm_flush
_viogpu_pm_flush PROC NEAR
    push bp
    mov  bp, sp
    push ebx
    push ecx
    push edx
    push esi
    push edi
    push eax

    mov  eax, 00000002h     ; VIOGPU_PM_FLUSH_RECT
    movzx ebx, word ptr [bp+8]
    movzx ecx, word ptr [bp+10]
    movzx esi, word ptr [bp+12]
    movzx edi, word ptr [bp+14]
    call dword ptr [bp+4]
    pop  eax
    jc   short pm_fl_fail
    xor  ax, ax
    jmp  short pm_fl_done
pm_fl_fail:
    mov  ax, 0FFFFh
pm_fl_done:
    pop  edi
    pop  esi
    pop  edx
    pop  ecx
    pop  ebx
    pop  bp
    ret
_viogpu_pm_flush ENDP

; void __cdecl viogpu_pm_restore_vga(unsigned long api)
PUBLIC _viogpu_pm_restore_vga
_viogpu_pm_restore_vga PROC NEAR
    push bp
    mov  bp, sp
    push eax
    mov  eax, 00000003h     ; VIOGPU_PM_RESTORE_VGA
    call dword ptr [bp+4]
    pop  eax
    pop  bp
    ret
_viogpu_pm_restore_vga ENDP

; int __cdecl viogpu_pm_get_disp_info(unsigned long api, unsigned short *out_w, unsigned short *out_h)
; Calls VIOGPU_PM_GET_DISPLAY_INFO (0x0004) -> BX=pref_w, CX=pref_h. Returns 0 on success.
PUBLIC _viogpu_pm_get_disp_info
_viogpu_pm_get_disp_info PROC NEAR
    push bp
    mov  bp, sp
    push ebx
    push ecx
    push edx
    push si

    mov  eax, 00000004h     ; VIOGPU_PM_GET_DISPLAY_INFO
    call dword ptr [bp+4]
    jc   short pm_di_fail

    mov  si, word ptr [bp+8]
    mov  word ptr [si], bx
    mov  si, word ptr [bp+10]
    mov  word ptr [si], cx
    xor  ax, ax
    jmp  short pm_di_done
pm_di_fail:
    mov  ax, 0FFFFh
pm_di_done:
    pop  si
    pop  edx
    pop  ecx
    pop  ebx
    pop  bp
    ret
_viogpu_pm_get_disp_info ENDP

; int __cdecl viogpu_pm_get_cur_buf(unsigned long api, unsigned long *out_lin)
; Calls VIOGPU_PM_GET_CURSOR_BUF (0x0008) -> EAX=cur_fb_lin. Returns 0 on success.
PUBLIC _viogpu_pm_get_cur_buf
_viogpu_pm_get_cur_buf PROC NEAR
    push bp
    mov  bp, sp
    push ebx
    push ecx
    push edx
    push si

    mov  eax, 00000008h     ; VIOGPU_PM_GET_CURSOR_BUF
    call dword ptr [bp+4]
    jc   short pm_cb_fail

    mov  si, word ptr [bp+8]
    mov  dword ptr [si], eax
    xor  ax, ax
    jmp  short pm_cb_done
pm_cb_fail:
    mov  ax, 0FFFFh
pm_cb_done:
    pop  si
    pop  edx
    pop  ecx
    pop  ebx
    pop  bp
    ret
_viogpu_pm_get_cur_buf ENDP

; int __cdecl viogpu_pm_get_ddraw_mem(unsigned long api, unsigned long *out_shm,
;                                     unsigned long *out_vram, unsigned long *out_vsz)
; Calls VIOGPU_PM_GET_DDRAW_MEM (0x0009) -> EAX=shm_lin, EBX=vram_lin, ECX=vram_sz.
PUBLIC _viogpu_pm_get_ddraw_mem
_viogpu_pm_get_ddraw_mem PROC NEAR
    push bp
    mov  bp, sp
    push ebx
    push ecx
    push edx
    push si

    mov  eax, 00000009h     ; VIOGPU_PM_GET_DDRAW_MEM
    call dword ptr [bp+4]
    jc   short pm_dd_fail

    mov  si, word ptr [bp+8]
    mov  dword ptr [si], eax    ; *out_shm
    mov  si, word ptr [bp+10]
    mov  dword ptr [si], ebx    ; *out_vram
    mov  si, word ptr [bp+12]
    mov  dword ptr [si], ecx    ; *out_vsz
    xor  ax, ax
    jmp  short pm_dd_done
pm_dd_fail:
    mov  ax, 0FFFFh
pm_dd_done:
    pop  si
    pop  edx
    pop  ecx
    pop  ebx
    pop  bp
    ret
_viogpu_pm_get_ddraw_mem ENDP

; int __cdecl viogpu_pm_cursor_update(unsigned long api, unsigned short hx, unsigned short hy,
;                                     unsigned short vis, unsigned long pix_flag)
; Calls VIOGPU_PM_CURSOR_UPDATE (0x0006): BX=hx, CX=hy, DX=vis, ESI=pix_flag (1=shared cur_fb, 0=none).
; Preserves full 32-bit registers (IRQ-safe).
PUBLIC _viogpu_pm_cursor_update
_viogpu_pm_cursor_update PROC NEAR
    push bp
    mov  bp, sp
    push ebx
    push ecx
    push edx
    push esi
    push edi
    push eax

    mov  eax, 00000006h     ; VIOGPU_PM_CURSOR_UPDATE
    movzx ebx, word ptr [bp+8]
    movzx ecx, word ptr [bp+10]
    movzx edx, word ptr [bp+12]
    mov  esi, dword ptr [bp+14]
    call dword ptr [bp+4]
    pop  eax
    jc   short pm_cu_fail
    xor  ax, ax
    jmp  short pm_cu_done
pm_cu_fail:
    mov  ax, 0FFFFh
pm_cu_done:
    pop  edi
    pop  esi
    pop  edx
    pop  ecx
    pop  ebx
    pop  bp
    ret
_viogpu_pm_cursor_update ENDP

; int __cdecl viogpu_pm_cursor_move(unsigned long api, unsigned short x, unsigned short y,
;                                   unsigned short vis)
; Calls VIOGPU_PM_CURSOR_MOVE (0x0005): BX=x, CX=y, DX=vis.
; Preserves full 32-bit registers (IRQ-safe for MOUSE.DRV MoveCursor).
PUBLIC _viogpu_pm_cursor_move
_viogpu_pm_cursor_move PROC NEAR
    push bp
    mov  bp, sp
    push ebx
    push ecx
    push edx
    push esi
    push edi
    push eax

    mov  eax, 00000005h     ; VIOGPU_PM_CURSOR_MOVE
    movzx ebx, word ptr [bp+8]
    movzx ecx, word ptr [bp+10]
    movzx edx, word ptr [bp+12]
    call dword ptr [bp+4]
    pop  eax
    jc   short pm_cm_fail
    xor  ax, ax
    jmp  short pm_cm_done
pm_cm_fail:
    mov  ax, 0FFFFh
pm_cm_done:
    pop  edi
    pop  esi
    pop  edx
    pop  ecx
    pop  ebx
    pop  bp
    ret
_viogpu_pm_cursor_move ENDP

; void __cdecl viogpu_pm_set_palette(unsigned long api, unsigned short start,
;                                    unsigned short count, unsigned long flat_lin)
PUBLIC _viogpu_pm_set_palette
_viogpu_pm_set_palette PROC NEAR
    push bp
    mov  bp, sp
    push eax
    push ebx
    push ecx
    push esi

    mov  eax, 0000000Ah     ; VIOGPU_PM_SET_PALETTE
    movzx ebx, word ptr [bp+8]
    movzx ecx, word ptr [bp+10]
    mov  esi, dword ptr [bp+12]
    call dword ptr [bp+4]

    pop  esi
    pop  ecx
    pop  ebx
    pop  eax
    pop  bp
    ret
_viogpu_pm_set_palette ENDP

; unsigned short __cdecl dpmi_alloc_flat_sel(unsigned long lin_base, unsigned long byte_size)
; Allocates a 32-bit Ring-3 page-granular LDT data selector covering [lin_base, lin_base+byte_size).
PUBLIC _dpmi_alloc_flat_sel
_dpmi_alloc_flat_sel PROC NEAR
    push bp
    mov  bp, sp
    push bx
    push cx
    push dx
    push si

    ; 1. Allocate 1 LDT descriptor
    mov  ax, 0000h
    mov  cx, 1
    int  31h
    jc   short dpmi_fail
    mov  si, ax             ; SI = selector

    ; 2. Set segment base address (CX:DX = lin_base)
    mov  ax, 0007h
    mov  bx, si
    mov  dx, word ptr [bp+4]
    mov  cx, word ptr [bp+6]
    int  31h
    jc   short dpmi_fail_free

    ; 3. Set access rights: 32-bit Big, Page-Granular, Present, Ring 3, Data RW (0xC0F3)
    ;    Note: compute page-aligned limit = ((byte_size + 4095) & ~4095) - 1
    mov  eax, dword ptr [bp+8]
    add  eax, 0FFFh
    and  eax, 0FFFFF000h
    cmp  eax, 00100000h
    jae  short dpmi_lim_ok
    mov  eax, 00100000h     ; ensure >= 1MB so G=1 page-granular limit is always valid
dpmi_lim_ok:
    dec  eax                ; lower 12 bits are 0xFFF!
    mov  dx, ax
    shr  eax, 16
    mov  cx, ax
    mov  ax, 0008h
    mov  bx, si
    int  31h
    jc   short dpmi_fail_free

    ; 4. Ensure D/B=1 (32-bit) + G=1 + Present + DPL=3 + Data RW
    mov  ax, 0009h
    mov  bx, si
    mov  cx, 0C0F3h
    int  31h
    jc   short dpmi_fail_free

    mov  ax, si
    jmp  short dpmi_done

dpmi_fail_free:
    mov  ax, 0001h
    mov  bx, si
    int  31h
dpmi_fail:
    xor  ax, ax
dpmi_done:
    pop  si
    pop  dx
    pop  cx
    pop  bx
    pop  bp
    ret
_dpmi_alloc_flat_sel ENDP

; void __cdecl dpmi_free_sel(unsigned short sel)
PUBLIC _dpmi_free_sel
_dpmi_free_sel PROC NEAR
    push bp
    mov  bp, sp
    push bx
    mov  bx, word ptr [bp+4]
    test bx, bx
    jz   short dpmi_fr_done
    mov  ax, 0001h
    int  31h
dpmi_fr_done:
    pop  bx
    pop  bp
    ret
_dpmi_free_sel ENDP

; ============================================================================
; 32-bit Flat Linear Framebuffer Accelerators (rep stosd / overlap-safe rep movsd)
; ============================================================================

; void __cdecl fb_fill32_rect(WORD sel, DWORD stride, WORD x, WORD y, WORD w, WORD h, DWORD color)
PUBLIC _fb_fill32_rect
_fb_fill32_rect PROC NEAR
    push bp
    mov  bp, sp
    push eax
    push ebx
    push ecx
    push edx
    push esi
    push edi
    push es

    movzx edx, word ptr [bp+14]     ; EDX = w (pixels/dwords)
    movzx esi, word ptr [bp+16]     ; ESI = h (rows)
    test edx, edx
    jz   short fill32_done
    test esi, esi
    jz   short fill32_done

    mov  es, word ptr [bp+4]        ; ES = flat 32-bit fb selector
    mov  ebx, dword ptr [bp+6]      ; EBX = stride (bytes)
    movzx eax, word ptr [bp+12]     ; EAX = y
    imul eax, ebx
    movzx edi, word ptr [bp+10]     ; EDI = x
    shl  edi, 2
    add  edi, eax                   ; EDI = y * stride + x * 4

    mov  eax, edx
    shl  eax, 2
    sub  ebx, eax                   ; EBX = stride - w * 4

    mov  eax, dword ptr [bp+18]     ; EAX = 32-bit BGRX color
    cld
fill32_row:
    mov  ecx, edx
    db   67h
    rep  stosd
    add  edi, ebx
    dec  esi
    jnz  short fill32_row

fill32_done:
    pop  es
    pop  edi
    pop  esi
    pop  edx
    pop  ecx
    pop  ebx
    pop  eax
    pop  bp
    ret
_fb_fill32_rect ENDP

; void __cdecl fb_copy32_rect(WORD sel, DWORD stride, WORD dx, WORD dy,
;                             WORD sx, WORD sy, WORD w, WORD h)
PUBLIC _fb_copy32_rect
_fb_copy32_rect PROC NEAR
    push bp
    mov  bp, sp
    push eax
    push ebx
    push ecx
    push edx
    push esi
    push edi
    push ds
    push es

    movzx edx, word ptr [bp+18]     ; EDX = w (pixels/dwords)
    movzx ecx, word ptr [bp+20]     ; ECX = h (rows)
    test edx, edx
    jz   copy32_done
    test ecx, ecx
    jz   copy32_done

    mov  ax, word ptr [bp+4]        ; flat 32-bit fb selector
    mov  es, ax
    mov  ebx, dword ptr [bp+6]      ; EBX = stride

    mov  ax, word ptr [bp+12]       ; dy
    cmp  ax, word ptr [bp+16]       ; sy
    ja   copy32_bottom_up
    jb   copy32_top_down
    ; dy == sy: check dx > sx
    mov  ax, word ptr [bp+10]       ; dx
    cmp  ax, word ptr [bp+14]       ; sx
    ja   copy32_right_to_left

copy32_top_down:
    movzx eax, word ptr [bp+12]     ; dy
    imul eax, ebx
    movzx edi, word ptr [bp+10]     ; dx
    shl  edi, 2
    add  edi, eax

    movzx eax, word ptr [bp+16]     ; sy
    imul eax, ebx
    movzx esi, word ptr [bp+14]     ; sx
    shl  esi, 2
    add  esi, eax

    mov  eax, edx
    shl  eax, 2
    sub  ebx, eax                   ; EBX = stride - w*4
    mov  ax, word ptr [bp+4]
    mov  ds, ax
    cld
    mov  eax, ecx                   ; EAX = row count
copy32_td_loop:
    mov  ecx, edx
    db   67h
    rep  movsd
    add  edi, ebx
    add  esi, ebx
    dec  eax
    jnz  short copy32_td_loop
    jmp  copy32_done

copy32_bottom_up:
    movzx eax, word ptr [bp+12]     ; dy
    add  eax, ecx
    dec  eax                        ; dy + h - 1
    imul eax, ebx
    movzx edi, word ptr [bp+10]     ; dx
    shl  edi, 2
    add  edi, eax

    movzx eax, word ptr [bp+16]     ; sy
    add  eax, ecx
    dec  eax                        ; sy + h - 1
    imul eax, ebx
    movzx esi, word ptr [bp+14]     ; sx
    shl  esi, 2
    add  esi, eax

    mov  eax, edx
    shl  eax, 2
    add  ebx, eax
    neg  ebx                        ; EBX = -(stride + w*4)
    mov  ax, word ptr [bp+4]
    mov  ds, ax
    cld
    mov  eax, ecx
copy32_bu_loop:
    mov  ecx, edx
    db   67h
    rep  movsd
    add  edi, ebx
    add  esi, ebx
    dec  eax
    jnz  short copy32_bu_loop
    jmp  copy32_done

copy32_right_to_left:
    movzx eax, word ptr [bp+12]     ; dy
    imul eax, ebx
    movzx edi, word ptr [bp+10]     ; dx
    add  edi, edx
    dec  edi                        ; dx + w - 1
    shl  edi, 2
    add  edi, eax

    movzx eax, word ptr [bp+16]     ; sy
    imul eax, ebx
    movzx esi, word ptr [bp+14]     ; sx
    add  esi, edx
    dec  esi                        ; sx + w - 1
    shl  esi, 2
    add  esi, eax

    mov  eax, edx
    shl  eax, 2
    add  ebx, eax                   ; EBX = +(stride + w*4)
    mov  ax, word ptr [bp+4]
    mov  ds, ax
    std
    mov  eax, ecx
copy32_rl_loop:
    mov  ecx, edx
    db   67h
    rep  movsd
    add  edi, ebx
    add  esi, ebx
    dec  eax
    jnz  short copy32_rl_loop
    cld

copy32_done:
    pop  es
    pop  ds
    pop  edi
    pop  esi
    pop  edx
    pop  ecx
    pop  ebx
    pop  eax
    pop  bp
    ret
_fb_copy32_rect ENDP

_TEXT ENDS
END
