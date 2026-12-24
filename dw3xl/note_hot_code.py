"""note_hot_code.py: which code runs hot, for the compiler (notes/hot.profdata; ps2-web-recomp/CMakeLists.txt PS2_PROFILE_DATA).
Builds a program that takes notes (build/note), plays the start, a Musou and two Empires battles with it, without a window or
sound, and puts the notes together. With --llvm <llvm-mingw folder> the same for the compiler the packages come with
(notes/hot-gnu.profdata: its names for things differ, so it needs notes of its own). Worth doing again after bigger changes; old notes still work for what stayed the same."""
import glob, os, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
W = os.path.dirname(os.path.dirname(os.path.abspath(__file__))).replace('\\', '/'); G = W + '/ps2-web-recomp/games/dw3xl'; LLVM = sys.argv[sys.argv.index('--llvm') + 1].replace('\\', '/') if '--llvm' in sys.argv else ''; B = W + ('/build/note-gnu' if LLVM else '/build/note'); N = B + '/notes'; D = W + '/discs/'
cmd = B + '.cmd'
open(cmd, 'w').write('\r\n'.join(['@echo off', 'call "%s\\env.cmd" || exit /b 1' % W.replace('/', '\\'),
    'cmake -S "%s/ps2-web-recomp" -B "%s" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=%s -DCMAKE_CXX_COMPILER=%s -DPS2_PROFILE_NOTE=ON -DPS2_GENERATED="%s/ps2-web-recomp/generated/dw3xl" -DPS2_WGPU_DIR="%s/tools/wgpu" -DPS2_WGPU_SHARED=ON -DSDL2_DIR="%s/tools/SDL2-2.32.10/cmake" %s > nul || exit /b 1' % (W, B, *((LLVM + '/bin/clang.exe', LLVM + '/bin/clang++.exe') if LLVM else ('clang', 'clang++')), W, W, W, '' if LLVM else '-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld'),
    'ninja -C "%s" ps2run' % B]))
if subprocess.run(['cmd', '/d', '/c', cmd.replace('/', '\\')], stdout=subprocess.DEVNULL, creationflags=0x4000).returncode: sys.exit('the program that takes notes could not be built')
shutil.rmtree(N, ignore_errors=True); os.makedirs(N)
START = ' '.join('%d:start' % f for f in range(300, 3601, 150)) + ' 4420:cross 4600:cross 4800:start '
MUSOU = START + '5120:cross 5290:cross 5450:cross 5620:cross 5800:cross 5980:cross 6160:start 6330:start 6500:cross'
EMPIRES = START + '5080:up 5160:cross 6300:start 6360:cross 7100:start 7300:start'
def play(job):
    name, frames, keys, more = job; ini = N + '/%s.ini' % name
    open(ini, 'w').write('scale=1\nunit_limit=1000\nbattle_size=1000\nview_distance=5\nsoldier_distance=0\nsquad_size=5\nsoldier_fighters=0\nwidescreen=1\nee_rate=600\nfsr=1\n')
    env = dict(os.environ, PS2_UNCAP='1', PS2_HOLD60='0', PS2_DW3_BOT='1', LLVM_PROFILE_FILE=N + '/%s.profraw' % name, PATH=W + '/tools/SDL2-2.32.10/lib/x64;' + W + '/tools/wgpu/lib;' + os.environ['PATH'], **more)
    a = [B + '/ps2run.exe', G + '/patched/SLUS_206.17', '--patches', G + '/patches.txt', '--settings', ini, '--disc', D + 'Dynasty Warriors 3 - Xtreme Legends (USA).iso', '--original-disc', D + 'Dynasty Warriors 3 (USA) (En,Ja).iso', '--memcard', N + '/%s.ps2' % name, '--run', str(frames)]
    for k in keys.split(): a += ['--press', k]
    return name, subprocess.run(a, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, creationflags=0x4000).returncode
fight = lambda land: {'PS2_EMP_BATTLE': land, 'PS2_EMP_SEED': '3', 'PS2_EMP_FULL': '1', 'PS2_EMP_PLAY': '0', 'PS2_EMP_MEN': '1000'}
with ThreadPoolExecutor(3) as x: print(*x.map(play, [('musou', 8600, MUSOU, {}), ('empires1', 8300, EMPIRES, fight('5,0')), ('empires2', 8600, EMPIRES, fight('6,0'))]))
os.makedirs(W + '/notes', exist_ok=True)
sys.exit(subprocess.run([(LLVM or W + '/tools/llvm') + '/bin/llvm-profdata.exe', 'merge', '--sparse', '-o', W + ('/notes/hot-gnu.profdata' if LLVM else '/notes/hot.profdata')] + glob.glob(N + '/*.profraw')).returncode)
