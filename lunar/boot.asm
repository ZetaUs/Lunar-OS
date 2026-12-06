; =============================================================================
; Lunar 系统 —— Multiboot2 引导入口（32 位保护模式 -> 64 位长模式）
; -----------------------------------------------------------------------------
; 适用环境：GRUB 引导 + Multiboot2 规范 + x86-64 (GCC -m64 / NASM elf64)
;
; 本文件职责：
;   1. 在文件最前面放置合法的 Multiboot2 头（含帧缓冲与 ACPI 信息请求）
;   2. 在 32 位保护模式下手工构建 PML4 -> PDPT -> PD 四级分页恒等映射
;      （用 2MB 大页，覆盖 0 ~ 4GB，保证线性帧缓冲物理地址可直接访问）
;   3. 开启 PAE、设置 EFER MSR 的 LME 位、打开 CR0.PG 分页
;   4. 加载 64 位 GDT 并远跳转进入 64 位长模式
;   5. 设置 64 位栈，把 Multiboot2 信息结构地址传给 kernel.c 的 kmain
;
; 说明：本阶段绝不调用任何 BIOS 中断（int 10h / int 13h 等），
;       帧缓冲完全由 GRUB 按 Multiboot2 头中的请求预先设置好。
; =============================================================================

BITS 32

; -----------------------------------------------------------------------------
; 物理地址布局（全部位于 1MB 以下的低端内存，避开内核镜像与 GRUB 区域）
; -----------------------------------------------------------------------------
PML4_PHYS   equ 0x70000         ; 页映射级别 4 表（1 页 = 4KB）
PDPT_PHYS   equ 0x71000         ; 页目录指针表
PD_PHYS     equ 0x72000         ; 页目录（连续 4 个页，共 4 个 1GB 区间）
PT_TOTAL    equ 0x6000          ; 需要清零的页表总字节数（PML4+PDPT+4 个 PD）

; -----------------------------------------------------------------------------
; Multiboot2 头
;   字段：magic / architecture / header_length / checksum
;   标签 5：帧缓冲请求（宽高为 0 = 无偏好，由 GRUB 选择最高可用分辨率）
;   标签 1：请求 ACPI RSDP 信息；标签 0：结束标签
;   注意：该段必须位于 ELF 文件前 32768 字节内，且 8 字节对齐。
;   这里直接把头部放在 .text 段的最前面：链接后它紧跟在 ELF 头之后，
;   在原生 ELF64 与 PE 转换链路下都能落在文件前部，最稳妥。
; -----------------------------------------------------------------------------
SECTION .text
ALIGN 8
mb2_header_start:
    dd 0xE85250D6                                   ; Multiboot2 魔数
    dd 0                                            ; 架构：0 = i386 保护模式
    dd mb2_header_end - mb2_header_start            ; 头部长度
    dd 0x100000000 - (0xE85250D6 + 0 + (mb2_header_end - mb2_header_start))
                                                    ; 校验和：使四项之和为 0

    ; ---- 标签 5：帧缓冲请求（宽度/高度填 0 表示无偏好，GRUB 自动取最高分辨率） ----
    dw 5                                            ; 标签类型 = 5（帧缓冲）
    dw 0                                            ; 标志位：必须支持
    dd 20                                           ; 标签大小 = 20 字节
    dd 0                                            ; 期望宽度：0 = 无偏好（最高）
    dd 0                                            ; 期望高度：0 = 无偏好（最高）
    dd 32                                           ; 期望色深（32 位 BGRA）

    ; ---- 标签必须 8 字节对齐：上面标签长 20 字节，这里补 4 字节 ----
    align 8

    ; ---- 请求 Multiboot2 提供 ACPI RSDP，供内核执行标准 ACPI 电源操作 ----
    dw 1                                            ; 标签类型 = 1（信息请求）
    dw 1                                            ; 可选：无 ACPI 时允许继续启动
    dd 16                                           ; 大小 = 标签头 8 + 两个 u32 类型
    dd 14                                           ; ACPI RSDP（旧版）
    dd 15                                           ; ACPI RSDP（新版）
    align 8

    ; ---- 标签 0：结束标签 ----
    dw 0                                            ; 标签类型 = 0（结束）
    dw 0
    dd 8                                            ; 大小 = 8 字节
mb2_header_end:

; -----------------------------------------------------------------------------
; 32 位保护模式入口
;   GRUB 跳转到这里时：EAX = 0x36D76289（Multiboot2 启动魔数）
;                      EBX = Multiboot2 信息结构物理地址
; -----------------------------------------------------------------------------
SECTION .text
GLOBAL _start
EXTERN kmain

