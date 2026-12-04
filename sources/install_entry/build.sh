set -e
cd "$(dirname "$0")"
arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra -ffreestanding -fno-builtin \
    -shared -nostartfiles -nostdlib -Wl,--entry,DllEntry -o S2HInstall.dll s2hinstall.c -lcoredll -lgcc \
    -Wl,--major-subsystem-version,6
arm-mingw32ce-strip S2HInstall.dll
ls -la S2HInstall.dll
