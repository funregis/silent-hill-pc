// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The map editor (docs/modding/map-editor.md): the modding tools' editor mode turned to building what a mod adds to
// a map. The document (engine/devtools/map_edit_doc.h) holds the mod's files; this file shows it in the held world
// and edits it: the placed models are drawn from the document through the world object runtime's tool hook (the
// map's own copies of them are hidden meanwhile), floors, walls, camera zones and rooms are drawn as lines over the
// picture, a click picks by the meshes, handles move, turn and size the selection, and the pieces the game's own
// cells are built of can be picked and copied into the mod, from this map or from another one. Nothing of the
// game's rules is here, and no file is written except through the document's save.

#include "features/tools/map_editor_internal.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <numbers>

#include "engine/app/map_info_tables.h"
#include "engine/camera/view_system.h"
#include "engine/devtools/free_camera_api.h"
#include "engine/devtools/map_editor_start.h"
#include "engine/devtools/tool_mode.h"
#include "engine/game_state/game_state.h"
#include "engine/game_state/game_state_world.h"
#include "engine/log/sh_log.h"
#include "engine/manifest/map_manifest.h"
#include "engine/maps/map_runtime.h"
#include "engine/mods/registry.h"
#include "engine/runtime/world_object_runtime.h"
#include "engine/vfs/vfs_data_json.h"
#include "engine/world/object_queue.h"
#include "engine/world/world_objects.h"
#include "features/tools/asset_views.h"
#include "features/tools/tools_internal.h"
#include "render/scene/area_cells.h"
#include "render/scene/scene.h"
#include "render/world/world_scene.h"

extern "C" const char* ShGameData_Path(void);

