// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The collision tools of the map editor: floors of any outline drawn by clicks on the model and shaped by their
// corners (heights, ramps, the kinds of their edges), walls as chains of points, the move that puts one corner on
// another, and the panel of all of it.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <imgui.h>

#include "engine/log/log.h"
#include "engine/vfs/vfs_data_json.h"
#include "engine/world/added_collision.h"
#include "features/tools/map_editor_internal.h"

extern "C" const char* ShGameData_Path(void);

namespace sh::tools::mapedit {

namespace {

me::Vec3 sub(const me::Vec3& a, const me::Vec3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
me::Vec3 add(const me::Vec3& a, const me::Vec3& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
me::Vec3 mul(const me::Vec3& a, double k) { return {a[0] * k, a[1] * k, a[2] * k}; }
double dot(const me::Vec3& a, const me::Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
me::Vec3 cross(const me::Vec3& a, const me::Vec3& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
double length(const me::Vec3& a) { return std::sqrt(dot(a, a)); }
double level_gap(const me::Vec3& a, const me::Vec3& b) { return std::hypot(a[0] - b[0], a[2] - b[2]); }
Vec3 v3(const me::Vec3& a) { return {a[0], a[1], a[2]}; }
me::Vec3 a3(const Vec3& a) { return {a.x, a.y, a.z}; }

constexpr const char* kEdgeNames[] = {"step", "drop", "closed"};
constexpr Color kDropColor{1.0f, 0.75f, 0.1f, 1.0f};
constexpr Color kClosedColor{1.0f, 0.2f, 0.2f, 1.0f};
constexpr Color kRampColor{0.3f, 0.75f, 1.0f, 0.9f};
// The footstep materials by their number, named as gamedata/world/surfaces.json (and the mods') names them: what
// a floor's "ground" means. 12, no ground, is not a floor's.
const std::vector<std::string>& materials() {
    static std::vector<std::string> names;
    if (!names.empty()) return names;
    for (int i = 0; i < 12; ++i) names.push_back(std::to_string(i));
    const std::optional<std::string> text = ShVfs_ReadDataJsonText("world/surfaces.json", ShGameData_Path());
    const auto parsed = text ? json::parse(*text) : Result<json::Value>::fail("not read");
    const json::Value* surfaces = parsed ? parsed.value().find("surfaces") : nullptr;
    if (surfaces == nullptr || !surfaces->is_object()) return names;
    for (const auto& [name, record] : surfaces->members()) {
        const json::Value* material = record.find("material");
        if (material == nullptr || !material->is_number()) continue;
        const int at = static_cast<int>(material->number());
        if (at >= 0 && at < 12) names[static_cast<std::size_t>(at)] = std::to_string(at) + " " + name;
    }
    names[0] += " (a walker keeps the height he had)";
    return names;
}

struct Shaping {
    std::string key;        // the floor whose corners are chosen
    std::set<int> corners;  // chosen corners
    int edge = -1;          // or one edge (from this corner to the next)
    int pick_height = 0;    // 1: the next click on the model gives the chosen corners its height
    std::string join;       // a wall waiting for the click on another wall's end
    std::string extend;     // a wall the next drawn line continues
    bool extend_front = false;
    int level = 0;              // corners not level: 0 ask, 1 lowest, 2 highest, 3 average, 4 a ramp through them
    std::vector<me::Vec3> ask;  // corners waiting for that answer
    bool ask_rectangle = false;
    int ramp_sides = 1;  // the two side edges of a new ramp: 0 a step, 1 a drop, 2 closed
};
Shaping s_shape;

struct CornerDrag {
    bool on = false;
    bool up = false;
    std::string key;
    std::vector<int> moved;
    std::vector<me::Vec3> start;
    me::Vec3 pivot{};
    double start_up = 0.0;
    int gesture = 0;
};
CornerDrag s_drag;

const me::Item* chosen_item(me::Kind kind) {
    const State& s = state();
    if (doc() == nullptr || s.selection.size() != 1) return nullptr;
    const me::Item* it = doc()->find(s.selection[0]);
    return it != nullptr && it->kind == kind ? it : nullptr;
}

bool is_level(const std::vector<me::Vec3>& c) {
    double lo = c[0][1], hi = c[0][1];
    for (const me::Vec3& p : c) lo = std::min(lo, p[1]), hi = std::max(hi, p[1]);
    return hi - lo < 0.005;
}

// The cut of an outline into triangles, as the game will cut it.
std::vector<std::array<int, 3>> triangles(const std::vector<me::Vec3>& c) {
    std::vector<std::array<std::int32_t, 3>> q;
    for (const me::Vec3& p : c)
        q.push_back({static_cast<std::int32_t>(p[0] * 4096.0), static_cast<std::int32_t>(p[1] * 4096.0),
                     static_cast<std::int32_t>(p[2] * 4096.0)});
    return sh::world::triangles_of_outline(q);
}

double area_xz(const std::vector<me::Vec3>& c) {
    double area = 0.0;
    for (std::size_t i = 0; i < c.size(); ++i) {
        const me::Vec3 &a = c[i], &b = c[(i + 1) % c.size()];
        area += a[0] * b[2] - b[0] * a[2];
    }
    return area * 0.5;
}

std::optional<me::Vec3> model_point(const Pick& pick, const SnapSkip& skip = {}) {
    if (geometry_snap_on())
        if (const std::optional<SnapHit> hit = snap_under_pointer(skip)) return hit->point;
    return tool_click_point(pick);
}

void shape_to(const me::Item& it, std::vector<me::Vec3> corners, std::vector<int> edges, const char* label,
              int gesture = 0) {
    doc()->begin(label, gesture);
    const Result<void> done = doc()->set_outline(it.key, corners, edges, label);
    doc()->commit();
    if (!done) state().status = done.error();
}

Result<std::string> lay_floor(const std::vector<me::Vec3>& corners, const std::vector<int>& edges = {}) {
    doc()->begin_group("add a floor");
    const Result<std::string> added = doc()->add_floor_outline(corners);
    if (added && edges.size() == corners.size()) (void)doc()->set_outline(added.value(), corners, edges);
    if (added) give_ground_material(added.value());
    doc()->end_group();
    if (added) {
        // Its corners are handles of the plain tools.
        set_tool(Tool::Move);
        select({added.value()});
        state().status = "added " + added.value() + ": " + std::to_string(corners.size()) + " corners, " +
                         (is_level(corners) ? "level" : "a ramp") + "; its corners are handles (the Collision panel)";
    } else {
        state().status = added.error();
    }
    return added;
}

// The corners as the answer to "not level" makes them.
std::vector<me::Vec3> levelled(std::vector<me::Vec3> c, int how, bool rectangle) {
    double lo = c[0][1], hi = c[0][1], mean = 0.0;
    for (const me::Vec3& p : c) lo = std::min(lo, p[1]), hi = std::max(hi, p[1]), mean += p[1] / c.size();
    // y grows down: the lowest place is the greatest y.
    if (how >= 1 && how <= 3)
        for (me::Vec3& p : c) p[1] = how == 1 ? hi : how == 2 ? lo : mean;
    if (rectangle) {
        const me::Vec3 a = c[0], b = c[1];
        // Two clicks: a ramp rises along the longer side, from the first click's height to the second's.
        const bool along_x = std::abs(b[0] - a[0]) >= std::abs(b[2] - a[2]);
        c = {{a[0], a[1], a[2]},
             {b[0], along_x ? b[1] : a[1], a[2]},
             {b[0], b[1], b[2]},
             {a[0], along_x ? a[1] : b[1], b[2]}};
    }
    return c;
}

void finish_corners(std::vector<me::Vec3> c, bool rectangle) {
    if (!is_level(c) && s_shape.level == 0) {
        s_shape.ask = std::move(c);
        s_shape.ask_rectangle = rectangle;
        return;
    }
    (void)lay_floor(levelled(std::move(c), is_level(c) ? 1 : s_shape.level, rectangle));
}

void draw_level_question() {
    if (s_shape.ask.empty()) return;
    const ImGuiViewport* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    bool open = true;
    if (ImGui::Begin("The corners are not level", &open,
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking)) {
        double lo = s_shape.ask[0][1], hi = lo;
        for (const me::Vec3& p : s_shape.ask) lo = std::min(lo, p[1]), hi = std::max(hi, p[1]);
        ImGui::Text("The clicked corners differ by %.2f m in height. The floor is:", hi - lo);
        int how = 0;
        if (ImGui::Button("level at the lowest corner")) how = 1;
        if (ImGui::Button("level at the highest corner")) how = 2;
        if (ImGui::Button("level at their average")) how = 3;
        if (ImGui::Button("a ramp through them (each corner keeps its height)")) how = 4;
        ImGui::TextDisabled("The Collision panel can fix the answer for the next floors.");
        if (how != 0) {
            (void)lay_floor(levelled(std::exchange(s_shape.ask, {}), how, s_shape.ask_rectangle));
        }
    }
    ImGui::End();
    if (!open) s_shape.ask.clear();
}

// The corner numbers the handles move: the chosen corners, or the two of the chosen edge.
std::vector<int> moved_corners(const me::Item& it) {
    std::vector<int> out(s_shape.corners.begin(), s_shape.corners.end());
    const int n = static_cast<int>(it.outline.size());
    if (out.empty() && s_shape.edge >= 0 && s_shape.edge < n) out = {s_shape.edge, (s_shape.edge + 1) % n};
    std::erase_if(out, [n](int i) { return i < 0 || i >= n; });
    return out;
}

me::Vec3 middle_of(const me::Item& it, const std::vector<int>& which) {
    me::Vec3 m{};
    for (const int i : which) m = add(m, mul(it.outline[static_cast<std::size_t>(i)], 1.0 / which.size()));
    return m;
}

void forget_shape(const std::string& key) {
    if (s_shape.key == key) return;
    s_shape.key = key;
    s_shape.corners.clear();
    s_shape.edge = -1;
    s_shape.pick_height = 0;
}

void set_heights(const me::Item& it, const std::vector<int>& which, const std::function<double(double)>& fn,
                 const char* label, int gesture = 0) {
    std::vector<me::Vec3> c = it.outline;
    for (const int i : which) c[static_cast<std::size_t>(i)][1] = fn(c[static_cast<std::size_t>(i)][1]);
    shape_to(it, std::move(c), it.edges, label, gesture);
}

// The height of a floor at a plan point; nothing where it has no ground.
std::optional<double> floor_height_at(const me::Item& it, double x, double z) {
    const std::vector<me::Vec3> c = floor_corners(it);
    const std::vector<std::array<int, 3>> cut =
        it.outline.empty() ? std::vector<std::array<int, 3>>{{0, 1, 2}, {0, 2, 3}} : triangles(c);
    for (const std::array<int, 3>& t : cut) {
        const me::Vec3 &p = c[static_cast<std::size_t>(t[0])], &q = c[static_cast<std::size_t>(t[1])],
                       &r = c[static_cast<std::size_t>(t[2])];
        const double det = (q[0] - p[0]) * (r[2] - p[2]) - (r[0] - p[0]) * (q[2] - p[2]);
        if (std::abs(det) < 1e-12) continue;
        const double u = ((x - p[0]) * (r[2] - p[2]) - (r[0] - p[0]) * (z - p[2])) / det;
        const double v = ((q[0] - p[0]) * (z - p[2]) - (x - p[0]) * (q[2] - p[2])) / det;
        if (u < -1e-9 || v < -1e-9 || u + v > 1.0 + 1e-9) continue;
        return p[1] + (q[1] - p[1]) * u + (r[1] - p[1]) * v;
    }
    return std::nullopt;
}

// A place on the border of another floor.
struct BorderPlace {
    me::Vec3 at{};
    double off = 0.0;     // how far in plan
    bool corner = false;  // it is a corner of that floor
    std::string of;
};

// The place on the other floors' borders nearest in plan to (x, z), within `reach`.
std::optional<BorderPlace> border_place(const std::string& but, double x, double z, double reach) {
    std::optional<BorderPlace> best;
    for (const me::Item& o : doc()->items()) {
        if (o.kind != me::Kind::Floor || o.key == but || o.points.size() != 2) continue;
        if (x < o.points[0][0] - reach || x > o.points[1][0] + reach || z < o.points[0][1] - reach ||
            z > o.points[1][1] + reach)
            continue;
        const std::vector<me::Vec3> c = floor_corners(o);
        for (std::size_t i = 0; i < c.size(); ++i) {
            const me::Vec3 &a = c[i], &b = c[(i + 1) % c.size()];
            const double dx = b[0] - a[0], dz = b[2] - a[2];
            const double len2 = dx * dx + dz * dz;
            double t = len2 > 0.0 ? std::clamp(((x - a[0]) * dx + (z - a[2]) * dz) / len2, 0.0, 1.0) : 0.0;
            // A place a hair from a corner is that corner.
            if (t * std::sqrt(len2) < 0.02) t = 0.0;
            if ((1.0 - t) * std::sqrt(len2) < 0.02) t = 1.0;
            const me::Vec3 at = add(a, mul(sub(b, a), t));
            const double off = std::hypot(at[0] - x, at[2] - z);
            if (off > reach || (best && off >= best->off)) continue;
            best = BorderPlace{at, off, t == 0.0 || t == 1.0, o.key};
        }
    }
    return best;
}

// The floor a walker at the corner would come from: the highest other floor under it, or the nearest border.
std::optional<double> floor_under(const std::string& but, const me::Vec3& corner) {
    std::optional<double> under;
    for (const me::Item& o : doc()->items()) {
        if (o.kind != me::Kind::Floor || o.key == but || o.points.size() != 2) continue;
        const std::optional<double> y = floor_height_at(o, corner[0], corner[2]);
        // Not a floor well over the corner (a landing above the foot of its own stairs).
        if (!y || *y < corner[1] - 0.5) continue;
        if (!under || *y < *under) under = y;
    }
    if (under) return under;
    if (const std::optional<BorderPlace> near = border_place(but, corner[0], corner[2], 0.15)) return near->at[1];
    return std::nullopt;
}

// The corners the height buttons work on: the chosen ones, or with none chosen the lower end of a ramp (its two
// lowest neighbours; y grows downward).
std::vector<int> corners_to_seat(const me::Item& it, const std::vector<int>& chosen) {
    if (!chosen.empty()) return chosen;
    const int n = static_cast<int>(it.outline.size());
    int best = 0;
    double low = -1e30;
    for (int i = 0; i < n; ++i) {
        const double y =
            it.outline[static_cast<std::size_t>(i)][1] + it.outline[static_cast<std::size_t>((i + 1) % n)][1];
        if (y > low) low = y, best = i;
    }
    return {best, (best + 1) % n};
}

void sit_on_floor_below(const me::Item& it, const std::vector<int>& chosen) {
    std::vector<me::Vec3> c = it.outline;
    int moved = 0, none = 0;
    double most = 0.0;
    for (const int i : corners_to_seat(it, chosen)) {
        me::Vec3& p = c[static_cast<std::size_t>(i)];
        const std::optional<double> y = floor_under(it.key, p);
        if (!y) {
            ++none;
            continue;
        }
        most = std::max(most, std::abs(*y - p[1]));
        moved += std::abs(*y - p[1]) > 1e-9 ? 1 : 0;
        p[1] = *y;
    }
    if (moved > 0) shape_to(it, std::move(c), it.edges, "sit on the floor below");
    char text[160];
    std::snprintf(text, sizeof(text), "%d corner(s) put on the floor below (by up to %.1f mm)%s", moved, most * 1000.0,
                  none > 0 ? "; a corner has no other floor under it" : "");
    state().status = text;
}

void match_neighbour(const me::Item& it, std::vector<int> chosen) {
    if (chosen.empty())
        for (int i = 0; i < static_cast<int>(it.outline.size()); ++i) chosen.push_back(i);
    std::vector<me::Vec3> c = it.outline;
    int moved = 0;
    double most = 0.0;
    for (const int i : chosen) {
        me::Vec3& p = c[static_cast<std::size_t>(i)];
        const std::optional<BorderPlace> near = border_place(it.key, p[0], p[2], 0.25);
        if (!near) continue;
        // On a corner of the neighbour the two become one place; along its edge only the height is taken.
        const me::Vec3 to = near->corner && near->off <= 0.05 ? near->at : me::Vec3{p[0], near->at[1], p[2]};
        const double by = length(sub(to, p));
        if (by < 1e-9) continue;
        most = std::max(most, by);
        p = to;
        ++moved;
    }
    if (moved > 0) shape_to(it, std::move(c), it.edges, "match the neighbour");
    char text[160];
    std::snprintf(text, sizeof(text), "%d corner(s) matched with the floor beside (by up to %.1f mm)", moved,
                  most * 1000.0);
    state().status = text;
}

// "drop" where a walker must not be lifted onto the floor from its side: the sides of a ramp, and every other edge
// with ground more than a step lower beside it.
void skirt_edges(const me::Item& it) {
    const std::size_t n = it.outline.size();
    std::vector<int> e = it.edges;
    double lo = it.outline[0][1], hi = lo;
    for (const me::Vec3& p : it.outline) lo = std::min(lo, p[1]), hi = std::max(hi, p[1]);
    const double turn = area_xz(it.outline) > 0.0 ? 1.0 : -1.0;
    int drops = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const me::Vec3 &a = it.outline[i], &b = it.outline[(i + 1) % n];
        const bool side = hi - lo > 0.02 && std::abs(a[1] - b[1]) > (hi - lo) * 0.3;
        if ((side || edge_over_lower_ground(it.key, a, b, turn)) && e[i] == 0) e[i] = 1, ++drops;
    }
    if (drops > 0) shape_to(it, it.outline, std::move(e), "skirt");
    state().status = drops > 0 ? std::to_string(drops) +
                                     " edge(s) made a drop: a wall under the edge, as high as "
                                     "the edge, that follows its corners"
                               : "no edge needs it: no side of a ramp and no edge over lower ground is a step";
}

// What a dragged corner snaps to among the mod's collision: a corner of another floor or a point of a wall first,
// else the edge of a floor under the pointer. `height`: the place has a height of its own (a wall's point has none).
struct CollisionSnap {
    me::Vec3 at{};
    bool height = false;
    const char* what = "";
};
std::optional<CollisionSnap> collision_snap(const std::string& but, double level) {
    std::optional<CollisionSnap> edge;
    for (const me::Item& o : doc()->items()) {
        if (o.key == but || !layer_shows(o)) continue;
        if (o.kind == me::Kind::Wall) {
            for (const me::Point& p : o.points)
                for (const double y : {level, o.top})
                    if (near_pointer({p[0], y, p[1]}, 11.0f))
                        return CollisionSnap{{p[0], level, p[1]}, false, "a wall's point"};
            continue;
        }
        if (o.kind != me::Kind::Floor || o.points.size() != 2) continue;
        const std::vector<me::Vec3> c = floor_corners(o);
        for (std::size_t i = 0; i < c.size(); ++i) {
            const me::Vec3 &a = c[i], &b = c[(i + 1) % c.size()];
            if (near_pointer(v3(a), 11.0f)) return CollisionSnap{a, true, "a floor's corner"};
            if (edge || !near_pointer_line(v3(a), v3(b), 7.0f)) continue;
            const std::optional<me::Vec3> at = pointer_on_level((a[1] + b[1]) * 0.5);
            if (!at) continue;
            const me::Vec3 e = sub(b, a);
            const double t =
                std::clamp(dot(sub(*at, a), {e[0], 0.0, e[2]}) / std::max(e[0] * e[0] + e[2] * e[2], 1e-9), 0.0, 1.0);
            edge = CollisionSnap{add(a, mul(e, t)), true, "a floor's edge"};
        }
    }
    return edge;
}

// The corners of the mod's floors that almost meet another floor: a step or a gap too small to be meant.
struct Mismatch {
    me::Vec3 at{}, to{};
    double step = 0.0, gap = 0.0;
};
const std::vector<Mismatch>& floor_mismatches() {
    static std::vector<Mismatch> found;
    static std::uint32_t revision = ~0u;
    static const me::Document* of = nullptr;
    if (of == doc() && revision == doc()->revision()) return found;
    of = doc();
    revision = doc()->revision();
    found.clear();
    for (const me::Item& it : doc()->items()) {
        if (it.kind != me::Kind::Floor || it.points.size() != 2) continue;
        for (const me::Vec3& p : floor_corners(it)) {
            const std::optional<BorderPlace> near = border_place(it.key, p[0], p[2], 0.03);
            if (!near) {
                // Away from any border: a corner that floats or sinks a little at the floor it stands on.
                const std::optional<double> under = floor_under(it.key, p);
                if (under && std::abs(*under - p[1]) >= 0.0005 && std::abs(*under - p[1]) < 0.05)
                    found.push_back(Mismatch{p, {p[0], *under, p[2]}, std::abs(*under - p[1]), 0.0});
                continue;
            }
            const double step = std::abs(near->at[1] - p[1]);
            if (step >= 0.05 || (step < 0.0005 && near->off < 0.0005)) continue;
            found.push_back(Mismatch{p, near->at, step, near->off});
        }
    }
    return found;
}

void draw_mismatches(Draw3D& d) {
    const Color pink{1.0f, 0.2f, 0.8f, 1.0f};
    for (const Mismatch& m : floor_mismatches()) {
        d.knob(v3(m.at), 6.0f, pink);
        d.line(v3(m.at), v3(m.to), pink, 3.0f);
        char text[64];
        if (m.step >= 0.0005 && m.gap >= 0.0005) {
            std::snprintf(text, sizeof(text), "step %.1f mm, gap %.1f mm", m.step * 1000.0, m.gap * 1000.0);
        } else if (m.step >= 0.0005) {
            std::snprintf(text, sizeof(text), "step %.1f mm", m.step * 1000.0);
        } else {
            std::snprintf(text, sizeof(text), "gap %.1f mm", m.gap * 1000.0);
        }
        d.label(v3(add(m.at, {0.0, -0.08, 0.0})), text, pink);
    }
}

void add_corner_on_edge(const me::Item& it, int edge, const me::Vec3& at) {
    std::vector<me::Vec3> c = it.outline;
    std::vector<int> e = it.edges;
    c.insert(c.begin() + edge + 1, at);
    e.insert(e.begin() + edge + 1, e[static_cast<std::size_t>(edge)]);
    shape_to(it, std::move(c), std::move(e), "add corner");
    s_shape.corners = {edge + 1};
    s_shape.edge = -1;
}

void delete_corners(const me::Item& it, const std::vector<int>& which) {
    std::vector<me::Vec3> c;
    std::vector<int> e;
    for (int i = 0; i < static_cast<int>(it.outline.size()); ++i) {
        if (std::find(which.begin(), which.end(), i) != which.end()) continue;
        c.push_back(it.outline[static_cast<std::size_t>(i)]);
        e.push_back(it.edges[static_cast<std::size_t>(i)]);
    }
    if (c.size() < 3) {
        state().status = "a floor keeps at least 3 corners";
        return;
    }
    shape_to(it, std::move(c), std::move(e), "delete corner");
    s_shape.corners.clear();
}

void split_floor(const me::Item& it, int a, int b) {
    const int n = static_cast<int>(it.outline.size());
    if (a > b) std::swap(a, b);
    if (b - a < 2 || (a == 0 && b == n - 1)) {
        state().status = "split: choose two corners that are not neighbours; the cut runs between them";
        return;
    }
    std::vector<me::Vec3> one, two;
    std::vector<int> one_edges, two_edges;
    for (int i = a; i <= b; ++i) {
        one.push_back(it.outline[static_cast<std::size_t>(i)]);
        one_edges.push_back(i == b ? 0 : it.edges[static_cast<std::size_t>(i)]);
    }
    for (int i = b; i != a; i = (i + 1) % n) {
        two.push_back(it.outline[static_cast<std::size_t>(i)]);
        two_edges.push_back(it.edges[static_cast<std::size_t>(i)]);
    }
    two.push_back(it.outline[static_cast<std::size_t>(a)]);
    two_edges.push_back(0);
    const std::string key = it.key;
    const int ground = it.number;
    doc()->begin_group("split a floor");
    (void)doc()->set_outline(key, one, one_edges, "split");
    const Result<std::string> added = doc()->add_floor_outline(two);
    if (added) {
        (void)doc()->set_outline(added.value(), two, two_edges, "split");
        if (ground != 0) (void)doc()->set_number(added.value(), "ground", ground);
    }
    doc()->end_group();
    s_shape.corners.clear();
    state().status = added ? "split in two: " + key + " and " + added.value() : added.error();
}

void merge_floors(const me::Item& first, const me::Item& second) {
    std::vector<me::Vec3> a = first.outline, b = second.outline;
    std::vector<int> ae = first.edges, be = second.edges;
    // Both the same way round, so the side they share runs against itself.
    const auto turn_round = [](std::vector<me::Vec3>& c, std::vector<int>& e) {
        std::reverse(c.begin(), c.end());
        std::reverse(e.begin(), e.end());
        std::rotate(e.begin(), e.begin() + 1, e.end());
    };
    if (area_xz(a) < 0.0) turn_round(a, ae);
    if (area_xz(b) < 0.0) turn_round(b, be);
    const int n = static_cast<int>(a.size()), m = static_cast<int>(b.size());
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < m; ++j) {
            if (length(sub(a[static_cast<std::size_t>((i + 1) % n)], b[static_cast<std::size_t>(j)])) > 0.02 ||
                length(sub(a[static_cast<std::size_t>(i)], b[static_cast<std::size_t>((j + 1) % m)])) > 0.02)
                continue;
            std::vector<me::Vec3> c;
            std::vector<int> e;
            for (int k = 1; k <= n; ++k) {
                const int at = (i + k) % n;
                c.push_back(a[static_cast<std::size_t>(at)]);
                e.push_back(k == n ? be[static_cast<std::size_t>((j + 1) % m)] : ae[static_cast<std::size_t>(at)]);
            }
            for (int k = 2; k < m; ++k) {
                const int at = (j + k) % m;
                c.push_back(b[static_cast<std::size_t>(at)]);
                e.push_back(be[static_cast<std::size_t>(at)]);
            }
            if (c.size() > 32) {
                state().status = "merge: more than 32 corners together";
                return;
            }
            const std::string keep = first.key, gone = second.key;
            doc()->begin_group("merge floors");
            (void)doc()->set_outline(keep, c, e, "merge");
            (void)doc()->remove(gone);
            doc()->end_group();
            select({keep});
            state().status = "merged into " + keep + " (" + std::to_string(c.size()) + " corners)";
            return;
        }
    }
    state().status = "merge: the two floors share no side (two corners of one on two of the other, within 2 cm)";
}

// The wall end (0 its first point, 1 its last) nearest to the pointer, of a wall other than `but`.
std::optional<std::pair<std::string, int>> wall_end_under_pointer(const std::string& but) {
    for (const me::Item& it : doc()->items()) {
        if (it.kind != me::Kind::Wall || it.key == but || it.points.size() < 2 || !layer_shows(it)) continue;
        for (const int end : {0, 1}) {
            const me::Point& p = end == 0 ? it.points.front() : it.points.back();
            if (near_pointer({p[0], it.top, p[1]}, 14.0f)) return std::make_pair(it.key, end);
        }
    }
    return std::nullopt;
}

void join_walls(const me::Item& a, const me::Item& b, int b_end) {
    // The clicked end of the other wall goes to the nearer end of this one.
    const me::Point& target = b_end == 0 ? b.points.front() : b.points.back();
    const auto gap = [&target](const me::Point& p) { return std::hypot(p[0] - target[0], p[1] - target[1]); };
    std::vector<me::Point> line = a.points, other = b.points;
    if (gap(line.front()) < gap(line.back())) std::reverse(line.begin(), line.end());
    if (b_end != 0) std::reverse(other.begin(), other.end());
    if (gap(line.back()) < 0.02) other.erase(other.begin());
    line.insert(line.end(), other.begin(), other.end());
    const std::string keep = a.key, gone = b.key;
    doc()->begin_group("join walls");
    const Result<void> done = doc()->set_points(keep, line);
    if (done) (void)doc()->remove(gone);
    doc()->end_group();
    select({keep});
    state().status = done ? "joined: one wall of " + std::to_string(line.size()) + " points" : done.error();
}

void split_wall(const me::Item& it, int at) {
    if (at <= 0 || at + 1 >= static_cast<int>(it.points.size())) {
        state().status = "split: a point inside the wall, not one of its ends";
        return;
    }
    const std::vector<me::Point> one(it.points.begin(), it.points.begin() + at + 1);
    const std::vector<me::Point> two(it.points.begin() + at, it.points.end());
    const std::string key = it.key;
    const double top = it.top;
    doc()->begin_group("split a wall");
    (void)doc()->set_points(key, one);
    const Result<std::string> added = doc()->add_wall(two, top);
    doc()->end_group();
    state().status =
        added ? "split in two: " + key + " and " + added.value() + " (they share the point)" : added.error();
}

void combo_tools() {
    State& s = state();
    const auto button = [&s](const char* label, Tool tool, const char* tip) {
        const bool on = s.tool == tool;
        if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        if (ImGui::Button(label)) set_tool(on ? Tool::Move : tool);
        if (on) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    };
    button("draw a floor", Tool::CollisionFloor,
           "Click its corners on the model: each click takes the place and the height of the corner, edge or\n"
           "surface under the pointer. Enter (or a double click) ends: two clicks are a rectangle, more an outline.");
    ImGui::SameLine();
    button("ramp between two edges", Tool::FloorRamp,
           "Click the bottom edge of the stairs on the model, then the top edge: a ramp as wide as the edges.");
    button("draw a wall", Tool::CollisionWall, "Click its line on the ground; Enter ends.");
    ImGui::SameLine();
    button("corner onto corner", Tool::Meet,
           "Click a corner of what is selected, then the corner it has to meet: the whole selection moves\n"
           "so the two are one place, and keeps its shape. Floors, walls and models.");
    ImGui::SameLine();
    button("walk here", Tool::WalkHere, "Click a place: the game plays from there (F2 comes back to the editor).");
    ImGui::SetNextItemWidth(260 * ui_scale());
    ImGui::Combo("corners not level", &s_shape.level,
                 "ask\0level at the lowest\0level at the highest\0level at the average\0a ramp through them\0");
    ImGui::SetNextItemWidth(260 * ui_scale());
    ImGui::Combo("sides of a new ramp", &s_shape.ramp_sides, kEdgeNames, 3);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "The two side edges of a ramp made by \"ramp between two edges\" or from the faces of stairs.\n"
            "drop (as the game's own stairs are): from the ramp he walks off its side and falls; from beside it he\n"
            "is stopped and not lifted onto it. step: nothing stands there. closed: a wall on both sides.");
}

void floor_rows(const me::Item& it) {
    me::Document& d = *doc();
    static int s_gesture = 0;
    const auto gesture = [] {
        if (ImGui::IsItemActivated()) s_gesture = next_gesture();
        return s_gesture;
    };
    int ground = std::clamp(it.number, 0, 11);
    ImGui::SetNextItemWidth(260 * ui_scale());
    if (ImGui::BeginCombo("material under the feet", materials()[static_cast<std::size_t>(ground)].c_str())) {
        for (int i = 0; i < 12; ++i)
            if (ImGui::Selectable(materials()[static_cast<std::size_t>(i)].c_str(), i == ground))
                (void)d.set_number(it.key, "ground", i);
        ImGui::EndCombo();
    }
    if (it.outline.empty()) {
        ImGui::TextWrapped(
            "A rectangle of the axes (the old kind). Its corners become free to move one by one, "
            "to any outline, when it is made a floor of corners:");
        if (ImGui::Button("free its corners")) {
            const std::array<double, 4> h = ramp_corners(it);
            const me::Point &a = it.points[0], &b = it.points[1];
            shape_to(it, {{a[0], h[0], a[1]}, {b[0], h[1], a[1]}, {b[0], h[2], b[1]}, {a[0], h[3], b[1]}}, {},
                     "free corners");
        }
        return;
    }
    const std::vector<int> which = moved_corners(it);
    const int n = static_cast<int>(it.outline.size());
    ImGui::Text("%d corners, %s", n, is_level(it.outline) ? "level" : "a ramp (the corners differ in height)");
    ImGui::TextDisabled("corner: x, height (down is +), z");
    for (int i = 0; i < n; ++i) {
        ImGui::PushID(i);
        bool on = s_shape.corners.count(i) != 0;
        if (ImGui::Checkbox("##on", &on)) {
            if (!ImGui::GetIO().KeyShift && !ImGui::GetIO().KeyCtrl) s_shape.corners.clear();
            if (on) {
                s_shape.corners.insert(i);
            } else {
                s_shape.corners.erase(i);
            }
            s_shape.edge = -1;
        }
        ImGui::SameLine();
        me::Vec3 c = it.outline[static_cast<std::size_t>(i)];
        ImGui::SetNextItemWidth(230 * ui_scale());
        if (ImGui::DragScalarN("##c", ImGuiDataType_Double, c.data(), 3, static_cast<float>(state().step * 0.1),
                               nullptr, nullptr, "%.3f")) {
            std::vector<me::Vec3> all = it.outline;
            all[static_cast<std::size_t>(i)] = c;
            shape_to(it, std::move(all), it.edges, "move corner", gesture());
        }
        ImGui::SameLine();
        int kind = it.edges[static_cast<std::size_t>(i)];
        ImGui::SetNextItemWidth(90 * ui_scale());
        if (ImGui::Combo("##edge", &kind, kEdgeNames, 3)) {
            std::vector<int> e = it.edges;
            e[static_cast<std::size_t>(i)] = kind;
            shape_to(it, it.outline, std::move(e), "edge kind");
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(
                "The edge from this corner to the next.\n"
                "step: nothing stands on it; he walks over it both ways (and is lifted onto a floor up to 2 m "
                "higher).\n"
                "drop: he walks off it and falls to the floor below; from below it is a wall.\n"
                "closed: a wall on it from both sides.");
        ImGui::SameLine();
        if (ImGui::SmallButton("+")) {
            add_corner_on_edge(
                it, i,
                mul(add(it.outline[static_cast<std::size_t>(i)], it.outline[static_cast<std::size_t>((i + 1) % n)]),
                    0.5));
            ImGui::PopID();
            return;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("a new corner in the middle of this edge (the knife K: where clicked)");
        ImGui::PopID();
    }
    if (ImGui::Button("sit on the floor below")) sit_on_floor_below(it, which);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "The chosen corners (with none chosen: the lower end of the ramp) take the height of the\n"
            "other floor under each of them, so the ramp starts level with it.");
    ImGui::SameLine();
    if (ImGui::Button("match heights with the neighbour")) match_neighbour(it, which);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "The chosen corners (with none chosen: all) take the height of the other floor's border\n"
            "within 25 cm of them; a corner within 5 cm of the neighbour's corner goes onto it.");
    if (ImGui::Button("skirt walls: \"drop\" on the sides and the free edges")) skirt_edges(it);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "A drop edge is a wall under the edge whose top follows the edge's two corners: from the\n"
            "floor he walks off it and falls, from below he is stopped and not lifted up.\n"
            "Made on the sides of a ramp and on the edges of a level floor over lower ground.");
    if (which.empty()) {
        ImGui::TextDisabled("click a corner (white) or an edge (orange) in the picture, or tick corners here");
        return;
    }
    const double step = state().step;
    ImGui::Text("%zu chosen:", which.size());
    ImGui::SameLine();
    if (ImGui::Button("raise")) set_heights(it, which, [step](double y) { return y - step; }, "raise");
    ImGui::SameLine();
    if (ImGui::Button("lower")) set_heights(it, which, [step](double y) { return y + step; }, "lower");
    ImGui::SameLine();
    ImGui::TextDisabled("by %.2f m", step);
    double y = it.outline[static_cast<std::size_t>(which[0])][1];
    ImGui::SetNextItemWidth(120 * ui_scale());
    if (ImGui::InputDouble("height", &y, 0.0, 0.0, "%.3f", ImGuiInputTextFlags_EnterReturnsTrue))
        set_heights(it, which, [y](double) { return y; }, "set height");
    ImGui::SameLine();
    const bool picking = s_shape.pick_height != 0;
    if (picking) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    if (ImGui::Button("height from a clicked point")) {
        s_shape.pick_height = picking ? 0 : 1;
        if (!picking) state().status = "click a point of the model: the chosen corners take its height";
    }
    if (picking) ImGui::PopStyleColor();
    if (ImGui::Button("delete the chosen corners")) delete_corners(it, which);
    ImGui::SameLine();
    ImGui::BeginDisabled(which.size() != 2);
    if (ImGui::Button("split between the two")) split_floor(it, which[0], which[1]);
    ImGui::EndDisabled();
    if (ImGui::Button("level the whole floor at this height")) {
        std::vector<int> all;
        for (int i = 0; i < n; ++i) all.push_back(i);
        set_heights(it, all, [y](double) { return y; }, "level");
    }
}

void wall_rows(const me::Item& it) {
    me::Document& d = *doc();
    static int s_gesture = 0;
    double top = it.top;
    ImGui::SetNextItemWidth(120 * ui_scale());
    if (ImGui::DragScalar("top (y, down is +)", ImGuiDataType_Double, &top, 0.01f, nullptr, nullptr, "%.3f")) {
        if (ImGui::IsItemActivated()) s_gesture = next_gesture();
        d.begin("set", s_gesture);
        (void)d.set_number(it.key, "top", top);
        d.commit();
    }
    ImGui::TextWrapped(
        "A wall stops whoever's feet are under its top, from both sides, down to any depth: it has "
        "no bottom of its own. One whose top is at a floor's height stops only those below that "
        "floor (an edge of the kind \"drop\" is that).");
    ImGui::Text("%zu points", it.points.size());
    if (ImGui::Button("extend from its end")) {
        s_shape.extend = it.key;
        s_shape.extend_front = false;
        set_tool(Tool::CollisionWall);
        state().status = "click the next points of the wall; Enter ends";
    }
    ImGui::SameLine();
    if (ImGui::Button("extend from its start")) {
        s_shape.extend = it.key;
        s_shape.extend_front = true;
        set_tool(Tool::CollisionWall);
        state().status = "click the next points of the wall, from its first point on; Enter ends";
    }
    const bool joining = s_shape.join == it.key;
    if (joining) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    if (ImGui::Button("join with another wall")) {
        s_shape.join = joining ? std::string() : it.key;
        if (!joining) state().status = "click an end of the other wall: the two become one";
    }
    if (joining) ImGui::PopStyleColor();
    for (int i = 0; i < static_cast<int>(it.points.size()); ++i) {
        ImGui::PushID(i);
        ImGui::Text("%2d  %.3f, %.3f", i, it.points[static_cast<std::size_t>(i)][0],
                    it.points[static_cast<std::size_t>(i)][1]);
        ImGui::SameLine();
        if (ImGui::SmallButton("split here")) {
            split_wall(it, i);
            ImGui::PopID();
            return;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) {
            if (const Result<void> gone = d.remove_point(it.key, i); !gone) state().status = gone.error();
            ImGui::PopID();
            return;
        }
        ImGui::PopID();
    }
    ImGui::TextDisabled(
        "a new point: the knife (K), a click on the wall's line; drag a point onto another\n"
        "wall's end and they stay together");
}

}  // namespace

