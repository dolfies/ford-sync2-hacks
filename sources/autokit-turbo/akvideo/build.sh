set -e
export PATH=$HOME/ce/tc/bin:$PATH
cd "$(dirname "$0")"
CFLAGS="-O2 -march=armv4t -Wall -Wextra -I../common -shared -static-libgcc -Wl,--major-subsystem-version,6"
arm-mingw32ce-gcc $CFLAGS avcodec.c -o avcodec-56.dll
arm-mingw32ce-gcc $CFLAGS avutil.c -o avutil-54.dll
arm-mingw32ce-gcc $CFLAGS avformat.c -o avformat-56.dll
for f in avcodec-56.dll avutil-54.dll avformat-56.dll; do
  arm-mingw32ce-strip $f
  echo "== $f $(stat -c %s $f) bytes"
  arm-mingw32ce-objdump -p $f | grep -E "DLL Name|^\s+\[ *[0-9]+\] [a-z]"
done
