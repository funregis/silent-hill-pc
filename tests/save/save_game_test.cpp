// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The engine's save game (src/engine/save/save_game.h): the game's running state -> SaveGame -> JSON -> SaveGame ->
// the running state gives the same bytes, over many generated states; an old (format 1) record with its NAME and
// OPTS chunks gives the same state as the running record it was made from; names this build does not know.
#include "framework/sh_test.h"
#include "engine/save/footer_checksum.h"
#include "engine/save/console_records.h"
#include "engine/save/save_file.h"
#include "engine/save/save_game.h"
#include "engine/save/save_store.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace sh::save;

// A build's names: items 1..120 "test:ItemN", every flag bit but each fifth "test:FlagN", maps 0..44 "mapN",
// paper maps 0..23 "PaperN". Strings live in static tables.
const std::vector<std::string>& texts(const char* prefix, int count) {
    static std::vector<std::vector<std::string>> all;
    static std::vector<std::string> prefixes;
    for (std::size_t i = 0; i < prefixes.size(); ++i) {
        if (prefixes[i] == prefix) {
            return all[i];
        }
    }
    std::vector<std::string> out;
    for (int i = 0; i < count; ++i) {
        out.push_back(prefix + std::to_string(i));
    }
    prefixes.emplace_back(prefix);
    all.push_back(std::move(out));
    return all.back();
}

int parse(const char* name, const char* prefix, int count) {
    const std::string s(name), p(prefix);
    if (!s.starts_with(p) || s.size() == p.size()) {
        return -1;
    }
    int n = 0;
    for (std::size_t i = p.size(); i < s.size(); ++i) {
        if (s[i] < '0' || s[i] > '9') {
            return -1;
        }
        n = n * 10 + (s[i] - '0');
    }
    return n < count ? n : -1;
}

NameTable test_names() {
    NameTable t;
    t.item_name = [](int n) -> const char* {
        return n >= 1 && n <= 120 ? texts("test:Item", 121)[n].c_str() : nullptr;
    };
    t.item_number = [](const char* s) {
        const int n = parse(s, "test:Item", 121);
        return n >= 1 ? n : -1;
    };
    t.flag_name = [](int n) -> const char* {
        return n % 5 != 0 && n < 52 * 32 ? texts("test:Flag", 52 * 32)[n].c_str() : nullptr;
    };
    t.flag_number = [](const char* s) {
        const int n = parse(s, "test:Flag", 52 * 32);
        return n >= 0 && n % 5 != 0 ? n : -1;
    };
    t.map_name = [](int n) -> const char* { return n >= 0 && n < 45 ? texts("map", 45)[n].c_str() : nullptr; };
    t.map_number = [](const char* s) { return parse(s, "map", 45); };
    t.paper_map_name = [](int n) -> const char* {
        return n >= 0 && n < 24 ? texts("Paper", 24)[n].c_str() : nullptr;
    };
    t.paper_map_number = [](const char* s) { return parse(s, "Paper", 24); };
    return t;
}

// A running state as the game could hold it: random bytes, with blank and empty slots, untouched enemy words and
// the four padding bytes zero (the game never writes them, and a save does not keep them).
std::vector<std::uint8_t> random_state(std::mt19937& rng) {
    std::uniform_int_distribution<int> byte(0, 255);
    std::vector<std::uint8_t> b(layout::kStateSize);
    for (auto& v : b) {
        v = static_cast<std::uint8_t>(byte(rng));
    }
    for (int slot = 0; slot < layout::kItemSlots; ++slot) {
        const int kind = byte(rng) % 4;
        if (kind == 0) {  // blank
            b[slot * 4] = 0xFF;
            b[slot * 4 + 1] = b[slot * 4 + 2] = 0;
            b[slot * 4 + 3] = 0xFF;
        } else if (kind == 1) {  // empty with a stale count
            b[slot * 4] = 0xFF;
        }
    }
    for (int m = 0; m < layout::kEnemyStateWords; ++m) {
        if (byte(rng) % 2 == 0) {
            for (int i = 0; i < 4; ++i) {
                b[0xB0 + 4 * m + i] = 0xFF;
            }
        }
    }
    b[0xA1] = b[0xA2] = b[0xA3] = b[0x23E] = 0;
    if (byte(rng) % 2 == 0) {
        b[0xA4] = static_cast<std::uint8_t>(byte(rng) % 45);  // a real map
    }
    return b;
}

