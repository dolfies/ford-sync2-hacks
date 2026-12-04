"""Make Ford's stock SyncApps.swf (Info > Apps) list our tiles and optionally hide 911 Assist.

Usage: python patch_syncapps.py SyncApps.swf out.swf
"""
import struct
import sys
import zlib

MARK = 's2hFill'
TILES_XML = '/Sync2Hacks/tiles.xml'
HIDE_KEY = 'Sync2Hacks.Hide911'
E911_APP = 'Menu.Help.EmergencyAssistSettings'
INSTALL_APP = 'Info.SyncApps.InstallApps'  # also prefixes ...InstallProgress
INSTALL_KEY = 'Sync2Hacks.InstallEntry'
STICK_KEY = 'Sync2Hacks.InstallerStick'
INSTALL_PLUGIN = 'S2HInstall'

END, NOT, POP, ADD2, LESS2, EQUALS2, MODULO = 0x00, 0x12, 0x17, 0x47, 0x48, 0x49, 0x3F
GET_VARIABLE, GET_MEMBER, SET_MEMBER, CALL_METHOD = 0x1C, 0x4E, 0x4F, 0x52
NEW_OBJECT, NEW_METHOD, INIT_OBJECT, INCREMENT, RETURN = 0x40, 0x53, 0x43, 0x50, 0x3E
STORE_REGISTER, IF, JUMP, DEFINE_FUNCTION2, PUSH = 0x87, 0x9D, 0x99, 0x8E, 0x96
DO_ACTION = 12
THIS_ONLY = 0x29  # PreloadThis (r1) | SuppressArguments | SuppressSuper


class Reg(int):
    pass


UNDEF = object()
R1, R2, R3, R4, R5, R6, R7, R8, R9, R10, R11 = (Reg(i) for i in range(1, 12))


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


def store(r):
    return op(STORE_REGISTER, bytes([r])) + op(POP)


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


def function(items, params, regs):
    body = asm(items)
    head = b'\0' + struct.pack('<HBH', len(params), regs, THIS_ONLY)
    for r, name in params:
        head += bytes([r]) + name.encode('latin1') + b'\0'
    return op(DEFINE_FUNCTION2, head + struct.pack('<H', len(body))) + body


def is_undef(r, member=None):
    code = push(r)
    if member:
        code += push(member) + op(GET_MEMBER)
    return code + push(UNDEF) + op(EQUALS2)


def dm_is_1(key):
    return (push(key, 1, 'Plugins') + op(GET_VARIABLE) + push('DataManager') + op(GET_MEMBER) +
            push('getValue') + op(CALL_METHOD) + push('m_result') + op(GET_MEMBER) + push(1) + op(EQUALS2))


PROTO = push('_global') + op(GET_VARIABLE) + push('SyncApps') + op(GET_MEMBER) + push('prototype') + op(GET_MEMBER)

# this = SyncApps instance, r2 = Ford's app objects. Returns the list for Ford's FillTheList.
MERGE = [
    push(R1, 's2hApps'), op(GET_MEMBER), store(11),
    is_undef(R11), ('if', 'noapps'),
    push(0, R11, 'concat'), op(CALL_METHOD), store(3),
    ('jmp', 'hide'),
    ('lbl', 'noapps'),
    push(0, 'Array'), op(NEW_OBJECT), store(3),
    ('lbl', 'hide'),
    dm_is_1(HIDE_KEY), store(10),
    push(0), store(4),
    ('lbl', 'loop'),
    push(R4, R2, 'length'), op(GET_MEMBER), op(LESS2), op(NOT), ('if', 'layout'),
    push(R2, R4), op(GET_MEMBER), store(5),
    is_undef(R5), ('if', 'next'),
    push(R5, 'installedAppName'), op(GET_MEMBER), store(8),
    push(INSTALL_APP, 1, R8, 'indexOf'), op(CALL_METHOD), push(0), op(EQUALS2), ('if', 'next'),
    push(R10), op(NOT), ('if', 'keep'),
    push(R8, E911_APP), op(EQUALS2), ('if', 'next'),
    ('lbl', 'keep'),
    push(R5, 1, R3, 'push'), op(CALL_METHOD), op(POP),
    ('lbl', 'next'),
    push(R4), op(INCREMENT), store(4),
    ('jmp', 'loop'),
    ('lbl', 'layout'),
    push(0, R1, 'GetInstallUpdatesObj'), op(CALL_METHOD), store(9),
    push(0, 'Array'), op(NEW_OBJECT), store(6),
    push(0), store(7),
    push(1), store(8),
    ('lbl', 'slot'),
    push(R8, 10), op(MODULO), push(0), op(EQUALS2), op(NOT), ('if', 'app'),
    push(R9, 1, R6, 'push'), op(CALL_METHOD), op(POP),
    push(R7, R3, 'length'), op(GET_MEMBER), op(LESS2), op(NOT), ('if', 'done'),
    ('jmp', 'inc'),
    ('lbl', 'app'),
    push(R3, R7), op(GET_MEMBER), push(1, R6, 'push'), op(CALL_METHOD), op(POP),
    push(R7), op(INCREMENT), store(7),
    ('lbl', 'inc'),
    push(R8), op(INCREMENT), store(8),
    ('jmp', 'slot'),
    ('lbl', 'done'),
    push(R6), op(RETURN),
]

