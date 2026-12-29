# shellcheck shell=sh
# Sourced by build-tools.sh when local sources change.
: "${tools_image:?run build-tools.sh}" "${splash_image:?run build-tools.sh}"
# fbsplash: framebuffer boot splash (Lexend wordmark via freetype).
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_AARCH64" \
  -v "$TOOLS":/out -v "$HERE/rootfs/src":/src:ro "$splash_image" sh -euc '
  gcc -static -O2 $(pkg-config --cflags freetype2) -o /out/fbsplash /src/fbsplash.c \
    $(pkg-config --static --libs freetype2)
  strip /out/fbsplash
'

docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_AARCH64" \
  -v "$TOOLS":/out -v "$HERE/rootfs/src":/src:ro "$splash_image" sh -euc '
  gcc -std=c11 -static -O2 -Wall -Wextra -Werror -Wno-unused-function -I/src \
    $(pkg-config --cflags freetype2) -o /out/ewub /src/ewub.c \
    $(pkg-config --static --libs freetype2)
  strip /out/ewub
'

# gptgrow: zero-dependency static tool that grows the last GPT partition to
# fill the card on first boot (see rootfs/src/gptgrow.c).
# gptslot: A/B root-slot arithmetic — derives the slot geometry from the GPT
# and flips partition 5 between the two halves (see rootfs/src/gptslot.c).
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_AARCH64" \
  -v "$TOOLS":/out -v "$HERE/rootfs/src":/src:ro "$tools_image" sh -euc '
  gcc -static -O2 -o /out/gptgrow /src/gptgrow.c
  strip /out/gptgrow
  gcc -static -O2 -I/src -o /out/gptslot /src/gptslot.c
  strip /out/gptslot
'

# Early boot helpers: PMIC shutdown, charger input, timing and native acceptance.
docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_AARCH64" \
  -v "$TOOLS":/out -v "$HERE/rootfs/src":/src:ro "$tools_image" sh -euc '
  gcc -static -O2 -Wall -Wextra -o /out/axp-off /src/axp-off.c
  gcc -static -O2 -Wall -Wextra -o /out/charger-wait /src/charger-wait.c
  gcc -static -O2 -Wall -Wextra -o /out/boot-clock /src/boot-clock.c
  gcc -std=c11 -static -O2 -Wall -Wextra -Werror -o /out/native-health /src/native-health.c
  gcc -std=c11 -static -O2 -Wall -Wextra -Werror -o /out/baseos-init /src/baseos-init.c
  gcc -std=c11 -static -O2 -Wall -Wextra -Werror -o /out/baseos-regs /src/baseos-regs.c
  gcc -std=c11 -static -O2 -Wall -Wextra -Werror -o /out/baseos-udevd /src/baseos-udevd.c
  gcc -std=c11 -static -O2 -Wall -Wextra -Werror -o /out/baseos-refresh-calibrate /src/baseos-refresh-calibrate.c
  strip /out/axp-off /out/charger-wait /out/boot-clock /out/native-health /out/baseos-init /out/baseos-regs /out/baseos-udevd /out/baseos-refresh-calibrate
'
