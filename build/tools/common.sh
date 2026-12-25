#!/bin/sh
# Shared shell helpers for BaseOS host build and preparation scripts.
# Source after setting HERE to the repository root:
#   . "$HERE/build/tools/common.sh"

# Canonical list of static aarch64 binaries produced by build-tools.sh into work/tools/.
BASEOS_UPSTREAM_TOOLS="busybox bash dropbearmulti curl sftp-server ewdbd avahi-daemon e2fsck"
BASEOS_LOCAL_TOOLS="fbsplash gptgrow gptslot axp-off charger-wait boot-clock native-health baseos-init baseos-regs baseos-udevd baseos-refresh-calibrate ewub"
BASEOS_TOOLS_LIST="$BASEOS_UPSTREAM_TOOLS $BASEOS_LOCAL_TOOLS"
BASEOS_GO_IMAGE=golang:1.26-alpine

baseos_sha256_file() (
	if command -v sha256sum >/dev/null 2>&1; then
		sum="$(sha256sum "$1")" || exit 1
	else
		sum="$(shasum -a 256 "$1")" || exit 1
	fi
	printf '%s\n' "${sum%% *}"
)

baseos_sha256_stdin() {
	if command -v sha256sum >/dev/null 2>&1; then
		sha256sum | cut -d' ' -f1
	else
		shasum -a 256 | cut -d' ' -f1
	fi
}

baseos_ensure_tools() {
	"$1/build/scripts/build-tools.sh"
}
