# FlareVK

FlareVK is a fork of [JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk)
for Arm Mali GPUs on Android. The current focus is performance and driver
correctness, starting with the Mali-G57 JM path. Performance changes are
evaluated with repeatable comparisons, and fixes are checked against
reproductions on the target device.

See [validation on the Galaxy A07](docs/g57-validation.md) for the changes,
test environment, and benchmark comparison. The Termux:X11 build and the
Android emulator package have separate presentation paths.

A port of Mesa's PanVK Vulkan driver to Arm Mali GPUs on stock Android, based on Mesa
27.0.0-devel. It runs on the kernel driver the phone already has (Arm's kbase, `/dev/mali0`), so it
needs no root and no custom kernel.

## Supported GPUs

| Architecture | GPUs | Vulkan | Status |
|---|---|---|---|
| Bifrost (job manager) | Mali-G31, G51, G52, G71, G72, G76 | 1.4 (1.3 on GPUs with fewer than 8 colour attachments, such as the G71) | tested on G76, G72, G52 |
| Valhall, first generation (job manager) | Mali-G57, G68, G77, G78 | 1.4 | tested on G57, G68, G77, G78 |
| Valhall and 5th generation with the command stream frontend | Mali-G610, G710, G615, G715, G720, Immortalis-G925, Mali-G1-Ultra | 1.4 | tested on G720, G925 and G1-Ultra, and on a G615 by a tester; G610, G710 and G715 untested |

Devices it was tested on: Galaxy S10e (G76, Exynos 9820), Galaxy Tab S6 Lite (G72, Exynos 9611),
Galaxy A31 (G52, MediaTek Helio P65), Galaxy A15 and Tab A11 (G57, MediaTek Helio G99), Galaxy A35,
Tab S9 FE and Tab S9 FE+ (G68, Exynos 1380), Galaxy S20 and S20 Ultra (G77, Exynos 990), Galaxy
S21 (G78, Exynos 2100), Galaxy Tab S10+ and Tab S10 Ultra (Immortalis-G720, MediaTek Dimensity
9300+), Galaxy Tab S11 (Immortalis-G925, MediaTek Dimensity 9400+), Galaxy Tab S12+ (Mali-G1-Ultra,
MediaTek), and a tester's G615 phone.

## What works

- Vulkan 1.4 through the kbase job or command stream interface (1.3 on the smallest Bifrost GPUs).
- Geometry shaders, tessellation and transform feedback, which these GPUs do not have in hardware,
  emulated with compute jobs. Indirect, indexed, instanced and multi-draw calls work with them,
  and so do transform feedback queries.
- `VK_EXT_robustness2` with null descriptors (which DXVK and zink require) and geometry shader
  vertex streams: Direct3D 9, 10 and 11 through DXVK, and OpenGL through zink.
- Direct3D 12: on Valhall, everything vkd3d-proton requires, plus `VK_EXT_descriptor_heap`; on
  Bifrost, Wine's own d3d12 (upstream vkd3d) at feature level 11_0.
- BCn textures: emulated where the GPU does not decode them (BC4-BC7 on the G52, which decodes
  BC1-BC3; all of them on the G76, which decodes none), native where it does. Emulated BC7 is
  decoded to RGBA8, exact but four times the memory of the BC7 data.
- Memory exported as a dma-buf (`VK_KHR_external_memory_fd`, `VK_EXT_external_memory_dma_buf`) and
  `VK_EXT_map_memory_placed`, on buffers from the system dma-buf heap or ION.
- Timestamp queries on every GPU, and pipeline statistics queries (counted on the CPU, for direct
  draws and dispatches).
- 16-bit arithmetic for `mediump` / `RelaxedPrecision` shader code.
- A disk shader cache, kept next to the driver (or in `$TMPDIR`), so pipelines are compiled once.
- Presentation through Android's gralloc and hardware buffers shared with other apps, including
  MediaTek's AFBC-compressed ones (see [Gralloc](#gralloc)).

Not done yet: sparse resources (kbase cannot remap GPU pages, so Direct3D 12 stops at feature level
11_1), and mesh shaders (no Bifrost or Valhall GPU has them in hardware).

On phones with 4 GB of RAM or less, give Minecraft about 600 MB of Java heap: GPU memory comes out
of the same RAM, and with a 1 GB heap the system kills the game while it loads a world.

## Gralloc

To present, and to import buffers from other apps, the driver has to know how each buffer is laid
out. It asks the device's gralloc HAL through libui's `GraphicBufferMapper` (any mapper from
IMapper 2.0 to IMapper 5), and otherwise reads Arm's and MediaTek's buffer handles directly.

The gralloc code is Mesa's, but it calls Android platform libraries the NDK does not include. The
build therefore needs their headers and something to link against:

- The headers are in `android/gralloc/include`: the 66 AOSP headers the build reads, under the
  Apache License 2.0 (one of them cut down; `android/gralloc/NOTICE.md` lists where each comes
  from).
- Nothing from a device is needed. `build.sh` generates empty stand-in libraries with the same
  names and symbols (`android/gralloc/stubs.txt`, `mkstubs.py`), and the driver links against
  those. On the phone, Android loads its own libraries.

The driver links against `liblog.so`, `libnativewindow.so` and the platform `libc++.so`, which
every Android 12+ phone has. `libui.so` is not linked: the driver opens it at run time, so it
still loads in launchers that keep it in the vendor driver's linker namespace (AdrenoTools,
Bannerlator, Winlator), where libui is not visible. There it uses the handle readers.
`GRALLOC=0 ./build.sh` builds without the gralloc backend at all.

