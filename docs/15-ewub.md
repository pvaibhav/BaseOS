# 15. ewub: several frontends on one TF2 card

ewub (E-Waste Unified Bootloader) lets one TF2 card hold up to seven frontends
and offers a grub2 like interface to select which one to boot. Each frontend has
its own partition and sees it as the whole card, so games, saves and settings
are not shared between them. TF1, the first card slot, keeps BaseOS itself and
does not change.

Despite the name, ewub is not a bootloader. It runs after Linux has started.

## 1. Set up a card

**Setup erases the whole TF2 card.** Copy anything you want to keep to a
computer first.

**ewub will not resize partitions.** Choose the sizes, and every frontend you
want, before you copy anything to the card. See
[Change the layout later](#change-the-layout-later).

1. Add a `tf2_frontends` line to `baseos.conf` at the root of TF1's `BASEOS`
   partition:

   ```ini
   tf2_frontends=NextUI:32G, Slot:16G, spruceOS:rest
   ```

2. Put the card in TF2 and start the handheld. The `Partition TF2 for
   Frontends` screen lists each name and size, with `Partitioning will erase
   everything on this card` below.
3. Hold A for 3 seconds, until the `Hold A to Erase` button is full. Letting go
   early cancels the hold. If A was already down when the screen appeared,
   release it and press it again.
4. Wait while BaseOS formats each partition. The picker then opens. With only
   one entry there is nothing to pick, so that partition starts.
5. The partitions are still empty, so starting one shows
   `ADD FRONTEND TO SD CARD`. Turn the handheld off and copy your frontends as
   described below.

### The `tf2_frontends` line

- List 1 to 7 entries as `name:size`, separated by commas. Spaces around an
  entry are fine, but not inside one.
- A name has 1 to 11 characters: letters `A` to `Z` in either case, digits,
  hyphens and underscores. Two names cannot differ only in case.
- The name is a label for the picker and the drive. It does not tell BaseOS
  which frontend is on the partition.
- A size is a whole number of GiB followed by `G`, at least `1G`. The last entry
  can use `rest` to take the remaining space, which must be at least 1 GiB.
  Without `rest`, leftover space stays unused.
- Card makers count in smaller units. A card sold as 64 GB holds about 59 GiB,
  so `64G` does not fit on it.

If the line has a mistake, BaseOS shows `TF2_FRONTENDS IN BASEOS.CONF IS
MALFORMED` for 3 seconds. If the sizes are too big for the card, it shows
`FRONTENDS DO NOT FIT ON TF2`. It then writes the reason to `baseos-boot.log`
and starts as if the line were not there. It erases nothing.

### Change the layout later

ewub cannot resize, add, remove, rename or reorder partitions and keep their
files. Any such change to the `tf2_frontends` line means setting up the card
again, which erases all of it. For example, to go from two frontends to three:

1. Copy everything from both partitions to a computer.
2. Add the third entry to the `tf2_frontends` line.
3. Start the handheld and hold A to erase the card.
4. Copy the files back, then copy the new frontend to its partition.

BaseOS never erases without the 3 second hold.

### Cancelling setup

The setup screen waits until you answer. Press B to keep the card as it is.
BaseOS asks again at every start until the card matches the line, so to stop it,
change the line to match the card or remove it.

After you cancel, the card starts as it would without a `tf2_frontends` line.

If the A and B buttons do not work, take out TF2 or remove the `tf2_frontends`
line.

### Copy your frontends

Connect the handheld to a computer in
[USB storage mode](../README.md#usb-access) by holding MENU at power-on, or use a
card reader. Each partition is a separate drive with the name you gave it. Copy
each frontend to the root of its drive, as you would for a card of its own. Eject
every drive before restarting.

USB storage mode skips ewub. If you hold both MENU and SELECT, MENU wins.

## 2. Choose a frontend

BaseOS starts the frontend you launched last, without showing a screen.

To choose another one, restart and hold SELECT until the `EWUB` picker appears.
Use up and down to move, then A or START to start the highlighted entry. After
2 minutes without a button press, the highlighted entry starts by itself.

The picker also opens when there is no last launched frontend, or when its name
is not on the card. A card with one partition never shows the picker.

If a frontend exits or crashes, BaseOS starts it again from the same partition.
Switching always needs a restart.

## 3. What to expect

**No `tf2_frontends` line.** BaseOS works as usual and never offers setup. A
card that ewub has already set up still works: the last launched frontend
starts, and SELECT still opens the picker. The card also works in another
handheld whose BaseOS has ewub. If that handheld has a different `tf2_frontends`
line, it offers to set the card up again; press B to keep the card.

**No TF2 card.** BaseOS starts from TF1, even with a `tf2_frontends` line. ewub
does not set up partitions on TF1.

**A card inserted late or swapped.** If no frontend is running and you insert
an ewub card, BaseOS starts its last launched frontend without a restart. It
opens the picker if there is none, or if you hold SELECT. It does not offer setup
until the next start. An ordinary card is also used without a restart, as before.
If BaseOS ignored TF2 at startup because of an error, it keeps ignoring that slot
until a restart.

**Setup fails.** BaseOS shows `TF2 SETUP FAILED: SEE BASEOS-BOOT.LOG` for 3
seconds, ignores TF2 and starts from TF1, where the log has the reason. The old
contents of TF2 may already be gone. BaseOS offers setup again at the next
start. The same happens if power is lost during setup: an unfinished card is
never treated as an ewub card. If you cancel setup, BaseOS tries its first
partition like an ordinary card.

**A partition cannot be read.** BaseOS shows the usual card message. It does not
start a different frontend instead.

**Going back to an ordinary card.** Remove the `tf2_frontends` line, then erase
the whole card on a computer so that it gets a new partition table. BaseOS then
treats it like any other card. Formatting one partition is not enough. If you
leave the line in place, BaseOS offers setup for the erased card.

**System updates.** Put the `.bosupd` file on TF1's `BASEOS` partition or on the
partition that will start. BaseOS does not look on the others. If `baseos.conf`
has a `tf2_frontends` line, an update on TF1 installs before any ewub screen.
On the first start after an update, BaseOS ignores SELECT, does not offer setup
and starts the last launched frontend, or the first one if there is none.

**Older BaseOS versions.** A version without ewub always starts TF2's first
partition and ignores the `tf2_frontends` line. The other partitions and their
files stay on the card.

**Tested hardware.** On an RG35XX SP, ewub set up a card with two partitions,
NextUI and Slot, and ran both. Letting go of A early erased nothing. No other
model has been tested.

## 4. Developer reference

### Boot order

`baseos-init sysinit` handles ewub after storage expansion, the update trial
check, the TF2 wait and the MENU check, and before it mounts anything from TF2.
It runs `/usr/sbin/ewub` only when TF2 has the marker, TF2 cannot be read, or
`baseos.conf` has a `tf2_frontends` key. Other boots with a TF2 card only add
a small read of each card and mount TF1's p7 read-only earlier than before.

If `baseos.conf` has a `tf2_frontends` key and TF1 has a `.bosupd` file,
`baseos-update apply` runs before ewub.

If the last `tf2_frontends` line in the file is valid and the card does not
match it, ewub offers setup. A match needs the marker and the same names, order
and partition extents. SELECT is read once from its physical GPIO level when
ewub starts.

If ewub cannot open or loses its input device, or cannot show the screen, it
skips setup for that boot and starts the highlighted entry instead of showing
the picker. If it finds no A and B buttons, it only skips setup.

If adb is enabled, `ewub` starts USB adb just before its first screen, so the
cable must be connected before power-on.

Time spent on ewub screens is part of `/run/boot-frontend-exec`. The `Startup:`
line in `baseos-boot.log` reports it separately, for example `4.21 s in ewub`.

### Card format and marker

The card has a protective MBR and a standard GPT with 128 entries. Partitions
are Microsoft Basic Data, aligned to 1 MiB, in config order and formatted as
FAT32. The configured name is both the GPT name and the volume label.

The marker is the ASCII text `EWUBv1` in the first 6 bytes of the GPT disk GUID,
at byte 568 of the card. Tools print such a GUID as `42555745-3176-...`. The
other 10 bytes are random. Setup first writes the table without the marker,
formats every partition, then writes the table again with it.

A card counts as an ewub card only if it has the marker and all of these hold:

- sector 0 has a protective MBR entry;
- the primary GPT header and entries have valid checksums;
- it has 1 to 7 partitions, in the first entries, that fit on the card and do
  not overlap;
- their names follow the rules above and are unique.

Anything else is an ordinary card, including a marked card with a damaged table.

Setup writes only to `/dev/mmcblk1`. It refuses if any part of that disk is
mounted or holds the running system, and checks the card's CID and size again
before writing.

### Commands

`ewub boot <conf-path>` makes the choice and may show a screen:

| Exit code | Meaning |
| --- | --- |
| 0 | Continue. If `/run/ewub/partition` exists, use that partition; otherwise TF2 is an ordinary card |
| 1 | Do not use TF2: it could not be read, setup failed, the card changed, or the choice could not be recorded |
| 2 | Wrong arguments |

`baseos-init` compares the card's CID before and after this command. If it
changed, `baseos-init` mounts no card and leaves the decision to
`frontend-session`. Otherwise any nonzero exit code blocks TF2 for this boot.

`ewub marked` checks TF2 without changing it or drawing anything:

| Exit code | Meaning |
| --- | --- |
| 0 | TF2 is an ewub card |
| 1 | TF2 is not an ewub card |
| 2 | TF2 could not be read, or wrong arguments |

### What frontends see

Frontends need no changes. The chosen partition is mounted at `/mnt/sdcard`, and
`/mnt/SDCARD` points to it. The [entry points](01-rootfs-and-init.md#4-frontend-session)
are the same as on an ordinary card. A script that needs the device node should
look up what is mounted at `/mnt/sdcard` and not assume `/dev/mmcblk1p1`.
