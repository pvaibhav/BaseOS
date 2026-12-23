# 12. Fast boot, stock fallback and migrations

BaseOS keeps Anbernic's Linux kernel unchanged, while dramatically shortening
the time before Linux starts. Release images ship two boot paths side by side
on the SD card: a **fast native boot loader** for everyday starts, and
Anbernic's **stock bootloader** (trimmed for faster fallback) right beside it
in case anything goes wrong.

## How fast startup works

BaseOS started in v1.3.0 and v1.4.0 by keeping Anbernic's bootloader (`boot0`
and U-Boot) and slimming down its inputs. That cut startup time, but stock
`boot0` and U-Boot still spent several seconds before Linux even began. From
v1.5 onward, release images replace the everyday startup path with a fast
native loader while keeping the stock path intact as an automatic safety net.

A release image places four small pieces into the reserved boot space on the
card:

- **Boot capsule** (`capsule.bin`, 128 KiB at sector 16): the first thing the
  H700 chip's BootROM loads from the SD card. It wraps our fast first-stage
  loader together with an unmodified copy of stock `boot0`. It enables L1
  I-cache temporarily (with `ICIALLU` before enable, after copying the 32-byte
  copy stub, and on exit after restoring `SCTLR`), verifies payloads with
  word-wise FNV, and skips hashing `STOCK` on healthy native boots while
  keeping full `STOCK` verification on resume, latched, and fallback routes. A
  second stock `boot0` stays untouched at the BootROM's backup slot (sector 512).
- **Native SPL** (inside the capsule): U-Boot's Secondary Program Loader
  (built from mainline U-Boot v2026.10). It runs inside on-chip SRAM, starts
  panel power and reset immediately at SPL entry, raises `AXP2202 DCDC1` to
  1160 mV and boosts the CPU to 1512 MHz ahead of MMC and DRAM initialization,
  initializes memory automatically across DDR3, LPDDR3, and LPDDR4 chips,
  verifies `firmware.bin` and `image.bin` with ARMv8 `crc32x`, matches the
  default `p2` bootlogo via four sectors (sector 0 plus three high-entropy
  artwork sectors) to skip reading 900+ KiB when unmodified, and hands off to
  the vendor secure monitor.
- **Native loader and LZ4 kernel** (`firmware.bin` at `boot` partition + 40 MiB
  and `image.bin` at `boot` + 48 MiB): a small RAM-only AArch32 loader that
  unpacks an embedded 8 KiB LZ4 default ARGB logo (or falls back to a 4-pixel
  aligned `-O2` BMP decoder for custom `BOOTLOGO.BMP` artwork on `p2`),
  overlaps `pixel_fnv` during the backlight wait, unpacks an LZ4-compressed
  copy of the vendor kernel with two shortened start-up waits (`START_WAITS` in
  `bootloader/native/build.py`), prepares the Linux device tree, and
  starts Linux. Because it lives at +40 MiB and +48 MiB inside the 64 MiB
  `boot` partition, it sits clear of the stock fallback boot image at offset 0.
- **Recovery U-Boot package** (`recovery-toc.bin` at sector 32800): the stock
  U-Boot package with one small patch that disables U-Boot's normal OTA hook
  from rewriting sector 16, so a stock fallback boot does not overwrite the
  boot capsule.

Every native loader build has a **native generation** — a 32-byte SHA-256 hash
baked into both the loader and `/etc/baseos/native-generation` inside the
matching root filesystem. When the fast loader starts Linux, it passes that
generation in the device tree at `/chosen/baseos,native-boot`.

### Health checks and automatic fallback

Two scratch registers in the chip's real-time clock (RTC GP14 and GP15) act as
the **stock latch** — a flag that survives a reset:

1. When the boot capsule starts a fast boot, it sets the stock latch and arms
   the hardware watchdog.
2. Once Linux starts, `baseos-init` runs `native-health --accept` (or
   `native-health --accept-charger` on charger-only boots). It checks that the
   running loader's generation matches `/etc/baseos/native-generation`, that
   the dynamic loader (`/lib/ld-linux-aarch64.so.1`), display engine, and input
   devices (`/dev/input/event*`) are ready, and on normal boots that the GPU
   (`/dev/mali0`) is available. Once those pass, it clears the stock latch and
   disarms the watchdog. No storage expansion, writable card mount, or FAT
   repair runs until acceptance succeeds.
