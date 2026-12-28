#!/usr/bin/env python3
"""Read-only validator for Drakengard 3 PS3 game files in game_files/.

Inspects D:\\drakengard-nx\\game_files\\ without copying, modifying, or staging
any files. Verifies:
  1. US release presence (BLUS31197 disc or NPUB31251 PSN) via PARAM.SFO.
  2. 1.01 update presence (update .pkg or extracted 01.01 PARAM.SFO/EBOOT).
  3. Decrypted EBOOT.elf presence & ELF64 PPC64 big-endian header validation.
  4. Asset footprint & FAT32 4 GiB per-file compliance check.
  5. Stray PS3 dump detection at workspace root (advisory only).
"""

from __future__ import annotations

import argparse
import json
import pathlib
import struct
import sys
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent.parent
GAME_FILES_DIR = ROOT / "game_files"

EXPECTED_TITLE_IDS = {"BLUS31197", "NPUB31251"}
FAT32_MAX_BYTES = (4 * 1024 * 1024 * 1024) - 1  # 4 GiB - 1


def parse_param_sfo(path: pathlib.Path) -> dict[str, Any] | None:
    """Parse a PS3 PARAM.SFO file (read-only)."""
    try:
        data = path.read_bytes()
    except OSError:
        return None
    if len(data) < 20 or data[:4] != b"\x00PSF":
        return None
    _, _, key_off, data_off, count = struct.unpack_from("<4sIIII", data, 0)
    entries: dict[str, Any] = {}
    for i in range(count):
        off = 20 + i * 16
        if off + 16 > len(data):
            break
        koff, dfmt, dlen, _dmax, doff = struct.unpack_from("<HHIII", data, off)
        kstart = key_off + koff
        kend = data.find(b"\x00", kstart)
        if kend < 0:
            continue
        key = data[kstart:kend].decode("utf-8", errors="replace")
        raw = data[data_off + doff : data_off + doff + dlen]
        if dfmt in (0x0204, 0x0004):
            entries[key] = raw.rstrip(b"\x00").decode("utf-8", errors="replace")
        elif dfmt == 0x0404 and len(raw) == 4:
            entries[key] = struct.unpack("<I", raw)[0]
    return entries


def inspect_eboot(path: pathlib.Path) -> dict[str, Any]:
    """Classify an EBOOT file (encrypted SCE SELF vs decrypted PPC64 ELF)."""
    info: dict[str, Any] = {
        "path": str(path),
        "size_bytes": path.stat().st_size,
        "format": "unknown",
        "ready_for_lifting": False,
    }
    try:
        with path.open("rb") as f:
            hdr = f.read(64)
    except OSError as exc:
        info["error"] = str(exc)
        return info

    if hdr[:4] == b"SCE\x00":
        info["format"] = "encrypted_self"
        info["note"] = "Encrypted PS3 SELF; must be decrypted to EBOOT.elf before lifting"
    elif hdr[:4] == b"\x7fELF" and len(hdr) >= 20:
        ei_class = hdr[4]  # 2 = ELF64
        ei_data = hdr[5]   # 2 = Big Endian
        e_machine = struct.unpack_from(">H" if ei_data == 2 else "<H", hdr, 18)[0]
        if ei_class == 2 and ei_data == 2 and e_machine == 21:  # EM_PPC64
            info["format"] = "decrypted_ppc64_elf"
            info["ready_for_lifting"] = True
        else:
            info["format"] = f"elf_other(class={ei_class},data={ei_data},machine={e_machine})"
    return info


def scan_directory(base: pathlib.Path) -> dict[str, Any]:
    """Scan a directory tree for PS3 SFOs, PKGs, EBOOTs, and asset stats."""
    result: dict[str, Any] = {
        "exists": base.is_dir(),
        "path": str(base),
        "sfo_files": [],
        "eboots": [],
        "pkg_files": [],
        "us_release_found": False,
        "patch_101_found": False,
        "decrypted_eboot_elf_found": False,
        "total_files": 0,
        "total_bytes": 0,
        "largest_file": None,
        "fat32_violations": [],
    }
    if not base.is_dir():
        return result

    largest_size = -1
    for p in base.rglob("*"):
        if not p.is_file():
            continue
        try:
            sz = p.stat().st_size
        except OSError:
            continue
        result["total_files"] += 1
        result["total_bytes"] += sz
        if sz > largest_size:
            largest_size = sz
            result["largest_file"] = {"path": str(p.relative_to(base)), "size_bytes": sz}
        if sz > FAT32_MAX_BYTES:
            result["fat32_violations"].append({"path": str(p.relative_to(base)), "size_bytes": sz})

        name_lower = p.name.lower()
        if name_lower == "param.sfo":
            parsed = parse_param_sfo(p)
            if parsed:
                tid = str(parsed.get("TITLE_ID", ""))
                app_ver = str(parsed.get("APP_VER", ""))
                entry = {
                    "path": str(p.relative_to(base)),
                    "title_id": tid,
                    "title": parsed.get("TITLE", ""),
                    "app_ver": app_ver,
                    "version": parsed.get("VERSION", ""),
                }
                result["sfo_files"].append(entry)
                if tid in EXPECTED_TITLE_IDS:
                    result["us_release_found"] = True
                if app_ver.startswith("01.01") or app_ver == "1.01":
                    result["patch_101_found"] = True
        elif name_lower.endswith(".pkg"):
            # Quick check for PS3 PKG magic (\x7fPKG)
            is_pkg = False
            try:
                with p.open("rb") as f:
                    is_pkg = f.read(4) == b"\x7fPKG"
            except OSError:
                pass
            result["pkg_files"].append({
                "path": str(p.relative_to(base)),
                "size_bytes": sz,
                "valid_pkg_magic": is_pkg,
            })
            if is_pkg and ("101" in name_lower or "1.01" in name_lower or "0101" in name_lower or "blus31197" in name_lower or "npub31251" in name_lower):
                result["patch_101_found"] = True
        elif name_lower in ("eboot.bin", "eboot.elf") or (name_lower.startswith("eboot") and name_lower.endswith(".elf")):
            eb = inspect_eboot(p)
            eb["path"] = str(p.relative_to(base))
            result["eboots"].append(eb)
            if eb["ready_for_lifting"]:
                result["decrypted_eboot_elf_found"] = True

    return result


