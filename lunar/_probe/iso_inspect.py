import struct, sys

ISO = 'build/lunar.iso'
d = open(ISO, 'rb').read()
SEC = 2048
print('iso size =', len(d), 'sectors =', len(d) // SEC)


def u32le(b, o):
    return struct.unpack_from('<I', b, o)[0]


def u64le(b, o):
    return struct.unpack_from('<Q', b, o)[0]


pvd = d[16 * SEC:17 * SEC]
assert pvd[0] == 1 and pvd[1:6] == b'CD001', 'not ISO9660'
root = pvd[156:156 + 34]
root_lba = u32le(root, 2)
root_size = u32le(root, 10)
print('root dir lba=%d size=%d' % (root_lba, root_size))

files = []


def walk(lba, size, prefix):
    off = lba * SEC
    end = off + size
    while off < end:
        rec_len = d[off]
        if rec_len == 0:
            off = ((off // SEC) + 1) * SEC
            continue
        ext_lba = u32le(d, off + 2)
        ext_size = u32le(d, off + 10)
        flags = d[off + 25]
        namelen = d[off + 32]
        name = d[off + 33:off + 33 + namelen].decode('latin-1')
        if name not in ('\x00', '\x01'):
            clean = name.split(';')[0] if name.endswith(';1') else name
            path = prefix + '/' + clean
            files.append((path, ext_lba, ext_size, flags))
            if flags & 2:
                walk(ext_lba, ext_size, path)
        off += rec_len


walk(root_lba, root_size, '')
for p, lba, sz, fl in sorted(files):
    if '/boot' in p or 'lunar' in p:
        print('%-40s lba=%-6d size=%-8d dir=%d' % (p, lba, sz, 1 if fl & 2 else 0))

for p, lba, sz, fl in files:
    if p.endswith('lunar.elf'):
        off = lba * SEC
        b = d[off:off + sz]
        print('\n=== ISO copy of %s ===' % p)
        print('size=%d magic=%r class=%d machine=%d' % (
            len(b), b[0:4], b[4], struct.unpack_from('<H', b, 18)[0]))
        print('entry=0x%x phoff=%d shoff=%d' % (
            u64le(b, 24), u64le(b, 32), u64le(b, 40)))
        print('ehsize=%d phentsize=%d phnum=%d shentsize=%d shnum=%d shstrndx=%d' % (
            struct.unpack_from('<H', b, 52)[0], struct.unpack_from('<H', b, 54)[0],
            struct.unpack_from('<H', b, 56)[0], struct.unpack_from('<H', b, 58)[0],
            struct.unpack_from('<H', b, 60)[0], struct.unpack_from('<H', b, 62)[0]))
        mb = b.find(struct.pack('<I', 0xE85250D6))
        print('multiboot2 magic at file offset =', hex(mb) if mb >= 0 else 'NOT FOUND')
        if mb >= 0:
            magic, arch, length, chk = struct.unpack_from('<IIII', b, mb)
            print('  arch=%d length=%d checksum=%d sum=0x%x (must be 0)' % (
                arch, length, chk, (magic + arch + length + chk) & 0xFFFFFFFF))
        # 模拟 GRUB 的 e_shoff 检查
        print('  GRUB check (shoff > filesize)?', u64le(b, 40) > len(b))