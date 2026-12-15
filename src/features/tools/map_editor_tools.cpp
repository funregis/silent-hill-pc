// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The map editor's actions as named tools (docs/modding/map-editor.md, "Automation"): one table serves the
// automation server (engine/devtools/mcp_server.h, --mapeditor-mcp) and the console command `mapedit`, and every
// tool calls the same actions the editor's panels call, so what a program does is a step of the same undo list.
// A tool reads and writes nothing but the chosen mod's files, through the document's save, and pictures of the view
// in the mod's .editor_work folder.

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <functional>
#include <iterator>

#include "engine/console/instance.h"
#include "engine/console/registry.h"
#include "engine/devtools/map_editor_start.h"
#include "engine/log/sh_log.h"
#include "engine/manifest/map_manifest.h"
#include "engine/maps/map_runtime.h"
#include "features/tools/map_editor_internal.h"
#include "features/tools/tools_internal.h"
#include "render/scene/area_cells.h"
#include "render/scene/scene.h"

namespace sh::tools::mapedit {

namespace {

namespace mcp = sh::devtools::mcp;
using mcp::ToolResult;

constexpr const char* kWorkFolder = ".editor_work";  // hidden: the mod loader and the packers pass it by
constexpr int kWaitFrames = 1200;                    // a tool that waits for a later frame gives up after these

// A tool whose answer needs a later frame (a picture, a map that loads): asked every frame until it answers.
struct Waiting {
    std::function<std::optional<ToolResult>()> ask;
    int frames = 0;
    bool from_console = false;
};
std::optional<Waiting> s_waiting;
std::string s_waiting_name;
bool s_console_call = false;
std::deque<std::pair<std::string, json::Value>> s_console_calls;

mcp::Server s_server;
std::unique_ptr<mcp::Protocol> s_protocol;
bool s_server_tried = false;
bool s_command_added = false;

ToolResult fail(std::string text) {
    ToolResult r;
    r.error = true;
    r.text = std::move(text);
    return r;
}

ToolResult answer(json::Value value) {
    ToolResult r;
    r.text = json::write(value);
    r.structured = std::move(value);
    return r;
}

ToolResult say(const std::string& text) {
    json::Value v = json::Value::empty_object();
    v.set("result", json::Value::from_string(text));
    return answer(std::move(v));
}

// --- reading arguments ---

double real(double v) { return std::round(v * 10000.0) / 10000.0 + 0.0; }  // + 0.0: no "-0.0"

json::Value vec(const me::Vec3& v) {
    json::Value a = json::Value::empty_array();
    for (const double x : v) a.array_mut().push_back(json::Value::from_real(real(x)));
    return a;
}

json::Value pair(const me::Point& p) {
    json::Value a = json::Value::empty_array();
    for (const double x : p) a.array_mut().push_back(json::Value::from_real(real(x)));
    return a;
}

json::Value strings(const std::vector<std::string>& list) {
    json::Value a = json::Value::empty_array();
    for (const std::string& s : list) a.array_mut().push_back(json::Value::from_string(s));
    return a;
}

std::optional<double> number(const json::Value& args, std::string_view key) {
    const json::Value* v = args.find(key);
    return v != nullptr && v->is_number() ? std::optional<double>(v->number()) : std::nullopt;
}

std::string text(const json::Value& args, std::string_view key) {
    const json::Value* v = args.find(key);
    return v != nullptr && v->is_string() ? v->string() : std::string();
}

bool flag(const json::Value& args, std::string_view key, bool fallback) {
    const json::Value* v = args.find(key);
    if (v == nullptr) return fallback;
    if (v->is_bool()) return v->boolean();
    return v->is_number() ? v->number() != 0.0 : fallback;
}

std::optional<me::Vec3> vec3(const json::Value& args, std::string_view key) {
    const json::Value* v = args.find(key);
    if (v == nullptr || !v->is_array() || v->array().size() != 3) return std::nullopt;
    me::Vec3 out{};
    for (std::size_t i = 0; i < 3; ++i) {
        if (!v->array()[i].is_number()) return std::nullopt;
        out[i] = v->array()[i].number();
    }
    return out;
}

std::optional<me::Point> point_of(const json::Value& v) {
    if (!v.is_array() || v.array().size() != 2 || !v.array()[0].is_number() || !v.array()[1].is_number())
        return std::nullopt;
    return me::Point{v.array()[0].number(), v.array()[1].number()};
}

std::optional<std::vector<me::Point>> points_of(const json::Value& args, std::string_view key) {
    const json::Value* v = args.find(key);
    if (v == nullptr || !v->is_array()) return std::nullopt;
    std::vector<me::Point> out;
    for (const json::Value& p : v->array()) {
        const std::optional<me::Point> one = point_of(p);
        if (!one) return std::nullopt;
        out.push_back(*one);
    }
    return out;
}

// "keys" (a list) or "key" (one); neither: the selection.
std::vector<std::string> keys_of(const json::Value& args) {
    std::vector<std::string> out;
    if (const json::Value* list = args.find("keys"); list != nullptr && list->is_array()) {
        for (const json::Value& k : list->array())
            if (k.is_string()) out.push_back(k.string());
    } else if (const std::string one = text(args, "key"); !one.empty()) {
        out.push_back(one);
    } else {
        out = state().selection;
    }
    return out;
}

// --- answers ---

json::Value item_json(const me::Item& it) {
    json::Value v = json::Value::empty_object();
    v.set("key", json::Value::from_string(it.key));
    v.set("kind", json::Value::from_string(me::kind_name(it.kind)));
    v.set("position", vec(it.position));
    if (it.kind == me::Kind::Model) {
        v.set("rotation", vec(it.rotation));
        v.set("scale", json::Value::from_real(it.source.scale));
        if (it.source.mirror) v.set("mirror", json::Value::from_bool(true));
        if (!it.source.file.empty()) {
            v.set("file", json::Value::from_string(it.source.file));
        } else if (!it.source.map.empty()) {
            v.set("map", json::Value::from_string(it.source.map));
            v.set("model", json::Value::from_string(it.source.model));
            if (!it.source.cell.empty()) v.set("cell", json::Value::from_string(it.source.cell));
        } else {
            v.set("model", json::Value::from_string(it.source.plain));
        }
    }
    if (!it.points.empty()) {
        json::Value points = json::Value::empty_array();
        for (const me::Point& p : it.points) points.array_mut().push_back(pair(p));
        v.set("points", std::move(points));
    }
    if (it.kind == me::Kind::Floor) {
        v.set("y", json::Value::from_real(real(it.y)));
        v.set("ground", json::Value::from_integer(it.number));
        if (!it.outline.empty()) {
            json::Value corners = json::Value::empty_array();
            json::Value edges = json::Value::empty_array();
            for (const me::Vec3& c : it.outline) {
                json::Value corner = json::Value::empty_array();
                for (const double n : c) corner.array_mut().push_back(json::Value::from_real(real(n)));
                corners.array_mut().push_back(std::move(corner));
            }
            for (const int e : it.edges) edges.array_mut().push_back(json::Value::from_integer(e));
            v.set("outline", std::move(corners));
            v.set("edges", std::move(edges));
        }
    }
    if (it.kind == me::Kind::Wall) v.set("top", json::Value::from_real(real(it.top)));
    if (it.kind == me::Kind::Foliage) v.set("foliage_kind", json::Value::from_integer(it.number));
    if (it.kind == me::Kind::Room) v.set("room", json::Value::from_integer(it.number));
    if (it.kind == me::Kind::Weather) {
        v.set("weather_kind", json::Value::from_string(it.detail));
        v.set("openings", json::Value::from_integer(static_cast<std::int64_t>(it.openings.size())));
        v.set("enabled", json::Value::from_bool(it.enabled));
    }
    if (it.kind == me::Kind::Camera) {
        v.set("camera_kind", json::Value::from_string(it.detail));
        if (it.look_at) v.set("look_at", vec(*it.look_at));
        if (it.road) {
            json::Value road = json::Value::empty_array();
            for (const double n : *it.road) road.array_mut().push_back(json::Value::from_real(real(n)));
            v.set("road_area", std::move(road));
        }
        // The numbers and switches of its record, by their keys in mod_cameras.json.
        json::Value values = json::Value::empty_object();
        for (const auto& [name, value] : it.numbers) values.set(name, json::Value::from_real(real(value)));
        v.set("values", std::move(values));
        if (!it.story.empty()) v.set("story", json::Value::from_string(it.story));
    }
    return v;
}

json::Value box_json(const Box& box) {
    json::Value v = json::Value::empty_object();
    v.set("min", vec(box.lo));
    v.set("max", vec(box.hi));
    return v;
}

ToolResult made(const std::vector<std::string>& keys) {
    json::Value v = json::Value::empty_object();
    v.set("keys", strings(keys));
    return answer(std::move(v));
}

std::optional<std::vector<std::uint8_t>> read_bytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void wait_for(std::function<std::optional<ToolResult>()> ask) {
    s_waiting = Waiting{std::move(ask), 0, s_console_call};
}

// The editor open on the map again, some frames after `frames` began counting (a reload closes it for a while).
std::function<bool()> settled() {
    return [frames = 0]() mutable { return ++frames > 8 && active() && doc() != nullptr; };
}

// --- the tools ---

using Run = std::optional<ToolResult> (*)(const json::Value& args);

struct Entry {
    std::string name;
    std::string description;
    std::string properties;  // the members of the input schema's "properties"
    std::string required;    // names in quotes, separated by commas
    Run run;
    bool needs_document;
};

std::optional<ToolResult> t_get_scene(const json::Value&) {
    const State& s = state();
    json::Value v = json::Value::empty_object();
    v.set("map", json::Value::from_string(s.map));
    v.set("area", json::Value::from_string(s.area));
    v.set("mod", json::Value::from_string(s.mod_id));
    v.set("editor_open", json::Value::from_bool(active()));
    json::Value items = json::Value::empty_array();
    bool dirty = false;
    if (const me::Document* d = doc()) {
        for (const me::Item& it : d->items()) items.array_mut().push_back(item_json(it));
        dirty = d->dirty();
        v.set("patches", strings(d->patches()));
        v.set("undo_steps", json::Value::from_integer(static_cast<std::int64_t>(d->undo_count())));
    }
    v.set("unsaved", json::Value::from_bool(dirty));
    v.set("items", std::move(items));
    v.set("selection", strings(s.selection));
    v.set("game_pieces", json::Value::from_integer(static_cast<std::int64_t>(s.pieces.size())));
    v.set("units", json::Value::from_string("metres; x right, y down (up is negative), z forward; degrees"));
    return answer(std::move(v));
}

std::optional<ToolResult> t_list_maps(const json::Value&) {
    std::vector<std::string> maps;
    for (int i = 0; i < MapManifest_Count(); ++i)
        if (const char* name = MapManifest_Name(i)) maps.emplace_back(name);
    json::Value v = json::Value::empty_object();
    v.set("maps", strings(maps));
    v.set("loaded", json::Value::from_string(state().map));
    return answer(std::move(v));
}

std::optional<ToolResult> t_list_models(const json::Value& args) {
    std::string map = text(args, "map");
    if (map.empty()) map = state().map;
    const std::string filter = text(args, "filter");
    const auto limit = static_cast<std::size_t>(std::clamp(number(args, "limit").value_or(200.0), 1.0, 5000.0));
    const auto ask = [map, filter, limit]() -> std::optional<ToolResult> {
        std::string area;
        const std::vector<std::string> names = models_of_map(map, &area);
        if (names.empty()) return std::nullopt;  // read at the next update
        std::vector<std::string> shown;
        std::size_t matching = 0;
        for (const std::string& name : names) {
            if (!filter.empty() && name.find(filter) == std::string::npos) continue;
            if (++matching <= limit) shown.push_back(name);
        }
        json::Value v = json::Value::empty_object();
        v.set("map", json::Value::from_string(map));
        v.set("area", json::Value::from_string(area));
        v.set("matching", json::Value::from_integer(static_cast<std::int64_t>(matching)));
        v.set("models", strings(shown));
        v.set("note", json::Value::from_string("a name is <root>/<model>; a root named like a cell (the area and four "
                                               "digits) is place_model's \"cell\", any other root is left out"));
        return answer(std::move(v));
    };
    if (std::optional<ToolResult> now = ask()) return now;
    wait_for(ask);
    return std::nullopt;
}

std::optional<ToolResult> t_list_pieces(const json::Value& args) {
    const State& s = state();
    const std::optional<me::Vec3> near = vec3(args, "near");
    const double radius = number(args, "radius").value_or(20.0);
    const std::string filter = text(args, "filter");
    const auto limit = static_cast<std::size_t>(std::clamp(number(args, "limit").value_or(200.0), 1.0, 5000.0));
    json::Value list = json::Value::empty_array();
    std::size_t matching = 0;
    for (const Piece& piece : s.pieces) {
        if (!filter.empty() && piece.key.find(filter) == std::string::npos) continue;
        if (near) {
            const double dx = piece.at.position[0] - (*near)[0], dz = piece.at.position[2] - (*near)[2];
            if (std::hypot(dx, dz) > radius) continue;
        }
        if (++matching > limit) continue;
        json::Value v = json::Value::empty_object();
        v.set("key", json::Value::from_string(piece.key));
        v.set("map", json::Value::from_string(s.map));
        v.set("cell", json::Value::from_string(piece.at.cell));
        v.set("model", json::Value::from_string(piece.at.model));
        v.set("position", vec(piece.at.position));
        v.set("yaw", json::Value::from_real(real(piece.at.yaw)));
        list.array_mut().push_back(std::move(v));
    }
    json::Value v = json::Value::empty_object();
    v.set("matching", json::Value::from_integer(static_cast<std::int64_t>(matching)));
    v.set("pieces", std::move(list));
    return answer(std::move(v));
}

std::optional<ToolResult> t_open_map(const json::Value& args) {
    const std::string map = text(args, "map");
    bool known = false;
    for (int i = 0; i < MapManifest_Count(); ++i)
        if (const char* name = MapManifest_Name(i)) known = known || map == name;
    if (!known) return fail("no map " + map + " (list_maps)");
    if (map == state().map) return say("map " + map + " is loaded");
    warp_to_map(map);
    reopen_after_load();
    wait_for([map, ready = settled()]() mutable -> std::optional<ToolResult> {
        if (!ready() || state().map != map) return std::nullopt;
        return say("map " + map + " is loaded");
    });
    return std::nullopt;
}

std::optional<ToolResult> t_place_model(const json::Value& args) {
    me::ModelSource source;
    source.file = text(args, "file");
    source.map = text(args, "map");
    source.model = text(args, "model");
    source.cell = text(args, "cell");
    if (source.file.empty()) {
        if (source.model.empty())
            return fail("give \"model\" (with \"map\", and \"cell\" for a cell's model) or \"file\"");
        if (source.map.empty()) source.map = state().map;
    } else {
        source.map.clear();
        source.model.clear();
        source.cell.clear();
    }
    source.scale = number(args, "scale").value_or(1.0);
    source.mirror = flag(args, "mirror", false);
    const std::optional<me::Vec3> position = vec3(args, "position");
    if (!position) return fail("give \"position\": [x, y, z] in metres");
    const auto added = doc()->add_model(source, *position, vec3(args, "rotation").value_or(me::Vec3{}));
    if (!added) return fail(added.error());
    return made({added.value()});
}

std::optional<ToolResult> t_set_transform(const json::Value& args) {
    const std::string key = text(args, "key");
    me::Document& d = *doc();
    if (d.find(key) == nullptr) return fail("no " + key + " in the mod's things of this map");
    std::string failed;
    d.begin("set transform");
    if (const auto p = vec3(args, "position"))
        if (const Result<void> done = d.set_position(key, *p); !done) failed = done.error();
    if (const auto r = vec3(args, "rotation"))
        if (const Result<void> done = d.set_rotation(key, *r); !done) failed = done.error();
    if (const auto scale = number(args, "scale"))
        if (const Result<void> done = d.set_scale(key, *scale); !done) failed = done.error();
    d.commit();
    if (!failed.empty()) return fail(failed);
    return answer(item_json(*d.find(key)));
}

std::optional<ToolResult> t_translate(const json::Value& args) {
    const std::optional<me::Vec3> delta = vec3(args, "delta");
    if (!delta) return fail("give \"delta\": [x, y, z] in metres");
    me::Document& d = *doc();
    std::string failed;
    std::vector<std::string> moved;
    d.begin("move");
    for (const std::string& key : keys_of(args)) {
        if (const Result<void> done = d.translate(key, *delta); !done) {
            failed = done.error();
        } else {
            moved.push_back(key);
        }
    }
    d.commit();
    if (moved.empty()) return fail(failed.empty() ? "nothing to move" : failed);
    return made(moved);
}

std::optional<ToolResult> t_rotate(const json::Value& args) {
    const std::optional<double> degrees = number(args, "degrees");
    if (!degrees) return fail("give \"degrees\" (about the vertical)");
    me::Document& d = *doc();
    const std::vector<std::string> keys = keys_of(args);
    me::Vec3 pivot{};
    int count = 0;
    for (const std::string& key : keys)
        if (const me::Item* it = d.find(key)) {
            for (std::size_t k = 0; k < 3; ++k) pivot[k] += it->position[k];
            ++count;
        }
    if (count == 0) return fail("nothing to turn");
    for (double& k : pivot) k /= count;
    if (const auto given = vec3(args, "pivot")) pivot = *given;
    d.begin("rotate");
    for (const std::string& key : keys) (void)d.rotate_y(key, pivot[0], pivot[2], *degrees);
    d.commit();
    return made(keys);
}

std::optional<ToolResult> t_scale(const json::Value& args) {
    const std::optional<double> factor = number(args, "factor");
    if (!factor || *factor <= 0.0) return fail("give \"factor\" above 0");
    me::Document& d = *doc();
    const std::vector<std::string> keys = keys_of(args);
    std::string failed;
    d.begin("scale");
    for (const std::string& key : keys) {
        const me::Item* it = d.find(key);
        if (it == nullptr) continue;
        if (const Result<void> done = d.scale(key, *factor, {it->position[0], it->position[2]}); !done)
            failed = done.error();
    }
    d.commit();
    return failed.empty() ? made(keys) : fail(failed);
}

std::optional<ToolResult> t_mirror(const json::Value& args) {
    const std::vector<std::string> keys = keys_of(args);
    const std::string axis = text(args, "axis");
    const Result<void> done = mirror_keys(keys, axis == "z" ? 2 : axis == "y" ? 1 : 0, vec3(args, "about"));
    return done ? made(keys) : fail(done.error());
}

std::optional<ToolResult> t_duplicate(const json::Value& args) {
    const auto copies = duplicate_keys(keys_of(args), vec3(args, "offset").value_or(me::Vec3{state().step, 0.0, 0.0}));
    return copies ? made(copies.value()) : fail(copies.error());
}

std::optional<ToolResult> t_delete(const json::Value& args) {
    const std::vector<std::string> keys = keys_of(args);
    const Result<void> done = remove_keys(keys);
    return done ? made(keys) : fail(done.error());
}

std::optional<ToolResult> t_copy(const json::Value& args) {
    copy_keys(keys_of(args));
    return say(std::to_string(state().clipboard.size()) + " in the clipboard; it stays while another map is opened");
}

std::optional<ToolResult> t_paste(const json::Value& args) {
    std::optional<me::Vec3> position = vec3(args, "position");
    if (!position) {
        // The ground under the camera.
        const Vec3 eye = camera_position();
        Vec3 hit;
        position =
            ray_surface(eye, {0.0, 1.0, 0.0}, &hit) ? me::Vec3{hit.x, hit.y, hit.z} : me::Vec3{eye.x, eye.y, eye.z};
    }
    const auto pasted = paste_at(*position);
    return pasted ? made(pasted.value()) : fail(pasted.error());
}

std::optional<ToolResult> t_add_floor(const json::Value& args) {
    const json::Value* a = args.find("a");
    const json::Value* b = args.find("b");
    const std::optional<me::Point> pa = a != nullptr ? point_of(*a) : std::nullopt;
    const std::optional<me::Point> pb = b != nullptr ? point_of(*b) : std::nullopt;
    const std::optional<double> y = number(args, "y");
    if (!pa || !pb || !y)
        return fail("give \"a\": [x, z], \"b\": [x, z] (opposite corners) and \"y\" (the height, up is negative)");
    me::Document& d = *doc();
    d.begin("add floor");
    const auto added = d.add_floor(*pa, *pb, *y);
    if (added)
        if (const auto ground = number(args, "ground")) (void)d.set_number(added.value(), "ground", *ground);
    d.commit();
    return added ? made({added.value()}) : fail(added.error());
}

std::optional<ToolResult> t_add_wall(const json::Value& args) {
    const std::optional<std::vector<me::Point>> points = points_of(args, "points");
    if (!points || points->size() < 2) return fail("give \"points\": [[x, z], [x, z], ...], two or more");
    const auto added = doc()->add_wall(*points, number(args, "top").value_or(-2.5));
    return added ? made({added.value()}) : fail(added.error());
}

std::optional<ToolResult> t_set_points(const json::Value& args) {
    const std::string key = text(args, "key");
    const std::optional<std::vector<me::Point>> points = points_of(args, "points");
    if (!points) return fail("give \"points\": [[x, z], ...]");
    const Result<void> done = doc()->set_points(key, *points);
    if (!done) return fail(done.error());
    return answer(item_json(*doc()->find(key)));
}

std::optional<ToolResult> t_set_number(const json::Value& args) {
    const std::string key = text(args, "key");
    const std::optional<double> value = number(args, "value");
    if (!value) return fail("give \"value\"");
    const Result<void> done = doc()->set_number(key, text(args, "field"), *value);
    if (!done) return fail(done.error());
    return answer(item_json(*doc()->find(key)));
}

std::optional<ToolResult> t_select(const json::Value& args) {
    std::vector<std::string> keys;
    if (const json::Value* list = args.find("keys"); list != nullptr && list->is_array())
        for (const json::Value& k : list->array())
            if (k.is_string() && (doc()->find(k.string()) != nullptr || find_piece(k.string()) != nullptr ||
                                  marker_of(k.string()).has_value()))
                keys.push_back(k.string());
    select(keys);
    return made(keys);
}

// --- what the map and its scripts react to, rooms, the save target ---

std::optional<ToolResult> t_list_markers(const json::Value& args) {
    const std::string kind = text(args, "kind");
    const std::string filter = text(args, "filter");
    json::Value list = json::Value::empty_array();
    for (const MapMarker& m : map_markers()) {
        if (!kind.empty() && m.kind != kind) continue;
        if (!filter.empty() && m.label.find(filter) == std::string::npos) continue;
        json::Value row = json::Value::empty_object();
        row.set("key", json::Value::from_string("map:" + m.kind + ":" + std::to_string(m.index)));
        row.set("kind", json::Value::from_string(m.kind));
        row.set("label", json::Value::from_string(m.label));
        json::Value at = json::Value::empty_array();
        for (const double v : {m.pos.x, m.pos.y, m.pos.z}) at.array_mut().push_back(json::Value::from_real(v));
        row.set("position", std::move(at));
        if (m.area) {
            json::Value area = json::Value::empty_array();
            for (const double v : {m.min_x, m.max_x, m.min_z, m.max_z})
                area.array_mut().push_back(json::Value::from_real(v));
            row.set("area", std::move(area));
        }
        if (m.radius > 0) row.set("radius", json::Value::from_real(m.radius));
        if (m.script) row.set("script", json::Value::from_bool(true));
        if (!m.id.empty()) row.set("id", json::Value::from_string(m.id));
        if (!m.origin.empty()) row.set("made_by", json::Value::from_string(m.origin));
        list.array_mut().push_back(std::move(row));
    }
    json::Value out = json::Value::empty_object();
    out.set("markers", std::move(list));
    return answer(std::move(out));
}

std::optional<ToolResult> t_list_rooms(const json::Value&) {
    json::Value list = json::Value::empty_array();
    for (const RoomStop& stop : room_stops()) {
        json::Value row = json::Value::empty_object();
        row.set("room", json::Value::from_integer(stop.room));
        row.set("point", json::Value::from_integer(stop.point));
        row.set("x", json::Value::from_real(stop.x));
        row.set("z", json::Value::from_real(stop.z));
        list.array_mut().push_back(std::move(row));
    }
    json::Value out = json::Value::empty_object();
    out.set("rooms", std::move(list));
    out.set("isolated", json::Value::from_integer(state().isolate_room));
    return answer(std::move(out));
}

std::optional<ToolResult> t_room(const json::Value& args) {
    State& s = state();
    if (const std::optional<double> step = number(args, "step")) step_room(*step < 0 ? -1 : 1);
    if (const std::optional<double> isolate = number(args, "isolate")) s.isolate_room = static_cast<int>(*isolate);
    return say(s.status + (s.isolate_room != 0 ? "; only room " + std::to_string(s.isolate_room) + " is shown" : ""));
}

std::optional<ToolResult> t_hide_piece(const json::Value& args) {
    const std::string key = text(args, "key");
    if (find_piece(key) == nullptr) return fail("give \"key\": a piece of list_pieces (\"game:<cell>/<model>#<n>\")");
    doc()->begin("hide " + key.substr(5));
    std::vector<std::string> keys;
    if (args.find("copy") != nullptr && args.find("copy")->is_bool() && args.find("copy")->boolean()) {
        const Result<std::string> copy = mesh_from_model(key);
        if (!copy) {
            doc()->commit();
            return fail(copy.error());
        }
        keys.push_back(copy.value());
    }
    const Result<void> hidden = hide_piece(key);
    doc()->commit();
    if (!hidden) return fail(hidden.error());
    return made(keys);
}

std::optional<ToolResult> t_add_camera(const json::Value& args) {
    const std::optional<std::vector<me::Point>> zone = points_of(args, "zone");
    if (!zone || zone->size() != 2) return fail("give \"zone\": [[x, z], [x, z]] (opposite corners)");
    const std::optional<me::Vec3> position = vec3(args, "position");
    const std::optional<me::Vec3> look_at = vec3(args, "look_at");
    if (position.has_value() != look_at.has_value())
        return fail("a fixed camera takes both \"position\" and \"look_at\"; a follow zone takes neither");
    const auto added = doc()->add_camera((*zone)[0], (*zone)[1], position.has_value(), position.value_or(me::Vec3{}),
                                         look_at.value_or(me::Vec3{}));
    return added ? made({added.value()}) : fail(added.error());
}

std::optional<ToolResult> t_add_room(const json::Value& args) {
    const std::optional<std::vector<me::Point>> zone = points_of(args, "zone");
    const std::optional<double> room = number(args, "room");
    if (!zone || zone->size() != 2 || !room) return fail("give \"zone\": [[x, z], [x, z]] and \"room\" (1..255)");
    const auto added = doc()->add_room((*zone)[0], (*zone)[1], static_cast<int>(*room));
    return added ? made({added.value()}) : fail(added.error());
}

std::optional<ToolResult> t_add_event(const json::Value& args) {
    const json::Value* at = args.find("at");
    const std::optional<me::Point> point = at != nullptr ? point_of(*at) : std::nullopt;
    if (!point) return fail("give \"at\": [x, z]");
    const auto added = doc()->add_event(*point, number(args, "half").value_or(1.0));
    return added ? made({added.value()}) : fail(added.error());
}

std::optional<ToolResult> t_set_triple(const json::Value& args) {
    const std::optional<me::Vec3> value = vec3(args, "value");
    const std::string field = text(args, "field");
    if (!value || (field != "position" && field != "look_at"))
        return fail("give \"key\", \"field\" (position or look_at) and \"value\": [x, y, z]");
    const Result<void> set = doc()->set_triple(text(args, "key"), field, *value);
    return set ? say("set") : fail(set.error());
}

std::optional<ToolResult> t_look_through(const json::Value& args) {
    const Result<void> looked = look_through(text(args, "key"));
    return looked ? say(state().status) : fail(looked.error());
}

std::optional<std::array<double, 4>> box_of(const json::Value& args, std::string_view key) {
    const json::Value* v = args.find(key);
    if (v == nullptr || !v->is_array() || v->array().size() != 4) return std::nullopt;
    std::array<double, 4> out{};
    for (std::size_t i = 0; i < 4; ++i) {
        if (!v->array()[i].is_number()) return std::nullopt;
        out[i] = v->array()[i].number();
    }
    return out;
}

std::optional<ToolResult> t_add_camera_zone(const json::Value& args) {
    const std::optional<std::vector<me::Point>> corners = points_of(args, "zone");
    if (!corners || corners->size() != 2)
        return fail("give \"zone\": [[x, z], [x, z]] (opposite corners) and \"preset\" (street, room, rail, shot)");
    const me::Point &a = (*corners)[0], &b = (*corners)[1];
    const std::optional<std::array<double, 4>> zone = std::array<double, 4>{
        std::min(a[0], b[0]), std::max(a[0], b[0]), std::min(a[1], b[1]), std::max(a[1], b[1])};
    std::optional<CameraShot> shot;
    if (const std::optional<me::Vec3> eye = vec3(args, "eye"))
        shot = CameraShot{*eye, number(args, "yaw").value_or(0.0), number(args, "pitch").value_or(0.0)};
    const double ground = number(args, "ground")
                              .value_or(ground_height(((*zone)[0] + (*zone)[1]) * 0.5, ((*zone)[2] + (*zone)[3]) * 0.5)
                                            .value_or(0.0));
    const auto added = add_camera_preset(text(args, "preset").empty() ? "street" : text(args, "preset"), *zone, ground,
                                         text(args, "name"), shot);
    return added ? made({added.value()}) : fail(added.error());
}

std::optional<ToolResult> t_set_camera_zone(const json::Value& args) {
    static constexpr std::string_view kNumbers[] = {"flags",       "area_size",      "road_type",  "move_y",
                                                    "camera_move", "road_max_y",     "road_min_y", "watch_offset_y",
                                                    "lens_flare",  "fix_angle_x",    "fix_angle_y", "follow",
                                                    "projection"};
    const std::string key = text(args, "key");
    me::Document& d = *doc();
    const me::Item* it = d.find(key);
    if (it == nullptr || it->kind != me::Kind::Camera) return fail("give \"key\": a camera zone of the mod");
    Result<void> done = Result<void>::ok();
    d.begin_group("set camera zone");
    const auto step = [&done](const Result<void>& r) {
        if (done && !r) done = r;
    };
    if (const std::string kind = text(args, "kind"); !kind.empty())
        step(d.set_camera_kind(
            key, kind,
            vec3(args, "position").value_or(me::Vec3{camera_position().x, camera_position().y, camera_position().z})));
    for (const char* box : {"switch_area", "road_area"})
        if (const auto area = box_of(args, box)) step(d.set_area(key, box, *area));
    for (const std::string_view name : kNumbers)
        if (const std::optional<double> v = number(args, name)) step(d.set_number(key, name, *v));
    for (const char* triple : {"position", "look_at"})
        if (const auto v = vec3(args, triple)) step(d.set_triple(key, triple, *v));
    for (const char* name : {"cut", "enabled"})
        if (const json::Value* v = args.find(name); v != nullptr) step(d.set_switch(key, name, flag(args, name, true)));
    if (const json::Value* story = args.find("story"); story != nullptr && story->is_string())
        step(d.set_text(key, "story", story->string()));
    if (const json::Value* clear = args.find("clear"); clear != nullptr && clear->is_array())
        for (const json::Value& name : clear->array())
            if (name.is_string()) step(d.erase_field(key, name.string()));
    d.end_group();
    if (!done) return fail(done.error());
    json::Value out = json::Value::empty_object();
    out.set("record", json::Value::from_string(d.record_text(key)));
    return answer(std::move(out));
}

std::optional<ToolResult> t_list_game_cameras(const json::Value& args) {
    const json::Value* near = args.find("near");
    const std::optional<me::Point> at = near != nullptr ? point_of(*near) : std::nullopt;
    const double radius = number(args, "radius").value_or(40.0);
    json::Value list = json::Value::empty_array();
    for (const GameCameraRow& row : game_camera_rows()) {
        const me::Point mid{(row.zone[0] + row.zone[1]) * 0.5, (row.zone[2] + row.zone[3]) * 0.5};
        if (at && std::hypot(mid[0] - (*at)[0], mid[1] - (*at)[1]) > radius) continue;
        json::Value v = json::Value::empty_object();
        v.set("index", json::Value::from_integer(row.index));
        json::Value zone = json::Value::empty_array();
        for (const double n : row.zone) zone.array_mut().push_back(json::Value::from_real(real(n)));
        v.set("switch_area", std::move(zone));
        v.set("what", json::Value::from_string(row.words));
        list.array_mut().push_back(std::move(v));
    }
    json::Value out = json::Value::empty_object();
    out.set("cameras", std::move(list));
    return answer(std::move(out));
}

std::optional<ToolResult> t_copy_game_camera(const json::Value& args) {
    const std::optional<double> index = number(args, "index");
    if (!index) return fail("give \"index\": the number of a zone of the map (list_game_cameras)");
    const json::Value* to = args.find("to");
    const auto added =
        copy_game_camera(static_cast<int>(*index), to != nullptr ? point_of(*to) : std::nullopt, text(args, "name"));
    return added ? made({added.value()}) : fail(added.error());
}

std::optional<ToolResult> t_preview_camera(const json::Value& args) {
    if (flag(args, "end", false)) {
        camera_preview_end();
        return say("the view is the editor's again");
    }
    std::optional<me::Vec3> at = vec3(args, "at");
    if (!at) {
        const me::Item* it = doc()->find(text(args, "key"));
        if (it == nullptr || it->kind != me::Kind::Camera || it->points.size() != 2)
            return fail("give \"at\": [x, y, z] (where the character stands) or \"key\": a camera zone of the mod");
        at = me::Vec3{(it->points[0][0] + it->points[1][0]) * 0.5, 0.0, (it->points[0][1] + it->points[1][1]) * 0.5};
    }
    const Result<void> started = camera_preview(*at, number(args, "facing").value_or(0.0));
    if (!started) return fail(started.error());
    wait_for([]() -> std::optional<ToolResult> {
        const CameraPreviewState p = camera_preview_state();
        if (!p.problem.empty()) return fail(p.problem);
        if (!p.settled) return std::nullopt;
        json::Value out = json::Value::empty_object();
        out.set("character", vec(p.at));
        out.set("facing", json::Value::from_real(real(p.facing)));
        out.set("camera", json::Value::from_string(p.zone));
        out.set("eye", vec(p.eye));
        out.set("yaw", json::Value::from_real(real(p.yaw)));
        out.set("pitch", json::Value::from_real(real(p.pitch)));
        if (p.zones_unused)
            out.set("note", json::Value::from_string("the game's control_style is not classic: in play the camera "
                                                     "turns with the mouse and does not use camera zones"));
        return answer(std::move(out));
    });
    return std::nullopt;
}

std::optional<ToolResult> t_collision_from_faces(const json::Value& args) {
    State& s = state();
    if (const std::string key = text(args, "key"); !key.empty())
        if (const Result<void> opened = edit_mesh(key, Element::Face); !opened) return fail(opened.error());
    if (const MeshSession* session = edit_session()) {
        const int count = static_cast<int>(session->history.mesh().faces.size());
        if (const json::Value* list = args.find("faces"); list != nullptr && list->is_array()) {
            s.faces.clear();
            for (const json::Value& f : list->array())
                if (f.is_number() && f.number() >= 0 && f.number() < count)
                    s.faces.insert(static_cast<int>(f.number()));
        } else if (const json::Value* all = args.find("all"); all != nullptr && all->is_bool() && all->boolean()) {
            s.faces.clear();
            for (int f = 0; f < count; ++f) s.faces.insert(f);
        }
    }
    const std::string what = text(args, "what");
    const Result<std::string> made_of = what == "ramp" ? ramp_from_faces()
                                                       : collision_from_faces(what == "floors"  ? 1
                                                                              : what == "walls" ? 2
                                                                                                : 0);
    return made_of ? say(made_of.value()) : fail(made_of.error());
}

std::optional<ToolResult> t_collision_from_model(const json::Value& args) {
    std::vector<std::string> keys;
    if (const json::Value* list = args.find("keys"); list != nullptr && list->is_array()) {
        for (const json::Value& k : list->array())
            if (k.is_string()) keys.push_back(k.string());
        select(keys);
    } else {
        for (const std::string& key : state().selection)
            if (const me::Item* it = doc()->find(key); it != nullptr && it->kind == me::Kind::Model)
                keys.push_back(key);
    }
    if (const MeshSession* session = edit_session(); session != nullptr && flag(args, "all_faces", false)) {
        state().faces.clear();
        for (int f = 0; f < static_cast<int>(session->history.mesh().faces.size()); ++f) state().faces.insert(f);
    }
    sh::devtools::collision_gen::Options& o = collision_options();
    o.floors = flag(args, "floors", true);
    o.ramps = flag(args, "ramps", true);
    o.stairs = flag(args, "stairs", o.stairs);
    o.walls = flag(args, "walls", true);
    o.drop_edges = flag(args, "drop_edges", o.drop_edges);
    o.unreachable = flag(args, "unreachable", o.unreachable);
    o.tolerance = number(args, "tolerance").value_or(o.tolerance);
    o.max_slope_degrees = number(args, "max_slope").value_or(o.max_slope_degrees);
    o.min_area = number(args, "min_area").value_or(o.min_area);
    o.thin_walls = number(args, "thin_walls").value_or(o.thin_walls);
    const Result<std::string> made =
        collision_from_models(keys, o, flag(args, "apply", false), flag(args, "selected_faces", false));
    return made ? say(made.value()) : fail(made.error());
}

std::optional<ToolResult> t_save_target(const json::Value& args) {
    State& s = state();
    if (const json::Value* sync = args.find("sync_to"); sync != nullptr && sync->is_string()) {
        s.sync_to = sync->string();
        save_editor_settings();
    }
    if (const std::string detach = text(args, "detach"); !detach.empty()) {
        bool found = false;
        for (int i = 0; i < me::Document::kFiles; ++i)
            if (doc()->relative(i) == detach && !doc()->generated_by(i).empty()) {
                doc()->detach_generated(i);
                found = true;
            }
        if (!found) return fail(detach + " carries no generator's mark the editor can take out of a JSON file");
    }
    json::Value out = json::Value::empty_object();
    out.set("saves_to", json::Value::from_string(s.mod_root.string()));
    out.set("sync_to", json::Value::from_string(s.sync_to));
    json::Value generated = json::Value::empty_array();
    for (const auto& [file, script] : generated_files()) {
        json::Value row = json::Value::empty_object();
        row.set("file", json::Value::from_string(file));
        row.set("generated_by", json::Value::from_string(script));
        generated.array_mut().push_back(std::move(row));
    }
    out.set("generated", std::move(generated));
    return answer(std::move(out));
}

std::optional<ToolResult> t_get_bounds(const json::Value& args) {
    const std::vector<std::string> keys = keys_of(args);
    if (keys.empty()) return fail("give \"keys\" or select something");
    // A model's box needs its mesh, read at the next update.
    for (const std::string& key : keys) (void)world_box(key);
    wait_for([keys, frames = 0]() mutable -> std::optional<ToolResult> {
        if (++frames < 3) return std::nullopt;
        json::Value list = json::Value::empty_array();
        for (const std::string& key : keys) {
            const Box box = world_box(key);
            if (!box.known) continue;
            json::Value v = box_json(box);
            v.set("key", json::Value::from_string(key));
            list.array_mut().push_back(std::move(v));
        }
        json::Value v = json::Value::empty_object();
        v.set("bounds", std::move(list));
        return answer(std::move(v));
    });
    return std::nullopt;
}

// The ground the game gives a character along a line: how a staircase's floor is checked without walking it.
std::optional<ToolResult> t_ground_at(const json::Value& args) {
    const std::optional<me::Vec3> from = vec3(args, "from");
    if (!from) return fail("'from' is [x, y, z] in metres (y is not used)");
    const me::Vec3 to = vec3(args, "to").value_or(*from);
    const int steps = std::clamp(static_cast<int>(number(args, "steps").value_or(1.0)), 1, 200);
    json::Value list = json::Value::empty_array();
    for (int i = 0; i <= steps; ++i) {
        const double t = static_cast<double>(i) / steps;
        const double x = (*from)[0] + (to[0] - (*from)[0]) * t, z = (*from)[2] + (to[2] - (*from)[2]) * t;
        json::Value row = json::Value::empty_object();
        row.set("x", json::Value::from_real(std::round(x * 1000.0) / 1000.0));
        row.set("z", json::Value::from_real(std::round(z * 1000.0) / 1000.0));
        if (const std::optional<double> y = ground_height(x, z))
            row.set("y", json::Value::from_real(std::round(*y * 1000.0) / 1000.0));
        list.array_mut().push_back(std::move(row));
        if (vec3(args, "to") == std::nullopt) break;
    }
    json::Value v = json::Value::empty_object();
    v.set("ground", std::move(list));
    return answer(std::move(v));
}

std::optional<ToolResult> t_raycast(const json::Value& args) {
    const std::optional<me::Vec3> origin = vec3(args, "origin");
    std::optional<me::Vec3> direction = vec3(args, "direction");
    if (const auto target = vec3(args, "toward"); target && origin)
        direction = me::Vec3{(*target)[0] - (*origin)[0], (*target)[1] - (*origin)[1], (*target)[2] - (*origin)[2]};
    if (!origin || !direction)
        return fail("give \"origin\" and \"direction\" (or \"toward\"), each [x, y, z]; down is [0, 1, 0]");
    const double len = std::sqrt((*direction)[0] * (*direction)[0] + (*direction)[1] * (*direction)[1] +
                                 (*direction)[2] * (*direction)[2]);
    if (len < 1e-9) return fail("the direction has no length");
    Vec3 hit;
    const bool met = ray_surface({(*origin)[0], (*origin)[1], (*origin)[2]},
                                 {(*direction)[0] / len, (*direction)[1] / len, (*direction)[2] / len}, &hit,
                                 number(args, "reach").value_or(400.0));
    json::Value v = json::Value::empty_object();
    v.set("hit", json::Value::from_bool(met));
    if (met) {
        const me::Vec3 p{hit.x, hit.y, hit.z};
        v.set("point", vec(p));
        v.set("q12", json::Value::from_string(me::point_lua(p)));
    }
    v.set("note", json::Value::from_string("the ray meets the drawn geometry of the loaded cells near the camera"));
    return answer(std::move(v));
}

json::Value camera_json() {
    const Vec3 eye = camera_position();
    double yaw = 0, pitch = 0;
    camera_angles(&yaw, &pitch);
    json::Value v = json::Value::empty_object();
    v.set("position", vec({eye.x, eye.y, eye.z}));
    v.set("yaw", json::Value::from_real(real(yaw)));
    v.set("pitch", json::Value::from_real(real(pitch)));
    v.set("lens", json::Value::from_real(state().lens));
    return v;
}

std::optional<ToolResult> t_set_camera(const json::Value& args) {
    if (const std::string view = text(args, "view"); !view.empty()) {
        if (view != "top" && view != "front" && view != "side" && view != "free")
            return fail("a view is top, front, side or free");
        if (const json::Value* keys = args.find("keys"); keys != nullptr) select(keys_of(args));
        set_view(view);
    } else if (args.find("focus") != nullptr || args.find("keys") != nullptr) {
        focus_on(keys_of(args));
    } else if (const auto position = vec3(args, "position")) {
        double yaw = number(args, "yaw").value_or(0.0), pitch = number(args, "pitch").value_or(0.0);
        if (const auto target = vec3(args, "look_at")) {
            const double dx = (*target)[0] - (*position)[0], dy = (*target)[1] - (*position)[1],
                         dz = (*target)[2] - (*position)[2];
            yaw = std::atan2(dx, dz) * 180.0 / 3.14159265358979323846;
            pitch = std::atan2(dy, std::hypot(dx, dz)) * 180.0 / 3.14159265358979323846;
        }
        place_camera({(*position)[0], (*position)[1], (*position)[2]}, yaw, pitch);
    } else if (number(args, "lens").has_value()) {
        // The lens alone, below.
    } else {
        return answer(camera_json());
    }
    if (const auto lens = number(args, "lens")) state().lens = static_cast<float>(std::clamp(*lens, 1.0, 16.0));
    // The camera moves at the next update: the answer says where it then is.
    wait_for([frames = 0]() mutable -> std::optional<ToolResult> {
        if (++frames < 3) return std::nullopt;
        return answer(camera_json());
    });
    return std::nullopt;
}

std::optional<ToolResult> t_set_view_option(const json::Value& args) {
    ViewerSettings& v = viewer();
    State& s = state();
    const auto take = [&args](std::string_view key, const std::function<void(bool)>& set) {
        if (args.find(key) != nullptr) set(flag(args, key, false));
    };
    take("fog", [&v](bool on) { v.fog_off = !on; });
    take("darkness", [&v](bool on) { v.full_bright = !on; });
    take("flashlight", [&v](bool on) { v.flashlight_off = !on; });
    take("game_collision", [&v](bool on) { v.collision_view = on; });
    take("camera_zones", [](bool on) { set_overlay_enabled("map.cameras", on); });
    take("rooms", [](bool on) { set_overlay_enabled("map.rooms", on); });
    take("grid", [&s](bool on) { s.layers.grid = on; });
    take("saved_view", [&s](bool on) { s.layers.saved_view = on; });
    take("weather", [&s](bool on) { s.layers.weather = on; });
    take("player_figure", [&s](bool on) { s.layers.figure = on; });
    if (const auto at = vec3(args, "player_figure_at")) {
        s.layers.figure = true;
        teleport_player((*at)[0], (*at)[2]);
    }
    take("collision_walls", [&s](bool on) { s.layers.walls = on; });
    take("collision_floors", [&s](bool on) { s.layers.floors = on; });
    take("models", [&s](bool on) { s.layers.models = on; });
    take("weather_zones", [&s](bool on) { s.layers.weather_zones = on; });
    take("mesh_lines", [&s](bool on) { s.layers.mesh_wire = on; });
    if (const auto opacity = number(args, "opacity"))
        s.layers.opacity = static_cast<float>(std::clamp(*opacity, 0.1, 1.0));
    take("snap", [&s](bool on) { s.snap = on; });
    if (const auto step = number(args, "step")) s.step = std::clamp(*step, 0.001, 40.0);
    json::Value out = json::Value::empty_object();
    out.set("fog", json::Value::from_bool(!v.fog_off));
    out.set("darkness", json::Value::from_bool(!v.full_bright));
    out.set("flashlight", json::Value::from_bool(!v.flashlight_off));
    out.set("game_collision", json::Value::from_bool(v.collision_view));
    out.set("grid", json::Value::from_bool(s.layers.grid));
    out.set("weather", json::Value::from_bool(s.layers.weather));
    out.set("player_figure", json::Value::from_bool(s.layers.figure));
    out.set("snap", json::Value::from_bool(s.snap));
    out.set("step", json::Value::from_real(s.step));
    return answer(std::move(out));
}

std::optional<ToolResult> t_screenshot(const json::Value& args) {
    const State& s = state();
    if (!active()) return fail("the editor is not open");
    std::error_code ec;
    const std::filesystem::path folder = s.mod_root / kWorkFolder;
    std::filesystem::create_directories(folder, ec);
    const std::filesystem::path file = folder / "view.png";
    std::filesystem::remove(file, ec);
    const bool with_ui = flag(args, "ui", false);
    wait_for([file, with_ui, frames = 0]() mutable -> std::optional<ToolResult> {
        // A frame first: what a tool before this one changed is then in the picture.
        if (++frames == 2) request_shot(file.string(), with_ui);
        if (frames <= 2 || shot_pending()) return std::nullopt;
        std::optional<std::vector<std::uint8_t>> bytes = read_bytes(file);
        if (!bytes || bytes->empty())
            return frames > 120 ? std::optional<ToolResult>(fail("the picture was not written")) : std::nullopt;
        ToolResult r;
        r.text = "the editor's view" + std::string(with_ui ? " with its panels" : "") + ", saved as " +
                 file.generic_string();
        r.png = std::move(*bytes);
        return r;
    });
    return std::nullopt;
}

std::optional<ToolResult> t_save(const json::Value& args) {
    const bool reload = flag(args, "reload", true);
    const auto saved = save_all(reload);
    if (!saved) return fail(saved.error());
    const std::string said = saved.value();
    if (!reload || said == "nothing to save") return say(said);
    // The running map reads the files again; the answer waits until the editor is open on it again.
    wait_for([said, ready = settled()]() mutable -> std::optional<ToolResult> {
        if (!ready()) return std::nullopt;
        return say(said);
    });
    return std::nullopt;
}

std::optional<ToolResult> t_undo(const json::Value&) {
    const std::string label = editor_undo(false);
    return label.empty() ? fail("nothing to undo") : say("undone: " + label);
}

std::optional<ToolResult> t_redo(const json::Value&) {
    const std::string label = editor_undo(true);
    return label.empty() ? fail("nothing to redo") : say("done again: " + label);
}

std::optional<ToolResult> t_restore_backup(const json::Value& args) {
    const std::string name = text(args, "name");
    const Result<void> done = restore_backup(name);
    if (!done) return fail(done.error());
    wait_for([name, ready = settled()]() mutable -> std::optional<ToolResult> {
        if (!ready()) return std::nullopt;
        return say("restored backup " + name);
    });
    return std::nullopt;
}

std::optional<ToolResult> t_play(const json::Value& args) {
    if (!active()) return fail("the editor is not open");
    const Vec3 eye = camera_position();
    play_from(vec3(args, "position").value_or(me::Vec3{eye.x, eye.y, eye.z}));
    return say("the game runs from there with the mod as saved; F2 or the console command `editor on` comes back");
}

// --- meshes ---

std::vector<int> ints(const json::Value& args, std::string_view key) {
    std::vector<int> out;
    const json::Value* v = args.find(key);
    if (v != nullptr && v->is_number()) out.push_back(static_cast<int>(v->number()));
    if (v != nullptr && v->is_array())
        for (const json::Value& x : v->array())
            if (x.is_number()) out.push_back(static_cast<int>(x.number()));
    return out;
}

json::Value int_list(const std::vector<int>& list) {
    json::Value a = json::Value::empty_array();
    for (const int x : list) a.array_mut().push_back(json::Value::from_integer(x));
    return a;
}

std::vector<mesh::Vec3> corners_of(const json::Value& args, std::string_view key) {
    std::vector<mesh::Vec3> out;
    const json::Value* v = args.find(key);
    if (v == nullptr || !v->is_array()) return out;
    for (const json::Value& p : v->array()) {
        if (!p.is_array() || p.array().size() != 3) return {};
        out.push_back({p.array()[0].number(), p.array()[1].number(), p.array()[2].number()});
    }
    return out;
}

// The mesh a tool names by the key of its placed model; without a key the open one.
MeshSession* mesh_of(const json::Value& args, std::string* key) {
    *key = text(args, "key");
    if (key->empty()) *key = state().edit_key;
    return key->empty() ? nullptr : session_of(*key);
}

std::optional<ToolResult> t_mesh_new(const json::Value& args) {
    State& s = state();
    const me::Vec3 at = vec3(args, "position").value_or(me::Vec3{0, 0, 0});
    const std::string name = text(args, "name");
    const Result<std::string> made_key = new_mesh(at, name.empty() ? "mesh" : name);
    if (!made_key) return fail(made_key.error());
    (void)edit_mesh(made_key.value(), Element::Face);
    json::Value out = json::Value::empty_object();
    out.set("key", json::Value::from_string(made_key.value()));
    out.set("file", json::Value::from_string(session_of(made_key.value())->file));
    (void)s;
    return answer(std::move(out));
}

std::optional<ToolResult> t_copy_into_mod(const json::Value& args) {
    const Result<std::vector<std::string>> copied = copy_into_mod(keys_of(args));
    return copied ? made(copied.value()) : fail(copied.error());
}

std::optional<ToolResult> t_make_unique(const json::Value& args) {
    const json::Value* each = args.find("each");
    const Result<std::string> made =
        make_unique(keys_of(args), text(args, "name"), each != nullptr && each->is_bool() && each->boolean());
    return made ? say(made.value()) : fail(made.error());
}

std::optional<ToolResult> t_mesh_from_model(const json::Value& args) {
    const std::string key = text(args, "key");
    wish_mesh_name(text(args, "name"));
    const Result<std::string> made_key =
        mesh_from_model(key.empty() && !state().selection.empty() ? state().selection.back() : key);
    wish_mesh_name({});
    if (!made_key) return fail(made_key.error());
    const MeshSession* m = session_of(made_key.value());
    json::Value out = json::Value::empty_object();
    out.set("key", json::Value::from_string(made_key.value()));
    out.set("file", json::Value::from_string(m->file));
    out.set("points", json::Value::from_integer(static_cast<std::int64_t>(m->history.mesh().points.size())));
    out.set("faces", json::Value::from_integer(static_cast<std::int64_t>(m->history.mesh().faces.size())));
    return answer(std::move(out));
}

std::optional<ToolResult> t_mesh_edit(const json::Value& args) {
    const std::string part = text(args, "part");
    const Element element = part == "points"  ? Element::Vertex
                            : part == "edges" ? Element::Edge
                            : part == "none"  ? Element::Object
                                              : Element::Face;
    std::string key = text(args, "key");
    if (key.empty())
        key = !state().edit_key.empty() ? state().edit_key
                                        : (state().selection.empty() ? std::string() : state().selection.back());
    wish_mesh_name(text(args, "name"));
    const Result<void> done = edit_mesh(key, element);
    wish_mesh_name({});
    if (!done) return fail(done.error());
    State& s = state();
    if (args.find("faces") != nullptr || args.find("verts") != nullptr || args.find("edges") != nullptr) {
        s.faces.clear();
        s.points.clear();
        s.edges.clear();
        for (const int f : ints(args, "faces")) s.faces.insert(f);
        for (const int p : ints(args, "verts")) s.points.insert(p);
        const std::vector<int> e = ints(args, "edges");
        for (std::size_t i = 0; i + 1 < e.size(); i += 2) s.edges.insert(mesh::edge_of(e[i], e[i + 1]));
    }
    return say(element == Element::Object ? "left the mesh" : "editing " + key);
}

std::optional<ToolResult> t_mesh_get(const json::Value& args) {
    std::string key;
    const MeshSession* m = mesh_of(args, &key);
    if (m == nullptr) return fail("no editable mesh '" + key + "' (mesh_new or mesh_from_model make one)");
    const mesh::Mesh& now = m->history.mesh();
    const me::Item* item = doc()->find(key);
    json::Value out = json::Value::empty_object();
    out.set("key", json::Value::from_string(key));
    out.set("file", json::Value::from_string(m->file));
    out.set("unsaved", json::Value::from_bool(m->history.dirty() || !m->on_disk));
    if (item != nullptr) {
        out.set("position", vec(item->position));
        out.set("rotation", vec(item->rotation));
    }
    out.set("point_count", json::Value::from_integer(static_cast<std::int64_t>(now.points.size())));
    out.set("face_count", json::Value::from_integer(static_cast<std::int64_t>(now.faces.size())));
    json::Value materials = json::Value::empty_array();
    for (const mesh::Material& material : now.materials) {
        json::Value r = json::Value::empty_object();
        r.set("texture", json::Value::from_string(material.texture));
        r.set("palette", json::Value::from_integer(material.palette));
        r.set("texel_center", json::Value::from_bool(material.texel_center));
        materials.array_mut().push_back(std::move(r));
    }
    out.set("materials", std::move(materials));
    if (key == state().edit_key) {
        const State& s = state();
        json::Value selected = json::Value::empty_object();
        selected.set("faces", int_list({s.faces.begin(), s.faces.end()}));
        selected.set("verts", int_list({s.points.begin(), s.points.end()}));
        json::Value edges = json::Value::empty_array();
        for (const mesh::Edge& e : s.edges) edges.array_mut().push_back(int_list({e.first, e.second}));
        selected.set("edges", std::move(edges));
        out.set("selected", std::move(selected));
    }
    const std::size_t limit =
        static_cast<std::size_t>(std::clamp(number(args, "limit").value_or(400.0), 0.0, 100000.0));
    json::Value points = json::Value::empty_array(), faces = json::Value::empty_array();
    for (std::size_t i = 0; i < now.points.size() && i < limit; ++i) points.array_mut().push_back(vec(now.points[i]));
    for (std::size_t i = 0; i < now.faces.size() && i < limit; ++i) {
        const mesh::Face& f = now.faces[i];
        json::Value r = json::Value::empty_object();
        r.set("v", int_list(f.v));
        r.set("material", json::Value::from_integer(f.material));
        if (f.double_sided) r.set("double_sided", json::Value::from_bool(true));
        json::Value uv = json::Value::empty_array();
        for (const mesh::Uv& c : f.uv) uv.array_mut().push_back(pair({c[0], c[1]}));
        r.set("uv", std::move(uv));
        r.set("normal", vec(mesh::face_normal(now, static_cast<int>(i))));
        faces.array_mut().push_back(std::move(r));
    }
    out.set("points", std::move(points));
    out.set("faces", std::move(faces));
    return answer(std::move(out));
}

std::optional<ToolResult> t_story(const json::Value& args) {
    State& s = state();
    bool changed = false;
    if (const json::Value* story = args.find("story"); story != nullptr && story->is_string()) {
        s.story = story->string();
        changed = true;
    }
    if (const json::Value* list = args.find("commands"); list != nullptr && list->is_array()) {
        s.start_commands.clear();
        for (const json::Value& line : list->array())
            if (line.is_string() && !line.string().empty()) s.start_commands.push_back(line.string());
        changed = true;
    }
    if (args.find("play_holds_events") != nullptr) s.play_holds_events = flag(args, "play_holds_events", true);
    if (changed) {
        save_editor_settings();
        apply_story();
    }
    json::Value out = json::Value::empty_object();
    out.set("story", json::Value::from_string(s.story));
    out.set("running", json::Value::from_string(game_story().empty() ? "main" : game_story()));
    json::Value commands = json::Value::empty_array();
    for (const std::string& line : s.start_commands) commands.array_mut().push_back(json::Value::from_string(line));
    out.set("commands", std::move(commands));
    out.set("play_holds_events", json::Value::from_bool(s.play_holds_events));
    return answer(std::move(out));
}

std::optional<ToolResult> t_mesh_clip(const json::Value& args) {
    const std::string op = text(args, "op");
    std::string key = text(args, "key");
    // No key: the open mesh; a paste without one makes a mesh of its own.
    if (key.empty() && op != "paste") key = state().edit_key;
    std::vector<int> faces = ints(args, "faces");
    if (flag(args, "all", false))
        if (MeshSession* session = session_of(key))
            for (std::size_t i = 0; i < session->history.mesh().faces.size(); ++i) faces.push_back(static_cast<int>(i));
    Result<std::string> done = Result<std::string>::fail(
        "mesh_clip: op is copy, cut, paste, paste_model, duplicate, separate, merge_into, rename, context_menu, "
        "join, crop_box or crop_plane");
    if (op == "copy" || op == "cut") {
        done = faces_copy(key, faces, op == "cut");
    } else if (op == "paste") {
        const auto at = vec3(args, "at");
        if (!at) return fail("mesh_clip paste: 'at' is the point (metres) the faces are put at");
        done = faces_paste(key, *at);
    } else if (op == "duplicate") {
        done = faces_duplicate(key, faces);
    } else if (op == "separate") {
        wish_mesh_name(text(args, "name"));
        done = faces_separate(key, faces);
    } else if (op == "merge_into") {
        wish_mesh_name(text(args, "name"));
        done = faces_merge_into(key, faces, text(args, "target"));
    } else if (op == "paste_model") {
        wish_mesh_name(text(args, "name"));
        done = faces_paste_model(vec3(args, "at"));
        wish_mesh_name({});
    } else if (op == "context_menu") {
        open_context_menu();
        done = Result<std::string>::ok("the menu of the selection is open at the pointer");
    } else if (op == "rename") {
        done = rename_mesh(key, text(args, "name"));
    } else if (op == "join") {
        if (const std::string main = text(args, "main"); !main.empty()) {
            done = join_into(keys_of(args), main);
        } else {
            wish_mesh_name(text(args, "name"));
            done = meshes_join(keys_of(args));
        }
    } else if (op == "crop_box") {
        const auto lo = vec3(args, "lo"), hi = vec3(args, "hi");
        if (!lo || !hi) return fail("mesh_clip crop_box: 'lo' and 'hi' are the box's corners (world metres)");
        done = mesh_crop_box(key, *lo, *hi);
    } else if (op == "crop_plane") {
        const auto point = vec3(args, "point"), normal = vec3(args, "normal");
        if (!point || !normal) return fail("mesh_clip crop_plane: 'point' and 'normal' (the kept side) are needed");
        done = mesh_crop_plane(key, *point, *normal);
    }
    return done ? say(done.value()) : fail(done.error());
}

std::optional<ToolResult> t_mesh_op(const json::Value& args) {
    std::string key;
    MeshSession* session = mesh_of(args, &key);
    if (session == nullptr) return fail("no editable mesh '" + key + "' (mesh_new or mesh_from_model make one)");
    const std::string op = text(args, "op");
    mesh::History& history = session->history;
    if (op == "undo" || op == "redo") {
        const std::string label = op == "undo" ? history.undo() : history.redo();
        return label.empty() ? fail("nothing to " + op) : say(op + ": " + label);
    }
    const mesh::Mesh& before = history.mesh();
    std::vector<int> faces = ints(args, "faces");
    if (flag(args, "all", false))
        for (std::size_t i = 0; i < before.faces.size(); ++i) faces.push_back(static_cast<int>(i));
    const std::vector<int> verts = ints(args, "verts"), edge_ends = ints(args, "edges");
    std::vector<mesh::Edge> edges;
    for (std::size_t i = 0; i + 1 < edge_ends.size(); i += 2)
        edges.push_back(mesh::edge_of(edge_ends[i], edge_ends[i + 1]));
    for (const int f : faces)
        if (f < 0 || f >= static_cast<int>(before.faces.size())) return fail("no face " + std::to_string(f));
    for (const int p : verts)
        if (p < 0 || p >= static_cast<int>(before.points.size())) return fail("no point " + std::to_string(p));
    for (const mesh::Edge& e : edges)
        if (e.first < 0 || e.second >= static_cast<int>(before.points.size())) return fail("no such edge");
    std::set<int> points(verts.begin(), verts.end());
    for (const int p : mesh::points_of_faces(before, faces)) points.insert(p);
    for (const int p : mesh::points_of_edges(edges)) points.insert(p);
    const std::vector<mesh::Vec3> corners = corners_of(args, "corners");
    const mesh::Vec3 at = vec3(args, "at").value_or(mesh::Vec3{0, 0, 0});
    const mesh::Vec3 size = vec3(args, "size").value_or(mesh::Vec3{2.0, 2.5, 2.0});
    const mesh::Vec3 by = vec3(args, "by").value_or(mesh::Vec3{0, 0, 0});

    if (op == "uv_move" || op == "uv_continue" || op == "uv_reset") {
        // The picture moved by hand: the same actions as the Uv tool's, each a step of its own.
        Result<std::string> done = Result<std::string>::ok("");
        if (op == "uv_move") {
            const json::Value* about = args.find("about");
            const std::optional<me::Point> about_point = about != nullptr ? point_of(*about) : std::nullopt;
            const json::Value* shift = args.find("texels");
            const std::optional<me::Point> texels = shift != nullptr ? point_of(*shift) : std::nullopt;
            done = uv_move(
                key, faces, texels ? mesh::Uv{(*texels)[0], (*texels)[1]} : mesh::Uv{0, 0},
                number(args, "degrees").value_or(0.0), number(args, "scale").value_or(1.0),
                about_point ? std::optional<mesh::Uv>(mesh::Uv{(*about_point)[0], (*about_point)[1]}) : std::nullopt);
        } else if (op == "uv_continue") {
            done = uv_continue_from(key, static_cast<int>(number(args, "from").value_or(-1.0)), faces);
        } else {
            done = uv_reset(key, faces);
        }
        if (!done) return fail(done.error());
        json::Value moved = json::Value::empty_object();
        moved.set("result", json::Value::from_string(done.value()));
        json::Value list = json::Value::empty_array();
        for (std::size_t i = 0; i < faces.size() && i < 8; ++i) {
            const mesh::Face& f = history.mesh().faces[static_cast<std::size_t>(faces[i])];
            json::Value uvs = json::Value::empty_array();
            for (const mesh::Uv& uv : f.uv) {
                json::Value one = json::Value::empty_array();
                one.array_mut().push_back(json::Value::from_real(uv[0]));
                one.array_mut().push_back(json::Value::from_real(uv[1]));
                uvs.array_mut().push_back(std::move(one));
            }
            json::Value face = json::Value::empty_object();
            face.set("face", json::Value::from_integer(faces[i]));
            face.set("uv", std::move(uvs));
            list.array_mut().push_back(std::move(face));
        }
        moved.set("faces", std::move(list));
        return answer(std::move(moved));
    }
    mesh::Mesh& m = history.edit(op);
    const std::size_t faces_before = m.faces.size(), points_before = m.points.size();
    std::string error;
    json::Value out = json::Value::empty_object();
    const auto pivot = [&]() {
        if (const auto given = vec3(args, "pivot")) return *given;
        mesh::Vec3 sum{};
        for (const int p : points)
            for (std::size_t k = 0; k < 3; ++k)
                sum[k] += m.points[static_cast<std::size_t>(p)][k] / static_cast<double>(points.size());
        return sum;
    };
    const auto uv2 = [&args](std::string_view name, mesh::Uv fallback) {
        const json::Value* v = args.find(name);
        const auto p = v != nullptr ? point_of(*v) : std::nullopt;
        return p ? mesh::Uv{(*p)[0], (*p)[1]} : fallback;
    };
    if (op == "add_polygon") {
        if (const Result<int> made_face = mesh::add_polygon(m, corners); !made_face) error = made_face.error();
    } else if (op == "add_quad") {
        (void)mesh::add_quad(m, at, size[0], size[2]);
    } else if (op == "add_box") {
        (void)mesh::add_box(m, at, size[0], size[1], size[2]);
    } else if (op == "add_plane") {
        if (corners.size() != 2) {
            error = "add_plane: corners are the two ends on the ground";
        } else {
            (void)mesh::add_plane(m, corners[0], corners[1], number(args, "height").value_or(2.5));
        }
    } else if (op == "add_stairs") {
        const int steps = std::clamp(static_cast<int>(number(args, "steps").value_or(6.0)), 1, 64);
        (void)mesh::add_stairs(m, at, size[0], size[2] / steps, size[1] / steps, steps);
    } else if (op == "add_wall_strip") {
        if (corners.size() < 2) {
            error = "add_wall_strip: corners are the line on the ground";
        } else {
            (void)mesh::add_wall_strip(m, corners, number(args, "height").value_or(2.5));
        }
    } else if (op == "translate") {
        if (points.empty()) error = "translate: name faces, verts or edges";
        mesh::translate(m, points, by);
    } else if (op == "rotate") {
        if (points.empty()) error = "rotate: name faces, verts or edges";
        const int axis = std::clamp(static_cast<int>(number(args, "axis").value_or(1.0)), 0, 2);
        if (error.empty())
            mesh::transform(m, points, mesh::rotation_about(axis, number(args, "degrees").value_or(90.0)), pivot());
    } else if (op == "scale") {
        if (points.empty()) error = "scale: name faces, verts or edges";
        const mesh::Vec3 k = vec3(args, "factors").value_or(mesh::Vec3{1, 1, 1});
        if (error.empty()) mesh::transform(m, points, {k[0], 0, 0, 0, k[1], 0, 0, 0, k[2]}, pivot());
    } else if (op == "extrude") {
        if (!faces.empty()) {
            out.set("sides", int_list(mesh::extrude_faces(m, faces, by)));
        } else if (!edges.empty()) {
            (void)mesh::extrude_edges(m, edges, by);
        } else {
            error = "extrude: name faces or edges";
        }
    } else if (op == "split_edge") {
        if (edges.size() != 1) {
            error = "split_edge: edges are the two points of one edge";
        } else if (const Result<int> p =
                       mesh::split_edge(m, edges[0], std::clamp(number(args, "t").value_or(0.5), 0.001, 0.999));
                   !p) {
            error = p.error();
        } else {
            out.set("point", json::Value::from_integer(p.value()));
        }
    } else if (op == "subdivide") {
        const int cuts = static_cast<int>(number(args, "cuts").value_or(1.0));
        std::vector<int> all = faces;
        if (all.empty())
            for (std::size_t f = 0; f < m.faces.size(); ++f) all.push_back(static_cast<int>(f));
        out.set("faces",
                json::Value::from_integer(static_cast<std::int64_t>(mesh::subdivide_faces(m, all, cuts).size())));
    } else if (op == "loop_cut") {
        const std::set<mesh::Edge> only(edges.begin(), edges.end());
        if (edges.empty()) {
            error = "loop_cut: edges are the two points of the edge the ring starts at (more pairs: only between them)";
        } else if (const Result<std::vector<int>> made =
                       mesh::loop_cut(m, edges[0], std::clamp(number(args, "t").value_or(0.5), 0.001, 0.999),
                                      edges.size() > 1 ? &only : nullptr);
                   !made) {
            error = made.error();
        } else {
            out.set("points", json::Value::from_integer(static_cast<std::int64_t>(made.value().size())));
        }
    } else if (op == "poke") {
        const std::optional<me::Vec3> at = vec3(args, "at");
        if (faces.size() != 1 || !at) {
            error = "poke: one face and 'at', the point in the mesh's own space";
        } else if (const Result<int> p = mesh::poke_face(m, faces[0], *at); !p) {
            error = p.error();
        } else {
            out.set("point", json::Value::from_integer(p.value()));
        }
    } else if (op == "split_face") {
        if (faces.size() != 1 || verts.size() != 2) {
            error = "split_face: one face and two verts of it";
        } else if (const Result<int> f = mesh::split_face(m, faces[0], verts[0], verts[1]); !f) {
            error = f.error();
        }
    } else if (op == "merge") {
        if (const Result<int> kept = mesh::merge_points(m, {verts.begin(), verts.end()}, vec3(args, "at")); !kept) {
            error = kept.error();
        } else {
            out.set("point", json::Value::from_integer(kept.value()));
        }
    } else if (op == "weld") {
        out.set("merged", json::Value::from_integer(mesh::weld(m, number(args, "distance").value_or(0.01))));
    } else if (op == "flip") {
        mesh::flip(m, faces);
    } else if (op == "delete") {
        if (!faces.empty()) {
            mesh::remove_faces(m, faces);
            mesh::compact(m);
        } else if (!verts.empty()) {
            mesh::remove_points(m, {verts.begin(), verts.end()});
        } else {
            error = "delete: name faces or verts";
        }
    } else if (op == "double_sided") {
        mesh::set_double_sided(m, faces, flag(args, "on", true));
    } else if (op == "set_texture") {
        mesh::Material material;
        material.texture = text(args, "texture");
        material.palette = static_cast<int>(number(args, "palette").value_or(-1.0));
        material.texel_center = flag(args, "texel_center", true);
        material.semi_transparent = flag(args, "semi_transparent", false);
        if (material.texture.empty() || faces.empty()) {
            error = "set_texture: name faces and a texture (list_textures)";
        } else {
            mesh::set_material(m, faces, mesh::material_index(m, material));
        }
    } else if (op == "paint") {
        // The brush as the eyedropper or set_brush left it.
        const Brush& b = state().brush;
        if (!b.taken || faces.empty()) {
            error = "paint: name faces; the brush comes from eyedropper or set_brush";
        } else {
            mesh::Material material = b.material;
            if (state().paint_tiles) material.texel_center = false;
            mesh::set_material(m, faces, mesh::material_index(m, material));
            if (state().paint_tiles) {
                mesh::uv_planar(m, faces, b.density, b.width, b.height);
            } else {
                for (const int f : faces) mesh::uv_fit(m, f, b.lo, b.hi);
            }
        }
    } else if (op == "uv_fit") {
        for (const int f : faces) mesh::uv_fit(m, f, uv2("lo", {0, 0}), uv2("hi", {1, 1}));
    } else if (op == "uv_planar") {
        const Brush& b = state().brush;
        mesh::uv_planar(m, faces, number(args, "density").value_or(b.density),
                        static_cast<int>(number(args, "width").value_or(b.width)),
                        static_cast<int>(number(args, "height").value_or(b.height)));
    } else if (op == "uv_transform") {
        mesh::uv_transform(m, faces, uv2("shift", {0, 0}), static_cast<int>(number(args, "turns").value_or(0.0)),
                           flag(args, "mirror_u", false), flag(args, "mirror_v", false));
    } else {
        error = "no mesh op '" + op + "'";
    }
    if (!error.empty()) {
        history.cancel();
        return fail(error);
    }
    std::vector<int> new_faces;
    for (std::size_t i = faces_before; i < m.faces.size(); ++i) new_faces.push_back(static_cast<int>(i));
    if (!new_faces.empty()) out.set("new_faces", int_list(new_faces));
    if (m.points.size() > points_before)
        out.set("first_new_point", json::Value::from_integer(static_cast<std::int64_t>(points_before)));
    out.set("point_count", json::Value::from_integer(static_cast<std::int64_t>(m.points.size())));
    out.set("face_count", json::Value::from_integer(static_cast<std::int64_t>(m.faces.size())));
    State& s = state();
    s.points.clear();
    s.faces.clear();
    s.edges.clear();
    return answer(std::move(out));
}

json::Value brush_json() {
    const Brush& b = state().brush;
    json::Value out = json::Value::empty_object();
    out.set("taken", json::Value::from_bool(b.taken));
    out.set("texture", json::Value::from_string(b.material.texture));
    out.set("palette", json::Value::from_integer(b.material.palette));
    out.set("lo", pair({b.lo[0], b.lo[1]}));
    out.set("hi", pair({b.hi[0], b.hi[1]}));
    out.set("width", json::Value::from_integer(b.width));
    out.set("height", json::Value::from_integer(b.height));
    out.set("texels_per_metre", json::Value::from_real(real(b.density)));
    out.set("tile", json::Value::from_bool(state().paint_tiles));
    return out;
}

std::optional<ToolResult> t_eyedropper(const json::Value& args) {
    const auto target = vec3(args, "target");
    if (!target) return fail("eyedropper: target is a point of the surface to take the picture from");
    const Vec3 eye = camera_position();
    const me::Vec3 from = vec3(args, "from").value_or(me::Vec3{eye.x, eye.y, eye.z});
    me::Vec3 dir{(*target)[0] - from[0], (*target)[1] - from[1], (*target)[2] - from[2]};
    const double len = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (len < 1e-6) return fail("eyedropper: from and target are the same point");
    for (double& c : dir) c /= len;
    state().brush.taken = false;
    take_brush(from, dir);
    if (!state().brush.taken) return fail(state().status);
    return answer(brush_json());
}

std::optional<ToolResult> t_set_brush(const json::Value& args) {
    State& s = state();
    Brush& b = s.brush;
    if (const std::string path = text(args, "texture"); !path.empty()) {
        b = Brush{};
        b.material.texture = path;
        b.material.palette = static_cast<int>(number(args, "palette").value_or(-1.0));
        b.material.texel_center = true;
        b.taken = true;
        if (const auto t = scene::find_texture(path, b.material.palette); t && t->width > 0) {
            b.width = t->width;
            b.height = t->height;
        } else {
            b.taken = false;
            return fail("no picture '" + path + "'");
        }
    }
    const auto uv = [&args](std::string_view name, mesh::Uv* to) {
        const json::Value* v = args.find(name);
        if (const auto p = v != nullptr ? point_of(*v) : std::nullopt) *to = {(*p)[0], (*p)[1]};
    };
    uv("lo", &b.lo);
    uv("hi", &b.hi);
    if (const auto density = number(args, "texels_per_metre")) b.density = std::clamp(*density, 1.0, 4096.0);
    if (args.find("tile") != nullptr) s.paint_tiles = flag(args, "tile", false);
    return answer(brush_json());
}

std::optional<ToolResult> t_list_textures(const json::Value& args) {
    const std::string filter = text(args, "filter");
    const std::size_t limit = static_cast<std::size_t>(std::clamp(number(args, "limit").value_or(200.0), 1.0, 5000.0));
    json::Value loaded = json::Value::empty_array();
    for (const scene::LoadedTexture& t : scene::loaded_textures()) {
        if (!t.texture || (!filter.empty() && t.path.find(filter) == std::string::npos) ||
            loaded.array().size() >= limit)
            continue;
        json::Value r = json::Value::empty_object();
        r.set("texture", json::Value::from_string(t.path));
        r.set("palette", json::Value::from_integer(t.palette));
        r.set("width", json::Value::from_integer(t.texture->width));
        r.set("height", json::Value::from_integer(t.texture->height));
        loaded.array_mut().push_back(std::move(r));
    }
    json::Value out = json::Value::empty_object();
    out.set("loaded", std::move(loaded));
    if (flag(args, "all", false)) {
        json::Value files = json::Value::empty_array();
        for (const std::string& path : picture_files()) {
            if ((!filter.empty() && path.find(filter) == std::string::npos) || files.array().size() >= limit) continue;
            files.array_mut().push_back(json::Value::from_string(path));
        }
        out.set("files", std::move(files));
    }
    return answer(std::move(out));
}

std::optional<ToolResult> t_finish_shape(const json::Value&) {
    const std::size_t points = state().pending.size();
    finish_shape();
    return say(std::to_string(points) + " points: " + state().status);
}

std::optional<ToolResult> t_set_tool(const json::Value& args) {
    static constexpr const char* kNames[] = {
        "select",     "move",           "rotate",          "scale",          "extrude", "draw_polygon",
        "cut",        "paint",          "eyedropper",      "add_quad",       "add_box", "add_plane",
        "add_stairs", "add_wall_strip", "collision_floor", "collision_wall", "measure", "uv",
        "floor_ramp", "meet", "walk_here", "weld"};
    const std::string name = text(args, "tool");
    for (int i = 0; i < static_cast<int>(Tool::Count); ++i) {
        if (name != kNames[i]) continue;
        set_tool(static_cast<Tool>(i));
        return say(tool_hint());
    }
    return fail("no tool '" + name +
                "': select, move, rotate, scale, extrude, draw_polygon, cut, paint, eyedropper, add_quad, add_box, "
                "add_plane, add_stairs, add_wall_strip, collision_floor, collision_wall, measure");
}

std::optional<ToolResult> t_choose_mod(const json::Value& args) {
    const Result<void> done = choose_mod(text(args, "mod"));
    return done ? say("editing " + state().mod_id) : fail(done.error());
}

std::optional<ToolResult> t_snap(const json::Value& args) {
    State& s = state();
    const auto take = [&args](std::string_view key, bool* to) {
        if (args.find(key) != nullptr) *to = flag(args, key, *to);
    };
    take("grid", &s.snap);
    take("vertex", &s.snap_vertex);
    if (const json::Value* v = args.find("edge"); v != nullptr && !v->is_array()) take("edge", &s.snap_edge);
    take("face", &s.snap_face);
    take("weld", &s.snap_weld);
    take("seams", &s.show_seams);
    take("through_walls", &s.layers.through_walls);
    take("xray", &s.layers.xray);
    take("mesh_through", &s.layers.mesh_through);
    take("show_cursor", &s.layers.show_cursor);
    if (const json::Value* v = args.find("handles_at"); v != nullptr && v->is_number())
        s.layers.handles_at = std::clamp(static_cast<int>(v->number()), 0, 2);
    if (const json::Value* v = args.find("back_faces"); v != nullptr && v->is_number())
        s.layers.back_faces = std::clamp(static_cast<int>(v->number()), 0, 2);
    take("keep_texture", &s.keep_texture);
    take("ground_probe", &s.ground_probe);
    take("leaves_follow", &s.leaves_follow);
    take("grid_follows", &s.layers.grid_follows);
    if (const json::Value* v = args.find("pixels"); v != nullptr && v->is_number())
        s.snap_pixels = std::clamp(static_cast<int>(v->number()), 4, 40);
    if (const json::Value* v = args.find("tolerance"); v != nullptr && v->is_number())
        s.seam_tolerance = std::clamp(v->number(), 0.001, 2.0);
    if (const json::Value* v = args.find("grid_y"); v != nullptr && v->is_number()) {
        s.layers.grid_y = v->number();
        s.layers.grid_follows = false;
    }
    json::Value out = json::Value::empty_object();
    const std::string op = text(args, "op");
    std::vector<std::string> keys = keys_of(args);
    if (keys.empty() && !s.edit_key.empty()) keys = {s.edit_key};
    Result<std::string> done = Result<std::string>::ok("");
    if (op == "drop_to_floor") {
        done = drop_to_floor(keys);
    } else if (op == "align") {
        const std::string axis = text(args, "axis"), mode = text(args, "mode");
        done = align_keys(keys,
                          axis == "x"   ? 0
                          : axis == "y" ? 1
                          : axis == "z" ? 2
                                        : -1,
                          mode == "min"                          ? 0
                          : mode == "centre" || mode == "center" ? 1
                          : mode == "max"                        ? 2
                                                                 : -1);
    } else if (op == "corner_to_corner") {
        const std::optional<me::Vec3> from = vec3(args, "from"), to = vec3(args, "to");
        if (!from || !to) return fail("corner_to_corner needs from and to, each [x, y, z]");
        const json::Value* within = args.find("within");
        done = move_corner_to(keys, *from, *to, within != nullptr && within->is_number() ? within->number() : 1.0);
    } else if (op == "match_edge") {
        const std::vector<int> edge = ints(args, "edge");
        const std::optional<me::Vec3> a = vec3(args, "a"), b = vec3(args, "b");
        if (edge.size() != 2 || !a || !b || keys.empty())
            return fail(
                "match_edge needs key (an editable mesh), edge [point, point], a and b (the other edge's ends)");
        done = match_edge(keys.front(), {std::min(edge[0], edge[1]), std::max(edge[0], edge[1])}, *a, *b);
    } else if (op == "seams") {
        if (keys.empty()) return fail("seams needs key: a placed model");
        out.set("seams", seams_report(keys.front(), s.seam_tolerance));
    } else if (!op.empty()) {
        return fail("no op '" + op + "': drop_to_floor, align, corner_to_corner, match_edge, seams");
    }
    if (!done) return fail(done.error());
    if (!done.value().empty()) out.set("result", json::Value::from_string(done.value()));
    out.set("grid", json::Value::from_bool(s.snap));
    out.set("vertex", json::Value::from_bool(s.snap_vertex));
    out.set("edge", json::Value::from_bool(s.snap_edge));
    out.set("face", json::Value::from_bool(s.snap_face));
    out.set("pixels", json::Value::from_integer(s.snap_pixels));
    out.set("weld", json::Value::from_bool(s.snap_weld));
    out.set("show_seams", json::Value::from_bool(s.show_seams));
    out.set("tolerance", json::Value::from_real(s.seam_tolerance));
    out.set("through_walls", json::Value::from_bool(s.layers.through_walls));
    out.set("xray", json::Value::from_bool(s.layers.xray));
    out.set("grid_follows", json::Value::from_bool(s.layers.grid_follows));
    out.set("grid_y", json::Value::from_real(s.layers.grid_y));
    return answer(std::move(out));
}

std::optional<ToolResult> t_mods(const json::Value& args) {
    const std::string action = text(args, "action");
    State& s = state();
    if (action == "new") {
        plan_new_mod();
    } else if (action == "rename") {
        const std::string id = text(args, "id");
        const Result<void> done = rename_mod(id.empty() ? s.mod_id : id, text(args, "name"));
        if (!done) return fail(done.error());
    } else if (!action.empty() && action != "list") {
        return fail("no action '" + action + "': list, new, rename");
    }
    json::Value out = json::Value::empty_object();
    out.set("editing", json::Value::from_string(s.mod_id));
    out.set("root", json::Value::from_string(s.mod_root.string()));
    out.set("new", json::Value::from_string(s.new_mod == NewMod::Planned ? "planned: the first edit makes it"
                                            : s.new_mod == NewMod::Made  ? "made: the first save switches it on"
                                                                         : "no"));
    json::Value list = json::Value::empty_array();
    for (const ModRow& row : mod_rows()) {
        json::Value v = json::Value::empty_object();
        v.set("id", json::Value::from_string(row.id));
        v.set("name", json::Value::from_string(row.name));
        v.set("root", json::Value::from_string(row.root.string()));
        v.set("on", json::Value::from_bool(row.on));
        v.set("stories", json::Value::from_integer(row.stories));
        v.set("has_data_for_this_map", json::Value::from_bool(row.has_map));
        list.array_mut().push_back(std::move(v));
    }
    out.set("mods", std::move(list));
    return answer(std::move(out));
}

std::optional<ToolResult> t_unused_files(const json::Value& args) {
    std::vector<std::string> clean;
    if (const json::Value* list = args.find("clean"); list != nullptr && list->is_array())
        for (const json::Value& v : list->array())
            if (v.is_string()) clean.push_back(v.string());
    const bool sure = flag(args, "clean_sure", false);
    json::Value out = json::Value::empty_object();
    if (sure)
        for (const UnusedModel& m : scan_unused())
            if (m.sure) clean.push_back(m.file);
    if (!clean.empty()) {
        const Result<std::string> done = clean_unused(clean);
        if (!done) return fail(done.error());
        out.set("result", json::Value::from_string(done.value()));
    }
    json::Value list = json::Value::empty_array();
    for (const UnusedModel& m : scan_unused()) {
        json::Value v = json::Value::empty_object();
        v.set("file", json::Value::from_string(m.file));
        v.set("files", strings(m.files));
        v.set("bytes", json::Value::from_integer(static_cast<std::int64_t>(m.size)));
        v.set("changed", json::Value::from_integer(m.time));
        v.set("sure", json::Value::from_bool(m.sure));
        v.set("why", json::Value::from_string(m.why));
        list.array_mut().push_back(std::move(v));
    }
    out.set("unused", std::move(list));
    if (flag(args, "window", false)) open_unused_window();
    return answer(std::move(out));
}

std::optional<ToolResult> t_list_backups(const json::Value&) {
    json::Value list = json::Value::empty_array();
    for (const me::Backup& b : me::list_backups(state().mod_root)) {
        json::Value v = json::Value::empty_object();
        v.set("name", json::Value::from_string(b.name));
        v.set("files", strings(b.files));
        list.array_mut().push_back(std::move(v));
    }
    json::Value v = json::Value::empty_object();
    v.set("backups", std::move(list));
    return answer(std::move(v));
}

#define SH_KEYS \
    R"("keys":{"type":"array","items":{"type":"string"},"description":"keys as get_scene gives them; left out: the selection"})"
#define SH_VEC(name, what) \
    "\"" name R"(":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":")" what "\"}"

const std::vector<Entry>& entries() {
    static const std::vector<Entry> table =
        {
            {"get_scene",
             "What the edited mod adds to the loaded map: placed models, collision floors and walls, foliage, "
             "camera "
             "zones and rooms, each with its key, and the selection. Units: metres, y down (up is negative), "
             "degrees.",
             "", "", &t_get_scene, false},
            {"list_maps", "The names of the game's maps and which one is loaded.", "", "", &t_list_maps, false},
            {"open_map", "Loads another map into the editor. Unsaved edits of the map left behind stay until save.",
             R"("map":{"type":"string"})", R"("map")", &t_open_map, false},
            {"choose_mod", "Chooses the mod whose files are edited, by its id.", R"("mod":{"type":"string"})",
             R"("mod")", &t_choose_mod, false},
            {"mods",
             "The mods found (id, name, folder, whether each runs, its stories, whether it has data for the "
             "loaded map) and the one edited. action new: plan a new mod (new_mod, new_mod_2, ...), which the "
             "first edit writes into the mods folder; action rename: a new id (the folder and the ids the "
             "editor wrote follow it) and name for the edited mod. choose_mod picks one of the list and "
             "switches it on for the run.",
             R"("action":{"type":"string","enum":["list","new","rename"]},"id":{"type":"string"},"name":{"type":"string"})",
             "", &t_mods, false},
            {"list_models", "The models of a map's area file, as <root>/<model>, to place with place_model.",
             R"("map":{"type":"string","description":"left out: the loaded map"},"filter":{"type":"string","description":"a part of the name"},"limit":{"type":"integer"})",
             "", &t_list_models, false},
            {"list_pieces",
             "The models the game's own cells place on the loaded map (read only), with where each stands: "
             "what "
             "place_model can copy into the mod, here or on another map.",
             SH_VEC("near",
                    "[x, y, z]") R"(,"radius":{"type":"number"},"filter":{"type":"string"},"limit":{"type":"integer"})",
             "", &t_list_pieces, false},
            {"place_model",
             "Places a model as a new world object of the mod: a model of any map (map, model, and cell when "
             "its "
             "root "
             "is a cell) or a glb of the mod (file, below convert/models/).",
             R"("map":{"type":"string"},"model":{"type":"string"},"cell":{"type":"string"},"file":{"type":"string"},)" SH_VEC(
                 "position",
                 "metres") "," SH_VEC("rotation",
                                      "degrees about x, y, z") R"(,"scale":{"type":"number"},"mirror":{"type":"boolean"})",
             R"("position")", &t_place_model, true},
            {"set_transform", "Sets the position, the rotation (degrees) or the scale of one thing.",
             R"("key":{"type":"string"},)" SH_VEC("position", "metres") "," SH_VEC(
                 "rotation", "degrees") R"(,"scale":{"type":"number"})",
             R"("key")", &t_set_transform, true},
            {"translate", "Moves things by a distance in metres.", SH_KEYS "," SH_VEC("delta", "metres"), R"("delta")",
             &t_translate, true},
            {"rotate", "Turns things about the vertical through their middle, or through pivot.",
             SH_KEYS R"(,"degrees":{"type":"number"},)" SH_VEC("pivot", "metres"), R"("degrees")", &t_rotate, true},
            {"scale", "Sizes things by a factor: a model's scale, the points of a floor or a wall about its middle.",
             SH_KEYS R"(,"factor":{"type":"number"})", R"("factor")", &t_scale, true},
            {"mirror",
             "Mirrors things across the world's axis (x, the default, z or y) about the middle of them all or "
             "about "
             "a point: a model of a map changes its mirror key, place and turn, an editable mesh its points; "
             "one "
             "step of the undo list.",
             SH_KEYS R"(,"axis":{"type":"string"},)" SH_VEC("about", "the point the mirror plane goes through"), "",
             &t_mirror, true},
            {"duplicate", "Copies things beside themselves; the new keys.", SH_KEYS "," SH_VEC("offset", "metres"), "",
             &t_duplicate, true},
            {"delete", "Deletes things of the mod.", SH_KEYS, "", &t_delete, true},
            {"copy", "Takes things, the mod's or the game's pieces (list_pieces), into the clipboard.", SH_KEYS, "",
             &t_copy, true},
            {"copy_into_mod",
             "Makes placed models of the mod of pieces of the game's map (list_pieces), each where its piece "
             "stands; the new keys.",
             SH_KEYS, "", &t_copy_into_mod, true},
            {"paste", "Puts the clipboard's things into the mod on the loaded map, their middle at position.",
             SH_VEC("position", "metres; left out: the ground under the camera"), "", &t_paste, true},
            {"add_floor", "Adds a collision floor: a level rectangle the characters stand on.",
             R"("a":{"type":"array","items":{"type":"number"},"description":"[x, z]"},"b":{"type":"array","items":{"type":"number"},"description":"[x, z], the opposite corner"},"y":{"type":"number"},"ground":{"type":"integer"})",
             R"("a","b","y")", &t_add_floor, true},
            {"add_wall", "Adds a collision wall along a line of points; top is the height of its upper edge.",
             R"("points":{"type":"array","items":{"type":"array","items":{"type":"number"}},"description":"[[x, z], ...]"},"top":{"type":"number"})",
             R"("points")", &t_add_wall, true},
            {"set_points", "Sets the line of a wall, or the two corners of a floor, a camera zone or a room.",
             R"("key":{"type":"string"},"points":{"type":"array","items":{"type":"array","items":{"type":"number"}}})",
             R"("key","points")", &t_set_points, true},
            {"set_number", "Sets a number of a thing's record: y, ground, top, kind, room.",
             R"("key":{"type":"string"},"field":{"type":"string"},"value":{"type":"number"})",
             R"("key","field","value")", &t_set_number, true},
            {"select", "Selects things (shown in the editor's window).", SH_KEYS, R"("keys")", &t_select, true},
            {"get_bounds", "The boxes of things in the world.", SH_KEYS, "", &t_get_bounds, true},
            {"list_markers",
             "What the map and its scripts react to, as the running game holds it: doors and warps (door), "
             "event "
             "triggers (event), map points and door arrivals (point), spawn points (spawn), the scripts' "
             "pickups, "
             "marks made with sh.world.mark and live characters (live), the map's camera zones (camera), "
             "collision "
             "triggers (collision), rooms (room), world objects (object). Each has a key that select takes.",
             R"("kind":{"type":"string"},"filter":{"type":"string","description":"a part of the label"})", "",
             &t_list_markers, true},
            {"list_rooms", "The rooms of the loaded map (one map point each) and the room shown alone, if any.", "", "",
             &t_list_rooms, false},
            {"room",
             "Flies to the next (step 1) or previous (step -1) room, and shows one room alone (isolate: its "
             "number, "
             "0 for all).",
             R"("step":{"type":"integer"},"isolate":{"type":"integer"})", "", &t_room, false},
            {"hide_piece",
             "Takes a piece of the game's cells out of the picture (the mod's hidden_pieces.json; it goes "
             "after "
             "the next save). With copy: true an editable mesh of the mod stands in its place first.",
             R"("key":{"type":"string"},"copy":{"type":"boolean"})", R"("key")", &t_hide_piece, true},
            {"add_camera",
             "A camera zone of the mod over a rectangle: a follow zone, or with position and look_at a fixed "
             "camera.",
             R"("zone":{"type":"array","items":{"type":"array","items":{"type":"number"}}},)" SH_VEC(
                 "position", "metres") "," SH_VEC("look_at", "metres"),
             R"("zone")", &t_add_camera, true},
            {"add_room", "A rectangle of the map that counts as a room of the given number (the mod's rooms.json).",
             R"("zone":{"type":"array","items":{"type":"array","items":{"type":"number"}}},"room":{"type":"integer"})",
             R"("zone","room")", &t_add_room, true},
            {"add_event", "An event of the mod's own at a point (mod_events.json): a box answering the action button.",
             R"("at":{"type":"array","items":{"type":"number"}},"half":{"type":"number","description":"half of the box's side, metres"})",
             R"("at")", &t_add_event, true},
            {"set_triple", "Sets a camera's position or look_at.",
             R"("key":{"type":"string"},"field":{"type":"string","enum":["position","look_at"]},)" SH_VEC("value",
                                                                                                          "metres"),
             R"("key","field","value")", &t_set_triple, true},
            {"look_through", "Puts the view where a fixed camera of the mod stands, looking where it looks.",
             R"("key":{"type":"string"})", R"("key")", &t_look_through, true},
            {"add_camera_zone",
             "A camera zone of the mod over a rectangle of ground with the behaviour of a preset: street (follows "
             "behind), room (from the corner nearest to the eye, turning to the character), rail (along the middle "
             "line), shot (stands at eye and looks by yaw and pitch; left out: the editor's view).",
             R"("zone":{"type":"array","items":{"type":"array","items":{"type":"number"}},"description":"[[x, z], [x, z]]: opposite corners"},"preset":{"type":"string","enum":["street","room","rail","shot"]},"name":{"type":"string"},"ground":{"type":"number","description":"y of the ground there; left out: read from the collision"},"yaw":{"type":"number"},"pitch":{"type":"number","description":"degrees, + looks down"},)" SH_VEC(
                 "eye", "metres"),
             R"("zone")", &t_add_camera_zone, true},
            {"set_camera_zone",
             "Sets keys of a camera zone's record (mod_cameras.json): the boxes, the numbers of its behaviour "
             "(fix_angle_x and fix_angle_y are 256 a turn), kind, cut, enabled, story; clear takes keys out. "
             "Answers the record.",
             R"("key":{"type":"string"},"kind":{"type":"string","enum":["zone","fixed"]},"switch_area":{"type":"array","items":{"type":"number"}},"road_area":{"type":"array","items":{"type":"number"}},"flags":{"type":"integer"},"area_size":{"type":"integer"},"road_type":{"type":"integer"},"move_y":{"type":"integer"},"camera_move":{"type":"integer"},"road_max_y":{"type":"number"},"road_min_y":{"type":"number"},"watch_offset_y":{"type":"number"},"lens_flare":{"type":"integer"},"fix_angle_x":{"type":"integer"},"fix_angle_y":{"type":"integer"},"follow":{"type":"number"},"projection":{"type":"integer"},"cut":{"type":"boolean"},"enabled":{"type":"boolean"},"story":{"type":"string"},"clear":{"type":"array","items":{"type":"string"}},)" SH_VEC(
                 "position", "metres") "," SH_VEC("look_at", "metres"),
             R"("key")", &t_set_camera_zone, true},
            {"list_game_cameras",
             "The camera zones of the map itself: number, ground, behaviour, room; with near only those within "
             "radius metres of the point.",
             R"("near":{"type":"array","items":{"type":"number"},"description":"[x, z]"},"radius":{"type":"number"})",
             "", &t_list_game_cameras, true},
            {"copy_game_camera",
             "Copies a camera zone of the map into the mod with every number of it; with to its middle goes to "
             "that point and its heights go with the ground.",
             R"("index":{"type":"integer"},"to":{"type":"array","items":{"type":"number"},"description":"[x, z]"},"name":{"type":"string"})",
             R"("index")", &t_copy_game_camera, true},
            {"preview_camera",
             "Looks through the game's camera for a character standing at a point (or in the middle of a zone of "
             "the mod), facing a way: answers which zone is in force and where the camera stands and looks, and "
             "leaves the view there. end: true puts the editor's view back.",
             R"("key":{"type":"string"},"facing":{"type":"number","description":"degrees, 0 is +z, 90 is +x"},"end":{"type":"boolean"},)" SH_VEC(
                 "at", "metres"),
             "", &t_preview_camera, true},
            {"collision_from_faces",
             "Makes collision of the selected faces of the mesh being edited: a floor from each level face, a "
             "wall from each upright one (what: \"floors\" or \"walls\" for one kind only; \"ramp\": one floor "
             "with a slope through the faces, for stairs). key opens a mesh; faces or all: true choose its faces.",
             R"("what":{"type":"string"},"key":{"type":"string"},"faces":{"type":"array","items":{"type":"integer"}},"all":{"type":"boolean"})",
             "", &t_collision_from_faces, true},
            {"collision_from_model",
             "Reads collision off the faces of placed models (keys, or the selected ones): flat faces a walker can "
             "stand on become floors with outlines, a flight of steps one ramp with \"drop\" sides, what stands "
             "more than a step high beside a floor a wall line (columns closed lines). apply false (the default) "
             "only counts and shows them; apply true makes them in one undo step, named <model>_auto_..., in place "
             "of what the same model gave before; things renamed to <model>_kept_... stay.",
             R"("keys":{"type":"array","items":{"type":"string"}},"selected_faces":{"type":"boolean","description":"of the faces selected in the open mesh instead of whole models"},"all_faces":{"type":"boolean","description":"selects every face of the open mesh first"},"apply":{"type":"boolean"},"floors":{"type":"boolean"},"ramps":{"type":"boolean"},"stairs":{"type":"boolean","description":"a flight of steps as one ramp"},"walls":{"type":"boolean"},"drop_edges":{"type":"boolean"},"unreachable":{"type":"boolean","description":"keep floors no walk from the largest one reaches"},"tolerance":{"type":"number","description":"metres"},"max_slope":{"type":"number","description":"degrees"},"min_area":{"type":"number"},"thin_walls":{"type":"number","description":"metres: of two wall lines nearer than this the longer stays"})",
             "", &t_collision_from_model, true},
            {"story",
             "The story the map is held and played in: story (an id, \"main\", or \"\" for the edited mod's "
             "own), "
             "commands (console commands run once the map stands in it, such as a mod's chapter command), "
             "play_holds_events (Play from here keeps the map's own events off). A change loads the map again.",
             R"("story":{"type":"string"},"commands":{"type":"array","items":{"type":"string"}},"play_holds_events":{"type":"boolean"})",
             "", &t_story, true},
            {"save_target",
             "Where a save goes: the mod's folder, the second folder kept in step (sync_to sets it, \"\" "
             "clears "
             "it) and the files a generator of the mod says it writes (detach takes a JSON file's mark out).",
             R"("sync_to":{"type":"string"},"detach":{"type":"string","description":"a file below the mod's root"})",
             "", &t_save_target, true},
            {"ground_at",
             "The height of the ground a character gets (collision floors, unsaved ones included) at a point or at "
             "steps along a line; a row without y has no ground.",
             SH_VEC("from", "metres; y is not used") "," SH_VEC("to",
                                                                "the line's end") R"(,"steps":{"type":"integer"})",
             R"("from")", &t_ground_at, false},
            {"raycast", "Where a ray meets the map's drawn geometry: the way to find a floor's height at a place.",
             SH_VEC("origin", "metres") "," SH_VEC("direction", "down is [0, 1, 0]") "," SH_VEC(
                 "toward", "instead of direction") R"(,"reach":{"type":"number"})",
             R"("origin")", &t_raycast, false},
            {"set_camera",
             "Moves the editor's camera: to a position (with yaw and pitch, or look_at), to an axis view "
             "(view: "
             "top, "
             "front, side, free) of the selection or of keys, or onto keys (focus). No arguments: where it is.",
             SH_VEC("position", "metres") "," SH_VEC(
                 "look_at",
                 "metres") R"(,"yaw":{"type":"number"},"pitch":{"type":"number","description":"positive looks down"},"view":{"type":"string","enum":["top","front","side","free"]},"focus":{"type":"boolean"},"lens":{"type":"number"},)" SH_KEYS,
             "", &t_set_camera, false},
            {"set_view_options",
             "Switches of the view: fog, darkness, flashlight, weather, game_collision, camera_zones, rooms, "
             "grid, "
             "snap, the layers of the mod's things (collision_walls, collision_floors, mesh_lines, opacity) "
             "and "
             "the player's figure for scale (player_figure, player_figure_at); step in metres.",
             R"("weather":{"type":"boolean"},"player_figure":{"type":"boolean"},"player_figure_at":{"type":"array","items":{"type":"number"},"description":"[x, y, z]: the figure stands there"},"collision_walls":{"type":"boolean"},"collision_floors":{"type":"boolean"},"models":{"type":"boolean","description":"the placed models of the mod are drawn and can be clicked"},"weather_zones":{"type":"boolean"},"mesh_lines":{"type":"boolean"},"opacity":{"type":"number"},"fog":{"type":"boolean"},"darkness":{"type":"boolean"},"flashlight":{"type":"boolean"},"game_collision":{"type":"boolean"},"camera_zones":{"type":"boolean"},"rooms":{"type":"boolean"},"grid":{"type":"boolean"},"saved_view":{"type":"boolean","description":"the map's own objects as the game draws the saved files, in place of the document"},"snap":{"type":"boolean"},"step":{"type":"number"})",
             "", &t_set_view_option, false},
            {"screenshot", "A picture of the editor's view as it is now (ui: with the editor's panels).",
             R"("ui":{"type":"boolean"})", "", &t_screenshot, false},
            {"save",
             "Writes the mod's changed files; what they replace is copied to the mod's .editor_backups first. "
             "With "
             "reload (the default) the running map reads them.",
             R"("reload":{"type":"boolean"})", "", &t_save, true},
            {"mesh_new",
             "Makes a new empty editable mesh of the mod, placed at position, and opens it. Add faces with "
             "mesh_op.",
             SH_VEC("position",
                    "metres") R"(,"name":{"type":"string","description":"the file's name, <mod>/<name>.glb"})",
             "", &t_mesh_new, true},
            {"make_unique",
             "Gives placed models that draw a mesh other objects draw too (copies of one thing) a copy of that mesh "
             "under a new name, so editing them leaves the other copies alone: one new mesh for all the keys, or "
             "with each one for every key. One step of the undo list.",
             SH_KEYS
             R"(,"name":{"type":"string","description":"the new mesh's name; left out: <mesh>_2"},"each":{"type":"boolean"})",
             "", &t_make_unique, true},
            {"mesh_from_model",
             "Copies the triangles of a placed model or of a piece of the game's map (list_pieces) into an "
             "editable mesh of the mod standing in the same place; a placed model of the mod is replaced by "
             "it.",
             R"("key":{"type":"string","description":"left out: the selection"},"name":{"type":"string","description":"the name of the new mesh: small letters, digits, _; left out: a suggested one"})",
             "", &t_mesh_from_model, true},
            {"mesh_edit",
             "Opens an editable mesh in the editor's window (part: faces, edges, points; none leaves) and "
             "selects "
             "parts of it.",
             R"("key":{"type":"string"},"name":{"type":"string","description":"of the mesh a model of the game becomes"},"part":{"type":"string"},"faces":{"type":"array","items":{"type":"integer"}},"verts":{"type":"array","items":{"type":"integer"}},"edges":{"type":"array","items":{"type":"integer"},"description":"pairs of points"})",
             "", &t_mesh_edit, true},
            {"mesh_get",
             "An editable mesh: its file, where it stands, its points (metres in its own space, y down), faces "
             "with texture coordinates, and pictures.",
             R"("key":{"type":"string","description":"left out: the open mesh"},"limit":{"type":"integer","description":"points and faces listed, 400 by default"})",
             "", &t_mesh_get, true},
            {"mesh_op",
             "Changes an editable mesh, one undo step. op: add_polygon (corners), add_quad / add_box / "
             "add_stairs "
             "(at, size [width, height, depth], steps), add_plane / add_wall_strip (corners on the ground, "
             "height), translate (by), rotate (axis 0..2, degrees, pivot), scale (factors, pivot), extrude "
             "(faces "
             "or edges, by), split_edge (edges, t), split_face (faces, verts), merge (verts, at), weld "
             "(distance), "
             "subdivide (faces or all, cuts), loop_cut (edges, t), poke (faces, at), flip, delete, double_sided (on), "
             "set_texture (texture, palette, texel_center), paint (the "
             "brush), "
             "uv_move (the picture slid by texels [u, v], turned by degrees and sized by scale about the point "
             "`about` of the picture, by default the faces' middle), uv_continue (from: the face whose picture "
             "goes on over the other faces across shared edges), uv_reset, "
             "uv_fit (lo, hi), uv_planar (density, width, height), uv_transform (shift, turns, mirror_u, "
             "mirror_v), undo, redo. Parts are named by faces, verts, edges (pairs) or all=true. Coordinates "
             "are "
             "metres in the mesh's own space (y down).",
             R"("op":{"type":"string"},"key":{"type":"string","description":"left out: the open mesh"},"faces":{"type":"array","items":{"type":"integer"}},"verts":{"type":"array","items":{"type":"integer"}},"edges":{"type":"array","items":{"type":"integer"}},"all":{"type":"boolean"},"corners":{"type":"array","items":{"type":"array","items":{"type":"number"}}},)" SH_VEC(
                 "at", "metres") "," SH_VEC("size",
                                            "width, height, depth") "," SH_VEC("by",
                                                                               "metres") "," SH_VEC("pivot",
                                                                                                    "metres") "," SH_VEC("factors",
                                                                                                                         "times") R"(,"height":{"type":"number"},"steps":{"type":"integer"},"axis":{"type":"integer"},"degrees":{"type":"number"},"texels":{"type":"array","items":{"type":"number"}},"about":{"type":"array","items":{"type":"number"}},"from":{"type":"integer"},"t":{"type":"number"},"cuts":{"type":"integer"},"distance":{"type":"number"},"on":{"type":"boolean"},"texture":{"type":"string"},"palette":{"type":"integer"},"texel_center":{"type":"boolean"},"semi_transparent":{"type":"boolean"},"lo":{"type":"array","items":{"type":"number"}},"hi":{"type":"array","items":{"type":"number"}},"shift":{"type":"array","items":{"type":"number"}},"density":{"type":"number"},"width":{"type":"integer"},"turns":{"type":"integer"},"mirror_u":{"type":"boolean"},"mirror_v":{"type":"boolean"})",
             R"("op")", &t_mesh_op, true},
            {"snap",
             "Snapping and what is built on it. Settings (each optional, all answered): grid, vertex, edge, "
             "face "
             "(what a dragged thing's grabbed corner goes to), pixels (the pointer's reach), weld, seams (the "
             "overlay of open edges and gaps), tolerance (metres), through_walls and xray (whether overlays "
             "are "
             "hidden behind the world's surfaces), grid_y and grid_follows (the grid plane's height). op: "
             "drop_to_floor (keys: straight down to the first surface below), align (keys, axis x|y|z, mode "
             "min|centre|max: to the last key's box), corner_to_corner (keys, from, to, within: the things' "
             "corner nearest to `from` is put exactly on the corner of anything else nearest to `to`), "
             "match_edge (key of an editable mesh, edge [point, point], a, b: the mesh is turned and moved so "
             "the "
             "edge lies on the line a-b), seams (key: counts of open edges, of border points that sit exactly "
             "on "
             "another thing's point, and the gaps nearer than the tolerance). World metres, y down.",
             R"("op":{"type":"string"},"key":{"type":"string"},"keys":{"type":"array","items":{"type":"string"}},"grid":{"type":"boolean"},"vertex":{"type":"boolean"},"edge":{"type":"array","items":{"type":"integer"},"description":"for match_edge; a boolean sets the edge mode"},"face":{"type":"boolean"},"pixels":{"type":"integer"},"weld":{"type":"boolean"},"seams":{"type":"boolean"},"tolerance":{"type":"number"},"through_walls":{"type":"boolean"},"xray":{"type":"boolean"},"grid_y":{"type":"number"},"grid_follows":{"type":"boolean"},"axis":{"type":"string"},"mode":{"type":"string"},"within":{"type":"number"},"from":{"type":"array","items":{"type":"number"}},"to":{"type":"array","items":{"type":"number"}},"a":{"type":"array","items":{"type":"number"}},"b":{"type":"array","items":{"type":"number"}})",
             "", &t_snap, false},
            {"mesh_clip",
             "Faces between meshes, and cutting a mesh. op: copy / cut (faces or all=true of the mesh `key`; "
             "they "
             "keep their pictures and coordinates and stay copied across maps), paste (at: the point their "
             "middle "
             "on the ground is put at; into the mesh `key`, or with no key as a new mesh of the mod), "
             "duplicate "
             "(in place), separate (the faces become a mesh of their own), join (keys: the first model takes "
             "the "
             "others in, each made editable first; points within the weld distance are sewn; main: the one of the "
             "keys that takes the others in and keeps its name, file, id and record), merge_into (target: "
             "the placed model whose mesh takes the faces, sewn the same way; no target: a new mesh), rename "
             "(name: another name for the mesh of `key`, its model id and files). name: the name of the mesh "
             "separate, join or a conversion makes (small letters, digits, _; left out: a suggested one). "
             "crop_box (lo, hi: what is outside is cut off), crop_plane "
             "(point, normal: what is behind the plane is cut off). World metres, y down.",
             R"("op":{"type":"string"},"key":{"type":"string","description":"left out: the open mesh"},"name":{"type":"string"},"target":{"type":"string"},"main":{"type":"string"},"keys":{"type":"array","items":{"type":"string"}},"faces":{"type":"array","items":{"type":"integer"}},"all":{"type":"boolean"},)" SH_VEC(
                 "at", "metres") "," SH_VEC("lo",
                                            "metres") "," SH_VEC("hi",
                                                                 "metres") "," SH_VEC("point",
                                                                                      "metres") "," SH_VEC("normal",
                                                                                                           "the side "
                                                                                                           "kept"),
             R"("op")", &t_mesh_clip, true},
            {"list_textures",
             "The pictures the loaded map uses (texture, palette, size); all=true adds every picture file of "
             "the "
             "game's data and the mod.",
             R"("filter":{"type":"string"},"all":{"type":"boolean"},"limit":{"type":"integer"})", "", &t_list_textures,
             false},
            {"eyedropper",
             "Takes the picture of the surface a ray meets (the game's geometry or a mesh of the mod) as the "
             "brush: its part of the picture and its texels a metre.",
             SH_VEC("target", "a point of the surface") "," SH_VEC("from", "left out: the camera"), R"("target")",
             &t_eyedropper, true},
            {"set_brush",
             "Sets the brush that mesh_op paint lays: a picture, its part (lo, hi in 0..1), the texels a "
             "metre, "
             "tile.",
             R"("texture":{"type":"string"},"palette":{"type":"integer"},"lo":{"type":"array","items":{"type":"number"}},"hi":{"type":"array","items":{"type":"number"}},"texels_per_metre":{"type":"number"},"tile":{"type":"boolean"})",
             "", &t_set_brush, true},
            {"finish_shape",
             "Ends the tool of several clicks (draw polygon, wall strip, collision wall) with the points "
             "clicked "
             "so far, as Enter does.",
             "", "", &t_finish_shape, true},
            {"set_tool", "Chooses the tool of the editor's window by name.", R"("tool":{"type":"string"})", R"("tool")",
             &t_set_tool, false},
            {"undo", "Takes back the last step.", "", "", &t_undo, true},
            {"redo", "Does the step taken back again.", "", "", &t_redo, true},
            {"restore_backup", "Puts the files of a backup back; what they replace is backed up first.",
             R"("name":{"type":"string","description":"as list_backups gives it"})", R"("name")", &t_restore_backup,
             true},
            {"play", "Saves and lets the game run on the map from a place (left out: under the camera).",
             SH_VEC("position", "metres"), "", &t_play, true},
            {"unused_files",
             "The model files below the mod's convert/models that nothing in the mod names (no map's objects, no "
             "data, no script): each with its files, size, whether it is surely unused (a mesh the editor made) "
             "and why. clean: the files (\"<mod>/<name>.glb\") to move into .editor_backups/<date_time>/unused "
             "(restore_backup puts them back; nothing is deleted); clean_sure: all the surely unused ones; "
             "window: opens the editor's window of the list.",
             R"("clean":{"type":"array","items":{"type":"string"}},"clean_sure":{"type":"boolean"},"window":{"type":"boolean"})",
             "", &t_unused_files, true},
            {"list_backups", "The backups the saves have kept in the mod's .editor_backups, newest first.", "", "",
             &t_list_backups, true},
        };
    return table;
}

#undef SH_KEYS
#undef SH_VEC

// `mapedit place_model map=map2_s00 model=X position=1,0,2`: words of key=value as a JSON object. A value is a
// number, true or false, a list of numbers (commas), a list of such lists (slashes: the console ends a
// command at a semicolon) or a string.
json::Value words_to_arguments(const std::vector<std::string>& words, std::size_t from) {
    const auto scalar = [](const std::string& word) {
        if (word == "true" || word == "false") return json::Value::from_bool(word == "true");
        char* end = nullptr;
        const double v = std::strtod(word.c_str(), &end);
        if (!word.empty() && end != nullptr && *end == '\0') return json::Value::from_real(v);
        return json::Value::from_string(word);
    };
    const auto split = [](const std::string& s, char by) {
        std::vector<std::string> out(1);
        for (const char c : s) {
            if (c == by) {
                out.emplace_back();
            } else {
                out.back().push_back(c);
            }
        }
        return out;
    };
    const auto list = [&](const std::string& word) {
        json::Value a = json::Value::empty_array();
        for (const std::string& part : split(word, ',')) a.array_mut().push_back(scalar(part));
        return a;
    };
    json::Value args = json::Value::empty_object();
    for (std::size_t i = from; i < words.size(); ++i) {
        const std::size_t eq = words[i].find('=');
        if (eq == std::string::npos) continue;
        const std::string key = words[i].substr(0, eq), value = words[i].substr(eq + 1);
        const bool plural = key == "keys" || key == "points" || key == "faces" || key == "verts" || key == "edges";
        if (key == "points" || key == "corners" || key == "zone") {
            json::Value a = json::Value::empty_array();
            for (const std::string& part : split(value, '/')) a.array_mut().push_back(list(part));
            args.set(key, std::move(a));
        } else if (value.find(',') != std::string::npos || plural) {
            args.set(key, list(value));
        } else {
            args.set(key, scalar(value));
        }
    }
    return args;
}

void log_result(const std::string& name, const ToolResult& r) {
    if (r.error) {
        SH_WARN("[MAPEDIT] %s: %s", name.c_str(), r.text.c_str());
    } else {
        SH_LOG("[MAPEDIT] %s: %s", name.c_str(), r.text.c_str());
    }
}

void add_command() {
    using sh::console::ArgSpec;
    using sh::console::ArgType;
    sh::console::CommandSpec c;
    c.name = "mapedit";
    c.group = "debug";
    c.help = "run a tool of the map editor: mapedit <tool> [key=value ...] (docs/modding/map-editor.md)";
    c.details =
        "The tools are the automation server's: get_scene, place_model, set_transform, translate, add_floor, "
        "add_wall, save, undo... A value is a number, a word, a list (1,0,2) or a list of points (0,0/1,0).";
    c.args = {ArgSpec{"tool", ArgType::String, false, "the tool's name", {}, {}},
              ArgSpec{"arguments", ArgType::Rest, true, "key=value words", {}, {}}};
    c.run = [](sh::console::Context& ctx, const sh::console::Args& args) -> Result<void> {
        const std::string name = args.str(0);
        std::vector<std::string> words;
        std::string word;
        for (const char ch : args.joined(1) + " ") {
            if (ch != ' ') {
                word.push_back(ch);
            } else if (!word.empty()) {
                words.push_back(std::exchange(word, {}));
            }
        }
        const json::Value arguments = words_to_arguments(words, 0);
        // Run at an update, where the editor's own edits run, and one after another: a line of a script that
        // follows a tool still waiting for its frame waits too.
        s_console_calls.push_back({name, arguments});
        ctx.out.info("mapedit: " + name);
        return Result<void>::ok();
    };
    (void)sh::console::global_registry().add(std::move(c));
}

void start_server() {
    const sh::devtools::MapEditorStart& start = sh::devtools::map_editor_start();
    if (!start.automation) return;
    s_protocol = std::make_unique<mcp::Protocol>(
        "silent-hill-pc-map-editor", "1",
        "The map editor of Silent Hill PC, open on one map with one mod chosen. get_scene lists what the mod adds to "
        "the map; the other tools edit it, each a step of the editor's undo list; save writes the mod's files (a "
        "backup first). Units are metres with y down (up is negative) and degrees. screenshot shows the view.",
        tool_table(), [](const std::string& name, const json::Value& arguments) { return run_tool(name, arguments); });
    std::string error;
    if (!s_server.start(start.automation_port, &error)) {
        SH_ERR("[MAPEDIT] the automation server did not start on 127.0.0.1:%d: %s", start.automation_port,
               error.c_str());
        s_protocol.reset();
        return;
    }
    SH_LOG("[MAPEDIT] the automation server listens on http://127.0.0.1:%d%s", s_server.port(),
           std::string(mcp::kEndpoint).c_str());
}

}  // namespace

