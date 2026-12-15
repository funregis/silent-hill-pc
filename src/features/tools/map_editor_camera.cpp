// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The camera zones of a mod in the map editor (docs/modding/map-editor.md, "Cameras"): a zone drawn by two clicks
// and named, the presets of its behaviour, the rows of every key of its record, the handles of the camera's box,
// place and direction, the copy of one of the game's zones, the zones handed to the game as the document has them,
// and the look through the game's camera for a character standing at a point.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include "engine/camera/game_camera.h"
#include "engine/devtools/tool_mode.h"
#include "engine/log/sh_log.h"
#include "engine/maps/map_runtime.h"
#include "features/tools/map_editor_internal.h"
#include "features/tools/tools_internal.h"
#include "formats/common/json.h"
#include "formats/convert/mapdata/mapdata.h"
#include "input/camera_style.h"

namespace sh::tools::mapedit {

namespace {

namespace cam = sh::camera;
using json::Value;

constexpr double kPi = std::numbers::pi;
constexpr Color kRoadColor{1.0f, 0.75f, 0.15f, 0.95f};
constexpr Color kShotColor{1.0f, 0.35f, 0.75f, 1.0f};
constexpr Color kOverlapColor{1.0f, 0.3f, 0.2f, 0.9f};
// The game frames a look through the camera lasts at most, and the still frames that end it sooner.
constexpr int kPreviewFrames = 240;
constexpr int kPreviewStill = 12;

Vec3 v3(const me::Vec3& a) { return {a[0], a[1], a[2]}; }
me::Vec3 a3(const Vec3& a) { return {a.x, a.y, a.z}; }

constexpr const char* kPresetIds[] = {"street", "room", "rail", "shot"};
constexpr const char* kPresetWords[] = {"street: follows behind", "room: from a corner", "corridor: along a rail",
                                        "fixed shot"};
constexpr const char* kPresetTips[] = {
    "The camera walks behind the character, anywhere inside the zone, as on the streets of the game.",
    "The camera stands in the corner of the zone nearest to the view and turns to the character, lower when he is far "
    "and higher when he is near.",
    "The camera rides a line along the middle of the zone, keeps a step or two behind the character and looks at "
    "him.",
    "The camera stands where the view is now and keeps the view's direction: the picture does not move."};

constexpr const char* kMoves[] = {"0: follows behind the character", "1: stays in its box, turns to the character",
                                  "2: keeps one direction (a rail or a still shot)", "3: over the shoulder",
                                  "4: through a door"};
constexpr const char* kMoveY[] = {"0: follows the character's head", "1: low when he is far, high when near",
                                  "2: high when he is far, low when near", "3: anywhere between the two heights"};
constexpr const char* kSizes[] = {"0: tiny, 1.8 m behind", "1: small, 2 m behind", "2: wide, 2.5 m behind",
                                  "3: outdoor, 2.5 m behind"};
constexpr const char* kTypes[] = {"0: road, the lowest",          "1: effect, before the roads",
                                  "2: event, first of all",       "3: road (low, counted as 0)",
                                  "4: road (high, counted as 0)", "5: self view only (counted as 0)"};
constexpr const char* kTypeShort[] = {"road", "effect", "event", "road", "road", "road"};

struct FlagRow {
    int bit;
    const char* label;
    const char* tip;
};
constexpr FlagRow kFlags[] = {
    {2, "cut in", "The camera jumps to its place when the zone engages, instead of gliding there."},
    {4, "cut out", "The camera jumps away when the zone is left."},
    {8, "never in front", "A follow camera does not swing round to face the character."},
    {16, "limit the look up", "The aim does not rise over the zone's top while the character looks far."},
    {32, "only with no enemy near", "The zone engages only while no enemy is near."},
    {64, "only with an enemy near", "The zone engages only while an enemy is near."},
    {128, "joins its neighbours", "Zones of one kind with this switch on work as one road between them."}};

// The keys of a zone's behaviour: a preset replaces them all.
constexpr const char* kBehaviourKeys[] = {"road_area",      "flags",       "area_size",   "road_type",
                                          "move_y",         "camera_move", "road_max_y",  "road_min_y",
                                          "watch_offset_y", "lens_flare",  "fix_angle_x", "fix_angle_y"};

void put(char* to, std::size_t cap, const std::string& text) { std::snprintf(to, cap, "%s", text.c_str()); }

Value real(double v) { return Value::from_real(std::round(v * 10000.0) / 10000.0 + 0.0); }

Value area_value(const std::array<double, 4>& box) {
    Value list = Value::empty_array();
    for (const double v : box) list.array_mut().push_back(real(v));
    return list;
}

// Degrees to the record's angle (256 a turn, -128..127) and back.
int angle_units(double degrees) {
    int units = static_cast<int>(std::lround(degrees * 256.0 / 360.0)) % 256;
    if (units > 127) units -= 256;
    if (units < -128) units += 256;
    return units;
}
double angle_degrees(int units) { return units * 360.0 / 256.0; }

double number_of(const me::Item& it, std::string_view key, double fallback) {
    for (const auto& [name, value] : it.numbers)
        if (name == key) return value;
    return fallback;
}

// The zone as the game has it now (the document's zones are handed over on every change).
const sh::maps::ModCameraInfo* live(const std::string& id) {
    for (const sh::maps::ModCameraInfo& c : sh::maps::map_runtime().mod_cameras())
        if (c.id == id && !c.removed) return &c;
    return nullptr;
}

// Every number of a zone's behaviour, as the game reads the record (a key left out has the engine's value).
struct Shape {
    std::array<double, 4> road{};
    int flags = 0, area_size = 2, road_type = 0, move_y = 0, camera_move = 0, lens_flare = 0, angle_x = 0, angle_y = 0;
    double max_y = 6.0, min_y = -6.0, watch = -0.6875;
};

Shape shape_of(const cam::CameraRoad& r) {
    Shape s;
    s.road = {r.road_area.min_x / 16.0, r.road_area.max_x / 16.0, r.road_area.min_z / 16.0, r.road_area.max_z / 16.0};
    s.flags = r.flags;
    s.area_size = static_cast<int>(r.area_size);
    s.road_type = static_cast<int>(r.road_type);
    s.move_y = r.move_y_type;
    s.camera_move = static_cast<int>(r.camera_move);
    s.lens_flare = r.lens_flare;
    s.angle_x = r.fix_angle_x;
    s.angle_y = r.fix_angle_y;
    s.max_y = r.road_max_y / 16.0;
    s.min_y = r.road_min_y / 16.0;
    s.watch = r.watch_offset_y / 16.0;
    return s;
}

Shape shape_of(const me::Item& it) {
    if (const sh::maps::ModCameraInfo* c = live(it.id)) return shape_of(c->road);
    Shape s;
    const bool fixed = it.detail == "fixed";
    if (it.points.size() == 2) s.road = {it.points[0][0], it.points[1][0], it.points[0][1], it.points[1][1]};
    if (it.road) s.road = *it.road;
    s.flags = static_cast<int>(number_of(it, "flags", 0));
    s.area_size = static_cast<int>(number_of(it, "area_size", fixed ? 1 : 2));
    s.road_type = static_cast<int>(number_of(it, "road_type", fixed ? 2 : 0));
    s.move_y = static_cast<int>(number_of(it, "move_y", 0));
    s.camera_move = static_cast<int>(number_of(it, "camera_move", 0));
    s.lens_flare = static_cast<int>(number_of(it, "lens_flare", 0));
    s.angle_x = static_cast<int>(number_of(it, "fix_angle_x", 0));
    s.angle_y = static_cast<int>(number_of(it, "fix_angle_y", 0));
    s.max_y = number_of(it, "road_max_y", 6.0);
    s.min_y = number_of(it, "road_min_y", -6.0);
    s.watch = number_of(it, "watch_offset_y", fixed ? -1.0 : -0.6875);
    return s;
}

int priority_of(int road_type) { return road_type == 2 ? 2 : road_type == 1 ? 1 : 0; }

std::string behaviour_words(const me::Item& it, const Shape& s) {
    if (it.detail == "fixed") return it.look_at ? "stands still, keeps a point in the picture" : "stands still";
    if (it.detail == "off") return "switches a zone of the map off";
    const bool point = s.road[0] == s.road[1] && s.road[2] == s.road[3];
    const bool line = !point && (s.road[0] == s.road[1] || s.road[2] == s.road[3]);
    switch (s.camera_move) {
        case 0:
            return "follows behind";
        case 1:
            return point ? "from one place, turns to the character" : "inside its box, turns to the character";
        case 2:
            return point ? "a still shot" : line ? "along a rail" : "one direction, inside its box";
        case 3:
            return "over the shoulder";
        case 4:
            return "through a door";
        default:
            return "move " + std::to_string(s.camera_move);
    }
}

// --- presets ---

struct Shot {
    me::Vec3 eye{};
    double yaw = 0.0, pitch = 0.0;  // degrees; pitch + looks down, as the editor's view
};

Shot view_shot() {
    Shot s;
    s.eye = a3(camera_position());
    camera_angles(&s.yaw, &s.pitch);
    return s;
}

// The record of a preset over the rectangle (min x, max x, min z, max z), on ground at the height `ground`.
Value preset_record(int preset, const std::array<double, 4>& zone, double ground, const Shot& shot) {
    Value r = Value::empty_object();
    r.set("kind", Value::from_string("zone"));
    r.set("switch_area", area_value(zone));
    const auto whole = [&r](const char* key, int v) { r.set(key, Value::from_integer(v)); };
    const double mid_x = (zone[0] + zone[1]) * 0.5, mid_z = (zone[2] + zone[3]) * 0.5;
    switch (preset) {
        case 1: {
            // The corner nearest to the view, a little inside the zone.
            const double x = std::abs(shot.eye[0] - zone[0]) < std::abs(shot.eye[0] - zone[1]) ? zone[0] : zone[1];
            const double z = std::abs(shot.eye[2] - zone[2]) < std::abs(shot.eye[2] - zone[3]) ? zone[2] : zone[3];
            const double in_x = x + (mid_x > x ? 1.2 : -1.2), in_z = z + (mid_z > z ? 1.2 : -1.2);
            const double across = std::atan2(mid_x - in_x, mid_z - in_z) * 180.0 / kPi;
            r.set("road_area", area_value({in_x, in_x, in_z, in_z}));
            whole("camera_move", 1);
            whole("move_y", 1);
            whole("area_size", 0);
            whole("flags", 6);
            r.set("road_max_y", real(ground - 1.4));
            r.set("road_min_y", real(ground - 2.4));
            r.set("watch_offset_y", real(-1.0));
            whole("fix_angle_x", angle_units(across - 60.0));
            whole("fix_angle_y", angle_units(across + 60.0));
            break;
        }
        case 2: {
            // On its line the camera keeps behind the character and looks at him, as on the rails of the game.
            const bool along_x = zone[1] - zone[0] >= zone[3] - zone[2];
            r.set("road_area", area_value(along_x ? std::array<double, 4>{zone[0], zone[1], mid_z, mid_z}
                                                  : std::array<double, 4>{mid_x, mid_x, zone[2], zone[3]}));
            whole("camera_move", 1);
            whole("move_y", 1);
            whole("area_size", 1);
            whole("flags", 6);
            r.set("road_max_y", real(ground - 1.6));
            r.set("road_min_y", real(ground - 2.3));
            r.set("watch_offset_y", real(-1.0));
            whole("fix_angle_x", angle_units(along_x ? 90.0 : 0.0));
            whole("fix_angle_y", angle_units(along_x ? 90.0 : 0.0));
            break;
        }
        case 3:
            r.set("road_area", area_value({shot.eye[0], shot.eye[0], shot.eye[2], shot.eye[2]}));
            whole("camera_move", 2);
            whole("move_y", 3);
            whole("area_size", 1);
            whole("road_type", 2);
            whole("flags", 6);
            r.set("road_max_y", real(shot.eye[1]));
            r.set("road_min_y", real(shot.eye[1]));
            r.set("watch_offset_y", real(-1.0));
            whole("fix_angle_x", angle_units(-shot.pitch));
            whole("fix_angle_y", angle_units(shot.yaw));
            break;
        default:
            whole("camera_move", 0);
            whole("move_y", 0);
            whole("area_size", 2);
            whole("flags", 16);
            r.set("road_max_y", real(ground + 6.0));
            r.set("road_min_y", real(ground - 6.0));
            r.set("watch_offset_y", real(0.5));
            break;
    }
    return r;
}

int preset_index(const std::string& id) {
    for (int i = 0; i < 4; ++i)
        if (id == kPresetIds[i]) return i;
    return -1;
}

double ground_near(double x, double z) {
    if (const std::optional<double> y = ground_height(x, z)) return *y;
    return last_pick().hit ? last_pick().point.y : 0.0;
}

// Gives a zone that is there the behaviour of a preset; its name, its place and its conditions stay.
Result<void> apply_preset(const me::Item& it, int preset) {
    if (it.points.size() != 2) return Result<void>::fail("the zone has no box of its own");
    me::Document& d = *doc();
    const std::array<double, 4> zone{it.points[0][0], it.points[1][0], it.points[0][1], it.points[1][1]};
    const Value record =
        preset_record(preset, zone, ground_near((zone[0] + zone[1]) * 0.5, (zone[2] + zone[3]) * 0.5), view_shot());
    const std::string key = it.key;
    d.begin_group(std::string("preset ") + kPresetIds[preset]);
    Result<void> done = d.set_camera_kind(key, "zone", {});
    for (const char* gone : kBehaviourKeys)
        if (done) done = d.erase_field(key, gone);
    for (const auto& [name, value] : record.members()) {
        if (!done || name == "kind" || name == "switch_area") continue;
        if (name == "road_area") {
            const std::vector<Value>& a = value.array();
            done = d.set_area(key, "road_area", {a[0].number(), a[1].number(), a[2].number(), a[3].number()});
        } else {
            done = d.set_number(key, name, value.number());
        }
    }
    d.end_group();
    return done;
}

// --- the game's own zones ---

std::string base_words(int index, const cam::CameraRoad& r) {
    const Shape s = shape_of(r);
    const sh::maps::MapRuntime& map = sh::maps::map_runtime();
    const double x = (r.switch_area.min_x + r.switch_area.max_x) / 32.0;
    const double z = (r.switch_area.min_z + r.switch_area.max_z) / 32.0;
    const int room = map.has_rooms() ? map.room_at(static_cast<int>(x * 4096.0), static_cast<int>(z * 4096.0)) : 0;
    me::Item none;
    none.detail = "zone";
    char text[200];
    std::snprintf(text, sizeof text, "%d: %s, %s; room %d, at %.0f, %.0f", index, behaviour_words(none, s).c_str(),
                  kTypeShort[std::clamp(s.road_type, 0, 5)], room, x, z);
    return text;
}

Value base_record(const cam::CameraRoad& r, const me::Point& shift, double lift) {
    const Shape s = shape_of(r);
    Value v = Value::empty_object();
    v.set("kind", Value::from_string("zone"));
    v.set("switch_area", area_value({r.switch_area.min_x / 16.0 + shift[0], r.switch_area.max_x / 16.0 + shift[0],
                                     r.switch_area.min_z / 16.0 + shift[1], r.switch_area.max_z / 16.0 + shift[1]}));
    v.set("road_area",
          area_value({s.road[0] + shift[0], s.road[1] + shift[0], s.road[2] + shift[1], s.road[3] + shift[1]}));
    // Bit 0 ends the map's own list; a mod's zone does not carry it.
    v.set("flags", Value::from_integer(s.flags & ~1));
    v.set("area_size", Value::from_integer(s.area_size));
    v.set("road_type", Value::from_integer(s.road_type));
    v.set("move_y", Value::from_integer(s.move_y));
    v.set("camera_move", Value::from_integer(s.camera_move));
    v.set("road_max_y", real(s.max_y + lift));
    v.set("road_min_y", real(s.min_y + lift));
    v.set("watch_offset_y", real(s.watch));
    v.set("lens_flare", Value::from_integer(s.lens_flare));
    v.set("fix_angle_x", Value::from_integer(s.angle_x));
    v.set("fix_angle_y", Value::from_integer(s.angle_y));
    return v;
}

// --- the window of a new zone ---

struct Asking {
    bool open = false;
    std::array<double, 4> zone{};
    double ground = 0.0;
    char name[96] = "";
    int preset = 0;
    std::string error;
};
Asking s_ask;
bool s_armed = false;
char s_rename[96] = "";
std::string s_rename_of;
int s_copy_choice = -1;

std::string free_name(const char* base) {
    for (int n = 1;; ++n) {
        const std::string name = std::string(base) + "_" + std::to_string(n);
        if (doc()->find("camera:" + state().mod_id + ":" + name) == nullptr) return name;
    }
}

void added(const Result<std::string>& made, const char* what) {
    if (made) {
        set_tool(Tool::Move);
        select({made.value()});
        state().layers.cameras = true;
        state().status = std::string(what) + " " + made.value() + ": its rows are in the Selection panel";
    } else {
        state().status = made.error();
    }
}

void draw_asking() {
    if (!s_ask.open) return;
    if (doc() == nullptr) {
        s_ask.open = false;
        return;
    }
    const ImGuiViewport* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    bool open = true;
    if (ImGui::Begin("New camera zone###mapedit_ask_camera", &open,
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking)) {
        ImGui::SetNextItemWidth(360);
        ImGui::InputText("name", s_ask.name, sizeof(s_ask.name));
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("\"%s:<name>\": small Latin letters, digits and _", state().mod_id.c_str());
        ImGui::SetNextItemWidth(360);
        ImGui::Combo("behaviour", &s_ask.preset, kPresetWords, 4);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 420.0f);
        ImGui::TextDisabled("%s", kPresetTips[s_ask.preset]);
        ImGui::TextDisabled("Every number of it is in the Selection panel afterwards.");
        ImGui::PopTextWrapPos();
        if (!s_ask.error.empty()) ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "%s", s_ask.error.c_str());
        if (ImGui::Button("create") || ImGui::IsKeyPressed(ImGuiKey_Enter, false)) {
            const auto made =
                add_camera_preset(kPresetIds[s_ask.preset], s_ask.zone, s_ask.ground, s_ask.name, std::nullopt);
            if (made) {
                added(made, "added");
                s_ask.open = false;
            } else {
                s_ask.error = made.error();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("cancel")) s_ask.open = false;
    }
    ImGui::End();
    if (!open) s_ask.open = false;
}

// --- rows ---

int s_row_gesture = 0;

// A number dragged in a row: the steps of one drag fold into one of the undo list.
bool drag_row(const char* label, double* v, float speed, const char* format) {
    const bool changed = ImGui::DragScalar(label, ImGuiDataType_Double, v, speed, nullptr, nullptr, format);
    if (ImGui::IsItemActivated()) s_row_gesture = next_gesture();
    return changed;
}

void hint(const char* text) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%s", text);
    ImGui::PopTextWrapPos();
}

