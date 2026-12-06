"""Compare fingerprinted PS4 instructions with the production gameplay probe and Jaguar RSQRTPS/RCPPS thunks."""

import argparse
import math
from pathlib import Path
import random
import re
from struct import pack, unpack
import subprocess
import sys

try:
    from unicorn import Uc, UC_ARCH_X86, UC_MODE_64, UC_HOOK_CODE, UC_HOOK_MEM_INVALID, UC_HOOK_MEM_WRITE
    from unicorn import x86_const as x
except ImportError as error:
    print(f"Unicorn gameplay probe NOT EXECUTED ({error})", file=sys.stderr)
    sys.exit(77)

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from prepare_image import map_eboot
from ps4_module import read_module

FINGERPRINT = "715325ea0a2adec640fa65bab0138de01a11b5bb85d552aba0f3d722eeacf96d"
CALLERS = (0x19FEBE, 0x1A9E44, 0x1A00A5, 0x1A9482, 0x1A114B, 0x1A6995, 0x1A099E, 0x1A553E,
           0x1A6D25, 0x1A6FD7, 0x1A018E, 0x1A365E, 0x1A762F, 0x19F7C6)
ENTRY_RVAS = (0x199310, 0x19E9C0, 0x234E70, 0x234F80, 0x3F22F0, 0xDFF50, 0x3A9AD0, 0x3E3460, 0x39CEA0, 0x430CC0)
PROLOGUES = (17, 20, 14, 16, 17, 15, 15, 20, 20, 14)
ACTION_RVAS = (0x195210, 0x195230)
BLOCK_CONTACT = 0x1A3618
BLOCK_COMMIT = 0x1A366D
CELL_OCCUPANT = 0x229DF0
ACTOR, STACK, START = 0x300000000, 0x310000000, 0x320000000
RSP = STACK + 0x2000
GPR = "RAX RBX RCX RDX RSI RDI RBP RSP R8 R9 R10 R11 R12 R13 R14 R15".split()
VOLATILE = "RAX RCX RDX RSI RDI R8 R9 R10 R11".split()
SIMD = [f"XMM{i}" for i in range(16)]
REGISTERS = GPR + SIMD + ["EFLAGS", "MXCSR"]


def reg(name):
    return getattr(x, f"UC_X86_REG_{name}")


def write(uc, name, value):
    uc.reg_write(reg(name), value)


def read(uc, name):
    return uc.reg_read(reg(name))


class Guest:
    def __init__(self, base, image, segments, relocs, ranges, patches, observers):
        self.uc = uc = Uc(UC_ARCH_X86, UC_MODE_64)
        self.base = base
        self.observed = []
        self.actor_writes = []
        # These windows execute leaf helpers and prologues. Map only their code and local fixtures.
        pages = set()

        def install(address, data):
            for page in range(address & ~4095, (address + len(data) + 4095) & ~4095, 4096):
                if page not in pages:
                    uc.mem_map(page, 4096)
                    pages.add(page)
            uc.mem_write(address, data)

        spans = [(caller - 5, 24) for caller in CALLERS] + list(zip(ENTRY_RVAS, PROLOGUES))
        spans += [(ACTION_RVAS[0], 17), (ACTION_RVAS[1], 14), (BLOCK_CONTACT, BLOCK_COMMIT - BLOCK_CONTACT),
                  (CELL_OCCUPANT, 15)]
        for rva, length in spans:
            assert any(start <= rva and rva + length <= start + size and flags & 1
                       for start, size, flags in segments), hex(rva)
            install(base + rva, bytes(image[rva:rva + length]))
        for rva, kind, value, _ in relocs:
            if ((base + rva) & ~4095) in pages:
                assert kind == 0, f"Unresolved import in replay page at {rva:#x}"
                install(base + rva, pack("<Q", base + value))
        for address, data in ranges.items():
            install(address, data)
        for rva, patch in patches.items():
            install(base + rva, patch)
        for observer in observers:
            # The observer is host code. This stand-in records its arguments and clobbers its SysV volatile state.
            install(observer, b"\xc3")
            uc.hook_add(UC_HOOK_CODE, self.observe, begin=observer, end=observer)
        uc.mem_map(ACTOR, 4096)
        uc.mem_map(STACK, 0x4000)
        install(START, bytes.fromhex("31c931d2b8070000000f01d1"))
        write(uc, "CR4", read(uc, "CR4") | 0x40000)
        uc.emu_start(START, START + 12, count=4)
        uc.hook_add(UC_HOOK_MEM_INVALID, self.invalid)
        uc.hook_add(UC_HOOK_MEM_WRITE, self.memory_write, begin=ACTOR, end=ACTOR + 4095)

    def observe(self, uc, address, _size, _data):
        self.observed.append((address, read(uc, "RDI"), read(uc, "RSI"), read(uc, "RDX")))
        assert read(uc, "RSP") % 16 == 8
        for name in VOLATILE + SIMD:
            write(uc, name, 0x12345678)
        write(uc, "MXCSR", 0x3F80)
        write(uc, "EFLAGS", 0x202)

    def memory_write(self, _uc, _access, address, size, value, _data):
        self.actor_writes.append((address - ACTOR, size, value))

    def invalid(self, uc, _access, address, size, _value, _data):
        raise AssertionError(f"Unmapped guest access {address:#x}+{size}, RIP {read(uc, 'RIP'):#x}")

    def run(self, start, end, *, caller=True):
        uc = self.uc
        self.observed.clear()
        self.actor_writes.clear()
        uc.mem_write(ACTOR, bytes(4096))
        uc.mem_write(ACTOR + 0x17C, pack("<I", 0xFFFFFFFF))
        uc.mem_write(STACK, b"\x5a" * 0x4000)
        for i, name in enumerate(GPR + SIMD):
            write(uc, name, 0x3F800000 + i)
        for name in ("RBX", "RDI", "R13", "R15"):
            write(uc, name, ACTOR)
        write(uc, "R14", ACTOR + 0xF00)
        write(uc, "RBP", RSP + 0x400)
        write(uc, "RSP", RSP if caller else RSP - 8)
        write(uc, "RSI", 0x14)
        write(uc, "EFLAGS", 0x203)
        write(uc, "MXCSR", 0x1F80)
        if start == self.base + BLOCK_CONTACT:
            # Contacts use a real grid coordinate from session 063 and a synthetic native cell/object pair.
            cell, block = ACTOR + 0xA00, ACTOR + 0xB00
            uc.mem_write(RSP + 0x400 - 0x58, pack("<3i", 6, 28, 16))
            uc.mem_write(cell + 0x18, pack("<Q", block))
            uc.mem_write(block + 0xE0, pack("<I", 5))
            write(uc, "R14", cell)
        uc.emu_start(start, end, timeout=500000, count=256)
        assert read(uc, "RIP") == end, hex(start)
        # Exclude the return address written by a real CALL; compare the red zone and caller frame.
        return ([read(uc, name) for name in REGISTERS], self.actor_writes[:],
                bytes(uc.mem_read(RSP - 136, 128)), bytes(uc.mem_read(RSP, 0x400)))