## Requirements

Tools:

| Tool | Version | Notes |
|---|---|---|
| Linux or WSL | | the host tools need LLVM |
| Android NDK | r29 or newer (r28 fails in the gralloc code: its libc++ reads the `__config_site` macros differently) | the API 31 aarch64 compiler and `llvm-strip` |
| Meson | 1.4.0 or newer | |
| Ninja | any recent | |
| Python | 3.10 or newer | with `mako`, `packaging` and `pyyaml` |
| glslangValidator | 12.2 or newer | from the Vulkan SDK or your distribution |
| LLVM, clang, libclc, SPIR-V LLVM translator | one major version, 21 tested | for the host tools |

On Ubuntu:

```sh
sudo apt install meson ninja-build glslang-tools pkg-config python3-mako python3-packaging \
    python3-yaml llvm-21-dev libclang-21-dev clang-21 libclc-21-dev libllvmspirvlib-21-dev
```

Dependencies are fetched by Meson on the first configure, so that step needs network access:

| Library | Version | Use |
|---|---|---|
| libdrm | 2.4.133 | linked statically |
| zlib | 1.3.1 | linked statically |
| Expat | 2.5.0 | required by the configure step, not linked into the driver |

## Building

```sh
./build.sh /path/to/android-ndk
```

The NDK path can also come from `ANDROID_NDK_HOME` or `ANDROID_NDK_ROOT`. The script first builds
three host tools into `build-host/` (`mesa_clc`, `vtn_bindgen2`, `panfrost_compile`: the driver's
OpenCL helper kernels are compiled with them, so they come from this tree). It then generates the
gralloc link stubs, builds the driver into `build-android/` (set `BUILD_DIR` to change it), strips
it, and writes a package to `dist/`: a zip with `meta.json`, `libvulkan_panfrost.so` and
`NOTICE.txt`, for emulators and launchers that load custom Vulkan drivers from a zip.

### Bannerlator (Wayland)

```sh
./build-wayland.sh /path/to/android-ndk
```

Builds the same driver with the Wayland window-system integration as well, for Bannerlator's
Wayland mode, and writes `dist/mali-panvk-wayland-<version>-<commit>.zip`. Import that zip in
Bannerlator both as a GPU driver and as the Wayland game driver: it is one file for both. It
contains the driver as `libvulkan_freedreno_radv.so` (the only file name Bannerlator's Wayland
importer accepts) and `libwayland-client.so`, `libffi.so` and `libandroid-support.so` from the
Termux repository, which the script downloads.

This build needs a Linux x86-64 machine (WSL works) with `patchelf`, `curl`, `ar` and `tar` on top
of the tools above. The build goes to `build-android-wayland/` (`BUILD_DIR` changes it). It was
built and loaded on a phone; it has not been run in Bannerlator's Wayland mode by us.

### Linux (glibc): Termux PRoot distributions and DroidDeck

```sh
./build-glibc.sh                        # inside the distribution on the phone
./build-glibc.sh aarch64-linux-gnu.ini  # cross build from an x86-64 Linux machine
```

