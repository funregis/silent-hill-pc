/* SPDX-License-Identifier: GPL-3.0-or-later */
// The settings of config.cfg as the running game reads them (sh::config::settings()), and the functions that load the
// file and write single lines back into it. The keys, their defaults and ranges are the table in
// engine/config/config_keys.h.
#pragma once

#include "render/gpu/render_state.h"

namespace sh::config {

// The version stamped into config.cfg as config_version. A file below it gets the migration steps of
// sh::config::load: a default that changed is moved to its new value only where the file still holds the old one.
//   1: world_vscale 1.0 -> 1.08          2: crt_aspect_trim 0.98 -> 1.06    3: menu_fps_unlock 1 -> 0
//   4, 5: no step                        6: pad_reload / pad_quick_turn filled where unbound
//   7: Space / Escape / Tab / M binds    8: keyboard binds become action_* lines
//   9: fps_cap 30 -> 60                  10: texture_upscale 8 and 16 -> 4
//   11: msg_voice_tail_ms 1000 -> 500    12: pad_quick_turn leftshoulder -> leftshoulder+rightshoulder (classic)
//   13: control_style ots -> tps; crosshair, crosshair_fps_aim_only, crosshair_hide_melee 0 -> 1
inline constexpr int kConfigVersion = 13;

// Bytes of one bind slot: a name, or two joined by '+' ("leftshoulder+rightshoulder").
inline constexpr int kBindSlotLength = 32;
using BindSlot = char[kBindSlotLength];

}  // namespace sh::config

// One control scheme. A keyboard slot holds an SDL scancode name or "MouseN", a controller slot an SDL gamepad
// button name, or two of them joined by '+' for a combination (input/bind/pad_chord.h); "NONE" or "" is unbound. The
// *2 slots are the second binding of the same button.
struct ControlScheme {
    sh::config::BindSlot keyUp, keyDown, keyLeft, keyRight;
    sh::config::BindSlot keyCross, keyCircle, keyTriangle, keySquare;
    sh::config::BindSlot keyL1, keyR1, keyL2, keyR2, keyL3, keyR3;
    sh::config::BindSlot keyStart, keySelect;
    sh::config::BindSlot keyUp2, keyDown2, keyLeft2, keyRight2;
    sh::config::BindSlot keyCross2, keyCircle2, keyTriangle2, keySquare2;
    sh::config::BindSlot keyL12, keyR12, keyL22, keyR22, keyL32, keyR32;
    sh::config::BindSlot keyStart2, keySelect2;
    sh::config::BindSlot padCross, padCircle, padTriangle, padSquare;
    sh::config::BindSlot padL1, padR1, padL2, padR2, padL3, padR3;
    sh::config::BindSlot padStart, padSelect;
    sh::config::BindSlot padCross2, padCircle2, padTriangle2, padSquare2;
    sh::config::BindSlot padL12, padR12, padL22, padR22, padL32, padR32;
    sh::config::BindSlot padStart2, padSelect2;
    sh::config::BindSlot keyChangeCam, padChangeCam;
    sh::config::BindSlot keyReload, padReload;
    sh::config::BindSlot keyCycleWeapons, padCycleWeapons;
    sh::config::BindSlot keyQuickHeal, padQuickHeal;
    sh::config::BindSlot keyReload2;
    sh::config::BindSlot keyQuickTurn, padQuickTurn;
    sh::config::BindSlot keyRearLook, padRearLook;
    sh::config::BindSlot keyFlashlight, padFlashlight;
};

