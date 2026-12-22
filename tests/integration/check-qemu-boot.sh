#!/bin/sh
set -eu

target=$1
log=$2
status=$3

if [ "$status" -ne 0 ] || grep -aEq "Kernel panic|terminating on signal" "$log" ||
   ! grep -aFq "BASEOS-USERSPACE-BOOT-OK-$target." "$log" ||
   ! grep -aFq "BASEOS-FRONTEND-OK-$target." "$log" ||
   ! grep -aFq "reboot: Power down" "$log"; then
  echo "RESULT: FAIL — $target incomplete boot or shutdown (QEMU exit $status)" >&2
  tail -20 "$log" >&2
  exit 1
fi
echo "RESULT: PASS — $target sysinit and frontend session started, guest powered down"
