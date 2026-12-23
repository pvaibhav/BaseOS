#!/bin/sh
# Prepare and build one or more BaseOS targets from a directory of StockMod
# .img files. With no explicit targets, all supported targets are required.
# Usage: ./build-stockmod.sh <firmware-directory> [target ...]
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
# shellcheck source=build/tools/docker-platform.sh
. "$HERE/build/tools/docker-platform.sh"
# shellcheck source=build/tools/common.sh
. "$HERE/build/tools/common.sh"
FIRMWARE_DIR="${1:?usage: $0 <firmware-directory> [target ...]}"
shift
[ -d "$FIRMWARE_DIR" ] || { echo "firmware directory not found: $FIRMWARE_DIR" >&2; exit 1; }
FIRMWARE_DIR="$(cd "$FIRMWARE_DIR" && pwd)"

if [ "$#" -eq 0 ]; then
	TARGETS="$(baseos_python "$HERE/build/tools/device_profile.py" list)"
else
	TARGETS="$*"
fi

# Only filenames are needed for matching. Resolve symlinks on the host, where
# their targets can be outside the firmware directory.
mkdir -p "$HERE/work"
names="$(mktemp -d "$HERE/work/stockmod-names.XXXXXX")"
trap 'rm -rf "$names"' EXIT
for file in "$FIRMWARE_DIR"/*.[iI][mM][gG] "$FIRMWARE_DIR"/.*.[iI][mM][gG]; do
	[ -f "$file" ] || continue
	: > "$names/${file##*/}"
done

set --
SEEN=" "
for target in $TARGETS; do
	case "$SEEN" in *" $target "*) echo "duplicate target: $target" >&2; exit 2 ;; esac
	SEEN="$SEEN$target "
	match="$(baseos_python "$HERE/build/tools/device_profile.py" find "$names" "$target")"
	image="$(realpath "$FIRMWARE_DIR/${match##*/}")"
	set -- "$@" "$image"
done

for target in $TARGETS; do
	"$HERE/build/prepare/prepare-stock.sh" "$target" "$1"
	shift
done

baseos_ensure_tools "$HERE"

for target in $TARGETS; do
	"$HERE/build/scripts/build-rootfs.sh" "$target"
	"$HERE/tests/integration/test-boot-qemu.sh" "$target"
	"$HERE/build/scripts/build-image.sh" "$target"
done

echo
echo "Built BaseOS images:"
for target in $TARGETS; do
	echo "  $HERE/work/$target/baseos-$target.img"
done
