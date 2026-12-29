#!/usr/bin/env python3
"""Offline UE3 PS3 Shader Extractor & Bit-Exact Switch Pre-Compiler for Drakengard 3.

Extracts raw PS3 RSX vertex & fragment microcode from:
  - GLOBALSHADERCACHE-PS3.BIN (GSMB)
  - All COOKEDPS3/*.XXX packages (SeekFreeShaderCache exports, LZF-compressed FPs)

Then decompiles + compiles every unique shader on PC using drk_shader_pipe_host.exe
(linked with the exact same rsx_fp_decompiler / rsxc_shader / glslang / SPIRV-Cross /
patched third_party/uam as the Switch .nro) and writes a ready-to-deploy Switch
shaders.pak (DKPS format).
"""
import argparse
import concurrent.futures as cf
import glob
import hashlib
import os
import struct
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "refs" / "dod3-recomp" / "tools"))
from ue3 import upk  # noqa: E402


def lzf_decompress(src: bytes) -> bytes:
    out = bytearray()
    i = 0
    n = len(src)
    while i < n:
        ctrl = src[i]
        i += 1
        if ctrl < 32:
            ln = ctrl + 1
            out += src[i : i + ln]
            i += ln
        else:
            ln = ctrl >> 5
            ref = len(out) - ((ctrl & 0x1F) << 8) - 1
            if ln == 7:
                ln += src[i]
                i += 1
            ref -= src[i]
            i += 1
            ln += 2
            for _ in range(ln):
                out.append(out[ref])
                ref += 1
    return bytes(out)


def fp_code_hash_py(ucode: bytes) -> bytes:
    """Hash RSX FP instructions ignoring inline 16-byte constant slots (16-bit half-word swapped)."""
    h = hashlib.sha1()
    off = 0
    n = len(ucode)
    while off + 16 <= n:
        w0, w1, w2, w3 = struct.unpack_from(">IIII", ucode, off)
        w0 = ((w0 & 0xFFFF) << 16) | (w0 >> 16)
        w1 = ((w1 & 0xFFFF) << 16) | (w1 >> 16)
        w2 = ((w2 & 0xFFFF) << 16) | (w2 >> 16)
        w3 = ((w3 & 0xFFFF) << 16) | (w3 >> 16)
        h.update(struct.pack("<IIII", w0, w1, w2, w3))
        off += 16
        # Check inline constant: src0/1/2 type == 2 (FP_REG_TYPE_CONST) in w1/w2/w3 low 2 bits
        if ((w1 & 3) == 2) or ((w2 & 3) == 2) or ((w3 & 3) == 2):
            off += 16
        if w0 & 1:  # FP_END
            break
    return h.digest()


def extract_shadercache_bytes(u: bytes, base_off: int, is_gsmb: bool):
    vs_map = {}
    ps_map = {}
    if is_gsmb:
        n_sh = struct.unpack_from(">I", u, 0x11)[0]
        off = 0x15
    else:
        off = base_off + 0x15
        n_sh = struct.unpack_from(">I", u, off)[0]
        off += 4
    for _ in range(n_sh):
        if is_gsmb:
            slen = struct.unpack_from(">I", u, off)[0]
            off += 4 + slen
        else:
            off += 8  # FName (index + number)
        off += 36  # 16B guid + 20B sha1
        skip_off = struct.unpack_from(">I", u, off)[0]
        off += 4
        body = u[off:skip_off]
        if len(body) >= 4:
            cnt = struct.unpack_from(">I", body, 0)[0]
            p = 4 + cnt * 2
            if p + 6 <= len(body):
                plat = body[p + 1]
                code_len = struct.unpack_from(">I", body, p + 2)[0]
                code = body[p + 6 : p + 6 + code_len]
                if plat == 0 and len(code) >= 16:
                    ulen = struct.unpack_from(">I", code, 0)[0]
                    if ulen >= 16 and (ulen & 15) == 0 and 16 + ulen <= len(code):
                        raw_vs = code[16 : 16 + ulen]
                        k = hashlib.sha1(raw_vs).digest()
                        if k not in vs_map:
                            vs_map[k] = raw_vs
                elif plat == 3 and len(code) >= 0x20:
                    csz = struct.unpack_from(">H", code, 0x10)[0]
                    usz = struct.unpack_from(">H", code, 0x1A)[0]
                    raw = code[0x20 : 0x20 + csz]
                    dec = lzf_decompress(raw) if usz else raw
                    if len(dec) >= 16 and (len(dec) & 15) == 0:
                        k = fp_code_hash_py(dec)
                        if k not in ps_map:
                            ps_map[k] = dec
        off = skip_off
    return vs_map, ps_map


