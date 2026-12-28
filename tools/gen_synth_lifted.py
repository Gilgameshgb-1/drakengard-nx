#!/usr/bin/env python3
"""gen_synth_lifted.py — Generate synthetic PPU entry stubs & dod3-decomp hooks.

Used automatically at CMake configure/build time when build/lifted/ does not yet
contain a lifted US 1.01 EBOOT.elf. Outputs strictly into the CMake build tree
(e.g. build/nx-release/gen/synth_lifted/) so zero generated files are ever placed
inside tracked source directories.

Generates:
  - ppu_recomp.h      Exact ps3recomp HEADER_PREAMBLE + declarations for all
                      func_<ADDR> / func_<ADDR>_lifted referenced by dod3-decomp
                      and src/game/.
  - synth_lifted.cpp  Stub definitions for unhooked func_<ADDR> and hooked
                      func_<ADDR>_lifted + function_table[] referencing all
                      hooked dod3-decomp native entries so the linker retains
                      and verifies every translation unit.
  - hooks.cpp         Full DECOMP_HOOK dispatchers and g_decomp_fns[] table
                      wiring all state=done dod3-decomp native bodies
                      (MemDirect only, zero MemOverlay check overhead).
"""

from __future__ import annotations

import argparse
import ast
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
LIFTER_PY = ROOT / "third_party" / "ps3recomp" / "tools" / "ppu_lifter.py"
DECOMP_SRC = ROOT / "third_party" / "dod3-decomp" / "src"
GAME_SRC = ROOT / "src" / "game"

# Functions supplied directly by port patches (not hooked by dod3-decomp)
PORT_OWNED = {"000C1E50", "00EE7728", "00272E58"}

RET_MAP = {
    "r3": "DECOMP_RET_R3",
    "r3_64": "DECOMP_RET_R3_64",
    "r4": "DECOMP_RET_R4",
    "f1": "DECOMP_RET_F1",
    "v2": "DECOMP_RET_V2",
    "none": "DECOMP_RET_NONE",
}


def extract_header_preamble() -> str:
    """Parse FENCE_PREAMBLE and HEADER_PREAMBLE from ppu_lifter.py without importing capstone."""
    src = LIFTER_PY.read_text(encoding="utf-8")
    tree = ast.parse(src, filename=str(LIFTER_PY))
    values: dict[str, str] = {}
    for node in tree.body:
        if isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name):
            name = node.targets[0].id
            if name in ("FENCE_PREAMBLE", "HEADER_PREAMBLE"):
                values[name] = eval_str_expr(node.value, values)
    if "HEADER_PREAMBLE" not in values:
        sys.exit(f"ERROR: Could not extract HEADER_PREAMBLE from {LIFTER_PY}")
    return values["HEADER_PREAMBLE"]


def eval_str_expr(node: ast.AST, env: dict[str, str]) -> str:
    if isinstance(node, ast.Constant) and isinstance(node.value, str):
        return node.value
    if isinstance(node, ast.Name) and node.id in env:
        return env[node.id]
    if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Add):
        return eval_str_expr(node.left, env) + eval_str_expr(node.right, env)
    raise ValueError(f"Unsupported AST expression in preamble: {ast.dump(node)}")


def scan_decomp_fns() -> tuple[list[dict], list[str]]:
    """Return (done_fns, done_files) from third_party/dod3-decomp/src/fn/*.cpp."""
    fn_dir = DECOMP_SRC / "fn"
    done_fns: list[dict] = []
    done_files: list[str] = []
    seen_files: set[str] = set()

    for path in sorted(fn_dir.glob("*.cpp")):
        text = path.read_text(encoding="utf-8", errors="replace")
        file_has_done = False
        for line in text.splitlines():
            m = re.match(r"//\s*D3FN\s+([0-9A-Fa-f]{6,8})\s+(\w+)\s+ret=([\w,]+)(.*)", line)
            if not m:
                continue
            opts = dict(x.split("=", 1) for x in m.group(4).split() if "=" in x)
            state = opts.get("state", "done")
            if state != "done":
                continue
            addr = m.group(1).upper().zfill(8)
            if addr in PORT_OWNED:
                continue
            done_fns.append({
                "addr": addr,
                "name": m.group(2),
                "ret": m.group(3),
                "file": path.name,
            })
            file_has_done = True
        if file_has_done and path.name not in seen_files:
            seen_files.add(path.name)
            done_files.append(path.as_posix())

    done_fns.sort(key=lambda d: d["addr"])
    return done_fns, done_files


