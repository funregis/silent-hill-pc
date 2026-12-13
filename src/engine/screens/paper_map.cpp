// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/screens/paper_map.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <mutex>
#include <utility>

namespace sh::screens {

namespace {

constexpr int kScreenW = 320;
constexpr int kScreenH = 240;
constexpr std::int32_t kOne = 4096;
constexpr std::int32_t kCellSize = 40 * kOne;  // a world cell, Q12 metres
constexpr int kTile = 128;                     // texels per page tile side
constexpr std::uint8_t kTexturedTranslucentQuad = 0x2E;

// Q12 product with a 64-bit intermediate, as the original's precise multiply.
std::int32_t mul_q12(std::int32_t a, std::int32_t b) {
    return static_cast<std::int32_t>((static_cast<std::int64_t>(a) * b) >> 12);
}

// Texture coordinates packed as the game's 32-bit stores: u + v * 256 + extra * 65536, added with carries.
struct PackedTexel {
    draw2d::TexCoord uv;
    std::uint16_t extra = 0;
};
PackedTexel unpack(std::uint32_t word) {
    return {{static_cast<std::uint8_t>(word), static_cast<std::uint8_t>(word >> 8)},
            static_cast<std::uint16_t>(word >> 16)};
}

std::uint32_t palette_word(std::int16_t x, std::int16_t y) {
    return (static_cast<std::uint32_t>(y) << 6) | ((static_cast<std::uint32_t>(x) >> 4) & 0x3F);
}

// The texture page word of a 4-bit/8-bit page at texel column x, row y (both in texture memory pixels).
std::uint32_t page_word(std::uint32_t depth, std::uint32_t x, std::uint32_t y) {
    return ((depth & 3) << 7) | ((y & 0x100) >> 4) | ((x & 0x3FF) >> 6) | ((y & 0x200) << 2);
}

draw2d::Rgb rgb(const MapRgb& c) {
    return {static_cast<std::uint8_t>(c.r), static_cast<std::uint8_t>(c.g), static_cast<std::uint8_t>(c.b)};
}

draw2d::Point xy(std::int32_t x, std::int32_t y) {
    return {static_cast<std::int16_t>(x), static_cast<std::int16_t>(y)};
}

// World cell of a position: cell -1 starts at 0 (not below it), so 0 itself is in cell -1.
std::int32_t cell_of(std::int32_t p) { return p <= 0 ? (p - kCellSize) / kCellSize : p / kCellSize; }

// Chunk of a position, counted from 1 above 0 and from -1 at 0 and below.
std::int32_t chunk_of(std::int32_t p) { return p > 0 ? p / kCellSize + 1 : p / kCellSize - 1; }

std::int16_t turn_q12(int degrees) {
    return static_cast<std::int16_t>(static_cast<std::int32_t>((static_cast<float>(degrees) / 360.0f) * 4096.0f));
}

std::int32_t grid_coord(const MapPlacementCoord& c, const PaperMapPlayer& p) {
    if (!c.from_position) {
        return c.fixed;
    }
    std::int32_t v = c.axis == 'x' ? p.x : p.z;
    if (c.negate) {
        v = -v;
    }
    v += c.add_metres * kOne;
    // Division by 2^shift toward zero.
    if (v < 0) {
        v += (1 << c.shift) - 1;
    }
    return (v >> c.shift) + c.offset;
}

bool rule_holds(const MapPlacementRule& r, const PaperMapPlayer& p, std::int32_t cx, std::int32_t cz) {
    if (!r.maps.empty() && std::find(r.maps.begin(), r.maps.end(), p.map) == r.maps.end()) {
        return false;
    }
    if (!r.cells.empty()) {
        if (std::none_of(r.cells.begin(), r.cells.end(),
                         [&](const std::array<int, 2>& c) { return c[0] == cx && c[1] == cz; })) {
            return false;
        }
    }
    if (!r.chunks.empty()) {
        const std::int32_t hx = chunk_of(p.x), hz = chunk_of(p.z);
        if (std::none_of(r.chunks.begin(), r.chunks.end(),
                         [&](const std::array<int, 2>& c) { return c[0] == hx && c[1] == hz; })) {
            return false;
        }
    }
    if (r.cell_z_below && !(cz < *r.cell_z_below)) {
        return false;
    }
    if (r.cell_x_in && !(cx >= (*r.cell_x_in)[0] && cx <= (*r.cell_x_in)[1])) {
        return false;
    }
    return true;
}

}  // namespace

PaperMapBook PaperMapBook::build(MapScreenData data, const PaperMapNames& names) {
    PaperMapBook book;
    book.data_ = std::move(data);
    const MapScreenData& d = book.data_;
    auto report = [&](const std::string& what) {
        if (names.report) names.report(what);
    };
    auto page_of = [&](const std::string& name, const char* what) {
        const int n = names.page ? names.page(name) : -1;
        if (n < 0 || n >= kPaperMapPages) {
            report(std::string(what) + ": unknown paper map \"" + name + "\"");
            return -1;
        }
        return n;
    };
    auto file_of = [&](const std::string& name) {
        const int n = names.file ? names.file(name) : -1;
        if (n < 0) report("page_files: unknown disc file \"" + name + "\"");
        return n;
    };

    for (const MapPageFiles& f : d.page_files) {
        const int n = page_of(f.page, "page_files");
        if (n < 0) continue;
        book.pages_[n].image_file = file_of(f.image);
        book.pages_[n].marking_file = f.markings.empty() ? -1 : file_of(f.markings);
    }
    for (const MapPageLink& link : d.links) {
        const int n = page_of(link.page, "links");
        if (n < 0) continue;
        if (!link.up.empty()) book.pages_[n].up = std::max(page_of(link.up, "links"), 0);
        if (!link.down.empty()) book.pages_[n].down = std::max(page_of(link.down, "links"), 0);
    }
    for (std::size_t i = 0; i < d.markings.size(); ++i) {
        const MapPageMarks& pm = d.markings[i];
        const int n = page_of(pm.page, "markings");
        if (n < 0) continue;
        std::vector<std::array<int, 2>> flags;
        for (const MapMark& m : pm.marks) {
            std::array<int, 2> pair{-1, -1};
            for (std::size_t half = 0; half < 2; ++half) {
                pair[half] = names.flag ? names.flag(m.flags[half]) : -1;
                if (pair[half] < 0) {
                    report("markings of " + pm.page + ": unknown event flag \"" + m.flags[half] + "\"");
                }
            }
            flags.push_back(pair);
        }
        for (std::size_t a = 0; a < d.atlases.size(); ++a) {
            if (d.atlases[a].name == pm.atlas) book.pages_[n].atlas = static_cast<int>(a);
        }
        book.pages_[n].marks = static_cast<int>(i);
        book.pages_[n].mark_flags = std::move(flags);
        std::vector<int> stroke_flags;
        for (const MapStroke& st : pm.strokes) {
            const int bit = names.flag ? names.flag(st.flag) : -1;
            if (bit < 0) {
                report("strokes of " + pm.page + ": unknown event flag \"" + st.flag + "\"");
            }
            stroke_flags.push_back(bit);
        }
        book.pages_[n].stroke_flags = std::move(stroke_flags);
    }
    for (std::size_t g = 0; g < d.placement.size(); ++g) {
        for (const std::string& name : d.placement[g].pages) {
            const int n = page_of(name, "player_placement");
            if (n >= 0) book.pages_[n].placements.push_back(static_cast<int>(g));
        }
    }
    return book;
}

const PaperMapPage* PaperMapBook::page(int n) const {
    return n >= 0 && n < kPaperMapPages ? &pages_[static_cast<std::size_t>(n)] : nullptr;
}

namespace {

// The view of a pan point at a zoom, without the "no pan point" test (the close step skips it).
PaperMapView view_through(std::int32_t pan_x, std::int32_t pan_y, std::int32_t zoom) {
    PaperMapView v;
    v.left = static_cast<std::uint16_t>(static_cast<std::uint32_t>(pan_x - mul_q12(zoom, pan_x)) >> 12);
    v.top = static_cast<std::uint16_t>(static_cast<std::uint32_t>(pan_y - mul_q12(zoom, pan_y)) >> 12);
    v.scale = static_cast<std::uint16_t>((zoom >> 1) + kOne / 2);
    return v;
}

}  // namespace

PaperMapView paper_map_view(std::int32_t pan_x, std::int32_t pan_y, std::int32_t zoom) {
    PaperMapView v = view_through(pan_x, pan_y, zoom);
    if (pan_x < 0) {
        v.left = 0;
        v.top = 0;
    }
    return v;
}

PaperMapWideView paper_map_wide_view(std::uint16_t left, std::uint16_t scale, float wide) {
    PaperMapWideView out;
    out.left = left;
    if (wide <= 1.0f) {
        return out;
    }
    const std::int32_t half43 = mul_q12(scale, kScreenW / 2);
    const std::int32_t view_half = static_cast<std::int32_t>(static_cast<float>(half43) * wide);
    std::int32_t centre = left + half43;
    if (view_half * 2 >= kScreenW) {
        centre = kScreenW / 2;
        out.span = {true, 0, kScreenW};
    } else {
        centre = std::max(std::min(centre, kScreenW - view_half), view_half);
        out.span = {true, centre - view_half, centre + view_half};
    }
    out.left = static_cast<std::uint16_t>(centre - half43);
    return out;
}

PaperMapWideSpan paper_map_scene_span(float wide) {
    PaperMapWideSpan out;
    if (wide > 1.0f) {
        out = {true, 0, kScreenW};
    }
    return out;
}

namespace {

// One tile of the page picture: texels u, v into tile (tx, ty), cut_w by cut_h of them, on the screen from corner[0]
// (top left) to corner[1] (bottom right).
draw2d::Polygon page_tile(const PaperMapImage& image, std::uint32_t palette, int shade, int tx, int ty, std::int32_t u,
                          std::int32_t v, std::int16_t cut_w, std::int16_t cut_h,
                          const std::array<draw2d::Point, 2>& corner) {
    const std::uint16_t rg = static_cast<std::uint16_t>(shade + (shade << 8));
    const std::uint32_t column = image.column + static_cast<std::uint32_t>(ty * 16);
    const std::uint32_t page =
        page_word(image.depth, (column + static_cast<std::uint32_t>(tx)) << 6, ((column >> 4) & 1) << 8);
    // The tile's texels are 2 rows per screen row: the picture is stored at half height in each tile.
    const PackedTexel t0 = unpack(static_cast<std::uint32_t>(u + ((v << 1) << 8)) + (palette << 16));
    const PackedTexel t1 = unpack(static_cast<std::uint32_t>((u + cut_w) + ((v << 1) << 8)) + (page << 16));
    const std::int16_t bottom_v = static_cast<std::int16_t>((static_cast<std::int16_t>(v) << 1) - 1);
    const std::int32_t row = (bottom_v + (cut_h << 1)) << 8;
    const PackedTexel t2 = unpack(static_cast<std::uint16_t>(u + row));
    const PackedTexel t3 = unpack(static_cast<std::uint16_t>((cut_w + u) + row));

    draw2d::Polygon tile;
    tile.count = 4;
    tile.textured = true;
    tile.color[0] = {static_cast<std::uint8_t>(rg), static_cast<std::uint8_t>(rg >> 8),
                     static_cast<std::uint8_t>(shade)};
    tile.xy[0] = {corner[0].x, corner[0].y};
    tile.xy[1] = {corner[1].x, corner[0].y};
    tile.xy[2] = {corner[0].x, corner[1].y};
    tile.xy[3] = {corner[1].x, corner[1].y};
    tile.uv[0] = t0.uv;
    tile.uv[1] = t1.uv;
    tile.uv[2] = t2.uv;
    tile.uv[3] = t3.uv;
    tile.palette = draw2d::Palette::from_word(t0.extra);
    tile.page = draw2d::TexturePage::from_word(t1.extra);
    return tile;
}

}  // namespace

std::vector<draw2d::Polygon> paper_map_tiles(const PaperMapView& view, const PaperMapImage& image, int shade,
                                             const PaperMapWideSpan* wide) {
    std::vector<draw2d::Polygon> out;
    const int scale = view.scale;
    // Screen x of each tile column edge and y of each row edge; the page spans -160..160 by -240..240 (the screen
    // is interlaced, 480 lines).
    std::int16_t xs[4] = {-160, -160, -160, -160};
    std::int16_t ys[3] = {-240, -240, -240};
    int left = view.left;
    int right = static_cast<std::uint16_t>(mul_q12(scale, 320) + view.left - 1);
    const int bottom = static_cast<std::uint16_t>(mul_q12(scale, 240) + view.top - 1);
    if (wide != nullptr && wide->on) {
        // The tiles start left of the 4:3 view by its distance in texels, scaled to the screen.
        const std::int16_t start =
            static_cast<std::int16_t>(-160 + static_cast<std::int16_t>(((wide->left - left) << 12) / scale));
        std::fill(std::begin(xs), std::end(xs), start);
        left = static_cast<std::uint16_t>(wide->left);
        right = static_cast<std::uint16_t>(wide->right - 1);
    }
    // The picture starts v / 2 texels into its rows of tiles.
    const int top = view.top + (image.v >> 1);
    const int low = bottom + (image.v >> 1);
    const std::uint32_t palette = palette_word(image.clut_x, image.clut_y);

    for (int tx = 0; tx < 3; ++tx) {
        for (int ty = 0; ty < 2; ++ty) {
            if ((tx + 1) * kTile < left || right < tx * kTile) continue;
            if ((ty + 1) * kTile < top || low < ty * kTile) continue;

            const std::int16_t cut_left = static_cast<std::int16_t>(left < tx * kTile ? tx * kTile : left);
            const std::int16_t cut_w = static_cast<std::int16_t>((tx + 1) * kTile < right ? (tx + 1) * kTile - cut_left
                                                                                          : right - cut_left);
            const std::int16_t cut_top = static_cast<std::int16_t>(top >= ty * kTile ? top : ty * kTile);
            const std::int16_t cut_h =
                static_cast<std::int16_t>((ty + 1) * kTile < low ? (ty + 1) * kTile - cut_top : low - cut_top);
            const std::int32_t u = cut_left - tx * kTile;
            const std::int32_t v = cut_top - ty * kTile;

            xs[tx + 1] = static_cast<std::int16_t>(xs[tx] + ((cut_w << 12) / scale));
            ys[ty + 1] = static_cast<std::int16_t>(ys[ty] + ((cut_h << 13) / scale));

            out.push_back(page_tile(image, palette, shade, tx, ty, u, v, cut_w, cut_h,
                                    {draw2d::Point{xs[tx], ys[ty]}, draw2d::Point{xs[tx + 1], ys[ty + 1]}}));
        }
    }
    return out;
}

std::optional<std::vector<draw2d::Polygon>> paper_map_marks(const PaperMapBook& book, int page, int mode, int pick,
                                                            int shade, const PaperMapView& view, std::int16_t clut_x,
                                                            std::int16_t clut_y,
                                                            const std::function<bool(int)>& flag) {
    const PaperMapPage* p = book.page(page);
    if (p == nullptr || p->marking_file < 0 || p->atlas < 0 || p->marks < 0) {
        return std::nullopt;
    }
    const MapScreenData& d = book.data();
    const std::vector<MapSprite>& sprites = d.atlases[static_cast<std::size_t>(p->atlas)].sprites;
    const std::vector<MapMark>& marks = d.markings[static_cast<std::size_t>(p->marks)].marks;
    const int total = static_cast<int>(marks.size());

    std::vector<draw2d::Polygon> out;
    int first = 0;
    int end = total;
    int pick_half = 0;
    if (mode == static_cast<int>(PaperMapMarks::One)) {
        // `pick` is the flag of one mark half. The original finds the mark by halving the flag's distance from the
        // page's first flag, rounding up: the second half of mark i picks mark i + 1, whose second half is drawn.
        first = total;
        for (int i = 0; i < total && first == total; ++i) {
            for (int half = 0; half < 2; ++half) {
                if (p->mark_flags[static_cast<std::size_t>(i)][static_cast<std::size_t>(half)] == pick && pick >= 0) {
                    first = i + half;
                    pick_half = half;
                    break;
                }
            }
        }
        end = first + 1;
        if (first >= total) {
            return out;
        }
    } else {
        shade = d.marking_shade;
    }
    const int scale = view.scale;
    const std::uint32_t palette = palette_word(clut_x, clut_y);
    const std::uint32_t colour = static_cast<std::uint32_t>(shade) + (static_cast<std::uint32_t>(shade) << 8) +
                                 (static_cast<std::uint32_t>(shade) << 16) +
                                 (static_cast<std::uint32_t>(kTexturedTranslucentQuad) << 24);

    for (int i = first; i < end; ++i) {
        for (int half = 0; half < 2; ++half) {
            if (mode == static_cast<int>(PaperMapMarks::Found)) {
                const int bit = p->mark_flags[static_cast<std::size_t>(i)][static_cast<std::size_t>(half)];
                if (bit < 0 || !flag(bit)) continue;
            }
            if (mode == static_cast<int>(PaperMapMarks::One) && pick_half != half) continue;
            const MapMark& m = marks[static_cast<std::size_t>(i)];
            const int number = m.sprites[static_cast<std::size_t>(half)];
            if (number == 0) continue;
            const MapSprite& s = sprites[static_cast<std::size_t>(number - 1)];

            // Marks are placed in half texels from the page centre.
            const std::int32_t x0 = (((m.x << 1) - (view.left - 160)) * kOne) / scale - 160;
            const std::int16_t y0 =
                static_cast<std::int16_t>((((m.y << 1) - (view.top * 2 - 240)) * kOne) / scale - 240);
            const std::int32_t x1 = x0 + (s.w * kOne) / scale;
            const std::int32_t y1 = y0 + static_cast<std::int16_t>((s.h * kOne) / scale);

            // The marking texture sits 128 texels into its page.
            const std::uint32_t u = static_cast<std::uint32_t>(s.u), v = static_cast<std::uint32_t>(s.v);
            const std::uint32_t w = static_cast<std::uint32_t>(s.w), h = static_cast<std::uint32_t>(s.h);
            const PackedTexel t0 = unpack(u + ((v << 8) + 0x80) + (palette << 16));
            const PackedTexel t1 = unpack(u + (w + 0x80) + (v << 8) + 0x470000);
            const PackedTexel t2 = unpack(static_cast<std::uint16_t>(u + (((v + h) << 8) + 0x80)));
            const PackedTexel t3 = unpack(static_cast<std::uint16_t>(w + (u + 0x80) + ((v + h) << 8)));

            draw2d::Polygon q;
            q.count = 4;
            q.textured = true;
            q.shade = {((colour >> 24) & 2) != 0, ((colour >> 24) & 1) != 0};
            q.color[0] = {static_cast<std::uint8_t>(colour), static_cast<std::uint8_t>(colour >> 8),
                          static_cast<std::uint8_t>(colour >> 16)};
            q.xy[0] = xy(x0, y0);
            q.xy[1] = xy(x1, y0);
            q.xy[2] = xy(x0, y1);
            q.xy[3] = xy(x1, y1);
            q.uv[0] = t0.uv;
            q.uv[1] = t1.uv;
            q.uv[2] = t2.uv;
            q.uv[3] = t3.uv;
            q.palette = draw2d::Palette::from_word(t0.extra);
            q.page = draw2d::TexturePage::from_word(t1.extra);
            out.push_back(q);
        }
    }
    return out;
}

std::vector<draw2d::Polygon> paper_map_strokes(const PaperMapBook& book, int page, const PaperMapView& view,
                                               const std::function<bool(int)>& flag) {
    std::vector<draw2d::Polygon> out;
    const PaperMapPage* p = book.page(page);
    const std::int32_t scale_w = mul_q12(view.scale, kScreenW), scale_h = mul_q12(view.scale, kScreenH);
    if (p == nullptr || p->marks < 0 || scale_w == 0 || scale_h == 0) {
        return out;
    }
    const std::vector<MapStroke>& strokes = book.data().markings[static_cast<std::size_t>(p->marks)].strokes;
    // The player arrow's transform (paper_map_arrow), in floating point: the screen is interlaced, y doubles.
    const double kx = static_cast<double>(kScreenW) / scale_w, ky = static_cast<double>(kScreenH) / scale_h;
    const auto screen = [&](double x, double z) {
        return std::array<double, 2>{(x - (view.left - kScreenW / 2)) * kx - kScreenW / 2,
                                     ((z - (view.top - kScreenH / 2)) * ky - kScreenH / 2) * 2};
    };
    for (std::size_t i = 0; i < strokes.size() && i < p->stroke_flags.size(); ++i) {
        const MapStroke& st = strokes[i];
        if (p->stroke_flags[i] < 0 || !flag(p->stroke_flags[i])) continue;
        const auto piece = [&](std::array<double, 2> a, std::array<double, 2> b) {
            const std::array<double, 2> sa = screen(a[0], a[1]), sb = screen(b[0], b[1]);
            const double dx = sb[0] - sa[0], dy = sb[1] - sa[1], len = std::hypot(dx, dy);
            if (len < 1e-6) return;
            // Half the width across the piece, in screen units (y counted twice, as the screen is).
            const double nx = -dy / len * st.width * kx * 0.5, ny = dx / len * st.width * ky;
            const auto at = [](double x, double y) {
                return xy(static_cast<std::int32_t>(std::lround(x)), static_cast<std::int32_t>(std::lround(y)));
            };
            draw2d::Polygon q;
            q.count = 4;
            q.color[0] = rgb(st.colour);
            q.xy[0] = at(sa[0] + nx, sa[1] + ny);
            q.xy[1] = at(sa[0] - nx, sa[1] - ny);
            q.xy[2] = at(sb[0] + nx, sb[1] + ny);
            q.xy[3] = at(sb[0] - nx, sb[1] - ny);
            out.push_back(q);
        };
        // Along the line in page units: inked pieces of `dash`, blanks of `gap`, carried over the corners.
        double along = 0.0;
        for (std::size_t k = 1; k < st.points.size(); ++k) {
            const std::array<double, 2> a = st.points[k - 1], b = st.points[k];
            const double len = std::hypot(b[0] - a[0], b[1] - a[1]);
            if (st.dash <= 0.0) {
                piece(a, b);
                continue;
            }
            const double period = st.dash + st.gap;
            double t = 0.0;
            while (t < len) {
                const double phase = std::fmod(along + t, period);
                const double step = std::min(len - t, phase < st.dash ? st.dash - phase : period - phase);
                if (phase < st.dash) {
                    const double t0 = t / len, t1 = (t + step) / len;
                    piece({a[0] + (b[0] - a[0]) * t0, a[1] + (b[1] - a[1]) * t0},
                          {a[0] + (b[0] - a[0]) * t1, a[1] + (b[1] - a[1]) * t1});
                }
                t += step;
            }
            along += len;
        }
    }
    return out;
}

std::optional<PaperMapPoint> paper_map_player_point(const PaperMapBook& book, int page, const PaperMapPlayer& player) {
    const PaperMapPage* p = book.page(page);
    if (p == nullptr) {
        return std::nullopt;
    }
    const MapScreenData& d = book.data();
    const std::int32_t cx = cell_of(player.x);
    const std::int32_t cz = cell_of(player.z);
    for (const int group : p->placements) {
        for (const MapPlacementRule& r : d.placement[static_cast<std::size_t>(group)].rules) {
            if (!rule_holds(r, player, cx, cz)) continue;
            PaperMapPoint out;
            out.heading = static_cast<std::int16_t>(player.heading + turn_q12(r.turn_degrees));
            if (r.anchor) {
                std::array<int, 2> at{0, 0};
                if (const MapAnchorGrid* g = d.anchor_grid(r.anchor->grid)) {
                    if (const std::optional<std::array<int, 2>> a = g->at(cx, cz)) at = *a;
                }
                // The position inside the cell, from its centre.
                const std::int32_t in_x = player.x - cx * kCellSize - kCellSize / 2;
                const std::int32_t in_z = player.z - cz * kCellSize - kCellSize / 2;
                out.x = static_cast<std::int16_t>(at[0] + (in_x * r.anchor->x[0]) / r.anchor->x[1]);
                out.z = static_cast<std::int16_t>(at[1] + (in_z * r.anchor->z[0]) / r.anchor->z[1]);
            } else {
                out.x = static_cast<std::int16_t>(grid_coord(r.x, player));
                out.z = static_cast<std::int16_t>(grid_coord(r.z, player));
            }
            // The original's "no point" value.
            if (out.x == SHRT_MAX) return std::nullopt;
            return out;
        }
    }
    return std::nullopt;
}

std::int32_t paper_map_packed_point(const std::optional<PaperMapPoint>& point) {
    if (!point) return 0;
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(static_cast<std::int32_t>(point->z)) << 16) +
           point->x;
}

