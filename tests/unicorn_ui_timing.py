"""Equal elapsed time for the interface: the game pad's repeat, the shared tween and the 30 Hz frame gates of the
dialog, the Autoplay panel, the options menu, the saving icon, the rankings, the game over panel, the Rapunzel stage
map and the other counted interface animations. A is the
original executable at 30 FPS, B the original at the rate (the uncorrected behaviour), C the production bytes at the
rate, whose interface clock (cfb_timing_ui_advance, host code) answers here from the same arithmetic."""

import math
from struct import pack, unpack

from unicorn import UC_HOOK_CODE

PAD_MODULE, PAD_ENDS = 0x169C20, (0x169D75, 0x169D94, 0x169DA9)
PAD_STATES, PAD_STICKS, PAD_BUTTONS = 0xB54B40, 0xD45730, 0xD45738
FRAMEWORK = 0xD45740
TWEEN_INIT, TWEEN_UPDATE = 0x809C0, 0x80A40
DIALOG_INPUT, DIALOG_INPUT_ENDS = 0xA4399, (0xA43A7, 0xA44A5)
DIALOG_FRAMES, DIALOG_FRAMES_END = 0xA44B3, 0xA44CA
# start, the ends it may reach, the object register, initial fields, recorded fields and how each compares:
# v as the original's frame for the same 30 Hz tick; c (a counter ticking on an interval's last frame) at each
# interval's end; t (an event) on a tick's first frame and 0 on the others; e (a per-frame step) at instants both clocks share, after the frame, moving every frame until it
# settles. The slides end where the original decides whether the panel arrived.
GATES = {
    "Autoplay pulse (slide in)": (0x2F6D05, (0x2F6E34, 0x2F7104), "R15", {0x30: ("<i", 0), 0x38: ("<f", -400.0)},
                                  ((0x30, "<i", "c"), (0x34, "<f", "v"), (0x38, "<f", "e"))),
    "Autoplay pulse": (0x2F6D2B, (0x2F6E7A,), "R15", {0x30: ("<i", 0)}, ((0x30, "<i", "c"), (0x34, "<f", "v"))),
    "Autoplay pulse (slide out)": (0x2F6D51, (0x2F70FC, 0x2F7104), "R15", {0x30: ("<i", 0), 0x38: ("<f", 0.0)},
                                   ((0x30, "<i", "c"), (0x34, "<f", "v"), (0x38, "<f", "e"))),
    "Autoplay blink": (0x2F711A, (0x2F7139,), "R15", {0x50: ("<i", 0)}, ((0x50, "<i", "v"),)),
    "Autoplay banner": (0x2F6A66, (0x2F6B38,), "R15", {0x54: ("<i", 0)},
                        ((0x54, "<i", "v"), (0x58, "<H", "v"), (0x5C, "<f", "v"), (0x2C, "<i", "v"))),
    "dialog opening": (0xA3BD8, (0xA424E, 0xA3FB7, 0xA44A5), "R15", {0xF4: ("<i", 0)}, ((0xF4, "<i", "v"),)),
    "dialog closing": (0xA3F95, (0xA424E, 0xA3FB7, 0xA44A5), "R15", {0xF4: ("<i", 0)}, ((0xF4, "<i", "v"),)),
    "dialog frames": (0xA44B3, (0xA44CA,), "R15", {0xE8: ("<i", 0)}, ((0xE8, "<i", "v"),)),
    "dialog auto close": (0xA4445, (0xA44A5, 0xA445D), "R15", {0x174: ("<i", 0)}, ((0x174, "<i", "v"),)),
    "options cursor pulse": (0x46392, (0x463FB,), "RBX", {0x200: ("<i", 0)}, ((0x200, "<i", "c"), (0x204, "<f", "v"))),
    "options glow": (0x46FCA, (0x47029,), "RBX", {0x148: ("<i", 0)}, ((0x148, "<i", "c"), (0x14C, "<B", "v"))),
    "options fade in": (0x45EB0, (0x45F63,), "RDI", {0x130: ("<i", 0)},
                        ((0x130, "<i", "v"), (0x134, "<i", "v"), (0x138, "<B", "v"))),
    "options fade out": (0x45EB0, (0x45F63,), "RDI", {0x130: ("<i", 1)},
                         ((0x130, "<i", "v"), (0x134, "<i", "v"), (0x138, "<B", "v"))),
    "options fade": (0x45EB0, (0x45F63,), "RDI", {0x130: ("<i", 5)},
                     ((0x130, "<i", "v"), (0x134, "<i", "v"), (0x138, "<B", "v"))),
    "saving pulse": (0xA657B, (0xA659F,), "R15", {0x28: ("<i", 0)}, ((0x28, "<i", "c"), ("XMM0", "<f", "v"))),
    "title intro": (0x17A869, (0x17A973,), "R12", {0x3F8: ("<i", 0)},
                    ((0x3F8, "<i", "v"), (0x400, "<B", "v"), (0x401, "<B", "v"), (0x402, "<B", "v"), (0x403, "<B", "v"))),
    "title exit": (0x17A8C2, (0x17A973,), "R12", {0x3F8: ("<i", 0)}, ((0x3F8, "<i", "v"), (0x3FC, "<f", "v"))),
    "puzzle trail": (0x276234, (0x27629D,), "R12", {0xA78: ("<i", 0)}, ((0xA78, "<i", "v"),)),
    "tutorial prompt": (0x14CC4C, (0x14CC62,), "R14", {0x54: ("<i", 0)}, ((0x54, "<i", "v"),)),
    "popup closing": (0xF19B4, (0xF1AAD, 0xF19E8), "R15", {0x28: ("<i", 0), 0x2C: ("<f", 1.0)},
                      ((0x34, "<i", "v"), (0x28, "<i", "v"), (0x2C, "<f", "v"))),
    "banner": (0xF107D, (0xF10B4, 0xF108F), "RBX", {0x24: ("<i", 0)}, ((0x24, "<i", "v"),)),
    "cellphone effect": (0x3D1D0, (0x3D690, 0x3D2E0), "RDI", {0xBD0: ("<I", 2), 0xBD4: ("<i", 0)},
                         ((0xBD4, "<i", "v"), (0xBD0, "<I", "v"))),
    "game over letters": (0x12B164, (0x12B18E,), "RBX", {0x8C: ("<i", 0), 0x9C: ("<i", 0)},
                          ((0x8C, "<i", "v"), (0x98, "<i", "v"), (0x9C, "<i", "v"), (0xA4, "<i", "v"),
                           ("XMM0", "<i", "v"), ("XMM1", "<i", "v"))),
    "Rapunzel map walk": (0x13B4EE, (0x13B502,), "RBX", {0x1A6450: ("<i", 0)},
                          ((0x1A6450, "<i", "v"), ("RCX", "<i", "v"))),
    "Rapunzel map walk trail": (0x13B537, (0x13B54D,), "RBX", {0x1A819C: ("<i", 40)},
                                ((0x1A819C, "<i", "v"), ("AL", "<I", "t"), ("XMM4", "<f", "v"))),
    "Rapunzel map sparkle": (0x13F705, (0x13F717, 0x13F74C), "RBX", {}, ((("image", FRAMEWORK + 0x1E30), "<I", "v"),)),
    "Rapunzel map particles": (0x14093F, (0x140959,), "RBX", {0x4C: ("<i", 0)},
                               ((0x4C, "<i", "v"), ("XMM2", "<f", "v"))),
    "Coliseum ranking delay": (0x30E719, (0x30E72B, 0x30E732), "RBX", {0xB48: ("<i", 5)}, ((0xB48, "<i", "c"),)),
    "ranking window": (0x31380A, (0x31381D, 0x31382A), "R14", {0x4B8: ("<i", 0)}, ((0x4B8, "<i", "v"),)),
    "ranking background": (0x3147D5, (0x3147EA,), "RBX", {0x18: ("<i", 0x19A)}, ((0x18, "<i", "v"),)),
}
# The Rapunzel map's objects outgrow the shared one; its windows test the pause bit of the time object in rax.
MAP_OBJECT, MAP_BYTES, TIME_OBJECT = 0x3B1000000, 0x1B0000, 0x3B000A000
LARGE_GATES = ("Rapunzel map",)
TIMED_GATES = ("Rapunzel map",)
# Image data a window reads: the game's random state the sparkle draws from (seeded, as the game seeds it) and the
# time object the particles' own call (0xDDE50) returns.
IMAGE_WRITES = {"Rapunzel map sparkle": (FRAMEWORK + 0x1E30,
                                         pack("<4I", 0x12345678, 0x9ABCDEF0, 0x0F1E2D3C, 0x4B5A6978)),
                "Rapunzel map particles": (0xB3CD28, pack("<Q", TIME_OBJECT))}
