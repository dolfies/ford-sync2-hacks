/*
 * ford-sync2-hacks persistent service.
 *
 * At boot (and every 2 s thereafter) it checks for a `reconfig` sentinel on any
 * mounted USB stick. When seen, it runs the chooser + apply flow, renames
 * the sentinel so it does not trigger again until the user rebuilds the
 * stick, and reboots.
 */
#include <windows.h>
#include "../shim_core/shim_core.h"

#define SENTINEL   L"\\USB Disk\\sync2hacks\\reconfig"
#define SENTINEL_D L"\\USB Disk\\sync2hacks\\reconfig.done"

int WINAPI WinMain(HINSTANCE a, HINSTANCE b, LPWSTR c, int d)
{
    (void)a; (void)b; (void)c; (void)d;
    for (;;) {
        if (GetFileAttributesW(SENTINEL) != INVALID_FILE_ATTRIBUTES) {
            Sleep(1000);
            shim_run_once();
            DeleteFileW(SENTINEL_D);
            MoveFileW(SENTINEL, SENTINEL_D);
        }
        Sleep(2000);
    }
}
