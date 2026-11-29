/* 宿主机预览程序：直接复用 kernel.c 的绘制代码，把 1920x1080 画面导出为 BMP。
 * 仅用于开发期目视验证 UI 布局，不属于内核本体。 */
#include <stdio.h>
#include <stdlib.h>
#include "../kernel.c"

static unsigned char g_buffer[1920 * 1080 * 4];

int main(void)
{
    FILE *fp;
    unsigned char header[54];
    int x, y;
    int i;

    g_fb     = (uint32_t *)g_buffer;
    g_width  = 1920;
    g_height = 1080;
    g_pitch  = 1920;
    g_bpp    = 32;

    draw_loading_screen();

    for (i = 0; i < 54; i++) {
        header[i] = 0;
    }
    {
        unsigned int file_size = 54 + 1920 * 1080 * 3;
        unsigned int off = 54;
        unsigned int dib = 40;
        unsigned int w = 1920, h = 1080;
        unsigned short planes = 1, bpp = 24;

        header[0] = 'B';
        header[1] = 'M';
        *(unsigned int *)&header[2]  = file_size;
        *(unsigned int *)&header[10] = off;
        *(unsigned int *)&header[14] = dib;
        *(unsigned int *)&header[18] = w;
        *(unsigned int *)&header[22] = h;
        *(unsigned short *)&header[26] = planes;
        *(unsigned short *)&header[28] = bpp;
    }

    fp = fopen("preview.bmp", "wb");
    if (!fp) {
        return 1;
    }
    fwrite(header, 1, 54, fp);
    for (y = 1080 - 1; y >= 0; y--) {
        for (x = 0; x < 1920; x++) {
            uint32_t c = g_fb[(size_t)y * 1920 + x];
            unsigned char bgr[3];
            bgr[0] = (unsigned char)(c & 0xFF);
            bgr[1] = (unsigned char)((c >> 8) & 0xFF);
            bgr[2] = (unsigned char)((c >> 16) & 0xFF);
            fwrite(bgr, 1, 3, fp);
        }
    }
    fclose(fp);
    return 0;
}