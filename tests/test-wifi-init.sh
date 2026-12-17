#!/bin/sh
set -eu
HERE="$(cd "$(dirname "$0")/.." && pwd)"
. "$HERE/build/tools/docker-platform.sh"
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
  -v "$HERE:/repo:ro" alpine:3.20 sh -euc '
  apk add -q python3 busybox-static
  python3 /repo/tests/wifi-init.py
'
