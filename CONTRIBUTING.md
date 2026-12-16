# Contributing to BaseOS

## Branches and pull requests

| Branch | What it holds | Send pull requests here for |
|---|---|---|
| `main` | Development: the 1.6.x line and all new work | New features and most fixes |
| `stable` | The 1.5.x release line | Fixes for people on 1.5.x |
| `feature/mainline-kernel` | BaseOS 2 on mainline Linux, experimental | BaseOS 2 work only |

Start your branch from the branch you will send it to. A branch started from
another one carries commits that are not yours into the pull request.

If a fix is needed in both 1.6.x and 1.5.x, send it to `main` and say in the
description that 1.5.x needs it too. A maintainer copies it to `stable` after
merging.

The release marked Latest on the Releases page is built from `stable`.
Pre-releases are built from `main`.

## What you need

- A Mac with Docker or OrbStack running (and Xcode Command Line Tools via
  `xcode-select --install` if `git` and `python3` are not already installed).
  Standard build steps run inside unprivileged containers, so the Mac needs no
  sudo and no loop mounts.
- No vendor firmware. `./fetch-prepared.sh` downloads the prepared inputs for
  every model as one bundle, instead of a 12 GB vendor image per model. You
  need a vendor image only to add a model or to move a model to a new vendor
  release.

Steps that build or run device programs use `linux/arm64` containers, which run
natively on Apple Silicon and under emulation on Intel Macs. Preparation, image
assembly, boot logo generation and the QEMU smoke tests use the Mac's own
architecture, so they are never emulated.

### Extra setup for full release builds (`./build-all.sh`)

The individual build scripts (`build-tools.sh`, `build-rootfs.sh`,
`test-boot-qemu.sh`, `build-image.sh`, `build-update.sh`, `build-stockmod.sh`)
need only Docker or OrbStack, and build images that start through the stock
bootloader.

`./build-all.sh` also compiles the fast native boot loader for each model. That
step is not containerized yet, so running `./build-all.sh` currently needs these
extra pieces on your Mac:

1. **`clang` and `ld.lld`** to compile and link the small bare-metal ARM loader
   and boot capsule (the 128 KiB wrapper at sector 16 holding both the fast and
   stock first-stage loaders). `clang` comes with Xcode Command Line Tools;
   `ld.lld` is picked up from a `rustup` toolchain
   (`~/.rustup/toolchains/.../gcc-ld/ld.lld`).
2. **`liblz4`** (`brew install lz4`) to compress the kernel image for the fast
   loader.
3. **Python 3.12 with `capstone` and `unicorn`** (macOS's default Python 3.9 is
   too old for the loader scripts, and the build pulls in both packages from
   `experiments/rgsp-kernel-gzip/requirements.txt`). Install them in a virtual
   environment and point `BASEOS_NATIVE_PYTHON` at it before running
   `./build-all.sh`:

   ```sh
   python3.12 -m venv .venv
   .venv/bin/python -m pip install -r experiments/rgsp-kernel-gzip/requirements.txt
   export BASEOS_NATIVE_PYTHON="$PWD/.venv/bin/python"
   ```

4. **U-Boot v2026.10 source archive** at
   `work/h700-loader/mainline/u-boot-v2026.10.tar.gz`
   (SHA-256 `f943a88389c8fd70a6b0d061a88267465e143c7ca6ea2b75837ab20f5b60c739`):

   ```sh
   mkdir -p work/h700-loader/mainline
   curl -fL https://github.com/u-boot/u-boot/archive/refs/tags/v2026.10.tar.gz \
     -o work/h700-loader/mainline/u-boot-v2026.10.tar.gz
   ```

