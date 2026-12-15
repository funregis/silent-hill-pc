// SPDX-License-Identifier: GPL-3.0-or-later
//
// The drawn map on the running game (engine/screens/drawn_map.h; config `drawn_map`): the walls of the map's
// collision, the doors of its events, Harry's place every update, and the screen that shows the sheet on the paper
// over the stopped world. The sheet lives in the progress record (SaveRecord::drawn_maps), so saves, deaths and
// loads keep or drop it as they do the rest of the game's progress.

#include "engine/screens/drawn_map_view.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "engine/app/game_data_dir.h"
#include "engine/app/pc_paths.h"
#include "engine/config/pc_config.h"
#include "engine/game_state/game_state.h"
#include "engine/game_state/save_record.h"
#include "engine/game_state/session.h"
#include "engine/gameflow/flow_data.h"
#include "engine/gameflow/map_event_state.h"
#include "engine/ids/game_numbers.h"
#include "engine/loader/queue/disc_files.h"
#include "engine/log/sh_log.h"
#include "engine/maps/map_runtime.h"
#include "engine/mods/mods_c.h"
#include "engine/screens/drawn_map.h"
#include "engine/screens/drawn_map_paint.h"
#include "engine/screens/paper_map.h"
#include "engine/screens/screen_fade.h"
#include "engine/screens/screens_view.h"
#include "engine/world/cell_grid.h"
#include "engine/world/cell_collision.h"
#include "engine/world/ground_query.h"
#include "engine/world/game/character_world.h"
#include "engine/world/world.h"
#include "features/hud/overlay_text.h"
#include "formats/common/json.h"
#include "formats/png/sh_png.h"
#include "i18n/localization.h"
#include "render/overlay/overlay.h"

extern "C" std::int32_t GameFlow_DoorOpenSound(std::int32_t set);

