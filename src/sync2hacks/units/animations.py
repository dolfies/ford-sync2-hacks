r"""Startup, shutdown and door-unlock animations, and the door-unlock image.

SMService reads each path from HKLM\SOFTWARE\Ford\HMI\ConfigurableSplashScreen

If empty, based on InboundDiag.VehicleBrand (Ford=0, Lincoln=2)."""

from __future__ import annotations

import shutil
import struct
import subprocess
from dataclasses import dataclass
from pathlib import Path

from sync2hacks import mp4info
from sync2hacks.carpaths import CAR_ROOT, win
from sync2hacks.units import Copy, Registry, RegistryDelete, RegistryUnlessBrand, RemoveFile, Unit

KEY = r"SOFTWARE\Ford\HMI\ConfigurableSplashScreen"
FW = "\\Animations\\"
CUSTOM_DIR = CAR_ROOT + "/animations"
PAYLOAD = "anim_custom"
# Ford animations with the white backdrop taken out
BLACK = "anim_ford_black"


@dataclass(frozen=True)
class Kind:
    name: str
    label: str
    value: str
    # VNI releases Infotainment 10 s into the welcome video regardless
    max_s: float = 0.0
    image: bool = False
    # door open: the image loads 500 ms in, and only while the video still plays
    min_s: float = 0.0

    @property
    def ext(self) -> str:
        return "bmp" if self.image else "mp4"


KINDS = {
    "welcome": Kind("welcome", "Startup animation", "WelcomeAnimationPath", 10.0),
    "farewell": Kind("farewell", "Shutdown animation", "FarewellAnimationPath", 10.0),
    "door": Kind("door", "Door open animation", "DoorOpenAnimationPath", 5.0, min_s=0.6),
    "door_image": Kind("door_image", "Door open image", "DoorOpenFramePath", image=True),
}

FORD, LINCOLN = 0, 2  # InboundDiag.VehicleBrand

# Files already on the car
STOCK = {
    "welcome": (
        ("ford", "Ford", "Ford\DM8\Ford_DM8_Wel_Anim.mp4", FORD),
        ("lincoln", "Lincoln", "Lincoln\DM8\Linc_DM8_Wel_Anim.mp4", LINCOLN),
        ("mercury", "Mercury", "Mercury\DM8\Mercury_DM8_Wel_Anim.mp4", None),
        ("thx", "THX Deep Note", "THX\THX_Deep_Note_3sec.mp4", None),
    ),
    "farewell": (
        ("ford", "Ford", "Ford\DM8\Ford_DM8_Dep_Anim.mp4", FORD),
        ("lincoln", "Lincoln", "Lincoln\DM8\Linc_DM8_Dep_Anim.mp4", LINCOLN),
        ("thx", "THX Deep Note", "THX\THX_Deep_Note_3sec.mp4", None),
    ),
    "door": (
        ("ford", "Ford", "Ford\DM8\Ford_Door_Open_Anim.mp4", FORD),
        ("lincoln", "Lincoln", "Lincoln\DM8\Linc_Door_Open_Anim.mp4", LINCOLN),
    ),
    "door_image": (
        ("ford", "Ford", "Ford\DM8\Ford_DM8_Open_Img.bmp", FORD),
        ("lincoln", "Lincoln", "Lincoln\DM8\Linc_DM8_Open_Img.bmp", LINCOLN),
    ),
}
BRAND = {FORD: "Ford", LINCOLN: "Lincoln"}

SKIP = {  # (label, description)
    "welcome": ("Skip", "No startup animation."),
    "farewell": ("Skip", "No shutdown animation."),
    "door": ("Skip", "No door open animation."),
    "door_image": ("None", "No static image after door open animation."),
}

# In the chooser the door image follows the door video until its own row is touched
FOLLOWS = {"door_image": ("door", {"stock": "stock", "skip": "none", "ford": "ford",
                                   "lincoln": "lincoln", "ford_black": "ford_black",
                                   "custom": "none"})}


def _name(kind: Kind, option: str) -> str:
    return f"anim_{kind.name.replace('_image', 'img')}_{option}"


