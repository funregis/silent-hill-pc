// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/text/game_text.h"
#include "ui/menu/menu_view.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>

#include "engine/config/pc_config.h"
#include "engine/debug/overlay/debug_overlay.h"
#include "engine/debug/overlay/toast_queue.h"
#include "engine/log/sh_log.h"
#include "engine/menu/text_fit.h"
#include "engine/game_state/game_state.h"
#include "i18n/core/unicode.h"
#include "i18n/localization.h"
#include "ui/menu/menu_background.h"
#include "ui/menu/nm_draw.h"
#include "input/mouse_pointer.h"
#include "input/touch/touch_controls.h"
#include "platform/sh_platform.h"
#include "render/gpu/render_queries.h"
#include "render/gpu/render_state.h"
#include "render/overlay/overlay.h"
#include "ui/menu/nm_draw_host.h"

namespace gs = sh::game_state;
namespace nm = sh::ui::nm;

namespace sh::menu {

bool looks_like_key(std::string_view s) {
    if (s.empty() || s.front() == '.' || s.back() == '.' || s.find('.') == std::string_view::npos) return false;
    for (const char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == ':' || c == '-';
        if (!ok) return false;
    }
    return true;
}

namespace {

constexpr int kScaleFull = 4096;  // Q12 1.0

// The longest data text a row shows, in bytes.
constexpr std::size_t kLiteralBytes = 255;

// The pause menu's rule: its 12x16 glyphs break up when shrunk below 480 lines. The lines are the frame's as
// rendered (a resized window, borderless), not the configured size. Native PSX resolution does not count: menu
// text is drawn at window resolution there too, so the Original preset keeps the sizes of every other one.
int row_scale() { return sh::config::render_height() < 480 ? kScaleFull : 3072; }

int help_scale() { return row_scale() == kScaleFull ? kScaleFull : 2560; }

// A note is small wherever the window has the lines for it: menu text is drawn at the window's resolution, so a
// low render scale (a phone's) must not blow the notes up to the rows' size.
int note_scale() {
    const int window = sh::render::published().window_height;
    return (window > 0 ? window : sh::config::render_height()) >= 480 ? 2560 : kScaleFull;
}

int scaled(int v, int scale) { return (v * scale) >> 12; }

double seconds_now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// A page shrinks to fit no further than the pause rows (their glyphs hold up at that size from 480 lines).
int min_fit_scale_now() { return row_scale(); }

int color_of(Tone t) {
    switch (t) {
    case Tone::Dim: return gs::text_color::kDarkGrey;
    case Tone::Info: return gs::text_color::kLightGrey;
    case Tone::Group: return gs::text_color::kGold;
    case Tone::Warning: return gs::text_color::kRed;
    case Tone::Good: return gs::text_color::kGreen;
    case Tone::Header:
    case Tone::Normal: break;
    }
    return gs::text_color::kWhite;
}

struct ScreenBar {
    int x, y, notches;
    double fraction;
    int scale;
    int clip_y0 = 0, clip_y1 = 0;  // the list's viewport (menu units) when one cuts it, else equal
    BarMeter meter;                // a level meter's mark and colour (mark < 0: a plain bar)
    bool is_meter = false;
};
struct ScreenBars {
    std::int32_t tick = -1;  // the menu frame that queued them: an older list is a closed menu's
    std::vector<ScreenBar> bars;
};
ScreenBars& screen_bars() {
    static ScreenBars q;
    return q;
}

// A menu point (320 units across the 4:3 frame) in the overlay's picture pixels: the inverse of the pointer's
// input/pointer_math menu_point.
bool to_picture(float mx, float my, float* px, float* py) {
    const sh::overlay::Overlay& o = sh::overlay::overlay();
    const int fw = gs::screen_width(), fh = gs::screen_height();
    if (!o.frame().valid() || fw <= 0 || fh <= 0) return false;
    const auto& shape = sh::render::picture();
    const float wide =
        (!shape.hor_plus && (shape.menu_pillarbox || shape.ui2d_wide_frames > 0)) ? GR_Ui2dWideFactor() : 1.0f;
    if (sh::i18n::right_to_left()) mx = 320.0f - mx;
    const float frame_y = sh::ui::nm_draw_host().interlaced() ? my * 2.0f - 112.0f : my;
    *px = ((mx / static_cast<float>(fw) - 0.5f) / wide + 0.5f) * o.width();
    *py = (frame_y + static_cast<float>(fh / 2) - 112.0f) / static_cast<float>(fh) * o.height();
    return true;
}

// The sliders' notches in whole screen pixels, every one as wide as the others (game pixels scaled by a fraction
// would make them differ by a pixel), as nm::bar draws them otherwise.
void draw_screen_bars() {
    ScreenBars& q = screen_bars();
    const std::int32_t tick = sh::ui::nm_draw_host().frame_counter();
    if (q.tick != tick && q.tick + 1 != tick) return;
    sh::overlay::Overlay& o = sh::overlay::overlay();
    for (const ScreenBar& bar : q.bars) {
        const auto at = [&bar](int v) { return (v * bar.scale) >> 12; };
        float l = 0, t = 0, r = 0, b = 0;
        if (!to_picture(static_cast<float>(bar.x), static_cast<float>(bar.y + 1), &l, &t) ||
            !to_picture(static_cast<float>(bar.x + at(bar.notches * 6 - 1)), static_cast<float>(bar.y + 1 + at(13)), &r,
                        &b))
            return;
        if (r < l) std::swap(l, r);
        float clip_top = 0, clip_bottom = 0, ignored = 0;
        const bool clip = bar.clip_y1 > bar.clip_y0 &&
                          to_picture(0.0f, static_cast<float>(bar.clip_y0), &ignored, &clip_top) &&
                          to_picture(0.0f, static_cast<float>(bar.clip_y1), &ignored, &clip_bottom);
        if (clip) {
            o.list().set_scissor(sh::overlay::Space::Picture, {0.0f, std::round(clip_top), o.width(),
                                                               std::round(clip_bottom) - std::round(clip_top)});
        }
        const float unit = std::max(1.0f, std::round((b - t) / static_cast<float>(std::max(1, at(13)))));
        const float step = std::max(3.0f, std::round((r - l + unit) / static_cast<float>(bar.notches)));
        const float gap = std::max(1.0f, std::round(step / 6.0f));
        const float x0 = std::round(l), top = std::round(t), bottom = std::round(b);
        const int level = static_cast<int>(std::clamp(bar.fraction, 0.0, 1.0) * 4096.0 + 0.5) * bar.notches;
        const int full = level / 4096;
        constexpr int kLit = 160, kUnlit = 64, kInner = 64;
        const int part = kUnlit + ((kLit - kUnlit) * (level % 4096)) / 4096;
        const auto grey = [](int c) {
            const float v = static_cast<float>(std::min(c, 255)) / 255.0f;
            return sh::overlay::Color{v, v, v, 1.0f};
        };
        const auto rgb = [](std::uint32_t c, float k) {
            const auto ch = [&](int shift) { return static_cast<float>((c >> shift) & 0xFF) / 255.0f * k; };
            return sh::overlay::Color{ch(0), ch(8), ch(16), 1.0f};
        };
        const auto blend = [](sh::overlay::Color a, sh::overlay::Color b, float t) {
            return sh::overlay::Color{a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, 1.0f};
        };
        for (int i = 0; i < bar.notches; ++i) {
            const int base = i < full ? kLit : i > full ? kUnlit : part;
            const float sx = x0 + static_cast<float>(i) * step;
            const float w = step - gap;
            sh::overlay::Color edge = grey(base), inner = grey(base + kInner);
            if (bar.is_meter) {
                // A meter's lit notches take its colour; the notch the level ends in, part of it.
                const std::uint32_t hue = sh::ui::nm::meter_color(bar.meter.over);
                const float t = i < full ? 1.0f : i > full ? 0.0f : static_cast<float>(level % 4096) / 4096.0f;
                edge = blend(grey(kUnlit), rgb(hue, 0.7f), t);
                inner = blend(grey(kUnlit + kInner), rgb(hue, 1.0f), t);
            }
            o.rect(sh::overlay::Space::Picture, {sx, top, w, bottom - top}, edge);
            if (w > 2.0f * unit && bottom - top > 2.0f * unit)
                o.rect(sh::overlay::Space::Picture,
                       {sx + unit, top + unit, w - 2.0f * unit, bottom - top - 2.0f * unit}, inner);
        }
        if (bar.is_meter && bar.meter.mark >= 0.0) {
            // The threshold: a line across the bar, standing out of it above and below.
            const float span = static_cast<float>(bar.notches) * step - gap;
            const float mx = std::round(x0 + static_cast<float>(std::clamp(bar.meter.mark, 0.0, 1.0)) * (span - unit));
            const float out = 2.0f * unit;
            const sh::overlay::Color shade{0.0f, 0.0f, 0.0f, 0.8f};
            o.rect(sh::overlay::Space::Picture, {mx - unit, top - out, 3.0f * unit, bottom - top + 2.0f * out}, shade);
            o.rect(sh::overlay::Space::Picture, {mx, top - out, unit, bottom - top + 2.0f * out},
                   rgb(sh::ui::nm::meter_mark_color(), 1.0f));
        }
        if (clip) o.list().clear_scissor();
    }
}

std::function<PortraitPicture(const std::string&)>& portrait_source() {
    static std::function<PortraitPicture(const std::string&)> source;
    return source;
}

struct ScreenPortrait {
    int x, y, size;
    std::string type;
    int clip_y0 = 0, clip_y1 = 0;
    int h = 0;  // a whole picture in a box `size` wide and `h` tall (MenuCanvas::portrait_box); 0: a face, square
};
struct ScreenPortraits {
    std::int32_t tick = -1;  // as ScreenBars::tick
    std::vector<ScreenPortrait> queued;
    struct Texture {
        sh::overlay::TextureId id = 0;
        const std::uint8_t* rgba = nullptr;
    };
    std::map<std::string, Texture, std::less<>> textures;  // by character, kept while the program runs
};
ScreenPortraits& screen_portraits() {
    static ScreenPortraits q;
    return q;
}

// The portraits on the overlay, over the menu (its own layer draws no pictures in its rows), each in a square.
void draw_screen_portraits() {
    ScreenPortraits& q = screen_portraits();
    const std::int32_t tick = sh::ui::nm_draw_host().frame_counter();
    if ((q.tick != tick && q.tick + 1 != tick) || !portrait_source()) return;
    sh::overlay::Overlay& o = sh::overlay::overlay();
    for (const ScreenPortrait& p : q.queued) {
        const PortraitPicture pic = portrait_source()(p.type);
        if (pic.rgba == nullptr || pic.width <= 0 || pic.height <= 0) continue;
        ScreenPortraits::Texture& t = q.textures[p.type];
        if (t.id == 0) {
            t.id = o.textures().create(pic.width, pic.height, sh::overlay::Format::Rgba8, sh::overlay::Filter::Linear,
                                       pic.rgba);
            t.rgba = pic.rgba;
        } else if (t.rgba != pic.rgba) {
            o.textures().update(t.id, pic.width, pic.height, pic.rgba);
            t.rgba = pic.rgba;
        }
        if (t.id == 0) continue;
        float l = 0, t0 = 0, r = 0, b = 0;
        if (!to_picture(static_cast<float>(p.x), static_cast<float>(p.y), &l, &t0) ||
            !to_picture(static_cast<float>(p.x + p.size), static_cast<float>(p.y + (p.h > 0 ? p.h : p.size)), &r, &b))
            continue;
        if (r < l) std::swap(l, r);
        // A portrait is stored as Harry's inventory picture is: half as wide as it is seen (a texel two units wide
        // on the inventory's 480-line screen). The menus show what the inventory shows of it, as wide as it shows it.
        constexpr float kSeenWide = 2.0f;
        constexpr sh::overlay::Rect kShown{16.0f / 104.0f, 0.0f, 84.0f / 104.0f, 134.0f / 152.0f};
        const float w = static_cast<float>(pic.width) * kShown.w * kSeenWide;
        const float h = static_cast<float>(pic.height) * kShown.h;
        if (p.h > 0) {
            const float scale = std::min((r - l) / w, (b - t0) / h);
            const float dw = std::round(w * scale), dh = std::round(h * scale);
            o.quad(sh::overlay::Space::Picture, {std::round((l + r - dw) * 0.5f), std::round(b - dh), dw, dh},
                   {1.0f, 1.0f, 1.0f, 1.0f}, t.id, kShown);
            continue;
        }
        float clip_top = 0, clip_bottom = 0, ignored = 0;
        const bool clip = p.clip_y1 > p.clip_y0 &&
                          to_picture(0.0f, static_cast<float>(p.clip_y0), &ignored, &clip_top) &&
                          to_picture(0.0f, static_cast<float>(p.clip_y1), &ignored, &clip_bottom);
        if (clip) {
            o.list().set_scissor(sh::overlay::Space::Picture, {0.0f, std::round(clip_top), o.width(),
                                                               std::round(clip_bottom) - std::round(clip_top)});
        }
        // A square as wide as it is tall on the screen: the face, the upper part of what is shown, from its middle.
        const float side = std::round(b - t0);
        const float x0 = std::round(l + (r - l - side) * 0.5f);
        constexpr float kFaceShare = 0.7f, kFaceTop = 0.04f;
        const float face_v = kShown.h * kFaceShare;
        const float face_u = face_v * static_cast<float>(pic.height) / static_cast<float>(pic.width) / kSeenWide;
        const sh::overlay::Rect uv{0.5f - face_u * 0.5f, kFaceTop, face_u, face_v};
        o.quad(sh::overlay::Space::Picture, {x0, std::round(t0), side, side}, {1.0f, 1.0f, 1.0f, 1.0f}, t.id, uv);
        if (clip) o.list().clear_scissor();
    }
}

class NmCanvas final : public MenuCanvas {
public:
    Label localize(std::string_view s) override {
        Label out;
        if (looks_like_key(s)) {
            const std::string key(s);
            const char* t = sh::i18n::ui_menu_text(key.c_str());
            // sh::i18n::ui_menu_text answers the key itself when no layer has it: show it as it is.
            if (t != nullptr && key != t) {
                out.text = t;
                return out;
            }
        }
        return literal(s);
    }

    // Data text, drawn as it is, folded to the glyphs the menu font has.
    Label literal(std::string_view s) override {
        Label out;
        out.text = nm::font_text(s, kLiteralBytes);
        out.verbatim = true;
        return out;
    }

    Label as_drawn(const Label& s) override {
        if (s.verbatim) return s;
        return Label{sh::i18n::menu_text(s.text.c_str()), true};
    }

    void set_fit_scale(int q12) override { fit_scale_ = std::clamp(q12, 1, kScaleFull); }
    int min_fit_scale() override { return min_fit_scale_now(); }
    int min_note_scale() override { return help_scale(); }

    int text_width(const Label& s, TextSize size) override {
        const int w = s.verbatim ? sh::i18n::text_width(s.text.c_str()) : nm::text_width(s.text.c_str());
        return scaled(w, scale_of(size));
    }

    void set_row_clip(int y0, int y1) override {
        clip_y0_ = y0;
        clip_y1_ = y1;
        if (y1 > y0) {
            nm::set_clip(y0, y1);
        } else {
            nm::clear_clip();
        }
    }

    void text(int x, int y, TextSize size, Tone tone, const Label& s) override {
        if (clipped(y, kClipLine)) return;
        const int sc = scale_of(size);
        sh::text::game_text().set_scale(sc);
        if (tone == Tone::Header) {
            const std::string h = std::string("\x07") + s.text;
            draw(x, y, color_of(tone), h.c_str(), s.verbatim);
        } else {
            draw(x, y, color_of(tone), s.text.c_str(), s.verbatim);
        }
        sh::text::game_text().set_scale(kScaleFull);
    }

    int fitted(int x, int y, TextSize size, Tone tone, const Label& s, int max_w, bool pan) override {
        const int sc = scale_of(size);
        const int w = text_width(s, size);
        if (clipped(y, kClipLine)) return std::min(w, max_w);
        if (w <= max_w) {
            text(x, y, size, tone, s);
            return w;
        }
        const char* shown = s.verbatim ? s.text.c_str() : sh::i18n::menu_text(s.text.c_str());
        const std::string copy(shown);
        sh::text::game_text().set_scale(sc);
        const int drawn = nm::text_fitted(x, y, color_of(tone), copy.c_str(), max_w, pan);
        sh::text::game_text().set_scale(kScaleFull);
        return drawn;
    }

