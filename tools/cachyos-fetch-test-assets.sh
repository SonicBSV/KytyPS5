#!/usr/bin/env bash
# On CachyOS, fetch the exact upstream build assets missing from the sandbox and
# a Debian 12 Mesa Vulkan ICD package closure; split everything for upload.
set -Eeuo pipefail

usage() {
  cat <<'EOF'
Usage:
  tools/cachyos-fetch-test-assets.sh [OUTPUT_DIR]

Downloads:
  * FFmpeg Linux x64 prebuilt for ext-ffmpeg-core commit 9ac4cfd195f1
  * Noto Sans files pinned by this KytyPS5 checkout (SHA-256 verified)
  * mesa-vulkan-drivers and its Debian 12 dependency closure (via Podman/Docker)

Nothing is installed on CachyOS or in the Debian container. Upload every file
from OUTPUT_DIR/parts/ plus OUTPUT_DIR/PARTS.sha256.

Environment:
  CONTAINER_ENGINE=podman|docker  Select the container engine explicitly.
  CONTAINER_IMAGE=...             Debian image (default: docker.io/library/debian:12-slim).
  PART_BYTES=85000000             Part limit; must be below 90,000,000 bytes.
EOF
}

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
  usage
  exit 0
fi

for tool in curl sha256sum tar split sort find wc date uname; do
  if ! command -v "$tool" >/dev/null 2>&1; then
    printf 'Missing command: %s\n' "$tool" >&2
    exit 2
  fi
done

if [[ "$(uname -m)" != x86_64 ]]; then
  printf 'This asset bundle targets Debian amd64 and the Linux x64 FFmpeg build; host must be x86_64.\n' >&2
  exit 2
fi

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
LAVAPIPE_SCRIPT="$SCRIPT_DIR/debian12-download-lavapipe.sh"
if [[ ! -f "$LAVAPIPE_SCRIPT" ]]; then
  printf 'Cannot find Debian helper script: %s\n' "$LAVAPIPE_SCRIPT" >&2
  exit 2
fi

if [[ -n "${CONTAINER_ENGINE:-}" ]]; then
  case "$CONTAINER_ENGINE" in
    podman|docker)
      if ! command -v "$CONTAINER_ENGINE" >/dev/null 2>&1; then
        printf 'Requested container engine is not installed: %s\n' "$CONTAINER_ENGINE" >&2
        exit 2
      fi
      ENGINE=$CONTAINER_ENGINE
      ;;
    *)
      printf 'CONTAINER_ENGINE must be podman or docker.\n' >&2
      exit 2
      ;;
  esac
elif command -v podman >/dev/null 2>&1; then
  ENGINE=podman
elif command -v docker >/dev/null 2>&1; then
  ENGINE=docker
else
  cat >&2 <<'EOF'
No Podman or Docker executable was found.
On CachyOS, install Podman with: sudo pacman -S podman
EOF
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

OUT_DIR=${1:-"$PWD/kyty-extra-test-bundle"}
mkdir -p -- "$OUT_DIR"
OUT_DIR=$(cd -- "$OUT_DIR" && pwd -P)
if [[ -n "$(find "$OUT_DIR" -mindepth 1 -maxdepth 1 -print -quit)" ]]; then
  printf 'Output directory must be empty: %s\n' "$OUT_DIR" >&2
  printf 'Choose a new directory or remove the previous incomplete bundle first.\n' >&2
  exit 2
fi
mkdir -p "$OUT_DIR/assets/noto/NotoSans/hinted/ttf" "$OUT_DIR/debian" "$OUT_DIR/parts"

FFMPEG_TAG=9ac4cfd195f1
FFMPEG_NAME=ffmpeg-linux-x64.zip
FFMPEG_SHA256=f4659ad09e6f2b99ecf0227ca56fe4bbb34572cdd8d85ff85384f74ba38f23ef
FFMPEG_URL="https://github.com/KytyPS5/ext-ffmpeg-core/releases/download/$FFMPEG_TAG/$FFMPEG_NAME"
NOTO_COMMIT=42af67ccd12bc0e31ed85384bf73e39248265374
NOTO_BASE="https://raw.githubusercontent.com/notofonts/notofonts.github.io/$NOTO_COMMIT/fonts"

printf 'Downloading and verifying FFmpeg %s...\n' "$FFMPEG_TAG"
curl --fail --location --retry 3 --retry-all-errors --silent --show-error \
  "$FFMPEG_URL" -o "$OUT_DIR/assets/$FFMPEG_NAME"
(
  cd "$OUT_DIR/assets"
  printf '%s  %s\n' "$FFMPEG_SHA256" "$FFMPEG_NAME" | sha256sum --check --status
)

printf 'Downloading pinned Noto Sans assets...\n'
curl --fail --location --retry 3 --retry-all-errors --silent --show-error \
  "$NOTO_BASE/LICENSE" -o "$OUT_DIR/assets/noto/LICENSE"
