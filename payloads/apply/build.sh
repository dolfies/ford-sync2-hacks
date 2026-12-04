#!/bin/sh
set -e
cd "$(dirname "$0")"

arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra \
    apply.c ../shim_core/*.c -o apply.exe \
    -static-libgcc -Wl,--major-subsystem-version,6
arm-mingw32ce-strip apply.exe
echo "built apply.exe ($(stat -c %s apply.exe) bytes)"
