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
        StopAutoKit(),
        RemoveFile(path=AK, recursive=True),
        Copy(src="autokit/", dst="/"),
        Registry(key="init", name="Launch97", type="sz",
                 value=r"\Sync2Hacks\AutoKit\akpre.exe"),
        AppEntry(name="Car Auto", plugin="S2HCarAuto",
                 icon="S2HCarAuto.png", index=0),
    ),
))
```

Payload for a `Copy(src="<unit>/", dst="/")` is produced by `build.sh` into
`apps/<unit>/`, mirroring the on-car filesystem.

## Actions

- `Copy(src, dst, backup=True)`: file or directory copy (dirs end with `/`); an
  absolute `src` is a file already on the car. A file in use is staged as
  `<name>.new`
- `PatchSwf(file, patch, stock, previous=())`: CRC-guarded whole-file SWF
  replacement; only a stock file (CRC in `stock`) is backed up, `previous` are
  older patched versions replaced without one
- `AppEntry(name, plugin, icon, index)`: adds a SYNC apps-list tile
- `Registry(key, name, value, type)`: HKLM value; types `"dword"`, `"sz"`,
  `"multi_sz_bytes"`, `"binary"`
- `RegistryDelete(key, name="")`: deletes a value, or the whole key when `name` is empty
- `RegistryReplace(key, name, old, new)`: sets a REG_SZ only while it equals `old`
- `RegistryUnlessBrand(key, name, value, brand)`: sets a REG_SZ, except on a car
  of brand `brand` (0 Ford, 2 Lincoln), where the value is deleted
- `InitSweep(keep)`: deletes `HKLM\init` `LaunchNN`/`DependNN` not in `keep`,
  unless the Launch is a ROM program
- `Rename(src, dst, skip_if_dst_exists=True)`: renames a file or directory
- `RemoveFile(path, recursive=False)`: file / dir / glob / tree; files in use are
  kept and logged
- `WriteFile(path, content, encoding="utf-8")`: short text file
- `RunExe(path, args="", wait=True, phase="post")`: run an executable on the
  car; `phase="pre"` runs it before the unit's other actions, `"post"` after
- `StopAutoKit()`: ends AutoKit and its helpers so their files can be replaced
- `RestoreStock(file, stock, crcs, modified=())`: puts the stock file back when
  the car has a known modification of it
- `ServiceDll(service, payload, rom, build, code_crc)`: points a services.exe
  service's `Dll` at a patched copy of ROM module `rom`, only on the firmware it
  was made from
- `ServiceDllRestore(service="")`: puts that service (all when empty) back on its
  own DLL
- `ReleaseLocks()`: ends sync2hacks_svc, unloads the akbtn driver
- `FinishUninstall()`: deletes `\Sync2Hacks\`; files in use are
  deleted by sync2hacks_svc at the next boot

## Unit options

- `exclusive=True`: ticking it unticks and locks every other unit, and it is applied alone
- `group="..."`: radio group, shown as one row in the chooser; at most one
  member is applied
- `follow=(...)`: a group member is picked when the leader group picks one of these
- `conflicts=(...)`: ticking this unticks those, and the other way round
- `revert_extra=(...)`: extra revert actions, besides the reverse of its actions,
  when an update unticks the unit

`-i <unit>` at build time ticks that unit in the chooser.

## App entries

App entry plugin DLLs are based off of `sources/base_apps_list/plugin/plugin.c`.
See `sources/base_apps_list/plugin/build.sh` to create your own.
