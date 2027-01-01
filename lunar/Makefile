# =============================================================================
# Lunar 系统 —— 64 位 Multiboot2 内核构建
# -----------------------------------------------------------------------------
# 用法（Ubuntu / Linux）：
#   make            构建 build/lunar.elf（并校验 Multiboot2 头）
#   make check      只校验 Multiboot2 头的位置与校验和
#   make iso        生成可被 GRUB 引导的 build/lunar.iso
#   make run        用 QEMU 启动 ISO，并以 e1000 + user-mode NAT 提供网络
#   make clean      清理 build 目录
#
# 两条工具链路线：
#   Linux / Ubuntu：系统自带 gcc + ld(-m elf_x86_64) 可直接产出原生 ELF64，
#                   ld 直接读取 kernel.ld，一步到位。
#   Windows       ：MinGW 的 ld 仅支持 i386pep，无法产出 ELF64。这里把构建
#                   转交给 build.py（PE -> 扁平镜像 -> 手工 ELF64 容器）。
# =============================================================================

# 注意：AS / CC / LD 在 make 里有内置默认值（as / cc / ld），
# 因此不能用 ?= 赋值（?= 在变量已定义时不生效，AS 会停留在内置的 as，
# 而 gas 无法汇编 nasm 语法）。这里用 := 直接赋值；命令行传参
# （如 make AS=nasm）优先级高于 Makefile 赋值，仍可覆盖。
AS       := nasm
CC       := gcc
LD       := ld
QEMU     ?= qemu-system-x86_64
GRUB_MK  ?= grub-mkrescue

BUILD    := build
ELF      := $(BUILD)/lunar.elf
ISO      := $(BUILD)/lunar.iso

BOOT_SRC := boot.asm
KERN_SRC := kernel.c
NET_SRC := net_e1000.c
AUDIO_SRC := audio_hda.c
ATA_SRC := ata.c
AHCI_SRC := ahci.c
STORAGE_SRC := storage.c
LDS      := kernel.ld
FONT_HEADER := hzk_font.h
LOGIN_ICON_HEADER := login_icons.h
NET_HEADER := net_e1000.h
AUDIO_HEADER := audio_hda.h
WALLPAPER_ASM := $(BUILD)/wallpaper_data.asm
WALLPAPER_BIN := $(BUILD)/wallpaper.rgb565

BOOT_OBJ := $(BUILD)/boot.o
KERN_OBJ := $(BUILD)/kernel.o
NET_OBJ := $(BUILD)/net_e1000.o
AUDIO_OBJ := $(BUILD)/audio_hda.o
ATA_OBJ := $(BUILD)/ata.o
AHCI_OBJ := $(BUILD)/ahci.o
STORAGE_OBJ := $(BUILD)/storage.o
WALLPAPER_OBJ := $(BUILD)/wallpaper.o

# 与 build.py 中的 CFLAGS 保持一致：
#   -ffreestanding        不依赖宿主 C 运行时
#   -fno-stack-protector  去掉对 __stack_chk_fail 的依赖（裸机没有 libc）
#   -fno-pic / -fno-pie   生成绝对寻址代码，链接到固定基址 0x100000
#   -mno-red-zone         64 位红区会被中断破坏，内核中必须禁用
#   -mno-mmx/-mno-sse*    内核不做 FPU/SSE 上下文保存，禁止编译器使用
#   -fno-*-unwind-tables  不生成 .eh_frame
CFLAGS := -m64 -ffreestanding -fno-stack-protector -fno-pic -fno-pie \
          -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mno-80387 \
          -fno-asynchronous-unwind-tables -fno-unwind-tables \
          -fno-exceptions -O2 -Wall -Wextra

# -z max-page-size=0x1000 不可省略：Ubuntu 的 ld 默认 max-page-size 为 2MB，
# 会把第一个 PT_LOAD 的文件偏移推到 0x200000，Multiboot2 头就落到文件 2MB 处，
# 超出 GRUB 只搜索前 32768 字节的限制，导致 "no multiboot header found"。
LDFLAGS := -m elf_x86_64 -z max-page-size=0x1000 -T $(LDS)

.PHONY: all check iso run clean

# -----------------------------------------------------------------------------
# Windows：转交给 build.py（本机 ld 无法产出 ELF64）
# -----------------------------------------------------------------------------
ifeq ($(OS),Windows_NT)

all:
	@python build.py

clean:
	@python build.py clean

check iso run:
	@echo "目标 $@ 需要 Ubuntu/Linux 环境（grub-mkrescue、qemu-system-x86_64）"
	@exit 1

# -----------------------------------------------------------------------------
# Linux / Ubuntu：原生工具链，直接产出 ELF64
# -----------------------------------------------------------------------------
else

all: check

$(ELF): $(BOOT_OBJ) $(KERN_OBJ) $(NET_OBJ) $(AUDIO_OBJ) \
        $(ATA_OBJ) $(AHCI_OBJ) $(STORAGE_OBJ) $(WALLPAPER_OBJ) $(LDS)
	@mkdir -p $(BUILD)
	$(LD) $(LDFLAGS) -o $@ $(BOOT_OBJ) $(KERN_OBJ) $(NET_OBJ) \
		$(AUDIO_OBJ) $(ATA_OBJ) $(AHCI_OBJ) $(STORAGE_OBJ) $(WALLPAPER_OBJ)

$(BOOT_OBJ): $(BOOT_SRC)
	@mkdir -p $(BUILD)
	$(AS) -f elf64 $< -o $@

