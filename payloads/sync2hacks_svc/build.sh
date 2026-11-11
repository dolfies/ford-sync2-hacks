#!/bin/sh
set -e
: "${CEGCC_BIN:=$HOME/ce/tc/bin}"
export PATH="$CEGCC_BIN:$PATH"
cd "$(dirname "$0")"

arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra \
    svc.c ../shim_core/shim_core.c -o sync2hacks_svc.exe \
    -static-libgcc -Wl,--major-subsystem-version,6
arm-mingw32ce-strip sync2hacks_svc.exe
echo "built sync2hacks_svc.exe ($(stat -c %s sync2hacks_svc.exe) bytes)"