    void centred(int cx, int y, TextSize size, Tone tone, const Label& s) override {
        text(cx - text_width(s, size) / 2, y, size, tone, s);
    }

    void highlight(int x0, int x1, int y_bottom) override {
        if (!clipped(y_bottom - kClipLine, kClipLine)) nm::highlight(x0, x1, y_bottom);
    }
    void value_arrows(int x_left, int x_right, int y) override {
        if (!clipped(y, kClipLine)) nm::value_arrows(x_left, x_right, y);
    }
    void scroll_arrow(int cx, int y, bool up, bool enabled) override { nm::scroll_arrow(cx, y, up, enabled); }
    void bullet(int x, int y, bool selected) override {
        if (!clipped(y, kClipLine)) nm::bullet(x, y, selected);
    }
    void set_full_scale(int q12) override { full_scale_ = std::clamp(q12, 1, kScaleFull); }
    void bar(int x, int y, int notches, double fraction, int scale) override {
        if (clipped(y, kClipLine)) return;
        if (bars_on_top_ && screen_bar(x, y, notches, fraction, scale)) return;
        nm::bar(x, y, notches, static_cast<int>(std::clamp(fraction, 0.0, 1.0) * 4096.0 + 0.5), scale);
    }
    void meter(int x, int y, int notches, double fraction, const BarMeter& meter, int scale) override {
        if (clipped(y, kClipLine)) return;
        if (bars_on_top_ && screen_bar(x, y, notches, fraction, scale, &meter)) return;
        const int mark = meter.mark < 0.0 ? -1 : static_cast<int>(std::clamp(meter.mark, 0.0, 1.0) * 4096.0 + 0.5);
        nm::meter(x, y, notches, static_cast<int>(std::clamp(fraction, 0.0, 1.0) * 4096.0 + 0.5), mark, meter.over,
                  scale);
    }
    void veil() override { nm::dim_background(); }
    void blackout() override { nm::black_background(); }
    void press_band(int x0, int x1, int y_top, int y_bottom) override { nm::press_band(x0, x1, y_top, y_bottom); }
    void lock(int x, int y, int scale) override {
        if (!clipped(y, kClipLine)) nm::lock_icon(x, y, scale);
    }
    void check(int x, int y, int scale) override {
        if (!clipped(y, kClipLine)) nm::check_icon(x, y, scale);
    }
    void sort_mark(int cx, int y, bool up, int scale) override {
        if (!clipped(y, kClipLine)) nm::sort_mark(cx, y, up, scale);
    }
    void scroll_bar(int x, int y0, int y1, int first, int shown, int total) override {
        nm::scroll_bar(x, y0, y1, first, shown, total);
    }
    void picture(const Background& bg, const Span& span, int text_right, int text_below) override {
        sh::ui::draw_menu_background(bg, span.left, span.right, text_right, text_below);
    }
    void bar_button(int x0, int x1, int y, int state, int scale) override {
        static constexpr nm::BarState kStates[] = {nm::BarState::Normal, nm::BarState::Active, nm::BarState::Selected,
                                                   nm::BarState::Disabled};
        nm::bar_button_faded(x0, x1, y, kStates[std::clamp(state, 0, 3)], scale, fade_lo_, fade_hi_, fade_);
    }
    void set_bars_on_top(bool on) override { bars_on_top_ = on; }
    void set_bar_fade(int x_lo, int x_hi, int fade) override {
        fade_lo_ = x_lo;
        fade_hi_ = x_hi;
        fade_ = fade;
    }
    void text_span(int x, int y, TextSize size, Tone tone, const Label& s, int x_lo, int x_hi, int fade) override {
        const Label shown = as_drawn(s);
        const int whole = text_width(shown, size);
        if (x >= x_lo + fade && x + whole <= x_hi - fade) {
            text(x, y, size, tone, s);
            return;
        }
        if (sh::i18n::right_to_left()) {
            if (x >= x_lo && x + whole <= x_hi) text(x, y, size, tone, s);
            return;
        }
        std::size_t pos = 0;
        while (pos < shown.text.size()) {
            const std::size_t at = pos;
            sh::i18n::decode_utf8(shown.text, pos);
            const int cx = x + text_width(Label{shown.text.substr(0, at), true}, size);
            const int cw = text_width(Label{shown.text.substr(at, pos - at), true}, size);
            const int room = std::min(cx - x_lo, x_hi - (cx + cw));
            if (room < 0) continue;
            Tone t = tone;
            if (fade > 0 && room < fade / 3)
                t = Tone::Dim;
            else if (fade > 0 && room < fade * 2 / 3)
                t = Tone::Info;
            text(cx, y, size, t, Label{shown.text.substr(at, pos - at), true});
        }
    }
    void dialog_box(int x0, int y0, int x1, int y1) override { nm::dialog_box(x0, y0, x1, y1); }
    void page_arrow(int x, int y, bool left, int scale) override { nm::page_arrow(x, y, left, scale); }
    void row_frame(int x0, int y0, int x1, int y1) override {
        if (!clipped(y0, y1 - y0)) nm::row_frame(x0, y0, x1, y1);
    }
    void field_box(int x0, int y0, int x1, int y1, bool active) override {
        if (!clipped(y0, y1 - y0)) nm::field_box(x0, y0, x1, y1, active);
    }
    void value_triangle(int x, int y, bool left, int scale) override {
        if (!clipped(y, kClipLine)) nm::value_triangle(x, y, left, scale);
    }
    void rule(int x0, int x1, int y) override { nm::rule(x0, x1, y); }

    Metrics metrics() override {
        Metrics m;
        const bool full = row_scale() == kScaleFull;
        m.centre_x = 160;
        m.header_y = full ? 34 : 38;
        m.rows_y = 60;
        m.pitch = full ? 20 : 15;
        m.visible = full ? 7 : 9;
        m.left_x = 36;
        m.right_x = 284;
        m.arrow_pad = 16;
        m.gap = 12;
        m.help_y = full ? 204 : 208;
        m.help_bottom = 222;
        return m;
    }

private:
    int scale_of(TextSize s) const {
        if (s == TextSize::Full) return full_scale_;
        if (s == TextSize::Fit) return fit_scale_;
        if (s == TextSize::Small) return note_scale();
        if (s == TextSize::Half) return full_scale_ / 2;
        return s == TextSize::Help ? help_scale() : row_scale();
    }

    int fit_scale_ = kScaleFull;
    int full_scale_ = kScaleFull;
    // set_row_clip: a line of text is about this tall (menu units); one wholly outside the band is not drawn at all.
    static constexpr int kClipLine = 12;
    int clip_y0_ = 0, clip_y1_ = 0;
    int fade_lo_ = 0, fade_hi_ = 0, fade_ = 0;
    bool bars_on_top_ = false;

    // A slider queued for the overlay: drawn there while the menu draws it, in whole screen pixels.
    bool screen_bar(int x, int y, int notches, double fraction, int scale, const BarMeter* meter = nullptr) const {
        if (notches <= 0) return false;
        ScreenBars& q = screen_bars();
        const std::int32_t tick = sh::ui::nm_draw_host().frame_counter();
        if (q.tick != tick) {
            q.tick = tick;
            q.bars.clear();
        }
        q.bars.push_back({x, y, notches, fraction, scale, clip_y0_, clip_y1_, meter != nullptr ? *meter : BarMeter{},
                          meter != nullptr});
        return true;
    }
    bool clipped(int y, int h) const { return clip_y1_ > clip_y0_ && (y + h <= clip_y0_ || y >= clip_y1_); }
    void portrait(int x, int y, int size, const std::string& type) override {
        // Drawn on the overlay, so only while nothing (a list, a question) lies over the rows.
        if (!bars_on_top_ || type.empty() || clipped(y, size)) return;
        ScreenPortraits& q = screen_portraits();
        const std::int32_t tick = sh::ui::nm_draw_host().frame_counter();
        if (q.tick != tick) {
            q.tick = tick;
            q.queued.clear();
        }
        q.queued.push_back({x, y, size, type, clip_y0_, clip_y1_});
    }
    void portrait_box(int x, int y, int w, int h, const std::string& type) override {
        if (!bars_on_top_ || type.empty() || w <= 0 || h <= 0) return;
        ScreenPortraits& q = screen_portraits();
        const std::int32_t tick = sh::ui::nm_draw_host().frame_counter();
        if (q.tick != tick) {
            q.tick = tick;
            q.queued.clear();
        }
        q.queued.push_back({x, y, w, type, 0, 0, h});
    }

