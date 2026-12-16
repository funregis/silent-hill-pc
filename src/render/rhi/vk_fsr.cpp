// SPDX-License-Identifier: GPL-3.0-or-later
#include "render/rhi/vk_fsr.h"

#ifdef _WIN32

#include "render/rhi/shader_overrides.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <api/include/vk/ffx_api_vk.h>
#include <upscalers/include/ffx_upscale.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <system_error>

namespace sh::rhi {

namespace {

constexpr const wchar_t* kLibraries[] = {L"amd_fidelityfx_loader_vk.dll", L"amd_fidelityfx_upscaler_vk.dll"};
constexpr int kMaxFailures = 3;
constexpr int kMaxLogs = 24;

std::atomic<int> g_logs{0};

void onMessage(std::uint32_t, const wchar_t* message) {
    if (!message || g_logs.fetch_add(1) >= kMaxLogs) return;
    std::string text;
    for (const wchar_t* c = message; *c; ++c)
        if (*c >= 32) text += *c < 127 ? static_cast<char>(*c) : '?';
    shader_log(1, "fsr: " + text);
}

std::string code(const char* what, ffxReturnCode_t r) {
    return std::string(what) + " failed (FSR result " + std::to_string(r) + ")";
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

void enable(VkBool32& feature, VkBool32 supported) {
    if (supported) feature = VK_TRUE;
}

FfxApiResource resource(const UpscaleImage& i, std::uint32_t usage) {
    FfxApiResource r{};
    r.resource = reinterpret_cast<void*>(i.image);
    r.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    r.description.format = ffxApiGetSurfaceFormatVK(i.format);
    r.description.width = i.width;
    r.description.height = i.height;
    r.description.depth = 1;
    r.description.mipCount = 1;
    r.description.flags = FFX_API_RESOURCE_FLAGS_NONE;
    r.description.usage = usage;
    r.state = i.layout == VK_IMAGE_LAYOUT_GENERAL ? FFX_API_RESOURCE_STATE_UNORDERED_ACCESS
                                                  : FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ;
    return r;
}

}  // namespace

struct Fsr::Impl {
    HMODULE library = nullptr;
    PfnFfxCreateContext create = nullptr;
    PfnFfxDestroyContext destroy = nullptr;
    PfnFfxQuery query = nullptr;
    PfnFfxDispatch dispatch = nullptr;

    VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceCooperativeMatrixFeaturesKHR matrix{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR};
    VkPhysicalDeviceShaderFloat8FeaturesEXT float8{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT8_FEATURES_EXT};

    VkDeviceContext device{};
    bool enabled = false;
    bool ready = false;
    int failures = 0;

    ffxContext context = nullptr;
    // The descriptors a context was made from stay alive as long as it does (ffx_api.h).
    ffxCreateBackendVKDesc backend{};
    ffxCreateContextDescUpscaleVersion built{};
    ffxCreateContextDescUpscale desc{};

    template <typename T>
    bool get(T& fn, const char* name) {
        fn = reinterpret_cast<T>(reinterpret_cast<void*>(GetProcAddress(library, name)));
        return fn != nullptr;
    }

    void release() {
        if (!context) return;
        // Frames in flight may still use it.
        vkDeviceWaitIdle(device.vkDevice);
        destroy(&context, nullptr);
        context = nullptr;
    }

