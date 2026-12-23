"""Grows the shader key list shipped with the game (installer/shader_keys.bin) from players' logs and key files.

    python -I scripts/merge_shader_keys.py <log, .bin, .csv or https link> [...] [--base installer/shader_keys.bin] [--out <file>]

At each start the game writes into its log every shader key this PC has that the shipped shader_keys.bin lacks, one
"[SHADER-KEY] HRK1 <base64>" line each (sdk/runtime/gpu/d3d11.cpp, StartShaderBuild), and a new key the moment the
game first draws with it (RecordKey), so a log sent right after a stutter has its shader. Recomp Launcher sends
the newest log with a report and players attach logs to issues, so those logs carry the shaders they met.
Players who said yes to sharing (src/common/shader_share.cpp) also post their new keys to the project's Google Form:
pass its responses sheet as a downloaded .csv, or as the link of the sheet published to the web as CSV (File > Share >
Publish to web). Each response starts with its build's key layout, and keys from another layout are skipped. This
reads any number of logs and key files (shader_keys_local.bin beside a player's game), drops duplicates and keys from
a build with another key layout, and writes the base list followed by the new keys in the order first seen.

A key is what a shader is generated from: a pixel shader's combiner state, or a vertex shader's inputs (the game's
vertex program or its fixed function setup). No paths, names or hardware details.
"""
import argparse
import base64
import re
import struct
import sys
import tempfile
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MAGIC = b'HRSHKEY1'
HEADER = struct.Struct('<8sII')  # magic, sizeof(PixelKey), sizeof(FixedKey)


def clean(kind, data):
    """A fixed function key without what builds before 1.0.4 left in its last 4 bytes (d3d11.cpp, FixedVertexKey::pad)."""
    return (kind, data[:44] + b'\x00\x00\x80\x3f') if kind == 2 and len(data) == 48 else (kind, data)


def read_list(path):
    """(header, [(kind, data)]) from a key file."""
    data = path.read_bytes()
    if len(data) < HEADER.size or data[:8] != MAGIC:
        sys.exit(f'{path}: not a shader key list')
    header = data[:HEADER.size]
    keys, at = [], HEADER.size
    while at + 5 <= len(data):
        kind = data[at]
        size = struct.unpack_from('<I', data, at + 1)[0]
        if at + 5 + size > len(data):
            print(f'{path}: {len(data) - at} trailing bytes ignored (an interrupted write)')
            break
        keys.append(clean(kind, data[at + 5:at + 5 + size]))
        at += 5 + size
    return header, keys


TOKEN = re.compile(r'HRSHKEY1 (\d+) (\d+)|HRK1 ([A-Za-z0-9+/]+=*)')


def read_text(path, header):
    """The keys in a log's [SHADER-KEY] lines or a form response sheet's cells; a response's keys count only when its
    layout line matches the list's (a log's keys come from the build that wrote it)."""
    keys, layout_ok, damaged, skipped = [], True, 0, 0
    text = Path(path).read_text(encoding='utf-8', errors='replace')
    for m in TOKEN.finditer(text):
        if m.group(1):
            layout_ok = header is None or (int(m.group(1)), int(m.group(2))) == struct.unpack('<II', header[8:])
            continue
        if not layout_ok:
            skipped += 1
            continue
        try:
            raw = base64.b64decode(m.group(3), validate=True)
        except ValueError:
            damaged += 1
            continue
        if raw:
            keys.append(clean(raw[0], raw[1:]))
    if damaged:
        print(f'{path}: {damaged} damaged keys skipped')
    if skipped:
        print(f'{path}: {skipped} keys from a build with another key layout skipped')
    return keys


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('inputs', nargs='+', help='game logs (.log), key files (.bin), form responses (.csv or an https '
                    'link to the sheet published as CSV)')
    ap.add_argument('--base', type=Path, default=ROOT / 'installer' / 'shader_keys.bin',
                    help='the current list (default installer/shader_keys.bin); its keys come first')
    ap.add_argument('--out', type=Path, help='where to write (default: the base list)')
    args = ap.parse_args()

    header, base = read_list(args.base) if args.base.is_file() else (None, [])
    merged, seen = [], set()
    for key in base:
        if key not in seen:
            seen.add(key)
            merged.append(key)
    print(f'{args.base}: {len(base)} keys' if base else f'{args.base}: none yet')

    added = 0
    for path in args.inputs:
        if path.startswith('https://'):
            with urllib.request.urlopen(path, timeout=60) as r:
                data = r.read()
            tmp = Path(tempfile.mkdtemp()) / 'responses.csv'
            tmp.write_bytes(data)
            print(f'{path}: {len(data)} bytes')
            path = tmp
        path = Path(path)
        if path.suffix.lower() == '.bin':
            list_header, keys = read_list(path)
            if header is None:
                header = list_header
            elif list_header != header:
                print(f'{path}: from a build with another key layout, skipped')
                continue
        else:
            keys = read_text(path, header)
        new = 0
        for key in keys:
            if key not in seen:
                seen.add(key)
                merged.append(key)
                new += 1
        added += new
        print(f'{path}: {len(keys)} keys, {new} new')

    if header is None:
        sys.exit('no key file to take the layout from: pass --base or a shader_keys_local.bin')
    out = args.out or args.base
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(header + b''.join(bytes([k]) + struct.pack('<I', len(d)) + d for k, d in merged))
    print(f'{out}: {len(merged)} keys ({added} new)')


if __name__ == '__main__':
    main()
