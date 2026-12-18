#!/bin/sh
# Tiered test runner for BaseOS.
# Usage: ./tests/run.sh [tier ...]
#   host                       Offline host tests (no Docker, no prepared inputs)
#   docker                     Offline Docker-backed tests (requires Docker/OrbStack)
#   prepared                   Tests requiring prepared inputs (make fetch)
#   emulation                  Unicorn/Capstone emulation tests (Linux/venv + prepared)
#   image <target>             QEMU boot + update roundtrip tests for a built target
#   device <target> <addr> [p] Live on-device validation over SSH or adb
set -eu

HERE="$(cd "$(dirname "$0")/.." && pwd)"

pick_python() {
	if [ -n "${BASEOS_PYTHON:-}" ]; then
		printf '%s\n' "$BASEOS_PYTHON"
		return
	fi
	for candidate in python3.14 python3.13 python3.12 python3.11 python3.10 python3; do
		if command -v "$candidate" >/dev/null 2>&1; then
			command -v "$candidate"
			return
		fi
	done
	echo "python3 is required" >&2
	exit 1
}

PYTHON="$(pick_python)"
PASS=0
FAIL=0
FAILED_LIST=""

run_one() {
	label="$1"
	shift
	printf '==> %s\n' "$label"
	if "$@"; then
		PASS=$((PASS + 1))
	else
		FAIL=$((FAIL + 1))
		FAILED_LIST="$FAILED_LIST $label"
		echo "FAILED: $label" >&2
	fi
}

run_host() {
	for t in \
		tests/test-audio-gating.py \
		tests/test-audio-module.py \
		tests/test-boot-display-metrics.py \
		tests/test-boot-frame-metrics.py \
		tests/test-boot-lab-shell.py \
		tests/test-licenses.py \
		tests/test-prepared-cache.py \
		tests/test-rumble-pwm.py \
		tests/test-strip-gpu-module.py \
		tests/test-usb-audio-modules.py \
		tests/test-verify-harvest.py; do
		run_one "$t" "$PYTHON" "$HERE/$t"
	done
	for t in \
		tests/test-baseos-init.sh \
		tests/test-baseos-ntp.sh \
		tests/test-boot-menu-held.sh \
		tests/test-boot-splash-policy.sh \
		tests/test-build-id.sh \
		tests/test-dram-train.sh \
		tests/test-h700-speaker-amp-load.sh \
		tests/test-panel-refresh.sh \
		tests/test-power-intent.sh \
		tests/test-rtc-utc-policy.sh \
		tests/test-startup-sound.sh \
		tests/test-timedatectl.sh \
		tests/test-usb-gadget-adb.sh \
		tests/test-usb-storage-mode.sh; do
		run_one "$t" "$HERE/$t"
	done
}

run_docker() {
	for t in \
		tests/integration/test-prepare-stock.sh \
		tests/integration/test-expand-storage.sh \
		tests/test-axp-off.sh \
		tests/test-baseos-config.sh \
		tests/test-baseos-diag.sh \
		tests/test-baseos-mdns.sh \
		tests/test-baseos-udevd.sh \
		tests/test-boot-migration.sh \
		tests/test-frontend-session.sh \
		tests/test-gpt-slot.sh \
		tests/test-input-dir-time.sh \
		tests/test-native-health.sh \
		tests/test-old-updaters.sh \
		tests/test-poweroff-policy.sh \
		tests/test-root-mount.sh \
		tests/test-splash-rotation.sh \
		tests/test-systemctl-wifi.sh \
		tests/test-update-apply.sh \
		tests/test-usr-lib-image.sh \
		tests/test-wifi-init.sh; do
		run_one "$t" "$HERE/$t"
	done
}

run_prepared() {
	for t in \
		tests/test-kernel-gzip.py \
		tests/test-late-usb.py \
		tests/test-lib-image.py; do
		run_one "$t" "$PYTHON" "$HERE/$t"
	done
}

run_emulation() {
	for t in \
		tests/emulation/test-kernel-gzip-emulation.py \
		tests/emulation/test-fast-boot-emulation.py; do
		run_one "$t" "$PYTHON" "$HERE/$t"
	done
}

if [ "$#" -eq 0 ]; then
	set -- host
fi

while [ "$#" -gt 0 ]; do
	case "$1" in
		host) run_host; shift ;;
		docker) run_docker; shift ;;
		prepared) run_prepared; shift ;;
		emulation) run_emulation; shift ;;
		image)
			target="${2:?usage: $0 image <target>}"
			run_one "tests/integration/test-boot-qemu.sh $target" "$HERE/tests/integration/test-boot-qemu.sh" "$target"
			run_one "tests/integration/test-update-roundtrip.sh $target" "$HERE/tests/integration/test-update-roundtrip.sh" "$target"
			shift 2
			;;
		device)
			target="${2:?usage: $0 device <target> <ip|adb:serial> [password]}"
			addr="${3:?usage: $0 device <target> <ip|adb:serial> [password]}"
			if [ "$#" -ge 4 ]; then
				pass="$4"
				run_one "validate-on-device.sh $target $addr" "$HERE/build/deploy/validate-on-device.sh" "$target" "$addr" "$pass"
				shift 4
			else
				run_one "validate-on-device.sh $target $addr" "$HERE/build/deploy/validate-on-device.sh" "$target" "$addr"
				shift 3
			fi
			;;
		-h|--help)
			sed -n '2,9p' "$0"
			exit 0
			;;
		*)
			echo "unknown test tier: $1" >&2
			sed -n '2,9p' "$0" >&2
			exit 2
			;;
	esac
done

echo
echo "=== test summary: $PASS passed, $FAIL failed ==="
if [ "$FAIL" -ne 0 ]; then
	echo "Failed:$FAILED_LIST" >&2
	exit 1
fi
