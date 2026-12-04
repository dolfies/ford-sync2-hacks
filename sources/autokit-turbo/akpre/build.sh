set -e
cd "$(dirname "$0")"
arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra -I../common akpre.c -o akpre.exe -static-libgcc -Wl,--major-subsystem-version,6
arm-mingw32ce-strip akpre.exe
ls -la akpre.exe
