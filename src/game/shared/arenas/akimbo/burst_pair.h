#pragma once

#include <cmath>

namespace arenas::akimbo
{
struct BurstProgress
{
    int count[2]{}, index[2]{}, clip[2]{};
    float lastAttack[2]{};
};

// The input owner has one two-round queue. A routed mate is a one-round
// endpoint; only a confirmed cartridge fired by it can advance that queue.
inline bool CanCreditRoutedMate(const BurstProgress& before)
{
    return before.count[0] == 2 && before.count[1] == 1 &&
        before.index[0] == 1 &&
        before.index[1] == 0 && before.clip[0] >= 0 && before.clip[1] > 0 &&
        std::isfinite(before.lastAttack[0]) && std::isfinite(before.lastAttack[1]);
}

inline bool CreditRoutedMate(const BurstProgress& before,
    const BurstProgress& after, int& nextMainIndex)
{
    if (!CanCreditRoutedMate(before) ||
        after.count[0] != before.count[0] || after.count[1] != before.count[1] ||
        after.index[0] != before.index[0] || after.index[1] != 1 ||
        after.clip[0] != before.clip[0] || after.clip[1] != before.clip[1] - 1 ||
        after.lastAttack[0] != before.lastAttack[0] ||
        !std::isfinite(after.lastAttack[1]) || after.lastAttack[1] <= before.lastAttack[1])
        return false;
    nextMainIndex = before.index[0] + 1;
    return true;
}
}