void report(const Result<void>& done) {
    if (!done) state().status = done.error();
}

void set_number(const me::Item& it, const char* key, double value, bool dragged = false) {
    me::Document& d = *doc();
    d.begin("set", dragged ? s_row_gesture : 0);
    report(d.set_number(it.key, key, value));
    d.commit();
}

void set_box(const me::Item& it, const char* key, const std::array<double, 4>& box) {
    me::Document& d = *doc();
    d.begin("set", s_row_gesture);
    report(d.set_area(it.key, key, box));
    d.commit();
}

void name_row(const me::Item& it) {
    if (s_rename_of != it.key) {
        s_rename_of = it.key;
        put(s_rename, sizeof(s_rename), it.id);
    }
    ImGui::SetNextItemWidth(-90);
    const bool entered = ImGui::InputText("##name", s_rename, sizeof(s_rename), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if ((ImGui::Button("rename") || entered) && it.id != s_rename) {
        const Result<std::string> done = doc()->rename(it.key, s_rename);
        if (done) {
            s_rename_of = done.value();
            select({done.value()});
            state().status = "renamed to " + std::string(s_rename);
        } else {
            state().status = done.error();
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("\"%s:<name>\": small Latin letters, digits and _; Enter in the field does the same",
                          state().mod_id.c_str());
}

bool box_rows(const char* id, std::array<double, 4>* box) {
    static constexpr const char* kEdges[] = {"low x", "high x", "low z", "high z"};
    bool changed = false;
    ImGui::PushID(id);
    for (int i = 0; i < 4; ++i) {
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
        changed =
            drag_row(kEdges[i], &(*box)[static_cast<std::size_t>(i)], static_cast<float>(state().step * 0.2), "%.3f") ||
            changed;
    }
    ImGui::PopID();
    return changed && (*box)[0] <= (*box)[1] && (*box)[2] <= (*box)[3];
}

struct Overlap {
    std::string name;
    int priority = 0;
};

bool boxes_meet(const std::array<double, 4>& a, const std::array<double, 4>& b) {
    return a[0] < b[1] && b[0] < a[1] && a[2] < b[3] && b[2] < a[3];
}

std::array<double, 4> switch_box(const me::Item& it) {
    return {it.points[0][0], it.points[1][0], it.points[0][1], it.points[1][1]};
}

std::vector<Overlap> overlaps_of(const me::Item& it) {
    std::vector<Overlap> out;
    if (it.points.size() != 2) return out;
    const std::array<double, 4> mine = switch_box(it);
    for (const me::Item& other : doc()->items()) {
        if (other.kind != me::Kind::Camera || other.key == it.key || other.points.size() != 2) continue;
        if (boxes_meet(mine, switch_box(other))) out.push_back({other.id, priority_of(shape_of(other).road_type)});
    }
    const std::vector<cam::CameraRoad>& base = sh::maps::map_runtime().camera_zones();
    for (std::size_t i = 0; i < base.size(); ++i) {
        const cam::Area& a = base[i].switch_area;
        if ((base[i].flags & 1) != 0) break;
        if (boxes_meet(mine, {a.min_x / 16.0, a.max_x / 16.0, a.min_z / 16.0, a.max_z / 16.0}))
            out.push_back({"the map's zone " + std::to_string(i), priority_of(static_cast<int>(base[i].road_type))});
    }
    return out;
}

void overlap_rows(const me::Item& it, const Shape& s) {
    const std::vector<Overlap> over = overlaps_of(it);
    if (over.empty()) {
        hint("No other zone covers its ground: inside it this camera is the one.");
        return;
    }
    const int mine = priority_of(s.road_type);
    for (const Overlap& o : over) {
        const char* who = o.priority > mine   ? "wins where both are"
                          : o.priority < mine ? "gives way to this one"
                                              : "same priority: the one entered first stays";
        ImGui::BulletText("%s (%s, %d): %s", o.name.c_str(), kTypeShort[o.priority], o.priority, who);
    }
}

// --- the look through the game's camera ---

struct Preview {
    bool on = false;
    int phase = 0;  // 0 waits for the player to stand, 1 the game runs, 2 holds
    int frames = 0, still = 0;
    me::Vec3 at{};
    double facing = 0.0;
    bool figure_was = false;
    float lens_was = 1.0f;
    Shot back;  // the editor's view before it
    me::Vec3 eye{}, last_eye{};
    double yaw = 0.0, pitch = 0.0;
    std::string zone, problem;
};
Preview s_preview;

std::string zone_in_force() {
    const int road = cam::game_camera().state().current_road.road;
    if (road < 0) return "no zone: the engine's follow camera";
    if (const sh::maps::ModCameraInfo* mod = sh::maps::map_runtime().mod_camera_at(road)) return mod->id;
    return "the map's zone " + std::to_string(road);
}

void read_game_camera() {
    const cam::CameraState& st = cam::game_camera().state();
    s_preview.eye = {st.cam_pos.x / 4096.0, st.cam_pos.y / 4096.0, st.cam_pos.z / 4096.0};
    s_preview.yaw = st.cam_rotation.y * 360.0 / 4096.0;
    s_preview.pitch = -st.cam_rotation.x * 360.0 / 4096.0;
    s_preview.zone = zone_in_force();
}

void end_preview(bool restore_view) {
    if (!s_preview.on) return;
    s_preview.on = false;
    state().layers.figure = s_preview.figure_was;
    state().lens = s_preview.lens_was;
    if (restore_view) place_camera(v3(s_preview.back.eye), s_preview.back.yaw, s_preview.back.pitch);
}

void preview_rows(const me::Item& it) {
    ImGui::SeparatorText("look through this camera");
    const bool alt = sh::input::is_alternate_camera(sh::input::camera_styles().style());
    if (alt)
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f),
                           "The game is set to the %s camera (config control_style): it turns with the mouse and "
                           "does not use camera zones. Zones work in the classic style.",
                           sh::input::camera_style_id(sh::input::camera_styles().style()));
    static double facing = 0.0;
    if (!s_preview.on) {
        if (ImGui::Button("look through this camera")) {
            me::Vec3 at{(it.points[0][0] + it.points[1][0]) * 0.5, 0.0, (it.points[0][1] + it.points[1][1]) * 0.5};
            const Pick& pick = last_pick();
            if (pick.hit && pick.point.x >= it.points[0][0] && pick.point.x <= it.points[1][0] &&
                pick.point.z >= it.points[0][1] && pick.point.z <= it.points[1][1])
                at = a3(pick.point);
            report(camera_preview(at, facing));
        }
        hint(
            "Shows what the game's camera shows for a character standing in the zone (at the last clicked point "
            "of it, else in its middle). While it is on, a click on the map moves the character there.");
    } else {
        ImGui::Text("character at %.2f, %.2f; camera: %s", s_preview.at[0], s_preview.at[2], s_preview.zone.c_str());
        if (s_preview.phase < 2) ImGui::TextDisabled("the game's camera is travelling...");
        if (ImGui::Button("back to my view")) end_preview(true);
        ImGui::SameLine();
        if (ImGui::Button("Play from here##preview")) play_from(s_preview.at);
        hint(
            "Click the map to move the character; Play from here starts the game at this place, facing the same "
            "way: the game shows this picture.");
    }
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
    if (ImGui::DragScalar("character faces, degrees", ImGuiDataType_Double, &facing, 1.0f, nullptr, nullptr, "%.0f") &&
        s_preview.on)
        report(camera_preview(s_preview.at, facing));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("0 is +z, 90 is +x. A follow camera goes behind his back.");
}

// --- handles ---

struct Grab {
    int what = 0;  // 1 a corner of the road box, 2 an edge, 3 the whole box, 4 the camera, 5 its look point, 6 the shot
    int index = 0;
    std::string key;
    std::array<double, 4> road{};
    me::Vec3 from{}, was{};
    int gesture = 0;
};
Grab s_grab;

// Where the road box is drawn and dragged: the ground the zone lies on.
double zone_level(const me::Item&) { return 0.0; }

me::Vec3 shot_direction(const Shape& s) {
    const double yaw = angle_degrees(s.angle_y) * kPi / 180.0, pitch = angle_degrees(s.angle_x) * kPi / 180.0;
    return {std::sin(yaw) * std::cos(pitch), -std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
}

// The middle of the camera's box at the height the camera keeps there.
me::Vec3 camera_middle(const Shape& s) {
    return {(s.road[0] + s.road[1]) * 0.5, (s.max_y + s.min_y) * 0.5, (s.road[2] + s.road[3]) * 0.5};
}

bool handles(Draw3D& d, const me::Item& it) {
    const ImGuiIO& io = ImGui::GetIO();
    const bool click = ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.WantCaptureMouse && !io.KeyAlt;
    const Shape s = shape_of(it);
    bool taken = false;
    const auto grab = [&](int what, int index, const me::Vec3& at) {
        s_grab = Grab{what, index, it.key, s.road, at, at, next_gesture()};
        taken = true;
    };
    if (it.detail == "fixed" && it.has_place) {
        d.knob(v3(it.position), 9.0f, kShotColor);
        if (click && near_pointer(v3(it.position), 11.0f)) grab(4, 0, it.position);
        if (it.look_at) {
            d.knob(v3(*it.look_at), 8.0f, kRoadColor);
            if (click && !taken && near_pointer(v3(*it.look_at), 11.0f)) grab(5, 0, *it.look_at);
        }
        return taken;
    }
    if (it.detail != "zone" || !it.road) return false;
    const double y = zone_level(it);
    const double x0 = s.road[0], x1 = s.road[1], z0 = s.road[2], z1 = s.road[3];
    const me::Vec3 mid{(x0 + x1) * 0.5, y, (z0 + z1) * 0.5};
    // A box that is a point or a line is moved whole by its middle; its ends are the edges.
    d.knob(v3(mid), 9.0f, kRoadColor);
    if (click && near_pointer(v3(mid), 11.0f)) grab(3, 0, mid);
    const me::Vec3 edges[4] = {{x0, y, mid[2]}, {x1, y, mid[2]}, {mid[0], y, z0}, {mid[0], y, z1}};
    for (int i = 0; i < 4; ++i) {
        const bool flat = i < 2 ? z0 == z1 && x0 == x1 : x0 == x1 && z0 == z1;
        if (flat) continue;
        d.knob(v3(edges[i]), 6.0f, kRoadColor);
        if (click && !taken && near_pointer(v3(edges[i]), 10.0f)) grab(2, i, edges[i]);
    }
    if (x0 != x1 && z0 != z1) {
        const me::Vec3 corners[4] = {{x0, y, z0}, {x1, y, z0}, {x1, y, z1}, {x0, y, z1}};
        for (int i = 0; i < 4; ++i) {
            d.knob(v3(corners[i]), 7.0f, kRoadColor);
            if (click && !taken && near_pointer(v3(corners[i]), 10.0f)) grab(1, i, corners[i]);
        }
    }
    if (s.camera_move == 2) {
        const me::Vec3 from = camera_middle(s);
        const me::Vec3 dir = shot_direction(s);
        const me::Vec3 tip{from[0] + dir[0] * 2.5, from[1] + dir[1] * 2.5, from[2] + dir[2] * 2.5};
        d.knob(v3(tip), 8.0f, kShotColor);
        if (click && !taken && near_pointer(v3(tip), 11.0f)) grab(6, 0, tip);
    }
    return taken;
}

void drag_grab() {
    const me::Item* it = doc()->find(s_grab.key);
    if (it == nullptr) {
        s_grab = {};
        return;
    }
    const ImGuiIO& io = ImGui::GetIO();
    me::Document& d = *doc();
    const auto level = [](double y) { return pointer_on_level(y); };
    if (s_grab.what <= 3) {
        const std::optional<me::Vec3> at = level(s_grab.from[1]);
        if (!at) return;
        std::array<double, 4> box = s_grab.road;
        const double x = snap_length((*at)[0]), z = snap_length((*at)[2]);
        if (s_grab.what == 1) {
            box[s_grab.index == 0 || s_grab.index == 3 ? 0 : 1] = x;
            box[s_grab.index < 2 ? 2 : 3] = z;
        } else if (s_grab.what == 2) {
            box[static_cast<std::size_t>(s_grab.index)] = s_grab.index < 2 ? x : z;
        } else {
            const double by_x = snap_length((*at)[0] - s_grab.from[0]), by_z = snap_length((*at)[2] - s_grab.from[2]);
            box = {box[0] + by_x, box[1] + by_x, box[2] + by_z, box[3] + by_z};
        }
        d.begin("camera box", s_grab.gesture);
        report(d.set_area(s_grab.key, "road_area", box));
        d.commit();
        return;
    }
    if (s_grab.what == 4 || s_grab.what == 5) {
        me::Vec3 to = s_grab.was;
        if (io.KeyCtrl) {
            // Ctrl: up and down only.
            if (const std::optional<double> along = pointer_on_axis(s_grab.from, {0, -1, 0}))
                to[1] = s_grab.from[1] - snap_length(*along);
        } else if (const std::optional<me::Vec3> at = level(s_grab.was[1])) {
            to = {snap_length((*at)[0]), s_grab.was[1], snap_length((*at)[2])};
        }
        s_grab.was = to;
        d.begin(s_grab.what == 4 ? "camera place" : "camera look", s_grab.gesture);
        report(d.set_triple(s_grab.key, s_grab.what == 4 ? "position" : "look_at", to));
        d.commit();
        return;
    }
    // The shot's direction: toward the pointer on the camera's own level; Ctrl tilts it.
    const Shape s = shape_of(*it);
    const me::Vec3 from = camera_middle(s);
    if (io.KeyCtrl) {
        if (const std::optional<double> along = pointer_on_axis(s_grab.from, {0, -1, 0})) {
            const double rise = (s_grab.from[1] - *along) - from[1];
            const double tilt = -std::atan2(rise, 2.5) * 180.0 / kPi;
            d.begin("camera tilt", s_grab.gesture);
            report(d.set_number(s_grab.key, "fix_angle_x", angle_units(std::clamp(tilt, -89.0, 89.0))));
            d.commit();
        }
        return;
    }
    const std::optional<me::Vec3> at = level(from[1]);
    if (!at || std::hypot((*at)[0] - from[0], (*at)[2] - from[2]) < 0.05) return;
    const double yaw = snap_angle(std::atan2((*at)[0] - from[0], (*at)[2] - from[2]) * 180.0 / kPi);
    d.begin("camera direction", s_grab.gesture);
    report(d.set_number(s_grab.key, "fix_angle_y", angle_units(yaw)));
    d.commit();
}

void rectangle(Draw3D& d, const std::array<double, 4>& b, double y, const Color& color, float width) {
    const double xs[4] = {b[0], b[1], b[1], b[0]}, zs[4] = {b[2], b[2], b[3], b[3]};
    for (int i = 0; i < 4; ++i) {
        const int n = (i + 1) % 4;
        d.line({xs[i], y, zs[i]}, {xs[n], y, zs[n]}, color, width);
    }
}

void arrow(Draw3D& d, const me::Vec3& from, const me::Vec3& to, const Color& color, float width) {
    const me::Vec3 way{to[0] - from[0], to[1] - from[1], to[2] - from[2]};
    const double far = std::max(std::hypot(way[0], way[1], way[2]), 1e-6);
    const me::Vec3 unit{way[0] / far, way[1] / far, way[2] / far};
    const double side_far = std::max(std::hypot(unit[0], unit[2]), 1e-6);
    const me::Vec3 side{unit[2] / side_far * 0.2, 0.0, -unit[0] / side_far * 0.2};
    const double back = std::min(0.5, far * 0.5);
    const me::Vec3 neck{to[0] - unit[0] * back, to[1] - unit[1] * back, to[2] - unit[2] * back};
    d.line(v3(from), v3(to), color, width);
    d.line(v3(to), {neck[0] + side[0], neck[1], neck[2] + side[2]}, color, width);
    d.line(v3(to), {neck[0] - side[0], neck[1], neck[2] - side[2]}, color, width);
}

}  // namespace

Result<std::string> add_camera_preset(const std::string& preset, const std::array<double, 4>& zone, double ground,
                                      const std::string& name, const std::optional<CameraShot>& shot) {
    using R = Result<std::string>;
    if (doc() == nullptr) return R::fail("no document is open");
    const int index = preset_index(preset);
    if (index < 0) return R::fail("a preset is street, room, rail or shot");
    if (zone[1] - zone[0] < 0.2 || zone[3] - zone[2] < 0.2) return R::fail("the zone is narrower than 0.2 m");
    Shot from = view_shot();
    if (shot) from = Shot{shot->eye, shot->yaw, shot->pitch};
    return doc()->add_camera_record(preset_record(index, zone, ground, from),
                                    name.empty() ? free_name(preset.c_str()) : name);
}

std::vector<GameCameraRow> game_camera_rows() {
    std::vector<GameCameraRow> out;
    const std::vector<cam::CameraRoad>& base = sh::maps::map_runtime().camera_zones();
    for (std::size_t i = 0; i < base.size(); ++i) {
        if ((base[i].flags & 1) != 0) break;
        const cam::Area& a = base[i].switch_area;
        GameCameraRow row;
        row.index = static_cast<int>(i);
        row.zone = {a.min_x / 16.0, a.max_x / 16.0, a.min_z / 16.0, a.max_z / 16.0};
        row.words = base_words(row.index, base[i]);
        out.push_back(std::move(row));
    }
    return out;
}

Result<std::string> copy_game_camera(int index, const std::optional<me::Point>& to, const std::string& name) {
    using R = Result<std::string>;
    if (doc() == nullptr) return R::fail("no document is open");
    const std::vector<cam::CameraRoad>& base = sh::maps::map_runtime().camera_zones();
    if (index < 0 || index >= static_cast<int>(base.size()))
        return R::fail("the map has no camera zone of that number");
    const cam::CameraRoad& r = base[static_cast<std::size_t>(index)];
    const me::Point from{(r.switch_area.min_x + r.switch_area.max_x) / 32.0,
                         (r.switch_area.min_z + r.switch_area.max_z) / 32.0};
    me::Point shift{0, 0};
    double lift = 0.0;
    if (to) {
        shift = {snap_length((*to)[0] - from[0]), snap_length((*to)[1] - from[1])};
        // Its heights are the world's: they go with the ground, where the ground of both places is known.
        const std::optional<double> there = ground_height(from[0], from[1]), here = ground_height((*to)[0], (*to)[1]);
        if (there && here) lift = *here - *there;
    }
    return doc()->add_camera_record(base_record(r, shift, lift),
                                    name.empty() ? free_name(("game_" + std::to_string(index)).c_str()) : name);
}

void arm_camera_zone() {
    s_armed = true;
    state().pending.clear();
    state().status = "camera zone: click one corner of the ground the character stands on, then the opposite corner";
}

bool camera_pick(const Pick& pick) {
    if (s_ask.open) return true;
    if (doc() == nullptr) return false;
    State& s = state();
    if (!s_armed) {
        if (!s_preview.on || !pick.hit) return false;
        // The character goes where the map is clicked: the shot follows.
        report(camera_preview(a3(pick.point), s_preview.facing));
        return true;
    }
    const std::optional<me::Vec3> at = tool_click_point(pick);
    if (!at) return true;
    s.pending.push_back(*at);
    if (s.pending.size() < 2) {
        s.status = "camera zone: now the opposite corner";
        return true;
    }
    const std::vector<me::Vec3> p = std::exchange(s.pending, {});
    s_armed = false;
    if (std::abs(p[0][0] - p[1][0]) < 0.2 || std::abs(p[0][2] - p[1][2]) < 0.2) {
        s.status = "camera zone: the two corners are on one line; nothing was made";
        return true;
    }
    const int preset = s_ask.preset;
    s_ask = {};
    s_ask.open = true;
    s_ask.preset = preset;
    s_ask.zone = {std::min(p[0][0], p[1][0]), std::max(p[0][0], p[1][0]), std::min(p[0][2], p[1][2]),
                  std::max(p[0][2], p[1][2])};
    s_ask.ground = std::max(p[0][1], p[1][1]);
    put(s_ask.name, sizeof(s_ask.name), free_name("camera"));
    return true;
}

bool camera_overlay(Draw3D& d) {
    draw_asking();
    State& s = state();
    if (doc() == nullptr) return false;
    if (s_armed && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        s_armed = false;
        s.pending.clear();
        s.status = "cancelled";
    }
    if (s_armed) {
        for (const me::Vec3& p : s.pending) d.knob(v3(p), 8.0f, kCameraColor);
        if (s.pending.size() == 1)
            if (const std::optional<me::Vec3> at = pointer_on_level(s.pending[0][1])) {
                const me::Vec3& a = s.pending[0];
                rectangle(d, {a[0], (*at)[0], a[2], (*at)[2]}, a[1], kCameraColor, 2.0f);
            }
    }
    if (s_ask.open) rectangle(d, s_ask.zone, s_ask.ground, kCameraColor, 2.5f);
    if (s_preview.on) {
        const me::Vec3& at = s_preview.at;
        const double yaw = s_preview.facing * kPi / 180.0;
        d.circle_xz(v3(at), 0.35, kShotColor, 20, 2.0f);
        arrow(d, at, {at[0] + std::sin(yaw) * 0.9, at[1], at[2] + std::cos(yaw) * 0.9}, kShotColor, 2.0f);
    }
    bool taken = false;
    if (s_grab.what != 0) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            drag_grab();
            taken = true;
        } else {
            s_grab = {};
        }
    } else if (s.element == Element::Object && s.tool <= Tool::Scale && !s_armed) {
        const std::vector<std::string> keys = selected_things();
        if (keys.size() == 1)
            if (const me::Item* it = doc()->find(keys[0]); it != nullptr && it->kind == me::Kind::Camera)
                taken = handles(d, *it);
    }
    return taken;
}