    static void draw(int x, int y, int color, const char* s, bool verbatim) {
        if (verbatim) {
            nm::text_verbatim(x, y, color, s);
        } else {
            nm::text(x, y, color, s);
        }
    }
};

// Where a word of text written without spaces may break, by the line-breaking rules of those scripts.
std::vector<std::size_t> word_breaks(std::string_view word) {
    std::vector<std::size_t> out;
    std::size_t pos = 0;
    char32_t prev = 0;
    while (pos < word.size()) {
        const std::size_t at = pos;
        const char32_t cp = sh::i18n::decode_utf8(word, pos);
        if (at > 0 && (sh::i18n::breaks_anywhere(prev) || sh::i18n::breaks_anywhere(cp)) &&
            !sh::i18n::no_line_start(cp) && !sh::i18n::no_line_end(prev)) {
            out.push_back(at);
        }
        prev = cp;
    }
    return out;
}

// A note (RowDef::small) drawn in its own smaller line.
bool is_note(const RowView& r) { return r.def != nullptr && r.def->small && r.def->kind == RowKind::Info; }

Tone tone_of(const RowView& r) {
    if (!r.enabled) return Tone::Dim;
    if (r.def != nullptr && r.def->kind == RowKind::Info) return Tone::Info;
    if (r.def != nullptr && r.def->kind == RowKind::Header) return Tone::Group;
    return Tone::Normal;
}

// The value of an enabled row in the colour the row asks for (RowDef::value_tone), else as the label.
Tone value_tone_of(const RowView& r, Tone label) {
    if (!r.enabled) return label;
    switch (r.value_tone) {
    case ValueTone::Dim: return Tone::Info;  // the dark grey of a disabled row is lost over the backdrop
    case ValueTone::Accent: return Tone::Group;
    case ValueTone::Warning: return Tone::Warning;
    case ValueTone::Normal: break;
    }
    return label;
}

}  // namespace

void draw_screen_keyboard(MenuCanvas& canvas, const ScreenKeyboard& kb, const std::string& title,
                          const std::string& line, bool secret, const Span& span) {
    // In place of the page, as its question is: the line's name, the line, the keys, the row of actions and a line
    // naming the pad's buttons, in a box in the dialog's look centred on the screen, the text at the rows' size.
    const int scale = row_scale();
    const int glyph = 14 * scale / 4096;
    const int pitch = glyph + glyph * 3 / 4;
    const std::vector<std::vector<std::string>> keys = kb.keys();
    const int cx = (span.left + span.right) / 2;
    const int half = std::min(150, (span.right - span.left) / 2 - 4);
    const int x0 = cx - half, x1 = cx + half;
    // The hint wraps between its parts (three spaces apart) into as many lines as the box needs. A text of the game's
    // writes its spaces as '_'.
    const int hint_room = x1 - x0 - 16;
    const Label hint = canvas.localize("ui.keyboard.hint");
    std::vector<std::string> hint_lines;
    const std::string gap = hint.text.find("   ") != std::string::npos ? "   " : "___";
    for (std::size_t at = 0; at <= hint.text.size();) {
        std::size_t cut = hint.text.find(gap, at);
        if (cut == std::string::npos) cut = hint.text.size();
        const std::string part = hint.text.substr(at, cut - at);
        if (!part.empty()) {
            const std::string joined = hint_lines.empty() ? part : hint_lines.back() + gap + part;
            // A little to spare: a line measured to the unit is still cut when drawn.
            if (!hint_lines.empty() && canvas.text_width(Label{joined, hint.verbatim}, TextSize::Help) <= hint_room - 12) {
                hint_lines.back() = joined;
            } else {
                hint_lines.push_back(part);
            }
        }
        at = cut + 3;
    }
    const int hint_pitch = glyph * 3 / 4 + 3;
    const int height = glyph + pitch + glyph + 8 + pitch * static_cast<int>(keys.size()) +
                       hint_pitch * static_cast<int>(std::max<std::size_t>(1, hint_lines.size()));
    const int y0 = std::max(8, 118 - height / 2 - 10), y1 = y0 + height + 20;
    canvas.set_full_scale(scale);
    canvas.dialog_box(x0, y0, x1, y1);
    int y = y0 + 8;
    // The name of the line and the layout's, then the line in a field; a secret shows a star a character.
    canvas.text(x0 + 10, y, TextSize::Full, Tone::Group, canvas.localize(title));
    const Label layout = canvas.localize(kb.layout().label);
    const int layout_w = canvas.text_width(layout, TextSize::Full);
    canvas.text(x1 - 10 - layout_w, y, TextSize::Full, Tone::Info, layout);
    y += pitch;
    std::string shown = line;
    if (secret) {
        std::size_t chars = 0;
        for (const char b : line) chars += (static_cast<unsigned char>(b) & 0xC0) != 0x80 ? 1 : 0;
        shown.assign(chars, '*');
    }
    canvas.field_box(x0 + 8, y - 3, x1 - 8, y + glyph + 2, true);
    // A line longer than the field shows its end, where the caret is.
    const int room = std::max(0, x1 - x0 - 34);
    Label text = canvas.as_drawn(canvas.literal(shown));
    std::size_t from = 0;
    while (from < text.text.size() && canvas.text_width(Label{text.text.substr(from), true}, TextSize::Full) > room) {
        ++from;
        while (from < text.text.size() && (static_cast<unsigned char>(text.text[from]) & 0xC0) == 0x80) ++from;
    }
    text = Label{text.text.substr(from), true};
    canvas.text(x0 + 12, y, TextSize::Full, Tone::Normal, text);
    const int end = x0 + 12 + canvas.text_width(text, TextSize::Full);
    canvas.highlight(end + 1, end + 7, y + glyph);
    y += glyph + 8 + pitch / 2;
    const int inner = x1 - x0 - 20;
    for (std::size_t r = 0; r < keys.size(); ++r, y += pitch) {
        const bool actions = r + 1 == keys.size();
        const int n = static_cast<int>(keys[r].size());
        // Letters keep one width (twelve to a row at most) and centre their row; the actions share the whole width.
        const int cell = actions ? inner / std::max(1, n) : inner / std::max(12, n);
        const int left = cx - cell * n / 2;
        for (int k = 0; k < n; ++k) {
            const std::string& key = keys[r][static_cast<std::size_t>(k)];
            const int kx0 = left + k * cell, kx1 = kx0 + cell;
            const bool on = static_cast<int>(r) == kb.row() && k == kb.column();
            if (on) canvas.row_frame(kx0 + 1, y - 3, kx1 - 1, y + glyph + 2);
            Label label;
            Tone tone = Tone::Normal;
            switch (ScreenKeyboard::action_of(key)) {
                case KeyAction::Type:
                    label = canvas.literal(key);
                    break;
                case KeyAction::Shift:
                    label = canvas.localize("ui.keyboard.shift");
                    if (kb.shifted()) tone = Tone::Group;
                    break;
                case KeyAction::Layout:
                    label = canvas.localize("ui.keyboard.layout");
                    break;
                case KeyAction::Space:
                    label = canvas.localize("ui.keyboard.space");
                    break;
                case KeyAction::Erase:
                    label = canvas.localize("ui.keyboard.erase");
                    break;
                case KeyAction::Done:
                    label = canvas.localize("ui.keyboard.done");
                    break;
                case KeyAction::None:
                    break;
            }
            const int w = std::min(canvas.text_width(label, TextSize::Full), cell - 4);
            canvas.fitted((kx0 + kx1 - w) / 2, y, TextSize::Full, tone, label, cell - 4, false);
        }
    }
    int hint_y = y1 - 6 - hint_pitch * static_cast<int>(hint_lines.size());
    for (const std::string& l : hint_lines) {
        const Label shown{l, hint.verbatim};
        const int w = std::min(canvas.text_width(shown, TextSize::Help), hint_room);
        canvas.fitted(cx - w / 2, hint_y, TextSize::Help, Tone::Info, shown, hint_room, false);
        hint_y += hint_pitch;
    }
}

void set_portrait_source(std::function<PortraitPicture(const std::string& type)> source) {
    portrait_source() = std::move(source);
}

MenuCanvas& nm_canvas() {
    static NmCanvas canvas = [] {
        sh::debug::add_overlay_drawer(draw_screen_bars);
        sh::debug::add_overlay_drawer(draw_screen_portraits);
        return NmCanvas{};
    }();
    return canvas;
}

float claim_full_width() {
    // Over a 3D frame the frame's own widescreen mode decides: Hor+ already spans the window (also while
    // the framing gate still holds a closing world frame wide), pillarbox and stretch keep the 4:3 frame.
    if (sh::render::picture().hor_plus) return sh::render::picture().widescreen_mode == 1 ? GR_Ui2dWideFactor() : 1.0f;
    sh::render::picture().ui2d_wide_frames = 2;
    return GR_Ui2dWideFactor();
}

namespace {

constexpr int kPauseHeaderY = 64;
constexpr int kPauseRowsY = 96;
constexpr int kConfirmY = 104;
constexpr int kAnswerDy = 24;
constexpr int kAnswerCx[2] = {120, 200};
constexpr int kAnswerH = 16;
constexpr const char* kAnswerKeys[2] = {"ui.pause.yes", "ui.pause.no"};
// The touch screen's taller rows (MenuView::touch_rows).
constexpr int kTouchOptionsPitch = 24;
// The least a finger's row shrinks to so that a page fits without scrolling, and a dense table's rows on a touch
// screen (tapped only to open a row).
constexpr int kTouchOptionsMinPitch = 20;
constexpr int kTouchDensePitch = 16;
constexpr int kTouchPauseHeaderY = 40;
constexpr int kTouchPauseRowsY = 70;
constexpr int kTouchPausePitch = 26;
constexpr int kGlyphHeight = 14;  // a row's text from its y down
constexpr int kNoteGap = 2;        // a note line's pitch past its glyphs
constexpr int kTouchNotePitch = 14;
constexpr int kLinePitch = kGlyphHeight + kNoteGap;  // the lines of a label on several lines, at full size

}  // namespace

// The Options screen's geometry (as the original screen's, gamedata/menu/options.json): heading at y 20,
// bullets at x 40 with their labels at 64, a 16-line pitch, the rows above the bottom vignette band.
constexpr int kOptBulletX = 40;
constexpr int kOptLabelX = 64;
constexpr int kOptValueMin = 168;  // the retail column; a page of short labels keeps it
constexpr int kOptValueGap = 20;   // label end .. value column: the value's left arrow sits here
constexpr int kOptRight = 304;
constexpr int kOptBarNotches = 8;
constexpr int kOptBarWidth = kOptBarNotches * 6;
constexpr int kOptBarTextGap = 6;
constexpr int kOptMargin = 16;  // text keeps this far from the screen's sides
constexpr int kPageArrowRoom = 14;    // the arrow at the end of a row that opens a page
constexpr int kCaretRoom = 8;          // the caret after a line being typed
constexpr double kArrowDelay = 0.40;   // s: a value arrow held down steps again after this
constexpr double kArrowRepeat = 0.11;  // s: and then this often
constexpr int kValueArrowGap = 12;    // the tip of a triangle around the selected value, from the value
constexpr int kOptPictureRows = 256;  // the least width of the rows beside a picture
// How far the rows move left into the room a wide window adds: at 4:3 they sit where the retail screen has them,
// at 16:9 the block is better balanced and long labels and values get room for one value column at full size.
constexpr int kOptWideShift = 40;

// The chrome of the Options look (the inventory screen's bar buttons): the tab bar's labels at kTabY, a page's own
// title under the bar at kSubTitleY, the bottom bar's labels at kButtonY, the help over the bar.
constexpr int kTabY = 8;
constexpr int kSubTitleY = 30;
constexpr int kTabRowsY = 36;  // a tab's first row: its scroll arrow clear of the bar
constexpr int kButtonY = 204;
constexpr int kBarMargin = 10;  // the bars keep this far from the window's sides
constexpr int kBarGap = 6;      // between two bar buttons
constexpr int kBarPad = 10;     // a bar button's band reaches this far past its label on each side
constexpr int kBarMinWidth = 72;
constexpr double kTabPeek = 24.0;
constexpr int kTabArrowRoom = 10;  // a bar that scrolls keeps this room at each end for its arrow
constexpr int kTabFade = 24;       // and fades out over this much towards an end with more tabs past it       // a tab
                                   // brought into view shows this much of its neighbours
constexpr double kTabWheelStep = 48.0;  // a wheel notch over the tab bar scrolls it this far
constexpr double kWheelRows = 1.5;      // a wheel notch over the rows scrolls them this many rows
constexpr int kTabDragStart = 4;        // a press on the tab bar that moves this far drags it
// The rows' pitch under chrome at full size (zoomed with the text): from the narrowest a long page keeps to the
// widest a short one spreads to.
constexpr int kChromePitchMin = 20;
constexpr int kChromePitchMax = 26;
constexpr int kChromePitchFloor = 18;  // the closest the rows come before a page scrolls
constexpr int kRuleGap = 8;            // the help's top .. the rule over it .. the rows' end, 4 each
constexpr int kChromeArrowRoom = 12;   // a scroll arrow under the rows
// A dense page's text (MenuDef::dense): half the Options size from 600 lines, where those glyphs still read well.
constexpr int kDenseScale = 2048;
constexpr int kDenseMinLines = 600;
// A dense page's tab and button bars on a touch screen: still a finger's target, but nearer the table's small text
// than the full size, so the screen keeps an even look.
constexpr int kTouchDenseBarScale = 3277;  // Q12 0.8
// A dialog's box: its padding and how wide it may get.
constexpr int kDialogPad = 10;
constexpr int kDialogWidth = 280;
constexpr int kTouchDialogWidth = 360;

int MenuView::options_shift() const {
    if (dialog_) return dialog_box_.x0 + kDialogPad + 4 - kOptBulletX;
    // Under chrome the rows start under the first tab, leaving the right of the window to the picture.
    if (chrome()) return span_.left + kBarMargin + 12 - kOptBulletX;
    return std::max(span_.left, -kOptWideShift);
}
int MenuView::options_bullet_x() const { return kOptBulletX + options_shift(); }
int MenuView::options_label_x() const { return chrome() ? options_bullet_x() : kOptLabelX + options_shift(); }
int MenuView::line_pitch() const { return zoomed(kLinePitch); }

void MenuView::mark_row(int y, int label_end, bool selected) {
    if (chrome()) {
        int right = options_right() + 4;
        const Box& p = large_portrait_;
        if (p.x1 > p.x0 && y + zoomed(kGlyphHeight) + 2 > p.y0 && y - 3 < p.y1) right = std::min(right, p.x0 - 4);
        if (selected) canvas_->row_frame(options_bullet_x() - 6, y - 3, right, y + zoomed(kGlyphHeight) + 2);
        return;
    }
    canvas_->bullet(options_bullet_x(), y, selected);
    if (selected) canvas_->highlight(options_bullet_x() - 1, label_end + 2, y + kGlyphHeight);
}

// Labels, values and the help line may run into the room a wide window adds on the right.
int MenuView::options_right() const {
    if (dialog_) return dialog_box_.x1 - kDialogPad;
    const int right = std::max(kOptRight, span_.right - kOptMargin);
    // Over a picture the rows keep to the black part, as the reference screen's beside Harry.
    if (picture_)
        return std::min(right, options_bullet_x() + std::max(kOptPictureRows, (span_.right - span_.left) * 5 / 8));
    return right;
}

Metrics MenuView::metrics() const {
    Metrics m = canvas_->metrics();
    if (style_ == Style::Options) {
        m.centre_x = 160;
        m.header_y = 20;
        m.rows_y = 42;
        m.pitch = 16;
        m.visible = 9;
        m.left_x = options_bullet_x() - 4;
        m.right_x = options_right();
        m.arrow_pad = 16;
        m.gap = 12;
        m.help_y = 200;
        m.help_bottom = 220;
        if (touch_rows()) {
            // A finger needs rows about 44 dp tall: 6 rows of 24 lines on the 240-line screen.
            m.pitch = kTouchOptionsPitch;
            m.visible = 6;
        }
        if (dialog_) {
            m.header_y = dialog_box_.y0 + kDialogPad;
            m.rows_y = m.header_y + 22;
            m.visible = std::max(1, dialog_rows_);
            m.help_y = m.rows_y + m.visible * m.pitch + 4;
            m.help_bottom = dialog_box_.y1 - (has_buttons_ ? 28 : kDialogPad);
            m.centre_x = (dialog_box_.x0 + dialog_box_.x1) / 2;
            return m;
        }
        if (chrome()) {
            // The tab bar (or the page's title) above, the help and the bottom bar below; the rows between.
            m.header_y = has_tabs_ ? kSubTitleY : 20;
            m.rows_y = has_tabs_ ? (on_tab_ ? kTabRowsY : kSubTitleY + zoomed(20)) : 42;
            if (touch_rows()) m.rows_y += 4;
            m.help_bottom = has_buttons_ ? kButtonY - 4 : 220;
            m.help_y = m.help_bottom - help_pitch();
            m.centre_x = (options_bullet_x() + options_right()) / 2;
            // The rows take the height between the bar and the help (as tall as the page's longest): a short page
            // spreads its rows up to the widest pitch, a long one keeps the narrowest and scrolls.
            const int room = help_top(m) - kRuleGap - m.rows_y;
            // Rows taller than one pitch (a note, a label on two lines) take their extra lines first.
            const int rows = std::max(1, page_rows_);
            const int spread = std::max(rows, room - page_extra_);
            if (!touch_rows()) {
                m.pitch = std::clamp(spread / rows, zoomed(kChromePitchMin), zoomed(kChromePitchMax));
                // A page a little too long for its room closes its rows up rather than scrolling.
                if (rows * m.pitch + page_extra_ > room && rows * zoomed(kChromePitchFloor) + page_extra_ <= room) {
                    m.pitch = spread / rows;
                }
            } else if (dense_) {
                m.pitch = std::max(kTouchDensePitch, zoomed(kChromePitchMin));
            } else if (rows * m.pitch + page_extra_ > room) {
                // A finger's rows give up a little height before the page has to scroll.
                m.pitch = std::clamp(spread / rows, kTouchOptionsMinPitch, kTouchOptionsPitch);
            }
            // The window counts pitches of lines, a taller row taking several.
            const int total = rows * m.pitch + page_extra_;
            if (total <= room) {
                // The window counts whole pitches: the last part-pitch the rows need is theirs too, or a page that
                // fits would scroll by it.
                m.visible = (total + m.pitch - 1) / m.pitch;
            } else {
                m.visible = std::max(1, (room - kChromeArrowRoom) / m.pitch);
                // A page that scrolls fills its window: the pitch grows by what the last whole row left over.
                if (!touch_rows() && !dense_) {
                    m.pitch = std::min(zoomed(kChromePitchMax), (room - kChromeArrowRoom) / m.visible);
                }
            }
            return m;
        }
    } else if (style_ == Style::Pause) {
        m.header_y = kPauseHeaderY;
        m.rows_y = kPauseRowsY;
        m.left_x = 60;
        m.right_x = 260;
        if (touch_rows()) {
            m.header_y = kTouchPauseHeaderY;
            m.rows_y = kTouchPauseRowsY;
            m.pitch = kTouchPausePitch;
            m.visible = 6;
        }
        return m;
    }
    if (help_lines_ > 0) m.visible = place_help(m, help_lines_, help_pitch()).visible;
    return m;
}

int MenuView::help_pitch() const { return std::max(8, scaled(16, help_scale())); }

int MenuView::help_top(const Metrics& m) const {
    return std::min(m.help_y, m.help_bottom - std::max(1, help_lines_) * help_pitch());
}

int MenuView::help_left() const {
    if (dialog_) return dialog_box_.x0 + kDialogPad;
    return chrome() ? options_bullet_x() - 4 : std::min(kOptMargin, span_.left + kOptMargin);
}

int MenuView::help_right() const { return chrome() && !dialog_ ? span_.right - kBarMargin - 4 : options_right(); }

std::vector<std::string> MenuView::help_lines(const std::string& help,
                                              const std::vector<std::pair<std::string, std::string>>* args) {
    if (help.empty()) return {};
    Label h = canvas_->as_drawn(canvas_->localize(help));
    // The row's "{name}" data go into its help as into its label.
    for (const auto& [name, value] : args != nullptr ? *args : std::vector<std::pair<std::string, std::string>>{}) {
        const std::string mark = "{" + name + "}";
        const std::string text = canvas_->literal(value).text;
        for (std::size_t at = h.text.find(mark); at != std::string::npos; at = h.text.find(mark, at + text.size())) {
            h.text.replace(at, mark.size(), text);
        }
    }
    int width = 0;
    if (style_ == Style::Options) {
        width = help_right() - help_left();
    } else {
        const Metrics m = canvas_->metrics();
        width = m.right_x - m.left_x;
    }
    return wrap_words(
        h.text, width,
        [this](std::string_view piece) { return canvas_->text_width(Label{std::string(piece), true}, TextSize::Help); },
        word_breaks);
}

void MenuView::draw_help(const std::vector<std::string>& lines, const Metrics& m) {
    if (lines.empty()) return;
    const int pitch = help_pitch();
    const HelpPlace place = place_help(m, static_cast<int>(lines.size()), pitch);
    // Under chrome the help hangs from the rule over it, whatever its length.
    const int first_y = style_ == Style::Options && chrome() && !dialog_ ? help_top(m) : place.first_y;
    int left = m.left_x;
    int right = m.right_x;
    if (style_ == Style::Options) {
        left = help_left();
        right = help_right();
    }
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const Label line{lines[i], true};
        const int y = first_y + static_cast<int>(i) * pitch;
        const int tw = canvas_->text_width(line, TextSize::Help);
        // Centred on the menu's middle while it fits there; a word wider than the whole area pans.
        const int cx = style_ == Style::Options && chrome() && !dialog_ ? (left + right) / 2 : m.centre_x;
        const int half = std::min(cx - left, right - cx);
        const int x = tw <= 2 * half ? cx - tw / 2 : (tw <= right - left ? right - tw : left);
        canvas_->fitted(x, y, TextSize::Help, Tone::Info, line, right - x, true);
    }
}

void MenuView::fit(Controller& c) {
    span_ = visible_span(kMenuWidth, claim_full_width());
    read_chrome(c);
    // The help area is as tall as the page's longest help, so the row window keeps its size while the
    // selection moves.
    help_lines_ = 0;
    if (style_ != Style::Pause && c.is_open()) {
        for (const RowView& r : c.rows()) {
            if (r.def == nullptr) continue;
            if (r.def->help_fn) {
                help_lines_ = std::max(help_lines_, static_cast<int>(help_lines(r.def->help_fn()).size()));
            }
            if (r.def->help.empty()) continue;
            help_lines_ = std::max(help_lines_, static_cast<int>(help_lines(r.def->help, &r.def->args).size()));
        }
        help_lines_ = std::max(help_lines_, static_cast<int>(help_lines(c.help(), c.help_args()).size()));
    }
    page_extra_ = 0;
    if (!dialog_) dialog_fit_rows_ = 0;
    Metrics m = metrics();
    // The heights of rows whose label wraps follow from the page's value column.
    if (style_ == Style::Options && c.is_open() && !c.dropdown_open()) options_layout(c.rows(), c.title());
    if (style_ == Style::Options && chrome() && !dialog_ && c.is_open() && !c.dropdown_open()) {
        for (const RowView& r : c.rows()) page_extra_ += std::max(0, row_height(r, m) - m.pitch);
        m = metrics();
    }
    if (style_ == Style::Options && dialog_ && c.is_open() && !c.dropdown_open()) {
        // A dialog is as tall as its rows (a note or a label on two lines takes more), up to what the screen holds.
        int lines = 0;
        for (const RowView& r : c.rows()) lines += row_height(r, m);
        const int help = std::max(2, help_lines_) * help_pitch() + 4;
        const int most = std::max(1, (200 - kDialogPad - 22 - help - (has_buttons_ ? 28 : kDialogPad)) / m.pitch);
        const int rows = std::clamp((lines + m.pitch - 1) / m.pitch, 1, most);
        dialog_fit_rows_ = rows;
        // Placed again even with as many rows: the help measured since may be taller.
        dialog_rows_ = rows;
        dialog_box_ = dialog_place(dialog_rows_);
        m = metrics();
    }
    c.set_visible_rows(m.visible);
    if (row_heights_apply()) {
        c.set_row_heights(m.pitch, [this, m](const RowView& r) { return row_height(r, m); });
    } else {
        c.set_row_heights(m.pitch, nullptr);
    }
    if (smooth_rows() && c.is_open()) {
        follow_finger(c);
    } else {
        shift_ = 0;
    }
}

