# Shared quiesce sequence for baseos-reboot and baseos-poweroff.
#
# Going through BusyBox init's ::shutdown:/etc/init.d/rcK teardown hangs in
# black-screen limbo on H700 devices (especially over USB). Instead, both
# reboot and poweroff block init's frontend respawn, stop processes holding
# persistent mounts, flush and remount persistent filesystems read-only, and
# invoke the direct kernel restart or hardened AXP2202 PMIC cut.

POWER_FORCE=0
POWER_DELAY=0

power_parse_args() {
	while [ "$#" -gt 0 ]; do
		case "$1" in
			-f) POWER_FORCE=1 ;;
			-n) ;; # BusyBox sync-skip flag; we still sync unless forced
			-d)
				shift
				[ "$#" -gt 0 ] && POWER_DELAY="$1"
				;;
			-d*) POWER_DELAY="${1#-d}" ;;
		esac
		shift
	done
}

power_mount_rw() {
	awk -v target="$1" '
		$2 == target {
			n = split($4, opts, ",")
			for (i = 1; i <= n; i++) if (opts[i] == "rw") { found = 1; exit }
		}
		END { exit found ? 0 : 1 }
	' "${BASEOS_PROC_MOUNTS:-/proc/mounts}" 2>/dev/null
}

power_holders() {
	[ -z "${BASEOS_POWER_TEST_MODE:-}" ] || return 0
	for p in /proc/[0-9]*; do
		pid="${p#/proc/}"
		[ "$pid" -gt 1 ] && [ "$pid" -ne "$$" ] || continue
		match=0
		for link in "$p/cwd" "$p/exe" "$p"/fd/*; do
			[ -L "$link" ] || continue
			target="$(readlink "$link" 2>/dev/null || :)"
			case "$target" in
				/mnt/sdcard|/mnt/sdcard/*|/mnt/SDCARD|/mnt/SDCARD/*|/data|/data/*)
					match=1
					break
					;;
			esac
		done
		[ "$match" -eq 1 ] && printf '%s\n' "$pid"
	done
}

power_stop_holders() {
	pids="$(power_holders)"
	[ -n "$pids" ] || return 0
	for pid in $pids; do kill -TERM "$pid" 2>/dev/null || :; done
	i=0
	while [ "$i" -lt 10 ]; do
		alive=0
		for pid in $pids; do
			kill -0 "$pid" 2>/dev/null && alive=1 && break
		done
		[ "$alive" -eq 0 ] && return 0
		sleep 0.1 2>/dev/null || sleep 1
		i=$((i + 1))
	done
	for pid in $pids; do kill -KILL "$pid" 2>/dev/null || :; done
	sleep 0.1 2>/dev/null || :
}

power_quiesce() {
	trap '' TERM INT HUP
	cd / 2>/dev/null || :

	case "$POWER_DELAY" in
		''|0|*[!0-9]*) ;;
		*) sleep "$POWER_DELAY" 2>/dev/null || : ;;
	esac

	: > "${BASEOS_SHUTDOWN_GUARD:-/run/baseos-shutting-down}" 2>/dev/null || :

	if [ "$POWER_FORCE" -eq 0 ]; then
		power_stop_holders
		if [ -z "${BASEOS_POWER_TEST_MODE:-}" ] && power_mount_rw /data; then
			/bin/dd if=/dev/urandom of=/data/random-seed bs=512 count=1 2>/dev/null || :
		fi
		"${BASEOS_SWAPOFF:-/sbin/swapoff}" -a 2>/dev/null || :
	fi

	# If USB mass-storage maintenance mode is active, unbind the gadget before
	# flushing so the host sees a clean disconnect and axp-off can proceed.
	storage_file="${BASEOS_STORAGE_DEVICE_FILE:-/run/usb-storage-device}"
	udc_file="${BASEOS_GADGET_UDC:-/sys/kernel/config/usb_gadget/g1/UDC}"
	if [ -e "$storage_file" ]; then
		if [ -w "$udc_file" ]; then
			printf '\n' > "$udc_file" 2>/dev/null || :
			sleep 0.1 2>/dev/null || :
			rm -f "$storage_file" 2>/dev/null || :
		fi
	fi

	"${BASEOS_SYNC:-/bin/sync}" 2>/dev/null || :

	if [ "$POWER_FORCE" -eq 0 ]; then
		mount_bin="${BASEOS_MOUNT:-/bin/mount}"
		umount_bin="${BASEOS_UMOUNT:-/bin/umount}"
		for mp in /mnt/sdcard /data /; do
			power_mount_rw "$mp" || continue
			if ! "$mount_bin" -o remount,ro "$mp" 2>/dev/null; then
				[ "$mp" = /mnt/sdcard ] && "$umount_bin" -l "$mp" 2>/dev/null || :
			fi
		done
		"${BASEOS_SYNC:-/bin/sync}" 2>/dev/null || :
	fi
}