std::vector<mcp::Tool> tool_table() {
    std::vector<mcp::Tool> out;
    for (const Entry& e : entries()) {
        std::string schema = R"({"type":"object","properties":{)" + e.properties + "}";
        if (!e.required.empty()) schema += R"(,"required":[)" + e.required + "]";
        out.push_back({e.name, e.description, schema + "}"});
    }
    return out;
}

std::optional<ToolResult> run_tool(const std::string& name, const json::Value& arguments) {
    for (const Entry& e : entries()) {
        if (e.name != name) continue;
        if (s_waiting) return fail("the editor is still answering the tool before this one");
        if (e.needs_document && doc() == nullptr)
            return fail(state().mod_id.empty() ? "no mod is chosen (choose_mod, or start with --mod)"
                                               : "the editor is not open on a map yet");
        const json::Value empty = json::Value::empty_object();
        return e.run(arguments.is_object() ? arguments : empty);
    }
    return fail("no tool " + name);
}

void automation_update() {
    if (!s_command_added) {
        s_command_added = true;
        add_command();
    }
    // Once the editor has opened: the tools then have a map to work on.
    if (!s_server_tried && active()) {
        s_server_tried = true;
        start_server();
    }
    if (s_waiting) {
        std::optional<ToolResult> r = s_waiting->ask();
        if (!r && ++s_waiting->frames > kWaitFrames) r = fail("no answer in time");
        if (r) {
            const bool console = s_waiting->from_console;
            s_waiting.reset();
            if (console) {
                log_result(s_waiting_name, *r);
            } else if (s_protocol) {
                s_server.complete(*s_protocol, *r);
            }
        }
    }
    while (!s_waiting && !s_console_calls.empty()) {
        const auto [name, arguments] = std::move(s_console_calls.front());
        s_console_calls.pop_front();
        s_console_call = true;
        s_waiting_name = name;
        const std::optional<ToolResult> r = run_tool(name, arguments);
        s_console_call = false;
        if (r) log_result(name, *r);
    }
    if (s_protocol && s_server.running() && !(s_waiting && s_waiting->from_console)) s_server.poll(*s_protocol);
}

std::string automation_status() {
    if (!s_server.running()) return {};
    return "automation: http://127.0.0.1:" + std::to_string(s_server.port()) + std::string(mcp::kEndpoint) + ", " +
           std::to_string(s_server.served()) + " requests";
}

}  // namespace sh::tools::mapedit
