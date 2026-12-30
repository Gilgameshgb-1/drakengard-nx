#!/usr/bin/env python3
"""Name what the Switch's sampling profiler counted (PS3_SWITCH_PROFILE, runtime/platform/switch/switch_thread.c).

usage: switch_profile.py <profile file> <symbols> [--top N] [--threads N] [--nm nm]
                         [--draws N] [--from S] [--to S] [--phase N]

<symbols>: the build's ELF (aarch64-none-elf-nm is run on it, or --nm), or a text file (.txt) of
what `nm -n -C --defined-only` printed for it. The build must be the one that made the samples.

Per thread, busiest first: its share of the samples, then its hottest functions, with their
callers (from the link register) where a function is at least 1% of the thread. The profiler
samples every 4 ms and skips a thread that did not run since its last look, so a thread's samples
are roughly its running time.

For the threads of PS3_SWITCH_PROFILE_WAITS, which are looked at every time: how much of the time
they ran, waited (in a system call) and stood ready without a core, what they waited in, and the
functions they ran under, callers included.

--draws keeps the parts where a frame has N draws or more (a battle), --from and --to those between
two times in seconds since the start, --phase those of one phase of a measuring run (DRK_PERF_AB).
"""
import argparse
import bisect
import collections
import os
import struct
import subprocess
import sys

OUTSIDE = 0xFFFFFFFF
MORE, MARK = 0xFFFF, 0xFFFE
WATCHED, STILL, SAME = 2, 4, 8
# what a wait goes through on its way to the kernel: left out of the names of what waited
PLUMBING = ("svc", "condvar", "mutex", "semaphore", "pthread_", "__syscall", "__wrap_pthread", "__real_pthread",
            "nanosleep", "usleep", "__libc_lock", "waitMulti", "waitObjects", "ueventCreate", "threadEntry", "_EntryWrap",
            "thread_entry", "__cond", "__lock", "rwlock", "eventWait", "syncpt", "nvEvent", "nvFence")


def symbols(path, nm):
    if path.endswith(".txt"):
        text = open(path, encoding="utf-8", errors="replace").read()
    else:
        text = subprocess.run([nm, "--defined-only", "-n", "-C", path], capture_output=True, text=True,
                              errors="replace").stdout
    at, names = [], []
    for line in text.splitlines():
        f = line.split(None, 2)
        if len(f) == 3 and f[1] in "tTwWiI":
            a = int(f[0], 16)
            if at and at[-1] == a:
                continue
            at.append(a)
            names.append(f[2])
    return at, names


def name_of(at, names, off):
    if off == OUTSIDE:
        return "(outside the program)"
    i = bisect.bisect_right(at, off) - 1
    return names[i] if i >= 0 else "?"


class Sample:
    __slots__ = ("thread", "flags", "pc", "lr", "up", "count")

    def __init__(self, thread, flags, pc, lr):
        self.thread, self.flags, self.pc, self.lr, self.up, self.count = thread, flags, pc, lr, [], 1


def read(path, keep):
    """The samples of the parts `keep` (seconds, draws, phase) says yes to, and those parts' looks."""
    data = open(path, "rb").read()
    if data[:8] != b"DOD3PRF1":
        sys.exit(f"{path}: not a profile (no DOD3PRF1)")
    period_us, base = struct.unpack_from("<IQ", data, 8)
    head = 20
    n = (len(data) - head) // 12
    out, last, now, wanted = [], {}, None, keep(0.0, 0, 0)
    ms = frames = 0
    kept_ms = kept_frames = 0
    current = None
    for t, flags, a, b in struct.iter_unpack("<HHII", data[head:head + n * 12]):
        if t == MARK:
            if flags == 0:
                if now is not None and wanted:
                    kept_ms += a - ms
                    kept_frames += b - frames
                now, ms, frames = a, a, b
            else:
                wanted = keep(ms / 1000, a, b)
                last_kept = {}
                for s in last.values():   # a wait that goes on into this part is counted in it from here
                    c = Sample(s.thread, s.flags, s.pc, s.lr)
                    c.up, c.count = s.up, 0
                    last_kept[s.thread] = c
                    if wanted:
                        out.append(c)
                last = last_kept
            current = None
        elif t == MORE:
            if current is not None:
                current.up += [a, b][:flags]
        elif flags & SAME:
            if t in last:
                last[t].count += 1
        else:
            current = last[t] = Sample(t, flags, a, b)
            if wanted:
                out.append(current)
    names_path = path + ".names"
    tnames = open(names_path, encoding="utf-8", errors="replace").read().splitlines() if os.path.exists(names_path) else []
    if now is None:   # a profile without marks
        kept_ms = 0
    return period_us, base, [s for s in out if s.count], tnames, kept_ms, kept_frames


