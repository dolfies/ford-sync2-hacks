"""Emit the on-car manifest the boot shim reads. See docs/stage2.md."""

from __future__ import annotations

import io
import struct
import zlib
from typing import Iterable

import pefile

from sync2hacks.units import (
    REGISTRY,
    AppEntry,
    Copy,
    FinishUninstall,
    InitSweep,
    PatchSwf,
    Registry,
    RegistryDelete,
    RegistryReplace,
    RegistryUnlessBrand,
    ReleaseLocks,
    Rename,
    RemoveFile,
    RestoreStock,
    RunExe,
    ServiceDll,
    ServiceDllRestore,
    StopAutoKit,
    Unit,
    WriteFile,
)
from sync2hacks.carpaths import APPS, service_dll_car_path


def _modified_crcs(r: RestoreStock) -> list[int]:
    crcs = list(r.modified)
    for u in REGISTRY.values():
        for a in u.actions:
            if not isinstance(a, PatchSwf) or a.file.lower() != r.file.lower():
                continue
            if set(a.stock) != set(r.crcs):
                raise ValueError(f"{a.file}: PatchSwf and RestoreStock disagree on stock CRCs")
            crcs += a.previous
            out = APPS / a.patch
            if out.is_file():
                crcs.append(zlib.crc32(out.read_bytes()))
    return sorted({c for c in crcs if c not in r.crcs})


def _escape(s: str) -> str:
    if "\n" in s:
        raise ValueError(f"newline in manifest value: {s!r}")
    return s


def _action_lines(action: object) -> Iterable[str]:
    match action:
        case Copy(src=s, dst=d, backup=b):
            yield f"copy={_escape(s)} -> {_escape(d)}"
            if not b:
                yield "no_backup=1"
        case RemoveFile(path=p, recursive=r, backup=b):
            if r:
                yield f"remove_tree={_escape(p)}"
            else:
                yield f"remove={_escape(p)}"
            if not b:
                yield "no_backup=1"
        case WriteFile(path=p, content=c, encoding=e):
            import base64
            data = c.encode(e)
            b64 = base64.b64encode(data).decode("ascii")
            yield f"write={_escape(p)}"
            yield f"write_enc={e}"
            yield f"write_b64={b64}"
        case PatchSwf(file=f, patch=p, stock=st, previous=pv):
            yield f"patch={_escape(f)}"
            yield f"patch_src={_escape(p)}"
            for c in st:
                yield f"patch_stock_crc={c:#010x}"
            for c in pv:
                yield f"patch_prev_crc={c:#010x}"
            yield "patch_end=1"
        case AppEntry(name=n, plugin=pl, icon=i, index=idx):
            yield f"app_entry={_escape(n)}|{_escape(pl)}|{_escape(i)}|{idx}"
        case Registry(key=k, name=n, value=v, type=t):
            yield f"reg_key={_escape(k)}"
            yield f"reg_name={_escape(n)}"
            yield f"reg_type={t}"
            if t in ("binary", "multi_sz_bytes") and isinstance(v, bytes):
                yield f"reg_val={v.hex()}"
            elif t == "sz" and isinstance(v, str):
                yield f"reg_val={_escape(v)}"
            else:
                yield f"reg_val={v}"
        case Rename(src=s, dst=d, skip_if_dst_exists=k):
            yield f"rename={_escape(s)} -> {_escape(d)}"
            yield f"rename_skip_if_dst={int(k)}"
        case RunExe(path=p, args=a, wait=w, phase=ph):
            yield f"run={_escape(p)}"
            yield f"run_args={_escape(a)}"
            yield f"run_wait={1 if w else 0}"
            yield f"run_phase={ph}"
        case StopAutoKit():
            yield "stop_autokit=1"
        case RestoreStock(file=f, stock=s, crcs=cs):
            yield f"restore={_escape(f)}"
            if s:
                yield f"restore_src={_escape(s)}"
            for m in _modified_crcs(action):
                yield f"restore_mod={m:#010x}"
            for c in cs:
                yield f"restore_stock_crc={c:#010x}"
            yield "restore_end=1"
        case RegistryDelete(key=k, name=n):
            yield f"reg_del={_escape(k)}|{_escape(n)}"
        case RegistryReplace(key=k, name=n, old=o, new=nw):
            yield f"reg_repl={_escape(k)}|{_escape(n)}|{_escape(o)}|{_escape(nw)}"
        case InitSweep(keep=k):
            yield f"init_keep={','.join(str(n) for n in k)}"
        case ReleaseLocks():
            yield "release_locks=1"
        case FinishUninstall():
            yield "uninstall_finish=1"
        case RegistryUnlessBrand(key=k, name=n, value=v, brand=b):
            yield f"reg_brand={_escape(k)}|{_escape(n)}|{b}|{_escape(v)}"
        case ServiceDll(service=s, payload=p, rom=r, build=b, code_crc=c):
            yield (f"svc_dll={_escape(s)}|{_escape(p)}|{service_dll_car_path(p, r)}|"
                   f"{_escape(r)}|{_escape(b)}|{c:#010x}")
        case ServiceDllRestore(service=sv):
            yield f"svc_restore={_escape(sv) if sv else 1}"
        case _:
            raise TypeError(f"unknown action type: {type(action).__name__}")


