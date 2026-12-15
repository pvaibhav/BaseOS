# v1.6.0 udev, PortMaster, power, and panel refresh decisions

This note records the benchmarks, hardware findings, and architectural
decisions behind four major v1.6.0 additions so future work does not re-litigate
or accidentally undo them.

## 1. `baseos-udevd` vs `systemd-udevd` (PR #40)

PortMaster's `gptokeyb` and SDL2 builds linked against `libudev` need two
things: `/run/udev/data/c13:<minor>` input capability tags (`ID_INPUT`,
`ID_INPUT_JOYSTICK`, `ID_INPUT_KEYBOARD`, `ID_INPUT_MOUSE`, `ID_INPUT_KEY`) for
coldplug enumeration, and `NETLINK_KOBJECT_UEVENT` group-2 (`udev`) multicast
broadcasts when a controller or `/dev/uinput` virtual device appears.

PR #40 proposed harvesting `systemd-udevd` + `libsystemd-shared` and running
`udevd --daemon` + `udevadm trigger` during boot. NextUI's experimental
`PORTS.pak` used a polling shell script (`udev.sh`) over a tmpfs `/run/udev`.
BaseOS built a small static C daemon (`src/baseos-udevd.c`) instead.

### Live benchmark on RG SP (4 warm fast-native boots each)

| Metric | Baseline (no udev) | `baseos-udevd` (static C) | PR #40 `systemd-udevd` | NextUI `udev.sh` |
| --- | ---: | ---: | ---: | ---: |
| RG SP median boot time | `2.490 s` (`post 1.286 s`) | `~2.490 s` (`+0 ms`) | `2.894 s` (`+404 ms`, `post 1.673 s`) | N/A (pak-only) |
| Disk footprint | `0` | `129 KB` (0 deps) | `1.25 MB` + `6.7 MB` libs | `1.5 KB` sh + awk |
| Processes / RSS | `0` | `1` / `24 KB` | `5` / `11,800 KB` (492x) | polling loop (0.5 s) |
| Coldplug `/run/udev/data` | No | Yes | Yes | Yes |
| Real `libudev` `/dev/uinput` hotplug | No | **`1.26–1.74 ms`** | `104.84 ms` (83x slower) | No |
| Requires re-harvesting all 11 models? | No | No | Yes | No |

Measurements used a test binary linked against the harvested `libudev.so.1`
opening a real `udev_monitor_new_from_netlink(udev, "udev")` (group 2) and
creating a virtual keyboard via `/dev/uinput`. On final v1.6.0 builds,
`baseos-udevd` measured `24 KB` RSS and `1.46 ms` hotplug latency on RG SP and
`1.74 ms` on RG28XX, with zero measurable boot regression.

## 2. PortMaster OS contract vs shipping a PortMaster userspace in BaseOS

