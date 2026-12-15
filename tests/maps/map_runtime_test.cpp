/* The running map (engine/maps/map_runtime.h): map type names, the data kinds it takes from MapStore, the widths
 * values keep, the camera zone list up to its end marker, the rooms by position and the weather state. */
#include "engine/maps/map_runtime.h"
#include "engine/maps/weather_control.h"
#include "framework/sh_test.h"

#include <algorithm>

#include <string>
#include <vector>

namespace md = sh::convert::mapdata;
using sh::maps::MapRuntime;

SH_TEST(map_runtime_map_type_names) {
    SH_CHECK(MapRuntime::map_type_of("THR") == 0);
    SH_CHECK(MapRuntime::map_type_of("ER") == 9);
    SH_CHECK(MapRuntime::map_type_of("ER2") == 10);
    SH_CHECK(MapRuntime::map_type_of("XXX") == 15);
    SH_CHECK(MapRuntime::map_type_of("thr") == -1);
    SH_CHECK(MapRuntime::map_type_of("") == -1);
}

SH_TEST(map_runtime_loads_only_the_kinds_found) {
    md::MapData data;
    data.header.bgmIdx = -3;
    data.header.ambientAudioIdx = 200;
    data.header.field16 = 3;
    data.header.field17 = 2;
    data.spawns.charaGroupIds[1] = 7;
    data.spawns.slots[1][2].positionX = 4096;
    data.spawns.slots[1][2].positionZ = -8192;
    data.spawns.slots[1][2].charaId = 5;
    data.spawns.slots[1][2].rotationY = 200;
    data.spawns.slots[1][2].flags = -1;
    data.spawns.slots[1][2].gameDifficultyMin = 0x0F;  // 4-bit signed: -1
    data.cameras[0].flags = 0;
    data.cameras[1].flags = 1;  // end marker

    MapRuntime rt;
    rt.begin("map1_s02");
    rt.set_map_type(4);
    MapRuntime::Kinds spawns_only;
    spawns_only.spawns = true;
    rt.load_data(data, spawns_only);
    SH_CHECK(rt.name() == "map1_s02");
    SH_CHECK(rt.map_type() == 4);
    SH_CHECK(rt.music_track() == 0 && rt.light_mode() == 0);
    SH_CHECK(rt.group_chara(1) == 7);
    const sh::maps::SpawnPoint& p = rt.spawn(1, 2);
    SH_CHECK(p.x == 4096 && p.z == -8192 && p.chara == 5 && p.rotation_y == 200 && p.flags == -1);
    SH_CHECK(p.difficulty_min == -1);
    SH_CHECK(&rt.spawn(18) == &p);
    SH_CHECK(rt.camera_zones().empty());

    MapRuntime::Kinds header_cameras;
    header_cameras.header = header_cameras.cameras = true;
    rt.load_data(data, header_cameras);
    SH_CHECK(rt.music_track() == -3);
    SH_CHECK(rt.ambient_bank() == 200);
    SH_CHECK(rt.light_mode() == 3 && rt.weather() == 2);
    SH_CHECK(rt.camera_zones().size() == 1);

    rt.begin("map0_s00");
    SH_CHECK(rt.name() == "map0_s00" && rt.map_type() == 0 && rt.group_chara(1) == 0 && rt.spawn(18).x == 0);
    SH_CHECK(rt.camera_zones().empty());
}

SH_TEST(map_runtime_setters_keep_wide_values) {
    // Music tracks, ambient banks and characters are numbers past a byte (a mod's); the setters keep them whole.
    MapRuntime rt;
    rt.set_music_track(0x1FF);
    SH_CHECK(rt.music_track() == 0x1FF);
    rt.set_ambient_bank(-1);
    SH_CHECK(rt.ambient_bank() == -1);
    rt.set_group_chara(3, 0x181);
    SH_CHECK(rt.group_chara(3) == 0x181);
    rt.set_chara_update(300, sh::maps::CharaUpdate::Behaviour);
    SH_CHECK(rt.chara_update(300) == sh::maps::CharaUpdate::Behaviour);
    SH_CHECK(rt.chara_update(44) == sh::maps::CharaUpdate::None);
    rt.set_chara_update_as(300, 299);
    SH_CHECK(rt.chara_update_as(300) == 299 && rt.chara_update_as(301) == -1);
    rt.set_chara_effects(1000, true);
    SH_CHECK(rt.chara_effects(1000) && !rt.chara_effects(999));
}

