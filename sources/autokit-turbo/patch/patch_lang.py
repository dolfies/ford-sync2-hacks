"""Rewords AutoKit's English UI strings for the redesign.

New ids (NEW) are added to every language's file, in English: the layout's
own texts. The layout uses langid= for all text.

lang.zip holds one UTF-16 .lng per language ("id=text" lines); only
English.lng changes, the other entries are copied as they are.

Usage: python patch_lang.py <stock lang.zip> <output lang.zip>
"""
import sys
import zipfile
import zlib

STOCK_SIZE = 35272
STOCK_CRC = 0x254F3093

STRINGS = {
    14091: 'Starting Car Auto...',
    14094: 'Connect the Carlinkit adapter',
    14095: 'to a USB port',
    14096: 'Connect your phone',
    14097: "to the Carlinkit adapter's USB port",
    14100: 'Unsupported Carlinkit adapter',
    14105: 'Carlinkit microphone',
    14111: 'Your car can use the Carlinkit adapter.',
    14112: 'Charging mode',
    14115: 'Auto',
    14116: 'Connection',
    14121: 'Bluetooth name: %s',
    14122: 'Turn on Bluetooth and Wi-Fi, or connect by USB',
    14123: 'Updating the Carlinkit adapter, please wait...',
    14125: 'Carlinkit adapter updated, please wait for it to restart',
}

NEW = {
    14201: 'Car Auto',
    14202: 'Car Auto Settings',
    14203: 'Waiting for your phone',
    14204: 'Use a compatible Carlinkit adapter',
    14205: 'Carlinkit adapter',
    14206: 'Adapter log to USB stick',
}


def add_new(raw):
    lines = raw.decode('utf-16').split('\r\n')
    # the file ends with its "[-Language-]" marker line
    lines[-1:-1] = ['%d=%s' % kv for kv in sorted(NEW.items())]
    return '\r\n'.join(lines).encode('utf-16')


def patch_english(raw):
    text = raw.decode('utf-16')
    lines = text.split('\r\n')
    seen = set()
    for i, line in enumerate(lines):
        k, sep, _ = line.partition('=')
        if sep and k.isdigit() and int(k) in STRINGS:
            lines[i] = '%s=%s' % (k, STRINGS[int(k)])
            seen.add(int(k))
    missing = set(STRINGS) - seen
    if missing:
        sys.exit('ids not found in English.lng: %s' % sorted(missing))
    return '\r\n'.join(lines).encode('utf-16')  # with BOM, like the stock file


def main():
    src, dst = sys.argv[1], sys.argv[2]
    d = open(src, 'rb').read()
    if len(d) != STOCK_SIZE or zlib.crc32(d) != STOCK_CRC:
        sys.exit('not the expected stock lang.zip (size %d crc %08x)' % (len(d), zlib.crc32(d)))
    zin = zipfile.ZipFile(src)
    with zipfile.ZipFile(dst, 'w', zipfile.ZIP_DEFLATED) as zout:
        for info in zin.infolist():
            data = zin.read(info)
            if info.filename == 'English.lng':
                data = patch_english(data)
            if info.filename.endswith('.lng'):
                data = add_new(data)
            zi = zipfile.ZipInfo(info.filename, info.date_time)
            zi.compress_type = zipfile.ZIP_DEFLATED
            zout.writestr(zi, data)
    out = open(dst, 'rb').read()
    print('%s: %d bytes, crc %08x' % (dst, len(out), zlib.crc32(out)))


if __name__ == '__main__':
    main()