std::vector<me::Vec3> floor_corners(const me::Item& it) {
    if (!it.outline.empty()) return it.outline;
    const std::array<double, 4> h = ramp_corners(it);
    const me::Point &a = it.points[0], &b = it.points[1];
    return {{a[0], h[0], a[1]}, {b[0], h[1], a[1]}, {b[0], h[2], b[1]}, {a[0], h[3], b[1]}};
}

double ray_floor(const me::Item& it, const me::Vec3& o, const me::Vec3& d, me::Vec3* at) {
    double best = -1.0;
    for (const std::array<int, 3>& t : triangles(it.outline)) {
        const me::Vec3 &a = it.outline[static_cast<std::size_t>(t[0])], &b = it.outline[static_cast<std::size_t>(t[1])],
                       &c = it.outline[static_cast<std::size_t>(t[2])];
        const me::Vec3 e1 = sub(b, a), e2 = sub(c, a), p = cross(d, e2);
        const double det = dot(e1, p);
        if (std::abs(det) < 1e-12) continue;
        const me::Vec3 s = sub(o, a), q = cross(s, e1);
        const double u = dot(s, p) / det, v = dot(d, q) / det, along = dot(e2, q) / det;
        if (u < 0.0 || v < 0.0 || u + v > 1.0 || along <= 0.0 || (best > 0.0 && along >= best)) continue;
        best = along;
        if (at != nullptr) *at = add(o, mul(d, along));
    }
    return best;
}

