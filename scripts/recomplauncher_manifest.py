"""RecompLauncher manifest (recomplauncher.json) and release ZIP for Hunter: The Reckoning - Redeemer.

    python -I scripts/recomplauncher_manifest.py --version 1.0.0 [--build out/build/release] [--out installer/Output]
    python -I scripts/recomplauncher_manifest.py --json-only [--linux]  # print the manifest

Writes <build>/recomplauncher.json (the installer ships it too) and
<out>/HunterRedeemer-v<version><suffix>-Windows-x64.zip (+ .sha256) holding the game, its HLSL compiler,
the icon and recomplauncher.json. See https://recomplauncher.com/sdk; the manifest follows
https://recomplauncher.com/schema/recomplauncher.json (inputs, not the deprecated top-level game).

Start:    HunterRedeemer.exe (one executable: the recompiled code and the C runtime are linked in).
Input:    the player's Xbox disc image or extracted folder (default.xbe check; the Redump USA dump for the verified badge).
Prepare:  the same program, --prepare: copies and verifies the game files into assets/, where the game reads them.
Folders:  on Linux everything the game writes goes in the launcher's {data} (RECOMPLAUNCHER_DATA). On Windows it stays
          beside the game ({install}), where the releases before 1.0.4 have the players' saves, settings and textures.
Settings: settings.toml beside the game (TOML, top-level keys; string values keep their quotes).
Saves:    the Xbox hard disk beside the game, hdd/E/UDATA/5655002d. Logs: logs/ beside the game.
"""
import argparse
import hashlib
import json
import sys
import zipfile
from pathlib import Path

PROGRAM = 'HunterRedeemer.exe'
COMPILER = 'hr_d3dcompiler_47.dll'
ICON = 'hunter_redeemer.ico'
# the Linux release: the launcher unpacks the AppImage (or the .tar.gz of the same folder) and starts its AppRun
APPIMAGE = 'HunterRedeemer-Recomp-x86_64.AppImage'
TITLE_ID = '5655002d'


def row(identifier, label, key, choices, default, help_text, group='Video'):
    return {
        'id': identifier,
        'label': label,
        'help': help_text,
        'group': group,
        'choices': [{'label': name, 'set': {key: value}} for name, value in choices],
        'defaults': {key: default},
    }


