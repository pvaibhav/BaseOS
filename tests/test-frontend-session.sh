#!/bin/sh
# Exercise the real BusyBox session with card, GPU and frontend stand-ins.
# All absolute runtime paths belong to the disposable container; no device,
# privileged mounts, frontend download or changes to another repo are needed.
set -eu

HERE="$(cd "$(dirname "$0")/.." && pwd)"
# shellcheck source=build/tools/docker-platform.sh
. "$HERE/build/tools/docker-platform.sh"

docker run --rm -i --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
  -v "$HERE/rootfs/overlay/usr/sbin/frontend-session":/usr/sbin/frontend-session:ro \
  -v "$HERE/rootfs/overlay/usr/share/baseos/boot-log.sh":/usr/share/baseos/boot-log.sh:ro \
  alpine:3.20 sh -eu <<'TEST'
mkdir -p /usr/local/bin /usr/sbin /mnt/sdcard /data
export PATH=/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
ln -s /mnt/sdcard /mnt/SDCARD
unset SLOT_ROOT
BOOT_LOG=/mnt/sdcard/baseos-boot.log
RAM_LOG=/tmp/baseos-boot.log
EXPANSION_LOG=/data/baseos-boot.log

cat > /usr/local/bin/mountpoint <<'EOF'
#!/bin/sh
echo mountpoint >> /tmp/mountpoint.log
[ ! -e /tmp/no-card ] || exit 1
[ "$1" != -n ] || echo "$(cat /tmp/open-card 2>/dev/null || echo /dev/mmcblk0p7) $2"
EOF
cat > /usr/local/bin/mount <<'EOF'
#!/bin/sh
echo "$*" >> /tmp/mount.log
case "$*" in *' /run/card') [ -e /tmp/tf2-opens ] ;; *' /dev/mmcblk0p7 /mnt/sdcard') [ -e /tmp/tf1-opens ] && rm -f /tmp/no-card ;; *) false ;; esac
EOF
cat > /usr/local/bin/umount <<'EOF'
#!/bin/sh
echo "$*" >> /tmp/umount.log
[ "$1" != /mnt/sdcard ] || [ ! -e /tmp/card-busy ]
EOF
printf '#!/bin/sh\ncat /tmp/blkid 2>/dev/null\n' > /usr/local/bin/blkid
cat > /usr/local/bin/sleep <<'EOF'
#!/bin/sh
echo "$1" >> /tmp/sleep.log
if [ "$1" = 3600 ]; then
	# Stop the intentional USB-storage idle loop without waiting an hour.
	kill -TERM "$PPID"
elif [ "$1" = 0.01 ] && [ -f /tmp/gpu-ready-after ]; then
	if [ "$(wc -l < /tmp/sleep.log)" -ge "$(cat /tmp/gpu-ready-after)" ]; then
		: > /dev/mali0
	fi
fi
exit 0
EOF
cat > /usr/sbin/baseos-update <<'EOF'
#!/bin/sh
echo "$*" >> /tmp/update.log
EOF
cat > /usr/bin/baseos-splash <<'EOF'
#!/bin/sh
echo "$*" >> /tmp/splash.log
EOF

# An opaque, non-executable file stands in for the ELF. The loader stand-in
# checks that the session supplies the binary path, root and working directory;
# passing this file to /bin/sh or executing it directly cannot pass the test.
cat > /lib/ld-linux-aarch64.so.1 <<'EOF'
#!/bin/sh
env > /tmp/frontend-env.log
[ "$#" -eq 1 ] || exit 90
case "$1" in
/mnt/sdcard/System/frontend)
	[ "$(cat "$1")" = GENERIC-ELF-FIXTURE ] || exit 91
	. /tmp/generic-checks
	exit 0
	;;
/mnt/sdcard/System/slot) ;;
*) exit 90 ;;
esac
[ "$(cat "$1")" = SLOT-ELF-FIXTURE ] || exit 91
[ -s /run/boot-frontend-exec ] || exit 92
[ "$(cat /tmp/update.log)" = confirm ] || exit 93
printf 'slot\nroot=%s\ncwd=%s\n' "$SLOT_ROOT" "$PWD" > /tmp/frontend.log
echo 'slot stdout'
echo 'slot stderr' >&2
if [ -f /tmp/slot-exit ]; then exit "$(cat /tmp/slot-exit)"; fi
EOF
cat > /usr/sbin/ewub <<'EOF'
#!/bin/sh
echo "$*" >> /tmp/ewub.log
case "$*" in
	marked)
		[ ! -e /tmp/ewub-exit ] || exit "$(cat /tmp/ewub-exit)"
		[ -e /tmp/tf2-marked ]
		;;
	'boot /dev/null')
		rm -f /run/ewub/partition
		[ ! -e /tmp/ewub-boot-exit ] || exit "$(cat /tmp/ewub-boot-exit)"
		read -r cid < /tmp/tf2-cid || exit 1
		mkdir -p /run/ewub
		echo "/dev/mmcblk1p2 $cid" > /run/ewub/partition
		;;
	*) exit 99 ;;
