from __future__ import annotations

import shutil
from pathlib import Path

from sync2hacks.manifest import render
from sync2hacks.units import Copy, PatchSwf, RestoreStock, ServiceDll, Unit, WriteFile

HERE = Path(__file__).resolve().parent.parent.parent
APPS = HERE / "apps"
PAYLOADS = HERE / "payloads"

CE_BINARIES = {
    "boot_shim.dll":         PAYLOADS / "boot_shim" / "boot_shim.dll",
    "chooser.exe":           PAYLOADS / "chooser"   / "chooser.exe",
    "apply.exe":             PAYLOADS / "apply"     / "apply.exe",
    "sync2hacks_svc.exe":    PAYLOADS / "sync2hacks_svc" / "sync2hacks_svc.exe",
}


def _copy_tree(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if src.is_dir():
        shutil.copytree(src, dst, dirs_exist_ok=True)
    else:
        shutil.copy2(src, dst)


def _collect_payload_files(units: list[Unit], payload_dst: Path, supplied: set[str]) -> list[str]:
    missing: list[str] = []
    seen: set[str] = set(supplied)
    for u in units:
        for a in u.actions:
            match a:
                case Copy(src=s) if s.startswith("/"):
                    continue  # already on the car
                case Copy(src=s):
                    unit_name = s.split("/", 1)[0]
                case RestoreStock(stock=""):
                    continue  # stock comes from the car's own backup
                case PatchSwf(patch=p) | RestoreStock(stock=p) | ServiceDll(payload=p):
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


def lay_out(units: list[Unit], output: Path, extra: dict[str, Path] | None = None, forced: frozenset[str] = frozenset()) -> tuple[Path, list[str]]:
    """Build the stick folder at `output`."""
    sep = output / "sync2hacks"
    (sep / "payload").mkdir(parents=True, exist_ok=True)

    extra = extra or {}
    missing = _collect_payload_files(units, sep / "payload",
                                     {rel.split("/", 1)[0] for rel in extra})
    for rel, src in extra.items():
        _copy_tree(src, sep / "payload" / rel)
    (sep / "manifest.txt").write_text(render(units, forced), encoding="utf-8")

    for name, src in CE_BINARIES.items():
        if src.exists():
            shutil.copy2(src, sep / name)
        else:
            missing.append(f"payloads/.../{name}")

    return sep, missing