def validate(output, eboot, timing_only=False):
    module = read_module(eboot)
    assert module["sha256"] == FINGERPRINT, f"Unsupported executable {module['sha256']}"
    image, segments, relocs, _, _, _ = map_eboot(module)
    records = [line.split() for line in output.splitlines()]
    assert records[0][0] == "image" and records[1][0] == "observe", output
    base = int(records[0][1], 16)
    observers = [int(value, 16) for value in records[1][1:]]
    triples = [record for record in records[2:] if len(record) == 3]
    sections = {kind: {int(rva, 16): bytes.fromhex(data) for label, rva, data in triples if label == kind}
                for kind in ("thunk", "original", "patch", "thunk60", "patch60", "recipthunk", "reciporiginal",
                             "recippatch", "reciptable")}
    validate_timing(sections, image, relocs, TIMING_BASE)
    validate_block_timing(sections, image, relocs, TIMING_BASE, base)
    if timing_only:
        return
    validate_grid(records, image, base)
    validate_recip(records, sections, image, relocs, base)
    for rva, expected in sections["original"].items():
        assert image[rva:rva + len(expected)] == expected, f"Patch fingerprint {rva:#x}"
    pristine = Guest(base, image, segments, relocs, {}, {}, [])
    for fps in (30, 60):
        thunks, patches = sections["thunk"].copy(), sections["patch"].copy()
        if fps == 60:
            assert sections["thunk60"] and sections["patch60"], "Missing experimental patch plan"
            thunks.update(sections["thunk60"])
            patches.update(sections["patch60"])
        patched = Guest(base, image, segments, relocs, thunks, patches, observers)
        compare(pristine, patched, observers, sections, image)
        print(f"Unicorn {fps} FPS patch plan: {len(CALLERS)} native callers, block contact and {len(ENTRY_RVAS)} entry thunks")


def compare(pristine, patched, observers, sections, image):
    base = pristine.base
    for caller in CALLERS:
        assert image[caller - 5] == 0xE8, hex(caller)
        helper = caller + unpack("<i", image[caller - 4:caller])[0]
        observer = observers[ACTION_RVAS.index(helper)]
        end = 0x1A366D if caller == 0x1A365E else caller
        assert pristine.run(base + caller - 5, base + end) == patched.run(base + caller - 5, base + end), hex(caller)
        assert patched.observed == [(observer, ACTOR, base + caller, 0x3F800000)], hex(caller)
    expected = pristine.run(base + BLOCK_CONTACT, base + BLOCK_COMMIT)
    assert (0x878, 4, 5) in expected[1] and (0x178, 4, 1) in expected[1], expected[1]
    assert patched.run(base + BLOCK_CONTACT, base + BLOCK_COMMIT) == expected
    assert patched.observed == [(observers[0], ACTOR, base + 0x1A365E, 5)]
    entry_block = min(sections["thunk"])
    stride = len(sections["thunk"][entry_block]) // len(ENTRY_RVAS)
    for index, (rva, length) in enumerate(zip(ENTRY_RVAS, PROLOGUES)):
        target = base + rva
        if index == 1:
            # The native headless test exercises the action-step observer. Here validate the thunk it calls.
            target = entry_block + stride + 16
        expected = pristine.run(base + rva, base + rva + length, caller=False)
        assert patched.run(target, base + rva + length, caller=False) == expected, hex(rva)
        assert patched.observed == [], hex(rva)


GRID, OWNER, MANAGER, FRAME, RETURN = 0x340000000, 0x350000000, 0x360000000, 0x370000000, 0x380000000


def map_range(uc, address, length, data=None):
    for page in range(address & ~4095, (address + length + 4095) & ~4095, 4096):
        try:
            uc.mem_map(page, 4096)
        except Exception:
            pass
    if data is not None:
        uc.mem_write(address, data)


def native_lookup(uc, lookup, x, y, z):
    write(uc, "RDI", GRID)
    write(uc, "RSI", x & 0xFFFFFFFF)
    write(uc, "RDX", y & 0xFFFFFFFF)
    write(uc, "RCX", z & 0xFFFFFFFF)
    write(uc, "R8", FRAME)
    write(uc, "RSP", RSP)
    uc.mem_write(RSP, pack("<Q", RETURN))
    uc.emu_start(lookup, RETURN, count=200)
    assert read(uc, "RIP") == RETURN
    return read(uc, "RAX") - GRID


