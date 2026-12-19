PanVK for Mali on kbase -- glibc Linux build (Termux PRoot)
===========================================================

The Vulkan driver for Arm Mali Bifrost and Valhall GPUs on the phone's own kernel driver (kbase,
/dev/mali0), built for glibc Linux distributions running on the phone: Debian, Ubuntu and others
under Termux + proot-distro. Same driver as the Android mali-panvk package.

Needs glibc 2.29 or newer (Debian 11+, Ubuntu 20.04+), the Vulkan loader (libvulkan1) and the
X11/xcb and Wayland client libraries, which any desktop install already has. The driver opens
/dev/mali0 directly; proot-distro binds /dev by default.

Install (inside the distribution, as root)
------------------------------------------
    unzip mali-panvk-glibc-*.zip
    sh mali-panvk-glibc-*/install.sh

This copies the driver to /usr/lib/mali-panvk/ and its ICD file to
/usr/share/vulkan/icd.d/panfrost_kbase_icd.aarch64.json.

Use
---
If the distribution's own Mesa Vulkan drivers are installed too, point the loader at this one:

    export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/panfrost_kbase_icd.aarch64.json
    vulkaninfo --summary        # PanVK-G76 MC12 or similar

X11, with Termux:X11 (in Termux: termux-x11 :0 &, then open the Termux:X11 app):

    proot-distro login debian --shared-tmp
    DISPLAY=:0 vkcube

Wayland: run any compositor inside the distribution (for example weston or labwc on the X
display), then start Vulkan apps with WAYLAND_DISPLAY set to its socket.

Presentation
------------
- X servers with DRI3 (Termux:X11): the GPU renders into a dma-buf the X server reads directly.
- X servers without DRI3 (VNC and similar) and Wayland compositors without linux-dmabuf (most
  compositors inside PRoot): the frame is copied by the CPU and sent with PutImage or wl_shm.
  Chosen automatically per window; MESA_VK_WSI_DEBUG=sw forces the CPU copy everywhere. Try it
  first if a window stays black.

The driver itself was run on a phone under a glibc loader without a window (dma-buf export,
placed memory maps, texture decoding). Presentation on a screen has not been tested by us yet.

Diagnostics
-----------
PANVK_DEBUG=startup prints why the device could not be created; MESA_LOG=file writes the driver's
log to a file.

DroidDeck
---------
Import this zip as it is: GPU drivers, Linux Vulkan driver, Import. DroidDeck takes
libvulkan_panfrost.so and meta.json from it and writes its own ICD file. Not tested by us.

Licenses: see NOTICE.txt. The driver is MIT licensed (Mesa).
