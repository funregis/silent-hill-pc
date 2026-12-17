// SPDX-License-Identifier: GPL-3.0-or-later

#include "formats/common/parallel.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

namespace sh {

namespace {

// More threads than this wait for memory, not for the processor.
constexpr unsigned kMaxHelpers = 7;
// How long a helper looks for the next loop before it sleeps. A frame runs dozens of loops close together, each
// shorter than it takes to wake a thread.
constexpr std::chrono::microseconds kAwake{150};

void relax() {
#if defined(__x86_64__) || defined(__i386__)
    _mm_pause();
#else
    std::this_thread::yield();
#endif
}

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
        // The gate is closed and empty here, so nobody reads these.
        body_ = body;
        context_ = context;
        total_ = count;
        grain_ = grain;
        next_.store(0, std::memory_order_relaxed);
        gate_.store(0, std::memory_order_release);
        turn_.fetch_add(1, std::memory_order_seq_cst);
        if (sleeping_.load(std::memory_order_seq_cst) > 0) {
            { std::lock_guard<std::mutex> lock(sleep_); }  // a helper about to sleep has either seen the turn or waits
            wake_.notify_all();
        }
        take();
        // A helper that comes later finds the gate closed, so only those at work are waited for.
        gate_.fetch_or(kClosed, std::memory_order_acq_rel);
        for (unsigned tries = 0; gate_.load(std::memory_order_acquire) != kClosed; ++tries) {
            if (tries < 4096) {
                relax();
            } else {
                std::this_thread::yield();
            }
        }
    }

private:
    static constexpr std::uint32_t kClosed = 0x80000000u;

    void take() {
        for (;;) {
            const std::size_t begin = next_.fetch_add(grain_, std::memory_order_relaxed);
            if (begin >= total_) return;
            body_(context_, begin, std::min(begin + grain_, total_));
        }
    }

    bool enter() {
        std::uint32_t inside = gate_.load(std::memory_order_acquire);
        while ((inside & kClosed) == 0) {
            if (gate_.compare_exchange_weak(inside, inside + 1, std::memory_order_acquire)) return true;
        }
        return false;
    }

    void wait_after(std::uint64_t seen) {
        const auto until = std::chrono::steady_clock::now() + kAwake;
        do {
            for (int i = 0; i < 32; ++i) {
                if (turn_.load(std::memory_order_acquire) != seen) return;
                relax();
            }
        } while (std::chrono::steady_clock::now() < until);
        std::unique_lock<std::mutex> lock(sleep_);
        sleeping_.fetch_add(1, std::memory_order_seq_cst);
        wake_.wait(lock, [&] { return turn_.load(std::memory_order_seq_cst) != seen; });
        sleeping_.fetch_sub(1, std::memory_order_seq_cst);
    }

    void loop() {
        std::uint64_t seen = 0;
        for (;;) {
            wait_after(seen);
            seen = turn_.load(std::memory_order_acquire);
            if (!enter()) continue;
            take();
            gate_.fetch_sub(1, std::memory_order_release);
        }
    }

    std::mutex one_loop_;
    std::mutex sleep_;
    std::condition_variable wake_;
    unsigned count_ = 0;
    std::atomic<std::uint32_t> gate_{kClosed};  // helpers inside the loop, and kClosed once it takes no more
    std::atomic<std::uint64_t> turn_{0};
    std::atomic<unsigned> sleeping_{0};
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
