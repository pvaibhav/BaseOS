#!/bin/sh
set -eu

HERE="$(cd "$(dirname "$0")/.." && pwd)"
SCRIPT="$HERE/rootfs/overlay/usr/sbin/usb-gadget-adb"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
: > "$TMP/mounts-empty"
export BASEOS_GADGET_LOCK="$TMP/lock"

# Build a fake /sys tree: one UDC and an (empty) configfs usb_gadget dir. On
# macOS these are all just ordinary files/dirs, so the script's mkdir/echo
# against them work with no root and no Linux. Note the script deliberately does
# NOT touch usbc0/otg_role (writing it wedges the real vendor kernel), so the
# fake tree needs no role-manager node.
build_tree() {
	root="$1"
	mkdir -p "$root/class/udc/5100000.udc-controller" \
	         "$root/kernel/config/usb_gadget"
}

run_gadget() {
	sys="$1"
	shift
	BASEOS_SYS_ROOT="$sys" \
	BASEOS_FFS_DIR="$TMP/ffs" \
		sh "$SCRIPT" "$@"
}

run_storage_gadget() {
	sys="$1"
	backing="$2"
	disable_adb="${3:-}"
	mounts="${4:-$TMP/mounts-empty}"
	BASEOS_SYS_ROOT="$sys" \
	BASEOS_FFS_DIR="$TMP/ffs" \
	BASEOS_STORAGE_DEVICE="$backing" \
	BASEOS_DISABLE_ADB="$disable_adb" \
	BASEOS_PROC_MOUNTS="$mounts" \
		sh "$SCRIPT" setup
}

# --- Happy path (setup) ---------------------------------------------------
# No action arg defaults to setup, so the existing invocation still exercises
# the compose+bind path.
build_tree "$TMP/sys"
run_gadget "$TMP/sys"

G="$TMP/sys/kernel/config/usb_gadget/g1"

# Gadget attributes.
[ "$(cat "$G/idVendor")" = "0x18d1" ]
[ "$(cat "$G/idProduct")" = "0x4e42" ]
[ -s "$G/strings/0x409/serialnumber" ]
[ -s "$G/strings/0x409/manufacturer" ]
[ -s "$G/strings/0x409/product" ]
[ -d "$G/configs/c.1" ]
[ -d "$G/functions/ffs.adb" ]
[ -L "$G/configs/c.1/ffs.adb" ]

# Bound to the fake UDC.
[ "$(cat "$G/UDC")" = "5100000.udc-controller" ]

# --- Idempotent second run is a no-op -------------------------------------
# A bound gadget must be left untouched. Stamp a marker, re-run, confirm the
# gadget tree is byte-for-byte identical and the marker survives.
echo marker > "$G/strings/0x409/product"
before="$(find "$G" | sort; cat "$G/strings/0x409/product")"
run_gadget "$TMP/sys"
after="$(find "$G" | sort; cat "$G/strings/0x409/product")"
[ "$before" = "$after" ] || { echo "second run mutated the gadget" >&2; exit 1; }

# --- No UDC present exits 0 quickly ---------------------------------------
# An empty /sys (no udc, no configfs) must be a silent no-op.
mkdir -p "$TMP/sys2/class/udc"
run_gadget "$TMP/sys2"
[ ! -d "$TMP/sys2/kernel/config/usb_gadget/g1" ] \
	|| { echo "gadget composed with no UDC present" >&2; exit 1; }

# --- Mass storage disables adb (single-function gadget) -------------------
# rcS supplies an already-unmounted block device in production. The fake-tree
# test uses an ordinary file and verifies that storage mode composes only
# mass_storage.usb0 (no composite ffs.adb) even when adb is not opted out.
build_tree "$TMP/sys4"
: > "$TMP/card.img"
run_storage_gadget "$TMP/sys4" "$TMP/card.img"
G4="$TMP/sys4/kernel/config/usb_gadget/g1"
[ ! -e "$G4/functions/ffs.adb" ]
[ ! -e "$G4/configs/c.1/ffs.adb" ]
[ -L "$G4/configs/c.1/mass_storage.usb0" ]
[ "$(cat "$G4/functions/mass_storage.usb0/lun.0/file")" = "$TMP/card.img" ]
[ "$(cat "$G4/functions/mass_storage.usb0/lun.0/removable")" = 1 ]
[ "$(cat "$G4/configs/c.1/strings/0x409/configuration")" = "usb storage" ]
[ "$(cat "$G4/UDC")" = "5100000.udc-controller" ]

# /data/no-adb disables only adb, not an explicitly selected storage mode.
build_tree "$TMP/sys5"
: > "$TMP/card2.img"
run_storage_gadget "$TMP/sys5" "$TMP/card2.img" 1
G5="$TMP/sys5/kernel/config/usb_gadget/g1"
[ ! -e "$G5/configs/c.1/ffs.adb" ]
[ -L "$G5/configs/c.1/mass_storage.usb0" ]
[ "$(cat "$G5/configs/c.1/strings/0x409/configuration")" = "usb storage" ]
[ "$(cat "$G5/UDC")" = "5100000.udc-controller" ]

