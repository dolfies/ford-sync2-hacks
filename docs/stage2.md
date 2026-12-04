# Boot Shim

Small WinCE 6 worker DLL loaded by stage 1 (as `\windows\S2HBoot<n>.dll`, a fresh name per run).

The worker:

1. Finds the stick: the mounted volume (any USB port or card) whose
   `sync2hacks\boot_shim.dll` is itself; any volume with
   `sync2hacks\manifest.txt` otherwise.
2. Spawns `chooser.exe` with that folder on its command line and waits (10-min cap).
   On Install it writes `choices.txt` and waits, with a progress bar.
3. Reads the user's choices from `sync2hacks\choices.txt`.
4. Reverts every unit `\Sync2Hacks\installed.txt` lists that is now unticked,
   then follows the manifest for each ticked unit.
5. Installs persistence, writes `\Sync2Hacks\tiles.xml` with the collected
   `app_entry=` lines and `\Sync2Hacks\installed.txt`, logs on the stick, reboots.
