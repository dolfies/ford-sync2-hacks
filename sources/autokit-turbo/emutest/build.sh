set -e
cd "$(dirname "$0")"
arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra -I../../common uirun.c -o uirun.exe -static-libgcc -Wl,--major-subsystem-version,6
arm-mingw32ce-strip uirun.exe
ls -la *.exe