namespace sh::tools::mapedit {

namespace {

namespace gs = sh::game_state;
namespace fs = std::filesystem;

constexpr double kPi = std::numbers::pi;
constexpr double kUnitsPerMetre = 256.0;  // of a library model's mesh
constexpr double kWallHeight = 2.5;       // drawn below a wall's top (the data's default height)
constexpr double kWallBand = 0.5;         // of an unselected wall, drawn over its line on the ground
// Of the document, nearest first: the frame's list of added places, less some room for what the game and the mod add.
constexpr int kDrawnModels = sh::world::ObjectQueue::kAddedCapacity - 64;
constexpr double kPieceReach = 200.0;      // metres from the camera within which the game's pieces are picked
constexpr double kDepthReach = 90.0;       // and within which they are drawn into the depth picture
constexpr float kGameProjection = 224.0f;  // the game's own distance to the screen
constexpr const char* kOverlayId = "mapedit.overlay";

const Color kAxis[3] = {{1.0f, 0.3f, 0.3f, 1.0f}, {0.3f, 1.0f, 0.3f, 1.0f}, {0.35f, 0.5f, 1.0f, 1.0f}};

// --- small geometry ---

me::Vec3 add(const me::Vec3& a, const me::Vec3& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
me::Vec3 sub(const me::Vec3& a, const me::Vec3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
me::Vec3 mul(const me::Vec3& a, double k) { return {a[0] * k, a[1] * k, a[2] * k}; }
double dot(const me::Vec3& a, const me::Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
double length(const me::Vec3& a) { return std::sqrt(dot(a, a)); }
me::Vec3 cross(const me::Vec3& a, const me::Vec3& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
Vec3 v3(const me::Vec3& a) { return {a[0], a[1], a[2]}; }
me::Vec3 a3(const Vec3& a) { return {a.x, a.y, a.z}; }

struct Mat3 {
    double m[3][3];
};

// A world object's rotation (degrees about x, y, z) as the world drawer builds its matrix.
Mat3 rotation_of(const me::Vec3& degrees) {
    const double x = degrees[0] * kPi / 180.0, y = degrees[1] * kPi / 180.0, z = degrees[2] * kPi / 180.0;
    const double sx = std::sin(x), cx = std::cos(x), sy = std::sin(y), cy = std::cos(y), sz = std::sin(z),
                 cz = std::cos(z);
    return {{{cy * cz + sy * sx * sz, -cy * sz + sy * sx * cz, sy * cx},
             {cx * sz, cx * cz, -sx},
             {-sy * cz + cy * sx * sz, sy * sz + cy * sx * cz, cy * cx}}};
}

me::Vec3 turn(const Mat3& r, const me::Vec3& v) {
    return {r.m[0][0] * v[0] + r.m[0][1] * v[1] + r.m[0][2] * v[2],
            r.m[1][0] * v[0] + r.m[1][1] * v[1] + r.m[1][2] * v[2],
            r.m[2][0] * v[0] + r.m[2][1] * v[1] + r.m[2][2] * v[2]};
}

me::Vec3 turn_back(const Mat3& r, const me::Vec3& v) {
    return {r.m[0][0] * v[0] + r.m[1][0] * v[1] + r.m[2][0] * v[2],
            r.m[0][1] * v[0] + r.m[1][1] * v[1] + r.m[2][1] * v[2],
            r.m[0][2] * v[0] + r.m[1][2] * v[1] + r.m[2][2] * v[2]};
}

// How a model stands in the world.
struct Placement {
    me::Vec3 position{};
    Mat3 rotation{};
    double scale = 1.0;
    bool mirror = false;
};

Placement placement_of(const me::Vec3& position, const me::Vec3& rotation, const me::ModelSource& source) {
    return {position, rotation_of(rotation), source.scale > 0.0 ? source.scale : 1.0, source.mirror};
}

me::Vec3 to_world(const Placement& p, me::Vec3 local) {
    if (p.mirror) local[0] = -local[0];
    return add(turn(p.rotation, mul(local, p.scale)), p.position);
}

// --- state and caches ---

struct Caches {
    std::uint32_t epoch = 0;
    std::map<std::string, MeshInfo> meshes;  // by source
    std::map<std::string, me::ModelSource> meshes_wanted;
    std::map<std::string, std::string> areas;  // map -> area
    std::set<std::string> areas_wanted;
    std::map<std::string, std::vector<std::string>> models;  // area -> "<ROOT>/<MODEL>"
    std::set<std::string> models_wanted;
};
Caches s_cache;

// The world drawer's side: the names the document's meshes are registered under and each thing's draw record.
struct Drawn {
    std::string map;
    std::map<std::string, std::string> names;  // source with scale and mirror -> registered model name
    struct Record {
        gs::PickupRecord record = nullptr;
        std::string name;
    };
    std::map<std::string, Record> records;  // by key
    std::set<std::string> hidden;           // the map's own objects hidden while the editor draws the document's
};
Drawn s_drawn;

struct Drag {
    enum Kind { None, Axis, Plane, Ring, Scale, Point, Edge, Orbit, Rect } kind = None;
    int axis = 0;
    int gesture = 0;
    me::Vec3 pivot{};
    double start = 0.0;  // the axis parameter, the angle or the distance the drag began at
    me::Vec3 start_hit{};
    me::Vec3 applied{};  // of the snapped total, what the document already has
    double applied_turn = 0.0, applied_factor = 1.0;
    std::string key;  // Point, Edge: whose
    int index = 0;
    std::vector<me::Point> points;                  // as they were when the drag began
    std::optional<me::Vec3> grab;                   // the moved things' corner that a snap puts on its target
    std::optional<SnapHit> snapped;                 // Point: what the point went to this frame
    ImVec2 mouse{};                                 // where it began
    double yaw = 0.0, pitch = 0.0, distance = 0.0;  // Orbit
    bool copied = false;  // begun with Shift: a copy is dragged, and the copy and the drag are one step
};
Drag s_drag;
int s_gestures = 0;
bool s_handle_took_click = false;

struct Ui {
    char filter[64] = "";
    char tree_filter[64] = "";
    std::string browser_map;
    std::string browser_model;
    bool started = false;  // the --mapeditor start has arranged the panels
    int arrange = 0;       // frames the panels are still put to their places of that start
    bool was_active = false;
    int play_in = 0;  // frames until the editor lets the game run ("Play from here")
    std::optional<me::Vec3> play_at;
    bool play_after_reload = false;
    std::optional<std::array<double, 5>> camera_after_reload;  // x y z yaw pitch
    short projection_before = 0;
    std::vector<me::Backup> backups;
    bool backups_read = false;
};
Ui s_ui;

std::string source_key(const me::ModelSource& s) {
    return s.file + "|" + s.map + "|" + s.cell + "|" + s.model + "|" + s.plain;
}

bool is_piece(const std::string& key) { return key.starts_with("game:"); }

std::optional<std::vector<std::uint8_t>> read_bytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// "map3_s00" -> "HP": the area whose file holds the map's models, from the map's overlay.json.
std::string read_area(const std::string& map) {
    const std::string relative = "maps/" + map + "/overlay.json";
    const std::optional<std::string> text = ShVfs_ReadDataJsonText(relative.c_str(), ShGameData_Path());
    const auto parsed = text ? json::parse(*text) : Result<json::Value>::fail("not read");
    if (!parsed) return {};
    const json::Value* type = parsed.value().find("map_type");
    const sh::app::MapTypeRecord* record =
        type != nullptr && type->is_string()
            ? sh::app::map_type_record(sh::maps::MapRuntime::map_type_of(type->string()))
            : nullptr;
    return record != nullptr ? std::string(record->tag, strnlen(record->tag, sizeof(record->tag))) : std::string();
}

std::string area_file(const std::string& area) { return "maps/areas/" + area + ".glb"; }

MeshInfo read_mesh(const me::ModelSource& s) {
    MeshInfo info;
    if (!s.file.empty()) {
        std::string path = s.file;
        if (const std::size_t dot = path.rfind('.'); dot != std::string::npos) path.resize(dot);
        const std::string stem = path.substr(path.rfind('/') == std::string::npos ? 0 : path.rfind('/') + 1);
        const std::string file = "convert/models/" + path + ".glb";
        info.model = scene::find_model(file, stem + "/#0", false);
        if (!info.model) info.model = scene::find_model(file, stem + "/OBJ0", false);
    } else {
        const std::string area = !s.map.empty() ? read_area(s.map) : state().area;
        const std::string name = area.empty()
                                     ? std::string()
                                     : world_scene::area_model_name(area, s.cell, s.map.empty() ? s.plain : s.model);
        if (!name.empty()) info.model = scene::find_model(area_file(area), name, false);
    }
    if (info.model && !info.model->mesh.vertices.empty()) {
        info.lo = {1e30, 1e30, 1e30};
        info.hi = {-1e30, -1e30, -1e30};
        for (const scene::CellVertex& v : info.model->mesh.vertices) {
            const double p[3] = {v.x / kUnitsPerMetre, v.y / kUnitsPerMetre, v.z / kUnitsPerMetre};
            for (std::size_t k = 0; k < 3; ++k) {
                info.lo[k] = std::min(info.lo[k], p[k]);
                info.hi[k] = std::max(info.hi[k], p[k]);
            }
        }
    }
    return info;
}

// The asked-for meshes, areas and model lists, a few a frame: each may read a file.
void fill_caches() {
    if (s_cache.epoch != assets::asset_epoch()) {
        s_cache.meshes.clear();
        s_cache.models.clear();
        s_cache.epoch = assets::asset_epoch();
    }
    for (const std::string& map : std::exchange(s_cache.areas_wanted, {})) s_cache.areas[map] = read_area(map);
    int budget = 6;
    while (!s_cache.meshes_wanted.empty() && budget-- > 0) {
        const auto first = s_cache.meshes_wanted.begin();
        s_cache.meshes[first->first] = read_mesh(first->second);
        s_cache.meshes_wanted.erase(first);
    }
    for (const std::string& area : std::exchange(s_cache.models_wanted, {})) {
        const std::string file = area_file(area);
        (void)scene::find_model(file, "", false);  // reads the file; the name itself is not there
        std::vector<std::string>& names = s_cache.models[area];
        for (const scene::LoadedModel& m : scene::loaded_models())
            if (m.file == file) names.push_back(m.model->name);
        std::sort(names.begin(), names.end());
    }
}

void read_pieces() {
    State& s = state();
    s.pieces.clear();
    if (s.area.empty()) return;
    const std::optional<std::vector<std::uint8_t>> bytes = read_bytes(assets::host_file(area_file(s.area)));
    const auto index =
        bytes ? sh::devtools::read_area_index(*bytes) : Result<sh::devtools::AreaIndex>::fail("not read");
    if (!index) {
        SH_WARN("[MAPEDIT] %s: %s", area_file(s.area).c_str(), index.error().c_str());
        return;
    }
    std::map<std::string, int> seen;
    std::map<std::string, bool> in_cell;
    for (const sh::devtools::AreaInstance& at : index.value().instances) {
        const std::string name = at.cell + "/" + at.model;
        // A model many cells share stands in the area's common library, not in the cell's own.
        const auto known = in_cell.find(name);
        const bool own = known != in_cell.end()
                             ? known->second
                             : (in_cell[name] = scene::find_model(area_file(s.area), name, false) != nullptr);
        s.pieces.push_back({at, "game:" + name + "#" + std::to_string(seen[name]++), own});
    }
    SH_LOG("[MAPEDIT] %s: %zu pieces of the game's cells", area_file(s.area).c_str(), s.pieces.size());
}

Result<void> open_document() {
    State& s = state();
    s.on = false;
    if (s.mod_id.empty() || s.map.empty()) return Result<void>::ok();
    me::Document& d = s.docs[s.map];
    if (!d.is_open()) {
        if (Result<void> opened = d.open(s.mod_root, s.mod_id, s.map); !opened) {
            s.docs.erase(s.map);
            s.status = opened.error();
            SH_ERR("[MAPEDIT] %s", opened.error().c_str());
            return opened;
        }
        SH_LOG("[MAPEDIT] mod %s, map %s: %zu things", s.mod_id.c_str(), s.map.c_str(), d.items().size());
    }
    s.on = true;
    return Result<void>::ok();
}

}  // namespace

bool backs_shown(const std::string& key) {
    const State& s = state();
    return s.layers.back_faces == 2 || (s.layers.back_faces == 1 && !key.empty() && key == s.edit_key);
}

// --- shared with the editor's other files (map_editor_internal.h) ---

bool near_pointer(const Vec3& p, float pixels) {
    float x = 0, y = 0;
    if (!project(p, &x, &y)) return false;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    return std::hypot(mouse.x - x, mouse.y - y) <= pixels * ui_scale();
}

bool near_pointer_line(const Vec3& a, const Vec3& b, float pixels) {
    float ax = 0, ay = 0, bx = 0, by = 0;
    if (!project(a, &ax, &ay) || !project(b, &bx, &by)) return false;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const float dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy;
    const float t = l2 > 0.0f ? std::clamp(((mouse.x - ax) * dx + (mouse.y - ay) * dy) / l2, 0.0f, 1.0f) : 0.0f;
    return std::hypot(mouse.x - (ax + dx * t), mouse.y - (ay + dy * t)) <= pixels * ui_scale();
}

std::optional<me::Vec3> pointer_on_level(double y) {
    Vec3 o, dir;
    if (!pointer_ray(&o, &dir) || std::abs(dir.y) < 1e-6) return std::nullopt;
    const double t = (y - o.y) / dir.y;
    if (t <= 0.0) return std::nullopt;
    return me::Vec3{o.x + dir.x * t, y, o.z + dir.z * t};
}

// Where the pointer's ray meets the plane through `p` across the world's axis (0 x, 1 y, 2 z).
std::optional<me::Vec3> pointer_on_plane(const me::Vec3& p, int axis) {
    Vec3 o, dir;
    if (!pointer_ray(&o, &dir)) return std::nullopt;
    const me::Vec3 from = a3(o), along = a3(dir);
    const std::size_t k = static_cast<std::size_t>(axis);
    if (std::abs(along[k]) < 1e-6) return std::nullopt;
    const double t = (p[k] - from[k]) / along[k];
    if (t <= 0.0) return std::nullopt;
    return add(from, mul(along, t));
}

// The pointer's angle on the ring about the axis through `p`, degrees, growing the way rotation_of turns.
std::optional<double> pointer_on_ring(const me::Vec3& p, int axis) {
    const std::optional<me::Vec3> at = pointer_on_plane(p, axis);
    if (!at) return std::nullopt;
    const me::Vec3 v = sub(*at, p);
    const double angle = axis == 0   ? std::atan2(v[2], v[1])
                         : axis == 1 ? std::atan2(v[0], v[2])
                                     : std::atan2(v[1], v[0]);
    return angle * 180.0 / kPi;
}

// The angles (degrees about x, y, z) of a matrix rotation_of makes.
me::Vec3 angles_of(const Mat3& r) {
    const double sx = std::clamp(-r.m[1][2], -1.0, 1.0);
    const double deg = 180.0 / kPi;
    if (std::abs(sx) > 0.999999) return {std::asin(sx) * deg, std::atan2(-r.m[2][0], r.m[0][0]) * deg, 0.0};
    return {std::asin(sx) * deg, std::atan2(r.m[0][2], r.m[2][2]) * deg, std::atan2(r.m[1][0], r.m[1][1]) * deg};
}

// A placed model turned about a line through `pivot` along the world's x (0) or z (2).
Result<void> turn_about(me::Document& d, const std::string& key, int axis, const me::Vec3& pivot, double degrees) {
    const me::Item* it = d.find(key);
    if (it == nullptr || it->kind != me::Kind::Model) return Result<void>::fail("only a placed model tilts");
    const Mat3 by = rotation_of({axis == 0 ? degrees : 0.0, 0.0, axis == 2 ? degrees : 0.0});
    const Mat3 was = rotation_of(it->rotation);
    Mat3 now{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            now.m[i][j] = by.m[i][0] * was.m[0][j] + by.m[i][1] * was.m[1][j] + by.m[i][2] * was.m[2][j];
    me::Vec3 angles = angles_of(now);
    // Rounded: a turn there and back leaves the numbers as they were.
    for (double& a : angles) a = std::round(a * 10000.0) / 10000.0;
    const me::Vec3 place = add(pivot, turn(by, sub(it->position, pivot)));
    if (const Result<void> moved = d.set_position(key, place); !moved) return moved;
    return d.set_rotation(key, angles);
}

std::optional<double> pointer_on_axis(const me::Vec3& p, const me::Vec3& axis) {
    Vec3 o, dir;
    if (!pointer_ray(&o, &dir)) return std::nullopt;
    const me::Vec3 w = sub(p, a3(o)), dv = a3(dir);
    const double b = dot(axis, dv), dd = dot(axis, w), e = dot(dv, w), den = 1.0 - b * b;
    if (std::abs(den) < 1e-6) return std::nullopt;
    return (b * e - dd) / den;
}

double snap_length(double v) {
    const State& s = state();
    // Ctrl turns the snapping round for the drag.
    return s.snap != ImGui::GetIO().KeyCtrl ? me::snapped(v, s.step) : v;
}

double snap_angle(double v) {
    const State& s = state();
    return s.snap != ImGui::GetIO().KeyCtrl ? me::snapped(v, s.angle_step) : v;
}

bool item_frame(const std::string& key, Frame* frame) {
    const me::Item* it = doc() != nullptr ? doc()->find(key) : nullptr;
    if (it == nullptr || it->kind != me::Kind::Model) return false;
    const Mat3 r = rotation_of(it->rotation);
    frame->position = it->position;
    for (std::size_t i = 0; i < 9; ++i) frame->rotation[i] = r.m[i / 3][i % 3];
    return true;
}

me::Vec3 frame_turn(const Frame& f, const me::Vec3& v) {
    const auto& r = f.rotation;
    return {r[0] * v[0] + r[1] * v[1] + r[2] * v[2], r[3] * v[0] + r[4] * v[1] + r[5] * v[2],
            r[6] * v[0] + r[7] * v[1] + r[8] * v[2]};
}

me::Vec3 frame_turn_back(const Frame& f, const me::Vec3& v) {
    const auto& r = f.rotation;
    return {r[0] * v[0] + r[3] * v[1] + r[6] * v[2], r[1] * v[0] + r[4] * v[1] + r[7] * v[2],
            r[2] * v[0] + r[5] * v[1] + r[8] * v[2]};
}

me::Vec3 frame_to_world(const Frame& f, const me::Vec3& local) { return add(frame_turn(f, local), f.position); }
me::Vec3 frame_to_local(const Frame& f, const me::Vec3& world) { return frame_turn_back(f, sub(world, f.position)); }

Result<void> reopen_document() { return open_document(); }

void keep_camera_over_reload() {
    const Vec3 eye = camera_position();
    double yaw = 0, pitch = 0;
    camera_angles(&yaw, &pitch);
    s_ui.camera_after_reload = {eye.x, eye.y, eye.z, yaw, pitch};
}

bool* layer_switch(me::Kind kind) {
    Layers& l = state().layers;
    switch (kind) {
        case me::Kind::Model:
            return &l.models;
        case me::Kind::Floor:
        case me::Kind::Foliage:
            return &l.floors;
        case me::Kind::Wall:
            return &l.walls;
        case me::Kind::Camera:
            return &l.cameras;
        case me::Kind::Room:
            return &l.rooms;
        case me::Kind::Weather:
            return &l.weather_zones;
        default:
            return nullptr;
    }
}

// A placed model is drawn: its layer is shown, or it is selected (from the Scene list).
bool model_drawn(const me::Item& it) {
    const State& s = state();
    return s.layers.models || std::find(s.selection.begin(), s.selection.end(), it.key) != s.selection.end();
}

bool layer_shows(const me::Item& it) {
    const bool* shown = layer_switch(it.kind);
    return shown == nullptr || *shown;
}

void set_tool(Tool tool) {
    State& s = state();
    s.tool = tool;
    s.pending.clear();
    s.placing.reset();
}

namespace {

// --- where things are ---

void grow(Box& b, const me::Vec3& p) {
    if (!b.known) {
        b.lo = b.hi = p;
        b.known = true;
        return;
    }
    for (std::size_t k = 0; k < 3; ++k) {
        b.lo[k] = std::min(b.lo[k], p[k]);
        b.hi[k] = std::max(b.hi[k], p[k]);
    }
}

std::array<me::Vec3, 8> corners(const me::Vec3& lo, const me::Vec3& hi) {
    std::array<me::Vec3, 8> out;
    for (std::size_t i = 0; i < 8; ++i)
        out[i] = {(i & 1) ? hi[0] : lo[0], (i & 2) ? hi[1] : lo[1], (i & 4) ? hi[2] : lo[2]};
    return out;
}

bool model_placement(const std::string& key, Placement* place, me::ModelSource* source) {
    if (is_piece(key)) {
        const Piece* piece = find_piece(key);
        if (piece == nullptr) return false;
        *source = piece_source(*piece);
        *place = placement_of(piece->at.position, {0.0, piece->at.yaw, 0.0}, *source);
        return true;
    }
    const me::Item* it = doc() != nullptr ? doc()->find(key) : nullptr;
    if (it == nullptr || it->kind != me::Kind::Model) return false;
    *source = it->source;
    *place = placement_of(it->position, it->rotation, it->source);
    return true;
}

// The height the lines and the handles of a thing made of points are drawn at.
double level_of(const me::Item& it) {
    return it.kind == me::Kind::Floor ? it.y : it.kind == me::Kind::Wall ? it.top : 0.0;
}

me::Vec3 pivot_of(const std::vector<std::string>& keys) {
    // By the box of what is drawn (its middle, or the middle of its foot): a model's origin may lie away from it.
    if (const int mode = state().layers.handles_at; mode != 1) {
        Box all;
        for (const std::string& key : keys) {
            const Box b = world_box(key);
            if (!b.known) continue;
            for (std::size_t k = 0; k < 3; ++k) {
                all.lo[k] = all.known ? std::min(all.lo[k], b.lo[k]) : b.lo[k];
                all.hi[k] = all.known ? std::max(all.hi[k], b.hi[k]) : b.hi[k];
            }
            all.known = true;
        }
        // y grows downward: the foot is the largest.
        if (all.known)
            return {(all.lo[0] + all.hi[0]) * 0.5, mode == 2 ? all.hi[1] : (all.lo[1] + all.hi[1]) * 0.5,
                    (all.lo[2] + all.hi[2]) * 0.5};
    }
    me::Vec3 sum{};
    int count = 0;
    for (const std::string& key : keys) {
        if (const Piece* piece = is_piece(key) ? find_piece(key) : nullptr) {
            sum = add(sum, piece->at.position);
            ++count;
        } else if (const me::Item* it = doc() != nullptr ? doc()->find(key) : nullptr) {
            sum = add(sum, it->position);
            ++count;
        }
    }
    return count > 0 ? mul(sum, 1.0 / count) : sum;
}

std::vector<std::string> document_keys(const std::vector<std::string>& keys) {
    std::vector<std::string> out;
    for (const std::string& key : keys)
        if (!is_piece(key) && doc() != nullptr && doc()->find(key) != nullptr) out.push_back(key);
    return out;
}

// --- picking ---

// The nearest crossing of a ray with a mesh in its own space, as the ray's parameter; negative: none.
double ray_mesh(const scene::CellMesh& mesh, const me::Vec3& o, const me::Vec3& d) {
    double best = -1.0;
    for (const scene::CellRange& range : mesh.ranges) {
        for (std::uint32_t i = range.first; i + 2 < range.first + range.count && i + 2 < mesh.indices.size(); i += 3) {
            me::Vec3 p[3];
            for (std::size_t k = 0; k < 3; ++k) {
                const scene::CellVertex& v = mesh.vertices[mesh.indices[i + k]];
                p[k] = {v.x / kUnitsPerMetre, v.y / kUnitsPerMetre, v.z / kUnitsPerMetre};
            }
            const me::Vec3 e1 = sub(p[1], p[0]), e2 = sub(p[2], p[0]), h = cross(d, e2);
            const double det = dot(e1, h);
            if (std::abs(det) < 1e-12) continue;
            const me::Vec3 t = sub(o, p[0]);
            const double u = dot(t, h) / det;
            const me::Vec3 q = cross(t, e1);
            const double v = dot(d, q) / det, at = dot(e2, q) / det;
            if (u < 0.0 || v < 0.0 || u + v > 1.0 || at <= 0.0) continue;
            if (best < 0.0 || at < best) best = at;
        }
    }
    return best;
}

double ray_box(const me::Vec3& lo, const me::Vec3& hi, const me::Vec3& o, const me::Vec3& d) {
    double t0 = 0.0, t1 = 1e30;
    for (std::size_t k = 0; k < 3; ++k) {
        if (std::abs(d[k]) < 1e-12) {
            if (o[k] < lo[k] || o[k] > hi[k]) return -1.0;
            continue;
        }
        double a = (lo[k] - o[k]) / d[k], b = (hi[k] - o[k]) / d[k];
        if (a > b) std::swap(a, b);
        t0 = std::max(t0, a);
        t1 = std::min(t1, b);
        if (t0 > t1) return -1.0;
    }
    return t0;
}

// Metres along the ray to a placed model; negative: missed. A model not read yet answers by its default box.
double ray_model(const Placement& place, const me::ModelSource& source, const me::Vec3& o, const me::Vec3& d) {
    const MeshInfo* info = mesh_info(source);
    me::Vec3 lo = mul(turn_back(place.rotation, sub(o, place.position)), 1.0 / place.scale);
    me::Vec3 ld = mul(turn_back(place.rotation, d), 1.0 / place.scale);
    if (place.mirror) {
        lo[0] = -lo[0];
        ld[0] = -ld[0];
    }
    const MeshInfo fallback;
    const MeshInfo& m = info != nullptr ? *info : fallback;
    // A flat mesh has a box without thickness: the slab test takes a little more.
    const me::Vec3 pad{0.02, 0.02, 0.02};
    if (ray_box(sub(m.lo, pad), add(m.hi, pad), lo, ld) < 0.0) return -1.0;
    return m.model ? ray_mesh(m.model->mesh, lo, ld) : ray_box(m.lo, m.hi, lo, ld);
}

double ray_segment_wall(const me::Point& a, const me::Point& b, double top, const me::Vec3& o, const me::Vec3& d) {
    // The upright rectangle under the wall's line.
    const me::Vec3 p0{a[0], top, a[1]}, e1{b[0] - a[0], 0.0, b[1] - a[1]}, e2{0.0, kWallHeight, 0.0};
    const me::Vec3 n = cross(e1, e2);
    const double den = dot(n, d);
    if (std::abs(den) < 1e-9) return -1.0;
    const double t = dot(n, sub(p0, o)) / den;
    if (t <= 0.0) return -1.0;
    const me::Vec3 hit = sub(add(o, mul(d, t)), p0);
    const double u = dot(hit, e1) / std::max(dot(e1, e1), 1e-12), v = hit[1] / kWallHeight;
    return u >= 0.0 && u <= 1.0 && v >= 0.0 && v <= 1.0 ? t : -1.0;
}

double ray_item(const me::Item& it, const me::Vec3& o, const me::Vec3& d) {
    if (!layer_shows(it)) return -1.0;
    const auto sphere = [&o, &d](const me::Vec3& c, double r) {
        const double along = dot(sub(c, o), d);
        return along > 0.0 && length(sub(add(o, mul(d, along)), c)) <= r ? along : -1.0;
    };
    switch (it.kind) {
        case me::Kind::Model:
            return ray_model(placement_of(it.position, it.rotation, it.source), it.source, o, d);
        case me::Kind::Floor: {
            if (!it.outline.empty()) return ray_floor(it, o, d);
            // The plane y = it.y + sx (x - x0) + sz (z - z0) met by the ray.
            const double sx = it.slope[0], sz = it.slope[1];
            const double falls = d[1] - sx * d[0] - sz * d[2];
            if (std::abs(falls) < 1e-9) return -1.0;
            const double t = (it.y + sx * (o[0] - it.points[0][0]) + sz * (o[2] - it.points[0][1]) - o[1]) / falls;
            const me::Vec3 hit = add(o, mul(d, t));
            return t > 0.0 && hit[0] >= it.points[0][0] && hit[0] <= it.points[1][0] && hit[2] >= it.points[0][1] &&
                           hit[2] <= it.points[1][1]
                       ? t
                       : -1.0;
        }
        case me::Kind::Wall: {
            double best = -1.0;
            for (std::size_t i = 0; i + 1 < it.points.size(); ++i) {
                const double t = ray_segment_wall(it.points[i], it.points[i + 1], it.top, o, d);
                if (t > 0.0 && (best < 0.0 || t < best)) best = t;
            }
            return best;
        }
        case me::Kind::Foliage:
            // The crown of leaves round the point, not only the mark at it. Through its middle the leaves are meant,
            // whatever branch of the trunk's model stands inside; at its rim whatever else the ray meets there is.
            if (const double core = sphere(it.position, 0.9); core > 0.0) return std::max(0.01, core - 1.3);
            if (const double rim = sphere(it.position, 1.3); rim > 0.0) return rim + 1.3;
            return -1.0;
        case me::Kind::Camera:
            return it.has_place ? sphere(it.position, 0.4) : -1.0;
        case me::Kind::Event:
            return it.has_place ? sphere(it.position, 0.5) : -1.0;
        case me::Kind::Room:
        case me::Kind::Hidden:
        case me::Kind::Weather:
            return -1.0;
    }
    return -1.0;
}

std::string pick_key(const me::Vec3& o, const me::Vec3& d, bool with_game, bool models_only = false) {
    std::string best;
    double best_t = 1e30;
    if (doc() != nullptr)
        for (const me::Item& it : doc()->items()) {
            if (models_only && it.kind != me::Kind::Model) continue;
            const double t = ray_item(it, o, d);
            if (t > 0.0 && t < best_t) {
                best_t = t;
                best = it.key;
            }
        }
    if (with_game) {
        for (const Piece& piece : state().pieces) {
            if (length(sub(piece.at.position, o)) > kPieceReach) continue;
            const me::ModelSource source = piece_source(piece);
            // Read at once: a mesh still waiting in the cache's queue would let the first click go through it.
            (void)mesh_info_now(source);
            const double t = ray_model(placement_of(piece.at.position, {0.0, piece.at.yaw, 0.0}, source), source, o, d);
            if (t > 0.0 && t < best_t) {
                best_t = t;
                best = piece.key;
            }
        }
    }
    return best;
}

// --- the world drawer's side ---

void forget_drawn() {
    s_drawn.names.clear();
    s_drawn.records.clear();
}

// The document's models, drawn after the map's own objects of the frame.
void draw_models() {
    State& s = state();
    if (!active() || !s.on || doc() == nullptr || s.layers.saved_view) return;
    // A map load starts the item models and the draw records over: what is kept here is then stale.
    bool stale = s_drawn.map != s.map;
    for (const auto& [source, name] : s_drawn.names) stale = stale || sh::world::object_item_model(name) == nullptr;
    if (stale) forget_drawn();
    s_drawn.map = s.map;

    const me::Vec3 eye = a3(camera_position());
    const std::set<std::string> in_memory = draw_sessions();
    std::vector<const me::Item*> models;
    for (const me::Item& it : doc()->items())
        if (it.kind == me::Kind::Model && in_memory.count(it.key) == 0 && room_shows(it.position[0], it.position[2]) &&
            model_drawn(it))
            models.push_back(&it);
    if (models.size() > static_cast<std::size_t>(kDrawnModels)) {
        std::partial_sort(models.begin(), models.begin() + kDrawnModels, models.end(),
                          [&eye](const me::Item* a, const me::Item* b) {
                              return length(sub(a->position, eye)) < length(sub(b->position, eye));
                          });
        models.resize(static_cast<std::size_t>(kDrawnModels));
    }
    for (const me::Item* it : models) {
        const me::ModelSource& src = it->source;
        std::string name = src.plain;
        if (src.plain.empty()) {
            std::string area;
            if (src.file.empty()) {
                area = area_of(src.map);
                if (area.empty()) continue;  // not read yet
            }
            const std::string full = source_key(src) + "|" + std::to_string(src.scale) + (src.mirror ? "|m" : "");
            std::string& registered = s_drawn.names[full];
            if (registered.empty()) {
                // '~' and a number: no model of a map is named so, and neither is the mod's own name for the mesh.
                registered = "~M" + std::to_string(s_drawn.names.size());
                if (src.file.empty()) {
                    sh::world::object_item_model_set(registered,
                                                     {{}, src.scale, area, src.cell, src.model, src.mirror});
                } else {
                    sh::world::object_item_model_set(registered, {src.file, src.scale});
                }
            }
            name = registered;
        }
        Drawn::Record& record = s_drawn.records[it->key];
        if (record.record == nullptr || record.name != name) {
            record.record = gs::pickup_record_create(name.c_str());
            record.name = name;
        }
        gs::pickup_record_set_pose(
            record.record, {q12(it->position[0]), q12(it->position[1]), q12(it->position[2])},
            {sh::world::world_degrees_to_angle(it->rotation[0]), sh::world::world_degrees_to_angle(it->rotation[1]),
             sh::world::world_degrees_to_angle(it->rotation[2])});
        gs::pickup_record_draw(record.record);
    }
}

// The map's own copies of the document's models: hidden while the editor draws the document, back when it lets go.
void hide_map_copies(bool hide) {
    sh::world::WorldObjectRuntime& runtime = sh::world::world_object_runtime();
    std::set<std::string> now;
    // The saved view shows them instead of the document, wherever the player stands and whatever the story's flags.
    const bool saved = state().layers.saved_view;
    if (hide && doc() != nullptr) {
        // A model deleted from the document is still an object of the running map until the next save: it stays
        // hidden with the rest, or the deleted thing would stand there again.
        now = s_drawn.hidden;
        for (const me::Item& it : doc()->items())
            if (it.kind == me::Kind::Model) now.insert(it.id);
    }
    for (const std::string& name : s_drawn.hidden)
        if (now.count(name) == 0) (void)runtime.tool_set_visible(name, std::nullopt);
    for (const std::string& name : now) (void)runtime.tool_set_visible(name, saved);
    s_drawn.hidden = std::move(now);
}

// --- the view ---

me::Vec3 view_forward(double yaw_deg, double pitch_deg) {
    const double y = yaw_deg * kPi / 180.0, p = pitch_deg * kPi / 180.0;
    return {std::sin(y) * std::cos(p), std::sin(p), std::cos(y) * std::cos(p)};
}

void look_from(const me::Vec3& target, double yaw, double pitch, double distance) {
    const me::Vec3 eye = sub(target, mul(view_forward(yaw, pitch), distance));
    defer([eye, yaw, pitch] { place_camera(v3(eye), yaw, pitch); });
}

double radius_of(const std::vector<std::string>& keys) {
    Box all;
    for (const std::string& key : keys) {
        const Box b = world_box(key);
        if (!b.known) continue;
        grow(all, b.lo);
        grow(all, b.hi);
    }
    return all.known ? std::max(1.0, length(sub(all.hi, all.lo)) * 0.5) : 2.0;
}

me::Vec3 view_target() {
    const State& s = state();
    if (!s.selection.empty()) return pivot_of(s.selection);
    if (last_pick().hit) return a3(last_pick().point);
    double yaw = 0, pitch = 0;
    camera_angles(&yaw, &pitch);
    return add(a3(camera_position()), mul(view_forward(yaw, pitch), 8.0));
}

void apply_lens() {
    const State& s = state();
    const auto wanted = static_cast<std::int16_t>(std::lround(kGameProjection * s.lens));
    const bool long_lens = active() && s.lens != 1.0f;
    sh::devtools::set_free_camera_lens(long_lens ? wanted : 0);
    if (long_lens) {
        if (s_ui.projection_before == 0) s_ui.projection_before = sh::devtools::free_camera_game_distance();
    } else if (s_ui.projection_before != 0) {
        sh::camera::set_projection_distance(s_ui.projection_before);
        s_ui.projection_before = 0;
    }
}

// --- drawing over the picture ---

void rectangle(Draw3D& d, const me::Point& a, const me::Point& b, double y, const Color& color, float width) {
    const Vec3 p[4] = {{a[0], y, a[1]}, {b[0], y, a[1]}, {b[0], y, b[1]}, {a[0], y, b[1]}};
    for (int i = 0; i < 4; ++i) d.line(p[i], p[(i + 1) % 4], color, width);
}

Color faded(Color c, float k = 1.0f) {
    c.a *= state().layers.opacity * k;
    return c;
}

// The ground a wall stands on: the height of the mod's floor nearest to its middle. A wall's own record has only
// its top, and a wall drawn from there down to nothing reads as a slab hanging over the map.
double wall_foot(const me::Item& wall) {
    double best = 1e30, y = wall.top + kWallHeight;
    for (const me::Item& it : doc()->items()) {
        if (it.kind != me::Kind::Floor) continue;
        const double dx = std::max({it.points[0][0] - wall.position[0], 0.0, wall.position[0] - it.points[1][0]});
        const double dz = std::max({it.points[0][1] - wall.position[2], 0.0, wall.position[2] - it.points[1][1]});
        if (const double far = std::hypot(dx, dz); far < best && it.y > wall.top) {
            best = far;
            y = it.y;
        }
    }
    return y;
}

void draw_item(Draw3D& d, const me::Item& it, bool selected) {
    const Layers& layers = state().layers;
    const float width = selected ? 3.0f : 1.5f;
    if (!selected && !room_shows(it.position[0], it.position[2])) return;
    const Color chosen = selected_color();
    // What is selected is also tinted, the tint fading in and out with the outline.
    Color tint = kSelected;
    tint.a = 0.08f + 0.22f * (state().layers.pulse ? pulse() : 1.0f);
    const auto fill_rectangle = [&](const me::Point& a, const me::Point& b, double y) {
        if (selected) fill_polygon({{a[0], y, a[1]}, {b[0], y, a[1]}, {b[0], y, b[1]}, {a[0], y, b[1]}}, tint);
    };
    switch (it.kind) {
        case me::Kind::Model:
        case me::Kind::Hidden:
            break;
        case me::Kind::Floor: {
            if (!layers.floors && !selected) break;
            if (!it.outline.empty()) {
                draw_floor_outline(d, it, selected);
                break;
            }
            const Color color = selected ? chosen : faded(kFloorColor);
            // The surface a character stands on, a ramp with its corners at their heights.
            const std::array<double, 4> h = ramp_corners(it);
            const me::Point &a = it.points[0], &b = it.points[1];
            const std::vector<Vec3> quad{
                {a[0], h[0], a[1]}, {b[0], h[1], a[1]}, {b[0], h[2], b[1]}, {a[0], h[3], b[1]}};
            Color surface = selected ? tint : kFloorColor;
            if (!selected) surface.a = 0.10f * layers.opacity;
            fill_polygon(quad, surface);
            for (std::size_t i = 0; i < 4; ++i) d.line(quad[i], quad[(i + 1) % 4], color, width);
            d.line(quad[0], quad[2], faded(color, 0.5f), 1.0f);
            const Vec3 middle{(a[0] + b[0]) * 0.5, (h[0] + h[2]) * 0.5, (a[1] + b[1]) * 0.5};
            if (selected || length(sub(a3(middle), a3(camera_position()))) < 12.0) {
                char text[64];
                if (h[0] == h[1] && h[0] == h[3]) {
                    std::snprintf(text, sizeof(text), "y %.2f", it.y);
                } else {
                    std::snprintf(text, sizeof(text), "ramp %.2f .. %.2f", *std::max_element(h.begin(), h.end()),
                                  *std::min_element(h.begin(), h.end()));
                }
                d.label(middle, text, color);
            }
            if (it.ceiling && (layers.ceilings || selected))
                rectangle(d, it.points[0], it.points[1], *it.ceiling, selected ? chosen : faded(kCeilingColor), 1.0f);
            break;
        }
        case me::Kind::Wall: {
            if (!layers.walls && !selected) break;
            // A line on the ground and a low band over it; the selected wall alone stands to its true top.
            const double foot = wall_foot(it);
            const double band = selected ? it.top : std::max(it.top, foot - kWallBand);
            const Color color = selected ? chosen : faded(kWallColor);
            for (std::size_t i = 0; i < it.points.size(); ++i) {
                const Vec3 low{it.points[i][0], foot, it.points[i][1]};
                const Vec3 high{it.points[i][0], band, it.points[i][1]};
                d.line(low, high, faded(color, 0.6f), 1.0f);
                if (i + 1 < it.points.size()) {
                    const Vec3 next_low{it.points[i + 1][0], foot, it.points[i + 1][1]};
                    const Vec3 next_high{it.points[i + 1][0], band, it.points[i + 1][1]};
                    if (selected) fill_polygon({low, next_low, next_high, high}, tint);
                    d.line(low, next_low, color, width + 1.0f);
                    d.line(high, next_high, faded(color, 0.6f), 1.0f);
                }
            }
            break;
        }
        case me::Kind::Foliage:
            if (!layers.floors && !selected) break;
            d.cross(v3(it.position), 0.5, selected ? chosen : faded(kFloorColor), width);
            d.circle_xz(v3(it.position), 1.0, selected ? chosen : faded(kFloorColor), 16, 1.0f);
            break;
        case me::Kind::Camera:
            if (!layers.cameras && !selected) break;
            if (it.points.size() == 2) {
                fill_rectangle(it.points[0], it.points[1], 0.0);
                rectangle(d, it.points[0], it.points[1], 0.0, selected ? chosen : faded(kCameraColor), width);
            }
            if (it.has_place) {
                const Color color = selected ? chosen : faded(kCameraColor);
                d.cross(v3(it.position), 0.35, color, width);
                if (it.look_at) {
                    // The camera's look: a line to the point it keeps in the picture, with an arrow head.
                    const me::Vec3 way = sub(*it.look_at, it.position);
                    const double far = std::max(length(way), 1e-6);
                    const me::Vec3 unit = mul(way, 1.0 / far);
                    const me::Vec3 side = cross(unit, {0, 1, 0});
                    const me::Vec3 neck = add(it.position, mul(unit, std::max(far - 0.5, far * 0.5)));
                    d.line(v3(it.position), v3(*it.look_at), color, selected ? 2.0f : 1.0f);
                    d.line(v3(*it.look_at), v3(add(neck, mul(side, 0.2))), color, 1.5f);
                    d.line(v3(*it.look_at), v3(sub(neck, mul(side, 0.2))), color, 1.5f);
                }
            }
            break;
        case me::Kind::Room:
            if (!layers.rooms && !selected) break;
            draw_area_item(d, it, selected, faded(kRoomColor));
            break;
        case me::Kind::Weather:
            if (!layers.weather_zones && !selected) break;
            draw_weather_item(d, it, selected);
            break;
        case me::Kind::Event: {
            if (!it.has_place) break;
            const Color color = selected ? chosen : faded(kEventColor);
            const double y = last_pick().hit ? last_pick().point.y : 0.0;
            const Vec3 at{it.position[0], y, it.position[2]};
            if (it.points.size() == 2) {
                fill_rectangle(it.points[0], it.points[1], y);
                rectangle(d, it.points[0], it.points[1], y, color, width);
            }
            d.cross(at, 0.3, color, width);
            d.line(at, {at.x, at.y - 1.2, at.z}, color, width);
            if (!selected) d.label({at.x, at.y - 1.3, at.z}, it.id, color);
            break;
        }
    }
    if (selected) d.label(v3(it.position), it.id, kSelected);
}

void draw_model_box(Draw3D& d, const std::string& key, const Color& color, float width = 2.0f) {
    Placement place;
    me::ModelSource source;
    if (!model_placement(key, &place, &source)) return;
    const MeshInfo* info = mesh_info(source);
    const MeshInfo fallback;
    const MeshInfo& m = info != nullptr ? *info : fallback;
    const std::array<me::Vec3, 8> c = corners(m.lo, m.hi);
    for (std::size_t i = 0; i < 8; ++i)
        for (std::size_t bit : {std::size_t{1}, std::size_t{2}, std::size_t{4}})
            if ((i & bit) == 0) d.line(v3(to_world(place, c[i])), v3(to_world(place, c[i | bit])), color, width);
}

// The selected model's own surface, lightened in the beat of the pulse: its triangles drawn over the picture in a
// pale colour, so the texture under them brightens and dims.
void draw_model_surface(const std::string& key, int slot) {
    const Layers& layers = state().layers;
    if (layers.pulse_mode == 0) return;
    Placement place;
    me::ModelSource source;
    if (!model_placement(key, &place, &source)) return;
    const MeshInfo* info = mesh_info(source);
    if (info == nullptr || !info->model) return;
    const scene::CellMesh& mesh = info->model->mesh;
    std::size_t triangles = 0;
    for (const scene::CellRange& r : mesh.ranges) triangles += r.count / 3;
    if (triangles == 0 || triangles > 60000) return;
    std::vector<ImVec2> flat(mesh.vertices.size());
    std::vector<char> seen(mesh.vertices.size(), 0);
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        const scene::CellVertex& v = mesh.vertices[i];
        float x = 0, y = 0;
        seen[i] =
            project(v3(to_world(place, {v.x / kUnitsPerMetre, v.y / kUnitsPerMetre, v.z / kUnitsPerMetre})), &x, &y);
        flat[i] = ImVec2(x, y);
    }
    const ImU32 color = pulse_fill();
    const bool depth_tested = !layers.through_walls;
    // Cut at the very edge of what stands before the model, cell by cell: whole triangles left out by their middles
    // made teeth along a wall.
    if (depth_tested) {
        const std::shared_ptr<const WorldMesh> world = world_mesh(key);
        const std::uint64_t content =
            std::hash<std::string>{}(key) ^ (reinterpret_cast<std::uintptr_t>(world.get()) << 1);
        if (world != nullptr && fill_seen(slot, content, color, [&](auto& points, auto& triangles) {
                const me::Vec3 eye = a3(camera_position());
                points = world->points;
                for (const std::array<int, 3>& t : world->triangles) {
                    const me::Vec3& p = points[static_cast<std::size_t>(t[0])];
                    const me::Vec3 n = cross(sub(points[static_cast<std::size_t>(t[1])], p),
                                             sub(points[static_cast<std::size_t>(t[2])], p));
                    if ((dot(n, sub(eye, p)) > 0.0) != world->mirrored) triangles.push_back(t);
                }
            }))
            return;
    }
    ImDrawList* back = ImGui::GetBackgroundDrawList();
    for (const scene::CellRange& r : mesh.ranges) {
        for (std::uint32_t i = r.first; i + 2 < r.first + r.count; i += 3) {
            const std::uint32_t a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
            if (!seen[a] || !seen[b] || !seen[c]) continue;
            // One side only: a surface seen through its own back would be lightened twice.
            const float area =
                (flat[b].x - flat[a].x) * (flat[c].y - flat[a].y) - (flat[b].y - flat[a].y) * (flat[c].x - flat[a].x);
            if ((area > 0.0f) != place.mirror) continue;
            // Not through what stands before the model.
            if (depth_tested) {
                const scene::CellVertex &va = mesh.vertices[a], &vb = mesh.vertices[b], &vc = mesh.vertices[c];
                const me::Vec3 middle{(va.x + vb.x + vc.x) / (3.0 * kUnitsPerMetre),
                                      (va.y + vb.y + vc.y) / (3.0 * kUnitsPerMetre),
                                      (va.z + vb.z + vc.z) / (3.0 * kUnitsPerMetre)};
                if (point_hidden(v3(to_world(place, middle)))) continue;
            }
            back->AddTriangleFilled(flat[a], flat[b], flat[c], color);
        }
    }
}

void draw_grid(Draw3D& d, double y) {
    const State& s = state();
    const double cell = std::max(s.step, 0.25);
    const me::Vec3 eye = a3(camera_position());
    const double reach = std::clamp(std::abs(eye[1] - y) * 3.0 + 6.0, 6.0, 60.0);
    const int lines = std::min(40, static_cast<int>(reach / cell));
    const double cx = me::snapped(view_target()[0], cell), cz = me::snapped(view_target()[2], cell);
    const double half = lines * cell;
    const int major = std::max(1, s.layers.grid_major);
    constexpr int kParts = 8;
    // A line in parts, each fainter the farther it is from the middle of the grid: the grid ends without an edge.
    const auto faded_line = [&](bool along_x, double fixed, Color color, float width) {
        const double from_middle = std::abs(fixed - (along_x ? cz : cx)) / half;
        for (int part = 0; part < kParts; ++part) {
            const double t0 = -half + 2.0 * half * part / kParts, t1 = -half + 2.0 * half * (part + 1) / kParts;
            const double far = std::hypot(from_middle, std::abs((t0 + t1) * 0.5) / half);
            Color c = color;
            c.a *= static_cast<float>(std::clamp(1.15 - far * far, 0.0, 1.0));
            if (c.a < 0.012f) continue;
            if (along_x) {
                d.line({cx + t0, y, fixed}, {cx + t1, y, fixed}, c, width);
            } else {
                d.line({fixed, y, cz + t0}, {fixed, y, cz + t1}, c, width);
            }
        }
    };
    for (int i = -lines; i <= lines; ++i) {
        const double x = cx + i * cell, z = cz + i * cell;
        const long long nx = std::llround(x / cell), nz = std::llround(z / cell);
        // The world's own axes in their colours: the line x = 0 runs along z, the line z = 0 along x.
        if (nx == 0) {
            faded_line(false, x, {0.35f, 0.5f, 1.0f, 0.85f}, 2.0f);
        } else {
            faded_line(false, x, {1, 1, 1, nx % major == 0 ? 0.30f : 0.10f}, nx % major == 0 ? 1.6f : 1.0f);
        }
        if (nz == 0) {
            faded_line(true, z, {1.0f, 0.3f, 0.3f, 0.85f}, 2.0f);
        } else {
            faded_line(true, z, {1, 1, 1, nz % major == 0 ? 0.30f : 0.10f}, nz % major == 0 ? 1.6f : 1.0f);
        }
    }
}

// The height the grid stands at: by itself under the selection (its lowest point), else at the last point clicked;
// or where the Layers panel put it.
double grid_height() {
    const State& s = state();
    if (!s.layers.grid_follows) return s.layers.grid_y;
    bool known = false;
    double lowest = 0.0;
    for (const std::string& key : s.selection) {
        const Box box = world_box(key);
        if (!box.known) continue;
        lowest = known ? std::max(lowest, box.hi[1]) : box.hi[1];  // y grows downward
        known = true;
    }
    if (known) return lowest;
    if (!s.selection.empty()) return pivot_of(s.selection)[1];
    return last_pick().hit ? last_pick().point.y : s.layers.grid_y;
}

// The letters fly the camera while the look button is held (over the picture the UI does not see that button), and
// a letter still held when the button is let go belongs to the flight: no hotkey fires until all of them are up.
bool flying_keys() {
    static bool flew = false;
    const sh::devtools::ToolMode& mode = sh::devtools::tool_mode();
    const bool scripted = mode.scripted_frames > 0 && (mode.scripted_keys & sh::devtools::ToolMode::kScriptLook) != 0;
    if (mode.mouse_look || scripted || ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
        flew = true;
        return true;
    }
    if (!flew) return false;
    for (const ImGuiKey key : {ImGuiKey_W, ImGuiKey_A, ImGuiKey_S, ImGuiKey_D, ImGuiKey_Q, ImGuiKey_E})
        if (ImGui::IsKeyDown(key)) return true;
    flew = false;
    return false;
}

std::uint64_t s_depth_generation = 0;

bool fill_seen_here(int slot, std::uint64_t content, unsigned color,
                    const std::function<void(std::vector<me::Vec3>&, std::vector<std::array<int, 3>>&)>& build) {
    struct Kept {
        assets::Picture picture;
        std::uint64_t key = ~std::uint64_t{0};
        float rect[4] = {0, 0, 0, 0};
    };
    static std::array<Kept, 10> kept;
    if (slot < 0 || slot >= static_cast<int>(kept.size()) || state().layers.through_walls) return false;
    Kept& k = kept[static_cast<std::size_t>(slot)];
    const std::uint64_t key = content * 1099511628211ull + s_depth_generation;
    if (k.key != key || !k.picture.valid()) {
        std::vector<me::Vec3> points;
        std::vector<std::array<int, 3>> triangles;
        build(points, triangles);
        DepthCells cells;
        if (points.empty() || triangles.empty() ||
            !depth_cells(points.data()->data(), points.size(), triangles.data()->data(), triangles.size(), &cells))
            return false;
        std::vector<std::uint8_t> rgba(cells.seen.size() * 4, 255);
        for (std::size_t i = 0; i < cells.seen.size(); ++i) rgba[i * 4 + 3] = cells.seen[i];
        k.picture.set(cells.w, cells.h, rgba.data());
        std::copy(std::begin(cells.rect), std::end(cells.rect), std::begin(k.rect));
        k.key = key;
    }
    if (!k.picture.valid()) return false;
    ImGui::GetBackgroundDrawList()->AddImage(ImTextureRef(k.picture.id()), ImVec2(k.rect[0], k.rect[1]),
                                             ImVec2(k.rect[2], k.rect[3]), ImVec2(0, 0), ImVec2(1, 1), color);
    return true;
}

// The world's surfaces as the depth picture the overlays are hidden behind, drawn again when the view or the
// world changed.
void update_depth_picture() {
    const State& s = state();
    if (s.layers.through_walls) {
        depth_forget();
        return;
    }
    static std::array<double, 12> drawn_for{};
    static int age = 0;
    const me::Vec3 eye = a3(camera_position());
    double yaw = 0, pitch = 0;
    camera_angles(&yaw, &pitch);
    float x = 0, y = 0;
    (void)project(v3(add(eye, mul(view_forward(yaw, pitch), 10.0))), &x, &y);
    std::uint32_t meshes = 0;
    for (const auto& [file, session] : s.meshes) meshes += session.history.revision() * 31u + session.model_revision;
    const std::array<double, 12> now{
        eye[0],
        eye[1],
        eye[2],
        yaw,
        pitch,
        s.lens,
        x,
        y,
        static_cast<double>(doc() != nullptr ? doc()->revision() : 0),
        static_cast<double>(s.pieces.size()),
        static_cast<double>(meshes + static_cast<std::uint32_t>(s.layers.back_faces) * 7919u),
        static_cast<double>(ImGui::GetIO().DisplaySize.x)};
    // Models are read a few a frame: the picture is also drawn again now and then to take what has come.
    if (now == drawn_for && ++age < 45) return;
    drawn_for = now;
    age = 0;
    ++s_depth_generation;
    depth_clear();
    // Only the triangles that face the camera: the others are not drawn (a room is looked into through its near
    // walls), so they hide nothing.
    std::vector<std::array<int, 3>> facing;
    const auto take = [&facing, &eye](const std::string& key) {
        const bool backs = backs_shown(key);
        const std::shared_ptr<const WorldMesh> m = world_mesh(key);
        if (m == nullptr || m->triangles.empty()) return;
        facing.clear();
        for (const std::array<int, 3>& t : m->triangles) {
            const me::Vec3& a = m->points[static_cast<std::size_t>(t[0])];
            const me::Vec3 n = cross(sub(m->points[static_cast<std::size_t>(t[1])], a),
                                     sub(m->points[static_cast<std::size_t>(t[2])], a));
            if (backs || (dot(n, sub(eye, a)) > 0.0) != m->mirrored) facing.push_back(t);
        }
        if (!facing.empty())
            depth_add(m->points.data()->data(), m->points.size(), facing.data()->data(), facing.size());
    };
    if (doc() != nullptr)
        for (const me::Item& it : doc()->items())
            if (it.kind == me::Kind::Model && model_drawn(it)) take(it.key);
    for (const Piece& piece : s.pieces)
        if (length(sub(piece.at.position, eye)) <= kDepthReach) take(piece.key);
}

// The corner and edge handles of a thing made of two corners, and the points and segment middles of a wall.
struct Handle {
    me::Vec3 at{};
    bool edge = false;
    int index = 0;
};

std::vector<Handle> handles_of(const me::Item& it) {
    std::vector<Handle> out;
    const double y = level_of(it);
    if (it.kind == me::Kind::Wall) {
        for (std::size_t i = 0; i < it.points.size(); ++i) {
            out.push_back({{it.points[i][0], y, it.points[i][1]}, false, static_cast<int>(i)});
            if (i + 1 < it.points.size())
                out.push_back(
                    {{(it.points[i][0] + it.points[i + 1][0]) * 0.5, y, (it.points[i][1] + it.points[i + 1][1]) * 0.5},
                     true,
                     static_cast<int>(i)});
        }
    } else if (it.points.size() == 2 && it.outline.empty()) {
        const double x0 = it.points[0][0], z0 = it.points[0][1], x1 = it.points[1][0], z1 = it.points[1][1];
        const double xs[4] = {x0, x1, x1, x0}, zs[4] = {z0, z0, z1, z1};
        for (int i = 0; i < 4; ++i) out.push_back({{xs[i], y, zs[i]}, false, i});
        // Edges in the order: low z, high x, high z, low x.
        out.push_back({{(x0 + x1) * 0.5, y, z0}, true, 0});
        out.push_back({{x1, y, (z0 + z1) * 0.5}, true, 1});
        out.push_back({{(x0 + x1) * 0.5, y, z1}, true, 2});
        out.push_back({{x0, y, (z0 + z1) * 0.5}, true, 3});
    }
    return out;
}

void drag_points(const me::Item& it) {
    const std::optional<me::Vec3> at = pointer_on_level(level_of(it));
    if (!at || doc() == nullptr) return;
    std::vector<me::Point> points = s_drag.points;
    me::Point to{snap_length((*at)[0]), snap_length((*at)[2])};
    if (s_drag.kind == Drag::Point && geometry_snap_on()) {
        // A point of a floor or a wall goes to the corner or the edge under the pointer, of anything else.
        SnapSkip skip;
        skip.keys = {it.key};
        if (const std::optional<SnapHit> hit = snap_under_pointer(skip)) {
            to = {hit->point[0], hit->point[2]};
            s_drag.snapped = hit;
        }
    }
    const me::Point by{snap_length((*at)[0] - s_drag.start_hit[0]), snap_length((*at)[2] - s_drag.start_hit[2])};
    if (it.kind == me::Kind::Wall) {
        const auto i = static_cast<std::size_t>(s_drag.index);
        if (s_drag.kind == Drag::Point) {
            points[i] = to;
        } else {
            points[i] = {points[i][0] + by[0], points[i][1] + by[1]};
            points[i + 1] = {points[i + 1][0] + by[0], points[i + 1][1] + by[1]};
        }
    } else if (s_drag.kind == Drag::Point) {
        // Corner i of (x0 z0, x1 z0, x1 z1, x0 z1).
        points[s_drag.index == 1 || s_drag.index == 2 ? 1 : 0][0] = to[0];
        points[s_drag.index >= 2 ? 1 : 0][1] = to[1];
    } else {
        switch (s_drag.index) {
            case 0:
                points[0][1] = to[1];
                break;
            case 1:
                points[1][0] = to[0];
                break;
            case 2:
                points[1][1] = to[1];
                break;
            default:
                points[0][0] = to[0];
                break;
        }
    }
    doc()->begin(s_drag.kind == Drag::Point ? "move point" : "move edge", s_drag.gesture);
    // Walls that end where this wall's moved point stood are one chain with it: their points go along.
    std::vector<std::pair<std::string, std::vector<me::Point>>> chained;
    if (it.kind == me::Kind::Wall && points.size() == it.points.size()) {
        for (const me::Item& other : doc()->items()) {
            if (other.kind != me::Kind::Wall || other.key == it.key) continue;
            std::vector<me::Point> line = other.points;
            bool moved = false;
            for (me::Point& p : line)
                for (std::size_t i = 0; i < points.size(); ++i)
                    if (points[i] != it.points[i] &&
                        std::hypot(p[0] - it.points[i][0], p[1] - it.points[i][1]) < 1e-4) {
                        p = points[i];
                        moved = true;
                    }
            if (moved) chained.emplace_back(other.key, std::move(line));
        }
    }
    (void)doc()->set_points(it.key, points);
    for (const auto& [key, line] : chained) (void)doc()->set_points(key, line);
    doc()->commit();
}

void start_drag(Drag::Kind kind, const me::Vec3& pivot) {
    s_drag = Drag{};
    s_drag.kind = kind;
    s_drag.pivot = pivot;
    s_drag.gesture = ++s_gestures;
    s_drag.mouse = ImGui::GetIO().MousePos;
    s_handle_took_click = true;
}

// The handles of the selection: drawn, grabbed with the left button and dragged.
void selection_handles(Draw3D& d) {
    State& s = state();
    const std::vector<std::string> keys = document_keys(s.selection);
    const ImGuiIO& io = ImGui::GetIO();
    const bool click = ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.WantCaptureMouse && !io.KeyAlt;
    if (keys.empty() || doc() == nullptr) return;
    const me::Vec3 pivot = s_drag.kind >= Drag::Axis && s_drag.kind <= Drag::Scale ? s_drag.pivot : pivot_of(keys);
    const double reach = std::max(0.4, length(sub(pivot, a3(camera_position()))) * 0.16);
    const me::Vec3 axes[3] = {{1, 0, 0}, {0, -1, 0}, {0, 0, 1}};  // y is drawn upward

    // One thing of points: its corners, points and edges.
    if (keys.size() == 1) {
        if (const me::Item* it = doc()->find(keys[0]); it != nullptr && it->kind != me::Kind::Model) {
            for (const Handle& h : handles_of(*it)) {
                d.knob(v3(h.at), h.edge ? 5.0f : 7.0f, h.edge ? Color{1.0f, 0.6f, 0.1f, 1.0f} : Color{1, 1, 1, 1});
                if (click && s_drag.kind == Drag::None && near_pointer(v3(h.at), 10.0f)) {
                    start_drag(h.edge ? Drag::Edge : Drag::Point, h.at);
                    s_drag.key = it->key;
                    s_drag.index = h.index;
                    s_drag.points = it->points;
                    s_drag.start_hit = h.at;
                }
            }
        }
    }

    if (s.tool == Tool::Move) {
        for (int a = 0; a < 3; ++a) {
            const me::Vec3 end = add(pivot, mul(axes[a], reach));
            d.line(v3(pivot), v3(end), kAxis[a], 3.0f);
            d.knob(v3(end), 7.0f, kAxis[a]);
            // The ball at the end, or the shaft away from the knob of the middle.
            const me::Vec3 shaft = add(pivot, mul(axes[a], reach * 0.25));
            if (click && s_drag.kind == Drag::None &&
                (near_pointer(v3(end), 11.0f) ||
                 (!near_pointer(v3(pivot), 11.0f) && near_pointer_line(v3(shaft), v3(end), 6.0f)))) {
                start_drag(Drag::Axis, pivot);
                s_drag.axis = a;
                s_drag.start = pointer_on_axis(pivot, axes[a]).value_or(reach);
                s_drag.grab = nearest_on_screen(corner_points(keys), 1e9f);
            }
        }
        d.knob(v3(pivot), 8.0f, kSelected);
        if (click && s_drag.kind == Drag::None && near_pointer(v3(pivot), 11.0f)) {
            start_drag(Drag::Plane, pivot);
            s_drag.start_hit = pointer_on_level(pivot[1]).value_or(pivot);
            s_drag.grab = nearest_on_screen(corner_points(keys), 1e9f);
        } else if (click && s_drag.kind == Drag::None && geometry_snap_on()) {
            // A corner of the selection taken by itself: it is the one that goes to what the pointer finds.
            if (const std::optional<me::Vec3> corner = nearest_on_screen(corner_points(keys), 10.0f * ui_scale())) {
                start_drag(Drag::Plane, *corner);
                s_drag.start_hit = pointer_on_level((*corner)[1]).value_or(*corner);
                s_drag.grab = corner;
            }
        }
    } else if (s.tool == Tool::Rotate) {
        // A ring about each axis: the level one turns everything, the upright two turn the models.
        const Vec3 ring_u[3] = {{0, 1, 0}, {1, 0, 0}, {1, 0, 0}}, ring_v[3] = {{0, 0, 1}, {0, 0, 1}, {0, 1, 0}};
        int taken = -1;
        double best = 1e30, start = 0.0;
        for (const int axis : {1, 0, 2}) {
            const bool held = s_drag.kind == Drag::Ring && s_drag.axis == axis;
            if (s_drag.kind == Drag::Ring && !held) continue;
            d.ring(v3(pivot), ring_u[axis], ring_v[axis], reach, kAxis[axis], 48, held ? 4.5f : 3.0f);
            const std::optional<double> angle = pointer_on_ring(pivot, axis);
            const std::optional<me::Vec3> at = pointer_on_plane(pivot, axis);
            const double from = at ? length(sub(*at, pivot)) : 0.0;
            if (angle && from > reach * 0.85 && from < reach * 1.15 && std::abs(from - reach) < best) {
                best = std::abs(from - reach);
                taken = axis;
                start = *angle;
            }
        }
        if (click && s_drag.kind == Drag::None && taken >= 0) {
            start_drag(Drag::Ring, pivot);
            s_drag.axis = taken;
            s_drag.start = start;
        }
    } else if (s.tool == Tool::Scale) {
        const me::Vec3 end = add(pivot, mul(axes[0], reach));
        d.line(v3(pivot), v3(end), {1, 1, 1, 1}, 3.0f);
        d.knob(v3(end), 8.0f, {1, 1, 1, 1});
        if (click && s_drag.kind == Drag::None && near_pointer(v3(end), 11.0f)) {
            start_drag(Drag::Scale, pivot);
            s_drag.start = std::max(0.05, pointer_on_axis(pivot, axes[0]).value_or(reach));
        }
    }

    // Shift as a handle is taken: the things stay and a copy of them is what the drag carries.
    if (click && io.KeyShift && s_drag.kind >= Drag::Axis && s_drag.kind <= Drag::Scale && !s_drag.copied) {
        doc()->begin_group("duplicate and " + std::string(s_drag.kind == Drag::Ring    ? "rotate"
                                                          : s_drag.kind == Drag::Scale ? "scale"
                                                                                       : "move"));
        const Drag kept = s_drag;
        (void)duplicate_keys(keys, {0, 0, 0});
        s_drag = kept;
        s_drag.copied = true;
        s.status = "Shift: a copy is dragged, the original stays where it is (one step of the undo list)";
        return;
    }
    if (s_drag.kind == Drag::None || !ImGui::IsMouseDown(ImGuiMouseButton_Left)) return;
    me::Document& document = *doc();
    // What the pointer finds for the grabbed corner, marked; nothing: the grid's step is used.
    const auto found = [&]() -> std::optional<SnapHit> {
        if (!s_drag.grab || !geometry_snap_on()) return std::nullopt;
        SnapSkip skip;
        skip.keys = keys;
        const std::optional<SnapHit> hit = snap_under_pointer(skip);
        if (hit) draw_snap_marker(d, *hit);
        return hit;
    };
    switch (s_drag.kind) {
        case Drag::Axis: {
            const std::optional<double> t = pointer_on_axis(s_drag.pivot, axes[s_drag.axis]);
            if (!t) break;
            me::Vec3 total = mul(axes[s_drag.axis], snap_length(*t - s_drag.start));
            if (const std::optional<SnapHit> hit = found())
                total = mul(axes[s_drag.axis], dot(sub(hit->point, *s_drag.grab), axes[s_drag.axis]));
            const me::Vec3 step = sub(total, s_drag.applied);
            if (length(step) < 1e-9) break;
            document.begin("move", s_drag.gesture);
            for (const std::string& key : keys) (void)document.translate(key, step);
            document.commit();
            s_drag.applied = total;
            break;
        }
        case Drag::Plane: {
            const std::optional<me::Vec3> at = pointer_on_level(s_drag.pivot[1]);
            if (!at) break;
            me::Vec3 total{snap_length((*at)[0] - s_drag.start_hit[0]), 0.0,
                           snap_length((*at)[2] - s_drag.start_hit[2])};
            if (const std::optional<SnapHit> hit = found()) total = sub(hit->point, *s_drag.grab);
            const me::Vec3 step = sub(total, s_drag.applied);
            if (length(step) < 1e-9) break;
            document.begin("move", s_drag.gesture);
            for (const std::string& key : keys) (void)document.translate(key, step);
            document.commit();
            s_drag.applied = total;
            break;
        }
        case Drag::Ring: {
            const std::optional<double> now = pointer_on_ring(s_drag.pivot, s_drag.axis);
            if (!now) break;
            const double total = snap_angle(std::remainder(*now - s_drag.start, 360.0));
            const double step = total - s_drag.applied_turn;
            if (std::abs(step) < 1e-9) break;
            document.begin("rotate", s_drag.gesture);
            for (const std::string& key : keys) {
                if (s_drag.axis == 1) {
                    (void)document.rotate_y(key, s_drag.pivot[0], s_drag.pivot[2], step);
                } else {
                    (void)turn_about(document, key, s_drag.axis, s_drag.pivot, step);
                }
            }
            document.commit();
            s_drag.applied_turn = total;
            break;
        }
        case Drag::Scale: {
            const std::optional<double> t = pointer_on_axis(s_drag.pivot, axes[0]);
            if (!t || *t < 0.02) break;
            double total = *t / s_drag.start;
            if (s.snap != io.KeyCtrl) total = std::max(0.05, me::snapped(total, 0.05));
            const double step = total / s_drag.applied_factor;
            if (std::abs(step - 1.0) < 1e-9) break;
            document.begin("scale", s_drag.gesture);
            for (const std::string& key : keys) {
                const me::Item* it = document.find(key);
                const bool model = it != nullptr && it->kind == me::Kind::Model;
                const me::Vec3 from = model ? it->position : me::Vec3{};
                (void)document.scale(key, step, {s_drag.pivot[0], s_drag.pivot[2]});
                // A model sizes about its own origin: its place is put so that the handle's point stays still.
                if (model) (void)document.set_position(key, add(s_drag.pivot, mul(sub(from, s_drag.pivot), step)));
            }
            document.commit();
            s_drag.applied_factor = total;
            break;
        }
        case Drag::Point:
        case Drag::Edge:
            s_drag.snapped.reset();
            if (const me::Item* it = document.find(s_drag.key)) drag_points(*it);
            if (s_drag.snapped) draw_snap_marker(d, *s_drag.snapped);
            break;
        default:
            break;
    }
}

void select_in_rectangle(ImVec2 a, ImVec2 b, bool add_to) {
    State& s = state();
    const float x0 = std::min(a.x, b.x), x1 = std::max(a.x, b.x), y0 = std::min(a.y, b.y), y1 = std::max(a.y, b.y);
    if (s.element != Element::Object) {
        mesh_select_rectangle(x0, y0, x1, y1, add_to, ImGui::GetIO().KeyCtrl);
        return;
    }
    const auto inside = [&](const me::Vec3& p) {
        float x = 0, y = 0;
        return project(v3(p), &x, &y) && x >= x0 && x <= x1 && y >= y0 && y <= y1;
    };
    std::vector<std::string> keys = add_to ? s.selection : std::vector<std::string>{};
    const auto take = [&keys](const std::string& key) {
        if (std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(key);
    };
    if (doc() != nullptr)
        for (const me::Item& it : doc()->items())
            if (inside(it.position) && layer_shows(it)) take(it.key);
    // A rectangle that holds things of the mod means them; over the game's map alone it takes its pieces.
    if (s.pick_game && keys.size() == (add_to ? s.selection.size() : 0)) {
        const me::Vec3 eye = a3(camera_position());
        for (const Piece& piece : s.pieces)
            if (length(sub(piece.at.position, eye)) <= kPieceReach && inside(piece.at.position)) take(piece.key);
    }
    select(std::move(keys));
}

// Orbit (Alt and the left button) and the selection rectangle (a drag that began on nothing).
void pointer_drags() {
    State& s = state();
    const ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.WantCaptureMouse && s_drag.kind == Drag::None) {
        s_drag = Drag{};
        s_drag.mouse = io.MousePos;
        if (io.KeyAlt) {
            s_drag.kind = Drag::Orbit;
            s_drag.pivot = view_target();
            camera_angles(&s_drag.yaw, &s_drag.pitch);
            s_drag.distance = std::max(0.5, length(sub(s_drag.pivot, a3(camera_position()))));
        } else if (s.tool <= Tool::Scale) {
            s_drag.kind = Drag::Rect;
        }
    }
    if (s_drag.kind == Drag::Orbit && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const double yaw = s_drag.yaw + (io.MousePos.x - s_drag.mouse.x) * 0.3;
        const double pitch = std::clamp(s_drag.pitch + (io.MousePos.y - s_drag.mouse.y) * 0.3, -85.0, 85.0);
        look_from(s_drag.pivot, yaw, pitch, s_drag.distance);
    }
    const bool wide = std::hypot(io.MousePos.x - s_drag.mouse.x, io.MousePos.y - s_drag.mouse.y) > 6.0f * ui_scale();
    if (s_drag.kind == Drag::Rect && wide) {
        ImGui::GetBackgroundDrawList()->AddRect(s_drag.mouse, io.MousePos, IM_COL32(255, 230, 50, 255));
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) select_in_rectangle(s_drag.mouse, io.MousePos, io.KeyShift);
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (s_drag.copied && doc() != nullptr) doc()->end_group();
        s_drag = Drag{};
    }
    (void)s;
}

void select_all() {
    State& s = state();
    if (doc() == nullptr) return;
    std::vector<std::string> keys;
    for (const me::Item& it : doc()->items())
        if (it.kind != me::Kind::Hidden && room_shows(it.position[0], it.position[2]) && layer_shows(it))
            keys.push_back(it.key);
    select(std::move(keys));
    s.status = std::to_string(s.selection.size()) + " things selected";
}

void paste_clipboard() {
    if (face_clip_filled()) {
        paste_faces_named();
    } else if (!last_pick().hit) {
        (void)paste_at(std::nullopt);
    } else {
        (void)paste_at(a3(last_pick().point));
    }
}

// The editor's part of the menu bar's "Editor": what the keys do, each with its key, greyed when it has nothing to
// work on.
void draw_editor_menu() {
    State& s = state();
    if (!s.on || doc() == nullptr) return;
    const bool in_mesh = s.element != Element::Object && edit_session() != nullptr;
    bool any_dirty = meshes_dirty();
    for (const auto& [map, document] : s.docs) any_dirty = any_dirty || document.dirty();
    const bool mesh_undo_there = in_mesh && edit_session()->history.can_undo();
    const bool mesh_redo_there = in_mesh && edit_session()->history.can_redo();
    const bool some = !s.selection.empty(), own = !document_keys(s.selection).empty();
    const bool parts = in_mesh && (!s.faces.empty() || !s.points.empty() || !s.edges.empty());
    const bool pieces = std::any_of(s.selection.begin(), s.selection.end(), is_piece);
    const auto mesh_do = [&s](const char* name) {
        if (const Result<void> done = mesh_action(name); !done) s.status = done.error();
    };
    ImGui::Separator();
    if (ImGui::MenuItem("Save", "Ctrl+S", false, any_dirty)) defer([] { (void)save_all(true); });
    ImGui::Separator();
    const std::string undo = in_mesh && mesh_undo_there ? edit_session()->history.undo_label() : doc()->undo_label();
    const std::string redo = in_mesh && mesh_redo_there ? edit_session()->history.redo_label() : doc()->redo_label();
    if (ImGui::MenuItem(("Undo" + (undo.empty() ? std::string() : ": " + undo)).c_str(), "Ctrl+Z", false,
                        !undo.empty()))
        s.status = "undo: " + editor_undo(false);
    if (ImGui::MenuItem(("Redo" + (redo.empty() ? std::string() : ": " + redo)).c_str(), "Ctrl+Y / Ctrl+Shift+Z", false,
                        !redo.empty()))
        s.status = "redo: " + editor_undo(true);
    ImGui::Separator();
    if (ImGui::MenuItem("Cut", "Ctrl+X", false, in_mesh ? parts : own)) {
        if (in_mesh) {
            mesh_do("cut");
        } else {
            face_clip_clear();
            copy_keys(s.selection);
            (void)remove_keys(s.selection);
        }
    }
    if (ImGui::MenuItem("Copy", "Ctrl+C", false, in_mesh ? parts : some)) {
        if (in_mesh) {
            mesh_do("copy");
        } else {
            face_clip_clear();
            copy_keys(s.selection);
        }
    }
    if (ImGui::MenuItem("Paste at the clicked point", "Ctrl+V", false, !s.clipboard.empty() || face_clip_filled())) {
        if (in_mesh) {
            mesh_do("paste");
        } else {
            paste_clipboard();
        }
    }
    if (ImGui::MenuItem("Copy into the mod where it stands", nullptr, false, !in_mesh && pieces)) {
        (void)copy_into_mod(s.selection);
    }
    if (ImGui::MenuItem("Combine into one model", "Ctrl+J", false, !in_mesh && s.selection.size() > 1)) {
        join_named(s.selection);
    }
    if (ImGui::MenuItem("Make its own mesh (not shared with the copies)", nullptr, false, shares_mesh(s.selection))) {
        ask_unique(s.selection);
    }
    if (ImGui::MenuItem("Separate the selected faces into a new model", "P", false, in_mesh && !s.faces.empty())) {
        mesh_do("separate");
    }
    if (ImGui::MenuItem("Unused files of the mod...")) open_unused_window();
    if (ImGui::MenuItem("Show all rooms (off: only the room flown to)", nullptr, s.isolate_room == 0))
        show_all_rooms(s.isolate_room != 0);
    if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, in_mesh ? parts : own)) {
        if (in_mesh) {
            mesh_do("duplicate");
        } else {
            (void)duplicate_keys(s.selection, {s.step, 0.0, 0.0});
        }
    }
    if (ImGui::MenuItem("Delete", "Del", false, in_mesh ? parts : own)) {
        if (in_mesh) {
            mesh_do("delete");
        } else {
            (void)remove_keys(s.selection);
        }
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Select all", in_mesh ? "A" : "Ctrl+A")) {
        if (in_mesh) {
            mesh_do("select_all");
        } else {
            select_all();
        }
    }
    if (ImGui::MenuItem("Select nothing", "Esc", false, some || parts)) {
        if (in_mesh) {
            mesh_do("select_none");
        } else {
            select({});
        }
    }
    ImGui::Separator();
    if (ImGui::BeginMenu("Mirror", own)) {
        static bool at_point = false;
        ImGui::Checkbox("about the 3D cursor (off, or no cursor put: the middle of the selection)", &at_point);
        const std::optional<me::Vec3> about = at_point ? s.cursor : std::nullopt;
        if (ImGui::MenuItem("left - right (across x)", "M")) (void)mirror_keys(s.selection, 0, about);
        if (ImGui::MenuItem("front - back (across z)", "Shift+M")) (void)mirror_keys(s.selection, 2, about);
        if (ImGui::MenuItem("up - down (across y; models become editable meshes)", "Alt+M"))
            (void)mirror_keys(s.selection, 1, about);
        ImGui::EndMenu();
    }
}

void edit_keys() {
    State& s = state();
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) return;
    // Tab opens and closes a mesh here: ImGui's own walk through a panel's fields would take the keys away.
    ImGui::SetKeyOwner(ImGuiKey_Tab, ImGui::GetID("mapedit.tab"));
    if (ImGui::IsKeyPressed(ImGuiKey_F1)) s.help = !s.help;
    if (doc() == nullptr) return;
    // An open menu takes the keys: Esc closes it and nothing else.
    if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) return;
    if (flying_keys()) return;
    // A letter typed at a list that jumps by letters is the list's, not a tool's key.
    if (list_takes_letter() && !io.KeyCtrl && !io.KeyAlt) return;
    const bool in_mesh = s.element != Element::Object && edit_session() != nullptr;
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z)) {
        const bool again = io.KeyShift;
        const std::string label = editor_undo(again);
        s.status = (again ? "redo: " : "undo: ") + (label.empty() ? std::string("nothing") : label);
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y)) s.status = "redo: " + editor_undo(true);
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S)) defer([] { (void)save_all(true); });
    if (!io.KeyCtrl && !io.KeyAlt) {
        if (ImGui::IsKeyPressed(ImGuiKey_1)) set_tool(Tool::Select);
        if (ImGui::IsKeyPressed(ImGuiKey_2)) set_tool(Tool::Move);
        if (ImGui::IsKeyPressed(ImGuiKey_3)) set_tool(Tool::Rotate);
        if (ImGui::IsKeyPressed(ImGuiKey_4)) set_tool(Tool::Scale);
        if (ImGui::IsKeyPressed(ImGuiKey_G)) s.layers.grid = !s.layers.grid;
        if (ImGui::IsKeyPressed(ImGuiKey_Tab)) {
            // Tab: into the selected mesh and out of it.
            if (s.element != Element::Object) {
                leave_mesh();
            } else if (s.selection.empty()) {
                s.status = "select a model first: Tab then opens its points, edges and faces";
            } else {
                open_mesh_named(s.selection.back(), Element::Face);
            }
        }
    }
    mesh_keys();
    if (in_mesh) return;
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_J, false) && s.selection.size() > 1) {
        join_named(s.selection);
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false)) {
        // The last thing copied is what a paste puts down: things here, faces in an open mesh.
        if (!s.selection.empty()) face_clip_clear();
        copy_keys(s.selection);
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_X, false) && !s.selection.empty()) {
        face_clip_clear();
        copy_keys(s.selection);
        (void)remove_keys(s.selection);
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) paste_clipboard();
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D)) (void)duplicate_keys(s.selection, {s.step, 0.0, 0.0});
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false)) select_all();
    if (io.KeyAlt && !io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_M, false)) (void)mirror_keys(s.selection, 1);
    if (io.KeyCtrl || io.KeyAlt) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Delete)) (void)remove_keys(s.selection);
    if (ImGui::IsKeyPressed(ImGuiKey_F)) focus_on(s.selection);
    if (!list_holds_keys()) {
        if (ImGui::IsKeyPressed(ImGuiKey_PageDown)) step_room(1);
        if (ImGui::IsKeyPressed(ImGuiKey_PageUp)) step_room(-1);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_M)) (void)mirror_keys(s.selection, io.KeyShift ? 2 : 0);
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        if (knife_end()) {
        } else if (s.placing || !s.pending.empty() || s.tool >= Tool::Extrude) {
            set_tool(Tool::Move);
        } else {
            select({});
        }
    }
}

