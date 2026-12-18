#!/bin/sh
# Build one target's H700 fast native boot release (capsule, SPL, loader, recovery TOC)
# inside the pinned bootloader/Dockerfile container.
# Usage: ./build/scripts/build-native-boot.sh <target>
# Set BASEOS_NATIVE_HOST=1 to run directly on the host instead of Docker.
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
# shellcheck source=build/tools/docker-platform.sh
. "$HERE/build/tools/docker-platform.sh"
# shellcheck source=build/tools/common.sh
. "$HERE/build/tools/common.sh"

TARGET="${1:?usage: $0 <target>}"
[ "$#" -eq 1 ] || { echo "usage: $0 <target>" >&2; exit 2; }
PYTHON=baseos_python
if [ "${BASEOS_NATIVE_HOST:-0}" = "1" ]; then
	PYTHON="${BASEOS_NATIVE_PYTHON:-python3}"
fi
"$PYTHON" "$HERE/build/tools/device_profile.py" shell "$TARGET" >/dev/null

# Ensure the pinned upstream U-Boot v2026.10 archive is cached locally.
UBOOT_DIR="$HERE/work/h700-loader/mainline"
UBOOT_ARCHIVE="$UBOOT_DIR/u-boot-v2026.10.tar.gz"
UBOOT_SHA256="f943a88389c8fd70a6b0d061a88267465e143c7ca6ea2b75837ab20f5b60c739"
UBOOT_URL="https://github.com/u-boot/u-boot/archive/refs/tags/v2026.10.tar.gz"

mkdir -p "$UBOOT_DIR"
if [ ! -f "$UBOOT_ARCHIVE" ]; then
	echo "downloading U-Boot v2026.10 archive..."
	curl -fL "$UBOOT_URL" -o "$UBOOT_ARCHIVE.part"
	mv "$UBOOT_ARCHIVE.part" "$UBOOT_ARCHIVE"
fi
GOT_SHA="$(baseos_sha256_file "$UBOOT_ARCHIVE")"
if [ "$GOT_SHA" != "$UBOOT_SHA256" ]; then
	echo "U-Boot archive SHA-256 mismatch: got $GOT_SHA, expected $UBOOT_SHA256" >&2
	exit 1
fi

# Prepare the matched gzip kernel/U-Boot inputs so `make native` works standalone
# after `make fetch` without requiring `make rootfs` first.
"$PYTHON" "$HERE/build/tools/kernel_gzip.py" prepare \
	"$TARGET" "$HERE/work/$TARGET/boot-prefix.img" "$HERE/work/$TARGET/boot-gzip"

# Generate the target default bootlogo before native firmware compilation so
# clean builds embed the exact same BMP that build-image.sh writes onto p2.
# In host-only mode, reuse an existing bootlogo.bmp so Docker is not required.
if [ "${BASEOS_NATIVE_HOST:-0}" != "1" ] || [ ! -f "$HERE/work/$TARGET/bootlogo.bmp" ]; then
	"$HERE/build/tools/make-bootlogo.sh" "$TARGET"
fi

OUT="$HERE/work/$TARGET/native-release"
rm -rf "$OUT"

if [ "${BASEOS_NATIVE_HOST:-0}" = "1" ]; then
	exec "$PYTHON" "$HERE/bootloader/native/build-release.py" "$TARGET" "$OUT"
fi

# Tag the container image by its Dockerfile hash so different checkouts never
# collide on a mutable image tag.
TAG="$(baseos_sha256_file "$HERE/bootloader/Dockerfile" | cut -c1-12)"
IMAGE="baseos-h700-boot:$TAG"
if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
	docker build --platform "$BASEOS_DOCKER_PLATFORM_HOST" -t "$IMAGE" "$HERE/bootloader"
fi

docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
	-v "$HERE":/repo:ro -v "$HERE/work":/repo/work \
	-w /repo \
	"$IMAGE" \
	python3 /repo/bootloader/native/build-release.py "$TARGET" "/repo/work/$TARGET/native-release"
