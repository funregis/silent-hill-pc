// SPDX-License-Identifier: GPL-3.0-or-later
//
// The host of the engine's alternate cameras (third person over the shoulder, first person,
// engine/camera/alt_camera.h): reads Harry, his head and arm bones, the pad, the mouse and the player's camera
// options into AltCameraInput, answers its ray queries with the level collision, decides when the camera stands down
// (attract demo, scripted scenes, item pickup) and hands the view, the free-aim ray and the first-person values to
// the rest of the game through the globals they have always used.

#include <cstdint>
#include <optional>
#include <string>

#include <SDL3/SDL_scancode.h>

#include "engine/app/game_view.h"
#include "engine/app/pc_paths.h"
#include "engine/camera/alt_camera.h"
#include "engine/camera/game_camera.h"
#include "engine/config/pc_config.h"
#include "engine/coop/coop_link.h"
#include "engine/entities/character_record.h"
#include "engine/game_state/game_state.h"
#include "engine/game_state/session.h"
#include "engine/log/sh_log.h"
#include "engine/loop/frame_view.h"
#include "engine/math/geometry_state.h"
#include "engine/screens/screen_fade.h"
#include "engine/screens/screens_view.h"
#include "engine/world/game/character_world.h"
#include "input/alt_camera_view.h"
#include "input/camera_style.h"
#include "input/touch/touch_controls.h"
#include "platform/sh_platform.h"
#include "engine/mods/data_reload.h"

namespace {

using sh::entities::Vec3;

// The level collision's line of sight query and its answer.
struct RayTrace {
    std::int8_t hit;
    std::uint8_t ground_type;
    std::int8_t reserved[2];
    Vec3 target;
    const void* character;
    std::int32_t hit_distance;
    std::int32_t ground_height;
    std::int16_t angle;
};

}  // namespace

extern "C" {
extern const unsigned char* g_sdlKeyboardState;
extern int g_rearLookOn;
extern int g_pickupShowing;
extern int g_consoleTyping;
extern int g_PcDebugMenuActive;
const char* ShGameData_Path(void);
int ShScript_OwnsScene(void);
bool Ray_TraceQuery(RayTrace* trace, const Vec3* from, const Vec3* to);

// The orbit angles (other code turns them too: the body follows them, a style change reseeds them).
int g_TpsCamYaw = 0;
int g_TpsCamPitch = 0;
// The free-aim ray: from the eye through the screen centre (the player's combat).
Vec3 g_TpsCamPos = {0, 0, 0};
Vec3 g_TpsCamFwd = {0, 0, 4096};
// First person: the eye baseline in Harry's body frame (config fps_head_x/y/z, the tuner keys), the view forward and
// eye for the head-mounted flashlight, the head drawn during a melee dolly, and the head sway reference and head
// position for the tuner log.
Vec3 g_firstPersonEyeOffset = {-29, -6836, 919};
Vec3 g_firstPersonViewForward = {0, 0, 4096};
Vec3 g_firstPersonEye = {0, 0, 0};
int g_firstPersonSwingShowsHead = 0;
Vec3 g_firstPersonHeadReference = {0, 0, 0};
Vec3 g_firstPersonHeadLocal = {0, 0, 0};
// The device that last turned the view, for the aim assist window: 0 mouse, 1 pad.
int g_aimDevice = 0;
// The alternate camera made the view at its last call (it did not stand down for a scene or the demo).
int g_PcAltCamApplied = 0;
// The first person eye applied this frame (the L log reads it).
Vec3 g_cameraAppliedPosition = {0, 0, 0};

int ShAltCamera_StateAllows(void);
}

namespace {

namespace cam = ::sh::camera;
using sh::game::session;

// Harry's bones the cameras follow.
constexpr int kBoneHead = 2;
constexpr int kBoneLeftForearm = 5;
constexpr int kBoneLeftHand = 6;
constexpr int kBoneRightForearm = 9;
constexpr int kBoneRightHand = 10;

// Pad bits of the walking input: the d-pad and the left stick's directions.
constexpr std::uint32_t kWalkButtons = (1u << 4) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 24) | (1u << 25) |
                                       (1u << 26) | (1u << 27);
// Melee attacks are packed below the handgun's tap attack (weapon id 32).
constexpr std::int32_t kFirstRangedAttack = 32;
constexpr std::int32_t kNoAttack = -1;
// The fade states from the start of a fade-in on (the low three bits of the fade status).
constexpr std::int32_t kFadeInStart = 6;

