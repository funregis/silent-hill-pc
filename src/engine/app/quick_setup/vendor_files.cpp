// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/app/quick_setup/vendor_files.h"

#include "import/sha256.h"

#include "miniz/include/miniz.h"

#include <algorithm>
#include <fstream>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#endif

namespace sh::quick_setup {

namespace {

namespace fs = std::filesystem;

// NVIDIA publishes Streamline as one archive of 276 MB, of which these are the files the game opens: each is asked for
// by its place in the archive.
#define SH_STREAMLINE_ZIP \
    "https://github.com/NVIDIA-RTX/Streamline/releases/download/v2.14.16/streamline-sdk-v2.14.16.zip"
constexpr VendorFile kDlssFiles[] = {
    {"nvngx_dlss.dll", SH_STREAMLINE_ZIP, 2278997, 31123363, 58956912,
     "d00b5b0ab29c3ca101b70c3a5ecb3a01b7ef33766a3383a28a18623083e6123e", true},
    {"sl.interposer.dll", SH_STREAMLINE_ZIP, 60146399, 284521, 652928,
     "b1d7395aebd7b9722841d64dcf7433680020b6a8e421f851c16d5ba0c2182edf", true},
    {"sl.common.dll", SH_STREAMLINE_ZIP, 58724780, 390611, 843904,
     "38eea3b4209afc455636ea372b5933d65fcc13becec6c84d101dcfc4d8648f75", true},
    {"sl.dlss.dll", SH_STREAMLINE_ZIP, 59951381, 194963, 422016,
     "18871eea87c90345da97d8109faa81ea7d5840e8d99b51b55b0e46cfa177f84e", true},
    {"nvngx_dlss.license.txt", SH_STREAMLINE_ZIP, 33402420, 9256, 26727,
     "3027f23ca5a46dd9cb8183fbd522983a86f64d7daac5982912bf9f214671f294", false},
};
#undef SH_STREAMLINE_ZIP

#define SH_FSR_SDK "https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/v2.4.0/"
constexpr VendorFile kFsrFiles[] = {
    {"amd_fidelityfx_upscaler_vk.dll", SH_FSR_SDK "Kits/FidelityFX/signedbin/amd_fidelityfx_upscaler_vk.dll", 0, 0,
     36135696, "4a7e895af6e0b615d40a84d59eb8c2b1054ad91cdd0c739567940270d51bdab7", true},
    {"amd_fidelityfx_loader_vk.dll", SH_FSR_SDK "Kits/FidelityFX/signedbin/amd_fidelityfx_loader_vk.dll", 0, 0, 39184,
     "38a56a01fb3565c0757d9f5c1e4e69de4b65e5f2e5769b323b200dc1f142bab9", true},
    {"amd_fidelityfx.license.md", SH_FSR_SDK "docs/license.md", 0, 0, 65681,
     "410f9c138e766e846acf2dc93db768198def0293a017d7e3296815b451688dbe", false},
};
#undef SH_FSR_SDK

bool all_there(const VendorPack& pack, const fs::path& dir) {
    std::error_code ec;
    return std::all_of(pack.files.begin(), pack.files.end(),
                       [&](const VendorFile& f) { return !f.library || fs::is_regular_file(dir / f.name, ec); });
}

#ifdef _WIN32

constexpr int kTimeoutMs = 15000;

std::wstring widen(const std::string& ascii) { return std::wstring(ascii.begin(), ascii.end()); }

std::string failed(const char* step) { return std::string(step) + " failed, error " + std::to_string(GetLastError()); }

class WinHttpRange final : public RangeHttp {
public:
    std::string get(const std::string& url, std::uint64_t first, std::uint64_t count, bool whole,
                    const Sink& sink) override {
        const std::wstring wurl = widen(url);
        URL_COMPONENTS parts{};
        parts.dwStructSize = sizeof(parts);
        parts.dwHostNameLength = static_cast<DWORD>(-1);
        parts.dwUrlPathLength = static_cast<DWORD>(-1);
        if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS)
            return "not an https URL";
        const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
        const std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);

        // The name says nothing of the player or the PC.
        HINTERNET session = WinHttpOpen(L"SilentHillPC", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                        WINHTTP_NO_PROXY_BYPASS, 0);
        if (session == nullptr) return failed("WinHttpOpen");
        WinHttpSetTimeouts(session, kTimeoutMs, kTimeoutMs, kTimeoutMs, kTimeoutMs);
        std::string error;
        if (HINTERNET connection = WinHttpConnect(session, host.c_str(), parts.nPort, 0)) {
            HINTERNET request = WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                                   WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
            if (request == nullptr) {
                error = failed("WinHttpOpenRequest");
            } else if (!hold(request)) {
                WinHttpCloseHandle(request);
                error = "cancelled";
            } else {
                error = exchange(request, first, count, whole, sink);
                release();
            }
            WinHttpCloseHandle(connection);
        } else {
            error = failed("WinHttpConnect");
        }
        WinHttpCloseHandle(session);
        return error;
    }

