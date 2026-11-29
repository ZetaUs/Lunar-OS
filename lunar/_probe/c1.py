P = "kernel.c"
s = open(P, encoding="utf-8", newline="\n").read()

# 1) include 换成 cursors.h
OLD = """/* 鼠标光标资源（由 tools/gen_cursor.py 解析 aero_arrow.cur 生成，纯数据） */
#include "cursor.h\""""
NEW = """/* 鼠标光标资源（由 tools/gen_cursor.py 解析 Windows 光标生成，纯数据）
 * 含三种光标：CURSOR_ARROW（普通箭头）、CURSOR_IBEAM（输入框竖线）、
 * CURSOR_HAND（链接/按钮手形） */
#include "cursors.h\""""
assert OLD in s
s = s.replace(OLD, NEW)

# 2) 替换 10.8 整节
start = s.index("/* -----------------------------------------------------------------------------\n * 10.8 鼠标光标绘制")
end = s.index("/* -----------------------------------------------------------------------------\n * 10.9 PS/2 鼠标驱动与动态光标")
NEW_SEC = """/* -----------------------------------------------------------------------------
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

"""
s = s[:start] + NEW_SEC + s[end:]

open(P, "w", encoding="utf-8", newline="\n").write(s)
print("OK 10.8")