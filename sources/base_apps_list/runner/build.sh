set -e
cd "$(dirname "$0")"
arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra runner.c -o AppRunner.exe -static-libgcc -Wl,--major-subsystem-version,6
arm-mingw32ce-strip AppRunner.exe
ls -la AppRunner.exe
