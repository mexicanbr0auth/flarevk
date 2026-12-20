/*
 * Copyright © 2021 Collabora Ltd.
 * Copyright © 2025 Arm Ltd.
 *
 * Derived from tu_wsi.c:
 * Copyright © 2016 Red Hat
 * Copyright © 2015 Intel Corporation
 *
 * SPDX-License-Identifier: MIT
 */

#include "panvk_wsi.h"

#include "panvk_entrypoints.h"

#include "kmod/kbase_kmod.h"
#include "panvk_instance.h"
#include "panvk_physical_device.h"

#include "kmod/kbase_kmod.h"
#include "util/detect_os.h"

#include "vk_util.h"
#include "wsi_common.h"

static VKAPI_PTR PFN_vkVoidFunction
panvk_wsi_proc_addr(VkPhysicalDevice physicalDevice, const char *pName)
{
   VK_FROM_HANDLE(panvk_physical_device, pdevice, physicalDevice);
   struct panvk_instance *instance = to_panvk_instance(pdevice->vk.instance);

   return vk_instance_get_proc_addr_unchecked(&instance->vk, pName);
}

static bool
panvk_can_present_on_device(VkPhysicalDevice pdevice, int fd)
{
   drmDevicePtr device;
   if (drmGetDevice2(fd, 0, &device) != 0)
      return false;
   /* Allow on-device presentation for all devices with bus type PLATFORM.
    * Other device types such as PCI or USB should use the PRIME blit path. */
   bool match = device->bustype == DRM_BUS_PLATFORM;

   drmFreeDevice(&device);

   return match;
}

VkResult
panvk_wsi_init(struct panvk_physical_device *physical_device)
{
   struct panvk_instance *instance =
      to_panvk_instance(physical_device->vk.instance);
   VkResult result;
   bool kbase_x11 = false;
#if defined(VK_USE_PLATFORM_XCB_KHR) || defined(VK_USE_PLATFORM_XLIB_KHR)
   /* kbase cannot export swapchain BOs as dma-bufs for DRI3. */
   kbase_x11 = pan_kmod_dev_is_kbase(physical_device->kmod.dev);
#endif

   result = wsi_device_init(&physical_device->wsi_device,
                            panvk_physical_device_to_handle(physical_device),
                            panvk_wsi_proc_addr, &instance->vk.alloc, -1,
                            &instance->drirc.options,
                            &(struct wsi_device_options){.sw_device = kbase_x11});
   if (result != VK_SUCCESS)
      return result;

   physical_device->wsi_device.supports_modifiers = !kbase_x11;
   if (kbase_x11)
      physical_device->wsi_device.disable_unordered_submits = true;
   physical_device->wsi_device.can_present_on_device =
      panvk_can_present_on_device;

   /* kbase outside Android's own window system is a glibc userspace on the phone (a PRoot) or a
    * Wayland compositor inside an Android app. An X server without DRI3 and a compositor without
    * dma-buf get CPU-image swapchains (PutImage, wl_shm) instead of no presentation at all;
    * MESA_VK_WSI_DEBUG=sw forces them everywhere. */
   if (pan_kmod_dev_is_kbase(physical_device->kmod.dev)) {
#if !DETECT_OS_ANDROID
      physical_device->wsi_device.x11_sw_fallback = true;
#endif
      physical_device->wsi_device.wl_sw_fallback = true;
   }

   physical_device->vk.wsi_device = &physical_device->wsi_device;

   return VK_SUCCESS;
}

void
panvk_wsi_finish(struct panvk_physical_device *physical_device)
{
   struct panvk_instance *instance =
      to_panvk_instance(physical_device->vk.instance);

   physical_device->vk.wsi_device = NULL;
   wsi_device_finish(&physical_device->wsi_device, &instance->vk.alloc);
}

#ifdef PANVK_ANDROID_WSI
/* Android surface queries.
 *
 * Android's Vulkan loader owns VkSurfaceKHR/VkSwapchainKHR and implements
 * presentation on top of ANDROID_native_buffer, but forwards the surface
 * queries below to the driver. wsi_common has no Android interface, so the
 * wsi_* entrypoints dereferenced a NULL interface (loader jump to null in
 * vkGetPhysicalDeviceSurfaceFormatsKHR). These panvk_* definitions win over
 * the weak wsi ones in the dispatch table. The surface handle belongs to
 * the loader and is never dereferenced here.
 */

