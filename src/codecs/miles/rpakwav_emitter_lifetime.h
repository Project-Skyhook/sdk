#pragma once
#include <cstdint>
#include <limits>

namespace rpakwav
{
    // Mirrors the native client-only negative-number mapping, after checking
    // both bounds. The serial must come from this physical entity-list slot.
    inline bool ClientEmitterIndex(const int number, const int maxEdicts,
        const int entryCount, int& index)
    {
        if (number == -1 || number < -(maxEdicts - 2) || number >= entryCount)
            return false;
        index = number < -1 ? (maxEdicts - 2) - number : number;
        return index >= 0 && index < entryCount;
    }

    struct EmitterLease
    {
        static constexpr uint32_t invalid = (std::numeric_limits<uint32_t>::max)();
        uint32_t handle = invalid;
        bool expired = false;

        bool Observe(const bool present, const uint32_t current)
        {
            if (expired)
                return false;
            if (!present || current == invalid || (handle != invalid && handle != current))
            {
                expired = true;
                return false;
            }
            handle = current;
            return true;
        }
    };
}