def validate_grid(records, image, base):
    """The capture's grid chain and cell addresses against the game's own support check and cell lookup."""
    owner, check, lookup, manager = (int(value, 16) for value in next(r for r in records if r[0] == "grid")[1:])
    assert image[check:check + 3] == b"\x48\x8d\x3d", hex(check)
    assert check + 7 + unpack("<i", image[check + 3:check + 7])[0] == owner and owner != manager
    call = check + 63
    assert image[call] == 0xE8 and call + 5 + unpack("<i", image[call + 1:call + 5])[0] == lookup
    offsets = {(int(x), int(y), int(z)): int(o) for _, x, y, z, o in (r for r in records if r[0] == "cell")}
    uc = Uc(UC_ARCH_X86, UC_MODE_64)
    uc.mem_map(STACK, 0x4000)
    map_range(uc, FRAME - 0x1000, 0x2000)
    map_range(uc, START, 12, bytes.fromhex("31c931d2b8070000000f01d1"))
    write(uc, "CR4", read(uc, "CR4") | 0x40000)
    uc.emu_start(START, START + 12, count=4)
    map_range(uc, base + lookup, 0x120, bytes(image[lookup:lookup + 0x120]))
    map_range(uc, RETURN, 1, b"\xcc")
    wrapped_reads = 0
    for (x, y, z), offset in offsets.items():
        # Past an edge the game wraps to another cell; the capture reads that same in-grid cell.
        native = native_lookup(uc, base + lookup, x, y, z)
        assert native == offset and 0x38 <= offset < 0x38 + 48 * 0x2800, (x, y, z, native, offset)
        wrapped_reads += not (0 <= x < 16 and 0 <= y < 48 and 0 <= z < 16)
    assert wrapped_reads and all((x, 0, z) in offsets for x, z in ((-1, 16), (16, 17), (8, -2)))
    # Session 064 frame 2480: the climb completes at (8,14,12); the game tests the cell under it.
    map_range(uc, base + check, 72, bytes(image[check:check + 72]))
    map_range(uc, base + owner, 8, pack("<Q", OWNER))
    map_range(uc, base + manager, 8, pack("<Q", MANAGER))
    map_range(uc, OWNER + 0x78260, 8, pack("<Q", GRID))
    map_range(uc, MANAGER + 0x78260, 8, pack("<Q", 0))
    map_range(uc, ACTOR, 0x200)
    uc.mem_write(ACTOR + 0x138, pack("<3i", 8, 14, 12))
    write(uc, "R13", ACTOR)
    write(uc, "RBP", FRAME + 0xA50)
    write(uc, "RAX", 0)
    write(uc, "RSP", RSP)
    end = base + check + 68
    uc.emu_start(base + check, end, timeout=200000, count=200)
    assert read(uc, "RIP") == end and read(uc, "RAX") == GRID + offsets[(8, 13, 12)]
    # The capture of session 064 read the puzzle manager's +0x78260 instead: here no grid at all.
    assert unpack("<Q", uc.mem_read(MANAGER + 0x78260, 8))[0] != GRID
    print(f"Unicorn puzzle grid: {len(offsets)} cells match the native lookup, {wrapped_reads} of them past an edge "
          f"and wrapped as the game does; the support check reads the board owner at {owner:#x}")


MASK32 = 0xFFFFFFFF
GPR_ORDER = "RAX RCX RDX RBX RSP RBP RSI RDI R8 R9 R10 R11 R12 R13 R14 R15".split()
# shadPS4's XOR values per table index (src/core/cpu_patches.cpp).
RSQRT_XOR = (0, 0x800, 0x1800, 0x1000, 0x7000, 0x3000, 0xF000, 0x3800, 0x7800, 0x3F800, 0xF800, 0x1F800, 0x1F000,
             0x7F000, 0x3F000, 0xFF000, 0xFF800, 0x7F800, 0x1FF800, 0x3FF800, 0x1FF000, 0x7FF800)
RCP_XOR = (0, 0x1000, 0x800, 0x1800, 0x3000, 0x7000, 0x3800, 0x7800, 0xF800, 0xF000, 0x7F800, 0x3F800, 0xFF000,
           0x1F000, 0x1FF800, 0x1F800, 0xFF800)
# What Intel processors give for these inputs; elsewhere a stand-in estimate (the checks only need a fixed one).
INTEL_RSQRT = {0x3F800000: 0x3F7FF000, 0x40000000: 0x3F34F800, 0x40400000: 0x3F13C800, 0x3F000000: 0x3FB4F800}
INTEL_RCP = {0x3F800000: 0x3F7FF000, 0x40000000: 0x3EFFF000, 0x40400000: 0x3EAAA000, 0x3F000000: 0x3FFFF000}
NORMALIZE, PULL_END, ANCHOR_CALL = 0x432FE0, 0x1A1557, 0x1A15A7


def f32(bits):
    return unpack("<f", pack("<I", bits & MASK32))[0]


def b32(value):
    if math.isnan(value):
        return 0xFFC00000
    try:
        return unpack("<I", pack("<f", value))[0]
    except OverflowError:
        return 0x7F800000 if value > 0 else 0xFF800000


def intel_estimate(rsqrt, bits):
    known = (INTEL_RSQRT if rsqrt else INTEL_RCP).get(bits)
    if known is not None:
        return known
    value = f32(bits)
    if math.isnan(value):
        return bits | 0x400000
    if rsqrt:
        exact = math.inf if value == 0 else math.nan if value < 0 else 0.0 if math.isinf(value) else 1 / math.sqrt(value)
    else:
        exact = math.copysign(math.inf, value) if value == 0 else math.copysign(0.0, value) if math.isinf(value) else 1 / value
    return b32(exact) & ~0xFFF if math.isfinite(exact) and exact else b32(exact)


