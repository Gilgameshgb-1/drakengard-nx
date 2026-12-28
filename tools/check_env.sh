#!/usr/bin/env bash
# =============================================================================
# drakengard-nx — Environment & Toolchain Audit (WSL2 / Linux / MSYS2 bash)
# =============================================================================
set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

echo "================================================================="
echo " drakengard-nx Environment & Toolchain Audit (POSIX / WSL2)"
echo "================================================================="

DKP="${DEVKITPRO:-/opt/devkitpro}"
echo ""
echo "[1] Switch Toolchain (DEVKITPRO=$DKP)"
check_file() {
    local label="$1" path="$2"
    if [ -e "$path" ]; then
        printf "  - %-14s : OK (%s)\n" "$label" "$path"
        return 0
    else
        printf "  - %-14s : MISSING (%s)\n" "$label" "$path"
        return 1
    fi
}

READY=1
check_file "devkitA64 gcc" "$DKP/devkitA64/bin/aarch64-none-elf-gcc" || READY=0
check_file "libnx"         "$DKP/libnx/include/switch.h"             || READY=0
check_file "deko3d"        "$DKP/libnx/lib/libdeko3d.a"              || READY=0
check_file "uam"           "$DKP/tools/bin/uam"                      || READY=0
check_file "nacptool"      "$DKP/tools/bin/nacptool"                 || READY=0
check_file "elf2nro"       "$DKP/tools/bin/elf2nro"                  || READY=0
check_file "nxlink"        "$DKP/tools/bin/nxlink"                   || true
check_file "switch-zlib"   "$DKP/portlibs/switch/lib/libz.a"         || true
check_file "switch-zstd"   "$DKP/portlibs/switch/lib/libzstd.a"      || true

echo ""
echo "[2] Host Tools"
for tool in cmake ninja git python3 g++ clang++ dkp-pacman pacman; do
    if command -v "$tool" >/dev/null 2>&1; then
        ver="$("$tool" --version 2>&1 | head -n 1)"
        printf "  - %-12s : OK (%s)\n" "$tool" "$ver"
    else
        printf "  - %-12s : MISSING\n" "$tool"
    fi
done

echo ""
if [ "$READY" -eq 1 ]; then
    echo "Status: READY for Switch builds in this POSIX environment."
    exit 0
else
    echo "Status: INCOMPLETE in this POSIX environment."
    echo "Install missing Switch packages via:"
    echo "  sudo dkp-pacman -S switch-dev deko3d uam switch-zlib switch-libzstd"
    exit 1
fi