def scan_referenced_funcs(done_files: list[str]) -> tuple[set[str], set[str]]:
    """Collect all func_<ADDR> and func_<ADDR>_lifted referenced across decomp & src/game."""
    plain: set[str] = set()
    lifted: set[str] = set()

    scan_paths: list[pathlib.Path] = [pathlib.Path(p) for p in done_files]
    scan_paths.extend(sorted((DECOMP_SRC / "d3").glob("*.h")))
    scan_paths.extend(sorted(GAME_SRC.rglob("*.h")))
    scan_paths.extend(sorted(GAME_SRC.rglob("*.cpp")))

    rx_lifted = re.compile(r"\bfunc_([0-9A-Fa-f]{8})_lifted\b")
    rx_plain = re.compile(r"\bfunc_([0-9A-Fa-f]{8})\b(?!_lifted)")
    rx_d3call = re.compile(r"\bD3_CALL\s*\([^,]+,\s*[^,]+,\s*([0-9A-Fa-f]{8})\s*\)")

    for p in scan_paths:
        text = p.read_text(encoding="utf-8", errors="replace")
        for m in rx_lifted.finditer(text):
            lifted.add(m.group(1).upper())
        for m in rx_plain.finditer(text):
            plain.add(m.group(1).upper())
        for m in rx_d3call.finditer(text):
            plain.add(m.group(1).upper())

    return plain, lifted


