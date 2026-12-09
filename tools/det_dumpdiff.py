"""Differences between two HR_DET_DUMP files (sdk/runtime/app/det.cpp): how many dwords differ in each 4 KB page,
then the first differing dwords with both values.
    python tools/det_dumpdiff.py a/data_000600.bin b/data_000600.bin [rows] [--pages]"""
import struct
import sys
from collections import Counter


def load(path):
    d, out, i = open(path, "rb").read(), {}, 0
    while i + 8 <= len(d):
        va, size = struct.unpack_from("<II", d, i)
        out[va] = d[i + 8:i + 8 + size]
        i += 8 + size
    return out


args = [x for x in sys.argv[1:] if not x.startswith("--")]
a, b = load(args[0]), load(args[1])
limit = int(args[2]) if len(args) > 2 else 60
rows = []
for va in sorted(set(a) & set(b)):
    x, y = a[va], b[va]
    if x == y:
        continue
    for off in range(0, min(len(x), len(y)) - 3, 4):
        if x[off:off + 4] != y[off:off + 4]:
            rows.append((va + off, struct.unpack_from("<I", x, off)[0], struct.unpack_from("<I", y, off)[0]))
only = len(set(a) ^ set(b))
pages = Counter(r[0] & ~0xFFF for r in rows)
print(f"{len(rows)} dwords differ in {len(pages)} pages; {only} regions in only one dump")
if "--pages" in sys.argv:
    print(" ".join(f"{p:08X}:{n}" for p, n in sorted(pages.items())))
for r in rows[:limit]:
    print(f"{r[0]:08X}  {r[1]:08X}  {r[2]:08X}")
