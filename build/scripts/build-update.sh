#!/bin/sh
# Build the .bosupd system-update payload for one target from its composed
# image. Users copy the result onto their card; the next boot applies it to the
# inactive rootfs slot without touching their ROMs, saves or settings.
# Usage: ./build-update.sh <target>
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
# shellcheck source=build/tools/docker-platform.sh
. "$HERE/build/tools/docker-platform.sh"
TARGET="${1:?usage: $0 <target>}"
[ "$#" -eq 1 ] || { echo "usage: $0 <target>" >&2; exit 2; }

WORK="$HERE/work/$TARGET"
IMAGE="$WORK/baseos-$TARGET.img"
[ -f "$IMAGE" ] || { echo "missing $IMAGE (run build-image.sh $TARGET)" >&2; exit 1; }

BASEOS_VERSION="${BASEOS_VERSION:-$(tr -d ' \n' < "$HERE/VERSION")}"
BASEOS_BUILD="$(baseos_build_id)"
OUT="$WORK/baseos-$TARGET-$BASEOS_VERSION.bosupd"

# Read filesystem metadata with the same ext4 tools used to compose the image.
container_image="$(baseos_image filesystems)"
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
  -v "$WORK":/work -v "$HERE/build/tools":/tools:ro "$container_image" sh -euc '
  python3 /tools/mkupdate.py "/work/$1" "$2" "$3" "$4" "/work/$5"
' sh "$(basename "$IMAGE")" "$TARGET" "$BASEOS_VERSION" "$BASEOS_BUILD" "$(basename "$OUT")"

echo
echo "Copy $(basename "$OUT") to the root of the card and power on."
