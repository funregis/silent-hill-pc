// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The map editor's ground (docs/modding/map-editor.md): the document's floors, walls and foliage given to the
// running map as they are edited, so the leaves, the ground and the walls are the unsaved ones at once; ramps (a
// floor with a slope, for stairs) and their corner heights; the probe that shows the height a character would
// stand at under the pointer; and a ramp made of selected faces.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

#include "engine/maps/map_runtime.h"
#include "engine/world/game/character_world.h"
#include "features/tools/map_editor_internal.h"
#include "formats/convert/mapdata/mapdata.h"

namespace sh::tools::mapedit {

namespace {

using sh::convert::mapdata::AddedSolid;

me::Vec3 a3(const Vec3& a) { return {a.x, a.y, a.z}; }

constexpr double kNoGround = 7.9;  // the queries answer 8.0 where nothing is under the point

struct Pushed {
    std::uint32_t revision = ~0u, generation = 0;
    const me::Document* document = nullptr;
};
Pushed s_pushed;

// The knife on a collision floor: the floor and the first clicked point of the cut.
struct FloorCut {
    std::string key;
    me::Vec3 first{};
};
FloorCut s_floor_cut;

// The collision floor a ray meets first, and where.
const me::Item* floor_on_ray(const me::Vec3& o, const me::Vec3& d, me::Vec3* at) {
    const me::Item* best = nullptr;
    double nearest = 1e30;
    if (doc() == nullptr) return nullptr;
    for (const me::Item& it : doc()->items()) {
        if (it.kind != me::Kind::Floor || it.points.size() != 2 || !it.outline.empty() || !layer_shows(it)) continue;
        const double falls = d[1] - it.slope[0] * d[0] - it.slope[1] * d[2];
        if (std::abs(falls) < 1e-9) continue;
        const double t = (ramp_height(it, o[0], o[2]) - o[1]) / falls;
        const double x = o[0] + d[0] * t, z = o[2] + d[2] * t;
        if (t <= 0.0 || t >= nearest || x < it.points[0][0] || x > it.points[1][0] || z < it.points[0][1] ||
            z > it.points[1][1])
            continue;
        nearest = t;
        best = &it;
        *at = {x, o[1] + d[1] * t, z};
    }
    return best;
}

// The line a cut through two points of a floor runs along: `axis` 0 at one x (across x), 1 at one z.
struct CutLine {
    int axis = 0;
    double at = 0.0;
};
CutLine cut_line(const me::Item& floor, const me::Vec3& a, const me::Vec3* b) {
    CutLine line;
    if (b != nullptr) {
        // An axis-aligned rectangle is cut along an axis: the one the two points run along.
        line.axis = std::abs((*b)[0] - a[0]) >= std::abs((*b)[2] - a[2]) ? 1 : 0;
        line.at = line.axis == 1 ? (a[2] + (*b)[2]) * 0.5 : (a[0] + (*b)[0]) * 0.5;
    } else {
        // One point: across the longer side.
        line.axis = floor.points[1][0] - floor.points[0][0] >= floor.points[1][1] - floor.points[0][1] ? 0 : 1;
        line.at = line.axis == 1 ? a[2] : a[0];
    }
    if (state().snap != ImGui::GetIO().KeyCtrl) line.at = std::round(line.at / 0.25) * 0.25;
    return line;
}

bool cut_floor(const std::string& key, const CutLine& line) {
    State& s = state();
    me::Document& d = *doc();
    const me::Item* it = d.find(key);
    if (it == nullptr || it->points.size() != 2) return false;
    const me::Point lo = it->points[0], hi = it->points[1];
    const std::size_t a = line.axis == 1 ? 1 : 0;
    if (line.at < lo[a] + 0.05 || line.at > hi[a] - 0.05) {
        s.status = "knife: the cut would leave a floor narrower than 5 cm; nothing was changed";
        return false;
    }
    d.begin_group("cut the floor");
    const Result<std::string> copy = d.duplicate(key, {0, 0, 0});
    if (copy) {
        me::Point near_hi = hi, far_lo = lo;
        near_hi[a] = line.at;
        far_lo[a] = line.at;
        // The plane is kept by both halves: the far one's height is taken at its own first corner.
        (void)d.set_points(copy.value(), {far_lo, hi});
        (void)d.set_points(key, {lo, near_hi});
    }
    d.end_group();
    if (!copy) {
        s.status = copy.error();
        return false;
    }
    select({key, copy.value()});
    char text[200];
    std::snprintf(text, sizeof(text),
                  "the floor is cut at %s %.2f into two (both selected): lift a side of one in the Scene panel, "
                  "\"sides\", and the other follows",
                  a == 1 ? "z" : "x", line.at);
    s.status = text;
    return true;
}

}  // namespace

std::array<double, 4> ramp_corners(const me::Item& floor) {
    const double w = floor.points[1][0] - floor.points[0][0], d = floor.points[1][1] - floor.points[0][1];
    const double sx = floor.slope[0], sz = floor.slope[1];
    return {floor.y, floor.y + sx * w, floor.y + sx * w + sz * d, floor.y + sz * d};
}

double ramp_height(const me::Item& floor, double x, double z) {
    return floor.y + floor.slope[0] * (x - floor.points[0][0]) + floor.slope[1] * (z - floor.points[0][1]);
}

void push_solids() {
    State& s = state();
    const me::Document* d = doc();
    sh::maps::MapRuntime& map = sh::maps::map_runtime();
    if (!s.on || d == nullptr || s.layers.saved_view) return;
    if (s_pushed.document == d && s_pushed.revision == d->revision() &&
        s_pushed.generation == map.added_solids_generation())
        return;
    // The other mods' solids stay; this mod's are the document's.
    const std::string own = s.mod_id + ":";
    std::vector<AddedSolid> solids;
    for (const AddedSolid& solid : map.added_solids())
        if (!solid.id.starts_with(own)) solids.push_back(solid);
    for (const me::Item& it : d->items()) {
        AddedSolid solid;
        solid.id = it.id;
        if (it.kind == me::Kind::Floor && it.points.size() == 2) {
            solid.floor = true;
            solid.rect[0] = q12(it.points[0][0]);
            solid.rect[1] = q12(it.points[0][1]);
            solid.rect[2] = q12(it.points[1][0]);
            solid.rect[3] = q12(it.points[1][1]);
            if (solid.rect[0] >= solid.rect[2] || solid.rect[1] >= solid.rect[3]) continue;
            solid.y = q12(it.y);
            solid.ground = std::clamp(it.number, 0, 11);
            solid.slope[0] = q12(std::clamp(it.slope[0], -4.0, 4.0));
            solid.slope[1] = q12(std::clamp(it.slope[1], -4.0, 4.0));
            if (it.ceiling && *it.ceiling < it.y) {
                solid.has_ceiling = true;
                solid.ceiling = q12(*it.ceiling);
            }
            for (const me::Vec3& c : it.outline) solid.outline.push_back({q12(c[0]), q12(c[1]), q12(c[2])});
            if (!it.outline.empty()) {
                solid.slope[0] = solid.slope[1] = 0;
                for (const int e : it.edges) solid.edges.push_back(static_cast<std::uint8_t>(e));
            }
        } else if (it.kind == me::Kind::Wall && it.points.size() >= 2) {
            for (const me::Point& p : it.points) solid.line.push_back({q12(p[0]), q12(p[1])});
            solid.y = q12(it.top);
        } else if (it.kind == me::Kind::Foliage) {
            solid.glow = true;
            solid.point[0] = q12(it.position[0]);
            solid.point[1] = q12(it.position[1]);
            solid.point[2] = q12(it.position[2]);
            solid.kind = it.number;
        } else {
            continue;
        }
        solids.push_back(std::move(solid));
    }
    map.tool_set_added_solids(std::move(solids));
    s_pushed = {d->revision(), map.added_solids_generation(), d};
}

std::string collision_left_out() {
    push_solids();
    const std::vector<std::string> problems = sh::world::game::added_collision_problems();
    if (problems.empty()) return {};
    std::string said = "COLLISION LEFT OUT OF THE GAME: ";
    for (std::size_t i = 0; i < problems.size(); ++i) said += (i ? "; " : "") + problems[i];
    return said;
}

std::string collision_counts() {
    int floors = 0, walls = 0;
    if (const me::Document* d = doc())
        for (const me::Item& it : d->items()) {
            floors += it.kind == me::Kind::Floor;
            walls += it.kind == me::Kind::Wall;
        }
    return std::to_string(floors) + " floor(s), " + std::to_string(walls) + " wall(s) of the mod";
}

std::optional<double> ground_height(double x, double z) {
    const sh::world::game::SurfaceRecord ground = sh::world::game::surface_at(q12(x), q12(z));
    const double y = metres(ground.height);
    if (y > kNoGround) return std::nullopt;
    return y;
}

void draw_ground_probe(Draw3D& d) {
    State& s = state();
    if (!s.ground_probe || s.element != Element::Object) return;
    Vec3 origin, dir, point;
    if (ImGui::GetIO().WantCaptureMouse || !pointer_ray(&origin, &dir) || !ray_surface(origin, dir, &point)) return;
    const me::Vec3 at = a3(point);
    // The ground a character would stand on, every quarter of a metre round the pointer: holes and steps show.
    constexpr int kHalf = 8;
    constexpr double kStep = 0.25;
    const double x0 = std::round(at[0] / kStep) * kStep, z0 = std::round(at[2] / kStep) * kStep;
    const std::optional<double> here = ground_height(at[0], at[2]);
    for (int i = -kHalf; i <= kHalf; ++i) {
        for (int j = -kHalf; j <= kHalf; ++j) {
            const double x = x0 + i * kStep, z = z0 + j * kStep;
            const std::optional<double> y = ground_height(x, z);
            if (!y) {
                d.cross({x, at[1], z}, 0.04, {1.0f, 0.2f, 0.2f, 0.9f}, 1.0f);
                continue;
            }
            // Green on the level of the pointer's ground, towards yellow a step away from it.
            const float off = here ? static_cast<float>(std::min(1.0, std::abs(*y - *here) / 0.5)) : 0.0f;
            d.knob({x, *y, z}, 2.0f, {0.2f + 0.8f * off, 1.0f, 0.3f, 0.95f});
        }
    }
    char text[96];
    if (here) {
        std::snprintf(text, sizeof(text), "ground %.3f m (Q12 %d)", *here, me::to_q12(*here));
        d.line({at[0], at[1], at[2]}, {at[0], *here, at[2]}, {1.0f, 1.0f, 1.0f, 0.9f}, 1.5f);
    } else {
        std::snprintf(text, sizeof(text), "no ground here: a character falls");
    }
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    ImGui::GetForegroundDrawList()->AddText(ImVec2(mouse.x + 18, mouse.y + 22), IM_COL32(255, 255, 255, 255), text);
}

void give_ground_material(const std::string& key) {
    const me::Item* it = doc() != nullptr ? doc()->find(key) : nullptr;
    if (it == nullptr || it->kind != me::Kind::Floor || it->points.size() != 2 || it->number != 0) return;
    // The player keeps the height he had on a floor of material 0, so a new floor would not lift him: it takes the
    // material of the ground it is laid on, or concrete.
    const sh::world::game::SurfaceRecord under = sh::world::game::surface_at(
        q12((it->points[0][0] + it->points[1][0]) * 0.5), q12((it->points[0][1] + it->points[1][1]) * 0.5));
    const int material = under.ground_type >= 1 && under.ground_type <= 11 ? under.ground_type : 1;
    (void)doc()->set_number(key, "ground", material);
}

bool knife_floor_click(const me::Vec3& origin, const me::Vec3& dir) {
    State& s = state();
    me::Vec3 at{};
    const me::Item* floor = floor_on_ray(origin, dir, &at);
    if (floor == nullptr) return false;
    if (s_floor_cut.key != floor->key) {
        s_floor_cut = {floor->key, at};
        select({floor->key});
        s.status =
            "knife: click a second point of this floor, the cut runs along the line through both; Enter cuts "
            "across the floor at this point, Esc gives it up";
        return true;
    }
    const FloorCut cut = std::exchange(s_floor_cut, FloorCut{});
    (void)cut_floor(cut.key, cut_line(*floor, cut.first, &at));
    return true;
}

bool knife_floor_end() {
    if (s_floor_cut.key.empty()) return false;
    const FloorCut cut = std::exchange(s_floor_cut, FloorCut{});
    const bool enter = ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter);
    const me::Item* floor = doc() != nullptr ? doc()->find(cut.key) : nullptr;
    if (enter && floor != nullptr) {
        (void)cut_floor(cut.key, cut_line(*floor, cut.first, nullptr));
    } else {
        state().status = "knife: the cut of the floor is given up";
    }
    return true;
}