esac
EOF
cat > /tmp/nextui-launch <<'EOF'
#!/bin/sh
env > /tmp/frontend-env.log
[ -s /run/boot-frontend-exec ] || exit 92
[ "$(cat /tmp/update.log)" = confirm ] || exit 93
printf 'nextui\nroot=%s\n' "${SLOT_ROOT-unset}" > /tmp/frontend.log
EOF
cat > /tmp/spruce-runtime <<'EOF'
#!/bin/sh
env > /tmp/frontend-env.log
[ "$0" = /mnt/SDCARD/spruce/scripts/runtime.sh ] || exit 90
[ -s /run/boot-frontend-exec ] || exit 92
[ "$(cat /tmp/update.log)" = confirm ] || exit 93
. /mnt/SDCARD/spruce/scripts/helper.sh
printf 'spruce\nroot=%s\nhelper=%s\n' "${SLOT_ROOT-unset}" "$SPRUCE_HELPER" > /tmp/frontend.log
if [ -f /tmp/spruce-exit ]; then exit "$(cat /tmp/spruce-exit)"; fi
EOF
cat > /tmp/generic-checks <<'EOF'
env > /tmp/frontend-env.log
[ -s /run/boot-frontend-exec ] || exit 92
[ "$(cat /tmp/update.log)" = confirm ] || exit 93
[ "$PWD" = /mnt/sdcard ] || exit 94
[ "${SLOT_ROOT-unset}" = unset ] || exit 95
printf 'generic\n' > /tmp/frontend.log
echo 'generic stdout'
echo 'generic stderr' >&2
if [ -f /tmp/generic-exit ]; then exit "$(cat /tmp/generic-exit)"; fi
EOF
cat > /tmp/generic-launch <<'EOF'
#!/bin/sh
[ "$0" = /mnt/sdcard/System/launch_frontend.sh ] || exit 90
. /tmp/generic-checks
echo script >> /tmp/frontend.log
EOF
cat > /tmp/installer <<'EOF'
#!/bin/sh
echo install >> /tmp/install.log
echo 'installer stdout'
echo 'installer stderr' >&2
if [ -f /tmp/installer-exit ]; then exit "$(cat /tmp/installer-exit)"; fi
mkdir -p /mnt/sdcard/.system/h700/paks/MinUI.pak
cp /tmp/nextui-launch /mnt/sdcard/.system/h700/paks/MinUI.pak/launch.sh
EOF
cat > /usr/local/bin/unzip <<'EOF'
#!/bin/sh
[ "$#" -eq 5 ] && [ "$1" = -o ] && [ "$2" = /mnt/sdcard/MinUI.zip ] \
	&& [ "$3" = '.tmp_update/*' ] && [ "$4" = -d ] && [ "$5" = /mnt/sdcard ] \
	|| exit 94
