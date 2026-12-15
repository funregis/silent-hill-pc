// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The map editor's document (engine/devtools/map_edit_doc.h): a mod's map files read as the editor's things, edited,
// stepped back and written again with every key the editor does not know; the backups a save leaves; the index of
// an area file's placed models; the automation server's answers (engine/devtools/mcp_server.h).

#include "engine/devtools/map_edit_doc.h"

#include "engine/devtools/area_instances.h"
#include "engine/devtools/mcp_server.h"
#include "formats/common/json.h"
#include "framework/sh_test.h"

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace {

namespace me = sh::devtools::mapedit;
namespace mcp = sh::devtools::mcp;
namespace fs = std::filesystem;

bool contains(const std::string& s, std::string_view part) { return s.find(part) != std::string::npos; }
bool near(double a, double b) { return std::fabs(a - b) < 1e-6; }

std::string read(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void write(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
}

const char* kObjects = R"json({
  "format": "sh-map-world-objects",
  "version": 2,
  "description": "the author's note",
  "objects": [
    {"name": "SteelPipe", "flags_clear": ["M2S00_PickupSteelPipe", "mymod:story"]},
    {"name": "Wall_1", "model": "MYM~1", "_note": "kept", "map_model": {"map": "map2_s00", "model": "GAKU02_N", "cell": "THR0205"},
     "position": [10.0, 0, -20.5], "rotation": [0, 90, 0], "zones": [{"x": 0, "z": -1}], "flags_set": ["mymod:story"]},
    {"name": "Bike", "model": "MYBIKE", "item_model": {"file": "mymod/bike.glb", "scale": 1.0},
     "position": [1, -0.5, 2], "rotation": [0, 0, 90],
     "collision": [{"description": "the wheel", "offset": [0.3, 0, 0], "radius": 0.4, "height": 0.5}]}
  ]
})json";

const char* kCollision = R"json({
 "description": "floors and walls",
 "solids": [
  {"id": "mymod:hall", "floor": [0, 0, 4, 6], "y": 0.0, "ground": 8},
  {"id": "mymod:hall_walls", "wall": [[0, 0], [4, 0], [4, 6]], "top": -2.5},
  {"id": "mymod:tree_1", "glow": [2, -1.5, 3], "kind": 0}
 ]
})json";

struct Scratch {
    fs::path root;
    explicit Scratch(const char* name) : root(fs::temp_directory_path() / "sh_map_edit_test" / name) {
        fs::remove_all(root);
        write(root / "maps/map2_s00/world_objects.json", kObjects);
        write(root / "maps/map2_s00/mod_collision.json", kCollision);
        write(root / "maps/map2_s00/rooms.json",
              R"({"areas": [{"name": "mymod:hall", "room": 37, "min_x": 0, "max_x": 4, "min_z": 0, "max_z": 6}]})");
        write(root / "maps/map2_s00/mod_cameras.json",
              R"({"cameras": [{"id": "mymod:yard", "kind": "fixed", "story": "mymod:main",
                 "switch_area": [0, 4, 0, 6], "position": [2, -4, 1], "look_at": [2, -1, 5]}]})");
    }
    ~Scratch() { fs::remove_all(root); }
};

SH_TEST(map_edit_doc_reads_a_mods_things) {
    Scratch scratch("read");
    me::Document doc;
    SH_CHECK(doc.open(scratch.root, "mymod", "map2_s00"));
    SH_CHECK(doc.items().size() == 7);
    // A record that only patches an object of the game is not a thing of the editor, and is kept.
    SH_CHECK(doc.patches().size() == 1 && doc.patches()[0] == "SteelPipe");
    const me::Item* wall = doc.find("model:Wall_1");
    SH_CHECK(wall != nullptr && wall->source.map == "map2_s00" && wall->source.cell == "THR0205");
    SH_CHECK(near(wall->position[2], -20.5) && near(wall->rotation[1], 90));
    const me::Item* bike = doc.find("model:Bike");
    SH_CHECK(bike != nullptr && bike->source.file == "mymod/bike.glb");
    const me::Item* floor = doc.find("floor:mymod:hall");
    SH_CHECK(floor != nullptr && floor->points.size() == 2 && near(floor->position[0], 2) && floor->number == 8);
    SH_CHECK(doc.find("wall:mymod:hall_walls")->points.size() == 3);
    SH_CHECK(doc.find("foliage:mymod:tree_1") != nullptr);
    const me::Item* camera = doc.find("camera:mymod:yard");
    SH_CHECK(camera != nullptr && camera->has_place && camera->detail == "fixed" && camera->look_at.has_value());
    SH_CHECK(doc.find("room:mymod:hall")->number == 37);
    SH_CHECK(!doc.dirty());
}

