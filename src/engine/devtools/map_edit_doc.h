// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The document of the map editor (src/features/tools/map_editor.cpp, docs/modding/map-editor.md): what one mod adds
// to one map, held as the JSON of the mod's own files (maps/<map>/world_objects.json, mod_collision.json,
// mod_cameras.json, rooms.json) so that a save writes back every key the editor does not know, the `description`
// keys included, in the order the author wrote them. The editor's things (placed models, floors, walls, foliage,
// camera zones, rooms) are views of those records; every change goes through the edits below, each of which is a
// step of the undo list. No UI and nothing of the running game is here: the tools, the console and the automation
// server all drive this one class.
//
// Units are the files': metres in the game's axes (x right, y down, z forward), degrees.

#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "formats/common/json.h"
#include "formats/common/status.h"

namespace sh::devtools::mapedit {

// Hidden: a placement of the game's cells the mod takes out of the picture (hidden_pieces.json). Event: an event of
// the mod's own (mod_events.json).
// Weather: a weather zone of the mod (weather_zones.json).
enum class Kind : std::uint8_t { Model, Floor, Wall, Foliage, Camera, Room, Hidden, Event, Weather };
// "model", "floor", "wall", "foliage", "camera", "room", "hidden", "event", "weather": the first part of a key.
const char* kind_name(Kind kind);

using Vec3 = std::array<double, 3>;
using Point = std::array<double, 2>;  // x, z

// Where a placed model's mesh comes from: a model of another map's (or this map's) area file, a glb of a mod, or a
// model of the map's own libraries by its name.
struct ModelSource {
    std::string map, model, cell;  // "map_model"
    std::string file;              // "item_model": "<mod>/<name>.glb" below convert/models/
    std::string plain;             // neither: the object's "model" is a model of this map
    double scale = 1.0;
    bool mirror = false;
    bool operator==(const ModelSource&) const = default;
};

// One thing of the document, read from its record.
struct Item {
    Kind kind = Kind::Model;
    std::string key;  // "<kind>:<id>", unique in the document
    std::string id;   // the record's name or id as the file writes it
    // Model: where it stands. Foliage: its point. A fixed camera: where it stands. The others: the middle of their
    // points, at the floor's height or the wall's top.
    Vec3 position{};
    Vec3 rotation{};  // Model: degrees about x, y, z
    ModelSource source;
    std::string model_name;  // Model: the record's "model" (the name its mesh is registered under, at most 8)
    // Floor, camera zone, room: two opposite corners. Wall: its line.
    std::vector<Point> points;
    double y = 0.0;  // Floor: its height; of a ramp, at the corner points[0] (the least x and z)
    Point slope{};   // Floor: a ramp's height per metre along x and along z (0, 0: level)
    // Floor of any outline: its corners in order, each with its height (then `points` is the rectangle round them
    // and `y` their mean), and what each edge (corner i to the next) is: 0 a step, 1 a drop, 2 closed.
    std::vector<Vec3> outline;
    std::vector<int> edges;
    std::optional<double> ceiling;  // Floor: the height of the room's ceiling over it, when the record gives one
    double top = -2.5;              // Wall
    int number = 0;                 // Floor: ground material. Foliage: kind. Room: the room number
    // Camera: its kind ("fixed", "zone", "off"). Hidden: the piece, "<CELL>/<MODEL>#<n>". Event: its shape and
    // trigger, for the label.
    std::string detail;
    // Camera: it has a "position" of its own. Event: it has "x" and "z" of its own (else `number` is its map point).
    bool has_place = false;
    std::optional<Vec3> look_at;
    // Camera: the box its camera travels in (min x, max x, min z, max z) when the record gives one, and the numbers
    // and switches of its behaviour the record gives, by their keys in the file ("camera_move", "road_max_y", "cut").
    std::optional<std::array<double, 4>> road;
    std::vector<std::pair<std::string, double>> numbers;
    std::string story;  // Camera: the story it is on in ("story"); empty: every story
    // Weather: the lines of its openings (x, z, x, z), its heights (top, bottom; nothing: every height), whether
    // the file lists it as on, and the flags it follows. `detail` is its kind.
    std::vector<std::array<double, 4>> openings;
    std::optional<Point> height;
    bool enabled = true;
    std::string enabled_when, disabled_when;
};

struct SaveReport {
    std::vector<std::string> written;  // paths below the mod's root
    std::string backup;                // the backup folder's name, empty when nothing was there to keep
};

class Document {
public:
    static constexpr int kFiles = 7;
    // The path below the mod's root of file `index` (0 world objects, 1 collision, 2 cameras, 3 rooms, 4 hidden
    // pieces, 5 events).
    std::string relative(int index) const;