echo unzip >> /tmp/unzip.log
echo 'unzip stdout'
echo 'unzip stderr' >&2
mkdir -p /mnt/sdcard/.tmp_update
cp /tmp/installer /mnt/sdcard/.tmp_update/h700.sh
EOF
chmod 755 /usr/local/bin/* /usr/sbin/baseos-update /usr/sbin/ewub /usr/bin/baseos-splash \
  /lib/ld-linux-aarch64.so.1
chmod 644 /tmp/nextui-launch /tmp/installer /tmp/spruce-runtime /tmp/generic-launch

reset() {
	rm -rf /mnt/sdcard /run/ewub
	mkdir -p /mnt/sdcard /data/update
	: > /data/update/state
	rm -f /tmp/*.log /tmp/no-card /tmp/open-card /tmp/tf2-opens /tmp/card-busy /tmp/blkid /tmp/gpu-ready-after /tmp/slot-exit /tmp/spruce-exit /tmp/installer-exit \
		"$EXPANSION_LOG" /tmp/generic-exit /tmp/tf2-marked /tmp/tf2-cid /tmp/ewub-exit /tmp/ewub-boot-exit /tmp/tf1-opens \
		/run/boot-frontend-exec /run/usb-storage-device \
		/run/usb-storage-ready /run/usb-storage-failed
	: > /dev/mali0
}
slot_card() {
	mkdir -p /mnt/sdcard/System
	echo SLOT-ELF-FIXTURE > /mnt/sdcard/System/slot
	chmod 644 /mnt/sdcard/System/slot
}
nextui_card() {
	mkdir -p /mnt/sdcard/.system/h700/paks/MinUI.pak
	cp /tmp/nextui-launch /mnt/sdcard/.system/h700/paks/MinUI.pak/launch.sh
}
spruce_card() {
	mkdir -p /mnt/sdcard/spruce/scripts
	cp /tmp/spruce-runtime /mnt/sdcard/spruce/scripts/runtime.sh
	echo 'SPRUCE_HELPER=loaded' > /mnt/sdcard/spruce/scripts/helper.sh
}
generic_card() {
	mkdir -p /mnt/sdcard/System
	if [ "$1" = binary ]; then
		echo GENERIC-ELF-FIXTURE > /mnt/sdcard/System/frontend
		chmod 644 /mnt/sdcard/System/frontend
	else
		cp /tmp/generic-launch /mnt/sdcard/System/launch_frontend.sh
	fi
}
run_session() {
	status=0
	timeout 5 sh /usr/sbin/frontend-session > /tmp/console.log 2>&1 || status=$?
}
no_legacy_logs() {
	[ ! -e /tmp/nextui-session.log ] \
		&& [ ! -e /tmp/expand.log ] && [ ! -e /mnt/sdcard/baseos-session.log ]
}
card_snapshot() {
	find /mnt/sdcard -type f -exec sha256sum {} \; | sort
}
startup_line='^[0-9.]+ Startup: ([0-9]+\.[0-9]{2} s before Linux, )?[0-9]+\.[0-9]{2} s Linux to menu(, [0-9]+\.[0-9]{2} s total)? \((Slot|MinUI|spruceOS|custom frontend)(, after [0-9.]+ s waiting for the GPU)?(, [0-9]+\.[0-9]{2} s in ewub)?\)$'
check_handoff_log() {
	[ -s /run/boot-frontend-exec ]
	grep -Eq "$startup_line" "$1"
	[ "$(grep -c ' Startup: ' "$1")" -eq "$2" ]
}

for line in '9.1 Startup: 2.31 s Linux to menu (Slot)' \
	'9.1 Startup: 2.31 s Linux to menu (Slot, 4.21 s in ewub)' \
	'9.1 Startup: 3.41 s before Linux, 2.32 s Linux to menu, 5.73 s total (MinUI, after 0.03 s waiting for the GPU, 120.00 s in ewub)'; do
	echo "$line" | grep -Eq "$startup_line"
done
for note in ' 4.21 s in ewub' ', 4.2 s in ewub' ', 4 s in ewub' ',  s in ewub' ', 4.21 s in' \
	', 4.21 s in ewub, 4.21 s in ewub' ', 4.21 s in ewub, after 0.03 s waiting for the GPU'; do
	if echo "9.1 Startup: 2.31 s Linux to menu (Slot$note)" | grep -Eq "$startup_line"; then
		echo "FAIL: accepted a malformed note: $note" >&2
		exit 1
	fi
done
echo 'ok: the startup line check accepts the ewub time and rejects malformed notes'

reset
slot_card
echo 'previous boot diagnostics' > "$BOOT_LOG"
echo 'early expansion diagnostics' > "$EXPANSION_LOG"
run_session
[ "$status" -eq 0 ]
[ "$(cat /tmp/frontend.log)" = "$(printf 'slot\nroot=/mnt/sdcard\ncwd=/mnt/sdcard\n')" ]
[ ! -x /mnt/sdcard/System/slot ]
[ "$(head -n 2 "$BOOT_LOG")" = "$(printf 'previous boot diagnostics\nearly expansion diagnostics\n')" ]
[ "$(cat /tmp/slot.log)" = "$(printf 'slot stdout\nslot stderr\n')" ]
! grep -qE '^slot (stdout|stderr)$' "$BOOT_LOG"
check_handoff_log "$BOOT_LOG" 1
[ ! -e "$EXPANSION_LOG" ] && [ ! -e "$RAM_LOG" ]
[ ! -e /tmp/splash.log ] && [ ! -e /tmp/sleep.log ]
[ "$(find /mnt/sdcard -type f | wc -l)" -eq 2 ]
no_legacy_logs
echo 'ok: Slot handoff uses the shared boot log while frontend output stays in RAM'

# A respawn must preserve the first handoff timestamp, append BaseOS diagnostics,
# replace the raw Slot output, and propagate the frontend exit status to init.
first_handoff=$(cat /run/boot-frontend-exec)
echo 'earlier session diagnostics' >> "$BOOT_LOG"
echo stale >> /tmp/slot.log
echo 42 > /tmp/slot-exit
rm /tmp/update.log
run_session
[ "$status" -eq 42 ]
[ "$(cat /run/boot-frontend-exec)" = "$first_handoff" ]
check_handoff_log "$BOOT_LOG" 1
grep -qx 'earlier session diagnostics' "$BOOT_LOG"
[ "$(cat /tmp/slot.log)" = "$(printf 'slot stdout\nslot stderr\n')" ]
[ "$(grep -c ' Frontend started again: Slot$' "$BOOT_LOG")" -eq 1 ]
! grep -qE '^slot (stdout|stderr)$' "$BOOT_LOG"
[ "$(grep -c '^early expansion diagnostics$' "$BOOT_LOG")" -eq 1 ]
no_legacy_logs
echo 'ok: respawn preserves one boot timing record and refreshes Slot diagnostics'

# Simulate a later boot by clearing volatile state while retaining the card.
rm /run/boot-frontend-exec /tmp/update.log /tmp/slot-exit
run_session
[ "$status" -eq 0 ]
check_handoff_log "$BOOT_LOG" 2
grep -qx 'previous boot diagnostics' "$BOOT_LOG"
[ "$(grep -c -e ' Startup: .*(Slot)$' -e ' Frontend started again: Slot$' "$BOOT_LOG")" -eq 3 ]
echo 'ok: a later boot appends its timing without discarding prior boot logs'

# The bind-mounted helper is read-only even for container root. An existing
# log symlink to it makes append fail without relying on chmod permissions.
reset
slot_card
readonly_hash=$(sha256sum /usr/share/baseos/boot-log.sh)
ln -s /usr/share/baseos/boot-log.sh "$BOOT_LOG"
echo 'unflushed expansion diagnostics' > "$EXPANSION_LOG"
run_session
[ "$status" -eq 0 ]
[ "$(sha256sum /usr/share/baseos/boot-log.sh)" = "$readonly_hash" ]
[ "$(readlink "$BOOT_LOG")" = /usr/share/baseos/boot-log.sh ]
[ "$(cat "$EXPANSION_LOG")" = 'unflushed expansion diagnostics' ]
[ "$(cat /tmp/slot.log)" = "$(printf 'slot stdout\nslot stderr\n')" ]
check_handoff_log "$RAM_LOG" 1
no_legacy_logs
echo 'ok: an unwritable card log falls back to RAM without losing the expansion spool'

reset
spruce_card
run_session
[ "$status" -eq 0 ]
[ "$(cat /tmp/frontend.log)" = "$(printf 'spruce\nroot=unset\nhelper=loaded\n')" ]
[ ! -x /mnt/SDCARD/spruce/scripts/runtime.sh ]
[ ! -e /tmp/slot.log ] && [ ! -e /tmp/splash.log ]
check_handoff_log "$BOOT_LOG" 1
first_handoff=$(cat /run/boot-frontend-exec)
echo 42 > /tmp/spruce-exit
rm /tmp/update.log
run_session
[ "$status" -eq 42 ]
[ "$(cat /run/boot-frontend-exec)" = "$first_handoff" ]
check_handoff_log "$BOOT_LOG" 1
echo 'ok: spruceOS shell handoff resolves card helpers and preserves respawn exit status'

reset
spruce_card
slot_card
run_session
[ "$status" -eq 0 ]
grep -qx slot /tmp/frontend.log
echo 'ok: Slot retains priority over spruceOS'

reset
spruce_card
rm /dev/mali0
echo 3 > /tmp/gpu-ready-after
run_session
[ "$status" -eq 0 ]
grep -qx spruce /tmp/frontend.log
[ "$(grep -c '^0.01$' /tmp/sleep.log)" -eq 3 ]
echo 'ok: spruceOS waits for GPU readiness before handoff'

reset
spruce_card
: > /mnt/sdcard/MinUI.zip
run_session
[ "$status" -eq 0 ]
grep -qx nextui /tmp/frontend.log
grep -qx install /tmp/install.log
echo 'ok: NextUI installer retains priority over spruceOS'

reset
nextui_card
spruce_card
run_session
[ "$status" -eq 0 ]
[ "$(cat /tmp/frontend.log)" = "$(printf 'nextui\nroot=unset\n')" ]
[ ! -e /tmp/slot.log ] && [ ! -e /tmp/splash.log ]
check_handoff_log "$BOOT_LOG" 1
slot_card
rm /tmp/update.log
run_session
[ "$status" -eq 0 ]
grep -qx slot /tmp/frontend.log
check_handoff_log "$BOOT_LOG" 1
echo 'ok: Slot wins over NextUI, which wins over spruceOS'

reset
slot_card
: > /mnt/sdcard/MinUI.zip
run_session
[ "$status" -eq 0 ]
grep -qx slot /tmp/frontend.log
grep -qx unzip /tmp/unzip.log
grep -qx install /tmp/install.log
grep -qx -- '--important 85 INSTALLING FRONTEND' /tmp/splash.log
grep -qx 'unzip stdout' "$BOOT_LOG"
grep -qx 'unzip stderr' "$BOOT_LOG"
grep -qx 'installer stdout' "$BOOT_LOG"
grep -qx 'installer stderr' "$BOOT_LOG"
check_handoff_log "$BOOT_LOG" 1
no_legacy_logs
echo 'ok: NextUI archive installs before Slot handoff'

reset
nextui_card
slot_card
mkdir -p /mnt/sdcard/.tmp_update
cp /tmp/installer /mnt/sdcard/.tmp_update/h700.sh
: > /mnt/sdcard/nextui.update.pakz
run_session
[ "$status" -eq 0 ]
grep -qx slot /tmp/frontend.log
grep -qx install /tmp/install.log
[ ! -e /tmp/unzip.log ]
grep -qx -- '--important 85 UPDATING FRONTEND' /tmp/splash.log
grep -qx 'installer stderr' "$BOOT_LOG"
echo 'ok: NextUI pakz updates still run before handoff'

reset
: > /mnt/sdcard/MinUI.zip
echo 7 > /tmp/installer-exit
run_session
[ "$status" -eq 1 ]
grep -qx 'installer stdout' "$BOOT_LOG"
grep -qx 'installer stderr' "$BOOT_LOG"
grep -q ' installer exited 7$' "$BOOT_LOG"
[ "$(tail -n 1 /tmp/splash.log)" = '--important -1 INSTALL FAILED: SEE BASEOS-BOOT.LOG' ]
[ ! -e /run/boot-frontend-exec ] && [ ! -e /tmp/frontend.log ]
no_legacy_logs
echo 'ok: a failing installer keeps stderr and exit status in the shared log'

reset
slot_card
rm /dev/mali0
echo 3 > /tmp/gpu-ready-after
run_session
[ "$status" -eq 0 ] && [ -s /tmp/frontend.log ]
[ "$(grep -c '^0.01$' /tmp/sleep.log)" -eq 3 ]
reset
slot_card
rm /dev/mali0
run_session
[ "$status" -eq 0 ] && [ -s /tmp/frontend.log ]
[ "$(grep -c '^0.01$' /tmp/sleep.log)" -eq 300 ]
echo 'ok: Slot shares the bounded GPU readiness wait'

# Both generic forms share card-root cwd, output handling, GPU wait and respawn.
for kind in binary script; do
	reset
	generic_card "$kind"
	rm /dev/mali0
	echo 3 > /tmp/gpu-ready-after
	run_session
	[ "$status" -eq 0 ]
	grep -qx generic /tmp/frontend.log
	[ "$(grep -c '^0.01$' /tmp/sleep.log)" -eq 3 ]
	[ "$(cat /tmp/generic.log)" = "$(printf 'generic stdout\ngeneric stderr\n')" ]
	! grep -qE '^generic (stdout|stderr)$' "$BOOT_LOG"
	[ ! -e /tmp/splash.log ] && [ ! -e /tmp/slot.log ]
	check_handoff_log "$BOOT_LOG" 1
	if [ "$kind" = script ]; then
		grep -qx script /tmp/frontend.log
		[ ! -x /mnt/sdcard/System/launch_frontend.sh ]
	else
		[ ! -x /mnt/sdcard/System/frontend ]
		# The binary wins even when a shell launcher is also installed.
		generic_card script
	fi
	first_handoff=$(cat /run/boot-frontend-exec)
	echo stale >> /tmp/generic.log
	echo 42 > /tmp/generic-exit
	rm /tmp/update.log
	run_session
	[ "$status" -eq 42 ]
	[ "$(cat /run/boot-frontend-exec)" = "$first_handoff" ]
	check_handoff_log "$BOOT_LOG" 1
	[ "$(cat /tmp/generic.log)" = "$(printf 'generic stdout\ngeneric stderr\n')" ]
	[ "$(cat /tmp/frontend.log)" = generic ]
	echo "ok: generic $kind handoff, output, GPU wait and respawn"
done

reset
generic_card binary
generic_card script
run_session
[ "$status" -eq 0 ]
[ "$(cat /tmp/frontend.log)" = generic ]
echo 'ok: generic binary takes priority over shell launcher'

# A directory is not a binary; still allow the shell launcher.
reset
generic_card script
mkdir /mnt/sdcard/System/frontend
run_session
[ "$status" -eq 0 ]
grep -qx script /tmp/frontend.log
echo 'ok: generic script runs when binary path is a directory'

for kind in binary script; do
	reset
	generic_card "$kind"
	nextui_card
	slot_card
	spruce_card
	run_session
	[ "$status" -eq 0 ]
	grep -qx generic /tmp/frontend.log
	[ -e /tmp/generic.log ] && [ ! -e /tmp/slot.log ]
done
echo 'ok: both generic launch methods take priority over all named frontends'

reset
generic_card binary
: > /mnt/sdcard/MinUI.zip
run_session
[ "$status" -eq 0 ]
grep -qx generic /tmp/frontend.log
grep -qx install /tmp/install.log
echo 'ok: pending NextUI install runs before generic frontend handoff'

reset
generic_card binary
generic_card script
: > /tmp/no-card
run_session
[ "$status" -eq 1 ]
[ ! -e /tmp/frontend.log ] && [ ! -e /tmp/generic.log ]
[ ! -e /run/boot-frontend-exec ]
grep -qx -- '--important -1 SD CARD CORRUPTED, PLEASE CHECK' /tmp/splash.log
echo 'ok: generic frontends do not run without a mounted card'

reset
# Directories at any entry point must not be mistaken for a frontend.
mkdir -p /mnt/sdcard/System/slot /mnt/sdcard/.system/h700/paks/MinUI.pak/launch.sh \
	/mnt/sdcard/spruce/scripts/runtime.sh \
	/mnt/sdcard/System/frontend /mnt/sdcard/System/launch_frontend.sh
run_session
[ "$status" -eq 1 ]
grep -qx -- '--important -1 ADD FRONTEND TO SD CARD' /tmp/splash.log
[ ! -e /run/boot-frontend-exec ] && [ ! -e /tmp/frontend.log ]
echo 'ok: missing frontend retains the add-frontend prompt'

reset
: > /mnt/sdcard/broken.pakz
run_session
[ "$status" -eq 1 ]
[ "$(tail -n 1 /tmp/splash.log)" = '--important -1 INSTALL FAILED: SEE BASEOS-BOOT.LOG' ]
[ ! -e /run/boot-frontend-exec ] && [ ! -e /tmp/frontend.log ]
echo 'ok: an incomplete NextUI installation retains its failure prompt'

reset
spruce_card
: > /tmp/no-card
echo 'pending expansion diagnostics' > "$EXPANSION_LOG"
before_card=$(card_snapshot)
run_session
[ "$status" -eq 1 ]
grep -qx -- '--important -1 SD CARD CORRUPTED, PLEASE CHECK' /tmp/splash.log
[ ! -e /run/boot-frontend-exec ] && [ ! -e /tmp/frontend.log ]
[ "$(grep -c '^1$' /tmp/sleep.log)" -eq 15 ]
[ "$(card_snapshot)" = "$before_card" ]
[ ! -e "$BOOT_LOG" ]
[ "$(cat "$EXPANSION_LOG")" = 'pending expansion diagnostics' ]
grep -q ' no card mounted after 15s$' "$RAM_LOG"
grep -q ' no frontend to start: SD CARD CORRUPTED, PLEASE CHECK$' "$RAM_LOG"
no_legacy_logs
echo 'ok: a missing card uses RAM logging and leaves card files and expansion diagnostics untouched'

# With no frontend to start, the screen says what is wrong with the card. One in
# TF2 goes first.
expect() { # MESSAGE
	run_session
	[ "$(cat /tmp/splash.log 2>/dev/null)" = "${1:+--important -1 $1}" ] \
		|| { echo "FAIL: $state: $(cat /tmp/splash.log), not $1" >&2; exit 1; }
}
for slot in 1 2; do
	[ "$slot" = 1 ] || mknod /dev/mmcblk1 b 179 8
	state="empty card in TF$slot"
	reset
	[ "$slot" = 1 ] || echo /dev/mmcblk1p1 > /tmp/open-card
	expect 'ADD FRONTEND TO SD CARD'
	for format in ntfs ext4 unknown vfat exfat; do
		case "$format" in
			ntfs|ext4) message='WRONG CARD FORMAT' ;;
			*) message='SD CARD CORRUPTED, PLEASE CHECK' ;;
		esac
		for mounted in none tf1; do
			[ "$slot $mounted" != '1 tf1' ] || continue
			state="$format card in TF$slot refused, mounted: $mounted"
			reset
			[ "$mounted" = tf1 ] || : > /tmp/no-card
			[ "$format" = unknown ] || echo "/dev/x: LABEL=\"vfat\" TYPE=\"$format\"" > /tmp/blkid
			expect "$message"
			[ ! -e /tmp/umount.log ]
		done
	done
done
echo 'ok: the message says what is wrong with the card'

# A card put into TF2 while the message is up is used without a restart: the old
# card is let go, and the next session mounts the new one.
state='card put into TF2 after the start'
reset
: > /tmp/tf2-opens
expect ''
[ "$status" -eq 0 ]
[ "$(tail -n 1 /tmp/umount.log)" = /mnt/sdcard ]
[ ! -s /tmp/sleep.log ]
state='card put into TF2, the old card is busy'
reset
: > /tmp/tf2-opens
: > /tmp/card-busy
expect 'PRESS RESET TO CONTINUE'
[ "$status" -eq 1 ]
state='card taken out of TF2'
rm /dev/mmcblk1
reset
echo /dev/mmcblk1p1 > /tmp/open-card
: > /tmp/tf2-opens
expect ''
[ "$(tail -n 1 /tmp/umount.log)" = /mnt/sdcard ]
echo 'ok: a changed card is used without a restart'

export BASEOS_TF2_CID=/tmp/tf2-cid
for minor in 8 9 10; do mknod "/dev/mmcblk1$([ "$minor" = 8 ] || echo "p$((minor - 8))")" b 179 "$minor"; done
mknod /dev/mmcblk0p7 b 179 7
fail() {
	echo "FAIL: $state: $*" >&2
	for log in mount umount splash sleep ewub; do
		[ ! -e "/tmp/$log.log" ] || sort "/tmp/$log.log" | uniq -c | sed "s/^/$log: /" >&2
	done
	exit 1
}
chosen() {
	mkdir -p /run/ewub
	echo "/dev/mmcblk1p2 $1" > /run/ewub/partition
	echo 1234abcd > /tmp/tf2-cid
}
tried() {
	want=$(printf '%s\n' "$@")
	got=$(sed -n 's/^-t vfat .* \(\/dev\/[^ ]*\) .*/\1/p' /tmp/mount.log 2>/dev/null | awk '!seen[$0]++')
	[ "$got" = "$want" ] || fail "tried $got, not $want"
}
asked_to_choose() {
	[ "$(cat /tmp/ewub.log)" = "$(printf 'marked\nboot /dev/null')" ] || fail 'did not let ewub choose once'
}