void MenuView::draw_marked(int cx, int y, Tone tone, const Label& label, bool selected, TextSize size) {
    // Centred the way the title rows are: the opening mark counts, the closing one hangs outside.
    const Label open{selected ? "[" : "_", true};
    const Label close{"]", true};
    const int open_w = canvas_->text_width(open, size);
    int x = cx - (canvas_->text_width(label, size) + canvas_->text_width(Label{"[", true}, size)) / 2;
    canvas_->text(x, y, size, tone, open);
    x += open_w;
    canvas_->text(x, y, size, tone, label);
    if (selected) canvas_->text(x + canvas_->text_width(label, size), y, size, tone, close);
}

void MenuView::draw_keyboard(const Controller& c) {
    const std::vector<RowView> rows = c.rows();
    const auto at = static_cast<std::size_t>(std::max(0, c.selection()));
    const std::string title = at < rows.size() && rows[at].def != nullptr ? rows[at].def->label : c.title();
    draw_screen_keyboard(*canvas_, *c.keyboard(), title, c.editing_line(), c.editing_secret(), span_);
    canvas_->set_full_scale(style_ == Style::Options ? zoom_ : kScaleFull);
}

void MenuView::draw_confirm(const Controller& c) {
    const Metrics m = metrics();
    if (style_ == Style::Options && chrome()) {
        // Over the page's background, in a box like a dialog's.
        const int w = std::min(
            span_.right - span_.left - 2 * kBarMargin,
            std::max(kDialogWidth, canvas_->text_width(canvas_->localize(c.confirm_question()), TextSize::Full) +
                                       2 * kDialogPad + 8));
        canvas_->dialog_box(160 - w / 2, kConfirmY - 14, 160 + w / 2, kConfirmY + kAnswerDy + kAnswerH + 12);
    }
    const int cx = style_ == Style::Options && chrome() ? 160 : m.centre_x;
    canvas_->centred(cx, kConfirmY, TextSize::Full, Tone::Normal, canvas_->localize(c.confirm_question()));
    for (int i = 0; i < 2; ++i) {
        const bool sel = i == 0 ? c.confirm_yes() : !c.confirm_yes();
        draw_marked(kAnswerCx[i], kConfirmY + kAnswerDy, Tone::Normal, canvas_->localize(kAnswerKeys[i]), sel,
                    TextSize::Full);
    }
}

int MenuView::hover_answer(const Controller& c, int mouse_x, int mouse_y) const {
    if (!c.confirm_open() || mouse_y < kConfirmY + kAnswerDy || mouse_y >= kConfirmY + kAnswerDy + kAnswerH) return -1;
    for (int i = 0; i < 2; ++i) {
        const Label label = canvas_->localize(kAnswerKeys[i]);
        const int w = canvas_->text_width(Label{"[", true}, TextSize::Full) +
                      canvas_->text_width(label, TextSize::Full) + canvas_->text_width(Label{"]", true}, TextSize::Full);
        const int x = kAnswerCx[i] - (canvas_->text_width(label, TextSize::Full) +
                                      canvas_->text_width(Label{"[", true}, TextSize::Full)) / 2;
        if (mouse_x >= x && mouse_x < x + w) return i;
    }
    return -1;
}

double MenuView::bar_share(int hover_row, int mouse_x, int mouse_y) const {
    // The arrows either side of a selected bar step it; they lie in the bar's own margin.
    if (value_left_.contains(mouse_x, mouse_y) || value_right_.contains(mouse_x, mouse_y)) return -1.0;
    for (const BarPlace& b : bars_) {
        // A finger is wide: a little room either side of the bar still sets its end.
        if (b.slot != hover_row || mouse_y < b.y - 4 || mouse_y > b.y + 18 || mouse_x < b.x0 - 12 || mouse_x > b.x1 + 12)
            continue;
        return std::clamp(static_cast<double>(mouse_x - b.x0) / static_cast<double>(b.x1 - b.x0), 0.0, 1.0);
    }
    return -1.0;
}

int MenuView::hover_row(const Controller& c, int mouse_x, int mouse_y) const {
    Metrics m = metrics();
    // +3: the same lead-in above the glyph that the pause rows use. A finger's taller rows are centred on the text,
    // reach across the whole screen and move with the part-row the finger scrolled.
    int lead = 3;
    if (touch_rows()) {
        lead = m.pitch / 2 - zoomed(kGlyphHeight) / 2 + shift_;
        m.left_x = span_.left;
        m.right_x = span_.right;
    }
    const int visible = std::max(1, m.visible);
    // row_at_point counts from the list's start; the controller counts from its own top.
    if (c.dropdown_open()) {
        const DropdownView d = c.dropdown();
        const int count = static_cast<int>(d.items.size());
        const int top = touch_rows() ? d.top : keep_visible(d.top, d.selected, count, visible);
        const int row = row_at_point(m, count, top, mouse_x, mouse_y + lead);
        return row < 0 || row < d.top ? -1 : row - d.top;
    }
    const std::vector<RowView> rows = c.rows();
    const std::vector<int> heights = row_heights(rows, metrics());
    const int count = static_cast<int>(rows.size());
    if (!heights.empty()) {
        const int top = std::clamp(c.scroll_top(), 0, last_top(m, heights));
        const int row = row_at_point(m, heights, top, mouse_x, mouse_y + lead);
        return row < 0 ? -1 : row - top;
    }
    const int top = std::clamp(c.scroll_top(), 0, std::max(0, count - visible));
    const int row = row_at_point(m, count, top, mouse_x, mouse_y + lead);
    return row < 0 ? -1 : row - top;
}

void MenuView::pointer_input(const Controller& c, bool pointer, int x, int y, MenuInput& mi) const {
    if (c.opened() != seen_open_) {
        seen_open_ = c.opened();
        mi.confirm = mi.click = mi.enter = mi.pointer_moved = false;
    }
    hover_tab_ = -1;
    if (pointer) {
        mi.hover_row = hover_row(c, x, y);
        mi.hover_answer = hover_answer(c, x, y);
        if (!c.confirm_open() && !c.dropdown_open()) {
            for (std::size_t i = 0; i < tab_boxes_.size(); ++i) {
                if (tab_boxes_[i].contains(x, y)) mi.hover_tab = tab_index_[i];
            }
            // A finger has no hover: the tab it dragged keeps no cursor after the lift.
            hover_tab_ = touch_rows() ? -1 : mi.hover_tab;
            // The wheel over the tab bar scrolls it.
            if (mi.wheel != 0 && tab_bar_.contains(x, y)) {
                tab_wheel_ += mi.wheel;
                mi.wheel = 0;
            }
            // The arrows of a bar that scrolls step to the next tab hidden that way.
            if (mi.click && tab_left_.contains(x, y)) mi.tab_prev = true;
            if (mi.click && tab_right_.contains(x, y)) mi.tab_next = true;
            for (std::size_t i = 0; i < button_boxes_.size(); ++i) {
                if (button_boxes_[i].contains(x, y)) mi.hover_button = static_cast<int>(i);
            }
            if (mi.hover_tab >= 0 || mi.hover_button >= 0) mi.hover_row = -1;
            if (mi.hover_row >= 0) {
                const std::vector<RowView> rows = c.rows();
                const auto at = static_cast<std::size_t>(std::max(0, c.scroll_top()) + mi.hover_row);
                if (at < rows.size() && rows[at].def != nullptr && rows[at].def->on_cell &&
                    !rows[at].def->cells.empty())
                    mi.hover_cell = cell_at(*rows[at].def, x);
            }
        }
    }
    cell_repeat(mi);
    if (!touch_rows()) {
        mouse_bars(c, pointer, x, y, mi);
        // The wheel left over (not on a bar, a tab bar or an open list) scrolls the rows smoothly, not the cursor.
        if (mi.wheel != 0 && smooth_rows() && !c.dropdown_open() && !c.confirm_open()) {
            wheel_lines_ += mi.wheel;
            mi.wheel = 0;
        }
        return;
    }
    mi.touch = true;
    // A finger points only where it taps: a drag scrolls the list and leaves the cursor where it is.
    mi.pointer_moved = false;
    if (!pointer || c.dropdown_open() || c.confirm_open()) return;
    const sh::input::touch::ListFinger finger = sh::input::touch::list_finger();
    if (finger.dragging) {
        // Sideways from a bar: the bar follows the finger, whatever its height on the row.
        if (!finger.horizontal || press_bar_slot_ < 0) return;
        for (const BarPlace& b : bars_) {
            if (b.slot != press_bar_slot_ || b.x1 <= b.x0) continue;
            mi.hover_row = press_bar_slot_;
            mi.pointer_moved = true;  // the bar's row becomes the selected one
            mi.bar_at = std::clamp(static_cast<double>(x - b.x0) / static_cast<double>(b.x1 - b.x0), 0.0, 1.0);
        }
        return;
    }
    if (mi.click && (value_left_.contains(x, y) || value_right_.contains(x, y))) {
        (value_left_.contains(x, y) ? mi.left : mi.right) = true;
        mi.click = false;
        return;
    }
    if (mi.click && mi.hover_row >= 0) mi.bar_at = bar_share(mi.hover_row, x, y);
}

void MenuView::cell_repeat(MenuInput& mi) const {
    constexpr double kFastest = 0.03;  // s between presses once it has sped up
    constexpr double kSpeedUp = 0.8;   // each press comes this much sooner than the one before
    const bool touch = touch_rows();
    const sh::input::touch::ListFinger finger =
        touch ? sh::input::touch::list_finger() : sh::input::touch::ListFinger{};
    const bool held = touch ? finger.down && !finger.dragging : sh::input::mouse_pointer().left_held();
    if (!held || mi.hover_row < 0 || mi.hover_cell < 0) {
        // A finger presses when it lifts: after presses of the hold, the lift is not one more.
        if (touch && cell_fired_) mi.click = false;
        cell_row_ = cell_col_ = -1;
        cell_fired_ = false;
        return;
    }
    if (cell_row_ != mi.hover_row || cell_col_ != mi.hover_cell) {
        cell_row_ = mi.hover_row;
        cell_col_ = mi.hover_cell;
        cell_next_ = seconds_now() + kArrowDelay;
        cell_step_ = kArrowRepeat;
        cell_fired_ = false;
        return;
    }
    if (mi.click) return;
    const double now = seconds_now();
    if (now < cell_next_) return;
    mi.click = true;
    cell_fired_ = true;
    cell_step_ = std::max(kFastest, cell_step_ * kSpeedUp);
    cell_next_ = now + cell_step_;
}

void MenuView::mouse_bars(const Controller& c, bool pointer, int x, int y, MenuInput& mi) const {
    const bool held = sh::input::mouse_pointer().left_held();
    if (!pointer || c.dropdown_open() || c.confirm_open() || c.editing()) {
        mouse_bar_slot_ = -1;
        return;
    }
    // A drag that began on a bar keeps setting it wherever the pointer goes, until the button is let go.
    if (mouse_bar_slot_ >= 0 && held && !mi.click) {
        for (const BarPlace& b : bars_) {
            if (b.slot != mouse_bar_slot_ || b.x1 <= b.x0) continue;
            mi.hover_row = mouse_bar_slot_;
            mi.hover_tab = -1;
            mi.hover_button = -1;
            mi.bar_at = std::clamp(static_cast<double>(x - b.x0) / static_cast<double>(b.x1 - b.x0), 0.0, 1.0);
        }
        return;
    }
    if (!held) {
        mouse_bar_slot_ = -1;
        mouse_arrow_ = 0;
    }
    // An arrow held down steps again, slowly at first.
    const double now = seconds_now();
    if (mouse_arrow_ != 0 && held && !mi.click) {
        const Box& box = mouse_arrow_ < 0 ? value_left_ : value_right_;
        if (box.contains(x, y) && now >= arrow_next_) {
            (mouse_arrow_ < 0 ? mi.left : mi.right) = true;
            arrow_next_ = now + kArrowRepeat;
        }
        return;
    }
    if (mi.hover_row < 0) return;
    const bool on_bar_row =
        std::any_of(bars_.begin(), bars_.end(), [&](const BarPlace& b) { return b.slot == mi.hover_row; });
    const double share = bar_share(mi.hover_row, x, y);
    if (mi.click) {
        if (share >= 0.0) {
            mi.bar_at = share;
            mouse_bar_slot_ = mi.hover_row;
            mi.pointer_moved = true;
            mi.click = false;
        } else if (value_left_.contains(x, y) || value_right_.contains(x, y)) {
            // The arrows around the value step it, as Left and Right do.
            mouse_arrow_ = value_left_.contains(x, y) ? -1 : 1;
            (mouse_arrow_ < 0 ? mi.left : mi.right) = true;
            arrow_next_ = now + kArrowDelay;
            mi.click = false;
        } else if (on_bar_row) {
            // A click beside a bar only selects its row: the value changes where the bar is pressed.
            mi.pointer_moved = true;
            mi.click = false;
        }
    }
    // The wheel over a bar moves the bar, not the cursor.
    if (mi.wheel != 0 && share >= 0.0) {
        (mi.wheel > 0 ? mi.right : mi.left) = true;
        mi.wheel = 0;
        mi.pointer_moved = true;
    }
}

void MenuView::follow_finger(Controller& c) {
    const Metrics m = metrics();
    const bool list = c.dropdown_open();
    const int count = list ? static_cast<int>(c.dropdown().items.size()) : static_cast<int>(c.rows().size());
    const int visible = std::max(1, m.visible);
    const double pitch = std::max(1, m.pitch);
    // Rows of their own heights: the list's offset is in lines, each row starts at the sum of the rows above it.
    const std::vector<int> heights = list ? std::vector<int>{} : row_heights(c.rows(), m);
    std::vector<double> tops;
    int max_top = std::max(0, count - visible);
    double range = max_top * pitch;
    if (!heights.empty()) {
        double y = 0.0;
        for (const int h : heights) {
            tops.push_back(y);
            y += h;
        }
        max_top = last_top(m, heights);
        range = std::max(0.0, y - visible * pitch);
    }
    const auto top_y = [&](int top) {
        return tops.empty() ? top * pitch : tops[static_cast<std::size_t>(std::clamp(top, 0, count - 1))];
    };
    const double now =
        std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const double dt = scroll_clock_ < 0.0 ? 0.0 : std::clamp(now - scroll_clock_, 0.0, 0.1);
    scroll_clock_ = now;

    // Another page or the list of a row's values starts where the controller has it.
    const std::string key = std::to_string(c.depth()) + "|" + c.title() + (list ? "|values" : "");
    if (key != scroll_list_) {
        scroll_list_ = key;
        scroll_ = TouchScroll{};
        scroll_.set_range(range, 0.0);
        scroll_.jump(top_y(c.scroll_top()));
        list_top_ = c.scroll_top();
        wheel_target_ = -1.0;
        wheel_lines_ = 0;
        press_bar_slot_ = -1;
    }
    // No pitch and no stops: a glide comes to rest where it runs out, never pulled onto a whole row.
    scroll_.set_range(range, 0.0);
    if (touch_rows()) sh::input::touch::claim_list_drag(scroll_.flinging());

    const sh::input::touch::ListFinger finger =
        touch_rows() ? sh::input::touch::list_finger() : sh::input::touch::ListFinger{};
    int px = 0, py = 0;
    const bool at = nm::pointer_position(&px, &py);
    if (finger.down && !finger_down_) {
        scroll_.touch();
        press_bar_slot_ = -1;
        if (at && !list && !c.confirm_open()) {
            const int row = hover_row(c, px, py);
            if (row >= 0 && bar_share(row, px, py) >= 0.0) press_bar_slot_ = row;
        }
    }
    finger_down_ = finger.down;
    const bool bar_drag = finger.horizontal && press_bar_slot_ >= 0;
    if (finger.dragging && !bar_drag && !tab_grabbed_ && at && !c.confirm_open()) {
        if (scroll_.held()) {
            scroll_.drag(py, now);
        } else {
            scroll_.grab(py, now);
        }
    } else if (scroll_.held()) {
        scroll_.release(now);
    }
    // The wheel sends the rows a few lines on, eased in; the cursor stays where it is.
    if (wheel_lines_ != 0 && !scroll_.held()) {
        const double from = wheel_target_ >= 0.0 ? wheel_target_ : scroll_.offset();
        wheel_target_ = std::clamp(from - wheel_lines_ * pitch * kWheelRows, 0.0, std::max(0.0, range));
    }
    wheel_lines_ = 0;
    if (scroll_.held()) wheel_target_ = -1.0;
    // At rest the rows stay where the finger or the wheel left them; only the keys (the cursor taken out of the
    // window) move them, to the controller's top.
    if (!scroll_.held() && !scroll_.moving() && c.scroll_top() != list_top_) {
        // Eased there like the wheel, so the rows slide rather than jump.
        wheel_target_ = std::min(top_y(c.scroll_top()), std::max(0.0, range));
    }
    bool easing = false;
    if (wheel_target_ >= 0.0) {
        const double off = scroll_.offset();
        const double next = std::fabs(wheel_target_ - off) < 0.5
                                ? wheel_target_
                                : off + (wheel_target_ - off) * std::min(1.0, dt * 14.0);
        scroll_.jump(next);
        easing = true;
        if (next == wheel_target_) wheel_target_ = -1.0;
    } else {
        scroll_.update(dt);
    }
    if (scroll_.held() || scroll_.moving() || easing) {
        int top = 0;
        if (tops.empty()) {
            top = static_cast<int>(std::floor(scroll_.offset() / pitch));
        } else {
            while (top + 1 < count && tops[static_cast<std::size_t>(top + 1)] <= scroll_.offset()) ++top;
        }
        c.set_scroll_top(std::clamp(top, 0, max_top));
    }
    list_top_ = c.scroll_top();
    shift_ = static_cast<int>(std::lround(scroll_.offset() - top_y(c.scroll_top())));
}

