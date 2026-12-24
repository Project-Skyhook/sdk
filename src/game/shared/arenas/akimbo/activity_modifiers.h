#pragma once
#include <array>
#include <cstdint>
namespace arenas::akimbo
{
// Native modifier arrays are transient. Never append into the caller's buffer.
// Return -1 to preserve the original call for any invalid/unrecognized input.
inline int BuildActivityContext(std::array<uint16_t,64>& output, const uint16_t* input,
    int count, uint16_t dual, uint16_t alt, unsigned hand, bool paired)
{
    if (count < 0 || count > 62 || (count && !input) || dual == 0xFFFF ||
        alt == 0xFFFF || dual == alt || hand > 1) return -1;
    int used = 0;
    for (int i = 0; i < count; ++i)
        if (input[i] != dual && input[i] != alt) output[used++] = input[i];
    if (paired) output[used++] = dual;
    if (paired && hand == 1) output[used++] = alt;
    return used;
}
}
