# Lunar packaging

Build artifacts are written to `install/build/`; the existing `lunar/build/`
directory and ISO are not used as packaging output.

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

This builds `install/build/lunar.elf` and prepares
`install/build/iso/boot/grub/grub.cfg`. If `grub-mkrescue` and `xorriso` are
available on `PATH`, it also creates `install/build/lunar.iso`.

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