std::int16_t paper_map_fold_heading(std::int32_t heading) {
    const std::int32_t folded = heading & 0xFFF;
    return static_cast<std::int16_t>(folded > 2048 ? (folded | 0xF000) : folded);
}

namespace {

// One colour with its hue turned (HSV: value and saturation kept, so a grey stays grey).
MapRgb hue_turned(const MapRgb& c, float degrees) {
    const float r = static_cast<float>(c.r) / 255.0f, g = static_cast<float>(c.g) / 255.0f,
                b = static_cast<float>(c.b) / 255.0f;
    const float hi = std::max({r, g, b}), lo = std::min({r, g, b}), span = hi - lo;
    if (span <= 0.0f) return c;
    float h = 0.0f;
    if (hi == r) {
        h = std::fmod((g - b) / span, 6.0f);
    } else if (hi == g) {
        h = (b - r) / span + 2.0f;
    } else {
        h = (r - g) / span + 4.0f;
    }
    h = std::fmod(h * 60.0f + degrees + 720.0f, 360.0f) / 60.0f;
    const float x = span * (1.0f - std::fabs(std::fmod(h, 2.0f) - 1.0f));
    float o[3] = {0.0f, 0.0f, 0.0f};
    const int sector = std::min(5, static_cast<int>(h));
    static constexpr int kOrder[6][3] = {{0, 1, 2}, {1, 0, 2}, {1, 2, 0}, {2, 1, 0}, {2, 0, 1}, {0, 2, 1}};
    // Per sector: which channel takes the span, which the rising or falling part, which none.
    o[kOrder[sector][0]] = span;
    o[kOrder[sector][1]] = x;
    o[kOrder[sector][2]] = 0.0f;
    const auto byte = [&](float v) { return std::clamp(static_cast<int>(std::lround((v + lo) * 255.0f)), 0, 255); };
    return {byte(o[0]), byte(o[1]), byte(o[2])};
}

}  // namespace

