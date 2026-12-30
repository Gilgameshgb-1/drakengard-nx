#!/usr/bin/env python3
"""lift_dod3.py — Local Drakengard 3 (US 1.01) PPU/SPU static lifter for drakengard-nx.

Validates the user's decrypted PS3 US 1.01 EBOOT.elf under game_files/ (or a
specified path) and lifts PPU code, dod3-decomp hooks, and embedded SPU images
into the strictly .gitignore'd build/lifted/ directory.

Usage:
    python tools/lift_dod3.py [path/to/EBOOT.elf] [--out build/lifted] [--skip-spu] [--allow-unverified]

Legal & Hygiene Guardrail:
    All output is written exclusively under build/lifted/ (ignored by .gitignore
    and blocked by .git/hooks/pre-commit). Never copy or commit lifted C++ files
    or PS3 binaries into the repository.
"""

from __future__ import annotations

import argparse
import hashlib
import importlib.util
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent
PS3RECOMP_TOOLS = ROOT / "third_party" / "ps3recomp" / "tools"
DECOMP_ROOT = ROOT / "third_party" / "dod3-decomp"
GAME_FILES = ROOT / "game_files"

# Expected US 1.01 decrypted EBOOT.elf (BLUS31197 / NPUB31251 update 1.01)
EXPECTED_EBOOT_SIZE = 26_872_424
EXPECTED_SHA256_PREFIX = "ed89e80f2336a948"

# Native port hooks required by dod3-recomp (1.01 EBOOT addresses)
PPU_CODE_END = "0x157fc00"
PPU_HOOK_ADDRS = ("0x000C1E50", "0x00EE7728", "0x00272E58", "0x005EF4F8")

# Raw SPURS job binaries embedded inside 1.01 EBOOT.elf: (file_offset, size)
RAW_SPURS_JOBS = (
    (0x01777480, 34688),  # ShaderPatching job chain (VA 0x01787480)
    (0x0177FC00, 528),    # Boot SPURS job (VA 0x0178FC00)
)


def find_default_eboot() -> pathlib.Path | None:
    """Search game_files/ for a decrypted ELF64 BE PPC64 EBOOT candidate."""
    candidates = [
        GAME_FILES / "EBOOT_101.ELF",
        GAME_FILES / "EBOOT_101.elf",
        GAME_FILES / "EBOOT.elf",
        GAME_FILES / "EBOOT.ELF",
        GAME_FILES / "elf" / "EBOOT_101.ELF",
        GAME_FILES / "PS3_GAME" / "USRDIR" / "EBOOT.elf",
        GAME_FILES / "PS3_GAME" / "USRDIR" / "EBOOT.ELF",
    ]
    for p in candidates:
        if p.is_file():
            return p
    if GAME_FILES.is_dir():
        for p in sorted(GAME_FILES.rglob("*.elf")) + sorted(GAME_FILES.rglob("*.ELF")):
            if p.is_file():
                return p
    return None


