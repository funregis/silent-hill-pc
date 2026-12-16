// SPDX-License-Identifier: GPL-3.0-or-later
#include "render/rhi/vk_dlss.h"

#ifdef _WIN32

#include "render/rhi/shader_overrides.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <sl.h>
#include <sl_dlss.h>
#include <sl_helpers_vk.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <system_error>

namespace sh::rhi {

namespace {

constexpr const wchar_t* kLibraries[] = {L"sl.interposer.dll", L"sl.common.dll", L"sl.dlss.dll", L"nvngx_dlss.dll"};
// Names this project to NVIDIA's runtime in place of an application id, which only NVIDIA hands out.
constexpr const char* kProjectId = "5d1c6c0e-6a3b-4a0f-9a53-2f5b6f0c7e41";
constexpr int kMaxFailures = 3;
constexpr int kMaxLogs = 24;

std::atomic<int> g_errors{0};
std::atomic<int> g_logs{0};

void onLog(sl::LogType type, const char* message) {
    if (type == sl::LogType::eInfo) return;
    if (type == sl::LogType::eError) g_errors.fetch_add(1);
    if (g_logs.fetch_add(1) >= kMaxLogs) return;
    std::string text(message ? message : "");
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    shader_log(1, "dlss: " + text);
}

std::string code(const char* what, sl::Result r) {
    return std::string(what) + " failed (Streamline result " + std::to_string(static_cast<int>(r)) + ")";
}

bool offers(const std::vector<VkExtensionProperties>& list, const char* name) {
    return std::any_of(list.begin(), list.end(),
                       [&](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, name) == 0; });
}

void addName(std::vector<const char*>* names, const char* name) {
    for (const char* n : *names)
        if (std::strcmp(n, name) == 0) return;
    names->push_back(name);
}

std::filesystem::path exeDir() {
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    buf.resize(n);
    return std::filesystem::path(buf).parent_path();
}

sl::DLSSMode modeOf(int quality) {
    switch (quality) {
        case 1:
            return sl::DLSSMode::eBalanced;
        case 2:
            return sl::DLSSMode::eMaxPerformance;
        case 3:
            return sl::DLSSMode::eUltraPerformance;
        case kNativeQuality:
            return sl::DLSSMode::eDLAA;
        default:
            return sl::DLSSMode::eMaxQuality;
    }
}

sl::Resource resource(const UpscaleImage& i) {
    sl::Resource r(sl::ResourceType::eTex2d, reinterpret_cast<void*>(i.image), nullptr, reinterpret_cast<void*>(i.view),
                   static_cast<std::uint32_t>(i.layout));
    r.width = i.width;
    r.height = i.height;
    r.nativeFormat = static_cast<std::uint32_t>(i.format);
    r.mipLevels = 1;
    r.arrayLayers = 1;
    r.flags = 0;
    r.usage = i.usage;
    return r;
}

sl::Extent extent(const VkRect2D& a) {
    sl::Extent e;
    e.left = static_cast<std::uint32_t>(a.offset.x);
    e.top = static_cast<std::uint32_t>(a.offset.y);
    e.width = a.extent.width;
    e.height = a.extent.height;
    return e;
}

}  // namespace

struct Dlss::Impl {
    HMODULE library = nullptr;
    PFun_slInit* init = nullptr;
    PFun_slShutdown* shutdown = nullptr;
    PFun_slGetFeatureRequirements* requirements = nullptr;
    PFun_slSetVulkanInfo* setVulkanInfo = nullptr;
    PFun_slIsFeatureSupported* isSupported = nullptr;
    PFun_slGetFeatureFunction* featureFunction = nullptr;
    PFun_slGetNewFrameToken* frameToken = nullptr;
    PFun_slSetConstants* setConstants = nullptr;
    PFun_slEvaluateFeature* evaluateFeature = nullptr;
    PFun_slFreeResources* freeResources = nullptr;
    PFN_vkGetDeviceProcAddr deviceProcAddr = nullptr;
    PFun_slDLSSSetOptions* setOptions = nullptr;
    PFN_vkQueuePresentKHR queuePresent = nullptr;
    sl::FeatureRequirements needs{};
    sl::ViewportHandle viewport{std::uint32_t{0}};
    bool initialized = false;
    bool enabled = false;  // the device is made with what DLSS needs
    bool ready = false;
    int failures = 0;

    template <typename T>
    bool get(T*& fn, const char* name) {
        fn = reinterpret_cast<T*>(reinterpret_cast<void*>(GetProcAddress(library, name)));
        return fn != nullptr;
    }
};

Dlss::Dlss() = default;
Dlss::~Dlss() { detach(); }

bool Dlss::ready() const { return impl_ && impl_->ready; }
const std::string& Dlss::unavailable() const { return reason_; }