3. If the fast loader hangs or crashes before Linux reaches `baseos-init`, the
   hardware watchdog resets the handheld without leaving a boot log. On normal
   boots that reach `baseos-init`, if `native-health` rejects the boot (or fails
   to launch), `baseos-init` logs the reason to `/data` and waits for the
   watchdog to reset the handheld. (On charger-only boots,
   `native-health --accept-charger` runs before `/data` is mounted, so a
   rejection there waits for the watchdog without writing to `/data`.)
4. Because the stock latch is still set after that reset, the boot capsule
   immediately jumps to the embedded stock `boot0`, which boots through the
   recovery U-Boot package and the stock fallback boot image.

On a normal boot after a system update that changed the fast loader, that one
automatic stock fallback is expected: it lets `baseos-boot-migrate` install the
new fast loader generation safely before handing off to your frontend. If a
fast start fails on its own, for example because power was cut, the stock start
that follows runs `baseos-boot-migrate` again. It checks the installed files and
clears the latch, so the next start tries the fast loader again. After three such
retries, the handheld stays on the stock fallback loader for that release rather
than looping forever.

### Per-unit sleep/wake memory sync

During normal startup (and right after installing the fast loader), BaseOS runs
`native-health --sync-wake-dram` to copy the running handheld's memory timings
into sector 16's header. When the handheld wakes from deep sleep, the boot
capsule hands those timings to the embedded stock resume code. If the header
already matches, this check finishes in a single sector read; moving an SD card
to a different handheld updates the header automatically on its next boot.

## The stock fallback boot files

Even on the stock fallback path, BaseOS trims several slow steps from the
vendor boot files without changing the unpacked Linux kernel. `build/manifest/kernel-gzip.json`
pins each model's original `boot0`, U-Boot package, and `boot` partition by
SHA-256, and `build/tools/kernel_gzip.py` derives the exact modified files from those
pinned inputs:

| Where | Change | Effect |
| --- | --- | --- |
| U-Boot, inside the boot package | One Thumb instruction selects gzip for Android images. | U-Boot can unpack a gzip kernel. |
| Boot image, kernel | The kernel is stored as gzip level 9 with a fixed timestamp. | The kernel shrinks from ~17 MiB to ~7 MiB on the card, so stock U-Boot reads far less. The unpacked kernel is byte-identical. |
| Boot image, ramdisk | A 512-byte empty archive replaces the vendor initramfs. | The kernel mounts the root partition directly, and `baseos-init` handles the checks. |
| Boot image, header command line | Appends `loglevel=1 rcupdate.rcu_expedited=1 rcupdate.rcu_normal_after_boot=1`. | Only kernel panics print to serial during startup, and RCU grace periods speed up during boot before returning to normal. |
| Boot package device tree & `boot0` | `debug_mode` changes from 3 to 0. | Silences slow serial-port logging during `boot0` and U-Boot. |
| Boot package device tree | Marks five USB host controllers as `late` instead of `okay`. | The kernel skips probing them before init; `h700_late_usb.ko` starts them in the background during `baseos-init`. |

The serial console still works normally once Linux is up, and `dmesg` keeps
every kernel message.

### What the vendor initramfs did (and why `/` is now read-only)

Anbernic's vendor initramfs ran `e2fsck -y` on the root partition and mounted
it read-write with `noatime,nodiratime,noauto_da_alloc,barrier=0,data=ordered`.
Without the initramfs, the kernel replays the journal and mounts `/` read-only.
`baseos-init` runs the bundled static `e2fsck -y` only when
`/sys/fs/ext4/mmcblk0p5/errors_count` is non-zero, logs the exit status, and
keeps `/` mounted read-only (writable runtime files live on tmpfs and `/data`).

Cards that still boot through the vendor initramfs hand `baseos-init` a writable root,
and `baseos-init` leaves it alone, so one root filesystem works cleanly across old and
new boot states.

### Why some USB and Wi-Fi controllers start later

