#!/usr/bin/env bash
# =============================================================================
# export.sh — Export the game WITHOUT the editor (the same steps as its Export panel).
#
#   ./export.sh [out_dir] [installer] [RelWithDebInfo]
#
#   out_dir         where the game is installed (default: export)
#   installer       also make the .tar.gz package in <out_dir>-installer
#   RelWithDebInfo  optimized with debug symbols (default: Release)
#
# Builds in build-export (RELEASE=ON), separate from the dev build, then installs
# with the project's own rules (exe, game .so, engine, assets with shaders, scenes).
# =============================================================================
set -e
cd "$(dirname "${BASH_SOURCE[0]}")"
OUT=export CFG=Release PACK=0
for a in "$@"; do
    case "$a" in
        installer) PACK=1 ;;
        RelWithDebInfo) CFG=RelWithDebInfo ;;
        *) OUT="$a" ;;
    esac
done
# RAM-bounded parallelism (~0.6 GB per compiler job), as build.sh.
avail=$(awk '/MemAvailable/ {print int($2/1024)}' /proc/meminfo 2>/dev/null || echo 0)
jobs=$(( (avail > 2136 ? avail - 1536 : 600) / 600 )); [ "$jobs" -lt 1 ] && jobs=1
[ "$jobs" -gt "$(nproc)" ] && jobs=$(nproc)

cmake -S . -B build-export -DRELEASE=ON -DCMAKE_BUILD_TYPE="$CFG"
cmake --build build-export --config "$CFG" --parallel "${JOBS:-$jobs}"
cmake --install build-export --config "$CFG" --prefix "$OUT"
if [ "$PACK" = 1 ]; then
    cpack --config build-export/CPackConfig.cmake -C "$CFG" -B "$OUT-installer"
fi
echo
echo "OK: game exported to $OUT"
[ "$PACK" = 1 ] && echo "    package in $OUT-installer"
exit 0
