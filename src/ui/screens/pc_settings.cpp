// SPDX-License-Identifier: GPL-3.0-or-later
// The PC settings by config.cfg key (pc_settings.h).

#include "ui/screens/pc_settings.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "engine/config/pc_config.h"
#include "engine/game_state/game_state.h"
#include "engine/game_state/session.h"
#include "engine/log/sh_log.h"
#include "engine/platform/host_api.h"
#include "engine/platform/window.h"
#include "engine/screens/screens_view.h"
#include "media/fmv/movie_player.h"
#include "render/gpu/atmosphere_pass.h"
#include "render/gpu/render_state.h"


namespace sh::ui::pc_settings {
namespace {

// How a setting applies besides its stored value and live copy.
enum class Apply { None, Window, Vsync, Filter, Flashlight, FpsHead };

struct IntSetting {
    const char* key;
    int* field;
    int* live;
    bool prefer_live;  // the live copy is the truth (hotkeys and the console change it)
    Apply apply;
    int axis = 0;  // FpsHead: x, y, z
};

struct FloatSetting {
    const char* key;
    float* field;
    float* live;
};

const IntSetting kInts[] = {
    {"fullscreen", &sh::config::settings().fullscreen, nullptr, false, Apply::Window},
    {"vsync", &sh::config::settings().vsync, nullptr, false, Apply::Vsync},
    {"texture_filter", &sh::config::settings().legacyDitherFilter, nullptr, false, Apply::Filter},
    {"use_pgxp", &sh::config::settings().usePgxp, &sh::render::precise().enabled, true, Apply::None},
    // The scene target is rebuilt with the new sample count on the next frame.
    {"msaa", &sh::config::settings().msaaSamples, &sh::render::graphics().msaa_samples, false, Apply::None},
    {"post_process", &sh::config::settings().postProcess, &sh::render::graphics().post_process, true, Apply::None},
    {"tonemap", &sh::config::settings().tonemap, &sh::render::graphics().tonemap, true, Apply::None},
    {"flashlight_mode", &sh::config::settings().flashlightMode, nullptr, false, Apply::Flashlight},
    {"culling", &sh::config::settings().culling, nullptr, false, Apply::None},
    {"fps_cap", &sh::config::settings().fpsCap, nullptr, false, Apply::None},
    {"weather_sim_hz", &sh::config::settings().weatherSimHz, nullptr, false, Apply::None},
    {"control_2d", &sh::config::settings().control2d, nullptr, false, Apply::None},
    {"invert_mouse_y", &sh::config::settings().invertMouseY, nullptr, false, Apply::None},
    {"invert_controller_y", &sh::config::settings().invertControllerY, nullptr, false, Apply::None},
    {"bullet_decals", &sh::config::settings().bulletDecals, nullptr, false, Apply::None},
    {"surface_relief", &sh::config::settings().surfaceRelief, &sh::render::graphics().surface_relief, false,
     Apply::None},
    {"ground_relief", &sh::config::settings().groundRelief, &sh::render::graphics().ground_relief, false, Apply::None},
    {"extra_lights", &sh::config::settings().extraLights, &sh::render::graphics().extra_lights, false, Apply::None},
    {"ambient_occlusion", &sh::config::settings().ambientOcclusion, &sh::render::atmosphere().ambient_occlusion, false,
     Apply::None},
    {"volumetric_fog", &sh::config::settings().volumetricFog, &sh::render::atmosphere().volumetric_fog, false,
     Apply::None},
    {"map_lights", &sh::config::settings().mapLights, &sh::render::atmosphere().map_lights, false, Apply::None},
    {"sun_shadows", &sh::config::settings().sunShadows, &sh::render::atmosphere().sun_shadows, false, Apply::None},
    {"god_rays", &sh::config::settings().godRays, &sh::render::atmosphere().god_rays, false, Apply::None},
    {"particle_shadows", &sh::config::settings().particleShadows, &sh::render::atmosphere().particle_shadows, false,
     Apply::None},
    {"aim_assist", &sh::config::settings().aimAssist, nullptr, false, Apply::None},
    {"tps_ots_aim", &sh::config::settings().tpsOtsAim, nullptr, false, Apply::None},
    {"modding_tools", &sh::config::settings().moddingTools, nullptr, false, Apply::None},
    {"check_updates", &sh::config::settings().checkUpdates, nullptr, false, Apply::None},
    {"show_multiplayer", &sh::config::settings().showMultiplayer, nullptr, false, Apply::None},
    {"tps_camera_collision", &sh::config::settings().tpsCameraCollision, nullptr, false, Apply::None},
    {"low_health_glow", &sh::config::settings().lowHealthGlow, nullptr, false, Apply::None},
    {"crosshair", &sh::config::settings().crosshair, nullptr, false, Apply::None},
    {"shadow_resolution", &sh::config::settings().shadowMapSize, &sh::render::flashlight().shadow_map_size, false,
     Apply::None},
    {"shadow_filter", &sh::config::settings().shadowFilter, &sh::render::flashlight().shadow_filter, false,
     Apply::None},
    {"tps_rest_x", &sh::config::settings().tpsRestX, nullptr, false, Apply::None},
    {"tps_rest_y", &sh::config::settings().tpsRestY, nullptr, false, Apply::None},
    {"tps_aim_x", &sh::config::settings().tpsAimX, nullptr, false, Apply::None},
    {"tps_aim_y", &sh::config::settings().tpsAimY, nullptr, false, Apply::None},
    // The camera's live eye offset follows the stored one.
    {"fps_head_x", &sh::config::settings().fpsHeadX, nullptr, false, Apply::FpsHead, 0},
    {"fps_head_y", &sh::config::settings().fpsHeadY, nullptr, false, Apply::FpsHead, 1},
    {"fps_head_z", &sh::config::settings().fpsHeadZ, nullptr, false, Apply::FpsHead, 2},
    {"dream_blur", &sh::config::settings().dreamBlur, &sh::render::graphics().dream_feedback, false, Apply::None},
    {"disable_dpad_movement", &sh::config::settings().disableDpadMovement, nullptr, false, Apply::None},
    {"crosshair_style", &sh::config::settings().crosshairStyle, nullptr, false, Apply::None},
    {"cutscene_line_gap_ms", &sh::config::settings().cutsceneLineGapMs, nullptr, false, Apply::None},
    {"crosshair_hide_melee", &sh::config::settings().crosshairHideMelee, nullptr, false, Apply::None},
    {"auto_reload", &sh::config::settings().autoReload, nullptr, false, Apply::None},
    {"aim_resume_after_inventory", &sh::config::settings().aimResumeAfterInventory, nullptr, false, Apply::None},
    {"audio_output", &sh::config::settings().audioOutput, nullptr, false, Apply::None},
    {"display_aspect", &sh::config::settings().aspectRaw, &sh::render::picture().aspect_raw, false, Apply::None},
    // The present pass reads the mode every frame, so it applies live.
    {"widescreen_mode", &sh::config::settings().widescreenMode, &sh::render::picture().widescreen_mode, false,
     Apply::None},
};

const FloatSetting kFloats[] = {
    {"flashlight_intensity", &sh::config::settings().flashlightIntensity, &sh::render::flashlight().intensity},
    {"flashlight_size", &sh::config::settings().flashlightSize, &sh::render::flashlight().size},
    {"flashlight_intensity_fps", &sh::config::settings().flashlightIntensityFps,
     &sh::render::flashlight().intensity_fps},
    {"flashlight_size_fps", &sh::config::settings().flashlightSizeFps, &sh::render::flashlight().size_fps},
    {"fog_strength", &sh::config::settings().fogStrength, &sh::render::fog().strength},
    {"ao_strength", &sh::config::settings().aoStrength, &sh::render::atmosphere().ao_strength},
    {"fog_scatter", &sh::config::settings().fogScatter, &sh::render::atmosphere().fog_scatter},
    {"fog_anisotropy", &sh::config::settings().fogAnisotropy, &sh::render::atmosphere().fog_anisotropy},
    // The renderer resizes the scene target when the live copy changes.
    {"render_scale", &sh::config::settings().renderScale, &sh::render::picture().render_scale},
    {"fmv_volume", &sh::config::settings().fmvVolume, &sh::fmv::movie_sound().volume},
    {"mouse_sensitivity", &sh::config::settings().mouseSensitivity, nullptr},
    {"controller_sensitivity", &sh::config::settings().controllerSensitivity, nullptr},
    {"fps_fov", &sh::config::settings().fpsFov, nullptr},
    {"tps_fov", &sh::config::settings().tpsFov, nullptr},
    {"tps_aim_zoom_amount", &sh::config::settings().tpsAimZoom, nullptr},
    {"tps_rest_zoom_amount", &sh::config::settings().tpsRestZoom, nullptr},
    {"crosshair_size", &sh::config::settings().crosshairSize, nullptr},
    {"text_size", &sh::config::settings().textSize, nullptr},
    {"crt_aspect_trim", &sh::config::settings().crtAspectTrim, &sh::render::picture().crt_aspect_trim},
    {"world_hscale", &sh::config::settings().worldHScale, &sh::render::picture().world_h_scale},
    {"world_vscale", &sh::config::settings().worldVScale, &sh::render::picture().world_v_scale},
    {"pixel_aspect", &sh::config::settings().pixelAspect, &sh::render::picture().pixel_aspect},
    {"world_vshift", &sh::config::settings().worldVShift, &sh::render::picture().world_v_shift},
    {"cutscene_vshift", &sh::config::settings().cutsceneVShift, &sh::render::picture().cutscene_v_shift},
    {"fps_melee_swing", &sh::config::settings().fpsMeleeSwing, nullptr},
    {"dream_blur_strength", &sh::config::settings().dreamBlurStrength, &sh::render::feedback_control().damp_blend},
};

// The speaker layouts as config.cfg spells them.
const char* const kSpeakerIds[] = {"auto", "stereo", "quad", "51", "71", "hrtf"};

// The game's stereo output mode (its sound command).
constexpr int kSoundStereo = 2;
constexpr int kVolumeMax = 128;

// display_aspect = crt shows the picture at 4:3 times the trim, so one framebuffer pixel is this much wider than
// tall at trim 1.0: the bridge between the two control types.
constexpr float kCrtShape = (4.0f / 3.0f) / (320.0f / 224.0f);

const IntSetting* int_setting(const std::string& key)
{
    for (const IntSetting& s : kInts) {
        if (key == s.key) return &s;
    }
    return nullptr;
}

const FloatSetting* float_setting(const std::string& key)
{
    for (const FloatSetting& s : kFloats) {
        if (key == s.key) return &s;
    }
    return nullptr;
}

void warn(const std::string& key)
{
    static bool warned = false;
    if (!warned) {
        warned = true;
        SH_WARN("[MENU] settings.json: unknown setting \"%s\"", key.c_str());
    }
}

void save_int(const char* key, int value)
{
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%d", value);
    sh::config::save_value(key, buf);
}

// Texture Filtering cycles one combined value over the two keys config.cfg stores (dithering and texture_filter);
// the renderer takes the filter mode and the tap count apart.
void apply_filter(int combined)
{
    const int dither = combined == 1 ? 1 : 0;
    const int filter = combined >= 2 && combined <= 7 ? combined - 1 : 0;
    sh::config::settings().dithering = dither;
    sh::config::settings().textureFilter = filter;
    sh::render::graphics().dither = dither;
    sh::render::graphics().texture_filter = filter >= 3 ? 3 : filter;
    if (filter >= 3) sh::render::graphics().aniso_level = 2 << (filter - 3);
    sh::render::graphics().bilinear_filtering = sh::render::graphics().texture_filter > 0;
    save_int("dithering", dither);
    save_int("texture_filter", filter);
}

// Switching the control type must not move the picture: the current shape carries over into the knob the new
// type owns (simple: crt shape x trim; advanced: hfov x vfov / par).
void switch_control_type(int raw)
{
    const float vf = sh::config::settings().worldVScale > 0.0f ? sh::config::settings().worldVScale : 1.0f;
    const float par = sh::config::settings().pixelAspect > 0.0f ? sh::config::settings().pixelAspect : 1.0f;
    char buf[24];
    if (!sh::config::settings().aspectRaw) {
        float hf = (kCrtShape * sh::config::settings().crtAspectTrim) * par / vf;
        if (hf < 0.25f) hf = 0.25f;
        if (hf > 2.00f) hf = 2.00f;
        sh::config::settings().worldHScale = hf;
        sh::render::picture().world_h_scale = hf;
        std::snprintf(buf, sizeof(buf), "%.3f", hf);
        sh::config::save_value("world_hscale", buf);
    } else {
        float tr = (sh::config::settings().worldHScale * vf / par) / kCrtShape;
        if (tr < 0.50f) tr = 0.50f;
        if (tr > 1.50f) tr = 1.50f;
        sh::config::settings().crtAspectTrim = tr;
        sh::render::picture().crt_aspect_trim = tr;
        std::snprintf(buf, sizeof(buf), "%.3f", tr);
        sh::config::save_value("crt_aspect_trim", buf);
    }
    sh::config::settings().aspectRaw = raw;
    sh::render::picture().aspect_raw = sh::config::settings().aspectRaw;
    sh::config::save_value("display_aspect", sh::config::settings().aspectRaw ? "raw" : "crt");
    SH_LOG_INFO(
        RENDER, "picture shape set the %s way: trim %.3f, width scale %.3f, height scale %.2f, pixel aspect %.3f",
        sh::config::settings().aspectRaw ? "advanced" : "simple", sh::config::settings().crtAspectTrim,
        sh::config::settings().worldHScale, sh::config::settings().worldVScale, sh::config::settings().pixelAspect);
}

sh::game::Settings& game_settings() { return sh::game::session().game.settings; }

}  // namespace

std::int32_t get_int(const std::string& key)
{
    if (key == "music_volume") return game_settings().music_volume;
    if (key == "effects_volume") return game_settings().sfx_volume;
    if (key == "aspect_control_type") return sh::config::settings().aspectRaw;
    const IntSetting* s = int_setting(key);
    if (s == nullptr) {
        warn(key);
        return 0;
    }
    return (s->prefer_live && s->live != nullptr) ? *s->live : *s->field;
}

void set_int(const std::string& key, std::int32_t value, bool save)
{
    sh::game::Settings& g = game_settings();
    if (key == "music_volume" || key == "effects_volume") {
        (key == "music_volume" ? g.music_volume : g.sfx_volume) = static_cast<std::uint8_t>(value);
        sh::screens::set_sound_volumes(kVolumeMax, g.music_volume, g.sfx_volume);
        return;
    }
    if (key == "aspect_control_type") {
        switch_control_type(value);
        return;
    }
    const IntSetting* s = int_setting(key);
    if (s == nullptr) {
        warn(key);
        return;
    }
    *s->field = value;
    if (key == "audio_output") {
        // The layout is the PC's output; the game's own mix stays stereo so surround layouts keep their image.
        sh::config::save_value("audio_output", kSpeakerIds[value]);
        g.mono = 0;
        sh::game_state::sound_command(kSoundStereo);
        return;
    }
    if (key == "display_aspect") {
        *s->live = value;
        sh::config::save_value("display_aspect", value ? "raw" : "crt");
        return;
    }
    if (s->apply != Apply::Filter && save) save_int(s->key, value);
    if (s->live != nullptr) *s->live = value;
    switch (s->apply) {
        case Apply::Window:
            sh::platform::apply_window_mode(sh::config::settings().windowWidth, sh::config::settings().windowHeight,
                                            sh::platform::window_mode_from_config(sh::config::settings().fullscreen));
            break;
        case Apply::Vsync:
            sh::platform::set_vsync(sh::config::settings().vsync != 0);
            break;
        case Apply::Filter: apply_filter(value); break;
        case Apply::Flashlight:
            ShFlashlight_ApplyMode(value, 1);
            break;
        case Apply::FpsHead: sh::screens::set_fps_head_axis(s->axis, value); break;
        case Apply::None: break;
    }
}

float get_float(const std::string& key)
{
    const FloatSetting* s = float_setting(key);
    if (s == nullptr) {
        warn(key);
        return 0.0f;
    }
    return *s->field;
}

void set_float(const std::string& key, float value, const std::string* text)
{
    const FloatSetting* s = float_setting(key);
    if (s == nullptr) {
        warn(key);
        return;
    }
    *s->field = value;
    if (s->live != nullptr) *s->live = value;
    if (text != nullptr) sh::config::save_value(s->key, text->c_str());
}

// Defaults sit at the same place in the defaults block as the setting in the config.
std::int32_t default_int(const std::string& key)
{
    const IntSetting* s = int_setting(key);
    if (s == nullptr) {
        warn(key);
        return 0;
    }
    const sh::config::Settings* d = sh::config::defaults();
    return *reinterpret_cast<const int*>(
        reinterpret_cast<const char*>(d) +
        (reinterpret_cast<const char*>(s->field) - reinterpret_cast<const char*>(&sh::config::settings())));
}

float default_float(const std::string& key)
{
    const FloatSetting* s = float_setting(key);
    if (s == nullptr) {
        warn(key);
        return 0.0f;
    }
    const sh::config::Settings* d = sh::config::defaults();
    return *reinterpret_cast<const float*>(
        reinterpret_cast<const char*>(d) +
        (reinterpret_cast<const char*>(s->field) - reinterpret_cast<const char*>(&sh::config::settings())));
}

bool known(const std::string& key, double& value)
{
    if (key == "music_volume" || key == "effects_volume" || key == "aspect_control_type" ||
        int_setting(key) != nullptr) {
        value = get_int(key);
        return true;
    }
    if (float_setting(key) != nullptr) {
        value = get_float(key);
        return true;
    }
    return false;
}

void window_size(std::int32_t& width, std::int32_t& height)
{
    width = sh::config::settings().windowWidth;
    height = sh::config::settings().windowHeight;
}

void set_window_size(std::int32_t width, std::int32_t height)
{
    sh::config::settings().windowWidth = width;
    sh::config::settings().windowHeight = height;
    save_int("width", width);
    save_int("height", height);
    sh::platform::apply_window_mode(sh::config::settings().windowWidth, sh::config::settings().windowHeight,
                                    sh::platform::window_mode_from_config(sh::config::settings().fullscreen));
}

std::string start_map() { return sh::config::settings().mapName; }

void set_start_map(const std::string& name)
{
    std::strncpy(sh::config::settings().mapName, name.c_str(), sizeof(sh::config::settings().mapName) - 1);
    sh::config::settings().mapName[sizeof(sh::config::settings().mapName) - 1] = '\0';
    sh::config::save_map_name(name.c_str());
}

// A screenshot is only useful when the view settings behind it are known.
void log_view_change(const std::string& key, const std::string& text)
{
    SH_LOG_INFO(
        RENDER, "%s now %s; picture %s, trim %.2f, width scale %.2f, height scale %.2f, shift %+d, pixel aspect %.3f",
        key.c_str(), text.c_str(), sh::config::settings().aspectRaw ? "raw" : "crt",
        sh::config::settings().crtAspectTrim, sh::config::settings().worldHScale, sh::config::settings().worldVScale,
        (int)sh::config::settings().worldVShift, sh::config::settings().pixelAspect);
}

}  // namespace sh::ui::pc_settings
