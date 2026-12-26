#include "core/stdafx.h"
#include "tier0/commandline.h"
#include "rtech/pak/pakstate.h"
#include "rtech/pak/paktools.h"
#include "host_cmd.h"
#include "common.h"
#include "client/client.h"
#include "networksystem/hostmigration.h"
#ifndef DEDICATED
#include "windows/id3dx.h"
#endif // !DEDICATED

static void DoNothing(){};

#ifndef DEDICATED
//=============================================================================
// Expand the engine's global UIMG (UI Image Atlas) pool from 30 -> 128 slots.
//
// In r5apex.exe (sub_1402f4010), the UIMG pool header at RVA 0x270F4CF0 has a
// fixed capacity of 0x1E (30) entries of 0x48 bytes at RVA 0x270F5060. Exceeding
// 30 loaded UIMG atlases overflows the pool allocator and corrupts minimaps and
// loadscreens. Because image hash-table entries store a uint8_t atlasIndex (0..255),
// relocating the pool array into a nearby VirtualAlloc buffer within +2GB of
// r5apex.exe's image base cleanly raises the cap to 128 atlases.
//=============================================================================
static void* s_pExpandedUimgPool = nullptr;

static void Rui_ExpandUimgPool()
{
	if (s_pExpandedUimgPool)
		return;

	constexpr uint32_t kOldCap      = 0x1E;   // 30 vanilla UIMG slots
	constexpr uint32_t kNewCap      = 128;    // 128 slots (< 255 uint8_t atlasIndex max)
	constexpr uint32_t kElemSize    = 0x48;
	constexpr uint32_t kPoolHdrRva  = 0x270F4CF0;
	constexpr uint32_t kOldArrayRva = 0x270F5060;
	constexpr uint32_t kLeaDispRva  = 0x2F3B21; // lea rax, [rip+disp32] in sub_1402f39c0 (nextIP = 0x2F3B25)

	struct UimgPoolHeader_t
	{
		void*    allocFn;
		void*    freeFn;
		uint32_t freeHead;
		uint32_t freeTail;
		uint32_t elemSize;
		uint32_t capacity;
		void*    basePtr;
		uint32_t allocated;
	};

	const uintptr_t base = g_GameDll.GetModuleBase();
	const uintptr_t oldArrayAddr = base + kOldArrayRva;
	UimgPoolHeader_t* const hdr = reinterpret_cast<UimgPoolHeader_t*>(base + kPoolHdrRva);

	if (hdr->elemSize != kElemSize || hdr->capacity != kOldCap ||
		reinterpret_cast<uintptr_t>(hdr->basePtr) != oldArrayAddr || hdr->allocated != 0)
	{
		Warning(eDLL_T::ENGINE, "Rui_ExpandUimgPool: unexpected pool state (elem=0x%X cap=%u alloc=%u), skipping.\n",
			hdr->elemSize, hdr->capacity, hdr->allocated);
		return;
	}

	// Verify the 1 RIP-relative lea in sub_1402f39c0
	int32_t* const pLeaDisp = reinterpret_cast<int32_t*>(base + kLeaDispRva);
	const uintptr_t leaNextIp = base + kLeaDispRva + 4;
	if (leaNextIp + static_cast<intptr_t>(*pLeaDisp) != oldArrayAddr)
	{
		Warning(eDLL_T::ENGINE, "Rui_ExpandUimgPool: sub_1402f39c0 LEA mismatch, skipping.\n");
		return;
	}

	// All 19 ImageBase-relative disp32 sites referencing g_1670f5060 (+ field offset)
	struct RvaSite_t { uint32_t codeRva; uint32_t fieldOff; };
	static constexpr RvaSite_t kRvaSites[] = {
		{ 0x2F54AE, 0x18 }, { 0x2F54C3, 0x0E }, { 0x2F54D8, 0x20 },
		{ 0x2F5F71, 0x18 }, { 0x2F5F8C, 0x0E }, { 0x2F5F96, 0x20 },
		{ 0x2F61B2, 0x0E }, { 0x2F61C0, 0x18 }, { 0x2F61CC, 0x20 },
		{ 0x2F68E1, 0x00 }, { 0x2F6905, 0x00 }, { 0x2F8198, 0x10 },
		{ 0x2F939D, 0x18 }, { 0x2F93C8, 0x0E }, { 0x2F93DB, 0x20 },
		{ 0x2F97C8, 0x10 }, { 0x2F9BA1, 0x10 }, { 0x2F9FEF, 0x00 },
		{ 0x2FAABB, 0x00 },
	};

	for (const auto& s : kRvaSites)
	{
		const uint32_t cur = *reinterpret_cast<const uint32_t*>(base + s.codeRva);
		if (cur != kOldArrayRva + s.fieldOff)
		{
			Warning(eDLL_T::ENGINE, "Rui_ExpandUimgPool: RVA mismatch at 0x%X (got 0x%X, expected 0x%X), skipping.\n",
				s.codeRva, cur, kOldArrayRva + s.fieldOff);
			return;
		}
	}

	// Allocate 128-entry buffer within positive signed 32-bit RVA of r5apex.exe
	const size_t allocBytes = static_cast<size_t>(kNewCap) * kElemSize;
	uintptr_t probe = (base + static_cast<uintptr_t>(g_GameDll.GetModuleSize()) + 0xFFFFULL) & ~0xFFFFULL;
	const uintptr_t maxProbe = base + 0x7FF00000ULL;
	void* newPool = nullptr;
	while (probe < maxProbe)
	{
		newPool = VirtualAlloc(reinterpret_cast<void*>(probe), allocBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
		if (newPool)
			break;
		probe += 0x10000ULL;
	}
	if (!newPool)
	{
		Warning(eDLL_T::ENGINE, "Rui_ExpandUimgPool: failed to allocate %zu bytes within +2GB of module base.\n", allocBytes);
		return;
	}

	const intptr_t newRvaSigned = reinterpret_cast<uintptr_t>(newPool) - base;
	const intptr_t newLeaDisp   = reinterpret_cast<uintptr_t>(newPool) - leaNextIp;
	if (newRvaSigned <= 0 || newRvaSigned > 0x7FF00000 || newLeaDisp < INT32_MIN || newLeaDisp > INT32_MAX)
	{
		VirtualFree(newPool, 0, MEM_RELEASE);
		Warning(eDLL_T::ENGINE, "Rui_ExpandUimgPool: allocated buffer out of 32-bit displacement range.\n");
		return;
	}
	const uint32_t newArrayRva = static_cast<uint32_t>(newRvaSigned);

	// Initialize free-list links across all 128 slots
	memset(newPool, 0, allocBytes);
	uint8_t* const poolBytes = static_cast<uint8_t*>(newPool);
	for (uint32_t i = 0; i < kNewCap; ++i)
	{
		*reinterpret_cast<uint32_t*>(poolBytes + static_cast<size_t>(i) * kElemSize) = i + 1;
	}

	// Patch all 20 code references in .text
	auto PatchDword = [](uintptr_t addr, uint32_t val) {
		DWORD oldProt = 0;
		VirtualProtect(reinterpret_cast<void*>(addr), sizeof(uint32_t), PAGE_EXECUTE_READWRITE, &oldProt);
		*reinterpret_cast<uint32_t*>(addr) = val;
		VirtualProtect(reinterpret_cast<void*>(addr), sizeof(uint32_t), oldProt, &oldProt);
		FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(addr), sizeof(uint32_t));
	};

	PatchDword(base + kLeaDispRva, static_cast<uint32_t>(static_cast<int32_t>(newLeaDisp)));
	for (const auto& s : kRvaSites)
	{
		PatchDword(base + s.codeRva, newArrayRva + s.fieldOff);
	}

	// Point pool header to expanded 128-slot buffer
	hdr->freeHead  = 0;
	hdr->freeTail  = kNewCap - 1;
	hdr->elemSize  = kElemSize;
	hdr->capacity  = kNewCap;
	hdr->basePtr   = newPool;
	hdr->allocated = 0;

	s_pExpandedUimgPool = newPool;
	Msg(eDLL_T::ENGINE, "Expanded UIMG atlas pool: %u -> %u slots (base=%p, rva=0x%08X, patched %zu refs)\n",
		kOldCap, kNewCap, newPool, newArrayRva, V_ARRAYSIZE(kRvaSites) + 1);
}