# this = SyncApps instance, r2 = loaded XML. Caches tiles + plugin names on the prototype.
PARSE = [
    push(0, 'Array'), op(NEW_OBJECT), store(6),
    push(0, 'Object'), op(NEW_OBJECT), store(7),
    push(R2, 'firstChild'), op(GET_MEMBER), store(3),
    ('lbl', 'findroot'),
    is_undef(R3), ('if', 'save'),
    push(R3, 'nodeName'), op(GET_MEMBER), push('root'), op(EQUALS2), ('if', 'root'),
    push(R3, 'nextSibling'), op(GET_MEMBER), store(3),
    ('jmp', 'findroot'),
    ('lbl', 'root'),
    push(R3, 'firstChild'), op(GET_MEMBER), store(4),
    ('lbl', 'sect'),
    is_undef(R4), ('if', 'save'),
    push(R4, 'nodeName'), op(GET_MEMBER), push('apps'), op(EQUALS2), op(NOT), ('if', 'nextsect'),
    push(R4, 'firstChild'), op(GET_MEMBER), store(5),
    ('lbl', 'app'),
    is_undef(R5), ('if', 'nextsect'),
    push(UNDEF), store(9),
    push(UNDEF), store(10),
    push(R5, 'firstChild'), op(GET_MEMBER), store(11),
    ('lbl', 'field'),
    is_undef(R11), ('if', 'add'),
    push(R11, 'nodeName'), op(GET_MEMBER), op(STORE_REGISTER, b'\x08'), push('native'), op(EQUALS2), op(NOT),
    ('if', 'icon'),
    push(R11, 'firstChild'), op(GET_MEMBER), push('nodeValue'), op(GET_MEMBER), store(9),
    ('lbl', 'icon'),
    push(R8, 'iconPath'), op(EQUALS2), op(NOT), ('if', 'fnext'),
    push(R11, 'firstChild'), op(GET_MEMBER), push('nodeValue'), op(GET_MEMBER), store(10),
    ('lbl', 'fnext'),
    push(R11, 'nextSibling'), op(GET_MEMBER), store(11),
    ('jmp', 'field'),
    ('lbl', 'add'),
    is_undef(R9), ('if', 'nextapp'),
    push(R9, ''), op(EQUALS2), ('if', 'nextapp'),
    is_undef(R10), ('if', 'obj'),
    push(R1, 'rootPath'), op(GET_MEMBER), push(R10), op(ADD2), store(10),
    ('lbl', 'obj'),
    push('installedAppName', R9, 'installedAppLabel', R5, 'attributes'), op(GET_MEMBER),
    push('name'), op(GET_MEMBER), push('iconToLoad', R10, 3), op(INIT_OBJECT),
    push(1, R6, 'push'), op(CALL_METHOD), op(POP),
    push(R7, R9, True), op(SET_MEMBER),
    ('lbl', 'nextapp'),
    push(R5, 'nextSibling'), op(GET_MEMBER), store(5),
    ('jmp', 'app'),
    ('lbl', 'nextsect'),
    push(R4, 'nextSibling'), op(GET_MEMBER), store(4),
    ('jmp', 'sect'),
    ('lbl', 'save'),
    PROTO, push('s2hNative', R7), op(SET_MEMBER),
    PROTO, push('s2hApps', R6), op(SET_MEMBER),
]

# this = XML, r2 = success. One retry; on failure the next visit retries.
ONLOAD = [
    push(R1, 's2hHost'), op(GET_MEMBER), store(3),
    push(R2), ('if', 'ok'),
    push(R1, 's2hTry'), op(GET_MEMBER), ('if', 'fail'),
    push(R1, 's2hTry', 1), op(SET_MEMBER),
    push(TILES_XML, 1, R1, 'load'), op(CALL_METHOD), op(POP),
    ('jmp', 'ret'),
    ('lbl', 'fail'),
    push(R3, 's2hBusy', False), op(SET_MEMBER),
    ('jmp', 'ret'),
    ('lbl', 'ok'),
    push(R1, 1, R3, 's2hParse'), op(CALL_METHOD), op(POP),
    is_undef(R3, '_syncList'), ('if', 'ret'),  # page already closed
    push(R3, 's2hStock'), op(GET_MEMBER), push(1, R3, 's2hMerge'), op(CALL_METHOD),
    push(1, R3, 's2hFill'), op(CALL_METHOD), op(POP),
    ('lbl', 'ret'),
]

