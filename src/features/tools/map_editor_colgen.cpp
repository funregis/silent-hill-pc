// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// "Collision from the model" in the map editor: the floors, ramps and walls read off the faces of the selected
// models (engine/devtools/collision_from_mesh.h), shown before they are made, named after the model so the same
// button makes them again when the model has changed.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include "engine/devtools/collision_from_mesh.h"
#include "features/tools/map_editor_internal.h"
#include "features/tools/tools_internal.h"

namespace sh::tools::mapedit {

namespace {

namespace cg = sh::devtools::collision_gen;

Vec3 v3(const me::Vec3& a) { return {a[0], a[1], a[2]}; }

constexpr const char* kAuto = "_auto_";
constexpr const char* kKept = "_kept_";
// What one 40 m cell of added collision holds (engine/world/added_collision.cpp).
constexpr int kCellWalls = 127;
constexpr int kCellFloors = 255;

// What the collision is read from: whole models, or the selected faces of the mesh being edited.
struct Source {
    std::vector<std::string> keys;
    std::vector<int> faces;  // of keys[0], in mesh mode; empty: the whole models
    bool operator==(const Source&) const = default;
};

enum PieceKind { kFloors, kRamps, kWalls, kColumns, kKinds };
constexpr const char* kKindName[kKinds] = {"floors", "ramps and stairs", "walls", "columns"};

// The ticks of one model, as they stood when its collision was made: the next update starts from them.
struct Choice {
    std::array<bool, kKinds> kinds{true, true, true, true};
    cg::Options options;
    // The middles of the pieces switched one by one against their kind's tick.
    std::vector<me::Vec3> floors_off, floors_on;
    std::vector<me::Vec3> walls_off, walls_on;
};

struct Shown {
    cg::Generated made;
    Source source;
    std::string base;
    std::uint32_t revision = 0;
    bool on = false;
    std::vector<char> floor_on, wall_on;
    int hover_floor = -1, hover_wall = -1;  // the row under the pointer, lit in the picture
    int pick_floor = -1, pick_wall = -1;    // the piece under the pointer in the picture, lit in both
    int paint = -1;                         // while the button is held: the state the pieces swept over take
};
cg::Options s_options;
std::array<bool, kKinds> s_kinds{true, true, true, true};
Shown s_shown;
std::map<std::string, Choice> s_choices;

std::vector<std::string> selected_models() {
    std::vector<std::string> keys;
    if (doc() == nullptr) return keys;
    for (const std::string& key : state().selection)
        if (const me::Item* it = doc()->find(key); it != nullptr && it->kind == me::Kind::Model) keys.push_back(key);
    return keys;
}

Source current_source() {
    const State& s = state();
    if (doc() == nullptr) return {};
    std::vector<std::string> models = selected_models();
    // The faces selected in the open mesh, unless another model is what is selected.
    const bool other = !models.empty() && (models.size() > 1 || models[0] != s.edit_key);
    if (edit_session() != nullptr && !s.faces.empty() && !other)
        if (const me::Item* it = doc()->find(s.edit_key); it != nullptr && it->kind == me::Kind::Model)
            return {{s.edit_key}, std::vector<int>(s.faces.begin(), s.faces.end())};
    return {std::move(models), {}};
}

// The model's name as a part of an id: small Latin letters, digits and _.
std::string base_name(const me::Item& model) {
    std::string name = model.id.substr(model.id.find(':') == std::string::npos ? 0 : model.id.find(':') + 1);
    for (char& c : name) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        } else if (!plain) {
            c = '_';
        }
    }
    return name.empty() ? "model" : name;
}

Result<cg::Generated> generate(const Source& source, cg::Options options) {
    using R = Result<cg::Generated>;
    if (doc() == nullptr) return R::fail("no mod chosen");
    if (source.keys.empty()) return R::fail("select the model (or several) to make collision of");
    // Everything is found; what is made of it is chosen in the list.
    options.floors = options.ramps = options.walls = true;
    std::vector<cg::Vec3> points;
    std::vector<std::array<int, 3>> triangles;
    if (!source.faces.empty()) {
        const MeshSession* session = edit_session();
        Frame frame;
        if (session == nullptr || state().edit_key != source.keys[0] || !item_frame(source.keys[0], &frame))
            return R::fail("the mesh whose faces were chosen is not open any more");
        const mesh::Mesh& m = session->history.mesh();
        for (const me::Vec3& p : m.points) points.push_back(frame_to_world(frame, p));
        for (const int f : source.faces) {
            if (f < 0 || static_cast<std::size_t>(f) >= m.faces.size()) continue;
            const std::vector<int>& v = m.faces[static_cast<std::size_t>(f)].v;
            for (std::size_t i = 1; i + 1 < v.size(); ++i) triangles.push_back({v[0], v[i], v[i + 1]});
        }
    } else {
        for (const std::string& key : source.keys) {
            const std::shared_ptr<const WorldMesh> mesh = world_mesh(key);
            if (mesh == nullptr) return R::fail(key + ": its mesh is not read yet (look at the model once)");
            const int first = static_cast<int>(points.size());
            points.insert(points.end(), mesh->points.begin(), mesh->points.end());
            for (const std::array<int, 3>& t : mesh->triangles)
                triangles.push_back({t[0] + first, t[1] + first, t[2] + first});
        }
    }
    if (triangles.empty()) return R::fail("the model has no faces");
    return R::ok(cg::collision_from_triangles(points, triangles, options));
}

double wall_length(const cg::Wall& w) {
    double length = 0.0;
    for (std::size_t i = 0; i + 1 < w.line.size(); ++i)
        length += std::hypot(w.line[i + 1][0] - w.line[i][0], w.line[i + 1][1] - w.line[i][1]);
    return length;
}

