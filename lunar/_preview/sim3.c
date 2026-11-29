#include <stdio.h>
#include "../kernel.c"

static unsigned char buf[1920 * 1080 * 4];

int main(void)
{
    g_fb = (uint32_t *)buf;
    g_width = 1920; g_height = 1080; g_pitch = 1920; g_bpp = 32;

    draw_login_screen();

    FILE *fp = fopen("s_login.bin", "wb");
    fwrite(buf, 1, sizeof(buf), fp);
    fclose(fp);

    printf("CURSOR_SIZE=%d hot=(%d,%d) row_off_last=%d rle_len=%d\n",
           CURSOR_SIZE, CURSOR_HOT_X, CURSOR_HOT_Y,
           k_cursor_row_off[CURSOR_SIZE], (int)sizeof(k_cursor_rle));
    return 0;
}