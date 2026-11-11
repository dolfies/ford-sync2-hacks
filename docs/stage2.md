# Boot Shim

Small WinCE 6 worker DLL loaded by stage 1.

The worker:

1. Reads `/USB Disk/sync2hacks/manifest.txt` and the payload tree.
2. Spawns `chooser.exe` and waits (10-min cap).
3. Reads the user's choices from `/USB Disk/sync2hacks/choices.txt`.
4. For each ticked unit, follows the manifest.
5. Installs persistence, writes `SyncApps.xml` with the collected `app_entry=` lines, logs to `install.log`, reboots.
