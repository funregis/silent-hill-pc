// SPDX-License-Identifier: GPL-3.0-or-later
//
// The few places where the running game asks a multiplayer session (features/coop) what to do. Every entry is empty
// until a session starts and empty again when it ends, so a single-player game takes none of these branches.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sh::coop {

// A player as the map screens show him: where he stands and the turn of his arrow's hue (coop.json map_hue).
struct MapMarker {
    std::string map;
    std::int32_t x = 0, z = 0;  // Q12 metres
    std::int16_t heading = 0;   // Q12 turns
    float hue = 0.0f;
    bool local = false;  // this game's own player: only his hue is taken, his place is the game's
    int paper_map = -1;  // the paper map page he is on (the floor), -1 unknown
};

// The partner a monster's copy goes for, where this game draws him (Q12 world; speed in Q12 metres a second along
// `heading`, his health Q12).
struct StandIn {
    std::int32_t x = 0, y = 0, z = 0;
    std::int16_t yaw = 0;
    std::int16_t heading = 0;
    std::int32_t move_speed = 0;
    std::int32_t health = 0;
    bool held = false;  // in a reaction to a monster's blow or in its hold, as his game says
};

// A partner of a shared game as the host's save keeps him: by name, in his character, with what he carried.
struct SavedPartner {
    struct Item {
        std::string item;  // namespaced item name
        std::int32_t count = 0;
        bool operator==(const Item&) const = default;
    };
    std::string name;
    std::string character;  // coop.json playable id
    std::int32_t health = 0;  // Q12; 0 unknown (he takes the game's own), kDown: he was down
    std::vector<Item> items;
    static constexpr std::int32_t kDown = -1;
    bool operator==(const SavedPartner&) const = default;
};

// A fallen player's consumable lying where he fell; the host's save keeps the ones nobody took yet.
struct SavedDrop {
    std::string map;
    std::string item;  // namespaced item name
    std::int32_t count = 0;
    std::int32_t x = 0, y = 0, z = 0;  // Q12 world
    bool operator==(const SavedDrop&) const = default;
};

