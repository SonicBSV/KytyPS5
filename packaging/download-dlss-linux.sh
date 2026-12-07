#!/usr/bin/env bash
# Download the official NVIDIA Linux DLSS Super Resolution model for KytyPS5.
#
# The model is proprietary NVIDIA software (NVIDIA RTX SDKs LICENSE) and is
# deliberately not committed to git or bundled into release archives:
# https://github.com/NVIDIA/DLSS/blob/main/LICENSE.txt
# Running this script downloads it from NVIDIA's public repository directly to
# your machine under your acceptance of that license.
#
# Usage: packaging/download-dlss-linux.sh [TARGET_DIR] [DLSS_VERSION]
#   TARGET_DIR    model folder (default: ${XDG_DATA_HOME:-$HOME/.local/share}/kytyps5/dlss)
#   DLSS_VERSION  SDK tag, with or without 'v' (default: 310.9.16; try 310.5.3 if NGX refuses)
set -euo pipefail

TARGET_DIR="${1:-${XDG_DATA_HOME:-$HOME/.local/share}/kytyps5/dlss}"
DLSS_VERSION="${2:-310.9.16}"
DLSS_VERSION="${DLSS_VERSION#v}"
DLSS_BASE_URL="${DLSS_BASE_URL:-https://raw.githubusercontent.com/NVIDIA/DLSS}"

FILE="libnvidia-ngx-dlss.so.${DLSS_VERSION}"
URL="${DLSS_BASE_URL}/v${DLSS_VERSION}/lib/Linux_x86_64/rel/${FILE}"
DEST="${TARGET_DIR}/${FILE}"

command -v curl      >/dev/null || { echo "error: curl not found"; exit 1; }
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

# Never install an HTML error page as a shared library: verify ELF magic and size.
if ! head -c 4 "${DEST}.part" | grep -q $'\x7fELF'; then
    echo "error: downloaded payload is not an ELF binary (wrong tag or URL?)"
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
  1. Launcher -> game settings: PS5 Pro = on, PSSR upscaler = DLSS,
     DLSS preset = Default (auto) [selects K on RTX 20/30], and set
     "DLSS model folder" to: $TARGET_DIR
  2. Run the game and check the log:
       DLSS: upscaling PSSR with the model in $TARGET_DIR
     Troubleshooting: docs/linux-fhd-dlss.md

Do not commit $FILE to git or redistribute it stand-alone.
If you dual-boot Windows, nvngx_dlss.dll can live in the same folder;
the Linux build loads only libnvidia-ngx-dlss.so.*.
EOF
