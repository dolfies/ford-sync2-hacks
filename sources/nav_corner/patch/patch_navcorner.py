"""Make the SYNC 2 home screen's top-right (navigation) corner open AutoKit.

Make sure your head unit has navigation enabled. No fucking clue what will happen if it doesn't.

Usage: python patch_navcorner.py NavSmartCorner.swf out.swf [plugin]
"""
import struct
import sys
import zlib


def action(op, payload=b''):
    if op < 0x80:
        return bytes([op])
    return bytes([op]) + struct.pack('<H', len(payload)) + payload


def pool_ref(k):
    return b'\x08' + bytes([k]) if k < 256 else b'\x09' + struct.pack('<H', k)


def new_body(idx_plugin, idx_plugins, idx_native, idx_syncutil, idx_beep, size):
    code = (action(0x96, b'\x07' + struct.pack('<i', 0) + pool_ref(idx_syncutil))  # 0 args, 'SyncUtil'
            + action(0x1C)                                       # GetVariable  -> SyncUtil
            + action(0x96, pool_ref(idx_beep))                    # 'Beep'
            + action(0x52)                                       # CallMethod
            + action(0x17)                                       # Pop
            + action(0x96, pool_ref(idx_plugin) + b'\x07' + struct.pack('<i', 1) + pool_ref(idx_plugins))
            + action(0x1C)                                       # GetVariable  -> Plugins
            + action(0x96, pool_ref(idx_native))                  # 'NativeApplet'
            + action(0x53)                                       # NewMethod
            + action(0x17))                                      # Pop
    left = size - len(code)
    if left == 0:
        return code
    if left < 5:
        raise SystemExit('function too small to patch (%d bytes)' % size)
    return code + action(0x99, struct.pack('<h', left - 5)) + b'\x00' * (left - 5)


def action_blocks(body):
    """Yield (start, end, length_fields) for each DoAction / DoInitAction tag,
    including those in DefineSprite; length_fields are (pos, is_long) of the
    tag's own header and of every enclosing sprite's header."""
    nbits = body[0] >> 3
    pos = (5 + 4 * nbits + 7) // 8 + 4
    out = []

    def tags(pos, end, parents):
        while pos < end:
            hdr = pos
            code_len = struct.unpack_from('<H', body, pos)[0]
            code, ln = code_len >> 6, code_len & 0x3F
            pos += 2
            is_long = ln == 0x3F
            if is_long:
                ln = struct.unpack_from('<I', body, pos)[0]
                pos += 4
            fields = parents + [(hdr, is_long)]
            if code == 12:
                out.append((pos, pos + ln, fields))
            elif code == 59:
                out.append((pos + 2, pos + ln, fields))
            elif code == 39:
                tags(pos + 4, pos + ln, fields)
            elif code == 0:
                break
            pos += ln

    tags(pos, len(body), [])
    return out


def parse_pool(pl):
    n = struct.unpack_from('<H', pl)[0]
    pool, j = [], 2
    for _ in range(n):
        e = pl.index(b'\0', j)
        pool.append(pl[j:e].decode('latin1'))
        j = e + 1
    return pool


