#!/usr/bin/env python3
"""Parse Nintendo Switch runtime logs (SD_LOG/*.txt, crash dumps) into
a structured Markdown or JSON triage summary for agentic debugging.

Usage:
    python tools/parse_switch_log.py [path/to/log_or_SD_LOG_dir] [--json]
"""

from __future__ import annotations

import argparse
import collections
import json
import pathlib
import re
import sys
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent.parent

RE_UNRESOLVED_NID = re.compile(r"(?:\[hle\]\s*UNRESOLVED NID|unresolved\s+nid)[:\s]+(.+)", re.IGNORECASE)
RE_STUB_SYSCALL   = re.compile(r"(?:syscall|sys_\w+|cell\w+).*\(stub\)|\[stub\]\s*(.+)", re.IGNORECASE)
RE_INDIRECT_CALL  = re.compile(r"unresolved indirect call[:\s]+(.+)", re.IGNORECASE)
RE_SHADER_ISSUE   = re.compile(r"(?:shader|uam|dksh|rsx_shader|spirv|glsl).*(?:fail|error|miss|unknown|unsupported|hash\s*[0-9a-f]+)", re.IGNORECASE)
RE_FS_FAIL        = re.compile(r"\[fs\]\s*open\s+FAIL[:\s]+(.+)", re.IGNORECASE)
RE_BLOCKED_WAIT   = re.compile(r"(?:BLOCKED|deadlock|timeout).*", re.IGNORECASE)
RE_CRASH_LINE     = re.compile(r"(?:CRASH|FATAL|EXCEPTION|Data Abort|Instruction Abort|PC\s*=|LR\s*=|X\d+\s*=|backtrace|#[0-9]+\s+0x[0-9a-f]+)", re.IGNORECASE)
RE_PERIODIC       = re.compile(r"^(?:frames:|sound:|threads:|memory:|gpu:|system:|guest memory)", re.IGNORECASE)


def parse_single_log(log_path: pathlib.Path) -> dict[str, Any]:
    raw = log_path.read_bytes()
    stray_bytes = sum(1 for b in raw if not (b in (9, 10, 13) or 32 <= b < 127))
    lines = raw.decode("latin-1", errors="replace").splitlines()

    unresolved_nids: collections.Counter[str] = collections.Counter()
    stub_syscalls: collections.Counter[str] = collections.Counter()
    unresolved_indirect: collections.Counter[str] = collections.Counter()
    shader_issues: collections.Counter[str] = collections.Counter()
    fs_fails: collections.Counter[str] = collections.Counter()
    blocked_waits: list[str] = []
    crash_lines: list[str] = []
    telemetry: dict[str, list[str]] = collections.defaultdict(list)
    errors: list[str] = []

    for line in lines:
        s = line.strip()
        if not s:
            continue

        if RE_PERIODIC.match(s):
            key = s.split(":", 1)[0].lower()
            telemetry[key].append(s[:220])

        m = RE_UNRESOLVED_NID.search(s)
        if m:
            unresolved_nids[m.group(1).strip()[:160]] += 1
        elif RE_STUB_SYSCALL.search(s):
            stub_syscalls[s[:160]] += 1

        m = RE_INDIRECT_CALL.search(s)
        if m:
            unresolved_indirect[m.group(1).strip()[:160]] += 1

        if RE_SHADER_ISSUE.search(s):
            shader_issues[s[:180]] += 1

        m = RE_FS_FAIL.search(s)
        if m:
            fs_fails[m.group(1).strip()[:160]] += 1

        if RE_BLOCKED_WAIT.search(s) and len(blocked_waits) < 25:
            blocked_waits.append(s[:200])

        if RE_CRASH_LINE.search(s) and len(crash_lines) < 60:
            crash_lines.append(s[:200])

        if any(tok in s.lower() for tok in ("error:", "fatal:", "assert", "abort", "oom", "out of memory")):
            if len(errors) < 40:
                errors.append(s[:200])

    # Keep first + last 3 of each periodic telemetry bucket
    telemetry_summary = {}
    for k, vals in telemetry.items():
        if len(vals) <= 4:
            telemetry_summary[k] = {"count": len(vals), "samples": vals}
        else:
            telemetry_summary[k] = {"count": len(vals), "samples": [vals[0], "...", *vals[-3:]]}

    return {
        "file": str(log_path),
        "line_count": len(lines),
        "size_bytes": len(raw),
        "stray_bytes": stray_bytes,
        "header": lines[0].strip()[:200] if lines else "",
        "telemetry": telemetry_summary,
        "unresolved_nids": unresolved_nids.most_common(25),
        "stub_syscalls": stub_syscalls.most_common(25),
        "unresolved_indirect_calls": unresolved_indirect.most_common(25),
        "shader_issues": shader_issues.most_common(25),
        "fs_open_failures": fs_fails.most_common(20),
        "blocked_waits": blocked_waits,
        "crash_excerpt": crash_lines,
        "errors": errors,
        "tail": [l.strip()[:200] for l in lines[-10:] if l.strip()],
    }


