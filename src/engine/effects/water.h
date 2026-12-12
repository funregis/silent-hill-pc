// SPDX-License-Identifier: GPL-3.0-or-later
// Water of the flashlight scene: the chest lens flare, the
// reflecting sewer-water surface (the wave clock, the glint quad and the
// octagonal sheen). The module decides what is drawn; the game's bridge (water_bridge.cpp)
// owns the projection, the packets and the texture memory. Numbers: gamedata/effects/water.json.

#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

#include "engine/effects/effect_prims.h"
#include "formats/common/status.h"

namespace sh::effects {

// Piecewise-linear table spread evenly over [min_x, max_x].
struct WaterCurve {
    std::vector<std::int32_t> values;
    std::int32_t min_x = 0;
    std::int32_t max_x = 0;
};

// The console's own surface (water.json "original"): a small picture drawn each tick from two moving windows of the
// wave sheet, which the water's polygons show as their 15-bit texels, subtracted from what lies under them. Places
// are video-memory x, y.
struct OriginalSurface {
    std::int32_t sheet_page = 45;  // texture page word of the wave sheet: place, colour depth, blend mode
    std::array<std::int32_t, 2> sheet_palette{224, 0};
    std::array<std::int32_t, 2> target{832, 224};
    std::int32_t surface_color = 56;  // the water polygons' one colour, 128 = the picture as it is
    std::int32_t surface_slot = 640;  // the world ordering slot the water polygons are sorted to
    double texel_scale = 1.0;         // picture texels per texel of the polygons' UVs (above 1: finer)
    std::int32_t hole_bias = 0;       // 0..255 taken off with every texel: where the picture is black too
    std::int32_t glint_step = 0;      // hole_bias taken off per step of Options > Water Glints above Default
    double glint_color_step = 0.0;    // surface_color's share taken off per step of Water Glints above Default
    double size_step = 0.0;           // texel_scale's share taken off per step of Options > Water Pattern Size
    std::int32_t first_shift = 1;
    std::int32_t second_shift = 2;
    std::int32_t second_lead = 1;
    std::int32_t second_row = 8;
    bool dither = true;
};

// The 32 x 32 picture of the original surface, 16-bit words row by row (5 bits a channel, bit 15 the STP bit).
constexpr int kSurfacePictureSize = 32;
using SurfacePicture = std::array<std::uint16_t, kSurfacePictureSize * kSurfacePictureSize>;

struct WaterParams {
    WaterCurve flare_intensity;  // the flashlight's light strength
    WaterCurve flare_distance;   // the lamp's distance from the camera
    WaterCurve flare_angle;      // the angle to the camera axis
    std::int32_t flare_max = 6144;
    std::array<std::int32_t, 16> ray_angles{};
    std::array<std::array<std::int32_t, 2>, 4> ray_shape{};  // one star ray, (x, y) pixels
    std::int32_t hidden_depth = 128;  // the glint is skipped nearer than this (depth words * 4)
    std::int32_t glint_slot = 641;    // ordering-table slot of the glint and the sheen

    // The octagon sheen: eight segments around a point in front of the lamp, Q8 metres.
    std::int32_t octagon_centre_z = 179;  // the projected hub, in front of the plate
    std::int32_t inner_radius = 51;
    std::int32_t inner_z = 307;
    std::int32_t outer_top = 51;  // the outer corners' height
    std::int32_t outer_radius = 563;
    std::int32_t outer_z = 384;
    std::int32_t ring_slot = 641;  // the bright ring and its fan
    std::int32_t band_slot = 639;  // the dark band and its fan
    std::array<std::array<Rgb, 4>, 4> octagon_colors{};  // ring, ring fan, band, band fan

    // The surface's waves move while the lamp is over a water volume: a clock of 30 Hz ticks that wraps.
    std::int32_t scroll_tick = 136;  // Q12 length of a 30 Hz tick
    std::int32_t scroll_period = 128;  // ticks after which the waves repeat