5. **A running Docker container named `baseos-h700-mainline`** with the AArch64
   cross-compiler and build tools for U-Boot's Secondary Program Loader (SPL,
   the small first-stage loader that initializes memory and loads the next boot
   stage):

   ```sh
   docker run -d --name baseos-h700-mainline ubuntu:24.04 sleep infinity
   docker exec baseos-h700-mainline sh -euc '
     apt-get update -qq
     apt-get install -y -qq build-essential gcc-aarch64-linux-gnu bison flex bc \
       python3 python3-dev python3-setuptools swig libssl-dev libgnutls28-dev \
       uuid-dev device-tree-compiler
   '
   ```

## Building

```sh
./fetch-prepared.sh
./build-all.sh
```

For every model, this produces the two files a release publishes:

```
work/<target>/baseos-<target>-<version>.img.zip   flash once
work/<target>/baseos-<target>-<version>.bosupd    every update after that
```

Both scripts accept a list of targets. To work on one model:

```sh
./fetch-prepared.sh rg40xxv
./build-all.sh rg40xxv
./flash-card.sh rg40xxv diskN
```

`build-all.sh` builds the root filesystem, runs a QEMU smoke test of it, builds
the fast native boot loader, assembles the card image and update file, and
packages them. It rebuilds the shared tools when a required binary is missing,
or when `build-tools.sh` or a C or header file in `src/` or `tools/` changes.

Each step also runs on its own (without the extra native-loader setup above):

```sh
./build-tools.sh
./build-rootfs.sh rg40xxv
./test-boot-qemu.sh rg40xxv
./build-image.sh rg40xxv
./build-update.sh rg40xxv
```

Running `build-image.sh` without `--native-release` produces an image that boots
through the stock bootloader. Note that a card already running a fast-loader
release will reject a `.bosupd` update built without the native loader; use
`./build-all.sh <target>` to build an update for an existing fast-loader card.

The version number comes from the `VERSION` file at the top of the repository.
`build-rootfs.sh` writes it, with the output of `git describe`, into
`/etc/baseos-release` and `/etc/os-release` on the device.

### Targets

| Device | Target ID |
|---|---|
| Anbernic RG28XX | `rg28xx` |
| Anbernic RG34XX | `rg34xx` |
| Anbernic RG34XX SP | `rg34xxsp` |
| Anbernic RG35XX Plus / RG35XX 2024 | `rg35xxplus` |
| Anbernic RG35XX H | `rg35xxh` |
| Anbernic RG35XX Pro | `rg35xxpro` |
| Anbernic RG35XX SP | `rg35xxsp` |
| Anbernic RG40XX H | `rg40xxh` |
| Anbernic RG40XX V | `rg40xxv` |
| Anbernic RG CubeXX | `rgcubexx` |
| Anbernic RG SP | `rgsp` |

Each target's settings are in `devices.json`. `panel_rotation_ccw` is how far
the boot logo is turned so that it shows upright on a panel mounted sideways.
It is `90` on the RG28XX, whose 480×640 panel is held in landscape, and `0` on
every other model. The vendor's own boot logo decides the value, so read
section 2.1 of [docs/04-boot-splash.md](docs/04-boot-splash.md) before changing
it.

## Testing

Run the tests that cover the files you changed. These run on the Mac:

```sh
./test-prepare-stock.sh
./test-expand-storage.sh
python3 tests/test-verify-harvest.py
python3 tests/test-prepared-cache.py
python3 tests/test-audio-gating.py
python3 tests/test-rumble-pwm.py
python3 tests/test-audio-module.py
python3 tests/test-usb-audio-modules.py
python3 tests/test-strip-gpu-module.py
python3 tests/test-mkupdate.py
python3 tests/test-native-migration.py
python3 tests/test-baseos-diag.py
python3 tests/test-licenses.py
./tests/test-baseos-config.sh
./tests/test-h700-speaker-amp-load.sh
./tests/test-baseos-mdns.sh
./tests/test-baseos-diag.sh
./tests/test-boot-splash-policy.sh
./tests/test-frontend-session.sh
./tests/test-boot-migration.sh
./tests/test-dram-train.sh
./tests/test-baseos-udevd.sh
./tests/test-panel-refresh.sh
./tests/test-native-health.sh
./tests/test-old-updaters.sh
./tests/test-startup-sound.sh
./tests/test-root-mount.sh
./tests/test-usr-lib-image.sh
./tests/test-input-dir-time.sh
./tests/test-wifi-init.sh
./tests/test-systemctl-wifi.sh
./tests/test-poweroff-policy.sh
./tests/test-axp-off.sh
./tests/test-splash-rotation.sh
./tests/test-baseos-ntp.sh
./tests/test-timedatectl.sh
./tests/test-rtc-utc-policy.sh
./tests/test-gpt-slot.sh
./tests/test-update-apply.sh
./tests/test-boot-menu-held.sh
./tests/test-usb-gadget-adb.sh
./tests/test-usb-storage-mode.sh
./tests/test-power-intent.sh
```