SH_TEST(map_edit_doc_transforms) {
    Scratch scratch("transforms");
    me::Document doc;
    SH_CHECK(doc.open(scratch.root, "mymod", "map2_s00"));
    SH_CHECK(doc.translate("model:Wall_1", {1, -0.25, 2}));
    SH_CHECK(near(doc.find("model:Wall_1")->position[0], 11) && near(doc.find("model:Wall_1")->position[1], -0.25));
    SH_CHECK(doc.set_position("model:Wall_1", {0, 0, 4}));
    // A quarter turn about the origin as a world object's y rotation turns: (0, 4) goes to (4, 0).
    SH_CHECK(doc.rotate_y("model:Wall_1", 0, 0, 90));
    const me::Item* wall = doc.find("model:Wall_1");
    SH_CHECK(near(wall->position[0], 4) && near(wall->position[2], 0) && near(wall->rotation[1], 180));
    // A floor moves with its height, a wall with its top, a camera with what it looks at.
    SH_CHECK(doc.translate("floor:mymod:hall", {10, -1, 0}));
    SH_CHECK(near(doc.find("floor:mymod:hall")->points[1][0], 14) && near(doc.find("floor:mymod:hall")->y, -1));
    SH_CHECK(doc.translate("wall:mymod:hall_walls", {0, 0.5, 1}));
    SH_CHECK(near(doc.find("wall:mymod:hall_walls")->top, -2) &&
             near(doc.find("wall:mymod:hall_walls")->points[2][1], 7));
    SH_CHECK(doc.translate("camera:mymod:yard", {1, 0, 0}));
    SH_CHECK(near((*doc.find("camera:mymod:yard")->look_at)[0], 3) &&
             near(doc.find("camera:mymod:yard")->points[0][0], 1));
    // Points of a wall.
    SH_CHECK(doc.set_point("wall:mymod:hall_walls", 1, {5, 1}));
    SH_CHECK(doc.insert_point("wall:mymod:hall_walls", 0, {2, 0.5}));
    SH_CHECK(doc.find("wall:mymod:hall_walls")->points.size() == 4 &&
             near(doc.find("wall:mymod:hall_walls")->points[2][0], 5));
    SH_CHECK(doc.remove_point("wall:mymod:hall_walls", 1));
    SH_CHECK(!doc.remove_point("floor:mymod:hall", 0));
    // A floor's corners stay in order when one is dragged past the other.
    SH_CHECK(doc.set_point("floor:mymod:hall", 0, {20, 9}));
    SH_CHECK(near(doc.find("floor:mymod:hall")->points[0][0], 14) &&
             near(doc.find("floor:mymod:hall")->points[1][0], 20));
    SH_CHECK(doc.scale("room:mymod:hall", 2, {0, 0}));
    SH_CHECK(near(doc.find("room:mymod:hall")->points[1][1], 12));
    SH_CHECK(doc.set_number("room:mymod:hall", "room", 12) && doc.find("room:mymod:hall")->number == 12);
    SH_CHECK(!doc.set_number("room:mymod:hall", "name", 1));
    SH_CHECK(!doc.translate("model:Nobody", {1, 0, 0}));
}

// A mirrored model of a map made an editable mesh of the mod keeps where the author put it, and so does everything
// else that was moved before: through the step, its undo, a save and a reopen.
SH_TEST(map_edit_doc_editable_copy_keeps_the_placement) {
    Scratch scratch("editable");
    me::Document doc;
    SH_CHECK(doc.open(scratch.root, "mymod", "map2_s00"));
    SH_CHECK(doc.mirror_x("model:Wall_1", 10));
    SH_CHECK(doc.set_position("model:Wall_1", {31.25, -1.5, 7.75}));
    SH_CHECK(doc.set_rotation("model:Wall_1", {0, -102.2082, 0}));
    SH_CHECK(doc.translate("model:Bike", {3, 0, -4}));
    SH_CHECK(doc.translate("floor:mymod:hall", {1, 0, 1}));
    const auto stands = [&doc] {
        const me::Item* wall = doc.find("model:Wall_1");
        const me::Item* bike = doc.find("model:Bike");
        const me::Item* hall = doc.find("floor:mymod:hall");
        return wall != nullptr && bike != nullptr && hall != nullptr && near(wall->position[0], 31.25) &&
               near(wall->position[1], -1.5) && near(wall->position[2], 7.75) && near(wall->rotation[1], -102.2082) &&
               near(bike->position[0], 4) && near(bike->position[2], -2) && near(hall->points[0][0], 1);
    };
    SH_CHECK(stands() && doc.find("model:Wall_1")->source.mirror);
    SH_CHECK(doc.set_model_file("model:Wall_1", "mymod/gaku02_n.glb"));
    const me::Item* editable = doc.find("model:Wall_1");
    SH_CHECK(stands() && editable->source.file == "mymod/gaku02_n.glb" && !editable->source.mirror &&
             editable->source.map.empty());
    SH_CHECK(doc.undo() == "editable copy");
    SH_CHECK(stands() && doc.find("model:Wall_1")->source.mirror && doc.find("model:Wall_1")->source.file.empty());
    SH_CHECK(doc.redo() == "editable copy");
    SH_CHECK(stands());
    SH_CHECK(doc.save());
    me::Document again;
    SH_CHECK(again.open(scratch.root, "mymod", "map2_s00"));
    const me::Item* wall = again.find("model:Wall_1");
    SH_CHECK(wall != nullptr && near(wall->position[0], 31.25) && near(wall->position[2], 7.75) &&
             near(wall->rotation[1], -102.2082) && wall->source.file == "mymod/gaku02_n.glb");
    SH_CHECK(near(again.find("model:Bike")->position[0], 4) && near(again.find("floor:mymod:hall")->points[0][0], 1));
}

