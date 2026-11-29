P = "kernel.c"
s = open(P, encoding="utf-8", newline="\n").read()

# draw_login_screen 声明前置 + 热区注册
OLD = """/* 10.7.3 登录界面整体布局 */
static void draw_login_screen(void)
{"""
NEW = """/* 热区注册（定义在 10.9，这里先声明） */
static void login_hotzones(int pwd_x, int pwd_y, int pwd_w, int pwd_h,
                           int btn_x, int btn_y, int btn_w, int btn_h);

/* 10.7.3 登录界面整体布局 */
static void draw_login_screen(void)
{"""
assert OLD in s
s = s.replace(OLD, NEW)

OLD2 = """    draw_password_box(card_x, card_y, card_w, card_h, "Password");

    /* 按钮靠右对齐密码框右边缘，宽 120，与密码框留 16px 间距 */
    draw_login_button(card_x + card_w - 120, card_y + card_h + 18,
                      120, 34, "Sign in");"""
NEW2 = """    draw_password_box(card_x, card_y, card_w, card_h, "Password");

    /* 按钮靠右对齐密码框右边缘，宽 120，与密码框留 16px 间距 */
    draw_login_button(card_x + card_w - 120, card_y + card_h + 18,
                      120, 34, "Sign in");

    /* 注册热区：密码框 -> I-beam，按钮 -> 手形 */
    login_hotzones(card_x, card_y, card_w, card_h,
                   card_x + card_w - 120, card_y + card_h + 18, 120, 34);"""
assert OLD2 in s
s = s.replace(OLD2, NEW2)

open(P, "w", encoding="utf-8", newline="\n").write(s)
print("OK hotzones")