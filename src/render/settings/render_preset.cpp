// SPDX-License-Identifier: GPL-3.0-or-later
#include "render/settings/render_preset.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <string_view>

#include "render/gpu/render_state.h"

extern "C" {
#include "engine/log/sh_log.h"

}

namespace {

struct PresetValues
{
    int   nativeResolution;
    int   scaling;
    int   dithering;
    int   textureFilter;
    int   msaaSamples;
    int   flashlightMode;
    int   shadows;
    int   deband;
    int   softHighlights;
    int   postProcess;
    float postProcessIntensity;
    int   tonemap;
    int   usePgxp;
    int   softFog;
    int   smoothModels;
    int   foliageEdge;
    int   loadScreenTrail;
    float renderScale;
    int   shadowMapSize;
    int   shadowFilter;
    // The features of RENDER.md section 14; they need the native Vulkan renderer, which
    // ignores them elsewhere (the Options rows say why).
    int   hdrFrame;
    int   hdrTonemap;
    float bloom;
    int   upscaler;
    int   ambientOcclusion;
    int   mapLights;
    int   sunShadows;
    int   volumetricFog;
    int   godRays;
    int   particleShadows;
    int   extraLights;  // works on every renderer
    int   bulletDecals;  // render only: the holes never touch the game state
    int   waterReflections;  // the characters mirrored under the console's water surface
    int   rayTracing;  // the ultra_rtx presets alone: the master switch and every effect under it
};

constexpr std::array<std::string_view, RENDER_PRESET_COUNT> kNames = {
    "original", "enhanced", "high", "ultra", "ultra_rtx", "mobile", "custom",
};

// The presets that also turned the AI upscalings on, until those became settings of their own (model_upscaling; the
// texture upscaler is gone): a config.cfg that names one reads as the preset under it with model upscaling on.
struct RetiredName {
    std::string_view name;
    int preset;
};
constexpr std::array<RetiredName, 2> kRetiredNames = {{
    {"ultra_upscaled", RENDER_PRESET_ULTRA},
    {"ultra_rtx_upscaled", RENDER_PRESET_ULTRA_RTX},
}};

// Indexed by preset id; custom has no row. The values are config-key values,
// so the table reads the same as config.cfg (texture_filter 2 = trilinear,
// 5 = anisotropic 8x; flashlight_mode 1 = the PSX-calibrated per-pixel cone).
//
// tonemap stays 0 everywhere: the frame is RGBA8, so the operators in the
// post pass only see values already clipped to 1.0. Reinhard halves white and
// Filmic lifts 0.1 to 0.38, which erases the game's darkness. Highlights are
// rolled off where light actually exceeds white instead (soft_highlights).
//
// use_pgxp and smooth_models are what keep models from snapping
// to the PSX grid at PC resolutions (RENDER.md section 7.5), so every preset above
// original has them.
//
// ultra raises only quality: the flashlight stays the calibrated cone and the
// grain stays the high one, so fog, darkness and what the beam shows match high.
//
// Above enhanced each step adds the next most visible feature: high the HDR frame
// with the soft tonemapper (the shader's highlight roll-off as a frame operator,
// so the beam and the sun are not blown out) and a faint bloom, TAA, ambient
// occlusion and the map's lamps; ultra the sun's shadows, the volumetric fog with
// god rays, flake shadows, the extra lamps; ultra_rtx ray tracing.
// TAA and MSAA never meet: the native Vulkan backend has no multisampled targets,
// so MSAA serves GL and SDL3 GPU, TAA the native backend. Model upscaling is experimental
// and not to everyone's taste: no preset sets it, the player does (model_upscaling).
constexpr PresetValues kOriginal = {
    .nativeResolution = 0, .scaling = 2, .dithering = 1, .textureFilter = 0,
    .msaaSamples = 0, .flashlightMode = 0, .shadows = 0, .deband = 0,
    .softHighlights = 0, .postProcess = 0, .postProcessIntensity = 1.0f,
    .tonemap = 0, .usePgxp = 0, .softFog = 0,
    .smoothModels = 0, .foliageEdge = 0, .loadScreenTrail = 1,
    .renderScale = 1.0f, .shadowMapSize = 1024, .shadowFilter = 1};

constexpr PresetValues Enhanced()
{
    PresetValues v = kOriginal;
    v.nativeResolution = 0;
    v.scaling = 2;
    v.dithering = 0;
    v.textureFilter = 2;
    v.msaaSamples = 4;
    v.flashlightMode = 1;
    v.deband = 1;
    v.softHighlights = 1;
    v.usePgxp = 1;
    v.softFog = 1;
    v.smoothModels = 1;
    v.foliageEdge = 1;
    v.loadScreenTrail = 2;
    v.bulletDecals = 1;
    v.waterReflections = 1;
    return v;
}

constexpr PresetValues High()
{
    PresetValues v = Enhanced();
    v.textureFilter = 5;
    v.shadows = 1;
    v.postProcess = 5;
    v.postProcessIntensity = 0.35f;
    v.hdrFrame = 1;
    v.hdrTonemap = 1;
    v.bloom = 0.3f;
    v.upscaler = 1;
    v.ambientOcclusion = 1;
    v.mapLights = 1;
    return v;
}

// High at twice the window resolution (scaled down, Targets caps the size), 16x
// anisotropic, 8x MSAA, 4096 shadow map with the 5x5 filter.
constexpr PresetValues Ultra()
{
    PresetValues v = High();
    v.textureFilter = 6;
    v.msaaSamples = 8;
    v.foliageEdge = 2;
    v.renderScale = 2.0f;
    v.shadowMapSize = 4096;
    v.shadowFilter = 2;
    v.sunShadows = 1;
    v.volumetricFog = 1;
    v.godRays = 1;
    v.particleShadows = 1;
    v.extraLights = 1;
    return v;
}

constexpr PresetValues UltraRtx()
{
    PresetValues v = Ultra();
    v.rayTracing = 1;
    return v;
}

// A phone's GPU and battery: enhanced without MSAA (TAA is off too) at a render scale from the screen's height
// (RenderPreset_MobileRenderScale), the flashlight's shadow at a small map with the cheapest filter, the soft fog
// (one texture fetch), and none of the frame effects or the water's reflection pass. The render scale here is a placeholder: Apply writes the
// screen's.
constexpr PresetValues Mobile()
{
    PresetValues v = Enhanced();
    v.msaaSamples = 0;
    v.deband = 0;
    v.shadows = 1;
    v.shadowMapSize = 512;
    v.shadowFilter = 0;
    v.renderScale = 0.75f;
    v.waterReflections = 0;
    return v;
}

constexpr std::array<PresetValues, RENDER_PRESET_CUSTOM> kPresets = {
    kOriginal, Enhanced(), High(), Ultra(), UltraRtx(), Mobile(),
};

float g_mobile_scale = 0.75f;
int   g_screen_lines = 0;  // a phone's or tablet's screen height (its shorter side) in pixels; 0 on a desktop

// A phone's or tablet's presets are their own set, tuned for a phone's GPU (RENDER.md 7.2, the phone table):
//   mobile    half the screen's lines, the flashlight's shadow at a small map with the cheapest filter, no map lights;
//   original  the original look at the screen's own lines;
//   enhanced  (the middle one) the screen's own lines with every light and shadow at a low quality, a picture like a
//             desktop's ultra without its frame effects: the map's lamps, the extra lamps, the sun with its shadow map,
//             the flashlight's shadow (which a held light shares, 7.9) at a 512 map with the cheapest filter, which
//             also halves the sun's taps; no TAA, ambient occlusion, HDR frame, bloom or volumetric fog;
//   high      enhanced plus ambient occlusion (estimated at every second pixel, atmosphere_pass.cpp), the HDR frame
//             with the soft tonemapper and bloom, and the volumetric fog, still at the screen's own lines;
//   ultra     high plus TAA and god rays and the flashlight's map at 1024, at the screen's own lines.
// None has the flakes' shadows (particle_shadows) or film grain; RenderPreset_PlatformLimits takes anisotropic
// filtering, ray tracing and the AI upscaling away. ultra_rtx is not offered on a phone and reads as ultra there.
//
// Measured on a 2021 phone (Mali-G78, 2400x1080) in a bar lit by nine lamps, in millions of GPU cycles a frame:
// see RENDER.md 7.2. Ultra draws the screen's own lines as the other full presets do; a player whose phone cannot
// keep its frame lowers the Render Scale row.

// Mobile draws half the screen's lines (and columns) whatever the screen: 720 on a 1440-line phone.
constexpr float kMobileScreenShare = 0.5f;

// Trilinear is the most a phone filters: the anisotropic modes are taken by the shader itself (up to 16 taps, each a
// bilinear quad of palette lookups), which is most of what made high's scene twice mobile's per pixel there.
constexpr int kPhoneTextureFilterMax = 2;

// The render scale of a preset on a screen of `screen` lines.
float phone_scale(int preset, int screen)
{
    if (preset == RENDER_PRESET_MOBILE) return kMobileScreenShare;
    (void)screen;
    return 1.0f;
}

// The phone's variant of a preset (the table above).
void phone_variant(int preset, PresetValues& v)
{
    if (g_screen_lines <= 0 || preset == RENDER_PRESET_ORIGINAL) return;
    v.renderScale = phone_scale(preset, g_screen_lines);
    v.postProcess = 0;
    v.postProcessIntensity = 1.0f;
    v.textureFilter = std::min(v.textureFilter, kPhoneTextureFilterMax);
    v.particleShadows = 0;
    if (preset == RENDER_PRESET_MOBILE) return;
    v.shadows = 1;
    v.mapLights = 1;
    v.extraLights = 1;
    v.sunShadows = 1;
    v.shadowMapSize = 512;
    v.shadowFilter = 0;
    v.upscaler = 0;
    v.godRays = 0;
    if (preset == RENDER_PRESET_ENHANCED) {
        v.ambientOcclusion = 0;
        v.hdrFrame = 0;
        v.hdrTonemap = 0;
        v.bloom = 0.0f;
        v.volumetricFog = 0;
        return;
    }
    v.ambientOcclusion = 1;
    v.hdrFrame = 1;
    v.hdrTonemap = 1;
    v.bloom = 0.3f;
    v.volumetricFog = 1;
    if (preset == RENDER_PRESET_HIGH) return;
    v.upscaler = 1;
    v.godRays = 1;
    v.shadowMapSize = 1024;
}

std::string_view Trim(std::string_view s)
{
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
        s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.remove_suffix(1);
    return s;
}

bool EqualsNoCase(std::string_view a, std::string_view b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); i++)
    {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

int FromName(std::string_view name, int* upscaled = nullptr)
{
    if (upscaled)
        *upscaled = 0;
    for (size_t i = 0; i < kNames.size(); i++)
    {
        if (EqualsNoCase(name, kNames[i]))
            return static_cast<int>(i);
    }
    for (const RetiredName& r : kRetiredNames)
    {
        if (!EqualsNoCase(name, r.name))
            continue;
        if (upscaled)
            *upscaled = 1;
        return r.preset;
    }
    return -1;
}

} // namespace

