/* =============================================================================
 * Lunar 系统 —— 64 位内核主文件
 * -----------------------------------------------------------------------------
 * 环境：Multiboot2 + x86-64 长模式 + freestanding（不依赖任何 libc / 系统头文件）
 *
 * 本文件内容：
 *   1. 手写基础类型（uint8_t / uint16_t / uint32_t / uint64_t / size_t）
 *   2. Multiboot2 信息结构解析（重点解析 type = 8 帧缓冲标签）
 *   3. 绘图 API：put_pixel / fill_rect / 水平线 / 垂直线 / 圆角矩形
 *   4. ASC48 英文与 HZK48 中文点阵字体及文本渲染
 *   5. 仿 Windows 11 风格的启动加载界面（深色渐变 + 徽标 + 进度条）
 *
 * 注意：本内核不调用任何 BIOS 中断，鼠标与键盘都靠轮询 8042 控制器直接读取，
 *       所有像素由 CPU 直接写入 GRUB 预先设置好的线性帧缓冲。
 * ============================================================================= */

/* -----------------------------------------------------------------------------
 * 1. 基础类型（手工定义，完全不包含系统头文件）
 * -------------------------------------------------------------------------- */
typedef unsigned char       uint8_t;    /* 1 字节无符号 */
typedef unsigned short      uint16_t;   /* 2 字节无符号 */
typedef unsigned int        uint32_t;   /* 4 字节无符号 */
typedef unsigned long long  uint64_t;   /* 8 字节无符号 */
typedef signed int          int32_t;    /* 4 字节有符号 */
typedef signed long long    int64_t;    /* 8 字节有符号（颜色渐变插值需要） */
typedef unsigned long long  size_t;     /* 8 字节，用于长度/偏移 */

#include "net_e1000.h"
#include "audio_hda.h"
#include "storage.h"

extern const uint32_t g_wallpaper_width;
extern const uint32_t g_wallpaper_height;
extern const uint16_t g_wallpaper_rgb565[];

static uint32_t g_rgb565_lut[65536];


#ifndef LUNAR_HOST_PREVIEW
#define WALLPAPER_BUF_W  1920
#define WALLPAPER_BUF_H  1080
static uint32_t g_wallpaper_buf[WALLPAPER_BUF_W * WALLPAPER_BUF_H];
static int      g_wallpaper_ready;
static uint32_t g_backbuf[WALLPAPER_BUF_W * WALLPAPER_BUF_H];
static uint32_t *g_real_fb;
static int      g_composite_active;
#endif
/* -----------------------------------------------------------------------------
 * 2. 端口 I/O 与串口调试输出
 *    串口仅用于调试打印（QEMU 加 -serial stdio 可看到），不影响图形界面。
 * -------------------------------------------------------------------------- */