    ffxReturnCode_t ensure(const UpscaleFrame& f, std::string* version) {
        std::uint32_t flags = FFX_UPSCALE_ENABLE_AUTO_EXPOSURE | FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE;
        if (f.hdr) flags |= FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE;
        const FfxApiDimensions2D render{f.color.area.extent.width, f.color.area.extent.height};
        const FfxApiDimensions2D output{f.output.area.extent.width, f.output.area.extent.height};
        if (context && desc.flags == flags && desc.maxRenderSize.width == render.width &&
            desc.maxRenderSize.height == render.height && desc.maxUpscaleSize.width == output.width &&
            desc.maxUpscaleSize.height == output.height)
            return FFX_API_RETURN_OK;
        release();
        backend = {};
        backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
        backend.deviceContext = device;
        built = {};
        built.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
        built.header.pNext = &backend.header;
        built.version = FFX_UPSCALER_VERSION;
        desc = {};
        desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
        desc.header.pNext = &built.header;
        desc.flags = flags;
        desc.maxRenderSize = render;
        desc.maxUpscaleSize = output;
        desc.fpMessage = &onMessage;
        if (const ffxReturnCode_t r = create(&context, &desc.header, nullptr); r != FFX_API_RETURN_OK) {
            context = nullptr;
            return r;
        }
        ffxQueryGetProviderVersion provider{};
        provider.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
        if (query(&context, &provider.header) == FFX_API_RETURN_OK && provider.versionName &&
            *version != provider.versionName) {
            *version = provider.versionName;
            shader_log(0, "fsr: running FSR " + *version);
        }
        return FFX_API_RETURN_OK;
    }
};

Fsr::Fsr() = default;
Fsr::~Fsr() { detach(); }

bool Fsr::ready() const { return impl_ && impl_->ready; }
const std::string& Fsr::unavailable() const { return reason_; }
const std::string& Fsr::version() const { return version_; }

void Fsr::load() {
    std::wstring buf(32768, L'\0');
    buf.resize(GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size())));
    const std::filesystem::path exe = std::filesystem::path(buf).parent_path();
    std::filesystem::path dir;
    std::string missing;
    for (const std::filesystem::path& d : {exe / L"fsr", exe}) {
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
        reason_ = "amd_fidelityfx_loader_vk.dll does not load (error " + std::to_string(GetLastError()) + ")";
        return;
    }
    if (!impl->get(impl->create, "ffxCreateContext") || !impl->get(impl->destroy, "ffxDestroyContext") ||
        !impl->get(impl->query, "ffxQuery") || !impl->get(impl->dispatch, "ffxDispatch")) {
        reason_ = "amd_fidelityfx_loader_vk.dll is not an FSR SDK 2 library";
        return;
    }
    impl_ = std::move(impl);
}

