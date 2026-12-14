// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
#pragma once
// Collision made of a drawn model's faces, for a mod's map (mod_collision.json): the game's collision is not its
// picture but a few floors with outlines and lines of walls, so the faces are read as a walker meets them. Faces one
// can stand on become floors (one outline per flat piece), a flight of steps becomes one ramp, and what stands more
// than a step high beside a floor becomes a wall, found by cutting the model level at that height.

#include <array>
#include <span>
#include <vector>

namespace sh::devtools::collision_gen {

using Vec3 = std::array<double, 3>;   // metres, the game's axes: y grows downward
using Point = std::array<double, 2>;  // x, z

struct Options {
    double tolerance = 0.05;          // how far a simplified outline or wall line may leave the faces
    double max_slope_degrees = 45.0;  // a steeper face is no ground
    double min_area = 0.05;           // square metres: a smaller flat piece is left out
    // How high a walker steps (the engine's rule): what is lower beside a floor is no wall, a floor that much higher
    // is reached.
    double step = 0.5;
    bool floors = true;  // level floors
    bool ramps = true;   // sloped floors
    bool stairs = true;  // a flight of steps as one ramp (off: every tread stays a level floor)
    bool walls = true;
    bool drop_edges = true;    // the sides of ramps and the free edges of raised floors are "drop" edges
    bool unreachable = false;  // keep the floors no walk from the largest one reaches (roofs, table tops)
    double thin_walls = 0.0;   // of two wall lines side by side nearer than this only the longer stays (0: both)
};

enum class FloorKind { Level, Ramp, Stairs };

struct Floor {
    std::vector<Vec3> outline;  // at most 32 corners
    std::vector<int> edges;     // per corner, the edge to the next: 0 a step, 1 a drop
    FloorKind kind = FloorKind::Level;
    int steps = 0;  // Stairs: the risers it climbs, from the floor at its foot to the floor at its head
};

struct Wall {
    std::vector<Point> line;  // at most 64 points; a closed one ends on its first point
    double top = 0.0;
    bool closed = false;
};

struct Generated {
    std::vector<Floor> floors;
    std::vector<Wall> walls;
    int tiny = 0;         // flat pieces under the least area and wall lines shorter than the tolerance
    int covered = 0;      // flat pieces with another right over them (the underside of a slab)
    int unreachable = 0;  // flat pieces no walk reaches
};

// `triangles` number `points`; either winding (a face is ground when nothing lies close over it).
Generated collision_from_triangles(std::span<const Vec3> points, std::span<const std::array<int, 3>> triangles,
                                   const Options& options);

}  // namespace sh::devtools::collision_gen
