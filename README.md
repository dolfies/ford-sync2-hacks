# sync2hacks

A collection of tools and build scripts for modifying a Ford SYNC 2 head unit running Windows CE 6. The project creates a USB payload that exploits a vulnerability in background image handling
to launch a custom installer.

Alongside various tweaks and mods, the project also includes a custom build of AutoKit, enabling near-native integration of Android Auto and Apple CarPlay with a compatible dongle.

Further details are in [docs/](docs/architecture.md).

> [!WARNING]
> This project is provided as-is, with no warranty. It may brick your head unit or otherwise damage your vehicle. Use at your own risk.

## Compatibility

This project is only compatible with Ford SYNC 2 / MyFordTouch / MyLincolnTouch (2010-2016) head units. It has only been tested on firmware version 3.10.
3.08 may work (some of the fixes might fail though), please report back, though I don't see a reason to not update to the latest firmware version regardless.

#### A Note on SyncExtPack

SyncExtPack, also known as SyncExtendedPack, was the first ever SYNC 2 mod project, and used to be paid/gatekept. At some point, it was dumped, mostly open-source, on [XDA](https://xdaforums.com/t/myford-touch-system-hack-enable-features-navigation-rear-view-camera-etc.3321397/page-100), for anyone to use.
However, it still had plenty of closed-source and even obfuscated components. It also had DRM and an expiry system, and even *patched the SYNC 2 vulnerability these projects exploit* when installed,
so you were beholden to it forever for updates and modifications. Fortunately, it left a backdoor, and this project is designed to work on cars that have it installed, removing all traces of it and undoing the changes it does.
For this to work properly, the USB drive must be inserted into the first USB port on the head unit. If, for some reason, you have to use the second port, you can launch `sync2hacks/apply.exe` manually from Total Commander,
which is typically included in SyncExtPack. Note that this means that attempting to install SyncExtPack on top of this project will break shit. If you want something from SyncExtPack, you can write your own sync2hacks unit to implement it.

## What it does

The project builds and installs a payload that abuses an exploit in SYNC wallpapers, then launches a chooser on the vehicle display. From there, the user can select units (mods) to install or revert.

Included functionality includes:

- AutoKit app and integration
- Total Commander integration for file management
- Disable 911 Assist popups and icons
- Replace the nav-corner quadrant with a direct AutoKit entry point (this requires that your vehicle has navigation; feel free to make a nav enable patch if you don't have it!)
- Fix the issue of the Ford HMI loading with the white door-unlock splash screen in front of it, the corner bezels getting stuck with the startup animation, and the shutdown animation not playing sometimes
- Skip or change the startup, shutdown, and door-unlock animations and the door-unlock image (Ford, Lincoln, Mercury, THX, or your own, including a custom black Ford set)
- Hidden engineering menu access (available in the factory diagnostic menu, hold `Eject` + `Seek >>` for 5 seconds)
- Performance-related tweaks

## AutoKit

AutoKit enables Android Auto and Apple CarPlay on the vehicle's display. It requires a CarlinKit CCPA/W/M dongle, which is a relatively inexpensive device that contains the connectivity hardware required for the protocols to work.

The build is based on a hard-to-find 2022 WinCE 6 AutoKit build, with a multitude of patches to make it performant enough to be usable. It also completely reimplements audio, adds support for the car's physical buttons, integrates reverse camera and standby support, and fixes many many bugs. The UI is also completely revamped to closer match the Ford SYNC 2 style.

The button mappings are as follows:

| Button                     | Action                                                     |
| -------------------------- | ---------------------------------------------------------- |
| `Eject`                    | Exit AutoKit (hold to close completely)                    |
| `Seek <<`                  | Previous track                                             |
| `Seek >>`                  | Next track                                                 |
| `Sound`                    | Play / pause                                               |
| `Tune -`                   | Navigate left                                              |
| `Tune +`                   | Navigate right                                             |
| `Source`                   | OK (hold for home)                                         |
| `Seek <<` (steering wheel) | Previous track AND answer call                             |
| `Seek >>` (steering wheel) | Next track AND end call                                    |

These mappings are based off a Ford Escape button layout, but may make less sense on other vehicles (or the buttons might be different entirely!). Make an issue or pull request if you have a better mapping for your vehicle, and we'll get a per-car mapping system going.

#### Logging

AutoKit's bundled binaries keep their Windows CE debug output and skip writing `hwlog.log`. With the optional `debug_logging` unit installed, the AutoKit wrapper writes `akdebug.log` only to USB. If AutoKit starts through the wrapper without a writable stick, or the stick is removed, it holds up to 256 KiB of pending output in RAM and writes it when USB is available again. AutoKit's background launch at boot skips the wrapper when there is no USB destination. SYNC's own debug output (including HMI warnings) is exported separately to `s2hklog.log` on removable media.

#### Troubleshooting

If your SYNC 2 system ever gets fucked, you can try opening Total Commander by pressing and holding `Volume` and `Seek <<` for 3 seconds to help. You can also force reboot by pressing and holding the `Volume` and `Seek >>` buttons for 10 seconds. If it's still fucked after that, try plugging in a USB stick with the payload (and the `--reconfig` option) and rebooting again. If that still doesn't work, open an issue, but be aware that recovery is difficult at that point. Do also check your battery voltage!

## Build requirements

> [!TIP]
> Instead of building the payload yourself, you can download a prebuilt stick ZIP from the [releases page](https://github.com/dolfies/ford-sync2-hacks/releases/latest)!.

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

These steps should preferrably be followed with the engine running.

1. Prepare a FAT32-formatted USB stick with the payload
2. Insert the USB into the vehicle
3. On the SYNC display, go to:
   Menu → Settings → Display → Wallpaper → Add → usbX → `sync2hacks/Installer.jpg`
4. Tap the units you want to install (rows tick and untick, `<` / `>` pick an option, drag or use the buttons to scroll), then Install and confirm.
5. The system reboots and applies the selected changes

![The install chooser](docs/chooser.png)

With sync2hacks installed, you can plug in a stick and run the installer from Apps -> Install Applications / Updates. A stick built with `--reconfig` brings the installer up by itself when plugged in the first time.
It's aware of what's currently installed, letting you configure the system without having to reinstall everything, and also updates existing units.

To remove everything and go back to stock, tick **UNINSTALL** in the chooser. Unplug the CarlinKit dongle first.

## Contributions

While I'm relatively happy with the current state of the mod, there are a lot of possibilities for future improvements. More QoL mods can always be created. Games would not be hard to add either. Theoretically, the entire Flash-based HMI could be replaced with a modern, more performant UI, with AutoKit rewritten and integrated directly. The SYNC 2 update files can easily be unpacked to extract the rootfs and all the components, and they're not super hard to analyze. While I'm probably not going to spend any time working on this, contributions are welcome!

## Credits

Great thanks to:

- the original authors of SyncExtPack, which this mod is based on,
- Carlinkit for the experimental version of AutoKit that this project builds upon,
- and [Total Commander](https://www.ghisler.com/) for their excellent file manager.

## License

All original code in this project is licensed under the GNU General Public License v3.0 or later. Vendored and third-party code is subject to its own license terms, which you agree to by using this project.
