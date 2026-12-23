"""Run the game's cutscene bars and screen fade (USA 1.00) under Unicorn, original and with Remove Cutscene Borders.

The bar task, the call that keeps the bars up, the fade and the game flag reader execute here; only the rectangle draw
is answered, and its arguments are recorded. The changes come from cfb-game-patch-tests --export-cutscene-borders, alone
and with each Render resolution. The recorded rectangles are also composed, without a window, over a test picture of 720,
1080, 1440 and 2160 rows.
"""

import argparse
import hashlib
from pathlib import Path
import re
from struct import pack, unpack
import subprocess
import sys
import tempfile

try:
    import unicorn  # noqa: F401
except ImportError as error:
    print(f"Unicorn cutscene borders check NOT EXECUTED ({error})", file=sys.stderr)
    sys.exit(77)

sys.path.insert(0, str(Path(__file__).resolve().parent))
import unicorn_gameplay_probe as probe
from unicorn_msg_dialog import BASE, FINGERPRINT, Guest, map_eboot, read_module

BAR_TASK, KEEP_BARS, FADE, START_FADE, DRAW_RECT = 0x7F510, 0x804E0, 0xC76F0, 0xC75B0, 0xB1100
TASK_CODE, FADE_CODE = (0x7F510, 0x7F950), (0xC76F0, 0xC7980)
BAR_STATE, BAR_AMOUNT, CANVAS = 0x868EE0, 0xB3B0E4, 0xB3CD30
FLAGS_POINTER, FADE_POINTER, APPLICATION_POINTER = 0xB3CCE8, 0xB3CBD8, 0xB3CD28
OBJECTS = 0x26000000000
FLAGS, FADE_OBJECT, APPLICATION, COLOR = OBJECTS, OBJECTS + 0x10000, OBJECTS + 0x11000, OBJECTS + 0x12000
GAME_FLAG_WORDS, NO_BARS_FLAG = 0x9818, 4
FADE_STATE, FADE_CLOCK, FADE_ALPHA, APPLICATION_CLOCK = 0xC, 0x18, 0x64, 0x6C
FADING_IN, FADED_OUT = 1, 6
WRITABLE = (0x868000, 0x869000), (0xB3B000, 0xB3E000)
WIDTH, HEIGHT = 1920, 1080
TOP, BOTTOM = 131, 132
CANVASES = ((1920, 1080), (1280, 720), (1440, 1080), (2560, 1080), (3840, 2160))
ROWS = (720, 1080, 1440, 2160)
BLACK = 0x000000FF
SCENE_FRAMES, AFTER_FRAMES = 15, 15
RESOLUTIONS = {"480p", "720p", "native", "1440p", "1800p", "4K"}
RATES = {60, 90, 120, 144, 165, 240}


class BordersGuest(Guest):
    def __init__(self, image, relocs, imported, patches=(), canvas=(WIDTH, HEIGHT), flag=False):
        image = bytearray(image)
        for at, data in patches:
            image[at:at + len(data)] = data
        super().__init__(image, relocs, imported, None, None)
        self.rects = []
        uc = self.uc
        uc.mem_map(OBJECTS, 0x20000)
        self.shim = probe.VexShim(uc, tuple((BASE + a, BASE + b) for a, b in (TASK_CODE, FADE_CODE)), probe.intel_estimate,
                                  probe.VexShim.SCALAR)
        uc.hook_add(probe.UC_HOOK_CODE, self.on_rect, begin=BASE + DRAW_RECT, end=BASE + DRAW_RECT)
        for pointer, value in ((FLAGS_POINTER, FLAGS), (FADE_POINTER, FADE_OBJECT), (APPLICATION_POINTER, APPLICATION)):
            uc.mem_write(BASE + pointer, pack("<Q", value))
        uc.mem_write(BASE + CANVAS, pack("<ii", *canvas))
        uc.mem_write(FLAGS + GAME_FLAG_WORDS, pack("<I", int(flag) << NO_BARS_FLAG))
        uc.mem_write(BASE + BAR_STATE, pack("<i", -1))

    def on_rect(self, _uc, _address, _size, _data):
        number = lambda n: unpack("<f", pack("<I", self.reg(f"XMM{n}") & 0xFFFFFFFF))[0]
        self.rects.append((self.reg("RDI") & 0xFFFFFFFF, self.reg("RSI") & 0xFFFFFFFF, *(number(n) for n in range(5))))
        self.ret(0)

    def f32(self, address):
        return unpack("<f", self.uc.mem_read(address, 4))[0]

    def drawn(self, function, *args):
        self.rects = []
        self.call(function, *args)
        return self.rects

    def bar_state(self):
        return unpack("<i", self.uc.mem_read(BASE + BAR_STATE, 4))[0], self.f32(BASE + BAR_AMOUNT)

    def set_bars(self, amount):
        self.uc.mem_write(BASE + BAR_AMOUNT, pack("<f", amount))

    def written(self):
        return b"".join(bytes(self.uc.mem_read(BASE + a, b - a)) for a, b in WRITABLE) + bytes(self.uc.mem_read(OBJECTS, 0x20000))

    def start_fade(self, state=None):
        """A fade to black over one second, by the game's own call; `state` puts it in another phase."""
        self.uc.mem_write(APPLICATION + APPLICATION_CLOCK, pack("<f", 10.0))
        self.uc.mem_write(COLOR + 8, pack("<4f", 0.0, 0.0, 0.0, 1.0))
        self.reg("RDX", COLOR)
        self.reg("XMM0", unpack("<I", pack("<f", 1.0))[0])
        self.call(START_FADE, FADE_OBJECT, 5)
        if state is not None:
            self.uc.mem_write(FADE_OBJECT + 0x40, pack("<4f", 0.0, 0.0, 0.0, 1.0))
            self.uc.mem_write(FADE_OBJECT + FADE_STATE, pack("<I", state))

    def fade_frame(self, seconds):
        self.uc.mem_write(APPLICATION + APPLICATION_CLOCK, pack("<f", 10.0 + seconds))
        rects = self.drawn(FADE, FADE_OBJECT)
        return rects, self.u32(FADE_OBJECT + FADE_STATE), self.f32(FADE_OBJECT + FADE_ALPHA)


