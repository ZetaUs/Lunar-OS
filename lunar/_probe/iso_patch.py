import struct
import sys

ISO = 'build/lunar.iso'
ELF = 'build/lunar.elf'
SEC = 2048


def u32le(b, o):
    return struct.unpack_from('<I', b, o)[0]


iso = bytearray(open(ISO, 'rb').read())
new = open(ELF, 'rb').read()

pvd = iso[16 * SEC:17 * SEC]
assert pvd[0] == 1 and pvd[1:6] == b'CD001', 'not ISO9660'
root_lba = u32le(pvd, 158)
root_size = u32le(pvd, 166)

found = []


def walk(lba, size):
    off = lba * SEC
    end = off + size
    while off < end:
        rec_len = iso[off]
        if rec_len == 0:
            off = ((off // SEC) + 1) * SEC
            continue
        ext_lba = u32le(iso, off + 2)
        ext_size = u32le(iso, off + 10)
        flags = iso[off + 25]
        namelen = iso[off + 32]
        name = bytes(iso[off + 33:off + 33 + namelen]).decode('latin-1')
        if name.endswith(';1'):
            name = name[:-2]
        if name not in ('\x00', '\x01'):
            found.append((name, ext_lba, ext_size, flags))
            if flags & 2:
                walk(ext_lba, ext_size)
        off += rec_len


walk(root_lba, root_size)

target = None
for name, lba, sz, flags in found:
    if name == 'LUNAR.ELF' or name.upper() == 'LUNAR.ELF':
        target = (lba, sz)

if not target:
    print('未找到 lunar.elf；目录内容：', found)
    sys.exit(1)

lba, old_size = target
print('ISO 内 lunar.elf: lba=%d size=%d' % (lba, old_size))
print('新 ELF 大小: %d' % len(new))
if old_size != len(new):
    print('大小不同，无法原地注入（需重新生成 ISO）')
    sys.exit(2)

off = lba * SEC
iso[off:off + len(new)] = new
open(ISO, 'wb').write(iso)
print('已原地注入新 ELF 到 ISO 偏移 %d' % off)