std::vector<std::uint8_t> random_options(std::mt19937& rng) {
    std::uniform_int_distribution<int> byte(0, 255);
    std::vector<std::uint8_t> b(layout::kOptionsSize);
    for (auto& v : b) {
        v = static_cast<std::uint8_t>(byte(rng));
    }
    b[0x26] = 0;  // unused
    b[0x30] = b[0x31] = b[0x32] = b[0x33] = 0;  // never given a meaning: the settings do not keep them
    return b;
}

fs::path fresh_dir(const char* name) {
    // Per process: test runs started side by side must not clear each other's folders.
    static const unsigned tag = std::random_device{}();
    const fs::path dir = fs::temp_directory_path() / (std::string(name) + "_" + std::to_string(tag));
    // Removed when the test process ends.
    struct Cleanup {
        std::vector<fs::path> dirs;
        ~Cleanup() {
            for (const fs::path& d : dirs) {
                std::error_code e;
                fs::remove_all(d, e);
            }
        }
    };
    static Cleanup cleanup;
    cleanup.dirs.push_back(dir);
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

}  // namespace

// state -> SaveGame -> JSON -> SaveGame -> state, with names and without.
SH_TEST(save_game_live_round_trip_many) {
    std::mt19937 rng(20261116);
    const NameTable named = test_names();
    const NameTable none;
    int same = 0;
    constexpr int kStates = 600;
    for (int i = 0; i < kStates; ++i) {
        const auto state = random_state(rng);
        const auto options = random_options(rng);
        const NameTable& names = (i % 3 == 0) ? none : named;
        SaveGame game = from_live_state(console::decode_save_record(state), names);
        game.options = from_live_options(console::decode_settings(options));
        const std::string text = to_json(game);
        auto back = from_json(text);
        if (!back) {
            SH_CHECK(!"from_json failed");
            break;
        }
        Warnings warnings;
        auto live = to_live_state(back.value(), names, warnings);
        const bool ok = back.value() == game && live && console::encode_save_record(live.value()) == state && warnings.empty() &&
                        back.value().options && console::encode_settings(to_live_options(*back.value().options)) == options &&
                        to_json(back.value()) == text;
        same += ok ? 1 : 0;
    }
    SH_CHECK(same == kStates);
}

// The partners of a shared game's save read back by name; a game alone writes no "partners" key.
SH_TEST(save_game_partners_round_trip) {
    SaveGame game;
    SH_CHECK(to_json(game).find("\"partners\"") == std::string::npos);
    sh::coop::SavedPartner p;
    p.name = "Ana";
    p.character = "Cybil";
    p.health = 4096 * 75;
    p.items = {{"silenthill:Handgun", 15}, {"silenthill:HealthDrink", 2}};
    game.partners.push_back(p);
    const std::string text = to_json(game);
    auto back = from_json(text);
    SH_CHECK(back && back.value().partners == game.partners && to_json(back.value()) == text);
}

// The saved map variables by their storage keys (since the save format 2 itself: an optional key, absent when none).
SH_TEST(save_game_map_vars_round_trip) {
    SaveGame game;
    SH_CHECK(to_json(game).find("\"map_vars\"") == std::string::npos);
    game.map_vars = {{"map2_s00/test", {-7}}, {"mymod:zone_state", {0, 3, 1, 2}}};
    const std::string text = to_json(game);
    SH_CHECK(text.find("\"mymod:zone_state\": [0, 3, 1, 2]") != std::string::npos);
    auto back = from_json(text);
    SH_CHECK(back && back.value().map_vars.size() == 2 && to_json(back.value()) == text);
    for (const auto& [name, values] : game.map_vars) {
        bool found = false;
        for (const auto& [n, v] : back.value().map_vars) found = found || (n == name && v == values);
        SH_CHECK(found);
    }
    std::string bad = text;
    bad.replace(bad.find("[0, 3, 1, 2]"), 12, "[0, \"x\"]");
    SH_CHECK(!from_json(bad));
}

