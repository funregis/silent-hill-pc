// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// Collision made of a model's faces (engine/devtools/collision_from_mesh.h): floors, a flight of steps as a ramp,
// walls, and what is left out.

#include "engine/devtools/collision_from_mesh.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "framework/sh_test.h"

namespace cg = sh::devtools::collision_gen;

namespace {

struct Scene {
    std::vector<cg::Vec3> points;
    std::vector<std::array<int, 3>> triangles;
    // A face of four corners, each with points of its own, as a converted model has them.
    void quad(const cg::Vec3& a, const cg::Vec3& b, const cg::Vec3& c, const cg::Vec3& d) {
        const int n = static_cast<int>(points.size());
        points.insert(points.end(), {a, b, c, d});
        triangles.push_back({n, n + 1, n + 2});
        triangles.push_back({n, n + 2, n + 3});
    }
    void level(double x0, double z0, double x1, double z1, double y) {
        quad({x0, y, z0}, {x1, y, z0}, {x1, y, z1}, {x0, y, z1});
    }
    // An upright face over the line a-b, from the height `foot` up to `top`.
    void upright(double ax, double az, double bx, double bz, double foot, double top) {
        quad({ax, foot, az}, {bx, foot, bz}, {bx, top, bz}, {ax, top, az});
    }
};

// A yard with a flight of five steps to a landing, a wall, a column, a table and a ceiling. Up is -y.
Scene yard() {
    Scene s;
    s.level(0, 0, 10, 10, 0.0);
    for (int i = 1; i <= 5; ++i) {
        const double x = 2.0 + (i - 1) * 0.3;
        s.level(x, 4, x + 0.3, 5, -0.2 * i);
        s.upright(x, 4, x, 5, -0.2 * (i - 1), -0.2 * i);
    }
    s.upright(3.5, 4, 3.5, 5, -1.0, -1.2);
    s.level(3.5, 4, 5.5, 5, -1.2);
    s.level(3.5, 4, 5.5, 5, -1.1);  // the underside of the landing's slab
    s.upright(3.5, 4, 5.5, 4, 0.0, -1.2);
    s.upright(5.5, 4, 5.5, 5, 0.0, -1.2);
    s.upright(5.5, 5, 3.5, 5, 0.0, -1.2);
    s.upright(8, 1, 8, 9, 0.0, -3.0);
    s.upright(6.0, 2.0, 6.3, 2.0, 0.0, -3.0);
    s.upright(6.3, 2.0, 6.3, 2.3, 0.0, -3.0);
    s.upright(6.3, 2.3, 6.0, 2.3, 0.0, -3.0);
    s.upright(6.0, 2.3, 6.0, 2.0, 0.0, -3.0);
    s.level(1, 8, 2, 9, -0.8);
    s.level(0, 0, 10, 10, -3.2);
    return s;
}

bool near(double a, double b, double eps = 0.011) { return std::abs(a - b) < eps; }

}  // namespace

