// SPDX-License-Identifier: GPL-3.0-or-later
//
// The rules of a multiplayer session as data (gamedata/config/coop.json, docs/coop/architecture.md): how many may
// play, the characters a player can pick, the starting kit, what each kind of item does in a shared game, which map
// events gather every player and how close they must stand, revival at save points, how often the peers tell each
// other what they see. Nothing here touches the running game; features/coop applies it.
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "formats/common/status.h"

namespace sh::coop {

// A character a player can be: the type (a name of chara/) whose "as_player" model and portrait he wears; Harry's
// controls, animations and sounds stay.
struct Playable {
    std::string id;         // "Harry", "Cybil": what the lobby shows and the save keeps
    std::string chara;      // chara/<name>/
    std::string label;      // text key of the name in the lobby
    bool unique = false;    // two players may not both pick it
    // The turn of the map arrow's hue, degrees: 0 keeps the game's own arrow (Harry's), any other value is the same
    // arrow in another colour.
    float map_hue = 0.0f;
};

struct KitItem {
    std::string item;
    int count = 0;  // 0: none given, the item's own: a gun with a full magazine, else one
};

// What an item is in a shared game (items/<Name>.json key "coop", else its "group" by roles_by_group).
enum class ItemRole : std::uint8_t {
    Consumable,  // taken once (the first player has it), lost at death, may be handed over with a count
    Weapon,      // every player takes his own; kept at death
    Story,       // taken once, handed over freely; at death it goes to a living player
    Tool,        // the flashlight, the radio: everyone has his own
};
const char* role_name(ItemRole role);
std::optional<ItemRole> role_from_name(std::string_view name);

// How a map event plays in a shared game.
enum class EventPlay : std::uint8_t {
    Local,   // only the player who started it (an item, a message, a room door)
    Gather,  // every player is put into it (a cutscene)
    Door,    // a way out of the map: every player must stand near it first, then all go
};
std::optional<EventPlay> event_play_from_name(std::string_view name);

struct EventRule {
    EventPlay play = EventPlay::Local;
    std::int32_t radius = 0;  // Q12 metres; 0: no gathering needed
    bool hide_partners = false;  // the partners are not drawn while it plays
};

// Whom a monster goes for (coop.json "monster_target"): each living player on its map who plays gets a score, the
// lowest wins. The score is the distance times distance_weight, less wounded_bonus in proportion to the health he
// lost (all of it at no health left) and less attacker_bonus when he hurt the monster in the last attacker_ms.
struct TargetRule {
    double distance_weight = 1.0;
    std::int32_t wounded_bonus = 2 * 4096;   // Q12 metres
    std::int32_t attacker_bonus = 4 * 4096;  // Q12 metres
    int attacker_ms = 8000;
    // Hysteresis: another player takes the monster only when his score is switch_margin lower than its target's, and
    // not sooner than hold_ms after it last changed hands.
    std::int32_t switch_margin = 2 * 4096;  // Q12 metres
    int hold_ms = 1500;
    // A monster whose AI saw or heard its player within hunt_ms hunts: the game it passes to has it find that game's
    // player within hunt_radius at once, for hunt_ms, instead of starting its rounds again.
    int hunt_ms = 3000;
    std::int32_t hunt_radius = 12 * 4096;  // Q12 metres
    // A copy of a common monster (spawn kind "enemy") whose behaviour state (its control state and clip) stays apart
    // from its owner's report this long takes the owner's: its lunge, its bite, its grab come when the owner's do.
    // 0: never.
    int copy_follow_ms = 300;
    // A copy that has not taken its owner's new behaviour state by itself this long after the report that changed it
    // takes it then, so it attacks when the owner's does instead of on its own AI's later schedule. 0: at once.
    int copy_catch_ms = 0;
};

struct TargetCandidate {
    int player = 0;
    std::int32_t x = 0, z = 0;  // Q12 metres
    std::int32_t health = 0;    // Q12, 100 full
    bool hurt_it = false;       // hurt the monster within the rule's attacker_ms
    bool busy = false;          // in a scene: taken only when nobody else plays
};

// The score of a player for a monster standing at `x`, `z` (lower goes first).
double target_score(const TargetRule& rule, std::int32_t x, std::int32_t z, const TargetCandidate& player);

// The player a monster at `x`, `z` goes for now, `current` its target until now (-1 none), `ms_held` how long it has
// had him. A target who is no longer among `players` gives it up at once; one it holds (`current_held`: a grab, a
// reaction to its blow) keeps it. -1 when there is nobody and it had nobody.
int pick_target(const TargetRule& rule, std::int32_t x, std::int32_t z, const std::vector<TargetCandidate>& players,
                int current, std::uint64_t ms_held, bool current_held);

// The health a monster's copy takes from its owner's newest report: the lower of the two, as the hits on the copy
// land here ahead of the owner's report, unless the owner's health rose since his report before (a script that sets
// a boss's health after its spawn, a new phase), which the copy takes as it is. Before any report gave it health
// (`lived`) a report of none is a monster not yet set up, not a dead one: the copy keeps its own.
std::int32_t copy_health(std::int32_t local, std::int32_t reported, bool rose, bool lived);

// Whether a monster's copy died here before its owner's (a hit judged from another place counted on a weak point
// here): its death has played in this game and cannot be undone, so the monster becomes this game's and dies
// everywhere, where the owner's copy would otherwise fight on unseen through the scene its death started. `lived`
// as for copy_health; `reported` the owner's newest health, `local` the copy's own.
bool copy_died_first(std::int32_t local, std::int32_t reported, bool lived);

// A monster's health as its script set it up, at `percent` of it (the room's monster health): every game of the
// session sets each monster up so, its copies too, so their health stays comparable (copy_health). Positive health
// stays at least 1; none or below stays as it is.
std::int32_t scaled_health(std::int32_t health, int percent);

// The setting among `steps` (ascending) nearest to `percent`, the lower one of two as near.
int nearest_step(const std::vector<int>& steps, int percent);

struct Rules {
    int max_players = 4;
    std::vector<Playable> characters;
    std::string host_character = "Harry";
    std::string joiner_character = "Cybil";
    std::vector<KitItem> starting_kit;
    // Where a shared new game of the base story starts: the map, the map point the players stand at, the flags of
    // the story before it (what the alley and the cafe left done). Every player stands on that one point.
    std::string start_map = "map2_s00";
    int start_point = 1;
    std::vector<std::string> start_flags;
    std::vector<std::string> start_paper_maps;  // the paper map pages they hold (the town's, as the cafe gave it)
    // Flags each player keeps for himself, never sent to the others: the steps of his own way through a ladder, a
    // hatch or a lift, whose tick events would otherwise move every partner on the map with him.
    std::vector<std::string> own_flags;