static uint64_t Hk_Rui_InitPools()
{
	const uint64_t ret = v_Rui_InitPools();
	Rui_ExpandUimgPool();
	return ret;
}
#endif // !DEDICATED

static const char* const s_paksToLoad[] =
{
	// Used to store assets that must be loaded after common_early.rpak, but
	// before common.rpak is being loaded. One use case is to preserve the
	// fixed linked list structure for the player settings layouts, we must
	// load SDK layouts before common.rpak as the Game DLL expects the linked
	// list to be ordered in a specific manner that is determined by bakery.
	"common_roots.rpak",
#ifndef DEDICATED
	// Used to load UI assets associated with the main menu.
	"ui_mainmenu.rpak",

	// Used to load custom and ported UI. The UI scripts create every menu when
	// they start, which is long before the paks of a level are loaded, so this
	// has to be loaded here and stays loaded until the game closes.
	"ui_sdk.rpak",

	// Unified Skyhook custom UI pak + companion ui_skyhook.dll (Server Browser, Dev Menu, etc.).
	"ui_skyhook.rpak"
#endif // !DEDICATED
};

/*
==================
Host_SetupUIMaterials

 setup and initialize
 UI materials
==================
*/
static void Host_SetupUIMaterials()
{
	// Don't sync during video init as this is where this function is called
	// from. We restore the function pointer after we loaded the pak file.
	void* const oldSyncFn = g_pakGlobals->threadSyncFunc;
	g_pakGlobals->threadSyncFunc = DoNothing;

	for (size_t i = 0; i < V_ARRAYSIZE(s_paksToLoad); i++)
	{
		const char* const pakFileName = s_paksToLoad[i];

		// None of these ship with the retail game.
		if (!Pak_IsOptionalPakInstalled(pakFileName))
			continue;

		// NOTE: make sure to wait for the async load request, as these paks
		// must be loaded before we continue processing anything else.
		const PakHandle_t pakHandle = g_pakLoadApi->LoadAsyncAndWait(pakFileName, AlignedMemAlloc(), 3, DoNothing);

		if (pakHandle == PAK_INVALID_HANDLE)
			Error(eDLL_T::ENGINE, EXIT_FAILURE, "Failed to load pak file '%s'\n", pakFileName);
	}

	g_pakGlobals->threadSyncFunc = oldSyncFn;

	// For dedicated, we shouldn't continue with setting up ui materials.
	// Return out here. This is the only place we can reliably load core
	// paks directly after common_early.rpak and ui.rpak without having
	// the engine do anything in between.
#ifndef DEDICATED
	v_Host_SetupUIMaterials();
#endif // !DEDICATED
}

