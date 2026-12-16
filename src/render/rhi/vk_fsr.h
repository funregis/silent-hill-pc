// SPDX-License-Identifier: GPL-3.0-or-later
//
// AMD FSR Upscaling for the native Vulkan backend (RENDER.md section 7.13), through the FSR SDK's libraries. Which FSR
// runs is AMD's choice for the GPU and driver: FSR 4 on a Radeon that has it, else FSR 3.1. Windows only, and opened at
// run time like DLSS (vk_dlss.h): unavailable() says why there is none.
#pragma once

#include "render/rhi/vk_upscale.h"

#include <memory>
#include <string>
#include <vector>

namespace sh::rhi {

class Fsr {
public:
    Fsr();
    ~Fsr();
    Fsr(const Fsr&) = delete;
    Fsr& operator=(const Fsr&) = delete;

    void load();
    // Before vkCreateDevice: turns on what FSR's shaders use wherever the device has it, and links structures of its
    // own in front of `*chain` (they live as long as this object). `f13` may be null (Vulkan 1.2).
    bool deviceFeatures(VkPhysicalDevice physical, std::uint32_t apiVersion,
                        const std::vector<VkExtensionProperties>& available, std::vector<const char*>* names,
                        VkPhysicalDeviceFeatures* features, VkPhysicalDeviceVulkan12Features* f12,
                        VkPhysicalDeviceVulkan13Features* f13, void** chain);
    void attach(VkPhysicalDevice physical, VkDevice device);
    // On an idle device, before it is destroyed.
    void detach();

    bool ready() const;
    const std::string& unavailable() const;
    // "4.1.2": the newest FSR the device is offered, then the one that runs. Empty while not ready.
    const std::string& version() const;

    // As Dlss::evaluate. `color` must start at its image's first pixel.
    bool evaluate(VkCommandBuffer cmd, const UpscaleFrame& frame);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::string reason_;
    std::string version_;
};

}  // namespace sh::rhi
