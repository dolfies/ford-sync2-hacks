from __future__ import annotations

from sync2hacks.carpaths import APPS, CAR_ROOT, service_dll_car_path, win
from sync2hacks.units import (
    REGISTRY,
    AppEntry,
    Copy,
    FinishUninstall,
    InitSweep,
    PatchSwf,
    Registry,
    RegistryDelete,
    RegistryReplace,
    ReleaseLocks,
    RemoveFile,
    RestoreStock,
    ServiceDll,
    ServiceDllRestore,
    StopAutoKit,
    Unit,
    WriteFile,
    animations,
    register,
)


# DataManager only maps "Sync2Hacks.*" to the registry when this key exists
SYNC2HACKS_DM = r"SOFTWARE\Ford\DataManager\gns\Sync2Hacks"
SKINS = ("Ford", "Lincoln")


# Every Ford file we patch or SyncExtPack replaced
ADDPHOTOS = "Ford/Sync/Apps/Menu/Display/WallpaperEditor/AddPhotos/AddPhotos.swf"
SYNCAPPS_SWF = "Ford/Sync/Apps/Info/SyncApps/SyncApps.swf"
STOCK_FILES = (
    ("Ford/Sync/Apps/AppConsole/AppConsole.swf", (0x319b4996,), None, ()),
    ("Ford/Sync/Apps/EmergencyAssist/EmergencyAssist.swf", (0x294605e0,), None, ()),
    ("Ford/Sync/Apps/Info/SyncApps/SyncApps.swf", (0xbc245af6,), SYNCAPPS_SWF, ()),
    ("Ford/Sync/Apps/Menu/Display/WallpaperEditor/AddPhotos/AddPhotos.swf", (0xb0241509,), ADDPHOTOS,
     (0x84488b8c,)),
    ("Ford/Sync/Apps/Nav/NavSmartCorner.swf", (0x1fec4270,), None, ()),
    ("Ford/Sync/Apps/Phone/Phone.swf", (0x264dd136,), None, ()),
    ("Ford/Sync/Apps/Phone/PhoneConsoleObject.swf", (0xe548d1e5,), None, ()),
    ("Ford/Sync/Apps/Phone/PhoneSmartCorner.swf", (0x00cd2cff,), None, ()),
    ("Lincoln/Sync/Apps/AppConsole/AppConsole.swf", (0x8d3be776,), None, ()),
    ("Lincoln/Sync/Apps/EmergencyAssist/EmergencyAssist.swf", (0x294605e0,), None, ()),
    ("Lincoln/Sync/Apps/Info/SyncApps/SyncApps.swf", (0xbc245af6,), SYNCAPPS_SWF, ()),
    ("Lincoln/Sync/Apps/Menu/Display/WallpaperEditor/AddPhotos/AddPhotos.swf", (0xb0241509,), ADDPHOTOS,
     (0x84488b8c,)),
    ("Lincoln/Sync/Apps/Home/Wallpapers/Logo.JPG", (0x83df2ddf,), "Lincoln/Sync/Apps/Home/Wallpapers/Logo.JPG",
     (0x220e8e11,)),
    ("Lincoln/Sync/Apps/Nav/NavSmartCorner.swf", (0x1fec4270,), None, ()),
    ("Lincoln/Sync/Apps/Phone/Phone.swf", (0xac5b0524,), None, ()),
    ("Lincoln/Sync/Apps/Phone/PhoneConsoleObject.swf", (0xe548d1e5,), None, ()),
    ("Lincoln/Sync/Apps/Phone/PhoneSmartCorner.swf", (0x00cd2cff,), None, ()),
)
STOCK = {"/8inchSkins/" + p: crcs for p, crcs, _, _ in STOCK_FILES}


def swf(file: str, patch: str, previous: tuple[int, ...] = ()) -> PatchSwf:
    """PatchSwf of a STOCK_FILES target."""
    return PatchSwf(file=file, patch=patch, stock=STOCK[file], previous=previous)


