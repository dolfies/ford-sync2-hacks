"""Stage-1: turns payloads/installer/installer.swf.xml into Installer.jpg."""

from __future__ import annotations

import shutil
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent.parent
INSTALLER_XML = HERE / "payloads" / "installer" / "installer.swf.xml"


def build(out_jpg: Path) -> None:
    swfmill = shutil.which("swfmill") or shutil.which("swfmill.exe") or shutil.which(str(HERE / "tools" / "swfmill")) or shutil.which(str(HERE / "tools" / "swfmill.exe"))
    if not swfmill:
        raise SystemExit(
            "swfmill not found on PATH. Install swfmill, or put it under "
            "tools/, or run with --skip-installer."
        )
    if not INSTALLER_XML.exists():
        raise SystemExit(f"missing installer SWF source: {INSTALLER_XML}")
    out_jpg.parent.mkdir(parents=True, exist_ok=True)
    subprocess.check_call([swfmill, "xml2swf", str(INSTALLER_XML), str(out_jpg)])
