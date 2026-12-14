// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The room areas and the weather zones of a mod in the map editor: the window that asks a new one's name, the rows
// of the selected one, the boxes drawn over the picture, and the zones handed to the game as the document has them.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <imgui.h>

#include "engine/maps/map_runtime.h"
#include "engine/vfs/vfs_data_json.h"
#include "engine/world/weather_zones.h"
#include "features/tools/map_editor_internal.h"
#include "features/tools/tools_internal.h"
#include "formats/common/json.h"

extern "C" const char* ShGameData_Path(void);

namespace sh::tools::mapedit {

namespace {

namespace sw = sh::world;

Vec3 v3(const me::Vec3& a) { return {a[0], a[1], a[2]}; }

constexpr const char* kKinds[] = {"none", "snow", "rain", "weather"};
constexpr const char* kKindWords[] = {"no weather inside", "snow here", "rain here", "snow and rain here"};
constexpr Color kKindColors[] = {
    {0.55f, 0.6f, 0.7f, 0.9f}, {1.0f, 1.0f, 1.0f, 0.9f}, {0.3f, 0.55f, 1.0f, 0.9f}, {0.6f, 0.85f, 1.0f, 0.9f}};
constexpr Color kOpeningColor{1.0f, 0.85f, 0.1f, 1.0f};
// A zone without heights of its own is drawn this tall.
constexpr double kShownHeight = 3.0;

int kind_index(const std::string& kind) {
    for (int i = 0; i < 4; ++i)
        if (kind == kKinds[i]) return i;
    return 0;
}

enum class Arm { None, Zone, Opening };
Arm s_arm = Arm::None;
std::string s_opening_of;  // the zone the next two clicks give an opening to

// The window that asks the name of a new room area or weather zone.
struct Asking {
    bool open = false, room = false;
    me::Point a{}, b{};
    char name[96] = "";
    int number = 1, kind = 0;
    bool no_weather = false, limit = false;
    double top = -3.0, bottom = 0.5;
    std::string error;
};
Asking s_ask;
char s_rename[96] = "";
std::string s_rename_of;

struct RoomChoice {
    int room = 0;
    bool interior = false;
    double x = 0, z = 0;
    std::string words;
};

// The rooms the loaded map's weather is hidden in (particles.json "hidden_rooms" of the snow and the rain).
std::set<int> interior_rooms() {
    std::set<int> out;
    const std::string relative = "maps/" + state().map + "/particles.json";
    const std::optional<std::string> text = ShVfs_ReadDataJsonText(relative.c_str(), ShGameData_Path());
    const auto parsed = text ? json::parse(*text) : Result<json::Value>::fail("not read");
    if (!parsed) return out;
    for (const char* weather : {"snow", "rain"}) {
        const json::Value* part = parsed.value().find(weather);
        const json::Value* rooms = part != nullptr ? part->find("hidden_rooms") : nullptr;
        if (rooms == nullptr || !rooms->is_array()) continue;
        for (const json::Value& r : rooms->array())
            if (r.is_number()) out.insert(static_cast<int>(r.number()));
    }
    return out;
}

// The map's rooms in words: the number, where the game has it, and whether the weather is seen there.
const std::vector<RoomChoice>& room_choices() {
    static std::vector<RoomChoice> choices;
    static std::string of_map;
    if (of_map == state().map) return choices;
    of_map = state().map;
    choices.clear();
    const std::set<int> interior = interior_rooms();
    for (const RoomStop& stop : room_stops()) {
        if (stop.room <= 0) continue;
        RoomChoice c{stop.room, interior.count(stop.room) != 0, stop.x, stop.z, {}};
        char words[160];
        std::snprintf(words, sizeof(words), "%d - %s, the game's room at %.0f, %.0f", c.room,
                      c.interior ? "interior: no snow or rain" : "outdoors", c.x, c.z);
        c.words = words;
        choices.push_back(std::move(c));
    }
    std::sort(choices.begin(), choices.end(), [](const RoomChoice& l, const RoomChoice& r) { return l.room < r.room; });
    return choices;
}

std::string room_words(int room) {
    for (const RoomChoice& c : room_choices())
        if (c.room == room) return c.words;
    return std::to_string(room) + " - a number the map's own rooms do not use";
}

// true: another room was chosen.
bool room_combo(const char* label, int* room) {
    bool changed = false;
    if (ImGui::BeginCombo(label, room_words(*room).c_str())) {
        for (const RoomChoice& c : room_choices())
            if (ImGui::Selectable(c.words.c_str(), c.room == *room)) {
                *room = c.room;
                changed = true;
            }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("The room number decides the sounds and footsteps of the place, and the weather where no\n"
                          "weather zone says otherwise: an interior room of the map hides the snow and the rain.");
    return changed;
}

std::string free_name(const char* base) {
    std::set<std::string> taken;
    for (const me::Item& it : doc()->items()) taken.insert(it.id);
    for (int n = 1;; ++n) {
        std::string name = state().mod_id + ":" + base + "_" + std::to_string(n);
        if (taken.count(name) == 0) return name;
    }
}

void put(char* to, std::size_t cap, const std::string& text) { std::snprintf(to, cap, "%s", text.c_str()); }

// The interior room whose place in the game is nearest, for an area over a building of the mod; 0: the map has none.
int interior_like_nearest(const me::Point& at) {
    int best = 0;
    double best_far = 1e30;
    for (const RoomChoice& c : room_choices()) {
        const double far = std::hypot(c.x - at[0], c.z - at[1]);
        if (c.interior && far < best_far) best_far = far, best = c.room;
    }
    return best;
}

bool over_a_placed_model(const me::Point& at) {
    for (const me::Item& it : doc()->items())
        if (it.kind == me::Kind::Model && std::hypot(it.position[0] - at[0], it.position[2] - at[1]) < 12.0)
            return true;
    return false;
}

std::string weather_twin(const me::Item& room) { return "weather:" + room.id + "_weather"; }

void finish_asking() {
    me::Document& d = *doc();
    const std::string name = s_ask.name;
    d.begin_group(std::string("add ") + name);
    Result<std::string> added = Result<std::string>::fail("");
    if (s_ask.room) {
        added = d.add_room(s_ask.a, s_ask.b, s_ask.number, name);
        if (added && s_ask.no_weather) (void)d.add_weather(s_ask.a, s_ask.b, name + "_weather", "none");
    } else {
        added = d.add_weather(s_ask.a, s_ask.b, name, kKinds[s_ask.kind]);
        if (added && s_ask.limit) {
            const Result<void> set = d.set_weather_height(added.value(), me::Point{s_ask.top, s_ask.bottom});
            if (!set) state().status = set.error();
        }
    }
    d.end_group();
    if (!added) {
        s_ask.error = added.error();
        return;
    }
    select({added.value()});
    state().status = "added " + added.value() + ": drag its corners and edges; its rows are in the Selection panel";
    s_ask.open = false;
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
    if (ImGui::Begin(s_ask.room ? "New room area###mapedit_ask_area" : "New weather zone###mapedit_ask_area", &open,
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking)) {
        ImGui::SetNextItemWidth(360);
        ImGui::InputText("name", s_ask.name, sizeof(s_ask.name));
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("\"%s:<name>\": small Latin letters, digits and _", state().mod_id.c_str());
        if (s_ask.room) {
            ImGui::SetNextItemWidth(360);
            room_combo("room", &s_ask.number);
            ImGui::Checkbox("no weather here", &s_ask.no_weather);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Also makes a weather zone \"no weather inside\" over the same rectangle\n"
                                  "(%s_weather): the zone decides the weather, the room number the sounds.",
                                  s_ask.name);
        } else {
            ImGui::SetNextItemWidth(360);
            ImGui::Combo("kind", &s_ask.kind, kKindWords, 4);
            ImGui::Checkbox("only between two heights", &s_ask.limit);
            if (s_ask.limit) {
                ImGui::SetNextItemWidth(170);
                ImGui::InputDouble("top (y, up is -)", &s_ask.top, 0.25, 1.0, "%.2f");
                ImGui::SetNextItemWidth(170);
                ImGui::InputDouble("bottom", &s_ask.bottom, 0.25, 1.0, "%.2f");
            }
        }
        if (!s_ask.error.empty()) ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "%s", s_ask.error.c_str());
        if (ImGui::Button("create") || ImGui::IsKeyPressed(ImGuiKey_Enter, false)) finish_asking();
        ImGui::SameLine();
        if (ImGui::Button("cancel")) s_ask.open = false;
    }
    ImGui::End();
    if (!open) s_ask.open = false;
}

// The name row of a room area or a weather zone: typed, then Enter or the button.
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

// The four edges of a rectangle as numbers.
void edge_rows(const me::Item& it) {
    static constexpr const char* kEdges[] = {"west edge (x)", "north edge (z)", "east edge (x)", "south edge (z)"};
    double v[4] = {it.points[0][0], it.points[0][1], it.points[1][0], it.points[1][1]};
    for (int i = 0; i < 4; ++i) {
        if (!ImGui::DragScalar(kEdges[i], ImGuiDataType_Double, &v[i], static_cast<float>(state().step * 0.2), nullptr,
                               nullptr, "%.3f"))
            continue;
        if (v[0] >= v[2] || v[1] >= v[3]) continue;
        doc()->begin("set", next_gesture());
        const Result<void> done = doc()->set_points(it.key, {{v[0], v[1]}, {v[2], v[3]}});
        doc()->commit();
        if (!done) state().status = done.error();
    }
}

void opening_rows(const me::Item& it) {
    ImGui::SeparatorText("openings: windows and doors");
    ImGui::TextWrapped("From inside a zone without weather the snow and the rain outside are seen only through its "
                       "openings: a line along the window or the door, on the zone's wall.");
    int remove = -1;
    for (std::size_t i = 0; i < it.openings.size(); ++i) {
        const std::array<double, 4>& o = it.openings[i];
        ImGui::PushID(static_cast<int>(i));
        ImGui::Text("%zu: (%.2f, %.2f) - (%.2f, %.2f), %.2f m", i + 1, o[0], o[1], o[2], o[3],
                    std::hypot(o[2] - o[0], o[3] - o[1]));
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
        ImGui::PopID();
    }
    if (remove >= 0) {
        std::vector<std::array<double, 4>> lines = it.openings;
        lines.erase(lines.begin() + remove);
        const Result<void> done = doc()->set_openings(it.key, lines);
        if (!done) state().status = done.error();
    }
    const bool armed = s_arm == Arm::Opening && s_opening_of == it.key;
    if (ImGui::Button(armed ? "click the two ends of the window... (Esc)" : "add an opening: click its two ends")) {
        s_arm = armed ? Arm::None : Arm::Opening;
        s_opening_of = it.key;
        state().pending.clear();
        if (!armed) state().status = "opening: click one end of the window or door on the model, then the other";
    }
}

void box(Draw3D& d, const me::Point& a, const me::Point& b, double top, double bottom, const Color& color, float width) {
    const double xs[4] = {a[0], b[0], b[0], a[0]}, zs[4] = {a[1], a[1], b[1], b[1]};
    for (int i = 0; i < 4; ++i) {
        const int n = (i + 1) % 4;
        d.line({xs[i], bottom, zs[i]}, {xs[n], bottom, zs[n]}, color, width);
        d.line({xs[i], top, zs[i]}, {xs[n], top, zs[n]}, color, width);
        d.line({xs[i], bottom, zs[i]}, {xs[i], top, zs[i]}, color, width);
    }
}

void fill_box(const me::Point& a, const me::Point& b, double top, double bottom, Color color, float alpha) {
    color.a = alpha;
    const double xs[4] = {a[0], b[0], b[0], a[0]}, zs[4] = {a[1], a[1], b[1], b[1]};
    fill_polygon({{xs[0], bottom, zs[0]}, {xs[1], bottom, zs[1]}, {xs[2], bottom, zs[2]}, {xs[3], bottom, zs[3]}},
                 color);
    for (int i = 0; i < 4; ++i) {
        const int n = (i + 1) % 4;
        fill_polygon({{xs[i], bottom, zs[i]}, {xs[n], bottom, zs[n]}, {xs[n], top, zs[n]}, {xs[i], top, zs[i]}}, color);
    }
}

// The ground level a zone or an area without heights is drawn from: the last picked point's, as the other marks.
double shown_ground() { return last_pick().hit ? last_pick().point.y : 0.0; }

}  // namespace

