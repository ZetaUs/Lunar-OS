[org 0x7c00]

mov bp, 0x9000
mov sp, bp

mov bx, MSG_BOOT
call print_string

call enable_a20_fast
call switch_to_pm

jmp $

[bits 16]
print_string:
    push bx
    mov ah,0x0e
.loop:
    mov al,[bx]
    cmp al,0
    je .done
    int 0x10
    inc bx
    jmp .loop
.done:
    pop bx
    ret

enable_a20_fast:
    in al,0x92
    or al,2
    out 0x92,al
    ret

switch_to_pm:
    cli
    lgdt [gdt_descriptor]
    mov eax,cr0
    or eax,1
    mov cr0,eax
    jmp CODE_SEG:init_pm

[bits 32]
init_pm:
    mov ax,DATA_SEG
    mov ds,ax
    mov es,ax
    mov fs,ax
    mov gs,ax
    mov ss,ax

    mov ebp,0x90000
    mov esp,ebp

    jmp 0x7e00   ; 内核放在0x7E00！紧跟MBR(0x7c00‑0x7dff)之后
    jmp $

; -------- GDT --------
gdt_start:
gdt_null:
    dd 0x0
    dd 0x0
gdt_code:
    dw 0xffff
    dw 0
    db 0
    db 0b10011010
    db 0b11001111
    db 0
gdt_data:
    dw 0xffff
    dw 0
    db 0
    db 0b10010010
    db 0b11001111
    db 0
gdt_end:
gdt_descriptor:
    dw gdt_end - gdt_start -1
    dd gdt_start

CODE_SEG equ gdt_code - gdt_start
DATA_SEG equ gdt_data - gdt_start

MSG_BOOT db "MBR boot ok, entering protected mode...",0

times 510 - ($-$$) db 0
dw 0xaa55