def restore_stock(files):
    return tuple(RestoreStock(file="/8inchSkins/" + p, stock="uninstall/8inchSkins/" + ship if ship else "",
                              crcs=crcs, modified=mod) for p, crcs, ship, mod in files)


# SyncExtPack's plugins / service / app installers
SEP_FILES = tuple("/windows/" + n for n in (
    "AutoKitPlugin.dll", "DDApp.exe", "ExplorerPlugin.dll", "GPSDriver.dll",
    "MirrorLinkPlugin.dll", "NavitelOldPlugin.dll", "NavitelPlugin.dll", "PrimoPlugin.dll",
    "RebootPlugin.dll", "SygicPlugin.dll", "UpdateService.dll", "UpdateInstaller.dll", "VideoPlayer.dll",
)) + tuple(f"/8inchSkins/{s}/Sync/Apps/Info/SyncApps/SyncApps.xml" for s in SKINS)
SEP_TREES = tuple(f"/8inchSkins/{s}/Sync/Apps/Info/SyncApps/Icons/" for s in SKINS) + ("/RemoveExtPack/",)
SEP_ROOT = "/SyncExtendedPack/"
SEP_REG = (
    RegistryDelete(key=r"Drivers\BuiltIn\GPSDriver"),
    RegistryDelete(key=r"HKCU\Software\VisualOn"),
)

STAGE1_FILES = tuple(f"/8inchSkins/{s}/Sync/Apps/Home/Wallpapers/Installer.jpg" for s in SKINS)
STAGE1_WALLPAPER = RegistryReplace(key=r"SOFTWARE\Ford\DataManager\gns\Wallpaper", name="CurrentWallpaper",
                                   old="Installer.jpg", new="Default.png")

# HKLM\init LaunchNN/DependNN
STOCK_INIT = (20, 21, 30, 45, 60, 61, 62, 67, 84, 85, 999)
OUR_INIT = (97, 98)


def remove_syncextpack(keep_init):
    return (
        StopAutoKit(),
        ReleaseLocks(),
        *restore_stock(f for f in STOCK_FILES if f[3]),
        *(RemoveFile(path=p) for p in SEP_FILES),
        *(RemoveFile(path=p, recursive=True) for p in SEP_TREES + (SEP_ROOT,)),
        *SEP_REG,
        InitSweep(keep=keep_init),
    )


cleanup = register(Unit(
    name="cleanup",
    title="(internal) remove SyncExtPack",
    description=(
        "Removes SyncExtPack and restores to stock."
    ),
    default=True,
    hidden=True,
    reboot=True,
    actions=(
        *remove_syncextpack(STOCK_INIT + OUR_INIT),
        *(RemoveFile(path=p) for p in STAGE1_FILES),
        STAGE1_WALLPAPER,
    ),
))


# Ford's SyncApps.swf (backed up), or SyncExtPack's replacement / our build before
# install_entry (replaced)
SYNCAPPS = dict(previous=(0x2d38a0f5, 0xe385046f))

base_apps_list = register(Unit(
    name="base_apps_list",
    title="(internal) apps list",
    description=(
        "Apps page that lists the installed tiles and hides 911 Assist when asked."
    ),
    hidden=True,
    depends=("cleanup",),
    reboot=True,
    actions=(
        Copy(src="base_apps_list/root/", dst="/"),
        swf("/8inchSkins/Ford/Sync/Apps/Info/SyncApps/SyncApps.swf", "base_apps_list/SyncApps.swf", **SYNCAPPS),
        swf("/8inchSkins/Lincoln/Sync/Apps/Info/SyncApps/SyncApps.swf", "base_apps_list/SyncApps.swf", **SYNCAPPS),
    ),
    revert_extra=(RemoveFile(path=CAR_ROOT + "/tiles.xml"),),
))