PieceKind kind_of(const cg::Floor& f) { return f.kind == cg::FloorKind::Level ? kFloors : kRamps; }
// A short closed line is a column: a pillar, a post, a trunk.
PieceKind kind_of(const cg::Wall& w) { return w.closed && wall_length(w) <= 4.0 ? kColumns : kWalls; }

me::Vec3 middle(const cg::Floor& f) {
    me::Vec3 m{};
    for (const cg::Vec3& p : f.outline)
        for (std::size_t k = 0; k < 3; ++k) m[k] += p[k] / static_cast<double>(f.outline.size());
    return m;
}

me::Vec3 middle(const cg::Wall& w) {
    if (w.closed) {
        me::Vec3 m{0.0, w.top, 0.0};
        for (std::size_t i = 0; i + 1 < w.line.size(); ++i) {
            m[0] += w.line[i][0] / static_cast<double>(w.line.size() - 1);
            m[2] += w.line[i][1] / static_cast<double>(w.line.size() - 1);
        }
        return m;
    }
    const std::size_t i = (w.line.size() - 1) / 2;
    return {(w.line[i][0] + w.line[i + 1][0]) * 0.5, w.top, (w.line[i][1] + w.line[i + 1][1]) * 0.5};
}

bool among(const std::vector<me::Vec3>& places, const me::Vec3& p) {
    return std::any_of(places.begin(), places.end(), [&p](const me::Vec3& q) {
        return std::abs(q[0] - p[0]) < 0.15 && std::abs(q[1] - p[1]) < 0.15 && std::abs(q[2] - p[2]) < 0.15;
    });
}

// The pieces of the list that are ticked: what "make" makes.
cg::Generated ticked(const Shown& shown) {
    cg::Generated g;
    for (std::size_t i = 0; i < shown.made.floors.size(); ++i)
        if (shown.floor_on[i] != 0) g.floors.push_back(shown.made.floors[i]);
    for (std::size_t i = 0; i < shown.made.walls.size(); ++i)
        if (shown.wall_on[i] != 0) g.walls.push_back(shown.made.walls[i]);
    g.tiny = shown.made.tiny, g.covered = shown.made.covered, g.unreachable = shown.made.unreachable;
    return g;
}

Choice choice_of(const Shown& shown) {
    Choice c;
    c.kinds = s_kinds;
    c.options = s_options;
    // Only the pieces that differ from their kind's tick.
    for (std::size_t i = 0; i < shown.made.floors.size(); ++i)
        if ((shown.floor_on[i] != 0) != s_kinds[kind_of(shown.made.floors[i])])
            (shown.floor_on[i] != 0 ? c.floors_on : c.floors_off).push_back(middle(shown.made.floors[i]));
    for (std::size_t i = 0; i < shown.made.walls.size(); ++i)
        if ((shown.wall_on[i] != 0) != s_kinds[kind_of(shown.made.walls[i])])
            (shown.wall_on[i] != 0 ? c.walls_on : c.walls_off).push_back(middle(shown.made.walls[i]));
    return c;
}

void tick_by(Shown& shown, const Choice& c) {
    shown.floor_on.assign(shown.made.floors.size(), 0);
    shown.wall_on.assign(shown.made.walls.size(), 0);
    for (std::size_t i = 0; i < shown.made.floors.size(); ++i) {
        const me::Vec3 m = middle(shown.made.floors[i]);
        const bool kind = c.kinds[kind_of(shown.made.floors[i])];
        shown.floor_on[i] = (kind ? !among(c.floors_off, m) : among(c.floors_on, m)) ? 1 : 0;
    }
    for (std::size_t i = 0; i < shown.made.walls.size(); ++i) {
        const me::Vec3 m = middle(shown.made.walls[i]);
        const bool kind = c.kinds[kind_of(shown.made.walls[i])];
        shown.wall_on[i] = (kind ? !among(c.walls_off, m) : among(c.walls_on, m)) ? 1 : 0;
    }
}

// The fullest 5 m square with the document's own collision counted in: "" when everything fits. The engine cuts a
// crowded 40 m cell down to such squares (world/added_collision.h) and leaves out only what one of them cannot hold.
std::string cell_limits(const cg::Generated& g, const std::string& replaced) {
    std::map<std::pair<int, int>, std::array<int, 2>> cells;
    constexpr double kPart = 5.0;
    const auto cell = [](double v) { return static_cast<int>(std::floor(v / kPart)); };
    const auto wall = [&](const me::Point& a, const me::Point& b) {
        // A wall also belongs to the cells a metre round it.
        for (int cz = cell(std::min(a[1], b[1]) - 1.0); cz <= cell(std::max(a[1], b[1]) + 1.0); ++cz)
            for (int cx = cell(std::min(a[0], b[0]) - 1.0); cx <= cell(std::max(a[0], b[0]) + 1.0); ++cx)
                ++cells[{cx, cz}][0];
    };
    const auto floor = [&](const std::vector<me::Vec3>& outline, const std::vector<int>& edges) {
        if (outline.size() < 3) return;
        cells[{cell(outline[0][0]), cell(outline[0][2])}][1] += static_cast<int>(outline.size()) - 2;
        for (std::size_t i = 0; i < edges.size() && i < outline.size(); ++i) {
            const me::Vec3 &a = outline[i], &b = outline[(i + 1) % outline.size()];
            if (edges[i] != 0) wall({a[0], a[2]}, {b[0], b[2]});
        }
    };
    for (const cg::Floor& f : g.floors) floor(f.outline, f.edges);
    for (const cg::Wall& w : g.walls)
        for (std::size_t i = 0; i + 1 < w.line.size(); ++i) wall(w.line[i], w.line[i + 1]);
    for (const me::Item& it : doc()->items()) {
        if (!replaced.empty() && it.id.starts_with(replaced)) continue;
        if (it.kind == me::Kind::Floor && !it.outline.empty()) floor(it.outline, it.edges);
        if (it.kind == me::Kind::Floor && it.outline.empty() && it.points.size() == 2)
            ++cells[{cell(it.points[0][0]), cell(it.points[0][1])}][1];
        if (it.kind == me::Kind::Wall)
            for (std::size_t i = 0; i + 1 < it.points.size(); ++i) wall(it.points[i], it.points[i + 1]);
    }
    int walls = 0, floors = 0;
    for (const auto& [at, n] : cells) walls = std::max(walls, n[0]), floors = std::max(floors, n[1]);
    if (walls <= kCellWalls && floors <= kCellFloors) return {};
    char text[240];
    std::snprintf(text, sizeof(text),
                  "TOO MUCH IN ONE 5 m SQUARE of the map: %d wall pieces (it holds %d), %d floor triangles (it holds "
                  "%d). The game leaves the rest out: raise the tolerance or join thin walls.",
                  walls, kCellWalls, floors, kCellFloors);
    return text;
}

