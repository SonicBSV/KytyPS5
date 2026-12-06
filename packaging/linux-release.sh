#!/usr/bin/env bash
# Build a release-quality Linux x86_64 bundle of the current tree.
# Mirrors .github/workflows/build.yml (linux job): Ninja, Release, IPO,
# clang, Qt 6.8+, tests, cmake --install into a self-contained prefix,
# then a gzipped tarball next to the SHA256 sidecar.
#
# Usage: packaging/linux-release.sh [BUILD_DIR] [RELEASE_TAG]
#   BUILD_DIR    build directory (default: _Build/release, git-ignored)
#   RELEASE_TAG  embedded tag and archive name component
#                (default: KytyPS5-<utc-date>-<short-sha>)
#
# Environment overrides:
#   CC, CXX                 compilers (default: clang, clang++)
#   QT6_DIR                 Qt6 prefix passed as CMAKE_PREFIX_PATH (optional)
#   ALLOW_MISSING_SDL_BACKENDS=1   downgrade the SDL backend check to a warning
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$repo_root"

BUILD_DIR="${1:-_Build/release}"
SHA="$(git rev-parse --short=7 HEAD)"
SHA_FULL="$(git rev-parse HEAD)"
RELEASE_TAG="${2:-KytyPS5-$(date -u +%F)-${SHA}}"
ARCHIVE="KytyPS5-${RELEASE_TAG}-Linux-x86_64"
STAGE="$BUILD_DIR/install"

echo ">> Building $RELEASE_TAG from $SHA_FULL"

CC="${CC:-clang}"
CXX="${CXX:-clang++}"
command -v "$CC"  >/dev/null || { echo "error: $CC not found (install clang or export CC/CXX)"; exit 1; }
command -v "$CXX" >/dev/null || { echo "error: $CXX not found (install clang or export CC/CXX)"; exit 1; }
command -v ninja  >/dev/null || { echo "error: ninja not found"; exit 1; }
mkdir -p "$BUILD_DIR"
CFG_LOG="$BUILD_DIR/configure.log"

QT_ARG=()
if [[ -n "${QT6_DIR:-}" ]]; then
    QT_ARG=(-DCMAKE_PREFIX_PATH="$QT6_DIR")
fi

echo ">> Configure ($RELEASE_TAG)"
cmake -S . -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON \
    -DKYTY_BUILD_ORIGIN=Fork \
    -DKYTY_BUILD_REPOSITORY=SonicBSV/KytyPS5 \
    -DKYTY_RELEASE_TAG="$RELEASE_TAG" \
    -DCMAKE_C_COMPILER="$CC" \
    -DCMAKE_CXX_COMPILER="$CXX" \
    "${QT_ARG[@]}" 2>&1 | tee "$CFG_LOG"

# SDL backend parity with CI. Downgrade with ALLOW_MISSING_SDL_BACKENDS=1.
missing=0
for feature in SDL_ALSA SDL_PULSEAUDIO SDL_WAYLAND SDL_X11 SDL_LIBUDEV SDL_DBUS; do
    if ! grep -qE "^--   ${feature} +\(Wanted: ON\): ON" "$CFG_LOG"; then
        echo "WARN: ${feature} not reported ON in configure log"
        missing=1
    fi
done
if [[ "$missing" == 1 && "${ALLOW_MISSING_SDL_BACKENDS:-0}" != 1 ]]; then
    echo "error: missing SDL backends; install the dev packages or set ALLOW_MISSING_SDL_BACKENDS=1"
    exit 1
fi

echo ">> Build (launcher + common/hardware_profile tests)"
cmake --build "$BUILD_DIR" --target launcher common_tests hardware_profile_tests --parallel "$(nproc)"

echo ">> Test"
ctest --test-dir "$BUILD_DIR" --output-on-failure -R '^(common|hardware_profile)$'

echo ">> Install into $STAGE"
rm -rf "$STAGE"
cmake --install "$BUILD_DIR" --prefix "$STAGE"

echo ">> Verify install tree"
file "$STAGE/kyty_emulator" | grep -q 'ELF 64-bit LSB.*x86-64' \
    || { echo 'error: kyty_emulator is not x86-64 ELF'; exit 1; }
