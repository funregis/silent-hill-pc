// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The map editor's editable mesh (engine/devtools/mesh_edit.h): its operations, its source file and the glb the
// game reads back.

#include "engine/devtools/mesh_edit.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <span>

#include "framework/sh_test.h"
#include "render/scene/area_cells.h"

namespace me = sh::devtools::meshedit;

namespace {
bool near(double a, double b, double eps = 1e-6) { return std::abs(a - b) < eps; }
}  // namespace

SH_TEST(mesh_edit_primitives_face_outward) {
    me::Mesh m;
    const int quad = me::add_quad(m, {1, 0, 2}, 2, 4);
    SH_CHECK(m.points.size() == 4 && m.faces.size() == 1);
    SH_CHECK(near(me::face_normal(m, quad)[1], -1.0));  // up is -y
    SH_CHECK(near(me::face_area(m, quad), 8.0));
    const std::vector<int> box = me::add_box(m, {10, 0, 10}, 2, 3, 2);
    SH_CHECK(box.size() == 6);
    for (const int f : box) {
        const me::Vec3 n = me::face_normal(m, f), c = me::face_centre(m, f);
        SH_CHECK(n[0] * (c[0] - 10) + n[1] * (c[1] + 1.5) + n[2] * (c[2] - 10) > 0.9);
    }
    const std::vector<int> stairs = me::add_stairs(m, {20, 0, 0}, 1, 0.3, 0.2, 4);
    SH_CHECK(stairs.size() == 8);
    const std::vector<int> strip = me::add_wall_strip(m, {{0, 0, 0}, {2, 0, 0}, {2, 0, 2}}, 2.5);
    SH_CHECK(strip.size() == 2);
    SH_CHECK(!me::add_polygon(m, {{0, 0, 0}, {1, 0, 0}}));
    SH_CHECK(!me::add_polygon(m, {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}}));
}

SH_TEST(mesh_edit_extrude_split_merge) {
    me::Mesh m;
    const int quad = me::add_quad(m, {0, 0, 0}, 2, 2);
    const std::vector<int> sides = me::extrude_faces(m, {quad}, {0, -1, 0});
    SH_CHECK(sides.size() == 4 && m.points.size() == 8 && m.faces.size() == 5);
    SH_CHECK(near(me::face_centre(m, quad)[1], -1.0));
    for (const int f : sides) SH_CHECK(std::abs(me::face_normal(m, f)[1]) < 1e-9 && near(me::face_area(m, f), 2.0));

    // An edge split puts the point into both faces that share it.
    const me::Edge e = me::edge_of(m.faces[quad].v[0], m.faces[quad].v[1]);
    SH_CHECK(me::faces_of_edge(m, e).size() == 2);
    const auto point = me::split_edge(m, e, 0.5);
    SH_CHECK(point && m.faces[quad].v.size() == 5);
    // A cut between two points of the face makes two faces of the same area in sum.
    const auto cut = me::split_face(m, quad, point.value(), m.faces[quad].v[3]);
    SH_CHECK(cut);
    SH_CHECK(near(me::face_area(m, quad) + me::face_area(m, cut.value()), 4.0));
    SH_CHECK(!me::split_face(m, quad, m.faces[quad].v[0], m.faces[quad].v[1]));

    // Edges extrude into new faces.
    me::Mesh strip;
    const int base = me::add_quad(strip, {0, 0, 0}, 2, 2);
    std::vector<me::Edge> moved;
    const std::vector<int> made =
        me::extrude_edges(strip, {me::edge_of(strip.faces[base].v[0], strip.faces[base].v[1])}, {0, -2, 0}, &moved);
    SH_CHECK(made.size() == 1 && moved.size() == 1 && strip.points.size() == 6);
    SH_CHECK(near(me::face_area(strip, made[0]), 4.0));

    // Merging two points of a quad leaves a triangle; merging three kills it.
    me::Mesh tri;
    const int q = me::add_quad(tri, {0, 0, 0}, 2, 2);
    SH_CHECK(me::merge_points(tri, {tri.faces[q].v[0], tri.faces[q].v[1]}));
    SH_CHECK(tri.faces.size() == 1 && tri.faces[0].v.size() == 3);
    me::Mesh two;
    me::add_quad(two, {0, 0, 0}, 2, 2);
    me::add_quad(two, {2, 0, 0}, 2, 2);
    SH_CHECK(two.points.size() == 8);
    SH_CHECK(me::weld(two, 1e-3) == 2 && two.points.size() == 6 && two.faces.size() == 2);
    SH_CHECK(me::linked_faces(two, {0}).size() == 2);
    me::remove_faces(two, {0});
    SH_CHECK(two.faces.size() == 1);
    me::compact(two);
    SH_CHECK(two.points.size() == 4);
}

