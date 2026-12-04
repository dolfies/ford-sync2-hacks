set -e
cd "$(dirname "$0")"
cc() {
    arm-mingw32ce-gcc -O2 -march=armv4t -Wall -Wextra -ffreestanding -fno-builtin \
        -shared -nostartfiles -nostdlib -Wl,--entry,DllEntry "$@" plugin.c -lcoredll -lgcc \
        -Wl,--major-subsystem-version,6
}
cc -o S2HCarAuto.dll '-DPLUGIN_APP=L"/Sync2Hacks/AutoKit/akstart.exe"'
cc -o S2HTotalCmd.dll '-DPLUGIN_APP=L"/Sync2Hacks/TotalCommander/TotalCmd.exe"'
cc -o S2HReboot.dll
arm-mingw32ce-strip S2HCarAuto.dll S2HTotalCmd.dll S2HReboot.dll
ls -la S2HCarAuto.dll S2HTotalCmd.dll S2HReboot.dll
