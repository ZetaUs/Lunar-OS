P = "kernel.c"
s = open(P, encoding="utf-8", newline="\n").read()

# 1) 引入光标资源
OLD = """/* logo 资源（由 tools/gen_logo.py 从 image/logo.png 生成，纯数据，无外部依赖） */
#include "logo.h\""""
NEW = """/* logo 资源（由 tools/gen_logo.py 从 image/logo.png 生成，纯数据，无外部依赖） */
#include "logo.h"

/* 鼠标光标资源（由 tools/gen_cursor.py 解析 aero_arrow.cur 生成，纯数据） */
#include "cursor.h\""""
assert OLD in s
s = s.replace(OLD, NEW)

# 2) 登录界面前加光标函数的前置声明
OLD2 = """/* -----------------------------------------------------------------------------
 * 10.7 登录界面（仿 Windows 11 登录页）"""
NEW2 = """/* 光标绘制定义在 10.8，这里先声明，供登录界面调用。 */
void cursor_draw(int x, int y);
void cursor_draw_at_hotspot(int hot_x, int hot_y);

/* -----------------------------------------------------------------------------
 * 10.7 登录界面（仿 Windows 11 登录页）"""
assert OLD2 in s
s = s.replace(OLD2, NEW2)

# 3) 登录界面末尾绘制光标
OLD3 = """    draw_string("build 20261129", 48, g_height - 28, COLOR_TEXT_MUTE, 1);
}"""
NEW3 = """    draw_string("build 20261129", 48, g_height - 28, COLOR_TEXT_MUTE, 1);

    /* 10.7.3.7 鼠标光标
     *        本系统没有 PS/2 鼠标驱动，光标是静态的；
     *        放在屏幕右下偏中位置，既不遮挡表单也符合真实使用时的停留习惯。 */
    cursor_draw_at_hotspot(g_width * 3 / 5, g_height * 3 / 5);
}"""
assert OLD3 in s
s = s.replace(OLD3, NEW3)

# 4) 新增 10.8 光标绘制小节，插在 11 之前
ANCHOR = """/* -----------------------------------------------------------------------------
 * 11. 内核主函数"""
CURSOR_SECTION = """/* -----------------------------------------------------------------------------
 * 10.8 鼠标光标绘制
 *      资源来自 cursor.h（由 tools/gen_cursor.py 解析 aero_arrow.cur 生成）。
 *
 *      编码格式：每行是一串游程段，每段 5 字节 (count, B, G, R, A)，
 *      count == 0 表示该行结束。A == 0 的段是透明区域，直接跳过。
 *      之所以按行 RLE 而不是存整张位图：箭头只占 32×32 中的 144 个像素，
 *      其余全透明，游程编码后整份资源只有 815 字节。
 *
 *      若要换尺寸或换光标，重新生成 cursor.h 即可，本函数无需改动：
 *          python tools/gen_cursor.py 48
 *          python tools/gen_cursor.py 32 "C:\\Windows\\Cursors\\aero_arrow_l.cur"
 * -------------------------------------------------------------------------- */

/* 10.8.1 在 (x, y) 处绘制光标左上角 */
void cursor_draw(int x, int y)
{
    int row;

    for (row = 0; row < CURSOR_SIZE; row++) {
        unsigned int p   = k_cursor_row_off[row];
        unsigned int end = k_cursor_row_off[row + 1];
        int          col = 0;

        while (p + 4 < end) {
            unsigned int count = k_cursor_rle[p + 0];
            unsigned int b     = k_cursor_rle[p + 1];
            unsigned int g     = k_cursor_rle[p + 2];
            unsigned int r     = k_cursor_rle[p + 3];
            unsigned int a     = k_cursor_rle[p + 4];
            unsigned int i;

            if (count == 0) {
                break;                      /* 行结束标记 */
            }

            if (a != 0) {
                uint32_t color = RGB(r, g, b);

                /* 完全不透明的段走 put_pixel，避免无谓的混合运算 */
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

            col += (int)count;
            p   += 5;
        }
    }
}

/* 10.8.2 按热点定位绘制
 *        调用者给出「希望热点落在哪个屏幕坐标」，本函数换算成左上角。
 *        aero_arrow 的热点是 (0,0)，即箭头尖端在左上角。 */
void cursor_draw_at_hotspot(int hot_x, int hot_y)
{
    cursor_draw(hot_x - CURSOR_HOT_X, hot_y - CURSOR_HOT_Y);
}

/* -----------------------------------------------------------------------------
 * 11. 内核主函数"""
assert ANCHOR in s
s = s.replace(ANCHOR, CURSOR_SECTION)

open(P, "w", encoding="utf-8", newline="\n").write(s)
print("OK")