#include "render/scene/ground_relief.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_map>

namespace sh::scene {
namespace {

using V3 = std::array<double, 3>;
V3 sub(const V3& a, const V3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
double dot(const V3& a, const V3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
V3 cross(const V3& a, const V3& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
double length(const V3& a) { return std::sqrt(dot(a, a)); }

// Below this contrast (standard deviation over the mean) a picture is flat, above the other it takes the whole depth.
constexpr double kFlatContrast = 0.03;
constexpr double kFullContrast = 0.20;
constexpr int kProbe = 64;  // texels read along each side of a rectangle
// A corner's level holds for kGroundEdge / sin(its sharpest angle); a sharper corner than this is no floor.
constexpr double kLeastSine = 0.2;

double smoothstep(double a, double b, double x) {
    const double t = std::clamp((x - a) / (b - a), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Positions welded on a 1/16 unit grid, as the seams are (area_cells.cpp add_seams).
struct Weld {
    std::map<std::array<std::int64_t, 3>, std::uint32_t> ids;
    std::uint32_t of(const CellVertex& v) {
        const std::array<std::int64_t, 3> k = {std::llround(v.x * 16.0f), std::llround(v.y * 16.0f),
                                               std::llround(v.z * 16.0f)};
        return ids.try_emplace(k, static_cast<std::uint32_t>(ids.size())).first->second;
    }
};

struct Face {
    std::array<std::uint32_t, 3> pos{};  // welded corners
    std::array<V3, 3> p{};
    std::array<double, 3> len{};         // edge k -> k + 1
    std::array<double, 3> sine{};        // of the corner's angle
    double area2 = 0;                    // twice the area
    bool ground = false;
};

// A point of a triangle as shares of its corners 1 and 2, in 1/1024: halving keeps them whole.
struct Share {
    int v = 0, w = 0;
};
Share middle(Share a, Share b) { return {(a.v + b.v) / 2, (a.w + b.w) / 2}; }
constexpr int kShare = 1024;
constexpr int kMaxHalvings = 5;

// Cuts every edge over kGroundMaxEdge in halves. Whether an edge is cut depends on its length alone, so the two faces
// of an edge cut it at the same points.
void cut(const Face& f, float face, Share a, Share b, Share c, int depth, std::vector<GroundPatch>& out) {
    auto at = [&](Share s) {
        const double v = static_cast<double>(s.v) / kShare, w = static_cast<double>(s.w) / kShare, u = 1.0 - v - w;
        return V3{u * f.p[0][0] + v * f.p[1][0] + w * f.p[2][0], u * f.p[0][1] + v * f.p[1][1] + w * f.p[2][1],
                  u * f.p[0][2] + v * f.p[1][2] + w * f.p[2][2]};
    };
    const V3 pa = at(a), pb = at(b), pc = at(c);
    // A whisker of room: the two faces of an edge reach its length through different sums.
    const double most = depth < kMaxHalvings ? kGroundMaxEdge * 1.001 : 1e30;
    const bool ab = length(sub(pb, pa)) > most, bc = length(sub(pc, pb)) > most, ca = length(sub(pa, pc)) > most;
    auto go = [&](Share x, Share y, Share z) { cut(f, face, x, y, z, depth + 1, out); };
    const Share mab = middle(a, b), mbc = middle(b, c), mca = middle(c, a);
    if (ab && bc && ca) {
        go(a, mab, mca);
        go(mab, b, mbc);
        go(mca, mbc, c);
        go(mab, mbc, mca);
    } else if (ab && bc) {
        go(mab, b, mbc);
        go(a, mab, mbc);
        go(a, mbc, c);
    } else if (bc && ca) {
        go(mbc, c, mca);
        go(b, mbc, mca);
        go(b, mca, a);
    } else if (ca && ab) {
        go(mca, a, mab);
        go(c, mca, mab);
        go(c, mab, b);
    } else if (ab) {
        go(a, mab, c);
        go(mab, b, c);
    } else if (bc) {
        go(b, mbc, a);
        go(mbc, c, a);
    } else if (ca) {
        go(c, mca, b);
        go(mca, a, b);
    } else {
        auto share = [](int x) { return static_cast<float>(x) / static_cast<float>(kShare); };
        GroundPatch g;
        g.face = face;
        g.v0 = share(a.v);
        g.w0 = share(a.w);
        g.v1 = share(b.v);
        g.w1 = share(b.w);
        g.v2 = share(c.v);
        g.w2 = share(c.w);
        out.push_back(g);
    }
}

}  // namespace

PictureRelief picture_relief(const SceneTexture& picture, const std::array<float, 4>& box) {
    PictureRelief r;
    if (picture.width <= 0 || picture.height <= 0 ||
        picture.rgba.size() < static_cast<std::size_t>(picture.width) * static_cast<std::size_t>(picture.height) * 4)
        return r;
    int x0 = 0, y0 = 0, x1 = picture.width, y1 = picture.height;
    if (box[2] >= box[0]) {
        // The texels the triangle shows: lo .. hi - 1 (scene.frag SampleLevel).
        auto texel = [](float f, int side) { return std::clamp(static_cast<int>(std::floor(f * side)), 0, side - 1); };
        x0 = texel(box[0], picture.width);
        y0 = texel(box[1], picture.height);
        x1 = std::max(x0 + 1, texel(box[2], picture.width));
        y1 = std::max(y0 + 1, texel(box[3], picture.height));
    }
    const int nx = std::min(kProbe, x1 - x0), ny = std::min(kProbe, y1 - y0);
    double sum = 0, squares = 0;
    int count = 0;
    for (int j = 0; j < ny; ++j) {
        for (int i = 0; i < nx; ++i) {
            const int x = x0 + static_cast<int>((static_cast<std::int64_t>(2 * i + 1) * (x1 - x0)) / (2 * nx));
            const int y = y0 + static_cast<int>((static_cast<std::int64_t>(2 * j + 1) * (y1 - y0)) / (2 * ny));
            const std::uint8_t* t =
                &picture.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(picture.width) +
                               static_cast<std::size_t>(x)) * 4];
            // A hole in the picture: no floor to press in.
            if (t[3] < 64) return r;
            const double l = (0.2126 * t[0] + 0.7152 * t[1] + 0.0722 * t[2]) / 255.0;
            sum += l;
            squares += l * l;
            ++count;
        }
    }
    if (count == 0) return r;
    const double mean = sum / count;
    const double deviation = std::sqrt(std::max(squares / count - mean * mean, 0.0));
    r.mean = static_cast<float>(mean);
    r.gain = static_cast<float>(1.0 / std::max(4.0 * deviation, 0.02));
    r.amount = static_cast<float>(smoothstep(kFlatContrast, kFullContrast, deviation / (mean + 0.05)));
    return r;
}

GroundMesh ground_mesh(std::span<const CellVertex> vertices, std::span<const GroundTriangle> triangles,
                       const std::function<PictureRelief(std::size_t)>& relief) {
    GroundMesh out;
    out.face_of.assign(triangles.size(), -1);
    std::vector<Face> faces(triangles.size());
    Weld weld;
    for (std::size_t t = 0; t < triangles.size(); ++t) {
        Face& f = faces[t];
        const GroundTriangle& tri = triangles[t];
        for (std::size_t k = 0; k < 3; ++k) {
            const CellVertex& v = vertices[tri.v[k]];
            f.pos[k] = weld.of(v);
            f.p[k] = {v.x, v.y, v.z};
        }
        const V3 n = cross(sub(f.p[1], f.p[0]), sub(f.p[2], f.p[0]));
        f.area2 = length(n);
        for (std::size_t k = 0; k < 3; ++k) f.len[k] = length(sub(f.p[(k + 1) % 3], f.p[k]));
        if (f.area2 < 1e-6) continue;
        for (std::size_t k = 0; k < 3; ++k) f.sine[k] = f.area2 / std::max(f.len[k] * f.len[(k + 2) % 3], 1e-9);
        // y points down; the visible side of a floor looks up.
        f.ground = tri.picture >= 0 && !tri.overlay && -n[1] >= kGroundUpCos * f.area2 && f.sine[0] >= kLeastSine &&
                   f.sine[1] >= kLeastSine && f.sine[2] >= kLeastSine;
    }

    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> edges;
    edges.reserve(triangles.size() * 2);
    auto key = [](std::uint32_t a, std::uint32_t b) {
        return (std::uint64_t{std::min(a, b)} << 32) | std::max(a, b);
    };
    for (std::size_t t = 0; t < faces.size(); ++t) {
        if (triangles[t].overlay || faces[t].area2 < 1e-6) continue;
        for (std::size_t k = 0; k < 3; ++k)
            edges[key(faces[t].pos[k], faces[t].pos[(k + 1) % 3])].push_back(static_cast<std::uint32_t>(t * 3 + k));
    }
    // The floor beyond edge k of face t: its edge entry, or -1.
    auto beyond = [&](std::size_t t, std::size_t k) -> std::int64_t {
        const std::uint32_t a = faces[t].pos[k], b = faces[t].pos[(k + 1) % 3];
        const std::vector<std::uint32_t>& list = edges[key(a, b)];
        if (list.size() != 2) return -1;
        const std::uint32_t other = list[0] == t * 3 + k ? list[1] : list[0];
        const Face& o = faces[other / 3];
        // Wound alike: the neighbour runs the edge the other way.
        if (other / 3 == t || !o.ground || o.pos[other % 3] != b) return -1;
        return other;
    };

    std::vector<double> sine(weld.ids.size(), 1.0);
    auto reach = [&](std::uint32_t pos) { return kGroundEdge / sine[pos]; };
    // The flats around the corners of a face must not meet, or an edge would depend on more than its two ends.
    for (bool changed = true; changed;) {
        changed = false;
        std::fill(sine.begin(), sine.end(), 1.0);
        for (const Face& f : faces) {
            if (!f.ground) continue;
            for (std::size_t k = 0; k < 3; ++k) sine[f.pos[k]] = std::min(sine[f.pos[k]], f.sine[k]);
        }
        for (Face& f : faces) {
            if (!f.ground) continue;
            for (std::size_t k = 0; k < 3 && f.ground; ++k) {
                const std::size_t next = (k + 1) % 3, far = (k + 2) % 3;
                if (f.len[k] < 2.0 * (reach(f.pos[k]) + reach(f.pos[next])) ||
                    f.area2 / f.len[k] < 2.0 * reach(f.pos[far]) + kGroundEdge) {
                    f.ground = false;
                    changed = true;
                }
            }
        }
    }

    // Floors joined into surfaces: a small one is a table, a ledge or the top of a box.
    std::vector<std::uint32_t> parent(faces.size());
    for (std::size_t t = 0; t < parent.size(); ++t) parent[t] = static_cast<std::uint32_t>(t);
    auto root = [&](std::uint32_t x) {
        while (parent[x] != x) x = parent[x] = parent[parent[x]];
        return x;
    };
    for (std::size_t t = 0; t < faces.size(); ++t) {
        if (!faces[t].ground) continue;
        for (std::size_t k = 0; k < 3; ++k)
            if (const std::int64_t o = beyond(t, k); o >= 0)
                parent[root(static_cast<std::uint32_t>(o / 3))] = root(static_cast<std::uint32_t>(t));
    }
    std::vector<double> area(faces.size(), 0.0);
    for (std::size_t t = 0; t < faces.size(); ++t)
        if (faces[t].ground) area[root(static_cast<std::uint32_t>(t))] += 0.5 * faces[t].area2;
    for (std::size_t t = 0; t < faces.size(); ++t)
        if (faces[t].ground && area[root(static_cast<std::uint32_t>(t))] < kGroundLeastArea) faces[t].ground = false;

    // A corner with a rim edge at it stays up; the others lie at the mean height of the floors around them.
    std::vector<std::uint8_t> rim(weld.ids.size(), 0);
    std::vector<double> level(weld.ids.size(), 0.0);
    std::vector<int> around(weld.ids.size(), 0);
    std::vector<PictureRelief> reliefs(faces.size());
    for (std::size_t t = 0; t < faces.size(); ++t) {
        if (!faces[t].ground) continue;
        reliefs[t] = relief(t);
        for (std::size_t k = 0; k < 3; ++k) {
            level[faces[t].pos[k]] += 0.5 * reliefs[t].amount;
            ++around[faces[t].pos[k]];
            if (beyond(t, k) < 0) rim[faces[t].pos[k]] = rim[faces[t].pos[(k + 1) % 3]] = 1;
        }
    }
    // Something else that only touches the corner keeps it up too.
    for (std::size_t t = 0; t < faces.size(); ++t)
        if (!faces[t].ground && !triangles[t].overlay)
            for (const std::uint32_t pos : faces[t].pos) rim[pos] = 1;

    auto pack = [](const PictureRelief& r, float w) { return std::array<float, 4>{r.mean, r.gain, r.amount, w}; };
    auto box_of = [&](std::size_t t) {
        const CellVertex& v = vertices[triangles[t].v[0]];
        return std::array<float, 4>{v.box_u0, v.box_v0, v.box_u1, v.box_v1};
    };
    for (std::size_t t = 0; t < faces.size(); ++t) {
        const Face& f = faces[t];
        if (!f.ground) continue;
        GroundFace g;
        g.box = box_of(t);
        g.relief = pack(reliefs[t], 0.0f);
        for (std::size_t k = 0; k < 3; ++k) {
            const std::uint32_t pos = f.pos[k];
            g.level[k] = rim[pos] ? 0.0f : static_cast<float>(level[pos] / std::max(around[pos], 1));
            g.reach[k] = static_cast<float>(reach(pos));
            const std::int64_t o = beyond(t, k);
            if (o < 0) continue;
            const std::size_t ot = static_cast<std::size_t>(o / 3), ok = static_cast<std::size_t>(o % 3);
            // The neighbour's edge starts at this one's end.
            const CellVertex& here = vertices[triangles[ot].v[(ok + 1) % 3]];
            const CellVertex& there = vertices[triangles[ot].v[ok]];
            const GroundEdge kind =
                triangles[ot].picture == triangles[t].picture ? GroundEdge::Same : GroundEdge::Joined;
            g.edge_uv[k] = {here.u, here.v, there.u, there.v};
            g.edge_box[k] = box_of(ot);
            g.edge_relief[k] = pack(reliefs[ot], static_cast<float>(kind));
        }
        out.face_of[t] = static_cast<std::int32_t>(out.faces.size());
        out.first_patch.push_back(static_cast<std::uint32_t>(out.patches.size()));
        cut(f, static_cast<float>(out.faces.size()), {0, 0}, {kShare, 0}, {0, kShare}, 0, out.patches);
        out.faces.push_back(g);
    }
    out.first_patch.push_back(static_cast<std::uint32_t>(out.patches.size()));
    return out;
}

}  // namespace sh::scene
