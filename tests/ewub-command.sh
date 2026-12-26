#!/bin/sh
set -eu

work=/tmp/ewub-command
stubs="$work/stubs"
sectors=16777216
cid=1b534d4542315154301234567890abcd
three='tf2_frontends=One:1G, Two:2G, Three:rest'
mkdir -p "$stubs"

freetype="$(pkg-config --cflags freetype2)"
libs="$(pkg-config --static --libs freetype2)"
build() {
	out="$1"
	shift
	gcc -std=c11 -static -O2 -Wall -Wextra -Werror -Wno-unused-function -I/src "$@" $freetype \
		-o "$out" /src/ewub.c $libs
}
build "$work/ewub-test" -DEWUB_TEST
build "$work/ewub"

cat > "$stubs/baseos-splash" <<'STUB'
#!/bin/sh
name="${0##*/}"
echo "$name $*" >> "$CASE/calls"
times="$(grep -c "^$name " "$CASE/calls")"
status=0
case "$name" in
	mkfs.vfat)
		if /tmp/ewub-command/ewub-test marked; then echo "MARKED EARLY" >> "$CASE/calls"; fi
		[ "$times" != "${FAIL_MKFS:-}" ] || status=1
		;;
esac
[ "$name $times" != "${HOOK_AT:-mkfs.vfat 3}" ] || eval "${HOOK:-}"
exit "$status"
STUB
chmod 755 "$stubs/baseos-splash"
for name in mkfs.vfat mount umount; do ln -s baseos-splash "$stubs/$name"; done
export PATH="$stubs:$PATH"

[ ! -e /dev/fb0 ] && [ ! -e /dev/input ] || { echo "FAIL: this container has a screen or inputs" >&2; exit 1; }

fail() { echo "FAIL: $*" >&2; return 1; }

ewub() { "$work/ewub-test" "$@"; }

new_card() {
	mkdir -p "$CASE/sys/mmcblk1/device" "$CASE/sys/mmcblk1p1" "$CASE/data"
	truncate -s $((sectors * 512)) "$CASE/card.img"
	dd if=/dev/urandom of="$CASE/card.img" bs=64k count=1 conv=notrunc 2>/dev/null
	dd if=/dev/urandom of="$CASE/card.img" bs=64k count=1 seek=$((sectors / 128 - 1)) conv=notrunc 2>/dev/null
	touch "$CASE/card.p1" "$CASE/card.p2" "$CASE/card.p3" "$CASE/calls" "$CASE/log"
	echo "$sectors" > "$CASE/sys/mmcblk1/size"
	echo "$cid" > "$CASE/sys/mmcblk1/device/cid"
	echo 179:32 > "$CASE/sys/mmcblk1/dev"
	echo 179:33 > "$CASE/sys/mmcblk1p1/dev"
	echo '/dev/mmcblk0p7 /mnt/system vfat ro 0 0' > "$CASE/mounts"
	echo ' gpio-5   (                    |GPIO Key select     ) in  hi    ' > "$CASE/gpio"
	echo "$three" > "$CASE/conf"
	export EWUB_TEST_DISK="$CASE/card.img" EWUB_TEST_NODES="$CASE/card.p" \
		EWUB_TEST_BLOCK="$CASE/sys/mmcblk1" EWUB_TEST_MOUNTS="$CASE/mounts" \
		EWUB_TEST_GPIO="$CASE/gpio" EWUB_TEST_TRIAL="$CASE/trial" EWUB_TEST_LOG="$CASE/log" \
		EWUB_TEST_DATA="$CASE/data" EWUB_TEST_RUN="$CASE/run"
}

marked_card() {
	new_card
	ewub setup "$CASE/conf" || fail "setup failed"
	ewub marked || fail "the card was not marked"
	rm -rf "$CASE/run"
	: > "$CASE/calls"
	: > "$CASE/log"
}

fingerprint() {
	stat -c '%s %b %y' "$CASE/card.img"
	dd if="$CASE/card.img" bs=1M count=1 2>/dev/null | sha256sum
	dd if="$CASE/card.img" bs=1M skip=$((sectors / 2048 - 1)) 2>/dev/null | sha256sum
}

exits() {
	expected="$1"
	shift
	status=0
	ewub "$@" > "$CASE/out" 2>&1 || status=$?
	[ "$status" = "$expected" ] || fail "ewub $* exited $status, expected $expected"
	[ ! -s "$CASE/out" ] || fail "ewub $* printed something"
}