bool Fsr::deviceFeatures(VkPhysicalDevice physical, std::uint32_t apiVersion,
                         const std::vector<VkExtensionProperties>& available, std::vector<const char*>* names,
                         VkPhysicalDeviceFeatures* features, VkPhysicalDeviceVulkan12Features* f12,
                         VkPhysicalDeviceVulkan13Features* f13, void** chain) {
    if (!impl_) return false;
    if (apiVersion < VK_API_VERSION_1_2) {
        impl_.reset();
        reason_ = "needs Vulkan 1.2";
        return false;
    }
    Impl& m = *impl_;
    const bool hasMatrix = offers(available, VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME);
    const bool hasFloat8 = offers(available, VK_EXT_SHADER_FLOAT8_EXTENSION_NAME);
    VkPhysicalDeviceVulkan11Features h11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceVulkan12Features h12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features h13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceFeatures2 have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    have.pNext = &h11;
    h11.pNext = &h12;
    void** tail = &h12.pNext;
    if (f13) {
        *tail = &h13;
        tail = &h13.pNext;
    }
    if (hasMatrix) {
        *tail = &m.matrix;
        tail = &m.matrix.pNext;
    }
    if (hasFloat8) *tail = &m.float8;
    vkGetPhysicalDeviceFeatures2(physical, &have);

    // AMD lists no features: these are the ones its own Vulkan sample turns on that a compute shader can use.
    enable(features->shaderInt16, have.features.shaderInt16);
    enable(features->shaderInt64, have.features.shaderInt64);
    enable(features->shaderStorageImageExtendedFormats, have.features.shaderStorageImageExtendedFormats);
    enable(features->shaderStorageImageReadWithoutFormat, have.features.shaderStorageImageReadWithoutFormat);
    enable(features->shaderStorageImageWriteWithoutFormat, have.features.shaderStorageImageWriteWithoutFormat);
    enable(m.f11.storageBuffer16BitAccess, h11.storageBuffer16BitAccess);
    enable(m.f11.uniformAndStorageBuffer16BitAccess, h11.uniformAndStorageBuffer16BitAccess);
    for (VkBool32 VkPhysicalDeviceVulkan12Features::* f :
         {&VkPhysicalDeviceVulkan12Features::shaderFloat16, &VkPhysicalDeviceVulkan12Features::shaderInt8,
          &VkPhysicalDeviceVulkan12Features::storageBuffer8BitAccess,
          &VkPhysicalDeviceVulkan12Features::uniformAndStorageBuffer8BitAccess,
          &VkPhysicalDeviceVulkan12Features::shaderBufferInt64Atomics,
          &VkPhysicalDeviceVulkan12Features::descriptorIndexing,
          &VkPhysicalDeviceVulkan12Features::shaderStorageBufferArrayNonUniformIndexing,
          &VkPhysicalDeviceVulkan12Features::shaderSampledImageArrayNonUniformIndexing,
          &VkPhysicalDeviceVulkan12Features::shaderStorageImageArrayNonUniformIndexing,
          &VkPhysicalDeviceVulkan12Features::descriptorBindingPartiallyBound,
          &VkPhysicalDeviceVulkan12Features::runtimeDescriptorArray,
          &VkPhysicalDeviceVulkan12Features::scalarBlockLayout,
          &VkPhysicalDeviceVulkan12Features::uniformBufferStandardLayout,
          &VkPhysicalDeviceVulkan12Features::shaderSubgroupExtendedTypes,
          &VkPhysicalDeviceVulkan12Features::subgroupBroadcastDynamicId,
          &VkPhysicalDeviceVulkan12Features::timelineSemaphore,
          &VkPhysicalDeviceVulkan12Features::bufferDeviceAddress,
          &VkPhysicalDeviceVulkan12Features::vulkanMemoryModel,
          &VkPhysicalDeviceVulkan12Features::vulkanMemoryModelDeviceScope})
        enable(f12->*f, h12.*f);
    if (f13) {
        for (VkBool32 VkPhysicalDeviceVulkan13Features::* f :
             {&VkPhysicalDeviceVulkan13Features::subgroupSizeControl,
              &VkPhysicalDeviceVulkan13Features::computeFullSubgroups,
              &VkPhysicalDeviceVulkan13Features::shaderIntegerDotProduct,
              &VkPhysicalDeviceVulkan13Features::shaderDemoteToHelperInvocation,
              &VkPhysicalDeviceVulkan13Features::shaderZeroInitializeWorkgroupMemory,
              &VkPhysicalDeviceVulkan13Features::maintenance4, &VkPhysicalDeviceVulkan13Features::synchronization2})
            enable(f13->*f, h13.*f);
    }
    m.f11.pNext = *chain;
    *chain = &m.f11;
    if (hasMatrix) {
        m.matrix.cooperativeMatrixRobustBufferAccess = VK_FALSE;
        m.matrix.pNext = *chain;
        *chain = &m.matrix;
        addName(names, VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME);
    }
    if (hasFloat8) {
        m.float8.pNext = *chain;
        *chain = &m.float8;
        addName(names, VK_EXT_SHADER_FLOAT8_EXTENSION_NAME);
    }
    m.enabled = true;
    return true;
}

