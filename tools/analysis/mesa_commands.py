#!/usr/bin/env python3
"""Turn Mesa's recorded commands for one triangle into xnu/gpu_draw_commands.h, for xnu/gpu_draw_test.c.

    tools/analysis/mesa_triangle.sh && python3 -I tools/analysis/mesa_commands.py

The commands stay exactly as Mesa wrote them, in one list. What depends on where things are, or on the triangle, is listed next to them, and it
fails if any other word points into Mesa's memory. Mesa's own end of the job (its number, written to its memory) is left out: put_flush does that.
"""
import gzip
import struct
from pathlib import Path

PROJECT = Path(__file__).resolve().parent.parent.parent
RECORDS = PROJECT / "firmware/build/mesa-triangle"
GPUADDR, CONTENTS, CMDSTREAM = 3, 12, 6  # rd_sect_type in Mesa's redump.h
# Registers that hold an address (a3xx.xml) and what is there. The picture's address is stored halved: bits 4 and up hold address / 32.
ADDRESSES = {0x22D7: "VERTEX_SPARE", 0x22E5: "PIXEL_SPARE", 0x20C6: "PICTURE", 0x22D5: "VERTEX_CODE", 0x22E3: "PIXEL_CODE", 0x2247: "CORNERS", 0x2249: "COLOURS"}
LOOK_ALIKES = {0xFFFCFFFF, 0xFFFF0400}  # the mask for RBBM_CLOCK_CTL, and RB_MSAA_CONTROL with all samples on: not addresses
WAIT, DRAW, INDIRECT, LOAD_STATE, EVENT = 0x26, 0x22, 0x3F, 0x30, 0x46


class Record:
    def __init__(self, path: Path) -> None:
        data, at, self.memory, self.streams = gzip.decompress(path.read_bytes()), 0, [], []
        while at < len(data):
            kind, size = struct.unpack_from("<II", data, at)
            body = data[at + 8:at + 8 + size]
            at += 8 + size
            if kind == GPUADDR:
                where = struct.unpack("<III", body)[0]  # Mesa only passes the low half on to this GPU
            elif kind == CONTENTS:
                self.memory.append((where, body))
            elif kind == CMDSTREAM:
                low, words, _ = struct.unpack("<III", body)
                self.streams.append((low, words))

    def words(self, address: int, count: int) -> list[int]:
        for start, body in self.memory:
            if start <= address and address + count * 4 <= start + len(body):
                return list(struct.unpack_from(f"<{count}I", body, address - start))
        raise AssertionError(f"{address:#x} isn't in the recording")

    def inside(self, word: int) -> bool:
        return any(start <= word < start + len(body) for start, body in self.memory)


def convert(record: Record) -> tuple[list[int], list[tuple[int, str]], dict[str, list[int]]]:
    out: list[int] = []
    places: list[tuple[int, str]] = []
    code: dict[str, list[int]] = {}
    drawn = 0

    def walk(address: int, count: int) -> None:
        nonlocal drawn
        words, i = record.words(address, count), 0
        while i < count:
            header = words[i]
            if header >> 30 == 2:
                i += 1
                continue
            size = (header >> 16 & 0x3FFF) + 1
            body, op, here = words[i + 1:i + 1 + size], header >> 8 & 0xFF, len(out)
            i += 1 + size
            if header >> 30 == 3 and op == INDIRECT:
                walk(body[0], body[1])
                continue
            if header >> 30 == 3 and op == EVENT and body[0] & 0xFF == 4:
                assert drawn == 1 and i == count, "Mesa's end of the job isn't at the end"
                continue
            out.append(header)
            out.extend(body)
            found: list[tuple[int, str]] = []  # words of the body
            if header >> 30 == 0:
                assert not header >> 15 & 1, "a command that writes one register again and again"
                for n, word in enumerate(body):
                    register = (header & 0x7FFF) + n
                    if register in ADDRESSES:
                        found.append((n, ADDRESSES[register]))
                    if register == 0xEA0:
                        assert header == 0x00010EA0 and body == [0, 0x90000000]
                        places.append((here, "INVALIDATE"))
            elif header >> 30 == 3 and op == LOAD_STATE:
                block, source = body[0] >> 19 & 7, body[0] >> 16 & 7
                units = body[0] >> 22
                if source == 0:  # what follows are constants: the colour first
                    assert body[1] == 1 and block == 6
                    for n in range(4):
                        found.append((2 + n, f"COLOUR + {n}"))
                else:
                    assert source == 4 and body[1] & 3 == 0 and block in (4, 6)
                    name = "VERTEX_CODE" if block == 4 else "PIXEL_CODE"
                    code[name] = record.words(body[1], units * 8)
                    found.append((1, name))
            elif header >> 30 == 3 and op == DRAW:
                assert body == [0, 0x00004084, 3], [hex(w) for w in body]
                drawn += 1
            else:
                assert header >> 30 == 3 and op in (0x21, WAIT, 0x3B, EVENT, 0x10), hex(header)
            places.extend((here + 1 + n, what) for n, what in found)
            known = {n for n, _ in found}
            for n, word in enumerate(body):
                pointer = record.inside(word) or header >> 30 == 0 and record.inside(word << 1 & 0xFFFFFFFF) and word >> 24 == 0x7F
                assert n in known or not pointer or word in LOOK_ALIKES, f"word {n} of {header:#x} is {word:#x}, an address"

    for address, count in record.streams:
        walk(address, count)
    assert drawn == 1
    return out, places, code


def array(name: str, words: list[int]) -> str:
    rows = [", ".join(f"0x{w:08x}" for w in words[i:i + 12]) for i in range(0, len(words), 12)]
    return f"static const u32 {name}[] = {{\n    " + ",\n    ".join(rows) + "};\n"


def main() -> None:
    text = ["/* Made by tools/analysis/mesa_commands.py: don't edit. Mesa 26.2.4's own commands for one triangle on an Adreno 320, drawn straight to memory,",
            " * 256 x 256 pixels of 32 bits (tools/analysis/mesa_triangle.c). ..._places says which words the test has to fill in. */",
            "enum { VERTEX_CODE, PIXEL_CODE, VERTEX_SPARE, PIXEL_SPARE, PICTURE, CORNERS, COLOURS, INVALIDATE, COLOUR, PLACES = COLOUR + 4 };",
            "struct place { uint16_t at, what; };", ""]
    for name in ("plain", "gradient"):
        records = sorted((RECORDS / name).glob("*.rd"))
        assert len(records) == 1, records
        words, places, code = convert(Record(records[0]))
        kinds = [what for _, what in places]
        assert kinds.count("PICTURE") == 1 and kinds.count("INVALIDATE") == 1 and kinds.count("VERTEX_CODE") == 2 == kinds.count("PIXEL_CODE")
        text.append(array(f"{name}_list", words))
        text.append(f"static const struct place {name}_places[] = {{" + ", ".join(f"{{{at}, {what}}}" for at, what in places) + "};\n")
        text += [array(f"{name}_vertex_code", code["VERTEX_CODE"]), array(f"{name}_pixel_code", code["PIXEL_CODE"])]
        print(f"{name}: {len(words)} words, {len(places)} places, code {len(code['VERTEX_CODE'])} + {len(code['PIXEL_CODE'])} words")
    (PROJECT / "xnu/gpu_draw_commands.h").write_text("\n".join(text))


if __name__ == "__main__":
    main()