install_entry = register(Unit(
    name="install_entry",
    title="Install tile opens the sync2hacks installer",
    description=(
        "Apps > Install Applications/Updates runs the installer of the plugged-in "
        "sync2hacks stick."
    ),
    default=True,
    hidden=True,
    depends=("base_apps_list",),
    reboot=True,
    actions=(
        Copy(src="install_entry/", dst="/"),
        # read by base_apps_list's SyncApps.swf patch
        Registry(key=SYNC2HACKS_DM, name="Present", value=1),
        Registry(key=SYNC2HACKS_DM, name="InstallEntry", value=1),
        Registry(key=SYNC2HACKS_DM, name="InstallerStick", value=0),  # S2HInstall.dll sets it per tap
    ),
))


AK = CAR_ROOT + "/AutoKit/"
# What AutoKit and akboost leave outside AutoKit's folder
AUTOKIT_RUNTIME = (
    *(RemoveFile(path="/windows/" + n) for n in (
        "ceusbbox.dll", "ceusbkwrapper.dll", "ceusbkwrapperdrv.dll", "HW_MSDK.dll", "PAL2.dll")),
    RegistryDelete(key=r"Drivers\AKBtn"),
    RegistryDelete(key=r"Drivers\USB\ClientDrivers\Usb_Box"),
    RegistryDelete(key=r"Drivers\USB\LoadClients\4884_5408"),
    RegistryDelete(key=r"Drivers\USB\LoadClients\4884_5409"),
)
TC_SETTINGS = RegistryDelete(key=r"HKCU\Software\Ghisler")

autokit = register(Unit(
    name="autokit",
    title="Car Auto",
    description=(
        "CarPlay and Android Auto. Needs a CarlinKit CCPA dongle."
    ),
    default=True,
    depends=("base_apps_list",),
    reboot=True,
    actions=(
        StopAutoKit(),
        RemoveFile(path=AK, recursive=True),
        Copy(src="autokit/", dst="/"),
        Copy(src="/Windows/HelveticaNeueLTStd-Md.ttf", dst=AK + "MSYH.ttf"),
        Registry(key="init", name="Launch97", type="sz", value=win(AK + "akpre.exe")),
        # after mishell
        Registry(key="init", name="Depend97", type="binary",
                 value=b"\x3d\x00"),
        AppEntry(name="Car Auto", plugin="S2HCarAuto",
                 icon="S2HCarAuto.png", index=0),
    ),
    revert_extra=(RemoveFile(path=AK, recursive=True), *AUTOKIT_RUNTIME),
))


nav_corner_carauto = register(
    Unit(
        name="nav_corner_carauto",
        title="Home-screen Nav corner opens Car Auto",
        description=(
            "Hijacks the top-right corner on the home screen to launch you straight into CarPlay or Android Auto. Requires the 'Car Auto' patch."
        ),
        default=False,
        depends=("autokit",),
        reboot=True,
        actions=(
            swf("/8inchSkins/Ford/Sync/Apps/Nav/NavSmartCorner.swf", "nav_corner/NavSmartCorner.swf"),
            swf("/8inchSkins/Lincoln/Sync/Apps/Nav/NavSmartCorner.swf", "nav_corner/NavSmartCorner.swf"),
        ),
    )
)


debug_logging = register(
    Unit(
        name="debug_logging",
        title="Debug logging ON",
        description=(
            "AutoKit's log (akdebug.log) goes to USB only. SYNC's debug output (s2hklog.log) "
            "goes to removable media. Incompatible with the errors-only log tweak."
        ),
        default=False,
        depends=("autokit",),
        conflicts=("tweak_quiet_logs",),
        reboot=True,
        actions=(
            Copy(src="debug_logging/", dst="/"),
            WriteFile(path=AK + "akdebug.cfg", content="auto", encoding="utf-16-le"),
        ),
    )
)

