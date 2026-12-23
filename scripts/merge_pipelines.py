"""Grows the list of graphics pipelines the Linux and Android versions come with (installer/pipelines.bin).

    python -I scripts/merge_pipelines.py <pipelines_local.bin, form responses .csv or https link, .log> [...]
        [--base installer/pipelines.bin] [--out <file>]

A phone's driver takes up to 30 ms to build a pipeline, which stops the picture when it happens during play. The game
keeps every one it used in pipelines_local.bin and builds them at its next start; those in this list it builds at the
first. Players who said yes to sharing post theirs to the project's Google Form (src/common/shader_share.cpp) as
"HRP1 <base64>" lines under a "HRPIPE01 <record size>" line.

A record is PipeRecord in sdk/runtime/posix/d3d11_vk.cpp: hashes of two shaders' code, the vertex layout and drawing
states. No names, paths or hardware details (the depth format, which GPUs differ in, is only "there" or not). The form is
open to anyone, so records with impossible values are dropped here, and by the game too. After a change to the shader
generator the old records name shaders that are gone: the game skips them, and the list is better started again.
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
MAGIC = b'HRPIPE01'
RECORD = struct.Struct('<3Q64I2I8I2I14I16H4B6B6x')
MOST = 4096  # kPipesMost
TOKEN = re.compile(r'HRPIPE01 (\d+)|HRP1 ([A-Za-z0-9+/]+=*)')


def normal(record):
    """The record as the list has it, or None when no game wrote it."""
    v = list(RECORD.unpack(record))
    attrs, (nattrs, slots), blend, (color, depth) = v[3:67], v[67:69], v[69:77], v[77:79]
    faces, strides, tests, states = v[79:93], v[93:109], v[109:113], v[113:119]
    ok = (v[0] and nattrs <= 16 and slots < 1 << 16
          and all(a[0] < 64 and a[1] < 16 and slots >> a[1] & 1 and 0 < a[2] <= 130 and a[3] < 2048
                  for a in (attrs[i * 4:i * 4 + 4] for i in range(nattrs)))
          and not any(attrs[nattrs * 4:])
          and blend[0] <= 1 and all(b <= 14 for b in (blend[1], blend[2], blend[4], blend[5]))
          and blend[3] <= 4 and blend[6] <= 4 and blend[7] <= 15 and color <= 130 and (color or depth)
          and all(x <= 7 for face in (faces[:7], faces[7:]) for x in face[:4])
          and all(s <= 2048 for s in strides)
          and tests[0] <= 1 and tests[1] <= 1 and tests[2] <= 7 and tests[3] <= 1
          and 1 <= states[0] <= 5 and states[1] in (2, 3) and 1 <= states[2] <= 3 and max(states[3:6]) <= 1)
    if not ok:
        return None
    v[78] = 1 if depth else 0
    return RECORD.pack(*v)


def unpack(data):
    """A shared line's bytes: a zero is followed by how many there are."""
    out, i = bytearray(), 0
    while i < len(data) and len(out) <= RECORD.size:
        if data[i]:
            out.append(data[i])
            i += 1
        else:
            out += bytes(data[i + 1] if i + 1 < len(data) else 0)
            i += 2
    return bytes(out)


def read_list(path):
    data = path.read_bytes()
    if data[:8] != MAGIC or struct.unpack_from('<I', data, 8)[0] != RECORD.size:
        sys.exit(f'{path}: not a pipeline list of this version')
    return [data[i:i + RECORD.size] for i in range(12, len(data) - RECORD.size + 1, RECORD.size)]


def read_text(path):
    records, layout_ok = [], False
    for m in TOKEN.finditer(path.read_text(encoding='utf-8', errors='replace')):
        if m.group(1):
            layout_ok = int(m.group(1)) == RECORD.size
        elif layout_ok:
            try:
                records.append(unpack(base64.b64decode(m.group(2), validate=True)))
            except ValueError:
                records.append(b'')
    return records


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('inputs', nargs='+', help='pipeline lists (.bin), form responses (.csv or https link)')
    ap.add_argument('--base', type=Path, default=ROOT / 'installer' / 'pipelines.bin')
    ap.add_argument('--out', type=Path, help='where to write (default: the base list)')
    args = ap.parse_args()

    merged = dict.fromkeys(read_list(args.base) if args.base.is_file() else [])
    print(f'{args.base}: {len(merged)} pipelines')
    before = len(merged)
    for name in args.inputs:
        if name.startswith('https://'):
            path = Path(tempfile.mkdtemp()) / 'responses.csv'
            with urllib.request.urlopen(name, timeout=60) as r:
                path.write_bytes(r.read())
        else:
            path = Path(name)
        records = read_list(path) if path.suffix.lower() == '.bin' else read_text(path)
        good = [n for r in records if len(r) == RECORD.size and (n := normal(r))]
        had = len(merged)
        merged.update(dict.fromkeys(good))
        print(f'{name}: {len(records)} pipelines, {len(merged) - had} new'
              + (f', {len(records) - len(good)} with impossible values dropped' if len(good) < len(records) else ''))
    if len(merged) > MOST:
        print(f'only the first {MOST} are kept: the game reads no more')
    out = args.out or args.base
    out.write_bytes(MAGIC + struct.pack('<I', RECORD.size) + b''.join(list(merged)[:MOST]))
    print(f'{out}: {min(len(merged), MOST)} pipelines ({len(merged) - before} new)')


if __name__ == '__main__':
    main()
