# 02. Firmware preparation, image build and flash

Everything runs on macOS. Filesystem and rootfs builds happen inside
unprivileged Docker containers, so the Mac needs no sudo, no loop mounts and no
running handheld. Full release builds through `build/scripts/build-all.sh` also build the
fast native boot loader using local tools and the `baseos-h700-mainline`
container; see [CONTRIBUTING.md](../CONTRIBUTING.md#extra-setup-for-full-release-builds-build-allsh).

`build/tools/docker-platform.sh` selects the container platform:

- Steps that build or execute aarch64 device binaries (`build/scripts/build-tools.sh`,
  `build/scripts/build-rootfs.sh`) pin `linux/arm64`.
- Preparation, image packing, bootlogo generation, the QEMU userspace smoke
  test and most synthetic tests pin the host CPU (`linux/amd64` on Intel Macs,
  `linux/arm64` on Apple Silicon), so they run natively.

The QEMU test still boots an aarch64 guest, with a kernel fetched from Alpine's
aarch64 index. Only the emulator binary is host-native, which avoids nested
emulation on Intel.

## 1. Inputs and targets

Normal builds use the published prepared cache through `fetch-prepared.sh`.
Preparing new inputs requires an extracted stock or StockMod `.img`; BaseOS
does not download or unpack multipart vendor archives.

`devices/devices.json` defines eleven target profiles, including `rgsp`. Run
`python3 build/tools/device_profile.py list` for the current IDs, or see the
[device table](../CONTRIBUTING.md#building). Profiles specify model identity,
filename matching, logo dimensions, rotation and radio capabilities.

Preparation validates GPT geometry and CRCs. Full stock and StockMod images
must have a matching backup GPT. StockMod BASE images may omit `primary`. Such
an image either ends exactly after p7 without a backup GPT, or keeps a valid
full-disk backup. Preparation rejects any other truncation. It normalizes
stock layouts to StockMod offsets, and image composition restores `primary`
when it is absent.

Preparation copies everything before p5 into `boot-prefix.img` and extracts the
allowlisted userspace from p5 with `debugfs`. A static BusyBox tar then runs
chrooted inside the extracted root, so it dereferences absolute and relative
symlinks safely within that root. A final GNU tar pass normalizes ordering,
owners and timestamps.

Preparation produces these files under `work/<target>/` for each target:

- `boot-prefix.img`: the raw boot region plus partitions 1–4.
- `stock-harvest.tar`: the deterministic, dereferenced stock userspace
  allowlist.
- `source.json`: target, model and capabilities; vendor filename, size and
  SHA-256; complete GPT geometry; output hashes; preserved partition hashes;
  and logo dimensions.

Paths in `build/manifest/harvest.list` are required unless they belong to the
WiFi/Bluetooth sections (or the matching kernel module) and the target profile
declares that radio absent. `source.json` records the permitted omissions. Any
other missing file fails preparation, so BaseOS never emits a rootfs that
silently lacks some function.

## 2. Build one specific target, end to end

First extract the StockMod download with 7-Zip. For a multipart download, open
or extract the `.7z.001` file; 7-Zip reads the following volumes on its own.
BaseOS does not unpack these archives itself. Confirm that extraction produced
one `.img` whose filename matches the target profile, or its configured
filename alias in `devices/devices.json`.

From the repository root, substitute the target and extracted image path you
want:

```sh
TARGET=rg40xxv
FIRMWARE=/path/to/RG40XXV-...-mod-....img

./scripts/prepare/prepare-stock.sh "$TARGET" "$FIRMWARE"
./build/scripts/build-tools.sh                         # shared; rerun when userspace/src/ changes
./build/scripts/build-rootfs.sh "$TARGET"
./tests/integration/test-boot-qemu.sh "$TARGET"
./build/scripts/build-image.sh "$TARGET"
./build/scripts/build-update.sh "$TARGET"                # optional: the .bosupd update payload
```

The flashable result is `work/<target>/baseos-<target>.img`. Preparation and
build artifacts stay together in the same target directory:

- `source.json`: source identity, hash, GPT geometry and derived hashes.
- `boot-prefix.img` and `stock-harvest.tar`: prepared StockMod inputs.
- `rootfs.tar` and `closure-report.txt`: the assembled and checked userspace.
- `bootlogo.bmp` and `baseos-<target>.img`: the final target-specific outputs.
- `baseos-<target>-<version>.bosupd`: the update payload, if `build/scripts/build-update.sh`
  ran.

To list removable media and then flash the image on macOS:

```sh
./scripts/device/flash-card.sh "$TARGET"
./scripts/device/flash-card.sh "$TARGET" diskN
```

The second command asks you to type a confirmation, then destroys all data on
the selected disk. Use the whole disk identifier (`diskN`), never a partition
such as `diskNs1`.

`build/scripts/build-rootfs.sh` verifies the preparation hashes before assembling BusyBox,
the target harvest, BaseOS's custom kernel modules (`build/scripts/build-h700-modules.sh` and
`build/scripts/build-usb-audio-modules.sh`), the PanVK Vulkan driver (`build/scripts/build-vulkan.sh`), and
the BaseOS overlay. It generates `/etc/baseos-release` and the
NextUI-compatible `/mnt/vendor/bin/dmenu.bin` model stub from `devices/devices.json`.
`BASEOS_TARGET` identifies the exact hardware, `BASEOS_DEVICE` is the frontend
family, and `BASEOS_MODEL_STRING` is the stock-style compatibility value.

`build/scripts/build-image.sh` reads the p2 and p5 offsets from `source.json`, not from
constants. It then:

- preserves p1 and p3 byte for byte
- derives the stock-fallback [boot files](12-kernel-gzip.md), including the
  quiet-serial change and checksum in `boot0`
- when called with `--native-release <dir>` (as `build/scripts/build-all.sh` does), writes
  the fast native loader files onto the card image and copies them into
  `/usr/share/baseos/native/` (plus `/etc/baseos/native-generation`) inside the
  rootfs so `.bosupd` updates carry them to existing cards too
- keeps the p2 geometry and replaces only `bootlogo.bmp`
- regenerates both GPTs
- packs `/usr/lib` into a
  [squashfs file](01-rootfs-and-init.md#the-usrlib-image) inside the rootfs
- creates journalled ext4 filesystems that the 4.9 kernel can mount
- creates the small FAT data partition that first boot expands

Running `build/scripts/build-image.sh <target>` without `--native-release` builds a
stock-loader image (useful for quick rootfs testing without building the native
loader, though cards already running the fast native loader will reject a
`.bosupd` built without it).

The build renders bootlogos per target at 480×640, 640×480, 720×480 or
720×720. At runtime, `fbsplash` still reads the actual framebuffer geometry.

## 3. One-command and batch builds

Put one `.img` for every model you want in a directory. With no target list,
the batch command requires every configured target. Target arguments select a
subset:

```sh
./build/scripts/build-stockmod.sh /path/to/firmware
./build/scripts/build-stockmod.sh /path/to/firmware rg40xxv
./build/scripts/build-stockmod.sh /path/to/firmware rg28xx rg40xxv rgcubexx
```

The command checks all matches before preparation starts. A missing image, a
duplicate target, or more than one matching `<StockMod-prefix>*.img` is an
error. The build compiles the shared static tools once or reuses them. Every
selected target then gets its own preparation, rootfs, QEMU smoke test, image
and verification artifacts. The one-target form is a short equivalent of the
complete recipe in section 2.

## 4. Image geometry and verification

The normalized p5 start becomes rootfs slot A. The environment selects
partition number 5, and GPT slot switching can move its extent to slot B.
BaseOS then packs these regions, plus headroom for the backup GPT:

- a 512 MiB rootfs slot
- an unallocated slot B of the same size
- a 128 MiB userdata filesystem
- an initial FAT32 filesystem of roughly 64 MiB

The normalized image is about 1.5 GB. Its compressed size depends on the
rootfs contents. `expand-storage` grows the FAT partition to fill the card on
first boot.

Every image build checks:

- preparation size and SHA-256 values, and target identity
- GPT CRCs, names, GUIDs, starts and non-overlap
- exactly seven partitions, with `UDISK` two slots past the rootfs start
- the hidden attribute bits on everything except the user-visible `primary`
- the raw boot region and p1, p3 and p4 against the prepared StockMod bytes
- rootfs slot A and `UDISK` with read-only `e2fsck`, and that slot B is empty
- `/init`, `gptgrow`, `gptslot`, executable `expand-storage` and
  `baseos-update`, and exact target identity in the rootfs
- the loop driver and LZ4 squashfs in the target's kernel
- the `/usr/lib` image against the directory it replaces, its copy inside slot
  A, and an empty `/usr/lib` directory in slot A
- when `--native-release` is passed, `/etc/baseos/native-generation`,
  executable `/usr/sbin/native-health`, every file in `/usr/share/baseos/native/`,
  and readback of every native boot region written to the image (`capsule.bin`,
  `recovery-toc.bin`, `firmware.bin`, and `image.bin`)
- the embedded bootlogo bytes and native dimensions
- FAT32 readability on `primary`

The synthetic importer suite covers valid preparation, deterministic output,
dereferenced relative and absolute symlinks, directories, invalid GPT magic,
incorrect primary or backup GPT data, incorrect partition names, truncation,
ambiguous firmware matches and required-file omissions:

```sh
./tests/integration/test-prepare-stock.sh
```

QEMU validates generic userspace plumbing, not the vendor kernel or hardware.
See [hardware validation](06-status-and-lessons.md) for device-specific
coverage.

## 5. Flash and optional device validation

```sh
./scripts/device/flash-card.sh rg40xxv             # list removable candidates
./scripts/device/flash-card.sh rg40xxv diskN       # typed confirmation, write, eject
./scripts/device/validate-on-device.sh rg40xxv DEVICE_IP   # optional post-boot validation
```

The flasher refuses internal and synthesised disks, and disks smaller than the
selected image. Never flash the StockMod source card. On-device validation and
development SSH stay useful after boot, but preparation and the build do not
depend on them.