void draw_camera_item(Draw3D& d, const me::Item& it, bool selected) {
    const Shape s = shape_of(it);
    Color color = selected ? selected_color() : kCameraColor;
    if (!selected) color.a *= state().layers.opacity;
    const float width = selected ? 3.0f : 1.5f;
    const double y = zone_level(it);
    if (it.points.size() == 2) {
        const std::array<double, 4> zone = switch_box(it);
        if (selected) {
            Color tint = kSelected;
            tint.a = 0.08f + 0.22f * (state().layers.pulse ? pulse() : 1.0f);
            fill_polygon({{zone[0], y, zone[2]}, {zone[1], y, zone[2]}, {zone[1], y, zone[3]}, {zone[0], y, zone[3]}},
                         tint);
        }
        rectangle(d, zone, y, color, width);
        d.label({zone[0], y, zone[2]},
                it.id + ": " + behaviour_words(it, s) + ", " + kTypeShort[std::clamp(s.road_type, 0, 5)] + " (" +
                    std::to_string(priority_of(s.road_type)) + ")",
                color);
        // Where two zones of the mod cover one ground: the border of what they share, with who has it.
        for (const me::Item& other : doc()->items()) {
            if (other.kind != me::Kind::Camera || other.points.size() != 2 || other.key <= it.key) continue;
            const std::array<double, 4> b = switch_box(other);
            if (!boxes_meet(zone, b)) continue;
            const std::array<double, 4> both{std::max(zone[0], b[0]), std::min(zone[1], b[1]), std::max(zone[2], b[2]),
                                             std::min(zone[3], b[3])};
            const int mine = priority_of(s.road_type), theirs = priority_of(shape_of(other).road_type);
            rectangle(d, both, y - 0.02, kOverlapColor, 2.0f);
            d.label({(both[0] + both[1]) * 0.5, y - 0.02, (both[2] + both[3]) * 0.5},
                    mine == theirs ? "both: the one entered first" : (mine > theirs ? it.id : other.id) + " wins here",
                    kOverlapColor);
        }
    }
    if (it.detail == "fixed") {
        if (!it.has_place) return;
        d.cross(v3(it.position), 0.35, color, width);
        if (it.look_at) arrow(d, it.position, *it.look_at, color, selected ? 2.0f : 1.0f);
        return;
    }
    if (it.detail != "zone" || (!selected && !it.road)) return;
    // The camera's box: on the zone's ground, and at the heights the camera keeps when its rule names them.
    Color road = kRoadColor;
    if (!selected) road.a *= 0.55f * state().layers.opacity;
    rectangle(d, s.road, y, road, selected ? 2.5f : 1.2f);
    const bool heights = s.move_y != 0 || s.camera_move == 2;
    if (heights && std::abs(s.max_y) < 60.0 && std::abs(s.min_y) < 60.0) {
        rectangle(d, s.road, s.max_y, road, selected ? 2.0f : 1.0f);
        if (s.min_y != s.max_y) rectangle(d, s.road, s.min_y, road, selected ? 2.0f : 1.0f);
        const double xs[4] = {s.road[0], s.road[1], s.road[1], s.road[0]},
                     zs[4] = {s.road[2], s.road[2], s.road[3], s.road[3]};
        for (int i = 0; i < 4; ++i) d.line({xs[i], y, zs[i]}, {xs[i], std::min(s.min_y, s.max_y), zs[i]}, road, 1.0f);
    }
    const me::Vec3 from = camera_middle(s);
    if (s.camera_move == 2) {
        const me::Vec3 dir = shot_direction(s);
        arrow(d, from, {from[0] + dir[0] * 2.5, from[1] + dir[1] * 2.5, from[2] + dir[2] * 2.5}, kShotColor,
              selected ? 2.5f : 1.2f);
    } else if (s.camera_move == 1 && selected) {
        // The two ends of the turn the camera keeps to.
        for (const int units : {s.angle_x, s.angle_y}) {
            const double yaw = angle_degrees(units) * kPi / 180.0;
            d.line(v3(from), {from[0] + std::sin(yaw) * 2.5, from[1], from[2] + std::cos(yaw) * 2.5}, kShotColor, 1.5f);
        }
    }
}

