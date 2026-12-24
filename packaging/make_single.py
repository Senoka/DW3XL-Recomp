"""The one-file download: python -I make_single.py <program> <zip> <out.exe>

The setup window's program with the package's zip behind it. Started like that, it offers to install
itself (launcher/src/install.cpp). RecompLauncher uses the zip, never this file.
"""
import sys

program, package = open(sys.argv[1], 'rb').read(), open(sys.argv[2], 'rb').read()
assert package[-22:-18] == b'PK\x05\x06'
open(sys.argv[3], 'wb').write(program + package)
print('One file: %s (%.1f MB)' % (sys.argv[3], (len(program) + len(package)) / 1e6))
