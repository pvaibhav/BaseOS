#!/bin/sh
set -eu

HERE="$(cd "$(dirname "$0")/.." && pwd)"
. "$HERE/build/tools/docker-platform.sh"

out="$(mktemp -d "${TMPDIR:-/tmp}/ewub.XXXXXX")"
trap 'rm -rf "$out"' EXIT HUP INT TERM

container_image="$(baseos_image splash)"
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
  -v "$HERE/rootfs/src":/src:ro -v "$HERE/tests":/tests:ro -v "$out":/out "$container_image" sh -euc '
  gcc -std=c11 -static -O2 -Wall -Wextra -Werror -Wno-unused-function -I/src \
    $(pkg-config --cflags freetype2) -o /tmp/ewub-test /tests/ewub-test.c \
    $(pkg-config --static --libs freetype2)
  timeout 120 /tmp/ewub-test /out/card.img
  gcc -std=c11 -static -O2 -Wall -Wextra -Werror -Wno-unused-function -I/src \
    $(pkg-config --cflags freetype2) -o /tmp/ewub-flow-test /tests/ewub-flow-test.c \
    $(pkg-config --static --libs freetype2)
  timeout 120 sh /tests/ewub-command.sh
  timeout 120 /tmp/ewub-flow-test
'

container_image="$(baseos_image filesystems)"
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_HOST" -v "$out":/out "$container_image" sh -euc '
  sgdisk -v /out/card.img > /tmp/verify
  sgdisk -p /out/card.img > /tmp/print
  cat /tmp/verify /tmp/print
  grep -q "No problems found" /tmp/verify
  for name in NextUI Slot spruceOS; do
    grep -q " 0700  $name\$" /tmp/print || { echo "FAIL: $name" >&2; exit 1; }
  done
'

container_image="$(baseos_image splash)"
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
  -v "$HERE/rootfs/src":/src:ro -v "$HERE/rootfs/assets":/assets:ro -v "$out":/out \
  "$container_image" sh -euc '
  freetype="$(pkg-config --cflags freetype2)"
  libs="$(pkg-config --static --libs freetype2)"
  gcc -std=gnu11 -DEWUB_RENDER_TEST -O2 -Wall -Wextra -Werror -Wno-unused-function $freetype \
    -o /tmp/ewubtest /src/ewub.c $libs
  gcc -DFBSPLASH_TEST -O2 $freetype -o /tmp/fbtest /src/fbsplash.c $libs

  fail() { echo "FAIL: $*" >&2; exit 1; }

  check_edges() {
    for crop in "$2x8+0+0" "$2x8+0+$(($3 - 8))" "8x$3+0+0" "8x$3+$(($2 - 8))+0"; do
      convert "$1" -crop "$crop" +repage /tmp/edge.ppm
      convert /tmp/ground.ppm -crop "$crop" +repage /tmp/plain.ppm
      cmp /tmp/edge.ppm /tmp/plain.ppm || fail "$1: drawing within 8 px of the edge at $crop"
    done
  }

  check_drawn() {
    case "$4" in
      90|270) line="$2x1+0+0" ;;
      *) line="1x$3+0+0" ;;
    esac
    convert /tmp/ground.ppm -crop "$line" +repage -scale "$2x$3!" /tmp/plain.ppm
    ! cmp -s "$1" /tmp/plain.ppm || fail "$1: nothing drawn"
  }

  for font in bitmap lexend; do
    if [ "$font" = lexend ]; then
      mkdir -p /usr/share/baseos
      cp /assets/boot.ttf /usr/share/baseos/boot.ttf
    fi
    for screen in picker setup; do
      for count in 2 7; do
        base="/out/$font-$screen-$count"
        for geometry in "640 480 0" "720 480 0" "720 720 0" "480 640 90" "640 480 180" "480 640 270"; do
          set -- $geometry
          render="$base-$1x$2-$3.ppm"
          /tmp/ewubtest "$screen" "$render" "$1" "$2" "$3" "$count"
          identify "$render" | grep -q " $1x$2 " || fail "$render: wrong size"
          /tmp/fbtest 100 "" /tmp/ground.ppm "$1" "$2" "$3"
          check_edges "$render" "$1" "$2"
          check_drawn "$render" "$1" "$2" "$3"
        done
        case "$screen" in
          picker) state=0 ;;
          setup) state=50 ;;
        esac
        /tmp/ewubtest "$screen" /tmp/state.ppm 640 480 0 "$count" "$state"
        ! cmp -s /tmp/state.ppm "$base-640x480-0.ppm" || fail "$base: state $state changes nothing"
        convert "$base-640x480-0.ppm" -rotate -90 /tmp/turned.ppm
        cmp /tmp/turned.ppm "$base-480x640-90.ppm" || fail "$base: 90 is not the upright render turned"
        convert "$base-640x480-0.ppm" -rotate 180 /tmp/turned.ppm
        cmp /tmp/turned.ppm "$base-640x480-180.ppm" || fail "$base: 180 is not the upright render turned"
        convert "$base-480x640-90.ppm" -rotate 180 /tmp/turned.ppm
        cmp /tmp/turned.ppm "$base-480x640-270.ppm" || fail "$base: 270 is not 90 turned the other way"
      done
    done
  done
'

echo "ewub tests passed"
