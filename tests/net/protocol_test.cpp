// The multiplayer protocol (net/protocol): every message reads back as written, the header and limits hold,
// malformed, truncated, oversized and unknown messages are refused, the newest-wins filter of the unreliable channel
// keeps order across the sequence's wrap, the room code and its key behave as docs/coop/security.md says, and the
// simulated bad network holds and drops what it should.

#include <cstdint>
#include <string>
#include <vector>

#include "net/discovery/lan_discovery.h"
#include "net/protocol/messages.h"
#include "net/protocol/wire.h"
#include "net/transport/netem.h"
#if SH_HAVE_DATACHANNEL
#include "net/crypto/room_key.h"
#include "net/session/net_session.h"
#endif

#include "framework/sh_test.h"

namespace net = sh::net;

namespace {

net::Cheat cheat_of(net::CheatKind kind, std::uint8_t from, std::uint8_t to) {
    net::Cheat c;
    c.kind = kind;
    c.from = from;
    c.to = to;
    return c;
}

net::Message round_trip(const net::Body& body, std::uint16_t sequence = 7, std::uint32_t tick = 1234) {
    net::Message m;
    m.sequence = sequence;
    m.tick = tick;
    m.body = body;
    const std::vector<std::uint8_t> bytes = net::encode(m);
    const sh::Result<net::Message> back = net::decode(bytes);
    SH_CHECK(back);
    return back ? back.value() : net::Message{};
}

net::Hello sample_hello() {
    net::Hello h;
    h.game_version = "1.4.3";
    h.data_hash[0] = 0xAB;
    h.player_name = "Heather";
    h.character = "Cybil";
    h.platform = "linux";
    h.player_id = "0123456789abcdef0123456789abcdef";
    h.client_nonce[3] = 9;
    h.client_fingerprint = "sha-256 AA:BB";
    h.mods.push_back({"example_mod", "1.0.0", {}});
    h.mac[31] = 1;
    return h;
}

}  // namespace

SH_TEST(net_varints_and_strings_read_back) {
    net::Writer w;
    w.varint(0);
    w.varint(127);
    w.varint(128);
    w.varint(0xFFFFFFFFFFFFFFFFull);
    w.svarint(-1);
    w.svarint(-1000000);
    w.str("Café");
    w.i32(-5);
    const std::vector<std::uint8_t> bytes = w.take();
    net::Reader r(bytes);
    SH_CHECK(r.varint() == 0);
    SH_CHECK(r.varint() == 127);
    SH_CHECK(r.varint() == 128);
    SH_CHECK(r.varint() == 0xFFFFFFFFFFFFFFFFull);
    SH_CHECK(r.svarint() == -1);
    SH_CHECK(r.svarint() == -1000000);
    SH_CHECK(r.str(16) == "Café");
    SH_CHECK(r.i32() == -5);
    SH_CHECK(r.at_end());
}

SH_TEST(net_fixed_byte_order_is_little_endian) {
    net::Writer w;
    w.u32(0x11223344u);
    w.u16(0xA1B2);
    const std::vector<std::uint8_t> want = {0x44, 0x33, 0x22, 0x11, 0xB2, 0xA1};
    SH_CHECK(w.bytes() == want);
}

SH_TEST(net_reader_refuses_overruns_and_bad_text) {
    const std::vector<std::uint8_t> short_bytes = {0x05, 'a', 'b'};
    net::Reader r(short_bytes);
    SH_CHECK(r.str(64).empty());
    SH_CHECK(r.failed());
    SH_CHECK(r.u32() == 0);  // values after a failure are zero

    const std::vector<std::uint8_t> control = {0x02, 'a', 0x01};
    net::Reader r2(control);
    r2.str(64);
    SH_CHECK(r2.failed());

    const std::vector<std::uint8_t> overlong = {0x02, 0xC0, 0x80};  // an overlong NUL
    net::Reader r3(overlong);
    r3.str(64);
    SH_CHECK(r3.failed());

    const std::vector<std::uint8_t> too_long = {0x04, 'a', 'b', 'c', 'd'};
    net::Reader r4(too_long);
    r4.str(3);
    SH_CHECK(r4.failed());

    // A count larger than the rest of the buffer could hold is refused before anything is allocated.
    const std::vector<std::uint8_t> huge_count = {0xFF, 0xFF, 0x03};
    net::Reader r5(huge_count);
    SH_CHECK(r5.count(1000000, 4) == 0);
    SH_CHECK(r5.failed());

    SH_CHECK(net::valid_text("Гарри"));
    SH_CHECK(!net::valid_text(std::string("a\0b", 3)));
}