// A mirror across x or z: the model's key, place and turn, the collision's points, a camera's place; done twice it
// is what it was, number for number.
SH_TEST(map_edit_doc_mirror_across_x_and_z_twice_is_the_start) {
    Scratch scratch("mirror2");
    me::Document doc;
    SH_CHECK(doc.open(scratch.root, "mymod", "map2_s00"));
    SH_CHECK(doc.set_rotation("model:Wall_1", {0, -102.5, 0}));
    const std::vector<std::string> keys = {"model:Wall_1", "floor:mymod:hall", "wall:mymod:hall_walls",
                                           "foliage:mymod:tree_1"};
    const auto state = [&doc, &keys] {
        std::string out;
        for (const std::string& key : keys) {
            const me::Item* it = doc.find(key);
            if (it == nullptr) return std::string("missing ") + key;
            char line[256];
            std::snprintf(line, sizeof(line), "%s %.6f %.6f %.6f | %.6f %.6f %.6f | %d %s;", key.c_str(),
                          it->position[0], it->position[1], it->position[2], it->rotation[0], it->rotation[1],
                          it->rotation[2], it->source.mirror ? 1 : 0, it->model_name.c_str());
            out += line;
            for (const me::Point& p : it->points) {
                std::snprintf(line, sizeof(line), " %.6f,%.6f", p[0], p[1]);
                out += line;
            }
        }
        return out;
    };
    const std::string start = state();
    for (const int axis : {0, 2}) {
        for (const std::string& key : keys) SH_CHECK(doc.mirror(key, axis, 3.0));
        const me::Item* wall = doc.find("model:Wall_1");
        SH_CHECK(wall->source.mirror && state() != start);
        if (axis == 0) SH_CHECK(near(wall->position[0], -4) && near(wall->rotation[1], 102.5));
        if (axis == 2) SH_CHECK(near(wall->position[2], 26.5) && near(wall->rotation[1], -77.5));
        const me::Item* walls = doc.find("wall:mymod:hall_walls");
        SH_CHECK(near(walls->points[2][axis == 0 ? 0 : 1], axis == 0 ? 2 : 0));
        for (const std::string& key : keys) SH_CHECK(doc.mirror(key, axis, 3.0));
        SH_CHECK(state() == start);
    }
    // A glb of the mod: only when its own mesh was flipped by the caller, and never the "mirror" key.
    SH_CHECK(!doc.mirror("model:Bike", 2, 0));
    SH_CHECK(doc.mirror("model:Bike", 1, 0, true));
    SH_CHECK(near(doc.find("model:Bike")->position[1], 0.5) && near(doc.find("model:Bike")->rotation[2], -90));
    SH_CHECK(!doc.mirror("model:Wall_1", 1, 0));
}

SH_TEST(map_edit_doc_mirror_scale_and_model_names) {
    Scratch scratch("mirror");
    me::Document doc;
    SH_CHECK(doc.open(scratch.root, "mymod", "map2_s00"));
    // A copy draws the same mesh: it shares the name the mesh is registered under.
    const auto copy = doc.duplicate("model:Wall_1", {2, 0, 0});
    SH_CHECK(copy && copy.value() == "model:Wall_2");
    SH_CHECK(doc.find("model:Wall_2")->model_name == "MYM~1" && near(doc.find("model:Wall_2")->position[0], 12));
    // Mirrored, it is another mesh: a name of its own, the turn the other way, the place across the plane.
    SH_CHECK(doc.mirror_x("model:Wall_2", 10));
    const me::Item* mirrored = doc.find("model:Wall_2");
    SH_CHECK(mirrored->source.mirror && near(mirrored->position[0], 8) && near(mirrored->rotation[1], -90));
    SH_CHECK(mirrored->model_name != "MYM~1" && mirrored->model_name.size() <= 8);
    SH_CHECK(doc.find("model:Wall_1")->model_name == "MYM~1" && !doc.find("model:Wall_1")->source.mirror);
    // Mirrored back it draws the first one's mesh again.
    SH_CHECK(doc.mirror_x("model:Wall_2", 10));
    SH_CHECK(doc.find("model:Wall_2")->model_name == "MYM~1" && !doc.find("model:Wall_2")->source.mirror);
    SH_CHECK(doc.set_scale("model:Wall_2", 1.5));
    SH_CHECK(near(doc.find("model:Wall_2")->source.scale, 1.5) && doc.find("model:Wall_2")->model_name != "MYM~1");
    SH_CHECK(!doc.mirror_x("model:Bike", 0));  // a mod's glb has no mirror
    SH_CHECK(doc.mirror_x("wall:mymod:hall_walls", 0) && near(doc.find("wall:mymod:hall_walls")->points[1][0], -4));
    // A new model of the same source as an old one takes its name; another source gets a new one.
    me::ModelSource same{"map2_s00", "GAKU02_N", "THR0205", {}, {}, 1.0, false};
    const auto added = doc.add_model(same, {1, 2, 3}, {0, 45, 0});
    SH_CHECK(added && doc.find(added.value())->model_name == "MYM~1");
    me::ModelSource other{"map3_s00", "TRUNK_HI", {}, {}, {}, 1.0, false};
    const auto trunk = doc.add_model(other, {0, 0, 0}, {0, 0, 0});
    SH_CHECK(trunk && trunk.value() == "model:Ed_TRUNK_HI_1" && doc.find(trunk.value())->model_name != "MYM~1");
    SH_CHECK(!doc.add_model({}, {0, 0, 0}, {0, 0, 0}));
}

