import struct
import sys
import zlib

from PIL import Image

W = 1920
H = 1080


def bin_to_png(src, dst):
    d = open(src, "rb").read()
    raw = bytearray()
    for y in range(H):
        raw.append(0)
        for x in range(W):
            c = struct.unpack_from("<I", d, (y * W + x) * 4)[0]
            raw += bytes(((c >> 16) & 255, (c >> 8) & 255, c & 255))

    def ch(t, dd):
        return (
            struct.pack(">I", len(dd))
            + t
            + dd
            + struct.pack(">I", zlib.crc32(t + dd) & 0xFFFFFFFF)
        )

    png = (
        b"\x89PNG\r\n\x1a\n"
        + ch(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0))
        + ch(b"IDAT", zlib.compress(bytes(raw), 6))
        + ch(b"IEND", b"")
    )
    open(dst, "wb").write(png)
    return Image.open(dst)


def main():
    if len(sys.argv) < 3:
        print("usage: to_png.py <in.bin> <out.png> [zoom_x zoom_y half_w half_h scale]")
        return 1

    src, dst = sys.argv[1], sys.argv[2]
    im = bin_to_png(src, dst)
    print("png: %s" % dst)

    if len(sys.argv) >= 8:
        zx = int(sys.argv[3])
        zy = int(sys.argv[4])
        hw = int(sys.argv[5])
        hh = int(sys.argv[6])
        sc = int(sys.argv[7])
        box = (zx - hw, zy - hh, zx + hw, zy + hh)
        out = dst.replace(".png", "_zoom.png")
        im.crop(box).resize(((box[2] - box[0]) * sc, (box[3] - box[1]) * sc), Image.NEAREST).save(out)
        print("zoom: %s  box=%s" % (out, box))

    return 0


if __name__ == "__main__":
    sys.exit(main())