void ask_room_area(const me::Point& at) {
    if (doc() == nullptr) return;
    s_ask = {};
    s_ask.open = s_ask.room = true;
    s_ask.a = {at[0] - 5, at[1] - 5};
    s_ask.b = {at[0] + 5, at[1] + 5};
    put(s_ask.name, sizeof(s_ask.name), free_name("room"));
    const sh::maps::MapRuntime& map = sh::maps::map_runtime();
    const int here = map.has_rooms() ? map.room_at(static_cast<int>(at[0] * 4096.0), static_cast<int>(at[1] * 4096.0)) : 0;
    const int inside = over_a_placed_model(at) ? interior_like_nearest(at) : 0;
    s_ask.number = inside > 0 ? inside : here > 0 ? here : 1;
}

void arm_weather_zone() {
    s_arm = Arm::Zone;
    state().pending.clear();
    state().status = "weather zone: click one corner of the zone on the map, then the opposite corner";
}

bool weather_pick(const Pick& pick) {
    if (s_ask.open) return true;
    if (s_arm == Arm::None || doc() == nullptr) return false;
    State& s = state();
    const std::optional<me::Vec3> at = tool_click_point(pick);
    if (!at) return true;
    s.pending.push_back(*at);
    if (s.pending.size() < 2) {
        s.status = s_arm == Arm::Zone ? "weather zone: now the opposite corner" : "opening: now its other end";
        return true;
    }
    const std::vector<me::Vec3> p = std::exchange(s.pending, {});
    const Arm arm = std::exchange(s_arm, Arm::None);
    if (arm == Arm::Zone) {
        if (std::abs(p[0][0] - p[1][0]) < 0.2 || std::abs(p[0][2] - p[1][2]) < 0.2) {
            s.status = "weather zone: the two corners are on one line; nothing was made";
            return true;
        }
        s_ask = {};
        s_ask.open = true;
        s_ask.a = {std::min(p[0][0], p[1][0]), std::min(p[0][2], p[1][2])};
        s_ask.b = {std::max(p[0][0], p[1][0]), std::max(p[0][2], p[1][2])};
        s_ask.bottom = std::max(p[0][1], p[1][1]) + 0.5;
        s_ask.top = std::min(p[0][1], p[1][1]) - 3.0;
        put(s_ask.name, sizeof(s_ask.name), free_name("zone"));
        return true;
    }
    const me::Item* zone = doc()->find(s_opening_of);
    if (zone == nullptr || zone->kind != me::Kind::Weather) return true;
    if (std::hypot(p[0][0] - p[1][0], p[0][2] - p[1][2]) < 0.05) {
        s.status = "opening: its two ends are one point; nothing was made";
        return true;
    }
    std::vector<std::array<double, 4>> lines = zone->openings;
    lines.push_back({p[0][0], p[0][2], p[1][0], p[1][2]});
    const Result<void> done = doc()->set_openings(zone->key, lines);
    s.status = done ? "an opening of " + zone->id + ": the weather outside is seen through it from inside"
                    : done.error();
    return true;
}

