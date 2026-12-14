#!/usr/bin/env python3
"""Create / check / decode the tagged log area used by the core 3 diagnostic."""
import struct, sys
BLK, HDR = 4096, struct.Struct('<12sIQII'); MAGIC = b'BC250DIAG3\0\0'
def create(path, n, token):
    with open(path, 'wb') as f:
        for i in range(n): f.write(HDR.pack(MAGIC, i, token, 0, 0).ljust(BLK, b'\0'))
def blocks(path):
    with open(path, 'rb') as f:
        i = 0
        while (b := f.read(BLK)) and len(b) == BLK:
            m, idx, tok, ln, kind = HDR.unpack_from(b)
            if m != MAGIC or idx != i: raise SystemExit(f'block {i}: bad tag')
            yield i, kind, b[HDR.size:HDR.size + ln]; i += 1
def dump(path):
    out = b''
    for i, kind, pay in blocks(path):
        if i == 0 and kind == 1:
            print('# state: next_step=%d running=%d boots=%d next_blk=%d complete=%d crashes=%d' % struct.unpack('<6I', pay[:24]), file=sys.stderr)
        elif kind == 2: out += pay
    sys.stdout.write(out.decode(errors='replace'))
if __name__ == '__main__':
    a = sys.argv
    if a[1] == 'create': create(a[2], int(a[3]), int(a[4], 16))
    elif a[1] == 'dump': dump(a[2])
    else: sys.exit(__doc__)
