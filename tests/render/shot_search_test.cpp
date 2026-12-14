// Where a stopped shot looks for its drawn surface (render/decals/shot_search.h).

#include "framework/sh_test.h"
#include "render/decals/shot_search.h"

#include <optional>
#include <vector>

namespace {

namespace r = sh::render;

// The nearest of `walls` (distances along the shot) within a stretch, as the scene's query answers.
std::optional<double> marked(double flight, const std::vector<double>& walls) {
    return r::stopped_shot_surface(flight, [&](double from, double to) {
        std::optional<double> best;
        for (double w : walls) {
            if (w >= from && w <= to && (!best || w < *best)) best = w;
        }
        return best;
    });
}

constexpr double kMetre = 256.0;

}  // namespace

// A mod's collision line around the walkable part of a room stands in front of the furniture, metres off the wall
// that is drawn: the shot it stops in the air marks that wall.
SH_TEST(shot_search_follows_a_shot_behind_a_collision_line_that_nothing_is_drawn_at) {
    const double flight = 1.79 * kMetre;
    const std::optional<double> wall = marked(flight, {flight + 3.37 * kMetre});
    SH_CHECK(wall.has_value());
    SH_CHECK(*wall == flight + 3.37 * kMetre);
    // The first thing behind the line, not the farthest.
    SH_CHECK(marked(flight, {flight + 5.0 * kMetre, flight + 2.0 * kMetre}) == flight + 2.0 * kMetre);
    SH_CHECK(!marked(flight, {flight + r::kShotSearchPast + r::kShotSearchBeyond + 1.0}).has_value());
}

SH_TEST(shot_search_prefers_the_surface_at_the_stop_then_the_one_flown_through) {
    const double flight = 4.0 * kMetre;
    // At the stop, though something is drawn on the way and behind.
    SH_CHECK(marked(flight, {1.0 * kMetre, flight + 0.2 * kMetre, flight + 3.0 * kMetre}) == flight + 0.2 * kMetre);
    SH_CHECK(marked(flight, {flight - 0.4 * kMetre, flight + 3.0 * kMetre}) == flight - 0.4 * kMetre);
    // A wall line laid behind its model: the model, before what stands behind the line.
    SH_CHECK(marked(flight, {1.0 * kMetre, flight + 3.0 * kMetre}) == 1.0 * kMetre);
    // The hand and what it holds are not a surface.
    SH_CHECK(!marked(flight, {r::kShotMuzzle - 1.0}).has_value());
}

SH_TEST(shot_search_stretches_cover_the_shot_once) {
    for (const double flight : {0.0, 0.2 * kMetre, 0.6 * kMetre, 12.0 * kMetre}) {
        const auto s = r::stopped_shot_stretches(flight);
        SH_CHECK(s[0].from >= 0.0 && s[0].to == flight + r::kShotSearchPast);
        SH_CHECK(s[1].to == s[0].from);
        SH_CHECK(s[2].from == s[0].to && s[2].to == s[2].from + r::kShotSearchBeyond);
    }
    // Too short a flight has nothing before its stop.
    const auto close = r::stopped_shot_stretches(0.3 * kMetre);
    SH_CHECK(close[1].from >= close[1].to);
}
