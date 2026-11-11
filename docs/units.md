# Units

A unit is one modification. Definitions live in `src/sync2hacks/units/builtin.py`; these are translated into the manifest the shim reads on the car.

## Shape

```python
autokit = register(Unit(
    name="autokit",
    title="Car Auto",
    description="Needs a CarlinKit CCPA dongle.",
    default=True,
    depends=("base_apps_list",),
    actions=(
        RemoveFile(path="/SyncExtendedPack/Apps/Media/AutoKit/", recursive=True),
        Copy(src="autokit/", dst="/"),
        Registry(key="init", name="Launch97", type="sz",
                 value=r"\SyncExtendedPack\Apps\Media\AutoKit\akpre.exe"),
        AppEntry(name="Car Auto", plugin="MirrorLinkPlugin",
                 icon="AutoKit.png", index=0),
    ),
))
```

Payload for a `Copy(src="<unit>/", dst="/")` is produced by `build.sh` into
`apps/<unit>/`, mirroring the on-car filesystem.

## Actions

- `Copy(src, dst, backup=True)`: file or directory copy (dirs end with `/`)
- `PatchSwf(file, patch, original_crc, fallback_crc=0)`: CRC-guarded whole-file
  SWF replacement; original is backed up
- `AppEntry(name, plugin, icon, index)`: adds a SYNC apps-list tile
- `Registry(key, name, value, type)`: HKLM value; types `"dword"`, `"sz"`,
  `"multi_sz_bytes"`, `"binary"`
- `RemoveFile(path, recursive=False)`: file / dir / glob / tree
- `WriteFile(path, content)`: short text file
- `RunExe(path, args="", wait=True, phase="post")`: run an executable on the
  car; `phase="pre"` runs it before the unit's other actions, `"post"` after
- `RevertAll()`: used by `revert` unit; restores every backed-up file
