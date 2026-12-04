#!/bin/sh
# Rebuilds every CE binary, runs every patch script
# Needs cegcc's arm-mingw32ce-* on PATH (or its bin dir in $CEGCC_BIN) and Python 3 with Pillow + pefile

set -e
cd "$(dirname "$0")"
if [ -n "$CEGCC_BIN" ]; then
    export PATH="$CEGCC_BIN:$PATH"
fi

AKT=sources/autokit-turbo
VEN=vendor
APPS=apps

echo "==== payloads (boot_shim, chooser, sync2hacks_svc) ===="
bash payloads/boot_shim/build.sh
bash payloads/chooser/build.sh
bash payloads/sync2hacks_svc/build.sh

echo "==== autokit-turbo C sources ===="
for d in akboost akbtn akstart akvideo pixelgate akpre akdebug akdiag boxusb_proxy; do
    [ -f $AKT/$d/build.sh ] && bash $AKT/$d/build.sh
done

echo "==== stage-1 installer ===="
[ -f payloads/installer/stock/Installer.xml.bak ] && python3 payloads/installer/patch.py

echo "==== laying out apps/ ===="
rm -rf $APPS
mkdir -p $APPS

# Base
mkdir -p $APPS/base_apps_list/8inchSkins/Ford/Sync/Apps/Info/SyncApps
mkdir -p $APPS/base_apps_list/SyncExtendedPack/Apps/Tools
cp $VEN/skins/8inchSkins/Ford/Sync/Apps/Info/SyncApps/SyncApps.swf \
   $APPS/base_apps_list/8inchSkins/Ford/Sync/Apps/Info/SyncApps/
cp $VEN/syncextpack/Apps/Tools/SyncAppsRunner.exe \
   $APPS/base_apps_list/SyncExtendedPack/Apps/Tools/

# AutoKit 
AT=$APPS/autokit/SyncExtendedPack/Apps/Media/AutoKit
EC=$APPS/autokit/SyncExtendedPack/Apps/Media/EasyConnected
mkdir -p "$AT" "$EC" $APPS/autokit/windows
mkdir -p $APPS/autokit/8inchSkins/Ford/Sync/Apps/Info/SyncApps/Icons

cp $VEN/autokit-stock/libBoxUSB.dll "$AT"/libBoxUSB_real.dll
cp $VEN/autokit-stock/pixel_neon.dll "$AT"/
cp $VEN/autokit-stock/screenconfig    "$AT"/
cp $VEN/syncextpack/windows/MirrorLinkPlugin.dll $APPS/autokit/windows/

cp $AKT/akboost/akboost.dll        "$AT"/
cp $AKT/akbtn/akbtn.dll            "$AT"/
cp $AKT/akstart/akstart.exe        "$AT"/
cp $AKT/akvideo/avcodec-56.dll     "$AT"/
cp $AKT/akvideo/avformat-56.dll    "$AT"/
cp $AKT/akvideo/avutil-54.dll      "$AT"/
cp $AKT/pixelgate/pixel.dll        "$AT"/
cp $AKT/akpre/akpre.exe            "$AT"/
cp $AKT/akdebug/akdebug.exe        "$AT"/
cp $AKT/akdiag/akdiag.dll          "$AT"/
cp $AKT/boxusb_proxy/libBoxUSB.dll "$AT"/
cp $AKT/akstart/akstart.exe        "$EC"/easyconnected.exe

echo "==== patching autokit stock binaries ===="
python3 $AKT/patch/patch_autokit.py $VEN/autokit-stock/AutoKit.exe     "$AT"/AutoKit.exe
python3 $AKT/patch/patch_uigear.py  $VEN/autokit-stock/Uigeardll2.dll  "$AT"/Uigeardll2.dll
python3 $AKT/patch/patch_lang.py    $VEN/autokit-stock/lang.zip        "$AT"/lang.zip
python3 $AKT/patch/patch_script.py  $VEN/autokit-stock/TerminalX11.script "$AT"/TerminalX11.script

