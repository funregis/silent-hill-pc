// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)

#include "engine/world/added_collision.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <utility>

namespace sh::world {
namespace {

constexpr std::int32_t kCellQ12 = 40 * 4096;
constexpr std::int32_t kCellQ8 = 40 * 256;
constexpr std::int32_t kSquare = 256;  // 1 m
constexpr int kSquares = kCellQ8 / kSquare;
// Q8: a wall too long for a cell's numbers is cut to the cell and this much round it, further than any mover in the
// cell reaches.
constexpr std::int32_t kWallMargin = 8 * 256;

std::int32_t cell_index(std::int32_t q12) { return q12 >= 0 ? q12 / kCellQ12 : -((-q12 + kCellQ12 - 1) / kCellQ12); }

struct Segment {
    std::int32_t ax, az, bx, bz;  // Q8, cell-local
    std::int16_t top;
    std::int16_t top_b;  // at the end b
};

// Q8: an edge a walker drops from is closed from below up to this much under the floor, so the floor's own walker,
// whose box starts a little over his feet, is not held by it.
constexpr std::int32_t kDropSill = 2;
// Q8: a closed edge stands this high over its floor.
constexpr std::int32_t kClosedHeight = 640;

struct Pending {
    std::vector<FloorPlane> floors;
    std::vector<std::array<std::int32_t, 4>> floor_rects;  // Q8, cell-local
    std::vector<Segment> segments;
    std::vector<CellCollision::Glow> glows;
    bool far_height = false;  // a height the cell cannot hold was moved to the nearest it can
    bool steep = false;       // so was a slope
};

bool fits(std::int32_t v) { return v >= -32768 && v <= 32767; }

// A height (Q8) as a cell keeps it: 16 bits, 128 m either way.
std::int16_t held_height(std::int64_t v, Pending& p) {
    if (v < -32768 || v > 32767) p.far_height = true;
    return static_cast<std::int16_t>(std::clamp<std::int64_t>(v, -32768, 32767));
}

std::int16_t held_slope(double v, Pending& p) {
    if (v < -32767.0 || v > 32767.0) p.steep = true;
    return static_cast<std::int16_t>(std::clamp(v, -32767.0, 32767.0));
}

// The part of a segment inside the cell and kWallMargin round it; false when no part is.
bool cut_to_cell(Segment& s) {
    const double lo = -kWallMargin, hi = kCellQ8 + kWallMargin;
    const double dx = s.bx - s.ax, dz = s.bz - s.az;
    double t0 = 0.0, t1 = 1.0;
    const auto side = [&t0, &t1](double from, double step, double low, double high) {
        if (step == 0.0) return from >= low && from <= high;
        double a = (low - from) / step, b = (high - from) / step;
        if (a > b) std::swap(a, b);
        t0 = std::max(t0, a), t1 = std::min(t1, b);
        return t0 <= t1;
    };
    if (!side(s.ax, dx, lo, hi) || !side(s.az, dz, lo, hi)) return false;
    const double top = s.top, rise = s.top_b - s.top;
    const Segment whole = s;
    s.ax = static_cast<std::int32_t>(std::lround(whole.ax + dx * t0));
    s.az = static_cast<std::int32_t>(std::lround(whole.az + dz * t0));
    s.bx = static_cast<std::int32_t>(std::lround(whole.ax + dx * t1));
    s.bz = static_cast<std::int32_t>(std::lround(whole.az + dz * t1));
    s.top = static_cast<std::int16_t>(std::lround(top + rise * t0));
    s.top_b = static_cast<std::int16_t>(std::lround(top + rise * t1));
    return true;
}

// One 40 m map cell of a mod's collision as a cell of the world. It holds whatever number of walls and floors the
// mod gives it; each is listed in the 1 m squares it reaches, so a query looks only at what is near.
void emit_cell(Pending& p, std::int32_t cell_x, std::int32_t cell_z, const std::string& where,
               std::vector<std::string>& problems, std::vector<AddedCell>& out) {
    const auto squares_in = [](std::int32_t lo, std::int32_t hi) -> std::pair<int, int> {
        lo = std::max(lo, 0);
        hi = std::min(hi, kCellQ8 - 1);
        if (hi < lo) return {1, 0};
        return {lo / kSquare, hi / kSquare};
    };
    AddedCell added;
    CellCollision& c = added.cell;
    c.name = "ADDED";
    c.solid_walls = true;
    added.origin_x = cell_x;
    added.origin_z = cell_z;
    c.origin_x = added.origin_x;
    c.origin_z = added.origin_z;
    c.square_size = kSquare;
    c.columns = kSquares;
    c.rows = kSquares;
    const std::size_t grid = static_cast<std::size_t>(kSquares) * static_cast<std::size_t>(kSquares);
    std::vector<std::vector<CellIndex>> square_edges(grid);
    std::vector<std::vector<CellIndex>> square_floors(grid);
    c.floors = std::move(p.floors);
    for (std::size_t i = 0; i < c.floors.size(); ++i) {
        const auto& r = p.floor_rects[i];
        const auto [c0, c1] = squares_in(r[0], r[2] - 1);
        const auto [r0, r1] = squares_in(r[1], r[3] - 1);
        for (int row = r0; row <= r1; ++row)
            for (int col = c0; col <= c1; ++col)
                square_floors[static_cast<std::size_t>(row * kSquares + col)].push_back(static_cast<CellIndex>(i));
    }
    c.glows = std::move(p.glows);
    for (Segment s : p.segments) {
        const auto long_side = [](const Segment& g) {
            const double dx = g.bx - g.ax, dz = g.bz - g.az;
            return std::sqrt(dx * dx + dz * dz);
        };
        if ((!fits(s.ax) || !fits(s.az) || !fits(s.bx) || !fits(s.bz) || long_side(s) > 32767.0) && !cut_to_cell(s)) {
            continue;
        }
        const double dx = s.bx - s.ax, dz = s.bz - s.az;
        const double length = long_side(s);
        if (length < 1.0) {
            continue;
        }
        WallEdge e;
        e.dir_x = static_cast<std::int16_t>(std::lround(dx / length * 4096.0));
        e.dir_z = static_cast<std::int16_t>(std::lround(dz / length * 4096.0));
        e.length = static_cast<std::int16_t>(std::lround(length));
        e.start_vertex = static_cast<CellIndex>(c.vertices.size());
        e.end_vertex = static_cast<CellIndex>(c.vertices.size() + 1);
        e.floor_left = kNoCellIndex;  // no floor on either side: a wall from both
        e.floor_right = kNoCellIndex;
        c.vertices.push_back(Point3{static_cast<std::int16_t>(s.ax), s.top, static_cast<std::int16_t>(s.az)});
        c.vertices.push_back(Point3{static_cast<std::int16_t>(s.bx), s.top_b, static_cast<std::int16_t>(s.bz)});
        const auto index = static_cast<CellIndex>(c.edges.size());
        c.edges.push_back(e);
        const auto [c0, c1] = squares_in(std::min(s.ax, s.bx) - kSquare, std::max(s.ax, s.bx) + kSquare);
        const auto [r0, r1] = squares_in(std::min(s.az, s.bz) - kSquare, std::max(s.az, s.bz) + kSquare);
        for (int row = r0; row <= r1; ++row)
            for (int col = c0; col <= c1; ++col)
                square_edges[static_cast<std::size_t>(row * kSquares + col)].push_back(index);
    }
    for (std::size_t k = 0; k < grid; ++k) {
        c.squares.push_back(SquareLists{static_cast<std::int32_t>(c.edge_pool.size()),
                                        static_cast<std::int32_t>(c.floor_pool.size())});
        c.edge_pool.insert(c.edge_pool.end(), square_edges[k].begin(), square_edges[k].end());
        c.floor_pool.insert(c.floor_pool.end(), square_floors[k].begin(), square_floors[k].end());
    }
    c.squares.push_back(
        SquareLists{static_cast<std::int32_t>(c.edge_pool.size()), static_cast<std::int32_t>(c.floor_pool.size())});
    // The stored count is a field of the game's cell files; nothing reads it for a built cell.
    c.floor_pool_size_field = static_cast<std::uint16_t>(std::min<std::size_t>(c.floor_pool.size(), 0xFFFF));
    added.marks.assign(std::max<std::size_t>(c.edges.size(), 256), 0);
    if (p.far_height) problems.push_back(where + ": a height further than 128 m from the map's zero is held at 128 m");
    if (p.steep) problems.push_back(where + ": a floor steeper than 8 m of height a metre is made that steep");
    if (!c.empty() || !c.glows.empty()) {
        out.push_back(std::move(added));
    }
}

}  // namespace

std::vector<std::array<int, 3>> triangles_of_outline(std::span<const std::array<std::int32_t, 3>> outline) {
    std::vector<std::array<int, 3>> out;
    std::vector<int> left;
    for (std::size_t i = 0; i < outline.size(); ++i) left.push_back(static_cast<int>(i));
    const auto cross = [&outline](int a, int b, int c) {
        return static_cast<double>(outline[b][0] - outline[a][0]) * (outline[c][2] - outline[a][2]) -
               static_cast<double>(outline[b][2] - outline[a][2]) * (outline[c][0] - outline[a][0]);
    };
    double area = 0.0;
    for (std::size_t i = 0; i < outline.size(); ++i) {
        const auto& a = outline[i];
        const auto& b = outline[(i + 1) % outline.size()];
        area += static_cast<double>(a[0]) * b[2] - static_cast<double>(b[0]) * a[2];
    }
    if (outline.size() < 3 || area == 0.0) return out;
    const double turn = area > 0.0 ? 1.0 : -1.0;
    // Ears are cut off one by one: a corner that turns the outline's way and holds no other corner.
    while (left.size() > 3) {
        bool cut = false;
        for (std::size_t i = 0; i < left.size() && !cut; ++i) {
            const int a = left[(i + left.size() - 1) % left.size()], b = left[i], c = left[(i + 1) % left.size()];
            if (cross(a, b, c) * turn <= 0.0) continue;
            bool holds = false;
            for (const int p : left) {
                if (p == a || p == b || p == c) continue;
                if (cross(a, b, p) * turn >= 0.0 && cross(b, c, p) * turn >= 0.0 && cross(c, a, p) * turn >= 0.0)
                    holds = true;
            }
            if (holds) continue;
            out.push_back(turn > 0.0 ? std::array<int, 3>{a, b, c} : std::array<int, 3>{c, b, a});
            left.erase(left.begin() + static_cast<std::ptrdiff_t>(i));
            cut = true;
        }
        // An outline that crosses itself has no ear left: what is cut so far stands.
        if (!cut) return out;
    }
    if (cross(left[0], left[1], left[2]) * turn > 0.0)
        out.push_back(turn > 0.0 ? std::array<int, 3>{left[0], left[1], left[2]}
                                 : std::array<int, 3>{left[2], left[1], left[0]});
    return out;
}

std::vector<AddedCell> build_added_cells(std::span<const AddedFloor> floors, std::span<const AddedWall> walls,
                                         std::vector<std::string>& problems, std::span<const AddedGlow> glows) {
    std::map<std::pair<std::int32_t, std::int32_t>, Pending> cells;
    const auto each_cell = [](std::int32_t x0, std::int32_t z0, std::int32_t x1, std::int32_t z1, auto&& fn) {
        for (std::int32_t cz = cell_index(z0); cz <= cell_index(z1); ++cz)
            for (std::int32_t cx = cell_index(x0); cx <= cell_index(x1); ++cx) fn(cx, cz);
    };
    for (const AddedFloor& f : floors) {
        if (!f.outline.empty()) {
            for (const std::array<int, 3>& t : triangles_of_outline(f.outline)) {
                std::int32_t lo_x = f.outline[t[0]][0], hi_x = lo_x, lo_z = f.outline[t[0]][2], hi_z = lo_z;
                for (const int k : t) {
                    lo_x = std::min(lo_x, f.outline[k][0]), hi_x = std::max(hi_x, f.outline[k][0]);
                    lo_z = std::min(lo_z, f.outline[k][2]), hi_z = std::max(hi_z, f.outline[k][2]);
                }
                each_cell(lo_x, lo_z, hi_x, hi_z, [&](std::int32_t cx, std::int32_t cz) {
                    const std::int32_t ox = cx * kCellQ8, oz = cz * kCellQ8;
                    double x[3], y[3], z[3];
                    FloorPlane plane;
                    plane.triangle = true;
                    plane.ground_type = f.ground;
                    for (int k = 0; k < 3; ++k) {
                        x[k] = (f.outline[t[k]][0] >> 4) - ox, z[k] = (f.outline[t[k]][2] >> 4) - oz;
                        y[k] = f.outline[t[k]][1] >> 4;
                        plane.corner[k][0] = static_cast<std::int32_t>(x[k]);
                        plane.corner[k][1] = static_cast<std::int32_t>(z[k]);
                    }
                    // The plane through the three corners, told as the cell's planes are: a height at an anchor
                    // and the height gained per unit along x and along z.
                    const double det = (x[1] - x[0]) * (z[2] - z[0]) - (x[2] - x[0]) * (z[1] - z[0]);
                    if (std::abs(det) < 1.0) return;
                    const double sx = ((y[1] - y[0]) * (z[2] - z[0]) - (y[2] - y[0]) * (z[1] - z[0])) / det;
                    const double sz = ((x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0])) / det;
                    Pending& p = cells[{cx, cz}];
                    // The anchor is the first corner, or, when that lies too far for the cell's numbers, the point
                    // of the cell nearest to it with the plane's height there.
                    double anchor_x = x[0], anchor_z = z[0], anchor_y = y[0];
                    if (!fits(plane.corner[0][0]) || !fits(plane.corner[0][1])) {
                        anchor_x = std::clamp<double>(x[0], 0, kCellQ8);
                        anchor_z = std::clamp<double>(z[0], 0, kCellQ8);
                        anchor_y = std::round(y[0] + sx * (anchor_x - x[0]) + sz * (anchor_z - z[0]));
                    }
                    plane.anchor_x = static_cast<std::int16_t>(anchor_x);
                    plane.anchor_z = static_cast<std::int16_t>(anchor_z);
                    plane.base_height = held_height(static_cast<std::int64_t>(anchor_y), p);
                    plane.slope_x = held_slope(std::round(sx * 4096.0), p);
                    plane.slope_z = held_slope(std::round(sz * 4096.0), p);
                    p.floors.push_back(plane);
                    p.floor_rects.push_back({(lo_x >> 4) - ox, (lo_z >> 4) - oz, (hi_x >> 4) - ox + 1,
                                             (hi_z >> 4) - oz + 1});
                });
            }
            for (std::size_t i = 0; i < f.edges.size() && i < f.outline.size(); ++i) {
                if (f.edges[i] == 0) continue;
                const auto& a = f.outline[i];
                const auto& b = f.outline[(i + 1) % f.outline.size()];
                const std::int32_t lift = f.edges[i] == 1 ? kDropSill : -kClosedHeight;
                const std::int32_t reach = 4096;
                each_cell(std::min(a[0], b[0]) - reach, std::min(a[2], b[2]) - reach, std::max(a[0], b[0]) + reach,
                          std::max(a[2], b[2]) + reach, [&](std::int32_t cx, std::int32_t cz) {
                              const std::int32_t ox = cx * kCellQ8, oz = cz * kCellQ8;
                              Pending& p = cells[{cx, cz}];
                              p.segments.push_back({(a[0] >> 4) - ox, (a[2] >> 4) - oz, (b[0] >> 4) - ox,
                                                    (b[2] >> 4) - oz, held_height((a[1] >> 4) + lift, p),
                                                    held_height((b[1] >> 4) + lift, p)});
                          });
            }
            continue;
        }
        each_cell(f.x0, f.z0, f.x1 - 1, f.z1 - 1, [&](std::int32_t cx, std::int32_t cz) {
            Pending& p = cells[{cx, cz}];
            FloorPlane plane;
            plane.base_height = held_height(f.y >> 4, p);
            plane.ground_type = f.ground;
            const std::int32_t ox = cx * kCellQ8, oz = cz * kCellQ8;
            if (f.slope_x != 0 || f.slope_z != 0) {
                // The plane is anchored inside the cell: the height there is the corner's carried along the slope.
                const std::int32_t x0 = (f.x0 >> 4) - ox, z0 = (f.z0 >> 4) - oz;
                const std::int32_t ax = std::clamp(x0, 0, kCellQ8), az = std::clamp(z0, 0, kCellQ8);
                const std::int64_t height = (f.y >> 4) + ((static_cast<std::int64_t>(f.slope_x) * (ax - x0)) >> 12) +
                                            ((static_cast<std::int64_t>(f.slope_z) * (az - z0)) >> 12);
                plane.anchor_x = static_cast<std::int16_t>(ax);
                plane.anchor_z = static_cast<std::int16_t>(az);
                plane.base_height = held_height(height, p);
                plane.slope_x = held_slope(f.slope_x, p);
                plane.slope_z = held_slope(f.slope_z, p);
                plane.bounded = true;
                plane.bound[0] = std::clamp(x0, 0, kCellQ8);
                plane.bound[1] = std::clamp(z0, 0, kCellQ8);
                plane.bound[2] = std::clamp((f.x1 >> 4) - ox, 0, kCellQ8);
                plane.bound[3] = std::clamp((f.z1 >> 4) - oz, 0, kCellQ8);
            }
            p.floors.push_back(plane);
            p.floor_rects.push_back({(f.x0 >> 4) - ox, (f.z0 >> 4) - oz, (f.x1 >> 4) - ox, (f.z1 >> 4) - oz});
        });
    }
    for (const AddedWall& w : walls) {
        for (std::size_t i = 0; i + 1 < w.line.size(); ++i) {
            const auto& a = w.line[i];
            const auto& b = w.line[i + 1];
            // A wall also belongs to the cells a mover beside it, a metre off, is in.
            const std::int32_t reach = 4096;
            each_cell(std::min(a[0], b[0]) - reach, std::min(a[1], b[1]) - reach, std::max(a[0], b[0]) + reach,
                      std::max(a[1], b[1]) + reach, [&](std::int32_t cx, std::int32_t cz) {
                          const std::int32_t ox = cx * kCellQ8, oz = cz * kCellQ8;
                          Pending& p = cells[{cx, cz}];
                          const std::int16_t top = held_height(w.top >> 4, p);
                          p.segments.push_back(
                              {(a[0] >> 4) - ox, (a[1] >> 4) - oz, (b[0] >> 4) - ox, (b[1] >> 4) - oz, top, top});
                      });
        }
    }

    for (const AddedGlow& g : glows) {
        const std::int32_t cx = cell_index(g.x), cz = cell_index(g.z);
        cells[{cx, cz}].glows.push_back(CellCollision::Glow{
            Point3{static_cast<std::int16_t>((g.x >> 4) - cx * kCellQ8), static_cast<std::int16_t>(g.y >> 4),
                   static_cast<std::int16_t>((g.z >> 4) - cz * kCellQ8)},
            g.kind});
    }

    std::vector<AddedCell> out;
    out.reserve(cells.size());
    for (auto& [key, p] : cells) {
        const std::string where = "map cell (" + std::to_string(key.first) + ", " + std::to_string(key.second) + ")";
        emit_cell(p, key.first * kCellQ8, key.second * kCellQ8, where, problems, out);
    }
    return out;
}

}  // namespace sh::world
