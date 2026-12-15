# BaseOS

BaseOS is a small, fast operating system for Anbernic RG XX handhelds. It
handles the hardware and starts your choice of frontend:
[NextUI](https://nextui.loveretro.games), [Slot](https://slot-cfw.fyi),
[spruceOS](https://spruceui.github.io), or your own. It has no menu of its own.

**[Installation guide](https://github.com/pvaibhav/BaseOS/wiki/BaseOS-Install-Guide)**

## Startup time

![Total BaseOS startup time across releases, from about 6.7 seconds to 2.58 seconds in v1.6.0](assets/boot-times.svg)

These times include kernel loading but not frontend loading (measured across
warm restarts on RG SP; `2.58 s` on RG SP and `2.61 s` on RG28XX in v1.6.0).

v1.4.0 also loads NextUI about 0.7 seconds faster and Slot about 0.3 seconds
faster; v1.6.0 brings RG SP power-on to Slot's first frame down to about 5.1 s.

## Features

- Display, sound, controls, Wi-Fi, HDMI, LEDs, deep sleep, Vulkan (via Mesa
  PanVK), supplemental USB audio drivers, smoother software PWM rumble, and
  experimental live panel refresh-rate control (`baseos-refresh`).
- A small, read-only root system with minimal background activity, reliable
  reboot and poweroff, and lean OS primitives (`baseos-udevd`, static
  `/bin/bash`) for frontend-owned PortMaster runtimes.
- Automatic expansion to use the full SD card on first boot.
- Updates by copying one file to your card. Games, saves and settings stay put.
- SSH/SFTP over Wi-Fi and modern adb over USB (using
  [ewdb](https://github.com/BrandonKowalski/ewdb)), enabled by default.
- Dedicated USB storage mode to access your card from a computer.
- Optional startup sound: put `startup_sound.wav` at the root of TF1's BASEOS
  partition. Use a short WAV clip; other formats are not supported.

## Installation and updates

For a fresh install, [download your model's BaseOS release](https://github.com/pvaibhav/BaseOS/releases/latest),
unzip its `.img.zip` and flash the `.img` to TF1. Flashing erases the card. Put
TF1 into your handheld and power it on once so BaseOS can expand the card to its
full capacity. When the screen says **ADD FRONTEND TO SD CARD**, power off and
copy your frontend onto TF1's visible `BASEOS` volume, or onto a separate TF2
card. **Do not copy files to TF1 before that first boot**, as expansion formats
the `BASEOS` partition, and **do not reformat TF1 after flashing BaseOS.** A
usable TF2 card takes priority.

Use one frontend per card. FAT32 works with all three frontends; NextUI also
supports exFAT on TF2. Follow the
[installation guide](https://github.com/pvaibhav/BaseOS/wiki/BaseOS-Install-Guide)
for one-card or two-card setup.

To update BaseOS, copy your model's `.bosupd` to the root of your frontend card
and restart. If your card is updating from before v1.4.0, keep power connected
(or at least 50% battery) during its one-time startup optimisation, and let it
finish without switching off. Once that earlier startup optimisation is
complete, the fast boot loader (v1.5.2 onward) installs at any battery level on
the first start after updating (showing **SPEEDING UP BOOT**) and takes effect
on the next restart. If the earlier optimisation is still waiting for power,
connect the charger and restart. When an update changes the fast loader itself,
the handheld may restart once automatically on its way to installing the new
loader — just let it finish.

If startup looks wrong, check `baseos-boot.log` at the root of the card. It
says which startup ran and why.

### Frontends

- **NextUI:** [official v6.15.0 and later](https://github.com/LoveRetro/NextUI/releases/latest)
  support H700 natively. Extract the `-base.zip` or `-all.zip` archive and copy
  its contents to your frontend card's root. Keep `MinUI.zip` zipped. BaseOS
  installs it automatically. You don't need a separate H700 fork or the
  stock-OS `dmenu.bin` setup. [NextUI installation guide](https://nextui.loveretro.games/getting-started/installation/).
- **Slot:** extract its [H700 release](https://github.com/BrandonKowalski/slot/releases/latest)
  and copy the contents of `slot-<version>` to the card root, including the
  complete `System/` folder. Put unzipped games in `Games/GB/`, `Games/GBC/`
  or `Games/GBA/`, and optional BIOS files in `BIOS/`. Update by replacing
  `System/` with the folder from the new release. [Slot guide](https://slot-cfw.fyi).
  For RetroAchievements, cheats and a few extra goodies, try
  [my Slot fork](https://github.com/pvaibhav/slot).
- **spruceOS:** extract the full [release archive](https://github.com/spruceUI/spruceOS/releases/latest)
  and copy all contents, including hidden folders, to the card root. The card
  should then contain `spruce/scripts/runtime.sh`. The
  [spruceOS Installer](https://github.com/spruceUI/spruceOS-Installer/releases/latest)
  can set up a separate TF2 card; skip its TF1 image step if BaseOS is already
  installed. [spruceOS installation guide](https://github.com/spruceUI/spruceOS/wiki/01.-Installation-Instructions).
- **Your own frontend:** add `System/launch_frontend.sh` or a glibc AArch64
  binary at `System/frontend`. The binary takes priority. Scripts run through
  `/bin/sh`. Both run from the card root and need no executable bit.

## Settings

Edit `baseos.conf` at the root of TF1's visible partition, then restart.
Settings stay on TF1 even when your frontend is on TF2, and they survive OS
updates.

```ini
hostname=my-handheld
mdns=true
```

- **`hostname`**: your device's network name. Defaults to its model ID, such as
  `rg34xxsp`. Use 1–63 letters, digits or hyphens, with no hyphen at either end.
- **`mdns`**: connect using `<hostname>.local` over Wi-Fi. Enabled by default.
  Set `false` to disable it.
- **`ssh_password`**: set your SSH password. Defaults to `root` if omitted or
  empty. `baseos.conf` holds it as plain text, so don't reuse an
  important password. Write it without quotes. BaseOS trims surrounding spaces.
- **`headphone_pop_fix`**: set `true` to try the headphone exit-pop fix. It is
  off by default because it can use more battery while awake. The speaker pop fix is
  always enabled. See [audio support](docs/05-runtime-power-network.md#speaker-and-headphone-pop-repair).

Omitted settings use their defaults. Lines starting with `#` are comments, but
a `#` within an SSH password is part of the password.

## USB access

For adb, connect a data-capable USB-C cable before powering on. If adb stops
working after unplugging it, restart with the cable connected.

For USB storage, hold **MENU** while connecting the cable. If the handheld
doesn't start automatically, hold Power for 3–4 seconds. Release Power when it
starts, but keep holding MENU until you see **"USB STORAGE: EJECT BEFORE
RESTART"**.

Eject the drive on your computer before restarting the handheld. USB storage
mode turns off adb while active; restart without holding MENU to return to
normal.

## Supported devices

- Anbernic RG28XX
- Anbernic RG34XX
- Anbernic RG34XX SP
- Anbernic RG35XX Plus and RG35XX 2024
- Anbernic RG35XX H
- Anbernic RG35XX Pro
- Anbernic RG35XX SP
- Anbernic RG40XX H
- Anbernic RG40XX V
- Anbernic RG CubeXX
- Anbernic RG SP

## How it works

BaseOS keeps Anbernic's Linux kernel and hardware drivers for H700 handhelds,
paired with a minimal BusyBox-based system in place of the stock Ubuntu
userland. For fast startup, release images ship a native boot loader (built from
mainline U-Boot and a small custom loader that unpacks an LZ4 kernel) right
beside Anbernic's stock bootloader, which stays on the card as an automatic
fallback if anything fails. The Linux kernel itself is unchanged.

Build instructions and technical documentation are in
[CONTRIBUTING.md](CONTRIBUTING.md).