def scan_xxx(xp: str):
    try:
        u = upk.decompress(xp)
        _, _, _, exps = upk.tables(u)
        vs_map = {}
        ps_map = {}
        caches = 0
        for e in exps:
            if e["name"] == "SeekFreeShaderCache":
                v2, p2 = extract_shadercache_bytes(u, e["off"], False)
                vs_map.update(v2)
                ps_map.update(p2)
                caches += 1
        return caches, 0, vs_map, ps_map
    except Exception:
        return 0, 1, {}, {}


PAK_HEADER = b"DSNX shaders 1\n\x00"
PAK_MAGIC = 0x4B505344  # "DSPK"
FNV_OFFSET = 14695981039346656037
FNV_PRIME = 1099511628211
MASK64 = (1 << 64) - 1


def dks_sum(data: bytes) -> int:
    h = FNV_OFFSET
    n = len(data)
    i = 0
    end8 = n - (n & 7)
    while i < end8:
        (w,) = struct.unpack_from("<Q", data, i)
        h = ((h ^ w) * FNV_PRIME) & MASK64
        h ^= h >> 32
        i += 8
    while i < n:
        h = ((h ^ data[i]) * FNV_PRIME) & MASK64
        i += 1
    return h


def write_pak(out_path: Path, dksh_dir: Path, merge_pak: str = ""):
    entries: dict[str, bytes] = {}
    if merge_pak and os.path.exists(merge_pak):
        raw = Path(merge_pak).read_bytes()
        if len(raw) >= 16 and raw[:16] == PAK_HEADER:
            at = 16
            while at + 40 <= len(raw):
                magic, sz, _, nm = struct.unpack_from("<IIQ24s", raw, at)
                if magic != PAK_MAGIC or at + 40 + sz > len(raw):
                    break
                name = nm.split(b"\0", 1)[0].decode("ascii", "replace")
                # Keep only compiled .dksh blobs (skip bloated .ps/.vs HLSL texts)
                if name.endswith(".dksh"):
                    entries[name] = raw[at + 40 : at + 40 + sz]
                at += 40 + sz
    added = 0
    for p in sorted(dksh_dir.glob("*.dksh")):
        if p.name not in entries:
            added += 1
        entries[p.name] = p.read_bytes()

    out_path.parent.mkdir(parents=True, exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(PAK_HEADER)
        for name, data in entries.items():
            nm_b = name.encode("ascii")[:23].ljust(24, b"\x00")
            f.write(struct.pack("<IIQ24s", PAK_MAGIC, len(data), dks_sum(data), nm_b))
            f.write(data)
    total_mb = out_path.stat().st_size / (1024 * 1024)
    print(f"[ue3] Wrote {out_path}: {len(entries)} .dksh records (+{added} new), {total_mb:.2f} MiB")


def run_batch_worker(args_tuple):
    pipe, mode_flag, stage, list_file, dksh_dir = args_tuple
    env = os.environ.copy()
    env["PATH"] = r"C:\mingw64\bin;" + env.get("PATH", "")
    r = subprocess.run([pipe, mode_flag, stage, str(list_file), str(dksh_dir)],
                       capture_output=True, text=True, env=env)
    return r.returncode, r.stdout.strip(), r.stderr.strip()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cooked", default=str(ROOT / "game_files" / "PS3_GAME" / "USRDIR" / "SQEX03GAME" / "COOKEDPS3"))
    ap.add_argument("--dump-dir", default=str(ROOT / "build" / "ue3_shaders"))
    ap.add_argument("--pipe", default=str(ROOT / "build" / "pc-shader-pipe" / "drk_shader_pipe_host.exe"))
    ap.add_argument("--mode", choices=("ue3", "de2"), default="ue3")
    ap.add_argument("--out-pak", default="")
    ap.add_argument("--merge-pak", default="")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 8)
    ap.add_argument("--scan-only", action="store_true")
    ap.add_argument("--skip-scan", action="store_true")
    ap.add_argument("--ps-only", action="store_true")
    args = ap.parse_args()

    out_dir = Path(args.dump_dir)
    if not args.skip_scan:
        t0 = time.time()
        gsmb = os.path.join(args.cooked, "GLOBALSHADERCACHE-PS3.BIN")
        d = open(gsmb, "rb").read()
        all_vs, all_ps = extract_shadercache_bytes(d, 0, True)
        print(f"[ue3] GLOBALSHADERCACHE-PS3.BIN: {len(all_vs)} VS, {len(all_ps)} PS (code-deduped)")

        xxxs = sorted(glob.glob(os.path.join(args.cooked, "*.XXX")))
        ok = err = 0
        with cf.ProcessPoolExecutor(max_workers=args.jobs) as ex:
            for caches, e, vm, pm in ex.map(scan_xxx, xxxs, chunksize=24):
                ok += caches
                err += e
                for k, v in vm.items():
                    if k not in all_vs:
                        all_vs[k] = v
                for k, v in pm.items():
                    if k not in all_ps:
                        all_ps[k] = v
        print(f"[ue3] Scanned {len(xxxs)} .XXX ({ok} caches, {err} err) in {time.time()-t0:.1f}s:")
        print(f"      UNIQUE RSX Vertex Programs  : {len(all_vs)}")
        print(f"      UNIQUE RSX Fragment Programs: {len(all_ps)} (code-only deduped)")

        (out_dir / "vs").mkdir(parents=True, exist_ok=True)
        (out_dir / "ps").mkdir(parents=True, exist_ok=True)
        for k, v in all_vs.items():
            (out_dir / "vs" / f"{k.hex()[:16]}.bin").write_bytes(v)
        for k, v in all_ps.items():
            (out_dir / "ps" / f"{k.hex()[:16]}.bin").write_bytes(v)
        print(f"[ue3] Wrote raw RSX microcode to {out_dir}")
        if args.scan_only:
            return 0

    mode_flag = "--de2-batch" if args.mode == "de2" else "--ue3-batch"
    dksh_dir = out_dir / ("dksh_de2" if args.mode == "de2" else "dksh")
    dksh_dir.mkdir(parents=True, exist_ok=True)
    lists_dir = out_dir / "lists"
    lists_dir.mkdir(parents=True, exist_ok=True)

    stages = ("ps",) if args.ps_only else ("ps", "vs")
    for stage in stages:
        files = sorted(glob.glob(str(out_dir / stage / "*.bin")))
        if not files:
            continue
        t1 = time.time()
        n_workers = min(args.jobs, len(files))
        chunks = [files[i::n_workers] for i in range(n_workers)]
        tasks = []
        for idx, ch in enumerate(chunks):
            lf = lists_dir / f"{stage}_{idx:02d}.txt"
            lf.write_text("\n".join(ch))
            tasks.append((args.pipe, mode_flag, stage, lf, dksh_dir))
        print(f"[ue3] Compiling {len(files)} {stage.upper()} across {n_workers} workers...")
        with cf.ThreadPoolExecutor(max_workers=n_workers) as ex:
            for idx, (rc, out, err) in enumerate(ex.map(run_batch_worker, tasks)):
                if rc != 0:
                    print(f"  [worker {idx}] rc={rc} {err}")
                elif out:
                    print(f"  [worker {idx}] {out}")
        print(f"[ue3] {stage.upper()} done in {time.time()-t1:.1f}s")

    if args.out_pak:
        write_pak(Path(args.out_pak), dksh_dir, args.merge_pak)
    return 0


if __name__ == "__main__":
    sys.exit(main())
