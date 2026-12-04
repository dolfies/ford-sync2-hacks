import zlib
from pathlib import Path

CAR_ROOT = "/Sync2Hacks"  # payloads/shim_core CAR_ROOT, build.sh CAR
APPS = Path(__file__).resolve().parent.parent.parent / "apps"


def win(path: str) -> str:
    """Car path for use in Registry."""
    return path.replace("/", "\\")


def service_dll_car_path(payload: str, rom: str) -> str:
    """Exists so a new build never has to overwrite the copy services.exe has loaded."""
    src = APPS / payload
    crc = zlib.crc32(src.read_bytes()) if src.is_file() else 0
    return f"{CAR_ROOT}/{Path(rom).stem}_{crc:08x}.dll"
