P = "kernel.c"
s = open(P, encoding="utf-8", newline="\n").read()

ANCHOR = """/* -----------------------------------------------------------------------------
 * 11. 内核主函数"""

SECTION = """/* -----------------------------------------------------------------------------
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
static uint32_t g_cur_under[CURSOR_SIZE * CURSOR_SIZE];  /* 光标下方背景快照 */

static uint8_t  g_mouse_packet[3];    /* 正在拼装的鼠标数据包 */
static int      g_mouse_len;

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

/* 10.9.7 初始化 8042 控制器并启用鼠标
 *        返回值：1 表示鼠标可用，0 表示无鼠标或初始化失败。
 */
static int mouse_init(void)
{
    uint8_t dummy;
    int i;

    ps2_cmd(0xAD);              /* 禁用键盘接口 */
    ps2_cmd(0xA7);              /* 禁用第二 PS/2 端口 */

    /* 清空残留的输出缓冲，否则后续 ACK 会读到旧数据 */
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

/* 10.9.8 还原光标覆盖处的背景 */
static void cursor_restore(void)
{
    int bx  = g_cur_x - CURSOR_HOT_X;
    int by  = g_cur_y - CURSOR_HOT_Y;
    int row;
    int col;

    for (row = 0; row < CURSOR_SIZE; row++) {
        for (col = 0; col < CURSOR_SIZE; col++) {
            put_pixel(bx + col, by + row,
                      g_cur_under[row * CURSOR_SIZE + col]);
        }
    }
}

/* 10.9.9 保存光标覆盖处的背景
 *        越界像素记为 0，还原时 put_pixel 会自动裁剪，
 *        因此不会把屏幕外的数据写进帧缓冲。
 */
static void cursor_capture(void)
{
    int bx  = g_cur_x - CURSOR_HOT_X;
    int by  = g_cur_y - CURSOR_HOT_Y;
    int row;
    int col;

    for (row = 0; row < CURSOR_SIZE; row++) {
        for (col = 0; col < CURSOR_SIZE; col++) {
            int      px = bx + col;
            int      py = by + row;
            uint32_t c  = 0;

            if (px >= 0 && py >= 0 && px < g_width && py < g_height) {
                c = g_fb[(size_t)py * (size_t)g_pitch + (size_t)px];
            }
            g_cur_under[row * CURSOR_SIZE + col] = c;
        }
    }
}

/* 10.9.10 在指定热点位置首次放置光标（屏幕刚重绘完时调用） */
static void cursor_place(int x, int y)
{
    g_cur_x = x;
    g_cur_y = y;

    cursor_capture();
    cursor_draw_at_hotspot(g_cur_x, g_cur_y);
}

/* 10.9.11 按位移移动光标
 *         顺序：还原旧位置背景 -> 更新坐标 -> 保存新位置背景 -> 重画。
 *         热点限制在屏幕内，避免箭头完全移出画面后无法找回。
 */
static void cursor_move(int dx, int dy)
{
    int nx = g_cur_x + dx;
    int ny = g_cur_y + dy;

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
    if (nx == g_cur_x && ny == g_cur_y) {
        return;
    }

    cursor_restore();

    g_cur_x = nx;
    g_cur_y = ny;

    cursor_capture();
    cursor_draw_at_hotspot(g_cur_x, g_cur_y);
}

/* 10.9.12 轮询鼠标并处理数据包
 *         每次最多处理 32 字节，避免单次调用占用过长时间。
 *         键盘数据（状态端口 bit5 为 0）直接丢弃——本系统没有键盘驱动。
 */
static void mouse_poll(void)
{
    int guard;

    for (guard = 0; guard < 32; guard++) {
        uint8_t status = inb(PS2_STATUS);
        uint8_t data;

        if ((status & 0x01) == 0) {
            return;                         /* 输出缓冲空，本次轮询结束 */
        }

        data = inb(PS2_DATA);

        if ((status & 0x20) == 0) {
            continue;                       /* 键盘数据，丢弃 */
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

            /* PS/2 的 Y 正方向是「向上」，屏幕坐标是「向下」，所以取反 */
            if (dx != 0 || dy != 0) {
                cursor_move(dx, -dy);
            }
        }
    }
}

/* -----------------------------------------------------------------------------
 * 11. 内核主函数"""

assert ANCHOR in s
s = s.replace(ANCHOR, SECTION)

# kmain：初始化鼠标 + 居中放置光标 + 轮询循环
OLD = """    /* 11.5 切换到登录界面，之后停在这里（无键盘驱动，不做交互） */
    draw_login_screen();

    serial_puts("[lunar] login screen rendered, halted\\r\\n");

    /* 11.6 内核任务结束，挂起 CPU。
     *      不能用 hlt 之外的死循环空转，否则在真实硬件上白耗电；
     *      但 hlt 需要 IF 或至少不会让 QEMU 卡住，这里用 hlt 循环最稳妥。 */
    for (;;) {
        __asm__ volatile ("hlt");
    }
}"""
NEW = """    /* 11.5 切换到登录界面 */
    draw_login_screen();

    serial_puts("[lunar] login screen rendered\\r\\n");

    /* 11.6 初始化 PS/2 鼠标，并把光标放到屏幕正中 */
    if (mouse_init()) {
        serial_puts("[lunar] ps/2 mouse ready\\r\\n");
    } else {
        serial_puts("[lunar] ps/2 mouse not available, cursor static\\r\\n");
    }

    cursor_place(g_width / 2, g_height / 2);

    /* 11.7 主循环：轮询鼠标，移动光标。
     *      这里不能用 hlt 挂起——内核没有安装 IDT，IF 关闭且无中断源，
     *      hlt 会让 CPU 永久停住，鼠标就再也读不到数据了。
     *      因此只能忙轮询，这是无中断驱动下的必然选择。 */
    for (;;) {
        mouse_poll();
    }
}"""
assert OLD in s
s = s.replace(OLD, NEW)

open(P, "w", encoding="utf-8", newline="\n").write(s)
print("OK mouse")