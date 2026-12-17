#include "framework/sh_test.h"
#include "render/scene/ground_relief.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace sc = sh::scene;

namespace {

struct Floor {
    std::vector<sc::CellVertex> v;
    std::vector<sc::GroundTriangle> t;
    std::uint32_t add(float x, float y, float z, float u, float w) {
        sc::CellVertex c;
        c.x = x;
        c.y = y;
        c.z = z;
        c.u = u;
        c.v = w;
        c.box_u0 = c.box_v0 = 0.0f;
        c.box_u1 = c.box_v1 = 1.0f;
        v.push_back(c);
        return static_cast<std::uint32_t>(v.size() - 1);
    }
    // A square tile of side `s` at (x, z), seen from above (y points down); every tile has its own vertices and shows its
    // whole picture.
    void tile(float x, float z, float s, int picture, float y = 0.0f) {
        const std::uint32_t a = add(x, y, z, 0, 0), b = add(x + s, y, z, 1, 0), c = add(x + s, y, z + s, 1, 1),
                            d = add(x, y, z + s, 0, 1);
        t.push_back({{a, b, c}, picture, false});
        t.push_back({{a, c, d}, picture, false});
    }
    sc::GroundMesh mesh() const {
        return sc::ground_mesh(v, t, [](std::size_t) { return sc::PictureRelief{0.5f, 2.0f, 1.0f}; });
    }
};

sc::SceneTexture picture(int side, int low, int high) {
    sc::SceneTexture p;
    p.width = p.height = side;
    for (int i = 0; i < side * side; ++i) {
        const auto l = static_cast<std::uint8_t>(((i % side) / 4 + (i / side) / 4) % 2 ? high : low);
        p.rgba.insert(p.rgba.end(), {l, l, l, 255});
    }
    return p;
}

}  // namespace

SH_TEST(ground_relief_takes_floors_only) {
    Floor f;
    f.tile(0, 0, 512, 0);
    // The same tile from below (a ceiling), one that is no picture, and a small one (a table).
    const std::uint32_t a = f.add(2000, 0, 0, 0, 0), b = f.add(2512, 0, 0, 1, 0), c = f.add(2512, 0, 512, 1, 1);
    f.t.push_back({{a, c, b}, 0, false});
    f.tile(4000, 0, 512, -1);
    f.tile(6000, 0, 200, 0);
    // A wall.
    const std::uint32_t d = f.add(8000, 0, 0, 0, 0), e = f.add(8512, 0, 0, 1, 0), g = f.add(8512, -512, 0, 1, 1);
    f.t.push_back({{d, e, g}, 0, false});
    const sc::GroundMesh m = f.mesh();
    SH_CHECK(m.faces.size() == 2);
    SH_CHECK(m.face_of[0] == 0 && m.face_of[1] == 1);
    for (std::size_t t = 2; t < f.t.size(); ++t) SH_CHECK(m.face_of[t] == -1);
}

SH_TEST(ground_relief_edges_know_their_neighbour) {
    Floor f;
    f.tile(0, 0, 512, 0);
    f.tile(512, 0, 512, 0);
    f.tile(1024, 0, 512, 1);
    const sc::GroundMesh m = f.mesh();
    SH_CHECK(m.faces.size() == 6);
    // Triangle 0 is (0,0) (512,0) (512,512): its edge 1 meets the second tile's edge 2, whose picture starts again.
    const sc::GroundFace& face = m.faces[0];
    SH_CHECK(face.edge_relief[0][3] == 0.0f);
    SH_CHECK(face.edge_relief[1][3] == static_cast<float>(sc::GroundEdge::Same));
    SH_CHECK(face.edge_uv[1] == (std::array<float, 4>{0, 0, 0, 1}));
    // The diagonal: the same picture at the same place.
    SH_CHECK(face.edge_relief[2][3] == static_cast<float>(sc::GroundEdge::Same));
    SH_CHECK(face.edge_uv[2] == (std::array<float, 4>{1, 1, 0, 0}));
    SH_CHECK(m.faces[2].edge_relief[1][3] == static_cast<float>(sc::GroundEdge::Joined));
    // Every corner lies on the outline here, so it stays up.
    for (const sc::GroundFace& g : m.faces)
        for (std::size_t k = 0; k < 3; ++k) SH_CHECK(g.level[k] == 0.0f);
}