void camera_rows(const me::Item& it) {
    me::Document& d = *doc();
    const Shape s = shape_of(it);
    const bool zone = it.detail == "zone", fixed = it.detail == "fixed";
    name_row(it);
    ImGui::Text("%s", behaviour_words(it, s).c_str());
    if (it.detail == "off") {
        hint("Switches the map's zone named by \"replaces\" off while its condition holds; it has nothing else.");
        return;
    }
    if (live(it.id) == nullptr)
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "the game does not take this record: see the status line");

    int kind = fixed ? 1 : 0;
    ImGui::SetNextItemWidth(-1);
    if (ImGui::Combo("##kind", &kind, "zone: the camera moves by its rule\0fixed: stands at a point of its own\0")) {
        const Shot view = view_shot();
        report(d.set_camera_kind(it.key, kind == 1 ? "fixed" : "zone", view.eye));
    }
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##preset", "make it... (a preset)")) {
        for (int i = 0; i < 4; ++i) {
            if (ImGui::Selectable(kPresetWords[i])) {
                const Result<void> done = apply_preset(it, i);
                state().status = done ? it.id + " is now \"" + kPresetWords[i] + "\"" : done.error();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", kPresetTips[i]);
        }
        ImGui::EndCombo();
    }
    hint("A preset replaces every number below; the name, the ground and the conditions stay.");

    if (it.points.size() == 2) {
        ImGui::SeparatorText("where the character stands (switch_area)");
        std::array<double, 4> box = switch_box(it);
        if (box_rows("switch", &box) && box[0] < box[1] && box[2] < box[3]) set_box(it, "switch_area", box);
        hint("The zone engages while the character is on this ground; its corners are the white handles.");
    }

    if (zone) {
        ImGui::SeparatorText("where the camera may go (road_area)");
        bool own = it.road.has_value();
        if (ImGui::Checkbox("a box of its own", &own)) {
            if (own) {
                set_box(it, "road_area", s.road);
            } else {
                report(d.erase_field(it.key, "road_area"));
            }
        }
        if (it.road) {
            std::array<double, 4> box = s.road;
            if (box_rows("road", &box)) set_box(it, "road_area", box);
            hint(
                "The camera is kept inside this box (orange handles; the middle moves it whole). A box that is a "
                "line is a rail, one that is a point is a place the camera stands at.");
        } else {
            hint("Without one the camera may go wherever the character stands.");
        }
        if (ImGui::Button("take the shot from the view")) {
            const Shot view = view_shot();
            d.begin_group("camera from the view");
            report(d.set_area(it.key, "road_area", {view.eye[0], view.eye[0], view.eye[2], view.eye[2]}));
            report(d.set_number(it.key, "road_max_y", view.eye[1]));
            report(d.set_number(it.key, "road_min_y", view.eye[1]));
            if (s.camera_move == 0 || s.camera_move == 2) {
                report(d.set_number(it.key, "camera_move", 2));
                report(d.set_number(it.key, "move_y", 3));
                report(d.set_number(it.key, "fix_angle_x", angle_units(-view.pitch)));
                report(d.set_number(it.key, "fix_angle_y", angle_units(view.yaw)));
            }
            d.end_group();
        }
        hint(
            "Fly to the picture you want, then press: the camera stands where the view is (and, unless it turns "
            "to the character, looks the way the view looks).");

        ImGui::SeparatorText("behaviour");
        int move = std::clamp(s.camera_move, 0, 4);
        ImGui::SetNextItemWidth(-1);
        if (ImGui::Combo("##camera_move", &move, kMoves, 5)) set_number(it, "camera_move", move);
        hint(
            "camera_move: how the camera travels: behind the character, from its box turning to him, or in one "
            "direction.");
        int size = std::clamp(s.area_size, 0, 3);
        ImGui::SetNextItemWidth(-1);
        if (ImGui::Combo("##area_size", &size, kSizes, 4)) set_number(it, "area_size", size);
        hint("area_size: how far behind the character a follow camera keeps.");

        ImGui::SeparatorText("height");
        int rule = std::clamp(s.move_y, 0, 3);
        ImGui::SetNextItemWidth(-1);
        if (ImGui::Combo("##move_y", &rule, kMoveY, 4)) set_number(it, "move_y", rule);
        hint(
            "move_y: the rule of the camera's height; the two heights below are its limits (y of the world: up is "
            "minus).");
        double min_y = s.min_y, max_y = s.max_y;
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
        if (drag_row("road_min_y", &min_y, 0.02f, "%.2f")) set_number(it, "road_min_y", min_y, true);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
        if (drag_row("road_max_y", &max_y, 0.02f, "%.2f")) set_number(it, "road_max_y", max_y, true);
        if (it.points.size() == 2) {
            const std::array<double, 4> box = switch_box(it);
            if (const auto ground = ground_height((box[0] + box[1]) * 0.5, (box[2] + box[3]) * 0.5))
                ImGui::TextDisabled("the ground in its middle is at y %.2f: the camera is %.2f to %.2f m over it",
                                    *ground, *ground - std::max(min_y, max_y), *ground - std::min(min_y, max_y));
        }
        hint(
            "road_min_y is the highest the camera goes, road_max_y the lowest (with rule 1 or 2: the height when "
            "the character is near and when he is far).");

        ImGui::SeparatorText(s.camera_move == 1 ? "limits of the turn" : "direction of the shot");
        double yaw = angle_degrees(s.angle_y), tilt = angle_degrees(s.angle_x);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
        if (drag_row(s.camera_move == 1 ? "fix_angle_x: from" : "fix_angle_x: tilt", &tilt, 1.4f, "%.0f deg"))
            set_number(it, "fix_angle_x", angle_units(tilt), true);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
        if (drag_row(s.camera_move == 1 ? "fix_angle_y: to" : "fix_angle_y: turn", &yaw, 1.4f, "%.0f deg"))
            set_number(it, "fix_angle_y", angle_units(yaw), true);
        hint(s.camera_move == 1   ? "A camera that turns to the character keeps its turn between the two (0 looks to "
                                    "+z, 90 to +x); the same number twice holds one direction."
             : s.camera_move == 2 ? "The way the camera looks: the turn (0 looks to +z, 90 to +x; the pink handle) and "
                                    "the tilt (minus looks down; Ctrl with the handle). Steps of 1.4 degrees."
                                  : "Used by the behaviours 1 and 2 only.");
    } else {
        ImGui::SeparatorText("the camera");
        const auto triple_row = [&](const char* label, const char* field, me::Vec3 v) {
            if (ImGui::DragScalarN(label, ImGuiDataType_Double, v.data(), 3, static_cast<float>(state().step * 0.2),
                                   nullptr, nullptr, "%.3f")) {
                d.begin("set", s_row_gesture);
                report(d.set_triple(it.key, field, v));
                d.commit();
            }
            if (ImGui::IsItemActivated()) s_row_gesture = next_gesture();
        };
        triple_row("position", "position", it.position);
        hint("Where the camera stands (pink handle; Ctrl drags it up and down).");
        bool keeps = it.look_at.has_value();
        if (ImGui::Checkbox("keeps a point in the picture (look_at)", &keeps)) {
            if (keeps) {
                const me::Vec3 mid{(it.points[0][0] + it.points[1][0]) * 0.5, it.position[1] + 1.5,
                                   (it.points[0][1] + it.points[1][1]) * 0.5};
                report(d.set_triple(it.key, "look_at", mid));
            } else {
                d.begin_group("no look_at");
                report(d.erase_field(it.key, "follow"));
                report(d.erase_field(it.key, "look_at"));
                d.end_group();
            }
        }
        if (it.look_at) {
            triple_row("look_at", "look_at", *it.look_at);
            double follow = number_of(it, "follow", 0.5);
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
            if (drag_row("follow", &follow, 0.01f, "%.2f"))
                set_number(it, "follow", std::clamp(follow, 0.0, 1.0), true);
            hint("The camera aims between the point and the character: 0 the point, 1 the character.");
        } else {
            hint("Without one the camera aims at the character.");
        }
        if (ImGui::Button("stand it at the view")) {
            const Shot view = view_shot();
            const double yaw = view.yaw * kPi / 180.0, pitch = view.pitch * kPi / 180.0;
            d.begin_group("camera from the view");
            report(d.set_triple(it.key, "position", view.eye));
            if (it.look_at)
                report(d.set_triple(
                    it.key, "look_at",
                    {view.eye[0] + std::sin(yaw) * std::cos(pitch) * 6.0, view.eye[1] + std::sin(pitch) * 6.0,
                     view.eye[2] + std::cos(yaw) * std::cos(pitch) * 6.0}));
            d.end_group();
        }
        double projection = number_of(it, "projection", 224);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
        if (drag_row("projection", &projection, 1.0f, "%.0f"))
            set_number(it, "projection", std::clamp(projection, 64.0, 4096.0), true);
        hint("The lens in the zone: the game's is 224, a larger number zooms in.");
        bool cut = number_of(it, "cut", 0) != 0;
        if (ImGui::Checkbox("cut", &cut)) report(d.set_switch(it.key, "cut", cut));
        hint("The camera jumps to its place and back instead of gliding (a glide may pass through a wall).");
    }

    ImGui::SeparatorText("aim, priority, switches");
    double watch = s.watch;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
    if (drag_row("watch_offset_y", &watch, 0.02f, "%.2f")) set_number(it, "watch_offset_y", watch, true);
    hint("The height of the point of the character the camera aims at, from his feet (minus is up).");
    int type = std::clamp(s.road_type, 0, 5);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::Combo("##road_type", &type, kTypes, 6)) set_number(it, "road_type", type);
    hint(
        "road_type: who wins where zones overlap: an event zone as soon as the character is inside it, then effects, "
        "then "
        "roads; among equals the nearer zone, and the one in force keeps a small advantage.");
    if (zone) {
        for (const FlagRow& f : kFlags) {
            bool on = (s.flags & f.bit) != 0;
            if (ImGui::Checkbox(f.label, &on)) set_number(it, "flags", on ? s.flags | f.bit : s.flags & ~f.bit);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("flags %d: %s", f.bit, f.tip);
            if (f.bit == 2) ImGui::SameLine();
        }
        hint("\"flags\" is the sum of these; without the cuts the camera glides between zones.");
        int flare = s.lens_flare;
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
        if (ImGui::InputInt("lens_flare", &flare)) set_number(it, "lens_flare", std::clamp(flare, 0, 15));
        hint("The lens flare of the map's light in the zone (0: none).");
    }
    bool enabled = number_of(it, "enabled", 1) != 0;
    if (ImGui::Checkbox("on when the map loads (enabled)", &enabled)) report(d.set_switch(it.key, "enabled", enabled));
    hint("Off: the zone waits for a script's sh.camera.zone_enable.");
    static char story[96];
    static std::string story_of;
    if (story_of != it.key + it.story) {
        story_of = it.key + it.story;
        put(story, sizeof(story), it.story);
    }
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputText("story", story, sizeof(story), ImGuiInputTextFlags_EnterReturnsTrue))
        report(d.set_text(it.key, "story", story));
    hint(
        "The zone is on only in this story (its id in full, Enter sets it); empty: in every story. Flags it "
        "follows (required_flags, forbidden_flags) are written in the file.");

    ImGui::SeparatorText("other zones on its ground");
    overlap_rows(it, s);
    preview_rows(it);
}

