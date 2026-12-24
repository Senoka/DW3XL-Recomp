"""Write DW3 XL's five overlays as code-window images for eerecomp --overlays.

LINKOVL.BNS holds MWo3 entries: a 0x80-byte header (magic, id, load address,
code size, data size, bss size, ctor start, ctor end, name at +0x20) followed
by code and data. The game reads each entry whole to its load address, header
included, so the image is header + code + data placed at that address.

  python -I make_overlays.py <LINKOVL.BNS> <out dir>

Files are named <base>_<name>.bin, the form eerecomp reads.
"""
import os
import struct
import sys


def main() -> None:
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    data = open(sys.argv[1], 'rb').read()
    out = sys.argv[2]
    os.makedirs(out, exist_ok=True)
    at = 0
    while at + 0x80 <= len(data) and data[at:at + 4] == b'MWo3':
        ident, base, code, init, bss = struct.unpack_from('<5I', data, at + 4)
        name = data[at + 0x20:at + 0x60].split(b'\0')[0].decode('ascii')
        size = 0x80 + code + init
        image = data[at:at + size]
        image += b'\0' * (-len(image) % 4)
        path = os.path.join(out, '%08X_%s.bin' % (base, os.path.splitext(name)[0]))
        open(path, 'wb').write(image)
        print('%d %-12s base %08X  %6X bytes  bss %X  -> %s' % (ident, name, base, len(image), bss, os.path.basename(path)))
        at += (size + 0x7FF) & ~0x7FF
    if at == 0:
        sys.exit('no MWo3 entries found')


if __name__ == '__main__':
    main()