def find_function(body, start, end, name):
    """[(code_start, code_size, pool_action_offset)] of unnamed, parameterless
    DefineFunctions directly after a Push ending in `name`."""
    i, pool, pool_at, last_push, hits = start, [], None, [], []
    while i < end:
        op = body[i]
        if op < 0x80:
            last_push = []
            i += 1
            continue
        ln = struct.unpack_from('<H', body, i + 1)[0]
        pl = body[i + 3:i + 3 + ln]
        if op == 0x88:
            pool, pool_at = parse_pool(pl), i
        elif op == 0x96:
            vals, j = [], 0
            while j < len(pl):
                t = pl[j]
                j += 1
                if t == 0:
                    e = pl.index(b'\0', j)
                    vals.append(pl[j:e].decode('latin1'))
                    j = e + 1
                elif t in (1, 7):
                    vals.append(None)
                    j += 4
                elif t in (2, 3):
                    vals.append(None)
                elif t in (4, 5):
                    vals.append(None)
                    j += 1
                elif t == 6:
                    vals.append(None)
                    j += 8
                elif t == 8:
                    vals.append(pool[pl[j]] if pl[j] < len(pool) else None)
                    j += 1
                elif t == 9:
                    k = struct.unpack_from('<H', pl, j)[0]
                    vals.append(pool[k] if k < len(pool) else None)
                    j += 2
                else:
                    break
            last_push = vals
            i += 3 + ln
            continue
        elif op == 0x9B and pl[:1] == b'\0' and len(pl) == 5 and struct.unpack_from('<H', pl, 1)[0] == 0:
            if last_push and last_push[-1] == name:
                hits.append((i + 3 + ln, struct.unpack_from('<H', pl, 3)[0], pool_at))
        last_push = []
        i += 3 + ln
    return hits


def main(src, dst, plugin='MirrorLinkPlugin'):
    raw = open(src, 'rb').read()
    sig, ver = raw[:3], raw[3]
    if sig == b'CWS':
        body = bytearray(zlib.decompress(raw[8:]))
    elif sig == b'FWS':
        body = bytearray(raw[8:])
    else:
        raise SystemExit('not a SWF')

    hits = []
    for start, end, fields in action_blocks(bytes(body)):
        for h in find_function(bytes(body), start, end, 'switchToMap'):
            hits.append(h + (start, fields))
    if len(hits) != 1:
        raise SystemExit('switchToMap not found uniquely (%d candidates)' % len(hits))
    code_start, code_size, pool_at, block_start, fields = hits[0]
    if pool_at != block_start:
        raise SystemExit('constant pool is not the first action of its block')
    if b'\x52' not in body[code_start:code_start + code_size]:
        raise SystemExit('unexpected switchToMap body')

    # Extend the pool
    pl_len = struct.unpack_from('<H', body, pool_at + 1)[0]
    pool = parse_pool(bytes(body[pool_at + 3:pool_at + 3 + pl_len]))
    idx = {}
    extra = b''
    for s in (plugin, 'Plugins', 'NativeApplet', 'SyncUtil', 'Beep'):
        if s in pool:
            idx[s] = pool.index(s)
        else:
            idx[s] = len(pool) + len(idx) - sum(1 for k in idx if k in pool)
            extra += s.encode('latin1') + b'\0'
    added = sum(1 for s in idx if s not in pool)
    delta = len(extra)
    if pl_len + delta > 0xFFFF:
        raise SystemExit('constant pool too large')

    # New function body (same size), then splice the pool
    body[code_start:code_start + code_size] = new_body(idx[plugin], idx['Plugins'], idx['NativeApplet'],
                                                       idx['SyncUtil'], idx['Beep'], code_size)
    pool_end = pool_at + 3 + pl_len
    struct.pack_into('<H', body, pool_at + 1, pl_len + delta)
    struct.pack_into('<H', body, pool_at + 3, len(pool) + added)
    body[pool_end:pool_end] = extra
    for hdr, is_long in fields:
        if not is_long:
            raise SystemExit('short tag header can not grow')
        struct.pack_into('<I', body, hdr + 2, struct.unpack_from('<I', body, hdr + 2)[0] + delta)

    out = (b'CWS' if sig == b'CWS' else b'FWS') + bytes([ver]) + struct.pack('<I', len(body) + 8)
    out += zlib.compress(bytes(body), 9) if sig == b'CWS' else bytes(body)
    open(dst, 'wb').write(out)
    print('patched switchToMap (%d bytes) -> SyncUtil.Beep(); new Plugins.NativeApplet(%r); pool +%d strings'
          % (code_size, plugin, added))


if __name__ == '__main__':
    main(*sys.argv[1:])