def find_root_stray_dumps() -> list[dict[str, Any]]:
    """Detect if user placed a PS3 dump directly in the repo root instead of game_files/."""
    strays: list[dict[str, Any]] = []
    for child in ROOT.iterdir():
        if not child.is_dir():
            continue
        if child.name in ("game_files", "refs", "src", "third_party", "cmake", "tools", "logs", "docs", ".git") or child.name.startswith("build"):
            continue
        sfo = child / "PS3_GAME" / "PARAM.SFO"
        if sfo.is_file():
            parsed = parse_param_sfo(sfo) or {}
            strays.append({
                "dir": child.name,
                "title_id": parsed.get("TITLE_ID", "?"),
                "app_ver": parsed.get("APP_VER", "?"),
                "title": parsed.get("TITLE", "?"),
            })
    return strays


def main() -> int:
    parser = argparse.ArgumentParser(description="Read-only validator for Drakengard 3 game_files/")
    parser.add_argument("--path", type=pathlib.Path, default=GAME_FILES_DIR, help="Path to game_files/ directory")
    parser.add_argument("--json", action="store_true", help="Emit JSON output")
    parser.add_argument("--brief", action="store_true", help="Emit concise summary")
    args = parser.parse_args()

    scan = scan_directory(args.path)
    strays = find_root_stray_dumps()

    ready_for_lifting = (
        scan["us_release_found"]
        and scan["patch_101_found"]
        and scan["decrypted_eboot_elf_found"]
    )
    report = {
        "ready_for_lifting": ready_for_lifting,
        "game_files": scan,
        "stray_root_dumps": strays,
    }

    if args.json:
        print(json.dumps(report, indent=2))
        return 0 if ready_for_lifting else 1

    print(f"game_files/ path : {scan['path']}")
    print(f"  US Release (BLUS31197/NPUB31251) : {'OK' if scan['us_release_found'] else 'MISSING'}")
    print(f"  1.01 Update Patch                : {'OK' if scan['patch_101_found'] else 'MISSING (required by dod3-recomp + decomp/)'}")
    print(f"  Decrypted EBOOT.elf (PPC64 ELF)  : {'OK' if scan['decrypted_eboot_elf_found'] else 'MISSING'}")
    print(f"  Files / Size                     : {scan['total_files']} files, {scan['total_bytes'] / (1024**3):.2f} GiB")

    if not args.brief:
        if scan["sfo_files"]:
            print("  Detected PARAM.SFO:")
            for s in scan["sfo_files"]:
                print(f"    - {s['path']}: {s['title_id']} v{s['app_ver']} ({s['title']})")
        if scan["eboots"]:
            print("  Detected EBOOT files:")
            for e in scan["eboots"]:
                print(f"    - {e['path']}: {e['format']} ({e['size_bytes'] / (1024**2):.2f} MiB)")
        if scan["pkg_files"]:
            print("  Detected PKG files:")
            for k in scan["pkg_files"]:
                print(f"    - {k['path']}: valid_pkg={k['valid_pkg_magic']} ({k['size_bytes'] / (1024**2):.2f} MiB)")
        if scan["largest_file"]:
            lf = scan["largest_file"]
            print(f"  Largest file                     : {lf['path']} ({lf['size_bytes'] / (1024**2):.2f} MiB)")
        if scan["fat32_violations"]:
            print(f"  FAT32 (>4 GiB) VIOLATIONS        : {len(scan['fat32_violations'])}")

    if strays:
        print("  NOTE: Detected PS3 dump outside game_files/ (at workspace root; untouched & gitignored):")
        for st in strays:
            print(f"    - {st['dir']} -> {st['title_id']} v{st['app_ver']} ({st['title']})")
            print(f"      Move into game_files\\ when ready, apply 1.01 update PKG, and decrypt 1.01 EBOOT.BIN -> EBOOT.elf.")

    return 0 if ready_for_lifting else 1


if __name__ == "__main__":
    sys.exit(main())