Builds the driver as a regular glibc Linux driver with X11 and Wayland presentation, for Debian,
Ubuntu and other distributions under Termux and proot-distro, and for DroidDeck. It still talks
to the phone's kbase driver (`/dev/mali0`). It writes
`dist/mali-panvk-glibc-<version>-<commit>.zip` with the driver, its Vulkan ICD file, `install.sh`,
`meta.json` (DroidDeck imports the zip as a Linux Vulkan driver), a short README and the notices.
The build goes to `build-glibc/` (`BUILD_DIR` changes it; `MESON_ARGS` adds configure options).

On top of the tools above (the host tools are built first here too, so LLVM is needed), the
build needs the X11 and Wayland development packages of the distribution:

```sh
apt install libx11-xcb-dev libxcb1-dev libxcb-dri3-dev libxcb-present-dev libxcb-randr0-dev \
   libxcb-shm0-dev libxcb-sync-dev libxcb-xfixes0-dev libxrandr-dev libxshmfence-dev \
   libwayland-dev libwayland-bin
```

It also downloads wayland-protocols 1.41 at the first configure.

To cross build, use an arm64 Debian or Ubuntu root filesystem that has those packages and a
Meson cross file:

```ini
[binaries]
c = ['clang', '--target=aarch64-linux-gnu', '--sysroot=/path/to/arm64-root']
cpp = ['clang++', '--target=aarch64-linux-gnu', '--sysroot=/path/to/arm64-root']
c_ld = 'lld'
cpp_ld = 'lld'
ar = 'llvm-ar'
strip = 'llvm-strip'
pkg-config = 'pkg-config'

[properties]
sys_root = '/path/to/arm64-root'
pkg_config_libdir = ['/path/to/arm64-root/usr/lib/aarch64-linux-gnu/pkgconfig',
                     '/path/to/arm64-root/usr/share/pkgconfig']

[host_machine]
system = 'linux'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
```

The `wayland-scanner` that generates the protocol code has to be the version of the root
filesystem's libwayland: code from a newer scanner calls functions an older libwayland does not
have, and the driver then fails to load. If the build machine's own scanner is a different version,
build that version of `wayland-scanner` and name it:

```sh
WAYLAND_SCANNER=/path/to/wayland-scanner ./build-glibc.sh aarch64-linux-gnu.ini
```

The driver needs the glibc and the libwayland-client of the root filesystem it was built against,
or newer: build against Debian 11 (glibc 2.31, libwayland 1.18) to run on Debian 11, Ubuntu 20.04
and everything newer. The packaged `README.txt` covers installing and running it. The glibc
driver was run on a phone without a window (memory export, placed maps, texture decoding);
presentation on a screen has not been tested by us yet.

## Runtime switches

| Environment | Effect |
|---|---|
| `PANVK_DEBUG=startup` | logs why the device could not be created |
| `PANVK_FORCE_IDVS=1` | turns index-driven vertex shading back on (off by default on Bifrost) |
| `PANVK_NO_MEDIUMP=1` | compiles `mediump` shader code at 32 bits |
| `PANVK_BC7_COMPACT=1` | keeps emulated BC7 textures in a block format (ASTC 4x4, or BC3 where the GPU decodes it): a quarter of the memory, visibly lossy |
| `MESA_SHADER_CACHE_DISABLE=true` | turns the disk shader cache off |
| `MESA_LOG=file` | writes the driver's log, including the details of a GPU fault, to a file |

## Disclaimer

This project was developed with heavy use of AI tools. Every change is built and tested on the
devices above before it is published.

## License

The changes are MIT licensed (`LICENSE`). Files from Mesa keep the license in their headers,
mostly MIT; `THIRD_PARTY_NOTICES.md` lists the files under other licenses and `LICENSES/` has the
full texts. `android/gralloc/include` is Apache-2.0 (The Android Open Source Project). The notices
for everything compiled into the driver ship in the package as `NOTICE.txt`.

This project is not affiliated with or endorsed by Arm, Samsung, MediaTek, Google or the Mesa
project. Arm, Mali and Immortalis are trademarks of Arm Limited. Samsung, Galaxy and Exynos are
trademarks of Samsung Electronics. MediaTek, Helio and Dimensity are trademarks of MediaTek Inc.
Android is a trademark of Google LLC.
