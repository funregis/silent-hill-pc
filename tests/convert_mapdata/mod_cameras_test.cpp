/* The camera zones and blood pools a mod gives a map (maps/<map>/mod_cameras.json, blood_pools.json;
 * formats/convert/mapdata/mapdata.h read_mod_cameras, read_blood_pools): the keys become the record's fields, the
 * conditions are kept by name, a broken entry names its field. */
#include "formats/convert/mapdata/mapdata.h"
#include "framework/sh_test.h"

#include <string>
#include <vector>

namespace {

namespace md = sh::convert::mapdata;

md::ModCamera camera(const std::string& entry, std::string* error = nullptr) {
    std::vector<std::string> warnings;
    const auto read = md::read_mod_cameras("{\"cameras\": [" + entry + "]}", warnings);
    if (error != nullptr) {
        *error = read ? std::string() : read.error();
    }
    return read && read.value().size() == 1 ? read.value()[0] : md::ModCamera{};
}

bool camera_refused(const std::string& entry, const std::string& part) {
    std::string error;
    camera(entry, &error);
    return error.find(part) != std::string::npos;
}

bool pool_refused(const std::string& entry, const std::string& part) {
    std::vector<std::string> warnings;
    const auto read = md::read_blood_pools("{\"pools\": [" + entry + "]}", warnings);
    return !read && read.error().find(part) != std::string::npos;
}

}  // namespace

SH_TEST(mod_cameras_fixed_camera_of_a_story) {
    std::string error;
    const md::ModCamera c = camera(R"({"id": "mod:yard", "kind": "fixed", "story": "mod:main",
        "required_flags": ["mod:seen", "M5S01_PickupMap"], "forbidden_flags": "mod:done",
        "switch_area": [-61.5, -55, 9.5, 14.75], "position": [-56.5, -4.4, 14], "look_at": [-61, -0.5, 13.75],
        "follow": 0.75, "projection": 288, "cut": true})",
                                   &error);
    SH_CHECK(error.empty());
    SH_CHECK(c.id == "mod:yard" && c.kind == md::ModCamera::Kind::Fixed && c.replaces == -1 && c.enabled);
    SH_CHECK(!c.when.any_story && c.when.story == "mod:main");
    SH_CHECK(c.when.required_flags == std::vector<std::string>({"mod:seen", "M5S01_PickupMap"}));
    SH_CHECK(c.when.forbidden_flags == std::vector<std::string>({"mod:done"}));
    SH_CHECK(c.record.switchArea[0] == -984 && c.record.switchArea[1] == -880 && c.record.switchArea[2] == 152 &&
             c.record.switchArea[3] == 236);
    // Q12, truncated towards zero like the game's constants.
    SH_CHECK(c.position[0] == -231424 && c.position[1] == -18022 && c.position[2] == 57344);
    SH_CHECK(c.has_look_at && c.look_at[0] == -249856 && c.look_at[1] == -2048 && c.look_at[2] == 56320);
    SH_CHECK(c.follow == 3072 && c.projection == 288);
    // A cut is the zone's warp in and out; a camera of its own goes before the map's zones (an event zone).
    SH_CHECK(c.record.flags == 6 && c.record.roadType == 2);
}

SH_TEST(mod_cameras_defaults_and_the_games_own_story) {
    const md::ModCamera fixed = camera(R"({"id": "m:a", "kind": "fixed", "story": "silenthill:main",
        "switch_area": [0, 1, 0, 1], "position": [0, -3, 0]})");
    SH_CHECK(!fixed.when.any_story && fixed.when.story.empty());
    SH_CHECK(!fixed.has_look_at && fixed.follow == 4096 && fixed.projection == 0 && fixed.record.flags == 0);
    SH_CHECK(fixed.record.watchOffsetY == -16);

    const md::ModCamera zone = camera(R"({"id": "m:b", "kind": "zone", "switch_area": [0, 2, 0, 2]})");
    SH_CHECK(zone.when.unconditional());
    // The road is the switch box, the heights the game's usual 6 m either way.
    SH_CHECK(zone.record.roadArea[1] == 32 && zone.record.roadMaxY == 96 && zone.record.roadMinY == -96);
    SH_CHECK(zone.given == ~0u);
}

SH_TEST(mod_cameras_replacing_a_zone_keeps_what_it_does_not_name) {
    const md::ModCamera c = camera(R"({"id": "m:c", "kind": "zone", "replaces": 5, "camera_move": 1,
        "road_max_y": -1.5, "enabled": false})");
    SH_CHECK(c.replaces == 5 && !c.enabled);
    SH_CHECK(c.given == (md::ModCamera::kCameraMove | md::ModCamera::kRoadMaxY));
    SH_CHECK(c.record.cameraMoveType == 1 && c.record.roadMaxY == -24);

    const md::ModCamera off = camera(R"({"id": "m:d", "kind": "off", "replaces": 3, "story": "m:main"})");
    SH_CHECK(off.kind == md::ModCamera::Kind::Off && off.replaces == 3 && off.when.story == "m:main");
}

