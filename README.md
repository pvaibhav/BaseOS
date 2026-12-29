# BaseOS

BaseOS is a small, fast operating system for Anbernic RG XX handhelds. It
handles the hardware and starts your choice of frontend:
[NextUI](https://nextui.loveretro.games), [Slot](https://slot-cfw.fyi),
[spruceOS](https://spruceui.github.io), [and more](#frontends), or your own.
It has no menu of its own, except an optional [picker](docs/15-ewub.md) for
cards that hold several frontends.

**[Installation guide](https://github.com/pvaibhav/BaseOS/wiki/BaseOS-Install-Guide)** · **[Download latest release](https://github.com/pvaibhav/BaseOS/releases/latest)**

## Supported devices

All 11 Anbernic H700 handhelds are supported:

- RG28XX
- RG34XX, RG34XX SP
- RG35XX Plus / 2024, RG35XX H, RG35XX Pro, RG35XX SP
- RG40XX H, RG40XX V
- RG CubeXX
- RG SP

## Startup time

![BaseOS startup time fell from 6.7 seconds in v1.0.0 to 2.26 seconds in v1.7.0 and 1.7 seconds in v1.7.2](docs/assets/boot-times.svg)

Startup time is measured from power-on until BaseOS starts your frontend.

## Features

- Full hardware support: display, sound, controls, Wi-Fi, Bluetooth audio, HDMI,
  LEDs, deep sleep, and USB audio on every model.
- Vulkan 1.3 support alongside OpenGL ES, including Vulkan slang shaders in
  RetroArch.
- Experimental [live screen refresh-rate control](https://github.com/pvaibhav/BaseOS/wiki/Panel-Refresh-Rate-Calibration)
  to match exact console rates like 50 Hz or 59.73 Hz on the fly.
- Softer, adjustable vibration instead of harsh full-voltage rumble.
- Read-only system partition to protect against SD card corruption, with
  automatic card expansion on first boot.
- One-file updates that leave your games, saves, and settings untouched.
- Dedicated USB storage mode, Wi-Fi SSH/SFTP, and fast USB adb via
  [ewdb](https://github.com/BrandonKowalski/ewdb).
- Optional startup sound: place a short WAV file named `startup_sound.wav` at
  the root of TF1's `BASEOS` partition.

## Frontends

Put one frontend on a card and follow the
[Installation guide](https://github.com/pvaibhav/BaseOS/wiki/BaseOS-Install-Guide)
for setup. To keep several on one TF2 card and choose between them at startup,
use [ewub](docs/15-ewub.md).

- **[NextUI](https://nextui.loveretro.games):** official v6.15.0 and later work
  directly on BaseOS without stock-OS workarounds.
- **[Slot](https://slot-cfw.fyi):** focused Game Boy, Game Boy Color, and Game
  Boy Advance frontend. For RetroAchievements and cheats, try
  [my Slot fork](https://github.com/pvaibhav/slot).
- **[spruceOS](https://spruceui.github.io):** full-featured frontend with
  optional two-card setup through its installer.
- **[pocket-ui](https://github.com/robbyczgw-cla/pocket-ui):** browse your
  games on a shelf of 3D boxes and pick **Continue** to resume a game.
  Use the BaseOS card ZIP for either a one-card or two-card setup.
- **[plorpOS](https://github.com/thwonp/plorpOS):** fast frontend with a full
  music player and a wide range of systems. For the RG SP, RG34XX SP, RG35XX H,
  RG35XX SP and RG28XX.
- **[omega-zero](https://oauramos.github.io/omega-zero/):** a shelf of carts and
  discs for Game Boy, Game Boy Color, Game Boy Advance, SNES and PlayStation.
  Made for the RG35XX SP; other models are less tested.
- **[Start-UI](https://github.com/plutoncas-spec/Start-UI):** minimalist
  frontend for classic systems up to PlayStation. RG34XX only for now.
- **Your own frontend:** place a glibc AArch64 binary at `System/frontend` or a
  shell script at `System/launch_frontend.sh` on your card.

## Installation and updates

**Fresh install:** [download your model's `.img.zip`](https://github.com/pvaibhav/BaseOS/releases/latest),
flash it to TF1, and boot once to expand the card before adding a frontend.
Follow the [Installation guide](https://github.com/pvaibhav/BaseOS/wiki/BaseOS-Install-Guide)
for one-card and two-card setup.

**Updating:** copy your model's `.bosupd` file to the root of your frontend card
and restart. Your games, saves, and settings stay put. On a card with several
frontends, use the partition that will start, or TF1. See the
[update guide](https://github.com/pvaibhav/BaseOS/wiki/BaseOS-Install-Guide#how-to-update-baseos)
for details or troubleshooting with `baseos-boot.log`.

## Settings

Edit `baseos.conf` at the root of TF1's visible `BASEOS` partition, then
restart. Settings stay on TF1 even when your frontend is on TF2, and survive OS
updates.

```ini
hostname=my-handheld
mdns=true
```

- `hostname`: network name for your handheld. Defaults to its model ID, such as
  `rg34xxsp`. Use 1 to 63 letters, digits, or hyphens, with no hyphen at either
  end.
- `mdns`: connect over Wi-Fi as `<hostname>.local`. Enabled by default. Set to
  `false` to turn it off.
- `ssh_password`: root SSH password. Defaults to `root` if omitted or empty.
  Stored as plain text without quotes; do not reuse an important password.
- `headphone_pop_fix`: set to `true` to try the headphone exit-pop fix. Off by
  default because it can use more battery while awake. The speaker pop fix is
  always on.
- `tf2_frontends`: split the TF2 card into one partition per frontend. See
  [ewub](docs/15-ewub.md) for the full guide.

## USB access

- **USB storage:** hold **MENU** while plugging in a USB-C cable. If the
  handheld does not start on its own, hold Power for 3 to 4 seconds while
  keeping MENU held until **USB STORAGE: EJECT BEFORE RESTART** appears. Eject
  the drive on your computer before restarting.
- **USB adb:** connect a data-capable USB-C cable before powering on. If adb
  stops working after unplugging, restart with the cable connected.

## How it works

BaseOS pairs Anbernic's unchanged Linux kernel and hardware drivers with a
minimal BusyBox system and a fast custom bootloader, keeping the stock
bootloader on the card as an automatic fallback.

Build instructions and technical docs live in [CONTRIBUTING.md](CONTRIBUTING.md).

## License

BaseOS's own scripts, userspace tools, and documentation are licensed under the
[MIT License](LICENSE). Out-of-tree Linux kernel modules (`drivers/kernel-modules/h700-*`) and
U-Boot SPL integration code (`bootloader/spl/`) are licensed
under GPL-2.0.

BaseOS releases also bundle third-party open-source software and stock firmware
components harvested from Anbernic's images, which remain under their
respective licenses and are not covered by BaseOS's MIT license. See
[THIRD-PARTY-LICENSES.md](THIRD-PARTY-LICENSES.md) for the component list,
upstream source references, and license texts shipped in
`/usr/share/licenses/`.
