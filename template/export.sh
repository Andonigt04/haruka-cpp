#!/usr/bin/env bash
# =============================================================================
# export.sh — Export the game WITHOUT the editor (the same steps as its Export panel).
#
#   ./export.sh [out_dir] [installer] [RelWithDebInfo] [windows]
#
#   out_dir         where the game is installed (default: export)
#   installer       also make the .tar.gz package in <out_dir>-installer
#   RelWithDebInfo  optimized with debug symbols (default: Release)
#   windows         the game for Windows, built here with MinGW in a container (needs podman; the first time it
#                   makes the container): the .exe with its DLLs in <out_dir>, default export-windows, and with
#                   `installer` the <Game>-<ver>-setup.exe. PODMAN="podman --root /other/disk" to keep it elsewhere.
#
# Builds in build-export (RELEASE=ON), separate from the dev build, then installs
# with the project's own rules (exe, game .so, engine, assets with shaders, scenes).
# =============================================================================
set -e
cd "$(dirname "${BASH_SOURCE[0]}")"
OUT= CFG=Release PACK=0 WIN=0
for a in "$@"; do
    case "$a" in
        installer) PACK=1 ;;
        RelWithDebInfo) CFG=RelWithDebInfo ;;
        windows) WIN=1 ;;
        *) OUT="$a" ;;
    esac
done
[ -n "$OUT" ] || { OUT=export; [ "$WIN" = 0 ] || OUT=export-windows; }
# RAM-bounded parallelism (~0.6 GB per compiler job), as build.sh.
avail=$(awk '/MemAvailable/ {print int($2/1024)}' /proc/meminfo 2>/dev/null || echo 0)
jobs=$(( (avail > 2136 ? avail - 1536 : 600) / 600 )); [ "$jobs" -lt 1 ] && jobs=1
[ "$jobs" -gt "$(nproc)" ] && jobs=$(nproc)

cmake -S . -B build-export -DRELEASE=ON -DCMAKE_BUILD_TYPE="$CFG"
if [ "$WIN" = 1 ]; then
    # What runs while building has to be of this machine: the shader compiler and the map packer.
    cmake --build build-export --config "$CFG" --parallel "${JOBS:-$jobs}" --target glslang-standalone mapc
    tool() { find "$PWD/build-export" -name "$1" -type f -perm -u+x -not -path '*-src/*' | head -n 1; }
    engine=$(sed -n 's/^HarukaEngine_SOURCE_DIR:STATIC=//p' build-export/CMakeCache.txt)
    podman=${PODMAN:-podman} image=localhost/haruka-mingw64
    $podman image exists $image || $podman build --format docker -t $image -f "$engine/cmake/mingw64.Containerfile" "$engine/cmake"
    mkdir -p "$OUT"; OUT=$(realpath "$OUT")
    inside() { $podman run --rm --security-opt label=disable -v "$(dirname "$PWD"):$(dirname "$PWD")" -v "$(dirname "$OUT"):$(dirname "$OUT")" -w "$PWD" $image "$@"; }
    inside cmake -S . -B build-windows -G Ninja -DRELEASE=ON -DCMAKE_BUILD_TYPE="$CFG" -DCMAKE_TOOLCHAIN_FILE="$engine/cmake/mingw64.cmake" \
        -DHARUKA_HOST_GLSLANG="$(tool glslang)" -DHARUKA_HOST_MAPC="$(tool mapc)"
    inside cmake --build build-windows --parallel "${JOBS:-$jobs}"
    cmake --install build-windows --prefix "$OUT"
    if [ "$PACK" = 1 ]; then   # the folder just made, as it is
        inside cpack --config build-windows/CPackConfig.cmake -B "$OUT-installer" -D CPACK_INSTALL_CMAKE_PROJECTS= -D "CPACK_INSTALLED_DIRECTORIES=$OUT;."
        rm -rf "$OUT-installer/_CPack_Packages"
    fi
    echo; echo "OK: game for Windows exported to $OUT"
    exit 0
fi
cmake --build build-export --config "$CFG" --parallel "${JOBS:-$jobs}"
cmake --install build-export --config "$CFG" --prefix "$OUT"
if [ "$PACK" = 1 ]; then
    cpack --config build-export/CPackConfig.cmake -C "$CFG" -B "$OUT-installer"
fi
echo
echo "OK: game exported to $OUT"
[ "$PACK" = 1 ] && echo "    package in $OUT-installer"
exit 0