Window MenuView::list_window(const Metrics& m, int count, int top, const std::vector<int>& heights) const {
    if (!heights.empty()) {
        Window w = compute_window(m, heights, top);
        if (!smooth_rows() || shift_ == 0) return w;
        top = std::clamp(top, 0, last_top(m, heights));
        const int window = std::max(1, m.visible) * m.pitch;
        const int slack = m.pitch / 3;
        int y = m.rows_y - shift_;
        if (top > 0) y -= heights[static_cast<std::size_t>(top - 1)];
        w.slots.clear();
        for (int i = std::max(0, top - 1); i < count; ++i) {
            const int h = heights[static_cast<std::size_t>(i)];
            if (y > m.rows_y + window + slack) break;
            // A row that reaches into the window is drawn; its lines outside are left out (set_row_clip).
            if (y + h > m.rows_y - slack && y < m.rows_y + window + slack) w.slots.push_back({i, y, h});
            y += h;
        }
        return w;
    }
    Window w = compute_window(m, count, top);
    if (!smooth_rows() || shift_ == 0) return w;
    const int visible = std::max(1, m.visible);
    top = std::clamp(top, 0, std::max(0, count - visible));
    const int window = visible * m.pitch;
    w.slots.clear();
    for (int i = std::max(0, top - 1); i <= std::min(count - 1, top + visible); ++i) {
        const int y = m.rows_y + (i - top) * m.pitch - shift_;
        // A row that reaches into the window is drawn; its lines outside are left out (set_row_clip).
        if (y + m.pitch > m.rows_y && y < m.rows_y + window) w.slots.push_back({i, y, m.pitch});
    }
    return w;
}

bool MenuView::touch_rows() const { return Sh_IsMobile() != 0 && (style_ == Style::Options || style_ == Style::Pause); }

void MenuView::keep_toasts_off(const Metrics& m) const {
    constexpr float kListWeight = 0.5f;
    const sh::overlay::Frame& frame = sh::overlay::overlay().frame();
    if (!frame.valid()) return;
    const float tw = static_cast<float>(frame.target_w), th = static_cast<float>(frame.target_h);
    const auto keep = [&](const Box& b, float weight = 1.0f) {
        if (b.x1 <= b.x0 || b.y1 <= b.y0) return;
        float l = 0, t = 0, r = 0, d = 0;
        if (!to_picture(static_cast<float>(b.x0), static_cast<float>(b.y0), &l, &t) ||
            !to_picture(static_cast<float>(b.x1), static_cast<float>(b.y1), &r, &d))
            return;
        if (r < l) std::swap(l, r);
        sh::debug::keep_toasts_off({(frame.picture.x + l) / tw, (frame.picture.y + t) / th, (frame.picture.x + r) / tw,
                                    (frame.picture.y + d) / th, weight});
    };
    if (dialog_) {
        keep(dialog_box_);
        return;
    }
    // The rows drawn, cut to the list's window; a row costs less to cover than a button (a list is mostly read).
    const int rows_bottom = m.rows_y + std::max(1, m.visible) * m.pitch;
    for (const Box& b : row_boxes_) {
        keep({b.x0, std::max(b.y0, m.rows_y - 3), b.x1, std::min(b.y1, rows_bottom)}, kListWeight);
    }
    keep(tab_bar_);
    for (const Box& b : button_boxes_) keep(b);
    // The page's title over the rows (its usual width: a title is a word or two), read rather than pressed.
    constexpr int kTitleHalf = 70;
    keep({m.centre_x - kTitleHalf, m.header_y - 4, m.centre_x + kTitleHalf, m.header_y + zoomed(kGlyphHeight) + 2},
         sh::debug::kReadWeight);
}

void MenuView::clip_rows(const Metrics& m) {
    // The viewport, with room for the selected row's frame around the first and the last row.
    constexpr int kFrameRoom = 4;  // the frame is drawn from 3 units over the text, and its line is one more
    canvas_->set_row_clip(m.rows_y - kFrameRoom, m.rows_y + std::max(1, m.visible) * m.pitch + kFrameRoom);
}

bool MenuView::smooth_rows() const { return style_ == Style::Options || style_ == Style::Pause; }

void MenuView::draw_touch_aids(const Window& w, int count, int top, const Metrics& m,
                               const std::vector<int>& heights) {
    if (!touch_rows()) return;
    const int lead = m.pitch / 2 - zoomed(kGlyphHeight) / 2;
    // Under the finger that rests on the list: the row it will choose when it lifts.
    int px = 0, py = 0;
    if (sh::input::touch::pointer_pressed() && nm::pointer_position(&px, &py)) {
        for (const Slot& s : w.slots) {
            if (py + lead < s.y || py + lead >= s.y + s.h) continue;
            canvas_->press_band(span_.left, span_.right, s.y - lead, s.y - lead + s.h);
            break;
        }
    }
    // Where a long list is: shown all the time the page does not fit (a finger drag scrolls it).
    const int visible = std::max(1, m.visible);
    const int x = std::min(span_.right - 6, options_right() + 8);
    const int y0 = m.rows_y - lead;
    if (!heights.empty()) {
        // In lines: the rows above the window, the window, all the rows.
        int total = 0;
        int above = 0;
        for (int i = 0; i < count; ++i) {
            if (i < top) above += heights[static_cast<std::size_t>(i)];
            total += heights[static_cast<std::size_t>(i)];
        }
        const int window = visible * m.pitch;
        if (total > window) {
            canvas_->scroll_bar(x, y0, y0 + window, std::clamp(above, 0, total - window), window, total);
        }
        return;
    }
    if (count > visible) {
        canvas_->scroll_bar(x, y0, y0 + visible * m.pitch, std::clamp(top, 0, count - visible), visible, count);
    }
}

void MenuView::read_chrome(const Controller& c) {
    const bool options = style_ == Style::Options && c.is_open();
    const MenuDef* page = options ? c.current() : nullptr;
    has_tabs_ = options && !c.tabs().empty();
    on_tab_ = has_tabs_ && c.on_tab();
    has_buttons_ = options && !c.buttons().empty();
    dialog_ = page != nullptr && page->dialog && !c.dropdown_open();
    // Only a page with chrome narrows its rows beside the picture: the original Options look's large rows would wrap,
    // and a table (dense) needs the width for its columns. Elsewhere the picture lies under the rows, kept dark.
    picture_ = options && (has_tabs_ || has_buttons_) && !dialog_ &&
               (page == nullptr || (!page->dense && !page->wide)) && c.background().picture();
    page_rows_ = options ? static_cast<int>(c.rows().size()) : 0;
    zoom_ = chrome() && !touch_rows() ? row_scale() : kScaleFull;
    bar_zoom_ = zoom_;
    dense_ = page != nullptr && page->dense && !dialog_ && !c.dropdown_open();
    if (dense_ && sh::config::render_height() >= kDenseMinLines) zoom_ = std::min(zoom_, kDenseScale);
    if (dense_ && touch_rows() && zoom_ < bar_zoom_) bar_zoom_ = std::max(zoom_, kTouchDenseBarScale);
    canvas_->set_full_scale(style_ == Style::Options ? zoom_ : kScaleFull);
    if (dialog_) {
        dialog_rows_ = dialog_fit_rows_ > 0 ? dialog_fit_rows_ : std::clamp(static_cast<int>(c.rows().size()), 1, 8);
        dialog_box_ = dialog_place(dialog_rows_);
    }
}

MenuView::Box MenuView::dialog_place(int rows) const {
    const int pitch = touch_rows() ? kTouchOptionsPitch : 16;
    // A finger's dialog has full-size text: wider, where the screen has the room (a phone held sideways).
    const int width =
        std::min(touch_rows() ? kTouchDialogWidth : kDialogWidth, span_.right - span_.left - 2 * kBarMargin);
    const int help = std::max(2, help_lines_) * help_pitch() + 4;
    const int height = kDialogPad + 22 + rows * pitch + help + (has_buttons_ ? 28 : kDialogPad);
    Box b;
    b.x0 = 160 - width / 2;
    b.x1 = b.x0 + width;
    b.y0 = std::max(8, 112 - height / 2);
    b.y1 = std::min(216, b.y0 + height);
    return b;
}

void MenuView::bar_label(int x0, int x1, int y, const Label& label, Tone tone) {
    const int room = std::max(0, x1 - x0 - 4);
    const int w = canvas_->text_width(label, TextSize::Full);
    const int x = w <= room ? (x0 + x1 - w) / 2 : x0 + 2;
    canvas_->fitted(x, y, TextSize::Full, tone, label, room, false);
}

void MenuView::draw_tabs(const Controller& c) {
    tab_boxes_.clear();
    tab_index_.clear();
    tab_left_ = tab_right_ = Box{};
    tab_bar_ = Box{};
    const std::vector<TabView> tabs = c.tabs();
    if (tabs.empty()) return;
    const int n = static_cast<int>(tabs.size());
    int left = span_.left + kBarMargin;
    int right = span_.right - kBarMargin;
    // The labels keep the bar's size, never smaller than the rows'; each tab is as wide as its label.
    const int scale = bar_zoom_;
    canvas_->set_full_scale(scale);
    const int box_bottom = kTabY + scaled(20, scale);
    tab_bar_ = {span_.left, kTabY - 6, span_.right, box_bottom + 2};
    int active = 0;
    std::vector<int> width(tabs.size());
    int total = -kBarGap;
    for (int i = 0; i < n; ++i) {
        const auto k = static_cast<std::size_t>(i);
        if (tabs[k].active) active = i;
        width[k] = std::max(kBarMinWidth / 4,
                            canvas_->text_width(canvas_->localize(tabs[k].label), TextSize::Full) + 2 * kBarPad);
        total += width[k] + kBarGap;
    }
    // Tabs that fit share the bar's spare width; more scroll sideways under a finger, a drag or the wheel, between
    // the arrows at the bar's ends.
    const bool scrolls = total > right - left;
    if (scrolls) {
        left += kTabArrowRoom;
        right -= kTabArrowRoom;
    }
    if (total < right - left) {
        const int extra = (right - left - total) / n;
        for (int& w : width) w += extra;
        total = right - left;
    }
    std::vector<int> starts(tabs.size());
    for (int i = 0, x = 0; i < n; ++i) {
        starts[static_cast<std::size_t>(i)] = x;
        x += width[static_cast<std::size_t>(i)] + kBarGap;
    }
    scroll_tabs(c, starts, width, active, total - (right - left), right - left);
    const int offset = static_cast<int>(std::lround(tab_scroll_.offset()));
    // A bar that scrolls fades out towards an end with more tabs past it.
    const int fade_lo = offset > 0 ? left : left - kTabFade;
    const int fade_hi = offset < static_cast<int>(tab_scroll_.max()) - 1 ? right : right + kTabFade;
    if (scrolls) canvas_->set_bar_fade(fade_lo, fade_hi, kTabFade);
    for (int i = 0; i < n; ++i) {
        const auto k = static_cast<std::size_t>(i);
        const int x0 = left + starts[k] - offset;
        const int x1 = x0 + width[k];
        if (x1 <= left || x0 >= right) continue;
        // A tab past an end of the bar is cut there, its label a glyph at a time.
        const int cx0 = std::max(x0, left), cx1 = std::min(x1, right);
        const TabView& t = tabs[k];
        // The tab shown is a darker blue; the one with the cursor (the keys' on the bar, or the mouse's) pulses.
        const bool cursor = (t.active && c.tab_focus()) || i == hover_tab_;
        canvas_->bar_button(cx0, cx1, kTabY, cursor ? 2 : t.active ? 1 : 0, scale);
        const Label label = canvas_->localize(t.label);
        const int w = canvas_->text_width(label, TextSize::Full);
        const int lx = w <= x1 - x0 - 4 ? (x0 + x1 - w) / 2 : x0 + 2;
        if (scrolls) {
            canvas_->text_span(lx, kTabY, TextSize::Full, Tone::Normal, label, fade_lo, fade_hi, kTabFade);
        } else {
            bar_label(cx0, cx1, kTabY, label, Tone::Normal);
        }
        tab_boxes_.push_back({cx0 - 2, kTabY - 4, cx1 + 2, box_bottom});
        tab_index_.push_back(i);
    }
    canvas_->set_bar_fade(0, 0, 0);
    // Arrows in the margins say there are more tabs that way; a click steps to the next tab.
    if (offset > 0) {
        canvas_->page_arrow(left - 2 - scaled(7, scale), kTabY, true, scale);
        tab_left_ = {span_.left, kTabY - 4, left, box_bottom};
    }
    if (offset < static_cast<int>(tab_scroll_.max()) - 1) {
        canvas_->page_arrow(right + 2 + scaled(7, scale), kTabY, false, scale);
        tab_right_ = {right, kTabY - 4, span_.right, box_bottom};
    }
    canvas_->set_full_scale(zoom_);
}

void MenuView::scroll_tabs(const Controller& c, const std::vector<int>& starts, const std::vector<int>& widths,
                           int active, int range, int room) {
    const double now = seconds_now();
    const double dt = tab_clock_ < 0.0 ? 0.0 : std::clamp(now - tab_clock_, 0.0, 0.1);
    tab_clock_ = now;
    // Another bar starts with its tab shown in view.
    std::string key = std::to_string(c.depth());
    for (const TabView& t : c.tabs()) key += "|" + t.id;
    const bool fresh = key != tab_key_;
    if (fresh) {
        tab_key_ = key;
        tab_scroll_ = TouchScroll{};
        tab_seen_active_ = -1;
    }
    tab_scroll_.set_range(std::max(0, range), 1.0);
    const auto k = static_cast<std::size_t>(std::clamp(active, 0, static_cast<int>(starts.size()) - 1));
    // The tab shown (it changed, or has the keys' cursor) is brought into view, with a little of its neighbours.
    if (active != tab_seen_active_) {
        tab_seen_active_ = active;
        const double lo = starts[k] - kTabPeek, hi = starts[k] + widths[k] + kTabPeek - room;
        double want = tab_scroll_.offset();
        if (want > lo) want = lo;
        if (want < hi) want = hi;
        tab_target_ = std::clamp(want, 0.0, static_cast<double>(std::max(0, range)));
        if (fresh) tab_scroll_.jump(tab_target_);
    }

    // A finger that lands on the bar drags it sideways and lets it glide; the mouse drags it with its button held.
    const sh::input::touch::ListFinger finger = sh::input::touch::list_finger();
    int px = 0, py = 0;
    const bool at = nm::pointer_position(&px, &py);
    const bool mouse_held = !finger.down && sh::input::mouse_pointer().left_held();
    const bool down = finger.down || mouse_held;
    if (down && !tab_down_) {
        tab_grabbed_ = at && tab_bar_.contains(px, py);
        tab_press_x_ = px;
        tab_dragging_ = false;
        if (tab_grabbed_) tab_scroll_.touch();
    }
    tab_down_ = down;
    if (tab_grabbed_ && down && at && (tab_dragging_ || std::abs(px - tab_press_x_) > kTabDragStart)) {
        if (!tab_dragging_) tab_scroll_.grab(px, now);
        tab_dragging_ = true;
        tab_scroll_.drag(px, now);
        tab_target_ = -1.0;
    } else if (tab_scroll_.held()) {
        tab_scroll_.release(now);
    }
    if (!down) tab_grabbed_ = false;
    if (tab_wheel_ != 0) {
        const double from = tab_target_ >= 0.0 ? tab_target_ : tab_scroll_.offset();
        tab_target_ = std::clamp(from - tab_wheel_ * kTabWheelStep, 0.0, static_cast<double>(std::max(0, range)));
        tab_wheel_ = 0;
    }
    // A target eases in; the glide of a finger runs out by itself.
    if (tab_target_ >= 0.0 && !tab_scroll_.held()) {
        const double off = tab_scroll_.offset();
        const double next = std::fabs(tab_target_ - off) < 0.5 ? tab_target_ : off + (tab_target_ - off) * std::min(1.0, dt * 12.0);
        tab_scroll_.jump(next);
        if (next == tab_target_) tab_target_ = -1.0;
    } else {
        tab_scroll_.update(dt);
    }
}