no911_assist = register(Unit(
    name="no911_assist",
    title="Hide 911 Assist and turn it off",
    description=(
        "Removes the OFF popup, the status-bar icon, the phone-corner icon, "
        "the reminder and the Apps entry. Also disables the feature if it's on."
    ),
    default=True,
    depends=("base_apps_list",),
    reboot=True,
    actions=(
        swf("/8inchSkins/Ford/Sync/Apps/EmergencyAssist/EmergencyAssist.swf", "no911_assist/EmergencyAssist.swf"),
        swf("/8inchSkins/Lincoln/Sync/Apps/EmergencyAssist/EmergencyAssist.swf", "no911_assist/EmergencyAssist.swf"),
        swf("/8inchSkins/Ford/Sync/Apps/Phone/PhoneConsoleObject.swf", "no911_assist/PhoneConsoleObject.swf"),
        swf("/8inchSkins/Lincoln/Sync/Apps/Phone/PhoneConsoleObject.swf", "no911_assist/PhoneConsoleObject.swf"),
        swf("/8inchSkins/Ford/Sync/Apps/Phone/PhoneSmartCorner.swf", "no911_assist/PhoneSmartCorner.swf"),
        swf("/8inchSkins/Lincoln/Sync/Apps/Phone/PhoneSmartCorner.swf", "no911_assist/PhoneSmartCorner.swf"),
        swf("/8inchSkins/Ford/Sync/Apps/Phone/Phone.swf", "no911_assist/Ford_Phone.swf"),
        swf("/8inchSkins/Lincoln/Sync/Apps/Phone/Phone.swf", "no911_assist/Lincoln_Phone.swf"),
        Registry(key=r"SOFTWARE\Ford\DataManager\gns\E911Assist",
                 name="E911Enable", value=0),
        Registry(key=r"SOFTWARE\Ford\DataManager\gns\E911Assist",
                 name="ReminderSetting", value=0),
        # Coordinates with base_apps_list's SyncApps.swf patch
        Registry(key=SYNC2HACKS_DM, name="Present", value=1),
        Registry(key=SYNC2HACKS_DM, name="Hide911", value=1),
    ),
))


SPLASH = animations.KEY
ANIMATIONS = tuple(register(u) for u in animations.units())


phone_dnd_persist = register(Unit(
    name="phone_dnd_persist",
    title="Remember phone Do Not Disturb",
    description=(
        "Keeps Do Not Disturb on across car restarts and phone reconnects "
        "until you turn it off."
    ),
    default=True,
    reboot=True,
    actions=(
        Registry(key=SYNC2HACKS_DM, name="Present", value=1),
        swf("/8inchSkins/Ford/Sync/Apps/AppConsole/AppConsole.swf", "phone_dnd/Ford_AppConsole.swf"),
        swf("/8inchSkins/Lincoln/Sync/Apps/AppConsole/AppConsole.swf", "phone_dnd/Lincoln_AppConsole.swf"),
    ),
    revert_extra=(RegistryDelete(key=SYNC2HACKS_DM, name="PhoneDND"),),
))


reboot_icon = register(Unit(
    name="reboot_icon",
    title="Reboot tile in the Apps page",
    description="Adds a Reboot tile that restarts SYNC.",
    default=True,
    depends=("base_apps_list",),
    reboot=True,
    actions=(
        Copy(src="reboot/", dst="/"),
        AppEntry(name="Reboot", plugin="S2HReboot", icon="S2HReboot.png", index=-1),
    ),
))


total_commander = register(Unit(
    name="total_commander",
    title="Total Commander tile",
    description=(
        "File browser for SYNC's internal flash. Highly recommended to have, but use with care."
    ),
    default=True,
    depends=("base_apps_list",),
    reboot=True,
    actions=(
        Copy(src="total_commander/", dst="/"),
        AppEntry(name="Total Commander", plugin="S2HTotalCmd",
                 icon="S2HTotalCmd.png", index=-1),
    ),
    revert_extra=(TC_SETTINGS,),
))


dev_mode = register(Unit(
    name="dev_mode",
    title="Engineering Mode",
    description=(
        "Unlocks the hidden Engineering Developer Mode button in the dealer test "
        "menu (hold Seek>> + Eject for 5 seconds)."
    ),
    default=True,
    reboot=True,
    actions=(
        Registry(key=r"SOFTWARE\Ford\DataManager\gns\EngineeringMode",
                 name="Enabled", value=1),
    ),
))



