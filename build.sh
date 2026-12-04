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

echo "==== payloads (boot_shim, chooser, apply, sync2hacks_svc) ===="
bash payloads/boot_shim/build.sh
bash payloads/chooser/build.sh
bash payloads/apply/build.sh
bash payloads/sync2hacks_svc/build.sh

echo "==== AppRunner + tile plugins ===="
bash sources/base_apps_list/runner/build.sh
bash sources/base_apps_list/plugin/build.sh
bash sources/install_entry/build.sh
PLUG=sources/base_apps_list/plugin

echo "==== autokit-turbo C sources ===="
for d in akboost akbtn akstart akvideo pixelgate akpre akdebug akdiag boxusb_proxy; do
    [ -f $AKT/$d/build.sh ] && bash $AKT/$d/build.sh
done

echo "==== laying out apps/ ===="
rm -rf $APPS
mkdir -p $APPS
CAR=Sync2Hacks  # src/sync2hacks/carpaths.py

# icon <unit> <vendor/icons png> <car name>: tile icon in both skins
icon() {
    for s in Ford Lincoln; do
        d=$APPS/$1/8inchSkins/$s/Sync/Apps/Info/SyncApps/Sync2Hacks
        mkdir -p $d
        cp $VEN/icons/$2 $d/$3
    done
}

# Base: runner + Apps page patch
mkdir -p $APPS/base_apps_list/root/$CAR
cp sources/base_apps_list/runner/AppRunner.exe $APPS/base_apps_list/root/$CAR/
python3 sources/base_apps_list/patch/patch_syncapps.py \
    $VEN/skins/8inchSkins/Ford/Sync/Apps/Info/SyncApps/SyncApps.swf \
    $APPS/base_apps_list/SyncApps.swf

# AutoKit
AKR=$APPS/autokit
AT=$AKR/$CAR/AutoKit
mkdir -p "$AT" $AKR/windows

cp $VEN/autokit-stock/libBoxUSB.dll "$AT"/libBoxUSB_real.dll
cp $VEN/autokit-stock/pixel_neon.dll "$AT"/
cp $VEN/autokit-stock/screenconfig   "$AT"/
cp $PLUG/S2HCarAuto.dll              $AKR/windows/

for f in PALinterface2.dll Thread2.dll Communicatedll2.dll PAL2.dll libFreetypeFont2.dll \
         d0.dll ceusbbox.dll ceusbkwrapper.dll box.reg lang useboxmic carkit.ver; do
    cp $VEN/autokit-stock/$f "$AT"/
done

cp $AKT/akboost/akboost.dll        "$AT"/
cp $AKT/akbtn/akbtn.dll            "$AT"/
cp $AKT/akstart/akstart.exe        "$AT"/
cp $AKT/akvideo/avcodec-56.dll     "$AT"/
cp $AKT/akvideo/avformat-56.dll    "$AT"/
cp $AKT/akvideo/avutil-54.dll      "$AT"/
cp $AKT/pixelgate/pixel.dll        "$AT"/
cp $AKT/akpre/akpre.exe            "$AT"/
cp $AKT/boxusb_proxy/libBoxUSB.dll "$AT"/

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
icon autokit AutoKit.png S2HCarAuto.png

# 911 Assist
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

# StateManager fixes
echo "==== patching SMService.dll ===="
mkdir -p $APPS/door_image_fix
python3 sources/door_image_fix/patch/patch_smservice.py \
    $VEN/imgfs/SMService.dll $APPS/door_image_fix/SMService.dll

# Phone DND persistence
echo "==== patching AppConsole.swf ===="
python3 sources/phone_dnd/patch/patch_dnd.py $VEN/skins/8inchSkins $APPS/phone_dnd

# Reboot app
mkdir -p $APPS/reboot/windows
cp $PLUG/S2HReboot.dll $APPS/reboot/windows/
icon reboot Reboot.png S2HReboot.png

# Total Commander
mkdir -p $APPS/total_commander/$CAR/TotalCommander $APPS/total_commander/windows
cp $VEN/totalcommander/TotalCmd.exe $VEN/totalcommander/*.tfx $APPS/total_commander/$CAR/TotalCommander/
cp $PLUG/S2HTotalCmd.dll $APPS/total_commander/windows/
icon total_commander Explorer.png S2HTotalCmd.png

# Install tile -> the stick's installer
mkdir -p $APPS/install_entry/windows
cp sources/install_entry/S2HInstall.dll $APPS/install_entry/windows/

# Debug logging for AutoKit
DL=$APPS/debug_logging/$CAR/AutoKit
mkdir -p $DL
cp $AKT/akdebug/akdebug.exe $DL/AutoKit.exe
cp "$AT"/AutoKit.exe        $DL/AutoKit_real.exe
cp $AKT/akdiag/akdiag.dll   $DL/

# Ford's animations and door image on black (animations.py BLACK)
cp -r $VEN/animations/ford_black $APPS/anim_ford_black

# Stock copies for files a car can lack a stock backup of (builtin.py STOCK_FILES);
# everything else is restored from the car's own backup
for f in Ford/Sync/Apps/Menu/Display/WallpaperEditor/AddPhotos/AddPhotos.swf \
         Ford/Sync/Apps/Info/SyncApps/SyncApps.swf \
         Lincoln/Sync/Apps/Home/Wallpapers/Logo.JPG; do
    mkdir -p "$(dirname $APPS/uninstall/8inchSkins/$f)"
    cp $VEN/skins/8inchSkins/$f $APPS/uninstall/8inchSkins/$f
done

echo
echo "apps/ is ready. Now:  python sync2hacks.py build"