def short(s, n=64):
    return s if len(s) <= n else s[:n - 1] + "…"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("profile")
    ap.add_argument("symbols")
    ap.add_argument("--nm", default="aarch64-none-elf-nm")
    ap.add_argument("--top", type=int, default=25)
    ap.add_argument("--threads", type=int, default=12)
    ap.add_argument("--draws", type=int, default=0)
    ap.add_argument("--from", dest="start", type=float, default=0)
    ap.add_argument("--to", dest="end", type=float, default=1e12)
    ap.add_argument("--phase", type=int)
    args = ap.parse_args()

    def keep(sec, draws, phase):
        return args.start <= sec < args.end and draws >= args.draws and args.phase in (None, phase)

    period_us, base, recs, tnames, ms, frames = read(args.profile, keep)
    at, names = symbols(args.symbols, args.nm)
    ran = [s for s in recs if not s.flags & STILL]
    total = max(1, len(ran))
    print(f"{len(ran)} samples, one every {period_us / 1000:.0f} ms per running thread; module at 0x{base:x}")
    if frames:
        print(f"{ms / 1000:.1f} s, {frames} frames of {ms / frames:.2f} ms")
    by_thread = collections.defaultdict(list)
    watched = collections.defaultdict(list)
    for s in recs:
        if not s.flags & STILL:
            by_thread[s.thread].append((s.pc, s.lr))
        if s.flags & WATCHED:
            watched[s.thread].append(s)

    def title(t):
        tname = tnames[t] if t < len(tnames) else f"thread {t}"
        if tname.startswith("fn+0x"):
            tname += f" ({name_of(at, names, int(tname[5:].split('#')[0], 16))})"
        return tname

    # every thread together, by function
    every = collections.Counter(name_of(at, names, s.pc) for s in ran)
    print(f"\n== all threads: the {args.top} hottest functions")
    for fn, n in every.most_common(args.top):
        print(f"  {100 * n / total:5.1f}%  {n:7d}  {fn}")

    order = sorted(by_thread, key=lambda t: -len(by_thread[t]))
    for t in order[:args.threads]:
        samples = by_thread[t]
        secs = len(samples) * period_us / 1e6
        print(f"\n== {title(t)}: {len(samples)} samples ({100 * len(samples) / total:.1f}% of all, ~{secs:.1f} s of running)")
        fns = collections.Counter()
        callers = collections.defaultdict(collections.Counter)
        for pc, lr in samples:
            fn = name_of(at, names, pc)
            fns[fn] += 1
            callers[fn][name_of(at, names, lr)] += 1
        for fn, n in fns.most_common(args.top):
            line = f"  {100 * n / len(samples):5.1f}%  {n:7d}  {fn}"
            c = [(k, v) for k, v in callers[fn].most_common(3) if k != fn]
            if c and n >= len(samples) * 0.01:
                line += "   <- " + ", ".join(f"{k} {100 * v / n:.0f}%" for k, v in c)
            print(line)

    # the watched threads: where their time goes, waiting too
    for t in sorted(watched, key=lambda t: -len(by_thread[t])):
        looks = sum(s.count for s in watched[t])
        kinds = collections.Counter()
        waits, under = collections.Counter(), collections.Counter()
        for s in watched[t]:
            fn = name_of(at, names, s.pc)
            stack = [name_of(at, names, a) for a in s.up]
            if fn.startswith("svc"):
                kinds["waited"] += s.count
                chain = []
                for f in [name_of(at, names, s.lr)] + stack:
                    if not f.startswith(PLUMBING) and (not chain or chain[-1] != f):
                        chain.append(f)
                waits[" < ".join(short(f, 48) for f in chain[:5]) or fn] += s.count
            else:
                kinds["ready, no core" if s.flags & STILL else "ran"] += s.count
                for f in {fn, *stack}:
                    under[f] += s.count
        if kinds["waited"] == looks or looks < 10:
            continue   # (one that only ever waited)
        per = ms / frames if frames else 0
        def share(n):
            return f"{100 * n / looks:5.1f}%" + (f" {per * n / looks:6.2f} ms" if per else "")
        print(f"\n== {title(t)}, all of its time" + (" (ms are per frame)" if per else ""))
        print("   " + ", ".join(f"{k} {share(n).strip()}" for k, n in kinds.most_common()))
        print("   waited in:")
        for chain, n in waits.most_common(args.top // 2):
            print(f"  {share(n)}  {chain}")
        print("   ran under (callers included):")
        for f, n in under.most_common(args.top):
            print(f"  {share(n)}  {short(f, 100)}")


if __name__ == "__main__":
    main()