// The names really are names: a named item, flag, map and paper map appear in the text, their numbers do not
// decide anything when another build numbers them differently.
SH_TEST(save_game_names_survive_renumbering) {
    std::vector<std::uint8_t> state(layout::kStateSize, 0);
    for (int slot = 0; slot < layout::kItemSlots; ++slot) {
        state[slot * 4] = 0xFF;
    }
    for (int m = 0; m < layout::kEnemyStateWords; ++m) {
        for (int i = 0; i < 4; ++i) {
            state[0xB0 + 4 * m + i] = 0xFF;
        }
    }
    state[0] = 7;      // slot 0: test:Item7
    state[1] = 15;     // count
    state[0xAA] = 7;   // equipped
    state[0xA4] = 12;  // map12
    state[0xA9] = 3;   // Paper3
    state[0x164] = 1 << 3;  // Paper3 held
    state[0x168] = 1 << 2;  // test:Flag2
    state[0x168 + 1] = 1;   // bit 8: test:Flag8
    state[0xA8] = 11;       // Room302
    const NameTable a = test_names();
    const SaveGame game = from_live_state(console::decode_save_record(state), a);
    const std::string text = to_json(game);
    for (const char* name : {"\"test:Item7\"", "\"map12\"", "\"Paper3\"", "\"test:Flag2\"", "\"test:Flag8\"",
                             "\"Room302\""}) {
        SH_CHECK(text.find(name) != std::string::npos);
    }

    // Another build numbers items and flags one higher.
    NameTable b = a;
    b.item_number = [](const char* s) {
        const int n = test_names().item_number(s);
        return n >= 0 ? n + 1 : -1;
    };
    b.flag_number = [](const char* s) {
        const int n = test_names().flag_number(s);
        return n >= 0 ? n + 1 : -1;
    };
    Warnings warnings;
    auto live = to_live_state(from_json(text).value(), b, warnings);
    SH_CHECK(live && warnings.empty());
    if (live) {
        SH_CHECK(console::encode_save_record(live.value())[0] == 8 && console::encode_save_record(live.value())[1] == 15 && console::encode_save_record(live.value())[0xAA] == 8);
        SH_CHECK(console::encode_save_record(live.value())[0x168] == (1 << 3) && console::encode_save_record(live.value())[0x168 + 1] == (1 << 1));
        SH_CHECK(console::encode_save_record(live.value())[0xA4] == 12 && console::encode_save_record(live.value())[0xA8] == 11);
    }
}

// What a build does not have: an item slot is left blank, a flag is not set, each with a warning; a map it does not
// have stops the load.
SH_TEST(save_game_unknown_names) {
    SaveGame game;
    game.map = Ref::of_name("map3");
    game.location = Ref::of_name("Cafe");
    game.paper_map = Ref::of_name("Paper1");
    game.equipped = Ref::of_name("mod:GoneGun");
    game.items.push_back({0, Ref::of_name("mod:Gone"), 2, 0, 0});
    game.items.push_back({1, Ref::of_name("test:Item5"), 3, 1, 0});
    game.flags = {"mod:GoneFlag", "test:Flag1"};
    const NameTable names = test_names();
    Warnings warnings;
    auto live = to_live_state(game, names, warnings);
    SH_CHECK(live && warnings.size() == 3);
    if (live) {
        SH_CHECK(console::encode_save_record(live.value())[0] == 0xFF && console::encode_save_record(live.value())[1] == 0);  // blank
        SH_CHECK(console::encode_save_record(live.value())[4] == 5 && console::encode_save_record(live.value())[5] == 3 && console::encode_save_record(live.value())[6] == 1);
        SH_CHECK(console::encode_save_record(live.value())[0xAA] == 0);  // nothing equipped
        SH_CHECK(console::encode_save_record(live.value())[0x168] == (1 << 1));
    }
    game.map = Ref::of_name("mod_map");
    SH_CHECK(!to_live_state(game, names, warnings));
}