void weather_overlay(Draw3D& d) {
    draw_asking();
    if (s_arm != Arm::None && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        s_arm = Arm::None;
        state().pending.clear();
        state().status = "cancelled";
    }
    if (s_arm != Arm::None)
        for (const me::Vec3& p : state().pending) d.knob(v3(p), 8.0f, kOpeningColor);
    if (s_ask.open && !s_ask.room) {
        const double ground = s_ask.limit ? s_ask.bottom : shown_ground();
        box(d, s_ask.a, s_ask.b, s_ask.limit ? s_ask.top : ground - kShownHeight, ground, kKindColors[s_ask.kind], 2.0f);
    }
}

void draw_area_item(Draw3D& d, const me::Item& it, bool selected, const Color& colour) {
    if (it.points.size() != 2) return;
    const bool zone = it.kind == me::Kind::Weather;
    const double ground = zone && it.height ? (*it.height)[1] : shown_ground();
    const double top = zone && it.height ? (*it.height)[0] : ground - kShownHeight;
    Color line = selected ? selected_color() : colour;
    if (zone && !it.enabled) line.a *= 0.45f;
    fill_box(it.points[0], it.points[1], top, ground, colour, (selected ? 0.16f : 0.07f) * state().layers.opacity);
    box(d, it.points[0], it.points[1], top, ground, line, selected ? 3.0f : 1.5f);
    std::string label = it.id;
    if (zone) {
        label += std::string(": ") + kKindWords[kind_index(it.detail)] + (it.enabled ? "" : " (listed as off)");
    } else {
        label += ": room " + std::to_string(it.number);
    }
    d.label({it.points[0][0], top, it.points[0][1]}, label, line);
    for (const std::array<double, 4>& o : it.openings) {
        const double sill = ground - 0.9, head = ground - 2.1;
        d.line({o[0], sill, o[1]}, {o[2], sill, o[3]}, kOpeningColor, 3.0f);
        d.line({o[0], head, o[1]}, {o[2], head, o[3]}, kOpeningColor, 3.0f);
        d.line({o[0], sill, o[1]}, {o[0], head, o[1]}, kOpeningColor, 3.0f);
        d.line({o[2], sill, o[3]}, {o[2], head, o[3]}, kOpeningColor, 3.0f);
    }
}