void camera_panel_rows() {
    State& s = state();
    if (ImGui::Button(s_armed ? "click two corners... (Esc)" : "draw a camera zone")) {
        if (s_armed) {
            s_armed = false;
            s.pending.clear();
        } else {
            arm_camera_zone();
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "Click two opposite corners of the ground the character stands on; a window then asks the zone's\n"
            "name and its behaviour: follows behind, from a corner, along a rail, or a still shot.");
    bool shown = overlay_enabled("map.cameras");
    if (ImGui::Checkbox("the game's zones", &shown)) set_overlay_enabled("map.cameras", shown);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Draws the camera zones of the map itself; a click on one selects it, and it can be copied.");

    // A zone of the map that is selected is the one to copy.
    if (!s.selection.empty() && is_marker(s.selection.back()))
        if (const std::optional<MapMarker> m = marker_of(s.selection.back()); m && m->kind == "camera")
            s_copy_choice = m->index;
    const std::vector<GameCameraRow> rows = game_camera_rows();
    const GameCameraRow* chosen = nullptr;
    for (const GameCameraRow& r : rows)
        if (r.index == s_copy_choice) chosen = &r;
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##game_zone", chosen != nullptr ? chosen->words.c_str() : "copy a zone of the game...")) {
        for (const GameCameraRow& r : rows)
            if (ImGui::Selectable(r.words.c_str(), r.index == s_copy_choice)) {
                s_copy_choice = r.index;
                select({"map:camera:" + std::to_string(r.index)});
            }
        ImGui::EndCombo();
    }
    ImGui::BeginDisabled(chosen == nullptr || !last_pick().hit);
    if (ImGui::Button("copy it to the point"))
        added(copy_game_camera(s_copy_choice, me::Point{last_pick().point.x, last_pick().point.z}, {}), "copied as");
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(
            "A zone of the mod with every number of the chosen one, its middle at the last clicked point and its\n"
            "heights moved with the ground. Move, turn and mirror it with the houses it belongs to.");
    ImGui::BeginDisabled(chosen == nullptr);
    if (ImGui::Button("copy it in place")) added(copy_game_camera(s_copy_choice, std::nullopt, {}), "copied as");
    ImGui::EndDisabled();
}

