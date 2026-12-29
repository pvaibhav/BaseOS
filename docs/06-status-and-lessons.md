# 06. Hardware validation and constraints

## 1. Validation coverage

Hardware validation is specific to each device. A successful image build or
QEMU smoke test does not prove hardware support on every target.

| Capability | Validated coverage | Remaining checks |
| --- | --- | --- |
| Boot, storage expansion and NextUI launch | RG40XX V | Per-target first-boot and upgrade checks |
| Display, input, audio and GLES | NextUI on RG40XX V | Per-target validation |
| Static boot logo and status pills | RG40XX V; rotated panel on RG28XX | Other panel profiles |
| Suspend-to-RAM | RG40XX V | Long-duration standby current |
| Wi-Fi | RG40XX V association; RG34XX SP network access | Per-target startup and reconnect checks |
| SSH/SFTP | RG40XX V | Per-target validation |
| USB adb (`ewdbd`) | RG SP and RG28XX: `shell_v2` exit codes and split stdout/stderr, `9.2–9.3 MB/s` checksum-matched push/pull, `forward`/`reverse`, `getprop`/`logcat`/`screencap`, `tcpip 5555` refused cleanly, `soft_connect` reconnect after `adb kill-server`; config-tested across all 11 profiles | Per-target checks on remaining models |
| USB mass storage | RG40XX V TF1 data partition; RG SP single-function MENU-held USB mass storage (physical button test, adb disabled) | Whole TF2 with real cards; Windows host check |
| Several frontends on TF2 ([ewub](15-ewub.md)) | RG35XX SP: set up a two-partition card, ran NextUI and Slot from it, early release of A erased nothing, adb during the setup screen | Swapped cards; failed setup; USB storage with several partitions; the other ten models |
| HDMI | RG40XX V hotplug in both directions | Per-target validation |
| Bluetooth audio | Daemon startup | Pairing and playback |
| A/B updates | RG40XX V slot flip, slot B boot, `/data` persistence and trial confirmation | Hardware rollback after failed boots |
| GPT visibility attributes | RG40XX V boot | Windows drive-letter and format-prompt behavior |
| Charger-only boot and PMIC shutdown | RG SP; POWER-hold startup on RG34XX SP | Per-target charging and power behavior |
| Hostname and mDNS | RG34XX SP network validation | Per-target and host-network compatibility |
| Boot files without the initramfs, and their migration | RG SP: update from 1.3.0, migration on first boot, warm restarts, a cold power-on, an empty TF2 slot, sleep and wake. RG40XX V: update from 1.3.0, migration on first boot, warm restarts with Slot on TF2, sleep and wake. RG34XX SP: the same | The other eight targets |
| USB host controllers started by `h700_late_usb.ko` | RG SP: six root hubs present, adb over USB, sleep and wake, a USB audio adapter on the OTG port. RG40XX V and RG34XX SP: six root hubs present, adb over USB, sleep and wake | A device on one of the five controllers the module starts; the other eight targets |
| Fast native loader (1.5.x) | Users report the 1.5.1 fast start on RG SP, RG40XX V, RG28XX, RG34XX SP, RG34XX and RG35XX Plus. RG28XX (1 GiB LPDDR4): 1.5.2 zero-tuned LPDDR4 fix; 1.5.4 OTA migration, fast boot, repeated `mem` sleep/wake cycles, and mismatched-stock wake overlay on silicon. All 11 models' wake handover verified in emulation. `stable` v1.5.5 adds per-unit DRAM DQ bit-delay training (DST) with Silicon-ID-bound caching in sector 16 (validated on RG SP and in 108-case emulation) to fix LPDDR4 timing corruption seen on RG35XX Plus | Hardware sleep/wake reports across remaining models (especially LPDDR4 CubeXX/RG40XX/RG34XX SP and 1-rank LPDDR3 RG40XX V); DDR3 wake on silicon |
| v1.6.0 boot optimizations (RO root, late `sdc1`, SPL SPI9 overlap) | RG SP: OTA migration, `2.58 s` 4-boot median (`~5.1 s` to Slot first frame), RO `/` with 0 EROFS, `[noop]` scheduler, Wi-Fi DHCP + SSH (`55/55`), `mem` sleep/wake + Wi-Fi recovery. RG28XX: OTA migration, `2.61 s` 4-boot median, RO `/` with 0 EROFS, zero `sdc1` RTO / `8821cs` load (`55/55`). All 11 models built, QEMU-tested, and verified offline | Hardware checks on the other nine models |
| `/usr/lib` served from a squashfs image | RG SP, RG28XX, RG40XX V, and RG34XX SP: OTA update, warm restarts, sleep and wake, all on-device checks | The other seven targets; a normal power-off and power-on; a 32-bit program |
| Vulkan (Mesa PanVK on `mali_kbase`) | RG CubeXX: compute and draw checks (0 errors), 720×720 FIFO swapchain at 59.6 fps (30 fps rotated), Halo 2 via hakuX. RG SP (720×480) and rotated RG28XX (480×640 -> upright 640×480): PanVK 1.3 compute shader + `VK_KHR_display` PASS with writable `/data/cache/mesa_shader_cache` | Hardware validation on remaining models |
| USB audio (`snd-usb-audio` modules) | RG34XX with USB headphones; RG28XX background module loading (`snd_usb_audio`, `snd_usbmidi_lib`, `snd_hwdep`); module ABI verified across all six models whose stock kernel lacks it | Live USB DAC playback on RG28XX, RG35XX H, RG35XX Pro, RG35XX SP, and RG CubeXX |
| Software PWM rumble (`h700_rumble_pwm`) | RG SP and RG28XX: live `ANBERNIC-keys` `EV_FF` (`FF_RUMBLE`, `min=40 max=60`) and `moto` sysfs; unit tests and kernel ABI checks across all 11 profiles | Per-target hardware feel and suspend checks |
| Limbo-free default reboot & poweroff (`axp-off`, `power-quiesce.sh`) | RG SP and RG28XX: 4/4 consecutive plain USB `reboot`s with zero black-screen limbo; host unit tests for AXP2202 `SOFT_PWROFF` (`0x27=0x01`) and quiesce/unmount paths | Cold poweroff/power-on validation across remaining models |
| `baseos-udevd` & PortMaster OS contract (`/bin/bash`, `/dev/fd`, `unshare -m` + `overlayfs`, Mali/lib32 aliases) | RG SP (`24 KB` RSS, `1.46 ms` `/dev/uinput` `libudev` hotplug) and RG28XX (`24 KB` RSS, `1.74 ms` hotplug): coldplug + hotplug, `/bin/bash >(...)`, `unshare -m` + `overlayfs`, executable `libc.so.6`, `libmali.so.1` & `lib32` dev-name aliases (`55/55` on both) | Live frontend PortMaster pak runs across remaining models |
| Runtime panel refresh rate (`h700_panel_refresh`, `baseos-refresh`, `baseos-refresh-calibrate`) | RG SP (`59.569 Hz` stock, `48–60.5 Hz` safe, `10–150 Hz` unsafe + dead-man auto-revert, Slot `SIGSTOP`/`SIGCONT`, `err=0 skip=0`) and RG28XX (`57.732 Hz` stock, `48–60.137 Hz` safe, `10–150 Hz` unsafe + dead-man auto-revert, NextUI/keymon `SIGSTOP`/`SIGCONT`, `err=0 skip=0`) | Visual upper/lower glass limit reports across all 11 panel variants |

