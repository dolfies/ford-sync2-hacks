set -e
cd "$(dirname "$0")"
arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra akstart.c -o akstart.exe -static-libgcc -Wl,--major-subsystem-version,6
arm-mingw32ce-strip akstart.exe
ls -la akstart.exe