void MenuView::draw_buttons(const Controller& c) {
    button_boxes_.clear();
    const std::vector<RowView> buttons = c.buttons();
    if (buttons.empty()) return;
    const int n = static_cast<int>(buttons.size());
    int left = span_.left + kBarMargin;
    int right = span_.right - kBarMargin;
    int y = kButtonY;
    if (dialog_) {
        left = dialog_box_.x0 + kDialogPad;
        right = dialog_box_.x1 - kDialogPad;
        y = dialog_box_.y1 - 22;
    }
    std::vector<int> widths(buttons.size());
    int total = 0;
    const auto measure = [&](int scale, int pad, int least) {
        canvas_->set_full_scale(scale);
        total = 0;
        for (int i = 0; i < n; ++i) {
            const RowView& b = buttons[static_cast<std::size_t>(i)];
            const int w = canvas_->text_width(row_label(*b.def), TextSize::Full) + 2 * pad;
            widths[static_cast<std::size_t>(i)] = std::max(least, w);
            total += widths[static_cast<std::size_t>(i)];
        }
    };
    const int room = right - left - kBarGap * (n - 1);
    const int least = dialog_ ? kBarMinWidth / 2 : kBarMinWidth;
    measure(bar_zoom_, kBarPad, least);
    // Too wide together (five buttons in a long language on a 4:3 screen): the buttons first lose their padding and
    // the labels shrink a little, so they still read whole; only past that every button gets its share and is cut.
    if (total > room) measure(bar_zoom_, kBarPad / 2, least / 2);
    if (total > room) measure(std::max(bar_zoom_ * 2 / 3, bar_zoom_ * room / total), kBarPad / 2, least / 2);
    if (total > room) {
        // Still too wide: each button is narrowed by the same share, so the long labels lose the most.
        int sum = 0;
        for (int& w : widths) sum += (w = w * room / total);
        total = sum;
    }
    // One button at the left (Back); more spread over the bar from edge to edge, as the inventory's.
    const int spare = n > 1 ? (right - left - total) / (n - 1) : 0;
    int x = left;
    for (int i = 0; i < n; ++i) {
        const RowView& b = buttons[static_cast<std::size_t>(i)];
        const int w = widths[static_cast<std::size_t>(i)];
        const bool selected = i == c.button_selection();
        if (b.def->back && b.enabled) sh::input::touch::claim_own_back();
        canvas_->bar_button(x, x + w, y, !b.enabled ? 3 : selected ? 2 : 0, bar_zoom_);
        // A button with news (the lobby's Chat) switches sharply between green and white every 600 ms.
        Tone tone = b.enabled ? Tone::Normal : Tone::Dim;
        if (b.enabled && b.blink) {
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count();
            if ((ms / 600) % 2 == 0) tone = Tone::Good;
        }
        bar_label(x, x + w, y, row_label(*b.def), tone);
        button_boxes_.push_back({x - 2, y - 4, x + w + 2, y + ((20 * bar_zoom_) >> 12)});
        x += w + spare;
    }
    canvas_->set_full_scale(zoom_);
}

void MenuView::draw(const Controller& c) {
    if (!c.is_open()) return;
    span_ = visible_span(kMenuWidth, claim_full_width());
    read_chrome(c);
    const Metrics m = metrics();
    nm::keep_text_unfiltered(true);
    row_boxes_.clear();
    // After the drawing below, which lays out the bars.
    struct KeepOff {
        const MenuView& view;
        const Metrics& m;
        ~KeepOff() { view.keep_toasts_off(m); }
    } keep_off{*this, m};

    const Background bg = c.background();
    if (bg.kind == Background::Kind::Black || bg.picture()) {
        canvas_->blackout();
        if (bg.picture()) {
            const bool shade = picture_ && style_ == Style::Options;
            canvas_->picture(bg, span_, shade ? options_right() + 8 : -100000,
                             shade ? help_top(m) - kRuleGap / 2 - 2 : 100000);
        }
    } else if (veil_ && (style_ == Style::Options || style_ == Style::Pause)) {
        canvas_->veil();
    }
    if (style_ == Style::Options) {
        tab_boxes_.clear();
        tab_index_.clear();
        button_boxes_.clear();
        if (c.confirm_open()) {
            draw_confirm(c);
            return;
        }
        if (c.keyboard() != nullptr) {
            draw_keyboard(c);
            return;
        }
        if (dialog_) {
            canvas_->dialog_box(dialog_box_.x0, dialog_box_.y0, dialog_box_.x1, dialog_box_.y1);
        } else if (!c.dropdown_open()) {
            draw_tabs(c);
        }
        if (!c.dropdown_open()) draw_buttons(c);
        draw_options(c, m);
        return;
    }
    if (c.confirm_open()) {
        draw_confirm(c);
        return;
    }
    if (c.keyboard() != nullptr) {
        draw_keyboard(c);
        return;
    }
    if (style_ == Style::Pause) {
        if (header_visible_) {
            canvas_->centred(m.centre_x, m.header_y, TextSize::Full, Tone::Header, canvas_->localize(c.title()));
        }
    } else {
        canvas_->centred(m.centre_x, m.header_y, TextSize::Row, Tone::Header, canvas_->localize(c.title()));
    }
    if (c.dropdown_open()) {
        draw_dropdown(c, m);
    } else {
        draw_rows(c, m);
        draw_help(help_lines(c.help(), c.help_args()), m);
    }
}

void MenuView::draw_rows(const Controller& c, const Metrics& m) {
    const std::vector<RowView> rows = c.rows();
    const std::vector<int> heights = row_heights(rows, m);
    const Window w = list_window(m, static_cast<int>(rows.size()), c.scroll_top(), heights);
    draw_touch_aids(w, static_cast<int>(rows.size()), c.scroll_top(), m, heights);
    clip_rows(m);
    for (const Slot& s : w.slots) {
        const RowView& r = rows[static_cast<std::size_t>(s.row)];
        if (!heights.empty() && is_note(r)) {
            draw_note(r, s, m);
            continue;
        }
        draw_row(r, s.y, s.row == c.selection(), m);
        row_boxes_.push_back({m.left_x, s.y - 3, m.right_x, s.y - 3 + s.h});
    }
    canvas_->set_row_clip(0, 0);
    const int cx = m.centre_x;
    if (w.arrow_up) canvas_->scroll_arrow(cx, w.up_y, true, true);
    if (w.arrow_down) canvas_->scroll_arrow(cx, w.down_y, false, true);
}

void MenuView::draw_row(const RowView& r, int y, bool selected, const Metrics& m) {
    const Tone tone = tone_of(r);
    const Label label = r.def != nullptr ? row_label(*r.def) : canvas_->localize(std::string());
    if (style_ == Style::Pause) {
        draw_marked(m.centre_x, y, tone, label, selected, TextSize::Row);
        return;
    }
    Label value;
    if (!r.value.empty()) value = r.value_is_key ? canvas_->localize(r.value) : canvas_->literal(r.value);

    const bool info = r.def != nullptr && (r.def->kind == RowKind::Info || r.def->kind == RowKind::Header);
    const Label open{info ? "_" : (selected ? "[" : "_"), true};
    const Label close{"]", true};
    const int open_w = canvas_->text_width(open, TextSize::Row);
    const int close_w = (selected && !info) ? canvas_->text_width(close, TextSize::Row) : 0;
    const int label_w = canvas_->text_width(label, TextSize::Row);
    const int value_w = value.text.empty() ? 0 : canvas_->text_width(value, TextSize::Row);

    const Columns cols = split_columns(m, open_w + label_w + close_w, value_w, true);
    const int text_max = std::max(0, cols.label_max - open_w - close_w);

    canvas_->text(m.left_x, y, TextSize::Row, tone, open);
    const Cut cut = r.def != nullptr ? cut_of(*r.def) : Cut::Pan;
    const int drawn = cut == Cut::Pan || cut == Cut::Wrap
                          ? canvas_->fitted(m.left_x + open_w, y, TextSize::Row, tone, label, text_max, selected)
                          : draw_cut(m.left_x + open_w, y, TextSize::Row, tone, label, text_max, cut);
    if (close_w > 0) canvas_->text(m.left_x + open_w + drawn, y, TextSize::Row, tone, close);

    if (value_w > 0) {
        const int right = m.right_x - m.arrow_pad;
        const int vw = std::min(value_w, cols.value_max);
        const int vx = right - vw;
        canvas_->fitted(vx, y, TextSize::Row, value_tone_of(r, tone), value, cols.value_max, selected);
        if (selected && r.has_arrows && r.enabled) canvas_->value_arrows(vx, right, y);
    } else if (selected && r.has_arrows && r.enabled) {
        canvas_->value_arrows(m.right_x - m.arrow_pad - 8, m.right_x - m.arrow_pad, y);
    }
}

void MenuView::draw_dropdown(const Controller& c, const Metrics& m) {
    const DropdownView d = c.dropdown();
    const int count = static_cast<int>(d.items.size());
    const int top = touch_rows() ? d.top : keep_visible(d.top, d.selected, count, m.visible);
    const Window w = list_window(m, count, top);
    draw_touch_aids(w, count, top, m);
    const int width = m.right_x - m.left_x;
    clip_rows(m);
    for (const Slot& s : w.slots) {
        const bool sel = s.row == d.selected;
        row_boxes_.push_back({m.left_x, s.y - 3, m.right_x, s.y - 3 + s.h});
        const Label label = canvas_->localize(d.items[static_cast<std::size_t>(s.row)].label);
        const Label open{sel ? "[" : "_", true};
        const Label close{"]", true};
        const int open_w = canvas_->text_width(open, TextSize::Row);
        const int close_w = sel ? canvas_->text_width(close, TextSize::Row) : 0;
        canvas_->text(m.left_x, s.y, TextSize::Row, Tone::Normal, open);
        const int drawn = canvas_->fitted(m.left_x + open_w, s.y, TextSize::Row, Tone::Normal, label,
                                          std::max(0, width - open_w - close_w), sel);
        if (sel) {
            canvas_->text(m.left_x + open_w + drawn, s.y, TextSize::Row, Tone::Normal, close);
            canvas_->highlight(m.left_x - 1, m.left_x + open_w + drawn + close_w, s.y + 14);
        }
    }
    canvas_->set_row_clip(0, 0);
    if (w.arrow_up) canvas_->scroll_arrow(m.centre_x, w.up_y, true, true);
    if (w.arrow_down) canvas_->scroll_arrow(m.centre_x, w.down_y, false, true);
}

// ---- Options style -----------------------------------------------------------------------

namespace {

// Values reach the game font through its translating chokepoint, which knows the options screen's
// literals ("Windowed", "Trilinear"): spaces become the font's '_'.
std::string engine_form(std::string_view s) {
    std::string out(s);
    for (char& ch : out) {
        if (ch == ' ') ch = '_';
    }
    return out;
}

}  // namespace

Label MenuView::value_label(const RowView& r) const {
    if (r.value.empty()) return {};
    if (r.value_is_key || (r.value.starts_with("ui.") && looks_like_key(r.value))) return canvas_->localize(r.value);
    // A secret's stars are no game text: the game's encoding has no '*' (it draws another sign).
    if (r.def != nullptr && r.def->secret) return canvas_->literal(r.value);
    return Label{engine_form(r.value), false};
}

void MenuView::draw_options(const Controller& c, const Metrics& m) {
    if (c.dropdown_open()) {
        const DropdownView d = c.dropdown();
        // The list of a row's values is headed by the row; the value the row has is drawn in gold.
        canvas_->centred(m.centre_x, m.header_y, TextSize::Full, Tone::Normal,
                         canvas_->localize(d.label.empty() ? c.title() : d.label));
        const int count = static_cast<int>(d.items.size());
        const int top = touch_rows() ? d.top : keep_visible(d.top, d.selected, count, m.visible);
        const Window w = list_window(m, count, top);
        draw_touch_aids(w, count, top, m);
        clip_rows(m);
        for (const Slot& s : w.slots) {
            const bool sel = s.row == d.selected;
            row_boxes_.push_back({options_bullet_x() - 6, s.y - 3, options_right() + 8, s.y - 3 + s.h});
            const std::string& text = d.items[static_cast<std::size_t>(s.row)].label;
            const RowView entry{nullptr, text, looks_like_key(text)};
            const Label label = value_label(entry);
            if (chrome() && sel) mark_row(s.y, 0, true);
            if (!chrome()) canvas_->bullet(options_bullet_x(), s.y, sel);
            const int drawn = canvas_->fitted(options_label_x(), s.y, TextSize::Full,
                                              s.row == d.current ? Tone::Group : Tone::Normal, label,
                                              options_right() - options_label_x(), true);
            if (sel && !chrome()) canvas_->highlight(options_bullet_x() - 1, options_label_x() + drawn + 2, s.y + 14);
        }
        canvas_->set_row_clip(0, 0);
        if (w.arrow_up) canvas_->scroll_arrow(options_arrow_x(), w.up_y, true, true);
        if (w.arrow_down) canvas_->scroll_arrow(options_arrow_x(), w.down_y, false, true);
        return;
    }
    // A tab names its page; a page opened from one says its own name under the bar, in gold.
    if (!on_tab_) {
        canvas_->centred(m.centre_x, m.header_y, TextSize::Full, has_tabs_ ? Tone::Group : Tone::Normal,
                         canvas_->localize(c.title()));
    }

    const std::vector<RowView> rows = c.rows();
    options_layout(rows, c.title());
    report_layout(c, rows);

    const std::vector<int> heights = row_heights(rows, m);
    Window w = list_window(m, static_cast<int>(rows.size()), c.scroll_top(), heights);
    // A group's caption whose first row falls past the window waits for it rather than end the window alone.
    if (w.arrow_down && !w.slots.empty() && shift_ == 0) {
        const RowView& last = rows[static_cast<std::size_t>(w.slots.back().row)];
        if (last.def != nullptr && last.def->kind == RowKind::Header) w.slots.pop_back();
    }
    draw_touch_aids(w, static_cast<int>(rows.size()), c.scroll_top(), m, heights);
    bars_.clear();
    value_left_ = value_right_ = Box{};
    clip_rows(m);
    canvas_->set_bars_on_top(!c.dropdown_open() && !c.confirm_open() && c.keyboard() == nullptr);
    std::vector<RowExtent> extents;
    for (const Slot& s : w.slots) {
        const auto i = static_cast<std::size_t>(s.row);
        if (is_note(rows[i])) {
            draw_note(rows[i], s, m);
            extents.push_back({s.y - 3, s.y - 3 + s.h, options_right(), nullptr});
            continue;
        }
        const RowPlace place = place_row(layout_in_, layout_, layout_in_.rows[i]);
        const bool selected = s.row == c.selection() && c.button_selection() < 0 && !c.tab_focus();
        const int squeeze = row_squeeze(rows[i]);
        if (squeeze < kScaleFull) canvas_->set_full_scale(zoom_ * squeeze / kScaleFull);
        const int value_y = draw_options_row(rows[i], s.y, selected, place);
        if (squeeze < kScaleFull) canvas_->set_full_scale(zoom_);
        row_boxes_.push_back(
            {options_bullet_x() - 6, s.y - 3, std::max(options_right(), options_arrow_x()) + 8, s.y - 3 + s.h});
        if (rows[i].fraction >= 0.0)
            bars_.push_back({s.row - c.scroll_top(), place.value_x, place.value_x + zoomed(kOptBarWidth), value_y});
        const bool large = rows[i].def != nullptr && rows[i].def->portrait_value && !rows[i].value_portrait.empty();
        extents.push_back({s.y - 3, s.y - 3 + s.h, row_end_, large ? &rows[i].value_portrait : nullptr});
    }
    canvas_->set_row_clip(0, 0);
    draw_large_portrait(extents);
    canvas_->set_bars_on_top(false);
    if (w.arrow_up) canvas_->scroll_arrow(options_arrow_x(), w.up_y, true, true);
    if (w.arrow_down) canvas_->scroll_arrow(options_arrow_x(), w.down_y, false, true);

    if (chrome() && !dialog_) canvas_->rule(help_left(), help_right(), help_top(m) - kRuleGap / 2);
    // While a button of the bar has the cursor its own help is the one shown.
    std::string help = c.tab_focus() ? std::string() : c.help();
    const std::vector<std::pair<std::string, std::string>>* args = c.tab_focus() ? nullptr : c.help_args();
    if (c.button_selection() >= 0) {
        const std::vector<RowView> buttons = c.buttons();
        const std::size_t b = static_cast<std::size_t>(c.button_selection());
        help = b < buttons.size() && buttons[b].def != nullptr ? buttons[b].def->help : std::string();
        args = nullptr;
    }
    draw_help(help_lines(help, args), m);
}

