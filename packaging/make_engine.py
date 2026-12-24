"""Collects what the setup needs to make the game on the player's PC, into <out> (the package's game\\make).

  python -I make_engine.py <out> --llvm <llvm-mingw folder> [--jobs n]

No code of the game goes in: the engine is compiled here (without generated code), and the setup
(launcher/src/maker.cpp) translates the game's program from the player's own disc, compiles that with
the small compiler collected here and links it to the engine.

  bin/        eerecomp, vurecomp and ioprecomp, the translators
  engine/     the engine as a library and objects, the headers translated code includes
  llvm/       of llvm-mingw (https://github.com/mstorsjo/llvm-mingw) only what is used; all of it may be passed on
  recipe/     entries.txt, edits.txt, vu.txt (which bytes of the disc's files make up the vector-unit programs)
  id.txt      changes when any of this does: compiled parts of an older version are then not reused

Needs CMake and Ninja on the PATH, and generated code in ps2-web-recomp/generated/dw3xl (to see which
headers it includes).
"""
import glob
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.dirname(HERE).replace('\\', '/')
ENGINE = PROJ + '/ps2-web-recomp'
BUILD = PROJ + '/build/engine'
GAME = ENGINE + '/games/dw3xl'
args = sys.argv[1:]
llvm = os.path.realpath(args[args.index('--llvm') + 1]).replace('\\', '/')
jobs = args[args.index('--jobs') + 1] if '--jobs' in args else str(max(1, (os.cpu_count() or 4) // 2))
out = os.path.abspath(args[0]).replace('\\', '/')
CLANG = llvm + '/bin/clang++.exe'
NOTES = PROJ + '/notes/hot-gnu.profdata'   # which code runs hot (dw3xl/note_hot_code.py --llvm ...)
if not os.path.exists(NOTES):
    sys.exit('notes/hot-gnu.profdata is missing: dw3xl/note_hot_code.py --llvm ' + llvm)
# (the same words are in launcher/src/maker.cpp)
FLAGS = ['-DNTDDI_VERSION=0x0A00000C', '-DPS2_GPU', '-D_WIN32_WINNT=0x0A00', '-O3', '-DNDEBUG', '-std=gnu++20']
LIBRARIES = ['lib%s.a' % n for n in ('advapi32', 'c++', 'comdlg32', 'dbghelp', 'dwmapi', 'gdi32', 'kernel32', 'm', 'mingw32', 'mingwex', 'moldname', 'msvcrt', 'ntdll', 'ole32', 'oleaut32', 'psapi',
                                     'pthread', 'shell32', 'synchronization', 'unwind', 'user32', 'uuid', 'winmm', 'winspool', 'ucrt', 'ucrtbase')] + ['crt2.o', 'crtbegin.o', 'crtend.o']


def run(words, folder=PROJ):
    done = subprocess.run(words, cwd=folder, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding='utf-8', errors='replace', creationflags=0x4000)
    if done.returncode:
        sys.exit(' '.join(words)[:300] + '\n' + done.stdout[-3000:])
    return done.stdout


def copy(source, name):
    target = out + '/' + name
    os.makedirs(os.path.dirname(target), exist_ok=True)
    shutil.copyfile(source, target)


if os.path.isdir(out):
    shutil.rmtree(out)
os.makedirs(out)

maps = ' '.join('"-ffile-prefix-map=%s=%s"' % pair for pair in ((ENGINE, 'engine'), (llvm, 'llvm')))
run(['cmake', '-S', ENGINE, '-B', BUILD, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_C_COMPILER=%s/bin/clang.exe' % llvm, '-DCMAKE_CXX_COMPILER=' + CLANG, '-DCMAKE_CXX_FLAGS=' + maps,
     '-DPS2_GENERATED=%s/generated/dw3xl' % ENGINE, '-DPS2_PROFILE_DATA=' + NOTES, '-DPS2_WGPU_DIR=%s/tools/wgpu' % PROJ, '-DPS2_WGPU_SHARED=ON', '-DSDL2_DIR=%s/tools/SDL2-2.32.10/cmake' % PROJ])
hosts = re.findall(r'^(CMakeFiles/ps2run\.dir/host[^:]*\.obj):', run(['ninja', '-C', BUILD, '-t', 'targets', 'all']), re.M)
run(['ninja', '-C', BUILD, '-j', jobs, 'libps2runtime.a', 'eerecomp.exe', 'vurecomp.exe', 'ioprecomp.exe', *hosts])
for name in ('eerecomp.exe', 'vurecomp.exe', 'ioprecomp.exe'):
    copy(BUILD + '/' + name, 'bin/' + name)
copy(BUILD + '/libps2runtime.a', 'engine/libps2runtime.a')
copy(NOTES, 'engine/hot.profdata')
for path in hosts:
    copy(BUILD + '/' + path, 'engine/host/' + os.path.basename(path).replace('.cpp.obj', '.o').replace('.rc.obj', '_rc.o'))

# the headers translated code includes, asked of the compiler for one file of each kind
found = set()
for name in ('table.cpp', 'unit_0000.cpp', 'vu0_table.cpp', 'vu0_000.cpp', 'vu1_table.cpp', 'vu1_000.cpp', 'iop_table.cpp', 'm_005D3800_oped_unit_0000.cpp'):
    path = ENGINE + '/generated/dw3xl/' + name
    if os.path.exists(path):
        text = run([CLANG, *FLAGS, '-I' + ENGINE + '/generated/dw3xl', '-I' + ENGINE + '/runtime/include', '-M', path])
        found.update(os.path.realpath(w.replace('\\ ', ' ')).replace('\\', '/') for w in re.findall(r'(?:\\ |[^\s\\]|\\(?!\n))+', text.split(': ', 1)[1]) if w.strip())
own = sorted(f for f in found if f.startswith(ENGINE + '/runtime/include/'))
system = sorted(f for f in found if f.lower().startswith(llvm.lower() + '/'))
if len(own) < 5 or len(system) < 200:
    sys.exit('the headers of translated code were not found (%d, %d)' % (len(own), len(system)))
for path in own:
    copy(path, 'engine/include/' + path[len(ENGINE + '/runtime/include/'):])
for path in system:
    copy(path, 'llvm/' + path[len(llvm) + 1:])
major = os.path.basename(glob.glob(llvm + '/bin/clang-[0-9]*.exe')[0])
for name in ('clang++.exe', major, 'ld.lld.exe', 'libLLVM-%s.dll' % major[6:-4], 'libclang-cpp.dll', 'libc++.dll', 'libunwind.dll', 'libwinpthread-1.dll', 'x86_64-w64-windows-gnu.cfg', 'mingw32-common.cfg'):
    copy(llvm + '/bin/' + name, 'llvm/bin/' + name)
copy(llvm + '/lib/clang/%s/lib/windows/libclang_rt.builtins-x86_64.a' % major[6:-4], 'llvm/lib/clang/%s/lib/windows/libclang_rt.builtins-x86_64.a' % major[6:-4])
copy(llvm + '/LICENSE.TXT', 'llvm/LICENSE.TXT')
for name in LIBRARIES:
    copy(llvm + '/x86_64-w64-mingw32/lib/' + name, 'llvm/x86_64-w64-mingw32/lib/' + name)

copy(GAME + '/entries.txt', 'recipe/entries.txt')
copy(GAME + '/overlays/edits.txt', 'recipe/edits.txt')
subprocess.run([sys.executable, '-I', HERE + '/make_vu_recipes.py', GAME, out + '/recipe/vu.json'], check=True, stdout=subprocess.DEVNULL)
recipe = json.load(open(out + '/recipe/vu.json', encoding='utf-8'))
os.remove(out + '/recipe/vu.json')
assert [s['file'] for s in recipe['sources']] == ['SLUS_206.17', 'LINKOVL.BNS']
with open(out + '/recipe/vu.txt', 'w', newline='\n') as f:
    f.write('# Which bytes of SLUS_206.17 (0) and LINKOVL.BNS (1) make up the recorded vector-unit programs: P folder name size sha-256, then C to source from length\n')
    for p in recipe['programs']:
        f.write('P %s %s %d %s\n' % (p['dir'], p['name'], p['size'], p['sha256']))
        for op in p['ops']:
            f.write('C %d %d %d %d\n' % tuple(op))

digest = hashlib.sha256()
size = count = 0
for at, folders, names in os.walk(out):
    folders.sort()
    for name in sorted(names):
        path = os.path.join(at, name)
        data = open(path, 'rb').read()
        size, count = size + len(data), count + 1
        if os.path.relpath(path, out).replace('\\', '/').startswith(('llvm/', 'engine/include/', 'engine/hot.profdata')):
            digest.update(name.encode() + hashlib.sha256(data).digest())
open(out + '/id.txt', 'w', newline='\n').write(digest.hexdigest() + '\n')
print('%d files, %.0f MB to make the game with' % (count, size / 1e6))
