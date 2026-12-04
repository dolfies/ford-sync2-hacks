"""Persist SYNC 2's phone Do Not Disturb across car starts and phone reconnects.

Usage: python patch_dnd.py [skins_root] [out_dir]
"""
import os
import struct
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
DEF_SRC = os.path.join(HERE, '..', '..', '..', 'vendor', 'skins', '8inchSkins')
DEF_OUT = os.path.join(HERE, '..', 'dist')
REL = os.path.join('Sync', 'Apps', 'AppConsole', 'AppConsole.swf')

KEY = 'Sync2Hacks.PhoneDND'
MARK = b's2hDnd'
COMMIT_MS = 3000
TICK_MS = 1000
# Every system-side clear also arrives as one of these, so a change seen around them is not the user's.
ABSORB_EVENTS = ('OnPhoneDNBOff', 'OnPhoneDisconnected', 'OnBluetoothStackDown',
                 'OnSyncTransitionToWaitSuspend', 'OnSyncTransitionToDisplayOnly',
                 'OnSyncTransitionToWaitOn', 'OnSyncTransitionToVHM', 'OnThreeMinuteTimerDisplayOn')
RESTORE_EVENTS = ('OnPhoneConnected', 'OnLinkLossPhoneConnected', 'OnLinkLossReconnectSuccess',
                  'OnSyncTransitionToInfotainment')

GET_VARIABLE, GET_MEMBER, SET_MEMBER = 0x1C, 0x4E, 0x4F
CALL_METHOD, CALL_FUNCTION, NEW_OBJECT = 0x52, 0x3D, 0x40
POP, NOT, EQUALS2, LESS2, SUBTRACT, GET_TIME = 0x17, 0x12, 0x49, 0x48, 0x0B, 0x34
STORE_REGISTER, IF, JUMP, DEFINE_FUNCTION2, PUSH = 0x87, 0x9D, 0x99, 0x8E, 0x96


class Reg(int):
    pass


UNDEF = object()
R1, R2 = Reg(1), Reg(2)


def op(code, payload=b''):
    if code < 0x80:
        return bytes([code])
    return bytes([code]) + struct.pack('<H', len(payload)) + payload


def push(*vals):
    pl = b''
    for v in vals:
        if v is UNDEF:
            pl += b'\x03'
        elif isinstance(v, Reg):
            pl += b'\x04' + bytes([v])
        elif isinstance(v, bool):
            pl += b'\x05' + bytes([v])
        elif isinstance(v, int):
            pl += b'\x07' + struct.pack('<i', v)
        else:
            pl += b'\x00' + v.encode('latin1') + b'\0'
    return op(PUSH, pl)


def asm(items):
    """items: bytes, ('if'|'jmp', label) or ('lbl', label)."""
    pos, labels = 0, {}
    for it in items:
        if isinstance(it, tuple):
            if it[0] == 'lbl':
                labels[it[1]] = pos
            else:
                pos += 5
        else:
            pos += len(it)
    out = b''
    for it in items:
        if isinstance(it, tuple):
            if it[0] != 'lbl':
                rel = labels[it[1]] - (len(out) + 5)
                out += op(IF if it[0] == 'if' else JUMP, struct.pack('<h', rel))
        else:
            out += it
    return out


def function(items, regs):
    body = asm(items)
    head = b'\0' + struct.pack('<HBH', 0, regs, 0x2A) + struct.pack('<H', len(body))
    return op(DEFINE_FUNCTION2, head) + body


G = push('_global') + op(GET_VARIABLE) + push('s2hDnd') + op(GET_MEMBER)
LOAD_G = G + op(STORE_REGISTER, bytes([1])) + op(POP)


def call_p(method):
    return push(0, R1, 'p') + op(GET_MEMBER) + push(method) + op(CALL_METHOD)


def is_true(code):
    return code + push(True) + op(EQUALS2)


