#!/bin/sh
set -e
cd "$(dirname "$0")"
bash boot_shim/build.sh
bash chooser/build.sh
echo "---- CE payloads ready ----"
ls -la boot_shim/boot_shim.dll chooser/chooser.exe