The vendor kernel probes each of its six USB host controllers sequentially
before starting `init`, spending about 0.3 s doing so. Marking EHCI 1, OHCI 1,
OHCI 2, EHCI 3, and OHCI 3 with status `late` causes the kernel to skip them
during early boot. `baseos-init` then loads `h700_late_usb.ko` in the background after
native boot acceptance (paced 1.5 s past frontend handoff); the module flips those nodes back to `okay` and creates
their platform devices under the same parent, so their sysfs paths stay
unchanged.

EHCI 2 intentionally stays `okay`: with every port 2/3 controller off at boot,
the OTG port failed to enumerate as a USB device and adb stopped working.
Leaving EHCI 2 enabled keeps USB device mode working reliably. (One minor side
effect is that USB bus numbers shift because EHCI 2 registers first as `usb1`.)

Since 1.6.0, the Linux device tree inside the native loader's
`image.bin` also sets `sdmmc@04021000` (`sdc1`, the Wi-Fi SDIO host) to `late`,
and the kernel command line adds
`initcall_blacklist=deeplay_encrypt_init,vin_init,brd_init rootfstype=ext4 elevator=noop`. That device
tree also sets the 1 ms switch-on delay of the eight always-on power rails to 0,
because the kernel would sleep 10 ms for each, and the command line leaves out
`earlyprintk`. It also leaves out `rcu_normal_after_boot`: RCU waits stay quick
while the system runs, so closing a button device takes well under a millisecond
instead of 26 to 60. The loader's first stage talks on the serial port at 1500000 baud;
Linux still uses 115200. On Wi-Fi models, `h700_late_sdc1.ko` starts `sdc1`
in the background right before `8821cs.ko` loads; non-Wi-Fi models never load
it. The stock fallback boot files stay unchanged.

### A side effect on `/dev/input`

The kernel clock starts at zero until the RTC driver sets it, and input devices
register before that happens. With the slower vendor boot files, the last input
device registered after the 1-second mark, giving `/dev/input` a modification
time of 1. With faster boot files, it often finishes before 1 second, leaving
the modification time at 0. Without udev, SDL's gamepad scanner initializes its
cached timestamp to 0 and skips scanning `/dev/input` when the directory's
timestamp is also 0 — causing games and frontends to see no gamepad.

