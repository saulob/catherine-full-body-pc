"""Run the game's offline start-up network check (USA 1.00) under Unicorn with the runtime's MsgDialog answers.

Signed out of PSN, the game asks NetworkMessage 6 ("You must be signed in... Attempt to connect?"); NO leads to 8
("Network features will be unavailable. Okay to continue?"); YES to 8 ends the check offline, NO returns to 6. The
game's own state machine, dialog manager and result reader execute here; the imports answer as the offline runtime
binds them, and every MsgDialog answer and the flow's guest state come from the production export
(cfb-import-registry-tests --export-msg-dialog). The earlier result layout must reproduce the endless loop, the
production policy must end the check with NO then YES and no network, and every other confirmation must be refused.
The production locator finds the check in the executable (never by address); the answer to a confirmation needs the state
word and the text pointer of the game's own message 8, both read from the guest's memory.
"""

import argparse
import hashlib
from pathlib import Path
import re
from struct import pack, unpack
import subprocess
import sys
import tempfile
import time

try:
    from unicorn import Uc, UcError, UC_ARCH_X86, UC_MODE_64, UC_HOOK_CODE, UC_HOOK_MEM_INVALID, UC_QUERY_TIMEOUT
    from unicorn import UC_ERR_INSN_INVALID
    from unicorn import x86_const as x
except ImportError as error:
    print(f"Unicorn MsgDialog check NOT EXECUTED ({error})", file=sys.stderr)
    sys.exit(77)

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / "scripts"))
from prepare_image import KIND_CODE, map_eboot
from ps4_module import nid, read_module

FINGERPRINT = "715325ea0a2adec640fa65bab0138de01a11b5bb85d552aba0f3d722eeacf96d"
NP_INIT, NP_CHECK_START, NP_CHECK_STEP = 0x1628F0, 0x154600, 0x154620
DIALOG_FACTORY, DIALOG_UPDATE = 0x6E8B0, 0x63BF0
DIALOG_MANAGER, NP_STATE, CHECK_DONE = 0xB10A28, 0xB49AC0, 0xB49A90
SET_TEXT_BY_ID, SET_TEXT_BY_POINTER, OPEN_DIALOG, IS_RUNNING, READ_BUTTON = 0x63C70, 0x63C50, 0x63BE0, 0x63D00, 0x63D20
OPERATOR_NEW = 0xDED00
STATE_WORD, TABLE_OBJECT, ASK_STATE, CONTINUE_MESSAGE = 0xB49A8C, 0xB10A38, 9, 8
ALTERNATE_ENTRIES = {0x163C60: "message 6", 0x163ED0: "message 8"}
MESSAGES = 16
BUTTON_OK, BUTTON_NO = 1, 2
NP_SIGNED_OUT = 1
BASE, IMPORTS, DATA, HEAP, STACK, SENTINEL, TEXTS = (0x10000000000, 0x20000000000, 0x21000000000, 0x22000000000,
                                                    0x23000000000, 0x24000000000, 0x25000000000)
STACK_SIZE, HEAP_SIZE = 0x100000, 0x100000
FRAMES_FIXED, FRAMES_LOOP = 10, 60
CALL_SECONDS, CALL_INSTRUCTIONS = 5.0, 1_000_000
GPR64 = "RAX RCX RDX RBX RSP RBP RSI RDI R8 R9 R10 R11 R12 R13 R14 R15".split()
STATUS_NONE, STATUS_INITIALIZED, STATUS_FINISHED = 0, 1, 3
LEGACY_RESULT = pack("<III", 0, 1, 0)
OFFLINE_IMPORTS = {"sceSysmoduleLoadModule", "sceUserServiceInitialize", "sceUserServiceGetInitialUser",
                   "sceNpRegisterStateCallbackA", "sceNpGetState", "sceNpSetContentRestriction",
                   "sceMsgDialogInitialize", "sceMsgDialogGetStatus", "sceMsgDialogOpen", "sceMsgDialogUpdateStatus",
                   "sceMsgDialogGetResult", "sceMsgDialogTerminate", "sceMsgDialogClose",
                   "__cxa_guard_acquire", "__cxa_guard_release", "__cxa_atexit"}