_start:
    cli                                             ; 关闭中断，避免切换过程中被打断
    mov esi, ebx                                    ; ESI 保存 Multiboot2 信息结构地址

    ; ---- 建立临时栈（64KB 栈空间位于内核 .bss，已被 GRUB 载入并清零） ----
    mov esp, stack_top

    ; ---- 清零页表区域：0x70000 ~ 0x76000 共 0x6000 字节 ----
    mov edi, PML4_PHYS
    xor eax, eax
    mov ecx, PT_TOTAL / 4
    rep stosd

    ; ---- PML4[0] 指向 PDPT（标志：P=1 存在, R/W=1 可写） ----
    mov eax, PDPT_PHYS | 0x3
    mov dword [PML4_PHYS + 0], eax
    mov dword [PML4_PHYS + 4], 0                    ; 高位地址为 0（4GB 以下）

    ; ---- PDPT[0..3] 分别指向 4 个页目录，覆盖 0 ~ 4GB 虚拟地址 ----
    mov eax, PD_PHYS + 0x0000 | 0x3
    mov dword [PDPT_PHYS + 0], eax
    mov eax, PD_PHYS + 0x1000 | 0x3
    mov dword [PDPT_PHYS + 8], eax
    mov eax, PD_PHYS + 0x2000 | 0x3
    mov dword [PDPT_PHYS + 16], eax
    mov eax, PD_PHYS + 0x3000 | 0x3
    mov dword [PDPT_PHYS + 24], eax

    ; ---- 填充 4 个页目录，共 2048 个 2MB 大页，形成恒等映射 ----
    ;      页目录项格式：bit0=P 存在, bit1=R/W 可写, bit7=PS 大页, 高位为物理地址
    mov edi, PD_PHYS
    mov eax, 0x83                                   ; 物理地址 0x000000 | P|R/W|PS
    mov ecx, 2048                                   ; 2048 * 2MB = 4GB
.fill_pd:
    mov dword [edi + 0], eax
    mov dword [edi + 4], 0
    add eax, 0x200000                               ; 下一页物理地址 +2MB
    add edi, 8
    dec ecx
    jnz .fill_pd

    ; ---- 开启 PAE（CR4.PAE = bit 5） ----
    mov eax, cr4
    or eax, 1 << 5
    mov cr4, eax

    ; ---- 设置 EFER MSR（0xC0000080）的 LME 位（bit 8），允许长模式 ----
    mov ecx, 0xC0000080
    rdmsr
    or eax, 1 << 8
    wrmsr

    ; ---- CR3 指向 PML4，激活新的四级页表 ----
    mov eax, PML4_PHYS
    mov cr3, eax

    ; ---- 打开 CR0.PG（bit 31 分页）与 CR0.PE（bit 0 保护模式） ----
    ;      此时 CPU 进入兼容模式（compatibility mode），仍需远跳转才真正进入 64 位
    mov eax, cr0
    or eax, 0x80000001
    mov cr0, eax

    ; ---- 加载 64 位 GDT ----
    lgdt [gdt64_pointer]

    ; ---- 远跳转：CS 载入 64 位代码段描述符，CPU 正式进入 64 位长模式 ----
    jmp 0x08:long_mode_entry

; -----------------------------------------------------------------------------
; 64 位长模式入口
; -----------------------------------------------------------------------------
BITS 64
long_mode_entry:
    mov ax, 0x10                                    ; 数据段选择子（GDT 第 3 项）
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    mov rsp, stack_top                              ; 重设 64 位栈指针

    ; ---- 传参：Multiboot2 信息结构地址作为 kmain 的第 1 个参数 ----
    ; 同时写入 RDI 与 RCX，兼容两种 x86-64 调用约定：
    ;   System V（Linux / Ubuntu 的 gcc）：第 1 个参数放 RDI
    ;   Microsoft x64（MinGW-w64 gcc）：第 1 个参数放 RCX
    ; 只写 RDI 时，用 MinGW 编译出的内核会去 RCX 取参数，拿到的会是之前
    ; rdmsr 留下的 0xC0000080，从而读到一个非法的信息结构指针。
    mov rdi, rsi                                    ; System V 约定
    mov rcx, rsi                                    ; Microsoft x64 约定
    xor rbp, rbp                                    ; 清空帧指针，便于回溯
    call kmain                                      ; 进入 C 语言内核主函数

.hang:
    cli
    hlt                                             ; kmain 返回则停机（正常情况下不会返回）
    jmp .hang

; -----------------------------------------------------------------------------
; 64 位 GDT（在 32 位模式下用 6 字节伪描述符加载即可，基址位于 4GB 以下）
; -----------------------------------------------------------------------------
SECTION .data
ALIGN 8
gdt64:
    dq 0x0000000000000000                           ; 第 0 项：空描述符
    ; 第 1 项：64 位代码段（base=0, limit=0xFFFFF, G=1, L=1, P=1, DPL=0, S=1, type=1010）
    dq 0x00AF9A000000FFFF
    ; 第 2 项：数据段（base=0, limit=0xFFFFF, G=1, D/B=1, P=1, DPL=0, S=1, type=0010）
    dq 0x00CF92000000FFFF
gdt64_end:

gdt64_pointer:
    dw gdt64_end - gdt64 - 1                        ; GDT 界限
    dq gdt64                                        ; GDT 线性基址

; -----------------------------------------------------------------------------
; 内核栈（16KB），放在 .bss 段内，GRUB 载入镜像时会将其清零
; -----------------------------------------------------------------------------
SECTION .bss
ALIGN 16
stack_bottom:
    resb 16384
stack_top: