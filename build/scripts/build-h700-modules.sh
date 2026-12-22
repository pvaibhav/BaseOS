#!/bin/sh
# Build the audited out-of-tree H700 kernel modules against the target's vendor
# config and recovered symbol versions.
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
# shellcheck source=build/tools/docker-platform.sh
. "$HERE/build/tools/docker-platform.sh"
TARGET="${1:?usage: $0 <target>}"
[ "$#" -eq 1 ] || { echo "usage: $0 <target>" >&2; exit 2; }

OUT="$HERE/work/$TARGET/audio-module"
if baseos_python "$HERE/build/tools/audio_module.py" current "$TARGET"; then
	exit 0
fi
baseos_python "$HERE/build/tools/audio_module.py" prepare "$TARGET"

"$HERE/build/tools/kbuild-4.9.sh" "$OUT" <<'KBUILD'
cp /out/kernel.config .config
make HOSTCFLAGS="-O2 -fcommon" olddefconfig modules_prepare >/out/prepare.log 2>&1
cp /out/Module.symvers Module.symvers
make HOSTCFLAGS="-O2 -fcommon" M=/out/module modules >/out/build.log 2>&1
aarch64-nextui-linux-gnu-strip --strip-debug \
	/out/module/h700_speaker_amp.ko \
	/out/module/h700_late_usb.ko \
	/out/module/h700_late_sdc1.ko \
	/out/module/h700_rumble_pwm.ko \
	/out/module/h700_panel_refresh.ko \
	/out/module/h700_exfat_rename.ko
KBUILD

baseos_python "$HERE/build/tools/audio_module.py" verify "$TARGET"