These need the prepared inputs for every model, so run `./fetch-prepared.sh`
with no targets first:

```sh
python3 tests/test-kernel-gzip.py
python3 tests/test-late-usb.py
python3 tests/test-lib-image.py
```

These need a build of the target:

```sh
./test-boot-qemu.sh rg40xxv          # after build-rootfs.sh
./test-update-roundtrip.sh rg40xxv   # after build-image.sh and build-update.sh
```

To check a flashed device over Wi-Fi SSH or USB adb:

```sh
./validate-on-device.sh rg40xxv DEVICE_IP [ROOT_PASSWORD]
./validate-on-device.sh rg40xxv adb:DEVICE_SERIAL
```

Over SSH, turn on Wi-Fi in your frontend's settings first (the root password
defaults to `root`). Over USB, pass `adb:<serial>` (from `adb devices`). It
checks the system identity, partition layout and update slots, boot speed,
hardware, active frontend, developer services and resource use, then prints how
many checks passed and failed.

## Boot timing

The README's startup times include loading the kernel but not loading the
frontend, and it reports frontend load times separately. Change those figures
only after repeated measurements show a real difference. Label times measured
from kernel start separately from times measured from power-on.

`validate-on-device.sh` fails on any model whose kernel-to-frontend handoff
takes longer than 2.50 seconds. [Boot performance](docs/09-boot-profiling.md)
explains what to measure, how to compare two builds, and the GPU module
optimization.

## Prepared inputs

`prepare-stock.sh` makes three files per target from a vendor image:
`boot-prefix.img`, `stock-harvest.tar` and `source.json`. The published bundle
holds the first two. Git holds each target's `source.json`, which records the
size and SHA-256 of the other two:

```
manifest/prepared/<target>.json   each target's source.json
manifest/prepared/bundle.sha256   SHA-256 of the published bundle
manifest/prepared/bundle.url      where the bundle is published
```

`fetch-prepared.sh` checks the download against `bundle.sha256`.
`build-rootfs.sh` and `build-image.sh` check each file against its `source.json`
on every build, so a damaged download fails at the same point as a bad
preparation.

The bundle only saves you the vendor downloads. `prepare-stock.sh` makes the same
files from the vendor image, with the same hashes. To use a bundle already on
disk instead of downloading one, run `./fetch-prepared.sh --from <bundle>`. It
refuses to overwrite a target you prepared yourself from different firmware
unless you pass `--force`.

## Stock and StockMod images

`prepare-stock.sh` accepts an Anbernic stock image or a StockMod image and makes
the same output from either, so there is one build path and one card layout. It
tells the two apart by the partition table, not by the file name:

| | partition 1 | p2 to p7 |
|---|---|---|
| StockMod | `special`, 64 MiB empty ext4 | start at 204800 |
| stock | `Roms`, 2 GiB user-visible FAT32 | start ~1.94 GiB higher |

Some StockMod BASE images have no final `primary` partition. This happens in
trimmed images and in full-disk images with a valid backup GPT, such as StockMod
v4. `prepare-stock.sh` accepts both.