state='chosen, not mounted'
reset
chosen 1234abcd
: > /tmp/tf2-marked
: > /tmp/no-card
run_session
tried /dev/mmcblk1p2
grep -q '^-t vfat .* /dev/mmcblk1p2 /mnt/sdcard$' /tmp/mount.log || fail 'p2 not tried at /mnt/sdcard'
[ ! -e /tmp/ewub.log ] || fail 'asked ewub'

state='chosen and mounted, no frontend'
reset
chosen 1234abcd
echo /dev/mmcblk1p2 > /tmp/open-card
: > /tmp/tf2-opens
expect 'ADD FRONTEND TO SD CARD'
[ "$status" -eq 1 ] || fail "exit $status"
[ ! -e /tmp/umount.log ] && [ ! -e /tmp/mount.log ] || fail 'touched a card'

state='blocked, not mounted'
for marked in no yes; do
	reset
	chosen 1234abcd
	: > /run/ewub/blocked
	: > /tmp/no-card
	[ "$marked" = no ] || : > /tmp/tf2-marked
	run_session
	tried /dev/mmcblk0p7
	[ ! -e /tmp/ewub.log ] || fail 'asked ewub'
done

state='blocked, no frontend on TF1'
reset
mkdir -p /run/ewub
: > /run/ewub/blocked
: > /tmp/tf2-marked
: > /tmp/tf2-opens
expect 'ADD FRONTEND TO SD CARD'
[ ! -e /tmp/umount.log ] && [ ! -e /tmp/mount.log ] || fail 'touched a card'