class VexShim:
    """Unicorn 2.1.4 (QEMU 5) runs VEX encodings as legacy SSE: it drops the extra source and lacks VPERMILPS and
    VBLENDVPS. The packed single instructions these checks reach run here, lane by lane, with float32 rounding (a
    double result rounded once is exact for +, - and *); RSQRTPS/RCPPS take the chosen estimate."""

    OPS = {(1, 0, 0x58): "add", (1, 0, 0x59): "mul", (1, 0, 0x5C): "sub", (1, 0, 0xC2): "cmp", (1, 0, 0x52): "rsqrt",
           (1, 0, 0x53): "rcp", (3, 1, 0x04): "permil", (3, 1, 0x4A): "blendv"}

    def __init__(self, uc, ranges, estimate):
        self.uc, self.estimate, self.count = uc, estimate, 0
        for begin, end in ranges:
            uc.hook_add(UC_HOOK_CODE, self.step, begin=begin, end=end - 1)

    def xmm(self, n):
        return read(self.uc, f"XMM{n}")

    def step(self, uc, address, _size, _data):
        code = bytes(uc.mem_read(address, 16))
        if code[0] == 0xC5:
            r, xb, bb, m, vvvv, wide, pp, at = code[1] >> 7 ^ 1, 0, 0, 1, (~code[1] >> 3) & 15, code[1] >> 2 & 1, code[1] & 3, 2
        elif code[0] == 0xC4:
            r, xb, bb, m = code[1] >> 7 ^ 1, code[1] >> 6 & 1 ^ 1, code[1] >> 5 & 1 ^ 1, code[1] & 31
            vvvv, wide, pp, at = (~code[2] >> 3) & 15, code[2] >> 2 & 1, code[2] & 3, 3
        else:
            return
        op = self.OPS.get((m, pp, code[at]))
        if op is None:
            return
        assert not wide, f"256-bit VEX at {address:#x}"
        modrm = code[at + 1]
        at += 2
        dst, mod, rm = (modrm >> 3 & 7) | r << 3, modrm >> 6, modrm & 7
        memory, rip_relative = None, False
        if mod != 3:
            if rm == 4:
                sib = code[at]
                at += 1
                index, base = (sib >> 3 & 7) | xb << 3, (sib & 7) | bb << 3
                memory = (read(uc, GPR_ORDER[index]) << (sib >> 6)) if index != 4 else 0
                if (base & 7) == 5 and mod == 0:
                    memory += unpack("<i", code[at:at + 4])[0]
                    at += 4
                else:
                    memory += read(uc, GPR_ORDER[base])
            elif rm == 5 and mod == 0:
                memory, rip_relative = unpack("<i", code[at:at + 4])[0], True
                at += 4
            else:
                memory = read(uc, GPR_ORDER[rm | bb << 3])
            if mod == 1:
                memory += unpack("<b", code[at:at + 1])[0]
                at += 1
            elif mod == 2:
                memory += unpack("<i", code[at:at + 4])[0]
                at += 4
        immediate = None
        if op in ("cmp", "permil", "blendv"):
            immediate = code[at]
            at += 1
        if rip_relative:
            memory += address + at
        operand = (self.xmm((rm | bb << 3)) if memory is None
                   else int.from_bytes(bytes(uc.mem_read(memory & (2**64 - 1), 16)), "little"))
        first = self.xmm(vvvv)
        lane = lambda value, i: (value >> (32 * i)) & MASK32
        out = 0
        for i in range(4):
            a, b = lane(first, i), lane(operand, i)
            if op in ("add", "mul", "sub"):
                fa, fb = f32(a), f32(b)
                bits = b32(fa + fb if op == "add" else fa * fb if op == "mul" else fa - fb)
            elif op == "cmp":
                fa, fb = f32(a), f32(b)
                unordered = math.isnan(fa) or math.isnan(fb)
                bits = MASK32 if (fa == fb, fa < fb, fa <= fb, unordered, not fa == fb, not fa < fb, not fa <= fb,
                                  not unordered)[immediate & 7] else 0
            elif op in ("rsqrt", "rcp"):
                bits = self.estimate(op == "rsqrt", b)
            elif op == "permil":
                bits = lane(operand, immediate >> (2 * i) & 3)
            else:
                bits = b if lane(self.xmm(immediate >> 4), i) >> 31 else a
            out |= bits << (32 * i)
        write(uc, f"XMM{dst}", out)
        write(uc, "RIP", address + at)
        self.count += 1


def recip_tables(rows):
    """The full tables from the exported rows, by the rule src/jaguar_recip.c documents."""
    even, odd, rcp = rows[0], rows[1], rows[2]
    rsqrt_table, rcp_table = bytearray(1 << 21), bytearray(1 << 21)
    for index in range(1 << 20):
        exponent, mantissa = index >> 12, index & 0xFFF
        if 0 < exponent < 255:
            rsqrt_table[index] = (odd if exponent & 1 else even)[mantissa]
        if 0 < exponent < 253:
            rcp_table[index] = rcp_table[index | 1 << 20] = rcp[mantissa]
    return bytes(rsqrt_table), bytes(rcp_table)