void draw_knife_floor(Draw3D& d) {
    State& s = state();
    if (s.tool != Tool::Cut || s.element != Element::Object || doc() == nullptr) {
        s_floor_cut = FloorCut{};
        return;
    }
    Vec3 origin, dir;
    if (ImGui::GetIO().WantCaptureMouse || !pointer_ray(&origin, &dir)) return;
    me::Vec3 at{};
    const me::Item* under = floor_on_ray(a3(origin), a3(dir), &at);
    const me::Item* first = s_floor_cut.key.empty() ? nullptr : doc()->find(s_floor_cut.key);
    if (first == nullptr) s_floor_cut = FloorCut{};
    const Color knife{1.0f, 0.5f, 0.1f, 1.0f};
    if (first != nullptr) d.knob({s_floor_cut.first[0], s_floor_cut.first[1], s_floor_cut.first[2]}, 8.0f, knife);
    if (under == nullptr) return;
    d.knob({at[0], at[1], at[2]}, 6.0f, {1.0f, 0.9f, 0.2f, 1.0f});
    // The line the cut would run along, on the floor's own plane.
    const bool second = first == under;
    const CutLine line = cut_line(*under, second ? s_floor_cut.first : at, second ? &at : nullptr);
    me::Point p = under->points[0], q = under->points[1];
    if (line.axis == 1) {
        p[1] = q[1] = line.at;
    } else {
        p[0] = q[0] = line.at;
    }
    d.line({p[0], ramp_height(*under, p[0], p[1]) - 0.01, p[1]}, {q[0], ramp_height(*under, q[0], q[1]) - 0.01, q[1]},
           knife, second ? 3.0f : 1.5f);
}

