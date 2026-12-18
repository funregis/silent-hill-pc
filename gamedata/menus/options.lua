-- The Options screen (title OPTION and the pause menu's OPTION open the same one). The options
-- game state draws this menu in the original options look (gamedata/menu/options.json, "tree").
-- Natives: setting.<config key>, the grouped rows, game.<name> (the original options' rows) and options.*
-- in src/ui/menu/options_binds.cpp.
-- Texts: gamedata/text/<lang>/options_menu.json. Every setting appears on exactly one page (a phone or tablet shows
-- a few on another page: the rows marked `mobile = true` stand in for those marked `mobile = false`).
-- A phone or tablet shows the settings most players change; every other row is marked `advanced` and shows there on
-- the page's Advanced page, which the engine links at the page's end (docs/modding/scripting.md). The Graphics page
-- has tabs of its own instead, the same on every platform, and with its tab bar, buttons and picture it is drawn in
-- the newer look of those pieces.
-- A mod adds a page with sh.menu.add_page{ parent = "options", ... }: it is linked
-- from Mod Options (mods.lua), a root row that shows once a mod has a page;
-- rows whose id starts with "tail." stay last.

local function setting(key, native)
    return {
        kind = "setting",
        id = key,
        label = "ui.options." .. key,
        help = "ui.options." .. key .. ".help",
        native = native or ("setting." .. key),
    }
end

-- A row of the original options screen (vibration, volumes, the extra options).
local function game(key)
    return setting(key, "game." .. key)
end

local function action(key, native)
    return {
        kind = "action",
        id = key,
        label = "ui.options." .. key,
        help = "ui.options." .. key .. ".help",
        native = native,
    }
end

local function page(key)
    return {
        kind = "submenu",
        id = key,
        label = "ui.options." .. key,
        help = "ui.options." .. key .. ".help",
        submenu = "options." .. key,
    }
end

-- A row shown only while every condition holds (visible_if).
local function only(row, ...)
    row.visible_if = { ... }
    return row
end

-- Only on a desktop, only on a phone or tablet, and on a phone or tablet on the page's Advanced page.
local function desktop(row)
    row.mobile = false
    return row
end

local function phone(row)
    row.mobile = true
    return row
end

local function advanced(row)
    row.advanced = true
    return row
end

-- A caption over a group of rows; it hides itself while no row of its group is shown.
local function header(key)
    return { kind = "header", id = "group." .. key, label = "ui.options.group." .. key }
end

-- Only the native Vulkan renderer runs these rows; they come and go with the Renderer row at once, before the
-- restart that brings the renderer (a row the running renderer or the GPU cannot do is locked and says why).
local on_vulkan = { key = "renderer", is = "vulkan" }

local function vulkan(row, ...)
    row.visible_if = { on_vulkan, ... }
    return row
end

-- Only the per-pixel beam casts shadows: with the classic per-vertex one (flashlight_mode 0) the shadow rows
-- would change nothing, so they are not shown.
local per_pixel_beam = { key = "flashlight_mode", none = { 0 } }

-- The screen filters with film grain: 5 Film Grain, 8 Cinematic (post.frag).
local film_grain = { key = "post_process", any = { 5, 8 } }

-- Leaving a page after a change of the renderer offers the restart, as the Mods screen does; a choice that was
-- already pending when the page opened (or came back from one of its groups) is not asked about again.
local function offers_restart(def)
    local pending_at_open = false
    def.on_open = function()
        pending_at_open = sh.menu.native_visible("options.restart")
    end
    def.leave_confirm = function()
        if not pending_at_open and sh.menu.native_visible("options.restart") then
            return "ui.options.restart.confirm"
        end
    end
    def.on_leave = function(yes)
        if yes then
            sh.menu.run("options.restart")
        end
    end
    return def
end

-- The renderer is chosen at start: a change waits for a restart, offered by this row (shown while one is due).
local function restart_row()
    return {
        kind = "action",
        id = "restart",
        label = "ui.options.restart",
        help = "ui.options.restart.help",
        native = "options.restart",
        confirm = "ui.options.restart.confirm",
    }
end

-- The Graphics page: one tab per group of settings, so a player can mix the features; General holds the preset (it
-- stands for most rows of the other tabs: settings_presets.cpp, RENDER.md 7.2) and the picture's size and pace, and
-- the preset reads Custom once they differ. A tab shows only the rows the platform has (a phone or tablet draws at the
-- size of its screen, with no window, resolution or AI upscalers, and traces no rays: render_preset.cpp).
-- Harry, from the intro movie, on the right of the window, fading into the black (sh.menu.define's background).
local BACKGROUND = {
    movie = "C1_20670", frame = 926, align = "right", crop = { 0.42, 0.0, 1.0, 1.0 },
    fade = 0.35, fade_y = 0.12, brightness = 0.55,
}

-- The other pages: another still of the intro each, on the right; `mirror` turns a face to the rows. These pages keep
-- the original look, whose rows span the window and lie over the picture, so it is darker than Graphics'.
local function intro_still(frame, left, right, mirror)
    return {
        movie = "C1_20670", frame = frame, align = "right", crop = { left, 0.0, right, 1.0 }, mirror = mirror,
        fade = 0.4, fade_y = 0.12, brightness = 0.35,
    }
end

-- The bar under every tab: Back leaves Graphics, Apply restarts the game for the settings that wait for a restart
-- (the renderer) and is dimmed while none does.
local BUTTONS = {
    { id = "back", label = "ui.menu.back", help = "ui.options.back.help", back = true },
    {
        id = "apply", label = "ui.options.apply", help = "ui.options.apply.help", native = "options.restart",
        confirm = "ui.options.restart.confirm",
        enabled = function() return sh.menu.native_visible("options.restart") end,
    },
}

local function gfx_tab(key, ...)
    local t = { id = key, label = "ui.options.gfx." .. key, menu = "options.graphics." .. key }
    if select("#", ...) > 0 then
        t.visible_if = { ... }
    end
    return t
end

-- Six tabs, so their labels read at the rows' size: the groups that belong together share one, each under its caption.
local TABS = {
    { id = "general", label = "ui.options.general", menu = "options.graphics" },
    gfx_tab("lighting"),
    gfx_tab("atmosphere"),
    gfx_tab("textures"),
    gfx_tab("ray_tracing", on_vulkan, { key = "mobile", none = { 1 } }),
    gfx_tab("expert"),
}

-- The rows of each group; the tabs' pages are made of them below.
local GROUP = {}

local function define_group(key, rows)
    GROUP[key] = rows
end

-- A group's caption and rows, added to a tab's page.
local function with_group(rows, key)
    rows[#rows + 1] = { kind = "header", id = "group." .. key, label = "ui.options.gfx." .. key }
    for _, r in ipairs(GROUP[key]) do
        rows[#rows + 1] = r
    end
    return rows
end

local function define_tab(key, rows, more)
    local def = { id = "options.graphics." .. key, title = "ui.options.gfx." .. key, rows = rows, buttons = BUTTONS }
    for k, v in pairs(more or {}) do
        def[k] = v
    end
    sh.menu.define(def)
end

define_group("screen", {
    desktop(setting("resolution_aspect")),
    desktop(setting("vsync")),
    -- A phone presents with the display's own rhythm (FIFO at the rate fps_cap asks of the display).
    desktop(vulkan(setting("present_mode"))),
    setting("widescreen_mode"),
    action("brightness", "options.brightness"),
    -- HDR10 output shows while the HDR frame (Post-processing) is in effect, its levels while the output is.
    vulkan(setting("hdr_output")),
    vulkan(setting("hdr_paper_white")),
    vulkan(setting("hdr_peak")),
})

-- Classic is the original look of the beam and the light on Harry, Modern the soft one the default preset ships.
define_group("lighting", {
    setting("flashlight_style"),
    setting("flashlight_intensity"),
    setting("flashlight_size"),
    setting("lighting_style"),
    only(setting("shadow_quality"), per_pixel_beam),
    only(setting("shadow_filter"), per_pixel_beam),
    vulkan(setting("map_lights")),
    vulkan(setting("sun_shadows")),
    vulkan(setting("particle_shadows")),
    setting("extra_lights"),
})

define_group("fog", {
    setting("fog_strength"),
    vulkan(setting("volumetric_fog")),
    vulkan(setting("fog_scatter")),
    vulkan(setting("god_rays")),
})

-- The AI upscalers are a desktop's: a phone or tablet has neither (src/engine/app/texture_upscale.cpp). AI Upscaling is
-- no part of a preset: it stays as the player set it, and while it is on a warning in red says what it costs.
define_group("textures", {
    vulkan(setting("upscaler")),
    vulkan(setting("upscale_quality")),
    vulkan(setting("upscale_sharpness")),
    -- The native Vulkan backend has no multisampled targets; TAA is its anti-aliasing.
    only(setting("msaa"), { key = "renderer", none = { "vulkan" } }),
    setting("texture_filter"),
    desktop(vulkan(setting("model_upscaling"))),
    desktop(vulkan(setting("ground_relief"))),
    desktop(setting("texture_upscale")),
    desktop(only({
        kind = "info", id = "texture_upscale.warning", small = true, cut = "wrap", value_tone = "warning",
        label = "ui.options.texture_upscale.warning",
    }, { key = "texture_upscale", none = { 0 } })),
})

-- KHR ray tracing; the effects show while the master row is on. A phone or tablet has none: the trace alone took
-- 38 ms a frame on a 2024 flagship (render_preset.cpp switches the keys off there).
define_group("ray_tracing", {
    desktop(vulkan(setting("ray_tracing"))),
    desktop(vulkan(setting("rt_shadows"), { key = "ray_tracing" })),
    desktop(vulkan(setting("rt_reflections"), { key = "ray_tracing" })),
    desktop(vulkan(setting("rt_gi"), { key = "ray_tracing" })),
    desktop(vulkan(setting("rt_lights"), { key = "ray_tracing" })),
})

define_group("post", {
    -- The rows after the HDR frame show while it is in effect.
    vulkan(setting("hdr_frame")),
    vulkan(setting("hdr_tonemap")),
    vulkan(setting("bloom")),
    vulkan(setting("ambient_occlusion")),
    vulkan(setting("ao_strength")),
    setting("post_process"),
    -- The grain's size and strength, for the two screen filters that have grain (Film Grain, Cinematic).
    only(setting("grain_size"), film_grain),
    only(setting("grain_strength"), film_grain),
})

-- The characters mirrored under the sewer water's surface and the look of the surface itself (how many dashes of
-- light show through it and how large its moving picture is), and what stays where it fell.
define_group("details", {
    setting("water_reflections"),
    setting("water_glints"),
    setting("water_pattern_size"),
    setting("bullet_decals"),
    setting("persistent_remains"),
})

define_group("expert", {
    setting("renderer"),
    restart_row(),
    vulkan(setting("frames_in_flight")),
    vulkan(setting("present_wait")),
    setting("use_pgxp"),
    setting("load_screen_trail"),
})

define_tab("lighting", GROUP.lighting)
define_tab("atmosphere", with_group(with_group({}, "fog"), "post"))
define_tab("textures", GROUP.textures)
define_tab("ray_tracing", GROUP.ray_tracing)
define_tab("expert", with_group(with_group({}, "details"), "expert"), offers_restart({}))

sh.menu.define(offers_restart({
    id = "options.graphics",
    title = "ui.options.graphics",
    tabs = TABS,
    buttons = BUTTONS,
    background = BACKGROUND,
    rows = with_group({
        restart_row(),
        setting("graphics_preset"),
        desktop(setting("resolution")),
        desktop(setting("fullscreen")),
        setting("render_scale"),
        setting("fps_cap"),
    }, "screen"),
}))

sh.menu.define{
    id = "options.audio",
    background = intro_still(1380, 0.4, 1.0),  -- Lisa
    title = "ui.options.audio",
    rows = {
        setting("music_volume"),
        setting("effects_volume"),
        game("voice_volume"),
        setting("fmv_volume"),
        advanced(setting("audio_output")),
        advanced(setting("cutscene_line_gap_ms")),
        -- The voice chat group follows, added by gamedata/menus/multiplayer.lua (the rows of Multiplayer > Settings).
    },
}

-- The on-screen controls of a touch screen (src/ui/menu/options_touch.cpp): a page of their own on a desktop with a
-- touch screen, the first rows of Controls on a phone or tablet.
local function touch_rows()
    return {
        action("touch_edit_layout", "options.touch_edit_layout"),
        setting("touch_controls"),
        -- The stick or a d-pad of four arrows with a run toggle; a phone's choice (a desktop tests with the mouse).
        phone(setting("touch_movement")),
        -- Four arrows, or four arrows and the diagonals between them.
        phone(only(setting("touch_dpad_directions"), { key = "touch_movement", is = "dpad" })),
        setting("touch_action_button"),
        setting("touch_aim_toggle"),
        only(setting("touch_stick_run"), { key = "touch_movement", is = "stick" }),
        setting("touch_opacity"),
        setting("touch_scale"),
        {
            kind = "action",
            id = "touch_reset_layout",
            label = "ui.options.touch_reset_layout",
            help = "ui.options.touch_reset_layout.help",
            native = "options.touch_reset_layout",
            confirm = "ui.options.touch_reset_layout.confirm",
        },
    }
end

sh.menu.define{
    id = "options.touch",
    background = intro_still(885, 0.45, 1.0, true),  -- Cheryl
    title = "ui.options.touch",
    rows = touch_rows(),
}

local controls_rows = {}
for _, row in ipairs(touch_rows()) do
    -- Resetting the layout is rarely wanted, so it waits on the Advanced page.
    if row.id == "touch_reset_layout" then
        advanced(row)
    end
    controls_rows[#controls_rows + 1] = phone(row)
end
for _, row in ipairs{
    desktop(only(page("touch"), { key = "touch_device" })),
    -- Keys and pad buttons: a phone or tablet plays with the touch controls above.
    desktop(action("keybinds", "options.edit_keybinds")),
    desktop(action("controls_reference", "options.controls_reference")),
    game("vibration"),
    -- A phone's own vibrator plays the rumble while no pad with motors is in use (src/input/phone_rumble.h).
    phone(setting("phone_vibration")),
    -- A drag over the free screen turns the alternate cameras (src/input/touch/touch_controls.h).
    phone(setting("touch_look_sensitivity")),
    advanced(setting("control_2d")),
    -- Every look input of the free cameras at once, on top of each device's own factor.
    setting("look_speed"),
    desktop(setting("mouse_sensitivity")),
    advanced(setting("controller_sensitivity")),
    -- How far a stick moves before it counts, and the rim that counts as a full push (src/input/stick_shape.h).
    setting("pad_deadzone"),
    advanced(setting("pad_outer_deadzone")),
    advanced(setting("pad_look_deadzone")),
    desktop(setting("invert_mouse_y")),
    advanced(setting("invert_controller_y")),
    advanced(setting("aim_assist")),
    advanced(setting("disable_dpad_movement")),
    advanced(setting("quick_weapon_switch")),
} do
    controls_rows[#controls_rows + 1] = row
end

sh.menu.define{
    id = "options.controls",
    background = intro_still(720, 0.0, 0.65, true),  -- Kaufmann
    title = "ui.options.controls",
    rows = controls_rows,
}

local function camera_is(...)
    return { key = "control_style", any = { ... } }
end

local crosshair_on = { key = "crosshair" }

-- The original's extra options, then the camera: its kind (F9 switches it in game) and the rows of the PC's
-- alternative cameras, each shown only for the cameras it applies to (the classic fixed camera has the first row
-- alone). View Mode and Bullet Adjust show once unlocked.
sh.menu.define{
    id = "options.gameplay",
    background = intro_still(390, 0.35, 0.95),  -- Harry
    title = "ui.options.gameplay",
    rows = {
        game("auto_load"),
        advanced(setting("auto_reload")),
        advanced(setting("aim_resume_after_inventory")),
        setting("save_anywhere"),
        -- Saving at once is a way of saving anywhere: the row shows, and the key acts, only with Save Anywhere on.
        only(desktop(setting("quick_save_instant")), { key = "save_anywhere", is = 1 }),
        desktop(setting("quick_save_keys")),
        -- The pause button's menu (a GAMEPLAY CHANGE: the clock stops) and Back's, which the original lacks.
        setting("pause_menu"),
        advanced(setting("pause_menu_on_back")),
        -- Where Harry has no paper map he draws one himself (a GAMEPLAY CHANGE).
        setting("drawn_map"),
        -- The monsters hunt as a pack (a GAMEPLAY CHANGE, engine/combat/enemy_pack.h).
        setting("smart_enemies"),
        game("weapon_control"),
        game("blood_color"),
        game("view_control"),
        game("retreat_turn"),
        game("walk_run_control"),
        game("auto_aiming"),
        game("view_mode"),
        game("bullet_adjust"),
        { kind = "header", id = "group.camera", label = "ui.options.camera" },
        setting("control_style"),
        only(setting("tps_fov"), camera_is("tps")),
        only(setting("tps_ots_aim"), camera_is("tps")),
        only(setting("tps_camera_smoothing"), camera_is("tps")),
        only(setting("tps_look_smoothing"), camera_is("tps")),
        only(setting("tps_camera_recenter"), camera_is("tps")),
        only(setting("tps_camera_collision"), camera_is("tps")),
        only(setting("fps_fov"), camera_is("fps")),
        only(setting("crosshair"), camera_is("tps", "fps")),
        only(setting("crosshair_style"), camera_is("tps", "fps"), crosshair_on),
        only(setting("crosshair_size"), camera_is("tps", "fps"), crosshair_on),
        only(setting("crosshair_fps_aim_only"), camera_is("tps", "fps"), crosshair_on),
        only(setting("crosshair_hide_melee"), camera_is("tps", "fps"), crosshair_on),
    },
}

sh.menu.define{
    id = "options.interface",
    background = intro_still(1635, 0.3, 0.9),  -- Alessa
    title = "ui.options.interface",
    rows = {
        setting("language"),
        setting("skip_intros"),
        advanced(setting("low_health_glow")),
        setting("text_size"),
        setting("fps_overlay"),
        setting("debug_options"),
        advanced(setting("modding_tools")),
        -- Off by default: the game asks GitHub for a newer release only when the player turns this on.
        setting("check_updates"),
        setting("show_multiplayer"),
        -- The multiplayer nickname follows, added by gamedata/menus/multiplayer.lua.
    },
}

sh.menu.define{
    id = "options",
    title = "ui.options.title",
    rows = {
        action("exit", "options.exit"),
        page("graphics"),
        page("audio"),
        page("controls"),
        page("gameplay"),
        page("interface"),
        -- The quick setup of the first start: the game restarts into it (a desktop's questions; a phone has none).
        desktop({
            kind = "action",
            id = "quick_setup",
            label = "ui.options.quick_setup",
            help = "ui.options.quick_setup.help",
            native = "options.quick_setup",
            confirm = "ui.options.quick_setup.confirm",
        }),
        {
            kind = "action",
            id = "tail.reset_defaults",
            label = "ui.options.reset_defaults",
            help = "ui.options.reset_defaults.help",
            native = "options.reset_defaults",
            confirm = "ui.options.reset_defaults.confirm",
        },
        -- The safe way out, last: to the title from a game in play (as the pause's Exit).
        {
            kind = "action",
            id = "tail.return_to_title",
            label = "ui.options.return_to_title",
            help = "ui.options.return_to_title.help",
            native = "options.return_to_title",
            confirm = "ui.options.return_to_title.confirm",
        },
    },
}