def validate_recip(records, sections, image, relocs, base):
    """Session 065 on the real executable: the pull direction's normalize and the pull end's hang anchor with Intel
    estimates, unpatched and patched; then every patched window against the original with Jaguar estimates."""
    rsqrt_at, rcp_at = (int(value, 16) for value in next(r for r in records if r[0] == "recip")[1:])
    (block_at, block), = sections["recipthunk"].items()
    rows = {index: data for index, data in sections["reciptable"].items()}
    tables = recip_tables(rows)
    assert block[:88] == b"".join(pack("<I", v) for v in RSQRT_XOR) and \
        block[88:156] == b"".join(pack("<I", v) for v in RCP_XOR), "XOR values"
    for rva, original in sections["reciporiginal"].items():
        assert image[rva:rva + len(original)] == original, f"Jaguar estimate fingerprint {rva:#x}"
    windows = {rva: len(original) for rva, original in sections["reciporiginal"].items() if any(b != 0x90 for b in original)}
    assert len(windows) == 49 and len(sections["recippatch"]) == 51, (len(windows), len(sections["recippatch"]))
    xor_of = lambda rsqrt, bits: (RSQRT_XOR[tables[0][bits >> 11]] if rsqrt else RCP_XOR[tables[1][bits >> 11]])
    jaguar_estimate = lambda rsqrt, bits: intel_estimate(rsqrt, bits) ^ xor_of(rsqrt, bits)
    size = (len(image) + 0xFFFF) & ~0xFFFF

    def machine(patched, estimate):
        uc = Uc(UC_ARCH_X86, UC_MODE_64)
        uc.mem_map(base, size)
        uc.mem_write(base, bytes(image))
        for rva, kind, value, _ in relocs:
            if kind == 0:
                uc.mem_write(base + rva, pack("<Q", base + value))
        if patched:
            for rva, data in sections["recippatch"].items():
                uc.mem_write(base + rva, data)
        uc.mem_map(block_at, len(block))
        uc.mem_write(block_at, block)
        for at, table in ((rsqrt_at, tables[0]), (rcp_at, tables[1])):
            uc.mem_map(at, len(table))
            uc.mem_write(at, table)
        uc.mem_map(ACTOR, 4096)
        uc.mem_map(STACK, 0x4000)
        map_range(uc, START, 12, bytes.fromhex("31c931d2b8070000000f01d1"))
        write(uc, "CR4", read(uc, "CR4") | 0x40000)
        uc.emu_start(START, START + 12, count=4)
        map_range(uc, RETURN, 1, b"\xcc")
        shim = VexShim(uc, ((base, base + size), (block_at, block_at + len(block))), estimate)
        return uc, shim

    def stop(uc, start, end):
        uc.emu_start(start, end, timeout=5_000_000, count=100_000)
        assert read(uc, "RIP") == end, f"stopped at {read(uc, 'RIP'):#x}, not {end:#x}"

    episodes = (((-1.0, 0.0, 0.0), (4, 17, 13), "ffff7fbf0000000000000000"),
                ((0.0, 0.0, -1.0), (7, 18, 12), "0000000000000000ffff7fbf"))
    for patched in (False, True):
        uc, shim = machine(patched, intel_estimate)
        for direction, target, captured in episodes:
            uc.mem_write(ACTOR + 0x160, pack("<4f", *direction, 0.0))
            uc.mem_write(ACTOR + 0x138, pack("<3i", *target))
            write(uc, "RDI", ACTOR + 0x160)
            write(uc, "RSI", ACTOR + 0x160)
            write(uc, "RSP", RSP)
            uc.mem_write(RSP, pack("<Q", RETURN))
            stop(uc, base + NORMALIZE, RETURN)
            vector = bytes(uc.mem_read(ACTOR + 0x160, 12))
            write(uc, "R13", ACTOR)
            write(uc, "RSP", RSP)
            stop(uc, base + PULL_END, base + ANCHOR_CALL)
            anchor = tuple(unpack("<i", pack("<I", read(uc, name) & MASK32))[0] for name in ("RSI", "RDX", "RCX"))
            offset = tuple(-1 if d < 0 else 0 for d in direction)
            if patched:
                assert vector == pack("<3f", *direction), vector.hex()
                assert anchor == tuple(t - o for t, o in zip(target, offset)), anchor
            else:
                assert vector.hex() == captured, vector.hex()
                assert anchor == target, anchor
        assert shim.count, "no VEX instruction emulated"

    rng = random.Random(0x065)
    original, _ = machine(False, jaguar_estimate)
    patched, _ = machine(True, intel_estimate)
    for rva, length in sorted(windows.items()):
        for _round in range(4):
            state = [((rng.randrange(40) + 107) << 23 | rng.randrange(1 << 23)) for _ in range(64)]
            results = []
            for uc in (original, patched):
                for n in range(16):
                    write(uc, f"XMM{n}", sum(state[4 * n + i] << (32 * i) for i in range(4)))
                for i, name in enumerate(GPR_ORDER):
                    write(uc, name, 0x1000 + i)
                write(uc, "RSP", RSP)
                write(uc, "EFLAGS", 0x246)
                uc.mem_write(RSP - 0x100, b"\x5a" * 0x200)
                stop(uc, base + rva, base + rva + length)
                results.append(([read(uc, f"XMM{n}") for n in range(16)], [read(uc, n) for n in GPR_ORDER],
                                read(uc, "EFLAGS"), bytes(uc.mem_read(RSP - 128, 0x180))))
            assert results[0] == results[1], f"Jaguar estimate window {rva:#x}"
    print(f"Unicorn Jaguar estimates: session 065's pull direction normalizes to 0.99999994 and anchors on the target "
          f"cell unpatched, exactly 1.0 and one cell over patched; {len(windows)} patched windows match the original "
          f"with Jaguar estimates")


def image_machine(image, relocs, base, patches):
    uc = Uc(UC_ARCH_X86, UC_MODE_64)
    uc.mem_map(base, (len(image) + 0xFFFF) & ~0xFFFF)
    uc.mem_write(base, bytes(image))
    for rva, kind, value, _ in relocs:
        if kind == 0:
            uc.mem_write(base + rva, pack("<Q", base + value))
    for rva, data in patches.items():
        uc.mem_write(base + rva, data)
    uc.mem_map(ACTOR, 4096)
    uc.mem_map(STACK, 0x4000)
    map_range(uc, CONTEXT, 0x10000)
    map_range(uc, START, 12, bytes.fromhex("31c931d2b8070000000f01d1"))
    write(uc, "CR4", read(uc, "CR4") | 0x40000)
    uc.emu_start(START, START + 12, count=4)
    return uc


CONTEXT, TIMING_BASE = 0x390000000, 0x800000000
APP, APP_SLOT = ACTOR, ACTOR + 0x800
APP_INIT, APP_INIT_END, APP_CLOCK, APP_CLOCK_END = 0xDDD32, 0xDDD5C, 0xDE9B3, 0xDE9F1
PLAY_COUNTER, PLAY_COUNTER_END = 0xDE6BD, 0xDE6D6
SYNC_COMPARE, SYNC_COMPARE_END = 0x33496F, 0x334978
EVENT_COMPARES = (0xAB5B9, 0xAB5D5, 0xABA49, 0xABA65, 0x129FDC, 0x12A009)
GAIN_SITES = (0x2044FC, 0x2CAFE4, 0x2CB3D2, 0x2D9848, 0x2DFD32, 0x2FB29D)
REPEAT, REPEAT_END = 0x18EA03, 0x18EA52
ZF = 1 << 6


