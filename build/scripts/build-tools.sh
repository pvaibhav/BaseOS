#!/bin/sh
# Build/fetch the static aarch64 tools for the base OS rootfs:
#   work/tools/busybox        (Alpine busybox-static: init, ash, mount, insmod,
#                              udhcpc, hwclock, getty, poweroff, vi, top, ...)
#   work/tools/bash           (static GNU Bash 5.2 for #!/bin/bash scripts)
#   work/tools/dropbearmulti  (static dropbear + dropbearkey + dbclient + scp)
#   work/tools/curl           (static HTTPS client used by RetroAchievements)
#   work/tools/ca-certificates.crt (TLS trust store)
#   work/tools/fbsplash       (framebuffer boot splash)
#   work/tools/gptgrow        (grow last GPT partition on first boot)
#   work/tools/gptslot        (A/B root-slot geometry + flip for updates)
#   work/tools/charger-wait   (blocking charger recovery input)
#   work/tools/boot-clock     (H700 hardware-counter boot-stage timing)
#   work/tools/native-health  (native boot health acceptance)
#   work/tools/baseos-init    (static C fast-path early init and frontend handoff)
#   work/tools/baseos-regs    (read-only register view for baseos-diag)
#   work/tools/baseos-udevd   (minimal static input udev daemon + hotplug)
#   work/tools/baseos-refresh-calibrate (interactive panel Hz binary-search calibrator)
#   work/tools/axp-off        (cut power at the PMIC; rcK's last step)
#   work/tools/sftp-server    (OpenSSH sftp subsystem child for dropbear)
#   work/tools/e2fsck         (root filesystem repair, run only when flagged)
#   work/tools/ewdbd          (e-waste debug bridge adb daemon, USB-only, static)
#   work/tools/avahi-daemon   (mDNS responder for <hostname>.local, static)
# Must use --platform linux/arm64 so the produced binaries are aarch64 for the
# handheld (native on Apple Silicon; QEMU on Intel hosts).
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
# shellcheck source=build/tools/docker-platform.sh
. "$HERE/build/tools/docker-platform.sh"
. "$HERE/build/tools/common.sh"
tools_image="$(baseos_image tools "$BASEOS_DOCKER_PLATFORM_AARCH64")"
splash_image="$(baseos_image splash "$BASEOS_DOCKER_PLATFORM_AARCH64")"
TOOLS="$HERE/work/tools"
mkdir -p "$TOOLS"
# Do not let obsolete helpers or binaries linger in a reused tools directory.
rm -f "$TOOLS/usb-gadget-watch" "$TOOLS/adbd"

if ! docker image inspect "$BASEOS_GO_IMAGE" >/dev/null 2>&1; then
  docker pull --platform "$BASEOS_DOCKER_PLATFORM_HOST" "$BASEOS_GO_IMAGE"
fi
stamp="$HERE/build/tools/tools-stamp.sh"
inputs="$("$stamp")"
previous=""
if [ -f "$TOOLS/.stamp" ]; then
  previous="$(cat "$TOOLS/.stamp")"
fi

valid_tools() {
  for tool in $1; do
    if ! [ -x "$TOOLS/$tool" ] || ! file -b "$TOOLS/$tool" | grep -qi "aarch64.*statically linked"; then
      echo "missing or invalid static aarch64 binary: $tool" >&2
      return 1
    fi
  done
}

licenses="dropbear/LICENSE bash/COPYING curl/COPYING e2fsprogs/NOTICE openssh/LICENCE
          ewdb/LICENSE ewdb/NOTICE libdaemon/LICENSE avahi/LICENSE"
valid_upstream() {
  valid_tools "$BASEOS_UPSTREAM_TOOLS" || return 1
  [ -s "$TOOLS/ca-certificates.crt" ] || { echo "missing CA bundle" >&2; return 1; }
  for lic in $licenses; do
    [ -s "$TOOLS/licenses/$lic" ] || { echo "missing license $lic" >&2; return 1; }
  done
}

publish_stamp() {
  printf '%s\n' "$1" > "$TOOLS/.stamp.tmp"
  mv "$TOOLS/.stamp.tmp" "$TOOLS/.stamp"
}

upstream="$(printf '%s\n' "$inputs" | grep '^upstream ')"
local_tools="$(printf '%s\n' "$inputs" | grep '^local ')"
if printf '%s\n' "$previous" | grep -Fqx "$upstream" && valid_upstream; then
  echo "Reusing upstream tools"
else
  echo "Building upstream tools"
  rm -f "$TOOLS/.stamp"
  . "$HERE/build/scripts/build-upstream-tools.sh"
  valid_upstream
  current_inputs="$("$stamp")"
  printf '%s\n' "$current_inputs" | grep -Fqx "$upstream" || {
    echo "upstream tool inputs changed during build" >&2; exit 1; }
fi

if printf '%s\n' "$previous" | grep -Fqx "$local_tools" && valid_tools "$BASEOS_LOCAL_TOOLS"; then
  echo "Reusing local tools"
else
  echo "Building local tools"
  # A failed local compile must leave upstream reusable, but rootfs must
  # reject the partial stamp until both groups pass.
  publish_stamp "$upstream"
  . "$HERE/build/scripts/build-local-tools.sh"
  valid_tools "$BASEOS_LOCAL_TOOLS"
fi

current_inputs="$("$stamp")"
[ "$inputs" = "$current_inputs" ] || { echo "tool inputs changed during build" >&2; exit 1; }
publish_stamp "$inputs"