// Lifts one side of a floor by `by` (its opposite side stays): 0 the side at x0, 1 at x1, 2 at z0, 3 at z1.
void lift_side(me::Document& d, const me::Item& it, int side, double by) {
    const double w = it.points[1][0] - it.points[0][0], depth = it.points[1][1] - it.points[0][1];
    double y = it.y;
    me::Point slope = it.slope;
    switch (side) {
        case 0:
            y += by, slope[0] -= by / w;
            break;
        case 1:
            slope[0] += by / w;
            break;
        case 2:
            y += by, slope[1] -= by / depth;
            break;
        default:
            slope[1] += by / depth;
            break;
    }
    (void)d.set_ramp(it.key, y, {std::clamp(slope[0], -4.0, 4.0), std::clamp(slope[1], -4.0, 4.0)});
}

void draw_side_rows(const me::Item& it) {
    static int gesture_now = 0;
    static int gestures = 1 << 21;
    static bool neighbours = true;
    me::Document& d = *doc();
    const double w = it.points[1][0] - it.points[0][0], depth = it.points[1][1] - it.points[0][1];
    const std::array<double, 4> c = ramp_corners(it);
    const double middle[4] = {(c[0] + c[3]) * 0.5, (c[1] + c[2]) * 0.5, (c[0] + c[1]) * 0.5, (c[3] + c[2]) * 0.5};
    static constexpr const char* kNames[4] = {"side x0", "side x1", "side z0", "side z1"};
    ImGui::TextDisabled("sides (the height of a side's middle: lifting one makes a slope)");
    for (int i = 0; i < 4; ++i) {
        double h = middle[i];
        ImGui::SetNextItemWidth(110 * ui_scale());
        const bool changed = ImGui::DragScalar(kNames[i], ImGuiDataType_Double, &h, 0.01f, nullptr, nullptr, "%.3f");
        if (ImGui::IsItemActivated()) gesture_now = ++gestures;
        if (!changed || std::abs(h - middle[i]) < 1e-9) continue;
        const double by = h - middle[i];
        // The floors that end where this side is (the other half of a cut floor) are lifted there too.
        std::vector<std::pair<std::string, int>> others;
        if (neighbours) {
            const std::size_t a = i < 2 ? 0 : 1, b = 1 - a;
            const double here = it.points[static_cast<std::size_t>(i % 2)][a];
            for (const me::Item& o : d.items()) {
                if (o.kind != me::Kind::Floor || o.points.size() != 2 || o.key == it.key) continue;
                if (o.points[1][b] <= it.points[0][b] + 1e-6 || o.points[0][b] >= it.points[1][b] - 1e-6) continue;
                // Its far side against this near one, and the other way round.
                if (std::abs(o.points[static_cast<std::size_t>(1 - i % 2)][a] - here) < 1e-3)
                    others.push_back({o.key, static_cast<int>(a) * 2 + (1 - i % 2)});
            }
        }
        d.begin("lift a side", gesture_now);
        lift_side(d, it, i, by);
        for (const auto& [key, side] : others)
            if (const me::Item* o = d.find(key)) lift_side(d, *o, side, by);
        d.commit();
        break;
    }
    ImGui::Checkbox("floors that touch the side follow", &neighbours);
    (void)w, (void)depth;
}