bool same_place(const me::Item& kept, const cg::Floor& f) {
    const me::Vec3 m = middle(f);
    me::Vec3 k{};
    if (!kept.outline.empty()) {
        for (const me::Vec3& p : kept.outline)
            for (std::size_t i = 0; i < 3; ++i) k[i] += p[i] / static_cast<double>(kept.outline.size());
    } else if (kept.points.size() == 2) {
        k = {(kept.points[0][0] + kept.points[1][0]) * 0.5, kept.y, (kept.points[0][1] + kept.points[1][1]) * 0.5};
    } else {
        return false;
    }
    return std::hypot(k[0] - m[0], k[2] - m[2]) < 0.3 && std::abs(k[1] - m[1]) < 0.3;
}

bool same_place(const me::Item& kept, const cg::Wall& w) {
    const me::Point m{(w.line.front()[0] + w.line[1][0]) * 0.5, (w.line.front()[1] + w.line[1][1]) * 0.5};
    for (std::size_t i = 0; i + 1 < kept.points.size(); ++i) {
        const me::Point &a = kept.points[i], &b = kept.points[i + 1];
        const double dx = b[0] - a[0], dz = b[1] - a[1];
        const double len2 = dx * dx + dz * dz;
        const double t = len2 > 0.0 ? std::clamp(((m[0] - a[0]) * dx + (m[1] - a[1]) * dz) / len2, 0.0, 1.0) : 0.0;
        if (std::hypot(a[0] + dx * t - m[0], a[1] + dz * t - m[1]) < 0.1) return true;
    }
    return false;
}

struct Count {
    std::array<int, kKinds> kind{};
    int stairs = 0, steps = 0, pieces = 0;
};

Count count(const cg::Generated& g) {
    Count c;
    for (const cg::Floor& f : g.floors) {
        ++c.kind[kind_of(f)];
        c.stairs += f.kind == cg::FloorKind::Stairs ? 1 : 0;
        c.steps += f.steps;
    }
    for (const cg::Wall& w : g.walls) {
        ++c.kind[kind_of(w)];
        c.pieces += static_cast<int>(w.line.size()) - 1;
    }
    return c;
}

std::string words(const cg::Generated& g) {
    const Count c = count(g);
    char text[320];
    std::snprintf(text, sizeof(text),
                  "%d floor(s), %d ramp(s) (%d of them stairs, %d steps), %d wall line(s) and %d column(s) of %d "
                  "piece(s)",
                  c.kind[kFloors], c.kind[kRamps], c.stairs, c.steps, c.kind[kWalls], c.kind[kColumns], c.pieces);
    return text;
}

std::string left_out(const cg::Generated& g) {
    char text[160];
    std::snprintf(text, sizeof(text), "left out: %d tiny, %d underside(s), %d that no walk reaches", g.tiny, g.covered,
                  g.unreachable);
    return text;
}

// The ids of what a model gave: "<mod>:<model>_auto_..." is replaced by an update, "..._kept_..." stays.
struct Names {
    std::string base, replaced, held;
};

Names names_of(const Source& source) {
    Names n;
    n.base = base_name(*doc()->find(source.keys[0]));
    n.replaced = state().mod_id + ":" + n.base + kAuto;
    n.held = state().mod_id + ":" + n.base + kKept;
    return n;
}

// What the model's earlier collision tells of the choice made then: the kinds it has.
Choice choice_from_made(const Names& names) {
    Choice c;
    c.options = s_options;
    c.kinds = {false, false, false, false};
    bool any = false;
    for (const me::Item& it : doc()->items()) {
        if (it.kind != me::Kind::Floor && it.kind != me::Kind::Wall) continue;
        const bool made = it.id.starts_with(names.replaced), kept = it.id.starts_with(names.held);
        if (!made && !kept) continue;
        const std::string rest = it.id.substr((made ? names.replaced : names.held).size());
        any = true;
        c.kinds[kFloors] = c.kinds[kFloors] || rest.starts_with("floor");
        c.kinds[kRamps] = c.kinds[kRamps] || rest.starts_with("ramp") || rest.starts_with("stairs");
        c.kinds[kWalls] = c.kinds[kWalls] || rest.starts_with("wall");
        c.kinds[kColumns] = c.kinds[kColumns] || rest.starts_with("column");
    }
    if (!any) c.kinds = s_kinds;
    return c;
}

