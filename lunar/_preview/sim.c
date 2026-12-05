/* 宿主机预览程序：直接复用 kernel.c 的绘制代码，把 1920x1080 画面导出为原始 BGRA。
 * 用法：sim.exe <screen>
 *   load    加载界面（第 3 秒状态）
 *   login   登录界面 + 光标居中（默认箭头，密码框未聚焦）
 *   move    登录界面 + 光标移动后
 *   ibeam   登录界面 + 光标悬停在密码框（应显示 I-beam）
 *   hand    登录界面 + 光标悬停在登录按钮（应显示手形）
 *   focus   登录界面 + 密码框已聚焦（品牌色边框 + 插入点光标）
 *   typed   登录界面 + 已输入密码（掩码 * + 插入点光标）
 *   wrong   登录界面 + 密码错误（框下方红色提示行）
 *   ok      登录界面 + 密码正确（无提示行）
 *   keyboard 登录界面 + 屏幕键盘窗口已打开
 * 仅用于开发期目视验证 UI 布局，不属于内核本体。 */
#define LUNAR_HOST_PREVIEW 1
#include <stdio.h>
#include <string.h>
#include "../kernel.c"

static unsigned char g_buffer[1920 * 1080 * 4];

static void save(const char *name)
{
    FILE *fp = fopen(name, "wb");
    fwrite(g_buffer, 1, sizeof(g_buffer), fp);
    fclose(fp);
    printf("saved: %s\n", name);
}

static void report(const char *tag)
{
    const cursor_desc *cd = cursor_current();

    printf("%s: cursor=%d (%dx%d hot=%d,%d mono=%d) at (%d,%d)\n",
           tag, g_cursor_id, cd->size, cd->size, cd->hot_x, cd->hot_y,
           cd->mono, g_cur_x, g_cur_y);
}

int main(int argc, char **argv)
{
    const char *screen = (argc > 1) ? argv[1] : "login";

    g_fb     = (uint32_t *)g_buffer;
    g_width  = 1920;
    g_height = 1080;
    g_pitch  = 1920;
    g_bpp    = 32;

    if (strcmp(screen, "load") == 0) {
        draw_loading_screen();

        /* 复刻 boot_animation 跑到第 3 秒时的画面状态 */
        int margin = g_spin_r + DOT_RADIUS + 3;
        int bx = g_spin_cx - margin;
        int by = g_spin_cy - margin;

        background_rect(bx, by, margin * 2, margin * 2);
        glow_rect(bx, by, margin * 2, margin * 2, g_glow_cx, g_glow_cy, g_glow_r);
        draw_spinner(g_spin_cx, g_spin_cy, g_spin_r, 9);

        save("out_load.bin");
        printf("spin=(%d,%d) r=%d\n", g_spin_cx, g_spin_cy, g_spin_r);
    } else if (strcmp(screen, "move") == 0) {
        draw_login_screen();
        cursor_place(g_width / 2, g_height / 2);
        cursor_move(220, 120);
        save("out_move.bin");
        report("move");
    } else if (strcmp(screen, "ibeam") == 0) {
        draw_login_screen();
        cursor_place(g_pwd_x + g_pwd_w / 2, g_pwd_y + g_pwd_h / 2);
        save("out_ibeam.bin");
        report("ibeam");
    } else if (strcmp(screen, "hand") == 0) {
        draw_login_screen();
        cursor_place(g_btn_x + g_btn_w / 2, g_btn_y + g_btn_h / 2);
        save("out_hand.bin");
        report("hand");
    } else if (strcmp(screen, "focus") == 0) {
        draw_login_screen();
        login_click(g_pwd_x + g_pwd_w / 2, g_pwd_y + g_pwd_h / 2);
        cursor_place(g_pwd_x + g_pwd_w / 2, g_pwd_y + g_pwd_h / 2);
        save("out_focus.bin");
        printf("focus=%d len=%d caret=(%d,%d)\n",
               g_pwd_focus, g_pwd_len, caret_x(), caret_y());
    } else if (strcmp(screen, "typed") == 0) {
        draw_login_screen();
        login_click(g_pwd_x + g_pwd_w / 2, g_pwd_y + g_pwd_h / 2);
        keyboard_handle(0x23);          /* h */
        keyboard_handle(0x12);          /* e */
        keyboard_handle(0x26);          /* l */
        keyboard_handle(0x26);          /* l */
        keyboard_handle(0x18);          /* o */
        keyboard_handle(0x2A);          /* Shift 按下 */
        keyboard_handle(0x23);          /* H */
        keyboard_handle(0xAA);          /* Shift 抬起 */
        cursor_place(g_pwd_x + g_pwd_w / 2, g_pwd_y + g_pwd_h / 2);
        save("out_typed.bin");
        printf("focus=%d len=%d caret=(%d,%d)\n",
               g_pwd_focus, g_pwd_len, caret_x(), caret_y());
    } else if (strcmp(screen, "wrong") == 0) {
        draw_login_screen();
        login_click(g_pwd_x + g_pwd_w / 2, g_pwd_y + g_pwd_h / 2);
        keyboard_handle(0x02);          /* 1 */
        keyboard_handle(0x03);          /* 2 */
        keyboard_handle(0x04);          /* 3 */
        keyboard_handle(0x05);          /* 4 */
        keyboard_handle(0x06);          /* 5 -> 多打一位，必然不匹配 */
        login_submit();
        cursor_place(g_pwd_x + g_pwd_w / 2, g_pwd_y + g_pwd_h / 2);
        save("out_wrong.bin");
        printf("error=%d len=%d verify=%d\n",
               g_login_error, g_pwd_len, password_verify());
    } else if (strcmp(screen, "ok") == 0) {
        draw_login_screen();
        login_click(g_pwd_x + g_pwd_w / 2, g_pwd_y + g_pwd_h / 2);
        keyboard_handle(0x02);          /* 1 */
        keyboard_handle(0x03);          /* 2 */
        keyboard_handle(0x04);          /* 3 */
        keyboard_handle(0x05);          /* 4 */
        login_submit();
        cursor_place(g_pwd_x + g_pwd_w / 2, g_pwd_y + g_pwd_h / 2);
        save("out_ok.bin");
        printf("error=%d len=%d verify=%d\n",
               g_login_error, g_pwd_len, password_verify());
    } else if (strcmp(screen, "keyboard") == 0) {
        draw_login_screen();
        keyboard_window_open();
        cursor_place(g_width / 2, g_height / 2);
        save("out_keyboard.bin");
        report("keyboard");
    } else {
        draw_login_screen();
        cursor_place(g_width / 2, g_height / 2);
        save("out_login.bin");
        report("login");
    }

    return 0;
}