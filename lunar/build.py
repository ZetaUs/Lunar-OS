#!/usr/bin/env python3
# =============================================================================
# Lunar 系统 —— 构建脚本
# -----------------------------------------------------------------------------
# 一条命令完成：汇编 boot.asm -> 编译 kernel.c -> 链接 -> 生成可被 GRUB 引导的
# Multiboot2 内核镜像 build/lunar.elf
#
# 用法：
#   python build.py            # 自动识别当前平台
#   python build.py clean      # 只清理 build 目录
#
# 两条工具链路线：
#   Linux / Ubuntu：系统自带 gcc + ld(-m elf_x86_64) 可直接产出原生 ELF64，
#                   ld 直接读取 kernel.ld，一步到位。
#   Windows       ：本机只有 TDM-GCC(Binutils 2.24)，其 ld 仅支持 i386pep/i386pe，
#                   无法产出 ELF64。因此先链接成 PE，再用 objcopy 导出扁平
#                   二进制，最后由本脚本按 PE 段表信息手工封装一个合法的
#                   ELF64 可执行文件（ELF64 + EM_X86_64 + 单个 PT_LOAD）。
#
# 为什么不能直接用 objcopy -O elf64-x86-64 把 PE 转成 ELF64：
#   转换结果里 PT_LOAD 的 p_offset = 0，ELF 文件头本身会被当作内核载荷
#   加载到虚拟地址 0，段布局错误，GRUB 无法正确引导。所以这里改为
#   「扁平镜像 + 手工 ELF 容器」，段偏移可控，Multiboot2 头稳定落在文件
#   偏移 0x1000（远小于 GRUB 要求的 32768 字节上限）。
# =============================================================================

import os
import shutil
import struct
import subprocess
import sys

# -----------------------------------------------------------------------------
# 0. 路径与常量
# -----------------------------------------------------------------------------
ROOT = os.path.dirname(os.path.abspath(__file__))
BUILD_DIR = os.path.abspath(os.environ.get(
    "LUNAR_BUILD_DIR", os.path.join(ROOT, "build")))

BOOT_ASM = os.path.join(ROOT, "boot.asm")
KERNEL_C = os.path.join(ROOT, "kernel.c")
NETWORK_C = os.path.join(ROOT, "net_e1000.c")
AUDIO_C = os.path.join(ROOT, "audio_hda.c")
ATA_C = os.path.join(ROOT, "ata.c")
AHCI_C = os.path.join(ROOT, "ahci.c")
STORAGE_C = os.path.join(ROOT, "storage.c")
LINKER_SCRIPT = os.path.join(ROOT, "kernel.ld")
FONT_GENERATOR = os.path.join(ROOT, "tools", "gen_hzk_font.py")
LOGIN_ICON_GENERATOR = os.path.join(ROOT, "tools", "gen_login_icons.py")
WALLPAPER_GENERATOR = os.path.join(ROOT, "tools", "gen_wallpaper.py")

BOOT_OBJ = os.path.join(BUILD_DIR, "boot.o")
KERNEL_OBJ = os.path.join(BUILD_DIR, "kernel.o")
NETWORK_OBJ = os.path.join(BUILD_DIR, "net_e1000.o")
AUDIO_OBJ = os.path.join(BUILD_DIR, "audio_hda.o")
ATA_OBJ = os.path.join(BUILD_DIR, "ata.o")
AHCI_OBJ = os.path.join(BUILD_DIR, "ahci.o")
STORAGE_OBJ = os.path.join(BUILD_DIR, "storage.o")
WALLPAPER_ASM = os.path.join(BUILD_DIR, "wallpaper_data.asm")
WALLPAPER_OBJ = os.path.join(BUILD_DIR, "wallpaper.o")
PE_IMAGE = os.path.join(BUILD_DIR, "lunar.pe")
FLAT_BIN = os.path.join(BUILD_DIR, "lunar.bin")
OUT_ELF = os.path.join(BUILD_DIR, "lunar.elf")