SH_TEST(collision_from_mesh_reads_a_yard_with_stairs) {
    const Scene s = yard();
    const cg::Generated g = cg::collision_from_triangles(s.points, s.triangles, cg::Options{});
    SH_CHECK(g.covered == 1);      // the slab's underside
    SH_CHECK(g.unreachable == 2);  // the table and the ceiling
    int level = 0, stairs = 0;
    for (const cg::Floor& f : g.floors) {
        SH_CHECK(f.outline.size() == 4 && f.edges.size() == 4);
        if (f.kind == cg::FloorKind::Stairs) {
            ++stairs;
            SH_CHECK(f.steps == 6);  // five treads between the yard and the landing: six risers
            double lo = 1e9, hi = -1e9, x0 = 1e9, x1 = -1e9;
            int drops = 0;
            for (std::size_t i = 0; i < 4; ++i) {
                lo = std::min(lo, f.outline[i][1]), hi = std::max(hi, f.outline[i][1]);
                x0 = std::min(x0, f.outline[i][0]), x1 = std::max(x1, f.outline[i][0]);
                const cg::Vec3& to = f.outline[(i + 1) % 4];
                // Its sides, which run up the flight, are the drops.
                if (f.edges[i] == 1) {
                    ++drops;
                    SH_CHECK(std::abs(to[0] - f.outline[i][0]) > 1.0);
                }
            }
            SH_CHECK(drops == 2);
            // Level with the yard at its foot and with the landing at its head, on the landing's edge.
            SH_CHECK(near(hi, 0.0, 1e-6) && near(lo, -1.2, 1e-6) && near(x0, 2.0, 1e-6) && near(x1, 3.5, 1e-6));
        } else if (f.kind == cg::FloorKind::Level) {
            ++level;
            if (near(f.outline[0][1], -1.2)) {
                // The landing: a drop on its three free edges, a step where the flight comes up.
                int drops = 0;
                for (std::size_t i = 0; i < 4; ++i) {
                    const bool head = near(f.outline[i][0], 3.5) && near(f.outline[(i + 1) % 4][0], 3.5);
                    SH_CHECK(f.edges[i] == (head ? 0 : 1));
                    drops += f.edges[i];
                }
                SH_CHECK(drops == 3);
            } else {
                SH_CHECK(near(f.outline[0][1], 0.0));
                for (const int e : f.edges) SH_CHECK(e == 0);
            }
        }
    }
    SH_CHECK(level == 2 && stairs == 1);
    // The wall, the column (a closed line) and the landing's three faces as one line; no riser among them.
    SH_CHECK(g.walls.size() == 3);
    int closed = 0;
    for (const cg::Wall& w : g.walls) {
        if (w.closed) {
            ++closed;
            SH_CHECK(w.line.size() == 5 && near(w.top, -2.99));
        } else if (w.line.size() == 2) {
            SH_CHECK(near(w.line[0][0], 8.0) && near(w.line[1][0], 8.0) && near(w.top, -2.99));
            SH_CHECK(near(std::abs(w.line[0][1] - w.line[1][1]), 8.0));
        } else {
            SH_CHECK(w.line.size() == 4 && near(w.top, -1.19));
        }
    }
    SH_CHECK(closed == 1);
}

SH_TEST(collision_from_mesh_follows_its_options) {
    const Scene s = yard();
    cg::Options o;
    o.stairs = false;
    o.walls = false;
    o.unreachable = true;
    const cg::Generated g = cg::collision_from_triangles(s.points, s.triangles, o);
    // Every tread a floor of its own, the table and the ceiling kept.
    SH_CHECK(g.walls.empty() && g.unreachable == 0);
    SH_CHECK(g.floors.size() == 2 + 5 + 2);
    o = cg::Options{};
    o.floors = false;
    o.drop_edges = false;
    const cg::Generated ramps = cg::collision_from_triangles(s.points, s.triangles, o);
    SH_CHECK(ramps.floors.size() == 1 && ramps.floors[0].kind == cg::FloorKind::Stairs);
    for (const int e : ramps.floors[0].edges) SH_CHECK(e == 0);
    SH_CHECK(ramps.walls.size() == 3);
}

SH_TEST(collision_from_mesh_joins_faces_that_meet_in_the_middle_of_an_edge) {
    // Three faces of one floor: the two small ones end in the middle of the large one's edge. A sloped floor
    // beside it is a ramp whose sides are drops.
    Scene s;
    s.level(0, 0, 4, 2, 0.0);
    s.level(0, 2, 2, 4, 0.0);
    s.level(2, 2, 4, 4, 0.0);
    s.quad({4, 0, 0}, {8, -1.6, 0}, {8, -1.6, 4}, {4, 0, 4});
    // A door: two pieces of a wall and the piece over the opening, which is no wall.
    s.upright(0, 4, 1, 4, 0.0, -2.5);
    s.upright(2, 4, 4, 4, 0.0, -2.5);
    s.upright(1, 4, 2, 4, -2.0, -2.5);
    const cg::Generated g = cg::collision_from_triangles(s.points, s.triangles, cg::Options{});
    SH_CHECK(g.floors.size() == 2);
    for (const cg::Floor& f : g.floors) {
        SH_CHECK(f.outline.size() == 4);
        if (f.kind == cg::FloorKind::Ramp) {
            for (std::size_t i = 0; i < 4; ++i)
                SH_CHECK(f.edges[i] == (std::abs(f.outline[(i + 1) % 4][0] - f.outline[i][0]) > 1.0 ? 1 : 0));
        } else {
            SH_CHECK(f.kind == cg::FloorKind::Level);
        }
    }
    SH_CHECK(g.walls.size() == 2);
    for (const cg::Wall& w : g.walls) {
        SH_CHECK(w.line.size() == 2 && near(w.line[0][1], 4.0));
        const double a = std::min(w.line[0][0], w.line[1][0]), b = std::max(w.line[0][0], w.line[1][0]);
        SH_CHECK((near(a, 0.0) && near(b, 1.0)) || (near(a, 2.0) && near(b, 4.0)));
    }
}

