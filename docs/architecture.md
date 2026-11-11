# Architecture

Ford SYNC 2's APIM runs Windows CE 6 on a Freescale i.MX51. It won't run unsigned
code off a USB stick directly, only Ford-signed firmware updates.

## Stage 1

Ford's wallpaper manager picks files by content type, so a SWF named `.jpg`
loads under its ActionScript runtime with access to Ford's in-process plugins
(`FileBrowserPlugin`, `DataManager`, …). Our SWF asks `FileBrowserPlugin` to
`LoadLibraryW` `/USB Disk/sync2hacks/boot_shim.dll`.
See [stage 1](docs/stage1.md) for details.

## Stage 2

`boot_shim.dll`'s `DllMain` spawns `chooser.exe`, waits, reads the choices the
user ticked, walks `manifest.txt`, applies the chosen units (copy/patch/
registry/app-entry), and reboots.
See [stage 2](docs/stage2.md) for details.

## Units

A unit is one mod; it lives in `src/sync2hacks/units/builtin.py` with a
list of actions. The CLI resolves dependencies and emits a manifest the shim
reads on the car.
See [units](docs/units.md) for details.
