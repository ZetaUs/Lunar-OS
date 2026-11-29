CC=gcc
LD=ld
AS=nasm

CFLAGS = -ffreestanding -m32 -g
LDFLAGS = -m elf_i386

all: os.iso

multiboot_header.o: multiboot_header.asm
	nasm -f elf32 multiboot_header.asm -o multiboot_header.o 2> error.txt

kernel.o: kernel.c
	gcc $(CFLAGS) -c kernel.c -o kernel.o 2> error.txt

kernel.elf: multiboot_header.o kernel.o kernel.ld
	ld $(LDFLAGS) -T kernel.ld multiboot_header.o kernel.o -o kernel.elf 2> error.txt

os.iso: kernel.elf
	mkdir -p iso/boot/grub
	cp kernel.elf iso/boot/kernel.elf
	echo 'menuentry "MyOS" { multiboot /boot/kernel.elf }' > iso/boot/grub/grub.cfg
	grub-mkrescue -o os.iso iso 2> error.txt

run: os.iso
	qemu-system-i386 -cdrom os.iso

clean:
	rm -rf *.o *.elf os.iso iso error.txt