LOAD_BASE = 0x100000          # 内核载入基址（与 kernel.ld 中 . = 0x100000 一致）
MB2_MAGIC = 0xE85250D6        # Multiboot2 头魔数
MB2_SEARCH_LIMIT = 32768      # GRUB 只在文件前 32768 字节内搜索 Multiboot 头
ELF_HEADER_OFFSET = 0x1000    # 扁平镜像在 ELF 文件中的起始偏移（4KB 对齐）
SHDR_OFFSET = 0x800           # 最小节头表的位置（落在文件头与载荷之间的填充区）

# Windows 平台工具链位置：
#   优先环境变量 LUNAR_WIN_TOOLCHAIN / LUNAR_WIN_NASM；
#   否则按脚本位置自动推导——Program 目录与 lunar 同级（项目根/Program）；
#   再不行就在若干候选位置里找第一个真实存在的。
def _pick_existing(candidates):
    for path in candidates:
        if path and os.path.exists(path):
            return path
    return candidates[0] if candidates else ""


_PROJECT_ROOT = os.path.dirname(ROOT)
_TOOLCHAIN_CANDIDATES = [
    os.environ.get("LUNAR_WIN_TOOLCHAIN", ""),
    os.path.join(_PROJECT_ROOT, "Program", "MinGW64", "bin"),
    os.path.join(_PROJECT_ROOT, "Program", "mingw64", "bin"),
    r"C:\TDM-GCC-64\bin",
    r"C:\mingw64\bin",
]
_NASM_CANDIDATES = [
    os.environ.get("LUNAR_WIN_NASM", ""),
    os.path.join(_PROJECT_ROOT, "Program", "NASM", "nasm.exe"),
    os.path.join(_PROJECT_ROOT, "Program", "nasm", "nasm.exe"),
    r"C:\NASM\nasm.exe",
]
WIN_TOOLCHAIN = _pick_existing(_TOOLCHAIN_CANDIDATES)
WIN_NASM = _pick_existing(_NASM_CANDIDATES)

# -----------------------------------------------------------------------------
# 1. 编译参数
#    -ffreestanding        : 声明不依赖宿主环境的 C 运行时
#    -fno-stack-protector  : 去掉对 __stack_chk_fail 的依赖（裸机没有 libc）
#    -fno-pic / -fno-pie   : 生成绝对寻址代码，链接到固定基址 0x100000
#    -mno-red-zone         : 64 位 SysV 红区会被中断打断，内核中必须禁用
#    -mno-mmx/-mno-sse*    : 内核不做 FPU/SSE 上下文保存，禁止编译器使用
#    -fno-asynchronous-unwind-tables / -fno-unwind-tables : 不生成 .eh_frame
# -----------------------------------------------------------------------------
CFLAGS = [
    "-m64",
    "-ffreestanding",
    "-fno-stack-protector",
    "-fno-pic",
    "-fno-pie",
    "-mno-red-zone",
    "-mno-mmx",
    "-mno-sse",
    "-mno-sse2",
    "-mno-80387",
    "-fno-asynchronous-unwind-tables",
    "-fno-unwind-tables",
    "-fno-exceptions",
    "-O2",
    "-Wall",
    "-Wextra",
    "-c",
]


def log(msg):
    print("[build] " + msg)


def fail(msg):
    print("[build][错误] " + msg)
    sys.exit(1)


def run(cmd, env=None):
    """执行外部命令，失败时直接终止构建并打印完整命令，便于排查。"""
    printable = " ".join(cmd)
    log("执行: " + printable)
    result = subprocess.run(cmd, env=env)
    if result.returncode != 0:
        fail("命令失败（退出码 %d）: %s" % (result.returncode, printable))


def which(name, fallback=None):
    """在 PATH 中查找可执行文件，找不到则回退到给定路径。"""
    found = shutil.which(name)
    if found:
        return found
    if fallback and os.path.exists(fallback):
        return fallback
    fail("找不到工具: %s（可用环境变量指定路径）" % name)


