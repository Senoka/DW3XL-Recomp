"""Write the delta that rebuilds a patched SLUS_206.17 from the one on the disc.

  python -I make_elf_delta.py <original SLUS_206.17> <patched SLUS_206.17> <out file>

The ready-to-play package cannot hold the patched executable: it is the game's own program with
the patches applied. It holds this delta instead, and the first start rebuilds the patched file
from the executable on the player's own disc image (game\\setup.ps1).

The delta is a list of operations that write the patched file from start to end:
  copy     bytes taken from the original (an offset and a length: no data)
  zero     a run of zero bytes
  literal  bytes the original does not have at that place: the patch words, the code the patches
           add and the new program header table
Every byte that equals the original at the same place in memory is a copy, so the literal bytes
are patch content only. The result is checked by rebuilding it here.

File layout, little-endian:
  'DW3D', u32 version (1)
  u32 size and 32-byte SHA-256 of the original
  u32 size and 32-byte SHA-256 of the patched file
  u32 number of operations, then for each: u8 kind, u32 length, and
      kind 0 copy:    u32 offset in the original
      kind 1 literal: the bytes
      kind 2 zero:    nothing more
"""
import hashlib
import re
import struct
import sys
from array import array

KEY = 16


def load_segments(data):
    phoff = struct.unpack_from('<I', data, 28)[0]
    phentsize, phnum = struct.unpack_from('<HH', data, 42)
    out = []
    for k in range(phnum):
        kind, off, va, _, filesz = struct.unpack_from('<5I', data, phoff + k * phentsize)
        if kind == 1 and filesz:
            out.append((va, off, filesz))
    return out


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    a = open(sys.argv[1], 'rb').read()
    b = open(sys.argv[2], 'rb').read()
    n = len(b)
    src = array('i', [-1]) * n  # for each byte of the patched file: its offset in the original, or -1

    # 1. Bytes that sit at the same file offset, or at the same memory address of a segment the
    #    patcher moved within the file.
    shifts = [0]
    original = {va: off for va, off, _ in load_segments(a)}
    for va, off, _ in load_segments(b):
        if va in original and off - original[va] not in shifts:
            shifts.append(off - original[va])
    for shift in shifts:
        lo, hi = max(0, shift), min(n, len(a) + shift)
        if hi <= lo:
            continue
        x = (int.from_bytes(b[lo:hi], 'little') ^ int.from_bytes(a[lo - shift:hi - shift], 'little')).to_bytes(hi - lo, 'little')
        for m in re.finditer(b'\x00+', x):
            s, e = lo + m.start(), lo + m.end()
            if all(v < 0 for v in src[s:e]):
                src[s:e] = array('i', range(s - shift, e - shift))
            else:
                for i in range(s, e):
                    if src[i] < 0:
                        src[i] = i - shift

    # 2. Anything left that is a copy of the original from some other place (16 bytes or more).
    index = {}
    for p in range(0, len(a) - KEY + 1, 4):
        index.setdefault(a[p:p + KEY], p)
    i = 0
    while i + KEY <= n:
        if src[i] >= 0:
            i += 1
            continue
        p = index.get(b[i:i + KEY])
        if p is None or any(src[i + k] >= 0 for k in range(KEY)):
            i += 1
            continue
        k = 0
        while i + k < n and p + k < len(a) and src[i + k] < 0 and b[i + k] == a[p + k]:
            src[i + k] = p + k
            k += 1
        i += k

    # 3. Operations.
    ops = []
    i = 0
    while i < n:
        j = i + 1
        if src[i] >= 0:
            while j < n and src[j] == src[j - 1] + 1:
                j += 1
            ops.append((0, j - i, src[i]))
        else:
            while j < n and src[j] < 0:
                j += 1
            at = i
            for m in re.finditer(b'\x00{16,}', b[i:j]):
                if m.start():
                    if at < i + m.start():
                        ops.append((1, i + m.start() - at, b[at:i + m.start()]))
                ops.append((2, m.end() - m.start(), None))
                at = i + m.end()
            if at < j:
                ops.append((1, j - at, b[at:j]))
        i = j

    out = bytearray(b'DW3D' + struct.pack('<I', 1))
    out += struct.pack('<I', len(a)) + hashlib.sha256(a).digest()
    out += struct.pack('<I', n) + hashlib.sha256(b).digest()
    out += struct.pack('<I', len(ops))
    rebuilt = bytearray()
    counts = [0, 0, 0]
    sizes = [0, 0, 0]
    for kind, length, extra in ops:
        counts[kind] += 1
        sizes[kind] += length
        out += struct.pack('<BI', kind, length)
        if kind == 0:
            out += struct.pack('<I', extra)
            rebuilt += a[extra:extra + length]
        elif kind == 1:
            out += extra
            rebuilt += extra
        else:
            rebuilt += bytes(length)
    if bytes(rebuilt) != b:
        sys.exit('the delta does not rebuild the patched file')
    open(sys.argv[3], 'wb').write(out)
    print('%d operations: %d copies (%d bytes), %d literals (%d bytes), %d zero runs (%d bytes); delta %d bytes'
          % (len(ops), counts[0], sizes[0], counts[1], sizes[1], counts[2], sizes[2], len(out)))


if __name__ == '__main__':
    main()
