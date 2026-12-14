// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
#include "engine/devtools/collision_from_mesh.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <numbers>
#include <set>
#include <utility>

namespace sh::devtools::collision_gen {
namespace {

constexpr double kWeld = 0.001;      // points nearer than this are one
constexpr double kOnEdge = 0.0015;   // a point this near an edge's line cuts the edge
constexpr double kHeadroom = 1.6;    // a face with another this close over it is no ground
constexpr double kReach = 0.35;      // floors this near in plan are neighbours (a wall's thickness apart)
constexpr double kLift = 2.0;        // the engine lifts a walker onto a floor this much higher
constexpr double kTreadDepth = 0.8;  // a level piece no deeper may be a tread
constexpr double kTopSill = 0.01;    // a wall's top stays under the floor of its height: a walker there is free
constexpr std::size_t kMaxCorners = 32;
constexpr std::size_t kMaxWallPoints = 64;

double cross2(double ax, double az, double bx, double bz) { return ax * bz - az * bx; }

struct Tri {
    std::array<int, 3> v{};
    Vec3 n{};  // unit, turned up (n[1] < 0) when it is not upright
    double d = 0.0;
    double area = 0.0;
    bool walk = false;
    int region = -1;
};

struct Region {
    std::vector<int> tris;
    std::vector<Vec3> outline;
    Vec3 n{0, -1, 0};
    double d = 0.0;
    double area = 0.0;
    Point lo{}, hi{};
    double lo_y = 0.0, hi_y = 0.0;
    bool keep = true;
    FloorKind kind = FloorKind::Level;
    int steps = 0;
    std::vector<int> edges;

