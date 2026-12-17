#!/bin/sh
# The safe direct poweroff/reboot contract. Verifies intent markers, shutdown
# respawn guard, filesystem quiesce, hardened PMIC cut on poweroff (with direct
# fallback), and direct kernel restart on reboot (never calling axp-off).
# Runs against stubs: without BASEOS_BUSYBOX this suite would reboot the host.
set -eu

HERE="$(cd "$(dirname "$0")/.." && pwd)"
SBIN="$HERE/userspace/overlay/usr/sbin"
QUIESCE="$HERE/userspace/overlay/usr/share/baseos/power-quiesce.sh"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT HUP INT TERM

fail() { echo "FAIL: $1" >&2; exit 1; }

cat > "$TMP/busybox" <<'STUB'
#!/bin/sh
printf 'busybox %s\n' "$*" >> "$LOG"
STUB
cat > "$TMP/axp-off" <<'STUB'
#!/bin/sh
printf 'axp-off %s\n' "$*" >> "$LOG"
exit "${AXP_EXIT:-0}"
STUB
cat > "$TMP/sync" <<'STUB'
#!/bin/sh
printf 'sync\n' >> "$LOG"
STUB
cat > "$TMP/swapoff" <<'STUB'
#!/bin/sh
printf 'swapoff %s\n' "$*" >> "$LOG"
STUB
cat > "$TMP/mount" <<'STUB'
#!/bin/sh
printf 'mount %s\n' "$*" >> "$LOG"
[ "${MOUNT_FAIL:-}" = "$3" ] && exit 1
exit 0
STUB
cat > "$TMP/umount" <<'STUB'
#!/bin/sh
printf 'umount %s\n' "$*" >> "$LOG"
STUB
chmod 755 "$TMP/busybox" "$TMP/axp-off" "$TMP/sync" "$TMP/swapoff" "$TMP/mount" "$TMP/umount"

cat > "$TMP/mounts" <<'EOF'
/dev/root / ext4 ro,relatime 0 0
/dev/mmcblk0p6 /data ext4 rw,noatime 0 0
/dev/mmcblk0p7 /mnt/sdcard vfat rw,noatime 0 0
EOF

reset() {
	rm -f "$TMP/marker" "$TMP/guard" "$TMP/storage" "$TMP/udc"
	: > "$TMP/log"
}

run() {
	script="$1"; shift
	LOG="$TMP/log" \
	BASEOS_POWER_TEST_MODE=1 \
	BASEOS_BUSYBOX="$TMP/busybox" \
	BASEOS_AXP_OFF="$TMP/axp-off" \
	BASEOS_POWER_QUIESCE="$QUIESCE" \
	BASEOS_SYNC="$TMP/sync" \
	BASEOS_SWAPOFF="$TMP/swapoff" \
	BASEOS_MOUNT="$TMP/mount" \
	BASEOS_UMOUNT="$TMP/umount" \
	BASEOS_PROC_MOUNTS="${BASEOS_PROC_MOUNTS:-$TMP/mounts}" \
	BASEOS_SBIN="$SBIN" \
	BASEOS_POWEROFF_MARKER="$TMP/marker" \
	BASEOS_SHUTDOWN_GUARD="$TMP/guard" \
	BASEOS_STORAGE_DEVICE_FILE="$TMP/storage" \
	BASEOS_GADGET_UDC="$TMP/udc" \
		sh "$SBIN/$script" "$@"
}

# --- baseos-poweroff records intent, quiesces, calls axp-off --now --------
reset
AXP_EXIT=0 run baseos-poweroff
[ -e "$TMP/marker" ] || fail "baseos-poweroff left no marker"
[ -e "$TMP/guard" ] || fail "baseos-poweroff left no shutdown respawn guard"
grep -qx 'swapoff -a' "$TMP/log" || fail "poweroff skipped swapoff"
grep -qx 'mount -o remount,ro /mnt/sdcard' "$TMP/log" || fail "poweroff did not remount /mnt/sdcard ro"
grep -qx 'mount -o remount,ro /data' "$TMP/log" || fail "poweroff did not remount /data ro"
! grep -qx 'mount -o remount,ro /' "$TMP/log" || fail "poweroff remounted already-ro /"
grep -qx 'axp-off --now' "$TMP/log" || fail "poweroff did not invoke axp-off --now"
grep -qx 'busybox poweroff -f' "$TMP/log" || fail "poweroff did not fall through to busybox poweroff -f after stub axp-off returned"

# Busy /mnt/sdcard tries normal umount (never lazy umount -l, which would hide a
# still-writable mount from axp-off's read-only guard).
reset
MOUNT_FAIL=/mnt/sdcard AXP_EXIT=0 run baseos-poweroff
grep -qx 'umount /mnt/sdcard' "$TMP/log" || fail "busy /mnt/sdcard did not attempt normal umount"
! grep -qx 'umount -l /mnt/sdcard' "$TMP/log" || fail "busy /mnt/sdcard must never use lazy umount -l"
grep -qx 'axp-off --now' "$TMP/log" || fail "poweroff skipped axp-off"

