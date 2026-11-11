set -e
export PATH=$HOME/ce/tc/bin:$PATH
cd "$(dirname "$0")"
arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra -Wno-cast-function-type -I../../common -shared akdiag.c -o akdiag.dll \
  -static-libgcc -Wl,--major-subsystem-version,6
arm-mingw32ce-strip akdiag.dll
arm-mingw32ce-objdump -p akdiag.dll | grep -E "^\s+\[ *[0-9]+\] [a-z]|DLL Name"