// Flags beyond the original layout (a mod's): thousands of them, saved by name only; another run that numbers them
// differently reads them back by name, a run without the mod drops them with a warning, and a save of an older build
// that has only bits keeps loading as before.
SH_TEST(save_game_flags_beyond_layout) {
    constexpr int kLayout = 52 * 32;
    constexpr int kModFlags = 2500;
    const auto with_mod = [](int offset) {
        NameTable t = test_names();
        t.flag_name = [offset](int n) -> const char* {
            if (n >= kLayout + offset && n < kLayout + offset + kModFlags)
                return texts("mod:Flag", kModFlags)[n - kLayout - offset].c_str();
            return test_names().flag_name(n);
        };
        t.flag_number = [offset](const char* s) {
            const int n = parse(s, "mod:Flag", kModFlags);
            return n >= 0 ? kLayout + offset + n : test_names().flag_number(s);
        };
        return t;
    };
    std::vector<std::uint8_t> state(layout::kStateSize, 0);
    for (int slot = 0; slot < layout::kItemSlots; ++slot) state[slot * 4] = 0xFF;
    sh::game::SaveRecord r = console::decode_save_record(state);
    r.set_event_flag(2, true);
    int set = 0;
    for (int i = 0; i < kModFlags; i += 3, ++set) r.set_event_flag(kLayout + i, true);
    SH_CHECK(r.event_flag(kLayout + 2499 - 2499 % 3) && !r.event_flag(kLayout + 1));

    const SaveGame game = from_live_state(r, with_mod(0));
    SH_CHECK(static_cast<int>(game.flags.size()) == set + 1);
    for (const int bit : game.flag_bits) SH_CHECK(bit < kLayout);  // a mod's flag never as a number
    const auto back = from_json(to_json(game));
    SH_CHECK(back && back.value() == game);
    if (!back) return;

    Warnings warnings;
    auto live = to_live_state(back.value(), with_mod(7), warnings);
    SH_CHECK(live && warnings.empty());
    if (live) {
        int found = 0;
        for (int i = 0; i < kModFlags; ++i) found += live.value().event_flag(kLayout + 7 + i) ? 1 : 0;
        SH_CHECK(found == set && live.value().event_flag(kLayout + 7) && !live.value().event_flag(kLayout + 8));
        SH_CHECK(live.value().event_flag(2));
    }

    Warnings dropped;
    auto without = to_live_state(back.value(), test_names(), dropped);
    SH_CHECK(without && static_cast<int>(dropped.size()) == set);
    if (without) SH_CHECK(without.value().event_flag(2) && without.value().flag_words() == 52);

    SaveGame old = back.value();
    old.flags.clear();
    old.flag_bits = {2, 3, kLayout + 5};  // an older build's unnamed bits: only the layout's are its flags
    Warnings none;
    auto bits = to_live_state(old, with_mod(0), none);
    SH_CHECK(bits && none.empty());
    if (bits) {
        SH_CHECK(bits.value().event_flag(2) && bits.value().event_flag(3) && !bits.value().event_flag(kLayout + 5));
    }
}