void MenuView::options_layout(const std::vector<RowView>& rows, const std::string& title) {
    // One value column for the whole page (not per window), so it does not jump while scrolling; the widest value
    // seen on the page is kept for the same reason when a value changes or rows come and go. A new window shape
    // starts over: the room is different. Every row is drawn at the glyphs' own size: a label longer than the room
    // beside the column goes on over more lines.
    const std::string visit = title + "|" + std::to_string(span_.left) + "|" + std::to_string(span_.right);
    if (widths_page_ != visit) {
        widths_page_ = visit;
        value_widths_.clear();
    }
    ColumnInput in;
    in.label_x = options_label_x();
    in.right = options_right();
    in.gap = kOptValueGap;
    in.min_value_x = kOptValueMin + options_shift();
    in.bar = zoomed(kOptBarWidth) + kOptBarTextGap;
    in.min_scale = kScaleFull;
    in.max_scale = kScaleFull;
    in.note_min_scale = kScaleFull;
    in.rows.reserve(rows.size());
    for (const RowView& r : rows) {
        ColumnRow cr;
        // A group caption and a note span the page and take no part in the columns.
        if (r.def != nullptr && r.def->kind != RowKind::Header && !is_note(r)) {
            cr.label = canvas_->text_width(row_label(*r.def), TextSize::Full);
            const Cut cut = cut_of(*r.def);
            cr.yields = cut == Cut::End || cut == Cut::Middle || cut == Cut::Path;
            const Label value = value_label(r);
            int& seen = value_widths_[r.def->id.empty() ? r.def->label : r.def->id];
            seen = std::max(seen, value.text.empty() ? 0 : canvas_->text_width(value, TextSize::Full));
            for (const std::string& t : r.texts) {
                if (t.empty()) continue;
                RowView other = r;
                other.value = t;
                seen = std::max(seen, canvas_->text_width(value_label(other), TextSize::Full));
            }
            // An empty field still has its box in the value column.
            cr.value = r.def->kind == RowKind::Text ? std::max(seen, 1) : seen;
            cr.bar = r.fraction >= 0.0;
        }
        in.rows.push_back(cr);
    }
    layout_ = fixed_columns(in);
    layout_in_ = std::move(in);
}

int MenuView::label_room(const RowView& r) const {
    if (r.def != nullptr && r.def->kind == RowKind::Header) return options_right() - options_bullet_x();
    const int portrait = r.def != nullptr && !r.def->portrait.empty() ? portrait_room() : 0;
    if (r.def != nullptr && r.def->kind != RowKind::Info && (r.fraction >= 0.0 || !value_label(r).text.empty())) {
        return std::max(0, layout_.value_x - kOptValueGap - options_label_x() - portrait);
    }
    return options_right() - options_label_x() - portrait;
}

std::vector<std::string> MenuView::wrap_label(const std::string& text, int room) const {
    const auto width = [this](std::string_view piece) {
        return canvas_->text_width(Label{std::string(piece), true}, TextSize::Full);
    };
    if (width(text) <= room) return {text};
    std::vector<std::string> lines = wrap_words(text, room, width, word_breaks);
    if (lines.empty()) lines.push_back(text);
    return lines;
}

int MenuView::row_squeeze(const RowView& r) const {
    if (r.def == nullptr || r.def->kind == RowKind::Header || r.def->kind == RowKind::Info || is_note(r) ||
        !r.def->cells.empty())
        return kScaleFull;
    const Cut cut = cut_of(*r.def);
    if (cut == Cut::End || cut == Cut::Middle || cut == Cut::Path) return kScaleFull;
    const Label value = value_label(r);
    const bool bar = r.fraction >= 0.0;
    const bool has_value = bar || !value.text.empty();
    const int label_w = canvas_->text_width(canvas_->as_drawn(row_label(*r.def)), TextSize::Full);
    const int label_max = label_room(r);
    const int value_w = value.text.empty() ? 0 : canvas_->text_width(value, TextSize::Full);
    const bool opens = r.def->kind == RowKind::Submenu;
    const int value_max = options_right() - (opens ? kPageArrowRoom : 0) - layout_.value_x - (bar ? layout_in_.bar : 0);
    const auto at = [](int w, int s) { return (w * s + kScaleFull - 1) / kScaleFull; };
    const auto fits = [&](int s) { return at(label_w, s) <= label_max && (!has_value || at(value_w, s) <= value_max); };
    if (fits(kScaleFull)) return kScaleFull;
    // A quarter smaller at most, and never smaller than the canvas draws legibly.
    const int floor_s = std::max(kScaleFull * 3 / 4, kScaleFull * canvas_->min_fit_scale() / std::max(1, zoom_));
    for (int s = kScaleFull - 64; s >= floor_s; s -= 64) {
        if (fits(s)) return s;
    }
    return kScaleFull;
}

bool MenuView::value_below(const RowView& r) const {
    if (r.def == nullptr || r.def->kind == RowKind::Header || r.def->kind == RowKind::Info) return false;
    if (row_squeeze(r) < kScaleFull) return false;
    if (r.fraction < 0.0 && value_label(r).text.empty()) return false;
    const Cut cut = cut_of(*r.def);
    if (cut == Cut::End || cut == Cut::Middle || cut == Cut::Path) return false;
    const int room = label_room(r);
    for (const std::string& line : wrap_label(canvas_->as_drawn(row_label(*r.def)).text, room)) {
        if (canvas_->text_width(Label{line, true}, TextSize::Full) > room) return true;
    }
    return false;
}

std::vector<std::string> MenuView::label_lines(const RowView& r) const {
    if (r.def == nullptr) return {};
    const Label label = canvas_->as_drawn(row_label(*r.def));
    const Cut cut = cut_of(*r.def);
    if (cut == Cut::End || cut == Cut::Middle || cut == Cut::Path || row_squeeze(r) < kScaleFull) return {label.text};
    return wrap_label(label.text, value_below(r) ? options_right() - options_label_x() : label_room(r));
}

int MenuView::options_arrow_x() const {
    // In a dialog the arrow stays clear of the box's frame.
    if (dialog_) return dialog_box_.x1 - 12;
    return std::min(span_.right - 10, options_right() + 4);
}

// A page with a label on several lines, or a value that still has to pan, reads as too long a translation. Said
// once per page as it is drawn (per language: the page title is translated) so a run of every page in every language
// finds them all.
void MenuView::report_layout(const Controller& c, const std::vector<RowView>& rows) {
    const std::string page = canvas_->localize(c.title()).text;
    std::string wrapped;
    std::string panned;
    for (std::size_t i = 0; i < rows.size() && i < layout_in_.rows.size(); i++) {
        if (rows[i].def == nullptr || is_note(rows[i])) continue;
        const std::string name = canvas_->localize(rows[i].def->label).text;
        const std::vector<std::string> lines = label_lines(rows[i]);
        const bool below = value_below(rows[i]);
        if (lines.size() > 1 || below)
            wrapped += (wrapped.empty() ? "" : ", ") + name + (below ? "_(value_below)" : "");
        // A word longer than the whole row pans: the translation wants a shorter word.
        const Cut cut = cut_of(*rows[i].def);
        // A row drawn a little smaller (row_squeeze) is whole on its line.
        const bool cuts =
            cut == Cut::End || cut == Cut::Middle || cut == Cut::Path || row_squeeze(rows[i]) < kScaleFull;
        const int room = below ? options_right() - options_label_x() : label_room(rows[i]);
        for (const std::string& line : lines) {
            if (cuts || canvas_->text_width(Label{line, true}, TextSize::Full) <= room) continue;
            panned += (panned.empty() ? "" : ", ") + name;
            break;
        }
        // A value wider than half the row is data (a device's name) and pans by design.
        const ColumnRow& r = layout_in_.rows[i];
        const int value = (r.bar ? layout_in_.bar : 0) + r.value;
        if (!cuts && (r.value > 0 || r.bar) && 2 * value <= layout_in_.right - layout_in_.label_x &&
            layout_.value_x + value > layout_in_.right) {
            panned += (panned.empty() ? "" : ", ") + name;
        }
    }
    if (wrapped.empty() && panned.empty()) return;
    std::string& said = reported_[page];
    const std::string what = wrapped + "|" + panned;
    if (said == what) return;
    said = what;
    // Every page fits a 16:9 window in every shipped language on one line a row; a narrower one (4:3, 16:10, 3:2)
    // has less room and puts the longer labels on two.
    const Span wide = visible_span(kMenuWidth, (16.0f / 9.0f) / (4.0f / 3.0f));
    const bool narrow = span_.right - span_.left < wide.right - wide.left;
    if (!narrow || !panned.empty()) {
        SH_WARN("[MENU] options page \"%s\": labels on several lines: %s; labels or values that pan: %s", page.c_str(),
                wrapped.empty() ? "-" : wrapped.c_str(), panned.empty() ? "-" : panned.c_str());
    } else {
        SH_LOG("[MENU] options page \"%s\": labels on several lines: %s", page.c_str(), wrapped.c_str());
    }
}

namespace {

constexpr int kCellGap = 6;
// The least room the label (a room's name) keeps before the optional columns are left out.
constexpr int kCellLabelRoom = 64;

// A cell's marks: "@dim:" first greys it ("@accent:" gold, "@warning:" red, as a row's value_tone), "@up" /
// "@down" last marks the column the table is sorted by.
struct CellText {
    std::string text;
    bool dim = false;
    std::optional<Tone> tone;
    int sort = 0;  // 1 up, -1 down
};

CellText cell_text(std::string_view raw) {
    CellText c;
    if (raw.starts_with("@dim:")) {
        c.dim = true;
        raw.remove_prefix(5);
    } else if (raw.starts_with("@accent:")) {
        c.tone = Tone::Group;
        raw.remove_prefix(8);
    } else if (raw.starts_with("@warning:")) {
        c.tone = Tone::Warning;
        raw.remove_prefix(9);
    }
    if (raw.ends_with("@up")) {
        c.sort = 1;
        raw.remove_suffix(3);
    } else if (raw.ends_with("@down")) {
        c.sort = -1;
        raw.remove_suffix(5);
    }
    c.text = std::string(raw);
    return c;
}

}  // namespace

MenuView::CellPlaces MenuView::cell_places(const RowDef& d) const {
    CellPlaces out;
    out.label_x = options_label_x();
    int x_end = options_right();
    // Menu units at the page's usual size: a dense page's columns narrow with its smaller text.
    const auto rel = [this](int v) { return v * zoom_ / std::max(1, bar_zoom_); };
    const auto width_of = [&](std::size_t i) {
        return rel(i < d.cell_widths.size() ? std::abs(d.cell_widths[i]) : 40);
    };
    const auto optional = [&d](std::size_t i) { return i < d.cell_widths.size() && d.cell_widths[i] < 0; };
    int all = 0;
    for (std::size_t i = 0; i < d.cells.size(); ++i) all += width_of(i) + kCellGap;
    const bool drop_optional = x_end - all - out.label_x < rel(kCellLabelRoom);
    out.x0.assign(d.cells.size(), 0);
    out.x1.assign(d.cells.size(), 0);
    const std::size_t before =
        std::min<std::size_t>(d.cells.size(), static_cast<std::size_t>(std::max(0, d.cells_before)));
    for (std::size_t i = 0; i < before; ++i) {
        if (drop_optional && optional(i)) continue;
        out.x0[i] = out.label_x;
        out.x1[i] = out.label_x + width_of(i);
        out.label_x = out.x1[i] + kCellGap;
    }
    for (std::size_t i = d.cells.size(); i-- > before;) {
        if (drop_optional && optional(i)) continue;
        out.x0[i] = x_end - width_of(i);
        out.x1[i] = x_end;
        x_end = out.x0[i] - kCellGap;
    }
    out.label_end = std::max(out.label_x, x_end);
    return out;
}

int MenuView::cell_at(const RowDef& d, int x) const {
    const CellPlaces p = cell_places(d);
    for (std::size_t i = 0; i < p.x0.size(); ++i) {
        if (p.x1[i] > p.x0[i] && x >= p.x0[i] - kCellGap / 2 && x < p.x1[i] + kCellGap / 2) {
            return static_cast<int>(i) + 1;
        }
    }
    return x < p.label_end + kCellGap / 2 ? 0 : -1;
}

int MenuView::draw_cells_row(const RowView& r, int y, bool selected) {
    const RowDef& d = *r.def;
    const Tone tone = tone_of(r);
    // A caption row: its texts may reach into empty neighbours. One that sorts by a click is still a row to select.
    const bool caption = d.kind == RowKind::Info || d.kind == RowKind::Header || static_cast<bool>(d.on_cell);
    const bool info = d.kind == RowKind::Info || d.kind == RowKind::Header;
    const CellPlaces p = cell_places(d);
    const int label_x = p.label_x + draw_portrait(d.portrait, p.label_x, y);
    const int glyph = zoomed(kGlyphHeight);
    for (std::size_t i = d.cells.size(); i-- > 0;) {
        if (p.x1[i] <= p.x0[i]) continue;
        const int width = p.x1[i] - p.x0[i];
        const int x = p.x0[i];
        const CellText cell = cell_text(d.cells[i]);
        if (cell.text == "@lock") {
            canvas_->lock(x + (width - zoomed(8)) / 2, y + (glyph - zoomed(12)) / 2, zoom_);
        } else if (cell.text == "@check") {
            canvas_->check(x + (width - zoomed(10)) / 2, y + (glyph - zoomed(11)) / 2, zoom_);
        } else if (cell.text == "@move_up" || cell.text == "@move_down") {
            // Twice a sort mark's size: a finger's target on a phone.
            canvas_->sort_mark(x + width / 2, y + glyph / 2 - zoomed(14), cell.text == "@move_up", zoom_ * 2);
        } else if (!cell.text.empty()) {
            const RowView view{nullptr, cell.text, looks_like_key(cell.text)};
            const Label shown = value_label(view);
            const int mark = cell.sort != 0 ? zoomed(10) : 0;
            int cx = x;
            int room = width - mark;
            if (caption) {
                // A column caption longer than its column (a translated "Players") ends at the column's right edge
                // and borrows an empty neighbour or the space after the row's own caption, never cut while it fits.
                const int w = canvas_->text_width(canvas_->as_drawn(shown), TextSize::Full) + mark;
                int spare = 0;
                const auto first_right = static_cast<std::size_t>(std::max(0, d.cells_before));
                if (i > first_right && d.cells[i - 1].empty()) {
                    spare = p.x1[i - 1] - p.x0[i - 1] + kCellGap;
                } else if (i == first_right) {
                    const int label_w = canvas_->text_width(canvas_->as_drawn(row_label(d)), TextSize::Full);
                    spare = std::max(0, x - label_x - label_w - kCellGap);
                }
                room = std::min(w, width + spare) - mark;
                cx = w <= width ? x : x + width - std::max(room + mark, width);
            }
            const Tone t = !r.enabled ? tone : cell.dim ? Tone::Dim : cell.tone.value_or(tone);
            const int drawn = draw_cut(cx, y, TextSize::Full, t, shown, std::max(room, 1), Cut::End);
            if (cell.sort != 0) canvas_->sort_mark(cx + drawn + mark / 2 + 1, y, cell.sort > 0, zoom_);
        }
    }
    if (!info && chrome()) mark_row(y, 0, selected && r.enabled);
    if (!info && !chrome()) canvas_->bullet(options_bullet_x(), y, selected && r.enabled);
    RowDef plain = d;
    const CellText label = cell_text(d.label);
    plain.label = label.text;
    const int mark = label.sort != 0 ? zoomed(10) : 0;
    const int drawn = draw_cut(label_x, y, TextSize::Full, label.dim && r.enabled ? Tone::Dim : tone, row_label(plain),
                               std::max(0, p.label_end - label_x - mark), Cut::End);
    if (label.sort != 0) canvas_->sort_mark(label_x + drawn + mark / 2 + 1, y, label.sort > 0, zoom_);
    if (selected && !info && !chrome()) canvas_->highlight(options_bullet_x() - 1, label_x + drawn + 2, y + 14);
    return y;
}