void draw_weather_item(Draw3D& d, const me::Item& it, bool selected) {
    draw_area_item(d, it, selected, kKindColors[kind_index(it.detail)]);
}

void area_rows(const me::Item& it) {
    me::Document& d = *doc();
    if (it.points.size() != 2) return;
    name_row(it);
    if (it.kind == me::Kind::Room) {
        int room = it.number;
        if (room_combo("room", &room)) {
            const Result<void> done = d.set_number(it.key, "room", room);
            if (!done) state().status = done.error();
        }
        edge_rows(it);
        const std::string twin = weather_twin(it);
        bool none = d.find(twin) != nullptr;
        if (ImGui::Checkbox("no weather here", &none)) {
            const Result<void> done = none ? [&]() -> Result<void> {
                const auto added = d.add_weather(it.points[0], it.points[1], it.id + "_weather", "none");
                return added ? Result<void>::ok() : Result<void>::fail(added.error());
            }()
                                           : d.remove(twin);
            state().status = !done ? done.error()
                             : none ? "the weather zone " + it.id + "_weather keeps the snow and the rain out of it"
                                    : "its weather zone is gone: the room number decides the weather again";
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("A weather zone \"no weather inside\" over the same rectangle (%s_weather, in the list\n"
                              "of weather zones: its openings and heights are set there). The zone decides the\n"
                              "weather; the room number decides the sounds and footsteps.",
                              it.id.c_str());
        if (none) {
            ImGui::SameLine();
            if (ImGui::SmallButton("select its zone")) select({twin});
        } else {
            const bool interior = [&] {
                for (const RoomChoice& c : room_choices())
                    if (c.room == it.number) return c.interior;
                return false;
            }();
            ImGui::TextDisabled(interior ? "room %d is an interior of the map: it has no weather by itself"
                                         : "room %d is outdoors: the map's weather falls here",
                                it.number);
        }
        return;
    }
    int kind = kind_index(it.detail);
    if (ImGui::Combo("kind", &kind, kKindWords, 4)) {
        const Result<void> done = d.set_weather_kind(it.key, kKinds[kind]);
        if (!done) state().status = done.error();
    }
    edge_rows(it);
    bool limit = it.height.has_value();
    me::Point h = it.height.value_or(me::Point{shown_ground() - kShownHeight, shown_ground() + 0.5});
    bool set = ImGui::Checkbox("only between two heights", &limit);
    if (limit) {
        set = ImGui::DragScalar("top (y, up is -)", ImGuiDataType_Double, &h[0], 0.05f, nullptr, nullptr, "%.2f") || set;
        set = ImGui::DragScalar("bottom", ImGuiDataType_Double, &h[1], 0.05f, nullptr, nullptr, "%.2f") || set;
    }
    if (set && (!limit || h[0] < h[1])) {
        d.begin("set height", next_gesture());
        const Result<void> done = d.set_weather_height(it.key, limit ? std::optional<me::Point>(h) : std::nullopt);
        d.commit();
        if (!done) state().status = done.error();
    }
    bool enabled = it.enabled;
    if (ImGui::Checkbox("on when the map loads", &enabled)) (void)d.set_weather_enabled(it.key, enabled);
    if (ImGui::IsItemHovered()) {
        const std::string flag = sw::zone_flag(it.id, it.enabled ? "off" : "on");
        ImGui::SetTooltip("A script switches the zone with sh.weather.zone_set_enabled(\"%s\", true or false);\n"
                          "the state is the event flag %s, saved and shared in multiplayer.",
                          it.id.c_str(), flag.c_str());
    }
    for (const char* field : {"enabled_when", "disabled_when"}) {
        static char text[2][192];
        static std::string of[2];
        const int n = field[0] == 'e' ? 0 : 1;
        const std::string& now = n == 0 ? it.enabled_when : it.disabled_when;
        if (of[n] != it.key + now) {
            of[n] = it.key + now;
            put(text[n], sizeof(text[n]), now);
        }
        ImGui::SetNextItemWidth(-150);
        if (ImGui::InputText(n == 0 ? "on while flag set" : "off while flag set", text[n], sizeof(text[n]),
                             ImGuiInputTextFlags_EnterReturnsTrue)) {
            const Result<void> done = d.set_weather_flags(it.key, field, text[n]);
            state().status = done ? std::string(field) + " set" : done.error();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("\"%s\": event flag names in full (\"%s:night_fell\"), several divided by spaces;\n"
                              "Enter sets them. The zone follows the story with no script.",
                              field, state().mod_id.c_str());
    }
    opening_rows(it);
}

void push_weather_zones() {
    static std::uint32_t pushed = 0;
    static const me::Document* of = nullptr;
    const me::Document* d = doc();
    if (d == nullptr) {
        of = nullptr;
        return;
    }
    if (of == d && pushed == d->revision()) return;
    of = d;
    pushed = d->revision();
    const auto q = [](double metres) { return static_cast<std::int32_t>(metres * 4096.0); };
    std::vector<sw::WeatherZone> zones;
    for (const me::Item& it : d->items()) {
        if (it.kind != me::Kind::Weather || it.points.size() != 2) continue;
        sw::WeatherZone z;
        z.id = it.id;
        z.x0 = q(it.points[0][0]), z.z0 = q(it.points[0][1]), z.x1 = q(it.points[1][0]), z.z1 = q(it.points[1][1]);
        if (z.x0 >= z.x1 || z.z0 >= z.z1) continue;
        if (it.height) z.has_height = true, z.top = q((*it.height)[0]), z.bottom = q((*it.height)[1]);
        z.kind = z.listed_kind = static_cast<sw::ZoneKind>(kind_index(it.detail));
        z.enabled = z.listed_enabled = it.enabled;
        const auto names = [](const std::string& text) {
            std::vector<std::string> out;
            for (std::size_t at = 0; at < text.size();) {
                const std::size_t end = std::min(text.find(' ', at), text.size());
                if (end > at) out.push_back(text.substr(at, end - at));
                at = end + 1;
            }
            return out;
        };
        z.enabled_when = names(it.enabled_when);
        z.disabled_when = names(it.disabled_when);
        for (const std::array<double, 4>& o : it.openings) z.openings.push_back({q(o[0]), q(o[1]), q(o[2]), q(o[3])});
        zones.push_back(std::move(z));
    }
    // A document without zones leaves the map's own (another mod's) alone until it has had one.
    static bool had = false;
    if (zones.empty() && !had) return;
    had = !zones.empty();
    sw::weather_zones().set(std::move(zones));
}

}  // namespace sh::tools::mapedit