// The camera stood down for a scene (or the attract demo): its next frame starts fresh at Harry.
bool s_stood_down = false;
// Harry's root at the last camera frame: a jump (a load, a warp, a retry) starts fresh too.
bool s_have_last = false;
Vec3 s_last_harry = {0, 0, 0};
// Farther than any step of one frame, nearer than any warp.
constexpr std::int64_t kWarpDistance = 3 * 4096;

std::optional<cam::AltCamera> s_camera;
std::uint32_t s_camera_epoch = sh::mods::kNeverRead;

// The view for the picture (input/alt_camera_view.h): what the update under way built its view from, the same of the
// last two presented updates, the input of the last update and the mouse counts read since.
struct ShownView {
    bool valid = false;
    bool fresh = false;  // the view began anew: nothing leads to it from the update before
    cam::AltViewBasis basis;
    cam::AltPose rounded;  // the game's own camera
};
ShownView s_view_now, s_view_last, s_view_before, s_view_older;
cam::AltCameraInput s_look_input;
double s_mouse_between[2] = {0.0, 0.0};
double s_touch_between[2] = {0.0, 0.0};  // the touch look's yaw and pitch, angle units

// The touch look's turn since the last call, added to what the frames since the last update read.
void read_touch_look() {
    double yaw = 0.0, pitch = 0.0;
    sh::input::touch::take_look(&yaw, &pitch);
    s_touch_between[0] += yaw;
    s_touch_between[1] += pitch;
}

// The camera stands down: the mouse's travel meanwhile must not turn it when it comes back.
void stand_down() {
    s_stood_down = true;
    s_mouse_between[0] = s_mouse_between[1] = 0.0;
    read_touch_look();
    s_touch_between[0] = s_touch_between[1] = 0.0;
}

cam::AltCamera* camera() {
    if (sh::mods::data_stale(s_camera_epoch)) {
        s_camera.reset();
        char mods[1024];
        PcPaths_ExeFile(mods, sizeof(mods), "mods");
        std::string source;
        sh::Result<cam::AltCameraTuning> loaded = cam::load_alt_camera_tuning(ShGameData_Path(), mods, &source);
        if (loaded) {
            s_camera.emplace(loaded.value());
            SH_LOG("[CAMERA] alternate cameras from %s", source.c_str());
        } else {
            SH_ERR("[CAMERA] %s - the alternate cameras stay off", loaded.error().c_str());
        }
    }
    return s_camera ? &*s_camera : nullptr;
}

class LevelRays final : public cam::AltCameraHost {
public:
    bool ray_hit(const cam::AltVec3& from, const cam::AltVec3& to, std::int32_t* distance) override {
        const Vec3 a{from.x, from.y, from.z};
        const Vec3 b{to.x, to.y, to.z};
        RayTrace trace;
        if (Ray_TraceQuery(&trace, &a, &b) && trace.hit) {
            *distance = trace.hit_distance;
            return true;
        }
        return false;
    }
    bool ceiling_over(const cam::AltVec3& at, std::int32_t* y) override {
        return sh::world::game::added_ceiling_at(at.x, at.z, y);
    }
};

Vec3 vec(const cam::AltVec3& v) { return Vec3{v.x, v.y, v.z}; }

cam::AltBone bone(int index) {
    const sh::entities::BoneMatrix& m = session().system.characters.player_bones[index].world;
    cam::AltBone b;
    b.tx = m.t[0];
    b.ty = m.t[1];
    b.tz = m.t[2];
    b.fx = m.m[0][2];
    b.fy = m.m[1][2];
    b.fz = m.m[2][2];
    return b;
}