void MenuView::draw_large_portrait(const std::vector<RowExtent>& rows) {
    // A third of the screen tall, as wide as the inventory shows a portrait (84 texels two units wide by 134 lines),
    // at the right edge beside the rows that leave its place free around the choice; smaller where they leave less,
    // and left out under two rows of room. The frame of a row beside it ends before it (mark_row).
    constexpr int kTall = 80, kGap = 8;
    large_portrait_ = Box{};
    const auto at = std::find_if(rows.begin(), rows.end(), [](const RowExtent& e) { return e.portrait != nullptr; });
    if (at == rows.end()) return;
    const int right = options_right();
    const int least = 2 * zoomed(kGlyphHeight + 4);
    for (int tall = kTall; tall >= least; tall -= 4) {
        const int width = tall * 168 / 134;
        const auto clear = [&](const RowExtent& e) { return e.end + kGap <= right - width; };
        if (!clear(*at)) continue;
        auto first = at, last = at;
        while (first != rows.begin() && clear(*(first - 1))) --first;
        while (last + 1 != rows.end() && clear(*(last + 1))) ++last;
        const int top = first->top, bottom = last->bottom;
        if (bottom - top < tall) continue;
        const int y = std::clamp((at->top + at->bottom - tall) / 2, top, bottom - tall);
        large_portrait_ = Box{right - width, y, right, y + tall};
        canvas_->portrait_box(right - width, y, width, tall, *at->portrait);
        return;
    }
}

int MenuView::draw_portrait(const std::string& type, int x, int y) {
    if (type.empty()) return 0;
    // A little taller than the text, centred on it, and a gap after it.
    canvas_->portrait(x, y - zoomed(2), zoomed(kGlyphHeight + 4), type);
    return portrait_room();
}

int MenuView::portrait_room() const { return zoomed(kGlyphHeight + 4) + zoomed(4); }

int MenuView::draw_options_row(const RowView& r, int y, bool selected, const RowPlace& place) {
    row_end_ = options_right();
    if (r.def != nullptr && !r.def->cells.empty()) return draw_cells_row(r, y, selected);
    // A note is all value: its value_tone (a warning in red) colours the whole text.
    const Tone tone = is_note(r) ? value_tone_of(r, tone_of(r)) : tone_of(r);
    const bool info = r.def != nullptr && r.def->kind == RowKind::Info;
    const Label label = r.def != nullptr ? row_label(*r.def) : canvas_->localize(std::string());
    const std::vector<std::string> lines = label_lines(r);
    if (r.def != nullptr && r.def->kind == RowKind::Header) {
        // A group caption starts where the bullets do, so it reads as the title of the rows under it.
        const int x = options_bullet_x();
        row_end_ = x;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const int drawn = canvas_->fitted(x, y + static_cast<int>(i) * line_pitch(), TextSize::Full, tone,
                                              Label{lines[i], true}, std::max(0, options_right() - x), true);
            row_end_ = std::max(row_end_, x + drawn);
        }
        return y;
    }
    const Label value = value_label(r);
    const bool bar = r.fraction >= 0.0;
    const bool has_value = bar || !value.text.empty();

    const int bullet_x = options_bullet_x();
    const int portrait_w = r.def != nullptr ? draw_portrait(r.def->portrait, options_label_x(), y) : 0;
    const int label_x = options_label_x() + portrait_w;
    if (!info && !chrome()) canvas_->bullet(bullet_x, y, selected && r.enabled);
    if (!info && chrome() && selected) mark_row(y, 0, true);
    // A row that opens a page ends in an arrow at the right, as on the group rows of the Graphics tab.
    const bool opens = r.def != nullptr && r.def->kind == RowKind::Submenu;
    if (opens) canvas_->page_arrow(options_right(), y, false, zoom_);
    // Text that still does not fit pans on every row, selected or not, so nothing is ever cut (unless the row says
    // how to cut it: RowDef::cut).
    const int right = options_right() - (opens ? kPageArrowRoom : 0);
    const bool below = value_below(r);
    const int label_max = has_value && !below ? place.label_max - portrait_w : right - label_x;
    const Cut cut = r.def != nullptr ? cut_of(*r.def) : Cut::Pan;
    int drawn = 0;
    if (lines.size() <= 1) {
        drawn = draw_cut(label_x, y, TextSize::Full, tone, label, std::max(0, label_max), cut);
    } else {
        for (std::size_t i = 0; i < lines.size(); ++i) {
            drawn = std::max(drawn, draw_cut(label_x, y + static_cast<int>(i) * line_pitch(), TextSize::Full, tone,
                                             Label{lines[i], true}, std::max(0, label_max), Cut::Pan));
        }
    }
    const int last_y = y + static_cast<int>(std::max<std::size_t>(1, lines.size()) - 1) * line_pitch();
    const int vy = below ? last_y + line_pitch() : y;
    const int value_x = place.value_x + draw_portrait(r.value_portrait, place.value_x, vy);

    int value_end = value_x;
    Tone vtone = value_tone_of(r, tone);
    // A line to type into shows as a box; while it is empty its placeholder reads dim in it.
    const bool field = r.def != nullptr && r.def->kind == RowKind::Text;
    if (field) {
        canvas_->field_box(value_x - 4, vy - 3, right, vy + zoomed(kGlyphHeight) + 2, r.editing);
        if (!r.editing && r.value_is_key && r.value == r.def->placeholder) vtone = Tone::Dim;
    }
    if (bar) {
        if (r.meter.mark >= 0.0) {
            canvas_->meter(value_x, vy, kOptBarNotches, r.fraction, r.meter, zoom_);
        } else {
            canvas_->bar(value_x, vy, kOptBarNotches, r.fraction, zoom_);
        }
        value_end = value_x + zoomed(kOptBarWidth);
        if (!value.text.empty()) {
            const int vx = value_end + kOptBarTextGap;
            value_end = vx + canvas_->fitted(vx, vy, TextSize::Full, vtone, value, std::max(0, right - vx), true);
        }
    } else if (field && r.editing) {
        // A line longer than its box shows its end while it is typed, so the caret stays in view.
        const int room = std::max(0, right - value_x - kCaretRoom);
        Label shown = canvas_->as_drawn(value);
        std::size_t from = 0;
        while (from < shown.text.size() &&
               canvas_->text_width(Label{shown.text.substr(from), true}, TextSize::Full) > room) {
            ++from;
            while (from < shown.text.size() && (static_cast<unsigned char>(shown.text[from]) & 0xC0) == 0x80) ++from;
        }
        shown = Label{shown.text.substr(from), true};
        canvas_->text(value_x, vy, TextSize::Full, vtone, shown);
        value_end = value_x + canvas_->text_width(shown, TextSize::Full);
    } else if (!value.text.empty()) {
        // A line to type into shows its start, cut with "...", when it is longer than its box.
        value_end =
            value_x + canvas_->fitted(value_x, vy, TextSize::Full, vtone, value, std::max(0, right - value_x), !field);
    }

    // A box to type into reaches the right edge; a value with arrows ends after its right arrow.
    row_end_ = field || opens ? options_right() : std::max(label_x + drawn, value_end + zoomed(kValueArrowGap) + 4);
    if (r.editing) {
        // The caret blinks after the line being typed.
        const auto ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count();
        if ((ms / 500) % 2 == 0) canvas_->highlight(value_end + 1, value_end + 7, vy + zoomed(kGlyphHeight));
    }
    if (!selected) return vy;
    if (!info && !chrome()) canvas_->highlight(bullet_x - 1, label_x + drawn + 2, last_y + 14);
    if (!has_value || !r.has_arrows || !r.enabled) return vy;
    const int glyph = zoomed(kGlyphHeight);
    if (chrome()) {
        const int gap = zoomed(kValueArrowGap);
        canvas_->value_triangle(place.value_x - gap, vy, true, zoom_);
        canvas_->value_triangle(value_end + gap, vy, false, zoom_);
        value_left_ = {place.value_x - gap - 4, vy - 3, place.value_x - 1, vy + glyph + 3};
        value_right_ = {value_end + 1, vy - 3, value_end + gap + 4, vy + glyph + 3};
    } else {
        canvas_->value_arrows(place.value_x, value_end, vy);
        value_left_ = {place.value_x - 16, vy - 3, place.value_x - 4, vy + 17};
        value_right_ = {value_end + 4, vy - 3, value_end + 16, vy + 17};
    }
    return vy;
}

// ---- Rows of their own heights: notes ------------------------------------------------------

TextSize MenuView::note_size(const RowView& r) const {
    if (r.def != nullptr && r.def->half) return TextSize::Half;
    return style_ == Style::Options ? TextSize::Full : TextSize::Small;
}

int MenuView::note_glyphs(const RowView& r) const {
    if (r.def != nullptr && r.def->half) return std::max(1, zoomed(kGlyphHeight) / 2);
    return style_ == Style::Options ? zoomed(kGlyphHeight) : scaled(kGlyphHeight, note_scale());
}

int MenuView::small_pitch(const Metrics& m, const RowView& r) const {
    const int glyphs = note_glyphs(r);
    const int pitch = touch_rows() ? std::max(kTouchNotePitch, glyphs + 2 * kNoteGap) : glyphs + kNoteGap;
    return std::clamp(pitch, 1, std::max(1, m.pitch));
}

int MenuView::note_x(const Metrics& m) const {
    if (style_ == Style::Options) return options_label_x();
    return m.left_x + canvas_->text_width(Label{"_", true}, TextSize::Row);
}

int MenuView::note_width(const Metrics& m) const {
    return std::max(0, (style_ == Style::Options ? options_right() : m.right_x) - note_x(m));
}

std::vector<int> MenuView::row_heights(const std::vector<RowView>& rows, const Metrics& m) const {
    if (!row_heights_apply()) return {};
    std::vector<int> out;
    out.reserve(rows.size());
    bool varied = false;
    for (const RowView& r : rows) {
        out.push_back(row_height(r, m));
        varied = varied || out.back() != m.pitch;
    }
    if (!varied) out.clear();
    return out;
}

int MenuView::row_height(const RowView& r, const Metrics& m) const {
    if (!row_heights_apply()) return m.pitch;
    if (!is_note(r)) {
        if (style_ != Style::Options) return m.pitch;
        const int lines = static_cast<int>(label_lines(r).size()) + (value_below(r) ? 1 : 0);
        return m.pitch + std::max(0, lines - 1) * line_pitch();
    }
    const int pitch = small_pitch(m, r);
    int lines = 1;
    if (cut_of(*r.def) == Cut::Wrap) lines = std::max<int>(1, static_cast<int>(note_lines(r, note_width(m)).size()));
    // A note longer than the whole window shows what the window holds, unless the rows scroll freely: then all of it
    // scrolls through the window.
    const int window = std::max(1, m.visible) * m.pitch;
    const int own = std::max(pitch, (smooth_rows() ? lines : std::min(window / pitch, lines)) * pitch);
    // Under chrome the rows spread wider than a note's lines: half the difference keeps the next row off its text.
    if (style_ == Style::Options && chrome() && !touch_rows()) return own + std::max(0, m.pitch - pitch) / 2;
    return own;
}

Label MenuView::row_label(const RowDef& d) const {
    std::string raw = d.label;
    if (cut_of(d) == Cut::Path && !looks_like_key(raw)) raw = std::string(last_path_component(raw));
    const Label label = canvas_->localize(raw);
    if (d.args.empty()) return label;
    Label out = canvas_->as_drawn(label);
    for (const auto& [name, value] : d.args) {
        const std::string mark = "{" + name + "}";
        // A value that is itself a text key (a character's name) reads in the current language.
        const std::string text = value.starts_with("ui.") && looks_like_key(value)
                                     ? canvas_->as_drawn(canvas_->localize(value)).text
                                     : canvas_->literal(value).text;
        std::size_t at = out.text.find(mark);
        while (at != std::string::npos) {
            out.text.replace(at, mark.size(), text);
            at = out.text.find(mark, at + text.size());
        }
    }
    out.verbatim = true;
    return out;
}

Label MenuView::note_text(const RowView& r) const {
    std::string text = r.def->label.empty() ? std::string() : canvas_->as_drawn(row_label(*r.def)).text;
    if (!r.value.empty()) {
        Label value;
        if (r.value_is_key || (r.value.starts_with("ui.") && looks_like_key(r.value))) {
            value = canvas_->as_drawn(canvas_->localize(r.value));
        } else {
            value = canvas_->literal(cut_of(*r.def) == Cut::Path ? std::string(last_path_component(r.value)) : r.value);
        }
        if (!text.empty() && !value.text.empty()) text += '_';
        text += value.text;
    }
    return Label{std::move(text), true};
}

std::vector<std::string> MenuView::note_lines(const RowView& r, int width) const {
    const Label text = note_text(r);
    if (cut_of(*r.def) != Cut::Wrap) return {text.text};
    return wrap_words(
        text.text, width,
        [this, &r](std::string_view piece) {
            return canvas_->text_width(Label{std::string(piece), true}, note_size(r));
        },
        word_breaks);
}

void MenuView::draw_note(const RowView& r, const Slot& s, const Metrics& m) {
    const int pitch = small_pitch(m, r);
    const int glyphs = note_glyphs(r);
    // A finger's rows centre their text in the row; the note keeps to the top of its own lines the same way.
    const int band_top = touch_rows() ? s.y - (m.pitch / 2 - zoomed(kGlyphHeight) / 2) : s.y;
    const int y = band_top + std::max(0, (pitch - glyphs) / 2);
    // A note is all value: its value_tone (a warning in red) colours the whole text.
    const Tone tone = r.enabled ? value_tone_of(r, Tone::Info) : Tone::Dim;
    const int x = note_x(m);
    const int width = note_width(m);
    const Cut cut = cut_of(*r.def);
    if (cut == Cut::Wrap) {
        const std::vector<std::string> lines = note_lines(r, width);
        const int shown = std::max(1, s.h / pitch);
        for (int i = 0; i < std::min(shown, static_cast<int>(lines.size())); ++i) {
            draw_cut(x, y + i * pitch, note_size(r), tone, Label{lines[static_cast<std::size_t>(i)], true}, width,
                     Cut::End);
        }
        return;
    }
    draw_cut(x, y, note_size(r), tone, note_text(r), width, cut == Cut::Path ? Cut::End : cut);
}

int MenuView::draw_cut(int x, int y, TextSize size, Tone tone, const Label& s, int max_w, Cut cut) {
    if (cut == Cut::Pan || cut == Cut::Wrap) return canvas_->fitted(x, y, size, tone, s, max_w, true);
    if (cut != Cut::Middle) return canvas_->fitted(x, y, size, tone, s, max_w, false);
    const Label drawn = canvas_->as_drawn(s);
    const int w = canvas_->text_width(drawn, size);
    if (w <= max_w) {
        canvas_->text(x, y, size, tone, drawn);
        return w;
    }
    const FittedText fit = fit_middle_ellipsis(drawn.text, max_w, [this, size](const char* t) {
        return canvas_->text_width(Label{t, true}, size);
    });
    const Label out{fit.text, true};
    canvas_->text(x, y, size, tone, out);
    return std::min(max_w, canvas_->text_width(out, size));
}

}  // namespace sh::menu
