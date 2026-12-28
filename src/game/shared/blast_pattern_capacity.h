#pragma once
#include "viewkick_capacity.h"
#include <iterator>

// Blast and viewkick use the same counted table loader convention. Only move
// the blast table. Keep the native 16-pellet records and per-shot limits.
namespace blast_pattern_capacity
{
inline constexpr std::size_t kCapacity = 128;
inline constexpr std::size_t kStride = 0x24 + 16 * 0x10;
inline constexpr std::size_t kStorageSize = kCapacity * kStride;
inline constexpr std::uint32_t kStorageRva = 0xd4e9d60;
inline constexpr std::uint32_t kCountRva = 0xd4e738c;
inline constexpr std::uint32_t kLoadedRva = 0xd4e6fb9;
inline constexpr std::uint32_t kBoundRva = 0x8e0f26;
inline constexpr std::uint32_t kMessageRva = 0x8e10d4;

// Name lookup, loader, then two spread consumers each on client and server.
inline constexpr viewkick_capacity::Reference kReferences[] = {
	{0x8dff69, 0}, {0x8e0f1f, 0}, {0xa49d88, 0}, {0xa52218, 0}, {0x100d685, 0}, {0x1014f78, 0}};
using Edits = std::array<viewkick_capacity::Edit, std::size(kReferences) + 2>;

inline bool VerifyImage(const unsigned char* image, std::size_t size) noexcept
{
	if (!viewkick_capacity::IsSupportedImage(image, size))
		return false;
	constexpr unsigned char registers[] = {0x1d, 0x15, 0x05, 0x05, 0x05, 0x05};
	static_assert(std::size(registers) == std::size(kReferences));
	for (std::size_t i = 0; i < std::size(kReferences); ++i)
	{
		const auto rva = kReferences[i].rva;
		const auto* instruction = image + rva;
		std::int32_t relative;
		std::memcpy(&relative, instruction + 3, sizeof(relative));
		if (instruction[0] != 0x48 || instruction[1] != 0x8d || instruction[2] != registers[i] ||
			rva + 7 + relative != kStorageRva)
			return false;
	}
	// Check the compare, original error branch, record stride and diagnostic.
	constexpr unsigned char bound[] = {0x83, 0xf9, 7, 0x0f, 0x84, 0xa5, 1, 0, 0, 0x4c, 0x69, 0xf9, 0x24, 1, 0, 0};
	constexpr unsigned char message[] = {0x41, 0xb8, 8, 0, 0, 0};
	return !std::memcmp(image + kBoundRva, bound, sizeof(bound)) &&
		!std::memcmp(image + kMessageRva, message, sizeof(message));
}

inline bool IsPristine(const unsigned char* image) noexcept
{
	std::uint32_t count;
	std::memcpy(&count, image + kCountRva, sizeof(count));
	return !count && !image[kLoadedRva];
}

inline bool BuildEdits(const unsigned char* image, unsigned char* storage, Edits& edits) noexcept
{
	return viewkick_capacity::BuildPatternEdits<kCapacity>(image, storage, edits, kReferences, kBoundRva, kMessageRva);
}
}
