"""Disable the file-only hwlog.log writer in the remaining stock AutoKit DLLs.

The diagnostic formatters call NKDbgPrintfW before calling this routine.
AutoKit.exe and Uigeardll2.dll get the same change in their own patch scripts.

Usage: python patch_hwlog.py STOCK_DIR OUTPUT_DIR
"""
import hashlib
import struct
import sys
from pathlib import Path

import pefile


WRITERS = (
    ("PAL2.dll", "f58173f37d8c65d7ea898227b3dd7e87", 0x10014360),
    ("PALinterface2.dll", "641e82a7bb070cb8337a8edc18d045a7", 0x10006E20),
    ("Thread2.dll", "9ff25909fdd2c864af1bd76bdfc6c6d9", 0x1000418C),
    ("libFreetypeFont2.dll", "369153429767fdcab1ba3449dd29c34b", 0x10006D20),
)


def main(src: Path, dst: Path) -> None:
    for name, md5, writer in WRITERS:
        image = bytearray((src / name).read_bytes())
        actual = hashlib.md5(image).hexdigest()
        if actual != md5:
            sys.exit(f"unexpected {name} (md5 {actual}, want {md5})")
        pe = pefile.PE(data=image)
        offset = pe.get_offset_from_rva(writer - pe.OPTIONAL_HEADER.ImageBase)
        original, = struct.unpack_from("<I", image, offset)
        if original != 0xE1A0C00D:  # mov ip, sp
            sys.exit(f"unexpected hwlog writer at {name}:{writer:08X}: {original:08X}")
        struct.pack_into("<I", image, offset, 0xE1A0F00E)  # mov pc, lr
        (dst / name).write_bytes(image)
        print(f"{name}:{writer:08X}: return before appending hwlog.log")


if __name__ == "__main__":
    main(Path(sys.argv[1]), Path(sys.argv[2]))
