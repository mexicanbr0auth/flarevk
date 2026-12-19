#!/bin/sh
# Build the driver for glibc Linux on arm64 (Termux PRoot distributions, DroidDeck) and package it
# into dist/.
#
# usage: ./build-glibc.sh                  native build, inside the distribution on the phone
#        ./build-glibc.sh <cross-file>     cross build from another Linux machine (see README.md)
#   BUILD_DIR overrides the build directory (default: build-glibc); MESON_ARGS adds meson setup
#   options. WAYLAND_SCANNER names the wayland-scanner to generate code with: it has to be the
#   version of the libwayland the driver links (README.md, "Building for glibc").
# Requires what build.sh requires except the NDK (the host tools need LLVM), plus a C/C++ compiler
# for arm64 glibc and the X11/xcb and Wayland development packages (README.md).
set -eu

cd "$(dirname "$0")"

CROSS="${1:-}"
if [ -n "$CROSS" ] && [ ! -f "$CROSS" ]; then
   echo "error: cross file $CROSS not found" >&2
   exit 1
fi
if [ -z "$CROSS" ] && [ "$(uname -m)" != "aarch64" ]; then
   echo "error: this is not an arm64 machine; pass a cross file (see README.md)" >&2
   exit 1
fi

for tool in meson ninja python3 glslangValidator pkg-config; do
   if ! command -v "$tool" >/dev/null 2>&1; then
      echo "error: $tool not found in PATH" >&2
      exit 1
   fi
done

# --- stage 1: host tools, as in build.sh ----------------------------------------------------------
HOSTB=build-host
if [ ! -f "$HOSTB/build.ninja" ]; then
   meson setup "$HOSTB" \
      -Dbuildtype=debugoptimized \
      -Dmesa-clc=enabled -Dprecomp-compiler=enabled \
      -Dvulkan-drivers=panfrost -Dgallium-drivers= -Dplatforms= -Dllvm=enabled \
      -Dgles1=disabled -Dgles2=disabled -Degl=disabled -Dglx=disabled -Dgbm=disabled \
      -Dtools= -Dvideo-codecs= \
      -Dallow-fallback-for=libdrm --force-fallback-for=libdrm,expat,zlib \
      -Dlibdrm:default_library=static
fi
ninja -C "$HOSTB" src/compiler/clc/mesa_clc src/compiler/spirv/vtn_bindgen2 \
   src/panfrost/clc/panfrost_compile
mkdir -p "$HOSTB/bin"
cp "$HOSTB/src/compiler/clc/mesa_clc" "$HOSTB/src/compiler/spirv/vtn_bindgen2" \
   "$HOSTB/src/panfrost/clc/panfrost_compile" "$HOSTB/bin/"
PATH="$PWD/$HOSTB/bin:$PATH"
export PATH

# --- stage 2: the driver --------------------------------------------------------------------------
BUILD="${BUILD_DIR:-build-glibc}"

if [ ! -f "$BUILD/build.ninja" ]; then
   set -- -Dbuildtype=release -Db_ndebug=true -Dprefix=/usr \
      -Dplatforms=x11,wayland -Dvulkan-drivers=panfrost -Dgallium-drivers= -Dvulkan-layers= \
      -Dtools= -Dvideo-codecs= -Dmesa-clc=system -Dprecomp-compiler=system \
      -Dllvm=disabled -Dzstd=disabled -Dlmsensors=disabled -Dperfetto=false -Dvalgrind=disabled \
      -Dlibunwind=disabled -Dxmlconfig=enabled \
      -Dglx=disabled -Dgbm=disabled -Degl=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled \
      -Dallow-fallback-for=libdrm --force-fallback-for=expat,libdrm,zlib,wayland-protocols \
      -Dlibdrm:default_library=static -Dexpat:default_library=static -Dzlib:default_library=static \
      -Dwayland-protocols:tests=false
   if [ -n "${WAYLAND_SCANNER:-}" ]; then
      if [ ! -x "$WAYLAND_SCANNER" ]; then
         echo "error: WAYLAND_SCANNER=$WAYLAND_SCANNER is not an executable" >&2
         exit 1
      fi
      # Meson's wayland module takes the scanner from PATH when pkg-config's is another version.
      PATH="$(cd "$(dirname "$WAYLAND_SCANNER")" && pwd):$PATH"
      export PATH
      # A pkg-config file for that scanner. wayland-protocols refuses to configure with a scanner
      # older than 1.20, though the driver only takes its XML files, so an older one is reported
      # as 1.20.0.
      SCANNER_VERSION=$("$WAYLAND_SCANNER" --version 2>&1 | sed -n 's/.* \([0-9][0-9.]*\)$/\1/p')
      case "$SCANNER_VERSION" in
         1.[0-9].*|1.1[0-9].*) SCANNER_VERSION=1.20.0 ;;
      esac
      mkdir -p "$BUILD/scanner-pc"
      cat > "$BUILD/scanner-pc/wayland-scanner.pc" <<EOF
wayland_scanner=$WAYLAND_SCANNER

Name: Wayland Scanner
Description: Wayland scanner
Version: $SCANNER_VERSION
EOF
      if [ -n "$CROSS" ]; then
         set -- "-Dbuild.pkg_config_path=$(cd "$BUILD/scanner-pc" && pwd)" "$@"
      else
         set -- "-Dpkg_config_path=$(cd "$BUILD/scanner-pc" && pwd)" "$@"
      fi
   fi
   if [ -n "$CROSS" ]; then
      set -- --cross-file "$CROSS" "$@"
   fi
   # shellcheck disable=SC2086
   meson setup "$BUILD" "$@" ${MESON_ARGS:-}
fi

ninja -C "$BUILD" src/panfrost/vulkan/libvulkan_panfrost.so

STRIP=strip
if [ -n "$CROSS" ]; then
   STRIP=$(sed -n "s/^strip *= *'\(.*\)'.*/\1/p" "$CROSS" | head -n 1)
   [ -n "$STRIP" ] || STRIP=llvm-strip
fi
"$STRIP" -o "$BUILD/libvulkan_panfrost.so" "$BUILD/src/panfrost/vulkan/libvulkan_panfrost.so"
sh linux/package.sh "$BUILD/libvulkan_panfrost.so" dist