// Each field is described by its key in config_keys.h. The order of the fields is the layout other code and the
// render presets (render_preset.h) rely on.
namespace sh::config {

struct Settings {
    int windowWidth;
    int windowHeight;
    int fullscreen;
    int confineCursor;
    int processPriority;  // platform/process_stats.h set_process_priority
    int culling;
    int drawDistancePct;
    int preloadChunks;
    int vsync;
    int refreshRate;
    int fpsCap;
    int weatherSimHz;
    int cutsceneLineGapMs;
    int msgVoiceTailMs;
    int msgVoiceLeadMs;
    int skipIntros;  // 2 also starts a new game; the command line sets it too
    int showConsole;
    int legacyDitherFilter;  // dithering and texture_filter as one 8-way value: the options row cycles it
    int dithering;
    int textureFilter;
    int textureUpscale;  // 0 off, 2, 4, 8, 16: AI upscaled imported textures (tools/sh-upscale)
    int scaling;
    int nativeResolution;
    int widescreenMode;
    int menuPillarbox;
    int residentTextures;
    int attractDemos;
    int menuFpsUnlock;
    int lowHealthGlow;
    int bulletDecals;
    int gamepadIcons;
    int wholeMapExteriors;
    int usePgxp;
    int polySizeCull;
    int msaaSamples;
    char renderer[16];  // checked at startup: an unknown name becomes "gl"
    int vulkanValidation;  // renderer = vulkan: VK_LAYER_KHRONOS_validation when the system has it
    int shaderPrewarm;     // renderer = vulkan: the manifest's pipelines are built at start (RENDER.md 2.2d)
    int softwareGl;        // sh::gpu::SoftwareGl: 0 auto, 1 force, 2 off
    int rayTracing;        // renderer = vulkan: the scene's acceleration structures (RENDER.md section 11)
    int rtShadows;         // ray_tracing: the flashlight's shadows by rays, denoised (RENDER.md section 11)
    int rtReflections;     // ray_tracing: reflections of reflective materials, fog per ray (RENDER.md section 11)
    int rtGi;              // ray_tracing: one bounce of the flashlight, darkness kept (RENDER.md section 11)
    int rtLights;          // ray_tracing: the map's lights and sun, GGX specular (RENDER.md section 10)
    int surfaceRelief;     // the lights see the relief drawn in the map's pictures (RENDER.md section 10)
    int groundRelief;      // renderer = vulkan: the map's floors tessellated by their pictures (RENDER.md 7.17)
    int extraLights;       // lights.json lamps marked "extra", every renderer (RENDER.md 7.16)
    int textureCacheMb;    // map textures kept in memory past the last 2 maps, 0 = none (RENDER.md 6.6)
    int textureCacheMaps;  // a cached texture not drawn in this many maps goes
    int postProcess;
    int fxaa;
    int wideEdgeFix;
    int tonemap;
    int graphicsPreset;
    float renderScale;
    int deband;
    int softHighlights;
    int shadows;
    int flashlightMode;
    int perPixelFlashlight;  // follows flashlightMode (ShFlashlight_ApplyMode)
    int flashlightShadows;   // follows flashlightMode (ShFlashlight_ApplyMode)
    float fogStrength;
    int softFog;
    int ambientOcclusion;
    float aoStrength;
    int volumetricFog;
    float fogScatter;
    float fogAnisotropy;
    int mapLights;        // renderer = vulkan: the map's lights and sun without ray tracing (RENDER.md 7.14)
    int sunShadows;       // with mapLights: the sun's shadow map
    int godRays;          // with volumetricFog: the sun scatters in the fog through its shadow map
    int particleShadows;  // falling snow and ash shade the sun and the flashlight
    int upscaler;  // renderer = vulkan: TAA, TAAU, spatial upscale, DLSS, FSR (render/post/temporal.h)
    int upscaleQuality;
    float upscaleSharpness;
    int temporalDebug;
    int presentMode;  // renderer = vulkan: frame pacing
    int framesInFlight;
    int presentWait;
    int loadScreenTrail;
    int foliageEdge;
    int smoothModels;
    float flashlightIntensity;
    float flashlightSize;
    float flashlightIntensityFps;
    float flashlightSizeFps;
    float postProcessIntensity;
    float grainSize;      // film grain cells, in pixels of a 1080-line picture (scaled to the frame's height)
    float grainStrength;  // film grain amplitude, 1 = the filter's own
    float tonemapIntensity;
    int hdrFrame;  // renderer = vulkan: RGBA16F scene target (render/post/hdr.h)
    int hdrTonemap;
    float bloom;
    float bloomThreshold;
    int hdrOutput;  // HDR10 swapchain where the display offers it
    float hdrPaperWhite;
    float hdrPeak;
    float brightness;
    float contrast;
    int imageAdjustScope;
    float saturation;
    float xaVolume;
    float fmvVolume;
    int fmvOriginalVolume;
    int enableDebugLog;
    int cdFastLoad;
    int cdConsolePace;
    int allowDebugControls;
    int consoleEnabled;
    int debugOptions;
    char consoleFont[260];
    int consoleScale;
    int controllerMovement;
    int movementOriginal;
    int controlStyle;
    int invertMouseY;
    int invertControllerY;
    int tpsCameraCollision;
    int moddingTools;
    int showMultiplayer;  // the title shows MULTIPLAYER (Options > Interface)
    int checkUpdates;  // ask GitHub for a newer release when the title first shows (engine/update)
    // Multiplayer (features/coop, docs/coop/): nothing of it runs until a session is hosted or joined.
    char coopPlayerName[40];
    char coopMasterUrl[256];  // empty: the build's default; "off": none (features/coop master_url())
    char coopStunServer[256];  // empty: the public default (stun.cloudflare.com:3478); off: none
    char coopRoomName[136];    // the name the host last gave a room (Create offers it again)
    char coopPlayerId[40];     // this game's random id in sessions, made at the first one (a host's ban holds it)
    int coopPort;
    int coopRelayOnly;
    int coopDebugDelayMs;
    int coopDebugJitterMs;
    int coopDebugLossPercent;
    int coopVoice;              // the microphone in a session: 0 off, 1 voice activation, 2 push to talk
    char coopVoiceDevice[128];  // the recording device by its name; empty: the system's default
    int coopVoiceThreshold;     // voice activation: the level in dB of full scale that opens the microphone
    int tpsOtsAim;
    int tpsCameraSmoothing;
    int tpsLookSmoothing;
    int tpsCameraRecenter;
    float tpsRecenterDelay;
    int crosshair;
    int crosshairStyle;
    float crosshairSize;
    float textSize;
    int aimAssist;
    int mouseCursor;
    int altButtonSprint;
    int immersiveFpsHeadTracking;
    int control2d;
    int control2dSnap;
    int disableDpadMovement;
    int menuFilter;
    int shadowMapSize;
    int waterReflections;  // 1: the characters mirrored under the water's surface
    int waterGlints;       // -1..2 steps of the water's dashes from water.json's hole_bias (2: the console's)
    int waterPatternSize;  // -5..5 steps of the water picture's size from water.json's texel_scale
    int modelUpscaling;  // 0 off, 1 tessellation, 2 mesh shaders (renderer = vulkan only)
    int shadowFilter;
    int fpsDisplay;
    int fpsProfiler;
    int perfRecord;     // perf_record: a performance recording from the start
    int configVersion;  // 0 = a file from before the versions
    int audioOutput;
    float fpsFov;
    float tpsFov;
    float tpsAimZoom;
    float tpsRestZoom;
    // Camera offsets in Q12 view units; Y is stored with the console's downward axis.
    int tpsRestX;
    int tpsRestY;
    int tpsAimX;
    int tpsAimY;
    // The first-person eye in Harry's body frame, Q12: right, up (negative), forward.
    int fpsHeadX;
    int fpsHeadY;
    int fpsHeadZ;
    float fpsMeleeSwing;
    int aspectRaw;
    float crtAspectTrim;
    float worldHScale;
    float worldVScale;
    float pixelAspect;
    float worldVShift;
    float cutsceneVShift;
    float mouseSensitivity;
    float controllerSensitivity;
    // classic is the original camera; altcam is every alternate camera, its keys end in "_altcam".
    ControlScheme classic;
    ControlScheme altcam;
    sh::config::BindSlot keyQuickSave, keyQuickLoad;
    sh::config::BindSlot padQuickSave, padQuickLoad;
    sh::config::BindSlot keyDebugMenu;
    sh::config::BindSlot padDebugMenu;
    sh::config::BindSlot keySwapShoulder;
    sh::config::BindSlot padSwapShoulder;
    sh::config::BindSlot keyConsole;
    sh::config::BindSlot keyExitGame;
    // A multiplayer session's chat line, push to talk and the microphone on/off (features/coop/coop_chat.cpp,
    // coop_voice.cpp).
    sh::config::BindSlot keyCoopChat, padCoopChat;
    sh::config::BindSlot keyCoopTalk, padCoopTalk;
    sh::config::BindSlot keyCoopMute, padCoopMute;
    char languageCode[16];
    int menuStyle;
    char savegameDir[512];
    char mapName[64];
    int dreamBlur;
    int brightnessLevelBias;
    float dreamBlurStrength;
    float loadScreenMin;
    int crosshairFpsAimOnly;
    int crosshairHideMelee;
    int autoReload;
    int pauseMenu;
    int pauseMenuOnBack;
    int saveAnywhere;
    int quickSaveInstant;
    int persistentRemains;
    int drawnMap;
    int forceHoldAim;
    int bulletFatHitbox;
    int forceEnemySpawn;
    int smartEnemies;  // GAMEPLAY CHANGE: pack awareness and at least 5 live enemies (enemy_pack.h)
    int fixNurseGrabDrain;
    int meleeOncePerSwing;
    int aimResumeAfterInventory;
    int slopeFix;
    int stickRadius;
    int nearPickupDraw;
    int scriptRawApi;
    int worldObjectsShadow;
    int quickSetup;  // 1: the quick setup is shown at the next start
    // The touch screen's controls (input/touch/touch_controls.h).
    int touchControls;      // 0 auto (on a touch device), 1 on (also on a desktop, the mouse as a finger), 2 off
    int touchActionButton;  // 0 only when there is something to act on, 1 always
    int touchAimToggle;     // 1: a tap raises the weapon and the next lowers it
    int touchStickRun;      // 1: the stick pushed to its rim runs
    int touchMovement;      // 0 the floating stick, 1 the d-pad with its run toggle
    int touchDpadDirections;  // the d-pad's directions: 8 (four arrows and four diagonals) or 4 (four arrows)
    float touchOpacity;
    float touchScale;
    float phoneVibration;  // the pad rumble on a phone's own vibrator (input/phone_rumble.h): 0 off .. 1 full
    int lookSpeed;  // percent: scales every look input of the alternate cameras
    // The pad's sticks (input/stick_shape.h), percent of the travel: the centre that reads as still, for the move and
    // the look stick, and the band at the rim that reads as a full push.
    int padDeadzone;
    int padLookDeadzone;
    int padOuterDeadzone;
    float touchLookSensitivity;  // degrees the alternate cameras turn for a drag across the screen's width
    char touchLayout[240];  // input/touch/touch_layout.h; empty = the default places; a 256-byte config line
};

// The values in force; constinit from the built-in defaults, then config.cfg (load).
extern constinit Settings g_settings;
inline Settings& settings() { return g_settings; }

}  // namespace sh::config