def _follow(kind: Kind, option: str) -> tuple[str, ...]:
    if kind.name not in FOLLOWS:
        return ()
    leader, mapping = FOLLOWS[kind.name]
    return tuple(_name(KINDS[leader], lo) for lo, fo in mapping.items() if fo == option)


def _custom_car(kind: Kind) -> str:
    return f"{CUSTOM_DIR}/{kind.name}.{kind.ext}"


def _black_car(kind: Kind) -> str:
    return f"{CUSTOM_DIR}/ford_black_{kind.name}.{kind.ext}"


def _set(kind: Kind, path: str | None) -> tuple:
    if path is None:
        return (RegistryDelete(key=KEY, name=kind.value),)
    return (Registry(key=KEY, name=kind.value, value=path, type="sz"),)


def _unit(kind: Kind, option: str, label: str, desc: str, actions: tuple,
          default: bool = False) -> Unit:
    return Unit(
        name=_name(kind, option),
        title=f"{kind.label}: {label}",
        description=desc,
        default=default,
        group=f"anim_{kind.name}",
        reboot=False,
        actions=actions,
        follow=_follow(kind, option),
    )


def units() -> list[Unit]:
    out = []
    for kind in KINDS.values():
        what = "image" if kind.image else "animation"
        drop_black = (RemoveFile(path=_black_car(kind)),)
        drop_custom = (RemoveFile(path=_custom_car(kind)),) + drop_black
        out.append(_unit(kind, "stock", "Stock",
                         f"The car's default {what}; "
                         "replaces an earlier pick.",
                         _set(kind, None) + drop_custom))
        label, desc = SKIP[kind.name]
        out.append(_unit(kind, "skip" if not kind.image else "none", label, desc,
                         _set(kind, "") + drop_custom))
        for option, label, rel, brand in STOCK[kind.name]:
            desc = "Built-in."
            if brand is not None:
                act = (RegistryUnlessBrand(key=KEY, name=kind.value, value=FW + rel, brand=brand),)
            else:
                act = _set(kind, FW + rel)
            if kind.image:
                desc += " Shows after a door opener (except for Skip)."
            out.append(_unit(kind, option, label, desc, act + drop_custom))
        black = _black_car(kind)
        out.append(_unit(kind, "ford_black", "Ford (black)",
                         f"Ford's {what} in black.",
                         (Copy(src=f"{BLACK}/{kind.name}.{kind.ext}", dst=black, backup=False),)
                         + _set(kind, win(black)) + (RemoveFile(path=_custom_car(kind)),)))
    return out


def custom_unit(kind_name: str, source: Path) -> Unit:
    kind = KINDS[kind_name]
    car = _custom_car(kind)
    return _unit(kind, "custom", f"Custom ({source.name})",
                 f"Your {'image' if kind.image else 'video'}.",
                 (Copy(src=f"{PAYLOAD}/{kind.name}.{kind.ext}", dst=car, backup=False),)
                 + _set(kind, win(car)) + (RemoveFile(path=_black_car(kind)),),
                 default=True)


def problems(kind: Kind, path: Path) -> list[str]:
    try:
        info = mp4info.read(path)
    except (OSError, ValueError, IndexError) as e:
        return [f"unreadable: {e}"]
    out = []
    if len(info.video) != 1:
        out.append(f"{len(info.video)} video tracks (need 1)")
    for t in info.video:
        if t.codec not in ("avc1", "mp4v"):
            out.append(f"video codec {t.codec} (need H.264 or MPEG-4 Part 2)")
        elif t.codec == "avc1" and t.profile not in (66, 77):
            out.append(f"H.264 profile {t.profile} (need Baseline or Main)")
        if t.width > 800 or t.height > 480:
            out.append(f"{t.width}x{t.height} (max 800x480)")
        if t.fps > 30.5:
            out.append(f"{t.fps:.1f} fps (max 30)")
    if any(t.codec != "mp4a" for t in info.audio):
        out.append("audio other than AAC")
    if info.seconds > kind.max_s:
        out.append(f"{info.seconds:.1f} s long (max {kind.max_s:g} s)")
    if info.seconds < kind.min_s:
        out.append(f"{info.seconds:.2f} s long (min {kind.min_s:g} s, or the door image never shows)")
    return out