SH_TEST(mesh_edit_knife_cuts_every_face_between_two_points) {
    // Three quads in a row along x (a strip 6 x 2 at y = 0); a cut from a point on the first's outer edge to one on
    // the last's, seen from above, crosses both inner edges.
    me::Mesh m;
    m.points = {{0, 0, 0}, {2, 0, 0}, {4, 0, 0}, {6, 0, 0}, {0, 0, 2}, {2, 0, 2}, {4, 0, 2}, {6, 0, 2}};
    for (int i = 0; i < 3; ++i) {
        me::Face f;
        f.v = {i, i + 1, i + 5, i + 4};
        f.uv = {{i * 0.25, 0.0}, {(i + 1) * 0.25, 0.0}, {(i + 1) * 0.25, 1.0}, {i * 0.25, 1.0}};
        m.faces.push_back(f);
    }
    const double area = me::face_area(m, 0) + me::face_area(m, 1) + me::face_area(m, 2);
    const int a = me::split_edge(m, me::edge_of(0, 4), 0.5).value();
    const int b = me::split_edge(m, me::edge_of(3, 7), 0.5).value();
    SH_CHECK(me::knife(m, a, b, {3, -10, 1}) == 3);
    SH_CHECK(m.faces.size() == 6 && m.points.size() == 12);
    double sum = 0.0;
    for (int f = 0; f < 6; ++f) sum += me::face_area(m, f);
    SH_CHECK(near(sum, area));
    // The new points stand on the line, with the picture's coordinates between their neighbours'.
    for (std::size_t i = 10; i < 12; ++i) SH_CHECK(near(m.points[i][2], 1.0) && near(m.points[i][1], 0.0));
    for (const me::Face& f : m.faces)
        for (std::size_t k = 0; k < f.v.size(); ++k)
            if (f.v[k] >= 8) SH_CHECK(near(f.uv[k][1], 0.5));
    // Points with nothing between them but air: nothing is cut.
    me::Mesh two;
    (void)me::add_quad(two, {0, 0, 0}, 1, 1);
    (void)me::add_quad(two, {10, 0, 0}, 1, 1);
    SH_CHECK(me::knife(two, 0, 5, {5, -10, 0}) == 0 && two.faces.size() == 2);
}

