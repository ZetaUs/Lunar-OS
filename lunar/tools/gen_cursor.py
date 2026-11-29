#!/usr/bin/env python3
# =============================================================================
# Lunar 系统 —— 鼠标光标资源生成工具
# -----------------------------------------------------------------------------
# 把 Windows 的 .cur 光标文件转成内核可直接使用的紧凑 C 数组（写入 cursors.h）。
#
# .cur 结构（与 .ico 几乎相同，只是目录项多出热点字段）：
#   1. ICONDIR：reserved(2) + type(2，2 表示光标) + count(2)
#   2. 每个图像一条 ICONDIRENTRY(16 字节)：
#        width(1) height(1) colorcount(1) reserved(1)
#        hotspot_x(2) hotspot_y(2) bytesInRes(4) imageOffset(4)
#        width/height 为 0 时表示 256
#   3. 图像数据是 BMP（不含 14 字节文件头），高度为正表示 bottom-up。
#
# 两种像素格式都要支持：
#   32bpp：BGRA，alpha 通道直接可用。
#   1bpp ：调色板 + AND 掩码。经典 Windows 光标的合成规则是
#            AND=1,XOR=0 -> 屏幕不变（透明）
#            AND=1,XOR=1 -> 屏幕反色
#            AND=0,XOR=0 -> 黑色
#            AND=0,XOR=1 -> 白色
#          由于本系统 UI 全为深色，纯黑光标会看不见，因此把「黑/白」
#          都编码成 a=1（自适应前景：暗背景画白、亮背景画黑），
#          「反色」编码成 a=2，由内核绘制时按背景亮度决定实际颜色。
#
# 编码格式（每个光标各自一套）：
#   每行是一串游程段，每段 5 字节 (count, B, G, R, A)，count == 0 表示行结束。
#   A 的含义由 desc.mono 决定：
#    mono=0（32bpp）：A 就是 0~255 的透明度
#    mono=1（单色） ：A=1 自适应前景，A=2 反色，A=0 透明
#
# 用法：
#   python tools/gen_cursor.py
# =============================================================================

import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
OUT_H = os.path.join(ROOT, "cursors.h")

CURSOR_DIR = r"C:\Windows\Cursors"
SIZE = 32

# 输出顺序即内核使用的 CURSOR_* 常量顺序
SOURCES = [
    ("arrow", "aero_arrow.cur"),
    ("ibeam", "beam_i.cur"),
    ("hand",  "aero_link.cur"),
]