/*
==================
Host_Shutdown

 shutdown host
 systems
==================
*/
static void Host_Disconnect(bool bShowMainMenu)
{
	if (g_HostMigration.ShouldSuppressLobbyFallback())
	{
		// Keep client off mp_lobby & preserve pinned BSP/GPU world buffers while migrating!
		v_Host_Disconnect(false);
		return;
	}

	v_Host_Disconnect(bShowMainMenu);
}

static void Host_Shutdown()
{
#ifndef DEDICATED
	DirectX_Shutdown();
#endif // DEDICATED
	v_Host_Shutdown();
}

/*
==================
Host_Status_PrintClient

 Print client info 
 to console
==================
*/
static void Host_Status_PrintClient(CClient* client, bool bShowAddress, void (*print) (const char* fmt, ...))
{
	CNetChan* nci = client->GetNetChan();
	const char* state = "challenging";

	if (client->IsActive())
		state = "active";
	else if (client->IsSpawned())
		state = "spawning";
	else if (client->IsConnected())
		state = "connecting";

	if (nci != NULL)
	{
		print("# %hu \"%s\" %llu %s %i %i %s %d\n",
			client->GetHandle(), client->GetServerName(), client->GetNucleusID(), COM_FormatSeconds(static_cast<int>(nci->GetTimeConnected())),
			static_cast<int>(1000.0f * nci->GetAvgLatency(FLOW_OUTGOING)), static_cast<int>(100.0f * nci->GetAvgLoss(FLOW_INCOMING)), state, nci->GetDataRate());

		if (bShowAddress)
		{
			print(" %s\n", nci->GetAddress());
		}
	}
	else
	{
		print("#%2hu \"%s\" %llu %s\n", client->GetHandle(), client->GetServerName(), client->GetNucleusID(), state);
	}

	//print("\n");
}

/*
==================
DFS_InitializeFeatureFlagDefinitions

 Initialize feature
 flag definitions
==================
*/
static bool DFS_InitializeFeatureFlagDefinitions(const char* pszFeatureFlags)
{
	if (CommandLine()->CheckParm("-nodfs"))
		return false;

	return v_DFS_InitializeFeatureFlagDefinitions(pszFeatureFlags);
}

///////////////////////////////////////////////////////////////////////////////
void VHostCmd::Detour(const bool bAttach) const
{
#ifndef DEDICATED
	if (v_Rui_InitPools)
		DetourSetup(&v_Rui_InitPools, &Hk_Rui_InitPools, bAttach);
#endif // !DEDICATED
	DetourSetup(&v_Host_SetupUIMaterials, &Host_SetupUIMaterials, bAttach);
	DetourSetup(&v_Host_Disconnect, &Host_Disconnect, bAttach);
	DetourSetup(&v_Host_Shutdown, &Host_Shutdown, bAttach);
	DetourSetup(&v_Host_Status_PrintClient, &Host_Status_PrintClient, bAttach);
	DetourSetup(&v_DFS_InitializeFeatureFlagDefinitions, &DFS_InitializeFeatureFlagDefinitions, bAttach);
}

///////////////////////////////////////////////////////////////////////////////
EngineParms_t* g_pEngineParms = nullptr;