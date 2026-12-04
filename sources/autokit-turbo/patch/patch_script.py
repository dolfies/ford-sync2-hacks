"""Generates AutoKit's UI layout (TerminalX11.script) in the SYNC 2
style (ui_design.py holds the look, assets and mockups).

Layout:
- Header (64 px + 3 px green accent): "Car Auto", back arrow at the top left
  (the stock Quit button, exitlog), the clock at the top right.
- Footer: Settings on the left (a second CBoxLogicEntSettingBtnOn), Auto on
  the right (the stock hidden auto-connect button CAutoConnectBtn of the
  wireless page).
- Settings is a full-screen panel (Settings / Done open and close it);
  versions are only there (adapter row). The stock pull-down strip of the
  closed panel is a blank transparent row.
- The connecting page is the stock one (all black, no header).
- Globe, Detect USB, volume, image quality, connection mode and box mic
  controls stay hidden. The anti-black-screen toggle is the adapter log
  switch.
- The USB adapter is called "Carlinkit" (the app / screens are "Car Auto").

Usage: python patch_script.py <stock TerminalX11.script> <output>
"""
import sys
import zlib

import ui_design as u

STOCK_SIZE = 8437
STOCK_CRC = 0x695A69CB

C, L = '1|4', '4'   # txtpos: centred / left, vertically centred
IMG = '\\CarAuto\\'
T_APP, T_SETTINGS, T_WAITING, T_UNSUPPORTED, T_ADAPTER, T_ADAPTER_LOG = 14201, 14202, 14203, 14204, 14205, 14206
STRIP = 47         # closed settings panel: the part AutoKit leaves on screen


def rgb(c):
    return '<0x%02X,0x%02X,0x%02X>' % c


def fill(name, x, y, cx, cy, c, z=0):
    return '[::%s(CColorbutton)]color=%s;desx=%s;desy=%s;cx=%s;cy=%s;z=%d;[/]' % (name, rgb(c), x, y, cx, cy, z)


def image(name, bmp, x, y, z=0):
    return '[::%s(CBmpbutton)]bmp=%s%s;desx=%s;desy=%s;z=%d;[/]' % (name, IMG, bmp, x, y, z)


def text(x, y, cx, cy, size, c, pos, z, body, name='s'):
    return '[::%s(CTxt)]txtcolor=%s;desx=%s;desy=%s;cx=%s;cy=%s;txtsize=%d;bold=1;txtpos=%s;z=%d;%s[/]' % (
        name, rgb(c), x, y, cx, cy, size, pos, z, body)


def title(langid, z=12, y=0):
    # centred between the back arrow and the clock
    return text(u.CLOCK_W, y, u.W - 2 * u.CLOCK_W, u.HDR_H, 28, u.WHITE, C, z, 'langid=%d;' % langid, name='title')


def status(msg, hints, color=u.WHITE, icon=None, z=5):
    out = [image('icon', icon, '(full-%d)/2' % u.ICON, u.ICON_Y, z)] if icon else []
    out.append(text(0, u.MSG_Y, 'full', 40, 30, color, C, z, msg, name='msg'))
    for i, h in enumerate(hints):
        out.append(text(0, u.HINT_Y + 30 * i, 'full', 30, 22, u.HINT, C, z, h, name='hint%d' % i))
    return out


def toggle(cls, labels, hidden=False):
    return ('[::bkg(%s)]cnt=2;cx=%d;id=x;hide=%d;\r\n'
            '\t\t\t\t\tbkgl=%%Z%%dl.png;bkgm=%%Z%%dm.png;bkgr=%%Z%%dr.png;bmpl=%%Z%%sl.png;bmpm=%%Z%%sm.png;bmpr=%%Z%%sr.png;\r\n'
            '\t\t\t\t\tdesx=full-%d;desy=center;%sz=3;[/]' % (cls, u.TOG_W, int(hidden), 30 + u.TOG_W, labels))


def row(name, cls, inner, hidden=False, height=u.ROW_H, sep=True, bkg=True):
    h = 'descy=0;hide=1;' if hidden else 'descy=%d;' % height
    lines = ['[:%s(%s)]parent=SettingWnd;descx=full;%sz=1;[/]' % (name, cls, h)]
    if bkg and not hidden:
        lines.append('\t' + fill('rowbkg', 0, 0, 'full', 'full', u.PANEL, 1))
    lines += ['\t' + x for x in inner]
    if sep and not hidden:
        lines.append('\t' + fill('sep', 0, height - 1, 'full', 1, u.BAR_LINE, 2))
    return lines


def label(body):
    return text(30, 0, 'full/2', 'full', 22, u.WHITE, L, 3, body, name='label')