void draw_overlay(Draw3D& d) {
    State& s = state();
    s_handle_took_click = false;
    set_pick_marker(true);
    if (!s.on || doc() == nullptr) return;
    const auto is_selected = [&s](const std::string& key) {
        return std::find(s.selection.begin(), s.selection.end(), key) != s.selection.end();
    };
    update_depth_picture();
    // Behind the world's surfaces the lines are left out; what is selected may show through faintly.
    const int hidden = s.layers.through_walls ? 0 : 1, chosen = s.layers.through_walls ? 0 : s.layers.xray ? 2 : 1;
    set_depth_mode(hidden);
    if (s.layers.grid) draw_grid(d, grid_height());
    for (const me::Item& it : doc()->items()) {
        set_depth_mode(is_selected(it.key) ? chosen : hidden);
        draw_item(d, it, is_selected(it.key));
    }
    set_depth_mode(chosen);
    draw_seams(d);
    draw_ground_probe(d);
    draw_knife_floor(d);
    int surface_slot = 2;  // 0 and 1 are the mesh tools'
    for (const std::string& key : s.selection) {
        const bool piece = is_piece(key);
        if (key != s.edit_key) {
            draw_model_surface(key, surface_slot++);
            // The box is the thin outline, and all there is to see with the surface's pulse off.
            if (s.layers.bounds || s.layers.pulse_mode == 0) {
                Color color = piece ? kPieceColor : kSelected;
                color.a = s.layers.pulse_mode == 0 ? 0.45f + 0.55f * pulse() : 0.55f;
                draw_model_box(d, key, color, s.layers.pulse_mode == 0 ? 2.0f : 1.0f);
            }
        }
        if (const Piece* p = piece ? find_piece(key) : nullptr)
            d.label(v3(p->at.position), p->at.cell + "/" + p->at.model, kPieceColor);
    }
    if (s.placing) {
        const std::string what = s.placing->file.empty() ? s.placing->model : s.placing->file;
        ImGui::GetForegroundDrawList()->AddText(ImVec2(ImGui::GetIO().MousePos.x + 18, ImGui::GetIO().MousePos.y + 4),
                                                IM_COL32(255, 230, 50, 255), ("click to place " + what).c_str());
    }
    // The cross at every clicked point is in the way of the work here: the cursor is put on purpose instead.
    set_pick_marker(false);
    // The right button over the picture is the look button, which the UI does not see: let go at once, the view
    // not turned and not flown, it was a click. With Shift it puts the 3D cursor, else it opens the menu.
    {
        static bool looked = false;
        static double yaw0 = 0, pitch0 = 0, since = 0;
        static me::Vec3 eye0{};
        static int wait = 0;
        static bool with_shift = false;
        const sh::devtools::ToolMode& mode = sh::devtools::tool_mode();
        // A scripted look of a few frames stands for the button in the tests.
        const bool look = mode.mouse_look ||
                          (mode.scripted_frames > 0 && (mode.scripted_keys & sh::devtools::ToolMode::kScriptLook) != 0);
        double yaw = 0, pitch = 0;
        camera_angles(&yaw, &pitch);
        const me::Vec3 eye = a3(camera_position());
        if (look && !looked) {
            yaw0 = yaw, pitch0 = pitch, eye0 = eye, since = ImGui::GetTime();
        } else if (!look && looked) {
            const bool still = std::abs(yaw - yaw0) < 0.05 && std::abs(pitch - pitch0) < 0.05 &&
                               length(sub(eye, eye0)) < 0.01 && ImGui::GetTime() - since < 0.4;
            // The pointer is back in the UI's hands with the next frame.
            if (still) wait = 2, with_shift = ImGui::GetIO().KeyShift;
        }
        looked = look;
        if (wait > 0 && --wait == 0) {
            if (!with_shift && knife_end()) {
                // The right click ends the knife's line instead of opening the menu.
            } else if (!with_shift) {
                open_context_menu();
            } else if (Vec3 origin, dir, point; pointer_ray(&origin, &dir) && ray_surface(origin, dir, &point)) {
                s.cursor = a3(point);
                s.layers.show_cursor = true;
                s.status = "the 3D cursor is put here (View: show the 3D cursor)";
            } else {
                s.status = "the 3D cursor needs a surface under the pointer";
            }
        }
    }
    draw_context_menu();
    if (s.layers.show_cursor && s.cursor) d.cross(v3(*s.cursor), 0.25, {1.f, 0.85f, 0.1f, 1.f}, 2.0f);
    edit_keys();
    draw_toolbar();
    draw_status_bar();
    // The handles and the mesh being edited are drawn whole: they are what is worked on.
    set_depth_mode(0);
    draw_match_edge(d);
    // The mesh tools first: a handle of theirs under the pointer takes the click.
    bool taken = mesh_overlay(d);
    taken = floor_overlay(d) || taken;
    weather_overlay(d);
    taken = colgen_overlay(d) || taken;
    // The marks of the map and of the scripts show faintly through what hides them.
    set_depth_mode(s.layers.through_walls ? 0 : 2);
    taken = taken || marker_overlay(d);
    set_depth_mode(0);
    if (taken) s_handle_took_click = true;
    // A handle that took the click is the only thing the click means: the arrows under it do not start as well.
    if (s.element == Element::Object && s.tool <= Tool::Scale && !taken) selection_handles(d);
    if (!taken) pointer_drags();
    // The overlays of the other tools (the map's zones and triggers) are hidden behind the world as well.
    set_depth_mode(hidden);
    draw_name_window();
}

