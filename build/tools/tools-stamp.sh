#!/bin/sh
# Two independent inputs, one stamp for the rootfs freshness check.
set -eu
HERE="$(cd "$(dirname "$0")/../.." && pwd)"
. "$HERE/build/tools/docker-platform.sh"
. "$HERE/build/tools/common.sh"
cd "$HERE"
export LC_ALL=C

go_id="$(docker image inspect --format '{{.Id}}' "$BASEOS_GO_IMAGE")"
tools="$(baseos_image tools "$BASEOS_DOCKER_PLATFORM_AARCH64")"
splash="$(baseos_image splash "$BASEOS_DOCKER_PLATFORM_AARCH64")"
tools_id="$(docker image inspect --format '{{.Id}}' "$tools")"
splash_id="$(docker image inspect --format '{{.Id}}' "$splash")"

hash_inputs() {
	if command -v sha256sum >/dev/null 2>&1; then
		sha256sum "$@"
	else
		shasum -a 256 "$@"
	fi
}

upstream="$(hash_inputs build/scripts/build-upstream-tools.sh)"
# Include every C source and header, even when a new source is added.
local_sources="$(find rootfs/src -type f \( -name '*.c' -o -name '*.h' \) | sort)"
set --
while IFS= read -r path; do
	set -- "$@" "$path"
done <<PATHS
$local_sources
PATHS
local_hashes="$(hash_inputs "$@" build/scripts/build-local-tools.sh)"
printf 'upstream %s %s %s %s\n' "$BASEOS_DOCKER_PLATFORM_HOST" "$tools_id" "$go_id" "$(printf '%s' "$upstream" | baseos_sha256_stdin)"
printf 'local %s %s %s %s\n' "$BASEOS_DOCKER_PLATFORM_AARCH64" "$tools_id" "$splash_id" "$(printf '%s' "$local_hashes" | baseos_sha256_stdin)"