PR #40 also proposed shipping ~48 MiB of PortMaster userspace in BaseOS (Python
3, GNU coreutils/findutils/grep/sed/util-linux, SDL2 add-ons, FFmpeg, codecs,
X11/Wayland/cairo libraries, extra ARMHF packages). We evaluated combining PR
#40 with NextUI's self-contained `PORTS.pak` and declined the userspace stack in
favor of a lean OS contract (documented in
[docs/01 §6](../../docs/01-rootfs-and-init.md#6-frontend-portmaster-os-contract)):

- **Frontend portability across hardware**: frontends like NextUI and spruceOS
  run across multiple chipsets (H700, TG5040, etc.). Putting PortMaster's
  userspace inside BaseOS would make ports depend on H700-only OS libraries and
  break user expectations across devices, whereas a frontend-owned PortMaster
  runtime works consistently across hardware.
- **OTA size and reproducibility**: shipping the full userspace stack would
  nearly double every `.bosupd` download (~67 MB -> ~110–140 MB) for all 11
  models—including users who never run ports—and pin BaseOS to mutable upstream
  Ubuntu archive packages and SDL2 ABI versions that clash with frontends
  shipping their own SDL2.
- **No technical blocker**: all 11 vendor H700 kernels already have
  `CONFIG_OVERLAY_FS=y`, `CONFIG_SQUASHFS=y` (zlib/lz4/lzo/xz),
  `BLK_DEV_LOOP=y`, `INPUT_UINPUT=y`, `NAMESPACES=y`, `DEVTMPFS=y`, and
  `COMPAT=y` (ARMHF), and BaseOS's BusyBox has `CONFIG_UNSHARE=y`. Frontends run
  as root and can mount isolated per-port runtimes via `unshare -m` +
  `overlayfs` without modifying BaseOS's read-only `/`.
- **What BaseOS ships instead (the OS contract)**: only the OS-level primitives
  a FAT-hosted pak cannot cleanly provide—`baseos-udevd`, static GNU Bash 5.2
  (`/bin/bash`, `+730 KB` in `.bosupd`; `/bin/sh` stays BusyBox) as a low-risk
  convenience so scripts starting with `#!/bin/bash` work without a `/usr/bin`
  overlay, `/dev/fd` links for `>(...)`, executable `libc.so.6`, hardware
  64-bit/32-bit Mali/EGL/GLES + `libmali.so.1` + `lib32/lib{EGL,GLESv2,mali}.so`
  dev-name aliases, writable `/root/.cache -> /data/cache`, and automated
  on-device validation of `unshare -m` + `overlayfs` in `validate-on-device.sh`.

## 3. Limbo-free default reboot and poweroff

Stock BusyBox `init`'s `rcK` teardown frequently left H700 handhelds in a
black-screen limbo on reboot (especially with USB attached), forcing individual
frontends and tools to ship hardware-specific workarounds.

BaseOS v1.6.0 fixes this in the OS by default:

- `overlay/usr/share/baseos/power-quiesce.sh` marks `/run/baseos-shutting-down`
  (preventing `frontend-session` respawn), stops processes holding `/mnt/sdcard`
  or `/data`, saves `/data/random-seed`, disables swap, disconnects any active
  USB mass-storage gadget, syncs, unmounts nested/loop mounts cleanly, and
  remounts persistent filesystems read-only.
- `baseos-reboot` performs a direct kernel restart (`busybox reboot -f`) after
  quiescing instead of blocking inside BusyBox `rcK`. Verified 4/4 clean USB
  reboots in a row on both RG SP and RG28XX.
- `baseos-poweroff` invokes `axp-off --now`, which verifies every persistent
  mount is read-only before masking AXP2202 IRQ enables (`0x40..0x44`),
  clearing pending IRQ statuses (`0x48..0x4C`), setting `PWROFF_EN`
  (`0x22=0x0A`), settling 50 ms, and writing `SOFT_PWROFF` (`0x27=0x01`) as a
  plain store rather than read-modify-write so stock's `PWROK`-restart bit
  (`0x08`) is explicitly cleared.

## 4. Runtime panel refresh rate (`h700_panel_refresh.ko`)

- **Sysfs-first ABI**: `/sys/kernel/baseos_panel/` lets C/Rust frontends and
  emulators switch rates (e.g. 59.727 Hz GBA, 50.000 Hz PAL) with one `write()`
  syscall and zero fork/exec latency; `baseos-refresh` is a thin shell helper on
  top.
- **Zero display errors**: register writes wait for the `TCON0_DEBUG`
  scanline-1 wrap so changes latch cleanly in vblank (`err=0`, `skip=0`).
- **Safe default + unlocked discovery**: defaults lock to `[48000, safe_max]`
  mHz (`60137` on RG28XX, `60500` on the other 10 models) using zero-relock
  `VT` + `PLL_VIDEO0` fractional SDM. Setting `allow_unsafe=1` unlocks
  `10000..150000` mHz with a kernel `revert_ms` dead-man timer so an unsupported
  panel rate automatically snaps back to stock.
- **Visual calibration required**: H700 TCON error counters remain `0` even when
  panel glass loses sync. `baseos-refresh-calibrate` pauses the active frontend
  (`SIGSTOP`), takes exclusive `EVIOCGRAB` on all `/dev/input/event*` devices so
  button presses cannot leak into the frontend, snapshots/restores `/dev/fb0`
  and `disp2` crop on exit, and binary-searches lower and upper limits down to
  `0.01 Hz`, writing a shareable JSON + TXT hardware report to `/mnt/sdcard/`.
