set -e
export PATH=$HOME/ce/tc/bin:$PATH
cd "$(dirname "$0")"
arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra -I../../common akdebug.c -o akdebug.exe -static-libgcc -Wl,--major-subsystem-version,6
arm-mingw32ce-strip akdebug.exe
arm-mingw32ce-objdump -p akdebug.exe | grep "DLL Name"