    // Reads the mod's files of the map; a file the mod does not have yet starts empty and is written on the first
    // save that has something for it. A file that does not parse fails the open and nothing is changed.
    Result<void> open(const std::filesystem::path& mod_root, std::string mod_id, std::string map);
    bool is_open() const { return !map_.empty(); }
    const std::string& map() const { return map_; }
    const std::string& mod_id() const { return mod_id_; }
    const std::filesystem::path& mod_root() const { return root_; }

    const std::vector<Item>& items() const;
    const Item* find(std::string_view key) const;
    // The records of world_objects.json that only patch an object of the game (no place of their own): kept as they
    // are, listed so the author sees them.
    std::vector<std::string> patches() const;
    // File `index` as it would be written now; empty when the mod has no such file.
    std::string file_text(int index) const;
    // The record of a thing as JSON text.
    std::string record_text(std::string_view key) const;

    // One step of the undo list holds every edit between begin() and commit(); an edit outside the pair is a step of
    // its own. While a drag lasts (`gesture` the same, not 0) its steps fold into one.
    void begin(std::string label, int gesture = 0);
    void commit();
    // Several operations that each make their own steps become one: every begin() and commit() between the two is
    // part of the group's step.
    void begin_group(std::string label);
    void end_group();
    // The label of the step an undo or a redo would take; empty: none.
    std::string undo_label() const;
    std::string redo_label() const;

    Result<std::string> add_model(const ModelSource& source, const Vec3& position, const Vec3& rotation);
    Result<std::string> add_floor(const Point& a, const Point& b, double y);
    // `name` (floors of an outline and walls): the name its id starts with instead of "floor" or "wall"; the id is
    // "<mod>:<name>_<n>".
    Result<std::string> add_wall(const std::vector<Point>& line, double top, const std::string& name = {});
    Result<std::string> add_foliage(const Vec3& point, int kind);
    // A camera zone of the mod's own over the rectangle; `fixed`: a camera standing at `position` that keeps `look_at`
    // in the picture.
    Result<std::string> add_camera(const Point& a, const Point& b, bool fixed, const Vec3& position,
                                   const Vec3& look_at);
    // A camera zone from a whole record (a preset, a copy of one of the game's zones): its keys as mod_cameras.json
    // has them, without "id"; `name` starts its id ("<mod>:<name>_<n>").
    Result<std::string> add_camera_record(const json::Value& record, const std::string& name);
    // A box of a camera zone by its key ("road_area", "switch_area"): min x, max x, min z, max z.
    Result<void> set_area(std::string_view key, std::string_view field, const std::array<double, 4>& box);
    // A camera zone's kind ("zone", "fixed", "off"); a zone made fixed gets `position` when it had none.
    Result<void> set_camera_kind(std::string_view key, const std::string& kind, const Vec3& position);
    // A switch of the record ("cut", "enabled"), and a key taken out of it (the engine's default is back).
    Result<void> set_switch(std::string_view key, std::string_view field, bool on);
    Result<void> erase_field(std::string_view key, std::string_view field);
    // A text of the record ("story", "description"); empty takes the key out.
    Result<void> set_text(std::string_view key, std::string_view field, const std::string& text);
    // `name`: the area's name, or empty for the next free "room_<n>".
    Result<std::string> add_room(const Point& a, const Point& b, int number, const std::string& name = {});
    // A weather zone over a rectangle; `kind` is "none", "snow", "rain" or "weather".
    Result<std::string> add_weather(const Point& a, const Point& b, const std::string& id, const std::string& kind);
    // Another name for a room area, a weather zone, a camera zone, a floor or a wall (its key changes with it; the
    // new key is returned).
    Result<std::string> rename(std::string_view key, const std::string& name);
    // A weather zone's kind, its heights (nothing: every height), whether its file lists it as on, the flags it
    // follows ("enabled_when", "disabled_when": names joined by spaces, empty for none) and its openings.
    Result<void> set_weather_kind(std::string_view key, const std::string& kind);
    Result<void> set_weather_height(std::string_view key, const std::optional<Point>& top_bottom);
    Result<void> set_weather_enabled(std::string_view key, bool enabled);
    Result<void> set_weather_flags(std::string_view key, std::string_view field, const std::string& names);
    Result<void> set_openings(std::string_view key, const std::vector<std::array<double, 4>>& lines);
    // An event of the mod's own at a point of its own: a box of `half` metres each way, started by the action button.
    Result<std::string> add_event(const Point& at, double half);
    // Takes a placement of the game's cells ("<CELL>/<MODEL>#<n>") out of the picture; the key of an entry that
    // already hides it is returned as it is.
    Result<std::string> add_hidden(const std::string& piece);
    // A triple of the record by its key ("position", "look_at").
    Result<void> set_triple(std::string_view key, std::string_view field, const Vec3& value);
    // The script a file says it is written by (its top-level "generated_by"); empty when it says none. A save keeps
    // the key until detach_generated() takes it out (a step of the undo list).
    std::string generated_by(int file) const;
    void detach_generated(int file);
    // Makes a placed model draw a glb of the mod ("<mod>/<name>.glb") at scale 1 instead of what it drew; its name,
    // its place and every other key of its record stay.
    // With keep_scale a model that drew a glb already keeps the scale it had (the same mesh under another name).
    Result<void> set_model_file(std::string_view key, const std::string& file, bool keep_scale = false);
    // A copy `offset` away, with a name of its own; the new key.
    Result<std::string> duplicate(std::string_view key, const Vec3& offset);
    Result<void> remove(std::string_view key);

