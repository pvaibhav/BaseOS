#!/bin/sh
# Run the health CLI with modeled hardware and actual baseos-init in a disposable chroot.
set -eu
HERE="$(cd "$(dirname "$0")/.." && pwd)"
. "$HERE/build/tools/docker-platform.sh"
[ "$#" -le 1 ] || { echo "usage: $0 [PROPOSED_INIT_C]" >&2; exit 2; }
INIT_C=${1:-$HERE/userspace/src/baseos-init.c}
[ -f "$INIT_C" ] || { echo "missing baseos-init.c: $INIT_C" >&2; exit 2; }
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
    -v "$HERE":/repo:ro -v "$INIT_C":/proposed-baseos-init.c:ro \
    alpine:3.20 sh -euc '
    apk add -q build-base linux-headers python3 busybox-static
    cc -std=c11 -static -O2 -Wall -Wextra -Werror -I /repo/userspace/src /repo/tests/native-health-test.c -o /tmp/native-health-test
    /tmp/native-health-test
    cc -std=c11 -static -O2 -Wall -Wextra -Werror -I /repo/userspace/src /repo/userspace/src/native-health.c -o /tmp/native-health
    rc=0; /tmp/native-health --check || rc=$?
    [ "$rc" -eq 3 ]
    cc -static -Os -Wall -Wextra -Werror -I /repo/userspace/src /proposed-baseos-init.c -o /tmp/baseos-init
    BASEOS_INIT_BIN=/tmp/baseos-init python3 /repo/tests/native-health-startup.py \
        --init /tmp/baseos-init --init-src /proposed-baseos-init.c --helper /tmp/native-health-test
    '