Before anything else, `prepare-stock.sh` converts a stock partition table into
the StockMod one. It removes `Roms`, puts an empty 64 MiB `special` partition in
its place, and moves every later partition down by the difference in size. That
puts p2 to p5 at exactly the StockMod offsets. It copies `boot0`, U-Boot, `env`
and `boot` unchanged.

This is safe because StockMod makes the same change and its cards boot. In an
RG34XX SP stock image and StockMod image compared side by side, `env` and `boot`
are byte-identical after the move, and U-Boot is unmodified. U-Boot finds
partitions by their GPT names for `partitions=` and the root by partition number
for `root=`, never by address. The
[boot contract](docs/07-partition-layout-and-updates.md#1-boot-contract) has the
details. The only other change StockMod makes to the boot chain is one nibble of
`dram_para[28]` and its checksum. That is a DRAM timing trim the move does not
need, so a card made from stock keeps the stock timings.

`source.json` records the image kind in `source_layout` (`stock` or `stockmod`),
keeps the vendor's original partition table in `source.partitions`, and records
the converted table in `layout`. Preparing from a stock image needs the whole
card image, because the root filesystem files come from partition 5.
`prepare-stock.sh` refuses a truncated stock image and says why.

## Adding a device model

Adding a model and taking a new vendor firmware are the only tasks that need a
vendor `.img`, and only the person doing them needs it, once.

```sh
# First add the model to devices.json: id, model, stockmod_prefix,
# model_string, bootlogo_width, bootlogo_height, panel_rotation_ccw.
./prepare-stock.sh rgsp /path/to/RGSP-....img
./verify-target.sh rgsp
./cache-pack.sh
./build-all.sh rgsp && ./validate-on-device.sh rgsp DEVICE_IP
```

`stockmod_prefix` matches vendor files named `<MODEL>-...`. Set the optional
`filename_alias` only for an image someone renamed by hand.

`cache-pack.sh` runs `verify-target.sh` on every target, writes the new bundle
to `work/prepared/`, and prints the `gh release create` and `git add` commands
that publish it. Bundle releases are tagged by date, as `prepared-YYYYMMDD`.

## Taking a new vendor firmware

Each target's committed `source.json` pins one vendor firmware. A new Anbernic
release changes nothing until you take it for that target:

```sh
./prepare-stock.sh rg40xxv /path/to/RG40XXV-<new>.img
git diff manifest/prepared/rg40xxv.json    # exactly what changed
./verify-target.sh rg40xxv
./cache-pack.sh
./build-all.sh rg40xxv && ./validate-on-device.sh rg40xxv DEVICE_IP
```

Review that diff. It shows every change to the partition geometry, the file
hashes and the vendor image's own details in one small file.

`verify-target.sh` checks the things a new firmware could break without any
visible error:

- The partition layout matches the recorded one.
- p1 `special` is an empty ext4 filesystem.
- p3 `env` still boots `/dev/mmcblk0p5`, and still leaves `partitions=` for
  U-Boot to fill in from the GPT names.
- The p4 kernel still exports every symbol the harvested modules use, with
  matching modversions CRCs.

The last check matters most. If a new kernel's exports have changed, the
harvested modules fail to load, and the device ends up with no GPU or no Wi-Fi
and nothing else to show why. `tools/kernel_abi.py` reads the export table
straight from the vendor `Image`, which comes without a `vmlinux` or
`Module.symvers`. Its docstring explains how. It can also check one target's
modules against another target's kernel:

```sh
python3 tools/kernel_abi.py check rg34xxsp --modules-from rg40xxv
```

To prepare and build from a firmware image in one step, without the bundle:

```sh
./build-stockmod.sh /path/to/firmware rg40xxv
```

## Kernel modules

`build-rootfs.sh` runs `build-audio-module.sh <target>`, which compiles BaseOS's
custom kernel modules for the target's exact vendor kernel: `h700_speaker_amp.ko`
(speaker and headphone pop repair), `h700_rumble_pwm.ko` (smoother software PWM
rumble), `h700_panel_refresh.ko` (live LCD panel refresh-rate control),
`h700_late_usb.ko` (deferred USB host controllers), and `h700_late_sdc1.ko`
(deferred Wi-Fi SDIO controller). The build uses a pinned
kernel source archive and compiler, the target's own kernel configuration, and
symbol versions recovered from the vendor kernel. It keeps its own cache, apart
from `work/tools`, and rebuilds when the module sources, build inputs or
reviewed profile change.

`src/h700-speaker-amp/profiles.json` holds the exact kernel hashes and private
symbol offsets for each target. Before updating it for a new firmware, check the
codec, GPIO and ASoC layouts. A matching release string or exported-symbol CRC
is not enough on its own. See
[audio behavior and validation](docs/05-runtime-power-network.md#speaker-and-headphone-pop-repair)
and [rumble](docs/05-runtime-power-network.md#rumble-software-pwm).

`build-rootfs.sh` also runs `build-usb-audio-modules.sh <target>`. For vendor
kernels without the USB audio driver it builds `snd-usb-audio` and its helper
modules with the same compiler and kernel source, and checks them against the
target's recovered symbol versions. Targets with the same vendor configuration
share one build under `work/usb-audio-build/`. See
[USB audio](docs/05-runtime-power-network.md#usb-audio).

`build-rootfs.sh` also calls `build-vulkan.sh` to build the PanVK Vulkan driver
and loader once into `work/vulkan/` (reused across all targets). See
[Vulkan](docs/13-vulkan.md).

## Documentation

The docs in `docs/` describe how BaseOS works now: its behavior, interfaces and
how to validate them. Keep experiment logs, before-and-after results and
debugging history out of them. Those belong with the experiment in
`experiments/`.

- [Boot chain and partitions](docs/00-boot-chain-and-partitions.md)
- [Root filesystem and init](docs/01-rootfs-and-init.md)
- [Image build and flashing](docs/02-image-build-and-flash.md)
- [First boot and storage expansion](docs/03-first-boot-and-expand.md)
- [Boot logo and exceptional status UI](docs/04-boot-splash.md)
- [Runtime, boot timing, power, and networking](docs/05-runtime-power-network.md)
- [Hardware validation and constraints](docs/06-status-and-lessons.md)
- [Partition layout and A/B system updates](docs/07-partition-layout-and-updates.md)
- [USB adb and H700 OTG](docs/08-usb-adb-and-otg.md)
- [Boot performance](docs/09-boot-profiling.md)
- [Boot SD-card I/O](docs/10-boot-io-audit.md)
- [Charger-only boot](docs/11-charger-only-boot.md)
- [Fast boot, stock fallback and migrations](docs/12-kernel-gzip.md): how the
  fast native boot loader works, how automatic fallback to the stock bootloader
  works, and how updates migrate existing cards
- [Vulkan](docs/13-vulkan.md): Mesa PanVK on the stock `mali_kbase` driver,
  drawing to fbdev
- [Runtime panel refresh rate](docs/14-panel-refresh-rate.md): live LCD panel
  refresh-rate sysfs ABI, `baseos-refresh`, and visual calibration tool

The experiments hold the measurements and architectural decisions behind major
changes:

- [Boot-speed experiments](experiments/h700-boot-speed/README.md): the
  measurements behind each change, and the tools that took them
- [RG SP gzip experiment](experiments/rgsp-kernel-gzip/README.md): the original
  investigation
- [RG SP boot timing](experiments/rgsp-boot-timing/README.md): stage times from
  the hardware counter, and repeated comparisons of the gzip and original
  kernels, kept apart from LED-on and frontend measurements
- [v1.6.0 udev, PortMaster, power, and panel refresh decisions](experiments/v1.6.0-portmaster-and-udev/README.md):
  on-device `baseos-udevd` vs `systemd-udevd` benchmarks, the PortMaster OS
  contract rationale, and v1.6.0 hardware design notes
