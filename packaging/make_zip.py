"""Zips a folder's contents: python -I make_zip.py <folder> <zip file> [--folder]

--folder: with the folder itself on top. (Windows PowerShell's own zips have backslashes in their
names, which unpack into one flat folder of odd names on Linux and the Steam Deck.)
"""
import os
import sys
import zipfile

folder, out = os.path.abspath(sys.argv[1]), sys.argv[2]
base = os.path.dirname(folder) if '--folder' in sys.argv else folder
files = sorted(os.path.join(at, name) for at, _, names in os.walk(folder) for name in names)
part = out + '.part'
with zipfile.ZipFile(part, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for path in files:
        z.write(path, os.path.relpath(path, base).replace(os.sep, '/'))
os.replace(part, out)
print('Zip: %s (%.1f MB, %d files)' % (out, os.path.getsize(out) / 1e6, len(files)))