// Finds the pieces again. `fresh`: the ticks start from what was chosen for this model before; else they stay.
Result<void> preview(const Source& source, bool fresh) {
    if (doc() == nullptr || source.keys.empty() || doc()->find(source.keys[0]) == nullptr)
        return Result<void>::fail("select the model (or several) to make collision of");
    const Names names = names_of(source);
    Choice choice;
    if (!fresh && s_shown.on) {
        choice = choice_of(s_shown);
    } else if (const auto known = s_choices.find(names.base); known != s_choices.end()) {
        choice = known->second;
    } else {
        choice = choice_from_made(names);
    }
    s_options = choice.options;
    s_kinds = choice.kinds;
    Result<cg::Generated> made = generate(source, s_options);
    if (!made) {
        s_shown = Shown{};
        return Result<void>::fail(made.error());
    }
    s_shown = Shown{};
    s_shown.made = std::move(made.value());
    s_shown.source = source;
    s_shown.base = names.base;
    s_shown.revision = doc()->revision();
    s_shown.on = true;
    tick_by(s_shown, choice);
    return Result<void>::ok();
}

// Makes the ticked pieces of what is shown, in one step of the undo list.
Result<std::string> make_shown() {
    using R = Result<std::string>;
    if (!s_shown.on || doc() == nullptr) return R::fail("nothing is shown to make");
    const Shown shown = s_shown;
    const cg::Generated g = ticked(shown);
    const Names names = names_of(shown.source);
    const bool part = !shown.source.faces.empty();
    std::vector<std::string> old;
    std::vector<me::Item> kept;
    for (const me::Item& it : doc()->items()) {
        if (it.kind != me::Kind::Floor && it.kind != me::Kind::Wall) continue;
        if (it.id.starts_with(names.held)) kept.push_back(it);
        if (!it.id.starts_with(names.replaced)) continue;
        // Of a part of the model only what lay where its pieces lie is made again.
        const bool here = it.kind == me::Kind::Floor
                              ? std::any_of(shown.made.floors.begin(), shown.made.floors.end(),
                                            [&it](const cg::Floor& f) { return same_place(it, f); })
                              : std::any_of(shown.made.walls.begin(), shown.made.walls.end(),
                                            [&it](const cg::Wall& w) { return same_place(it, w); });
        if (!part || here) old.push_back(it.key);
    }
    if (g.floors.empty() && g.walls.empty() && old.empty()) return R::fail("nothing is ticked to make");
    int floors = 0, walls = 0, stay = 0;
    std::vector<std::string> added;
    doc()->begin_group("collision from the model");
    for (const std::string& key : old) (void)doc()->remove(key);
    for (const cg::Floor& f : g.floors) {
        if (std::any_of(kept.begin(), kept.end(),
                        [&f](const me::Item& k) { return k.kind == me::Kind::Floor && same_place(k, f); })) {
            ++stay;
            continue;
        }
        const char* kind = f.kind == cg::FloorKind::Level ? "floor" : f.kind == cg::FloorKind::Ramp ? "ramp" : "stairs";
        const Result<std::string> key = doc()->add_floor_outline(f.outline, names.base + kAuto + kind);
        if (!key) continue;
        (void)doc()->set_outline(key.value(), f.outline, f.edges);
        give_ground_material(key.value());
        added.push_back(key.value());
        ++floors;
    }
    for (const cg::Wall& w : g.walls) {
        if (std::any_of(kept.begin(), kept.end(),
                        [&w](const me::Item& k) { return k.kind == me::Kind::Wall && same_place(k, w); })) {
            ++stay;
            continue;
        }
        const Result<std::string> key =
            doc()->add_wall(w.line, w.top, names.base + kAuto + (kind_of(w) == kColumns ? "column" : "wall"));
        if (!key) continue;
        added.push_back(key.value());
        ++walls;
    }
    // What the faces could not tell: an edge left a step that has ground of another model, or of the map, more than
    // a step lower beside it (the head of a flight that ends in the air) is a drop as well.
    if (s_options.drop_edges) {
        for (const std::string& key : added) {
            const me::Item* it = doc()->find(key);
            if (it == nullptr || it->kind != me::Kind::Floor || it->outline.size() < 3) continue;
            double area = 0.0;
            for (std::size_t i = 0; i < it->outline.size(); ++i) {
                const me::Vec3 &a = it->outline[i], &b = it->outline[(i + 1) % it->outline.size()];
                area += a[0] * b[2] - b[0] * a[2];
            }
            std::vector<int> edges = it->edges;
            edges.resize(it->outline.size(), 0);
            bool changed = false;
            for (std::size_t i = 0; i < edges.size(); ++i) {
                if (edges[i] != 0) continue;
                if (!edge_over_lower_ground(key, it->outline[i], it->outline[(i + 1) % edges.size()],
                                            area > 0.0 ? 1.0 : -1.0))
                    continue;
                edges[i] = 1;
                changed = true;
            }
            if (changed) (void)doc()->set_outline(key, std::vector<me::Vec3>(it->outline), edges);
        }
    }
    doc()->end_group();
    s_choices[names.base] = choice_of(shown);
    s_shown = Shown{};
    char text[400];
    std::snprintf(text, sizeof(text),
                  "collision of %s: %d floor(s) and ramp(s), %d wall line(s) made, %zu earlier one(s) replaced, %d "
                  "kept as marked (%s)",
                  names.base.c_str(), floors, walls, old.size(), stay, words(g).c_str());
    State& s = state();
    s.status = text;
    const std::string limits = cell_limits(cg::Generated{}, {});
    if (!limits.empty()) s.status += "; " + limits;
    return R::ok(s.status);
}

