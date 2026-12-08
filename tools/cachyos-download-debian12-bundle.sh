#!/usr/bin/env bash
# Run the Debian 12 package-bundle downloader from CachyOS (or another Linux
# host) using a temporary Debian container. No apt packages are installed on host.
set -Eeuo pipefail

usage() {
  cat <<'EOF'
Usage:
  tools/cachyos-download-debian12-bundle.sh [OUTPUT_DIR]

Runs tools/debian12-build-bundle.sh inside docker.io/library/debian:12-slim,
so the host only needs Podman or Docker. The bundle contains Debian 12 .deb
packages for the host's dpkg architecture, with parts smaller than 90 MB.

Options through environment:
  CONTAINER_ENGINE=podman|docker  Select the container engine explicitly.
  CONTAINER_IMAGE=...             Override the Debian 12 image (default: debian:12-slim).
  PART_BYTES=85000000             Maximum bytes per part; must be below 90,000,000.
EOF
}

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
  usage
  exit 0
fi

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
DEBIAN_SCRIPT="$SCRIPT_DIR/debian12-build-bundle.sh"
if [[ ! -f "$DEBIAN_SCRIPT" ]]; then
  printf 'Cannot find Debian downloader: %s\n' "$DEBIAN_SCRIPT" >&2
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
Then rerun this script; it will pull a Debian 12 image and download .deb files there.
EOF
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

IMAGE=${CONTAINER_IMAGE:-docker.io/library/debian:12-slim}
CONTAINER_ENV=()
if [[ -n "${PART_BYTES:-}" ]]; then
  CONTAINER_ENV+=(--env "PART_BYTES=$PART_BYTES")
fi
if [[ -n "${DEBIAN_KEYRING:-}" ]]; then
  CONTAINER_ENV+=(--env "DEBIAN_KEYRING=$DEBIAN_KEYRING")
fi

if [[ "$ENGINE" == podman ]]; then
  # :Z is harmless on hosts without SELinux and permits the bind mount on SELinux hosts.
  printf 'Using Podman image %s (rootless Podman is preferred).\n' "$IMAGE"
  exec podman run --rm "${CONTAINER_ENV[@]}" \
    -v "$DEBIAN_SCRIPT:/debian12-build-bundle.sh:ro,Z" \
    -v "$OUT_DIR:/bundle:Z" \
    "$IMAGE" bash /debian12-build-bundle.sh /bundle
else
  printf 'Using Docker image %s.\n' "$IMAGE"
  exec docker run --rm "${CONTAINER_ENV[@]}" \
    -v "$DEBIAN_SCRIPT:/debian12-build-bundle.sh:ro" \
    -v "$OUT_DIR:/bundle" \
    "$IMAGE" bash /debian12-build-bundle.sh /bundle
fi
