#!/bin/sh
set -eu

HERE="$(cd "$(dirname "$0")/.." && pwd)"
. "$HERE/build/tools/docker-platform.sh"

container_image="$(baseos_image regression)"
docker run --rm -i --network=none --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
  --tmpfs /mnt/sdcard -v "$HERE":/repo:ro "$container_image" sh -eu <<'TEST'
gcc -static -Os -Wall -Wextra -Werror -Wno-unused-function -I/repo/rootfs/src \
	-o /tmp/init /repo/tests/ewub-boot-test.c

fail() { echo "FAIL: $*" >&2; exit 1; }
same() {
	[ "$2" = "$3" ] || { printf 'FAIL: %s\nexpected:\n%s\ngot:\n%s\n' "$1" "$2" "$3" >&2; exit 1; }
}
lines() { printf '%s\n' "$@"; }
events() { cat /tmp/events; }

P7=/dev/mmcblk0p7
P1=/dev/mmcblk1p1
P2=/dev/mmcblk1p2
SECTOR_TEXT='an unmountable card whose first sector is not blank at all, nor exFAT'

cat > /usr/sbin/fsck.fat <<'EOF'
#!/bin/sh
echo "fsck $*" >> /tmp/events
EOF
cat > /usr/sbin/baseos-config <<'EOF'
#!/bin/sh
echo "config $1" >> /tmp/events
EOF
cat > /usr/sbin/baseos-update <<'EOF'
#!/bin/sh
echo "update $*" >> /tmp/events
[ ! -e /tmp/update-fails ] || { rm /tmp/update-fails; exit 1; }
EOF
chmod 755 /usr/sbin/fsck.fat /usr/sbin/baseos-config /usr/sbin/baseos-update