Color color_of(PieceKind kind) {
    constexpr Color colors[kKinds] = {
        {0.35f, 1.0f, 0.45f, 1.0f}, {0.3f, 0.75f, 1.0f, 1.0f}, {1.0f, 0.3f, 0.9f, 1.0f}, {1.0f, 0.9f, 0.2f, 1.0f}};
    return colors[kind];
}

constexpr Color kOff{0.62f, 0.62f, 0.62f, 0.85f};
constexpr Color kDrop{1.0f, 0.55f, 0.1f, 1.0f};
constexpr float kDot = 6.0f;

// Where the pointer's ray meets a floor piece (metres along the ray), or nothing. A floor lies nearly level, so the
// ray is cut by the plane of its corners and the place tested inside the outline in plan.
std::optional<double> ray_floor(const me::Vec3& o, const me::Vec3& dir, const cg::Floor& f) {
    me::Vec3 n{}, m = middle(f);
    for (std::size_t i = 0; i < f.outline.size(); ++i) {
        const me::Vec3 &a = f.outline[i], &b = f.outline[(i + 1) % f.outline.size()];
        n[0] += (a[1] - b[1]) * (a[2] + b[2]);
        n[1] += (a[2] - b[2]) * (a[0] + b[0]);
        n[2] += (a[0] - b[0]) * (a[1] + b[1]);
    }
    const double facing = n[0] * dir[0] + n[1] * dir[1] + n[2] * dir[2];
    if (std::abs(facing) < 1e-9) return std::nullopt;
    const double t = (n[0] * (m[0] - o[0]) + n[1] * (m[1] - o[1]) + n[2] * (m[2] - o[2])) / facing;
    if (t <= 0.0) return std::nullopt;
    const double x = o[0] + dir[0] * t, z = o[2] + dir[2] * t;
    bool in = false;
    for (std::size_t i = 0, j = f.outline.size() - 1; i < f.outline.size(); j = i++) {
        const me::Vec3 &a = f.outline[i], &b = f.outline[j];
        if ((a[2] > z) != (b[2] > z) && x < (b[0] - a[0]) * (z - a[2]) / (b[2] - a[2]) + a[0]) in = !in;
    }
    return in ? std::optional<double>(t) : std::nullopt;
}

constexpr double kWallShown = 0.5;  // metres of a wall drawn (and clicked) under its top line

// The same for a wall: the upright strip under each piece of its line, or the line itself near the pointer.
std::optional<double> ray_wall(const me::Vec3& o, const me::Vec3& dir, const cg::Wall& w) {
    std::optional<double> best;
    for (std::size_t i = 0; i + 1 < w.line.size(); ++i) {
        const me::Vec3 a{w.line[i][0], w.top, w.line[i][1]}, b{w.line[i + 1][0], w.top, w.line[i + 1][1]};
        const double ex = b[0] - a[0], ez = b[2] - a[2];
        // The strip's plane is upright: its normal lies in plan.
        const double facing = -ez * dir[0] + ex * dir[2];
        std::optional<double> t;
        if (std::abs(facing) > 1e-9) {
            const double at = (-ez * (a[0] - o[0]) + ex * (a[2] - o[2])) / facing;
            const double x = o[0] + dir[0] * at, y = o[1] + dir[1] * at, z = o[2] + dir[2] * at;
            const double s = ((x - a[0]) * ex + (z - a[2]) * ez) / std::max(ex * ex + ez * ez, 1e-12);
            if (at > 0.0 && s >= 0.0 && s <= 1.0 && y >= w.top - 0.03 && y <= w.top + kWallShown) t = at;
        }
        if (!t && near_pointer_line(v3(a), v3(b), 6.0f)) {
            const me::Vec3 mid{(a[0] + b[0]) * 0.5, w.top, (a[2] + b[2]) * 0.5};
            t = std::max(0.01, (mid[0] - o[0]) * dir[0] + (mid[1] - o[1]) * dir[1] + (mid[2] - o[2]) * dir[2]);
        }
        if (t && (!best || *t < *best)) best = t;
    }
    return best;
}

constexpr Color kLit{1.0f, 1.0f, 1.0f, 1.0f};

