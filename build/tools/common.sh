#!/bin/sh
# Shared shell helpers for BaseOS host build and preparation scripts.
# Source after setting HERE to the repository root:
#   . "$HERE/build/tools/common.sh"

# Canonical list of static aarch64 binaries produced by build-tools.sh into work/tools/.
BASEOS_TOOLS_LIST="busybox bash dropbearmulti curl fbsplash gptgrow gptslot sftp-server ewdbd axp-off charger-wait avahi-daemon boot-clock native-health baseos-init baseos-regs baseos-udevd baseos-refresh-calibrate e2fsck"

baseos_sha256_file() {
	if command -v sha256sum >/dev/null 2>&1; then
		sha256sum "$1" | cut -d' ' -f1
	else
		shasum -a 256 "$1" | cut -d' ' -f1
	fi
}

baseos_sha256_stdin() {
	if command -v sha256sum >/dev/null 2>&1; then
		sha256sum | cut -d' ' -f1
	else
		shasum -a 256 | cut -d' ' -f1
	fi
}

baseos_tools_current() {
	_root="${1:?missing repo root}"
	_tools="$_root/work/tools"
	for _tool in $BASEOS_TOOLS_LIST; do
		[ -x "$_tools/$_tool" ] || return 1
	done
	[ -s "$_tools/ca-certificates.crt" ] || return 1
	[ -d "$_tools/licenses" ] || return 1
	[ -f "$_tools/.stamp" ] || return 1
	"$_root/build/tools/tools-stamp.sh" | cmp -s - "$_tools/.stamp"
}

baseos_ensure_tools() {
	_root="${1:?missing repo root}"
	if baseos_tools_current "$_root"; then
		echo "Reusing shared tools in $_root/work/tools"
	else
		"$_root/build/scripts/build-tools.sh"
	fi
}