cam::AltCameraOptions options() {
    cam::AltCameraOptions o;
    o.mouse_sensitivity = sh::config::settings().mouseSensitivity;
    o.pad_sensitivity = sh::config::settings().controllerSensitivity;
    o.invert_mouse_y = sh::config::settings().invertMouseY != 0;
    o.invert_pad_y = sh::config::settings().invertControllerY != 0;
    o.look_speed = static_cast<float>(sh::config::settings().lookSpeed) / 100.0f;
    o.aim_zoom_percent = sh::config::settings().tpsAimZoom;
    o.rest_zoom_percent = sh::config::settings().tpsRestZoom;
    o.rest_x = sh::config::settings().tpsRestX;
    o.rest_y = sh::config::settings().tpsRestY;
    // Aiming moves the camera farther over the shoulder (tps_aim_x) only with tps_ots_aim.
    o.aim_x = sh::config::settings().tpsOtsAim ? sh::config::settings().tpsAimX : o.rest_x;
    o.aim_y = sh::config::settings().tpsOtsAim ? sh::config::settings().tpsAimY : o.rest_y;
    o.wall_collision = sh::config::settings().tpsCameraCollision != 0;
    o.follow_smoothing = static_cast<float>(sh::config::settings().tpsCameraSmoothing) / 100.0f;
    o.look_smoothing = static_cast<float>(sh::config::settings().tpsLookSmoothing) / 100.0f;
    o.recenter = sh::config::settings().tpsCameraRecenter != 0;
    o.recenter_delay = sh::config::settings().tpsRecenterDelay;
    o.head_tracking = sh::config::settings().immersiveFpsHeadTracking != 0;
    o.melee_swing = sh::config::settings().fpsMeleeSwing;
    o.eye_offset = cam::AltVec3{g_firstPersonEyeOffset.x, g_firstPersonEyeOffset.y, g_firstPersonEyeOffset.z};
    return o;
}

bool walking() {
    const unsigned char* ks = g_sdlKeyboardState;
    return ks[SDL_SCANCODE_W] || ks[SDL_SCANCODE_A] || ks[SDL_SCANCODE_S] || ks[SDL_SCANCODE_D] ||
           (session().game.pads[0].held & kWalkButtons) != 0;
}

// The projection's screen distance (the geometry unit's H, 16 bits).
void set_screen_distance(int h) { sh::math::geometry().set_screen_distance(h); }

// The field of view of the active style while its camera body runs; otherwise the game's own projection, restored
// once.
void field_of_view(bool stand_down) {
    static bool applied = false;
    // Item pickup draws the item over a frozen backdrop with the projection it was authored for.
    if (g_pickupShowing) {
        stand_down = true;
    }
    float fov = 0.0f;
    if (ShAltCamera_StateAllows() && !stand_down) {
        if (sh::input::camera_styles().first_person()) {
            fov = sh::config::settings().fpsFov;
        } else if (sh::input::camera_styles().style() == sh::input::CameraStyle::ThirdPerson) {
            fov = sh::config::settings().tpsFov;
        }
    }
    if (fov > 0.0f) {
        set_screen_distance(cam::AltCamera::projection_distance(fov, session().game.screen_height));
        applied = true;
    } else if (applied) {
        // The game's current projection (a letterbox zoom may own it), not the gameplay default.
        set_screen_distance(sh::camera::game_camera().state().geom_screen_dist);
        applied = false;
    }
}

}  // namespace

extern "C" int ShAltCamera_StateAllows(void) {
    // The inventory switches the game state while the world is still drawn behind it.
    using sh::game_state::GameState;
    const auto state = static_cast<GameState>(session().game.game_state);
    return state == GameState::InGame || state == GameState::LoadStatusScreen || state == GameState::InventoryScreen;
}

namespace {

// The letterbox bars close for about a second after a scene has handed control back (the scene flag drops only
// with them). The camera returns with the control, not with the bars: until they were gone the game camera
// showed its own shot from behind Harry, and first person then jumped from it to the eyes.
bool only_bars_closing(const sh::game::Session& s) {
    using sh::screens::BorderState;
    const auto border = static_cast<BorderState>(s.system.flow.cutscene_border);
    const bool closing =
        border == BorderState::FadeOutStart || border == BorderState::FadingOut || border == BorderState::Reset;
    return closing && s.game.game_state == sh::game::game_state::kInGame &&
           s.sys_state() == sh::game::sys_state::kGameplay && !sh::app::view::player_control_disabled();
}

}  // namespace