# With adb disabled, an invalid storage backing must compose nothing.
build_tree "$TMP/sys6"
run_storage_gadget "$TMP/sys6" "$TMP/missing.img" 1
[ ! -d "$TMP/sys6/kernel/config/usb_gadget/g1" ] \
	|| { echo "gadget composed with no enabled valid function" >&2; exit 1; }

# Defence in depth: a whole disk is invalid while any child partition remains
# mounted. adb may still compose, but the mass-storage function must not.
build_tree "$TMP/sys7"
: > "$TMP/card3.img"
printf '%sp1 %s/card vfat rw 0 0\n' "$TMP/card3.img" "$TMP" > "$TMP/mounts"
run_storage_gadget "$TMP/sys7" "$TMP/card3.img" "" "$TMP/mounts"
G7="$TMP/sys7/kernel/config/usb_gadget/g1"
[ -L "$G7/configs/c.1/ffs.adb" ]
[ ! -e "$G7/configs/c.1/mass_storage.usb0" ]
[ "$(cat "$G7/configs/c.1/strings/0x409/configuration")" = "adb" ]

# An unreadable mount table also rejects storage while preserving ordinary adb.
build_tree "$TMP/sys8"
: > "$TMP/card4.img"
run_storage_gadget "$TMP/sys8" "$TMP/card4.img" "" "$TMP/no-such-mounts"
G8="$TMP/sys8/kernel/config/usb_gadget/g1"
[ -L "$G8/configs/c.1/ffs.adb" ]
[ ! -e "$G8/configs/c.1/mass_storage.usb0" ]
[ "$(cat "$G8/configs/c.1/strings/0x409/configuration")" = "adb" ]

fail() { echo "FAIL: $*" >&2; exit 1; }

bound() { [ "$(cat "$1/kernel/config/usb_gadget/g1/UDC" 2>/dev/null)" = "5100000.udc-controller" ]; }

build_tree "$TMP/sys9"
BASEOS_GADGET_LOCK="$TMP/missing/lock" run_gadget "$TMP/sys9" 2> "$TMP/errors"
bound "$TMP/sys9" || fail "no gadget without a lock file"
[ ! -s "$TMP/errors" ] || fail "a missing lock directory printed an error"

if command -v flock >/dev/null 2>&1; then
	mkdir "$TMP/bin" "$TMP/fast"
	real_mkdir="$(command -v mkdir)"
	cat > "$TMP/bin/mkdir" <<-STUB
		#!/bin/sh
		echo "\$*" >> "$TMP/mkdirs"
		exec "$real_mkdir" "\$@"
	STUB
	cat > "$TMP/bin/pidof" <<-STUB
		#!/bin/sh
		[ -e "$TMP/ewdbd-running" ]
	STUB
	cat > "$TMP/bin/ewdbd" <<-STUB
		#!/bin/sh
		echo started >> "$TMP/ewdbd-starts"
		sleep 1
		: > "$TMP/ewdbd-running"
		: > "$TMP/ffs-overlap/ep1"
		while [ ! -e "$TMP/ewdbd-stop" ]; do sleep 0.1; done
	STUB
	printf '#!/bin/sh\n' > "$TMP/fast/sleep"
	chmod 755 "$TMP"/bin/* "$TMP/fast/sleep"

	build_tree "$TMP/sys10"
	overlapping_run() {
		PATH="$TMP/bin:$PATH" BASEOS_SYS_ROOT="$TMP/sys10" BASEOS_FFS_DIR="$TMP/ffs-overlap" \
			BASEOS_EWDBD="$TMP/bin/ewdbd" sh "$SCRIPT" setup
	}
	overlapping_run &
	first=$!
	overlapping_run &
	second=$!
	wait "$first" || fail "the first overlapping run failed"
	wait "$second" || fail "the second overlapping run failed"
	bound "$TMP/sys10" || fail "overlapping runs left no bound gadget"
	[ "$(wc -l < "$TMP/ewdbd-starts")" -eq 1 ] || fail "overlapping runs started more than one ewdbd"
	[ "$(grep -c '/usb_gadget/g1$' "$TMP/mkdirs")" -eq 1 ] || fail "both overlapping runs composed the gadget"
	flock -n "$TMP/lock" true || fail "ewdbd kept the lock"
	: > "$TMP/ewdbd-stop"

	build_tree "$TMP/sys11"
	flock "$TMP/lock" sh -c ': > "$1"; exec sleep 60' sh "$TMP/lock-held" &
	holder=$!
	n=0
	while [ ! -e "$TMP/lock-held" ] && [ "$n" -lt 100 ]; do
		sleep 0.1
		n=$((n + 1))
	done
	! flock -n "$TMP/lock" true || fail "the lock is not held"
	PATH="$TMP/fast:$PATH" run_gadget "$TMP/sys11"
	bound "$TMP/sys11" || fail "a stuck run prevented a later one"
	kill "$holder" 2>/dev/null || :
fi

echo "usb-gadget-adb tests passed"
