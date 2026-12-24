"""Turn the recorded vector-unit programs into recipes that hold no game data.

  python -I make_vu_recipes.py <games/dw3xl folder> <out recipes.json>

Every snapshot in vu1/ and vu0/ (the VU code memory saved while playing, which vurecomp compiles
ahead of time) is described as a list of copies from files on the disc: (offset in the snapshot,
source file, offset in that file, length). The rest of a snapshot is zero. The recipe file holds
offsets, lengths and checksums only, so it can be shared; kit/vu_rebuild.py turns it back into
the snapshots on a machine that has the disc's files.

Fails if any byte of a snapshot is not found in the disc files, and checks each recipe by
rebuilding the snapshot from it.
"""
import hashlib
import json
import os
import sys

SOURCES = ('SLUS_206.17', 'LINKOVL.BNS')
KEY = 16


def sha256(data):
    return hashlib.sha256(data).hexdigest().upper()


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    game, out_path = sys.argv[1], sys.argv[2]
    blobs = [open(os.path.join(game, 'disc', name), 'rb').read() for name in SOURCES]
    index = {}
    zero = bytes(KEY)
    for sid, data in enumerate(blobs):
        for off in range(0, len(data) - KEY + 1, 4):
            key = data[off:off + KEY]
            if key == zero:
                continue
            found = index.setdefault(key, [])
            if len(found) < 64:
                found.append((sid, off))

    programs = []
    copied = 0
    for sub in ('vu1', 'vu0'):
        folder = os.path.join(game, sub)
        if not os.path.isdir(folder):
            continue
        for name in sorted(os.listdir(folder)):
            if not name.endswith('.bin'):
                continue
            target = open(os.path.join(folder, name), 'rb').read()
            ops = []
            at = 0
            while at < len(target):
                key = target[at:at + KEY]
                best = None
                for sid, off in index.get(key, ()) if len(key) == KEY else ():
                    src = blobs[sid]
                    length = KEY
                    limit = min(len(target) - at, len(src) - off)
                    while length + 8 <= limit and src[off + length:off + length + 8] == target[at + length:at + length + 8]:
                        length += 8
                    if best is None or length > best[2]:
                        best = (sid, off, length)
                if best:
                    ops.append([at, best[0], best[1], best[2]])
                    copied += best[2]
                    at += best[2]
                    continue
                step = min(8, len(target) - at)
                if target[at:at + step] != bytes(step):
                    sys.exit('%s/%s: bytes at 0x%04X are not in the disc files; it cannot be shared as a recipe' % (sub, name, at))
                at += step
            rebuilt = bytearray(len(target))
            for dst, sid, off, length in ops:
                rebuilt[dst:dst + length] = blobs[sid][off:off + length]
            if bytes(rebuilt) != target:
                sys.exit('%s/%s: the recipe does not rebuild the snapshot' % (sub, name))
            programs.append({'dir': sub, 'name': name, 'size': len(target), 'sha256': sha256(target), 'ops': ops})

    recipe = {
        'about': 'Copy lists that rebuild the recorded VU programs from the disc files named in sources. No game data.',
        'sources': [{'file': name, 'sha256': sha256(data)} for name, data in zip(SOURCES, blobs)],
        'programs': programs,
    }
    with open(out_path, 'w', encoding='utf-8', newline='\n') as out:
        json.dump(recipe, out, separators=(',', ':'))
        out.write('\n')
    print('%d programs, %d bytes copied from the disc files -> %s' % (len(programs), copied, out_path))


if __name__ == '__main__':
    main()