void draw_floor_outline(Draw3D& d, const me::Item& it, bool selected) {
    const Layers& layers = state().layers;
    const bool level = is_level(it.outline);
    Color base = level ? kFloorColor : kRampColor;
    Color surface = base;
    surface.a = (selected ? 0.30f : 0.12f) * layers.opacity;
    for (const std::array<int, 3>& t : triangles(it.outline))
        fill_polygon({v3(it.outline[static_cast<std::size_t>(t[0])]), v3(it.outline[static_cast<std::size_t>(t[1])]),
                      v3(it.outline[static_cast<std::size_t>(t[2])])},
                     surface);
    const std::size_t n = it.outline.size();
    for (std::size_t i = 0; i < n; ++i) {
        const me::Vec3 &a = it.outline[i], &b = it.outline[(i + 1) % n];
        const int kind = it.edges[i];
        const Color color = kind == 1 ? kDropColor : kind == 2 ? kClosedColor : selected ? selected_color() : base;
        d.line(v3(a), v3(b), color, kind != 0 ? 4.0f : selected ? 3.0f : 1.5f);
        if (kind == 2) {
            // A closed edge stands as the wall it is.
            const me::Vec3 up{0.0, -2.5, 0.0};
            d.line(v3(add(a, up)), v3(add(b, up)), {color.r, color.g, color.b, 0.6f}, 1.5f);
            d.line(v3(a), v3(add(a, up)), {color.r, color.g, color.b, 0.6f}, 1.0f);
            d.line(v3(b), v3(add(b, up)), {color.r, color.g, color.b, 0.6f}, 1.0f);
        } else if (kind == 1) {
            // A drop: ticks down from the edge, the way he falls.
            for (const double t : {0.25, 0.5, 0.75}) {
                const me::Vec3 at = add(a, mul(sub(b, a), t));
                d.line(v3(at), v3(add(at, {0.0, 0.35, 0.0})), color, 2.0f);
            }
        }
        if (selected) {
            char text[32];
            std::snprintf(text, sizeof(text), "%.2f", a[1]);
            d.label(v3(a), text, color);
        }
    }
    if (!selected && length(sub(it.position, a3(camera_position()))) < 12.0) {
        char text[64];
        if (level) {
            std::snprintf(text, sizeof(text), "y %.2f", it.outline[0][1]);
        } else {
            double lo = it.outline[0][1], hi = lo;
            for (const me::Vec3& p : it.outline) lo = std::min(lo, p[1]), hi = std::max(hi, p[1]);
            std::snprintf(text, sizeof(text), "ramp %.2f .. %.2f", hi, lo);
        }
        d.label(v3(middle_of(it,
                             [n] {
                                 std::vector<int> all;
                                 for (int i = 0; i < static_cast<int>(n); ++i) all.push_back(i);
                                 return all;
                             }())),
                text, base);
    }
}