static inline void outb(uint16_t port, uint8_t value)
{
    __asm__ __volatile__("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint8_t inb(uint16_t port)
{
    uint8_t value;
    __asm__ __volatile__("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline uint16_t inw(uint16_t port)
{
    uint16_t value;
    __asm__ __volatile__("inw %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void outw(uint16_t port, uint16_t value)
{
    __asm__ __volatile__("outw %0, %1" : : "a"(value), "Nd"(port));
}

/* 初始化 COM1 串口：115200 8N1 */
static void serial_init(void)
{
    outb(0x3F8 + 1, 0x00);      /* 关闭串口中断 */
    outb(0x3F8 + 3, 0x80);      /* 打开 DLAB，允许设置波特率 */
    outb(0x3F8 + 0, 0x01);      /* 除数低字节 = 1 -> 115200 */
    outb(0x3F8 + 1, 0x00);      /* 除数高字节 = 0 */
    outb(0x3F8 + 3, 0x03);      /* 8 位数据、无校验、1 位停止位 */
    outb(0x3F8 + 2, 0xC7);      /* 使能 FIFO、清空缓冲 */
    outb(0x3F8 + 4, 0x0B);      /* 使能 DTR / RTS / OUT2 */
}

/* 串口输出开关
 *   宿主机预览程序（_preview/sim.c）会把本文件直接 include 进来，
 *   此时 inb/outb 这类特权指令在用户态执行会触发非法指令异常，
 *   因此预览环境把该开关置 0，让所有调试输出变成空操作。
 *   内核本体不定义 LUNAR_HOST_PREVIEW，开关恒为 1，行为不变。 */
#ifndef LUNAR_HOST_PREVIEW
#define LUNAR_SERIAL_ENABLED 1
#else
#define LUNAR_SERIAL_ENABLED 0
#endif

/* 等待串口发送缓冲空 */
static void serial_wait(void)
{
    if (!LUNAR_SERIAL_ENABLED) {
        return;
    }
    while ((inb(0x3F8 + 5) & 0x20) == 0) {
    }
}

static void serial_putc(char c)
{
    if (!LUNAR_SERIAL_ENABLED) {
        return;
    }
    serial_wait();
    outb(0x3F8, (uint8_t)c);
}

static void serial_puts(const char *s)
{
    while (*s) {
        serial_putc(*s++);
    }
}

/* 打印十进制无符号整数（调试用） */
static void serial_putu(uint64_t value)
{
    char buf[24];
    int  i = 0;

    if (value == 0) {
        serial_putc('0');
        return;
    }
    while (value > 0 && i < 24) {
        buf[i++] = (char)('0' + (value % 10));
        value /= 10;
    }
    while (i > 0) {
        serial_putc(buf[--i]);
    }
}

/* -----------------------------------------------------------------------------
 * 2.1 PIT 延时（可编程间隔定时器，通道 0）
 *     PIT 输入频率固定为 1.193182 MHz，计数器每个时钟周期减 1。
 *     这里不安装中断，只读计数器当前值算经过的时间，供加载圈动画控制帧间隔。
 *     内核全程没有开中断，所以不能用「定时中断 + 计数器」的方式驱动动画。
 * -------------------------------------------------------------------------- */
#define PIT_HZ  1193182u

/* 锁存并读取通道 0 当前计数值（递减） */
static uint16_t pit_read(void)
{
    uint16_t lo;
    uint16_t hi;

    outb(0x43, 0x00);           /* 通道 0 + 锁存命令：把当前计数锁进内部寄存器 */
    lo = inb(0x40);
    hi = inb(0x40);
    return (uint16_t)((hi << 8) | lo);
}

/* 忙等指定毫秒数
 *   计数器递减，因此「上次值 - 本次值」的无符号 16 位差就是经过的计数，
 *   跨过 65536 回绕也成立。分多次累加，所以等待时长不受 55ms 回绕周期限制。
 */
static void pit_wait_ms(int ms)
{
    uint32_t need;
    uint16_t prev;

    if (ms <= 0) {
        return;
    }
    need = (uint32_t)((uint64_t)ms * PIT_HZ / 1000u);
    prev = pit_read();

    while (need > 0) {
        uint16_t now  = pit_read();
        uint32_t diff = (uint32_t)(uint16_t)(prev - now);

        if (diff == 0) {
            continue;
        }
        if (diff > need) {
            diff = need;
        }
        need -= diff;
        prev  = now;
    }
}

/* -----------------------------------------------------------------------------
 * 3. Multiboot2 信息结构
 *    信息结构 = 固定 8 字节头 + 若干标签（每个标签 8 字节对齐）+ 结束标签
 * -------------------------------------------------------------------------- */
typedef struct {
    uint32_t type;              /* 标签类型 */
    uint32_t size;              /* 标签总大小（含头） */
} mb2_tag;

typedef struct {
    uint32_t type;              /* 类型 = 8（帧缓冲信息） */
    uint32_t size;              /* 大小 = 32 */
    uint64_t framebuffer_addr;  /* 帧缓冲物理地址（线性帧缓冲） */
    uint32_t framebuffer_pitch; /* 每行字节数（pitch） */
    uint32_t framebuffer_width; /* 像素宽度 */
    uint32_t framebuffer_height;/* 像素高度 */
    uint8_t  framebuffer_bpp;   /* 每像素位数（本系统要求 32） */
    uint8_t  framebuffer_type;  /* 0 = 索引色, 1 = RGB 直接色, 2 = EGA 文本 */
    uint16_t reserved;
} mb2_tag_framebuffer;

typedef struct {
    uint32_t type;              /* 类型 = 3（引导模块） */
    uint32_t size;
    uint32_t mod_start;
    uint32_t mod_end;
    char command_line[1];
} mb2_tag_module;

typedef struct {
    uint32_t total_size;        /* 整个信息结构的总字节数 */
    uint32_t reserved;
    /* 其后紧跟标签列表 */
} mb2_info;

/* -----------------------------------------------------------------------------
 * 4. 帧缓冲全局状态
 * -------------------------------------------------------------------------- */
static uint32_t *g_fb;          /* 帧缓冲基址（恒等映射，可直接解引用） */
static int       g_width;       /* 屏幕宽度（像素） */
static int       g_height;      /* 屏幕高度（像素） */
static int       g_pitch;       /* 每行像素数（= pitch 字节 / 4） */
static int       g_bpp;         /* 每像素位数（帧缓冲标签原样记录，仅用于显示） */
static const uint8_t *g_acpi_rsdp;
static uint32_t g_acpi_rsdp_size;
static const uint8_t *g_install_image;
static uint64_t g_install_image_size;
static int g_installer_mode;
static int g_installer_state;
static int g_installer_selected_disk = -1;
static int g_installer_progress;
static int g_installer_error;
static uint8_t g_installer_verify_buffer[64 * 512];
static uint8_t g_installer_tail_buffer[512];

#define INSTALLER_STATE_SELECT   0
#define INSTALLER_STATE_CONFIRM  1
#define INSTALLER_STATE_WRITING  2
#define INSTALLER_STATE_DONE     3
#define INSTALLER_STATE_ERROR   4
static int g_desktop_active;
static int g_start_menu_open;
static int g_programs_menu_open;
static int g_browser_open;
static int g_browser_minimized;
static int g_browser_maximized;
static int g_browser_x;
static int g_browser_y;
static int g_browser_w;
static int g_browser_h;
static int g_tray_open;
static int g_network_popup_open;
static int g_volume_popup_open;
static int g_network_device_ready;
static int g_network_link_up;
static int g_network_lease;
static char g_network_ip_text[16] = "0.0.0.0";
static int g_volume_percent = 50;
static int g_audio_device_ready;
static int g_audio_beep_active;
static uint32_t g_audio_beep_remaining;
static uint16_t g_audio_beep_prev;
static int g_ime_chinese = 1;
static int g_browser_address_focus;
static int g_browser_address_pristine = 1;
static char g_browser_address[256] = "about:blank";
static int g_browser_address_len = 11;
static char g_ime_pinyin[32];
static int g_ime_pinyin_len;
static int g_ime_candidate_index;
static char g_clock_time[9] = "00:00:00";
static char g_clock_date[9] = "00/00/00";
static uint16_t g_desktop_clock_prev;
static uint32_t g_desktop_clock_acc;
static uint16_t g_desktop_mouse_prev;
static uint32_t g_desktop_mouse_ticks;
static uint32_t g_desktop_last_icon_click_ticks;
static int g_desktop_last_icon_click = -1;
static int g_desktop_selected_icons;
static int g_desktop_pointer_down;
static int g_desktop_pointer_icon = -1;
static int g_desktop_pointer_dragging;
static int g_desktop_pointer_start_x;
static int g_desktop_pointer_start_y;
static int g_desktop_selection_x;
static int g_desktop_selection_y;
static int g_desktop_selection_visible;
static int g_desktop_window_dragging;
static int g_desktop_window_drag_pending;
static int g_desktop_drag_window;
static int g_desktop_window_drag_start_x;
static int g_desktop_window_drag_start_y;
static int g_desktop_launch_notice_open;
static int g_desktop_launch_notice_kind;
static int g_desktop_context_open;
static int g_desktop_context_icon;
static int g_desktop_context_x;
static int g_desktop_context_y;
static int g_show_desktop_active;
static int g_browser_was_minimized;
static int g_hello_window_visible;
static int g_hello_window_minimized;
static int g_hello_window_maximized;
static int g_hello_window_x;
static int g_hello_window_y;
static int g_hello_window_w;
static int g_hello_window_h;
static int g_hello_was_minimized;
static int g_hello_was_visible;
static int g_file_manager_visible;
static int g_file_manager_minimized;
static int g_file_manager_maximized;
static int g_file_manager_view;
static int g_file_manager_x;
static int g_file_manager_y;
static int g_file_manager_w;
static int g_file_manager_h;
static int g_file_manager_was_minimized;
static int g_file_manager_was_visible;
static int g_notepad_visible;
static int g_notepad_minimized;
static int g_notepad_maximized;
static int g_notepad_x;
static int g_notepad_y;
static int g_notepad_w;
static int g_notepad_h;
static int g_notepad_focus;
static int g_notepad_was_minimized;
static int g_notepad_was_visible;
static char g_notepad_text[2048];
static int g_notepad_text_len;
static int g_window_z_order[4];
static int g_window_z_count;

static void system_beep(void)
{
    if (audio_hda_beep_start(0x40U)) {
        g_audio_beep_active = 1;
        g_audio_beep_remaining = PIT_HZ / 30U;
        g_audio_beep_prev = pit_read();
    }
}

static void audio_beep_tick(void)
{
    uint16_t now;
    uint32_t elapsed;

    if (!g_audio_beep_active) {
        return;
    }
    now = pit_read();
    elapsed = (uint32_t)(uint16_t)(g_audio_beep_prev - now);
    g_audio_beep_prev = now;
    if (elapsed >= g_audio_beep_remaining) {
        g_audio_beep_active = 0;
        g_audio_beep_remaining = 0;
        audio_hda_beep_stop();
    } else {
        g_audio_beep_remaining -= elapsed;
    }
}

/* -----------------------------------------------------------------------------
 * 5. 颜色工具
 *    帧缓冲为 32 位 BGRA：内存低字节 = B、其次 G、其次 R、最高字节忽略（X）
 *    这里统一用 0x00RRGGBB 形式表示颜色，写入时内存布局自动变为 B,G,R,X
 * -------------------------------------------------------------------------- */
#define RGB(r, g, b) ((uint32_t)(((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b)))

/* 常用配色（深色启动画面 + 金色品牌色，整体取自 logo 的黄绿-金-橙渐变） */
#define COLOR_TEXT          RGB(236, 238, 244)   /* 主文本亮白 */
#define COLOR_TEXT_DIM      RGB(150, 156, 170)   /* 次要文本中灰 */
#define COLOR_TEXT_LIGHT    RGB(255, 255, 255)   /* 纯白（大标题） */
#define COLOR_TEXT_MUTE     RGB(150, 158, 176)   /* 次要文字灰，保持深色背景上的可读性 */
#define COLOR_BRAND         RGB(0xC8, 0xD6, 0x09) /* 品牌主色：logo 顶部黄绿 */
#define COLOR_BRAND_WARM    RGB(0xD5, 0xAD, 0x08) /* 品牌暖色：logo 底部橙金 */
#define COLOR_GLOW          RGB(0xCC, 0xC4, 0x12) /* 光晕色（低透明度叠加） */
#define COLOR_TRACK         RGB(32, 36, 50)       /* 进度条底槽 */
#define COLOR_DANGER        RGB(0xE8, 0x5C, 0x5C) /* 错误提示红 */

/* -----------------------------------------------------------------------------
 * 6. 整数平方根（圆角矩形计算圆内偏移时需要，避免引入浮点与数学库）
 * -------------------------------------------------------------------------- */
static uint32_t isqrt(uint32_t value)
{
    uint32_t root = 0;
    uint32_t bit  = 1u << 30;

    while (bit > value) {
        bit >>= 2;
    }
    while (bit != 0) {
        if (value >= root + bit) {
            value -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
        bit >>= 2;
    }
    return root;
}

/* -----------------------------------------------------------------------------
 * 7. 基础绘图 API
 * -------------------------------------------------------------------------- */

/* 7.1 画点：越界自动裁剪 */
void put_pixel(int x, int y, uint32_t color)
{
    if (x < 0 || y < 0 || x >= g_width || y >= g_height) {
        return;
    }
    g_fb[(size_t)y * (size_t)g_pitch + (size_t)x] = color;
}

/* 7.2 带透明度的画点：把 color 按 alpha(0~255) 混合到已有像素上 */
void blend_pixel(int x, int y, uint32_t color, uint32_t alpha)
{
    uint32_t dst;
    uint32_t dr, dg, db;
    uint32_t sr, sg, sb;
    uint32_t r, g, b;

    if (alpha == 0) {
        return;
    }
    if (alpha >= 255) {
        put_pixel(x, y, color);
        return;
    }
    if (x < 0 || y < 0 || x >= g_width || y >= g_height) {
        return;
    }

    dst = g_fb[(size_t)y * (size_t)g_pitch + (size_t)x];
    dr  = (dst >> 16) & 0xFF;
    dg  = (dst >> 8) & 0xFF;
    db  = dst & 0xFF;
    sr  = (color >> 16) & 0xFF;
    sg  = (color >> 8) & 0xFF;
    sb  = color & 0xFF;

    r = (sr * alpha + dr * (255 - alpha)) / 255;
    g = (sg * alpha + dg * (255 - alpha)) / 255;
    b = (sb * alpha + db * (255 - alpha)) / 255;

    g_fb[(size_t)y * (size_t)g_pitch + (size_t)x] = RGB(r, g, b);
}

/* 7.3 填充矩形：带裁剪的快速逐行写入 */
void fill_rect(int x, int y, int w, int h, uint32_t color)
{
    int x0 = x, y0 = y, x1 = x + w, y1 = y + h;
    int py;

    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > g_width)  x1 = g_width;
    if (y1 > g_height) y1 = g_height;
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    for (py = y0; py < y1; py++) {
        uint32_t *row = g_fb + (size_t)py * (size_t)g_pitch + (size_t)x0;
        int       px;
        for (px = x0; px < x1; px++) {
            *row++ = color;
        }
    }
}

/* 7.4 填充半透明矩形（用于阴影、亚克力质感任务栏） */
void fill_rect_alpha(int x, int y, int w, int h, uint32_t color, uint32_t alpha)
{
    int px, py;

    if (alpha >= 255) {
        fill_rect(x, y, w, h, color);
        return;
    }
    for (py = y; py < y + h; py++) {
        for (px = x; px < x + w; px++) {
            blend_pixel(px, py, color, alpha);
        }
    }
}

/* 7.5 水平线 */
void draw_hline(int x, int y, int w, uint32_t color)
{
    fill_rect(x, y, w, 1, color);
}

/* 7.6 垂直线 */
void draw_vline(int x, int y, int h, uint32_t color)
{
    fill_rect(x, y, 1, h, color);
}

/* 7.7 圆角矩形单行跨度
 *     对高 h、圆角 radius 的矩形，算出第 j 行有效像素的起始内缩 ox 与宽度 ow。
 *
 *     算法要点：把像素坐标放大 2 倍做整数运算（圆心落在像素格边界上），
 *     用 a*a + b*b <= 4*r*r 判断是否在圆内，全程无浮点、无开方舍入误差，
 *     因此圆角边缘比 isqrt 版本更平滑。
 *
 *       j < r        ：上方圆角区，b = 2*j + 1 - 2*r
 *       j >= h - r   ：下方圆角区，b = 2*(j - (h - r)) + 1
 *       其余          ：直边区，不缩进
 *
 *     返回 0 表示该行完全在圆角之外（无有效像素），调用者应跳过。
 */
static int round_span(int j, int w, int h, int r, int *ox, int *ow)
{
    int inset = 0;
    int b;
    int rr;
    int lo;

    if (r < 1) {
        *ox = 0;
        *ow = w;
        return 1;
    }
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r < 1) {
        *ox = 0;
        *ow = w;
        return 1;
    }

    if (j < r || j >= h - r) {
        b = (j < r) ? (2 * j + 1 - 2 * r) : (2 * (j - (h - r)) + 1);
        rr = 4 * r * r - b * b;
        if (rr < 0) {
            return 0;
        }

        /* 从左端逐列试探，找到第一个落在圆内的列 */
        lo = 0;
        while (lo < r) {
            int a = 2 * lo + 1 - 2 * r;
            if (a * a <= rr) {
                break;
            }
            lo++;
        }
        inset = lo;
    }

    if (inset >= w) {
        return 0;
    }
    *ox = inset;
    *ow = w - 2 * inset;
    return 1;
}

/* 7.8 圆角矩形填充
 *     逐行取该行有效跨度，整段水平填充，即可得到平滑圆角。
 */
void fill_round_rect(int x, int y, int w, int h, int radius, uint32_t color)
{
    int j;

    if (radius <= 0) {
        fill_rect(x, y, w, h, color);
        return;
    }

    for (j = 0; j < h; j++) {
        int ox;
        int ow;

        if (!round_span(j, w, h, radius, &ox, &ow)) {
            continue;
        }
        fill_rect(x + ox, y + j, ow, 1, color);
    }
}

/* 7.9 半透明圆角矩形填充（阴影） */
void fill_round_rect_alpha(int x, int y, int w, int h, int radius, uint32_t color, uint32_t alpha)
{
    int j;

    if (radius <= 0) {
        fill_rect_alpha(x, y, w, h, color, alpha);
        return;
    }

    for (j = 0; j < h; j++) {
        int ox;
        int ow;

        if (!round_span(j, w, h, radius, &ox, &ow)) {
            continue;
        }
        fill_rect_alpha(x + ox, y + j, ow, 1, color, alpha);
    }
}

/* 7.10 圆角矩形描边（支持任意厚度，不填充内部）
 *      做法：每行同时算出「外轮廓」与「内轮廓（整体内缩 t 像素）」的跨度，
 *      两者之差就是该行左右两条边框的宽度。
 *
 *      首行/末行外轮廓宽度为 0 时，说明整行都属于边框，直接整行填满。
 *      内轮廓宽度 <= 0 的极端情况（矩形太薄）也退化为整行填满。
 */
void draw_round_rect_thick(int x, int y, int w, int h, int radius,
                           int thickness, uint32_t color)
{
    int j;
    int iw;
    int ih;
    int ir;

    if (thickness < 1) {
        thickness = 1;
    }
    if (radius <= 0) {
        /* 直角矩形：四条边直接画 */
        fill_rect(x, y, w, thickness, color);
        fill_rect(x, y + h - thickness, w, thickness, color);
        fill_rect(x, y, thickness, h, color);
        fill_rect(x + w - thickness, y, thickness, h, color);
        return;
    }
    if (w < 2 * thickness || h < 2 * thickness) {
        fill_rect(x, y, w, h, color);
        return;
    }

    iw = w - 2 * thickness;
    ih = h - 2 * thickness;
    ir = radius - thickness;
    if (ir < 0) {
        ir = 0;
    }

    for (j = 0; j < h; j++) {
        int ox;
        int ow;

        if (!round_span(j, w, h, radius, &ox, &ow)) {
            continue;
        }

        /* 只有处于内矩形纵向范围内，才可能「挖空」中间 */
        if (iw > 0 && ih > 0 && j >= thickness && j < h - thickness) {
            int ix;
            int iwv;

            if (round_span(j - thickness, iw, ih, ir, &ix, &iwv)) {
                int left  = thickness + ix - ox;
                int right = ox + ow - thickness - ix - iwv;

                if (left > 0 && right > 0) {
                    fill_rect(x + ox, y + j, left, 1, color);
                    fill_rect(x + ox + ow - right, y + j, right, 1, color);
                    continue;
                }
            }
        }

        fill_rect(x + ox, y + j, ow, 1, color);
    }
}

/* 7.11 圆角矩形描边（1 像素，兼容旧调用） */
void draw_round_rect(int x, int y, int w, int h, int radius, uint32_t color)
{
    draw_round_rect_thick(x, y, w, h, radius, 1, color);
}

/* ASC48/HZK48 字库及 Unicode 映射由工具生成，构建时嵌入内核。 */
#include "hzk_font.h"

static int utf8_next(const uint8_t *text, uint32_t *codepoint)
{
    uint8_t a = text[0];
    uint8_t b, c, d;

    if (a < 0x80) {
        *codepoint = a;
        return 1;
    }
    if (a >= 0xC2 && a <= 0xDF && text[1] != 0) {
        b = text[1];
        if ((b & 0xC0) == 0x80) {
            *codepoint = ((uint32_t)(a & 0x1F) << 6) | (b & 0x3F);
            return 2;
        }
    } else if (a >= 0xE0 && a <= 0xEF && text[1] != 0 && text[2] != 0) {
        b = text[1];
        c = text[2];
        if ((b & 0xC0) == 0x80 && (c & 0xC0) == 0x80 &&
            !(a == 0xE0 && b < 0xA0) && !(a == 0xED && b >= 0xA0)) {
            *codepoint = ((uint32_t)(a & 0x0F) << 12) |
                         ((uint32_t)(b & 0x3F) << 6) | (c & 0x3F);
            return 3;
        }
    } else if (a >= 0xF0 && a <= 0xF4 &&
               text[1] != 0 && text[2] != 0 && text[3] != 0) {
        b = text[1];
        c = text[2];
        d = text[3];
        if ((b & 0xC0) == 0x80 && (c & 0xC0) == 0x80 &&
            (d & 0xC0) == 0x80 && !(a == 0xF0 && b < 0x90) &&
            !(a == 0xF4 && b >= 0x90)) {
            *codepoint = ((uint32_t)(a & 0x07) << 18) |
                         ((uint32_t)(b & 0x3F) << 12) |
                         ((uint32_t)(c & 0x3F) << 6) | (d & 0x3F);
            return 4;
        }
    }

    *codepoint = '?';
    return 1;
}

static int hzk_glyph_index(uint32_t codepoint)
{
    int lo = 0;
    int hi = HZK_FONT_MAP_COUNT - 1;

    if (codepoint > 0xFFFF) {
        return -1;
    }
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        uint32_t mapped = g_hzk_font_map[mid].codepoint;

        if (mapped == codepoint) {
            return g_hzk_font_map[mid].glyph_index;
        }
        if (mapped < codepoint) {
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return -1;
}

static int normalized_font_height(int height)
{
    return height < 16 ? 16 : height;
}

int string_width(const char *s, int font_height);

static int fit_font_height(const char *s, int max_height,
                           int max_width, int available_height)
{
    int height = normalized_font_height(max_height);

    while (height > 16 &&
           (string_width(s, height) > max_width || height > available_height)) {
        height--;
    }
    return height;
}

static void draw_bitmap_glyph(const uint8_t *glyph, int source_width,
                              int bytes_per_row, int x, int y,
                              uint32_t color, int target_height)
{
    int target_width = source_width * target_height / 48;
    int row, col;

    if (target_width < 1) {
        target_width = 1;
    }

    for (row = 0; row < target_height; row++) {
        int source_y0 = row * 48 / target_height;
        int source_y1 = (row + 1) * 48 / target_height;

        if (source_y1 <= source_y0) {
            source_y1 = source_y0 + 1;
        }
        for (col = 0; col < target_width; col++) {
            int source_x0 = col * source_width / target_width;
            int source_x1 = (col + 1) * source_width / target_width;
            int source_y, source_x;
            int ink = 0;

            if (source_x1 <= source_x0) {
                source_x1 = source_x0 + 1;
            }
            for (source_y = source_y0; source_y < source_y1 && !ink; source_y++) {
                for (source_x = source_x0; source_x < source_x1; source_x++) {
                    uint8_t bits =
                        glyph[source_y * bytes_per_row + source_x / 8];
                    if (bits & (0x80 >> (source_x & 7))) {
                        ink = 1;
                        break;
                    }
                }
            }
            if (ink) {
                put_pixel(x + col, y + row, color);
            }
        }
    }
}

static int draw_codepoint(uint32_t codepoint, int x, int y,
                          uint32_t color, int height)
{
    int index;

    if (codepoint < 127) {
        draw_bitmap_glyph(g_font_ascii48 + (size_t)codepoint * 144,
                          24, 3, x, y, color, height);
        return 24 * height / 48;
    }

    index = hzk_glyph_index(codepoint);
    if (index < 0) {
        draw_bitmap_glyph(g_font_ascii48 + (size_t)'?' * 144,
                          24, 3, x, y, color, height);
        return 24 * height / 48;
    }

    draw_bitmap_glyph(g_font_hzk48 + (size_t)index * 288,
                      48, 6, x, y, color, height);
    return height;
}

void draw_char(char c, int x, int y, uint32_t color, int font_height)
{
    draw_codepoint((uint8_t)c, x, y, color, normalized_font_height(font_height));
}

int draw_string(const char *s, int x, int y, uint32_t color, int font_height)
{
    int start = x;
    int step;
    uint32_t codepoint;
    const uint8_t *text = (const uint8_t *)s;

    font_height = fit_font_height(s, font_height, g_width - x, g_height - y);
    while (*text) {
        step = utf8_next(text, &codepoint);
        x += draw_codepoint(codepoint, x, y, color, font_height);
        text += step;
    }
    return x - start;
}

int string_width(const char *s, int font_height)
{
    int width = 0;
    int step;
    uint32_t codepoint;
    const uint8_t *text = (const uint8_t *)s;

    font_height = normalized_font_height(font_height);
    while (*text) {
        step = utf8_next(text, &codepoint);
        width += (codepoint < 127 || hzk_glyph_index(codepoint) < 0
                  ? 24 * font_height / 48 : font_height);
        text += step;
    }
    return width;
}

void draw_string_center(const char *s, int cx, int y, uint32_t color,
                        int font_height)
{
    int left = cx;
    int right = g_width - cx;
    int available_width;
    int width;

    if (left > right) {
        left = right;
    }
    available_width = left > 0 ? left * 2 : 0;
    font_height = fit_font_height(s, font_height, available_width, g_height - y);
    width = string_width(s, font_height);
    draw_string(s, cx - width / 2, y, color, font_height);
}

void draw_string_center_fit(const char *s, int cx, int y, uint32_t color,
                            int max_height, int max_width, int available_height)
{
    int font_height = fit_font_height(s, max_height, max_width, available_height);
    draw_string_center(s, cx, y, color, font_height);
}

#include "logo.h"
#include "login_icons.h"

/* 鼠标光标资源（由 tools/gen_cursor.py 解析 Windows 光标生成，纯数据）
 * 含三种光标：CURSOR_ARROW（普通箭头）、CURSOR_IBEAM（输入框竖线）、
 * CURSOR_HAND（链接/按钮手形） */
#include "cursors.h"

/* -----------------------------------------------------------------------------
 * 9. Logo 绘制
 *    数据来源：logo.h（由 tools/gen_logo.py 从 image/logo.png 生成）
 *
 *    logo 是纯垂直渐变徽标：同一行内所有不透明像素的 RGB 基本一致，颜色只随
 *    y 变化，形状信息全部落在 alpha 通道里。因此解码不需要彩色位图，只要
 *    「按行取代表色 + 按 alpha 游程还原该行的透明度」。
 * -------------------------------------------------------------------------- */

/* 9.1 alpha 游程解码的中间状态
 *     g_logo_row      ：最近解码出的一整行 alpha（256 个源列）
 *     g_logo_pos      ：游程流中「下一个待读字节对」的位置
 *     g_logo_row_next ：g_logo_pos 之前的所有源行都已解码完毕
 */
static uint8_t g_logo_row[LOGO_SIZE];
static int     g_logo_pos;
static int     g_logo_row_next;
static int     g_logo_row_cur = -1;   /* g_logo_row 当前缓存的是哪一行，-1 表示空 */

/* 9.2 解码到第 sy 个源行，结果写入 g_logo_row
 *     调用顺序通常是从小到大，因此只在「回头」时才需要重置游标；
 *     中间被跳过的行也顺手解码一遍（丢弃结果），保证游标始终对齐。
 */
static void logo_decode_row(int sy)
{
    int run;
    int alpha;
    int x;

    if (sy < g_logo_row_next) {
        g_logo_pos      = 0;
        g_logo_row_next = 0;
        g_logo_row_cur  = -1;
    }

    while (g_logo_row_next <= sy) {
        x = 0;
        while (g_logo_pos + 1 < LOGO_ALPHA_LEN) {
            run   = g_logo_alpha[g_logo_pos];
            alpha = g_logo_alpha[g_logo_pos + 1];
            g_logo_pos += 2;
            if (run == 0) {
                break;                          /* (0,0) = 本行结束 */
            }
            while (run > 0 && x < LOGO_SIZE) {
                g_logo_row[x++] = (uint8_t)alpha;
                run--;
            }
        }
        /* 记录本行已写入 g_logo_row，供 draw_logo 判断是否需要重解码 */
        g_logo_row_cur = g_logo_row_next;
        g_logo_row_next++;
    }
}

/* 9.3 在 (cx, cy) 为中心、边长 size 的方框内绘制 logo
 *     源坐标按 oy*256/size 反算，因此放大（size > 256）与缩小（size < 256）
 *     都使用同一套代码，且不需要额外的中间缓冲。
 */
static void draw_logo(int cx, int cy, int size)
{
    int x0 = cx - size / 2;
    int y0 = cy - size / 2;
    int oy;

    if (size <= 0) {
        return;
    }

    for (oy = 0; oy < size; oy++) {
        int      sy    = oy * LOGO_SIZE / size;
        int      py    = y0 + oy;
        const unsigned char *c = g_logo_colors + (size_t)sy * 3;
        uint32_t color = RGB(c[0], c[1], c[2]);
        int      ox;

        if (py < 0 || py >= g_height) {
            continue;
        }
        /* 只有当 g_logo_row 缓存的行号不等于 sy 时才解码。
         * 注意不能写成 "sy >= g_logo_row_next"：第二次调用 draw_logo
         * （例如从加载界面切到登录界面，logo 尺寸变小）时 sy 会从头开始，
         * 该条件不成立，就会错误地复用上一次缓存的最后一行，
         * 导致 logo 被画成一条细长的竖条。 */
        if (sy != g_logo_row_cur) {
            logo_decode_row(sy);
        }

        for (ox = 0; ox < size; ox++) {
            int      sx = ox * LOGO_SIZE / size;
            uint32_t a  = g_logo_row[sx];

            if (a == 0) {
                continue;                       /* 完全透明，保持背景 */
            }
            if (a >= 255) {
                put_pixel(x0 + ox, py, color);
            } else {
                blend_pixel(x0 + ox, py, color, a);
            }
        }
    }
}

/* 9.4 徽标光晕
 *     单个径向渐变：以徽标中心为圆心，alpha 从中心向外按 (r² - d²) / r² 平滑衰减，
 *     形成柔和的光晕（而不是一圈圈可见的阶梯）。
 *     逐行只需求出圆内左右边界，行内用平方距离判断，无需浮点与 sqrt。
 */

#define GLOW_MAX_ALPHA  30                  /* 光晕中心最大不透明度，刻意压低 */

/* 9.4.2 整片光晕 */
static void draw_logo_glow(int cx, int cy, int radius)
{
    const uint32_t max_alpha = GLOW_MAX_ALPHA;
    uint32_t       r2        = (uint32_t)(radius * radius);
    int            y;

    if (radius <= 0) {
        return;
    }

    for (y = cy - radius; y <= cy + radius; y++) {
        int      dy  = y - cy;
        uint32_t dy2 = (uint32_t)(dy * dy);
        int      half;

        if (dy2 > r2) {
            continue;
        }
        half = (int)isqrt(r2 - dy2);

        {
            int x;
            for (x = cx - half; x <= cx + half; x++) {
                int      dx  = x - cx;
                uint32_t d2  = dy2 + (uint32_t)(dx * dx);
                uint32_t a;

                if (d2 >= r2) {
                    continue;
                }
                a = (uint32_t)((uint64_t)(r2 - d2) * max_alpha / r2);
                if (a > 0) {
                    blend_pixel(x, y, COLOR_GLOW, a);
                }
            }
        }
    }
}

/* -----------------------------------------------------------------------------
 * 10. 启动加载界面（深色渐变背景 + 小徽标 + 旋转加载圈）
 *     静态部分只画一次；加载圈由 PIT 计时驱动逐帧重绘，循环不止。
 * -------------------------------------------------------------------------- */

/* 10.1 背景色计算
 *      背景是纯垂直渐变，同一行所有像素同色，因此只需按 y 算一次颜色。
 */
static uint32_t background_color_at(int y)
{
    uint32_t t = (uint32_t)((uint64_t)y * 255 / (uint64_t)g_height);
    uint32_t r = 8  + (uint32_t)((uint64_t)(20 - 8 ) * t / 255);
    uint32_t g = 10 + (uint32_t)((uint64_t)(24 - 10) * t / 255);
    uint32_t b = 22 + (uint32_t)((uint64_t)(42 - 22) * t / 255);

    return RGB(r, g, b);
}

/* 10.1.1 整屏铺背景 */
static void draw_background(void)
{
    int y;

    for (y = 0; y < g_height; y++) {
        fill_rect(0, y, g_width, 1, background_color_at(y));
    }
}

static void rgb565_lut_init(void)
{
    uint32_t i;

    for (i = 0; i < 65536; ++i) {
        uint32_t red   = (i >> 11) & 0x1F;
        uint32_t green = (i >> 5) & 0x3F;
        uint32_t blue  = i & 0x1F;

        red   = (red   << 3) | (red   >> 2);
        green = (green << 2) | (green >> 4);
        blue  = (blue  << 3) | (blue  >> 2);
        g_rgb565_lut[i] = RGB(red, green, blue);
    }
}

static void draw_wallpaper_background(void)
{
    uint32_t source_width = g_wallpaper_width;
    uint32_t source_height = g_wallpaper_height;
    uint32_t crop_x = 0;
    uint32_t crop_y = 0;
    uint32_t crop_width = source_width;
    uint32_t crop_height = source_height;
    uint32_t x_step;
    uint32_t y_step;
    uint32_t y_fixed = 0;
    int y;

    if (g_width <= 0 || g_height <= 0 ||
        source_width == 0 || source_height == 0) {
        return;
    }

#ifndef LUNAR_HOST_PREVIEW
    if (g_wallpaper_ready && g_width == WALLPAPER_BUF_W && g_height == WALLPAPER_BUF_H) {
        for (y = 0; y < g_height; ++y) {
            const uint32_t *src = g_wallpaper_buf + (size_t)y * WALLPAPER_BUF_W;
            uint32_t       *dst = g_fb + (size_t)y * (size_t)g_pitch;
            int             x;
            for (x = 0; x < g_width; ++x) {
                dst[x] = src[x];
            }
        }
        return;
    }
#endif

    if ((uint64_t)g_width * source_height >
        (uint64_t)g_height * source_width) {
        crop_height = (uint32_t)((uint64_t)source_width * g_height /
                                 (uint32_t)g_width);
        if (crop_height == 0) {
            crop_height = 1;
        }
        crop_y = (source_height - crop_height) / 2;
    } else {
        crop_width = (uint32_t)((uint64_t)source_height * g_width /
                                (uint32_t)g_height);
        if (crop_width == 0) {
            crop_width = 1;
        }
        crop_x = (source_width - crop_width) / 2;
    }

    x_step = (uint32_t)(((uint64_t)crop_width << 16) / (uint32_t)g_width);
    y_step = (uint32_t)(((uint64_t)crop_height << 16) / (uint32_t)g_height);
    for (y = 0; y < g_height; ++y) {
        uint32_t source_y = crop_y + (y_fixed >> 16);
        uint32_t x_fixed = 0;
        uint32_t *destination =
            g_fb + (size_t)y * (size_t)g_pitch;
        uint32_t source_row = source_y * source_width;
        int x;

        for (x = 0; x < g_width; ++x) {
            uint32_t source_x = crop_x + (x_fixed >> 16);
            uint16_t pixel = g_wallpaper_rgb565[source_row + source_x];

            destination[x] = g_rgb565_lut[pixel];
            x_fixed += x_step;
        }
        y_fixed += y_step;
    }

#ifndef LUNAR_HOST_PREVIEW
    if (g_width == WALLPAPER_BUF_W && g_height == WALLPAPER_BUF_H) {
        for (y = 0; y < g_height; ++y) {
            const uint32_t *src = g_fb + (size_t)y * (size_t)g_pitch;
            uint32_t       *dst = g_wallpaper_buf + (size_t)y * WALLPAPER_BUF_W;
            int             x;
            for (x = 0; x < g_width; ++x) {
                dst[x] = src[x];
            }
        }
        g_wallpaper_ready = 1;
    }
#endif
}

#ifndef LUNAR_HOST_PREVIEW
static void wallpaper_prerender(void)
{
    uint32_t source_width = g_wallpaper_width;
    uint32_t source_height = g_wallpaper_height;
    uint32_t crop_x = 0;
    uint32_t crop_y = 0;
    uint32_t crop_width = source_width;
    uint32_t crop_height = source_height;
    uint32_t x_step;
    uint32_t y_step;
    uint32_t y_fixed = 0;
    int y;

    if (g_wallpaper_ready) {
        return;
    }
    if (g_width != WALLPAPER_BUF_W || g_height != WALLPAPER_BUF_H) {
        return;
    }
    if (source_width == 0 || source_height == 0) {
        return;
    }

    if ((uint64_t)g_width * source_height >
        (uint64_t)g_height * source_width) {
        crop_height = (uint32_t)((uint64_t)source_width * g_height /
                                 (uint32_t)g_width);
        if (crop_height == 0) {
            crop_height = 1;
        }
        crop_y = (source_height - crop_height) / 2;
    } else {
        crop_width = (uint32_t)((uint64_t)source_height * g_width /
                                (uint32_t)g_height);
        if (crop_width == 0) {
            crop_width = 1;
        }
        crop_x = (source_width - crop_width) / 2;
    }

    x_step = (uint32_t)(((uint64_t)crop_width << 16) / (uint32_t)g_width);
    y_step = (uint32_t)(((uint64_t)crop_height << 16) / (uint32_t)g_height);
    for (y = 0; y < g_height; ++y) {
        uint32_t source_y = crop_y + (y_fixed >> 16);
        uint32_t x_fixed = 0;
        uint32_t *destination =
            g_wallpaper_buf + (size_t)y * WALLPAPER_BUF_W;
        uint32_t source_row = source_y * source_width;
        int x;

        for (x = 0; x < g_width; ++x) {
            uint32_t source_x = crop_x + (x_fixed >> 16);
            uint16_t pixel = g_wallpaper_rgb565[source_row + source_x];

            destination[x] = g_rgb565_lut[pixel];
            x_fixed += x_step;
        }
        y_fixed += y_step;
    }
    g_wallpaper_ready = 1;
}
#endif

/* 10.2 局部重绘背景
 *      加载圈每帧要擦掉上一帧，用这个函数把那一小块按同样的渐变填回去。
 *      比整屏重绘快得多，且因为逐行取色，不会出现色块接缝。
 */
static void background_rect(int x, int y, int w, int h)
{
    int i;

    if (x < 0) {
        w += x;
        x = 0;
    }
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (x + w > g_width) {
        w = g_width - x;
    }
    if (y + h > g_height) {
        h = g_height - y;
    }
    if (w <= 0 || h <= 0) {
        return;
    }

    for (i = 0; i < h; i++) {
        fill_rect(x, y + i, w, 1, background_color_at(y + i));
    }
}

/* 10.3 旋转加载圈（仿 Windows 11 启动画面的圆弧点阵）
 *     做法：一圈均布 DOT_COUNT 个实心小圆点，每帧点亮其中连续 2 个，
 *     弧头最亮、后一个暗一档，其余点保持暗态，看上去就是一段光弧绕圈旋转。
 *
 *     绘制顺序很关键：先把整圈暗点铺满，再叠亮点，否则亮点会被暗点覆盖。
 *     点位坐标用 45 度间隔的单位圆整数近似（基准 1000），因此不需要 libm。
 */
#define DOT_COUNT      8          /* 一圈 8 个点，相邻间隔 45 度 */
#define DOT_RADIUS     3          /* 单个点的半径，太小会看不清旋转 */

/* 8 个点的单位圆坐标（45 度间隔，sin45=cos45=0.707），
 * y 轴向下为正，故 sin 取负。点位从 3 点钟方向开始逆时针排列。 */
static const int k_dot_dx[DOT_COUNT] = {
     1000,   707,     0,  -707,
    -1000,  -707,     0,   707
};
static const int k_dot_dy[DOT_COUNT] = {
        0,  -707, -1000,  -707,
        0,   707,  1000,   707
};
static const int k_dot_norm = 1000;   /* 坐标基准值，用于把整数换算回像素 */

/* 10.3.1 画一个抗锯齿实心圆
 *        半径只有几个像素，若按整数半宽逐行填充，边缘会出现明显台阶。
 *        这里改用「距离平方」判断覆盖率：内部整像素直接填充，
 *        边界一圈按 (r2 + r - d2)/(2r + 1) 计算 alpha 做混合，
 *        相当于把边缘像素当作部分覆盖，视觉上平滑很多。
 */
static void fill_circle(int cx, int cy, int radius, uint32_t color)
{
    int dy;

    if (radius <= 0) {
        return;
    }
    for (dy = -radius - 1; dy <= radius + 1; dy++) {
        int dx;

        for (dx = -radius - 1; dx <= radius + 1; dx++) {
            int d2 = dx * dx + dy * dy;
            int r2 = radius * radius;

            if (d2 < r2 - radius) {
                put_pixel(cx + dx, cy + dy, color);
            } else if (d2 < r2 + radius) {
                int alpha = ((r2 + radius) - d2) * 255 / (2 * radius + 1);

                if (alpha > 0) {
                    blend_pixel(cx + dx, cy + dy, color, (uint32_t)alpha);
                }
            }
        }
    }
}

/* 10.3.2 画加载圈
 *       frame 是帧序号，相位 (frame % DOT_COUNT) 决定光弧位置。
 *       光弧固定 2 个点，弧头最亮、后一点暗一档，形成拖尾。
 */
static void draw_spinner_dots(int cx, int cy, int radius)
{
    int i;
    for (i = 0; i < DOT_COUNT; i++) {
        int px = cx + (k_dot_dx[i] * radius) / k_dot_norm;
        int py = cy + (k_dot_dy[i] * radius) / k_dot_norm;
        fill_circle(px, py, DOT_RADIUS, RGB(52, 52, 58));
    }
}

static void draw_spinner(int cx, int cy, int radius, int frame)
{
    int i;


    /* 再叠亮弧：弧头最亮，向后两个点逐渐变暗 */
    for (i = 0; i < 2; i++) {
        int      idx = (frame + i) % DOT_COUNT;
        int      px  = cx + (k_dot_dx[idx] * radius) / k_dot_norm;
        int      py  = cy + (k_dot_dy[idx] * radius) / k_dot_norm;
        uint32_t c;

        if (i == 0) {
            c = COLOR_BRAND;                    /* 弧头：品牌金色 */
        } else {
            c = RGB(0x8E, 0x84, 0x0E);          /* 尾点：暗一档 */
        }
        fill_circle(px, py, DOT_RADIUS, c);
    }
}

/* 10.5 加载界面整体布局（仿 Windows 11 启动画面）
 *      竖向结构（以 1920x1080 为例）：
 *        徽标    : 水平居中，中心在 42% 屏高，边长约 1/5 屏高（比旧版小很多）
 *        加载圈  : 徽标正下方，一圈 8 个实心点绕圈旋转
 *
 *      与旧版的区别：取消大号品牌字与进度条，让画面留白更多，
 *      视觉重心集中在「小徽标 + 旋转加载圈」。
 */
static int g_spin_cx;
static int g_spin_cy;
static int g_spin_r;
static int g_glow_cx;
static int g_glow_cy;
static int g_glow_r;

/* 加载圈底图快照：背景渐变与光晕在动画期间恒定不变，
 * 每帧重算（64 位除法 + isqrt + alpha 混合）会拖慢刷新。
 * 这里把「圈区域」的干净背景快照一次，之后每帧直接贴回，
 * 仅做单纯拷贝，省去逐像素重算。 */
#define SPIN_CACHE_DIM  72
static uint32_t g_spin_cache[SPIN_CACHE_DIM * SPIN_CACHE_DIM];
static int g_spin_cache_w;
static int g_spin_cache_h;

static void spin_cache_save(void)
{
    int margin = g_spin_r + DOT_RADIUS + 3;
    int bx     = g_spin_cx - margin;
    int by     = g_spin_cy - margin;
    int w      = margin * 2;
    int h      = margin * 2;
    int py;

    if (w > SPIN_CACHE_DIM) w = SPIN_CACHE_DIM;
    if (h > SPIN_CACHE_DIM) h = SPIN_CACHE_DIM;

    g_spin_cache_w = w;
    g_spin_cache_h = h;
    for (py = 0; py < h; py++) {
        const uint32_t *src = g_fb + (size_t)(by + py) * g_pitch + bx;
        uint32_t       *dst = g_spin_cache + (size_t)py * w;
        int px;
        for (px = 0; px < w; px++) {
            dst[px] = src[px];
        }
    }
}

static void spin_cache_restore(void)
{
    int margin = g_spin_r + DOT_RADIUS + 3;
    int bx     = g_spin_cx - margin;
    int by     = g_spin_cy - margin;
    int w      = g_spin_cache_w;
    int h      = g_spin_cache_h;
    int py;

    for (py = 0; py < h; py++) {
        uint32_t       *dst = g_fb + (size_t)(by + py) * g_pitch + bx;
        const uint32_t *src = g_spin_cache + (size_t)py * w;
        int px;
        for (px = 0; px < w; px++) {
            dst[px] = src[px];
        }
    }
}

/* 秒数绘制函数定义在 draw_loading_screen 之后，这里先声明，供首帧调用。 */

static void draw_loading_screen(void)
{
    int cx      = g_width / 2;
    int logo    = g_height / 7;
    int logo_cy = (g_height * 38) / 100;
    int spin_r  = 26;
    int spin_cy;

    if (logo < 100) logo = 100;
    if (logo > 200) logo = 200;
    if (g_height < 600) spin_r = 20;

    spin_cy = logo_cy + logo / 2 + 78;

    /* 10.5.1 背景 */
    draw_background();

    /* 10.5.2 先铺光晕再画徽标，徽标本体覆盖中心区域 */
    g_glow_cx = cx;
    g_glow_cy = logo_cy;
    g_glow_r  = logo / 2 + 110;

    draw_logo_glow(g_glow_cx, g_glow_cy, g_glow_r);
    draw_logo(cx, logo_cy, logo);

    /* 10.5.3 记录加载圈几何，供动画循环复用 */
    g_spin_cx  = cx;
    g_spin_cy  = spin_cy;
    g_spin_r   = spin_r;

    /* 10.5.4 快照干净底图（背景渐变+光晕，不含圆点），
     *       动画循环每帧贴回此快照即可，无需重算。 */
    draw_spinner_dots(g_spin_cx, g_spin_cy, g_spin_r);
    spin_cache_save();

    /* 10.5.5 首帧加载圈 */
    draw_spinner(g_spin_cx, g_spin_cy, g_spin_r, 0);

}

/* 10.6.1 启动动画循环
 *      每帧先用背景渐变擦掉旧圈所在的方形区域，再按新相位重画。
 *      累计到 total_ms 后返回，由调用者切换到登录界面。
 *      帧间隔由 PIT 计时控制（内核没有开中断，不能用定时中断驱动动画）。
 */
static void boot_animation(int total_ms)
{
    int frame   = 1;
    int elapsed = 0;

    while (elapsed < total_ms) {
        /* 贴回快照的干净底图（背景渐变+光晕），再按新相位重画圈。
         * 相比逐帧重算 background_rect + glow_rect，省去大量除法/isqrt。 */
        spin_cache_restore();

        draw_spinner(g_spin_cx, g_spin_cy, g_spin_r, frame);

        pit_wait_ms(20);
        elapsed += 20;
        frame++;
    }
}

/* -----------------------------------------------------------------------------
 * 10.7 登录界面（仿 Windows 11 登录页）
 *      竖向结构：
 *        徽标    : 屏幕上方偏中，尺寸比加载界面更小
 *        用户名  : 徽标正下方，较大字号
 *        密码框  : 用户名下方，带占位提示与边框
 *        提示    : 密码框下方的小字说明
 *        操作按钮: 屏幕右下角
 *
 *      密码框是可输入的：鼠标点击后获得焦点，键盘字符直接写入框内，
 *      末尾跟随一条闪烁的竖线光标（详见 10.10）。
 * -------------------------------------------------------------------------- */

/* 10.7.1 密码框
 *        一个圆角矩形边框 + 内部深色底 + 占位文字。
 *        占位文字用弱灰色，模仿 Windows 未聚焦时的提示样式。
 *        hint 传 0 表示不画占位文字（已聚焦或有内容时由调用者这样调用）。
 *        focused 为 1 时边框换成品牌色，作为「当前可输入」的视觉提示。
 *
 *        圆角半径 20px，高度 56px —— 半径正好等于 h/2，两端是完整的半圆，
 *        整体是一个细长的胶囊（pill）。
 *
 *        为什么不直接用 60px 半径：60px 要求高度 >= 120px，那样输入框会变成
 *        一个又高又胖的胶囊，与旁边的 120×34 按钮比例完全失衡。20px 在
 *        56px 高度上同样是「最大圆角」（h/2），视觉上更接近现代登录框。
 */
#define PWD_RADIUS 20
#define PWD_BORDER 2

static void draw_password_box(int x, int y, int w, int h, const char *hint,
                              int focused)
{
    fill_round_rect(x, y, w, h, PWD_RADIUS, RGB(26, 30, 44));
    draw_round_rect_thick(x, y, w, h, PWD_RADIUS, PWD_BORDER,
                          focused ? COLOR_BRAND : RGB(64, 70, 92));

    if (hint != 0) {
        int th = 18;
        int tx = x + 20;
        int ty = y + (h - th) / 2;

        draw_string(hint, tx, ty, COLOR_TEXT_MUTE, 18);
    }
}

/* 10.7.2 登录按钮
 *        品牌色圆角块 + 居中白字。仅静态展示，不做悬停/点击。
 */
static void draw_login_button(int x, int y, int w, int h, const char *label)
{
    fill_round_rect(x, y, w, h, h / 2, COLOR_BRAND);
    draw_string_center_fit(label, x + w / 2, y + 4,
                           RGB(20, 22, 30), 48, w - 24, h - 8);
}

/* 登录页右下角的圆角操作按钮。 */
#define LOGIN_ACTION_WIDTH  64
#define LOGIN_ACTION_HEIGHT 44
#define LOGIN_ACTION_GAP    10

static void draw_action_line(int x0, int y0, int x1, int y1, uint32_t color)
{
    int dx = x1 >= x0 ? x1 - x0 : x0 - x1;
    int sx = x0 < x1 ? 1 : -1;
    int dy = y1 >= y0 ? y0 - y1 : y1 - y0;
    int sy = y0 < y1 ? 1 : -1;
    int error = dx + dy;

    for (;;) {
        int twice;
        put_pixel(x0, y0, color);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        twice = 2 * error;
        if (twice >= dy) {
            error += dy;
            x0 += sx;
        }
        if (twice <= dx) {
            error += dx;
            y0 += sy;
        }
    }
}

static void draw_icon_alpha_24(const uint8_t *alpha, int x, int y,
                               uint32_t color)
{
    int row, col;

    for (row = 0; row < LOGIN_ICON_SIZE; row++) {
        for (col = 0; col < LOGIN_ICON_SIZE; col++) {
            uint32_t opacity = alpha[row * LOGIN_ICON_SIZE + col];
            if (opacity == 255) {
                put_pixel(x + col, y + row, color);
            } else if (opacity != 0) {
                blend_pixel(x + col, y + row, color, opacity);
            }
        }
    }
}

static void draw_login_action_button(int x, int y, int kind)
{
    int cx = x + LOGIN_ACTION_WIDTH / 2;
    int cy = y + LOGIN_ACTION_HEIGHT / 2;
    uint32_t icon = RGB(224, 230, 242);
    uint32_t bg = RGB(40, 44, 58);

    fill_round_rect(x, y, LOGIN_ACTION_WIDTH, LOGIN_ACTION_HEIGHT,
                    LOGIN_ACTION_HEIGHT / 2, bg);
    draw_round_rect(x, y, LOGIN_ACTION_WIDTH, LOGIN_ACTION_HEIGHT,
                    LOGIN_ACTION_HEIGHT / 2,
                    RGB(74, 80, 98));

    if (kind == 0) {
        /* 键盘：外框与简化按键。 */
        draw_round_rect(cx - 10, cy - 7, 20, 14, 3, icon);
        fill_rect(cx - 6, cy - 3, 3, 2, icon);
        fill_rect(cx - 1, cy - 3, 3, 2, icon);
        fill_rect(cx + 4, cy - 3, 3, 2, icon);
        fill_rect(cx - 6, cy + 1, 3, 2, icon);
        fill_rect(cx - 1, cy + 1, 8, 2, icon);
    } else if (kind == 1) {
        draw_icon_alpha_24(g_shutdown_icon_alpha,
                           cx - LOGIN_ICON_SIZE / 2,
                           cy - LOGIN_ICON_SIZE / 2, icon);
    } else {
        draw_icon_alpha_24(g_restart_icon_alpha,
                           cx - LOGIN_ICON_SIZE / 2,
                           cy - LOGIN_ICON_SIZE / 2, icon);
    }
}

/* 热区注册（定义在 10.9，这里先声明） */
static void login_hotzones(int pwd_x, int pwd_y, int pwd_w, int pwd_h,
                           int btn_x, int btn_y, int btn_w, int btn_h,
                           int actions_x, int actions_y);

/* 密码框重绘（定义在 10.10，这里先声明）
 * 密码框的内容随输入变化，因此不再由本函数直接画死，
 * 而是统一交给输入模块按「焦点 / 内容 / 光标闪烁」状态重绘。 */
static void password_box_render(void);

/* 输入模块回调（定义在 10.10，鼠标轮询负责把事件分发进来） */
static void keyboard_handle(uint8_t code);
static void installer_keyboard_handle(uint8_t code);
static void keyboard_led_update(void);
static void login_click(int x, int y);
static void login_submit(void);
static void desktop_enter(void);
static void desktop_click(int x, int y);
static void desktop_right_click(int x, int y);
static void desktop_pointer_down(int x, int y);
static void desktop_pointer_move(int x, int y);
static void desktop_pointer_up(int x, int y);
static void desktop_selection_toggle(int x0, int y0, int x1, int y1);
static void desktop_window_drag_by(int dx, int dy);
static int desktop_control_at(int x, int y);
static void hello_window_bounds(int *x, int *y, int *w, int *h);
static void file_manager_bounds(int *x, int *y, int *w, int *h);
static int browser_control_at(int x, int y);
static int browser_address_hit(int x, int y);
static void draw_file_manager_icon(int x, int y, int size);
static void system_power_off(void);
static void system_restart(void);
static void input_blink_tick(void);
static void keyboard_window_render(void);
static void keyboard_window_open(void);
static void keyboard_window_close(void);
static void keyboard_window_minimize(void);
static void keyboard_window_toggle_maximize(void);
static int keyboard_window_control_at(int x, int y);
static int keyboard_window_key_at(int x, int y);
static int keyboard_window_title_hit(int x, int y);
static int keyboard_window_covers_rect(int x, int y, int w, int h);
static int cursor_pick_id(int x, int y);
static void cursor_suspend(void);
static void cursor_resume(void);
static void mouse_apply_motion(int dx, int dy);
static void browser_address_render(void);
static void browser_address_refresh(void);
static void browser_address_input(char c);
static void browser_address_backspace(void);
static void browser_address_commit(void);
static void keyboard_window_toggle(void);
static void desktop_redraw(void);
static void desktop_tray_redraw(void);
static void desktop_network_poll(void);
static void keyboard_window_sync_underlay(int x, int y, int w, int h);

#define VK_MAX_KEYS 64
#define VK_WINDOW_BUFFER_WIDTH 960
#define VK_WINDOW_BUFFER_HEIGHT 560

enum {
    VK_KEY_CHARACTER,
    VK_KEY_BACKSPACE,
    VK_KEY_ENTER,
    VK_KEY_SHIFT,
    VK_KEY_CAPS_LOCK,
    VK_KEY_NUM_LOCK,
    VK_KEY_SCROLL_LOCK
};

typedef struct {
    int x, y, w, h;
    int type;
    char value;
} virtual_key;

static int g_keyboard_window_visible;
static int g_keyboard_window_minimized;
static int g_keyboard_window_maximized;
static int g_keyboard_window_dragging;
static int g_keyboard_window_x;
static int g_keyboard_window_y;
static int g_keyboard_window_w;
static int g_keyboard_window_h;
static int g_keyboard_shift;
static int g_keyboard_caps_lock;
static int g_keyboard_num_lock;
static int g_keyboard_scroll_lock;
static virtual_key g_virtual_keys[VK_MAX_KEYS];
static int g_virtual_key_count;
static int g_keyboard_underlay_valid;
static int g_keyboard_underlay_x;
static int g_keyboard_underlay_y;
static uint32_t g_keyboard_underlay[
    VK_WINDOW_BUFFER_WIDTH * VK_WINDOW_BUFFER_HEIGHT];
static uint32_t g_keyboard_window_pixels[
    VK_WINDOW_BUFFER_WIDTH * VK_WINDOW_BUFFER_HEIGHT];
static int g_keyboard_render_origin_x;
static int g_keyboard_render_origin_y;
static int g_pwd_focus;
static int g_caret_on = 1;
static uint32_t g_blink_acc;

static void password_box_render(void);
static void input_char(char c);
static void input_backspace(void);
static void login_submit(void);

#define BM32_WIDTH       5
#define BM32_OFFSET      2048u
#define BM32_MASK        0x01FFFFFFu
#define BM32_INVERSE_KEY 28483359u

static const char k_users_oas_bm32[] = "AOXE7AWTY4AYUXTAXX3XAY36S";
static const char k_powssd_oas_bm32[] = "ALDVPALK4OALSDNALZKM";

static int bm32_digit(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= '2' && c <= '7') {
        return c - '2' + 26;
    }
    return -1;
}

static int bm32_decode_codepoint(const char *encoded, uint32_t *codepoint)
{
    uint32_t value = 0;
    uint32_t delta;
    int i;

    if (encoded == 0 || codepoint == 0) {
        return -1;
    }
    for (i = 0; i < BM32_WIDTH; i++) {
        int digit;

        if (encoded[i] == 0) {
            return -1;
        }
        digit = bm32_digit(encoded[i]);
        if (digit < 0) {
            return -1;
        }
        value = (value << 5) | (uint32_t)digit;
    }

    delta = (value - BM32_OFFSET) & BM32_MASK;
    *codepoint = (uint32_t)(((uint64_t)delta * BM32_INVERSE_KEY) &
                            BM32_MASK);
    if (*codepoint > 0x10FFFF ||
        (*codepoint >= 0xD800 && *codepoint <= 0xDFFF)) {
        return -1;
    }
    return BM32_WIDTH;
}

static int bm32_string_width(const char *encoded, int font_height)
{
    int width = 0;

    if (encoded == 0) {
        return -1;
    }
    while (*encoded != 0) {
        uint32_t cp;

        if (bm32_decode_codepoint(encoded, &cp) < 0) {
            return -1;
        }
        encoded += BM32_WIDTH;
        if (cp == '\\') {
            break;
        }
        if (cp == 0) {
            return -1;
        }
        width += (cp < 127 || hzk_glyph_index(cp) < 0
                  ? 24 * font_height / 48 : font_height);
    }
    return width;
}

static int bm32_draw_string(const char *encoded, int x, int y,
                            uint32_t color, int font_height)
{
    int start = x;

    while (*encoded != 0) {
        uint32_t cp;

        if (bm32_decode_codepoint(encoded, &cp) < 0) {
            return -1;
        }
        encoded += BM32_WIDTH;
        if (cp == '\\') {
            break;
        }
        if (cp == 0) {
            return -1;
        }
        x += draw_codepoint(cp, x, y, color, font_height);
    }
    return x - start;
}

static int bm32_draw_string_center_fit(const char *encoded, int cx, int y,
                                       uint32_t color, int max_height,
                                       int max_width, int available_height)
{
    int font_height = normalized_font_height(max_height);
    int width;

    while (font_height > 16) {
        width = bm32_string_width(encoded, font_height);
        if (width < 0) {
            return -1;
        }
        if (width <= max_width && font_height <= available_height) {
            break;
        }
        font_height--;
    }

    width = bm32_string_width(encoded, font_height);
    if (width < 0) {
        return -1;
    }
    if (bm32_draw_string(encoded, cx - width / 2, y,
                         color, font_height) < 0) {
        return -1;
    }
    return width;
}

static int bm32_decode_ascii_record(const char *encoded, char *output,
                                    int capacity)
{
    int length = 0;

    if (encoded == 0 || output == 0 || capacity < 1) {
        return -1;
    }
    while (*encoded != 0) {
        uint32_t cp;

        if (bm32_decode_codepoint(encoded, &cp) < 0) {
            return -1;
        }
        encoded += BM32_WIDTH;
        if (cp == '\\') {
            break;
        }
        if (cp == 0 || cp > 0x7F || length >= capacity - 1) {
            return -1;
        }
        output[length++] = (char)cp;
    }
    output[length] = 0;
    return length;
}

/* 10.7.3 登录界面整体布局 */
static void draw_login_screen(void)
{
    int cx      = g_width / 2;
    int logo    = g_height / 9;
    int logo_cy = (g_height * 30) / 100;
    int card_w;
    int card_h;
    int card_x;
    int card_y;
    int actions_x;
    int actions_y;

    if (logo < 80)  logo = 80;
    if (logo > 150) logo = 150;

    /* 10.7.3.1 背景（沿用加载界面的同一套垂直渐变，切换时不会突兀） */
    draw_background();

    /* 10.7.3.2 徽标光晕 + 徽标 */
    draw_logo_glow(cx, logo_cy, logo / 2 + 80);
    draw_logo(cx, logo_cy, logo);

    /* 10.7.3.3 用户名来自 BM32 编码的 USERS.OAS 默认记录。 */
    if (bm32_draw_string_center_fit(k_users_oas_bm32, cx,
                                    logo_cy + logo / 2 + 44,
                                    COLOR_TEXT_LIGHT, 48,
                                    g_width - 96, 48) < 0) {
        serial_puts("[lunar] invalid BM32 username record\r\n");
        for (;;) {
            __asm__ __volatile__("cli; hlt");
        }
    }

    /* 10.7.3.4 密码框与登录按钮
     *        宽度随屏宽自适应，但限制在 320~420 之间，
     *        过窄时占位文字会被截断，过宽则显得松散。 */
    card_w = g_width / 5;
    if (card_w < 320) card_w = 320;
    if (card_w > 420) card_w = 420;
    card_h = 56;                        /* = 2 × PWD_RADIUS，两端为完整半圆 */

    card_x = cx - card_w / 2;
    card_y = logo_cy + logo / 2 + 150;
    actions_x = g_width - 24 - 3 * LOGIN_ACTION_WIDTH - 2 * LOGIN_ACTION_GAP;
    actions_y = g_height - LOGIN_ACTION_HEIGHT - 24;

    /* 注册热区：密码框 -> I-beam，按钮 -> 手形。
     * 必须在画密码框之前完成，因为 password_box_render 会读取这组坐标。 */
    login_hotzones(card_x, card_y, card_w, card_h,
                   card_x + card_w - 120, card_y + card_h + 16, 120, 34,
                   actions_x, actions_y);

    /* 按钮靠右对齐密码框右边缘，宽 120，与密码框留 16px 间距 */
    draw_login_button(card_x + card_w - 120, card_y + card_h + 16,
                      120, 34, "登录");

    draw_login_action_button(actions_x, actions_y, 0);
    draw_login_action_button(actions_x + LOGIN_ACTION_WIDTH + LOGIN_ACTION_GAP,
                             actions_y, 1);
    draw_login_action_button(actions_x + 2 * (LOGIN_ACTION_WIDTH + LOGIN_ACTION_GAP),
                             actions_y, 2);

    password_box_render();

    /* 光标由 kmain 在初始化鼠标后单独放置，本函数只负责静态画面 */
}

/* -----------------------------------------------------------------------------
 * 10.8 鼠标光标绘制（支持多光标与单色语义）
 *      资源来自 cursors.h（由 tools/gen_cursor.py 生成），含三种光标：
 *        CURSOR_ARROW  普通箭头（32bpp）
 *        CURSOR_IBEAM  文本输入竖线（1bpp 单色）
 *        CURSOR_HAND   链接/按钮手形（32bpp）
 *
 *      编码格式：每行是一串游程段，每段 5 字节 (count, B, G, R, A)，
 *      count == 0 表示该行结束。
 *
 *      A 的解释取决于 desc.mono：
 *        mono == 0（32bpp）：A 是 0~255 透明度，按 alpha 混合绘制。
 *        mono == 1（1bpp） ：A 是语义值：
 *            A == 0  透明
 *            A == 1  自适应前景：背景暗则画白、背景亮则画黑
 *            A == 2  反色：把背景颜色取反
 *          单色光标必须这样处理，否则纯黑 I-beam 在深色密码框上完全看不见。
 *
 *      游程编码让三种光标合计只占 2665 字节，比原始位图小得多。
 * -------------------------------------------------------------------------- */

static int g_cursor_id = CURSOR_ARROW;      /* 当前光标，默认箭头 */

/* 10.8.1 设置当前光标
 *        切换后由调用者负责重绘（本函数只改状态，不碰帧缓冲）。
 */
void cursor_set(int id)
{
    if (id < 0 || id >= CURSOR_COUNT) {
        return;
    }
    g_cursor_id = id;
}

/* 10.8.2 取当前光标描述符 */
static const cursor_desc *cursor_current(void)
{
    return &k_cursors[g_cursor_id];
}

/* 10.8.3 读取某点背景亮度，用于单色光标自适应配色
 *        返回 0~255 的近似亮度（RGB 加权和），越界按暗背景处理。
 */
static uint32_t cursor_bg_luma(int x, int y)
{
    uint32_t c;

    if (x < 0 || y < 0 || x >= g_width || y >= g_height) {
        return 0;
    }
    c = g_fb[(size_t)y * (size_t)g_pitch + (size_t)x];
    return ((c >> 16) & 0xFF) * 3 + ((c >> 8) & 0xFF) * 6 + (c & 0xFF);
}

/* 10.8.4 在 (x, y) 处绘制当前光标左上角 */
void cursor_draw(int x, int y)
{
    const cursor_desc *cd  = cursor_current();
    int                row;

    for (row = 0; row < cd->size; row++) {
        unsigned int p   = cd->row_off[row];
        unsigned int end = cd->row_off[row + 1];
        int          col = 0;

        while (p + 4 < end) {
            unsigned int count = cd->rle[p + 0];
            unsigned int b     = cd->rle[p + 1];
            unsigned int g     = cd->rle[p + 2];
            unsigned int r     = cd->rle[p + 3];
            unsigned int a     = cd->rle[p + 4];
            unsigned int i;

            if (count == 0) {
                break;                      /* 行结束标记 */
            }

            if (cd->mono == 0) {
                /* 32bpp：正常 alpha 混合 */
                if (a != 0) {
                    uint32_t color = RGB(r, g, b);

                    if (a >= 255) {
                        for (i = 0; i < count; i++) {
                            put_pixel(x + col + (int)i, y + row, color);
                        }
                    } else {
                        for (i = 0; i < count; i++) {
                            blend_pixel(x + col + (int)i, y + row, color, a);
                        }
                    }
                }
            } else {
                /* 单色：按语义与背景亮度决定颜色 */
                for (i = 0; i < count; i++) {
                    int      px = x + col + (int)i;
                    int      py = y + row;

                    if (a == 1) {
                        uint32_t luma  = cursor_bg_luma(px, py);
                        uint32_t color = (luma > 0x500) ? RGB(0, 0, 0)
                                                        : RGB(255, 255, 255);
                        put_pixel(px, py, color);
                    } else if (a == 2) {
                        if (px >= 0 && py >= 0 && px < g_width && py < g_height) {
                            uint32_t c = g_fb[(size_t)py * (size_t)g_pitch + (size_t)px];
                            put_pixel(px, py, (~c) & 0x00FFFFFFu);
                        }
                    }
                }
            }

            col += (int)count;
            p   += 5;
        }
    }
}

/* 10.8.5 按热点定位绘制
 *        调用者给出「希望热点落在哪个屏幕坐标」，本函数换算成左上角。
 *        三种光标热点不同：箭头 (0,0)、I-beam (15,16)、手形 (6,0)，
 *        因此热点必须从描述符里取，不能写死。 */
void cursor_draw_at_hotspot(int hot_x, int hot_y)
{
    const cursor_desc *cd = cursor_current();

    cursor_draw(hot_x - cd->hot_x, hot_y - cd->hot_y);
}

/* -----------------------------------------------------------------------------
 * 10.9 PS/2 鼠标驱动与动态光标
 *      本系统不安装 IDT/PIC 中断，因此鼠标采用「轮询」方式读取：
 *      主循环不断检查 8042 控制器状态端口，有数据就读一个字节。
 *
 *      数据包格式（标准 PS/2 三字节包，滚轮鼠标兼容）：
 *        byte0 : bit0 左键  bit1 右键  bit2 中键  bit3 恒为 1（同步位）
 *                bit4 X 符号  bit5 Y 符号  bit6/7 溢出
 *        byte1 : X 位移（8 位有符号，用 byte0 bit4 扩展符号）
 *        byte2 : Y 位移（8 位有符号，bit5 扩展；正数表示「向上」）
 *
 *      光标采用「先保存背景、再绘制」的方式：移动时把上次覆盖的区域
 *      还原回去，再在新位置保存背景并重画，避免整屏重绘造成闪烁。
 * -------------------------------------------------------------------------- */

#define PS2_DATA   0x60
#define PS2_STATUS 0x64

static int      g_cur_x;              /* 光标热点当前屏幕坐标 */
static int      g_cur_y;
static int      g_cursor_active;      /* 光标是否已放置（决定能否安全擦除） */
static int      g_cursor_suspend_depth;
static uint32_t g_cur_under[CURSOR_SIZE * CURSOR_SIZE];  /* 光标下方背景快照 */

static uint8_t  g_mouse_packet[3];    /* 正在拼装的鼠标数据包 */
static int      g_mouse_len;
static int      g_mouse_left;         /* 左键上一次的状态，用于检测按下沿 */
static int      g_mouse_right;        /* 右键上一次的状态，用于检测按下沿 */
static int      g_vmmouse_active;
static int      g_vmmouse_polling;

#define VMWARE_HYPERVISOR_MAGIC 0x564D5868u
#define VMWARE_HYPERVISOR_PORT 0x5658u
#define VMMOUSE_CMD_ABSPOINTER_DATA 39u
#define VMMOUSE_CMD_ABSPOINTER_STATUS 40u
#define VMMOUSE_CMD_ABSPOINTER_COMMAND 41u
#define VMMOUSE_CMD_ABSPOINTER_RESTRICT 86u
#define VMMOUSE_CMD_ENABLE 0x45414552u
#define VMMOUSE_CMD_REQUEST_ABSOLUTE 0x53424152u
#define VMMOUSE_VERSION_ID 0x3442554Au
#define VMMOUSE_ERROR_MASK 0xFFFF0000u
#define VMMOUSE_RELATIVE_PACKET 0x00010000u
#define VMMOUSE_LEFT_BUTTON 0x20u
#define VMMOUSE_RIGHT_BUTTON 0x10u
#define VMMOUSE_MIDDLE_BUTTON 0x08u

static void mouse_apply_motion(int dx, int dy);

static void mouse_left_button_update(int pressed)
{
    if (pressed == g_mouse_left) {
        return;
    }

    if (pressed) {
        login_click(g_cur_x, g_cur_y);
    } else if (g_desktop_window_dragging) {
        g_desktop_window_dragging = 0;
        g_desktop_window_drag_pending = 0;
        g_desktop_drag_window = 0;
    } else if (g_desktop_window_drag_pending) {
        g_desktop_window_drag_pending = 0;
        g_desktop_drag_window = 0;
        desktop_click(g_cur_x, g_cur_y);
    } else if (g_desktop_pointer_down) {
        desktop_pointer_up(g_cur_x, g_cur_y);
    } else if (g_keyboard_window_dragging) {
        g_keyboard_window_dragging = 0;
        desktop_tray_redraw();
    }
    g_mouse_left = pressed;
}

static int vmmouse_hypervisor_present(void)
{
    uint32_t eax = 0x40000000u;
    uint32_t ebx;
    uint32_t ecx;
    uint32_t edx;

    __asm__ __volatile__("cpuid"
                         : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    return ebx == 0x61774D56u && ecx == 0x4D566572u &&
           edx == 0x65726177u;
}

static uint32_t vmmouse_hypercall(uint32_t command, uint32_t argument,
                                 uint32_t *out_ebx, uint32_t *out_ecx,
                                 uint32_t *out_edx)
{
    uint32_t eax = VMWARE_HYPERVISOR_MAGIC;
    uint32_t ebx = argument;
    uint32_t ecx = command;
    uint32_t edx = VMWARE_HYPERVISOR_PORT;

    __asm__ __volatile__("inl %%dx, %%eax"
                         : "+a"(eax), "+b"(ebx), "+c"(ecx), "+d"(edx)
                         :
                         : "memory");
    if (out_ebx) {
        *out_ebx = ebx;
    }
    if (out_ecx) {
        *out_ecx = ecx;
    }
    if (out_edx) {
        *out_edx = edx;
    }
    return eax;
}

static int32_t vmmouse_signed_value(uint32_t value)
{
    if (value <= 0x7FFFFFFFu) {
        return (int32_t)value;
    }
    return -1 - (int32_t)(~value);
}

static int vmmouse_init(void)
{
    uint32_t status;
    uint32_t version;

    if (!vmmouse_hypervisor_present()) {
        return 0;
    }

    vmmouse_hypercall(VMMOUSE_CMD_ABSPOINTER_COMMAND, VMMOUSE_CMD_ENABLE,
                      0, 0, 0);
    status = vmmouse_hypercall(VMMOUSE_CMD_ABSPOINTER_STATUS, 0, 0, 0, 0);
    if ((status & 0xFFFFu) == 0 || (status & VMMOUSE_ERROR_MASK) ==
                                      VMMOUSE_ERROR_MASK) {
        return 0;
    }

    version = vmmouse_hypercall(VMMOUSE_CMD_ABSPOINTER_DATA, 1, 0, 0, 0);
    if (version != VMMOUSE_VERSION_ID) {
        vmmouse_hypercall(VMMOUSE_CMD_ABSPOINTER_COMMAND, 0xF5u, 0, 0, 0);
        return 0;
    }

    vmmouse_hypercall(VMMOUSE_CMD_ABSPOINTER_RESTRICT, 1, 0, 0, 0);
    vmmouse_hypercall(VMMOUSE_CMD_ABSPOINTER_COMMAND,
                      VMMOUSE_CMD_REQUEST_ABSOLUTE, 0, 0, 0);
    g_vmmouse_active = 1;
    return 1;
}

static void vmmouse_poll(void)
{
    int guard;

    if (!g_vmmouse_active || g_vmmouse_polling) {
        return;
    }

    g_vmmouse_polling = 1;
    for (guard = 0; guard < 8; ++guard) {
        uint32_t x;
        uint32_t y;
        uint32_t z;
        uint32_t status = vmmouse_hypercall(
            VMMOUSE_CMD_ABSPOINTER_STATUS, 0, 0, 0, 0);
        uint32_t queue_length = status & 0xFFFFu;

        if ((status & VMMOUSE_ERROR_MASK) == VMMOUSE_ERROR_MASK ||
            queue_length == 0 || (queue_length & 3u) != 0) {
            break;
        }

        status = vmmouse_hypercall(VMMOUSE_CMD_ABSPOINTER_DATA, 4,
                                   &x, &y, &z);
        if ((status & VMMOUSE_ERROR_MASK) == VMMOUSE_ERROR_MASK) {
            break;
        }

        if (status & VMMOUSE_RELATIVE_PACKET) {
            int dx = vmmouse_signed_value(x);
            int dy = vmmouse_signed_value(y);
            int pressed = (status & VMMOUSE_LEFT_BUTTON) != 0;
            int limit_x = g_width;
            int limit_y = g_height;

            if (dx > limit_x) dx = limit_x;
            if (dx < -limit_x) dx = -limit_x;
            if (dy > limit_y) dy = limit_y;
            if (dy < -limit_y) dy = -limit_y;
            mouse_apply_motion(dx, -dy);
            mouse_left_button_update(pressed);
            {
                int right_pressed =
                    (status & VMMOUSE_RIGHT_BUTTON) != 0;

                if (right_pressed != g_mouse_right) {
                    if (right_pressed) {
                        desktop_right_click(g_cur_x, g_cur_y);
                    }
                    g_mouse_right = right_pressed;
                }
            }
            continue;
        }

        {
            int target_x = (int)(((uint64_t)x * (uint64_t)(g_width - 1)) /
                                 0xFFFFu);
            int target_y = (int)(((uint64_t)y * (uint64_t)(g_height - 1)) /
                                 0xFFFFu);
            int dx = target_x - g_cur_x;
            int dy = target_y - g_cur_y;
            int pressed = (status & VMMOUSE_LEFT_BUTTON) != 0;
            int right_pressed =
                (status & VMMOUSE_RIGHT_BUTTON) != 0;

            mouse_apply_motion(dx, dy);
            mouse_left_button_update(pressed);
            if (right_pressed != g_mouse_right) {
                if (right_pressed) {
                    desktop_right_click(g_cur_x, g_cur_y);
                }
                g_mouse_right = right_pressed;
            }
        }
    }
    g_vmmouse_polling = 0;
}

/* 10.9.1 等待输入缓冲可写（bit1 清零），带超时避免无设备时死等 */
static int ps2_wait_write(void)
{
    int i;

    for (i = 0; i < 200000; i++) {
        if ((inb(PS2_STATUS) & 0x02) == 0) {
            return 1;
        }
    }
    return 0;
}

/* 10.9.2 等待输出缓冲有数据（bit0 置位），带超时 */
static int ps2_wait_read(void)
{
    int i;

    for (i = 0; i < 200000; i++) {
        if (inb(PS2_STATUS) & 0x01) {
            return 1;
        }
    }
    return 0;
}

/* 10.9.3 向控制器命令端口写一字节 */
static void ps2_cmd(uint8_t value)
{
    ps2_wait_write();
    outb(PS2_STATUS, value);
}

/* 10.9.4 向数据端口写一字节 */
static void ps2_data_out(uint8_t value)
{
    ps2_wait_write();
    outb(PS2_DATA, value);
}

/* 10.9.5 从数据端口读一字节，成功返回 1 */
static int ps2_data_in(uint8_t *value)
{
    if (!ps2_wait_read()) {
        return 0;
    }
    *value = inb(PS2_DATA);
    return 1;
}

/* 10.9.6 向鼠标发送命令并等待 ACK(0xFA) */
static int mouse_command(uint8_t cmd)
{
    uint8_t ack;

    ps2_cmd(0xD4);              /* 下一个字节发给辅助设备（鼠标） */
    ps2_data_out(cmd);
    if (!ps2_data_in(&ack)) {
        return 0;
    }
    return ack == 0xFA;
}

/* 10.9.7 初始化 8042 控制器，同时启用键盘与鼠标
 *        返回值：1 表示鼠标可用，0 表示无鼠标或鼠标初始化失败。
 *        键盘是否可用不影响返回值——键盘与鼠标是两个独立接口，
 *        鼠标坏掉时键盘仍应能输入，因此这里把两者分开处理。
 */
static int ps2_init(void)
{
    uint8_t dummy;
    int i;

    ps2_cmd(0xAD);              /* 先禁用键盘接口，清理状态 */
    ps2_cmd(0xA7);              /* 禁用第二 PS/2 端口 */

    /* 清空残留的输出缓冲，否则后续 ACK 会读到旧数据 */
    for (i = 0; i < 32; i++) {
        if (!ps2_data_in(&dummy)) {
            break;
        }
    }

    /* 启用第一 PS/2 端口（键盘），并让键盘开启扫描（0xF4）。
     * GRUB 退出时键盘状态不确定，可能处于关闭扫描或改过扫描码集的状态，
     * 这里显式发一次 0xF4，保证内核拿到的是标准 set 1 扫描码。 */
    ps2_cmd(0xAE);
    ps2_data_out(0xF4);

    /* 吃掉键盘回的 ACK(0xFA)，避免它被后续鼠标握手误读 */
    for (i = 0; i < 32; i++) {
        if (!ps2_data_in(&dummy)) {
            break;
        }
    }

    ps2_cmd(0xA8);              /* 启用辅助设备（鼠标） */

    if (!mouse_command(0xF6)) { /* 恢复默认参数 */
        return 0;
    }
    if (!mouse_command(0xF4)) { /* 开启数据上报 */
        return 0;
    }
    return 1;
}

enum {
    KEYBOARD_LED_IDLE,
    KEYBOARD_LED_WAIT_COMMAND_ACK,
    KEYBOARD_LED_WAIT_VALUE_ACK
};

static int g_keyboard_led_phase;
static int g_keyboard_led_retries;
static uint8_t g_keyboard_led_last_byte;
static uint8_t g_keyboard_led_sent_mask;

static uint8_t keyboard_led_mask(void)
{
    return (uint8_t)((g_keyboard_scroll_lock ? 0x01 : 0) |
                     (g_keyboard_num_lock ? 0x02 : 0) |
                     (g_keyboard_caps_lock ? 0x04 : 0));
}

static int keyboard_led_send(uint8_t value)
{
    if (!ps2_wait_write()) {
        serial_puts("[lunar] keyboard LED command timed out\r\n");
        return 0;
    }
    outb(PS2_DATA, value);
    g_keyboard_led_last_byte = value;
    return 1;
}

static void keyboard_led_update(void)
{
    if (g_keyboard_led_phase != KEYBOARD_LED_IDLE) {
        return;
    }
    if (!keyboard_led_send(0xED)) {
        return;
    }
    g_keyboard_led_phase = KEYBOARD_LED_WAIT_COMMAND_ACK;
    g_keyboard_led_retries = 0;
}

static void keyboard_led_handle_ack(void)
{
    if (g_keyboard_led_phase == KEYBOARD_LED_WAIT_COMMAND_ACK) {
        g_keyboard_led_sent_mask = keyboard_led_mask();
        if (keyboard_led_send(g_keyboard_led_sent_mask)) {
            g_keyboard_led_phase = KEYBOARD_LED_WAIT_VALUE_ACK;
            g_keyboard_led_retries = 0;
        } else {
            g_keyboard_led_phase = KEYBOARD_LED_IDLE;
        }
    } else if (g_keyboard_led_phase == KEYBOARD_LED_WAIT_VALUE_ACK) {
        g_keyboard_led_phase = KEYBOARD_LED_IDLE;
        g_keyboard_led_retries = 0;
        if (g_keyboard_led_sent_mask != keyboard_led_mask()) {
            keyboard_led_update();
        }
    }
}

static void keyboard_led_handle_resend(void)
{
    if (g_keyboard_led_phase == KEYBOARD_LED_IDLE) {
        return;
    }
    if (g_keyboard_led_retries >= 3) {
        serial_puts("[lunar] keyboard rejected LED command\r\n");
        g_keyboard_led_phase = KEYBOARD_LED_IDLE;
        g_keyboard_led_retries = 0;
        return;
    }
    g_keyboard_led_retries++;
    if (!keyboard_led_send(g_keyboard_led_last_byte)) {
        g_keyboard_led_phase = KEYBOARD_LED_IDLE;
        g_keyboard_led_retries = 0;
    }
}

/* 10.9.8 登录界面热区（用于切换光标形状）
 *        与 draw_login_screen 中的布局保持一致：
 *          密码框 -> I-beam
 *          登录按钮 -> 手形
 *          其他区域 -> 普通箭头
 */
static int g_pwd_x, g_pwd_y, g_pwd_w, g_pwd_h;
static int g_btn_x, g_btn_y, g_btn_w, g_btn_h;
static int g_actions_x, g_actions_y;

static void login_hotzones(int pwd_x, int pwd_y, int pwd_w, int pwd_h,
                           int btn_x, int btn_y, int btn_w, int btn_h,
                           int actions_x, int actions_y)
{
    g_pwd_x = pwd_x; g_pwd_y = pwd_y; g_pwd_w = pwd_w; g_pwd_h = pwd_h;
    g_btn_x = btn_x; g_btn_y = btn_y; g_btn_w = btn_w; g_btn_h = btn_h;
    g_actions_x = actions_x; g_actions_y = actions_y;
}

static int inside(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

#define DESKTOP_BAR_HEIGHT       52
#define DESKTOP_BAR_RADIUS       18
#define DESKTOP_START_X          16
#define DESKTOP_START_W          44
#define DESKTOP_START_H          36
#define DESKTOP_ICON_X           18
#define DESKTOP_ICON_TOP         18
#define DESKTOP_ICON_STEP        108
#define DESKTOP_ICON_SIZE        48
#define DESKTOP_ICON_COUNT       4
#define DESKTOP_ICON_HIT_X       0
#define DESKTOP_ICON_HIT_W       92
#define DESKTOP_ICON_HIT_Y_PAD   4
#define DESKTOP_ICON_HIT_H       82
#define DESKTOP_DOUBLE_CLICK_TICKS (PIT_HZ / 2u)
#define DESKTOP_NOTICE_HELLO     1
#define DESKTOP_NOTICE_STORAGE   2
#define DESKTOP_BROWSER_X        68
#define DESKTOP_BROWSER_W        44
#define DESKTOP_TASK_BUTTON_X    120
#define DESKTOP_TASK_BUTTON_GAP  4
#define HELLO_WINDOW_WIDTH       680
#define HELLO_WINDOW_HEIGHT      420
#define FILE_MANAGER_WINDOW_WIDTH 820
#define FILE_MANAGER_WINDOW_HEIGHT 560
#define DESKTOP_CONTEXT_MENU_W   192
#define DESKTOP_CONTEXT_ROW_H    36
#define DESKTOP_SHOW_W           24
#define DESKTOP_EXPAND_W         36
#define DESKTOP_TRAY_BUTTON_W    36
#define DESKTOP_IME_BUTTON_W     48
#define DESKTOP_CLOCK_W          96
#define DESKTOP_TRAY_GAP         4
#define DESKTOP_MENU_X           16
#define DESKTOP_MENU_W           276
#define DESKTOP_MENU_ROW_H       44
#define DESKTOP_MENU_PAD         10
#define DESKTOP_PROGRAMS_W       220
#define DESKTOP_PROGRAMS_ROW_H   42
#define DESKTOP_PROGRAMS_PAD     8
#define DESKTOP_PROGRAMS_H       (DESKTOP_PROGRAMS_PAD * 2 + 4 * DESKTOP_PROGRAMS_ROW_H)
#define DESKTOP_MENU_HEIGHT      (DESKTOP_MENU_PAD * 2 + 3 * DESKTOP_MENU_ROW_H)
#define BROWSER_CONTROL_W        30
#define BROWSER_CONTROL_H        28
#define TRAY_POPUP_W             320
#define TRAY_POPUP_H             80
#define TRAY_POPUP_MINIMIZED_H   122
#define NETWORK_POPUP_W          284
#define NETWORK_POPUP_H          100
#define VOLUME_POPUP_W           260
#define VOLUME_POPUP_H           118

enum {
    BROWSER_CONTROL_NONE = -1,
    BROWSER_CONTROL_MINIMIZE,
    BROWSER_CONTROL_MAXIMIZE,
    BROWSER_CONTROL_CLOSE
};

enum {
    FILE_MANAGER_VIEW_USER,
    FILE_MANAGER_VIEW_COMPUTER,
    FILE_MANAGER_VIEW_RECYCLE,
    FILE_MANAGER_VIEW_COUNT
};

enum {
    DESKTOP_WINDOW_BROWSER = 1,
    DESKTOP_WINDOW_HELLO,
    DESKTOP_WINDOW_FILES,
    DESKTOP_WINDOW_NOTEPAD
};

enum {
    DESKTOP_TASK_BROWSER,
    DESKTOP_TASK_HELLO,
    DESKTOP_TASK_FILES,
    DESKTOP_TASK_NOTEPAD,
    DESKTOP_TASK_KEYBOARD,
    DESKTOP_TASK_COUNT
};

static int desktop_bar_y(void)
{
    return g_height - DESKTOP_BAR_HEIGHT;
}

static int desktop_start_y(void)
{
    return desktop_bar_y() + 8;
}

static int desktop_show_x(void)
{
    return g_width - DESKTOP_SHOW_W - 4;
}

static int desktop_expand_x(void)
{
    return desktop_show_x() - DESKTOP_EXPAND_W - 8;
}

static int desktop_clock_x(void)
{
    return desktop_expand_x() - DESKTOP_CLOCK_W - 8;
}

static int tray_popup_minimized_count(void)
{
    return (g_browser_open && g_browser_minimized) +
           (g_hello_window_visible && g_hello_window_minimized) +
           (g_file_manager_visible && g_file_manager_minimized) +
           (g_notepad_visible && g_notepad_minimized) +
           (g_keyboard_window_visible && g_keyboard_window_minimized);
}

static int tray_popup_height(void)
{
    return tray_popup_minimized_count() > 0
         ? TRAY_POPUP_MINIMIZED_H : TRAY_POPUP_H;
}

static int desktop_tray_x(void)
{
    return desktop_clock_x() -
           (3 * DESKTOP_TRAY_BUTTON_W + DESKTOP_IME_BUTTON_W +
            4 * DESKTOP_TRAY_GAP) - 8;
}

static int desktop_tray_button_x(int index)
{
    return desktop_tray_x() + index *
           (DESKTOP_TRAY_BUTTON_W + DESKTOP_TRAY_GAP);
}

static int desktop_task_button_x(int task)
{
    int button_x = DESKTOP_TASK_BUTTON_X;

    if (g_browser_open) {
        if (task == DESKTOP_TASK_BROWSER) {
            return button_x;
        }
        button_x += DESKTOP_TRAY_BUTTON_W + DESKTOP_TASK_BUTTON_GAP;
    }
    if (g_hello_window_visible) {
        if (task == DESKTOP_TASK_HELLO) {
            return button_x;
        }
        button_x += DESKTOP_TRAY_BUTTON_W + DESKTOP_TASK_BUTTON_GAP;
    }
    if (g_file_manager_visible) {
        if (task == DESKTOP_TASK_FILES) {
            return button_x;
        }
        button_x += DESKTOP_TRAY_BUTTON_W + DESKTOP_TASK_BUTTON_GAP;
    }
    if (g_notepad_visible) {
        if (task == DESKTOP_TASK_NOTEPAD) {
            return button_x;
        }
        button_x += DESKTOP_TRAY_BUTTON_W + DESKTOP_TASK_BUTTON_GAP;
    }
    if (g_keyboard_window_visible && task == DESKTOP_TASK_KEYBOARD) {
        return button_x;
    }
    return -1;
}

static int desktop_task_button_at(int x, int y)
{
    int task;

    for (task = 0; task < DESKTOP_TASK_COUNT; ++task) {
        int button_x = desktop_task_button_x(task);

        if (button_x >= 0 &&
            inside(x, y, button_x, desktop_start_y(),
                   DESKTOP_TRAY_BUTTON_W, DESKTOP_START_H)) {
            return task;
        }
    }
    return -1;
}

static void draw_desktop_clock(void)
{
    int button_y = desktop_start_y();

    draw_string(g_clock_time, desktop_clock_x(), button_y + 3,
                RGB(246, 248, 252), 16);
    draw_string(g_clock_date, desktop_clock_x(), button_y + 23,
                RGB(224, 232, 238), 16);
}

static int tray_popup_x(void)
{
    return g_width - TRAY_POPUP_W - 12;
}

static int tray_popup_y(void)
{
    int y = desktop_bar_y() - tray_popup_height() - 8;

    return y < 8 ? 8 : y;
}

static int tray_popup_program_x(int index)
{
    return tray_popup_x() + 12 + index * 56;
}

static int tray_popup_program_at(int x, int y)
{
    int item_x;
    int item = 0;

    if (g_browser_open && g_browser_minimized) {
        item_x = tray_popup_program_x(item++);
        if (inside(x, y, item_x, tray_popup_y() + 10, 48, 48)) {
            return DESKTOP_TASK_BROWSER;
        }
    }
    if (g_hello_window_visible && g_hello_window_minimized) {
        item_x = tray_popup_program_x(item++);
        if (inside(x, y, item_x, tray_popup_y() + 10, 48, 48)) {
            return DESKTOP_TASK_HELLO;
        }
    }
    if (g_file_manager_visible && g_file_manager_minimized) {
        item_x = tray_popup_program_x(item++);
        if (inside(x, y, item_x, tray_popup_y() + 10, 48, 48)) {
            return DESKTOP_TASK_FILES;
        }
    }
    if (g_notepad_visible && g_notepad_minimized) {
        item_x = tray_popup_program_x(item++);
        if (inside(x, y, item_x, tray_popup_y() + 10, 48, 48)) {
            return DESKTOP_TASK_NOTEPAD;
        }
    }
    if (g_keyboard_window_visible && g_keyboard_window_minimized) {
        item_x = tray_popup_program_x(item);
        if (inside(x, y, item_x, tray_popup_y() + 10, 48, 48)) {
            return DESKTOP_TASK_KEYBOARD;
        }
    }
    return -1;
}

static int network_popup_x(void)
{
    int x = g_width - NETWORK_POPUP_W - 12;

    return x < 8 ? 8 : x;
}

static int network_popup_y(void)
{
    int y = desktop_bar_y() - NETWORK_POPUP_H - 8;

    return y < 8 ? 8 : y;
}

static int volume_popup_x(void)
{
    int x = g_width - VOLUME_POPUP_W - 12;

    return x < 8 ? 8 : x;
}

static int volume_popup_y(void)
{
    int y = desktop_bar_y() - VOLUME_POPUP_H - 8;

    return y < 8 ? 8 : y;
}

static int desktop_menu_y(void)
{
    int y = desktop_bar_y() - DESKTOP_MENU_HEIGHT - 8;

    return y < 8 ? 8 : y;
}

static int desktop_programs_x(void)
{
    int x = DESKTOP_MENU_X + DESKTOP_MENU_W + 8;

    if (x + DESKTOP_PROGRAMS_W > g_width - 8) {
        x = g_width - DESKTOP_PROGRAMS_W - 8;
    }
    return x < 8 ? 8 : x;
}

static int desktop_programs_y(void)
{
    int y = desktop_bar_y() - DESKTOP_PROGRAMS_H - 8;

    return y < 8 ? 8 : y;
}

static int desktop_program_item_at(int x, int y)
{
    int item;

    if (!g_start_menu_open || !g_programs_menu_open ||
        !inside(x, y, desktop_programs_x(), desktop_programs_y(),
                DESKTOP_PROGRAMS_W, DESKTOP_PROGRAMS_H)) {
        return -1;
    }
    item = (y - desktop_programs_y() - DESKTOP_PROGRAMS_PAD) /
           DESKTOP_PROGRAMS_ROW_H;
    return item >= 0 && item < 4 ? item : -1;
}

static void browser_window_bounds(int *x, int *y, int *w, int *h)
{
    if (g_browser_maximized) {
        *x = 8;
        *y = 8;
        *w = g_width - 16;
        *h = g_height - DESKTOP_BAR_HEIGHT - 16;
        return;
    }

    *x = g_browser_x;
    *y = g_browser_y;
    *w = g_browser_w;
    *h = g_browser_h;
}

static int desktop_window_open_state(int window)
{
    switch (window) {
    case DESKTOP_WINDOW_BROWSER: return g_browser_open;
    case DESKTOP_WINDOW_HELLO: return g_hello_window_visible;
    case DESKTOP_WINDOW_FILES: return g_file_manager_visible;
    case DESKTOP_WINDOW_NOTEPAD: return g_notepad_visible;
    default: return 0;
    }
}

static int desktop_window_minimized_state(int window)
{
    switch (window) {
    case DESKTOP_WINDOW_BROWSER: return g_browser_minimized;
    case DESKTOP_WINDOW_HELLO: return g_hello_window_minimized;
    case DESKTOP_WINDOW_FILES: return g_file_manager_minimized;
    case DESKTOP_WINDOW_NOTEPAD: return g_notepad_minimized;
    default: return 1;
    }
}

static void desktop_window_bounds(int window, int *x, int *y,
                                  int *w, int *h)
{
    switch (window) {
    case DESKTOP_WINDOW_BROWSER:
        browser_window_bounds(x, y, w, h);
        break;
    case DESKTOP_WINDOW_HELLO:
        hello_window_bounds(x, y, w, h);
        break;
    case DESKTOP_WINDOW_FILES:
        file_manager_bounds(x, y, w, h);
        break;
    case DESKTOP_WINDOW_NOTEPAD:
        if (g_notepad_maximized) {
            *x = 8;
            *y = 8;
            *w = g_width - 16;
            *h = g_height - DESKTOP_BAR_HEIGHT - 16;
        } else {
            *x = g_notepad_x;
            *y = g_notepad_y;
            *w = g_notepad_w;
            *h = g_notepad_h;
        }
        break;
    default:
        *x = 0;
        *y = 0;
        *w = 0;
        *h = 0;
        break;
    }
}

static void desktop_window_raise(int window)
{
    int i;

    if (!desktop_window_open_state(window)) {
        return;
    }
    if (window != DESKTOP_WINDOW_BROWSER) {
        g_browser_address_focus = 0;
    }
    if (window != DESKTOP_WINDOW_NOTEPAD) {
        g_notepad_focus = 0;
    }
    for (i = 0; i < g_window_z_count; ++i) {
        if (g_window_z_order[i] == window) {
            int j;
            for (j = i; j + 1 < g_window_z_count; ++j) {
                g_window_z_order[j] = g_window_z_order[j + 1];
            }
            --g_window_z_count;
            break;
        }
    }
    if (g_window_z_count < 4) {
        g_window_z_order[g_window_z_count++] = window;
    }
}

static void desktop_window_remove(int window)
{
    int i;

    for (i = 0; i < g_window_z_count; ++i) {
        if (g_window_z_order[i] == window) {
            int j;
            for (j = i; j + 1 < g_window_z_count; ++j) {
                g_window_z_order[j] = g_window_z_order[j + 1];
            }
            --g_window_z_count;
            return;
        }
    }
}

static int desktop_window_top(void)
{
    int i;

    for (i = g_window_z_count - 1; i >= 0; --i) {
        int window = g_window_z_order[i];
        if (desktop_window_open_state(window) &&
            !desktop_window_minimized_state(window)) {
            return window;
        }
    }
    return 0;
}

static int desktop_window_at(int x, int y)
{
    int i;

    for (i = g_window_z_count - 1; i >= 0; --i) {
        int window = g_window_z_order[i];
        int win_x, win_y, win_w, win_h;

        if (!desktop_window_open_state(window) ||
            desktop_window_minimized_state(window)) {
            continue;
        }
        desktop_window_bounds(window, &win_x, &win_y, &win_w, &win_h);
        if (inside(x, y, win_x, win_y, win_w, win_h)) {
            return window;
        }
    }
    return 0;
}

static int desktop_window_maximized(int window)
{
    switch (window) {
    case DESKTOP_WINDOW_BROWSER: return g_browser_maximized;
    case DESKTOP_WINDOW_HELLO: return g_hello_window_maximized;
    case DESKTOP_WINDOW_FILES: return g_file_manager_maximized;
    case DESKTOP_WINDOW_NOTEPAD: return g_notepad_maximized;
    default: return 1;
    }
}

static void desktop_window_set_position(int window, int x, int y)
{
    switch (window) {
    case DESKTOP_WINDOW_BROWSER:
        g_browser_x = x;
        g_browser_y = y;
        break;
    case DESKTOP_WINDOW_HELLO:
        g_hello_window_x = x;
        g_hello_window_y = y;
        break;
    case DESKTOP_WINDOW_FILES:
        g_file_manager_x = x;
        g_file_manager_y = y;
        break;
    case DESKTOP_WINDOW_NOTEPAD:
        g_notepad_x = x;
        g_notepad_y = y;
        break;
    default:
        break;
    }
}

static void desktop_window_drag_by(int dx, int dy)
{
    int x, y, w, h;
    int max_x, max_y;
    int new_x, new_y;

    if (!g_desktop_window_dragging ||
        desktop_window_maximized(g_desktop_drag_window)) {
        return;
    }

    desktop_window_bounds(g_desktop_drag_window, &x, &y, &w, &h);
    max_x = g_width - w - 8;
    max_y = desktop_bar_y() - h - 8;
    if (max_x < 8) max_x = 8;
    if (max_y < 8) max_y = 8;
    new_x = x + dx;
    new_y = y + dy;
    if (new_x < 8) new_x = 8;
    if (new_y < 8) new_y = 8;
    if (new_x > max_x) new_x = max_x;
    if (new_y > max_y) new_y = max_y;
    if (new_x == x && new_y == y) {
        return;
    }

    desktop_window_set_position(g_desktop_drag_window, new_x, new_y);
    desktop_redraw();
}

static void hello_window_bounds(int *x, int *y, int *w, int *h)
{
    if (g_hello_window_maximized) {
        *x = 8;
        *y = 8;
        *w = g_width - 16;
        *h = g_height - DESKTOP_BAR_HEIGHT - 16;
        return;
    }

    *x = g_hello_window_x;
    *y = g_hello_window_y;
    *w = g_hello_window_w;
    *h = g_hello_window_h;
}

static void hello_window_open(void)
{
    g_hello_window_visible = 1;
    g_hello_window_minimized = 0;
    g_browser_address_focus = 0;
    g_notepad_focus = 0;
    desktop_window_raise(DESKTOP_WINDOW_HELLO);
    g_show_desktop_active = 0;
    g_start_menu_open = 0;
    g_programs_menu_open = 0;
    g_tray_open = 0;
    g_network_popup_open = 0;
    g_volume_popup_open = 0;
    g_desktop_context_open = 0;
}

static int hello_window_control_at(int x, int y)
{
    int win_x, win_y, win_w, win_h;
    int control_y;

    if (!g_hello_window_visible || g_hello_window_minimized) {
        return BROWSER_CONTROL_NONE;
    }
    hello_window_bounds(&win_x, &win_y, &win_w, &win_h);
    control_y = win_y + 7;
    if (inside(x, y, win_x + win_w - 102, control_y,
               BROWSER_CONTROL_W, BROWSER_CONTROL_H)) {
        return BROWSER_CONTROL_MINIMIZE;
    }
    if (inside(x, y, win_x + win_w - 70, control_y,
               BROWSER_CONTROL_W, BROWSER_CONTROL_H)) {
        return BROWSER_CONTROL_MAXIMIZE;
    }
    if (inside(x, y, win_x + win_w - 38, control_y,
               BROWSER_CONTROL_W, BROWSER_CONTROL_H)) {
        return BROWSER_CONTROL_CLOSE;
    }
    return BROWSER_CONTROL_NONE;
}

static void file_manager_bounds(int *x, int *y, int *w, int *h)
{
    if (g_file_manager_maximized) {
        *x = 8;
        *y = 8;
        *w = g_width - 16;
        *h = g_height - DESKTOP_BAR_HEIGHT - 16;
        return;
    }

    *x = g_file_manager_x;
    *y = g_file_manager_y;
    *w = g_file_manager_w;
    *h = g_file_manager_h;
}

static void browser_window_open(void)
{
    if (!g_browser_open) {
        g_browser_w = g_width - 64;
        if (g_browser_w > 760) g_browser_w = 760;
        if (g_browser_w < 320) g_browser_w = g_width - 16;
        g_browser_h = g_height - 96;
        if (g_browser_h > 520) g_browser_h = 520;
        if (g_browser_h < 240) g_browser_h = g_height - 16;
        g_browser_x = (g_width - g_browser_w) / 2 + 48;
        g_browser_y = (g_height - g_browser_h) / 2 - 32;
        if (g_browser_x + g_browser_w > g_width - 8) {
            g_browser_x = g_width - g_browser_w - 8;
        }
        if (g_browser_x < 8) g_browser_x = 8;
        if (g_browser_y < 8) g_browser_y = 8;
        g_browser_open = 1;
        g_browser_maximized = 0;
    }
    g_browser_minimized = 0;
    g_browser_address_focus = 1;
    g_notepad_focus = 0;
    g_browser_was_minimized = 0;
    g_show_desktop_active = 0;
    desktop_window_raise(DESKTOP_WINDOW_BROWSER);
    g_start_menu_open = 0;
    g_programs_menu_open = 0;
    g_tray_open = 0;
    g_network_popup_open = 0;
    g_volume_popup_open = 0;
    g_desktop_context_open = 0;
}

static void notepad_window_bounds(int *x, int *y, int *w, int *h)
{
    if (g_notepad_maximized) {
        *x = 8;
        *y = 8;
        *w = g_width - 16;
        *h = g_height - DESKTOP_BAR_HEIGHT - 16;
        return;
    }
    *x = g_notepad_x;
    *y = g_notepad_y;
    *w = g_notepad_w;
    *h = g_notepad_h;
}

static void notepad_window_open(void)
{
    if (g_notepad_w < 1 || g_notepad_h < 1) {
        g_notepad_w = g_width - 64;
        if (g_notepad_w > 720) g_notepad_w = 720;
        if (g_notepad_w < 360) g_notepad_w = g_width - 16;
        g_notepad_h = g_height - 112;
        if (g_notepad_h > 500) g_notepad_h = 500;
        if (g_notepad_h < 260) g_notepad_h = g_height - 16;
        g_notepad_x = (g_width - g_notepad_w) / 2 - 48;
        g_notepad_y = (g_height - g_notepad_h) / 2 + 36;
        if (g_notepad_x < 8) g_notepad_x = 8;
        if (g_notepad_y + g_notepad_h > desktop_bar_y() - 8) {
            g_notepad_y = desktop_bar_y() - g_notepad_h - 8;
        }
        if (g_notepad_y < 8) g_notepad_y = 8;
    }
    g_notepad_visible = 1;
    g_notepad_minimized = 0;
    g_notepad_focus = 1;
    g_browser_address_focus = 0;
    g_show_desktop_active = 0;
    desktop_window_raise(DESKTOP_WINDOW_NOTEPAD);
    g_start_menu_open = 0;
    g_programs_menu_open = 0;
    g_tray_open = 0;
    g_network_popup_open = 0;
    g_volume_popup_open = 0;
    g_desktop_context_open = 0;
}

static void notepad_insert_character(char c)
{
    if (!g_notepad_visible || g_notepad_minimized ||
        !g_notepad_focus || g_notepad_text_len >=
        (int)sizeof(g_notepad_text) - 1) {
        return;
    }
    if (c != '\n' && (c < 32 || c > 126)) {
        return;
    }
    g_notepad_text[g_notepad_text_len++] = c;
    g_notepad_text[g_notepad_text_len] = 0;
    desktop_redraw();
}

static void notepad_backspace(void)
{
    if (!g_notepad_visible || g_notepad_minimized ||
        !g_notepad_focus || g_notepad_text_len == 0) {
        return;
    }
    --g_notepad_text_len;
    while (g_notepad_text_len > 0 &&
           ((uint8_t)g_notepad_text[g_notepad_text_len] & 0xC0) == 0x80) {
        --g_notepad_text_len;
    }
    g_notepad_text[g_notepad_text_len] = 0;
    desktop_redraw();
}

static void file_manager_open(int view)
{
    if (view < 0 || view >= FILE_MANAGER_VIEW_COUNT) {
        return;
    }
    if (g_file_manager_w < 1 || g_file_manager_h < 1) {
        g_file_manager_w = g_width - 32;
        if (g_file_manager_w > FILE_MANAGER_WINDOW_WIDTH) {
            g_file_manager_w = FILE_MANAGER_WINDOW_WIDTH;
        }
        if (g_file_manager_w < 400) {
            g_file_manager_w = g_width - 16;
        }
        g_file_manager_h = g_height - 96;
        if (g_file_manager_h > FILE_MANAGER_WINDOW_HEIGHT) {
            g_file_manager_h = FILE_MANAGER_WINDOW_HEIGHT;
        }
        if (g_file_manager_h < 300) {
            g_file_manager_h = g_height - 16;
        }
        g_file_manager_x = (g_width - g_file_manager_w) / 2;
        g_file_manager_x -= 48;
        g_file_manager_y = (g_height - g_file_manager_h) / 2 + 32;
        if (g_file_manager_x < 8) g_file_manager_x = 8;
        if (g_file_manager_y + g_file_manager_h > desktop_bar_y() - 8) {
            g_file_manager_y = desktop_bar_y() - g_file_manager_h - 8;
        }
        if (g_file_manager_y < 8) g_file_manager_y = 8;
    }

    g_file_manager_view = view;
    g_file_manager_visible = 1;
    g_file_manager_minimized = 0;
    g_browser_address_focus = 0;
    g_notepad_focus = 0;
    desktop_window_raise(DESKTOP_WINDOW_FILES);
    g_show_desktop_active = 0;
    g_start_menu_open = 0;
    g_programs_menu_open = 0;
    g_tray_open = 0;
    g_network_popup_open = 0;
    g_volume_popup_open = 0;
    g_desktop_context_open = 0;
}

static int file_manager_control_at(int x, int y)
{
    int win_x, win_y, win_w, win_h;
    int control_y;

    if (!g_file_manager_visible || g_file_manager_minimized) {
        return BROWSER_CONTROL_NONE;
    }
    file_manager_bounds(&win_x, &win_y, &win_w, &win_h);
    control_y = win_y + 7;
    if (inside(x, y, win_x + win_w - 102, control_y,
               BROWSER_CONTROL_W, BROWSER_CONTROL_H)) {
        return BROWSER_CONTROL_MINIMIZE;
    }
    if (inside(x, y, win_x + win_w - 70, control_y,
               BROWSER_CONTROL_W, BROWSER_CONTROL_H)) {
        return BROWSER_CONTROL_MAXIMIZE;
    }
    if (inside(x, y, win_x + win_w - 38, control_y,
               BROWSER_CONTROL_W, BROWSER_CONTROL_H)) {
        return BROWSER_CONTROL_CLOSE;
    }
    return BROWSER_CONTROL_NONE;
}

static int file_manager_contains(int x, int y)
{
    int win_x, win_y, win_w, win_h;

    if (!g_file_manager_visible || g_file_manager_minimized) {
        return 0;
    }
    file_manager_bounds(&win_x, &win_y, &win_w, &win_h);
    return inside(x, y, win_x, win_y, win_w, win_h);
}

static int file_manager_nav_at(int x, int y)
{
    int win_x, win_y, win_w, win_h;
    int item;

    if (!file_manager_contains(x, y)) {
        return -1;
    }
    file_manager_bounds(&win_x, &win_y, &win_w, &win_h);
    for (item = 0; item < FILE_MANAGER_VIEW_COUNT; ++item) {
        if (inside(x, y, win_x + 12, win_y + 98 + item * 42,
                   164, 34)) {
            return item;
        }
    }
    return -1;
}

static int notepad_window_control_at(int x, int y)
{
    int win_x, win_y, win_w, win_h;
    int control_y;

    if (!g_notepad_visible || g_notepad_minimized) {
        return BROWSER_CONTROL_NONE;
    }
    notepad_window_bounds(&win_x, &win_y, &win_w, &win_h);
    control_y = win_y + 7;
    if (inside(x, y, win_x + win_w - 102, control_y,
               BROWSER_CONTROL_W, BROWSER_CONTROL_H)) {
        return BROWSER_CONTROL_MINIMIZE;
    }
    if (inside(x, y, win_x + win_w - 70, control_y,
               BROWSER_CONTROL_W, BROWSER_CONTROL_H)) {
        return BROWSER_CONTROL_MAXIMIZE;
    }
    if (inside(x, y, win_x + win_w - 38, control_y,
               BROWSER_CONTROL_W, BROWSER_CONTROL_H)) {
        return BROWSER_CONTROL_CLOSE;
    }
    return BROWSER_CONTROL_NONE;
}

static void desktop_restore_wallpaper_region(int x, int y, int w, int h)
{
#ifndef LUNAR_HOST_PREVIEW
    int row;

    if (!g_wallpaper_ready) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > g_width) w = g_width - x;
    if (y + h > g_height) h = g_height - y;
    if (w <= 0 || h <= 0) return;

    for (row = 0; row < h; ++row) {
        const uint32_t *src = g_wallpaper_buf + (size_t)(y + row) * WALLPAPER_BUF_W + x;
        uint32_t       *dst = g_fb + (size_t)(y + row) * (size_t)g_pitch + x;
        int             col;
        for (col = 0; col < w; ++col) {
            dst[col] = src[col];
        }
    }
#endif
}

static void desktop_window_close(int window)
{
    switch (window) {
    case DESKTOP_WINDOW_BROWSER:
        g_browser_open = 0;
        g_browser_minimized = 0;
        g_browser_maximized = 0;
        g_browser_was_minimized = 0;
        g_browser_address_focus = 0;
        break;
    case DESKTOP_WINDOW_HELLO:
        g_hello_window_visible = 0;
        g_hello_window_minimized = 0;
        g_hello_window_maximized = 0;
        g_hello_was_visible = 0;
        break;
    case DESKTOP_WINDOW_FILES:
        g_file_manager_visible = 0;
        g_file_manager_minimized = 0;
        g_file_manager_maximized = 0;
        g_file_manager_was_visible = 0;
        break;
    case DESKTOP_WINDOW_NOTEPAD:
        g_notepad_visible = 0;
        g_notepad_minimized = 0;
        g_notepad_maximized = 0;
        g_notepad_focus = 0;
        break;
    default:
        return;
    }
    {
        int rx, ry, rw, rh;
        desktop_window_bounds(window, &rx, &ry, &rw, &rh);
        desktop_restore_wallpaper_region(rx, ry, rw, rh);
    }
    desktop_window_remove(window);
}

static void desktop_window_click(int window, int x, int y)
{
    if (window == DESKTOP_WINDOW_BROWSER) {
        int address_y = (g_browser_maximized ? 8 : g_browser_y) + 54;
        int control = browser_control_at(x, y);
        if (browser_address_hit(x, y)) {
            g_browser_address_focus = 1;
            g_notepad_focus = 0;
            if (g_ime_pinyin_len > 0 &&
                y >= address_y + 39 && y < address_y + 73) {
                browser_address_commit();
            } else {
                browser_address_refresh();
            }
        } else if (control == BROWSER_CONTROL_MINIMIZE) {
            g_browser_minimized = 1;
            g_browser_address_focus = 0;
            desktop_redraw();
        } else if (control == BROWSER_CONTROL_MAXIMIZE) {
            g_browser_maximized = !g_browser_maximized;
            desktop_redraw();
        } else if (control == BROWSER_CONTROL_CLOSE) {
            desktop_window_close(window);
        } else {
            g_browser_address_focus = 0;
            g_notepad_focus = 0;
            browser_address_refresh();
        }
        return;
    }
    if (window == DESKTOP_WINDOW_HELLO) {
        int control = hello_window_control_at(x, y);
        if (control == BROWSER_CONTROL_MINIMIZE) {
            g_hello_window_minimized = 1;
            desktop_redraw();
        } else if (control == BROWSER_CONTROL_MAXIMIZE) {
            g_hello_window_maximized = !g_hello_window_maximized;
            desktop_redraw();
        } else if (control == BROWSER_CONTROL_CLOSE) {
            desktop_window_close(window);
        }
        return;
    }
    if (window == DESKTOP_WINDOW_FILES) {
        int control = file_manager_control_at(x, y);
        int nav = file_manager_nav_at(x, y);
        if (control == BROWSER_CONTROL_MINIMIZE) {
            g_file_manager_minimized = 1;
            desktop_redraw();
        } else if (control == BROWSER_CONTROL_MAXIMIZE) {
            g_file_manager_maximized = !g_file_manager_maximized;
            desktop_redraw();
        } else if (control == BROWSER_CONTROL_CLOSE) {
            desktop_window_close(window);
        } else if (nav >= 0) {
            g_file_manager_view = nav;
            desktop_redraw();
        }
        return;
    }
    if (window == DESKTOP_WINDOW_NOTEPAD) {
        int control = notepad_window_control_at(x, y);
        int win_x, win_y, win_w, win_h;
        notepad_window_bounds(&win_x, &win_y, &win_w, &win_h);
        if (control == BROWSER_CONTROL_MINIMIZE) {
            g_notepad_minimized = 1;
            g_notepad_focus = 0;
            desktop_redraw();
        } else if (control == BROWSER_CONTROL_MAXIMIZE) {
            g_notepad_maximized = !g_notepad_maximized;
            desktop_redraw();
        } else if (control == BROWSER_CONTROL_CLOSE) {
            desktop_window_close(window);
        } else {
            g_notepad_focus =
                inside(x, y, win_x + 12, win_y + 52, win_w - 24, win_h - 94);
            g_browser_address_focus = 0;
            desktop_redraw();
        }
    }
}

static int desktop_context_menu_height(void)
{
    int items = g_desktop_context_icon >= 0 ? 2 : 4;

    return items * DESKTOP_CONTEXT_ROW_H + 8;
}

static int desktop_context_menu_x(void)
{
    int x = g_desktop_context_x;

    if (x + DESKTOP_CONTEXT_MENU_W > g_width) {
        x = g_width - DESKTOP_CONTEXT_MENU_W;
    }
    return x < 0 ? 0 : x;
}

static int desktop_context_menu_y(void)
{
    int y = g_desktop_context_y;
    int height = desktop_context_menu_height();
    int max_y = desktop_bar_y() - height - 4;

    if (y > max_y) {
        y = max_y;
    }
    return y < 0 ? 0 : y;
}

static int desktop_context_menu_item_at(int x, int y)
{
    int menu_x;
    int menu_y;
    int item;

    if (!g_desktop_context_open) {
        return -1;
    }
    menu_x = desktop_context_menu_x();
    menu_y = desktop_context_menu_y();
    if (!inside(x, y, menu_x, menu_y,
                DESKTOP_CONTEXT_MENU_W, desktop_context_menu_height())) {
        return -1;
    }
    item = (y - menu_y - 4) / DESKTOP_CONTEXT_ROW_H;
    if (item < 0 ||
        item >= (g_desktop_context_icon >= 0 ? 2 : 4)) {
        return -1;
    }
    return item;
}

static int browser_control_at(int x, int y)
{
    int win_x, win_y, win_w, win_h;
    int control_y;

    browser_window_bounds(&win_x, &win_y, &win_w, &win_h);
    control_y = win_y + 7;
    if (inside(x, y, win_x + win_w - 102, control_y,
               BROWSER_CONTROL_W, BROWSER_CONTROL_H)) {
        return BROWSER_CONTROL_MINIMIZE;
    }
    if (inside(x, y, win_x + win_w - 70, control_y,
               BROWSER_CONTROL_W, BROWSER_CONTROL_H)) {
        return BROWSER_CONTROL_MAXIMIZE;
    }
    if (inside(x, y, win_x + win_w - 38, control_y,
               BROWSER_CONTROL_W, BROWSER_CONTROL_H)) {
        return BROWSER_CONTROL_CLOSE;
    }
    return BROWSER_CONTROL_NONE;
}

static int browser_address_hit(int x, int y)
{
    int win_x, win_y, win_w, win_h;

    if (!g_browser_open || g_browser_minimized) {
        return 0;
    }
    browser_window_bounds(&win_x, &win_y, &win_w, &win_h);
    return inside(x, y, win_x + 14, win_y + 54, win_w - 28, 34) ||
           (g_ime_pinyin_len > 0 &&
            inside(x, y, win_x + 14, win_y + 93, win_w - 28, 34));
}

static int desktop_tray_button_at(int x, int y)
{
    int i;

    for (i = 0; i < 4; i++) {
        int width = i == 3 ? DESKTOP_IME_BUTTON_W : DESKTOP_TRAY_BUTTON_W;
        if (inside(x, y, desktop_tray_button_x(i), desktop_start_y(),
                   width, DESKTOP_START_H)) {
            return i;
        }
    }
    return -1;
}

static void draw_rgba_icon(const uint32_t *rgba, int size, int x, int y)
{
    int row, col;

    for (row = 0; row < size; row++) {
        for (col = 0; col < size; col++) {
            uint32_t pixel = rgba[row * size + col];
            uint32_t alpha = pixel >> 24;
            uint32_t color = pixel & 0x00FFFFFFu;

            if (alpha == 255) {
                put_pixel(x + col, y + row, color);
            } else if (alpha != 0) {
                blend_pixel(x + col, y + row, color, alpha);
            }
        }
    }
}

static void draw_rgba_icon_scaled(const uint32_t *rgba, int source_size,
                                  int size, int x, int y)
{
    int row, col;

    for (row = 0; row < size; ++row) {
        int source_y = row * source_size / size;
        for (col = 0; col < size; ++col) {
            int source_x = col * source_size / size;
            uint32_t pixel = rgba[source_y * source_size + source_x];
            uint32_t alpha = pixel >> 24;
            uint32_t color = pixel & 0x00FFFFFFu;

            if (alpha == 255) {
                put_pixel(x + col, y + row, color);
            } else if (alpha != 0) {
                blend_pixel(x + col, y + row, color, alpha);
            }
        }
    }
}

typedef struct {
    const char *pinyin;
    const char *candidates[4];
} ime_entry;

static const ime_entry g_ime_dictionary[] = {
    {"ni", {"你", "呢", "妮", 0}},
    {"hao", {"好", "号", "浩", 0}},
    {"nihao", {"你好", "你号", 0, 0}},
    {"wo", {"我", "握", 0, 0}},
    {"ai", {"爱", "矮", 0, 0}},
    {"woaini", {"我爱你", "我爱妮", 0, 0}},
    {"shi", {"是", "时", "事", "十"}},
    {"jie", {"界", "接", "解", 0}},
    {"shijie", {"世界", "视界", 0, 0}},
    {"zhong", {"中", "种", "重", 0}},
    {"guo", {"国", "过", "果", 0}},
    {"zhongguo", {"中国", "忠国", 0, 0}},
    {"zhongwen", {"中文", "中温", 0, 0}},
    {"women", {"我们", "我门", 0, 0}},
    {"nimen", {"你们", "尼们", 0, 0}},
    {"de", {"的", "得", "地", 0}},
    {"xiexie", {"谢谢", "写写", 0, 0}},
    {"zaijian", {"再见", "在建", 0, 0}},
    {"jianpan", {"键盘", "简盘", 0, 0}},
    {"shurufa", {"输入法", "输如法", 0, 0}},
    {"yuyan", {"语言", "预言", 0, 0}},
    {"anquan", {"安全", "案情", 0, 0}},
    {"lianwang", {"联网", "连网", 0, 0}},
    {"wangluo", {"网络", "网罗", 0, 0}}
};

static int text_equals(const char *a, const char *b)
{
    while (*a && *b && *a == *b) {
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static int ime_lookup(const char *pinyin, const char **candidates)
{
    int i, j;

    for (i = 0; i < (int)(sizeof(g_ime_dictionary) /
                          sizeof(g_ime_dictionary[0])); i++) {
        if (!text_equals(pinyin, g_ime_dictionary[i].pinyin)) {
            continue;
        }
        for (j = 0; j < 4 && g_ime_dictionary[i].candidates[j] != 0; j++) {
            candidates[j] = g_ime_dictionary[i].candidates[j];
        }
        return j;
    }
    return 0;
}

static void browser_address_render(void)
{
    int x, y, w, h;
    const char *visible;
    int text_width;

    browser_window_bounds(&x, &y, &w, &h);
    x += 14;
    y += 54;
    w -= 28;
    h = 34;
    fill_round_rect(x, y, w, h, 8, RGB(255, 255, 255));
    draw_round_rect(x, y, w, h, 8,
                    g_browser_address_focus ? RGB(74, 139, 236)
                                            : RGB(208, 213, 221));
    visible = g_browser_address;
    while (*visible && string_width(visible, 18) > w - 30) {
        uint32_t codepoint;
        visible += utf8_next((const uint8_t *)visible, &codepoint);
    }
    text_width = draw_string(visible, x + 12, y + 8,
                             RGB(55, 62, 74), 18);
    if (g_browser_address_focus && g_caret_on &&
        x + 14 + text_width < x + w - 6) {
        fill_rect(x + 12 + text_width, y + 8, 2, 18,
                  RGB(55, 62, 74));
    }
    fill_rect(x + 1, y + h + 1, w - 2, 42, RGB(255, 255, 255));

    if (g_ime_pinyin_len > 0) {
        const char *candidates[4];
        int count = ime_lookup(g_ime_pinyin, candidates);
        int item_x = x + 10;
        int i;

        fill_round_rect(x, y + h + 5, w, 34, 7, RGB(247, 248, 251));
        draw_round_rect(x, y + h + 5, w, 34, 7, RGB(208, 213, 221));
        draw_string(g_ime_pinyin, item_x, y + h + 13,
                    RGB(68, 77, 91), 16);
        item_x += (int)g_ime_pinyin_len * 9 + 14;
        for (i = 0; i < count; i++) {
            char number[3];
            number[0] = (char)('1' + i);
            number[1] = ':';
            number[2] = 0;
            if (i == g_ime_candidate_index) {
                fill_round_rect(item_x - 4, y + h + 8, 48, 28, 5,
                                RGB(219, 231, 250));
            }
            draw_string(number, item_x, y + h + 13,
                        RGB(80, 90, 106), 16);
            item_x += 20;
            draw_string(candidates[i], item_x, y + h + 10,
                        RGB(39, 45, 56), 18);
            item_x += 34;
            if (item_x > x + w - 24) {
                break;
            }
        }
    }
}

static void browser_address_refresh(void)
{
    int win_x, win_y, win_w, win_h;
    int address_overlapped;

    if (!g_desktop_active || !g_browser_open || g_browser_minimized) {
        return;
    }
    browser_window_bounds(&win_x, &win_y, &win_w, &win_h);
    address_overlapped =
        g_keyboard_window_visible && !g_keyboard_window_minimized &&
        keyboard_window_covers_rect(win_x + 14, win_y + 54,
                                    win_w - 28, 80);
    cursor_suspend();
    browser_address_render();
    keyboard_window_sync_underlay(win_x + 14, win_y + 54,
                                  win_w - 28, 80);
    if (address_overlapped) {
        keyboard_window_render();
    }
    cursor_resume();
}

static void browser_address_append(const char *text)
{
    int i;

    for (i = 0; text[i] && g_browser_address_len < 254; i++) {
        g_browser_address[g_browser_address_len++] = text[i];
    }
    g_browser_address[g_browser_address_len] = 0;
}

static void browser_address_commit(void)
{
    const char *candidates[4];
    int count;

    if (g_ime_pinyin_len == 0) {
        return;
    }
    g_ime_pinyin[g_ime_pinyin_len] = 0;
    count = ime_lookup(g_ime_pinyin, candidates);
    if (count > 0) {
        browser_address_append(candidates[g_ime_candidate_index % count]);
    } else {
        browser_address_append(g_ime_pinyin);
    }
    g_ime_pinyin_len = 0;
    g_ime_candidate_index = 0;
    g_ime_pinyin[0] = 0;
    browser_address_refresh();
}

static void browser_address_input(char c)
{
    if (!g_browser_address_focus) {
        return;
    }
    if (g_browser_address_pristine) {
        g_browser_address_len = 0;
        g_browser_address[0] = 0;
        g_browser_address_pristine = 0;
    }
    if (g_ime_pinyin_len > 0 && c >= '1' && c <= '4') {
        const char *candidates[4];
        int count;
        g_ime_pinyin[g_ime_pinyin_len] = 0;
        count = ime_lookup(g_ime_pinyin, candidates);
        if (count > 0 && c <= '0' + count) {
            g_ime_candidate_index = c - '1';
            browser_address_commit();
            system_beep();
            return;
        }
    }
    if (g_ime_chinese && c >= 'A' && c <= 'Z') {
        c = (char)(c - 'A' + 'a');
    }
    if (g_ime_chinese && c >= 'a' && c <= 'z') {
        if (g_ime_pinyin_len < (int)sizeof(g_ime_pinyin) - 1) {
            g_ime_pinyin[g_ime_pinyin_len++] = c;
            g_ime_pinyin[g_ime_pinyin_len] = 0;
            g_ime_candidate_index = 0;
            browser_address_refresh();
            system_beep();
        }
        return;
    }
    if (c == ' ' && g_ime_pinyin_len > 0) {
        browser_address_commit();
        system_beep();
        return;
    }
    if (g_ime_pinyin_len > 0) {
        browser_address_commit();
    }
    if (c >= 32 && c <= 126 && g_browser_address_len < 254) {
        g_browser_address[g_browser_address_len++] = c;
        g_browser_address[g_browser_address_len] = 0;
        browser_address_refresh();
        system_beep();
    }
}

static void browser_address_backspace(void)
{
    if (!g_browser_address_focus) {
        return;
    }
    if (g_browser_address_pristine) {
        g_browser_address_len = 0;
        g_browser_address[0] = 0;
        g_browser_address_pristine = 0;
        browser_address_refresh();
        system_beep();
        return;
    }
    if (g_ime_pinyin_len > 0) {
        g_ime_pinyin[--g_ime_pinyin_len] = 0;
        g_ime_candidate_index = 0;
    } else if (g_browser_address_len > 0) {
        g_browser_address_len--;
        while (g_browser_address_len > 0 &&
               ((uint8_t)g_browser_address[g_browser_address_len] & 0xC0) == 0x80) {
            g_browser_address_len--;
        }
        g_browser_address[g_browser_address_len] = 0;
    }
    browser_address_refresh();
    system_beep();
}

static void draw_desktop_tray(void)
{
    int button_y = desktop_start_y();
    int x;
    const uint32_t *volume_icon;
    const uint32_t *network_icon;

    x = desktop_tray_button_x(0);
    network_icon = !g_network_device_ready ? g_wifi_error_icon_rgba :
                   (g_network_lease && g_network_link_up
                    ? g_wifi_on_icon_rgba : g_wifi_off_icon_rgba);
    fill_round_rect(x, button_y, DESKTOP_TRAY_BUTTON_W, DESKTOP_START_H,
                    8, g_network_popup_open ? RGB(0, 105, 124)
                                            : RGB(0, 72, 88));
    draw_rgba_icon(network_icon, TRAY_ICON_SIZE, x + 6, button_y + 6);

    x = desktop_tray_button_x(1);
    if (g_volume_percent == 0) {
        volume_icon = g_volume_0_icon_rgba;
    } else if (g_volume_percent <= 25) {
        volume_icon = g_volume_25_icon_rgba;
    } else if (g_volume_percent <= 50) {
        volume_icon = g_volume_50_icon_rgba;
    } else {
        volume_icon = g_volume_100_icon_rgba;
    }
    fill_round_rect(x, button_y, DESKTOP_TRAY_BUTTON_W, DESKTOP_START_H,
                    8, g_volume_popup_open ? RGB(0, 105, 124)
                                           : RGB(0, 72, 88));
    draw_rgba_icon(volume_icon, TRAY_ICON_SIZE, x + 6, button_y + 6);

    x = desktop_tray_button_x(2);
    fill_round_rect(x, button_y, DESKTOP_TRAY_BUTTON_W, DESKTOP_START_H,
                    8, g_keyboard_window_visible &&
                       !g_keyboard_window_minimized
                       ? RGB(0, 105, 124) : RGB(0, 72, 88));
    draw_rgba_icon(g_keyboard_icon_rgba, TRAY_ICON_SIZE, x + 6, button_y + 6);

    x = desktop_tray_button_x(3);
    fill_round_rect(x, button_y, DESKTOP_IME_BUTTON_W, DESKTOP_START_H,
                    8, RGB(0, 72, 88));
    draw_rgba_icon(g_input_method_icon_rgba, TRAY_ICON_SIZE, x + 2, button_y + 6);
    draw_string(g_ime_chinese ? "中" : "En", x + 27, button_y + 12,
                RGB(246, 248, 252), 16);

    draw_desktop_clock();
}

static void draw_file_manager_icon(int x, int y, int size)
{
    int inset = size / 10;
    int tab_width = size * 5 / 12;

    fill_round_rect(x + inset, y + size / 4, size - inset * 2,
                    size * 3 / 4 - inset, size / 8,
                    RGB(190, 132, 35));
    fill_round_rect(x + inset * 2, y + size / 7, tab_width, size / 4,
                    size / 10, RGB(245, 194, 75));
    fill_round_rect(x + inset, y + size / 3, size - inset * 2,
                    size * 3 / 5, size / 8, RGB(239, 177, 52));
    draw_round_rect(x + inset, y + size / 3, size - inset * 2,
                    size * 3 / 5, size / 8, RGB(255, 224, 139));
}

static void draw_notepad_icon(int x, int y, int size)
{
    fill_round_rect(x, y, size, size, size / 7, RGB(246, 248, 252));
    draw_round_rect(x, y, size, size, size / 7, RGB(190, 198, 211));
    fill_round_rect(x + size / 5, y + size / 7, size * 3 / 5,
                    size * 5 / 7, size / 12, RGB(255, 255, 255));
    fill_rect(x + size / 3, y + size / 3, size / 3, 2,
              RGB(83, 117, 164));
    fill_rect(x + size / 3, y + size / 2, size / 3, 2,
              RGB(83, 117, 164));
    fill_rect(x + size / 3, y + size * 2 / 3, size / 3, 2,
              RGB(83, 117, 164));
}

static void draw_desktop_task_buttons(void)
{
    int button_y = desktop_start_y();
    int task;

    for (task = 0; task < DESKTOP_TASK_COUNT; ++task) {
        int button_x = desktop_task_button_x(task);
        int selected;

        if (button_x < 0) {
            continue;
        }
        selected = task == DESKTOP_TASK_BROWSER
                 ? !g_browser_minimized && !g_show_desktop_active
                 : task == DESKTOP_TASK_HELLO
                 ? !g_hello_window_minimized && !g_show_desktop_active
                 : task == DESKTOP_TASK_FILES
                 ? !g_file_manager_minimized && !g_show_desktop_active
                 : task == DESKTOP_TASK_NOTEPAD
                 ? !g_notepad_minimized && !g_show_desktop_active
                 : !g_keyboard_window_minimized;

        fill_round_rect(button_x, button_y, DESKTOP_TRAY_BUTTON_W,
                        DESKTOP_START_H, 8,
                        selected ? RGB(75, 91, 119) : RGB(48, 54, 66));
        if (task == DESKTOP_TASK_BROWSER) {
            draw_rgba_icon(g_browser_icon_rgba, BROWSER_ICON_SIZE,
                           button_x + 6, button_y + 6);
        } else if (task == DESKTOP_TASK_HELLO) {
            draw_rgba_icon_scaled(g_hello_lunar_icon_rgba,
                                  HELLO_LUNAR_ICON_SIZE, TRAY_ICON_SIZE,
                                  button_x + 6, button_y + 6);
        } else if (task == DESKTOP_TASK_FILES) {
            draw_file_manager_icon(button_x + 6, button_y + 6,
                                   TRAY_ICON_SIZE);
        } else if (task == DESKTOP_TASK_NOTEPAD) {
            draw_notepad_icon(button_x + 6, button_y + 6,
                              TRAY_ICON_SIZE);
        } else {
            draw_rgba_icon(g_keyboard_icon_rgba, TRAY_ICON_SIZE,
                           button_x + 6, button_y + 6);
        }
        draw_hline(button_x + 8, button_y + DESKTOP_START_H - 2,
                   DESKTOP_TRAY_BUTTON_W - 16, RGB(112, 184, 255));
    }
}

static void draw_tray_popup(void)
{
    int x = tray_popup_x();
    int y = tray_popup_y();

    fill_round_rect(x, y, TRAY_POPUP_W, tray_popup_height(), 12,
                    RGB(247, 248, 251));
    draw_round_rect(x, y, TRAY_POPUP_W, tray_popup_height(), 12,
                    RGB(194, 200, 210));
    if (tray_popup_minimized_count() > 0) {
        int item = 0;
        int icon_x;
        int icon_y = y + 10;

        if (g_browser_open && g_browser_minimized) {
            icon_x = tray_popup_program_x(item++);
            fill_round_rect(icon_x, icon_y, 48, 48, 9,
                            RGB(232, 235, 241));
            draw_rgba_icon(g_browser_icon_rgba, BROWSER_ICON_SIZE,
                           icon_x + 8, icon_y + 8);
        }
        if (g_hello_window_visible && g_hello_window_minimized) {
            icon_x = tray_popup_program_x(item++);
            fill_round_rect(icon_x, icon_y, 48, 48, 9,
                            RGB(232, 235, 241));
            draw_rgba_icon_scaled(g_hello_lunar_icon_rgba,
                                  HELLO_LUNAR_ICON_SIZE, TRAY_ICON_SIZE,
                                  icon_x + 12, icon_y + 12);
        }
        if (g_file_manager_visible && g_file_manager_minimized) {
            icon_x = tray_popup_program_x(item++);
            fill_round_rect(icon_x, icon_y, 48, 48, 9,
                            RGB(232, 235, 241));
            draw_file_manager_icon(icon_x + 12, icon_y + 12,
                                   TRAY_ICON_SIZE);
        }
        if (g_notepad_visible && g_notepad_minimized) {
            icon_x = tray_popup_program_x(item++);
            fill_round_rect(icon_x, icon_y, 48, 48, 9,
                            RGB(232, 235, 241));
            draw_notepad_icon(icon_x + 12, icon_y + 12,
                              TRAY_ICON_SIZE);
        }
        if (g_keyboard_window_visible && g_keyboard_window_minimized) {
            icon_x = tray_popup_program_x(item);
            fill_round_rect(icon_x, icon_y, 48, 48, 9,
                            RGB(232, 235, 241));
            draw_rgba_icon(g_keyboard_icon_rgba, TRAY_ICON_SIZE,
                           icon_x + 12, icon_y + 12);
        }
        fill_round_rect(x + 10, y + 70, 40, 40, 9,
                        RGB(232, 235, 241));
        draw_rgba_icon(g_protection_icon_rgba, PROTECTION_ICON_SIZE,
                       x + 18, y + 78);
    } else {
        fill_round_rect(x + (TRAY_POPUP_W - 56) / 2, y + 12, 56, 56, 10,
                        RGB(232, 235, 241));
        draw_rgba_icon(g_protection_icon_rgba, PROTECTION_ICON_SIZE,
                       x + (TRAY_POPUP_W - 32) / 2, y + 24);
    }
}

static void draw_network_popup(void)
{
    int x = network_popup_x();
    int y = network_popup_y();

    fill_round_rect(x, y, NETWORK_POPUP_W, NETWORK_POPUP_H, 12,
                    RGB(247, 248, 251));
    draw_round_rect(x, y, NETWORK_POPUP_W, NETWORK_POPUP_H, 12,
                    RGB(194, 200, 210));
    draw_string("网络（NAT）", x + 16, y + 12,
                RGB(39, 45, 56), 18);
    if (g_network_lease && g_network_link_up) {
        draw_string("已获取 DHCP 地址", x + 16, y + 40,
                    RGB(39, 45, 56), 16);
        draw_string("IP:", x + 16, y + 66,
                    RGB(83, 91, 104), 16);
        draw_string(g_network_ip_text, x + 45, y + 66,
                    RGB(39, 45, 56), 16);
    } else if (g_network_device_ready) {
        draw_string(g_network_link_up ? "网卡就绪，正在获取地址"
                                      : "网卡就绪，链路未连接",
                    x + 16, y + 48, RGB(83, 91, 104), 16);
    } else {
        draw_string("未检测到 e1000 网卡", x + 16, y + 48,
                    RGB(83, 91, 104), 16);
    }
}

static void draw_volume_popup(void)
{
    int x = volume_popup_x();
    int y = volume_popup_y();
    int track_x = x + 20;
    int track_y = y + 60;
    int track_w = VOLUME_POPUP_W - 40;
    int fill_w = track_w * g_volume_percent / 100;
    char percent[5];
    int percent_pos = 0;

    if (g_volume_percent >= 100) {
        percent[percent_pos++] = '1';
        percent[percent_pos++] = '0';
        percent[percent_pos++] = '0';
    } else {
        if (g_volume_percent >= 10) {
            percent[percent_pos++] =
                (char)('0' + g_volume_percent / 10);
        }
        percent[percent_pos++] =
            (char)('0' + g_volume_percent % 10);
    }
    percent[percent_pos++] = '%';
    percent[percent_pos] = 0;

    fill_round_rect(x, y, VOLUME_POPUP_W, VOLUME_POPUP_H, 12,
                    RGB(247, 248, 251));
    draw_round_rect(x, y, VOLUME_POPUP_W, VOLUME_POPUP_H, 12,
                    RGB(194, 200, 210));
    draw_string("音量", x + 16, y + 12, RGB(39, 45, 56), 18);
    draw_string(percent, x + VOLUME_POPUP_W - 54, y + 14,
                RGB(39, 45, 56), 16);
    fill_round_rect(track_x, track_y, track_w, 8, 4, RGB(217, 222, 230));
    if (fill_w > 0) {
        fill_round_rect(track_x, track_y, fill_w, 8, 4, RGB(42, 133, 214));
    }
    fill_round_rect(track_x + fill_w - 7, track_y - 4, 14, 16, 7,
                    RGB(42, 133, 214));
    draw_string("界面音量（尚无音频驱动）", x + 16, y + 84,
                RGB(106, 113, 125), 14);
}

static void draw_desktop_browser(void)
{
    int x, y, w, h;
    int controls_y;
    int control_x;
    uint32_t control_color = RGB(63, 70, 82);

    browser_window_bounds(&x, &y, &w, &h);
    fill_round_rect(x, y, w, h, 18, RGB(248, 249, 252));
    draw_round_rect(x, y, w, h, 18, RGB(108, 116, 130));
    fill_round_rect(x + 1, y + 1, w - 2, 42, 18, RGB(232, 235, 241));
    fill_rect(x + 1, y + 30, w - 2, 13, RGB(232, 235, 241));
    draw_string("浏览器", x + 18, y + 12, RGB(34, 39, 49), 20);

    controls_y = y + 7;
    control_x = x + w - 102;
    fill_rect(control_x + 8, controls_y + 13, 14, 2, control_color);

    control_x += 32;
    draw_round_rect(control_x + 9, controls_y + 8, 12, 12, 2, control_color);

    control_x += 32;
    fill_round_rect(control_x, controls_y, BROWSER_CONTROL_W,
                    BROWSER_CONTROL_H, 8, RGB(225, 76, 82));
    draw_action_line(control_x + 10, controls_y + 9,
                     control_x + 20, controls_y + 19, RGB(255, 255, 255));
    draw_action_line(control_x + 20, controls_y + 9,
                     control_x + 10, controls_y + 19, RGB(255, 255, 255));

    fill_round_rect(x + 14, y + 100, w - 28, h - 114, 7,
                    RGB(255, 255, 255));
    draw_string_center("浏览器窗口和地址栏可用", x + w / 2, y + h / 2 - 14,
                       RGB(79, 91, 109), 20);
    draw_string_center_fit("网页加载所需的 TCP/IP 与渲染引擎尚未接入",
                           x + w / 2, y + h / 2 + 18,
                           RGB(115, 122, 134), 18, w - 48, 24);
    browser_address_render();
}

static void draw_desktop_hello_window(void)
{
    int x, y, w, h;
    int control_x;
    int control_y;
    uint32_t title = RGB(232, 235, 241);
    uint32_t ink = RGB(34, 39, 49);

    if (!g_hello_window_visible || g_hello_window_minimized) {
        return;
    }
    hello_window_bounds(&x, &y, &w, &h);

    fill_round_rect(x, y, w, h, 16, RGB(248, 249, 252));
    draw_round_rect(x, y, w, h, 16, RGB(108, 116, 130));
    fill_round_rect(x + 1, y + 1, w - 2, 42, 15, title);
    fill_rect(x + 1, y + 30, w - 2, 13, title);
    draw_rgba_icon_scaled(g_hello_lunar_icon_rgba,
                          HELLO_LUNAR_ICON_SIZE, TRAY_ICON_SIZE,
                          x + 16, y + 9);
    draw_string("Hello Lunar", x + 48, y + 12, ink, 20);

    control_y = y + 7;
    control_x = x + w - 102;
    fill_rect(control_x + 8, control_y + 13, 14, 2, ink);
    control_x += 32;
    draw_round_rect(control_x + 9, control_y + 8, 12, 12, 2, ink);
    control_x += 32;
    fill_round_rect(control_x, control_y, BROWSER_CONTROL_W,
                    BROWSER_CONTROL_H, 8, RGB(225, 76, 82));
    draw_action_line(control_x + 10, control_y + 9,
                     control_x + 20, control_y + 19, RGB(255, 255, 255));
    draw_action_line(control_x + 20, control_y + 9,
                     control_x + 10, control_y + 19, RGB(255, 255, 255));

    fill_round_rect(x + 14, y + 56, w - 28, h - 70, 8,
                    RGB(255, 255, 255));
    draw_rgba_icon(g_hello_lunar_icon_rgba, HELLO_LUNAR_ICON_SIZE,
                   x + (w - HELLO_LUNAR_ICON_SIZE) / 2, y + 92);
    draw_string_center("欢迎使用 Lunar OS", x + w / 2, y + 158,
                       RGB(39, 111, 190), 32);
    draw_string_center_fit("这里是你的桌面起点，祝你使用愉快。",
                           x + w / 2, y + 210, RGB(70, 77, 89),
                           22, w - 64, 30);
    draw_string_center_fit("可通过窗口按钮或任务栏图标管理此欢迎窗口。",
                           x + w / 2, y + 250, RGB(115, 122, 134),
                           18, w - 64, 26);
}

static void draw_file_manager_window(void)
{
    const char *title;
    int x, y, w, h;
    int control_x;
    int control_y;
    int content_x;
    int content_y;
    int content_w;
    int item;
    uint32_t ink = RGB(39, 45, 56);
    uint32_t muted = RGB(115, 122, 134);

    if (!g_file_manager_visible || g_file_manager_minimized) {
        return;
    }
    file_manager_bounds(&x, &y, &w, &h);
    if (g_file_manager_view == FILE_MANAGER_VIEW_COMPUTER) {
        title = "此电脑";
    } else if (g_file_manager_view == FILE_MANAGER_VIEW_RECYCLE) {
        title = "回收站";
    } else {
        title = "用户文件夹";
    }

    fill_round_rect(x, y, w, h, 14, RGB(247, 248, 251));
    draw_round_rect(x, y, w, h, 14, RGB(105, 117, 136));
    fill_round_rect(x + 1, y + 1, w - 2, 42, 13, RGB(232, 235, 241));
    fill_rect(x + 1, y + 30, w - 2, 13, RGB(232, 235, 241));
    draw_file_manager_icon(x + 15, y + 8, 26);
    draw_string(title, x + 49, y + 12, ink, 20);

    control_y = y + 7;
    control_x = x + w - 102;
    fill_rect(control_x + 8, control_y + 13, 14, 2, ink);
    control_x += 32;
    draw_round_rect(control_x + 9, control_y + 8, 12, 12, 2, ink);
    control_x += 32;
    fill_round_rect(control_x, control_y, BROWSER_CONTROL_W,
                    BROWSER_CONTROL_H, 8, RGB(225, 76, 82));
    draw_action_line(control_x + 10, control_y + 9,
                     control_x + 20, control_y + 19, RGB(255, 255, 255));
    draw_action_line(control_x + 20, control_y + 9,
                     control_x + 10, control_y + 19, RGB(255, 255, 255));

    fill_round_rect(x + 12, y + 50, w - 24, 34, 7,
                    RGB(255, 255, 255));
    draw_string("位置", x + 24, y + 58, muted, 16);
    draw_string(">", x + 66, y + 58, muted, 16);
    draw_string(title, x + 88, y + 57, ink, 18);

    fill_round_rect(x + 12, y + 92, 176, h - 108, 8,
                    RGB(239, 241, 245));
    for (item = 0; item < FILE_MANAGER_VIEW_COUNT; ++item) {
        int item_y = y + 98 + item * 42;
        const char *label = item == FILE_MANAGER_VIEW_USER
                          ? "用户文件夹"
                          : item == FILE_MANAGER_VIEW_COMPUTER
                          ? "此电脑" : "回收站";

        fill_round_rect(x + 18, item_y, 164, 34, 6,
                        g_file_manager_view == item
                        ? RGB(214, 229, 248) : RGB(239, 241, 245));
        draw_string(label, x + 32, item_y + 8, ink, 18);
    }

    content_x = x + 200;
    content_y = y + 92;
    content_w = w - 212;
    fill_round_rect(content_x, content_y, content_w, h - 108, 8,
                    RGB(255, 255, 255));
    draw_string(title, content_x + 24, content_y + 18, ink, 22);
    fill_rect(content_x + 24, content_y + 54,
              content_w - 48, 1, RGB(224, 228, 235));

    if (g_file_manager_view == FILE_MANAGER_VIEW_USER) {
        draw_file_manager_icon(content_x + 28, content_y + 82, 48);
        draw_string("此位置尚无可显示的文件。",
                    content_x + 92, content_y + 91, ink, 18);
        draw_string("持久化存储尚未接入。",
                    content_x + 92, content_y + 120, muted, 16);
    } else if (g_file_manager_view == FILE_MANAGER_VIEW_COMPUTER) {
        fill_round_rect(content_x + 30, content_y + 82, 48, 36, 5,
                        RGB(65, 123, 177));
        draw_round_rect(content_x + 30, content_y + 82, 48, 36, 5,
                        RGB(184, 213, 237));
        fill_round_rect(content_x + 36, content_y + 88, 36, 24, 3,
                        RGB(232, 241, 249));
        fill_round_rect(content_x + 47, content_y + 119, 14, 5, 2,
                        RGB(170, 179, 190));
        draw_string("Lunar OS", content_x + 96, content_y + 88, ink, 18);
        draw_string("尚无可访问的磁盘卷。",
                    content_x + 96, content_y + 117, muted, 16);
    } else {
        fill_round_rect(content_x + 40, content_y + 84, 34, 38, 5,
                        RGB(210, 222, 231));
        draw_round_rect(content_x + 40, content_y + 84, 34, 38, 5,
                        RGB(118, 151, 171));
        fill_round_rect(content_x + 36, content_y + 80, 42, 6, 2,
                        RGB(72, 137, 182));
        draw_string("回收站为空", content_x + 96, content_y + 88, ink, 18);
        draw_string("删除与恢复功能尚未接入文件系统。",
                    content_x + 96, content_y + 117, muted, 16);
    }

    draw_string("0 个项目", content_x + 18, y + h - 34, muted, 14);
}

static void draw_notepad_window(void)
{
    int x, y, w, h;
    int control_x;
    int line_y;
    int text_x;
    int max_chars;
    int max_lines;
    int pos = 0;
    int visible_lines = 0;
    int last_line_len = 0;

    if (!g_notepad_visible || g_notepad_minimized) {
        return;
    }
    notepad_window_bounds(&x, &y, &w, &h);
    fill_round_rect(x, y, w, h, 14, RGB(248, 249, 252));
    draw_round_rect(x, y, w, h, 14, RGB(105, 117, 136));
    fill_round_rect(x + 1, y + 1, w - 2, 42, 13, RGB(232, 235, 241));
    fill_rect(x + 1, y + 30, w - 2, 13, RGB(232, 235, 241));
    draw_notepad_icon(x + 14, y + 8, 26);
    draw_string("附件 - 笔记本", x + 49, y + 12,
                RGB(39, 45, 56), 20);

    control_x = x + w - 102;
    fill_rect(control_x + 8, y + 20, 14, 2, RGB(39, 45, 56));
    control_x += 32;
    draw_round_rect(control_x + 9, y + 15, 12, 12, 2, RGB(39, 45, 56));
    control_x += 32;
    fill_round_rect(control_x, y + 7, BROWSER_CONTROL_W,
                    BROWSER_CONTROL_H, 8, RGB(225, 76, 82));
    draw_action_line(control_x + 10, y + 16,
                     control_x + 20, y + 26, RGB(255, 255, 255));
    draw_action_line(control_x + 20, y + 16,
                     control_x + 10, y + 26, RGB(255, 255, 255));

    fill_round_rect(x + 12, y + 52, w - 24, h - 94, 6, RGB(255, 255, 255));
    draw_round_rect(x + 12, y + 52, w - 24, h - 94, 6,
                    g_notepad_focus ? RGB(74, 139, 236)
                                    : RGB(224, 228, 235));
    text_x = x + 28;
    line_y = y + 64;
    max_chars = (w - 56) / 9;
    if (max_chars > 79) max_chars = 79;
    if (max_chars < 1) max_chars = 1;
    max_lines = (h - 120) / 22;
    if (max_lines > 14) max_lines = 14;
    if (max_lines < 1) max_lines = 1;
    while (pos < g_notepad_text_len && visible_lines < max_lines) {
        char line[80];
        int count = 0;

        while (pos < g_notepad_text_len && count < max_chars &&
               g_notepad_text[pos] != '\n') {
            line[count++] = g_notepad_text[pos++];
        }
        if (pos < g_notepad_text_len && g_notepad_text[pos] == '\n') {
            ++pos;
        }
        line[count] = 0;
        draw_string(line, text_x, line_y, RGB(39, 45, 56), 16);
        last_line_len = count;
        line_y += 22;
        ++visible_lines;
    }
    if (g_notepad_focus && g_caret_on &&
        pos == g_notepad_text_len && visible_lines < max_lines) {
        int caret_x = text_x + last_line_len * 9;
        int caret_y = line_y - 22;
        if (g_notepad_text_len == 0 ||
            g_notepad_text[g_notepad_text_len - 1] == '\n') {
            caret_x = text_x;
            caret_y = line_y;
        }
        fill_rect(caret_x, caret_y, 2, 17, RGB(55, 62, 74));
    }
    draw_string("未保存内容仅保留在内存中。", x + 18, y + h - 28,
                RGB(115, 122, 134), 14);
}

static void draw_desktop_context_menu(void)
{
    int x, y, item_count, item;

    if (!g_desktop_context_open) {
        return;
    }
    x = desktop_context_menu_x();
    y = desktop_context_menu_y();
    item_count = g_desktop_context_icon >= 0 ? 2 : 4;
    fill_round_rect(x, y, DESKTOP_CONTEXT_MENU_W,
                    desktop_context_menu_height(), 8, RGB(247, 248, 251));
    draw_round_rect(x, y, DESKTOP_CONTEXT_MENU_W,
                    desktop_context_menu_height(), 8, RGB(188, 195, 207));

    for (item = 0; item < item_count; ++item) {
        int item_y = y + 4 + item * DESKTOP_CONTEXT_ROW_H;
        const char *label;

        if (g_desktop_context_icon >= 0) {
            label = item == 0 ? "打开" : "刷新桌面";
        } else {
            label = item == 0 ? "刷新桌面"
                  : item == 1 ? "用户文件夹"
                  : item == 2 ? "此电脑" : "回收站";
        }
        if (desktop_context_menu_item_at(g_cur_x, g_cur_y) == item) {
            fill_round_rect(x + 5, item_y, DESKTOP_CONTEXT_MENU_W - 10,
                            DESKTOP_CONTEXT_ROW_H, 5, RGB(219, 232, 249));
        }
        draw_string(label, x + 16, item_y + 8, RGB(39, 45, 56), 18);
    }
}

static void draw_desktop_start_menu(void)
{
    int menu_y = desktop_menu_y();
    int row_y = menu_y + DESKTOP_MENU_PAD;

    fill_round_rect(DESKTOP_MENU_X, menu_y,
                    DESKTOP_MENU_W, DESKTOP_MENU_HEIGHT, 12, RGB(247, 248, 251));
    draw_round_rect(DESKTOP_MENU_X, menu_y,
                    DESKTOP_MENU_W, DESKTOP_MENU_HEIGHT, 12, RGB(194, 200, 210));

    fill_round_rect(DESKTOP_MENU_X + 8, row_y + 2,
                    DESKTOP_MENU_W - 16, DESKTOP_MENU_ROW_H - 4, 7,
                    g_programs_menu_open ? RGB(225, 232, 244)
                                         : RGB(239, 241, 245));
    draw_string("所有程序", DESKTOP_MENU_X + 24, row_y + 11,
                RGB(39, 45, 56), 20);
    draw_string(">", DESKTOP_MENU_X + DESKTOP_MENU_W - 30, row_y + 12,
                RGB(105, 112, 124), 18);

    fill_rect(DESKTOP_MENU_X + 16, row_y + DESKTOP_MENU_ROW_H,
              DESKTOP_MENU_W - 32, 1, RGB(218, 222, 229));

    row_y += DESKTOP_MENU_ROW_H + 4;
    draw_string("关机", DESKTOP_MENU_X + 24, row_y + 11,
                RGB(39, 45, 56), 20);
    row_y += DESKTOP_MENU_ROW_H;
    draw_string("重启", DESKTOP_MENU_X + 24, row_y + 11,
                RGB(39, 45, 56), 20);

    if (g_programs_menu_open) {
        int sub_x = desktop_programs_x();
        int sub_y = desktop_programs_y();
        int item;
        const char *labels[4] = {
            "文件管理", "Hello Lunar", "浏览器", "附件（笔记本）"
        };

        fill_round_rect(sub_x, sub_y, DESKTOP_PROGRAMS_W,
                        DESKTOP_PROGRAMS_H, 10, RGB(247, 248, 251));
        draw_round_rect(sub_x, sub_y, DESKTOP_PROGRAMS_W,
                        DESKTOP_PROGRAMS_H, 10, RGB(194, 200, 210));
        for (item = 0; item < 4; ++item) {
            int item_y = sub_y + DESKTOP_PROGRAMS_PAD +
                         item * DESKTOP_PROGRAMS_ROW_H;
            if (desktop_program_item_at(g_cur_x, g_cur_y) == item) {
                fill_round_rect(sub_x + 5, item_y, DESKTOP_PROGRAMS_W - 10,
                                DESKTOP_PROGRAMS_ROW_H - 2, 6,
                                RGB(219, 232, 249));
            }
            if (item == 0) {
                draw_file_manager_icon(sub_x + 13, item_y + 8, 24);
            } else if (item == 1) {
                draw_rgba_icon_scaled(g_hello_lunar_icon_rgba,
                                      HELLO_LUNAR_ICON_SIZE, 24,
                                      sub_x + 13, item_y + 8);
            } else if (item == 2) {
                draw_rgba_icon(g_browser_icon_rgba, BROWSER_ICON_SIZE,
                               sub_x + 13, item_y + 8);
            } else {
                draw_notepad_icon(sub_x + 13, item_y + 8, 24);
            }
            draw_string(labels[item], sub_x + 48, item_y + 10,
                        RGB(39, 45, 56), 18);
        }
    }
}

static void draw_desktop_icon_label(const char *label, int center_x, int y)
{
    draw_string_center(label, center_x + 1, y + 1, RGB(20, 24, 32), 16);
    draw_string_center(label, center_x, y, RGB(255, 255, 255), 16);
}

static void draw_desktop_user_folder_icon(int x, int y)
{
    uint32_t folder = RGB(235, 174, 45);
    uint32_t badge = RGB(64, 112, 184);

    fill_round_rect(x + 3, y + 11, 42, 34, 5, RGB(187, 126, 28));
    fill_round_rect(x + 7, y + 7, 21, 12, 4, RGB(241, 190, 69));
    fill_round_rect(x + 4, y + 14, 42, 30, 5, folder);
    draw_round_rect(x + 4, y + 14, 42, 30, 5, RGB(255, 224, 139));
    fill_circle(x + 25, y + 26, 6, badge);
    fill_round_rect(x + 15, y + 32, 20, 9, 4, badge);
}

static void draw_desktop_computer_icon(int x, int y)
{
    fill_round_rect(x + 3, y + 4, 42, 31, 5, RGB(224, 230, 238));
    draw_round_rect(x + 3, y + 4, 42, 31, 5, RGB(250, 252, 255));
    fill_round_rect(x + 7, y + 8, 34, 23, 3, RGB(40, 100, 150));
    fill_rect(x + 10, y + 11, 28, 2, RGB(105, 179, 220));
    fill_rect(x + 21, y + 35, 7, 7, RGB(195, 203, 214));
    fill_round_rect(x + 15, y + 41, 20, 5, 2, RGB(225, 230, 237));
}

static void draw_desktop_recycle_icon(int x, int y)
{
    int i;

    fill_round_rect(x + 9, y + 12, 30, 33, 5, RGB(212, 224, 232));
    draw_round_rect(x + 9, y + 12, 30, 33, 5, RGB(250, 252, 255));
    fill_round_rect(x + 6, y + 8, 36, 5, 2, RGB(72, 137, 182));
    fill_round_rect(x + 18, y + 4, 12, 4, 2, RGB(150, 165, 177));
    for (i = 0; i < 3; ++i) {
        fill_round_rect(x + 16 + i * 7, y + 19, 3, 19, 1,
                        RGB(112, 153, 177));
    }
}

static void draw_desktop_hello_shortcut_icon(int x, int y)
{
    fill_round_rect(x, y, DESKTOP_ICON_SIZE, DESKTOP_ICON_SIZE, 8,
                    RGB(248, 249, 253));
    draw_round_rect(x, y, DESKTOP_ICON_SIZE, DESKTOP_ICON_SIZE, 8,
                    RGB(224, 229, 239));
    draw_rgba_icon(g_hello_lunar_icon_rgba, HELLO_LUNAR_ICON_SIZE, x, y);
    fill_round_rect(x + 1, y + 32, 18, 15, 4, RGB(39, 111, 213));
    draw_action_line(x + 5, y + 40, x + 13, y + 40,
                     RGB(255, 255, 255));
    draw_action_line(x + 10, y + 37, x + 13, y + 40,
                     RGB(255, 255, 255));
    draw_action_line(x + 13, y + 40, x + 10, y + 43,
                     RGB(255, 255, 255));
}

static void draw_desktop_icons(void)
{
    int center_x = DESKTOP_ICON_X + DESKTOP_ICON_SIZE / 2;
    int y = DESKTOP_ICON_TOP;

    if (g_desktop_selected_icons & (1 << 0)) {
        fill_round_rect_alpha(DESKTOP_ICON_HIT_X, y - DESKTOP_ICON_HIT_Y_PAD,
                              DESKTOP_ICON_HIT_W, DESKTOP_ICON_HIT_H, 8,
                              RGB(76, 158, 238), 48);
        draw_round_rect(DESKTOP_ICON_HIT_X, y - DESKTOP_ICON_HIT_Y_PAD,
                        DESKTOP_ICON_HIT_W, DESKTOP_ICON_HIT_H, 8,
                        RGB(112, 184, 255));
    }
    draw_desktop_user_folder_icon(DESKTOP_ICON_X, y);
    draw_desktop_icon_label("用户文件夹", center_x, y + 54);

    y += DESKTOP_ICON_STEP;
    if (g_desktop_selected_icons & (1 << 1)) {
        fill_round_rect_alpha(DESKTOP_ICON_HIT_X, y - DESKTOP_ICON_HIT_Y_PAD,
                              DESKTOP_ICON_HIT_W, DESKTOP_ICON_HIT_H, 8,
                              RGB(76, 158, 238), 48);
        draw_round_rect(DESKTOP_ICON_HIT_X, y - DESKTOP_ICON_HIT_Y_PAD,
                        DESKTOP_ICON_HIT_W, DESKTOP_ICON_HIT_H, 8,
                        RGB(112, 184, 255));
    }
    draw_desktop_computer_icon(DESKTOP_ICON_X, y);
    draw_desktop_icon_label("此电脑", center_x, y + 54);

    y += DESKTOP_ICON_STEP;
    if (g_desktop_selected_icons & (1 << 2)) {
        fill_round_rect_alpha(DESKTOP_ICON_HIT_X, y - DESKTOP_ICON_HIT_Y_PAD,
                              DESKTOP_ICON_HIT_W, DESKTOP_ICON_HIT_H, 8,
                              RGB(76, 158, 238), 48);
        draw_round_rect(DESKTOP_ICON_HIT_X, y - DESKTOP_ICON_HIT_Y_PAD,
                        DESKTOP_ICON_HIT_W, DESKTOP_ICON_HIT_H, 8,
                        RGB(112, 184, 255));
    }
    draw_desktop_recycle_icon(DESKTOP_ICON_X, y);
    draw_desktop_icon_label("回收站", center_x, y + 54);

    y += DESKTOP_ICON_STEP;
    if (g_desktop_selected_icons & (1 << 3)) {
        fill_round_rect_alpha(DESKTOP_ICON_HIT_X, y - DESKTOP_ICON_HIT_Y_PAD,
                              DESKTOP_ICON_HIT_W, DESKTOP_ICON_HIT_H, 8,
                              RGB(76, 158, 238), 48);
        draw_round_rect(DESKTOP_ICON_HIT_X, y - DESKTOP_ICON_HIT_Y_PAD,
                        DESKTOP_ICON_HIT_W, DESKTOP_ICON_HIT_H, 8,
                        RGB(112, 184, 255));
    }
    draw_desktop_hello_shortcut_icon(DESKTOP_ICON_X, y);
    draw_desktop_icon_label(g_hello_lunar_shortcut_name,
                            center_x, y + 54);
}

static int desktop_icon_bounds(int icon, int *x, int *y, int *w, int *h)
{
    if (icon < 0 || icon >= DESKTOP_ICON_COUNT) {
        return 0;
    }
    *x = DESKTOP_ICON_HIT_X;
    *y = DESKTOP_ICON_TOP + icon * DESKTOP_ICON_STEP -
         DESKTOP_ICON_HIT_Y_PAD;
    *w = DESKTOP_ICON_HIT_W;
    *h = DESKTOP_ICON_HIT_H;
    return 1;
}

static int desktop_icon_at(int x, int y)
{
    int icon;
    int icon_x, icon_y, icon_w, icon_h;

    for (icon = 0; icon < DESKTOP_ICON_COUNT; ++icon) {
        desktop_icon_bounds(icon, &icon_x, &icon_y, &icon_w, &icon_h);
        if (inside(x, y, icon_x, icon_y, icon_w, icon_h)) {
            return icon;
        }
    }
    return -1;
}

static void desktop_selection_toggle(int x0, int y0, int x1, int y1)
{
    int left = x0 < x1 ? x0 : x1;
    int top = y0 < y1 ? y0 : y1;
    int right = x0 > x1 ? x0 : x1;
    int bottom = y0 > y1 ? y0 : y1;
    int width = right - left + 1;
    int height = bottom - top + 1;
    int radius = 8;
    int row;

    if (width < 1 || height < 1) {
        return;
    }
    if (radius * 2 > width) radius = width / 2;
    if (radius * 2 > height) radius = height / 2;

    for (row = 0; row < height; ++row) {
        int inset;
        int span;
        int border;
        int col;

        if (!round_span(row, width, height, radius, &inset, &span)) {
            continue;
        }
        border = row < 2 || row >= height - 2 ? span
               : (span < 2 ? span : 2);
        for (col = 0; col < border; ++col) {
            int px = left + inset + col;
            int py = top + row;
            if (px >= 0 && py >= 0 && px < g_width && py < g_height) {
                g_fb[(size_t)py * (size_t)g_pitch + (size_t)px] ^=
                    RGB(0x55, 0x9A, 0xFF);
            }
        }
        if (row >= 2 && row < height - 2 && span > 2) {
            for (col = span - 2; col < span; ++col) {
                int px = left + inset + col;
                int py = top + row;
                if (col >= 0 && px >= 0 && py >= 0 &&
                    px < g_width && py < g_height) {
                    g_fb[(size_t)py * (size_t)g_pitch + (size_t)px] ^=
                        RGB(0x55, 0x9A, 0xFF);
                }
            }
        }
    }
}

static void draw_desktop_launch_notice(void)
{
    int width = g_width < 480 ? g_width - 24 : 456;
    int height = 184;
    int x;
    int y;

    if (!g_desktop_launch_notice_open || width < 220 || g_height < height + 24) {
        return;
    }
    x = (g_width - width) / 2;
    y = (g_height - height) / 2;

    fill_round_rect(x, y, width, height, 14, RGB(247, 248, 251));
    draw_round_rect(x, y, width, height, 14, RGB(105, 117, 136));
    fill_round_rect(x + 1, y + 1, width - 2, 42, 13,
                    RGB(39, 111, 190));
    fill_rect(x + 1, y + 31, width - 2, 12, RGB(39, 111, 190));
    draw_string("无法打开此项目", x + 18, y + 12,
                RGB(255, 255, 255), 18);

    fill_round_rect(x + width - 36, y + 8, 24, 24, 6,
                    RGB(202, 77, 82));
    draw_action_line(x + width - 29, y + 15, x + width - 19, y + 25,
                     RGB(255, 255, 255));
    draw_action_line(x + width - 19, y + 15, x + width - 29, y + 25,
                     RGB(255, 255, 255));

    if (g_desktop_launch_notice_kind == DESKTOP_NOTICE_HELLO) {
        draw_string_center_fit("L:\\Lunar\\Hello Lunar.zex 尚未部署。",
                               g_width / 2, y + 66, RGB(46, 53, 65),
                               16, width - 32, 22);
        draw_string_center("需要 L: 文件系统与 ZEX 加载器。",
                           g_width / 2, y + 91, RGB(46, 53, 65), 16);
    } else {
        draw_string_center("系统尚未实现文件系统。",
                           g_width / 2, y + 66, RGB(46, 53, 65), 16);
        draw_string_center("目前无法访问此位置。",
                           g_width / 2, y + 91, RGB(46, 53, 65), 16);
    }
    fill_round_rect(x + width / 2 - 42, y + height - 42, 84, 30, 7,
                    RGB(39, 111, 190));
    draw_string_center("确定", g_width / 2, y + height - 35,
                       RGB(255, 255, 255), 16);
}

static int desktop_launch_notice_button_at(int x, int y)
{
    int width = g_width < 480 ? g_width - 24 : 456;
    int height = 184;
    int dialog_x;
    int dialog_y;

    if (!g_desktop_launch_notice_open ||
        width < 220 || g_height < height + 24) {
        return 0;
    }
    dialog_x = (g_width - width) / 2;
    dialog_y = (g_height - height) / 2;
    return inside(x, y, dialog_x + width - 36, dialog_y + 8, 24, 24) ||
           inside(x, y, dialog_x + width / 2 - 42,
                  dialog_y + height - 42, 84, 30);
}

static void draw_desktop_screen(void)
{
    int bar_y = desktop_bar_y();
    int button_y = bar_y + 8;
    int expand_x = desktop_expand_x();
    int show_x = desktop_show_x();
    int i;

    draw_wallpaper_background();
    draw_desktop_icons();
    if (g_desktop_pointer_dragging &&
        g_desktop_pointer_icon < 0 && !g_desktop_selection_visible) {
        desktop_selection_toggle(g_desktop_pointer_start_x,
                                 g_desktop_pointer_start_y,
                                 g_desktop_selection_x,
                                 g_desktop_selection_y);
        g_desktop_selection_visible = 1;
    }
    for (i = 0; i < g_window_z_count; ++i) {
        int window = g_window_z_order[i];
        if (!desktop_window_open_state(window) ||
            desktop_window_minimized_state(window)) {
            continue;
        }
        if (window == DESKTOP_WINDOW_BROWSER) {
            draw_desktop_browser();
        } else if (window == DESKTOP_WINDOW_HELLO) {
            draw_desktop_hello_window();
        } else if (window == DESKTOP_WINDOW_FILES) {
            draw_file_manager_window();
        } else if (window == DESKTOP_WINDOW_NOTEPAD) {
            draw_notepad_window();
        }
    }
    if (g_start_menu_open) {
        draw_desktop_start_menu();
    }
    if (g_tray_open) {
        draw_tray_popup();
    }
    if (g_network_popup_open) {
        draw_network_popup();
    }
    if (g_volume_popup_open) {
        draw_volume_popup();
    }
    draw_desktop_launch_notice();
    draw_desktop_context_menu();

    fill_round_rect(0, bar_y, g_width,
                    DESKTOP_BAR_HEIGHT + DESKTOP_BAR_RADIUS,
                    DESKTOP_BAR_RADIUS, RGB(0, 88, 106));
    draw_round_rect_thick(0, bar_y, g_width,
                          DESKTOP_BAR_HEIGHT + DESKTOP_BAR_RADIUS,
                          DESKTOP_BAR_RADIUS, 2, RGB(246, 248, 252));
    fill_round_rect(DESKTOP_START_X, button_y,
                    DESKTOP_START_W, DESKTOP_START_H, 9,
                    g_start_menu_open ? RGB(75, 91, 119)
                                      : RGB(48, 54, 66));
    draw_logo(DESKTOP_START_X + 22, button_y + DESKTOP_START_H / 2, 24);
    fill_round_rect(DESKTOP_BROWSER_X, button_y,
                    DESKTOP_BROWSER_W, DESKTOP_START_H, 9,
                    g_browser_open ? RGB(75, 91, 119)
                                   : RGB(48, 54, 66));
    draw_rgba_icon(g_browser_icon_rgba, BROWSER_ICON_SIZE,
                   DESKTOP_BROWSER_X + 10, button_y + 6);
    draw_desktop_task_buttons();
    fill_round_rect(expand_x, button_y, DESKTOP_EXPAND_W, DESKTOP_START_H, 9,
                    g_tray_open ? RGB(0, 105, 124) : RGB(0, 72, 88));
    draw_icon_alpha_24(g_expand_icon_alpha, expand_x + 6, button_y + 6,
                       RGB(246, 248, 252));
    draw_desktop_tray();
    fill_rect(show_x + DESKTOP_SHOW_W / 2 - 1, button_y + 2, 2,
              DESKTOP_START_H - 4, RGB(246, 248, 252));
}

static void desktop_composite_begin(void)
{
#ifndef LUNAR_HOST_PREVIEW
    if (g_width == WALLPAPER_BUF_W && g_height == WALLPAPER_BUF_H) {
        g_real_fb = g_fb;
        g_fb = g_backbuf;
        g_composite_active = 1;
    }
#endif
}

static void desktop_composite_end(void)
{
#ifndef LUNAR_HOST_PREVIEW
    if (g_composite_active) {
        int row;
        for (row = 0; row < g_height; ++row) {
            const uint32_t *src = g_backbuf + (size_t)row * WALLPAPER_BUF_W;
            uint32_t       *dst = g_real_fb + (size_t)row * (size_t)g_pitch;
            int             col;
            for (col = 0; col < g_width; ++col) {
                dst[col] = src[col];
            }
        }
        g_fb = g_real_fb;
        g_composite_active = 0;
    }
#endif
}

static void desktop_redraw(void)
{
    cursor_suspend();
    if (g_desktop_selection_visible) {
        desktop_selection_toggle(g_desktop_pointer_start_x,
                                 g_desktop_pointer_start_y,
                                 g_desktop_selection_x,
                                 g_desktop_selection_y);
        g_desktop_selection_visible = 0;
    }
    if (g_keyboard_window_visible) {
        g_keyboard_underlay_valid = 0;
    }
    draw_desktop_screen();
    if (g_keyboard_window_visible && !g_keyboard_window_minimized) {
        keyboard_window_render();
    }
    g_cursor_id = cursor_pick_id(g_cur_x, g_cur_y);
    cursor_resume();
}

static uint8_t cmos_read(uint8_t reg)
{
    outb(0x70, reg);
    return inb(0x71);
}

static int rtc_decode(uint8_t value, int binary)
{
    if (binary) {
        return value;
    }
    return (value & 0x0F) + ((value >> 4) * 10);
}

static void rtc_format_pair(char *out, int value)
{
    out[0] = (char)('0' + (value / 10) % 10);
    out[1] = (char)('0' + value % 10);
}

static int rtc_update_strings(void)
{
    uint8_t sec, min, hour, day, month, year, status_b;
    uint8_t sec2, min2, hour2, day2, month2, year2;
    int binary, hour24, pm, retries, wait;
    static int error_reported;

    for (retries = 0; retries < 4; retries++) {
        for (wait = 0; wait < 100000; wait++) {
            if ((cmos_read(0x0A) & 0x80) == 0) {
                break;
            }
        }
        sec = cmos_read(0x00);
        min = cmos_read(0x02);
        hour = cmos_read(0x04);
        day = cmos_read(0x07);
        month = cmos_read(0x08);
        year = cmos_read(0x09);
        status_b = cmos_read(0x0B);
        if ((cmos_read(0x0A) & 0x80) != 0) {
            continue;
        }
        sec2 = cmos_read(0x00);
        min2 = cmos_read(0x02);
        hour2 = cmos_read(0x04);
        day2 = cmos_read(0x07);
        month2 = cmos_read(0x08);
        year2 = cmos_read(0x09);
        if (sec != sec2 || min != min2 || hour != hour2 ||
            day != day2 || month != month2 || year != year2) {
            continue;
        }

        binary = (status_b & 0x04) != 0;
        hour24 = (status_b & 0x02) != 0;
        pm = !hour24 && (hour & 0x80) != 0;
        sec = (uint8_t)rtc_decode(sec, binary);
        min = (uint8_t)rtc_decode(min, binary);
        hour = (uint8_t)rtc_decode((uint8_t)(hour & 0x7F), binary);
        day = (uint8_t)rtc_decode(day, binary);
        month = (uint8_t)rtc_decode(month, binary);
        year = (uint8_t)rtc_decode(year, binary);

        if (pm) {
            hour = (uint8_t)((hour % 12) + 12);
        } else if (!hour24 && hour == 12) {
            hour = 0;
        }
        if (sec > 59 || min > 59 || hour > 23 ||
            day < 1 || day > 31 || month < 1 || month > 12 || year > 99) {
            break;
        }

        rtc_format_pair(g_clock_time, hour);
        g_clock_time[2] = ':';
        rtc_format_pair(g_clock_time + 3, min);
        g_clock_time[5] = ':';
        rtc_format_pair(g_clock_time + 6, sec);
        g_clock_time[8] = 0;
        rtc_format_pair(g_clock_date, year);
        g_clock_date[2] = '/';
        rtc_format_pair(g_clock_date + 3, month);
        g_clock_date[5] = '/';
        rtc_format_pair(g_clock_date + 6, day);
        g_clock_date[8] = 0;
        return 1;
    }

    if (!error_reported) {
        serial_puts("[lunar] CMOS RTC read failed; keeping last clock value\r\n");
        error_reported = 1;
    }
    return 0;
}

static void desktop_tray_redraw(void)
{
    int x, y, w;

    if (!g_desktop_active) {
        return;
    }
    x = desktop_tray_x();
    y = desktop_bar_y() + 2;
    w = desktop_expand_x() - x - 4;
    if (g_keyboard_window_visible && !g_keyboard_window_minimized &&
        keyboard_window_covers_rect(x, y, w, DESKTOP_BAR_HEIGHT - 2)) {
        return;
    }
    cursor_suspend();
    fill_rect(x, y, w, DESKTOP_BAR_HEIGHT - 2, RGB(0, 88, 106));
    draw_desktop_tray();
    cursor_resume();
}

static void desktop_clock_redraw(void)
{
    int x, y;

    if (!g_desktop_active) {
        return;
    }
    x = desktop_clock_x();
    y = desktop_bar_y() + 2;
    if (g_keyboard_window_visible && !g_keyboard_window_minimized &&
        keyboard_window_covers_rect(x, y, DESKTOP_CLOCK_W,
                                    DESKTOP_BAR_HEIGHT - 2)) {
        return;
    }
    cursor_suspend();
    fill_rect(x, y, DESKTOP_CLOCK_W, DESKTOP_BAR_HEIGHT - 2,
              RGB(0, 88, 106));
    draw_desktop_clock();
    cursor_resume();
}

static void format_ipv4(char out[16], const uint8_t address[4])
{
    int part, pos = 0;

    for (part = 0; part < 4; part++) {
        uint8_t value = address[part];
        if (value >= 100) {
            out[pos++] = (char)('0' + value / 100);
        }
        if (value >= 10) {
            out[pos++] = (char)('0' + (value / 10) % 10);
        }
        out[pos++] = (char)('0' + value % 10);
        if (part != 3) {
            out[pos++] = '.';
        }
    }
    out[pos] = 0;
}

static void desktop_network_poll(void)
{
    uint8_t address[4] = {0, 0, 0, 0};
    char previous_ip[16];
    int previous_link = g_network_link_up;
    int previous_lease = g_network_lease;
    int i;

    net_e1000_poll();
    if (!g_network_device_ready) {
        return;
    }

    for (i = 0; i < 16; i++) {
        previous_ip[i] = g_network_ip_text[i];
    }
    g_network_link_up = net_e1000_link_up();
    g_network_lease = net_e1000_has_lease();
    if (g_network_lease) {
        net_e1000_get_ipv4(address);
    }
    format_ipv4(g_network_ip_text, address);

    if (previous_link != g_network_link_up ||
        previous_lease != g_network_lease ||
        !text_equals(previous_ip, g_network_ip_text)) {
        if (!previous_lease && g_network_lease) {
            serial_puts("[lunar] DHCP lease acquired: ");
            serial_puts(g_network_ip_text);
            serial_puts("\r\n");
        }
        if (g_desktop_active) {
            if (g_network_popup_open) {
                desktop_redraw();
            } else {
                desktop_tray_redraw();
            }
        }
    }
}

static void desktop_clock_poll(void)
{
    uint16_t now;
    uint32_t elapsed;

    if (!g_desktop_active) {
        return;
    }
    now = pit_read();
    elapsed = (uint32_t)(uint16_t)(g_desktop_clock_prev - now);
    g_desktop_clock_prev = now;
    g_desktop_clock_acc += elapsed;
    if (g_desktop_clock_acc < PIT_HZ) {
        return;
    }
    g_desktop_clock_acc -= PIT_HZ;
    if (rtc_update_strings()) {
        desktop_clock_redraw();
    }
}

static void desktop_enter(void)
{
    int hello_width = g_width - 32;
    int hello_height = g_height - 32;

    cursor_suspend();
    g_keyboard_window_visible = 0;
    g_keyboard_window_minimized = 0;
    g_keyboard_window_maximized = 0;
    g_keyboard_window_dragging = 0;
    g_virtual_key_count = 0;
    g_keyboard_underlay_valid = 0;
    g_pwd_focus = 0;
    g_start_menu_open = 0;
    g_programs_menu_open = 0;
    g_browser_open = 0;
    g_browser_minimized = 0;
    g_browser_maximized = 0;
    g_browser_x = 0;
    g_browser_y = 0;
    g_browser_w = 0;
    g_browser_h = 0;
    g_window_z_count = 0;
    g_hello_was_minimized = 0;
    g_hello_was_visible = 0;
    g_hello_window_visible = 0;
    g_hello_window_minimized = 0;
    g_hello_window_maximized = 0;
    g_file_manager_visible = 0;
    g_file_manager_minimized = 0;
    g_file_manager_maximized = 0;
    g_file_manager_view = FILE_MANAGER_VIEW_USER;
    g_file_manager_w = 0;
    g_file_manager_h = 0;
    g_file_manager_was_minimized = 0;
    g_file_manager_was_visible = 0;
    g_notepad_visible = 0;
    g_notepad_minimized = 0;
    g_notepad_maximized = 0;
    g_notepad_w = 0;
    g_notepad_h = 0;
    g_notepad_focus = 0;
    g_notepad_was_minimized = 0;
    g_notepad_was_visible = 0;
    g_notepad_text_len = 0;
    g_notepad_text[0] = 0;
    if (hello_width > HELLO_WINDOW_WIDTH) {
        hello_width = HELLO_WINDOW_WIDTH;
    }
    if (hello_height > HELLO_WINDOW_HEIGHT) {
        hello_height = HELLO_WINDOW_HEIGHT;
    }
    if (hello_width < 320) {
        hello_width = g_width - 16;
    }
    if (hello_height < 240) {
        hello_height = g_height - 16;
    }
    g_hello_window_w = hello_width;
    g_hello_window_h = hello_height;
    g_hello_window_x = (g_width - hello_width) / 2 + 48;
    g_hello_window_y = (g_height - hello_height) / 2 - 28;
    if (g_hello_window_x + hello_width > g_width - 8) {
        g_hello_window_x = g_width - hello_width - 8;
    }
    if (g_hello_window_x < 8) g_hello_window_x = 8;
    if (g_hello_window_y < 8) g_hello_window_y = 8;
    g_tray_open = 0;
    g_network_popup_open = 0;
    g_volume_popup_open = 0;
    g_browser_address_focus = 0;
    g_ime_pinyin_len = 0;
    g_ime_pinyin[0] = 0;
    g_show_desktop_active = 0;
    g_browser_was_minimized = 0;
    g_desktop_selected_icons = 0;
    g_desktop_pointer_down = 0;
    g_desktop_pointer_icon = -1;
    g_desktop_pointer_dragging = 0;
    g_desktop_window_dragging = 0;
    g_desktop_window_drag_pending = 0;
    g_desktop_drag_window = 0;
    g_desktop_selection_visible = 0;
    g_desktop_launch_notice_open = 0;
    g_desktop_context_open = 0;
    g_desktop_context_icon = -1;
    g_desktop_last_icon_click = -1;
    g_desktop_mouse_prev = pit_read();
    g_desktop_mouse_ticks = 0;
    g_desktop_active = 1;
    hello_window_open();
    rtc_update_strings();
    g_desktop_clock_prev = pit_read();
    g_desktop_clock_acc = 0;
    g_blink_acc = 0;
    g_caret_on = 1;
    draw_desktop_screen();
    g_cursor_id = cursor_pick_id(g_cur_x, g_cur_y);
    cursor_resume();
    serial_puts("[lunar] desktop rendered\r\n");
}

static int desktop_control_at(int x, int y)
{
    if (g_desktop_launch_notice_open) {
        return desktop_launch_notice_button_at(x, y);
    }
    if (g_desktop_context_open &&
        inside(x, y, desktop_context_menu_x(), desktop_context_menu_y(),
               DESKTOP_CONTEXT_MENU_W, desktop_context_menu_height())) {
        return 1;
    }
    if (desktop_icon_at(x, y) >= 0) {
        return 1;
    }

    if (desktop_tray_button_at(x, y) >= 0 ||
        desktop_task_button_at(x, y) >= 0 ||
        (g_tray_open &&
         inside(x, y, tray_popup_x(), tray_popup_y(),
                TRAY_POPUP_W, tray_popup_height())) ||
        (g_network_popup_open &&
         inside(x, y, network_popup_x(), network_popup_y(),
                NETWORK_POPUP_W, NETWORK_POPUP_H)) ||
        (g_volume_popup_open &&
         inside(x, y, volume_popup_x(), volume_popup_y(),
                VOLUME_POPUP_W, VOLUME_POPUP_H))) {
        return 1;
    }

    if (g_keyboard_window_visible &&
        (keyboard_window_control_at(x, y) >= 0 ||
         keyboard_window_key_at(x, y) >= 0)) {
        return 1;
    }

    if (hello_window_control_at(x, y) != BROWSER_CONTROL_NONE) {
        return 1;
    }
    if (file_manager_control_at(x, y) != BROWSER_CONTROL_NONE ||
        file_manager_nav_at(x, y) >= 0) {
        return 1;
    }
    if (notepad_window_control_at(x, y) != BROWSER_CONTROL_NONE) {
        return 1;
    }

    if (inside(x, y, DESKTOP_START_X, desktop_start_y(),
               DESKTOP_START_W, DESKTOP_START_H) ||
        inside(x, y, DESKTOP_BROWSER_X, desktop_start_y(),
               DESKTOP_BROWSER_W, DESKTOP_START_H) ||
        inside(x, y, desktop_expand_x(), desktop_start_y(),
               DESKTOP_EXPAND_W, DESKTOP_START_H) ||
        inside(x, y, desktop_show_x(), desktop_start_y(),
               DESKTOP_SHOW_W, DESKTOP_START_H)) {
        return 1;
    }

    if (g_start_menu_open) {
        int menu_y = desktop_menu_y();
        int row_y = menu_y + DESKTOP_MENU_PAD;

        if (inside(x, y, DESKTOP_MENU_X, row_y,
                   DESKTOP_MENU_W, DESKTOP_MENU_ROW_H) ||
            inside(x, y, DESKTOP_MENU_X, row_y + DESKTOP_MENU_ROW_H + 4,
                   DESKTOP_MENU_W, 2 * DESKTOP_MENU_ROW_H)) {
            return 1;
        }
        if (g_programs_menu_open &&
            inside(x, y, desktop_programs_x(), desktop_programs_y(),
                   DESKTOP_PROGRAMS_W, DESKTOP_PROGRAMS_H)) {
            return 1;
        }
        if (inside(x, y, DESKTOP_MENU_X, menu_y,
                   DESKTOP_MENU_W, DESKTOP_MENU_HEIGHT)) {
            return 1;
        }
    }

    if (g_browser_open && !g_browser_minimized) {
        if (browser_control_at(x, y) != BROWSER_CONTROL_NONE ||
            browser_address_hit(x, y)) {
            return 1;
        }
    }
    return 0;
}

static void desktop_icon_open(int icon)
{
    if (icon == 3) {
        hello_window_open();
        desktop_redraw();
        return;
    }
    file_manager_open(icon);
    desktop_redraw();
}

static void desktop_right_click(int x, int y)
{
    int icon;

    if (!g_desktop_active) {
        return;
    }
    if (y >= desktop_bar_y() || desktop_window_at(x, y) != 0) {
        if (g_desktop_context_open) {
            g_desktop_context_open = 0;
            desktop_redraw();
        }
        return;
    }
    if (g_start_menu_open || g_tray_open || g_network_popup_open ||
        g_volume_popup_open || g_desktop_launch_notice_open) {
        return;
    }

    icon = desktop_icon_at(x, y);
    if (icon >= 0) {
        g_desktop_selected_icons = 1 << icon;
        g_desktop_last_icon_click = -1;
    }
    g_desktop_context_icon = icon;
    g_desktop_context_x = x;
    g_desktop_context_y = y;
    g_desktop_context_open = 1;
    g_desktop_launch_notice_open = 0;
    g_start_menu_open = 0;
    g_programs_menu_open = 0;
    g_tray_open = 0;
    g_network_popup_open = 0;
    g_volume_popup_open = 0;
    desktop_redraw();
}

static void desktop_pointer_down(int x, int y)
{
    int icon;
    int window;
    int interactive;

    if (g_desktop_launch_notice_open || g_desktop_context_open ||
        g_start_menu_open ||
        g_tray_open || g_network_popup_open ||
        g_volume_popup_open) {
        desktop_click(x, y);
        return;
    }

    window = desktop_window_at(x, y);
    if (window != 0) {
        int top = desktop_window_top();
        if (window != top) {
            desktop_window_raise(window);
            desktop_redraw();
        }
        if (window != desktop_window_top() ||
            desktop_window_maximized(window)) {
            desktop_click(x, y);
            return;
        }
        if (window == DESKTOP_WINDOW_BROWSER) {
            interactive = browser_control_at(x, y) != BROWSER_CONTROL_NONE ||
                          browser_address_hit(x, y);
        } else if (window == DESKTOP_WINDOW_HELLO) {
            interactive = hello_window_control_at(x, y) !=
                          BROWSER_CONTROL_NONE;
        } else if (window == DESKTOP_WINDOW_FILES) {
            interactive = file_manager_control_at(x, y) !=
                          BROWSER_CONTROL_NONE ||
                          file_manager_nav_at(x, y) >= 0;
        } else {
            interactive = notepad_window_control_at(x, y) !=
                          BROWSER_CONTROL_NONE;
        }
        if (!interactive) {
            g_desktop_window_dragging = 0;
            g_desktop_window_drag_pending = 1;
            g_desktop_drag_window = window;
            g_desktop_window_drag_start_x = x;
            g_desktop_window_drag_start_y = y;
            return;
        }
        desktop_click(x, y);
        return;
    }

    if (desktop_control_at(x, y) && desktop_icon_at(x, y) < 0) {
        desktop_click(x, y);
        return;
    }

    icon = desktop_icon_at(x, y);
    g_desktop_pointer_down = 1;
    g_desktop_pointer_icon = icon;
    g_desktop_pointer_dragging = 0;
    g_desktop_pointer_start_x = x;
    g_desktop_pointer_start_y = y;
    g_desktop_selection_x = x;
    g_desktop_selection_y = y;

    if (icon >= 0) {
        g_desktop_selected_icons = 1 << icon;
        desktop_redraw();
    }
}

static void desktop_pointer_move(int x, int y)
{
    int dx;
    int dy;

    if (!g_desktop_pointer_down) {
        return;
    }

    dx = x - g_desktop_pointer_start_x;
    dy = y - g_desktop_pointer_start_y;
    if (!g_desktop_pointer_dragging &&
        (dx <= -4 || dx >= 4 || dy <= -4 || dy >= 4)) {
        g_desktop_pointer_dragging = 1;
    }
    if (!g_desktop_pointer_dragging) {
        return;
    }
    if (g_desktop_pointer_icon >= 0) {
        g_desktop_selection_x = x;
        g_desktop_selection_y = y;
        return;
    }
    if (x == g_desktop_selection_x && y == g_desktop_selection_y) {
        return;
    }

    cursor_suspend();
    if (g_desktop_selection_visible) {
        desktop_selection_toggle(g_desktop_pointer_start_x,
                                 g_desktop_pointer_start_y,
                                 g_desktop_selection_x,
                                 g_desktop_selection_y);
    }
    g_desktop_selection_visible = 0;
    g_desktop_selection_x = x;
    g_desktop_selection_y = y;
    if (g_desktop_pointer_icon < 0) {
        desktop_selection_toggle(g_desktop_pointer_start_x,
                                 g_desktop_pointer_start_y,
                                 g_desktop_selection_x,
                                 g_desktop_selection_y);
        g_desktop_selection_visible = 1;
    }
    cursor_resume();
}

static void desktop_pointer_up(int x, int y)
{
    int icon;
    int was_dragging;

    if (!g_desktop_pointer_down) {
        return;
    }
    desktop_pointer_move(x, y);
    was_dragging = g_desktop_pointer_dragging;
    if (g_desktop_selection_visible) {
        cursor_suspend();
        desktop_selection_toggle(g_desktop_pointer_start_x,
                                 g_desktop_pointer_start_y,
                                 g_desktop_selection_x,
                                 g_desktop_selection_y);
        g_desktop_selection_visible = 0;
        cursor_resume();
    }

    if (was_dragging) {
        if (g_desktop_pointer_icon < 0) {
            int left = g_desktop_pointer_start_x < g_desktop_selection_x
                     ? g_desktop_pointer_start_x : g_desktop_selection_x;
            int top = g_desktop_pointer_start_y < g_desktop_selection_y
                    ? g_desktop_pointer_start_y : g_desktop_selection_y;
            int right = g_desktop_pointer_start_x > g_desktop_selection_x
                      ? g_desktop_pointer_start_x : g_desktop_selection_x;
            int bottom = g_desktop_pointer_start_y > g_desktop_selection_y
                       ? g_desktop_pointer_start_y : g_desktop_selection_y;
            int candidate;
            int icon_x, icon_y, icon_w, icon_h;

            g_desktop_selected_icons = 0;
            for (candidate = 0; candidate < DESKTOP_ICON_COUNT; ++candidate) {
                desktop_icon_bounds(candidate, &icon_x, &icon_y,
                                    &icon_w, &icon_h);
                if (right >= icon_x && left < icon_x + icon_w &&
                    bottom >= icon_y && top < icon_y + icon_h) {
                    g_desktop_selected_icons |= 1 << candidate;
                }
            }
        } else {
            g_desktop_selected_icons = 1 << g_desktop_pointer_icon;
        }
        g_desktop_last_icon_click = -1;
    } else {
        icon = g_desktop_pointer_icon;
        if (icon >= 0 && desktop_icon_at(x, y) == icon) {
            if (g_desktop_last_icon_click == icon &&
                (uint32_t)(g_desktop_mouse_ticks -
                           g_desktop_last_icon_click_ticks) <=
                    DESKTOP_DOUBLE_CLICK_TICKS) {
                g_desktop_last_icon_click = -1;
                desktop_icon_open(icon);
            } else {
                g_desktop_selected_icons = 1 << icon;
                g_desktop_last_icon_click = icon;
                g_desktop_last_icon_click_ticks = g_desktop_mouse_ticks;
            }
        } else {
            if (icon < 0) {
                g_desktop_selected_icons = 0;
            }
            g_desktop_last_icon_click = -1;
        }
    }

    g_desktop_pointer_down = 0;
    g_desktop_pointer_icon = -1;
    g_desktop_pointer_dragging = 0;
    desktop_redraw();
}

static void desktop_start_menu_toggle(void)
{
    g_start_menu_open = !g_start_menu_open;
    g_programs_menu_open = 0;
    g_tray_open = 0;
    g_network_popup_open = 0;
    g_volume_popup_open = 0;
    g_desktop_context_open = 0;
    g_desktop_launch_notice_open = 0;
    desktop_redraw();
}

static void desktop_click(int x, int y)
{
    int menu_y = desktop_menu_y();
    int row_y = menu_y + DESKTOP_MENU_PAD;
    int tray_button;

    if (g_desktop_launch_notice_open) {
        if (desktop_launch_notice_button_at(x, y)) {
            g_desktop_launch_notice_open = 0;
            desktop_redraw();
        }
        return;
    }

    if (g_desktop_context_open) {
        int menu_x = desktop_context_menu_x();
        int menu_y = desktop_context_menu_y();
        int item = desktop_context_menu_item_at(x, y);
        int icon = g_desktop_context_icon;

        g_desktop_context_open = 0;
        if (item >= 0) {
            if (icon >= 0) {
                if (item == 0) {
                    desktop_icon_open(icon);
                } else {
                    desktop_redraw();
                }
                return;
            }
            if (item == 0) {
                desktop_redraw();
            } else {
                file_manager_open(item - 1);
                desktop_redraw();
            }
            return;
        }
        if (inside(x, y, menu_x, menu_y,
                   DESKTOP_CONTEXT_MENU_W,
                   desktop_context_menu_height())) {
            desktop_redraw();
            return;
        }
        desktop_redraw();
    }

    if (!g_start_menu_open && !g_tray_open &&
        !g_network_popup_open && !g_volume_popup_open) {
        int window = desktop_window_at(x, y);
        if (window != 0) {
            if (window != desktop_window_top()) {
                desktop_window_raise(window);
                desktop_redraw();
            }
            desktop_window_click(window, x, y);
            return;
        }
    }

    if (g_network_popup_open) {
        if (inside(x, y, network_popup_x(), network_popup_y(),
                   NETWORK_POPUP_W, NETWORK_POPUP_H)) {
            return;
        }
        g_network_popup_open = 0;
        desktop_redraw();
    }
    if (g_volume_popup_open) {
        if (inside(x, y, volume_popup_x(), volume_popup_y(),
                   VOLUME_POPUP_W, VOLUME_POPUP_H)) {
            int slider_x = volume_popup_x() + 20;
            int slider_y = volume_popup_y() + 60;
            int slider_w = VOLUME_POPUP_W - 40;
            if (inside(x, y, slider_x - 8, slider_y - 10,
                       slider_w + 16, 28)) {
                int value = (x - slider_x) * 100 / slider_w;
                if (value < 0) value = 0;
                if (value > 100) value = 100;
                g_volume_percent = value;
                audio_hda_set_volume((unsigned int)value);
                desktop_redraw();
                system_beep();
            }
            return;
        }
        g_volume_popup_open = 0;
        desktop_redraw();
    }

    if (g_start_menu_open) {
        if (inside(x, y, DESKTOP_MENU_X, row_y,
                   DESKTOP_MENU_W, DESKTOP_MENU_ROW_H)) {
            g_programs_menu_open = !g_programs_menu_open;
            desktop_redraw();
            return;
        }
        if (inside(x, y, DESKTOP_MENU_X, row_y + DESKTOP_MENU_ROW_H + 4,
                   DESKTOP_MENU_W, DESKTOP_MENU_ROW_H)) {
            system_power_off();
            return;
        }
        if (inside(x, y, DESKTOP_MENU_X,
                   row_y + 2 * DESKTOP_MENU_ROW_H + 4,
                   DESKTOP_MENU_W, DESKTOP_MENU_ROW_H)) {
            system_restart();
            return;
        }
        if (desktop_program_item_at(x, y) >= 0) {
            int program = desktop_program_item_at(x, y);
            g_start_menu_open = 0;
            g_programs_menu_open = 0;
            if (program == 0) {
                file_manager_open(FILE_MANAGER_VIEW_USER);
            } else if (program == 1) {
                hello_window_open();
            } else if (program == 2) {
                browser_window_open();
            } else {
                notepad_window_open();
            }
            desktop_redraw();
            return;
        }
        if (g_programs_menu_open &&
            inside(x, y, desktop_programs_x(), desktop_programs_y(),
                   DESKTOP_PROGRAMS_W, DESKTOP_PROGRAMS_H)) {
            return;
        }
    }

    if (g_tray_open) {
        int minimized_program = tray_popup_program_at(x, y);

        if (minimized_program == DESKTOP_TASK_BROWSER) {
            browser_window_open();
            g_tray_open = 0;
            desktop_redraw();
            return;
        }
        if (minimized_program == DESKTOP_TASK_HELLO) {
            hello_window_open();
            g_tray_open = 0;
            desktop_redraw();
            return;
        }
        if (minimized_program == DESKTOP_TASK_FILES) {
            file_manager_open(g_file_manager_view);
            g_tray_open = 0;
            desktop_redraw();
            return;
        }
        if (minimized_program == DESKTOP_TASK_NOTEPAD) {
            notepad_window_open();
            g_tray_open = 0;
            desktop_redraw();
            return;
        }
        if (minimized_program == DESKTOP_TASK_KEYBOARD) {
            g_keyboard_window_minimized = 0;
            g_keyboard_underlay_valid = 0;
            g_tray_open = 0;
            desktop_redraw();
            return;
        }
    }

    {
        int task_button = desktop_task_button_at(x, y);

        if (task_button == DESKTOP_TASK_BROWSER) {
            if (!g_browser_minimized && !g_show_desktop_active &&
                desktop_window_top() == DESKTOP_WINDOW_BROWSER) {
                g_browser_minimized = 1;
                g_browser_address_focus = 0;
            } else {
                browser_window_open();
            }
            desktop_redraw();
            return;
        }
        if (task_button == DESKTOP_TASK_HELLO) {
            if (!g_hello_window_minimized && !g_show_desktop_active &&
                desktop_window_top() == DESKTOP_WINDOW_HELLO) {
                g_hello_window_minimized = 1;
            } else {
                hello_window_open();
            }
            desktop_redraw();
            return;
        }
        if (task_button == DESKTOP_TASK_FILES) {
            if (!g_file_manager_minimized && !g_show_desktop_active &&
                desktop_window_top() == DESKTOP_WINDOW_FILES) {
                g_file_manager_minimized = 1;
            } else {
                file_manager_open(g_file_manager_view);
            }
            desktop_redraw();
            return;
        }
        if (task_button == DESKTOP_TASK_NOTEPAD) {
            if (!g_notepad_minimized && !g_show_desktop_active &&
                desktop_window_top() == DESKTOP_WINDOW_NOTEPAD) {
                g_notepad_minimized = 1;
                g_notepad_focus = 0;
            } else {
                notepad_window_open();
            }
            desktop_redraw();
            return;
        }
        if (task_button == DESKTOP_TASK_KEYBOARD) {
            if (g_keyboard_window_minimized) {
                keyboard_window_open();
            } else {
                keyboard_window_minimize();
            }
            return;
        }
    }

    if (inside(x, y, DESKTOP_START_X, desktop_start_y(),
               DESKTOP_START_W, DESKTOP_START_H)) {
        desktop_start_menu_toggle();
        return;
    }
    if (inside(x, y, DESKTOP_BROWSER_X, desktop_start_y(),
               DESKTOP_BROWSER_W, DESKTOP_START_H)) {
        browser_window_open();
        desktop_redraw();
        return;
    }
    tray_button = desktop_tray_button_at(x, y);
    if (tray_button >= 0) {
        g_start_menu_open = 0;
        g_programs_menu_open = 0;
        g_tray_open = 0;
        if (tray_button == 0) {
            g_network_popup_open = !g_network_popup_open;
            g_volume_popup_open = 0;
        } else if (tray_button == 1) {
            g_volume_popup_open = !g_volume_popup_open;
            g_network_popup_open = 0;
        } else if (tray_button == 2) {
            g_network_popup_open = 0;
            g_volume_popup_open = 0;
            if (!g_notepad_focus) {
                browser_window_open();
            }
            keyboard_window_toggle();
            return;
        } else {
            if (g_ime_pinyin_len > 0) {
                browser_address_commit();
            }
            g_ime_chinese = !g_ime_chinese;
            g_network_popup_open = 0;
            g_volume_popup_open = 0;
        }
        desktop_redraw();
        return;
    }
    if (inside(x, y, desktop_show_x(), desktop_start_y(),
               DESKTOP_SHOW_W, DESKTOP_START_H)) {
        if (g_show_desktop_active) {
            g_show_desktop_active = 0;
            if (g_browser_open) {
                g_browser_minimized = g_browser_was_minimized;
            }
            if (g_hello_was_visible && g_hello_window_visible) {
                g_hello_window_minimized = g_hello_was_minimized;
            }
            if (g_file_manager_was_visible && g_file_manager_visible) {
                g_file_manager_minimized = g_file_manager_was_minimized;
            }
            if (g_notepad_was_visible && g_notepad_visible) {
                g_notepad_minimized = g_notepad_was_minimized;
            }
        } else {
            g_browser_was_minimized =
                g_browser_open && g_browser_minimized;
            if (g_browser_open) {
                g_browser_minimized = 1;
            }
            g_hello_was_visible = g_hello_window_visible;
            g_hello_was_minimized =
                g_hello_window_visible && g_hello_window_minimized;
            if (g_hello_window_visible) {
                g_hello_window_minimized = 1;
            }
            g_file_manager_was_visible = g_file_manager_visible;
            g_file_manager_was_minimized =
                g_file_manager_visible && g_file_manager_minimized;
            if (g_file_manager_visible) {
                g_file_manager_minimized = 1;
            }
            g_notepad_was_visible = g_notepad_visible;
            g_notepad_was_minimized =
                g_notepad_visible && g_notepad_minimized;
            if (g_notepad_visible) {
                g_notepad_minimized = 1;
            }
            g_show_desktop_active = 1;
        }
        g_start_menu_open = 0;
        g_programs_menu_open = 0;
        g_tray_open = 0;
        g_network_popup_open = 0;
        g_volume_popup_open = 0;
        desktop_redraw();
        return;
    }
    if (inside(x, y, desktop_expand_x(), desktop_start_y(),
               DESKTOP_EXPAND_W, DESKTOP_START_H)) {
        g_tray_open = !g_tray_open;
        g_start_menu_open = 0;
        g_programs_menu_open = 0;
        g_network_popup_open = 0;
        g_volume_popup_open = 0;
        desktop_redraw();
        return;
    }
    if (g_tray_open) {
        if (inside(x, y, tray_popup_x(), tray_popup_y(),
                   TRAY_POPUP_W, tray_popup_height())) {
            return;
        }
        g_tray_open = 0;
        desktop_redraw();
    }
    if (g_start_menu_open || g_programs_menu_open) {
        g_start_menu_open = 0;
        g_programs_menu_open = 0;
        desktop_redraw();
    }
}

static int login_action_at(int x, int y)
{
    int i;

    for (i = 0; i < 3; i++) {
        int action_x = g_actions_x + i * (LOGIN_ACTION_WIDTH + LOGIN_ACTION_GAP);
        if (inside(x, y, action_x, g_actions_y,
                   LOGIN_ACTION_WIDTH, LOGIN_ACTION_HEIGHT)) {
            return i;
        }
    }
    return -1;
}

static void keyboard_window_bounds(int *x, int *y, int *w, int *h)
{
    if (g_keyboard_window_maximized) {
        *x = 8;
        *y = 8;
        *w = g_width - 16;
        *h = g_height - 16;
        return;
    }

    *x = g_keyboard_window_x;
    *y = g_keyboard_window_y;
    *w = g_keyboard_window_w;
    *h = g_keyboard_window_h;
}

static void virtual_key_draw(int x, int y, int w, int h,
                             int type, char value, const char *label)
{
    int active = (type == VK_KEY_SHIFT && g_keyboard_shift) ||
                 (type == VK_KEY_CAPS_LOCK && g_keyboard_caps_lock) ||
                 (type == VK_KEY_NUM_LOCK && g_keyboard_num_lock) ||
                 (type == VK_KEY_SCROLL_LOCK && g_keyboard_scroll_lock);
    uint32_t fill = active ? COLOR_BRAND : RGB(246, 247, 250);
    uint32_t ink = RGB(24, 28, 38);

    if (g_virtual_key_count >= VK_MAX_KEYS) {
        return;
    }

    g_virtual_keys[g_virtual_key_count].x = x + g_keyboard_render_origin_x;
    g_virtual_keys[g_virtual_key_count].y = y + g_keyboard_render_origin_y;
    g_virtual_keys[g_virtual_key_count].w = w;
    g_virtual_keys[g_virtual_key_count].h = h;
    g_virtual_keys[g_virtual_key_count].type = type;
    g_virtual_keys[g_virtual_key_count].value = value;
    g_virtual_key_count++;

    fill_round_rect(x, y, w, h, 8, fill);
    draw_round_rect(x, y, w, h, 8, RGB(112, 118, 130));
    draw_string_center_fit(label, x + w / 2, y + (h - 24) / 2,
                           ink, 28, w - 8, h - 6);
}

static size_t keyboard_window_underlay_index(int row, int col)
{
    int buffer_x = (col + g_keyboard_underlay_x) % g_keyboard_window_w;
    int buffer_y = (row + g_keyboard_underlay_y) % g_keyboard_window_h;
    return (size_t)buffer_y * VK_WINDOW_BUFFER_WIDTH + (size_t)buffer_x;
}

static void keyboard_window_save_underlay(void)
{
    int x, y, w, h, row, col;

    if (g_keyboard_window_maximized || g_keyboard_underlay_valid) {
        return;
    }

    keyboard_window_bounds(&x, &y, &w, &h);
    if (w < 1 || h < 1 ||
        w > VK_WINDOW_BUFFER_WIDTH || h > VK_WINDOW_BUFFER_HEIGHT) {
        return;
    }
    g_keyboard_underlay_x = 0;
    g_keyboard_underlay_y = 0;
    for (row = 0; row < h; row++) {
        int screen_y = y + row;
        if (screen_y < 0 || screen_y >= g_height) {
            continue;
        }
        for (col = 0; col < w; col++) {
            int screen_x = x + col;
            if (screen_x >= 0 && screen_x < g_width) {
                g_keyboard_underlay[keyboard_window_underlay_index(row, col)] =
                    g_fb[(size_t)screen_y * (size_t)g_pitch + (size_t)screen_x];
            }
        }
    }
    g_keyboard_underlay_valid = 1;
}

static void keyboard_window_restore_underlay(void)
{
    int x, y, w, h, row, col;

    if (!g_keyboard_underlay_valid) {
        return;
    }
    keyboard_window_bounds(&x, &y, &w, &h);
    for (row = 0; row < h; row++) {
        int screen_y = y + row;
        if (screen_y < 0 || screen_y >= g_height) {
            continue;
        }
        for (col = 0; col < w; col++) {
            int screen_x = x + col;
            if (screen_x >= 0 && screen_x < g_width) {
                g_fb[(size_t)screen_y * (size_t)g_pitch + (size_t)screen_x] =
                    g_keyboard_underlay[keyboard_window_underlay_index(row, col)];
            }
        }
    }
    g_keyboard_underlay_valid = 0;
}

static void keyboard_window_sync_underlay(int x, int y, int w, int h)
{
    int win_x, win_y, win_w, win_h;
    int x0, y0, x1, y1, px, py;

    if (!g_keyboard_underlay_valid || g_keyboard_window_maximized) {
        return;
    }
    keyboard_window_bounds(&win_x, &win_y, &win_w, &win_h);
    x0 = x > win_x ? x : win_x;
    y0 = y > win_y ? y : win_y;
    x1 = x + w < win_x + win_w ? x + w : win_x + win_w;
    y1 = y + h < win_y + win_h ? y + h : win_y + win_h;

    for (py = y0; py < y1; py++) {
        if (py < 0 || py >= g_height) {
            continue;
        }
        for (px = x0; px < x1; px++) {
            if (px >= 0 && px < g_width) {
                int col = px - win_x;
                int row = py - win_y;
                g_keyboard_underlay[keyboard_window_underlay_index(row, col)] =
                    g_fb[(size_t)py * (size_t)g_pitch + (size_t)px];
            }
        }
    }
}

static void keyboard_window_render(void)
{
    static const char digits[] = "1234567890";
    static const char row_qwerty[] = "qwertyuiop";
    static const char row_home[] = "asdfghjkl";
    static const char row_bottom[] = "zxcvbnm";
    int x, y, w, h;
    int content_w, key_w, key_h, gap = 8;
    int main_x, main_w, pad_x, pad_y, pad_step;
    int row_y, i, total_w, start_x;
    int ctrl_w = 46, ctrl_h = 34, ctrl_gap = 8;
    int ctrl_y;
    int ctrl_x;
    int offscreen;
    int saved_width = 0, saved_height = 0, saved_pitch = 0;
    uint32_t *saved_fb = 0;
    int row, col, shape_x, shape_w;
    uint32_t black = RGB(8, 8, 8);
    uint32_t white = RGB(255, 255, 255);

    if (!g_keyboard_window_visible || g_keyboard_window_minimized) {
        g_virtual_key_count = 0;
        return;
    }

    keyboard_window_bounds(&x, &y, &w, &h);
    if (w < 1 || h < 1) {
        return;
    }

    keyboard_window_save_underlay();

    offscreen = !g_keyboard_window_maximized &&
                w <= VK_WINDOW_BUFFER_WIDTH &&
                h <= VK_WINDOW_BUFFER_HEIGHT;
    if (offscreen) {
        saved_fb = g_fb;
        saved_width = g_width;
        saved_height = g_height;
        saved_pitch = g_pitch;
        g_keyboard_render_origin_x = x;
        g_keyboard_render_origin_y = y;
        g_fb = g_keyboard_window_pixels;
        g_width = w;
        g_height = h;
        g_pitch = w;
        x = 0;
        y = 0;
    } else {
        g_keyboard_render_origin_x = 0;
        g_keyboard_render_origin_y = 0;
    }

    fill_round_rect(x, y, w, h, 34, black);
    if (w > 12 && h > 12) {
        fill_round_rect(x + 6, y + 6, w - 12, h - 12, 28, white);
    }

    draw_string("屏幕键盘", x + 28, y + 15, black, 26);

    ctrl_y = y + 16;
    ctrl_x = x + w - 16 - 3 * ctrl_w - 2 * ctrl_gap;

    fill_round_rect(ctrl_x, ctrl_y, ctrl_w, ctrl_h, ctrl_h / 2, black);
    draw_hline(ctrl_x + 14, ctrl_y + ctrl_h / 2, 18, white);

    fill_round_rect(ctrl_x + ctrl_w + ctrl_gap, ctrl_y, ctrl_w, ctrl_h,
                    ctrl_h / 2, black);
    draw_round_rect_thick(ctrl_x + ctrl_w + ctrl_gap + 15, ctrl_y + 9,
                          16, 16, 1, 2, white);

    fill_round_rect(ctrl_x + 2 * (ctrl_w + ctrl_gap), ctrl_y,
                    ctrl_w, ctrl_h, ctrl_h / 2, RGB(232, 24, 34));
    draw_action_line(ctrl_x + 2 * (ctrl_w + ctrl_gap) + 15,
                     ctrl_y + 10,
                     ctrl_x + 2 * (ctrl_w + ctrl_gap) + 31,
                     ctrl_y + 24, white);
    draw_action_line(ctrl_x + 2 * (ctrl_w + ctrl_gap) + 31,
                     ctrl_y + 10,
                     ctrl_x + 2 * (ctrl_w + ctrl_gap) + 15,
                     ctrl_y + 24, white);

    content_w = w - 56;
    key_w = (content_w - 13 * gap) / 14;
    if (key_w < 18) {
        key_w = 18;
    }
    main_x = x + 28;
    main_w = 10 * key_w + 9 * gap;
    pad_x = main_x + main_w + gap;
    key_h = (h - 130 - 4 * gap) / 5;
    if (key_h > 58) {
        key_h = 58;
    }
    if (key_h < 28) {
        key_h = 28;
    }
    row_y = y + 88;
    pad_y = row_y;
    pad_step = key_h + gap;
    g_virtual_key_count = 0;

    total_w = 10 * key_w + 9 * gap;
    start_x = main_x + (main_w - total_w) / 2;
    for (i = 0; i < 10; i++) {
        char label[2];
        label[0] = digits[i];
        label[1] = 0;
        virtual_key_draw(start_x + i * (key_w + gap), row_y,
                         key_w, key_h, VK_KEY_CHARACTER, digits[i], label);
    }

    row_y += key_h + gap;
    for (i = 0; i < 10; i++) {
        char label[2];
        label[0] = (g_keyboard_shift ^ g_keyboard_caps_lock)
                 ? (char)(row_qwerty[i] - 'a' + 'A')
                 : row_qwerty[i];
        label[1] = 0;
        virtual_key_draw(start_x + i * (key_w + gap), row_y,
                         key_w, key_h, VK_KEY_CHARACTER, row_qwerty[i], label);
    }

    row_y += key_h + gap;
    total_w = 9 * key_w + 8 * gap;
    start_x = main_x + (main_w - total_w) / 2;
    for (i = 0; i < 9; i++) {
        char label[2];
        label[0] = (g_keyboard_shift ^ g_keyboard_caps_lock)
                 ? (char)(row_home[i] - 'a' + 'A')
                 : row_home[i];
        label[1] = 0;
        virtual_key_draw(start_x + i * (key_w + gap), row_y,
                         key_w, key_h, VK_KEY_CHARACTER, row_home[i], label);
    }

    row_y += key_h + gap;
    total_w = 7 * key_w + 6 * gap + gap + 2 * key_w;
    start_x = main_x + (main_w - total_w) / 2;
    for (i = 0; i < 7; i++) {
        char label[2];
        label[0] = (g_keyboard_shift ^ g_keyboard_caps_lock)
                 ? (char)(row_bottom[i] - 'a' + 'A')
                 : row_bottom[i];
        label[1] = 0;
        virtual_key_draw(start_x + i * (key_w + gap), row_y,
                         key_w, key_h, VK_KEY_CHARACTER, row_bottom[i], label);
    }
    virtual_key_draw(start_x + 7 * (key_w + gap), row_y,
                     2 * key_w, key_h, VK_KEY_BACKSPACE, 0, "Bksp");

    row_y += key_h + gap;
    total_w = 10 * key_w + 5 * gap;
    start_x = main_x + (main_w - total_w) / 2;
    virtual_key_draw(start_x, row_y, key_w, key_h,
                     VK_KEY_NUM_LOCK, 0, "Num");
    virtual_key_draw(start_x + key_w + gap, row_y, key_w, key_h,
                     VK_KEY_CAPS_LOCK, 0, "Caps");
    virtual_key_draw(start_x + 2 * (key_w + gap), row_y, key_w, key_h,
                     VK_KEY_SCROLL_LOCK, 0, "Scroll");
    virtual_key_draw(start_x + 3 * (key_w + gap), row_y,
                     2 * key_w, key_h,
                     VK_KEY_SHIFT, 0, "Shift");
    virtual_key_draw(start_x + 5 * key_w + 4 * gap, row_y,
                     3 * key_w, key_h,
                     VK_KEY_CHARACTER, ' ', "Space");
    virtual_key_draw(start_x + 8 * key_w + 5 * gap, row_y,
                     2 * key_w, key_h,
                     VK_KEY_ENTER, 0, "Enter");

    virtual_key_draw(pad_x, pad_y, key_w, key_h,
                     VK_KEY_CHARACTER, '/', "/");
    virtual_key_draw(pad_x + key_w + gap, pad_y, key_w, key_h,
                     VK_KEY_CHARACTER, '*', "*");
    virtual_key_draw(pad_x + 2 * (key_w + gap), pad_y, key_w, key_h,
                     VK_KEY_CHARACTER, '-', "-");

    virtual_key_draw(pad_x, pad_y + pad_step, key_w, key_h,
                     VK_KEY_CHARACTER, '7', "7");
    virtual_key_draw(pad_x + key_w + gap, pad_y + pad_step, key_w, key_h,
                     VK_KEY_CHARACTER, '8', "8");
    virtual_key_draw(pad_x + 2 * (key_w + gap), pad_y + pad_step,
                     key_w, key_h, VK_KEY_CHARACTER, '9', "9");
    virtual_key_draw(pad_x + 3 * (key_w + gap), pad_y + pad_step,
                     key_w, 2 * key_h + gap, VK_KEY_CHARACTER, '+', "+");

    virtual_key_draw(pad_x, pad_y + 2 * pad_step, key_w, key_h,
                     VK_KEY_CHARACTER, '4', "4");
    virtual_key_draw(pad_x + key_w + gap, pad_y + 2 * pad_step,
                     key_w, key_h, VK_KEY_CHARACTER, '5', "5");
    virtual_key_draw(pad_x + 2 * (key_w + gap), pad_y + 2 * pad_step,
                     key_w, key_h, VK_KEY_CHARACTER, '6', "6");

    virtual_key_draw(pad_x, pad_y + 3 * pad_step, key_w, key_h,
                     VK_KEY_CHARACTER, '1', "1");
    virtual_key_draw(pad_x + key_w + gap, pad_y + 3 * pad_step,
                     key_w, key_h, VK_KEY_CHARACTER, '2', "2");
    virtual_key_draw(pad_x + 2 * (key_w + gap), pad_y + 3 * pad_step,
                     key_w, key_h, VK_KEY_CHARACTER, '3', "3");

    virtual_key_draw(pad_x, pad_y + 4 * pad_step,
                     2 * key_w + gap, key_h,
                     VK_KEY_CHARACTER, '0', "0");
    virtual_key_draw(pad_x + 2 * (key_w + gap), pad_y + 4 * pad_step,
                     key_w, key_h, VK_KEY_CHARACTER, '.', ".");
    virtual_key_draw(pad_x + 3 * (key_w + gap), pad_y + 4 * pad_step,
                     key_w, key_h, VK_KEY_ENTER, 0, "Ent");

    if (offscreen) {
        g_fb = saved_fb;
        g_width = saved_width;
        g_height = saved_height;
        g_pitch = saved_pitch;
        for (row = 0; row < h; row++) {
            if (!round_span(row, w, h, 34, &shape_x, &shape_w)) {
                continue;
            }
            uint32_t *dst = g_fb + (size_t)(g_keyboard_window_y + row) *
                                    (size_t)g_pitch + (size_t)g_keyboard_window_x +
                                    (size_t)shape_x;
            const uint32_t *src = g_keyboard_window_pixels +
                                  (size_t)row * (size_t)w + (size_t)shape_x;
            for (col = 0; col < shape_w; col++) {
                dst[col] = src[col];
            }
        }
    }
}

static void keyboard_window_refresh_if_visible(void)
{
    if (g_keyboard_window_visible && !g_keyboard_window_minimized) {
        cursor_suspend();
        keyboard_window_render();
        cursor_resume();
    }
}

static int keyboard_window_control_at(int x, int y)
{
    int win_x, win_y, win_w, win_h;
    int ctrl_x, ctrl_y;
    int ctrl_w = 46, ctrl_h = 34, gap = 8;
    int i;

    if (!g_keyboard_window_visible || g_keyboard_window_minimized) {
        return -1;
    }

    keyboard_window_bounds(&win_x, &win_y, &win_w, &win_h);
    ctrl_y = win_y + 16;
    ctrl_x = win_x + win_w - 16 - 3 * ctrl_w - 2 * gap;
    for (i = 0; i < 3; i++) {
        if (inside(x, y, ctrl_x + i * (ctrl_w + gap), ctrl_y,
                   ctrl_w, ctrl_h)) {
            return i;
        }
    }
    return -1;
}

static int keyboard_window_key_at(int x, int y)
{
    int i;

    if (!g_keyboard_window_visible || g_keyboard_window_minimized) {
        return -1;
    }

    for (i = 0; i < g_virtual_key_count; i++) {
        virtual_key *key = &g_virtual_keys[i];
        if (inside(x, y, key->x, key->y, key->w, key->h)) {
            return i;
        }
    }
    return -1;
}

static void keyboard_window_drag_by(int dx, int dy)
{
    int old_x, old_y, new_x, new_y, w, h;
    int move_x, move_y, min_move_x, max_move_x, min_move_y, max_move_y;
    int old_overlap_x0, old_overlap_x1, old_overlap_y0, old_overlap_y1;
    int new_overlap_x0, new_overlap_x1, new_overlap_y0, new_overlap_y1;
    int overlap_w, overlap_h;
    int row, col, shape_x, shape_w;
    int new_cur_x, new_cur_y;
    int i;

    if (!g_keyboard_window_dragging || g_keyboard_window_maximized) {
        return;
    }

    old_x = g_keyboard_window_x;
    old_y = g_keyboard_window_y;
    w = g_keyboard_window_w;
    h = g_keyboard_window_h;

    min_move_x = -old_x;
    max_move_x = g_width - w - old_x;
    min_move_y = -old_y;
    max_move_y = g_height - h - old_y;

    if (-g_cur_x > min_move_x) min_move_x = -g_cur_x;
    if (g_width - 1 - g_cur_x < max_move_x) {
        max_move_x = g_width - 1 - g_cur_x;
    }
    if (-g_cur_y > min_move_y) min_move_y = -g_cur_y;
    if (g_height - 1 - g_cur_y < max_move_y) {
        max_move_y = g_height - 1 - g_cur_y;
    }

    move_x = dx;
    move_y = dy;
    if (move_x < min_move_x) move_x = min_move_x;
    if (move_x > max_move_x) move_x = max_move_x;
    if (move_y < min_move_y) move_y = min_move_y;
    if (move_y > max_move_y) move_y = max_move_y;

    new_x = old_x + move_x;
    new_y = old_y + move_y;

    cursor_suspend();
    new_cur_x = g_cur_x + move_x;
    new_cur_y = g_cur_y + move_y;
    g_cur_x = new_cur_x;
    g_cur_y = new_cur_y;

    if (move_x == 0 && move_y == 0) {
        g_cursor_id = cursor_pick_id(g_cur_x, g_cur_y);
        cursor_resume();
        return;
    }

    old_overlap_x0 = move_x > 0 ? move_x : 0;
    old_overlap_x1 = move_x < 0 ? w + move_x : w;
    old_overlap_y0 = move_y > 0 ? move_y : 0;
    old_overlap_y1 = move_y < 0 ? h + move_y : h;
    new_overlap_x0 = move_x < 0 ? -move_x : 0;
    new_overlap_x1 = move_x > 0 ? w - move_x : w;
    new_overlap_y0 = move_y < 0 ? -move_y : 0;
    new_overlap_y1 = move_y > 0 ? h - move_y : h;
    if (old_overlap_x1 < old_overlap_x0) old_overlap_x1 = old_overlap_x0;
    if (old_overlap_y1 < old_overlap_y0) old_overlap_y1 = old_overlap_y0;
    if (new_overlap_x1 < new_overlap_x0) new_overlap_x1 = new_overlap_x0;
    if (new_overlap_y1 < new_overlap_y0) new_overlap_y1 = new_overlap_y0;
    overlap_w = old_overlap_x1 - old_overlap_x0;
    overlap_h = old_overlap_y1 - old_overlap_y0;

    /* Move existing window pixels across the overlap, in memmove order. */
    if (overlap_w > 0 && overlap_h > 0) {
        int src_x = old_x + (move_x < 0 ? -move_x : 0);
        int dst_x = new_x + (move_x < 0 ? -move_x : 0);
        int src_y = old_y + (move_y < 0 ? -move_y : 0);
        int dst_y = new_y + (move_y < 0 ? -move_y : 0);
        int row_start = move_y > 0 ? overlap_h - 1 : 0;
        int row_end = move_y > 0 ? -1 : overlap_h;
        int row_step = move_y > 0 ? -1 : 1;

        for (row = row_start; row != row_end; row += row_step) {
            int local_y = new_overlap_y0 + row;
            int copy_x0, copy_x1, copy_offset;
            uint32_t *dst;
            const uint32_t *src;
            size_t count;

            if (!round_span(local_y, w, h, 34, &shape_x, &shape_w)) {
                continue;
            }
            copy_x0 = shape_x > new_overlap_x0 ? shape_x : new_overlap_x0;
            copy_x1 = shape_x + shape_w < new_overlap_x1
                    ? shape_x + shape_w : new_overlap_x1;
            if (copy_x0 >= copy_x1) {
                continue;
            }
            copy_offset = copy_x0 - new_overlap_x0;
            dst = g_fb + (size_t)(dst_y + row) * (size_t)g_pitch +
                  (size_t)(dst_x + copy_offset);
            src = g_fb + (size_t)(src_y + row) * (size_t)g_pitch +
                  (size_t)(src_x + copy_offset);
            count = (size_t)(copy_x1 - copy_x0);

            if (move_x > 0) {
                dst += count - 1;
                src += count - 1;
                __asm__ __volatile__("std\n\trep movsl\n\tcld"
                                     : "+D"(dst), "+S"(src), "+c"(count)
                                     :
                                     : "memory");
            } else {
                __asm__ __volatile__("cld\n\trep movsl"
                                     : "+D"(dst), "+S"(src), "+c"(count)
                                     :
                                     : "memory");
            }
        }
    }

    /* Restore the old exposed strip after its pixels have been moved. */
    for (row = 0; row < h; row++) {
        uint32_t *dst = g_fb + (size_t)(old_y + row) * (size_t)g_pitch +
                        (size_t)old_x;
        if (row < old_overlap_y0 || row >= old_overlap_y1) {
            for (col = 0; col < w; col++) {
                dst[col] = g_keyboard_underlay[
                    keyboard_window_underlay_index(row, col)];
            }
        } else {
            for (col = 0; col < old_overlap_x0; col++) {
                dst[col] = g_keyboard_underlay[
                    keyboard_window_underlay_index(row, col)];
            }
            for (col = old_overlap_x1; col < w; col++) {
                dst[col] = g_keyboard_underlay[
                    keyboard_window_underlay_index(row, col)];
            }
        }
    }

    g_keyboard_underlay_x =
        (g_keyboard_underlay_x + move_x + w) % w;
    g_keyboard_underlay_y =
        (g_keyboard_underlay_y + move_y + h) % h;

    /* Capture background exposed at the new origin before drawing over it. */
    for (row = 0; row < h; row++) {
        const uint32_t *src = g_fb + (size_t)(new_y + row) * (size_t)g_pitch +
                              (size_t)new_x;
        if (row < new_overlap_y0 || row >= new_overlap_y1) {
            for (col = 0; col < w; col++) {
                g_keyboard_underlay[
                    keyboard_window_underlay_index(row, col)] = src[col];
            }
        } else {
            for (col = 0; col < new_overlap_x0; col++) {
                g_keyboard_underlay[
                    keyboard_window_underlay_index(row, col)] = src[col];
            }
            for (col = new_overlap_x1; col < w; col++) {
                g_keyboard_underlay[
                    keyboard_window_underlay_index(row, col)] = src[col];
            }
        }
    }

    for (row = new_overlap_y0; row < new_overlap_y1; row++) {
        uint32_t *dst = g_fb + (size_t)(new_y + row) * (size_t)g_pitch +
                        (size_t)new_x;
        int left_end, right_start;

        if (!round_span(row, w, h, 34, &shape_x, &shape_w)) {
            shape_x = new_overlap_x0;
            shape_w = 0;
        }
        left_end = shape_x < new_overlap_x1 ? shape_x : new_overlap_x1;
        right_start = shape_x + shape_w > new_overlap_x0
                    ? shape_x + shape_w : new_overlap_x0;
        for (col = new_overlap_x0; col < left_end; col++) {
            dst[col] = g_keyboard_underlay[
                keyboard_window_underlay_index(row, col)];
        }
        for (col = right_start; col < new_overlap_x1; col++) {
            dst[col] = g_keyboard_underlay[
                keyboard_window_underlay_index(row, col)];
        }
    }

    /* Paint only the newly exposed part of the window from its cached image. */
    for (row = 0; row < h; row++) {
        uint32_t *dst = g_fb + (size_t)(new_y + row) * (size_t)g_pitch +
                        (size_t)new_x;
        const uint32_t *src = g_keyboard_window_pixels +
                              (size_t)row * (size_t)w;
        if (!round_span(row, w, h, 34, &shape_x, &shape_w)) {
            continue;
        }
        if (row < new_overlap_y0 || row >= new_overlap_y1) {
            for (col = shape_x; col < shape_x + shape_w; col++) {
                dst[col] = src[col];
            }
        } else {
            int left_end = shape_x + shape_w < new_overlap_x0
                         ? shape_x + shape_w : new_overlap_x0;
            int right_start = shape_x > new_overlap_x1
                            ? shape_x : new_overlap_x1;
            for (col = shape_x; col < left_end; col++) {
                dst[col] = src[col];
            }
            for (col = right_start; col < shape_x + shape_w; col++) {
                dst[col] = src[col];
            }
        }
    }

    g_keyboard_window_x = new_x;
    g_keyboard_window_y = new_y;
    g_keyboard_render_origin_x = new_x;
    g_keyboard_render_origin_y = new_y;
    for (i = 0; i < g_virtual_key_count; i++) {
        g_virtual_keys[i].x += move_x;
        g_virtual_keys[i].y += move_y;
    }
    g_cursor_id = cursor_pick_id(g_cur_x, g_cur_y);
    cursor_resume();
}

static int keyboard_window_title_hit(int x, int y)
{
    int win_x, win_y, win_w, win_h;

    if (!g_keyboard_window_visible || g_keyboard_window_minimized ||
        g_keyboard_window_maximized) {
        return 0;
    }
    keyboard_window_bounds(&win_x, &win_y, &win_w, &win_h);
    return inside(x, y, win_x, win_y, win_w, 66);
}

static int keyboard_window_covers_rect(int x, int y, int w, int h)
{
    int win_x, win_y, win_w, win_h;
    int x0, y0, x1, y1;

    if (!g_keyboard_window_visible || g_keyboard_window_minimized) {
        return 0;
    }

    keyboard_window_bounds(&win_x, &win_y, &win_w, &win_h);
    x0 = x > win_x ? x : win_x;
    y0 = y > win_y ? y : win_y;
    x1 = x + w < win_x + win_w ? x + w : win_x + win_w;
    y1 = y + h < win_y + win_h ? y + h : win_y + win_h;
    return x0 < x1 && y0 < y1;
}

static void keyboard_window_open(void)
{
    int default_w = g_width / 2;
    int default_h = g_height / 2;

    if (g_keyboard_window_visible) {
        g_keyboard_window_minimized = 0;
        g_keyboard_window_visible = 1;
        if (g_desktop_active) {
            if (!g_notepad_focus) {
                g_browser_address_focus = 1;
            }
            desktop_redraw();
        } else {
            password_box_render();
            system_beep();
        }
        return;
    }

    if (default_w < 720) default_w = 720;
    if (default_w > 960) default_w = 960;
    if (default_h < 420) default_h = 420;
    if (default_h > 560) default_h = 560;
    if (default_w > g_width) default_w = g_width;
    if (default_h > g_height) default_h = g_height;

    g_keyboard_window_visible = 1;
    g_keyboard_window_minimized = 0;
    g_keyboard_window_maximized = 0;
    g_keyboard_window_dragging = 0;
    g_keyboard_window_w = default_w;
    g_keyboard_window_h = default_h;
    g_keyboard_window_x = (g_width - default_w) / 2;
    g_keyboard_window_y = g_desktop_active
        ? g_height - default_h - DESKTOP_BAR_HEIGHT - 8
        : (g_height - default_h) / 2;
    if (g_keyboard_window_y < 0) {
        g_keyboard_window_y = 0;
    }
    g_keyboard_underlay_valid = 0;

    if (g_desktop_active) {
        if (!g_notepad_focus) {
            g_browser_address_focus = 1;
        }
    } else {
        g_pwd_focus = 1;
    }
    g_caret_on = 1;
    g_blink_acc = 0;
    if (g_desktop_active) {
        desktop_redraw();
    } else {
        password_box_render();
        system_beep();
    }
}

static void keyboard_window_toggle(void)
{
    if (g_keyboard_window_visible && !g_keyboard_window_minimized) {
        keyboard_window_close();
    } else {
        keyboard_window_open();
    }
}

static void keyboard_window_close(void)
{
    if (!g_keyboard_window_visible) {
        return;
    }
    cursor_suspend();
    if (!g_keyboard_window_maximized) {
        keyboard_window_restore_underlay();
    }
    g_keyboard_window_visible = 0;
    g_keyboard_window_minimized = 0;
    g_keyboard_window_maximized = 0;
    g_keyboard_window_dragging = 0;
    g_virtual_key_count = 0;
    g_keyboard_underlay_valid = 0;
    if (g_desktop_active) {
        desktop_redraw();
    } else {
        password_box_render();
    }
    cursor_resume();
}

static void keyboard_window_minimize(void)
{
    if (!g_keyboard_window_visible) {
        return;
    }
    cursor_suspend();
    if (!g_keyboard_window_maximized) {
        keyboard_window_restore_underlay();
    }
    g_keyboard_window_minimized = 1;
    g_keyboard_window_dragging = 0;
    g_virtual_key_count = 0;
    g_keyboard_underlay_valid = 0;
    if (g_desktop_active) {
        desktop_redraw();
    } else {
        password_box_render();
    }
    cursor_resume();
}

static void keyboard_window_toggle_maximize(void)
{
    if (!g_keyboard_window_visible) {
        return;
    }
    cursor_suspend();
    if (g_keyboard_window_maximized) {
        g_keyboard_window_visible = 0;
        g_keyboard_underlay_valid = 0;
        if (g_desktop_active) {
            desktop_redraw();
        } else {
            draw_login_screen();
        }
        g_keyboard_window_visible = 1;
        g_keyboard_window_maximized = 0;
        keyboard_window_save_underlay();
    } else {
        keyboard_window_restore_underlay();
        g_keyboard_window_maximized = 1;
        g_keyboard_underlay_valid = 0;
    }
    keyboard_window_render();
    cursor_resume();
}

static void keyboard_window_virtual_key_press(int index)
{
    virtual_key *key;

    if (index < 0 || index >= g_virtual_key_count) {
        return;
    }
    key = &g_virtual_keys[index];
    if (g_desktop_active) {
        if (!g_notepad_focus) {
            g_browser_address_focus = 1;
        }
    } else {
        g_pwd_focus = 1;
    }
    g_caret_on = 1;
    g_blink_acc = 0;

    if (key->type == VK_KEY_BACKSPACE) {
        if (g_desktop_active) {
            if (g_notepad_focus) {
                notepad_backspace();
            } else {
                browser_address_backspace();
            }
        } else {
            input_backspace();
        }
        return;
    }
    if (key->type == VK_KEY_ENTER) {
        if (g_desktop_active) {
            if (g_notepad_focus) {
                notepad_insert_character('\n');
            } else {
                browser_address_commit();
            }
        } else {
            login_submit();
        }
        return;
    }
    if (key->type == VK_KEY_SHIFT) {
        g_keyboard_shift = !g_keyboard_shift;
        keyboard_window_refresh_if_visible();
        return;
    }
    if (key->type == VK_KEY_CAPS_LOCK) {
        g_keyboard_caps_lock = !g_keyboard_caps_lock;
        keyboard_led_update();
        keyboard_window_refresh_if_visible();
        return;
    }
    if (key->type == VK_KEY_NUM_LOCK) {
        g_keyboard_num_lock = !g_keyboard_num_lock;
        keyboard_led_update();
        keyboard_window_refresh_if_visible();
        return;
    }
    if (key->type == VK_KEY_SCROLL_LOCK) {
        g_keyboard_scroll_lock = !g_keyboard_scroll_lock;
        keyboard_led_update();
        keyboard_window_refresh_if_visible();
        return;
    }
    if (key->type == VK_KEY_CHARACTER) {
        char c = key->value;
        if (c >= 'a' && c <= 'z' &&
            (g_keyboard_shift ^ g_keyboard_caps_lock)) {
            c = (char)(c - 'a' + 'A');
        }
        if (g_desktop_active) {
            if (g_notepad_focus) {
                notepad_insert_character(c);
            } else {
                browser_address_input(c);
            }
        } else {
            input_char(c);
        }
    }
}

/* 10.9.9 根据光标热点所在区域选择光标形状 */
static int cursor_pick_id(int x, int y)
{
    if (g_desktop_active) {
        if (browser_address_hit(x, y)) {
            return CURSOR_IBEAM;
        }
        return desktop_control_at(x, y) ? CURSOR_HAND : CURSOR_ARROW;
    }

    if (keyboard_window_control_at(x, y) >= 0 ||
        keyboard_window_key_at(x, y) >= 0) {
        return CURSOR_HAND;
    }
    if (g_keyboard_window_visible && !g_keyboard_window_minimized) {
        int win_x, win_y, win_w, win_h;
        keyboard_window_bounds(&win_x, &win_y, &win_w, &win_h);
        if (inside(x, y, win_x, win_y, win_w, win_h)) {
            return CURSOR_ARROW;
        }
    }
    if (inside(x, y, g_pwd_x, g_pwd_y, g_pwd_w, g_pwd_h)) {
        return CURSOR_IBEAM;
    }
    if (inside(x, y, g_btn_x, g_btn_y, g_btn_w, g_btn_h) ||
        login_action_at(x, y) >= 0) {
        return CURSOR_HAND;
    }
    return CURSOR_ARROW;
}

/* 10.9.10 还原光标覆盖处的背景 */
static void cursor_restore(void)
{
    const cursor_desc *cd  = cursor_current();
    int                bx  = g_cur_x - cd->hot_x;
    int                by  = g_cur_y - cd->hot_y;
    int                row;
    int                row_lo, row_hi, col_lo, col_hi;

    row_lo = (by < 0) ? -by : 0;
    row_hi = (by + CURSOR_SIZE > g_height) ? (g_height - by) : CURSOR_SIZE;
    col_lo = (bx < 0) ? -bx : 0;
    col_hi = (bx + CURSOR_SIZE > g_width) ? (g_width - bx) : CURSOR_SIZE;

    for (row = row_lo; row < row_hi; row++) {
        const uint32_t *snap = g_cur_under + row * CURSOR_SIZE + col_lo;
        uint32_t       *dst  = g_fb + (size_t)(by + row) * g_pitch + (bx + col_lo);
        int             len  = col_hi - col_lo;

        while (len-- > 0) {
            *dst++ = *snap++;
        }
    }
}

/* 10.9.9 保存光标覆盖处的背景
 *        越界像素记为 0，还原时只写屏幕内裁剪矩形，因此不会把屏幕外数据写进帧缓冲。
 *        屏幕内区域按行批量拷贝，省去逐像素分支。 */
static void cursor_capture(void)
{
    const cursor_desc *cd  = cursor_current();
    int                bx  = g_cur_x - cd->hot_x;
    int                by  = g_cur_y - cd->hot_y;
    int                row;
    int                row_lo, row_hi, col_lo, col_hi;

    row_lo = (by < 0) ? -by : 0;
    row_hi = (by + CURSOR_SIZE > g_height) ? (g_height - by) : CURSOR_SIZE;
    col_lo = (bx < 0) ? -bx : 0;
    col_hi = (bx + CURSOR_SIZE > g_width) ? (g_width - bx) : CURSOR_SIZE;

    for (row = 0; row < CURSOR_SIZE; row++) {
        uint32_t *snap = g_cur_under + row * CURSOR_SIZE;
        int       col;

        if (row < row_lo || row >= row_hi) {
            for (col = 0; col < CURSOR_SIZE; col++) {
                snap[col] = 0;
            }
            continue;
        }
        for (col = 0; col < col_lo; col++) {
            snap[col] = 0;
        }
        {
            const uint32_t *src = g_fb + (size_t)(by + row) * g_pitch + (bx + col_lo);
            int             len = col_hi - col_lo;
            int             c;

            for (c = 0; c < len; c++) {
                snap[col_lo + c] = src[c];
            }
        }
        for (col = col_hi; col < CURSOR_SIZE; col++) {
            snap[col] = 0;
        }
    }
}

/* 10.9.11 在指定热点位置首次放置光标（屏幕刚重绘完时调用） */
static void cursor_place(int x, int y)
{
    g_cur_x = x;
    g_cur_y = y;
    g_cursor_id = cursor_pick_id(x, y);

    cursor_capture();
    cursor_draw_at_hotspot(g_cur_x, g_cur_y);

    g_cursor_active = 1;
}

/* 10.9.12 局部重绘前后的光标保护
 *         输入框内容变化时会重绘一小块区域，如果鼠标正好压在这块区域上，
 *         直接重绘会把光标像素盖掉，等光标移走时又还原出错误背景，留下残影。
 *         所以统一用 suspend/resume 包住：先把光标擦回背景，重绘，再快照并画回。
 *
 *         g_cursor_active 为 0 表示光标还没放置（登录界面首次绘制时就是这种情况），
 *         此时快照区全是 0，若还原会把屏幕涂黑，因此必须跳过。
 */
static void cursor_suspend(void)
{
    if (g_cursor_suspend_depth == 0 && g_cursor_active) {
        cursor_restore();
    }
    g_cursor_suspend_depth++;
}

static void cursor_resume(void)
{
    if (g_cursor_suspend_depth > 0) {
        g_cursor_suspend_depth--;
    }
    if (g_cursor_suspend_depth == 0 && g_cursor_active) {
        cursor_capture();
        cursor_draw_at_hotspot(g_cur_x, g_cur_y);
    }
}

/* 10.9.13 按位移移动光标
 *         顺序：还原旧位置背景 -> 更新坐标与形状 -> 保存新位置背景 -> 重画。
 *         热点限制在屏幕内，避免光标完全移出画面后无法找回。
 *
 *         注意：还原必须发生在改坐标之前，且要用「旧形状」的尺寸，
 *         否则从手形切到 I-beam 时会留下未擦除的残影。
 */
static void cursor_move(int dx, int dy)
{
    int nx = g_cur_x + dx;
    int ny = g_cur_y + dy;
    int new_id;

    if (nx < 0) {
        nx = 0;
    }
    if (ny < 0) {
        ny = 0;
    }
    if (nx > g_width - 1) {
        nx = g_width - 1;
    }
    if (ny > g_height - 1) {
        ny = g_height - 1;
    }

    new_id = cursor_pick_id(nx, ny);
    if (nx == g_cur_x && ny == g_cur_y && new_id == g_cursor_id) {
        return;
    }

    cursor_suspend();
    g_cur_x     = nx;
    g_cur_y     = ny;
    g_cursor_id = new_id;
    cursor_resume();
}

/* 10.9.14 轮询 8042 控制器，把鼠标与键盘数据分别派发
 *         每次最多处理 32 字节，避免单次调用占用过长时间。
 *         状态端口 bit5 = 1 表示数据来自鼠标（辅助设备），
 *         bit5 = 0 表示来自键盘，交给 10.10 的输入模块处理。
 */
static void mouse_poll(void)
{
    int guard;
    int pending_dx = 0;
    int pending_dy = 0;
    uint16_t now = pit_read();

    g_desktop_mouse_ticks +=
        (uint32_t)(uint16_t)(g_desktop_mouse_prev - now);
    g_desktop_mouse_prev = now;

    vmmouse_poll();

    for (guard = 0; guard < 32; guard++) {
        uint8_t status = inb(PS2_STATUS);
        uint8_t data;

        if ((status & 0x01) == 0) {
            break;                          /* 输出缓冲空，本次轮询结束 */
        }

        data = inb(PS2_DATA);

        if ((status & 0x20) == 0) {
            keyboard_handle(data);          /* 键盘数据，交给输入模块 */
            continue;
        }

        if (g_vmmouse_active) {
            g_mouse_len = 0;
            continue;
        }

        /* 同步：包首字节的 bit3 必须为 1，否则丢弃重新对齐 */
        if (g_mouse_len == 0 && (data & 0x08) == 0) {
            continue;
        }

        g_mouse_packet[g_mouse_len++] = data;
        if (g_mouse_len < 3) {
            continue;
        }
        g_mouse_len = 0;

        {
            uint8_t flags = g_mouse_packet[0];
            int     dx    = (int)g_mouse_packet[1];
            int     dy    = (int)g_mouse_packet[2];

            /* 溢出位为 1 时位移不可信，跳过这一包 */
            if (flags & 0xC0) {
                continue;
            }

            if (flags & 0x10) {
                dx -= 256;
            }
            if (flags & 0x20) {
                dy -= 256;
            }

            {
                int screen_dy = -dy;
                int pressed = (flags & 0x01) != 0;
                int right_pressed = (flags & 0x02) != 0;

                if (pressed != g_mouse_left ||
                    right_pressed != g_mouse_right) {
                    mouse_apply_motion(pending_dx, pending_dy);
                    pending_dx = 0;
                    pending_dy = 0;

                    if (dx != 0 || screen_dy != 0) {
                        cursor_move(dx, screen_dy);
                        if (g_mouse_left && g_desktop_pointer_down) {
                            desktop_pointer_move(g_cur_x, g_cur_y);
                        }
                    }
                    mouse_left_button_update(pressed);
                    if (right_pressed != g_mouse_right) {
                        if (right_pressed) {
                            desktop_right_click(g_cur_x, g_cur_y);
                        }
                        g_mouse_right = right_pressed;
                    }
                } else {
                    if ((pending_dx > 0 && dx < 0) ||
                        (pending_dx < 0 && dx > 0) ||
                        (pending_dy > 0 && screen_dy < 0) ||
                        (pending_dy < 0 && screen_dy > 0)) {
                        mouse_apply_motion(pending_dx, pending_dy);
                        pending_dx = 0;
                        pending_dy = 0;
                    }
                    pending_dx += dx;
                    pending_dy += screen_dy;
                }
            }
        }
    }

    mouse_apply_motion(pending_dx, pending_dy);
}

/* -----------------------------------------------------------------------------
 * 10.10 键盘输入与密码框状态
 *       键盘同样通过轮询 8042 控制器读取，不安装任何中断。
 *       使用 PS/2 set 1 扫描码：低 7 位是键码，bit7 置位表示「抬起」。
 *         0xE0 是扩展键前缀（方向键、小键盘除号等），部分扩展键暂时忽略。
 *
 *       状态机只有两个：焦点（是否可输入）与光标可见性（闪烁相位）。
 *       任何状态变化都走 password_box_render() 整块重绘，
 *       因为密码框很小（约 320×56），重绘开销远小于维护增量刷新的复杂度。
 * -------------------------------------------------------------------------- */

#define PWD_FILL      RGB(26, 30, 44)   /* 密码框内部底色 */
#define PWD_MAX       32                /* 密码最大长度，受框宽限制 */
#define BLINK_TICKS   ((uint32_t)(PIT_HZ / 2))  /* 光标闪烁半周期 = 500ms */

static char     g_pwd_text[PWD_MAX];    /* 已输入的字符（明文保存） */
static int      g_pwd_len;
static int      g_key_shift;            /* 左右 Shift 是否按下 */
static int      g_key_ext;              /* 上一个字节是 0xE0 扩展前缀 */
static uint8_t  g_key_meta_state;
static int      g_key_caps_down;
static int      g_key_num_down;
static int      g_key_scroll_down;

static uint16_t g_blink_prev;           /* 上次读到的 PIT 计数 */

/* 10.10.0 密码来源与校验
 *         POWSSD.OAS 与 USERS.OAS 使用 BM32：每个 Unicode 码点固定编码为
 *         五个 RFC 4648 Base32 字符；记录分隔符反斜杠也按普通码点编码。
 *         文件中不保存 UTF-8 字节。内核尚无文件系统，当前使用上方内嵌的
 *         BM32 默认记录；用户名直接按 Unicode 码点绘制，密码记录限 ASCII。
 */
static int password_record(char *out, int capacity)
{
    int length = bm32_decode_ascii_record(k_powssd_oas_bm32,
                                          out, capacity);

    if (length < 0) {
        serial_puts("[lunar] invalid BM32 password record\r\n");
    }
    return length;
}

/* 逐字节精确比对：长度必须相同，且每个字节都相等。
 * 键盘只能产生 ASCII，密码本身也是 ASCII，因此按字节比较与按字符比较等价。 */
static int password_verify(void)
{
    char rec[PWD_MAX];
    int  n = password_record(rec, sizeof(rec));
    int  i;

    if (n < 0 || n != g_pwd_len) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        if (g_pwd_text[i] != rec[i]) {
            return 0;
        }
    }
    return 1;
}

/* 10.10.1 PS/2 set 1 扫描码 -> ASCII（未按 Shift）
 *         只覆盖主键盘区，功能键、方向键一律映射为 0 表示忽略。
 */
static const char k_keymap[0x3A] = {
/* 00 */ 0,    0,   '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b','\t',
/* 10 */ 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n', 0,
/* 1E */ 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0,  '\\',
/* 2C */ 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,    0,    0,   ' '
};

/* 10.10.2 同一位置按下 Shift 后的字符 */
static const char k_keymap_shift[0x3A] = {
/* 00 */ 0,    0,   '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b','\t',
/* 10 */ 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n', 0,
/* 1E */ 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0,  '|',
/* 2C */ 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,    0,    0,   ' '
};

/* 10.10.3 光标位置计算
 *         光标紧跟在最后一个字符之后，宽 2px、高 16px（与字形等高）。
 *         注意这不是鼠标光标，而是输入框内的「插入点」。
 */
static int caret_x(void)
{
    return g_pwd_x + 20 + g_pwd_len * 8;
}

static int caret_y(void)
{
    return g_pwd_y + (g_pwd_h - 16) / 2;
}

/* 10.10.4 密码框整块重绘
 *         绘制顺序：框体 -> 明文内容（用 * 掩码） -> 插入点光标。
 *         占位提示词只在「无焦点且无内容」时显示，与 Windows 行为一致。
 */
static void password_box_render(void)
{
    const char *hint = (!g_pwd_focus && g_pwd_len == 0) ? "请输入密码" : 0;
    int         i;
    int         ty;

    cursor_suspend();

    background_rect(g_pwd_x, g_pwd_y, g_pwd_w, g_pwd_h);
    draw_password_box(g_pwd_x, g_pwd_y, g_pwd_w, g_pwd_h, hint, g_pwd_focus);

    ty = caret_y();
    for (i = 0; i < g_pwd_len; i++) {
        draw_char('*', g_pwd_x + 20 + i * 8, ty, COLOR_TEXT, 1);
    }

    if (g_pwd_focus && g_caret_on) {
        fill_rect(caret_x(), ty, 2, 16, COLOR_TEXT);
    }

    keyboard_window_sync_underlay(g_pwd_x, g_pwd_y, g_pwd_w, g_pwd_h);
    if (g_keyboard_window_visible && !g_keyboard_window_minimized) {
        keyboard_window_render();
    }

    cursor_resume();
}

/* 10.10.5 错误提示行
 *         位置在按钮下方：按钮底边 = 密码框底边 + 16 + 34，
 *         提示行再往下留 12px，与 Windows 登录页的排布一致。
 *
 *         提示区宽度固定 240px 并居中于密码框，错误文案会缩至可容纳大小。
 *
 *         擦除用 background_rect 按原渐变重绘，不会在深色背景上留下色块。
 */
#define ERROR_W 240
#define ERROR_H 16

static int g_login_error;               /* 1 = 当前显示错误提示 */

static int error_y(void)
{
    return g_pwd_y + g_pwd_h + 16 + 34 + 12;
}

static void error_render(void)
{
    int y  = error_y();
    int cx = g_pwd_x + g_pwd_w / 2;
    int x  = cx - ERROR_W / 2;

    cursor_suspend();

    background_rect(x, y - 3, ERROR_W, ERROR_H + 6);
    if (g_login_error) {
        draw_string_center("密码错误，请重试",
                           cx, y, COLOR_DANGER, 18);
    }
    keyboard_window_sync_underlay(x, y - 3, ERROR_W, ERROR_H + 6);
    if (g_keyboard_window_visible && !g_keyboard_window_minimized) {
        keyboard_window_render();
    }

    cursor_resume();
}

/* 10.10.6 输入一个可见字符
 *         密码本身仍限可打印 ASCII；界面文字使用 ASC48/HZK48 字形。
 */
static void input_char(char c)
{
    if (!g_pwd_focus || g_pwd_len >= PWD_MAX) {
        return;
    }
    if (c < 32 || c > 126) {
        return;
    }
    g_pwd_text[g_pwd_len++] = c;

    /* 有输入就点亮光标并清空累计时间：
     * 否则刚打完字光标可能正好处于熄灭相位，看起来像没反应。
     * 这里只清累计值、不重读 PIT——input_blink_tick 每轮都会刷新
     * g_blink_prev，它最多滞后一次轮询，误差可忽略。 */
    g_caret_on  = 1;
    g_blink_acc = 0;

    /* 用户重新开始输入，旧的错误提示就不再适用，立即清掉 */
    if (g_login_error) {
        g_login_error = 0;
        error_render();
    }

    password_box_render();
    system_beep();
}

/* 10.10.6 退格：删掉最后一个字符
 *         已空时不动作，否则会在空框里无谓重绘一次。
 */
static void input_backspace(void)
{
    if (!g_pwd_focus || g_pwd_len == 0) {
        return;
    }
    g_pwd_len--;
    g_caret_on  = 1;
    g_blink_acc = 0;

    if (g_login_error) {
        g_login_error = 0;
        error_render();
    }

    password_box_render();
    system_beep();
}

/* 10.10.7 提交登录
 *         空输入不校验，直接聚焦密码框让用户开始输入——这比弹一句错误更友好。
 *         校验通过/失败都先打印到串口，方便在 QEMU 里确认逻辑确实跑到了。
 *
 *         验证成功后切换到桌面，失败时保留登录页并提示错误。
 */
static void login_submit(void)
{
    if (g_desktop_active) {
        return;
    }

    if (g_pwd_len == 0) {
        if (!g_pwd_focus) {
            g_pwd_focus = 1;
            g_caret_on  = 1;
            g_blink_acc = 0;
            password_box_render();
        }
        return;
    }

    if (password_verify()) {
        serial_puts("[lunar] password ok, login accepted\r\n");
        g_login_error = 0;
        desktop_enter();
        return;
    }

    serial_puts("[lunar] password rejected\r\n");
    g_login_error = 1;
    error_render();
}

typedef struct {
    uint64_t address;
    uint8_t address_space;
    uint8_t bit_width;
} acpi_register;

static uint16_t acpi_read_u16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t acpi_read_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t acpi_read_u64(const uint8_t *p)
{
    return (uint64_t)acpi_read_u32(p) |
           ((uint64_t)acpi_read_u32(p + 4) << 32);
}

static int acpi_bytes_equal(const uint8_t *a, const char *b, int length)
{
    int i;

    for (i = 0; i < length; i++) {
        if (a[i] != (uint8_t)b[i]) {
            return 0;
        }
    }
    return 1;
}

static int acpi_checksum_valid(const uint8_t *data, uint32_t length)
{
    uint8_t sum = 0;
    uint32_t i;

    for (i = 0; i < length; i++) {
        sum = (uint8_t)(sum + data[i]);
    }
    return sum == 0;
}

static int acpi_rsdp_valid(const uint8_t *rsdp, uint32_t available)
{
    uint32_t length;

    if (rsdp == 0 || available < 20 ||
        !acpi_bytes_equal(rsdp, "RSD PTR ", 8) ||
        !acpi_checksum_valid(rsdp, 20)) {
        return 0;
    }
    if (rsdp[15] < 2) {
        return 1;
    }
    if (available < 36) {
        return 0;
    }
    length = acpi_read_u32(rsdp + 20);
    return length >= 36 && length <= available &&
           acpi_checksum_valid(rsdp, length);
}

static const uint8_t *acpi_find_rsdp(void)
{
    uint32_t address;

    if (acpi_rsdp_valid(g_acpi_rsdp, g_acpi_rsdp_size)) {
        return g_acpi_rsdp;
    }

    for (address = 0xE0000; address < 0x100000; address += 16) {
        const uint8_t *candidate = (const uint8_t *)(size_t)address;
        uint32_t available = 0x100000 - address;

        if (acpi_rsdp_valid(candidate, available)) {
            g_acpi_rsdp = candidate;
            g_acpi_rsdp_size = available;
            return candidate;
        }
    }
    return 0;
}

static const uint8_t *acpi_valid_table(uint64_t address, const char *signature)
{
    const uint8_t *table;
    uint32_t length;

    if (address < 0x1000 || address > 0xFFFFFFFFu - 36u) {
        return 0;
    }
    table = (const uint8_t *)(size_t)address;
    length = acpi_read_u32(table + 4);
    if (length < 36 || length > 0x01000000u ||
        address + length > 0x100000000ull ||
        !acpi_bytes_equal(table, signature, 4) ||
        !acpi_checksum_valid(table, length)) {
        return 0;
    }
    return table;
}

static const uint8_t *acpi_root_table(const uint8_t *rsdp)
{
    const uint8_t *root;
    uint64_t address;

    if (rsdp == 0) {
        return 0;
    }
    if (rsdp[15] >= 2 && acpi_read_u32(rsdp + 20) >= 36) {
        address = acpi_read_u64(rsdp + 24);
        root = acpi_valid_table(address, "XSDT");
        if (root != 0) {
            return root;
        }
    }
    address = acpi_read_u32(rsdp + 16);
    return acpi_valid_table(address, "RSDT");
}

static const uint8_t *acpi_find_table(const uint8_t *root,
                                      const char *signature)
{
    uint32_t length, entry_size, offset;

    if (root == 0) {
        return 0;
    }
    length = acpi_read_u32(root + 4);
    entry_size = acpi_bytes_equal(root, "XSDT", 4) ? 8 : 4;
    if (length < 36 || (length - 36) % entry_size != 0) {
        return 0;
    }
    for (offset = 36; offset < length; offset += entry_size) {
        uint64_t address = entry_size == 8
                         ? acpi_read_u64(root + offset)
                         : acpi_read_u32(root + offset);
        const uint8_t *table = acpi_valid_table(address, signature);

        if (table != 0) {
            return table;
        }
    }
    return 0;
}

static int aml_read_integer(const uint8_t *aml, size_t end, size_t *position,
                            uint64_t *value)
{
    uint8_t opcode;

    if (*position >= end) {
        return 0;
    }
    opcode = aml[(*position)++];
    if (opcode == 0x00) {
        *value = 0;
        return 1;
    }
    if (opcode == 0x01) {
        *value = 1;
        return 1;
    }
    if (opcode == 0xFF) {
        *value = 0xFFFFFFFFFFFFFFFFull;
        return 1;
    }
    if (opcode == 0x0A) {
        if (*position + 1 > end) return 0;
        *value = aml[(*position)++];
        return 1;
    }
    if (opcode == 0x0B) {
        if (*position + 2 > end) return 0;
        *value = acpi_read_u16(aml + *position);
        *position += 2;
        return 1;
    }
    if (opcode == 0x0C) {
        if (*position + 4 > end) return 0;
        *value = acpi_read_u32(aml + *position);
        *position += 4;
        return 1;
    }
    if (opcode == 0x0E) {
        if (*position + 8 > end) return 0;
        *value = acpi_read_u64(aml + *position);
        *position += 8;
        return 1;
    }
    return 0;
}

static int acpi_find_s5(const uint8_t *dsdt, uint8_t *sleep_a,
                        uint8_t *sleep_b)
{
    uint32_t length, i;

    if (dsdt == 0) {
        return 0;
    }
    length = acpi_read_u32(dsdt + 4);
    for (i = 36; i + 6 < length; i++) {
        uint32_t name, package_start, body, package_end;
        uint32_t package_length, follow, j;
        size_t position;
        uint64_t value_a, value_b;

        if (dsdt[i] != 0x08) {
            continue;
        }
        name = i + 1;
        while (name < length && (dsdt[name] == 0x5C || dsdt[name] == 0x5E)) {
            name++;
        }
        if (name + 5 >= length ||
            !acpi_bytes_equal(dsdt + name, "_S5_", 4) ||
            dsdt[name + 4] != 0x12) {
            continue;
        }

        package_start = name + 5;
        follow = dsdt[package_start] >> 6;
        package_length = follow == 0
                       ? dsdt[package_start] & 0x3F
                       : dsdt[package_start] & 0x0F;
        if (follow > 3 || package_start + follow >= length) {
            continue;
        }
        for (j = 0; j < follow; j++) {
            package_length |= (uint32_t)dsdt[package_start + 1 + j]
                              << (4 + 8 * j);
        }
        body = package_start + follow + 1;
        package_end = package_start + package_length;
        if (package_end > length || body >= package_end ||
            dsdt[body++] < 2) {
            continue;
        }
        position = body;
        if (!aml_read_integer(dsdt, package_end, &position, &value_a) ||
            !aml_read_integer(dsdt, package_end, &position, &value_b) ||
            value_a > 7 || value_b > 7) {
            continue;
        }
        *sleep_a = (uint8_t)value_a;
        *sleep_b = (uint8_t)value_b;
        return 1;
    }
    return 0;
}

static int acpi_get_register(const uint8_t *fadt, uint32_t legacy_offset,
                             uint32_t extended_offset, acpi_register *reg)
{
    uint32_t length = acpi_read_u32(fadt + 4);
    uint64_t address = 0;
    uint8_t address_space = 1;
    uint8_t bit_width = 0;

    if (length >= extended_offset + 12) {
        const uint8_t *gas = fadt + extended_offset;
        uint64_t extended_address = acpi_read_u64(gas + 4);

        if (extended_address != 0 && gas[1] >= 16) {
            address = extended_address;
            address_space = gas[0];
            bit_width = gas[1];
        }
    }
    if (address == 0 && length >= legacy_offset + 4 && length > 89) {
        address = acpi_read_u32(fadt + legacy_offset);
        bit_width = (uint8_t)(fadt[89] * 8);
    }
    if (address == 0 || bit_width < 16 ||
        (address_space != 0 && address_space != 1) ||
        (address_space == 0 && address > 0xFFFFFFFFu - 2u) ||
        (address_space == 1 && address > 0xFFFD)) {
        return 0;
    }
    reg->address = address;
    reg->address_space = address_space;
    reg->bit_width = bit_width;
    return 1;
}

static int acpi_register_read(const acpi_register *reg, uint16_t *value)
{
    if (reg->address_space == 1) {
        *value = inw((uint16_t)reg->address);
    } else {
        *value = *(volatile uint16_t *)(size_t)reg->address;
    }
    return 1;
}

static int acpi_register_write(const acpi_register *reg, uint16_t value)
{
    if (reg->address_space == 1) {
        outw((uint16_t)reg->address, value);
    } else {
        *(volatile uint16_t *)(size_t)reg->address = value;
    }
    return 1;
}

static int acpi_gas_write_byte(const uint8_t *gas, uint8_t value)
{
    uint64_t address = acpi_read_u64(gas + 4);

    if (gas[0] == 1 && address <= 0xFFFF) {
        outb((uint16_t)address, value);
        return 1;
    }
    if (gas[0] == 0 && address <= 0xFFFFFFFFu) {
        *(volatile uint8_t *)(size_t)address = value;
        return 1;
    }
    return 0;
}

static const uint8_t *acpi_find_fadt(void)
{
    return acpi_find_table(acpi_root_table(acpi_find_rsdp()), "FACP");
}

static int acpi_enter_s5(void)
{
    const uint8_t *fadt = acpi_find_fadt();
    const uint8_t *dsdt;
    acpi_register pm1a, pm1b;
    uint16_t control_a, control_b;
    uint8_t sleep_a, sleep_b;
    uint32_t fadt_length;
    uint64_t dsdt_address;

    if (fadt == 0) {
        serial_puts("[lunar] ACPI FADT not found\r\n");
        return 0;
    }
    fadt_length = acpi_read_u32(fadt + 4);
    if (fadt_length >= 148 && acpi_read_u64(fadt + 140) != 0) {
        dsdt_address = acpi_read_u64(fadt + 140);
    } else if (fadt_length >= 44) {
        dsdt_address = acpi_read_u32(fadt + 40);
    } else {
        return 0;
    }
    dsdt = acpi_valid_table(dsdt_address, "DSDT");
    if (dsdt == 0 || !acpi_find_s5(dsdt, &sleep_a, &sleep_b)) {
        serial_puts("[lunar] ACPI S5 sleep type not found\r\n");
        return 0;
    }
    if (!acpi_get_register(fadt, 64, 172, &pm1a)) {
        serial_puts("[lunar] ACPI PM1a control register not found\r\n");
        return 0;
    }
    if (!acpi_register_read(&pm1a, &control_a)) {
        return 0;
    }
    if ((control_a & 1) == 0) {
        uint32_t smi_command;
        uint8_t acpi_enable;
        uint32_t timeout;

        if (fadt_length < 53) {
            return 0;
        }
        smi_command = acpi_read_u32(fadt + 48);
        acpi_enable = fadt[52];
        if (smi_command == 0 || smi_command > 0xFFFF || acpi_enable == 0) {
            return 0;
        }
        outb((uint16_t)smi_command, acpi_enable);
        for (timeout = 0; timeout < 1000000; timeout++) {
            if (acpi_register_read(&pm1a, &control_a) && (control_a & 1)) {
                break;
            }
        }
        if ((control_a & 1) == 0) {
            serial_puts("[lunar] ACPI mode could not be enabled\r\n");
            return 0;
        }
    }

    {
        uint16_t sleep_control_a =
            (uint16_t)((control_a & ~((7u << 10) | (1u << 13))) |
                       ((uint16_t)sleep_a << 10) | (1u << 13));

        if (acpi_get_register(fadt, 68, 184, &pm1b) &&
            acpi_register_read(&pm1b, &control_b)) {
            uint16_t sleep_control_b =
                (uint16_t)((control_b & ~((7u << 10) | (1u << 13))) |
                           ((uint16_t)sleep_b << 10) | (1u << 13));
            acpi_register_write(&pm1b, sleep_control_b);
        }
        acpi_register_write(&pm1a, sleep_control_a);
    }
    serial_puts("[lunar] ACPI S5 shutdown requested\r\n");
    return 1;
}

static int acpi_reset(void)
{
    const uint8_t *fadt = acpi_find_fadt();
    uint32_t length, flags;

    if (fadt == 0) {
        return 0;
    }
    length = acpi_read_u32(fadt + 4);
    if (length < 129) {
        return 0;
    }
    flags = acpi_read_u32(fadt + 112);
    if ((flags & (1u << 10)) == 0) {
        return 0;
    }
    return acpi_gas_write_byte(fadt + 116, fadt[128]);
}

static void transition_animation(const char *message, int frame_ms)
{
    int cx = g_width / 2;
    int radius = g_height < 600 ? 20 : 26;
    int text_height = fit_font_height(message, 48, g_width - 64, 48);
    int cy = g_height / 2 - (28 + text_height) / 2;
    int elapsed = 0;
    int frame = 0;
    int text_y = cy + radius + 28;

    cursor_suspend();
    g_keyboard_window_visible = 0;
    g_keyboard_window_minimized = 0;
    g_keyboard_window_maximized = 0;
    g_keyboard_window_dragging = 0;
    g_virtual_key_count = 0;
    g_keyboard_underlay_valid = 0;

    draw_background();

    g_spin_cx = cx;
    g_spin_cy = cy;
    g_spin_r  = radius;
    draw_spinner_dots(cx, cy, radius);
    spin_cache_save();

    draw_spinner(cx, cy, radius, frame);
    draw_string_center_fit(message, cx, text_y, COLOR_TEXT_LIGHT,
                           48, g_width - 64, 48);

    while (elapsed < 3000) {
        int delay = frame_ms;

        if (delay > 3000 - elapsed) {
            delay = 3000 - elapsed;
        }
        pit_wait_ms(delay);
        elapsed += delay;
        if (elapsed < 3000) {
            spin_cache_restore();
            draw_spinner(cx, cy, radius, ++frame);
        }
    }
}

static void system_power_off(void)
{
    transition_animation("正在关机", 33);
    serial_puts("[lunar] requesting power off\r\n");
    acpi_enter_s5();

    /* Keep platform-specific fallbacks for older QEMU/Bochs machines. */
    outw(0x0604, 0x2000);
    outw(0xB004, 0x2000);
    outw(0x4004, 0x3400);

    serial_puts("[lunar] power off request was not handled; CPU halted\r\n");
    for (;;) {
        __asm__ __volatile__("cli; hlt");
    }
}

static void system_restart(void)
{
    uint32_t timeout = 1000000;

    transition_animation("正在重启", 90);
    serial_puts("[lunar] requesting restart\r\n");
    if (acpi_reset()) {
        serial_puts("[lunar] ACPI reset requested\r\n");
    }

    while (timeout > 0 && (inb(0x64) & 0x02)) {
        timeout--;
    }
    if (timeout > 0) {
        outb(0x64, 0xFE);
    }

    outb(0x0CF9, 0x02);
    outb(0x0CF9, 0x06);

    serial_puts("[lunar] restart request was not handled; CPU halted\r\n");
    for (;;) {
        __asm__ __volatile__("cli; hlt");
    }
}

static char keypad_character(uint8_t code)
{
    switch (code) {
    case 0x37: return '*';
    case 0x47: return '7';
    case 0x48: return '8';
    case 0x49: return '9';
    case 0x4A: return '-';
    case 0x4B: return '4';
    case 0x4C: return '5';
    case 0x4D: return '6';
    case 0x4E: return '+';
    case 0x4F: return '1';
    case 0x50: return '2';
    case 0x51: return '3';
    case 0x52: return '0';
    case 0x53: return '.';
    default: return 0;
    }
}

static void desktop_keyboard_handle(uint8_t code)
{
    uint8_t make;

    if (code == 0xE0) {
        g_key_ext = 1;
        return;
    }
    if (g_key_ext) {
        /* Set-1 left/right Windows (Cmd) keys use E0 5B/5C. */
        uint8_t extended_code = (uint8_t)(code & 0x7F);
        uint8_t meta_bit = extended_code == 0x5B ? 0x01
                         : extended_code == 0x5C ? 0x02 : 0;

        g_key_ext = 0;
        if (meta_bit != 0) {
            if (code & 0x80) {
                g_key_meta_state &= (uint8_t)~meta_bit;
            } else if ((g_key_meta_state & meta_bit) == 0) {
                g_key_meta_state |= meta_bit;
                desktop_start_menu_toggle();
            }
            return;
        }
        if (code & 0x80) {
            return;
        }
        if (code == 0x4B || code == 0x4D) {
            const char *candidates[4];
            int count;

            g_ime_pinyin[g_ime_pinyin_len] = 0;
            count = ime_lookup(g_ime_pinyin, candidates);
            if (count > 0) {
                if (code == 0x4B) {
                    g_ime_candidate_index =
                        (g_ime_candidate_index + count - 1) % count;
                } else {
                    g_ime_candidate_index =
                        (g_ime_candidate_index + 1) % count;
                }
                browser_address_refresh();
            }
        } else if (code == 0x1C) {
            if (g_notepad_focus) {
                notepad_insert_character('\n');
            } else {
                browser_address_commit();
            }
        } else if (code == 0x35 && g_browser_address_focus) {
            browser_address_input('/');
        }
        return;
    }

    if (code & 0x80) {
        make = (uint8_t)(code & 0x7F);
        if (make == 0x2A || make == 0x36) {
            g_key_shift = 0;
        } else if (make == 0x3A) {
            g_key_caps_down = 0;
        } else if (make == 0x45) {
            g_key_num_down = 0;
        } else if (make == 0x46) {
            g_key_scroll_down = 0;
        }
        return;
    }

    if (code == 0x2A || code == 0x36) {
        g_key_shift = 1;
        return;
    }
    if (code == 0x3A) {
        if (!g_key_caps_down) {
            g_keyboard_caps_lock = !g_keyboard_caps_lock;
            keyboard_led_update();
            keyboard_window_refresh_if_visible();
        }
        g_key_caps_down = 1;
        return;
    }
    if (code == 0x45) {
        if (!g_key_num_down) {
            g_keyboard_num_lock = !g_keyboard_num_lock;
            keyboard_led_update();
            keyboard_window_refresh_if_visible();
        }
        g_key_num_down = 1;
        return;
    }
    if (code == 0x46) {
        if (!g_key_scroll_down) {
            g_keyboard_scroll_lock = !g_keyboard_scroll_lock;
            keyboard_led_update();
            keyboard_window_refresh_if_visible();
        }
        g_key_scroll_down = 1;
        return;
    }
    if (g_notepad_focus && g_notepad_visible && !g_notepad_minimized) {
        char c = keypad_character(code);
        if (c != 0) {
            notepad_insert_character(c);
            return;
        }
        if (code == 0x0E) {
            notepad_backspace();
            return;
        }
        if (code == 0x1C) {
            notepad_insert_character('\n');
            return;
        }
        if (code < 0x3A) {
            if (k_keymap[code] >= 'a' && k_keymap[code] <= 'z') {
                c = (g_key_shift ^ g_keyboard_caps_lock)
                  ? k_keymap_shift[code] : k_keymap[code];
            } else {
                c = g_key_shift ? k_keymap_shift[code] : k_keymap[code];
            }
            if (c != 0) {
                notepad_insert_character(c);
            }
        }
        return;
    }
    if (!g_browser_address_focus || !g_browser_open || g_browser_minimized) {
        return;
    }
    {
        char c = keypad_character(code);
        if (c != 0) {
            browser_address_input(c);
            return;
        }
    }
    if (code == 0x0E) {
        browser_address_backspace();
    } else if (code == 0x1C) {
        browser_address_commit();
    } else if (code < 0x3A) {
        char c;
        if (k_keymap[code] >= 'a' && k_keymap[code] <= 'z') {
            c = (g_key_shift ^ g_keyboard_caps_lock)
              ? k_keymap_shift[code] : k_keymap[code];
        } else {
            c = g_key_shift ? k_keymap_shift[code] : k_keymap[code];
        }
        if (c != 0) {
            browser_address_input(c);
        }
    }
}

/* 10.10.8 键盘扫描码处理
 *         维护 Shift 与锁定键状态，忽略不支持的导航键，并处理主键盘及小键盘输入。
 *         锁定键只在按下沿切换，普通字符则保留扫描码的自动重复行为。
 */
static void keyboard_handle(uint8_t code)
{
    uint8_t make;

    if (code == 0xFA) {
        keyboard_led_handle_ack();
        return;
    }
    if (code == 0xFE) {
        keyboard_led_handle_resend();
        return;
    }
    if (code == 0xEE) {             /* Echo，不是按键 */
        return;
    }
    if (g_desktop_active) {
        desktop_keyboard_handle(code);
        return;
    }
    if (g_installer_mode) {
        installer_keyboard_handle(code);
        return;
    }

    if (code == 0xE0) {             /* 扩展键前缀，下一字节属于扩展键 */
        g_key_ext = 1;
        return;
    }
    if (g_key_ext) {
        g_key_ext = 0;
        if (code == 0x1C) {         /* 小键盘 Enter */
            login_submit();
        } else if (code == 0x35) {  /* 小键盘 / */
            input_char('/');
        }
        return;
    }

    if (code & 0x80) {              /* bit7 = 抬键 */
        make = (uint8_t)(code & 0x7F);
        if (make == 0x2A || make == 0x36) {
            g_key_shift = 0;        /* 左/右 Shift 抬起 */
        } else if (make == 0x3A) {
            g_key_caps_down = 0;
        } else if (make == 0x45) {
            g_key_num_down = 0;
        } else if (make == 0x46) {
            g_key_scroll_down = 0;
        }
        return;
    }

    if (code == 0x2A || code == 0x36) {   /* 左/右 Shift 按下 */
        g_key_shift = 1;
        return;
    }
    if (code == 0x3A) {             /* Caps Lock：长按重复 make 码只切换一次 */
        if (!g_key_caps_down) {
            g_keyboard_caps_lock = !g_keyboard_caps_lock;
            keyboard_led_update();
            keyboard_window_refresh_if_visible();
        }
        g_key_caps_down = 1;
        return;
    }
    if (code == 0x45) {             /* Num Lock */
        if (!g_key_num_down) {
            g_keyboard_num_lock = !g_keyboard_num_lock;
            keyboard_led_update();
            keyboard_window_refresh_if_visible();
        }
        g_key_num_down = 1;
        return;
    }
    if (code == 0x46) {             /* Scroll Lock */
        if (!g_key_scroll_down) {
            g_keyboard_scroll_lock = !g_keyboard_scroll_lock;
            keyboard_led_update();
            keyboard_window_refresh_if_visible();
        }
        g_key_scroll_down = 1;
        return;
    }
    {
        char c = keypad_character(code);
        if (c != 0) {
            input_char(c);
            return;
        }
    }
    if (code >= 0x47 && code <= 0x53) {
        return;
    }
    if (code >= 0x3A) {
        return;
    }

    if (code == 0x0E) {
        input_backspace();
        return;
    }
    if (code == 0x1C) {             /* Enter：等同点击登录按钮 */
        login_submit();
        return;
    }

    if (k_keymap[code] >= 'a' && k_keymap[code] <= 'z') {
        input_char((g_key_shift ^ g_keyboard_caps_lock)
                 ? k_keymap_shift[code] : k_keymap[code]);
    } else {
        input_char(g_key_shift ? k_keymap_shift[code] : k_keymap[code]);
    }
}

static void mouse_apply_motion(int dx, int dy)
{
    int target_x;
    int target_y;

    if (dx == 0 && dy == 0) {
        return;
    }
    if (g_mouse_left && g_keyboard_window_dragging) {
        keyboard_window_drag_by(dx, dy);
    } else if (g_mouse_left &&
               (g_desktop_window_drag_pending ||
                g_desktop_window_dragging)) {
        target_x = g_cur_x + dx;
        target_y = g_cur_y + dy;
        if (g_desktop_window_drag_pending) {
            int move_x = target_x - g_desktop_window_drag_start_x;
            int move_y = target_y - g_desktop_window_drag_start_y;

            if (move_x <= -4 || move_x >= 4 ||
                move_y <= -4 || move_y >= 4) {
                g_desktop_window_drag_pending = 0;
                g_desktop_window_dragging = 1;
                desktop_window_drag_by(move_x, move_y);
            }
        } else {
            desktop_window_drag_by(dx, dy);
        }
        cursor_move(dx, dy);
    } else {
        cursor_move(dx, dy);
        if (g_mouse_left && g_desktop_pointer_down) {
            desktop_pointer_move(g_cur_x, g_cur_y);
        }
    }
}

static int installer_button_bounds(int button, int *x, int *y,
                                   int *width, int *height)
{
    int button_width = button == 0 ? 220 : 250;
    int button_gap = 18;
    int pair_width = button_width * 2 + button_gap;

    *width = button_width;
    *height = 52;
    *y = g_height - 102;
    if (g_installer_state == INSTALLER_STATE_CONFIRM) {
        *x = g_width / 2 - pair_width / 2 +
             button * (button_width + button_gap);
    } else {
        *x = g_width / 2 - button_width / 2;
    }
    return 1;
}

static void installer_number_text(unsigned long long value, char *text,
                                  int capacity)
{
    char reversed[24];
    int count = 0;
    int i;

    if (capacity <= 0) {
        return;
    }
    do {
        reversed[count++] = (char)('0' + value % 10ULL);
        value /= 10ULL;
    } while (value > 0 && count < (int)sizeof(reversed));
    for (i = 0; i < count && i + 1 < capacity; ++i) {
        text[i] = reversed[count - i - 1];
    }
    text[i] = 0;
}

static int g_installer_drawn_progress = -1;

static void installer_draw_progress(void)
{
    int panel_x = 40;
    int panel_y = 32;
    int panel_w = g_width - 80;
    int panel_h = g_height - 64;
    int bar_x;
    int bar_y;
    int bar_w;
    int fill_w;
    char percent[8];

    if (g_installer_progress == g_installer_drawn_progress) {
        return;
    }
    g_installer_drawn_progress = g_installer_progress;

    if (panel_w < 320) {
        panel_x = 8;
        panel_w = g_width - 16;
    }
    bar_x = panel_x + 48;
    bar_y = panel_y + panel_h / 2;
    bar_w = panel_w - 96;
    fill_w = bar_w * g_installer_progress / 100;

    fill_round_rect(bar_x, bar_y, bar_w, 20, 10,
                    RGB(222, 228, 237));
    if (fill_w > 0) {
        fill_round_rect(bar_x, bar_y, fill_w, 20, 10,
                        RGB(48, 126, 220));
    }

    fill_rect(g_width / 2 - 60, bar_y + 34, 120, 26, RGB(255, 255, 255));
    installer_number_text((unsigned long long)g_installer_progress,
                          percent, sizeof(percent));
    draw_string_center(percent, g_width / 2, bar_y + 38,
                       RGB(72, 86, 106), 18);
}

static void installer_draw(void)
{
    int panel_x = 40;
    int panel_y = 32;
    int panel_w = g_width - 80;
    int panel_h = g_height - 64;
    int button_x, button_y, button_w, button_h;
    int disk_count = storage_disk_count();
    int visible_rows = (panel_h - 218) / 58;
    int i;

    if (panel_w < 320) {
        panel_x = 8;
        panel_w = g_width - 16;
    }
    if (visible_rows < 1) {
        visible_rows = 1;
    }
    fill_rect(0, 0, g_width, g_height, RGB(236, 240, 247));
    fill_round_rect(panel_x, panel_y, panel_w, panel_h, 24,
                    RGB(255, 255, 255));
    draw_round_rect(panel_x, panel_y, panel_w, panel_h, 24,
                    RGB(201, 210, 224));
    draw_string_center("Lunar OS Installer", g_width / 2,
                       panel_y + 34, RGB(33, 42, 57), 34);

    if (g_installer_state == INSTALLER_STATE_SELECT) {
        draw_string_center("Select a disk for installation",
                           g_width / 2, panel_y + 90,
                           RGB(83, 96, 116), 20);
        if (g_install_image == 0 || g_install_image_size == 0) {
            draw_string_center("Installer payload is missing",
                               g_width / 2, panel_y + 160,
                               RGB(190, 55, 60), 20);
        } else if (disk_count == 0) {
            draw_string_center("No supported IDE or AHCI disk found",
                               g_width / 2, panel_y + 160,
                               RGB(190, 55, 60), 20);
        }
        for (i = 0; i < disk_count && i < visible_rows; ++i) {
            char name[48];
            char size_text[24];
            unsigned long long sectors = 0;
            int row_y = panel_y + 142 + i * 58;
            int row_x = panel_x + 24;
            int row_w = panel_w - 48;

            storage_disk_info(i, name, sizeof(name), &sectors);
            installer_number_text(sectors, size_text, sizeof(size_text));
            fill_round_rect(row_x, row_y, row_w, 48, 10,
                            i == g_installer_selected_disk
                            ? RGB(219, 235, 255) : RGB(244, 246, 249));
            if (i == g_installer_selected_disk) {
                draw_round_rect(row_x, row_y, row_w, 48, 10,
                                RGB(55, 129, 219));
            }
            draw_string(name, row_x + 18, row_y + 13,
                        RGB(38, 48, 64), 19);
            draw_string(size_text, row_x + row_w - 210, row_y + 13,
                        RGB(93, 105, 123), 18);
            draw_string("sectors", row_x + row_w - 130, row_y + 13,
                        RGB(93, 105, 123), 18);
        }
        draw_string_center("The Lunar image overwrites the disk's leading sectors.",
                           g_width / 2, g_height - 150,
                           RGB(151, 77, 57), 17);
        installer_button_bounds(0, &button_x, &button_y,
                                &button_w, &button_h);
        fill_round_rect(button_x, button_y, button_w, button_h, 14,
                        g_installer_selected_disk >= 0 &&
                        g_install_image_size > 0
                        ? RGB(48, 126, 220) : RGB(170, 179, 191));
        draw_string_center("Continue", button_x + button_w / 2,
                           button_y + 15, RGB(255, 255, 255), 20);
    } else if (g_installer_state == INSTALLER_STATE_CONFIRM) {
        char name[48];
        unsigned long long sectors = 0;

        storage_disk_info(g_installer_selected_disk, name, sizeof(name),
                          &sectors);
        draw_string_center("Confirm installation",
                           g_width / 2, panel_y + 130,
                           RGB(40, 50, 67), 26);
        draw_string_center(name, g_width / 2, panel_y + 190,
                           RGB(44, 104, 183), 24);
        draw_string_center("Disk boot data and the image area will be overwritten.",
                           g_width / 2, panel_y + 260,
                           RGB(195, 53, 57), 22);
        draw_string_center("Other sectors are not securely erased.",
                           g_width / 2, panel_y + 310,
                           RGB(92, 102, 119), 18);
        installer_button_bounds(0, &button_x, &button_y,
                                &button_w, &button_h);
        fill_round_rect(button_x, button_y, button_w, button_h, 14,
                        RGB(196, 53, 60));
        draw_string_center("Install Lunar", button_x + button_w / 2,
                           button_y + 15, RGB(255, 255, 255), 18);
        installer_button_bounds(1, &button_x, &button_y,
                                &button_w, &button_h);
        fill_round_rect(button_x, button_y, button_w, button_h, 14,
                        RGB(226, 231, 238));
        draw_string_center("Cancel", button_x + button_w / 2,
                           button_y + 15, RGB(48, 59, 76), 18);
    } else if (g_installer_state == INSTALLER_STATE_WRITING) {
        int bar_y = panel_y + panel_h / 2;

        draw_string_center("Writing and verifying the system image",
                           g_width / 2, bar_y - 60,
                           RGB(51, 65, 87), 23);
        installer_draw_progress();
    } else if (g_installer_state == INSTALLER_STATE_DONE) {
        draw_string_center("Installation completed",
                           g_width / 2, panel_y + 200,
                           RGB(36, 132, 82), 28);
        draw_string_center("Remove the installer media, then reboot.",
                           g_width / 2, panel_y + 260,
                           RGB(80, 94, 112), 19);
        installer_button_bounds(0, &button_x, &button_y,
                                &button_w, &button_h);
        fill_round_rect(button_x, button_y, button_w, button_h, 14,
                        RGB(48, 126, 220));
        draw_string_center("Reboot", button_x + button_w / 2,
                           button_y + 15, RGB(255, 255, 255), 20);
    } else {
        draw_string_center("Installation failed",
                           g_width / 2, panel_y + 180,
                           RGB(190, 55, 60), 28);
        draw_string_center(g_installer_error == 1
                           ? "The selected disk is too small"
                           : g_installer_error == 2
                           ? "Disk write command failed"
                           : g_installer_error == 3
                           ? "Disk readback command failed"
                           : g_installer_error == 4
                           ? "Written data did not match"
                           : g_installer_error == 5
                           ? "Disk cache flush failed"
                           : "Installer image or disk selection is invalid",
                           g_width / 2, panel_y + 240,
                           RGB(83, 96, 116), 19);
        installer_button_bounds(0, &button_x, &button_y,
                                &button_w, &button_h);
        fill_round_rect(button_x, button_y, button_w, button_h, 14,
                        RGB(226, 231, 238));
        draw_string_center("Back", button_x + button_w / 2,
                           button_y + 15, RGB(48, 59, 76), 20);
    }
}

static int installer_write_selected_disk(void)
{
    unsigned long long disk_sectors;
    unsigned long long image_sectors;
    unsigned long long full_sectors;
    unsigned int remainder;
    unsigned long long lba;
    char disk_name[48];
    int result = 0;

    if (g_install_image == 0 || g_install_image_size == 0 ||
        g_installer_selected_disk < 0 ||
        storage_disk_info(g_installer_selected_disk, disk_name,
                          sizeof(disk_name), &disk_sectors) != 0) {
        g_installer_error = 6;
        return -1;
    }
    image_sectors = (g_install_image_size + 511ULL) / 512ULL;
    if (image_sectors > disk_sectors) {
        g_installer_error = 1;
        return -1;
    }

    full_sectors = g_install_image_size / 512ULL;
    remainder = (unsigned int)(g_install_image_size % 512ULL);
    g_installer_progress = 0;
    g_installer_drawn_progress = -1;
    g_installer_state = INSTALLER_STATE_WRITING;
    installer_draw();

    for (lba = 0; lba < full_sectors; lba += 64ULL) {
        unsigned int count = (unsigned int)(full_sectors - lba);
        unsigned int bytes;
        unsigned int i;

        if (count > 64) {
            count = 64;
        }
        bytes = count * 512u;
        result = storage_write_sectors(
            g_installer_selected_disk, lba, count,
            g_install_image + lba * 512ULL);
        if (result != 0) {
            g_installer_error = 2;
            serial_puts("[lunar] installer write failed at LBA ");
            serial_putu((uint64_t)lba);
            serial_puts(", code ");
            serial_putu((uint64_t)(result < 0 ? -result : result));
            serial_puts("\r\n");
            return result;
        }
        result = storage_read_sectors(g_installer_selected_disk, lba, count,
                                      g_installer_verify_buffer);
        if (result != 0) {
            g_installer_error = 3;
            serial_puts("[lunar] installer readback failed at LBA ");
            serial_putu((uint64_t)lba);
            serial_puts(", code ");
            serial_putu((uint64_t)(result < 0 ? -result : result));
            serial_puts("\r\n");
            return result;
        }
        for (i = 0; i < bytes; ++i) {
            if (g_installer_verify_buffer[i] !=
                g_install_image[lba * 512ULL + i]) {
                g_installer_error = 4;
                serial_puts("[lunar] installer verify mismatch at LBA ");
                serial_putu((uint64_t)lba);
                serial_puts(", byte ");
                serial_putu((uint64_t)i);
                serial_puts("\r\n");
                return -2;
            }
        }
        g_installer_progress =
            (int)(((lba + count) * 100ULL) / image_sectors);
        installer_draw_progress();
    }

    if (remainder != 0) {
        unsigned int i;

        for (i = 0; i < 512; ++i) {
            g_installer_tail_buffer[i] = 0;
        }
        for (i = 0; i < remainder; ++i) {
            g_installer_tail_buffer[i] =
                g_install_image[full_sectors * 512ULL + i];
        }
        result = storage_write_sectors(g_installer_selected_disk,
                                       full_sectors, 1,
                                       g_installer_tail_buffer);
        if (result != 0) {
            g_installer_error = 2;
            serial_puts("[lunar] installer tail write failed at LBA ");
            serial_putu((uint64_t)full_sectors);
            serial_puts("\r\n");
            return result;
        }
        result = storage_read_sectors(g_installer_selected_disk,
                                      full_sectors, 1,
                                      g_installer_verify_buffer);
        if (result != 0) {
            g_installer_error = 3;
            serial_puts("[lunar] installer tail readback failed at LBA ");
            serial_putu((uint64_t)full_sectors);
            serial_puts("\r\n");
            return result;
        }
        for (i = 0; i < 512; ++i) {
            if (g_installer_verify_buffer[i] !=
                g_installer_tail_buffer[i]) {
                g_installer_error = 4;
                serial_puts("[lunar] installer tail verify mismatch at LBA ");
                serial_putu((uint64_t)full_sectors);
                serial_puts("\r\n");
                return -2;
            }
        }
    }
    result = storage_flush(g_installer_selected_disk);
    if (result != 0) {
        g_installer_error = 5;
        serial_puts("[lunar] installer disk cache flush failed\r\n");
    }
    return result;
}

static void installer_click(int x, int y)
{
    int button_x, button_y, button_w, button_h;
    int index;
    int panel_y = 32;
    int row_y = panel_y + 142;
    int row_h = 58;
    int visible_rows = (g_height - 64 - 218) / row_h;

    if (visible_rows < 1) {
        visible_rows = 1;
    }
    if (g_installer_state == INSTALLER_STATE_SELECT) {
        for (index = 0; index < storage_disk_count() &&
                        index < visible_rows; ++index) {
            int row_x = g_width < 400 ? 32 : 64;
            int row_w = g_width - row_x * 2;

            if (inside(x, y, row_x, row_y + index * row_h,
                       row_w, 48)) {
                g_installer_selected_disk = index;
                installer_draw();
                return;
            }
        }
        installer_button_bounds(0, &button_x, &button_y,
                                &button_w, &button_h);
        if (g_installer_selected_disk >= 0 &&
            g_install_image_size > 0 &&
            inside(x, y, button_x, button_y, button_w, button_h)) {
            g_installer_state = INSTALLER_STATE_CONFIRM;
            installer_draw();
        }
        return;
    }
    if (g_installer_state == INSTALLER_STATE_CONFIRM) {
        installer_button_bounds(0, &button_x, &button_y,
                                &button_w, &button_h);
        if (inside(x, y, button_x, button_y, button_w, button_h)) {
            cursor_suspend();
            g_installer_error = 0;
            if (installer_write_selected_disk() == 0) {
                g_installer_state = INSTALLER_STATE_DONE;
            } else {
                g_installer_state = INSTALLER_STATE_ERROR;
                if (g_installer_error == 0) {
                    g_installer_error = 2;
                }
            }
            installer_draw();
            cursor_resume();
            return;
        }
        installer_button_bounds(1, &button_x, &button_y,
                                &button_w, &button_h);
        if (inside(x, y, button_x, button_y, button_w, button_h)) {
            g_installer_state = INSTALLER_STATE_SELECT;
            installer_draw();
        }
        return;
    }
    if (g_installer_state == INSTALLER_STATE_DONE) {
        installer_button_bounds(0, &button_x, &button_y,
                                &button_w, &button_h);
        if (inside(x, y, button_x, button_y, button_w, button_h)) {
            system_restart();
        }
        return;
    }
    if (g_installer_state == INSTALLER_STATE_ERROR) {
        installer_button_bounds(0, &button_x, &button_y,
                                &button_w, &button_h);
        if (inside(x, y, button_x, button_y, button_w, button_h)) {
            g_installer_state = INSTALLER_STATE_SELECT;
            g_installer_error = 0;
            installer_draw();
        }
    }
}

static void installer_keyboard_handle(uint8_t code)
{
    int count = storage_disk_count();

    if (code == 0xE0) {
        g_key_ext = 1;
        return;
    }
    if (g_key_ext) {
        g_key_ext = 0;
        if (code & 0x80) {
            return;
        }
        if (g_installer_state == INSTALLER_STATE_SELECT && count > 0) {
            if (code == 0x48) {
                if (g_installer_selected_disk <= 0) {
                    g_installer_selected_disk = count - 1;
                } else {
                    --g_installer_selected_disk;
                }
                installer_draw();
            } else if (code == 0x50) {
                g_installer_selected_disk =
                    (g_installer_selected_disk + 1) % count;
                installer_draw();
            }
        }
        return;
    }
    if (code & 0x80) {
        return;
    }
    if (code == 0x01) {
        if (g_installer_state == INSTALLER_STATE_CONFIRM ||
            g_installer_state == INSTALLER_STATE_ERROR) {
            g_installer_state = INSTALLER_STATE_SELECT;
            g_installer_error = 0;
            installer_draw();
        }
    } else if (code == 0x1C) {
        if (g_installer_state == INSTALLER_STATE_SELECT) {
            if (g_installer_selected_disk < 0 && count > 0) {
                g_installer_selected_disk = 0;
                installer_draw();
            } else if (g_installer_selected_disk >= 0) {
                g_installer_state = INSTALLER_STATE_CONFIRM;
                installer_draw();
            }
        } else if (g_installer_state == INSTALLER_STATE_CONFIRM) {
            int x, y, width, height;
            installer_button_bounds(0, &x, &y, &width, &height);
            installer_click(x + width / 2, y + height / 2);
        } else if (g_installer_state == INSTALLER_STATE_DONE) {
            system_restart();
        }
    }
}

/* 10.10.9 鼠标点击分发
 *         点在密码框 -> 取得焦点；点在按钮 -> 提交；点在其余空白处 -> 失去焦点。
 *         按钮不触发 blur 是有意为之：登录按钮代表「提交当前输入」，
 *         若点它就把焦点丢掉，视觉上会莫名其妙地退回未聚焦样式。
 */
static void login_click(int x, int y)
{
    int action;
    int control;
    int key_index;

    if (g_installer_mode) {
        installer_click(x, y);
        return;
    }

    if (g_keyboard_window_visible && !g_keyboard_window_minimized) {
        control = keyboard_window_control_at(x, y);
        if (control >= 0) {
            if (control == 0) {
                keyboard_window_minimize();
            } else if (control == 1) {
                keyboard_window_toggle_maximize();
            } else {
                keyboard_window_close();
            }
            return;
        }

        key_index = keyboard_window_key_at(x, y);
        if (key_index >= 0) {
            keyboard_window_virtual_key_press(key_index);
            return;
        }

        if (keyboard_window_title_hit(x, y)) {
            g_keyboard_window_dragging = 1;
            return;
        }

        {
            int win_x, win_y, win_w, win_h;
            keyboard_window_bounds(&win_x, &win_y, &win_w, &win_h);
            if (inside(x, y, win_x, win_y, win_w, win_h)) {
                return;
            }
        }
    }

    if (g_desktop_active) {
        desktop_pointer_down(x, y);
        return;
    }

    if (inside(x, y, g_pwd_x, g_pwd_y, g_pwd_w, g_pwd_h)) {
        if (!g_pwd_focus) {
            g_pwd_focus = 1;
            g_caret_on  = 1;
            g_blink_acc = 0;
            password_box_render();
        }
        return;
    }

    action = login_action_at(x, y);
    if (action == 0) {
        keyboard_window_open();
        return;
    }
    if (action == 1) {
        system_power_off();
        return;
    }
    if (action == 2) {
        system_restart();
        return;
    }

    if (inside(x, y, g_btn_x, g_btn_y, g_btn_w, g_btn_h)) {
        login_submit();
        return;
    }

    if (g_pwd_focus) {
        g_pwd_focus = 0;
        password_box_render();
    }
}

/* 10.10.10 光标闪烁
 *         没有中断，所以用 PIT 计数在主循环里累计时间：
 *         每次轮询读一次计数器，差值累加到 g_blink_acc，
 *         够半个周期就翻转相位。这样闪烁频率与轮询频率无关。
 *
 *         闪烁只擦/画那 2×16 的插入点，不整块重绘密码框，开销极小。
 */
static void input_blink_reset(void)
{
    g_blink_prev = pit_read();
    g_blink_acc  = 0;
    g_caret_on   = 1;
}

static void input_blink_tick(void)
{
    uint16_t now = pit_read();

    if (g_keyboard_window_dragging) {
        g_blink_prev = now;
        return;
    }

    if (g_desktop_active) {
        int win_x, win_y, win_w, win_h;

        if (!g_browser_address_focus || !g_browser_open ||
            g_browser_minimized) {
            g_blink_prev = now;
            g_blink_acc = 0;
            return;
        }
        g_blink_acc += (uint32_t)(uint16_t)(g_blink_prev - now);
        g_blink_prev = now;
        if (g_blink_acc >= BLINK_TICKS) {
            g_blink_acc -= BLINK_TICKS;
            g_caret_on = !g_caret_on;
            browser_window_bounds(&win_x, &win_y, &win_w, &win_h);
            if (g_keyboard_window_visible &&
                !g_keyboard_window_minimized &&
                keyboard_window_covers_rect(win_x + 14, win_y + 54,
                                            win_w - 28, 80)) {
                return;
            }
            cursor_suspend();
            browser_address_render();
            cursor_resume();
        }
        return;
    }

    if (!g_pwd_focus) {
        /* 无焦点时不累计，避免重新获得焦点后立刻闪一下 */
        g_blink_prev = now;
        g_blink_acc  = 0;
        return;
    }

    g_blink_acc += (uint32_t)(uint16_t)(g_blink_prev - now);
    g_blink_prev = now;

    if (g_blink_acc < BLINK_TICKS) {
        return;
    }
    g_blink_acc -= BLINK_TICKS;
    g_caret_on = !g_caret_on;

    cursor_suspend();
    if (!keyboard_window_covers_rect(caret_x(), caret_y(), 2, 16)) {
        if (g_caret_on) {
            fill_rect(caret_x(), caret_y(), 2, 16, COLOR_TEXT);
        } else {
            fill_rect(caret_x(), caret_y(), 2, 16, PWD_FILL);
        }
    }
    cursor_resume();
}

static int installer_command_line(const char *command_line)
{
    static const char keyword[] = "installer";
    int i;

    for (i = 0; keyword[i] != 0; ++i) {
        if (command_line[i] != keyword[i]) {
            return 0;
        }
    }
    return command_line[i] == 0 || command_line[i] == ' ';
}

/* -----------------------------------------------------------------------------
 * 11. 内核主函数
 *     参数 = Multiboot2 信息结构物理地址（由 boot.asm 传入）
 *     boot.asm 同时写入了 RDI 与 RCX，因此本函数在 System V（Ubuntu gcc）
 *     与 Microsoft x64（MinGW gcc）两种调用约定下都能正确取到参数。
 * -------------------------------------------------------------------------- */
void kmain(uint32_t mb_info_addr)
{
    mb2_info *info = (mb2_info *)(size_t)mb_info_addr;
    mb2_tag  *tag;
    uint32_t  offset;
    const uint8_t *rsdp_old = 0;
    const uint8_t *rsdp_new = 0;
    uint32_t rsdp_old_size = 0;
    uint32_t rsdp_new_size = 0;

    serial_init();
    serial_puts("[lunar] entered 64-bit long mode\r\n");
    rgb565_lut_init();
    g_audio_device_ready = audio_hda_init();
    audio_hda_set_volume((unsigned int)g_volume_percent);
    serial_puts(g_audio_device_ready
        ? "[lunar] HDA beep generator ready\r\n"
        : "[lunar] HDA beep generator unavailable\r\n");
    g_network_device_ready = net_e1000_init();
    serial_puts(g_network_device_ready
        ? "[lunar] e1000 adapter initialized; DHCP pending\r\n"
        : "[lunar] supported e1000 adapter not found\r\n");

    /* 11.1 遍历 Multiboot2 标签，寻找帧缓冲与 ACPI RSDP 信息 */
    tag = (mb2_tag *)((uint8_t *)info + 8);
    for (offset = 8; offset < info->total_size; ) {
        if (tag->type == 1 && tag->size > 8) {
            const char *command_line = (const char *)tag + 8;
            if (installer_command_line(command_line)) {
                g_installer_mode = 1;
            }
        } else if (tag->type == 3 && tag->size >= 16) {
            mb2_tag_module *module = (mb2_tag_module *)tag;
            if (module->mod_end > module->mod_start) {
                g_install_image =
                    (const uint8_t *)(size_t)module->mod_start;
                g_install_image_size =
                    (uint64_t)(module->mod_end - module->mod_start);
            }
        } else if (tag->type == 8) {
            mb2_tag_framebuffer *fb = (mb2_tag_framebuffer *)tag;

            g_fb     = (uint32_t *)(size_t)fb->framebuffer_addr;
            g_width  = (int)fb->framebuffer_width;
            g_height = (int)fb->framebuffer_height;
            g_pitch  = (int)(fb->framebuffer_pitch / 4);
            g_bpp    = (int)fb->framebuffer_bpp;

            serial_puts("[lunar] fb=0x");
            serial_putu((uint64_t)fb->framebuffer_addr);
            serial_puts(" ");
            serial_putu((uint64_t)fb->framebuffer_width);
            serial_puts("x");
            serial_putu((uint64_t)fb->framebuffer_height);
            serial_puts(" bpp=");
            serial_putu((uint64_t)fb->framebuffer_bpp);
            serial_puts("\r\n");
        } else if (tag->type == 14 && tag->size >= 28) {
            rsdp_old = (const uint8_t *)tag + 8;
            rsdp_old_size = tag->size - 8;
        } else if (tag->type == 15 && tag->size >= 44) {
            rsdp_new = (const uint8_t *)tag + 8;
            rsdp_new_size = tag->size - 8;
        }
        if (tag->type == 0) {
            break;                              /* 结束标签 */
        }
        /* 标签按 8 字节对齐向后推进 */
        offset += (tag->size + 7) & ~7u;
        tag = (mb2_tag *)((uint8_t *)info + offset);
    }

    if (acpi_rsdp_valid(rsdp_new, rsdp_new_size)) {
        g_acpi_rsdp = rsdp_new;
        g_acpi_rsdp_size = rsdp_new_size;
    } else if (acpi_rsdp_valid(rsdp_old, rsdp_old_size)) {
        g_acpi_rsdp = rsdp_old;
        g_acpi_rsdp_size = rsdp_old_size;
    }
    if (acpi_find_rsdp() != 0) {
        serial_puts("[lunar] ACPI RSDP found\r\n");
    } else {
        serial_puts("[lunar] ACPI RSDP not found; using power-port fallback\r\n");
    }

    /* 11.2 若 GRUB 未提供帧缓冲，则回退到 QEMU Bochs VBE 默认线性帧缓冲地址，
     *      保证内核不会因缺少标签而崩溃（正常 Ubuntu + GRUB 环境不会走到这里）。 */
    if (g_fb == 0) {
        serial_puts("[lunar] no fb tag, fallback 0xFD000000\r\n");
        g_fb     = (uint32_t *)(size_t)0xFD000000;
        g_width  = 1920;
        g_height = 1080;
        g_pitch  = 1920;
        g_bpp    = 32;
    }

    g_keyboard_window_visible = 0;
    g_keyboard_window_minimized = 0;
    g_keyboard_window_maximized = 0;
    g_keyboard_window_dragging = 0;
    g_keyboard_shift = 0;
    g_keyboard_caps_lock = 0;
    g_keyboard_num_lock = 1;
    g_keyboard_scroll_lock = 0;
    g_key_shift = 0;
    g_key_ext = 0;
    g_key_meta_state = 0;
    g_key_caps_down = 0;
    g_key_num_down = 0;
    g_key_scroll_down = 0;
    g_keyboard_underlay_valid = 0;

    if (g_installer_mode) {
        serial_puts("[lunar] storage devices detected: ");
        serial_putu((uint64_t)storage_init());
        serial_puts("\r\n");
        g_installer_state = INSTALLER_STATE_SELECT;
        installer_draw();
        if (ps2_init()) {
            serial_puts("[lunar] installer PS/2 mouse ready\r\n");
        }
        if (vmmouse_init()) {
            serial_puts("[lunar] installer VMware mouse enabled\r\n");
        }
        keyboard_led_update();
        cursor_place(g_width / 2, g_height / 2);
        for (;;) {
            mouse_poll();
        }
    }

    /* 11.3 渲染启动加载界面（静态部分 + 加载圈首帧） */
    draw_loading_screen();

    serial_puts("[lunar] loading screen rendered\r\n");

    /* 11.4 启动动画 3 秒：加载圈旋转 + CPU 秒数递增 */
    boot_animation(1800);

    wallpaper_prerender();

    /* 11.5 切换到登录界面 */
    draw_login_screen();

    serial_puts("[lunar] login screen rendered\r\n");

    /* 11.6 初始化 PS/2 控制器（键盘 + 鼠标），并把光标放到屏幕正中 */
    if (ps2_init()) {
        serial_puts("[lunar] ps/2 mouse ready\r\n");
    } else {
        serial_puts("[lunar] PS/2 mouse unavailable; checking absolute input\r\n");
    }
    if (vmmouse_init()) {
        serial_puts("[lunar] VMware absolute mouse enabled\r\n");
    }
    keyboard_led_update();
    serial_puts("[lunar] ps/2 keyboard polling enabled\r\n");

    cursor_place(g_width / 2, g_height / 2);
    input_blink_reset();

    /* 11.7 主循环：轮询 8042，处理鼠标移动、点击与键盘输入。
     *      这里不能用 hlt 挂起——内核没有安装 IDT，IF 关闭且无中断源，
     *      hlt 会让 CPU 永久停住，鼠标键盘就再也读不到数据了。
     *      因此只能忙轮询，这是无中断驱动下的必然选择。 */
    for (;;) {
        mouse_poll();
        desktop_network_poll();
        audio_beep_tick();
        input_blink_tick();
        desktop_clock_poll();
    }
}