SIGNIN_IMPORTS = {"sceSigninDialogInitialize", "sceSigninDialogOpen", "sceSigninDialogUpdateStatus",
                  "sceSigninDialogGetResult", "sceSigninDialogTerminate"}


def production_policy(exporter, image):
    """(located flow (state rva, table rva, ask) or None, {(located, type, in state, is message 8): result bytes}),
    from the compiled production exporter run on `image` (laid out by RVA) in an isolated temporary directory."""
    with tempfile.TemporaryDirectory(prefix="cfb-msgdialog-") as directory:
        path = Path(directory) / "image.bin"
        path.write_bytes(bytes(image))
        out = subprocess.run([exporter, "--export-msg-dialog", str(path)], capture_output=True, text=True, timeout=60)
    flow = re.search(r"^msg-dialog-flow ([0-9a-f]+) ([0-9a-f]+) (\d+)$", out.stdout, re.M)
    none = re.search(r"^msg-dialog-flow none (.*)$", out.stdout, re.M)
    answers = {(int(l), int(t), int(i), int(m)): bytes.fromhex(h) for l, t, i, m, h in
               re.findall(r"^msg-dialog-answer ([01]) (\d+) ([01]) ([01]) ([0-9a-f]{24})$", out.stdout, re.M)}
    if out.returncode or not (flow or none) or len(answers) != 28:
        raise SystemExit(f"FAIL: {exporter} exported no MsgDialog policy (exit {out.returncode})\n{out.stdout}{out.stderr}")
    located = (int(flow.group(1), 16), int(flow.group(2), 16), int(flow.group(3))) if flow else None
    return located, none.group(1) if none else None, answers


def message_table():
    """The game's NetworkMessage data as the production exporter lays it out: header, (id, offset) entries, texts."""
    first = 0x10 + 8 * MESSAGES
    data = bytearray(pack("<II", 1, MESSAGES) + bytes(8 + 8 * MESSAGES))
    texts = bytearray()
    for i in range(MESSAGES):
        data[0x10 + 8 * i:0x18 + 8 * i] = pack("<II", i, first + len(texts))
        texts += f"NetworkMessage {i}".encode().ljust(0x30, b"\0")
    return bytes(data[:first]) + bytes(texts)


def button_of(result):
    """What the game's reader (+0x6ecd0) returns: the button when the result is 0, else a cancel."""
    return 0 if unpack("<I", result[4:8])[0] else unpack("<I", result[8:12])[0]


