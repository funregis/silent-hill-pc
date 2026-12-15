// SPDX-License-Identifier: GPL-3.0-or-later

#include "framework/sh_test.h"

#include "engine/world/added_collision.h"
#include "engine/world/ground_query.h"
#include "engine/world/move_query.h"
#include "engine/world/ray_query.h"
#include "formats/convert/mapdata/mapdata.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

namespace w = sh::world;

namespace {

w::ActiveCell active(w::AddedCell& a) {
    return w::ActiveCell{w::PlacedCell{&a.cell, a.origin_x, a.origin_z}, w::VisitLedger{&a.pass, a.marks}};
}

constexpr std::int32_t m(double metres) { return static_cast<std::int32_t>(metres * 4096.0); }

}  // namespace

SH_TEST(added_collision_floor_and_wall) {
    // A floor 10 x 6 m half a metre up, across the line between two map cells (x = -40), and a wall across it.
    const std::vector<w::AddedFloor> floors{{m(-45), m(-262), m(-35), m(-256), m(-0.5), 3}};
    const std::vector<w::AddedWall> walls{{{{m(-38), m(-263)}, {m(-38), m(-255)}}, m(-2.5)}};
    std::vector<std::string> problems;
    std::vector<w::AddedCell> cells = w::build_added_cells(floors, walls, problems);
    SH_CHECK(problems.empty());
    SH_CHECK(cells.size() == 2);
    SH_CHECK(cells[0].origin_x == -80 * 256 && cells[0].origin_z == -280 * 256);
    SH_CHECK(cells[1].origin_x == -40 * 256);

    // The ground on both sides of the cell line is the floor; off it there is none.
    w::AddedCell& west = cells[0];
    const w::PlacedCell placed{&west.cell, west.origin_x, west.origin_z};
    w::GroundSample g = w::sample_ground(&placed, w::VisitLedger{&west.pass, west.marks}, m(-42), m(-259), 1);
    SH_CHECK(g.height == m(-0.5) && g.ground_type == 3);
    g = w::sample_ground(&placed, w::VisitLedger{&west.pass, west.marks}, m(-50), m(-259), 1);
    SH_CHECK(g.height == m(8));  // "no ground"

    // Walking east into the wall stops at it; walking away is free.
    const std::vector<w::ActiveCell> active_cells{active(cells[0]), active(cells[1])};
    w::MoveCylinder cyl;
    cyl.position = w::Vec3{m(-37), m(-0.5), m(-259)};
    cyl.bottom = 0;
    cyl.top = -6000;
    cyl.radius = m(0.3);
    cyl.collision_state = 1;
    const w::MoveOptions options;
    w::MoveResult r = w::move_cylinder(cyl, w::Vec3{m(-1.5), 0, 0}, active_cells, {}, {}, {}, 0xFFFF, options);
    SH_CHECK(r.offset.x > m(-1.0));
    SH_CHECK(r.ground_height == m(-0.5));
    r = w::move_cylinder(cyl, w::Vec3{m(1.0), 0, 0}, active_cells, {}, {}, {}, 0xFFFF, options);
    SH_CHECK(r.offset.x == m(1.0));
}

SH_TEST(added_collision_sloped_floor_is_a_ramp_inside_its_rectangle) {
    // A ramp 3.5 m long rising half a metre per metre along x from a flat floor; its end stands inside a 1 m square.
    const std::vector<w::AddedFloor> floors{{m(2), m(-262), m(6), m(-258), 0, 0},
                                            {m(6), m(-262), m(9.5), m(-258), 0, 2, m(-0.5), 0}};
    std::vector<std::string> problems;
    std::vector<w::AddedCell> cells = w::build_added_cells(floors, {}, problems);
    SH_CHECK(problems.empty() && cells.size() == 1);
    w::AddedCell& c = cells[0];
    const w::PlacedCell placed{&c.cell, c.origin_x, c.origin_z};
    const auto height = [&](double x, double z) {
        return w::sample_ground(&placed, w::VisitLedger{&c.pass, c.marks}, m(x), m(z), 1).height;
    };
    const auto near = [](std::int32_t a, std::int32_t b) { return a - b < 16 && b - a < 16; };
    SH_CHECK(height(4, -260) == 0);
    SH_CHECK(near(height(7, -260), m(-0.5)));
    SH_CHECK(near(height(9.25, -259), m(-1.625)));
    // Past its end and beside it the ramp gives no ground, although it shares the square.
    SH_CHECK(height(9.75, -260) == m(8));
    SH_CHECK(height(7, -257.5) == m(8));

    // A walk up the ramp ends on it, higher: the ground is that of the floor the step starts on.
    const std::vector<w::ActiveCell> active_cells{active(c)};
    w::MoveCylinder cyl;
    cyl.position = w::Vec3{m(7), m(-0.5), m(-260)};
    cyl.bottom = 0;
    cyl.top = -6000;
    cyl.radius = m(0.3);
    cyl.collision_state = 1;
    const w::MoveResult r = w::move_cylinder(cyl, w::Vec3{m(1.0), 0, 0}, active_cells, {}, {}, {}, 0xFFFF, {});
    SH_CHECK(r.offset.x > m(0.5));
    SH_CHECK(near(r.ground_height, m(-0.5) - r.offset.x / 2));
}