SH_TEST(mesh_edit_welds_groups_of_close_points) {
    // Two quads side by side share an edge in place but not in points; a third lies exactly on the first.
    me::Mesh m;
    me::add_quad(m, {0, 0, 0}, 2, 2);
    me::add_quad(m, {2, 0, 0}, 2, 2);
    m.points[4][0] += 0.0004;  // one of the second quad's points on the seam, a little off
    const int first_copy = static_cast<int>(m.points.size());
    me::add_quad(m, {0, 0, 0}, 2, 2);
    const std::vector<me::Uv> uv_before = m.faces[1].uv;
    SH_CHECK(m.points.size() == 12 && m.faces.size() == 3);
    // Exactly coincident points only: the copy's four pairs, and the seam point that was not moved.
    SH_CHECK(me::close_points(m, 0.0).size() == 4);
    const auto groups = me::close_points(m, 0.001);
    SH_CHECK(groups.size() == 4);
    std::size_t in_groups = 0;
    for (const auto& g : groups) in_groups += g.size();
    SH_CHECK(in_groups == 10);  // two groups of three (seam and copy), two of two
    // Only among chosen points: the copy's points alone have nothing near among themselves.
    std::set<int> copy_only;
    for (int p = first_copy; p < first_copy + 4; ++p) copy_only.insert(p);
    SH_CHECK(me::close_points(m, 0.001, copy_only).empty());
    // One group welded: two points fewer where three stood, no face lost yet.
    me::Mesh one = m;
    const auto three = std::find_if(groups.begin(), groups.end(), [](const auto& g) { return g.size() == 3; });
    SH_CHECK(three != groups.end());
    SH_CHECK(me::weld_groups(one, {*three}) == 2 && one.faces.size() == 3);
    // All of them: 6 points stay, the copy of the first quad goes as a face drawn twice, the pictures stay.
    SH_CHECK(me::weld_groups(m, groups, me::WeldAt::First) == 6);
    SH_CHECK(m.points.size() == 6 && m.faces.size() == 2);
    SH_CHECK(m.faces[1].uv == uv_before);
    SH_CHECK(me::close_points(m, 0.001).empty());
    // No edge is left with one face only along the seam: the two quads are linked.
    SH_CHECK(me::linked_faces(m, {0}).size() == 2);
    // The middle: two points 0.002 apart meet halfway.
    me::Mesh mid;
    me::add_quad(mid, {0, 0, 0}, 2, 2);
    me::add_quad(mid, {2.002, 0, 0}, 2, 2);
    const auto pairs = me::close_points(mid, 0.01);
    SH_CHECK(pairs.size() == 2);
    SH_CHECK(me::weld_groups(mid, pairs, me::WeldAt::Middle) == 2);
    bool halfway = false;
    for (const me::Vec3& p : mid.points) halfway = halfway || near(p[0], 1.001);
    SH_CHECK(halfway);
}

SH_TEST(mesh_edit_weld_onto_sews_new_points_to_old_ones_only) {
    me::Mesh m;
    (void)me::add_quad(m, {0, 0, 0}, 2, 2);
    me::Mesh other;
    (void)me::add_quad(other, {2.004, 0, 0}, 2, 2);
    const int first = static_cast<int>(m.points.size());
    const std::vector<int> made = me::append(m, other);
    const std::vector<me::Uv> uv = m.faces[static_cast<std::size_t>(made[0])].uv;
    SH_CHECK(m.points.size() == 8);
    SH_CHECK(me::weld_onto(m, first, 0.01) == 2);
    SH_CHECK(m.points.size() == 6 && m.faces.size() == 2);
    SH_CHECK(m.faces[1].uv == uv);
    SH_CHECK(me::weld_onto(m, static_cast<int>(m.points.size()), 0.01) == 0);
}