SH_TEST(map_edit_doc_undo_and_redo) {
    Scratch scratch("undo");
    me::Document doc;
    SH_CHECK(doc.open(scratch.root, "mymod", "map2_s00"));
    SH_CHECK(!doc.can_undo());
    SH_CHECK(doc.translate("model:Bike", {1, 0, 0}));
    const auto floor = doc.add_floor({0, 0}, {2, 2}, -1);
    SH_CHECK(floor && floor.value() == "floor:mymod:floor_1");
    SH_CHECK(doc.remove("wall:mymod:hall_walls"));
    SH_CHECK(doc.undo_count() == 3 && doc.find("wall:mymod:hall_walls") == nullptr);
    SH_CHECK(doc.undo() == "delete wall:mymod:hall_walls" && doc.find("wall:mymod:hall_walls") != nullptr);
    SH_CHECK(!doc.undo().empty() && doc.find("floor:mymod:floor_1") == nullptr);
    SH_CHECK(!doc.undo().empty() && near(doc.find("model:Bike")->position[0], 1));
    SH_CHECK(doc.undo().empty());
    SH_CHECK(doc.redo() == "move" && near(doc.find("model:Bike")->position[0], 2));
    SH_CHECK(!doc.redo().empty() && doc.find("floor:mymod:floor_1") != nullptr);
    // A new edit drops what could be done again.
    SH_CHECK(doc.translate("model:Bike", {0, 0, 1}));
    SH_CHECK(!doc.can_redo());
    // The steps of one drag are one step; several edits between begin and commit are one step too.
    for (int i = 0; i < 5; ++i) {
        doc.begin("drag", 7);
        SH_CHECK(doc.translate("model:Bike", {0.1, 0, 0}));
        doc.commit();
    }
    SH_CHECK(near(doc.find("model:Bike")->position[0], 2.5));
    SH_CHECK(doc.undo() == "drag" && near(doc.find("model:Bike")->position[0], 2));
    doc.begin("move two");
    SH_CHECK(doc.translate("model:Bike", {1, 0, 0}) && doc.translate("model:Wall_1", {1, 0, 0}));
    doc.commit();
    SH_CHECK(doc.undo() == "move two");
    SH_CHECK(near(doc.find("model:Bike")->position[0], 2) && near(doc.find("model:Wall_1")->position[0], 10));
    // A failed edit leaves the record as it was.
    SH_CHECK(!doc.set_rotation("floor:mymod:hall", {0, 1, 0}));
    SH_CHECK(doc.find("floor:mymod:hall") != nullptr);
}

SH_TEST(map_edit_doc_save_keeps_what_it_does_not_know) {
    Scratch scratch("save");
    me::Document doc;
    SH_CHECK(doc.open(scratch.root, "mymod", "map2_s00"));
    SH_CHECK(doc.translate("model:Bike", {0.5, 0, 0}));
    SH_CHECK(doc.dirty());
    const auto saved = doc.save(3);
    SH_CHECK(saved && saved.value().written.size() == 1 &&
             saved.value().written[0] == "maps/map2_s00/world_objects.json");
    SH_CHECK(!doc.dirty());
    const std::string text = read(scratch.root / "maps/map2_s00/world_objects.json");
    const auto parsed = sh::json::parse(text);
    SH_CHECK(parsed);
    const sh::json::Value& root = parsed.value();
    SH_CHECK(root.find("description")->string() == "the author's note" && root.find("version")->integer() == 2);
    const auto& objects = root.find("objects")->array();
    SH_CHECK(objects.size() == 3);
    // The patch of a game object, the notes, the zones, the flags and the collision with its own description.
    SH_CHECK(objects[0].find("flags_clear")->array().size() == 2 && objects[0].find("position") == nullptr);
    SH_CHECK(objects[1].find("_note")->string() == "kept" && objects[1].find("zones")->array().size() == 1);
    SH_CHECK(objects[1].find("flags_set")->array()[0].string() == "mymod:story");
    SH_CHECK(objects[2].find("collision")->array()[0].find("description")->string() == "the wheel");
    SH_CHECK(near(objects[2].find("position")->array()[0].number(), 1.5));
    // The order of the keys is the author's.
    SH_CHECK(objects[2].members()[0].first == "name" && objects[2].members()[2].first == "item_model");
    // What the save replaced is in a backup; the untouched files were neither written nor copied.
    const std::vector<me::Backup> backups = me::list_backups(scratch.root);
    SH_CHECK(backups.size() == 1 && backups[0].name == saved.value().backup);
    SH_CHECK(backups[0].files.size() == 1 && backups[0].files[0] == "maps/map2_s00/world_objects.json");
    SH_CHECK(contains(read(scratch.root / ".editor_backups" / backups[0].name / "maps/map2_s00/world_objects.json"),
                      "\"position\": [1, -0.5, 2]"));
    SH_CHECK(read(scratch.root / "maps/map2_s00/mod_collision.json") == kCollision);
    // Read again, it is the same document.
    me::Document again;
    SH_CHECK(again.open(scratch.root, "mymod", "map2_s00"));
    SH_CHECK(again.items().size() == 7 && near(again.find("model:Bike")->position[0], 1.5));
    // The backup goes back, and the file it replaces is kept in its turn.
    SH_CHECK(me::restore_backup(scratch.root, backups[0].name, 3));
    SH_CHECK(again.open(scratch.root, "mymod", "map2_s00") && near(again.find("model:Bike")->position[0], 1));
    SH_CHECK(me::list_backups(scratch.root).size() == 2);
    SH_CHECK(!me::restore_backup(scratch.root, "../elsewhere", 3));
    // Only the newest backups stay.
    for (int i = 0; i < 5; ++i) {
        SH_CHECK(again.translate("model:Bike", {1, 0, 0}) && again.save(3));
    }
    SH_CHECK(me::list_backups(scratch.root).size() == 3);
}

