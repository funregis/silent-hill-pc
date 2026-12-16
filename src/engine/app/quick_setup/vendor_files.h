// SPDX-License-Identifier: GPL-3.0-or-later
// The upscaler libraries of NVIDIA and AMD, which the game may not or does not ship: which files each needs, where
// their makers publish them, and the download the player starts on the quick setup. A file is written only when it is,
// byte for byte, the one named here; the licence text comes with it.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>

namespace sh::quick_setup {

struct VendorFile {
    std::string_view name;
    std::string_view url;
    std::uint64_t offset = 0;  // of the deflated bytes in the zip archive at `url`
    std::uint64_t packed = 0;  // their count; 0: `url` is the file itself
    std::uint64_t size = 0;
    std::string_view sha256;
    bool library = true;  // the game needs it; else a text that goes with it

    std::uint64_t transfer() const { return packed != 0 ? packed : size; }
};

struct VendorPack {
    std::string_view vendor;
    std::string_view folder;  // beside the executable, where vk_dlss.cpp and vk_fsr.cpp look first
    std::span<const VendorFile> files;

    std::uint64_t transfer() const;
};

const VendorPack& dlss_pack();
const VendorPack& fsr_pack();

// The makers publish these libraries for Windows only.
bool vendor_packs_offered();

// Every library of the pack is in its folder, or every one beside the executable.
bool pack_installed(const VendorPack& pack, const std::filesystem::path& game_dir);

// GETs `count` bytes of an https URL from `first` on and hands them to `sink` as they come; a sink that returns false
// ends it. `whole`: no range is asked for. An empty string is success.
class RangeHttp {
public:
    using Sink = std::function<bool(const std::uint8_t* data, std::size_t size)>;
    virtual ~RangeHttp() = default;
    virtual std::string get(const std::string& url, std::uint64_t first, std::uint64_t count, bool whole,
                            const Sink& sink) = 0;
    // From another thread: ends the request under way and refuses the next ones.
    virtual void cancel() = 0;
};

// Null where the packs are not offered.
std::unique_ptr<RangeHttp> make_range_http();

enum class InstallError { None, Cancelled, Network, Damaged, Write };

struct InstallResult {
    InstallError error = InstallError::None;
    std::string detail;  // for the log
};

// Downloads every file, checks each, and only then puts them in place, so a failure leaves what was there.
InstallResult install_pack(const VendorPack& pack, const std::filesystem::path& game_dir, RangeHttp& http,
                           std::atomic<std::uint64_t>& received, const std::atomic<bool>& stop);

// An install on a thread of its own.
class Download {
public:
    ~Download() { cancel(); }

    void start(const VendorPack& pack, const std::filesystem::path& game_dir);
    void cancel();
    bool running() const { return running_; }
    const VendorPack* pack() const { return pack_; }  // of the last start
    int percent() const;
    InstallResult result() const;  // of the last one that ended

private:
    const VendorPack* pack_ = nullptr;
    std::unique_ptr<RangeHttp> http_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_{false};
    std::atomic<std::uint64_t> received_{0};
    mutable std::mutex mutex_;
    InstallResult result_;
};

}  // namespace sh::quick_setup