    // Closing the request handle from another thread ends a synchronous call on it.
    void cancel() override {
        std::lock_guard<std::mutex> lock(mutex_);
        cancelled_ = true;
        if (request_ != nullptr) WinHttpCloseHandle(request_);
        request_ = nullptr;
    }

private:
    bool hold(HINTERNET request) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (cancelled_) return false;
        request_ = request;
        return true;
    }

    void release() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (request_ != nullptr) WinHttpCloseHandle(request_);
        request_ = nullptr;
    }

    static std::string exchange(HINTERNET request, std::uint64_t first, std::uint64_t count, bool whole,
                                const Sink& sink) {
        std::wstring range;
        if (!whole)
            range = L"Range: bytes=" + std::to_wstring(first) + L"-" + std::to_wstring(first + count - 1);
        if (!WinHttpSendRequest(request, whole ? WINHTTP_NO_ADDITIONAL_HEADERS : range.c_str(),
                                whole ? 0 : static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
            return failed("WinHttpSendRequest");
        if (!WinHttpReceiveResponse(request, nullptr)) return failed("WinHttpReceiveResponse");
        DWORD status = 0, size = sizeof(status);
        if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
            return failed("WinHttpQueryHeaders");
        // 200 for a range would be the whole archive.
        if (status != (whole ? 200u : 206u)) return "HTTP status " + std::to_string(status);
        std::vector<std::uint8_t> buffer(64 * 1024);
        for (;;) {
            DWORD got = 0;
            if (!WinHttpReadData(request, buffer.data(), static_cast<DWORD>(buffer.size()), &got))
                return failed("WinHttpReadData");
            if (got == 0) return std::string();
            if (!sink(buffer.data(), got)) return "stopped";
        }
    }

    std::mutex mutex_;
    HINTERNET request_ = nullptr;
    bool cancelled_ = false;
};

#endif

}  // namespace

std::uint64_t VendorPack::transfer() const {
    std::uint64_t total = 0;
    for (const VendorFile& f : files) total += f.transfer();
    return total;
}

const VendorPack& dlss_pack() {
    static constexpr VendorPack pack{"NVIDIA", "dlss", kDlssFiles};
    return pack;
}

const VendorPack& fsr_pack() {
    static constexpr VendorPack pack{"AMD", "fsr", kFsrFiles};
    return pack;
}

#ifdef _WIN32
bool vendor_packs_offered() { return true; }
std::unique_ptr<RangeHttp> make_range_http() { return std::make_unique<WinHttpRange>(); }
#else
bool vendor_packs_offered() { return false; }
std::unique_ptr<RangeHttp> make_range_http() { return nullptr; }
#endif

bool pack_installed(const VendorPack& pack, const fs::path& game_dir) {
    return all_there(pack, game_dir / pack.folder) || all_there(pack, game_dir);
}

InstallResult install_pack(const VendorPack& pack, const fs::path& game_dir, RangeHttp& http,
                           std::atomic<std::uint64_t>& received, const std::atomic<bool>& stop) {
    const fs::path dir = game_dir / pack.folder;
    std::vector<std::pair<fs::path, fs::path>> parts;  // the file as written, where it belongs
    const auto give_up = [&](InstallError error, std::string detail) {
        std::error_code ec;
        for (const auto& [part, target] : parts) fs::remove(part, ec);
        if (fs::is_directory(dir, ec) && fs::is_empty(dir, ec)) fs::remove(dir, ec);
        return InstallResult{error, std::move(detail)};
    };
    for (const VendorFile& f : pack.files) {
        const std::string name(f.name);
        std::vector<std::uint8_t> bytes;
        bytes.reserve(static_cast<std::size_t>(f.transfer()));
        bool too_long = false;
        const std::string error = http.get(std::string(f.url), f.offset, f.transfer(), f.packed == 0,
                                           [&](const std::uint8_t* data, std::size_t size) {
                                               too_long = bytes.size() + size > f.transfer();
                                               if (stop || too_long) return false;
                                               bytes.insert(bytes.end(), data, data + size);
                                               received += size;
                                               return true;
                                           });
        if (stop) return give_up(InstallError::Cancelled, "cancelled");
        if (too_long) return give_up(InstallError::Damaged, name + ": longer than expected");
        if (!error.empty()) return give_up(InstallError::Network, name + ": " + error);
        if (bytes.size() != f.transfer()) return give_up(InstallError::Network, name + ": the answer ended early");
        if (f.packed != 0) {
            std::vector<std::uint8_t> whole(static_cast<std::size_t>(f.size));
            if (tinfl_decompress_mem_to_mem(whole.data(), whole.size(), bytes.data(), bytes.size(), 0) != whole.size())
                return give_up(InstallError::Damaged, name + ": not the expected part of the archive");
            bytes = std::move(whole);
        }
        if (sh::import::sha256_hex(bytes.data(), bytes.size()) != f.sha256)
            return give_up(InstallError::Damaged, name + ": the checksum differs");
        std::error_code ec;
        fs::create_directories(dir, ec);
        parts.emplace_back(dir / (name + ".part"), dir / name);
        std::ofstream out(parts.back().first, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        out.close();
        if (!out) return give_up(InstallError::Write, name + ": cannot be written");
    }
    for (const auto& [part, target] : parts) {
        std::error_code ec;
        fs::rename(part, target, ec);
        if (ec) return give_up(InstallError::Write, target.filename().string() + ": " + ec.message());
    }
    return {};
}

void Download::start(const VendorPack& pack, const fs::path& game_dir) {
    cancel();
    http_ = make_range_http();
    if (!http_) return;
    pack_ = &pack;
    stop_ = false;
    received_ = 0;
    running_ = true;
    thread_ = std::thread([this, game_dir]() {
        InstallResult r = install_pack(*pack_, game_dir, *http_, received_, stop_);
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            result_ = std::move(r);
        }
        running_ = false;
    });
}

void Download::cancel() {
    stop_ = true;
    if (http_) http_->cancel();
    if (thread_.joinable()) thread_.join();
}

int Download::percent() const {
    const std::uint64_t total = pack_ != nullptr ? pack_->transfer() : 0;
    return total == 0 ? 0 : static_cast<int>(std::min<std::uint64_t>(received_ * 100 / total, 100));
}

InstallResult Download::result() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return result_;
}

}  // namespace sh::quick_setup
