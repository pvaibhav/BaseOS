#!/bin/sh
# Tiered test runner for BaseOS.
# Usage: ./tests/run.sh [tier ...]
#   unit                       Unit and policy tests (default, no prepared inputs)
#   docker                     Isolated regression tests (full Git history)
#   prepared                   Tests requiring prepared inputs (make fetch)
#   emulation                  Unicorn/Capstone emulation tests (prepared inputs)
#   image <target>             QEMU boot + update roundtrip tests for a built target
#   device <target> <addr> [p] Live on-device validation over SSH or adb
set -eu

HERE="$(cd "$(dirname "$0")/.." && pwd)"

. "$HERE/build/tools/docker-platform.sh"
PASS=0
FAIL=0
FAILED_LIST=""

run_one() {
	label="$1"
	shift
	printf '==> %s\n' "$label"
	start="$(date +%s)"
	if "$@"; then
		PASS=$((PASS + 1))
	else
		FAIL=$((FAIL + 1))
		FAILED_LIST="$FAILED_LIST $label"
		echo "FAILED: $label" >&2
	fi
	echo "elapsed=$(( $(date +%s) - start ))s $label"
}

run_suite() {
	suite_image="$(baseos_image tests)" || return 1
	# Read private checkouts as their owner without bypassing permission tests as root.
	user="$(id -u):$(id -g)"
	case "$user" in 0:*) user=nobody ;; esac
	docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_HOST" --user "$user" \
		-v "$HERE":/repo:ro "$suite_image" sh -c '
		failed=0
		for test do
			echo "==> $test"
			case "$test" in
				*.py) python3 "$test" ;;
				*.sh) sh "$test" ;;
				*) exit 2 ;;
			esac || { echo "FAILED: $test" >&2; failed=1; }
		done
		exit "$failed"
	' sh "$@"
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
		tests/test-ewub-boot.sh \
		tests/test-ewub.sh \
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

if [ "$#" -eq 0 ]; then
	set -- unit
fi

while [ "$#" -gt 0 ]; do
	case "$1" in
		unit|host)
			run_one "$1" run_suite \
				tests/test-audio-gating.py \
				tests/test-audio-module.py \
				tests/test-boot-display-metrics.py \
				tests/test-boot-frame-metrics.py \
				tests/test-boot-lab-shell.py \
				tests/test-licenses.py \
				tests/test-image-extent.py \
				tests/test-release.py \
				tests/test-prepared-cache.py \
				tests/test-rumble-pwm.py \
				tests/test-strip-gpu-module.py \
				tests/test-usb-audio-modules.py \
				tests/test-verify-harvest.py \
				tests/test-baseos-init.sh \
				tests/test-baseos-ntp.sh \
				tests/test-boot-menu-held.sh \
				tests/test-boot-splash-policy.sh \
				tests/test-build-id.sh \
				tests/test-qemu-result.sh \
				tests/test-tool-cache.sh \
				tests/test-dram-train.sh \
				tests/test-h700-speaker-amp-load.sh \
				tests/test-panel-refresh.sh \
				tests/test-power-intent.sh \
				tests/test-rtc-utc-policy.sh \
				tests/test-startup-sound.sh \
				tests/test-timedatectl.sh \
				tests/test-usb-gadget-adb.sh \
				tests/test-usb-storage-mode.sh
			shift ;;
		prepared)
			run_one "$1" run_suite \
				tests/test-kernel-gzip.py \
				tests/test-late-usb.py \
				tests/test-lib-image.py
			shift ;;
		emulation)
			run_one "$1" run_suite \
				tests/emulation/test-kernel-gzip-emulation.py \
				tests/emulation/test-fast-boot-emulation.py
			shift ;;
		docker) run_docker; shift ;;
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