def parse_cur(path):
    """解析 .cur，返回 [(w, h, hx, hy, bpp, pixels, mono), ...]。

    pixels 为 [(b,g,r,a), ...] 的行列表（top-down）；
    mono 为 1 时 a 是语义值（0 透明 / 1 自适应前景 / 2 反色）。
    """
    data = open(path, "rb").read()

    _reserved, typ, count = struct.unpack_from("<HHH", data, 0)
    if typ != 2:
        raise ValueError("不是光标文件（type=%d）: %s" % (typ, path))

    images = []
    for i in range(count):
        off = 6 + i * 16
        w, h, colors, _r, hx, hy, _nbytes, ioff = struct.unpack_from(
            "<BBBBHHII", data, off
        )
        w = w or 256
        h = h or 256

        hdr_size = struct.unpack_from("<I", data, ioff)[0]
        bpp = struct.unpack_from("<H", data, ioff + 14)[0]

        if bpp == 32:
            px_off = ioff + hdr_size
            pixels = []
            for y in range(h):
                row = []
                for x in range(w):
                    k = px_off + ((y * w) + x) * 4
                    b, g, r, a = struct.unpack_from("<BBBB", data, k)
                    row.append((b, g, r, a))
                pixels.append(row)
            pixels.reverse()
            images.append((w, h, hx, hy, 32, pixels, 0))

        elif bpp == 1:
            ncol = colors or 2
            pal_off = ioff + hdr_size
            palette = []
            for k in range(ncol):
                b, g, r, _a = struct.unpack_from("<BBBB", data, pal_off + k * 4)
                palette.append((b, g, r))

            xor_off = pal_off + ncol * 4
            xstride = ((w + 31) // 32) * 4
            and_off = xor_off + xstride * h
            astride = ((w + 31) // 32) * 4

            pixels = []
            for y in range(h):
                ry = h - 1 - y                  # bottom-up
                row = []
                for x in range(w):
                    xb = data[xor_off + ry * xstride + (x >> 3)]
                    bit = (xb >> (7 - (x & 7))) & 1
                    ab = data[and_off + ry * astride + (x >> 3)]
                    abit = (ab >> (7 - (x & 7))) & 1

                    if abit == 1:
                        if bit == 1:
                            row.append((0, 0, 0, 2))     # 反色
                        else:
                            row.append((0, 0, 0, 0))     # 透明
                    else:
                        row.append((0, 0, 0, 1))         # 自适应前景
                pixels.append(row)
            images.append((w, h, hx, hy, 1, pixels, 1))

    if not images:
        raise ValueError("找不到可用图像: %s" % path)
    return images


def pick_image(images, target):
    """优先取边长恰好等于 target 的图像；没有则取最接近的一档。"""
    exact = [im for im in images if im[0] == target]
    if exact:
        return exact[0]
    return min(images, key=lambda im: abs(im[0] - target))


def rle_row(row):
    """把一行像素编码成游程列表，返回 [(count, b, g, r, a), ...]。"""
    out = []
    n = len(row)
    i = 0
    while i < n:
        b, g, r, a = row[i]
        run = 1
        while i + run < n and run < 255:
            nb, ng, nr, na = row[i + run]
            if (nb, ng, nr, na) != (b, g, r, a):
                break
            run += 1
        out.append((run, b, g, r, a))
        i += run
    return out


def emit_array(lines, name, values, per_line=20):
    """把整数列表写成 C 数组，每行 per_line 个。"""
    lines.append("static const unsigned char %s[%d] = {" % (name, len(values)))
    for i in range(0, len(values), per_line):
        chunk = ", ".join(str(v) for v in values[i:i + per_line])
        tail = "," if i + per_line < len(values) else ""
        lines.append("    " + chunk + tail)
    lines.append("};")


def emit_off_array(lines, name, values, per_line=12):
    lines.append("static const unsigned short %s[%d] = {" % (name, len(values)))
    for i in range(0, len(values), per_line):
        chunk = ", ".join(str(v) for v in values[i:i + per_line])
        tail = "," if i + per_line < len(values) else ""
        lines.append("    " + chunk + tail)
    lines.append("};")


def main():
    lines = []
    lines.append("/* 本文件由 tools/gen_cursor.py 自动生成，请勿手工修改。 */")
    lines.append("/* 源目录：%s */" % CURSOR_DIR)
    lines.append("")
    lines.append("#ifndef LUNAR_CURSORS_H")
    lines.append("#define LUNAR_CURSORS_H")
    lines.append("")
    lines.append("#define CURSOR_SIZE  %d" % SIZE)
    lines.append("")

    descs = []
    for idx, (tag, fname) in enumerate(SOURCES):
        path = os.path.join(CURSOR_DIR, fname)
        if not os.path.exists(path):
            print("源文件不存在：%s" % path)
            return 1

        images = parse_cur(path)
        w, h, hx, hy, bpp, pixels, mono = pick_image(images, SIZE)
        rows = [rle_row(row) for row in pixels]

        lines.append("/* ---- %s : %s (%dx%d, %dbpp, hot=%d,%d) ---- */"
                     % (tag, fname, w, h, bpp, hx, hy))

        offsets = []
        pos = 0
        for r in rows:
            offsets.append(pos)
            pos += len(r) * 5 + 5
        offsets.append(pos)
        emit_off_array(lines, "k_cur%d_off" % idx, offsets)

        flat = []
        for r in rows:
            for seg in r:
                flat.extend(seg)
            flat.extend((0, 0, 0, 0, 0))
        emit_array(lines, "k_cur%d_rle" % idx, flat)
        lines.append("")

        descs.append((tag.upper(), w, hx, hy, mono, "k_cur%d_off" % idx, "k_cur%d_rle" % idx))
        print("%-6s %-18s %dx%d %2dbpp mono=%d hot=(%d,%d) rle=%d 字节"
              % (tag, fname, w, h, bpp, mono, hx, hy, pos))

    lines.append("/* 光标 ID 常量（顺序与下方 k_cursors 一致） */")
    for idx, d in enumerate(descs):
        lines.append("#define CURSOR_%-5s %d" % (d[0], idx))
    lines.append("#define CURSOR_COUNT %d" % len(descs))
    lines.append("")
    lines.append("/* 单个光标的元信息")
    lines.append(" *   mono = 0：RLE 的 A 是 0~255 透明度")
    lines.append(" *   mono = 1：RLE 的 A 是语义值（1 自适应前景 / 2 反色 / 0 透明） */")
    lines.append("typedef struct {")
    lines.append("    int                   size;      /* 边长 */")
    lines.append("    int                   hot_x;     /* 热点 X */")
    lines.append("    int                   hot_y;     /* 热点 Y */")
    lines.append("    int                   mono;      /* 是否单色语义 */")
    lines.append("    const unsigned short *row_off;   /* 每行起点，共 size+1 项 */")
    lines.append("    const unsigned char  *rle;       /* 游程数据 */")
    lines.append("} cursor_desc;")
    lines.append("")
    lines.append("static const cursor_desc k_cursors[CURSOR_COUNT] = {")
    for d in descs:
        lines.append("    { %d, %d, %d, %d, %s, %s },"
                     % (d[1], d[2], d[3], d[4], d[5], d[6]))
    lines.append("};")
    lines.append("")
    lines.append("#endif /* LUNAR_CURSORS_H */")

    with open(OUT_H, "w", encoding="utf-8", newline="\n") as fp:
        fp.write("\n".join(lines) + "\n")

    print("\n输出：%s" % OUT_H)
    return 0


if __name__ == "__main__":
    sys.exit(main())