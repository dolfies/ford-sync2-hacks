# AutoKit

AutoKit brings (optionally wireless) Android Auto and CarPlay to SYNC 2.
The app is an augmentation of a 2022 WinCE 6 AutoKit build. As with the original, a a CarlinKit CCPA dongle is required.

The modification adds hardware acceleration and a multitude of patches to make the app performant enough to be usable.
It also completely reimplements audio, adds support for the car's physical buttons, integrates reverse camera and standby support, and fixes many bugs.

## Config files

AutoKit is configured by **presence** of marker files or by one-line
text files, each dropped into `\SyncExtendedPack\Apps\Media\AutoKit\`.

It is not recommended to change any of these unless actively debugging or developing.

Delete any of these on the stick's AutoKit payload before copying it over,
or create them directly on the car with Total Commander and reboot.

### Base

Read by `AutoKit.exe` itself, not by any of our DLLs. Most are made redundant by the turbo build (hardware video decode, our audio pipeline, our mic routing) but AutoKit still looks at them for its own branches.

| File           | Kind   | Effect                                                                                                                                                                       |
| -------------- | ------ | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `screenconfig` | text   | `W,H,FPS`. Shipped as `800,480,30`; delete it for 15 fps.                                                                                                                    |
| `fullscreen`   | marker | Fullscreen rendering.                                                                                                                                                        |
| `audio_volume` | text   | AutoKit-managed volume (0-100). The car's own volume controls Android Auto like any other source, so this just sets AutoKit's internal mixer level. Default is 50 (neutral). |
| `lang`         | text   | AutoKit's UI language code. We currently only support English.                                                                                                               |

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

### akpre.exe

| File          | Kind   | Effect                              |
| ------------- | ------ | ----------------------------------- |
| `noprelaunch` | marker | Don't start AutoKit hidden at boot. |

### pixel.dll

| File          | Kind   | Effect                                                                                                                                    |
| ------------- | ------ | ----------------------------------------------------------------------------------------------------------------------------------------- |
| `akdebug.cfg` | marker | pixel.dll loads `akdiag.dll` into AutoKit for in-process stats (hooks + decode counters). Only useful alongside the `debug_logging` unit. |
| `ddhook`      | marker | akdiag also wraps DirectDraw surfaces for per-blit stats. Heavy; off by default.                                                          |

## Crash recovery

`akbtn_loading` is written just before loading the kernel driver, deleted after. It only survives if the load took SYNC down, so on the next boot akboost sees it and refuses to retry.
Simply delete it to re-arm the mechanism.
