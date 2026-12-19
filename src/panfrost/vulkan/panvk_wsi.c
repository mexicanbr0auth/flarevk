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