def cutscene(guest):
    """Bars asked for on every frame of a scene, then no longer: [(rectangles, (state, amount))] and the memory left."""
    frames = []
    for frame in range(SCENE_FRAMES + AFTER_FRAMES):
        if frame < SCENE_FRAMES:
            guest.call(KEEP_BARS)
        rects = guest.drawn(BAR_TASK)
        frames.append((rects, guest.bar_state()))
    return frames, guest.written()


def fades(guest, amount):
    """The fade to black and the fade back, with the bars at `amount`."""
    guest.set_bars(amount)
    frames = []
    for state in (None, FADING_IN):
        guest.start_fade(state)
        frames += [guest.fade_frame(step / 8) for step in range(10)]
    return frames, guest.written()


def compose(rects, rows):
    """A picture of `rows` rows, each of its own brightness, under full-width rectangles of the 1080-row canvas."""
    picture = [32 + 200 * row / rows for row in range(rows)]
    for color, _, x, y, width, height, _ in rects:
        if x != 0 or width != WIDTH:
            raise RuntimeError(f"a rectangle does not span the canvas: x {x}, width {width}")
        alpha = (color & 0xFF) / 255
        for row in range(rows):
            if y <= (row + 0.5) * HEIGHT / rows < y + height:
                picture[row] *= 1 - alpha
    return picture