# The particles' object is a local of their caller's frame: [rbp-0x60].
FRAME_SLOTS = {"Rapunzel map particles": -0x60}
# Where each frame must end as the original's frame of the same tick: a held frame still takes the expiry.
STRICT_ENDS = ("Coliseum ranking delay",)
SECONDS = {"dialog auto close": 10.2, "cellphone effect": 0.3667}
PAD_HOLDS = (0.05, 0.15, 0.3, 1.2)
TWEEN_FRAMES = (0, 9, 12, 17)
# The cases B must fail: what an uncorrected rate does.
OLD = {("pad", "buttons", 1.2), ("tween", 1, 12), ("gate", "dialog opening"), ("gate", "Autoplay blink"),
       ("gate", "options glow"), ("gate", "title intro"), ("gate", "banner"), ("gate", "Rapunzel map walk"),
       ("gate", "Rapunzel map sparkle"), ("gate", "game over letters"), ("gate", "ranking window"),
       ("widget", 3, 12, 4)}
# The interface probe's observer kinds (src/game_timing.h) at the windows the gates above start from.
UI_PAD, UI_TWEEN, UI_DIALOG, UI_AUTOPLAY, UI_FADE, UI_SOUND = range(6)
OBSERVED_GATES = {"options fade in": UI_FADE, "options fade out": UI_FADE, "options fade": UI_FADE,
                  "options cursor pulse": 7, "options glow": 8, "title intro": 9, "title exit": 10,
                  "tutorial prompt": 11, "saving pulse": 12, "Rapunzel map walk": 14}
# The system sound's entry, observed with the sound in edi and the caller's return address; where it continues.
SOUND_OBSERVED, SOUND_OBSERVED_END = 0x33B470, 0x33B481
SLIDE_FAR, SLIDE_STEP = -400.0, 32.0
# The probe's windows where r15 holds the dialog and the Autoplay panel, and where each continues.
DIALOG_OBSERVED, DIALOG_OBSERVED_END = 0xA3AD5, 0xA3AE6
AUTOPLAY_OBSERVED, AUTOPLAY_OBSERVED_ENDS = 0x2F6CAD, (0x2F6CBB, 0x2F7104)
# Each gate's matrix category: menu animations, dialog timing or puzzle icon timing.
PUZZLE_GATES = ("Autoplay", "puzzle trail", "tutorial prompt", "Rapunzel map", "game over")
DIALOG_GATES = ("dialog", "popup", "banner")
OBJECT, RETURN, HOST = 0x3B0000000, 0x3B0010000, 0x3C0000000
CALLEE_SAVED = "RBX RBP R12 R13 R14 R15".split()
ALL = "RAX RBX RCX RDX RSI RDI RBP R8 R9 R10 R11 R12 R13 R14 R15".split()
HOST_CALL = b"\xff\x15\x02\x00\x00\x00\xeb\x08"
# The widget tween: its thunk jumps to the host (cfb_timing_ui_tween), here the same arithmetic in Python; a frame
# between ticks evaluates the original on a copy, which returns through a stub that copies its outputs back.
WIDGET_TWEEN, SINE = 0x10300, 0x583B00
WIDGET_CASES = ((1, 12, 0), (2, 20, 0), (3, 12, 4), (3, 30, 0))
WIDGET_OBJECT, TWEEN_COPY, TWEEN_POST = OBJECT + 0xB000, OBJECT + 0xC000, 0x3B0020000
PERIOD, STALL = 1.0 / 30.0, 0.25
BELOW_ONE = unpack("<f", pack("<I", 0x3F7FFFFF))[0]


def f32(value):
    return unpack("<f", pack("<f", value))[0]


def tolerance(hz):
    return min(0.25 / hz, 0.004)


class Layout:
    """The interface thunks' offsets and CfbUiClock's fields, as the exporter gives them."""

    NAMES = ("tick", "tick_bytes", "call", "call_bytes", "clock", "key", "first", "last", "alpha", "pad_step", "pad_fire",
             "hz", "started", "phase", "seconds", "residue", "frames", "firsts", "lasts", "stalls", "tween_ticks",
             "tween_frames", "slide_ticks", "slide_last", "slide_panel", "slide_out", "slide_key", "slide_value",
             "gate_ticks", "gate_held", "tween", "slide", "gates", "size", "step")

    def __init__(self, data):
        values = unpack(f"<{len(self.NAMES)}I", data[:4 * len(self.NAMES)])
        self.__dict__.update(zip(self.NAMES, values))


