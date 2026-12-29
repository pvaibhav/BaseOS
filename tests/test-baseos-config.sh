#!/bin/sh
# Parser and actual boot/update mount blocks, run on files and command stubs.
# Compatible with BusyBox ash; no device, privileges or real hostname changes.
set -eu

HERE="$(cd "$(dirname "$0")/.." && pwd)"
SCRIPT="$HERE/rootfs/overlay/usr/sbin/baseos-config"
INIT_C="$HERE/rootfs/src/baseos-init.c"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
mkdir -p "$TMP/run" "$TMP/bin" "$TMP/sdcard" "$TMP/tf1-data" "$TMP/system"
export BASEOS_SHADOW_DEFAULT="$HERE/rootfs/overlay/etc/shadow"
export BASEOS_MKPASSWD_BIN="$TMP/bin/mkpasswd"
export BASEOS_RUN_ROOT="$TMP/run"
export BASEOS_RELEASE_FILE="$TMP/release"
export BASEOS_HOSTNAME_BIN="$TMP/bin/hostname"
export BASEOS_TEST_LOG="$TMP/events"
export BASEOS_TEST_TMP="$TMP"
export PATH="$TMP/bin:$PATH"
printf 'BASEOS_TARGET=RG34xxSP\nBASEOS_MODEL_STRING=RG34xxSP\n' > "$TMP/release"

fail() { echo "FAIL: $*" >&2; exit 1; }
cat > "$TMP/bin/hostname" <<'EOF'
#!/bin/sh
[ "$#" -eq 1 ] || exit 1
printf 'hostname %s\n' "$1" >> "$BASEOS_TEST_LOG"
EOF
chmod 755 "$TMP/bin/hostname"

cat > "$TMP/bin/mkpasswd" <<'EOF'
#!/bin/sh
[ "$*" = '-m sha512 -P 0' ] || exit 1
cat > "$BASEOS_TEST_TMP/password-input"
printf '$6$fixture$hash\n'
EOF
chmod 755 "$TMP/bin/mkpasswd"