RESTORE = [
    LOAD_G,
    push(R1, 'reg'), op(GET_MEMBER), op(NOT), ('if', 'ret'),
    push(KEY, 1, 'Plugins'), op(GET_VARIABLE), push('DataManager'), op(GET_MEMBER),
    push('getValue'), op(CALL_METHOD), push('m_result'), op(GET_MEMBER), push('1'), op(EQUALS2),
    op(NOT), ('if', 'ret'),
    is_true(call_p('PhoneIsConnected')), op(NOT), ('if', 'ret'),
    is_true(call_p('IsMyKeyOverrideEnabled')), ('if', 'ret'),
    is_true(call_p('PhoneGetDonotDisturb')), ('if', 'on'),
    push(True, 1, R1, 'p'), op(GET_MEMBER), push('PhoneSetDonotDisturb'), op(CALL_METHOD),
    push(True), op(EQUALS2), op(NOT), ('if', 'ret'),
    ('lbl', 'on'),
    push(R1, 'last', True), op(SET_MEMBER),
    push(R1, 'pend', 0), op(SET_MEMBER),
    ('lbl', 'ret'),
]

ABSORB = [
    LOAD_G,
    push(R1, 'reg'), op(GET_MEMBER), op(NOT), ('if', 'ret'),
    push(R1, 'last'), is_true(call_p('PhoneGetDonotDisturb')), op(SET_MEMBER),
    push(R1, 'pend', 0), op(SET_MEMBER),
    ('lbl', 'ret'),
]

TICK = [
    LOAD_G,
    push(R1, 'reg'), op(GET_MEMBER), ('if', 'regd'),
    push(R1, 'p', 0, 'Plugins'), op(GET_VARIABLE), push('PhonePlugin'), op(GET_MEMBER),
    push('getInstance'), op(CALL_METHOD), op(SET_MEMBER),
    push(R1, 'p'), op(GET_MEMBER), push(UNDEF), op(EQUALS2), ('if', 'ret'),
    push(R1, 1, R1, 'p'), op(GET_MEMBER), push('addListener'), op(CALL_METHOD), op(POP),
    push(R1, 'reg', True), op(SET_MEMBER),
    ('jmp', 'absorb'),
    ('lbl', 'regd'),
    is_true(call_p('PhoneIsConnected')), ('if', 'conn'),
    push(R1, 'conn', False), op(SET_MEMBER),
    ('jmp', 'absorb'),
    ('lbl', 'conn'),
    push(R1, 'conn'), op(GET_MEMBER), ('if', 'steady'),
    push(R1, 'conn', True), op(SET_MEMBER),
    push(0, R1, 'restore'), op(CALL_METHOD), op(POP),
    ('jmp', 'absorb'),
    ('lbl', 'steady'),
    is_true(call_p('IsMyKeyOverrideEnabled')), ('if', 'absorb'),
    is_true(call_p('PhoneGetDonotDisturb')), op(STORE_REGISTER, bytes([2])), op(POP),
    push(R2, R1, 'last'), op(GET_MEMBER), op(EQUALS2), ('if', 'same'),
    push(R1, 'last', R2), op(SET_MEMBER),
    push(R1, 'pend', 2), op(SET_MEMBER),
    push(R2), op(NOT), ('if', 'stamp'),
    push(R1, 'pend', 1), op(SET_MEMBER),
    ('lbl', 'stamp'),
    push(R1, 'pt'), op(GET_TIME), op(SET_MEMBER),
    ('jmp', 'ret'),
    ('lbl', 'same'),
    push(R1, 'pend'), op(GET_MEMBER), push(0), op(EQUALS2), ('if', 'ret'),
    op(GET_TIME), push(R1, 'pt'), op(GET_MEMBER), op(SUBTRACT), push(COMMIT_MS), op(LESS2), ('if', 'ret'),
    push(R1, 'pend'), op(GET_MEMBER), push(1), op(EQUALS2), ('if', 'v1'),
    push('0'), ('jmp', 'vset'),
    ('lbl', 'v1'),
    push('1'),
    ('lbl', 'vset'),
    push(KEY, 2, 'Plugins'), op(GET_VARIABLE), push('DataManager'), op(GET_MEMBER),
    push('setValue'), op(CALL_METHOD), op(POP),
    push(R1, 'pend', 0), op(SET_MEMBER),
    ('jmp', 'ret'),
    ('lbl', 'absorb'),
    push(0, R1, 'absorb'), op(CALL_METHOD), op(POP),
    ('lbl', 'ret'),
]