SH_TEST(mod_cameras_refused_entries) {
    SH_CHECK(camera_refused(R"({"kind": "zone", "switch_area": [0, 1, 0, 1]})", "missing \"id\""));
    SH_CHECK(camera_refused(R"({"id": "m:a", "kind": "orbit", "switch_area": [0, 1, 0, 1]})", "cameras[0].kind"));
    SH_CHECK(camera_refused(R"({"id": "m:a", "kind": "zone"})", "missing \"switch_area\""));
    SH_CHECK(camera_refused(R"({"id": "m:a", "kind": "off"})", "\"replaces\""));
    SH_CHECK(camera_refused(R"({"id": "m:a", "kind": "fixed", "switch_area": [0, 1, 0, 1]})", "missing \"position\""));
    SH_CHECK(camera_refused(R"({"id": "m:a", "kind": "fixed", "switch_area": [0, 1, 0, 1], "position": [0, 0, 0],
        "follow": 0.5})",
                            "cameras[0].follow"));
    SH_CHECK(camera_refused(R"({"id": "m:a", "kind": "fixed", "switch_area": [0, 1, 0, 1], "position": [0, 0, 0],
        "road_area": [0, 1, 0, 1]})",
                            "cameras[0].road_area: unknown key"));
    SH_CHECK(camera_refused(R"({"id": "m:a", "kind": "zone", "switch_area": [0, 1, 0, 1], "story": "main"})",
                            "cameras[0].story"));
    SH_CHECK(camera_refused(R"({"id": "m:a", "kind": "zone", "switch_area": [0, 1, 0, 1], "flags": 7})",
                            "cameras[0].flags"));
    SH_CHECK(camera_refused(R"({"id": "m:a", "kind": "zone", "replaces": 4000})", "cameras[0].replaces"));
    SH_CHECK(camera_refused(R"({"id": "m:a", "kind": "zone", "switch_area": [0, 1, 0, 1]},
        {"id": "m:a", "kind": "zone", "switch_area": [0, 1, 0, 1]})",
                            "a second entry"));
}

SH_TEST(mod_cameras_one_entry_as_a_script_gives_it) {
    std::vector<std::string> warnings;
    const auto read = md::read_mod_camera(
        R"({"id": "m:hold", "kind": "fixed", "switch_area": [-2, 2, -2, 2], "position": [0, -2.5, 3]})", warnings);
    SH_CHECK(read && read.value().id == "m:hold" && read.value().position[1] == -10240);
    SH_CHECK(!md::read_mod_camera(R"({"id": "m:hold", "kind": "fixed"})", warnings));
}

SH_TEST(blood_pools_entries) {
    std::vector<std::string> warnings;
    const auto read = md::read_blood_pools(R"({"pools": [
        {"id": "m:p1", "x": -59.5, "z": 12.25, "radius": 0.5, "rotation": 90, "shape": 3, "blood": "Groaner",
         "story": "m:main", "required_flags": ["m:night"]},
        {"id": "m:p2", "x": 1, "z": 2, "radius": 0.25}]})",
                                           warnings);
    SH_CHECK(read && read.value().size() == 2);
    const md::GroundPool& p = read.value()[0];
    SH_CHECK(p.x == -243712 && p.z == 50176 && p.radius == 2048 && p.rotation == 1024 && p.shape == 3);
    SH_CHECK(p.blood == "Groaner" && p.when.story == "m:main" && p.when.required_flags.size() == 1);
    const md::GroundPool& q = read.value()[1];
    SH_CHECK(q.rotation == 0 && q.shape == 0 && q.blood.empty() && q.when.unconditional());

    SH_CHECK(pool_refused(R"({"x": 0, "z": 0, "radius": 1})", "missing \"id\""));
    SH_CHECK(pool_refused(R"({"id": "m:p", "x": 0, "z": 0})", "missing \"radius\""));
    SH_CHECK(pool_refused(R"({"id": "m:p", "x": 0, "z": 0, "radius": 9})", "pools[0].radius"));
    SH_CHECK(pool_refused(R"({"id": "m:p", "x": 0, "z": 0, "radius": 1, "shape": 4})", "pools[0].shape"));
    SH_CHECK(pool_refused(R"({"id": "m:p", "x": 0, "z": 0, "radius": 1, "y": 0})", "pools[0].y: unknown key"));
}

SH_TEST(hidden_pieces_entries) {
    std::vector<std::string> warnings;
    const auto read = md::read_hidden_pieces(
        R"({"pieces": [{"id": "m:lawn", "piece": "THR0205/GRASS_N#2", "description": "the lawn"}]})", warnings);
    SH_CHECK(read && read.value().size() == 1 && read.value()[0].piece == "THR0205/GRASS_N#2");
    SH_CHECK(!md::read_hidden_pieces(R"({"pieces": [{"id": "m:lawn", "piece": "GRASS_N"}]})", warnings));
    SH_CHECK(!md::read_hidden_pieces(R"({"pieces": [{"id": "m:lawn", "piece": "THR0205/GRASS_N#x"}]})", warnings));
    SH_CHECK(!md::read_hidden_pieces(R"({"pieces": [{"piece": "THR0205/GRASS_N#0"}]})", warnings));
}
