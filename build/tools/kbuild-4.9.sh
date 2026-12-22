#!/bin/sh
# Run a Linux 4.9.170 kbuild script inside the pinned H700 GCC 8.3 toolchain container.
# Usage: build/tools/kbuild-4.9.sh <out-dir> <<'KBUILD' ... KBUILD
# Inside the container:
#   /out   is bind-mounted to <out-dir>
#   /cache holds the verified linux-4.9.170.tar.xz archive (read only)
#   PWD    is /tmp/linux-4.9.170 with ARCH=arm64 and CROSS_COMPILE=aarch64-nextui-linux-gnu-
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${1:?usage: $0 <out-dir>}"
[ "$#" -eq 1 ] || { echo "usage: $0 <out-dir>" >&2; exit 2; }

CACHE="$HERE/work/audio-build"
mkdir -p "$CACHE"
archive="$CACHE/linux-4.9.170.tar.xz"
expected=33887b40fc8e0b71f423bb7afe112a4ae190378145f4a3f3892c563b7e43131d
if [ ! -f "$archive" ] || [ "$OUT" = --prepare ]; then
	. "$HERE/build/tools/common.sh"
	if [ ! -f "$archive" ]; then
		trap 'rm -f "$archive.part.$$"' EXIT
		curl -fsSL "https://cdn.kernel.org/pub/linux/kernel/v4.x/linux-4.9.170.tar.xz" -o "$archive.part.$$"
		[ "$(baseos_sha256_file "$archive.part.$$")" = "$expected" ] || { echo "Linux download hash mismatch" >&2; exit 1; }
		mv "$archive.part.$$" "$archive"
	else
		[ "$(baseos_sha256_file "$archive")" = "$expected" ] || { echo "Linux archive hash mismatch" >&2; exit 1; }
	fi
fi
[ "$OUT" != --prepare ] || exit 0
mkdir -p "$OUT"

# Pinned GCC 8.3 H700 toolchain matching the vendor 4.9.170 kernel ABI.
TOOLCHAIN_IMAGE="ghcr.io/loveretro/h700-toolchain@sha256:bf5d8f9f5442cad789aa77176bc059ec823caefa3258bf30780eee681c777119"
USER_SCRIPT="$(cat)"

docker run --rm --platform linux/arm64 \
	-v "$OUT":/out -v "$CACHE":/cache:ro -e EXPECTED="$expected" \
	-e KBUILD_USER_SCRIPT="$USER_SCRIPT" \
	"$TOOLCHAIN_IMAGE" \
	sh -euc '
	if ! command -v bc >/dev/null; then
		apt-get update -qq
		apt-get install -y -qq bc
	fi
	ARCHIVE=/cache/linux-4.9.170.tar.xz
	echo "$EXPECTED  $ARCHIVE" | sha256sum -c -
	tar -xJf "$ARCHIVE" -C /tmp
	cd /tmp/linux-4.9.170
	export ARCH=arm64 CROSS_COMPILE=aarch64-nextui-linux-gnu-
	sh -euc "$KBUILD_USER_SCRIPT"
'