boots_unchanged() {
	fingerprint > "$CASE/before"
	exits "$1" boot "$CASE/conf"
	fingerprint > "$CASE/after"
	cmp "$CASE/before" "$CASE/after" || fail "the card was changed"
	! grep -Ev '^baseos-splash ' "$CASE/calls" || fail "a card command ran"
}

unmarked() { exits 1 marked; }

published() { [ "$(cat "$CASE/run/partition")" = "$CASE/card.p$1 $cid" ] || fail "partition $1 was not published"; }

unpublished() { [ ! -e "$CASE/run/partition" ] || fail "a partition was published"; }

logged() { grep -q "^[0-9]*\.[0-9][0-9] ewub: .*$1" "$CASE/log" || fail "not logged: $1"; }

not_logged() { ! grep -q "$1" "$CASE/log" || fail "logged: $1"; }

no_screen_shown() {
	[ ! -s "$CASE/calls" ] || fail "something was shown"
	[ ! -e "$CASE/run/seconds" ] || fail "seconds was written without a screen"
}

failure_pill() {
	tail -n 2 "$CASE/calls" > "$CASE/last-calls"
	printf '%s\n' 'baseos-splash --important -1 TF2 SETUP FAILED: SEE BASEOS-BOOT.LOG' \
		'baseos-splash --charger-boot' | cmp - "$CASE/last-calls" || fail "no failure pill"
}

refuses_setup() {
	fingerprint > "$CASE/before"
	exits 1 setup "$CASE/conf"
	fingerprint > "$CASE/after"
	cmp "$CASE/before" "$CASE/after" || fail "the card was changed"
	! grep -Ev '^baseos-splash ' "$CASE/calls" || fail "a card command ran"
	failure_pill
	unpublished
}

case_setup_success() {
	new_card
	exits 0 setup "$CASE/conf"
	i=0
	for name in One Two Three; do
		i=$((i + 1))
		echo "baseos-splash --important -1 FORMATTING $(echo "$name" | tr a-z A-Z)"
		echo "mkfs.vfat -F 32 -n $name $CASE/card.p$i"
	done > "$CASE/expected"
	echo 'baseos-splash --charger-boot' >> "$CASE/expected"
	diff "$CASE/expected" "$CASE/calls" || fail "wrong calls"
	exits 0 marked
	unpublished
	fingerprint > "$CASE/before"
	exits 0 boot "$CASE/conf"
	fingerprint | cmp - "$CASE/before" || fail "a finished card was changed at boot"
	published 1
}

case_setup_second_format_fails() {
	new_card
	export FAIL_MKFS=2
	exits 1 setup "$CASE/conf"
	unmarked
	unpublished
	[ "$(grep -c '^mkfs.vfat ' "$CASE/calls")" = 2 ] || fail "formatting went on after a failure"
	failure_pill
	logged 'setup failed: format Two'
}

case_setup_over_marked_card_fails() {
	marked_card
	export FAIL_MKFS=1
	echo 'tf2_frontends=Other:rest' > "$CASE/conf"
	exits 1 setup "$CASE/conf"
	unmarked
}

case_setup_card_in_use() {
	new_card
	echo "$CASE/card.imgp2 /mnt/x vfat rw 0 0" >> "$CASE/mounts"
	refuses_setup
	logged 'the card is mounted'
}

case_setup_mounts_unreadable() {
	new_card
	rm "$CASE/mounts"
	refuses_setup
}

case_setup_root_on_partition() {
	new_card
	mountpoint -d / > "$CASE/sys/mmcblk1p1/dev"
	refuses_setup
	logged 'the card may hold the running system'
}

case_setup_root_on_disk() {
	new_card
	mountpoint -d / > "$CASE/sys/mmcblk1/dev"
	refuses_setup
}

case_setup_device_numbers_missing() {
	new_card
	rm "$CASE/sys/mmcblk1/dev" "$CASE/sys/mmcblk1p1/dev"
	refuses_setup
}

case_setup_last_node_wait_fails() {
	new_card
	export HOOK='rm "$CASE/card.p3"'
	exits 1 setup "$CASE/conf"
	unmarked
	failure_pill
	logged 'setup failed: wait for the partitions'
}

case_setup_last_write_fails() {
	new_card
	export HOOK='mv "$CASE/card.img" "$CASE/gone.img"'
	exits 1 setup "$CASE/conf"
	mv "$CASE/gone.img" "$CASE/card.img"
	unmarked
	failure_pill
	logged 'setup failed: open the card'
}