// Saves written before the settings became an engine class carry "reserved" among the options (four bytes the game
// never used): they still read, the same as without it, and a save written now does not carry it.
SH_TEST(save_game_json_reads_old_options) {
    SaveGame game;
    game.map = Ref::of_number(1);
    game.location = Ref::of_number(0);
    game.paper_map = Ref::of_number(0);
    game.equipped = Ref::of_number(0);
    GameOptions options;
    options.bind_enter = 0x40;
    options.brightness = 3;
    options.pal_language = 2;
    game.options = options;
    const std::string text = to_json(game);
    SH_CHECK(text.find("\"reserved\"") == std::string::npos);
    std::string old_text = text;
    const auto at = old_text.find("\"pal_language\"");
    SH_CHECK(at != std::string::npos);
    old_text.insert(at, "\"reserved\": 305419896,\n    ");
    auto old_game = from_json(old_text);
    SH_CHECK(old_game && old_game.value() == game);
}

SH_TEST(save_game_json_rejects_damage) {
    SaveGame game;
    game.map = Ref::of_number(1);
    game.location = Ref::of_number(0);
    game.paper_map = Ref::of_number(0);
    game.equipped = Ref::of_number(0);
    const std::string good = to_json(game);
    SH_CHECK(static_cast<bool>(from_json(good)));
    auto bad = [&](std::string from, std::string to) {
        std::string text = good;
        const auto at = text.find(from);
        SH_CHECK(at != std::string::npos);
        text.replace(at, from.size(), to);
        return !from_json(text);
    };
    SH_CHECK(bad("sh-savegame/2", "sh-savegame/9"));
    SH_CHECK(bad("\"room\": 0", "\"room\": \"x\""));
    SH_CHECK(bad("\"special_items\": 0", "\"special_items\": 32"));
    SH_CHECK(bad("\"save_count\": 0", "\"save_count\": 70000"));
    SH_CHECK(bad("\"difficulty\": \"normal\"", "\"difficulty\": \"brutal\""));
    SH_CHECK(!from_json("{"));
    SH_CHECK(!from_json("[]"));
}

// Old save -> new -> the same state: a format 1 file holding the running record (sealed GAME), its options (sealed
// OPTS) and the NAME chunk an old build wrote reads back as exactly the running state, through the store.
SH_TEST(save_game_old_save_same_state_many) {
    std::mt19937 rng(707);
    const fs::path dir = fresh_dir("sh_save_game_old");
    SaveStore store(dir / ".savegames");
    const NameTable names = test_names();
    store.set_names(names);
    int same = 0;
    constexpr int kSaves = 120;
    for (int i = 1; i <= kSaves; ++i) {
        const auto state = random_state(rng);
        const auto options = random_options(rng);
        std::vector<std::uint8_t> game_record = state;
        game_record.resize(layout::kStateRecord, 0);
        seal(game_record);
        std::vector<std::uint8_t> options_record = options;
        options_record.resize(layout::kOptionsRecord, 0);
        seal(options_record);
        // The NAME chunk of format 1: the slots and flags by name, as the old encoder wrote them.
        std::string names_chunk = R"({"format": "sh-save-names/1", "inventory": [)";
        bool first = true;
        for (int slot = 0; slot < layout::kItemSlots; ++slot) {
            const char* name = names.item_name(state[slot * 4]);
            if (state[slot * 4] == 0xFF || name == nullptr) {
                continue;
            }
            names_chunk += std::string(first ? "" : ", ") + R"({"slot": )" + std::to_string(slot) + R"(, "item": ")" +
                           name + "\"}";
            first = false;
        }
        names_chunk += R"(], "flags": [)";
        first = true;
        for (int bit = 0; bit < 52 * 32; ++bit) {
            const char* name = names.flag_name(bit);
            if (name != nullptr && (state[0x168 + bit / 8] >> (bit % 8) & 1)) {
                names_chunk += std::string(first ? "\"" : ", \"") + name + "\"";
                first = false;
            }
        }
        names_chunk += "]}";

        SaveFile f;
        f.version = 1;
        f.kind = FileKind::Slot;
        SlotSummary summary;
        summary.sequence = i;
        f.put(kTagInfo, encode_summary(summary));
        f.put(kTagGame, game_record);
        f.put(kTagNames, std::vector<std::uint8_t>(names_chunk.begin(), names_chunk.end()));
        f.put(kTagOptions, options_record);
        if (!write_file_atomic(store.save_path(i), encode(f))) {
            break;
        }

        const SlotRead r = store.read(i);
        auto game = from_json(r.record.state);
        Warnings warnings;
        auto live = game ? to_live_state(game.value(), names, warnings) : sh::Result<sh::game::SaveRecord>::fail("");
        const bool ok = r.state == SlotState::Ok && r.warnings.empty() && live && console::encode_save_record(live.value()) == state &&
                        game.value().options && console::encode_settings(to_live_options(*game.value().options)) == options &&
                        game.value() == [&] {
                            SaveGame g = from_live_state(console::decode_save_record(state), names);
                            g.options = from_live_options(console::decode_settings(options));
                            return g;
                        }();
        same += ok ? 1 : 0;

        // Saved again (format 2): still the same state.
        if (ok && i % 10 == 0) {
            SlotRecord again;
            again.summary = r.record.summary;
            again.state = r.record.state;
            SH_CHECK(static_cast<bool>(store.write(i, again)));
            SH_CHECK(store.read(i).record.state == r.record.state);
        }
    }
    SH_CHECK(same == kSaves);
    fs::remove_all(dir);
}