    std::map<std::string, ItemRole> roles_by_group;
    ItemRole default_role = ItemRole::Story;
    std::int32_t hand_over_radius = 3 * 4096;  // consumables are handed to a partner this close

    // Map events: by the shape of their handler (handlers.json "shape"), by handler name, and the doors out of a map.
    std::map<std::string, EventPlay> play_by_shape;
    std::map<std::string, EventPlay> play_by_handler;
    EventRule map_door{EventPlay::Door, 5 * 4096, false};
    bool hide_partners_in_scenes = true;
    std::string wait_message = "ui.coop.wait_for_partner";

    // Death and revival.
    std::string revive_question = "ui.coop.revive_question";
    // The health a revived player gets up with, in percent of the most a player has: the lobby's default, and the
    // steps the host picks it among (1 to 100).
    int revive_health_percent = 50;
    std::vector<int> revive_health_steps{10, 25, 50, 75, 100};
    // A player who joins a game in progress: copies of the host's weapons (guns with one full magazine and no
    // spare ammunition) and of his tools; no consumables, no story items. He appears where the host stands.
    // A fallen player's consumables lie where he fell for anyone to take (death_drops); off: they are lost.
    bool death_drops = true;
    bool late_weapons = true;
    bool late_tools = true;

    // What the peers send, in logic ticks (30 a second).
    int pose_every_ticks = 2;
    int enemies_every_ticks = 3;
    int checksum_every_ticks = 150;
    // A remote body is shown this far behind the newest state, to have two states to blend between.
    int interpolation_ms = 100;
    // Correction of a local enemy towards the host's: the share of the gap closed each tick (Q12), and the gap beyond
    // which it is put there at once.
    std::int32_t enemy_blend = 1024;
    std::int32_t enemy_snap_distance = 3 * 4096;
    // A joiner who hears nothing from the host this long says the connection is lost and holds his world; after
    // host_wait_ms of silence he goes back to the title. A joiner's game that stopped without leaving (killed, crashed)
    // and starts again within rejoin_ms takes its place in the session again.
    int host_silent_ms = 2000;
    int host_wait_ms = 20000;
    int rejoin_ms = 60000;
    // Players are solid to each other: the radius of each (Q12 metres).
    std::int32_t player_radius = 1228;  // 0.3 m
    // A running partner pushes a player out of his way (push): the player moves along the runner's facing and aside at
    // push_speed while the runner, facing him, comes within push_reach of touching him (Q12 metres, metres a second).
    // Each game pushes only its own player, so every screen shows the same.
    bool push_enabled = true;
    std::int32_t push_speed = 3 * 4096;
    std::int32_t push_reach = 1024;  // 0.25 m
    // A door a partner opens is heard at his place on the same map: whole within door_sound_full, fading to nothing at
    // door_sound_silent (Q12 metres).
    std::int32_t door_sound_full = 5 * 4096;
    std::int32_t door_sound_silent = 25 * 4096;
    // With friendly fire on: the share of an attack's power (as an enemy takes it) a partner loses, in percent. A
    // handgun shot is 100, all of Harry's health. The host picks it in the lobby among friendly_fire_steps.
    int friendly_fire_percent = 10;
    std::vector<int> friendly_fire_steps{10, 25, 50, 75, 100, 150, 200, 300, 400, 500};
    // The monsters' and bosses' health in a shared game, in percent of their own: the host picks it in the lobby
    // among monster_health_steps (100: as alone).
    int monster_health_percent = 100;
    std::vector<int> monster_health_steps{50, 75, 100, 125, 150, 200, 250, 300, 400, 500};
    TargetRule monster_target;

