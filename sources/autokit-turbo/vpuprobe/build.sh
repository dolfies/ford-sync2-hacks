set -e
export PATH=$HOME/ce/tc/bin:$PATH
cd "$(dirname "$0")"
arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra vpuprobe.c -o vpuprobe.exe -static-libgcc -Wl,--major-subsystem-version,6
arm-mingw32ce-strip vpuprobe.exe
ls -la vpuprobe.exe