bool on_pick(const Pick& pick) {
    State& s = state();
    if (!s.on || doc() == nullptr || pick.button != 0) return false;
    const ImGuiIO& io = ImGui::GetIO();
    if (s_handle_took_click || io.KeyAlt) return true;
    if (match_edge_waiting()) return match_edge_pick();
    if (weather_pick(pick)) return true;
    if (floor_pick(pick)) return true;
    if (mesh_pick(pick)) return true;
    if (s.placing) {
        if (!pick.hit) return true;
        const me::Vec3 at{snap_length(pick.point.x), pick.point.y, snap_length(pick.point.z)};
        if (const auto added = doc()->add_model(*s.placing, at, {0, 0, 0})) {
            select({added.value()});
            s.status = "placed " + added.value();
        } else {
            s.status = added.error();
        }
        if (!io.KeyShift) s.placing.reset();
        return true;
    }
    // A mark of the map or of a script is a small target: a click near one means it, whatever stands behind.
    if (!io.KeyShift && marker_pick(pick)) return true;
    const std::string key = pick_key(a3(pick.ray_origin), a3(pick.ray_dir), s.pick_game);
    const bool adding = io.KeyShift || io.KeyCtrl;
    std::vector<std::string> keys = adding ? s.selection : std::vector<std::string>{};
    std::erase_if(keys, [](const std::string& k) { return is_marker(k); });
    if (!key.empty()) {
        const auto found = std::find(keys.begin(), keys.end(), key);
        const bool taken = found == keys.end();
        if (!taken) {
            keys.erase(found);
        } else {
            keys.push_back(key);
        }
        // A tree is its trunk and the leaves over it: both are taken.
        if (const me::Item* trunk = s.leaves_follow && taken ? doc()->find(key) : nullptr;
            trunk != nullptr && trunk->kind == me::Kind::Model) {
            const Box box = world_box(key);
            if (box.hi[0] - box.lo[0] < 3.0 && box.hi[2] - box.lo[2] < 3.0) {
                int leaves = 0;
                for (const me::Item& it : doc()->items()) {
                    if (it.kind != me::Kind::Foliage) continue;
                    if (std::hypot(it.position[0] - trunk->position[0], it.position[2] - trunk->position[2]) > 1.5)
                        continue;
                    if (std::find(keys.begin(), keys.end(), it.key) != keys.end()) continue;
                    keys.insert(keys.end() - 1, it.key);
                    ++leaves;
                }
                if (leaves > 0)
                    s.status =
                        "the trunk and its leaves (" + std::to_string(leaves) +
                        "): they move together; Map editor, \"leaves with their tree\" off takes the trunk alone";
            }
        }
        if (const Piece* piece = is_piece(key) ? find_piece(key) : nullptr)
            s.status = "the game's " + piece->at.cell + "/" + piece->at.model +
                       ": Ctrl+C then Ctrl+V at a clicked point copies it, Editor > Copy into the mod puts a copy "
                       "where it stands";
    } else if (const std::string under =
                   s.pick_game ? std::string() : pick_key(a3(pick.ray_origin), a3(pick.ray_dir), true);
               !under.empty()) {
        s.status = "the click is on the game's " + under.substr(5, under.find('#') - 5) +
                   ": switch on 'pieces can be selected' in Layers to take it";
    } else if (pick.hit) {
        s.status = "nothing that can be selected is under the click (the game's ground or a far piece: fly closer)";
    } else {
        s.status = "the click is on nothing";
    }
    // A double click on a model goes into its faces; where nothing of the mod is under the pointer it takes the
    // piece of the game's cells there (which a single click leaves alone unless pieces are switched on).
    if (!adding && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && s.tool <= Tool::Scale) {
        const std::string hit = !key.empty() ? key : pick_key(a3(pick.ray_origin), a3(pick.ray_dir), true);
        if (hit.empty()) return true;
        const std::string key = hit;
        select({key});
        open_mesh_named(key, Element::Face);
        return true;
    }
    select(std::move(keys));
    return true;
}