void push_cameras() {
    static std::uint32_t pushed = 0;
    static const me::Document* of = nullptr;
    static bool had = false;
    const me::Document* d = doc();
    if (d == nullptr) {
        of = nullptr;
        return;
    }
    if (of == d && pushed == d->revision()) return;
    of = d;
    pushed = d->revision();
    const std::string text = d->file_text(2);
    std::vector<sh::convert::mapdata::ModCamera> cameras;
    if (!text.empty()) {
        std::vector<std::string> warnings;
        auto read = sh::convert::mapdata::read_mod_cameras(text, warnings);
        if (!read) {
            // The game would take none of the file's zones: said at once, and the zones it has stay.
            state().status = "camera zones: " + read.error();
            return;
        }
        cameras = std::move(read.value());
    }
    // A document without zones leaves the map's own (another mod's) alone until it has had one.
    if (cameras.empty() && !had) return;
    had = !cameras.empty();
    sh::maps::map_runtime().tool_set_mod_cameras(state().mod_id + ":", cameras);
}

Result<void> camera_preview(const me::Vec3& at, double facing) {
    if (doc() == nullptr) return Result<void>::fail("no document is open");
    State& s = state();
    if (!s_preview.on) {
        s_preview = {};
        s_preview.back = view_shot();
        s_preview.figure_was = s.layers.figure;
        s_preview.lens_was = s.lens;
    }
    s_preview.on = true;
    s_preview.phase = 0;
    s_preview.frames = s_preview.still = 0;
    s_preview.at = at;
    s_preview.facing = facing;
    s_preview.problem.clear();
    s.layers.figure = true;
    s.lens = 1.0f;
    push_cameras();
    teleport_player(at[0], at[2], facing);
    s.status = "looking through the game's camera...";
    return Result<void>::ok();
}