    double height(double x, double z) const { return (d - n[0] * x - n[2] * z) / n[1]; }
    void measure() {
        lo = hi = {outline[0][0], outline[0][2]};
        lo_y = hi_y = outline[0][1];
        for (const Vec3& p : outline) {
            lo = {std::min(lo[0], p[0]), std::min(lo[1], p[2])};
            hi = {std::max(hi[0], p[0]), std::max(hi[1], p[2])};
            lo_y = std::min(lo_y, p[1]);
            hi_y = std::max(hi_y, p[1]);
        }
    }
    bool holds(double x, double z) const {
        if (x < lo[0] || x > hi[0] || z < lo[1] || z > hi[1]) return false;
        bool in = false;
        for (std::size_t i = 0, j = outline.size() - 1; i < outline.size(); j = i++) {
            const Vec3 &a = outline[i], &b = outline[j];
            if ((a[2] > z) != (b[2] > z) && x < (b[0] - a[0]) * (z - a[2]) / (b[2] - a[2]) + a[0]) in = !in;
        }
        return in;
    }
};

double plan_area(const std::vector<Vec3>& loop) {
    double sum = 0.0;
    for (std::size_t i = 0; i < loop.size(); ++i) {
        const Vec3 &a = loop[i], &b = loop[(i + 1) % loop.size()];
        sum += cross2(a[0], a[2], b[0], b[2]);
    }
    return sum * 0.5;
}

// How far p is from the segment a-b (all three dimensions).
double off_segment(const Vec3& p, const Vec3& a, const Vec3& b) {
    const Vec3 ab{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const double len2 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
    double t = len2 > 0.0 ? ((p[0] - a[0]) * ab[0] + (p[1] - a[1]) * ab[1] + (p[2] - a[2]) * ab[2]) / len2 : 0.0;
    t = std::clamp(t, 0.0, 1.0);
    const Vec3 q{a[0] + ab[0] * t - p[0], a[1] + ab[1] * t - p[1], a[2] + ab[2] * t - p[2]};
    return std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
}

// Takes out the corners a straight line replaces within `tolerance`, the least needed first; past `most` corners it
// goes on whatever they cost.
void simplify_loop(std::vector<Vec3>& loop, double tolerance, std::size_t most) {
    while (loop.size() > 3) {
        std::size_t best = 0;
        double least = 1e30;
        for (std::size_t i = 0; i < loop.size(); ++i) {
            const double off =
                off_segment(loop[i], loop[(i + loop.size() - 1) % loop.size()], loop[(i + 1) % loop.size()]);
            if (off < least) least = off, best = i;
        }
        if (least > tolerance && loop.size() <= most) break;
        loop.erase(loop.begin() + static_cast<std::ptrdiff_t>(best));
    }
}

struct Near {
    bool found = false;
    double height = 0.0;
};

// The place of floor b nearest to a plan point within `reach`: under the point when b holds it.
Near near_floor(const Region& b, double x, double z, double reach) {
    if (x < b.lo[0] - reach || x > b.hi[0] + reach || z < b.lo[1] - reach || z > b.hi[1] + reach) return {};
    if (b.holds(x, z)) return {true, b.height(x, z)};
    Near out;
    double best = reach;
    for (std::size_t i = 0; i < b.outline.size(); ++i) {
        const Vec3 &p = b.outline[i], &q = b.outline[(i + 1) % b.outline.size()];
        const double dx = q[0] - p[0], dz = q[2] - p[2];
        const double len2 = dx * dx + dz * dz;
        const double t = len2 > 0.0 ? std::clamp(((x - p[0]) * dx + (z - p[2]) * dz) / len2, 0.0, 1.0) : 0.0;
        const double off = std::hypot(p[0] + dx * t - x, p[2] + dz * t - z);
        if (off <= best) best = off, out = {true, p[1] + (q[1] - p[1]) * t};
    }
    return out;
}

// Whether a walker crosses between the two: somewhere they are within `reach` in plan and differ in height by
// `least` to `most`.
bool floors_meet(const Region& a, const Region& b, double reach, double least, double most) {
    if (a.lo[0] > b.hi[0] + reach || b.lo[0] > a.hi[0] + reach || a.lo[1] > b.hi[1] + reach ||
        b.lo[1] > a.hi[1] + reach)
        return false;
    for (const bool turn : {false, true}) {
        const Region &from = turn ? b : a, &to = turn ? a : b;
        for (std::size_t i = 0; i < from.outline.size(); ++i) {
            const Vec3 &p = from.outline[i], &q = from.outline[(i + 1) % from.outline.size()];
            for (const double t : {0.0, 0.25, 0.5, 0.75}) {
                const Vec3 s{p[0] + (q[0] - p[0]) * t, p[1] + (q[1] - p[1]) * t, p[2] + (q[2] - p[2]) * t};
                const Near n = near_floor(to, s[0], s[2], reach);
                if (!n.found) continue;
                const double gap = std::abs(n.height - s[1]);
                if (gap >= least && gap <= most) return true;
            }
        }
    }
    return false;
}

struct Segment {
    Point a{}, b{};
    double top = 0.0;
    bool dead = false;
    double length() const { return std::hypot(b[0] - a[0], b[1] - a[1]); }
};

// Douglas and Peucker's simplification of an open line.
void simplify_line(const std::vector<Point>& in, std::size_t first, std::size_t last, double tolerance,
                   std::vector<bool>& keep) {
    if (last <= first + 1) return;
    double most = 0.0;
    std::size_t at = first;
    const double dx = in[last][0] - in[first][0], dz = in[last][1] - in[first][1];
    const double len = std::hypot(dx, dz);
    for (std::size_t i = first + 1; i < last; ++i) {
        const double off = len > 1e-9 ? std::abs(cross2(dx, dz, in[i][0] - in[first][0], in[i][1] - in[first][1])) / len
                                      : std::hypot(in[i][0] - in[first][0], in[i][1] - in[first][1]);
        if (off > most) most = off, at = i;
    }
    if (most <= tolerance) return;
    keep[at] = true;
    simplify_line(in, first, at, tolerance, keep);
    simplify_line(in, at, last, tolerance, keep);
}

}  // namespace

Generated collision_from_triangles(std::span<const Vec3> points, std::span<const std::array<int, 3>> triangles,
                                   const Options& options) {
    Generated out;
    const double tolerance = std::max(options.tolerance, 0.002);
    const double walk_cos = std::cos(std::clamp(options.max_slope_degrees, 1.0, 80.0) * std::numbers::pi / 180.0);

    // Points of one place are one point: faces that touch share it.
    std::vector<Vec3> pts;
    std::vector<int> remap(points.size());
    {
        std::map<std::array<std::int64_t, 3>, int> seen;
        for (std::size_t i = 0; i < points.size(); ++i) {
            const std::array<std::int64_t, 3> key{std::llround(points[i][0] / kWeld),
                                                  std::llround(points[i][1] / kWeld),
                                                  std::llround(points[i][2] / kWeld)};
            const auto [it, fresh] = seen.try_emplace(key, static_cast<int>(pts.size()));
            if (fresh) pts.push_back(points[i]);
            remap[i] = it->second;
        }
    }
    std::vector<Tri> tris;
    for (const std::array<int, 3>& t : triangles) {
        Tri tri;
        bool known = true;
        for (std::size_t k = 0; k < 3; ++k) {
            known = known && t[k] >= 0 && static_cast<std::size_t>(t[k]) < remap.size();
            if (known) tri.v[k] = remap[static_cast<std::size_t>(t[k])];
        }
        if (!known || tri.v[0] == tri.v[1] || tri.v[1] == tri.v[2] || tri.v[0] == tri.v[2]) continue;
        const Vec3 &a = pts[static_cast<std::size_t>(tri.v[0])], &b = pts[static_cast<std::size_t>(tri.v[1])],
                   &c = pts[static_cast<std::size_t>(tri.v[2])];
        const Vec3 e1{b[0] - a[0], b[1] - a[1], b[2] - a[2]}, e2{c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        Vec3 n{e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
        const double len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (len < 1e-9) continue;
        const double turn = n[1] > 0.0 ? -1.0 / len : 1.0 / len;
        tri.n = {n[0] * turn, n[1] * turn, n[2] * turn};
        tri.d = tri.n[0] * a[0] + tri.n[1] * a[1] + tri.n[2] * a[2];
        tri.area = len * 0.5;
        tri.walk = -tri.n[1] >= walk_cos;
        tris.push_back(tri);
    }
    const auto point = [&pts](int i) -> const Vec3& { return pts[static_cast<std::size_t>(i)]; };

    // --- flat pieces: faces that touch and lie in one plane within the tolerance, each with its outline ---
    std::vector<int> ground;
    for (std::size_t i = 0; i < tris.size(); ++i)
        if (tris[i].walk) ground.push_back(static_cast<int>(i));
    // An edge is cut at the points that lie on it: a face that ends in the middle of its neighbour's edge still
    // shares that part of it. The points are looked up by the metre square they are in.
    std::map<std::pair<int, int>, std::vector<int>> squares;
    {
        std::set<int> used;
        for (const int t : ground)
            used.insert(tris[static_cast<std::size_t>(t)].v.begin(), tris[static_cast<std::size_t>(t)].v.end());
        for (const int v : used)
            squares[{static_cast<int>(std::floor(point(v)[0])), static_cast<int>(std::floor(point(v)[2]))}].push_back(
                v);
    }
    std::map<std::pair<int, int>, std::vector<int>> parts;     // a piece of an edge -> the faces that have it
    std::map<int, std::vector<std::pair<int, int>>> parts_of;  // a face -> the pieces of its edges
    for (const int t : ground) {
        const Tri& tri = tris[static_cast<std::size_t>(t)];
        for (std::size_t e = 0; e < 3; ++e) {
            const int a = tri.v[e], b = tri.v[(e + 1) % 3];
            const Vec3 &pa = point(a), &pb = point(b);
            const Vec3 ab{pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]};
            const double len = std::sqrt(ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2]);
            std::vector<std::pair<double, int>> on{{0.0, a}, {len, b}};
            const int x0 = static_cast<int>(std::floor(std::min(pa[0], pb[0]) - kOnEdge));
            const int x1 = static_cast<int>(std::floor(std::max(pa[0], pb[0]) + kOnEdge));
            const int z0 = static_cast<int>(std::floor(std::min(pa[2], pb[2]) - kOnEdge));
            const int z1 = static_cast<int>(std::floor(std::max(pa[2], pb[2]) + kOnEdge));
            for (auto it = squares.lower_bound({x0, z0}); it != squares.end() && it->first.first <= x1; ++it) {
                if (it->first.second < z0 || it->first.second > z1) continue;
                for (const int c : it->second) {
                    if (c == a || c == b) continue;
                    const Vec3& pc = point(c);
                    const Vec3 ac{pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2]};
                    const double along = (ac[0] * ab[0] + ac[1] * ab[1] + ac[2] * ab[2]) / len;
                    if (along <= kWeld || along >= len - kWeld) continue;
                    const double off2 = ac[0] * ac[0] + ac[1] * ac[1] + ac[2] * ac[2] - along * along;
                    if (off2 > kOnEdge * kOnEdge) continue;
                    on.push_back({along, c});
                }
            }
            std::sort(on.begin(), on.end());
            for (std::size_t k = 0; k + 1 < on.size(); ++k) {
                const std::pair<int, int> piece{std::min(on[k].second, on[k + 1].second),
                                                std::max(on[k].second, on[k + 1].second)};
                if (piece.first == piece.second) continue;
                parts[piece].push_back(t);
                parts_of[t].push_back(piece);
            }
        }
    }
    // A piece grows from its largest face over the faces that touch it while their corners stay within the tolerance
    // of its plane: of the level plane at its height when the face is nearly level (uneven ground stays one floor),
    // else of the face's own plane (a ramp). Less than a riser, so two treads never join.
    const double merge = std::clamp(tolerance, 0.003, 0.08);
    std::sort(ground.begin(), ground.end(), [&tris](int a, int b) {
        return tris[static_cast<std::size_t>(a)].area > tris[static_cast<std::size_t>(b)].area;
    });
    std::vector<Region> regions;
    for (const int seed : ground) {
        if (tris[static_cast<std::size_t>(seed)].region != -1) continue;
        const Tri& first = tris[static_cast<std::size_t>(seed)];
        const double mean = (point(first.v[0])[1] + point(first.v[1])[1] + point(first.v[2])[1]) / 3.0;
        bool level = -first.n[1] >= 0.995;
        // A face that leaves the level plane by itself keeps its own.
        for (const int v : first.v) level = level && std::abs(point(v)[1] - mean) <= merge;
        Region r;
        if (level) {
            r.n = {0.0, -1.0, 0.0};
            r.d = -mean;
        } else {
            r.n = first.n;
            r.d = first.d;
        }
        const int id = static_cast<int>(regions.size());
        std::vector<int> queue{seed};
        tris[static_cast<std::size_t>(seed)].region = id;
        while (!queue.empty()) {
            const int t = queue.back();
            queue.pop_back();
            r.tris.push_back(t);
            r.area += tris[static_cast<std::size_t>(t)].area;
            for (const std::pair<int, int>& piece : parts_of[t]) {
                for (const int u : parts[piece]) {
                    Tri& next = tris[static_cast<std::size_t>(u)];
                    if (next.region != -1) continue;
                    if (next.n[0] * r.n[0] + next.n[1] * r.n[1] + next.n[2] * r.n[2] < (level ? 0.96 : 0.985)) continue;
                    bool near = true;
                    for (const int v : next.v)
                        near = near && std::abs(r.n[0] * point(v)[0] + r.n[1] * point(v)[1] + r.n[2] * point(v)[2] -
                                                r.d) <= merge;
                    if (!near) continue;
                    next.region = id;
                    queue.push_back(u);
                }
            }
        }
        // Its border: the pieces of edges only one of its faces has. A hole's border is left out (a floor has one
        // outline): the border of the most area is the outer one.
        std::map<std::pair<int, int>, int> count;
        for (const int t : r.tris)
            for (const std::pair<int, int>& piece : parts_of[t]) ++count[piece];
        std::map<int, std::vector<int>> next;
        for (const auto& [piece, n] : count) {
            if (n % 2 == 0) continue;
            next[piece.first].push_back(piece.second);
            next[piece.second].push_back(piece.first);
        }
        std::set<std::pair<int, int>> walked;
        const auto edge_of = [](int a, int b) { return std::pair<int, int>{std::min(a, b), std::max(a, b)}; };
        for (const auto& [piece, n] : count) {
            if (n % 2 == 0 || walked.count(piece) != 0) continue;
            std::vector<int> loop{piece.first};
            int at = piece.second;
            walked.insert(piece);
            bool closed = false;
            while (!closed) {
                loop.push_back(at);
                int to = -1;
                for (const int w : next[at])
                    if (walked.count(edge_of(at, w)) == 0) {
                        to = w;
                        break;
                    }
                if (to < 0) break;
                walked.insert(edge_of(at, to));
                closed = to == piece.first;
                at = to;
            }
            if (!closed || loop.size() < 3) continue;
            std::vector<Vec3> line;
            for (const int v : loop) line.push_back(point(v));
            if (r.outline.empty() || std::abs(plan_area(line)) > std::abs(plan_area(r.outline)))
                r.outline = std::move(line);
        }
        bool whole = r.area >= options.min_area && r.outline.size() >= 3;
        if (whole) {
            simplify_loop(r.outline, tolerance, kMaxCorners);
            whole = r.outline.size() >= 3 && std::abs(plan_area(r.outline)) >= options.min_area * 0.5;
        }
        if (whole) {
            r.measure();
            // A ramp climbs more than a step: lower, its side is stepped onto anyway, and uneven or gently tilted
            // ground is a floor like a level one.
            r.kind = !level && r.hi_y - r.lo_y >= options.step ? FloorKind::Ramp : FloorKind::Level;
        } else {
            r.keep = false;
            r.outline.clear();
            ++out.tiny;
        }
        regions.push_back(std::move(r));
    }