SH_TEST(map_edit_doc_unused_files_are_moved_to_a_backup_and_come_back) {
    Scratch scratch("retire");
    write(scratch.root / "convert/models/mymod/old.glb", "glb");
    write(scratch.root / "convert/models/mymod/old.mesh.json", "{}");
    const auto retired = me::retire_files(
        scratch.root, {"convert/models/mymod/old.glb", "convert/models/mymod/old.mesh.json", "convert/none.glb"});
    SH_CHECK(retired && !retired.value().empty());
    SH_CHECK(!fs::exists(scratch.root / "convert/models/mymod/old.glb"));
    SH_CHECK(read(scratch.root / ".editor_backups" / retired.value() / "unused/convert/models/mymod/old.glb") == "glb");
    // The saves' own backups are pruned; the one that holds the only copy of the files is not.
    me::Document document;
    SH_CHECK(document.open(scratch.root, "mymod", "map2_s00"));
    for (int i = 0; i < 4; ++i) SH_CHECK(document.translate("model:Bike", {1, 0, 0}) && document.save(2));
    SH_CHECK(me::list_backups(scratch.root).size() == 3);
    SH_CHECK(me::restore_backup(scratch.root, retired.value(), 2));
    SH_CHECK(read(scratch.root / "convert/models/mymod/old.glb") == "glb" &&
             read(scratch.root / "convert/models/mymod/old.mesh.json") == "{}");
    SH_CHECK(me::retire_files(scratch.root, {"convert/none.glb"}).value().empty());
}

SH_TEST(map_edit_doc_new_files_and_layout) {
    const fs::path root = fs::temp_directory_path() / "sh_map_edit_test" / "fresh";
    fs::remove_all(root);
    me::Document doc;
    SH_CHECK(doc.open(root, "fresh.mod", "map0_s00"));
    SH_CHECK(doc.items().empty());
    // Nothing added: nothing written.
    SH_CHECK(doc.save() && !fs::exists(root / "maps"));
    SH_CHECK(doc.add_wall({{0, 0}, {1.23456, 2}}, -2.5));
    SH_CHECK(!doc.add_wall({{0, 0}}, -2.5));
    SH_CHECK(doc.add_foliage({1, -1.5, 2}, 1));
    const auto model = doc.add_model({{}, {}, {}, "fresh.mod/crate.glb", {}, 1.0, false}, {1, 0, 2}, {0, 0, 0});
    SH_CHECK(model && model.value() == "model:Ed_crate_1" && doc.find(model.value())->model_name == "CRATE_1");
    // A model id is made of the last words of the file's name, never with a '~'.
    const auto plate = doc.add_model({{}, {}, {}, "fresh.mod/my_house_1_16_plate_ne.glb", {}, 1.0, false}, {}, {});
    SH_CHECK(plate && doc.find(plate.value())->model_name == "PLATEN_1");
    const auto room = doc.add_model({{}, {}, {}, "fresh.mod/house_one_room.glb", {}, 1.0, false}, {}, {});
    SH_CHECK(room && doc.find(room.value())->model_name == "ROOM_1");
    const auto saved = doc.save();
    SH_CHECK(saved && saved.value().written.size() == 2 && saved.value().backup.empty());
    const std::string collision = read(root / "maps/map0_s00/mod_collision.json");
    // Four decimals, a short record on one line.
    SH_CHECK(contains(collision, R"({"id": "fresh.mod:wall_1", "wall": [[0.0, 0.0], [1.2346, 2.0]], "top": -2.5})"));
    const std::string objects = read(root / "maps/map0_s00/world_objects.json");
    SH_CHECK(contains(objects, "\"format\": \"sh-map-world-objects\"") && contains(objects, "\"version\": 2"));
    fs::remove_all(root);
}

SH_TEST(map_edit_doc_names_floors_and_walls) {
    const fs::path root = fs::temp_directory_path() / "sh_map_edit_test" / "names";
    fs::remove_all(root);
    me::Document doc;
    SH_CHECK(doc.open(root, "fresh.mod", "map0_s00"));
    // A floor and a wall made for a model carry its name, numbered like the plain ones.
    const auto floor = doc.add_floor_outline({{0, 0, 0}, {2, 0, 0}, {2, -1, 3}}, "yard_auto_floor");
    SH_CHECK(floor && floor.value() == "floor:fresh.mod:yard_auto_floor_1");
    const auto wall = doc.add_wall({{0, 0}, {1, 0}}, -2.5, "yard_auto_wall");
    SH_CHECK(wall && wall.value() == "wall:fresh.mod:yard_auto_wall_1");
    SH_CHECK(doc.add_wall({{0, 0}, {1, 0}}, -2.5, "yard_auto_wall").value() == "wall:fresh.mod:yard_auto_wall_2");
    SH_CHECK(!doc.add_wall({{0, 0}, {1, 0}}, -2.5, "Yard Wall"));
    // Renamed, it keeps its record; a taken name and another mod's are refused.
    const auto kept = doc.rename(wall.value(), "fresh.mod:yard_kept_wall_1");
    SH_CHECK(kept && kept.value() == "wall:fresh.mod:yard_kept_wall_1" && doc.find(wall.value()) == nullptr);
    SH_CHECK(doc.find(kept.value())->points.size() == 2);
    SH_CHECK(!doc.rename(kept.value(), "fresh.mod:yard_auto_wall_2"));
    SH_CHECK(!doc.rename(kept.value(), "other.mod:wall"));
    SH_CHECK(doc.rename(floor.value(), "fresh.mod:porch"));
    SH_CHECK(doc.find("floor:fresh.mod:porch")->outline.size() == 3);
    fs::remove_all(root);
}

