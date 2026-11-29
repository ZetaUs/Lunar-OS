import struct
import sys

BASE = 0x100000


def build_elf(bin_path, out_path, entry_off):
    data = open(bin_path, "rb").read()
    phoff = 52
    ehsize = 52
    phentsize = 32
    phnum = 1
    file_off = ehsize + phentsize * phnum
    pad = (0x1000 - (file_off % 0x1000)) % 0x1000
    file_off += pad
    filesz = len(data)
    ehdr = struct.pack(
        "<16sHHIIIIIHHHHHH",
        b"\x7fELF\x01\x01\x01" + b"\x00" * 9,
        2, 3, 1,
        BASE + entry_off, phoff, 0, 0,
        ehsize, phentsize, phnum, 40, 0, 0,
    )
    phdr = struct.pack(
        "<IIIIIIII",
        1, file_off, BASE, BASE, filesz, filesz, 7, 0x1000,
    )
    out = bytearray(ehdr + phdr)
    out += b"\x00" * pad
    out += data
    open(out_path, "wb").write(out)
    print(f"elf32 {out_path} filesz={filesz} entry=0x{BASE+entry_off:x}")


if __name__ == "__main__":
    build_elf(sys.argv[1], sys.argv[2], int(sys.argv[3], 0))