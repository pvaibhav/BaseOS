# 01. Root filesystem and init

The active rootfs is a 512 MiB ext4 slot that holds BusyBox, harvested vendor
libraries and BaseOS tools. `/bin`, `/sbin` and `/lib` link into `/usr`. In a
composed image, `/usr/lib` is a squashfs file that `baseos-init` mounts over the
directory. See [the `/usr/lib` image](#the-usrlib-image).

## 1. Build inputs

`build/scripts/build-rootfs.sh` combines:

- Static BusyBox and tools that `build/scripts/build-tools.sh` builds: GNU Bash (`/bin/bash`,
  while `/bin/sh` stays BusyBox `ash`), Dropbear, SFTP server, curl with CA
  certificates, `ewdbd` (adb), Avahi, `fbsplash`, `gptgrow`, `gptslot`,
  `axp-off`, `charger-wait`, `boot-clock`, `native-health`, `baseos-init`, `baseos-regs`,
  `baseos-udevd`, `baseos-refresh-calibrate`, `ewub`, and `e2fsck`.
- Custom kernel modules (`h700_speaker_amp.ko`, `h700_rumble_pwm.ko`,
  `h700_panel_refresh.ko`, `h700_late_usb.ko`, `h700_late_sdc1.ko`, plus
  `snd-usb-audio.ko` and helpers for models whose stock kernel omits USB audio)
  and the PanVK Vulkan driver.
- Vendor userspace that `build/manifest/harvest.list` selects: glibc, Mali/EGL/GLES,
  ALSA, wireless services, Bluetooth/BlueALSA/D-Bus, timezone data and modules.
- ARMHF compatibility libraries and loader, including stock fbdev Mali and
  SDL2 under `/usr/lib32`. The rootfs needs these whether or not the target has
  radios.
- `rootfs/overlay/`, copied last, plus generated device identity and runtime symlinks.

Preparation dereferences harvest paths inside the extracted vendor root and
normalizes the archive. List sonames in the allowlist. If you change the
required paths, prepare the affected targets again and refresh the cache.
`build/tools/verify_harvest.py` rejects incomplete archives during build, pack and
restore.

The rootfs build checks the AArch64 dependency closure and the ARMHF
loader/libc that `rtk_hciattach` requires. Other ARMHF applications still need
their own compatibility validation. `baseos-udevd` populates `/run/udev/data`
for input `event*`/`js*` devices and rebroadcasts `libudev` multicast hotplug
events (group 2) without shipping `systemd-udevd`. `baseos-init` links `/dev/fd` to
`/proc/self/fd` and `build/scripts/build-rootfs.sh` marks `libc.so.6` executable for
PortMaster compatibility. The build strips debug data from the GPU module with
ABI checks, and keeps ARMHF libraries as harvested. See
[boot performance](09-boot-profiling.md) and
[runtime panel refresh rate](14-panel-refresh-rate.md).

## 2. Runtime layout

| Path | Purpose |
| --- | --- |
| `/data` | Persistent p6 state: SSH keys, Bluetooth, entropy, time preferences, update state, and writable cache (`/data/cache`, auto-pruned at boot if `<24 MiB` free) |
| `/usr/lib` | Read-only squashfs image of the libraries, kernel modules and firmware |
| `/mnt/boot` | Empty mount point for tools that mount the p2 `boot-resource` partition, such as NextUI `Bootlogo.pak` |
| `/mnt/sdcard` | Active frontend card: usable TF2 p1, otherwise TF1 p7. On an [ewub](15-ewub.md) card, the chosen TF2 partition |
| `/mnt/SDCARD` | Compatibility symlink to `/mnt/sdcard` |
| `/mnt/system` | Temporary read-only TF1 mount for configuration and update discovery when needed |
| `/run`, `/tmp`, `/var`, `/dev/shm` | tmpfs runtime state |
| `/mnt/vendor` | Compatibility files shipped in the rootfs; no vendor partition mounted here |

The root filesystem stays mounted read-only on non-initramfs boots; writable
runtime state lives on tmpfs and `/data`. If `/sys/fs/ext4/mmcblk0p5/errors_count`
is non-zero, `baseos-init` runs `e2fsck -y` once and logs the result while leaving `/`
read-only. On a card that still boots through the vendor initramfs, the
initramfs mounts `/` writable and `baseos-init` leaves it alone. See
[boot files](12-kernel-gzip.md). If mounting p6 fails, `baseos-init` uses tmpfs for
`/data`, and state from that boot does not persist. Shutdown flushes persistent
mounts; see [power handling](05-runtime-power-network.md).

### The `/usr/lib` image

`build/scripts/build-image.sh` packs `/usr/lib` into the squashfs file
`/usr/share/baseos/usr-lib.sqfs` and leaves the directory empty. `build/manifest/usr-lib.sort`
packs early kernel modules and frontend startup libraries contiguously at byte 0
(higher priorities first) ahead of cold libraries and firmware. `baseos-init` mounts
the file read-only over `/usr/lib` through a loop device right after handling
the root filesystem. Everything `baseos-init` runs before that is static:
itself and the bundled `e2fsck`. On two-card (TF2) boots, `baseos-init` streams
the 14 MiB hot prefix sequentially at idle priority while `sdc0` is idle so
frontend libraries are already in page cache. A bare rootfs tree, such as the one
the QEMU test boots, has no image file and keeps its libraries in the directory.

The image exists because the card is slow. It reads about 20 MB/s, and a
frontend loads most of the 19 MB GPU library before it can draw. The image
uses LZ4 HC with 256 KiB blocks (128 KiB before 1.6.0). That halves the bytes, and the processor
unpacks LZ4 faster than the card delivers. On the RG SP, NextUI drew its first
frame about 0.7 s earlier, and the time to the handoff did not change. On an
RG40XX V, Slot read 18 MiB from the root partition before its first frame,
where release 1.3.0 read 32 MiB. gzip and xz images are smaller, but unpacking
them takes longer than the read they save.
[The experiment notes](../experiments/h700-boot-speed/README.md) have the
measurements.

The image has these consequences.

- `/usr/lib` is read-only, including the kernel modules and firmware under
  it. To try a changed library or module on a device, load it from another
  path or build a new image.
- The root stays ext4 (read-only at runtime), and an update payload is still one slot
  image. A card on an older release takes the update as before.
- The kernel caches the compressed blocks as well as the unpacked pages. Both
  are page cache, which the kernel gives up when a program needs the memory.
- If the image does not mount, no dynamic program can start. `baseos-init` writes a
  line to the kernel log and carries on with its static tools.
  `frontend-session` does not confirm an update on such a boot, so the third
  failed boot flips back to the previous slot.

The build guards against that case twice. `build/tools/lib_image.py` reads each
target's kernel configuration and refuses a kernel without the loop driver or
LZ4 squashfs built in. `build/scripts/build-image.sh` unpacks the image again and compares
every name, mode, owner, link and content with the directory before it
empties the directory.

## 3. Init and startup order

The kernel, or the vendor initramfs on a card that still has one, runs
`/init`. This is a regular executable script that executes BusyBox init.
`/etc/inittab` runs `/usr/sbin/baseos-init sysinit`, then waits for
`/usr/sbin/axp-off --short-press` to set the power-on delay. It respawns
`/usr/sbin/baseos-init frontend` (which executes normal frontends directly and
delegates maintenance, migration, installer, trial, and respawn sessions to
`frontend-session`) and a serial getty. It invokes `rcK` on shutdown.

`baseos-init sysinit` runs these steps in order:

1. Mount kernel interfaces (`/proc`, `/sys`, `/dev`). Give `/dev/input` the
   modification time 1 via `utimensat`, which SDL's gamepad scan needs without
   `libudev`; see [boot files](12-kernel-gzip.md#a-side-effect-on-devinput). If
   the kernel mounted `/` read-only and recorded ext4 errors exist, run
   `e2fsck -y` and leave `/` read-only. Mount the `/usr/lib` image through a
   loop device. Link `/dev/fd`, `/dev/stdin`, `/dev/stdout` and `/dev/stderr`
   into `/proc/self/fd`. Mount `devpts`, `debugfs`, and the tmpfs filesystems
   (`/dev/shm`, `/tmp`, `/run`, `/var`). Apply SP Super Standby where supported.
2. Handle charger-origin startup before ordinary initialization; see
   [charger-only boot](11-charger-only-boot.md).
3. Run read-only early work in parallel: load `mali_kbase.ko`, start
   `native-health --accept`, wait for a TF2 card if powered, mount `/data`
   (pruning `/data/cache/*` if fewer than 24 MiB remain free), and restore
   `/run/localtime`, entropy, and `/run/machine-id`. Join `mali_kbase.ko` and
   `native-health --accept` fail-closed before any storage writes occur.
4. Run first-boot storage expansion only when sysfs geometry shows unallocated
   space past p7. Check the system-update trial only when `/data/update/state`
   exists. Sample MENU through `/sys/kernel/debug/gpio` or `/run/boot-menu-held`
   and start `native-health --sync-wake-dram` in parallel on non-MENU boots.
   Join the TF2 wait, then select USB-storage mode before mounting frontend
   storage.
5. For normal startup (and when USB-storage preparation fails), mount TF1 p7
   read-only at `/mnt/system` if a TF2 card is present, and run `ewub boot` if
   that card is an ewub card or `baseos.conf` has a `tf2_frontends` line; see
   [ewub](15-ewub.md). Mount the partition it chose. Without a choice, mount
   usable TF2 p1 or fall back to TF1 p7. Scan TF1 synchronously for
   `baseos.conf`, `*.bosupd`, and `startup_sound.wav`. Resolve `baseos.conf`
   through the `/data` cache keyed by
   `BASEOS_BUILD`, default shadow hash, and `baseos.conf` stamp, running
   `baseos-config` synchronously on any mismatch. Run `baseos-update apply`
   synchronously if a `*.bosupd` file is present on either card, finish
   `native-health --sync-wake-dram` (logging failures to `/data/baseos-boot.log`),
   and attach `h700_speaker_amp.ko` with the resolved `headphone_pop_fix` value.
   Defer `/mnt/system` unmount (~60 ms RCU wait) and optional startup sound to
   an adopted background child, and start idle 14 MiB prefix prefetch of
   `usr-lib.sqfs` on two-card boots. Storage mode runs `baseos-config /dev/null`
   and skips card access, updates, wake DRAM sync, audio repair, and startup sound.
6. Start background services: `h700_rumble_pwm.ko`, `h700_panel_refresh.ko`,
   `baseos-udevd`, UTC `hwclock -u -s`, `baseos-wifi-init` on targets with Wi-Fi
   or Bluetooth, deferred `h700_late_usb.ko` (1.5 s) and USB audio modules (1.6 s),
   deferred `baseos-ntp` (2 s when enabled), and `/etc/init.d/dev` (2 s delay for
   SSH/SFTP and USB adb). USB adb starts earlier on a boot that shows an ewub
   screen. See [runtime notes](05-runtime-power-network.md).

Services that need a network do not block frontend startup. `devtmpfs` provides
device nodes, and `baseos-udevd` populates `/run/udev/data` for input devices
and rebroadcasts `libudev` hotplug events without shipping `systemd-udevd`.
Bluetooth starts D-Bus on demand.

## 4. Frontend session

`frontend-session` runs any pending boot-file or fast-loader migration
(`baseos-boot-migrate`) before confirming an update trial, and confirms the
trial when the session starts even if no frontend is installed. In USB-storage
mode it skips migration, waits for the gadget result, displays the storage
status and keeps the frontend stopped.

On a card set up by [ewub](15-ewub.md), the session uses only the partition
chosen at boot while that card is inserted. `/run/ewub/partition` names the
partition and the card's CID. If `/run/ewub/blocked` exists, the session leaves
TF2 alone and uses TF1. If it needs a card and finds an ewub card that was not
chosen from at boot, it runs `ewub boot` to choose. Other cards keep the order
TF2 p1, then TF1 p7.

Normal sessions retry card mounting and run pending `MinUI.zip`/`*.pakz`
installers. They then use the first of these entry points found on the card:

1. Generic frontend: `System/frontend` through `/lib/ld-linux-aarch64.so.1`, or
   `System/launch_frontend.sh` through `/bin/sh` if the binary is absent.
2. `System/slot`, invoked through `/lib/ld-linux-aarch64.so.1`.
3. `.system/h700/paks/MinUI.pak/launch.sh`, invoked through `/bin/sh`.
4. `spruce/scripts/runtime.sh`, invoked through `/bin/sh` using the
   `/mnt/SDCARD` alias for the selected card.

Only regular files on the mounted card qualify. Spruce's runtime owns its
startup and uses its own helpers from the extracted release; BaseOS does not
unpack spruceOS archives. Shell entry points do not need an executable bit.

The session exports every variable from `/etc/baseos-release` to installers and
all frontend entry points. These include `BASEOS`, version, build and device
metadata.

Slot runs with `SLOT_ROOT=/mnt/sdcard` and that working directory. You extract
its release on a computer; BaseOS does not unpack Slot archives. Because the
session invokes the loader, copied binaries work without an executable bit.
BaseOS does not ship Slot's optional AGS-102 `ags-net` helper.

Generic frontends run with `/mnt/sdcard` as their working directory, without
`SLOT_ROOT`. Like Slot, the binary must target BaseOS's glibc AArch64 runtime,
and the loader runs it without an executable bit. To configure a different
runtime or extra environment variables, use the shell launcher. The session
sends generic stdout/stderr to `/tmp/generic.log` and replaces the file on
each launch. If the selected launcher fails, its exit status goes to init for
respawn. The session does not fall through to another entry point.

Before the first handoff, the session waits a bounded time for `/dev/mali0`
and records `/run/boot-frontend-exec`. The marker survives session respawns.
Missing cards, missing frontends and installer errors display a status pill;
see [boot splash](04-boot-splash.md).

## 5. Configuration and compatibility

`baseos-init` caches `/run/baseos.conf` and `/run/shadow` under `/data` keyed by
`BASEOS_BUILD`, the default shadow hash, and TF1's `baseos.conf` metadata and
hash. Unchanged warm boots apply the cache inline without spawning a shell; any
edit or build update runs `baseos-config` synchronously before speaker-amp load
and network services start. `/etc/hostname` and `/etc/hosts` link to the
generated files in `/run`. See
[network identity](05-runtime-power-network.md#hostname-and-mdns).

- `systemctl` handles Bluetooth start, restart, stop and `is-active`.
  Unsupported `is-active` queries return 3; other unsupported operations
  succeed without output. Starting Bluetooth starts D-Bus first if it is not
  running.
- `timedatectl` supports `show` for Timezone/NTP/NTPSynchronized,
  `set-timezone`, `set-ntp` and the boot-time `apply` operation. Preferences
  live in `/data/timezone` and `/data/ntp-enabled`, and the runtime timezone
  link is `/run/localtime`. NTP is off by default and runs asynchronously when
  enabled.
- `/mnt/vendor/ctrl/setBluetooth.sh` provides the vendor-compatible Bluetooth
  initialization interface.
- `poweroff` and `reboot` go through BaseOS shutdown wrappers; see
  [power handling](05-runtime-power-network.md).

`/etc/baseos-release` includes the exact target, frontend family, model string,
panel rotation, version and build. The `dmenu.bin` model-string stub supports
frontends that detect hardware through the vendor path. `devices.json` holds
the device profiles.

## 6. Frontend PortMaster OS contract

BaseOS keeps its rootfs minimal and leaves PortMaster's userspace stack
(Python, GNU utilities, SDL2 add-ons, game libraries) to the frontend or its
PortMaster runtime so frontends stay portable across hardware platforms and
BaseOS OTA images stay small and fast. BaseOS guarantees the OS-level
primitives that a frontend-owned runtime cannot cleanly fake from a FAT card:

- **`baseos-udevd`**: event-driven input udev daemon populating
  `/run/udev/data/c13:*` for `event*`/`js*` devices and rebroadcasting
  `libudev` netlink group-2 hotplug events (`gptokeyb`, USB/BT controllers).
- **`/bin/bash` + `/dev/fd`**: static GNU Bash 5.2 (`/bin/sh` stays BusyBox)
  and `/dev/fd` (+ `stdin`/`stdout`/`stderr`) links for `>(...)` process
  substitution.
- **Executable `libc.so.6`**: `/lib/aarch64-linux-gnu/libc.so.6` is mode `0755`
  for glibc version probing on read-only `/`.
- **Hardware GPU & ARMHF ABI**: 64-bit and 32-bit Mali/EGL/GLES, the ARMHF
  loader (`/lib/ld-linux-armhf.so.3`) and `lib32/libSDL2-2.0.so.0`, plus
  `libmali.so.1 -> libmali.so.0` and `lib32/lib{EGL,GLESv2,mali}.so`.
- **Writable cache & mount primitives**: writable `/root/.cache -> /data/cache`
  (`XDG_CACHE_HOME=/data/cache`), plus BusyBox `unshare -m` and the vendor
  kernel's `overlayfs`, `squashfs` (zlib/lz4/lzo/xz), `loop`, `uinput`,
  `devtmpfs`, and `COMPAT` (ARMHF) support for isolated per-port runtimes.

## 7. Logs

BaseOS boot, session, installer, update and adb diagnostics append to
`baseos-boot.log` at the root of the active frontend card. Until the card
mounts, early messages go to `/data/baseos-boot.log`. Missing or unwritable
cards and USB-storage mode use the fallbacks described in
[boot I/O](10-boot-io-audit.md). Slot output stays in `/tmp/slot.log`, and NTP
output in `/var/log/baseos-ntp.log`.
