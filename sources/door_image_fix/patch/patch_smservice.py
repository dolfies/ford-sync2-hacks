"""Patched copy of SYNC 2 3.10's SMService.dll (StateManager service): the
door-unlock image can no longer stay under the HMI after startup.

Usage: python patch_smservice.py SMService.dll out.dll
"""
import struct
import sys
import zlib

import pefile

ORIG_CRC = 0x66BF2038       # vendor/imgfs/SMService.dll (3.10 IMGFS module)
TEXT_CRC = 0xD4404CA2       # its .text (what the car's ROM copy is checked against)
RELOC = (0x18000, 0xA58)    # IMGFS e32 unit 5
CAVE_RVA = 0x15AF0          # .text slack: vsize 0x14aed, raw 0x14c00, .s01 at 0x16000

# routines in the image (VA)
RESUME = 0x42C60B64         # sub_42c60b64(this+0xc8, reason): EVM 66101
BLANK = 0x42C5DCC8          # sub_42c5dcc8(listener): EVM 66102 {0x2000000, 0} via its queue at +0xf0;
                            # RESUME gets listener+0xc8 (every 0x80000000/0x80000007 caller: add r0, r4, #0xc8)
RVC_ACTIVE = 0x42C5BB84     # DPGetValueBool(Display.RVCActive)
LOAD_CHECK = 0x42C5D8F4     # ldr r3, [r4, #0x198]
DOOR_CHECK = 0x42C5E838     # cmp r3, #0x80000008
FAREWELL_CHECK = 0x42C5F26C  # ldr r3, [r4, #0x194]
SET_POWER_REQ = 0x42C64D74  # j_COREDLL!SetPowerRequirement
DDIPU_NAME = 0x42C54750     # L"{EB91C7C9-...}\windows\ddraw_ipu.dll"
CCPU_DISPLAY_ONLY = 9
WELCOME_START = 0x42C5E3A8  # mov r3, #0 (r5 dead from here; [sp], [sp+4] free)
CREATE_THREAD = 0x42C64CD4  # j_COREDLL!CreateThread
CLOSE_HANDLE = 0x42C64C94   # j_COREDLL!CloseHandle
SLEEP = 0x42C64D24          # j_COREDLL!Sleep
LOAD_LIBRARY = 0x42C64E24   # j_COREDLL!LoadLibraryW
GET_PROC = 0x42C64E14       # j_COREDLL!GetProcAddressA
OPEN_EVENT = 0x42C64DE4     # j_COREDLL!OpenEventW
EVENT_MODIFY = 0x42C64CF4   # j_COREDLL!EventModify
POLL_MS = 50
SETTLE_MS = 300             # HandleMovieComplete clears +0x190, then resumes

SITES = {
    RESUME: 0xE1A0C00D,     # mov ip, sp
    LOAD_CHECK: 0xE5943198,  # ldr r3, [r4, #0x198]
    DOOR_CHECK: 0xE3530122,  # cmp r3, #0x80000008
    FAREWELL_CHECK: 0xE5943194,  # ldr r3, [r4, #0x194]
    WELCOME_START: 0xE3A03000,  # mov r3, #0
}


def b(cond, link, at, to):
    off = (to - (at + 8)) >> 2
    if not -(1 << 23) <= off < (1 << 23):
        raise ValueError(f"branch out of range {at:#x} -> {to:#x}")
    return cond << 28 | 0b101 << 25 | link << 24 | (off & 0xFFFFFF)


AL, EQ, NE = 0xE, 0x0, 0x1


def imm12(value: int) -> int:
    for rot in range(16):
        imm8 = (value << 2 * rot | value >> (32 - 2 * rot)) & 0xFFFFFFFF
        if imm8 < 0x100:
            return rot << 8 | imm8
    raise ValueError(f"{value:#x} is not an ARM immediate")


def mov_imm(rd: int, value: int) -> int:
    return 0xE3A00000 | rd << 12 | imm12(value)


def adr(rd: int, at: int, to: int) -> int:
    off = to - (at + 8)
    return (0xE28F0000 if off >= 0 else 0xE24F0000) | rd << 12 | imm12(abs(off))