def validate_eboot(eboot: pathlib.Path, allow_unverified: bool) -> None:
    if not eboot.is_file():
        sys.exit(f"ERROR: EBOOT not found: {eboot}")

    hdr = eboot.read_bytes()[:64]
    if len(hdr) < 64:
        sys.exit(f"ERROR: {eboot} is too small to be a valid PS3 ELF.")

    if hdr[:4] == b"SCE\x00":
        sys.exit(
            f"ERROR: {eboot} is still an encrypted PS3 SELF (magic 'SCE\\0').\n"
            "Decrypt the 1.01 update EBOOT.BIN first (e.g. RPCS3 Utilities -> Decrypt PS3 Binaries)\n"
            "and place the decrypted EBOOT.elf in game_files/EBOOT_101.ELF."
        )

    if hdr[:4] != b"\x7fELF" or hdr[4] != 2 or hdr[5] != 2:
        sys.exit(f"ERROR: {eboot} is not a 64-bit big-endian ELF (expected ELF64 BE PPC64).")

    e_machine = struct.unpack(">H", hdr[18:20])[0]
    if e_machine != 21:  # EM_PPC64
        sys.exit(f"ERROR: {eboot} has e_machine={e_machine}, expected 21 (EM_PPC64).")

    size = eboot.stat().st_size
    sha = hashlib.sha256()
    with eboot.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            sha.update(chunk)
    digest = sha.hexdigest()

    print(f"[lift_dod3] EBOOT:  {eboot}")
    print(f"[lift_dod3] Size:   {size:,} bytes (expected {EXPECTED_EBOOT_SIZE:,})")
    print(f"[lift_dod3] SHA256: {digest}")

    size_ok = size == EXPECTED_EBOOT_SIZE
    sha_ok = digest.startswith(EXPECTED_SHA256_PREFIX)
    if not (size_ok and sha_ok):
        msg = (
            f"EBOOT does not match US 1.01 update (expected {EXPECTED_EBOOT_SIZE:,} bytes, "
            f"SHA-256 prefix {EXPECTED_SHA256_PREFIX}...)."
        )
        if allow_unverified:
            print(f"[lift_dod3] WARNING: {msg} Continuing due to --allow-unverified.")
        else:
            sys.exit(
                f"ERROR: {msg}\n"
                "Ensure you decrypted the 1.01 update EBOOT.BIN (not 1.00 disc EBOOT.BIN).\n"
                "Pass --allow-unverified only for experimental non-1.01 testing."
            )


def run_step(label: str, cmd: list[str], cwd: pathlib.Path, env: dict[str, str] | None = None) -> None:
    t0 = time.time()
    print(f"[lift_dod3] Running {label}...", flush=True)
    proc = subprocess.run(
        cmd,
        cwd=str(cwd),
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        errors="replace",
    )
    elapsed = time.time() - t0
    if proc.returncode != 0:
        tail = "\n".join(proc.stdout.splitlines()[-40:])
        sys.exit(f"ERROR: {label} failed (exit {proc.returncode}) after {elapsed:.1f}s:\n{tail}")
    print(f"[lift_dod3] {label:<24s} OK ({elapsed:.1f}s)", flush=True)