def write_if_changed(path: pathlib.Path, content: str) -> None:
    data = content.encode("utf-8")
    if path.exists() and path.read_bytes() == data:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def main() -> None:
    ap = argparse.ArgumentParser(description="Generate synthetic lifted stubs and dod3-decomp hooks.")
    ap.add_argument("--out", required=True, type=pathlib.Path, help="Output directory inside build/")
    ap.add_argument("--cmake-list", type=pathlib.Path, help="Optional CMake file listing done fn/*.cpp sources")
    args = ap.parse_args()

    out_dir = args.out.resolve()
    preamble = extract_header_preamble()
    done_fns, done_files = scan_decomp_fns()
    hooked_addrs = {f["addr"] for f in done_fns}
    ref_plain, ref_lifted = scan_referenced_funcs(done_files)

    all_plain = sorted(ref_plain | hooked_addrs | PORT_OWNED)
    all_lifted = sorted(ref_lifted | hooked_addrs | PORT_OWNED)
    unhooked_plain = sorted(set(all_plain) - hooked_addrs)

    # 1. ppu_recomp.h
    hdr_lines = [
        preamble,
        "/* Synthetic M2 bring-up declarations (generated by tools/gen_synth_lifted.py). */",
        "#define DRK_SYNTH_LIFTED 1",
    ]
    for a in all_plain:
        hdr_lines.append(f"void func_{a}(ppu_context* ctx);")
    for a in all_lifted:
        hdr_lines.append(f"void func_{a}_lifted(ppu_context* ctx);")
    hdr_lines.append("")
    write_if_changed(out_dir / "ppu_recomp.h", "\n".join(hdr_lines))

    # 2. hooks.cpp (real DECOMP_HOOK + g_decomp_fns referencing all MemDirect bodies)
    hook_lines = [
        "/* Synthetic M2 dod3-decomp hooks (generated by tools/gen_synth_lifted.py; MemDirect only). */",
        '#include "cpu/decomp.h"',
        "",
    ]
    for f in done_fns:
        a, n = f["addr"], f["name"]
        hook_lines.append(f"void func_{a}_lifted(ppu_context*);")
        hook_lines.append(f"template <class M> void d3_{n}(ppu_context*);")
        hook_lines.append(f"extern template void d3_{n}<MemDirect>(ppu_context*);")
    hook_lines.append("")
    for idx, f in enumerate(done_fns):
        a, n = f["addr"], f["name"]
        hook_lines.append(f"DECOMP_HOOK({idx}, func_{a}, d3_{n}<MemDirect>)")
    hook_lines.append("")
    hook_lines.append("const DecompFn g_decomp_fns[] = {")
    for f in done_fns:
        a, n = f["addr"], f["name"]
        ret_expr = " | ".join(RET_MAP[r] for r in f["ret"].split(","))
        hook_lines.append(f'    {{ 0x{a}u, "{n}", {ret_expr}, func_{a}_lifted, d3_{n}<MemDirect>, 0, 0 }},')
    hook_lines.extend([
        "    { 0, 0, 0, 0, 0, 0, 0 },",
        "};",
        f"const int g_decomp_count = {len(done_fns)};",
        "thread_local void (*t_chk_tramp)(void*);",
        "",
    ])
    write_if_changed(out_dir / "hooks.cpp", "\n".join(hook_lines))

    # 3. synth_lifted.cpp (stubs + function_table[] referencing all hooked entries)
    stub_lines = [
        "/* Synthetic M2 lifted PPU stub table (generated by tools/gen_synth_lifted.py). */",
        '#include "ppu_recomp.h"',
        "#include <atomic>",
        "",
        "static std::atomic<uint64_t> s_synth_stub_calls{0};",
        'extern "C" uint64_t drk_synth_stub_call_count(void) { return s_synth_stub_calls.load(std::memory_order_relaxed); }',
        'extern "C" int drk_synth_is_active(void) { return 1; }',
        "",
    ]
    for a in unhooked_plain:
        stub_lines.append(f"__attribute__((weak)) void func_{a}(ppu_context* ctx) {{ s_synth_stub_calls++; if (ctx) ctx->gpr[3] = 0; }}")
    for a in all_lifted:
        stub_lines.append(f"__attribute__((weak)) void func_{a}_lifted(ppu_context* ctx) {{ s_synth_stub_calls++; if (ctx) ctx->gpr[3] = 0; }}")
    stub_lines.extend([
        "",
        'extern "C" {',
        "const func_entry function_table[] = {",
    ])
    for f in done_fns:
        a, n = f["addr"], f["name"]
        stub_lines.append(f'    {{ 0x{a}ull, func_{a}, "d3_{n}" }},')
    stub_lines.extend([
        "    { 0, 0, 0 },",
        "};",
        f"const uint64_t function_table_count = {len(done_fns)}ull;",
        "}",
        "",
    ])
    write_if_changed(out_dir / "synth_lifted.cpp", "\n".join(stub_lines))

    # 4. Optional CMake file listing the exact done fn/*.cpp files (excluding wip files)
    if args.cmake_list:
        cmake_lines = [
            "# Auto-generated by tools/gen_synth_lifted.py",
            "set(DRK_DECOMP_DONE_SOURCES",
        ]
        for p in done_files:
            cmake_lines.append(f'    "{p}"')
        cmake_lines.append(")")
        cmake_lines.append(f"set(DRK_DECOMP_DONE_FN_COUNT {len(done_fns)})")
        cmake_lines.append("")
        write_if_changed(args.cmake_list.resolve(), "\n".join(cmake_lines))

    print(
        f"[gen_synth_lifted] {len(done_fns)} done dod3-decomp functions across {len(done_files)} files, "
        f"{len(unhooked_plain)} unhooked stubs, {len(all_lifted)} lifted stubs -> {out_dir}"
    )


if __name__ == "__main__":
    main()