// Bumped on every change of a bind at runtime, so a cached resolution of a bind knows to resolve again.
extern int g_bindsGeneration;

// new_game_difficulty: -1 easy, 0 normal, 1 hard; 99 leaves it to the menu.
extern int g_newGameDifficulty;

// Non-zero when --renderer overrode the renderer key for this run: Options then shows the row locked.
extern int g_rendererFromCommandLine;

extern "C" {

// Defined by the cell stream (engine/runtime/cell_stream_runtime.cpp).
int ShWholeMap_DrawOn(void);
int ShView_LongViewOn(void);
int ShView_WorldPointSeen(int x, int z);

// Sets flashlight_mode 0..3 and the renderer's flashlight. An intensity or size still at the other per-pixel
// style's default moves to this style's; persist writes the keys to config.cfg.
void ShFlashlight_ApplyMode(int mode, int persist);
const char* ShFlashlight_ModeLabel(int mode);

}  // extern "C"

namespace sh::config {

// Reads config.cfg; a missing file leaves the defaults. Migrates and stamps an older config_version.
void load(const char* path);
// Writes the setting lines of the file into the log, so a posted log says what the run used.
void log_effective(const char* path);
// The built-in defaults with the graphics preset of the file applied.
const Settings* defaults();
/* 1 when config.cfg names graphics_preset or a render-quality key differs from the default preset. */
int graphics_chosen();

// The writers change the file `load` read and keep every other line as it is. A key with no line gets one
// at the end; every copy of a key given twice is rewritten, since the last one is the one read.
void save_value(const char* key, const char* value);
void save_values(const char* const* keys, const char* const* values, int count);
void save_map_name(const char* mapName);
// 1 and the value of the key's last line in the file (as the reader takes it), 0 when the file has no such line.
int read_value(const char* key, char* value, int size);
// Turns the lines of the keys into comments, so the keys fall back to their defaults on the next start.
void remove_keys(const char* const* keys, int count);
// Replaces the custom bind section (`bind ...` lines) with these lines, written as typed.
void save_bind_lines(const char* const* lines, int count);
// Clamps to 0..1, sets the voice volume and writes xa_volume.
void apply_xa_volume(float norm);

// The live 24-byte slot behind a bind key (key_cross, pad_reload, key_quicksave, action_*) for scheme 0 classic or
// 1 altcam, or NULL. *outPerScheme is 1 when the altcam copy is saved under key + "_altcam".
char* bind_field(const char* key, int scheme, int* outPerScheme);
// The built-in value of the same slot, "" when there is none.
const char* bind_default(const char* key, int scheme);

// The size the frame is rendered at; the configured window size until the window exists. Widescreen extents are
// taken from these, since the window may have been resized away from the configured size.
inline int render_width() {
    return sh::render::published().scene_width > 0 ? sh::render::published().scene_width : g_settings.windowWidth;
}
inline int render_height() {
    return sh::render::published().scene_height > 0 ? sh::render::published().scene_height : g_settings.windowHeight;
}

}  // namespace sh::config