SH_TEST(ground_relief_inner_corner_sinks_and_a_wall_holds_it_up) {
    Floor f;
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 2; ++j) f.tile(512.0f * static_cast<float>(i), 512.0f * static_cast<float>(j), 512, 0);
    auto inner_level = [&](const sc::GroundMesh& m) {
        float level = -1.0f;
        for (std::size_t t = 0; t < f.t.size(); ++t) {
            if (m.face_of[t] < 0) continue;
            for (std::size_t k = 0; k < 3; ++k) {
                const sc::CellVertex& v = f.v[f.t[t].v[k]];
                if (v.x != 512.0f || v.z != 512.0f) continue;
                const float l = m.faces[static_cast<std::size_t>(m.face_of[t])].level[k];
                // One level for every face around the corner.
                if (level >= 0.0f && l != level) return -2.0f;
                level = l;
            }
        }
        return level;
    };
    SH_CHECK(std::abs(inner_level(f.mesh()) - 0.5f) < 1e-6f);
    const std::uint32_t a = f.add(512, 0, 512, 0, 0), b = f.add(512, 0, 1024, 1, 0), c = f.add(512, -512, 1024, 1, 1);
    f.t.push_back({{a, b, c}, 0, false});
    const sc::GroundMesh m = f.mesh();
    SH_CHECK(inner_level(m) == 0.0f);
    // The wall stands on the edge between two tiles: neither sinks there.
    int kept = 0;
    for (std::size_t t = 0; t + 1 < f.t.size(); ++t)
        for (std::size_t k = 0; k < 3; ++k) {
            const sc::CellVertex &p = f.v[f.t[t].v[k]], &q = f.v[f.t[t].v[(k + 1) % 3]];
            if (p.x == 512.0f && q.x == 512.0f && p.z + q.z > 1024.0f)
                kept += m.faces[static_cast<std::size_t>(m.face_of[t])].edge_relief[k][3] == 0.0f;
        }
    SH_CHECK(kept == 2);
}

SH_TEST(ground_relief_pieces_cover_the_floor_and_meet) {
    Floor f;
    f.tile(0, 0, 2560, 0);
    f.tile(2560, 0, 640, 0);
    f.tile(2560, 640, 640, 0);
    const sc::GroundMesh m = f.mesh();
    SH_CHECK(m.faces.size() == 6);
    SH_CHECK(m.first_patch.size() == 7 && m.first_patch.back() == m.patches.size());
    double area = 0;
    // Edges of pieces, by their ends: inside one tile every edge is run once each way.
    std::map<std::pair<std::array<float, 2>, std::array<float, 2>>, int> edges;
    for (std::size_t t = 0; t < f.t.size(); ++t) {
        const auto face = static_cast<std::size_t>(m.face_of[t]);
        for (std::uint32_t i = m.first_patch[face]; i < m.first_patch[face + 1]; ++i) {
            const sc::GroundPatch& g = m.patches[i];
            SH_CHECK(g.face == static_cast<float>(face));
            std::array<std::array<float, 2>, 3> p{};
            const float share[3][2] = {{g.v0, g.w0}, {g.v1, g.w1}, {g.v2, g.w2}};
            for (std::size_t k = 0; k < 3; ++k) {
                const sc::CellVertex &a = f.v[f.t[t].v[0]], &b = f.v[f.t[t].v[1]], &c = f.v[f.t[t].v[2]];
                const float u = 1.0f - share[k][0] - share[k][1];
                p[k] = {u * a.x + share[k][0] * b.x + share[k][1] * c.x, u * a.z + share[k][0] * b.z + share[k][1] * c.z};
            }
            const double twice = double(p[1][0] - p[0][0]) * (p[2][1] - p[0][1]) -
                                 double(p[1][1] - p[0][1]) * (p[2][0] - p[0][0]);
            SH_CHECK(twice > 0);
            area += 0.5 * twice;
            for (std::size_t k = 0; k < 3; ++k) {
                const auto& q = p[(k + 1) % 3];
                SH_CHECK(std::hypot(p[k][0] - q[0], p[k][1] - q[1]) <= sc::kGroundMaxEdge * 1.01f);
                if (t < 2) ++edges[{p[k], q}];
            }
        }
    }
    SH_CHECK(std::abs(area - (2560.0 * 2560.0 + 2 * 640.0 * 640.0)) < 1.0);
    int open = 0;
    for (const auto& [e, n] : edges) {
        SH_CHECK(n == 1);
        const bool outline = (e.first[0] == e.second[0] && (e.first[0] == 0.0f || e.first[0] == 2560.0f)) ||
                             (e.first[1] == e.second[1] && (e.first[1] == 0.0f || e.first[1] == 2560.0f));
        if (!outline && edges.find({e.second, e.first}) == edges.end()) ++open;
    }
    SH_CHECK(open == 0);
}

SH_TEST(ground_relief_follows_the_contrast_of_the_picture) {
    const std::array<float, 4> whole = {0, 0, -1, -1};
    SH_CHECK(sc::picture_relief(picture(64, 100, 100), whole).amount == 0.0f);
    const sc::PictureRelief soft = sc::picture_relief(picture(64, 110, 130), whole);
    const sc::PictureRelief strong = sc::picture_relief(picture(64, 60, 180), whole);
    SH_CHECK(soft.amount > 0.0f && soft.amount < strong.amount && strong.amount == 1.0f);
    SH_CHECK(std::abs(strong.mean - 120.0f / 255.0f) < 0.01f);
    // A box reads its own part only: one square of the board has no contrast.
    SH_CHECK(sc::picture_relief(picture(64, 60, 180), {0, 0, 4.0f / 64, 4.0f / 64}).amount == 0.0f);
    // A hole anywhere in it: no relief.
    sc::SceneTexture holed = picture(64, 60, 180);
    for (int i = 0; i < 64 * 8; ++i) holed.rgba[static_cast<std::size_t>(i) * 4 + 3] = 0;
    SH_CHECK(sc::picture_relief(holed, whole).amount == 0.0f);
}