SH_TEST(map_edit_doc_camera_zones) {
    Scratch scratch("cameras");
    me::Document doc;
    SH_CHECK(doc.open(scratch.root, "mymod", "map2_s00"));
    const me::Item* yard = doc.find("camera:mymod:yard");
    SH_CHECK(yard != nullptr && yard->detail == "fixed" && yard->story == "mymod:main" && !yard->road);

    // A zone from a whole record: every key of it is kept, the name is taken as given while it is free.
    const auto parsed = sh::json::parse(R"({"switch_area": [0, 8, -4, 4], "road_area": [1, 7, 0, 0], "camera_move": 2,
        "move_y": 3, "flags": 6, "road_max_y": -2.5, "road_min_y": -2.5, "fix_angle_x": -20, "fix_angle_y": 64})");
    SH_CHECK(parsed);
    const auto rail = doc.add_camera_record(parsed.value(), "hall_rail");
    SH_CHECK(rail && rail.value() == "camera:mymod:hall_rail");
    SH_CHECK(doc.add_camera_record(parsed.value(), "hall_rail").value() == "camera:mymod:hall_rail_1");
    SH_CHECK(!doc.add_camera_record(parsed.value(), "Hall Rail"));
    SH_CHECK(!doc.add_camera_record(sh::json::parse(R"({"camera_move": 2})").value(), "no_box"));
    const me::Item* it = doc.find(rail.value());
    SH_CHECK(it != nullptr && it->detail == "zone" && it->road && near((*it->road)[1], 7) && near((*it->road)[3], 0));
    const auto value = [&doc](const std::string& key, std::string_view name) {
        for (const auto& [n, v] : doc.find(key)->numbers)
            if (n == name) return v;
        return -999.0;
    };
    SH_CHECK(near(value(rail.value(), "fix_angle_y"), 64) && near(value(rail.value(), "road_max_y"), -2.5));

    // The boxes, the numbers (whole ones stay whole in the file), a switch, a key taken out.
    SH_CHECK(doc.set_area(rail.value(), "road_area", {7, 1, 2, 2}));
    SH_CHECK(near((*doc.find(rail.value())->road)[0], 1) && near((*doc.find(rail.value())->road)[2], 2));
    SH_CHECK(!doc.set_area(rail.value(), "area", {0, 1, 0, 1}) && !doc.set_area("floor:mymod:hall", "road_area", {}));
    SH_CHECK(doc.set_number(rail.value(), "area_size", 1) && doc.set_number(rail.value(), "fix_angle_x", -30));
    SH_CHECK(contains(doc.record_text(rail.value()), "\"area_size\": 1") &&
             contains(doc.record_text(rail.value()), "\"fix_angle_x\": -30"));
    SH_CHECK(doc.set_switch(rail.value(), "enabled", false) && near(value(rail.value(), "enabled"), 0));
    SH_CHECK(!doc.set_switch(rail.value(), "flags", true));
    SH_CHECK(doc.erase_field(rail.value(), "enabled") && near(value(rail.value(), "enabled"), -999));
    SH_CHECK(!doc.erase_field(rail.value(), "switch_area") && !doc.erase_field(rail.value(), "id"));
    SH_CHECK(doc.set_text(rail.value(), "story", "mymod:main") && doc.find(rail.value())->story == "mymod:main");
    SH_CHECK(doc.set_text(rail.value(), "story", "") && !contains(doc.record_text(rail.value()), "story"));
    SH_CHECK(!doc.set_text(rail.value(), "id", "mymod:x"));

    // Another kind takes the keys the game would refuse in it out of the record; a cut becomes the two flags.
    SH_CHECK(doc.set_camera_kind(rail.value(), "fixed", {3, -2, 1}));
    it = doc.find(rail.value());
    SH_CHECK(it->detail == "fixed" && it->has_place && near(it->position[1], -2) && !it->road);
    SH_CHECK(near(value(rail.value(), "camera_move"), -999) && near(value(rail.value(), "flags"), 6));
    SH_CHECK(doc.set_switch(rail.value(), "cut", true) && doc.set_number(rail.value(), "flags", 0));
    SH_CHECK(doc.set_camera_kind(rail.value(), "zone", {}));
    it = doc.find(rail.value());
    SH_CHECK(it->detail == "zone" && !it->has_place && near(value(rail.value(), "flags"), 6));
    SH_CHECK(near(value(rail.value(), "cut"), -999));
    SH_CHECK(!doc.set_camera_kind(rail.value(), "off", {}) && !doc.set_camera_kind(rail.value(), "rail", {}));

    // Renamed; mirrored, its shot turns with it.
    const auto renamed = doc.rename(rail.value(), "mymod:corridor");
    SH_CHECK(renamed && renamed.value() == "camera:mymod:corridor" && doc.find(rail.value()) == nullptr);
    SH_CHECK(!doc.rename(renamed.value(), "mymod:yard"));
    SH_CHECK(doc.set_number(renamed.value(), "fix_angle_y", 64));
    SH_CHECK(doc.set_area(renamed.value(), "road_area", {1, 7, 2, 2}));
    SH_CHECK(doc.mirror(renamed.value(), 0, 0.0));
    it = doc.find(renamed.value());
    SH_CHECK(near(value(renamed.value(), "fix_angle_y"), -64));
    SH_CHECK(near(it->points[0][0], -8) && near((*it->road)[0], -7));
    SH_CHECK(doc.mirror(renamed.value(), 2, 0.0) && near(value(renamed.value(), "fix_angle_y"), -64));
    SH_CHECK(doc.set_number(renamed.value(), "fix_angle_y", 0) && doc.mirror(renamed.value(), 2, 0.0));
    SH_CHECK(near(value(renamed.value(), "fix_angle_y"), -128));

    // What is saved is a file the game reads; the undo list takes the lot back.
    SH_CHECK(contains(doc.file_text(2), "\"mymod:corridor\"") && doc.file_text(6).empty());
    SH_CHECK(doc.save());
    SH_CHECK(contains(read(scratch.root / "maps/map2_s00/mod_cameras.json"), "\"road_area\""));
    while (doc.can_undo()) doc.undo();
    SH_CHECK(doc.find(renamed.value()) == nullptr && doc.find("camera:mymod:yard") != nullptr);
}

