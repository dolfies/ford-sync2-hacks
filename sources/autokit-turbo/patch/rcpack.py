"""Adds images to AutoKit's image pack (rc.dll + rcvec.dll).

Usage: python rcpack.py <stock AutoKit folder> <png folder> <out folder>
"""
import os
import struct
import sys
import zlib

from PIL import Image

PREFIX = '\\CarAuto\\'


def records(vec):
    o = 0
    while o < len(vec):
        n = struct.unpack_from('<I', vec, o)[0]
        yield vec[o:o + n]
        o += n


def build(stock_dir, png_dir):
    rc = open(os.path.join(stock_dir, 'rc.dll'), 'rb').read()
    vec = open(os.path.join(stock_dir, 'rcvec.dll'), 'rb').read()
    recs = list(records(vec))
    if len(rc) != 11140 or len(vec) != 1044 or len(recs) != 10:
        sys.exit('not the stock rc.dll/rcvec.dll (%d/%d bytes, %d records)' % (len(rc), len(vec), len(recs)))
    template = recs[1][:80]  # \Box\quitbkg.png: a regular format-4 record
    out_rc, out_vec = bytearray(rc), bytearray(vec)
    added = []
    for fn in sorted(os.listdir(png_dir)):
        if not fn.lower().endswith('.png'):
            continue
        im = Image.open(os.path.join(png_dir, fn)).convert('RGBA')
        w, h = im.size
        data = zlib.compress(im.tobytes('raw', 'BGRA'), 9)
        name = (PREFIX + fn).encode('ascii') + b'\0'
        size = (80 + len(name) + 3) & ~3
        rec = bytearray(template) + name + b'\0' * (size - 80 - len(name))
        struct.pack_into('<II', rec, 0, size, len(data))
        struct.pack_into('<II', rec, 36, w, h)
        struct.pack_into('<III', rec, 64, len(out_rc), w * 4, 4)
        out_rc += data
        out_vec += rec
        added.append((fn, w, h))
    return bytes(out_rc), bytes(out_vec), added


def main():
    stock_dir, png_dir, out_dir = sys.argv[1:4]
    rc, vec, added = build(stock_dir, png_dir)
    os.makedirs(out_dir, exist_ok=True)
    open(os.path.join(out_dir, 'rc.dll'), 'wb').write(rc)
    open(os.path.join(out_dir, 'rcvec.dll'), 'wb').write(vec)
    print('rc.dll %d bytes, rcvec.dll %d bytes, %d images added: %s' % (
        len(rc), len(vec), len(added), ', '.join('%s %dx%d' % a for a in added)))


if __name__ == '__main__':
    main()