// The pieces in colour by kind, the ones switched off grey. A click on a piece (its polygon, a wall's line or the
// strip under it, the dot in its middle) switches it; held and swept, the button gives the pieces it passes the
// state the first one took. True while the picture's clicks are the preview's.
bool draw_shown(Draw3D& d, Shown& shown) {
    const ImGuiIO& io = ImGui::GetIO();
    const bool free = !io.WantCaptureMouse && !io.KeyAlt;
    shown.pick_floor = shown.pick_wall = -1;
    Vec3 origin, way;
    if (free && pointer_ray(&origin, &way)) {
        const me::Vec3 o{origin.x, origin.y, origin.z}, dir{way.x, way.y, way.z};
        double nearest = 1e30;
        // The nearest to the camera of what lies under the pointer; a dot wins over what it lies on.
        for (std::size_t n = 0; n < shown.made.floors.size(); ++n) {
            me::Vec3 m = middle(shown.made.floors[n]);
            m[1] -= 0.02;
            std::optional<double> t = ray_floor(o, dir, shown.made.floors[n]);
            if (near_pointer(v3(m), kDot + 3.0f)) t = 0.0;
            if (t && *t < nearest) nearest = *t, shown.pick_floor = static_cast<int>(n), shown.pick_wall = -1;
        }
        for (std::size_t n = 0; n < shown.made.walls.size(); ++n) {
            std::optional<double> t = ray_wall(o, dir, shown.made.walls[n]);
            if (near_pointer(v3(middle(shown.made.walls[n])), kDot + 3.0f)) t = 0.0;
            if (t && *t < nearest) nearest = *t, shown.pick_wall = static_cast<int>(n), shown.pick_floor = -1;
        }
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) shown.paint = -1;
    char* under = shown.pick_floor >= 0  ? &shown.floor_on[static_cast<std::size_t>(shown.pick_floor)]
                  : shown.pick_wall >= 0 ? &shown.wall_on[static_cast<std::size_t>(shown.pick_wall)]
                                         : nullptr;
    if (free && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        shown.paint = under != nullptr ? (*under != 0 ? 0 : 1) : -2;
    }
    if (under != nullptr && shown.paint >= 0) *under = static_cast<char>(shown.paint);

    for (std::size_t n = 0; n < shown.made.floors.size(); ++n) {
        const cg::Floor& f = shown.made.floors[n];
        const int index = static_cast<int>(n);
        const bool on = shown.floor_on[n] != 0, lit = shown.hover_floor == index || shown.pick_floor == index;
        const Color color = color_of(kind_of(f));
        me::Vec3 m = middle(f);
        m[1] -= 0.02;
        for (std::size_t i = 0; i < f.outline.size(); ++i) {
            me::Vec3 a = f.outline[i], b = f.outline[(i + 1) % f.outline.size()];
            // A little over the faces it lies on.
            a[1] -= 0.02, b[1] -= 0.02;
            d.line(v3(a), v3(b), !on ? kOff : f.edges[i] == 1 ? kDrop : color, lit ? 5.0f : on ? 2.5f : 1.5f);
            // The piece under the pointer shows as a whole: spokes from its middle.
            if (lit) d.line(v3(m), v3(a), kLit, 1.0f);
        }
        if (f.kind == cg::FloorKind::Stairs && on)
            d.label(v3(m), "stairs: " + std::to_string(f.steps) + " steps", color);
        d.knob(v3(m), lit ? kDot + 3.0f : kDot, lit ? kLit : on ? color : kOff);
    }
    for (std::size_t n = 0; n < shown.made.walls.size(); ++n) {
        const cg::Wall& w = shown.made.walls[n];
        const int index = static_cast<int>(n);
        const bool on = shown.wall_on[n] != 0, lit = shown.hover_wall == index || shown.pick_wall == index;
        const Color color = on ? color_of(kind_of(w)) : kOff;
        for (std::size_t i = 0; i < w.line.size(); ++i) {
            const me::Vec3 a{w.line[i][0], w.top, w.line[i][1]};
            d.line(v3(a), {a[0], a[1] + kWallShown, a[2]}, lit ? kLit : color, 1.0f);
            if (i + 1 < w.line.size())
                d.line(v3(a), {w.line[i + 1][0], w.top, w.line[i + 1][1]}, color, lit ? 5.0f : on ? 2.5f : 1.5f);
        }
        d.knob(v3(middle(w)), lit ? kDot + 3.0f : kDot, lit ? kLit : color);
    }
    // While the preview is open the left button means its pieces only: nothing is selected, no handle or
    // rectangle starts (Alt still turns the view, the right button still flies).
    return free;
}

void set_kind(PieceKind kind, bool on) {
    s_kinds[kind] = on;
    for (std::size_t i = 0; i < s_shown.made.floors.size(); ++i)
        if (kind_of(s_shown.made.floors[i]) == kind) s_shown.floor_on[i] = on ? 1 : 0;
    for (std::size_t i = 0; i < s_shown.made.walls.size(); ++i)
        if (kind_of(s_shown.made.walls[i]) == kind) s_shown.wall_on[i] = on ? 1 : 0;
}

std::string row_text(const cg::Floor& f) {
    double area = 0.0, lo = f.outline[0][1], hi = lo;
    me::Vec3 least = f.outline[0], most = least;
    for (std::size_t i = 0; i < f.outline.size(); ++i) {
        const cg::Vec3 &a = f.outline[i], &b = f.outline[(i + 1) % f.outline.size()];
        area += (a[0] * b[2] - b[0] * a[2]) * 0.5;
        lo = std::min(lo, a[1]), hi = std::max(hi, a[1]);
        for (std::size_t k = 0; k < 3; ++k) least[k] = std::min(least[k], a[k]), most[k] = std::max(most[k], a[k]);
    }
    char text[160];
    // Heights as the editor shows them: metres up.
    if (f.kind == cg::FloorKind::Level) {
        std::snprintf(text, sizeof(text), "floor %.1f x %.1f m (%.1f m2), height %.2f", most[0] - least[0],
                      most[2] - least[2], std::abs(area), -(lo + hi) * 0.5);
    } else if (f.kind == cg::FloorKind::Stairs) {
        std::snprintf(text, sizeof(text), "stairs of %d steps, %.1f x %.1f m, height %.2f to %.2f", f.steps,
                      most[0] - least[0], most[2] - least[2], -hi, -lo);
    } else {
        std::snprintf(text, sizeof(text), "ramp %.1f x %.1f m, height %.2f to %.2f", most[0] - least[0],
                      most[2] - least[2], -hi, -lo);
    }
    return text;
}

std::string row_text(const cg::Wall& w) {
    char text[160];
    std::snprintf(text, sizeof(text), "%s %.1f m long, %d piece(s), top at %.2f",
                  kind_of(w) == kColumns ? "column" : "wall", wall_length(w), static_cast<int>(w.line.size()) - 1,
                  -w.top);
    return text;
}

