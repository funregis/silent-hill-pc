// SPDX-License-Identifier: GPL-3.0-or-later
//
// What the GPU vendors' upscalers (vk_dlss.h, vk_fsr.h) are given for a frame, the same for both. Their libraries are
// never part of the game: the player has them downloaded by the quick setup or puts them beside the executable.
#pragma once

#include <volk.h>

#include <array>
#include <cstdint>

namespace sh::rhi {

struct UpscaleImage {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;  // one aspect
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageUsageFlags usage = 0;
    std::uint32_t width = 0, height = 0;
    VkRect2D area{};  // the part of it that is read or written
};

struct UpscaleFrame {
    UpscaleImage color, depth, motion, output;
    // Motion is to the same point in the frame before, in shares of the picture. Jitter is where the picture was
    // shifted to, in drawn pixels (x right, y down).
    std::array<float, 2> jitter{};
    float nearZ = 1.0f, farZ = 1.0f, fovY = 1.0f;
    float milliseconds = 16.0f;  // since the frame before
    float unitMeters = 1.0f;     // a view space unit
    int quality = 0;             // post::UpscaleQuality, or kNativeQuality
    bool hdr = false;
    bool reset = false;
    std::uint32_t frame = 0;  // rises from one drawn frame to the next
};

constexpr int kNativeQuality = 4;  // the quality of a picture drawn at the output size

}  // namespace sh::rhi
