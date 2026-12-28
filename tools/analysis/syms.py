"""The names the kernel still has (4332, functions and data): syms.py KERNELCACHE. Thumb functions need address + 1 when called."""
import struct
import sys

d = open(sys.argv[1], "rb").read()
at = 28
for _ in range(struct.unpack_from("<I", d, 16)[0]):
    command, size = struct.unpack_from("<II", d, at)
    if command == 2:  # LC_SYMTAB
        symbols, count, names, _ = struct.unpack_from("<4I", d, at + 8)
        for i in range(count):
            name, _, _, about, value = struct.unpack_from("<IBBHI", d, symbols + 12 * i)
            print(f"{value:#x} {d[names + name:d.index(0, names + name)].decode()}{' thumb' if about & 8 else ''}")
    at += size
