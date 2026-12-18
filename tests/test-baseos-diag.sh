#!/bin/sh
# The diagnostics report on fixture devices, under the real BusyBox shell.
set -eu
HERE="$(cd "$(dirname "$0")/.." && pwd)"
. "$HERE/build/tools/docker-platform.sh"
container_image="$(baseos_image regression)"
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
  -v "$HERE":/repo:ro -w /repo "$container_image" sh -euc \
  'python3 tests/test-baseos-diag.py'
