#!/usr/bin/env python3
# =============================================================================
# Lunar 系统 —— Logo 资源生成工具
# -----------------------------------------------------------------------------
# 把 image/logo.png 转成内核可直接使用的紧凑 C 数组（写入 logo.h）。
#
# 编码思路（利用 logo 本身的视觉特征来压缩）：
#   1. logo 的着色部分是「纯垂直渐变」：同一行内所有不透明像素的 RGB 几乎一致，
#      颜色只随 y 变化（顶部黄绿 -> 中部金 -> 底部橙）。因此不需要存 256×256
#      的彩色位图，只需存 256 行、每行 3 字节的代表色（共 768 字节）。
#   2. 形状信息全部体现在 alpha 通道上，把 alpha 量化成 16 级（步长 17）后
#      做行内游程编码（RLE）：每行是一串 (游程长度, alpha) 字节对，
#      以 (0, 0) 作为行结束标记。量化后肉眼几乎无差别，体积却大幅缩小。
#
# 内核侧解码（见 kernel.c 的 draw_logo）：
#   逐行读取 alpha 游程 -> 取出该行代表色 -> 按 alpha 混合到帧缓冲。
#
# 用法：
#   python tools/gen_logo.py           # 读取 ../image/logo.png，写出 logo.h
# =============================================================================

import os
import sys

from PIL import Image

SIZE = 256              # 输出边长（像素），在 1920×1080 屏幕上约 1/4 高度
ALPHA_STEP = 16         # alpha 量化步长：16 级（0,16,32,...,255 附近）

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SRC_PNG = os.path.join(os.path.dirname(ROOT), "image", "logo.png")
OUT_H = os.path.join(ROOT, "logo.h")


