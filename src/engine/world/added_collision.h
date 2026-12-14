#pragma once

// Collision a mod adds to a map where the area has none (maps/<map>/mod_collision.json): flat floors and walls,
// built into cells of the same kind the area's own collision is, one per 40 m map cell they reach (or several
// smaller ones where a map cell is crowded), so that every world query (movement, ground, rays) walks them like the
// map's cells.

#include "engine/world/cell_collision.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace sh::world {

// A floor: a rectangle (Q12, x0 < x1, z0 < z1) at height y (Q12, y down) with a footstep material. With a slope
// (Q12: height per unit along x and along z) y is its height at the corner (x0, z0), and it is a ramp that gives
// ground inside its rectangle only: stairs.
struct AddedFloor {
    std::int32_t x0 = 0, z0 = 0, x1 = 0, z1 = 0;
    std::int32_t y = 0;
    std::uint8_t ground = 0;
    std::int32_t slope_x = 0, slope_z = 0;
    // A floor of any outline instead of the rectangle: its corners in order (x, y, z, Q12), each with its own
    // height. It gives ground inside the outline only. `edges[i]` is what the edge from corner i to the next is for
    // a walker: 0 nothing (he steps over it both ways), 1 a drop (he walks off it and cannot come back up), 2 closed.
    std::vector<std::array<std::int32_t, 3>> outline;
    std::vector<std::uint8_t> edges;
};

// The triangles (corner numbers) an outline is cut into; empty when it has no area. Any simple outline, hollow
// corners included, in either turning order.
std::vector<std::array<int, 3>> triangles_of_outline(std::span<const std::array<std::int32_t, 3>> outline);

// A wall: a line of points (Q12) that blocks from both sides up to `top` (Q12, y down).
struct AddedWall {
    std::vector<std::array<std::int32_t, 2>> line;
    std::int32_t top = 0;
};

// A sprite group of the cell's kind (CellCollision::Glow): a tree's leaves (kind 0) or a bush (kind 1) at a point
// (Q12, y down).
struct AddedGlow {
    std::int32_t x = 0, y = 0, z = 0;
    std::int16_t kind = 0;
};

// A built cell with its own visit ledger (the queries stamp it as they stamp the map's cells).
struct AddedCell {
    CellCollision cell;
    std::int32_t origin_x = 0;  // Q.8, the corner of the map cell
    std::int32_t origin_z = 0;
    std::uint8_t pass = 0;
    std::array<std::uint8_t, 256> marks{};
};

// Builds the cells. A cell holds at most 127 walls and 255 floors: a map cell with more is cut into four smaller
// cells (down to 5 m squares), each with what reaches it. Only what does not fit the smallest is left out, and said in
// `problems`.
std::vector<AddedCell> build_added_cells(std::span<const AddedFloor> floors, std::span<const AddedWall> walls,
                                         std::vector<std::string>& problems, std::span<const AddedGlow> glows = {});

}  // namespace sh::world