SH_TEST(mesh_edit_subdivide_poke_loop_keep_the_picture) {
    // Two quads side by side; the first is cut 2 x 2 times: 9 quads, and the neighbour takes the two new points.
    me::Mesh m;
    m.points = {{0, 0, 0}, {3, 0, 0}, {3, 0, 3}, {0, 0, 3}, {6, 0, 0}, {6, 0, 3}};
    me::Face a, b;
    a.v = {0, 1, 2, 3};
    a.uv = {{0, 0}, {0.5, 0}, {0.5, 1}, {0, 1}};
    b.v = {1, 4, 5, 2};
    b.uv = {{0.5, 0}, {1, 0}, {1, 1}, {0.5, 1}};
    m.faces = {a, b};
    // The picture's place by the point: u = x / 6, v = z / 3 everywhere, before and after.
    const auto picture_kept = [](const me::Mesh& mesh) {
        for (const me::Face& f : mesh.faces)
            for (std::size_t i = 0; i < f.v.size(); ++i) {
                const me::Vec3& p = mesh.points[static_cast<std::size_t>(f.v[i])];
                if (!near(f.uv[i][0], p[0] / 6.0) || !near(f.uv[i][1], p[2] / 3.0)) return false;
            }
        return true;
    };
    const double area = me::face_area(m, 0) + me::face_area(m, 1);
    const std::vector<int> made = me::subdivide_faces(m, {0}, 2);
    SH_CHECK(made.size() == 9 && m.faces.size() == 10);
    SH_CHECK(m.faces[1].v.size() == 6);
    SH_CHECK(picture_kept(m));
    double sum = 0.0;
    for (std::size_t f = 0; f < m.faces.size(); ++f) sum += me::face_area(m, static_cast<int>(f));
    SH_CHECK(near(sum, area));
    // A triangle into four, a point into a face.
    me::Mesh t;
    t.points = {{0, 0, 0}, {6, 0, 0}, {0, 0, 3}};
    me::Face tri;
    tri.v = {0, 1, 2};
    tri.uv = {{0, 0}, {1, 0}, {0, 1}};
    t.faces = {tri};
    SH_CHECK(me::subdivide_faces(t, {0}, 1).size() == 4 && picture_kept(t));
    const auto poked = me::poke_face(t, 0, {1.0, 0.5, 0.5});
    SH_CHECK(poked && near(t.points[static_cast<std::size_t>(poked.value())][1], 0.0) && picture_kept(t));
    // A loop cut across a strip of three quads: four new points, six faces.
    me::Mesh strip;
    for (int i = 0; i < 4; ++i) {
        strip.points.push_back({i * 2.0, 0, 0});
        strip.points.push_back({i * 2.0, 0, 3});
    }
    for (int i = 0; i < 3; ++i) {
        me::Face q;
        q.v = {i * 2, i * 2 + 2, i * 2 + 3, i * 2 + 1};
        for (const int p : q.v)
            q.uv.push_back({strip.points[static_cast<std::size_t>(p)][0] / 6.0,
                            strip.points[static_cast<std::size_t>(p)][2] / 3.0});
        strip.faces.push_back(q);
    }
    const auto cut = me::loop_cut(strip, me::edge_of(0, 1), 0.25);
    SH_CHECK(cut && cut.value().size() == 4 && strip.faces.size() == 6 && picture_kept(strip));
    for (const int p : cut.value()) SH_CHECK(near(strip.points[static_cast<std::size_t>(p)][2], 0.75));
    // A corner dragged: the picture keeps its place, the corner takes the coordinates of where it now is.
    me::Mesh q;
    q.points = {{0, 0, 0}, {6, 0, 0}, {6, 0, 3}, {0, 0, 3}};
    me::Face whole;
    whole.v = {0, 1, 2, 3};
    whole.uv = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    q.faces = {whole};
    const me::UvKeep kept = me::uv_keep(q, {2});
    me::translate(q, {2}, {3, 0, 1.5});
    me::uv_keep_apply(q, kept, {2});
    SH_CHECK(picture_kept(q));
    SH_CHECK(me::uv_keep(q, {0, 1, 2, 3}).faces.empty());
}

SH_TEST(mesh_edit_transforms_and_flip) {
    me::Mesh m;
    const int quad = me::add_quad(m, {0, 0, 0}, 2, 2);
    me::translate(m, me::points_of_faces(m, {quad}), {1, -2, 3});
    SH_CHECK(near(me::face_centre(m, quad)[0], 1.0) && near(me::face_centre(m, quad)[1], -2.0));
    me::transform(m, me::points_of_faces(m, {quad}), me::rotation_about(1, 90), me::face_centre(m, quad));
    SH_CHECK(near(me::face_area(m, quad), 4.0) && near(me::face_normal(m, quad)[1], -1.0));
    me::transform(m, me::points_of_faces(m, {quad}), {2, 0, 0, 0, 1, 0, 0, 0, 1}, me::face_centre(m, quad));
    SH_CHECK(near(me::face_area(m, quad), 8.0));
    me::flip(m, {quad});
    SH_CHECK(near(me::face_normal(m, quad)[1], 1.0));
    const auto hit = me::ray_faces(m, {1, -10, 3}, {0, 1, 0});
    SH_CHECK(hit && hit->face == quad && near(hit->t, 8.0));
    SH_CHECK(!me::ray_faces(m, {50, -10, 3}, {0, 1, 0}));
}

