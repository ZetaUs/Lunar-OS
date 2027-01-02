# Lunar installer image

`lunar.iso` is the installer ISO. It boots a disk-selection screen, asks for a
second confirmation, then writes the bootable Lunar system image to the
selected disk. It replaces the disk's leading sectors; it does not securely
erase sectors beyond the image. `lunar-system.iso` is the image embedded in
the installer.

Booting `lunar-system.iso` directly starts Lunar from the optical media; it
does not install the system. To install, boot `lunar.iso` and choose
**Install Lunar OS**.
Build artifacts are written to `install/build/`; the existing `lunar/build/`
directory and ISO are not used as packaging output.

The first installer release supports legacy IDE/ATA and AHCI SATA disks.
NVMe and virtio/SCSI support are not included yet. An unsupported disk is not
written.

## Windows

With GNU Make:

```sh
make -C install
```

From the repository root or by double-clicking the batch file:

```bat
install\build.bat
```

Equivalent command:

```bat
python install\package.py
```

This builds the kernel and prepares GRUB staging files. If `grub-mkrescue`,
the BIOS/UEFI GRUB modules, and `xorriso` are available, it creates
`install/build/lunar-system.iso` and the installer `install/build/lunar.iso`.
The installer requires a separate explicit confirmation before writing the
selected disk.

## Linux

With Make:

```sh
make -C install
```

Or:

```sh
sh install/build.sh
```

or:

```sh
python3 install/package.py
```

To select a non-default GRUB tool path, set `GRUB_MKRESCUE` before running the
packager. The kernel builder also accepts `LUNAR_BUILD_DIR` when invoked
directly.