def production_changes(exporter, image):
    """(the feature's changes, {Render resolution: its changes}, frame rates planned together with the feature)"""
    with tempfile.TemporaryDirectory(prefix="cfb-cutscene-") as directory:
        path = Path(directory) / "image.bin"
        path.write_bytes(bytes(image))
        out = subprocess.run([exporter, "--export-cutscene-borders", str(path)], capture_output=True, text=True, timeout=60)
    changes = lambda text: [(int(at, 16), bytes.fromhex(data)) for at, data in text]
    patches = changes(re.findall(r"^cutscene-patch ([0-9a-f]+) ([0-9a-f]+)$", out.stdout, re.M))
    resolutions = {name: changes(re.findall(rf"^cutscene-resolution {name} ([0-9a-f]+) ([0-9a-f]+)$", out.stdout, re.M))
                   for name in re.findall(r"^cutscene-with (\S+)$", out.stdout, re.M)}
    rates = {int(hz) for hz in re.findall(r"^cutscene-rate (\d+)$", out.stdout, re.M)}
    if out.returncode or not patches:
        raise SystemExit(f"FAIL: {exporter} exported no cutscene border change (exit {out.returncode})\n{out.stdout}{out.stderr}")
    return patches, resolutions, rates


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("eboot", type=Path)
    parser.add_argument("exporter", type=Path)
    args = parser.parse_args()
    if not args.eboot.is_file() or hashlib.sha256(args.eboot.read_bytes()).hexdigest() != FINGERPRINT:
        print("Unicorn cutscene borders check NOT EXECUTED: the USA 1.00 eboot.bin is unavailable", file=sys.stderr)
        return 77
    image, _, relocs, imported, _, _ = map_eboot(read_module(args.eboot))
    patches, resolutions, rates = production_changes(args.exporter, image)
    failures = []

    def check(condition, text):
        if not condition:
            failures.append(text)

    def report(text):
        if not failures:
            print(text)

    def guest(changes=(), **options):
        return BordersGuest(image, relocs, imported, changes, **options)

    check(set(resolutions) == RESOLUTIONS, f"planned with the resolutions {sorted(resolutions)}")
    check(rates == RATES, f"planned with the frame rates {sorted(rates)}")

    for width, height in CANVASES:
        name = f"{width}x{height}"
        off, off_memory = cutscene(guest(canvas=(width, height)))
        on, on_memory = cutscene(guest(patches, canvas=(width, height)))
        for frame, (rects, (_, amount)) in enumerate(off):
            expected = [(BLACK, 1, 0, 0, width, TOP * amount, 0),
                        (BLACK, 1, 0, height - BOTTOM * amount, width, BOTTOM * amount, 0)] if amount > 0 else []
            check(len(rects) == len(expected) and
                  all(abs(a - b) < 0.01 for got, want in zip(rects, expected) for a, b in zip(got, want)),
                  f"{name}: original bars of frame {frame}: {rects}, expected {expected}")
        amounts = [amount for _, (_, amount) in off]
        check(amounts[:3] == sorted(amounts[:3]) and 0 < amounts[0] < 0.2 and amounts[SCENE_FRAMES - 1] == 1.0,
              f"{name}: the original bars did not slide in: {amounts}")
        check(off[-1] == ([], (-1, 0.0)), f"{name}: the original bars did not leave: {off[-1]}")
        check(all(not rects for rects, _ in on), f"{name}: bars drawn with the option on")
        check([state for _, state in on] == [state for _, state in off] and on_memory == off_memory,
              f"{name}: the option changed the bar task's state")
    report(f"cutscene entry and exit on {len(CANVASES)} canvas sizes: original bars {TOP} and {BOTTOM} high; none with the "
           "option, same task state")

    native = cutscene(guest(flag=True))[0]
    check(native == cutscene(guest(patches))[0], "the option differs from the game's own flag 4 in the bar task")

    for amount in (0.0, 0.5, 1.0):
        off, off_memory = fades(guest(), amount)
        on, on_memory = fades(guest(patches), amount)
        check(on == fades(guest(flag=True), amount)[0], f"fade, bars {amount}: the option differs from the game's flag 4")
        check(on_memory == off_memory, f"fade, bars {amount}: the option changed the fade's state")
        drawn = 0
        for (off_rects, *off_state), (on_rects, *on_state) in zip(off, on):
            check(off_state == on_state and len(off_rects) == len(on_rects), f"fade, bars {amount}: another fade")
            for before, after in zip(off_rects, on_rects):
                drawn += 1
                check(before[:3] == after[:3] and before[2:] == (0, TOP * amount, WIDTH, HEIGHT - 2 * TOP * amount, 0) and
                      after[2:] == (0, 0, WIDTH, HEIGHT, 0), f"fade, bars {amount}: {before} became {after}")
        check(drawn >= 12 and any(alpha == 1.0 for _, _, alpha in on) and any(0 < alpha < 1 for _, _, alpha in on),
              f"fade, bars {amount}: only {drawn} fade frames ran")
        if amount == 0:
            check(off == on, "a fade without bars changed")
    report("fade to black and back with no, half and whole bars: same colours and timing; whole picture with the option")

    bars = cutscene(guest())[0][SCENE_FRAMES - 1][0]
    half = next(frame for frame in fades(guest(), 1.0)[0] if frame[2] == 0.5)[0]
    half_on = next(frame for frame in fades(guest(patches), 1.0)[0] if frame[2] == 0.5)[0]
    for rows in ROWS:
        picture, boxed = compose([], rows), compose(bars, rows)
        first, last = round(TOP * rows / HEIGHT), round((HEIGHT - BOTTOM) * rows / HEIGHT)
        check(not any(boxed[:first - 1]) and not any(boxed[last + 1:]) and boxed[first + 1:last - 1] == picture[first + 1:last - 1],
              f"{rows} rows: the original bars do not cover only the edges")
        faded, faded_on = compose(half + bars, rows), compose(half_on, rows)
        check(faded_on[first + 1:last - 1] == faded[first + 1:last - 1], f"{rows} rows: the scene between the bars changed")
        ratios = {round(a / b, 6) for a, b in zip(faded_on, picture)}
        check(len(ratios) == 1 and 0 < min(ratios) < 1, f"{rows} rows: the fade is not even: {sorted(ratios)}")
        check(min(faded_on) > 0, f"{rows} rows: black rows remain with the option")
    report(f"composed pictures of {', '.join(map(str, ROWS))} rows: only the bar rows change and fades stay even")

    for name, changes in resolutions.items():
        combined = list(patches) + changes
        check(cutscene(guest(combined))[0] == cutscene(guest(patches))[0] and
              fades(guest(combined), 1.0)[0] == fades(guest(patches), 1.0)[0], f"{name}: another result")
    report(f"together with Render resolution {', '.join(resolutions)}: same result; frame rates planned without conflict: "
           f"{', '.join(map(str, sorted(rates)))}")

    for failure in failures:
        print(f"FAIL: {failure}")
    print(f"Unicorn cutscene borders check: {'FAILED' if failures else 'passed'} (USA 1.00 guest code executed)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