To avoid that bug regardless of boot speed, `baseos-init` sets `/dev/input`'s
modification time to 1 right after mounting `/dev`. See the
[experiment notes](../experiments/h700-boot-speed/README.md#the-gamepad-that-sdl-could-not-find).

## Build contract

- `build/tools/kernel_gzip.py` derives the stock fallback boot files (`boot-package.bin`,
  `boot.img`, and the quiet `boot0` header change) from each model's prepared
  inputs, verifying that only the intended bytes changed. It also derives the
  older v1.3.0 gzip-only hashes so existing cards can be recognized during
  migration. `build/scripts/build-rootfs.sh` copies these files into `/usr/share/baseos/boot-gzip/`.
- `build/scripts/build-native-boot.sh <target>` (`make native TARGET=<target>`,
  called automatically by `build/scripts/build-all.sh`) prepares the matched
  gzip boot files, runs `build/tools/make-bootlogo.sh <target>` so the native
  loader's embedded LZ4 default logo matches the `bootlogo.bmp` written to `p2`,
  and runs `bootloader/native/build-release.py` inside the pinned
  `bootloader/Dockerfile` container. `build-release.py` compiles the fast native
  loader (`capsule.bin`, `firmware.bin`, `image.bin`, `recovery-toc.bin`,
  `generation.bin`, and `manifest`) for each model from its prepared inputs,
  with no device access required.
- `build/scripts/build-image.sh <target> --native-release <dir>` writes both the stock
  fallback files and the native loader files onto fresh card images, and copies
  the native files into `/usr/share/baseos/native/` (plus
  `/etc/baseos/native-generation`) inside the root filesystem so `.bosupd`
  updates deliver them too.

## Migration of existing cards

Updating an existing card uses a normal `.bosupd` file. Once the updater writes
the new root filesystem slot and restarts, `frontend-session` runs
`baseos-boot-migrate` before confirming the update trial. It runs up to two
one-time steps, skipping whichever is already done (on every ordinary boot of a
native release, `frontend-session` checks only the two completion markers
`/data/boot-pair-v2/complete` and `/data/boot-native-v1/done-<generation>`):

### Step 1: stock boot-pair migration (`pair`)

Brings cards from stock firmware or BaseOS v1.3.0 up to the v1.4.0 stock
fallback boot files (`OPTIMISING STARTUP: KEEP POWER ON`). It identifies the
installed U-Boot package and boot image by hash:

| Installed state | Meaning | What the migration does |
| --- | --- | --- |
| `original` | Vendor files with an uncompressed kernel | Writes and verifies both files (the card cannot boot between the two writes). |
| `gzip` | The v1.3.0 gzip-only pair | Writes and verifies the boot image, then the boot package (bootable after each step). |
| `fast` | The v1.4.0 fallback pair | Already done; writes nothing. |

Before writing, this step checks target identity, partition geometry, and
writable `/data`, ensures a durable backup exists on `/data` (reusing an intact
original backup in `/data/boot-gzip-v1/` if present, otherwise saving the
installed files in `/data/boot-pair-v2/`), and requires **external power or at
least 50% battery**. If battery is low and unplugged, it leaves no marker and
tries again on a later boot (which also defers Step 2 until Step 1 completes).
Finally it clears `boot0`'s serial debug byte (updating its checksum) if
`boot0` passes verification. It writes its completion marker to
`/data/boot-pair-v2/complete`.

### Step 2: fast native loader install (`native`)

Runs once Step 1 is complete and installs the release's native loader
generation (`SPEEDING UP BOOT`):

1. Checks the card layout, verifies the files in `/usr/share/baseos/native/`,
   and saves first-time backups of the areas it will touch under
   `/data/boot-native-v1/`.
2. **Holds the stock latch** before writing anything, so a reset at almost any
   point starts the stock fallback loader.
3. Writes `firmware.bin` (+40 MiB) and `image.bin` (+48 MiB) inside `p4`,
   where stock U-Boot never reads.
4. Updates `recovery-toc.bin` at sector 32800 if it has not already been
   installed (cards coming from v1.4.0 or older).
5. Writes the boot capsule body first and its 512-byte header last. If power
   drops mid-write, the header checksum fails and the chip's BootROM falls back
   to the untouched stock `boot0` at sector 512.
6. Reads back and verifies every area by SHA-256, clears the stock latch, syncs
   the unit's wake memory settings, and writes `/data/boot-native-v1/done-<generation>`.

Because the stock latch stays held throughout and the backup `boot0` stays
untouched, this step runs at **any battery level** and finishes in a few
seconds. The new fast loader takes effect on the next restart. If a write fails
before completion, the latch stays held so the handheld keeps booting stock,
and BaseOS tries up to three times before giving up for that generation.

### Power loss and recovery

The A/B rootfs slots do not cover the shared boot areas. A power loss mid-write
while migrating from `original` (Step 1), or during the brief moment Step 2
updates the recovery U-Boot package on a card coming from v1.4.0 or older, can
leave the stock fallback unbootable.

If a write or readback fails and restoring the previous U-Boot package cannot
be verified, `baseos-boot-migrate` halts startup, shows
**`BOOT UPDATE FAILED: KEEP POWER ON`**, and leaves adb running with the
previous copies in `/tmp`. Do not reset the handheld in that state; keep power
connected and restore over adb, or reflash the card on a computer.

## Validation

- `tests/test-kernel-gzip.py`, `tests/test-fast-boot-emulation.py`, and
  `tests/test-kernel-gzip-emulation.py` verify the derived stock-fallback files
  and run every model's U-Boot under Unicorn emulation.
- `tests/test-boot-migration.sh`, `tests/test-native-migration.py`, and
  `tests/test-native-health.sh` test both migration steps, write-failure
  rollbacks, and native health acceptance offline.
- `tests/test-root-mount.sh` and `tests/test-late-usb.py` verify read-only root
  handling and deferred USB controller matching across all eleven models.
- Detailed boot-speed measurements and bring-up evidence live in
  [experiments/h700-boot-speed/README.md](../experiments/h700-boot-speed/README.md)
  and [boot performance](09-boot-profiling.md).
