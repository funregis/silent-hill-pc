// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Where the drawn surface of a shot is looked for when the collision stopped it (pc_decals.h). Distances along the
// shot from the hand, in scene units (256 per metre).

#include <algorithm>
#include <array>
#include <optional>

namespace sh::render {

// Around the collision's hit point: collision shapes are simpler than the walls they stand for.
inline constexpr double kShotSearchBefore = 128.0;
inline constexpr double kShotSearchPast = 256.0;
// Past the hand and what it holds, which are drawn things too.
inline constexpr double kShotMuzzle = 102.0;
// A collision line may stand well off what is drawn (a mod's line around the walkable part of a room, in front of
// the furniture): the shot is followed this far behind it.
inline constexpr double kShotSearchBeyond = 2048.0;

struct ShotStretch {
    double from = 0.0, to = 0.0;
};

// The stretches of a shot that flew `flight` before the collision stopped it, in the order they are searched: around
// the stop, then what it flew before, then behind the stop. Empty stretches have from >= to.
inline std::array<ShotStretch, 3> stopped_shot_stretches(double flight) {
    const double near = std::max(flight - kShotSearchBefore, 0.0);
    const double far = flight + kShotSearchPast;
    return {ShotStretch{near, far}, ShotStretch{kShotMuzzle, near}, ShotStretch{far, far + kShotSearchBeyond}};
}

// The first surface `on_stretch(from, to)` finds along those stretches; it returns an optional.
template <class Query>
auto stopped_shot_surface(double flight, Query&& on_stretch) -> decltype(on_stretch(0.0, 0.0)) {
    for (const ShotStretch& s : stopped_shot_stretches(flight)) {
        if (s.from >= s.to) continue;
        if (auto found = on_stretch(s.from, s.to)) return found;
    }
    return std::nullopt;
}

}  // namespace sh::render
