from __future__ import annotations

import struct
from dataclasses import dataclass, field
from pathlib import Path

CONTAINERS = (b"moov", b"trak", b"mdia", b"minf", b"stbl", b"edts")


@dataclass
class Track:
    handler: str = ""
    codec: str = ""
    width: int = 0
    height: int = 0
    timescale: int = 0
    duration: int = 0
    samples: int = 0
    profile: int = 0
    level: int = 0

    @property
    def seconds(self) -> float:
        return self.duration / self.timescale if self.timescale else 0.0

    @property
    def fps(self) -> float:
        return self.samples / self.seconds if self.seconds else 0.0


@dataclass
class Mp4Info:
    brand: str = ""
    seconds: float = 0.0
    tracks: list[Track] = field(default_factory=list)

    @property
    def video(self) -> list[Track]:
        return [t for t in self.tracks if t.handler == "vide"]

    @property
    def audio(self) -> list[Track]:
        return [t for t in self.tracks if t.handler == "soun"]


def _boxes(data: bytes, start: int, end: int):
    i = start
    while i + 8 <= end:
        size, kind = struct.unpack_from(">I4s", data, i)
        hdr = 8
        if size == 1:
            size = struct.unpack_from(">Q", data, i + 8)[0]
            hdr = 16
        elif size == 0:
            size = end - i
        if size < hdr or i + size > end:
            raise ValueError("truncated or corrupt MP4 box")
        yield kind, i + hdr, i + size
        i += size


def _full(data: bytes, off: int) -> tuple[int, int]:
    return data[off], off + 4  # version, payload offset


def _stsd(data: bytes, t: Track, off: int, end: int) -> None:
    _, p = _full(data, off)
    if struct.unpack_from(">I", data, p)[0] < 1:
        return
    p += 4
    size, kind = struct.unpack_from(">I4s", data, p)
    t.codec = kind.decode("latin1")
    if t.handler != "vide":
        return
    t.width, t.height = struct.unpack_from(">HH", data, p + 32)
    for k, s, e in _boxes(data, p + 86, min(p + size, end)):
        if k == b"avcC" and e - s >= 4:
            t.profile, t.level = data[s + 1], data[s + 3]


def _walk(data: bytes, start: int, end: int, info: Mp4Info, t: Track | None) -> None:
    for kind, s, e in _boxes(data, start, end):
        if kind == b"ftyp":
            info.brand = data[s:s + 4].decode("latin1")
        elif kind == b"mvhd":
            v, p = _full(data, s)
            ts, dur = (struct.unpack_from(">IQ", data, p + 16) if v
                       else struct.unpack_from(">II", data, p + 8))
            info.seconds = dur / ts if ts else 0.0
        elif kind == b"trak":
            nt = Track()
            info.tracks.append(nt)
            _walk(data, s, e, info, nt)
        elif t is None:
            if kind in CONTAINERS:
                _walk(data, s, e, info, None)
        elif kind == b"mdhd":
            v, p = _full(data, s)
            t.timescale, t.duration = (struct.unpack_from(">IQ", data, p + 16) if v
                                       else struct.unpack_from(">II", data, p + 8))
        elif kind == b"hdlr" and not t.handler:
            _, p = _full(data, s)
            t.handler = data[p + 4:p + 8].decode("latin1")
        elif kind == b"stsd":
            _stsd(data, t, s, e)
        elif kind == b"stsz":
            _, p = _full(data, s)
            t.samples = struct.unpack_from(">I", data, p + 4)[0]
        elif kind in CONTAINERS:
            _walk(data, s, e, info, t)


def read(path: str | Path) -> Mp4Info:
    data = Path(path).read_bytes()
    if data[4:8] != b"ftyp":
        raise ValueError("not an MP4/MOV file (no ftyp box)")
    info = Mp4Info()
    _walk(data, 0, len(data), info, None)
    return info