SH_TEST(added_collision_walls_stop_rays_from_both_sides) {
    // A wall of a mod has no floor on either side; a solid ray (the camera's, a shot) stops at it from both sides,
    // at a height under its top, and passes over it.
    const std::vector<w::AddedWall> walls{{{{m(10), m(-262)}, {m(10), m(-256)}}, m(-2.5)}};
    std::vector<std::string> problems;
    std::vector<w::AddedCell> cells = w::build_added_cells({}, walls, problems);
    SH_CHECK(problems.empty() && cells.size() == 1 && cells[0].cell.solid_walls);
    const w::ActiveCell rc = active(cells[0]);
    w::RayRequest r;
    r.enabled_groups = 0xFFFF;
    r.from = w::Vec3{m(8), m(-1.5), m(-259)};
    r.offset = w::Vec3{m(4), 0, 0};
    w::RayHit hit = w::trace_ray(r, std::span<const w::RayCell>(&rc, 1), {});
    SH_CHECK(hit.hit && hit.point.x >= m(9.99) && hit.point.x <= m(10.01));
    r.from = w::Vec3{m(12), m(-1.5), m(-259)};
    r.offset = w::Vec3{m(-4), 0, 0};
    hit = w::trace_ray(r, std::span<const w::RayCell>(&rc, 1), {});
    SH_CHECK(hit.hit && hit.point.x >= m(9.99) && hit.point.x <= m(10.01));
    r.from = w::Vec3{m(12), m(-3.0), m(-259)};
    hit = w::trace_ray(r, std::span<const w::RayCell>(&rc, 1), {});
    SH_CHECK(!hit.hit);
}

SH_TEST(added_collision_reads_mod_file) {
    std::vector<std::string> warnings;
    const auto read = sh::convert::mapdata::read_added_solids(
        R"({"solids": [{"id": "m:floor", "floor": [0, 0, 4, 2], "y": -0.25, "ground": 2},
                       {"id": "m:fence", "wall": [[0, 0], [4, 0], [4, 2]], "top": -1.0}]})",
        warnings);
    SH_CHECK(static_cast<bool>(read));
    SH_CHECK(read.value().size() == 2);
    SH_CHECK(read.value()[0].floor && read.value()[0].rect[2] == m(4) && read.value()[0].y == m(-0.25));
    SH_CHECK(!read.value()[1].floor && read.value()[1].line.size() == 3 && read.value()[1].y == m(-1.0));
    // A floor that is no rectangle, and an entry that is both, fail the file.
    SH_CHECK(
        !sh::convert::mapdata::read_added_solids(R"({"solids": [{"id": "m:a", "floor": [4, 0, 0, 2]}]})", warnings));
    SH_CHECK(!sh::convert::mapdata::read_added_solids(
        R"({"solids": [{"id": "m:a", "floor": [0, 0, 1, 1], "wall": [[0, 0], [1, 1]]}]})", warnings));
    // A tree's leaves: a point and a kind 0..1.
    const auto tree = sh::convert::mapdata::read_added_solids(
        R"({"solids": [{"id": "m:tree", "glow": [41, -1.25, -3], "kind": 1}]})", warnings);
    SH_CHECK(tree && tree.value()[0].glow && tree.value()[0].point[0] == m(41) && tree.value()[0].kind == 1);
    SH_CHECK(!sh::convert::mapdata::read_added_solids(R"({"solids": [{"id": "m:a", "glow": [0, 0, 0], "kind": 2}]})",
                                                      warnings));
    // A room's ceiling over a floor, above it; one at or under the floor fails the file.
    const auto room = sh::convert::mapdata::read_added_solids(
        R"({"solids": [{"id": "m:hall", "floor": [0, 0, 4, 2], "ceiling": -2.95}]})", warnings);
    SH_CHECK(room && room.value()[0].has_ceiling && room.value()[0].ceiling == m(-2.95));
    SH_CHECK(!sh::convert::mapdata::read_added_solids(
        R"({"solids": [{"id": "m:a", "floor": [0, 0, 1, 1], "y": -1, "ceiling": 0}]})", warnings));
}