extern "C" void RenderPreset_SetScreenHeight(int pixels)
{
    if (pixels <= 0) {
        g_screen_lines = 0;
        g_mobile_scale = 0.75f;
        return;
    }
    g_screen_lines = pixels;
    g_mobile_scale = phone_scale(RENDER_PRESET_MOBILE, pixels);
}

extern "C" float RenderPreset_MobileRenderScale(void)
{
    return g_mobile_scale;
}

extern "C" int RenderPreset_FromName(const char* name)
{
    return name ? FromName(Trim(name)) : -1;
}

extern "C" int RenderPreset_FromNameUpscaled(const char* name, int* upscaled)
{
    if (upscaled)
        *upscaled = 0;
    return name ? FromName(Trim(name), upscaled) : -1;
}

extern "C" const char* RenderPreset_Name(int preset)
{
    if (preset < 0 || preset >= RENDER_PRESET_COUNT)
        return "?";
    return kNames[static_cast<size_t>(preset)].data();
}

extern "C" int RenderPreset_Scan(FILE* f, int* named, int* upscaled)
{
    int  preset = RENDER_PRESET_DEFAULT;
    char line[256];

    if (named)
        *named = 0;
    if (upscaled)
        *upscaled = 0;
    if (!f)
        return preset;

    while (std::fgets(line, sizeof(line), f))
    {
        std::string_view s = Trim(line);
        if (s.empty() || s.front() == '#' || s.front() == ';')
            continue;

        const size_t eq = s.find('=');
        if (eq == std::string_view::npos || Trim(s.substr(0, eq)) != "graphics_preset")
            continue;

        if (named)
            *named = 1;
        const std::string_view value = Trim(s.substr(eq + 1));
        int                    retired = 0;
        const int              id    = FromName(value, &retired);
        if (upscaled)
            *upscaled = id >= 0 ? retired : 0;
        if (id < 0)
        {
            std::fprintf(stderr, "[CONFIG] graphics_preset '%.*s' is unknown; using %s\n",
                         static_cast<int>(value.size()), value.data(), RenderPreset_Name(RENDER_PRESET_DEFAULT));
            preset = RENDER_PRESET_DEFAULT;
        }
        else
        {
            preset = id;
        }
    }

    std::rewind(f);
    return preset;
}

