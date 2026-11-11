#!/bin/sh
set -e
: "${CEGCC_BIN:=$HOME/ce/tc/bin}"
export PATH="$CEGCC_BIN:$PATH"
cd "$(dirname "$0")"

arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra -shared \
    boot_shim.c ../shim_core/shim_core.c -o boot_shim.dll \
    -static-libgcc -Wl,--major-subsystem-version,6
arm-mingw32ce-strip boot_shim.dll
echo "built boot_shim.dll ($(stat -c %s boot_shim.dll) bytes)"