// --- panels ---

// The --mapeditor start puts the panels along the sides, the middle of the picture free: the scene and the models
// at the left, the editor's own panel at the right. Later they stay where the author drags them.
void arrange_window(int column, float from, float to) {
    if (remember_window()) return;
    if (s_ui.arrange <= 0) return;
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float gap = 8.0f * ui_scale(), top = ImGui::GetFrameHeight() + gap;
    const float bar = ImGui::GetFrameHeight() + 6.0f * ui_scale();  // the status line at the bottom
    const float y0 = top + (screen.y - top - gap - bar) * from, y1 = top + (screen.y - top - gap - bar) * to;
    if (column == 0) {
        ImGui::SetWindowPos(ImVec2(gap + toolbar_width(), y0));
        ImGui::SetWindowSize(ImVec2((state().compact ? 250.0f : 330.0f) * ui_scale(), y1 - y0 - gap));
    } else {
        ImGui::SetWindowPos(ImVec2(screen.x - ImGui::GetWindowWidth() - gap, y0));
    }
}

bool matches(const std::string& text, const char* filter) {
    if (filter[0] == '\0') return true;
    std::string a = text, b = filter;
    for (std::string* t : {&a, &b})
        std::transform(t->begin(), t->end(), t->begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return a.find(b) != std::string::npos;
}

void draw_backups() {
    State& s = state();
    if (!ImGui::CollapsingHeader("Backups")) {
        s_ui.backups_read = false;
        return;
    }
    if (!s_ui.backups_read) {
        s_ui.backups_read = true;
        defer([] { s_ui.backups = me::list_backups(state().mod_root); });
    }
    ImGui::SetNextItemWidth(80 * ui_scale());
    ImGui::InputInt("kept", &s.keep_backups);
    s.keep_backups = std::clamp(s.keep_backups, 1, 500);
    ImGui::TextDisabled("%s/%s/", s.mod_id.c_str(), std::string(me::kBackupFolder).c_str());
    if (s_ui.backups.empty()) ImGui::TextDisabled("none yet: a save keeps what it replaces");
    for (const me::Backup& b : s_ui.backups) {
        ImGui::PushID(b.name.c_str());
        if (ImGui::SmallButton("Restore")) {
            const std::string name = b.name;
            defer([name] { (void)restore_backup(name); });
        }
        ImGui::SameLine();
        ImGui::Text("%s  (%zu file%s)", b.name.c_str(), b.files.size(), b.files.size() == 1 ? "" : "s");
        if (ImGui::IsItemHovered()) {
            std::string all;
            for (const std::string& f : b.files) all += f + "\n";
            ImGui::SetTooltip("%s", all.c_str());
        }
        ImGui::PopID();
    }
}

void draw_main_panel() {
    State& s = state();
    arrange_window(1, 0.0f, 1.0f);
    // The mod.
    const std::string shown = s.mod_id.empty()               ? "choose a mod..."
                              : s.new_mod == NewMod::Planned ? s.mod_id + " (new: made by the first edit)"
                                                             : s.mod_id;
    ImGui::SetNextItemWidth(200 * ui_scale());
    if (ImGui::BeginCombo("mod", shown.c_str())) {
        for (const ModRow& row : mod_rows()) {
            const std::string label =
                row.id + "   \"" + row.name + "\"" + (row.has_map ? "   [this map]" : "") +
                (row.stories > 0 ? "   [" + std::to_string(row.stories) + " stor" + (row.stories == 1 ? "y]" : "ies]")
                                 : std::string()) +
                (row.on ? "" : "   (off: chosen, it is switched on for this run)");
            const std::string id = row.id;
            if (ImGui::Selectable(label.c_str(), id == s.mod_id)) defer([id] { (void)choose_mod(id); });
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", row.root.string().c_str());
        }
        if (ImGui::Selectable("a new mod...")) {
            defer([] { plan_new_mod(); });
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(130 * ui_scale());
    if (ImGui::BeginCombo("map", s.map.c_str())) {
        for (int i = 0; i < MapManifest_Count(); ++i) {
            const char* name = MapManifest_Name(i);
            if (name != nullptr && ImGui::Selectable(name, s.map == name)) warp_to_map(name);
        }
        ImGui::EndCombo();
    }
    if (!s.on) {
        ImGui::TextWrapped(
            "Choose the mod to edit. Its files of this map are read from the mod's folder; nothing is "
            "written until you save.");
        if (!s.status.empty()) ImGui::TextWrapped("%s", s.status.c_str());
        return;
    }
    me::Document& d = *doc();
    bool any_dirty = false;
    for (const auto& [map, document] : s.docs) any_dirty = any_dirty || document.dirty();
    any_dirty = any_dirty || meshes_dirty();
    if (ImGui::Button(any_dirty ? "Save *" : "Save")) defer([] { (void)save_all(true); });
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Writes the mod's files (a backup first) and reads them into the running map. Ctrl+S");
    ImGui::SameLine();
    if (ImGui::Button("Unused files...")) open_unused_window();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "Model files of the mod that nothing names any more: listed, shown, and moved to the\n"
            "backups (never deleted).");
    ImGui::SameLine();
    if (ImGui::Button("Reload")) {
        defer([] {
            state().docs.clear();
            leave_mesh();
            forget_meshes();
            (void)open_document();
            state().status = "read the mod's files again";
        });
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Drops the unsaved edits and reads the mod's files again.");
    ImGui::SameLine();
    const bool in_mesh = s.element != Element::Object && edit_session() != nullptr;
    ImGui::BeginDisabled(in_mesh ? !edit_session()->history.can_undo() : !d.can_undo());
    if (ImGui::Button("Undo")) s.status = "undo: " + editor_undo(false);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(in_mesh ? !edit_session()->history.can_redo() : !d.can_redo());
    if (ImGui::Button("Redo")) s.status = "redo: " + editor_undo(true);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Play from here")) play_from(last_pick().hit ? a3(last_pick().point) : a3(camera_position()));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "Saves, puts the player on the last picked point (or under the camera) and lets the game run.\n"
            "F2 comes back to the editor.");

    ImGui::SameLine();
    if (ImGui::Button("?")) s.help = !s.help;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The tools, the keys and what the colours mean (F1)");

    draw_mod_rename();
    draw_save_target();
    draw_story_rows();
    if (ImGui::Checkbox("compact", &s.compact)) {
        save_editor_settings();
        s_ui.arrange = 6;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "Folds this panel's sections and narrows the lists, so the picture stays free on a small\n"
            "screen or a large interface scale. The windows stay where you drag them, between runs too.");
    ImGui::SameLine();
    if (ImGui::SmallButton("windows to their places")) {
        forget_windows();
        s_ui.arrange = 6;
    }
    const Pick& pick = last_pick();
    // Compact: each section is a header, shut until asked for.
    const auto section = [&s](const char* title) {
        if (s.compact) return ImGui::CollapsingHeader(title);
        ImGui::SeparatorText(title);
        return true;
    };

    if (section("Snapping")) {
        draw_snap_rows();
        ImGui::SetNextItemWidth(90 * ui_scale());
        ImGui::InputDouble("step, m", &s.step, 0.0, 0.0, "%.4f");
        s.step = std::clamp(s.step, 0.001, 40.0);
        ImGui::SameLine();
        ImGui::TextDisabled("= %d Q12", me::to_q12(s.step));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(60 * ui_scale());
        ImGui::InputDouble("deg", &s.angle_step, 0.0, 0.0, "%.1f");
        s.angle_step = std::clamp(s.angle_step, 0.1, 180.0);
        for (const double preset : {0.0625, 0.25, 0.5, 1.0, 4.0}) {
            char label[32];
            std::snprintf(label, sizeof(label), "%g", preset);
            if (ImGui::SmallButton(label)) s.step = preset;
            ImGui::SameLine();
        }
        ImGui::TextDisabled("Ctrl turns the grid's snapping round, V the geometry's");
    }

    if (section("View")) {
        for (const char* view : {"top", "front", "side", "free"}) {
            if (ImGui::Button(view)) set_view(view);
            ImGui::SameLine();
        }
        if (ImGui::Button("focus (F)")) focus_on(s.selection);
        ImGui::SetNextItemWidth(140 * ui_scale());
        ImGui::SliderFloat("lens", &s.lens, 1.0f, 16.0f, "x%.1f", ImGuiSliderFlags_Logarithmic);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(
                "A longer lens flattens the perspective: at x8 and more an axis view reads as a drawing.");
        draw_pulse_options();
    }

    if (section("Point")) {
        if (pick.hit) {
            const me::Vec3 p = a3(pick.point);
            ImGui::Text("%.4f  %.4f  %.4f m", p[0], p[1], p[2]);
            ImGui::Text("%d  %d  %d  (Q12)", me::to_q12(p[0]), me::to_q12(p[1]), me::to_q12(p[2]));
            if (ImGui::SmallButton("copy { x, y, z }")) copy_to_clipboard(me::point_lua(p));
            ImGui::SameLine();
            if (ImGui::SmallButton("copy [x, y, z]")) copy_to_clipboard(me::point_json(p));
        } else {
            ImGui::TextDisabled("click the world: the point is shown here in metres and Q12");
        }
        const me::Vec3 eye = a3(camera_position());
        ImGui::TextDisabled("camera %.2f %.2f %.2f", eye[0], eye[1], eye[2]);
        ImGui::SameLine();
        if (ImGui::SmallButton("copy##camera")) copy_to_clipboard(me::point_lua(eye));

        ImGui::BeginDisabled(s.clipboard.empty() || !pick.hit);
        if (ImGui::Button("paste (Ctrl+V)")) (void)paste_at(a3(pick.point));
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("clipboard: %zu thing%s", s.clipboard.size(), s.clipboard.size() == 1 ? "" : "s");
        ImGui::BeginDisabled(!pick.hit);
        ImGui::Checkbox("ground probe", &s.ground_probe);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(
                "Round the pointer: a dot every 25 cm at the height a character would stand at (the\n"
                "unsaved floors count), red crosses where there is no ground, and the height in metres.");
        ImGui::SameLine();
        ImGui::Checkbox("leaves with their tree", &s.leaves_follow);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(
                "A click on a tree's trunk selects the leaves over it too (the mod's foliage within\n"
                "1.5 m of the trunk), so they are moved, copied and deleted together.");
        if (ImGui::Button("foliage glow at the point")) {
            const auto added = doc()->add_foliage(a3(pick.point), 0);
            if (added) select({added.value()});
            s.status = added ? "added " + added.value() : added.error();
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip(
                "the glow of a tree or a bush under the flashlight; its kind is a number in the Scene panel");
    }
    if (section("Add at the point")) {
        ImGui::BeginDisabled(!pick.hit);
        const auto added_thing = [&s](const Result<std::string>& added) {
            if (added) select({added.value()});
            s.status = added ? "added " + added.value() : added.error();
        };
        const me::Point at{pick.point.x, pick.point.z};
        if (ImGui::Button("camera zone"))
            added_thing(doc()->add_camera({at[0] - 4, at[1] - 4}, {at[0] + 4, at[1] + 4}, false, {}, {}));
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("a follow camera zone of the mod, 8 m square: drag its corners");
        ImGui::SameLine();
        if (ImGui::Button("fixed camera")) {
            const me::Vec3 eye = a3(camera_position());
            added_thing(doc()->add_camera({at[0] - 3, at[1] - 3}, {at[0] + 3, at[1] + 3}, true, eye, a3(pick.point)));
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip(
                "a camera standing where the view is now, keeping the clicked point in the picture,\n"
                "on while the character is within 3 m of the point (drag the zone's corners)");
        if (ImGui::Button("room")) ask_room_area(at);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip(
                "a rectangle of the map that counts as a room, 10 m square round the point: its sounds and\n"
                "footsteps hold in it. A window asks its name and its room; drag its corners afterwards.");
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("weather zone")) arm_weather_zone();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(
                "a box where the mod keeps the snow and the rain out, or lets them fall: click its two\n"
                "opposite corners on the map, then name it. Windows and doors are its openings.");
        ImGui::BeginDisabled(!pick.hit);
        ImGui::SameLine();
        if (ImGui::Button("event")) added_thing(doc()->add_event(at, 1.0));
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip(
                "an event of the mod's own: a box 2 m square answering the action button. A script answers\n"
                "it on the hook map.event by its id; its other keys are edited in mod_events.json.");
        ImGui::EndDisabled();
    }

    if (!s.compact || ImGui::CollapsingHeader("Backups")) draw_backups();
    if (const std::string server = automation_status(); !server.empty()) ImGui::TextDisabled("%s", server.c_str());
    if (!s.status.empty()) ImGui::TextWrapped("%s", s.status.c_str());
}

void draw_properties() {
    State& s = state();
    me::Document& d = *doc();
    if (s.selection.empty()) {
        ImGui::TextDisabled("nothing selected");
        return;
    }
    const std::string key = s.selection.back();
    if (is_marker(key)) {
        draw_marker_properties(key);
        ImGui::TextDisabled("F flies to it");
        return;
    }
    if (const Piece* piece = is_piece(key) ? find_piece(key) : nullptr) {
        ImGui::Text("%s  (the game's, read only)", (piece->at.cell + "/" + piece->at.model).c_str());
        ImGui::Text("at %.3f %.3f %.3f, turned %.1f", piece->at.position[0], piece->at.position[1],
                    piece->at.position[2], piece->at.yaw);
        if (!piece->at.upright) ImGui::TextDisabled("the cell leans or sizes it: a copy stands upright at size 1");
        if (ImGui::Button("copy (Ctrl+C)")) copy_keys(s.selection);
        ImGui::SameLine();
        if (ImGui::Button("copy into the mod here")) {
            defer([keys = s.selection] { (void)copy_into_mod(keys); });
        }
        ImGui::SeparatorText("Edit this piece of the game");
        ImGui::TextWrapped(
            "The game's cells are read only: make a copy the mod owns and take the original out of "
            "the picture. Its collision stays the game's.");
        if (ImGui::Button("make an editable copy and hide the original")) {
            with_mesh_name("The copy is an editable mesh of the mod. Its name:", suggest_mesh_name(key), [key] {
                State& st = state();
                doc()->begin("replace " + key.substr(5));
                const Result<std::string> made = mesh_from_model(key);
                const Result<void> hidden = made ? hide_piece(key) : Result<void>::fail(made.error());
                doc()->commit();
                if (made) select({made.value()});
                st.status = !made     ? made.error()
                            : !hidden ? hidden.error()
                                      : "an editable copy stands in the piece's place; the original goes from the "
                                        "picture after the next save";
            });
        }
        if (ImGui::Button("hide the original only")) {
            if (const Result<void> hidden = hide_piece(key); !hidden) s.status = hidden.error();
        }
        return;
    }
    const me::Item* found = d.find(key);
    if (found == nullptr) return;
    const me::Item it = *found;  // the edits below remake the list
    ImGui::Text("%s", it.key.c_str());
    if (s.selection.size() == 1 && it.kind == me::Kind::Model) draw_name_rows(it.key);
    if (s.selection.size() > 1)
        ImGui::TextDisabled("and %zu more: the handles move them together", s.selection.size() - 1);
    if (s.selection.size() > 1 && it.kind == me::Kind::Model) {
        if (ImGui::Button("combine into one model (Ctrl+J)")) {
            join_named(s.selection);
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(
                "The first selected model takes the faces of the others in, where they stand; the others\n"
                "are removed. Models that are not editable meshes yet are made so first.");
    }
    // A drag of a field is one step of the undo list: its gesture is the field being held.
    // Each hold is its own: a field keeps its id from thing to thing, and the next thing's edit in the same field
    // must not join the step before it (one undo then took back every such edit at once).
    static ImGuiID held_before = 0;
    static int holds = 0;
    if (const ImGuiID held = ImGui::GetActiveID(); held != held_before) {
        held_before = held;
        ++holds;
    }
    const auto gesture = [] { return (holds & 0x3FFFFFFF) | 0x40000000; };
    double position[3] = {it.position[0], it.position[1], it.position[2]};
    if (ImGui::DragScalarN("position", ImGuiDataType_Double, position, 3, static_cast<float>(s.step * 0.2), nullptr,
                           nullptr, "%.4f")) {
        d.begin("move", gesture());
        (void)d.set_position(it.key, {position[0], position[1], position[2]});
        d.commit();
    }
    ImGui::TextDisabled("Q12  %d  %d  %d", me::to_q12(it.position[0]), me::to_q12(it.position[1]),
                        me::to_q12(it.position[2]));
    ImGui::SameLine();
    if (ImGui::SmallButton("copy##position")) copy_to_clipboard(me::point_lua(it.position));
    if (it.kind == me::Kind::Model) {
        if (ImGui::Button("collision from the model...")) defer([] { colgen_open(); });
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(
                "Finds floors, stairs, walls and columns on the faces of the selected models and shows them:\n"
                "you tick what becomes collision (the Collision panel).");
        double rotation[3] = {it.rotation[0], it.rotation[1], it.rotation[2]};
        if (ImGui::DragScalarN("rotation", ImGuiDataType_Double, rotation, 3, 0.5f, nullptr, nullptr, "%.2f")) {
            d.begin("rotate", gesture());
            (void)d.set_rotation(it.key, {rotation[0], rotation[1], rotation[2]});
            d.commit();
        }
        for (const double turn : {-90.0, 90.0}) {
            char label[16];
            std::snprintf(label, sizeof(label), "y %+g", turn);
            if (ImGui::SmallButton(label)) (void)d.rotate_y(it.key, it.position[0], it.position[2], turn);
            ImGui::SameLine();
        }
        ImGui::NewLine();
        if (it.source.plain.empty()) {
            double scale = it.source.scale;
            if (ImGui::DragScalar("scale", ImGuiDataType_Double, &scale, 0.01f, nullptr, nullptr, "%.3f") &&
                scale > 0.01) {
                d.begin("scale", gesture());
                (void)d.set_scale(it.key, scale);
                d.commit();
            }
        }
        if (!it.source.map.empty()) {
            bool mirror = it.source.mirror;
            if (ImGui::Checkbox("mirror", &mirror)) (void)d.mirror_x(it.key, it.position[0]);
            ImGui::Text("model %s of %s%s%s", it.source.model.c_str(), it.source.map.c_str(),
                        it.source.cell.empty() ? "" : ", cell ", it.source.cell.c_str());
        } else if (!it.source.file.empty()) {
            ImGui::Text("the mod's model %s", it.source.file.c_str());
            if (s.selection.size() == 1) draw_mesh_users_rows(it.key);
        } else {
            ImGui::Text("model %s of this map", it.source.plain.c_str());
        }
    } else {
        const auto number = [&](const char* label, const char* field, double value, float speed) {
            if (ImGui::DragScalar(label, ImGuiDataType_Double, &value, speed, nullptr, nullptr, "%.4f")) {
                d.begin("set", gesture());
                (void)d.set_number(it.key, field, value);
                d.commit();
            }
        };
        if (it.kind == me::Kind::Floor && !it.outline.empty()) {
            ImGui::TextWrapped(
                "a floor of %zu corners: its corners, heights, edges and material are in the Collision panel",
                it.outline.size());
            if (ImGui::Button("open the Collision panel")) show_panel("mapedit.collision");
        } else if (it.kind == me::Kind::Floor) {
            number("height (y, down is +)", "y", it.y, 0.01f);
            number("ground material", "ground", it.number, 0.05f);
            draw_ramp_rows(it);
        } else if (it.kind == me::Kind::Wall) {
            number("top (y, down is +)", "top", it.top, 0.01f);
        } else if (it.kind == me::Kind::Foliage) {
            number("kind (0 tree, 1 bush)", "kind", it.number, 0.02f);
        } else if (it.kind == me::Kind::Room || it.kind == me::Kind::Weather) {
            area_rows(it);
        } else if (it.kind == me::Kind::Camera) {
            ImGui::Text("a %s camera zone", it.detail.c_str());
            if (it.has_place) {
                const auto triple_row = [&](const char* label, const char* field, me::Vec3 v) {
                    if (ImGui::DragScalarN(label, ImGuiDataType_Double, v.data(), 3, static_cast<float>(s.step * 0.2),
                                           nullptr, nullptr, "%.3f")) {
                        d.begin("set", gesture());
                        (void)d.set_triple(it.key, field, v);
                        d.commit();
                    }
                };
                triple_row("stands at", "position", it.position);
                if (it.look_at) triple_row("looks at", "look_at", *it.look_at);
                if (ImGui::Button("look through it")) (void)look_through(it.key);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip(
                        "Puts the view where the camera stands, looking where it looks.\n"
                        "The game's lens is the view button \"free\".");
                ImGui::SameLine();
                if (ImGui::Button("stand it at the view")) {
                    const me::Vec3 eye = a3(camera_position());
                    double yaw = 0, pitch = 0;
                    camera_angles(&yaw, &pitch);
                    const me::Vec3 ahead = view_forward(yaw, pitch);
                    d.begin("camera from the view");
                    (void)d.set_triple(it.key, "position", eye);
                    (void)d.set_triple(it.key, "look_at", add(eye, mul(ahead, 6.0)));
                    d.commit();
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip(
                        "Fly to the picture you want, then press: the camera stands where the view is\n"
                        "and keeps the point 6 m ahead in the picture.");
            }
        } else if (it.kind == me::Kind::Hidden) {
            ImGui::TextWrapped(
                "%s of the game's cells is not drawn (after a save). Delete this entry to show it again.",
                it.detail.c_str());
        } else if (it.kind == me::Kind::Event) {
            ImGui::TextWrapped("an event of the mod (%s)%s", it.detail.c_str(),
                               it.has_place ? "" : ": it stands at a point of the map and is not moved here");
            if (!it.has_place) ImGui::Text("map point %d", it.number);
        }
        for (std::size_t i = 0; i < it.points.size() && it.outline.empty(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            double p[2] = {it.points[i][0], it.points[i][1]};
            ImGui::SetNextItemWidth(170 * ui_scale());
            if (ImGui::DragScalarN("##point", ImGuiDataType_Double, p, 2, static_cast<float>(s.step * 0.2), nullptr,
                                   nullptr, "%.4f")) {
                d.begin("move point", gesture());
                (void)d.set_point(it.key, static_cast<int>(i), {p[0], p[1]});
                d.commit();
            }
            if (it.kind == me::Kind::Wall) {
                ImGui::SameLine();
                if (ImGui::SmallButton("+")) {
                    const me::Point next = i + 1 < it.points.size() ? it.points[i + 1] : me::Point{p[0] + 1.0, p[1]};
                    (void)d.insert_point(it.key, static_cast<int>(i), {(p[0] + next[0]) * 0.5, (p[1] + next[1]) * 0.5});
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("x")) (void)d.remove_point(it.key, static_cast<int>(i));
            }
            ImGui::PopID();
        }
        if (it.kind == me::Kind::Wall) ImGui::TextDisabled("+ adds a point after the row, x deletes it");
    }
    if (ImGui::Button("duplicate (Ctrl+D)")) (void)duplicate_keys(s.selection, {s.step, 0.0, 0.0});
    ImGui::SameLine();
    if (ImGui::Button("mirror (M)")) (void)mirror_keys(s.selection);
    ImGui::SameLine();
    if (ImGui::Button("delete (Del)")) (void)remove_keys(s.selection);
    if (ImGui::CollapsingHeader("The record in the file")) ImGui::TextUnformatted(d.record_text(it.key).c_str());
}

// A click on a row of a list, as lists are clicked everywhere: alone it selects the row, with Ctrl it adds or takes
// the row, with Shift it takes every row from the one clicked before to this one (Ctrl+Shift: adds them).
void list_click(const std::vector<std::string>& shown, const std::string& key) {
    static std::string anchor;
    State& s = state();
    const ImGuiIO& io = ImGui::GetIO();
    const auto at = [&shown](const std::string& k) { return std::find(shown.begin(), shown.end(), k); };
    std::vector<std::string> keys;
    if (io.KeyShift && at(anchor) != shown.end() && at(key) != shown.end()) {
        if (io.KeyCtrl) keys = s.selection;
        auto from = at(anchor), to = at(key);
        if (to < from) std::swap(from, to);
        for (auto it = from; it <= to; ++it)
            if (std::find(keys.begin(), keys.end(), *it) == keys.end()) keys.push_back(*it);
        // The row clicked is the last: the handles and the panel are of it.
        keys.erase(std::find(keys.begin(), keys.end(), key));
        keys.push_back(key);
    } else if (io.KeyCtrl) {
        keys = s.selection;
        if (const auto had = std::find(keys.begin(), keys.end(), key); had != keys.end()) {
            keys.erase(had);
        } else {
            keys.push_back(key);
        }
        anchor = key;
    } else {
        keys = {key};
        anchor = key;
    }
    select(std::move(keys));
    s.reveal.clear();
}

// The Scene panel's other list: everything in one, the nearest to the camera first.
struct NearList {
    bool on = false, pieces = false;
    float within = 30.0f;
    struct Row {
        std::string key, label;
        double metres = 0.0;
    };
    std::vector<Row> rows;
    me::Vec3 eye{};
    double built = -1.0;
    std::string scroll_to;
    std::uint64_t made_of = 0;
};
NearList s_near;

void near_rebuild(const me::Document& d) {
    State& s = state();
    const me::Vec3 eye = a3(camera_position());
    s_near.rows.clear();
    for (const me::Item& it : d.items()) {
        if (it.kind == me::Kind::Hidden || !matches(it.id, s_ui.tree_filter)) continue;
        if (!room_shows(it.position[0], it.position[2]) || !layer_shows(it)) continue;
        const double metres = length(sub(it.position, eye));
        if (metres > s_near.within) continue;
        s_near.rows.push_back({it.key, std::string(me::kind_name(it.kind)) + "  " + it.id, metres});
    }
    if (s_near.pieces)
        for (const Piece& piece : s.pieces) {
            const double metres = length(sub(piece.at.position, eye));
            if (metres <= s_near.within && matches(piece.key, s_ui.tree_filter))
                s_near.rows.push_back({piece.key, "game  " + piece.at.cell + "/" + piece.at.model, metres});
        }
    std::stable_sort(s_near.rows.begin(), s_near.rows.end(),
                     [](const NearList::Row& a, const NearList::Row& b) { return a.metres < b.metres; });
    s_near.eye = eye;
    s_near.built = ImGui::GetTime();
}

// One row on from the selected one (the first when none of the list is selected).
void near_step(int by) {
    State& s = state();
    if (s_near.rows.empty()) return;
    int at = -1;
    if (!s.selection.empty())
        for (std::size_t i = 0; i < s_near.rows.size(); ++i)
            if (s_near.rows[i].key == s.selection.back()) at = static_cast<int>(i);
    const int n = static_cast<int>(s_near.rows.size());
    at = at < 0 ? (by > 0 ? 0 : n - 1) : std::clamp(at + by, 0, n - 1);
    const NearList::Row& row = s_near.rows[static_cast<std::size_t>(at)];
    select({row.key});
    s.reveal.clear();
    s_near.scroll_to = row.key;
    char metres[32];
    std::snprintf(metres, sizeof(metres), "%.1f m", row.metres);
    s.status =
        std::string(metres) + ": " + row.label + "  (" + std::to_string(at + 1) + " of " + std::to_string(n) + ")";
}

void draw_near_controls(const me::Document& d) {
    ImGui::SetNextItemWidth(120 * ui_scale());
    const bool radius =
        ImGui::SliderFloat("within, m", &s_near.within, 2.0f, 300.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
    ImGui::SameLine();
    const bool pieces = ImGui::Checkbox("game pieces", &s_near.pieces);
    if (ImGui::Button("< nearer")) near_step(-1);
    ImGui::SameLine();
    if (ImGui::Button("farther >")) near_step(1);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Steps through the list, selecting each thing in turn. The Up and Down keys do the same.");
    ImGui::SameLine();
    ImGui::TextDisabled("%zu things", s_near.rows.size());
    // The list follows the flight, but not under a click: a row must not move away from the pointer.
    std::uint64_t made_of = d.items().size() * 1315423911ull + state().pieces.size();
    for (const char* c = s_ui.tree_filter; *c != 0; ++c) made_of = made_of * 131 + static_cast<unsigned char>(*c);
    const bool moved = length(sub(a3(camera_position()), s_near.eye)) > 0.25;
    const bool quiet = !ImGui::IsMouseDown(ImGuiMouseButton_Left) && ImGui::GetTime() - s_near.built > 0.5;
    if (s_near.built < 0 || radius || pieces || made_of != s_near.made_of || (moved && quiet)) {
        near_rebuild(d);
        s_near.made_of = made_of;
    }
    const ImGuiIO& io = ImGui::GetIO();
    if (!io.WantTextInput && !io.KeyCtrl && !io.KeyAlt && state().element == Element::Object && !name_window_open() &&
        !list_holds_keys()) {
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) near_step(1);
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) near_step(-1);
    }
}

void draw_near_rows() {
    State& s = state();
    std::string clicked, keyed;
    list_begin();
    for (const NearList::Row& row : s_near.rows) {
        const bool selected = std::find(s.selection.begin(), s.selection.end(), row.key) != s.selection.end();
        if (row.key == s_near.scroll_to || (row.key == s.reveal && !s.reveal.empty())) {
            ImGui::SetScrollHereY(0.5f);
            s_near.scroll_to.clear();
            s.reveal.clear();
        }
        if (selected) {
            const Color c = selected_color();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(c.r, c.g, c.b, 0.55f + 0.45f * c.a));
        }
        char label[256];
        std::snprintf(label, sizeof(label), "%6.1f m  %s##%s", row.metres, row.label.c_str(), row.key.c_str());
        if (ImGui::Selectable(label, selected)) clicked = row.key;
        if (selected) ImGui::PopStyleColor();
        if (list_row(selected && row.key == s.selection.back())) keyed = row.key;
    }
    if (list_end()) focus_on(s.selection);
    if (!keyed.empty()) select({keyed});
    if (s_near.rows.empty()) ImGui::TextDisabled("nothing within %.0f m: widen the radius", s_near.within);
    if (!clicked.empty()) {
        std::vector<std::string> shown;
        for (const NearList::Row& row : s_near.rows) shown.push_back(row.key);
        list_click(shown, clicked);
    }
}

void draw_scene_panel() {
    State& s = state();
    arrange_window(0, 0.0f, s.compact ? 0.8f : 0.58f);
    if (!s.on) {
        ImGui::TextDisabled("no mod chosen");
        return;
    }
    me::Document& d = *doc();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##treefilter", "filter", s_ui.tree_filter, sizeof(s_ui.tree_filter));
    int order = s_near.on ? 1 : 0;
    ImGui::RadioButton("by kind", &order, 0);
    ImGui::SameLine();
    ImGui::RadioButton("by distance", &order, 1);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("One list of everything, the nearest to the camera first, with the metres to each.");
    s_near.on = order == 1;
    if (s_near.on) draw_near_controls(d);
    const float row = ImGui::GetTextLineHeightWithSpacing();
    const ImVec2 list_size(0, std::max(row * 8, ImGui::GetContentRegionAvail().y * 0.55f));
    if (s_near.on) {
        if (ImGui::BeginChild("near", list_size, ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY)) draw_near_rows();
    } else if (ImGui::BeginChild("tree", list_size, ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY)) {
        static constexpr const char* kTitles[] = {"Placed models", "Floors", "Walls",         "Foliage",
                                                  "Camera zones",  "Rooms",  "Hidden pieces", "Events of the mod",
                                                  "Weather zones"};
        // The row of what was just selected in the picture: its list opens and scrolls to it.
        const std::string reveal = s.reveal;
        std::string keyed;
        list_begin();
        const me::Item* revealed = reveal.empty() ? nullptr : d.find(reveal);
        for (int kind = 0; kind < 9; ++kind) {
            int count = 0;
            for (const me::Item& it : d.items()) count += static_cast<int>(it.kind) == kind ? 1 : 0;
            if (count == 0 && kind >= 6) continue;
            char title[64];
            std::snprintf(title, sizeof(title), "%s (%d)###kind%d", kTitles[kind], count, kind);
            if (revealed != nullptr && static_cast<int>(revealed->kind) == kind) ImGui::SetNextItemOpen(true);
            if (!ImGui::TreeNodeEx(title, count > 0 && count <= 40 ? ImGuiTreeNodeFlags_DefaultOpen : 0)) continue;
            const auto shows = [&](const me::Item& it) {
                return static_cast<int>(it.kind) == kind && matches(it.id, s_ui.tree_filter) &&
                       (room_shows(it.position[0], it.position[2]) || it.kind == me::Kind::Hidden);
            };
            std::vector<std::string> shown;
            for (const me::Item& it : d.items())
                if (shows(it)) shown.push_back(it.key);
            std::string clicked_key;
            for (const me::Item& it : d.items()) {
                if (!shows(it)) continue;
                const bool selected = std::find(s.selection.begin(), s.selection.end(), it.key) != s.selection.end();
                if (it.key == reveal) {
                    ImGui::SetScrollHereY(0.5f);
                    s.reveal.clear();
                }
                // The selected row pulses with the thing in the picture.
                if (selected) {
                    const Color c = selected_color();
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(c.r, c.g, c.b, 0.55f + 0.45f * c.a));
                }
                const std::string row_label = it.kind == me::Kind::Hidden ? it.detail + "##" + it.id : it.id;
                const bool clicked = ImGui::Selectable(row_label.c_str(), selected);
                if (selected) ImGui::PopStyleColor();
                if (clicked) clicked_key = it.key;
                if (list_row(selected && it.key == s.selection.back())) keyed = it.key;
            }
            // After the rows: the selection remakes nothing the loop still reads.
            if (!clicked_key.empty()) list_click(shown, clicked_key);
            ImGui::TreePop();
        }
        if (const std::vector<std::string> patches = d.patches(); !patches.empty()) {
            if (ImGui::TreeNode("patches", "Patches of the game's objects (%zu, kept as they are)", patches.size())) {
                for (const std::string& name : patches) ImGui::TextDisabled("%s", name.c_str());
                ImGui::TreePop();
            }
        }
        if (ImGui::TreeNode("pieces", "The game's pieces within 25 m (read only)")) {
            const me::Vec3 eye = a3(camera_position());
            const auto near = [&](const Piece& piece) {
                return length(sub(piece.at.position, eye)) <= 25.0 && matches(piece.key, s_ui.tree_filter);
            };
            std::vector<std::string> shown;
            for (const Piece& piece : s.pieces)
                if (near(piece)) shown.push_back(piece.key);
            std::string clicked_key;
            for (const Piece& piece : s.pieces) {
                if (!near(piece)) continue;
                const bool selected = std::find(s.selection.begin(), s.selection.end(), piece.key) != s.selection.end();
                if (ImGui::Selectable(piece.key.c_str() + 5, selected)) clicked_key = piece.key;
                if (list_row(selected && piece.key == s.selection.back())) keyed = piece.key;
            }
            if (!clicked_key.empty()) list_click(shown, clicked_key);
            ImGui::TreePop();
        }
        ImGui::SeparatorText("What the map and its scripts react to");
        draw_marker_tree(s_ui.tree_filter);
        if (list_end()) focus_on(s.selection);
        if (!keyed.empty()) select({keyed});
        if (is_marker(s.reveal) || is_piece(s.reveal)) s.reveal.clear();
    }
    ImGui::EndChild();
    ImGui::SeparatorText("Selection");
    // What a hidden layer holds is selected from this list only: said, with the way back.
    if (const me::Item* it = !s.selection.empty() ? d.find(s.selection.back()) : nullptr;
        it != nullptr && !layer_shows(*it)) {
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.3f, 1.0f), "its layer is hidden: not clickable in the picture");
        ImGui::SameLine();
        if (ImGui::SmallButton("show the layer")) *layer_switch(it->kind) = true;
    }
    draw_properties();
}

void draw_models_panel() {
    State& s = state();
    arrange_window(0, 0.58f, 1.0f);
    if (!s.on) {
        ImGui::TextDisabled("no mod chosen");
        return;
    }
    if (s_ui.browser_map.empty()) s_ui.browser_map = s.map;
    ImGui::SetNextItemWidth(130 * ui_scale());
    if (ImGui::BeginCombo("map", s_ui.browser_map.c_str())) {
        for (int i = 0; i < MapManifest_Count(); ++i) {
            const char* name = MapManifest_Name(i);
            if (name != nullptr && ImGui::Selectable(name, s_ui.browser_map == name)) s_ui.browser_map = name;
        }
        ImGui::EndCombo();
    }
    std::string area;
    const std::vector<std::string> names = models_of_map(s_ui.browser_map, &area);
    ImGui::SameLine();
    ImGui::TextDisabled("%s, %zu models", area.empty() ? "reading..." : area_file(area).c_str(), names.size());
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##modelfilter", "filter: a cell (THR0205) or a model (GAKU)", s_ui.filter,
                             sizeof(s_ui.filter));
    std::vector<const std::string*> shown;
    for (const std::string& name : names)
        if (matches(name, s_ui.filter)) shown.push_back(&name);
    const float row = ImGui::GetTextLineHeightWithSpacing();
    bool place_keyed = false;
    if (ImGui::BeginChild("models", ImVec2(0, row * 8), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY)) {
        int current = -1;
        for (std::size_t i = 0; i < shown.size() && current < 0; ++i)
            if (*shown[i] == s_ui.browser_model) current = static_cast<int>(i);
        const ListKeys keys = list_keys(static_cast<int>(shown.size()), current,
                                        [&shown](int i) { return *shown[static_cast<std::size_t>(i)]; });
        place_keyed = keys.enter;
        const auto choose = [&](const std::string& name) {
            s_ui.browser_model = name;
            // The model viewer shows it: the preview of the browser.
            assets::view_library_model(area_file(area), name);
            show_panel("assets.models");
            list_keep_focus();
        };
        // The row the keys went to may be out of view and not drawn this frame.
        if (keys.index >= 0) choose(*shown[static_cast<std::size_t>(keys.index)]);
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(shown.size()));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const std::string& name = *shown[static_cast<std::size_t>(i)];
                if (ImGui::Selectable(name.c_str(), s_ui.browser_model == name)) choose(name);
            }
        }
    }
    ImGui::EndChild();
    const std::size_t slash = s_ui.browser_model.find('/');
    if (slash == std::string::npos || area.empty()) {
        ImGui::TextDisabled("choose a model: the Model viewer shows it");
    } else {
        me::ModelSource source;
        source.map = s_ui.browser_map;
        source.model = s_ui.browser_model.substr(slash + 1);
        // A cell's library is named like the cell (the area and four digits); the area's shared one is not a cell.
        const std::string root = s_ui.browser_model.substr(0, slash);
        const bool cell = root.size() == area.size() + 4 && root.starts_with(area) &&
                          std::all_of(root.begin() + static_cast<std::ptrdiff_t>(area.size()), root.end(),
                                      [](unsigned char c) { return std::isdigit(c) != 0; });
        if (cell) source.cell = root;
        ImGui::Text("%s", s_ui.browser_model.c_str());
        if (ImGui::Button("place with a click")) {
            s.placing = source;
            s.status = "click the world to place " + source.model + " (Shift keeps placing, Esc stops)";
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!last_pick().hit);
        if (ImGui::Button("place at the point") || (place_keyed && last_pick().hit)) {
            const Pick& pick = last_pick();
            if (const auto added = doc()->add_model(
                    source, {snap_length(pick.point.x), pick.point.y, snap_length(pick.point.z)}, {0, 0, 0}))
                select({added.value()});
        }
        ImGui::EndDisabled();
    }
    ImGui::SeparatorText("The mod's own models");
    static std::vector<std::string> own;
    static std::string own_of;
    if (own_of != s.mod_id) {
        own_of = s.mod_id;
        defer([] {
            own.clear();
            std::error_code ec;
            const fs::path root = state().mod_root / "convert" / "models";
            for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
                if (it->is_regular_file(ec) && it->path().extension() == ".glb")
                    own.push_back(fs::relative(it->path(), root, ec).generic_string());
            std::sort(own.begin(), own.end());
        });
    }
    if (own.empty()) ImGui::TextDisabled("none in %s/convert/models/", s.mod_id.c_str());
    for (const std::string& file : own) {
        ImGui::PushID(file.c_str());
        if (ImGui::SmallButton("place")) {
            me::ModelSource source;
            source.file = file;
            s.placing = source;
            s.status = "click the world to place " + file;
        }
        ImGui::SameLine();
        ImGui::TextUnformatted(file.c_str());
        ImGui::PopID();
    }
}

