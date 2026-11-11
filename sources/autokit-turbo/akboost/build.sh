set -e
export PATH=$HOME/ce/tc/bin:$PATH
cd "$(dirname "$0")"
arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra -I../common -shared akboost.c keys.c wavehook.c audioq.c phoneaudio.c keyblock.c rvc.c clock.c prelaunch.c -o akboost.dll -static-libgcc -Wl,--major-subsystem-version,6
arm-mingw32ce-strip akboost.dll
arm-mingw32ce-objdump -p akboost.dll | grep "DLL Name"