for recorded in nothing another; do
	for mounted in no yes; do
		state="recorded: $recorded, marked card, mounted: $mounted"
		reset
		[ "$recorded" = nothing ] || chosen 5678ef01
		echo 1234abcd > /tmp/tf2-cid
		: > /tmp/tf2-marked
		: > /tmp/tf2-opens
		if [ "$mounted" = yes ]; then
			expect ''
			[ "$status" -eq 0 ] || fail "exit $status"
			[ "$(tail -n 1 /tmp/umount.log)" = /mnt/sdcard ] || fail 'kept the old card'
		else
			: > /tmp/no-card
			run_session
		fi
		tried /dev/mmcblk1p2
		asked_to_choose
		echo /dev/mmcblk1p2 > /tmp/open-card
		rm -f /tmp/no-card
		expect 'ADD FRONTEND TO SD CARD'
		asked_to_choose
	done
done

for reason in 'ewub boot fails' 'ewub boot chooses nothing' 'no CID'; do
	state="marked card, $reason"
	reset
	chosen 5678ef01
	: > /tmp/tf2-marked
	: > /tmp/no-card
	case "$reason" in
		'ewub boot fails') echo 1 > /tmp/ewub-boot-exit ;;
		'ewub boot chooses nothing') echo 0 > /tmp/ewub-boot-exit ;;
		'no CID') rm /tmp/tf2-cid ;;
	esac
	expect 'SD CARD CORRUPTED, PLEASE CHECK'
	tried /dev/mmcblk0p7
	[ "$(grep -c '^1$' /tmp/sleep.log)" -eq 15 ] || fail 'did not retry first'