// The drawn maps (config `drawn_map`) go through the save by sheet name; a game without any writes no key, so a save
// made with the option off is as before, and an older save without the key loads with none.
SH_TEST(save_game_drawn_maps_round_trip) {
    std::mt19937 rng(7);
    const NameTable names = test_names();
    SaveGame game = from_live_state(console::decode_save_record(random_state(rng)), names);
    const std::string plain = to_json(game);
    SH_CHECK(plain.find("drawn_maps") == std::string::npos);
    auto plain_back = from_json(plain);
    SH_CHECK(plain_back && plain_back.value().drawn_maps.empty());

    sh::game::DrawnMapSheet sheet;
    sheet.name = "map7_s01";
    // Keys of cells (x, z) with negative coordinates too, a run of three and single cells.
    const auto key = [](std::int32_t x, std::int32_t z) {
        return static_cast<std::int32_t>((static_cast<std::uint32_t>(z) << 16) |
                                         (static_cast<std::uint32_t>(x) & 0xFFFFu));
    };
    sheet.seen = {key(-3, -2), key(-2, -2), key(-1, -2), key(5, -2), key(0, 0), key(7, 300)};
    std::sort(sheet.seen.begin(), sheet.seen.end());
    sheet.rooms = {{4096, -8192, 0, 0, 0}, {409600, 204800, -180224, 430080, 3072}};
    // A room moved off its door keeps the dashed line to it.
    sheet.rooms.push_back({819200, 8192, 61440, -4096, 1024, true, 24576, 22528, 61440, 22528});
    sheet.doors = {{24576, 12288, sh::game::DrawnMapMark::Door},
                   {-4096, 81920, sh::game::DrawnMapMark::Locked},
                   {0, 0, sh::game::DrawnMapMark::Jammed}};
    // Floors: a room on two floors with its height, stairs between them, doors Harry went through.
    sheet.rooms[1].floor = -1;
    sheet.rooms[1].floor_top = 0;
    sheet.rooms[1].has_height = true;
    sheet.rooms[1].height = -5324;
    sheet.rooms[0].has_height = true;  // height 0 is a height too
    sheet.stairs = {{-262144, -241664, -1}};
    sheet.doors[0].went_out = true;
    sheet.doors.push_back({8192, 8192, sh::game::DrawnMapMark::Door, true, true});
    // An island of its own with the doors that placed it; a room of the map's file's island.
    sheet.rooms[2].island = 2;
    sheet.rooms[2].has_doors = true;
    sheet.rooms[2].door_ax = 24576;
    sheet.rooms[2].door_az = -12288;
    sheet.rooms[2].door_bx = 2457600;
    sheet.rooms[2].door_bz = 8192;
    sheet.rooms[0].island = -1;
    game.drawn_maps = {sheet};
    game.drawn_maps.push_back({});
    game.drawn_maps.back().name = "mod:Sheet";
    const std::string text = to_json(game);
    SH_CHECK(text.find("\"sheet\": \"map7_s01\"") != std::string::npos && text.find("\"locked\"") != std::string::npos);
    auto back = from_json(text);
    SH_CHECK(back && back.value() == game);
    Warnings warnings;
    auto live = to_live_state(back.value(), names, warnings);
    SH_CHECK(live && warnings.empty() && live.value().drawn_maps == game.drawn_maps);
    SH_CHECK(from_live_state(live.value(), names).drawn_maps == game.drawn_maps);
    SH_CHECK(to_json(back.value()) == text);
}