# Nested submounts and non-/usr/lib loop mounts unmount in reverse order before /mnt/sdcard.
reset
cat > "$TMP/mounts-nested" <<'EOF'
/dev/root / ext4 ro,relatime 0 0
/dev/loop0 /usr/lib squashfs ro,relatime 0 0
/dev/mmcblk0p6 /data ext4 rw,noatime 0 0
/dev/mmcblk0p7 /mnt/sdcard vfat rw,noatime 0 0
/dev/loop1 /tmp/pm-runtime squashfs ro,relatime 0 0
/dev/loop2 /mnt/sdcard/ports/sub squashfs ro,relatime 0 0
EOF
BASEOS_PROC_MOUNTS="$TMP/mounts-nested" AXP_EXIT=0 run baseos-poweroff
! grep -qx 'umount /usr/lib' "$TMP/log" || fail "must never unmount /usr/lib"
grep -qx 'umount /mnt/sdcard/ports/sub' "$TMP/log" || fail "nested submount not unmounted"
grep -qx 'umount /tmp/pm-runtime' "$TMP/log" || fail "loop mount not unmounted"

# USB mass-storage mode unbinds UDC and removes marker before axp-off.
reset
echo /dev/mmcblk0p7 > "$TMP/storage"
echo 5100000.udc-controller > "$TMP/udc"
AXP_EXIT=0 run baseos-poweroff
[ ! -e "$TMP/storage" ] || fail "storage marker not cleared after UDC unbind"
[ -z "$(cat "$TMP/udc")" ] || fail "UDC not unbound before poweroff"

# Failed UDC unbind or unreadable UDC readback keeps storage marker.
reset
echo /dev/mmcblk0p7 > "$TMP/storage"
echo 5100000.udc-controller > "$TMP/udc"
chmod 444 "$TMP/udc"
AXP_EXIT=0 run baseos-poweroff
chmod 644 "$TMP/udc"
[ -e "$TMP/storage" ] || fail "storage marker was removed despite failed UDC unbind"

reset
echo /dev/mmcblk0p7 > "$TMP/storage"
echo 5100000.udc-controller > "$TMP/udc"
chmod 222 "$TMP/udc"
AXP_EXIT=0 run baseos-poweroff
chmod 644 "$TMP/udc"
[ -e "$TMP/storage" ] || fail "storage marker was removed despite unreadable UDC"

# Combined BusyBox flags like -nf are accepted as forced shutdown.
reset
AXP_EXIT=1 run baseos-poweroff -nf
! grep -qx 'swapoff -a' "$TMP/log" || fail "poweroff -nf should skip swapoff"
grep -qx 'axp-off --now' "$TMP/log" || fail "poweroff -nf should still try axp-off --now"

# Help and invalid options never touch markers or shut down.
reset
run baseos-poweroff --help 2>/dev/null
[ ! -e "$TMP/marker" ] || fail "poweroff --help created marker"
[ ! -s "$TMP/log" ] || fail "poweroff --help executed shutdown actions"

reset; : > "$TMP/marker"
run baseos-reboot --help 2>/dev/null
[ -e "$TMP/marker" ] || fail "reboot --help removed marker"
[ ! -s "$TMP/log" ] || fail "reboot --help executed reboot actions"

reset
if run baseos-reboot --bogus 2>/dev/null; then
	fail "reboot --bogus should fail with non-zero exit"
fi
[ ! -s "$TMP/log" ] || fail "reboot --bogus executed reboot actions"

# Forced -f skips swapoff/remount and goes straight to sync + axp-off / poweroff -f.
reset
AXP_EXIT=1 run baseos-poweroff -f
! grep -qx 'swapoff -a' "$TMP/log" || fail "poweroff -f should skip swapoff"
! grep -q '^mount ' "$TMP/log" || fail "poweroff -f should skip remount"
grep -qx 'axp-off --now' "$TMP/log" || fail "poweroff -f should still try axp-off --now"
grep -qx 'busybox poweroff -f' "$TMP/log" || fail "poweroff -f fallback missing"

# --- baseos-reboot clears marker, quiesces, never calls axp-off -----------
reset; : > "$TMP/marker"
run baseos-reboot
[ -e "$TMP/marker" ] && fail "baseos-reboot left the poweroff marker in place"
[ -e "$TMP/guard" ] || fail "baseos-reboot left no shutdown respawn guard"
grep -qx 'mount -o remount,ro /mnt/sdcard' "$TMP/log" || fail "reboot did not remount /mnt/sdcard ro"
grep -qx 'mount -o remount,ro /data' "$TMP/log" || fail "reboot did not remount /data ro"
! grep -q '^axp-off' "$TMP/log" || fail "reboot must never invoke axp-off"
grep -qx 'busybox reboot -f' "$TMP/log" || fail "reboot did not exec busybox reboot -f: $(cat "$TMP/log")"

# --- the shims delegate ----------------------------------------------------
reset
run poweroff
[ -e "$TMP/marker" ] || fail "poweroff shim did not reach baseos-poweroff"
grep -qx 'axp-off --now' "$TMP/log" || fail "poweroff shim did not reach axp-off"

reset; : > "$TMP/marker"
run reboot
[ -e "$TMP/marker" ] && fail "reboot shim did not reach baseos-reboot"
grep -qx 'busybox reboot -f' "$TMP/log" || fail "reboot shim did not reach busybox reboot -f"

echo "power intent tests passed"
