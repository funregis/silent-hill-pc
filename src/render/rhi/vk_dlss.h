// SPDX-License-Identifier: GPL-3.0-or-later
//
// NVIDIA DLSS Super Resolution for the native Vulkan backend (RENDER.md section 7.13), through NVIDIA Streamline. The
// game neither links nor ships NVIDIA's libraries: the quick setup downloads them for the player, or the player puts
// them beside the executable (or in its dlss/ folder), and they are opened at run time. Without them, on another
// vendor's GPU and on every system but Windows, unavailable() says why and the caller keeps its own upscaler.
#pragma once

#include "render/rhi/vk_upscale.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sh::rhi {

class Dlss {
public:
    Dlss();
    ~Dlss();
    Dlss(const Dlss&) = delete;
    Dlss& operator=(const Dlss&) = delete;

    // In this order around the backend's own calls: load() and instanceExtensions() before vkCreateInstance,
    // deviceFeatures() before vkCreateDevice, attach() after it, detach() on an idle device before it is destroyed.
    void load();
    void instanceExtensions(const std::vector<VkExtensionProperties>& available, std::vector<const char*>* names);
    // Adds what DLSS needs to `names`, `features` and `f12`; false (and nothing added) when the device lacks some.
    bool deviceFeatures(VkPhysicalDevice physical, std::uint32_t apiVersion,
                        const std::vector<VkExtensionProperties>& available, std::vector<const char*>* names,
                        VkPhysicalDeviceFeatures* features, VkPhysicalDeviceVulkan12Features* f12);
    void attach(VkInstance instance, VkPhysicalDevice physical, VkDevice device, std::uint32_t queueFamily);
    void detach();

    bool ready() const;
    const std::string& unavailable() const;

    // vkQueuePresentKHR; Streamline counts frames and frees what it retired in its own version of the call.
    VkResult present(VkQueue queue, VkPresentInfoKHR* info);

    // Records the upscale. False when DLSS refused the frame: `output` is then undefined, and after a few such frames
    // ready() turns false. The command buffer's bound pipelines and descriptor sets are lost either way.
    bool evaluate(VkCommandBuffer cmd, const UpscaleFrame& frame);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::string reason_;
};

}  // namespace sh::rhi
