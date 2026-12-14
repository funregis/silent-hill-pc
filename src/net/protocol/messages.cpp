// SPDX-License-Identifier: GPL-3.0-or-later
#include "net/protocol/messages.h"

#include <type_traits>

#include "net/protocol/wire.h"

namespace sh::net {

namespace {

constexpr std::size_t kHeaderBytes = 7;  // type, sequence, tick
constexpr std::uint8_t kNoPaperMap = 0xFF;  // a PlayerState's paper map page: none

// One function per body: the writer and the reader of a type sit side by side so they cannot drift apart.

void put(Writer& w, const ModInfo& m) {
    w.str(m.id);
    w.str(m.version);
    w.fixed(m.hash);
}
ModInfo get_mod(Reader& r) {
    ModInfo m;
    m.id = r.str(kIdMax);
    m.version = r.str(kNameMax);
    m.hash = r.fixed<32>();
    if (m.id.empty()) r.fail();
    return m;
}

void put(Writer& w, const HostChallenge& m) {
    w.fixed(kMagic);
    w.u16(m.protocol);
    w.str(m.game_version);
    w.str(m.lobby_id);
    w.fixed(m.host_nonce);
    w.str(m.host_fingerprint);
}
HostChallenge get_host_challenge(Reader& r) {
    HostChallenge m;
    if (r.fixed<4>() != kMagic) r.fail();
    m.protocol = r.u16();
    m.game_version = r.str(kNameMax);
    m.lobby_id = r.str(kIdMax);
    m.host_nonce = r.fixed<16>();
    m.host_fingerprint = r.str(kFingerprintMax);
    return m;
}

void put_hello_fields(Writer& w, const Hello& m) {
    w.fixed(kMagic);
    w.u16(m.protocol);
    w.str(m.game_version);
    w.fixed(m.data_hash);
    w.str(m.player_name);
    w.str(m.character);
    w.str(m.platform);
    w.str(m.player_id);
    w.fixed(m.client_nonce);
    w.str(m.client_fingerprint);
    w.varint(m.mods.size());
    for (const ModInfo& mod : m.mods) put(w, mod);
}
void put(Writer& w, const Hello& m) {
    put_hello_fields(w, m);
    w.fixed(m.mac);
}
Hello get_hello(Reader& r) {
    Hello m;
    if (r.fixed<4>() != kMagic) r.fail();
    m.protocol = r.u16();
    m.game_version = r.str(kNameMax);
    m.data_hash = r.fixed<32>();
    m.player_name = r.str(kNameMax);
    m.character = r.str(kIdMax);
    m.platform = r.str(kNameMax);
    m.player_id = r.str(kIdMax);
    m.client_nonce = r.fixed<16>();
    m.client_fingerprint = r.str(kFingerprintMax);
    const std::size_t mods = r.count(kMaxMods, 34);
    for (std::size_t i = 0; i < mods && !r.failed(); ++i) m.mods.push_back(get_mod(r));
    m.mac = r.fixed<32>();
    if (m.player_name.empty()) r.fail();
    return m;
}

void put(Writer& w, const Welcome& m) {
    w.u8(m.player_index);
    w.u8(m.max_players);
    w.str(m.character);
    w.u8(m.mods_only ? 1 : 0);
    w.fixed(m.mac);
}
Welcome get_welcome(Reader& r) {
    Welcome m;
    m.player_index = r.u8();
    m.max_players = r.u8();
    m.character = r.str(kIdMax);
    const std::uint8_t mods_only = r.u8();
    if (mods_only > 1) r.fail();
    m.mods_only = mods_only == 1;
    m.mac = r.fixed<32>();
    if (m.max_players == 0 || m.max_players > kMaxPlayers ||
        (m.mods_only ? m.player_index != 0 : m.player_index == 0 || m.player_index >= m.max_players)) {
        r.fail();
    }
    return m;
}

void put(Writer& w, const Refuse& m) {
    w.u8(static_cast<std::uint8_t>(m.reason));
    w.str(m.detail);
}
Refuse get_refuse(Reader& r) {
    Refuse m;
    const std::uint8_t reason = r.u8();
    if (reason < 1 || reason > static_cast<std::uint8_t>(RefuseReason::Banned)) r.fail();
    m.reason = static_cast<RefuseReason>(reason);
    m.detail = r.str(kTextMax);
    return m;
}

void put(Writer& w, const Lobby& m) {
    w.varint(m.players.size());
    for (const LobbyPlayer& p : m.players) {
        w.u8(p.index);
        w.str(p.name);
        w.str(p.character);
        w.u8(p.ready ? 1 : 0);
        w.u16(p.ping_ms);
    }
    w.i8(m.difficulty);
    w.str(m.story);
    w.u8(m.started ? 1 : 0);
    w.u8(m.allow_cheats ? 1 : 0);
    w.str(m.room_name);
    w.u8(static_cast<std::uint8_t>(m.skip_mode));
    w.u8(m.friendly_fire ? 1 : 0);
    w.u16(m.friendly_fire_percent);
    w.u16(m.monster_health_percent);
    w.u8(m.revive_health_percent);
    w.varint(m.pace.size());
    for (const PaceSetting& p : m.pace) {
        w.str(p.key);
        w.str(p.value);
    }
}
Lobby get_lobby(Reader& r) {
    Lobby m;
    const std::size_t n = r.count(kMaxPlayers, 6);
    for (std::size_t i = 0; i < n && !r.failed(); ++i) {
        LobbyPlayer p;
        p.index = r.u8();
        p.name = r.str(kNameMax);
        p.character = r.str(kIdMax);
        const std::uint8_t ready = r.u8();
        p.ping_ms = r.u16();
        if (p.index >= kMaxPlayers || ready > 1) r.fail();
        p.ready = ready != 0;
        m.players.push_back(std::move(p));
    }
    m.difficulty = r.i8();
    m.story = r.str(kIdMax);
    const std::uint8_t started = r.u8();
    const std::uint8_t cheats = r.u8();
    if (m.difficulty < -1 || m.difficulty > 1 || started > 1 || cheats > 1) r.fail();
    m.started = started != 0;
    m.allow_cheats = cheats != 0;
    m.room_name = r.str(kNameMax);
    const std::uint8_t skip = r.u8();
    const std::uint8_t fire = r.u8();
    if (skip > 1 || fire > 1) r.fail();
    m.skip_mode = static_cast<SkipMode>(skip);
    m.friendly_fire = fire != 0;
    m.friendly_fire_percent = r.u16();
    m.monster_health_percent = r.u16();
    for (const std::uint16_t percent : {m.friendly_fire_percent, m.monster_health_percent}) {
        if (percent < 1 || percent > kMaxRoomPercent) r.fail();
    }
    m.revive_health_percent = r.u8();
    if (m.revive_health_percent < 1 || m.revive_health_percent > 100) r.fail();
    const std::size_t paces = r.count(kMaxPaceSettings, 2);
    for (std::size_t i = 0; i < paces && !r.failed(); ++i) {
        PaceSetting p;
        p.key = r.str(kPaceTextMax);
        p.value = r.str(kPaceTextMax);
        if (p.key.empty()) r.fail();
        m.pace.push_back(std::move(p));
    }
    return m;
}

bool get_bool(Reader& r) {
    const std::uint8_t b = r.u8();
    if (b > 1) r.fail();
    return b != 0;
}

void put(Writer& w, const Ready& m) { w.u8(m.ready ? 1 : 0); }
Ready get_ready(Reader& r) { return Ready{get_bool(r)}; }

void put(Writer& w, const PickCharacter& m) { w.str(m.character); }
PickCharacter get_pick(Reader& r) {
    PickCharacter m{r.str(kIdMax)};
    if (m.character.empty()) r.fail();
    return m;
}

void put(Writer& w, const Rename& m) { w.str(m.name); }
Rename get_rename(Reader& r) {
    Rename m{r.str(kNameMax)};
    if (m.name.empty()) r.fail();
    return m;
}

void put(Writer& w, const BlobBegin& m) {
    w.u32(m.id);
    w.u8(static_cast<std::uint8_t>(m.kind));
    w.str(m.name);
    w.u32(m.size);
    w.fixed(m.hash);
}
BlobBegin get_blob_begin(Reader& r) {
    BlobBegin m;
    m.id = r.u32();
    const std::uint8_t kind = r.u8();
    if (kind != 1 && kind != 2) r.fail();
    m.kind = static_cast<BlobKind>(kind);
    m.name = r.str(kTextMax);
    m.size = r.u32();
    m.hash = r.fixed<32>();
    if (m.size > kMaxBlob || m.id == 0) r.fail();
    return m;
}

void put(Writer& w, const BlobChunk& m) {
    w.u32(m.id);
    w.u32(m.offset);
    w.blob(m.bytes);
}
BlobChunk get_blob_chunk(Reader& r) {
    BlobChunk m;
    m.id = r.u32();
    m.offset = r.u32();
    m.bytes = r.blob(kBlobChunk);
    if (m.id == 0 || m.offset > kMaxBlob) r.fail();
    return m;
}

constexpr std::uint32_t kMaxFlag = 1u << 20;
constexpr std::size_t kMaxFlagWords = kMaxFlag / 32;
constexpr std::size_t kMaxOwnFlags = 4096;
constexpr std::size_t kMaxEnemyMaps = 256;  // Flags::enemies_dead
constexpr std::size_t kMaxMapVarValues = 1u << 16;  // Flags::map_vars
constexpr std::uint64_t kMaxMapVarElement = 4096;
constexpr std::size_t kItemSlotsMax = 64;    // Drops::items

void put(Writer& w, const Start& m) {
    w.u32(m.snapshot_blob);
    w.u32(m.rng_seed);
    w.i8(m.difficulty);
    w.str(m.story);
    w.u8(m.allow_cheats ? 1 : 0);
    w.str(m.map);
    w.u8(m.late ? 1 : 0);
    w.i32(m.x);
    w.i32(m.z);
    w.i16(m.yaw);
    w.varint(m.kit.size());
    for (const KitEntry& k : m.kit) {
        w.str(k.item);
        w.u16(k.count);
    }
    w.varint(m.flag_words.size());
    for (std::uint32_t word : m.flag_words) w.u32(word);
    w.varint(m.own_flags.size());
    for (std::uint32_t flag : m.own_flags) w.varint(flag);
}
Start get_start(Reader& r) {
    Start m;
    m.snapshot_blob = r.u32();
    m.rng_seed = r.u32();
    m.difficulty = r.i8();
    m.story = r.str(kIdMax);
    const std::uint8_t cheats = r.u8();
    m.map = r.str(kIdMax);
    const std::uint8_t late = r.u8();
    m.x = r.i32();
    m.z = r.i32();
    m.yaw = r.i16();
    const std::size_t kit = r.count(kMaxKit, 3);
    for (std::size_t i = 0; i < kit && !r.failed(); ++i) {
        KitEntry k;
        k.item = r.str(kIdMax);
        k.count = r.u16();
        if (k.item.empty() || k.count == 0) r.fail();
        m.kit.push_back(std::move(k));
    }
    const std::size_t words = r.count(kMaxFlagWords, 4);
    for (std::size_t i = 0; i < words && !r.failed(); ++i) m.flag_words.push_back(r.u32());
    const std::size_t own = r.count(kMaxOwnFlags, 1);
    for (std::size_t i = 0; i < own && !r.failed(); ++i) {
        const std::uint64_t flag = r.varint();
        if (flag >= kMaxFlag) r.fail();
        m.own_flags.push_back(static_cast<std::uint32_t>(flag));
    }
    if (m.difficulty < -1 || m.difficulty > 1 || cheats > 1 || late > 1 || (late != 0 && m.map.empty())) r.fail();
    m.allow_cheats = cheats != 0;
    m.late = late != 0;
    return m;
}

void put(Writer& w, const PlayerState& m) {
    w.u8(m.player);
    w.str(m.map);
    w.i32(m.x);
    w.i32(m.y);
    w.i32(m.z);
    w.i16(m.yaw);
    w.i32(m.health);
    w.u16(m.flags);
    w.u8(m.pose_count);
    for (int b = 0; b < m.pose_count; ++b) {
        for (std::int16_t q : m.pose[static_cast<std::size_t>(b)].rotation) w.i16(q);
        for (std::int16_t t : m.pose[static_cast<std::size_t>(b)].offset) w.i16(t);
    }
    w.str(m.held);
    w.u8(m.paper_map >= 0 && m.paper_map < kNoPaperMap ? static_cast<std::uint8_t>(m.paper_map) : kNoPaperMap);
}
PlayerState get_player_state(Reader& r) {
    PlayerState m;
    m.player = r.u8();
    m.map = r.str(kNameMax);
    m.x = r.i32();
    m.y = r.i32();
    m.z = r.i32();
    m.yaw = r.i16();
    m.health = r.i32();
    m.flags = r.u16();
    m.pose_count = r.u8();
    if (m.player >= kMaxPlayers || m.pose_count > kPoseBones) {
        r.fail();
        return m;
    }
    for (int b = 0; b < m.pose_count; ++b) {
        for (std::int16_t& q : m.pose[static_cast<std::size_t>(b)].rotation) q = r.i16();
        for (std::int16_t& t : m.pose[static_cast<std::size_t>(b)].offset) t = r.i16();
    }
    m.held = r.str(kIdMax);
    const std::uint8_t page = r.u8();
    m.paper_map = page == kNoPaperMap ? -1 : page;
    return m;
}

void put(Writer& w, const Flags& m) {
    w.u8(m.full ? 1 : 0);
    if (m.full) {
        w.varint(m.words.size());
        for (std::uint32_t word : m.words) w.u32(word);
    }
    w.u32(m.paper_maps);
    w.varint(m.enemies_dead.size());
    for (std::uint32_t word : m.enemies_dead) w.u32(word);
    w.varint(m.changes.size());
    for (const FlagChange& c : m.changes) {
        w.varint(c.flag);
        w.u8((c.value ? 1 : 0) | (c.own ? 2 : 0));
    }
    w.varint(m.map_vars.size());
    for (const MapVarChange& v : m.map_vars) {
        w.varint(v.var);
        w.varint(v.element);
        w.i32(v.value);
    }
}
Flags get_flags(Reader& r) {
    Flags m;
    m.full = get_bool(r);
    if (m.full) {
        const std::size_t n = r.count(kMaxFlagWords, 4);
        m.words.reserve(n);
        for (std::size_t i = 0; i < n && !r.failed(); ++i) m.words.push_back(r.u32());
    }
    m.paper_maps = r.u32();
    const std::size_t maps = r.count(kMaxEnemyMaps, 4);
    for (std::size_t i = 0; i < maps && !r.failed(); ++i) m.enemies_dead.push_back(r.u32());
    const std::size_t n = r.count(4096, 2);
    for (std::size_t i = 0; i < n && !r.failed(); ++i) {
        FlagChange c;
        const std::uint64_t flag = r.varint();
        const std::uint8_t bits = r.u8();
        if (flag >= kMaxFlag || bits > 3) r.fail();
        c.flag = static_cast<std::uint32_t>(flag);
        c.value = (bits & 1) != 0;
        c.own = (bits & 2) != 0;
        m.changes.push_back(c);
    }
    const std::size_t vars = r.count(kMaxMapVarValues, 6);
    for (std::size_t i = 0; i < vars && !r.failed(); ++i) {
        MapVarChange v;
        const std::uint64_t var = r.varint();
        const std::uint64_t element = r.varint();
        v.value = r.i32();
        if (var > 0xffff || element >= kMaxMapVarElement) r.fail();
        v.var = static_cast<std::uint16_t>(var);
        v.element = static_cast<std::uint16_t>(element);
        m.map_vars.push_back(v);
    }
    return m;
}

void put(Writer& w, const Give& m) {
    w.u8(m.from);
    w.u8(m.to);
    w.str(m.item);
    w.u16(m.count);
    w.u8(m.back ? 1 : 0);
}
Give get_give(Reader& r) {
    Give m;
    m.from = r.u8();
    m.to = r.u8();
    m.item = r.str(kIdMax);
    m.count = r.u16();
    const std::uint8_t back = r.u8();
    m.back = back == 1;
    if (back > 1 || m.from >= kMaxPlayers || m.to >= kMaxPlayers || m.from == m.to || m.item.empty() || m.count == 0 ||
        m.count > 999) {
        r.fail();
    }
    return m;
}

void put(Writer& w, const Pickup& m) {
    w.u8(m.player);
    w.str(m.item);
    w.varint(m.flag);
    w.u8(static_cast<std::uint8_t>(m.stage));
    w.str(m.map);
    w.i32(m.x);
    w.i32(m.y);
    w.i32(m.z);
}
Pickup get_pickup(Reader& r) {
    Pickup m;
    m.player = r.u8();
    m.item = r.str(kIdMax);
    const std::uint64_t flag = r.varint();
    const std::uint8_t stage = r.u8();
    m.map = r.str(kNameMax);
    m.x = r.i32();
    m.y = r.i32();
    m.z = r.i32();
    if (m.player >= kMaxPlayers || flag >= kMaxFlag || m.item.empty() || stage > 4 || m.map.empty()) r.fail();
    m.flag = static_cast<std::uint32_t>(flag);
    m.stage = static_cast<PickupStage>(stage);
    return m;
}

void put(Writer& w, const MapChange& m) {
    w.str(m.map);
    w.u32(m.snapshot_blob);
    w.i32(m.x);
    w.i32(m.z);
    w.i16(m.yaw);
}
MapChange get_map_change(Reader& r) {
    MapChange m;
    m.map = r.str(kNameMax);
    m.snapshot_blob = r.u32();
    m.x = r.i32();
    m.z = r.i32();
    m.yaw = r.i16();
    if (m.map.empty()) r.fail();
    return m;
}

void put(Writer& w, const EventStart& m) {
    w.str(m.map);
    w.u16(m.event);
    w.str(m.handler);
    w.u8(m.by_player);
}
EventStart get_event_start(Reader& r) {
    EventStart m;
    m.map = r.str(kNameMax);
    m.event = r.u16();
    m.handler = r.str(kIdMax);
    m.by_player = r.u8();
    if (m.map.empty() || (m.by_player >= kMaxPlayers && m.by_player != kSceneSequel) || m.event >= 1024) r.fail();
    return m;
}

void put(Writer& w, const EventEnd& m) {
    w.u16(m.event);
    w.i32(m.x);
    w.i32(m.z);
    w.i16(m.yaw);
}
EventEnd get_event_end(Reader& r) {
    EventEnd m;
    m.event = r.u16();
    m.x = r.i32();
    m.z = r.i32();
    m.yaw = r.i16();
    return m;
}

void put(Writer& w, const EnemyStates& m) {
    w.str(m.map);
    w.varint(m.enemies.size());
    for (const EnemyState& e : m.enemies) {
        w.u8(e.slot);
        w.str(e.chara);
        w.i32(e.x);
        w.i32(e.y);
        w.i32(e.z);
        w.i16(e.yaw);
        w.i32(e.health);
        w.u8(e.control);
        w.u8(e.step);
        w.u8(e.anim_status);
        w.i32(e.anim_time);
        w.u8(e.target);
        w.u8(e.alert ? 1 : 0);
    }
}
EnemyStates get_enemy_states(Reader& r) {
    EnemyStates m;
    m.map = r.str(kNameMax);
    const std::size_t n = r.count(kMaxEnemies, 27);
    for (std::size_t i = 0; i < n && !r.failed(); ++i) {
        EnemyState e;
        e.slot = r.u8();
        e.chara = r.str(kIdMax);
        e.x = r.i32();
        e.y = r.i32();
        e.z = r.i32();
        e.yaw = r.i16();
        e.health = r.i32();
        e.control = r.u8();
        e.step = r.u8();
        e.anim_status = r.u8();
        e.anim_time = r.i32();
        e.target = r.u8();
        const std::uint8_t alert = r.u8();
        e.alert = alert == 1;
        if (alert > 1) r.fail();
        if (e.slot < 1 || e.slot > 120 || e.chara.empty() || e.target >= kMaxPlayers) r.fail();
        m.enemies.push_back(std::move(e));
    }
    return m;
}

void put(Writer& w, const EnemyHit& m) {
    w.u8(m.slot);
    w.str(m.chara);
    w.i32(m.amount);
    w.i32(m.attack);
    w.u8(m.player);
    for (const auto* v : {&m.point, &m.push}) {
        for (const std::int32_t c : *v) w.i32(c);
    }
    w.str(m.map);
}
EnemyHit get_enemy_hit(Reader& r) {
    EnemyHit m;
    m.slot = r.u8();
    m.chara = r.str(kIdMax);
    m.amount = r.i32();
    m.attack = r.i32();
    m.player = r.u8();
    for (auto* v : {&m.point, &m.push}) {
        for (std::int32_t& c : *v) c = r.i32();
    }
    m.map = r.str(kNameMax);
    // A hit is at most a few hundred points of health (Q12); anything more is not a hit of the game.
    if (m.slot < 1 || m.slot > 120 || m.chara.empty() || m.amount < 0 || m.amount > 4096 * 4096 ||
        m.player >= kMaxPlayers || m.attack < 0 || m.attack > 0xFFFF) {
        r.fail();
    }
    return m;
}

void put(Writer& w, const PlayerHit& m) {
    w.u8(m.player);
    w.i32(m.amount);
    w.i32(m.attack);
    w.u8(m.attacker_slot);
    for (const std::int32_t c : m.point) w.i32(c);
}
PlayerHit get_player_hit(Reader& r) {
    PlayerHit m;
    m.player = r.u8();
    m.amount = r.i32();
    m.attack = r.i32();
    m.attacker_slot = r.u8();
    for (std::int32_t& c : m.point) c = r.i32();
    if (m.player >= kMaxPlayers || m.amount < 0 || m.amount > 4096 * 4096 || m.attacker_slot > 120) r.fail();
    return m;
}

void put(Writer& w, const PlayerDown& m) { w.u8(m.player); }
PlayerDown get_player_down(Reader& r) {
    PlayerDown m{r.u8()};
    if (m.player >= kMaxPlayers) r.fail();
    return m;
}

void put(Writer& w, const Revive& m) {
    w.u8(m.player);
    w.i32(m.x);
    w.i32(m.z);
    w.i16(m.yaw);
}
Revive get_revive(Reader& r) {
    Revive m;
    m.player = r.u8();
    m.x = r.i32();
    m.z = r.i32();
    m.yaw = r.i16();
    if (m.player >= kMaxPlayers) r.fail();
    return m;
}

void put(Writer& w, const Checksum& m) {
    w.varint(m.parts.size());
    for (const ChecksumEntry& e : m.parts) {
        w.u8(static_cast<std::uint8_t>(e.part));
        w.u32(e.crc);
    }
}
Checksum get_checksum(Reader& r) {
    Checksum m;
    const std::size_t n = r.count(8, 5);
    for (std::size_t i = 0; i < n && !r.failed(); ++i) {
        ChecksumEntry e;
        const std::uint8_t part = r.u8();
        if (part > static_cast<std::uint8_t>(ChecksumPart::Enemies)) r.fail();
        e.part = static_cast<ChecksumPart>(part);
        e.crc = r.u32();
        m.parts.push_back(e);
    }
    return m;
}

void put(Writer& w, const RepairRequest& m) { w.u8(m.parts); }
RepairRequest get_repair(Reader& r) {
    RepairRequest m{r.u8()};
    if (m.parts == 0 || m.parts > 7) r.fail();
    return m;
}

void put(Writer& w, const Ping& m) { w.u32(m.sent_ms); }
void put(Writer& w, const Pong& m) { w.u32(m.sent_ms); }

void put(Writer& w, const Leave& m) { w.u8(static_cast<std::uint8_t>(m.reason)); }
Leave get_leave(Reader& r) {
    const std::uint8_t reason = r.u8();
    if (reason > static_cast<std::uint8_t>(LeaveReason::Banned)) r.fail();
    return Leave{static_cast<LeaveReason>(reason)};
}

void put(Writer& w, const ModRequest& m) { w.str(m.id); }
ModRequest get_mod_request(Reader& r) {
    ModRequest m{r.str(kIdMax)};
    if (m.id.empty()) r.fail();
    return m;
}

void put(Writer& w, const ModList& m) {
    w.varint(m.mods.size());
    for (const ModOffer& o : m.mods) {
        put(w, o.mod);
        w.u32(o.files);
        w.varint(o.bytes);
    }
}
ModList get_mod_list(Reader& r) {
    ModList m;
    const std::size_t n = r.count(kMaxMods, 38);
    for (std::size_t i = 0; i < n && !r.failed(); ++i) {
        ModOffer o;
        o.mod = get_mod(r);
        o.files = r.u32();
        o.bytes = r.varint();
        m.mods.push_back(std::move(o));
    }
    return m;
}

void put(Writer& w, const Voice& m) {
    w.u8(m.player);
    w.u16(m.voice_sequence);
    w.u8(m.last ? 1 : 0);
    w.blob(m.opus);
}
Voice get_voice(Reader& r) {
    Voice m;
    m.player = r.u8();
    m.voice_sequence = r.u16();
    m.last = get_bool(r);
    m.opus = r.blob(kVoiceMax);
    if (m.player >= kMaxPlayers || (m.opus.empty() && !m.last)) r.fail();
    return m;
}

void put(Writer& w, const Chat& m) {
    w.u8(m.player);
    w.str(m.text);
}
Chat get_chat(Reader& r) {
    Chat m;
    m.player = r.u8();
    m.text = r.str(kChatMax);
    if (m.player >= kMaxPlayers || m.text.empty()) r.fail();
    return m;
}

void put(Writer& w, const Inventory& m) {
    w.u8(m.restore ? 1 : 0);
    w.u8(m.player);
    w.i32(m.health);
    w.varint(m.items.size());
    for (const KitEntry& k : m.items) {
        w.str(k.item);
        w.u16(k.count);
    }
}
Inventory get_inventory(Reader& r) {
    Inventory m;
    m.restore = get_bool(r);
    m.player = r.u8();
    if (m.player >= kMaxPlayers) r.fail();
    m.health = r.i32();
    const std::size_t n = r.count(kMaxKit, 3);
    for (std::size_t i = 0; i < n && !r.failed(); ++i) {
        KitEntry k;
        k.item = r.str(kIdMax);
        k.count = r.u16();
        if (k.item.empty()) r.fail();
        m.items.push_back(std::move(k));
    }
    return m;
}

void put(Writer& w, const MeshPeers& m) {
    w.varint(m.peers.size());
    for (const MeshPeer& p : m.peers) {
        w.u8(p.index);
        w.str(p.id);
    }
}
MeshPeers get_mesh_peers(Reader& r) {
    MeshPeers m;
    const std::size_t n = r.count(kMaxPlayers, 2);
    for (std::size_t i = 0; i < n && !r.failed(); ++i) {
        MeshPeer p;
        p.index = r.u8();
        p.id = r.str(kPeerIdMax);
        if (p.index >= kMaxPlayers || p.id.empty()) r.fail();
        m.peers.push_back(std::move(p));
    }
    return m;
}

void put(Writer& w, const MeshLinks& m) { w.u16(m.players); }
MeshLinks get_mesh_links(Reader& r) { return MeshLinks{r.u16()}; }

void put(Writer& w, const Spectate& m) { w.u8(m.player); }
Spectate get_spectate(Reader& r) {
    Spectate m{r.u8()};
    if (m.player >= kMaxPlayers && m.player != kNobody) r.fail();
    return m;
}

void put(Writer& w, const Watchers& m) { w.u16(m.players); }
Watchers get_watchers(Reader& r) { return Watchers{r.u16()}; }

void put(Writer& w, const CameraView& m) {
    w.u8(m.player);
    w.u32(m.at_ms);
    for (std::int32_t v : m.eye) w.i32(v);
    for (std::int16_t q : m.rotation) w.i16(q);
    w.i16(m.projection);
    w.u8(m.mode);
    w.u16(m.scene_event);
    w.u16(m.scene_pages);
}
CameraView get_camera_view(Reader& r) {
    CameraView m;
    m.player = r.u8();
    m.at_ms = r.u32();
    for (std::int32_t& v : m.eye) v = r.i32();
    for (std::int16_t& q : m.rotation) q = r.i16();
    m.projection = r.i16();
    m.mode = r.u8();
    m.scene_event = r.u16();
    m.scene_pages = r.u16();
    // The modes of engine/coop/shared_view.h: a style of 0..2 and four flag bits.
    if (m.player >= kMaxPlayers || (m.mode & 0x03) > 2 || (m.mode & 0xF0) != 0 || m.projection <= 0) r.fail();
    return m;
}

void put(Writer& w, const CameraCut& m) { put(w, m.view); }
CameraCut get_camera_cut(Reader& r) { return CameraCut{get_camera_view(r)}; }

void put(Writer& w, const SceneSkip& m) {
    w.str(m.map);
    w.u16(m.event);
    w.i32(m.step);
    w.u16(m.page);
}
SceneSkip get_scene_skip(Reader& r) {
    SceneSkip m;
    m.map = r.str(kNameMax);
    m.event = r.u16();
    m.step = r.i32();
    m.page = r.u16();
    if (m.map.empty() || m.event >= 1024) r.fail();
    return m;
}

void put(Writer& w, const Effects& m) {
    w.u8(m.player);
    w.str(m.map);
    w.str(m.weapon_bank);
    w.varint(m.effects.size());
    for (const Effect& e : m.effects) {
        w.u8(static_cast<std::uint8_t>(e.kind));
        switch (e.kind) {
            case EffectKind::Sound:
                w.u16(e.sound);
                w.u8(e.volume);
                w.i8(e.pitch);
                w.u8(e.sound_flags);
                break;
            case EffectKind::Flash:
                w.i32(e.attack);
                w.i16(e.yaw);
                w.i16(e.aim_pitch);
                break;
            case EffectKind::Decal:
                for (const auto* v : {&e.point, &e.direction, &e.origin}) {
                    for (const std::int32_t c : *v) w.i32(c);
                }
                break;
            case EffectKind::Door:
                w.str(e.name);
                break;
        }
    }
}
Effects get_effects(Reader& r) {
    Effects m;
    m.player = r.u8();
    m.map = r.str(kNameMax);
    m.weapon_bank = r.str(kNameMax);
    const std::size_t n = r.count(kMaxEffects, 2);
    for (std::size_t i = 0; i < n && !r.failed(); ++i) {
        Effect e;
        const std::uint8_t kind = r.u8();
        if (kind > 3) {
            r.fail();
            break;
        }
        e.kind = static_cast<EffectKind>(kind);
        switch (e.kind) {
            case EffectKind::Sound:
                e.sound = r.u16();
                e.volume = r.u8();
                e.pitch = r.i8();
                e.sound_flags = r.u8();
                break;
            case EffectKind::Flash:
                e.attack = r.i32();
                e.yaw = r.i16();
                e.aim_pitch = r.i16();
                break;
            case EffectKind::Decal:
                for (auto* v : {&e.point, &e.direction, &e.origin}) {
                    for (std::int32_t& c : *v) c = r.i32();
                }
                break;
            case EffectKind::Door:
                e.name = r.str(2 * kNameMax);  // a mod's sound has its namespace before it
                if (e.name.empty()) r.fail();
                break;
        }
        m.effects.push_back(std::move(e));
    }
    if (m.player >= kMaxPlayers || m.map.empty()) r.fail();
    return m;
}

void put(Writer& w, const Cheat& m) {
    w.u8(static_cast<std::uint8_t>(m.kind));
    w.u8(m.from);
    w.u8(m.to);
    w.str(m.map);
    w.i32(m.x);
    w.i32(m.y);
    w.i32(m.z);
    w.i16(m.yaw);
    w.i32(m.amount);
    w.str(m.item);
}
Cheat get_cheat(Reader& r) {
    Cheat m;
    const std::uint8_t kind = r.u8();
    m.kind = static_cast<CheatKind>(kind);
    m.from = r.u8();
    m.to = r.u8();
    m.map = r.str(kNameMax);
    m.x = r.i32();
    m.y = r.i32();
    m.z = r.i32();
    m.yaw = r.i16();
    m.amount = r.i32();
    m.item = r.str(kIdMax);
    if (kind > static_cast<std::uint8_t>(CheatKind::Give) || m.from >= kMaxPlayers || m.to >= kMaxPlayers) r.fail();
    if (m.kind == CheatKind::Bring && m.map.empty()) r.fail();
    if (m.kind == CheatKind::Health && m.amount <= 0) r.fail();
    if (m.kind == CheatKind::Give && (m.item.empty() || m.amount <= 0 || m.amount > 0xFFFF)) r.fail();
    return m;
}

void put(Writer& w, const Drops& m) {
    w.u8(m.request ? 1 : 0);
    w.str(m.map);
    w.i32(m.x);
    w.i32(m.y);
    w.i32(m.z);
    w.varint(m.items.size());
    for (const DropItem& d : m.items) {
        w.str(d.item);
        w.u16(d.count);
        w.varint(d.flag);
    }
}
Drops get_drops(Reader& r) {
    Drops m;
    m.request = get_bool(r);
    m.map = r.str(kNameMax);
    m.x = r.i32();
    m.y = r.i32();
    m.z = r.i32();
    const std::size_t n = r.count(kItemSlotsMax, 4);
    for (std::size_t i = 0; i < n && !r.failed(); ++i) {
        DropItem d;
        d.item = r.str(kIdMax);
        d.count = r.u16();
        const std::uint64_t flag = r.varint();
        if (d.item.empty() || d.count == 0 || flag >= kMaxFlag || (!m.request && flag == 0)) r.fail();
        d.flag = static_cast<std::uint32_t>(flag);
        m.items.push_back(std::move(d));
    }
    if (m.map.empty()) r.fail();
    return m;
}

Body read_body(MessageType type, Reader& r) {
    switch (type) {
        case MessageType::HostChallenge: return get_host_challenge(r);
        case MessageType::Hello: return get_hello(r);
        case MessageType::Welcome: return get_welcome(r);
        case MessageType::Refuse: return get_refuse(r);
        case MessageType::Lobby: return get_lobby(r);
        case MessageType::Ready: return get_ready(r);
        case MessageType::PickCharacter: return get_pick(r);
        case MessageType::BlobBegin: return get_blob_begin(r);
        case MessageType::BlobChunk: return get_blob_chunk(r);
        case MessageType::Start: return get_start(r);
        case MessageType::PlayerState: return get_player_state(r);
        case MessageType::Flags: return get_flags(r);
        case MessageType::Give: return get_give(r);
        case MessageType::MapChange: return get_map_change(r);
        case MessageType::EventStart: return get_event_start(r);
        case MessageType::EventEnd: return get_event_end(r);
        case MessageType::EnemyStates: return get_enemy_states(r);
        case MessageType::EnemyHit: return get_enemy_hit(r);
        case MessageType::PlayerHit: return get_player_hit(r);
        case MessageType::PlayerDown: return get_player_down(r);
        case MessageType::Revive: return get_revive(r);
        case MessageType::Checksum: return get_checksum(r);
        case MessageType::RepairRequest: return get_repair(r);
        case MessageType::Ping: return Ping{r.u32()};
        case MessageType::Pong: return Pong{r.u32()};
        case MessageType::Leave: return get_leave(r);
        case MessageType::ModRequest: return get_mod_request(r);
        case MessageType::Pickup: return get_pickup(r);
        case MessageType::Voice: return get_voice(r);
        case MessageType::Chat: return get_chat(r);
        case MessageType::Inventory: return get_inventory(r);
        case MessageType::ModList: return get_mod_list(r);
        case MessageType::MeshPeers: return get_mesh_peers(r);
        case MessageType::MeshLinks: return get_mesh_links(r);
        case MessageType::SceneSkip: return get_scene_skip(r);
        case MessageType::Effects: return get_effects(r);
        case MessageType::Rename: return get_rename(r);
        case MessageType::Spectate: return get_spectate(r);
        case MessageType::Watchers: return get_watchers(r);
        case MessageType::CameraView: return get_camera_view(r);
        case MessageType::CameraCut: return get_camera_cut(r);
        case MessageType::Cheat: return get_cheat(r);
        case MessageType::Drops: return get_drops(r);
    }
    r.fail();
    return Ping{};
}

}  // namespace

MessageType type_of(const Body& body) {
    return std::visit(
        [](const auto& b) -> MessageType {
            using T = std::decay_t<decltype(b)>;
            if constexpr (std::is_same_v<T, HostChallenge>) return MessageType::HostChallenge;
            else if constexpr (std::is_same_v<T, Hello>) return MessageType::Hello;
            else if constexpr (std::is_same_v<T, Welcome>) return MessageType::Welcome;
            else if constexpr (std::is_same_v<T, Refuse>) return MessageType::Refuse;
            else if constexpr (std::is_same_v<T, Lobby>) return MessageType::Lobby;
            else if constexpr (std::is_same_v<T, Ready>) return MessageType::Ready;
            else if constexpr (std::is_same_v<T, PickCharacter>) return MessageType::PickCharacter;
            else if constexpr (std::is_same_v<T, BlobBegin>) return MessageType::BlobBegin;
            else if constexpr (std::is_same_v<T, BlobChunk>) return MessageType::BlobChunk;
            else if constexpr (std::is_same_v<T, Start>) return MessageType::Start;
            else if constexpr (std::is_same_v<T, PlayerState>) return MessageType::PlayerState;
            else if constexpr (std::is_same_v<T, Flags>) return MessageType::Flags;
            else if constexpr (std::is_same_v<T, Give>) return MessageType::Give;
            else if constexpr (std::is_same_v<T, MapChange>) return MessageType::MapChange;
            else if constexpr (std::is_same_v<T, EventStart>) return MessageType::EventStart;
            else if constexpr (std::is_same_v<T, EventEnd>) return MessageType::EventEnd;
            else if constexpr (std::is_same_v<T, EnemyStates>) return MessageType::EnemyStates;
            else if constexpr (std::is_same_v<T, EnemyHit>) return MessageType::EnemyHit;
            else if constexpr (std::is_same_v<T, PlayerHit>) return MessageType::PlayerHit;
            else if constexpr (std::is_same_v<T, PlayerDown>) return MessageType::PlayerDown;
            else if constexpr (std::is_same_v<T, Revive>) return MessageType::Revive;
            else if constexpr (std::is_same_v<T, Checksum>) return MessageType::Checksum;
            else if constexpr (std::is_same_v<T, RepairRequest>) return MessageType::RepairRequest;
            else if constexpr (std::is_same_v<T, Ping>) return MessageType::Ping;
            else if constexpr (std::is_same_v<T, Pong>) return MessageType::Pong;
            else if constexpr (std::is_same_v<T, Leave>) return MessageType::Leave;
            else if constexpr (std::is_same_v<T, ModRequest>) return MessageType::ModRequest;
            else if constexpr (std::is_same_v<T, Pickup>) return MessageType::Pickup;
            else if constexpr (std::is_same_v<T, Voice>) return MessageType::Voice;
            else if constexpr (std::is_same_v<T, Chat>) return MessageType::Chat;
            else if constexpr (std::is_same_v<T, Inventory>) return MessageType::Inventory;
            else if constexpr (std::is_same_v<T, ModList>) return MessageType::ModList;
            else if constexpr (std::is_same_v<T, MeshPeers>) return MessageType::MeshPeers;
            else if constexpr (std::is_same_v<T, MeshLinks>) return MessageType::MeshLinks;
            else if constexpr (std::is_same_v<T, SceneSkip>) return MessageType::SceneSkip;
            else if constexpr (std::is_same_v<T, Effects>) return MessageType::Effects;
            else if constexpr (std::is_same_v<T, Rename>) return MessageType::Rename;
            else if constexpr (std::is_same_v<T, Spectate>) return MessageType::Spectate;
            else if constexpr (std::is_same_v<T, Watchers>) return MessageType::Watchers;
            else if constexpr (std::is_same_v<T, CameraView>) return MessageType::CameraView;
            else if constexpr (std::is_same_v<T, CameraCut>) return MessageType::CameraCut;
            else if constexpr (std::is_same_v<T, Cheat>) return MessageType::Cheat;
            else return MessageType::Drops;
        },
        body);
}

bool unreliable(MessageType type) {
    return type == MessageType::PlayerState || type == MessageType::EnemyStates || type == MessageType::Ping ||
           type == MessageType::Pong || type == MessageType::Voice || type == MessageType::CameraView;
}

const char* type_name(MessageType type) {
    switch (type) {
        case MessageType::HostChallenge: return "host_challenge";
        case MessageType::Hello: return "hello";
        case MessageType::Welcome: return "welcome";
        case MessageType::Refuse: return "refuse";
        case MessageType::Lobby: return "lobby";
        case MessageType::Ready: return "ready";
        case MessageType::PickCharacter: return "pick_character";
        case MessageType::BlobBegin: return "blob_begin";
        case MessageType::BlobChunk: return "blob_chunk";
        case MessageType::Start: return "start";
        case MessageType::PlayerState: return "player_state";
        case MessageType::Flags: return "flags";
        case MessageType::Give: return "give";
        case MessageType::MapChange: return "map_change";
        case MessageType::EventStart: return "event_start";
        case MessageType::EventEnd: return "event_end";
        case MessageType::EnemyStates: return "enemy_states";
        case MessageType::EnemyHit: return "enemy_hit";
        case MessageType::PlayerHit: return "player_hit";
        case MessageType::PlayerDown: return "player_down";
        case MessageType::Revive: return "revive";
        case MessageType::Checksum: return "checksum";
        case MessageType::RepairRequest: return "repair_request";
        case MessageType::Ping: return "ping";
        case MessageType::Pong: return "pong";
        case MessageType::Leave: return "leave";
        case MessageType::ModRequest: return "mod_request";
        case MessageType::Pickup: return "pickup";
        case MessageType::Voice: return "voice";
        case MessageType::Chat: return "chat";
        case MessageType::Inventory: return "inventory";
        case MessageType::ModList: return "mod_list";
        case MessageType::MeshPeers: return "mesh_peers";
        case MessageType::MeshLinks: return "mesh_links";
        case MessageType::SceneSkip: return "scene_skip";
        case MessageType::Effects: return "effects";
        case MessageType::Rename: return "rename";
        case MessageType::Spectate: return "spectate";
        case MessageType::Watchers: return "watchers";
        case MessageType::CameraView: return "camera_view";
        case MessageType::CameraCut: return "camera_cut";
        case MessageType::Cheat: return "cheat";
        case MessageType::Drops: return "drops";
    }
    return "unknown";
}

std::vector<std::uint8_t> encode(const Message& message) {
    Writer w;
    w.u8(static_cast<std::uint8_t>(type_of(message.body)));
    w.u16(message.sequence);
    w.u32(message.tick);
    std::visit([&w](const auto& b) { put(w, b); }, message.body);
    return w.take();
}

Result<Message> decode(std::span<const std::uint8_t> bytes, std::size_t channel_limit) {
    using R = Result<Message>;
    if (bytes.size() > channel_limit) {
        return R::fail("message of " + std::to_string(bytes.size()) + " bytes is over the channel's limit");
    }
    if (bytes.size() < kHeaderBytes) {
        return R::fail("message shorter than its header");
    }
    Reader r(bytes);
    const std::uint8_t raw_type = r.u8();
    if (raw_type < static_cast<std::uint8_t>(MessageType::HostChallenge) ||
        raw_type > static_cast<std::uint8_t>(MessageType::Drops)) {
        return R::fail("unknown message type " + std::to_string(raw_type));
    }
    const auto type = static_cast<MessageType>(raw_type);
    if (unreliable(type) && channel_limit > kMaxUnreliableMessage && bytes.size() > kMaxUnreliableMessage) {
        return R::fail(std::string(type_name(type)) + " is larger than an unreliable message may be");
    }
    Message m;
    m.sequence = r.u16();
    m.tick = r.u32();
    m.body = read_body(type, r);
    if (r.failed()) {
        return R::fail(std::string("malformed ") + type_name(type));
    }
    if (!r.at_end()) {
        return R::fail(std::string(type_name(type)) + " has bytes after its last field");
    }
    return R::ok(std::move(m));
}

std::vector<std::uint8_t> handshake_transcript(const HostChallenge& challenge, const Hello& hello) {
    Writer w;
    static constexpr char kLabel[] = "silent-hill-pc multiplayer handshake v1";
    w.str(kLabel);
    put(w, challenge);
    put_hello_fields(w, hello);
    return w.take();
}

bool SequenceWindow::accept(std::uint16_t sequence) {
    if (!have_) {
        have_ = true;
        newest_ = sequence;
        return true;
    }
    const auto ahead = static_cast<std::uint16_t>(sequence - newest_);
    if (ahead == 0 || ahead >= 0x8000) {
        return false;
    }
    newest_ = sequence;
    return true;
}

}  // namespace sh::net