def sub_imm(rd: int, rn: int, value: int) -> list[int]:
    out = []
    while value:
        low = (value & -value).bit_length() - 1 & ~1
        chunk = value & (0xFF << low)
        value -= chunk
        out.append(0xE2400000 | rn << 16 | rd << 12 | ((32 - low) // 2 % 16) << 8 | chunk >> low)
        rn = rd
    return out


def caves(base: int) -> tuple[bytes, dict[int, int]]:
    code: list[int] = []

    def at() -> int:
        return base + 4 * len(code)

    # P1: blank before welcome/Infotainment resumes unless the camera is up
    c1 = at()
    code.append(0xE92D401F)                       # push  {r0-r4, lr}
    code.append(0xE241C102)                       # sub   ip, r1, #0x80000000
    code.append(0xE35C0000)                       # cmp   ip, #0
    code.append(0x135C0007)                       # cmpne ip, #7
    skip_a = len(code); code.append(0)            # bne   1f
    code.append(b(AL, 1, at(), RVC_ACTIVE))       # bl    IsRVCActive
    code.append(0xE3500000)                       # cmp   r0, #0
    skip_b = len(code); code.append(0)            # bne   1f
    code.append(0xE59D0000)                       # ldr   r0, [sp]       (this+0xc8)
    code.append(0xE24000C8)                       # sub   r0, r0, #0xc8  (blank wants the listener)
    code.append(b(AL, 1, at(), BLANK))            # bl    blank
    one = at()                                    # 1:
    code.append(0xE8BD401F)                       # pop   {r0-r4, lr}
    code.append(0xE1A0C00D)                       # mov   ip, sp         (displaced)
    code.append(b(AL, 0, at(), RESUME + 4))       # b     RESUME+4
    code[skip_a] = b(NE, 0, base + 4 * skip_a, one)
    code[skip_b] = b(NE, 0, base + 4 * skip_b, one)

    # P2: r3 = [r4+0x198] only while the door movie is current and armed
    c2 = at()
    code += [
        0xE5943190,                               # ldr   r3, [r4, #0x190]
        0xE3530122,                               # cmp   r3, #0x80000008
        0x13A03000,                               # movne r3, #0
        0x112FFF1E,                               # bxne  lr
        0xE5D43189,                               # ldrb  r3, [r4, #0x189]
        0xE3530000,                               # cmp   r3, #0
        0x15943198,                               # ldrne r3, [r4, #0x198]
        0xE12FFF1E,                               # bx    lr   (r3 = 0 when disarmed)
    ]

    # P3: Z set for a duplicate door event or a running welcome
    c3 = at()
    code.append(0xE3530122)                       # cmp   r3, #0x80000008
    code.append(0x13530102)                       # cmpne r3, #0x80000000
    code.append(0xE12FFF1E)                       # bx    lr

    # P4: r3 = display requirement; from DisplayOnly, (re)taken and r8 = 0
    c4 = at()
    code += [
        0xE3580000 | CCPU_DISPLAY_ONLY,           # cmp   r8, #9
        0x15943194,                               # ldrne r3, [r4, #0x194]
        0x112FFF1E,                               # bxne  lr
        0xE3A08000,                               # mov   r8, #0
        0xE5943194,                               # ldr   r3, [r4, #0x194]
        0xE3530000,                               # cmp   r3, #0
        0x112FFF1E,                               # bxne  lr
        0xE92D4008,                               # push  {r3, lr}       ([sp] = StateFlags 0)
    ]
    code += sub_imm(0, 15, at() + 8 - DDIPU_NAME)  # adr   r0, DDIPU_NAME
    code += [
        0xE3A01000,                               # mov   r1, #0         (D0; r3 = NULL)
        0xE3A02001,                               # mov   r2, #1         (POWER_NAME)
    ]
    code.append(b(AL, 1, at(), SET_POWER_REQ))    # bl    SetPowerRequirement
    code += [
        0xE5840194,                               # str   r0, [r4, #0x194]
        0xE1A03000,                               # mov   r3, r0
        0xE8BD4002,                               # pop   {r1, lr}       (r1 dead, as after the call)
        0xE12FFF1E,                               # bx    lr
    ]

    # P5: CreateThread(0, 0, unbezel, this, 0, NULL) as Ford's callers pass it
    refs: list[tuple[int, int, str]] = []         # (word, rd, label): adr rd, label
    labels: dict[str, int] = {}

    def ref(rd: int, label: str) -> None:
        refs.append((len(code), rd, label))
        code.append(0)

    def call(to: int, cond: int = AL) -> None:
        code.append(b(cond, 1, at(), to))

    c5 = at()
    code += [
        0xE1A0500E,                               # mov   r5, lr
        0xE3A00000,                               # mov   r0, #0
        0xE58D0000,                               # str   r0, [sp]
        0xE58D0004,                               # str   r0, [sp, #4]
        0xE3A01000,                               # mov   r1, #0
    ]
    ref(2, "unbezel")                             # adr   r2, unbezel
    code.append(0xE1A03004)                       # mov   r3, r4
    call(CREATE_THREAD)
    call(CLOSE_HANDLE)
    code += [
        0xE3A03000,                               # mov   r3, #0         (displaced)
        0xE12FFF15,                               # bx    r5
    ]

    # unbezel(this): r5-r7 FindWindowW/IsWindowVisible/ShowWindow, r8 = hid it
    labels["unbezel"] = at()
    code += [
        0xE92D47F0,                               # push  {r4-sl, lr}
        0xE1A04000,                               # mov   r4, r0
    ]
    ref(0, "coredll")
    call(LOAD_LIBRARY)
    code.append(0xE1A09000)                       # mov   r9, r0
    for reg, name in ((5, "FindWindowW"), (6, "IsWindowVisible"), (7, "ShowWindow")):
        code.append(0xE1A00009)                   # mov   r0, r9
        ref(1, name)
        call(GET_PROC)
        code.append(0xE1A00000 | reg << 12)       # mov   rN, r0
    code.append(0xE3A08000)                       # mov   r8, #0
    loop = at()
    code.append(mov_imm(0, POLL_MS))
    call(SLEEP)
    code += [
        0xE5943190,                               # ldr   r3, [r4, #0x190]
        0xE3530102,                               # cmp   r3, #0x80000000
    ]
    to_done = len(code); code.append(0)           # bne   done
    call(RVC_ACTIVE)
    code.append(0xE3500000)                       # cmp   r0, #0
    code.append(b(NE, 0, at(), loop))
    ref(0, "AcBgEGLSurface")
    code += [
        0xE3A01000,                               # mov   r1, #0
        0xE1A0E00F,                               # mov   lr, pc
        0xE12FFF15,                               # bx    r5             (FindWindowW)
        0xE1B0A000,                               # movs  sl, r0
    ]
    code.append(b(EQ, 0, at(), loop))
    code += [
        0xE1A0E00F,                               # mov   lr, pc
        0xE12FFF16,                               # bx    r6             (IsWindowVisible)
        0xE3500000,                               # cmp   r0, #0
    ]
    code.append(b(EQ, 0, at(), loop))
    code += [
        0xE1A0000A,                               # mov   r0, sl
        0xE3A01000,                               # mov   r1, #0         (SW_HIDE)
        0xE1A0E00F,                               # mov   lr, pc
        0xE12FFF17,                               # bx    r7             (ShowWindow)
        0xE3A08001,                               # mov   r8, #1
        0xE1A00004,                               # mov   r0, r4
    ]
    call(BLANK)
    code.append(b(AL, 0, at(), loop))
    code[to_done] = b(NE, 0, base + 4 * to_done, at())
    # done: HMI back without the camera -> SHOW_UI
    code.append(0xE3580000)                       # cmp   r8, #0
    outs = [len(code)]; code.append(0)            # beq   out
    code.append(mov_imm(0, SETTLE_MS))
    call(SLEEP)
    code += [
        0xE5943190,                               # ldr   r3, [r4, #0x190]
        0xE3530000,                               # cmp   r3, #0
    ]
    outs.append(len(code)); code.append(0)        # bne   out
    call(RVC_ACTIVE)
    code.append(0xE3500000)                       # cmp   r0, #0
    outs.append(len(code)); code.append(0)        # bne   out
    code += [
        mov_imm(0, 0x1F0000),                     # mov   r0, #0x1f0000
        0xE3800003,                               # orr   r0, r0, #3     (EVENT_ALL_ACCESS)
        0xE3A01000,                               # mov   r1, #0
    ]
    ref(2, "SYNC_DESKTOP_SHOW_UI")
    call(OPEN_EVENT)
    code.append(0xE1B05000)                       # movs  r5, r0
    outs.append(len(code)); code.append(0)        # beq   out
    code.append(0xE3A01003)                       # mov   r1, #3         (EVENT_SET)
    call(EVENT_MODIFY)
    code.append(0xE1A00005)                       # mov   r0, r5
    call(CLOSE_HANDLE)
    out = at()
    code.append(0xE8BD87F0)                       # pop   {r4-sl, pc}
    for i, cond in zip(outs, (EQ, NE, NE, EQ)):
        code[i] = b(cond, 0, base + 4 * i, out)

    for label, text, enc in (
        ("coredll", "coredll.dll", "utf-16-le"),
        ("FindWindowW", "FindWindowW", "ascii"),
        ("IsWindowVisible", "IsWindowVisible", "ascii"),
        ("ShowWindow", "ShowWindow", "ascii"),
        ("AcBgEGLSurface", "AcBgEGLSurface", "utf-16-le"),
        ("SYNC_DESKTOP_SHOW_UI", "SYNC_DESKTOP_SHOW_UI", "utf-16-le"),
    ):
        labels[label] = at()
        raw = (text + "\0").encode(enc)
        raw += bytes(-len(raw) % 4)
        code += struct.unpack(f"<{len(raw) // 4}I", raw)
    for i, rd, label in refs:
        code[i] = adr(rd, base + 4 * i, labels[label])

    sites = {
        RESUME: b(AL, 0, RESUME, c1),
        LOAD_CHECK: b(AL, 1, LOAD_CHECK, c2),
        DOOR_CHECK: b(AL, 1, DOOR_CHECK, c3),
        FAREWELL_CHECK: b(AL, 1, FAREWELL_CHECK, c4),
        WELCOME_START: b(AL, 1, WELCOME_START, c5),
    }
    return b"".join(struct.pack("<I", w) for w in code), sites


def patch(data: bytes) -> bytes:
    if zlib.crc32(data) != ORIG_CRC:
        sys.exit(f"unexpected SMService.dll (crc {zlib.crc32(data):#010x}, want {ORIG_CRC:#010x})")
    pe = pefile.PE(data=data)
    base = pe.OPTIONAL_HEADER.ImageBase
    text = pe.sections[0]
    if zlib.crc32(text.get_data()[:text.Misc_VirtualSize]) != TEXT_CRC:
        sys.exit("unexpected .text")
    code, sites = caves(base + CAVE_RVA)
    end = CAVE_RVA + len(code)

    align = pe.OPTIONAL_HEADER.FileAlignment
    raw = -(-(end - text.VirtualAddress) // align) * align
    grow = raw - text.SizeOfRawData
    split = text.PointerToRawData + text.SizeOfRawData
    out = bytearray(data[:split] + bytes(grow) + data[split:])
    off = text.PointerToRawData + CAVE_RVA - text.VirtualAddress
    if any(out[off:off + len(code)]):
        sys.exit("cave area not empty")
    out[off:off + len(code)] = code
    struct.pack_into("<I", out, text.get_file_offset() + 16, raw)
    for s in pe.sections[1:]:
        struct.pack_into("<I", out, s.get_file_offset() + 20, s.PointerToRawData + grow)
    for va, old in SITES.items():
        o = pe.get_offset_from_rva(va - base)
        if struct.unpack_from("<I", out, o)[0] != old:
            sys.exit(f"unexpected word at {va:#x}")
        struct.pack_into("<I", out, o, sites[va])

    struct.pack_into("<I", out, text.get_file_offset() + 8, end - text.VirtualAddress)
    dd = pe.OPTIONAL_HEADER.DATA_DIRECTORY[5]
    struct.pack_into("<II", out, dd.get_file_offset(), *RELOC)
    chars = pe.FILE_HEADER.get_file_offset() + 18
    struct.pack_into("<H", out, chars, pe.FILE_HEADER.Characteristics & ~0x0001)

    s03 = next(s for s in pe.sections if s.VirtualAddress == RELOC[0])
    struct.pack_into("<I", out, s03.get_file_offset() + 36, 0x42000040)
    return bytes(out)


if __name__ == "__main__":
    src, dst = sys.argv[1:3]
    data = patch(open(src, "rb").read())
    open(dst, "wb").write(data)
    print(f"wrote {dst} (crc {zlib.crc32(data):#010x})")
