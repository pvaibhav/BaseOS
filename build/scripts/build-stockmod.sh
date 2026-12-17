#!/bin/sh
# Prepare and build one or more BaseOS targets from a directory of StockMod
# .img files. With no explicit targets, all supported targets are required.
# Usage: ./build-stockmod.sh <firmware-directory> [target ...]
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
# shellcheck source=build/tools/common.sh
. "$HERE/build/tools/common.sh"
FIRMWARE_DIR="${1:?usage: $0 <firmware-directory> [target ...]}"
shift
[ -d "$FIRMWARE_DIR" ] || { echo "firmware directory not found: $FIRMWARE_DIR" >&2; exit 1; }
FIRMWARE_DIR="$(cd "$FIRMWARE_DIR" && pwd)"

if [ "$#" -eq 0 ]; then
	TARGETS="$(python3 "$HERE/build/tools/device_profile.py" list)"
else
	TARGETS="$*"
fi

# Validate target IDs, duplicates, and all filename matches before preparing
# anything. The second lookup below is therefore guaranteed unambiguous.
SEEN=" "
for target in $TARGETS; do
	python3 "$HERE/build/tools/device_profile.py" shell "$target" >/dev/null
	case "$SEEN" in *" $target "*) echo "duplicate target: $target" >&2; exit 2 ;; esac
	SEEN="$SEEN$target "
	python3 "$HERE/build/tools/device_profile.py" find "$FIRMWARE_DIR" "$target" >/dev/null
done

for target in $TARGETS; do
	image="$(python3 "$HERE/build/tools/device_profile.py" find "$FIRMWARE_DIR" "$target")"
	"$HERE/scripts/prepare/prepare-stock.sh" "$target" "$image"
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