def quantize_alpha(a):
    """把 0~255 的 alpha 量化到 16 级，并在 255 处对齐。"""
    q = (a // ALPHA_STEP) * ALPHA_STEP
    if a >= 250:
        q = 255
    return q


def row_color(px, size, y):
    """取第 y 行的代表色：按 alpha 加权平均所有可见像素。

    加权而不是简单平均，是为了让边缘半透明像素（其 RGB 常被白色背景污染）
    的影响变小，从而让代表色更贴近该行的真实主体颜色。
    """
    total = 0
    sr = sg = sb = 0
    base = y * size
    for x in range(size):
        p = px[base + x]
        a = p[3]
        if a > 100:
            total += a
            sr += p[0] * a
            sg += p[1] * a
            sb += p[2] * a
    if total == 0:
        return None
    return (sr // total, sg // total, sb // total)


def build():
    if not os.path.exists(SRC_PNG):
        sys.exit("找不到源图: " + SRC_PNG)

    im = Image.open(SRC_PNG).convert("RGBA")
    im = im.resize((SIZE, SIZE), Image.LANCZOS)
    px = list(im.get_flattened_data())

    # ---- 1. 逐行代表色（空行沿用上一行颜色，保证渐变连续） ----
    colors = []
    last = None
    for y in range(SIZE):
        c = row_color(px, SIZE, y)
        if c is None:
            c = last
        colors.append(c)
        last = c
    # 顶部若整行为空，则向下借用第一个有效颜色
    first = next((c for c in colors if c is not None), (210, 173, 8))
    colors = [c if c is not None else first for c in colors]

    # ---- 2. alpha 行内 RLE ----
    alpha_bytes = []
    for y in range(SIZE):
        base = y * SIZE
        x = 0
        while x < SIZE:
            a = quantize_alpha(px[base + x][3])
            run = 1
            while x + run < SIZE and run < 255:
                if quantize_alpha(px[base + x + run][3]) != a:
                    break
                run += 1
            alpha_bytes.append(run)
            alpha_bytes.append(a)
            x += run
        alpha_bytes.append(0)
        alpha_bytes.append(0)

    return colors, alpha_bytes


def fmt_bytes(data, per_line=16):
    """把字节列表格式化成 C 数组初始化列表，每行 per_line 个。"""
    lines = []
    for i in range(0, len(data), per_line):
        chunk = data[i:i + per_line]
        lines.append("    " + "".join("0x%02X," % b for b in chunk))
    return "\n".join(lines)


def fmt_colors(colors, per_line=8):
    """把行颜色表格式化成 3 字节一组的 C 数组。"""
    lines = []
    for i in range(0, len(colors), per_line):
        chunk = colors[i:i + per_line]
        lines.append("    " + "".join("0x%02X,0x%02X,0x%02X," % c for c in chunk))
    return "\n".join(lines)


def write_header(colors, alpha_bytes):
    text = """/* =============================================================================
 * Lunar 系统 —— Logo 资源数据（由 tools/gen_logo.py 自动生成，请勿手工修改）
 * -----------------------------------------------------------------------------
 * 源图：image/logo.png（2000×2000 RGBA，金色「众」字环形徽标）
 * 规格：%d×%d，alpha 量化为 %d 级
 *
 * 数据结构：
 *   g_logo_colors  —— %d 行代表色，每行 3 字节（R,G,B）。
 *                     logo 是纯垂直渐变，行内颜色几乎一致，因此只需按 y 取色。
 *   g_logo_alpha   —— alpha 行内游程编码。每行是一串 (游程长度, alpha) 字节对，
 *                     以 (0,0) 结束该行；共 %d 行。
 *
 * 解码方式见 kernel.c 中的 draw_logo()。
 * ============================================================================= */

#define LOGO_SIZE       %d
#define LOGO_ALPHA_LEN  %d

/* 逐行代表色（%d 组 × 3 字节） */
static const unsigned char g_logo_colors[LOGO_SIZE * 3] = {
%s
};

/* alpha 游程编码（每行以 (0,0) 结束） */
static const unsigned char g_logo_alpha[LOGO_ALPHA_LEN] = {
%s
};
""" % (
        SIZE, SIZE, 256 // ALPHA_STEP,
        SIZE,
        SIZE,
        SIZE,
        len(alpha_bytes),
        SIZE,
        fmt_colors(colors),
        fmt_bytes(alpha_bytes),
    )
    with open(OUT_H, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def verify(colors, alpha_bytes):
    """用生成的数据重建图像，并与原图比对，确认编码没有明显失真。"""
    import math

    ref = Image.open(SRC_PNG).convert("RGBA").resize((SIZE, SIZE), Image.LANCZOS)
    refpx = list(ref.get_flattened_data())

    out = Image.new("RGBA", (SIZE, SIZE))
    outpx = [(0, 0, 0, 0)] * (SIZE * SIZE)

    pos = 0
    for y in range(SIZE):
        c = colors[y]
        x = 0
        while pos + 1 < len(alpha_bytes):
            run = alpha_bytes[pos]
            a = alpha_bytes[pos + 1]
            pos += 2
            if run == 0:
                break
            for k in range(run):
                if x < SIZE:
                    outpx[y * SIZE + x] = (c[0], c[1], c[2], a)
                    x += 1

    out.putdata(outpx)

    se = 0
    n = 0
    for p, q in zip(refpx, outpx):
        if p[3] > 200:
            for ch in range(3):
                d = p[ch] - q[ch]
                se += d * d
                n += 1
        d = p[3] - q[3]
        se += d * d
        n += 1
    mse = se / n if n else 0
    psnr = 10 * math.log10(255 * 255 / mse) if mse > 0 else 99.0

    out.save(os.path.join(HERE, "logo_preview.png"))
    print("重建校验: MSE=%.2f  PSNR=%.2f dB" % (mse, psnr))
    print("预览图已写入: " + os.path.join(HERE, "logo_preview.png"))


def main():
    colors, alpha_bytes = build()
    write_header(colors, alpha_bytes)
    print("logo.h 生成完成: %s" % OUT_H)
    print("  行颜色表: %d 字节" % (len(colors) * 3))
    print("  alpha RLE: %d 字节" % len(alpha_bytes))
    print("  合计数据: %d 字节（约 %.1f KB）"
          % (len(colors) * 3 + len(alpha_bytes),
             (len(colors) * 3 + len(alpha_bytes)) / 1024.0))
    verify(colors, alpha_bytes)


if __name__ == "__main__":
    main()