SH_TEST(map_runtime_camera_zone_widths) {
    ShMapCamera r{};
    r.switchArea[0] = -480;
    r.switchArea[3] = 960;
    r.roadArea[1] = 16;
    r.flags = 0xF6;
    r.areaSizeType = 0xFE;  // 2 bits: 2
    r.roadType = 0x0D;      // 3 bits: 5
    r.moveYType = 0x0B;     // 3 bits: 3
    r.roadMaxY = -96;
    r.roadMinY = 96;
    r.watchOffsetY = 8;
    r.lensFlare = 0x13;      // 4 bits: 3
    r.cameraMoveType = 0x0E;  // 4 bits signed: -2
    r.fixAngleX = -64;
    r.fixAngleY = 127;
    const sh::camera::CameraRoad z = sh::maps::camera_zone_of(r);
    SH_CHECK(z.switch_area.min_x == -480 && z.switch_area.max_z == 960 && z.road_area.max_x == 16);
    SH_CHECK(z.flags == 0xF6);
    SH_CHECK(z.area_size == sh::camera::AreaSize::Wide);
    SH_CHECK(static_cast<int>(z.road_type) == 5);
    SH_CHECK(z.move_y_type == 3);
    SH_CHECK(z.road_max_y == -96 && z.road_min_y == 96 && z.watch_offset_y == 8);
    SH_CHECK(z.lens_flare == 3);
    SH_CHECK(static_cast<int>(z.camera_move) == -2);
    SH_CHECK(z.fix_angle_x == -64 && z.fix_angle_y == 127);

    r.cameraMoveType = 2;
    SH_CHECK(sh::maps::camera_zone_of(r).camera_move == sh::camera::CameraMove::FixedAngle);
}

SH_TEST(map_runtime_camera_list_ends_at_the_marker) {
    ShMapCamera list[4]{};
    list[0].flags = 0x80;
    list[1].flags = 0x02;
    list[2].flags = 0x81;  // end marker with other bits
    SH_CHECK(sh::maps::camera_zones_of(list, 4).size() == 2);
    SH_CHECK(sh::maps::camera_zones_of(list, 1).size() == 1);  // no marker inside the count: stops at the count
    list[0].flags = 1;
    SH_CHECK(sh::maps::camera_zones_of(list, 4).empty());
}

namespace {

// Disc tables by name and a hook rule that answers from x: x < 0 does not run, else x / 4096 - 1.
class TestRoomsHost final : public sh::maps::MapRoomsHost {
public:
    std::vector<std::uint8_t> rooms;
    std::vector<std::uint8_t> streets;
    std::string last_map;

    std::span<const std::uint8_t> table(const std::string& map, const std::string& name) override {
        last_map = map;
        if (name == "rooms") {
            return rooms;
        }
        if (name == "street_rooms") {
            return streets;
        }
        return {};
    }
    bool call_rule(const std::string& rule, std::int32_t x, std::int32_t, long long* out) override {
        if (rule != "zone_of" || x < 0) {
            return false;
        }
        *out = x / 4096 - 1;
        return true;
    }
};

}  // namespace