// Glows go into the cell their point is in, at its cell-local place in Q8.
SH_TEST(added_collision_glows_in_their_cell) {
    std::vector<std::string> problems;
    const std::vector<w::AddedGlow> glows = {{m(41), m(-1.25), m(-3), 0}};
    const std::vector<w::AddedCell> cells = w::build_added_cells({}, {}, problems, glows);
    SH_CHECK(cells.size() == 1 && cells[0].origin_x == 40 * 256 && cells[0].origin_z == -40 * 256);
    SH_CHECK(cells[0].cell.glows.size() == 1 && cells[0].cell.glows[0].position.x == 256 &&
             cells[0].cell.glows[0].position.y == -320 && cells[0].cell.glows[0].position.z == 37 * 256);
}

SH_TEST(added_collision_outline_floor_gives_ground_inside_its_outline_only) {
    // An L of six corners, hollow at one, turned 30 degrees is no rectangle of the axes; a ramp of four corners
    // beside it rises 1.5 m over 3 m at an angle.
    w::AddedFloor flat;
    flat.ground = 2;
    flat.outline = {{m(2), m(-1), m(2)}, {m(8), m(-1), m(2)}, {m(8), m(-1), m(5)},
                    {m(5), m(-1), m(5)}, {m(5), m(-1), m(8)}, {m(2), m(-1), m(8)}};
    SH_CHECK(w::triangles_of_outline(flat.outline).size() == 4);
    w::AddedFloor ramp;
    ramp.ground = 1;
    ramp.outline = {{m(20), 0, m(20)}, {m(22), 0, m(19)}, {m(23.5), m(-1.5), m(22)}, {m(21.5), m(-1.5), m(23)}};
    const std::vector<w::AddedFloor> floors{flat, ramp};
    std::vector<std::string> problems;
    std::vector<w::AddedCell> cells = w::build_added_cells(floors, {}, problems);
    SH_CHECK(problems.empty() && cells.size() == 1);
    w::AddedCell& c = cells[0];
    const w::PlacedCell placed{&c.cell, c.origin_x, c.origin_z};
    const auto ground = [&](double x, double z) {
        return w::sample_ground(&placed, w::VisitLedger{&c.pass, c.marks}, m(x), m(z), 1);
    };
    SH_CHECK(ground(3, 3).height == m(-1) && ground(3, 3).ground_type == 2);
    SH_CHECK(ground(7, 4).height == m(-1) && ground(3, 7).height == m(-1));
    // The hollow of the L and the outside have no ground, in the squares the floor shares too.
    SH_CHECK(ground(6.5, 6.5).height == m(8) && ground(5.2, 5.2).height == m(8) && ground(1.5, 3).height == m(8));
    // The same outline told the other way round is the same floor.
    w::AddedFloor back = flat;
    std::reverse(back.outline.begin(), back.outline.end());
    SH_CHECK(w::triangles_of_outline(back.outline).size() == 4);
    // Half way up the ramp, on its middle line, the ground is half its rise; beside the ramp there is none.
    const std::int32_t half = ground(21.75, 21).height;
    SH_CHECK(half > m(-0.80) && half < m(-0.70));
    SH_CHECK(ground(20.2, 21.5).height == m(8));
}

