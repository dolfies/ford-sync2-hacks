#!/bin/sh
set -e
cd "$(dirname "$0")"

arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra \
    chooser.c -o chooser.exe \
    -lcoredll \
    -static-libgcc -Wl,--major-subsystem-version,6
arm-mingw32ce-strip chooser.exe
echo "built chooser.exe ($(stat -c %s chooser.exe) bytes)"
