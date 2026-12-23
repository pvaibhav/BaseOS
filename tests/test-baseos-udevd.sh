#!/bin/sh
# Offline unit tests for src/baseos-udevd.c inside Alpine aarch64 container.
set -eu
HERE="$(cd "$(dirname "$0")/.." && pwd)"
# shellcheck source=build/tools/docker-platform.sh
. "$HERE/build/tools/docker-platform.sh"

container_image="$(baseos_image regression "$BASEOS_DOCKER_PLATFORM_AARCH64")"
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_AARCH64" \
  -v "$HERE/rootfs/src":/src:ro "$container_image" sh -euc '
  gcc -std=c11 -static -O2 -Wall -Wextra -Werror -o /tmp/baseos-udevd /src/baseos-udevd.c

  # Synthetic /sys/class/input tree covering gamepad, keyboard, mouse, and js0.
  SYS=/tmp/sys
  UDEV=/tmp/udev
  mkdir -p \
    "$SYS/class/input/event0/device/capabilities" \
    "$SYS/class/input/event1/device/capabilities" \
    "$SYS/class/input/event2/device/capabilities" \
    "$SYS/class/input/js0/device/capabilities"

  # event0: ANBERNIC-keys style gamepad (EV_KEY|EV_ABS=0x0b, BTN_SOUTH bit 304 = word 4 bit 48)
  printf "13:64\n" > "$SYS/class/input/event0/dev"
  printf "b\n" > "$SYS/class/input/event0/device/capabilities/ev"
  printf "1000000000000 0 0 0 0\n" > "$SYS/class/input/event0/device/capabilities/key"
  printf "0\n" > "$SYS/class/input/event0/device/capabilities/rel"
  printf "3\n" > "$SYS/class/input/event0/device/capabilities/abs"

  # event1: keyboard (EV_KEY=0x02, KEY_Q..KEY_P bits 16..25 = 0x03ff0000)
  printf "13:65\n" > "$SYS/class/input/event1/dev"
  printf "2\n" > "$SYS/class/input/event1/device/capabilities/ev"
  printf "3ff0000\n" > "$SYS/class/input/event1/device/capabilities/key"
  printf "0\n" > "$SYS/class/input/event1/device/capabilities/rel"
  printf "0\n" > "$SYS/class/input/event1/device/capabilities/abs"

  # event2: mouse (EV_KEY|EV_REL=0x06, BTN_LEFT bit 272 = word 4 bit 16, REL_X|REL_Y=0x03)
  printf "13:66\n" > "$SYS/class/input/event2/dev"
  printf "6\n" > "$SYS/class/input/event2/device/capabilities/ev"
  printf "10000 0 0 0 0\n" > "$SYS/class/input/event2/device/capabilities/key"
  printf "3\n" > "$SYS/class/input/event2/device/capabilities/rel"
  printf "0\n" > "$SYS/class/input/event2/device/capabilities/abs"

  # js0: legacy joystick node
  printf "13:0\n" > "$SYS/class/input/js0/dev"
  printf "b\n" > "$SYS/class/input/js0/device/capabilities/ev"
  printf "1000000000000 0 0 0 0\n" > "$SYS/class/input/js0/device/capabilities/key"
  printf "0\n" > "$SYS/class/input/js0/device/capabilities/rel"
  printf "3\n" > "$SYS/class/input/js0/device/capabilities/abs"

  BASEOS_SYS_ROOT="$SYS" BASEOS_UDEV_DIR="$UDEV" /tmp/baseos-udevd --once

  assert_has() { grep -qx "$2" "$1" || { echo "FAIL: $1 missing $2"; cat "$1"; exit 1; }; }
  assert_not() { ! grep -qx "$2" "$1" || { echo "FAIL: $1 unexpectedly had $2"; cat "$1"; exit 1; }; }

  # Gamepad
  assert_has "$UDEV/data/c13:64" "E:ID_INPUT=1"
  assert_has "$UDEV/data/c13:64" "E:ID_INPUT_KEY=1"
  assert_has "$UDEV/data/c13:64" "E:ID_INPUT_JOYSTICK=1"
  assert_not "$UDEV/data/c13:64" "E:ID_INPUT_KEYBOARD=1"
  assert_not "$UDEV/data/c13:64" "E:ID_INPUT_MOUSE=1"
  grep -q "^I:[1-9][0-9]*$" "$UDEV/data/c13:64"

  # Keyboard
  assert_has "$UDEV/data/c13:65" "E:ID_INPUT=1"
  assert_has "$UDEV/data/c13:65" "E:ID_INPUT_KEY=1"
  assert_has "$UDEV/data/c13:65" "E:ID_INPUT_KEYBOARD=1"
  assert_not "$UDEV/data/c13:65" "E:ID_INPUT_JOYSTICK=1"

  # Mouse
  assert_has "$UDEV/data/c13:66" "E:ID_INPUT=1"
  assert_has "$UDEV/data/c13:66" "E:ID_INPUT_MOUSE=1"
  assert_not "$UDEV/data/c13:66" "E:ID_INPUT_JOYSTICK=1"

  # Legacy js0
  assert_has "$UDEV/data/c13:0" "E:ID_INPUT=1"
  assert_has "$UDEV/data/c13:0" "E:ID_INPUT_JOYSTICK=1"

  # Bad arg exits 2
  rc=0; /tmp/baseos-udevd --bogus >/dev/null 2>&1 || rc=$?
  [ "$rc" -eq 2 ] || { echo "FAIL: expected exit 2, got $rc"; exit 1; }

  echo "PASS: baseos-udevd unit tests"
'
