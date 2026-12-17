// SPDX-License-Identifier: GPL-3.0-or-later
//
// One loop shared by a few threads: the vertices of detailed models are posed, blended and copied every frame, which
// is more than one core does in time. The loop's body must give the same result in any order and on any thread.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <vector>

namespace sh {

namespace detail {
using RangeBody = void (*)(void* context, std::size_t begin, std::size_t end);
void run_ranges(std::size_t count, std::size_t grain, RangeBody body, void* context);
}  // namespace detail

// Calls body(begin, end) for ranges that together cover 0 .. count - 1 once, and returns when all are done. Up to
// `grain` items, or while another thread is inside such a loop, everything runs right here. `body` must not throw
// and must not start such a loop itself.
template <typename Body>
void parallel_ranges(std::size_t count, std::size_t grain, Body&& body) {
    using Plain = std::remove_reference_t<Body>;
    detail::run_ranges(
        count, grain,
        [](void* context, std::size_t begin, std::size_t end) { (*static_cast<Plain*>(context))(begin, end); },
        const_cast<void*>(static_cast<const void*>(std::addressof(body))));
}

// The same loop with a result: `part(begin, end)` gives the one of a block of `grain` items, `join(all, one)` adds
// them in order, so the answer does not depend on which thread did what.
template <typename Value, typename Part, typename Join>
Value parallel_gather(std::size_t count, std::size_t grain, Part&& part, Join&& join) {
    if (count <= grain) return part(std::size_t{0}, count);
    const std::size_t blocks = (count + grain - 1) / grain;
    std::vector<Value> results(blocks);
    parallel_ranges(blocks, 1, [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) results[i] = part(i * grain, std::min((i + 1) * grain, count));
    });
    for (std::size_t i = 1; i < blocks; ++i) join(results[0], results[i]);
    return results[0];
}

// memcpy of two blocks that do not overlap.
void parallel_copy(void* to, const void* from, std::size_t bytes);

}  // namespace sh
