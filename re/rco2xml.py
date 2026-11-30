#!/usr/bin/env python3
"""Decode a PS Vita .rco (CXML "RCOF") into XML, and extract its embedded files.

usage: rco2xml.py <file.rco> <out-dir>

Writes <out-dir>/<name>.xml and <out-dir>/files/ (each embedded file, zlib-inflated when it
is compressed, named after its element id).

Layout (all little-endian): "RCOF", version, then (offset, size) for the tree, id-string table,
id-int table, string table, wstring table, hash table, int-array table, float-array table and
file table. Each element is 7 words (name, attr count, parent, prev, next, first child, last
child) followed by 16-byte attributes (name, type, two words of value).
"""
import struct
import sys
import os
import zlib
from xml.sax.saxutils import quoteattr

TABLES = ['tree', 'idstr', 'idint', 'str', 'wstr', 'hash', 'intarr', 'floatarr', 'file']


def main(src, out):
    data = open(src, 'rb').read()
    if data[:4] != b'RCOF':
        sys.exit('not an RCOF file')
    version = struct.unpack_from('<I', data, 4)[0]
    t = {}
    for i, name in enumerate(TABLES):
        off, size = struct.unpack_from('<II', data, 8 + i * 8)
        t[name] = data[off:off + size]

    def cstr(table, off):
        end = table.index(b'\0', off)
        return table[off:end].decode('utf8', 'replace')

    def idstr(off):
        # id-string entries: (element offset word, then the string)
        return cstr(t['idstr'], off + 4)

    def idint(off):
        return '0x%08X' % struct.unpack_from('<I', t['idint'], off + 4)[0]

    os.makedirs(os.path.join(out, 'files'), exist_ok=True)
    for old in os.listdir(os.path.join(out, 'files')):
        os.remove(os.path.join(out, 'files', old))
    base = os.path.splitext(os.path.basename(src))[0]
    lines = ['<?xml version="1.0" encoding="utf-8"?>', f'<!-- {base}.rco, RCOF version 0x{version:x} -->']
    files = []

    def value(atype, a, b, elem_id):
        if atype == 1:
            return str(struct.unpack('<i', struct.pack('<I', a))[0])
        if atype == 2:
            return repr(round(struct.unpack('<f', struct.pack('<I', a))[0], 6))
        if atype == 3:
            return t['str'][a:a + b].decode('utf8', 'replace')
        if atype == 4:
            return t['wstr'][a * 2:a * 2 + b * 2].decode('utf-16le', 'replace')
        if atype == 5:
            return '0x%08X' % struct.unpack_from('<I', t['hash'], a)[0] if a + 4 <= len(t['hash']) else f'hash@{a}'
        if atype == 6:
            return ','.join(str(v) for v in struct.unpack_from(f'<{b}i', t['intarr'], a * 4))
        if atype == 7:
            return ','.join(repr(round(v, 6)) for v in struct.unpack_from(f'<{b}f', t['floatarr'], a * 4))
        if atype == 8:
            files.append((elem_id, a, b))
            return f'file:{a:#x}+{b:#x}'
        if atype == 9:
            return idstr(a)
        if atype == 10:
            return idstr(a) if a != 0xFFFFFFFF else ''
        if atype == 11:
            return idint(a)
        if atype == 12:
            return idint(a) if a != 0xFFFFFFFF else ''
        return f'?{atype}:{a:#x},{b:#x}'

    def walk(off, depth):
        tree = t['tree']
        name_off, nattr, parent, prev, nxt, first, last = struct.unpack_from('<IiiiiII', tree, off)
        name = cstr(t['str'], name_off)
        attrs = []
        elem_id = None
        raw = []
        for i in range(nattr):
            an, atype, a, b = struct.unpack_from('<IIII', tree, off + 28 + i * 16)
            raw.append((cstr(t['str'], an), atype, a, b))
        for an, atype, a, b in raw:
            if an == 'id' and atype in (9, 10, 11, 12):
                elem_id = value(atype, a, b, None)
        for an, atype, a, b in raw:
            attrs.append(f'{an}={quoteattr(value(atype, a, b, elem_id))}')
        pad = '  ' * depth
        open_tag = f'{pad}<{name}' + (' ' + ' '.join(attrs) if attrs else '')
        if first == 0xFFFFFFFF:
            lines.append(open_tag + '/>')
        else:
            lines.append(open_tag + '>')
            child = first
            while child != 0xFFFFFFFF:
                walk(child, depth + 1)
                child = struct.unpack_from('<I', tree, child + 16)[0]
            lines.append(f'{pad}</{name}>')

    walk(0, 0)
    open(os.path.join(out, base + '.xml'), 'w').write('\n'.join(lines) + '\n')

    n = 0
    for elem_id, off, size in files:
        blob = t['file'][off:off + size]
        try:
            blob = zlib.decompress(blob)
        except zlib.error:
            pass
        ext = {b'MIG.': '.gim', b'GXT\0': '.gxt', b'\x89PNG': '.png', b'\xff\xd8\xff\xe0': '.jpg', b'RIFF': '.wav', b'<?xm': '.xml'}.get(blob[:4], '.bin')
        safe = (elem_id or f'file_{off:x}').replace('/', '_')
        if os.path.exists(os.path.join(out, 'files', safe + ext)):
            safe += f'_{off:x}'
        open(os.path.join(out, 'files', safe + ext), 'wb').write(blob)
        n += 1
    print(f'{base}: {len(lines) - 2} xml lines, {n} files')


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2])