// --- once a frame ---

void arrange_for_start() {
    // --mapeditor: the editor's own panels, no fog, no darkness, and none of the other tools' marks over the map.
    set_panel_open("all", false);
    for (const char* id : {"mapedit.main", "mapedit.scene"}) set_panel_open(id, true);
    set_panel_open("mapedit.models", !state().compact);
    for (const char* id : {"edit.handles", "tools.mod_objects", "map.spawns", "map.objects", "tools.player_marker"})
        set_overlay_enabled(id, false);
    // What the map and its scripts react to is part of the map being edited: shown from the start.
    for (const char* id : {"map.events", "map.doors", "map.live"}) set_overlay_enabled(id, true);
    ViewerSettings& v = viewer();
    v.fog_off = true;
    v.full_bright = true;
}

void frame_update() {
    State& s = state();
    automation_update();
    const bool is_active = active();
    const std::string map = sh::maps::map_runtime().name();
    sh::devtools::tool_mode().hide_weather = !s.layers.weather;
    sh::devtools::tool_mode().hide_characters = s.on;
    sh::devtools::tool_mode().all_cells = is_active && s.on && s.isolate_room == 0;
    sh::scene::viewer_overrides().two_sided = is_active && s.on && s.layers.back_faces == 2;
    sh::devtools::tool_mode().show_player = s.layers.figure;
    fit_view_to_free_area(is_active && s.on);
    if (is_active && s.on) marker_update();
    if (s.help) {
        s.help = false;
        show_panel("mapedit.help");
    }
    if (is_active && map != s.map) {
        leave_mesh();
        s.map = map;
        s.area = read_area(map);
        s.selection.clear();
        read_pieces();
        (void)open_document();
    }
    if (is_active && !s_ui.was_active) {
        if (sh::devtools::map_editor_start().requested && !s_ui.started) {
            s_ui.started = true;
            s_ui.arrange = 6;
            // A large interface on a small screen: the compact layout unless the settings say otherwise.
            state().compact = ui_scale() >= 1.25f || ImGui::GetIO().DisplaySize.y < 800.0f;
            load_editor_settings();
            arrange_for_start();
            apply_saved_panels();
            if (const std::string& mod = sh::devtools::map_editor_start().mod; !mod.empty()) (void)choose_mod(mod);
            if (s.mod_id.empty()) plan_new_mod();
            apply_story();
        }
        if (s_ui.camera_after_reload) {
            const std::array<double, 5> c = *s_ui.camera_after_reload;
            s_ui.camera_after_reload.reset();
            place_camera({c[0], c[1], c[2]}, c[3], c[4]);
        }
        if (s_ui.play_after_reload && s_ui.play_at) {
            s_ui.play_after_reload = false;
            play_from(*s_ui.play_at);
        }
    }
    if (!is_active && s_ui.was_active) {
        hide_map_copies(false);
        s.lens = 1.0f;
    }
    if (!is_active || !s.on) {
        depth_forget();
        set_depth_mode(0);
    }
    if (s.on || s_ui.started) story_update(is_active && !s.map.empty());
    if (is_active && s_ui.arrange > 0) --s_ui.arrange;
    if (is_active && s.on && s_ui.started) keep_interface_settings();
    if (is_active && s.on) new_mod_update();
    s_ui.was_active = is_active;
    fill_caches();
    if (is_active) {
        hide_map_copies(s.on);
        push_solids();
        push_weather_zones();
        apply_lens();
    } else if (s_ui.projection_before != 0) {
        apply_lens();
    }
    if (s_ui.play_in > 0 && --s_ui.play_in == 0 && is_active) {
        if (player_settling()) {
            s_ui.play_in = 1;  // the place's floor is still loading
        } else if (const std::string problem = teleport_problem(); !problem.empty()) {
            // Not played from somewhere else without a word.
            s.status = "NOT PLAYING: " + problem +
                       ". Put a floor there (Collision: draw a floor) or click a place with one";
            SH_LOG("[MAPEDIT] %s", s.status.c_str());
        } else {
            leave_editor();
        }
    }
}

