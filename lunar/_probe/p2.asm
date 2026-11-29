[bits 32]
[section .text]
align 8
mb2_start:
    dd 0xE85250D6
    dd 0
    dd mb2_end - mb2_start
    dd -(0xE85250D6 + 0 + (mb2_end - mb2_start))
    dw 0
    dw 0
    dd 8
mb2_end:
global _start
_start:
    mov al, 'Q'
    mov dx, 0x3F8
    out dx, al
    mov al, 0x10
    mov dx, 0x501
    out dx, al
.h:
    hlt
    jmp .h