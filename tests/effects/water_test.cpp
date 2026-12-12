// SPDX-License-Identifier: GPL-3.0-or-later
// Unit tests for the flare and water module (sh::effects::WaterEffects) against a scripted host.

#include "engine/effects/water.h"

#include <fstream>
#include <iterator>
#include <vector>

#include "framework/sh_test.h"

using namespace sh::effects;

namespace {

WaterParams base_params() {
    std::ifstream in(std::string(SH_PROJECT_ROOT) + "/gamedata/effects/water.json", std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    sh::Result<WaterParams> p = parse_water_params(text);
    return p ? p.value() : WaterParams{};
}

class FakeHost final : public WaterHost {
public:
    FlareView view;
    FacingProbe probe;
    bool chase = false;
    std::vector<EffectPrim> prims;
    std::vector<std::int32_t> ticks;
    int sheens = 0;
    std::int32_t dt = 136;
    std::int32_t keep = 256;

    std::int32_t sin(std::int32_t) override { return 0; }
    std::int32_t cos(std::int32_t) override { return 4096; }
    std::int32_t atan2(std::int32_t, std::int32_t) override { return 0; }
    std::int32_t delta_time() override { return dt; }
    void screen_size(std::int32_t& w, std::int32_t& h) override { w = 320; h = 240; }
    FlareView flare_view(const Vec3&, const Vec3s&) override { return view; }
    std::int32_t projection_distance() override { return 1000; }
    FacingProbe facing_probe() override { return probe; }
    bool camera_chasing() override { return chase; }
    std::int32_t fog_keep(std::int32_t) override { return keep; }
    ScreenPoint project_mirror(const Vec3&) override { return ScreenPoint{100, 50, 40}; }
    void emit(const EffectPrim& p) override { prims.push_back(p); }
    void surface_tick(std::int32_t tick) override { ticks.push_back(tick); }
    void sheen(const SheenDraw&) override { sheens++; }
};

}  // namespace

SH_TEST(water_params_file_parses) {
    const WaterParams p = base_params();
    SH_CHECK(p.flare_intensity.values.size() == 2 && p.flare_distance.values.size() == 7);
    SH_CHECK(p.flare_max == 6144 && p.ray_angles[0] == -1991 && p.scroll_tick == 136);
    SH_CHECK(p.surface_material == "DWAVE" && p.reflection_lines >= 16);
    SH_CHECK(p.original.surface_slot == 640 && p.original.surface_color == 56 && p.original.texel_scale >= 1.0);
    // The Options steps of the dashes and the picture's size: Most of Water Glints reaches the console's 0 bias and
    // keeps a positive colour, and the largest Water Pattern Size keeps a positive scale.
    SH_CHECK(p.original.glint_step > 0 && p.original.hole_bias - 2 * p.original.glint_step == 0);
    SH_CHECK(p.original.size_step > 0.0 && 1.0 - 5.0 * p.original.size_step > 0.0);
    SH_CHECK(p.original.glint_color_step > 0.0 && 1.0 - 2.0 * p.original.glint_color_step > 0.0);
    SH_CHECK(!parse_water_params(R"({"nope": 1})"));
}

SH_TEST(water_flare_target_follows_the_curves) {
    const WaterEffects fx(base_params());
    // Full strength, a lamp 0.8 m away and a 3.3 m angle value: strength 4096, distance curve
    // 16384, angle curve 614 -> (614 * 16384) >> 12.
    SH_CHECK(fx.flare_target(4096, 204, 853) == 2456);
    SH_CHECK(fx.flare_target(0, 204, 853) == 0);
    // Past the far ends of the distance and angle curves: (5324 * 819) >> 12.
    SH_CHECK(fx.flare_target(4096, 1 << 20, 1 << 20) == 1064);
}

SH_TEST(water_facing_and_zones) {
    SH_CHECK(WaterEffects::facing_factor({0, 100}) == 0);
    SH_CHECK(WaterEffects::facing_factor({50, 0}) == 0);
    SH_CHECK(WaterEffects::facing_factor({200, 100}) == 4096);
    SH_CHECK(WaterEffects::facing_factor({25, 100}) == 1024);

    const WaterZone zones[3] = {{true, 10, 0, 100, 0, 100}, {true, 20, 100, 200, 0, 100}, {false, 0, 0, 999, 0, 999}};
    SH_CHECK(WaterEffects::find_zone(zones, 3, 150, 50) == &zones[1]);
    SH_CHECK(WaterEffects::find_zone(zones, 3, 200, 50) == nullptr);  // the max edge is outside
    SH_CHECK(WaterEffects::find_zone(zones, 3, 500, 500) == nullptr);  // the disabled entry ends the list
    SH_CHECK(WaterEffects::find_zone(nullptr, 0, 0, 0) == nullptr);
}

SH_TEST(water_flare_ramps_and_draws) {
    WaterEffects fx(base_params());
    FakeHost host;
    host.view.screen = Vec3{10, -20, 3000};
    host.view.altitude = 1200;
    host.probe = {200, 100};

    fx.frame(host, 4096, Vec3s{}, Vec3{}, nullptr, 0);
    SH_CHECK(fx.state().flare_seen);
    host.prims.clear();
    fx.end_frame(host);
    // The level moves half way to the target (facing 1.0) and the halo, core, glare and
    // the whole star (16 rays + 3 ghosts) are drawn.
    const auto st = fx.state();
    SH_CHECK(!st.flare_seen && st.level == st.target / 2);
    SH_CHECK(host.prims.size() == 3 + 16 + 3);
    SH_CHECK(host.prims[0].slot == 1);  // facing the camera: in front of everything

    // Facing away: no star after the level is zero, and the draw still happens.
    host.probe = {0, 100};
    fx.frame(host, 4096, Vec3s{}, Vec3{}, nullptr, 0);
    host.prims.clear();
    host.chase = true;
    fx.end_frame(host);
    SH_CHECK(fx.state().level == 0 && host.prims.size() == 3);
}

SH_TEST(water_lamp_flare_keeps_its_own_level) {
    WaterEffects fx(base_params());
    FakeHost host;
    host.view.screen = Vec3{10, -20, 3000};
    host.view.altitude = 1200;

    // Drawn at once, half way to the target the flashlight would have, and the flashlight's state stays as it was.
    fx.lamp_flare(host, 7, 4096, Vec3s{}, Vec3{}, FacingProbe{200, 100});
    const std::int16_t target = static_cast<std::int16_t>(fx.flare_target(4096, 3000, 1200));
    SH_CHECK(fx.lamp_level(7) == target / 2 && host.prims.size() == 3 + 16 + 3);
    SH_CHECK(!fx.state().flare_seen && fx.state().level == 0);

    // A lamp that skipped a frame starts again from nothing; a suppressed flare draws nothing.
    fx.end_frame(host);
    SH_CHECK(fx.lamp_level(7) == target / 2);
    fx.end_frame(host);
    SH_CHECK(fx.lamp_level(7) == 0);
    host.prims.clear();
    fx.set_flare_suppressed(true);
    fx.lamp_flare(host, 7, 4096, Vec3s{}, Vec3{}, FacingProbe{200, 100});
    SH_CHECK(host.prims.empty() && fx.lamp_level(7) == 0);
}

SH_TEST(water_lamp_flare_fades_into_the_fog) {
    WaterEffects fx(base_params());
    FakeHost host;
    host.view.screen = Vec3{10, -20, 3000};
    host.view.altitude = 1200;

    // Half the fog: every picture of the flare at half its colour, the halo seen from behind too.
    fx.lamp_flare(host, 7, 4096, Vec3s{}, Vec3{}, FacingProbe{0, 100});
    const std::vector<EffectPrim> clear = host.prims;
    host.prims.clear();
    fx.end_frame(host);
    host.keep = 128;
    fx.lamp_flare(host, 7, 4096, Vec3s{}, Vec3{}, FacingProbe{0, 100});
    SH_CHECK(!clear.empty() && host.prims.size() == clear.size());
    for (std::size_t i = 0; i < clear.size() && i < host.prims.size(); ++i) {
        SH_CHECK(host.prims[i].rgb[0].r == (clear[i].rgb[0].r * 128) >> 8);
    }

    // Where the fog is complete nothing of it is drawn.
    host.prims.clear();
    host.keep = 0;
    fx.lamp_flare(host, 7, 4096, Vec3s{}, Vec3{}, FacingProbe{0, 100});
    SH_CHECK(host.prims.empty());

    // Without fog it fades past the far end of the distance curve and is gone at twice that depth.
    const std::int32_t reach = base_params().flare_distance.max_x;
    host.keep = 256;
    host.view.screen.z = reach + reach / 2;
    fx.lamp_flare(host, 7, 4096, Vec3s{}, Vec3{}, FacingProbe{0, 100});
    SH_CHECK(!host.prims.empty() && host.prims[1].rgb[0].r == (0x10 * 128) >> 8);  // the core, grey 0x10 when clear
    host.prims.clear();
    host.view.screen.z = reach * 2;
    fx.lamp_flare(host, 7, 4096, Vec3s{}, Vec3{}, FacingProbe{0, 100});
    SH_CHECK(host.prims.empty());
}

SH_TEST(water_surface_scrolls_in_a_zone) {
    WaterEffects fx(base_params());
    FakeHost host;
    host.view.screen = Vec3{0, 0, 10};  // behind the half-plane distance: the flare is skipped, no surface
    const WaterZone zone{true, 5, -100, 100, -100, 100};
    fx.frame(host, 0, Vec3s{}, Vec3{}, &zone, 1);
    SH_CHECK(host.ticks.empty() && host.sheens == 0);

    host.view.screen = Vec3{0, 0, 2000};
    for (int i = 0; i < 4; i++) {
        fx.frame(host, 0, Vec3s{}, Vec3{}, &zone, 1);
    }
    // Four 30 Hz ticks, each with the glint's octagon.
    SH_CHECK(host.ticks.size() == 4 && host.sheens == 4);
    SH_CHECK(host.ticks[0] == 1 && host.ticks[3] == 4);
    fx.set_reflection_suppressed(true);
    host.ticks.clear();
    fx.frame(host, 0, Vec3s{}, Vec3{}, &zone, 1);
    SH_CHECK(host.ticks.empty());
}

SH_TEST(water_original_picture_texels) {
    // A texel at full colour replaces what is under it; with the dither's -4 at (0, 0) a channel of 5 drops to 4.
    SH_CHECK(WaterEffects::picture_texel(0x1234, 0x94A5, -1, 1, 0, false) == 0x94A5);
    SH_CHECK(WaterEffects::picture_texel(0x0000, 0x94A5, -1, 0, 0, true) == 0x9084);
    // A word of 0 is a hole; an STP texel in blend mode 1 adds per 5-bit channel (5 + 8 = 13), clamped at 31.
    SH_CHECK(WaterEffects::picture_texel(0x94A5, 0x0000, 1, 1, 0, false) == 0x94A5);
    SH_CHECK(WaterEffects::picture_texel(0x94A5, 0xA108, 1, 1, 0, false) == 0xB5AD);
    SH_CHECK(WaterEffects::picture_texel(0xFFFF, 0xA108, 1, 1, 0, false) == 0xFFFF);
    // Without the STP bit the second window's texel is solid in any mode.
    SH_CHECK(WaterEffects::picture_texel(0x94A5, 0x2108, 1, 1, 0, false) == 0x2108);
}

SH_TEST(water_original_picture_windows) {
    // Tick 5: the first window's rows start at (5 >> 1) & 31 = 2, the second's columns at ((5 + 1) >> 2) & 31 = 1
    // and its rows at 8. Solid texels that name their place show which window drew last.
    OriginalSurface o = base_params().original;
    o.dither = false;
    SurfacePicture picture{};
    const auto solid = [](std::int32_t u, std::int32_t v) { return static_cast<std::uint16_t>(u | (v << 5)); };
    WaterEffects::surface_picture(o, 5, solid, picture);
    SH_CHECK(picture[0] == solid(1, 8) && picture[33] == solid(2, 9));
    // Where the second window has holes, the first one shows: rows from 2 at tick 5, from 3 at tick 6.
    const auto first_shows = [&](std::int32_t u, std::int32_t v) { return u >= 1 ? std::uint16_t{0} : solid(u, v); };
    WaterEffects::surface_picture(o, 5, first_shows, picture);
    SH_CHECK(picture[0] == solid(0, 2) && picture[31 * 32] == solid(0, 33));
    WaterEffects::surface_picture(o, 6, first_shows, picture);
    SH_CHECK(picture[0] == solid(0, 3));
}