done

state='chosen, another ordinary card'
reset
chosen 5678ef01
: > /tmp/no-card
run_session
tried /dev/mmcblk1p1 /dev/mmcblk0p7

state='chosen, another ordinary card, the old one mounted'
reset
chosen 5678ef01
echo /dev/mmcblk1p2 > /tmp/open-card
: > /tmp/tf2-opens
expect ''
[ "$status" -eq 0 ] || fail "exit $status"
tried /dev/mmcblk1p1

state='nothing recorded, ordinary card'
reset
: > /tmp/no-card
run_session
tried /dev/mmcblk1p1 /dev/mmcblk0p7

tf1_tried_once() {
	tried /dev/mmcblk0p7
	[ "$(grep -c '^-t vfat ' /tmp/mount.log)" -eq 1 ] || fail 'tried TF1 more than once'
	[ "$(grep -c '^1$' /tmp/sleep.log)" -eq 15 ] || fail 'did not retry first'
}
for code in 2 139; do
	for mounted in no yes; do
		state="ewub exits $code, mounted: $mounted"
		reset
		: > /tmp/tf2-opens
		echo "$code" > /tmp/ewub-exit
		echo '/dev/x: TYPE="ntfs"' > /tmp/blkid
		[ "$mounted" = yes ] || : > /tmp/no-card
		expect 'SD CARD CORRUPTED, PLEASE CHECK'
		[ "$status" -eq 1 ] || fail "exit $status"
		[ ! -e /tmp/umount.log ] || fail 'let go of a card'
		if [ "$mounted" = yes ]; then
			[ ! -e /tmp/mount.log ] || fail 'touched a card'
		else
			tf1_tried_once
		fi
	done
	for frontend in no yes; do
		state="ewub exits $code, TF1 opens, frontend: $frontend"
		reset
		: > /tmp/no-card
		: > /tmp/tf1-opens
		echo "$code" > /tmp/ewub-exit
		if [ "$frontend" = yes ]; then
			slot_card
			expect ''
			[ "$status" -eq 0 ] && grep -qx slot /tmp/frontend.log || fail 'TF1 did not start'
			grep -q ' cannot read or choose from TF2: using TF1$' "$BOOT_LOG" || fail 'not logged'
		else
			expect 'SD CARD CORRUPTED, PLEASE CHECK'
			[ "$status" -eq 1 ] || fail "exit $status"
		fi
		tf1_tried_once
	done
done

state='ewub is not installed'
reset
: > /tmp/no-card
mv /usr/sbin/ewub /tmp/ewub-away
run_session
mv /tmp/ewub-away /usr/sbin/ewub
tried /dev/mmcblk1p1 /dev/mmcblk0p7

state='mounted card with a frontend'
reset
slot_card
: > /tmp/tf2-marked
run_session
[ "$status" -eq 0 ] && grep -qx slot /tmp/frontend.log || fail 'the frontend did not start'
[ ! -e /tmp/ewub.log ] || fail 'asked ewub'

state='chosen, TF2 taken out'
reset
chosen 1234abcd
rm /dev/mmcblk1 /dev/mmcblk1p1 /dev/mmcblk1p2
: > /tmp/no-card
run_session
tried /dev/mmcblk0p7
[ ! -e /tmp/ewub.log ] || fail 'asked ewub'
rm /dev/mmcblk0p7
unset BASEOS_TF2_CID
echo 'ok: only the chosen partition of the chosen card is used, and a marked card is never guessed at'

state='time in ewub'
for seconds in 4.21 ''; do
	reset
	slot_card
	mkdir -p /run/ewub
	echo "$seconds" > /run/ewub/seconds
	run_session
	check_handoff_log "$BOOT_LOG" 1
	if [ -n "$seconds" ]; then
		grep -q ' s Linux to menu (Slot, 4\.21 s in ewub)$' "$BOOT_LOG" || fail "$(cat "$BOOT_LOG")"
	else
		grep -q ' s Linux to menu (Slot)$' "$BOOT_LOG" || fail "$(cat "$BOOT_LOG")"
	fi
done
echo 'ok: the startup line reports the time spent in ewub'

# The vendor exFAT driver takes FAT cards too and loses files on them. Only cards
# that are readable and not FAT may get that far.
mknod /dev/mmcblk0p7 b 179 7
printf '#!/bin/sh\nexec /usr/bin/cmp "$1" "$2" "$3" /tmp/first-sector "$5" "$6"\n' > /usr/local/bin/cmp
chmod 755 /usr/local/bin/cmp
for card in fat unreadable empty exfat; do
	reset
	: > /tmp/no-card
	rm -f /tmp/first-sector
	case "$card" in
		fat) { printf '\353X\220mkdosfs\0\0\002\040'; head -c 498 /dev/zero; } > /tmp/first-sector ;;
		empty) : > /tmp/first-sector ;;
		exfat) { printf '\353v\220EXFAT   '; head -c 501 /dev/zero; } > /tmp/first-sector ;;
	esac
	run_session
	grep -q '^-t vfat ' /tmp/mount.log
	case "$card" in
		exfat) grep -q '^-t exfat ' /tmp/mount.log ;;
		*) ! grep -qE '^-t (auto|exfat) ' /tmp/mount.log ;;
	esac || { echo "FAIL: $card card: $(sort -u /tmp/mount.log)" >&2; exit 1; }
