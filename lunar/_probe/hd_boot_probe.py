import os
import socket
import struct
import subprocess
import sys
import time
import zlib

QEMU = os.environ.get("QEMU_BIN", r"D:\NewX\OS\Program\QEMU\qemu-system-x86_64.exe")
MON_PORT = 45455


def ppm_to_png(src, dst):
    d = open(src, "rb").read()
    p = d.split(b"\n", 3)
    assert p[0].strip() == b"P6", p[0][:10]
    w, h = [int(x) for x in p[1].split()]
    px = p[3]
    stride = w * 3
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        raw += px[y * stride:(y + 1) * stride]

    def chunk(t, data):
        return (struct.pack(">I", len(data)) + t + data
                + struct.pack(">I", zlib.crc32(t + data) & 0xFFFFFFFF))

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 6))
    png += chunk(b"IEND", b"")
    open(dst, "wb").write(png)


def main():
    disk = sys.argv[1]
    out = sys.argv[2]
    delay = float(sys.argv[3]) if len(sys.argv) > 3 else 12.0
    ppm = out + ".ppm"
    if os.path.exists(ppm):
        os.remove(ppm)
    log = out + ".log"
    if os.path.exists(log):
        os.remove(log)

    args = [QEMU, "-m", "512M",
            "-drive", "file=%s,format=raw,if=ide" % disk,
            "-vga", "std", "-display", "none",
            "-boot", "order=c",
            "-serial", "file:%s" % log,
            "-monitor", "tcp:127.0.0.1:%d,server,nowait" % MON_PORT,
            "-no-reboot"]
    print("[qemu] " + " ".join(args))
    proc = subprocess.Popen(args, stdout=subprocess.DEVNULL,
                            stderr=subprocess.STDOUT)
    try:
        time.sleep(delay)
        s = socket.create_connection(("127.0.0.1", MON_PORT), timeout=5)
        time.sleep(0.3)
        s.recv(65536)
        s.sendall(("screendump %s\n" % ppm.replace("\\", "/")).encode())
        time.sleep(1.0)
        s.sendall(b"quit\n")
        time.sleep(0.5)
        s.close()
    finally:
        try:
            proc.terminate()
        except Exception:
            pass
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()

    if not os.path.exists(ppm):
        print("[qemu] screendump not generated: " + ppm)
        return 2
    ppm_to_png(ppm, out)
    print("[qemu] screenshot saved: %s (%d bytes)" % (out, os.path.getsize(out)))
    if os.path.exists(log):
        txt = open(log, "r", errors="replace").read()
        print("[serial] " + txt[-1500:].replace("\r", ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())