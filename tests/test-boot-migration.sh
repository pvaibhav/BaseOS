#!/bin/sh
# Disposable BusyBox/Linux tests; never invokes a device block writer.
set -eu
HERE="$(cd "$(dirname "$0")/.." && pwd)"
. "$HERE/build/tools/docker-platform.sh"
container_image="$(baseos_image regression)"
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
  -v "$HERE":/repo:ro -w /repo "$container_image" sh -euc \
  'python3 tests/test-boot-migration.py && python3 tests/test-native-migration.py'