def verify_mb2_header(payload, where):
    """校验 Multiboot2 头：魔数、长度、校验和、帧缓冲标签。

    Multiboot2 规定头四个 32 位字段之和必须为 0（32 位溢出），
    这是 GRUB 判定「这是不是合法 Multiboot2 镜像」的唯一依据。
    这里在构建期就检查，避免烧到 QEMU/真机才发现引导失败。
    """
    magic, arch, length, checksum = struct.unpack_from("<IIII", payload, 0)

    if magic != MB2_MAGIC:
        fail("%s: 头部魔数错误 0x%08x" % (where, magic))
    if arch != 0:
        fail("%s: 架构字段应为 0（i386 保护模式），实际 %d" % (where, arch))

    total = (magic + arch + length + checksum) & 0xFFFFFFFF
    if total != 0:
        fail("%s: Multiboot2 校验和不为 0（实际 0x%08x）" % (where, total))
    if length > 512 or length < 16:
        fail("%s: 头部长度异常 %d" % (where, length))

    # 逐条遍历标签，确认帧缓冲请求标签（type=5）确实存在
    # 注意：引导头里的标签头是 u16 type + u16 flags + u32 size（共 8 字节），
    #       与 Multiboot2 信息结构里「u32 type + u32 size」的标签头不同。
    pos = 16
    has_framebuffer = False
    while pos + 8 <= length:
        tag_type, tag_flags, tag_size = struct.unpack_from("<HHI", payload, pos)
        if tag_type == 0:
            break
        if tag_size < 8:
            fail("%s: 标签大小非法 %d" % (where, tag_size))
        if tag_type == 5:
            has_framebuffer = True
            # 帧缓冲请求标签固定 20 字节：type(2)+flags(2)+size(4)+宽(4)+高(4)+色深(4)
            if tag_size != 20:
                fail("%s: 帧缓冲标签大小应为 20，实际 %d" % (where, tag_size))
            width, height, depth = struct.unpack_from("<III", payload, pos + 8)
            log("%s: 帧缓冲请求 %dx%dx%d" % (where, width, height, depth))
        pos += (tag_size + 7) & ~7

    if not has_framebuffer:
        fail("%s: 缺少帧缓冲请求标签（type=5）" % where)

    log("%s: Multiboot2 头校验通过（长度 %d，含帧缓冲请求）" % (where, length))


# -----------------------------------------------------------------------------
# 2. PE 段表解析
#    目的：拿到链接后的真实布局，包括
#      - 入口地址（ImageBase + AddressOfEntryPoint）
#      - 镜像最高虚拟地址（含 .bss），用于 ELF 的 p_memsz
# -----------------------------------------------------------------------------
def parse_pe(path):
    data = open(path, "rb").read()
    if data[:2] != b"MZ":
        fail("不是合法的 PE 文件: " + path)

    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if data[e_lfanew:e_lfanew + 4] != b"PE\0\0":
        fail("PE 签名缺失: " + path)

    coff = e_lfanew + 4
    num_sections = struct.unpack_from("<H", data, coff + 2)[0]
    opt_size = struct.unpack_from("<H", data, coff + 16)[0]

    opt = coff + 20
    magic = struct.unpack_from("<H", data, opt)[0]
    if magic != 0x20B:                      # 0x20B = PE32+（64 位）
        fail("不是 PE32+ 镜像（magic=0x%x）" % magic)

    entry_rva = struct.unpack_from("<I", data, opt + 16)[0]
    image_base = struct.unpack_from("<Q", data, opt + 24)[0]

    sections = []
    section_table = opt + opt_size
    top = 0
    for i in range(num_sections):
        off = section_table + i * 40
        name = data[off:off + 8].rstrip(b"\0").decode("ascii", "replace")
        vsize = struct.unpack_from("<I", data, off + 8)[0]
        vaddr = struct.unpack_from("<I", data, off + 12)[0]
        raw_size = struct.unpack_from("<I", data, off + 16)[0]
        end = vaddr + max(vsize, raw_size)
        top = max(top, end)
        sections.append((name, vaddr, vsize, raw_size))

    entry = image_base + entry_rva
    return entry, image_base, sections, top


