"""MyFord Touch style for AutoKit: shared layout, the image assets, and mockups.

Usage: python ui_design.py [--no-mockups] [--out <dir>]
         (writes <dir>/assets/*.png and, unless --no-mockups, <dir>/mockups/final_*.png)

Env vars:
  SYNC2_FONT   path to HelveticaNeueLTStd-Md.ttf (default: ../../../syncimg/.../raw/*.ttf)
  SYNC2_THEME  path to green.bmp (default: ../../../syncimg/.../Themes/green.bmp)
"""
import os
import sys
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SYNC = os.path.join(os.path.dirname(ROOT), 'syncimg', 'extracted')
_default_out = os.path.join(ROOT, 'dist', 'ui')
OUT_ROOT = _default_out  # overridden by --out
ASSETS = os.path.join(OUT_ROOT, 'assets')
MOCKUPS = os.path.join(OUT_ROOT, 'mockups')
W, H = 800, 480

HN_MD = os.environ.get('SYNC2_FONT',
    os.path.join(SYNC, 'imgfs', 'raw', 'HelveticaNeueLTStd-Md.ttf'))
THEME_GREEN = os.environ.get('SYNC2_THEME',
    os.path.join(SYNC, 'fs0', '8inchSkins', 'Ford', 'Sync', 'Themes', 'green.bmp'))

# Colours: SYNC 2 Theme.XML Nav green, SYNC-like greys
GREEN = (0x45, 0xA1, 0x80)
GREEN_DARK = (0x2E, 0x72, 0x5A)
BAR = (0x22, 0x24, 0x26)          # header / footer fill
BAR_LINE = (0x3A, 0x3D, 0x40)     # separators
BTN = (0x3A, 0x3C, 0x3F)          # neutral button fill
WHITE = (0xFF, 0xFF, 0xFF)
HINT = (0xB4, 0xB4, 0xB4)
DIM = (0x8C, 0x8C, 0x8C)
RED = (0xE0, 0x40, 0x40)
PANEL = (0x1A, 0x1B, 0x1D)        # settings panel background

# Layout
HDR_H = 64            # header bar
ACCENT_H = 3          # green line under the header
FTR_Y = 416           # footer bar top
FTR_H = H - FTR_Y
BACK_W = 72           # back arrow area, top left
BTN_W, BTN_H = 200, 48
BTN_Y = FTR_Y + (FTR_H - BTN_H) // 2
SET_BTN_X = 24                    # footer: Settings (left)
AUTO_BTN_X = W - 24 - BTN_W       # footer: Auto (right)
GLOW_Y = HDR_H + ACCENT_H         # green band starts right under the header's accent line
ICON = 96
ICON_Y = 120
MSG_Y = 236                       # main status line
HINT_Y = 284                      # hint line(s)
ROW_H = 64                        # settings rows
TOG_W, TOG_H = 220, 44            # settings toggles
DONE_W = 140
CLOCK_W = 120                     # akboost clock.c: 120x64 at the top right

TITLE = 'Car Auto'
SETTINGS_TITLE = 'Car Auto Settings'


def font(size):
    return ImageFont.truetype(HN_MD, size)


def vgrad(size, top, bottom):
    w, h = size
    im = Image.new('RGBA', size)
    d = ImageDraw.Draw(im)
    for y in range(h):
        t = y / max(1, h - 1)
        d.line([(0, y), (w, y)], fill=tuple(int(top[i] + (bottom[i] - top[i]) * t) for i in range(3)) + (255,))
    return im


def button(size, top, bottom, border, label=None, radius=8):
    """SYNC-style button: vertical gradient, 1 px border, rounded corners."""
    w, h = size
    g = vgrad(size, top, bottom)
    mask = Image.new('L', size, 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, w - 1, h - 1], radius, fill=255)
    im = Image.new('RGBA', size, (0, 0, 0, 0))
    im.paste(g, (0, 0), mask)
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([0, 0, w - 1, h - 1], radius, outline=border + (255,), width=1)
    d.line([(radius, 1), (w - radius, 1)], fill=(255, 255, 255, 60))  # top highlight
    if label:
        f = font(22)
        tw = d.textlength(label, font=f)
        d.text(((w - tw) / 2, (h - 22) / 2 - 2), label, font=f, fill=WHITE)
    return im


def grey_button(size, label=None):
    return button(size, (0x55, 0x58, 0x5C), (0x2C, 0x2E, 0x31), (0x6E, 0x72, 0x76), label)


def green_button(size, label=None):
    return button(size, (0x5C, 0xB8, 0x95), (0x2E, 0x72, 0x5A), (0x6F, 0xC9, 0xA6), label)