extern "C" void ShThirdPerson_Apply(void) {
    sh::game::Session& s = session();
    g_PcAltCamApplied = 0;
    // An attract demo is a recording of the stock game: nothing to steer.
    if (s.sys_flag(sh::game::sys_flag::kDemo)) {
        stand_down();
        field_of_view(true);
        return;
    }
    // A scripted scene owns the camera, except the fade-in after a load in first person: the eye comes from the
    // already placed head, so it snaps in instead of drifting from a stale camera.
    if (ShScript_OwnsScene() && !only_bars_closing(s)) {
        const bool fps_through_load = sh::input::camera_styles().first_person() && (sh::screens::fade_status() & 0x7) >= kFadeInStart &&
                                      !s.sys_flag(sh::game::sys_flag::kCutscene) &&
                                      s.system.flow.cutscene_border == sh::game::kCutsceneBorderNone;
        if (!fps_through_load) {
            stand_down();
            field_of_view(true);
            return;
        }
    }
    cam::AltCamera* c = camera();
    if (c == nullptr) {
        field_of_view(true);
        return;
    }

    const sh::entities::CharacterRecord& harry = s.system.characters.player;
    const sh::game::PadState& pad = s.game.pads[0];
    cam::AltCameraInput in;
    in.style = sh::input::camera_styles().first_person() ? cam::AltStyle::FirstPerson : cam::AltStyle::ThirdPerson;
    // A scene leaves Harry facing somewhere new and a warp puts him somewhere new: the view returns at once behind
    // him (first person: in his eyes), looking where he looks, instead of travelling there from the old pose.
    bool warped = false;
    if (s_have_last) {
        const std::int64_t dx = std::int64_t{harry.position.x} - s_last_harry.x;
        const std::int64_t dy = std::int64_t{harry.position.y} - s_last_harry.y;
        const std::int64_t dz = std::int64_t{harry.position.z} - s_last_harry.z;
        warped = dx * dx + dy * dy + dz * dz > kWarpDistance * kWarpDistance;
    }
    s_last_harry = harry.position;
    s_have_last = true;
    const bool reset_asked = sh::input::camera_styles().take_camera_reset();
    in.reset = reset_asked || s_stood_down || warped;
    s_stood_down = false;
    in.yaw = g_TpsCamYaw;
    in.pitch = g_TpsCamPitch;
    in.harry = cam::AltVec3{harry.position.x, harry.position.y, harry.position.z};
    in.harry_yaw = harry.rotation.y;
    in.head = bone(kBoneHead);
    in.arms[0] = bone(kBoneLeftForearm);
    in.arms[1] = bone(kBoneLeftHand);
    in.arms[2] = bone(kBoneRightForearm);
    in.arms[3] = bone(kBoneRightHand);
    // Aim follows the aim state and the raw aim input (combat churn can drop the state for a frame).
    in.aiming = s.system.combat.aiming || s.player.controls.aim;
    in.melee_attack = s.system.combat.weapon_attack != kNoAttack && s.system.combat.weapon_attack < kFirstRangedAttack;
    in.rear_look = g_rearLookOn != 0;
    in.shoulder_side = sh::input::camera_styles().shoulder_side();
    in.frozen = g_consoleTyping || g_PcDebugMenuActive;
    // Always drained, also while frozen, so the view does not jump when the console closes. With it come the counts
    // the frames presented since the last update have read and shown already.
    {
        float dx = 0.0f, dy = 0.0f;
        Sh_RelativeMouseMotion(&dx, &dy);
        in.mouse_dx = s_mouse_between[0] + dx;
        in.mouse_dy = s_mouse_between[1] + dy;
        s_mouse_between[0] = s_mouse_between[1] = 0.0;
        read_touch_look();
        in.touch_yaw = s_touch_between[0];
        in.touch_pitch = s_touch_between[1];
        s_touch_between[0] = s_touch_between[1] = 0.0;
    }
    in.right_x = pad.raw.right_x;
    in.right_y = pad.raw.right_y;
    in.left_x = pad.raw.left_x;
    in.left_y = pad.raw.left_y;
    in.in_gameplay = s.game.game_state == sh::game::game_state::kInGame && s.sys_state() == sh::game::sys_state::kGameplay;
    in.delta_time = sh::loop::frame_delta();
    in.options = options();
    // The clock of the head look delay is the game's, not the wall clock: the head look turns the view the weather
    // spawns around, and the wall clock would run on through a stall or a pause.
    static std::uint64_t s_camera_time = 0;  // Q12 seconds of the updates the camera ran
    s_camera_time += in.delta_time > 0 ? static_cast<std::uint64_t>(in.delta_time) : 0u;
    // The head look delay only reads the walking input and the clock when the head look runs; the orbit's recenter
    // reads the walking input.
    if (sh::input::camera_styles().first_person() && in.options.head_tracking) {
        in.now_ms = s_camera_time * 1000u / 4096u;
        in.moving = walking();
    } else if (!sh::input::camera_styles().first_person()) {
        in.moving = walking();
    }

    LevelRays rays;
    const cam::AltCameraOutput out = c->update(in, rays);

    g_TpsCamYaw = out.yaw;
    g_TpsCamPitch = out.pitch;
    if (out.aim_device >= 0) {
        g_aimDevice = out.aim_device;
    }
    g_firstPersonSwingShowsHead = out.head_visible ? 1 : 0;
    if (out.first_person) {
        g_firstPersonHeadReference = vec(out.head_reference);
        g_firstPersonHeadLocal = vec(out.head_local);
        g_cameraAppliedPosition = vec(out.eye);
        g_firstPersonViewForward = vec(out.view_forward);
        g_firstPersonEye = vec(out.eye);
    }
    g_TpsCamPos = vec(out.aim_origin);
    g_TpsCamFwd = vec(out.aim_forward);
    const std::int32_t eye[3] = {out.eye.x, out.eye.y, out.eye.z};
    const std::int32_t at[3] = {out.look_at.x, out.look_at.y, out.look_at.z};
    sh::app::view::view_look_at(eye, at);
    field_of_view(false);
    g_PcAltCamApplied = 1;

    s_view_now.valid = out.basis.valid;
    s_view_now.fresh = in.reset;
    s_view_now.basis = out.basis;
    for (int i = 0; i < 3; ++i) {
        s_view_now.rounded.eye[i] = eye[i];
        s_view_now.rounded.at[i] = at[i];
    }
    s_look_input = in;
    s_look_input.mouse_dx = s_look_input.mouse_dy = 0.0;
    s_look_input.touch_yaw = s_look_input.touch_pitch = 0.0;
    s_look_input.reset = false;
}

