#!/bin/sh
set -eu
HERE="$(cd "$(dirname "$0")/.." && pwd)"
. "$HERE/build/tools/docker-platform.sh"
container_image="$(baseos_image regression)"
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
  -v "$HERE:/repo:ro" "$container_image" sh -euc '
  python3 /repo/tests/systemctl-wifi.py
'