    // The water's surface: the map material the scene draws as the original surface (the area files give it no
    // picture), and the optional reflection under it (config key water_reflections). Colours 0..255.
    std::string surface_material = "DWAVE";
    double reflection_strength = 0.5;
    std::array<std::uint8_t, 3> reflection_tint{};
    double reflection_blur = 1.0;                      // in its texels
    double reflection_plane_offset = 0.0;              // metres added to the surface's own height
    std::int32_t reflection_lines = 240;               // rows of the mirrored picture
    OriginalSurface original;
};

// One water volume of a map: the illumination height and the box, Q4 metres.
struct WaterZone {
    bool enabled = false;
    std::int16_t illumination = 0;
    std::int16_t min_x = 0, max_x = 0, min_z = 0, max_z = 0;
};

// The flare's point in the picture, and the two angles that decide its look.
struct FlareView {
    Vec3 screen;  // x, y pixels (Q0), z the depth
    std::int32_t azimuth = 0;
    std::int32_t altitude = 0;
};

// How far the lamp's beam points at the camera: the probe point's depth change and the
// probe length, both Q8.
struct FacingProbe {
    std::int32_t delta_z = 0;
    std::int32_t step_len = 0;
};

// The octagon sheen of one frame: the hub's view frame (yaw and place) and the corners
// of its eight segments (four per segment, Q8 relative to the plate's centre).
struct SheenDraw {
    std::int32_t cos_yaw = 0;
    std::int32_t sin_yaw = 0;
    Vec3 place;  // Q8
    Vec3s hub;
    std::array<std::array<Vec3s, 4>, 8> corners{};
    int ring_slot = 0;
    int band_slot = 0;
    const std::array<std::array<Rgb, 4>, 4>* colors = nullptr;
};

class WaterHost {
public:
    virtual ~WaterHost() = default;

    virtual std::int32_t sin(std::int32_t angle) = 0;
    virtual std::int32_t cos(std::int32_t angle) = 0;
    virtual std::int32_t atan2(std::int32_t a, std::int32_t b) = 0;
    virtual std::int32_t delta_time() = 0;  // Q12 seconds of the frame
    virtual void screen_size(std::int32_t& width, std::int32_t& height) = 0;

    // The lamp's picture point and angles for a light at pos looking along rot.
    virtual FlareView flare_view(const Vec3& pos, const Vec3s& rot) = 0;
    virtual std::int32_t projection_distance() = 0;  // the geometry screen plane distance
    virtual FacingProbe facing_probe() = 0;
    virtual bool camera_chasing() = 0;
    // How much of an additive picture at view depth `depth` (Q8) the fog and darkness let through: 256 near, 0 where
    // the fog is complete. Only another lamp's flare asks: the player's own is always near the camera.
    virtual std::int32_t fog_keep(std::int32_t depth) {
        (void)depth;
        return 256;
    }

    // Projects a place given as the mirrored lamp (Q8 world offset); the depth word is
    // screen z / 4.
    virtual ScreenPoint project_mirror(const Vec3& place_q8) = 0;

    virtual void emit(const EffectPrim& prim) = 0;
    // The surface's picture is drawn for this tick of the wave clock (30 Hz ticks, wrapping).
    virtual void surface_tick(std::int32_t tick) = 0;
    virtual void sheen(const SheenDraw& sheen) = 0;
};

class WaterEffects {
public:
    explicit WaterEffects(WaterParams params) : params_(std::move(params)) {}

    const WaterParams& params() const { return params_; }

    // A new map: flare tracking and its level restart.
    void reset();
    // The flare and the surface reflection can each be switched off (a map without water
    // switches the flare off for its dark scenes).
    void set_flare_suppressed(bool suppressed) { flare_suppressed_ = suppressed; }
    void set_reflection_suppressed(bool suppressed) { reflection_suppressed_ = suppressed; }

    // Per frame, from the world environment: the flare strength the light state asks for,
    // the light's direction and place, and the map's water volumes (null-terminated by
    // `enabled == false`).
    void frame(WaterHost& host, std::int32_t light_strength, const Vec3s& rot, const Vec3& pos,
               const WaterZone* zones, std::size_t zone_count);

    // After the scene: draws the flare when the frame saw one.
    void end_frame(WaterHost& host);