    // --- a piece with another close over most of it is an underside ---
    for (std::size_t i = 0; i < regions.size(); ++i) {
        Region& r = regions[i];
        if (!r.keep) continue;
        double under = 0.0;
        for (const int t : r.tris) {
            const Tri& tri = tris[static_cast<std::size_t>(t)];
            Vec3 c{};
            for (const int v : tri.v)
                for (std::size_t k = 0; k < 3; ++k) c[k] += point(v)[k] / 3.0;
            for (const Tri& over : tris) {
                if (!over.walk || over.region < 0 || over.region == static_cast<int>(i)) continue;
                const double y = (over.d - over.n[0] * c[0] - over.n[2] * c[2]) / over.n[1];
                if (y >= c[1] - 0.03 || y <= c[1] - kHeadroom) continue;
                const Vec3 &p0 = point(over.v[0]), &p1 = point(over.v[1]), &p2 = point(over.v[2]);
                const double s0 = cross2(p1[0] - p0[0], p1[2] - p0[2], c[0] - p0[0], c[2] - p0[2]);
                const double s1 = cross2(p2[0] - p1[0], p2[2] - p1[2], c[0] - p1[0], c[2] - p1[2]);
                const double s2 = cross2(p0[0] - p2[0], p0[2] - p2[2], c[0] - p2[0], c[2] - p2[2]);
                if ((s0 >= 0 && s1 >= 0 && s2 >= 0) || (s0 <= 0 && s1 <= 0 && s2 <= 0)) {
                    under += tri.area;
                    break;
                }
            }
        }
        if (under > r.area * 0.6) {
            r.keep = false;
            ++out.covered;
        }
    }

