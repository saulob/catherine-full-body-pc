"""Run the game's own save code (USA 1.00) under Unicorn against the production save runtime (CFB-FS5CT5).

The game keeps everything in one file: Story positions, then one block with the settings and the records of Babel,
Rapunzel and the Colosseum. Its save device (list, slot save and load, system data read and write) and its save thread
execute here; every save data and file call goes to the compiled production runtime
(cfb-save-progress-tests --serve), which works on synthetic saves in an isolated temporary folder. Restarting the game
is a new helper process, and a game that stops in the middle of a save is a killed one.
"""

import argparse
import contextlib
from concurrent.futures import ThreadPoolExecutor
import hashlib
from pathlib import Path
import re
import shutil
from struct import pack, unpack
import subprocess
import sys
import tempfile
import threading
import time

try:
    import unicorn  # noqa: F401
    from unicorn import UC_HOOK_CODE
except ImportError as error:
    print(f"Unicorn save progress check NOT EXECUTED ({error})", file=sys.stderr)
    sys.exit(77)

sys.path.insert(0, str(Path(__file__).resolve().parent))
from unicorn_msg_dialog import BASE, CALL_SECONDS, FINGERPRINT, Guest, IMPORTS, map_eboot, nid, read_module

DEVICE_CREATE, DEVICE = 0x632B0, 0xB109B8
ALLOCATE, LIST, LIST_SYNC, SLOT_SAVE, SLOT_SAVE_SYNC, SLOT_LOAD, SLOT_LOAD_SYNC, READ, READ_SYNC, WRITE, WRITE_SYNC = (
    0x28, 0x58, 0x60, 0x68, 0x70, 0x78, 0x80, 0x88, 0x90, 0x98, 0xA0)
START_TASK, SAVE_THREAD, TASK_STATUS = 0x66640, 0x6CEC0, 0xB10AF0
THREAD_OPERATION, THREAD_ARGUMENT, THREAD_STATUS = 0xB38CFC, 0xB38D00, 0xB38D10
OPERATOR_NEW, OPERATOR_DELETE, THREAD_SLEEP = 0xDECC0, 0xDED30, 0x432A40
MALLOC, FREE, FILL = 0x3F13D0, 0x3F1410, 0x402830
ICON_LOAD, ICON_RELEASE, ICON_DATA, ICON_BYTES = 0x93C80, 0x93CB0, 0x93CA0, 0x93CC0
MEMORY, MEMORY_SIZE, BUFFERS = 0x26000000000, 0x800000, 0x27000000000
FILE_SIZE, POSITION, POSITIONS, SYSTEM, SYSTEM_SIZE = 0xD2000, 0x8000, 20, 0xC8000, 0xA000
ROW = 0x48
IO_ERROR = 0x809F000B
SAVE = "SAVEDATA00"
# The runtime flushes saves to disk: how long that takes is the host's, not the emulated code's.
REQUEST_SECONDS = 30.0
NAMES = """memset memcpy strcpy strncpy strcat strncat snprintf printf sceKernelOpen sceKernelClose sceKernelRead
    sceKernelWrite sceKernelLseek sceKernelStat sceKernelFstat sceSaveDataInitialize3 sceSaveDataTerminate
    sceSaveDataMount2 sceSaveDataUmount sceSaveDataUmountWithBackup sceSaveDataSetParam sceSaveDataGetParam
    sceSaveDataGetMountInfo sceSaveDataSaveIcon sceUserServiceGetInitialUser sceRtcGetCurrentClockLocalTime
    sceRtcGetTick sceSaveDataDialogProgressBarSetValue""".split()


