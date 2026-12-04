# Injector

`Installer.jpg` is an SWF (Ford's wallpaper manager picks files by content
type). `src/sync2hacks/stage1.py` generates it: a ~1 KB SWF 10 whose only tag
of substance is a frame-1 DoAction. Loaded by the wallpaper picker, that script
runs inside Ford's HMI with its AS2 plugins:

```as2
var name = "S2HBoot" + getTimer(), dst = "/windows/" + name + ".dll";
var fb = new _global.Plugins.FileBrowser.FileBrowserPlugin();
// every mass-storage mount SYNC uses: USB Disk, USB Disk2, USB Disk3, Hard Disk, SDMemory, MMCMemory
fb.FBCopyFile("/<mount>/sync2hacks/boot_shim.dll", dst);
// the picked file's own folder, from this._url; tried last so it wins
fb.FBCopyFile("<folder of _url>/boot_shim.dll", dst);
new _global.Plugins.NativeApplet(name);
```

`NativeApplet` is `LoadLibraryW(name)` in Desktop.exe, so the loader's
`DllMain` starts the installer. It's copied off the stick first: a DLL mapped
from the stick would fault Desktop.exe once the stick is pulled.

The name is fresh per run because SYNC suspends rather than reboots: an
earlier run's loader stays mapped in Desktop.exe, and loading the same name
again only bumps its refcount, so `DllMain` (and the installer) wouldn't run.
Each run deletes the stale copies it can; the one still mapped goes at the next
boot (`sync2hacks_svc`), or with the uninstall's next-boot cleanup.

The stick can be in any port: `boot_shim` finds the volume whose
`sync2hacks\boot_shim.dll` matches itself (see [stage 2](stage2.md)).
