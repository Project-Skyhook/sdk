#pragma once
// Include once after core/stdafx.h; called during normal SDK hook setup.
#include "viewkick_capacity.h"
#include "blast_pattern_capacity.h"

namespace
{
static unsigned char* s_viewkickStorage = nullptr;
static bool s_viewkickCapacityInstalled = false;

// RIP-relative native consumers require storage within signed32-bit reach.
unsigned char* WeaponPattern_AllocateNear(unsigned char* image, std::size_t imageSize, std::size_t storageSize)
{
	SYSTEM_INFO info{};
	GetSystemInfo(&info);
	const auto granularity = static_cast<std::uintptr_t>(info.dwAllocationGranularity);
	const auto base = reinterpret_cast<std::uintptr_t>(image);
	auto candidate = (base + imageSize + granularity - 1) & ~(granularity - 1);
	const auto limit = base + INT32_MAX - storageSize;
	while (candidate < limit)
	{
		MEMORY_BASIC_INFORMATION region{};
		if (!VirtualQuery(reinterpret_cast<void*>(candidate), &region, sizeof(region)))
			break;
		if (region.State == MEM_FREE && region.RegionSize >= storageSize)
		{
			auto* storage = static_cast<unsigned char*>(VirtualAlloc(reinterpret_cast<void*>(candidate),
				storageSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
			if (storage)
				return storage;
		}
		const auto next = reinterpret_cast<std::uintptr_t>(region.BaseAddress) + region.RegionSize;
		if (next <= candidate)
			break;
		candidate = (next + granularity - 1) & ~(granularity - 1);
	}
	return nullptr;
}

// Prepare all affected pages before writing any instruction, then restore access.
template <std::size_t N>
bool WeaponPattern_Apply(unsigned char* image, const std::array<viewkick_capacity::Edit, N>& edits)
{
	struct Page
	{
		unsigned char* address;
		DWORD protection;
	};
	std::array<Page, N> pages{};
	std::size_t count = 0;
	SYSTEM_INFO info{};
	GetSystemInfo(&info);
	const auto pageSize = static_cast<std::uintptr_t>(info.dwPageSize);
	for (const auto& edit : edits)
	{
		auto* page =
			reinterpret_cast<unsigned char*>(reinterpret_cast<std::uintptr_t>(image + edit.rva) & ~(pageSize - 1));
		bool found = false;
		for (std::size_t i = 0; i < count; ++i)
			if (pages[i].address == page)
				found = true;
		if (found)
			continue;
		DWORD oldProtection;
		if (!VirtualProtect(page, pageSize, PAGE_EXECUTE_READWRITE, &oldProtection))
		{
			for (std::size_t i = 0; i < count; ++i)
			{
				DWORD ignored;
				VirtualProtect(pages[i].address, pageSize, pages[i].protection, &ignored);
			}
			return false; // Nothing was written until all pages became writable.
		}
		pages[count++] = {page, oldProtection};
	}
	for (const auto& edit : edits)
		std::memcpy(image + edit.rva, edit.bytes.data(), edit.size);
	for (std::size_t i = 0; i < count; ++i)
	{
		FlushInstructionCache(GetCurrentProcess(), pages[i].address, pageSize);
		DWORD ignored;
		if (!VirtualProtect(pages[i].address, pageSize, pages[i].protection, &ignored))
			Warning(eDLL_T::COMMON, "Weapon pattern storage: code protection restore failed (%lu)\n", GetLastError());
	}
	return true;
}

void ViewkickCapacity_Detour(bool attach)
{
	// This patches native data references only: no call points into the SDK.
	// Keep both allocation and redirects for process lifetime, including SDK
	// detach, because native weapons can retain indices >=32 after shutdown.
	if (!attach || s_viewkickCapacityInstalled)
		return;
	auto* image = reinterpret_cast<unsigned char*>(g_GameDll.GetModuleBase());
	const auto size = g_GameDll.GetModuleSize();
	if (!viewkick_capacity::VerifyImage(image, size))
	{
		Warning(eDLL_T::COMMON, "Viewkick pattern storage: unsupported executable; original limits retained\n");
		return;
	}
	if (!viewkick_capacity::IsPristine(image))
	{
		Warning(eDLL_T::COMMON, "Viewkick pattern storage: late attach refused; restart required\n");
		return;
	}
	auto* storage = WeaponPattern_AllocateNear(image, size, viewkick_capacity::kStorageSize);
	if (!storage)
	{
		Warning(eDLL_T::COMMON, "Viewkick pattern storage allocation failed; original limits retained\n");
		return;
	}
	viewkick_capacity::Edits edits{};
	if (!viewkick_capacity::BuildEdits(image, storage, edits))
	{
		VirtualFree(storage, 0, MEM_RELEASE);
		Warning(eDLL_T::COMMON, "Viewkick pattern storage: allocation outside native address range\n");
		return;
	}
	viewkick_capacity::InitializeStorage(storage, image);
	if (!WeaponPattern_Apply(image, edits))
	{
		VirtualFree(storage, 0, MEM_RELEASE);
		Warning(eDLL_T::COMMON, "Viewkick pattern storage: code access refused; original limits retained\n");
		return;
	}
	s_viewkickStorage = storage;
	s_viewkickCapacityInstalled = true;
	Msg(eDLL_T::COMMON, "Viewkick pattern storage enabled: 128 patterns\n");
}

void BlastPatternCapacity_Detour(bool attach)
{
	// Keep native data alive through SDK detach, like the viewkick table.
	static bool installed = false;
	if (!attach || installed)
		return;
	auto* image = reinterpret_cast<unsigned char*>(g_GameDll.GetModuleBase());
	const auto size = g_GameDll.GetModuleSize();
	if (!blast_pattern_capacity::VerifyImage(image, size) || !blast_pattern_capacity::IsPristine(image))
	{
		Warning(eDLL_T::COMMON, "Blast pattern storage: unsupported image or weapons already loaded\n");
		return;
	}

	// Blast records start zeroed, as provided by VirtualAlloc.
	auto* storage = WeaponPattern_AllocateNear(image, size, blast_pattern_capacity::kStorageSize);
	blast_pattern_capacity::Edits edits{};
	if (!storage || !blast_pattern_capacity::BuildEdits(image, storage, edits) || !WeaponPattern_Apply(image, edits))
	{
		if (storage)
			VirtualFree(storage, 0, MEM_RELEASE);
		Warning(eDLL_T::COMMON, "Blast pattern storage unavailable, original limit retained\n");
		return;
	}
	installed = true;
}
}