SH_TEST(map_edit_points_as_a_mod_writes_them) {
    // Q12() truncates a single precision product toward zero.
    SH_CHECK(me::to_q12(-0.01) == -40 && me::to_q12(134.6) == 551321 && me::to_q12(-18.2444) == -74729);
    SH_CHECK(me::point_lua({-0.01, -0.0005, -18.2444}) ==
             "{ x = -40, y = -2, z = -74729 } -- -0.01, -0.0005, -18.2444 m");
    SH_CHECK(me::point_json({-60, 0, -63.7}) == "[-60, 0, -63.7]");
    SH_CHECK(near(me::snapped(1.26, 0.25), 1.25) && near(me::snapped(1.26, 0), 1.26));
}

// A glb whose JSON chunk is `json` and nothing else.
std::vector<std::uint8_t> glb_of(std::string json) {
    while (json.size() % 4 != 0) json += ' ';
    std::vector<std::uint8_t> out(20 + json.size());
    const std::uint32_t head[5] = {0x46546C67, 2, static_cast<std::uint32_t>(out.size()),
                                   static_cast<std::uint32_t>(json.size()), 0x4E4F534A};
    std::memcpy(out.data(), head, sizeof(head));
    std::memcpy(out.data() + 20, json.data(), json.size());
    return out;
}

SH_TEST(area_index_lists_the_models_a_cell_places) {
    const std::vector<std::uint8_t> glb = glb_of(R"({"scenes": [{"nodes": [0, 4]}], "nodes": [
        {"name": "THR0001", "extras": {"cell_x": 0, "cell_z": 1}, "children": [1, 2, 3]},
        {"name": "THR0010", "mesh": 16, "matrix": [0, 0, -1, 0, 0, 1, 0, 0, 1, 0, 0, 0, -6, 0.5, 44, 1]},
        {"name": "THR0001/models", "children": []},
        {"name": "TREE02", "mesh": 14},
        {"name": "GLOBAL", "extras": {"source": "BG/THR.PLM"}, "children": []}]})");
    const auto index = sh::devtools::read_area_index(glb);
    SH_CHECK(index);
    SH_CHECK(index.value().cells.size() == 1 && index.value().cells[0].cell_z == 1);
    SH_CHECK(index.value().instances.size() == 2);
    const sh::devtools::AreaInstance& placed = index.value().instances[0];
    // The file's frame is the game's turned half a turn about z: x and y change sign.
    SH_CHECK(placed.cell == "THR0001" && placed.model == "THR0010");
    SH_CHECK(near(placed.position[0], 6) && near(placed.position[1], -0.5) && near(placed.position[2], 44));
    SH_CHECK(near(placed.yaw, -90) && placed.upright);
    SH_CHECK(near(index.value().instances[1].yaw, 0));
    SH_CHECK(!sh::devtools::read_area_index(std::vector<std::uint8_t>(8)));
}

mcp::HttpRequest post(const std::string& body) {
    mcp::HttpRequest r;
    r.method = "POST";
    r.path = "/mcp";
    r.headers["host"] = "127.0.0.1:8765";
    r.body = body;
    return r;
}

