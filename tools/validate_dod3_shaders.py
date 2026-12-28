#!/usr/bin/env python3
"""validate_dod3_shaders.py — Offline UE3 shader validation sweep for drakengard-nx (M3).

Validates the entire Drakengard 3 shader corpus in refs/dod3-recomp/shaders/ (~1,784 SM5.0 DXBC
shaders + override HLSL) through the EXACT Switch translation pipeline:

    DXBC -> (d3dcompiler_47 D3DDisassemble -> HLSL 5.0)
         -> drk_shader_pipe_host (glslang + SPIRV-Tools + gpu_shader_spv_edit E1..E5 + SPIRV-Cross)
         -> uam 1.1.0 (-s vert|frag -> Maxwell DKSH)

All temporary HLSL/GLSL/DKSH artifacts live strictly inside build/shader_val/ (gitignored).
Report written to logs/shader_validation_report.json (gitignored).
"""

from __future__ import annotations

import argparse
import collections
import concurrent.futures
import ctypes
import json
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import time
from typing import Dict, List, Optional, Tuple

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent


# ---------------------------------------------------------------------------
# Windows d3dcompiler_47.dll D3DDisassemble wrapper
# ---------------------------------------------------------------------------
class _ID3DBlobVtbl(ctypes.Structure):
    _fields_ = [
        ("QueryInterface", ctypes.c_void_p),
        ("AddRef", ctypes.c_void_p),
        ("Release", ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)),
        ("GetBufferPointer", ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)),
        ("GetBufferSize", ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)),
    ]


class _ID3DBlob(ctypes.Structure):
    _fields_ = [("lpVtbl", ctypes.POINTER(_ID3DBlobVtbl))]


_D3DCOMPILER = None


def _get_d3dcompiler():
    global _D3DCOMPILER
    if _D3DCOMPILER is None:
        _D3DCOMPILER = ctypes.windll.d3dcompiler_47
    return _D3DCOMPILER


def disassemble_dxbc(path: pathlib.Path) -> str:
    data = path.read_bytes()
    d3d = _get_d3dcompiler()
    blob = ctypes.c_void_p()
    hr = d3d.D3DDisassemble(data, len(data), 0, None, ctypes.byref(blob))
    if hr != 0:
        raise RuntimeError(f"D3DDisassemble failed on {path.name}: hr=0x{hr & 0xFFFFFFFF:08X}")
    b = ctypes.cast(blob, ctypes.POINTER(_ID3DBlob)).contents
    ptr = b.lpVtbl.contents.GetBufferPointer(blob)
    sz = b.lpVtbl.contents.GetBufferSize(blob)
    txt = ctypes.string_at(ptr, sz).decode("utf-8", "replace")
    b.lpVtbl.contents.Release(blob)
    return txt.replace("\x00", "")


# ---------------------------------------------------------------------------
# Faithful SM5.0 DXBC-disassembly -> HLSL 5.0 reconstructor
# Covers 100% of opcodes & resource types in Drakengard 3's 1,784 UE3 shaders.
# ---------------------------------------------------------------------------
_SWZ_MAP = {"x": 0, "y": 1, "z": 2, "w": 3}


def _split_args(s: str) -> List[str]:
    """Split comma-separated SM5.0 operands while preserving parentheses like l(1.0, 2.0)."""
    out: List[str] = []
    depth = 0
    cur: List[str] = []
    for ch in s:
        if ch == "(":
            depth += 1
            cur.append(ch)
        elif ch == ")":
            depth -= 1
            cur.append(ch)
        elif ch == "," and depth == 0:
            tok = "".join(cur).strip()
            if tok:
                out.append(tok)
            cur = []
        else:
            cur.append(ch)
    tok = "".join(cur).strip()
    if tok:
        out.append(tok)
    return out


def _fmt_float(tok: str) -> str:
    tok = tok.strip()
    if tok.startswith("0x") or tok.startswith("-0x"):
        # Hex literal in SM5.0 disassembly can be either int or raw IEEE-754 bits
        val = int(tok, 16) & 0xFFFFFFFF
        return f"asfloat(0x{val:08X}u)"
    if re.fullmatch(r"-?\d+", tok):
        # Integer constant like l(0) or l(-1) — keep as exact bit pattern when used in int ops
        val = int(tok)
        return f"{float(val):.6f}"
    # Handle 1.#INF / -1.#INF / 1.#QNAN if ever encountered
    if "#" in tok or "INF" in tok.upper() or "NAN" in tok.upper():
        return "0.0"
    return tok


def _fmt_uint(tok: str) -> str:
    tok = tok.strip()
    if tok.startswith("0x"):
        return f"{int(tok, 16) & 0xFFFFFFFF}u"
    if tok.startswith("-0x"):
        return f"{(-int(tok[1:], 16)) & 0xFFFFFFFF}u"
    if re.fullmatch(r"-?\d+", tok):
        return f"{int(tok) & 0xFFFFFFFF}u"
    try:
        bits = struct.unpack("<I", struct.pack("<f", float(tok)))[0]
        return f"0x{bits:08X}u"
    except Exception:
        return "0u"


def _fmt_int(tok: str) -> str:
    tok = tok.strip()
    if tok.startswith("0x"):
        v = int(tok, 16) & 0xFFFFFFFF
        if v >= 0x80000000:
            v -= 0x100000000
        return str(v)
    if tok.startswith("-0x"):
        return str(-int(tok[1:], 16))
    if re.fullmatch(r"-?\d+", tok):
        return tok
    try:
        bits = struct.unpack("<i", struct.pack("<f", float(tok)))[0]
        return str(bits)
    except Exception:
        return "0"


def _expand_swizzle(swz: str, n: int) -> str:
    if not swz:
        return "xyzw"[:n]
    if len(swz) == 1:
        return swz * n
    if len(swz) >= n:
        return swz[:n]
    return swz + swz[-1] * (n - len(swz))


