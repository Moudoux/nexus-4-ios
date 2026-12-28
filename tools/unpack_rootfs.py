#!/usr/bin/env python3
"""Turn Apple's encrypted root image into the bare HFSX volume that goes onto the phone.

    /usr/bin/python3 -I tools/unpack_rootfs.py ROOTFS.deflate ROOTFS.hfsx

ROOTFS.deflate is member 058-48374-036.dmg of the iPhone4,1 9.3.5 (13G36) IPSW, as compressed there. Needs
python-cryptography. The checksums in the ZIP file and in the disk image are both checked. The key for that
image isn't part of this repository: put it into firmware/rootfs.key, as one line of hexadecimal digits.
"""
import hashlib
import hmac
import mmap
import os
import plistlib
import struct
import sys
import zlib
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

KEY = bytes.fromhex((Path(__file__).resolve().parent.parent / "firmware/rootfs.key").read_text())
MEMBER_CRC, MEMBER_SIZE = 0x9FE1E470, 1547656704
WORKERS = min(12, os.cpu_count() or 1)


def mapped(path: str) -> mmap.mmap:
    with open(path, "rb") as f:
        return mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)


def inflate(source: Path, target: Path) -> None:
    stream, crc, size = zlib.decompressobj(-15), 0, 0
    with source.open("rb") as f, target.open("wb") as out:
        while piece := f.read(16 << 20):
            data = stream.decompress(piece)
            crc, size = zlib.crc32(data, crc), size + len(data)
            out.write(data)
    assert stream.eof and (crc, size) == (MEMBER_CRC, MEMBER_SIZE), "the download is damaged"
    print(f"inflated: {size} bytes, crc {crc:#010x}", flush=True)


def decrypt(job: tuple[str, str, int, int, int, int]) -> None:
    source, target, offset, block, first, last = job
    data, base = mapped(source), hmac.new(KEY[16:], digestmod=hashlib.sha1)
    out = bytearray()
    for n in range(first, last):
        mac = base.copy()
        mac.update(struct.pack(">I", n))
        at = offset + n * block
        out += Cipher(algorithms.AES(KEY[:16]), modes.CBC(mac.digest()[:16])).decryptor().update(data[at:at + block])
    fd = os.open(target, os.O_WRONLY)
    os.pwrite(fd, out, first * block)
    os.close(fd)


def expand(job: tuple[str, str, list[tuple[int, int, int, int, int]]]) -> None:
    source, target, chunks = job
    data, fd = mapped(source), os.open(target, os.O_WRONLY)
    for kind, at, size, offset, length in chunks:
        piece = data[offset:offset + length]
        if kind == 0x80000005:
            piece = zlib.decompress(piece)
        else:
            assert kind == 1, f"unknown kind of piece: {kind:#x}"
        assert len(piece) == size
        os.pwrite(fd, piece, at)
    os.close(fd)


def main(source: Path, target: Path) -> None:
    encrypted, image = target.with_suffix(".encrypted.tmp"), target.with_suffix(".dmg.tmp")
    inflate(source, encrypted)
    head = encrypted.open("rb").read(0x48)
    assert head[:8] == b"encrcdsa"
    block, = struct.unpack(">I", head[0x34:0x38])
    size, offset = struct.unpack(">QQ", head[0x38:0x48])
    blocks = -(-size // block)
    with ProcessPoolExecutor(WORKERS) as pool:
        with image.open("wb") as f:
            f.truncate(blocks * block)
        list(pool.map(decrypt, [(str(encrypted), str(image), offset, block, n, min(n + 32768, blocks)) for n in range(0, blocks, 32768)]))
        os.truncate(image, size)
        data = mapped(str(image))
        trailer = data[size - 512:]
        assert trailer[:4] == b"koly", "wrong key?"
        fork = struct.unpack(">Q", trailer[0x18:0x20])[0]
        at, length = struct.unpack(">QQ", trailer[0xD8:0xE8])
        table = next(b["Data"] for b in plistlib.loads(data[at:at + length])["resource-fork"]["blkx"] if "Apple_HFSX" in b["Name"])
        sectors, start = struct.unpack(">QQ", table[16:32])
        checksum_kind, _, want = struct.unpack(">III", table[64:76])
        chunks, unused = [], []
        for i in range(struct.unpack(">I", table[200:204])[0]):
            kind, _, first, count, where, length = struct.unpack(">IIQQQQ", table[204 + 40 * i:244 + 40 * i])
            if kind == 2:
                unused.append((first * 512, count * 512))
            elif kind not in (0, 0x7FFFFFFE, 0xFFFFFFFF):  # zeros, comment, end
                chunks.append((kind, first * 512, count * 512, fork + start + where, length))
        with target.open("wb") as f:
            f.truncate(sectors * 512)
        list(pool.map(expand, [(str(image), str(target), chunks[i:i + 64]) for i in range(0, len(chunks), 64)]))
    # Apple's checksum leaves the unused ranges out. All the image's other checksums agree with that (measured).
    volume, crc, at = mapped(str(target)), 0, 0
    for first, length in [*sorted(unused), (sectors * 512, 0)]:
        while at < first:
            piece = volume[at:min(at + (16 << 20), first)]
            crc, at = zlib.crc32(piece, crc), at + len(piece)
        assert not any(volume[first:first + length]), "unused range is not empty"
        at = first + length
    assert checksum_kind == 2 and crc == want, f"checksum {crc:#x}, Apple's says {want:#x}"
    digest = hashlib.sha256(volume)
    encrypted.unlink()
    image.unlink()
    print(f"{target}: {sectors * 512} bytes, Apple's checksum OK\nsha256 {digest.hexdigest()}")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(Path(sys.argv[1]), Path(sys.argv[2]))
