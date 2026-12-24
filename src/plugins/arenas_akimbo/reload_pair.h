#pragma once
#include "pair_core.h"

namespace arenas::akimbo
{
// The caller separately validates exact private class, full serial/owner/slot
// identities and real active dual mode before/after the native callback.
inline bool ShouldMirrorReload(const Snapshot& before, const Snapshot& after,
    unsigned hand, bool started, float otherReady)
{
    if (hand > 1 || !started || !Valid(before) || !Valid(after) ||
        before.reloading[hand] || before.reloading[1u - hand] ||
        !after.reloading[hand] || after.reloading[1u - hand] ||
        !std::isfinite(otherReady) || otherReady > after.now + 0.000001f)
        return false;
    const unsigned other = 1u - hand;
    return before.clip[other] < before.capacity[other] &&
        before.capacity[other] == after.capacity[other] &&
        before.clip[other] == after.clip[other];
}
}