class Clock:
    """cfb_timing_ui_advance on the clock in the C machine's thunk page, field by field."""

    def __init__(self, uc, at, layout):
        self.uc, self.at, self.l = uc, at, layout

    def get(self, name, form):
        return unpack(form, self.uc.mem_read(self.at + getattr(self.l, name), len(pack(form, 0))))[0]

    def put(self, name, form, value):
        self.uc.mem_write(self.at + getattr(self.l, name), pack(form, value))

    def reset(self, hz):
        self.uc.mem_write(self.at, bytes(self.l.size))
        self.put("key", "<I", 0xFFFFFFFF)
        self.put("hz", "<i", hz)

    def advance(self, key, dt):
        if self.get("started", "<I") and self.get("key", "<I") == key:
            return
        hz = self.get("hz", "<i")
        tol, units = tolerance(hz), 30.0 * hz
        timed = math.isfinite(dt) and 0.0 < dt <= STALL
        started = self.get("started", "<I")
        if started and not timed:
            self.put("stalls", "<Q", self.get("stalls", "<Q") + 1)
        phase = self.get("phase", "<d")
        if not timed or not started:
            phase, first = 0.0, 1
        else:
            phase += dt
            first = 0 if phase < PERIOD - tol else 1
            if first:
                phase = min(phase - PERIOD, PERIOD)
        self.put("phase", "<d", phase)
        self.put("started", "<I", 1)
        self.put("key", "<I", key)
        self.put("frames", "<Q", self.get("frames", "<Q") + 1)
        firsts = self.get("firsts", "<Q") + first
        self.put("firsts", "<Q", firsts)
        if timed:
            self.put("seconds", "<d", self.get("seconds", "<d") + dt)
        predicted = 1 if phase + (dt if timed else 1.0 / hz) >= PERIOD - tol else 0
        lasts = self.get("lasts", "<Q")
        last = 1 if lasts + 1 < firsts + predicted else 0
        self.put("lasts", "<Q", lasts + last)
        self.put("first", "<I", first)
        self.put("last", "<I", last)
        self.put("alpha", "<f", min(1.0, max(0.0, phase / PERIOD)))
        step = hz if math.isfinite(dt) and dt > 0.0 else 30
        residue = 0.0
        if timed:
            exact = self.get("residue", "<d") + dt * units
            step = int(math.floor(exact))
            residue = exact - step
        if not timed or step >= hz:
            step, residue = min(step, hz), 0.0
        self.put("residue", "<d", residue)
        self.put("pad_step", "<i", step)
        self.put("pad_fire", "<i", step + int(math.floor(tol * units)))
        self.put("slide_ticks", "<d", min(dt * 30.0, 1.0) if timed else step / hz)

    def slide(self, panel, out):
        """cfb_timing_ui_slide: the panel's offset after this frame's share of an update, 32 units an update until the
        original's last update, which moves the rest; arriving within the clock's early tolerance."""
        raw = bytes(self.uc.mem_read(panel + 0x38, 4))
        offset = unpack("<f", raw)[0]
        ours = (self.get("slide_panel", "<Q") == panel and self.get("slide_out", "<I") == out and
                raw == pack("<f", self.get("slide_value", "<f")))
        key = self.get("key", "<I")
        if ours and self.get("slide_key", "<I") == key:
            return
        end, toward = (SLIDE_FAR, -1.0) if out else (0.0, 1.0)
        left = (end - offset) * toward
        if not ours:
            rest = math.fmod(max(left, 0.0), SLIDE_STEP)
            self.put("slide_last", "<d", rest if rest > 1e-3 else SLIDE_STEP)
            self.put("slide_panel", "<Q", panel)
            self.put("slide_out", "<I", out)
        last, ticks = self.get("slide_last", "<d"), self.get("slide_ticks", "<d")
        if left - last > 0.0:
            full = min(ticks, (left - last) / SLIDE_STEP)
            left -= full * SLIDE_STEP
            ticks -= full
        left -= ticks * last
        if left <= last * tolerance(self.get("hz", "<i")) * 30.0:
            left = 0.0
        self.put("slide_value", "<f", end - toward * left)
        self.put("slide_key", "<I", key)