extern "C" void RenderPreset_Apply(int preset, sh::config::Settings* cfg) {
    if (!cfg)
        return;

    cfg->graphicsPreset = (preset >= 0 && preset < RENDER_PRESET_COUNT) ? preset : RENDER_PRESET_DEFAULT;
    if (preset < 0 || preset >= RENDER_PRESET_CUSTOM)
        return;

    PresetValues v = kPresets[static_cast<size_t>(preset)];
    phone_variant(preset, v);

    cfg->nativeResolution     = v.nativeResolution;
    cfg->scaling              = v.scaling;
    cfg->dithering            = v.dithering;
    cfg->textureFilter        = v.textureFilter;
    cfg->msaaSamples          = v.msaaSamples;
    cfg->flashlightMode       = v.flashlightMode;
    cfg->shadows              = v.shadows;
    cfg->deband               = v.deband;
    cfg->softHighlights       = v.softHighlights;
    cfg->postProcess          = v.postProcess;
    cfg->postProcessIntensity = v.postProcessIntensity;
    cfg->tonemap              = v.tonemap;
    cfg->usePgxp              = v.usePgxp;
    cfg->softFog              = v.softFog;
    cfg->smoothModels         = v.smoothModels;
    cfg->foliageEdge          = v.foliageEdge;
    cfg->loadScreenTrail      = v.loadScreenTrail;
    cfg->renderScale          = v.renderScale;
    cfg->shadowMapSize        = v.shadowMapSize;
    cfg->shadowFilter         = v.shadowFilter;
    cfg->hdrFrame             = v.hdrFrame;
    cfg->hdrTonemap           = v.hdrTonemap;
    cfg->bloom                = v.bloom;
    cfg->upscaler             = v.upscaler;
    cfg->ambientOcclusion     = v.ambientOcclusion;
    cfg->mapLights            = v.mapLights;
    cfg->sunShadows           = v.sunShadows;
    cfg->volumetricFog        = v.volumetricFog;
    cfg->godRays              = v.godRays;
    cfg->particleShadows      = v.particleShadows;
    cfg->extraLights          = v.extraLights;
    cfg->bulletDecals         = v.bulletDecals;
    cfg->waterReflections     = v.waterReflections;
    cfg->rayTracing           = v.rayTracing;
    cfg->rtShadows            = v.rayTracing;
    cfg->rtReflections        = v.rayTracing;
    cfg->rtGi                 = v.rayTracing;
    cfg->rtLights             = v.rayTracing;
    if (preset == RENDER_PRESET_MOBILE)
        cfg->renderScale = g_mobile_scale;  // a desktop's mobile preset too
    RenderPreset_PlatformLimits(cfg);
}

