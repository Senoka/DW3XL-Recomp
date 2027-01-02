"""Writes recomplauncher.json, the file RecompLauncher (and other launchers) set the game up with.

  python -I make_recomplauncher.py <out file> [--check]

The settings in it are the engine's own: the steps of each and the effects come from
runtime/include/ps2/settings_lists.hpp, the values to start with from kit/kit/settings.default.ini.
A setting that is added to the engine has to be added here (or to LEFT_OUT); the script stops when
one is missing. --check: only compare the file with what would be written.

The format: https://github.com/elripalda/RecompLauncher/blob/main/docs/DEVELOPERS.md
"""
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
LISTS = os.path.join(HERE, '..', 'ps2-web-recomp', 'runtime', 'include', 'ps2', 'settings_lists.hpp')
DEFAULTS = os.path.join(HERE, 'kit', 'kit', 'settings.default.ini')
EXE = 'Dynasty Warriors 3 Xtreme Legends.exe'
REPO = 'Senoka/DW3XL-Recomp'

text = open(LISTS, encoding='utf-8').read()
start = {}
for line in open(DEFAULTS, encoding='utf-8'):
    if '=' in line and not line.startswith('#'):
        key, value = line.strip().split('=', 1)
        start[key] = value


def steps(name):
    body = re.search(r'\b%s\{([^}]*)\};' % name, text).group(1)
    return ['%g' % float(v.strip().rstrip('f')) for v in body.split(',')]


effects = [(key, label, about, re.findall(r'"([^"]+)"', names)) for key, label, about, count, names in re.findall(r'\{"(fx_\w+)", "([^"]+)", "([^"]+)", (\d+), \{([^}]+)\}\}', text)]
preset_names = re.findall(r'"([^"]+)"', re.search(r'kPresetNames\{([^}]+)\}', text).group(1))
presets = [[v.strip() for v in row.split(',')] for row in re.findall(r'\{((?:\d+, )+\d+)\}', text[text.index('kPresets{{'):text.index('kPresets{{') + 900])]
options = [(key, label, about.replace('\\n', ' '), re.findall(r'"([^"]+)"', names), category) for key, label, about, category, names in
           re.findall(r'\{"(\w+)", "([^"]+)", "([^"]+)", "[^"]*", kIn(\w+), \d+, \d+, \{([^}]+)\}\}', text)]
GROUPS = ('Start Here', 'Camera', 'Detail', 'Effects', 'System', 'Display', 'Sound', 'Battle', 'Armies', 'Troubleshooting')   # (as in the game's own GRAPHICS menu, settings_lists.hpp Category)
OPTION_LABELS = {'names_and_life': 'Names and Life', 'sounds_at_once': 'Sounds at Once', 'show_fps': 'Show FPS', 'ko_morale': 'KO Morale'}
assert len(effects) == 22 and len(options) == 18 and len(presets) == len(preset_names) == 5 and all(len(p) == 20 for p in presets)


def fx(preset):
    return {row[0]: value for row, value in zip(effects, presets[preset]) if row[0] not in ('fx_upscaling', 'fx_dlss', 'fx_weather_kind', 'fx_sunbeams', 'fx_shadow_distance')}   # (not about looks)


used = set()


def setting(id_, label, group, help_, choices, advanced=False, when=None):
    """choices: [(label, value or {key: value})]"""
    rows = [{'label': name, 'set': dict(value) if isinstance(value, dict) else {id_: value}} for name, value in choices]
    keys = list(dict.fromkeys(k for row in rows for k in row['set']))
    used.update(keys)
    out = {'id': id_, 'label': label, 'group': group, 'help': help_, 'choices': rows, 'defaults': {k: start[k] for k in keys}}
    if advanced:
        out['advanced'] = True
    if when:
        out['when'] = when
    return out


def named(values, special, form='%s'):
    return [(special.get(v, form % v), v) for v in values]


# The window's presets (launcher/src/options.hpp has the same).
KEYS = ('scale', 'unit_limit', 'view_distance', 'soldier_distance', 'squad_size', 'ee_rate', 'battle_size', 'soldier_fighters', 'widescreen', 'fsr', 'soldier_models', 'fov', 'battle_sounds')
PRESETS = {
    'Original': (('1', '22', '1', '1', '1', '100', '128', '5', '0', '0', '0', '41.5', '0'), 0),
    'Balanced': (tuple(start[k] for k in KEYS), 0),
    'Big Battles': (('3', '0', '3', '0', '3', '600', '600', '10', '1', '1', '2', '55', '1'), 2),
    'Everything': (('5', '1000', '5', '0', '3', '600', '1000', '0', '1', '1', '0', '55', '1'), 4),
}

# The launcher shows the first choice that fits: this one sets nothing, so it fits when no other does.
OWN = ('Your Own Mix', {})