def _prepare_video(kind: Kind, source: Path, dest: Path) -> str:
    bad = problems(kind, source)
    if not bad:
        shutil.copyfile(source, dest)
        return "used as is"
    if any("(min " in p for p in bad):
        raise ValueError(f"{source}: {'; '.join(bad)}")
    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        raise ValueError(f"{source}: {'; '.join(bad)} (install ffmpeg to convert it)")
    vf = ("scale=800:480:force_original_aspect_ratio=decrease,"
          "pad=800:480:(ow-iw)/2:(oh-ih)/2,fps=30,format=yuv420p")
    r = subprocess.run(
        [ffmpeg, "-nostdin", "-y", "-v", "error", "-i", str(source), "-t", f"{kind.max_s:g}",
         "-vf", vf, "-c:v", "libx264", "-profile:v", "main", "-level:v", "3.1",
         "-preset", "slow", "-crf", "20", "-maxrate", "4M", "-bufsize", "8M",
         "-an", "-movflags", "+faststart", str(dest)],
        capture_output=True, text=True)
    if r.returncode != 0:
        raise ValueError(f"{source}: ffmpeg failed: {r.stderr.strip()[-300:]}")
    still = problems(kind, dest)
    if still:
        raise ValueError(f"{source}: converted file still not playable: {'; '.join(still)}")
    trimmed = any(p.endswith(f"(max {kind.max_s:g} s)") for p in bad)
    return "converted (" + "; ".join(bad) + (f"; cut to {kind.max_s:g} s" if trimmed else "") + ")"


W, H = 800, 480
MASKS = (0xF800, 0x07E0, 0x001F)


def bmp565(rgb: bytes) -> bytes:
    rows = []
    for y in range(H):
        row = rgb[y * W * 3:(y + 1) * W * 3]
        px = bytearray(W * 2)
        for x in range(W):
            r, g, b = row[3 * x], row[3 * x + 1], row[3 * x + 2]
            struct.pack_into("<H", px, 2 * x, (r >> 3) << 11 | (g >> 2) << 5 | b >> 3)
        rows.append(bytes(px))
    pixels = b"".join(reversed(rows))
    off = 14 + 40 + 12
    head = struct.pack("<2sIHHI", b"BM", off + len(pixels), 0, 0, off)
    info = struct.pack("<IiiHHIIiiII", 40, W, H, 1, 16, 3, len(pixels), 2834, 2834, 0, 0)
    return head + info + struct.pack("<III", *MASKS) + pixels


def read_bmp565(data: bytes) -> bytes:
    off = struct.unpack_from("<I", data, 10)[0]
    _, w, h, _, bpp, comp = struct.unpack_from("<IiiHHI", data, 14)
    if (w, abs(h), bpp, comp) != (W, H, 16, 3):
        raise ValueError(f"not an 800x480 16-bpp BI_BITFIELDS BMP ({w}x{h}, {bpp} bpp, comp {comp})")
    rows = [data[off + y * W * 2: off + (y + 1) * W * 2] for y in range(H)]
    return b"".join(rows if h < 0 else reversed(rows))


def _prepare_image(source: Path, dest: Path) -> str:
    try:
        from PIL import Image, ImageOps
    except ImportError:
        raise ValueError("door images need Pillow (pip install pillow)") from None
    try:
        im = Image.open(source)
        im.load()
    except OSError as e:
        raise ValueError(f"{source}: not an image Pillow can read ({e})") from None
    size = im.size
    im = ImageOps.pad(ImageOps.exif_transpose(im).convert("RGB"), (W, H), color=(0, 0, 0))
    dest.write_bytes(bmp565(im.tobytes()))
    return f"converted ({size[0]}x{size[1]} -> 800x480 RGB565 BMP)"


def prepare(kind_name: str, source: Path, dest: Path) -> str:
    kind = KINDS[kind_name]
    dest.parent.mkdir(parents=True, exist_ok=True)
    if kind.image:
        return _prepare_image(source, dest)
    return _prepare_video(kind, source, dest)