SH_TEST(net_every_message_reads_back) {
    SH_CHECK(std::get<net::Hello>(round_trip(sample_hello()).body) == sample_hello());

    net::HostChallenge c;
    c.game_version = "1.4.3";
    c.lobby_id = "direct";
    c.host_nonce[0] = 1;
    c.host_fingerprint = "sha-256 01:02";
    SH_CHECK(std::get<net::HostChallenge>(round_trip(c).body) == c);

    net::Welcome w;
    w.player_index = 2;
    w.max_players = 4;
    w.character = "Lisa";
    SH_CHECK(std::get<net::Welcome>(round_trip(w).body) == w);

    net::Lobby lobby;
    lobby.players.push_back({0, "Host", "Harry", true, 0});
    lobby.players.push_back({1, "Join", "Cybil", false, 42});
    lobby.difficulty = 1;
    lobby.story = "cybil_story:main";
    lobby.room_name = "Toluca Lake";
    SH_CHECK(std::get<net::Lobby>(round_trip(lobby).body) == lobby);
    // The host sends a player away: kicked or banned, and a banned one is refused on his way back.
    SH_CHECK(std::get<net::Leave>(round_trip(net::Leave{net::LeaveReason::Banned}).body).reason ==
             net::LeaveReason::Banned);
    SH_CHECK(std::get<net::Refuse>(round_trip(net::Refuse{net::RefuseReason::Banned, ""}).body).reason ==
             net::RefuseReason::Banned);

    net::PlayerState ps;
    ps.player = 1;
    ps.map = "map0_s01";
    ps.x = -409600;
    ps.y = -6553;
    ps.z = 1103872;
    ps.yaw = 2048;
    ps.health = 409600;
    ps.flags = net::player_flag::kVisible | net::player_flag::kFlashlight;
    ps.pose_count = net::kPoseBones;
    ps.pose[5].rotation = {100, -200, 300, 16000};
    ps.pose[5].offset = {-3, 4, 5};
    ps.held = "silenthill:HuntingRifle";
    ps.paper_map = 11;
    net::Message m;
    m.body = ps;
    SH_CHECK(net::encode(m).size() <= net::kMaxUnreliableMessage);
    SH_CHECK(std::get<net::PlayerState>(round_trip(ps).body) == ps);

    net::Inventory inv;
    inv.player = 2;
    inv.health = 409600;
    inv.items = {{"silenthill:Handgun", 1}, {"silenthill:HealthDrink", 3}};
    SH_CHECK(std::get<net::Inventory>(round_trip(inv).body) == inv);

    net::Flags f;
    f.changes = {{5, true}, {1663, false}};
    SH_CHECK(std::get<net::Flags>(round_trip(f).body) == f);
    net::Flags full;
    full.full = true;
    full.words = {0xFFFFFFFFu, 0, 7};
    SH_CHECK(std::get<net::Flags>(round_trip(full).body) == full);
    // A full set carries the flags each player keeps for himself after its words.
    full.changes = {{35, true, true}, {36, true, true}};
    SH_CHECK(std::get<net::Flags>(round_trip(full).body) == full);
    net::Flags own;
    own.changes = {{37, true, true}, {38, false, false}};
    SH_CHECK(std::get<net::Flags>(round_trip(own).body) == own);

    net::Start late;
    late.late = true;
    late.map = "map2_s00";
    late.x = 89292;
    late.z = 231424;
    late.yaw = -1024;
    late.kit = {{"silenthill:Handgun", 15}};
    late.flag_words = {0x80000001u, 0, 0x00040000u};
    late.own_flags = {35, 36, 1663};
    SH_CHECK(std::get<net::Start>(round_trip(late).body) == late);

    SH_CHECK(std::get<net::SceneSkip>(round_trip(net::SceneSkip{"map2_s00", 47, 2}).body) ==
             (net::SceneSkip{"map2_s00", 47, 2}));
    SH_CHECK(std::get<net::SceneSkip>(round_trip(net::SceneSkip{"map0_s01", 3, 14, 6}).body) ==
             (net::SceneSkip{"map0_s01", 3, 14, 6}));
    // An event a player's trigger started, and a scene's second part, which no player's trigger started.
    const net::EventStart by_player{"map7_s03", 8, "Cutscene_IncubusDeath", 2};
    SH_CHECK(std::get<net::EventStart>(round_trip(by_player).body) == by_player);
    const net::EventStart sequel{"map7_s03", 8, "", net::kSceneSequel};
    SH_CHECK(std::get<net::EventStart>(round_trip(sequel).body) == sequel);

    // A partner's shot as the others replay it: its sound, the gun's flash and the mark on the wall.
    net::Effects fx;
    fx.player = 2;
    fx.map = "map2_s00";
    net::Effect sound;
    sound.sound = 1298;
    sound.volume = 128;
    sound.pitch = -3;
    sound.sound_flags = 1;
    net::Effect flash;
    flash.kind = net::EffectKind::Flash;
    flash.attack = 32;
    flash.yaw = -1024;
    flash.aim_pitch = 1100;
    net::Effect decal;
    decal.kind = net::EffectKind::Decal;
    decal.point = {1, -2, 3};
    decal.direction = {40960, 0, -4096};
    decal.origin = {-7, 8, 9};
    fx.weapon_bank = "FUEL";
    net::Effect door;
    door.kind = net::EffectKind::Door;
    door.name = "school_otherworld_door_open";
    fx.effects = {sound, flash, decal, door};
    SH_CHECK(std::get<net::Effects>(round_trip(fx).body) == fx);
    // A door without its sound's name says nothing.
    net::Message no_door;
    fx.effects = {net::Effect{net::EffectKind::Door}};
    no_door.body = fx;
    SH_CHECK(!net::decode(net::encode(no_door)));

    // A partner's hit on a monster and on a player, with where it struck and its knock-back.
    net::EnemyHit eh{4, "Groaner", 40960, 1, 2, {100, -200, 300}, {-4, 5, 6}, "map2_s00"};
    SH_CHECK(std::get<net::EnemyHit>(round_trip(eh).body) == eh);
    net::PlayerHit ph{1, 8192, 0, 2, {7, -8, 9}};
    SH_CHECK(std::get<net::PlayerHit>(round_trip(ph).body) == ph);
    net::Message no_map;
    no_map.body = net::Effects{1, "", {}};
    SH_CHECK(!net::decode(net::encode(no_map)));

    // A nickname changed in the lobby; an empty one is malformed.
    SH_CHECK(std::get<net::Rename>(round_trip(net::Rename{"Lisa"}).body) == net::Rename{"Lisa"});
    net::Message no_name;
    no_name.body = net::Rename{""};
    SH_CHECK(!net::decode(net::encode(no_name)));

    // The lobby's skip and friendly fire, the pages of the paper map, a pickup's ghost.
    net::Lobby ff_lobby;
    ff_lobby.players.push_back({0, "Harry", "Harry", true, 0});
    ff_lobby.skip_mode = net::SkipMode::Anyone;
    ff_lobby.friendly_fire = true;
    ff_lobby.friendly_fire_percent = 250;
    ff_lobby.monster_health_percent = 200;
    ff_lobby.revive_health_percent = 25;
    ff_lobby.pace = {{"cutscene_line_gap_ms", "800"}, {"cd_speed_ps1", "1"}};
    SH_CHECK(std::get<net::Lobby>(round_trip(ff_lobby).body) == ff_lobby);
    // The health after a revive stays within 1 to 100.
    net::Message no_revive;
    ff_lobby.revive_health_percent = 101;
    no_revive.body = ff_lobby;
    SH_CHECK(!net::decode(net::encode(no_revive)));
    ff_lobby.revive_health_percent = 50;
    // The room's percents stay within 1 to 1000.
    net::Message no_health;
    ff_lobby.monster_health_percent = 0;
    no_health.body = ff_lobby;
    SH_CHECK(!net::decode(net::encode(no_health)));
    ff_lobby.monster_health_percent = 100;
    net::Flags pages;
    pages.paper_maps = 0x12u;
    pages.changes = {{40, true, false}};
    pages.enemies_dead = {0xFFFFFFFFu, 0xFFDFFFFFu};
    SH_CHECK(std::get<net::Flags>(round_trip(pages).body) == pages);
    // The saved map variables (since protocol 19): changes, or every element with a repair; an element past any
    // variable's count is refused.
    pages.map_vars = {{0, 0, 3}, {2, 4095, -5}, {65535, 1, 0x7fffffff}};
    SH_CHECK(std::get<net::Flags>(round_trip(pages).body) == pages);
    net::Flags full_vars;
    full_vars.full = true;
    full_vars.words = {1u, 0u};
    full_vars.map_vars = {{0, 0, 5}, {0, 1, 0}};
    SH_CHECK(std::get<net::Flags>(round_trip(full_vars).body) == full_vars);
    net::Message far_element;
    full_vars.map_vars = {{0, 4096, 1}};
    far_element.body = full_vars;
    SH_CHECK(!net::decode(net::encode(far_element)));
    // What a fallen player left: a joiner's request carries no flags, the host's answer one per item.
    net::Drops ask{true, "map2_s00", -409600, 0, 1103872, {{"silenthill:HealthDrink", 3, 0}}};
    SH_CHECK(std::get<net::Drops>(round_trip(ask).body) == ask);
    net::Drops given = ask;
    given.request = false;
    given.items = {{"silenthill:HealthDrink", 3, 1663}, {"silenthill:HandgunBullets", 15, 1662}};
    SH_CHECK(std::get<net::Drops>(round_trip(given).body) == given);
    net::Message no_flag;
    given.items[1].flag = 0;
    no_flag.body = given;
    SH_CHECK(!net::decode(net::encode(no_flag)));
    const net::Pickup held{1, "HealthDrink", 300, net::PickupStage::Holds, "map2_s00", 10, -20, 30};
    SH_CHECK(std::get<net::Pickup>(round_trip(held).body) == held);
    net::Message bad_pickup;
    bad_pickup.body = net::Pickup{1, "HealthDrink", 300, net::PickupStage::Took, "", 0, 0, 0};
    SH_CHECK(!net::decode(net::encode(bad_pickup)));
    // The host's answer to a joiner's Holds: the stages a race of two pickups needs, and nothing past them.
    const net::Pickup refused{2, "HealthDrink", 300, net::PickupStage::Refused, "map2_s00", 0, 0, 0};
    SH_CHECK(std::get<net::Pickup>(round_trip(refused).body) == refused);
    const net::Pickup granted{1, "HealthDrink", 300, net::PickupStage::Granted, "map2_s00", 0, 0, 0};
    SH_CHECK(std::get<net::Pickup>(round_trip(granted).body) == granted);
    bad_pickup.body = net::Pickup{1, "HealthDrink", 300, static_cast<net::PickupStage>(5), "map2_s00", 0, 0, 0};
    SH_CHECK(!net::decode(net::encode(bad_pickup)));

    SH_CHECK(std::get<net::Give>(round_trip(net::Give{1, 0, "HealthDrink", 2}).body) ==
             (net::Give{1, 0, "HealthDrink", 2}));
    SH_CHECK(std::get<net::Give>(round_trip(net::Give{0, 2, "Ampoule", 1, true}).body) ==
             (net::Give{0, 2, "Ampoule", 1, true}));
    net::EnemyStates es;
    es.map = "map0_s01";
    es.enemies.push_back({3, "AirScreamer", 1, 2, 3, 4, 409600, 7, 3, 9, 4096, 1, false});
    es.enemies.push_back({4, "Groaner", -5, 0, 7, -8, 1000, 0, 0, 0, 0, 2, true});
    // The owner's behaviour state a copy may take: a Romper pinning its target (control 10, its clip 34 starting).
    es.enemies.push_back({5, "Romper", 9, -1, 9, 2048, 2048000, 10, 255, 34, 81920, 3, true});
    SH_CHECK(std::get<net::EnemyStates>(round_trip(es).body) == es);
    {
        const net::EnemyStates back = std::get<net::EnemyStates>(round_trip(es).body);
        SH_CHECK(back.enemies[2].control == 10 && back.enemies[2].step == 255 && back.enemies[2].anim_status == 34 &&
                 back.enemies[2].anim_time == 81920);
        // A state cut short (the step and the clip missing) does not decode.
        net::Message cut;
        cut.body = es;
        std::vector<std::uint8_t> bytes = net::encode(cut);
        bytes.resize(bytes.size() - 8);
        SH_CHECK(!net::decode(bytes));
    }
    SH_CHECK(std::get<net::Revive>(round_trip(net::Revive{2, 10, 20, 30}).body) == (net::Revive{2, 10, 20, 30}));
    net::Checksum ck;
    ck.parts.push_back({net::ChecksumPart::Flags, 0xDEADBEEFu});
    SH_CHECK(std::get<net::Checksum>(round_trip(ck).body) == ck);
    net::MeshPeers mesh;
    mesh.peers = {{1, "p-0123456789abcdef"}, {2, "p-fedcba9876543210"}};
    SH_CHECK(std::get<net::MeshPeers>(round_trip(mesh).body) == mesh);
    SH_CHECK(std::get<net::MeshLinks>(round_trip(net::MeshLinks{0b1010}).body) == net::MeshLinks{0b1010});
    SH_CHECK(std::get<net::Spectate>(round_trip(net::Spectate{3}).body) == net::Spectate{3});
    SH_CHECK(std::get<net::Spectate>(round_trip(net::Spectate{}).body).player == net::kNobody);
    SH_CHECK(std::get<net::Watchers>(round_trip(net::Watchers{0b100101}).body) == net::Watchers{0b100101});
    net::CameraView cam;
    cam.player = 2;
    cam.at_ms = 0xFFFFFF00u;
    cam.eye = {-409600, -6553, 1103872};
    cam.rotation = {16000, -200, 3000, -1};
    cam.projection = 320;
    cam.mode = 2 | 4 | 8;
    SH_CHECK(std::get<net::CameraView>(round_trip(cam).body).scene_event == net::kNoScene);
    cam.scene_event = 2;
    cam.scene_pages = 5;
    SH_CHECK(std::get<net::CameraView>(round_trip(cam).body) == cam);
    SH_CHECK(std::get<net::CameraCut>(round_trip(net::CameraCut{cam}).body) == net::CameraCut{cam});
    // The view is small: header, player, clock, eye, rotation, projection, mode, the scene's event and pages.
    net::Message cm;
    cm.body = cam;
    SH_CHECK(net::encode(cm).size() == 7 + 1 + 4 + 12 + 8 + 2 + 1 + 2 + 2);
    // The console's cheats on another player's game: each kind with the fields it uses.
    net::Cheat bring = cheat_of(net::CheatKind::Bring, 1, 2);
    bring.map = "map1_s02";
    bring.x = -409600;
    bring.y = 8192;
    bring.z = 1103872;
    bring.yaw = 1024;
    SH_CHECK(std::get<net::Cheat>(round_trip(bring).body) == bring);
    const net::Cheat kill = cheat_of(net::CheatKind::Kill, 0, 3);
    SH_CHECK(std::get<net::Cheat>(round_trip(kill).body) == kill);
    net::Cheat hp = cheat_of(net::CheatKind::Health, 2, 0);
    hp.amount = 50 * 4096;
    SH_CHECK(std::get<net::Cheat>(round_trip(hp).body) == hp);
    net::Cheat gift = cheat_of(net::CheatKind::Give, 0, 1);
    gift.item = "HealthDrink";
    gift.amount = 3;
    SH_CHECK(std::get<net::Cheat>(round_trip(gift).body) == gift);
    const net::Message header = round_trip(net::Ping{99}, 65535, 0xFFFFFFFFu);
    SH_CHECK(header.sequence == 65535 && header.tick == 0xFFFFFFFFu);
}