void Fsr::attach(VkPhysicalDevice physical, VkDevice device) {
    if (!impl_ || !impl_->enabled) return;
    impl_->device.vkDevice = device;
    impl_->device.vkPhysicalDevice = physical;
    impl_->device.vkDeviceProcAddr = vkGetDeviceProcAddr;
    ffxQueryDescGetVersions versions{};
    versions.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    versions.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    versions.device = &impl_->device;
    std::uint64_t ids[16] = {};
    const char* text[16] = {};
    std::uint64_t count = std::size(ids);
    versions.outputCount = &count;
    versions.versionIds = ids;
    versions.versionNames = text;
    const ffxReturnCode_t r = impl_->query(nullptr, &versions.header);
    if (r != FFX_API_RETURN_OK || count == 0) {
        detach();
        reason_ = r == FFX_API_RETURN_OK ? "no FSR runs on this GPU" : code("the version query", r);
        return;
    }
    version_ = text[0] ? text[0] : "";
    impl_->ready = true;
    reason_.clear();
}

void Fsr::detach() {
    if (!impl_) return;
    impl_->release();
    impl_.reset();
    version_.clear();
}

bool Fsr::evaluate(VkCommandBuffer cmd, const UpscaleFrame& f) {
    if (!ready()) return false;
    const char* what = "ffxCreateContext";
    ffxReturnCode_t r = impl_->ensure(f, &version_);
    if (r == FFX_API_RETURN_OK) {
        ffxDispatchDescUpscale d{};
        d.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
        d.commandList = reinterpret_cast<void*>(cmd);
        d.color = resource(f.color, FFX_API_RESOURCE_USAGE_READ_ONLY);
        d.depth = resource(f.depth, FFX_API_RESOURCE_USAGE_READ_ONLY);
        d.motionVectors = resource(f.motion, FFX_API_RESOURCE_USAGE_READ_ONLY);
        d.output = resource(f.output, FFX_API_RESOURCE_USAGE_UAV);
        d.jitterOffset = {f.jitter[0], f.jitter[1]};
        d.renderSize = {f.color.area.extent.width, f.color.area.extent.height};
        d.upscaleSize = {f.output.area.extent.width, f.output.area.extent.height};
        d.motionVectorScale = {static_cast<float>(d.renderSize.width), static_cast<float>(d.renderSize.height)};
        d.enableSharpening = false;  // the temporal pass sharpens every mode the same way
        d.frameTimeDelta = std::clamp(f.milliseconds, 1.0f, 200.0f);
        d.preExposure = 1.0f;
        d.reset = f.reset;
        d.cameraNear = f.nearZ;
        d.cameraFar = f.farZ;
        d.cameraFovAngleVertical = f.fovY;
        d.viewSpaceToMetersFactor = f.unitMeters;
        d.flags = FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
        what = "ffxDispatch";
        r = impl_->dispatch(&impl_->context, &d.header);
    }
    if (r == FFX_API_RETURN_OK) {
        impl_->failures = 0;
        return true;
    }
    if (++impl_->failures >= kMaxFailures) {
        impl_->ready = false;
        reason_ = code(what, r);
        shader_log(1, "fsr: off, " + reason_);
    }
    return false;
}

}  // namespace sh::rhi

#else  // AMD publishes these libraries for Windows only.

namespace sh::rhi {

struct Fsr::Impl {};

Fsr::Fsr() = default;
Fsr::~Fsr() = default;
void Fsr::load() { reason_ = "AMD's libraries exist for Windows only"; }
bool Fsr::deviceFeatures(VkPhysicalDevice, std::uint32_t, const std::vector<VkExtensionProperties>&,
                         std::vector<const char*>*, VkPhysicalDeviceFeatures*, VkPhysicalDeviceVulkan12Features*,
                         VkPhysicalDeviceVulkan13Features*, void**) {
    return false;
}
void Fsr::attach(VkPhysicalDevice, VkDevice) {}
void Fsr::detach() {}
bool Fsr::ready() const { return false; }
const std::string& Fsr::unavailable() const { return reason_; }
const std::string& Fsr::version() const { return version_; }
bool Fsr::evaluate(VkCommandBuffer, const UpscaleFrame&) { return false; }

}  // namespace sh::rhi

#endif
