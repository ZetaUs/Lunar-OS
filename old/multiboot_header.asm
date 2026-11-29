[bits 32]
MULTIBOOT_MAGIC    equ 0x1BADB002
MULTIBOOT_FLAGS    equ 0
MULTIBOOT_CHECKSUM equ -(MULTIBOOT_MAGIC + MULTIBOOT_FLAGS)

extern kernel_main   ; 声明：该符号在外部(C文件)，汇编不用找

section .multiboot
dd MULTIBOOT_MAGIC
dd MULTIBOOT_FLAGS
dd MULTIBOOT_CHECKSUM

section .bss
align 16
stack_bottom:
resb 16384
stack_top:

section .text
global _start
_start:
    mov esp, stack_top
    call kernel_main

.hang_loop:
    cli
    hlt
    jmp .hang_loop
