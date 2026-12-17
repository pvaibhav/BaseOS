#!/bin/sh
# Exercise baseos-init's root-filesystem check in a disposable chroot:
# a writable root is left alone, a clean ro root does zero work, recorded ext4
# errors run e2fsck -y and log the exit status while keeping / ro, and missing
# e2fsck/counter is harmless.
set -eu

HERE="$(cd "$(dirname "$0")/.." && pwd)"
# shellcheck source=build/tools/docker-platform.sh
. "$HERE/build/tools/docker-platform.sh"

docker run --rm -i --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
  -v "$HERE":/repo:ro alpine:3.20 sh -eu <<'TEST'
apk add -q build-base linux-headers busybox-static
gcc -static -Os -Wall -Wextra -Werror -o /tmp/baseos-init /repo/userspace/src/baseos-init.c
! grep -q 'remount,rw' /repo/userspace/src/baseos-init.c /repo/userspace/src/init/*.h \
	|| { echo "FAIL: baseos-init remounts root rw" >&2; exit 1; }

fail() { echo "FAIL: $*" >&2; exit 1; }
setup_chroot() {
	rm -rf /tmp/ch
	mkdir -p /tmp/ch/bin /tmp/ch/usr/sbin /tmp/ch/proc/sys/kernel/random /tmp/ch/sys/fs/ext4/mmcblk0p5 \
		/tmp/ch/sys/class/power_supply/axp2202-battery /tmp/ch/dev /tmp/ch/run /tmp/ch/tmp /tmp/ch/var /tmp/ch/data /tmp/ch/mnt
	cp /bin/busybox.static /tmp/ch/bin/busybox
	ln -s /bin/busybox /tmp/ch/bin/sh
	cp /tmp/baseos-init /tmp/ch/usr/sbin/baseos-init
	printf '0\n' > /tmp/ch/sys/class/power_supply/axp2202-battery/boot_mode
	printf '1.00 0\n' > /tmp/ch/proc/uptime
	printf '11111111-2222-3333-4444-555555555555\n' > /tmp/ch/proc/sys/kernel/random/uuid
	printf 'test-boot\n' > /tmp/ch/proc/sys/kernel/random/boot_id
	: > /tmp/ch/dev/null
	: > /tmp/ch/dev/urandom
}
fsck_stub() {
	printf '#!/bin/sh\nprintf "e2fsck %%s\\n" "$*" >> /run/events\nexit %s\n' "$1" > /tmp/ch/usr/sbin/e2fsck
	chmod 755 /tmp/ch/usr/sbin/e2fsck
}
run() {
	: > /tmp/ch/run/events
	: > /tmp/ch/dev/kmsg
	chroot /tmp/ch /usr/sbin/baseos-init sysinit
}

# A root already mounted writable is left alone.
setup_chroot
printf 'rootfs / rootfs rw 0 0\n/dev/mmcblk0p5 / ext4 rw,noatime,data=ordered 0 0\ndev /dev devtmpfs rw 0 0\n' > /tmp/ch/proc/mounts
echo 3 > /tmp/ch/sys/fs/ext4/mmcblk0p5/errors_count
fsck_stub 0
run
[ ! -s /tmp/ch/run/events ] || fail "writable root was touched: $(cat /tmp/ch/run/events)"
[ ! -s /tmp/ch/dev/kmsg ] || fail "writable root logged a message"
echo 'ok: a root the initramfs already mounted writable is left alone'

# Kernel-mounted, clean: stays read-only with no e2fsck or remount.
printf 'rootfs / rootfs rw 0 0\n/dev/root / ext4 ro,relatime,data=ordered 0 0\ndev /dev devtmpfs rw 0 0\n' > /tmp/ch/proc/mounts
echo 0 > /tmp/ch/sys/fs/ext4/mmcblk0p5/errors_count
run
[ ! -s /tmp/ch/run/events ] || fail "clean ro root ran unexpected commands: $(cat /tmp/ch/run/events)"
[ ! -s /tmp/ch/dev/kmsg ] || fail "clean ro boot logged a message"
echo 'ok: a clean kernel-mounted root stays read-only with zero work'

# Recorded errors: check and log, still staying read-only.
echo 3 > /tmp/ch/sys/fs/ext4/mmcblk0p5/errors_count
run
[ "$(cat /tmp/ch/run/events)" = 'e2fsck -y /dev/mmcblk0p5' ] || fail "flagged root: $(cat /tmp/ch/run/events)"
grep -q 'had 3 recorded errors; e2fsck exit 0' /tmp/ch/dev/kmsg || fail "check not reported"
for status in 1 3 4 8; do
	fsck_stub "$status"
	run
	[ "$(cat /tmp/ch/run/events)" = 'e2fsck -y /dev/mmcblk0p5' ] || fail "exit $status: $(cat /tmp/ch/run/events)"
	grep -q "e2fsck exit $status" /tmp/ch/dev/kmsg || fail "exit $status not reported"
done
echo 'ok: recorded errors run e2fsck, log exit status, and leave root read-only'

# Missing checker or unreadable counter does not fail.
rm /tmp/ch/usr/sbin/e2fsck
run
[ ! -s /tmp/ch/run/events ] || fail "missing checker ran commands: $(cat /tmp/ch/run/events)"
fsck_stub 1
rm /tmp/ch/sys/fs/ext4/mmcblk0p5/errors_count
run
[ ! -s /tmp/ch/run/events ] || fail "missing counter ran commands: $(cat /tmp/ch/run/events)"
echo 'ok: missing checker or error counter leaves ro root cleanly intact'
TEST

# Read-only root must pre-create /mnt/boot so tools like NextUI Bootlogo.pak
# can run `mkdir -p /mnt/boot/` and mount /dev/mmcblk0p2 without writing to /.
TMP="$(mktemp -d)"
trap 'chmod -R u+w "$TMP" 2>/dev/null || :; rm -rf "$TMP"' EXIT HUP INT TERM
fail() { echo "FAIL: $*" >&2; exit 1; }
awk '/## 1\. FHS skeleton/{copy=1; next} /## 2\. BusyBox/{copy=0} copy' "$HERE/build/scripts/build-rootfs.sh" > "$TMP/fhs-skeleton"
grep -q 'mkdir -p' "$TMP/fhs-skeleton" || fail "build-rootfs.sh FHS skeleton block not found"
R="$TMP/rootfs"
mkdir -p "$R"
R="$R" sh -eu "$TMP/fhs-skeleton"
chmod 555 "$R/mnt"
[ -d "$R/mnt/boot" ] && [ ! -L "$R/mnt/boot" ] || fail "rootfs skeleton is missing /mnt/boot directory"
mkdir -p "$R/mnt/boot/" || fail "mkdir -p /mnt/boot/ failed under read-only /mnt"
echo 'ok: rootfs skeleton pre-creates /mnt/boot for read-only root'
echo 'root mount tests passed'
