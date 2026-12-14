// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The editable mesh of the map editor (docs/modding/map-editor.md, "Meshes"): points, polygons with a texture
// coordinate at every corner, and the materials they draw with. A mod keeps such a mesh as two files side by side:
// `<name>.glb`, which the game draws (a mod's own model: metres, +Y up), and `<name>.mesh.json`, the editable source
// the glb is written from, which keeps the polygons whole. Everything here is plain data and functions on it: the
// editor's tools, the console and the automation server all call these, and the unit tests drive them without a
// window.
//
// Units: metres in the game's axes (x right, y down, z forward), in the mesh's own space. A face is seen from the
// side its normal() points to, as the game's own geometry is: the other side is not drawn.

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "formats/common/status.h"

namespace sh::devtools::meshedit {

using Vec3 = std::array<double, 3>;
using Uv = std::array<double, 2>;
using Edge = std::pair<int, int>;  // point indices, the lower first

struct Material {
    std::string texture;  // gamedata path of the picture ("convert/textures/BG/X.png"); empty: white
    int palette = -1;     // the picture's palette as the game's own models name it (-1: none)
    // The coordinates are the game's texel centres (a material taken from the game's geometry): the picture is not
    // repeated and each triangle samples only its own part of the page.
    bool texel_center = false;
    bool semi_transparent = false;
    int abr = -1;  // the game's blend mode 0..3 of a semi-transparent material (-1: the default)
    bool operator==(const Material&) const = default;
};

struct Face {
    std::vector<int> v;  // points, three or more
    std::vector<Uv> uv;  // one per corner
    int material = -1;   // index into Mesh::materials, -1 none
    bool double_sided = false;
    bool operator==(const Face&) const = default;
};

struct Mesh {
    std::vector<Vec3> points;
    std::vector<Face> faces;
    std::vector<Material> materials;
    bool operator==(const Mesh&) const = default;
};

Edge edge_of(int a, int b);
Vec3 face_normal(const Mesh& m, int face);  // unit; zero for a face without area
Vec3 face_centre(const Mesh& m, int face);
double face_area(const Mesh& m, int face);
// Corner triples of a face (a fan from its first corner).
std::vector<std::array<int, 3>> triangulate(const Face& f);
std::vector<Edge> edges(const Mesh& m);
std::set<int> points_of_faces(const Mesh& m, const std::vector<int>& faces);
std::set<int> points_of_edges(const std::vector<Edge>& edges);
// The faces that hold both points of an edge.
std::vector<int> faces_of_edge(const Mesh& m, Edge e);
// The index of an equal material, added when there is none.
int material_index(Mesh& m, const Material& material);

// --- making ---

// A polygon through `points` (three or more); a point within `weld` of an existing one reuses it. The new face.
Result<int> add_polygon(Mesh& m, const std::vector<Vec3>& points, int material = -1, double weld = 1e-4);
// A level rectangle seen from above, its middle at `centre`.
int add_quad(Mesh& m, const Vec3& centre, double size_x, double size_z, int material = -1);
// An upright rectangle from `a` to `b` on the ground (x, z), `height` up from a's y; seen from the left of a -> b.
int add_plane(Mesh& m, const Vec3& a, const Vec3& b, double height, int material = -1);
// A box standing on `foot` (the middle of its bottom); six faces seen from outside. The new faces.
std::vector<int> add_box(Mesh& m, const Vec3& foot, double size_x, double height, double size_z, int material = -1);
// Stairs rising toward +z from `foot` (the middle of the first step's front edge at the ground).
std::vector<int> add_stairs(Mesh& m, const Vec3& foot, double width, double step_depth, double step_height, int steps,
                            int material = -1);
// Upright rectangles along a line of ground points, each `height` up.
std::vector<int> add_wall_strip(Mesh& m, const std::vector<Vec3>& line, double height, int material = -1);

// --- changing ---

void translate(Mesh& m, const std::set<int>& points, const Vec3& by);
// p = pivot + matrix * (p - pivot), the matrix row-major.
void transform(Mesh& m, const std::set<int>& points, const std::array<double, 9>& matrix, const Vec3& pivot);
std::array<double, 9> rotation_about(int axis, double degrees);
// Moves the faces `by` on points of their own and closes the gap with side faces along the border of the set. The
// side faces.
std::vector<int> extrude_faces(Mesh& m, const std::vector<int>& faces, const Vec3& by);
// A new face from each edge to its copy moved `by`. The new faces; `moved` gets the copies of the edges.
std::vector<int> extrude_edges(Mesh& m, const std::vector<Edge>& edges, const Vec3& by,
                               std::vector<Edge>* moved = nullptr);
// A point on the edge at `t` (0 at the lower index), put into every face that has the edge. The new point.
Result<int> split_edge(Mesh& m, Edge e, double t = 0.5);
// Cuts a face in two between two of its points that are not neighbours. The new face.
Result<int> split_face(Mesh& m, int face, int point_a, int point_b);
// The knife: cuts the faces between two points of the mesh along the plane through both and `eye` (the straight
// line an eye there sees between them), putting a point on every edge crossed. Texture coordinates are interpolated.
// The number of faces cut; 0 when the way from one to the other leaves the mesh.
int knife(Mesh& m, int from, int to, const Vec3& eye);
// The points become one (at `at`, or their middle); faces left with fewer than three points go. The point kept.
Result<int> merge_points(Mesh& m, const std::set<int>& points, std::optional<Vec3> at = std::nullopt);
// The groups of two or more points that lie within `distance` of each other (a chain counts: a near b near c is one
// group), each in rising order, the groups by their first point. `among`: only these points are looked at (empty:
// all). Points no face uses are not counted.
std::vector<std::vector<int>> close_points(const Mesh& m, double distance, const std::set<int>& among = {});
// Where the one point of a welded group stands: the middle of the group, or where its first point stood.
enum class WeldAt { Middle, First };
// Makes each group of points one point. Faces left with fewer than three points go, and so does a face that became
// a copy of an earlier one (the same points the same way round). The coordinates of the pictures stay with the
// corners of the faces, so the picture does not change. Points are renumbered. How many points went.
int weld_groups(Mesh& m, const std::vector<std::vector<int>>& groups, WeldAt at = WeldAt::Middle);
// Merges every group of points nearer than `distance` (close_points, each onto its first). How many points went.
int weld(Mesh& m, double distance);
// Sews what was added to what was there: a point from `first_new` on that lies within `distance` of an older point
// becomes that point (the nearest). The coordinates of the pictures stay with the faces. How many points went.
int weld_onto(Mesh& m, int first_new, double distance);
void flip(Mesh& m, const std::vector<int>& faces);
void remove_faces(Mesh& m, std::vector<int> faces);
// The points and every face that uses one of them.
void remove_points(Mesh& m, const std::set<int>& points);
// Drops the points no face uses.
void compact(Mesh& m);
// The chosen faces as a mesh of their own: their points and only the materials they use.
Mesh extract_faces(const Mesh& m, const std::vector<int>& faces);
// Adds the faces of `other` with points of their own and its materials found or added; the new faces.
std::vector<int> append(Mesh& m, const Mesh& other);
// Cuts the mesh by the plane through `point` and removes what lies on the side `normal` points away from; a face
// the plane crosses keeps its part in front, its texture coordinates cut with it. The number of faces changed.
int clip_plane(Mesh& m, const Vec3& point, const Vec3& normal);
// Keeps what is inside the box, cutting the faces that cross its sides.
int clip_box(Mesh& m, const Vec3& lo, const Vec3& hi);
void set_double_sided(Mesh& m, const std::vector<int>& faces, bool on);
void set_material(Mesh& m, const std::vector<int>& faces, int material);

// Cuts each of the faces into smaller ones with `cuts` new points on every edge: a quad into a grid of quads, a
// triangle into small triangles, another polygon into a fan about its middle. A neighbour that is not cut gets the
// new points of the shared edge, so no gap opens. Texture coordinates are interpolated: the picture stays. The faces
// that stand in place of the cut ones.
std::vector<int> subdivide_faces(Mesh& m, const std::vector<int>& faces, int cuts = 1);
// A new point at `at` (taken onto the face) with the face cut into triangles about it. The new point.
Result<int> poke_face(Mesh& m, int face, const Vec3& at);
// A cut round the ring of quads the edge belongs to: every edge of the ring gets a point at `t` and each quad is cut
// between them. `only`: the ring is walked no farther than the edges given (a cut between two chosen edges). The
// new points.
Result<std::vector<int>> loop_cut(Mesh& m, Edge start, double t = 0.5, const std::set<Edge>* only = nullptr);

// Where the picture lies on the faces that have moving and standing points both: kept before the points move,
// applied after, it gives the moved corners the coordinates their new place has in the face's own lay-out (the
// picture keeps its size and place, the face shows more or less of it) instead of stretching the picture.
struct UvKeep {
    struct Lay {
        int face = -1;
        Vec3 origin{};
        Uv at{};
        Vec3 along_u{}, along_v{};
    };
    std::vector<Lay> faces;
};
UvKeep uv_keep(const Mesh& m, const std::set<int>& moving);
void uv_keep_apply(Mesh& m, const UvKeep& kept, const std::set<int>& moving);

// --- selecting ---

// Every face reachable from `seed` over shared points.
std::vector<int> linked_faces(const Mesh& m, const std::vector<int>& seed);
// `faces` and the faces that share a point with them.
std::vector<int> grow_faces(const Mesh& m, const std::vector<int>& faces);

struct RayHit {
    int face = -1;
    double t = 0.0;  // along the ray
};
// The nearest face the ray meets, from either side; `front_only`: only faces seen from the ray's side (a face of
// two sides is seen from both).
std::optional<RayHit> ray_faces(const Mesh& m, const Vec3& origin, const Vec3& direction, bool front_only = false);

// --- texture coordinates ---

// Lays the faces flat on the picture at `texels_per_metre`: along the face, level lines of the picture level in the
// world (a wall's picture stands upright, a floor's runs along x and z). `width`, `height`: the picture's size.
void uv_planar(Mesh& m, const std::vector<int>& faces, double texels_per_metre, int width, int height,
               Uv offset = {0, 0});
// The same lay-out stretched so the face exactly fills the rectangle of the picture.
void uv_fit(Mesh& m, int face, Uv lo, Uv hi);
// Each face about the middle of its own coordinates: quarter turns, mirrors, then the shift.
void uv_transform(Mesh& m, const std::vector<int>& faces, Uv shift, int quarter_turns, bool mirror_u, bool mirror_v);
// The faces' coordinates as one piece: turned by `degrees` and scaled about the point `about` of the picture, then
// shifted. Done in texels of a width x height picture, so a turn keeps the shapes on a picture that is not square.
void uv_affine(Mesh& m, const std::vector<int>& faces, Uv shift, double degrees, double scale, Uv about, int width,
               int height);
// Continues the picture of the face `from` over those of `faces` that touch it, and on through them: each is
// unfolded about the shared edge into the plane of the face it touches and takes the coordinates and the material
// that plane gives, so the pattern runs across the seam unbroken. How many faces were reached.
int uv_continue(Mesh& m, int from, const std::vector<int>& faces);
// Texels of the picture per metre of the face (0 for a face without area or coordinates).
double texel_density(const Mesh& m, int face, int width, int height);
// The rectangle of the picture a face covers.
void uv_bounds(const Mesh& m, int face, Uv* lo, Uv* hi);

// --- files ---

inline constexpr std::string_view kSourceSuffix = ".mesh.json";
std::string write_source(const Mesh& m);
Result<Mesh> read_source(std::string_view text);
// The mesh as a glb the game reads as a mod's own model (metres, +Y up). A material of a game picture carries the
// importer's keys the engine draws it by.
std::vector<std::uint8_t> write_glb(const Mesh& m, std::string_view name);

// --- undo ---

// Whole-mesh steps: small meshes, simple and exact.
class History {
public:
    History() = default;
    explicit History(Mesh mesh) : mesh_(std::move(mesh)) {}
    const Mesh& mesh() const { return mesh_; }
    // The mesh to change; the state before is kept as a step. Steps of one drag (`gesture` the same, not 0) fold.
    Mesh& edit(std::string label, int gesture = 0);
    // Takes back the step in progress when an edit failed half way.
    void cancel();
    std::string undo_label() const { return undo_.empty() ? std::string() : undo_.back().label; }
    std::string redo_label() const { return redo_.empty() ? std::string() : redo_.back().label; }
    bool can_undo() const { return !undo_.empty(); }
    bool can_redo() const { return !redo_.empty(); }
    std::string undo();
    std::string redo();
    bool dirty() const { return revision_ != saved_; }
    void mark_saved() { saved_ = revision_; }
    std::uint32_t revision() const { return revision_; }

private:
    struct Step {
        std::string label;
        int gesture = 0;
        Mesh mesh;
        std::uint32_t revision = 0;
    };
    Mesh mesh_;
    std::vector<Step> undo_, redo_;
    std::uint32_t revision_ = 0, saved_ = 0, counter_ = 0;
};

}  // namespace sh::devtools::meshedit