# -----------------------------------------------------------------------------
# 3. 手工封装 ELF64 可执行文件
#    文件结构：ELF 头 + 1 个程序头 + 填充到 0x1000 + 扁平镜像
#    程序头：单个 PT_LOAD，把扁平镜像整体加载到 LOAD_BASE
#            p_filesz = 镜像文件长度，p_memsz = 含 .bss 的最高地址 - LOAD_BASE
#            GRUB 会把 filesz 之后到 memsz 之间的区域清零，因此内核栈（.bss）
#            在进入 kmain 前一定已经是 0。
# -----------------------------------------------------------------------------
def wrap_elf64(flat_path, out_path, entry, mem_end):
    binary = open(flat_path, "rb").read()
    filesz = len(binary)
    memsz = mem_end - LOAD_BASE

    if filesz > memsz:
        fail("扁平镜像(%d) 大于内存镜像(%d)" % (filesz, memsz))

    # 3.1 关键校验：Multiboot2 头必须在扁平镜像最前面，且在文件前 32KB 内
    magic = struct.unpack_from("<I", binary, 0)[0]
    if magic != MB2_MAGIC:
        fail("扁平镜像开头不是 Multiboot2 魔数（实际 0x%08x）" % magic)
    verify_mb2_header(binary, "扁平镜像")

    # 3.2 ELF64 文件头
    #
    # e_shoff / e_shnum 不能同时为 0：
    #   ELF 规范里 e_shnum = 0 表示「没有节头表」，但 GRUB 的
    #   grub_multiboot_elf_get_shnum()（grub-core/kern/elfXX.c）把
    #   e_shnum == SHN_UNDEF(0) 当作「扩展编号」，此时会强制读取
    #   e_shoff 指向的 0 号节头，若 e_shoff 也是 0 就直接报错
    #   "invalid section header table offset in e_shoff."。
    #   因此这里放一个最小的节头表：只有 1 个 SHT_NULL 节头（全 0），
    #   它位于文件头与载荷之间的填充区（偏移 0x800），不改变文件大小，
    #   GRUB 遍历时看到 sh_addr == 0 且 sh_size == 0 会直接跳过。
    ident = b"\x7fELF" + bytes([2, 1, 1, 0]) + b"\0" * 8   # ELFCLASS64 / LSB / SysV
    ehdr = struct.pack(
        "<16sHHIQQQIHHHHHH",
        ident,
        2,                                  # e_type = ET_EXEC
        62,                                 # e_machine = EM_X86_64
        1,                                  # e_version
        entry,                              # e_entry
        64,                                 # e_phoff（紧跟文件头）
        SHDR_OFFSET,                        # e_shoff（最小节头表位置）
        0,                                  # e_flags
        64,                                 # e_ehsize
        56,                                 # e_phentsize
        1,                                  # e_phnum
        64,                                 # e_shentsize（Elf64_Shdr 固定 64 字节）
        1,                                  # e_shnum（1 个 SHT_NULL 节头）
        0,                                  # e_shstrndx（无节名字符串表）
    )

    # 3.3 程序头：PT_LOAD，可读可写可执行
    phdr = struct.pack(
        "<IIQQQQQQ",
        1,                                  # p_type = PT_LOAD
        7,                                  # p_flags = R|W|X
        ELF_HEADER_OFFSET,                  # p_offset
        LOAD_BASE,                          # p_vaddr
        LOAD_BASE,                          # p_paddr
        filesz,                             # p_filesz
        memsz,                              # p_memsz（含 .bss）
        0x1000,                             # p_align
    )

    payload = bytearray(ehdr + phdr)
    if len(payload) > SHDR_OFFSET:
        fail("ELF 头超出预留空间")

    # 3.4 最小节头表：1 个 Elf64_Shdr（64 字节，全 0 即 SHT_NULL）
    #     显式写 0 是为了让文件结构自解释；这些字节本来就在填充区里，
    #     写 0 不会改变文件大小，也不影响 PT_LOAD 段内容。
    payload += b"\0" * (SHDR_OFFSET - len(payload))
    payload += b"\0" * 64                      # SHT_NULL 节头
    payload += b"\0" * (ELF_HEADER_OFFSET - len(payload))
    payload += binary

    open(out_path, "wb").write(payload)

    # 3.5 输出构建摘要
    log("ELF64 封装完成: %s" % out_path)
    log("  入口地址 : 0x%x" % entry)
    log("  文件偏移 : 0x%x（Multiboot2 头在此处，上限 0x%x）"
        % (ELF_HEADER_OFFSET, MB2_SEARCH_LIMIT))
    log("  文件大小 : %d 字节（载荷 %d）" % (len(payload), filesz))
    log("  内存镜像 : 0x%x ~ 0x%x（%d 字节，含 .bss/内核栈）"
        % (LOAD_BASE, mem_end, memsz))

    if ELF_HEADER_OFFSET >= MB2_SEARCH_LIMIT:
        fail("Multiboot2 头超出 GRUB 搜索范围")