bool floor_overlay(Draw3D& d) {
    State& s = state();
    draw_level_question();
    if (doc() == nullptr) return false;
    if (s.ground_probe && s.layers.floors) draw_mismatches(d);
    const ImGuiIO& io = ImGui::GetIO();
    const bool click = ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.WantCaptureMouse && !io.KeyAlt;
    bool taken = false;

    // A wall being continued: the line from its end to the first new point, or to the pointer.
    if (!s_shape.extend.empty()) {
        const me::Item* wall = doc()->find(s_shape.extend);
        if (wall == nullptr || s.tool != Tool::CollisionWall) {
            s_shape.extend.clear();
        } else {
            const me::Point& end = s_shape.extend_front ? wall->points.front() : wall->points.back();
            const me::Vec3 from{end[0], wall->top + 2.5, end[1]};
            if (!s.pending.empty()) {
                d.line(v3(from), v3(s.pending.front()), kWallColor, 2.5f);
            } else if (const std::optional<me::Vec3> at = pointer_on_level(from[1])) {
                d.line(v3(from), v3(*at), {kWallColor.r, kWallColor.g, kWallColor.b, 0.5f}, 1.5f);
            }
            d.knob(v3(from), 8.0f, kWallColor);
        }
    }
    if (s.tool == Tool::Meet && !s.pending.empty()) d.knob(v3(s.pending[0]), 9.0f, kSelected);
    if (s.tool == Tool::FloorRamp && s.pending.size() >= 2) {
        d.line(v3(s.pending[0]), v3(s.pending[1]), kRampColor, 4.0f);
    }
    // What a click of these tools would take: the corner or the edge under the pointer.
    if ((s.tool == Tool::Meet || s.tool == Tool::FloorRamp || s.tool == Tool::CollisionFloor ||
         s_shape.pick_height != 0) &&
        !io.WantCaptureMouse) {
        SnapSkip skip;
        if (s.tool == Tool::Meet && !s.pending.empty()) skip.keys = selected_things();
        const int kinds = s.tool == Tool::FloorRamp ? 2 : s.tool == Tool::Meet ? 1 : 0;
        if (const std::optional<SnapHit> hit = snap_under_pointer(skip, kinds)) {
            draw_snap_marker(d, *hit);
            if (s.tool == Tool::FloorRamp) d.line(v3(hit->a), v3(hit->b), kRampColor, 4.0f);
        }
    }

    const me::Item* it = chosen_item(me::Kind::Floor);
    if (it == nullptr || it->outline.empty() || s.element != Element::Object) {
        s_drag.on = false;
        if (it == nullptr) forget_shape({});
        return taken;
    }
    forget_shape(it->key);
    const int n = static_cast<int>(it->outline.size());

    if (s_drag.on && s_drag.key == it->key) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            s_drag.on = false;
        } else {
            std::vector<me::Vec3> c = it->outline;
            me::Vec3 by{};
            if (s_drag.up) {
                if (const std::optional<double> t = pointer_on_axis(s_drag.pivot, {0, -1, 0}))
                    by[1] = -snap_length(*t - s_drag.start_up);
            } else if (const std::optional<me::Vec3> at = pointer_on_level(s_drag.pivot[1])) {
                by = {snap_length((*at)[0] - s_drag.pivot[0]), 0.0, snap_length((*at)[2] - s_drag.pivot[2])};
                if (geometry_snap_on()) {
                    // The grabbed place goes to the corner or the edge under the pointer, of anything else.
                    SnapSkip skip;
                    skip.keys = {it->key};
                    if (const std::optional<SnapHit> hit = snap_under_pointer(skip)) {
                        by = {hit->point[0] - s_drag.pivot[0], 0.0, hit->point[2] - s_drag.pivot[2]};
                        draw_snap_marker(d, *hit);
                    }
                }
                // The mod's own collision always takes it (Alt: not): a floor's corner or edge with its height, so
                // a ramp ends exactly on the floor it leads to, and a wall's point.
                if (!io.KeyAlt)
                    if (const std::optional<CollisionSnap> to = collision_snap(it->key, s_drag.pivot[1])) {
                        by = sub(to->at, s_drag.pivot);
                        if (!to->height) by[1] = 0.0;
                        const Color cyan{0.2f, 1.0f, 1.0f, 1.0f};
                        d.knob(v3(to->at), 10.0f, cyan);
                        d.label(v3(add(to->at, {0.0, -0.1, 0.0})), to->what, cyan);
                    }
            }
            for (std::size_t k = 0; k < s_drag.moved.size(); ++k)
                c[static_cast<std::size_t>(s_drag.moved[k])] = add(s_drag.start[k], by);
            if (c != it->outline)
                shape_to(*it, std::move(c), it->edges, s_drag.up ? "lift corner" : "move corner", s_drag.gesture);
            return true;
        }
    }

    const std::vector<int> which = moved_corners(*it);
    if (s.tool > Tool::Scale && s.tool != Tool::Cut) return taken;
    // The upright arrow of what is chosen: its height.
    if (!which.empty()) {
        const me::Vec3 pivot = middle_of(*it, which);
        const double reach = std::max(0.4, length(sub(pivot, a3(camera_position()))) * 0.14);
        const me::Vec3 end = add(pivot, {0.0, -reach, 0.0});
        const Color green{0.3f, 1.0f, 0.3f, 1.0f};
        d.line(v3(pivot), v3(end), green, 3.0f);
        d.knob(v3(end), 8.0f, green);
        if (click && !taken && s.tool != Tool::Cut &&
            (near_pointer(v3(end), 12.0f) ||
             (!near_pointer(v3(pivot), 11.0f) &&
              near_pointer_line(v3(add(pivot, {0.0, -reach * 0.3, 0.0})), v3(end), 6.0f)))) {
            s_drag = CornerDrag{};
            s_drag.on = s_drag.up = true;
            s_drag.key = it->key;
            s_drag.moved = which;
            for (const int i : which) s_drag.start.push_back(it->outline[static_cast<std::size_t>(i)]);
            s_drag.pivot = pivot;
            s_drag.start_up = pointer_on_axis(pivot, {0, -1, 0}).value_or(reach);
            s_drag.gesture = next_gesture();
            taken = true;
        }
    }
    for (int i = 0; i < n; ++i) {
        const me::Vec3 &a = it->outline[static_cast<std::size_t>(i)],
                       &b = it->outline[static_cast<std::size_t>((i + 1) % n)];
        const bool on = s_shape.corners.count(i) != 0;
        d.knob(v3(a), on ? 9.0f : 7.0f, on ? kSelected : Color{1, 1, 1, 1});
        const me::Vec3 mid = mul(add(a, b), 0.5);
        d.knob(v3(mid), s_shape.edge == i ? 7.0f : 5.0f, s_shape.edge == i ? kSelected : Color{1.0f, 0.6f, 0.1f, 1.0f});
        if (!click || taken || s.tool == Tool::Cut) continue;
        const bool corner = near_pointer(v3(a), 10.0f);
        if (!corner && !near_pointer(v3(mid), 9.0f)) continue;
        taken = true;
        if (s_shape.pick_height != 0) continue;
        if (corner) {
            if (!io.KeyShift && !on) s_shape.corners.clear();
            s_shape.corners.insert(i);
            s_shape.edge = -1;
        } else {
            s_shape.corners.clear();
            s_shape.edge = i;
        }
        s_drag = CornerDrag{};
        s_drag.on = true;
        s_drag.key = it->key;
        s_drag.moved = moved_corners(*it);
        for (const int k : s_drag.moved) s_drag.start.push_back(it->outline[static_cast<std::size_t>(k)]);
        s_drag.pivot = corner ? a : mid;
        s_drag.gesture = next_gesture();
    }
    return taken;
}