MapPlayerArrow paper_map_hued_arrow(const MapPlayerArrow& style, float degrees) {
    if (degrees == 0.0f) return style;
    MapPlayerArrow out = style;
    out.outline = hue_turned(style.outline, degrees);
    out.tip_color = hue_turned(style.tip_color, degrees);
    out.back_color = hue_turned(style.back_color, degrees);
    return out;
}

PaperMapArrow paper_map_arrow(const MapPlayerArrow& style, const PaperMapPoint& point, const PaperMapView& view,
                              std::int32_t sin, std::int32_t cos) {
    const std::int16_t sx = static_cast<std::int16_t>(((point.x - (view.left - kScreenW / 2)) * kScreenW) /
                                                          mul_q12(view.scale, kScreenW) -
                                                      kScreenW / 2);
    const std::int16_t sy = static_cast<std::int16_t>(((point.z - (view.top - kScreenH / 2)) * kScreenH) /
                                                          mul_q12(view.scale, kScreenH) -
                                                      kScreenH / 2);
    const int tip = style.tip, back = style.back, hw = style.half_width;
    // The screen is interlaced: y doubles.
    const draw2d::Point p_tip = xy(sx + ((sin * tip) >> 12), (sy + ((cos * -tip) >> 12)) * 2);
    const draw2d::Point p_left =
        xy(sx + ((cos * hw - sin * back) >> 12), (sy + ((sin * hw + cos * back) >> 12)) * 2);
    const draw2d::Point p_right =
        xy(sx + ((cos * -hw - sin * back) >> 12), (sy + ((sin * -hw + cos * back) >> 12)) * 2);

    PaperMapArrow a;
    a.outline.count = 4;
    a.outline.xy[0] = p_tip;
    a.outline.xy[1] = p_left;
    a.outline.xy[2] = p_right;
    a.outline.xy[3] = p_tip;
    a.outline.color[0] = rgb(style.outline);
    a.fill.count = 3;
    a.fill.gouraud = true;
    a.fill.xy[0] = p_tip;
    a.fill.xy[1] = p_left;
    a.fill.xy[2] = p_right;
    a.fill.color[0] = rgb(style.tip_color);
    a.fill.color[1] = rgb(style.back_color);
    a.fill.color[2] = a.fill.color[1];
    return a;
}

