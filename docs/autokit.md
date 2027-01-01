# AutoKit

AutoKit brings (optionally wireless) Android Auto and CarPlay to SYNC 2.
The app is an augmentation of a 2022 WinCE 6 AutoKit build. As with the original, a a CarlinKit CCPA dongle is required.

The modification adds hardware acceleration and a multitude of patches to make the app performant enough to be usable.
It also completely reimplements audio, adds support for the car's physical buttons, integrates reverse camera and standby support, and fixes many bugs.

## Config files

AutoKit is configured by **presence** of marker files or one-line
text files, each dropped into `\Sync2Hacks\AutoKit\`.

It is not recommended to change any of these unless actively debugging or developing.

Create or delete them on the car with Total Commander and reboot. Reinstalling
wipes the folder, so files you added are gone and AutoKit's settings reset.

### Base

| File             | Kind   | Effect                                                                                 |
| ---------------- | ------ | -------------------------------------------------------------------------------------- |
| `screenconfig`   | text   | `W,H,FPS` of the requested stream. Shipped as `800,480,30`; default 800x480 at 15 fps. |
| `lang`           | text   | AutoKit UI language code.                                                              |
| `carkit.ver`     | marker | Open message box version 2 instead of 17.                                              |
| `HaveBackCarBug` | marker | Repurposed to toggle [adapter logging](#adapter-log).                                  |

### akboost.dll

| File         | Kind   | Effect                                                                                                                                                                                          |
| ------------ | ------ | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `noboost`    | marker | Disables the whole boost thread.                                                                                                                                                                |
| `boostlist`  | text   | One Windows process name per line. akboost drops the listed processes a priority step while AutoKit is in front, so they stop fighting the video decoder for the CPU. Default list is built in. |
| `noclock`    | marker | No header clock.                                                                                                                                                                                |
| `clock24`    | marker | 24-hour clock.                                                                                                                                                                                  |
| `nokeys`     | marker | Disables car buttons.                                                                                                                                                                           |
| `keymap`     | text   | Overrides the default button map. One `<EVM id>=<command>` line per key, decimal. `0`=nothing, `-1`=exit, `-2`=select, `-3`=voice. msgids are in `akdebug.log`.                                 |
| `nokeyblock` | marker | Don't load `akbtn.dll` kernel driver; car buttons aren't hooked.                                                                                                                                |
| `nohmiidle`  | marker | Don't force the HMI into idle while AutoKit is in front.                                                                                                                                        |
| `norvc`      | marker | Disables reverse-camera handling.                                                                                                                                                               |
| `wavedev`    | text   | One decimal integer, wave output device index for phone audio. Default 7 (A/V device).                                                                                                          |

### libBoxUSB.dll

| File          | Kind   | Effect                                                                                                                |
| ------------- | ------ | --------------------------------------------------------------------------------------------------------------------- |
| `audiobt`     | marker | Phone audio over the dongle's Bluetooth link instead of USB (sends Command 22 instead of 23 after the dongle's Open). |
| `noroute`     | marker | Don't request SYNC's media audio route for phone media (phone audio stays on the text-to-speech line).                |
| `boxmic`      | marker | Uses the CarlinKit dongle's mic instead of the car's.                                                                 |
| `micdev`      | text   | One decimal integer, pin the car mic to this wave input line.                                                         |
| `noautoconn`  | marker | Don't auto-connect to the last paired phone.                                                                          |
| `nofocus`     | marker | Don't take SYNC audio focus; leaves routing to Ford.                                                                  |
| `nopower`     | marker | Don't run the power-watcher thread.                                                                                   |
| `nopowerexit` | marker | Don't exit AutoKit on the car's power-down signal.                                                                    |

### Adapter log

**Car Auto Settings > Adapter log to USB stick** (off by default).

While it is on, libBoxUSB turns on the dongle's own file log (`/etc/log_file` on the dongle). That takes effect from the dongle's next boot. 30 s after the first video, libBoxUSB fetches the log and saves it as `akdongle-<date>-<time>-<n>.log` at the root of the stick (`boxusb_proxy/dongle.c`).

### akpre.exe

| File          | Kind   | Effect                              |
| ------------- | ------ | ----------------------------------- |
| `noprelaunch` | marker | Don't start AutoKit hidden at boot. |

### avcodec-56.dll

| File    | Kind   | Effect                                                                   |
| ------- | ------ | ------------------------------------------------------------------------ |
| `nocsc` | marker | Leaves the video overlay's black level as Ford's display driver sets it. |

### pixel.dll

| File          | Kind   | Effect                                                                                                                                                                                                                                         |
| ------------- | ------ | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `akdebug.cfg` | text   | Written by the `debug_logging` unit: `auto` (UTF-16LE), which writes `akdebug.log` to the root of a mounted USB stick, preferring one with a `sync2hacks` folder. An absolute folder on a recognized USB volume, such as `\USB Disk2\logs`, also works. |
| `ddhook`      | marker | akdiag also wraps DirectDraw surfaces for per-blit stats. Heavy; off by default.                                                                                                                                                               |

The wrapper recognizes `USB Disk` and its numbered mounts, plus `HCD0 USB Hard Disk`. It checks the mount before opening the log. The generic `Hard Disk` name also used by the installer is deliberately excluded: its name alone does not identify a USB device, so even a USB stick mounted under that name is ineligible for `akdebug.log`. A missing or unreadable config leaves disk logging disabled. When a configured destination is unavailable, the running wrapper keeps up to 256 KiB of the most recent pending output in RAM and discards older lines when the buffer fills. It does not open a log on internal flash or on an SD card.

Before a normal update replaces Car Auto or overlays its debug files, the installer checks available space and saves up to ten affected AutoKit files, including `akdebug.cfg`, in `\Sync2Hacks\backup\Sync2Hacks\AutoKit\`. It keeps the first completed snapshot and sets any incomplete snapshot aside as `AutoKit.incomplete` (with a numbered suffix if needed). If the backup fails, the installer cancels the update and shows an error on screen. Removing Car Auto doesn't require a backup.

This snapshot **cannot roll back a working installation**. It excludes other components such as `akboost.dll`, `libBoxUSB.dll` and `rc.dll`, as well as logs and other settings. Copying these files over a newer installation can mix incompatible versions. A full uninstall removes the snapshot along with `\Sync2Hacks\`.

## Crash recovery

`akbtn_loading` is written just before loading the kernel driver, deleted after. It only survives if the load took SYNC down, so on the next boot akboost sees it and refuses to retry.
Simply delete it or reinstall to re-arm the mechanism.
