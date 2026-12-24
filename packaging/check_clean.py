"""Check that a staged kit holds nothing of the game.

  python -I check_clean.py <staged kit folder> <games/dw3xl folder> [<build folder>]

Three checks:
1. no file of a kind that only game data or builds have (.iso, .elf, .state, .ps2, ...; programs
   and libraries are allowed only under tools/);
2. no file identical to a file taken from or made from the disc (disc/, patched*/, overlays/,
   vu0/, vu1/, irx/, art/, the built ps2run.exe);
3. no 32-byte run of the game's program files (SLUS_206.17, SLUS_202.77, LINKOVL.BNS, KOEISND.IRX,
   USA_FONT.TM2) inside any file outside tools/. Runs of filler (few distinct bytes) are skipped.
Exit code 1 if anything is found.
"""
import hashlib
import os
import sys

BAD_EXT = {'.iso', '.elf', '.state', '.ps2', '.irx', '.tm2', '.pss', '.bns', '.cap', '.dmp', '.wav', '.ppm', '.bin', '.img', '.cso', '.chd', '.obj', '.pdb', '.map'}
BINARY_EXT = {'.exe', '.dll', '.lib', '.a'}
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
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    stage, game = sys.argv[1], sys.argv[2]
    build = sys.argv[3] if len(sys.argv) > 3 else None
    problems = []

    game_hashes = {}
    for sub in sorted(os.listdir(game)):
        folder = os.path.join(game, sub)
        if os.path.isdir(folder) and (sub in ('disc', 'overlays', 'vu0', 'vu1', 'irx', 'art') or sub.startswith('patched')):
            for path in walk(folder):
                if os.path.basename(path) == 'edits.txt':
                    continue
                game_hashes[digest(path)] = path
    if build and os.path.isdir(build):
        for path in walk(build):
            if os.path.basename(path).lower().startswith('ps2run') and path.lower().endswith('.exe'):
                game_hashes[digest(path)] = path

    needles = {}
    for rel in ('disc/SLUS_206.17', 'disc/SLUS_202.77', 'disc/LINKOVL.BNS', 'art/USA_FONT.TM2', *(('irx/' + n) for n in (sorted(os.listdir(os.path.join(game, 'irx'))) if os.path.isdir(os.path.join(game, 'irx')) else ()))):
        path = os.path.join(game, rel)
        if not os.path.exists(path):
            continue
        data = open(path, 'rb').read()
        for off in range(0, len(data) - RUN + 1, STEP):
            run = data[off:off + RUN]
            if len(set(run)) >= 12:
                needles.setdefault(run[:8], []).append((run, rel, off))
    print('%d game files hashed, %d byte runs to look for' % (len(game_hashes), sum(len(v) for v in needles.values())))

    count = scanned = 0
    for path in walk(stage):
        rel = os.path.relpath(path, stage).replace('\\', '/')
        ext = os.path.splitext(path)[1].lower()
        count += 1
        in_tools = rel.startswith('tools/')
        if ext in BAD_EXT or (ext in BINARY_EXT and not in_tools):
            problems.append('%s: a %s file does not belong in the kit' % (rel, ext))
        if os.path.basename(path).upper().startswith(('SLUS_', 'SLES_', 'SLPM_', 'SCUS_')):
            problems.append('%s: named like a game executable' % rel)
        h = digest(path)
        if h in game_hashes:
            problems.append('%s: identical to %s' % (rel, game_hashes[h]))
        if in_tools:
            continue
        data = open(path, 'rb').read()
        scanned += 1
        hit = None
        # Every 8-byte window of the file against the first 8 bytes of each run (the runs start
        # every 16 bytes, so any 48-byte copy of game data holds at least one whole run).
        for at in range(0, len(data) - RUN + 1):
            found = needles.get(data[at:at + 8])
            if not found:
                continue
            for run, source, off in found:
                if data[at:at + RUN] == run:
                    hit = (at, source, off)
                    break
            if hit:
                break
        if hit:
            problems.append('%s: bytes at 0x%X match %s at 0x%X' % (rel, hit[0], hit[1], hit[2]))
    print('%d files in the kit, %d scanned byte by byte (tools/ holds third-party programs only)' % (count, scanned))
    if problems:
        print('NOT CLEAN:')
        for p in problems:
            print('  ' + p)
        sys.exit(1)
    print('clean: no game files or game data found')


if __name__ == '__main__':
    main()
