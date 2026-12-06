#!/usr/bin/env bash
# Download the NVIDIA Linux DLSS model for KytyPS5's Pro/DLSS path.
#
# KytyPS5 does NOT bundle this file in the repository or in release
# tarballs. The NVIDIA RTX SDKs LICENSE (see
# https://github.com/NVIDIA/DLSS/blob/main/LICENSE.txt) grants use of
# the SDK only when incorporated into a software application under its
# distribution requirements (section 1(c)), forbids redistributing it as
# a stand-alone product (section 4(b)) and forbids letting it become
# subject to an open source license (section 4(e)). Shipping the model
# inside an open repository would violate both. Downloading it on YOUR
# machine, from NVIDIA's own public repository, is exactly how NVIDIA
# documents Linux DLSS setup and keeps the model under your acceptance
# of that license.
#
# Usage: packaging/download-dlss-linux.sh [TARGET_DIR] [DLSS_VERSION]
#   TARGET_DIR    where to drop libnvidia-ngx-dlss.so.<version>
#                 (default: ${XDG_DATA_HOME:-$HOME/.local/share}/kytyps5/dlss)
#   DLSS_VERSION  SDK version, with or without the leading v
#                 (default: 310.9.16, published 2026-10-16)
#
# Environment overrides:
#   DLSS_BASE_URL   upstream base URL (default: NVIDIA/DLSS GitHub raw)
set -euo pipefail

TARGET_DIR="${1:-${XDG_DATA_HOME:-$HOME/.local/share}/kytyps5/dlss}"
DLSS_VERSION="${2:-310.9.16}"
DLSS_VERSION="${DLSS_VERSION#v}"
DLSS_BASE_URL="${DLSS_BASE_URL:-https://raw.githubusercontent.com/NVIDIA/DLSS}"

FILE="libnvidia-ngx-dlss.so.${DLSS_VERSION}"
URL="${DLSS_BASE_URL}/v${DLSS_VERSION}/lib/Linux_x86_64/rel/${FILE}"
DEST="${TARGET_DIR}/${FILE}"

command -v curl   >/dev/null || { echo "error: curl not found"; exit 1; }
command -v sha256sum >/dev/null || { echo "error: sha256sum not found"; exit 1; }

case "$DLSS_VERSION" in
    310.[0-9]*|3*) : ;;
    *) echo "error: unexpected DLSS SDK version '$DLSS_VERSION' (expected e.g. 310.9.16)"; exit 1 ;;
esac

mkdir -p "$TARGET_DIR"
echo ">> Downloading $FILE from NVIDIA's official DLSS repository"
echo "   $URL"
curl -fL --retry 3 --retry-delay 2 --connect-timeout 20 \
     -o "${DEST}.part" "$URL"

# Integrity sanity checks: the file must be an ELF shared object
# (~59 MB). Never trust an error page saved to disk.
if ! head -c 4 "${DEST}.part" | grep -q $'\x7fELF'; then
    echo "error: downloaded payload is not an ELF binary (wrong URL? license gate?)"
    rm -f "${DEST}.part"
    exit 1
fi
SIZE="$(stat -c%s "${DEST}.part")"
if (( SIZE < 40000000 )); then
    echo "error: payload too small ($SIZE bytes), refusing to install"
    rm -f "${DEST}.part"
    exit 1
fi
mv "${DEST}.part" "$DEST"
chmod 0755 "$DEST"

SHA256="$(sha256sum "$DEST" | awk '{print $1}')"
cat <<EOF

>> Installed $DEST
   $(stat -c%s "$DEST") bytes, sha256 $SHA256

Next steps:
  1. In the KytyPS5 launcher, per game: PS5 Pro = on, PSSR upscaler = DLSS,
     DLSS preset = K (RTX 20/30) or 0 (RTX 40/50), and set
     "DLSS model folder" to: $TARGET_DIR
  2. Start the game and check the log — success looks like:
       DLSS: upscaling PSSR with the model in $TARGET_DIR
     A failure prints what NGX refused (see docs/performance-rtx2080s.md).

License: $FILE is proprietary NVIDIA software, NOT MIT/GPL, and is NOT
part of KytyPS5. Do not commit it to git or publish it in release
artifacts — see the NVIDIA RTX SDKs LICENSE in the file's release tree
and docs/performance-rtx2080s.md. If you dual-boot, nvngx_dlss.dll (Windows)
goes in the same folder; the Linux build only reads this .so.
EOF
