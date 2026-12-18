#!/bin/sh
set -eu

HERE="$(cd "$(dirname "$0")/.." && pwd)"
# shellcheck source=build/tools/docker-platform.sh
. "$HERE/build/tools/docker-platform.sh"

bin="$(mktemp -d)"
trap 'rm -rf "$bin"' EXIT
export PATH="$bin:$PATH"
uname() { echo Darwin; }
command() {
  [ "$*" = "-v git" ] || exit 1
  echo /usr/bin/git
}
git() {
  touch "$bin/git-called"
  echo test-revision
}

ln -s /usr/bin/false "$bin/xcode-select"
[ "$(baseos_build_id)" = unknown ]
[ ! -e "$bin/git-called" ] || { echo "invoked macOS git without developer tools" >&2; exit 1; }

ln -sf /usr/bin/true "$bin/xcode-select"
[ "$(baseos_build_id)" = test-revision ]
[ -e "$bin/git-called" ]