def run_window(uc, start, end, **registers):
    write(uc, "RSP", RSP)
    for name, value in registers.items():
        write(uc, name, value)
    uc.emu_start(start, end, timeout=1_000_000, count=200)
    assert read(uc, "RIP") == end, f"stopped at {read(uc, 'RIP'):#x}, not {end:#x}"


def app_field(uc, offset):
    return f32(unpack("<I", uc.mem_read(APP + offset, 4))[0])


def app_seconds(uc, base, hz, slow_target=None):
    """One second of the app clock at hz frames: the game clock's advance and the eased step over the base step."""
    uc.mem_write(APP, bytes(0x100))
    run_window(uc, base + APP_INIT, base + APP_INIT_END, RBX=APP)
    step = app_field(uc, 0x64)
    if slow_target is not None:
        uc.mem_write(APP + 0x10, pack("<I", 1))
        uc.mem_write(APP + 0x74, pack("<f", step * slow_target))
    uc.mem_write(APP_SLOT, pack("<Q", APP))
    for _ in range(hz):
        run_window(uc, base + APP_CLOCK, base + APP_CLOCK_END, RBX=APP_SLOT)
    return app_field(uc, 0x6C), app_field(uc, 0x70) / step, step


def first_frame(hz, done, limit_seconds=10):
    for frame in range(1, hz * limit_seconds + 1):
        if done(frame):
            return frame
    raise AssertionError("never completed")