swapped_during_setup() {
	new_card
	export HOOK_AT="$1"
	export HOOK='echo ffff > "$CASE/sys/mmcblk1/device/cid"; stat -c "%b %y" "$CASE/card.img" > "$CASE/at-swap"'
	exits 1 setup "$CASE/conf"
	stat -c '%b %y' "$CASE/card.img" | cmp - "$CASE/at-swap" || fail "the swapped card was written"
	[ "$(grep '^[mu]' "$CASE/calls" | tail -n 1 | cut -d ' ' -f 1)" = "$2" ] || fail "the swapped card was used"
	[ "$(grep -c '^mkfs.vfat ' "$CASE/calls")" = "$3" ] || fail "wrong number of formats"
	logged 'the card was changed'
	failure_pill
	unpublished
}

case_setup_swapped_at_second_pill() { swapped_during_setup 'baseos-splash 2' mkfs.vfat 1; }

case_setup_swapped_after_second_format() { swapped_during_setup 'mkfs.vfat 2' mkfs.vfat 2; }

case_setup_swapped_after_first_format() { swapped_during_setup 'mkfs.vfat 1' mkfs.vfat 1; }

case_setup_swapped_after_last_format() { swapped_during_setup 'mkfs.vfat 3' mkfs.vfat 3; }

case_boot_last() {
	marked_card
	echo Two > "$CASE/data/last"
	boots_unchanged 0
	published 2
	no_screen_shown
	not_logged 'no screen shown'
}

case_boot_last_missing() {
	marked_card
	boots_unchanged 0
	published 1
	[ "$(cat "$CASE/data/last")" = One ] || fail "the started name was not remembered"
	no_screen_shown
	logged 'no screen shown'
}

case_boot_last_unknown() {
	marked_card
	echo Gone > "$CASE/data/last"
	boots_unchanged 0
	published 1
}

case_boot_select_held() {
	marked_card
	echo Three > "$CASE/data/last"
	echo ' gpio-5   (                    |GPIO Key select     ) in  lo    ' > "$CASE/gpio"
	boots_unchanged 0
	published 3
	no_screen_shown
	logged 'no screen shown'
}

case_boot_config_differs() {
	marked_card
	echo Two > "$CASE/data/last"
	echo 'tf2_frontends=One:1G, Two:rest' > "$CASE/conf"
	boots_unchanged 0
	published 2
	no_screen_shown
	logged 'no screen shown'
	[ ! -e "$CASE/data/skip" ] || fail "a skip was remembered"
}

case_boot_unmarked() {
	new_card
	boots_unchanged 0
	unpublished
	no_screen_shown
	logged 'no screen shown'
	[ ! -e "$CASE/data/skip" ] || fail "a skip was remembered"
	[ ! -e "$CASE/data/last" ] || fail "a frontend was remembered"
}

case_boot_no_line() {
	marked_card
	echo 'hostname=x' > "$CASE/conf"
	echo Two > "$CASE/data/last"
	boots_unchanged 0
	published 2
}

case_boot_no_config_file() {
	marked_card
	rm "$CASE/conf"
	echo Two > "$CASE/data/last"
	boots_unchanged 0
	published 2
}

config_pill() {
	printf '%s\n' "baseos-splash --important -1 $1" \
		'baseos-splash --charger-boot' | cmp - "$CASE/calls" || fail "no config pill"
	awk '{ exit !($1 >= 3 && $1 < 10) }' "$CASE/run/seconds" || fail "wrong seconds"
}

case_boot_invalid_config() {
	marked_card
	echo Two > "$CASE/data/last"
	echo 'tf2_frontends=One:1G, one:1G' > "$CASE/conf"
	boots_unchanged 0
	config_pill 'TF2_FRONTENDS IN BASEOS.CONF IS MALFORMED'
	published 2
	logged 'names must be unique'
}

case_boot_too_big() {
	new_card
	echo 'tf2_frontends=One:64G' > "$CASE/conf"
	boots_unchanged 0
	config_pill 'FRONTENDS DO NOT FIT ON TF2'
	unpublished
	logged 'do not fit'
}

case_boot_invalid_config_on_trial() {
	marked_card
	touch "$CASE/trial"
	echo 'tf2_frontends=bad' > "$CASE/conf"
	boots_unchanged 0
	published 1
	no_screen_shown
	logged 'each entry needs name:size'
	not_logged 'no screen shown'
}

case_boot_stale_files() {
	new_card
	echo 'hostname=x' > "$CASE/conf"
	mkdir "$CASE/run"
	echo "$CASE/card.p2 $cid" > "$CASE/run/partition"
	echo 9.00 > "$CASE/run/seconds"
	boots_unchanged 0
	unpublished
	no_screen_shown
}

