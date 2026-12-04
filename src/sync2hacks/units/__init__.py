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
    on the car. An absolute `src` is a file already on the car. Directories end with `/`."""

    src: str
    dst: str
    backup: bool = True


@dataclass(frozen=True, slots=True)
class PatchSwf:
    """CRC-checked whole-file replacement of on-car `file` with payload/`patch`.

    `stock` are the CRCs of Ford's stock file (one per known firmware); only a
    file with one of them is ever backed up, so revert/uninstall can only bring
    stock back. `previous` are other accepted sources where no
    stock backup can exist. This build's own output counts as already patched.
    Anything else is left alone and logged."""

    file: str
    patch: str
    stock: tuple[int, ...]
    previous: tuple[int, ...] = ()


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
    """Set a registry value (default under HKLM). Types:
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
class StopAutoKit:
    """Stop AutoKit safely. For internal use."""

    _nothing: int = 0


@dataclass(frozen=True, slots=True)
class RestoreStock:
    """Put Ford's stock file back at `file` (stock = any CRC in `crcs`) when the car has a
    known modification of it. `modified` is any PatchSwf previous/output for the same file,
    or a backup of it in ours. Only stock backups or files in payload/`stock` are written.
    Unknown contents are left alone."""

    file: str
    stock: str
    crcs: tuple[int, ...]
    modified: tuple[int, ...] = ()


@dataclass(frozen=True, slots=True)
class RegistryDelete:
    """Delete value `name` of (default HKLM) `key`, or the whole key (subkeys too) when `name` is empty."""

    key: str
    name: str = ""


@dataclass(frozen=True, slots=True)
class RegistryReplace:
    """Set REG_SZ `name` of (default HKLM) `key` to `new` only while it equals `old`."""

    key: str
    name: str
    old: str
    new: str


@dataclass(frozen=True, slots=True)
class InitSweep:
    """Delete HKLM\\init LaunchNN/DependNN for every NN not in `keep` whose Launch isn't a ROM program."""

    keep: tuple[int, ...]


@dataclass(frozen=True, slots=True)
class ReleaseLocks:
    """Free what holds files to be deleted: end sync2hacks_svc, unload the
    akbtn.dll driver, deregister and remove SyncExtPack's UpdateService."""

    _nothing: int = 0


@dataclass(frozen=True, slots=True)
class FinishUninstall:
    """Delete \\Sync2Hacks\\ and \\SyncExtendedPack\\. Whatever this uninstall
    couldn't delete because it was in use is left to sync2hacks_svc: it
    deletes those at the next boot and is removed itself by the next stick's
    apply.exe."""

    _nothing: int = 0


@dataclass(frozen=True, slots=True)
class RegistryUnlessBrand:
    """Set REG_SZ `name` of (default HKLM) `key` to `value`, except on a car whose
    DataManager InboundDiag.VehicleBrand is `brand` (0=Ford, 2=Lincoln)."""

    key: str
    name: str
    value: str
    brand: int


@dataclass(frozen=True, slots=True)
class ServiceDll:
    """Override service (HKLM\\Services\\<service>\\Dll) with payload/`payload`,
    a patched copy of ROM module `rom`. Only on the firmware it was made from. The service's
    own Dll is kept beside it for `ServiceDllRestore`."""

    service: str
    payload: str
    rom: str
    build: str
    code_crc: int


@dataclass(frozen=True, slots=True)
class ServiceDllRestore:
    """`service` (every one when empty) override reverted if a `ServiceDll` redirected it."""

    service: str = ""


Action = Union[Copy, PatchSwf, AppEntry, WriteFile, Registry, Rename, RunExe, RemoveFile,
               StopAutoKit, RestoreStock, RegistryDelete, RegistryReplace,
               InitSweep, ReleaseLocks, FinishUninstall, RegistryUnlessBrand, ServiceDll,
               ServiceDllRestore]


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
    # Ticking it unticks and locks every other unit
    exclusive: bool = False
    # Radio group
    group: str = ""
    # Members of another group that pick this one
    follow: tuple[str, ...] = ()
    # Ticking this in the chooser unticks these, and ticking one of them unticks this
    conflicts: tuple[str, ...] = ()
    # Undone on top of what the build derives from `actions` when an update
    # unticks this unit: state it leaves outside its actions (e.g. registry config)
    revert_extra: tuple[Action, ...] = ()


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