void draw_ramp_rows(const me::Item& it) {
    static int gesture_now = 0;
    static int gestures = 1 << 20;
    me::Document& d = *doc();
    const double w = it.points[1][0] - it.points[0][0], depth = it.points[1][1] - it.points[0][1];
    if (w < 1e-6 || depth < 1e-6) return;
    const std::array<double, 4> corners = ramp_corners(it);
    static constexpr const char* kNames[4] = {"corner x0 z0", "corner x1 z0", "corner x1 z1", "corner x0 z1"};
    ImGui::TextDisabled("heights of the corners (a ramp for stairs; y grows downward)");
    for (int i = 0; i < 4; ++i) {
        double h = corners[static_cast<std::size_t>(i)];
        ImGui::SetNextItemWidth(110 * ui_scale());
        const bool changed = ImGui::DragScalar(kNames[i], ImGuiDataType_Double, &h, 0.01f, nullptr, nullptr, "%.3f");
        if (ImGui::IsItemActivated()) gesture_now = ++gestures;
        if (!changed) continue;
        // A plane has three heights to give: the corner across from the changed one follows.
        double y = it.y;
        me::Point slope = it.slope;
        switch (i) {
            case 0:
                slope = {(corners[1] - h) / w, (corners[3] - h) / depth};
                y = h;
                break;
            case 1:
                slope[0] = (h - y) / w;
                break;
            case 3:
                slope[1] = (h - y) / depth;
                break;
            default:
                // The far corner: along the side the ramp already climbs, else along z.
                if (std::abs(slope[0]) >= std::abs(slope[1]) && std::abs(slope[0]) > 1e-9) {
                    slope[0] = (h - y - slope[1] * depth) / w;
                } else {
                    slope[1] = (h - y - slope[0] * w) / depth;
                }
                break;
        }
        slope = {std::clamp(slope[0], -4.0, 4.0), std::clamp(slope[1], -4.0, 4.0)};
        d.begin("ramp", gesture_now);
        (void)d.set_ramp(it.key, y, slope);
        d.commit();
    }
    if (std::abs(it.slope[0]) > 1e-9 || std::abs(it.slope[1]) > 1e-9) {
        ImGui::TextDisabled("slope %.3f along x, %.3f along z", it.slope[0], it.slope[1]);
        ImGui::SameLine();
        if (ImGui::SmallButton("make level")) (void)d.set_ramp(it.key, (corners[0] + corners[2]) * 0.5, {0, 0});
    }
    if (const me::Item* now = d.find(it.key)) draw_side_rows(*now);
}