SH_TEST(net_malformed_messages_are_refused) {
    net::Message m;
    m.body = sample_hello();
    std::vector<std::uint8_t> bytes = net::encode(m);

    // Every truncation of a valid message is refused.
    for (std::size_t n = 0; n < bytes.size(); ++n) {
        const std::vector<std::uint8_t> cut(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(n));
        SH_CHECK(!net::decode(cut));
    }
    // A byte too many is refused.
    std::vector<std::uint8_t> longer = bytes;
    longer.push_back(0);
    SH_CHECK(!net::decode(longer));
    // An unknown type.
    std::vector<std::uint8_t> unknown = bytes;
    unknown[0] = 200;
    SH_CHECK(!net::decode(unknown));
    // A wrong magic.
    std::vector<std::uint8_t> magic = bytes;
    magic[7] = 'X';
    SH_CHECK(!net::decode(magic));
    // Over the channel's limit.
    SH_CHECK(!net::decode(bytes, 16));

    // Out-of-range fields.
    net::Message bad;
    bad.body = net::Welcome{0, 4, "Harry", {}};  // index 0 is the host's
    SH_CHECK(!net::decode(net::encode(bad)));
    bad.body = net::Welcome{5, 4, "Harry", {}};
    SH_CHECK(!net::decode(net::encode(bad)));
    bad.body = net::Give{1, 1, "HealthDrink", 1};  // to himself
    SH_CHECK(!net::decode(net::encode(bad)));
    bad.body = net::Give{0, 1, "HealthDrink", 0};
    SH_CHECK(!net::decode(net::encode(bad)));
    bad.body = net::EnemyHit{0, "Groaner", 10, 0};  // slot 0 is a player
    SH_CHECK(!net::decode(net::encode(bad)));
    bad.body = net::EventStart{"map7_s03", 8, "", net::kMaxPlayers};  // no such player, and not a scene's sequel
    SH_CHECK(!net::decode(net::encode(bad)));
    bad.body = net::EnemyHit{3, "Groaner", -10, 0};
    SH_CHECK(!net::decode(net::encode(bad)));
    bad.body = net::EnemyHit{3, "Groaner", 10, 0, net::kMaxPlayers};  // no such player
    SH_CHECK(!net::decode(net::encode(bad)));
    bad.body = net::RepairRequest{0};
    SH_CHECK(!net::decode(net::encode(bad)));
    net::PlayerState ps;
    ps.player = net::kMaxPlayers;
    bad.body = ps;
    SH_CHECK(!net::decode(net::encode(bad)));
    net::Flags f;
    f.changes = {{1u << 20, true}};
    bad.body = f;
    SH_CHECK(!net::decode(net::encode(bad)));
    bad.body = net::SceneSkip{"", 3, 0};
    SH_CHECK(!net::decode(net::encode(bad)));
    net::Start start;
    start.own_flags = {1u << 20};
    bad.body = start;
    SH_CHECK(!net::decode(net::encode(bad)));
    bad.body = net::MeshPeers{{{net::kMaxPlayers, "p-1"}}};
    SH_CHECK(!net::decode(net::encode(bad)));
    bad.body = net::MeshPeers{{{1, ""}}};
    SH_CHECK(!net::decode(net::encode(bad)));
    bad.body = net::MeshPeers{{{1, std::string(net::kPeerIdMax + 1, 'p')}}};
    SH_CHECK(!net::decode(net::encode(bad)));
    bad.body = net::Spectate{net::kMaxPlayers};
    SH_CHECK(!net::decode(net::encode(bad)));
    net::CameraView cam;
    cam.projection = 320;
    cam.player = net::kMaxPlayers;
    bad.body = cam;
    SH_CHECK(!net::decode(net::encode(bad)));
    cam.player = 1;
    cam.mode = 3;  // no such camera style
    bad.body = net::CameraCut{cam};
    SH_CHECK(!net::decode(net::encode(bad)));
    cam.mode = 0x10;
    bad.body = cam;
    SH_CHECK(!net::decode(net::encode(bad)));
    cam.mode = 0;
    cam.projection = 0;
    bad.body = cam;
    SH_CHECK(!net::decode(net::encode(bad)));
    // A cheat of an unknown kind, for a player past the limit, or without what its kind needs.
    net::Cheat cheat = cheat_of(net::CheatKind::Kill, 0, 1);
    bad.body = cheat;
    SH_CHECK(net::decode(net::encode(bad)));
    cheat.kind = static_cast<net::CheatKind>(4);
    bad.body = cheat;
    SH_CHECK(!net::decode(net::encode(bad)));
    cheat = cheat_of(net::CheatKind::Kill, 0, net::kMaxPlayers);
    bad.body = cheat;
    SH_CHECK(!net::decode(net::encode(bad)));
    cheat = cheat_of(net::CheatKind::Bring, 0, 1);
    bad.body = cheat;
    SH_CHECK(!net::decode(net::encode(bad)));
    cheat = cheat_of(net::CheatKind::Health, 0, 1);
    bad.body = cheat;
    SH_CHECK(!net::decode(net::encode(bad)));
    cheat = cheat_of(net::CheatKind::Give, 0, 1);
    cheat.amount = 1;
    bad.body = cheat;
    SH_CHECK(!net::decode(net::encode(bad)));
}