    // --- what a walk from the largest floor reaches ---
    if (!options.unreachable) {
        int start = -1;
        for (std::size_t i = 0; i < regions.size(); ++i)
            if (regions[i].keep && (start < 0 || regions[i].area > regions[static_cast<std::size_t>(start)].area))
                start = static_cast<int>(i);
        std::vector<bool> reached(regions.size(), false);
        std::vector<int> queue;
        if (start >= 0) reached[static_cast<std::size_t>(start)] = true, queue.push_back(start);
        while (!queue.empty()) {
            const int at = queue.back();
            queue.pop_back();
            for (std::size_t j = 0; j < regions.size(); ++j) {
                if (reached[j] || !regions[j].keep) continue;
                if (!floors_meet(regions[static_cast<std::size_t>(at)], regions[j], kReach, 0.0, options.step + 0.05))
                    continue;
                reached[j] = true;
                queue.push_back(static_cast<int>(j));
            }
        }
        for (std::size_t i = 0; i < regions.size(); ++i)
            if (regions[i].keep && !reached[i]) {
                regions[i].keep = false;
                ++out.unreachable;
            }
    }

    // --- a flight of steps is one ramp under its treads ---
    if (options.stairs) {
        const auto depth_of = [](const Region& r) {
            double least = 1e30;
            for (std::size_t i = 0; i < r.outline.size(); ++i) {
                const Vec3 &a = r.outline[i], &b = r.outline[(i + 1) % r.outline.size()];
                const double len = std::hypot(b[0] - a[0], b[2] - a[2]);
                if (len < 1e-6) continue;
                double lo = 1e30, hi = -1e30;
                for (const Vec3& p : r.outline) {
                    const double off = cross2(b[0] - a[0], b[2] - a[2], p[0] - a[0], p[2] - a[2]) / len;
                    lo = std::min(lo, off), hi = std::max(hi, off);
                }
                least = std::min(least, hi - lo);
            }
            return least;
        };
        std::vector<int> treads;
        for (std::size_t i = 0; i < regions.size(); ++i)
            if (regions[i].keep && regions[i].kind == FloorKind::Level && depth_of(regions[i]) <= kTreadDepth)
                treads.push_back(static_cast<int>(i));
        // From the lowest up (y grows downward).
        std::sort(treads.begin(), treads.end(), [&regions](int a, int b) {
            return regions[static_cast<std::size_t>(a)].lo_y > regions[static_cast<std::size_t>(b)].lo_y;
        });
        std::set<int> taken;
        for (const int first : treads) {
            if (taken.count(first) != 0) continue;
            std::vector<int> flight{first};
            double rise_before = 0.0;
            for (;;) {
                const Region& at = regions[static_cast<std::size_t>(flight.back())];
                int up = -1;
                double rise = 1e30;
                for (const int t : treads) {
                    const Region& to = regions[static_cast<std::size_t>(t)];
                    const double gain = at.lo_y - to.lo_y;
                    if (taken.count(t) != 0 || gain < 0.04 || gain > 0.45 || gain >= rise) continue;
                    if (!floors_meet(at, to, 0.12, 0.04, 0.45)) continue;
                    up = t, rise = gain;
                }
                if (up < 0 || (rise_before > 0.0 && (rise > rise_before * 1.6 || rise < rise_before * 0.6))) break;
                flight.push_back(up);
                rise_before = rise;
            }
            if (flight.size() < 3) continue;
            std::vector<Vec3> middles;
            for (const int t : flight) {
                Vec3 m{};
                const Region& r = regions[static_cast<std::size_t>(t)];
                for (const Vec3& p : r.outline)
                    for (std::size_t k = 0; k < 3; ++k) m[k] += p[k] / static_cast<double>(r.outline.size());
                middles.push_back(m);
            }
            double rx = middles.back()[0] - middles.front()[0], rz = middles.back()[2] - middles.front()[2];
            const double run = std::hypot(rx, rz);
            if (run < 0.1) continue;
            rx /= run, rz /= run;
            const Vec3 origin = middles.front();
            double a0 = 1e30, a1 = -1e30, b0 = 1e30, b1 = -1e30;
            for (const int t : flight)
                for (const Vec3& p : regions[static_cast<std::size_t>(t)].outline) {
                    const double a = (p[0] - origin[0]) * rx + (p[2] - origin[2]) * rz;
                    const double b = cross2(rx, rz, p[0] - origin[0], p[2] - origin[2]);
                    a0 = std::min(a0, a), a1 = std::max(a1, a), b0 = std::min(b0, b), b1 = std::max(b1, b);
                }
            // A flight that turns is no ramp of four corners: its treads stay floors.
            bool straight = true;
            for (const Vec3& m : middles)
                straight =
                    straight && std::abs(cross2(rx, rz, m[0] - origin[0], m[2] - origin[2])) <= 0.25 * (b1 - b0) + 0.05;
            if (!straight) continue;
            // The ramp joins the floors the flight connects: its foot is the foot of the first riser at the height
            // of the floor below, its head the top of the last riser, on the edge of the floor above at that floor's
            // height. So the risers are what is counted, one more than the treads between the two floors; the plane
            // passes under the front of each tread and over its back, by a riser at most.
            const auto along = [&](const Vec3& p) { return (p[0] - origin[0]) * rx + (p[2] - origin[2]) * rz; };
            const auto beside = [&](double a, double tread_y, bool above) {
                // The floor just past that end of the flight, a riser lower (higher) than the tread there.
                Near best;
                int of = -1;
                for (const double b : {(b0 + b1) * 0.5, b0 * 0.75 + b1 * 0.25, b0 * 0.25 + b1 * 0.75}) {
                    const double x = origin[0] + rx * a - rz * b, z = origin[2] + rz * a + rx * b;
                    for (std::size_t i = 0; i < regions.size(); ++i) {
                        const Region& r = regions[i];
                        if (!r.keep || std::find(flight.begin(), flight.end(), static_cast<int>(i)) != flight.end())
                            continue;
                        const Near n = near_floor(r, x, z, 0.1);
                        if (!n.found) continue;
                        const double gain = above ? tread_y - n.height : n.height - tread_y;
                        if (gain < 0.04 || gain > 0.45) continue;
                        // The nearest in height: the ground at the foot, not a cellar under it.
                        if (!best.found || std::abs(n.height - tread_y) < std::abs(best.height - tread_y))
                            best = n, of = static_cast<int>(i);
                    }
                    if (best.found) break;
                }
                return std::pair<Near, int>{best, of};
            };
            const double first_y = middles.front()[1], last_y = middles.back()[1];
            const double rise = (first_y - last_y) / static_cast<double>(flight.size() - 1);
            int risers = static_cast<int>(flight.size()) - 1;
            double foot_y = first_y + rise, head_y = last_y;
            if (const auto [below, of] = beside(a0 - 0.05, first_y, false); below.found) foot_y = below.height;
            // A flight on ground of another model: its first riser is taken to be like the others.
            ++risers;
            if (const auto [above, of] = beside(a1 + 0.05, last_y, true); above.found) {
                head_y = above.height;
                ++risers;
                // Its head is the edge of that floor, not the back of the tread that may run a little under it.
                double edge = 1e30;
                for (const Vec3& p : regions[static_cast<std::size_t>(of)].outline) edge = std::min(edge, along(p));
                if (std::abs(edge - a1) < 0.1) a1 = edge;
            } else {
                // Nothing higher behind the last tread: it is the floor the flight comes up to, and stays one.
                const Region& top = regions[static_cast<std::size_t>(flight.back())];
                double front = 1e30;
                for (const Vec3& p : top.outline) front = std::min(front, along(p));
                a1 = front;
                flight.pop_back();
            }
            if (a1 - a0 < 0.1) continue;
            const double slope = (head_y - foot_y) / (a1 - a0);
            const auto corner = [&](double a, double b) {
                return Vec3{origin[0] + rx * a - rz * b, foot_y + slope * (a - a0), origin[2] + rz * a + rx * b};
            };
            Region ramp;
            ramp.outline = {corner(a0, b0), corner(a1, b0), corner(a1, b1), corner(a0, b1)};
            // Each corner takes the height of the floor it touches there: ground is not quite level from one corner
            // of the foot to the other.
            for (Vec3& c : ramp.outline) {
                double off = 0.03;
                const double y = c[1];
                for (std::size_t i = 0; i < regions.size(); ++i) {
                    const Region& r = regions[i];
                    if (!r.keep || std::find(flight.begin(), flight.end(), static_cast<int>(i)) != flight.end())
                        continue;
                    const Near n = near_floor(r, c[0], c[2], 0.1);
                    if (n.found && std::abs(n.height - y) < off) off = std::abs(n.height - y), c[1] = n.height;
                }
            }
            ramp.edges = {1, 0, 1, 0};
            Vec3 n{slope * rx, -1.0, slope * rz};
            const double len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            ramp.n = {n[0] / len, n[1] / len, n[2] / len};
            ramp.d = ramp.n[0] * ramp.outline[0][0] + ramp.n[1] * ramp.outline[0][1] + ramp.n[2] * ramp.outline[0][2];
            ramp.area = (a1 - a0) * (b1 - b0);
            ramp.measure();
            ramp.kind = FloorKind::Stairs;
            ramp.steps = risers;
            for (const int t : flight) {
                taken.insert(t);
                regions[static_cast<std::size_t>(t)].keep = false;
            }
            regions.push_back(std::move(ramp));
        }
    }