// The found pieces by kind: a tick each, lit in the picture while the pointer is on the row.
void piece_list() {
    s_shown.hover_floor = s_shown.hover_wall = -1;
    const Count all = count(s_shown.made);
    ImGui::BeginChild("##pieces", ImVec2(0, 190 * ui_scale()), ImGuiChildFlags_Borders);
    for (int kind = 0; kind < kKinds; ++kind) {
        if (all.kind[static_cast<std::size_t>(kind)] == 0) continue;
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ImVec4(color_of(static_cast<PieceKind>(kind)).r, color_of(static_cast<PieceKind>(kind)).g,
                                     color_of(static_cast<PieceKind>(kind)).b, 1.0f));
        const bool open = ImGui::TreeNodeEx(kKindName[kind], ImGuiTreeNodeFlags_DefaultOpen, "%s: %d", kKindName[kind],
                                            all.kind[static_cast<std::size_t>(kind)]);
        ImGui::PopStyleColor();
        if (!open) continue;
        const auto row = [](std::vector<char>& on, std::size_t i, const std::string& text, int* hover, char mark) {
            ImGui::PushID(static_cast<int>(i) * 2 + (mark == 'w' ? 1 : 0));
            bool ticked = on[i] != 0;
            // The piece under the pointer in the picture: its row is lit and brought into view.
            const bool picked = (mark == 'w' ? s_shown.pick_wall : s_shown.pick_floor) == static_cast<int>(i);
            if (picked) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 0.3f, 1.0f));
            if (ImGui::Checkbox(text.c_str(), &ticked)) on[i] = ticked ? 1 : 0;
            if (picked) {
                ImGui::PopStyleColor();
                if (!ImGui::IsItemVisible()) ImGui::SetScrollHereY(0.5f);
            }
            if (ImGui::IsItemHovered()) *hover = static_cast<int>(i);
            ImGui::PopID();
        };
        for (std::size_t i = 0; i < s_shown.made.floors.size(); ++i)
            if (kind_of(s_shown.made.floors[i]) == kind)
                row(s_shown.floor_on, i, row_text(s_shown.made.floors[i]), &s_shown.hover_floor, 'f');
        for (std::size_t i = 0; i < s_shown.made.walls.size(); ++i)
            if (kind_of(s_shown.made.walls[i]) == kind)
                row(s_shown.wall_on, i, row_text(s_shown.made.walls[i]), &s_shown.hover_wall, 'w');
        ImGui::TreePop();
    }
    ImGui::EndChild();
}

// The numbers of the search, for the model the defaults do not fit.
bool fine_tuning() {
    bool changed = false;
    changed |= ImGui::Checkbox("a flight of steps as one ramp", &s_options.stairs);
    changed |=
        ImGui::Checkbox("\"drop\" on the sides of ramps and the free edges of raised floors", &s_options.drop_edges);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "A walker falls off such an edge and is stopped below it,\n"
            "instead of being lifted onto the higher floor from its side.");
    changed |= ImGui::Checkbox("also find floors no walk reaches (roofs, table tops)", &s_options.unreachable);
    const auto drag = [&changed](const char* label, double* value, double lo, double hi, float speed, const char* tip) {
        ImGui::SetNextItemWidth(110 * ui_scale());
        if (ImGui::DragScalar(label, ImGuiDataType_Double, value, speed, &lo, &hi, "%.3f")) changed = true;
        *value = std::clamp(*value, lo, hi);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    };
    drag("tolerance, m", &s_options.tolerance, 0.002, 0.5, 0.002f,
         "How far a simplified outline or wall line may leave the faces:\nmore gives fewer corners and pieces.");
    drag("steepest ground, degrees", &s_options.max_slope_degrees, 5.0, 75.0, 0.5f,
         "A steeper face is no ground: it is cut for walls instead.");
    drag("least floor, m2", &s_options.min_area, 0.0, 10.0, 0.01f, "A smaller flat piece is left out.");
    drag("join thin walls, m", &s_options.thin_walls, 0.0, 1.0, 0.01f,
         "Of two wall lines side by side nearer than this (the two faces of a partition)\n"
         "only the longer stays. 0: both.");
    return changed;
}

}  // namespace

Result<std::string> collision_from_models(const std::vector<std::string>& keys, const cg::Options& asked, bool apply,
                                          bool selected_faces) {
    using R = Result<std::string>;
    // `asked` may be the panel's own options, which finding the pieces sets from the model's earlier choice.
    const cg::Options options = asked;
    Source source{keys, {}};
    if (selected_faces) {
        source = current_source();
        if (source.faces.empty()) return R::fail("open a mesh and select its faces");
    }
    // Asked for by name, the kinds and numbers are the ones named; the pieces switched off before stay off.
    s_shown = Shown{};
    if (const Result<void> found = preview(source, true); !found) return R::fail(found.error());
    s_options = options;
    if (const Result<void> found = preview(source, false); !found) return R::fail(found.error());
    set_kind(kFloors, options.floors);
    set_kind(kRamps, options.ramps);
    set_kind(kWalls, options.walls);
    set_kind(kColumns, options.walls);
    const std::string found_words = words(ticked(s_shown)) + "; " + left_out(s_shown.made);
    return apply ? make_shown() : R::ok(found_words);
}

cg::Options& collision_options() { return s_options; }

void colgen_open() {
    show_panel("mapedit.collision");
    const Result<void> found = preview(current_source(), true);
    if (!found) state().status = found.error();
}

bool colgen_overlay(Draw3D& d) {
    if (!s_shown.on || doc() == nullptr) return false;
    // What is shown was read off the models as they stood: an edit takes it away, and so does another selection
    // (of a part, leaving its mesh).
    const bool part = !s_shown.source.faces.empty();
    const bool same = part ? edit_session() != nullptr && state().edit_key == s_shown.source.keys[0]
                           : s_shown.source.keys == selected_models();
    if (s_shown.revision != doc()->revision() || !same) {
        s_shown = Shown{};
        return false;
    }
    return draw_shown(d, s_shown);
}

