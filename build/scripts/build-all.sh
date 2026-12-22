#!/bin/sh
# Build selected targets, prepare a verified release, or upload to an existing draft.
set -eu
set -f
HERE="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$HERE"
. build/tools/docker-platform.sh
. build/tools/common.sh

mode=build
case "${1:-}" in
  --release) mode=release; shift ;;
  --upload-draft) mode=upload; shift ;;
esac
if [ "$mode" != build ] && [ "$#" -gt 0 ]; then
  echo "A release requires every model" >&2
  exit 2
fi

all="$(baseos_python build/tools/device_profile.py list)"
targets="${*:-$all}"
seen=""
for target in $targets; do
  case " $all " in *" $target "*) ;; *) echo "Unknown target: $target" >&2; exit 2 ;; esac
  case " $seen " in *" $target "*) echo "Duplicate target: $target" >&2; exit 2 ;; esac
  seen="$seen $target"
  for input in source.json boot-prefix.img stock-harvest.tar; do
    [ -f "work/$target/$input" ] || { echo "Missing $target/$input. Run make fetch." >&2; exit 1; }
  done
done
[ -n "$seen" ] || exit 2
jobs="${JOBS:-2}"
case "$jobs" in ''|*[!0-9]*|0*) echo "JOBS must be a positive integer" >&2; exit 2 ;; esac
BASEOS_VERSION="$(tr -d ' \n' < VERSION)"
case "$BASEOS_VERSION" in ''|*[!a-zA-Z0-9._+-]*) echo "Invalid VERSION" >&2; exit 1 ;; esac
unset BASEOS_BUILD_ID
BASEOS_BUILD_ID="$(baseos_build_id)"
export BASEOS_VERSION BASEOS_BUILD_ID
if [ "$mode" != build ]; then
  revision="$(git rev-parse --verify HEAD)"
  [ "$BASEOS_BUILD_ID" != unknown ] || { echo "Git build identity unavailable" >&2; exit 1; }
fi

lock=work/.build-lock
mkdir "$lock" || { echo "Another build owns $lock. Check $lock/pid." >&2; exit 1; }
echo $$ > "$lock/pid"
trap 'rm -rf "$lock"' EXIT
pids=""
# A terminated parent must not let another build in while workers still write.
trap 'trap "" INT HUP TERM; for pid in $pids; do wait "$pid" || :; done; exit 1' INT HUP TERM

state() {
  baseos_python build/tools/release_state.py "$@"
}

identify() (
  expected="$BASEOS_BUILD_ID"
  unset BASEOS_BUILD_ID
  head="$(git rev-parse --verify HEAD)" || exit 1
  [ "$revision" = "$head" ] && [ "$expected" = "$(baseos_build_id)" ] &&
    [ "$BASEOS_VERSION" = "$(tr -d ' \n' < VERSION)" ] ||
    { echo "Release inputs changed during the build" >&2; exit 1; }
  tag="$(git rev-parse --verify -q "refs/tags/v$BASEOS_VERSION" || echo untagged)"
  ids="$(docker image inspect --format '{{.Id}}' $images)" || exit 1
  state identify "$revision" "$expected" "$tag" "$ids"
)

# Resolve Docker tags once before starting any model workers.
images=python:3.12-slim
for stage in qemu h700-boot filesystems splash; do
  image="$(baseos_image "$stage")"
  images="$images $image"
done
image="$(baseos_image rootfs "$BASEOS_DOCKER_PLATFORM_AARCH64")"
images="$images $image"
if [ "$mode" != build ]; then
  for stage in tests regression; do
    image="$(baseos_image "$stage")"
    images="$images $image"
  done
fi

if [ "$mode" != upload ]; then
  command -v zip >/dev/null || { echo "zip is required" >&2; exit 1; }
  baseos_ensure_tools "$HERE"
  build/scripts/build-vulkan.sh
  build/scripts/build-native-boot.sh --prepare
  build/tools/kbuild-4.9.sh --prepare
fi

if [ "$mode" != build ]; then
  key="$(identify)"
  echo "Candidate $key ($BASEOS_BUILD_ID)"
  if [ "$mode" = upload ]; then
    state verify "$key" > "$lock/SHA256SUMS"
    build/scripts/upload-draft.sh "$lock/SHA256SUMS"
    exit
  fi
  pending="$(state pending "$key")"
  if [ -n "$pending" ]; then
    rm -f "work/release/$key/SHA256SUMS"
  fi
  case " $pending " in
    *" shared "*)
      tests/run.sh unit docker prepared emulation
      pending="${pending#shared}"
      ;;
    *) echo "Reusing verified shared tests" ;;
  esac
  targets="$pending"
fi

# A shared USB build can serve multiple compatible kernels. Only this
# preflight writes the shared directory, and each model checks its ABI.
for target in $targets; do
  build/scripts/build-usb-audio-modules.sh "$target"
done

worker() {
  failed=0
  for target in $targets; do
    # mkdir atomically assigns the next unclaimed model to a free worker.
    mkdir "$lock/$target" 2>/dev/null || continue
    log="work/$target/build.log"
    echo "Building $target ($log)"
    if build/scripts/build-target.sh "$target" "$mode" > "$log" 2>&1; then
      echo "Completed $target"
      echo ok > "$lock/$target/passed"
    else
      echo "Failed $target ($log)" >&2
      tail -30 "$log" >&2
      failed=1
    fi
  done
  return "$failed"
}

set -- $targets
[ "$jobs" -le "$#" ] || jobs="$#"
rc=0
if [ "$jobs" -gt 0 ]; then
  cpus="$(docker info --format '{{.NCPU}}')"
  [ "$cpus" -ge 1 ] || exit 1
  [ "$jobs" -le "$cpus" ] || jobs="$cpus"
  BASEOS_SPL_JOBS=$((cpus / jobs))
  export BASEOS_SPL_JOBS
  echo "$jobs workers, $BASEOS_SPL_JOBS CPU(s) per model"
  while [ "$jobs" -gt 0 ]; do
    worker &
    pids="$pids $!"
    jobs=$((jobs - 1))
  done
  for pid in $pids; do wait "$pid" || rc=1; done
  pids=""
fi

if [ "$mode" = release ]; then
  final="$(identify)"
  [ "$key" = "$final" ] || { echo "Release inputs changed during the build" >&2; exit 1; }
  # Keep successful models even when another failed. Never promote a mixed run.
  set --
  for target in $targets; do
    if [ -f "$lock/$target/passed" ]; then
      set -- "$@" "$target"
    else
      rc=1
    fi
  done
  state complete "$key" "$@"
  [ "$rc" = 0 ] || exit 1
  state verify "$key" > "$lock/SHA256SUMS"
  mv "$lock/SHA256SUMS" "work/release/$key/SHA256SUMS"
  echo "Release verified. Checksums in work/release/$key/SHA256SUMS"
  cat "work/release/$key/SHA256SUMS"
else
  [ "$rc" = 0 ] || exit 1
  for target in $targets; do
    [ -f "$lock/$target/passed" ] || exit 1
    for suffix in img.zip bosupd; do
      name="baseos-$target-$BASEOS_VERSION.$suffix"
      path="work/$target/$name"
      [ -s "$path" ] || { echo "Missing $path" >&2; exit 1; }
      sha="$(baseos_sha256_file "$path")"
      printf '  %s  %s\n' "$sha" "$name" >> "$lock/SHA256SUMS"
    done
  done
  cat "$lock/SHA256SUMS"
fi