std::vector<draw2d::Polygon> paper_map_page_arrows(const MapPageArrows& style, bool up, bool down) {
    std::vector<draw2d::Polygon> out;
    const bool shown[2] = {up, down};
    for (int i = 0; i < 2; ++i) {
        if (!shown[i]) continue;
        const int sign = i != 0 ? 1 : -1;
        draw2d::Polygon p;
        p.count = 3;
        p.gouraud = true;
        p.xy[0] = xy(0, sign * style.tip_y);
        p.xy[1] = xy(-style.half_width, sign * style.base_y);
        p.xy[2] = xy(style.half_width, sign * style.base_y);
        p.color[0] = rgb(style.tip_color);
        p.color[1] = rgb(style.base_color);
        p.color[2] = p.color[1];
        out.push_back(p);
    }
    return out;
}

std::array<draw2d::Command, 2> paper_map_close_dim() {
    draw2d::DrawMode mode;
    mode.page.blend = draw2d::Blend::Subtract;
    mode.dither = true;
    draw2d::Fill tile;
    tile.at = {-160, -224};
    tile.w = 320;
    tile.h = 448;
    tile.color = {8, 8, 8};
    tile.translucent = true;
    return {mode, tile};
}

void paper_map_draw_page(PaperMapHost& host, const PaperMapBook& book, const PaperMapView& view,
                         const PaperMapWideSpan* wide) {
    for (const draw2d::Polygon& tile : paper_map_tiles(view, host.page_image(), book.data().image_shade, wide)) {
        host.submit(PaperMapLayer::Page, tile);
    }
    host.pause_music();
}