def hook_actions():
    items = [G, push(UNDEF), op(EQUALS2), op(NOT), ('if', 'done'),
             push('_global'), op(GET_VARIABLE), push('s2hDnd', 0, 'Object'), op(NEW_OBJECT), op(SET_MEMBER)]
    for k, v in (('reg', False), ('conn', False), ('last', False), ('pend', 0), ('pt', 0)):
        items += [G, push(k, v), op(SET_MEMBER)]
    items += [G, push('restore'), function(RESTORE, 2), op(SET_MEMBER),
              G, push('absorb'), function(ABSORB, 2), op(SET_MEMBER),
              G, push('tick'), function(TICK, 3), op(SET_MEMBER)]
    for fn, events in (('restore', RESTORE_EVENTS), ('absorb', ABSORB_EVENTS)):
        for ev in events:
            items += [G, push(ev), G, push(fn), op(GET_MEMBER), op(SET_MEMBER)]
    items += [push(TICK_MS), G, push('tick'), op(GET_MEMBER), push(2, 'setInterval'),
              op(CALL_FUNCTION), op(POP), ('lbl', 'done')]
    return asm(items) + b'\0'


def check_branches(code, start, end):
    bounds, branches, i = set(), [], start
    while i < end:
        bounds.add(i)
        o = code[i]
        if o < 0x80:
            i += 1
            continue
        ln = struct.unpack_from('<H', code, i + 1)[0]
        pl = code[i + 3:i + 3 + ln]
        i += 3 + ln
        if o in (IF, JUMP):
            branches.append(i + struct.unpack('<h', pl)[0])
        elif o == DEFINE_FUNCTION2:
            size = struct.unpack_from('<H', pl, len(pl) - 2)[0]
            check_branches(code, i, i + size)
            i += size
    if i != end:
        raise SystemExit('action stream overran its block')
    bounds.add(end)
    bad = [t for t in branches if t not in bounds]
    if bad:
        raise SystemExit('branch to non-boundary %r' % bad)


def root_tags(body):
    nbits = body[0] >> 3
    pos = (5 + 4 * nbits + 7) // 8 + 4
    while pos < len(body):
        hdr = pos
        code_len = struct.unpack_from('<H', body, pos)[0]
        code, ln = code_len >> 6, code_len & 0x3F
        pos += 2
        if ln == 0x3F:
            ln = struct.unpack_from('<I', body, pos)[0]
            pos += 4
        yield code, hdr, pos, pos + ln
        if code == 0:
            return
        pos += ln
    raise SystemExit('no End tag')


def patch(raw):
    if raw[:3] == b'CWS':
        body = bytearray(zlib.decompress(raw[8:]))
    elif raw[:3] == b'FWS':
        body = bytearray(raw[8:])
    else:
        raise SystemExit('not a SWF')
    if MARK in body:
        raise SystemExit('already patched')
    anchor = next((t for t in root_tags(body) if t[0] == 12), None)
    if not anchor or b'viewClass' not in body[anchor[2]:anchor[3]] or b'AppConsole' not in body[anchor[2]:anchor[3]]:
        raise SystemExit('AppConsole root DoAction not found')
    code = hook_actions()
    check_branches(code, 0, len(code) - 1)
    body[anchor[3]:anchor[3]] = struct.pack('<HI', (12 << 6) | 0x3F, len(code)) + code
    if [t for t in root_tags(body)][-1][3] != len(body):
        raise SystemExit('tag walk does not end at EOF')
    out = raw[:4] + struct.pack('<I', len(body) + 8)
    return out + (zlib.compress(bytes(body), 9) if raw[:3] == b'CWS' else bytes(body))


def main(src=DEF_SRC, dst=DEF_OUT):
    os.makedirs(dst, exist_ok=True)
    for skin in ('Ford', 'Lincoln'):
        path = os.path.join(src, skin, REL)
        if not os.path.exists(path):
            continue
        raw = open(path, 'rb').read()
        out = patch(raw)
        open(os.path.join(dst, '%s_AppConsole.swf' % skin), 'wb').write(out)
        print('%s/AppConsole.swf orig crc=%08x size=%d -> new crc=%08x size=%d' % (
            skin, zlib.crc32(raw), len(raw), zlib.crc32(out), len(out)))


if __name__ == '__main__':
    main(*sys.argv[1:])