SH_TEST(map_runtime_rooms_grid_and_zones) {
    TestRoomsHost host;
    host.rooms = {1, 0, 3, 4};  // 2 x 2 grid, column by column
    host.streets = {9, 0, 7};
    MapRuntime rt;
    rt.begin("map0_s00");
    SH_CHECK(!rt.has_rooms() && rt.room_at(0, 0) == 0);

    const char* json = R"({"zones": {"rule": "zone_of", "table": "street_rooms"},
                           "grid": {"min_x": -80, "max_x": 0, "min_z": 0, "max_z": 80, "empty_room": 6}})";
    SH_CHECK(rt.load_rooms("maps/map0_s00/rooms.json", json, host));
    SH_CHECK(rt.has_rooms() && host.last_map == "map0_s00");
    // Zone cells: x = 4096 -> cell 0 -> 9; 3 * 4096 -> cell 2 -> 7; cell 1 holds 0 -> the grid (outside: 0).
    SH_CHECK(rt.room_at(4096, 0) == 9);
    SH_CHECK(rt.room_at(3 * 4096, 0) == 7);
    SH_CHECK(rt.room_at(2 * 4096, 0) == 0);
    SH_CHECK(rt.room_at(9 * 4096, 0) == 0);  // cell 8: beyond the table
    // The rule does not run: the grid. Column 0 holds 1, 0 (0 reads as the empty room 6), column 1 holds 3, 4.
    SH_CHECK(rt.room_at(-80 * 4096, 0) == 1);
    SH_CHECK(rt.room_at(-80 * 4096, 40 * 4096) == 6);
    SH_CHECK(rt.room_at(-1, 79 * 4096) == 4);
    SH_CHECK(rt.room_at(-1, 80 * 4096) == 0);

    // A rule without a table gives the room itself, cut to a byte.
    SH_CHECK(rt.load_rooms("r", R"({"zones": {"rule": "zone_of"}})", host));
    SH_CHECK(rt.room_at(258 * 4096, 0) == 1);

    // Areas come before the zones and the grid, the first that holds the point; max is exclusive.
    SH_CHECK(rt.load_rooms("r", R"({"zones": {"rule": "zone_of"}, "areas": [
                                     {"name": "a", "room": 37, "min_x": 0, "max_x": 2, "min_z": -10, "max_z": 0},
                                     {"name": "b", "room": 5, "min_x": 0, "max_x": 4, "min_z": -10, "max_z": 0}]})",
                           host));
    SH_CHECK(rt.room_at(4096, -4096) == 37);
    SH_CHECK(rt.room_at(2 * 4096, -4096) == 5);
    SH_CHECK(rt.room_at(3 * 4096, 0) == 2);  // outside every area: the rule
    SH_CHECK(!rt.load_rooms("r", R"({"areas": [{"room": 0, "min_x": 0, "max_x": 1, "min_z": 0, "max_z": 1}]})", host));
    SH_CHECK(!rt.load_rooms("r", R"({"areas": {}})", host));

    // Broken text or shapes: no rooms.
    SH_CHECK(!rt.load_rooms("r", "{", host) && !rt.has_rooms());
    SH_CHECK(!rt.load_rooms("r", R"({"grid": {"min_x": 0}})", host) && !rt.has_rooms());
    SH_CHECK(!rt.load_rooms("r", R"({"grid": {"min_x": 0, "max_x": 1, "min_z": 0, "max_z": 1, "empty_room": 300}})",
                            host));
    SH_CHECK(!rt.load_rooms("r", R"({"zones": {"rule": ""}})", host));
    SH_CHECK(rt.room_at(4096, 0) == 0);

    SH_CHECK(rt.load_rooms("r", "{}", host) && rt.has_rooms());
    rt.begin("map0_s01");  // a new map: no rooms until it loads its own
    SH_CHECK(!rt.has_rooms());
}

SH_TEST(map_runtime_weather_starts_clear_on_each_map) {
    MapRuntime rt;
    rt.begin("map0_s00");
    rt.weather_control().words().rain_flag = 1;
    rt.weather_control().words().snow_flag = 1;
    rt.set_wind(-5, 7);
    rt.snow_light() = sh::maps::WeatherLight{1, 2, 3, 4};
    SH_CHECK(rt.raining() && rt.snowing());
    SH_CHECK(rt.wind(0) == -5 && rt.wind(1) == 7 && rt.wind(5) == 7);
    rt.begin("map0_s01");
    SH_CHECK(!rt.raining() && !rt.snowing());
    SH_CHECK(rt.wind(0) == 0 && rt.wind(1) == 0);
    SH_CHECK(rt.snow_light().r == 0 && rt.rain_light().code == 0);
}

SH_TEST(map_runtime_variables_live_through_maps) {
    sh::maps::MapVariables vars;
    auto* a = static_cast<std::uint8_t*>(vars.block("fog", 4));
    SH_CHECK(a != nullptr && a[0] == 0 && a[sh::maps::MapVariables::kMinBlock - 1] == 0);
    a[3] = 7;
    SH_CHECK(vars.block("fog", 16) == a && a[3] == 7);
    SH_CHECK(vars.block("fog", sh::maps::MapVariables::kMinBlock + 1) == nullptr);
    auto* big = static_cast<std::uint8_t*>(vars.block("bones", 5000));
    SH_CHECK(big != nullptr && big != a && big[4999] == 0);
    SH_CHECK(vars.block("bones", 5000) == big && vars.count() == 2);
}

