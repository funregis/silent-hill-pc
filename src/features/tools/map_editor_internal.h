// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// Shared between the files of the map editor (docs/modding/map-editor.md): the editor's state and the actions its
// panels, its keys, the console command `mapedit` and the automation server all call (map_editor.cpp), and the
// table of those actions as tools (map_editor_tools.cpp).

#pragma once

#include <array>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "engine/devtools/area_instances.h"
#include "engine/devtools/collision_from_mesh.h"
#include "engine/devtools/map_edit_doc.h"
#include "engine/devtools/mcp_server.h"
#include "engine/devtools/mesh_edit.h"
#include "features/tools/tools.h"
#include "features/tools/tools_internal.h"

namespace sh::scene {
struct LibraryModel;
}

namespace sh::tools::mapedit {

namespace me = sh::devtools::mapedit;

namespace mesh = sh::devtools::meshedit;

// The colours things are drawn in; the Layers panel and the help show the same ones.
inline constexpr Color kSelected{1.0f, 0.9f, 0.2f, 1.0f};
inline constexpr Color kFloorColor{0.3f, 0.9f, 0.4f, 0.9f};
inline constexpr Color kWallColor{1.0f, 0.45f, 0.2f, 0.9f};
inline constexpr Color kCameraColor{0.4f, 0.7f, 1.0f, 0.9f};
inline constexpr Color kRoomColor{0.8f, 0.5f, 1.0f, 0.8f};
inline constexpr Color kPieceColor{0.5f, 0.9f, 1.0f, 1.0f};
inline constexpr Color kCeilingColor{0.3f, 0.8f, 0.8f, 0.7f};
inline constexpr Color kMeshColor{0.95f, 0.95f, 0.95f, 0.55f};
inline constexpr Color kGridColor{0.6f, 0.6f, 0.6f, 0.5f};
inline constexpr Color kEventColor{1.0f, 0.85f, 0.3f, 0.9f};

// The tool the left button works with. The first four work on whatever is selected (things, or the points, edges
// and faces of the mesh being edited); the others expect clicks of their own (tool_hint()).
enum class NewMod { None, Planned, Made };

enum class Tool : int {
    Select,
    Move,
    Rotate,
    Scale,
    Extrude,
    DrawPolygon,
    Cut,
    Paint,
    Eyedropper,
    AddQuad,
    AddBox,
    AddPlane,
    AddStairs,
    AddWallStrip,
    CollisionFloor,
    CollisionWall,
    Measure,
    Uv,
    FloorRamp,
    Meet,
    WalkHere,
    Weld,
    Count
};
// What a click selects: whole things, or parts of the mesh being edited.
enum class Element : int { Object, Vertex, Edge, Face };

// What the eyedropper took and the paint tool lays on faces.
struct Brush {
    mesh::Material material;
    mesh::Uv lo{0, 0}, hi{1, 1};
    double density = 64.0;  // texels a metre
    int width = 256, height = 256;
    bool taken = false;
};

// What is drawn over the picture, each kind by itself.
struct Layers {
    bool grid = true, walls = true, floors = true, ceilings = true, rooms = true, cameras = true, bounds = true;
    bool mesh_wire = true, weather = false;
    bool weather_zones = true;  // the mod's weather zones (weather_zones.json)
    bool models = true;         // the mod's placed models; hidden ones are not drawn, clicked or snapped to
    bool figure = false;  // the player's model stands in the map, to judge sizes by
    float opacity = 0.85f;
    bool pulse = true;              // what is selected fades in and out
    int pulse_mode = 2;             // a selected model's own surface: 0 no, 1 tinted, 2 brightened
    float pulse_speed = 1.0f;       // times a second
    float marker_distance = 60.0f;  // the map's and the scripts' marks are drawn within it, metres
    bool through_walls = false;     // the overlays are drawn over everything, as before the depth picture
    bool xray = true;               // what is selected shows faintly through what stands before it
    double grid_y = 0.0;            // the height of the grid's plane, metres (y grows downward)
    bool grid_follows = true;       // the grid stands at the selection's lowest point instead
    int grid_major = 4;             // every this many lines is a stronger one
    int handles_at = 0;             // the handles of a selection: 0 the middle of its box, 1 its origin, 2 its foot
    bool show_cursor = false;       // the 3D cursor (Shift and the right button puts it) is drawn
    int back_faces = 0;             // faces drawn from behind too: 0 none, 1 of the open mesh, 2 of everything
    bool mesh_through = false;      // an open mesh shows its hidden lines and points too, and they can be picked
    bool saved_view = false;        // the map's own objects as the game draws the saved files, not the document
};

// A model's mesh and its box in its own space (metres, the game's axes).
struct MeshInfo {
    std::shared_ptr<const scene::LibraryModel> model;  // nothing: not found
    me::Vec3 lo{-0.5, -1.0, -0.5}, hi{0.5, 0.0, 0.5};
};

// A mesh of the mod open for editing: its history and the model made of it that the view draws.
struct MeshSession {
    std::string file;  // "<mod>/<name>.glb" below convert/models/
    mesh::History history;
    bool on_disk = false;
    MeshInfo info;  // of the mesh as it is now
    std::uint32_t model_revision = ~0u;
    bool model_two_sided = false;  // the drawn model has every face from both sides (Layers::back_faces)
};

// A model the game's own data places on the loaded map: a piece of a cell, shown for reference and for copying.
struct Piece {
    sh::devtools::AreaInstance at;
    std::string key;       // "game:<cell>/<model>#<n>"
    bool in_cell = false;  // its mesh is in the cell's own library (else in the area's shared one)
};

// What Copy took: enough to make the things again on any map.
struct ClipItem {
    me::Kind kind = me::Kind::Model;
    me::ModelSource source;
    me::Vec3 position{};
    me::Vec3 rotation{};
    std::vector<me::Point> points;
    double y = 0.0, top = -2.5;
    int number = 0;
};

struct State {
    bool on = false;  // a mod is chosen and its document of the loaded map is open
    std::string mod_id;
    std::filesystem::path mod_root;
    std::string map, area;                     // the loaded map and its area ("THR")
    std::map<std::string, me::Document> docs;  // by map: edits of a map left behind stay until saved
    std::vector<std::string> selection;        // keys of the document and of pieces ("game:...")
    Tool tool = Tool::Move;
    bool snap = true;  // to the grid
    // To the geometry under the pointer: the corners, the edges and the surfaces of everything that is not moved.
    bool snap_vertex = true, snap_edge = false, snap_face = false;
    int snap_pixels = 14;          // how near the pointer has to be
    bool ground_probe = false;     // the ground a character would stand on is shown round the pointer
    int shared_mesh_choice = 0;    // entering a mesh other objects draw: 0 ask, 1 edit all, 2 its own mesh
    bool leaves_follow = true;     // a click on a tree's trunk takes the leaves over it as well
    bool keep_texture = true;      // points dragged in a mesh keep the picture in place instead of stretching it
    bool snap_weld = false;        // a point laid on a point of its own mesh becomes one with it
    bool show_seams = false;       // open edges, joined border points and gaps of the edited or selected mesh
    double seam_tolerance = 0.05;  // metres: a border point this near to another thing's point and not on it is a gap
    double step = 0.25;            // metres
    double angle_step = 15.0;      // degrees
    std::string selection_made;    // the model the last separate made (the panels and keys select it)
    bool ask_names = true;         // a new mesh asks for its name in a window first (off: the suggestion is taken)
    bool pick_game = true;         // a click may select the game's own pieces
    int keep_backups = 20;
    std::vector<Piece> pieces;
    std::optional<me::Vec3> cursor;  // the 3D cursor: what "about the cursor" means; none until it is put
    std::vector<ClipItem> clipboard;
    std::optional<me::ModelSource> placing;  // the next click on the world places this model
    std::string status;
    float lens = 1.0f;  // the view's projection distance over the game's

