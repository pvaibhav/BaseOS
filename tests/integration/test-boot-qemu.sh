#!/bin/sh
# Userspace boot smoke test: run the assembled rootfs as an initramfs under
# QEMU (generic aarch64 virt machine, Alpine linux-virt kernel) so busybox
# /init -> inittab -> baseos-init sysinit -> baseos-init frontend executes for
# real. Hardware steps (insmod, /data ext4, SD mount, ttyS0 getty) fail
# gracefully by design; this validates the init plumbing, not the drivers.
# Only the disposable guest reports both init stages and powers itself down.
#
# The container runs on the *host* Docker platform so qemu-system-aarch64 is
# a native host binary. On Intel Macs this avoids nested emulation (arm64
# container under QEMU-user running qemu-system under TCG), which is too
# slow to reach the marker within the timeout. The guest kernel is always
# aarch64 linux-virt, pinned in the QEMU image.
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
# shellcheck source=build/tools/docker-platform.sh
. "$HERE/build/tools/docker-platform.sh"
TARGET="${1:?usage: $0 <target>}"
[ "$#" -eq 1 ] || { echo "usage: $0 <target>" >&2; exit 2; }
baseos_python "$HERE/build/tools/device_profile.py" shell "$TARGET" >/dev/null
WORK="$HERE/work/$TARGET"
[ -f "$WORK/rootfs.tar" ] || { echo "missing $WORK/rootfs.tar (run build-rootfs.sh $TARGET)"; exit 1; }

container_image="$(baseos_image qemu)"
docker run --rm --network=none --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
  -v "$WORK":/work:ro -v "$HERE/tests/integration/check-qemu-boot.sh":/check-boot.sh:ro \
  -e TARGET="$TARGET" "$container_image" sh -euc '

  R=/tmp/r; mkdir -p "$R"
  tar -xf /work/rootfs.tar -C "$R"
  # BusyBox can schedule the once and respawn entries concurrently.
  echo "::once:/bin/sh -c \"echo BASEOS-USERSPACE-BOOT-OK-$TARGET. > /dev/console && touch /run/sysinit-ok\"" >> "$R/etc/inittab"
  sed -i "/^select_boot_log$/a while [ ! -f /run/sysinit-ok ]; do sleep 1; done; echo BASEOS-FRONTEND-OK-$TARGET. > /dev/console; /usr/bin/busybox poweroff -f" "$R/usr/sbin/frontend-session"
  (cd "$R" && find . | cpio -o -H newc 2>/dev/null | gzip -1) > /tmp/rootfs.cpio.gz

  status=0
  timeout -s KILL 60 qemu-system-aarch64 \
    -M virt -cpu cortex-a53 -smp 2 -m 512 \
    -kernel /boot/vmlinuz-virt -initrd /tmp/rootfs.cpio.gz \
    -append "rdinit=/init console=ttyAMA0 loglevel=4 panic=-1" \
    -nographic -no-reboot > /tmp/boot.log 2>&1 || status=$?

  echo "=== userspace-relevant console lines ==="
  grep -aE "BASEOS|init|baseos-init|frontend|getty|panic|Kernel panic|not found|can.t" /tmp/boot.log | head -20 || true
  sh /check-boot.sh "$TARGET" /tmp/boot.log "$status"
'
