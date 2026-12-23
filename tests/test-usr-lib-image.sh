#!/bin/sh
# Exercise baseos-init's /usr/lib squashfs image handling in a disposable chroot:
# a bare tree is left alone, a directory at the image path is ignored, a failed
# mount is reported to /dev/kmsg without stopping startup, and only static code
# (baseos-init + static e2fsck) runs before mount_usr_lib().
set -eu

HERE="$(cd "$(dirname "$0")/.." && pwd)"
# shellcheck source=build/tools/docker-platform.sh
. "$HERE/build/tools/docker-platform.sh"

container_image="$(baseos_image regression)"
docker run --rm -i --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
  -v "$HERE":/repo:ro "$container_image" sh -eu <<'TEST'
gcc -static -Os -Wall -Wextra -Werror -o /tmp/baseos-init /repo/rootfs/src/baseos-init.c
file /tmp/baseos-init | grep -q 'statically linked' || { echo "FAIL: baseos-init must be static"; exit 1; }
grep -q 'mount(loop_path, "/usr/lib", "squashfs", MS_RDONLY | MS_NODEV | MS_NOSUID, NULL)' /repo/rootfs/src/init/mount.h \
	|| { echo "FAIL: mount_usr_lib missing read-only squashfs mount flags"; exit 1; }

fail() { echo "FAIL: $*" >&2; exit 1; }
setup_chroot() {
	rm -rf /tmp/ch
	mkdir -p /tmp/ch/usr/sbin /tmp/ch/usr/lib /tmp/ch/usr/share/baseos \
		/tmp/ch/proc/sys/kernel/random /tmp/ch/sys/class/power_supply/axp2202-battery \
		/tmp/ch/dev /tmp/ch/run /tmp/ch/tmp /tmp/ch/var /tmp/ch/data /tmp/ch/mnt
	cp /tmp/baseos-init /tmp/ch/usr/sbin/baseos-init
	printf '0\n' > /tmp/ch/sys/class/power_supply/axp2202-battery/boot_mode
	printf '/dev/mmcblk0p5 / ext4 rw 0 0\ndev /dev devtmpfs rw 0 0\n' > /tmp/ch/proc/mounts
	printf '1.00 0\n' > /tmp/ch/proc/uptime
	printf '11111111-2222-3333-4444-555555555555\n' > /tmp/ch/proc/sys/kernel/random/uuid
	printf 'test-boot\n' > /tmp/ch/proc/sys/kernel/random/boot_id
	: > /tmp/ch/dev/null
	: > /tmp/ch/dev/urandom
}
run() {
	: > /tmp/ch/dev/kmsg
	chroot /tmp/ch /usr/sbin/baseos-init sysinit
}

# A bare tree keeps its libraries in the directory: nothing to mount.
setup_chroot
run
[ ! -s /tmp/ch/dev/kmsg ] || fail "a bare tree logged a message: $(cat /tmp/ch/dev/kmsg)"
echo 'ok: a rootfs without the image file is left alone'

# A directory of that name is not an image.
mkdir /tmp/ch/usr/share/baseos/usr-lib.sqfs
run
[ ! -s /tmp/ch/dev/kmsg ] || fail "a directory at usr-lib.sqfs logged a message"
rmdir /tmp/ch/usr/share/baseos/usr-lib.sqfs

# A failed mount (e.g. missing /dev/loop-control) is reported and does not stop startup.
: > /tmp/ch/usr/share/baseos/usr-lib.sqfs
run || fail "a failed /usr/lib mount stopped startup"
grep -q 'the /usr/lib image did not mount' /tmp/ch/dev/kmsg || fail "failed mount not reported"
echo 'ok: a failed mount is reported and startup continues'

# Only static programs run before mount_usr_lib() in run_sysinit().
awk '/static int run_sysinit\(void\)/{inside=1} /mount_usr_lib\(\);/{exit} inside' /repo/rootfs/src/baseos-init.c \
	| grep -E 'execv\(|run_cmd_wait|spawn_detached' \
	&& fail "external command launched before mount_usr_lib()" || true
echo 'ok: only static baseos-init and static e2fsck run before the /usr/lib mount'
echo '/usr/lib image tests passed'
TEST
