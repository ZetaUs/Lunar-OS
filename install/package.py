#!/usr/bin/env python3
"""Build Lunar assets in install/build and create a GRUB ISO when available."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


INSTALL_DIR = Path(__file__).resolve().parent
ROOT = INSTALL_DIR.parent
LUNAR_DIR = ROOT / "lunar"
OUTPUT_DIR = INSTALL_DIR / "build"
ISO_ROOT = OUTPUT_DIR / "iso"
SYSTEM_ISO_ROOT = OUTPUT_DIR / "system-iso"
ELF_PATH = OUTPUT_DIR / "lunar.elf"
ISO_PATH = OUTPUT_DIR / "lunar.iso"
SYSTEM_ISO_PATH = OUTPUT_DIR / "lunar-system.iso"


GRUB_GRAPHICS = """\
set timeout=5
set default=0
insmod all_video
insmod gfxterm
set gfxmode=1920x1080x32,1600x900x32,1366x768x32,1280x720x32,3840x2160x32,4096x2160x32,2560x1440x32,3440x1440x32,3200x1800x32,2880x1800x32,2560x1600x32,1920x1200x32,1680x1050x32,1600x1200x32,1440x900x32,1280x1024x32,1280x800x32,1024x768x32,800x600x32,640x480x32,auto
set gfxpayload=keep
terminal_output gfxterm
"""

SYSTEM_GRUB_CONFIG = GRUB_GRAPHICS + """\
menuentry "Start Lunar OS" {
    multiboot2 /boot/lunar.elf
    set gfxpayload=keep
}
"""

INSTALL_GRUB_CONFIG = GRUB_GRAPHICS + """\
menuentry "Install Lunar OS" {
    multiboot2 /boot/lunar.elf installer
    module2 /boot/lunar-system.iso lunar-install-payload
    set gfxpayload=keep
}

menuentry "Start Lunar OS without installing" {
    multiboot2 /boot/lunar.elf
    set gfxpayload=keep
}
"""


def run(command, env=None):
    print("[package] " + " ".join(str(part) for part in command))
    subprocess.run(command, cwd=str(ROOT), env=env, check=True)


def prepare_iso_root(iso_root, config):
    grub_dir = iso_root / "boot" / "grub"
    grub_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(str(ELF_PATH), str(iso_root / "boot" / "lunar.elf"))
    (grub_dir / "grub.cfg").write_text(config, encoding="ascii",
                                       newline="\n")


def verify_boot_modes(iso_path, xorriso):
    command = [xorriso, "-indev", str(iso_path),
               "-report_el_torito", "plain"]
    result = subprocess.run(command, cwd=str(ROOT), stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, universal_newlines=True,
                            check=False)
    if result.returncode != 0:
        detail = result.stdout[-2000:].strip()
        raise RuntimeError("xorriso boot report exited %d for %s%s"
                           % (result.returncode, iso_path,
                              ": " + detail if detail else ""))
    if "BIOS" not in result.stdout or "UEFI" not in result.stdout:
        raise RuntimeError("%s does not contain both BIOS and UEFI boot "
                           "entries" % iso_path)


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

    prepare_iso_root(SYSTEM_ISO_ROOT, SYSTEM_GRUB_CONFIG)
    prepare_iso_root(ISO_ROOT, INSTALL_GRUB_CONFIG)

    grub_mkrescue = os.environ.get("GRUB_MKRESCUE")
    if not grub_mkrescue:
        grub_mkrescue = shutil.which("grub-mkrescue")
    if not grub_mkrescue:
        print("[package] GRUB ISO tools not found; installer and system ISO "
              "staging files are in %s, but no ISO was created" % OUTPUT_DIR,
              file=sys.stderr)
        print("[package] install grub-mkrescue (and xorriso), then rerun "
              "install/package.py to produce the installer lunar.iso",
              file=sys.stderr)
        return 1
    xorriso = os.environ.get("XORRISO") or shutil.which("xorriso")
    if not xorriso:
        print("[package] xorriso is required to create and verify the ISO",
              file=sys.stderr)
        return 1

    try:
        with tempfile.TemporaryDirectory(prefix="lunar-iso-") as temp_dir:
            temp_system_iso = Path(temp_dir) / "lunar-system.iso"
            temp_installer_iso = Path(temp_dir) / "lunar-installer.iso"
            run([grub_mkrescue, "-o", str(temp_system_iso),
                 str(SYSTEM_ISO_ROOT)], env=env)
            verify_boot_modes(temp_system_iso, xorriso)
            shutil.copy2(str(temp_system_iso), str(SYSTEM_ISO_PATH))
            shutil.copy2(str(temp_system_iso),
                         str(ISO_ROOT / "boot" / "lunar-system.iso"))

            run([grub_mkrescue, "-o", str(temp_installer_iso),
                 str(ISO_ROOT)], env=env)
            verify_boot_modes(temp_installer_iso, xorriso)
            shutil.copy2(str(temp_installer_iso), str(ISO_PATH))
    except subprocess.CalledProcessError as error:
        print("[package] ISO creation failed (exit %d); the built ELF remains "
              "at %s" % (error.returncode, ELF_PATH), file=sys.stderr)
        return error.returncode
    except RuntimeError as error:
        print("[package] ISO validation failed: %s" % error, file=sys.stderr)
        return 1

    print("[package] system image created: %s" % SYSTEM_ISO_PATH)
    print("[package] installer ISO created: %s" % ISO_PATH)
    return 0


if __name__ == "__main__":
    sys.exit(main())
