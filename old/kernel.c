typedef unsigned char       uint8_t;
typedef unsigned short      uint16_t;
typedef unsigned int        uint32_t;
typedef signed char         int8_t;
typedef short               int16_t;
typedef int                 int32_t;
typedef unsigned int        size_t;
typedef unsigned int        uintptr_t;

#define VGA_BUFFER 0xB8000
#define VGA_WIDTH 80
#define VGA_HEIGHT 25

#define VMX_MAGIC 0x564D5868U
#define VMX_PORT  0x5658U
#define VMX_CMD_REGISTER_RPC   0x1E
#define VMX_CMD_UNREGISTER_RPC 0x1F
#define VMX_CMD_RPC            0x20

enum vga_color {
	VGA_COLOR_BLACK = 0,
	VGA_COLOR_BLUE = 1,
	VGA_COLOR_GREEN = 2,
	VGA_COLOR_CYAN = 3,
	VGA_COLOR_RED = 4,
	VGA_COLOR_MAGENTA = 5,
	VGA_COLOR_BROWN = 6,
	VGA_COLOR_LIGHT_GREY = 7,
	VGA_COLOR_DARK_GREY = 8,
	VGA_COLOR_LIGHT_BLUE = 9,
	VGA_COLOR_LIGHT_GREEN = 10,
	VGA_COLOR_LIGHT_CYAN = 11,
	VGA_COLOR_LIGHT_RED = 12,
	VGA_COLOR_LIGHT_MAGENTA = 13,
	VGA_COLOR_LIGHT_BROWN = 14,
	VGA_COLOR_WHITE = 15,
};

static uint16_t* const vga_buffer = (uint16_t*)VGA_BUFFER;
static size_t terminal_row;
static size_t terminal_column;
static uint8_t terminal_color;

__attribute__((aligned(4096)))
static uint8_t vmx_rpc_buf[4096];

static inline uint8_t vga_entry_color(enum vga_color fg, enum vga_color bg)
{
	return fg | bg << 4;
}

static inline uint16_t vga_entry(unsigned char uc, uint8_t color)
{
	return (uint16_t) uc | (uint16_t) color << 8;
}

static void vga_set_cursor(size_t x, size_t y)
{
	uint16_t pos = (uint16_t)(y * VGA_WIDTH + x);
	uint8_t low  = pos & 0xFF;
	uint8_t high = (pos >> 8) & 0xFF;

	__asm__ volatile ("outb %%al, %%dx" :: "a"(0x0E), "d"(0x3D4));
	__asm__ volatile ("outb %%al, %%dx" :: "a"(high),  "d"(0x3D5));
	__asm__ volatile ("outb %%al, %%dx" :: "a"(0x0F), "d"(0x3D4));
	__asm__ volatile ("outb %%al, %%dx" :: "a"(low),   "d"(0x3D5));
}

void terminal_setcolor(uint8_t color)
{
	terminal_color = color;
}

static void terminal_putentryat(char c, uint8_t color, size_t x, size_t y)
{
	vga_buffer[y * VGA_WIDTH + x] = vga_entry(c, color);
}

static void terminal_scroll(void)
{
	for (size_t y = 0; y < VGA_HEIGHT - 1; y++)
	{
		for (size_t x = 0; x < VGA_WIDTH; x++)
		{
			vga_buffer[y * VGA_WIDTH + x] = vga_buffer[(y + 1) * VGA_WIDTH + x];
		}
	}
	for (size_t x = 0; x < VGA_WIDTH; x++)
	{
		terminal_putentryat(' ', terminal_color, x, VGA_HEIGHT - 1);
	}
}

void terminal_putchar(char c)
{
	if (c == '\n')
	{
		terminal_column = 0;
		terminal_row++;
		if (terminal_row >= VGA_HEIGHT)
		{
			terminal_scroll();
			terminal_row = VGA_HEIGHT - 1;
		}
		vga_set_cursor(terminal_column, terminal_row);
		return;
	}
	terminal_putentryat(c, terminal_color, terminal_column, terminal_row);
	if (++terminal_column == VGA_WIDTH)
	{
		terminal_column = 0;
		terminal_row++;
		if (terminal_row >= VGA_HEIGHT)
		{
			terminal_scroll();
			terminal_row = VGA_HEIGHT - 1;
		}
	}
	vga_set_cursor(terminal_column, terminal_row);
}

