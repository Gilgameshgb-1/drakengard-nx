#!/usr/bin/env python3
"""prebuild_shaders_pak.py -- Offline PC pre-compiler for Switch shaders.pak.

Reads an existing Switch shaders.pak (containing kept .vs/.ps HLSL texts),
compiles every .ps text (for DESNX_DK_LEAN=0) through the exact Switch chain:
    HLSL -> drk_shader_pipe_host.exe -> GLSL 4.60 -> uam.exe -> Maxwell DKSH
computes the exact dk_cache_file() FNV-1a 64-bit key, verifies key parity
against existing non-lean records in the input pak, and writes an updated
shaders.pak ready to deploy to SD Card/switch/drakengard-nx/shader_cache/dk/.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import os
import pathlib
import struct
import subprocess
import sys
import tempfile
import time

PAK_HEADER = b"DSNX shaders 1\n\x00"
PAK_MAGIC = 0x4B505344  # "DSPK"
FNV_OFFSET = 14695981039346656037
FNV_PRIME = 1099511628211
MASK64 = (1 << 64) - 1

# Exact version string from src/gpu/rsxc_dk.c::dk_cache_file()
DK_VERSION = (
    b"dksh 3: spirv-cross glsl 460 flip-y, uam 1.1.0 level 3 with Dark Souls II's "
    b"patches (1439: no DomCSE), mesa once past 20 KB;"
)
DK_PLAIN_MINMAX = b"plain min and max;"


def fnv1a_bytes(h: int, data: bytes) -> int:
    for b in data:
        h ^= b
        h = (h * FNV_PRIME) & MASK64
    return h


def dks_sum(data: bytes) -> int:
    """Exact 8-byte-at-a-time FNV-1a checksum from src/gpu/dk_store.c::sum_of()."""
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


def dk_cache_key(stage_id: int, src: bytes, tag: bytes, spv_opt: int) -> str:
    """Exact mirror of src/gpu/rsxc_dk.c::dk_cache_file() for guest shaders."""
    h = FNV_OFFSET
    h = fnv1a_bytes(h, DK_VERSION)
    h = fnv1a_bytes(h, struct.pack("<I", spv_opt))
    h = fnv1a_bytes(h, DK_PLAIN_MINMAX)  # gpu_dk_sc_nminmax() default = 1
    h = fnv1a_bytes(h, tag)
    h = fnv1a_bytes(h, struct.pack("<I", stage_id))
    # guest shaders have entry == NULL
    h = fnv1a_bytes(h, src)
    return f"{h:016x}.dksh"


def read_pak(path: pathlib.Path) -> list[tuple[str, bytes]]:
    raw = path.read_bytes()
    if len(raw) < 16 or raw[:16] != PAK_HEADER:
        raise ValueError(f"{path}: invalid shaders.pak header")
    out: list[tuple[str, bytes]] = []
    at = 16
    while at + 40 <= len(raw):
        magic, sz, checksum, nm = struct.unpack_from("<IIQ24s", raw, at)
        if magic != PAK_MAGIC or at + 40 + sz > len(raw):
            break
        payload = raw[at + 40 : at + 40 + sz]
        if dks_sum(payload) != checksum:
            break
        name = nm.split(b"\x00", 1)[0].decode("ascii", "replace")
        out.append((name, payload))
        at += 40 + sz
    return out


def write_pak(path: pathlib.Path, records: list[tuple[str, bytes]]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("wb") as f:
        f.write(PAK_HEADER)
        for name, payload in records:
            nb = name.encode("ascii")
            if len(nb) >= 24:
                continue
            nm_field = nb + b"\x00" * (24 - len(nb))
            hdr = struct.pack("<IIQ24s", PAK_MAGIC, len(payload), dks_sum(payload), nm_field)
            f.write(hdr)
            f.write(payload)


def compile_one(
    pipe_exe: pathlib.Path,
    uam_exe: pathlib.Path,
    tmp_dir: pathlib.Path,
    stage: str,
    dksh_name: str,
    hlsl: bytes,
) -> tuple[str, bytes | None, str]:
    stem = dksh_name[:-5]
    hlsl_p = tmp_dir / f"{stem}.hlsl"
    glsl_p = tmp_dir / f"{stem}.glsl"
    dksh_p = tmp_dir / f"{stem}.dksh"
    try:
        hlsl_p.write_bytes(hlsl)
        r1 = subprocess.run(
            [str(pipe_exe), stage, str(hlsl_p), str(glsl_p)],
            capture_output=True,
            text=True,
            timeout=60,
        )
        if r1.returncode != 0 or not glsl_p.exists():
            return dksh_name, None, f"pipe rc={r1.returncode}: {(r1.stderr or r1.stdout).strip()[:200]}"
        uam_stage = "frag" if stage == "ps" else "vert"
        r2 = subprocess.run(
            [str(uam_exe), "-s", uam_stage, "-o", str(dksh_p), str(glsl_p)],
            capture_output=True,
            text=True,
            timeout=60,
        )
        if r2.returncode != 0 or not dksh_p.exists():
            return dksh_name, None, f"uam rc={r2.returncode}: {(r2.stderr or r2.stdout).strip()[:200]}"
        return dksh_name, dksh_p.read_bytes(), ""
    finally:
        for p in (hlsl_p, glsl_p, dksh_p):
            try:
                p.unlink(missing_ok=True)
            except OSError:
                pass


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--in-pak", required=True, type=pathlib.Path)
    ap.add_argument("--out-pak", required=True, type=pathlib.Path)
    ap.add_argument("--pipe-exe", default=pathlib.Path("build/pc-shader-pipe/drk_shader_pipe_host.exe"), type=pathlib.Path)
    ap.add_argument("--uam-exe", default=pathlib.Path(r"C:\msys64\opt\devkitpro\tools\bin\uam.exe"), type=pathlib.Path)
    ap.add_argument("--opt", type=int, default=40, help="Switch gpu_sc_spv_options() value (default 40)")
    ap.add_argument("--jobs", type=int, default=max(2, (os.cpu_count() or 4)))
    args = ap.parse_args()

    t0 = time.time()
    # Query exact tag from drk_shader_pipe_host.exe
    r = subprocess.run([str(args.pipe_exe), "--tag"], capture_output=True, text=True, check=True)
    tag = b""
    spv_opt = args.opt
    for line in r.stdout.splitlines():
        if line.startswith("TAG="):
            tag = line[4:].strip().encode("ascii")
    if not tag:
        raise RuntimeError(f"Failed to read TAG from {args.pipe_exe} --tag: {r.stdout}")
    print(f"[prebuild] tag={tag.decode()} opt={spv_opt}")

    records = read_pak(args.in_pak)
    existing = {name for name, _ in records}
    ps_texts = [(name, data) for name, data in records if name.endswith(".ps")]
    vs_texts = [(name, data) for name, data in records if name.endswith(".vs")]
    print(f"[prebuild] input pak: {len(records)} records ({len(vs_texts)} .vs, {len(ps_texts)} .ps)")

    # Verify key parity against existing non-lean .ps DKSH already in pak
    # GPU_SC_VS = 0, GPU_SC_PS = 1 (check gpu_shader.h)
    parity_hits = 0
    todo: list[tuple[str, str, bytes]] = []
    seen_targets: set[str] = set()
    for _nm, data in ps_texts:
        k = dk_cache_key(1, data, tag, spv_opt)
        if k in existing:
            parity_hits += 1
        elif k not in seen_targets:
            seen_targets.add(k)
            todo.append(("ps", k, data))
    print(f"[prebuild] key parity hits in existing pak: {parity_hits} / {len(ps_texts)} (need to compile: {len(todo)})")

    compiled: list[tuple[str, bytes]] = []
    failed = 0
    if todo:
        with tempfile.TemporaryDirectory(prefix="drk_prebuild_") as td:
            tmp = pathlib.Path(td)
            with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as ex:
                futs = [
                    ex.submit(compile_one, args.pipe_exe, args.uam_exe, tmp, st, k, data)
                    for st, k, data in todo
                ]
                for i, fut in enumerate(concurrent.futures.as_completed(futs), 1):
                    dksh_name, blob, err = fut.result()
                    if blob is not None:
                        compiled.append((dksh_name, blob))
                    else:
                        failed += 1
                        if failed <= 10:
                            print(f"[prebuild] FAIL {dksh_name}: {err}")
                    if i % 100 == 0 or i == len(todo):
                        print(f"[prebuild] {i}/{len(todo)} done ({len(compiled)} ok, {failed} fail, {time.time() - t0:.1f}s)")

    out_records = list(records) + compiled
    write_pak(args.out_pak, out_records)
    sz = args.out_pak.stat().st_size
    print(f"[prebuild] WROTE {args.out_pak}: {len(out_records)} records ({sz / 1048576:.2f} MiB) in {time.time() - t0:.1f}s")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
