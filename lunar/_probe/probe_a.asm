[bits 32]
[org 0x100000]

mb2_start:
    dd 0xE85250D6
    dd 0
    dd mb2_end - mb2_start
    dd -(0xE85250D6 + 0 + (mb2_end - mb2_start))
    dw 5
    dw 0
    dd 20
    dd 1920
    dd 1080
    dd 32
    dw 0
    dw 0
    dd 8
mb2_end:

_start:
    mov al, 'A'
    mov dx, 0x3F8
    out dx, al
.hang:
    hlt
    jmp .hang