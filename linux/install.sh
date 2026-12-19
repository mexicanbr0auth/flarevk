#!/bin/sh
# Inside the PRoot distribution, as root: installs PanVK for Mali (kbase) as a Vulkan driver.
set -e
dir="$(cd "$(dirname "$0")" && pwd)"
mkdir -p /usr/lib/mali-panvk /usr/share/vulkan/icd.d
cp "$dir/libvulkan_panfrost.so" /usr/lib/mali-panvk/
cp "$dir/panfrost_kbase_icd.aarch64.json" /usr/share/vulkan/icd.d/
echo "installed /usr/lib/mali-panvk/libvulkan_panfrost.so"
echo "and /usr/share/vulkan/icd.d/panfrost_kbase_icd.aarch64.json"