door_image_fix = register(Unit(
    name="door_image_fix",
    title="Fix: door image + start/stop animations",
    description="Fixes the door open image splash getting stuck behind the HMI after startup "
                "and the shutdown animation not playing sometimes.",
    default=True,
    reboot=True,
    actions=(
        ServiceDll(service="StateManager", payload="door_image_fix/SMService.dll",
                   rom="SMService.dll", build="16180", code_crc=0xD4404CA2),
    ),
))


GNS_MEDIA = r"SOFTWARE\Ford\DataManager\gns\Media"
MEDIACORE = r"Software\Microsoft\AutoMediaCore\Config"
FLASH     = r"SOFTWARE\Ford\Flash"
APPSET    = r"SOFTWARE\Ford\DataManager\gns\ApplicationSettings"

tweak_indexer_prio = register(Unit(
    name="tweak_indexer_prio",
    title="Tweak: media indexer at low priority",
    description=(
        "Drops Ford's USB/phone media indexer from above-normal to idle "
        "priority so it doesn't fight AutoKit for the CPU."
    ),
    default=True,
    reboot=True,
    actions=(
        Registry(key=GNS_MEDIA, name="IndexerThreadPriority",         value=0xFC),
        Registry(key=GNS_MEDIA, name="ResumeIndexerThreadPriority",   value=0xFC),
        Registry(key=GNS_MEDIA, name="MSCBoostIndexerThreadPriority", value=0xFC),
        Registry(key=MEDIACORE, name="IndexingPriority",              value=0xFC),
        Registry(key=MEDIACORE, name="IndexMgrPriority",              value=0xFC),
    ),
))

tweak_no_video_index = register(Unit(
    name="tweak_no_video_index",
    title="Tweak: no video indexing",
    description="Stops SYNC from scanning phone/USB video files on connect.",
    default=False,
    reboot=True,
    actions=(Registry(key=GNS_MEDIA, name="EnableVideoIndexing", value=0),),
))

tweak_no_bt_index = register(Unit(
    name="tweak_no_bt_index",
    title="Tweak: no Bluetooth media indexing",
    description=(
        "Stops SYNC from re-scanning every song's metadata over Bluetooth "
        "AVRCP on each connect."
    ),
    default=False,
    reboot=True,
    actions=(Registry(key=GNS_MEDIA, name="IndexBTDevices", value=0),),
))

tweak_voice_recog_idle = register(Unit(
    name="tweak_voice_recog_idle",
    title="Tweak: voice recognition at idle priority",
    description=(
        "Keeps Ford's voice recognition grammar builder from stealing the "
        "CPU at boot."
    ),
    default=True,
    reboot=True,
    actions=(
        Registry(key=APPSET, name="VRThreadPriorityLow",    value=0xFF),
        Registry(key=APPSET, name="VRThreadPriorityNormal", value=0xFE),
        Registry(key=APPSET, name="VRThreadPriorityHigh",   value=0xFD),
    ),
))

tweak_hmi_watchdog_10min = register(Unit(
    name="tweak_hmi_watchdog_10min",
    title="Tweak: HMI watchdog 10 min",
    description=(
        "Raises Desktop.exe's internal watchdog from 3 to 10 minutes so SYNC doesn't reboot "
        "itself if the HMI is briefly slow (e.g. during long AutoKit sessions)."
    ),
    default=False,
    reboot=True,
    actions=(Registry(key=FLASH, name="InternalWDInterval", value=0x927C0),),
))

# Desktop's screen-change fade
FADE_VALUES = ("TransitionEnabled", "TransitionOnSpeed", "TransitionOffSpeed")


def _fade(option: str, label: str, desc: str, values: dict[str, int], default: bool = False) -> Unit:
    return register(Unit(
        name=f"hmi_fade_{option}",
        title=f"Page transitions: {label}",
        description=desc,
        default=default,
        group="hmi_fade",
        reboot=True,
        actions=tuple(Registry(key=FLASH, name=n, value=values[n]) if n in values
                      else RegistryDelete(key=FLASH, name=n) for n in FADE_VALUES),
    ))


