"""Binary patch for AutoKit's UI library Uigeardll2.dll (md5 89168da0...).

IsHaveNeon() (sub_10050744) doesn't detect NEON; it only returns 1 when the
platform name is "AT12X0A" or "S5PV210". Everywhere else (SYNC 2 included)
the UI blends every layer with a table-lookup C fallback. Make it always
return 1 so the UI loads pixel.dll.

Skip the stock hwlog.log file append while keeping NKDbgPrintfW output.

Usage: python patch_uigear.py Uigeardll2.dll Uigeardll2_patched.dll
"""
import hashlib
import struct
import sys

import pefile

ORIG_MD5 = "89168da0b4453e6fcba34bb375837f2f"

# (VA, original word, new word, description)
CODE = [
    (0x10050744, 0xE92D4010, 0xE3A00001, "push {r4,lr} -> mov r0,#1"),
    (0x10050748, 0xE24DDF92, 0xE1A0F00E, "sub sp,sp,#0x248 -> mov pc,lr"),
    (0x1005ACF8, 0xE1A0C00D, 0xE1A0F00E, "return before appending hwlog.log"),
]


def main(src, dst):
    raw = open(src, "rb").read()
    md5 = hashlib.md5(raw).hexdigest()
    if md5 != ORIG_MD5:
        sys.exit("unexpected Uigeardll2.dll (md5 %s, want %s)" % (md5, ORIG_MD5))
    pe = pefile.PE(data=raw)
    base = pe.OPTIONAL_HEADER.ImageBase
    out = bytearray(raw)
    for va, old, new, desc in CODE:
        off = pe.get_offset_from_rva(va - base)
        cur = struct.unpack_from("<I", out, off)[0]
        if cur != old:
            sys.exit("unexpected word at %08X: %08X != %08X" % (va, cur, old))
        struct.pack_into("<I", out, off, new)
        print("%08X  %08X -> %08X  %s" % (va, old, new, desc))
    open(dst, "wb").write(out)
    print("wrote %s (md5 %s)" % (dst, hashlib.md5(out).hexdigest()))


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
