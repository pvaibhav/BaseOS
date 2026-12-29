#!/bin/sh
# Verify baseos-init wiring, safety invariants, baseos-wifi-init syntax, and
# usr-lib.sqfs hot-file sort table.
set -eu

HERE="$(cd "$(dirname "$0")/.." && pwd)"
fail() { echo "FAIL: $*" >&2; exit 1; }

# 1. inittab routes sysinit and frontend respawn through baseos-init.
grep -qx '::sysinit:/usr/sbin/baseos-init sysinit' "$HERE/rootfs/overlay/etc/inittab" \
	|| fail "inittab does not invoke baseos-init sysinit"
grep -qx '::wait:/usr/sbin/axp-off --short-press' "$HERE/rootfs/overlay/etc/inittab" \
	|| fail "inittab must set the 128 ms power button threshold before frontend startup"
grep -qx '::respawn:/usr/sbin/baseos-init frontend' "$HERE/rootfs/overlay/etc/inittab" \
	|| fail "inittab does not invoke baseos-init frontend"

# 2. baseos-wifi-init is executable, valid POSIX sh, and loads BT before WiFi.
[ -x "$HERE/rootfs/overlay/usr/sbin/baseos-wifi-init" ] \
	|| fail "rootfs/overlay/usr/sbin/baseos-wifi-init is not executable"
sh -n "$HERE/rootfs/overlay/usr/sbin/baseos-wifi-init" \
	|| fail "rootfs/overlay/usr/sbin/baseos-wifi-init failed syntax check"
bt_line="$(grep -n 'rtl_btlpm.ko' "$HERE/rootfs/overlay/usr/sbin/baseos-wifi-init" | head -1 | cut -d: -f1)"
wifi_line="$(grep -n '8821cs.ko' "$HERE/rootfs/overlay/usr/sbin/baseos-wifi-init" | head -1 | cut -d: -f1)"
[ -n "$bt_line" ] && [ -n "$wifi_line" ] && [ "$bt_line" -lt "$wifi_line" ] \
	|| fail "baseos-wifi-init does not load rtl_btlpm.ko ahead of 8821cs.ko"

# 3. Critical safety invariants in rootfs/src/baseos-init.c (+ init/*.h):
#    - UTC hwclock (-u -s)
#    - /dev/input non-zero mtime via utimensat
#    - read-only /usr/lib squashfs mount with MS_RDONLY | MS_NODEV | MS_NOSUID
#    - native-health --accept joined before baseos-update and background services
#    - non-normal frontend flows delegated to /usr/sbin/frontend-session
INIT_C="$HERE/rootfs/src/baseos-init.c"
grep -q '"/sbin/hwclock", "-u", "-s"' "$INIT_C" \
	|| fail "baseos-init.c missing UTC hwclock -u -s"
grep -q 'utimensat(AT_FDCWD, "/dev/input"' "$INIT_C" \
	|| fail "baseos-init.c missing /dev/input mtime fix"
grep -q 'mount(loop_path, "/usr/lib", "squashfs", MS_RDONLY | MS_NODEV | MS_NOSUID' \
	"$HERE/rootfs/src/init/mount.h" \
	|| fail "init/mount.h missing read-only squashfs mount for /usr/lib"
grep -q '"/usr/sbin/frontend-session"' "$HERE/rootfs/src/init/frontend.h" \
	|| fail "init/frontend.h missing fallback to /usr/sbin/frontend-session"

join_line="$(grep -n 'accept_native_boot_finish(health_pid, health_rd);' "$INIT_C" | head -1 | cut -d: -f1)"
expand_line="$(grep -n 'maybe_expand_storage();' "$INIT_C" | tail -1 | cut -d: -f1)"
mount_line="$(grep -n 'mount_frontend_card(&tf1_on_sdcard' "$INIT_C" | head -1 | cut -d: -f1)"
upd_line="$(grep -n '"/usr/sbin/baseos-update", "boot-check"' "$INIT_C" | head -1 | cut -d: -f1)"
apply_line="$(grep -n '"/usr/sbin/baseos-update", "apply"' "$INIT_C" | head -1 | cut -d: -f1)"
bg_line="$(grep -n 'spawn_background_services(' "$INIT_C" | tail -1 | cut -d: -f1)"
[ -n "$join_line" ] && [ -n "$expand_line" ] && [ -n "$mount_line" ] \
	&& [ -n "$upd_line" ] && [ -n "$apply_line" ] && [ -n "$bg_line" ] \
	&& [ "$join_line" -lt "$expand_line" ] \
	&& [ "$join_line" -lt "$mount_line" ] \
	&& [ "$join_line" -lt "$upd_line" ] \
	&& [ "$join_line" -lt "$apply_line" ] \
	&& [ "$join_line" -lt "$bg_line" ] \
	|| fail "native-health join ($join_line) must precede expand ($expand_line), card mount ($mount_line), updater ($upd_line/$apply_line), and background services ($bg_line)"

select_line="$(grep -n 'ewub_select(' "$INIT_C" | head -1 | cut -d: -f1)"
[ "$(grep -c 'ewub_select(' "$INIT_C")" -eq 1 ] \
	&& [ "$join_line" -lt "$select_line" ] \
	&& [ "$upd_line" -lt "$select_line" ] \
	&& [ "$select_line" -lt "$mount_line" ] \
	|| fail "ewub_select ($select_line) must follow the native-health join ($join_line) and boot-check ($upd_line), and precede the card mount ($mount_line)"
awk '/^    if \(!usb_storage_mode\) \{$/ { inside = 1 }
	/^    \}$/ { inside = 0 }
	/ewub_select\(/ { found = inside }
	END { exit !found }' "$INIT_C" \
	|| fail "ewub_select must run only outside USB storage mode"

# 4. build-image.sh passes POSIX sh syntax check.
sh -n "$HERE/build/scripts/build-image.sh" || fail "build-image.sh failed syntax check"

# 5. usr-lib.sort uses valid relative paths and positive priorities (higher packs first).
SORT_FILE="$HERE/build/manifest/usr-lib.sort"
[ -s "$SORT_FILE" ] || fail "missing build/manifest/usr-lib.sort"
count=0
while read -r rel prio extra; do
	case "$rel" in ''|'#'*) continue ;; esac
	case "$rel" in /*) fail "usr-lib.sort entry must be relative: $rel" ;; esac
	case "$prio" in *[!0-9]*|''|0) fail "usr-lib.sort priority must be positive for $rel: $prio" ;; esac
	[ -z "${extra:-}" ] || fail "usr-lib.sort unexpected trailing token for $rel: $extra"
	count=$((count + 1))
done < "$SORT_FILE"
[ "$count" -ge 15 ] || fail "usr-lib.sort has too few entries ($count)"

# 5. Built static aarch64 binary (when present) matches contract.
if [ -x "$HERE/work/tools/baseos-init" ]; then
	file "$HERE/work/tools/baseos-init" | grep -q "statically linked" \
		|| fail "work/tools/baseos-init is not statically linked"
	file "$HERE/work/tools/baseos-init" | grep -qi "aarch64" \
		|| fail "work/tools/baseos-init is not aarch64"
fi

echo "baseos-init tests passed ($count usr-lib.sort entries verified)"