class Machine:
    def __init__(self, uc, base, hz, probe, ranges, thunk=None, layout=None):
        self.uc, self.base, self.hz, self.cache = uc, base, hz, {}
        self.probe, self.write, self.read, self.rsp = probe, probe.write, probe.read, probe.RSP
        probe.map_range(uc, OBJECT, 0x10000)
        probe.map_range(uc, RETURN, 16, b"\xcc" * 16)
        self.frame, self.clock, self.host_calls, self.observed, self.problems = 0, None, 0, [], set()
        self.shim = probe.VexShim(uc, ranges, probe.intel_estimate, probe.VexShim.SCALAR)
        self.thunk, self.layout = thunk, layout
        # The widget tween's sine is an import: the same single-precision answer for every machine.
        uc.hook_add(UC_HOOK_CODE, self.host_sine, begin=base + SINE, end=base + SINE)
        if thunk:
            address, code = thunk
            self.clock = Clock(uc, address + layout.clock, layout)
            self.clock.reset(hz)
            self.advance_fn = self.host_pointer(code, layout.call, self.host_advance)
            self.observe_fn = self.host_pointer(code, layout.call + layout.call_bytes, self.host_observe)
            self.slide_fn = self.host_pointer(code, layout.slide, self.host_slide)
            self.pending = None
            at = layout.step
            assert (code[at + 12:at + 15] == b"\x48\x8d\x15" and code[at + 19:at + 21] == b"\x48\xb8" and
                    code[at + 29:at + 31] == b"\xff\xe0"), "widget tween thunk"
            host = unpack("<Q", code[at + 21:at + 29])[0]
            probe.map_range(uc, host, 16, b"\xc3")
            uc.hook_add(UC_HOOK_CODE, self.host_tween, begin=host, end=host)
            probe.map_range(uc, TWEEN_POST, 16, b"\xc3" * 16)
            uc.hook_add(UC_HOOK_CODE, self.host_tween_done, begin=TWEEN_POST, end=TWEEN_POST)

    def host_pointer(self, code, offset, handler):
        """The host function a call helper reaches: a ret here, with the handler running as it is reached."""
        at = code.index(HOST_CALL, offset, offset + self.layout.call_bytes) + len(HOST_CALL)
        pointer = unpack("<Q", code[at:at + 8])[0]
        self.probe.map_range(self.uc, pointer, 16, b"\xc3")
        self.uc.hook_add(UC_HOOK_CODE, handler, begin=pointer, end=pointer)
        return pointer

    def clobber(self, uc):
        # Host code may change every SysV volatile register and every vector register.
        for name in self.probe.VOLATILE + self.probe.SIMD:
            self.write(uc, name, 0x6B6B6B6B)
        self.write(uc, "EFLAGS", 0x202)

    def host_advance(self, uc, _address, _size, _data):
        self.host_calls += 1
        if self.read(uc, "RSP") % 16 != 8:
            self.problems.add("host call misaligned")
        if self.read(uc, "RDI") != self.clock.at or self.read(uc, "RSI") != self.base + FRAMEWORK:
            self.problems.add("host call arguments")
        framework = self.read(uc, "RSI")
        flags, dt, count = unpack("<IxxxxfI", uc.mem_read(framework, 16))
        self.clock.advance((count - (1 if flags & 0x10 else 0)) & 0xFFFFFFFF, dt)
        self.clobber(uc)

    def host_slide(self, uc, _address, _size, _data):
        if self.read(uc, "RSP") % 16 != 8:
            self.problems.add("slide call misaligned")
        if self.read(uc, "RDX") != self.clock.at or self.read(uc, "RSI") & 0xFFFFFFFF > 1:
            self.problems.add("slide call arguments")
        self.clock.slide(self.read(uc, "RDI"), self.read(uc, "RSI") & 0xFFFFFFFF)
        self.clobber(uc)

    def host_sine(self, uc, _address, _size, _data):
        x = unpack("<f", pack("<I", self.read(uc, "XMM0") & 0xFFFFFFFF))[0]
        self.write(uc, "XMM0", unpack("<I", pack("<f", math.sin(x)))[0])
        rsp = self.read(uc, "RSP")
        self.write(uc, "RIP", unpack("<Q", uc.mem_read(rsp, 8))[0])
        self.write(uc, "RSP", rsp + 8)

    def host_tween(self, uc, _address, _size, _data):
        """cfb_timing_ui_tween: a tick runs the original in place; another frame evaluates its curve between the last
        two ticks on a copy, or answers without one."""
        tween, original = self.read(uc, "RDI"), self.read(uc, "RDX")
        if self.read(uc, "RSI") != self.clock.at:
            self.problems.add("widget tween arguments")
        raw = bytes(uc.mem_read(tween, 0x20))
        length, frame, delay = unpack("<HHH", raw[2:8])
        if self.clock.get("first", "<I") & 1:
            mark = frame + 1 if not delay and frame < length else ~frame
            uc.mem_write(tween + 1, bytes([mark & 0xFF]))
            self.write(uc, "RIP", original)
            return
        advanced = not delay and frame and raw[1] == frame & 0xFF
        answer = 1 if delay or frame < length or advanced else 0
        if 1 <= raw[0] <= 3 and length:
            scale, size = 0xFFFF // length, 0x1C if raw[0] == 3 else 0x20
            at = f32(f32(frame - 1) + self.clock.get("alpha", "<f")) if advanced else float(frame)
            fine = int(f32(f32(at * scale) + 0.5)) & 0xFFFF
            uc.mem_write(TWEEN_COPY, raw[:2] + pack("<HHH", (length * scale) & 0xFFFF, fine, 0) + raw[8:size] +
                         bytes(0x20 - size))
            self.pending = (tween, size, answer)
            rsp = self.read(uc, "RSP") - 8
            uc.mem_write(rsp, pack("<Q", TWEEN_POST))
            self.write(uc, "RSP", rsp)
            self.write(uc, "RDI", TWEEN_COPY)
            self.write(uc, "RIP", original)
            return
        self.write(uc, "RAX", answer)

    def host_tween_done(self, uc, _address, _size, _data):
        tween, size, answer = self.pending
        uc.mem_write(tween + 0x18, bytes(uc.mem_read(TWEEN_COPY + 0x18, size - 0x18)))
        self.write(uc, "RAX", answer)
        self.pending = None

    def host_observe(self, uc, _address, _size, _data):
        if self.read(uc, "RSP") % 16 != 8:
            self.problems.add("observer call misaligned")
        self.observed.append((self.read(uc, "RDI"), self.read(uc, "RSI") & 0xFFFFFFFF, self.read(uc, "RDX")))
        self.clobber(uc)

    def next_frame(self, dt=None, flags=0):
        dt = 1.0 / self.hz if dt is None else dt
        self.uc.mem_write(self.base + FRAMEWORK, pack("<I", flags))
        self.uc.mem_write(self.base + FRAMEWORK + 8, pack("<fI", dt, self.frame & 0xFFFFFFFF))
        self.frame += 1

    def ticks(self):
        """(first, last, firsts so far, alpha) of the clock for this frame. Without one (A, B) the 30 Hz frame of
        this frame's time: every frame for A, the elapsed time's for B."""
        if not self.clock:
            now, before = (self.frame - 1) * 30 // self.hz, (self.frame - 2) * 30 // self.hz
            return now != before or self.frame == 1, (self.frame * 30 // self.hz) != now, now + 1, 0.0
        return (bool(self.clock.get("first", "<I") & 1), bool(self.clock.get("last", "<I") & 1),
                self.clock.get("firsts", "<Q"), self.clock.get("alpha", "<f"))

    def reset(self):
        self.frame = 0
        if self.clock:
            self.clock.reset(self.hz)

    def run(self, start, ends, red_zone=True, frame=0, **registers):
        """From `start` to the first of `ends`; the callee-saved registers, RSP and the red zone it changed."""
        uc, rsp, reached = self.uc, self.rsp, []

        def stop(uc_, address, _size, _data):
            reached.append(address)
            uc_.emu_stop()
        hooks = [uc.hook_add(UC_HOOK_CODE, stop, begin=self.base + end, end=self.base + end) for end in ends]
        guard = bytes(range(128))
        uc.mem_write(rsp - 128, guard)
        saved = {name: 0x5A5A000000000000 + i for i, name in enumerate(CALLEE_SAVED)}
        saved.update({name: value for name, value in registers.items() if name in saved})
        for name, value in saved.items():
            self.write(uc, name, value)
        self.write(uc, "RSP", rsp)
        for name, value in registers.items():
            self.write(uc, name, value)
        self.probe.emulate(uc, self.base + start, 0, 50_000)
        for hook in hooks:
            uc.hook_del(hook)
        assert reached, f"{start:#x} stopped at {self.read(uc, 'RIP'):#x}"
        changed = [name for name, value in saved.items() if self.read(uc, name) != value]
        if self.read(uc, "RSP") != rsp - frame:
            changed.append("RSP")
        if red_zone and bytes(uc.mem_read(rsp - 128, 128)) != guard:
            changed.append("red zone")
        return reached[0] - self.base, changed

    def call(self, address, **registers):
        uc, rsp = self.uc, self.rsp
        uc.mem_write(rsp - 8, pack("<Q", RETURN))
        self.write(uc, "RSP", rsp - 8)
        for name, value in registers.items():
            self.write(uc, name, value)
        self.probe.emulate(uc, address, RETURN, 50_000)
        assert self.read(uc, "RIP") == RETURN, f"{address:#x} stopped at {self.read(uc, 'RIP'):#x}"


def cached(m, key, compute):
    if key not in m.cache:
        m.cache[key] = compute()
    return m.cache[key]


def pad_events(m, kind, hold_s, seconds=1.5, dts=None):
    """Instants (s) of the frames with the held direction's repeat bits: the press, then each repeat. `dts` gives each
    frame's time after the first (default 1/hz)."""
    uc, base = m.uc, m.base
    uc.mem_write(base + PAD_STATES, bytes(0x88))
    m.reset()
    events, problems, now = {"buttons": [], "combined": []}, set(), 0.0
    frames = len(dts) + 1 if dts is not None else int(seconds * m.hz)
    for frame in range(frames):
        dt = (dts[frame - 1] if frame else 1.0 / m.hz) if dts is not None else 1.0 / m.hz
        now += dt if frame else 0.0
        held = now < hold_s - 1e-9
        buttons = 0x4000 if held and kind == "buttons" else 0
        stick_y = 0xFF if held and kind == "stick" else 0x80
        uc.mem_write(base + PAD_STICKS, bytes([0x80, stick_y, 0x80, 0x80]))
        uc.mem_write(base + PAD_BUTTONS, pack("<H", buttons))
        m.next_frame(dt)
        _, changed = m.run(PAD_MODULE, PAD_ENDS, red_zone=False, frame=0x28, RDI=0)
        problems.update(changed)
        state = bytes(uc.mem_read(base + PAD_STATES, 0x20))
        if unpack("<I", state[8:12])[0] & 0x4000:
            events["buttons"].append(now)
        if unpack("<I", state[0x18:0x1C])[0] & (0x4000 if kind == "buttons" else 0x40):
            events["combined"].append(now)
    return events, problems


def tween_init(m, mode, frames30):
    obj = OBJECT + 0x100
    m.uc.mem_write(obj, bytes(0x20))
    m.call(m.base + TWEEN_INIT, RDI=obj, RSI=mode, XMM0=unpack("<I", pack("<f", float(frames30)))[0])
    return obj


def tween_curve(m, mode, frames30, updates=None):
    """The original's update returns, one update a frame from its init."""
    obj = tween_init(m, mode, frames30)
    values = []
    for _ in range(updates or frames30 + 6):
        m.call(m.base + TWEEN_UPDATE, RDI=obj)
        values.append(unpack("<f", pack("<I", m.read(m.uc, "XMM0") & 0xFFFFFFFF))[0])
    return values


def tween_frames(m, mode, frames30):
    """C: each frame's answer, committed value, tick and fraction, from the init."""
    m.reset()
    obj = tween_init(m, mode, frames30)
    rows = []
    for _ in range(int((frames30 + 6) * m.hz / 30)):
        m.next_frame()
        m.call(m.base + TWEEN_UPDATE, RDI=obj)
        answer = unpack("<f", pack("<I", m.read(m.uc, "XMM0") & 0xFFFFFFFF))[0]
        committed = unpack("<f", m.uc.mem_read(obj + 4, 4))[0]
        first, _, firsts, alpha = m.ticks()
        rows.append((answer, committed, first, firsts, alpha))
    return rows


def widget_rows(m, mode, length, delay):
    """Each frame's widget tween from its start: its frame, outputs and answer, the frame's tick and ticks so far."""
    inputs = (10.0, 110.0 if mode == 3 else -10.0, 110.0, -110.0)
    m.uc.mem_write(WIDGET_OBJECT, pack("<BxHHH4f", mode, length, 0, delay, *inputs) + bytes(8))
    m.reset()
    rows = []
    for _ in range(int((length + delay + 6) * m.hz / 30)):
        m.next_frame()
        m.call(m.base + WIDGET_TWEEN, RDI=WIDGET_OBJECT)
        raw = bytes(m.uc.mem_read(WIDGET_OBJECT, 0x20))
        first, _, firsts, _ = m.ticks()
        rows.append((unpack("<H", raw[4:6])[0], unpack("<2f", raw[0x18:0x20]), m.read(m.uc, "RAX") & 0xFF,
                     first, firsts))
    return rows


def check_widget(a_rows, rows):
    """On a tick the original's frame, outputs and answer for that tick; between ticks the same frame and an answer
    that ends as the original's, the outputs between that tick's and the next tick's, moving while those differ."""
    wrong, moved, held, previous = [], 0, 0, None
    for f, (frame, outputs, answer, first, firsts) in enumerate(rows):
        tick = firsts - 1
        if tick + 1 >= len(a_rows):
            break
        a_frame, a_outputs, a_answer = a_rows[tick][:3]
        following = a_rows[tick + 1][1]
        if frame != a_frame or (first and (any(not close(x, y) for x, y in zip(a_outputs, outputs)) or
                                           answer != a_answer)) or (not first and bool(answer) != bool(a_answer)):
            wrong.append(f"frame {f} (tick {tick}): frame {frame}, outputs {outputs}, answer {answer} | A {a_frame}, "
                         f"{a_outputs}, {a_answer}")
            break
        if not first:
            for x, now, nxt in zip(outputs, a_outputs, following):
                if not min(now, nxt) - 1e-3 * max(1.0, abs(now)) <= x <= max(now, nxt) + 1e-3 * max(1.0, abs(nxt)):
                    wrong.append(f"frame {f} (tick {tick}): output {x} outside {now}..{nxt}")
            if a_outputs != following:
                held += 1
                moved += outputs != previous
        previous = outputs
        if wrong:
            break
    if held and not moved:
        wrong.append(f"stepped: the outputs never moved on {held} frames between ticks")
    return wrong


def check_tween(a_values, rows, smooth=True):
    """The committed value is the original's after as many updates; each answer lies between that update's value and
    the next, as far as the time since the tick, below 1.0 until the original reaches it; between ticks it moves while
    the curve does. Problems, as text."""
    wrong, moved, held = [], 0, 0
    previous = None
    for f, (answer, committed, first, firsts, alpha) in enumerate(rows):
        if firsts >= len(a_values):
            break
        now = a_values[firsts - 1] if firsts else 0.0
        nxt = a_values[firsts]
        lerp = f32(now + f32(f32(nxt - now) * alpha))
        expected = max(min(lerp, BELOW_ONE if now < 1.0 else 1.0), now)
        clamped = min(1.0, max(0.0, committed))
        if clamped != now:
            wrong.append(f"frame {f}: committed {committed} | original {now}")
        if abs(answer - expected) > 1e-5 or answer > max(now, nxt) + 1e-6 or (answer >= 1.0 and now < 1.0):
            wrong.append(f"frame {f}: answer {answer} | expected {expected} between {now} and {nxt}")
        if not first and now < 1.0 and nxt > now:
            held += 1
            moved += previous is not None and answer != previous
        previous = answer
        if wrong:
            break
    if smooth and held and moved * 2 < held:
        wrong.append(f"stepped: the answer moved on {moved} of {held} frames between ticks")
    return wrong


def gate_object(label):
    return MAP_OBJECT if label.startswith(LARGE_GATES) else OBJECT + 0x2000


def field_name(where):
    if isinstance(where, str):
        return where
    return f"[{where[1]:#x}]" if isinstance(where, tuple) else f"+{where:#x}"


def gate_trace(m, label):
    start, ends, register, fields, recorded = GATES[label]
    obj = gate_object(label)
    if label.startswith(LARGE_GATES):
        m.probe.map_range(m.uc, MAP_OBJECT, MAP_BYTES)
    m.uc.mem_write(obj, bytes(MAP_BYTES if label.startswith(LARGE_GATES) else 0x3000))
    for offset, (form, value) in fields.items():
        m.uc.mem_write(obj + offset, pack(form, value))
    if label in IMAGE_WRITES:
        at, data = IMAGE_WRITES[label]
        m.uc.mem_write(m.base + at, data)
    trace, problems = [], set()
    m.reset()
    extra = {"R15": OBJECT + 0x8000} if register != "R15" else {}
    if label.startswith(TIMED_GATES):
        m.uc.mem_write(TIME_OBJECT, bytes(0x20))
        extra["RAX"] = TIME_OBJECT
    if label in FRAME_SLOTS:
        frame = OBJECT + 0xD100
        m.uc.mem_write(frame + FRAME_SLOTS[label], pack("<Q", obj))
        extra["RBP"] = frame
    for _ in range(int(SECONDS.get(label, 2.0) * m.hz)):
        m.next_frame()
        end, changed = m.run(start, ends, **{register: obj}, **extra)
        problems.update(changed)
        values = []
        for where, form, _ in recorded:
            if isinstance(where, str):
                raw = pack("<Q", m.read(m.uc, where) & 0xFFFFFFFFFFFFFFFF)[:4]
            elif isinstance(where, tuple):
                raw = bytes(m.uc.mem_read(m.base + where[1], len(pack(form, 0))))
            else:
                raw = bytes(m.uc.mem_read(obj + where, len(pack(form, 0))))
            values.append(unpack(form, raw)[0])
        first, last, firsts, _ = m.ticks()
        trace.append((end, tuple(values), firsts - 1, last))
    return trace, problems


def close(a, c):
    if isinstance(a, float):
        return abs(a - c) <= 1e-3 * max(1.0, abs(a))
    return a == c


def compare_gate(label, a_trace, c_trace, hz):
    """Each recorded field by its kind against the original's frame for the same 30 Hz tick; each end first reached
    on the tick the original first reached it (a skip to the draw may come sooner)."""
    recorded = GATES[label][4]
    wrong = []
    for k, (where, _, kind) in enumerate(recorded):
        if kind != "e" or not a_trace or not c_trace:
            continue
        settled = a_trace[-1][1][k]
        held = next((f for f in range(1, len(c_trace)) if c_trace[f][1][k] == c_trace[f - 1][1][k] and
                     not close(settled, c_trace[f][1][k])), None)
        if held is not None:
            wrong.append(f"{field_name(where)} held at {held * 1000 / hz:.2f} ms before it settled: "
                         f"{c_trace[held][1][k]}")
    for f, (_, values, tick, last) in enumerate(c_trace):
        if tick >= len(a_trace) or wrong:
            break
        for k, (where, _, kind) in enumerate(recorded):
            if kind == "v" or (kind == "c" and last):
                a = a_trace[tick][1][k]
            elif kind == "t":
                a = a_trace[tick][1][k] if not f or c_trace[f - 1][2] != tick else 0
            elif kind == "e" and (f + 1) * 30 % hz == 0:
                a = a_trace[(f + 1) * 30 // hz - 1][1][k]
            else:
                continue
            if not close(a, values[k]):
                wrong.append(f"{field_name(where)} at {f * 1000 / hz:.2f} ms (tick {tick}): A {a} | C {values[k]}")
        if label in STRICT_ENDS and not wrong and c_trace[f][0] != a_trace[tick][0]:
            wrong.append(f"ends at {c_trace[f][0]:#x} at {f * 1000 / hz:.2f} ms (tick {tick}): A {a_trace[tick][0]:#x}")
    for end in {end for end, *_ in a_trace}:
        a_tick = next(i for i, (e, *_) in enumerate(a_trace) if e == end)
        c_hits = [tick for e, _, tick, _ in c_trace if e == end]
        if not c_hits or (c_hits[0] != a_tick and not (end in (0xA44A5,) and c_hits[0] <= a_tick)):
            wrong.append(f"{end:#x} first at A tick {a_tick} | C tick {c_hits[0] if c_hits else None}")
    return wrong


def dialog_input_ms(m):
    """The first instant the dialog takes input: its frame count runs after the input test, as in its step."""
    obj = OBJECT + 0x6000
    m.uc.mem_write(obj, bytes(0x400))
    m.reset()
    for frame in range(int(1.0 * m.hz)):
        m.next_frame()
        end, _ = m.run(DIALOG_INPUT, DIALOG_INPUT_ENDS, R15=obj)
        m.run(DIALOG_FRAMES, (DIALOG_FRAMES_END,), R15=obj)
        if end == DIALOG_INPUT_ENDS[0]:
            return frame * 1000.0 / m.hz
    return float("inf")


def compare(a, c, hz, report, select=None):
    """report(category, detail, ok) for each case (or only those in `select`); returns the failed details."""
    failures = []

    def note(category, detail, ok):
        report(category, detail, ok)
        if not ok:
            failures.append(detail)
    slack = tolerance(hz) + 1.0 / (30 * hz) if c.clock else 0.0
    for kind in ("buttons", "stick"):
        for hold in PAD_HOLDS:
            if select is not None and ("pad", kind, hold) not in select:
                continue
            a_events, a_problems = cached(a, ("pad", kind, hold), lambda: pad_events(a, kind, hold))
            c_events, c_problems = pad_events(c, kind, hold)
            for series in ("buttons", "combined") if kind == "buttons" else ("combined",):
                ok = len(a_events[series]) == len(c_events[series]) and not c_problems - a_problems and all(
                    -slack - 1e-9 <= y - x < 1.0 / hz - 1e-9 or abs(y - x) <= 1e-9
                    for x, y in zip(a_events[series], c_events[series]))
                note("input", f"pad {kind} {series} held {hold * 1000:.0f} ms: A {len(a_events[series])} at "
                     f"{[round(v * 1000, 1) for v in a_events[series]]} | C {len(c_events[series])} at "
                     f"{[round(v * 1000, 1) for v in c_events[series]]}", ok)
    for mode in range(4):
        for frames in TWEEN_FRAMES:
            if select is not None and ("tween", mode, frames) not in select:
                continue
            a_values = cached(a, ("tween", mode, frames), lambda: tween_curve(a, mode, frames, frames + 40))
            if c.clock:
                c.observed.clear()
                rows = tween_frames(c, mode, frames)
                wrong = check_tween(a_values, rows, smooth=frames > 0)
                commits = sum(row[2] for row in rows)
                if c.observed != [(OBJECT + 0x100, UI_TWEEN, RETURN)] * commits:
                    wrong.append(f"{len(c.observed)} observed updates for {commits} commits")
            else:
                b_values = tween_curve(c, mode, frames, int((frames + 6) * hz / 30))
                wrong = [] if all(b_values[f] == a_values[f * 30 // hz] for f in range(len(b_values))) else ["differs"]
            note("menu", f"tween mode {mode} over {frames} frames: " +
                 (wrong[0] if wrong else "original curve at every tick, interpolated between, final state exact"),
                 not wrong)
    for mode, length, delay in WIDGET_CASES:
        if select is not None and ("widget", mode, length, delay) not in select:
            continue
        a_rows = cached(a, ("widget", mode, length, delay), lambda: widget_rows(a, mode, length, delay))
        wrong = check_widget(a_rows, widget_rows(c, mode, length, delay))
        note("menu", f"widget tween mode {mode} over {length} frames after {delay}: " +
             (wrong[0] if wrong else "the original's frame, outputs and end at every tick, interpolated between"),
             not wrong)
    for label in GATES:
        if select is not None and ("gate", label) not in select:
            continue
        a_trace, a_problems = cached(a, ("gate", label), lambda: gate_trace(a, label))
        c.observed.clear()
        c_trace, c_problems = gate_trace(c, label)
        wrong = compare_gate(label, a_trace, c_trace, hz)
        wrong += [f"C changes {sorted(c_problems - a_problems)}"] if c_problems - a_problems else []
        note(gate_category(label), f"{label}: {wrong[0] if wrong else 'equal to the original at every tick'}", not wrong)
        if c.clock and label in OBSERVED_GATES:
            expected = [(gate_object(label), OBSERVED_GATES[label], 0)] * len(c_trace)
            note("telemetry", f"{label} observed: " + ("its object and kind once a frame, before the gate"
                 if c.observed == expected else f"{len(c.observed)} observations for {len(c_trace)} frames, first "
                 f"{c.observed[:1]}"), c.observed == expected)
    if select is None or ("dialog input",) in select:
        a_ms = cached(a, ("dialog input",), lambda: dialog_input_ms(a))
        c_ms = dialog_input_ms(c)
        ok = -slack * 1000 - 1e-6 <= c_ms - a_ms < 1000.0 / hz - 1e-6 or abs(c_ms - a_ms) <= 1e-6
        note("dialog", f"dialog input from {c_ms:.2f} ms (original {a_ms:.2f} ms)", ok)
    if c.clock and (select is None or ("observers",) in select):
        for detail, ok in observer_checks(c):
            note("telemetry", detail, ok)
    return failures


def gate_category(label):
    if label.startswith(PUZZLE_GATES):
        return "puzzle"
    return "dialog" if label.startswith(DIALOG_GATES) else "menu"


def observer_checks(c):
    """The probe's own windows run their original instructions after the observer: the dialog's and the Autoplay
    panel's object from r15, the pad module's player and the fade's object from rdi, each once a pass."""
    checks = []
    dialog, panel = OBJECT + 0x6000, OBJECT + 0x7000
    c.uc.mem_write(dialog, bytes(0x400))
    c.uc.mem_write(panel, bytes(0x100))
    c.uc.mem_write(panel + 0x1C, pack("<i", 1))
    c.observed.clear()
    end, changed = c.run(DIALOG_OBSERVED, (DIALOG_OBSERVED_END,), red_zone=False, R15=dialog, R12=dialog + 0x200,
                         RBP=c.rsp)
    ok = end == DIALOG_OBSERVED_END and c.observed == [(dialog, UI_DIALOG, 0)] and not changed
    checks.append((f"dialog observed from r15 and its window run: {c.observed} {changed}", ok))
    c.observed.clear()
    end, changed = c.run(AUTOPLAY_OBSERVED, AUTOPLAY_OBSERVED_ENDS, R15=panel)
    ok = end == AUTOPLAY_OBSERVED_ENDS[0] and c.observed == [(panel, UI_AUTOPLAY, 0)] and not changed
    c.uc.mem_write(panel + 0x1C, pack("<i", 7))
    c.observed.clear()
    end, _ = c.run(AUTOPLAY_OBSERVED, AUTOPLAY_OBSERVED_ENDS, R15=panel)
    ok = ok and end == AUTOPLAY_OBSERVED_ENDS[1] and c.observed == [(panel, UI_AUTOPLAY, 0)]
    checks.append(("Autoplay panel observed from r15, its state test branching as the original", ok))
    for sound in (0xBBA, 0xBB9):
        c.observed.clear()
        c.uc.mem_write(c.rsp, pack("<Q", RETURN))
        below = bytes(range(104))
        reached, changed = c.run(SOUND_OBSERVED, (SOUND_OBSERVED_END,), red_zone=False, frame=24, RDI=sound, RSI=7)
        ok = (reached == SOUND_OBSERVED_END and c.observed == [(sound, UI_SOUND, RETURN)]
              and sorted(changed) == ["R14", "RBP", "RBX"] and c.read(c.uc, "R14") == sound
              and c.read(c.uc, "RBX") == 7 and c.read(c.uc, "RBP") == c.rsp - 8 and c.read(c.uc, "RDI") == 3
              and bytes(c.uc.mem_read(c.rsp - 128, 104)) == below)
        checks.append((f"system sound {sound:#x} observed with its caller, its prologue run as the original: "
                       f"{c.observed} {changed}", ok))
    c.observed.clear()
    events, _ = pad_events(c, "buttons", 0.3, seconds=0.5)
    frames = int(0.5 * c.hz)
    ok = c.observed == [(0, UI_PAD, 0)] * frames and len(events["buttons"]) > 0
    checks.append((f"pad module observed once a frame with player 0: {len(c.observed)} for {frames} frames", ok))
    return checks


def reference_30(a):
    """The original's own 30 FPS values the comparison rests on."""
    events, _ = cached(a, ("pad", "buttons", 1.2), lambda: pad_events(a, "buttons", 1.2))
    frames = [round(t * 30) for t in events["buttons"]]
    assert frames == [0] + list(range(7, 36, 3)), frames
    linear = cached(a, ("tween", 3, 12), lambda: tween_curve(a, 3, 12, 52))
    assert [round(v * 12) for v in linear[:12]] == list(range(1, 13)), linear
    pulse, _ = cached(a, ("gate", "Autoplay pulse"), lambda: gate_trace(a, "Autoplay pulse"))
    assert [v[0] for _, v, *_ in pulse[:15]] == list(range(1, 14)) + [0, 1], pulse[:15]
    blink, _ = cached(a, ("gate", "Autoplay blink"), lambda: gate_trace(a, "Autoplay blink"))
    assert [v[0] for _, v, *_ in blink[:21]] == list(range(1, 20)) + [0, 1], blink[:21]
    close_trace, _ = cached(a, ("gate", "dialog auto close"), lambda: gate_trace(a, "dialog auto close"))
    assert next(i for i, (end, *_) in enumerate(close_trace) if end == 0xA445D) == 300
    assert abs(cached(a, ("dialog input",), lambda: dialog_input_ms(a)) - 500.0) < 1e-6
    return ("pad repeat after 7 frames then every 3 (233.3 and 100 ms), linear tween 1/12 a frame, Autoplay pulse "
            "14 frames, blink 20 frames, dialog input from 500 ms, dialog auto close at 300 frames")


def tick_check(c, thunk_address, seconds=10):
    """The tick entries for 10 s of steady frames: 300 ticks, each within a quarter frame before its 30 Hz instant and
    under a frame after; the last-frame tick on the frame before each; a frame's fibers answer as the frame; every
    register but the flags kept across the host call, which sees an aligned stack."""
    uc, hz, problems, l = c.uc, c.hz, [], c.layout
    first_at, last_at = thunk_address + l.tick, thunk_address + l.tick + l.tick_bytes
    c.reset()
    firsts, lasts, times = [], [], []
    for frame in range(seconds * hz):
        times.append(frame / hz)
        answers = []
        for entry, flags in ((first_at, 0), (last_at, 0), (first_at, 0x10)):
            if flags:
                c.frame = frame + 1
            else:
                c.frame = frame
            c.next_frame(1.0 / hz if not flags else 0.25, flags)
            sentinels = {name: 0x1111 * (i + 1) for i, name in enumerate(ALL)}
            for name, value in sentinels.items():
                c.write(uc, name, value)
            for i in range(16):
                c.write(uc, f"XMM{i}", 0x22220000 + i)
            calls = c.host_calls
            c.call(entry)
            answers.append(bool(c.read(uc, "EFLAGS") & 1))
            if [c.read(uc, name) for name in ALL] != list(sentinels.values()):
                problems.append("a tick entry changes a general register")
            if [c.read(uc, f"XMM{i}") for i in range(16)] != [0x22220000 + i for i in range(16)]:
                problems.append("a tick entry changes a vector register")
            if flags and c.host_calls != calls:
                problems.append("a frame's fibers advanced the clock again")
        if answers[2] != answers[0]:
            problems.append(f"frame {frame}: its fibers answer differently")
        if answers[0]:
            firsts.append(frame)
        if answers[1]:
            lasts.append(frame)
    problems += sorted(c.problems)
    if len(firsts) != 30 * seconds:
        problems.append(f"{len(firsts)} ticks in {seconds} s")
    for k, frame in enumerate(firsts):
        late = times[frame] - k / 30.0
        if not -tolerance(hz) - 1e-9 <= late < 1.0 / hz + 1e-9:
            problems.append(f"tick {k} at {times[frame] * 1000:.2f} ms")
            break
    if lasts[:len(firsts) - 1] != [frame - 1 for frame in firsts[1:]]:
        problems.append("last-frame ticks not on the frame before each tick")
    return sorted(set(problems))


def robustness(c):
    """Frames that are not the rate's: jittered between half and one and a half frames, a host at 40 FPS, one under
    30 FPS (20) and a 2 s stall. The pad's repeats keep their instants within a quarter frame before and a frame after,
    and the 30 Hz ticks keep 30 a second of measured time down to 30 FPS, one a frame below."""
    hz, problems = c.hz, []
    seed, jitter = 7, []
    while sum(jitter) < 1.5:
        seed = (seed * 1103515245 + 12345) & 0x7FFFFFFF
        jitter.append(f32((0.5 + (seed % 1000) / 1000.0) / hz))
    for name, dts, worst in (("jittered", jitter, 1.5 / hz), ("40 FPS", [f32(1 / 40)] * 60, 1 / 40),
                             ("2 s stall", [f32(1 / hz)] * 5 + [2.0] + [f32(1 / hz)] * int(1.5 * hz), 2.0)):
        events, _ = pad_events(c, "buttons", 99.0, dts=dts)
        instants = [0.0] + [(7 + 3 * k) / 30.0 for k in range(len(events["buttons"]) - 1)]
        for t, x in zip(events["buttons"], instants):
            if name != "2 s stall" and not -tolerance(hz) - 1.0 / (30 * hz) - 1e-6 <= t - x < worst + 1e-6:
                problems.append(f"{name}: repeat at {t * 1000:.1f} ms for {x * 1000:.1f} ms")
                break
        if name == "2 s stall" and any(b - a < 3 / 30.0 - 1.0 / hz - tolerance(hz) - 1e-6
                                       for a, b in zip(events["buttons"][1:], events["buttons"][2:])):
            problems.append("2 s stall: repeats caught up")
    for fps, frames, expected in ((40, 400, 300), (20, 200, 200)):
        c.reset()
        for frame in range(frames):
            c.frame = frame
            c.next_frame(f32(1.0 / fps))
            c.call(c.thunk[0] + c.layout.tick)
        got = c.clock.get("firsts", "<Q")
        if abs(got - expected) > 1:
            problems.append(f"{fps} FPS: {got} ticks in 10 s, {expected} expected")
    return problems


def detector(hz):
    """The checks must reject what the earlier implementation did: ticks counted in frames (the interface slows below
    the rate), a tween held between ticks (stepped), a dialog test reading the count one ahead (input too soon)."""
    caught = []
    frame_ticks = sum((frame * 30) % hz < 30 for frame in range(400))   # 400 frames of 1/40 s
    caught.append(abs(frame_ticks - 300) > 1)
    a_values = [min(1.0, (k + 1) / 12) for k in range(40)]
    stepped = []
    for f in range(int(18 * hz / 30)):
        firsts = sum((g * 30) % hz < 30 for g in range(f + 1))
        alpha = ((f * 30) % hz) / hz
        now = a_values[firsts - 1]
        stepped.append((now, now, (f * 30) % hz < 30, firsts, alpha))
    caught.append(bool(check_tween(a_values, stepped)))
    early = 14 * 1000.0 / 30 + 1000.0 / hz   # the first held frame after tick 14 saw 15 stored
    caught.append(not -tolerance(hz) * 1000 - 1e-6 <= early - 500.0 < 1000.0 / hz - 1e-6)
    return caught


def validate_ui(a, b, c_machines, thunks, matrix, rates):
    """A the original at 30 FPS; B the original, its rate set per comparison; `c_machines[hz]()` the production bytes
    of each rate and `thunks[hz]` their thunk page (address, bytes)."""
    reference = reference_30(a)
    matrix(30, "input", False, "the original's pad repeat at 30 FPS is the reference")
    matrix(30, "menu", False, "the original's tween, options, saving, title and ranking counters at 30 FPS")
    matrix(30, "dialog", False, "the original's dialog input, dialog, popup and banner counters at 30 FPS")
    matrix(30, "puzzle", False, "the original's Autoplay pulse, blink, slides, banner, trail, tutorial, game over "
           "letters and Rapunzel map at 30 FPS")
    matrix(30, "telemetry", False, "no observer at 30 FPS in the original; the probe's 30 FPS run is native")
    print(f"COVERAGE ui reference 30 FPS: {reference}")
    print("COVERAGE ui: Unicorn runs the real pad module, tween and windows on synthetic objects with the production "
          "thunks; the interface clock is host code, here the same arithmetic in Python (tests/game_timing_tests "
          "runs the real one natively); the drawn result runs in the game only (manual test)")
    print("Unicorn interface timing, equal elapsed time (A original 30 FPS, B original at the rate, C production bytes):")
    failures = []
    for hz in rates:
        b.hz, b.cache = hz, {}
        old = []
        compare(a, b, hz, lambda category, detail, ok: old.append((category, detail, ok)), OLD)
        still = [(category, detail) for category, detail, ok in old if ok]
        c = c_machines[hz]()
        rows = []
        c_failures = compare(a, c, hz, lambda category, detail, ok: rows.append((category, detail, ok)))
        address, _ = thunks[hz]
        tick_problems = tick_check(c, address)
        robust = robustness(c)
        missed = [name for name, caught in zip(("frame-counted ticks", "stepped tween", "early dialog input"),
                                               detector(hz)) if not caught]
        print(f" {hz} FPS:")
        for category, detail, ok in rows:
            print(f"  {'PASS' if ok else 'FAIL'} {category} {detail}")
        print(f"  ticks: {tick_problems[0] if tick_problems else '300 in 10 s, within a quarter frame before and a frame after each instant, last-frame ticks aligned, registers and stack kept'}")
        print(f"  frame times: {robust[0] if robust else 'jittered, 40 FPS, 20 FPS and a 2 s stall keep the 30 Hz instants'}")
        print(f"  detector: {'the checks reject ' + ', '.join(n for n in ('frame-counted ticks', 'stepped tween', 'early dialog input') if n not in missed) if not missed else 'MISSED ' + ', '.join(missed)}")
        print(f"  B: {len(old) - len(still)} of {len(old)} uncorrected cases differ from A" +
              (f"; B equal in {[detail for _, detail in still]}" if still else ""))
        shared = tick_problems + robust + missed
        details = {
            "input": "pad buttons and stick at the original's instants",
            "menu": "interpolated tween, options, saving, title and ranking counters",
            "dialog": "dialog input, dialog, popup and banner counters",
            "puzzle": "Autoplay pulse, blink, slides, banner, trail, tutorial, game over letters and Rapunzel map "
                      "(walk, trail, random draws)",
            "telemetry": "observers see each object once a frame; their windows run the original instructions",
        }
        for category, detail in details.items():
            failed = [d for cat, d, ok in rows if cat == category and not ok] + \
                [d for cat, d in still if cat == category] + (shared if category != "telemetry" else [])
            matrix(hz, category, bool(failed), detail + ("" if category == "telemetry" else
                   "; 30 Hz clock under steady, jittered, slow and stalled frames"))
        failures += [f"{hz} Hz {detail}" for detail in c_failures + tick_problems + robust] + \
                    [f"{hz} Hz B equal to A: {detail}" for _, detail in still] + \
                    [f"{hz} Hz detector missed {m}" for m in missed]
    assert not failures, failures
