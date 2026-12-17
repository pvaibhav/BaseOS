#!/bin/sh
# Build the Vulkan driver (Mesa PanVK on the stock kbase GPU driver, drawing
# to fbdev) and the Vulkan loader into work/vulkan. One build serves every
# target. Runs in a linux/arm64 Docker container (native on Apple Silicon;
# QEMU on Intel hosts).
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
# shellcheck source=build/tools/docker-platform.sh
. "$HERE/build/tools/docker-platform.sh"
# shellcheck source=build/tools/common.sh
. "$HERE/build/tools/common.sh"
OUT="$HERE/work/vulkan"

STAMP="$(cd "$HERE" && { echo build/scripts/build-vulkan.sh; find graphics/vulkan -type f | LC_ALL=C sort; } | while read -r f; do
  printf '%s %s\n' "$f" "$(baseos_sha256_file "$f")"
done | baseos_sha256_stdin)"

if [ -f "$OUT/.stamp" ] && [ "$(cat "$OUT/.stamp")" = "$STAMP" ] \
  && [ -f "$OUT/root/usr/lib/aarch64-linux-gnu/libvulkan_panfrost.so" ] \
  && [ -f "$OUT/root/usr/lib/aarch64-linux-gnu/libvulkan.so.1" ]; then
  echo "Reusing Vulkan driver in $OUT"
  exit 0
fi

docker build --platform "$BASEOS_DOCKER_PLATFORM_AARCH64" -t baseos-vulkan "$HERE/graphics/vulkan"
TMP="$OUT.tmp"
rm -rf "$TMP"
mkdir -p "$TMP"
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_AARCH64" \
  -e HOME=/tmp \
  -v "$HERE/graphics/vulkan":/src:ro -v "$TMP":/out baseos-vulkan sh /src/build.sh
printf '%s\n' "$STAMP" > "$TMP/.stamp"
rm -rf "$OUT"
mv "$TMP" "$OUT"
