"""Remove the "911 Assist" entry from SYNC 2's Applications list (Info > Apps).

Usage: python patch_911apps.py [out_root]
"""
import os
import struct
import sys
import zlib

from patch_911 import action_blocks, actions, branch_targets, fill, load, save

HERE = os.path.dirname(os.path.abspath(__file__))
WS = os.path.join(HERE, '..', '..')
REL = 'Sync/Apps/Info/SyncApps/SyncApps.swf'
SOURCES = [  # (label, skins root, output subdir)
    ('stock', os.path.join(WS, 'syncimg', 'extracted', 'fs0', '8inchSkins'), ''),
    ('SyncExtPack', os.path.join(WS, 'syncextpack', 'FullPack', '8inchSkins'), 'SyncExtPack'),
]
DEF_OUT = os.path.join(HERE, '..', 'dist', '911apps')


def patch_global_call_false(body, blocks, glob, method, func):
    hits = 0
    for start, end in blocks:
        acts = actions(body, start, end)
        targets = branch_targets(acts)
        for k in range(1, len(acts)):
            p, op, pl, _ = acts[k]
            prev = acts[k - 1][3]
            if op != 0x8E or not prev or prev[-1] != func:
                continue
            size = struct.unpack_from('<H', pl, len(pl) - 2)[0]
            code = p + 3 + len(pl)
            inner = [i for i, a in enumerate(acts) if code <= a[0] < code + size]
            for i in inner[:-3]:
                a, b, c, d = acts[i:i + 4]
                if not (a[1] == 0x96 and a[3] and len(a[3]) == 2 and a[3][1] == glob
                        and b[1] == 0x1C and c[1] == 0x96 and c[3] == [method] and d[1] == 0x52):
                    continue
                lo, hi = a[0], d[0] + 1
                if any(lo < t < hi for t in targets):
                    raise SystemExit('branch into %s call site' % method)
                body[lo:hi] = fill(b'\x96\x02\x00\x05\x00', hi - lo)  # Push false
                hits += 1
    return hits


def main(dst=DEF_OUT):
    manifest = []
    for label, src, sub in SOURCES:
        for skin in ('Ford', 'Lincoln'):
            path = os.path.join(src, skin, REL)
            if not os.path.exists(path):
                print('%s/%s: %s missing, skipped' % (label, skin, path))
                continue
            raw, body = load(path)
            n = patch_global_call_false(body, action_blocks(bytes(body)), 'SyncUtil', 'Is911RcmOn',
                                        'isAppApplicableForCurrentRegion')
            if n != 1:
                raise SystemExit('%s: %d sites patched, expected 1' % (path, n))
            out = save(os.path.join(dst, sub, skin, REL), raw, body)
            line = '%s %s/%s orig crc=%08x size=%d -> new crc=%08x size=%d (%d site)' % (
                label, skin, REL, zlib.crc32(raw), len(raw), zlib.crc32(out), len(out), n)
            manifest.append(line)
            print(line)
    open(os.path.join(dst, 'manifest.txt'), 'w').write('\n'.join(manifest) + '\n')


if __name__ == '__main__':
    main(*sys.argv[1:])
