P = "kernel.c"
s = open(P, encoding="utf-8", newline="\n").read()

start = s.index("/* 7.10 圆角矩形描边")
end = s.index("/* -----------------------------------------------------------------------------\n * 8. 8×16 ASCII 位图字体")

NEW = """/* 7.10 圆角矩形描边（支持任意厚度，不填充内部）
 *      做法：每行同时算出「外轮廓」与「内轮廓（整体内缩 t 像素）」的跨度，
 *      两者之差就是该行左右两条边框的宽度。
 *
 *      首行/末行外轮廓宽度为 0 时，说明整行都属于边框，直接整行填满。
 *      内轮廓宽度 <= 0 的极端情况（矩形太薄）也退化为整行填满。
 */
void draw_round_rect_thick(int x, int y, int w, int h, int radius,
                           int thickness, uint32_t color)
{
    int j;
    int iw;
    int ih;
    int ir;

    if (thickness < 1) {
        thickness = 1;
    }
    if (radius <= 0) {
        /* 直角矩形：四条边直接画 */
        fill_rect(x, y, w, thickness, color);
        fill_rect(x, y + h - thickness, w, thickness, color);
        fill_rect(x, y, thickness, h, color);
        fill_rect(x + w - thickness, y, thickness, h, color);
        return;
    }
    if (w < 2 * thickness || h < 2 * thickness) {
        fill_rect(x, y, w, h, color);
        return;
    }

    iw = w - 2 * thickness;
    ih = h - 2 * thickness;
    ir = radius - thickness;
    if (ir < 0) {
        ir = 0;
    }

    for (j = 0; j < h; j++) {
        int ox;
        int ow;

        if (!round_span(j, w, h, radius, &ox, &ow)) {
            continue;
        }

        /* 只有处于内矩形纵向范围内，才可能「挖空」中间 */
        if (iw > 0 && ih > 0 && j >= thickness && j < h - thickness) {
            int ix;
            int iwv;

            if (round_span(j - thickness, iw, ih, ir, &ix, &iwv)) {
                int left  = thickness + ix - ox;
                int right = ox + ow - thickness - ix - iwv;

                if (left > 0 && right > 0) {
                    fill_rect(x + ox, y + j, left, 1, color);
                    fill_rect(x + ox + ow - right, y + j, right, 1, color);
                    continue;
                }
            }
        }

        fill_rect(x + ox, y + j, ow, 1, color);
    }
}

/* 7.11 圆角矩形描边（1 像素，兼容旧调用） */
void draw_round_rect(int x, int y, int w, int h, int radius, uint32_t color)
{
    draw_round_rect_thick(x, y, w, h, radius, 1, color);
}

"""
s = s[:start] + NEW + s[end:]

open(P, "w", encoding="utf-8", newline="\n").write(s)
print("OK 7.10")