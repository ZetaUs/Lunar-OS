P = "kernel.c"
s = open(P, encoding="utf-8", newline="\n").read()

# 1) 登录界面不再自己画光标（改由 kmain 放置动态光标）
OLD = """    /* 10.7.3.7 鼠标光标
     *        本系统没有 PS/2 鼠标驱动，光标是静态的；
     *        放在屏幕右下偏中位置，既不遮挡表单也符合真实使用时的停留习惯。 */
    cursor_draw_at_hotspot(g_width * 3 / 5, g_height * 3 / 5);
}"""
NEW = """    /* 光标由 kmain 在初始化鼠标后单独放置，本函数只负责静态画面 */
}"""
assert OLD in s
s = s.replace(OLD, NEW)

# 2) 底部提示文字更新（现在确实有鼠标了）
OLD = """    draw_string_center("No input device: this screen is static",
                      cx, card_y + card_h + 78, COLOR_TEXT_MUTE, 1);"""
NEW = """    draw_string_center("PS/2 mouse active: move to test the cursor",
                      cx, card_y + card_h + 78, COLOR_TEXT_MUTE, 1);"""
assert OLD in s
s = s.replace(OLD, NEW)

# 3) 去掉 10.7 处的光标前置声明（登录界面已不再调用）
OLD = """/* 光标绘制定义在 10.8，这里先声明，供登录界面调用。 */
void cursor_draw(int x, int y);
void cursor_draw_at_hotspot(int hot_x, int hot_y);

"""
NEW = ""
assert OLD in s
s = s.replace(OLD, NEW)

open(P, "w", encoding="utf-8", newline="\n").write(s)
print("OK step1")