bool paper_map_draw_marks(PaperMapHost& host, const PaperMapBook& book, int mode, int page, int pick, int shade,
                          const PaperMapView& view) {
    const std::array<std::int16_t, 2> palette = host.marking_palette();
    const std::optional<std::vector<draw2d::Polygon>> quads = paper_map_marks(
        book, page, mode, pick, shade, view, palette[0], palette[1], [&host](int n) { return host.flag(n); });
    if (!quads) return false;
    for (const draw2d::Polygon& q : *quads) host.submit(PaperMapLayer::Marks, q);
    if (mode == static_cast<int>(PaperMapMarks::Found)) {
        for (const draw2d::Polygon& q : paper_map_strokes(book, page, view, [&host](int n) { return host.flag(n); })) {
            host.submit(PaperMapLayer::Marks, q);
        }
    }
    return true;
}

namespace {

// The other players of a shared game on page `page`, each through `place` (the point to the arrow of its style),
// submitted after the player's own so that his lies over theirs.
template <typename Place>
void submit_partner_arrows(PaperMapHost& host, const PaperMapBook& book, int page, const Place& place) {
    if (host.input().hold_arrow) return;
    for (const PaperMapPartner& p : host.partners()) {
        // The floors of a building share one placement: a partner shows on his own floor only, as the player does.
        if (p.page >= 0 && p.page != page) continue;
        const std::optional<PaperMapPoint> at =
            paper_map_player_point(book, page, PaperMapPlayer{p.x, p.z, p.heading, p.map});
        if (!at) continue;
        const PaperMapArrow arrow = place(paper_map_hued_arrow(book.data().player_arrow, p.hue), *at);
        host.submit(PaperMapLayer::Arrows, arrow.outline);
        host.submit(PaperMapLayer::Arrows, arrow.fill);
    }
}

}  // namespace

std::int32_t paper_map_draw_player(PaperMapHost& host, const PaperMapBook& book, int page, const PaperMapView& view) {
    // A view this small would divide by zero (the original crashed); nothing to draw then.
    const bool drawable = mul_q12(view.scale, kScreenH) != 0;
    const auto place = [&](const MapPlayerArrow& style, const PaperMapPoint& at) {
        const std::int16_t heading = paper_map_fold_heading(at.heading);
        return paper_map_arrow(style, at, view, host.sin(heading), host.cos(heading));
    };
    std::int32_t packed = 0;
    if (host.saved_page() == page) {
        const std::optional<PaperMapPoint> at = paper_map_player_point(book, page, host.player());
        packed = paper_map_packed_point(at);
        if (at && !host.input().hold_arrow && drawable) {
            const PaperMapArrow arrow = place(paper_map_hued_arrow(book.data().player_arrow, host.player_hue()), *at);
            host.submit(PaperMapLayer::Arrows, arrow.outline);
            host.submit(PaperMapLayer::Arrows, arrow.fill);
        }
    }
    if (drawable) submit_partner_arrows(host, book, page, place);
    return packed;
}

void paper_map_draw_page_arrows(PaperMapHost& host, const PaperMapBook& book, int page) {
    const PaperMapPage* p = book.page(page);
    if (p == nullptr) return;
    for (const draw2d::Polygon& a :
         paper_map_page_arrows(book.data().page_arrows, host.has_page(p->up), host.has_page(p->down))) {
        host.submit(PaperMapLayer::Arrows, a);
    }
}

namespace {

int image_file(const PaperMapBook& book, int page) {
    const PaperMapPage* p = book.page(page);
    return p != nullptr ? p->image_file : -1;
}

int marking_file(const PaperMapBook& book, int page) {
    const PaperMapPage* p = book.page(page);
    return p != nullptr ? p->marking_file : -1;
}

// The step numbers of the game state (scripts and the replay dump see them).
enum Step { Open = 0, Load = 1, Show = 2, Turn = 3, Close = 4 };

}  // namespace

void PaperMapScreen::update(PaperMapHost& host, const PaperMapBook& book) {
    host.frame_upkeep();
    switch (host.step()) {
        case Open:
            host.enter_display();
            loaded_marking_file_ = marking_file(book, host.saved_page());
            page_ = host.saved_page();
            pan_x_ = -1;
            zoom_ = kOne;
            zoomed_ = false;
            touch_reset();
            host.stop_radio();
            host.play_map_sound();
            host.store_frame();
            if (!host.drawn_sheet()) host.load_page_image(image_file(book, page_));
            host.finish_loads();
            host.set_vblank_interval(1);
            host.fade_in();
            host.set_step(Show);
            break;

        case Show:
            show(host, book);
            break;

        case Turn: {
            if (host.fade_done()) {
                if (host.drawn_sheet()) {
                    host.drawn_sheet_turn(turn_to_);
                } else {
                    page_ = turn_to_;
                }
                host.play_map_sound();
                host.set_step(Load);
                break;
            }
            const PaperMapWideView wide = paper_map_wide_view(0, kOne, host.wide_factor());
            if (wide.span.on) host.note_wide_frame();
            const PaperMapView view{wide.left, 0, kOne};
            if (host.drawn_sheet()) {
                draw_view(host, book, view, &wide.span);
                break;
            }
            paper_map_draw_player(host, book, page_, view);
            paper_map_draw_marks(host, book, static_cast<int>(PaperMapMarks::Found), page_, 0, 0, view);
            paper_map_draw_page(host, book, view, &wide.span);
            break;
        }

        case Load: {
            if (!host.drawn_sheet()) host.load_page_image(image_file(book, page_));
            const int marks = marking_file(book, page_);
            if (marks != loaded_marking_file_ && marks >= 0) {
                loaded_marking_file_ = marks;
                host.load_marking_texture(marks);
            }
            host.finish_loads();
            host.fade_in();
            host.set_step(Show);
            break;
        }

        case Close: {
            if (touch_mode_) {
                draw_touch(host, book);
            } else {
                PaperMapView view = view_through(pan_x_, pan_y_, zoom_);
                const PaperMapWideView wide = paper_map_wide_view(view.left, view.scale, host.wide_factor());
                if (wide.span.on) host.note_wide_frame();
                view.left = wide.left;
                draw_view(host, book, view, &wide.span);
            }
            if (host.fade_done()) {
                close_sheet(host);
                if (host.opened_from_game()) {
                    host.restore_frame();
                    host.leave_display();
                    host.set_return_to_game();
                }
                host.return_to_previous();
            }
            break;
        }

        default:
            break;
    }
}