echo "==== rendering design assets + packing rc.dll ===="
UI_OUT=$(mktemp -d)
SYNC2_FONT=$(pwd)/$VEN/fonts/HelveticaNeueLTStd-Md.ttf \
SYNC2_THEME=$(pwd)/$VEN/skins/8inchSkins/Ford/Sync/Themes/green.bmp \
python3 $AKT/patch/ui_design.py --no-mockups --out "$UI_OUT"
python3 $AKT/patch/rcpack.py $VEN/autokit-stock "$UI_OUT/assets" "$AT"
rm -rf "$UI_OUT"
cp $VEN/syncextpack/Icons/AutoKit.png \
   $APPS/autokit/8inchSkins/Ford/Sync/Apps/Info/SyncApps/Icons/

# 911 Assist patches
echo "==== patching 911 Assist SWFs ===="
NO911_OUT=$(mktemp -d)
NO911=sources/no911_assist/patch
python3 $NO911/patch_911.py $VEN/skins/8inchSkins "$NO911_OUT"
PYTHONPATH=$NO911 python3 $NO911/patch_911b.py $VEN/skins/8inchSkins "$NO911_OUT"
mkdir -p $APPS/no911_assist
cp "$NO911_OUT"/Ford/Sync/Apps/EmergencyAssist/EmergencyAssist.swf   $APPS/no911_assist/
cp "$NO911_OUT"/Ford/Sync/Apps/Phone/PhoneConsoleObject.swf          $APPS/no911_assist/
cp "$NO911_OUT"/Ford/Sync/Apps/Phone/PhoneSmartCorner.swf            $APPS/no911_assist/
cp "$NO911_OUT"/Ford/Sync/Apps/Phone/Phone.swf                       $APPS/no911_assist/Ford_Phone.swf
cp "$NO911_OUT"/Lincoln/Sync/Apps/Phone/Phone.swf                    $APPS/no911_assist/Lincoln_Phone.swf
rm -rf "$NO911_OUT"

# AutoKit nav corner
echo "==== patching NavSmartCorner.swf ===="
mkdir -p $APPS/nav_corner
python3 sources/nav_corner/patch/patch_navcorner.py \
    $VEN/skins/8inchSkins/Ford/Sync/Apps/Nav/NavSmartCorner.swf \
    $APPS/nav_corner/NavSmartCorner.swf

# Reboot app
mkdir -p $APPS/reboot/windows $APPS/reboot/8inchSkins/Ford/Sync/Apps/Info/SyncApps/Icons
cp $VEN/syncextpack/windows/RebootPlugin.dll $APPS/reboot/windows/
cp $VEN/syncextpack/Icons/Reboot.png $APPS/reboot/8inchSkins/Ford/Sync/Apps/Info/SyncApps/Icons/

# TC
mkdir -p $APPS/total_commander/SyncExtendedPack/Apps/Tools \
         $APPS/total_commander/windows \
         $APPS/total_commander/8inchSkins/Ford/Sync/Apps/Info/SyncApps/Icons
cp $VEN/syncextpack/Apps/Tools/explorer.exe $APPS/total_commander/SyncExtendedPack/Apps/Tools/
cp $VEN/syncextpack/windows/ExplorerPlugin.dll $APPS/total_commander/windows/
cp $VEN/syncextpack/Icons/Explorer.png $APPS/total_commander/8inchSkins/Ford/Sync/Apps/Info/SyncApps/Icons/

# Debug logging for AutoKit
mkdir -p $APPS/debug_logging/SyncExtendedPack/Apps/Media/AutoKit
cp $AKT/akdebug/akdebug.exe $APPS/debug_logging/SyncExtendedPack/Apps/Media/AutoKit/AutoKit.exe
cp "$AT"/AutoKit.exe        $APPS/debug_logging/SyncExtendedPack/Apps/Media/AutoKit/AutoKit_real.exe

echo
echo "apps/ is ready. Now:  python sync2hacks.py build"
