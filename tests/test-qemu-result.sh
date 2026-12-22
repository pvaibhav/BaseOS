#!/bin/sh
set -eu

HERE="$(cd "$(dirname "$0")/.." && pwd)"
log="$(mktemp)"
trap 'rm -f "$log"' EXIT
check() { sh "$HERE/tests/integration/check-qemu-boot.sh" rg28xx "$log" "$1"; }
reject() {
  if check "$1" >/dev/null 2>&1; then
    echo "incorrectly accepted boot with exit $1" >&2
    cat "$log" >&2
    exit 1
  fi
}

sysinit="BASEOS-USERSPACE-BOOT-OK-rg28xx."
frontend="BASEOS-FRONTEND-OK-rg28xx."
shutdown="[    2.350000] reboot: Power down"
printf "%s\r\n" "$sysinit" "$frontend" "$shutdown" > "$log"
check 0
reject 137
echo "Kernel panic - not syncing" >> "$log"
reject 0
printf "%s\n" "$sysinit" "$frontend" "$shutdown" "qemu: terminating on signal 15" > "$log"
reject 0
printf "%s\n" "$sysinit" "$shutdown" > "$log"
reject 0
printf "%s\n" "$frontend" "$shutdown" > "$log"
reject 0
printf "%s\n" "$sysinit" "BASEOS-FRONTEND-OK-rg28xxother." "$shutdown" > "$log"
reject 0
printf "%s\n" "$sysinit" "$frontend" > "$log"
reject 0
echo "QEMU boot verdict tests passed"