SH_TEST(net_sequence_window_keeps_the_newest) {
    net::SequenceWindow w;
    SH_CHECK(w.accept(10));
    SH_CHECK(!w.accept(10));
    SH_CHECK(!w.accept(9));
    SH_CHECK(w.accept(12));
    SH_CHECK(!w.accept(11));
    net::SequenceWindow wrap;
    SH_CHECK(wrap.accept(65534));
    SH_CHECK(wrap.accept(65535));
    SH_CHECK(wrap.accept(0));
    SH_CHECK(wrap.accept(3));
    SH_CHECK(!wrap.accept(65535));
}

SH_TEST(net_channel_types) {
    SH_CHECK(net::unreliable(net::MessageType::PlayerState));
    SH_CHECK(net::unreliable(net::MessageType::EnemyStates));
    SH_CHECK(net::unreliable(net::MessageType::CameraView));
    SH_CHECK(!net::unreliable(net::MessageType::CameraCut));
    SH_CHECK(!net::unreliable(net::MessageType::Spectate));
    SH_CHECK(!net::unreliable(net::MessageType::Watchers));
    SH_CHECK(!net::unreliable(net::MessageType::Flags));
    SH_CHECK(!net::unreliable(net::MessageType::Give));
    SH_CHECK(!net::unreliable(net::MessageType::Cheat));
    SH_CHECK(!net::unreliable(net::MessageType::Drops));
    SH_CHECK(!net::unreliable(net::MessageType::Hello));
}