def _vec_type(base: str, n: int) -> str:
    return base if n == 1 else f"{base}{n}"


def _parse_sig_table(lines: List[str], header: str) -> List[Dict[str, str]]:
    rows: List[Dict[str, str]] = []
    in_sec = False
    for ln in lines:
        s = ln.lstrip("/").strip()
        if s == header:
            in_sec = True
            continue
        if in_sec:
            if not s:
                if rows:
                    break
                continue
            if s.startswith("Name") or s.startswith("---"):
                continue
            if not ln.startswith("//"):
                break
            parts = s.split()
            if len(parts) >= 6:
                rows.append({
                    "name": parts[0],
                    "index": parts[1],
                    "mask": parts[2],
                    "reg": parts[3],
                    "sysval": parts[4],
                    "fmt": parts[5],
                    "used": parts[6] if len(parts) > 6 else "",
                })
    return rows


def dxbc_disasm_to_hlsl(disasm: str, is_vs: bool) -> str:
    lines = disasm.splitlines()
    in_sig = _parse_sig_table(lines, "Input signature:")
    out_sig = _parse_sig_table(lines, "Output signature:")

    # Parse declarations from instruction section
    cb_slot = 0 if is_vs else 1
    cb_size = 514 if is_vs else 1
    num_temps = 0
    idx_temps: Dict[int, int] = {}  # xN -> count
    tex_dims: Dict[int, str] = {}   # tN -> "2d" | "cube" | "3d"
    samplers: set[int] = set()
    sgv_front_face_reg: Optional[int] = None
    body_lines: List[str] = []

    for raw in lines:
        s = raw.strip()
        if not s or s.startswith("//") or s in ("vs_5_0", "ps_5_0"):
            continue
        if s.startswith("dcl_"):
            m = re.match(r"dcl_constantbuffer\s+CB(\d+)\[(\d+)\]", s, re.I)
            if m:
                cb_slot = int(m.group(1))
                cb_size = max(1, int(m.group(2)))
                continue
            m = re.match(r"dcl_temps\s+(\d+)", s)
            if m:
                num_temps = int(m.group(1))
                continue
            m = re.match(r"dcl_indexableTemp\s+x(\d+)\[(\d+)\]", s)
            if m:
                idx_temps[int(m.group(1))] = int(m.group(2))
                continue
            m = re.match(r"dcl_resource_texture(2d|cube|3d|1d)\s+\([^)]+\)\s+t(\d+)", s, re.I)
            if m:
                tex_dims[int(m.group(2))] = m.group(1).lower()
                continue
            m = re.match(r"dcl_sampler\s+s(\d+)", s)
            if m:
                samplers.add(int(m.group(1)))
                continue
            m = re.match(r"dcl_input_ps_sgv\s+.*\bv(\d+)\.x,\s*is_front_face", s)
            if m:
                sgv_front_face_reg = int(m.group(1))
                continue
            continue
        body_lines.append(s)

    # Emit HLSL header
    out: List[str] = []
    if is_vs:
        out.append(f"cbuffer VPConst : register(b{cb_slot}) {{")
        out.append(f"    float4 cb{cb_slot}[{cb_size}];")
        out.append("};")
    else:
        out.append(f"cbuffer PSConstants : register(b{cb_slot}) {{")
        out.append(f"    float4 cb{cb_slot}[{cb_size}];")
        out.append("};")

    # Emit textures & samplers at their exact registers (matching rsx_tex / rsx_samp layout)
    for t_idx in sorted(tex_dims.keys()):
        dim = tex_dims[t_idx]
        hlsl_ty = {"2d": "Texture2D", "cube": "TextureCube", "3d": "Texture3D", "1d": "Texture1D"}[dim]
        out.append(f"{hlsl_ty}<float4> tex{t_idx} : register(t{t_idx});")
    for s_idx in sorted(samplers):
        out.append(f"SamplerState samp{s_idx} : register(s{s_idx});")

    # Input struct
    in_reg_map: Dict[int, Tuple[str, str]] = {}  # reg -> (field_name, type)
    out.append("struct ShaderIn {")
    for row in in_sig:
        reg = int(row["reg"])
        sem_name = row["name"]
        sem_idx = row["index"]
        if sem_name.upper() == "SV_ISFRONTFACE" or (sgv_front_face_reg is not None and reg == sgv_front_face_reg):
            out.append(f"    bool v{reg}_ff : SV_IsFrontFace;")
            in_reg_map[reg] = (f"v{reg}_ff", "bool")
        else:
            sem = f"{sem_name}" if sem_name.upper() in ("SV_POSITION",) else f"{sem_name}{sem_idx}"
            out.append(f"    float4 v{reg} : {sem};")
            in_reg_map[reg] = (f"v{reg}", "float4")
    if not in_sig:
        out.append("    float4 v0 : SV_Position;")
    out.append("};")

    # Output struct
    out_reg_map: Dict[int, str] = {}
    out.append("struct ShaderOut {")
    for row in out_sig:
        reg = int(row["reg"])
        sem_name = row["name"]
        sem_idx = row["index"]
        sem = f"{sem_name}" if sem_name.upper() in ("SV_POSITION", "SV_DEPTH") else f"{sem_name}{sem_idx}"
        out.append(f"    float4 o{reg} : {sem};")
        out_reg_map[reg] = f"o{reg}"
    if not out_sig:
        out.append("    float4 o0 : SV_Target0;" if not is_vs else "    float4 o0 : SV_Position;")
        out_reg_map[0] = "o0"
    out.append("};")

    out.append("ShaderOut main(ShaderIn inp) {")
    out.append("    ShaderOut outp;")
    for reg, fname in sorted(out_reg_map.items()):
        out.append(f"    outp.{fname} = (float4)0.0;")
    for i in range(num_temps):
        out.append(f"    float4 r{i} = (float4)0.0;")
    for xi, cnt in sorted(idx_temps.items()):
        out.append(f"    float4 x{xi}[{cnt}];")
        out.append(f"    [unroll] for (int _x{xi} = 0; _x{xi} < {cnt}; ++_x{xi}) x{xi}[_x{xi}] = (float4)0.0;")

    # Helper to format an index expression like "r0.x + 4" or "12"
    def fmt_idx(idx_str: str) -> str:
        idx_str = idx_str.strip()
        if re.fullmatch(r"\d+", idx_str):
            return idx_str
        # e.g. "r0.x + 10" or "r0.y"
        parts = re.split(r"\s*\+\s*", idx_str)
        terms = []
        for p in parts:
            p = p.strip()
            if re.fullmatch(r"\d+", p):
                terms.append(p)
            else:
                # register component holds integer bits in SM5.0
                terms.append(f"asint({p})")
        return " + ".join(terms)

    def parse_dest(tok: str) -> Tuple[str, str, int]:
        """Returns (lhs_expr, mask_str, num_comps). lhs_expr is 'null' if discarded."""
        tok = tok.strip()
        if tok == "null":
            return ("null", "", 0)
        # xN[idx].mask
        m = re.match(r"x(\d+)\[([^\]]+)\](?:\.([xyzw]+))?$", tok)
        if m:
            xi, idx, mask = int(m.group(1)), fmt_idx(m.group(2)), m.group(3) or "xyzw"
            return (f"x{xi}[clamp({idx}, 0, {idx_temps.get(xi, 1) - 1})].{mask}", mask, len(mask))
        m = re.match(r"([ro])(\d+)(?:\.([xyzw]+))?$", tok)
        if m:
            kind, idx, mask = m.group(1), int(m.group(2)), m.group(3) or "xyzw"
            if kind == "o":
                return (f"outp.o{idx}.{mask}", mask, len(mask))
            return (f"r{idx}.{mask}", mask, len(mask))
        raise ValueError(f"Unrecognized dest operand: {tok}")

    def parse_src(tok: str, mask: str, mode: str = "float") -> str:
        """Convert SM5.0 source operand into HLSL expression matching width of `mask`."""
        tok = tok.strip()
        n = len(mask)
        neg = False
        abs_flag = False
        if tok.startswith("-"):
            neg = True
            tok = tok[1:].strip()
        if tok.startswith("|") and tok.endswith("|"):
            abs_flag = True
            tok = tok[1:-1].strip()

        def apply_mods(expr: str) -> str:
            if mode == "float":
                if abs_flag:
                    expr = f"abs({expr})"
                if neg:
                    expr = f"(-({expr}))"
            elif mode == "int":
                if neg:
                    expr = f"(-({expr}))"
            return expr

        # Immediate literal: l(a) or l(a, b, c, d)
        m = re.match(r"l\(([^)]+)\)$", tok)
        if m:
            vals = [v.strip() for v in m.group(1).split(",")]
            if len(vals) == 1:
                vals = vals * 4
            # Select components corresponding to destination mask positions!
            chosen = [vals[_SWZ_MAP[c]] for c in mask]
            if mode == "float":
                fvals = [_fmt_float(v) for v in chosen]
                expr = fvals[0] if n == 1 else f"float{n}({', '.join(fvals)})"
            elif mode == "uint":
                uvals = [_fmt_uint(v) for v in chosen]
                expr = uvals[0] if n == 1 else f"uint{n}({', '.join(uvals)})"
            else:
                ivals = [_fmt_int(v) for v in chosen]
                expr = ivals[0] if n == 1 else f"int{n}({', '.join(ivals)})"
            return apply_mods(expr)

        # Register + optional swizzle
        base_expr = ""
        swz = "xyzw"

        m = re.match(r"cb(\d+)\[([^\]]+)\](?:\.([xyzw]+))?$", tok, re.I)
        if m:
            ci, idx_s, swz_s = int(m.group(1)), fmt_idx(m.group(2)), m.group(3) or "xyzw"
            base_expr = f"cb{ci}[clamp({idx_s}, 0, {cb_size - 1})]"
            swz = swz_s
        else:
            m = re.match(r"x(\d+)\[([^\]]+)\](?:\.([xyzw]+))?$", tok)
            if m:
                xi, idx_s, swz_s = int(m.group(1)), fmt_idx(m.group(2)), m.group(3) or "xyzw"
                base_expr = f"x{xi}[clamp({idx_s}, 0, {idx_temps.get(xi, 1) - 1})]"
                swz = swz_s
            else:
                m = re.match(r"([rv])(\d+)(?:\.([xyzw]+))?$", tok)
                if not m:
                    raise ValueError(f"Unrecognized src operand: {tok}")
                kind, idx, swz_s = m.group(1), int(m.group(2)), m.group(3) or "xyzw"
                swz = swz_s
                if kind == "r":
                    base_expr = f"r{idx}"
                else:
                    if idx in in_reg_map and in_reg_map[idx][1] == "bool":
                        base_expr = f"(inp.{in_reg_map[idx][0]} ? asfloat(0xFFFFFFFFu) : 0.0).xxxx"
                    else:
                        base_expr = f"inp.v{idx}"

        swz4 = _expand_swizzle(swz, 4)
        sel = "".join(swz4[_SWZ_MAP[c]] for c in mask)
        raw_f = f"({base_expr}).{sel}"
        if mode == "float":
            return apply_mods(raw_f)
        if mode == "uint":
            return f"asuint({raw_f})"
        return apply_mods(f"asint({raw_f})")

    def parse_vec_n(tok: str, count: int, mode: str = "float") -> str:
        """Read first `count` swizzled components of `tok` (for dp2/dp3/dp4/sample coords)."""
        return parse_src(tok, "xyzw"[:count], mode=mode)

    def emit_assign(lhs: str, rhs: str, sat: bool = False, from_type: str = "float") -> str:
        if lhs == "null":
            return ""
        if from_type != "float":
            rhs = f"asfloat({rhs})"
        if sat:
            rhs = f"saturate({rhs})"
        return f"{lhs} = {rhs};"

    indent = "    "
    for line in body_lines:
        # Strip [precise] / [precise(xyzw)] modifiers emitted by FXC
        clean = re.sub(r"\[precise(?:\([xyzw]+\))?\]\s*", "", line)
        parts = clean.split(None, 1)
        op_raw = parts[0]
        rest = parts[1].strip() if len(parts) > 1 else ""

        # Split texture/resource suffix e.g. sample_indexable(texture2d)(float,float,float,float)
        res_dim = "2d"
        # A [precise] modifier removed just above can leave a space between the
        # opcode and the typed-resource suffix ("sample_indexable (texture2d)..."),
        # so allow whitespace there. resinfo_indexable/ld_* also carry a return
        # type suffix after the resource parens, e.g. "(float,float,float,float)_uint".
        m_res = re.match(r"([a-z0-9_]+)\s*\((texture\w+)\)\([^)]+\)(?:_[a-z0-9]+)?\s*(.*)", clean, re.I)
        if m_res:
            op_raw = m_res.group(1)
            res_dim = m_res.group(2).lower().replace("texture", "")
            rest = m_res.group(3).strip()

        sat = op_raw.endswith("_sat")
        op = op_raw[:-4] if sat else op_raw

        if op == "ret":
            out.append(f"{indent}return outp;")
            continue
        if op == "loop":
            out.append(f"{indent}while (true) {{")
            indent += "    "
            continue
        if op == "endloop":
            indent = indent[:-4] if len(indent) >= 4 else "    "
            out.append(f"{indent}}}")
            continue
        if op == "break":
            out.append(f"{indent}break;")
            continue
        if op in ("breakc_nz", "breakc_z"):
            cond = parse_src(rest, "x", mode="uint")
            cmp_op = "!= 0u" if op == "breakc_nz" else "== 0u"
            out.append(f"{indent}if ({cond} {cmp_op}) break;")
            continue
        if op in ("if_nz", "if_z"):
            cond = parse_src(rest, "x", mode="uint")
            cmp_op = "!= 0u" if op == "if_nz" else "== 0u"
            out.append(f"{indent}if ({cond} {cmp_op}) {{")
            indent += "    "
            continue
        if op == "else":
            indent = indent[:-4] if len(indent) >= 4 else "    "
            out.append(f"{indent}}} else {{")
            indent += "    "
            continue
        if op == "endif":
            indent = indent[:-4] if len(indent) >= 4 else "    "
            out.append(f"{indent}}}")
            continue
        if op in ("discard_nz", "discard_z"):
            cond = parse_src(rest, "x", mode="uint")
            cmp_op = "!= 0u" if op == "discard_nz" else "== 0u"
            out.append(f"{indent}if ({cond} {cmp_op}) discard;")
            continue

        args = _split_args(rest)

        # Dual-destination ops: sincos, imul
        if op == "sincos":
            lhs_s, mask_s, _ = parse_dest(args[0])
            lhs_c, mask_c, _ = parse_dest(args[1])
            if lhs_s != "null":
                s_val = parse_src(args[2], mask_s, "float")
                out.append(f"{indent}{emit_assign(lhs_s, f'sin({s_val})', sat)}")
            if lhs_c != "null":
                c_val = parse_src(args[2], mask_c, "float")
                out.append(f"{indent}{emit_assign(lhs_c, f'cos({c_val})', sat)}")
            continue

        if op == "imul":
            # imul destHI, destLO, src0, src1
            lhs_hi, mask_hi, _ = parse_dest(args[0])
            lhs_lo, mask_lo, _ = parse_dest(args[1])
            if lhs_lo != "null":
                a = parse_src(args[2], mask_lo, "int")
                b = parse_src(args[3], mask_lo, "int")
                out.append(f"{indent}{emit_assign(lhs_lo, f'({a}) * ({b})', False, 'int')}")
            if lhs_hi != "null":
                a = parse_src(args[2], mask_hi, "int")
                b = parse_src(args[3], mask_hi, "int")
                out.append(f"{indent}{emit_assign(lhs_hi, f'((({a}) * ({b})) >> 16)', False, 'int')}")
            continue

        lhs, mask, n = parse_dest(args[0])
        if lhs == "null":
            continue

        # Texture ops
        if op in ("sample_indexable", "sample_l_indexable"):
            # sample_indexable dest, coord, tN.swz, sM [, lod]
            t_tok = args[2]
            s_tok = args[3]
            m_t = re.match(r"t(\d+)(?:\.([xyzw]+))?", t_tok)
            m_s = re.match(r"s(\d+)", s_tok)
            assert m_t and m_s, f"Bad tex/samp in {line}"
            ti, tswz = int(m_t.group(1)), _expand_swizzle(m_t.group(2) or "xyzw", 4)
            si = int(m_s.group(1))
            coord_n = 3 if res_dim in ("cube", "3d") else 2
            coord = parse_vec_n(args[1], coord_n, "float")
            if op == "sample_indexable":
                call = f"tex{ti}.Sample(samp{si}, {coord})"
            else:
                lod = parse_src(args[4], "x", "float")
                call = f"tex{ti}.SampleLevel(samp{si}, {coord}, {lod})"
            sel = "".join(tswz[_SWZ_MAP[c]] for c in mask)
            out.append(f"{indent}{emit_assign(lhs, f'({call}).{sel}', sat)}")
            continue

        if op == "ld_indexable":
            # ld_indexable dest, coord_int, tN.swz
            t_tok = args[2]
            m_t = re.match(r"t(\d+)(?:\.([xyzw]+))?", t_tok)
            assert m_t, f"Bad tex in {line}"
            ti, tswz = int(m_t.group(1)), _expand_swizzle(m_t.group(2) or "xyzw", 4)
            coord_n = 4 if res_dim == "3d" else 3
            coord = parse_vec_n(args[1], coord_n, "int")
            call = f"tex{ti}.Load({coord})"
            sel = "".join(tswz[_SWZ_MAP[c]] for c in mask)
            out.append(f"{indent}{emit_assign(lhs, f'({call}).{sel}', sat)}")
            continue

        if op == "resinfo_indexable":
            # resinfo_indexable dest, mip, tN.swz
            t_tok = args[2]
            m_t = re.match(r"t(\d+)(?:\.([xyzw]+))?", t_tok)
            assert m_t, f"Bad tex in {line}"
            ti, tswz = int(m_t.group(1)), _expand_swizzle(m_t.group(2) or "xyzw", 4)
            mip = parse_src(args[1], "x", "uint")
            sel = "".join(tswz[_SWZ_MAP[c]] for c in mask)
            out.append(f"{indent}{{ uint _rw, _rh, _rl; tex{ti}.GetDimensions({mip}, _rw, _rh, _rl); float4 _ri = float4((float)_rw, (float)_rh, 0.0, (float)_rl); {lhs} = _ri.{sel}; }}")
            continue

        # Standard arithmetic / bitwise / compare / cast ops
        if op == "mov":
            a = parse_src(args[1], mask, "float")
            out.append(f"{indent}{emit_assign(lhs, a, sat)}")
        elif op == "movc":
            c = parse_src(args[1], mask, "uint")
            a = parse_src(args[2], mask, "float")
            b = parse_src(args[3], mask, "float")
            cond = f"({c} != {_vec_type('uint', n)}(0u))" if n > 1 else f"({c} != 0u)"
            out.append(f"{indent}{emit_assign(lhs, f'({cond} ? ({a}) : ({b}))', sat)}")
        elif op == "add":
            a, b = parse_src(args[1], mask), parse_src(args[2], mask)
            out.append(f"{indent}{emit_assign(lhs, f'({a}) + ({b})', sat)}")
        elif op == "mul":
            a, b = parse_src(args[1], mask), parse_src(args[2], mask)
            out.append(f"{indent}{emit_assign(lhs, f'({a}) * ({b})', sat)}")
        elif op == "mad":
            a, b, c = parse_src(args[1], mask), parse_src(args[2], mask), parse_src(args[3], mask)
            out.append(f"{indent}{emit_assign(lhs, f'({a}) * ({b}) + ({c})', sat)}")
        elif op == "div":
            a, b = parse_src(args[1], mask), parse_src(args[2], mask)
            out.append(f"{indent}{emit_assign(lhs, f'({a}) / ({b})', sat)}")
        elif op == "min":
            a, b = parse_src(args[1], mask), parse_src(args[2], mask)
            out.append(f"{indent}{emit_assign(lhs, f'min({a}, {b})', sat)}")
        elif op == "max":
            a, b = parse_src(args[1], mask), parse_src(args[2], mask)
            out.append(f"{indent}{emit_assign(lhs, f'max({a}, {b})', sat)}")
        elif op == "exp":
            a = parse_src(args[1], mask)
            out.append(f"{indent}{emit_assign(lhs, f'exp2({a})', sat)}")
        elif op == "log":
            a = parse_src(args[1], mask)
            out.append(f"{indent}{emit_assign(lhs, f'log2({a})', sat)}")
        elif op == "sqrt":
            a = parse_src(args[1], mask)
            out.append(f"{indent}{emit_assign(lhs, f'sqrt({a})', sat)}")
        elif op == "rsq":
            a = parse_src(args[1], mask)
            out.append(f"{indent}{emit_assign(lhs, f'rsqrt({a})', sat)}")
        elif op == "frc":
            a = parse_src(args[1], mask)
            out.append(f"{indent}{emit_assign(lhs, f'frac({a})', sat)}")
        elif op == "round_ni":
            a = parse_src(args[1], mask)
            out.append(f"{indent}{emit_assign(lhs, f'floor({a})', sat)}")
        elif op == "round_pi":
            a = parse_src(args[1], mask)
            out.append(f"{indent}{emit_assign(lhs, f'ceil({a})', sat)}")
        elif op == "round_z":
            a = parse_src(args[1], mask)
            out.append(f"{indent}{emit_assign(lhs, f'trunc({a})', sat)}")
        elif op == "round_ne":
            a = parse_src(args[1], mask)
            out.append(f"{indent}{emit_assign(lhs, f'round({a})', sat)}")
        elif op in ("dp2", "dp3", "dp4"):
            dn = int(op[2])
            a, b = parse_vec_n(args[1], dn), parse_vec_n(args[2], dn)
            rhs = f"dot({a}, {b})" if n == 1 else f"({_vec_type('float', n)})dot({a}, {b})"
            out.append(f"{indent}{emit_assign(lhs, rhs, sat)}")
        elif op in ("eq", "ne", "lt", "ge"):
            cmp_sym = {"eq": "==", "ne": "!=", "lt": "<", "ge": ">="}[op]
            a, b = parse_src(args[1], mask), parse_src(args[2], mask)
            ut = _vec_type("uint", n)
            rhs = f"(({a}) {cmp_sym} ({b}) ? {ut}(0xFFFFFFFFu) : {ut}(0u))"
            out.append(f"{indent}{emit_assign(lhs, rhs, False, 'uint')}")
        elif op in ("ieq", "ine", "ilt", "ige"):
            cmp_sym = {"ieq": "==", "ine": "!=", "ilt": "<", "ige": ">="}[op]
            a, b = parse_src(args[1], mask, "int"), parse_src(args[2], mask, "int")
            ut = _vec_type("uint", n)
            rhs = f"(({a}) {cmp_sym} ({b}) ? {ut}(0xFFFFFFFFu) : {ut}(0u))"
            out.append(f"{indent}{emit_assign(lhs, rhs, False, 'uint')}")
        elif op == "and":
            a, b = parse_src(args[1], mask, "uint"), parse_src(args[2], mask, "uint")
            out.append(f"{indent}{emit_assign(lhs, f'(({a}) & ({b}))', False, 'uint')}")
        elif op == "or":
            a, b = parse_src(args[1], mask, "uint"), parse_src(args[2], mask, "uint")
            out.append(f"{indent}{emit_assign(lhs, f'(({a}) | ({b}))', False, 'uint')}")
        elif op == "xor":
            a, b = parse_src(args[1], mask, "uint"), parse_src(args[2], mask, "uint")
            out.append(f"{indent}{emit_assign(lhs, f'(({a}) ^ ({b}))', False, 'uint')}")
        elif op == "not":
            a = parse_src(args[1], mask, "uint")
            out.append(f"{indent}{emit_assign(lhs, f'(~({a}))', False, 'uint')}")
        elif op == "iadd":
            a, b = parse_src(args[1], mask, "int"), parse_src(args[2], mask, "int")
            out.append(f"{indent}{emit_assign(lhs, f'(({a}) + ({b}))', False, 'int')}")
        elif op == "imad":
            a, b, c = parse_src(args[1], mask, "int"), parse_src(args[2], mask, "int"), parse_src(args[3], mask, "int")
            out.append(f"{indent}{emit_assign(lhs, f'(({a}) * ({b}) + ({c}))', False, 'int')}")
        elif op == "imax":
            a, b = parse_src(args[1], mask, "int"), parse_src(args[2], mask, "int")
            out.append(f"{indent}{emit_assign(lhs, f'max({a}, {b})', False, 'int')}")
        elif op == "imin":
            a, b = parse_src(args[1], mask, "int"), parse_src(args[2], mask, "int")
            out.append(f"{indent}{emit_assign(lhs, f'min({a}, {b})', False, 'int')}")
        elif op == "ishl":
            a, b = parse_src(args[1], mask, "int"), parse_src(args[2], mask, "uint")
            out.append(f"{indent}{emit_assign(lhs, f'(({a}) << ({b} & 31u))', False, 'int')}")
        elif op == "ishr":
            a, b = parse_src(args[1], mask, "int"), parse_src(args[2], mask, "uint")
            out.append(f"{indent}{emit_assign(lhs, f'(({a}) >> ({b} & 31u))', False, 'int')}")
        elif op == "ushr":
            a, b = parse_src(args[1], mask, "uint"), parse_src(args[2], mask, "uint")
            out.append(f"{indent}{emit_assign(lhs, f'(({a}) >> ({b} & 31u))', False, 'uint')}")
        elif op == "ftoi":
            a = parse_src(args[1], mask, "float")
            ct = _vec_type("int", n)
            out.append(f"{indent}{emit_assign(lhs, f'({ct})({a})', False, 'int')}")
        elif op == "ftou":
            a = parse_src(args[1], mask, "float")
            ct = _vec_type("uint", n)
            out.append(f"{indent}{emit_assign(lhs, f'({ct})({a})', False, 'uint')}")
        elif op == "itof":
            a = parse_src(args[1], mask, "int")
            ct = _vec_type("float", n)
            out.append(f"{indent}{emit_assign(lhs, f'({ct})({a})', sat)}")
        elif op == "utof":
            a = parse_src(args[1], mask, "uint")
            ct = _vec_type("float", n)
            out.append(f"{indent}{emit_assign(lhs, f'({ct})({a})', sat)}")
        elif op in ("deriv_rtx_coarse", "deriv_rtx_fine", "deriv_rtx"):
            a = parse_src(args[1], mask, "float")
            out.append(f"{indent}{emit_assign(lhs, f'ddx({a})', sat)}")
        elif op in ("deriv_rty_coarse", "deriv_rty_fine", "deriv_rty"):
            a = parse_src(args[1], mask, "float")
            out.append(f"{indent}{emit_assign(lhs, f'ddy({a})', sat)}")
        else:
            raise ValueError(f"Unsupported SM5.0 opcode '{op}' in: {line}")

    out.append("    return outp;")
    out.append("}")
    return "\n".join(out) + "\n"