    // The flare of another lamp (a light a character carries), drawn at once by the flashlight's rules: `key` names
    // the lamp, whose level ramps on its own from frame to frame, and `probe` is how far its beam points at the
    // camera. The flashlight's own flare state is not touched. Call it after the frame's end_frame.
    void lamp_flare(WaterHost& host, std::uint64_t key, std::int32_t light_strength, const Vec3s& rot, const Vec3& pos,
                    const FacingProbe& probe);
    // The level of the lamp `key` (0 when it has none), for the tests.
    std::int16_t lamp_level(std::uint64_t key) const;

    // The flare strength the curves give for a lamp at depth x1 and angle x2.
    std::int32_t flare_target(std::int32_t light_strength, std::int32_t x1, std::int32_t x2) const;
    // 0..4096 from the probe; 0 when facing away.
    static std::int32_t facing_factor(const FacingProbe& probe);
    // The volume holding (x, z) in Q4 metres, or null.
    static const WaterZone* find_zone(const WaterZone* zones, std::size_t count, std::int32_t x, std::int32_t z);

    // The original surface's picture at `tick` over the last one (`inout`): `sheet(u, v)` is the colour word of the
    // wave sheet's texel (u, v) in its page, 0 for a texel never drawn. The page word's blend mode joins the second
    // window to the first.
    template <typename Sheet>
    static void surface_picture(const OriginalSurface& o, std::int32_t tick, Sheet&& sheet, SurfacePicture& inout) {
        const std::int32_t first_row = (tick >> o.first_shift) & (kSurfacePictureSize - 1);
        const std::int32_t second_col = ((tick + o.second_lead) >> o.second_shift) & (kSurfacePictureSize - 1);
        const int blend = (o.sheet_page >> 5) & 3;
        for (int y = 0; y < kSurfacePictureSize; y++) {
            for (int x = 0; x < kSurfacePictureSize; x++) {
                std::uint16_t& out = inout[static_cast<std::size_t>(y * kSurfacePictureSize + x)];
                out = picture_texel(out, sheet(x, first_row + y), -1, x, y, o.dither);
                out = picture_texel(out, sheet(second_col + x, o.second_row + y), blend, x, y, o.dither);
            }
        }
    }
    // One texel drawn over `under`: `blend` -1 opaque, else the page's mode for an STP texel (0 average, 1 add,
    // 2 subtract, 3 add a quarter).
    static std::uint16_t picture_texel(std::uint16_t under, std::uint16_t texel, int blend, int x, int y, bool dither);

    // State, for the tests.
    struct State {
        bool flare_suppressed = false;
        bool reflection_suppressed = false;
        bool flare_seen = false;
        std::int16_t target = 0;
        std::int16_t level = 0;
        FlareView view;
        std::int32_t scroll_time = 0;
        std::int32_t scroll_count = 0;
    };
    State state() const {
        return State{flare_suppressed_, reflection_suppressed_, flare_seen_, target_, level_, view_,
                     scroll_time_, scroll_count_};
    }

private:
    void draw_flare(WaterHost& host, const FlareView& view, bool front, std::int32_t level,
                    std::int32_t keep = 256) const;
    void scroll(WaterHost& host);
    static std::int32_t glint_strength(WaterHost& host, std::int32_t angle);
    void glint(WaterHost& host, const Vec3& pos, std::int32_t angle, std::int32_t surface_y);
    void sheen(WaterHost& host, const Vec3s& rot, const Vec3& pos, std::int32_t surface_y);

    WaterParams params_;
    bool flare_suppressed_ = false;
    bool reflection_suppressed_ = false;
    bool flare_seen_ = false;
    std::int16_t target_ = 0;
    std::int16_t level_ = 0;
    FlareView view_;
    struct LampFlare {
        std::uint64_t key = 0;
        std::int16_t level = 0;
        bool seen = false;
    };
    std::vector<LampFlare> lamps_;
    std::int32_t scroll_time_ = 0;
    std::int32_t scroll_count_ = 0;
};

Result<WaterParams> parse_water_params(std::string_view json_text);
// gamedata/effects/water.json, or the last mod's copy.
Result<WaterParams> load_water_params(const std::filesystem::path& gamedata_dir,
                                      const std::filesystem::path& mods_dir, std::string* source);

}  // namespace sh::effects
