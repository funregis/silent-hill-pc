// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)

#include "engine/combat/enemy_pack.h"

#include <cstdlib>

namespace sh::combat {

bool EnemyPack::aware(int slot, bool sensed, std::int32_t now, std::int32_t x, std::int32_t z) {
    if (slot < 0 || slot >= kSlots) return sensed;
    Member& self = members_[static_cast<std::size_t>(slot)];
    // The frame count restarts with a screen: memories from before mean nothing then.
    if (self.known && now < self.until - kMemoryFrames) self.known = false;
    self.x = x;
    self.z = z;
    if (sensed) {
        self.known = true;
        self.until = now + kMemoryFrames;
        return true;
    }
    if (self.known && now <= self.until) return true;
    for (int i = 0; i < kSlots; ++i) {
        const Member& other = members_[static_cast<std::size_t>(i)];
        if (i == slot || !other.known || now > other.until || now < other.until - kMemoryFrames) continue;
        const std::int64_t dx = other.x - x, dz = other.z - z;
        if (dx * dx + dz * dz > static_cast<std::int64_t>(kCallRange) * kCallRange) continue;
        // The call is passed on, not renewed: a pack forgets Harry once every one of them has lost him.
        self.known = true;
        self.until = other.until;
        return true;
    }
    return false;
}

}  // namespace sh::combat