test -x "$STAGE/kyty_launcher"  || { echo 'error: kyty_launcher missing'; exit 1; }
test -x "$STAGE/kyty_emulator"  || { echo 'error: kyty_emulator missing'; exit 1; }
test -x "$STAGE/kyty_updater"   || { echo 'error: kyty_updater missing'; exit 1; }
if file "$STAGE/kyty_launcher" "$STAGE/kyty_emulator" "$STAGE/kyty_updater" | grep -q 'not stripped'; then
    echo 'error: unstripped binaries in install tree'; exit 1
fi
readelf -d "$STAGE/kyty_launcher" | grep -q 'RPATH.*\$ORIGIN/lib' \
    || { echo 'error: launcher RPATH is not $ORIGIN/lib'; exit 1; }
"$STAGE/kyty_emulator" --help >/dev/null || { echo 'error: kyty_emulator --help failed'; exit 1; }
ldd "$STAGE/kyty_emulator" >/dev/null || { echo 'error: ldd on kyty_emulator failed'; exit 1; }

# Optional, explicit, and OFF by default: bundle third-party cheat JSONs.
# Never used in CI or public shares; intended for a personal archive.
#   KYTY_RELEASE_BUNDLE_PATCHES=/path/to/_Patches packaging/linux-release.sh
PATCHES_NOTE="none — drop your own under _Patches/ next to kyty_launcher (auto-detected at launch)"
if [[ -n "${KYTY_RELEASE_BUNDLE_PATCHES:-}" ]]; then
    if [[ ! -d "$KYTY_RELEASE_BUNDLE_PATCHES" ]]; then
        echo "error: KYTY_RELEASE_BUNDLE_PATCHES='$KYTY_RELEASE_BUNDLE_PATCHES' is not a directory" >&2
        exit 1
    fi
    n=0
    mkdir -p "$STAGE/_Patches"
    while IFS= read -r -d '' f; do
        cp "$f" "$STAGE/_Patches/"
        n=$((n + 1))
    done < <(find "$KYTY_RELEASE_BUNDLE_PATCHES" -maxdepth 1 -type f -name '*.json' -print0)
    echo ">> Bundled $n cheat JSON(s) from $KYTY_RELEASE_BUNDLE_PATCHES into _Patches/ (third-party content)"
    PATCHES_NOTE="third-party cheat files bundled under _Patches/ — do NOT redistribute publicly without permission"
fi

cat > "$STAGE/RELEASE.txt" <<EOF2
KytyPS5 ${RELEASE_TAG}
=====================
Fork build: SonicBSV/KytyPS5 @ ${SHA_FULL}
Source    : https://github.com/SonicBSV/KytyPS5
License   : GPL-2.0 (some files Kyty-MIT; see LICENSE and LICENSES/)

Quick start
-----------
  ./kyty_launcher

Then: Global settings -> add your game folders -> pick a game -> Play.
Use a Vulkan-capable GPU driver, and an X11 or Wayland session.
The bundle carries its own Qt 6 runtime (lib/, plugins/) and the
.NET-free flat kyty_emulator with a --game <path> CLI.

Deliberately NOT included
-------------------------
 - PS5 games, updates and DLC (dump them yourself; do not redistribute).
 - Cheat / patch JSONs (third-party content; see docs/ufc-fhd-shader-cache.md).
 - DLSS / FSR model files (get them from the vendor if you want PSSR;
   without them the upscaler runs in linear mode, everything else works).

Linux notes
-----------
 - Tested layout: self-contained directory, RPATH \$ORIGIN/lib. Copy or
   unpack anywhere and run ./kyty_launcher. No system Qt install required.
 - The measured 1080p60 / RTX 2080S profile ships as
   docs/game-configs/ufc-rtx2080s.json in the source tree; import it via
   Global settings -> Import game configs if it matches your hardware.
Bundled patches
---------------
${PATCHES_NOTE}
EOF2

echo ">> Pack"
rm -f "${ARCHIVE}.tar.gz" "${ARCHIVE}.sha256"
tar -C "$STAGE" -czf "${ARCHIVE}.tar.gz" .
sha256sum "${ARCHIVE}.tar.gz" > "${ARCHIVE}.sha256"

echo ">> Done: $(pwd)/${ARCHIVE}.tar.gz ($(du -h "${ARCHIVE}.tar.gz" | cut -f1))"
cat "${ARCHIVE}.sha256"
