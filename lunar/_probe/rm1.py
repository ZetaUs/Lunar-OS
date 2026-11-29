P = "kernel.c"
s = open(P, encoding="utf-8", newline="\n").read()

# 1) 删除登录界面的 PS/2 提示行
OLD = """    /* 10.7.3.5 底部提示：本系统无输入设备，明确告知仅静态展示 */
    draw_string_center("PS/2 mouse active: move to test the cursor",
                      cx, card_y + card_h + 78, COLOR_TEXT_MUTE, 1);

"""
assert OLD in s
s = s.replace(OLD, "")

# 2) 删除 CPU 秒数绘制与擦除两个函数（10.6.1 / 10.6.2）
start = s.index("/* 10.6.1 加载界面底部的 CPU 秒数")
end = s.index("/* 10.6.3 启动动画循环")
s = s[:start] + s[end:]

# 3) 删除前置声明
OLD2 = """static void draw_cpu_seconds(int sec);
static void erase_cpu_seconds(void);
"""
assert OLD2 in s
s = s.replace(OLD2, "")

# 4) 删除首帧绘制
OLD3 = """    /* 10.5.4 首帧加载圈与 CPU 秒数 */
    draw_spinner(g_spin_cx, g_spin_cy, g_spin_r, 0);
    draw_cpu_seconds(1);"""
NEW3 = """    /* 10.5.4 首帧加载圈 */
    draw_spinner(g_spin_cx, g_spin_cy, g_spin_r, 0);"""
assert OLD3 in s
s = s.replace(OLD3, NEW3)

# 5) 动画循环里删除秒数刷新逻辑
OLD4 = """    int frame   = 1;
    int elapsed = 0;
    int shown   = 1;
"""
NEW4 = """    int frame   = 1;
    int elapsed = 0;
"""
assert OLD4 in s
s = s.replace(OLD4, NEW4)

OLD5 = """        int margin = g_spin_r + DOT_RADIUS + 3;
        int bx     = g_spin_cx - margin;
        int by     = g_spin_cy - margin;
        int sec    = elapsed / 1000 + 1;
"""
NEW5 = """        int margin = g_spin_r + DOT_RADIUS + 3;
        int bx     = g_spin_cx - margin;
        int by     = g_spin_cy - margin;
"""
assert OLD5 in s
s = s.replace(OLD5, NEW5)

OLD6 = """        draw_spinner(g_spin_cx, g_spin_cy, g_spin_r, frame);

        if (sec != shown) {
            erase_cpu_seconds();
            draw_cpu_seconds(sec);"""
NEW6 = """        draw_spinner(g_spin_cx, g_spin_cy, g_spin_r, frame);

        if (0) {"""
assert OLD6 in s
s = s.replace(OLD6, NEW6)

open(P, "w", encoding="utf-8", newline="\n").write(s)
print("OK remove1")