done
rm -f /dev/mmcblk0p7 /usr/local/bin/cmp /tmp/first-sector
echo 'ok: a FAT or unreadable card never reaches the exFAT driver'

for state in ready failed; do
	reset
	slot_card
	nextui_card
	spruce_card
	generic_card binary
	generic_card script
	: > /mnt/sdcard/MinUI.zip
	echo /dev/mmcblk1 > /run/usb-storage-device
	: > "/run/usb-storage-$state"
	echo 'pending expansion diagnostics' > "$EXPANSION_LOG"
	before_card=$(card_snapshot)
	run_session
	[ "$status" -eq 143 ]
	[ ! -e /tmp/frontend.log ] && [ ! -e /tmp/install.log ]
	[ ! -e /tmp/unzip.log ] && [ ! -e /run/boot-frontend-exec ]
	[ ! -e /tmp/mountpoint.log ] && [ ! -e /tmp/mount.log ]
	[ "$(card_snapshot)" = "$before_card" ]
	[ ! -e "$BOOT_LOG" ]
	[ "$(cat "$EXPANSION_LOG")" = 'pending expansion diagnostics' ]
	grep -q ' USB storage mode — frontend intentionally stopped$' "$RAM_LOG"
	no_legacy_logs
	if [ "$state" = ready ]; then
		grep -qx -- '--important -1 USB STORAGE: EJECT BEFORE RESTART' /tmp/splash.log
	else
		grep -qx -- '--important -1 USB STORAGE FAILED: POWER OFF' /tmp/splash.log
		grep -q ' USB storage gadget did not become ready$' "$RAM_LOG"
	fi
done
echo 'ok: USB storage mode blocks card access, installers and all frontends'

# A validated target supplies both clocks; preserve the legacy BOOTTIME marker
# and the first counter sample across frontend respawns.
reset
nextui_card
cat > /usr/sbin/boot-clock <<'EOF'
#!/bin/sh
echo called >> /tmp/counter-calls
echo '2.31 3.414 2.319 5.733'
EOF
chmod 755 /usr/sbin/boot-clock
mkdir -p /run/ewub
echo 4.21 > /run/ewub/seconds
run_session
[ "$status" -eq 0 ]
[ "$(cat /run/boot-frontend-exec)" = 2.31 ]
[ "$(cat /run/boot-clock-handoff)" = '2.31 3.414 2.319 5.733' ]
check_handoff_log "$BOOT_LOG" 1
grep -Eqx '[0-9.]+ Startup: 3\.41 s before Linux, 2\.32 s Linux to menu, 5\.73 s total \(MinUI, 4\.21 s in ewub\)' "$BOOT_LOG"
rm /tmp/update.log
run_session
[ "$status" -eq 0 ]
[ "$(cat /tmp/counter-calls)" = called ]
[ "$(grep -c ' s before Linux, ' "$BOOT_LOG")" -eq 1 ]
echo 'ok: counter stages retain BOOTTIME compatibility and survive respawns'

# Unavailable counters must not prevent the frontend from starting or emit a
# misleading partial stage record. Earlier cases cover an absent helper.
reset
nextui_card
cat > /usr/sbin/boot-clock <<'EOF'
#!/bin/sh
echo 'partial'
exit 1
EOF
run_session
[ "$status" -eq 0 ]
check_handoff_log "$BOOT_LOG" 1
! grep -q ' s before Linux, ' "$BOOT_LOG"
echo 'ok: failed counter sampling falls back to uptime-only handoff'
# The diagnostics helper starts once per boot, in the background, after the
# first handoff, with the log the session chose. Respawns do not start it again.
reset
slot_card
rm -f /usr/sbin/boot-clock
cat > /usr/sbin/baseos-diag <<'EOF'
#!/bin/sh
printf '%s %s\n' "$*" "$BASEOS_BOOT_LOG" >> /tmp/diag.log
EOF
chmod 755 /usr/sbin/baseos-diag
run_session
[ "$status" -eq 0 ]
n=0
while [ ! -s /tmp/diag.log ] && [ "$n" -lt 50 ]; do /bin/sleep 0.1; n=$((n + 1)); done
[ "$(cat /tmp/diag.log)" = "--boot $BOOT_LOG" ]
rm /tmp/update.log
run_session
/bin/sleep 0.3
[ "$(wc -l < /tmp/diag.log)" -eq 1 ]
! grep -q BASEOS_BOOT_LOG /tmp/frontend-env.log
rm /usr/sbin/baseos-diag
echo 'ok: diagnostics start once per boot, after the first handoff'

# The migration guard must short-circuit before executing its helper on all
# later boots. A pending migration runs before confirming a rootfs update.
reset
nextui_card
cat > /usr/sbin/baseos-boot-migrate <<'EOF'
#!/bin/sh
[ ! -e /tmp/update.log ] || exit 90
echo called >> /tmp/migration.log
[ ! -e /tmp/migration-fail ]
EOF
chmod 755 /usr/sbin/baseos-boot-migrate
run_session
[ "$status" -eq 0 ]
[ "$(cat /tmp/migration.log)" = called ]
[ "$(cat /tmp/frontend.log)" = "$(printf 'nextui\nroot=unset\n')" ]
# A card that completed the earlier gzip migration still runs the helper: only
# the boot-pair-v2 marker means the faster pair has been dealt with.
reset
nextui_card
mkdir -p /data/boot-gzip-v1
echo installed > /data/boot-gzip-v1/complete
run_session
[ "$status" -eq 0 ]
[ "$(cat /tmp/migration.log)" = called ]
[ "$(cat /data/boot-gzip-v1/complete)" = installed ]
# Any completion text ends it, including a result that carries a note.
for result in installed already-installed rolled-back 'skipped: target mismatch' \
	'installed; boot0 left unchanged: unexpected magic'; do
	reset
	nextui_card
	mkdir -p /data/boot-pair-v2
	echo "$result" > /data/boot-pair-v2/complete
	run_session
	[ "$status" -eq 0 ] && [ ! -e /tmp/migration.log ]
	[ "$(cat /tmp/frontend.log)" = "$(printf 'nextui\nroot=unset\n')" ]