SH_TEST(net_netem_delays_jitters_and_drops) {
    net::Netem<int> off;
    SH_CHECK(off.push(1, false, 100));
    SH_CHECK(off.take(100).size() == 1);

    net::Netem<int> delay(net::NetemSettings{50, 0, 0});
    delay.push(1, true, 1000);
    delay.push(2, true, 1010);
    SH_CHECK(delay.take(1049).empty());
    SH_CHECK(delay.take(1050) == std::vector<int>{1});
    SH_CHECK(delay.take(1060) == std::vector<int>{2});

    // The reliable channel never reorders, whatever the jitter.
    net::Netem<int> jitter(net::NetemSettings{10, 200, 0}, 5);
    for (int i = 0; i < 100; ++i) jitter.push(i, true, static_cast<std::uint64_t>(i));
    const std::vector<int> got = jitter.take(100000);
    SH_CHECK(got.size() == 100);
    for (std::size_t i = 1; i < got.size(); ++i) SH_CHECK(got[i - 1] < got[i]);

    net::Netem<int> loss(net::NetemSettings{0, 0, 50}, 3);
    int kept = 0;
    for (int i = 0; i < 1000; ++i) kept += loss.push(i, false, 0) ? 1 : 0;
    SH_CHECK(kept > 400 && kept < 600);
    for (int i = 0; i < 100; ++i) SH_CHECK(loss.push(i, true, 0));  // reliable messages are never dropped
}

