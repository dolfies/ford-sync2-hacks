set -e
export PATH=$HOME/ce/tc/bin:$PATH
cd "$(dirname "$0")"
arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra -I../../common -shared boxusb_proxy.c mic.c conn.c -o libBoxUSB.dll \
  -static-libgcc -Wl,--major-subsystem-version,6
arm-mingw32ce-strip libBoxUSB.dll
arm-mingw32ce-objdump -p libBoxUSB.dll | grep -E "^\s+\[ *[0-9]+\] [a-z]|DLL Name"