// A damaged drawing does not cost the save: the game loads without it and says why.
SH_TEST(save_game_drawn_maps_damaged) {
    std::mt19937 rng(8);
    const NameTable names = test_names();
    SaveGame game = from_live_state(console::decode_save_record(random_state(rng)), names);
    std::string text = to_json(game);
    const std::size_t at = text.find("\"progress\"");
    SH_CHECK(at != std::string::npos);
    text.insert(at, "\"drawn_maps\": [{\"sheet\": \"x\", \"seen\": [1, 2]}],\n  ");
    auto back = from_json(text);
    SH_CHECK(back && back.value().drawn_maps.empty() && !back.value().drawn_maps_dropped.empty());
    Warnings warnings;
    auto live = to_live_state(back.value(), names, warnings);
    SH_CHECK(live && warnings.size() == 1 && live.value().drawn_maps.empty());
}

// Absurd floors and a drawing too large to be real are damage too: dropped, the rest of the save loads.
SH_TEST(save_game_drawn_maps_absurd) {
    std::mt19937 rng(9);
    const NameTable names = test_names();
    SaveGame game = from_live_state(console::decode_save_record(random_state(rng)), names);
    const std::string text = to_json(game);
    const std::size_t at = text.find("\"progress\"");
    SH_CHECK(at != std::string::npos);
    const auto load = [&](const std::string& drawn) {
        std::string t = text;
        t.insert(at, "\"drawn_maps\": [" + drawn + "],\n  ");
        return from_json(t);
    };
    const std::string room = R"({"seed": [0, 0], "offset": [0, 0], "turn": 0, "floor": [%s]})";
    const auto with_floor = [&](const char* floors) {
        std::string r = room;
        r.replace(r.find("%s"), 2, floors);
        return R"({"sheet": "x", "rooms": [)" + r + "]}";
    };
    const auto ok = load(with_floor("-100, 100"));
    SH_CHECK(ok && ok.value().drawn_maps.size() == 1 && ok.value().drawn_maps_dropped.empty());
    for (const char* floors : {"-2147483648, 0", "0, 2147483647", "-101, 0", "0, 101", "-9999999999, 0"}) {
        const auto back = load(with_floor(floors));
        SH_CHECK(back && back.value().drawn_maps.empty() && !back.value().drawn_maps_dropped.empty());
    }
    const auto stairs = load(R"({"sheet": "x", "stairs": [{"at": [0, 0], "floor": -2147483648}]})");
    SH_CHECK(stairs && stairs.value().drawn_maps.empty() && !stairs.value().drawn_maps_dropped.empty());
    // Runs of 65536 samples each, past the limit in all: refused before they are unpacked.
    std::string runs;
    for (int z = 0; z < 80; z++) {
        runs += (z > 0 ? ", " : "") + std::to_string(z) + ", 0, 65536";
    }
    const auto huge = load(R"({"sheet": "x", "seen": [)" + runs + "]}");
    SH_CHECK(huge && huge.value().drawn_maps.empty() && !huge.value().drawn_maps_dropped.empty());
    Warnings warnings;
    auto live = to_live_state(huge.value(), names, warnings);
    SH_CHECK(live && warnings.size() == 1 && live.value().drawn_maps.empty());
}
