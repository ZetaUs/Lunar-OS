#!/usr/bin/env python3
"""Build Lunar assets in install/build and create a GRUB ISO when available."""

import os
from pathlib import Path
import shutil
import subprocess
import sys


INSTALL_DIR = Path(__file__).resolve().parent
ROOT = INSTALL_DIR.parent
LUNAR_DIR = ROOT / "lunar"
OUTPUT_DIR = INSTALL_DIR / "build"
ISO_ROOT = OUTPUT_DIR / "iso"
ELF_PATH = OUTPUT_DIR / "lunar.elf"
ISO_PATH = OUTPUT_DIR / "lunar.iso"


GRUB_CONFIG = """\
set timeout=0
set default=0
insmod all_video
insmod gfxterm
set gfxmode=1920x1080x32,1600x900x32,1366x768x32,1280x720x32,3840x2160x32,4096x2160x32,2560x1440x32,3440x1440x32,3200x1800x32,2880x1800x32,2560x1600x32,1920x1200x32,1680x1050x32,1600x1200x32,1440x900x32,1280x1024x32,1280x800x32,1024x768x32,800x600x32,640x480x32,auto
set gfxpayload=keep
terminal_output gfxterm

menuentry "Lunar 64-bit" {
    multiboot2 /boot/lunar.elf
    set gfxpayload=keep
}
"""


def run(command, env=None):
    print("[package] " + " ".join(str(part) for part in command))
    subprocess.run(command, cwd=str(ROOT), env=env, check=True)


def main():
    OUTPUT_DIR.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env["LUNAR_BUILD_DIR"] = str(OUTPUT_DIR)
    build_script = LUNAR_DIR / "build.py"

    try:
        run([sys.executable, str(build_script)], env=env)
    except subprocess.CalledProcessError as error:
        print("[package] kernel build failed (exit %d)" % error.returncode,
              file=sys.stderr)
        return error.returncode

    if not ELF_PATH.is_file():
        print("[package] expected kernel asset was not produced: %s" % ELF_PATH,
              file=sys.stderr)
        return 1

    grub_dir = ISO_ROOT / "boot" / "grub"
    grub_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(str(ELF_PATH), str(ISO_ROOT / "boot" / "lunar.elf"))
    (grub_dir / "grub.cfg").write_text(GRUB_CONFIG, encoding="ascii",
                                       newline="\n")

    grub_mkrescue = os.environ.get("GRUB_MKRESCUE")
    if not grub_mkrescue:
        grub_mkrescue = shutil.which("grub-mkrescue")
    if not grub_mkrescue:
        print("[package] GRUB ISO tools not found; ELF and ISO staging files "
              "are ready in %s" % OUTPUT_DIR)
        print("[package] install grub-mkrescue (and xorriso), then rerun "
              "install/package.py to produce lunar.iso")
        return 0

    try:
        run([grub_mkrescue, "-o", str(ISO_PATH), str(ISO_ROOT)], env=env)
    except subprocess.CalledProcessError as error:
        print("[package] GRUB ISO creation failed (exit %d); ELF asset remains "
              "at %s" % (error.returncode, ELF_PATH), file=sys.stderr)
        return error.returncode

    print("[package] ISO created: %s" % ISO_PATH)
    return 0


if __name__ == "__main__":
    sys.exit(main())