SH_TEST(added_collision_floor_edges_drop_and_close) {
    // A platform 1.5 m up over a ground floor: its east edge is a drop, its south edge is closed, its north open.
    w::AddedFloor low;
    low.outline = {{m(0), 0, m(0)}, {m(20), 0, m(0)}, {m(20), 0, m(20)}, {m(0), 0, m(20)}};
    low.ground = 1;
    w::AddedFloor high;
    high.outline = {{m(4), m(-1.5), m(4)}, {m(10), m(-1.5), m(4)}, {m(10), m(-1.5), m(10)}, {m(4), m(-1.5), m(10)}};
    high.edges = {0, 1, 2, 0};
    high.ground = 1;
    const std::vector<w::AddedFloor> floors{low, high};
    std::vector<std::string> problems;
    std::vector<w::AddedCell> cells = w::build_added_cells(floors, {}, problems);
    SH_CHECK(problems.empty() && cells.size() == 1);
    const std::vector<w::ActiveCell> active_cells{active(cells[0])};
    const auto walk = [&](double x, double y, double z, double dx, double dz) {
        w::MoveCylinder cyl;
        cyl.position = w::Vec3{m(x), m(y), m(z)};
        cyl.bottom = 0;
        cyl.top = -6000;
        cyl.radius = m(0.3);
        cyl.collision_state = 1;
        return w::move_cylinder(cyl, w::Vec3{m(dx), 0, m(dz)}, active_cells, {}, {}, {}, 0xFFFF, {});
    };
    // Off the drop from above: nothing holds him. Back up from below: the edge is a wall.
    SH_CHECK(walk(9.0, -1.5, 7, 2.0, 0).offset.x == m(2.0));
    SH_CHECK(walk(11.0, 0, 7, -2.0, 0).offset.x > m(-1.0));
    // The closed edge holds from both sides.
    SH_CHECK(walk(7, -1.5, 9.0, 0, 2.0).offset.z < m(1.0));
    SH_CHECK(walk(7, 0, 11.0, 0, -2.0).offset.z > m(-1.0));
    // The open edge holds nobody.
    SH_CHECK(walk(7, -1.5, 5.0, 0, -2.0).offset.z == m(-2.0));
    SH_CHECK(walk(7, 0, 3.0, 0, 2.0).offset.z == m(2.0));
}

SH_TEST(added_collision_reads_outline_and_edges) {
    std::vector<std::string> warnings;
    const auto read = sh::convert::mapdata::read_added_solids(
        R"({"solids": [{"id": "m:room", "floor": [0, 0, 1, 1], "ground": 2,
            "outline": [[1, -0.5, 1], [4, -0.5, 2], [3, -1, 5]], "edges": ["step", "drop", "closed"]}]})",
        warnings);
    SH_CHECK(static_cast<bool>(read));
    if (read && read.value().size() == 1) {
        const auto& s = read.value()[0];
        SH_CHECK(s.outline.size() == 3 && s.outline[2][1] == m(-1));
        SH_CHECK(s.rect[0] == m(1) && s.rect[1] == m(1) && s.rect[2] == m(4) && s.rect[3] == m(5));
        SH_CHECK(s.edges.size() == 3 && s.edges[1] == 1 && s.edges[2] == 2);
    }
    SH_CHECK(!sh::convert::mapdata::read_added_solids(
        R"({"solids": [{"id": "m:room", "floor": [0, 0, 1, 1], "outline": [[1, 0, 1], [4, 0, 2]]}]})", warnings));
}

