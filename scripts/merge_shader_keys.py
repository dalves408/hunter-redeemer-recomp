"""Grows the shader key list shipped with the game (installer/shader_keys.bin) from players' logs and key files.

    python -I scripts/merge_shader_keys.py <log or shader_keys_local.bin> [...] [--base installer/shader_keys.bin] [--out <file>]

At each start the game writes into its log every shader key this PC has that the shipped shader_keys.bin lacks, one
"[SHADER-KEY] HRK1 <base64>" line each (sdk/runtime/gpu/d3d11.cpp, StartShaderBuild), and a new key the moment the
game first draws with it (RecordKey), so a log sent right after a stutter has its shader. Recomp Launcher sends
the newest log with a report and players attach logs to issues, so those logs carry the shaders they met. This
reads any number of logs and key files (shader_keys_local.bin beside a player's game), drops duplicates and keys from
a build with another key layout, and writes the base list followed by the new keys in the order first seen.

A key is what a shader is generated from: a pixel shader's combiner state, or a vertex shader's inputs (the game's
vertex program or its fixed function setup). No paths, names or hardware details.
"""
import argparse
import base64
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MAGIC = b'HRSHKEY1'
HEADER = struct.Struct('<8sII')  # magic, sizeof(PixelKey), sizeof(FixedKey)
LINE_TAG = '[SHADER-KEY] HRK1 '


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
        keys.append((kind, data[at + 5:at + 5 + size]))
        at += 5 + size
    return header, keys


def read_log(path):
    """The keys in a log's [SHADER-KEY] lines."""
    keys = []
    with open(path, 'r', encoding='utf-8', errors='replace') as f:
        for line in f:
            at = line.find(LINE_TAG)
            if at < 0:
                continue
            try:
                raw = base64.b64decode(line[at + len(LINE_TAG):].strip(), validate=True)
            except ValueError:
                print(f'{path}: a damaged [SHADER-KEY] line skipped')
                continue
            if raw:
                keys.append((raw[0], raw[1:]))
    return keys


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('inputs', nargs='+', type=Path, help='game logs (.log) and/or key files (.bin)')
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
        if path.suffix.lower() == '.bin':
            list_header, keys = read_list(path)
            if header is None:
                header = list_header
            elif list_header != header:
                print(f'{path}: from a build with another key layout, skipped')
                continue
        else:
            keys = read_log(path)  # a log's keys come from the build that wrote it
        new = sum(1 for k in keys if k not in seen)
        for key in keys:
            if key not in seen:
                seen.add(key)
                merged.append(key)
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