# this = SyncApps instance, r2 = Ford's app objects.
FILL = [
    push(R1, 's2hStock', R2), op(SET_MEMBER),
    push(R2, 1, R1, 's2hMerge'), op(CALL_METHOD), push(1, R1, 's2hFill'), op(CALL_METHOD), op(POP),
    is_undef(R1, 's2hApps'), op(NOT), ('if', 'ret'),
    push(R1, 's2hBusy'), op(GET_MEMBER), ('if', 'ret'),
    push(R1, 's2hBusy', True), op(SET_MEMBER),
    push(0, 'XML'), op(NEW_OBJECT), store(3),
    push(R3, 'ignoreWhite', True), op(SET_MEMBER),
    push(R3, 's2hHost', R1), op(SET_MEMBER),
    push(R3, 's2hTry', 0), op(SET_MEMBER),
    push(R3, 'onLoad'), function(ONLOAD, [(2, 'ok')], 4), op(SET_MEMBER),
    push(TILES_XML, 1, R3, 'load'), op(CALL_METHOD), op(POP),
    ('lbl', 'ret'),
]

# this = SyncApps instance, r2 = event name, r3 = row parameters.
EVENT = [
    push(UNDEF), store(4),
    push(R2, 'LeftSelected'), op(EQUALS2), op(NOT), ('if', 'right'),
    push(R3, 'leftAppName'), op(GET_MEMBER), store(4),
    ('jmp', 'check'),
    ('lbl', 'right'),
    push(R2, 'RightSelected'), op(EQUALS2), op(NOT), ('if', 'check'),
    push(R3, 'rightAppName'), op(GET_MEMBER), store(4),
    ('lbl', 'check'),
    is_undef(R4), ('if', 'ford'),
    push(R1, 's2hNative'), op(GET_MEMBER), push(R4), op(GET_MEMBER), push(True), op(EQUALS2), op(NOT),
    ('if', 'install'),
    push(R4, 1, 'Plugins'), op(GET_VARIABLE), push('NativeApplet'), op(NEW_METHOD), op(POP),
    ('jmp', 'ret'),
    ('lbl', 'install'),
    push(R4, INSTALL_APP), op(EQUALS2), op(NOT), ('if', 'ford'),
    dm_is_1(INSTALL_KEY), op(NOT), ('if', 'ford'),
    push(INSTALL_PLUGIN, 1, 'Plugins'), op(GET_VARIABLE), push('NativeApplet'), op(NEW_METHOD), op(POP),
    dm_is_1(STICK_KEY), ('if', 'ret'),
    ('lbl', 'ford'),
    push(R3, R2, 2, R1, 's2hEvt'), op(CALL_METHOD), op(POP),
    ('lbl', 'ret'),
]


def hook_actions():
    items = [
        PROTO, push(UNDEF), op(EQUALS2), ('if', 'done'),
        PROTO, push(MARK), op(GET_MEMBER), push(UNDEF), op(EQUALS2), op(NOT), ('if', 'done'),
        PROTO, push(MARK), PROTO, push('FillTheList'), op(GET_MEMBER), op(SET_MEMBER),
        PROTO, push('s2hEvt'), PROTO, push('getEventFromList'), op(GET_MEMBER), op(SET_MEMBER),
        PROTO, push('s2hMerge'), function(MERGE, [(2, 'objs')], 12), op(SET_MEMBER),
        PROTO, push('s2hParse'), function(PARSE, [(2, 'xml')], 12), op(SET_MEMBER),
        PROTO, push('getEventFromList'), function(EVENT, [(2, 'ev'), (3, 'prm')], 5), op(SET_MEMBER),
        PROTO, push('FillTheList'), function(FILL, [(2, 'objs')], 4), op(SET_MEMBER),
        ('lbl', 'done'),
    ]
    return asm(items) + bytes([END])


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
    if MARK.encode() in body:
        raise SystemExit('already patched')
    anchor = next((t for t in root_tags(body) if t[0] == DO_ACTION), None)
    if not anchor or b'viewClass' not in body[anchor[2]:anchor[3]] or b'SyncApps' not in body[anchor[2]:anchor[3]]:
        raise SystemExit('SyncApps root DoAction not found')
    code = hook_actions()
    check_branches(code, 0, len(code) - 1)
    body[anchor[1]:anchor[1]] = struct.pack('<HI', (DO_ACTION << 6) | 0x3F, len(code)) + code
    if [t for t in root_tags(body)][-1][3] != len(body):
        raise SystemExit('tag walk does not end at EOF')
    out = raw[:4] + struct.pack('<I', len(body) + 8)
    return out + (zlib.compress(bytes(body), 9) if raw[:3] == b'CWS' else bytes(body))


def main(src, dst):
    raw = open(src, 'rb').read()
    out = patch(raw)
    open(dst, 'wb').write(out)
    print('SyncApps.swf crc=%08x size=%d -> crc=%08x size=%d' % (
        zlib.crc32(raw), len(raw), zlib.crc32(out), len(out)))


if __name__ == '__main__':
    main(*sys.argv[1:])
