# Runtime Panel Refresh Rate (Experimental)

BaseOS exposes live LCD panel refresh-rate control through the
`h700_panel_refresh.ko` kernel module under `/sys/kernel/baseos_panel/`.
Frontends and emulators (NextUI, Slot, spruceOS, minarch, RetroArch) can read
and update the active refresh rate directly via sysfs with zero fork/exec
overhead.

## Hardware mechanism

All 11 supported Anbernic H700 models drive their internal RGB LCD from
`TCON_LCD0` (`0x06511000`) clocked by `pll_video0x4` (`288 MHz`, `N=24`,
`M0=2`, `M1=2`), with `tcon_lcd` as its sole consumer. HDMI runs on
`pll_video2` (`297 MHz`) and is unaffected.

- Every register update is serialized by a kernel mutex and synchronized to
  the `TCON0_DEBUG` scanline-1 wrap so changes latch cleanly in vertical
  blanking with zero display errors (`err=0`, `skip=0`).
- Rates at or below the panel's no-relock ceiling keep `N=24` and stock
  `DCLK_DIV` (zero PLL relock): rates below stock extend `VT` and fine-tune
  with fractional `PLL_VIDEO0` SDM (`SPR_FREQ_MODE=3`, `WAVE_BOT` 0..131071);
  rates slightly above stock use fractional SDM alone.
- Rates above the no-relock ceiling (when unlocked) solve `(DCLK_DIV, N,
  WAVE_BOT)` while keeping `VT` at stock and `PLL_N` within `18..36`,
  preferring `N` closest to `24` and polling `PLL_LOCK` whenever `N` changes.
- Writes are refused with `-EBUSY` when `TCON0` is inactive (HDMI output or
  blanked display).
- Stock registers are captured on first active LCD read and automatically
  restored on `PM_SUSPEND_PREPARE` (preserving `PLL_EN` when the display is
  already blanked), module unload, and frontend exit/respawn
  (`frontend-session`).

## Standardized sysfs ABI (`/sys/kernel/baseos_panel/`)

All rates are integer **millihertz (`mHz`)** (for example `60000` = `60.000 Hz`,
`59727` = `59.727 Hz`, `50000` = `50.000 Hz`).

| Node | Mode | Description |
| --- | --- | --- |
| `refresh_mhz` | `0644` | Read: current live rate computed directly from CCU/TCON0 registers (always accurate after suspend/wake). Write: target mHz, or `0` / `stock` / `reset` to restore stock timing. |
| `stock_mhz` | `0444` | Panel's factory stock refresh rate in mHz. |
| `safe_min_mhz` | `0444` | Conservative universal safe floor (`48000` mHz). |
| `safe_max_mhz` | `0444` | Conservative no-relock safe ceiling (`min(60500, norelock_max)` mHz — `60137` on RG28XX, `60500` on all other 10 models). |
| `min_mhz` | `0444` | Currently permitted minimum (`safe_min_mhz` when locked, `10000` when `allow_unsafe=1`). |
| `max_mhz` | `0444` | Currently permitted maximum (`safe_max_mhz` when locked, `150000` when `allow_unsafe=1`). |
| `allow_unsafe` | `0644` | `0` (default): enforce `[safe_min_mhz, safe_max_mhz]`. `1`: unlock `10000..150000` mHz for panel limit discovery, 24 Hz cinema, high-Hz BFI, or fast-forward testing. |
| `revert_ms` | `0644` | Kernel dead-man auto-revert timer in milliseconds (`0`..`60000`). When non-zero, the kernel automatically restores stock timing after `revert_ms` unless cancelled by writing `0`. |
| `reset` | `0200` | Write `1` to immediately restore exact stock registers and cancel any pending revert timer. |
| `info` | `0444` | Single-read `KEY=VALUE` snapshot of active state, limits, panel geometry (`WIDTH`, `HEIGHT`, `HT`, `HBP`, `VT`, `VBP`, `VFP`), clocks (`DCLK_DIV`, `PCLK_KHZ`, `PLL_N`, `PLL_SDM_EN`, `PLL_WAVE_BOT`), and raw registers. |

### Recommended frontend usage (C)

```c
// Query safe envelope once on startup:
//   /sys/kernel/baseos_panel/safe_min_mhz
//   /sys/kernel/baseos_panel/safe_max_mhz
//
// Switch to 59.727 Hz (GBA) or 50.000 Hz (PAL) with one write:
//   write("/sys/kernel/baseos_panel/refresh_mhz", "59727\n");
//
// Restore stock when returning to menu:
//   write("/sys/kernel/baseos_panel/reset", "1\n");
```

When experimenting above `safe_max_mhz` or below `safe_min_mhz`, arm
`revert_ms` (for example `5000`) before writing `refresh_mhz`, then write `0`
to `revert_ms` once the user confirms the display is clean.

## CLI helper (`baseos-refresh`)

`/usr/sbin/baseos-refresh` wraps `/sys/kernel/baseos_panel/` for shell callers
and SSH/ADB testing:

```sh
baseos-refresh get                      # e.g. 57.732
baseos-refresh get --mhz                # e.g. 57732
baseos-refresh limits
baseos-refresh status
baseos-refresh set 60                   # safe envelope
baseos-refresh set 50
baseos-refresh set 90 --unsafe --revert-ms 5000
baseos-refresh confirm                  # cancel dead-man timer
baseos-refresh reset                    # restore stock & relock allow_unsafe=0
```

## Interactive panel limit calibration (`baseos-refresh-calibrate`)

Because TCON error counters remain `0` even when panel glass loses sync, safe
upper/lower limits above/below the conservative default must be verified
visually on real hardware.

Run `baseos-refresh calibrate` (or `/usr/sbin/baseos-refresh-calibrate`) on the
device or over SSH/ADB:

- Takes an exclusive `EVIOCGRAB` on all `/dev/input/event*` devices, pauses
  any running frontend (`SIGSTOP`, automatically resumed with `SIGCONT` on exit),
  and snapshots/restores the entire `/dev/fb0` virtual framebuffer + `disp2`
  crop offset and pre-calibration refresh rate so nothing clashes or flickers
  during or after calibration.
- Renders a calm, double-buffered visual test with large (`scale >= 2`) text to
  `/dev/fb0` (orientation-aware via `BASEOS_PANEL_ROTATION_CCW`): a single
  smoothly gliding white bar on a dark track plus a solid 50% gray patch.
- Arms the kernel `revert_ms` dead-man timer (default `7 s`) before every step
  so a blank or garbled panel always snaps back to stock automatically.
- Binary-searches both upper (`stock..150 Hz`) and lower (`10 Hz..stock`)
  limits down to `0.01 Hz` precision (or until `[START]` finishes the phase /
  `[MENU]` aborts) using handheld buttons (`A`=clean, `B`=broken,
  `START`=done/save, `MENU`=abort) or terminal keys (`y`/`n`/`s`/`q`).
- Saves both a machine-readable JSON file and a human-readable text summary to
  `/mnt/sdcard/baseos-panel-limits-<target>-<timestamp>.{json,txt}` containing
  device/panel registers and every trial result so users can share their
  hardware's limits.