bool wall_extend_take(const std::vector<me::Vec3>& points) {
    if (s_shape.extend.empty() || doc() == nullptr) return false;
    const me::Item* wall = doc()->find(std::exchange(s_shape.extend, {}));
    if (wall == nullptr || points.empty()) return false;
    std::vector<me::Point> line = wall->points;
    for (const me::Vec3& p : points) {
        if (s_shape.extend_front) {
            line.insert(line.begin(), {p[0], p[2]});
        } else {
            line.push_back({p[0], p[2]});
        }
    }
    const std::string key = wall->key;
    doc()->begin("extend a wall");
    const Result<void> done = doc()->set_points(key, line);
    doc()->commit();
    select({key});
    state().status = done ? "the wall has " + std::to_string(line.size()) + " points now" : done.error();
    return true;
}

void floor_finish(const std::vector<me::Vec3>& points) {
    if (doc() == nullptr) return;
    if (points.size() < 2) {
        state().status = "a floor: two clicks (the opposite corners of a rectangle) or three and more (its outline)";
        return;
    }
    if (points.size() == 2) {
        if (std::abs(points[0][0] - points[1][0]) < 0.01 || std::abs(points[0][2] - points[1][2]) < 0.01) {
            state().status = "a rectangle needs two opposite corners";
            return;
        }
        finish_corners(points, true);
        return;
    }
    if (points.size() > 32 || triangles(points).empty()) {
        state().status = "that outline has no area, or more than 32 corners";
        return;
    }
    finish_corners(points, false);
}