HMI_FADE = (
    _fade("stock", "Stock", "Default fade between screens (9 + 9 frames).", {}, default=True),
    _fade(
        "fast",
        "Fast",
        "2 + 2 frame fade between screens, about 0.25s quicker.",
        {"TransitionOnSpeed": 0x80, "TransitionOffSpeed": 0x80},
    ),
    _fade("off", "Off", "No fade: screens switch instantly.", {"TransitionEnabled": 0}),
)

# Stock 0xFFF7FFFF (bit 0x40) enables info prints in every Ford module and every
# HMI ActionScript trace. 2 keeps error prints only.
RETAIL_ZONE = r"HKCU\Software\Microsoft\Automotive"

tweak_quiet_logs = register(Unit(
    name="tweak_quiet_logs",
    title="Tweak: Ford debug logging errors only",
    description=(
        "Reduces Ford module log level. Less background work."
    ),
    default=True,
    reboot=True,
    actions=(Registry(key=RETAIL_ZONE, name="RetailZone", value=0x2),),
))

tweak_no_debug_uart = register(Unit(
    name="tweak_no_debug_uart",
    title="Tweak: no debug serial output",
    description=(
        "Stops the kernel copying every debug line out an internal serial port, "
        "reducing background work. The in-memory crash log is kept."
    ),
    default=True,
    reboot=True,
    actions=(
        Registry(key=SYNC2HACKS_DM, name="Present", value=1),
        Registry(key=SYNC2HACKS_DM, name="NoDebugUart", value=1),
    ),
))


E911 =r"SOFTWARE\Ford\DataManager\gns\E911Assist"
ENGMODE = r"SOFTWARE\Ford\DataManager\gns\EngineeringMode"

# Default values str8 from the stock registry
STOCK_REG = (
    Registry(key=E911, name="E911Enable", value=0),
    Registry(key=E911, name="ReminderSetting", value=1),
    Registry(key=ENGMODE, name="Enabled", value=0),
    Registry(key=GNS_MEDIA, name="IndexerThreadPriority", value=0xFB),
    Registry(key=GNS_MEDIA, name="ResumeIndexerThreadPriority", value=0xEB),
    Registry(key=GNS_MEDIA, name="MSCBoostIndexerThreadPriority", value=0xFA),
    Registry(key=GNS_MEDIA, name="EnableVideoIndexing", value=1),
    Registry(key=GNS_MEDIA, name="IndexBTDevices", value=1),
    Registry(key=MEDIACORE, name="IndexingPriority", value=0xF2),
    Registry(key=MEDIACORE, name="IndexMgrPriority", value=0xF2),
    Registry(key=APPSET, name="VRThreadPriorityLow", value=0xFB),
    Registry(key=APPSET, name="VRThreadPriorityNormal", value=0xFA),
    RegistryDelete(key=APPSET, name="VRThreadPriorityHigh"),
    Registry(key=FLASH, name="InternalWDInterval", value=0x2BF20),
    Registry(key=RETAIL_ZONE, name="RetailZone", value=0xFFF7FFFF),
)
OUR_KEYS = ("init", SYNC2HACKS_DM, SPLASH)


def _copied(a: Copy) -> tuple[list[str], list[str]]:
    src = APPS / a.src
    if a.src.startswith("/") or not src.is_dir():
        return [a.dst], []
    dst = a.dst.rstrip("/")
    files = [f"{dst}/{p.relative_to(src).as_posix()}" for p in sorted(src.rglob("*")) if p.is_file()]
    dirs = [f"{dst}/{p.relative_to(src).as_posix()}/" for p in sorted(src.rglob("*"), reverse=True) if p.is_dir()]
    return files, dirs