SH_TEST(mesh_edit_texture_coordinates) {
    me::Mesh m;
    const int wall = me::add_plane(m, {0, 0, 0}, {4, 0, 0}, 2);
    // 64 texels a metre on a 256 x 256 picture: 4 m is one picture wide, 2 m half a picture high.
    me::uv_planar(m, {wall}, 64, 256, 256);
    me::Uv lo, hi;
    me::uv_bounds(m, wall, &lo, &hi);
    SH_CHECK(near(hi[0] - lo[0], 1.0) && near(hi[1] - lo[1], 0.5));
    SH_CHECK(near(me::texel_density(m, wall, 256, 256), 64.0, 1e-3));
    // The top of the wall is the top of the picture.
    for (std::size_t i = 0; i < 4; ++i) {
        const bool top = m.points[m.faces[wall].v[i]][1] < -1.0;
        SH_CHECK(near(m.faces[wall].uv[i][1], top ? lo[1] : hi[1]));
    }
    me::uv_fit(m, wall, {0.25, 0.5}, {0.5, 0.75});
    me::uv_bounds(m, wall, &lo, &hi);
    SH_CHECK(near(lo[0], 0.25) && near(hi[0], 0.5) && near(lo[1], 0.5) && near(hi[1], 0.75));
    me::uv_transform(m, {wall}, {0.25, 0}, 1, false, false);
    me::uv_bounds(m, wall, &lo, &hi);
    SH_CHECK(near(lo[0], 0.5) && near(hi[0], 0.75) && near(hi[1] - lo[1], 0.25));
}

SH_TEST(mesh_edit_uv_slide_turn_and_continue) {
    // Two squares side by side on the floor, sharing the edge x = 1.
    me::Mesh m;
    const int left = me::add_polygon(m, {{0, 0, 0}, {1, 0, 0}, {1, 0, 1}, {0, 0, 1}}).value();
    const int right = me::add_polygon(m, {{1, 0, 0}, {2, 0, 0}, {2, 0, 1}, {1, 0, 1}}).value();
    me::uv_fit(m, left, {0.0, 0.0}, {0.25, 0.25});
    me::uv_fit(m, right, {0.5, 0.5}, {0.75, 0.75});
    // The right one takes up the picture where the left one ends: the shared corners agree, the far ones go on.
    SH_CHECK(me::uv_continue(m, left, {right}) == 1);
    me::Uv lo, hi, left_lo, left_hi;
    me::uv_bounds(m, left, &left_lo, &left_hi);
    me::uv_bounds(m, right, &lo, &hi);
    SH_CHECK(std::abs((hi[0] - lo[0]) - 0.25) < 1e-9 && std::abs((hi[1] - lo[1]) - 0.25) < 1e-9);
    SH_CHECK(std::abs(lo[1] - left_lo[1]) < 1e-9 || std::abs(lo[0] - left_lo[0]) < 1e-9);
    for (std::size_t i = 0; i < 4; ++i)
        for (std::size_t k = 0; k < 4; ++k)
            if (m.faces[left].v[i] == m.faces[right].v[k]) {
                SH_CHECK(std::abs(m.faces[left].uv[i][0] - m.faces[right].uv[k][0]) < 1e-9);
                SH_CHECK(std::abs(m.faces[left].uv[i][1] - m.faces[right].uv[k][1]) < 1e-9);
            }
    // A slide of eight texels of a 256 x 128 picture, then a half turn about a point brings every corner across it.
    const me::Uv before = m.faces[left].uv[0];
    me::uv_affine(m, {left}, {8.0 / 256, 0}, 0.0, 1.0, {0, 0}, 256, 128);
    SH_CHECK(std::abs(m.faces[left].uv[0][0] - before[0] - 8.0 / 256) < 1e-12);
    me::uv_affine(m, {left}, {0, 0}, 180.0, 1.0, {0.5, 0.5}, 256, 128);
    SH_CHECK(std::abs(m.faces[left].uv[0][0] - (1.0 - before[0] - 8.0 / 256)) < 1e-9);
    SH_CHECK(std::abs(m.faces[left].uv[0][1] - (1.0 - before[1])) < 1e-9);
    // A quarter turn on a picture twice as wide as high keeps the face's shape in texels.
    me::uv_fit(m, right, {0.0, 0.0}, {0.25, 0.5});
    me::uv_affine(m, {right}, {0, 0}, 90.0, 1.0, {0.0, 0.0}, 256, 128);
    me::uv_bounds(m, right, &lo, &hi);
    SH_CHECK(std::abs((hi[0] - lo[0]) * 256 - 64) < 1e-6 && std::abs((hi[1] - lo[1]) * 128 - 64) < 1e-6);
}

