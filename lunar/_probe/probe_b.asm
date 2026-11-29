[bits 32]
[org 0x100000]

MB_MAGIC  equ 0x1BADB002
MB_FLAGS  equ 0x00000003
MB_CHECK  equ -(MB_MAGIC + MB_FLAGS)

COM1 equ 0x3F8

align 8
mb_header:
    dd MB_MAGIC
    dd MB_FLAGS
    dd MB_CHECK
    dd 0
    dd 1920
    dd 1080
    dd 32

_start:
    mov esp, 0x90000
    mov ebp, ebx

    mov eax, 0x2BADB002
    cmp eax, [esp]
    mov eax, [ebp + 0]
    call print_hex
    mov al, ' '
    call print_ch

    mov eax, [ebp + 88]
    call print_hex
    mov al, ' '
    call print_ch
    mov eax, [ebp + 92]
    call print_hex
    mov al, ' '
    call print_ch

    mov eax, [ebp + 96]
    call print_hex
    mov al, ' '
    call print_ch
    mov eax, [ebp + 100]
    call print_hex
    mov al, ' '
    call print_ch
    mov eax, [ebp + 104]
    call print_hex
    mov al, ' '
    call print_ch
    movzx eax, byte [ebp + 108]
    call print_hex
    mov al, ' '
    call print_ch
    movzx eax, byte [ebp + 109]
    call print_hex

    mov al, 10
    call print_ch
    mov al, 13
    call print_ch
.hang:
    cli
    hlt
    jmp .hang

print_ch:
    push eax
    push edx
    mov dx, COM1 + 5
.wait:
    in al, dx
    test al, 0x20
    jz .wait
    pop edx
    pop eax
    mov dx, COM1
    out dx, al
    ret

print_hex:
    push eax
    push ecx
    push edx
    mov ecx, 8
.loop:
    rol eax, 4
    mov edx, eax
    and edx, 0x0F
    cmp edx, 10
    jb .digit
    add edx, 'a' - 10 - '0'
.digit:
    add edx, '0'
    push eax
    mov eax, edx
    call print_ch
    pop eax
    dec ecx
    jnz .loop
    pop edx
    pop ecx
    pop eax
    ret