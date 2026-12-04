#!/bin/sh
set -e
cd "$(dirname "$0")"
bash boot_shim/build.sh
bash chooser/build.sh
bash apply/build.sh
bash sync2hacks_svc/build.sh
echo "---- CE payloads ready ----"
ls -la boot_shim/boot_shim.dll chooser/chooser.exe apply/apply.exe sync2hacks_svc/sync2hacks_svc.exe