struct Link {
    // The trigger scan of a frame started map event `event` (its system state and parameter): false holds it, the
    // frame reports no event (a door out of the map while a partner is far, a scene the host plays for everyone).
    bool (*event_gate)(int event, int sys_state, int param) = nullptr;
    // After the player is drawn: the partners on the same map.
    void (*draw_partners)() = nullptr;
    // The player's death is about to start the game over: true when the session takes it (the player is out and
    // waits for a revival; the world goes on), false for the game over.
    bool (*player_died)() = nullptr;
    // True while a session keeps cheats and debug tools out (the debug menu, the modding editor); its host may
    // allow them.
    bool (*cheats_blocked)() = nullptr;
    // Loops of their own that hold the main loop (a movie) call it each of their frames: the session's network only.
    void (*network_pump)() = nullptr;
    // The overlay of the frame: partner markers, names and the session's notices.
    void (*draw_overlay)() = nullptr;
    // True while the game must not pause: the pause button does nothing, no message stops the world, and the
    // session runs the world under the inventory, map and options screens itself.
    bool (*keep_world_running)() = nullptr;
    // True while the session holds this game's world: nothing in it runs on and the player does nothing (a joiner
    // waiting for a host gone silent). It wins over keep_world_running.
    bool (*world_held)() = nullptr;
    // The players the map screens draw as arrows: this player (for the hue of his arrow) and the partners.
    std::vector<MapMarker> (*map_markers)() = nullptr;
    // True while this player is out and watches a partner: his own body is not drawn (it follows the partner).
    bool (*player_hidden)() = nullptr;
    // After the cameras of a world frame ran: a player who is out takes the view of the partner he watches.
    void (*final_view)() = nullptr;
    // True while the view is that partner's: the alternate camera's own view is not the picture's.
    bool (*view_given)() = nullptr;
    // While he watches: that partner's view's camera style (input/camera_style.h numbers), whether he aims and whether
    // a gun is in his hands, for the crosshair (false: not watching, the values are left as they are).
    bool (*watched_aim)(int* style, bool* aiming, bool* gun) = nullptr;
    // The inventory screen opens (true) or is left (false): a player who is out sees the watched partner's items
    // there, and picks none of them (inventory_view_only).
    void (*inventory_view)(bool open) = nullptr;
    bool (*inventory_view_only)() = nullptr;
    // The share of this player's pixels left out (0..1): a ghost while he stands inside a partner who was placed there.
    float (*player_see_through)() = nullptr;
    // The inventory's Give row: how many of item `item` (a stack of `count`) may go to a partner now (0: no Give);
    // choosing it opens the session's Give window over the inventory (the player and the count), which owns the
    // input while it is open (give_open).
    int (*give_max)(int item, int count) = nullptr;
    void (*give)(int item) = nullptr;
    bool (*give_open)() = nullptr;
    // The host's save writes the partners of the session; a loaded save hands them back (empty: a game alone).
    std::vector<SavedPartner> (*save_partners)() = nullptr;
    void (*load_partners)(const std::vector<SavedPartner>& partners) = nullptr;
    // The same for what fallen players left lying (empty: nothing, or a game alone).
    std::vector<SavedDrop> (*save_drops)() = nullptr;
    void (*load_drops)(const std::vector<SavedDrop>& drops) = nullptr;
    // A new game's save was just wiped, before its first map loads: the session sets the flags its start needs (the
    // story done before the shared start, a late joiner's copy of the host's).
    void (*new_game_flags)() = nullptr;
    // A scene's script asks whether its skip was pressed (`pressed`: this player's own press): the session answers
    // for a scene every player watches (the host's skip goes to everyone; a joiner's own press does nothing).
    bool (*scene_skip)(bool pressed) = nullptr;
    // What this player's body does that the partners see and hear where his body is drawn: a sound of his body (a
    // shot, a swing, a footstep; `step`: a footstep's request), his gun's flash (the attack and the aim) and a bullet's
    // mark on a wall (Q12 world points).
    void (*player_sound)(int sound, int volume, int pitch, int flags, bool step) = nullptr;
    void (*player_flash)(int attack, int yaw, int pitch) = nullptr;
    // A door this player opened, by the name of its open sound (gamedata/config/door_sounds.json).
    void (*door_opened)(const char* sound) = nullptr;
    void (*player_bullet_mark)(const std::int32_t* point, const std::int32_t* direction,
                               const std::int32_t* origin) = nullptr;
    // A stretch this player's attack `attack` shoots or sweeps through (Q12 world: its start and its length on each
    // axis) and the damage it deals (Q12): with friendly fire on, a partner standing in it is hurt.
    void (*player_strike)(const std::int32_t* from, const std::int32_t* offset, std::int32_t damage,
                          int attack) = nullptr;
    // This player's attack `attack` struck the NPC in slot `slot` at `point` (Q12 world) for `damage` with the
    // knock-back `push`: the other games land the same hit on their copy of the monster.
    void (*player_hit)(int slot, int attack, const std::int32_t* point, std::int32_t damage,
                       const std::int32_t* push) = nullptr;
    // A monster's attack `attack` struck this player at `point` (Q12 world): the partners show its blood and impact.
    void (*player_struck)(int attack, const std::int32_t* point) = nullptr;
    // Harry's damage script asks whether the hit it takes is a multiplayer partner's blow (friendly fire): the
    // partner's facing (Q12 angle, 0..4095), taken once, or -1.
    int (*partner_blow)() = nullptr;
    // Another game runs the monster in NPC slot `slot` (it goes for that game's player): this game's copy of it
    // strikes nobody here, neither by its attacks nor by the direct blows of its script (sh.entity.monster_copy).
    bool (*monster_copy)(int slot) = nullptr;
    // The NPC in slot `slot` set its health up to `health` (its script's first frame, or a frame that began it again):
    // the health it gets in this session (the room's monster health; the same in every game).
    std::int32_t (*monster_health)(int slot, std::int32_t health) = nullptr;
    // The partner that monster's copy goes for, as he is drawn here: while its behaviour runs he stands in the
    // player's place (its sight, its steering and its blows find him, which land for its own script only), so the copy
    // faces, chases and attacks the player its owner's game sends it after. False: none here (the copy sees this
    // game's player, whom it never strikes).
    bool (*monster_target)(int slot, StandIn* out) = nullptr;
    // A monster's sight or hearing found this game's player (`sensed`), or did not: the answer its AI gets. A
    // monster this game took over from a player it hunted a moment ago finds this player while it is near.
    bool (*monster_senses)(int slot, bool sensed) = nullptr;
    // A map item another player is taking now (its pickup flag's full id): the share of its pixels left out this
    // frame (0..1; its ghost shows where it lay, fading in and out, though its flag says it is taken), or below 0
    // when no ghost is drawn.
    float (*pickup_ghost)(const char* flag) = nullptr;
    // This player's pickup of an item taken once (its pickup flag's number) asks before its question opens: 1 it goes
    // on, 0 it waits for the host's word (two players may reach for it at once), -1 another player was first: the
    // pickup ends without the item.
    int (*pickup_clearance)(int flag) = nullptr;
    // A scene every player watches was skipped for everyone and its script has not come to the skip yet: its text
    // boxes close as by this player's own button.
    bool (*scene_text_skipped)() = nullptr;
    // The text of a scene every player watches turns its pages for all at once. scene_text_advance(pressed): this
    // player pressed to go on (he asks for the next page when the room lets him); returns 1 while his text is behind
    // the page the players reached (it goes on as by a press), 0 while it is there, -1 when no shared scene's text is
    // shown (his own input drives it). scene_page_turned: his text turned a page or closed.
    int (*scene_text_advance)(bool pressed) = nullptr;
    // A player who is out follows the shared scene's text of the partner he watches: 1 his page turns now (the
    // partner's did), 0 it waits there (a timed page too), -1 it is not followed (its own timing and input).
    int (*scene_text_follow)() = nullptr;
    void (*scene_page_turned)() = nullptr;
};

Link& link();

}  // namespace sh::coop
