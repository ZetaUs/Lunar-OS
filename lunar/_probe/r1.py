P = "kernel.c"
s = open(P, encoding="utf-8", newline="\n").read()

# ---------- 1) 替换 7.7 圆角内缩为整数×2 精确算法 + 新增 round_span ----------
OLD_START = """/* 7.7 圆角矩形单行内缩量
 *     对高度为 h、圆角为 radius 的矩形，第 i 行左右各需向内缩进多少像素。
 *     圆角区按圆的方程 x = sqrt(r^2 - dy^2) 计算，中间直边区不缩进。
 */
static int round_rect_inset(int i, int h, int radius)
{
    int dy;

    if (radius <= 0) {
        return 0;
    }
    if (i < radius) {
        dy = radius - 1 - i;                    /* 上方圆角区 */
    } else if (i >= h - radius) {
        dy = i - (h - radius);                  /* 下方圆角区 */
    } else {
        return 0;                               /* 中间直边区 */
    }
    return radius - (int)isqrt((uint32_t)(radius * radius - dy * dy));
}"""

NEW_START = """/* 7.7 圆角矩形单行跨度
 *     对高 h、圆角 radius 的矩形，算出第 j 行有效像素的起始内缩 ox 与宽度 ow。
 *
 *     算法要点：把像素坐标放大 2 倍做整数运算（圆心落在像素格边界上），
 *     用 a*a + b*b <= 4*r*r 判断是否在圆内，全程无浮点、无开方舍入误差，
 *     因此圆角边缘比 isqrt 版本更平滑。
 *
 *       j < r        ：上方圆角区，b = 2*j + 1 - 2*r
 *       j >= h - r   ：下方圆角区，b = 2*(j - (h - r)) + 1
 *       其余          ：直边区，不缩进
 *
 *     返回 0 表示该行完全在圆角之外（无有效像素），调用者应跳过。
 */
static int round_span(int j, int w, int h, int r, int *ox, int *ow)
{
    int inset = 0;
    int b;
    int rr;
    int lo;

    if (r < 1) {
        *ox = 0;
        *ow = w;
        return 1;
    }
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r < 1) {
        *ox = 0;
        *ow = w;
        return 1;
    }

    if (j < r || j >= h - r) {
        b = (j < r) ? (2 * j + 1 - 2 * r) : (2 * (j - (h - r)) + 1);
        rr = 4 * r * r - b * b;
        if (rr < 0) {
            return 0;
        }

        /* 从左端逐列试探，找到第一个落在圆内的列 */
        lo = 0;
        while (lo < r) {
            int a = 2 * lo + 1 - 2 * r;
            if (a * a <= rr) {
                break;
            }
            lo++;
        }
        inset = lo;
    }

    if (inset >= w) {
        return 0;
    }
    *ox = inset;
    *ow = w - 2 * inset;
    return 1;
}"""

assert OLD_START in s
s = s.replace(OLD_START, NEW_START)

# ---------- 2) fill_round_rect 改用 round_span ----------
OLD_FILL = """/* 7.8 圆角矩形填充
 *     思路：逐行计算该行左右需要收缩的像素数（圆角区域按圆的方程计算），
 *     中间部分整行填充，两端收进，即可得到平滑圆角。
 */
void fill_round_rect(int x, int y, int w, int h, int radius, uint32_t color)
{
    int i;

    if (radius <= 0) {
        fill_rect(x, y, w, h, color);
        return;
    }
    if (radius > w / 2) radius = w / 2;
    if (radius > h / 2) radius = h / 2;

    for (i = 0; i < h; i++) {
        int inset = round_rect_inset(i, h, radius);

        fill_rect(x + inset, y + i, w - 2 * inset, 1, color);
    }
}"""

NEW_FILL = """/* 7.8 圆角矩形填充
 *     逐行取该行有效跨度，整段水平填充，即可得到平滑圆角。
 */
void fill_round_rect(int x, int y, int w, int h, int radius, uint32_t color)
{
    int j;

    if (radius <= 0) {
        fill_rect(x, y, w, h, color);
        return;
    }

    for (j = 0; j < h; j++) {
        int ox;
        int ow;

        if (!round_span(j, w, h, radius, &ox, &ow)) {
            continue;
        }
        fill_rect(x + ox, y + j, ow, 1, color);
    }
}"""

assert OLD_FILL in s
s = s.replace(OLD_FILL, NEW_FILL)

# ---------- 3) fill_round_rect_alpha 改用 round_span ----------
OLD_ALPHA = """/* 7.9 半透明圆角矩形填充（阴影） */
void fill_round_rect_alpha(int x, int y, int w, int h, int radius, uint32_t color, uint32_t alpha)
{
    int i;

    if (radius <= 0) {
        fill_rect_alpha(x, y, w, h, color, alpha);
        return;
    }
    if (radius > w / 2) radius = w / 2;
    if (radius > h / 2) radius = h / 2;

    for (i = 0; i < h; i++) {
        int inset = round_rect_inset(i, h, radius);

        fill_rect_alpha(x + inset, y + i, w - 2 * inset, 1, color, alpha);
    }
}"""

NEW_ALPHA = """/* 7.9 半透明圆角矩形填充（阴影） */
void fill_round_rect_alpha(int x, int y, int w, int h, int radius, uint32_t color, uint32_t alpha)
{
    int j;

    if (radius <= 0) {
        fill_rect_alpha(x, y, w, h, color, alpha);
        return;
    }

    for (j = 0; j < h; j++) {
        int ox;
        int ow;

        if (!round_span(j, w, h, radius, &ox, &ow)) {
            continue;
        }
        fill_rect_alpha(x + ox, y + j, ow, 1, color, alpha);
    }
}"""

assert OLD_ALPHA in s
s = s.replace(OLD_ALPHA, NEW_ALPHA)

open(P, "w", encoding="utf-8", newline="\n").write(s)
print("OK step1-3")