def validate_timing(sections, image, relocs, base):
    """Equal elapsed time, not equal frames: A the original game at 30 FPS, C the production 60 FPS (Experimental)
    bytes at 60. B, the previous 60 FPS revision, has the same guest bytes as C: the two differ only in host decisions
    (which puzzle stages the 30 Hz command dispatch, idle and tap release cover), checked by the native tests."""
    for rva, data in sections["patch60"].items():
        original = sections["original"].get(rva)
        assert original is None or len(original) == len(data), f"patch60 {rva:#x}"
    machines = {30: image_machine(image, relocs, base, {}), 60: image_machine(image, relocs, base, sections["patch60"])}
    lines, divergences = [], []

    def compare(label, a_ms, c_ms, tolerance_ms=0.0):
        lines.append(f"  {label}: A {a_ms:.2f} ms | C {c_ms:.2f} ms | C/A {c_ms / a_ms:.4f}")
        if abs(c_ms - a_ms) > tolerance_ms + 1e-6:
            divergences.append(label)

    clocks = {hz: app_seconds(machines[hz], base, hz) for hz in (30, 60)}
    assert abs(clocks[30][2] - 1 / 30) < 1e-7 and abs(clocks[60][2] - 1 / 60) < 1e-7, clocks
    compare("game clock over 1 s", clocks[30][0] * 1000, clocks[60][0] * 1000, 0.01)
    slow = {hz: app_seconds(machines[hz], base, hz, 0.25) for hz in (30, 60)}
    lines.append(f"  slow motion eased step after 1 s (target 0.25): A {slow[30][1]:.5f} | C {slow[60][1]:.5f}")
    assert abs(slow[30][1] - slow[60][1]) < 1e-4, slow
    # A finer clock integrates the same easing curve: the game clock may lead by under half a 30 Hz step.
    compare("game clock over 1 s of slow-motion easing", slow[30][0] * 1000, slow[60][0] * 1000, 1000 / 60)
    for rva in GAIN_SITES:
        for hz in (30, 60):
            data = machines[hz].mem_read(base + rva + 3, 4)
            gain = f32(unpack("<I", data)[0])
            assert abs((1 - gain) ** (hz // 30) - 0.9) < 1e-6, (hex(rva), hz, gain)

    def play_counter(hz):
        uc, counter = machines[hz], 0
        for _ in range(hz):
            uc.mem_write(APP + 0x7C, pack("<I", counter))
            uc.mem_write(APP + 0x10, pack("<I", 0))
            run_window(uc, base + PLAY_COUNTER, base + PLAY_COUNTER_END, RBX=APP, RDX=0)
            counter = read(uc, "RCX") & MASK32
        return counter
    counts = {hz: play_counter(hz) for hz in (30, 60)}
    lines.append(f"  play counter over 1 s: A {counts[30]} | C {counts[60]}")
    assert counts[30] == counts[60] == 60, counts

    def sync_done(hz, argument):
        def done(frames):
            run_window(machines[hz], base + SYNC_COMPARE, base + SYNC_COMPARE_END, RBX=frames, RAX=argument)
            return read(machines[hz], "RAX") & 0xFF == 1
        return done
    for argument in (1, 2, 3, 5, 10, 15, 30, 60, 120):
        compare(f"SYNC {argument}", first_frame(30, sync_done(30, argument)) * 1000 / 30,
                first_frame(60, sync_done(60, argument)) * 1000 / 60)

    def event_done(hz, rva):
        def done(frames):
            run_window(machines[hz], base + rva, base + rva + 3, RAX=frames)
            return bool(read(machines[hz], "EFLAGS") & ZF)
        return done
    for rva in EVENT_COMPARES:
        assert image[rva:rva + 2] == b"\x83\xf8", hex(rva)
        compare(f"event frame check {rva:#x}", first_frame(30, event_done(30, rva)) * 1000 / 30,
                first_frame(60, event_done(60, rva)) * 1000 / 60)

    def repeat_done(hz):
        uc, frame = machines[hz], CONTEXT + 0x9000
        uc.mem_write(CONTEXT + 0x8928, pack("<II", 1, 0))

        def done(_frames):
            uc.mem_write(frame - 0x4C, pack("<I", 0))
            run_window(uc, base + REPEAT, base + REPEAT_END, RBX=CONTEXT, RBP=frame, R15=1)
            return unpack("<I", uc.mem_read(frame - 0x4C, 4))[0] == 1
        return done
    compare("held direction repeat onset", first_frame(30, repeat_done(30)) * 1000 / 30,
            first_frame(60, repeat_done(60)) * 1000 / 60)

    recip = recip_windows()
    for rva, data in sections["patch60"].items():
        assert not any(rva < start + length and start < rva + len(data) for start, length in recip), hex(rva)
    print("Unicorn timing, equal elapsed time (A original 30 FPS, C 60 FPS (Experimental); B has C's guest bytes):")
    for line in lines:
        print(line)
    print(f"  {len(sections['patch60'])} 60 FPS patches clear of the {len(recip)} Jaguar estimate windows; "
          f"first divergence: {divergences[0] if divergences else 'none'}")
    assert not divergences, divergences


MOVE_STEP, MOVE_COUNTER_WRITE, MOVE_COMMIT = 0x1C1A10, 0x1C1AF9, 0x1C2E80
MOVE_LINEAR_RETURN, MOVE_EASED_RETURN = 0x1C1B29, 0x1C1B30
NORMALIZE, SCALE, STACK_GUARD = 0x432FE0, 0x432C20, 0x83F688
STAGE_COMPARE, STAGE_QUIET, STAGE_FIRE = 0x22A11C, 0x22A12D, 0x22A1A5
FALL_DELAYS = (0x22A2EA, 0x22A344, 0x22A3A4, 0x22A404, 0x22A464)
BOARD, BLOCK_OBJECT, BLOCK_VTABLE, BLOCK_STUB = 0x3A0000000, CONTEXT + 0x1000, CONTEXT + 0x3000, CONTEXT + 0x3800
BLOCK_RETURN, GUARD = CONTEXT + 0x3900, CONTEXT + 0x3A00


def timing_thunks(sections, host_base, base, size):
    """The exported 60 FPS thunks at their own address, their jumps into the exporter's image moved onto `base`."""
    (address, code), = sections["thunk60"].items()
    code = bytearray(code)
    for at in range(len(code) - 13):
        if code[at:at + 6] == b"\xff\x25\x00\x00\x00\x00":
            target = unpack("<Q", code[at + 6:at + 14])[0]
            if host_base <= target < host_base + size:
                code[at + 6:at + 14] = pack("<Q", target - host_base + base)
    return address, bytes(code)


def run_to(uc, start, ends, **registers):
    """Run from `start` until one of `ends`; the address reached."""
    reached = []

    def stop(uc_, address, _size, _data):
        reached.append(address)
        uc_.emu_stop()
    hooks = [uc.hook_add(UC_HOOK_CODE, stop, begin=end, end=end) for end in ends]
    write(uc, "RSP", RSP)
    for name, value in registers.items():
        write(uc, name, value)
    uc.emu_start(start, 0, timeout=1_000_000, count=20_000)
    for hook in hooks:
        uc.hook_del(hook)
    assert reached and reached[0] in ends, f"stopped at {read(uc, 'RIP'):#x}"
    return reached[0]


def block_machine(image, relocs, base, patches, thunk):
    uc = image_machine(image, relocs, base, patches)
    if thunk:
        map_range(uc, thunk[0], len(thunk[1]), thunk[1])
    map_range(uc, BOARD, 0x80000)
    uc.mem_write(base + STACK_GUARD, pack("<Q", GUARD))
    uc.mem_write(BLOCK_VTABLE + 0x50, pack("<Q", BLOCK_STUB))
    uc.mem_write(BLOCK_STUB, b"\xc3")
    uc.mem_write(BLOCK_RETURN, b"\xcc")

    def vector(uc_, address, _size, _data):
        # Unicorn 2.1.4 has no VEX vpermilps: normalize and scale a vector at rsi into rdi in float32, as the game.
        f = lambda v: unpack("<f", pack("<f", v))[0]
        rdi, rsi = read(uc_, "RDI"), read(uc_, "RSI")
        src = unpack("<4f", uc_.mem_read(rsi, 16))
        if address == base + NORMALIZE:
            dot = f(f(f(src[0] * src[0]) + f(src[1] * src[1])) + f(src[2] * src[2]))
            e = f(1 / math.sqrt(dot)) if dot else 0.0
            for _ in range(2):
                e = f(f(f(0.5) * e) * f(f(3.0) - f(f(dot * e) * e)))
            out = [f(v * e) for v in src]
        else:
            out = [f(v * f32(read(uc_, "XMM0") & MASK32)) for v in src]
        uc_.mem_write(rdi, pack("<4f", *out))
        rsp = read(uc_, "RSP")
        write(uc_, "RIP", unpack("<Q", uc_.mem_read(rsp, 8))[0])
        write(uc_, "RSP", rsp + 8)
    for rva in (NORMALIZE, SCALE):
        uc.hook_add(UC_HOOK_CODE, vector, begin=base + rva, end=base + rva)
    return uc


def move_run(uc, base, hz, speed, eased):
    """Board updates of the block move step 0x1c1a10 at `hz`: the commit's update, the eased fraction after each
    update, and the instruction that writes the move counter."""
    uc.mem_write(BLOCK_OBJECT, bytes(0x400))
    uc.mem_write(BLOCK_OBJECT, pack("<Q", BLOCK_VTABLE))
    uc.mem_write(BLOCK_OBJECT + 0x108, pack("<3i", 8, 18, 13))
    uc.mem_write(BLOCK_OBJECT + 0xEF, bytes([0x10 if eased else 0]))
    fractions, writers = {}, set()
    state = {"update": 0}

    def fraction(uc_, _address, _size, _data):
        fractions[state["update"]] = f32(read(uc_, "XMM0") & MASK32)

    def counter(uc_, _access, _address, _size, _value, _data):
        writers.add(read(uc_, "RIP") - base)
    hooks = [uc.hook_add(UC_HOOK_CODE, fraction, begin=base + end, end=base + end)
             for end in (MOVE_LINEAR_RETURN, MOVE_EASED_RETURN)]
    hooks.append(uc.hook_add(UC_HOOK_MEM_WRITE, counter, begin=BLOCK_OBJECT + 0x1D0, end=BLOCK_OBJECT + 0x1D3))
    commit = None
    for update in range(1, hz * 10 + 1):
        state["update"] = update
        uc.mem_write(RSP, pack("<Q", BLOCK_RETURN))
        uc.reg_write(reg("XMM0"), unpack("<I", pack("<f", speed))[0])
        if run_to(uc, base + MOVE_STEP, (BLOCK_RETURN, base + MOVE_COMMIT), RDI=BLOCK_OBJECT, RSI=MASK32, RDX=0,
                  RCX=0) == base + MOVE_COMMIT:
            commit = update
            break
    for hook in hooks:
        uc.hook_del(hook)
    return commit, fractions, writers


def validate_block_timing(sections, image, relocs, base, host_base):
    """Equal elapsed time for the board's frame counters: A the original at 30 board updates a second, B the original
    at 60 (the previous 60 FPS revision), C the production 60 FPS (Experimental) bytes at 60."""
    thunk = timing_thunks(sections, host_base, base, len(image))
    a_b = block_machine(image, relocs, base, {}, None)
    c = block_machine(image, relocs, base, sections["patch60"], thunk)
    lines, divergences = [], []
    for speed, label in ((150 / 14.25, "pull, 14 updates"), (150 / 14.75, "push, 14 updates"),
                         (15.0, "fall, 10 updates")):
        for eased in (False, True):
            a, b, cc = move_run(a_b, base, 30, speed, eased), move_run(a_b, base, 60, speed, eased), \
                move_run(c, base, 60, speed, eased)
            ms = (a[0] * 1000 / 30, b[0] * 1000 / 60, cc[0] * 1000 / 60)
            same = all(cc[1][2 * k] == fraction for k, fraction in a[1].items())
            lines.append(f"  block move ({label}{', eased' if eased else ''}): commit A {ms[0]:.2f} ms | B {ms[1]:.2f} "
                         f"ms | C {ms[2]:.2f} ms; C's fraction at every shared instant {'equal' if same else 'DIFFERS'}")
            assert a[2] == b[2] == cc[2] == {MOVE_COUNTER_WRITE}, (a[2], b[2], cc[2])
            if abs(ms[2] - ms[0]) > 1e-6 or not same:
                divergences.append(label)
            assert abs(ms[1] - ms[0] / 2) < 1e-6, ms

    def stage_fire(uc, hz, threshold):
        def done(count):
            uc.mem_write(BOARD + 0x781D4, pack("<i", count))
            uc.reg_write(reg("XMM0"), unpack("<I", pack("<f", threshold))[0])
            return run_to(uc, base + STAGE_COMPARE, (base + STAGE_QUIET, base + STAGE_FIRE), R14=BOARD,
                          EFLAGS=0x246) == base + STAGE_FIRE
        return first_frame(hz, done)
    for threshold in (0, 5, 90, 270):
        times = (stage_fire(a_b, 30, threshold) * 1000 / 30, stage_fire(a_b, 60, threshold) * 1000 / 60,
                 stage_fire(c, 60, threshold) * 1000 / 60)
        lines.append(f"  stage timer {threshold}: A {times[0]:.2f} ms | B {times[1]:.2f} ms | C {times[2]:.2f} ms")
        if abs(times[2] - times[0]) > 1e-6:
            divergences.append(f"stage timer {threshold}")

    def fall_start(uc, hz, site, slot):
        uc.mem_write(BOARD + 0x78068 + 4 * slot, pack("<I", 0))
        target = site + 22 + image[site + 21]
        return first_frame(hz, lambda _update: run_to(uc, base + site, (base + site + 22, base + target),
                                                      R14=BOARD) == base + site + 22)
    for slot, site in enumerate(FALL_DELAYS):
        times = (fall_start(a_b, 30, site, slot) * 1000 / 30, fall_start(a_b, 60, site, slot) * 1000 / 60,
                 fall_start(c, 60, site, slot) * 1000 / 60)
        lines.append(f"  unsupported block fall delay {slot}: A {times[0]:.2f} ms | B {times[1]:.2f} ms | "
                     f"C {times[2]:.2f} ms")
        if abs(times[2] - times[0]) > 1e-6:
            divergences.append(f"fall delay {slot}")
    print("Unicorn block timing, equal elapsed time (A original 30 FPS, B original at 60, C 60 FPS (Experimental)):")
    for line in lines:
        print(line)
    print(f"  B: the move counter write at {MOVE_COUNTER_WRITE:#x} runs every 60 Hz board update, so the commit "
          f"compare at 0x1c1b67 takes the commit branch at half the time; first C divergence: "
          f"{divergences[0] if divergences else 'none'}")
    assert not divergences, divergences


def recip_windows():
    source = (Path(__file__).resolve().parents[1] / "src" / "jaguar_recip.c").read_text(encoding="utf-8")
    table = source[source.index("kSites[CFB_RECIP_SITE_COUNT]"):]
    table = table[:table.index("};")]
    sites = re.findall(r"\{0x([0-9a-f]+), 0x([0-9a-f]+), (\d+),", table)
    assert len(sites) == 49, len(sites)
    windows = [(int(window, 16), int(length)) for window, _, length in sites]
    return windows + [(int(relay, 16), 14) for _, relay, _ in sites if int(relay, 16)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("eboot", type=Path)
    parser.add_argument("headless_test", type=Path)
    parser.add_argument("--timing-only", action="store_true",
                        help="only the equal-elapsed-time comparison of the 60 FPS timing patches")
    args = parser.parse_args()
    if not args.eboot.is_file():
        print("Unicorn gameplay probe NOT EXECUTED (USA 1.00 eboot.bin unavailable)", file=sys.stderr)
        return 77
    result = subprocess.run([args.headless_test, "--export-unicorn-probe"], text=True, capture_output=True, timeout=20)
    if result.returncode:
        print(result.stderr or result.stdout, file=sys.stderr)
        return result.returncode
    validate(result.stdout, args.eboot, args.timing_only)
    scope = "timing only; probe thunks, grid and Jaguar estimates NOT EXECUTED" if args.timing_only else FINGERPRINT
    print(f"Unicorn gameplay probe OK ({scope})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
