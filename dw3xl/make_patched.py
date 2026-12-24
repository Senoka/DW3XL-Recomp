"""Applies the pnach sections listed in dw3xl/sections.txt to SLUS_206.17 (see patch_elf.py).

  python -I make_patched.py

Output: games/dw3xl/patched/SLUS_206.17 (translated and booted) and games/dw3xl/patches.txt (the
runtime patch list). With no sections listed, the original executable is copied as is.
"""
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
GAME = os.path.join(os.path.dirname(HERE), 'ps2-web-recomp', 'games', 'dw3xl')
PNACH = os.path.join(HERE, 'user_SLUS-20617_C22D5152.pnach')

listing = os.path.join(HERE, 'sections.txt')
suffix = os.environ.get('DW3_OUT_SUFFIX', '')   # (another name: a test copy beside the playable one)
sections = [l.strip() for l in open(listing, encoding='utf-8-sig') if l.strip() and not l.startswith('#')]
out_dir = os.path.join(GAME, 'patched' + suffix)
os.makedirs(out_dir, exist_ok=True)
src, dst, lst = os.path.join(GAME, 'disc', 'SLUS_206.17'), os.path.join(out_dir, 'SLUS_206.17'), os.path.join(GAME, 'patches%s.txt' % suffix)
if not sections:
    shutil.copyfile(src, dst)
    open(lst, 'w').close()
    print('no pnach sections: original executable')
    sys.exit(0)
pnach = PNACH
# "Onscreen Limit (generated)\N Onscreen": built from the 128 section by make_onscreen.py.
generated = [s for s in sections if s.startswith('Onscreen Limit (generated)\\')]
if generated:
    capacity = int(generated[0].split('\\')[1].split()[0])
    section = os.path.join(out_dir, 'onscreen_generated.pnach')
    subprocess.run([sys.executable, '-I', os.path.join(HERE, 'make_onscreen.py'), PNACH, str(capacity), section], check=True)
    pnach = os.path.join(out_dir, 'combined.pnach')
    with open(pnach, 'w', encoding='utf-8') as out:
        out.write(open(PNACH, encoding='utf-8', errors='replace').read())
        out.write('\n')
        out.write(open(section, encoding='utf-8').read())
args = [sys.executable, '-I', os.path.join(HERE, 'patch_elf.py'), pnach, src, dst, lst]
args.append('--squad-100')   # room for any squad size
for s in sections:
    args += ['--section', s]
sys.exit(subprocess.run(args).returncode)
