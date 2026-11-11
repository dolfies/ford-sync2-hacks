"""Unit model: a Unit is one atomic hack. Actions describe what the on-car
boot shim does when the unit is applied. See docs/units.md.

The `UNITS` registry is populated at CLI startup;
add a new unit by writing a small Python file in this package and appending it to `builtin.ALL`."""

from __future__ import annotations

from dataclasses import dataclass
from typing import Literal, Union


@dataclass(frozen=True, slots=True)
class Copy:
    """Copy a file or directory from `payload/<src>` on the stick to `dst`
    on the car. Directories end with `/`. Overwrites existing files."""

    src: str
    dst: str
    backup: bool = True


@dataclass(frozen=True, slots=True)
class PatchSwf:
    """CRC-checked whole-file replacement. `file` is the on-car path to
    replace; `patch` is a path (relative to payload/) to the full replacement
    file. The shim verifies the car file's CRC32 against `original_crc`
    (or `fallback_crc` if given) before overwriting. Skips and logs if neither matches."""

    file: str
    patch: str
    original_crc: int
    fallback_crc: int = 0


@dataclass(frozen=True, slots=True)
class AppEntry:
    """One tile in the SYNC Apps list."""

    name: str
    plugin: str
    icon: str
    index: int = 0


@dataclass(frozen=True, slots=True)
class WriteFile:
    """Write a text file to the car."""

    path: str
    content: str
    encoding: Literal["utf-8", "utf-16-le", "ascii"] = "utf-8"


@dataclass(frozen=True, slots=True)
class Registry:
    """Set a registry value under HKLM. Types:
      - "dword": value is an int.
      - "sz":    value is a string, written as REG_SZ.
      - "multi_sz_bytes": value is a bytes object, written as REG_MULTI_SZ.
      - "binary": value is a bytes object, written as REG_BINARY."""

    key: str
    name: str
    value: int | str | bytes
    type: Literal["dword", "sz", "multi_sz_bytes", "binary"] = "dword"


@dataclass(frozen=True, slots=True)
class Rename:
    """Rename a file or directory on the car. Directories end with `/`."""

    src: str
    dst: str
    skip_if_dst_exists: bool = True


@dataclass(frozen=True, slots=True)
class RunExe:
    """Run an executable on the car."""

    path: str
    args: str = ""
    wait: bool = True
    phase: Literal["pre", "post"] = "post"


@dataclass(frozen=True, slots=True)
class RemoveFile:
    """Delete a file, directory (path ending with `/`), glob (path
    containing `*`), or a whole tree (`recursive=True`). Missing files are
    a no-op."""

    path: str
    recursive: bool = False
    backup: bool = False


@dataclass(frozen=True, slots=True)
class RevertAll:
    """Restore every file ever backed up by this pack to its original
    location, from \\SyncExtendedPack\\sync2hacks\\backup\\."""

    _nothing: int = 0


Action = Union[Copy, PatchSwf, AppEntry, WriteFile, Registry, Rename, RunExe, RemoveFile, RevertAll]


@dataclass(frozen=True, slots=True)
class Unit:
    name: str
    title: str
    description: str
    default: bool = False
    depends: tuple[str, ...] = ()
    hidden: bool = False
    actions: tuple[Action, ...] = ()
    reboot: bool = True


REGISTRY: dict[str, Unit] = {}


def register(unit: Unit) -> Unit:
    if unit.name in REGISTRY:
        raise ValueError(f"duplicate unit name: {unit.name}")
    REGISTRY[unit.name] = unit
    return unit


def resolve_dependencies(selected: list[str]) -> list[Unit]:
    order: list[str] = []
    visiting: set[str] = set()
    visited: set[str] = set()

    def visit(n: str) -> None:
        if n in visited:
            return
        if n in visiting:
            raise ValueError(f"dependency cycle through {n}")
        if n not in REGISTRY:
            raise KeyError(f"unknown unit: {n}")
        visiting.add(n)
        for dep in REGISTRY[n].depends:
            visit(dep)
        visiting.remove(n)
        visited.add(n)
        order.append(n)

    for n in selected:
        visit(n)
    return [REGISTRY[n] for n in order]