namespace {

// Touch events wait here for the screen's frame (the touch layer may run on another thread).
struct TouchEvent {
    enum class Kind { Begin, Move, Pinch, End, DoubleTap };
    Kind kind = Kind::Begin;
    float x = 0.f, y = 0.f, distance = 0.f;
};

constexpr std::size_t kTouchQueueLimit = 64;
// The Show step counts as up this long after its last frame, so a slow frame does not drop a gesture.
constexpr std::int64_t kTouchShownNs = 250'000'000;
constexpr float kPageWidth = 320.0f;
constexpr float kPageHeight = 240.0f;
constexpr float kPageLines = 480.0f;  // the page's draw lines (-240..240)
// Window pixels far apart enough that the linear map read from them is exact to a fraction of a pixel.
constexpr float kProbePixels = 4096.0f;
constexpr float kLongestTouchFrame = 0.1f;

std::mutex g_touch_mutex;
std::vector<TouchEvent> g_touch_events;
std::atomic<std::int64_t> g_touch_shown_ns{0};
std::atomic<bool> g_touch_at_fit{true};
std::atomic<bool> g_zoomed{false};

std::int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void touch_shown(bool on) { g_touch_shown_ns.store(on ? now_ns() : 0); }

void queue_touch(const TouchEvent& e) {
    if (!paper_map_touch_available()) return;
    std::lock_guard<std::mutex> lock(g_touch_mutex);
    // Only the latest position of a drag or a pinch matters within one frame.
    if (!g_touch_events.empty() && g_touch_events.back().kind == e.kind &&
        (e.kind == TouchEvent::Kind::Move || e.kind == TouchEvent::Kind::Pinch)) {
        g_touch_events.back() = e;
        return;
    }
    if (g_touch_events.size() < kTouchQueueLimit) g_touch_events.push_back(e);
}

std::vector<TouchEvent> take_touch() {
    std::lock_guard<std::mutex> lock(g_touch_mutex);
    return std::exchange(g_touch_events, {});
}

template <class Shape>
void shift(Shape& shape, int dx, int dy) {
    for (int i = 0; i < shape.count; ++i) {
        shape.xy[i].x = static_cast<std::int16_t>(shape.xy[i].x + dx);
        shape.xy[i].y = static_cast<std::int16_t>(shape.xy[i].y + dy);
    }
}

MapTouchVec operator-(MapTouchVec a, MapTouchVec b) { return {a.x - b.x, a.y - b.y}; }

}  // namespace

bool paper_map_zoomed() { return g_zoomed.load(); }

bool paper_map_touch_available() {
    const std::int64_t shown = g_touch_shown_ns.load();
    return shown != 0 && now_ns() - shown < kTouchShownNs;
}

void paper_map_touch_begin(float x, float y) { queue_touch({TouchEvent::Kind::Begin, x, y, 0.f}); }
void paper_map_touch_move(float x, float y) { queue_touch({TouchEvent::Kind::Move, x, y, 0.f}); }
void paper_map_touch_pinch(float mid_x, float mid_y, float distance) {
    queue_touch({TouchEvent::Kind::Pinch, mid_x, mid_y, distance});
}
void paper_map_touch_end(float velocity_x, float velocity_y) {
    queue_touch({TouchEvent::Kind::End, velocity_x, velocity_y, 0.f});
}
void paper_map_touch_double_tap(float x, float y) { queue_touch({TouchEvent::Kind::DoubleTap, x, y, 0.f}); }
bool paper_map_touch_at_fit() { return g_touch_at_fit.load(); }

void PaperMapScreen::begin_page_turn(PaperMapHost& host, const PaperMapBook& book, int to) {
    turn_to_ = to;
    host.seek_file(image_file(book, to));
    host.fade_out();
    pan_x_ = -1;
    // The new page opens at fit; touch keeps the view if it had it.
    touch_.reset();
    touch_dragging_ = false;
    touch_pinching_ = false;
    touch_shown(false);
    host.set_step(Turn);
}

void PaperMapScreen::touch_reset() {
    touch_mode_ = false;
    touch_dragging_ = false;
    touch_pinching_ = false;
    touch_.reset();
    touch_clock_ = {};
    take_touch();
}

void PaperMapScreen::touch_take_over(PaperMapHost& host) {
    // Touch starts from what the pad's zoom shows now, so the page does not jump under the finger.
    PaperMapView view = paper_map_view(pan_x_, pan_y_, zoom_);
    const PaperMapWideView wide = paper_map_wide_view(view.left, view.scale, host.wide_factor());
    float left = 0.f, right = 0.f;
    host.screen_span(&left, &right);
    const float s = static_cast<float>(kOne) / static_cast<float>(std::max<int>(view.scale, 1));
    touch_.set_view(s, {-160.0f - static_cast<float>(wide.left) * s - left, -static_cast<float>(view.top) * s});
    // The pad's zoom rests unzoomed while touch has the view; touch_hand_back gives it the view back.
    zoomed_ = false;
    zoom_ = kOne;
    touch_mode_ = true;
}

void PaperMapScreen::touch_hand_back(const MapScreenData& data) {
    // The pad's only zoomed view is the original's half-page one: centre it where touch's view was centred.
    const float fit = touch_.fit_scale();
    if (touch_.scale() > fit * 1.01f) {
        const MapTouchVec c = touch_.to_page({touch_.viewport().x * 0.5f, touch_.viewport().y * 0.5f});
        zoomed_ = true;
        zoom_ = 0;
        pan_x_ = std::clamp(static_cast<int>(std::lround(c.x)) - kScreenW / 4, 0, data.pan_max[0]) * kOne;
        pan_y_ = std::clamp(static_cast<int>(std::lround(c.y)) - kScreenH / 4, 0, data.pan_max[1]) * kOne;
    } else {
        zoomed_ = false;
        zoom_ = kOne;
    }
    touch_mode_ = false;
    touch_dragging_ = false;
    touch_pinching_ = false;
    touch_.reset();
}