    // --- the kinds of the edges ---
    for (std::size_t i = 0; i < regions.size(); ++i) {
        Region& r = regions[i];
        if (!r.keep) continue;
        if (r.edges.size() == r.outline.size()) {
            if (!options.drop_edges) std::fill(r.edges.begin(), r.edges.end(), 0);
            continue;
        }
        r.edges.assign(r.outline.size(), 0);
        if (!options.drop_edges) continue;
        const double turn = plan_area(r.outline) > 0.0 ? 1.0 : -1.0;
        const double flat = std::hypot(r.n[0], r.n[2]);
        for (std::size_t e = 0; e < r.outline.size(); ++e) {
            const Vec3 &a = r.outline[e], &b = r.outline[(e + 1) % r.outline.size()];
            const double dx = b[0] - a[0], dz = b[2] - a[2];
            const double len = std::hypot(dx, dz);
            if (len < 1e-6) continue;
            if (r.kind == FloorKind::Ramp) {
                // The sides of a ramp run up the slope.
                if (std::abs(dx * r.n[0] + dz * r.n[2]) / (len * flat) > 0.7) r.edges[e] = 1;
                continue;
            }
            // A level floor's edge over a floor the engine would lift a walker from: he may fall off it, not rise.
            const double sx = (a[0] + b[0]) * 0.5 + dz / len * 0.2 * turn,
                         sz = (a[2] + b[2]) * 0.5 - dx / len * 0.2 * turn;
            if (r.holds(sx, sz)) continue;
            bool lower = false, level = false;
            for (std::size_t j = 0; j < regions.size(); ++j) {
                const Region& o = regions[j];
                if (j == i || !o.keep || !o.holds(sx, sz)) continue;
                const double gap = o.height(sx, sz) - a[1];
                level = level || std::abs(gap) <= options.step;
                lower = lower || (gap > options.step && gap <= kLift + 0.5);
            }
            if (lower && !level) r.edges[e] = 1;
        }
    }