SH_TEST(net_lan_beacon_reads_back) {
    net::LanGame g;
    g.port = 37017;
    g.name = "Harry's game";
    g.version = "1.4.3";
    g.players = 2;
    g.max_players = 4;
    net::LanGame back;
    SH_CHECK(net::parse_lan_beacon(net::lan_beacon_text(g), back));
    SH_CHECK(back.port == 37017 && back.name == g.name && back.players == 2 && back.max_players == 4);
    SH_CHECK(!net::parse_lan_beacon("{\"game\":\"other\"}", back));
    SH_CHECK(!net::parse_lan_beacon("not json", back));
}

// The browser's ping of a LAN host: the pong answers with the same number and is no longer than the ping.
SH_TEST(net_lan_ping_reads_back) {
    std::uint32_t n = 0;
    bool pong = true;
    const std::string ping = net::lan_ping_text(4000000000u, false);
    SH_CHECK(net::parse_lan_ping(ping, n, pong) && n == 4000000000u && !pong);
    const std::string answer = net::lan_ping_text(n, true);
    SH_CHECK(net::parse_lan_ping(answer, n, pong) && n == 4000000000u && pong);
    SH_CHECK(answer.size() <= ping.size());
    net::LanGame g;
    SH_CHECK(!net::parse_lan_beacon(ping, g));
    SH_CHECK(!net::parse_lan_ping(net::lan_beacon_text(g), n, pong));
    SH_CHECK(!net::parse_lan_ping("{\"game\":\"silent-hill-pc multiplayer\",\"ping\":-1}", n, pong));
}

