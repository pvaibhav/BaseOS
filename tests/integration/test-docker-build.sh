#!/bin/sh
# Build a release with only stock macOS utilities and Docker on PATH.
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
TARGET="${1:?usage: $0 <target>}"
[ "$#" -eq 1 ] || { echo "usage: $0 <target>" >&2; exit 2; }
docker_cli="$(command -v docker)" || {
  echo "Docker CLI missing. Start Docker Desktop or OrbStack and put docker on PATH." >&2
  exit 1
}
bin="$(mktemp -d)"
trap '/bin/rm -rf "$bin"' EXIT

for tool in awk basename cat cmp cp curl cut dirname du file find grep head ls \
            mkdir mv rm sed sh shasum sort stat tail tr uname zip; do
  path="$(PATH=/usr/bin:/bin:/usr/sbin:/sbin command -v "$tool")"
  ln -s "$path" "$bin/$tool"
done
ln -s "$docker_cli" "$bin/docker"
for helper in docker-credential-desktop docker-credential-osxkeychain; do
  path="$(command -v "$helper")" || continue
  ln -s "$path" "$bin/$helper"
done
export PATH="$bin"
unset BASEOS_NATIVE_HOST
"$HERE/build/prepare/fetch-prepared.sh" "$TARGET"
"$HERE/build/scripts/build-all.sh" "$TARGET"