void PaperMapScreen::touch_frame(PaperMapHost& host) {
    const auto now = std::chrono::steady_clock::now();
    float dt = 1.0f / 60.0f;
    if (touch_clock_ != std::chrono::steady_clock::time_point{}) {
        dt = std::clamp(std::chrono::duration<float>(now - touch_clock_).count(), 0.0f, kLongestTouchFrame);
    }
    touch_clock_ = now;

    float left = 0.f, right = 0.f;
    host.screen_span(&left, &right);
    touch_.set_frame({kPageWidth, kPageHeight}, {std::max(1.0f, right - left), kPageHeight});

    const std::vector<TouchEvent> events = take_touch();
    // Window pixels to page units through two far points: the map is linear, and window_to_screen rounds.
    float ax = 0.f, ay = 0.f, bx = 0.f, by = 0.f;
    const bool mapped = !events.empty() && host.window_to_screen(0.f, 0.f, &ax, &ay) &&
                        host.window_to_screen(kProbePixels, kProbePixels, &bx, &by);
    const MapTouchVec per_pixel{(bx - ax) / kProbePixels, (by - ay) / kProbePixels * 0.5f};
    auto units = [&](float wx, float wy) {
        return MapTouchVec{ax + wx * (bx - ax) / kProbePixels - left,
                           (ay + wy * (by - ay) / kProbePixels + kPageLines * 0.5f) * 0.5f};
    };
    for (const TouchEvent& e : events) {
        if (!mapped) break;
        switch (e.kind) {
            case TouchEvent::Kind::Begin:
            case TouchEvent::Kind::Move: {
                if (!touch_mode_) touch_take_over(host);
                const MapTouchVec p = units(e.x, e.y);
                if (e.kind == TouchEvent::Kind::Begin || !touch_dragging_) {
                    touch_.begin_pan();
                    touch_dragging_ = true;
                    touch_pinching_ = false;
                } else {
                    touch_.pan(p - touch_last_);
                }
                touch_last_ = p;
                break;
            }
            case TouchEvent::Kind::Pinch: {
                if (!touch_mode_) touch_take_over(host);
                const MapTouchVec p = units(e.x, e.y);
                if (!touch_pinching_) {
                    touch_.begin_pinch(p, e.distance);
                    touch_pinching_ = true;
                    touch_dragging_ = false;
                } else {
                    // Only the ratio of the distances counts, so they stay in window pixels.
                    touch_.pinch(p, e.distance);
                }
                break;
            }
            case TouchEvent::Kind::End:
                if (!touch_mode_) break;
                touch_.release({e.x * per_pixel.x, e.y * per_pixel.y});
                touch_dragging_ = false;
                touch_pinching_ = false;
                break;
            case TouchEvent::Kind::DoubleTap:
                if (!touch_mode_) touch_take_over(host);
                touch_.double_tap(units(e.x, e.y));
                touch_dragging_ = false;
                touch_pinching_ = false;
                break;
        }
    }
    if (touch_mode_) touch_.update(dt);
}

namespace {

// The arrow in touch's view. The arrow's own arithmetic divides by the view size in whole texels, which drifts at
// zooms other than the original's two: place it here and give it a 1:1 view that keeps the place.
// The other players' arrows on the drawn sheet, each through `place`.
template <typename Place>
std::vector<PaperMapArrow> sheet_partner_arrows(PaperMapHost& host, const PaperMapBook& book, const Place& place) {
    std::vector<PaperMapArrow> out;
    for (const PaperMapPartner& p : host.partners()) {
        if (const std::optional<PaperMapPoint> at = host.drawn_sheet_point(p)) {
            out.push_back(place(paper_map_hued_arrow(book.data().player_arrow, p.hue), *at));
        }
    }
    return out;
}

PaperMapArrow touch_arrow(const MapPlayerArrow& style, PaperMapHost& host, const PaperMapPoint& at, int dx, int dy,
                          float per_texel) {
    PaperMapPoint place = at;
    place.x = static_cast<std::int16_t>(
        std::lround(-160.0f + static_cast<float>(dx) + static_cast<float>(at.x + kScreenW / 2) * per_texel));
    place.z = static_cast<std::int16_t>(std::lround(
        (-240.0f + static_cast<float>(dy) + static_cast<float>(at.z + kScreenH / 2) * 2.0f * per_texel) * 0.5f));
    const std::int16_t heading = paper_map_fold_heading(at.heading);
    return paper_map_arrow(style, place, PaperMapView{0, 0, kOne}, host.sin(heading), host.cos(heading));
}

}  // namespace

std::int32_t PaperMapScreen::draw_view(PaperMapHost& host, const PaperMapBook& book, const PaperMapView& view,
                                       const PaperMapWideSpan* wide) {
    if (!host.drawn_sheet()) {
        const std::int32_t packed = paper_map_draw_player(host, book, page_, view);
        paper_map_draw_marks(host, book, static_cast<int>(PaperMapMarks::Found), page_, 0, 0, view);
        paper_map_draw_page(host, book, view, wide);
        return packed;
    }
    const std::optional<PaperMapPoint> at = host.drawn_sheet_player();
    std::optional<PaperMapArrow> arrow;
    const auto place = [&](const MapPlayerArrow& style, const PaperMapPoint& point) {
        const std::int16_t heading = paper_map_fold_heading(point.heading);
        return paper_map_arrow(style, point, view, host.sin(heading), host.cos(heading));
    };
    const bool drawable = !host.input().hold_arrow && mul_q12(view.scale, kScreenH) != 0;
    if (at && drawable) arrow = place(paper_map_hued_arrow(book.data().player_arrow, host.player_hue()), *at);
    host.draw_drawn_sheet_partners(drawable ? sheet_partner_arrows(host, book, place) : std::vector<PaperMapArrow>{});
    const float per_texel = static_cast<float>(kOne) / static_cast<float>(std::max<int>(view.scale, 1));
    host.draw_drawn_sheet({-160.0f - static_cast<float>(view.left) * per_texel,
                           -240.0f - static_cast<float>(view.top) * 2.0f * per_texel, per_texel},
                          arrow);
    host.pause_music();
    return paper_map_packed_point(at);
}

void PaperMapScreen::close_sheet(PaperMapHost& host) {
    if (host.drawn_sheet()) host.close_drawn_sheet();
}