Result<std::string> ramp_from_faces() {
    using R = Result<std::string>;
    State& s = state();
    MeshSession* session = edit_session();
    Frame frame;
    if (doc() == nullptr || session == nullptr || !item_frame(s.edit_key, &frame))
        return R::fail("open a mesh and select the faces of the stairs");
    if (s.faces.empty()) return R::fail("select the treads of the stairs (or the whole staircase)");
    const mesh::Mesh& m = session->history.mesh();
    // The treads are the faces one stands on; a selection without any is taken whole.
    // The slope is the one through the middles of the treads: their corners alone would give stairs a ramp too flat.
    std::vector<me::Vec3> points, middles;
    for (const bool treads : {true, false}) {
        for (const int f : s.faces) {
            if (f < 0 || static_cast<std::size_t>(f) >= m.faces.size()) continue;
            // Up is -y: the undersides of the steps are no treads.
            if (treads && frame_turn(frame, mesh::face_normal(m, f))[1] > -0.7) continue;
            for (const int v : m.faces[static_cast<std::size_t>(f)].v)
                points.push_back(frame_to_world(frame, m.points[static_cast<std::size_t>(v)]));
            if (treads) middles.push_back(frame_to_world(frame, mesh::face_centre(m, f)));
        }
        if (!points.empty()) break;
    }
    const std::vector<me::Vec3>& fit = middles.size() >= 2 ? middles : points;
    if (points.size() < 3) return R::fail("no faces to make a ramp of");
    me::Vec3 lo = points[0], hi = points[0], mean{};
    for (const me::Vec3& p : points)
        for (std::size_t a = 0; a < 3; ++a) lo[a] = std::min(lo[a], p[a]), hi[a] = std::max(hi[a], p[a]);
    for (const me::Vec3& p : fit) mean = {mean[0] + p[0], mean[1] + p[1], mean[2] + p[2]};
    const double n = static_cast<double>(fit.size());
    mean = {mean[0] / n, mean[1] / n, mean[2] / n};
    if (hi[0] - lo[0] < 0.05 || hi[2] - lo[2] < 0.05) return R::fail("the selection is too narrow for a floor");
    // The plane of least squares through the points: y = mean + sx (x - mean x) + sz (z - mean z).
    double xx = 0, xz = 0, zz = 0, xy = 0, zy = 0;
    for (const me::Vec3& p : fit) {
        const double x = p[0] - mean[0], y = p[1] - mean[1], z = p[2] - mean[2];
        xx += x * x, xz += x * z, zz += z * z, xy += x * y, zy += z * y;
    }
    const double det = xx * zz - xz * xz;
    double sx = 0.0, sz = 0.0;
    if (std::abs(det) > 1e-9 * std::max(1.0, xx * zz)) {
        sx = (xy * zz - zy * xz) / det;
        sz = (zy * xx - xy * xz) / det;
    } else if (zz > xx && zz > 1e-9) {
        // The middles in one line: straight stairs.
        sz = zy / zz;
    } else if (xx > 1e-9) {
        sx = xy / xx;
    }
    // Stairs along an axis climb along it alone.
    if (std::abs(sx) < 0.03) sx = 0.0;
    if (std::abs(sz) < 0.03) sz = 0.0;
    sx = std::clamp(sx, -4.0, 4.0);
    sz = std::clamp(sz, -4.0, 4.0);
    // Under the treads, touching each where it meets the next riser: the ramp then starts level with the floor at the
    // foot and ends level with the landing. A character does not step up onto a lip, so a ramp laid over the edges
    // of the steps could not be entered.
    double base = mean[1] + sx * (lo[0] - mean[0]) + sz * (lo[2] - mean[2]);
    double under = -1e30;
    for (const me::Vec3& p : points) under = std::max(under, p[1] - (base + sx * (p[0] - lo[0]) + sz * (p[2] - lo[2])));
    base += under;
    doc()->begin("ramp from faces");
    Result<std::string> added = Result<std::string>::fail("no floor");
    if (const int sides = new_ramp_sides(); sides != 0) {
        // With sides of a kind the ramp is a floor of four corners: only such a floor's edges have kinds.
        const double w = hi[0] - lo[0], depth = hi[2] - lo[2];
        const std::vector<me::Vec3> corners{{lo[0], base, lo[2]},
                                            {hi[0], base + sx * w, lo[2]},
                                            {hi[0], base + sx * w + sz * depth, hi[2]},
                                            {lo[0], base + sz * depth, hi[2]}};
        // Its sides are the edges that run up the slope.
        const bool along_x = std::abs(sx * w) >= std::abs(sz * depth);
        added = doc()->add_floor_outline(corners);
        if (added)
            (void)doc()->set_outline(
                added.value(), corners,
                along_x ? std::vector<int>{sides, 0, sides, 0} : std::vector<int>{0, sides, 0, sides});
    } else {
        added = doc()->add_floor({lo[0], lo[2]}, {hi[0], hi[2]}, base);
        if (added) (void)doc()->set_ramp(added.value(), base, {sx, sz});
    }
    if (added) give_ground_material(added.value());
    doc()->commit();
    if (!added) return R::fail(added.error());
    char text[200];
    std::snprintf(text, sizeof(text),
                  "a ramp from the selected faces: %s, %.2f x %.2f m, from %.3f to %.3f m (slope %.3f along x, %.3f "
                  "along z)",
                  added.value().c_str(), hi[0] - lo[0], hi[2] - lo[2], base,
                  base + sx * (hi[0] - lo[0]) + sz * (hi[2] - lo[2]), sx, sz);
    s.status = text;
    return R::ok(s.status);
}

}  // namespace sh::tools::mapedit