extern "C" void RenderPreset_PlatformLimits(sh::config::Settings* cfg) {
#ifdef __ANDROID__
    // A phone or tablet has no model upscaling (its tessellation is too heavy there), no ray tracing (38 ms a frame
    // for the trace alone on an Adreno 750) and no anisotropic filtering (kPhoneTextureFilterMax). Every preset reads without them, so a saved ultra_rtx is ultra there.
    cfg->modelUpscaling = 0;
    cfg->rayTracing = 0;
    cfg->rtShadows = 0;
    cfg->rtReflections = 0;
    cfg->rtGi = 0;
    cfg->rtLights = 0;
    if (cfg->textureFilter > kPhoneTextureFilterMax) cfg->textureFilter = kPhoneTextureFilterMax;
    if (cfg->legacyDitherFilter > kPhoneTextureFilterMax + 1) cfg->legacyDitherFilter = kPhoneTextureFilterMax + 1;
#else
    (void)cfg;
#endif
}

extern "C" int RenderPreset_Matches(int preset, const sh::config::Settings* cfg) {
    if (!cfg || preset < 0 || preset >= RENDER_PRESET_CUSTOM)
        return 0;
    sh::config::Settings p = *cfg;
    RenderPreset_Apply(preset, &p);
    const sh::config::Settings& c = *cfg;
    return c.nativeResolution == p.nativeResolution && c.scaling == p.scaling && c.dithering == p.dithering &&
           c.textureFilter == p.textureFilter && c.msaaSamples == p.msaaSamples &&
           c.flashlightMode == p.flashlightMode && c.shadows == p.shadows && c.deband == p.deband &&
           c.softHighlights == p.softHighlights && c.postProcess == p.postProcess &&
           c.postProcessIntensity == p.postProcessIntensity && c.tonemap == p.tonemap && c.usePgxp == p.usePgxp &&
           c.softFog == p.softFog && c.smoothModels == p.smoothModels && c.foliageEdge == p.foliageEdge &&
           c.loadScreenTrail == p.loadScreenTrail && c.renderScale == p.renderScale &&
           c.shadowMapSize == p.shadowMapSize && c.shadowFilter == p.shadowFilter &&
           c.hdrFrame == p.hdrFrame && c.hdrTonemap == p.hdrTonemap && c.bloom == p.bloom && c.upscaler == p.upscaler &&
           c.ambientOcclusion == p.ambientOcclusion && c.mapLights == p.mapLights && c.sunShadows == p.sunShadows &&
           c.volumetricFog == p.volumetricFog && c.godRays == p.godRays && c.particleShadows == p.particleShadows &&
           c.extraLights == p.extraLights && c.bulletDecals == p.bulletDecals &&
           c.waterReflections == p.waterReflections && c.rayTracing == p.rayTracing && c.rtShadows == p.rtShadows &&
           c.rtReflections == p.rtReflections && c.rtGi == p.rtGi && c.rtLights == p.rtLights;
}