class Runtime:
    """One game process's save runtime: a text line per call, answered by '<result> <bytes>' and that many bytes."""

    command = None

    def __init__(self, user, log):
        self.log = open(log, "ab")
        self.process = subprocess.Popen([*self.command, "--serve", str(user)], stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=self.log)

    def call(self, line, payload=b""):
        watchdog = threading.Timer(REQUEST_SECONDS, self.process.kill)
        watchdog.start()
        try:
            self.process.stdin.write(line.encode() + b"\n" + payload)
            self.process.stdin.flush()
            header = self.process.stdout.readline().split()
            if len(header) != 2:
                raise RuntimeError(f"the save runtime stopped or took over {REQUEST_SECONDS:.0f} s at '{line}'")
            return int(header[0]), self.process.stdout.read(int(header[1]))
        finally:
            watchdog.cancel()

    def stop(self, killed=False):
        stuck = False
        if self.process.poll() is None:
            if killed:
                self.process.kill()
            else:
                self.process.stdin.close()
            try:
                self.process.wait(timeout=20)
            except subprocess.TimeoutExpired:
                stuck = True
                self.process.kill()
                self.process.wait(timeout=20)
        self.process.stdout.close()
        self.log.close()
        if stuck:
            raise RuntimeError("the save runtime did not end when its input closed")


class Killed(Exception):
    pass