SH_TEST(mcp_protocol_answers_both_shapes) {
    int calls = 0;
    mcp::Protocol protocol(
        "test", "1.0", "how to use it",
        {{"echo", "says it back", R"({"type": "object", "properties": {"text": {"type": "string"}}})"},
         {"later", "answers next frame", R"({"type": "object"})"}},
        [&calls](const std::string& name, const sh::json::Value& args) -> std::optional<mcp::ToolResult> {
            ++calls;
            if (name == "later") return std::nullopt;
            mcp::ToolResult r;
            r.text = args.find("text") != nullptr ? args.find("text")->string() : "";
            r.error = r.text == "bad";
            return r;
        });
    const auto json_of = [](const std::optional<mcp::HttpResponse>& r) { return sh::json::parse(r->body).value(); };

    // The earlier revisions open with initialize and take the version they asked for.
    auto r = protocol.handle(post(R"({"jsonrpc": "2.0", "id": 1, "method": "initialize",
        "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "c", "version": "1"}}})"));
    SH_CHECK(r && r->status == 200);
    SH_CHECK(json_of(r).find("result")->find("protocolVersion")->string() == "2025-06-18");
    SH_CHECK(json_of(r).find("result")->find("capabilities")->find("tools") != nullptr);
    SH_CHECK(json_of(r).find("result")->find("serverInfo")->find("name")->string() == "test");
    r = protocol.handle(post(R"({"jsonrpc": "2.0", "method": "notifications/initialized"})"));
    SH_CHECK(r && r->status == 202 && r->body.empty());
    r = protocol.handle(post(R"({"jsonrpc": "2.0", "id": 2, "method": "tools/list"})"));
    SH_CHECK(json_of(r).find("result")->find("tools")->array().size() == 2);
    SH_CHECK(json_of(r).find("result")->find("tools")->array()[0].find("inputSchema")->find("type")->string() ==
             "object");
    r = protocol.handle(post(R"({"jsonrpc": "2.0", "id": "a", "method": "tools/call",
        "params": {"name": "echo", "arguments": {"text": "hello"}}})"));
    SH_CHECK(json_of(r).find("id")->string() == "a");
    SH_CHECK(json_of(r).find("result")->find("content")->array()[0].find("text")->string() == "hello");
    SH_CHECK(!json_of(r).find("result")->find("isError")->boolean());
    // A tool's own failure is a result the model reads; an unknown tool is a protocol error.
    r = protocol.handle(post(R"({"jsonrpc": "2.0", "id": 3, "method": "tools/call",
        "params": {"name": "echo", "arguments": {"text": "bad"}}})"));
    SH_CHECK(json_of(r).find("result")->find("isError")->boolean());
    r = protocol.handle(post(R"({"jsonrpc": "2.0", "id": 4, "method": "tools/call", "params": {"name": "nope"}})"));
    SH_CHECK(json_of(r).find("error")->find("code")->integer() == -32602 && calls == 2);

    // Revision 2026-07-28: no handshake, the version on every request, mirrored in the headers.
    const std::string meta = R"("_meta": {"io.modelcontextprotocol/protocolVersion": "2026-07-28",
        "io.modelcontextprotocol/clientInfo": {"name": "c", "version": "1"},
        "io.modelcontextprotocol/clientCapabilities": {}})";
    mcp::HttpRequest modern =
        post(R"({"jsonrpc": "2.0", "id": 5, "method": "server/discover", "params": {)" + meta + "}}");
    modern.headers["mcp-protocol-version"] = "2026-07-28";
    modern.headers["mcp-method"] = "server/discover";
    r = protocol.handle(modern);
    SH_CHECK(r && r->status == 200 && json_of(r).find("result")->find("resultType")->string() == "complete");
    SH_CHECK(json_of(r).find("result")->find("supportedVersions")->array()[0].string() == "2026-07-28");
    modern.headers["mcp-method"] = "tools/list";
    r = protocol.handle(modern);
    SH_CHECK(r->status == 400 && json_of(r).find("error")->find("code")->integer() == -32020);
    modern = post(R"({"jsonrpc": "2.0", "id": 6, "method": "tools/list", "params": {"_meta":
        {"io.modelcontextprotocol/protocolVersion": "2031-01-01"}}})");
    r = protocol.handle(modern);
    SH_CHECK(r->status == 400 && json_of(r).find("error")->find("code")->integer() == -32022);
    SH_CHECK(json_of(r).find("error")->find("data")->find("supported")->array()[0].string() == "2026-07-28");
    modern = post(R"({"jsonrpc": "2.0", "id": 7, "method": "resources/list", "params": {)" + meta + "}}");
    r = protocol.handle(modern);
    SH_CHECK(r->status == 404 && json_of(r).find("error")->find("code")->integer() == -32601);

    // An answer that comes a frame later.
    r = protocol.handle(post(R"({"jsonrpc": "2.0", "id": 8, "method": "tools/call", "params": {"name": "later"}})"));
    SH_CHECK(!r && protocol.pending());
    mcp::ToolResult picture;
    picture.text = "the view";
    picture.png = {0x89, 'P', 'N', 'G'};
    const mcp::HttpResponse done = protocol.finish(picture);
    const auto content = sh::json::parse(done.body).value().find("result")->find("content")->array();
    SH_CHECK(!protocol.pending() && content.size() == 2 && content[1].find("mimeType")->string() == "image/png");
    SH_CHECK(content[1].find("data")->string() == "iVBORw==");

    // Only this machine: another site's page and another host name are refused; GET has nothing to stream.
    mcp::HttpRequest foreign = post(R"({"jsonrpc": "2.0", "id": 9, "method": "ping"})");
    foreign.headers["origin"] = "https://example.com";
    SH_CHECK(protocol.handle(foreign)->status == 403);
    foreign.headers["origin"] = "http://localhost:3000";
    SH_CHECK(protocol.handle(foreign)->status == 200);
    foreign.headers["host"] = "evil.example:8765";
    SH_CHECK(protocol.handle(foreign)->status == 403);
    mcp::HttpRequest get = post("");
    get.method = "GET";
    SH_CHECK(protocol.handle(get)->status == 405);
    SH_CHECK(protocol.handle(post("{nope"))->status == 400);
}

SH_TEST(mcp_server_serves_the_loopback) {
    mcp::Protocol protocol("test", "1.0", "", {}, [](const std::string&, const sh::json::Value&) {
        return std::optional<mcp::ToolResult>(mcp::ToolResult{});
    });
    mcp::Server server;
    std::string error;
    SH_CHECK(server.start(0, &error));
    SH_CHECK(server.running() && server.port() > 0);
    server.poll(protocol);
    server.stop();
    SH_CHECK(!server.running());
}

}  // namespace
