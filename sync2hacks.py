#!/usr/bin/env python3
# Thin launcher so you can run `python sync2hacks.py build` from the repo root

import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE / "src"))

from sync2hacks.cli import main  # noqa: E402

if __name__ == "__main__":
    sys.exit(main())
