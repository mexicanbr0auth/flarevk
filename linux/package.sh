#!/bin/sh
# Package a stripped glibc driver: libvulkan_panfrost.so, its Vulkan ICD file, meta.json (for
# DroidDeck), install.sh, README.txt and the third-party notices (NOTICE.txt).
#
# usage: linux/package.sh <stripped libvulkan_panfrost.so> <output dir>
set -eu

LIB="$1"
OUT="$2"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"

if command -v readelf >/dev/null 2>&1 && readelf -S "$LIB" | grep -q -E '\.symtab|\.debug_'; then
   echo "error: $LIB is not stripped" >&2
   exit 1
fi

VERSION=$(tr -d '\r\n' < "$ROOT/VERSION")
HDR="$ROOT/include/vulkan/vulkan_core.h"
PATCH=$(tr -d '\r' < "$HDR" | sed -n 's/^#define VK_HEADER_VERSION \([0-9]*\)$/\1/p')
# As android/package.py: PanVK reports 1.4 on most GPUs and 1.3 on the smallest Bifrost ones; the
# package states what every supported GPU gets.
API="1.3.$PATCH"
COMMIT=""
if [ "$(git -C "$ROOT" rev-parse --show-toplevel 2>/dev/null)" = "$ROOT" ]; then
   COMMIT=$(git -C "$ROOT" rev-parse --short HEAD)
fi
NAME="mali-panvk-glibc-$VERSION${COMMIT:+-$COMMIT}"

STAGE="$OUT/$NAME"
rm -rf "$STAGE"
mkdir -p "$STAGE"
cp "$LIB" "$STAGE/libvulkan_panfrost.so"
cat > "$STAGE/panfrost_kbase_icd.aarch64.json" <<EOF
{
    "ICD": {
        "api_version": "$API",
        "library_arch": "64",
        "library_path": "/usr/lib/mali-panvk/libvulkan_panfrost.so"
    },
    "file_format_version": "1.0.1"
}
EOF
# For DroidDeck's "Linux Vulkan driver" import, which reads the driver and this file.
MIN_GLIBC=$(strings "$LIB" 2>/dev/null | sed -n 's/^GLIBC_\([0-9][0-9.]*\)$/\1/p' | sort -t. -k1,1n -k2,2n | tail -n 1)
cat > "$STAGE/meta.json" <<EOF
{
  "schemaVersion": 1,
  "kind": "linux-vulkan-icd",
  "name": "PanVK Mali glibc (Mesa $VERSION${COMMIT:+-$COMMIT})",
  "driverVersion": "Vulkan $API",
  "libc": "glibc",
  "minGlibc": "${MIN_GLIBC:-2.29}"
}
EOF
cp "$ROOT/linux/install.sh" "$ROOT/linux/README.txt" "$ROOT/linux/NOTICE.txt" "$STAGE/"
chmod 755 "$STAGE/install.sh"
rm -f "$OUT/$NAME.zip"
(cd "$OUT" && python3 -m zipfile -c "$NAME.zip" "$NAME")
rm -rf "$STAGE"
echo "wrote $OUT/$NAME.zip"
