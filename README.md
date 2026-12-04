# sync2hacks

A collection of tools and build scripts for modifying a Ford SYNC 2 head unit running Windows CE 6. The project creates a USB payload that exploits a vulnerability in background image handling
to launch a custom installer.

Alongside various tweaks and mods, the project also includes a custom build of AutoKit, enabling near-native integration of Android Auto and Apple CarPlay with a compatible dongle.

> [!WARNING]
> This project is provided as-is, with no warranty. It may brick your head unit or otherwise damage your vehicle. Use at your own risk.

## Compatibility

This project is only compatible with Ford SYNC 2 / MyFordTouch (2010-2016) head units. It has only been tested on firmware version 3.10.
3.08 may work, please report back, though I don't see a reason to not update to the latest firmware version regardless.

## What it does

The project builds and installs a payload that hooks into the stock SYNC wallpaper-loading flow, then launches a chooser on the vehicle display. From there, the user can select units to install or revert.

Included functionality includes:

- AutoKit app and integration
- Disabling 911 Assist popups and icons
- Replacing the nav-corner quadrant with a direct AutoKit entry point
- Total Commander integration for file management
- Hidden engineering menu access (available in the factory diagnostic menu, hold `Eject` + `Seek >>` for 5 seconds)
- Performance-related HMI tweaks

## AutoKit

AutoKit enables Android Auto and Apple CarPlay on the vehicle's display. It requires a CarlinKit CCPA/W/M dongle, which is a relatively inexpensive device that contains the connectivity hardware required for the protocols to work.

The build is based on a hard-to-find 2022 WinCE 6 AutoKit build, with a multitude of patches to make it performant enough to be usable. It also completely reimplements audio, adds support for the car's physical buttons, integrates reverse camera and standby support, and fixes many many bugs. The UI is also completely revamped to closer match the Ford SYNC 2 style.

The button mappings are as follows:

| Button                     | Action                         |
| -------------------------- | ------------------------------ |
| `Eject`                    | Exit AutoKit                   |
| `Seek <<`                  | Previous track                 |
| `Seek >>`                  | Next track                     |
| `Sound`                    | Play / pause                   |
| `Tune -`                   | Navigate left                  |
| `Tune +`                   | Navigate right                 |
| `Source`                   | OK (hold for home)             |
| `Seek <<` (steering wheel) | Previous track AND answer call |
| `Seek >>` (steering wheel) | Next track AND end call        |

These mappings are based off a Ford Escape button layout, but may make less sense on other vehicles (or the buttons might be different entirely!). Make an issue or pull request if you have a better mapping for your vehicle.

#### Logging

If enabled, AutoKit logs to `\SyncExtendedPack\Apps\Media\AutoKit\akdebug.log`. If a USB stick is plugged in, the log will also be copied there. Logs may be enabled using the `debug_logging` unit.

## Build requirements

> [!TIP]
> Instead of building the payload yourself, you can download a prebuilt ZIP from the [releases page](https://github.com/dolfies/ford-sync2-hacks/releases/latest)!

To build the payloads from source, you will need:

- Python 3.11+
- `cegcc` cross-compiler for WinCE 6 (i.MX51), with `arm-mingw32ce-*` on `PATH`
- `Pillow` and `pefile` for the Python build tooling

If the toolchain isn't on `PATH`, point `CEGCC_BIN` at its `bin` directory, otherwise omit the env var:

```sh
CEGCC_BIN=/opt/cegcc/bin ./build.sh
python sync2hacks.py build --zip
```

Then copy the generated payload or ZIP contents to a USB stick:

```sh
cp -r ./stick/* /path/to/usb/
```

## Install on the vehicle

1. Prepare a FAT32-formatted USB stick with the payload
2. Insert the USB into the vehicle
3. On the SYNC display, go to:
   Menu → Settings → Display → Wallpaper → Add → usbX → `sync2hacks/Installer.jpg`
4. Select the units you want to install
5. The system reboots and applies the selected changes

The installer may be re-run by copying the payload again and plugging the stick back in.

## Documentation

Further details are in [docs/](docs/architecture.md).

## Credits

Great thanks to:

- the original authors of [SyncExtPack](https://xdaforums.com/t/myford-touch-system-hack-enable-features-navigation-rear-view-camera-etc.3321397/page-100#post-88264867), which this mod is based on,
- Carlinkit for the experimental version of AutoKit that this project builds upon,
- and [Total Commander](https://www.ghisler.com/) for their excellent file manager.

## License

All original code in this project is licensed under the GNU General Public License v3.0 or later. Vendored and third-party code is subject to its own license terms, which you agree to by using this project.