    // --- walls: the model cut level a step over each floor ---
    std::vector<Segment> segments;
    if (options.walls) {
        std::vector<double> heights;
        for (const Region& r : regions) {
            if (!r.keep) continue;
            for (double h = r.lo_y; h < r.hi_y; h += 0.25) heights.push_back(h);
            heights.push_back(r.hi_y);
        }
        std::sort(heights.begin(), heights.end());
        heights.erase(std::unique(heights.begin(), heights.end(), [](double a, double b) { return b - a < 0.02; }),
                      heights.end());
        // Where a walker of the floors at `height` stands at a plan point: the highest floor the engine puts him
        // on. Nothing: no floor of that height is there.
        const auto stands = [&regions](double x, double z, double height) -> const Region* {
            const Region* on = nullptr;
            bool beside = false;
            for (const Region& r : regions) {
                if (!r.keep || !r.holds(x, z)) continue;
                const double y = r.height(x, z);
                beside = beside || std::abs(y - height) <= 0.13;
                if (y < height - kLift || y > height + 0.13) continue;
                if (on == nullptr || y < on->height(x, z)) on = &r;
            }
            return beside ? on : nullptr;
        };
        for (std::size_t h = 0; h < heights.size(); ++h) {
            // Never through a point: a cut through a corner gives no clean line.
            const double level = heights[h] - (options.step + 0.02) - 1e-7 * static_cast<double>(h + 1);
            for (const Tri& tri : tris) {
                if (tri.walk) continue;
                std::vector<Point> cut;
                double top = 1e30;
                for (std::size_t e = 0; e < 3; ++e) {
                    const Vec3 &p = point(tri.v[e]), &q = point(tri.v[(e + 1) % 3]);
                    top = std::min(top, p[1]);
                    if ((p[1] - level) * (q[1] - level) >= 0.0) continue;
                    const double t = (level - p[1]) / (q[1] - p[1]);
                    cut.push_back({p[0] + (q[0] - p[0]) * t, p[2] + (q[2] - p[2]) * t});
                }
                if (cut.size() != 2) continue;
                const double dx = cut[1][0] - cut[0][0], dz = cut[1][1] - cut[0][1];
                const double len = std::hypot(dx, dz);
                if (len < 1e-4) continue;
                bool wall = false;
                for (const double t : {0.1, 0.5, 0.9}) {
                    for (const double off : {-0.3, -0.05, 0.05, 0.3}) {
                        const double lx = cut[0][0] + dx * t, lz = cut[0][1] + dz * t;
                        const double x = lx + dz / len * off, z = lz - dx / len * off;
                        const Region* ground = stands(x, z, heights[h]);
                        if (ground == nullptr) continue;
                        // Taller than a step over the floor at its foot: a riser between two treads is not.
                        const double foot = ground->holds(lx, lz) ? ground->height(lx, lz) : ground->height(x, z);
                        if (foot - top > options.step) wall = true;
                    }
                }
                if (wall) segments.push_back(Segment{cut[0], cut[1], top + kTopSill});
            }
        }
    }

