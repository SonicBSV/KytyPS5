#!/usr/bin/env bash
# Executed as root inside a disposable Debian 12 container. Downloads, but does
# not install, the complete Debian package dependency closure for lavapipe.
set -Eeuo pipefail

if (( EUID != 0 )); then
  printf 'This helper must run as root inside the Debian container.\n' >&2
  exit 2
fi

for tool in apt-get dpkg dpkg-deb sha256sum sort find wc mktemp; do
  if ! command -v "$tool" >/dev/null 2>&1; then
    printf 'Missing command in Debian container: %s\n' "$tool" >&2
    exit 2
  fi
done

ARCH=$(dpkg --print-architecture)
if [[ "$ARCH" != amd64 ]]; then
  printf 'This supplemental package set targets Debian amd64, got %s.\n' "$ARCH" >&2
  exit 2
fi
KEYRING=/usr/share/keyrings/debian-archive-keyring.gpg
if [[ ! -r "$KEYRING" ]]; then
  printf 'Debian archive keyring is missing: %s\n' "$KEYRING" >&2
  exit 2
fi

TMP=$(mktemp -d /tmp/kyty-lavapipe.XXXXXX)
cleanup() {
  rm -rf -- "$TMP"
}
trap cleanup EXIT
chmod 755 "$TMP"
mkdir -p "$TMP/lists/partial" "$TMP/archives/partial" \
  "$TMP/sourceparts" "$TMP/preferencesparts" /bundle/packages
: > "$TMP/status"
chown _apt:root "$TMP/lists/partial" "$TMP/archives/partial"
chmod 700 "$TMP/lists/partial" "$TMP/archives/partial"

cat > "$TMP/sources.list" <<EOF
deb [arch=$ARCH signed-by=$KEYRING] http://ftp.de.debian.org/debian bookworm main
deb [arch=$ARCH signed-by=$KEYRING] http://ftp.de.debian.org/debian bookworm-updates main
deb [arch=$ARCH signed-by=$KEYRING] http://security.debian.org/debian-security bookworm-security main
EOF

APT_OPTS=(
  -o "Dir::Etc::sourcelist=$TMP/sources.list"
  -o "Dir::Etc::sourceparts=$TMP/sourceparts"
  -o "Dir::Etc::preferences=/dev/null"
  -o "Dir::Etc::preferencesparts=$TMP/preferencesparts"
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

printf 'Updating isolated Debian 12 package indexes for %s...\n' "$ARCH"
apt-get "${APT_OPTS[@]}" update
printf 'Downloading mesa-vulkan-drivers plus its complete Depends/Pre-Depends closure...\n'
apt-get "${APT_OPTS[@]}" --yes --download-only --no-install-recommends --no-remove \
  install mesa-vulkan-drivers

shopt -s nullglob
DEB_FILES=("$TMP/archives"/*.deb)
if ((${#DEB_FILES[@]} == 0)); then
  printf 'apt-get completed without leaving any .deb archives.\n' >&2
  exit 3
fi
chmod 0644 -- "${DEB_FILES[@]}"

printf '%s\n' mesa-vulkan-drivers > /bundle/REQUESTED.txt
: > /bundle/PACKAGES.txt
for deb in "${DEB_FILES[@]}"; do
  cp -- "$deb" /bundle/packages/
  arch=$(dpkg-deb -f "$deb" Architecture)
  if [[ "$arch" != "$ARCH" && "$arch" != all ]]; then
    printf 'Unexpected package architecture in %s: %s (wanted %s or all)\n' \
      "$(basename "$deb")" "$arch" "$ARCH" >&2
    exit 4
  fi
  printf '%s\t%s\t%s\n' \
    "$(dpkg-deb -f "$deb" Package)" \
    "$(dpkg-deb -f "$deb" Version)" \
    "$arch" >> /bundle/PACKAGES.txt
done
LC_ALL=C sort -o /bundle/PACKAGES.txt /bundle/PACKAGES.txt
(
  cd /bundle
  sha256sum packages/*.deb > PACKAGES.sha256
)
printf 'Debian package count: %s\n' "${#DEB_FILES[@]}"
