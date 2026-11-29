; =============================================================================
; 仅用于本地 QEMU 验证的 Multiboot v1 引导壳（不属于交付内核）
; -----------------------------------------------------------------------------
; QEMU 的 -kernel 只识别 Multiboot v1 + ELFCLASS32，而 Lunar 内核是
; Multiboot2 + ELF64。这里做一个最小壳：
;   1. 0x100000 处放 Multiboot v1 头，让 QEMU 认账
;   2. 壳代码位于 0x109100，把 EBX 指向伪造的 Multiboot2 信息结构
;   3. 帧缓冲标签指向 0x10000000（512MB RAM 内的普通内存），内核把它当显存
;   4. 跳回 0x100030，即 Lunar 内核真正的 _start
;
; 内存布局（文件偏移 / 地址）：
;   0x00000 / 0x100000  Multiboot v1 头（12 字节数据，不是可执行代码）
;   0x00030 / 0x100030  内核扁平镜像（已跳过原 0x30 字节 Multiboot2 头）
;   0x09000 / 0x109000  伪造的 Multiboot2 信息结构（48 字节，8 字节对齐）
;   0x09100 / 0x109100  壳代码入口（ELF 的 e_entry 必须指向这里）
;
; 为什么壳要放在 0x109000 之后：
;   内核内存镜像占 0x100000 ~ 0x108020（含 .bss 与内核栈），壳绝不能落进这个
;   区间，否则 (a) 会被壳自己的 .bss 清零逻辑抹掉；(b) 会覆盖内核代码。
;   同时 0x109000 在文件里是"填零区"，无论 QEMU 走 ELF 段加载还是裸镜像线性
;   加载，这段地址的内容都一致，不会出现"入口处是零字节"跑飞的情况。
;
; 之前踩过的两个坑（务必保留这些注释，避免再次踩坑）：
;   1. ELF 入口绝不能指向 0x100000 —— 那里是 Multiboot v1 头的魔数字节。
;   2. 入口偏移必须与 stub_main 的真实地址严格一致 —— 曾误写成 0x10040，
;      而 stub_main 实际在 0x10030，导致入口落在代码中间，内存读出来是零。
; =============================================================================

BITS 32
ORG 0x100000

mb1_header:
    dd 0x1BADB002                       ; Multiboot v1 魔数
    dd 0x00000003                       ; 标志：页对齐 + 内存信息
    dd -(0x1BADB002 + 0x00000003)       ; 校验和

    times 0x30 - ($ - $$) db 0x90       ; 填充到 0x30，使内核 _start 落在 0x100030

kernel_image:
    incbin "build/lunar.bin", 0x30      ; 内核扁平镜像（去掉原 Multiboot2 头）

    times 0x9000 - ($ - $$) db 0        ; 填零直到 0x9000，壳的数据从这里开始

; ---- 伪造的 Multiboot2 信息结构（地址 0x109000，布局与 kernel.c 一致） ----
mb2_info:
    dd 48                               ; total_size
    dd 0                                ; reserved
    dd 8                                ; 标签类型 8 = 帧缓冲信息
    dd 32                               ; 标签大小
    dq 0x10000000                       ; framebuffer_addr（RAM 内普通内存）
    dd 7680                             ; framebuffer_pitch = 1920 * 4
    dd 1920                             ; framebuffer_width
    dd 1080                             ; framebuffer_height
    db 32                               ; framebuffer_bpp
    db 1                                ; framebuffer_type = RGB 直接色
    dw 0                                ; reserved
    dd 0                                ; 结束标签 type = 0
    dd 8                                ; 结束标签 size

    times 0x9100 - ($ - $$) db 0        ; 填零直到 0x9100，代码入口从这里开始

stub_main:                              ; 地址 0x109100 = ELF 入口
    cld
    mov esp, 0x108FF0                   ; 临时栈：内核内存之上、壳数据之下的空隙

    ; ---- 清零内核 .bss（0x104000 ~ 0x108020）----
    ; QEMU 的 Multiboot v1 加载器只按 p_filesz 装载，不像 GRUB 那样依据
    ; p_memsz 自动清零 .bss，所以必须手工处理，否则 g_fb 初值是垃圾。
    mov edi, 0x104000
    xor eax, eax
    mov ecx, (0x108020 - 0x104000) / 4
    rep stosd

    call com1_init                      ; 打开 COM1，便于观察壳的实际行为

    mov esi, msg_ebx
    call puts
    mov eax, mb2_info
    call puthex
    mov esi, msg_total
    call puts
    mov eax, [mb2_info]
    call puthex
    mov esi, msg_type
    call puts
    mov eax, [mb2_info + 8]
    call puthex
    mov esi, msg_size
    call puts
    mov eax, [mb2_info + 12]
    call puthex
    mov esi, msg_crlf
    call puts

    mov ebx, mb2_info                   ; EBX = 伪造的 Multiboot2 信息结构
    jmp 0x100030                        ; 进入 Lunar 内核 _start

; -----------------------------------------------------------------------------
; 调试辅助：COM1 初始化与十六进制输出
; -----------------------------------------------------------------------------
com1_init:
    mov dx, 0x3FB
    mov al, 0x80                        ; LCR: DLAB=1
    out dx, al
    mov dx, 0x3F8
    mov al, 1                           ; DLL = 1
    out dx, al
    mov dx, 0x3F9
    xor al, al                          ; DLM = 0
    out dx, al
    mov dx, 0x3FB
    mov al, 3                           ; LCR: 8N1, DLAB=0
    out dx, al
    mov dx, 0x3FA
    mov al, 0xC7                        ; FCR
    out dx, al
    mov dx, 0x3FC
    mov al, 3                           ; MCR: DTR + RTS
    out dx, al
    ret

putc:
    push edx
    push eax
    mov dx, 0x3FD
.wait:
    in al, dx
    test al, 0x20                       ; LSR bit5 = THR 空
    jz .wait
    pop eax
    mov dx, 0x3F8
    out dx, al
    pop edx
    ret

puts:
    push eax
    push esi
.next:
    lodsb
    test al, al
    jz .done
    call putc
    jmp .next
.done:
    pop esi
    pop eax
    ret

puthex:
    push ebx
    push ecx
    push eax
    mov ebx, eax
    mov ecx, 8
.digit:
    rol ebx, 4
    mov eax, ebx
    and eax, 0xF
    cmp eax, 10
    jb .num
    add eax, 'a' - 10
    jmp .emit
.num:
    add eax, '0'
.emit:
    call putc
    loop .digit
    pop eax
    pop ecx
    pop ebx
    ret

msg_ebx:   db "stub: ebx=", 0
msg_total: db " total_size=", 0
msg_type:  db " tag_type=", 0
msg_size:  db " tag_size=", 0
msg_crlf:  db 13, 10, 0