def render_markdown(reports: list[dict[str, Any]]) -> str:
    out: list[str] = ["# Switch Runtime Log Triage Summary\n"]
    for r in reports:
        out.append(f"## `{pathlib.Path(r['file']).name}`")
        out.append(f"- **Lines**: {r['line_count']} ({r['size_bytes']} bytes)")
        out.append(f"- **Header**: `{r['header']}`")
        stray_note = " (OK)" if r["stray_bytes"] == 0 else " (**WARNING**: concurrent write corruption)"
        out.append(f"- **Stray non-ASCII bytes**: {r['stray_bytes']}{stray_note}")

        if r["telemetry"]:
            out.append("\n### System & Runtime Telemetry")
            for k, v in r["telemetry"].items():
                out.append(f"- **{k}** ({v['count']} entries):")
                for s in v["samples"]:
                    out.append(f"  - `{s}`")

        def emit_counter(title: str, items: list[tuple[str, int]]) -> None:
            if not items:
                return
            out.append(f"\n### {title} ({sum(c for _, c in items)} total, {len(items)} unique)")
            for text, cnt in items:
                out.append(f"- `{cnt}x` {text}")

        emit_counter("Unresolved HLE NIDs", r["unresolved_nids"])
        emit_counter("Stub Syscalls", r["stub_syscalls"])
        emit_counter("Unresolved Indirect Calls", r["unresolved_indirect_calls"])
        emit_counter("Shader / UAM Issues", r["shader_issues"])
        emit_counter("Filesystem Open Failures", r["fs_open_failures"])

        if r["blocked_waits"]:
            out.append("\n### Blocked Waits / Timeouts")
            for b in r["blocked_waits"][:10]:
                out.append(f"- `{b}`")

        if r["crash_excerpt"]:
            out.append("\n### Crash Dump / Exception Excerpt")
            out.append("```text")
            out.extend(r["crash_excerpt"][:30])
            out.append("```")

        if r["errors"]:
            out.append("\n### Errors / Fatal Lines")
            for e in r["errors"][:15]:
                out.append(f"- `{e}`")

        if r["tail"]:
            out.append("\n### Log Tail")
            out.append("```text")
            out.extend(r["tail"])
            out.append("```")
        out.append("")
    return "\n".join(out)


def main() -> int:
    parser = argparse.ArgumentParser(description="Parse Switch SD_LOG runtime and crash logs")
    parser.add_argument(
        "target",
        type=pathlib.Path,
        nargs="?",
        default=ROOT / "logs" / "SD_LOG",
        help="Log file or directory containing Switch SD_LOG/*.txt files",
    )
    parser.add_argument("--json", action="store_true", help="Output structured JSON")
    args = parser.parse_args()

    target: pathlib.Path = args.target
    files: list[pathlib.Path] = []
    if target.is_file():
        files = [target]
    elif target.is_dir():
        files = sorted(target.glob("*.txt")) + sorted(target.glob("*.log"))
    else:
        print(f"No Switch log found at: {target}", file=sys.stderr)
        return 1

    if not files:
        print(f"No .txt/.log files found in: {target}", file=sys.stderr)
        return 1

    reports = [parse_single_log(f) for f in files]
    if args.json:
        print(json.dumps(reports, indent=2))
    else:
        print(render_markdown(reports))
    return 0


if __name__ == "__main__":
    sys.exit(main())