def manifest(linux=False):
    home = '{data}' if linux else '{install}'
    on_off = [('Off', 'false'), ('On', 'true')]
    settings = [
        row('display_mode', 'Display mode', 'display_mode',
            [('Fullscreen', '"fullscreen"'), ('Windowed', '"windowed"')],
            '"fullscreen"', "Fullscreen fills the screen at the desktop's resolution."),
        row('widescreen', 'Widescreen', 'widescreen', [('Off (4:3)', 'false'), ('On', 'true')], 'true',
            'Draws the game as wide as your screen: more of the scene at the sides, the HUD and menus kept 4:3 in the middle.'),
        row('render_scale', 'Render scale', 'render_scale',
            [('1x (Xbox resolution)', '1'), ('2x', '2'), ('3x', '3'), ('4x', '4'), ('5x', '5'),
             ('Match the screen', '0')],
            '1', "How sharp the game is drawn: a multiple of the Xbox's 480 lines."),
        row('fps_cap', 'Frame rate', 'fps_cap',
            [('30', '30'), ('60', '60'), ('Screen refresh', '1'), ('Uncapped', '0')],
            '60', 'The game was made for 60. Other limits can change its speed in places.'),
        row('vsync', 'VSync', 'vsync', on_off, 'true', 'Waits for the screen\'s refresh: no tearing.'),
        row('anti_aliasing', 'Anti-aliasing', 'anti_aliasing', [('Off', '"off"'), ('SMAA Ultra', '"smaa_ultra"')],
            '"off"', 'Smooths jagged edges on the finished picture. Light on the graphics card.'),
        row('anisotropic_filtering', 'Texture filtering', 'anisotropic_filtering',
            [('As the game sets it', '0'), ('2x', '2'), ('4x', '4'), ('8x', '8'), ('16x', '16')],
            '0', 'Keeps floors and walls sharp at shallow angles.'),
        row('custom_textures', 'Hi-res textures', 'custom_textures', on_off, 'true',
            'The 4x texture pack, when it is installed (the README says how).'),
        row('button_prompts', 'Button prompts', 'button_prompts',
            [('Match what you play with', '0'), ('Xbox', '1'), ('PlayStation', '2'), ('Nintendo', '3'),
             ('Keyboard and mouse', '4')],
            '0', 'The buttons the game and its menus show.', 'Controls'),
        row('vibration', 'Vibration', 'vibration', on_off, 'true', 'Controller rumble.', 'Controls'),
        row('keyboard', 'Keyboard and mouse', 'keyboard', on_off, 'true',
            'Play as controller 1 with the keyboard: WASD to move, arrows to aim, Space to attack, Q to cancel, Enter for Start. Esc asks to quit, F1 opens the settings.',
            'Controls'),
    ]
    saves = home + '/hdd/E/UDATA/' + TITLE_ID
    return {
        '$schema': 'https://recomplauncher.com/schema/recomplauncher.json',
        'format': 1,
        'name': 'Hunter: The Reckoning - Redeemer',
        'repo': 'dalves408/hunter-redeemer-recomp',
        'inputs': [{
            'id': 'game',
            'role': 'game',
            'label': ('Your Hunter: The Reckoning - Redeemer Xbox disc image (USA), or the folder with its files '
                      '(the one that holds default.xbe).'),
            'formats': [{'type': 'file', 'extensions': ['iso', 'xiso']}, {'type': 'folder'}],
            'check': {'file': 'default.xbe', 'xdvdfs': 'default.xbe'},
            # the Redump dump of the USA disc (redump.org/disc/13562, serial VU-045), for the launcher's verified
            # badge; check.ids reads only Xbox 360 discs, so this is the original Xbox's way to count as verified
            'dumps': [{'name': 'Hunter: The Reckoning: Redeemer (USA)', 'size': 7825162240, 'crc32': 'df0f5154'}],
        }],
        'start': {'program': [PROGRAM, APPIMAGE, 'AppRun'], 'opens': 'game'},
        'prepare': {
            'program': [PROGRAM, APPIMAGE, 'AppRun'],
            'args': ['--prepare', '--game={input:game}', '--out=' + home + '/assets'],
            'label': 'Game files from your disc',
            'done': [home + '/assets/default.xbe', home + '/assets/Media/menu.jam'],
            'keeps_copy': True,  # a complete copy is kept: an update never asks for the disc again
        },
        'config': [{
            'id': 'main',
            'format': 'toml',
            'file': [{'path': home + '/settings.toml'}],
            'new': {key: value for r in settings for key, value in r['defaults'].items()},
        }],
        'settings': settings,
        'saves': [saves],
        # the Android app's saves, through its save door (android/AndroidManifest.xml): the same files in the same order
        'android_saves_shared': True,
        'folders': {
            'saves': [{'path': saves}],
            'game': [{'path': home + '/assets'}],
            'logs': [{'path': home + '/logs'}],
            'data': [{'path': home}],
            'textures': [{'path': home + '/textures/replacement'}],
        },
        'actions': [
            {'id': 'saves', 'label': 'Saves', 'help': 'Your saved games.', 'open': 'saves'},
            {'id': 'logs', 'label': 'Logs', 'help': 'A log of each time the game ran.', 'open': 'logs'},
            {'id': 'open-textures', 'label': 'Open the hi-res texture folder', 'open': 'textures',
             'help': 'Where the hi-res textures go.'},
        ] + ([] if linux else [
            {'id': 'clear-downloads', 'label': 'Delete saved texture downloads', 'clear': 'data/downloads',
             'help': 'Texture pack downloads you chose to keep for repairs (Setup deletes them by default). '
                     'The installed textures stay.'},
        ]),
        'exit_codes': {
            '0': 'ok',
            '1': 'The game could not start. The newest log says why: press Logs on the game\'s page.',
        },
        'system': {'windows': {'version': '10', 'graphics': {'d3d11': '11_0'}},
                   'linux': {'glibc': '2.35', 'graphics': {'vulkan': '1.1'}}},
        'looks': {'graphics': 'd3d11', 'lines': 480},
    }


def main():
    here = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--version', default='1.0.0', help='release version, e.g. 1.0.0')
    parser.add_argument('--build', type=Path, default=here / 'out' / 'build' / 'release')
    parser.add_argument('--out', type=Path, default=here / 'installer' / 'Output')
    parser.add_argument('--suffix', default='', help='added to the ZIP name, e.g. -test1')
    parser.add_argument('--json-only', action='store_true', help='print recomplauncher.json and exit')
    parser.add_argument('--linux', action='store_true', help="with --json-only: the Linux packages' one")
    args = parser.parse_args()
    text = json.dumps(manifest(args.linux), indent=2) + '\n'
    if args.json_only:
        sys.stdout.write(text)
        return
    (args.build / 'recomplauncher.json').write_text(text, encoding='utf-8', newline='\n')
    args.out.mkdir(parents=True, exist_ok=True)
    archive = args.out / f'HunterRedeemer-v{args.version}{args.suffix}-Windows-x64.zip'
    with zipfile.ZipFile(archive, 'w', compression=zipfile.ZIP_DEFLATED) as package:
        package.write(args.build / PROGRAM, PROGRAM)
        package.write(here / 'resources' / ICON, ICON)
        # Microsoft's HLSL compiler under a name of the game's own (sdk/runtime/gpu/hlsl.h): Proton's d3dcompiler_47
        # cannot build the game's shaders (a black screen with sound)
        package.write(args.build / COMPILER, COMPILER)
        # the shader keys: the game builds their shaders at its first start, so no scene stalls compiling them
        if (here / 'installer' / 'shader_keys.bin').exists():  # kept out of git: it holds the game's shader programs
            package.write(here / 'installer' / 'shader_keys.bin', 'shader_keys.bin')
        package.write(here / 'sdk' / 'THIRD_PARTY.txt', 'THIRD_PARTY.txt')
        package.writestr('recomplauncher.json', text)
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    archive.with_name(archive.name + '.sha256').write_text(f'{digest}  {archive.name}\n', newline='\n')
    print(f'recomplauncher.json: {args.build / "recomplauncher.json"}')
    print(f'RecompLauncher ZIP: {archive}\nSHA-256: {digest}')


if __name__ == '__main__':
    main()
