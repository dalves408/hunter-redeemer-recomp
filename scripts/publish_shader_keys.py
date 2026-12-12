"""Publishes a grown shader key list so players get it without a new release.

    python -I scripts/publish_shader_keys.py <form responses .csv or published CSV link, logs, .bin> [...] [--dry-run]

Merges the inputs into installer/shader_keys.bin (scripts/merge_shader_keys.py: duplicates and keys from another key
layout are dropped), together with the list already published, then uploads it as shader_keys.bin to the GitHub
release "shader-keys" (made the first time), replacing the one there. At each start the game fetches that file into
shader_keys_online.bin beside itself and builds its shaders at the next start (src/common/shader_share.cpp); players
can also download it from the release page. The next release ships installer/shader_keys.bin as it stands.

Needs gh, signed in with access to the repository. --dry-run merges and stops before uploading.
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
REPO = 'dalves408/hunter-redeemer-recomp'
TAG = 'shader-keys'
LIST = ROOT / 'installer' / 'shader_keys.bin'
NOTES = ('The newest list of the game\'s shaders, grown from what players shared since the last release. With '
         'Share new shaders on, the game '
         'fetches it by itself at each start and builds the new shaders at the next one. To add it by hand, download '
         '`shader_keys.bin` and save it beside `HunterRedeemer.exe` as `shader_keys_online.bin`.')


def gh(*args, check=True):
    return subprocess.run(['gh', *args], capture_output=True, text=True, check=check)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('inputs', nargs='+', help='form responses (.csv or https link), logs, key files')
    ap.add_argument('--dry-run', action='store_true', help='merge only, upload nothing')
    args = ap.parse_args()

    have_release = gh('release', 'view', TAG, '-R', REPO, check=False).returncode == 0
    inputs = list(args.inputs)
    published = None
    if have_release:  # what players already have stays in
        tmp = Path(tempfile.mkdtemp())
        gh('release', 'download', TAG, '-R', REPO, '-p', 'shader_keys.bin', '-D', str(tmp))
        inputs.insert(0, str(tmp / 'shader_keys.bin'))
        published = (tmp / 'shader_keys.bin').read_bytes()
    subprocess.run([sys.executable, '-I', str(ROOT / 'scripts' / 'merge_shader_keys.py'), *inputs, '--base', str(LIST)],
                   check=True)
    # against the published list, not the local one (a dry run has already merged into that)
    if LIST.read_bytes() == published:
        print('nothing new: the published list is up to date')
        return
    if args.dry_run:
        print(f'--dry-run: merged into {LIST}, nothing uploaded')
        return
    if not have_release:
        gh('release', 'create', TAG, '-R', REPO, '--title', 'Shader list', '--notes', NOTES, '--latest=false')
    gh('release', 'upload', TAG, str(LIST), '-R', REPO, '--clobber')
    print(f'uploaded: https://github.com/{REPO}/releases/download/{TAG}/shader_keys.bin')


if __name__ == '__main__':
    main()
