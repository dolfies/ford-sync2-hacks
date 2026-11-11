"""Stage-2: lay out the stick folder."""

from __future__ import annotations

import shutil
from pathlib import Path

from sync2hacks.manifest import render
from sync2hacks.units import Copy, PatchSwf, Unit, WriteFile

HERE = Path(__file__).resolve().parent.parent.parent
APPS = HERE / "apps"
PAYLOADS = HERE / "payloads"

CE_BINARIES = {
    "boot_shim.dll":         PAYLOADS / "boot_shim" / "boot_shim.dll",
    "chooser.exe":           PAYLOADS / "chooser"   / "chooser.exe",
    "sync2hacks_svc.exe":    PAYLOADS / "sync2hacks_svc" / "sync2hacks_svc.exe",
}


def _copy_tree(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if src.is_dir():
        shutil.copytree(src, dst, dirs_exist_ok=True)
    else:
        shutil.copy2(src, dst)


def _collect_payload_files(units: list[Unit], payload_dst: Path) -> list[str]:
    """Copy apps/<unit>/ to payload/<unit>/ for every unit that references
    its own tree in any action. Returns any missing-source warnings."""

    missing: list[str] = []
    seen: set[str] = set()
    for u in units:
        for a in u.actions:
            match a:
                case Copy(src=s):
                    unit_name = s.split("/", 1)[0]
                case PatchSwf(patch=p):
                    unit_name = p.split("/", 1)[0]
                case WriteFile():
                    continue  # content is inline
                case _:
                    continue
            if unit_name in seen:
                continue
            seen.add(unit_name)
            src = APPS / unit_name
            dst = payload_dst / unit_name
            if not src.exists():
                missing.append(f"apps/{unit_name}/")
                continue
            _copy_tree(src, dst)
    return missing


def lay_out(units: list[Unit], output: Path) -> tuple[Path, list[str]]:
    """Build the stick folder at `output`. Returns (stick/sync2hacks path,
    list of missing-payload warnings)."""

    sep = output / "sync2hacks"
    (sep / "payload").mkdir(parents=True, exist_ok=True)

    missing = _collect_payload_files(units, sep / "payload")
    (sep / "manifest.txt").write_text(render(units), encoding="utf-8")

    # reconfig sentinel
    (sep / "reconfig").write_text(
        "sync2hacks_svc watches this file. Delete to stop auto-reconfigure.\n",
        encoding="utf-8",
    )

    # CE binaries
    for name, src in CE_BINARIES.items():
        if src.exists():
            shutil.copy2(src, sep / name)
        else:
            missing.append(f"payloads/.../{name}")

    return sep, missing