    const Playable* playable(std::string_view id) const;
};

// Reads coop.json (the text after mods merged theirs). Unknown keys are refused, so a typo is not silently ignored.
Result<Rules> parse_rules(std::string_view text);

// A map's own rules (maps/<map>/coop.json): events by the name of their handler ("MapEvent_CafeCutscene") or, for
// an event a mod added, by its own name ("<mod id>:<name>"), each a Gather, Door or Local with its radius.
struct MapRules {
    std::map<std::string, EventRule, std::less<>> events;
};
Result<MapRules> parse_map_rules(std::string_view text);

// How an event of a map plays: the map's own entry for its name (a mod's event) or its handler, else the rules by
// its handler's name, else by its handler's shape, else a map door by `loads_map`, else Local.
EventRule event_rule(const Rules& rules, const MapRules* map, std::string_view name, std::string_view handler,
                     std::string_view shape, bool loads_map);

// Whether every living player stands within `radius` (Q12 metres, on the ground plane) of `x`, `z`.
struct PlayerSpot {
    std::int32_t x = 0, z = 0;
    bool alive = true;
    bool on_map = true;
};
bool everyone_near(const std::vector<PlayerSpot>& players, std::int32_t x, std::int32_t z, std::int32_t radius);

// The names players are shown by, in the order given: names that are the same (any case of ASCII letters) get " 1",
// " 2"... in that order, so two players who kept their character's name are Harry 1 and Harry 2; a name nobody
// shares stays as it is. A numbered name is cut first to stay within `max_bytes`, between UTF-8 characters.
std::vector<std::string> numbered_names(const std::vector<std::string>& names, std::size_t max_bytes);

// Whether console commands of `group` change the game beyond what a player can do: in a session they run only when
// its host allowed cheats ("cheats", "items", "characters", "story", "world", "debug", "camera", "coop_debug").
bool cheat_group(std::string_view group);

// The players a debug command names (docs/coop/api.md section 5): a player's index, his shown name (any case of ASCII
// letters) or, with `all_allowed`, "all" for every player but `self`. Empty when nobody matches. `players`: index and
// name.
std::vector<int> named_players(std::string_view word, const std::vector<std::pair<int, std::string>>& players, int self,
                               bool all_allowed);

}  // namespace sh::coop