#if SH_HAVE_DATACHANNEL

SH_TEST(net_room_codes) {
    const std::string code = net::room::new_code();
    SH_CHECK(code.size() == 9);  // 8 symbols and a dash
    const std::optional<std::string> canonical = net::room::normalize_code(code);
    SH_CHECK(canonical && canonical->size() == 8);
    for (const char c : *canonical) SH_CHECK(net::room::kCodeAlphabet.find(c) != std::string_view::npos);
    // Case and separators do not matter.
    std::string typed = code;
    for (char& c : typed) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    SH_CHECK(net::room::normalize_code(typed) == canonical);
    SH_CHECK(net::room::normalize_code(" abcd - 2345 ") == std::optional<std::string>("ABCD2345"));
    SH_CHECK(net::room::group_code("ABCD2345") == "ABCD-2345");
    // Look-alikes are no symbols, and another length is no code.
    SH_CHECK(!net::room::normalize_code("ABCD-2340"));
    SH_CHECK(!net::room::normalize_code("ABCD-234O"));
    SH_CHECK(!net::room::normalize_code("ABCD-2341"));
    SH_CHECK(!net::room::normalize_code("ABCD-234I"));
    SH_CHECK(!net::room::normalize_code("ABCD-234L"));
    SH_CHECK(!net::room::normalize_code("ABCD-234"));
    SH_CHECK(!net::room::normalize_code("ABCD-23456"));
    SH_CHECK(!net::room::normalize_code("ABCD_2345"));
    SH_CHECK(net::room::new_code() != code);
    const std::string pub = *net::room::normalize_code(net::room::new_code());
    SH_CHECK(pub.size() == 8 && net::room::normalize_public_code(pub) == std::optional<std::string>(pub));
    SH_CHECK(net::room::normalize_public_code("ABCDEFGHJKMNPQRSTUVW"));
    SH_CHECK(!net::room::normalize_public_code("abcd2345"));
    SH_CHECK(!net::room::normalize_public_code("ABC2345"));
}