void camera_preview_end() { end_preview(true); }

bool camera_preview_place(me::Vec3* at, double* facing) {
    if (!s_preview.on) return false;
    *at = s_preview.at;
    *facing = s_preview.facing;
    // The play takes over: the view is the game's from here.
    end_preview(false);
    return true;
}

CameraPreviewState camera_preview_state() {
    CameraPreviewState out;
    out.on = s_preview.on;
    out.settled = s_preview.on && s_preview.phase == 2;
    out.at = s_preview.at;
    out.facing = s_preview.facing;
    out.eye = s_preview.eye;
    out.yaw = s_preview.yaw;
    out.pitch = s_preview.pitch;
    out.zone = s_preview.zone;
    out.problem = s_preview.problem;
    out.zones_unused = sh::input::is_alternate_camera(sh::input::camera_styles().style());
    return out;
}

void camera_update() {
    if (!s_preview.on) return;
    State& s = state();
    if (doc() == nullptr) {
        end_preview(false);
        return;
    }
    if (s_preview.phase == 0) {
        // The teleport is asked for at the next update; it is settling from then on.
        if (++s_preview.frames < 3 || player_settling()) return;
        if (const std::string problem = teleport_problem(); !problem.empty()) {
            s_preview.problem = problem;
            s.status = "no look through the camera: " + problem;
            end_preview(true);
            return;
        }
        s_preview.phase = 1;
        s_preview.frames = s_preview.still = 0;
        return;
    }
    if (s_preview.phase == 1) {
        sh::devtools::tool_mode().run_frames = std::max(sh::devtools::tool_mode().run_frames, 2);
        read_game_camera();
        place_camera(v3(s_preview.eye), s_preview.yaw, s_preview.pitch);
        const me::Vec3& e = s_preview.eye;
        const me::Vec3& l = s_preview.last_eye;
        s_preview.still = std::hypot(e[0] - l[0], e[1] - l[1], e[2] - l[2]) < 0.002 ? s_preview.still + 1 : 0;
        s_preview.last_eye = e;
        if (++s_preview.frames >= kPreviewFrames || (s_preview.frames > 30 && s_preview.still >= kPreviewStill)) {
            s_preview.phase = 2;
            char text[240];
            std::snprintf(text, sizeof text,
                          "camera \"%s\" for a character at %.2f, %.2f: eye %.2f %.2f %.2f, turned %.1f, tilted %.1f",
                          s_preview.zone.c_str(), s_preview.at[0], s_preview.at[2], e[0], e[1], e[2], s_preview.yaw,
                          s_preview.pitch);
            s.status = text;
            SH_LOG("[MAPEDIT] %s", text);
        }
    }
}

}  // namespace sh::tools::mapedit
