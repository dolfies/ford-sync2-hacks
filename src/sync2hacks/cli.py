from __future__ import annotations

import argparse
import shutil
import sys
import zipfile
from pathlib import Path

from sync2hacks import __version__, stage1, stage2
from sync2hacks.units import REGISTRY, resolve_dependencies
from sync2hacks.units import builtin as _  # populate REGISTRY  # noqa: F401


def _wrap_colour(code: str):
    def wrap(s: str) -> str:
        if sys.stdout.isatty():
            return f"\033[{code}m{s}\033[0m"
        return s
    return wrap


bold = _wrap_colour("1")
green = _wrap_colour("32")
yellow = _wrap_colour("33")
red = _wrap_colour("31")
dim = _wrap_colour("2")


def cmd_list(_args: argparse.Namespace) -> int:
    rows = [(u.name, "yes" if u.default else "no", "yes" if u.hidden else "",
             u.title) for u in REGISTRY.values()]
    widths = [max(len(r[i]) for r in [("Name", "Default", "Hidden", "Title")] + rows)
              for i in range(4)]
    hdr = ("Name", "Default", "Hidden", "Title")
    print(bold("  ".join(h.ljust(w) for h, w in zip(hdr, widths))))
    print("  ".join("-" * w for w in widths))
    for r in rows:
        print("  ".join(r[i].ljust(widths[i]) for i in range(4)))
    return 0


def cmd_build(args: argparse.Namespace) -> int:
    output = Path(args.output)
    if args.clean and output.exists():
        shutil.rmtree(output)
    output.mkdir(parents=True, exist_ok=True)

    include: set[str] = set(args.include or ())
    exclude: set[str] = set(args.exclude or ())
    unknown = (include | exclude) - set(REGISTRY)
    if unknown:
        print(f"{red('error')}: unknown unit: {', '.join(sorted(unknown))}", file=sys.stderr)
        return 2

    selected = {
        u.name
        for u in REGISTRY.values()
        if (u.default or u.name in include) and u.name not in exclude
    }
    units = resolve_dependencies(sorted(selected))
    print(f"{bold('Selected units:')} {', '.join(u.name for u in units)}")

    sep, missing = stage2.lay_out(units, output)
    for m in missing:
        print(f"{yellow('Warning')}: payload source missing: {m}"
              " (action will be skipped at install time)")
    if not args.skip_installer:
        stage1.build(sep / "Installer.jpg")
        print(f"{green('Built')} {sep / 'Installer.jpg'}")
    else:
        print(f"{dim('Skipped')} {sep / 'Installer.jpg'}")

    if args.zip:
        zip_path = output.with_suffix(".zip")
        if zip_path.exists():
            zip_path.unlink()
        with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED) as zf:
            for p in output.rglob("*"):
                if p.is_file():
                    zf.write(p, p.relative_to(output))
        print(f"{green('Zipped')} {zip_path} ({zip_path.stat().st_size:,} bytes)")

    print()
    print(f"{bold('Stick ready:')} {output}")
    print("Copy its contents to the root of a FAT32 USB:")
    print(f"  cp -r {output}/* /path/to/usb/")
    print("Then in the car: Menu -> Settings -> Display -> Wallpaper -> Add")
    print("   usbX -> sync2hacks/Installer.jpg")
    return 0


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(
        prog="sync2hacks",
        description="Mod installer for Ford SYNC 2 / MyFordTouch",
    )
    p.add_argument("--version", action="version", version=f"sync2hacks {__version__}")
    sub = p.add_subparsers(dest="cmd", required=True)

    sub.add_parser("list", help="List all available units.").set_defaults(func=cmd_list)

    pb = sub.add_parser("build", help="Build the USB stick folder.")
    pb.add_argument("--output", "-o", default="./stick",
                    help="Where to put the stick folder (default: ./stick)")
    pb.add_argument("--include", "-i", action="append",
                    help="Force a unit on. May be repeated. The user can "
                         "still untick it on the car.")
    pb.add_argument("--exclude", "-x", action="append",
                    help="Force a unit off.")
    pb.add_argument("--clean", action="store_true",
                    help="Wipe --output first.")
    pb.add_argument("--skip-installer", action="store_true",
                    help="Skip the swfmill step.")
    pb.add_argument("--zip", action="store_true",
                    help="Also emit <output>.zip.")
    pb.set_defaults(func=cmd_build)

    args = p.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