SH_TEST(added_collision_cell_holds_thousands_of_walls_and_floors) {
    // One 40 m map cell (x 0..40, z -280..-240) with 5000 walls 0.3 m long and 5000 floors 0.4 x 0.8 m, each floor
    // at a height of its own.
    constexpr int kCount = 5000, kAcross = 100;
    const auto wall_x = [](int i) { return 1.2 + (i % kAcross) * 0.37; };
    const auto wall_z = [](int i) { return -278.8 + (i / kAcross) * 0.75; };
    std::vector<w::AddedWall> walls;
    std::vector<w::AddedFloor> floors;
    for (int i = 0; i < kCount; ++i) {
        walls.push_back({{{m(wall_x(i)), m(wall_z(i))}, {m(wall_x(i)), m(wall_z(i) + 0.3)}}, m(-2.5)});
        w::AddedFloor f;
        f.x0 = (i % kAcross) * 1638, f.z0 = m(-280) + (i / kAcross) * 3276;
        f.x1 = f.x0 + 1638, f.z1 = f.z0 + 3276;
        f.y = -16 * (i + 1);  // heights the cell keeps exactly
        // An outline, so that the floor ends at its own edges (a plain rectangle covers the squares it reaches).
        f.outline = {{f.x0, f.y, f.z0}, {f.x1, f.y, f.z0}, {f.x1, f.y, f.z1}, {f.x0, f.y, f.z1}};
        f.ground = 3;
        floors.push_back(f);
    }
    std::vector<std::string> problems;
    std::vector<w::AddedCell> cells = w::build_added_cells(floors, walls, problems);
    SH_CHECK(problems.empty());
    SH_CHECK(cells.size() == 1);
    w::AddedCell& a = cells[0];
    SH_CHECK(a.cell.edges.size() == kCount && a.cell.floors.size() == 2 * kCount && a.marks.size() == kCount);
    SH_CHECK(a.cell.columns == 40 && a.cell.rows == 40 && a.cell.squares.size() == 1601);

    const w::PlacedCell placed{&a.cell, a.origin_x, a.origin_z};
    int grounded = 0;
    for (int i = 0; i < kCount; ++i) {
        const w::AddedFloor& f = floors[static_cast<std::size_t>(i)];
        const w::GroundSample g =
            w::sample_ground(&placed, w::VisitLedger{&a.pass, a.marks}, f.x0 + 400, f.z0 + 2400, 1);
        grounded += g.height == f.y && g.ground_type == 3;
    }
    SH_CHECK(grounded == kCount);

    // A thin walker comes at the middle of every wall from the west and is stopped; through the gap beside the
    // wall he walks on.
    const std::vector<w::ActiveCell> active_cells{active(a)};
    const auto walk = [&active_cells](double x, double z) {
        w::MoveCylinder cyl;
        cyl.position = w::Vec3{m(x), 0, m(z)};
        cyl.bottom = 0;
        cyl.top = -6000;
        cyl.radius = m(0.05);
        cyl.collision_state = 1;
        return w::move_cylinder(cyl, w::Vec3{m(0.3), 0, 0}, active_cells, {}, {}, {}, 0xFFFF, w::MoveOptions{})
            .offset.x;
    };
    int stopped = 0, passed = 0;
    for (int i = 0; i < kCount; ++i) {
        stopped += walk(wall_x(i) - 0.15, wall_z(i) + 0.15) < m(0.15);
        passed += walk(wall_x(i) - 0.15, wall_z(i) + 0.55) == m(0.3);
    }
    SH_CHECK(stopped == kCount);
    SH_CHECK(passed == kCount);
    // A step in such a cell costs what a step among a few walls does: the squares list only what is near. The
    // bound is loose (a step is a few microseconds), it is there to catch a walk over every wall of the cell.
    const auto began = std::chrono::steady_clock::now();
    std::int64_t sum = 0;
    for (int round = 0; round < 4; ++round)
        for (int i = 0; i < kCount; ++i) sum += walk(wall_x(i) - 0.15, wall_z(i) + 0.15);
    const double each_us =
        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - began).count() / (4.0 * kCount);
    SH_CHECK(sum != 0);
    SH_CHECK(each_us < 250.0);
}

SH_TEST(added_collision_leaves_nothing_out) {
    // 200 walls through one point: all of them are in the cell.
    std::vector<w::AddedWall> walls;
    for (int i = 0; i < 200; ++i) walls.push_back({{{m(10), m(-260)}, {m(10.5 + i * 0.001), m(-259.5)}}, m(-2.5)});
    std::vector<std::string> problems;
    std::vector<w::AddedCell> cells = w::build_added_cells({}, walls, problems);
    SH_CHECK(problems.empty() && cells.size() == 1 && cells[0].cell.edges.size() == 200);

    // A wall 400 m long, longer than a cell's numbers reach, stands in every cell it crosses.
    walls = {{{{m(-150), m(-260.3)}, {m(250), m(-259.7)}}, m(-2.5)}};
    cells = w::build_added_cells({}, walls, problems);
    SH_CHECK(problems.empty() && cells.size() == 11);
    std::vector<w::ActiveCell> active_cells;
    for (w::AddedCell& a : cells) active_cells.push_back(active(a));
    int stopped = 0;
    for (int x = -149; x < 250; x += 3) {
        w::MoveCylinder cyl;
        cyl.position = w::Vec3{m(x), 0, m(-261)};
        cyl.bottom = 0;
        cyl.top = -6000;
        cyl.radius = m(0.3);
        cyl.collision_state = 1;
        const w::MoveResult r =
            w::move_cylinder(cyl, w::Vec3{0, 0, m(2.0)}, active_cells, {}, {}, {}, 0xFFFF, w::MoveOptions{});
        stopped += r.offset.z < m(1.0);
    }
    SH_CHECK(stopped == 133);

    // What a cell cannot keep as given is said: a floor 200 m up is held at 128 m.
    w::AddedFloor high;
    high.x0 = m(1), high.z0 = m(-270), high.x1 = m(3), high.z1 = m(-268), high.y = m(-200);
    cells = w::build_added_cells(std::vector<w::AddedFloor>{high}, {}, problems);
    SH_CHECK(problems.size() == 1 && problems[0].find("128 m") != std::string::npos && cells.size() == 1);
}