    Result<void> translate(std::string_view key, const Vec3& delta);
    Result<void> set_position(std::string_view key, const Vec3& position);
    Result<void> set_rotation(std::string_view key, const Vec3& degrees);
    // Turns the thing about the vertical through (pivot_x, pivot_z) as a world object's y rotation turns it.
    Result<void> rotate_y(std::string_view key, double pivot_x, double pivot_z, double degrees);
    // Model: its scale. The others: their points about `pivot` (x, z).
    Result<void> scale(std::string_view key, double factor, const Point& pivot);
    Result<void> set_scale(std::string_view key, double value);
    // Across the plane x = pivot_x: the place, the turn, and for a model of a map its "mirror".
    Result<void> mirror_x(std::string_view key, double pivot_x);
    // Across the plane where the world's axis (0 x, 1 y, 2 z) is `pivot`. A model of a map changes its "mirror", its
    // place and its turn, so what is drawn is the mirror image; across y only an editable mesh goes. `mesh_flipped`:
    // the caller has flipped the model's own mesh (a glb of the mod: its x, across y its y), the record follows.
    Result<void> mirror(std::string_view key, int axis, double pivot, bool mesh_flipped = false);
    Result<void> set_point(std::string_view key, int index, const Point& to);
    // All of them at once: a wall's line, or the two corners of a floor, a camera zone or a room.
    Result<void> set_points(std::string_view key, const std::vector<Point>& points);
    Result<void> insert_point(std::string_view key, int after, const Point& at);
    Result<void> remove_point(std::string_view key, int index);
    // A floor as a ramp: its height at the corner of the least x and z, and the height it gains per metre along x
    // and along z ({0, 0}: a level floor again).
    Result<void> set_ramp(std::string_view key, double y, const Point& slope);
    // A floor of any outline: a new one, and the corners (with the edges' kinds, as many, or none) of one that is
    // there; a floor of a rectangle becomes one of an outline.
    Result<std::string> add_floor_outline(const std::vector<Vec3>& corners, const std::string& name = {});
    Result<void> set_outline(std::string_view key, const std::vector<Vec3>& corners, const std::vector<int>& edges,
                             const char* label = "shape");
    // A number of the record by its key in the file ("y", "top", "ground", "room", "kind", ...).
    Result<void> set_number(std::string_view key, std::string_view field, double value);