namespace sh::screens {

namespace {

namespace gs = sh::game_state;
namespace ov = sh::overlay;
namespace json = sh::json;

constexpr float kQ12 = 4096.0f;
constexpr float kTwoPi = 6.28318530718f;
constexpr sh::world::CellIndex kNoFloor = sh::world::kNoCellIndex;
// The strokes' picture is made at the paper's size on screen, up to this width; wider it is stretched.
constexpr int kMaxPictureWidth = 2048;
// The sheet stands in for a 320x240 page of the map screen.
constexpr int kSheetW = 320;
constexpr int kSheetH = 240;
// The strokes are painted this many times the size of the whole sheet on screen: the pad's zoom shows half of it.
constexpr float kZoomSharpness = 2.0f;
// An event point further than this from Harry is not the door he just tried: the mark goes where he stands.
constexpr float kEventPointReach = 3.0f;
// A place Harry was put at counts once he has moved this far from it on foot.
constexpr float kFirstStep = 0.2f;

std::string mods_dir() {
    char mods[1024];
    PcPaths_ExeFile(mods, sizeof(mods), "mods");
    return mods;
}

const DrawnMapRules& rules() {
    static const DrawnMapRules* loaded = nullptr;
    if (loaded == nullptr) {
        std::vector<std::string> warnings;
        std::string source;
        const Result<std::string> text =
            sh::gameflow::read_config_file(ShGameData_Path(), mods_dir(), "drawn_map.json", &source, warnings);
        DrawnMapRules r = DrawnMapRules::builtin();
        if (text) {
            Result<DrawnMapRules> parsed = DrawnMapRules::parse(text.value());
            if (parsed) {
                r = std::move(parsed.value());
            } else {
                SH_ERR("[DRAWNMAP] config/drawn_map.json: %s (built-in rules)", parsed.error().c_str());
            }
        }
        loaded = new DrawnMapRules(std::move(r));
    }
    return *loaded;
}

// What one map gives the drawn map, read when the map is first played with the option on.
struct MapData {
    std::string map;
    DrawnMapPlan plan;
    DrawnMapGeometry geometry;
    bool built = false;
    bool checked = false;               // the layout of the map's file is checked against the map
    std::vector<std::string> handlers;  // the map's event handler names by slot (handlers.json)
    // The doors the map's events show, worked out once the events are loaded.
    mutable std::vector<DrawnMapPoint> doors;
    mutable std::vector<DrawnMapPoint> ways;  // room loads that open no door
    mutable bool doors_known = false;
};

MapData& map_data() {
    static MapData data;
    const std::string& name = sh::maps::map_runtime().name();
    if (data.map == name) {
        return data;
    }
    drawn_map_close();  // a screen left open on the old map shows nothing of the new one
    data = MapData{};
    data.map = name;
    data.plan.sheet = name;
    if (name.empty()) {
        return data;
    }
    std::vector<std::string> warnings;
    std::string source;
    const Result<std::string> text = sh::gameflow::read_data_file(ShGameData_Path(), mods_dir(), "maps/" + name,
                                                                  "drawn_map.json", &source, warnings);
    if (text) {
        Result<DrawnMapPlan> parsed = DrawnMapPlan::parse(text.value(), name);
        if (parsed) {
            data.plan = std::move(parsed.value());
        } else {
            SH_ERR("[DRAWNMAP] maps/%s/drawn_map.json: %s", name.c_str(), parsed.error().c_str());
        }
    }
    const Result<std::string> handlers =
        sh::gameflow::read_data_file(ShGameData_Path(), mods_dir(), "maps/" + name, "handlers.json", &source, warnings);
    if (handlers) {
        if (const Result<json::Value> doc = json::parse(handlers.value()); doc) {
            if (const json::Value* list = doc.value().find("handlers"); list != nullptr && list->is_array()) {
                for (const json::Value& h : list->array()) {
                    const json::Value* index = h.find("index");
                    const json::Value* fn = h.find("name");
                    if (index == nullptr || !index->is_integer() || fn == nullptr || !fn->is_string() ||
                        index->integer() < 0 || index->integer() >= sh::maps::kEventHandlers) {
                        continue;
                    }
                    const auto slot = static_cast<std::size_t>(index->integer());
                    if (data.handlers.size() <= slot) {
                        data.handlers.resize(slot + 1);
                    }
                    data.handlers[slot] = fn->string();
                }
            }
        }
    }
    return data;
}

// The walls of the map's cells as the world module places them: every cell file of the map's grid at its cell.
void build_geometry(MapData& data) {
    data.built = true;
    sh::world::game::boot_world();
    std::vector<DrawnEdge> edges;
    std::vector<DrawnPillar> pillars;
    std::map<std::pair<std::int32_t, std::int32_t>, sh::world::PlacedCell> placed;
    const sh::world::CellGrid& grid = sh::world::map_cells();
    grid.for_each_cell([&](sh::world::CellCoord at) {
        std::string stem = sh::loader::disc_files().name(grid.file_at(at));
        if (const std::size_t dot = stem.find('.'); dot != std::string::npos) {
            stem.resize(dot);
        }
        const std::shared_ptr<const sh::world::CellCollision> cell = sh::world::world().cell(stem);
        if (!cell || stem.size() < 4) {
            return;
        }
        std::int32_t origin_x = cell->origin_x, origin_z = cell->origin_z;
        const std::string_view digits = std::string_view(stem).substr(stem.size() - 4);
        const std::optional<std::int32_t> file_x = sh::world::parse_cell_digits(digits[0], digits[1]);
        const std::optional<std::int32_t> file_z = sh::world::parse_cell_digits(digits[2], digits[3]);
        if (file_x && file_z) {
            origin_x += (at.x - *file_x) * sh::world::kCellSizeGeometry;
            origin_z += (at.z - *file_z) * sh::world::kCellSizeGeometry;
        }
        const auto metres = [](std::int32_t q8) { return static_cast<float>(q8) / 256.0f; };
        placed[{at.x, at.z}] = {cell.get(), origin_x, origin_z};
        for (const sh::world::WallEdge& e : cell->edges) {
            const bool left = e.floor_left != kNoFloor, right = e.floor_right != kNoFloor;
            if (left == right) {
                continue;  // a step between two floors, or no floor at all: nothing to stand against
            }
            const sh::world::Point3& s = cell->vertices[e.start_vertex];
            const sh::world::Point3& t = cell->vertices[e.end_vertex];
            DrawnEdge w;
            w.ax = metres(s.x + origin_x);
            w.az = metres(s.z + origin_z);
            w.bx = metres(t.x + origin_x);
            w.bz = metres(t.z + origin_z);
            // The floor on the left of the edge lies across its stored direction turned a quarter: (-dz, dx), as the
            // collision's own edge frame measures it.
            const float dir_len = std::hypot(static_cast<float>(e.dir_x), static_cast<float>(e.dir_z));
            if (std::hypot(w.bx - w.ax, w.bz - w.az) < 1e-3f || dir_len < 1.0f) {
                continue;
            }
            const float side = left ? 1.0f : -1.0f;
            w.nx = -static_cast<float>(e.dir_z) / dir_len * side;
            w.nz = static_cast<float>(e.dir_x) / dir_len * side;
            // Its top; Y grows downwards.
            w.y = -metres((s.y + t.y) / 2);
            edges.push_back(w);
        }
        for (const sh::world::Pillar& p : cell->pillars) {
            pillars.push_back({metres(p.position.x + origin_x), metres(p.position.z + origin_z), metres(p.radius)});
        }
    });
    // The game's own ground query on the map's cells, on a ledger of its own so the game's passes are untouched.
    std::uint8_t pass = 0;
    std::array<std::uint8_t, 256> marks{};
    const DrawnGround ground = [&](float x, float z) -> std::optional<float> {
        const std::int32_t qx = static_cast<std::int32_t>(std::lround(x * kQ12));
        const std::int32_t qz = static_cast<std::int32_t>(std::lround(z * kQ12));
        const sh::world::CellCoord c = sh::world::cell_of(qx, qz);
        const auto it = placed.find({c.x, c.z});
        if (it == placed.end()) {
            return std::nullopt;
        }
        const sh::world::GroundSample s = sh::world::sample_ground(
            &it->second, sh::world::VisitLedger{&pass, std::span<std::uint8_t>(marks)}, qx, qz, 0xFFFFu);
        if (s.ground_type == 0) {
            return std::nullopt;
        }
        return -static_cast<float>(s.height) / kQ12;
    };
    std::vector<DrawnWall> walls = drawn_map_walls(edges, ground, rules());
    data.geometry.build(std::move(walls), std::move(pillars), rules(), data.plan.ignore, data.plan.walls,
                        data.plan.furniture, data.plan.straight, data.plan.pencil);
    data.geometry.measure_ground(ground);
    SH_LOG_INFO(GAME, "[DRAWNMAP] %s: %zu walls, %zu pillars", data.map.c_str(), data.geometry.walls().size(),
                data.geometry.pillars().size());
}

// The map is drawn and its walls are known.
MapData* ready_map() {
    if (sh::config::settings().drawnMap == 0 || !gs::save_active()) {
        return nullptr;
    }
    MapData& data = map_data();
    if (!data.plan.enabled) {
        return nullptr;
    }
    if (!data.built) {
        build_geometry(data);
    }
    return data.geometry.empty() ? nullptr : &data;
}

DrawnMapPoint harry_at() {
    const sh::entities::CharacterRecord& harry = sh::game::session().system.characters.player;
    return {static_cast<float>(harry.position.x) / kQ12, static_cast<float>(harry.position.z) / kQ12};
}

// The height of Harry's feet, metres up (the game's y points down).
float harry_y() { return -static_cast<float>(sh::game::session().system.characters.player.position.y) / kQ12; }

float harry_heading() {
    return static_cast<float>(sh::game::session().system.characters.player.rotation.y) / kQ12 * kTwoPi;
}

std::string handler_name(const MapData& data, int slot) {
    if (const sh::maps::ModEventInfo* mod = sh::maps::map_runtime().mod_event_at_slot(slot)) {
        return mod->handler;
    }
    return slot >= 0 && static_cast<std::size_t>(slot) < data.handlers.size()
               ? data.handlers[static_cast<std::size_t>(slot)]
               : std::string();
}

// The mark the map's file gives the door of an event showing message `number`.
std::optional<DrawnMapMark> message_mark(const MapData& data, int number) {
    if (data.plan.messages.empty()) {
        return std::nullopt;
    }
    const char* key = sh::ids::map_message_key(data.map, number);
    return key != nullptr ? data.plan.message_mark(key) : std::nullopt;
}

// The doors the map's events show: a door into another room or map, the doors of the door handlers and of the
// messages the map's file marks a door by.
const std::vector<DrawnMapPoint>& event_doors(const MapData& data) {
    if (data.doors_known || !gs::map_events_loaded()) {
        return data.doors;
    }
    data.doors_known = true;
    const sh::maps::MapPointRecord* points = sh::maps::map_runtime().points();
    std::vector<DrawnMapPoint> doors;
    for (int i = 0; i < gs::map_event_count(); i++) {
        const gs::MapEvent e = gs::map_event(i);
        const bool door =
            e.sys_state == static_cast<int>(gs::SysState::LoadRoom) ||
            e.sys_state == static_cast<int>(gs::SysState::LoadOverlay) ||
            (e.sys_state == static_cast<int>(gs::SysState::EventCallback) &&
             rules().handler_mark(handler_name(data, e.param)).has_value()) ||
            (e.sys_state == static_cast<int>(gs::SysState::ReadMessage) && message_mark(data, e.param).has_value());
        // A load whose sound set opens no door is a way that goes on (stairs between floors, stairs out of the
        // map): no door either.
        const bool open_way = (e.sys_state == static_cast<int>(gs::SysState::LoadRoom) ||
                               e.sys_state == static_cast<int>(gs::SysState::LoadOverlay)) &&
                              GameFlow_DoorOpenSound(e.sound_pair) == gs::kSfxBase;
        // An event that starts on its own (no trigger at its point) is a scene's move, no door.
        if (door && e.trigger_type != 0 && e.point >= 0 && e.point < sh::maps::kMapPoints) {
            (open_way ? data.ways : doors)
                .push_back(
                    {static_cast<float>(points[e.point].x) / kQ12, static_cast<float>(points[e.point].z) / kQ12});
        }
    }
    data.doors = drawn_map_event_doors(doors, &data.plan, rules());
    return data.doors;
}

DrawnMapContext context(const MapData& data) {
    event_doors(data);
    return {&data.geometry, &rules(), &data.plan, data.doors_known ? &data.doors : nullptr,
            data.doors_known ? &data.ways : nullptr};
}

// Harry between two updates. Reset whenever the game leaves play for the title side, so the place a save loads him
// at is no door.
struct Tracker {
    bool valid = false;
    std::string map;
    DrawnMapPoint at;
    float heading = 0.0f;
    DrawnMapPoint revealed_at{1e9f, 1e9f};
    int room = -1;
    const void* event = nullptr;  // the event whose handler last ran
    bool leaving = false;         // the map load of this event is noted
    // A door's load ran since Harry last stood in play: only then is a long jump a way through a door (the console's
    // tp and a scene that moves him are not).
    bool door = false;
    // Where that load puts him: the door he comes in by, wherever a scene behind it walks him on to.
    std::optional<DrawnMapPoint> door_to;
    int level = 0;  // the floor he is on
    // He was put at `land` and has not taken a step since: nothing is drawn there yet.
    bool landed = false;
    DrawnMapPoint land;
};
Tracker g_tracker;

// The screen.
struct Screen {
    bool open = false;
    int floor = 0;           // the floor shown
    std::string floor_name;  // written on the sheet when it has more than one floor
    DrawnMapDrawing drawing;
    float min_scale = 0.0f, max_scale = 0.0f;
    DrawnMapView page;  // sheet metres to texels of the 320x240 sheet the map screen shows
    ov::TextureId paper = 0;
    bool paper_failed = false;
    ov::TextureId strokes = 0;
    int strokes_w = 0, strokes_h = 0;
    DrawnMapView view;  // sheet metres to pixels of the strokes picture
    // What the map screen showed this frame: where the sheet lies in its draw coordinates and the arrow.
    bool placed = false;
    PaperMapSheetPlace place;
    std::optional<PaperMapArrow> arrow;
    std::vector<PaperMapArrow> partner_arrows;
    std::array<float, 4> screen{-160.0f, 160.0f, -240.0f, 240.0f};  // left, right, top, bottom draw coordinates
};
Screen g_screen;

void note_door_at(const MapData& data, DrawnMapPoint p) {
    float along = 0.0f;
    if (data.geometry.nearest_wall(p.x, p.z, rules().door_snap, &along) >= 0) {
        drawn_map_mark(drawn_map_sheet(sh::game::save_record().drawn_maps, data.plan.sheet), context(data), p,
                       DrawnMapMark::Door);
    }
}

// Harry stands at `at` in play: his room, his floor, what he sees. `walked`: he came there on foot.
void stand(MapData& data, DrawnMapPoint at, bool walked) {
    const DrawnMapContext ctx = context(data);
    sh::game::DrawnMapSheet& sheet = drawn_map_sheet(sh::game::save_record().drawn_maps, data.plan.sheet);
    const int room = drawn_map_enter(sheet, ctx, at.x, at.z);
    g_tracker.level = drawn_map_climb(sheet, ctx, at, harry_y(), g_tracker.level, walked);
    if (room != g_tracker.room ||
        std::hypot(at.x - g_tracker.revealed_at.x, at.z - g_tracker.revealed_at.z) >= rules().reveal_step) {
        drawn_map_reveal(sheet, ctx, at.x, at.z);
        g_tracker.revealed_at = at;
    }
    g_tracker.valid = true;
    g_tracker.map = data.map;
    g_tracker.at = at;
    g_tracker.heading = harry_heading();
    g_tracker.room = room;
}

// The place Harry was put at counts now: how he got there from where he last stood, and the room around it.
void arrive(MapData& data) {
    if (!g_tracker.landed) {
        return;
    }
    const DrawnMapContext ctx = context(data);
    sh::game::DrawnMapSheet& sheet = drawn_map_sheet(sh::game::save_record().drawn_maps, data.plan.sheet);
    const DrawnMapPoint land = g_tracker.land;
    // A load whose sound set opens no door is a way that goes on (Nowhere's open passages).
    const bool open_way = GameFlow_DoorOpenSound(sh::game::session().system.scene.sfx_pair) == gs::kSfxBase;
    if (g_tracker.valid && g_tracker.map != data.map) {
        // Into this map from another: the door he came through is where he was put.
        g_tracker.revealed_at = {1e9f, 1e9f};
        g_tracker.room = -1;
        if (!open_way) {
            note_door_at(data, land);
        }
    } else if (g_tracker.valid) {
        DrawnMapCrossing crossing = DrawnMapCrossing::Foot;
        if (g_tracker.door) {
            crossing = open_way ? DrawnMapCrossing::Passage : DrawnMapCrossing::Door;
        }
        drawn_map_pass(sheet, ctx, g_tracker.at, land, crossing, g_tracker.heading,
                       g_tracker.door ? g_tracker.door_to : std::nullopt);
    }
    g_tracker.door = false;
    g_tracker.door_to.reset();
    g_tracker.landed = false;
    stand(data, land, false);
}

}  // namespace

void drawn_map_frame() {
    if (sh::config::settings().drawnMap == 0) {
        g_tracker = {};
        return;
    }
    const gs::GameState state = gs::game_state();
    // The title side and the load screen start over; MainLoadScreen is also the load of a room behind a door.
    if (static_cast<int>(state) < static_cast<int>(gs::GameState::MainLoadScreen)) {
        g_tracker = {};
        return;
    }
    if (state != gs::GameState::InGame) {
        return;
    }
    MapData* data = ready_map();
    const DrawnMapPoint at = harry_at();
    if (data == nullptr) {
        g_tracker.valid = true;
        g_tracker.map = sh::maps::map_runtime().name();
        g_tracker.at = at;
        g_tracker.room = -1;
        g_tracker.landed = false;
        return;
    }
    const DrawnMapContext ctx = context(*data);
    if (!data->checked && gs::map_events_loaded()) {
        data->checked = true;
        for (const std::string& line : drawn_map_check(ctx, event_doors(*data))) {
            SH_ERR("[DRAWNMAP] maps/%s/drawn_map.json: %s", data->map.c_str(), line.c_str());
        }
    }
    sh::game::DrawnMapSheet& sheet = drawn_map_sheet(sh::game::save_record().drawn_maps, data->plan.sheet);
    const gs::SysState sys = gs::sys_state();
    if (sys == gs::SysState::LoadRoom || sys == gs::SysState::LoadOverlay) {
        g_tracker.door = true;
        if (sys == gs::SysState::LoadRoom) {
            const sh::maps::MapPointRecord& to = sh::gameflow::map_event_state().arrival;
            g_tracker.door_to = DrawnMapPoint{static_cast<float>(to.x) / kQ12, static_cast<float>(to.z) / kQ12};
        }
    }

    // A door handler ran: Harry tried that door. Or he read a message the map's file marks its door by.
    const sh::gameflow::MapEventState& ev = sh::gameflow::map_event_state();
    if ((sys == gs::SysState::EventCallback || sys == gs::SysState::ReadMessage) && ev.event != nullptr) {
        if (ev.event != g_tracker.event) {
            g_tracker.event = ev.event;
            const std::optional<DrawnMapMark> mark =
                sys == gs::SysState::EventCallback
                    ? rules().handler_mark(handler_name(*data, static_cast<int>(ev.param)))
                    : message_mark(*data, static_cast<int>(ev.param));
            if (mark) {
                const auto* record = static_cast<const sh::maps::MapEventRecord*>(ev.event);
                const sh::maps::MapEventRecord* first = sh::maps::map_runtime().events();
                // The door the event belongs to (a lift's button marks the lift's door), on the side of the room
                // Harry stands in; an event far from him marks the wall by him.
                DrawnMapPoint p = at;
                if (record >= first && record < first + sh::maps::kMapEvents) {
                    const sh::maps::MapPointRecord& point = sh::maps::map_runtime().points()[record->point];
                    const DrawnMapPoint q = drawn_map_door_of(
                        event_doors(*data), {static_cast<float>(point.x) / kQ12, static_cast<float>(point.z) / kQ12},
                        rules());
                    if (std::hypot(q.x - at.x, q.z - at.z) <= kEventPointReach) {
                        p = q;
                    }
                }
                drawn_map_mark(sheet, ctx, p, *mark, at);
            }
        }
    } else {
        g_tracker.event = nullptr;
    }
    // Off to another map: the door he leaves by, unless the way out is an open one.
    if (sys == gs::SysState::LoadOverlay) {
        if (!g_tracker.leaving) {
            g_tracker.leaving = true;
            const auto* record = static_cast<const sh::maps::MapEventRecord*>(ev.event);
            const sh::maps::MapEventRecord* first = sh::maps::map_runtime().events();
            const bool open_way =
                record >= first && record < first + sh::maps::kMapEvents &&
                GameFlow_DoorOpenSound(gs::map_event(static_cast<int>(record - first)).sound_pair) == gs::kSfxBase;
            if (!open_way) {
                note_door_at(*data, at);
            }
        }
    } else {
        g_tracker.leaving = false;
    }

    // Where he goes counts only while he is in play: a scene that puts him somewhere for a moment (an elevator's
    // ride, a helper room of a cutscene) draws nothing there.
    if (sys != gs::SysState::Gameplay) {
        return;
    }
    // Put somewhere (the map's start, a door, a scene's move): the place counts once he takes a step there. A map
    // starts its scenes from a room of their own and moves him on before he can.
    const bool fresh = !g_tracker.valid || g_tracker.map != data->map;
    const DrawnMapPoint last = g_tracker.landed ? g_tracker.land : g_tracker.at;
    if ((fresh && !g_tracker.landed) || std::hypot(at.x - last.x, at.z - last.z) >= rules().teleport_distance) {
        g_tracker.landed = true;
        g_tracker.land = at;
        return;
    }
    if (g_tracker.landed) {
        if (std::hypot(at.x - g_tracker.land.x, at.z - g_tracker.land.z) < kFirstStep) {
            return;
        }
        arrive(*data);
    }
    g_tracker.door = false;  // a door's load that moved him less than a jump was no way to another room
    g_tracker.door_to.reset();
    if (at.x != g_tracker.at.x || at.z != g_tracker.at.z) {
        drawn_map_pass(sheet, ctx, g_tracker.at, at, DrawnMapCrossing::Foot, g_tracker.heading);
    }
    stand(*data, at, true);
}

bool drawn_map_available() {
    MapData* data = ready_map();
    if (data == nullptr) {
        return false;
    }
    // In a room the map's file hides Harry has no map: the game answers as it does where it gives him none.
    const DrawnMapPoint at = harry_at();
    return !context(*data).in_hidden_room(at.x, at.z);
}

bool drawn_map_reveal_room() {
    MapData* data = ready_map();
    if (data == nullptr) {
        return false;
    }
    arrive(*data);
    DrawnMapRules all = rules();
    all.whole_room = 1e9f;  // every room counts as small: all of it at once
    DrawnMapContext ctx = context(*data);
    ctx.rules = &all;
    const DrawnMapPoint at = harry_at();
    sh::game::DrawnMapSheet& sheet = drawn_map_sheet(sh::game::save_record().drawn_maps, data->plan.sheet);
    drawn_map_enter(sheet, ctx, at.x, at.z);
    drawn_map_reveal(sheet, ctx, at.x, at.z);
    return true;
}

std::vector<std::string> drawn_map_export_pictures(const std::string& stem) {
    std::vector<std::string> written;
    MapData* data = ready_map();
    if (data == nullptr) {
        return written;
    }
    const DrawnMapContext ctx = context(*data);
    const sh::game::DrawnMapSheet& sheet = drawn_map_sheet(sh::game::save_record().drawn_maps, data->plan.sheet);
    const auto [lowest, highest] = drawn_map_floors(sheet);
    const int lo = std::max(lowest, -sh::game::kDrawnMapFloorLimit);
    const int hi = std::min(highest, sh::game::kDrawnMapFloorLimit);
    constexpr int kW = 2048, kH = 1536;
    for (int floor = lo; floor <= hi; floor++) {
        const DrawnMapDrawing drawing = drawn_map_drawing(sheet, ctx, event_doors(*data), std::nullopt, floor);
        // The whole floor at once, on plain paper.
        const DrawnMapView view = drawn_map_fit(drawing, rules().style, 0.01f, rules().style.max_scale, kW, kH);
        const std::vector<std::uint8_t> ink = drawn_map_paint(drawing, rules().style, view, kW, kH);
        sh::png::Image image;
        image.width = kW;
        image.height = kH;
        image.color_type = sh::png::ColorType::Rgb;
        image.pixels.resize(static_cast<std::size_t>(kW) * kH * 3);
        constexpr std::uint8_t kPaper[3] = {236, 230, 214};
        for (std::size_t i = 0; i < static_cast<std::size_t>(kW) * kH; i++) {
            const unsigned a = ink[i * 4 + 3];
            for (int c = 0; c < 3; c++) {
                image.pixels[i * 3 + c] = static_cast<std::uint8_t>((ink[i * 4 + c] * a + kPaper[c] * (255 - a)) / 255);
            }
        }
        const Result<std::vector<std::uint8_t>> png = sh::png::encode(image, 6);
        const std::string path = stem + "_" + drawn_map_floor_name(rules().style, floor) + ".png";
        if (std::FILE* f = png ? std::fopen(path.c_str(), "wb") : nullptr) {
            std::fwrite(png.value().data(), 1, png.value().size(), f);
            std::fclose(f);
            written.push_back(path);
        }
    }
    return written;
}

std::optional<std::string> drawn_map_export_text(std::string* map) {
    MapData* data = ready_map();
    if (data == nullptr) {
        return std::nullopt;
    }
    arrive(*data);
    *map = data->map;
    return drawn_map_export(drawn_map_sheet(sh::game::save_record().drawn_maps, data->plan.sheet), context(*data));
}

namespace {

// The drawing of the floor shown, fitted to the sheet; painted at the next draw.
void compose(MapData& data) {
    const DrawnMapContext ctx = context(data);
    sh::game::DrawnMapSheet& sheet = drawn_map_sheet(sh::game::save_record().drawn_maps, data.plan.sheet);
    const DrawnMapPoint at = harry_at();
    std::optional<DrawnMapPose> harry;
    if (g_tracker.level == g_screen.floor) {
        harry = DrawnMapPose{at.x, at.z, harry_heading()};
    }
    g_screen.drawing = drawn_map_drawing(sheet, ctx, event_doors(data), harry, g_screen.floor);
    const auto [lo, hi] = drawn_map_floors(sheet);
    g_screen.floor_name = lo != hi ? drawn_map_floor_name(rules().style, g_screen.floor) : std::string();
    for (DrawnMapText& label : g_screen.drawing.labels) {
        label.text = sh::i18n::ui_text(label.text.c_str());
    }
    const DrawnMapStyle& style = rules().style;
    g_screen.min_scale = data.plan.min_scale.value_or(style.min_scale);
    g_screen.max_scale = std::max(g_screen.min_scale, data.plan.max_scale.value_or(style.max_scale));
    g_screen.page = drawn_map_fit(g_screen.drawing, style, g_screen.min_scale, g_screen.max_scale, kSheetW, kSheetH);
    if (g_screen.strokes != 0) {
        ov::overlay().textures().destroy(g_screen.strokes);
        g_screen.strokes = 0;
    }
    g_screen.strokes_w = g_screen.strokes_h = 0;
    SH_LOG_INFO(GAME, "[DRAWNMAP] %s floor %d: %zu strokes, %zu rooms, %zu doors", sheet.name.c_str(), g_screen.floor,
                g_screen.drawing.lines.size(), sheet.rooms.size(), sheet.doors.size());
}

}  // namespace

void drawn_map_open() {
    MapData* data = ready_map();
    if (data == nullptr) {
        return;
    }
    // He looks at the sheet where he stands, a step taken or not. The sheet opens on his floor.
    arrive(*data);
    g_screen.floor = g_tracker.level;
    compose(*data);
    g_screen.placed = false;
    g_screen.open = true;
}

bool drawn_map_has_floor(int step) {
    MapData* data = ready_map();
    if (!g_screen.open || data == nullptr) {
        return false;
    }
    const auto [lo, hi] = drawn_map_floors(drawn_map_sheet(sh::game::save_record().drawn_maps, data->plan.sheet));
    const int to = g_screen.floor + step;
    return step != 0 && to >= lo && to <= hi;
}

void drawn_map_turn(int step) {
    MapData* data = ready_map();
    if (!drawn_map_has_floor(step) || data == nullptr) {
        return;
    }
    g_screen.floor += step;
    compose(*data);
}

void drawn_map_close() {
    if (!g_screen.open && g_screen.strokes == 0) {
        return;
    }
    g_screen.open = false;
    g_screen.placed = false;
    g_screen.partner_arrows.clear();
    ov::TextureStore& textures = ov::overlay().textures();
    if (g_screen.strokes != 0) {
        textures.destroy(g_screen.strokes);
        g_screen.strokes = 0;
    }
    g_screen.drawing = {};
}

bool drawn_map_shown() { return g_screen.open; }

std::optional<PaperMapPoint> drawn_map_sheet_player() {
    if (!g_screen.open || !g_screen.drawing.harry) {
        return std::nullopt;
    }
    const DrawnMapPoint t = g_screen.page.to_pixel(g_screen.drawing.harry_at);
    PaperMapPoint p;
    p.x = static_cast<std::int16_t>(std::lround(t.x) - kSheetW / 2);
    p.z = static_cast<std::int16_t>(std::lround(t.z) - kSheetH / 2);
    p.heading = static_cast<std::int16_t>(std::lround(g_screen.drawing.harry_angle / kTwoPi * kQ12));
    return p;
}

std::optional<PaperMapPoint> drawn_map_sheet_point(std::int32_t x, std::int32_t z, std::int16_t heading) {
    MapData* data = ready_map();
    if (!g_screen.open || data == nullptr) {
        return std::nullopt;
    }
    const DrawnMapPose world{static_cast<float>(x) / kQ12, static_cast<float>(z) / kQ12,
                             static_cast<float>(heading) / kQ12 * kTwoPi};
    const std::optional<DrawnMapPose> on = drawn_map_sheet_pose(
        drawn_map_sheet(sh::game::save_record().drawn_maps, data->plan.sheet), context(*data), world, g_screen.floor);
    if (!on) {
        return std::nullopt;
    }
    const DrawnMapPoint t = g_screen.page.to_pixel({on->x, on->z});
    PaperMapPoint p;
    p.x = static_cast<std::int16_t>(std::lround(t.x) - kSheetW / 2);
    p.z = static_cast<std::int16_t>(std::lround(t.z) - kSheetH / 2);
    p.heading = static_cast<std::int16_t>(std::lround(on->heading / kTwoPi * kQ12));
    return p;
}

void drawn_map_place_partners(std::vector<PaperMapArrow> arrows) { g_screen.partner_arrows = std::move(arrows); }

void drawn_map_place(const PaperMapSheetPlace& place, const std::optional<PaperMapArrow>& arrow,
                     const std::array<float, 4>& screen) {
    g_screen.placed = true;
    g_screen.place = place;
    g_screen.arrow = arrow;
    g_screen.screen = screen;
}

void draw_drawn_map() {
    // Only under the map screen that placed it: its fades, zoom and pan move the sheet as they move a page.
    if (!g_screen.open || !g_screen.placed || gs::game_state() != gs::GameState::PaperMapScreen) {
        return;
    }
    ov::Overlay& overlay = ov::overlay();
    const ov::Frame& frame = overlay.frame();
    const std::array<float, 4>& r = g_screen.screen;
    if (!frame.valid() || r[1] <= r[0] || r[3] <= r[2]) {
        return;
    }
    const DrawnMapStyle& style = rules().style;
    // Draw coordinates of the map screen to picture pixels.
    const float sx = frame.picture.w / (r[1] - r[0]), sy = frame.picture.h / (r[3] - r[2]);
    const auto to_x = [&](float x) { return (x - r[0]) * sx; };
    const auto to_y = [&](float y) { return (y - r[2]) * sy; };
    // The sheet's texel (u, v) on the picture.
    const PaperMapSheetPlace& pl = g_screen.place;
    const auto tx = [&](float u) { return to_x(pl.x + u * pl.per_texel); };
    const auto ty = [&](float v) { return to_y(pl.y + v * 2.0f * pl.per_texel); };
    const ov::Rect paper{tx(0.0f), ty(0.0f), tx(kSheetW) - tx(0.0f), ty(kSheetH) - ty(0.0f)};
    // The screen fade darkens the page under it; the overlay lies over the fade, so it darkens itself.
    const float lit = std::clamp(static_cast<float>(sh::screens::screen_fade().visible_progress()) / kQ12, 0.0f, 1.0f);
    const ov::Color shade{lit, lit, lit, 1.0f};

    ov::TextureStore& textures = overlay.textures();
    if (g_screen.paper == 0 && !g_screen.paper_failed) {
        char path[1024];
        std::string file;
        if (ShMods_FindFile(style.paper.c_str(), path, sizeof(path)) != 0) {
            file = path;
        } else {
            file = std::string(ShGameData_Path()) + "/" + style.paper;
        }
        std::vector<std::uint8_t> bytes;
        if (std::FILE* f = std::fopen(file.c_str(), "rb")) {
            std::uint8_t chunk[65536];
            std::size_t n = 0;
            while ((n = std::fread(chunk, 1, sizeof(chunk), f)) > 0) {
                bytes.insert(bytes.end(), chunk, chunk + n);
            }
            std::fclose(f);
        }
        const Result<sh::png::Rgba8> image = sh::png::decode_rgba8(bytes);
        if (image) {
            g_screen.paper = textures.create(static_cast<std::int32_t>(image.value().width),
                                             static_cast<std::int32_t>(image.value().height), ov::Format::Rgba8,
                                             ov::Filter::Linear, image.value().pixels.data());
        }
        if (g_screen.paper == 0) {
            g_screen.paper_failed = true;
            SH_ERR("[DRAWNMAP] %s: %s", file.c_str(), image ? "the picture is too large" : image.error().c_str());
        }
    }
    if (g_screen.paper != 0) {
        overlay.quad(ov::Space::Picture, paper, shade, g_screen.paper);
    } else {
        overlay.rect(ov::Space::Picture, paper, {0.82f * lit, 0.80f * lit, 0.74f * lit, 1.0f});
    }

    // The strokes are painted once for the window, sharp enough for the map screen's zoom (twice the whole sheet).
    const float fit_w = kSheetW * frame.picture.w / (r[1] - r[0]);
    const int w = std::clamp(static_cast<int>(std::lround(fit_w * kZoomSharpness)), 16, kMaxPictureWidth);
    const int h = std::max(16, w * kSheetH / kSheetW);
    if (w != g_screen.strokes_w || h != g_screen.strokes_h) {
        g_screen.strokes_w = w;
        g_screen.strokes_h = h;
        g_screen.view = drawn_map_fit(g_screen.drawing, style, g_screen.min_scale, g_screen.max_scale, w, h);
        const std::vector<std::uint8_t> pixels = drawn_map_paint(g_screen.drawing, style, g_screen.view, w, h);
        if (g_screen.strokes == 0) {
            g_screen.strokes = textures.create(w, h, ov::Format::Rgba8, ov::Filter::Linear, pixels.data());
        } else {
            textures.update(g_screen.strokes, w, h, pixels.data());
        }
    }
    if (g_screen.strokes != 0) {
        overlay.quad(ov::Space::Picture, paper, shade, g_screen.strokes);
    }

    // The labels the map's file gives, in the same graphite, growing with the zoom.
    const ov::Color ink{style.text.r / 255.0f * lit, style.text.g / 255.0f * lit, style.text.b / 255.0f * lit,
                        style.text.a / 255.0f};
    const float k = paper.w / style.paper_size[0];
    sh::hud::OverlayText& text = sh::hud::overlay_text();
    for (const DrawnMapText& label : g_screen.drawing.labels) {
        const DrawnMapPoint p = g_screen.page.to_pixel(label.at);
        text.draw(label.text, style.label_size * k, tx(p.x), ty(p.z), ink, sh::hud::TextAlign::Centre);
    }
    // The floor shown, in the area's top left corner.
    if (!g_screen.floor_name.empty() && style.floor_label_size > 0.0f) {
        const float u = style.area[0] / style.paper_size[0] * kSheetW,
                    v = style.area[1] / style.paper_size[1] * kSheetH;
        text.draw(g_screen.floor_name, style.floor_label_size * k, tx(u), ty(v), ink, sh::hud::TextAlign::Left);
    }

    // The arrows: the other players' first, the player's own over them; a gouraud triangle and the closed line
    // around it each.
    const auto draw_arrow = [&](const PaperMapArrow& a) {
        const auto vertex = [&](const draw2d::Point& at, const draw2d::Rgb& c) {
            ov::Vertex v;
            v.x = to_x(at.x);
            v.y = to_y(at.y);
            v.rgba[0] = static_cast<std::uint8_t>(std::lround(c.r * lit));
            v.rgba[1] = static_cast<std::uint8_t>(std::lround(c.g * lit));
            v.rgba[2] = static_cast<std::uint8_t>(std::lround(c.b * lit));
            v.rgba[3] = 255;
            return v;
        };
        const ov::Vertex fill[3] = {vertex(a.fill.xy[0], a.fill.color[0]), vertex(a.fill.xy[1], a.fill.color[1]),
                                    vertex(a.fill.xy[2], a.fill.color[2])};
        overlay.list().triangles(ov::Space::Picture, fill, 0);
        const draw2d::Rgb& o = a.outline.color[0];
        const ov::Color outline{o.r / 255.0f * lit, o.g / 255.0f * lit, o.b / 255.0f * lit, 1.0f};
        for (int i = 0; i + 1 < a.outline.count; i++) {
            overlay.line(ov::Space::Picture, to_x(a.outline.xy[i].x), to_y(a.outline.xy[i].y),
                         to_x(a.outline.xy[i + 1].x), to_y(a.outline.xy[i + 1].y), std::max(1.0f, sx), outline);
        }
    };
    for (const PaperMapArrow& a : g_screen.partner_arrows) {
        draw_arrow(a);
    }
    if (g_screen.arrow) {
        draw_arrow(*g_screen.arrow);
    }
}

}  // namespace sh::screens
