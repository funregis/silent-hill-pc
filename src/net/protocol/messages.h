// SPDX-License-Identifier: GPL-3.0-or-later
//
// The messages of the multiplayer protocol (docs/coop/protocol.md). Every message is a header (type, sequence,
// simulation tick) and a body of named fields written by wire.h. decode() checks sizes, ranges and the shape of
// every field and gives back an error for anything else; what a field names (an item, a flag, a map) is checked by
// the receiver against its game data.
//
// Positions and angles are the game's fixed point (Q12 metres, Q12 turns); nothing on the wire is a float.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "formats/common/status.h"

namespace sh::net {

// Raised on any change of the wire format; peers with another number refuse each other.
inline constexpr std::uint16_t kProtocolVersion = 19;
inline constexpr std::array<std::uint8_t, 4> kMagic = {'S', 'H', 'M', 'P'};

// Hard limits of the format. The game's own limit of players (gamedata/config/coop.json max_players) is below
// kMaxPlayers.
inline constexpr int kMaxPlayers = 16;
inline constexpr std::size_t kMaxReliableMessage = 64 * 1024;
inline constexpr std::size_t kMaxUnreliableMessage = 1200;
inline constexpr std::size_t kBlobChunk = 16 * 1024;
inline constexpr std::size_t kMaxBlob = 64u * 1024u * 1024u;
inline constexpr std::size_t kNameMax = 32;
inline constexpr std::size_t kIdMax = 96;  // item, character, flag, story and mod names
inline constexpr std::size_t kTextMax = 240;
inline constexpr std::size_t kFingerprintMax = 128;
inline constexpr int kPoseBones = 18;
inline constexpr int kMaxEnemies = 24;  // per message: the sender splits a longer list
inline constexpr int kMaxMods = 64;
inline constexpr std::size_t kChatMax = 120;   // bytes of UTF-8 in one chat line
inline constexpr std::size_t kVoiceMax = 400;  // bytes of one Opus packet (20 ms at most 24 kbit/s is about 60)

using Nonce = std::array<std::uint8_t, 16>;
using Digest = std::array<std::uint8_t, 32>;

enum class MessageType : std::uint8_t {
    HostChallenge = 1,
    Hello = 2,
    Welcome = 3,
    Refuse = 4,
    Lobby = 5,
    Ready = 6,
    PickCharacter = 7,
    BlobBegin = 8,
    BlobChunk = 9,
    Start = 10,
    PlayerState = 11,
    Flags = 12,
    Give = 13,
    MapChange = 14,
    EventStart = 15,
    EventEnd = 16,
    EnemyStates = 17,
    EnemyHit = 18,
    PlayerHit = 19,
    PlayerDown = 20,
    Revive = 21,
    Checksum = 22,
    RepairRequest = 23,
    Ping = 24,
    Pong = 25,
    Leave = 26,
    ModRequest = 27,
    Pickup = 28,
    Voice = 29,
    Chat = 30,
    Inventory = 31,
    ModList = 32,
    MeshPeers = 33,
    MeshLinks = 34,
    SceneSkip = 35,
    Effects = 36,
    Rename = 37,
    Spectate = 38,
    Watchers = 39,
    CameraView = 40,
    CameraCut = 41,
    Cheat = 42,
    Drops = 43,
};

// Why a host refuses a joiner (Refuse::reason); each has a text key of its own (ui.coop.error.*).
enum class RefuseReason : std::uint8_t {
    ProtocolMismatch = 1,
    VersionMismatch = 2,
    BadKey = 3,
    Full = 4,
    InProgress = 5,
    DataMismatch = 6,
    ModsMismatch = 7,
    CharacterTaken = 8,
    Malformed = 9,
    Kicked = 10,
    Closed = 11,            // the host closed the lobby: no new players
    PasswordRequired = 12,  // joined by address without the room's password; the text is the password's salt
    Banned = 13,            // the host banned this player from the room for as long as it lasts
};

// Kicked and Banned: the host sent the player away (Banned: he cannot come back while the room lasts).
enum class LeaveReason : std::uint8_t { Quit = 0, HostClosed = 1, Timeout = 2, Error = 3, Kicked = 4, Banned = 5 };

struct ModInfo {
    std::string id;
    std::string version;
    Digest hash{};
    bool operator==(const ModInfo&) const = default;
};

// Sent by the host when a joiner's channels opened: its nonce and the fingerprint of its DTLS certificate.
struct HostChallenge {
    std::uint16_t protocol = kProtocolVersion;
    std::string game_version;
    std::string lobby_id;
    Nonce host_nonce{};
    std::string host_fingerprint;
    bool operator==(const HostChallenge&) const = default;
};

// The joiner's answer: who it is, what it plays with, and a MAC with the room key over the whole exchange.
struct Hello {
    std::uint16_t protocol = kProtocolVersion;
    std::string game_version;
    Digest data_hash{};
    std::string player_name;
    std::string character;
    std::string platform;
    // The player's own random id, kept in his config (coop_player_id): what a host's ban holds on to.
    std::string player_id;
    Nonce client_nonce{};
    std::string client_fingerprint;
    std::vector<ModInfo> mods;
    Digest mac{};
    bool operator==(const Hello&) const = default;
};

// `mods_only`: the joiner's mods differ from the host's; he is no player (index 0) and may only fetch the host's mods
// (ModList, ModRequest) before he joins again with them.
struct Welcome {
    std::uint8_t player_index = 0;
    std::uint8_t max_players = 0;
    std::string character;
    bool mods_only = false;
    Digest mac{};
    bool operator==(const Welcome&) const = default;
};

struct Refuse {
    RefuseReason reason = RefuseReason::Malformed;
    std::string detail;
    bool operator==(const Refuse&) const = default;
};

// Who may skip a scene every player watches; the skip goes to everyone either way.
enum class SkipMode : std::uint8_t { Host = 0, Anyone = 1 };

// A lobby's ping of a player whose round trip is not known yet.
inline constexpr std::uint16_t kUnknownPing = 0xFFFF;

struct LobbyPlayer {
    std::uint8_t index = 0;
    std::string name;
    std::string character;
    bool ready = false;
    std::uint16_t ping_ms = 0;
    bool operator==(const LobbyPlayer&) const = default;
};

inline constexpr std::uint16_t kMaxRoomPercent = 1000;
// One of the host's settings that decide how long a scene, a line or a page lasts, as config.cfg writes it.
struct PaceSetting {
    std::string key;
    std::string value;
    bool operator==(const PaceSetting&) const = default;
};
inline constexpr std::size_t kMaxPaceSettings = 16;
inline constexpr std::size_t kPaceTextMax = 32;
struct Lobby {
    std::vector<LobbyPlayer> players;
    std::int8_t difficulty = 0;  // -1 easy, 0 normal, 1 hard
    std::string story;           // "" the game's own
    bool started = false;
    bool allow_cheats = false;   // the console's cheats and the debug options work in this session
    std::string room_name;       // the host may rename the room in its lobby
    SkipMode skip_mode = SkipMode::Host;
    bool friendly_fire = false;  // a stray shot or swing hurts a partner (aiming never locks onto one)
    // The room's percents, 1 to kMaxRoomPercent: of an attack's power a partner loses (friendly fire), of the
    // monsters' own health.
    std::uint16_t friendly_fire_percent = 10;
    std::uint16_t monster_health_percent = 100;
    std::uint8_t revive_health_percent = 50;  // the health a revived player gets up with, 1 to 100 (since protocol 16)
    // The host's pace: every player's scenes run as long as the host's (since protocol 15).
    std::vector<PaceSetting> pace;
    bool operator==(const Lobby&) const = default;
};

struct Ready {
    bool ready = false;
    bool operator==(const Ready&) const = default;
};

struct PickCharacter {
    std::string character;
    bool operator==(const PickCharacter&) const = default;
};

// A joiner's new nickname, sent to the host whenever he changes it; the host's next Lobby shows it to everyone.
struct Rename {
    std::string name;
    bool operator==(const Rename&) const = default;
};

// A large payload (a save, a mod file) in chunks of the reliable channel. `kind`: BlobKind.
enum class BlobKind : std::uint8_t { Snapshot = 1, ModFile = 2 };
struct BlobBegin {
    std::uint32_t id = 0;
    BlobKind kind = BlobKind::Snapshot;
    std::string name;  // a mod file's path inside the mod
    std::uint32_t size = 0;
    Digest hash{};
    bool operator==(const BlobBegin&) const = default;
};
struct BlobChunk {
    std::uint32_t id = 0;
    std::uint32_t offset = 0;
    std::vector<std::uint8_t> bytes;
    bool operator==(const BlobChunk&) const = default;
};

// The session begins: the joiners load the snapshot blob (the host's progress as a named save) and the seed.
// `late`: one player joins a game in progress; he arrives on `map` beside the host (x, z, yaw) with `kit`, what
// the host's game gives him (coop.json late_join), instead of the starting kit.
struct KitEntry {
    std::string item;
    std::uint16_t count = 0;
    bool operator==(const KitEntry&) const = default;
};
inline constexpr int kMaxKit = 40;
struct Start {
    std::uint32_t snapshot_blob = 0;
    std::uint32_t rng_seed = 0;
    std::int8_t difficulty = 0;
    std::string story;
    bool allow_cheats = false;
    std::string map;  // "": the story's first map; another only with cheats allowed (tests) or for a late joiner
    bool late = false;
    std::int32_t x = 0, z = 0;
    std::int16_t yaw = 0;
    std::vector<KitEntry> kit;
    // A late joiner's start: the host's event flags (its own pickups of weapons and tools cleared) and those
    // pickup flags, which each player keeps for himself; his game sets them before the map loads.
    std::vector<std::uint32_t> flag_words;
    std::vector<std::uint32_t> own_flags;
    bool operator==(const Start&) const = default;
};

// A player's body this tick (unreliable). Pose: the local rotation of each bone as a quaternion (Q14 components)
// and its local offset (geometry units).
struct BonePose {
    std::array<std::int16_t, 4> rotation{};
    std::array<std::int16_t, 3> offset{};
    bool operator==(const BonePose&) const = default;
};
namespace player_flag {
inline constexpr std::uint16_t kVisible = 1u << 0;
inline constexpr std::uint16_t kDown = 1u << 1;
inline constexpr std::uint16_t kFlashlight = 1u << 2;
inline constexpr std::uint16_t kAiming = 1u << 3;
inline constexpr std::uint16_t kInScene = 1u << 4;
inline constexpr std::uint16_t kInMenu = 1u << 5;
inline constexpr std::uint16_t kRunning = 1u << 6;
// In a reaction to a monster (its grab, pin, throw or blow): the monster he owns keeps going for him.
inline constexpr std::uint16_t kHeld = 1u << 7;
}  // namespace player_flag
struct PlayerState {
    std::uint8_t player = 0;
    std::string map;
    std::int32_t x = 0, y = 0, z = 0;
    std::int16_t yaw = 0;
    std::int32_t health = 0;
    std::uint16_t flags = 0;
    std::uint8_t pose_count = 0;
    std::array<BonePose, kPoseBones> pose{};
    std::string held;  // the item in his hands (a weapon, as the game shows it), "" none
    // The paper map page he is on (its number in the book every player shares: the floor of a building), -1 none.
    std::int16_t paper_map = -1;
    bool operator==(const PlayerState&) const = default;
};

// Event flags by the numbers both sides agreed on (the data hash of the handshake covers the flag registry).
// `full`: the words are the whole state (a repair), `changes` then the flags each player keeps for himself;
// otherwise single flags changed.
struct FlagChange {
    std::uint32_t flag = 0;
    bool value = false;
    bool own = false;  // a flag each player keeps for himself (the pickup of a weapon or tool): no value is taken
    bool operator==(const FlagChange&) const = default;
};
struct MapVarChange {
    std::uint16_t var = 0;
    std::uint16_t element = 0;
    std::int32_t value = 0;
    bool operator==(const MapVarChange&) const = default;
};
struct Flags {
    std::vector<FlagChange> changes;
    bool full = false;
    std::vector<std::uint32_t> words;
    // The paper map pages held (a bit per page): every player has the pages any of them found.
    std::uint32_t paper_maps = 0;
    // The monsters killed for good, a word per map number (a bit per spawn row, set: dead), as the sender's save has
    // them; empty: no news. A monster dead in any game is dead in every game.
    std::vector<std::uint32_t> enemies_dead;
    // The saved map variables' elements (by their place in the sorted list both games have: the handshake compares
    // the data and the mods), as for the flags: changes, or with `full` every element.
    std::vector<MapVarChange> map_vars;
    bool operator==(const Flags&) const = default;
};

struct Give {
    std::uint8_t from = 0;
    std::uint8_t to = 0;
    std::string item;
    std::uint16_t count = 0;
    bool back = false;  // what a full inventory could not take goes back to the one who handed it over
    bool operator==(const Give&) const = default;
};

// A player's pickup of an item lying on the map, by the flag that keeps it taken: he holds it (its question is open,
// the others see a ghost of it where it lies), took it or left it. The host answers a joiner's Holds: Granted (his
// question opens), or Refused when another player (`player`) holds it or took it first (his pickup ends without it).
enum class PickupStage : std::uint8_t { Holds = 0, Took = 1, Left = 2, Granted = 3, Refused = 4 };
struct Pickup {
    std::uint8_t player = 0;
    std::string item;
    std::uint32_t flag = 0;
    PickupStage stage = PickupStage::Holds;
    std::string map;
    std::int32_t x = 0, y = 0, z = 0;  // where it lies
    bool operator==(const Pickup&) const = default;
};

// The host changed maps: everyone follows (the snapshot blob holds the world; each keeps his own inventory).
struct MapChange {
    std::string map;
    std::uint32_t snapshot_blob = 0;
    std::int32_t x = 0, z = 0;
    std::int16_t yaw = 0;
    bool operator==(const MapChange&) const = default;
};

// by_player kSceneSequel: no player's trigger but the second part of a scene every game played, which its script
// started again as it returned to play (each game runs it where its own first part ended).
constexpr std::uint8_t kSceneSequel = 0xFF;

struct EventStart {
    std::string map;
    std::uint16_t event = 0;
    std::string handler;
    std::uint8_t by_player = 0;
    bool operator==(const EventStart&) const = default;
};

// A scene every player watches was skipped by the host: each game skips it once its script reached `step` (the
// script's first step counter when the host skipped).
struct SceneSkip {
    std::string map;
    std::uint16_t event = 0;
    std::int32_t step = 0;
    // 0: the whole scene is skipped (at `step` of the skipper's script). Above 0: its text goes on, every player's
    // to the page numbered `page` (the pages turned in the scene so far, counted alike in every game).
    std::uint16_t page = 0;
    bool operator==(const SceneSkip&) const = default;
};

// What a player's body did that the others see and hear where his body is drawn: a sound of his (a shot, a swing,
// a footstep), the flash of his gun, the mark a bullet of his left on a wall.
// Door: a door this player opened, its sound by name (sounds/sounds.json), heard by the others by distance.
enum class EffectKind : std::uint8_t { Sound = 0, Flash = 1, Decal = 2, Door = 3 };
struct Effect {
    EffectKind kind = EffectKind::Sound;
    std::uint16_t sound = 0;  // Sound: its number, as both games agreed on their data
    std::uint8_t volume = 0;
    std::int8_t pitch = 0;
    std::uint8_t sound_flags = 0;
    std::int32_t attack = 0;  // Flash: the weapon's attack, the aim
    std::int16_t yaw = 0, aim_pitch = 0;
    std::array<std::int32_t, 3> point{}, direction{}, origin{};  // Decal: Q12 world
    std::string name;                                             // Door: the door's open sound
    bool operator==(const Effect&) const = default;
};
inline constexpr int kMaxEffects = 32;
struct Effects {
    std::uint8_t player = 0;
    std::string map;
    // The sound bank of his weapon ("PISTOL", "" none): the weapon sounds key their tones from it, not from the bank
    // the receiving game holds for its own weapon.
    std::string weapon_bank;
    std::vector<Effect> effects;
    bool operator==(const Effects&) const = default;
};

struct EventEnd {
    std::uint16_t event = 0;
    std::int32_t x = 0, z = 0;  // where the scene left the host's player
    std::int16_t yaw = 0;
    bool operator==(const EventEnd&) const = default;
};

struct EnemyState {
    std::uint8_t slot = 0;  // NPC slot, the network id of the character on its map
    std::string chara;
    std::int32_t x = 0, y = 0, z = 0;
    std::int16_t yaw = 0;
    std::int32_t health = 0;
    // The owner's behaviour state: its control state and step, its clip (packed status) and the time in it. A copy
    // whose own state stays apart from it takes it (coop.json monster_target copy_follow_s).
    std::uint8_t control = 0;
    std::uint8_t step = 0;
    std::uint8_t anim_status = 0;
    std::int32_t anim_time = 0;
    std::uint8_t target = 0;  // the player it goes for
    // The owner's monster saw or heard its player a moment ago: a game it passes to has it hunt that game's player.
    bool alert = false;
    bool operator==(const EnemyState&) const = default;
};
struct EnemyStates {
    std::string map;
    std::vector<EnemyState> enemies;
    bool operator==(const EnemyStates&) const = default;
};

// A player's hit on a monster as his game landed it: every other game lands it on its own copy (the owner's is the
// one that counts) with the impact sound, the blood and the monster's own reaction. The host relays it to everyone
// but the player who hit (`player`).
struct EnemyHit {
    std::uint8_t slot = 0;  // on the map `map`
    std::string chara;
    std::int32_t amount = 0;
    std::int32_t attack = 0;
    std::uint8_t player = 0;
    std::array<std::int32_t, 3> point{};  // Q12 world: where it struck
    std::array<std::int32_t, 3> push{};   // the knock-back it gave
    std::string map;
    bool operator==(const EnemyHit&) const = default;
};

// A partner's blow on player `player` (friendly fire), sent to the struck player's game. With `amount` 0 it is a
// monster's hit on `player` in his own game instead, sent by him: the others show its blood and impact at `point`.
struct PlayerHit {
    std::uint8_t player = 0;
    std::int32_t amount = 0;
    std::int32_t attack = 0;
    std::uint8_t attacker_slot = 0;
    std::array<std::int32_t, 3> point{};  // Q12 world: where it struck him
    bool operator==(const PlayerHit&) const = default;
};

struct PlayerDown {
    std::uint8_t player = 0;
    bool operator==(const PlayerDown&) const = default;
};

// What a fallen player left where he fell (his consumables): a world pickup each that every game shows until one
// player takes it. A joiner's own fall asks the host (request: no flags yet); the host places them, each with an event
// flag of its pool (set: taken), and tells everyone, a late joiner the whole list.
struct DropItem {
    std::string item;
    std::uint16_t count = 0;
    std::uint32_t flag = 0;
    bool operator==(const DropItem&) const = default;
};
struct Drops {
    bool request = false;
    std::string map;
    std::int32_t x = 0, y = 0, z = 0;  // Q12 world; each item lies a little apart around this point
    std::vector<DropItem> items;
    bool operator==(const Drops&) const = default;
};

struct Revive {
    std::uint8_t player = 0;
    std::int32_t x = 0, z = 0;
    std::int16_t yaw = 0;
    bool operator==(const Revive&) const = default;
};

// Periodic digests of the host's state by part (ChecksumPart); a joiner that differs asks for the parts.
enum class ChecksumPart : std::uint8_t { Flags = 0, Map = 1, Enemies = 2 };
struct ChecksumEntry {
    ChecksumPart part = ChecksumPart::Flags;
    std::uint32_t crc = 0;
    bool operator==(const ChecksumEntry&) const = default;
};
struct Checksum {
    std::vector<ChecksumEntry> parts;
    bool operator==(const Checksum&) const = default;
};
struct RepairRequest {
    std::uint8_t parts = 0;  // bit per ChecksumPart
    bool operator==(const RepairRequest&) const = default;
};

struct Ping {
    std::uint32_t sent_ms = 0;
    bool operator==(const Ping&) const = default;
};
struct Pong {
    std::uint32_t sent_ms = 0;
    bool operator==(const Pong&) const = default;
};

struct Leave {
    LeaveReason reason = LeaveReason::Quit;
    bool operator==(const Leave&) const = default;
};

// The host's mods in load order, sent to a joiner admitted for them only (Welcome::mods_only): what a session with this
// host runs, with the number of files and bytes of each.
struct ModOffer {
    ModInfo mod;
    std::uint32_t files = 0;
    std::uint64_t bytes = 0;
    bool operator==(const ModOffer&) const = default;
};
struct ModList {
    std::vector<ModOffer> mods;
    bool operator==(const ModList&) const = default;
};

// A joiner asks for the files of one mod of the host's ModList; they come as BlobBegin (BlobKind::ModFile, the path
// inside the mod) and BlobChunk, one file after the other.
struct ModRequest {
    std::string id;
    bool operator==(const ModRequest&) const = default;
};

// 20 ms of a player's voice (unreliable): one mono Opus packet. `voice_sequence` counts the speaker's own packets so
// the listener's jitter buffer orders them and hears what was lost (the message's sequence is the sender's, which
// for the host's relays is not the speaker's); `last` ends a run of speech and may come without sound.
struct Voice {
    std::uint8_t player = 0;
    std::uint16_t voice_sequence = 0;
    bool last = false;
    std::vector<std::uint8_t> opus;
    bool operator==(const Voice&) const = default;
};

// A line of the text chat (reliable): plain text, no markup is read from it.
struct Chat {
    std::uint8_t player = 0;
    std::string text;
    bool operator==(const Chat&) const = default;
};

// A player's inventory (reliable). A joiner sends his own when it changes, so the host's save keeps it; the host sends
// one back with `restore` when a loaded save gives the joiner what he carried then (his inventory is replaced).
struct Inventory {
    bool restore = false;
    std::uint8_t player = 0;  // whose it is: the host passes each one on, so a player who is out can look at it
    std::int32_t health = 0;  // Q12
    std::vector<KitEntry> items;
    bool operator==(const Inventory&) const = default;
};

// The mesh of a master session (docs/coop/architecture.md, section 3): the host names each player's id on the master
// server, so a joiner knows which signaling route leads to which player and links to the other joiners directly.
inline constexpr std::size_t kPeerIdMax = 32;
struct MeshPeer {
    std::uint8_t index = 0;
    std::string id;
    bool operator==(const MeshPeer&) const = default;
};
struct MeshPeers {
    std::vector<MeshPeer> peers;
    bool operator==(const MeshPeers&) const = default;
};

// A joiner's direct links that carry partners' states now (bit i: player i); the host relays those pairs no more.
struct MeshLinks {
    std::uint16_t players = 0;
    bool operator==(const MeshLinks&) const = default;
};

// A player who is out tells the host whom he watches (`player`, kNobody: no one); the host tells each player who
// watches him (bit i: player i), and a player sends his camera only while that is not 0.
inline constexpr std::uint8_t kNobody = 0xFF;
struct Spectate {
    std::uint8_t player = kNobody;
    bool operator==(const Spectate&) const = default;
};
struct Watchers {
    std::uint16_t players = 0;
    bool operator==(const Watchers&) const = default;
};

// The view a watched player's game drew (engine/coop/shared_view.h), to those who watch him: the sender's clock
// (ms), the eye (Q12 world), the rotation of the eye (a quaternion, Q14: w, x, y, z), the projection distance and the
// kind of view (shared_view.h view_mode). CameraView goes unreliably a few times a second while it moves; CameraCut
// is the same reliably, at once, when the view jumps (another of the room's cameras, another kind of view).
inline constexpr std::uint16_t kNoScene = 0xFFFF;
struct CameraView {
    std::uint8_t player = 0;
    std::uint32_t at_ms = 0;
    std::array<std::int32_t, 3> eye{};
    std::array<std::int16_t, 4> rotation{};
    std::int16_t projection = 0;
    std::uint8_t mode = 0;
    // The scene every player watches whose text the sender shows (its event on his map, kNoScene none) and the pages
    // it turned in his game: the watcher's text follows them, page by page. A change goes as a CameraCut.
    std::uint16_t scene_event = kNoScene;
    std::uint16_t scene_pages = 0;
    bool operator==(const CameraView&) const = default;
};
struct CameraCut {
    CameraView view;
    bool operator==(const CameraCut&) const = default;
};

// A console cheat of a session that allows cheats (docs/coop/api.md section 5), done to another player's game: bring him
// to the sender (map, x, y, z, yaw), strike him down, set his health (`amount`, Q12) or give him `amount` of `item`.
// Sent to the host, who passes it to `to`; a game whose session allows no cheats drops it.
enum class CheatKind : std::uint8_t { Bring = 0, Kill = 1, Health = 2, Give = 3 };
struct Cheat {
    CheatKind kind = CheatKind::Bring;
    std::uint8_t from = 0;
    std::uint8_t to = 0;
    std::string map;
    std::int32_t x = 0, y = 0, z = 0;
    std::int16_t yaw = 0;
    std::int32_t amount = 0;
    std::string item;
    bool operator==(const Cheat&) const = default;
};

using Body = std::variant<HostChallenge, Hello, Welcome, Refuse, Lobby, Ready, PickCharacter, BlobBegin, BlobChunk,
                          Start, PlayerState, Flags, Give, MapChange, EventStart, EventEnd, EnemyStates, EnemyHit,
                          PlayerHit, PlayerDown, Revive, Checksum, RepairRequest, Ping, Pong, Leave, ModRequest, Pickup,
                          Voice, Chat, Inventory, ModList, MeshPeers, MeshLinks, SceneSkip, Effects, Rename,
                          Spectate, Watchers, CameraView, CameraCut, Cheat, Drops>;

struct Message {
    std::uint16_t sequence = 0;
    std::uint32_t tick = 0;
    Body body;
    bool operator==(const Message&) const = default;
};

MessageType type_of(const Body& body);
// Whether the type goes over the unreliable channel.
bool unreliable(MessageType type);
const char* type_name(MessageType type);

std::vector<std::uint8_t> encode(const Message& message);
// `channel_limit`: the largest message the channel it came on may carry.
Result<Message> decode(std::span<const std::uint8_t> bytes, std::size_t channel_limit = kMaxReliableMessage);

// The bytes a MAC of the handshake covers: everything both sides said that an attacker could want to change.
std::vector<std::uint8_t> handshake_transcript(const HostChallenge& challenge, const Hello& hello);

// The newest-wins filter of the unreliable channel: a sequence at most half the range behind the newest is old.
class SequenceWindow {
public:
    // True when `sequence` is newer than every one accepted so far (and records it).
    bool accept(std::uint16_t sequence);
    void reset() { have_ = false; }

private:
    bool have_ = false;
    std::uint16_t newest_ = 0;
};

}  // namespace sh::net