def lift_spu(eboot: pathlib.Path, out_dir: pathlib.Path) -> None:
    spu_dir = out_dir / "spu"
    img_dir = spu_dir / "images"
    img_dir.mkdir(parents=True, exist_ok=True)

    run_step(
        "extract_spu_images",
        [sys.executable, "-X", "utf8", str(PS3RECOMP_TOOLS / "extract_spu_images.py"), str(eboot), "--output", str(img_dir)],
        ROOT,
    )

    eboot_bytes = eboot.read_bytes()
    for file_off, byte_len in RAW_SPURS_JOBS:
        va = file_off + 0x10000
        raw_path = spu_dir / f"job_{va:08X}.bin"
        out_elf = img_dir / f"spurs_job_{va:08X}.elf"
        raw_path.write_bytes(eboot_bytes[file_off : file_off + byte_len])
        try:
            run_step(
                f"wrap_spu_{va:08X}",
                [
                    sys.executable,
                    "-X",
                    "utf8",
                    str(PS3RECOMP_TOOLS / "wrap_spu_elf.py"),
                    str(raw_path),
                    "--base",
                    "0x0",
                    "--entry",
                    "0x0",
                    "--out",
                    str(out_elf),
                ],
                ROOT,
            )
        finally:
            raw_path.unlink(missing_ok=True)

    # Build the MultiStream DSP plugin block and the MP3 stand-in as SPU ELFs
    # at the local-store addresses the mixer loads them to, and collect the
    # function seeds the lifter needs for their pointer-table entries.
    overlay_proc = subprocess.run(
        [sys.executable, "-X", "utf8", str(ROOT / "tools" / "make_spu_overlays.py"), "wrap"],
        cwd=str(ROOT),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        errors="replace",
    )
    if overlay_proc.returncode != 0:
        sys.exit(f"ERROR: make_spu_overlays wrap failed:\n{overlay_proc.stdout}\n{overlay_proc.stderr}")
    if overlay_proc.stderr.strip():
        print(overlay_proc.stderr.strip())
    overlay_args = overlay_proc.stdout.split()

    extra_args = [
        "--extra-funcs", "spu_0018_at_0186C400=0x3288,0x3298,0xF9E8,0x10000,0x10008,0x170E0,0x17420",
        "--extra-funcs", "spu_0015_at_01842000=0x10000",
        "--extra-funcs", "spu_0000_at_01782D80=0x505C",
        "--extra-funcs", "spu_0020_at_018A7B80=0x31B8,0x31C8,0xDF90,0xED58",
        "--extra-funcs", "spu_0014_at_0182D180=0xBDC8,0xC240,0xE588,0x12AF8,0x12DBC",
        "--regions", "spu_0013_at_01822700:abi",
        "--regions", "spu_0014_at_0182D180:abi",
        "--regions", "spu_0015_at_01842000:abi",
        "--regions", "spu_0016_at_0185CA80:abi",
        "--regions", "spu_0017_at_01862C00:abi",
        "--regions", "spu_0018_at_0186C400:abi",
        "--regions", "spu_0019_at_0188A080:abi",
        "--regions", "spu_0020_at_018A7B80:abi",
        "--regions", "spu_0021_at_018C5380:abi",
        "--regions", "spu_0022_at_018E5200:abi",
        "--regions", "spu_0023_at_018EA200:abi",
        "--regions", "spu_0000_at_01782D80",
        "--native-hook", "spurs_job_01787480=0x528:dod3_spu_lzf_literal_hook",
        "--native-hook", "spurs_job_01787480=0x638:dod3_spu_lzf_match_hook",
        "--native-hook", "spurs_job_01787480=0x560:dod3_spu_lzf_token_hook",
        "--native-hook", "spurs_job_01787480=0x6A0:dod3_spu_patch_loop_hook",
        "--native-hook", "spu_ovl_msdsp_37000=0x39350:dod3_msdsp_biquad_a_hook",
        "--native-hook", "spu_ovl_msdsp_37000=0x39630:dod3_msdsp_biquad_b_hook",
        "--native-hook", "spu_ovl_msdsp_37000=0x37C38:dod3_msdsp_reverb_hook",
        "--native-hook", "spu_ovl_msdsp_37000=0x37218:dod3_msdsp_filter2_hook",
        "--native-hook", "spu_ovl_msdsp_37000=0x38940:dod3_msdsp_late_hook",
        "--native-hook", "spu_ovl_msdsp_37000=0x371A8:dod3_msdsp_fir3_hook",
        "--native-hook", "spu_ovl_msdsp_37000=0x377D0:dod3_msdsp_ring8_hook",
        "--native-hook", "spu_ovl_mp3native_1A900=0x1A910:dod3_mp3_standin_hook",
    ] + overlay_args
    run_step(
        "build_spu_workloads",
        [
            sys.executable,
            "-X",
            "utf8",
            str(PS3RECOMP_TOOLS / "build_spu_workloads.py"),
            "--images", str(img_dir),
            "--lifted", str(spu_dir),
            "--out", str(spu_dir / "spu_workloads.c"),
            "--register-fn", "dod3_spu_register_all",
            "--constructor",
            "--title", "dod3",
            *extra_args,
        ],
        ROOT,
    )
    run_step(
        "make_spu_overlays_register",
        [sys.executable, "-X", "utf8", str(ROOT / "tools" / "make_spu_overlays.py"), "register"],
        ROOT,
    )