## 2. Boot and build constraints

- Root ext4 needs a journal and the feature mask the vendor kernel supports.
  `/init` must be a regular executable script. See
  [boot chain](00-boot-chain-and-partitions.md).
- Boot-critical scripts must be executable. Tool source hashes must match the
  build stamp before packaging. See [image build](02-image-build-and-flash.md).
- `/dev/input` must not have a modification time of zero, or SDL without udev
  finds no gamepad. A kernel that registers its input devices within the first
  second leaves it at zero, so `baseos-init` sets it. See
  [boot files](12-kernel-gzip.md#a-side-effect-on-devinput).
- HDMI switching needs the `debugfs` display interface, which `baseos-init` mounts.
  See [rootfs and init](01-rootfs-and-init.md).
- Framebuffer draws must finish before frontend handoff. Panel rotation comes
  from the device profile. See [boot splash](04-boot-splash.md).
- Keep the vendor USB role selection, and check configfs attribute contents
  rather than their synthetic file sizes. See [USB access](08-usb-adb-and-otg.md).
- Growing a partition while a sibling is mounted requires `BLKPG`, which
  `gptgrow` uses. See [storage expansion](03-first-boot-and-expand.md).

## 3. Development validation

QEMU tests cover generic userspace. Use hardware validation for vendor-kernel
interfaces, drivers, display orientation, suspend and power handling. After
changing the harvest, check the runtime library closure on the target.

See [CONTRIBUTING.md](../CONTRIBUTING.md) for the build and test commands, and
the relevant subsystem document for its acceptance criteria.

## 4. Open work

- Complete the remaining hardware checks above across supported H700 models.
- Define a `/data` schema migration before storing state that cannot be
  regenerated.

## 5. Frontend boundary

BaseOS owns hardware support, system services, storage, updates and the session
handoff. Frontends are installed separately on the card and are not BaseOS
build dependencies.
