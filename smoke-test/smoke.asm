; Minimal 512-byte x86 boot sector smoke test for the Win98 VirtIO Debug Lab.
; Verifies: KVM + VGA/VNC/noVNC + Port 0xE9 debugcon + VirtIO PCI + QEMU trace + remote keys.

BITS 16
ORG 0x7C00

start:
    cli
    xor ax, ax
    mov ds, ax
    mov ss, ax
    mov sp, 0x7C00
    sti

    mov ax, 0x0003          ; 80x25 color text mode
    int 0x10

    mov si, msg_banner
    call print_str

    xor bl, bl              ; bl = PCI slot 0..31
.pci_loop:
    mov bh, 0
    call pci_read32
    cmp ax, 0x1AF4          ; VirtIO Vendor ID
    je .found
    inc bl
    cmp bl, 32
    jb .pci_loop
    mov si, msg_none
    call print_str
    jmp .idle

.found:
    push eax
    mov si, msg_found
    call print_str
    mov al, bl
    call print_hex8
    mov si, msg_dev
    call print_str
    pop eax
    shr eax, 16
    call print_hex16

    mov bh, 0x10            ; BAR0
    call pci_read32
    and ax, 0xFFFC
    mov dx, ax
    push dx

    mov si, msg_bar
    call print_str
    mov ax, dx
    call print_hex16

    ; Touch VirtIO Legacy Device Status (BAR0 + 0x12): Reset -> ACK -> ACK|DRIVER
    ; Triggers QEMU's virtio_set_status tracepoint!
    pop dx
    push dx
    add dx, 0x12
    xor al, al
    out dx, al
    mov al, 0x01
    out dx, al
    mov al, 0x03
    out dx, al

    ; Read virtio-net MAC address (BAR0 + 0x14..0x19)
    mov si, msg_mac
    call print_str
    pop dx
    add dx, 0x14
    mov cx, 6
.mac:
    in al, dx
    call print_hex8
    inc dx
    dec cx
    jz .done
    mov al, ':'
    call putc
    jmp .mac
.done:
    mov si, msg_ok
    call print_str

.idle:
    xor ah, ah
    int 0x16
    cmp al, 13
    jne .echo
    mov al, 13
    call putc
    mov al, 10
.echo:
    call putc
    jmp .idle

; bl=dev, bh=reg -> EAX
pci_read32:
    xor eax, eax
    mov al, bl
    shl eax, 11
    or al, bh
    or eax, 0x80000000
    mov dx, 0x0CF8
    out dx, eax
    mov dx, 0x0CFC
    in eax, dx
    ret

print_str:
    lodsb
    test al, al
    jz .ret
    call putc
    jmp print_str
.ret:
    ret

print_hex16:
    push ax
    mov al, ah
    call print_hex8
    pop ax
print_hex8:
    push ax
    shr al, 4
    call .nib
    pop ax
    and al, 0x0F
.nib:
    add al, '0'
    cmp al, '9'
    jbe putc
    add al, 7
putc:
    push ax
    push bx
    push dx
    mov dx, 0x00E9
    out dx, al
    mov ah, 0x0E
    xor bx, bx
    int 0x10
    pop dx
    pop bx
    pop ax
    ret

msg_banner: db "=== Win98 VirtIO Debug Lab ===", 13, 10, 0
msg_found:  db "[OK] VirtIO slot=0x", 0
msg_dev:    db " dev=0x", 0
msg_bar:    db " bar0=0x", 0
msg_mac:    db 13, 10, "[OK] MAC=", 0
msg_none:   db "[WARN] No VirtIO PCI", 13, 10, 0
msg_ok:     db 13, 10, "[OK] KVM+VNC+0xE9+Trace ready! Keys: ", 0

times 510 - ($ - $$) db 0
dw 0xAA55
