#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

namespace rpakwav::bounds
{
    // Whole WAVs are decoded/retained in memory by this backend. 64 MiB covers
    // 349 seconds of 48 kHz stereo PCM16, or 174 seconds of stereo PCM/float32.
    // Larger authored music requires a streaming backend, not unchecked resize.
    constexpr std::uint64_t MaxSourceBytes = 64ull << 20;
    constexpr std::uint32_t MaxFlatSources = 1024; // Registered source capacity.
    constexpr std::uint32_t MaxControlTargets = 256; // Registered event capacity.
    constexpr std::uint32_t MaxGroupedSources = 256;
    constexpr std::uint32_t MaxSourceGroups = 16;

    constexpr std::uint32_t FlatEventHeaderBytes = 360;
    constexpr std::uint32_t GroupedEventHeaderBytes = 384;

    enum class Kind { Source, Event };
    inline bool DescriptorSize(Kind kind, std::size_t bytes)
    {
        return kind == Kind::Source ? bytes == 72 : bytes == FlatEventHeaderBytes || bytes == GroupedEventHeaderBytes;
    }
    // AEVT descriptor version 4 carries both of these payload formats.
    inline bool PayloadSize(Kind kind, std::uint32_t version, std::size_t bytes)
    {
        return kind == Kind::Source ? version == 1 && bytes == 72 :
            (version == 4 && bytes == FlatEventHeaderBytes) || (version == 5 && bytes == GroupedEventHeaderBytes);
    }
    inline bool Span(std::uintptr_t base, std::size_t pageBytes,
        std::uintptr_t address, std::size_t bytes, std::size_t* remaining = nullptr)
    {
        if (!base || !address || !bytes || pageBytes > (std::numeric_limits<std::uintptr_t>::max)() - base ||
            address < base || address - base > pageBytes)
            return false;
        const auto available = pageBytes - static_cast<std::size_t>(address - base);
        if (bytes > available) return false;
        if (remaining) *remaining = available;
        return true;
    }
    inline bool ArrayBytes(std::uint64_t count, std::size_t elementBytes,
        std::uint64_t maximumCount, std::size_t& bytes)
    {
        bytes = 0;
        if (!count || count > maximumCount || !elementBytes ||
            count > (std::numeric_limits<std::size_t>::max)() / elementBytes)
            return false;
        bytes = static_cast<std::size_t>(count) * elementBytes;
        return true;
    }
    inline bool Terminated(const void* text, std::size_t available)
    {
        return text && available && std::memchr(text, '\0', available);
    }
    inline bool ReadRange(std::int64_t offset, std::uint64_t bytes, std::uint64_t fileBytes)
    {
        return fileBytes <= static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()) &&
            offset >= 0 && bytes >= 12 && bytes <= MaxSourceBytes &&
            static_cast<std::uint64_t>(offset) <= fileBytes &&
            bytes <= fileBytes - static_cast<std::uint64_t>(offset);
    }
}
