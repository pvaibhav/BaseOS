#!/bin/sh
# Build a release with only stock macOS utilities and OrbStack on PATH.
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
TARGET="${1:?usage: $0 <target>}"
[ "$#" -eq 1 ] || { echo "usage: $0 <target>" >&2; exit 2; }
[ -x "$HOME/.orbstack/bin/docker" ] || {
  echo "OrbStack CLI missing at $HOME/.orbstack/bin/docker" >&2
  exit 1
}
bin="$(mktemp -d)"
trap '/bin/rm -rf "$bin"' EXIT

for tool in awk basename cat cmp cp curl cut dirname du file find grep head ls \
            mkdir mv rm sed sh shasum sort stat tail tr uname zip; do
  path="$(PATH=/usr/bin:/bin:/usr/sbin:/sbin command -v "$tool")"
  ln -s "$path" "$bin/$tool"
done
export PATH="$bin:$HOME/.orbstack/bin"
unset BASEOS_NATIVE_HOST
"$HERE/build/prepare/fetch-prepared.sh" "$TARGET"
"$HERE/build/scripts/build-all.sh" "$TARGET"
