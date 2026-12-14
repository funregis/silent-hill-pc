// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)

#include "engine/devtools/mesh_edit.h"

#include <algorithm>
#include <set>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <numbers>

#include "formats/common/json.h"

namespace sh::devtools::meshedit {

namespace {

constexpr std::size_t kMaxSteps = 100;

Vec3 add(const Vec3& a, const Vec3& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
Vec3 sub(const Vec3& a, const Vec3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec3 mul(const Vec3& a, double k) { return {a[0] * k, a[1] * k, a[2] * k}; }
double dot(const Vec3& a, const Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
double length(const Vec3& a) { return std::sqrt(dot(a, a)); }
Vec3 unit(const Vec3& a) {
    const double l = length(a);
    return l > 1e-12 ? mul(a, 1.0 / l) : Vec3{};
}

// The sum of the fan's cross products: twice the area, along the normal.
Vec3 area_vector(const Mesh& m, const Face& f) {
    Vec3 sum{};
    for (std::size_t i = 1; i + 1 < f.v.size(); ++i)
        sum = add(sum, cross(sub(m.points[f.v[i]], m.points[f.v[0]]), sub(m.points[f.v[i + 1]], m.points[f.v[0]])));
    return sum;
}

bool valid_face(const Mesh& m, int face) { return face >= 0 && face < static_cast<int>(m.faces.size()); }
bool valid_point(const Mesh& m, int p) { return p >= 0 && p < static_cast<int>(m.points.size()); }

int add_point(Mesh& m, const Vec3& p) {
    m.points.push_back(p);
    return static_cast<int>(m.points.size()) - 1;
}

int add_face(Mesh& m, std::vector<int> v, int material) {
    Face f;
    f.uv.assign(v.size(), Uv{0, 0});
    // A first lay-out: the corners of the picture for a quad, so a new face shows its texture whole.
    static constexpr Uv kCorners[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    if (v.size() == 4)
        for (std::size_t i = 0; i < 4; ++i) f.uv[i] = kCorners[i];
    f.v = std::move(v);
    f.material = material;
    m.faces.push_back(std::move(f));
    return static_cast<int>(m.faces.size()) - 1;
}

// The picture's axes on a face: u level in the world, v down the face (down the world for a wall, +z for a floor).
void picture_axes(const Vec3& normal, Vec3* u, Vec3* v) {
    if (std::abs(normal[1]) > 0.9) {
        *u = {1, 0, 0};
        *v = {0, 0, 1};
        return;
    }
    const Vec3 down{0, 1, 0};
    *u = unit(cross(normal, down));
    *v = unit(cross(*u, normal));
    if (dot(*v, down) < 0) *v = mul(*v, -1.0);
}

std::string number(double v) {
    char text[40];
    std::snprintf(text, sizeof(text), "%.5f", v);
    std::string out = text;
    while (out.back() == '0') out.pop_back();
    if (out.back() == '.') out.pop_back();
    return out == "-0" ? "0" : out;
}

}  // namespace

Edge edge_of(int a, int b) { return a < b ? Edge{a, b} : Edge{b, a}; }

Vec3 face_normal(const Mesh& m, int face) { return valid_face(m, face) ? unit(area_vector(m, m.faces[face])) : Vec3{}; }

Vec3 face_centre(const Mesh& m, int face) {
    Vec3 sum{};
    if (!valid_face(m, face) || m.faces[face].v.empty()) return sum;
    for (const int p : m.faces[face].v) sum = add(sum, m.points[p]);
    return mul(sum, 1.0 / static_cast<double>(m.faces[face].v.size()));
}

double face_area(const Mesh& m, int face) {
    return valid_face(m, face) ? length(area_vector(m, m.faces[face])) * 0.5 : 0.0;
}

std::vector<std::array<int, 3>> triangulate(const Face& f) {
    std::vector<std::array<int, 3>> out;
    for (int i = 1; i + 1 < static_cast<int>(f.v.size()); ++i) out.push_back({0, i, i + 1});
    return out;
}

std::vector<Edge> edges(const Mesh& m) {
    std::set<Edge> all;
    for (const Face& f : m.faces)
        for (std::size_t i = 0; i < f.v.size(); ++i) all.insert(edge_of(f.v[i], f.v[(i + 1) % f.v.size()]));
    return {all.begin(), all.end()};
}

std::set<int> points_of_faces(const Mesh& m, const std::vector<int>& faces) {
    std::set<int> out;
    for (const int f : faces)
        if (valid_face(m, f)) out.insert(m.faces[f].v.begin(), m.faces[f].v.end());
    return out;
}

std::set<int> points_of_edges(const std::vector<Edge>& edges) {
    std::set<int> out;
    for (const Edge& e : edges) {
        out.insert(e.first);
        out.insert(e.second);
    }
    return out;
}

std::vector<int> faces_of_edge(const Mesh& m, Edge e) {
    std::vector<int> out;
    for (std::size_t fi = 0; fi < m.faces.size(); ++fi) {
        const Face& f = m.faces[fi];
        for (std::size_t i = 0; i < f.v.size(); ++i)
            if (edge_of(f.v[i], f.v[(i + 1) % f.v.size()]) == e) {
                out.push_back(static_cast<int>(fi));
                break;
            }
    }
    return out;
}

int material_index(Mesh& m, const Material& material) {
    for (std::size_t i = 0; i < m.materials.size(); ++i)
        if (m.materials[i] == material) return static_cast<int>(i);
    m.materials.push_back(material);
    return static_cast<int>(m.materials.size()) - 1;
}

// --- making ---

Result<int> add_polygon(Mesh& m, const std::vector<Vec3>& points, int material, double weld_distance) {
    if (points.size() < 3) return Result<int>::fail("a polygon needs three points or more");
    std::vector<int> v;
    for (const Vec3& p : points) {
        int found = -1;
        for (std::size_t i = 0; i < m.points.size() && found < 0; ++i)
            if (length(sub(m.points[i], p)) <= weld_distance) found = static_cast<int>(i);
        if (found < 0) found = add_point(m, p);
        if (std::find(v.begin(), v.end(), found) != v.end())
            return Result<int>::fail("a polygon cannot use a point twice");
        v.push_back(found);
    }
    const int face = add_face(m, std::move(v), material);
    if (face_area(m, face) < 1e-9) {
        m.faces.pop_back();
        return Result<int>::fail("the points lie on one line");
    }
    uv_fit(m, face, {0, 0}, {1, 1});
    return Result<int>::ok(face);
}

int add_quad(Mesh& m, const Vec3& c, double sx, double sz, int material) {
    const double hx = sx * 0.5, hz = sz * 0.5;
    // Seen from above (the normal points up, toward -y).
    const int a = add_point(m, {c[0] - hx, c[1], c[2] + hz}), b = add_point(m, {c[0] + hx, c[1], c[2] + hz});
    const int d = add_point(m, {c[0] - hx, c[1], c[2] - hz}), e = add_point(m, {c[0] + hx, c[1], c[2] - hz});
    const int face = add_face(m, {d, e, b, a}, material);
    if (face_normal(m, face)[1] > 0) flip(m, {face});
    uv_fit(m, face, {0, 0}, {1, 1});
    return face;
}

int add_plane(Mesh& m, const Vec3& a, const Vec3& b, double height, int material) {
    const int p0 = add_point(m, a), p1 = add_point(m, {b[0], a[1], b[2]});
    const int p2 = add_point(m, {b[0], a[1] - height, b[2]}), p3 = add_point(m, {a[0], a[1] - height, a[2]});
    const int face = add_face(m, {p3, p2, p1, p0}, material);
    // The left of a -> b seen from above: (dz, 0, -dx) turned a quarter.
    const Vec3 left{-(b[2] - a[2]), 0.0, b[0] - a[0]};
    if (dot(face_normal(m, face), left) < 0) flip(m, {face});
    uv_fit(m, face, {0, 0}, {1, 1});
    return face;
}

std::vector<int> add_box(Mesh& m, const Vec3& foot, double sx, double height, double sz, int material) {
    const double hx = sx * 0.5, hz = sz * 0.5;
    int p[8];
    for (int i = 0; i < 8; ++i)
        p[i] = add_point(
            m, {foot[0] + ((i & 1) ? hx : -hx), foot[1] - ((i & 2) ? height : 0.0), foot[2] + ((i & 4) ? hz : -hz)});
    static constexpr int kSides[6][4] = {{0, 1, 3, 2}, {5, 4, 6, 7}, {4, 0, 2, 6},
                                         {1, 5, 7, 3}, {2, 3, 7, 6}, {4, 5, 1, 0}};
    const Vec3 middle{foot[0], foot[1] - height * 0.5, foot[2]};
    std::vector<int> out;
    for (const auto& side : kSides) {
        const int face = add_face(m, {p[side[0]], p[side[1]], p[side[2]], p[side[3]]}, material);
        if (dot(face_normal(m, face), sub(face_centre(m, face), middle)) < 0) flip(m, {face});
        uv_fit(m, face, {0, 0}, {1, 1});
        out.push_back(face);
    }
    return out;
}

std::vector<int> add_stairs(Mesh& m, const Vec3& foot, double width, double depth, double rise, int steps,
                            int material) {
    std::vector<int> out;
    const double hx = width * 0.5;
    for (int i = 0; i < steps; ++i) {
        const double z0 = foot[2] + depth * i, z1 = z0 + depth, y0 = foot[1] - rise * i, y1 = y0 - rise;
        // The riser, seen from the front (-z), and the tread, seen from above.
        const std::vector<Vec3> riser{
            {foot[0] - hx, y0, z0}, {foot[0] + hx, y0, z0}, {foot[0] + hx, y1, z0}, {foot[0] - hx, y1, z0}};
        const std::vector<Vec3> tread{
            {foot[0] - hx, y1, z0}, {foot[0] + hx, y1, z0}, {foot[0] + hx, y1, z1}, {foot[0] - hx, y1, z1}};
        const Vec3 want[2] = {{0, 0, -1}, {0, -1, 0}};
        int k = 0;
        for (const std::vector<Vec3>* quad : {&riser, &tread}) {
            if (const Result<int> face = add_polygon(m, *quad, material)) {
                if (dot(face_normal(m, face.value()), want[k]) < 0) flip(m, {face.value()});
                uv_fit(m, face.value(), {0, 0}, {1, 1});
                out.push_back(face.value());
            }
            ++k;
        }
    }
    return out;
}

std::vector<int> add_wall_strip(Mesh& m, const std::vector<Vec3>& line, double height, int material) {
    std::vector<int> out;
    for (std::size_t i = 0; i + 1 < line.size(); ++i) {
        const Vec3& a = line[i];
        const Vec3 b{line[i + 1][0], a[1], line[i + 1][2]};
        if (const Result<int> face =
                add_polygon(m, {{a[0], a[1] - height, a[2]}, {b[0], a[1] - height, b[2]}, b, a}, material)) {
            const Vec3 left{-(b[2] - a[2]), 0.0, b[0] - a[0]};
            if (dot(face_normal(m, face.value()), left) < 0) flip(m, {face.value()});
            uv_fit(m, face.value(), {0, 0}, {1, 1});
            out.push_back(face.value());
        }
    }
    return out;
}

// --- changing ---

void translate(Mesh& m, const std::set<int>& points, const Vec3& by) {
    for (const int p : points)
        if (valid_point(m, p)) m.points[p] = add(m.points[p], by);
}

void transform(Mesh& m, const std::set<int>& points, const std::array<double, 9>& k, const Vec3& pivot) {
    for (const int p : points) {
        if (!valid_point(m, p)) continue;
        const Vec3 d = sub(m.points[p], pivot);
        m.points[p] = {pivot[0] + k[0] * d[0] + k[1] * d[1] + k[2] * d[2],
                       pivot[1] + k[3] * d[0] + k[4] * d[1] + k[5] * d[2],
                       pivot[2] + k[6] * d[0] + k[7] * d[1] + k[8] * d[2]};
    }
}

std::array<double, 9> rotation_about(int axis, double degrees) {
    const double a = degrees * std::numbers::pi / 180.0, c = std::cos(a), s = std::sin(a);
    if (axis == 0) return {1, 0, 0, 0, c, -s, 0, s, c};
    if (axis == 1) return {c, 0, s, 0, 1, 0, -s, 0, c};
    return {c, -s, 0, s, c, 0, 0, 0, 1};
}

std::vector<int> extrude_faces(Mesh& m, const std::vector<int>& faces, const Vec3& by) {
    std::set<int> chosen;
    for (const int f : faces)
        if (valid_face(m, f)) chosen.insert(f);
    // A directed edge of the set whose reverse is not in it lies on the border.
    std::set<std::pair<int, int>> directed;
    for (const int f : chosen) {
        const Face& face = m.faces[f];
        for (std::size_t i = 0; i < face.v.size(); ++i) directed.insert({face.v[i], face.v[(i + 1) % face.v.size()]});
    }
    std::map<int, int> copy;
    for (const int f : chosen)
        for (int& p : m.faces[f].v) {
            auto [it, added] = copy.try_emplace(p, 0);
            if (added) it->second = add_point(m, add(m.points[p], by));
            p = it->second;
        }
    std::vector<int> sides;
    for (const auto& [a, b] : directed) {
        if (directed.count({b, a}) != 0) continue;
        const int material = m.faces[*chosen.begin()].material;
        const int side = add_face(m, {a, b, copy[b], copy[a]}, material);
        uv_fit(m, side, {0, 0}, {1, 1});
        sides.push_back(side);
    }
    return sides;
}

std::vector<int> extrude_edges(Mesh& m, const std::vector<Edge>& chosen, const Vec3& by, std::vector<Edge>* moved) {
    std::map<int, int> copy;
    std::vector<int> made;
    for (const Edge& e : chosen) {
        if (!valid_point(m, e.first) || !valid_point(m, e.second)) continue;
        for (const int p : {e.first, e.second})
            if (copy.count(p) == 0) copy[p] = add_point(m, add(m.points[p], by));
        // The new face runs against the face the edge already has, so both are seen from the same side.
        int a = e.first, b = e.second;
        for (const int f : faces_of_edge(m, e)) {
            const Face& face = m.faces[f];
            for (std::size_t i = 0; i < face.v.size(); ++i)
                if (face.v[i] == e.first && face.v[(i + 1) % face.v.size()] == e.second) std::swap(a, b);
            break;
        }
        const std::vector<int> around = faces_of_edge(m, e);
        const int face = add_face(m, {a, b, copy[b], copy[a]}, around.empty() ? -1 : m.faces[around[0]].material);
        uv_fit(m, face, {0, 0}, {1, 1});
        made.push_back(face);
        if (moved != nullptr) moved->push_back(edge_of(copy[e.first], copy[e.second]));
    }
    return made;
}

Result<int> split_edge(Mesh& m, Edge e, double t) {
    if (!valid_point(m, e.first) || !valid_point(m, e.second)) return Result<int>::fail("no such edge");
    const std::vector<int> around = faces_of_edge(m, e);
    if (around.empty()) return Result<int>::fail("no face has this edge");
    t = std::clamp(t, 0.001, 0.999);
    const int point = add_point(m, add(mul(m.points[e.first], 1.0 - t), mul(m.points[e.second], t)));
    for (const int f : around) {
        Face& face = m.faces[f];
        for (std::size_t i = 0; i < face.v.size(); ++i) {
            const std::size_t j = (i + 1) % face.v.size();
            if (edge_of(face.v[i], face.v[j]) != e) continue;
            const double k = face.v[i] == e.first ? t : 1.0 - t;
            const Uv uv{face.uv[i][0] * (1.0 - k) + face.uv[j][0] * k, face.uv[i][1] * (1.0 - k) + face.uv[j][1] * k};
            face.v.insert(face.v.begin() + static_cast<std::ptrdiff_t>(i) + 1, point);
            face.uv.insert(face.uv.begin() + static_cast<std::ptrdiff_t>(i) + 1, uv);
            break;
        }
    }
    return Result<int>::ok(point);
}

Result<int> split_face(Mesh& m, int face, int point_a, int point_b) {
    if (!valid_face(m, face)) return Result<int>::fail("no such face");
    Face& f = m.faces[face];
    const auto ia = std::find(f.v.begin(), f.v.end(), point_a), ib = std::find(f.v.begin(), f.v.end(), point_b);
    if (ia == f.v.end() || ib == f.v.end()) return Result<int>::fail("both points must belong to the face");
    std::size_t a = static_cast<std::size_t>(ia - f.v.begin()), b = static_cast<std::size_t>(ib - f.v.begin());
    if (a > b) std::swap(a, b);
    if (b - a < 2 || a + f.v.size() - b < 2)
        return Result<int>::fail("the points are neighbours: there is nothing to cut");
    Face one = f, two = f;
    one.v.assign(f.v.begin() + static_cast<std::ptrdiff_t>(a), f.v.begin() + static_cast<std::ptrdiff_t>(b) + 1);
    one.uv.assign(f.uv.begin() + static_cast<std::ptrdiff_t>(a), f.uv.begin() + static_cast<std::ptrdiff_t>(b) + 1);
    two.v.assign(f.v.begin() + static_cast<std::ptrdiff_t>(b), f.v.end());
    two.uv.assign(f.uv.begin() + static_cast<std::ptrdiff_t>(b), f.uv.end());
    two.v.insert(two.v.end(), f.v.begin(), f.v.begin() + static_cast<std::ptrdiff_t>(a) + 1);
    two.uv.insert(two.uv.end(), f.uv.begin(), f.uv.begin() + static_cast<std::ptrdiff_t>(a) + 1);
    m.faces[face] = std::move(one);
    m.faces.push_back(std::move(two));
    return Result<int>::ok(static_cast<int>(m.faces.size()) - 1);
}

int knife(Mesh& m, int from, int to, const Vec3& eye) {
    const int count = static_cast<int>(m.points.size());
    if (from < 0 || to < 0 || from >= count || to >= count || from == to) return 0;
    const Vec3 p = m.points[static_cast<std::size_t>(from)], q = m.points[static_cast<std::size_t>(to)];
    const Vec3 line = sub(q, p);
    const double span2 = dot(line, line);
    Vec3 normal = cross(sub(p, eye), sub(q, eye));
    if (span2 < 1e-12 || length(normal) < 1e-12) return 0;
    normal = unit(normal);
    const double eps = 1e-7 * std::max(1.0, std::sqrt(span2));
    const auto side = [&](int i) { return dot(sub(m.points[static_cast<std::size_t>(i)], eye), normal); };
    const auto along = [&](const Vec3& x) { return dot(sub(x, p), line) / span2; };
    enum class Step { None, Reach, Walk, Corner, Edge };
    int cuts = 0, at_point = from;
    double at = 0.0;
    for (int guard = 0; guard < 512 && at_point != to; ++guard) {
        Step step = Step::None;
        int step_face = -1, step_point = -1, edge_a = -1, edge_b = -1;
        double edge_t = 0.0, step_along = 2.0;
        bool beside = false;
        for (std::size_t f = 0; f < m.faces.size() && step != Step::Reach; ++f) {
            const std::vector<int>& v = m.faces[f].v;
            const auto here = std::find(v.begin(), v.end(), at_point);
            if (here == v.end()) continue;
            const std::size_t n = v.size(), i = static_cast<std::size_t>(here - v.begin());
            const int before = v[(i + n - 1) % n], after = v[(i + 1) % n];
            if (std::find(v.begin(), v.end(), to) != v.end()) {
                step = Step::Reach;
                step_face = static_cast<int>(f);
                beside = to == before || to == after;
                break;
            }
            for (std::size_t k = 0; k < n; ++k) {
                const int a = v[k], b = v[(k + 1) % n];
                if (a == at_point) continue;
                const double da = side(a);
                if (std::abs(da) < eps) {
                    // A corner on the line: the cut goes to it, or along the edge that is already there.
                    if (const double s = along(m.points[static_cast<std::size_t>(a)]);
                        s > at + 1e-7 && s < step_along) {
                        step = a == before || a == after ? Step::Walk : Step::Corner;
                        step_face = static_cast<int>(f), step_point = a, step_along = s;
                    }
                    continue;
                }
                if (b == at_point) continue;
                const double db = side(b);
                if (std::abs(db) < eps || (da < 0.0) == (db < 0.0)) continue;
                const double t = da / (da - db);
                const Vec3& pa = m.points[static_cast<std::size_t>(a)];
                const Vec3 x = add(pa, mul(sub(m.points[static_cast<std::size_t>(b)], pa), t));
                if (const double s = along(x); s > at + 1e-7 && s < 1.0 + 1e-7 && s < step_along) {
                    step = Step::Edge;
                    step_face = static_cast<int>(f), edge_a = a, edge_b = b, edge_t = t, step_along = s;
                }
            }
        }
        if (step == Step::None) break;
        if (step == Step::Reach) {
            if (!beside && split_face(m, step_face, at_point, to)) ++cuts;
            at_point = to;
            break;
        }
        if (step == Step::Edge) {
            const Result<int> made = split_edge(m, edge_of(edge_a, edge_b), edge_a < edge_b ? edge_t : 1.0 - edge_t);
            if (!made) break;
            step_point = made.value();
        }
        if (step != Step::Walk && split_face(m, step_face, at_point, step_point)) ++cuts;
        at_point = step_point;
        at = step_along;
    }
    return cuts;
}

Result<int> merge_points(Mesh& m, const std::set<int>& points, std::optional<Vec3> at) {
    std::vector<int> list;
    for (const int p : points)
        if (valid_point(m, p)) list.push_back(p);
    if (list.size() < 2) return Result<int>::fail("choose two points or more to merge");
    Vec3 middle{};
    for (const int p : list) middle = add(middle, m.points[p]);
    const int keep = list.front();
    m.points[keep] = at ? *at : mul(middle, 1.0 / static_cast<double>(list.size()));
    std::vector<int> dead;
    for (std::size_t fi = 0; fi < m.faces.size(); ++fi) {
        Face& f = m.faces[fi];
        for (int& p : f.v)
            if (points.count(p) != 0) p = keep;
        // Neighbouring corners that became the same point are one corner.
        for (std::size_t i = 0; i < f.v.size() && f.v.size() > 1;) {
            if (f.v[i] == f.v[(i + 1) % f.v.size()]) {
                f.v.erase(f.v.begin() + static_cast<std::ptrdiff_t>(i));
                f.uv.erase(f.uv.begin() + static_cast<std::ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
        if (f.v.size() < 3) dead.push_back(static_cast<int>(fi));
    }
    remove_faces(m, dead);
    return Result<int>::ok(keep);
}

std::vector<std::vector<int>> close_points(const Mesh& m, double distance, const std::set<int>& among) {
    std::vector<char> used(m.points.size(), 0);
    for (const Face& f : m.faces)
        for (const int p : f.v)
            if (p >= 0 && p < static_cast<int>(m.points.size())) used[static_cast<std::size_t>(p)] = 1;
    // A grid of cells as wide as the distance: a point's near ones are in its cell or one beside it.
    const double cell = std::max(distance, 1e-7);
    const auto cell_of = [cell](const Vec3& p) {
        return std::array<long long, 3>{static_cast<long long>(std::floor(p[0] / cell)),
                                        static_cast<long long>(std::floor(p[1] / cell)),
                                        static_cast<long long>(std::floor(p[2] / cell))};
    };
    std::map<std::array<long long, 3>, std::vector<int>> grid;
    std::vector<int> taken;
    for (std::size_t i = 0; i < m.points.size(); ++i) {
        if (used[i] == 0 || (!among.empty() && among.count(static_cast<int>(i)) == 0)) continue;
        taken.push_back(static_cast<int>(i));
        grid[cell_of(m.points[i])].push_back(static_cast<int>(i));
    }
    std::vector<int> root(m.points.size());
    for (std::size_t i = 0; i < root.size(); ++i) root[i] = static_cast<int>(i);
    const auto find = [&root](int p) {
        while (root[static_cast<std::size_t>(p)] != p) {
            root[static_cast<std::size_t>(p)] = root[static_cast<std::size_t>(root[static_cast<std::size_t>(p)])];
            p = root[static_cast<std::size_t>(p)];
        }
        return p;
    };
    for (const int i : taken) {
        const std::array<long long, 3> at = cell_of(m.points[static_cast<std::size_t>(i)]);
        for (long long dx = -1; dx <= 1; ++dx)
            for (long long dy = -1; dy <= 1; ++dy)
                for (long long dz = -1; dz <= 1; ++dz) {
                    const auto near = grid.find({at[0] + dx, at[1] + dy, at[2] + dz});
                    if (near == grid.end()) continue;
                    for (const int j : near->second) {
                        if (j >= i || length(sub(m.points[static_cast<std::size_t>(i)],
                                                 m.points[static_cast<std::size_t>(j)])) > distance)
                            continue;
                        const int a = find(i), b = find(j);
                        if (a != b) root[static_cast<std::size_t>(std::max(a, b))] = std::min(a, b);
                    }
                }
    }
    std::map<int, std::vector<int>> by_root;
    for (const int i : taken) by_root[find(i)].push_back(i);
    std::vector<std::vector<int>> out;
    for (auto& [first, group] : by_root)
        if (group.size() > 1) out.push_back(std::move(group));
    return out;
}

int weld_groups(Mesh& m, const std::vector<std::vector<int>>& groups, WeldAt at) {
    const std::size_t before = m.points.size();
    std::vector<int> to(m.points.size());
    for (std::size_t i = 0; i < to.size(); ++i) to[i] = static_cast<int>(i);
    int merged = 0;
    for (const std::vector<int>& group : groups) {
        std::vector<int> valid;
        for (const int p : group)
            if (p >= 0 && p < static_cast<int>(m.points.size()) && to[static_cast<std::size_t>(p)] == p)
                valid.push_back(p);
        if (valid.size() < 2) continue;
        const int kept = *std::min_element(valid.begin(), valid.end());
        if (at == WeldAt::Middle) {
            Vec3 sum{};
            for (const int p : valid) sum = add(sum, m.points[static_cast<std::size_t>(p)]);
            m.points[static_cast<std::size_t>(kept)] = mul(sum, 1.0 / static_cast<double>(valid.size()));
        } else {
            m.points[static_cast<std::size_t>(kept)] = m.points[static_cast<std::size_t>(valid.front())];
        }
        for (const int p : valid) to[static_cast<std::size_t>(p)] = kept;
        merged += static_cast<int>(valid.size()) - 1;
    }
    if (merged == 0) return 0;
    std::vector<int> dead;
    // A face by its points from the lowest on, the same way round: two equal ones are one face drawn twice.
    std::set<std::vector<int>> seen;
    for (std::size_t fi = 0; fi < m.faces.size(); ++fi) {
        Face& f = m.faces[fi];
        bool touched = false;
        for (int& p : f.v) {
            if (p < 0 || p >= static_cast<int>(to.size())) continue;
            touched = touched || to[static_cast<std::size_t>(p)] != p;
            p = to[static_cast<std::size_t>(p)];
        }
        for (std::size_t i = 0; i < f.v.size() && f.v.size() > 1;) {
            if (f.v[i] == f.v[(i + 1) % f.v.size()]) {
                f.v.erase(f.v.begin() + static_cast<std::ptrdiff_t>(i));
                if (i < f.uv.size()) f.uv.erase(f.uv.begin() + static_cast<std::ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
        if (f.v.size() < 3) {
            dead.push_back(static_cast<int>(fi));
            continue;
        }
        std::vector<int> ring = f.v;
        std::rotate(ring.begin(), std::min_element(ring.begin(), ring.end()), ring.end());
        // Only a face the weld changed can have become a copy; two the mesh already had alike are left alone.
        if (!seen.insert(ring).second && touched) dead.push_back(static_cast<int>(fi));
    }
    remove_faces(m, dead);
    compact(m);
    return static_cast<int>(before) - static_cast<int>(m.points.size());
}

int weld(Mesh& m, double distance) {
    const std::size_t before = m.points.size();
    compact(m);
    (void)weld_groups(m, close_points(m, distance), WeldAt::First);
    return static_cast<int>(before) - static_cast<int>(m.points.size());
}

void flip(Mesh& m, const std::vector<int>& faces) {
    for (const int f : faces) {
        if (!valid_face(m, f)) continue;
        std::reverse(m.faces[f].v.begin(), m.faces[f].v.end());
        std::reverse(m.faces[f].uv.begin(), m.faces[f].uv.end());
    }
}

void remove_faces(Mesh& m, std::vector<int> faces) {
    std::sort(faces.begin(), faces.end());
    faces.erase(std::unique(faces.begin(), faces.end()), faces.end());
    for (auto it = faces.rbegin(); it != faces.rend(); ++it)
        if (valid_face(m, *it)) m.faces.erase(m.faces.begin() + *it);
}

void remove_points(Mesh& m, const std::set<int>& points) {
    std::vector<int> dead;
    for (std::size_t fi = 0; fi < m.faces.size(); ++fi)
        for (const int p : m.faces[fi].v)
            if (points.count(p) != 0) {
                dead.push_back(static_cast<int>(fi));
                break;
            }
    remove_faces(m, dead);
    compact(m);
}

void compact(Mesh& m) {
    std::vector<int> to(m.points.size(), -1);
    for (const Face& f : m.faces)
        for (const int p : f.v) to[static_cast<std::size_t>(p)] = 0;
    std::vector<Vec3> kept;
    for (std::size_t i = 0; i < m.points.size(); ++i) {
        if (to[i] < 0) continue;
        to[i] = static_cast<int>(kept.size());
        kept.push_back(m.points[i]);
    }
    for (Face& f : m.faces)
        for (int& p : f.v) p = to[static_cast<std::size_t>(p)];
    m.points = std::move(kept);
}

Mesh extract_faces(const Mesh& m, const std::vector<int>& faces) {
    Mesh out;
    for (const int f : std::set<int>(faces.begin(), faces.end())) {
        if (!valid_face(m, f)) continue;
        Face face = m.faces[static_cast<std::size_t>(f)];
        if (face.material >= 0 && face.material < static_cast<int>(m.materials.size()))
            face.material = material_index(out, m.materials[static_cast<std::size_t>(face.material)]);
        else
            face.material = -1;
        out.faces.push_back(std::move(face));
    }
    out.points = m.points;
    compact(out);
    return out;
}

int weld_onto(Mesh& m, int first_new, double distance) {
    const std::size_t old = static_cast<std::size_t>(std::clamp(first_new, 0, static_cast<int>(m.points.size())));
    std::vector<int> to(m.points.size());
    int gone = 0;
    for (std::size_t i = 0; i < m.points.size(); ++i) {
        to[i] = static_cast<int>(i);
        if (i < old) continue;
        double nearest = distance;
        for (std::size_t j = 0; j < old; ++j)
            if (const double far = length(sub(m.points[i], m.points[j])); far <= nearest) {
                nearest = far;
                to[i] = static_cast<int>(j);
            }
        if (to[i] != static_cast<int>(i)) ++gone;
    }
    if (gone == 0) return 0;
    std::vector<int> dead;
    for (std::size_t fi = 0; fi < m.faces.size(); ++fi) {
        Face& f = m.faces[fi];
        for (int& p : f.v) p = to[static_cast<std::size_t>(p)];
        for (std::size_t i = 0; i < f.v.size() && f.v.size() > 1;) {
            if (f.v[i] == f.v[(i + 1) % f.v.size()]) {
                f.v.erase(f.v.begin() + static_cast<std::ptrdiff_t>(i));
                if (i < f.uv.size()) f.uv.erase(f.uv.begin() + static_cast<std::ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
        if (f.v.size() < 3) dead.push_back(static_cast<int>(fi));
    }
    remove_faces(m, dead);
    compact(m);
    return gone;
}

std::vector<int> append(Mesh& m, const Mesh& other) {
    const int base = static_cast<int>(m.points.size());
    m.points.insert(m.points.end(), other.points.begin(), other.points.end());
    std::vector<int> made;
    for (Face face : other.faces) {
        for (int& p : face.v) p += base;
        face.material = face.material >= 0 && face.material < static_cast<int>(other.materials.size())
                            ? material_index(m, other.materials[static_cast<std::size_t>(face.material)])
                            : -1;
        made.push_back(static_cast<int>(m.faces.size()));
        m.faces.push_back(std::move(face));
    }
    return made;
}

int clip_plane(Mesh& m, const Vec3& point, const Vec3& normal) {
    const Vec3 n = unit(normal);
    if (length(n) < 0.5) return 0;
    constexpr double kOn = 1e-7;
    std::vector<double> side(m.points.size());
    for (std::size_t i = 0; i < m.points.size(); ++i) side[i] = dot(sub(m.points[i], point), n);
    // One new point for an edge both its faces are cut at, so the cut stays closed.
    std::map<Edge, int> cuts;
    std::vector<int> dead;
    int changed = 0;
    const std::size_t count = m.faces.size();
    for (std::size_t fi = 0; fi < count; ++fi) {
        const Face before = m.faces[fi];
        const std::size_t corners = before.v.size();
        bool in_front = false, behind = false;
        for (const int p : before.v) {
            in_front = in_front || side[static_cast<std::size_t>(p)] > kOn;
            behind = behind || side[static_cast<std::size_t>(p)] < -kOn;
        }
        if (!behind) continue;
        ++changed;
        if (!in_front) {
            dead.push_back(static_cast<int>(fi));
            continue;
        }
        Face cut = before;
        cut.v.clear();
        cut.uv.clear();
        for (std::size_t i = 0; i < corners; ++i) {
            const int a = before.v[i], b = before.v[(i + 1) % corners];
            const double da = side[static_cast<std::size_t>(a)], db = side[static_cast<std::size_t>(b)];
            const bool has_uv = before.uv.size() == corners;
            if (da >= -kOn) {
                cut.v.push_back(a);
                if (has_uv) cut.uv.push_back(before.uv[i]);
            }
            if ((da > kOn && db < -kOn) || (da < -kOn && db > kOn)) {
                const Edge e = edge_of(a, b);
                // Measured from the edge's lower point, so both faces of the edge find the same place.
                const double de = side[static_cast<std::size_t>(e.first)],
                             dn = side[static_cast<std::size_t>(e.second)];
                const double te = de / (de - dn);
                auto found = cuts.find(e);
                if (found == cuts.end()) {
                    const Vec3& pe = m.points[static_cast<std::size_t>(e.first)];
                    const Vec3& pn = m.points[static_cast<std::size_t>(e.second)];
                    m.points.push_back(add(pe, mul(sub(pn, pe), te)));
                    side.push_back(0.0);
                    found = cuts.emplace(e, static_cast<int>(m.points.size()) - 1).first;
                }
                cut.v.push_back(found->second);
                if (has_uv) {
                    const double t = da / (da - db);
                    const Uv& ua = before.uv[i];
                    const Uv& ub = before.uv[(i + 1) % corners];
                    cut.uv.push_back({ua[0] + (ub[0] - ua[0]) * t, ua[1] + (ub[1] - ua[1]) * t});
                }
            }
        }
        if (cut.v.size() < 3)
            dead.push_back(static_cast<int>(fi));
        else
            m.faces[fi] = std::move(cut);
    }
    remove_faces(m, dead);
    compact(m);
    return changed;
}

int clip_box(Mesh& m, const Vec3& lo, const Vec3& hi) {
    int changed = 0;
    for (int axis = 0; axis < 3; ++axis) {
        Vec3 n{0, 0, 0};
        n[static_cast<std::size_t>(axis)] = 1.0;
        changed += clip_plane(m, {std::min(lo[0], hi[0]), std::min(lo[1], hi[1]), std::min(lo[2], hi[2])}, n);
        n[static_cast<std::size_t>(axis)] = -1.0;
        changed += clip_plane(m, {std::max(lo[0], hi[0]), std::max(lo[1], hi[1]), std::max(lo[2], hi[2])}, n);
    }
    return changed;
}

void set_double_sided(Mesh& m, const std::vector<int>& faces, bool on) {
    for (const int f : faces)
        if (valid_face(m, f)) m.faces[f].double_sided = on;
}

void set_material(Mesh& m, const std::vector<int>& faces, int material) {
    for (const int f : faces)
        if (valid_face(m, f)) m.faces[f].material = material;
}

// --- selecting ---

std::vector<int> grow_faces(const Mesh& m, const std::vector<int>& faces) {
    const std::set<int> points = points_of_faces(m, faces);
    std::vector<int> out;
    for (std::size_t fi = 0; fi < m.faces.size(); ++fi)
        for (const int p : m.faces[fi].v)
            if (points.count(p) != 0) {
                out.push_back(static_cast<int>(fi));
                break;
            }
    return out;
}

std::vector<int> linked_faces(const Mesh& m, const std::vector<int>& seed) {
    std::vector<int> now = seed;
    for (;;) {
        std::vector<int> next = grow_faces(m, now);
        if (next.size() == now.size()) return next;
        now = std::move(next);
    }
}

namespace {

Uv mix(const Uv& a, const Uv& b, double t) { return {a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t}; }
Vec3 mix(const Vec3& a, const Vec3& b, double t) { return add(mul(a, 1.0 - t), mul(b, t)); }

}  // namespace

std::vector<int> subdivide_faces(Mesh& m, const std::vector<int>& faces, int cuts) {
    std::vector<int> made;
    cuts = std::clamp(cuts, 1, 16);
    const int n = cuts + 1;
    std::set<int> chosen;
    for (const int f : faces)
        if (valid_face(m, f) && m.faces[f].v.size() >= 3) chosen.insert(f);
    if (chosen.empty()) return made;
    // The new points of every edge of the chosen faces, from the edge's lower point to its higher one.
    std::map<Edge, std::vector<int>> on_edge;
    for (const int f : chosen) {
        const std::vector<int>& v = m.faces[f].v;
        for (std::size_t i = 0; i < v.size(); ++i) {
            const Edge e = edge_of(v[i], v[(i + 1) % v.size()]);
            if (on_edge.count(e) != 0) continue;
            std::vector<int>& points = on_edge[e];
            const Vec3 a = m.points[e.first], b = m.points[e.second];
            for (int k = 1; k < n; ++k) points.push_back(add_point(m, mix(a, b, static_cast<double>(k) / n)));
        }
    }
    // The point `k` of `n` steps from a to b along their edge.
    const auto along = [&](int a, int b, int k) {
        if (k == 0) return a;
        if (k == n) return b;
        const std::vector<int>& points = on_edge[edge_of(a, b)];
        return points[static_cast<std::size_t>(a < b ? k - 1 : n - k - 1)];
    };
    // The neighbours that stay whole take the points into their outline.
    for (std::size_t f = 0; f < m.faces.size(); ++f) {
        if (chosen.count(static_cast<int>(f)) != 0) continue;
        Face& face = m.faces[f];
        for (std::size_t i = 0; i < face.v.size(); ++i) {
            const std::size_t j = (i + 1) % face.v.size();
            const int a = face.v[i], b = face.v[j];
            if (on_edge.count(edge_of(a, b)) == 0) continue;
            const Uv ua = face.uv[i], ub = face.uv[j];
            for (int k = 1; k < n; ++k) {
                face.v.insert(face.v.begin() + static_cast<std::ptrdiff_t>(i) + k, along(a, b, k));
                face.uv.insert(face.uv.begin() + static_cast<std::ptrdiff_t>(i) + k,
                               mix(ua, ub, static_cast<double>(k) / n));
            }
            i += static_cast<std::size_t>(n - 1);
        }
    }
    for (const int f : chosen) {
        const Face whole = m.faces[f];
        const std::vector<int>& v = whole.v;
        bool first = true;
        const auto put = [&](std::vector<int> points, std::vector<Uv> uvs) {
            Face part = whole;
            part.v = std::move(points);
            part.uv = std::move(uvs);
            if (first) {
                m.faces[f] = std::move(part);
                made.push_back(f);
                first = false;
            } else {
                m.faces.push_back(std::move(part));
                made.push_back(static_cast<int>(m.faces.size()) - 1);
            }
        };
        if (v.size() == 4) {
            // (i, j): i of n steps from corner 0 to corner 1, j of n toward corner 3.
            std::vector<int> grid(static_cast<std::size_t>((n + 1) * (n + 1)), -1);
            std::vector<Uv> uv(grid.size());
            const auto at = [n](int i, int j) { return static_cast<std::size_t>(j * (n + 1) + i); };
            for (int j = 0; j <= n; ++j)
                for (int i = 0; i <= n; ++i) {
                    const double s = static_cast<double>(i) / n, t = static_cast<double>(j) / n;
                    uv[at(i, j)] = mix(mix(whole.uv[0], whole.uv[1], s), mix(whole.uv[3], whole.uv[2], s), t);
                    int point = -1;
                    if (j == 0) {
                        point = along(v[0], v[1], i);
                    } else if (j == n) {
                        point = along(v[3], v[2], i);
                    } else if (i == 0) {
                        point = along(v[0], v[3], j);
                    } else if (i == n) {
                        point = along(v[1], v[2], j);
                    } else {
                        point = add_point(
                            m, mix(mix(m.points[v[0]], m.points[v[1]], s), mix(m.points[v[3]], m.points[v[2]], s), t));
                    }
                    grid[at(i, j)] = point;
                }
            for (int j = 0; j < n; ++j)
                for (int i = 0; i < n; ++i)
                    put({grid[at(i, j)], grid[at(i + 1, j)], grid[at(i + 1, j + 1)], grid[at(i, j + 1)]},
                        {uv[at(i, j)], uv[at(i + 1, j)], uv[at(i + 1, j + 1)], uv[at(i, j + 1)]});
        } else if (v.size() == 3) {
            // (i, j): i of n steps toward corner 1 and j toward corner 2, i + j <= n.
            std::map<std::pair<int, int>, int> grid;
            const auto uv_at = [&](int i, int j) {
                const double s = static_cast<double>(i) / n, t = static_cast<double>(j) / n;
                return Uv{
                    whole.uv[0][0] + (whole.uv[1][0] - whole.uv[0][0]) * s + (whole.uv[2][0] - whole.uv[0][0]) * t,
                    whole.uv[0][1] + (whole.uv[1][1] - whole.uv[0][1]) * s + (whole.uv[2][1] - whole.uv[0][1]) * t};
            };
            for (int j = 0; j <= n; ++j)
                for (int i = 0; i + j <= n; ++i) {
                    int point = -1;
                    if (j == 0) {
                        point = along(v[0], v[1], i);
                    } else if (i == 0) {
                        point = along(v[0], v[2], j);
                    } else if (i + j == n) {
                        point = along(v[1], v[2], j);
                    } else {
                        const double s = static_cast<double>(i) / n, t = static_cast<double>(j) / n;
                        point = add_point(m, add(m.points[v[0]], add(mul(sub(m.points[v[1]], m.points[v[0]]), s),
                                                                     mul(sub(m.points[v[2]], m.points[v[0]]), t))));
                    }
                    grid[{i, j}] = point;
                }
            for (int j = 0; j < n; ++j)
                for (int i = 0; i + j < n; ++i) {
                    put({grid[{i, j}], grid[{i + 1, j}], grid[{i, j + 1}]},
                        {uv_at(i, j), uv_at(i + 1, j), uv_at(i, j + 1)});
                    if (i + j + 2 <= n)
                        put({grid[{i + 1, j}], grid[{i + 1, j + 1}], grid[{i, j + 1}]},
                            {uv_at(i + 1, j), uv_at(i + 1, j + 1), uv_at(i, j + 1)});
                }
        } else {
            // A fan about the middle, a triangle to every piece of the outline.
            Vec3 middle{};
            Uv middle_uv{0, 0};
            for (std::size_t i = 0; i < v.size(); ++i) {
                middle = add(middle, m.points[v[i]]);
                middle_uv = {middle_uv[0] + whole.uv[i][0], middle_uv[1] + whole.uv[i][1]};
            }
            const double share = 1.0 / static_cast<double>(v.size());
            const int centre = add_point(m, mul(middle, share));
            middle_uv = {middle_uv[0] * share, middle_uv[1] * share};
            for (std::size_t i = 0; i < v.size(); ++i) {
                const std::size_t j = (i + 1) % v.size();
                for (int k = 0; k < n; ++k)
                    put({centre, along(v[i], v[j], k), along(v[i], v[j], k + 1)},
                        {middle_uv, mix(whole.uv[i], whole.uv[j], static_cast<double>(k) / n),
                         mix(whole.uv[i], whole.uv[j], static_cast<double>(k + 1) / n)});
            }
        }
    }
    return made;
}

Result<int> poke_face(Mesh& m, int face, const Vec3& at) {
    if (!valid_face(m, face) || m.faces[face].v.size() < 3) return Result<int>::fail("no such face");
    const Face whole = m.faces[face];
    const Vec3 normal = face_normal(m, face);
    const Vec3 on = sub(at, mul(normal, dot(sub(at, m.points[whole.v[0]]), normal)));
    // The coordinates of the point: from the triangle of the face's fan it lies in (the nearest one otherwise).
    Uv uv = whole.uv[0];
    double best = 1e30;
    for (const std::array<int, 3>& tri : triangulate(whole)) {
        const Vec3 &a = m.points[whole.v[static_cast<std::size_t>(tri[0])]],
                   &b = m.points[whole.v[static_cast<std::size_t>(tri[1])]],
                   &c = m.points[whole.v[static_cast<std::size_t>(tri[2])]];
        const Vec3 e1 = sub(b, a), e2 = sub(c, a), d = sub(on, a);
        const double d11 = dot(e1, e1), d12 = dot(e1, e2), d22 = dot(e2, e2), den = d11 * d22 - d12 * d12;
        if (std::abs(den) < 1e-18) continue;
        const double s = (dot(d, e1) * d22 - dot(d, e2) * d12) / den, t = (dot(d, e2) * d11 - dot(d, e1) * d12) / den;
        const double outside = std::max({-s, -t, s + t - 1.0, 0.0});
        if (outside >= best) continue;
        best = outside;
        const Uv &ua = whole.uv[static_cast<std::size_t>(tri[0])], &ub = whole.uv[static_cast<std::size_t>(tri[1])],
                 &uc = whole.uv[static_cast<std::size_t>(tri[2])];
        uv = {ua[0] + (ub[0] - ua[0]) * s + (uc[0] - ua[0]) * t, ua[1] + (ub[1] - ua[1]) * s + (uc[1] - ua[1]) * t};
    }
    if (best > 1e-6) return Result<int>::fail("the point is not on the face");
    const int point = add_point(m, on);
    for (std::size_t i = 0; i < whole.v.size(); ++i) {
        const std::size_t j = (i + 1) % whole.v.size();
        Face part = whole;
        part.v = {point, whole.v[i], whole.v[j]};
        part.uv = {uv, whole.uv[i], whole.uv[j]};
        if (i == 0) {
            m.faces[face] = std::move(part);
        } else {
            m.faces.push_back(std::move(part));
        }
    }
    return Result<int>::ok(point);
}

Result<std::vector<int>> loop_cut(Mesh& m, Edge start, double t, const std::set<Edge>* only) {
    using R = Result<std::vector<int>>;
    if (faces_of_edge(m, start).empty()) return R::fail("no face has this edge");
    // The ring: across each quad to the edge opposite, both ways from the start. Each edge with the direction the
    // cut's `t` runs in, so the cut does not zigzag.
    struct Step {
        int from, to;
    };
    std::vector<Step> ring{{start.first, start.second}};
    std::set<Edge> in_ring{start};
    std::set<int> crossed;
    for (int way = 0; way < 2; ++way) {
        Step at = ring.front();
        for (;;) {
            bool went = false;
            for (const int f : faces_of_edge(m, edge_of(at.from, at.to))) {
                const std::vector<int>& v = m.faces[f].v;
                if (v.size() != 4 || crossed.count(f) != 0) continue;
                std::size_t i = 0;
                while (i < 4 && !(edge_of(v[i], v[(i + 1) % 4]) == edge_of(at.from, at.to))) ++i;
                if (i == 4) continue;
                // v[i] -> v[i+1] here; opposite runs v[i+3] <- v[i+2]: `from` stays on the same side.
                const bool same = v[i] == at.from;
                const Step next = same ? Step{v[(i + 3) % 4], v[(i + 2) % 4]} : Step{v[(i + 2) % 4], v[(i + 3) % 4]};
                const Edge e = edge_of(next.from, next.to);
                if (only != nullptr && only->count(e) == 0) continue;
                crossed.insert(f);
                if (in_ring.insert(e).second) {
                    if (way == 0) {
                        ring.push_back(next);
                    } else {
                        ring.insert(ring.begin(), next);
                    }
                }
                at = next;
                went = true;
                break;
            }
            if (!went) break;
        }
    }
    if (crossed.empty())
        return R::fail("the edge has no quad to cut across (a loop cut runs over four-cornered faces)");
    std::map<Edge, int> point_of;
    std::vector<int> made;
    for (const Step& s : ring) {
        const Edge e = edge_of(s.from, s.to);
        const Result<int> point = split_edge(m, e, s.from == e.first ? t : 1.0 - t);
        if (!point) return R::fail(point.error());
        point_of[e] = point.value();
        made.push_back(point.value());
    }
    for (const int f : crossed) {
        std::vector<int> ends;
        for (const int p : m.faces[f].v)
            if (std::find(made.begin(), made.end(), p) != made.end()) ends.push_back(p);
        if (ends.size() == 2) (void)split_face(m, f, ends[0], ends[1]);
    }
    return R::ok(std::move(made));
}

UvKeep uv_keep(const Mesh& m, const std::set<int>& moving) {
    UvKeep kept;
    for (std::size_t f = 0; f < m.faces.size(); ++f) {
        const Face& face = m.faces[f];
        std::size_t moved = 0;
        for (const int p : face.v) moved += moving.count(p);
        // A face that moves whole carries its picture along; one that stands still is not touched.
        if (moved == 0 || moved == face.v.size() || face.v.size() < 3) continue;
        // The lay-out from the corner triple with the largest area: uv = at + (along_u, along_v) . (p - origin).
        double best = 0.0;
        UvKeep::Lay lay;
        for (std::size_t i = 1; i + 1 < face.v.size(); ++i) {
            const Vec3 e1 = sub(m.points[face.v[i]], m.points[face.v[0]]);
            const Vec3 e2 = sub(m.points[face.v[i + 1]], m.points[face.v[0]]);
            const double d11 = dot(e1, e1), d12 = dot(e1, e2), d22 = dot(e2, e2), den = d11 * d22 - d12 * d12;
            if (den <= best) continue;
            best = den;
            lay.face = static_cast<int>(f);
            lay.origin = m.points[face.v[0]];
            lay.at = face.uv[0];
            for (std::size_t k = 0; k < 2; ++k) {
                const double d1 = face.uv[i][k] - face.uv[0][k], d2 = face.uv[i + 1][k] - face.uv[0][k];
                const double a = (d1 * d22 - d2 * d12) / den, b = (d2 * d11 - d1 * d12) / den;
                (k == 0 ? lay.along_u : lay.along_v) = add(mul(e1, a), mul(e2, b));
            }
        }
        if (best > 1e-18) kept.faces.push_back(lay);
    }
    return kept;
}

void uv_keep_apply(Mesh& m, const UvKeep& kept, const std::set<int>& moving) {
    for (const UvKeep::Lay& lay : kept.faces) {
        if (!valid_face(m, lay.face)) continue;
        Face& face = m.faces[lay.face];
        for (std::size_t i = 0; i < face.v.size() && i < face.uv.size(); ++i) {
            if (moving.count(face.v[i]) == 0) continue;
            const Vec3 d = sub(m.points[face.v[i]], lay.origin);
            face.uv[i] = {lay.at[0] + dot(lay.along_u, d), lay.at[1] + dot(lay.along_v, d)};
        }
    }
}

std::optional<RayHit> ray_faces(const Mesh& m, const Vec3& o, const Vec3& d, bool front_only) {
    std::optional<RayHit> best;
    for (std::size_t fi = 0; fi < m.faces.size(); ++fi) {
        const Face& f = m.faces[fi];
        for (const std::array<int, 3>& tri : triangulate(f)) {
            const Vec3& p0 = m.points[f.v[static_cast<std::size_t>(tri[0])]];
            const Vec3 e1 = sub(m.points[f.v[static_cast<std::size_t>(tri[1])]], p0);
            const Vec3 e2 = sub(m.points[f.v[static_cast<std::size_t>(tri[2])]], p0);
            const Vec3 h = cross(d, e2);
            const double det = dot(e1, h);
            if (std::abs(det) < 1e-12) continue;
            if (front_only && det < 0.0 && !f.double_sided) continue;
            const Vec3 s = sub(o, p0);
            const double u = dot(s, h) / det;
            const Vec3 q = cross(s, e1);
            const double v = dot(d, q) / det, t = dot(e2, q) / det;
            if (u < 0.0 || v < 0.0 || u + v > 1.0 || t <= 1e-9) continue;
            if (!best || t < best->t) best = RayHit{static_cast<int>(fi), t};
        }
    }
    return best;
}

// --- texture coordinates ---

void uv_planar(Mesh& m, const std::vector<int>& faces, double texels_per_metre, int width, int height, Uv offset) {
    if (width <= 0 || height <= 0) return;
    for (const int fi : faces) {
        if (!valid_face(m, fi)) continue;
        Face& f = m.faces[fi];
        Vec3 u, v;
        picture_axes(face_normal(m, fi), &u, &v);
        for (std::size_t i = 0; i < f.v.size(); ++i) {
            const Vec3& p = m.points[f.v[i]];
            f.uv[i] = {dot(p, u) * texels_per_metre / width + offset[0],
                       dot(p, v) * texels_per_metre / height + offset[1]};
        }
    }
}

void uv_fit(Mesh& m, int fi, Uv lo, Uv hi) {
    if (!valid_face(m, fi)) return;
    Face& f = m.faces[fi];
    Vec3 u, v;
    picture_axes(face_normal(m, fi), &u, &v);
    double u0 = 1e30, u1 = -1e30, v0 = 1e30, v1 = -1e30;
    for (const int p : f.v) {
        u0 = std::min(u0, dot(m.points[p], u));
        u1 = std::max(u1, dot(m.points[p], u));
        v0 = std::min(v0, dot(m.points[p], v));
        v1 = std::max(v1, dot(m.points[p], v));
    }
    const double du = std::max(u1 - u0, 1e-9), dv = std::max(v1 - v0, 1e-9);
    for (std::size_t i = 0; i < f.v.size(); ++i) {
        const Vec3& p = m.points[f.v[i]];
        f.uv[i] = {lo[0] + (dot(p, u) - u0) / du * (hi[0] - lo[0]), lo[1] + (dot(p, v) - v0) / dv * (hi[1] - lo[1])};
    }
}

void uv_bounds(const Mesh& m, int fi, Uv* lo, Uv* hi) {
    *lo = {0, 0};
    *hi = {0, 0};
    if (!valid_face(m, fi) || m.faces[fi].uv.empty()) return;
    *lo = *hi = m.faces[fi].uv[0];
    for (const Uv& uv : m.faces[fi].uv)
        for (std::size_t k = 0; k < 2; ++k) {
            (*lo)[k] = std::min((*lo)[k], uv[k]);
            (*hi)[k] = std::max((*hi)[k], uv[k]);
        }
}

void uv_transform(Mesh& m, const std::vector<int>& faces, Uv shift, int quarter_turns, bool mirror_u, bool mirror_v) {
    for (const int fi : faces) {
        if (!valid_face(m, fi)) continue;
        Uv lo, hi;
        uv_bounds(m, fi, &lo, &hi);
        const Uv c{(lo[0] + hi[0]) * 0.5, (lo[1] + hi[1]) * 0.5};
        for (Uv& uv : m.faces[fi].uv) {
            double u = uv[0] - c[0], v = uv[1] - c[1];
            for (int i = 0; i < ((quarter_turns % 4) + 4) % 4; ++i) {
                const double t = u;
                u = -v;
                v = t;
            }
            if (mirror_u) u = -u;
            if (mirror_v) v = -v;
            uv = {u + c[0] + shift[0], v + c[1] + shift[1]};
        }
    }
}

void uv_affine(Mesh& m, const std::vector<int>& faces, Uv shift, double degrees, double scale, Uv about, int width,
               int height) {
    const double w = std::max(1, width), h = std::max(1, height);
    const double a = degrees * std::numbers::pi / 180.0, c = std::cos(a) * scale, s = std::sin(a) * scale;
    for (const int fi : faces) {
        if (!valid_face(m, fi)) continue;
        for (Uv& uv : m.faces[fi].uv) {
            const double x = (uv[0] - about[0]) * w, y = (uv[1] - about[1]) * h;
            uv = {about[0] + (x * c - y * s) / w + shift[0], about[1] + (x * s + y * c) / h + shift[1]};
        }
    }
}

int uv_continue(Mesh& m, int from, const std::vector<int>& faces) {
    if (!valid_face(m, from)) return 0;
    std::set<int> waiting;
    for (const int f : faces)
        if (valid_face(m, f) && f != from) waiting.insert(f);
    std::vector<int> done{from};
    int reached = 0;
    for (std::size_t at = 0; at < done.size() && !waiting.empty(); ++at) {
        const int si = done[at];
        const Face source = m.faces[si];
        const Vec3 ns = face_normal(m, si);
        if (source.uv.size() != source.v.size() || length(ns) < 0.5) continue;
        for (auto it = waiting.begin(); it != waiting.end();) {
            Face& f = m.faces[*it];
            // The edge the two share, by place: a model read from a file has a corner once for every picture that
            // meets in it.
            int p = -1, q = -1;
            const auto same = [&m](int a, int b) { return a == b || length(sub(m.points[a], m.points[b])) < 1e-6; };
            for (std::size_t i = 0; i < f.v.size() && p < 0; ++i) {
                const int a = f.v[i], b = f.v[(i + 1) % f.v.size()];
                for (std::size_t k = 0; k < source.v.size(); ++k) {
                    const int c = source.v[k], d = source.v[(k + 1) % source.v.size()];
                    if ((same(a, c) && same(b, d)) || (same(a, d) && same(b, c))) p = c, q = d;
                }
            }
            const Vec3 nn = face_normal(m, *it);
            if (p < 0 || length(nn) < 0.5) {
                ++it;
                continue;
            }
            const Vec3 origin = m.points[p], e = unit(sub(m.points[q], origin));
            const Vec3 ts = cross(ns, e), tn = cross(nn, e);
            // The source's coordinates as a flat rule over (along the edge, across it): from three of its corners.
            const auto flat = [&](const Vec3& x, const Vec3& across) {
                return std::array<double, 2>{dot(sub(x, origin), e), dot(sub(x, origin), across)};
            };
            std::size_t i0 = 0, i1 = 1, i2 = 2;
            double best = 0.0;
            for (std::size_t i = 2; i < source.v.size(); ++i) {
                const auto a = flat(m.points[source.v[0]], ts), b = flat(m.points[source.v[i - 1]], ts),
                           c = flat(m.points[source.v[i]], ts);
                const double area = std::abs((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]));
                if (area > best) best = area, i1 = i - 1, i2 = i;
            }
            const auto a = flat(m.points[source.v[i0]], ts), b = flat(m.points[source.v[i1]], ts),
                       c = flat(m.points[source.v[i2]], ts);
            const double det = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
            if (std::abs(det) < 1e-12) {
                ++it;
                continue;
            }
            const Uv &ua = source.uv[i0], &ub = source.uv[i1], &uc = source.uv[i2];
            // Faces that look the same way lie on opposite sides of the edge once unfolded; one that is turned
            // inside out is unfolded the other way.
            const double side_s = dot(sub(face_centre(m, si), origin), ts);
            const double side_n = dot(sub(face_centre(m, *it), origin), tn);
            const double sign = side_s * side_n > 0.0 ? -1.0 : 1.0;
            f.uv.resize(f.v.size());
            for (std::size_t i = 0; i < f.v.size(); ++i) {
                auto x = flat(m.points[f.v[i]], tn);
                x[1] *= sign;
                const double l1 = ((x[0] - a[0]) * (c[1] - a[1]) - (x[1] - a[1]) * (c[0] - a[0])) / det;
                const double l2 = ((b[0] - a[0]) * (x[1] - a[1]) - (b[1] - a[1]) * (x[0] - a[0])) / det;
                f.uv[i] = {ua[0] + l1 * (ub[0] - ua[0]) + l2 * (uc[0] - ua[0]),
                           ua[1] + l1 * (ub[1] - ua[1]) + l2 * (uc[1] - ua[1])};
            }
            f.material = source.material;
            done.push_back(*it);
            ++reached;
            it = waiting.erase(it);
        }
    }
    return reached;
}

double texel_density(const Mesh& m, int fi, int width, int height) {
    const double area = face_area(m, fi);
    if (area < 1e-12) return 0.0;
    const Face& f = m.faces[fi];
    double uv_area = 0.0;
    for (std::size_t i = 1; i + 1 < f.uv.size(); ++i)
        uv_area += (f.uv[i][0] - f.uv[0][0]) * (f.uv[i + 1][1] - f.uv[0][1]) -
                   (f.uv[i + 1][0] - f.uv[0][0]) * (f.uv[i][1] - f.uv[0][1]);
    return std::sqrt(std::abs(uv_area) * 0.5 * width * height / area);
}

// --- files ---

std::string write_source(const Mesh& m) {
    std::string out =
        "{\n  \"format\": \"sh-editable-mesh\",\n  \"version\": 1,\n  \"description\": \"The editable source of "
        "the glb beside it (the map editor writes both). Metres in the game's axes: x right, y down, z "
        "forward.\",\n  \"materials\": [";
    for (std::size_t i = 0; i < m.materials.size(); ++i) {
        const Material& k = m.materials[i];
        out += std::string(i ? "," : "") + "\n    {\"texture\": " + json::quote(k.texture);
        if (k.palette >= 0) out += ", \"palette\": " + std::to_string(k.palette);
        if (k.texel_center) out += ", \"texel_center\": true";
        if (k.semi_transparent) out += ", \"semi_transparent\": true";
        if (k.abr >= 0) out += ", \"abr\": " + std::to_string(k.abr);
        out += "}";
    }
    out += std::string(m.materials.empty() ? "" : "\n  ") + "],\n  \"points\": [";
    for (std::size_t i = 0; i < m.points.size(); ++i)
        out += std::string(i ? "," : "") + "\n    [" + number(m.points[i][0]) + ", " + number(m.points[i][1]) + ", " +
               number(m.points[i][2]) + "]";
    out += std::string(m.points.empty() ? "" : "\n  ") + "],\n  \"faces\": [";
    for (std::size_t i = 0; i < m.faces.size(); ++i) {
        const Face& f = m.faces[i];
        out += std::string(i ? "," : "") + "\n    {\"v\": [";
        for (std::size_t k = 0; k < f.v.size(); ++k) out += (k ? ", " : "") + std::to_string(f.v[k]);
        out += "], \"uv\": [";
        for (std::size_t k = 0; k < f.uv.size(); ++k)
            out += std::string(k ? ", " : "") + "[" + number(f.uv[k][0]) + ", " + number(f.uv[k][1]) + "]";
        out += "], \"material\": " + std::to_string(f.material);
        if (f.double_sided) out += ", \"double_sided\": true";
        out += "}";
    }
    out += std::string(m.faces.empty() ? "" : "\n  ") + "]\n}\n";
    return out;
}

Result<Mesh> read_source(std::string_view text) {
    using R = Result<Mesh>;
    const Result<json::Value> parsed = json::parse(text);
    if (!parsed) return R::fail(parsed.error());
    const json::Value& root = parsed.value();
    const json::Value* format = root.find("format");
    if (format == nullptr || !format->is_string() || format->string() != "sh-editable-mesh")
        return R::fail("not an editable mesh (\"format\")");
    Mesh m;
    const auto flag = [](const json::Value& v, std::string_view key) {
        const json::Value* f = v.find(key);
        return f != nullptr && f->is_bool() && f->boolean();
    };
    const auto integer = [](const json::Value& v, std::string_view key, int fallback) {
        const json::Value* f = v.find(key);
        return f != nullptr && f->is_number() ? static_cast<int>(f->number()) : fallback;
    };
    if (const json::Value* list = root.find("materials"); list != nullptr && list->is_array())
        for (const json::Value& v : list->array()) {
            Material k;
            if (const json::Value* t = v.find("texture"); t != nullptr && t->is_string()) k.texture = t->string();
            k.palette = integer(v, "palette", -1);
            k.texel_center = flag(v, "texel_center");
            k.semi_transparent = flag(v, "semi_transparent");
            k.abr = integer(v, "abr", -1);
            m.materials.push_back(std::move(k));
        }
    if (const json::Value* list = root.find("points"); list != nullptr && list->is_array())
        for (const json::Value& v : list->array()) {
            if (!v.is_array() || v.array().size() != 3) return R::fail("a point is [x, y, z]");
            m.points.push_back({v.array()[0].number(), v.array()[1].number(), v.array()[2].number()});
        }
    if (const json::Value* list = root.find("faces"); list != nullptr && list->is_array())
        for (const json::Value& v : list->array()) {
            Face f;
            const json::Value* points = v.find("v");
            const json::Value* uvs = v.find("uv");
            if (points == nullptr || !points->is_array() || points->array().size() < 3)
                return R::fail("a face needs \"v\" with three points or more");
            for (const json::Value& p : points->array()) {
                const int index = p.is_number() ? static_cast<int>(p.number()) : -1;
                if (!valid_point(m, index)) return R::fail("a face names a point the mesh does not have");
                f.v.push_back(index);
            }
            f.uv.assign(f.v.size(), Uv{0, 0});
            if (uvs != nullptr && uvs->is_array())
                for (std::size_t i = 0; i < f.uv.size() && i < uvs->array().size(); ++i) {
                    const json::Value& uv = uvs->array()[i];
                    if (uv.is_array() && uv.array().size() == 2)
                        f.uv[i] = {uv.array()[0].number(), uv.array()[1].number()};
                }
            f.material = integer(v, "material", -1);
            if (f.material >= static_cast<int>(m.materials.size())) f.material = -1;
            f.double_sided = flag(v, "double_sided");
            m.faces.push_back(std::move(f));
        }
    return R::ok(std::move(m));
}

std::vector<std::uint8_t> write_glb(const Mesh& m, std::string_view name) {
    // One primitive a material; every corner a vertex of its own, so each face keeps its flat normal and its own
    // texture coordinates.
    struct Part {
        std::vector<float> position, normal, uv;
        std::vector<std::uint32_t> index;
    };
    std::map<int, Part> parts;
    for (std::size_t fi = 0; fi < m.faces.size(); ++fi) {
        const Face& f = m.faces[fi];
        if (f.v.size() < 3) continue;
        Part& part = parts[f.material >= 0 && f.material < static_cast<int>(m.materials.size()) ? f.material : -1];
        const Vec3 n = face_normal(m, static_cast<int>(fi));
        for (int side = 0; side < (f.double_sided ? 2 : 1); ++side) {
            const auto base = static_cast<std::uint32_t>(part.position.size() / 3);
            const double sign = side == 0 ? 1.0 : -1.0;
            for (std::size_t i = 0; i < f.v.size(); ++i) {
                const Vec3& p = m.points[f.v[i]];
                // The game's axes to the file's: a half turn about z.
                part.position.insert(part.position.end(),
                                     {static_cast<float>(-p[0]), static_cast<float>(-p[1]), static_cast<float>(p[2])});
                part.normal.insert(part.normal.end(),
                                   {static_cast<float>(-n[0] * sign), static_cast<float>(-n[1] * sign),
                                    static_cast<float>(n[2] * sign)});
                part.uv.insert(part.uv.end(), {static_cast<float>(f.uv[i][0]), static_cast<float>(f.uv[i][1])});
            }
            for (const std::array<int, 3>& tri : triangulate(f)) {
                const std::uint32_t a = base + static_cast<std::uint32_t>(tri[0]),
                                    b = base + static_cast<std::uint32_t>(tri[1]),
                                    c = base + static_cast<std::uint32_t>(tri[2]);
                if (side == 0) {
                    part.index.insert(part.index.end(), {a, b, c});
                } else {
                    part.index.insert(part.index.end(), {a, c, b});
                }
            }
        }
    }

    std::vector<std::uint8_t> bin;
    std::string views, accessors, primitives, materials, textures, images;
    int view = 0, accessor = 0, material_count = 0, image_count = 0;
    const auto put = [&](const void* data, std::size_t size, int target) {
        while (bin.size() % 4 != 0) bin.push_back(0);
        views += std::string(view ? "," : "") + "{\"buffer\":0,\"byteOffset\":" + std::to_string(bin.size()) +
                 ",\"byteLength\":" + std::to_string(size) + ",\"target\":" + std::to_string(target) + "}";
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        bin.insert(bin.end(), bytes, bytes + size);
        return view++;
    };
    const auto floats = [&](const std::vector<float>& data, int width, bool bounds) {
        const int v = put(data.data(), data.size() * sizeof(float), 34962);
        std::string text =
            std::string(accessor ? "," : "") + "{\"bufferView\":" + std::to_string(v) +
            ",\"componentType\":5126,\"count\":" + std::to_string(data.size() / static_cast<std::size_t>(width)) +
            ",\"type\":\"" + (width == 3 ? "VEC3" : "VEC2") + "\"";
        if (bounds) {
            float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
            for (std::size_t i = 0; i < data.size(); ++i) {
                lo[i % 3] = std::min(lo[i % 3], data[i]);
                hi[i % 3] = std::max(hi[i % 3], data[i]);
            }
            text += ",\"min\":[" + number(lo[0]) + "," + number(lo[1]) + "," + number(lo[2]) + "],\"max\":[" +
                    number(hi[0]) + "," + number(hi[1]) + "," + number(hi[2]) + "]";
        }
        accessors += text + "}";
        return accessor++;
    };
    for (const auto& [material, part] : parts) {
        if (part.index.empty()) continue;
        const int position = floats(part.position, 3, true), normal = floats(part.normal, 3, false),
                  uv = floats(part.uv, 2, false);
        const int v = put(part.index.data(), part.index.size() * sizeof(std::uint32_t), 34963);
        accessors += ",{\"bufferView\":" + std::to_string(v) +
                     ",\"componentType\":5125,\"count\":" + std::to_string(part.index.size()) + ",\"type\":\"SCALAR\"}";
        const int index = accessor++;
        primitives += std::string(primitives.empty() ? "" : ",") +
                      "{\"attributes\":{\"POSITION\":" + std::to_string(position) +
                      ",\"NORMAL\":" + std::to_string(normal) + ",\"TEXCOORD_0\":" + std::to_string(uv) +
                      "},\"indices\":" + std::to_string(index);
        if (material >= 0) {
            const Material& k = m.materials[static_cast<std::size_t>(material)];
            std::string text = "{\"name\":" + json::quote("material" + std::to_string(material)) +
                               ",\"pbrMetallicRoughness\":{\"metallicFactor\":0,\"roughnessFactor\":1";
            if (!k.texture.empty()) {
                // The engine takes the path as it is; another program finds the picture from the gamedata folder.
                images += std::string(image_count ? "," : "") + "{\"uri\":" + json::quote(k.texture) + "}";
                textures += std::string(image_count ? "," : "") + "{\"source\":" + std::to_string(image_count) + "}";
                text += ",\"baseColorTexture\":{\"index\":" + std::to_string(image_count++) + "}";
            }
            text += "}";
            if (k.semi_transparent) text += ",\"alphaMode\":\"BLEND\"";
            constexpr std::string_view kConvert = "convert/";
            if (k.texel_center && k.texture.rfind(kConvert, 0) == 0) {
                // The importer's keys: the engine then draws the picture as it draws the game's own geometry.
                text += ",\"extras\":{\"png\":" + json::quote(k.texture.substr(kConvert.size())) +
                        ",\"palette\":" + std::to_string(k.palette) +
                        ",\"semi_transparent\":" + (k.semi_transparent ? "true" : "false");
                if (k.abr >= 0) text += ",\"abr\":" + std::to_string(k.abr);
                text += "}";
            } else if (k.palette >= 0 || k.abr >= 0) {
                // A picture that repeats is named by the image alone; its palette and blend still go with it.
                text += ",\"extras\":{\"palette\":" + std::to_string(k.palette);
                if (k.abr >= 0) text += ",\"abr\":" + std::to_string(k.abr);
                text += "}";
            }
            materials += std::string(material_count ? "," : "") + text + "}";
            primitives += ",\"material\":" + std::to_string(material_count++);
        }
        primitives += "}";
    }
    while (bin.size() % 4 != 0) bin.push_back(0);

    std::string js =
        "{\"asset\":{\"version\":\"2.0\",\"generator\":\"Silent Hill PC map "
        "editor\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
        "\"nodes\":[{\"name\":" +
        json::quote(name) + (primitives.empty() ? "" : ",\"mesh\":0") + "}]";
    if (!primitives.empty()) {
        js += ",\"meshes\":[{\"name\":" + json::quote(name) + ",\"primitives\":[" + primitives + "]}]";
        js += ",\"accessors\":[" + accessors + "],\"bufferViews\":[" + views +
              "],\"buffers\":[{\"byteLength\":" + std::to_string(bin.size()) + "}]";
    }
    if (material_count) js += ",\"materials\":[" + materials + "]";
    if (image_count) js += ",\"textures\":[" + textures + "],\"images\":[" + images + "]";
    js += "}";
    while (js.size() % 4 != 0) js.push_back(' ');

    std::vector<std::uint8_t> out;
    const auto u32 = [&out](std::uint32_t v) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    };
    const bool with_bin = !bin.empty();
    u32(0x46546C67);
    u32(2);
    u32(static_cast<std::uint32_t>(12 + 8 + js.size() + (with_bin ? 8 + bin.size() : 0)));
    u32(static_cast<std::uint32_t>(js.size()));
    u32(0x4E4F534A);
    out.insert(out.end(), js.begin(), js.end());
    if (with_bin) {
        u32(static_cast<std::uint32_t>(bin.size()));
        u32(0x004E4942);
        out.insert(out.end(), bin.begin(), bin.end());
    }
    return out;
}

// --- undo ---

Mesh& History::edit(std::string label, int gesture) {
    const bool folds = gesture != 0 && !undo_.empty() && undo_.back().gesture == gesture && redo_.empty();
    if (!folds) {
        undo_.push_back({std::move(label), gesture, mesh_, revision_});
        if (undo_.size() > kMaxSteps) undo_.erase(undo_.begin());
    }
    redo_.clear();
    revision_ = ++counter_;
    return mesh_;
}

void History::cancel() {
    if (undo_.empty()) return;
    mesh_ = std::move(undo_.back().mesh);
    revision_ = undo_.back().revision;
    undo_.pop_back();
}

std::string History::undo() {
    if (undo_.empty()) return {};
    Step step = std::move(undo_.back());
    undo_.pop_back();
    redo_.push_back({step.label, 0, std::move(mesh_), revision_});
    mesh_ = std::move(step.mesh);
    revision_ = step.revision;
    return step.label;
}

std::string History::redo() {
    if (redo_.empty()) return {};
    Step step = std::move(redo_.back());
    redo_.pop_back();
    undo_.push_back({step.label, 0, std::move(mesh_), revision_});
    mesh_ = std::move(step.mesh);
    revision_ = step.revision;
    return step.label;
}

}  // namespace sh::devtools::meshedit