namespace sh::input {

void alt_view_update_begin() { s_view_now.valid = false; }

bool alt_view_update_presented(bool follows, AltCameraView* told) {
    s_view_older = s_view_before;
    s_view_before = s_view_last;
    s_view_last = s_view_now;
    // A multiplayer player who is out sees his partner's view: his own camera's is not turned into the picture.
    if (const auto given = sh::coop::link().view_given; given != nullptr && given()) s_view_last.valid = false;
    if (!follows || s_view_last.fresh || s_view_before.basis.first_person != s_view_last.basis.first_person) {
        s_view_before.valid = s_view_older.valid = false;
    }
    if (!s_view_last.valid) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        told->eye[i] = s_view_last.rounded.eye[i];
        told->at[i] = s_view_last.rounded.at[i];
    }
    return true;
}

void alt_view_for_present(const AltViewMoment& moment, AltCameraView* view) {
    if (moment.read_mouse) {
        float dx = 0.0f, dy = 0.0f;
        Sh_RelativeMouseMotion(&dx, &dy);
        s_mouse_between[0] += dx;
        s_mouse_between[1] += dy;
        read_touch_look();
    }
    cam::AltCameraInput in = s_look_input;
    in.yaw = g_TpsCamYaw;
    in.pitch = g_TpsCamPitch;
    in.mouse_dx = s_mouse_between[0];
    in.mouse_dy = s_mouse_between[1];
    in.touch_yaw = s_touch_between[0];
    in.touch_pitch = s_touch_between[1];
    in.frozen = g_consoleTyping || g_PcDebugMenuActive;
    // An update that stood still (a pause) turns nothing by the stick, so the frames after it do not either. And
    // when the next update is long in coming (a stall), the stick's turn is not carried on past two updates' worth:
    // what the stick did meanwhile is not known.
    const double step = s_look_input.delta_time / 4096.0;
    const double seconds = step > 0.0 ? (moment.seconds < 2.0 * step ? moment.seconds : 2.0 * step) : 0.0;
    cam::AltLook look{s_view_last.basis.yaw, s_view_last.basis.pitch};
    if (cam::AltCamera* c = ::camera()) {
        look = c->look_ahead(in, seconds);
    }

    const ShownView& to = moment.before_last ? s_view_before : s_view_last;
    const ShownView& from = moment.before_last ? s_view_older : s_view_before;
    const cam::AltPose last = cam::AltCamera::pose(to.basis, look.yaw, look.pitch);
    const bool blended = from.valid && moment.blend < 1.0;
    // The scene shown stands between the two updates, so the view is built on what lies between their two.
    const cam::AltPose before = blended ? cam::AltCamera::pose(from.basis, look.yaw, look.pitch) : last;
    const double t = moment.blend < 0.0 ? 0.0 : (moment.blend > 1.0 ? 1.0 : moment.blend);
    for (int i = 0; i < 3; ++i) {
        view->eye[i] = before.eye[i] + (last.eye[i] - before.eye[i]) * t;
        view->at[i] = before.at[i] + (last.at[i] - before.at[i]) * t;
    }
}

}  // namespace sh::input
