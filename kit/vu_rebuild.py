"""Rebuild the vector-unit program snapshots from your own disc files.

  python -I vu_rebuild.py <vu_recipes.json> <games/dw3xl folder>

The recipes list, for each program the game was seen to run, which bytes of SLUS_206.17 and
LINKOVL.BNS make it up. The snapshots land in <folder>/vu1 and <folder>/vu0, where the build
compiles them ahead of time. Each one is checked against its checksum.
"""
import hashlib
import json
import os
import sys


def sha256(data):
    return hashlib.sha256(data).hexdigest().upper()


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    recipe = json.load(open(sys.argv[1], encoding='utf-8'))
    game = sys.argv[2]
    blobs = []
    for source in recipe['sources']:
        path = os.path.join(game, 'disc', source['file'])
        data = open(path, 'rb').read()
        if sha256(data) != source['sha256']:
            sys.exit('%s is not the version these recipes were made for' % path)
        blobs.append(data)
    written = 0
    for program in recipe['programs']:
        image = bytearray(program['size'])
        for dst, sid, off, length in program['ops']:
            image[dst:dst + length] = blobs[sid][off:off + length]
        if sha256(bytes(image)) != program['sha256']:
            sys.exit('%s/%s did not rebuild correctly' % (program['dir'], program['name']))
        folder = os.path.join(game, program['dir'])
        os.makedirs(folder, exist_ok=True)
        path = os.path.join(folder, program['name'])
        if not os.path.exists(path) or open(path, 'rb').read() != bytes(image):
            with open(path, 'wb') as out:
                out.write(image)
            written += 1
    print('%d vector-unit programs rebuilt (%d written)' % (len(recipe['programs']), written))


if __name__ == '__main__':
    main()
