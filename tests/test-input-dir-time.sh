#!/bin/sh
# Exercise baseos-init's /dev/input mtime fix in a disposable chroot:
# a directory whose modification time is zero (as the kernel leaves it when the
# gamepad registers within the first second) gets time 1, and a missing path is
# left missing.
set -eu

HERE="$(cd "$(dirname "$0")/.." && pwd)"
# shellcheck source=build/tools/docker-platform.sh
. "$HERE/build/tools/docker-platform.sh"

container_image="$(baseos_image regression)"
docker run --rm -i --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
  -v "$HERE":/repo:ro "$container_image" sh -eu <<'TEST'
gcc -static -Os -Wall -Wextra -Werror -o /tmp/baseos-init /repo/rootfs/src/baseos-init.c

# It must run once /dev is mounted and before GPU, updater, or background services.
line=$(grep -n 'utimensat(AT_FDCWD, "/dev/input"' /repo/rootfs/src/baseos-init.c | head -1 | cut -d: -f1)
mounted=$(grep -n 'mount("dev", "/dev", "devtmpfs"' /repo/rootfs/src/baseos-init.c | head -1 | cut -d: -f1)
first_program=$(grep -n 'mali_kbase\.ko' /repo/rootfs/src/baseos-init.c | head -1 | cut -d: -f1)
[ -n "$line" ] && [ -n "$mounted" ] && [ -n "$first_program" ] \
	&& [ "$mounted" -lt "$line" ] && [ "$line" -lt "$first_program" ] \
	|| { echo "FAIL: /dev/input time is set at line $line, outside $mounted..$first_program"; exit 1; }

rm -rf /tmp/ch
mkdir -p /tmp/ch/usr/sbin /tmp/ch/proc/sys/kernel/random /tmp/ch/sys/class/power_supply/axp2202-battery \
	/tmp/ch/dev/input /tmp/ch/run /tmp/ch/tmp /tmp/ch/var /tmp/ch/data /tmp/ch/mnt
cp /tmp/baseos-init /tmp/ch/usr/sbin/baseos-init
printf '0\n' > /tmp/ch/sys/class/power_supply/axp2202-battery/boot_mode
printf '/dev/mmcblk0p5 / ext4 rw 0 0\ndev /dev devtmpfs rw 0 0\n' > /tmp/ch/proc/mounts
printf '1.00 0\n' > /tmp/ch/proc/uptime
printf '11111111-2222-3333-4444-555555555555\n' > /tmp/ch/proc/sys/kernel/random/uuid
printf 'test-boot\n' > /tmp/ch/proc/sys/kernel/random/boot_id
: > /tmp/ch/dev/null
: > /tmp/ch/dev/urandom

for start in 0 1 1791938430; do
	touch -d "@$start" /tmp/ch/dev/input
	[ "$(stat -c %Y /tmp/ch/dev/input)" = "$start" ]
	chroot /tmp/ch /usr/sbin/baseos-init sysinit
	[ "$(stat -c %Y /tmp/ch/dev/input)" = 1 ] \
		|| { echo "FAIL: time $start became $(stat -c %Y /tmp/ch/dev/input)"; exit 1; }
done
echo 'ok: a zero time becomes 1, the value a stock boot has'

# Without the directory nothing may appear in its place: a file of that name
# would stop the kernel from creating the directory for a later device.
rmdir /tmp/ch/dev/input
chroot /tmp/ch /usr/sbin/baseos-init sysinit
[ ! -e /tmp/ch/dev/input ] || { echo 'FAIL: baseos-init created something at the missing path'; exit 1; }
echo 'ok: a missing directory is left missing'
echo '/dev/input time tests passed'
TEST
