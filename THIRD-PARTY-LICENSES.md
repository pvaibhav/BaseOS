# BaseOS Licensing and Third-Party Notices

## BaseOS repository code

Unless a file or subdirectory states otherwise, original code, scripts, build
tooling, and documentation in this repository are licensed under the
[MIT License](LICENSE).

Two parts of this repository are licensed under the GNU General Public License
instead of MIT:

- **Out-of-tree Linux kernel modules** (`drivers/kernel-modules/h700-speaker-amp/`,
  `drivers/kernel-modules/h700-late-usb/`, `drivers/kernel-modules/h700-rumble-pwm/`,
  `drivers/kernel-modules/h700-panel-refresh/`):
  licensed under **GPL-2.0-only** (`SPDX-License-Identifier: GPL-2.0`), see
  `licenses/gpl-2.0/COPYING`.
- **U-Boot SPL integration** (`bootloader/spl/`):
  integrates with upstream U-Boot v2026.10 and is licensed under
  **GPL-2.0-or-later**, see `licenses/gpl-2.0/COPYING`.
- **Boot splash font** (`rootfs/assets/boot.ttf`, Lexend): licensed under the
  **SIL Open Font License 1.1**, see `rootfs/assets/OFL.txt`.

Downstream frontends that target BaseOS's `System/frontend` or
`System/launch_frontend.sh` contract are free to link to BaseOS releases or
reuse BaseOS's MIT-licensed code under the terms of `LICENSE`.

## Third-party software built into BaseOS images

Every BaseOS image bundles the full license and notice texts for BaseOS and all
third-party software compiled by the build scripts under `/usr/share/licenses/`.

| Component | Version / Pin | License | Upstream source | Device path |
|---|---|---|---|---|
| BaseOS | see `VERSION` | MIT (kernel modules & SPL: GPL-2.0) | https://github.com/pvaibhav/BaseOS | `/usr/share/licenses/baseos/` |
| BusyBox | Alpine 3.20 `busybox-static` (1.36.1) | GPL-2.0-only | https://busybox.net/ | `/usr/share/licenses/busybox/LICENSE` |
| GNU Bash | 5.2.37 | GPL-3.0-or-later | https://ftp.gnu.org/gnu/bash/bash-5.2.37.tar.gz | `/usr/share/licenses/bash/COPYING` |
| Dropbear | 2024.85 | MIT | https://matt.ucc.asn.au/dropbear/releases/dropbear-2024.85.tar.bz2 | `/usr/share/licenses/dropbear/LICENSE` |
| OpenSSH (`sftp-server`) | 10.4p1 | BSD / ISC | https://cdn.openbsd.org/pub/OpenBSD/OpenSSH/portable/openssh-10.4p1.tar.gz | `/usr/share/licenses/openssh/LICENCE` |
| curl | 8.21.0 | curl | https://curl.se/download/curl-8.21.0.tar.xz | `/usr/share/licenses/curl/COPYING` |
| OpenSSL (static, in `curl`) | Alpine 3.20 `openssl-libs-static` | Apache-2.0 | https://www.openssl.org/ | `/usr/share/licenses/openssl/LICENSE.txt` |
| Mozilla CA certificates | Alpine 3.20 `ca-certificates` | MPL-2.0 AND MIT | https://www.mozilla.org/en-US/about/governance/policies/security-group/certs/ | `/usr/share/licenses/ca-certificates/MPL-2.0.txt` |
| e2fsprogs (`e2fsck`) | 1.47.2 | GPL-2.0-only | https://mirrors.edge.kernel.org/pub/linux/kernel/people/tytso/e2fsprogs/v1.47.2/e2fsprogs-1.47.2.tar.xz | `/usr/share/licenses/e2fsprogs/NOTICE`, `/usr/share/licenses/gpl-2.0/COPYING` |
| ewdb (`ewdbd`) | `d093294b176a` | Apache-2.0 | https://github.com/BrandonKowalski/ewdb | `/usr/share/licenses/ewdb/LICENSE`, `/usr/share/licenses/ewdb/NOTICE` |
| Avahi (`avahi-daemon`) | 0.8 | LGPL-2.1-or-later | https://github.com/lathiat/avahi/releases/download/v0.8/avahi-0.8.tar.gz | `/usr/share/licenses/avahi/LICENSE` |
| libdaemon (static, in `avahi-daemon`) | 0.14 | LGPL-2.1-or-later | https://0pointer.de/lennart/projects/libdaemon/libdaemon-0.14.tar.gz | `/usr/share/licenses/libdaemon/LICENSE` |
| Mesa PanVK | `OursCodeur/mali-panvk` @ `436f09104872` + `drivers/vulkan/patches/` | MIT (plus bundled component notices) | https://github.com/OursCodeur/mali-panvk | `/usr/share/licenses/mesa-panvk/` |
| Khronos Vulkan-Loader | v1.4.358 | Apache-2.0 | https://github.com/KhronosGroup/Vulkan-Loader | `/usr/share/licenses/vulkan-loader/LICENSE.txt` |
| Linux USB audio modules (`snd-hwdep`, `snd-usbmidi-lib`, `snd-usb-audio`) | 4.9.170 | GPL-2.0-only | https://cdn.kernel.org/pub/linux/kernel/v4.x/linux-4.9.170.tar.xz | `/usr/share/licenses/gpl-2.0/COPYING` |
| U-Boot SPL (fast native loader) | v2026.10 | GPL-2.0-or-later | https://github.com/u-boot/u-boot/archive/refs/tags/v2026.10.tar.gz | `/usr/share/licenses/gpl-2.0/COPYING` |
| musl (static libc) | Alpine 3.20 `musl` | MIT | https://musl.libc.org/ | `/usr/share/licenses/musl/COPYRIGHT` |
| zlib (static) | Alpine 3.20 `zlib-static` | Zlib | https://zlib.net/ | `/usr/share/licenses/zlib/LICENSE` |
| FreeType (static, in `fbsplash`) | Alpine 3.20 `freetype-static` | FTL OR GPL-2.0-or-later | https://www.freetype.org/ | `/usr/share/licenses/freetype/LICENSE.TXT`, `FTL.TXT` |
| libpng (static, in `fbsplash`) | Alpine 3.20 `libpng-static` | Libpng | https://www.libpng.org/ | `/usr/share/licenses/libpng/LICENSE` |
| bzip2 (static, in `fbsplash`) | Alpine 3.20 `bzip2-static` | bzip2-1.0.6 | https://sourceware.org/bzip2/ | `/usr/share/licenses/bzip2/LICENSE` |
| Brotli (static, in `fbsplash`) | Alpine 3.20 `brotli-static` | MIT | https://github.com/google/brotli | `/usr/share/licenses/brotli/LICENSE` |
| Expat (static, in `avahi-daemon`) | Alpine 3.20 `expat-static` | MIT | https://libexpat.github.io/ | `/usr/share/licenses/expat/COPYING` |
| Lexend font (`boot.ttf`) | bundled in `rootfs/assets/` | OFL-1.1 | https://github.com/googlefonts/lexend | `/usr/share/licenses/lexend/OFL.txt` |