# -----------------------------------------------------------------------------
# 4. Linux / Ubuntu 构建路径
#    系统 ld 支持 -m elf_x86_64，直接读取 kernel.ld 产出原生 ELF64，
#    不需要手工封装。
# -----------------------------------------------------------------------------
def build_linux():
    run([sys.executable, FONT_GENERATOR])
    run([sys.executable, LOGIN_ICON_GENERATOR])
    run([sys.executable, WALLPAPER_GENERATOR])
    nasm = which("nasm")
    gcc = which("gcc")
    ld = which("ld")

    run([nasm, "-f", "elf64", BOOT_ASM, "-o", BOOT_OBJ])
    run([nasm, "-f", "elf64", WALLPAPER_ASM, "-o", WALLPAPER_OBJ])
    run([gcc] + CFLAGS + [KERNEL_C, "-o", KERNEL_OBJ])
    run([gcc] + CFLAGS + [NETWORK_C, "-o", NETWORK_OBJ])
    run([gcc] + CFLAGS + [AUDIO_C, "-o", AUDIO_OBJ])
    run([gcc] + CFLAGS + [ATA_C, "-o", ATA_OBJ])
    run([gcc] + CFLAGS + [AHCI_C, "-o", AHCI_OBJ])
    run([gcc] + CFLAGS + [STORAGE_C, "-o", STORAGE_OBJ])

    # -z max-page-size=0x1000 必须显式指定：
    #   Ubuntu 的 ld 默认 max-page-size 为 2MB，会把第一个 PT_LOAD 的文件偏移
    #   推到 0x200000，Multiboot2 头就落到文件 2MB 处，超出 GRUB 只搜索前
    #   32768 字节的限制，导致 GRUB 报 "no multiboot header found"。
    run([ld, "-m", "elf_x86_64", "-z", "max-page-size=0x1000",
         "-T", LINKER_SCRIPT, "-o", OUT_ELF,
         BOOT_OBJ, KERNEL_OBJ, NETWORK_OBJ, AUDIO_OBJ,
         ATA_OBJ, AHCI_OBJ, STORAGE_OBJ, WALLPAPER_OBJ])

    data = open(OUT_ELF, "rb").read()
    log("原生 ELF64 生成完成: %s" % OUT_ELF)
    log("  文件大小 : %d 字节" % len(data))

    # ---- 校验 ELF64 头：类别/机器/入口，避免链出 32 位或错误架构的镜像 ----
    if data[:4] != b"\x7fELF":
        fail("生成的文件不是 ELF")
    if data[4] != 2:
        fail("ELF 类别不是 ELFCLASS64（当前 %d）" % data[4])
    if data[5] != 1:
        fail("ELF 字节序不是小端（当前 %d）" % data[5])
    machine = struct.unpack("<H", data[18:20])[0]
    if machine != 62:
        fail("ELF 机器类型不是 EM_X86_64（当前 %d）" % machine)
    entry = struct.unpack("<Q", data[24:32])[0]
    if entry < LOAD_BASE:
        fail("入口地址 0x%x 低于载入基址 0x%x" % (entry, LOAD_BASE))
    log("  入口地址 : 0x%x" % entry)

    # kernel.ld 把 .text 放在最前，Multiboot2 头理论上就在段起点，
    # 这里再扫一遍文件前 32KB，确认魔数确实落在 GRUB 可搜索范围内。
    index = data.find(struct.pack("<I", MB2_MAGIC), 0, MB2_SEARCH_LIMIT)
    if index < 0:
        fail("文件前 32KB 内未找到 Multiboot2 魔数，GRUB 将拒绝引导")
    log("  Multiboot2 头文件偏移: 0x%x" % index)
    verify_mb2_header(data[index:], "ELF64 镜像")