void colgen_rows() {
    State& s = state();
    const Source now = current_source();
    const Source source = s_shown.on ? s_shown.source : now;
    if (doc() == nullptr || source.keys.empty() || doc()->find(source.keys[0]) == nullptr) return;
    if (!ImGui::CollapsingHeader("Collision from the model", ImGuiTreeNodeFlags_DefaultOpen)) return;
    const Names names = names_of(source);
    int old = 0, kept = 0;
    for (const me::Item& it : doc()->items()) {
        if (it.kind != me::Kind::Floor && it.kind != me::Kind::Wall) continue;
        old += it.id.starts_with(names.replaced) ? 1 : 0;
        kept += it.id.starts_with(names.held) ? 1 : 0;
    }
    const auto failed = [&s](const auto& done) {
        if (!done) s.status = done.error();
    };
    if (!s_shown.on) {
        if (source.faces.empty()) {
            ImGui::TextWrapped(
                "%zu model(s) selected: floors, stairs, walls and columns are found on their faces "
                "and shown; you choose which of them become collision.",
                source.keys.size());
        } else {
            ImGui::TextWrapped("%zu selected face(s) of the open mesh: only they are read.", source.faces.size());
        }
        if (ImGui::Button("find floors and walls")) failed(preview(source, true));
        if (old > 0) {
            ImGui::SameLine();
            if (ImGui::Button("update the collision of this model")) {
                const Result<void> found = preview(source, true);
                failed(found);
                if (found) failed(make_shown());
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(
                    "Finds them again and makes the same kinds and pieces as the last time,\n"
                    "in place of what this model gave before.");
        }
        if (old > 0 || kept > 0) ImGui::TextDisabled("%d made earlier, %d of them marked as kept", old + kept, kept);
        return;
    }
    // In the mesh editor another choice of faces is taken with the button, not by itself.
    if (!source.faces.empty() && !(now == source)) {
        if (ImGui::SmallButton("read the faces selected now")) failed(preview(now, true));
    }
    for (int kind = 0; kind < kKinds; ++kind) {
        bool on = s_kinds[static_cast<std::size_t>(kind)];
        if (ImGui::Checkbox(kKindName[kind], &on)) set_kind(static_cast<PieceKind>(kind), on);
        if (kind == kFloors || kind == kWalls) ImGui::SameLine();
    }
    const auto all = [](bool on) {
        // Every piece, whatever its kind's tick says; the ticks of the kinds follow.
        for (int kind = 0; kind < kKinds; ++kind) set_kind(static_cast<PieceKind>(kind), on);
    };
    if (ImGui::SmallButton("select all")) all(true);
    ImGui::SameLine();
    if (ImGui::SmallButton("deselect all")) all(false);
    ImGui::SameLine();
    if (ImGui::SmallButton("floors only")) {
        for (int kind = 0; kind < kKinds; ++kind) set_kind(static_cast<PieceKind>(kind), kind == kFloors);
    }
    ImGui::TextDisabled("click a piece in the picture to switch it (hold and sweep: several); grey is off");
    piece_list();
    const cg::Generated chosen = ticked(s_shown);
    ImGui::TextWrapped("will be made: %s", words(chosen).c_str());
    ImGui::TextDisabled("%s", left_out(s_shown.made).c_str());
    if (const std::string limits = cell_limits(chosen, source.faces.empty() ? names.replaced : std::string());
        !limits.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.3f, 1.0f), "%s", limits.c_str());
    if (ImGui::Button(old > 0 ? "update the collision of this model" : "make the collision")) failed(make_shown());
    ImGui::SameLine();
    if (ImGui::Button("cancel")) s_shown = Shown{};
    if (old > 0 || kept > 0)
        ImGui::TextDisabled(source.faces.empty() ? "%d made earlier will be replaced, %d marked as kept stay"
                                                 : "of %d made earlier those lying here are replaced, %d kept stay",
                            old, kept);
    if (s_shown.on && ImGui::TreeNode("fine tuning")) {
        if (fine_tuning()) failed(preview(source, false));
        ImGui::TreePop();
    }
}

void colgen_keep_row(const me::Item& it) {
    const std::size_t made = it.id.find(kAuto), held = it.id.find(kKept);
    if (made == std::string::npos && held == std::string::npos) return;
    const bool keep = held != std::string::npos;
    const std::size_t at = keep ? held : made;
    ImGui::TextDisabled(keep ? "made from a model, kept: an update of the model's collision leaves it"
                             : "made from a model: an update of the model's collision replaces it");
    if (!ImGui::Button(keep ? "let the update replace it" : "keep it on update")) return;
    // The other mark and, where that name is taken, the next free number.
    const std::string stem = it.id.substr(0, at) + (keep ? kAuto : kKept);
    std::string rest = it.id.substr(at + 6);
    const std::string key = it.key;
    defer([stem, rest, key] {
        if (doc() == nullptr) return;
        Result<std::string> renamed = doc()->rename(key, stem + rest);
        for (int n = 2; !renamed && n < 100; ++n) renamed = doc()->rename(key, stem + rest + "_" + std::to_string(n));
        if (!renamed) {
            state().status = renamed.error();
            return;
        }
        select({renamed.value()});
        state().status = renamed.value() + (renamed.value().find(kKept) != std::string::npos
                                                ? ": kept when the model's collision is updated"
                                                : ": replaced when the model's collision is updated");
    });
}

}  // namespace sh::tools::mapedit
