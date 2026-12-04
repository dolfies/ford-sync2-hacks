#!/bin/sh
set -e
cd "$(dirname "$0")"

arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra -I../../sources/autokit-turbo/common \
    svc.c uart.c klog.c ../shim_core/*.c -o sync2hacks_svc.exe \
    -static-libgcc -Wl,--major-subsystem-version,6
arm-mingw32ce-strip sync2hacks_svc.exe
echo "built sync2hacks_svc.exe ($(stat -c %s sync2hacks_svc.exe) bytes)"