def _build_stable(data: bytes) -> bytes:
    if data[:2] != b"MZ":
        return data
    pe = pefile.PE(data=data, fast_load=True)
    pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXPORT"]])
    out = bytearray(data)
    struct.pack_into("<I", out, pe.OPTIONAL_HEADER.get_file_offset() + 64, 0)
    if hasattr(pe, "DIRECTORY_ENTRY_EXPORT"):
        struct.pack_into("<I", out, pe.DIRECTORY_ENTRY_EXPORT.struct.get_file_offset() + 4, 0)
    return bytes(out)


def _payload_bytes(a: object) -> Iterable[bytes]:
    match a:
        case Copy(src=src) if not src.startswith("/"):
            root = APPS / src
            files = sorted(root.rglob("*")) if root.is_dir() else [root]
        case PatchSwf(patch=p) | ServiceDll(payload=p) | RestoreStock(stock=p) if p:
            files = [APPS / p]
        case _:
            files = []
    for f in files:
        if f.is_file():
            yield f.relative_to(APPS).as_posix().encode() + _build_stable(f.read_bytes())


def unit_version(u: Unit) -> int:
    """CRC of what installing `u` does."""
    crc = 0
    for a in u.actions:
        for line in _action_lines(a):
            crc = zlib.crc32(line.encode() + b"\n", crc)
        for b in _payload_bytes(a):
            crc = zlib.crc32(b, crc)
    return crc


def render(units: list[Unit], forced: frozenset[str] = frozenset()) -> str:
    """Render the manifest. `forced` units start ticked regardless."""
    from sync2hacks.units.builtin import revert_of

    out = io.StringIO()
    out.write("# ford-sync2-hacks manifest v1\n\n")

    reboot_needed = False
    for u in units:
        if u.reboot:
            reboot_needed = True
        out.write(f"unit={u.name}\n")
        out.write(f"title={_escape(u.title)}\n")
        out.write(f"default={'yes' if u.default or u.name in forced else 'no'}\n")
        if u.name in forced:
            out.write("forced=yes\n")
        out.write(f"hidden={'yes' if u.hidden else 'no'}\n")
        out.write(f"version={unit_version(u):08x}\n")
        if u.exclusive:
            out.write("exclusive=yes\n")
        if u.group:
            out.write(f"group={_escape(u.group)}\n")
        if u.follow:
            out.write(f"follow={','.join(u.follow)}\n")
        if u.depends:
            out.write(f"depends={','.join(u.depends)}\n")
        if u.conflicts:
            out.write(f"conflicts={','.join(u.conflicts)}\n")
        if u.description.strip():
            for line in u.description.strip().splitlines():
                out.write(f"desc={_escape(line.strip())}\n")
        for a in u.actions:
            for line in _action_lines(a):
                out.write(line + "\n")
        rev = revert_of(u)
        if rev:
            out.write("revert=1\n")
            for a in rev:
                for line in _action_lines(a):
                    out.write(line + "\n")
        out.write("\n")

    if reboot_needed:
        out.write("# applied\n")
        out.write("reboot=1\n")

    return out.getvalue()
