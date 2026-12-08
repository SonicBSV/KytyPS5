#!/usr/bin/env bash
# Download Debian 12 build dependencies and their complete apt dependency closure,
# then package the .deb files into upload-sized parts. Nothing is installed.
set -Eeuo pipefail

usage() {
  cat <<'EOF'
Usage:
  tools/debian12-build-bundle.sh [OUTPUT_DIR]

Environment:
  PART_BYTES=85000000   Maximum size per upload part; must be below 90,000,000.
  DEBIAN_KEYRING=...    Override the Debian archive keyring path if needed.

The script uses Debian 12 (bookworm) repositories, including updates/security,
for the current dpkg architecture. It uses a temporary, empty dpkg status file
so dependencies already installed on the download machine are still included.
It downloads packages only; it does not install or upgrade them.

The Qt launcher is intentionally not included: Debian 12's Qt 6.4 is older than
the Qt 6.8 minimum required by this checkout. Configure with
-DKYTY_BUILD_LAUNCHER=OFF for a non-launcher build, or provide Qt >= 6.8 separately.
EOF
}

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
  usage
  exit 0
fi

for tool in apt-get dpkg dpkg-deb sha256sum split tar sort find wc date uname mktemp; do
  if ! command -v "$tool" >/dev/null 2>&1; then
    printf 'Missing command: %s\n' "$tool" >&2
    exit 2
  fi
done

if (( EUID != 0 )); then
  if ! command -v sudo >/dev/null 2>&1; then
    printf 'Run as root or install sudo; apt-get is used only for isolated index/package downloads.\n' >&2
    exit 2
  fi
  sudo -v
fi

run_root() {
  if (( EUID == 0 )); then
    "$@"
  else
    sudo "$@"
  fi
}

if ! id _apt >/dev/null 2>&1; then
  printf 'The _apt sandbox account is missing; this script expects a Debian apt environment.\n' >&2
  exit 2
fi

ARCH=$(dpkg --print-architecture)
KEYRING=${DEBIAN_KEYRING:-/usr/share/keyrings/debian-archive-keyring.gpg}
if [[ ! -r "$KEYRING" ]]; then
  printf 'Cannot read Debian archive keyring: %s\n' "$KEYRING" >&2
  printf 'On Debian, install/repair debian-archive-keyring, then retry.\n' >&2
  exit 2
fi