def icon_phone():
    im = Image.new('RGBA', (ICON, ICON), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([22, 8, 58, 88], 7, outline=WHITE + (255,), width=3)
    d.line([(34, 78), (46, 78)], fill=WHITE + (255,), width=3)
    for i, r in enumerate((12, 20, 28)):
        d.arc([60 - r, 46 - r, 60 + r, 46 + r], -45, 45, fill=GREEN + (255,), width=3)
    return im


def icon_adapter():
    im = Image.new('RGBA', (ICON, ICON), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([14, 30, 70, 66], 6, outline=WHITE + (255,), width=3)
    d.rectangle([70, 42, 86, 54], outline=GREEN + (255,), width=3)
    d.line([(26, 48), (58, 48)], fill=GREEN + (255,), width=3)
    return im


def icon_check():
    im = Image.new('RGBA', (48, 48), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    d.ellipse([2, 2, 45, 45], outline=GREEN + (255,), width=3)
    d.line([(13, 24), (21, 32), (35, 15)], fill=GREEN + (255,), width=4)
    return im


def toggle_slices(selected):
    """3-slice toggle segment (left cap, middle, right cap), TOG_H high."""
    if selected:
        top, bot, border = (0x5C, 0xB8, 0x95), (0x2E, 0x72, 0x5A), (0x6F, 0xC9, 0xA6)
    else:
        top, bot, border = (0x3A, 0x3C, 0x3F), (0x22, 0x24, 0x26), (0x55, 0x58, 0x5C)
    full = button((60, TOG_H), top, bot, border, radius=8)
    return full.crop((0, 0, 12, TOG_H)), full.crop((12, 0, 48, TOG_H)), full.crop((48, 0, 60, TOG_H))


def glow():
    try:
        g = Image.open(THEME_GREEN).convert('RGB').resize((W, 240))
    except OSError:
        g = vgrad((W, 240), (0, 0, 0), (0x10, 0x2A, 0x20)).convert('RGB')
    return g


def back_arrow():
    im = vgrad((BACK_W, HDR_H), (0x4A, 0x4D, 0x51), (0x1E, 0x20, 0x22))
    d = ImageDraw.Draw(im)
    cx, cy = BACK_W // 2, HDR_H // 2
    d.line([(cx - 14, cy), (cx + 14, cy)], fill=WHITE, width=4)
    d.line([(cx - 14, cy), (cx - 2, cy - 12)], fill=WHITE, width=4)
    d.line([(cx - 14, cy), (cx - 2, cy + 12)], fill=WHITE, width=4)
    d.line([(BACK_W - 1, 0), (BACK_W - 1, HDR_H - 1)], fill=BAR_LINE)
    return im


def blank(size=(2, 2)):
    return Image.new('RGBA', size, (0, 0, 0, 0))


def build_assets():
    os.makedirs(ASSETS, exist_ok=True)
    out = {
        # header / footer gloss over the colour fills
        'hdr.png': vgrad((W, HDR_H), (0x3E, 0x41, 0x45), (0x17, 0x18, 0x1A)),
        'ftr.png': vgrad((W, FTR_H), (0x2C, 0x2E, 0x31), (0x14, 0x15, 0x16)),
        'glow.png': glow(),
        # back arrow cell (drawn: the font has no arrow glyph)
        'quitbkg.png': back_arrow(),
        # footer buttons: labels are in the images (the controls' own text is
        # empty, so Helvetica's metrics can't misplace it)
        'btn_settings.png': grey_button((BTN_W, BTN_H), 'Settings'),
        'btn_auto.png': green_button((BTN_W, BTN_H), 'Auto'),
        'btn_done.png': green_button((DONE_W, 40), 'Done'),
        # the stock pull-down handle / close trigger of the settings panel:
        # invisible (Settings / Done buttons replace them)
        'settingOnTriger.png': blank(),
        'settingOffTriger.png': blank(),
        'lang.png': blank(),
        'check.png': icon_check(),
        'icon_phone.png': icon_phone(),
        'icon_adapter.png': icon_adapter(),
    }
    for sel, names in ((False, ('dl', 'dm', 'dr')), (True, ('sl', 'sm', 'sr'))):
        for n, im in zip(names, toggle_slices(sel)):
            out[n + '.png'] = im
    for name, im in out.items():
        im.save(os.path.join(ASSETS, name))
    return sorted(out)


# ------------------------------------------------------------------ mockups
def _text(d, xy, s, size, fill, w=None, align='l'):
    f = font(size)
    x, y = xy
    if w is not None:
        tw = d.textlength(s, font=f)
        x = x + (w - tw) / 2 if align == 'c' else x + w - tw if align == 'r' else x
    d.text((x, y), s, font=f, fill=fill)


def _clock(d):
    _text(d, (W - 138, 20), '12:34', 24, (0xC8, 0xCA, 0xCC), 120, 'r')  # akboost clock.c


def _chrome(im, title, back=True, glow=True):
    d = ImageDraw.Draw(im)
    if glow:
        im.paste(Image.open(os.path.join(ASSETS, 'glow.png')), (0, GLOW_Y))
    hdr = Image.open(os.path.join(ASSETS, 'hdr.png'))
    im.paste(hdr, (0, 0))
    d.rectangle([0, HDR_H, W, HDR_H + ACCENT_H - 1], fill=GREEN)
    if back:
        im.paste(Image.open(os.path.join(ASSETS, 'quitbkg.png')), (0, 0))
    _text(d, (0, 18), title, 28, WHITE, W, 'c')
    _clock(d)
    im.paste(Image.open(os.path.join(ASSETS, 'ftr.png')), (0, FTR_Y))
    d.line([(0, FTR_Y), (W, FTR_Y)], fill=BAR_LINE)
    return d


def _status(im, d, icon, msg, hints, color=WHITE):
    if icon:
        ic = Image.open(os.path.join(ASSETS, icon))
        im.paste(ic, ((W - ICON) // 2, ICON_Y), ic)
    _text(d, (0, MSG_Y), msg, 30, color, W, 'c')
    for i, h in enumerate(hints):
        _text(d, (0, HINT_Y + i * 30), h, 22, HINT, W, 'c')


def _footer_buttons(im, auto=True):
    b = Image.open(os.path.join(ASSETS, 'btn_settings.png'))
    im.paste(b, (SET_BTN_X, BTN_Y), b)
    if auto:
        a = Image.open(os.path.join(ASSETS, 'btn_auto.png'))
        im.paste(a, (AUTO_BTN_X, BTN_Y), a)


def mockups():
    os.makedirs(MOCKUPS, exist_ok=True)
    base = lambda: Image.new('RGB', (W, H), (0, 0, 0))

    # wireless box, no phone yet (Auto: AutoKit shows it when it applies)
    im = base(); d = _chrome(im, TITLE)
    _status(im, d, 'icon_phone.png', 'Waiting for your phone',
            ['Bluetooth name: AutoKit-xxxx', 'Turn on Bluetooth and Wi-Fi, or connect by USB'])
    _footer_buttons(im)
    im.save(os.path.join(MOCKUPS, 'final_waiting_phone.png'))

    im = base(); d = _chrome(im, TITLE)
    _status(im, d, 'icon_adapter.png', 'Connect the Carlinkit adapter', ['to a USB port'])
    _footer_buttons(im, auto=False)
    im.save(os.path.join(MOCKUPS, 'final_connect_adapter.png'))

    # the stock connecting page: all black, "Connecting..." (48 px at y=80)
    im = base(); d = ImageDraw.Draw(im)
    _text(d, (0, 80), 'Connecting...', 48, WHITE, W, 'c')
    im.save(os.path.join(MOCKUPS, 'final_connecting.png'))

    # settings: a full-screen panel over the idle page
    im = base(); d = _chrome(im, SETTINGS_TITLE, back=False, glow=False)
    d.rectangle([0, HDR_H + ACCENT_H, W, FTR_Y - 1], fill=PANEL)
    done = Image.open(os.path.join(ASSETS, 'btn_done.png'))
    im.paste(done, (16, (HDR_H - 40) // 2), done)
    y = HDR_H + ACCENT_H
    _text(d, (30, y + 20), 'Carlinkit adapter', 22, WHITE)
    for i, t in enumerate(['CPU:MX51 MEM:197M', 'Box:2024.xx.xx', 'App:2022.02.15.5897']):
        _text(d, (W // 2, y + 4 + 19 * i), t, 16, DIM, W // 2 - 30, 'r')
    d.line([(0, y + ROW_H - 1), (W, y + ROW_H - 1)], fill=BAR_LINE)
    l, m, r = toggle_slices(True)
    l2, m2, r2 = toggle_slices(False)
    seg = TOG_W // 2
    for name, left, right in (('Adapter log to USB stick', 'OFF', 'ON'), ('Charging mode', 'Strong', 'Weak')):
        y += ROW_H
        _text(d, (30, y + 20), name, 22, WHITE)
        tx = W - 30 - TOG_W
        ty = y + (ROW_H - TOG_H) // 2
        im.paste(l, (tx, ty), l); im.paste(m.resize((seg - 12, TOG_H)), (tx + 12, ty))
        im.paste(m2.resize((seg - 12, TOG_H)), (tx + seg, ty)); im.paste(r2, (tx + TOG_W - 12, ty), r2)
        _text(d, (tx, ty + 11), left, 20, WHITE, seg, 'c')
        _text(d, (tx + seg, ty + 11), right, 20, HINT, seg, 'c')
        d.line([(0, y + ROW_H - 1), (W, y + ROW_H - 1)], fill=BAR_LINE)
    im.save(os.path.join(MOCKUPS, 'final_settings.png'))
    return sorted(f for f in os.listdir(MOCKUPS) if f.startswith('final_'))


if __name__ == '__main__':
    args = sys.argv[1:]
    if '--out' in args:
        i = args.index('--out')
        OUT_ROOT = args[i + 1]
        ASSETS = os.path.join(OUT_ROOT, 'assets')
        MOCKUPS = os.path.join(OUT_ROOT, 'mockups')
    print('assets:', ', '.join(build_assets()))
    if '--no-mockups' not in args:
        print('mockups:', ', '.join(mockups()))
