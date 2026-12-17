// A loop shared by a few threads (formats/common/parallel.h) covers every item once, also when two threads want one at
// the same time, and the shared triangle list of posed meshes (render/scene/scene.h IndexList) copies on a change.

#include "formats/common/parallel.h"
#include "framework/sh_test.h"
#include "render/scene/scene.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

SH_TEST(parallel_ranges_cover_every_item_once) {
    for (const std::size_t count :
         {std::size_t{0}, std::size_t{1}, std::size_t{7}, std::size_t{4096}, std::size_t{100003}}) {
        for (const std::size_t grain : {std::size_t{0}, std::size_t{1}, std::size_t{64}, std::size_t{5000}}) {
            if (grain < 64 && count > 5000) continue;
            std::vector<int> seen(count, 0);
            sh::parallel_ranges(count, grain, [&](std::size_t begin, std::size_t end) {
                for (std::size_t i = begin; i < end; ++i) ++seen[i];
            });
            bool once = true;
            for (int n : seen) once = once && n == 1;
            SH_CHECK(once);
        }
    }
}

SH_TEST(parallel_ranges_from_two_threads) {
    std::atomic<std::uint64_t> sum{0};
    const auto work = [&] {
        for (int round = 0; round < 500; ++round)
            sh::parallel_ranges(1000, 10, [&](std::size_t begin, std::size_t end) {
                std::uint64_t part = 0;
                for (std::size_t i = begin; i < end; ++i) part += i;
                sum += part;
            });
    };
    std::thread other(work);
    work();
    other.join();
    SH_CHECK(sum == std::uint64_t{2} * 500 * 499500);
}

SH_TEST(parallel_gather_joins_in_order) {
    for (const std::size_t count : {std::size_t{0}, std::size_t{9}, std::size_t{10}, std::size_t{12345}}) {
        const std::vector<std::size_t> all = sh::parallel_gather<std::vector<std::size_t>>(
            count, 10,
            [](std::size_t begin, std::size_t end) {
                std::vector<std::size_t> part;
                for (std::size_t i = begin; i < end; ++i) part.push_back(i);
                return part;
            },
            [](std::vector<std::size_t>& to, const std::vector<std::size_t>& part) {
                to.insert(to.end(), part.begin(), part.end());
            });
        bool ordered = all.size() == count;
        for (std::size_t i = 0; ordered && i < count; ++i) ordered = all[i] == i;
        SH_CHECK(ordered);
    }
}

// Far enough apart for the helpers to have gone to sleep in between.
SH_TEST(parallel_ranges_wake_sleeping_helpers) {
    for (int round = 0; round < 20; ++round) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        std::atomic<int> sum{0};
        sh::parallel_ranges(5000, 7, [&](std::size_t begin, std::size_t end) { sum += static_cast<int>(end - begin); });
        SH_CHECK(sum == 5000);
    }
}

SH_TEST(parallel_copy_copies) {
    std::vector<std::uint8_t> from(3 * 1024 * 1024 + 17), to(from.size(), 0);
    for (std::size_t i = 0; i < from.size(); ++i) from[i] = static_cast<std::uint8_t>(i * 31 + (i >> 9));
    sh::parallel_copy(to.data(), from.data(), from.size());
    SH_CHECK(to == from);
}

SH_TEST(prelit_indices_are_shared_until_changed) {
    sh::scene::IndexList a = {0, 1, 2};
    sh::scene::IndexList b = a;
    SH_CHECK(a.data() == b.data());
    b.push_back(3);
    SH_CHECK(a.size() == 3 && b.size() == 4 && b[3] == 3 && a.data() != b.data());
    const sh::scene::IndexList none;
    SH_CHECK(none.empty() && none.begin() == none.end());
}
