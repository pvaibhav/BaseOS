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
			-f|-fn|-nf) POWER_FORCE=1 ;;
			-n) ;; # BusyBox sync-skip flag; we still sync unless forced
			-d)
				shift
				[ "$#" -gt 0 ] || { echo "usage: ${0##*/} [-f] [-n] [-d seconds]" >&2; exit 2; }
				case "$1" in ''|*[!0-9]*) echo "${0##*/}: invalid delay: $1" >&2; exit 2 ;; esac
				POWER_DELAY="$1"
				;;
			-d*)
				dval="${1#-d}"
				case "$dval" in ''|*[!0-9]*) echo "${0##*/}: invalid delay: $dval" >&2; exit 2 ;; esac
				POWER_DELAY="$dval"
				;;
			-h|--help)
				echo "usage: ${0##*/} [-f] [-n] [-d seconds]" >&2
				exit 0
				;;
			*)
				echo "${0##*/}: unknown option: $1" >&2
				exit 2
				;;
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
	# Detach our own stdio from any caller log file on /mnt/sdcard or /data
	# so we never pin the persistent mounts we are about to remount read-only.
	if [ -z "${BASEOS_POWER_TEST_MODE:-}" ]; then
		exec </dev/null >/dev/null 2>&1
	fi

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
	# flushing so the host sees a clean disconnect. Keep the marker if unbind
	# fails so axp-off still refuses an unsafe power cut.
	storage_file="${BASEOS_STORAGE_DEVICE_FILE:-/run/usb-storage-device}"
	udc_file="${BASEOS_GADGET_UDC:-/sys/kernel/config/usb_gadget/g1/UDC}"
	if [ -e "$storage_file" ]; then
		if [ -w "$udc_file" ] && printf '\n' > "$udc_file" 2>/dev/null; then
			sleep 0.1 2>/dev/null || :
			if [ -r "$udc_file" ] && udc_now="$(cat "$udc_file" 2>/dev/null)"; then
				[ -n "$udc_now" ] || rm -f "$storage_file" 2>/dev/null || :
			fi
		fi
	fi

	"${BASEOS_SYNC:-/bin/sync}" 2>/dev/null || :

	if [ "$POWER_FORCE" -eq 0 ]; then
		mount_bin="${BASEOS_MOUNT:-/bin/mount}"
		umount_bin="${BASEOS_UMOUNT:-/bin/umount}"
		# Unmount any nested mounts on top of /mnt/sdcard or /data, plus any
		# non-/usr/lib loop mounts (e.g. PortMaster squashfs runtimes), in
		# reverse mount order first so persistent filesystems can remount RO.
		submounts="$(awk '
			($2 ~ /^\/mnt\/sdcard\// || $2 ~ /^\/data\// || ($1 ~ /^\/dev\/loop/ && $2 != "/usr/lib")) { list[++n] = $2 }
			END { for (i = n; i >= 1; i--) print list[i] }
		' "${BASEOS_PROC_MOUNTS:-/proc/mounts}" 2>/dev/null || :)"
		for sub in $submounts; do
			"$umount_bin" "$sub" 2>/dev/null || :
		done
		# Never lazy-unmount (-l): if a persistent mount still has a writer,
		# leave it visible in /proc/mounts so axp-off refuses an unsafe cut.
		for mp in /mnt/sdcard /data /; do
			power_mount_rw "$mp" || continue
			if ! "$mount_bin" -o remount,ro "$mp" 2>/dev/null; then
				[ "$mp" = / ] || "$umount_bin" "$mp" 2>/dev/null || :
			fi
		done
		"${BASEOS_SYNC:-/bin/sync}" 2>/dev/null || :
	fi
}