class SaveGuest(Guest):
    call_seconds = CALL_SECONDS + REQUEST_SECONDS

    def __init__(self, image, relocs, imported, runtime):
        super().__init__(image, relocs, imported, None, None)
        self.runtime, self.upper = runtime, {}
        self.fail_reads = self.fail_writes = False
        self.stop_at = self.when_written = None
        self.host_seconds = self.unmount_delay = 0.0
        self.printed, self.written = [], []
        known = {nid(name): name for name in NAMES}
        self.import_names = {at: known.get(name, name) for at, name in self.import_names.items()}
        self.uc.mem_map(MEMORY, MEMORY_SIZE)
        self.uc.mem_map(BUFFERS, 0x40000)
        self.next = MEMORY
        for rva, run in ((OPERATOR_NEW, lambda: self.allocate(self.reg("RDI"))), (OPERATOR_DELETE, lambda: 0),
                         (MALLOC, lambda: self.allocate(self.reg("RDI"))), (FREE, lambda: 0), (THREAD_SLEEP, lambda: 0),
                         (FILL, lambda: self.fill(self.reg("RDI"), self.reg("RSI"))), (START_TASK, self.start_task),
                         (ICON_LOAD, lambda: BUFFERS + 0x30000), (ICON_RELEASE, lambda: 0), (ICON_DATA, lambda: 0),
                         (ICON_BYTES, self.icon)):
            self.uc.hook_add(UC_HOOK_CODE, lambda _uc, _at, _size, _data, run=run: self.ret(run()),
                             begin=BASE + rva, end=BASE + rva)
        self.operation = None
        self.call(DEVICE_CREATE)
        self.method(ALLOCATE)

    def on_guest_helper(self, uc, address, size, data):
        pass

    def call(self, rva, *args):
        self.host_seconds, start = 0.0, time.monotonic()
        result = super().call(rva, *args)
        if time.monotonic() - start - self.host_seconds > CALL_SECONDS:
            raise RuntimeError(f"{rva:#x}: {CALL_SECONDS:.0f} s of emulation exceeded")
        return result

    def allocate(self, size):
        at, self.next = self.next, self.next + ((size + 63) & ~63)
        if self.next > MEMORY + MEMORY_SIZE:
            self.fail("guest memory exhausted")
        return at

    def fill(self, at, size):
        self.uc.mem_write(at, bytes(size))
        return at

    def icon(self):
        self.uc.mem_write(self.reg("RDX"), pack("<I", 64))
        return BUFFERS + 0x30000

    def start_task(self):
        self.operation = self.reg("RDI") & 0xFFFFFFFF
        self.uc.mem_write(BASE + TASK_STATUS, pack("<I", 0))
        return 0

    def method(self, slot, *args):
        """A method of the save device by its place in the virtual table."""
        device = self.u64(BASE + DEVICE)
        entry = self.u64(self.u64(device) + slot) - BASE
        if len(args) > 1:
            self.reg("RDX", args[1])
        return self.call(entry, device, *args[:1]) & 0xFFFFFFFF

    def finish(self, sync):
        """What the task that owns the save thread does: the thread runs, its result becomes the device's status."""
        for at, value in ((THREAD_OPERATION, self.operation), (THREAD_ARGUMENT, 0), (THREAD_STATUS, 0)):
            self.uc.mem_write(BASE + at, pack("<I", value))
        self.call(SAVE_THREAD)
        self.uc.mem_write(BASE + TASK_STATUS, pack("<I", self.u32(BASE + THREAD_STATUS)))
        result = unpack("<i", pack("<I", self.method(sync)))[0]
        if not result:
            raise RuntimeError("the save thread ended without a result")
        return result

    # The game's operations, each with the buffers its screens pass.
    def list(self):
        self.fill(BUFFERS, ROW * POSITIONS)
        self.method(LIST, BUFFERS)
        result = self.finish(LIST_SYNC)
        rows = bytes(self.uc.mem_read(BUFFERS, ROW * POSITIONS))
        return result, {i for i in range(POSITIONS) if rows[ROW * i + 1] == 1}

    def save_slot(self, index, progress):
        self.uc.mem_write(BUFFERS, (pack("<BB", index, 0) + bytes(ROW - 2) + progress).ljust(POSITION, b"\0"))
        self.method(SLOT_SAVE, BUFFERS, POSITION)
        return self.finish(SLOT_SAVE_SYNC)

    def load_slot(self, index, size):
        self.fill(BUFFERS, POSITION)
        self.method(SLOT_LOAD, index, BUFFERS)
        return self.finish(SLOT_LOAD_SYNC), bytes(self.uc.mem_read(BUFFERS + ROW, size))

    def read_system(self):
        self.fill(BUFFERS, SYSTEM_SIZE)
        self.method(READ, BUFFERS)
        return self.finish(READ_SYNC), bytes(self.uc.mem_read(BUFFERS, SYSTEM_SIZE))

    def write_system(self, block):
        self.uc.mem_write(BUFFERS, block)
        self.method(WRITE, BUFFERS, SYSTEM_SIZE)
        return self.finish(WRITE_SYNC)

    def text(self, at):
        out = b""
        while b"\0" not in out:
            out += bytes(self.uc.mem_read(at + len(out), 16))
        return out.split(b"\0")[0]

    def format(self, template, values):
        def one(match):
            value = next(values)
            if match[2] == b"s":
                return self.text(value)
            return (b"%" + match[1] + (b"d" if match[2] in b"ud" else match[2])) % (value & 0xFFFFFFFF)
        return re.sub(rb"%([0-9]*)([a-z])", one, template)

    def registers(self, first):
        for name in ("RDI", "RSI", "RDX", "RCX", "R8", "R9")[first:]:
            yield self.reg(name)

    def on_import(self, uc, address, size, data):
        name = self.import_names.get(address)
        rdi, rsi, rdx, rcx = (self.reg(r) for r in ("RDI", "RSI", "RDX", "RCX"))
        start = time.monotonic()
        value = self.answer(name, rdi, rsi, rdx, rcx)
        self.host_seconds += time.monotonic() - start
        if value is None:
            return self.fail(f"unexpected import {name} called from {self.u64(self.reg('RSP')) - BASE:#x}")
        self.reg("RAX", value & 0xFFFFFFFFFFFFFFFF)

    def answer(self, name, rdi, rsi, rdx, rcx):
        uc, call = self.uc, self.runtime.call
        read = lambda at, size: bytes(uc.mem_read(at, size))
        if name == "memset":
            uc.mem_write(rdi, bytes([rsi & 0xFF]) * rdx)
        elif name == "memcpy":
            uc.mem_write(rdi, read(rsi, rdx))
        elif name == "strncpy":
            uc.mem_write(rdi, self.text(rsi)[:rdx].ljust(rdx, b"\0"))
        elif name == "strcpy":
            uc.mem_write(rdi, self.text(rsi) + b"\0")
        elif name in ("strcat", "strncat"):
            uc.mem_write(rdi + len(self.text(rdi)), self.text(rsi) + b"\0")
        elif name == "snprintf":
            out = self.format(self.text(rdx), self.registers(3))
            uc.mem_write(rdi, out[:rsi - 1] + b"\0")
            return len(out)
        elif name == "printf":
            self.printed.append(self.format(self.text(rdi), self.registers(1)).decode("ascii", "replace"))
            return 0
        elif name == "sceUserServiceGetInitialUser":
            uc.mem_write(rdi, pack("<i", 1))
            return 0
        elif name in ("sceRtcGetCurrentClockLocalTime", "sceRtcGetTick"):
            uc.mem_write(rsi if name == "sceRtcGetTick" else rdi, bytes(8))
            return 0
        elif name == "sceSaveDataDialogProgressBarSetValue":
            return 0
        elif name == "sceSaveDataInitialize3":
            return call("init")[0]
        elif name == "sceSaveDataMount2":
            user, directory, blocks, mode = self.u32(rdi), self.text(self.u64(rdi + 8)).decode(), self.u64(rdi + 16), self.u32(rdi + 24)
            if self.fail_reads and mode == 1:
                return IO_ERROR - 2**32
            result, mounted = call(f"mount {user} {directory} {blocks} {mode}")
            uc.mem_write(rsi, mounted)
            return result
        elif name in ("sceSaveDataUmount", "sceSaveDataUmountWithBackup"):
            if self.stop_at == "unmount" and self.written:
                raise Killed
            time.sleep(self.unmount_delay)
            self.unmount_delay = 0.0
            return call(f"umount {self.text(rdi).decode()}")[0]
        elif name == "sceSaveDataSetParam":
            return call(f"setparam {self.text(rdi).decode()} {rsi & 0xFFFFFFFF} {rcx}", read(rdx, rcx))[0]
        elif name == "sceSaveDataGetParam":
            result, value = call(f"getparam {self.text(rdi).decode()} {rsi & 0xFFFFFFFF} {rcx}")
            uc.mem_write(rdx, value)
            return result
        elif name == "sceSaveDataGetMountInfo":
            result, value = call(f"info {self.text(rdi).decode()}")
            uc.mem_write(rsi, value)
            return result
        elif name == "sceSaveDataSaveIcon":
            size = self.u64(rsi + 16)
            return call(f"icon {self.text(rdi).decode()} {size}", read(self.u64(rsi), size))[0]
        elif name == "sceKernelOpen":
            # A descriptor without write access makes the runtime's own write fail.
            flags = 0 if self.fail_writes and rsi & 3 else rsi & 0xFFFFFFFF
            return call(f"open {flags} {rdx & 0xFFFF} {self.text(rdi).decode()}")[0]
        elif name == "sceKernelClose":
            return call(f"close {rdi & 0xFFFFFFFF}")[0]
        elif name == "sceKernelRead":
            result, value = call(f"read {rdi & 0xFFFFFFFF} {rdx}")
            uc.mem_write(rsi, value)
            return result
        elif name == "sceKernelWrite":
            data = read(rsi, rdx)
            self.written.append(data)
            if self.when_written:
                self.when_written()
            if self.stop_at == "write":
                call(f"write {rdi & 0xFFFFFFFF} {rdx // 2}", data[:rdx // 2])
                raise Killed
            return call(f"write {rdi & 0xFFFFFFFF} {rdx}", data)[0]
        elif name == "sceKernelLseek":
            return call(f"lseek {rdi & 0xFFFFFFFF} {unpack('<q', pack('<Q', rsi))[0]} {rdx & 0xFFFFFFFF}")[0]
        elif name in ("sceKernelStat", "sceKernelFstat"):
            result, value = call(f"stat {self.text(rdi).decode()}" if name == "sceKernelStat" else f"fstat {rdi & 0xFFFFFFFF}")
            uc.mem_write(rsi, value)
            return result
        else:
            return None
        return rdi

    def emulate_avx256(self):
        """The save code moves whole ymm registers (vmovups) and clears them (vxorps r,r,r); anything else is refused."""
        rip = self.reg("RIP")
        code = self.uc.mem_read(rip, 16)
        if code[0] == 0xC5:
            r, x_, b, m, vex, at = 1 - (code[1] >> 7), 0, 0, 1, code[1], 2
        elif code[0] == 0xC4:
            r, x_, b, m, vex, at = (1 - (code[1] >> 7), 1 - (code[1] >> 6 & 1), 1 - (code[1] >> 5 & 1), code[1] & 31,
                                    code[2], 3)
        else:
            return False
        if m != 1 or not vex >> 2 & 1 or vex & 3:
            return False
        op, modrm = code[at], code[at + 1]
        reg = (modrm >> 3 & 7) | r << 3
        if op == 0x57 and modrm >> 6 == 3 and (~vex >> 3 & 15) == (modrm & 7 | b << 3) == reg:
            self.reg(f"XMM{reg}", 0)
            self.upper[reg] = bytes(16)
            self.reg("RIP", rip + at + 2)
            return True
        if op not in (0x10, 0x11) or modrm >> 6 == 3:
            return False
        address, length = self.address_of(code, at + 1, x_, b, lambda n: rip + at + 1 + n)
        if op == 0x10:
            value = bytes(self.uc.mem_read(address, 32))
            self.reg(f"XMM{reg}", int.from_bytes(value[:16], "little"))
            self.upper[reg] = value[16:]
        else:
            if reg not in self.upper:
                return False
            self.uc.mem_write(address, self.reg(f"XMM{reg}").to_bytes(16, "little") + self.upper[reg])
        self.reg("RIP", rip + at + 1 + length)
        return True


class World:
    """An isolated user folder and the game sessions run on it."""

    def __init__(self, folder, game):
        self.folder, self.game, self.sessions, self.guest = folder, game, 0, None
        self.saves = folder / "user" / "savedata" / "1" / "CUSA14836"
        self.file = self.saves / SAVE / "SYSTEM.DAT"
        self.log = folder / "runtime.log"
        (folder / "user").mkdir()

    def start(self):
        if self.guest:
            self.stop()
        self.sessions += 1
        self.guest = SaveGuest(*self.game, Runtime(self.folder / "user", self.log))
        return self.guest

    def stop(self, killed=False):
        guest, self.guest = self.guest, None
        if guest:
            guest.runtime.stop(killed)

    def used(self):
        data = self.file.read_bytes()
        return {i for i in range(25) if data[i * POSITION + 1] == 1}


def pattern(seed, size):
    out = b""
    while len(out) < size:
        out += hashlib.sha256(f"{seed}/{len(out)}".encode()).digest()
    return out[:size]


class Checks:
    def __init__(self):
        self.count, self.failures = 0, []

    def __call__(self, condition, message):
        self.count += 1
        if not condition:
            self.failures.append(message)


PROGRESS = 0x3634


def verify(check, world, story, system, when):
    """A new session finds every Story position, loads its progress and reads the system data as last written."""
    guest = world.start()
    result, block = guest.read_system()
    check(result == 1 and block == system, f"{when}: system data")
    result, used = guest.list()
    check(result == 1 and used == set(story), f"{when}: listed {sorted(used)}, saved {sorted(story)}")
    for index, progress in story.items():
        result, loaded = guest.load_slot(index, PROGRESS)
        check(result == 1 and loaded == progress, f"{when}: Story position {index}")
    check(world.used() == set(story) and world.file.stat().st_size == FILE_SIZE, f"{when}: file")
    return guest


def save_story(guest, index, progress, system):
    """The save screen: the list, the position, then the system data."""
    return guest.list()[0] == 1 and guest.save_slot(index, progress) == 1 and guest.write_system(system) == 1


def new_player(check, world):
    """First start without a save, then one Story position."""
    guest, system = world.start(), pattern("first", SYSTEM_SIZE)
    check(guest.read_system()[0] == -1, "a first start reads no save")
    check(guest.write_system(system) == 1 and world.used() == set(), "a first start creates the save")
    story = {0: pattern("story 0", PROGRESS)}
    check(save_story(guest, 0, story[0], system), "first Story save")
    return story, system


def modes_keep_story(check, world):
    story, system = new_player(check, world)
    guest = verify(check, world, story, system, "after a restart")
    for turn in range(3):
        for mode in ("babel", "rapunzel", "colosseum"):
            system = pattern(f"{mode} {turn}", SYSTEM_SIZE)
            guest.written.clear()
            check(guest.write_system(system) == 1, f"{mode} saves its result")
            check([len(data) for data in guest.written] == [SYSTEM_SIZE], f"{mode} writes the system data only")
            guest = verify(check, world, story, system, f"{mode}, turn {turn}")
        index = 4 + turn
        story[index] = pattern(f"story {index}", PROGRESS)
        check(save_story(guest, index, story[index], system), f"Story position {index}")
        guest = verify(check, world, story, system, f"Story, turn {turn}")
    leftovers = {entry.name for entry in world.saves.iterdir()} - {SAVE, SAVE + ".sce_sys"}
    check(not leftovers, f"left behind {leftovers}")


def stopped_game(check, world):
    story, system = new_player(check, world)
    for step in ("write", "unmount"):
        for what in ("babel", "story"):
            guest = world.start()
            guest.list()
            guest.stop_at = step
            guest.written.clear()
            try:
                guest.write_system(pattern("lost", SYSTEM_SIZE)) if what == "babel" else guest.save_slot(9, pattern("lost", PROGRESS))
                check(False, f"{what} was not stopped at {step}")
            except Killed:
                pass
            world.stop(killed=True)
            verify(check, world, story, system, f"stopped at {step} while saving {what}")


def failed_list(check, world):
    """The game shows a list it could not read as an empty one, and its next save rewrites the whole file."""
    story, system = new_player(check, world)
    guest = world.guest
    story[1] = pattern("story 1", PROGRESS)
    check(save_story(guest, 1, story[1], system), "second Story save")
    guest.fail_reads = True
    result, used = guest.list()
    check(result == -1 and not used, "a list that fails reads as empty")
    guest.fail_reads = False
    guest.written.clear()
    result = guest.save_slot(2, pattern("story 2", PROGRESS))
    whole = b"".join(guest.written)
    kept = {i for i in range(25) if whole[i * POSITION + 1] == 1}
    check(len(whole) == FILE_SIZE and kept == {2}, f"the game rewrites the file with {sorted(kept)} only")
    check(result == -1, "the save that would empty Story is reported as failed")
    guest = verify(check, world, story, system, "after a save over a failed list")
    story[2] = pattern("story 2", PROGRESS)
    check(save_story(guest, 2, story[2], system), "the save works once the list is read")
    verify(check, world, story, system, "after the repeated save")


def failed_write(check, world):
    story, system = new_player(check, world)
    guest = world.guest
    guest.fail_writes = True
    check(guest.write_system(pattern("lost", SYSTEM_SIZE)) == -1, "a failed write of the system data is reported")
    guest.list()
    check(guest.save_slot(3, pattern("lost", PROGRESS)) == -1, "a failed write of a Story save is reported")
    verify(check, world, story, system, "after failed writes")


def folder_in_use(check, world):
    """The swap cannot finish (a file takes the aside name while the game writes): the save is complete and listed."""
    story, system = new_player(check, world)
    blocker = world.saves / (SAVE + ".cfb-old")
    guest = world.start()
    guest.list()
    guest.when_written = lambda: blocker.write_bytes(b"in use")
    story[5] = pattern("story 5", PROGRESS)
    check(guest.save_slot(5, story[5]) == 1, "the save is complete although the swap waits")
    guest = world.start()
    result, block = guest.read_system()
    check(result == 1 and block == system, "system data while the swap waits")
    result, used = guest.list()
    check(result == 1 and used == set(story), f"listed {sorted(used)} while the swap waits")
    check(guest.write_system(system) == -1, "nothing is written over a save whose swap waits")
    # The folder is free again before the player saves: what the list showed is what the game writes back.
    blocker.unlink()
    story[6] = pattern("story 6", PROGRESS)
    check(guest.save_slot(6, story[6]) == 1, "the save after the folder is free")
    verify(check, world, story, system, "once the folder is free")


def slow_storage(check, world):
    """A flush that outlasts the emulation budget is not a hung game."""
    story, system = new_player(check, world)
    guest = world.guest
    guest.unmount_delay = CALL_SECONDS + 0.5
    system = pattern("slow", SYSTEM_SIZE)
    check(guest.write_system(system) == 1 and not guest.unmount_delay, "a save on slow storage")
    verify(check, world, story, system, "after a slow save")


def existing_save(check, world):
    """A save of 0.1.1: the same file and folders, written without the game here."""
    story, system = {i: pattern(f"old {i}", PROGRESS) for i in (0, 7, 19)}, pattern("old", SYSTEM_SIZE)
    data = bytearray(FILE_SIZE)
    for index, progress in story.items():
        data[index * POSITION:index * POSITION + 2] = bytes((index, 1))
        data[index * POSITION + ROW:index * POSITION + ROW + PROGRESS] = progress
    data[SYSTEM:] = system
    world.file.parent.mkdir(parents=True)
    world.file.write_bytes(data)
    guest = verify(check, world, story, system, "a save of 0.1.1")
    check(world.file.read_bytes() == bytes(data), "reading a save changes nothing")
    system = pattern("babel on 0.1.1", SYSTEM_SIZE)
    check(guest.write_system(system) == 1, "Babel on a save of 0.1.1")
    verify(check, world, story, system, "Babel on a save of 0.1.1")


# A restart of the game costs a process: the scenarios run at the same time, each in its own folder.
WORKERS = 3
SCENARIOS = (modes_keep_story, stopped_game, failed_list, failed_write, folder_in_use, slow_storage, existing_save)


def play(scenario, game):
    check, folder = Checks(), Path(tempfile.mkdtemp(prefix="cfb-save-progress-"))
    world, log = World(folder, game), ""
    try:
        scenario(check, world)
        world.stop()
    except (RuntimeError, OSError) as error:
        check(False, f"{type(error).__name__}: {error}")
    finally:
        with contextlib.suppress(RuntimeError, OSError):
            world.stop()
        if check.failures and world.log.is_file():
            log = world.log.read_text("utf-8", "replace")[-3000:]
        shutil.rmtree(folder, ignore_errors=True)
    return check, world, log


def run(game, command):
    Runtime.command = command
    failed = 0
    with ThreadPoolExecutor(WORKERS) as pool:
        results = [(scenario, pool.submit(play, scenario, game)) for scenario in SCENARIOS]
    for scenario, result in results:
        check, world, log = result.result()
        failed += len(check.failures)
        if log:
            print(log)
        print(f"{scenario.__name__}: {check.count} checks, {len(check.failures)} failures, {world.sessions} sessions")
        for failure in check.failures:
            print(f"FAIL: {scenario.__name__}: {failure}")
    print(f"Unicorn save progress check: {'FAILED' if failed else 'passed'} (USA 1.00 guest code executed)")
    return 1 if failed else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("eboot", type=Path)
    parser.add_argument("runtime", type=Path)
    args = parser.parse_args()
    if not args.eboot.is_file() or hashlib.sha256(args.eboot.read_bytes()).hexdigest() != FINGERPRINT:
        print("Unicorn save progress check NOT EXECUTED: the USA 1.00 eboot.bin is unavailable", file=sys.stderr)
        return 77
    image, _, relocs, imported, _, _ = map_eboot(read_module(args.eboot))
    return run((image, relocs, imported), [str(args.runtime)])


if __name__ == "__main__":
    sys.exit(main())