settings = [
    setting('preset', 'Preset', 'Start Here', 'Sets everything below at once. Balanced suits most PCs.', [(name, {**dict(zip(KEYS, values, strict=True)), **fx(k)}) for name, (values, k) in PRESETS.items()] + [OWN]),
    setting('full_screen', 'Window', 'System', 'F11 switches while you play. Exclusive sets the screen itself. Big Picture mode is always full screen.', [('Window', '0'), ('Full Screen', '1'), ('Exclusive', '2')]),
    setting('scale', 'Resolution', 'System', 'How sharp the picture is. Lower it first if the game runs slowly.',
            [('%d x %d' % (640 * int(v), 224 * int(v)), v) for v in steps('kScales')]),
    setting('widescreen', 'Picture Shape', 'Display', '16:9 shows more at the sides.', [('4:3', '0'), ('16:9', '1')]),
    setting('smooth_text', 'Smooth Font', 'Display', 'Letters and menu pictures with smooth edges.', [('Off', '0'), ('On', '1')]),
    setting('fov', 'Field of View', 'Camera', 'How wide the view is in battle, in degrees.', named(steps('kFovs'), {'41.5': 'Original (41.5)'})),
    setting('camera_angle', 'Camera Angle', 'Camera', 'Raises the battle camera, a little more with each step.', named(steps('kCameraAngles'), {'0': 'Original'})),
    setting('camera_speed', 'Camera Speed', 'Camera', 'How fast the right stick turns the battle camera.', named(steps('kCameraSpeeds'), {})),
    setting('turn_lock', 'Turn Lock', 'Battle', 'Off lets the left stick turn you during attacks.', [('On, Original', '1'), ('Off', '0')]),
    setting('earn_characters', 'Earn Characters', 'Start Here', 'Begin with the nine officers of Dynasty Warriors 3 and earn the others in its Musou Mode. Your save keeps them.', [('Off, Everybody Is There', '0'), ('On', '1')]),
    setting('horse_call', 'Summon Horse', 'Battle', 'Your horse comes when you press the button. Hold it to get on as well.', [('Off', '0'), ('L3, or 3 on the Keyboard', '1'), ('D-Pad Up', '2')]),
    setting('view_distance', 'View Distance', 'Detail', 'How far you can see.', named(steps('kViews'), {'1': 'Original'}, '%sx')),
    setting('soldier_distance', 'Soldier Distance', 'Detail', 'How far away soldiers appear.', named(steps('kSoldiers'), {'1': 'Original', '0': 'Same as the View'}, '%sx'), advanced=True),
    setting('fsr', 'FSR Upscaling', 'System', 'A clearer picture when the resolution is lower than your screen. Works on any card.', [('Off', '0'), ('On', '1')], advanced=True),
    setting('squad_size', 'Squad Size', 'Armies', 'Soldiers in each squad. Bigger squads need a faster PC.',
            [('Normal (5)', '1'), ('Large (10)', '2'), ('Huge (25)', '3')]),
    setting('battle_size', 'People in Battle', 'Armies', 'Everyone on the field at once, both armies together. A change counts from the next battle.', named(steps('kBattleSizes'), {'128': 'Original (128)'})),
    setting('unit_limit', 'People on Screen', 'Armies', 'Automatic shows as many as your PC can draw at 60 frames a second.',
            [('Automatic', '0')] + named([v for v in steps('kUnits') if v != '0'], {'22': 'Original (22)'})),
    setting('ee_rate', 'Game CPU Speed', 'System', 'Raise it when big battles play in slow motion.', named(steps('kCpuSpeeds'), {'100': 'Original', '600': 'As Fast as It Goes'}, '%s%%')),
    setting('soldier_fighters', 'Fighters per Enemy', 'Armies', 'How many soldiers may go for one enemy soldier at once. Above the original they also spread out.',
            named(steps('kFighters'), {'5': 'Original (5)', '0': 'No Limit'})),
    setting('battle_sounds', 'Battle Sounds', 'Sound', "How much of a big battle's noise is heard at once. Your own hits always are.", [('Calm', '1'), ('Livelier', '2'), ('All at Once', '0')]),
    setting('soldier_models', 'Soldier Models', 'Detail', 'Lighter models far away make big battles faster.', [('Original', '0'), ('Lighter Far Away', '2'), ('Lighter Everywhere', '1')], advanced=True),
    setting('button_icons', 'Button Pictures', 'Display', 'The buttons the game shows in its menus.', [('As Your Controller', '0'), ('Xbox', '2'), ('PlayStation', '1')], advanced=True),
    setting('soldier_spacing', 'Soldiers Step Apart', 'Armies', 'Looser crowds, but soldiers move about more.', [('Off', '0'), ('On', '1')], advanced=True),
    setting('effects', 'Effects', 'Effects', 'Shadows, light, glow and more, all at once. High and Ultra need a fast graphics card.', [(name, fx(i)) for i, name in enumerate(preset_names)] + [OWN]),
]
for key, label, about, names, category in options:
    if key not in used:
        settings.append(setting(key, OPTION_LABELS.get(key, label.title()), category, about, [(n, str(i)) for i, n in enumerate(names)], advanced=key in ('renderer', 'frame_skip', 'vsync')))
