"""Hide SYNC 2's "911 Assist is OFF" start-up popup and status icons, leaving 911 Assist off.

Usage: python patch_911.py [skins_root] [out_root]
"""
import os
import struct
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
DEF_SRC = os.path.join(HERE, '..', '..', 'syncimg', 'extracted', 'fs0', '8inchSkins')
DEF_OUT = os.path.join(HERE, '..', 'dist', '911')


def action_blocks(body):
    nbits = body[0] >> 3
    out = []

    def tags(pos, end):
        while pos < end:
            code_len = struct.unpack_from('<H', body, pos)[0]
            code, ln = code_len >> 6, code_len & 0x3F
            pos += 2
            if ln == 0x3F:
                ln = struct.unpack_from('<I', body, pos)[0]
                pos += 4
            if code == 12:
                out.append((pos, pos + ln))
            elif code == 59:
                out.append((pos + 2, pos + ln))
            elif code == 39:
                tags(pos + 4, pos + ln)
            elif code == 0:
                break
            pos += ln

    tags((5 + 4 * nbits + 7) // 8 + 4, len(body))
    return out


def parse_pool(pl):
    n = struct.unpack_from('<H', pl)[0]
    pool, j = [], 2
    for _ in range(n):
        e = pl.index(b'\0', j)
        pool.append(pl[j:e].decode('latin1'))
        j = e + 1
    return pool


def push_values(pl, pool):
    vals, j = [], 0
    while j < len(pl):
        t = pl[j]
        j += 1
        if t == 0:
            e = pl.index(b'\0', j)
            vals.append(pl[j:e].decode('latin1'))
            j = e + 1
        elif t == 8:
            vals.append(pool[pl[j]] if pl[j] < len(pool) else None)
            j += 1
        elif t == 9:
            k = struct.unpack_from('<H', pl, j)[0]
            vals.append(pool[k] if k < len(pool) else None)
            j += 2
        else:
            vals.append(None)
            j += {1: 4, 2: 0, 3: 0, 4: 1, 5: 1, 6: 8, 7: 4}.get(t, 99)
    return vals


def actions(body, start, end):
    out, i, pool = [], start, []
    while i < end:
        op = body[i]
        if op < 0x80:
            out.append((i, op, b'', None))
            i += 1
            continue
        ln = struct.unpack_from('<H', body, i + 1)[0]
        pl = bytes(body[i + 3:i + 3 + ln])
        if op == 0x88:
            pool = parse_pool(pl)
        out.append((i, op, pl, push_values(pl, pool) if op == 0x96 else None))
        i += 3 + ln
    return out


def branch_targets(acts):
    return {p + 5 + struct.unpack('<h', pl)[0] for p, op, pl, _ in acts if op in (0x99, 0x9D)}


def fill(code, size):
    left = size - len(code)
    if left == 0:
        return code
    if left < 5:
        raise SystemExit('no room to pad (%d bytes left)' % left)
    return code + b'\x99' + struct.pack('<Hh', 2, left - 5) + b'\0' * (left - 5)


def patch_noop_method(body, blocks, name, must_reference):
    hits = 0
    for start, end in blocks:
        acts = actions(body, start, end)
        for k in range(1, len(acts)):
            p, op, pl, _ = acts[k]
            prev = acts[k - 1][3]
            if op != 0x8E or not prev or prev[-1] != name or pl[:1] != b'\0':
                continue
            size = struct.unpack_from('<H', pl, len(pl) - 2)[0]
            code = p + 3 + len(pl)
            inner = [a for a in acts if code <= a[0] < code + size]
            if not any(a[3] and must_reference in a[3] for a in inner):
                raise SystemExit('%s body does not reference %s' % (name, must_reference))
            if body[code] == 0x96 and body[code + 3:code + 5] == b'\x03\x3e':
                raise SystemExit('%s already patched' % name)
            body[code:code + size] = fill(b'\x96\x01\x00\x03\x3e', size)  # Push undefined; Return
            hits += 1
    return hits


def patch_call_false(body, blocks, obj, method):
    hits = 0
    for start, end in blocks:
        acts = actions(body, start, end)
        targets = branch_targets(acts)
        for k in range(len(acts) - 3):
            a, b, c, d = acts[k:k + 4]
            if not (a[1] == 0x96 and a[3] and a[3][-1] == obj and len(a[3]) == 3
                    and b[1] == 0x4E and c[1] == 0x96 and c[3] == [method] and d[1] == 0x52):
                continue
            lo, hi = a[0], d[0] + 1
            if any(lo < t < hi for t in targets):
                raise SystemExit('branch into %s call site' % method)
            body[lo:hi] = fill(b'\x96\x02\x00\x05\x00', hi - lo)  # Push false
            hits += 1
    return hits


def load(path):
    raw = open(path, 'rb').read()
    if raw[:3] == b'CWS':
        return raw, bytearray(zlib.decompress(raw[8:]))
    if raw[:3] == b'FWS':
        return raw, bytearray(raw[8:])
    raise SystemExit('%s: not a SWF' % path)


def save(path, raw, body):
    out = raw[:4] + struct.pack('<I', len(body) + 8)
    out += zlib.compress(bytes(body), 9) if raw[:3] == b'CWS' else bytes(body)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, 'wb').write(out)
    return out


JOBS = [
    ('Sync/Apps/EmergencyAssist/EmergencyAssist.swf',
     lambda b, bl: patch_noop_method(b, bl, 'HandleRemindAssistOFF', 'Show911AssistOffDialog'), 2),
    ('Sync/Apps/Phone/PhoneConsoleObject.swf',
     lambda b, bl: patch_call_false(b, bl, '_store', 'Is911RcmOn'), 2),
    ('Sync/Apps/Phone/PhoneSmartCorner.swf',
     lambda b, bl: patch_call_false(b, bl, '_store', 'Is911RcmOn'), 2),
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
    open(os.path.join(dst, 'manifest.txt'), 'w').write('\n'.join(manifest) + '\n')


if __name__ == '__main__':
    main(*sys.argv[1:])