std::int32_t PaperMapScreen::draw_touch(PaperMapHost& host, const PaperMapBook& book) {
    const MapScreenData& d = book.data();
    float left = 0.f, right = 0.f;
    host.screen_span(&left, &right);
    if (host.wide_factor() > 1.0f) host.note_wide_frame();

    // The draws take the original's Q12 view size, so the tiles, the marks and the arrow agree on one scale.
    const int q = std::clamp(static_cast<int>(std::lround(static_cast<float>(kOne) / touch_.scale())), 1, 65535);
    const float per_texel = static_cast<float>(kOne) / static_cast<float>(q);
    const MapTouchVec o = touch_.offset();
    // Texel (0, 0) is drawn at (-160 + dx, -240 + dy); the view of the marks puts it at (-160, -240).
    const int dx = static_cast<int>(std::lround(left + o.x + 160.0f));
    const int dy = static_cast<int>(std::lround(o.y * 2.0f));
    const PaperMapView at_corner{0, 0, static_cast<std::uint16_t>(q)};

    if (host.drawn_sheet()) {
        const std::optional<PaperMapPoint> at = host.drawn_sheet_player();
        std::optional<PaperMapArrow> arrow;
        const auto place = [&](const MapPlayerArrow& style, const PaperMapPoint& point) {
            return touch_arrow(style, host, point, dx, dy, per_texel);
        };
        if (at && !host.input().hold_arrow) {
            arrow = place(paper_map_hued_arrow(d.player_arrow, host.player_hue()), *at);
        }
        host.draw_drawn_sheet_partners(!host.input().hold_arrow ? sheet_partner_arrows(host, book, place)
                                                                : std::vector<PaperMapArrow>{});
        host.draw_drawn_sheet({-160.0f + static_cast<float>(dx), -240.0f + static_cast<float>(dy), per_texel}, arrow);
        host.pause_music();
        return paper_map_packed_point(at);
    }

    std::int32_t packed = 0;
    if (host.saved_page() == page_) {
        const std::optional<PaperMapPoint> at = paper_map_player_point(book, page_, host.player());
        packed = paper_map_packed_point(at);
        if (at && !host.input().hold_arrow) {
            const PaperMapArrow arrow = touch_arrow(paper_map_hued_arrow(d.player_arrow, host.player_hue()), host, *at,
                                                    dx, dy, per_texel);
            host.submit(PaperMapLayer::Arrows, arrow.outline);
            host.submit(PaperMapLayer::Arrows, arrow.fill);
        }
    }
    submit_partner_arrows(host, book, page_, [&](const MapPlayerArrow& style, const PaperMapPoint& point) {
        return touch_arrow(style, host, point, dx, dy, per_texel);
    });

    const std::array<std::int16_t, 2> palette = host.marking_palette();
    std::optional<std::vector<draw2d::Polygon>> marks =
        paper_map_marks(book, page_, static_cast<int>(PaperMapMarks::Found), 0, 0, at_corner, palette[0], palette[1],
                        [&host](int n) { return host.flag(n); });
    if (marks) {
        for (draw2d::Polygon& m : *marks) {
            shift(m, dx, dy);
            host.submit(PaperMapLayer::Marks, m);
        }
    }

    // Only the texels on screen: a whole tile at this zoom would pass the GPU's polygon size limit.
    const PaperMapImage image = host.page_image();
    const int off = image.v >> 1;
    const float x0 = -160.0f + static_cast<float>(dx), y0 = -240.0f + static_cast<float>(dy);
    const int u0 = std::max(0, static_cast<int>(std::floor((left - x0) / per_texel)));
    const int u1 = std::min(kScreenW, static_cast<int>(std::ceil((right - x0) / per_texel)));
    const int v0 = std::max(0, static_cast<int>(std::floor((-240.0f - y0) / (2.0f * per_texel))));
    const int v1 = std::min(kScreenH, static_cast<int>(std::ceil((240.0f - y0) / (2.0f * per_texel))));
    const std::uint32_t tile_palette = palette_word(image.clut_x, image.clut_y);
    for (int tx = 0; tx < 3; ++tx) {
        for (int ty = 0; ty < 2; ++ty) {
            const int cl = std::max(u0, tx * kTile), cr = std::min(u1, (tx + 1) * kTile);
            const int ct = std::max(v0 + off, ty * kTile), cb = std::min(v1 + off, (ty + 1) * kTile);
            if (cl >= cr || ct >= cb) continue;
            const draw2d::Point top_left = xy(-160 + dx + (cl * kOne) / q, -240 + dy + ((ct - off) * 2 * kOne) / q);
            const draw2d::Point bottom_right = xy(-160 + dx + (cr * kOne) / q, -240 + dy + ((cb - off) * 2 * kOne) / q);
            host.submit(PaperMapLayer::Page, page_tile(image, tile_palette, d.image_shade, tx, ty, cl - tx * kTile,
                                                       ct - ty * kTile, static_cast<std::int16_t>(cr - cl),
                                                       static_cast<std::int16_t>(cb - ct), {top_left, bottom_right}));
        }
    }
    host.pause_music();
    return packed;
}

void PaperMapScreen::show(PaperMapHost& host, const PaperMapBook& book) {
    touch_shown(true);
    touch_frame(host);
    g_zoomed.store(touch_mode_ ? !touch_.at_fit() : zoomed_);
    g_touch_at_fit.store(touch_mode_ ? touch_.at_fit() : (!zoomed_ && zoom_ == kOne));
    const MapScreenData& d = book.data();

    std::int32_t packed = 0;
    if (touch_mode_) {
        packed = draw_touch(host, book);
        if (!host.drawn_sheet() && host.fade_idle() && touch_.at_fit()) paper_map_draw_page_arrows(host, book, page_);
    } else {
        PaperMapView view = paper_map_view(pan_x_, pan_y_, zoom_);
        const PaperMapWideView wide = paper_map_wide_view(view.left, view.scale, host.wide_factor());
        if (wide.span.on) host.note_wide_frame();
        view.left = wide.left;

        if (host.drawn_sheet()) {
            packed = draw_view(host, book, view, &wide.span);
        } else {
            packed = paper_map_draw_player(host, book, page_, view);
            paper_map_draw_marks(host, book, static_cast<int>(PaperMapMarks::Found), page_, 0, 0, view);
            if (host.fade_idle() && !zoomed_ && zoom_ == kOne) {
                paper_map_draw_page_arrows(host, book, page_);
            }
            paper_map_draw_page(host, book, view, &wide.span);
        }
    }

    const PaperMapInput in = host.input();
    // From the inventory only Cancel closes (the map button there is the inventory's own).
    const bool close = host.opened_from_inventory() ? in.cancel : (in.cancel || in.map);
    if (close) {
        touch_shown(false);
        host.play_map_sound();
        if (host.opened_from_inventory()) {
            close_sheet(host);
            host.flush_frame_lists();
            host.restore_frame();
            host.reload_map_item_textures();
            for (int i = 0; i < kPaperMapCloseDimFrames; ++i) {
                for (const draw2d::Command& c : paper_map_close_dim()) host.draw_now(c);
                host.pump_file_queue();
                host.wait_vblank();
            }
            host.wait_file_queue();
            host.reset_fade_step();
        } else {
            host.fade_out();
        }
        host.set_step(Close);
        return;
    }

    // The pad zooming or panning takes the view back from touch.
    if (touch_mode_ && (in.enter || in.stick_x != 0 || in.stick_y != 0)) {
        touch_hand_back(d);
    }

    if (in.enter) {
        if (zoomed_) {
            zoomed_ = false;
        } else {
            zoomed_ = true;
            if (pan_x_ < 0) {
                // Zoom in on the arrow (packed as the original: its y borrows when x is negative).
                const int x = std::min(std::max(static_cast<std::int16_t>(packed) + d.focus_offset[0], 0), d.pan_max[0]);
                const int y = std::min(std::max((packed >> 16) + d.focus_offset[1], 0), d.pan_max[1]);
                pan_x_ = x * kOne;
                pan_y_ = y * kOne;
            }
        }
    }

    if (!zoomed_) {
        if (zoom_ == kOne) {
            // As the pad's zoom, touch turns no page while zoomed in.
            if (touch_mode_ && !touch_.at_fit()) return;
            if (host.drawn_sheet()) {
                // One sheet a floor: the floors turn as pages do.
                const int step = in.up ? 1 : in.down ? -1 : 0;
                if (step != 0 && host.drawn_sheet_has_floor(step)) {
                    turn_to_ = step;
                    host.fade_out();
                    pan_x_ = -1;
                    touch_.reset();
                    touch_dragging_ = false;
                    touch_pinching_ = false;
                    touch_shown(false);
                    host.set_step(Turn);
                }
                return;
            }
            const PaperMapPage* p = book.page(page_);
            if (p != nullptr && in.up && host.has_page(p->up)) {
                begin_page_turn(host, book, p->up);
                return;
            }
            if (p != nullptr && in.down && host.has_page(p->down)) {
                begin_page_turn(host, book, p->down);
                return;
            }
            return;
        }
        zoom_ = std::min(zoom_ + d.zoom_step, kOne);
        return;
    }

    zoom_ = std::max(zoom_ - d.zoom_step, 0);
    pan_x_ += (in.stick_x * 16384) / d.cursor_divisor;
    pan_x_ = std::clamp(pan_x_, 0, d.pan_max[0] * kOne);
    pan_y_ += (in.stick_y * 16384) / d.cursor_divisor;
    pan_y_ = std::clamp(pan_y_, 0, d.pan_max[1] * kOne);
}

}  // namespace sh::screens