for key, label, about, names in effects:
    settings.append(setting(key, label if label == 'DLSS' else label.title(), 'Effects', about, [(n, str(i)) for i, n in enumerate(names)], advanced=True))
settings += [
    setting('soldier_drawing', 'Soldier Drawing', 'Troubleshooting', 'If soldiers or the picture look wrong, try the others.', [('Automatic', '0'), ('Partly by the Processor', '2'), ('By the Processor', '1')], advanced=True),
    setting('cpu_threads', 'Processor Threads', 'Troubleshooting', 'How many threads move the soldiers.', [('Automatic', '0'), ('One', '1'), ('2', '2'), ('4', '4'), ('6', '6'), ('8', '8'), ('12', '12'), ('16', '16')], advanced=True),
]
settings.sort(key=lambda s: GROUPS.index(s['group']))
missing = set(start) - used
if missing:
    sys.exit('settings without a row in recomplauncher.json: ' + ', '.join(sorted(missing)))

programs = ['ps2run.exe']
files = ['--game={input:game}', '--original={input:original}', '--data={data}']
manifest = {
    '$schema': 'https://recomplauncher.com/schema/recomplauncher.json',
    'format': 1,
    'name': 'Dynasty Warriors 3 Xtreme Legends',
    'repo': REPO,
    'inputs': [
        {'id': 'game', 'role': 'game', 'label': 'Your disc of Dynasty Warriors 3: Xtreme Legends (.iso or .chd), USA, SLUS-20617', 'help': 'One image that holds both games works too.',
         'formats': [{'type': 'file', 'extensions': ['iso', 'chd']}], 'check': {'ids': ['SLUS-20617']}},
        {'id': 'original', 'role': 'dlc', 'optional': True, 'label': 'Your disc of Dynasty Warriors 3 (.iso or .chd), USA, SLUS-20277',
         'help': 'Adds its stages and officers (ORIGINAL). Not needed when your first image holds both games.',
         'formats': [{'type': 'file', 'extensions': ['iso', 'chd']}], 'check': {'ids': ['SLUS-20277']}},
    ],
    'prepare': {'program': [EXE], 'args': ['--prepare'] + files, 'label': 'Building the game from your disc', 'done': ['{data}/build/ready.txt'] + ['{data}/build/' + p for p in programs]},
    'start': {'program': [EXE], 'args': ['--play'] + files},
    'saves': ['{data}/saves/dw3xl.ps2', '{data}/settings.ini'],
    'config': [{'id': 'main', 'format': 'ini', 'file': [{'path': '{data}/settings.ini'}]}],
    'settings': settings,
    'folders': {'saves': [{'path': '{data}/saves'}], 'logs': [{'path': '{data}/logs'}]},
    'actions': [
        {'id': 'saves', 'label': 'Open Saves Folder', 'help': 'Your memory card, as a PlayStation 2 memory card file.', 'open': 'saves'},
        {'id': 'logs', 'label': 'Open Logs Folder', 'help': 'For a report when something goes wrong.', 'open': 'logs'},
    ],
    'exit_codes': {
        '20': "Your Xtreme Legends disc image isn't where it was. Pick it again on the game's page.",
        '21': "Your Dynasty Warriors 3 disc image isn't where it was. Pick it again on the game's page.",
        '22': "The disc image can't be used any more. Pick your Xtreme Legends disc (USA, SLUS-20617) again on the game's page.",
        '23': "Some of the game's files are missing or damaged. Reinstall the game; your saves stay.",
        '24': "Windows didn't let the game start. Your virus scanner or Smart App Control may have blocked it.",
    },
    'looks': {'allowed': False, 'reason': "The game has its own: Effects, here and under GRAPHICS in its options."},
    'system': {
        'windows': {'version': '10'},
        'minimum': {'os': 'Windows 10 or 11, 64-bit', 'gpu': 'A graphics card with current drivers (DirectX 12 or Vulkan)'},
        'recommended': {'cpu': '6 or more cores'},
    },
}


def write(value, level=0):
    """JSON with short things on one line."""
    pad, line = '  ' * level, json.dumps(value, ensure_ascii=False)
    if not isinstance(value, (dict, list)) or len(line) + 2 * level <= 150 and not (level < 2 and isinstance(value, dict)):
        return line
    if isinstance(value, dict):
        return '{\n' + ',\n'.join('%s  %s: %s' % (pad, json.dumps(k), write(v, level + 1)) for k, v in value.items()) + '\n' + pad + '}'
    return '[\n' + ',\n'.join('%s  %s' % (pad, write(v, level + 1)) for v in value) + '\n' + pad + ']'


result = write(manifest) + '\n'
assert json.loads(result) == manifest
if sys.argv[2:] == ['--check']:
    if open(sys.argv[1], encoding='utf-8').read() != result:
        sys.exit(sys.argv[1] + ' is not what make_recomplauncher.py writes: run it again')
else:
    open(sys.argv[1], 'w', encoding='utf-8', newline='\n').write(result)
print('%s: %d settings' % (os.path.basename(sys.argv[1]), len(settings)))
