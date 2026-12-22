#!/bin/sh
# One worker owns this target from rootfs through packaging.
set -eu
HERE="$(cd "$(dirname "$0")/../.." && pwd)"
target="$1"
work="$HERE/work/$target"
archive="$work/baseos-$target-$BASEOS_VERSION.img.zip"
partial="$archive.tmp.$$.zip"
trap 'rm -f "$partial"' EXIT
export BASEOS_PIPELINE=1

stage() (
  echo "==> $*"
  start="$(date +%s)"
  status=0
  "$@" || status=$?
  echo "elapsed=$(( $(date +%s) - start ))s status=$status $1"
  exit "$status"
)

stage "$HERE/build/scripts/build-rootfs.sh" "$target"
stage "$HERE/tests/integration/test-boot-qemu.sh" "$target"
stage "$HERE/build/scripts/build-native-boot.sh" "$target"
stage "$HERE/build/scripts/build-image.sh" "$target" --native-release "$work/native-release/release"

# Both packages read the verified, immutable image. Publish a fresh ZIP
# only after both jobs (and the release roundtrip) have succeeded.
package_zip() {
  zip -q -j -X "$partial" "$work/baseos-$target.img"
}

if [ "$BASEOS_SPL_JOBS" -gt 1 ]; then
  stage package_zip &
  zipper=$!
else
  stage package_zip
fi
rc=0
stage "$HERE/build/scripts/build-update.sh" "$target" || rc=$?
if [ "$rc" = 0 ] && [ "$2" = release ]; then
  stage "$HERE/tests/integration/test-update-roundtrip.sh" "$target" || rc=$?
fi
if [ -n "${zipper:-}" ]; then
  wait "$zipper" || rc=$?
fi
[ "$rc" = 0 ] || exit "$rc"
mv "$partial" "$archive"
echo "packaged $(basename "$archive")"
