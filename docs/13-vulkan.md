# 13. Vulkan

The vendor Mali blob (Bifrost r20p0) has no Vulkan support. BaseOS ships Mesa's
PanVK built for the vendor GPU kernel driver instead. The stock 4.9.170 kernel
and `mali_kbase` r20p0 (UK 11.17) stay unchanged.

| File | Purpose |
| --- | --- |
| `/usr/lib/aarch64-linux-gnu/libvulkan.so.1` | Khronos Vulkan loader |
| `/usr/lib/aarch64-linux-gnu/libvulkan_panfrost.so` | PanVK driver (Vulkan 1.3, non-conformant) |
| `/usr/share/vulkan/icd.d/panfrost_icd.aarch64.json` | ICD manifest that points the loader at PanVK |
| `/usr/share/licenses/mesa-panvk`, `/usr/share/licenses/vulkan-loader` | Licenses |

GLES continues to come from the vendor Mali blob. Frontends that do not load
`libvulkan.so.1` never touch these files.

Because `/` is mounted read-only, `/root/.cache` links to `/data/cache` and
`frontend-session` and `/etc/profile` default `XDG_CACHE_HOME=/data/cache` and
`MESA_SHADER_CACHE_MAX_SIZE=32M` so PanVK's shader cache works out of the box
without filling the 128 MiB `/data` partition. At boot, `baseos-init` also prunes
`/data/cache/*` if `/data` has fewer than 24 MiB free so cache growth can never
starve update or Bluetooth/SSH state.

## Source

PanVK on kbase comes from
[OursCodeur/mali-panvk](https://github.com/OursCodeur/mali-panvk) (branch
`rg35xx-g31`, a fork of JimVulkan/mali-panvk), pinned by commit SHA in
`graphics/vulkan/SOURCES`. `graphics/vulkan/patches/0001-panvk-vk-khr-display-on-fbdev.patch`
adds the fbdev display backend:

- `VK_KHR_display` on `/dev/fb0` (`wsi_common_fbdev.c`, meson option
  `vulkan-wsi-fbdev`). Exposes one display, one plane, and one mode from the
  framebuffer timings. Frames copy into the hidden half of the double-height
  framebuffer, then pan via `FBIOPAN_DISPLAY` (with `FBIO_WAITFORVSYNC` on FIFO
  present modes). The original framebuffer contents and pan offset are restored
  when the swapchain is destroyed.
- Panel rotation via `BASEOS_PANEL_ROTATION_CCW` from `/etc/baseos-release`, or
  `MESA_VK_FBDEV_ROTATE`. Apps see the upright size (640x480 on the RG28XX) and
  the copy rotates each frame.
- Cached, non-coherent host memory for CPU-read swapchain images, with an
  invalidate before each copy. Uncached reads cost 33 ms per 720x720 frame.
- `noafbc` as the default `PANVK_DEBUG` value, because AFBC faults on this
  kbase path.
- DRM-only display extensions are not advertised.

## Build

`build/scripts/build-vulkan.sh` builds into `work/vulkan` once for every target and reuses
the output until `build/scripts/build-vulkan.sh` or a file under `graphics/vulkan/` changes. It runs
in a pinned `linux/arm64` container (`graphics/vulkan/Dockerfile`): Ubuntu 24.04 with
LLVM 18 for the host shader precompilers, paired with a Debian 11 arm64 sysroot
(glibc 2.31, older than the userland's 2.35). Static `libstdc++` from GCC 13
references two newer glibc symbols that `graphics/vulkan/compat.c` supplies with hidden
visibility inside the driver. `graphics/vulkan/build.sh` verifies that neither output
library requires anything newer than `GLIBC_2.31`.

## Measured on hardware

| Device / Test | Result |
| --- | --- |
| RG CubeXX: compute and draw checks from the PanVK branch | 0 errors |
| RG CubeXX: `VK_KHR_display` FIFO swapchain, 720x720 | 59.6 fps |
| RG CubeXX: same, rotated 90 or 270 | 30 fps (the rotated copy takes more than one frame) |
| RG CubeXX: hakuX (Xbox), Halo 2 | Renders; CPU-bound |
| RG SP (720x480): PanVK 1.3 compute shader + `VK_KHR_display` | PASS (`mesa_shader_cache` populated in `/data/cache`) |
| RG28XX (480x640 rotated 90° CCW): PanVK 1.3 compute shader + `VK_KHR_display` | PASS (upright `640x480` display mode, `mesa_shader_cache` populated in `/data/cache`) |