struct Install {
    Install() {
        register_panel({"mapedit.main", "Map editor", "Map editor", &draw_main_panel, false, true});
        register_panel({"mapedit.scene", "Scene", "Map editor", &draw_scene_panel, false, false});
        register_panel({"mapedit.models", "Models", "Map editor", &draw_models_panel, false, false});
        register_panel({"mapedit.layers", "Layers", "Map editor", &draw_layers_panel, false, true});
        register_panel({"mapedit.mesh", "Mesh", "Map editor", &draw_mesh_panel, false, true});
        register_panel({"mapedit.collision", "Collision", "Map editor", &draw_collision_panel, false, true});
        set_editor_menu(&draw_editor_menu);
        register_panel({"mapedit.textures", "Textures", "Map editor", &draw_texture_panel, false, false});
        register_panel({"mapedit.help", "Map editor: help", "Map editor", &draw_help_panel, false, true});
        register_panel({"mapedit.rooms", "Rooms", "Map editor", &draw_rooms_panel, false, false});
        dock_default(false);
        register_overlay({kOverlayId, "Map editor: the mod's things, handles, grid", &draw_overlay, true});
        register_selection_handler("mapedit.select", 20, &on_pick);
        add_world_draw(&draw_models);
        add_frame_update(&frame_update);
    }
};