SH_TEST(mesh_edit_source_round_trip_and_history) {
    me::History h;
    me::Mesh& m = h.edit("box");
    me::add_box(m, {0, 0, 0}, 1, 2, 3, me::material_index(m, {"convert/textures/BG/X.png", 3, true, false, -1}));
    m.faces[2].double_sided = true;
    const auto read = me::read_source(me::write_source(h.mesh()));
    SH_CHECK(read);
    SH_CHECK(read.value().faces == h.mesh().faces && read.value().materials == h.mesh().materials);
    for (std::size_t i = 0; i < h.mesh().points.size(); ++i)
        for (std::size_t k = 0; k < 3; ++k) SH_CHECK(near(read.value().points[i][k], h.mesh().points[i][k], 1e-5));
    SH_CHECK(!me::read_source("{\"format\": \"other\"}"));

    SH_CHECK(h.dirty() && h.can_undo());
    h.mark_saved();
    me::translate(h.edit("move", 7), {0, 1}, {1, 0, 0});
    me::translate(h.edit("move", 7), {0, 1}, {1, 0, 0});  // the same drag: one step
    SH_CHECK(h.dirty());
    SH_CHECK(h.undo() == "move" && !h.dirty() && h.mesh().faces.size() == 6);
    SH_CHECK(h.redo() == "move" && h.dirty());
    SH_CHECK(h.undo() == "move" && h.undo() == "box" && h.mesh().faces.empty() && !h.can_undo());
}

SH_TEST(mesh_edit_glb_is_read_as_a_mods_model) {
    me::Mesh m;
    const int material = me::material_index(m, {"convert/textures/BG/X.png", 2, true, false, -1});
    me::add_box(m, {1, 0, 2}, 2, 2, 2, material);
    m.faces[0].double_sided = true;
    me::add_quad(m, {5, 0, 5}, 1, 1);  // no material
    const std::vector<std::uint8_t> glb = me::write_glb(m, "crate");
    const auto models =
        sh::scene::read_glb_models(std::span<const std::uint8_t>(glb), "convert/models/mymod/crate.glb");
    SH_CHECK(models);
    SH_CHECK(models.value().size() == 1);
    const sh::scene::LibraryModel& model = models.value()[0];
    SH_CHECK(model.name == "CRATE/#0");
    // 6 quads + one doubled + one more quad: 16 triangles.
    SH_CHECK(model.mesh.indices.size() >= 16 * 3);
    bool textured = false;
    for (const sh::scene::CellMaterial& k : model.mesh.materials)
        textured = textured || (k.texture == "convert/textures/BG/X.png" && k.palette == 2 && k.texel_center_uv);
    SH_CHECK(textured);
    // The game's units and axes come back: the box stands from y = 0 up to -2 m around x = 1, z = 2.
    float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    for (const sh::scene::CellVertex& v : model.mesh.vertices) {
        const float p[3] = {v.x, v.y, v.z};
        for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], p[k]);
            hi[k] = std::max(hi[k], p[k]);
        }
    }
    SH_CHECK(near(lo[0], 0.0, 0.01) && near(hi[0], 5.5 * 256, 0.01) && near(lo[1], -2.0 * 256, 0.01) &&
             near(hi[1], 0.0, 0.01));
    SH_CHECK(near(lo[2], 1.0 * 256, 0.01) && near(hi[2], 5.5 * 256, 0.01));
    // A picture that repeats is named by its image alone and keeps its palette.
    me::Mesh tiled;
    me::add_quad(tiled, {0, 0, 0}, 4, 4, me::material_index(tiled, {"convert/textures/BG/X.png", 3, false, false, -1}));
    const std::vector<std::uint8_t> tiled_glb = me::write_glb(tiled, "floor");
    const auto tiled_models =
        sh::scene::read_glb_models(std::span<const std::uint8_t>(tiled_glb), "convert/models/mymod/floor.glb");
    SH_CHECK(tiled_models && tiled_models.value().size() == 1);
    if (tiled_models && !tiled_models.value().empty()) {
        const sh::scene::CellMesh& mesh = tiled_models.value()[0].mesh;
        SH_CHECK(mesh.materials.size() == 1 && mesh.materials[0].texture == "convert/textures/BG/X.png");
        SH_CHECK(!mesh.materials.empty() && mesh.materials[0].palette == 3 && !mesh.materials[0].texel_center_uv);
    }
    // An empty mesh is still a file the reader takes.
    const std::vector<std::uint8_t> empty = me::write_glb({}, "empty");
    SH_CHECK(sh::scene::read_glb_models(std::span<const std::uint8_t>(empty), "x/empty.glb"));
}

