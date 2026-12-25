"""Check a staged ready-to-play package.

  python -I check_play.py <staged folder> --game <games/dw3xl folder> [--game <another>]
                          [--private-file <text file, one private string per line>]

Nothing made from the game may be in it: the setup makes the game on the player's PC. The engine
and the setup window are ours; SDL2, wgpu-native and the compiler (game/make/llvm) are other projects'.
1. no file of a kind that only game data has (.iso, .elf, .state, .ps2, .bin, ...), no file named
   like a game executable, and no program or library that is not on the list below;
2. no file identical to a file taken from or made from the disc (disc/, patched*/, overlays/,
   vu0/, vu1/, irx/, art/ of the game folders given);
3. no 32-byte run of the game's program files (SLUS_206.17, SLUS_202.77, LINKOVL.BNS, KOEISND.IRX,
   USA_FONT.TM2) inside any file of ours, compiled ones included. (Tables of numbers that many
   programs have, such as the powers of ten, do not count.)
4. none of the private strings in any file, programs included: searched without regard to case,
   as plain text and as UTF-16.
Exit code 1 if anything is found.
"""
import hashlib
import os
import struct
import sys

BAD_EXT = {'.iso', '.elf', '.state', '.ps2', '.irx', '.tm2', '.pss', '.bns', '.cap', '.dmp', '.wav', '.ppm', '.bin', '.img', '.cso', '.chd', '.obj', '.pdb', '.map', '.pnach', '.lib', '.a'}
PROGRAMS = {'.exe', '.dll'}
WINDOW = 'dynasty warriors 3 xtreme legends.exe'     # the setup window (launcher/src)
ALLOWED_PROGRAMS = {WINDOW, 'game/sdl2.dll', 'game/wgpu_native.dll', 'game/libunwind.dll', 'game/dw3_dlss.dll', 'game/nvngx_dlss.dll', 'game/dxcompiler.dll', 'game/dxil.dll', 'game/make/bin/eerecomp.exe', 'game/make/bin/vurecomp.exe', 'game/make/bin/ioprecomp.exe'}
COMPILER = 'game/make/llvm/'
def needs(data):
    """The DLLs a program loads as it starts."""
    pe = struct.unpack_from('<I', data, 0x3C)[0]
    count, optional = struct.unpack_from('<H', data, pe + 6)[0], struct.unpack_from('<H', data, pe + 20)[0]
    parts = [struct.unpack_from('<IIII', data, pe + 24 + optional + 40 * i + 8) for i in range(count)]
    def at(address):
        return next(address - va + raw for size, va, held, raw in parts if va <= address < va + max(size, held))
    table = struct.unpack_from('<I', data, pe + 24 + (112 if struct.unpack_from('<H', data, pe + 24)[0] == 0x20B else 96) + 8)[0]
    names = []
    while table:
        name = struct.unpack_from('<I', data, at(table) + 12)[0]
        if not name:
            break
        names.append(data[at(name):data.index(b'\0', at(name))].decode().lower())
        table += 20
    return names


def part_of_windows(name):
    if name.startswith(('api-ms-win-', 'ext-ms-')):
        return True
    if name.startswith(('vcruntime', 'msvcp', 'concrt', 'vcomp')):
        return False     # (often there, but only because some other program brought it)
    return os.path.exists(os.path.join(os.environ.get('SystemRoot', 'C:\\Windows'), 'System32', name))


def common():
    """CRC-32's table and the powers of ten, which are in most programs."""
    crc = []
    for n in range(256):
        for _ in range(8):
            n = n >> 1 ^ (0xEDB88320 if n & 1 else 0)
        crc.append(n)
    data = struct.pack('<256I', *crc) + bytes(8) + struct.pack('<23d', *(float('1e%d' % n) for n in range(23)))
    data += struct.pack('<10d', *(float('1e%d' % n) for n in (16, 32, 64, 128, 256, -16, -32, -64, -128, -256)))
    return {data[i:i + 32] for i in range(0, len(data) - 31, 4)}


COMMON = common()
PUBLIC = b'senoka/dw3xl-recomp'
RUN = 32
STEP = 16