    Layers layers;
    // Mesh editing: the placed model whose mesh is open, what a click selects in it, and the selection.
    std::map<std::string, MeshSession> meshes;  // by file
    std::string edit_key;
    Element element = Element::Object;
    std::set<int> points, faces;
    std::set<mesh::Edge> edges;
    std::vector<me::Vec3> pending;  // the world points clicked so far by a tool that takes several
    Brush brush;
    bool paint_tiles = false;  // the paint tool lays the picture at the brush's density instead of fitting its part
    double primitive_size[3] = {2.0, 2.5, 2.0};  // width, height, depth of the next primitive
    int stairs_steps = 6;
    bool help = false;
    int isolate_room = 0;  // not 0: only the things of this room are shown; 0: every room of the map at once
    // A second folder the saved files are copied to after each save (the mod's working copy when the editor runs
    // on an installed copy); kept in the editor's own settings by mod, never in the mod.
    std::string sync_to;
    // The story the map is held and played in ("" the edited mod's own when it has one, "main" the game's), and
    // console commands run once the map stands in it (a mod's own chapter command sets its flags). By mod.
    NewMod new_mod = NewMod::None;  // the chosen mod is one the editor makes: planned, or on disk and not run yet
    std::string new_mod_name;
    std::string story;
    std::vector<std::string> start_commands;
    bool play_holds_events = true;  // Play from here: the map's own events stay off
    // The script mark being dragged for a look: where it would stand. Nothing is written; "copy as Lua" gives the
    // numbers.
    std::optional<me::Vec3> mark_preview;
    std::string mark_preview_key;
    bool compact = false;  // the panels stand folded along the edges
    std::string reveal;    // the key whose row the Scene panel scrolls to and opens its list for
};

State& state();
// The document of the loaded map; null while no mod is chosen.
me::Document* doc();

// --- actions (each a step of the undo list; the result's text says what happened) ---

Result<void> choose_mod(const std::string& id);
void select(std::vector<std::string> keys);
// Saves every changed document; `reload` reads the mods again so the running map takes the files.
Result<std::string> save_all(bool reload);
// Selection or the given keys.
Result<void> remove_keys(const std::vector<std::string>& keys);
Result<std::vector<std::string>> duplicate_keys(const std::vector<std::string>& keys, const me::Vec3& offset);
// The things as their mirror image across the world's axis (0 x, 1 y, 2 z), about the middle of them all or about
// `about`; one step of the undo list. A model of a map changes its "mirror", an editable mesh its points; across y
// a model of a map is made an editable mesh first.
Result<void> mirror_keys(const std::vector<std::string>& keys, int axis = 0, std::optional<me::Vec3> about = {});
void copy_keys(const std::vector<std::string>& keys);
// The game's pieces among `keys` as placed models of the mod, each where its piece stands: one step.
Result<std::vector<std::string>> copy_into_mod(const std::vector<std::string>& keys);
// `where` left out: each copy stands where its original does.
Result<std::vector<std::string>> paste_at(const std::optional<me::Vec3>& where);
void focus_on(const std::vector<std::string>& keys);
// The view from an axis: "top", "front", "side", or "free" for the lens of the game.
void set_view(const std::string& name);
void play_from(const me::Vec3& point);
void set_tool(Tool tool);
// One line: what the current tool expects of the pointer.
std::string tool_hint();

// --- shared by the editor's files (map_editor.cpp) ---

double snap_length(double metres);
double snap_angle(double degrees);
bool near_pointer(const Vec3& world, float pixels);
// The pointer is within so many pixels of the segment a-b on the screen.
bool near_pointer_line(const Vec3& a, const Vec3& b, float pixels);
std::optional<me::Vec3> pointer_on_level(double y);
// The parameter of the point of the line (point, axis) nearest to the pointer's ray.
std::optional<double> pointer_on_axis(const me::Vec3& point, const me::Vec3& axis);
// How a placed model stands: world = position + rotation * local (row-major), for a model at scale 1.
struct Frame {
    me::Vec3 position{};
    std::array<double, 9> rotation{1, 0, 0, 0, 1, 0, 0, 0, 1};
};
bool item_frame(const std::string& key, Frame* frame);
me::Vec3 frame_to_world(const Frame& f, const me::Vec3& local);
me::Vec3 frame_to_local(const Frame& f, const me::Vec3& world);
me::Vec3 frame_turn(const Frame& f, const me::Vec3& local_direction);
me::Vec3 frame_turn_back(const Frame& f, const me::Vec3& world_direction);
// The camera that looked before a reload is put back when the editor opens again.
void keep_camera_over_reload();
// Opens the chosen mod's document of the loaded map (again).
Result<void> reopen_document();

// A model's geometry where it stands: of a placed model of the document or of a piece of the game ("game:...").
struct WorldMesh {
    std::vector<me::Vec3> points;
    std::vector<std::array<int, 3>> triangles;
    std::vector<std::pair<int, int>> edges;
    bool mirrored = false;  // the placement mirrors it: its triangles face the other way round
};
// Kept until the model or its placement changes; null: not a model, or not read yet.
std::shared_ptr<const WorldMesh> world_mesh(const std::string& key);

// --- snapping to geometry (map_editor_snap.cpp) ---

struct SnapHit {
    me::Vec3 point{};
    me::Vec3 a{}, b{};          // the edge's ends (the point itself for the other kinds)
    me::Vec3 normal{0, -1, 0};  // of a surface, toward the viewer
    int kind = 0;               // 1 corner, 2 edge, 3 middle of an edge, 4 surface
    std::string of;             // whose
};
// What is not a place to snap to: the things moved, and the moved points of the mesh being edited.
struct SnapSkip {
    std::vector<std::string> keys;
    std::string mesh_key;
    const std::set<int>* points = nullptr;
};
// The geometry modes are on for this drag (V held turns them round).
bool geometry_snap_on();
// kinds: bits 1 corners, 2 edges, 4 surfaces; 0 takes the chosen modes.
std::optional<SnapHit> snap_under_pointer(const SnapSkip& skip, int kinds = 0);
std::optional<SnapHit> nearest_vertex(const me::Vec3& to, double within, const SnapSkip& skip);
void draw_snap_marker(Draw3D& d, const SnapHit& hit);
// Every corner of the things (a model's points, a floor's or a wall's).
std::vector<me::Vec3> corner_points(const std::vector<std::string>& keys);
std::optional<me::Vec3> nearest_on_screen(const std::vector<me::Vec3>& points, float within_pixels);
// How far down the first surface below a point is, the moved things left out.
std::optional<double> floor_below(const me::Vec3& from, const SnapSkip& skip);
Result<std::string> drop_to_floor(const std::vector<std::string>& keys);
// axis 0 x, 1 y, 2 z; mode 0 low side, 1 centre, 2 high side; the last key is what the others line up to.
Result<std::string> align_keys(const std::vector<std::string>& keys, int axis, int mode);
// Moves the things so that their corner nearest to `from` lands on the corner of anything else nearest to `to`.
Result<std::string> move_corner_to(const std::vector<std::string>& keys, const me::Vec3& from, const me::Vec3& to,
                                   double within);
json::Value seams_report(const std::string& key, double tolerance);
void draw_seams(Draw3D& d);
void draw_snap_rows();
// Laying an edge of the edited mesh on an edge of another thing: the next click names that edge.
void match_edge_wait(const std::string& key, const mesh::Edge& edge);
bool match_edge_waiting();
void match_edge_cancel();
bool match_edge_pick();
void draw_match_edge(Draw3D& d);

// --- meshes (map_editor_mesh.cpp) ---

// The picture on the faces, moved by hand (the Uv tool and the picture's view in the Textures panel). `faces`
// empty: the selected ones. shift in texels; about: a point of the picture (0..1), nothing: the faces' middle.
Result<std::string> uv_move(const std::string& key, std::vector<int> faces, const mesh::Uv& shift_texels,
                            double degrees, double scale, const std::optional<mesh::Uv>& about);
// The picture of `from` continued over the other faces across the seams they share.
Result<std::string> uv_continue_from(const std::string& key, int from, std::vector<int> faces);
// Each face straight on its own part of the picture again (no turn, no skew).
Result<std::string> uv_reset(const std::string& key, std::vector<int> faces);
// Opens the selected model's faces for the Uv tool (all of them when none is selected).
void start_uv_tool();
// The mesh being edited where it stands, point for point (edges are the faces' own).
std::shared_ptr<const WorldMesh> session_world_mesh(const std::string& key);
// Turns and moves the whole mesh so that its edge lies on the line from `a` to `b`, its first end on `a`.
Result<std::string> match_edge(const std::string& key, const mesh::Edge& edge, const me::Vec3& a, const me::Vec3& b);

// The session of the mesh a placed model draws; null when the model is not an editable mesh of the mod (no
// "<name>.mesh.json" beside its glb). Read from the mod on first use.
MeshSession* session_of(const std::string& key);
// The faces of this placed model are drawn, and taken by a click, from behind too (Layers::back_faces).
bool backs_shown(const std::string& key);
MeshSession* edit_session();  // of State::edit_key
// A new empty mesh of the mod placed at `at`; the key of its placed model.
Result<std::string> new_mesh(const me::Vec3& at, const std::string& name_hint);
// A copy of a placed model's or a game piece's geometry as an editable mesh of the mod, standing where the
// original stands; a placed model of the mod is replaced by it. The key of the new placed model.
Result<std::string> mesh_from_model(const std::string& key);
// Makes whatever model `key` names editable in its place, as one undo step: a placed model of the mod keeps its
// record and draws a mesh of the mod made of what it drew (scale and mirror put into the points); a glb of the mod
// gets its editable source; a piece of the game's cells gets a copy of the mod's and is hidden. The key to edit.
Result<std::string> make_editable(const std::string& key);
// Opens a model's mesh for editing, made editable first when it is not (Element::Object closes it).
Result<void> edit_mesh(const std::string& key, Element element);
void leave_mesh();
// Writes every changed mesh (glb and source), what they replace backed up first; the paths written.
Result<std::vector<std::string>> save_meshes();
bool meshes_dirty();
void forget_meshes();
// Draws the open sessions' meshes; the keys it drew (their files are not drawn by the usual way).
std::set<std::string> draw_sessions();
// The mesh tools' part of the overlay; true: the pointer is theirs this frame.
bool mesh_overlay(Draw3D& d);
// A click of the world while a mesh is edited or a mesh tool is chosen; true: taken.
bool mesh_pick(const Pick& pick);
void mesh_select_rectangle(float x0, float y0, float x1, float y1, bool add, bool remove);
void mesh_keys();
// Ends a tool of several clicks with the points clicked so far (Enter, or a double click).
void finish_shape();
// Undo or redo of the mesh being edited, else of the map's things; a step that changed both (separate, join) is
// taken back on both sides. The step's label.
std::string editor_undo(bool redo);
std::string mesh_undo();
std::string mesh_redo();
// Mesh actions the panels, the keys and the automation share. Each fails with a reason when nothing fits.
Result<void> mesh_action(const std::string& name);
// Faces between meshes and maps. The copied faces keep their places in the world, their pictures and coordinates;
// a paste puts their middle on the ground at `at`, into the mesh `key` or, with no key, as a new mesh of the mod.
// Each answers with a line for the status bar.
bool face_clip_filled();
void face_clip_clear();
Result<std::string> faces_copy(const std::string& key, const std::vector<int>& faces, bool cut);
Result<std::string> faces_paste(const std::string& key, const me::Vec3& at);
// The copied faces as a new model of the mod, its origin in their middle: where they were copied, or with their
// middle at `at`. The mesh is left and the model selected with the move tool.
Result<std::string> faces_paste_model(const std::optional<me::Vec3>& at);
// The same from the keys and panels: the name window first, at the 3D cursor when one is shown.
void paste_faces_named();
Result<std::string> faces_duplicate(const std::string& key, const std::vector<int>& faces);
// The faces become a new mesh of the mod standing as this one does.
Result<std::string> faces_separate(const std::string& key, const std::vector<int>& faces);
// The first model takes the others' faces in (each made editable first); the others are removed.
Result<std::string> meshes_join(const std::vector<std::string>& keys);
// The selected faces leave their mesh for the mesh of another placed model (made editable first), standing where
// they stand, with their pictures; their points within the weld distance of the target's become the target's. With
// no target they become a new mesh (faces_separate). One step of the undo list.
Result<std::string> faces_merge_into(const std::string& key, const std::vector<int>& faces, const std::string& target);
// Names. A mesh of the mod has one name: its files ("<mod>/<name>.glb" and the source beside it) and, cut to the
// engine's 8 characters, the model id of the records that draw it. The next new mesh takes the wished name (empty:
// one made from what it is made of); an action of the panels and keys that makes a new mesh asks for it in a small
// window first (State::ask_names), Esc there gives the action up.
void wish_mesh_name(const std::string& name);
bool makes_new_mesh(const std::string& key);
std::string suggest_mesh_name(const std::string& key);
void with_mesh_name(const char* title, const std::string& suggestion, std::function<void()> act, bool always = false);
// The menu of a right click over the picture (the look button let go without a turn).
void open_context_menu();
void draw_context_menu();
bool name_window_open();
// The rows of a panel that say a placed model's object name, model id and mesh file, and rename the mesh.
void draw_name_rows(const std::string& key);
void draw_name_window();
void open_mesh_named(const std::string& key, Element element);
void join_named(const std::vector<std::string>& keys);
// Combines the models into `main`, one of them: it keeps its name, mesh file, model id, record and origin.
Result<std::string> join_into(std::vector<std::string> keys, const std::string& main);
// Another name for the mesh a placed model draws: a new file and model id for every model that drew the old one,
// as one step of the undo list. The old files go, and the mod's other json files follow, with the next save.
Result<std::string> rename_mesh(const std::string& key, const std::string& name);
Result<std::vector<std::string>> finish_renames();
// The model of the mod (with_game: or the game's piece) a ray meets first; empty when none.
std::string model_on_ray(const me::Vec3& o, const me::Vec3& d, bool with_game);
// What is outside the box, or behind the plane (on the side its normal points away from), is cut off. World metres.
Result<std::string> mesh_crop_box(const std::string& key, const me::Vec3& lo, const me::Vec3& hi);
Result<std::string> mesh_crop_plane(const std::string& key, const me::Vec3& point, const me::Vec3& normal);
// The eyedropper along a ray of the world: the picture, its part and its density become the brush.
void take_brush(const me::Vec3& origin, const me::Vec3& direction);
// Every picture file below convert/textures of the game's data and the mod (the directories are read once).
const std::vector<std::string>& picture_files();
void draw_mesh_panel();
void draw_texture_panel();

// --- the editor's own windows (map_editor_ui.cpp) ---

void draw_toolbar();
void draw_status_bar();
void draw_layers_panel();
void draw_help_panel();
float toolbar_width();
// Where a panel stands when it first shows: beside the lists at the left (0), or at the lower right (1) with a size.
void place_panel(int column, float width, float height);
// Puts the files of a backup of the mod back (what they replace is backed up first) and reads them.
Result<void> restore_backup(const std::string& name);

// Where things are, for picking and for the tools' answers.
struct Box {
    me::Vec3 lo{}, hi{};
    bool known = false;
};
Box world_box(const std::string& key);
const Piece* find_piece(const std::string& key);
// The mesh of a source; null until it has been read (asked for at the next update).
const MeshInfo* mesh_info(const me::ModelSource& source);
// The same read at once (a file may be read).
MeshInfo mesh_info_now(const me::ModelSource& source);
me::ModelSource piece_source(const Piece& piece);
// Every model of a map's area file by "<ROOT>/<MODEL>"; empty until read (asked for at the next update).
std::vector<std::string> models_of_map(const std::string& map, std::string* area);
std::string area_of(const std::string& map);

// --- the map's and the scripts' things, rooms, the save target (map_editor_world.cpp) ---

// 0..1, rising and falling `Layers::pulse_speed` times a second; 1 while the pulse is off.
float pulse();
// The colour of what is selected, its opacity following pulse().
Color selected_color();
// A filled polygon over the picture through world points (skipped when a point is behind the camera).
void fill_polygon(const std::vector<Vec3>& points, const Color& color);
// "map:<kind>:<index>": a thing of the map overlays (an event, a door, a spawn, a script's mark, ...).
bool is_marker(const std::string& key);
std::optional<MapMarker> marker_of(const std::string& key);
// The Scene panel's lists of the map's and the scripts' things, by kind.
void draw_marker_tree(const char* filter);
void draw_marker_properties(const std::string& key);
// A click of the world on a mark of a layer that is on; true: taken.
bool marker_pick(const Pick& pick);
// The selected marker's tint and a script mark's drag preview; true: the pointer is taken this frame.
bool marker_overlay(Draw3D& d);
// Keeps the overlays' own selection and reach in step with the editor's.
void marker_update();
void draw_rooms_panel();
// The next (+1) or the previous (-1) room of the list: the camera flies there.
void step_room(int by);
// Every room of the map at once (the default), or only the one last flown to.
void show_all_rooms(bool all);
// False for a place outside the isolated room (always true while none is isolated).
bool room_shows(double x, double z);
// The folder saved to, the second folder and the generator warnings, in the main panel.
void draw_save_target();
// After a save: copies the files written (paths below the mod's root) to the second folder, what they replace
// there backed up first. The text to add to the save's report.
std::string sync_saved(const std::vector<std::string>& written);

// A model file below the mod's convert/models that nothing in the mod names (map_editor_unused.cpp).
struct UnusedModel {
    std::string file;                // "<mod>/<name>.glb" below convert/models/
    std::vector<std::string> files;  // below the mod's root: the .glb and the .mesh.json
    std::uintmax_t size = 0;
    long long time = 0;  // the newest write, seconds
    bool editor_made = false, has_glb = false;
    bool sure = false;  // proved unused; else listed apart and never cleaned without the user's own check
    std::string why;
};
std::vector<UnusedModel> scan_unused();
// Moves the files of these models ("<mod>/<name>.glb"), those still unused, into a backup's "unused" folder.
Result<std::string> clean_unused(const std::vector<std::string>& files);
// After a save: the editor's meshes that nothing names any more go the same way. What was said, empty for none.
Result<std::string> clean_unused_after_save();
void open_unused_window();
void draw_unused_window();
// A mesh several placed models draw (copies of one thing): how many draw the file, on every open map; a name for a
// copy of it; and the selected models moved to a copy of their mesh, one for all of them or one for each, so that
// editing them leaves the others alone. One step of the undo list.
int mesh_users(const std::string& file);
std::string suggest_unique_name(const std::string& file);
Result<std::string> make_unique(const std::vector<std::string>& keys, const std::string& name, bool each);
// Whether one of the things draws a mesh that something else draws too.
bool shares_mesh(const std::vector<std::string>& keys);
// The window that asks the new mesh's name (and, for several, one mesh or one each), and its drawing.
void ask_unique(const std::vector<std::string>& keys);
void draw_unique_window();
// Entering a mesh other objects draw: asks once whether all of them are edited or this one gets its own mesh; true
// when the question (or the remembered answer) took the entry over, `enter` is run by it.
bool shared_mesh_gate(const std::string& key, std::function<void()> enter);
// "this mesh is used by N objects", a button that selects them and one that makes the selected its own.
void draw_mesh_users_rows(const std::string& key);
// Called inside each of the editor's windows every frame: puts the window where the user left it in an earlier run
// and keeps where he moves or sizes it now. True: the window has a place of the user's, the default placing is not
// to touch it.
bool remember_window();
// Drops the kept places: the windows stand as a first run puts them.
void forget_windows();
// The story and the start commands of the chosen mod are applied: the map loads again in the story.
void apply_story();
void draw_story_rows();
// Every mod found, for the picker and --list-mods.
struct ModRow {
    std::string id, name;
    std::filesystem::path root;
    bool on = false;       // runs in this game
    int stories = 0;       // stories it declares
    bool has_map = false;  // it has data for the loaded map
};
std::vector<ModRow> mod_rows();
// Switches a mod that does not run on for this run; the game reads the mods and the map again.
Result<void> switch_mod_on(const std::string& id);
// With no mod chosen the editor plans a new one ("new_mod", "new_mod_2", ...) in the mods folder: the first edit
// writes its folder and mod.json, the first save switches it on for the run, so nothing is ever written into the
// game's own data.
void plan_new_mod();
void new_mod_update();
void new_mod_before_reload();
// A new id (the folder and the ids the editor wrote follow it) and name of the chosen mod.
Result<void> rename_mod(const std::string& new_id, const std::string& new_name);
void draw_mod_rename();
void keep_camera_over_reload();
void story_update(bool is_active);
// The colour (ImU32) a selected surface is drawn over with at this moment, by the pulse option.
unsigned pulse_fill();
// A fill over triangles of the world that ends where a surface stands before them, by the cells of the depth
// picture and not by whole triangles. `content` names what `build` gives (it is asked again only when that or the
// view changed); `slot` (0..9) keeps the picture. false: no depth picture, the caller draws the triangles itself.
bool fill_seen(int slot, std::uint64_t content, unsigned color,
               const std::function<void(std::vector<me::Vec3>&, std::vector<std::array<int, 3>>&)>& build);
std::uint64_t depth_generation();
// The pulse option, its speed and the outlines' switch: the same rows in the View section and in Layers.
void draw_pulse_options();
// The panels at their default sides: the layout "Reset layout" builds, and with `rebuild` the one built now.
void dock_default(bool rebuild);
// At the editor's start: the panels open as the last run left them, and the default docks on a first run.
void apply_saved_panels();
// Once a second: the interface settings are written when they have changed.
void keep_interface_settings();
void load_editor_settings();
void save_editor_settings();
// Takes a piece of the game's cells out of the picture (the mod's hidden_pieces.json; shown after the next save).
Result<void> hide_piece(const std::string& piece_key);
// Floors from the level faces and walls from the upright faces of the selection of the mesh being edited.
// `what`: 0 a floor from each level face and a wall from each upright one, 1 floors only, 2 walls only.
Result<std::string> collision_from_faces(int what = 0);

// map_editor_ground.cpp: the document's floors, walls and foliage in the running map as they are edited; ramps.
void push_solids();
// What the game holds differently from the document's collision (a height or a slope beyond a cell's numbers);
// empty when all of it plays as drawn.
std::string collision_left_out();
// "N floor(s), M wall(s) of the mod": the document's collision in numbers.
std::string collision_counts();
// The four corner heights of a floor: at (x0, z0), (x1, z0), (x1, z1), (x0, z1).
std::array<double, 4> ramp_corners(const me::Item& floor);
double ramp_height(const me::Item& floor, double x, double z);
// The height a character would stand at; nothing where there is no ground.
std::optional<double> ground_height(double x, double z);
void draw_ground_probe(Draw3D& d);
// A new floor of material 0 takes the material of the ground under it (or concrete): the player's height does not
// follow a floor of material 0.
void give_ground_material(const std::string& key);
// The knife (Tool::Cut): ends the line being cut, in a mesh or on a collision floor; false when there was none.
bool knife_end();
// The knife on a collision floor: a click on one (false: no floor under the ray), the end of its line (a lone point
// cuts across the floor there), and the picture of where the cut would go.
bool knife_floor_click(const me::Vec3& origin, const me::Vec3& dir);
bool knife_floor_end();
void draw_knife_floor(Draw3D& d);
void draw_ramp_rows(const me::Item& floor);
// Whether the ground just outside the edge a-b of the floor `but` is more than a step (0.5 m) lower, with no floor
// of the mod level with the edge there: a walker below would be lifted onto the floor. `turn`: +1 when the floor's
// outline turns the way that gives a positive area in x, z, else -1.
bool edge_over_lower_ground(const std::string& but, const me::Vec3& a, const me::Vec3& b, double turn);
// What the two side edges of a new ramp are (the Collision panel's choice): 0 a step, 1 a drop, 2 closed.
int new_ramp_sides();
// One floor with a slope through the selected faces of the open mesh (the treads of stairs).
Result<std::string> ramp_from_faces();
// Puts the view where a fixed camera of the mod stands, looking where it looks.
Result<void> look_through(const std::string& key);
// The file names a generator says it writes: "<file>" -> the script.
std::vector<std::pair<std::string, std::string>> generated_files();

// --- automation (map_editor_tools.cpp) ---

std::vector<sh::devtools::mcp::Tool> tool_table();
// Runs a tool by name. Nothing: its answer is a picture of a later frame, given with finish_tool.
std::optional<sh::devtools::mcp::ToolResult> run_tool(const std::string& name, const json::Value& arguments);
// Once a frame: the automation server and the shot a tool waits for.
void automation_update();
// "listening on 127.0.0.1:8765, 12 requests" or empty when the server is off.
std::string automation_status();

// The collision tools (map_editor_floor.cpp): floors of any outline shaped by their corners, walls as chains.
// A floor's corners: its outline, or its rectangle's at the heights of its ramp.
std::vector<me::Vec3> floor_corners(const me::Item& floor);
// Where a ray meets a floor of an outline (the distance along it, or below 0).
double ray_floor(const me::Item& floor, const me::Vec3& o, const me::Vec3& d, me::Vec3* at = nullptr);
void draw_floor_outline(Draw3D& d, const me::Item& floor, bool selected);
// The corner handles of the selected floor and the marks of the collision tools; true: a handle took the click.
bool floor_overlay(Draw3D& d);
bool floor_pick(const Pick& pick);
// The corners clicked by the floor tool become a floor (two: a rectangle).
void floor_finish(const std::vector<me::Vec3>& points);
// The points drawn by the wall tool continue the wall that asked for it; false: no wall asked.
bool wall_extend_take(const std::vector<me::Vec3>& points);
// The knife on the selected floor's edge or wall's line: a new corner there.
bool collision_knife_click();
void draw_collision_panel();
// A number that makes the edits of one drag one step of the undo list.
int next_gesture();
// Whether the thing's layer is shown (the Layers panel). What is hidden is not clicked, framed or snapped to in
// the picture; the Scene list still selects it. `layer_switch`: the tick of its layer, or null for a kind without.
bool layer_shows(const me::Item& it);
bool model_drawn(const me::Item& it);
bool* layer_switch(me::Kind kind);

// Collision from the faces of models (map_editor_colgen.cpp). `apply` false only shows what was found, each piece
// with a tick; true makes the kinds the options name in one step of the undo list, in place of what the same model
// gave before ("<model>_auto_..."), next to what was marked as kept ("<model>_kept_..."). `selected_faces`: of the
// faces selected in the mesh editor instead of whole models.
Result<std::string> collision_from_models(const std::vector<std::string>& keys,
                                          const sh::devtools::collision_gen::Options& options, bool apply,
                                          bool selected_faces = false);
sh::devtools::collision_gen::Options& collision_options();
// Opens the Collision panel with the pieces found on the selected models (in the mesh editor: on the selected faces).
void colgen_open();
// Draws what was found; true when a click switched a piece.
bool colgen_overlay(Draw3D& d);
// The rows of the Collision panel while models are selected, and the mark of a floor or wall made from a model.
void colgen_rows();
void colgen_keep_row(const me::Item& it);

// Room areas and weather zones (map_editor_weather.cpp).
// Opens the window that asks the name and the room number of a new room area round a point.
void ask_room_area(const me::Point& at);
// The next two clicks on the map are the corners of a new weather zone; its name is asked then.
void arm_weather_zone();
// true: the click was a corner of a new zone or an end of an opening.
bool weather_pick(const Pick& pick);
void weather_overlay(Draw3D& d);
// A room area or a weather zone as a box with its name.
void draw_area_item(Draw3D& d, const me::Item& it, bool selected, const Color& colour);
void draw_weather_item(Draw3D& d, const me::Item& it, bool selected);
// The rows of the selected room area or weather zone: name, room or kind, edges, heights, flags, openings.
void area_rows(const me::Item& it);
// The game's weather zones are the document's while the editor is on.
void push_weather_zones();

// --- the camera zones of a mod (map_editor_camera.cpp) ---

// Where a camera stands and looks: metres, degrees; pitch + looks down, as the editor's view.
struct CameraShot {
    me::Vec3 eye{};
    double yaw = 0.0, pitch = 0.0;
};
// A zone of the mod over the rectangle (min x, max x, min z, max z) with the behaviour of a preset: "street" (follows
// behind), "room" (from the corner nearest to the shot's eye, turning to the character), "rail" (along the middle
// line), "shot" (stands and looks as `shot`). `ground`: the height of the ground there; `shot`: nothing is the
// editor's view; `name`: empty takes the next free one. The new key.
Result<std::string> add_camera_preset(const std::string& preset, const std::array<double, 4>& zone, double ground,
                                      const std::string& name, const std::optional<CameraShot>& shot);
// The camera zones of the map itself, in their order.
struct GameCameraRow {
    int index = 0;
    std::array<double, 4> zone{};  // min x, max x, min z, max z
    std::string words;
};
std::vector<GameCameraRow> game_camera_rows();
// A zone of the mod with every number of the map's zone `index`; `to`: its middle goes there (x, z) and its heights
// go with the ground. The new key.
Result<std::string> copy_game_camera(int index, const std::optional<me::Point>& to, const std::string& name);
// The next two clicks on the map are the corners of a new zone; a window then asks its name and its preset.
void arm_camera_zone();
bool camera_pick(const Pick& pick);
// The window, the corners clicked so far and the handles of the selected zone; true: a handle took the click.
bool camera_overlay(Draw3D& d);
void draw_camera_item(Draw3D& d, const me::Item& it, bool selected);
void camera_rows(const me::Item& it);
void camera_panel_rows();
// The document's zones to the game, when the document has changed.
void push_cameras();
// The look through the game's camera for a character standing at `at` and facing `facing` degrees: the player is put
// there, the game runs until its camera rests and the view goes where that camera is. camera_update() runs it, once
// a frame.
Result<void> camera_preview(const me::Vec3& at, double facing);
void camera_update();
// Back to the view the editor had.
void camera_preview_end();
// A play starting while the look is on starts with its character: true and the place when it was on (it ends).
bool camera_preview_place(me::Vec3* at, double* facing);
struct CameraPreviewState {
    bool on = false, settled = false;
    bool zones_unused = false;  // the game's camera style is not the classic one: it does not run on zones
    me::Vec3 at{}, eye{};
    double facing = 0.0, yaw = 0.0, pitch = 0.0;
    std::string zone, problem;
};
CameraPreviewState camera_preview_state();
// The place a click of a drawing tool means: the mesh point or the clicked corner near the pointer, else the surface.
std::optional<me::Vec3> tool_click_point(const Pick& pick);
// Of the selection, the keys of the document's things (not the game's pieces or the marks).
std::vector<std::string> selected_things();

// The keys of a list (map_editor_list.cpp), the same in every list of the editor and only while the list's own
// window has the keyboard: Up and Down step, PageUp and PageDown jump a page, Home and End go to the ends, letters
// jump to the first row that starts with them (where names are given), Enter is the list's main action.
struct ListKeys {
    int index = -1;  // the row the keys moved to, or -1
    bool enter = false;
};
// A list of `count` rows of one height (a clipped one): asked inside the list's window before its rows.
ListKeys list_keys(int count, int current, const std::function<std::string(int)>& name = {});
// Any other list: list_begin inside its window, list_row after each row (true: the keys chose this row, do what a
// click on it does), list_end after the rows (true: Enter on the selected row).
void list_begin(bool letters = false);
bool list_row(bool selected, const std::string& name = {});
bool list_end();
// Asked inside the list's window when a row opens another window (a preview): the keys stay with the list.
void list_keep_focus();
// A list has the keyboard: the view's own arrows and pages wait. With a letter typed at a list that reads letters.
bool view_flies();
bool list_holds_keys();
bool list_takes_letter();

}  // namespace sh::tools::mapedit