// docs/coop/protocol.md section 6.3: the master's tests check the same values.
SH_TEST(net_room_password_vectors) {
    const std::string salt = "00112233445566778899aabbccddeeff";
    SH_CHECK(net::room::password_verifier("hunter2", salt) ==
             "5a4a20951aeecd1018e769f21f27c716ec9a4b6064bcc88b93f62eb458648a84");
    const net::Digest key = net::room::password_key("hunter2", salt);
    SH_CHECK(net::room::hex(key) == "00e36b7741d5cd39dddcacc300c9597812ad58ae6484f6a17e36b5584a0cdea1");
    SH_CHECK(net::room::lookup_value("ABCD2345") == "d7e7d6967e46fd995ba124d41ab6876152aa13243d26109f03404c1aaf481e2a");
    SH_CHECK(net::room::hex(net::room::room_key("ABCD2345", "l-0123456789abcdef")) ==
             "54191fc39f0d9af142368b761ab1c25dab7dc7d8491bc981f047c7f89a39ab2d");
    SH_CHECK(net::room::hex(net::room::room_key("ABCD2345", key, "l-0123456789abcdef")) ==
             "6c9246244301db8c29d59d498e745517a3eecd3dc03ecdf79e9f686c6679c118");
    SH_CHECK(net::room::clean_password("  hunter2 ") == std::optional<std::string>("hunter2"));
    SH_CHECK(!net::room::clean_password("   "));
    SH_CHECK(!net::room::clean_password(std::string(65, 'x')));
    const std::string fresh = net::room::new_password_salt();
    SH_CHECK(fresh.size() == 32 && fresh != net::room::new_password_salt());
}

SH_TEST(net_room_key_depends_on_code_and_lobby) {
    const std::string code = "ABCDE12345FGHJK67890";
    const net::Digest k1 = net::room::room_key(code, "direct");
    SH_CHECK(k1 == net::room::room_key(code, "direct"));
    SH_CHECK(k1 != net::room::room_key(code, "lobby-2"));
    SH_CHECK(k1 != net::room::room_key("ABCDE12345FGHJK67891", "direct"));
    // The lookup value a master stores is not the key.
    const std::string lookup = net::room::lookup_value(code);
    SH_CHECK(lookup.size() == 64);
    SH_CHECK(lookup != net::room::hex(k1));
    // SHA-256 of nothing, the known value.
    const net::Digest empty = net::room::sha256({});
    SH_CHECK(net::room::hex(empty) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

SH_TEST(net_handshake_mac_binds_everything) {
    net::HostChallenge c;
    c.game_version = "1.4.3";
    c.lobby_id = "direct";
    c.host_fingerprint = "sha-256 01";
    const net::Hello h = sample_hello();
    const net::Digest key = net::room::room_key("ABCDE12345FGHJK67890", "direct");
    const net::Digest mac = net::room::mac(key, "client", net::handshake_transcript(c, h));
    SH_CHECK(net::room::same(mac, net::room::mac(key, "client", net::handshake_transcript(c, h))));
    // Another fingerprint on either side, another label or another key gives another MAC.
    net::Hello other = h;
    other.client_fingerprint = "sha-256 AA:BC";
    SH_CHECK(!net::room::same(mac, net::room::mac(key, "client", net::handshake_transcript(c, other))));
    net::HostChallenge c2 = c;
    c2.host_fingerprint = "sha-256 02";
    SH_CHECK(!net::room::same(mac, net::room::mac(key, "client", net::handshake_transcript(c2, h))));
    SH_CHECK(!net::room::same(mac, net::room::mac(key, "host", net::handshake_transcript(c, h))));
    const net::Digest wrong = net::room::room_key("ABCDE12345FGHJK67891", "direct");
    SH_CHECK(!net::room::same(mac, net::room::mac(wrong, "client", net::handshake_transcript(c, h))));
    // The MAC field itself is not part of what it covers.
    net::Hello with_mac = h;
    with_mac.mac[0] ^= 0xFF;
    SH_CHECK(net::handshake_transcript(c, with_mac) == net::handshake_transcript(c, h));
}

SH_TEST(net_fingerprints_compare_canonically) {
    SH_CHECK(net::canonical_fingerprint("sha-256 AB:cd:EF") == net::canonical_fingerprint("SHA256 abcdef"));
    SH_CHECK(net::canonical_fingerprint("sha-256 AB:CD") != net::canonical_fingerprint("sha-256 AB:CE"));
}

#endif