SH_TEST(mesh_edit_extract_append_and_clip) {
    me::Mesh m;
    const int wall = me::material_index(m, {"convert/textures/BG/WALL.png", 2});
    const int floor = me::material_index(m, {"convert/textures/BG/FLOOR.png", -1});
    const std::vector<int> box = me::add_box(m, {0, 0, 0}, 2, 2, 2, wall);
    const int quad = me::add_quad(m, {5, 0, 0}, 2, 2, floor);
    me::uv_fit(m, quad, {0, 0}, {1, 1});

    // A copy of faces carries its points, its coordinates and only its own material.
    const me::Mesh part = me::extract_faces(m, {quad});
    SH_CHECK(part.points.size() == 4 && part.faces.size() == 1 && part.materials.size() == 1);
    SH_CHECK(part.materials[0].texture == "convert/textures/BG/FLOOR.png");
    SH_CHECK(part.faces[0].uv == m.faces[static_cast<std::size_t>(quad)].uv);

    // Joined to another mesh, the material is found there or added, and the points stay apart.
    me::Mesh other;
    (void)me::material_index(other, {"convert/textures/BG/OTHER.png", -1});
    const std::vector<int> made = me::append(other, part);
    SH_CHECK(made.size() == 1 && other.points.size() == 4 && other.materials.size() == 2);
    SH_CHECK(other.materials[static_cast<std::size_t>(other.faces[0].material)].texture ==
             "convert/textures/BG/FLOOR.png");
    (void)me::append(other, part);
    SH_CHECK(other.points.size() == 8 && other.materials.size() == 2);

    // A plane through the middle of the quad keeps its half in front, the coordinates cut with it.
    me::Mesh half = part;
    SH_CHECK(me::clip_plane(half, {5, 0, 0}, {1, 0, 0}) == 1);
    SH_CHECK(half.faces.size() == 1 && half.points.size() == 4);
    SH_CHECK(near(me::face_area(half, 0), 2.0));
    double lo_u = 9, hi_u = -9;
    for (const me::Vec3& p : half.points) SH_CHECK(p[0] > 5.0 - 1e-9);
    for (const me::Uv& uv : half.faces[0].uv) {
        lo_u = std::min(lo_u, uv[0]);
        hi_u = std::max(hi_u, uv[0]);
    }
    SH_CHECK(near(hi_u - lo_u, 0.5));

    // A box cut in two stays closed along the cut: the faces of an edge share the new point.
    me::Mesh cut;
    (void)me::add_box(cut, {0, 0, 0}, 2, 2, 2);
    const std::size_t points = cut.points.size();
    SH_CHECK(me::clip_plane(cut, {0, -1, 0}, {0, 1, 0}) == 5);
    SH_CHECK(cut.faces.size() == 5 && cut.points.size() == points);
    // What is wholly behind goes, what is wholly in front is not touched.
    SH_CHECK(me::clip_box(m, {-2, -3, -2}, {2, 1, 2}) == 1);
    SH_CHECK(m.faces.size() == box.size());
}
