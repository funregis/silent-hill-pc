// SPDX-License-Identifier: GPL-3.0-or-later

#include "formats/common/parallel.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

namespace sh {

namespace {

// More threads than this wait for memory, not for the processor.
constexpr unsigned kMaxHelpers = 7;

class Helpers {
public:
    Helpers() {
        const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
        count_ = std::min(kMaxHelpers, cores / 2);
        for (unsigned i = 0; i < count_; ++i) std::thread([this] { loop(); }).detach();
    }

    void run(std::size_t count, std::size_t grain, detail::RangeBody body, void* context) {
        std::unique_lock<std::mutex> alone(one_loop_, std::try_to_lock);
        if (count_ == 0 || !alone.owns_lock()) {
            body(context, 0, count);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            body_ = body;
            context_ = context;
            total_ = count;
            grain_ = grain;
            next_.store(0, std::memory_order_relaxed);
            open_ = true;
            ++turn_;
        }
        wake_.notify_all();
        take();
        // A helper that has not woken yet finds the loop closed, so nobody waits for it.
        std::unique_lock<std::mutex> lock(mutex_);
        open_ = false;
        done_.wait(lock, [this] { return inside_ == 0; });
    }

private:
    void take() {
        for (;;) {
            const std::size_t begin = next_.fetch_add(grain_, std::memory_order_relaxed);
            if (begin >= total_) return;
            body_(context_, begin, std::min(begin + grain_, total_));
        }
    }

    void loop() {
        std::uint64_t seen = 0;
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            wake_.wait(lock, [&] { return turn_ != seen; });
            seen = turn_;
            if (!open_) continue;
            ++inside_;
            lock.unlock();
            take();
            lock.lock();
            if (--inside_ == 0) done_.notify_one();
        }
    }

    std::mutex one_loop_;
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    unsigned count_ = 0;
    unsigned inside_ = 0;
    bool open_ = false;
    std::uint64_t turn_ = 0;
    detail::RangeBody body_ = nullptr;
    void* context_ = nullptr;
    std::size_t total_ = 0;
    std::size_t grain_ = 1;
    std::atomic<std::size_t> next_{0};
};

Helpers& helpers() {
    static Helpers* h = new Helpers;  // never destroyed: its threads wait on it until the process ends
    return *h;
}

}  // namespace

namespace detail {

void run_ranges(std::size_t count, std::size_t grain, RangeBody body, void* context) {
    if (count == 0) return;
    grain = std::max<std::size_t>(grain, 1);
    if (count <= grain) {
        body(context, 0, count);
        return;
    }
    helpers().run(count, grain, body, context);
}

}  // namespace detail

void parallel_copy(void* to, const void* from, std::size_t bytes) {
    constexpr std::size_t kBlock = 256 * 1024;
    parallel_ranges(bytes, kBlock, [&](std::size_t begin, std::size_t end) {
        std::memcpy(static_cast<std::byte*>(to) + begin, static_cast<const std::byte*>(from) + begin, end - begin);
    });
}

}  // namespace sh
