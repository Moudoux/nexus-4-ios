"""A processor's cache for emulate_program.py and emulate_mesa.py, as two copies of the programs' memory: what the program sees, and
what is in RAM, which the GPU sees. Only a flush brings them together, as the kernel part does it page by page or for everything.
So a missing flush gives wrong numbers and pictures, as on the phone. Real caches also write back lines when they like; this one never does, which is the
harder case for what a program wrote, and for what the GPU wrote.
"""
import ctypes
import mmap
import struct

from unicorn import UC_PROT_ALL

PAGE = 4096


class Cache:
    def __init__(self, uc, seen, frames, size, frame_of):
        """seen: where the program sees the memory; frames: where RAM has its pages, frame_of(address) says which."""
        self.program, self.ram, self.same = mmap.mmap(-1, size), mmap.mmap(-1, size), bytearray(size)  # same: as of the last flush
        self.page_of = {frame_of(seen + at): (at, frame_of(seen + at) - frames) for at in range(0, size, PAGE)}
        assert len(self.page_of) == size // PAGE
        uc.mem_unmap(frames, size)
        for memory, address in ((self.ram, frames), (self.program, seen)):
            uc.mem_map_ptr(address, size, UC_PROT_ALL, ctypes.addressof(ctypes.c_char.from_buffer(memory)))

    def state(self, frame):
        """Did the program, did the GPU write there since the last flush?"""
        at, place = self.page_of[frame]
        old = self.same[at:at + PAGE]
        return self.program[at:at + PAGE] != old, self.ram[place:place + PAGE] != old

    def flush(self, frame):
        at, place = self.page_of[frame]
        if self.program[at:at + PAGE] == self.ram[place:place + PAGE] == self.same[at:at + PAGE]:
            return  # mostly
        wrote, drew = self.state(frame)
        at, place = self.page_of[frame]
        mine, ram = self.program[at:at + PAGE], self.ram[place:place + PAGE]
        if wrote and drew:  # the program's words go over the GPU's
            words = zip(*(struct.unpack("<1024I", x) for x in (self.same[at:at + PAGE], mine, ram)))
            ram = struct.pack("<1024I", *(m if m != old else r for old, m, r in words))
        elif wrote:
            ram = mine
        if wrote or drew:
            self.program[at:at + PAGE] = self.ram[place:place + PAGE] = self.same[at:at + PAGE] = ram
