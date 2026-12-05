#!/bin/sh
# Compile and run host unit tests for native SPL DRAM bit-delay training.
set -eu
HERE="$(cd "$(dirname "$0")/.." && pwd)"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
cc -std=c11 -O2 -Wall -Wextra -Werror "$HERE/tests/dram-train-test.c" -o "$TMP/dram-train-test"
"$TMP/dram-train-test"
