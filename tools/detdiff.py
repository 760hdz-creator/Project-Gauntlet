"""Compare two guest RAM dumps from deterministic mode (GT_DETDUMP=<frame> writes out/detdump_f<frame>.bin).

    python -I tools/detdiff.py <a.bin> <b.bin> [--gap 64] [--max 60]

Prints the differing byte ranges (merged when closer than --gap), the largest first, with the first bytes of each side.
Netplay needs every peer's game state to match bit for bit; this finds what does not.
"""
import argparse
import sys

REGIONS = [  # (start, end, name): the XBE image (base 0x10000) and the runtime's memory map (runtime/src/memory.c)
    (0x00010000, 0x00011000, "xbe headers"),
    (0x00011000, 0x00114140, ".text and libs"),
    (0x00114140, 0x00116320, ".rdata"),
    (0x00116320, 0x00BF271C, ".data + BSS"),
    (0x00BF271C, 0x00C00000, "xbe tail sections"),
    (0x00C00000, 0x03F00000, "heap"),
    (0x03F00000, 0x04000000, "top of RAM"),
]


def region(a):
    for s, e, n in REGIONS:
        if s <= a < e:
            return n
    return "?"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--gap", type=int, default=64)
    ap.add_argument("--max", type=int, default=60)
    args = ap.parse_args()
    a = open(args.a, "rb").read()
    b = open(args.b, "rb").read()
    n = min(len(a), len(b))
    ranges = []
    i = 0
    # fast scan in 4 KB pages, then bytes inside differing pages
    page = 4096
    for p in range(0, n, page):
        if a[p:p + page] == b[p:p + page]:
            continue
        for k in range(p, min(p + page, n)):
            if a[k] != b[k]:
                if ranges and k - ranges[-1][1] <= args.gap:
                    ranges[-1][1] = k + 1
                    ranges[-1][2] += 1
                else:
                    ranges.append([k, k + 1, 1])
    total = sum(r[2] for r in ranges)
    print(f"{total} bytes differ in {len(ranges)} ranges")
    per = {}
    for s, e, c in ranges:
        per[region(s)] = per.get(region(s), 0) + c
    for k, v in sorted(per.items(), key=lambda x: -x[1]):
        print(f"  {k}: {v} bytes")
    for s, e, c in sorted(ranges, key=lambda r: -r[2])[:args.max]:
        print(f"{s:08X}-{e:08X} {c:6d} differ  {region(s):14s} a {a[s:s + 16].hex(' ')}")
        print(f"{'':37s}b {b[s:s + 16].hex(' ')}")
    print("first 20 by address:")
    for s, e, c in ranges[:20]:
        print(f"{s:08X}-{e:08X} {c:6d} differ  {region(s):14s} a {a[s:s + 16].hex(' ')} | b {b[s:s + 16].hex(' ')}")


if __name__ == "__main__":
    sys.exit(main())
