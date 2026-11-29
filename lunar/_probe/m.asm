[bits 32]
[section .text]
global _start
extern kmain

_start:
    mov esp, 0x90000
    mov al, 'S'
    mov dx, 0x3F8
    out dx, al
    call kmain
.hang:
    hlt
    jmp .hang