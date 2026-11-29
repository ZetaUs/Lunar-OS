P = "kernel.c"
s = open(P, encoding="utf-8", newline="\n").read()

# 在 10.9.8 之前插入热区状态与检测函数
OLD = """/* 10.9.8 还原光标覆盖处的背景 */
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
}"""

NEW = """/* 10.9.8 登录界面热区（用于切换光标形状）
 *        与 draw_login_screen 中的布局保持一致：
 *          密码框 -> I-beam
 *          登录按钮 -> 手形
 *          其他区域 -> 普通箭头
 */
static int g_pwd_x, g_pwd_y, g_pwd_w, g_pwd_h;
static int g_btn_x, g_btn_y, g_btn_w, g_btn_h;

static void login_hotzones(int pwd_x, int pwd_y, int pwd_w, int pwd_h,
                           int btn_x, int btn_y, int btn_w, int btn_h)
{
    g_pwd_x = pwd_x; g_pwd_y = pwd_y; g_pwd_w = pwd_w; g_pwd_h = pwd_h;
    g_btn_x = btn_x; g_btn_y = btn_y; g_btn_w = btn_w; g_btn_h = btn_h;
}

static int inside(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

/* 10.9.9 根据光标热点所在区域选择光标形状 */
static int cursor_pick_id(int x, int y)
{
    if (inside(x, y, g_pwd_x, g_pwd_y, g_pwd_w, g_pwd_h)) {
        return CURSOR_IBEAM;
    }
    if (inside(x, y, g_btn_x, g_btn_y, g_btn_w, g_btn_h)) {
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
    int                col;

    for (row = 0; row < cd->size; row++) {
        for (col = 0; col < cd->size; col++) {
            put_pixel(bx + col, by + row,
                      g_cur_under[row * CURSOR_SIZE + col]);
        }
    }
}"""
assert OLD in s
s = s.replace(OLD, NEW)

# capture 用描述符热点
OLD2 = """static void cursor_capture(void)
{
    int bx  = g_cur_x - CURSOR_HOT_X;
    int by  = g_cur_y - CURSOR_HOT_Y;
    int row;
    int col;"""
NEW2 = """static void cursor_capture(void)
{
    const cursor_desc *cd  = cursor_current();
    int                bx  = g_cur_x - cd->hot_x;
    int                by  = g_cur_y - cd->hot_y;
    int                row;
    int                col;"""
assert OLD2 in s
s = s.replace(OLD2, NEW2)

# place：先按位置选形状
OLD3 = """/* 10.9.10 在指定热点位置首次放置光标（屏幕刚重绘完时调用） */
static void cursor_place(int x, int y)
{
    g_cur_x = x;
    g_cur_y = y;

    cursor_capture();
    cursor_draw_at_hotspot(g_cur_x, g_cur_y);
}"""
NEW3 = """/* 10.9.11 在指定热点位置首次放置光标（屏幕刚重绘完时调用） */
static void cursor_place(int x, int y)
{
    g_cur_x = x;
    g_cur_y = y;
    g_cursor_id = cursor_pick_id(x, y);

    cursor_capture();
    cursor_draw_at_hotspot(g_cur_x, g_cur_y);
}"""
assert OLD3 in s
s = s.replace(OLD3, NEW3)

# move：换形状时先还原旧形状覆盖区
OLD4 = """/* 10.9.11 按位移移动光标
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
}"""
NEW4 = """/* 10.9.12 按位移移动光标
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

    cursor_restore();               /* 用旧形状、旧坐标擦除 */

    g_cur_x     = nx;
    g_cur_y     = ny;
    g_cursor_id = new_id;

    cursor_capture();               /* 用新形状、新坐标快照 */
    cursor_draw_at_hotspot(g_cur_x, g_cur_y);
}"""
assert OLD4 in s
s = s.replace(OLD4, NEW4)

s = s.replace("/* 10.9.12 轮询鼠标并处理数据包", "/* 10.9.13 轮询鼠标并处理数据包")

open(P, "w", encoding="utf-8", newline="\n").write(s)
print("OK 10.9")