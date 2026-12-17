#!/bin/sh
# Offline tests for h700_panel_refresh solver math (all 11 H700 models) and
# overlay/usr/sbin/baseos-refresh CLI helper.
set -eu
HERE="$(cd "$(dirname "$0")/.." && pwd)"

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

# 1. Exact C solver math & safety envelope across all 11 H700 models.
cc -std=c11 -O2 -Wall -Wextra -Werror -o "$TMP/math-test" "$HERE/tests/panel-refresh-math-test.c"
"$TMP/math-test"

# 2. CLI helper contract against a mock sysfs directory.
SYSFS="$TMP/baseos_panel"
mkdir -p "$SYSFS"
printf '57732\n' > "$SYSFS/refresh_mhz"
printf '57732\n' > "$SYSFS/stock_mhz"
printf '48000\n' > "$SYSFS/safe_min_mhz"
printf '60137\n' > "$SYSFS/safe_max_mhz"
printf '48000\n' > "$SYSFS/min_mhz"
printf '60137\n' > "$SYSFS/max_mhz"
printf '0\n'     > "$SYSFS/allow_unsafe"
printf '0\n'     > "$SYSFS/revert_ms"
printf '0\n'     > "$SYSFS/reset"
printf 'ACTIVE=1\nSTATE=stock\nREFRESH_MHZ=57732\n' > "$SYSFS/info"

export BASEOS_PANEL_SYSFS="$SYSFS"
CLI="$HERE/userspace/overlay/usr/sbin/baseos-refresh"

[ "$("$CLI" get)" = "57.732" ]
[ "$("$CLI" get --mhz)" = "57732" ]

"$CLI" set 60
[ "$(cat "$SYSFS/refresh_mhz")" = "60000" ]
[ "$(cat "$SYSFS/allow_unsafe")" = "0" ]

"$CLI" set 59.7275
[ "$(cat "$SYSFS/refresh_mhz")" = "59728" ]

"$CLI" set 54.71
[ "$(cat "$SYSFS/refresh_mhz")" = "54710" ]

"$CLI" set 90 --unsafe --revert-ms 5000
[ "$(cat "$SYSFS/allow_unsafe")" = "1" ]
[ "$(cat "$SYSFS/revert_ms")" = "5000" ]
[ "$(cat "$SYSFS/refresh_mhz")" = "90000" ]

"$CLI" confirm
[ "$(cat "$SYSFS/revert_ms")" = "0" ]

"$CLI" reset
[ "$(cat "$SYSFS/allow_unsafe")" = "0" ]
[ "$(cat "$SYSFS/reset")" = "1" ]

"$CLI" limits | grep -qx 'SAFE_MAX_MHZ=60137'
"$CLI" status | grep -qx 'ACTIVE=1'

rc=0; "$CLI" set bogus >/dev/null 2>&1 || rc=$?
[ "$rc" -eq 2 ]

echo "PASS: panel-refresh math + CLI tests"