bool collision_knife_click() {
    State& s = state();
    if (doc() == nullptr || s.element != Element::Object) return false;
    if (const me::Item* it = chosen_item(me::Kind::Floor); it != nullptr && !it->outline.empty()) {
        const int n = static_cast<int>(it->outline.size());
        for (int i = 0; i < n; ++i) {
            const me::Vec3 &a = it->outline[static_cast<std::size_t>(i)],
                           &b = it->outline[static_cast<std::size_t>((i + 1) % n)];
            if (!near_pointer_line(v3(a), v3(b), 8.0f)) continue;
            // Where on the edge: the pointer's place at the edge's height, put onto the edge.
            const std::optional<me::Vec3> at = pointer_on_level((a[1] + b[1]) * 0.5);
            if (!at) continue;
            const me::Vec3 e = sub(b, a);
            const double t =
                std::clamp(dot(sub(*at, a), {e[0], 0.0, e[2]}) / std::max(e[0] * e[0] + e[2] * e[2], 1e-9), 0.05, 0.95);
            add_corner_on_edge(*it, i, add(a, mul(e, t)));
            s.status = "a new corner on the floor's edge: drag it, or lift it by its green arrow";
            return true;
        }
    }
    if (const me::Item* it = chosen_item(me::Kind::Wall)) {
        for (int i = 0; i + 1 < static_cast<int>(it->points.size()); ++i) {
            const me::Point &p = it->points[static_cast<std::size_t>(i)],
                            &q = it->points[static_cast<std::size_t>(i + 1)];
            if (!near_pointer_line({p[0], it->top, p[1]}, {q[0], it->top, q[1]}, 8.0f)) continue;
            const std::optional<me::Vec3> at = pointer_on_level(it->top);
            if (!at) continue;
            const double ex = q[0] - p[0], ez = q[1] - p[1];
            const double t = std::clamp(
                (((*at)[0] - p[0]) * ex + ((*at)[2] - p[1]) * ez) / std::max(ex * ex + ez * ez, 1e-9), 0.05, 0.95);
            const Result<void> done = doc()->insert_point(it->key, i, {p[0] + ex * t, p[1] + ez * t});
            s.status = done ? "a new point on the wall: drag it" : done.error();
            return true;
        }
    }
    return false;
}

