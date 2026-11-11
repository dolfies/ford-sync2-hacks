from __future__ import annotations

from sync2hacks.units import (
    AppEntry,
    Copy,
    PatchSwf,
    Registry,
    RemoveFile,
    RevertAll,
    Unit,
    register,
)


base_apps_list = register(Unit(
    name="base_apps_list",
    title="(internal) dynamic apps-list base",
    description=(
        "SyncExtPack's dynamic SyncApps.swf."
    ),
    hidden=True,
    reboot=False,
    actions=(
        Copy(src="base_apps_list/", dst="/"),
    ),
))


autokit = register(Unit(
    name="autokit",
    title="Car Auto",
    description=(
        "Needs a CarlinKit CCPA dongle. CarPlay and Android Auto."
    ),
    default=True,
    depends=("base_apps_list",),
    reboot=True,
    actions=(
        RemoveFile(path="/SyncExtendedPack/Apps/Media/AutoKit/", recursive=True),
        Copy(src="autokit/", dst="/"),
        Registry(key="init", name="Launch97", type="sz",
                 value=r"\SyncExtendedPack\Apps\Media\AutoKit\akpre.exe"),
        Registry(key="init", name="Depend97", type="multi_sz_bytes",
                 value=b"\x3d\x00"),
        AppEntry(name="Car Auto", plugin="MirrorLinkPlugin",
                 icon="AutoKit.png", index=0),
    ),
))


no911_assist = register(Unit(
    name="no911_assist",
    title="Hide 911 Assist and turn it off",
    description=(
        "Removes the OFF popup, the status-bar icon, and the phone-corner icon "
        "and the reminder. Also disables the feature if it's on."
    ),
    default=True,
    reboot=True,
    actions=(
        PatchSwf(file="/8inchSkins/Ford/Sync/Apps/EmergencyAssist/EmergencyAssist.swf",
                 patch="no911_assist/EmergencyAssist.swf",
                 original_crc=0x294605e0),
        PatchSwf(file="/8inchSkins/Lincoln/Sync/Apps/EmergencyAssist/EmergencyAssist.swf",
                 patch="no911_assist/EmergencyAssist.swf",
                 original_crc=0x294605e0),
        PatchSwf(file="/8inchSkins/Ford/Sync/Apps/Phone/PhoneConsoleObject.swf",
                 patch="no911_assist/PhoneConsoleObject.swf",
                 original_crc=0xe548d1e5),
        PatchSwf(file="/8inchSkins/Lincoln/Sync/Apps/Phone/PhoneConsoleObject.swf",
                 patch="no911_assist/PhoneConsoleObject.swf",
                 original_crc=0xe548d1e5),
        PatchSwf(file="/8inchSkins/Ford/Sync/Apps/Phone/PhoneSmartCorner.swf",
                 patch="no911_assist/PhoneSmartCorner.swf",
                 original_crc=0x00cd2cff),
        PatchSwf(file="/8inchSkins/Lincoln/Sync/Apps/Phone/PhoneSmartCorner.swf",
                 patch="no911_assist/PhoneSmartCorner.swf",
                 original_crc=0x00cd2cff),
        PatchSwf(file="/8inchSkins/Ford/Sync/Apps/Phone/Phone.swf",
                 patch="no911_assist/Ford_Phone.swf",
                 original_crc=0x264dd136),
        PatchSwf(file="/8inchSkins/Lincoln/Sync/Apps/Phone/Phone.swf",
                 patch="no911_assist/Lincoln_Phone.swf",
                 original_crc=0xac5b0524),
        Registry(key=r"SOFTWARE\Ford\DataManager\gns\E911Assist",
                 name="E911Enable", value=0),
        Registry(key=r"SOFTWARE\Ford\DataManager\gns\E911Assist",
                 name="ReminderSetting", value=0),
    ),
))


nav_corner_carauto = register(Unit(
    name="nav_corner_carauto",
    title="Home-screen Nav corner opens Car Auto",
    description=(
        "Hijacks the top-right corner on the home screen to launch you straight into CarPlay or Android Auto. Requires the 'Car Auto' patch."
    ),
    default=True,
    depends=("autokit",),
    reboot=True,
    actions=(
        PatchSwf(file="/8inchSkins/Ford/Sync/Apps/Home/Nav/NavSmartCorner.swf",
                 patch="nav_corner/NavSmartCorner.swf",
                 original_crc=0x1fec4270,
                 fallback_crc=0x5a0b2443),
    ),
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
        AppEntry(name="Reboot", plugin="RebootPlugin", icon="Reboot.png", index=-1),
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
        AppEntry(name="Total Commander", plugin="ExplorerPlugin",
                 icon="Explorer.png", index=-1),
    ),
))


# --- optional add-ons ---------------------------------------------------

debug_logging = register(Unit(
    name="debug_logging",
    title="AutoKit debug logging ON",
    description=(
        "Enables debugging for AutoKit, which writes akdebug.log "
        "to this USB stick (and its internal folder) on each run."
    ),
    default=False,
    depends=("autokit",),
    reboot=False,
    actions=(
        Copy(src="debug_logging/", dst="/"),
    ),
))


dev_mode = register(Unit(
    name="dev_mode",
    title="Engineering Mode",
    description=(
        "Unlocks the hidden Engineering Developer Mode button in the dealer test "
        "menu (hold Seek>> + Eject for 5 seconds)."
    ),
    default=False,
    reboot=True,
    actions=(
        Registry(key=r"SOFTWARE\Ford\DataManager\gns\EngineeringMode",
                 name="Enabled", value=1),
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


revert = register(Unit(
    name="revert",
    title="Revert stock Ford HMI SWFs (undo 911 off / Nav corner)",
    description=(
        "Restores every stock Ford HMI SWF the HMI-patch units replaced, "
        "from backups on the car."
    ),
    default=False,
    reboot=True,
    actions=(RevertAll(),),
))


ALL = (
    base_apps_list,
    autokit,
    no911_assist,
    nav_corner_carauto,
    reboot_icon,
    total_commander,
    debug_logging,
    dev_mode,
    tweak_indexer_prio,
    tweak_no_video_index,
    tweak_no_bt_index,
    tweak_voice_recog_idle,
    tweak_hmi_watchdog_10min,
    revert,
)
