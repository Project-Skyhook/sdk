#pragma once
#include "activity_modifiers.h"
#include <algorithm>
namespace arenas::akimbo
{
// Only the six audited S3 builder callers: each supplies at least 36 words.
// This is the builder's writable OUTPUT, unlike a selector's immutable input.
inline int RewriteNativePairModifierOutput(uint16_t* output, int count,
    uint16_t dual, uint16_t alt, unsigned hand)
{
    constexpr int capacity = 36;
    if (!output || count < 0 || count > capacity) return count;
    std::array<uint16_t,64> scratch{};
    const int used = BuildActivityContext(scratch, output, count, dual, alt, hand, true);
    if (used < 0 || used > capacity) return count;
    std::copy_n(scratch.data(), used, output);
    return used;
}
}