SH_TEST(map_runtime_mod_events_follow_the_maps_own) {
    md::MapData data;
    data.points.resize(3);
    data.events.resize(3);
    data.events[0].triggerType = 2;
    data.events[0].sysState = 10;
    data.events[0].eventParam = 1;
    data.events[1].triggerType = 3;
    data.events[2].triggerType = -1;  // the end of the list
    md::ModEvent at_point;
    at_point.id = "mod:gate";
    at_point.handler = "GateOpen";
    at_point.point_index = 1;
    at_point.record.triggerType = 3;
    at_point.record.activationType = 3;
    at_point.record.requiredItemId = 9;
    at_point.record.sysState = 10;
    md::ModEvent own;
    own.id = "mod:walk";
    own.own_point = true;
    own.point.positionX = 4096;
    own.point.positionZ = -8192;
    own.record.triggerType = 1;
    own.record.sysState = 10;
    data.mod_events = {at_point, own};

    MapRuntime rt;
    rt.begin("map5_s00");
    rt.set_event_handler(1, true);
    rt.set_event_handler(sh::maps::kEventScriptSlots - 1, true);  // a mod's slot of handlers.json
    MapRuntime::Kinds kinds;
    kinds.points = kinds.events = true;
    rt.load_data(data, kinds);

    const sh::maps::MapEventRecord* ev = rt.events();
    SH_CHECK(ev[0].trigger_type() == 2 && ev[1].trigger_type() == 3);
    SH_CHECK(ev[2].trigger_type() == 3 && ev[2].point == 1 && ev[2].required_item == 9);
    SH_CHECK(ev[3].trigger_type() == 1 && ev[3].point == 3);
    SH_CHECK(ev[4].trigger_type() == -1);
    SH_CHECK(rt.points()[3].x == 4096 && rt.points()[3].z == -8192);
    SH_CHECK(rt.mod_events().size() == 2);
    const int gate_slot = sh::maps::kEventScriptSlots - 2;
    SH_CHECK(rt.mod_events()[0].index == 2 && rt.mod_events()[0].slot == gate_slot);
    SH_CHECK(((ev[2].action >> 5) & 0xFF) == static_cast<std::uint32_t>(gate_slot));
    SH_CHECK(rt.mod_events()[1].index == 3 && rt.mod_events()[1].slot == gate_slot - 1);
    SH_CHECK(rt.event_handler(gate_slot));       // it names a function
    SH_CHECK(!rt.event_handler(gate_slot - 1));  // the hook map.event only
    SH_CHECK(rt.mod_event_at_slot(gate_slot) == &rt.mod_events()[0]);
    SH_CHECK(rt.mod_event_at_slot(1) == nullptr);
    SH_CHECK(rt.event_name(0) == "event_0");
    SH_CHECK(rt.event_name(2) == "mod:gate" && rt.event_name(3) == "mod:walk");
    SH_CHECK(rt.event_name(-1).empty());

    // A new map forgets them.
    rt.begin("map5_s01");
    SH_CHECK(rt.mod_events().empty());
}

namespace {

std::vector<std::string> g_set_flags;
std::string g_story;

bool test_flag(const char* name) {
    return std::find(g_set_flags.begin(), g_set_flags.end(), name) != g_set_flags.end();
}
const char* test_story() { return g_story.c_str(); }

// Engages nowhere: the zone selection skips a zone that asks for an enemy near and for none at once.
bool off(const sh::camera::CameraRoad& road) {
    constexpr std::uint8_t both = sh::camera::road_flags::use_without_enemy | sh::camera::road_flags::use_with_enemy;
    return (road.flags & both) == both;
}

}  // namespace