bool floor_pick(const Pick& pick) {
    State& s = state();
    if (doc() == nullptr || !s_shape.ask.empty()) return !s_shape.ask.empty();
    if (s_shape.pick_height != 0) {
        s_shape.pick_height = 0;
        const me::Item* it = chosen_item(me::Kind::Floor);
        if (it == nullptr || it->outline.empty()) return true;
        SnapSkip skip;
        skip.keys = {it->key};
        const std::optional<me::Vec3> at = model_point(pick, skip);
        const std::vector<int> which = moved_corners(*it);
        if (!at || which.empty()) {
            s.status = "height from a point: nothing under the click";
            return true;
        }
        const double y = (*at)[1];
        set_heights(*it, which, [y](double) { return y; }, "height from a point");
        char text[96];
        std::snprintf(text, sizeof(text), "%zu corner(s) at the height of the clicked point: %.3f", which.size(), y);
        s.status = text;
        return true;
    }
    if (!s_shape.join.empty()) {
        const me::Item* wall = doc()->find(std::exchange(s_shape.join, {}));
        const auto end = wall != nullptr ? wall_end_under_pointer(wall->key) : std::nullopt;
        if (!end) {
            s.status = "join: the click is on no end of another wall; nothing was changed";
            return true;
        }
        join_walls(*wall, *doc()->find(end->first), end->second);
        return true;
    }
    switch (s.tool) {
        case Tool::CollisionFloor: {
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && s.pending.size() >= 2) {
                floor_finish(std::exchange(s.pending, {}));
                return true;
            }
            const std::optional<me::Vec3> at = model_point(pick);
            if (!at) return true;
            if (s.pending.size() >= 3 && near_pointer(v3(s.pending.front()), 10.0f)) {
                floor_finish(std::exchange(s.pending, {}));
            } else if (s.pending.empty() || length(sub(*at, s.pending.back())) > 1e-6) {
                s.pending.push_back(*at);
                s.status =
                    std::to_string(s.pending.size()) + " corner(s): Enter ends (2: a rectangle, more: the outline)";
            }
            return true;
        }
        case Tool::FloorRamp: {
            const std::optional<SnapHit> hit = snap_under_pointer({}, 2);
            if (!hit || hit->kind == 1 || level_gap(hit->a, hit->b) < 0.01) {
                s.status = "ramp: click an edge of the model (the bottom edge of the stairs, then the top edge)";
                return true;
            }
            s.pending.push_back(hit->a);
            s.pending.push_back(hit->b);
            if (s.pending.size() < 4) {
                s.status = "ramp: now the edge at its other end";
                return true;
            }
            std::vector<me::Vec3> p = std::exchange(s.pending, {});
            // The second edge the way round that leaves the sides uncrossed.
            if (level_gap(p[1], p[2]) + level_gap(p[3], p[0]) > level_gap(p[1], p[3]) + level_gap(p[2], p[0]))
                std::swap(p[2], p[3]);
            if (triangles(p).empty()) {
                s.status = "ramp: the two edges lie on one line";
                return true;
            }
            // p[0]-p[1] and p[2]-p[3] are its ends: the edges between them are its sides.
            (void)lay_floor(p, {0, s_shape.ramp_sides, 0, s_shape.ramp_sides});
            return true;
        }
        case Tool::Meet: {
            const std::vector<std::string> keys = selected_things();
            if (keys.empty()) {
                s.status = "corner onto corner: select what has to move first (floors, walls, models)";
                return true;
            }
            SnapSkip skip;
            if (!s.pending.empty()) skip.keys = keys;
            const std::optional<SnapHit> hit = snap_under_pointer(skip, 1);
            if (!hit) {
                s.status = s.pending.empty() ? "click a corner of the selection" : "click the corner it has to meet";
                return true;
            }
            if (s.pending.empty()) {
                s.pending.push_back(hit->point);
                s.status = "now the corner it has to meet";
                return true;
            }
            const me::Vec3 by = sub(hit->point, std::exchange(s.pending, {})[0]);
            doc()->begin_group("corner onto corner");
            for (const std::string& key : keys) (void)doc()->translate(key, by);
            doc()->end_group();
            char text[128];
            std::snprintf(text, sizeof(text), "moved %zu thing(s) by %.3f, %.3f, %.3f: the corners meet", keys.size(),
                          by[0], by[1], by[2]);
            s.status = text;
            return true;
        }
        case Tool::WalkHere:
            if (pick.hit) {
                set_tool(Tool::Move);
                play_from(a3(pick.point));
            }
            return true;
        default:
            return false;
    }
}

