// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The map editor's snapping to geometry (docs/modding/map-editor.md): the corner, the edge or the surface under the
// pointer of everything the view shows - the mod's meshes and models, the game's own pieces, the collision the mod
// adds - as the place a moved thing's grabbed corner goes to; and what is built on it: dropping to the floor,
// lining up, laying an edge on an edge, and the overlay of seams and gaps.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <imgui.h>

#include "features/tools/map_editor_internal.h"

namespace sh::tools::mapedit {

namespace {

constexpr double kReach = 60.0;         // metres from the camera within which things are snapped to
constexpr double kSameMetres = 0.0002;  // nearer than this two points are one (under a step of the game's 1/4096)

me::Vec3 add(const me::Vec3& a, const me::Vec3& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
me::Vec3 sub(const me::Vec3& a, const me::Vec3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
me::Vec3 mul(const me::Vec3& a, double k) { return {a[0] * k, a[1] * k, a[2] * k}; }
double dot(const me::Vec3& a, const me::Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
double length(const me::Vec3& a) { return std::sqrt(dot(a, a)); }
me::Vec3 cross(const me::Vec3& a, const me::Vec3& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
me::Vec3 unit(const me::Vec3& a) {
    const double l = length(a);
    return l > 1e-12 ? mul(a, 1.0 / l) : me::Vec3{0, 0, 0};
}
Vec3 v3(const me::Vec3& a) { return {a[0], a[1], a[2]}; }
me::Vec3 a3(const Vec3& a) { return {a.x, a.y, a.z}; }

// A thing's geometry in the world.
struct Soup {
    std::string key;
    std::shared_ptr<const WorldMesh> m;
    std::vector<char> skipped;  // by point: it is being moved
};

std::shared_ptr<const WorldMesh> collision_mesh(const me::Item& it) {
    auto out = std::make_shared<WorldMesh>();
    if (it.kind == me::Kind::Floor && !it.outline.empty()) {
        out->points = it.outline;
        const int n = static_cast<int>(it.outline.size());
        for (int i = 0; i < n; ++i) out->edges.push_back({i, (i + 1) % n});
        for (int i = 1; i + 1 < n; ++i) out->triangles.push_back({0, i, i + 1});
        return out;
    }
    if (it.kind == me::Kind::Floor && it.points.size() == 2) {
        const double x0 = it.points[0][0], z0 = it.points[0][1], x1 = it.points[1][0], z1 = it.points[1][1];
        out->points = {{x0, it.y, z0}, {x1, it.y, z0}, {x1, it.y, z1}, {x0, it.y, z1}};
        out->triangles = {{0, 1, 2}, {0, 2, 3}};
        out->edges = {{0, 1}, {1, 2}, {2, 3}, {3, 0}};
        return out;
    }
    if (it.kind == me::Kind::Wall && it.points.size() >= 2) {
        for (const me::Point& p : it.points) out->points.push_back({p[0], it.top, p[1]});
        for (int i = 0; i + 1 < static_cast<int>(it.points.size()); ++i) out->edges.push_back({i, i + 1});
        return out;
    }
    return nullptr;
}

bool box_near_pointer(const Box& box, float pixels) {
    if (!box.known) return true;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    float lo_x = 1e9f, lo_y = 1e9f, hi_x = -1e9f, hi_y = -1e9f;
    int seen = 0;
    for (int i = 0; i < 8; ++i) {
        float x = 0, y = 0;
        if (!project(
                {(i & 1) ? box.hi[0] : box.lo[0], (i & 2) ? box.hi[1] : box.lo[1], (i & 4) ? box.hi[2] : box.lo[2]}, &x,
                &y))
            continue;
        ++seen;
        lo_x = std::min(lo_x, x), lo_y = std::min(lo_y, y), hi_x = std::max(hi_x, x), hi_y = std::max(hi_y, y);
    }
    // A box partly behind the camera is around the viewer: it is looked through.
    if (seen < 8) return seen > 0;
    return mouse.x >= lo_x - pixels && mouse.x <= hi_x + pixels && mouse.y >= lo_y - pixels && mouse.y <= hi_y + pixels;
}

template <typename Wanted>
std::vector<Soup> gather(const SnapSkip& skip, const Wanted& wanted) {
    std::vector<Soup> out;
    const State& s = state();
    const auto moved = [&skip](const std::string& key) {
        return std::find(skip.keys.begin(), skip.keys.end(), key) != skip.keys.end();
    };
    const auto take_model = [&](const std::string& key) {
        if (moved(key) || !wanted(world_box(key))) return;
        Soup soup;
        soup.key = key;
        if (key == skip.mesh_key && skip.points != nullptr) {
            // The mesh being edited, by its own points: the moved ones are no place to snap to.
            soup.m = session_world_mesh(key);
            if (soup.m != nullptr) {
                soup.skipped.assign(soup.m->points.size(), 0);
                for (const int p : *skip.points)
                    if (p >= 0 && p < static_cast<int>(soup.skipped.size()))
                        soup.skipped[static_cast<std::size_t>(p)] = 1;
            }
        } else {
            soup.m = world_mesh(key);
        }
        if (soup.m != nullptr) out.push_back(std::move(soup));
    };
    if (doc() != nullptr)
        for (const me::Item& it : doc()->items()) {
            if (!layer_shows(it) && it.key != s.edit_key) continue;
            if (it.kind == me::Kind::Model) {
                take_model(it.key);
            } else if (!moved(it.key)) {
                if (std::shared_ptr<const WorldMesh> m = collision_mesh(it)) out.push_back({it.key, std::move(m), {}});
            }
        }
    const me::Vec3 eye = a3(camera_position());
    for (const Piece& piece : s.pieces)
        if (length(sub(piece.at.position, eye)) <= kReach) take_model(piece.key);
    return out;
}

bool usable(const Soup& s, int point) { return s.skipped.empty() || !s.skipped[static_cast<std::size_t>(point)]; }

// The point of the segment nearest to a ray, and how far along the segment it is.
me::Vec3 nearest_on_segment(const me::Vec3& a, const me::Vec3& b, const me::Vec3& o, const me::Vec3& d, double* t) {
    const me::Vec3 e = sub(b, a), w = sub(a, o);
    const double ee = dot(e, e), ed = dot(e, d), dd = dot(d, d), ew = dot(e, w), dw = dot(d, w);
    const double den = ee * dd - ed * ed;
    double at = den > 1e-12 ? (ed * dw - dd * ew) / den : 0.0;
    at = std::clamp(at, 0.0, 1.0);
    if (t != nullptr) *t = at;
    return add(a, mul(e, at));
}

double ray_triangle(const me::Vec3& p0, const me::Vec3& p1, const me::Vec3& p2, const me::Vec3& o, const me::Vec3& d) {
    const me::Vec3 e1 = sub(p1, p0), e2 = sub(p2, p0), h = cross(d, e2);
    const double det = dot(e1, h);
    if (std::abs(det) < 1e-12) return -1.0;
    const me::Vec3 t = sub(o, p0);
    const double u = dot(t, h) / det;
    const me::Vec3 q = cross(t, e1);
    const double v = dot(d, q) / det, at = dot(e2, q) / det;
    return u < 0.0 || v < 0.0 || u + v > 1.0 || at <= 1e-9 ? -1.0 : at;
}

float pixels_to(const me::Vec3& p, bool* seen) {
    float x = 0, y = 0;
    *seen = project(v3(p), &x, &y);
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    return std::hypot(x - mouse.x, y - mouse.y);
}

struct Seams {
    int open_edges = 0, joined = 0;
    std::vector<std::pair<me::Vec3, me::Vec3>> edges;  // open ones
    std::vector<me::Vec3> joined_at;
    std::vector<std::pair<me::Vec3, me::Vec3>> gaps;  // a border point and the near point it misses
};

Seams seams_of(const std::string& key, double tolerance) {
    Seams out;
    const std::shared_ptr<const WorldMesh> held = world_mesh(key);
    if (held == nullptr) return out;
    const WorldMesh& own = *held;
    // An edge of one triangle only is open. Points are told apart by place, since a model's mesh repeats a corner
    // for every picture that meets in it.
    std::map<std::array<long long, 3>, int> by_place;
    std::vector<int> place(own.points.size());
    for (std::size_t i = 0; i < own.points.size(); ++i) {
        const std::array<long long, 3> at{std::llround(own.points[i][0] / kSameMetres),
                                          std::llround(own.points[i][1] / kSameMetres),
                                          std::llround(own.points[i][2] / kSameMetres)};
        place[i] = by_place.try_emplace(at, static_cast<int>(i)).first->second;
    }
    std::map<std::pair<int, int>, int> uses;
    for (const std::array<int, 3>& t : own.triangles)
        for (int k = 0; k < 3; ++k) {
            const int a = place[static_cast<std::size_t>(t[static_cast<std::size_t>(k)])];
            const int b = place[static_cast<std::size_t>(t[static_cast<std::size_t>((k + 1) % 3)])];
            if (a != b) ++uses[{std::min(a, b), std::max(a, b)}];
        }
    std::set<int> border;
    for (const auto& [edge, count] : uses) {
        if (count != 1) continue;
        ++out.open_edges;
        out.edges.push_back(
            {own.points[static_cast<std::size_t>(edge.first)], own.points[static_cast<std::size_t>(edge.second)]});
        border.insert(edge.first);
        border.insert(edge.second);
    }
    if (border.empty()) return out;
    Box around;
    for (const int p : border) {
        const me::Vec3& at = own.points[static_cast<std::size_t>(p)];
        for (std::size_t a = 0; a < 3; ++a) {
            around.lo[a] = around.known ? std::min(around.lo[a], at[a]) : at[a];
            around.hi[a] = around.known ? std::max(around.hi[a], at[a]) : at[a];
        }
        around.known = true;
    }
    SnapSkip skip;
    skip.keys = {key};
    const std::vector<Soup> others = gather(skip, [&](const Box& box) {
        if (!box.known) return true;
        for (std::size_t a = 0; a < 3; ++a)
            if (box.lo[a] > around.hi[a] + tolerance || box.hi[a] < around.lo[a] - tolerance) return false;
        return true;
    });
    for (const int p : border) {
        const me::Vec3& at = own.points[static_cast<std::size_t>(p)];
        double best = tolerance;
        me::Vec3 near{};
        bool found = false;
        for (const Soup& other : others)
            for (const me::Vec3& q : other.m->points) {
                const double far = length(sub(q, at));
                if (far < best) best = far, near = q, found = true;
            }
        if (!found) continue;
        if (best < kSameMetres) {
            ++out.joined;
            out.joined_at.push_back(at);
        } else {
            out.gaps.push_back({at, near});
        }
    }
    return out;
}

struct SeamCache {
    std::string key;
    int age = 0;
    Seams seams;
};
SeamCache s_seams;

// Laying an edge on an edge: the mesh's edge waits for the click that names the other one.
struct MatchWait {
    bool on = false;
    std::string key;
    mesh::Edge edge{};
};
MatchWait s_match;

}  // namespace

bool geometry_snap_on() {
    const State& s = state();
    const ImGuiIO& io = ImGui::GetIO();
    const bool any = s.snap_vertex || s.snap_edge || s.snap_face;
    const bool held = ImGui::IsKeyDown(ImGuiKey_V) && !io.KeyCtrl && !io.WantTextInput;
    return any != held;
}

std::optional<SnapHit> snap_under_pointer(const SnapSkip& skip, int kinds) {
    const State& s = state();
    if (kinds == 0) {
        kinds = (s.snap_vertex ? 1 : 0) | (s.snap_edge ? 2 : 0) | (s.snap_face ? 4 : 0);
        // The key alone, with nothing chosen: corners and edges.
        if (kinds == 0) kinds = 3;
    }
    Vec3 ray_o, ray_d;
    if (!pointer_ray(&ray_o, &ray_d)) return std::nullopt;
    const me::Vec3 o = a3(ray_o), d = a3(ray_d);
    const float radius = static_cast<float>(s.snap_pixels) * ui_scale();
    const std::vector<Soup> soups = gather(skip, [radius](const Box& box) { return box_near_pointer(box, radius); });

    SnapHit best;
    float best_pixels = radius;
    if (kinds & 1) {
        for (const Soup& soup : soups)
            for (std::size_t i = 0; i < soup.m->points.size(); ++i) {
                if (!usable(soup, static_cast<int>(i))) continue;
                bool seen = false;
                const float far = pixels_to(soup.m->points[i], &seen);
                if (!seen || far >= best_pixels) continue;
                best_pixels = far;
                best = {soup.m->points[i], soup.m->points[i], soup.m->points[i], {0, -1, 0}, 1, soup.key};
            }
        if (best.kind != 0) return best;
    }
    if (kinds & 2) {
        for (const Soup& soup : soups)
            for (const std::pair<int, int>& e : soup.m->edges) {
                if (!usable(soup, e.first) || !usable(soup, e.second)) continue;
                const me::Vec3& a = soup.m->points[static_cast<std::size_t>(e.first)];
                const me::Vec3& b = soup.m->points[static_cast<std::size_t>(e.second)];
                double t = 0.0;
                me::Vec3 at = nearest_on_segment(a, b, o, d, &t);
                bool seen = false;
                float far = pixels_to(at, &seen);
                if (!seen || far >= best_pixels) continue;
                int kind = 2;
                // The middle of the edge holds the pointer a little before the rest of it.
                const me::Vec3 middle = mul(add(a, b), 0.5);
                bool middle_seen = false;
                if (pixels_to(middle, &middle_seen) < radius * 0.6f && middle_seen) at = middle, kind = 3;
                best_pixels = far;
                best = {at, a, b, {0, -1, 0}, kind, soup.key};
            }
        if (best.kind != 0) return best;
    }
    if (kinds & 4) {
        double nearest = 1e30;
        for (const Soup& soup : soups)
            for (const std::array<int, 3>& t : soup.m->triangles) {
                if (!usable(soup, t[0]) || !usable(soup, t[1]) || !usable(soup, t[2])) continue;
                const me::Vec3& p0 = soup.m->points[static_cast<std::size_t>(t[0])];
                const me::Vec3& p1 = soup.m->points[static_cast<std::size_t>(t[1])];
                const me::Vec3& p2 = soup.m->points[static_cast<std::size_t>(t[2])];
                const double at = ray_triangle(p0, p1, p2, o, d);
                if (at <= 0.0 || at >= nearest) continue;
                nearest = at;
                me::Vec3 normal = unit(cross(sub(p1, p0), sub(p2, p0)));
                if (dot(normal, d) > 0.0) normal = mul(normal, -1.0);
                const me::Vec3 point = add(o, mul(d, at));
                best = {point, point, point, normal, 4, soup.key};
            }
        if (best.kind != 0) return best;
    }
    return std::nullopt;
}

std::optional<SnapHit> nearest_vertex(const me::Vec3& to, double within, const SnapSkip& skip) {
    const std::vector<Soup> soups = gather(skip, [&](const Box& box) {
        if (!box.known) return true;
        for (std::size_t a = 0; a < 3; ++a)
            if (box.lo[a] > to[a] + within || box.hi[a] < to[a] - within) return false;
        return true;
    });
    SnapHit best;
    double best_far = within;
    for (const Soup& soup : soups)
        for (std::size_t i = 0; i < soup.m->points.size(); ++i) {
            if (!usable(soup, static_cast<int>(i))) continue;
            const double far = length(sub(soup.m->points[i], to));
            if (far >= best_far) continue;
            best_far = far;
            best = {soup.m->points[i], soup.m->points[i], soup.m->points[i], {0, -1, 0}, 1, soup.key};
        }
    return best.kind != 0 ? std::optional<SnapHit>(best) : std::nullopt;
}

void draw_snap_marker(Draw3D& d, const SnapHit& hit) {
    static const char* const kNames[] = {"", "corner", "edge", "middle of the edge", "surface"};
    const Color color = hit.kind == 1   ? Color{1.0f, 0.55f, 0.1f, 1.0f}
                        : hit.kind == 4 ? Color{0.4f, 0.8f, 1.0f, 1.0f}
                                        : Color{0.3f, 1.0f, 0.5f, 1.0f};
    if (hit.kind == 2 || hit.kind == 3) d.line(v3(hit.a), v3(hit.b), color, 3.0f);
    if (hit.kind == 4) d.line(v3(hit.point), v3(add(hit.point, mul(hit.normal, 0.4))), color, 2.0f);
    float x = 0, y = 0;
    if (!project(v3(hit.point), &x, &y)) return;
    ImDrawList* front = ImGui::GetForegroundDrawList();
    const float r = 7.0f * ui_scale();
    const ImU32 c = ImGui::ColorConvertFloat4ToU32(ImVec4(color.r, color.g, color.b, 1.0f));
    if (hit.kind == 1) {
        front->AddRect(ImVec2(x - r, y - r), ImVec2(x + r, y + r), c, 0.0f, 0, 2.5f);
    } else if (hit.kind == 3) {
        front->AddTriangle(ImVec2(x, y - r), ImVec2(x + r, y + r), ImVec2(x - r, y + r), c, 2.5f);
    } else {
        front->AddCircle(ImVec2(x, y), r, c, 16, 2.5f);
    }
    char text[160];
    std::snprintf(text, sizeof(text), "%s of %s  %.4f %.4f %.4f", kNames[hit.kind], hit.of.c_str(), hit.point[0],
                  hit.point[1], hit.point[2]);
    front->AddText(ImVec2(x + r + 4.0f, y - r), c, text);
}

std::vector<me::Vec3> corner_points(const std::vector<std::string>& keys) {
    std::vector<me::Vec3> out;
    for (const std::string& key : keys) {
        std::shared_ptr<const WorldMesh> m = world_mesh(key);
        if (m == nullptr)
            if (const me::Item* it = doc() != nullptr ? doc()->find(key) : nullptr; it != nullptr)
                m = collision_mesh(*it);
        if (m != nullptr) out.insert(out.end(), m->points.begin(), m->points.end());
    }
    return out;
}

std::optional<me::Vec3> nearest_on_screen(const std::vector<me::Vec3>& points, float within) {
    std::optional<me::Vec3> best;
    float best_far = within;
    for (const me::Vec3& p : points) {
        bool seen = false;
        const float far = pixels_to(p, &seen);
        if (seen && far < best_far) best_far = far, best = p;
    }
    return best;
}

std::optional<double> floor_below(const me::Vec3& from, const SnapSkip& skip) {
    const me::Vec3 o{from[0], from[1] - 0.02, from[2]}, d{0, 1, 0};  // y grows downward
    const std::vector<Soup> soups = gather(skip, [&](const Box& box) {
        return !box.known ||
               (box.lo[0] <= o[0] && box.hi[0] >= o[0] && box.lo[2] <= o[2] && box.hi[2] >= o[2] && box.hi[1] >= o[1]);
    });
    double nearest = 1e30;
    for (const Soup& soup : soups)
        for (const std::array<int, 3>& t : soup.m->triangles) {
            if (!usable(soup, t[0]) || !usable(soup, t[1]) || !usable(soup, t[2])) continue;
            const double at = ray_triangle(soup.m->points[static_cast<std::size_t>(t[0])],
                                           soup.m->points[static_cast<std::size_t>(t[1])],
                                           soup.m->points[static_cast<std::size_t>(t[2])], o, d);
            if (at > 0.0 && at < nearest) nearest = at;
        }
    if (nearest > 1e29) return std::nullopt;
    return nearest - 0.02;
}

Result<std::string> drop_to_floor(const std::vector<std::string>& keys) {
    using R = Result<std::string>;
    if (doc() == nullptr) return R::fail("no mod is chosen");
    std::vector<std::string> own;
    for (const std::string& key : keys)
        if (doc()->find(key) != nullptr) own.push_back(key);
    if (own.empty()) return R::fail("nothing of the mod is selected");
    SnapSkip skip;
    skip.keys = own;
    int moved = 0;
    std::string said;
    doc()->begin("drop to the floor");
    for (const std::string& key : own) {
        const std::vector<me::Vec3> points = corner_points({key});
        if (points.empty()) continue;
        // The lowest corners (y grows downward), each asked what is below it; the shortest way down is taken.
        double lowest = -1e30;
        for (const me::Vec3& p : points) lowest = std::max(lowest, p[1]);
        std::optional<double> fall;
        int asked = 0;
        for (const me::Vec3& p : points) {
            if (p[1] < lowest - 0.002 || ++asked > 64) continue;
            const std::optional<double> below = floor_below(p, skip);
            if (below && (!fall || *below < *fall)) fall = below;
        }
        if (!fall) continue;
        (void)doc()->translate(key, {0.0, *fall, 0.0});
        ++moved;
        char text[96];
        std::snprintf(text, sizeof(text), "%s%s down %.4f m", said.empty() ? "" : ", ", key.c_str(), *fall);
        said += text;
    }
    doc()->commit();
    if (moved == 0) return R::fail("nothing is below: no surface of the map or of the mod under the selection");
    return R::ok(said);
}

Result<std::string> align_keys(const std::vector<std::string>& keys, int axis, int mode) {
    using R = Result<std::string>;
    if (doc() == nullptr) return R::fail("no mod is chosen");
    if (keys.size() < 2)
        return R::fail("select two things or more: the last one selected is what the others line up to");
    if (axis < 0 || axis > 2 || mode < 0 || mode > 2) return R::fail("axis x, y or z; mode min, centre or max");
    const Box to = world_box(keys.back());
    if (!to.known) return R::fail(keys.back() + " has no known size yet");
    const auto a = static_cast<std::size_t>(axis);
    const auto of = [a, mode](const Box& b) {
        return mode == 0 ? b.lo[a] : mode == 2 ? b.hi[a] : (b.lo[a] + b.hi[a]) * 0.5;
    };
    int moved = 0;
    doc()->begin("align");
    for (std::size_t i = 0; i + 1 < keys.size(); ++i) {
        const Box box = world_box(keys[i]);
        if (!box.known || doc()->find(keys[i]) == nullptr) continue;
        me::Vec3 by{0, 0, 0};
        by[a] = of(to) - of(box);
        if (std::abs(by[a]) < 1e-12) continue;
        (void)doc()->translate(keys[i], by);
        ++moved;
    }
    doc()->commit();
    static const char* const kAxes[] = {"x", "y", "z"};
    static const char* const kModes[] = {"low side", "centre", "high side"};
    return R::ok("lined up " + std::to_string(moved) + " thing" + (moved == 1 ? "" : "s") + " by the " + kModes[mode] +
                 " on " + kAxes[axis] + " to " + keys.back());
}

Result<std::string> move_corner_to(const std::vector<std::string>& keys, const me::Vec3& from, const me::Vec3& to,
                                   double within) {
    using R = Result<std::string>;
    if (doc() == nullptr) return R::fail("no mod is chosen");
    std::vector<std::string> own;
    for (const std::string& key : keys)
        if (doc()->find(key) != nullptr) own.push_back(key);
    if (own.empty()) return R::fail("nothing of the mod is named");
    std::optional<me::Vec3> grabbed;
    double best = 1e30;
    for (const me::Vec3& p : corner_points(own))
        if (const double far = length(sub(p, from)); far < best) best = far, grabbed = p;
    if (!grabbed) return R::fail("the things have no corners to hold them by");
    SnapSkip skip;
    skip.keys = own;
    const std::optional<SnapHit> target = nearest_vertex(to, within, skip);
    if (!target) return R::fail("no corner of anything else within " + std::to_string(within) + " m of the point");
    const me::Vec3 by = sub(target->point, *grabbed);
    doc()->begin("snap to a corner");
    for (const std::string& key : own) (void)doc()->translate(key, by);
    doc()->commit();
    char text[200];
    std::snprintf(text, sizeof(text), "the corner %.4f %.4f %.4f went to the corner %.4f %.4f %.4f of %s",
                  (*grabbed)[0], (*grabbed)[1], (*grabbed)[2], target->point[0], target->point[1], target->point[2],
                  target->of.c_str());
    return R::ok(text);
}

json::Value seams_report(const std::string& key, double tolerance) {
    const Seams seams = seams_of(key, tolerance);
    json::Value out = json::Value::empty_object();
    out.set("key", json::Value::from_string(key));
    out.set("open_edges", json::Value::from_integer(seams.open_edges));
    out.set("border_points_joined", json::Value::from_integer(seams.joined));
    out.set("gaps", json::Value::from_integer(static_cast<std::int64_t>(seams.gaps.size())));
    json::Value list = json::Value::empty_array();
    for (std::size_t i = 0; i < seams.gaps.size() && i < 20; ++i) {
        json::Value gap = json::Value::empty_object();
        json::Value at = json::Value::empty_array(), near = json::Value::empty_array();
        for (std::size_t a = 0; a < 3; ++a) {
            at.array_mut().push_back(json::Value::from_real(seams.gaps[i].first[a]));
            near.array_mut().push_back(json::Value::from_real(seams.gaps[i].second[a]));
        }
        gap.set("point", std::move(at));
        gap.set("misses", std::move(near));
        gap.set("by", json::Value::from_real(length(sub(seams.gaps[i].first, seams.gaps[i].second))));
        list.array_mut().push_back(std::move(gap));
    }
    out.set("first_gaps", std::move(list));
    return out;
}

void draw_seams(Draw3D& d) {
    const State& s = state();
    if (!s.show_seams || doc() == nullptr) return;
    std::string key = s.edit_key;
    if (key.empty())
        for (const std::string& chosen : s.selection)
            if (const me::Item* it = doc()->find(chosen); it != nullptr && it->kind == me::Kind::Model) key = chosen;
    if (key.empty()) return;
    // Counted a few times a second: a drag shows its seam closing without the count holding the frame.
    if (s_seams.key != key || ++s_seams.age >= 8) {
        s_seams.key = key;
        s_seams.age = 0;
        s_seams.seams = seams_of(key, s.seam_tolerance);
    }
    const Seams& seams = s_seams.seams;
    for (const auto& [a, b] : seams.edges) d.line(v3(a), v3(b), {1.0f, 0.25f, 0.6f, 0.9f}, 2.0f);
    for (const me::Vec3& p : seams.joined_at) d.knob(v3(p), 4.0f, {0.3f, 1.0f, 0.4f, 1.0f});
    for (const auto& [at, near] : seams.gaps) {
        d.line(v3(at), v3(near), {1.0f, 0.15f, 0.15f, 1.0f}, 3.0f);
        d.knob(v3(at), 6.0f, {1.0f, 0.15f, 0.15f, 1.0f});
    }
    float x = 0, y = 0;
    if (!seams.edges.empty() && project(v3(seams.edges.front().first), &x, &y)) {
        char text[120];
        std::snprintf(text, sizeof(text), "%d open edges, %d border points joined, %zu gaps", seams.open_edges,
                      seams.joined, seams.gaps.size());
        d.label(v3(seams.edges.front().first), text, {1.0f, 0.5f, 0.8f, 1.0f});
    }
}

void match_edge_wait(const std::string& key, const mesh::Edge& edge) {
    s_match = {true, key, edge};
    state().status = "match edge: click the edge of another thing this edge is laid on (Esc leaves)";
}

bool match_edge_waiting() { return s_match.on; }

void match_edge_cancel() { s_match.on = false; }

bool match_edge_pick() {
    if (!s_match.on) return false;
    SnapSkip skip;
    skip.keys = {s_match.key};
    const std::optional<SnapHit> hit = snap_under_pointer(skip, 2);
    if (!hit) {
        state().status = "match edge: no edge of another thing under the pointer";
        return true;
    }
    s_match.on = false;
    const Result<std::string> done = match_edge(s_match.key, s_match.edge, hit->a, hit->b);
    state().status = done ? done.value() : done.error();
    return true;
}

void draw_match_edge(Draw3D& d) {
    if (!s_match.on) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        s_match.on = false;
        return;
    }
    SnapSkip skip;
    skip.keys = {s_match.key};
    if (const std::optional<SnapHit> hit = snap_under_pointer(skip, 2)) draw_snap_marker(d, *hit);
}

void draw_snap_rows() {
    State& s = state();
    ImGui::Checkbox("grid", &s.snap);
    ImGui::SameLine();
    ImGui::Checkbox("corners", &s.snap_vertex);
    ImGui::SameLine();
    ImGui::Checkbox("edges", &s.snap_edge);
    ImGui::SameLine();
    ImGui::Checkbox("surfaces", &s.snap_face);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "What a moved thing's grabbed corner is drawn to within the reach below: the corners, the\n"
            "edges (and their middles) and the surfaces of everything else - the mod's meshes and\n"
            "models, the game's own pieces, the mod's collision. The corner of the moved thing nearest\n"
            "to where the drag began is the one that lands there, at exactly the same coordinates.\n"
            "Hold V while dragging to turn this round for the drag; Ctrl does the same for the grid.");
    ImGui::SetNextItemWidth(90.0f * ui_scale());
    ImGui::SliderInt("reach, pixels", &s.snap_pixels, 4, 40);
    ImGui::Checkbox("weld a point laid on a point of its own mesh", &s.snap_weld);
    ImGui::Checkbox("show seams and gaps", &s.show_seams);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "Of the mesh being edited, or of the selected model: its open edges in pink, the border\n"
            "points that sit exactly on a point of something else in green, and in red the ones that\n"
            "are nearer than the tolerance and yet not on it - the gaps.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80.0f * ui_scale());
    ImGui::InputDouble("tolerance, m", &s.seam_tolerance, 0.0, 0.0, "%.3f");
    s.seam_tolerance = std::clamp(s.seam_tolerance, 0.001, 2.0);
    const auto run = [&s](const Result<std::string>& done) { s.status = done ? done.value() : done.error(); };
    if (ImGui::Button("drop to the floor")) run(drop_to_floor(s.selection));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "Moves each selected thing of the mod straight down until its lowest corner meets what is\n"
            "below it: a surface of the map, of another model, or a collision floor of the mod.");
    static int axis = 0;
    ImGui::TextUnformatted("line up to the last selected:");
    ImGui::SetNextItemWidth(60.0f * ui_scale());
    ImGui::Combo("##align_axis", &axis, "x\0y\0z\0");
    static const char* const kModes[] = {"low side", "centre", "high side"};
    for (int mode = 0; mode < 3; ++mode) {
        ImGui::SameLine();
        if (ImGui::Button(kModes[mode])) run(align_keys(s.selection, axis, mode));
    }
}

}  // namespace sh::tools::mapedit
