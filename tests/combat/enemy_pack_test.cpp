// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)

#include "framework/sh_test.h"

#include "engine/combat/enemy_pack.h"

using sh::combat::EnemyPack;

namespace {

constexpr std::int32_t kMetre = 4096;

}  // namespace

SH_TEST(enemy_pack_remembers_harry_for_a_while) {
    EnemyPack pack;
    SH_CHECK(!pack.aware(1, false, 10, 0, 0));
    SH_CHECK(pack.aware(1, true, 10, 0, 0));
    SH_CHECK(pack.aware(1, false, 10 + EnemyPack::kMemoryFrames, 0, 0));
    SH_CHECK(!pack.aware(1, false, 11 + EnemyPack::kMemoryFrames, 0, 0));
}

SH_TEST(enemy_pack_calls_the_monsters_within_earshot) {
    EnemyPack pack;
    SH_CHECK(pack.aware(1, true, 100, 0, 0));
    SH_CHECK(pack.aware(2, false, 101, 10 * kMetre, 0));
    SH_CHECK(!pack.aware(3, false, 101, 30 * kMetre, 0));
    // The call ends with the caller's memory, however far it was passed on.
    SH_CHECK(pack.aware(3, false, 102, 20 * kMetre, 0));
    SH_CHECK(!pack.aware(3, false, 101 + EnemyPack::kMemoryFrames, 20 * kMetre, 0));
}

SH_TEST(enemy_pack_forgets_on_a_new_screen) {
    EnemyPack pack;
    SH_CHECK(pack.aware(1, true, 5000, 0, 0));
    SH_CHECK(!pack.aware(1, false, 20, 0, 0));
    SH_CHECK(!pack.aware(2, false, 20, 0, 0));
}