def main() -> None:
    ap = argparse.ArgumentParser(description="Lift Drakengard 3 US 1.01 EBOOT.elf into build/lifted/.")
    ap.add_argument("eboot", nargs="?", type=pathlib.Path, help="Path to decrypted 1.01 EBOOT.elf (auto-searched in game_files/ if omitted)")
    ap.add_argument("--out", type=pathlib.Path, default=ROOT / "build" / "lifted", help="Output directory (must be under build/)")
    ap.add_argument("--skip-spu", action="store_true", help="Lift PPU + dod3-decomp hooks only (skip SPU images)")
    ap.add_argument("--spu-only", action="store_true", help="Re-lift SPU images & regions only (skip PPU/decomp)")
    ap.add_argument("--allow-unverified", action="store_true", help="Bypass US 1.01 size/SHA-256 verification")
    args = ap.parse_args()

    out_dir = args.out.resolve()
    try:
        out_dir.relative_to((ROOT / "build").resolve())
    except ValueError:
        sys.exit(f"ERROR: --out ({out_dir}) must reside inside {ROOT / 'build'} so lifted code is never tracked by Git.")

    eboot = args.eboot.resolve() if args.eboot else find_default_eboot()
    if eboot is None:
        sys.exit(
            "ERROR: No decrypted EBOOT.elf found in game_files/.\n"
            "Place your decrypted Drakengard 3 US 1.01 EBOOT.elf at:\n"
            f"  {GAME_FILES / 'EBOOT_101.ELF'}\n"
            "and re-run: python tools/lift_dod3.py"
        )

    validate_eboot(eboot, args.allow_unverified)

    if args.spu_only:
        lift_spu(eboot, out_dir)
        return

    if importlib.util.find_spec("capstone") is None:
        sys.exit("ERROR: Python package 'capstone' is missing. Install it with: python -m pip install capstone")

    loader_dir = out_dir / "loader"
    ppu_dir = out_dir / "ppu"
    ppu_hooked_dir = out_dir / "ppu_hooked"
    decomp_gen_dir = out_dir / "decomp_gen"
    decomp_db_dir = out_dir / "decomp_db"

    for d in (loader_dir, ppu_dir, ppu_hooked_dir, decomp_gen_dir, decomp_db_dir):
        d.mkdir(parents=True, exist_ok=True)

    # Step 1: Analyze ELF functions and firmware imports
    run_step(
        "ppu_loader",
        [sys.executable, "-X", "utf8", str(PS3RECOMP_TOOLS / "ppu_loader.py"), str(eboot), "-o", str(loader_dir)],
        ROOT,
    )

    stem = eboot.stem
    funcs_json = loader_dir / f"{stem}.functions.json"
    imports_json = loader_dir / f"{stem}.imports.json"
    if not funcs_json.is_file() or not imports_json.is_file():
        sys.exit(f"ERROR: Expected {funcs_json.name} and {imports_json.name} from ppu_loader.py")

    # Step 2: Lift PPU code into build/lifted/ppu/
    hook_flags: list[str] = []
    for addr in PPU_HOOK_ADDRS:
        hook_flags.extend(["--hook", addr])
    run_step(
        "ppu_lifter",
        [
            sys.executable,
            "-X",
            "utf8",
            str(PS3RECOMP_TOOLS / "ppu_lifter.py"),
            str(eboot),
            "--functions", str(funcs_json),
            "--hle-stubs", str(imports_json),
            "--code-end", PPU_CODE_END,
            "--nonvolatile-locals",
            *hook_flags,
            "-o", str(ppu_dir),
        ],
        ROOT,
    )

    # Step 3: Hook dod3-decomp native bodies (--no-check for Switch)
    env = os.environ.copy()
    env["D3_LIFT"] = str(ppu_dir)
    env["D3_LIFT_OUT"] = str(ppu_hooked_dir)
    env["D3_DB"] = str(decomp_db_dir)
    env["D3_GEN_OUT"] = str(decomp_gen_dir)
    run_step(
        "dod3-decomp gen.py",
        [sys.executable, "-X", "utf8", "-I", str(DECOMP_ROOT / "tools" / "gen.py"), "--no-check"],
        DECOMP_ROOT,
        env=env,
    )

    # Step 4: Optional SPU extraction & lifting
    if not args.skip_spu:
        lift_spu(eboot, out_dir)

    ppu_units = sorted(ppu_hooked_dir.glob("ppu_recomp_*.cpp"))
    print(
        f"\n[lift_dod3] DONE: {len(ppu_units)} hooked PPU units in {ppu_hooked_dir}\n"
        f"[lift_dod3] Next step: .\\tools\\build_nx.ps1 -Reconfigure"
    )


if __name__ == "__main__":
    main()