const Install s_install;

}  // namespace

bool view_flies() { return flying_keys(); }

int next_gesture() { return ++s_gestures; }

std::vector<std::string> selected_things() { return document_keys(state().selection); }

std::string model_on_ray(const me::Vec3& o, const me::Vec3& d, bool with_game) {
    return pick_key(o, d, with_game, true);
}

std::uint64_t depth_generation() { return s_depth_generation; }

bool fill_seen(int slot, std::uint64_t content, unsigned color,
               const std::function<void(std::vector<me::Vec3>&, std::vector<std::array<int, 3>>&)>& build) {
    return fill_seen_here(slot, content, color, build);
}

// --- map_editor_internal.h ---

State& state() {
    static State s;
    return s;
}

me::Document* doc() {
    State& s = state();
    if (!s.on) return nullptr;
    const auto found = s.docs.find(s.map);
    return found != s.docs.end() ? &found->second : nullptr;
}

std::string area_of(const std::string& map) {
    if (map.empty()) return state().area;
    const auto found = s_cache.areas.find(map);
    if (found != s_cache.areas.end()) return found->second;
    s_cache.areas_wanted.insert(map);
    return {};
}

const MeshInfo* mesh_info(const me::ModelSource& source) {
    // A mesh being edited is asked from its session: the file may not be there yet, or be older.
    if (const auto open = state().meshes.find(source.file); !source.file.empty() && open != state().meshes.end())
        return &open->second.info;
    const std::string key = source_key(source);
    const auto found = s_cache.meshes.find(key);
    if (found != s_cache.meshes.end()) return &found->second;
    s_cache.meshes_wanted.emplace(key, source);
    return nullptr;
}

MeshInfo mesh_info_now(const me::ModelSource& source) {
    if (const MeshInfo* known = mesh_info(source)) return *known;
    return s_cache.meshes[source_key(source)] = read_mesh(source);
}

std::shared_ptr<const WorldMesh> world_mesh(const std::string& key) {
    struct Kept {
        // Held, not only pointed at: a model let go could give its address to the next one.
        std::shared_ptr<const scene::LibraryModel> model;
        std::array<double, 14> stands{};
        std::shared_ptr<const WorldMesh> mesh;
    };
    static std::map<std::string, Kept> kept;
    Placement place;
    me::ModelSource source;
    if (!model_placement(key, &place, &source)) return nullptr;
    const MeshInfo* info = nullptr;
    // An editable mesh that is open draws what its session holds, which the file may not have yet.
    if (!is_piece(key))
        if (const auto session = state().meshes.find(source.file); session != state().meshes.end())
            info = &session->second.info;
    if (info == nullptr || !info->model) info = mesh_info(source);
    if (info == nullptr || !info->model) return nullptr;
    std::array<double, 14> stands{place.position[0], place.position[1], place.position[2], place.scale,
                                  place.mirror ? 1.0 : 0.0};
    for (std::size_t i = 0; i < 9; ++i) stands[5 + i] = place.rotation.m[i / 3][i % 3];
    Kept& k = kept[key];
    if (k.mesh != nullptr && k.model == info->model && k.stands == stands) return k.mesh;
    auto made = std::make_shared<WorldMesh>();
    const scene::CellMesh& mesh = info->model->mesh;
    made->points.reserve(mesh.vertices.size());
    for (const scene::CellVertex& v : mesh.vertices)
        made->points.push_back(to_world(place, {v.x / kUnitsPerMetre, v.y / kUnitsPerMetre, v.z / kUnitsPerMetre}));
    std::set<std::pair<int, int>> seen;
    for (const scene::CellRange& r : mesh.ranges)
        for (std::uint32_t i = r.first; i + 2 < r.first + r.count && i + 2 < mesh.indices.size(); i += 3) {
            const std::array<int, 3> t{static_cast<int>(mesh.indices[i]), static_cast<int>(mesh.indices[i + 1]),
                                       static_cast<int>(mesh.indices[i + 2])};
            made->triangles.push_back(t);
            for (std::size_t e = 0; e < 3; ++e) {
                const int a = t[e], b = t[(e + 1) % 3];
                if (seen.insert({std::min(a, b), std::max(a, b)}).second) made->edges.push_back({a, b});
            }
        }
    made->mirrored = place.mirror;
    k.model = info->model;
    k.stands = stands;
    k.mesh = std::move(made);
    return k.mesh;
}

std::vector<std::string> models_of_map(const std::string& map, std::string* area) {
    *area = area_of(map);
    if (area->empty()) return {};
    const auto found = s_cache.models.find(*area);
    if (found != s_cache.models.end()) return found->second;
    s_cache.models_wanted.insert(*area);
    return {};
}

me::ModelSource piece_source(const Piece& piece) {
    me::ModelSource source;
    source.map = state().map;
    source.model = piece.at.model;
    if (piece.in_cell) source.cell = piece.at.cell;
    return source;
}

const Piece* find_piece(const std::string& key) {
    for (const Piece& piece : state().pieces)
        if (piece.key == key) return &piece;
    return nullptr;
}

Box world_box(const std::string& key) {
    Box box;
    if (is_marker(key)) {
        if (const std::optional<MapMarker> m = marker_of(key)) {
            const double r = m->radius > 0.05 ? m->radius : 1.0;
            grow(box, m->area ? me::Vec3{m->min_x, m->pos.y - 2.0, m->min_z}
                              : me::Vec3{m->pos.x - r, m->pos.y - 2.0, m->pos.z - r});
            grow(box,
                 m->area ? me::Vec3{m->max_x, m->pos.y, m->max_z} : me::Vec3{m->pos.x + r, m->pos.y, m->pos.z + r});
        }
        return box;
    }
    Placement place;
    me::ModelSource source;
    if (model_placement(key, &place, &source)) {
        const MeshInfo* info = mesh_info(source);
        const MeshInfo fallback;
        const MeshInfo& m = info != nullptr ? *info : fallback;
        for (const me::Vec3& c : corners(m.lo, m.hi)) grow(box, to_world(place, c));
        return box;
    }
    const me::Item* it = doc() != nullptr ? doc()->find(key) : nullptr;
    if (it == nullptr) return box;
    grow(box, it->position);
    const double y = level_of(*it);
    for (const me::Point& p : it->points) {
        grow(box, {p[0], y, p[1]});
        if (it->kind == me::Kind::Wall) grow(box, {p[0], y + kWallHeight, p[1]});
    }
    return box;
}

Result<void> choose_mod(const std::string& id) {
    State& s = state();
    for (const sh::mods::ResolvedMod& m : sh::mods::registry().plan().mods) {
        if (m.candidate.manifest.id != id) continue;
        s.mod_id = id;
        s.mod_root = m.candidate.root;
        s.new_mod = NewMod::None;
        load_editor_settings();
        s.docs.clear();
        s.selection.clear();
        s.status.clear();
        if (m.state != sh::mods::ModState::Active) {
            // Chosen for editing: it runs for this run, so its things show and Play plays them.
            const Result<void> on = switch_mod_on(id);
            s.status = on ? "mod " + id + " is switched on for this run" : on.error();
            if (on) {
                const sh::mods::ResolvedMod* now = sh::mods::registry().plan().find(id);
                if (now != nullptr) s.mod_root = now->candidate.root;
            }
        }
        apply_story();
        return open_document();
    }
    s.status = "no mod " + id + " in the mods folders";
    SH_WARN("[MAPEDIT] %s", s.status.c_str());
    return Result<void>::fail(s.status);
}

void select(std::vector<std::string> keys) {
    State& s = state();
    s.reveal = keys.empty() ? std::string() : keys.back();
    s.selection = std::move(keys);
}

Result<void> restore_backup(const std::string& name) {
    State& s = state();
    if (s.mod_id.empty()) return Result<void>::fail("no mod chosen");
    const Result<void> done = me::restore_backup(s.mod_root, name, s.keep_backups);
    s.status = done ? "restored backup " + name : done.error();
    s_ui.backups_read = false;
    if (!done) return done;
    // The files changed under the documents: they are read again, and so is the running map.
    s.docs.clear();
    s.selection.clear();
    (void)open_document();
    if (active()) {
        const Vec3 eye = camera_position();
        double yaw = 0, pitch = 0;
        camera_angles(&yaw, &pitch);
        s_ui.camera_after_reload = {eye.x, eye.y, eye.z, yaw, pitch};
        run_command("mods reload");
        reopen_after_load();
    }
    return done;
}

Result<std::string> save_all(bool reload) {
    State& s = state();
    std::string said;
    bool wrote = false;
    std::vector<std::string> all_written;
    // The meshes first: a placed model's glb is there before the map's data names it.
    const Result<std::vector<std::string>> meshes = save_meshes();
    if (!meshes) {
        s.status = meshes.error();
        SH_ERR("[MAPEDIT] save: %s", meshes.error().c_str());
        return Result<std::string>::fail(meshes.error());
    }
    for (const std::string& file : meshes.value()) {
        said += (said.empty() ? "saved " : ", ") + file;
        all_written.push_back(file);
        wrote = true;
    }
    for (auto& [map, document] : s.docs) {
        if (!document.dirty()) continue;
        Result<me::SaveReport> report = document.save(s.keep_backups);
        if (!report) {
            s.status = report.error();
            SH_ERR("[MAPEDIT] save: %s", report.error().c_str());
            return Result<std::string>::fail(report.error());
        }
        for (const std::string& file : report.value().written) {
            said += (said.empty() ? "saved " : ", ") + file;
            all_written.push_back(file);
            wrote = true;
        }
        if (!report.value().backup.empty()) said += " (backup " + report.value().backup + ")";
    }
    // After the maps: what else in the mod names a renamed mesh, and the files of its old name.
    const Result<std::vector<std::string>> renamed = finish_renames();
    if (!renamed) {
        s.status = renamed.error();
        SH_ERR("[MAPEDIT] save: %s", renamed.error().c_str());
        return Result<std::string>::fail(renamed.error());
    }
    for (const std::string& file : renamed.value()) {
        said += (said.empty() ? "saved " : ", ") + file;
        all_written.push_back(file);
        wrote = true;
    }
    if (said.empty()) said = "nothing to save";
    said += sync_saved(all_written);
    // The meshes this save left without a model (combined, separated, renamed away) do not stay in the mod.
    if (wrote) {
        const Result<std::string> cleaned = clean_unused_after_save();
        if (!cleaned) {
            said += "; unused meshes not moved: " + cleaned.error();
        } else if (!cleaned.value().empty()) {
            said += "; " + cleaned.value();
        }
    }
    if (const std::string left = collision_left_out(); !left.empty()) said += ". " + left;
    s.status = said;
    SH_LOG("[MAPEDIT] %s", said.c_str());
    s_ui.backups_read = false;
    if (wrote && reload && active()) {
        // The running map takes the files: the mods are read again, which loads the map again in place; the editor
        // opens again by itself with the camera where it was.
        keep_camera_over_reload();
        new_mod_before_reload();
        run_command("mods reload");
        reopen_after_load();
    }
    return Result<std::string>::ok(said);
}

Result<void> remove_keys(const std::vector<std::string>& keys) {
    if (doc() == nullptr) return Result<void>::fail("no mod chosen");
    const std::vector<std::string> own = document_keys(keys);
    if (own.empty()) return Result<void>::fail("nothing of the mod is selected");
    doc()->begin(own.size() == 1 ? "delete " + own[0] : "delete " + std::to_string(own.size()) + " things");
    for (const std::string& key : own) (void)doc()->remove(key);
    doc()->commit();
    select({});
    return Result<void>::ok();
}

Result<std::vector<std::string>> duplicate_keys(const std::vector<std::string>& keys, const me::Vec3& offset) {
    using R = Result<std::vector<std::string>>;
    if (doc() == nullptr) return R::fail("no mod chosen");
    const std::vector<std::string> own = document_keys(keys);
    if (own.empty()) return R::fail("nothing of the mod is selected");
    std::vector<std::string> made;
    doc()->begin("duplicate");
    for (const std::string& key : own)
        if (const auto copy = doc()->duplicate(key, offset)) made.push_back(copy.value());
    doc()->commit();
    select(made);
    return R::ok(std::move(made));
}

Result<std::vector<std::string>> copy_into_mod(const std::vector<std::string>& keys) {
    using R = Result<std::vector<std::string>>;
    State& s = state();
    if (doc() == nullptr) return R::fail("no mod chosen");
    std::vector<std::string> made;
    doc()->begin("copy into the mod");
    for (const std::string& key : keys) {
        const Piece* piece = is_piece(key) ? find_piece(key) : nullptr;
        if (piece == nullptr) continue;
        const Result<std::string> added =
            doc()->add_model(piece_source(*piece), piece->at.position, {0.0, piece->at.yaw, 0.0});
        if (added) made.push_back(added.value());
    }
    doc()->commit();
    if (made.empty()) {
        s.status = "copy into the mod: select a piece of the game's map first";
        return R::fail(s.status);
    }
    select(made);
    s.status = "copied " + std::to_string(made.size()) + " piece" + (made.size() == 1 ? "" : "s") +
               " of the game into the mod, in place: move the copy, or press Faces to edit its mesh";
    return R::ok(std::move(made));
}

void copy_keys(const std::vector<std::string>& keys) {
    State& s = state();
    std::vector<ClipItem> out;
    for (const std::string& key : keys) {
        ClipItem c;
        if (const Piece* piece = is_piece(key) ? find_piece(key) : nullptr) {
            c.source = piece_source(*piece);
            c.position = piece->at.position;
            c.rotation = {0.0, piece->at.yaw, 0.0};
        } else if (const me::Item* it = doc() != nullptr ? doc()->find(key) : nullptr) {
            if (it->kind == me::Kind::Camera || it->kind == me::Kind::Room || it->kind == me::Kind::Weather) continue;
            c.kind = it->kind;
            c.source = it->source;
            // A model of this map's own libraries is named from another map as a model of this one.
            if (it->kind == me::Kind::Model && !it->source.plain.empty()) {
                c.source = {};
                c.source.map = s.map;
                c.source.model = it->source.plain;
            }
            c.position = it->position;
            c.rotation = it->rotation;
            c.points = it->points;
            c.y = it->y;
            c.top = it->top;
            c.number = it->number;
        } else {
            continue;
        }
        out.push_back(std::move(c));
    }
    if (out.empty()) return;
    s.clipboard = std::move(out);
    s.status = "copied " + std::to_string(s.clipboard.size()) + " thing" + (s.clipboard.size() == 1 ? "" : "s") +
               ": paste them on this map or on another (Ctrl+V at a clicked point)";
}

Result<std::vector<std::string>> paste_at(const std::optional<me::Vec3>& where) {
    using R = Result<std::vector<std::string>>;
    State& s = state();
    if (doc() == nullptr) return R::fail("no mod chosen");
    if (s.clipboard.empty()) return R::fail("nothing was copied");
    me::Vec3 middle{};
    double lowest = -1e30;
    for (const ClipItem& c : s.clipboard) {
        middle = add(middle, c.position);
        const double foot = c.kind == me::Kind::Wall      ? c.top + kWallHeight
                            : c.kind == me::Kind::Foliage ? c.position[1] + 1.5
                                                          : c.position[1];
        lowest = std::max(lowest, foot);  // y grows downward: the largest is the lowest
    }
    middle = mul(middle, 1.0 / static_cast<double>(s.clipboard.size()));
    // The copied group keeps its shape; its middle goes to the point and its lowest part onto the point's height.
    // Without a point each copy stands where its original does.
    const me::Vec3 by = where ? me::Vec3{snap_length((*where)[0] - middle[0]), (*where)[1] - lowest,
                                         snap_length((*where)[2] - middle[2])}
                              : me::Vec3{};
    std::vector<std::string> made;
    doc()->begin("paste");
    for (const ClipItem& c : s.clipboard) {
        Result<std::string> added = Result<std::string>::fail("");
        std::vector<me::Point> points = c.points;
        for (me::Point& p : points) p = {p[0] + by[0], p[1] + by[2]};
        switch (c.kind) {
            case me::Kind::Model:
                added = doc()->add_model(c.source, add(c.position, by), c.rotation);
                break;
            case me::Kind::Floor:
                added = doc()->add_floor(points[0], points[1], c.y + by[1]);
                break;
            case me::Kind::Wall:
                added = doc()->add_wall(points, c.top + by[1]);
                break;
            case me::Kind::Foliage:
                added = doc()->add_foliage(add(c.position, by), c.number);
                break;
            default:
                break;
        }
        if (added) {
            if (c.kind == me::Kind::Floor && c.number != 0) (void)doc()->set_number(added.value(), "ground", c.number);
            made.push_back(added.value());
        }
    }
    doc()->commit();
    select(made);
    s.status = "pasted " + std::to_string(made.size()) + " thing" + (made.size() == 1 ? "" : "s") +
               (where ? " at the clicked point" : " where the copied stood (no point was clicked): move the copy");
    return R::ok(std::move(made));
}

void focus_on(const std::vector<std::string>& keys) {
    if (keys.empty()) return;
    Box all;
    for (const std::string& key : keys) {
        const Box b = world_box(key);
        if (!b.known) continue;
        grow(all, b.lo);
        grow(all, b.hi);
    }
    if (!all.known) return;
    double yaw = 0, pitch = 0;
    camera_angles(&yaw, &pitch);
    look_from(mul(add(all.lo, all.hi), 0.5), yaw, pitch, radius_of(keys) * 2.6 * state().lens);
}

void set_view(const std::string& name) {
    State& s = state();
    const me::Vec3 target = view_target();
    if (name == "free") {
        double yaw = 0, pitch = 0;
        camera_angles(&yaw, &pitch);
        s.lens = 1.0f;
        look_from(target, yaw, pitch, std::max(4.0, radius_of(s.selection) * 2.6));
        return;
    }
    // An axis view through a long lens: far away and flat, close to a drawing of the side.
    s.lens = 8.0f;
    const double distance = std::max(6.0, radius_of(s.selection) * 2.6) * s.lens;
    if (name == "top") look_from(target, 0.0, 85.0, distance);
    if (name == "front") look_from(target, 0.0, 0.0, distance);
    if (name == "side") look_from(target, 90.0, 0.0, distance);
}

void play_from(const me::Vec3& point) {
    State& s = state();
    bool any_dirty = false;
    for (const auto& [map, document] : s.docs) any_dirty = any_dirty || document.dirty();
    any_dirty = any_dirty || meshes_dirty();
    if (any_dirty) {
        // The game must run on what the files say: saved first, and played once the map has taken them.
        s_ui.play_at = point;
        s_ui.play_after_reload = true;
        defer([] {
            if (const auto saved = save_all(true); !saved || !s_ui.camera_after_reload) s_ui.play_after_reload = false;
        });
        return;
    }
    // He looks the way the editor's camera looked: the play starts with the same thing in front of him.
    double yaw = 0, pitch = 0;
    camera_angles(&yaw, &pitch);
    teleport_player(point[0], point[2], yaw);
    hold_events_in_play(s.play_holds_events);
    s_ui.play_in = 45;
    char at[96];
    std::snprintf(at, sizeof at, "playing from %.2f %.2f %.2f with ", point[0], point[1], point[2]);
    s.status = at + collision_counts() + ", as on screen; F2 comes back to the editor";
    if (const std::string left = collision_left_out(); !left.empty()) s.status += ". " + left;
    SH_LOG("[MAPEDIT] %s", s.status.c_str());
}

}  // namespace sh::tools::mapedit
