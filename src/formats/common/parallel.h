// SPDX-License-Identifier: GPL-3.0-or-later
//
// One loop shared by a few threads: the vertices of detailed models are posed, blended and copied every frame, which
// is more than one core does in time. The loop's body must give the same result in any order and on any thread.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>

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

// memcpy of two blocks that do not overlap.
void parallel_copy(void* to, const void* from, std::size_t bytes);

}  // namespace sh