## Corresponding source code (GPL / LGPL)

Exact upstream archive URLs, commit hashes, SHA-256 checksums, patches, and
build scripts for every component BaseOS compiles are pinned in this repository
(`build/scripts/build-tools.sh`, `build/scripts/build-h700-modules.sh`,
`build/scripts/build-usb-audio-modules.sh`, `build/scripts/build-vulkan.sh`,
`drivers/vulkan/SOURCES`, `drivers/vulkan/patches/`, and `bootloader/`).

For any GPL or LGPL component compiled by BaseOS (including BusyBox, GNU Bash,
e2fsck, Avahi, libdaemon, the out-of-tree `h700_*` kernel modules, the
`snd-usb-audio` modules, and the U-Boot SPL loader), corresponding source code
can be rebuilt directly from this repository or requested from the maintainer
via [GitHub Issues](https://github.com/pvaibhav/BaseOS/issues) for at least
three years following any binary distribution.

## Stock firmware components harvested from Anbernic images

BaseOS images also include unmodified files harvested from Anbernic's stock H700
firmware images (`build/manifest/harvest.list` and `boot-prefix.img`):

- Anbernic's stock `boot0`, vendor U-Boot, Linux 4.9.170 kernel `Image`, and
  kernel modules (`mali_kbase.ko`, `8821cs.ko`, `rtl_btlpm.ko`)
- Realtek Bluetooth firmware (`/usr/lib/firmware/rtlbt`, `rtl_bt`)
- Stock Ubuntu/Debian shared libraries and system utilities (such as glibc,
  libstdc++, ALSA, BlueZ, bluez-alsa, D-Bus, wpa_supplicant, `fsck.fat`,
  `evtest`, SDL2, and OpenSSL 3)
- Proprietary Arm Mali userspace driver (`libmali.so.0` and GLES/EGL shims)

These harvested files are **not** authored by BaseOS and are **not** covered by
BaseOS's MIT `LICENSE`. Each remains subject to its original author's or
vendor's license. Note that Anbernic has not published the corresponding kernel
or vendor bootloader source code for its stock H700 firmware, so BaseOS cannot
supply upstream source for those vendor binaries; BaseOS v2 (on the
`feature/mainline-kernel` branch) tracks the separate effort to move to a
mainline Linux kernel.