void Dlss::load() {
    const std::filesystem::path exe = exeDir();
    std::filesystem::path dir;
    std::string missing;
    for (const std::filesystem::path& d : {exe / L"dlss", exe}) {
        missing.clear();
        std::error_code ec;
        for (const wchar_t* name : kLibraries)
            if (!std::filesystem::is_regular_file(d / name, ec))
                missing += (missing.empty() ? "" : ", ") + std::filesystem::path(name).string();
        if (missing.empty()) {
            dir = d;
            break;
        }
    }
    if (dir.empty()) {
        reason_ = "not beside the game: " + missing;
        return;
    }
    auto impl = std::make_unique<Impl>();
    impl->library = LoadLibraryExW((dir / kLibraries[0]).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!impl->library) {
        reason_ = "sl.interposer.dll does not load (error " + std::to_string(GetLastError()) + ")";
        return;
    }
    if (!impl->get(impl->init, "slInit") || !impl->get(impl->shutdown, "slShutdown") ||
        !impl->get(impl->requirements, "slGetFeatureRequirements") ||
        !impl->get(impl->setVulkanInfo, "slSetVulkanInfo") || !impl->get(impl->isSupported, "slIsFeatureSupported") ||
        !impl->get(impl->featureFunction, "slGetFeatureFunction") ||
        !impl->get(impl->frameToken, "slGetNewFrameToken") || !impl->get(impl->setConstants, "slSetConstants") ||
        !impl->get(impl->evaluateFeature, "slEvaluateFeature") ||
        !impl->get(impl->freeResources, "slFreeResources")) {
        reason_ = "sl.interposer.dll is not a Streamline 2 library";
        return;
    }
    impl->deviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        reinterpret_cast<void*>(GetProcAddress(impl->library, "vkGetDeviceProcAddr")));

    const std::wstring path = dir.wstring();
    const wchar_t* paths[] = {path.c_str()};
    const sl::Feature features[] = {sl::kFeatureDLSS};
    sl::Preferences pref;
    pref.pathsToPlugins = paths;
    pref.numPathsToPlugins = 1;
    pref.logMessageCallback = &onLog;
    // No over-the-air updates: the game runs the libraries the player chose.
    pref.flags = sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseManualHooking |
                 sl::PreferenceFlags::eUseFrameBasedResourceTagging;
    pref.featuresToLoad = features;
    pref.numFeaturesToLoad = 1;
    pref.engine = sl::EngineType::eCustom;
    pref.engineVersion = "1.0";
    pref.projectId = kProjectId;
    pref.renderAPI = sl::RenderAPI::eVulkan;
    if (const sl::Result r = impl->init(pref, sl::kSDKVersion); r != sl::Result::eOk) {
        reason_ = code("slInit", r);
        return;
    }
    impl->initialized = true;
    impl_ = std::move(impl);
    if (const sl::Result r = impl_->requirements(sl::kFeatureDLSS, impl_->needs); r != sl::Result::eOk) {
        detach();
        reason_ = r == sl::Result::eErrorDriverOutOfDate ? "the NVIDIA driver is too old"
                                                         : "no GPU here runs DLSS (" + code("the check", r) + ")";
    }
}

void Dlss::instanceExtensions(const std::vector<VkExtensionProperties>& available, std::vector<const char*>* names) {
    if (!impl_) return;
    for (std::uint32_t i = 0; i < impl_->needs.vkNumInstanceExtensions; ++i) {
        const char* name = impl_->needs.vkInstanceExtensions[i];
        if (offers(available, name)) addName(names, name);
    }
}

