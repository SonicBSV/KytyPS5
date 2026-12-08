#!/usr/bin/env bash
# Fetch a portable CMake version new enough for this checkout's OpenAL submodule
# and split it into upload-sized pieces. Runs on CachyOS; installs nothing.
set -Eeuo pipefail

usage() {
  cat <<'EOF'
Usage:
  tools/cachyos-fetch-cmake-toolchain.sh [OUTPUT_DIR]

Downloads the official CMake 3.31.6 Linux x86_64 tarball and its SHA256 file,
verifies the archive, checks its member paths, then splits a plain tar bundle
into parts smaller than 90 MB.

Environment:
  PART_BYTES=85000000   Maximum bytes per upload part; must be below 90,000,000.

Upload all files in OUTPUT_DIR/parts/ plus OUTPUT_DIR/PARTS.sha256.
EOF
}

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
  usage
  exit 0
fi

for tool in curl sha256sum tar split sort find wc date uname python3; do
  if ! command -v "$tool" >/dev/null 2>&1; then
    printf 'Missing command: %s\n' "$tool" >&2
    exit 2
  fi
done

if [[ "$(uname -m)" != x86_64 ]]; then
  printf 'This CMake bundle is for x86_64 Linux hosts.\n' >&2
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

OUT_DIR=${1:-"$PWD/kyty-cmake-toolchain-bundle"}
mkdir -p -- "$OUT_DIR"
OUT_DIR=$(cd -- "$OUT_DIR" && pwd -P)
if [[ -n "$(find "$OUT_DIR" -mindepth 1 -maxdepth 1 -print -quit)" ]]; then
  printf 'Output directory must be empty: %s\n' "$OUT_DIR" >&2
  printf 'Choose a new directory or remove the previous incomplete bundle first.\n' >&2
  exit 2
fi
mkdir -p "$OUT_DIR/download" "$OUT_DIR/parts"

VERSION=3.31.6
ARCHIVE="cmake-$VERSION-linux-x86_64.tar.gz"
SHA_FILE="cmake-$VERSION-SHA-256.txt"
BASE_URL="https://github.com/Kitware/CMake/releases/download/v$VERSION"

printf 'Downloading CMake %s Linux x86_64 archive and checksum file...\n' "$VERSION"
curl --fail --location --retry 3 --retry-all-errors --silent --show-error \
  "$BASE_URL/$ARCHIVE" -o "$OUT_DIR/download/$ARCHIVE"
curl --fail --location --retry 3 --retry-all-errors --silent --show-error \
  "$BASE_URL/$SHA_FILE" -o "$OUT_DIR/download/$SHA_FILE"

python3 - "$OUT_DIR/download/$SHA_FILE" "$OUT_DIR/download/$ARCHIVE" <<'PY'
import hashlib
import re
import sys
from pathlib import Path

checksums = Path(sys.argv[1]).read_text(errors="replace").splitlines()
archive = Path(sys.argv[2])
matching = []
for line in checksums:
    if archive.name in line:
        matching.extend(re.findall(r"(?i)\b[0-9a-f]{64}\b", line))
if len(set(matching)) != 1:
    raise SystemExit(f"Could not find one SHA-256 entry for {archive.name} in {sys.argv[1]}")
expected = matching[0].lower()
actual = hashlib.sha256(archive.read_bytes()).hexdigest()
if actual != expected:
    raise SystemExit(f"SHA-256 mismatch for {archive.name}: expected {expected}, got {actual}")
print(f"SHA-256 verified: {actual}  {archive.name}")
PY

gzip -t "$OUT_DIR/download/$ARCHIVE"
tar -tzf "$OUT_DIR/download/$ARCHIVE" > "$OUT_DIR/download/MEMBERS.txt"
if awk 'BEGIN{bad=0} /^\// || /(^|\/)\.\.(\/|$)/ {print "unsafe archive path: " $0; bad=1} END{exit bad}' \
  "$OUT_DIR/download/MEMBERS.txt"; then :; else exit 4; fi

{
  printf 'Created UTC: %s\n' "$(date -u +'%Y-%m-%dT%H:%M:%SZ')"
  printf 'Target: Linux x86_64, portable CMake %s\n' "$VERSION"
  printf 'CMake archive: %s\n' "$ARCHIVE"
  printf 'Purpose: CMake >= 3.26 is required by the checked-out OpenAL submodule generator expressions.\n'
  printf 'Maximum part size: %s bytes\n' "$PART_BYTES_VALUE"
  printf 'The archive was SHA-256 verified using the accompanying official release checksum file.\n'
  printf 'No software is installed by this script.\n'
} > "$OUT_DIR/MANIFEST.txt"

tar -C "$OUT_DIR" -cf "$OUT_DIR/cmake-toolchain.tar" \
  "download/$ARCHIVE" "download/$SHA_FILE" download/MEMBERS.txt MANIFEST.txt
split --bytes="$PART_BYTES_VALUE" --numeric-suffixes=0 --suffix-length=3 \
  "$OUT_DIR/cmake-toolchain.tar" "$OUT_DIR/parts/cmake-toolchain.part-"
(
  cd "$OUT_DIR/parts"
  sha256sum cmake-toolchain.part-* > "$OUT_DIR/PARTS.sha256"
)
rm -f "$OUT_DIR/cmake-toolchain.tar"

printf '\nCMake toolchain bundle ready: %s\n' "$OUT_DIR"
printf 'Parts: %s\n' "$(find "$OUT_DIR/parts" -maxdepth 1 -type f -name 'cmake-toolchain.part-*' | wc -l)"
printf 'Upload all files in parts/ plus PARTS.sha256.\n'