SH_TEST(map_runtime_mod_cameras_follow_the_story_and_the_flags) {
    MapRuntime::set_story_probe({test_flag, test_story});
    g_set_flags.clear();
    g_story.clear();

    md::MapData data;
    for (int i = 0; i < 3; ++i) {
        data.cameras[static_cast<std::size_t>(i)].switchArea[1] = static_cast<std::int16_t>(16 * (i + 1));
        data.cameras[static_cast<std::size_t>(i)].roadMaxY = static_cast<std::int8_t>(10 + i);
    }
    data.cameras[3].flags = 1;  // the end of the list

    md::ModCamera fixed;  // her yard camera, a zone of its own
    fixed.id = "mod:yard";
    fixed.kind = md::ModCamera::Kind::Fixed;
    fixed.when.any_story = false;
    fixed.when.story = "mod:main";
    fixed.record.switchArea[1] = 80;
    fixed.record.roadType = 2;
    fixed.given = md::ModCamera::kSwitchArea | md::ModCamera::kRoadType;
    fixed.position[1] = -8192;
    fixed.projection = 300;
    md::ModCamera replace;  // zone 1 with another height while a flag is set
    replace.id = "mod:low";
    replace.replaces = 1;
    replace.when.required_flags = {"mod:night"};
    replace.record.roadMaxY = -5;
    replace.given = md::ModCamera::kRoadMaxY;
    md::ModCamera gone;  // zone 2 off in the game's own story unless a flag forbids
    gone.id = "mod:off";
    gone.kind = md::ModCamera::Kind::Off;
    gone.replaces = 2;
    gone.when.any_story = false;
    gone.when.forbidden_flags = {"mod:keep"};
    data.mod_cameras = {fixed, replace, gone};

    MapRuntime rt;
    rt.begin("map5_s01");
    MapRuntime::Kinds kinds;
    kinds.cameras = true;
    rt.load_data(data, kinds);
    SH_CHECK(rt.camera_zones().size() == 3 && rt.mod_cameras().size() == 3);
    SH_CHECK(rt.mod_cameras()[0].index == 3 && rt.mod_cameras()[2].index == 5);

    // The game's own story, no flags: the map's zones 0 and 1 as they are, zone 2 off, her camera nowhere.
    std::vector<sh::camera::CameraRoad> zones;
    rt.camera_zones_in_force(zones);
    SH_CHECK(zones.size() == 6);
    SH_CHECK(!off(zones[0]) && zones[0].road_max_y == 10);
    SH_CHECK(!off(zones[1]) && zones[1].road_max_y == 11 && zones[1].switch_area.max_x == 32);
    SH_CHECK(off(zones[2]));
    SH_CHECK(off(zones[3]) && off(zones[4]) && off(zones[5]));
    SH_CHECK(rt.mod_camera_at(2) == &rt.mod_cameras()[2] && rt.mod_camera_at(1) == nullptr);

    // A flag a script sets switches at once: zone 2 is back, zone 1 takes the mod's height and keeps its box.
    g_set_flags = {"mod:keep", "mod:night"};
    rt.camera_zones_in_force(zones);
    SH_CHECK(!off(zones[2]) && zones[2].road_max_y == 12);
    SH_CHECK(!off(zones[1]) && zones[1].road_max_y == -5 && zones[1].switch_area.max_x == 32);
    SH_CHECK(rt.mod_camera_at(1) == &rt.mod_cameras()[1] && rt.mod_camera_at(2) == nullptr);

    // Her story: the fixed camera is a zone at its own place.
    g_story = "mod:main";
    rt.camera_zones_in_force(zones);
    SH_CHECK(!off(zones[3]) && zones[3].fixed.enabled && zones[3].fixed.position.y == -8192);
    SH_CHECK(zones[3].fixed.projection == 300 && zones[3].road_type == sh::camera::RoadType::Event);
    SH_CHECK(zones[3].switch_area.max_x == 80 && zones[3].road_area.max_x == 80);
    SH_CHECK(rt.mod_camera_at(3) == &rt.mod_cameras()[0]);

    // The script's switch, and a zone of a script's own.
    SH_CHECK(rt.enable_mod_camera("mod:yard", false) && !rt.enable_mod_camera("mod:none", false));
    rt.camera_zones_in_force(zones);
    SH_CHECK(off(zones[3]));
    md::ModCamera held = fixed;
    held.id = "mod:hold";
    held.when = {};
    SH_CHECK(rt.add_mod_camera(held, true));
    SH_CHECK(!rt.add_mod_camera(fixed, true));  // the data's own id
    rt.camera_zones_in_force(zones);
    SH_CHECK(zones.size() == 7 && !off(zones[6]));
    SH_CHECK(rt.remove_mod_camera("mod:hold"));
    rt.camera_zones_in_force(zones);
    SH_CHECK(zones.size() == 7 && off(zones[6]));  // its place stays: the camera's references keep their meaning
    SH_CHECK(rt.add_mod_camera(held, true) && rt.mod_cameras().size() == 4);
    md::ModCamera bad = replace;
    bad.id = "mod:bad";
    bad.replaces = 7;
    SH_CHECK(!rt.add_mod_camera(bad, false));

    // The map editor's unsaved zones: those of its mod become the given ones, each at the place its id had.
    md::ModCamera moved = fixed;
    moved.record.switchArea[1] = 96;
    md::ModCamera fresh = held;
    fresh.id = "mod:new";
    const std::size_t before = rt.mod_cameras().size();
    rt.tool_set_mod_cameras("mod:", {moved, fresh});
    SH_CHECK(rt.mod_cameras().size() == before + 1 && rt.mod_cameras()[0].index == 3);
    SH_CHECK(!rt.mod_cameras()[0].removed && rt.mod_cameras()[1].removed && rt.mod_cameras()[2].removed);
    SH_CHECK(rt.mod_cameras().back().id == "mod:new" && rt.mod_cameras().back().index == 3 + static_cast<int>(before));
    SH_CHECK(rt.enable_mod_camera("mod:yard", true));
    rt.camera_zones_in_force(zones);
    SH_CHECK(zones.size() == 3 + before + 1 && !off(zones[3]) && zones[3].switch_area.max_x == 96);
    SH_CHECK(!off(zones.back()) && off(zones[6]));
    // The map's zone the mod replaced is the map's again once the document has no such entry.
    SH_CHECK(!off(zones[1]) && zones[1].road_max_y == 11 && !off(zones[2]));
    rt.tool_set_mod_cameras("other:", {});
    SH_CHECK(!rt.mod_cameras()[0].removed);

    // Without mod zones the list is the map's own.
    rt.begin("map5_s00");
    data.mod_cameras.clear();
    rt.load_data(data, kinds);
    rt.camera_zones_in_force(zones);
    SH_CHECK(zones.size() == 3 && rt.mod_cameras().empty());
    MapRuntime::set_story_probe({});
}