def revert_of(u: Unit) -> list:
    """What an update that unticks `u` runs."""
    if u.group or u.exclusive or u.name == "cleanup":
        return []
    stock = {(a.key.lower(), a.name.lower()): a for a in STOCK_REG}
    ours = {k.lower() for k in OUR_KEYS}
    out: list = list(u.revert_extra)
    dirs: list[str] = []
    for a in u.actions:
        match a:
            case Copy():
                files, d = _copied(a)
                out += [RemoveFile(path=f) for f in files]
                dirs += d
            case WriteFile(path=p):
                out.append(RemoveFile(path=p))
            case PatchSwf(file=f):
                out += restore_stock(e for e in STOCK_FILES if "/8inchSkins/" + e[0] == f)
            case Registry(key=k, name=n):
                back = stock.get((k.lower(), n.lower()))
                if back is None and k.lower() in ours:
                    back = RegistryDelete(key=k, name=n)
                if back is None:
                    raise ValueError(f"{u.name}: no stock value for {k}\\{n} in STOCK_REG")
                out.append(back)
            case ServiceDll(service=sv, payload=p, rom=r):
                out += [ServiceDllRestore(service=sv), RemoveFile(path=service_dll_car_path(p, r))]
    trees = [a.path.lower() for a in out if isinstance(a, RemoveFile) and a.recursive]
    out = [a for a in out if not (isinstance(a, RemoveFile) and not a.recursive
                                  and any(a.path.lower().startswith(t) for t in trees))]
    # our own folders the copies made, if left empty (the car root keeps the svc)
    left = {d for d in dirs if "sync2hacks" in d.lower().split("/")
            and d.rstrip("/").lower() != CAR_ROOT.lower()
            and not any(d.lower().startswith(t) for t in trees)}
    return out + [RemoveFile(path=d) for d in sorted(left, key=lambda d: -d.count("/"))]


UNINSTALL_FILES = SEP_FILES + tuple(f"/windows/S2H{n}.dll.new" for n in ("CarAuto", "TotalCmd", "Reboot")) \
    + STAGE1_FILES + ("/Temp/NAV_SHOW.TXT",)
UNINSTALL_TREES = SEP_TREES + tuple(f"/8inchSkins/{s}/Sync/Apps/Info/SyncApps/Sync2Hacks/" for s in SKINS)


def _uninstall() -> tuple:
    acts = [
        StopAutoKit(),
        ReleaseLocks(),
        ServiceDllRestore(),  # before CAR_ROOT (the patched copies) goes
        *restore_stock(STOCK_FILES),  # SyncExtPack's replacements too
        *(a for u in list(REGISTRY.values()) for a in revert_of(u)),
        *(RemoveFile(path=p) for p in UNINSTALL_FILES),
        *(RemoveFile(path=p, recursive=True) for p in UNINSTALL_TREES),
        *(RegistryDelete(key=FLASH, name=n) for n in FADE_VALUES),  # hmi_fade group
        RegistryDelete(key=SPLASH),  # animation groups
        RegistryDelete(key=SYNC2HACKS_DM),
        STAGE1_WALLPAPER,
        *SEP_REG,
        InitSweep(keep=STOCK_INIT),
    ]
    return (*dict.fromkeys(acts), FinishUninstall())


uninstall = register(Unit(
    name="uninstall",
    title="UNINSTALL everything (back to stock)",
    description=(
        "Removes sync2hacks and puts Ford's files and "
        "settings back. Unplug the CarlinKit dongle first."
    ),
    default=False,
    exclusive=True,
    reboot=True,
    actions=_uninstall(),
))


ALL = (
    cleanup,
    base_apps_list,
    install_entry,
    autokit,
    nav_corner_carauto,
    no911_assist,
    phone_dnd_persist,
    dev_mode,
    door_image_fix,
    *ANIMATIONS,
    reboot_icon,
    total_commander,
    tweak_indexer_prio,
    tweak_no_video_index,
    tweak_no_bt_index,
    tweak_voice_recog_idle,
    tweak_hmi_watchdog_10min,
    *HMI_FADE,
    debug_logging,
    tweak_quiet_logs,
    tweak_no_debug_uart,
    uninstall,
)