case_boot_unreadable_cid() {
	marked_card
	rm "$CASE/sys/mmcblk1/device/cid"
	mkdir "$CASE/run"
	echo stale > "$CASE/run/partition"
	boots_unchanged 1
	unpublished
	logged 'cannot read the size and CID'
	echo '1b53 4d45' > "$CASE/sys/mmcblk1/device/cid"
	boots_unchanged 1
	unpublished
	echo > "$CASE/sys/mmcblk1/device/cid"
	boots_unchanged 1
	unpublished
}

case_boot_unreadable_size() {
	marked_card
	rm "$CASE/sys/mmcblk1/size"
	boots_unchanged 1
	unpublished
}

case_boot_unreadable_table() {
	marked_card
	truncate -s 16384 "$CASE/card.img"
	exits 1 boot "$CASE/conf"
	unpublished
	logged 'cannot read TF2'
	rm "$CASE/card.img"
	exits 1 boot "$CASE/conf"
	unpublished
}

case_boot_damaged_table() {
	marked_card
	printf X | dd of="$CASE/card.img" bs=1 seek=$((512 + 40)) conv=notrunc 2>/dev/null
	echo 'hostname=x' > "$CASE/conf"
	boots_unchanged 0
	unpublished
	no_screen_shown
}

case_boot_stale_marker() {
	marked_card
	dd if=/dev/zero of="$CASE/card.img" bs=512 count=1 conv=notrunc 2>/dev/null
	echo 'hostname=x' > "$CASE/conf"
	exits 1 marked
	boots_unchanged 0
	unpublished
}

case_boot_cannot_publish() {
	marked_card
	mkdir -p "$CASE/run/partition.tmp"
	boots_unchanged 1
	unpublished
	logged 'cannot publish'
}

case_marked() {
	new_card
	exits 1 marked
	ewub setup "$CASE/conf"
	exits 0 marked
	rm "$CASE/sys/mmcblk1/device/cid"
	exits 0 marked
	printf X | dd of="$CASE/card.img" bs=1 seek=$((512 + 40)) conv=notrunc 2>/dev/null
	exits 1 marked
	cp "$CASE/sys/mmcblk1/size" "$CASE/size"
	rm "$CASE/sys/mmcblk1/size"
	exits 2 marked
	mv "$CASE/size" "$CASE/sys/mmcblk1/size"
	exits 1 marked
	truncate -s 16384 "$CASE/card.img"
	exits 2 marked
	rm "$CASE/card.img"
	exits 2 marked
	rm -r "$CASE/sys/mmcblk1"
	exits 2 marked
}

case_shipped_binary() {
	marked_card
	shipped="$work/ewub"
	fingerprint > "$CASE/before"

	status=0
	"$shipped" setup "$CASE/conf" 2> "$CASE/usage" || status=$?
	[ "$status" = 2 ] || fail "the shipped binary has a setup command"
	grep -q '^usage: ' "$CASE/usage" || fail "no usage message"

	exits 0 marked
	status=0
	"$shipped" marked || status=$?
	[ "$status" = 2 ] || fail "the shipped binary used the test card"

	mkdir -p "$CASE/run" /run/ewub
	echo test > "$CASE/run/partition"
	echo stale > /run/ewub/partition
	status=0
	"$shipped" boot "$CASE/conf" || status=$?
	[ "$status" = 1 ] || fail "the shipped binary found a card"
	[ "$(cat "$CASE/run/partition")" = test ] || fail "the shipped binary used the test run directory"
	[ ! -e /run/ewub/partition ] || fail "the shipped binary did not use /run/ewub"
	[ ! -s "$CASE/calls" ] && [ ! -s "$CASE/log" ] || fail "the shipped binary used a test path"
	fingerprint | cmp - "$CASE/before" || fail "the shipped binary changed the test card"
}

cases="$(sed -n 's/^\(case_[a-z_]*\)() {.*/\1/p' "$0")"
pids=
for name in $cases; do
	(
		export CASE="$work/$name"
		mkdir "$CASE"
		set -e
		"$name"
		! grep 'MARKED EARLY' "$CASE/calls"
	) > "$work/$name.txt" 2>&1 &
	pids="$pids $name:$!"
done
failed=0
for entry in $pids; do
	name="${entry%%:*}"
	if ! wait "${entry##*:}"; then
		failed=1
		echo "FAIL: $name" >&2
		for file in "$work/$name.txt" "$work/$name/calls" "$work/$name/log"; do
			[ ! -s "$file" ] || sed "s|^|  ${file##*/}: |" "$file" >&2
		done
	fi
done
[ "$failed" = 0 ]
echo "ewub command tests passed: $(echo "$cases" | wc -l) cases"
