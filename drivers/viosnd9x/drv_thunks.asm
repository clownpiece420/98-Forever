; drv_thunks.asm - 16-bit Win98SE NE DLL LibEntry & VxD PM API Thunks for viosnd9.drv
.386

_TEXT SEGMENT WORD PUBLIC 'CODE'
ASSUME CS:_TEXT

PUBLIC LIBENTRY
PUBLIC __DLLstart_
__DLLstart_ LABEL FAR
LIBENTRY PROC FAR
    mov  ax, 1
    retf
LIBENTRY ENDP

; void __cdecl dbg16_outb(BYTE ch)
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

; DWORD __cdecl vxd_get_pm_api(WORD dev_id) -> DX:AX = ES:DI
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
    mov  ax, di
    mov  dx, es
    pop  es
    pop  di
    pop  bp
    ret
_vxd_get_pm_api ENDP

; DWORD __cdecl viosnd_pm_call(DWORD api, WORD fn, WORD bx_v, WORD cx_v, WORD dx_v, WORD si_v)
; Calls VxD PM API entry with AX=fn, BX=bx_v, CX=cx_v, DX=dx_v, SI=si_v.
; Returns DX:AX from VxD!
PUBLIC _viosnd_pm_call
_viosnd_pm_call PROC NEAR
    push bp
    mov  bp, sp
    push si
    push di
    push es
    mov  ax, word ptr [bp+8]    ; fn
    mov  bx, word ptr [bp+10]   ; bx_v
    mov  cx, word ptr [bp+12]   ; cx_v
    mov  dx, word ptr [bp+14]   ; dx_v
    mov  si, word ptr [bp+16]   ; si_v
    call dword ptr [bp+4]       ; far call api (off@bp+4, seg@bp+6)
    pop  es
    pop  di
    pop  si
    pop  bp
    ret
_viosnd_pm_call ENDP

; DWORD __cdecl viosnd_pm_call_cx_dx(DWORD api, WORD fn, WORD bx_v)
; Calls VxD PM API entry with AX=fn, BX=bx_v; returns DX:CX (vol_right:vol_left)!
PUBLIC _viosnd_pm_call_cx_dx
_viosnd_pm_call_cx_dx PROC NEAR
    push bp
    mov  bp, sp
    push si
    push di
    push es
    mov  ax, word ptr [bp+8]
    mov  bx, word ptr [bp+10]
    call dword ptr [bp+4]
    mov  ax, cx
    pop  es
    pop  di
    pop  si
    pop  bp
    ret
_viosnd_pm_call_cx_dx ENDP

; WORD __cdecl drv_try_lock(volatile BYTE *flag)
; Atomically sets *flag = 1 using XCHG; returns 1 if acquired (was 0), 0 if busy.
PUBLIC _drv_try_lock
_drv_try_lock PROC NEAR
    push bp
    mov  bp, sp
    push bx
    mov  bx, word ptr [bp+4]
    mov  al, 1
    xchg byte ptr [bx], al
    xor  ah, ah
    xor  ax, 1
    pop  bx
    pop  bp
    ret
_drv_try_lock ENDP

_TEXT ENDS
END
