set -e
export PATH=$HOME/ce/tc/bin:$PATH
cd "$(dirname "$0")"
arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra -I../common -c pixelgate.c -o pixelgate.o
arm-mingw32ce-gcc -march=armv4t -c thunks.S -o thunks.o
arm-mingw32ce-gcc -shared -march=armv4t -static-libgcc -Wl,--major-subsystem-version,6 pixelgate.o thunks.o pixel.def -o pixel.dll
arm-mingw32ce-strip pixel.dll
arm-mingw32ce-objdump -p pixel.dll | grep -E "^\s+\[ *[0-9]+\]|DLL Name"
arm-mingw32ce-objdump -d pixelgate.o thunks.o | grep -A3 "<MixPixel>:"
