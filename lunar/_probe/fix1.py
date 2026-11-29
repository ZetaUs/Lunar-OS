P = "kernel.c"
s = open(P, encoding="utf-8", newline="\n").read()

# 1) 密码框：半径改为 28（h=56 时的 h/2，完整胶囊），并收紧内边距
OLD = """/* 10.7.1 密码框
 *        一个圆角矩形边框 + 内部深色底 + 居中占位文字。
 *        占位文字用弱灰色，模仿 Windows 未聚焦时的提示样式。
 *
 *        圆角半径 60px。注意 fill_round_rect / draw_round_rect 内部会把半径
 *        夹到 h/2，所以输入框高度必须 >= 120 才能真正呈现 60px 圆角；
 *        高度 120 时半径正好等于 h/2，两端成为完整的半圆（胶囊形）。
 */
#define PWD_RADIUS 60
#define PWD_BORDER 2

static void draw_password_box(int x, int y, int w, int h, const char *hint)
{
    fill_round_rect(x, y, w, h, PWD_RADIUS, RGB(26, 30, 44));
    draw_round_rect_thick(x, y, w, h, PWD_RADIUS, PWD_BORDER, RGB(64, 70, 92));

    {
        int th = 16;
        int tx = x + 32;
        int ty = y + (h - th) / 2;

        draw_string(hint, tx, ty, COLOR_TEXT_MUTE, 1);
    }
}"""

NEW = """/* 10.7.1 密码框
 *        一个圆角矩形边框 + 内部深色底 + 居中占位文字。
 *        占位文字用弱灰色，模仿 Windows 未聚焦时的提示样式。
 *
 *        圆角半径 28px，高度 56px —— 半径正好等于 h/2，两端是完整的半圆，
 *        整体是一个细长的胶囊（pill）。
 *
 *        为什么不直接用 60px 半径：60px 要求高度 >= 120px，那样输入框会变成
 *        一个又高又胖的胶囊，与旁边的 120×34 按钮比例完全失衡。28px 在
 *        56px 高度上同样是「最大圆角」（h/2），视觉上更接近现代登录框。
 */
#define PWD_RADIUS 28
#define PWD_BORDER 2

static void draw_password_box(int x, int y, int w, int h, const char *hint)
{
    fill_round_rect(x, y, w, h, PWD_RADIUS, RGB(26, 30, 44));
    draw_round_rect_thick(x, y, w, h, PWD_RADIUS, PWD_BORDER, RGB(64, 70, 92));

    {
        int th = 16;
        int tx = x + 26;
        int ty = y + (h - th) / 2;

        draw_string(hint, tx, ty, COLOR_TEXT_MUTE, 1);
    }
}"""
assert OLD in s
s = s.replace(OLD, NEW)

# 2) 按钮改成同款胶囊（半径 = h/2 = 17），与输入框视觉统一
OLD2 = """static void draw_login_button(int x, int y, int w, int h, const char *label)
{
    fill_round_rect(x, y, w, h, 6, COLOR_BRAND);
    draw_string_center(label, x + w / 2, y + (h - 16) / 2, RGB(20, 22, 30), 1);
}"""
NEW2 = """static void draw_login_button(int x, int y, int w, int h, const char *label)
{
    fill_round_rect(x, y, w, h, h / 2, COLOR_BRAND);
    draw_string_center(label, x + w / 2, y + (h - 16) / 2, RGB(20, 22, 30), 1);
}"""
assert OLD2 in s
s = s.replace(OLD2, NEW2)

# 3) 高度 120 -> 56，间距同步收紧
OLD3 = """    card_h = 120;                       /* 必须 >= 2 × PWD_RADIUS，否则圆角被夹成 20px */"""
NEW3 = """    card_h = 56;                        /* = 2 × PWD_RADIUS，两端为完整半圆 */"""
assert OLD3 in s
s = s.replace(OLD3, NEW3)

OLD4 = """    /* 按钮靠右对齐密码框右边缘，宽 120，与密码框留 20px 间距 */
    draw_login_button(card_x + card_w - 120, card_y + card_h + 20,
                      120, 34, "Sign in");

    /* 注册热区：密码框 -> I-beam，按钮 -> 手形 */
    login_hotzones(card_x, card_y, card_w, card_h,
                   card_x + card_w - 120, card_y + card_h + 20, 120, 34);

    /* 10.7.3.5 底部提示：本系统无输入设备，明确告知仅静态展示 */
    draw_string_center("PS/2 mouse active: move to test the cursor",
                      cx, card_y + card_h + 84, COLOR_TEXT_MUTE, 1);"""
NEW4 = """    /* 按钮靠右对齐密码框右边缘，宽 120，与密码框留 16px 间距 */
    draw_login_button(card_x + card_w - 120, card_y + card_h + 16,
                      120, 34, "Sign in");

    /* 注册热区：密码框 -> I-beam，按钮 -> 手形 */
    login_hotzones(card_x, card_y, card_w, card_h,
                   card_x + card_w - 120, card_y + card_h + 16, 120, 34);

    /* 10.7.3.5 底部提示：本系统无输入设备，明确告知仅静态展示 */
    draw_string_center("PS/2 mouse active: move to test the cursor",
                      cx, card_y + card_h + 78, COLOR_TEXT_MUTE, 1);"""
assert OLD4 in s
s = s.replace(OLD4, NEW4)

open(P, "w", encoding="utf-8", newline="\n").write(s)
print("OK fix")