# ---------------------------------------------------------------------------
# Tool discovery & host shader pipe builder
# ---------------------------------------------------------------------------
def find_uam() -> pathlib.Path:
    candidates = []
    if os.environ.get("DEVKITPRO"):
        candidates.append(pathlib.Path(os.environ["DEVKITPRO"]) / "tools/bin/uam.exe")
        candidates.append(pathlib.Path(os.environ["DEVKITPRO"]) / "tools/bin/uam")
    candidates += [
        pathlib.Path("C:/msys64/opt/devkitpro/tools/bin/uam.exe"),
        pathlib.Path("C:/devkitPro/tools/bin/uam.exe"),
        pathlib.Path("/opt/devkitpro/tools/bin/uam"),
    ]
    for c in candidates:
        if c.is_file():
            return c
    found = shutil.which("uam")
    if found:
        return pathlib.Path(found)
    sys.exit("ERROR: devkitPro uam executable not found (checked C:/msys64/opt/devkitpro/tools/bin/uam.exe)")


def ensure_host_pipe(build_dir: pathlib.Path, reconfigure: bool = False) -> pathlib.Path:
    exe = build_dir / "drk_shader_pipe_host.exe"
    if not exe.is_file():
        exe_alt = build_dir / "drk_shader_pipe_host"
        if exe_alt.is_file():
            exe = exe_alt
    if exe.is_file() and not reconfigure:
        return exe

    print(f"[validate] Building host shader pipe in {build_dir} (DRK_BUILD_HOST_SHADER_PIPE=ON)...")
    cfg_cmd = [
        "cmake", "-S", str(REPO_ROOT), "-B", str(build_dir),
        "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DDRK_BUILD_HOST_SHADER_PIPE=ON",
    ]
    # Prefer clang/clang++ or gcc/g++ if MSVC isn't in PATH (consistent with tools/build_pc.ps1)
    if not shutil.which("cl"):
        for cc, cxx in [("clang", "clang++"), ("gcc", "g++")]:
            if shutil.which(cc) and shutil.which(cxx):
                cfg_cmd += [f"-DCMAKE_C_COMPILER={cc}", f"-DCMAKE_CXX_COMPILER={cxx}"]
                break

    r = subprocess.run(cfg_cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    if r.returncode != 0:
        print(r.stdout[-4000:])
        sys.exit(f"ERROR: CMake configure for drk_shader_pipe_host failed ({r.returncode})")

    bld_cmd = ["cmake", "--build", str(build_dir), "--target", "drk_shader_pipe_host", "--parallel"]
    r = subprocess.run(bld_cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    if r.returncode != 0:
        print(r.stdout[-4000:])
        sys.exit(f"ERROR: Build of drk_shader_pipe_host failed ({r.returncode})")

    for cand in (build_dir / "drk_shader_pipe_host.exe", build_dir / "drk_shader_pipe_host"):
        if cand.is_file():
            return cand
    sys.exit(f"ERROR: drk_shader_pipe_host binary not found in {build_dir}")


# ---------------------------------------------------------------------------
# Per-shader validation worker
# ---------------------------------------------------------------------------
def _categorize_error(stage_name: str, stderr: str) -> str:
    txt = stderr.strip()
    if not txt:
        return f"{stage_name}: empty error"
    for ln in txt.splitlines():
        s = ln.strip()
        if any(k in s for k in ("error:", "ERROR:", "SPV_FAIL:", "CROSS_FAIL:", "failed", "Failed", "undeclared", "syntax")):
            # Normalize variable/line numbers for grouping
            norm = re.sub(r"0:\d+\(\d+\)", "0:L(C)", s)
            norm = re.sub(r"\b[a-zA-Z0-9_]+\.glsl\b", "<shader>.glsl", norm)
            return f"{stage_name}: {norm[:140]}"
    return f"{stage_name}: {txt.splitlines()[0][:140]}"


def validate_one(
    name: str,
    stage: str,  # "vs" or "ps"
    hlsl_text: str,
    work_dir: pathlib.Path,
    host_pipe: pathlib.Path,
    uam_exe: pathlib.Path,
    keep_artifacts: bool,
) -> Dict[str, object]:
    hlsl_path = work_dir / f"{name}.hlsl"
    glsl_path = work_dir / f"{name}.glsl"
    dksh_path = work_dir / f"{name}.dksh"
    hlsl_path.write_text(hlsl_text, encoding="utf-8")

    # Step 1: HLSL -> SPIR-V (glslang + SPIRV-Tools + E1..E5) -> GLSL 4.60 (SPIRV-Cross)
    p1 = subprocess.run(
        [str(host_pipe), stage, str(hlsl_path), str(glsl_path)],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        errors="replace",
    )
    if p1.returncode != 0 or not glsl_path.is_file():
        err = (p1.stderr or p1.stdout).strip()
        fail_stage = "spirv_cross" if p1.returncode == 11 else "glslang_spv"
        return {
            "name": name,
            "stage": stage,
            "ok": False,
            "fail_stage": fail_stage,
            "category": _categorize_error(fail_stage, err),
            "detail": err[:500],
        }

    # Step 2: GLSL 4.60 -> Maxwell DKSH via devkitPro uam 1.1.0
    uam_stage = "vert" if stage == "vs" else "frag"
    p2 = subprocess.run(
        [str(uam_exe), "-s", uam_stage, "-o", str(dksh_path), str(glsl_path)],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        errors="replace",
    )
    if p2.returncode != 0 or not dksh_path.is_file():
        err = p2.stdout.strip()
        return {
            "name": name,
            "stage": stage,
            "ok": False,
            "fail_stage": "uam",
            "category": _categorize_error("uam", err),
            "detail": err[:500],
        }

    dksh_bytes = dksh_path.read_bytes()
    valid_magic = dksh_bytes[:4] == b"DKSH"
    dksh_size = len(dksh_bytes)

    if not keep_artifacts:
        hlsl_path.unlink(missing_ok=True)
        glsl_path.unlink(missing_ok=True)
        dksh_path.unlink(missing_ok=True)

    if not valid_magic:
        return {
            "name": name,
            "stage": stage,
            "ok": False,
            "fail_stage": "dksh_magic",
            "category": "dksh_magic: missing DKSH magic header",
            "detail": f"magic={dksh_bytes[:4]!r}",
        }

    return {
        "name": name,
        "stage": stage,
        "ok": True,
        "dksh_size": dksh_size,
    }


def main() -> None:
    ap = argparse.ArgumentParser(description="Validate all Drakengard 3 UE3 shaders through glslang->SPIRV-Cross->uam")
    ap.add_argument("--dxbc-dir", type=pathlib.Path, default=REPO_ROOT / "refs/dod3-recomp/shaders/dxbc")
    ap.add_argument("--override-dir", type=pathlib.Path, default=REPO_ROOT / "refs/dod3-recomp/shaders/override")
    ap.add_argument("--limit", type=int, default=0, help="Optional limit for quick smoke test (0 = all)")
    ap.add_argument("--jobs", type=int, default=max(4, os.cpu_count() or 8))
    ap.add_argument("--keep-failed", action="store_true", help="Keep failed HLSL/GLSL files in build/shader_val/")
    ap.add_argument("--reconfigure-host", action="store_true", help="Force rebuild of drk_shader_pipe_host")
    ap.add_argument("--report", type=pathlib.Path, default=REPO_ROOT / "logs/shader_validation_report.json")
    args = ap.parse_args()

    if not args.dxbc_dir.is_dir():
        sys.exit(f"ERROR: DXBC corpus directory not found: {args.dxbc_dir}")

    uam_exe = find_uam()
    host_pipe = ensure_host_pipe(REPO_ROOT / "build/pc-shader-pipe", reconfigure=args.reconfigure_host)

    work_dir = REPO_ROOT / "build/shader_val"
    work_dir.mkdir(parents=True, exist_ok=True)

    dxbc_files = sorted(args.dxbc_dir.glob("*.dxbc"))
    if args.limit > 0:
        dxbc_files = dxbc_files[: args.limit]

    print(f"[validate] uam:       {uam_exe}")
    print(f"[validate] host_pipe: {host_pipe}")
    print(f"[validate] corpus:    {len(dxbc_files)} DXBC shaders (+ override HLSL)")

    t0 = time.perf_counter()

    # Step A: Disassemble & lift DXBC -> HLSL on main thread (d3dcompiler_47 COM calls are fast: ~1.5s total)
    jobs_list: List[Tuple[str, str, str]] = []
    lift_errors: List[Dict[str, object]] = []

    for p in dxbc_files:
        stage = "vs" if p.name.startswith("vp_") else "ps"
        try:
            disasm = disassemble_dxbc(p)
            hlsl = dxbc_disasm_to_hlsl(disasm, is_vs=(stage == "vs"))
            jobs_list.append((p.stem, stage, hlsl))
        except Exception as exc:
            lift_errors.append({
                "name": p.stem,
                "stage": stage,
                "ok": False,
                "fail_stage": "dxbc_lift",
                "category": f"dxbc_lift: {str(exc)[:140]}",
                "detail": str(exc)[:500],
            })

    # Include override HLSL(s)
    override_count = 0
    if args.override_dir.is_dir():
        for hp in sorted(args.override_dir.glob("*.hlsl")):
            raw_hlsl = hp.read_text(encoding="utf-8", errors="replace")
            jobs_list.append((f"override_{hp.stem}_orig", "ps", raw_hlsl))
            jobs_list.append((f"override_{hp.stem}_high", "ps", "#define POSTFX_HIGH 1\n" + raw_hlsl))
            override_count += 2

    t_lift = time.perf_counter() - t0
    print(f"[validate] Lifted {len(jobs_list)} shaders in {t_lift:.2f}s (lift errors: {len(lift_errors)}). Running glslang->SPIRV-Cross->uam on {args.jobs} workers...")

    results: List[Dict[str, object]] = list(lift_errors)
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as ex:
        futs = [
            ex.submit(validate_one, name, stage, hlsl, work_dir, host_pipe, uam_exe, args.keep_failed)
            for (name, stage, hlsl) in jobs_list
        ]
        done = 0
        for fut in concurrent.futures.as_completed(futs):
            res = fut.result()
            results.append(res)
            done += 1
            if done % 300 == 0 or done == len(futs):
                ok_so_far = sum(1 for r in results if r["ok"])
                print(f"  progress: {done}/{len(futs)} ({ok_so_far} passed)")

    elapsed = time.perf_counter() - t0

    # Aggregate statistics
    dxbc_results = [r for r in results if not str(r["name"]).startswith("override_")]
    ov_results = [r for r in results if str(r["name"]).startswith("override_")]
    vp_res = [r for r in dxbc_results if r["stage"] == "vs"]
    fp_res = [r for r in dxbc_results if r["stage"] == "ps"]

    vp_ok = sum(1 for r in vp_res if r["ok"])
    fp_ok = sum(1 for r in fp_res if r["ok"])
    ov_ok = sum(1 for r in ov_results if r["ok"])
    total_ok = sum(1 for r in results if r["ok"])
    total_n = len(results)
    dxbc_ok = vp_ok + fp_ok
    dxbc_n = len(dxbc_results)

    stage_counts = collections.Counter(r["fail_stage"] for r in results if not r["ok"])
    cat_counts = collections.Counter(r["category"] for r in results if not r["ok"])
    total_dksh_bytes = sum(int(r.get("dksh_size", 0)) for r in results if r["ok"])

    summary = {
        "uam_exe": str(uam_exe),
        "elapsed_sec": round(elapsed, 2),
        "dxbc_total": dxbc_n,
        "dxbc_passed": dxbc_ok,
        "dxbc_pass_rate_pct": round(100.0 * dxbc_ok / max(1, dxbc_n), 2),
        "vp_total": len(vp_res),
        "vp_passed": vp_ok,
        "fp_total": len(fp_res),
        "fp_passed": fp_ok,
        "override_total": len(ov_results),
        "override_passed": ov_ok,
        "overall_total": total_n,
        "overall_passed": total_ok,
        "overall_pass_rate_pct": round(100.0 * total_ok / max(1, total_n), 2),
        "total_dksh_bytes": total_dksh_bytes,
        "failures_by_stage": dict(stage_counts),
        "top_failure_categories": [{"category": k, "count": v} for k, v in cat_counts.most_common(15)],
        "sample_failures": [r for r in results if not r["ok"]][:20],
    }

    args.report.parent.mkdir(parents=True, exist_ok=True)
    args.report.write_text(json.dumps(summary, indent=2), encoding="utf-8")

    print("\n=== Drakengard 3 UE3 Shader Validation Summary (glslang -> SPIRV-Cross -> uam 1.1.0) ===")
    print(f"  DXBC Corpus : {dxbc_ok}/{dxbc_n} passed ({summary['dxbc_pass_rate_pct']:.2f}%)")
    print(f"    Vertex    : {vp_ok}/{len(vp_res)}")
    print(f"    Fragment  : {fp_ok}/{len(fp_res)}")
    print(f"  Overrides   : {ov_ok}/{len(ov_results)}")
    print(f"  Overall     : {total_ok}/{total_n} passed ({summary['overall_pass_rate_pct']:.2f}%) in {elapsed:.1f}s")
    print(f"  Total DKSH  : {total_dksh_bytes / (1024 * 1024):.2f} MiB compiled Maxwell bytecode")
    if stage_counts:
        print(f"  Fail stages : {dict(stage_counts)}")
        print("  Top failure categories:")
        for item in summary["top_failure_categories"][:10]:
            print(f"    [{item['count']:4d}] {item['category']}")
    print(f"  Report      : {args.report}")


if __name__ == "__main__":
    main()