SH_TEST(collision_from_mesh_takes_uneven_ground_as_one_floor) {
    // Two faces of a lawn, the second a centimetre off level at its far side: one floor within a tolerance of two
    // centimetres, its corners at their own heights; two floors when the tolerance is finer than the bump.
    Scene s;
    s.level(0, 0, 4, 4, 0.0);
    s.quad({4, 0, 0}, {8, -0.01, 0}, {8, -0.01, 4}, {4, 0, 4});
    cg::Options o;
    const cg::Generated one = cg::collision_from_triangles(s.points, s.triangles, o);
    SH_CHECK(one.floors.size() == 1 && one.floors[0].kind == cg::FloorKind::Level);
    double low = 0.0, far = 0.0;
    for (const cg::Vec3& p : one.floors[0].outline) low = std::min(low, p[1]), far = std::max(far, p[0]);
    SH_CHECK(near(low, -0.01, 1e-6) && near(far, 8.0, 1e-6));
    for (const int e : one.floors[0].edges) SH_CHECK(e == 0);
    o.tolerance = 0.003;
    SH_CHECK(cg::collision_from_triangles(s.points, s.triangles, o).floors.size() == 2);
}

SH_TEST(collision_from_mesh_ends_a_flight_on_its_top_tread) {
    // Four steps that stand alone (the ground is another model's, nothing is higher behind the last one): the top
    // tread is the floor the ramp comes up to, and the first riser is taken to be like the others.
    Scene s;
    for (int i = 1; i <= 4; ++i) {
        const double x = (i - 1) * 0.3;
        s.level(x, 0, x + 0.3, 1, -0.2 * i);
        s.upright(x, 0, x, 1, -0.2 * (i - 1), -0.2 * i);
    }
    const cg::Generated g = cg::collision_from_triangles(s.points, s.triangles, cg::Options{});
    SH_CHECK(g.floors.size() == 2);
    for (const cg::Floor& f : g.floors) {
        double lo = 1e9, hi = -1e9, x0 = 1e9, x1 = -1e9;
        for (const cg::Vec3& p : f.outline) {
            lo = std::min(lo, p[1]), hi = std::max(hi, p[1]);
            x0 = std::min(x0, p[0]), x1 = std::max(x1, p[0]);
        }
        if (f.kind == cg::FloorKind::Stairs) {
            SH_CHECK(f.steps == 4);
            SH_CHECK(near(hi, 0.0, 1e-6) && near(lo, -0.8, 1e-6) && near(x0, 0.0, 1e-6) && near(x1, 0.9, 1e-6));
        } else {
            SH_CHECK(f.kind == cg::FloorKind::Level);
            SH_CHECK(near(lo, -0.8, 1e-6) && near(hi, -0.8, 1e-6) && near(x0, 0.9, 1e-6) && near(x1, 1.2, 1e-6));
        }
    }
}

SH_TEST(collision_from_mesh_joins_a_sloped_ramp_to_its_floors) {
    Scene s;
    s.level(0, 0, 4, 2, 0.0);
    s.quad({4, 0.0, 0}, {6, -1.0, 0}, {6, -1.0, 2}, {4, 0.0, 2});
    s.level(6, 0, 10, 2, -1.0);
    const cg::Generated g = cg::collision_from_triangles(s.points, s.triangles, cg::Options{});
    SH_CHECK(g.floors.size() == 3);
    int ramps = 0;
    for (const cg::Floor& f : g.floors) {
        if (f.kind != cg::FloorKind::Ramp) continue;
        ++ramps;
        SH_CHECK(f.outline.size() == 4);
        // Its ends are the edges of the two floors, at their heights.
        for (const cg::Vec3& p : f.outline)
            SH_CHECK((near(p[0], 4.0, 1e-6) && near(p[1], 0.0, 1e-6)) ||
                     (near(p[0], 6.0, 1e-6) && near(p[1], -1.0, 1e-6)));
    }
    SH_CHECK(ramps == 1);
}