curl --fail --location --retry 3 --retry-all-errors --silent --show-error \
  "$NOTO_BASE/NotoSans/hinted/ttf/NotoSans-Regular.ttf" \
  -o "$OUT_DIR/assets/noto/NotoSans/hinted/ttf/NotoSans-Regular.ttf"
curl --fail --location --retry 3 --retry-all-errors --silent --show-error \
  "$NOTO_BASE/NotoSans/hinted/ttf/NotoSans-Bold.ttf" \
  -o "$OUT_DIR/assets/noto/NotoSans/hinted/ttf/NotoSans-Bold.ttf"
curl --fail --location --retry 3 --retry-all-errors --silent --show-error \
  "$NOTO_BASE/NotoSans/hinted/ttf/NotoSans-Italic.ttf" \
  -o "$OUT_DIR/assets/noto/NotoSans/hinted/ttf/NotoSans-Italic.ttf"
curl --fail --location --retry 3 --retry-all-errors --silent --show-error \
  "$NOTO_BASE/NotoSans/hinted/ttf/NotoSans-BoldItalic.ttf" \
  -o "$OUT_DIR/assets/noto/NotoSans/hinted/ttf/NotoSans-BoldItalic.ttf"
cat > "$OUT_DIR/assets/noto/NOTO.sha256" <<'EOF'
f2095b08bed08b23a6fe26112fcd679a2bee3f002eef077eb05d215ed1051bd8  LICENSE
478c558ea716033cd60c03438f628dfa75694dcf6b5f6d505a2f05fd2b4f3823  NotoSans/hinted/ttf/NotoSans-Regular.ttf
1df075a380fc7cb898acf64c1f7b3b4dd780de3caa860178bf929de35817a913  NotoSans/hinted/ttf/NotoSans-Bold.ttf
467e3f89eeca4108bb8710a2b9e0cf2281ac56d5b0609211a83776d0505eecb5  NotoSans/hinted/ttf/NotoSans-Italic.ttf
1b602a9d6353be42c91df097a4857b69fa2696f26703d7a33b54a15d87c2622c  NotoSans/hinted/ttf/NotoSans-BoldItalic.ttf
EOF
(
  cd "$OUT_DIR/assets/noto"
  sha256sum --check NOTO.sha256
)
cat > "$OUT_DIR/assets/ASSETS.sha256" <<EOF
$FFMPEG_SHA256  $FFMPEG_NAME
EOF

IMAGE=${CONTAINER_IMAGE:-docker.io/library/debian:12-slim}
printf '\nDownloading mesa-vulkan-drivers Debian 12 dependency closure with %s (%s)...\n' \
  "$ENGINE" "$IMAGE"
if [[ "$ENGINE" == podman ]]; then
  podman run --rm --pull=missing \
    -v "$OUT_DIR/debian:/bundle:Z" \
    -v "$LAVAPIPE_SCRIPT:/debian12-download-lavapipe.sh:ro,Z" \
    "$IMAGE" bash /debian12-download-lavapipe.sh
else
  docker run --rm \
    -v "$OUT_DIR/debian:/bundle" \
    -v "$LAVAPIPE_SCRIPT:/debian12-download-lavapipe.sh:ro" \
    "$IMAGE" bash /debian12-download-lavapipe.sh
fi

{
  printf 'Target: Debian 12 (bookworm), amd64\n'
  printf 'Created UTC: %s\n' "$(date -u +'%Y-%m-%dT%H:%M:%SZ')"
  printf 'FFmpeg: %s, commit/tag %s, SHA-256 %s\n' \
    "$FFMPEG_NAME" "$FFMPEG_TAG" "$FFMPEG_SHA256"
  printf 'Noto Sans commit: %s (all five files SHA-256 verified)\n' "$NOTO_COMMIT"
  printf 'Debian .deb files including mesa-vulkan-drivers dependency closure: %s\n' \
    "$(find "$OUT_DIR/debian/packages" -maxdepth 1 -type f -name '*.deb' | wc -l)"
  printf 'Part size limit: %s bytes\n' "$PART_BYTES_VALUE"
  printf 'No packages are installed by this script.\n'
} > "$OUT_DIR/MANIFEST.txt"

# All payloads are already compressed (ZIP/.deb); do not recompress them.
tar -C "$OUT_DIR" -cf "$OUT_DIR/kyty-extra-test-bundle.tar" assets debian MANIFEST.txt
split --bytes="$PART_BYTES_VALUE" --numeric-suffixes=0 --suffix-length=3 \
  "$OUT_DIR/kyty-extra-test-bundle.tar" "$OUT_DIR/parts/kyty-extra.part-"
(
  cd "$OUT_DIR/parts"
  sha256sum kyty-extra.part-* > "$OUT_DIR/PARTS.sha256"
)
rm -f "$OUT_DIR/kyty-extra-test-bundle.tar"

printf '\nSupplemental bundle ready: %s\n' "$OUT_DIR"
printf 'Parts: %s\n' "$(find "$OUT_DIR/parts" -maxdepth 1 -type f -name 'kyty-extra.part-*' | wc -l)"
printf 'Upload all files in parts/ plus PARTS.sha256.\n'