static const VkSurfaceFormatKHR panvk_android_surface_formats[] = {
   { VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
   { VK_FORMAT_R8G8B8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
   { VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
   { VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
   { VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
   { VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT },
   { VK_FORMAT_R5G6B5_UNORM_PACK16, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
};

static const VkPresentModeKHR panvk_android_present_modes[] = {
   VK_PRESENT_MODE_FIFO_KHR,
   VK_PRESENT_MODE_MAILBOX_KHR,
   VK_PRESENT_MODE_FIFO_RELAXED_KHR,
   VK_PRESENT_MODE_IMMEDIATE_KHR,
};

static void
panvk_android_surface_capabilities(VkSurfaceCapabilitiesKHR *caps)
{
   *caps = (VkSurfaceCapabilitiesKHR){
      .minImageCount = 2,
      .maxImageCount = 0,
      /* The loader knows the ANativeWindow size; 0xFFFFFFFF is the
       * spec-defined "extent chosen by the swapchain" value. */
      .currentExtent = { 0xFFFFFFFF, 0xFFFFFFFF },
      .minImageExtent = { 1, 1 },
      .maxImageExtent = { 16384, 16384 },
      .maxImageArrayLayers = 1,
      .supportedTransforms =
         VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR |
         VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR |
         VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR |
         VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR,
      .currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
      .supportedCompositeAlpha =
         VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR |
         VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR |
         VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR |
         VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
      .supportedUsageFlags =
         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
         VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
         VK_IMAGE_USAGE_TRANSFER_DST_BIT |
         VK_IMAGE_USAGE_SAMPLED_BIT,
   };
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice physicalDevice,
                                         uint32_t queueFamilyIndex,
                                         VkSurfaceKHR surface,
                                         VkBool32 *pSupported)
{
   (void)physicalDevice;
   (void)surface;
   *pSupported = queueFamilyIndex == 0 ? VK_TRUE : VK_FALSE;
   return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetPhysicalDeviceSurfaceCapabilitiesKHR(
   VkPhysicalDevice physicalDevice, VkSurfaceKHR surface,
   VkSurfaceCapabilitiesKHR *pSurfaceCapabilities)
{
   (void)physicalDevice;
   (void)surface;
   panvk_android_surface_capabilities(pSurfaceCapabilities);
   return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetPhysicalDeviceSurfaceCapabilities2KHR(
   VkPhysicalDevice physicalDevice,
   const VkPhysicalDeviceSurfaceInfo2KHR *pSurfaceInfo,
   VkSurfaceCapabilities2KHR *pSurfaceCapabilities)
{
   (void)physicalDevice;
   (void)pSurfaceInfo;
   panvk_android_surface_capabilities(&pSurfaceCapabilities->surfaceCapabilities);
   return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetPhysicalDeviceSurfaceFormatsKHR(VkPhysicalDevice physicalDevice,
                                         VkSurfaceKHR surface,
                                         uint32_t *pSurfaceFormatCount,
                                         VkSurfaceFormatKHR *pSurfaceFormats)
{
   (void)physicalDevice;
   (void)surface;
   VK_OUTARRAY_MAKE_TYPED(VkSurfaceFormatKHR, out, pSurfaceFormats,
                          pSurfaceFormatCount);
   for (unsigned i = 0; i < ARRAY_SIZE(panvk_android_surface_formats); i++) {
      vk_outarray_append_typed(VkSurfaceFormatKHR, &out, f) {
         *f = panvk_android_surface_formats[i];
      }
   }
   return vk_outarray_status(&out);
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetPhysicalDeviceSurfaceFormats2KHR(
   VkPhysicalDevice physicalDevice,
   const VkPhysicalDeviceSurfaceInfo2KHR *pSurfaceInfo,
   uint32_t *pSurfaceFormatCount, VkSurfaceFormat2KHR *pSurfaceFormats)
{
   (void)physicalDevice;
   (void)pSurfaceInfo;
   VK_OUTARRAY_MAKE_TYPED(VkSurfaceFormat2KHR, out, pSurfaceFormats,
                          pSurfaceFormatCount);
   for (unsigned i = 0; i < ARRAY_SIZE(panvk_android_surface_formats); i++) {
      vk_outarray_append_typed(VkSurfaceFormat2KHR, &out, f) {
         f->sType = VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR;
         f->surfaceFormat = panvk_android_surface_formats[i];
      }
   }
   return vk_outarray_status(&out);
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetPhysicalDeviceSurfacePresentModesKHR(VkPhysicalDevice physicalDevice,
                                              VkSurfaceKHR surface,
                                              uint32_t *pPresentModeCount,
                                              VkPresentModeKHR *pPresentModes)
{
   (void)physicalDevice;
   (void)surface;
   VK_OUTARRAY_MAKE_TYPED(VkPresentModeKHR, out, pPresentModes,
                          pPresentModeCount);
   for (unsigned i = 0; i < ARRAY_SIZE(panvk_android_present_modes); i++) {
      vk_outarray_append_typed(VkPresentModeKHR, &out, m) {
         *m = panvk_android_present_modes[i];
      }
   }
   return vk_outarray_status(&out);
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetPhysicalDevicePresentRectanglesKHR(VkPhysicalDevice physicalDevice,
                                            VkSurfaceKHR surface,
                                            uint32_t *pRectCount,
                                            VkRect2D *pRects)
{
   (void)physicalDevice;
   (void)surface;
   (void)pRects;
   *pRectCount = 0;
   return VK_SUCCESS;
}
#endif /* PANVK_ANDROID_WSI */