def build():
    by = u.BTN_Y
    out = [
        '#A=%s; //APP RESOURCE: Car Auto images (rc.dll pack, rcpack.py)' % IMG,
        '#Z=%s;' % IMG,
        '#K=\\kewei\\common\\;',
        '#J=%s;' % IMG,
        'uipath="";',
        '[APP(CWndManage)]animate=0;[/]',
        '',
        '[APP:AutoPlay(CBox_MainWnd)]classname=AutoPlay;descx=full;descy=full;z-order=TOP;[/]',
        '\t[::bkg(CColorbutton)]color=<0,0,0>;cx=full;cy=full;[/]',
        # glow band, header and footer behind every page (pages are transparent)
        # (z above the z=0 black fill, else they are drawn under it)
        '\t' + image('glow', 'glow.png', 0, u.GLOW_Y, 1),
        '\t' + image('hdr', 'hdr.png', 0, 0, 1),
        '\t' + fill('accent', 0, u.HDR_H, 'full', u.ACCENT_H, u.GREEN, 1),
        '\t' + image('ftr', 'ftr.png', 0, u.FTR_Y, 1),
        '\t' + fill('ftrline', 0, u.FTR_Y, 'full', 1, u.BAR_LINE, 2),
        '\t[::bkg(CVolumeWarningTxt)]cx=full;cy=50;z=100;desy=full-50;txt="";[/]',
        '\t[:CheckEnvWnd(CLogic_Box_PageWnd)]parent=AutoPlay;descx=full;descy=full;z=1;page=1;[/]',
        '\t\t' + title(T_APP),
    ]
    out += ['\t\t' + x for x in status('langid=14091;', [], icon='icon_adapter.png')]
    out += [
        '\t[:UpdateWnd(CLogic_Box_PageWnd)]parent=AutoPlay;descx=full;descy=full;z=1;page=5;[/]',
        '\t\t' + title(T_APP),
        '\t\t' + image('icon', 'icon_adapter.png', '(full-%d)/2' % u.ICON, u.ICON_Y, 5),
        '\t\t' + text(0, u.MSG_Y, 'full', 40, 30, u.WHITE, C, 5, 'langid=14123;', name='updatewords'),
        '',
        '\t[App:IdleWnd(CLogic_Box_PageWnd)]parent=AutoPlay;descx=full;descy=full;z=1;page=2;[/]',
        '\t\t' + title(T_APP),
        # globe: AutoKit's code re-shows it, so it is also off-screen
        '\t\t[::s(CBoxLogicLangBtn)]id=x;hide=1;desx=2000;desy=2000;bmp=%A%lang.png;[/]',
        # back arrow = the stock Quit button (bound by name); arrow in the image
        '\t\t[::exitlog(CTxtButton)]bpushup=1;bmp=%%A%%quitbkg.png;desx=0;desy=0;cx=%d;cy=%d;z=8;[/]'
        % (u.BACK_W, u.HDR_H),
        # footer Settings: label in the image
        '\t\t[::s(CBoxLogicEntSettingBtnOn)]id=x;desx=%d;desy=%d;cx=%d;cy=%d;bmp=%%A%%btn_settings.png;z=9;[/]'
        % (u.SET_BTN_X, by, u.BTN_W, u.BTN_H),
        '',
        '\t\t[:InstWnd0(CLogic_Box_InstWnd)]parent=IdleWnd;descx=full;descy=full;z=1;words=0;[/]',
        '\t\t\t[:InstWnd0_0(CLogic_Box_InstWnd1st)]parent=InstWnd0;descx=full;descy=full;z=1;[/]',
        '\t\t\t\t[::doUSBcheck(CTxtButton)]hide=1;txtcolor=<0x00,0xA3,0xD8>;bpushup=1;cx=1;cy=1;desx=2000;desy=2000;txtpos=0;txtsize=24;bold=1;langid=14106;[/]',
    ]
    out += ['\t\t\t\t' + x for x in status('langid=14094;', ['langid=14095;'], icon='icon_adapter.png')]
    out += [
        '\t\t\t[:InstWnd0_1(CLogic_Box_InstWnd1st)]parent=InstWnd0;descx=full;descy=full;z=1;[/]',
        '\t\t\t\t[::doQuitUSBcheck(CColorbutton)]color=<0,0,0>;alpha=10;cx=full;desy=(full-100)/2;cy=100;[/]',
        '\t\t\t\t[::s(CLogic_Box_UsbCheck_tiptxt)]txtcolor=%s;cx=full;cy=40;desy=%d;txtpos=1|4;txtsize=30;bold=1;z=5;[/]'
        % (rgb(u.WHITE), u.MSG_Y),
        '\t\t\t\t[::s(CUSBCheckOK)]bmp=%%A%%check.png;desx=center;desy=%d;z=5;[/]' % (u.HINT_Y + 10),
        '',
        '\t\t[:InstWnd1(CLogic_Box_InstWnd)]parent=IdleWnd;descx=full;descy=full;z=1;words=1;[/]',
    ]
    out += ['\t\t\t' + x for x in status('langid=14096;', ['langid=14097;'], icon='icon_phone.png')]
    out += ['\t\t[:InstWnd2(CLogic_Box_InstWnd)]parent=IdleWnd;descx=full;descy=full;z=1;words=2;[/]']
    out += ['\t\t\t' + x for x in status('langid=14100;', ['langid=%d;' % T_UNSUPPORTED], color=u.RED,
                                         icon='icon_adapter.png')]
    out += [
        '\t\t[:InstWnd3(CLogic_Box_InstWnd)]parent=IdleWnd;descx=full;descy=full;z=1;words=3;[/]',
        # Auto: the stock auto-connect button, label in the image
        '\t\t\t[::s(CAutoConnectBtn)]bpushup=1;bmp=%%A%%btn_auto.png;cx=%d;cy=%d;desx=%d;desy=%d;id=x;z=9;[/]'
        % (u.BTN_W, u.BTN_H, u.AUTO_BTN_X, by),
        '\t\t\t' + image('icon', 'icon_phone.png', '(full-%d)/2' % u.ICON, u.ICON_Y, 5),
        '\t\t\t' + text(0, u.MSG_Y, 'full', 40, 30, u.WHITE, C, 5, 'langid=%d;' % T_WAITING, name='msg'),
        '\t\t\t[::s(CBoxBluetoothNameTips)]txtcolor=%s;cx=full;cy=30;desy=%d;txtpos=1|4;txtsize=22;bold=1;langid=14121;z=5;[/]'
        % (rgb(u.HINT), u.HINT_Y),
        '\t\t\t' + text(0, u.HINT_Y + 30, 'full', 30, 22, u.HINT, C, 5, 'langid=14122;', name='hint1'),
        '',
        # settings panel: a full-screen page that slides down over the idle
        # page; Settings opens it, Done closes it. Closed, AutoKit leaves its
        # bottom STRIP px on screen (the stock pull-down handle), so the panel
        # background is invisible, each row paints its own, and the panel ends
        # with a blank STRIP px row: transparent when closed, below the screen
        # when open.
        '\t\t[:SettingWnd(CLogic_Box_SettingWnd)]parent=IdleWnd;descx=full;descy=0;desy=-1000;z=10;[/]',
        '\t\t\t[::bkg(CLogic_Box_SettingWndbkg)]color=<0,0,0>;alpha=0;cx=full;cy=full;[/]',
    ]
    s = []
    s += row('SettingWndH', 'CLogic_Box_SettingWndLine', [
        image('hdr', 'hdr.png', 0, 0, 2),
        fill('accent', 0, u.HDR_H, 'full', u.ACCENT_H, u.GREEN, 2),
        title(T_SETTINGS, 4),
        # Done at the top left (SYNC's back position); the top right is the clock's
        '[::s(CBoxLogicEntSettingBtnOff)]id=x;desx=16;desy=%d;cx=%d;cy=40;bmp=%%A%%btn_done.png;z=9;[/]'
        % ((u.HDR_H - 40) // 2, u.DONE_W),
    ], height=u.HDR_H + u.ACCENT_H, sep=False)
    s += row('SettingWnd0', 'CLogic_Box_SettingWndLine', [
        label('langid=%d;' % T_ADAPTER),
        '[::s(CBoxMachineInfoTxt)]txtcolor=%s;desx=2000;desy=4;cx=full/2-30;cy=19;txtsize=16;bold=1;txtpos=2|4;z=3;hide=1;[/]' % rgb(u.DIM),
        '[::s(CBoxBoxSoftVersion)]txtcolor=%s;desx=2000;desy=23;cx=full/2-30;cy=19;txtsize=16;txtpos=2|4;z=3;hide=1;[/]' % rgb(u.DIM),
        '[::s(CBoxAppSoftVersion)]txtcolor=%s;desx=2000;desy=42;cx=full/2-30;cy=19;txtsize=16;txtpos=2|4;z=3;hide=1;[/]' % rgb(u.DIM),
    ])
    s += row('SettingWnd1', 'CLogic_Box_SettingWndLine', [
        '[::s(CBoxDispStuckWarnTxt)]txtcolor=<0xd8,0x6c,0x00>;cx=0;cy=0;desy=center;langid=14099;hide=1;[/]',
        '[::s(CBoxDecodeTogglerTxt)]txtcolor=<0xff,0xff,0xff>;cx=0;cy=0;txtsize=22;langid=14107;hide=1;[/]',
        toggle('CBoxDecodeToggler', 'txt="SLOW";txt="FAST";', hidden=True),
    ], hidden=True)
    s += row('SettingWnd2', 'CLogic_Box_SettingWndLine', [
        '[::s(CTxt)]cx=0;cy=0;langid=14101;hide=1;[/]',
        '[::s(CBoxVolumeSubBtn)]id=x;hide=1;abmp=%J%Minus.png;bmp=%J%eqslid.png;bpushup=1;desx=2000;desy=center;z=3;[/]',
        '[::s(CCurVolumeTxt)]hide=1;cx=0;cy=0;txt="0";[/]',
        '[::s(CBoxVolumeAddBtn)]id=x;hide=1;abmp=%J%Add.png;bmp=%J%eqslid.png;bpushup=1;desx=2000;desy=center;z=3;[/]',
    ], hidden=True)
    # the stock anti-black-screen toggle only flips the HaveBackCarBug file,
    # which libBoxUSB reads as the adapter log switch (boxusb_proxy/dongle.c)
    s += row('SettingWnd3', 'CLogic_Box_SettingWndLine', [
        label('langid=%d;' % T_ADAPTER_LOG),
        toggle('CBackCarbugToggler', 'txt="OFF";txt="ON";'),
    ])
    s += row('SettingWnd6', 'CLogic_Box_SettingWndLine', [
        label('langid=14112;'),
        toggle('CChargeModeToggler', 'langid=14113;langid=14114;'),
    ])
    s += row('SettingWnd7', 'CLogic_Box_ConnectModeSettingWnd', [
        label('langid=14116;'),
        toggle('CConnectModeToggler', 'langid=14117;langid=14118;'),
    ], hidden=True)
    s += row('SettingWnd4', 'CLogic_Box_MicSettingWnd', [
        label('langid=14105;'),
        toggle('CBoxMicToggler', 'txt="OFF";txt="ON";'),
    ], hidden=True)
    # rest of the screen, with the footer bar
    used = u.HDR_H + u.ACCENT_H + 3 * u.ROW_H
    s += row('SettingWndF', 'CLogic_Box_SettingWndLine', [
        image('ftr', 'ftr.png', 0, u.FTR_Y - used, 2),
        fill('ftrline', 0, u.FTR_Y - used, 'full', 1, u.BAR_LINE, 3),
    ], height=u.H - used, sep=False)
    # the closed strip; holds the stock pull-down handle / close trigger
    # (AutoKit binds them), blank
    s += row('SettingWnd5', 'CLogic_Box_SettingWndLine', [
        '[::s(CBoxLogicEntSettingBtnOn)]id=x;desx=center;desy=down;bmp=%A%settingOnTriger.png;[/]',
        '[::s(CBoxLogicEntSettingBtnOff)]id=x;desx=center;desy=down;bmp=%A%settingOffTriger.png;[/]',
    ], height=STRIP, sep=False, bkg=False)
    out += ['\t\t\t' + x for x in s]
    out += [
        '',
        # connecting: the stock page as it was (all black, "Connecting...", the
        # spinner, the green tip); its black fill hides the main-window header
        '\t[App:WaitWnd(CLogic_Box_PageWnd)]parent=AutoPlay;descx=full;descy=full;z=1;page=3;[/]',
        '\t\t' + fill('waitbkg', 0, 0, 'full', 'full', (0, 0, 0), 1),
        '\t\t[::wait(BoxWaitAnimate)]desx=center;cy=full;desy=center;bmp=%K%loadsmall.png;z=2;hide=1;[/]',
        '\t\t[::s(CTxt)]txtcolor=<0xff,0xff,0xff>;cx=full;cy=50;desy=80;txtpos=1|4;txtsize=48;bold=1;z=3;langid=14017;[/]',
        '\t\t[::s(CWirelessConnectTips)]txtcolor=<0x00,0xAA,0x00>;cx=full;desx=center;desy=350*CYPARENT/420;txtsize=24;txtpos=1|4;bold=1;z=20;[/]',
        '\t[App:WorkWnd(CLogic_Box_PageWnd)]parent=AutoPlay;descx=full;descy=full;z=8;page=4;[/]',
        '\t\t[::bkg(CLogic_BoxTouch)]id=x;color=<0,0,0>;cx=full;cy=full;[/]',
        '',
    ]
    return '\r\n'.join(out)


def main():
    src, dst = sys.argv[1], sys.argv[2]
    s = open(src, 'rb').read()
    if len(s) != STOCK_SIZE or zlib.crc32(s) != STOCK_CRC:
        sys.exit('not the expected stock TerminalX11.script (size %d crc %08x)' % (len(s), zlib.crc32(s)))
    out = build().encode('gbk')
    open(dst, 'wb').write(out)
    print('%s: %d bytes, crc %08x' % (dst, len(out), zlib.crc32(out)))


if __name__ == '__main__':
    main()