extern "C" void RenderSettings_Push(void)
{
    // Whatever config.cfg says.
    RenderPreset_PlatformLimits(&sh::config::settings());
    sh::render::picture().render_scale = sh::config::settings().renderScale;
    sh::render::graphics().deband = sh::config::settings().deband ? 1 : 0;
    sh::render::graphics().soft_highlights = sh::config::settings().softHighlights ? 1 : 0;
    sh::render::graphics().flashlight_shadows = sh::config::settings().shadows ? 1 : 0;
    sh::render::flashlight().shadow_map_size = sh::config::settings().shadowMapSize;
    sh::render::flashlight().shadow_filter = sh::config::settings().shadowFilter;
    sh::render::graphics().water_reflections = sh::config::settings().waterReflections ? 1 : 0;
    sh::render::graphics().water_glints = sh::config::settings().waterGlints;
    sh::render::graphics().water_pattern_size = sh::config::settings().waterPatternSize;
    sh::render::graphics().model_upscaling = sh::config::settings().modelUpscaling;
    sh::render::precise().smooth_models = sh::config::settings().smoothModels ? 1 : 0;
    sh::render::graphics().foliage_aa = sh::config::settings().foliageEdge;
    sh::render::graphics().load_screen_trail = sh::config::settings().loadScreenTrail;

    SH_LOG(
        "Graphics preset: %s (render scale %.2f, deband %d, soft highlights %d, shadows %d at %d, "
        "shadow filter %d, pgxp %d, smooth models %d; keys in config.cfg override the preset)",
        RenderPreset_Name(sh::config::settings().graphicsPreset), sh::render::picture().render_scale,
        sh::render::graphics().deband, sh::render::graphics().soft_highlights,
        sh::render::graphics().flashlight_shadows, sh::render::flashlight().shadow_map_size,
        sh::render::flashlight().shadow_filter, sh::config::settings().usePgxp ? 1 : 0,
        sh::render::precise().smooth_models);
}