bool Dlss::deviceFeatures(VkPhysicalDevice physical, std::uint32_t apiVersion,
                          const std::vector<VkExtensionProperties>& available, std::vector<const char*>* names,
                          VkPhysicalDeviceFeatures* features, VkPhysicalDeviceVulkan12Features* f12) {
    if (!impl_) return false;
    auto refuse = [&](std::string why) {
        detach();
        reason_ = std::move(why);
        return false;
    };
    if (apiVersion < VK_API_VERSION_1_2) return refuse("needs Vulkan 1.2");
    const sl::FeatureRequirements& needs = impl_->needs;
    std::vector<const char*> wanted;
    for (std::uint32_t i = 0; i < needs.vkNumDeviceExtensions; ++i) {
        const char* name = needs.vkDeviceExtensions[i];
        // Vulkan 1.2's own buffer addresses stand for both, and the EXT one may not be enabled beside them.
        if (std::strcmp(name, VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME) == 0 ||
            std::strcmp(name, VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME) == 0)
            continue;
        if (!offers(available, name)) return refuse(std::string("the device has no ") + name);
        wanted.push_back(name);
    }
    VkPhysicalDeviceVulkan12Features have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    f2.pNext = &have;
    vkGetPhysicalDeviceFeatures2(physical, &f2);
    const VkPhysicalDeviceVulkan12Features want =
        sl::getVkPhysicalDeviceVulkan12Features(needs.vkNumFeatures12, needs.vkFeatures12);
    // Every member after the header is a VkBool32.
    constexpr std::size_t first = offsetof(VkPhysicalDeviceVulkan12Features, samplerMirrorClampToEdge);
    constexpr std::size_t count =
        (offsetof(VkPhysicalDeviceVulkan12Features, subgroupBroadcastDynamicId) - first) / sizeof(VkBool32) + 1;
    std::array<VkBool32, count> w{}, h{}, out{};
    std::memcpy(w.data(), reinterpret_cast<const char*>(&want) + first, sizeof w);
    std::memcpy(h.data(), reinterpret_cast<const char*>(&have) + first, sizeof h);
    std::memcpy(out.data(), reinterpret_cast<const char*>(f12) + first, sizeof out);
    for (std::size_t i = 0; i < count; ++i) {
        if (w[i] && !h[i]) return refuse("the device lacks a Vulkan 1.2 feature DLSS needs");
        out[i] = out[i] || w[i] ? VK_TRUE : VK_FALSE;
    }
    // The motion vectors are stored as RG16F.
    if (!f2.features.shaderStorageImageExtendedFormats) return refuse("the device cannot store RG16F images");
    std::memcpy(reinterpret_cast<char*>(f12) + first, out.data(), sizeof out);
    features->shaderStorageImageExtendedFormats = VK_TRUE;
    for (const char* name : wanted) addName(names, name);
    impl_->enabled = true;
    return true;
}

void Dlss::attach(VkInstance instance, VkPhysicalDevice physical, VkDevice device, std::uint32_t queueFamily) {
    if (!impl_ || !impl_->enabled) return;
    auto refuse = [&](std::string why) {
        detach();
        reason_ = std::move(why);
    };
    sl::VulkanInfo info;
    info.device = device;
    info.instance = instance;
    info.physicalDevice = physical;
    info.graphicsQueueFamily = queueFamily;
    info.computeQueueFamily = queueFamily;
    if (const sl::Result r = impl_->setVulkanInfo(info); r != sl::Result::eOk)
        return refuse(code("slSetVulkanInfo", r));
    sl::AdapterInfo adapter;
    adapter.vkPhysicalDevice = physical;
    if (const sl::Result r = impl_->isSupported(sl::kFeatureDLSS, adapter); r != sl::Result::eOk)
        return refuse(code("the GPU does not run DLSS: slIsFeatureSupported", r));
    void* fn = nullptr;
    if (const sl::Result r = impl_->featureFunction(sl::kFeatureDLSS, "slDLSSSetOptions", fn);
        r != sl::Result::eOk || !fn)
        return refuse(code("slDLSSSetOptions", r));
    impl_->setOptions = reinterpret_cast<PFun_slDLSSSetOptions*>(fn);
    if (impl_->deviceProcAddr)
        impl_->queuePresent = reinterpret_cast<PFN_vkQueuePresentKHR>(
            reinterpret_cast<void*>(impl_->deviceProcAddr(device, "vkQueuePresentKHR")));
    impl_->ready = true;
    reason_.clear();
}

void Dlss::detach() {
    if (!impl_) return;
    if (impl_->ready) impl_->freeResources(sl::kFeatureDLSS, impl_->viewport);
    if (impl_->initialized) impl_->shutdown();
    // The library stays mapped: the driver's threads may still be leaving it.
    impl_.reset();
}

VkResult Dlss::present(VkQueue queue, VkPresentInfoKHR* info) {
    if (!impl_ || !impl_->queuePresent) return vkQueuePresentKHR(queue, info);
    // Streamline's call answers with the result of its own work after the present; the real one is the swapchain's.
    VkResult own = VK_SUCCESS;
    info->pResults = &own;
    const VkResult r = impl_->queuePresent(queue, info);
    info->pResults = nullptr;
    return r == VK_SUCCESS ? own : r;
}