static void terminal_backspace(void)
{
	if (terminal_column > 0)
	{
		terminal_column--;
	}
	else if (terminal_row > 0)
	{
		terminal_row--;
		terminal_column = VGA_WIDTH - 1;
	}
	terminal_putentryat(' ', terminal_color, terminal_column, terminal_row);
	vga_set_cursor(terminal_column, terminal_row);
}

void terminal_writestring(const char* s)
{
	while (*s)
		terminal_putchar(*s++);
}

void terminal_initialize(void)
{
	terminal_row = 0;
	terminal_column = 0;
	terminal_color = vga_entry_color(VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
	for (size_t y = 0; y < VGA_HEIGHT; y++)
	{
		for (size_t x = 0; x < VGA_WIDTH; x++)
		{
			terminal_putentryat(' ', terminal_color, x, y);
		}
	}
	vga_set_cursor(terminal_column, terminal_row);
}

static void vmx_backdoor(uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx)
{
    __asm__ volatile (
        "in %%dx, %%eax"
        : "+a"(*eax), "+b"(*ebx), "+c"(*ecx), "+d"(*edx)
        :
    );
}

static int vmware_detect(void)
{
    uint32_t eax = VMX_MAGIC;
    uint32_t ebx = 0;
    uint32_t ecx = 0;
    uint32_t edx = VMX_PORT;
    vmx_backdoor(&eax, &ebx, &ecx, &edx);
    return ebx == VMX_MAGIC;
}

static void vmx_rpc_fill_poweroff(void)
{
    char *p = (char*)vmx_rpc_buf;
    const char cmd[] = "tools.setpowerstate poweroff";
    int len = sizeof(cmd)-1;
    int off = 0;
    if(len >= 1000) {
        p[off++] = '1'; p[off++] = '0'; p[off++] = '0'; p[off++] = '0';
    } else if(len >= 100) {
        p[off++] = '0' + (len/100);
        p[off++] = '0' + ((len/10)%10);
        p[off++] = '0' + (len%10);
    } else if(len >=10) {
        p[off++] = '0' + (len/10);
        p[off++] = '0' + (len%10);
    } else {
        p[off++] = '0' + len;
    }
    p[off++] = ' ';
    for(int i=0;i<len;i++){
        p[off++] = cmd[i];
    }
    p[off] = 0;
}

static int strcmp_mini(const char* a, const char* b)
{
	while(1)
	{
		char ca = *a;
		char cb = *b;
		if(ca == 0 && cb == 0) return 0;
		if(ca != cb) return (unsigned char)ca - (unsigned char)cb;
		a++;
		b++;
	}
}

static void reboot(void)
{
	uint8_t status;
	while(1)
	{
		__asm__ volatile("inb %%dx,%%al":"=a"(status):"d"(0x64));
		if(!(status & 2)) break;
	}
	__asm__ volatile("mov $0xFE, %%al\noutb %%al, %%dx":::"dx");
	for(;;){ __asm__ volatile("hlt"); }
}

// poweroff放在所有终端输出函数之后
static void poweroff(void)
{
    int is_vmware = vmware_detect();
    if (is_vmware)
    {
        terminal_writestring("\nVMware detected, sending RPC poweroff...\n");
        uint32_t eax,ebx,ecx,edx;
        eax = VMX_MAGIC;
        ebx = (uint32_t)(uintptr_t)vmx_rpc_buf;
        ecx = VMX_CMD_REGISTER_RPC;
        edx = VMX_PORT;
        vmx_backdoor(&eax, &ebx, &ecx, &edx);

        vmx_rpc_fill_poweroff();

        eax = VMX_MAGIC;
        ebx = (uint32_t)(uintptr_t)vmx_rpc_buf;
        ecx = VMX_CMD_RPC;
        edx = VMX_PORT;
        vmx_backdoor(&eax, &ebx, &ecx, &edx);

        eax = VMX_MAGIC;
        ebx = (uint32_t)(uintptr_t)vmx_rpc_buf;
        ecx = VMX_CMD_UNREGISTER_RPC;
        edx = VMX_PORT;
        vmx_backdoor(&eax, &ebx, &ecx, &edx);

        terminal_writestring("RPC send done, but VM did not exit. Manual close required.\n");
    }
    else
    {
        // QEMU简易关机端口
        __asm__ volatile ("outw %%ax, %%dx" :: "a"(0x2000), "d"(0x604));
    }
    for(;;) { __asm__ volatile("hlt"); }
}

#define PS2_PORT_DATA   0x60
#define PS2_PORT_STATUS  0x64

static const char sc_map[128] = {
	/* 0x00 */ 0,    0,    '1',  '2',  '3',  '4',  '5',  '6',  '7',  '8',  '9',  '0',  '-',  '=',  0,    0,
	/* 0x10 */ 'q',  'w',  'e',  'r',  't',  'y',  'u',  'i',  'o',  'p',  '[',  ']',  0,    0,    'a',  's',
	/* 0x20 */ 'd',  'f',  'g',  'h',  'j',  'k',  'l',  ';',  '\'', '`',  0,    '\\', 'z',  'x',  'c',  'v',
	/* 0x30 */ 'b',  'n',  'm',  ',',  '.',  '/',  0,    0,    0,    ' ',  0,    0,    0,    0,    0,    0,
	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
};

static char kbd_read_char(void)
{
	uint8_t sc;
	while (1)
	{
		__asm__ volatile ("inb %1, %0" : "=a"(sc) : "Nd"(PS2_PORT_STATUS));
		if (!(sc & 1)) continue;
		__asm__ volatile ("inb %1, %0" : "=a"(sc) : "Nd"(PS2_PORT_DATA));
		if (sc == 0xE0) continue;
		if (sc & 0x80)  continue;
		if (sc == 0x1C) return '\r';
		if (sc == 0x0E) return '\b';
		if (sc < 128)
		{
			char ch = sc_map[sc];
			if (ch) return ch;
		}
	}
}

// 内核入口，汇编multiboot_header调用此函数，不可删除
void kernel_main(void)
{
	terminal_initialize();
	terminal_setcolor(vga_entry_color(VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK));

	terminal_writestring("Microsoft Windows [Version 10.0.19045]\n");
	terminal_writestring("(c) Microsoft Corporation. All rights reserved.\n\n");

	char buf[256];
	int pos;

	for (;;)
	{
		terminal_writestring("C:\\Users\\Zeta> ");
		pos = 0;

		while (1)
		{
			char ch = kbd_read_char();

			if (ch == '\r')
			{
				terminal_putchar('\n');
				buf[pos] = 0;

				if (strcmp_mini(buf, "cls") == 0)
				{
					terminal_initialize();
					terminal_setcolor(vga_entry_color(VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK));
				}
				else if (strcmp_mini(buf, "ver") == 0)
				{
					terminal_writestring("\nMicrosoft Windows [Version 10.0.19045]\n");
				}
				else if (strcmp_mini(buf, "help") == 0)
				{
					terminal_writestring("\nAvailable commands: cls, ver, help, exit, restart\n");
				}
				else if (strcmp_mini(buf, "exit") == 0)
				{
					terminal_writestring("Powering off...\n");
					poweroff();
				}
				else if (strcmp_mini(buf, "restart") == 0)
				{
					terminal_writestring("Restarting system...\n");
					reboot();
				}
				else
				{
					terminal_writestring("'");
					terminal_writestring(buf);
					terminal_writestring("' is not recognized as an internal or external command,\n");
					terminal_writestring("operable program or batch file.\n");
				}
				break;
			}

			if (ch == '\b')
			{
				if (pos > 0)
				{
					pos--;
					terminal_backspace();
				}
				continue;
			}

			if (ch >= 0x20 && ch <= 0x7E && pos < 255)
			{
				buf[pos++] = ch;
				terminal_putchar(ch);
			}
		}
	}
}
