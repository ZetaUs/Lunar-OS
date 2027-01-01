#!/usr/bin/env python3
"""Convert the desktop wallpaper to an embeddable RGB565 asset."""

from pathlib import Path
import os
import sys

from PIL import Image


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT.parent / "image" / "Wallpaper" / "img0.png"
BUILD = Path(os.environ.get("LUNAR_BUILD_DIR", str(ROOT / "build"))).resolve()
PIXELS = BUILD / "wallpaper.rgb565"
ASSEMBLY = BUILD / "wallpaper_data.asm"


def generate():
    if not SOURCE.is_file():
        raise FileNotFoundError("missing desktop wallpaper: %s" % SOURCE)

    BUILD.mkdir(parents=True, exist_ok=True)
    with Image.open(SOURCE) as source:
        image = source.convert("RGB")
    width, height = image.size
    rgb = image.tobytes()
    rgb565 = bytearray(width * height * 2)

    output_index = 0
    for input_index in range(0, len(rgb), 3):
        red, green, blue = rgb[input_index:input_index + 3]
        pixel = ((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3)
        rgb565[output_index] = pixel & 0xFF
        rgb565[output_index + 1] = pixel >> 8
        output_index += 2
    PIXELS.write_bytes(rgb565)

    asset_path = str(PIXELS.resolve()).replace("\\", "/").replace('"', '\\"')
    assembly = (
        "bits 64\n"
        "section .rodata\n"
        "align 4\n"
        "global g_wallpaper_width\n"
        "g_wallpaper_width: dd %d\n"
        "global g_wallpaper_height\n"
        "g_wallpaper_height: dd %d\n"
        "align 16\n"
        "global g_wallpaper_rgb565\n"
        "g_wallpaper_rgb565:\n"
        '    incbin "%s"\n'
    ) % (width, height, asset_path)
    ASSEMBLY.write_text(assembly, encoding="ascii", newline="\n")
    print("Generated %s: %dx%d RGB565" % (PIXELS, width, height))


if __name__ == "__main__":
    try:
        generate()
    except (OSError, ValueError) as error:
        print("wallpaper generation failed: %s" % error, file=sys.stderr)
        sys.exit(1)