def digest(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def walk(folder):
    for base, _, files in os.walk(folder):
        for name in files:
            yield os.path.join(base, name)


def main():
    args = sys.argv[1:]
    if not args:
        sys.exit(__doc__)
    stage = args.pop(0)
    games, private = [], []
    while args:
        flag = args.pop(0)
        if flag == '--game' and args:
            games.append(args.pop(0))
        elif flag == '--private-file' and args:
            for line in open(args.pop(0), encoding='utf-8-sig'):
                if len(line.strip()) >= 4:
                    private.append(line.strip())
        else:
            sys.exit(__doc__)
    problems, notes = [], []

    game_hashes = {}
    needles = {}
    for game in games:
        for sub in sorted(os.listdir(game)):
            folder = os.path.join(game, sub)
            if os.path.isdir(folder) and (sub in ('disc', 'overlays', 'vu0', 'vu1', 'irx', 'art') or sub.startswith('patched')):
                for path in walk(folder):
                    if os.path.basename(path) != 'edits.txt':
                        game_hashes[digest(path)] = path
        for rel in ('disc/SLUS_206.17', 'disc/SLUS_202.77', 'disc/LINKOVL.BNS', 'art/USA_FONT.TM2', *(('irx/' + n) for n in (sorted(os.listdir(os.path.join(game, 'irx'))) if os.path.isdir(os.path.join(game, 'irx')) else ()))):
            path = os.path.join(game, rel)
            if not os.path.exists(path):
                continue
            data = open(path, 'rb').read()
            for off in range(0, len(data) - RUN + 1, STEP):
                run = data[off:off + RUN]
                if len(set(run)) >= 12 and run not in COMMON:
                    needles.setdefault(run[:8], {})[run] = (rel, off)
    print('%d game files hashed, %d byte runs to look for, %d private strings' % (len(game_hashes), sum(len(v) for v in needles.values()), len(private)))

    forms = []
    for text in private:
        low = text.lower()
        forms.append((text, low.encode('utf-8')))
        forms.append((text, low.encode('utf-16-le')))
        if '\\' in low:
            forms.append((text, low.replace('\\', '/').encode('utf-8')))
            forms.append((text, low.replace('\\', '\\\\').encode('utf-8')))

    count = 0
    for path in walk(stage):
        rel = os.path.relpath(path, stage).replace('\\', '/')
        ext = os.path.splitext(path)[1].lower()
        count += 1
        if ext in BAD_EXT and not (ext == '.a' and rel.startswith('game/make/')):
            problems.append('%s: a %s file does not belong in the package' % (rel, ext))
        if ext in PROGRAMS and rel.lower() not in ALLOWED_PROGRAMS and not rel.startswith(COMPILER + 'bin/'):
            problems.append('%s: a program that is not on the list' % rel)
        if os.path.basename(path).upper().startswith(('SLUS_', 'SLES_', 'SLPM_', 'SCUS_')):
            problems.append('%s: named like a game executable' % rel)
        if digest(path) in game_hashes:
            problems.append('%s: identical to %s' % (rel, game_hashes[digest(path)]))
        data = open(path, 'rb').read()

        # (the project's public address may name its owner's GitHub account)
        low = data.lower().replace(PUBLIC, b'')
        for text, form in forms:
            if form in low:
                problems.append('%s: holds a private string (%d characters, starts "%s")' % (rel, len(text), text[:2]))
                break

        if os.path.splitext(rel)[1].lower() in PROGRAMS:
            for name in needs(data):
                if not part_of_windows(name) and not os.path.exists(os.path.join(os.path.dirname(path), name)):
                    problems.append('%s: needs %s, which is not in the package' % (rel, name))

        third_party = rel.startswith(COMPILER) or rel.lower() in ('game/sdl2.dll', 'game/wgpu_native.dll', 'game/libunwind.dll', 'game/nvngx_dlss.dll', 'game/dxcompiler.dll', 'game/dxil.dll')
        if third_party:
            continue
        hits = 0
        first = None
        at = 0
        end = len(data) - RUN + 1
        while at < end:
            found = needles.get(data[at:at + 8])
            if found:
                where = found.get(data[at:at + RUN])
                if where:
                    hits += 1
                    first = first or (at, where)
                    at += RUN
                    continue
            at += 1
        if hits:
            line = '%s: %d runs of 32 bytes match the game, the first at 0x%X (%s at 0x%X)' % (rel, hits, first[0], first[1][0], first[1][1])
            problems.append(line)

    print('%d files in the package' % count)
    for n in notes:
        print('note: ' + n)
    if problems:
        print('NOT CLEAN:')
        for p in problems:
            print('  ' + p)
        sys.exit(1)
    print('clean: nothing of the game, no private strings')


if __name__ == '__main__':
    main()
