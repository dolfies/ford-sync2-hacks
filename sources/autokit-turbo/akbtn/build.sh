set -e
export PATH=$HOME/ce/tc/bin:$PATH
cd "$(dirname "$0")"
arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns \
  -shared -nostartfiles -nostdlib -Wl,--entry,DllEntry akbtn.c -o akbtn.dll -lcoredll -lgcc \
  -Wl,--major-subsystem-version,6
arm-mingw32ce-strip akbtn.dll
arm-mingw32ce-objdump -p akbtn.dll | grep -E "DLL Name|^\s+[0-9a-f]+\s+[0-9]+\s+[A-Za-z_]|\[ *[0-9]+\] "
ls -la akbtn.dll