PART_BYTES=${PART_BYTES:-85000000}
if ! [[ "$PART_BYTES" =~ ^[0-9]+$ ]] || ((${#PART_BYTES} < 7 || ${#PART_BYTES} > 8)); then
  printf 'PART_BYTES must be an integer from 1,000,000 to 89,999,999.\n' >&2
  exit 2
fi
PART_BYTES_VALUE=$((10#$PART_BYTES))
if (( PART_BYTES_VALUE < 1000000 || PART_BYTES_VALUE >= 90000000 )); then
  printf 'PART_BYTES must be an integer from 1,000,000 to 89,999,999.\n' >&2
  exit 2
fi

OUT_DIR=${1:-"$PWD/kyty-debian12-build-bundle"}
mkdir -p -- "$OUT_DIR"
OUT_DIR=$(cd -- "$OUT_DIR" && pwd -P)
if [[ -n "$(find "$OUT_DIR" -mindepth 1 -maxdepth 1 -print -quit)" ]]; then
  printf 'Output directory must be empty: %s\n' "$OUT_DIR" >&2
  printf 'Choose a new directory or remove the previous incomplete bundle first.\n' >&2
  exit 2
fi
mkdir -p "$OUT_DIR/packages" "$OUT_DIR/parts"

TMP=$(mktemp -d /tmp/kyty-debian12-bundle.XXXXXX)
cleanup() {
  if [[ -n "${TMP:-}" && -d "$TMP" ]]; then
    run_root rm -rf -- "$TMP" || true
  fi
}
trap cleanup EXIT

# Debian's _apt download sandbox needs to traverse the temp directory and own
# each partial-download directory. Package lists and final archives remain root-owned.
chmod 755 "$TMP"
mkdir -p "$TMP/lists/partial" "$TMP/archives/partial"
: > "$TMP/status"
run_root chown _apt:root "$TMP/lists/partial" "$TMP/archives/partial"
run_root chmod 700 "$TMP/lists/partial" "$TMP/archives/partial"

cat > "$TMP/sources.list" <<EOF
# Official Debian 12 repositories; package downloads are authenticated by apt.
deb [arch=$ARCH signed-by=$KEYRING] http://ftp.de.debian.org/debian bookworm main
deb [arch=$ARCH signed-by=$KEYRING] http://ftp.de.debian.org/debian bookworm-updates main
deb [arch=$ARCH signed-by=$KEYRING] http://security.debian.org/debian-security bookworm-security main
EOF

APT_OPTS=(
  -o "Dir::Etc::sourcelist=$TMP/sources.list"
  -o "Dir::Etc::sourceparts=-"
  -o "Dir::Etc::preferences=/dev/null"
  -o "Dir::Etc::preferencesparts=-"
  -o "Dir::State::lists=$TMP/lists"
  -o "Dir::State::status=$TMP/status"
  -o "Dir::State::extended_states=$TMP/extended_states"
  -o "Dir::Cache::archives=$TMP/archives"
  -o "Dir::Cache::pkgcache=$TMP/pkgcache.bin"
  -o "Dir::Cache::srcpkgcache=$TMP/srcpkgcache.bin"
  -o "APT::Sandbox::User=_apt"
  -o "Acquire::Languages=none"
  -o "Acquire::Retries=3"
)

# Core/test build dependencies and the Linux development packages used by SDL3.
# Qt is excluded because Bookworm's Qt version does not satisfy this checkout's >=6.8 requirement.
REQUESTED=(
  build-essential cmake ninja-build clang llvm lld pkg-config git glslang-tools python3 ca-certificates
  libvulkan-dev vulkan-tools vulkan-validationlayers libglvnd-dev
  libx11-dev libxcursor-dev libxext-dev libxfixes-dev libxi-dev libxrandr-dev
  libxss-dev libxtst-dev libxkbcommon-dev
  libwayland-dev wayland-protocols libdecor-0-dev
  libasound2-dev libpulse-dev libudev-dev libsystemd-dev libdbus-1-dev
)

printf 'Refreshing isolated Debian 12 package indexes (%s, %s)...\n' "$ARCH" "$KEYRING"
run_root apt-get "${APT_OPTS[@]}" update

printf 'Downloading requested packages and their complete Depends/Pre-Depends closure...\n'
run_root apt-get "${APT_OPTS[@]}" --yes --download-only --no-install-recommends --no-remove \
  install "${REQUESTED[@]}"

shopt -s nullglob
DEB_FILES=("$TMP/archives"/*.deb)
if ((${#DEB_FILES[@]} == 0)); then
  printf 'apt-get completed without leaving any .deb archives.\n' >&2
  exit 3
fi
run_root chmod 0644 -- "${DEB_FILES[@]}"

printf '%s\n' "${REQUESTED[@]}" > "$OUT_DIR/REQUESTED.txt"
: > "$OUT_DIR/PACKAGES.txt"
for deb in "${DEB_FILES[@]}"; do
  cp -- "$deb" "$OUT_DIR/packages/"
  printf '%s\t%s\t%s\n' \
    "$(dpkg-deb -f "$deb" Package)" \
    "$(dpkg-deb -f "$deb" Version)" \
    "$(dpkg-deb -f "$deb" Architecture)" >> "$OUT_DIR/PACKAGES.txt"
done
LC_ALL=C sort -o "$OUT_DIR/PACKAGES.txt" "$OUT_DIR/PACKAGES.txt"

(
  cd "$OUT_DIR"
  sha256sum packages/*.deb > PACKAGES.sha256
)

{
  printf 'Created UTC: %s\n' "$(date -u +'%Y-%m-%dT%H:%M:%SZ')"
  printf 'Target: Debian 12 (bookworm), architecture %s\n' "$ARCH"
  printf 'Repositories: ftp.de.debian.org/debian (bookworm, bookworm-updates); security.debian.org (bookworm-security)\n'
  printf 'Host architecture: %s\n' "$(uname -m)"
  printf 'Requested top-level packages: %s\n' "${#REQUESTED[@]}"
  printf 'Downloaded packages including dependency closure: %s\n' "${#DEB_FILES[@]}"
  printf 'Maximum part size: %s bytes\n' "$PART_BYTES_VALUE"
  printf '\nQt launcher is not included. Debian 12 provides Qt 6.4; this checkout requires Qt >= 6.8.\n'
  printf 'For a core/tests-only configuration use -DKYTY_BUILD_LAUNCHER=OFF.\n'
  printf 'This bundle contains Debian .deb packages only; it does not include git submodules or FetchContent sources.\n'
} > "$OUT_DIR/MANIFEST.txt"

# .deb files are already compressed, so split a plain tar without recompressing.
tar -C "$OUT_DIR" -cf "$OUT_DIR/kyty-debian12-build-bundle.tar" \
  packages REQUESTED.txt PACKAGES.txt PACKAGES.sha256 MANIFEST.txt
split --bytes="$PART_BYTES_VALUE" --numeric-suffixes=0 --suffix-length=3 \
  "$OUT_DIR/kyty-debian12-build-bundle.tar" "$OUT_DIR/parts/kyty-debian12.part-"
(
  cd "$OUT_DIR/parts"
  sha256sum kyty-debian12.part-* > "$OUT_DIR/PARTS.sha256"
)
rm -f "$OUT_DIR/kyty-debian12-build-bundle.tar"

printf '\nBundle ready: %s\n' "$OUT_DIR"
printf 'Parts: %s\n' "$(find "$OUT_DIR/parts" -maxdepth 1 -type f -name 'kyty-debian12.part-*' | wc -l)"
printf 'Package list: %s/PACKAGES.txt\n' "$OUT_DIR"
printf 'Part checksums: %s/PARTS.sha256\n' "$OUT_DIR"
printf 'Send the files in parts/ and PARTS.sha256.\n'