$(FONT_HEADER): ../HZK/ASC48 ../HZK/HZK48 tools/gen_hzk_font.py
	python3 tools/gen_hzk_font.py

$(LOGIN_ICON_HEADER): ../image/shutdown.png ../image/restart.png \
                      ../image/expand.png ../image/Protection.png \
                      ../image/WIFI/WIFI-ON.png ../image/WIFI/WIFI-OFF.png \
                      ../image/WIFI/WIFI-ERROR.png ../image/Volume/0%.png \
                      ../image/Volume/25%.png ../image/Volume/50%.png \
                      ../image/Volume/100%.png ../image/keyboard.png \
                      Programs/Hello\ Lunar/icon.png \
                      NSK/Hello\ Lunar.nsk \
                      Programs/Browser/icon.png \
                      Programs/Input\ Method/icon.png \
                      tools/gen_login_icons.py
	python3 tools/gen_login_icons.py

$(WALLPAPER_ASM): ../image/Wallpaper/img0.png tools/gen_wallpaper.py
	@mkdir -p $(BUILD)
	python3 tools/gen_wallpaper.py

$(WALLPAPER_BIN): $(WALLPAPER_ASM)
	@test -f $@ || python3 tools/gen_wallpaper.py

$(WALLPAPER_OBJ): $(WALLPAPER_ASM) $(WALLPAPER_BIN)
	$(AS) -f elf64 $(WALLPAPER_ASM) -o $@

$(KERN_OBJ): $(KERN_SRC) $(FONT_HEADER) $(LOGIN_ICON_HEADER) \
             $(NET_HEADER) storage.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(NET_OBJ): $(NET_SRC) $(NET_HEADER)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(AUDIO_OBJ): $(AUDIO_SRC) $(AUDIO_HEADER)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(ATA_OBJ): $(ATA_SRC) ata.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(AHCI_OBJ): $(AHCI_SRC) ahci.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(STORAGE_OBJ): $(STORAGE_SRC) storage.h ata.h ahci.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

# 校验 Multiboot2 头：既要位于文件前 32KB 内（GRUB 的搜索范围），
# 也要满足「魔数 + 架构 + 长度 + 校验和 之和为 0」的规范要求。
# 这里用双引号包裹，行尾的反斜杠会被 shell 当作续行符移除，从而把
# 多行 Python 拼成一行；若用单引号，反斜杠会被当成字面字符导致语法错误。
check: $(ELF)
	@python3 -c "import struct,sys; \
	d=open('$(ELF)','rb').read(); \
	i=d.find(struct.pack('<I',0xE85250D6),0,32768); \
	sys.exit('check: 错误 - 文件前 32KB 内未找到 Multiboot2 头') if i<0 else None; \
	m,a,l,c=struct.unpack_from('<IIII',d,i); \
	sys.exit('check: 错误 - Multiboot2 校验和不正确') if (m+a+l+c)&0xFFFFFFFF else None; \
	print('check: Multiboot2 头位于文件偏移 0x%x，校验和正确' % i)"

# 生成 GRUB 可引导 ISO。
# gfxmode / gfxpayload=keep 很关键：让 GRUB 预先按内核请求的分辨率设置帧缓冲，
# 并在跳转内核时保持该模式，内核才能通过 Multiboot2 type=8 标签拿到线性帧缓冲。
#
# 优先匹配常见的 16:9 桌面分辨率，尤其是当前 Windows 10 / QEMU 的
# 1920x1080 测试环境。不能把虚拟显卡支持的最高 VBE 模式当作显示器原生尺寸：
# QEMU 的 VBE 模式表可能包含 1920x1200 等 16:10 分辨率，导致画面被缩放并留黑边。
# 若首选模式不可用，依次回退到较低的 16:9 模式，再尝试其他常见比例与 auto。
#
# 另外，内核 Multiboot2 头里的帧缓冲标签（宽高填 0）会让 GRUB 把 gfxpayload
# 覆盖成 auto（见 grub-core/loader/multiboot.c 的 set_console）。因此必须在
# multiboot2 命令之后补一条 set gfxpayload=keep，才能保住 gfxmode 选中的模式。
iso: $(ELF)
	@mkdir -p $(BUILD)/iso/boot/grub
	@cp $(ELF) $(BUILD)/iso/boot/lunar.elf
	@printf '%s\n' \
	  'set timeout=0' \
	  'set default=0' \
	  'insmod all_video' \
	  'insmod gfxterm' \
	  'set gfxmode=1920x1080x32,1600x900x32,1366x768x32,1280x720x32,3840x2160x32,4096x2160x32,2560x1440x32,3440x1440x32,3200x1800x32,2880x1800x32,2560x1600x32,1920x1200x32,1680x1050x32,1600x1200x32,1440x900x32,1280x1024x32,1280x800x32,1024x768x32,800x600x32,640x480x32,auto' \
	  'set gfxpayload=keep' \
	  'terminal_output gfxterm' \
	  '' \
	  'menuentry "Lunar 64-bit" {' \
	  '    multiboot2 /boot/lunar.elf' \
	  '    set gfxpayload=keep' \
	  '}' > $(BUILD)/iso/boot/grub/grub.cfg
	$(GRUB_MK) -o $(ISO) $(BUILD)/iso

run: iso
	$(QEMU) -m 512M -cdrom $(ISO) -vga std -serial stdio \
		-netdev user,id=net0 -device e1000,netdev=net0

clean:
	rm -rf $(BUILD)

endif