class Guest:
    call_seconds = CALL_SECONDS

    def __init__(self, image, relocs, imported, flow, answers, forced=None):
        self.uc = uc = Uc(UC_ARCH_X86, UC_MODE_64)
        self.flow, self.answers, self.forced = flow, answers, forced
        self.error = None
        self.status = STATUS_NONE
        self.result = b""
        self.opened = []  # (message index or None, button type, in the continue state, answered button)
        self.imports_called = set()
        self.heap = HEAP
        self.executed = 0
        self.zero_upper = set()
        size = (len(image) + 0xFFFF) & ~0xFFFF
        uc.mem_map(BASE, size)
        uc.mem_write(BASE, bytes(image))
        names = {nid(name): name for name in OFFLINE_IMPORTS | SIGNIN_IMPORTS}
        names.update({"3GPpjQdAMTw": "__cxa_guard_acquire", "9rAeANT2tyE": "__cxa_guard_release",
                      "tsvEmnenz48": "__cxa_atexit", "Ou3iL1abvng": "__stack_chk_fail"})
        identities = list(imported)
        self.import_names = {}
        uc.mem_map(IMPORTS, 0x100000)
        uc.mem_write(IMPORTS, b"\xc3" * 0x100000)
        uc.mem_map(DATA, 0x100000)
        uc.mem_write(DATA, pack("<Q", 0x5A17C0DE5A17C0DE) * (0x100000 // 8))
        for target, kind, value, addend in relocs:
            if kind == 0:
                address = BASE + value
            elif kind == KIND_CODE:
                address = IMPORTS + value * 16
                self.import_names[address] = names.get(identities[value][0], identities[value][0])
            else:
                address = DATA + value * 0x100 + addend
            uc.mem_write(BASE + target, pack("<Q", address))
        uc.mem_map(HEAP, HEAP_SIZE)
        uc.mem_map(STACK, STACK_SIZE)
        uc.mem_map(SENTINEL, 0x1000)
        uc.mem_write(SENTINEL, b"\xf4")
        uc.mem_map(TEXTS, 0x10000)
        uc.hook_add(UC_HOOK_CODE, self.on_import, begin=IMPORTS, end=IMPORTS + 0xFFFFF)
        uc.hook_add(UC_HOOK_CODE, self.on_guest_helper, begin=BASE + OPERATOR_NEW, end=BASE + OPERATOR_NEW)
        uc.hook_add(UC_HOOK_MEM_INVALID, self.on_invalid)
        uc.hook_add(UC_HOOK_CODE, self.on_instruction)

    def reg(self, name, value=None):
        register = getattr(x, f"UC_X86_REG_{name}")
        if value is None:
            return self.uc.reg_read(register)
        self.uc.reg_write(register, value)

    def u32(self, address):
        return unpack("<I", self.uc.mem_read(address, 4))[0]

    def u64(self, address):
        return unpack("<Q", self.uc.mem_read(address, 8))[0]

    def fail(self, message):
        if not self.error:
            self.error = message
        self.uc.emu_stop()

    def on_invalid(self, uc, access, address, size, value, data):
        self.fail(f"invalid memory access {access} at {address:#x} (rip {self.reg('RIP'):#x})")
        return False

    def on_instruction(self, uc, address, size, data):
        self.executed += 1
        if self.executed > CALL_INSTRUCTIONS:
            self.fail(f"instruction limit {CALL_INSTRUCTIONS} reached at {address - BASE:#x}")

    def ret(self, value):
        rsp = self.reg("RSP")
        self.reg("RAX", value & 0xFFFFFFFFFFFFFFFF)
        self.reg("RIP", self.u64(rsp))
        self.reg("RSP", rsp + 8)

    # The game's allocator is not under test: new gets heap memory.
    def on_guest_helper(self, uc, address, size, data):
        size = (self.reg("RDI") + 15) & ~15
        if self.heap + size > HEAP + HEAP_SIZE:
            return self.fail("guest heap exhausted")
        self.ret(self.heap)
        self.heap += size

    def install_table(self):
        """The loaded message data and the table object the game's own lookup reads (data at +8, entry size at +0x14)."""
        self.uc.mem_write(TEXTS, message_table())
        self.uc.mem_write(BASE + TABLE_OBJECT + 8, pack("<Q", TEXTS))
        self.uc.mem_write(BASE + TABLE_OBJECT + 0x14, pack("<i", 8))

    def message_of(self, text):
        for i in range(MESSAGES):
            if TEXTS + 0x10 + 8 * MESSAGES + 0x30 * i == text:
                return i
        return None

    def set_state(self, state):
        self.uc.mem_write(BASE + STATE_WORD, pack("<I", state))

    def on_import(self, uc, address, size, data):
        name = self.import_names.get(address)
        self.imports_called.add(name)
        rdi, rsi = self.reg("RDI"), self.reg("RSI")
        value = 0
        if name == "sceUserServiceGetInitialUser":
            uc.mem_write(rdi, pack("<i", 1))
        elif name == "sceNpRegisterStateCallbackA":
            value = 1
        elif name == "sceNpGetState":
            uc.mem_write(rsi, pack("<i", 1))  # signed out
        elif name == "__cxa_guard_acquire":
            value = 1 if uc.mem_read(rdi, 1)[0] == 0 else 0
        elif name == "__cxa_guard_release":
            uc.mem_write(rdi, b"\x01")
        elif name == "sceMsgDialogInitialize":
            value = 0x80B80004 if self.status else 0
            self.status = self.status or STATUS_INITIALIZED
        elif name in ("sceMsgDialogGetStatus", "sceMsgDialogUpdateStatus"):
            value = self.status
        elif name == "sceMsgDialogOpen":
            mode, user = self.u32(rdi + 56), self.u64(rdi + 64)
            if mode != 1 or not user:
                return self.fail(f"sceMsgDialogOpen mode {mode} is not a user message")
            button_type = self.u32(user)
            text = self.u64(user + 8)
            located = self.flow is not None
            in_state = located and self.u32(BASE + self.flow[0]) == self.flow[2]
            is_message = located and text == TEXTS + self.u32(TEXTS + 0x10 + 8 * CONTINUE_MESSAGE + 4)
            self.result = self.forced if self.forced else self.answers[(int(located), button_type, int(in_state), int(is_message))]
            self.opened.append((self.message_of(text), button_type, bool(in_state), unpack("<I", self.result[8:12])[0]))
            self.status = STATUS_FINISHED
        elif name == "sceMsgDialogGetResult":
            if self.status != STATUS_FINISHED:
                value = 0x80B80005
            else:
                uc.mem_write(rdi, self.result)
        elif name == "sceMsgDialogTerminate":
            self.status = STATUS_NONE
        elif name in SIGNIN_IMPORTS:
            value = 0x80B80001
        elif name in OFFLINE_IMPORTS:
            value = 0
        else:
            return self.fail(f"unexpected import {name} called from {self.u64(self.reg('RSP')) - BASE:#x}")
        self.reg("RAX", value)

    def address_of(self, code, at, rex_x, rex_b, rip_end):
        """Memory operand of the ModRM at code[at]; returns (address, operand length)."""
        modrm = code[at]
        mod, rm, length = modrm >> 6, modrm & 7, 1
        if rm == 4:
            sib = code[at + 1]
            length += 1
            index, base = (sib >> 3 & 7) | rex_x << 3, sib & 7 | rex_b << 3
            address = 0 if index == 4 else self.reg(GPR64[index]) << (sib >> 6)
            if mod == 0 and sib & 7 == 5:
                address += unpack("<i", bytes(code[at + 2:at + 6]))[0]
                return address & 0xFFFFFFFFFFFFFFFF, length + 4
            address += self.reg(GPR64[base])
        elif mod == 0 and rm == 5:
            disp = unpack("<i", bytes(code[at + 1:at + 5]))[0]
            return (rip_end(length + 4) + disp) & 0xFFFFFFFFFFFFFFFF, length + 4
        else:
            address = self.reg(GPR64[rm | rex_b << 3])
        if mod == 1:
            address += unpack("<b", bytes(code[at + length:at + length + 1]))[0]
            length += 1
        elif mod == 2:
            address += unpack("<i", bytes(code[at + length:at + length + 4]))[0]
            length += 4
        return address & 0xFFFFFFFFFFFFFFFF, length

    def emulate_avx256(self):
        """Unicorn has no 256-bit AVX. These windows only zero a ymm register (vxorps r,r,r) and store it (vmovups m,r);
        anything else is refused."""
        rip = self.reg("RIP")
        code = self.uc.mem_read(rip, 16)
        if code[0] == 0xC5:
            r, x_, b, mmmmm, vex, at = 1 - (code[1] >> 7), 0, 0, 1, code[1], 2
        elif code[0] == 0xC4:
            r, x_, b, mmmmm, vex, at = 1 - (code[1] >> 7), 1 - (code[1] >> 6 & 1), 1 - (code[1] >> 5 & 1), \
                code[1] & 31, code[2], 3
        else:
            return False
        vvvv, wide, pp = ~vex >> 3 & 15, vex >> 2 & 1, vex & 3
        if mmmmm != 1 or not wide or pp:
            return False
        op, modrm = code[at], code[at + 1]
        reg = (modrm >> 3 & 7) | r << 3
        if op == 0x57 and modrm >> 6 == 3 and vvvv == (modrm & 7 | b << 3) == reg:
            self.reg(f"XMM{reg}", 0)
            self.zero_upper.add(reg)
            self.reg("RIP", rip + at + 2)
            return True
        if op == 0x11 and modrm >> 6 != 3 and reg in self.zero_upper:
            address, length = self.address_of(code, at + 1, x_, b, lambda n: rip + at + 1 + n)
            low = self.reg(f"XMM{reg}").to_bytes(16, "little")
            self.uc.mem_write(address, low + bytes(16))
            self.reg("RIP", rip + at + 1 + length)
            return True
        return False

    def call(self, rva, *args):
        rsp = STACK + STACK_SIZE - 0x1008
        self.uc.mem_write(rsp, pack("<Q", SENTINEL))
        for register, value in zip(("RDI", "RSI"), args):
            self.reg(register, value)
        self.reg("RSP", rsp)
        self.executed = 0
        start, deadline = BASE + rva, time.monotonic() + self.call_seconds
        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                raise RuntimeError(f"{rva:#x}: {self.call_seconds:.0f} s limit reached at {self.reg('RIP') - BASE:#x}")
            try:
                self.uc.emu_start(start, SENTINEL, timeout=int(left * 1_000_000),
                                  count=max(1, CALL_INSTRUCTIONS - self.executed))
            except UcError as error:
                if error.errno != UC_ERR_INSN_INVALID or self.error or not self.emulate_avx256():
                    raise RuntimeError(self.error or f"{rva:#x}: {error} at {self.reg('RIP') - BASE:#x}")
                start = self.reg("RIP")
                continue
            break
        if self.error:
            raise RuntimeError(self.error)
        if self.uc.query(UC_QUERY_TIMEOUT):
            raise RuntimeError(f"{rva:#x}: {self.call_seconds:.0f} s timeout")
        if self.reg("RIP") != SENTINEL:
            raise RuntimeError(f"{rva:#x}: stopped at {self.reg('RIP') - BASE:#x} (instruction limit or early stop)")
        return self.reg("RAX")

    def start(self):
        self.call(NP_INIT)
        self.uc.mem_write(BASE + DIALOG_MANAGER, pack("<Q", self.call(DIALOG_FACTORY)))
        self.install_table()

    def start_check(self):
        self.start()
        self.call(NP_CHECK_START)

    def frame(self):
        running = self.call(NP_CHECK_STEP) & 0xFF
        self.call(DIALOG_UPDATE)
        return running

    def confirmation(self, text_call, *args):
        """One YES/NO question set up by the game's own helper; the button its result reader returns."""
        self.call(text_call, *args)
        handle = self.call(OPEN_DIALOG)
        self.call(DIALOG_UPDATE)
        if self.call(IS_RUNNING, handle) & 0xFF:
            raise RuntimeError("the dialog never finished")
        return self.call(READ_BUTTON, handle) & 0xFFFFFFFF


def run_check(image, relocs, imported, flow, answers, frames, forced=None):
    guest = Guest(image, relocs, imported, flow, answers, forced)
    guest.start_check()
    for frame in range(1, frames + 1):
        if not guest.frame():
            return guest, frame
    return guest, None


def tampered(image):
    """The same executable with one byte of the message 8 handler changed: its check cannot be located."""
    broken = bytearray(image)
    at = bytes(image).find(bytes.fromhex("488d05b8659e00bf08000000be01000000"))
    broken[at + 8] = 7
    return broken


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("eboot", type=Path)
    parser.add_argument("exporter", type=Path)
    args = parser.parse_args()
    if not args.eboot.is_file() or hashlib.sha256(args.eboot.read_bytes()).hexdigest() != FINGERPRINT:
        print("Unicorn MsgDialog check NOT EXECUTED: the USA 1.00 eboot.bin is unavailable", file=sys.stderr)
        return 77
    image, _, relocs, imported, _, _ = map_eboot(read_module(args.eboot))
    flow, _, answers = production_policy(args.exporter, image)
    failures = []
    print(f"production locator on the USA 1.00 image: {flow and tuple(hex(v) for v in flow)}")
    if flow != (STATE_WORD, TABLE_OBJECT, ASK_STATE):
        failures.append(f"the locator found {flow}, expected state {STATE_WORD:#x}, table {TABLE_OBJECT:#x}, ask {ASK_STATE}")

    guest, done = run_check(image, relocs, imported, flow, answers, FRAMES_LOOP, forced=LEGACY_RESULT)
    messages = [message for message, *_ in guest.opened]
    print(f"earlier result layout: {'still checking' if done is None else f'done at frame {done}'} after "
          f"{FRAMES_LOOP} frames, {len(messages)} dialogs {messages[:6]}...")
    if not (done is None and len(messages) >= FRAMES_LOOP // 4 and set(messages) == {6, 8}):
        failures.append("the earlier result layout did not reproduce the endless 6/8 dialog loop")

    guest, done = run_check(image, relocs, imported, flow, answers, FRAMES_FIXED)
    np_state, check_done = guest.u32(BASE + NP_STATE), guest.uc.mem_read(BASE + CHECK_DONE, 1)[0]
    print(f"production policy: {'done at frame ' + str(done) if done else 'still checking'}, dialogs {guest.opened}, "
          f"NP state {np_state}, check done {check_done}, imports {sorted(guest.imports_called)}")
    if done is None:
        failures.append(f"the production policy did not end the network check within {FRAMES_FIXED} frames")
    if guest.opened != [(6, 1, False, BUTTON_NO), (8, 1, True, BUTTON_OK)]:
        failures.append(f"expected message 6 answered NO then message 8 answered YES, got {guest.opened}")
    if np_state != NP_SIGNED_OUT or check_done != 1:
        failures.append("the check did not end in the offline, signed-out state")
    if guest.imports_called & SIGNIN_IMPORTS or not guest.imports_called <= OFFLINE_IMPORTS | {"__stack_chk_fail"}:
        failures.append(f"the offline start-up needed more than the offline imports: {sorted(guest.imports_called)}")
    if any(("Net" in name and "NetworkMessage" not in name) or "ocket" in name for name in guest.imports_called):
        failures.append("the offline start-up called a network import")

    unverified = tampered(image)
    none_flow, why, none_answers = production_policy(args.exporter, unverified)
    guest, done = run_check(unverified, relocs, imported, none_flow, none_answers, FRAMES_LOOP)
    print(f"executable whose check cannot be located ({why}): {'done' if done else 'still checking'}, dialogs "
          f"{len(guest.opened)}, buttons answered {sorted({button for *_, button in guest.opened})}")
    if none_flow is not None or done is not None or not guest.opened or any(b == BUTTON_OK for *_, b in guest.opened):
        failures.append("without a located check the game was authorized to continue")

    guest = Guest(image, relocs, imported, flow, answers)
    guest.start()
    texts = TEXTS + 0xF000
    guest.uc.mem_write(texts, b"There is existing data. Okay to overwrite?\0")
    results = {}
    for state in (ASK_STATE, 0, 5, 6, 10, 0xFFFFFFFF):
        guest.set_state(state)
        results[state] = (guest.confirmation(SET_TEXT_BY_ID, 12, 1), guest.confirmation(SET_TEXT_BY_ID, 6, 1),
                          guest.confirmation(SET_TEXT_BY_POINTER, texts, 1),
                          guest.confirmation(SET_TEXT_BY_ID, CONTINUE_MESSAGE, 1))
    print(f"YES/NO questions by state (overwrite message 12, message 6, a text pointer as the callers at +0x159445 "
          f"and +0x15a077 pass, message 8): {results}")
    for state, buttons in results.items():
        expected = (BUTTON_NO, BUTTON_NO, BUTTON_NO, BUTTON_OK if state == ASK_STATE else BUTTON_NO)
        if buttons != expected:
            failures.append(f"in state {state:#x} the answers were {buttons}, expected {expected}")

    for entry, name in ALTERNATE_ENTRIES.items():
        for state in (0, 5, 6, ASK_STATE, 10):
            probe = Guest(image, relocs, imported, flow, answers)
            probe.start()
            probe.set_state(state)
            try:
                probe.call(entry)
                outcome = [(m, b, i, a) for m, b, i, a in probe.opened]
            except RuntimeError as error:
                outcome = f"not executable standalone ({error})"
            print(f"alternate entry +{entry:#x} ({name} dialog) in state {state}: {outcome}")
            if isinstance(outcome, list) and any(a == BUTTON_OK and not (i and m == CONTINUE_MESSAGE) for m, b, i, a in outcome):
                failures.append(f"alternate entry +{entry:#x} was answered YES outside the continue question")

    expected_cells = 0
    for (located, button_type, in_state, is_message), result in sorted(answers.items()):
        informational = button_type in (0, 2)
        expected = BUTTON_OK if informational or (located and in_state and is_message) else BUTTON_NO
        if len(result) != 12 or unpack("<I", result[4:8])[0] != 0 or button_of(result) != expected:
            failures.append(f"production answer for type {button_type}, state {in_state}, message 8 {is_message} is {result.hex()}")
        expected_cells += 1

    for failure in failures:
        print(f"FAIL: {failure}")
    print(f"Unicorn MsgDialog check: {'FAILED' if failures else 'passed'} (USA 1.00 guest code executed, "
          f"{expected_cells} production answers checked)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