    // Pieces of one line become one piece.
    const double join = std::max(tolerance, 0.005);
    const auto merge_into = [join](Segment& s, const Segment& o) {
        const double dx = s.b[0] - s.a[0], dz = s.b[1] - s.a[1];
        const double len = std::hypot(dx, dz);
        if (len < 1e-9 || std::abs(s.top - o.top) > 0.5) return false;
        const double ux = dx / len, uz = dz / len;
        double t[2];
        const Point* ends[2] = {&o.a, &o.b};
        for (int k = 0; k < 2; ++k) {
            const double px = (*ends[k])[0] - s.a[0], pz = (*ends[k])[1] - s.a[1];
            if (std::abs(cross2(ux, uz, px, pz)) > join * 0.5) return false;
            t[k] = px * ux + pz * uz;
        }
        const double lo = std::min(t[0], t[1]), hi = std::max(t[0], t[1]);
        if (lo > len + join || hi < -join) return false;
        const Point a = s.a;
        const double from = std::min(lo, 0.0), to = std::max(hi, len);
        s.a = {a[0] + ux * from, a[1] + uz * from};
        s.b = {a[0] + ux * to, a[1] + uz * to};
        s.top = std::min(s.top, o.top);
        return true;
    };
    // The longest first: a short piece a little off the line joins it, not the other way round.
    std::sort(segments.begin(), segments.end(),
              [](const Segment& a, const Segment& b) { return a.length() > b.length(); });
    for (bool again = true; again;) {
        again = false;
        for (std::size_t i = 0; i < segments.size(); ++i) {
            if (segments[i].dead) continue;
            for (std::size_t j = i + 1; j < segments.size(); ++j) {
                if (segments[j].dead || !merge_into(segments[i], segments[j])) continue;
                segments[j].dead = true;
                again = true;
            }
        }
    }
    if (options.thin_walls > 0.0) {
        for (std::size_t i = 0; i < segments.size(); ++i) {
            for (std::size_t j = 0; j < segments.size(); ++j) {
                Segment &s = segments[i], &o = segments[j];
                if (i == j || s.dead || o.dead || o.length() > s.length() || (o.length() == s.length() && j < i))
                    continue;
                const double dx = s.b[0] - s.a[0], dz = s.b[1] - s.a[1];
                const double len = std::hypot(dx, dz), other = o.length();
                if (len < 1e-9 || other < 1e-9) continue;
                if (std::abs(cross2(dx, dz, o.b[0] - o.a[0], o.b[1] - o.a[1])) / (len * other) > 0.05) continue;
                if (std::abs(cross2(dx, dz, o.a[0] - s.a[0], o.a[1] - s.a[1])) / len > options.thin_walls) continue;
                const double t0 = ((o.a[0] - s.a[0]) * dx + (o.a[1] - s.a[1]) * dz) / len;
                const double t1 = ((o.b[0] - s.a[0]) * dx + (o.b[1] - s.a[1]) * dz) / len;
                const double shared = std::min(std::max(t0, t1), len) - std::max(std::min(t0, t1), 0.0);
                if (shared < other * 0.6) continue;
                s.top = std::min(s.top, o.top);
                o.dead = true;
            }
        }
    }
    std::erase_if(segments, [](const Segment& s) { return s.dead; });

