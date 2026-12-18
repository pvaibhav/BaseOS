#!/bin/sh
# Build USB audio modules for a target whose vendor kernel lacks the driver.
# Targets with the driver built in, or with an already verified build, skip it.
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
# shellcheck source=build/tools/docker-platform.sh
. "$HERE/build/tools/docker-platform.sh"
TARGET="${1:?usage: $0 <target>}"
[ "$#" -eq 1 ] || { echo "usage: $0 <target>" >&2; exit 2; }

if baseos_python "$HERE/build/tools/usb_audio_modules.py" current "$TARGET"; then
	exit 0
fi
BUILD="$(baseos_python "$HERE/build/tools/usb_audio_modules.py" prepare "$TARGET")"
if [ -n "$BUILD" ]; then
	rm -f "$BUILD"/*.ko "$BUILD/.built"
	"$HERE/build/tools/kbuild-4.9.sh" "$BUILD" <<'KBUILD'
# olddefconfig drops vendor-only options either way. Record that baseline
# so verification can check that USB audio changes nothing else.
cp /out/kernel.config .config
make HOSTCFLAGS="-O2 -fcommon" olddefconfig >/out/baseline.log 2>&1
cp .config /out/baseline.config
cp /out/kernel.config .config
echo CONFIG_SND_USB_AUDIO=m >> .config
make HOSTCFLAGS="-O2 -fcommon" olddefconfig modules_prepare >/out/prepare.log 2>&1
cp .config /out/effective.config
cp /out/Module.symvers Module.symvers
make HOSTCFLAGS="-O2 -fcommon" M=sound/core modules >/out/build-core.log 2>&1
# modpost must see snd-hwdep exports, or snd-usb-audio imports
# snd_hwdep_new without a symbol version or a module dependency.
make HOSTCFLAGS="-O2 -fcommon" M=sound/usb \
	KBUILD_EXTRA_SYMBOLS="$PWD/sound/core/Module.symvers" modules >/out/build-usb.log 2>&1
for module in sound/core/snd-hwdep.ko sound/usb/snd-usbmidi-lib.ko sound/usb/snd-usb-audio.ko; do
	aarch64-nextui-linux-gnu-strip --strip-debug "$module"
	cp "$module" /out/
done
touch /out/.built
KBUILD
fi

baseos_python "$HERE/build/tools/usb_audio_modules.py" verify "$TARGET"
