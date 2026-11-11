"""Stop Phone.swf from raising the secondary "911 Assist set to OFF" dialog at every start-up.

Usage: python patch_911b.py [skins_root] [out_root]
"""
import os
import struct
import sys
import zlib

from patch_911 import DEF_SRC, action_blocks, actions, branch_targets, fill, load, save

HERE = os.path.dirname(os.path.abspath(__file__))
DEF_OUT = os.path.join(HERE, '..', 'dist', '911b')


def patch_call_true_in(body, blocks, func, obj, method):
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
            inner = [a for a in acts if code <= a[0] < code + size]
            for j in range(len(inner) - 3):
                a, b, c, d = inner[j:j + 4]
                if a[0] == code and a[1] == 0x96 and a[2] == b'\x05\x01':
                    raise SystemExit('%s already patched' % func)
                if not (a[1] == 0x96 and a[3] and a[3][-1] == obj and len(a[3]) == 3
                        and b[1] == 0x4E and c[1] == 0x96 and c[3] == [method] and d[1] == 0x52):
                    continue
                lo, hi = a[0], d[0] + 1
                if any(lo < t < hi for t in targets):
                    raise SystemExit('branch into %s call site' % method)
                body[lo:hi] = fill(b'\x96\x02\x00\x05\x01', hi - lo)  # Push true
                hits += 1
    return hits


JOBS = [
    ('Sync/Apps/Phone/Phone.swf',
     lambda b, bl: patch_call_true_in(b, bl, 'do911AssistAlert', 'dataStore', 'Is911AssistOn'), 1),
]


def main(src=DEF_SRC, dst=DEF_OUT):
    manifest = []
    for skin in ('Ford', 'Lincoln'):
        for rel, fn, want in JOBS:
            path = os.path.join(src, skin, rel)
            if not os.path.exists(path):
                continue
            raw, body = load(path)
            n = fn(body, action_blocks(bytes(body)))
            if n != want:
                raise SystemExit('%s: %d sites patched, expected %d' % (path, n, want))
            out = save(os.path.join(dst, skin, rel), raw, body)
            line = '%s/%s orig crc=%08x size=%d -> new crc=%08x size=%d (%d sites)' % (
                skin, rel, zlib.crc32(raw), len(raw), zlib.crc32(out), len(out), n)
            manifest.append(line)
            print(line)
    os.makedirs(dst, exist_ok=True)
    open(os.path.join(dst, 'manifest.txt'), 'w').write('\n'.join(manifest) + '\n')


if __name__ == '__main__':
    main(*sys.argv[1:])
