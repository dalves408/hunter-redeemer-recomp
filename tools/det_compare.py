"""Compare two HR_DET_HASH logs (sdk/runtime/app/det.h): the first frame whose game data differs, how many frames
differ, and at the block dumps (every 60 frames) which 4 KB of the image's data and which 64 KB of the heap differ.

    python tools/det_compare.py a.txt b.txt [--blocks N]
"""
import sys
from collections import defaultdict


def load(path):
    frames, reads, blocks = {}, {}, defaultdict(dict)
    with open(path) as f:
        for line in f:
            p = line.split()
            if not p:
                continue
            if p[0] == "F" and len(p) >= 3:
                frames[int(p[1])] = p[2]
                reads[int(p[1])] = int(p[3]) if len(p) > 3 else 0
            elif p[0] in ("D", "H") and len(p) == 4:
                blocks[int(p[1])][(p[0], int(p[2], 16))] = p[3]
    return frames, reads, blocks


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    show = 3
    if "--blocks" in sys.argv:
        show = int(sys.argv[sys.argv.index("--blocks") + 1])
        args = [a for a in args if a != str(show)]
    a, b = load(args[0]), load(args[1])
    common = sorted(set(a[0]) & set(b[0]))
    if not common:
        print("no frames in common")
        return
    diff = [f for f in common if a[0][f] != b[0][f]]
    rdiff = [f for f in common if a[1][f] != b[1][f]]
    print(f"frames compared: {len(common)} (0..{common[-1]})")
    print(f"game data differs on {len(diff)} frames" + (f", first at {diff[0]}" if diff else ""))
    if diff:
        # runs of differing frames: a blip that clears differs from a lasting split
        runs, start, prev = [], diff[0], diff[0]
        for f in diff[1:]:
            if f != prev + 1:
                runs.append((start, prev))
                start = f
            prev = f
        runs.append((start, prev))
        print("runs: " + ", ".join(f"{x}-{y}" if x != y else f"{x}" for x, y in runs[:20]) + (" ..." if len(runs) > 20 else ""))
    print(f"clock reads per frame differ on {len(rdiff)} frames" + (f", first at {rdiff[0]}" if rdiff else ""))
    if rdiff:
        f = rdiff[0]
        print(f"  frame {f}: {a[1][f]} vs {b[1][f]} reads")
    shown = 0
    for f in sorted(set(a[2]) & set(b[2])):
        ba, bb = a[2][f], b[2][f]
        keys = sorted(set(ba) | set(bb))
        d = [k for k in keys if ba.get(k) != bb.get(k)]
        if not d:
            continue
        data = [k for k in d if k[0] == "D"]
        heap = [k for k in d if k[0] == "H"]
        print(f"blocks at frame {f}: {len(data)} data pages, {len(heap)} heap blocks differ")
        if data:
            print("  data: " + " ".join(f"{k[1]:08X}" for k in data[:40]) + (" ..." if len(data) > 40 else ""))
        if heap:
            print("  heap: " + " ".join(f"{k[1]:08X}" for k in heap[:40]) + (" ..." if len(heap) > 40 else ""))
        shown += 1
        if shown >= show:
            break


if __name__ == "__main__":
    main()
