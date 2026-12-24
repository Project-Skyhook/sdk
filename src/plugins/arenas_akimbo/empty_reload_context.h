#pragma once
#include <array>
#include <cstdint>
namespace arenas::akimbo
{
constexpr int nativeEmptyReloadActivity = 607;
inline bool NeedEmptyReloadContext(bool activeValidatedPair, int mode,
    bool mozambique, int activity, int clip, int capacity)
{
    return activeValidatedPair && mode == 0 && mozambique &&
        activity == nativeEmptyReloadActivity && clip == 0 &&
        capacity >= 1 && capacity <= 1024;
}
inline int AppendActivitySymbol(std::array<uint16_t,64>& symbols, int used, uint16_t token)
{
    if (used < 0 || used > 64 || token == 0xFFFF) return -1;
    for (int i=0;i<used;++i) if (symbols[i]==token) return used;
    if (used==64) return -1;
    symbols[used]=token;
    return used+1;
}
}
