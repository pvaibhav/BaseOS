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

On a Mac, start **Docker Desktop or OrbStack** and check that `docker info`
works. Any Docker engine that can run Linux containers for the host CPU and
`linux/arm64` works with the same commands.

For development, use Git and Make. On a Mac without them, run
`xcode-select --install` once to get both. Clone the repository with its
history and tags so the updater tests can read older releases.

You can also build a release from a source ZIP with just Docker and the
utilities included with macOS. Use the shell commands under [Building](#building).
The build records `unknown` when Git or revision metadata is unavailable.

Docker provides Python, the compilers, filesystem tools, QEMU, Unicorn and
Capstone. You can build and test without Homebrew or a handheld.

The first build needs internet access for container images, packages, and
source archives. The prepared bundle contains the vendor inputs for all
models. You need a vendor image only to add a model or change its firmware.

Device programs build in `linux/arm64` containers. They run natively on Apple
Silicon and under emulation on Intel Macs. Python helpers, image assembly,
boot logo generation, the bootloader toolchain, and QEMU use the Mac's CPU
architecture.

### Native boot loader builds

After fetching the inputs, run this command to build just the fast boot files.

```sh
make native TARGET=rg40xxv
```

The script verifies the U-Boot v2026.10 archive in
`work/h700-loader/mainline/` and downloads it if missing. It builds the
toolchain image from `bootloader/Dockerfile` on first use. The loader, capsule,
and U-Boot SPL compile in one disposable container. Find the release files
in `work/rg40xxv/native-release/release/`. The full build includes this step.

## Repository layout

- `Makefile`: top-level build, prepare, flash, and test commands (`make help`).
- `devices.json`: hardware profile catalog for all 11 supported H700 handhelds.
- `bootloader/`: fast native bootloader (`native/`), U-Boot SPL integration (`spl/`), contracts (`contracts/`), shared helpers (`lib/`), and pinned build container (`Dockerfile`).
- `drivers/`: GPL-2.0 out-of-tree H700 kernel modules (`kernel-modules/h700-*`) and Mesa PanVK / Vulkan-Loader (`vulkan/`).
- `rootfs/`: MIT device C binaries (`src/`), rootfs overlay (`overlay/`), and device assets (`assets/`).
- `build/`: build scripts (`scripts/`), shared Docker images (`docker/`), vendor preparation (`prepare/`), flashing and on-device validation (`deploy/`), shared Python/shell helpers (`tools/`), and manifests (`manifest/`).
- `tests/`: tiered test runner (`run.sh`), unit and regression suites, `integration/`, and `emulation/`.
- `docs/`, `licenses/`, `experiments/`: current documentation, third-party licenses, and non-production research.

## Building

From the source directory, fetch the inputs and build one model.

```sh
make fetch TARGET=rg40xxv
make build TARGET=rg40xxv
```

Use `TARGETS="rg40xxv rgsp"` to select several models. Omit both variables
to fetch or build all models. Without Make, run the same scripts directly
with the model IDs separated by spaces.

```sh
./build/prepare/fetch-prepared.sh rg40xxv
./build/scripts/build-all.sh rg40xxv
```

Each model produces the two files a release publishes:

```
work/<target>/baseos-<target>-<version>.img.zip   flash once
work/<target>/baseos-<target>-<version>.bosupd    every update after that
```

To flash a card, run `make flash TARGET=rg40xxv` to list candidate disks,
then `make flash TARGET=rg40xxv DISK=diskN` with the correct disk. Docker
checks the profile. macOS writes the card with `diskutil` and `sudo dd`.
Flashing erases the selected disk.

`make build` builds the root filesystem, boots it in QEMU through frontend
startup, builds the fast native boot loader and packages the image and update.
The first build caches the guest kernel inside the QEMU image. A change to
`rootfs/src/` rebuilds the local programs while reusing the third-party tools.

The default is two models at a time. Use `make build JOBS=1` to limit memory
use, or set `JOBS` when calling the script directly. Each model has a log with
stage timings in `work/<target>/build.log`. Avoid running individual build
steps in the same checkout while the full build is running.

Each step also runs on its own:

```sh
make tools
make rootfs TARGET=rg40xxv
make native TARGET=rg40xxv
make image TARGET=rg40xxv
make update TARGET=rg40xxv
make test-image TARGET=rg40xxv
```

Running `make image` (without `--native-release`) produces an image that boots
through the stock bootloader. Note that a card already running a fast-loader
release will reject a `.bosupd` update built without the native loader; use
`make build TARGETS=<target>` to build an update for an existing fast-loader card.

The version number comes from the `VERSION` file at the top of the repository.
`build/scripts/build-rootfs.sh` writes it, with the output of `git describe`, into
`/etc/baseos-release` and `/etc/os-release` on the device.

### Preparing a release

Use a checkout with full Git history and tags. Fetch all models once, then run
the same release command again after any failure.

```sh
make fetch
make release
```

`make release` runs the unit, Docker, prepared and emulation suites once per
candidate. Each model must pass QEMU and apply its own update to a scratch
image. This includes checking the new slot, installed build and both user
partitions. Hardware validation remains a separate step.

The driver records the revision, version, tag, Docker image IDs, source and
input hashes in `work/release/<candidate>/inputs.json`. A retry checks the
recorded test results and hashes both packages before skipping a model.
Changed build inputs start a new candidate. The driver writes `SHA256SUMS`
in that directory only after every model passes. To use fewer workers on a
retry, run `make release JOBS=1`.

For distribution, prepare the release from a clean checkout at the intended
`v<VERSION>` tag. After pushing that tag and creating a GitHub draft for it,
run `make upload-draft` with the GitHub CLI authenticated. This command checks
the local results, tag and remote draft, uploads missing files, replaces
files with different SHA-256 digests and verifies all expected assets. An
existing asset without a usable digest stops the upload. Rerun the command
to retry. Publishing the draft is a separate manual action.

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

Run `./tests/integration/test-docker-build.sh rg40xxv` to build a release
with only macOS utilities, the Docker CLI, and its credential helpers on
`PATH`. The test uses your active Docker context. It reuses local
caches and replaces the target's release files under `work/` with builds
that record `unknown` as the Git revision. Run it in a fresh source directory
to test first-time downloads and keep existing builds intact.

Run `make test` from a fresh checkout. Docker builds the test image on first
use. The prepared and emulation suites cover every model, so run `make fetch`
without a target first. The regression suite reads historical updaters from
Git and needs a full clone with tags.

```sh
make test                              # unit and policy tests
make test-docker                       # isolated regression and integration tests
make test-prepared                     # prepared firmware checks
make test-all                          # unit + docker + prepared
make test-emulation                    # Unicorn and Capstone boot tests
make test-image TARGET=rg40xxv         # QEMU and update roundtrip after make build
```

Without Make, run `./tests/run.sh unit` or choose a tier from
`./tests/run.sh --help`.

To check a flashed device over Wi-Fi SSH or USB adb:

```sh
make validate TARGET=rg40xxv DEVICE=DEVICE_IP [PASS=ROOT_PASSWORD]
make validate TARGET=rg40xxv DEVICE=adb:DEVICE_SERIAL
```

For SSH, install `sshpass` on the Mac and enable Wi-Fi on the device (the root
password defaults to `root`). For USB, install `adb` and use the serial from
`adb devices`. You only need the tool for your connection. Validation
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
build/manifest/prepared/<target>.json   each target's source.json
build/manifest/prepared/bundle.sha256   SHA-256 of the published bundle
build/manifest/prepared/bundle.url      where the bundle is published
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
make prepare TARGET=rgsp IMAGE=/path/to/RGSP-....img
make verify TARGET=rgsp
make cache-pack
make build TARGETS=rgsp && make validate TARGET=rgsp DEVICE=DEVICE_IP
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
make prepare TARGET=rg40xxv IMAGE=/path/to/RG40XXV-<new>.img
git diff build/manifest/prepared/rg40xxv.json    # exactly what changed
make verify TARGET=rg40xxv
make cache-pack
make build TARGETS=rg40xxv && make validate TARGET=rg40xxv DEVICE=DEVICE_IP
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
and nothing else to show why. `build/tools/kernel_abi.py` reads the export table
straight from the vendor `Image`, which comes without a `vmlinux` or
`Module.symvers`. Its docstring explains how. It can also check one target's
modules against another target's kernel:

```sh
docker run --rm -v "$PWD":/repo:ro -w /repo python:3.12-slim \
  python3 -B build/tools/kernel_abi.py check rg34xxsp --modules-from rg40xxv
```

To prepare and build from a firmware image in one step, without the bundle:

```sh
make stockmod FIRMWARE_DIR=/path/to/firmware TARGETS=rg40xxv
```

## Kernel modules

`build/scripts/build-rootfs.sh` runs `build/scripts/build-h700-modules.sh <target>`, which compiles BaseOS's
custom kernel modules for the target's exact vendor kernel: `h700_speaker_amp.ko`
(speaker and headphone pop repair), `h700_rumble_pwm.ko` (smoother software PWM
rumble), `h700_panel_refresh.ko` (live LCD panel refresh-rate control),
`h700_late_usb.ko` (deferred USB host controllers), and `h700_late_sdc1.ko`
(deferred Wi-Fi SDIO controller). The build uses a pinned
kernel source archive and compiler, the target's own kernel configuration, and
symbol versions recovered from the vendor kernel. It keeps its own cache, apart
from `work/tools`, and rebuilds when the module sources, build inputs or
reviewed profile change.

`drivers/kernel-modules/h700-speaker-amp/profiles.json` holds the exact kernel hashes and private
symbol offsets for each target. Before updating it for a new firmware, check the
codec, GPIO and ASoC layouts. A matching release string or exported-symbol CRC
is not enough on its own. See
[audio behavior and validation](docs/05-runtime-power-network.md#speaker-and-headphone-pop-repair)
and [rumble](docs/05-runtime-power-network.md#rumble-software-pwm).

`build/scripts/build-rootfs.sh` also runs `build/scripts/build-usb-audio-modules.sh <target>`. For vendor
kernels without the USB audio driver it builds `snd-usb-audio` and its helper
modules with the same compiler and kernel source, and checks them against the
target's recovered symbol versions. Targets with the same vendor configuration
share one build under `work/usb-audio-build/`. See
[USB audio](docs/05-runtime-power-network.md#usb-audio).

`build/scripts/build-rootfs.sh` also calls `build/scripts/build-vulkan.sh` to build the PanVK Vulkan driver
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
- [ewub](docs/15-ewub.md): several frontends on one TF2 card, setup, the boot
  picker and its card format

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