SH_TEST(map_runtime_conditions_without_a_probe) {
    MapRuntime::set_story_probe({});
    md::StoryCondition when;
    SH_CHECK(MapRuntime::condition_holds(when));
    when.forbidden_flags = {"a"};
    SH_CHECK(MapRuntime::condition_holds(when));
    when.required_flags = {"b"};
    SH_CHECK(!MapRuntime::condition_holds(when));
    md::StoryCondition main_only;
    main_only.any_story = false;
    SH_CHECK(MapRuntime::condition_holds(main_only));
    main_only.story = "mod:main";
    SH_CHECK(!MapRuntime::condition_holds(main_only));
}

// What a tool that shows the map as one story has it (the editor's story choice) makes of a condition: the story is
// the tool's, the flags are the running game's.
SH_TEST(map_runtime_condition_view_for_a_story_shown) {
    using View = MapRuntime::StoryView;
    MapRuntime::set_story_probe({test_flag, test_story});
    g_set_flags = {"mod:night"};
    g_story = "mod:main";  // the running game; the view below does not ask it

    md::StoryCondition always;
    SH_CHECK(MapRuntime::condition_view(always, "") == View::On);
    SH_CHECK(MapRuntime::condition_view(always, "other:main") == View::On);

    md::StoryCondition hers;
    hers.any_story = false;
    hers.story = "mod:main";
    SH_CHECK(MapRuntime::condition_view(hers, "mod:main") == View::On);
    SH_CHECK(MapRuntime::condition_view(hers, "") == View::OtherStory);
    SH_CHECK(MapRuntime::condition_view(hers, "other:main") == View::OtherStory);

    md::StoryCondition games_own;
    games_own.any_story = false;
    SH_CHECK(MapRuntime::condition_view(games_own, "") == View::On);
    SH_CHECK(MapRuntime::condition_view(games_own, "mod:main") == View::OtherStory);

    // Of the story shown, shut by a flag of the running game.
    hers.required_flags = {"mod:night"};
    SH_CHECK(MapRuntime::condition_view(hers, "mod:main") == View::On);
    hers.forbidden_flags = {"mod:night"};
    SH_CHECK(MapRuntime::condition_view(hers, "mod:main") == View::Off);
    SH_CHECK(MapRuntime::condition_view(hers, "") == View::OtherStory);
    always.required_flags = {"mod:day"};
    SH_CHECK(MapRuntime::condition_view(always, "") == View::Off);
    MapRuntime::set_story_probe({});
}
