#!/bin/sh
# Build one target's H700 fast native boot release (capsule, SPL, loader, recovery TOC)
# inside the pinned bootloader/Dockerfile container.
# Usage: ./build/scripts/build-native-boot.sh <target> | --prepare
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
# shellcheck source=build/tools/docker-platform.sh
. "$HERE/build/tools/docker-platform.sh"
# shellcheck source=build/tools/common.sh
. "$HERE/build/tools/common.sh"

[ "$#" -eq 1 ] || { echo "usage: $0 <target> | --prepare" >&2; exit 2; }
TARGET="$1"
if [ "$TARGET" != --prepare ]; then
	baseos_python "$HERE/build/tools/device_profile.py" shell "$TARGET" >/dev/null
fi

# Ensure the pinned upstream U-Boot v2026.10 archive is cached locally.
UBOOT_DIR="$HERE/work/h700-loader/mainline"
UBOOT_ARCHIVE="$UBOOT_DIR/u-boot-v2026.10.tar.gz"
UBOOT_SHA256="f943a88389c8fd70a6b0d061a88267465e143c7ca6ea2b75837ab20f5b60c739"
UBOOT_URL="https://github.com/u-boot/u-boot/archive/refs/tags/v2026.10.tar.gz"

if [ "$TARGET" = --prepare ] || [ "${BASEOS_PIPELINE:-0}" != 1 ]; then
	mkdir -p "$UBOOT_DIR"
	archive="$UBOOT_ARCHIVE"
	if [ ! -f "$archive" ]; then
		echo "downloading U-Boot v2026.10 archive..."
		archive="$UBOOT_ARCHIVE.part.$$"
		trap 'rm -f "$UBOOT_ARCHIVE.part.$$"' EXIT
		curl -fL "$UBOOT_URL" -o "$archive"
	fi
	GOT_SHA="$(baseos_sha256_file "$archive")"
	if [ "$GOT_SHA" != "$UBOOT_SHA256" ]; then
		echo "U-Boot archive SHA-256 mismatch: got $GOT_SHA, expected $UBOOT_SHA256" >&2
		exit 1
	fi
	if [ "$archive" != "$UBOOT_ARCHIVE" ]; then
		mv "$archive" "$UBOOT_ARCHIVE"
	fi
	[ "$TARGET" != --prepare ] || exit 0

	# Standalone builds have no preceding rootfs stage.
	baseos_python "$HERE/build/tools/kernel_gzip.py" prepare \
		"$TARGET" "$HERE/work/$TARGET/boot-prefix.img" "$HERE/work/$TARGET/boot-gzip"
fi

# Generate the target default bootlogo before native firmware compilation so
# clean builds embed the exact same BMP that build-image.sh writes onto p2.
"$HERE/build/tools/make-bootlogo.sh" "$TARGET"

IMAGE="$(baseos_image h700-boot)"
OUT="$HERE/work/$TARGET/native-release"
stage="$OUT.tmp.$$"
mkdir "$stage"
trap 'rm -rf "$stage"' EXIT

docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
	-v "$HERE":/repo:ro -v "$stage":/out \
	-e BASEOS_SPL_JOBS="${BASEOS_SPL_JOBS:-8}" -w /repo "$IMAGE" sh -euc '
	export PATH=/repo/bootloader/native/bin:$PATH
	out=/tmp/native-release
	if ! python3 /repo/bootloader/native/build-release.py "$1" "$out"; then
		tail -n 60 "$out"/mainline/spl/*.log >&2 || true
		exit 1
	fi
	# Keep the unpacked source and archive on the container filesystem.
	# Retain the SPL logs, diagnostics and inputs for --package-only.
	mv "$out"/mainline/spl/u-boot-*/ /tmp/
	mv "$out"/mainline/u-boot-*.tar.gz /tmp/
	cp -a "$out"/. /out/
' sh "$TARGET"
rm -rf "$OUT"
mv "$stage" "$OUT"