reset_runtime() { rm -f "$TMP/run"/*; : > "$TMP/events"; }
apply() { reset_runtime; sh "$SCRIPT" "$@"; }
check_runtime() {
	[ "$(cat "$TMP/run/hostname")" = "$1" ] || fail "runtime hostname: $1"
	printf '127.0.0.1 localhost %s\n::1 localhost\n' "$1" > "$TMP/want"
	cmp -s "$TMP/want" "$TMP/run/hosts" || fail "runtime hosts: $1"
	printf 'hostname=%s\nmdns=%s\nheadphone_pop_fix=%s\n' "$1" "$2" "${3:-false}" > "$TMP/want"
	cmp -s "$TMP/want" "$TMP/run/baseos.conf" || fail "effective settings: $1/$2"
	[ "$(grep '^hostname ' "$TMP/events")" = "hostname $1" ] \
		|| fail "hostname must be applied exactly once"
}

# Defaults apply for missing files, missing keys and commented template values.
apply
check_runtime rg34xxsp true
apply "$TMP/missing"
check_runtime rg34xxsp true
apply "$HERE/rootfs/assets/baseos.conf"
check_runtime rg34xxsp true
printf 'mdns=false\n' > "$TMP/config"
apply "$TMP/config"
check_runtime rg34xxsp false
printf 'hostname=BaseOS\n' > "$TMP/config"
apply "$TMP/config"
check_runtime BaseOS true

# Headphone retention is strictly opt-in; malformed later duplicates reset it.
printf ' headphone_pop_fix = true # opt in\r\n' > "$TMP/config"
apply "$TMP/config"
check_runtime rg34xxsp true true
for value in false '' True 1 yes 'true false' '$(touch config-executed)'; do
	printf 'headphone_pop_fix=true\nheadphone_pop_fix=%s\n' "$value" > "$TMP/config"
	(cd "$TMP"; apply "$TMP/config")
	check_runtime rg34xxsp true false
done
[ ! -e "$TMP/config-executed" ] || fail "headphone setting executed shell code"

# Passwords are literal data, including #, = and shell metacharacters.
printf '%s\r\n' 'ssh_password=  secret#=$(touch nope)  ' > "$TMP/config"
apply "$TMP/config"
check_runtime rg34xxsp true
[ "$(cat "$TMP/password-input")" = 'secret#=$(touch nope)' ] || fail 'password parsing'
grep -q '^root:\$6\$fixture\$hash:' "$TMP/run/shadow" || fail 'root hash'
[ "$(ls -l "$TMP/run/shadow" | cut -c1-10)" = '-rw-------' ] || fail 'shadow permissions'
grep -v '^root:' "$BASEOS_SHADOW_DEFAULT" > "$TMP/accounts-want"
grep -v '^root:' "$TMP/run/shadow" > "$TMP/accounts-got"
cmp "$TMP/accounts-want" "$TMP/accounts-got" || fail 'other accounts changed'
printf 'ssh_password=first\nssh_password=\n' > "$TMP/config"
apply "$TMP/config"
cmp "$BASEOS_SHADOW_DEFAULT" "$TMP/run/shadow" || fail 'empty restores default'
apply
cmp "$BASEOS_SHADOW_DEFAULT" "$TMP/run/shadow" || fail 'missing restores default'

# The exact model ID preserves variant names and is normalized to lowercase.
for target in $(sed -n 's/      "id": "\([^"]*\)",/\1/p' "$HERE/devices.json"); do
	printf 'BASEOS_TARGET=%s\n' "$(printf '%s' "$target" | tr 'a-z' 'A-Z')" > "$TMP/release"
	apply
	check_runtime "$target" true
done
printf 'BASEOS_TARGET=bad model\n' > "$TMP/release"
apply
check_runtime baseos true
rm "$TMP/release"
apply
check_runtime baseos true
printf 'BASEOS_TARGET=RG34xxSP\n' > "$TMP/release"

# Whitespace/comments/CRLF work without accepting internal hostname whitespace.
printf ' # comment\r\n\thostname \t= My-RG34xxSP \t# name\r\n mdns = false\r\nunknown=ignored\r\n' > "$TMP/config"
cp "$TMP/config" "$TMP/original"
apply "$TMP/config"
check_runtime My-RG34xxSP false
cmp -s "$TMP/config" "$TMP/original" || fail "card settings were modified"
printf 'hostname=LastLine' > "$TMP/config"
apply "$TMP/config"
check_runtime LastLine true

printf '\357\273\277hostname=First\nmdns=false\n' > "$TMP/config"
apply "$TMP/config"
check_runtime First false
printf '\357\273\277# hostname=First\nmdns=false\n' > "$TMP/config"
apply "$TMP/config"
check_runtime rg34xxsp false

name63="$(printf '%063d' 0 | tr 0 a)"
printf 'hostname=%s\n' "$name63" > "$TMP/config"
apply "$TMP/config"
check_runtime "$name63" true
for invalid in '' '-bad' 'bad-' '--help' 'two words' 'two	tabs' 'bad.name' \
	'bad_name' 'bad/name' 'bad=name' 'é' "${name63}a"; do
	printf 'hostname=%s\nmdns=false\n' "$invalid" > "$TMP/config"
	apply "$TMP/config"
	check_runtime rg34xxsp false
done
for invalid in '' 'False' '0' 'yes' 'false true'; do
	printf 'hostname=9\nmdns=%s\n' "$invalid" > "$TMP/config"
	apply "$TMP/config"
	check_runtime 9 true
done

# Unknown keys and shell-looking values are inert. An invalid later duplicate
# restores that key's default, without changing the other key.
cat > "$TMP/config" <<'EOF'
hostname=First
hostname=$(touch config-executed)
mdns=false
mdns=false; touch config-executed
anything=`touch config-executed`
EOF
(cd "$TMP"; apply "$TMP/config")
check_runtime rg34xxsp true
[ ! -e "$TMP/config-executed" ] || fail "card contents were executed"
printf 'hostname=First\nhostname=Last\nmdns=false\n' > "$TMP/config"
apply "$TMP/config"
check_runtime Last false

# Exercise baseos-init's real config caching, stamp invalidation, USB storage
# mode, and failed USB-prepare fallback in a disposable chroot.
. "$HERE/build/tools/docker-platform.sh"
container_image="$(baseos_image regression)"
docker run --rm -i --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
  -v "$HERE":/repo:ro "$container_image" sh -eu <<'CHROOT_TEST'
gcc -static -Os -Wall -Wextra -Werror -o /tmp/baseos-init /repo/rootfs/src/baseos-init.c

fail() { echo "FAIL: $*" >&2; exit 1; }
rm -rf /tmp/ch
mkdir -p /tmp/ch/bin /tmp/ch/usr/sbin /tmp/ch/usr/share/baseos /tmp/ch/etc \
	/tmp/ch/proc/sys/kernel/random /tmp/ch/sys/class/power_supply/axp2202-battery \
	/tmp/ch/dev /tmp/ch/run /tmp/ch/tmp /tmp/ch/var /tmp/ch/data /tmp/ch/mnt/sdcard
cp /bin/busybox.static /tmp/ch/bin/busybox
for cmd in sh cat grep sed tr mv cp rm mkdir mkpasswd chmod; do
	ln -s /bin/busybox "/tmp/ch/bin/$cmd"
done
cp /tmp/baseos-init /tmp/ch/usr/sbin/baseos-init
printf '0\n' > /tmp/ch/sys/class/power_supply/axp2202-battery/boot_mode
printf '/dev/mmcblk0p5 / ext4 rw 0 0\ndev /dev devtmpfs rw 0 0\n' > /tmp/ch/proc/mounts
printf '1.00 0\n' > /tmp/ch/proc/uptime
printf '11111111-2222-3333-4444-555555555555\n' > /tmp/ch/proc/sys/kernel/random/uuid
printf 'test-boot\n' > /tmp/ch/proc/sys/kernel/random/boot_id
printf 'BASEOS_TARGET=rg34xxsp\nBASEOS_BUILD=build-1\n' > /tmp/ch/etc/baseos-release
printf 'root:default-hash-1:0:0:99999:7:::\n' > /tmp/ch/usr/share/baseos/shadow
: > /tmp/ch/dev/null
: > /tmp/ch/dev/urandom

cat > /tmp/ch/usr/sbin/baseos-config <<'EOF'
#!/bin/sh
printf 'config %s\n' "$1" >> /run/events
printf 'rg34xxsp\n' > /run/hostname
printf '127.0.0.1 localhost rg34xxsp\n::1 localhost\n' > /run/hosts
printf 'hostname=rg34xxsp\nmdns=true\nheadphone_pop_fix=false\n' > /run/baseos.conf
cp /usr/share/baseos/shadow /run/shadow
EOF
cat > /tmp/ch/usr/sbin/baseos-update <<'EOF'
#!/bin/sh
printf 'update %s\n' "$*" >> /run/events
EOF
cat > /tmp/ch/usr/sbin/usb-storage-mode <<'EOF'
#!/bin/sh
printf 'usb %s\n' "$*" >> /run/events
[ ! -e /tmp/usb-fail ] || exit 1
: > /run/usb-storage-device
EOF
chmod 755 /tmp/ch/usr/sbin/baseos-config /tmp/ch/usr/sbin/baseos-update /tmp/ch/usr/sbin/usb-storage-mode

run_boot() {
	rm -rf /tmp/ch/run/*
	chroot /tmp/ch /usr/sbin/baseos-init sysinit
}

# First boot populates caches and stamp synchronously.
run_boot
grep -qx 'config /dev/null' /tmp/ch/run/events || fail "first boot did not run baseos-config"
[ -s /tmp/ch/data/baseos-config.cache ] && [ -s /tmp/ch/data/baseos-shadow.cache ] && [ -s /tmp/ch/data/baseos-config.stamp ] \
	|| fail "first boot did not persist config/shadow caches and stamp"
grep -qx 'hostname=rg34xxsp' /tmp/ch/run/baseos.conf || fail "runtime config missing"
grep -qx 'root:default-hash-1:0:0:99999:7:::' /tmp/ch/run/shadow || fail "runtime shadow missing"

# Second unchanged boot uses cache without spawning baseos-config.
run_boot
[ ! -e /tmp/ch/run/events ] || fail "unchanged warm boot should hit cache: $(cat /tmp/ch/run/events)"
grep -qx 'hostname=rg34xxsp' /tmp/ch/run/baseos.conf || fail "cached runtime config missing"
grep -qx 'root:default-hash-1:0:0:99999:7:::' /tmp/ch/run/shadow || fail "cached runtime shadow missing"

# Build update or default shadow change invalidates the stamp immediately.
printf 'BASEOS_TARGET=rg34xxsp\nBASEOS_BUILD=build-2\n' > /tmp/ch/etc/baseos-release
printf 'root:default-hash-2:0:0:99999:7:::\n' > /tmp/ch/usr/share/baseos/shadow
run_boot
grep -qx 'config /dev/null' /tmp/ch/run/events || fail "build/shadow change did not invalidate cache"
grep -qx 'root:default-hash-2:0:0:99999:7:::' /tmp/ch/run/shadow || fail "updated shadow not applied"

# Missing shadow cache invalidates the fast path even when stamp matches.
rm -f /tmp/ch/data/baseos-shadow.cache
run_boot
grep -qx 'config /dev/null' /tmp/ch/run/events || fail "missing shadow cache did not refresh"
[ -s /tmp/ch/data/baseos-shadow.cache ] || fail "shadow cache was not restored"

# USB storage mode uses /dev/null and skips baseos-update apply.
: > /tmp/ch/mnt/sdcard/test.bosupd
rm -rf /tmp/ch/run/*
: > /tmp/ch/run/boot-menu-held
chroot /tmp/ch /usr/sbin/baseos-init sysinit
grep -qx 'usb prepare' /tmp/ch/run/events || fail "USB storage prepare not called"
grep -qx 'config /dev/null' /tmp/ch/run/events || fail "USB storage mode did not pass /dev/null to config"
! grep -q '^update apply' /tmp/ch/run/events || fail "USB storage mode ran baseos-update apply"

# Failed USB storage prepare still falls through to normal boot config and update.
: > /tmp/ch/tmp/usb-fail
rm -rf /tmp/ch/run/*
: > /tmp/ch/run/boot-menu-held
chroot /tmp/ch /usr/sbin/baseos-init sysinit
grep -qx 'usb prepare' /tmp/ch/run/events || fail "failed USB prepare not attempted"
grep -qx 'update apply' /tmp/ch/run/events || fail "failed USB prepare did not fall through to normal update scan"
grep -qx 'hostname=rg34xxsp' /tmp/ch/run/baseos.conf || fail "failed USB prepare skipped runtime config"
CHROOT_TEST

# Exercise the actual update scan and cleanup too. Only its block-device check
# is adapted to a regular fixture, allowing a privilege-free fallback mount.
# Keep the shared logger's writes inside the same fixture on the host.
cat > "$TMP/bin/mount" <<'EOF'
#!/bin/sh
printf 'mount %s\n' "$*" >> "$BASEOS_TEST_LOG"
[ "$#" -eq 6 ] && [ "$1 $2 $3 $4 $5" = "-t vfat -o ro $BASEOS_TEST_TMP/tf1" ] || exit 2
printf '%s %s vfat ro 0 0\n' "$5" "$6" >> "$BASEOS_TEST_TMP/mounts"
EOF
cat > "$TMP/bin/umount" <<'EOF'
#!/bin/sh
printf 'umount %s\n' "$*" >> "$BASEOS_TEST_LOG"
awk -v mnt="$1" '$2 != mnt' "$BASEOS_TEST_TMP/mounts" > "$BASEOS_TEST_TMP/mounts.new"
mv "$BASEOS_TEST_TMP/mounts.new" "$BASEOS_TEST_TMP/mounts"
EOF
chmod 755 "$TMP/bin/mount" "$TMP/bin/umount"
mkdir -p "$TMP/data"
sed -e "s|/data/|$TMP/data/|g" \
	-e "s|/tmp/baseos-boot.log|$TMP/baseos-boot.log|g" \
	-e "s|/mnt/sdcard|$TMP/sdcard|g" \
	-e "s|/run/usb-storage-device|$TMP/usb-storage-device|g" \
	"$HERE/rootfs/overlay/usr/share/baseos/boot-log.sh" > "$TMP/boot-log.sh"
sed '/^# One-time migration/,$d' "$HERE/rootfs/overlay/usr/sbin/baseos-update" \
	| sed -e "s|/dev/mmcblk0p7|$TMP/tf1|g" \
		-e "s|/usr/share/baseos/boot-log.sh|$TMP/boot-log.sh|g" \
		-e "s|/mnt/sdcard|$TMP/sdcard|g" -e "s|/tmp/.baseos-own|$TMP/own|g" \
		-e "s|/proc/mounts|$TMP/mounts|g" \
		-e "s|/run/usb-storage-device|$TMP/usb-storage-device|g" \
		-e 's/\[ -b "\$OWN_FAT" \]/[ -f "$OWN_FAT" ]/' > "$TMP/update-scan"
cat >> "$TMP/update-scan" <<'EOF'
scan_dirs
printf '%s\n' "$DIRS" > "$BASEOS_TEST_TMP/dirs"
cleanup
EOF
: > "$TMP/tf1"
printf '%s/tf1 %s/sdcard vfat rw 0 0\n' "$TMP" "$TMP" > "$TMP/mounts"
reset_runtime
sh "$TMP/update-scan"
[ "$(cat "$TMP/dirs")" = "$TMP/sdcard" ] || fail "update repeated TF1 frontend directory"
[ ! -s "$TMP/events" ] || fail "update remounted TF1 frontend"
printf '%s/tf1 %s/system vfat ro 0 0\n' "$TMP" "$TMP" > "$TMP/mounts"
sh "$TMP/update-scan"
[ "$(cat "$TMP/dirs")" = "$TMP/sdcard $TMP/system" ] || fail "update missed config mount"
[ ! -s "$TMP/events" ] || fail "update changed a mount it did not own"
: > "$TMP/mounts"
sh "$TMP/update-scan"
[ "$(cat "$TMP/dirs")" = "$TMP/sdcard $TMP/own" ] || fail "standalone update fallback"
printf 'mount -t vfat -o ro %s/tf1 %s/own\numount %s/own\n' "$TMP" "$TMP" "$TMP" > "$TMP/want"
cmp -s "$TMP/want" "$TMP/events" || fail "standalone update mount cleanup"
: > "$TMP/usb-storage-device"
reset_runtime
sh "$TMP/update-scan"
[ ! -s "$TMP/events" ] || fail "standalone update touched USB-exported storage"
[ -z "$(cat "$TMP/dirs")" ] || fail "standalone update scanned USB-exported storage"

# Keep the charger and USB decisions before settings, and services after them.
line_of() { grep -nF "$1" "$INIT_C" | tail -1 | cut -d: -f1; }
charger="$(line_of '"/usr/sbin/baseos-charger"')"
storage="$(line_of '"/usr/sbin/usb-storage-mode", "prepare"')"
config="$(line_of 'resolve_config(conf_path)')"
audio="$(line_of '"/lib/modules/h700_speaker_amp.ko"')"
services="$(line_of 'spawn_background_services(')"
[ "$config" -lt "$audio" ] && [ "$audio" -lt "$services" ] || fail "audio configuration order"
[ "$charger" -lt "$storage" ] && [ "$storage" -lt "$config" ] && [ "$config" -lt "$services" ] \
	|| fail "boot ordering"
! grep -Eq 'rename-hostname|rename_hostname|RENAMED|/bin/hostname|avahi-daemon' \
	"$INIT_C" "$HERE/rootfs/src/init"/*.h \
	|| fail "obsolete hostname or mDNS boot path"

echo "baseos-config tests passed"