done
rm -r /data/boot-pair-v2 /data/boot-gzip-v1
reset
nextui_card
echo /dev/mmcblk1 > /run/usb-storage-device
run_session
[ "$status" -eq 143 ] && [ ! -e /tmp/migration.log ]
reset
nextui_card
touch /tmp/migration-fail
run_session
[ "$status" -eq 143 ]
[ ! -e /tmp/update.log ] && [ ! -e /tmp/frontend.log ]
echo 'ok: migration precedes confirmation; completion and maintenance skip it; recovery failure blocks startup'

# An unfinished fast start leaves the latch set. The helper then runs again, but
# not once it has given up, and not while the latch is clear.
rm -f /tmp/migration-fail
mkdir -p /usr/share/baseos/native /data/boot-pair-v2 /data/boot-native-v1
echo installed > /data/boot-pair-v2/complete
echo 0123abcd > /usr/share/baseos/native/generation
printf '#!/bin/sh\ncat /tmp/latch\n' > /usr/sbin/native-health
printf '#!/bin/sh\necho again > /tmp/migration.log\n' > /usr/sbin/baseos-boot-migrate
chmod 755 /usr/sbin/native-health /usr/sbin/baseos-boot-migrate
migration_runs() {
	reset
	slot_card
	rm -f /tmp/migration.log
	echo "$1" > /data/boot-native-v1/done-0123abcd
	echo "0823f549 42535031 $2" > /tmp/latch
	run_session
	[ "$status" -eq 0 ] && [ -e /tmp/migration.log ]
}
migration_runs installed held
migration_runs 'installed; running' held
! migration_runs installed idle
! migration_runs 'gave up after 3 failed attempts' held
! migration_runs 'native boot failed health; the device stays on stock startup' held
rm -r /usr/share/baseos/native /usr/sbin/native-health /usr/sbin/baseos-boot-migrate /data/boot-pair-v2 /data/boot-native-v1
echo 'ok: the helper checks an unfinished fast start again until it gives up'

# No dynamic loader means the /usr/lib image did not mount. Such a boot must
# not confirm an update trial: the rollback counts exactly these boots.
reset
nextui_card
mv /lib/ld-linux-aarch64.so.1 /tmp/loader
run_session
[ ! -e /tmp/update.log ]
mv /tmp/loader /lib/ld-linux-aarch64.so.1
reset
nextui_card
run_session
[ "$status" -eq 0 ] && [ "$(cat /tmp/update.log)" = confirm ]
echo 'ok: a boot without the dynamic loader does not confirm an update trial'

# Earlier cases run without a release file. When present, all launch methods
# inherit its values, including quoted, empty and future metadata fields.
cat > /etc/baseos-release <<'EOF'
# Generated release metadata fixture.
BASEOS=1
BASEOS_PLATFORM=h700
BASEOS_VERSION=0.1.0
BASEOS_BUILD=test-build
BASEOS_TARGET=rg34xxsp
BASEOS_DEVICE=rg34xx
BASEOS_MODEL="Anbernic RG34XX SP"
BASEOS_MODEL_STRING=RG34xxSP
BASEOS_PANEL_ROTATION_CCW=90
BASEOS_WIFI=1
BASEOS_BLUETOOTH=1
BASEOS_FUTURE_FIELD="future value with spaces"
BASEOS_OPTIONAL=
EOF
cat > /tmp/expected-release-env <<'EOF'
BASEOS=1
BASEOS_PLATFORM=h700
BASEOS_VERSION=0.1.0
BASEOS_BUILD=test-build
BASEOS_TARGET=rg34xxsp
BASEOS_DEVICE=rg34xx
BASEOS_MODEL=Anbernic RG34XX SP
BASEOS_MODEL_STRING=RG34xxSP
BASEOS_PANEL_ROTATION_CCW=90
BASEOS_WIFI=1
BASEOS_BLUETOOTH=1
BASEOS_FUTURE_FIELD=future value with spaces
BASEOS_OPTIONAL=
EOF
LC_ALL=C sort /tmp/expected-release-env > /tmp/expected-release-env.sorted
for frontend in slot nextui spruce generic-binary generic-script; do
	reset
	case "$frontend" in
		slot) slot_card ;;
		nextui) nextui_card ;;
		spruce) spruce_card ;;
		generic-binary) generic_card binary ;;
		generic-script) generic_card script ;;
	esac
	BASEOS_TARGET=stale BASEOS_MODEL=stale run_session
	[ "$status" -eq 0 ]
	grep -E '^BASEOS(_[A-Z0-9_]+)?=' /tmp/frontend-env.log \
		| LC_ALL=C sort > /tmp/actual-release-env
	diff -u /tmp/expected-release-env.sorted /tmp/actual-release-env
	! grep -Eq '^(SD|LAUNCH|FRONTEND|LAUNCH_TYPE|INSTALL_FAILED|CARD_MISSING|LOG)=' \
		/tmp/frontend-env.log
	echo "ok: $frontend inherits all release metadata without session-local variables"
done
reset
nextui_card
rm -f /data/update/state
run_session
[ "$status" -eq 0 ] && [ ! -e /tmp/update.log ]
grep -qx 'XDG_CACHE_HOME=/data/cache' /tmp/frontend-env.log
grep -qx 'MESA_SHADER_CACHE_MAX_SIZE=32M' /tmp/frontend-env.log
echo 'ok: steady-state boot without /data/update/state skips baseos-update confirm and exports default cache env'

reset
nextui_card
XDG_CACHE_HOME=/mnt/sdcard/.cache MESA_SHADER_CACHE_MAX_SIZE=64M run_session
[ "$status" -eq 0 ]
grep -qx 'XDG_CACHE_HOME=/mnt/sdcard/.cache' /tmp/frontend-env.log
grep -qx 'MESA_SHADER_CACHE_MAX_SIZE=64M' /tmp/frontend-env.log
echo 'ok: frontend-session preserves caller-supplied cache env overrides'
echo 'frontend session tests passed'
TEST
