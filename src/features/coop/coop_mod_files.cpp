// SPDX-License-Identifier: GPL-3.0-or-later
#include "features/coop/coop_mod_files.h"

#include <algorithm>
#include <cctype>

#include "net/crypto/room_key.h"
#include "net/protocol/mod_files.h"

namespace sh::features::coop {

namespace fs = std::filesystem;
namespace net = sh::net;

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

void hash_file(const fs::path& path, std::vector<char>& buf, net::room::Sha256& a, net::room::Sha256* b) {
    std::ifstream in(path, std::ios::binary);
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize n = in.gcount();
        if (n <= 0) continue;
        const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(buf.data()),
                                                  static_cast<std::size_t>(n));
        a.update(bytes);
        if (b != nullptr) b->update(bytes);
    }
}

}  // namespace

std::vector<TreeFile> tree_files(const fs::path& root, net::Digest* tree, bool hash_each) {
    std::vector<TreeFile> files;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         it != end && !ec; it.increment(ec)) {
        // A hidden folder is a tool's own (the map editor's backups): it is not sent to the partners.
        if (it->is_directory(ec) && it->path().filename().generic_string().starts_with('.')) {
            it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(ec)) continue;
        std::string rel = fs::relative(it->path(), root, ec).generic_string();
        if (ec) continue;
        TreeFile f;
        f.path = std::move(rel);
        f.file = it->path();
        f.size = static_cast<std::uint64_t>(it->file_size(ec));
        files.push_back(std::move(f));
    }
    std::sort(files.begin(), files.end(), [](const TreeFile& a, const TreeFile& b) { return a.path < b.path; });
    if (tree == nullptr && !hash_each) return files;
    net::room::Sha256 whole;
    std::vector<char> buf(1 << 16);
    for (TreeFile& f : files) {
        whole.update(f.path);
        whole.update(std::string_view("\0", 1));
        if (hash_each) {
            net::room::Sha256 own;
            hash_file(f.file, buf, whole, &own);
            f.hash = own.finish();
        } else {
            hash_file(f.file, buf, whole, nullptr);
        }
        whole.update(std::string_view("\0", 1));
    }
    const net::Digest d = whole.finish();
    if (tree != nullptr) *tree = d;
    return files;
}

net::Digest tree_hash(const fs::path& root) {
    net::Digest d{};
    tree_files(root, &d, false);
    return d;
}

fs::path utf8_path(std::string_view text) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}

ModReceiver::ModReceiver() = default;
ModReceiver::~ModReceiver() = default;

Result<void> ModReceiver::start(const fs::path& dir, const net::ModOffer& offer) {
    abort();
    if (!net::valid_mod_id(offer.mod.id)) return Result<void>::fail("the host named a mod '" + offer.mod.id + "'");
    if (offer.files > net::kMaxModFiles || offer.bytes > net::kMaxModDownload) {
        return Result<void>::fail("mod " + offer.mod.id + " is too large");
    }
    dir_ = dir;
    offer_ = offer;
    files_done_ = 0;
    bytes_ = 0;
    received_ = 0;
    names_.clear();
    std::error_code ec;
    fs::remove_all(dir_, ec);
    fs::create_directories(dir_ / utf8_path(offer_.mod.id), ec);
    if (ec) return Result<void>::fail("cannot make " + dir_.string() + ": " + ec.message());
    return Result<void>::ok();
}

Result<void> ModReceiver::begin(const net::BlobBegin& b) {
    using R = Result<void>;
    if (dir_.empty() || open_ || b.kind != net::BlobKind::ModFile) return R::fail("a file came out of turn");
    if (!net::valid_mod_path(b.name) || !names_.insert(lower(b.name)).second) {
        return R::fail("the host named a file '" + b.name + "'");
    }
    if (files_done_ >= offer_.files || b.size > net::kMaxModFileBytes || bytes_ + b.size > offer_.bytes) {
        return R::fail("mod " + offer_.mod.id + " is larger than the host said");
    }
    const fs::path root = dir_ / utf8_path(offer_.mod.id);
    const fs::path target = root / utf8_path(b.name);
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    // Only folders made here lie between the mod's root and the file; a link would lead out of multiplayer/.
    for (fs::path p = target.parent_path(); !ec && p != root && p.has_relative_path(); p = p.parent_path()) {
        if (fs::is_symlink(p, ec)) ec = std::make_error_code(std::errc::not_a_directory);
    }
    if (ec || fs::exists(fs::symlink_status(target, ec))) return R::fail("cannot write " + b.name);
    out_ = std::ofstream(target, std::ios::binary | std::ios::trunc);
    if (!out_) return R::fail("cannot write " + b.name);
    open_ = true;
    blob_ = b.id;
    size_ = b.size;
    written_ = 0;
    expect_ = b.hash;
    bytes_ += b.size;
    sha_ = std::make_unique<net::room::Sha256>();
    return size_ == 0 ? finish_file() : R::ok();
}

Result<void> ModReceiver::chunk(const net::BlobChunk& c) {
    if (!open_ || c.id != blob_ || c.offset != written_ || c.bytes.empty() || c.bytes.size() > size_ - written_) {
        return Result<void>::fail("a piece of a file came out of order");
    }
    out_.write(reinterpret_cast<const char*>(c.bytes.data()), static_cast<std::streamsize>(c.bytes.size()));
    sha_->update(c.bytes);
    written_ += static_cast<std::uint32_t>(c.bytes.size());
    received_ += c.bytes.size();
    return written_ == size_ ? finish_file() : Result<void>::ok();
}

Result<void> ModReceiver::finish_file() {
    out_.close();
    open_ = false;
    const bool ok = !out_.fail();
    const net::Digest got = sha_->finish();
    sha_.reset();
    if (!ok) return Result<void>::fail("cannot write a file of " + offer_.mod.id);
    if (!net::room::same(got, expect_)) {
        return Result<void>::fail("a file of " + offer_.mod.id + " does not match its hash");
    }
    ++files_done_;
    return Result<void>::ok();
}

Result<void> ModReceiver::verify() const {
    if (!complete()) return Result<void>::fail("mod " + offer_.mod.id + " is not complete");
    net::Digest tree{};
    const std::vector<TreeFile> files = tree_files(dir_ / utf8_path(offer_.mod.id), &tree, false);
    if (files.size() != offer_.files || tree != offer_.mod.hash) {
        return Result<void>::fail("mod " + offer_.mod.id + " does not match the host's hash");
    }
    return Result<void>::ok();
}

void ModReceiver::abort() {
    if (open_) out_.close();
    open_ = false;
    sha_.reset();
    if (!dir_.empty()) {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }
    dir_.clear();
}

}  // namespace sh::features::coop
