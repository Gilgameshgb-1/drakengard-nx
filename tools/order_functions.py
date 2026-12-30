#!/usr/bin/env python3
"""A linker script that puts the functions a profile saw running next to each other.

The text is over 200 MB in link order, so the code a frame runs is spread over thousands of pages. This makes a copy of
libnx's switch.ld with one line for each hot function straight after .crt0; the rest of the script stays as it is.

  order_functions.py --map link.map --out order.ld [--min-draws 250] <cpu_profile.bin>=<nm -n output of its ELF> ...

The map is of the build that is to be ordered: it says in which section a function really is. Use the result with
-DDRK_ORDER=order.ld. Profiles come from PS3_SWITCH_PROFILE (switch_thread.c); names are matched, so the profile's build
may be another than the map's.
"""
import argparse, bisect, collections, re, struct, sys

GROUPS = ("workers", "sound", "shared", "GameThread", "main", "RenderingThread", "rest")
THREADS = GROUPS[:2] + GROUPS[3:]


def thread_group(name):
    if name.startswith("spu") or "PhysX" in name: return "workers"
    if name.startswith("CDevSd") or "cellAudio" in name or name == "audout": return "sound"
    if name in ("GameThread", "RenderingThread"): return name
    return "main" if name == "main (libnx)" else "rest"


def read_symbols(path):
    at, names = [], []
    for line in open(path, errors="replace"):
        f = line.split()
        if len(f) == 3 and f[1] in "tTwWiI" and not f[2].startswith("$"):
            at.append(int(f[0], 16)); names.append(f[2])
    if at != sorted(at): sys.exit(f"{path}: not sorted by address (nm -n)")
    return at, names


def read_profile(path, syms, min_draws, ran, seen):
    """Adds the battle's samples: ran[function][group], and seen: the functions that are only callers."""
    at, names = syms
    data = open(path, "rb").read()
    if data[:8] != b"DOD3PRF1": sys.exit(f"{path}: not a profile")
    threads = open(path + ".names").read().split("\n")
    find = lambda a: None if a == 0xFFFFFFFF else (lambda i: names[i] if i >= 0 else None)(bisect.bisect_right(at, a) - 1)
    pending, draws = [], None

    def close():
        if draws is not None and draws >= min_draws:
            for kind, group, a in pending:
                f = find(a)
                if f is None: continue
                if kind: ran[f][group] += 1
                else: seen.add(f)
        pending.clear()

    fresh = False
    for t, flags, a, b in struct.iter_unpack("<HHII", data[20:20 + (len(data) - 20) // 12 * 12]):
        if t == 0xFFFE:
            if flags == 0: close(); draws = None
            else: draws = a
        elif t == 0xFFFF:
            if fresh: pending += [(0, None, a), (0, None, b)]
        else:
            fresh = not flags & 8
            if fresh:
                if not flags & 4: pending.append((1, thread_group(threads[t]), a))
                pending.append((0, None, b))
    close()


def read_map(path):
    """[(address, size, section)] of the input sections in .text"""
    out, name = [], None
    for line in open(path, errors="replace"):
        m = re.match(r" (\.text\S*)(?:\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+\S.*)?$", line)
        if m:
            if m[2]: out.append((int(m[2], 16), int(m[3], 16), m[1])); name = None
            else: name = m[1]
        elif name:
            m = re.match(r"\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+\S", line)
            if m: out.append((int(m[1], 16), int(m[2], 16), name))
            name = None
    return sorted(s for s in out if s[0] and s[1])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("profiles", nargs="+", help="<cpu_profile.bin>=<nm -n output>")
    ap.add_argument("--map", required=True)
    ap.add_argument("--symbols", required=True, help="nm -n output of the map's ELF")
    ap.add_argument("--script", default="C:/msys64/opt/devkitpro/libnx/switch.ld")
    ap.add_argument("--out", required=True)
    ap.add_argument("--min-draws", type=int, default=250)
    a = ap.parse_args()

    ran, seen = collections.defaultdict(collections.Counter), set()
    for p in a.profiles:
        prof, syms = p.rsplit("=", 1)
        read_profile(prof, read_symbols(syms), a.min_draws, ran, seen)

    secs = read_map(a.map)
    starts = [s[0] for s in secs]
    where = collections.defaultdict(list)
    for x, n in zip(*read_symbols(a.symbols)):
        i = bisect.bisect_right(starts, x) - 1
        if i >= 0 and x < secs[i][0] + secs[i][1]: where[n].append(secs[i])

    groups, nowhere = {g: [] for g in GROUPS}, []
    for f in set(ran) | seen:
        c = ran.get(f, collections.Counter()); n = sum(c.values())
        spots = where.get(f) or where.get(re.sub(r"(func_[0-9A-F]{8})", r"\1_lifted", f).replace("_Z13", "_Z20"), [])
        if ".cold" in f or f.startswith("___") and f.endswith("_veneer"): continue
        spots = [s for s in spots if s[2] != ".text" and s[2].count(".") > 1]
        if not spots: nowhere.append((n, f)); continue
        top = c.most_common(1)[0] if n else ("rest", 0)
        # what several threads run: no thread has two thirds of its samples
        g = "shared" if n > 1 and top[1] * 3 < n * 2 else top[0]
        size = sum(s[1] for s in spots)
        for s in {s[2] for s in spots}: groups[g].append((n > 1, n / max(size, 1), n, s, size))

    done, lines = set(), []
    for g in GROUPS:
        L = sorted(groups[g], key=lambda x: (not x[0], -x[1], x[3])); k = b = 0
        lines.append(f"\t\t/* {g} */")
        for _, _, n, s, size in L:
            if s in done: continue
            done.add(s); lines.append(f"\t\t*({s})"); k += 1; b += size
        print(f"{g}: {k} sections, {b // 1024} KB")
    script = open(a.script).read()
    mark = "\t\tKEEP (*(.crt0))\n"
    if script.count(mark) != 1: sys.exit(f"{a.script}: no single KEEP (*(.crt0)) line")
    open(a.out, "w", newline="\n").write(script.replace(mark, mark + "\n".join(lines) + "\n"))
    nowhere.sort(reverse=True)
    print(f"{len(done)} sections in {a.out}; {len(nowhere)} functions not placed, "
          f"{sum(n for n, _ in nowhere)} of {sum(sum(c.values()) for c in ran.values())} samples:")
    for n, f in nowhere[:25]: print(f"  {n} {f}")


if __name__ == "__main__":
    main()
