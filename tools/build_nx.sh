#!/usr/bin/env bash
# =============================================================================
# drakengard-nx — Deterministic Switch (.nro) Build Runner (WSL2 / Linux / MSYS2)
# =============================================================================
set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
CONFIG="${CONFIG:-Release}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
TARGET="${TARGET:-drakengard_nx_nro}"
DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"
BUILD_DIR="$ROOT_DIR/build/nx-$(echo "$CONFIG" | tr '[:upper:]' '[:lower:]')"
LOG_FILE="$ROOT_DIR/logs/build_nx.log"

mkdir -p "$ROOT_DIR/logs"

{
    echo "=== drakengard-nx Switch Build ($CONFIG) ==="
    echo "DEVKITPRO: $DEVKITPRO"
    echo "Build Dir: $BUILD_DIR"
    echo ""
    echo "--- [CONFIGURE] ---"
    cmake -S "$ROOT_DIR" -B "$BUILD_DIR" -G Ninja \
        -DCMAKE_BUILD_TYPE="$CONFIG" \
        -DCMAKE_TOOLCHAIN_FILE="$ROOT_DIR/cmake/switch-devkitA64.cmake" \
        -DDEVKITPRO="$DEVKITPRO" \
        "$@"
    CFG_RC=$?
    if [ "$CFG_RC" -eq 0 ]; then
        echo ""
        echo "--- [BUILD] ---"
        cmake --build "$BUILD_DIR" --target "$TARGET" -j "$JOBS"
        BLD_RC=$?
    else
        BLD_RC=$CFG_RC
    fi
    exit "$BLD_RC"
} >"$LOG_FILE" 2>&1
RC=$?

echo "=== build_nx.sh ($CONFIG) Summary ==="
echo "Exit Code : $RC"
echo "Full Log  : $LOG_FILE"

NRO="$BUILD_DIR/drakengard_nx.nro"
if [ "$RC" -eq 0 ] && [ -f "$NRO" ]; then
    SIZE="$(wc -c < "$NRO" | tr -d ' ')"
    echo "NRO Output: $NRO"
    echo "NRO Size  : $SIZE bytes"
elif [ "$RC" -ne 0 ]; then
    echo "First 30 error lines:"
    grep -iE 'error:|fatal error:|CMake Error|undefined reference|FAILED:' "$LOG_FILE" | head -n 30 || tail -n 30 "$LOG_FILE"
fi

exit "$RC"