    // --- lines of walls: the pieces joined end to end ---
    std::vector<Point> ends;
    const auto end_of = [&ends, join](const Point& p) {
        for (std::size_t i = 0; i < ends.size(); ++i)
            if (std::hypot(ends[i][0] - p[0], ends[i][1] - p[1]) <= join) return static_cast<int>(i);
        ends.push_back(p);
        return static_cast<int>(ends.size()) - 1;
    };
    struct Link {
        int a = 0, b = 0;
        double top = 0.0;
        bool used = false;
    };
    std::vector<Link> links;
    for (const Segment& s : segments) {
        const int a = end_of(s.a), b = end_of(s.b);
        if (a != b) links.push_back(Link{a, b, s.top});
    }
    std::vector<std::vector<int>> at(ends.size());
    for (std::size_t i = 0; i < links.size(); ++i) {
        at[static_cast<std::size_t>(links[i].a)].push_back(static_cast<int>(i));
        at[static_cast<std::size_t>(links[i].b)].push_back(static_cast<int>(i));
    }
    const auto walk = [&](int from, int first) {
        std::vector<int> line{from};
        double top = links[static_cast<std::size_t>(first)].top;
        const double height = top;
        int link = first, here = from;
        while (link >= 0) {
            Link& l = links[static_cast<std::size_t>(link)];
            l.used = true;
            top = std::min(top, l.top);
            here = l.a == here ? l.b : l.a;
            line.push_back(here);
            link = -1;
            if (here == from || at[static_cast<std::size_t>(here)].size() != 2) break;
            for (const int n : at[static_cast<std::size_t>(here)])
                if (!links[static_cast<std::size_t>(n)].used &&
                    std::abs(links[static_cast<std::size_t>(n)].top - height) <= 0.5)
                    link = n;
        }
        std::vector<Point> path;
        for (const int e : line) path.push_back(ends[static_cast<std::size_t>(e)]);
        std::vector<bool> keep(path.size(), false);
        keep.front() = keep.back() = true;
        const bool closed = line.size() > 3 && line.front() == line.back();
        if (closed) {
            // A closed line keeps its farthest point too, or it would fold flat.
            std::size_t far = 0;
            for (std::size_t i = 1; i + 1 < path.size(); ++i)
                if (std::hypot(path[i][0] - path[0][0], path[i][1] - path[0][1]) >
                    std::hypot(path[far][0] - path[0][0], path[far][1] - path[0][1]))
                    far = i;
            keep[far] = true;
            simplify_line(path, 0, far, tolerance, keep);
            simplify_line(path, far, path.size() - 1, tolerance, keep);
        } else {
            simplify_line(path, 0, path.size() - 1, tolerance, keep);
        }
        std::vector<Point> kept;
        double length = 0.0;
        for (std::size_t i = 0; i < path.size(); ++i)
            if (keep[i]) {
                if (!kept.empty()) length += std::hypot(path[i][0] - kept.back()[0], path[i][1] - kept.back()[1]);
                kept.push_back(path[i]);
            }
        if (length < std::max(0.05, tolerance * 2.0)) {
            ++out.tiny;
            return;
        }
        // A wall of the file holds 64 points: a longer line goes on in the next one, from the same point.
        for (std::size_t first_point = 0; first_point + 1 < kept.size(); first_point += kMaxWallPoints - 1) {
            Wall w;
            const std::size_t last = std::min(kept.size(), first_point + kMaxWallPoints);
            w.line.assign(kept.begin() + static_cast<std::ptrdiff_t>(first_point),
                          kept.begin() + static_cast<std::ptrdiff_t>(last));
            w.top = top;
            w.closed = closed && kept.size() <= kMaxWallPoints;
            out.walls.push_back(std::move(w));
        }
    };
    // Open lines from their loose ends and from the places where three meet, then the closed ones.
    for (std::size_t e = 0; e < ends.size(); ++e) {
        if (at[e].size() == 2) continue;
        for (const int l : at[e])
            if (!links[static_cast<std::size_t>(l)].used) walk(static_cast<int>(e), l);
    }
    for (std::size_t l = 0; l < links.size(); ++l)
        if (!links[l].used) walk(links[l].a, static_cast<int>(l));

    for (Region& r : regions) {
        if (!r.keep) continue;
        const bool wanted = r.kind == FloorKind::Level ? options.floors : options.ramps;
        if (!wanted) continue;
        out.floors.push_back(Floor{std::move(r.outline), std::move(r.edges), r.kind, r.steps});
    }
    return out;
}

}  // namespace sh::devtools::collision_gen