bool Dlss::evaluate(VkCommandBuffer cmd, const UpscaleFrame& f) {
    if (!ready()) return false;
    const int errors = g_errors.load();
    auto run = [&]() -> sl::Result {
        sl::FrameToken* token = nullptr;
        if (const sl::Result r = impl_->frameToken(token, &f.frame); r != sl::Result::eOk) return r;

        sl::DLSSOptions options;
        options.mode = modeOf(f.quality);
        options.outputWidth = f.output.area.extent.width;
        options.outputHeight = f.output.area.extent.height;
        options.colorBuffersHDR = f.hdr ? sl::Boolean::eTrue : sl::Boolean::eFalse;
        options.useAutoExposure = sl::Boolean::eTrue;
        if (const sl::Result r = impl_->setOptions(impl_->viewport, options); r != sl::Result::eOk) return r;

        sl::Constants c;
        // Super Resolution reads no matrix when the motion vectors hold the camera's motion.
        sl::float4x4 identity;
        identity.setRow(0, {1, 0, 0, 0});
        identity.setRow(1, {0, 1, 0, 0});
        identity.setRow(2, {0, 0, 1, 0});
        identity.setRow(3, {0, 0, 0, 1});
        c.cameraViewToClip = c.clipToCameraView = c.clipToPrevClip = c.prevClipToClip = identity;
        c.jitterOffset = {f.jitter[0], f.jitter[1]};
        c.mvecScale = {1.0f, 1.0f};  // the vectors are in shares of the picture
        c.cameraPinholeOffset = {0.0f, 0.0f};
        c.cameraPos = {0.0f, 0.0f, 0.0f};
        c.cameraRight = {1.0f, 0.0f, 0.0f};
        c.cameraUp = {0.0f, 1.0f, 0.0f};
        c.cameraFwd = {0.0f, 0.0f, 1.0f};
        c.cameraNear = f.nearZ;
        c.cameraFar = f.farZ;
        c.cameraFOV = f.fovY;
        c.cameraAspectRatio = static_cast<float>(options.outputWidth) / static_cast<float>(options.outputHeight);
        c.depthInverted = sl::Boolean::eFalse;
        c.cameraMotionIncluded = sl::Boolean::eTrue;
        c.motionVectors3D = sl::Boolean::eFalse;
        c.reset = f.reset ? sl::Boolean::eTrue : sl::Boolean::eFalse;
        if (const sl::Result r = impl_->setConstants(c, *token, impl_->viewport); r != sl::Result::eOk) return r;

        sl::Resource color = resource(f.color), depth = resource(f.depth), motion = resource(f.motion),
                     output = resource(f.output);
        const sl::Extent ec = extent(f.color.area), ed = extent(f.depth.area), em = extent(f.motion.area),
                         eo = extent(f.output.area);
        const auto life = sl::ResourceLifecycle::eValidUntilEvaluate;
        const sl::ResourceTag colorTag(&color, sl::kBufferTypeScalingInputColor, life, &ec);
        const sl::ResourceTag depthTag(&depth, sl::kBufferTypeDepth, life, &ed);
        const sl::ResourceTag motionTag(&motion, sl::kBufferTypeMotionVectors, life, &em);
        const sl::ResourceTag outputTag(&output, sl::kBufferTypeScalingOutputColor, life, &eo);
        const sl::BaseStructure* inputs[] = {&impl_->viewport, &colorTag, &depthTag, &motionTag, &outputTag};
        return impl_->evaluateFeature(sl::kFeatureDLSS, *token, inputs, static_cast<std::uint32_t>(std::size(inputs)),
                                      cmd);
    };
    const sl::Result r = run();
    if (r == sl::Result::eOk && g_errors.load() == errors) {
        impl_->failures = 0;
        return true;
    }
    if (++impl_->failures >= kMaxFailures) {
        impl_->ready = false;
        reason_ = r == sl::Result::eOk ? "the driver reported errors" : code("slEvaluateFeature", r);
        shader_log(1, "dlss: off, " + reason_);
    }
    return false;
}

}  // namespace sh::rhi

#else  // Streamline exists for Windows only.

namespace sh::rhi {

struct Dlss::Impl {};

Dlss::Dlss() = default;
Dlss::~Dlss() = default;
void Dlss::load() { reason_ = "NVIDIA's libraries exist for Windows only"; }
void Dlss::instanceExtensions(const std::vector<VkExtensionProperties>&, std::vector<const char*>*) {}
bool Dlss::deviceFeatures(VkPhysicalDevice, std::uint32_t, const std::vector<VkExtensionProperties>&,
                          std::vector<const char*>*, VkPhysicalDeviceFeatures*, VkPhysicalDeviceVulkan12Features*) {
    return false;
}
void Dlss::attach(VkInstance, VkPhysicalDevice, VkDevice, std::uint32_t) {}
void Dlss::detach() {}
bool Dlss::ready() const { return false; }
const std::string& Dlss::unavailable() const { return reason_; }
VkResult Dlss::present(VkQueue queue, VkPresentInfoKHR* info) { return vkQueuePresentKHR(queue, info); }
bool Dlss::evaluate(VkCommandBuffer, const UpscaleFrame&) { return false; }

}  // namespace sh::rhi

#endif