    bool can_undo() const { return at_ > 0; }
    bool can_redo() const { return at_ < steps_.size(); }
    // The label of the step taken back or done again; empty when there was none.
    std::string undo();
    std::string redo();
    std::size_t undo_count() const { return at_; }

    bool dirty() const;
    // Writes the changed files. What they replace is first copied to <mod>/.editor_backups/<date_time>/, and only the
    // newest `keep_backups` of those folders stay.
    Result<SaveReport> save(int keep_backups = 20);
    // Counts every change of the content (edits, undo, open): what a view compares its copies with.
    std::uint32_t revision() const { return revision_; }

private:
    struct File {
        std::optional<json::Value> root;  // nothing: the mod has no such file
        bool dirty = false;
        bool on_disk = false;
    };
    struct Ref {
        int file = -1;
        std::size_t index = 0;
    };
    struct Step {
        std::string label;
        int gesture = 0;
        std::array<std::optional<File>, kFiles> before, after;
    };

    json::Value* record(std::string_view key, Ref* ref = nullptr);
    std::vector<json::Value>& list(int file);
    void touch(int file);
    void changed();
    std::string free_id(Kind kind, const std::string& base) const;
    // Whether a room area or a weather zone may take the name (`but`: the key of the thing that has it now).
    Result<void> name_is_free(const std::string& name, std::string_view but = {}) const;
    std::string model_name_for(const ModelSource& source) const;
    Result<void> edit(std::string_view key, const char* label,
                      const std::function<Result<void>(json::Value&, Kind)>& fn);

    std::filesystem::path root_;
    std::string mod_id_, map_;
    std::array<File, kFiles> files_;
    std::vector<Step> steps_;
    std::size_t at_ = 0;
    bool open_step_ = false;  // between begin() and commit()
    bool step_used_ = false;  // the open step has changed something
    bool group_ = false;      // between begin_group() and end_group()
    Step pending_;
    std::uint32_t revision_ = 0;
    mutable std::vector<Item> items_;
    mutable std::uint32_t items_revision_ = ~0u;
};

// The value as the editor writes a file: two spaces a level, a short list or record of plain values on one line.
std::string write_pretty(const json::Value& value);

// --- backups ---

struct Backup {
    std::string name;                // "20261213_154501"
    std::vector<std::string> files;  // paths below the mod's root
};
inline constexpr std::string_view kBackupFolder = ".editor_backups";
// Inside a backup: the files taken out of the mod because nothing used them, under their paths in the mod.
inline constexpr std::string_view kRetiredFolder = "unused";
// Copies the files of `relative` that exist into a new backup folder and keeps the newest `keep`; the folder's name,
// empty when none of the files exists.
Result<std::string> backup_files(const std::filesystem::path& mod_root, const std::vector<std::string>& relative,
                                 int keep);
// Newest first.
std::vector<Backup> list_backups(const std::filesystem::path& mod_root);
// Puts the files of a backup back; what they replace is backed up first.
// Moves the files that exist out of the mod into a new backup's "unused" folder (never deleted, never pruned;
// restore_backup puts them back). The backup's name, empty when none of the files was there.
Result<std::string> retire_files(const std::filesystem::path& mod_root, const std::vector<std::string>& relative);
Result<void> restore_backup(const std::filesystem::path& mod_root, std::string_view name, int keep);

// --- numbers ---

// A world point as the mod's scripts write it and as its data does:
// "{ x = -40, y = -2, z = -74729 } -- -0.01, -0.0005, -18.2444 m" and "[-0.01, -0.0005, -18.2444]".
std::string point_lua(const Vec3& metres);
std::string point_json(const Vec3& metres);
// A number of such a point: at most four decimals, no exponent.
std::string plain_number(double value);
// Metres to the game's Q12 integer as Q12() does it: a single precision product truncated toward zero.
std::int32_t to_q12(double metres);
// The nearest multiple of `step` (step <= 0: the value itself).
double snapped(double value, double step);

}  // namespace sh::devtools::mapedit
