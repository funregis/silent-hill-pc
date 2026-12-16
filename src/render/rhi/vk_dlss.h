// SPDX-License-Identifier: GPL-3.0-or-later
//
// NVIDIA DLSS Super Resolution for the native Vulkan backend (RENDER.md section 7.13), through NVIDIA Streamline. The
// game neither links nor ships NVIDIA's libraries: the player puts them beside the executable (or in its dlss/ folder)
// and they are opened at run time. Without them, on another vendor's GPU and on every system but Windows, unavailable()
// says why and the caller keeps its own upscaler.
#pragma once

#include <volk.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sh::rhi {

struct DlssImage {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;  // one aspect
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageUsageFlags usage = 0;
    std::uint32_t width = 0, height = 0;
    VkRect2D area{};  // the part of it that is read or written
};

struct DlssFrame {
    DlssImage color, depth, motion, output;
    std::array<float, 2> jitter{};  // where the picture was shifted to, in drawn pixels (x right, y down)
    float nearZ = 1.0f, farZ = 1.0f, fovY = 1.0f;
    int quality = 0;  // post::UpscaleQuality, or kDlaa
    bool hdr = false;
    bool reset = false;
    std::uint32_t frame = 0;  // rises from one drawn frame to the next
};

class Dlss {
public:
    static constexpr int kDlaa = 4;  // the quality of a picture drawn at the output size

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
    bool evaluate(VkCommandBuffer cmd, const DlssFrame& frame);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::string reason_;
};

}  // namespace sh::rhi
