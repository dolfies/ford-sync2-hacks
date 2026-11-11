"""Emit the on-car manifest the boot shim reads. See docs/stage2.md."""

from __future__ import annotations

import io
from typing import Iterable

from sync2hacks.units import (
    AppEntry,
    Copy,
    PatchSwf,
    Registry,
    Rename,
    RemoveFile,
    RevertAll,
    RunExe,
    Unit,
    WriteFile,
)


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
        case PatchSwf(file=f, patch=p, original_crc=oc, fallback_crc=fc):
            yield f"patch={_escape(f)}"
            yield f"patch_src={_escape(p)}"
            yield f"patch_pre_crc={oc:#010x}"
            yield f"patch_pre_crc_alt={fc:#010x}"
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
        case RevertAll():
            yield "revert=1"
        case _:
            raise TypeError(f"unknown action type: {type(action).__name__}")


def render(units: list[Unit]) -> str:
    """Render the manifest."""

    out = io.StringIO()
    out.write("# ford-sync2-hacks manifest v1\n\n")

    reboot_needed = False
    for u in units:
        if u.reboot:
            reboot_needed = True
        out.write(f"unit={u.name}\n")
        out.write(f"title={_escape(u.title)}\n")
        out.write(f"default={'yes' if u.default else 'no'}\n")
        out.write(f"hidden={'yes' if u.hidden else 'no'}\n")
        if u.depends:
            out.write(f"depends={','.join(u.depends)}\n")
        if u.description.strip():
            for line in u.description.strip().splitlines():
                out.write(f"desc={_escape(line.strip())}\n")
        for a in u.actions:
            for line in _action_lines(a):
                out.write(line + "\n")
        out.write("\n")

    if reboot_needed:
        out.write("# applied\n")
        out.write("reboot=1\n")

    return out.getvalue()