# -----------------------------------------------------------------------------
# 5. Windows 构建路径（PE -> 扁平二进制 -> 手工 ELF64 容器）
# -----------------------------------------------------------------------------
def build_windows():
    run([sys.executable, FONT_GENERATOR])
    run([sys.executable, LOGIN_ICON_GENERATOR])
    run([sys.executable, WALLPAPER_GENERATOR])
    # GCC 通过 PATH 查找 cc1.exe 等内部组件，必须把工具链 bin 目录加入 PATH；
    # 提前加入也能让 which() 直接命中工具链内的 gcc/ld/objcopy
    env = dict(os.environ)
    env["PATH"] = WIN_TOOLCHAIN + os.pathsep + env.get("PATH", "")

    nasm = which("nasm", WIN_NASM)
    gcc = which("x86_64-w64-mingw32-gcc.exe",
                os.path.join(WIN_TOOLCHAIN, "x86_64-w64-mingw32-gcc.exe"))
    ld = which("x86_64-w64-mingw32-ld.exe",
               os.path.join(WIN_TOOLCHAIN, "ld.exe"))
    objcopy = which("x86_64-w64-mingw32-objcopy.exe",
                    os.path.join(WIN_TOOLCHAIN, "objcopy.exe"))

    run([nasm, "-f", "elf64", BOOT_ASM, "-o", BOOT_OBJ])
    run([nasm, "-f", "elf64", WALLPAPER_ASM, "-o", WALLPAPER_OBJ])
    run([gcc] + CFLAGS + [KERNEL_C, "-o", KERNEL_OBJ], env=env)
    run([gcc] + CFLAGS + [NETWORK_C, "-o", NETWORK_OBJ], env=env)
    run([gcc] + CFLAGS + [AUDIO_C, "-o", AUDIO_OBJ], env=env)
    run([gcc] + CFLAGS + [ATA_C, "-o", ATA_OBJ], env=env)
    run([gcc] + CFLAGS + [AHCI_C, "-o", AHCI_OBJ], env=env)
    run([gcc] + CFLAGS + [STORAGE_C, "-o", STORAGE_OBJ], env=env)

    # ld 只能产出 PE；--image-base 0x0 让段地址直接等于 kernel.ld 里的绝对地址
    run([ld, "-m", "i386pep", "--image-base", "0x0", "-T", LINKER_SCRIPT,
         "-e", "_start", "-o", PE_IMAGE,
         BOOT_OBJ, KERNEL_OBJ, NETWORK_OBJ, AUDIO_OBJ,
         ATA_OBJ, AHCI_OBJ, STORAGE_OBJ, WALLPAPER_OBJ])

    # 取扁平镜像：各段按虚拟地址顺序拼接，.bss 无文件内容（由 ELF 的 p_memsz 兜底）
    run([objcopy, "-O", "binary", PE_IMAGE, FLAT_BIN])

    entry, image_base, sections, mem_end = parse_pe(PE_IMAGE)

    log("PE 段布局：")
    for name, vaddr, vsize, raw_size in sections:
        log("  %-10s vaddr=0x%08x vsize=0x%06x raw=0x%06x"
            % (name, vaddr, vsize, raw_size))
    log("镜像基址=0x%x 入口=0x%x 最高地址=0x%x"
        % (image_base, entry, mem_end))

    if entry < LOAD_BASE:
        fail("入口地址 0x%x 低于载入基址 0x%x" % (entry, LOAD_BASE))

    wrap_elf64(FLAT_BIN, OUT_ELF, entry, mem_end)


# -----------------------------------------------------------------------------
# 6. 入口
# -----------------------------------------------------------------------------
def clean():
    for path in (BOOT_OBJ, KERNEL_OBJ, NETWORK_OBJ, AUDIO_OBJ, ATA_OBJ,
                 AHCI_OBJ, STORAGE_OBJ, WALLPAPER_OBJ,
                 WALLPAPER_ASM,
                 os.path.join(BUILD_DIR, "wallpaper.rgb565"),
                 PE_IMAGE, FLAT_BIN, OUT_ELF):
        if os.path.exists(path):
            os.remove(path)
            log("删除 " + path)


def main():
    if len(sys.argv) > 1 and sys.argv[1] == "clean":
        clean()
        return

    if not os.path.isdir(BUILD_DIR):
        os.makedirs(BUILD_DIR)

    log("Lunar 系统构建开始，平台: " + sys.platform)
    if os.name == "nt":
        build_windows()
    else:
        build_linux()

    log("构建结束：%s" % OUT_ELF)


if __name__ == "__main__":
    main()