reset() {
	rm -rf /run/ewub /data /mnt/system /mnt/sdcard/* /mnt/sdcard/.system /dev/mmcblk* \
		/run/boot-header-logged /run/boot-frontend-exec /run/boot-clock-handoff \
		/usr/sbin/ewub /tmp/baseos-boot.log
	mkdir -p /data /mnt/system
	: > /tmp/events
	echo 1234abcd > /tmp/tf2-cid
	echo 'mdns=true' > /tmp/plain.conf
	echo 'tf2_frontends=NextUI:1G, Slot:1G' > /tmp/frontends.conf
}
ewub_does() {
	{ printf '#!/bin/sh\necho "ewub $*" >> /tmp/events\nmkdir -p /run/ewub\n'; cat; } > /usr/sbin/ewub
	chmod 755 /usr/sbin/ewub
}
card() { /tmp/init card /dev/mmcblk1 "$1"; }
overwrite() { printf "$2" | dd of=/dev/mmcblk1 bs=1 seek="$1" conv=notrunc 2>/dev/null; }
select_is() {
	name=$1 conf=$2 want=$3
	same "$name" "$want" "$(TRACE_FORK=1 /tmp/init select "$conf")"
	case "$want" in
		blocked) [ -e /run/ewub/blocked ] || fail "$name: /run/ewub/blocked is missing" ;;
		*) [ ! -e /run/ewub/blocked ] || fail "$name: /run/ewub/blocked exists" ;;
	esac
}

printf 'root:*::0:::::\n' > /tmp/shadow
counts() {
	want=$1
	[ "$want" = 0 ] || want=1
	same "conf_has_frontends and ewub: $2" "$want $want" "$(/tmp/init conf /tmp/lines)"
	sed 's/tf2_frontends/mdns/g; s/TF2_FRONTENDS/MDNS/g' /tmp/lines > /tmp/mdns
	BASEOS_RUN_ROOT=/tmp/config BASEOS_HOSTNAME_BIN=/bin/true BASEOS_SHADOW_DEFAULT=/tmp/shadow \
		sh /repo/rootfs/overlay/usr/sbin/baseos-config /tmp/mdns
	value=true
	[ "$want" = 0 ] || value=false
	grep -qx "mdns=$value" /tmp/config/baseos.conf || fail "baseos-config disagrees: $2"
}
while IFS='|' read -r want text; do
	printf "$text" > /tmp/lines
	counts "$want" "$text"
done <<'EOF'
1|tf2_frontends=false\n
1|tf2_frontends=false
1|tf2_frontends=false\r\n
1|tf2_frontends\r=false\r\n
1|  tf2_frontends \t =  false\n
1|\ttf2_frontends=false\n
1|mode=x\n\nhostname=a\ntf2_frontends=false\n
1|# tf2_frontends=true\ntf2_frontends=false\n
1|tf2_frontends2=true\ntf2_frontends=false # note\n
0|# tf2_frontends=false\n
0|#tf2_frontends=false\n
0|  # tf2_frontends=false\n
0|tf2_frontends2=false\n
0|mytf2_frontends=false\n
0|tf2_frontend=false\n
0|frontends=false\n
0|TF2_FRONTENDS=false\n
0|tf2_front ends=false\n
0|tf2_frontends\n
0|tf2_frontends # note=false\n
0|hostname=tf2_frontends=false\n
0|=false\n
1|\357\273\277tf2_frontends=false\n
1|\357\273\277 tf2_frontends = false\r\n
0|\357\273\277# tf2_frontends=false\n
0|\357\273\277\357\273\277tf2_frontends=false\n
0|x=1\n\357\273\277tf2_frontends=false\n
0|
EOF
for pad in 254 255 256 4095 4096; do
	{ head -c "$pad" /dev/zero | tr '\0' a; echo 'tf2_frontends=false'; } > /tmp/lines
	counts 0 "key after $pad characters"
	{ printf 'x='; head -c "$pad" /dev/zero | tr '\0' a; printf '\ntf2_frontends=false'; } > /tmp/lines
	counts 1 "line after one of $pad characters"
done
same 'missing conf' '0 0' "$(/tmp/init conf /tmp/absent)"
same 'directory as conf' '0 0' "$(/tmp/init conf /tmp)"
echo 'ok: conf_has_frontends, ewub and baseos-config count the same lines'

for kind in unmarked blank no-signature ordinary-mbr no-mbr no-boot-signature; do
	reset
	ewub_does <<'EOF'
EOF
	case "$kind" in
		unmarked) card unmarked ;;
		blank) head -c 4096 /dev/zero > /dev/mmcblk1 ;;
		no-signature) { head -c 568 /dev/zero; printf EWUBv1; head -c 512 /dev/zero; } > /dev/mmcblk1
			overwrite 450 '\356'; overwrite 510 '\125\252' ;;
		ordinary-mbr) card marked; overwrite 450 '\014' ;;
		no-mbr) card marked; head -c 512 /dev/zero | dd of=/dev/mmcblk1 conv=notrunc 2>/dev/null ;;
		no-boot-signature) card marked; overwrite 510 '\0\0' ;;
	esac
	select_is "$kind card" /tmp/plain.conf ordinary
	select_is "$kind card, no conf" /tmp/absent ordinary
	same "$kind card starts nothing" '' "$(events)"
	[ ! -e /data/baseos-boot.log ] || fail "$kind card logged something"
done
for problem in short unreadable; do
	reset
	case "$problem" in
		short) { head -c 512 /dev/zero; printf 'EFI PART'; } > /dev/mmcblk1 ;;
		unreadable) mkdir /dev/mmcblk1 ;;
	esac
	select_is "$problem card, no ewub" /tmp/plain.conf blocked
	rm -r /run/ewub
	: > /tmp/events
	ewub_does <<'EOF'
exit 1
EOF
	select_is "$problem card, ewub fails" /tmp/plain.conf blocked
	rm -r /run/ewub
	: > /tmp/events
	ewub_does <<'EOF'
EOF
	select_is "$problem card, ewub decides" /tmp/plain.conf ordinary
	same "$problem card is left to ewub" "$(lines fork 'ewub boot /tmp/plain.conf')" "$(events)"
done
reset
card marked
overwrite 450 '\014'
overwrite 466 '\356'
select_is 'protective entry in the second slot' /tmp/plain.conf blocked
echo 'ok: an ordinary card without a frontends line starts no process'

for marked in marked unmarked; do
	reset
	card "$marked"
	ewub_does <<'EOF'
echo "/dev/mmcblk1p2 1234abcd" > /run/ewub/partition
EOF
	conf=/tmp/frontends.conf
	[ "$marked" = unmarked ] || conf=/tmp/plain.conf
	select_is "$marked card, chosen" "$conf" 'chosen /dev/mmcblk1p2'
	same "$marked card runs ewub once" "$(lines fork "ewub boot $conf")" "$(events)"
done
reset
card unmarked
ewub_does <<'EOF'
EOF
select_is 'setup skipped on an ordinary card' /tmp/frontends.conf ordinary
reset
card marked
ewub_does <<'EOF'
EOF
select_is 'marked card with a damaged table' /tmp/plain.conf ordinary
echo 'ok: ewub boot chooses the node, or leaves an ordinary card alone'

for marked in marked unmarked; do
	for ending in 'exit 1' 'exit 2' 'kill -KILL $$'; do
		reset
		card "$marked"
		{ echo 'echo "/dev/mmcblk1p2 1234abcd" > /run/ewub/partition'; echo "$ending"; } | ewub_does
		select_is "$marked card, $ending" /tmp/frontends.conf blocked
		grep -q ' ewub: ewub boot failed; leaving TF2 alone$' /data/baseos-boot.log
	done
done
reset
card marked
select_is 'no ewub, marked card' /tmp/plain.conf blocked
grep -q ' ewub: /usr/sbin/ewub is missing; leaving TF2 alone$' /data/baseos-boot.log
reset
card unmarked
select_is 'no ewub, unmarked card' /tmp/frontends.conf ordinary
same 'no ewub starts nothing' '' "$(events)"
grep -q ' ewub: /usr/sbin/ewub is missing; using TF2 as an ordinary card$' /data/baseos-boot.log
reset
card marked
: > /run/ewub
same 'blocked file cannot be written' blocked "$(/tmp/init select /tmp/plain.conf)"
grep -q ' ewub: cannot write /run/ewub/blocked$' /data/baseos-boot.log \
	|| fail 'a failed write of /run/ewub/blocked was not logged'
echo 'ok: a failed or missing ewub never leads to a marked card being used'

for text in '' ' ' '1234abcd' '/dev/mmcblk0p7 1234abcd' '/dev/mmcblk1 1234abcd' \
	'/dev/mmcblk10p1 1234abcd' 'mmcblk1p2 1234abcd' '/dev/mmcblk1p 1234abcd' \
	'/dev/mmcblk1p2x 1234abcd' '/dev/mmcblk1p/../mmcblk0p7 1234abcd' \
	'/dev/mmcblk1p11111111111111111111111111111111111111111111111111111111111 1234abcd'; do
	reset
	card marked
	printf '%s\n' "$text" > /tmp/partition
	ewub_does <<'EOF'
cp /tmp/partition /run/ewub/partition
EOF
	select_is "partition file: $text" /tmp/plain.conf blocked
	grep -q ' ewub: /run/ewub/partition is not valid; leaving TF2 alone$' /data/baseos-boot.log
done
reset
card marked
ewub_does <<'EOF'
printf '/dev/mmcblk1p7 1234abcd' > /run/ewub/partition
EOF
select_is 'partition file without a newline' /tmp/plain.conf 'chosen /dev/mmcblk1p7'
for text in '/dev/mmcblk1p2' '/dev/mmcblk1p2 ' '/dev/mmcblk1p2 5678ef01' \
	'/dev/mmcblk1p2 1234abc' '/dev/mmcblk1p2 1234abcde'; do
	for current in 1234abcd '' missing; do
		reset
		card marked
		echo "$current" > /tmp/tf2-cid
		[ "$current" != missing ] || rm /tmp/tf2-cid
		echo "$text" > /tmp/partition
		ewub_does <<'EOF'
cp /tmp/partition /run/ewub/partition
EOF
		select_is "partition file: $text, CID: $current" /tmp/plain.conf blocked
		grep -q ' ewub: TF2 is not the card that was chosen from; leaving TF2 alone$' /data/baseos-boot.log
	done
done
for exit in 0 1; do
	reset
	card unmarked
	rm /tmp/tf2-cid
	{ echo 'echo 1234abcd > /tmp/tf2-cid'; echo "exit $exit"; } | ewub_does
	want=ordinary
	[ "$exit" = 0 ] || want=blocked
	select_is "CID unreadable before ewub, exit $exit" /tmp/frontends.conf "$want"
done
for change in 'echo 5678ef01 > /tmp/tf2-cid' 'echo 1234abc > /tmp/tf2-cid' \
	'echo 1234abcde > /tmp/tf2-cid' ': > /tmp/tf2-cid' 'echo > /tmp/tf2-cid' 'rm /tmp/tf2-cid'; do
	for result in 'exit 0' 'exit 1' 'kill -KILL $$' \
		'echo "/dev/mmcblk1p2 1234abcd" > /run/ewub/partition' \
		'echo junk > /run/ewub/partition'; do
		reset
		card unmarked
		{ echo "$change"; echo "$result"; } | ewub_does
		select_is "swapped: $change, $result" /tmp/frontends.conf unchecked
		same "swapped: $change, $result: log" 'TF2 was swapped or removed while ewub ran; not using it yet' \
			"$(sed 's/^[0-9.]* ewub: //' /data/baseos-boot.log)"
	done
done
echo 'ok: a malformed or foreign partition file blocks TF2, and a swapped card is left to frontend-session'

nodes() { for node do echo "$SECTOR_TEXT" > "$node"; done; }
mounts_as() {
	name=$1 mode=$2 node=$3 system=$4 result=$5
	shift 5
	same "$name" "$result" "$(/tmp/init mount "$mode" "$node" "$system")"
	same "$name: order" "$([ "$#" -eq 0 ] || lines "$@")" "$(events)"
}

reset; nodes $P1 $P2 $P7
MOUNTS="$P1 $P2 $P7" mounts_as 'ordinary' ordinary '' 1 'mounted=1 tf1=0 system=1' \
	"mount $P1 /mnt/sdcard vfat"
reset; nodes $P1 $P7
MOUNTS=$P7 mounts_as 'ordinary, TF2 unusable' ordinary '' 1 'mounted=1 tf1=1 system=0' \
	"mount $P1 /mnt/sdcard vfat" "fsck -a $P1" "mount $P1 /mnt/sdcard vfat" \
	'umount /mnt/system' "mount $P7 /mnt/sdcard vfat"
reset; nodes $P7
MOUNTS=$P7 mounts_as 'no TF2' unchecked '' 0 'mounted=1 tf1=1 system=0' \
	"mount $P7 /mnt/sdcard vfat"
reset; nodes $P1 $P2 $P7
MOUNTS="$P1 $P2 $P7" mounts_as 'chosen' chosen $P2 1 'mounted=1 tf1=0 system=1' \
	"mount $P2 /mnt/sdcard vfat"
reset; nodes $P1 $P2 $P7
MOUNTS="$P1 $P7" mounts_as 'chosen, unusable' chosen $P2 1 'mounted=0 tf1=0 system=1' \
	"mount $P2 /mnt/sdcard vfat" "fsck -a $P2" "mount $P2 /mnt/sdcard vfat"
reset; nodes $P1 $P7
MOUNTS="$P1 $P7" mounts_as 'chosen, node missing' chosen $P2 1 'mounted=0 tf1=0 system=1'
reset; nodes $P1 $P2 $P7
MOUNTS="$P1 $P2 $P7" mounts_as 'blocked' blocked '' 1 'mounted=1 tf1=1 system=0' \
	'umount /mnt/system' "mount $P7 /mnt/sdcard vfat"
reset; nodes $P1 $P2 $P7
MOUNTS="$P1 $P2" mounts_as 'blocked, TF1 unusable' blocked '' 1 'mounted=0 tf1=1 system=0' \
	'umount /mnt/system' "mount $P7 /mnt/sdcard vfat" "fsck -a $P7" "mount $P7 /mnt/sdcard vfat"
reset; nodes $P1 $P7
UMOUNT_FAILS=1 MOUNTS=$P7 mounts_as 'blocked, TF1 busy' blocked '' 1 'mounted=0 tf1=1 system=1' \
	'umount /mnt/system'
reset; nodes $P1 $P7; card unmarked
MOUNTS="$P1 $P7" mounts_as 'TF2 appears late' unchecked '' 0 'mounted=0 tf1=0 system=0'
echo 'ok: each result tries only its own devices, and lets go of TF1 before remounting it'

boots_as() {
	name=$1
	shift
	MOUNTS="$P1 $P2 $P7" /tmp/init sysinit
	tries=0
	while [ "$(wc -l < /tmp/events)" -lt "$#" ] && [ "$tries" -lt 50 ]; do
		sleep 0.1
		tries=$((tries + 1))
	done
	sleep 0.1
	same "$name" "$(lines "$@")" "$(events)"
}
for conf in plain frontends; do
	reset; nodes $P7
	cp "/tmp/$conf.conf" /mnt/sdcard/baseos.conf
	boots_as "boot without TF2, $conf" "mount $P7 /mnt/sdcard vfat" 'config /mnt/sdcard/baseos.conf'
	if [ "$conf" = frontends ]; then
		grep -q ' ewub: tf2_frontends is set but there is no TF2 card$' /data/baseos-boot.log
	else
		[ ! -e /data/baseos-boot.log ] || fail 'a boot without frontends logged something'
	fi
done
reset; nodes $P1 $P7; card unmarked
cp /tmp/frontends.conf /mnt/system/baseos.conf
export TF2_IS_LATE=1
boots_as 'boot with a TF2 that appears late' "mount-ro $P7 /mnt/system vfat" \
	'config /mnt/system/baseos.conf' 'umount /mnt/system'
unset TF2_IS_LATE
[ ! -e /data/baseos-boot.log ] || fail 'a late TF2 was reported as missing'
reset; nodes $P1 $P7; card unmarked
cp /tmp/plain.conf /mnt/system/baseos.conf
: > /mnt/system/new.bosupd
ewub_does <<'EOF'
EOF
boots_as 'boot with an ordinary TF2' "mount-ro $P7 /mnt/system vfat" "mount $P1 /mnt/sdcard vfat" \
	'config /mnt/system/baseos.conf' 'umount /mnt/system' 'update apply'
reset; nodes $P1 $P2 $P7; card unmarked
cp /tmp/frontends.conf /mnt/system/baseos.conf
: > /mnt/system/new.bosupd
ewub_does <<'EOF'
echo "/dev/mmcblk1p2 1234abcd" > /run/ewub/partition
EOF
boots_as 'an update on TF1 goes before ewub, once' "mount-ro $P7 /mnt/system vfat" 'update apply' \
	'ewub boot /mnt/system/baseos.conf' "mount $P2 /mnt/sdcard vfat" \
	'config /mnt/system/baseos.conf' 'umount /mnt/system'
reset; nodes $P1 $P2 $P7; card unmarked
cp /tmp/frontends.conf /mnt/system/baseos.conf
cp /tmp/frontends.conf /mnt/sdcard/baseos.conf
: > /mnt/system/new.bosupd
: > /mnt/sdcard/new.bosupd
ewub_does <<'EOF'
exit 1
EOF
boots_as 'an update on TF1 is not tried again when TF2 is blocked' \
	"mount-ro $P7 /mnt/system vfat" 'update apply' 'ewub boot /mnt/system/baseos.conf' \
	'umount /mnt/system' "mount $P7 /mnt/sdcard vfat" 'config /mnt/sdcard/baseos.conf'
reset; nodes $P1 $P2 $P7; card unmarked
cp /tmp/frontends.conf /mnt/system/baseos.conf
: > /mnt/sdcard/new.bosupd
ewub_does <<'EOF'
echo "/dev/mmcblk1p2 1234abcd" > /run/ewub/partition
EOF
boots_as 'an update on the chosen partition goes after ewub' "mount-ro $P7 /mnt/system vfat" \
	'ewub boot /mnt/system/baseos.conf' "mount $P2 /mnt/sdcard vfat" \
	'config /mnt/system/baseos.conf' 'umount /mnt/system' 'update apply'
reset; nodes $P1 $P2 $P7; card unmarked
cp /tmp/frontends.conf /mnt/system/baseos.conf
: > /mnt/system/new.bosupd
: > /mnt/sdcard/new.bosupd
: > /tmp/update-fails
ewub_does <<'EOF'
echo "/dev/mmcblk1p2 1234abcd" > /run/ewub/partition
EOF
before=$(date +%s)
boots_as 'updates on both cards are each tried once' "mount-ro $P7 /mnt/system vfat" \
	'update apply' 'ewub boot /mnt/system/baseos.conf' "mount $P2 /mnt/sdcard vfat" \
	'config /mnt/system/baseos.conf' 'umount /mnt/system' 'update apply card'
[ $(($(date +%s) - before)) -ge 3 ] || fail 'the failed update message was not left on the screen'
reset; nodes $P1 $P2 $P7; card marked
cp /tmp/plain.conf /mnt/system/baseos.conf
ewub_does <<'EOF'
echo "/dev/mmcblk1p2 1234abcd" > /run/ewub/partition
EOF
boots_as 'boot with a chosen partition' "mount-ro $P7 /mnt/system vfat" \
	'ewub boot /mnt/system/baseos.conf' "mount $P2 /mnt/sdcard vfat" \
	'config /mnt/system/baseos.conf' 'umount /mnt/system'
reset; nodes $P1 $P2 $P7; card marked
cp /tmp/plain.conf /mnt/system/baseos.conf
cp /tmp/plain.conf /mnt/sdcard/baseos.conf
ewub_does <<'EOF'
exit 1
EOF
boots_as 'boot with TF2 blocked' "mount-ro $P7 /mnt/system vfat" \
	'ewub boot /mnt/system/baseos.conf' 'umount /mnt/system' "mount $P7 /mnt/sdcard vfat" \
	'config /mnt/sdcard/baseos.conf'
for result in 'exit 0' 'exit 1' 'echo "/dev/mmcblk1p2 1234abcd" > /run/ewub/partition'; do
	reset; nodes $P1 $P2 $P7; card unmarked
	cp /tmp/frontends.conf /mnt/system/baseos.conf
	{ echo 'echo 5678ef01 > /tmp/tf2-cid'; echo "$result"; } | ewub_does
	boots_as "boot with a swapped TF2, $result" "mount-ro $P7 /mnt/system vfat" \
		'ewub boot /mnt/system/baseos.conf' 'config /mnt/system/baseos.conf' 'umount /mnt/system'
	[ ! -e /run/ewub/blocked ] || fail 'a swapped TF2 was blocked'
	reset; nodes $P1 $P2 $P7; card unmarked
	cp /tmp/frontends.conf /mnt/system/baseos.conf
	cp /tmp/frontends.conf /mnt/sdcard/baseos.conf
	{ echo 'rm /dev/mmcblk1* /tmp/tf2-cid'; echo "$result"; } | ewub_does
	boots_as "boot with TF2 removed, $result" "mount-ro $P7 /mnt/system vfat" \
		'ewub boot /mnt/system/baseos.conf' 'umount /mnt/system' "mount $P7 /mnt/sdcard vfat" \
		'config /mnt/sdcard/baseos.conf'
done
echo 'ok: sysinit mounts, asks ewub and reads the settings in order for every kind of card'

note_is() { same "$1" "$2" "$(/tmp/init note)"; }
reset
note_is 'no seconds file' '[]'
mkdir /run/ewub
: > /run/ewub/seconds; note_is 'empty seconds file' '[]'
echo > /run/ewub/seconds; note_is 'blank seconds file' '[]'
echo 4.21 > /run/ewub/seconds; note_is 'seconds' '[, 4.21 s in ewub]'
printf 120.00 > /run/ewub/seconds; note_is 'seconds without a newline' '[, 120.00 s in ewub]'
echo 'ok: the startup note appears only with a time to report'

touch /dev/mali0
for clock in '' 1; do
	for seconds in '' 4.21; do
		reset
		mkdir -p /data/boot-pair-v2 /mnt/sdcard/.system/h700/paks/MinUI.pak /run/ewub
		: > /data/boot-pair-v2/complete
		: > /mnt/sdcard/.system/h700/paks/MinUI.pak/launch.sh
		[ -z "$seconds" ] || echo "$seconds" > /run/ewub/seconds
		CLOCK_WORKS=$clock
		[ -n "$clock" ] || unset CLOCK_WORKS
		[ -z "$clock" ] || export CLOCK_WORKS
		/tmp/init frontend
		tries=0
		while ! grep -q ' Startup: ' /mnt/sdcard/baseos-boot.log 2>/dev/null && [ "$tries" -lt 50 ]; do
			sleep 0.1
			tries=$((tries + 1))
		done
		front='[0-9]+\.[0-9]{2} s Linux to menu'
		[ -z "$clock" ] || front='3\.41 s before Linux, 2\.32 s Linux to menu, 5\.73 s total'
		note=
		[ -z "$seconds" ] || note=', 4\.21 s in ewub'
		grep -Eq "^[0-9.]+ Startup: $front \\(MinUI$note\\)\$" /mnt/sdcard/baseos-boot.log \
			|| fail "startup line, clock=$clock seconds=$seconds: $(cat /mnt/sdcard/baseos-boot.log)"
	done
done
unset CLOCK_WORKS
echo 'ok: both startup lines carry the ewub time'

sed -n -e '/^pass=0; fail=0$/,/^chk()/p' \
	-e '/^echo "=== boot speed ==="$/,/^echo "=== hardware ==="$/p' \
	/repo/build/deploy/validate-on-device.sh > /tmp/budget.sh
grep -q 'frontend-exec budget' /tmp/budget.sh || fail 'the budget check was not found'
budget() {
	reset
	mkdir -p /run/ewub
	[ -z "$1" ] || echo "$1" > /run/boot-frontend-exec
	[ "$2" = none ] || echo "$2" > /run/ewub/seconds
	busybox sh /tmp/budget.sh > /tmp/budget.out 2>&1
	grep -q "^$3: regular boot stays within" /tmp/budget.out \
		|| fail "$1 s with '$2' s in ewub: $(cat /tmp/budget.out)"
}
budget 2.31 none PASS
budget 2.50 none PASS
budget 2.51 none FAIL
budget 6.71 none FAIL
budget 2.31 '' PASS
budget 2.51 '' FAIL
budget 6.52 4.21 PASS
budget 6.71 4.21 PASS
budget 6.72 4.21 FAIL
budget 4.15 1.65 PASS
budget 4.16 1.65 FAIL
budget 122.44 120.00 PASS
budget 122.51 120.00 FAIL
budget '' none FAIL
echo 'ok: the 2.50 s budget leaves out the time spent in ewub'
echo 'ewub boot tests passed'
TEST
