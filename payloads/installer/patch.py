from __future__ import annotations

import re
from pathlib import Path


HERE = Path(__file__).resolve().parent
STOCK = HERE / "stock" / "Installer.xml.bak"
OUT = HERE / "installer.swf.xml"

def encode_string(s: str) -> list[int]:
    arr = [ord(ch) * (2 if i % 2 == 0 else 3) for i, ch in enumerate(s)]
    arr.reverse()
    arr.append(len(s))
    return arr


def apim_items(ints: list[int]) -> str:
    return "\n".join(f'                  <StackInteger value="{v}"/>' for v in ints)


def patch(xml: str) -> str:
    # 1) Replace <<APIM>> with a null PushData block (same shape as the stock)
    nulls = [0] * 7 + [8] 
    apim_block = (
        "<PushData>\n                <items>\n"
        + apim_items(nulls) + "\n"
        "                </items>\n              </PushData>"
    )
    xml = xml.replace("<<APIM>>", apim_block)

    # 2) Neutralize the serial equality check
    xml = re.sub(
        r'<EqualTyped/>\s*<LogicalNOT/>\s*<BranchIfTrue byteOffset="\d+"/>',
        '<Pop/>\n              <Pop/>\n              <BranchAlways byteOffset="0"/>',
        xml,
    )

    # 3) Retarget the DLL path
    stock_path = "/USB Disk/SyncExtPack/UpdateInstaller.dll"
    our_path   = "/USB Disk/sync2hacks/boot_shim.dll"
    stock_arr  = encode_string(stock_path)
    our_arr    = encode_string(our_path)
    xml = xml.replace(
        apim_items(stock_arr), apim_items(our_arr),
    )

    return xml


def main() -> None:
    if not STOCK.exists():
        raise SystemExit(
            f"missing stock SWF XML at {STOCK}\n"
            "Copy syncextpack/FlashTools/Installer.xml.bak there and re-run."
        )
    xml = STOCK.read_text(encoding="utf-8")
    out = patch(xml)
    OUT.write_text(out, encoding="utf-8")
    print(f"wrote {OUT}  ({len(out):,} chars)")


if __name__ == "__main__":
    main()
