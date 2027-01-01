"""Binary patches for AutoKit.exe (WinCE 6 build, 2022-02-15).

1. Video decode thread priority: sub_2E6A8 hard-codes SetThreadPriority(4)
   (BELOW_NORMAL) and never reads the 'videotaskprio' setting it parses into
   slot 1 of the priority table. Call the existing getter sub_21884(1) instead
   (default 3 = NORMAL).
2. Decoder input queue: 100 preallocated slots means up to ~3.3 s of backlog
   at 30 fps before AutoKit flushes and requests a keyframe. Cap it at 40
   (1.3 s): enough slack that a slow keyframe or a half-second display stall
   does not overflow it, little enough that a real backlog resyncs quickly.
3. Audio thread default priority 3 -> 2 (ABOVE_NORMAL, same as the USB thread)
   so audio still preempts video now that video runs at NORMAL.
4. Android Auto: the dongle only enables AA when the host writes
   /etc/android_work_mode=1. This build only does that when a head-unit
   launcher posts MSG_SET_WORKMODE, which nothing on SYNC 2 does. The connect
   loop now writes it before every Open, like Android AutoKit.
5. Start-up: once the USB driver reports the dongle ("box_plugin"), AutoKit
   waited a fixed 1 s before opening the link; now 100 ms.
6. Skip the hwlog.log file append. The callers still emit NKDbgPrintfW
   messages before calling the file writer.

Usage: python patch_autokit.py AutoKit.exe AutoKit_patched.exe
"""
import hashlib
import struct
import sys

import pefile

ORIG_MD5 = "dacf6f43d5900206eaaa0e166605a3f3"
QUEUE_DEPTH = 40
AUDIO_PRIO = 2


def bl(src, dst):
    off = (dst - (src + 8)) >> 2
    return 0xEB000000 | (off & 0xFFFFFF)


# (VA, original word, new word, description)
CODE = [
    # sub_2E6A8: queue depth
    (0x2E6D4, 0xE3A01064, 0xE3A01000 | QUEUE_DEPTH, "mov r1,#100 -> mov r1,#%d (queue depth)" % QUEUE_DEPTH),
    # sub_2E6A8: priority from videotaskprio
    (0x2E6E0, 0xE1A02005, 0xE58560C0, "mov r2,r5 -> str r6,[r5,#0xc0]"),
    (0x2E6E4, 0xE3A01004, 0xE5854030, "mov r1,#4 -> str r4,[r5,#0x30]"),
    (0x2E6E8, 0xE1A00005, 0xE3A00001, "mov r0,r5 -> mov r0,#1"),
    (0x2E6EC, 0xE58560C0, bl(0x2E6EC, 0x21884), "str r6,[r5,#0xc0] -> bl sub_21884 (get prio slot 1)"),
    (0x2E6F0, 0xE5854030, 0xE1A01000, "str r4,[r5,#0x30] -> mov r1,r0"),
    # sub_2E610: object now arrives in caller-preserved r5 instead of r0/r2
    (0x2E618, 0xE1A04002, 0xE1A04005, "mov r4,r2 -> mov r4,r5"),
    (0x2E620, 0xE1A05000, 0xE1A00005, "mov r5,r0 -> mov r0,r5"),
    # sub_25990 connect loop
    (0x25A00, 0xE5983000, 0xE5980000, "ldr r3,[r8] -> ldr r0,[r8]"),
    (0x25A04, 0xE3530000, 0xE3A01001, "cmp r3,#0 -> mov r1,#1 (AndroidAuto)"),
    (0x25A08, 0x11A00003, 0xE3500000, "movne r0,r3 -> cmp r0,#0"),
    (0x25A0C, bl(0x25A0C, 0x23F98) & 0x0FFFFFFF | 0x10000000,
     bl(0x25A0C, 0x241BC) & 0x0FFFFFFF | 0x10000000, "blne send_open -> blne set_android_work_mode+open"),
    # sub_20148 box plug-in worker
    (0x2015C, 0xE3A01FFA, 0xE3A01064, "mov r1,#1000 -> mov r1,#100 (plug-in debounce)"),
    # File-only writer, shared by both diagnostic formatters.
    (0x39118, 0xE1A0C00D, 0xE1A0F00E, "return before appending hwlog.log"),
]
# Sanity anchors that must be unchanged for the above to be valid
ANCHORS = [
    (0x2E6F4, bl(0x2E6F4, 0x2E610)),          # bl sub_2E610
    (0x21884, 0xE59F3004),                    # sub_21884: ldr r3,[pc,#4]
    (0x21888, 0xE7930100),                    #            ldr r0,[r3,r0,lsl#2]
    (0x2188C, 0xE1A0F00E),                    #            mov pc,lr
    (0x21890, 0x00067B80),                    #            priority table
    (0x2E61C, 0xE1A06001),                    # sub_2E610: mov r6,r1 (priority)
    (0x2E624, bl(0x2E624, 0x20470)),          #            bl sub_20470 (uses r0)
    (0x241C4, 0xE92D5000),                    # sub_241BC: push {ip,lr} after push {r0-r3}
    (0x241C8, 0xE59F1024),                    #            ldr r1,="/etc/android_work_mode"
    (0x241E8, bl(0x241E8, 0x23F98) & 0x0FFFFFFF | 0x10000000),  # blne send_open
    (0x20160, bl(0x20160, 0x1F6E8)),          # sub_20148: bl WaitForSingleObject
    (0x20164, 0xE3A03C01),                    #            mov r3,#0x100 (WAIT_TIMEOUT check)
]
# Priority table defaults: [boxcom, video, audio, envdet, main]
DATA = [
    (0x67B88, 3, AUDIO_PRIO, "audio thread default priority 3 -> %d" % AUDIO_PRIO),
]


def main(src, dst):
    raw = open(src, "rb").read()
    md5 = hashlib.md5(raw).hexdigest()
    if md5 != ORIG_MD5:
        sys.exit("unexpected AutoKit.exe (md5 %s, want %s)" % (md5, ORIG_MD5))
    pe = pefile.PE(data=raw)
    base = pe.OPTIONAL_HEADER.ImageBase
    out = bytearray(raw)

    def off(va):
        return pe.get_offset_from_rva(va - base)

    def word(va):
        return struct.unpack_from("<I", out, off(va))[0]

    for va, want in ANCHORS:
        if word(va) != want:
            sys.exit("anchor mismatch at %08X: %08X != %08X" % (va, word(va), want))
    for va, old, new, desc in CODE + DATA:
        if word(va) != old:
            sys.exit("unexpected word at %08X: %08X != %08X" % (va, word(va), old))
        struct.pack_into("<I", out, off(va), new)
        print("%08X  %08X -> %08X  %s" % (va, old, new, desc))

    open(dst, "wb").write(out)
    print("wrote %s (md5 %s)" % (dst, hashlib.md5(out).hexdigest()))


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