int new_ramp_sides() { return s_shape.ramp_sides; }

bool edge_over_lower_ground(const std::string& but, const me::Vec3& a, const me::Vec3& b, double turn) {
    const double len = level_gap(a, b);
    if (len < 1e-6) return false;
    const double x = (a[0] + b[0]) * 0.5 + (b[2] - a[2]) / len * 0.2 * turn;
    const double z = (a[2] + b[2]) * 0.5 - (b[0] - a[0]) / len * 0.2 * turn;
    const double y = (a[1] + b[1]) * 0.5;
    bool lower = false, any = false;
    for (const me::Item& o : doc()->items()) {
        if (o.kind != me::Kind::Floor || o.key == but || o.points.size() != 2) continue;
        const std::optional<double> beside = floor_height_at(o, x, z);
        if (!beside) continue;
        // A floor level with the edge there: he walks on, whatever lies under it.
        if (std::abs(*beside - y) <= 0.5) return false;
        any = true;
        lower = lower || *beside - y > 0.5;
    }
    // Where no floor of the mod is beside the edge the map's own ground answers.
    if (!any)
        if (const std::optional<double> ground = ground_height(x, z)) lower = *ground - y > 0.5;
    return lower;
}

void draw_collision_panel() {
    State& s = state();
    if (!s.on || doc() == nullptr) {
        ImGui::TextDisabled("no mod chosen");
        return;
    }
    combo_tools();
    ImGui::Checkbox("show where a character would stand (the ground probe)", &s.ground_probe);
    colgen_rows();
    const std::vector<std::string> keys = selected_things();
    if (keys.size() == 2) {
        const me::Item* a = doc()->find(keys[0]);
        const me::Item* b = doc()->find(keys[1]);
        if (a != nullptr && b != nullptr && a->kind == me::Kind::Floor && b->kind == me::Kind::Floor) {
            ImGui::SeparatorText("Two floors");
            const bool free = !a->outline.empty() && !b->outline.empty();
            ImGui::BeginDisabled(!free);
            if (ImGui::Button("merge into one")) merge_floors(*a, *b);
            ImGui::EndDisabled();
            if (!free) ImGui::TextDisabled("both have to be floors of corners (\"free its corners\")");
        }
    }
    if (const me::Item* it = chosen_item(me::Kind::Floor)) {
        ImGui::SeparatorText(it->id.c_str());
        colgen_keep_row(*it);
        floor_rows(*it);
    } else if (const me::Item* wall = chosen_item(me::Kind::Wall)) {
        ImGui::SeparatorText(wall->id.c_str());
        colgen_keep_row(*wall);
        wall_rows(*wall);
    } else {
        ImGui::TextDisabled("select a floor or a wall: its corners, heights and edges are here");
    }
    if (ImGui::CollapsingHeader("How a character meets floors and walls")) {
        ImGui::TextWrapped(
            "He stands on the highest floor under him. A floor up to 0.5 m higher is a step; one up to 2 m higher "
            "lifts him onto it all the same (nothing but a wall stops a climb), and a floor more than 2 m higher is "
            "not seen from below. Walking off an edge he falls when the floor below is 0.65 m or more down, and "
            "just steps down when it is less.\n"
            "So a ledge is two floors and the edge between them: \"drop\" lets him walk off and holds him below, "
            "\"closed\" holds him on both sides, \"step\" leaves the edge open both ways.");
    }
}

}  // namespace sh::tools::mapedit
