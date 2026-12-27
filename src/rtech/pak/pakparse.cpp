//=============================================================================//
//
// Purpose: pak file loading and unloading
//
//=============================================================================//
#include "tier2/zstdutils.h"
#include "codecs/miles/rpakwav_bounds.h"

#include "rtech/ipakfile.h"
#include "rtech/rui/rtk.h"
#include "rtech/async/asyncio.h"

#include "paktools.h"
#include "pakstate.h"
#include "pakpatch.h"
#include "pakalloc.h"
#include "pakparse.h"
#include "pakdecode.h"
#include "pakstream.h"

#include <vector>
#include <algorithm>

static ConVar pak_debugrelations("pak_debugrelations", "0", FCVAR_DEVELOPMENTONLY | FCVAR_ACCESSIBLE_FROM_THREADS, "Debug RPAK asset dependency resolving");
static ConVar pak_debugchannel("pak_debugchannel", "4", FCVAR_DEVELOPMENTONLY | FCVAR_ACCESSIBLE_FROM_THREADS, "Log RPAK files loaded or unloaded with this channel ID", false, 0.f, false, 0.f, "0 = disabled, -1 = all");

static PakAssetProcessedCallback_t s_pakAssetProcessedCallback = nullptr;

void Pak_SetAssetProcessedCallback(PakAssetProcessedCallback_t callback)
{
    s_pakAssetProcessedCallback = callback;
}

static ConVar pak_opt_trim_stub_pages("pak_opt_trim_stub_pages", "1", FCVAR_RELEASE | FCVAR_ACCESSIBLE_FROM_THREADS, "Dedicated: discard physical RAM for pure client-only (STUB) SF_CPU RPak pages");
static ConVar pak_opt_shared_slabs("pak_opt_shared_slabs", "1", FCVAR_RELEASE | FCVAR_ACCESSIBLE_FROM_THREADS, "Dedicated: share read-only SF_CPU RPak slabs across concurrent r5apex_ds.exe instances");

namespace
{
    static bool Pak_IsDedicatedRuntime()
    {
        static const bool s_isDedicated = (GetModuleHandleW(L"dedicated.dll") != nullptr);
        return s_isDedicated;
    }

    constexpr uint32_t kSharedPakMagic      = 0x4B504853u; // 'SHPK'
    constexpr uint32_t kSharedPakVersion    = 1u;
    constexpr size_t   kSharedCpuDataOffset = 65536;       // 64 KB aligned (satisfies any RPak slab alignment <= 64 KB)
    constexpr size_t   kSharedMinCpuSize    = 256 * 1024;  // share slabs >= 256 KB
    constexpr uint32_t kSharedMaxCpuToHead  = 65536u;

    struct SharedCpuToHead_t
    {
        uint32_t pointerIdx;
        uint32_t targetPageIdx;
        uint32_t targetPageOff;
        uint32_t reserved;
    };

    struct SharedPakCpuHeader_t
    {
        uint32_t magic;
        uint32_t version;
        volatile LONG state; // 0 = building, 1 = ready, 2 = failed
        uint32_t ownerPid;
        uint64_t preferredBaseVA;
        uint64_t cpuSize;
        uint64_t totalSectionSize;
        uint32_t assetCount;
        uint32_t pageCount;
        uint32_t pointerCount;
        uint32_t usesCount;
        uint64_t cpuToHeadOffset;
        uint32_t cpuToHeadCount;
        uint32_t cpuToHeadMax;
        uint64_t cpuUsesOffset;
        uint32_t stubPagesTrimmed4k;
        uint32_t totalCpuPages4k;
    };

    struct PakSharedSlot_t
    {
        bool active = false;
        bool isCreator = false;
        bool isFastReuse = false;
        bool pendingPublish = false;
        DWORD readyTick = 0;
        HANDLE hMap = nullptr;
        uint8_t* viewBase = nullptr;
        uint8_t* cpuDataPtr = nullptr;
        size_t cpuSize = 0;
        size_t totalSectionSize = 0;
        // Joiner decompression scratch buffer (freed as soon as Pak_ProcessAssets finishes)
        char* scratchBuf = nullptr;
        size_t scratchSize = 0;
        // Joiner per-4KB-page COW upgrade state (only touched if CPU->HEAD or REGISTERED CPU uses differ)
        SRWLOCK cowLock = SRWLOCK_INIT;
        std::vector<uint64_t> cowArmedBits;
        uint32_t cowPageCount = 0;
        uint32_t cpuToHeadCursor = 0;
        uint32_t cpuUsesApplied = 0;
        // Non-shared private SF_CPU size (for standalone pak_opt_trim_stub_pages when shared_slabs=0)
        size_t privateCpuSize = 0;
    };

    struct SharedViewRange_t
    {
        volatile LONG64 start;
        volatile LONG64 end;
    };

    static PakSharedSlot_t s_PakSharedSlots[PAK_MAX_LOADED_PAKS];
    static SharedViewRange_t s_SharedViewRanges[PAK_MAX_LOADED_PAKS];
    static PVOID s_pCowVehHandle = nullptr;
    static volatile LONG s_TotalVehCowPages = 0;
    static volatile LONG s_TotalVehNoopSkips = 0;
    struct VehRipStat_t { uintptr_t rip; volatile LONG count; };
    static VehRipStat_t s_VehRipStats[8] = {};

    static void Pak_RecordVehRip(uintptr_t rip)
    {
        for (int k = 0; k < 8; ++k)
        {
            if (s_VehRipStats[k].rip == rip)
            {
                InterlockedIncrement(&s_VehRipStats[k].count);
                return;
            }
            if (s_VehRipStats[k].rip == 0)
            {
                if (InterlockedCompareExchange64(reinterpret_cast<volatile LONG64*>(&s_VehRipStats[k].rip), static_cast<LONG64>(rip), 0) == 0)
                {
                    InterlockedIncrement(&s_VehRipStats[k].count);
                    return;
                }
                if (s_VehRipStats[k].rip == rip)
                {
                    InterlockedIncrement(&s_VehRipStats[k].count);
                    return;
                }
            }
        }
    }

    static LONG CALLBACK Pak_SharedCowVeh(PEXCEPTION_POINTERS ep)
    {
        if (!ep || !ep->ExceptionRecord || !ep->ContextRecord)
            return EXCEPTION_CONTINUE_SEARCH;

        const EXCEPTION_RECORD* er = ep->ExceptionRecord;
        if (er->ExceptionCode != EXCEPTION_ACCESS_VIOLATION ||
            er->NumberParameters < 2 ||
            er->ExceptionInformation[0] != 1) // 1 = write violation
        {
            return EXCEPTION_CONTINUE_SEARCH;
        }

        const uintptr_t faultAddr = static_cast<uintptr_t>(er->ExceptionInformation[1]);
        for (uint32_t i = 0; i < PAK_MAX_LOADED_PAKS; ++i)
        {
            const uintptr_t s = static_cast<uintptr_t>(s_SharedViewRanges[i].start);
            if (!s)
                continue;
            const uintptr_t e = static_cast<uintptr_t>(s_SharedViewRanges[i].end);
            if (faultAddr >= s && faultAddr < e)
            {
                // Check for redundant idempotent stores in CMDLCache::ProcessStudioHdr (sub_1401e7360)
                // when the shared studiohdr_t already holds the identical flags/MDLHandle_t written by Creator.
                CONTEXT* ctx = ep->ContextRecord;
                const uint8_t* rip = reinterpret_cast<const uint8_t*>(ctx->Rip);
                // 81 8B 9C 00 00 00 00 00 10 00 -> or dword ptr [rbx+9Ch], 100000h (10 bytes)
                if (rip[0] == 0x81 && rip[1] == 0x8B &&
                    *reinterpret_cast<const uint32_t*>(rip + 2) == 0x9Cu &&
                    *reinterpret_cast<const uint32_t*>(rip + 6) == 0x00100000u)
                {
                    if ((*reinterpret_cast<const uint32_t*>(faultAddr) & 0x00100000u) != 0)
                    {
                        ctx->Rip += 10;
                        InterlockedIncrement(&s_TotalVehNoopSkips);
                        return EXCEPTION_CONTINUE_EXECUTION;
                    }
                }
                // 89 83 80 01 00 00 -> mov [rbx+180h], eax (6 bytes, surfacepropLookup in sub_1401e7360)
                else if (rip[0] == 0x89 && rip[1] == 0x83 &&
                         *reinterpret_cast<const uint32_t*>(rip + 2) == 0x180u)
                {
                    if (*reinterpret_cast<const uint32_t*>(faultAddr) == static_cast<uint32_t>(ctx->Rax))
                    {
                        ctx->Rip += 6;
                        InterlockedIncrement(&s_TotalVehNoopSkips);
                        return EXCEPTION_CONTINUE_EXECUTION;
                    }
                }
                // 89 87 AC 00 00 00 -> mov [rdi+0ACh], eax (6 bytes, bone surfacepropLookup in sub_1401e7360)
                else if (rip[0] == 0x89 && rip[1] == 0x87 &&
                         *reinterpret_cast<const uint32_t*>(rip + 2) == 0xACu)
                {
                    if (*reinterpret_cast<const uint32_t*>(faultAddr) == static_cast<uint32_t>(ctx->Rax))
                    {
                        ctx->Rip += 6;
                        InterlockedIncrement(&s_TotalVehNoopSkips);
                        return EXCEPTION_CONTINUE_EXECUTION;
                    }
                }
                // 89 83 60 01 00 00 -> mov [rbx+160h], eax (6 bytes)
                else if (rip[0] == 0x89 && rip[1] == 0x83 &&
                         *reinterpret_cast<const uint32_t*>(rip + 2) == 0x160u)
                {
                    if (*reinterpret_cast<const uint32_t*>(faultAddr) == static_cast<uint32_t>(ctx->Rax))
                    {
                        ctx->Rip += 6;
                        InterlockedIncrement(&s_TotalVehNoopSkips);
                        return EXCEPTION_CONTINUE_EXECUTION;
                    }
                }
                // 89 84 32 94 00 00 00 -> mov [rdx+rsi+94h], eax (7 bytes, MergeBones in sub_1401ed180)
                else if (rip[0] == 0x89 && rip[1] == 0x84 && rip[2] == 0x32 &&
                         *reinterpret_cast<const uint32_t*>(rip + 3) == 0x94u)
                {
                    if (*reinterpret_cast<const uint32_t*>(faultAddr) == static_cast<uint32_t>(ctx->Rax))
                    {
                        ctx->Rip += 7;
                        InterlockedIncrement(&s_TotalVehNoopSkips);
                        return EXCEPTION_CONTINUE_EXECUTION;
                    }
                }
                // 89 90 C8 00 00 00 -> mov [rax+0C8h], edx (6 bytes, Studio_SetActivityListVersion in sub_14033e070)
                else if (rip[0] == 0x89 && rip[1] == 0x90 &&
                         *reinterpret_cast<const uint32_t*>(rip + 2) == 0xC8u)
                {
                    if (*reinterpret_cast<const uint32_t*>(faultAddr) == static_cast<uint32_t>(ctx->Rdx))
                    {
                        ctx->Rip += 6;
                        InterlockedIncrement(&s_TotalVehNoopSkips);
                        return EXCEPTION_CONTINUE_EXECUTION;
                    }
                }
                // 89 A8 C8 00 00 00 -> mov [rax+0C8h], ebp (6 bytes, Studio_SetActivityListVersion in sub_14033e070)
                else if (rip[0] == 0x89 && rip[1] == 0xA8 &&
                         *reinterpret_cast<const uint32_t*>(rip + 2) == 0xC8u)
                {
                    if (*reinterpret_cast<const uint32_t*>(faultAddr) == static_cast<uint32_t>(ctx->Rbp))
                    {
                        ctx->Rip += 6;
                        InterlockedIncrement(&s_TotalVehNoopSkips);
                        return EXCEPTION_CONTINUE_EXECUTION;
                    }
                }

                void* pageBase = reinterpret_cast<void*>(faultAddr & ~uintptr_t(4095));
                DWORD oldProt = 0;
                if (VirtualProtect(pageBase, 4096, PAGE_WRITECOPY, &oldProt))
                {
                    Pak_RecordVehRip(ctx->Rip);
                    InterlockedIncrement(&s_TotalVehCowPages);
                    return EXCEPTION_CONTINUE_EXECUTION;
                }
                break;
            }
        }

        return EXCEPTION_CONTINUE_SEARCH;
    }

    static void Pak_EnsureCowVehInstalled()
    {
        if (!s_pCowVehHandle)
        {
            PVOID h = AddVectoredExceptionHandler(1, Pak_SharedCowVeh);
            if (InterlockedCompareExchangePointer(&s_pCowVehHandle, h, nullptr) != nullptr && h)
                RemoveVectoredExceptionHandler(h);
        }
    }

    static void Pak_RegisterSharedViewRange(uint32_t slotIdx, uint8_t* cpuStart, size_t cpuSize)
    {
        Pak_EnsureCowVehInstalled();
        const uintptr_t s = reinterpret_cast<uintptr_t>(cpuStart);
        const uintptr_t e = ALIGN_VALUE(s + cpuSize, 4096ULL);
        InterlockedExchange64(&s_SharedViewRanges[slotIdx].end, static_cast<LONG64>(e));
        InterlockedExchange64(&s_SharedViewRanges[slotIdx].start, static_cast<LONG64>(s));
    }

    static void Pak_UnregisterSharedViewRange(uint32_t slotIdx)
    {
        InterlockedExchange64(&s_SharedViewRanges[slotIdx].start, 0);
        InterlockedExchange64(&s_SharedViewRanges[slotIdx].end, 0);
    }

    using DiscardVirtualMemory_t = DWORD (WINAPI*)(PVOID, SIZE_T);
    static DiscardVirtualMemory_t s_pDiscardVirtualMemory = nullptr;
    static volatile LONG s_bDiscardResolved = 0;

    static void Pak_DiscardPages(void* addr, size_t len)
    {
        if (!addr || len < 4096)
            return;

        if (!InterlockedCompareExchange(&s_bDiscardResolved, 1, 0))
        {
            HMODULE hKernel = GetModuleHandleW(L"kernel32.dll");
            if (hKernel)
                s_pDiscardVirtualMemory = reinterpret_cast<DiscardVirtualMemory_t>(GetProcAddress(hKernel, "DiscardVirtualMemory"));
        }

        if (s_pDiscardVirtualMemory)
        {
            if (s_pDiscardVirtualMemory(addr, len) == ERROR_SUCCESS)
                return;
        }

        VirtualAlloc(addr, len, MEM_RESET, PAGE_READWRITE);
    }

    static uint64_t Pak_HashNameLower64(const char* name)
    {
        uint64_t h = 14695981039346656037ULL;
        if (!name)
            return h;
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(name); *p; ++p)
        {
            unsigned char c = *p;
            if (c >= 'A' && c <= 'Z')
                c = static_cast<unsigned char>(c + ('a' - 'A'));
            h ^= c;
            h *= 1099511628211ULL;
        }
        return h;
    }

    static uintptr_t Pak_ComputeDesiredVA(uint64_t nameHash, uint32_t attempt)
    {
        // 512 MB stride across [0x0000200000000000 .. 0x0000500000000000) -> 98,304 non-overlapping slots
        constexpr uint64_t kBaseVA = 0x0000200000000000ULL;
        constexpr uint64_t kStride = 0x0000000020000000ULL; // 512 MB
        constexpr uint64_t kSlotCount = 0x18000ULL;         // 98,304 slots
        const uint64_t slotIdx = (nameHash + attempt) % kSlotCount;
        return static_cast<uintptr_t>(kBaseVA + slotIdx * kStride);
    }

    constexpr uint32_t Pak_MakeFourCC(char a, char b, char c, char d)
    {
        return static_cast<uint32_t>(static_cast<uint8_t>(a)) |
               (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8) |
               (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16) |
               (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24);
    }

    static bool Pak_IsClientOnlyAssetType(uint32_t magic, const PakAssetBinding_s& binding)
    {
        if (binding.type == PakAssetBinding_s::STUB)
            return true;

        // Pure client-only GPU/shader/texture/UI asset types unused by headless r5apex_ds.exe
        // (matl is intentionally kept live in case physics/collision inspects material metadata)
        switch (magic)
        {
        case Pak_MakeFourCC('t', 'x', 't', 'r'):
        case Pak_MakeFourCC('s', 'h', 'd', 'r'):
        case Pak_MakeFourCC('s', 'h', 'd', 's'):
        case Pak_MakeFourCC('m', 't', '4', 'a'):
        case Pak_MakeFourCC('r', 'p', 's', 'k'):
        case Pak_MakeFourCC('t', 'x', 'l', 's'):
        case Pak_MakeFourCC('h', 's', 'y', 's'):
        case Pak_MakeFourCC('u', 'i', 'm', 'g'):
        case Pak_MakeFourCC('r', 'u', 'i', '_'):
        case Pak_MakeFourCC('f', 'o', 'n', 't'):
            return true;
        default:
            return false;
        }
    }

    static SharedPakCpuHeader_t* Pak_GetSharedHdr(const PakSharedSlot_t& slot)
    {
        return reinterpret_cast<SharedPakCpuHeader_t*>(slot.viewBase);
    }

    static SharedCpuToHead_t* Pak_GetCpuToHeadTable(const PakSharedSlot_t& slot)
    {
        const SharedPakCpuHeader_t* hdr = Pak_GetSharedHdr(slot);
        return reinterpret_cast<SharedCpuToHead_t*>(slot.viewBase + hdr->cpuToHeadOffset);
    }

    static uint64_t* Pak_GetCpuUsesTable(const PakSharedSlot_t& slot)
    {
        const SharedPakCpuHeader_t* hdr = Pak_GetSharedHdr(slot);
        return reinterpret_cast<uint64_t*>(slot.viewBase + hdr->cpuUsesOffset);
    }

    static void Pak_SharedCowWritePtr(PakSharedSlot_t* slot, void** dst, void* val)
    {
        if (*dst == val)
            return;

        const uintptr_t addr = reinterpret_cast<uintptr_t>(dst);
        const uintptr_t base = reinterpret_cast<uintptr_t>(slot->cpuDataPtr);
        if (addr < base || addr + sizeof(void*) > base + slot->cpuSize)
        {
            *dst = val;
            return;
        }

        const size_t p0 = (addr - base) >> 12;
        const size_t p1 = (addr + sizeof(void*) - 1 - base) >> 12;

        auto ensurePageWritable = [slot, base](size_t pageIdx)
        {
            const size_t word = pageIdx >> 6;
            const uint64_t mask = 1ULL << (pageIdx & 63);
            if (word < slot->cowArmedBits.size() && (slot->cowArmedBits[word] & mask))
                return;

            AcquireSRWLockExclusive(&slot->cowLock);
            if (word < slot->cowArmedBits.size() && !(slot->cowArmedBits[word] & mask))
            {
                DWORD oldProt = 0;
                VirtualProtect(reinterpret_cast<void*>(base + (pageIdx << 12)), 4096, PAGE_WRITECOPY, &oldProt);
                slot->cowArmedBits[word] |= mask;
                slot->cowPageCount++;
            }
            ReleaseSRWLockExclusive(&slot->cowLock);
        };

        ensurePageWritable(p0);
        if (p1 != p0)
            ensurePageWritable(p1);

        *dst = val;
    }

    static void Pak_ReleaseSharedSlot(uint32_t slotIdx, PakSharedSlot_t& slot, bool markFailedIfBuilding)
    {
        Pak_UnregisterSharedViewRange(slotIdx);

        if (slot.scratchBuf)
        {
            VirtualFree(slot.scratchBuf, 0, MEM_RELEASE);
            slot.scratchBuf = nullptr;
            slot.scratchSize = 0;
        }

        if (slot.active)
        {
            if (markFailedIfBuilding && slot.isCreator && slot.viewBase)
            {
                SharedPakCpuHeader_t* hdr = Pak_GetSharedHdr(slot);
                if (hdr->state == 0)
                    InterlockedExchange(&hdr->state, 2);
            }

            if (slot.viewBase)
            {
                UnmapViewOfFile(slot.viewBase);
                slot.viewBase = nullptr;
            }

            if (slot.hMap)
            {
                CloseHandle(slot.hMap);
                slot.hMap = nullptr;
            }
        }

        slot.active = false;
        slot.isCreator = false;
        slot.isFastReuse = false;
        slot.pendingPublish = false;
        slot.cpuDataPtr = nullptr;
        slot.cpuSize = 0;
        slot.totalSectionSize = 0;
        slot.cowArmedBits.clear();
        slot.cowArmedBits.shrink_to_fit();
        slot.cowPageCount = 0;
        slot.cpuToHeadCursor = 0;
        slot.cpuUsesApplied = 0;
        slot.privateCpuSize = 0;
    }

    static bool Pak_IsProcessAlive(DWORD pid)
    {
        if (!pid)
            return false;
        HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (!h)
            return (GetLastError() == ERROR_ACCESS_DENIED);
        const DWORD r = WaitForSingleObject(h, 0);
        CloseHandle(h);
        return (r == WAIT_TIMEOUT);
    }

    static bool Pak_TrySetupSharedCpuSlab(
        uint32_t slotIdx,
        PakLoadedInfo_s* loadedInfo,
        PakFile_s* pakFile,
        size_t cpuSize,
        uint32_t cpuAlignment,
        PakSharedSlot_t& slot)
    {
        Pak_ReleaseSharedSlot(slotIdx, slot, false);

        if (!Pak_IsDedicatedRuntime() || !pak_opt_shared_slabs.GetBool() || cpuSize < kSharedMinCpuSize || cpuAlignment > kSharedCpuDataOffset)
            return false;

        const PakFileHeader_s& pakHdr = pakFile->GetHeader();
        const uint64_t nameHash = Pak_HashNameLower64(loadedInfo->fileName);

        wchar_t mutexName[160];
        wchar_t sectionName[160];
        _snwprintf_s(mutexName, _countof(mutexName), _TRUNCATE,
            L"Local\\SkyhookDS_PakMtxV1_%016llX_%08X_%08X_%04X_%016llX",
            static_cast<unsigned long long>(nameHash),
            static_cast<unsigned int>(loadedInfo->fileTime.dwHighDateTime),
            static_cast<unsigned int>(loadedInfo->fileTime.dwLowDateTime),
            static_cast<unsigned int>(pakHdr.patchIndex),
            static_cast<unsigned long long>(cpuSize));
        _snwprintf_s(sectionName, _countof(sectionName), _TRUNCATE,
            L"Local\\SkyhookDS_PakCpuV1_%016llX_%08X_%08X_%04X_%016llX",
            static_cast<unsigned long long>(nameHash),
            static_cast<unsigned int>(loadedInfo->fileTime.dwHighDateTime),
            static_cast<unsigned int>(loadedInfo->fileTime.dwLowDateTime),
            static_cast<unsigned int>(pakHdr.patchIndex),
            static_cast<unsigned long long>(cpuSize));

        HANDLE hMutex = CreateMutexW(nullptr, FALSE, mutexName);
        if (!hMutex)
            return false;

        const DWORD waitRes = WaitForSingleObject(hMutex, 5000);
        if (waitRes != WAIT_OBJECT_0 && waitRes != WAIT_ABANDONED)
        {
            CloseHandle(hMutex);
            return false;
        }

        const size_t alignedCpuSize = ALIGN_VALUE(cpuSize, 4096ULL);
        const uint32_t cpuToHeadMax = Min<uint32_t>(pakHdr.pointerCount, kSharedMaxCpuToHead);
        const size_t cpuToHeadOff = kSharedCpuDataOffset + alignedCpuSize;
        const size_t cpuToHeadBytes = ALIGN_VALUE(static_cast<size_t>(cpuToHeadMax) * sizeof(SharedCpuToHead_t), 4096ULL);
        const size_t cpuUsesOff = cpuToHeadOff + cpuToHeadBytes;
        const size_t cpuUsesBytes = ALIGN_VALUE(static_cast<size_t>(pakHdr.usesCount) * sizeof(uint64_t), 4096ULL);
        const size_t totalSectionSize = cpuUsesOff + cpuUsesBytes;

        const DWORD sizeHigh = static_cast<DWORD>((totalSectionSize >> 32) & 0xFFFFFFFFULL);
        const DWORD sizeLow  = static_cast<DWORD>(totalSectionSize & 0xFFFFFFFFULL);

        HANDLE hMap = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, sizeHigh, sizeLow, sectionName);
        if (!hMap)
        {
            ReleaseMutex(hMutex);
            CloseHandle(hMutex);
            return false;
        }

        const bool alreadyExists = (GetLastError() == ERROR_ALREADY_EXISTS);

        if (alreadyExists)
        {
            // Release creation mutex right away; wait lock-free on hdr->state if creator is still building
            ReleaseMutex(hMutex);
            CloseHandle(hMutex);

            void* hdrPeek = MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 4096);
            if (!hdrPeek)
            {
                CloseHandle(hMap);
                return false;
            }

            const volatile SharedPakCpuHeader_t* liveHdr = reinterpret_cast<const volatile SharedPakCpuHeader_t*>(hdrPeek);
            const DWORD waitStart = GetTickCount();
            while (liveHdr->state == 0 && (GetTickCount() - waitStart) < 10000)
            {
                if (liveHdr->ownerPid && !Pak_IsProcessAlive(liveHdr->ownerPid))
                    break;
                Sleep(5);
            }

            SharedPakCpuHeader_t hdrCopy;
            memcpy(&hdrCopy, hdrPeek, sizeof(hdrCopy));
            UnmapViewOfFile(hdrPeek);

            if (hdrCopy.magic != kSharedPakMagic ||
                hdrCopy.version != kSharedPakVersion ||
                hdrCopy.state != 1 ||
                hdrCopy.cpuSize != cpuSize ||
                hdrCopy.totalSectionSize != totalSectionSize ||
                hdrCopy.assetCount != pakHdr.assetCount ||
                hdrCopy.pageCount != pakHdr.memPageCount ||
                hdrCopy.pointerCount != pakHdr.pointerCount ||
                hdrCopy.usesCount != pakHdr.usesCount ||
                hdrCopy.preferredBaseVA == 0)
            {
                CloseHandle(hMap);
                return false;
            }

            // Map read-only at the exact preferred VA (0 MB Private Commit!)
            uint8_t* view = reinterpret_cast<uint8_t*>(
                MapViewOfFileEx(hMap, FILE_MAP_READ, 0, 0, totalSectionSize, reinterpret_cast<void*>(hdrCopy.preferredBaseVA)));
            if (!view || reinterpret_cast<uintptr_t>(view) != hdrCopy.preferredBaseVA)
            {
                if (view)
                    UnmapViewOfFile(view);
                CloseHandle(hMap);
                DevWarning(eDLL_T::RTECH, "[SharedPak] VA 0x%llX busy for '%s', falling back to private SF_CPU\n",
                    static_cast<unsigned long long>(hdrCopy.preferredBaseVA), loadedInfo->fileName);
                return false;
            }

            // Compute largest SF_CPU page size for temporary decompression sink
            size_t maxCpuPageSize = 0;
            for (uint32_t p = 0; p < pakFile->GetPageCount(); ++p)
            {
                const PakPageHeader_s* ph = pakFile->GetPageHeader(p);
                const uint8_t st = pakFile->GetSlabHeader(ph->slabIndex)->typeFlags & (SF_CPU | SF_TEMP);
                if (st == SF_CPU && ph->dataSize > maxCpuPageSize)
                    maxCpuPageSize = ph->dataSize;
            }

            char* scratch = nullptr;
            if (maxCpuPageSize > 0)
            {
                scratch = reinterpret_cast<char*>(VirtualAlloc(nullptr, ALIGN_VALUE(maxCpuPageSize, 4096ULL), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
                if (!scratch)
                {
                    UnmapViewOfFile(view);
                    CloseHandle(hMap);
                    return false;
                }
            }

            slot.active = true;
            slot.isCreator = false;
            slot.isFastReuse = true;
            slot.pendingPublish = false;
            slot.hMap = hMap;
            slot.viewBase = view;
            slot.cpuDataPtr = view + kSharedCpuDataOffset;
            slot.cpuSize = cpuSize;
            slot.totalSectionSize = totalSectionSize;
            slot.scratchBuf = scratch;
            slot.scratchSize = maxCpuPageSize;
            slot.cowLock = SRWLOCK_INIT;
            slot.cowArmedBits.assign(((alignedCpuSize >> 12) + 63) >> 6, 0ULL);
            slot.cowPageCount = 0;
            slot.cpuToHeadCursor = 0;
            slot.cpuUsesApplied = 0;

            Pak_RegisterSharedViewRange(slotIdx, slot.cpuDataPtr, slot.cpuSize);
            loadedInfo->slabBuffers[SF_CPU] = slot.cpuDataPtr;
            return true;
        }

        // Creator path: map RW at deterministic VA (retry up to 8 slots if occupied)
        uint8_t* view = nullptr;
        for (uint32_t attempt = 0; attempt < 8; ++attempt)
        {
            const uintptr_t desiredVA = Pak_ComputeDesiredVA(nameHash, attempt);
            view = reinterpret_cast<uint8_t*>(
                MapViewOfFileEx(hMap, FILE_MAP_ALL_ACCESS, 0, 0, totalSectionSize, reinterpret_cast<void*>(desiredVA)));
            if (view)
                break;
        }
        if (!view)
        {
            view = reinterpret_cast<uint8_t*>(MapViewOfFileEx(hMap, FILE_MAP_ALL_ACCESS, 0, 0, totalSectionSize, nullptr));
        }

        if (!view)
        {
            CloseHandle(hMap);
            ReleaseMutex(hMutex);
            CloseHandle(hMutex);
            return false;
        }

        SharedPakCpuHeader_t* hdr = reinterpret_cast<SharedPakCpuHeader_t*>(view);
        hdr->magic              = kSharedPakMagic;
        hdr->version            = kSharedPakVersion;
        hdr->state              = 0;
        hdr->ownerPid           = GetCurrentProcessId();
        hdr->preferredBaseVA    = reinterpret_cast<uint64_t>(view);
        hdr->cpuSize            = cpuSize;
        hdr->totalSectionSize   = totalSectionSize;
        hdr->assetCount         = pakHdr.assetCount;
        hdr->pageCount          = pakHdr.memPageCount;
        hdr->pointerCount       = pakHdr.pointerCount;
        hdr->usesCount          = pakHdr.usesCount;
        hdr->cpuToHeadOffset    = cpuToHeadOff;
        hdr->cpuToHeadCount     = 0;
        hdr->cpuToHeadMax       = cpuToHeadMax;
        hdr->cpuUsesOffset      = cpuUsesOff;
        hdr->stubPagesTrimmed4k = 0;
        hdr->totalCpuPages4k    = static_cast<uint32_t>(alignedCpuSize >> 12);

        // Release creation mutex right away — joiners wait on hdr->state == 1
        ReleaseMutex(hMutex);
        CloseHandle(hMutex);

        slot.active = true;
        slot.isCreator = true;
        slot.isFastReuse = false;
        slot.pendingPublish = false;
        slot.hMap = hMap;
        slot.viewBase = view;
        slot.cpuDataPtr = view + kSharedCpuDataOffset;
        slot.cpuSize = cpuSize;
        slot.totalSectionSize = totalSectionSize;
        slot.scratchBuf = nullptr;
        slot.scratchSize = 0;
        slot.cowPageCount = 0;
        slot.cpuToHeadCursor = 0;
        slot.cpuUsesApplied = 0;

        loadedInfo->slabBuffers[SF_CPU] = slot.cpuDataPtr;
        return true;
    }

    static void Pak_FinalizeCreatorPublish(uint32_t slotIdx)
    {
        PakSharedSlot_t& slot = s_PakSharedSlots[slotIdx];
        if (!slot.active || !slot.isCreator || !slot.pendingPublish)
            return;

        slot.pendingPublish = false;
        SharedPakCpuHeader_t* hdr = Pak_GetSharedHdr(slot);

        // Arm demand-COW VEH and protect SF_CPU data + fixup tables read-only AFTER CMDLCache::ProcessStudioHdr ran
        Pak_RegisterSharedViewRange(slotIdx, slot.cpuDataPtr, slot.cpuSize);
        DWORD oldProt = 0;
        if (slot.totalSectionSize > kSharedCpuDataOffset)
        {
            VirtualProtect(slot.viewBase + kSharedCpuDataOffset,
                slot.totalSectionSize - kSharedCpuDataOffset, PAGE_READONLY, &oldProt);
        }

        if (hdr->state == 0)
            InterlockedExchange(&hdr->state, 1);

        const PakLoadedInfo_s* info = &g_pakGlobals->loadedPaks[slotIdx];
        Msg(eDLL_T::RTECH, "[SharedPak] Published '%s' SF_CPU (%.1f MB, trimmed %.1f MB STUB, %u cpuToHead)\n",
            info->fileName ? info->fileName : "<pak>",
            slot.cpuSize / (1024.0 * 1024.0),
            (hdr->stubPagesTrimmed4k * 4096.0) / (1024.0 * 1024.0),
            hdr->cpuToHeadCount);
    }

    static void Hk_Pak_CommitLoadedPaks(void)
    {
        v_Pak_CommitLoadedPaks();
    }
}

void Pak_TickSharedPublish()
{
    if (!Pak_IsDedicatedRuntime())
        return;

    const DWORD now = GetTickCount();
    // Publish Creator SF_CPU slabs ~1.8s after load so SpawnServer's one-time model/activity/event
    // caches (CMDLCache::ProcessStudioHdr, SetActivityForSequence, SetEventIndexForSequence,
    // Studio_SetActivityListVersion, MergeBones) are baked directly into RW shared SF_CPU with 0 COW.
    for (uint32_t i = 0; i < PAK_MAX_LOADED_PAKS; ++i)
    {
        PakSharedSlot_t& slot = s_PakSharedSlots[i];
        if (slot.pendingPublish &&
            g_pakGlobals->loadedPaks[i].status == PakStatus_e::PAK_STATUS_LOADED &&
            (now - slot.readyTick) >= 1800)
        {
            Pak_FinalizeCreatorPublish(i);
        }
    }
}

namespace
{

    // Step 3: Conservative reachability scan over all REGISTERED assets & transitive virtualPointers.
    // Discards ONLY 4 KB pages that contain ZERO bytes belonging to any reachable/REGISTERED SF_CPU page.
    static uint32_t Pak_TrimStubCpuPages(PakLoadedInfo_s* loadedInfo, PakFile_s* pak, uint8_t* cpuBase, size_t cpuSize)
    {
        if (!Pak_IsDedicatedRuntime() || !pak_opt_trim_stub_pages.GetBool() || !cpuBase || cpuSize < 65536)
            return 0;

        const uint32_t pageCount = pak->GetPageCount();
        const uint32_t assetCount = pak->GetAssetCount();
        const uint32_t pointerCount = pak->GetPointerCount();
        if (!pageCount || !assetCount)
            return 0;

        const uintptr_t cpuStart = reinterpret_cast<uintptr_t>(cpuBase);
        const uintptr_t cpuEnd   = cpuStart + cpuSize;

        struct CpuPageSpan_t
        {
            uintptr_t start;
            uintptr_t end;
            uint32_t pageIdx;
        };

        std::vector<CpuPageSpan_t> cpuSpans;
        cpuSpans.reserve(pageCount);
        std::vector<uint8_t> isCpuPage(pageCount, 0);

        for (uint32_t p = 0; p < pageCount; ++p)
        {
            const PakPageHeader_s* ph = pak->GetPageHeader(p);
            const uint8_t st = pak->GetSlabHeader(ph->slabIndex)->typeFlags & (SF_CPU | SF_TEMP);
            if (st == SF_CPU && ph->dataSize > 0)
            {
                const uintptr_t s = reinterpret_cast<uintptr_t>(pak->memoryData.memPageBuffers[p]);
                if (s >= cpuStart && s + ph->dataSize <= cpuEnd)
                {
                    isCpuPage[p] = 1;
                    cpuSpans.push_back({ s, s + ph->dataSize, p });
                }
            }
        }

        if (cpuSpans.empty())
            return 0;

        std::sort(cpuSpans.begin(), cpuSpans.end(), [](const CpuPageSpan_t& a, const CpuPageSpan_t& b) {
            return a.start < b.start;
        });

        auto findCpuPageForAddr = [&cpuSpans, cpuStart, cpuEnd](uintptr_t addr) -> int32_t
        {
            if (addr < cpuStart || addr >= cpuEnd)
                return -1;
            size_t lo = 0, hi = cpuSpans.size();
            while (lo < hi)
            {
                const size_t mid = lo + ((hi - lo) >> 1);
                if (cpuSpans[mid].end <= addr)
                    lo = mid + 1;
                else
                    hi = mid;
            }
            if (lo < cpuSpans.size() && addr >= cpuSpans[lo].start && addr < cpuSpans[lo].end)
                return static_cast<int32_t>(cpuSpans[lo].pageIdx);
            return -1;
        };

        // Build sorted head header intervals so we know which SF_HEAD virtualPointers belong to REGISTERED assets
        struct HeadSpan_t
        {
            uint32_t start;
            uint32_t end;
            uint8_t isRegistered;
        };
        std::vector<HeadSpan_t> headSpans;
        headSpans.reserve(assetCount);

        std::vector<uint8_t> pageLive(pageCount, 0);
        uint32_t stubAssetCount = 0;

        for (uint32_t a = 0; a < assetCount; ++a)
        {
            const PakAsset_s& asset = pak->memoryData.assetEntries[a];
            const uint8_t bindIdx = asset.HashTableIndexForAssetType();
            const bool isReg = !Pak_IsClientOnlyAssetType(asset.magic, g_pakGlobals->assetBindings[bindIdx]);

            headSpans.push_back({ asset.headPtr.offset, asset.headPtr.offset + asset.headerSize, isReg ? uint8_t(1) : uint8_t(0) });

            if (!isReg)
            {
                stubAssetCount++;
                continue;
            }

            if (asset.dataPtr.index < pageCount && isCpuPage[asset.dataPtr.index])
                pageLive[asset.dataPtr.index] = 1;

            for (uint32_t u = 0; u < asset.usesCount; ++u)
            {
                const PakPage_u& desc = pak->memoryData.pageDescriptors[asset.usesIndex + u];
                if (desc.index < pageCount && isCpuPage[desc.index])
                    pageLive[desc.index] = 1;
            }
        }

        if (stubAssetCount == 0)
            return 0;

        std::sort(headSpans.begin(), headSpans.end(), [](const HeadSpan_t& a, const HeadSpan_t& b) {
            return a.start < b.start;
        });

        auto isHeadOffsetRegistered = [&headSpans](uint32_t off) -> bool
        {
            size_t lo = 0, hi = headSpans.size();
            while (lo < hi)
            {
                const size_t mid = lo + ((hi - lo) >> 1);
                if (headSpans[mid].end <= off)
                    lo = mid + 1;
                else
                    hi = mid;
            }
            if (lo < headSpans.size() && off >= headSpans[lo].start && off < headSpans[lo].end)
                return headSpans[lo].isRegistered != 0;
            // Conservative: unknown header offset -> keep live
            return true;
        };

        // Mark all SF_CPU pages pointed to by REGISTERED SF_HEAD virtualPointers, and build CPU->CPU edges
        std::vector<std::pair<uint32_t, uint32_t>> cpuEdges;
        for (uint32_t p = 0; p < pointerCount; ++p)
        {
            const PakPage_u* curPage = &pak->memoryData.virtualPointers[p];
            if (curPage->index >= pageCount)
                continue;

            const PakPageHeader_s* ph = pak->GetPageHeader(curPage->index);
            const uint8_t curSlabType = pak->GetSlabHeader(ph->slabIndex)->typeFlags & (SF_CPU | SF_TEMP);

            const PakPage_u* slotPtr = reinterpret_cast<const PakPage_u*>(pak->GetPointerForPageOffset(curPage));
            const uintptr_t targetAddr = reinterpret_cast<uintptr_t>(slotPtr->ptr);
            const int32_t targetCpuPage = findCpuPageForAddr(targetAddr);
            if (targetCpuPage < 0)
                continue;

            if (curSlabType == SF_HEAD)
            {
                if (isHeadOffsetRegistered(curPage->offset))
                    pageLive[targetCpuPage] = 1;
            }
            else if (curSlabType == SF_CPU)
            {
                if (curPage->index != static_cast<uint32_t>(targetCpuPage))
                    cpuEdges.emplace_back(curPage->index, static_cast<uint32_t>(targetCpuPage));
            }
            else
            {
                // SF_TEMP -> SF_CPU: keep live conservatively
                pageLive[targetCpuPage] = 1;
            }
        }

        // Fixed-point transitive closure over CPU->CPU edges
        bool changed = true;
        while (changed && !cpuEdges.empty())
        {
            changed = false;
            for (const auto& edge : cpuEdges)
            {
                if (pageLive[edge.first] && !pageLive[edge.second])
                {
                    pageLive[edge.second] = 1;
                    changed = true;
                }
            }
        }

        // Build 4 KB occupancy bitmap strictly over interior 4 KB-aligned span [alignedStart, alignedEnd)
        const uintptr_t alignedStart = ALIGN_VALUE(cpuStart, 4096ULL);
        const uintptr_t alignedEnd   = cpuEnd & ~uintptr_t(4095);
        if (alignedEnd <= alignedStart)
            return 0;

        const size_t total4k = (alignedEnd - alignedStart) >> 12;
        std::vector<uint8_t> used4k(total4k, 0);

        for (const auto& sp : cpuSpans)
        {
            if (!pageLive[sp.pageIdx])
                continue;
            const uintptr_t s = Max(sp.start, alignedStart);
            const uintptr_t e = Min(sp.end, alignedEnd);
            if (e <= s)
                continue;
            const size_t p0 = (s - alignedStart) >> 12;
            const size_t p1 = (e - 1 - alignedStart) >> 12;
            for (size_t k = p0; k <= p1; ++k)
                used4k[k] = 1;
        }

        uint32_t livePages = 0;
        for (const auto& sp : cpuSpans)
        {
            if (pageLive[sp.pageIdx])
                livePages++;
        }

        uint32_t trimmed4k = 0;
        size_t idx = 0;
        while (idx < total4k)
        {
            if (used4k[idx])
            {
                ++idx;
                continue;
            }
            const size_t runStart = idx;
            while (idx < total4k && !used4k[idx])
                ++idx;
            const size_t runLen = idx - runStart;
            Pak_DiscardPages(reinterpret_cast<void*>(alignedStart + (runStart << 12)), runLen << 12);
            trimmed4k += static_cast<uint32_t>(runLen);
        }

        if (trimmed4k > 0)
        {
            DevMsg(eDLL_T::RTECH, "[PakTrim] '%s': stubs=%u/%u liveCpuPages=%u/%zu trimmed4k=%u/%zu\n",
                loadedInfo->fileName, stubAssetCount, assetCount, livePages, cpuSpans.size(), trimmed4k, total4k);
        }

        return trimmed4k;
    }

    static uint64_t Hk_Pak_FreePakMemory(uint32_t pakHandle)
    {
        const uint32_t slotIdx = pakHandle & PAK_MAX_LOADED_PAKS_MASK;
        PakSharedSlot_t& slot = s_PakSharedSlots[slotIdx];
        PakLoadedInfo_s* loadedInfo = &g_pakGlobals->loadedPaks[slotIdx];

        if (slot.active)
        {
            if (loadedInfo->slabBuffers[SF_CPU] == slot.cpuDataPtr)
                loadedInfo->slabBuffers[SF_CPU] = nullptr;
            Pak_ReleaseSharedSlot(slotIdx, slot, true);
        }
        else
        {
            slot.privateCpuSize = 0;
        }

        return v_Pak_FreePakMemory(pakHandle);
    }
}

//-----------------------------------------------------------------------------
// resolve the target guid from lookup table
//-----------------------------------------------------------------------------
static bool Pak_ResolveAssetDependency(const PakFile_s* const pak, PakGuid_t currentGuid,
    const PakGuid_t targetGuid, int& currentIndex, const bool shouldCheckTwo)
{
    while (true)
    {
        if (shouldCheckTwo && currentGuid == 2)
        {
            if (pak->memoryData.pakHeader.assetCount)
                return false;
        }

        currentIndex++;

        if (currentIndex >= PAK_MAX_LOADED_ASSETS)
            return false;

        currentIndex &= PAK_MAX_LOADED_ASSETS_MASK;
        currentGuid = g_pakGlobals->loadedAssets[currentIndex].guid;

        if (currentGuid == targetGuid)
            return true;
    }

    UNREACHABLE();
}

//-----------------------------------------------------------------------------
// resolve guid relations for asset
//-----------------------------------------------------------------------------
static void Pak_ResolveAssetRelations(PakFile_s* const pak, const PakAsset_s* const asset)
{
    PakPage_u* const pageDescriptors = &pak->memoryData.pageDescriptors[asset->usesIndex];
    const uint32_t pakSlotIdx = pak->memoryData.pakId & PAK_MAX_LOADED_PAKS_MASK;
    uint32_t* const guidDestriptors = (uint32_t*)g_pakGlobals->loadedPaks[pakSlotIdx].guidDestriptors;

    PakSharedSlot_t& sharedSlot = s_PakSharedSlots[pakSlotIdx];
    const bool sharedActive = sharedSlot.active;
    const bool sharedCreator = sharedActive && sharedSlot.isCreator;
    const bool sharedReuse = sharedActive && sharedSlot.isFastReuse;
    uint64_t* const sharedUsesTable = sharedActive ? Pak_GetCpuUsesTable(sharedSlot) : nullptr;
    const bool assetIsStub = sharedReuse && pak_opt_trim_stub_pages.GetBool() &&
        Pak_IsClientOnlyAssetType(asset->magic, g_pakGlobals->assetBindings[asset->HashTableIndexForAssetType()]);

    if (pak_debugrelations.GetBool())
        Msg(eDLL_T::RTECH, "Resolving relations for asset: '0x%-16llX', dependencies: %-4u; in pak '%s'\n",
            asset->guid, asset->usesCount, pak->memoryData.fileName);

    for (uint32_t i = 0; i < asset->usesCount; i++)
    {
        void** const pCurrentGuid = reinterpret_cast<void**>(pak->memoryData.memPageBuffers[pageDescriptors[i].index] + pageDescriptors[i].offset);

        bool descInCpu = false;
        PakGuid_t targetGuid = 0;
        if (sharedActive)
        {
            const uint32_t slabIdx = pak->memoryData.pageHeaders[pageDescriptors[i].index].slabIndex;
            descInCpu = ((pak->memoryData.slabHeaders[slabIdx].typeFlags & (SF_CPU | SF_TEMP)) == SF_CPU);
        }

        if (sharedReuse && descInCpu)
        {
            targetGuid = sharedUsesTable[asset->usesIndex + i];
        }
        else
        {
            targetGuid = reinterpret_cast<uint64_t>(*pCurrentGuid);
            if (sharedCreator && descInCpu)
                sharedUsesTable[asset->usesIndex + i] = targetGuid;
        }

        // get asset index
        int currentIndex = targetGuid & PAK_MAX_LOADED_ASSETS_MASK;
        const PakGuid_t currentGuid = g_pakGlobals->loadedAssets[currentIndex].guid;

        const int64_t v9 = 2i64 * InterlockedExchangeAdd(guidDestriptors, 1u);
        *reinterpret_cast<PakGuid_t*>(const_cast<uint32_t*>(&guidDestriptors[2 * v9 + 2])) = targetGuid;
        *reinterpret_cast<PakGuid_t*>(const_cast<uint32_t*>(&guidDestriptors[2 * v9 + 4])) = asset->guid;

        if (currentGuid != targetGuid)
        {
            // are we some special asset with the guid 2?
            if (!Pak_ResolveAssetDependency(pak, currentGuid, targetGuid, currentIndex, true))
            {
                PakAsset_s* assetEntries = pak->memoryData.assetEntries;
                uint64_t a = 0;

                for (; assetEntries->guid != targetGuid; a++, assetEntries++)
                {
                    if (a >= pak->memoryData.pakHeader.assetCount)
                    {
                        if (!Pak_ResolveAssetDependency(pak, currentGuid, targetGuid, currentIndex, false))
                        {
                            // the dependency couldn't be resolved, this state is irrecoverable;
                            // error out
                            Error(eDLL_T::RTECH, EXIT_FAILURE, "Failed to resolve asset dependency %u of %u\n"
                                "pak: '%s'\n"
                                "asset: '0x%llX'\n"
                                "target: '0x%llX'\n",
                                i, asset->usesCount,
                                pak->memoryData.fileName,
                                asset->guid,
                                targetGuid);
                        }

                        break;
                    }
                }

                currentIndex = pak->memoryData.loadedAssetIndices[a];
            }
        }

        // finally write the pointer to the guid entry
        if (sharedReuse && descInCpu)
        {
            if (!assetIsStub)
            {
                Pak_SharedCowWritePtr(&sharedSlot, pCurrentGuid, g_pakGlobals->loadedAssets[currentIndex].head);
                InterlockedIncrement(reinterpret_cast<volatile LONG*>(&sharedSlot.cpuUsesApplied));
            }
        }
        else
        {
            *pCurrentGuid = g_pakGlobals->loadedAssets[currentIndex].head;
        }
    }
}

static uint32_t Pak_ProcessRemainingPagePointers(PakFile_s* const pak)
{
    uint32_t processedPointers = 0;
    const uint32_t pakSlotIdx = pak->memoryData.pakId & PAK_MAX_LOADED_PAKS_MASK;
    PakSharedSlot_t& sharedSlot = s_PakSharedSlots[pakSlotIdx];
    const bool sharedActive = sharedSlot.active;
    const bool sharedCreator = sharedActive && sharedSlot.isCreator;
    const bool sharedReuse = sharedActive && sharedSlot.isFastReuse;
    SharedPakCpuHeader_t* const sharedHdr = sharedActive ? Pak_GetSharedHdr(sharedSlot) : nullptr;
    SharedCpuToHead_t* const cpuToHeadTbl = sharedActive ? Pak_GetCpuToHeadTable(sharedSlot) : nullptr;

    for (processedPointers = pak->numProcessedPointers; processedPointers < pak->GetPointerCount(); ++processedPointers)
    {
        PakPage_u* const curPage = &pak->memoryData.virtualPointers[processedPointers];
        int curCount = curPage->index - pak->firstPageIdx;

        if (curCount < 0)
            curCount += pak->memoryData.pakHeader.memPageCount;

        if (curCount >= pak->processedPageCount)
            break;

        if (sharedActive)
        {
            const uint8_t curSlabType = pak->memoryData.slabHeaders[pak->memoryData.pageHeaders[curPage->index].slabIndex].typeFlags & (SF_CPU | SF_TEMP);
            if (sharedReuse && curSlabType == SF_CPU)
            {
                if (sharedSlot.cpuToHeadCursor < sharedHdr->cpuToHeadCount &&
                    cpuToHeadTbl[sharedSlot.cpuToHeadCursor].pointerIdx == processedPointers)
                {
                    const SharedCpuToHead_t& rec = cpuToHeadTbl[sharedSlot.cpuToHeadCursor++];
                    PakPage_u* const ptr = reinterpret_cast<PakPage_u*>(pak->GetPointerForPageOffset(curPage));
                    void* const targetPtr = pak->memoryData.memPageBuffers[rec.targetPageIdx] + rec.targetPageOff;
                    Pak_SharedCowWritePtr(&sharedSlot, &ptr->ptr, targetPtr);
                }
                continue;
            }

            if (sharedCreator && curSlabType == SF_CPU)
            {
                PakPage_u* const ptr = reinterpret_cast<PakPage_u*>(pak->GetPointerForPageOffset(curPage));
                const uint32_t targetIdx = ptr->index;
                const uint32_t targetOff = ptr->offset;
                const uint8_t targetSlabType = pak->memoryData.slabHeaders[pak->memoryData.pageHeaders[targetIdx].slabIndex].typeFlags & (SF_CPU | SF_TEMP);
                if (targetSlabType != SF_CPU)
                {
                    if (sharedHdr->cpuToHeadCount < sharedHdr->cpuToHeadMax)
                    {
                        SharedCpuToHead_t& rec = cpuToHeadTbl[sharedHdr->cpuToHeadCount++];
                        rec.pointerIdx = processedPointers;
                        rec.targetPageIdx = targetIdx;
                        rec.targetPageOff = targetOff;
                        rec.reserved = 0;
                    }
                    else
                    {
                        // Overflowed fixup table capacity: mark section failed so joiners fall back cleanly
                        InterlockedExchange(&sharedHdr->state, 2);
                    }
                }
                ptr->ptr = pak->memoryData.memPageBuffers[targetIdx] + targetOff;
                continue;
            }
        }

        PakPage_u* const ptr = reinterpret_cast<PakPage_u*>(pak->GetPointerForPageOffset(curPage));
        ptr->ptr = pak->memoryData.memPageBuffers[ptr->index] + ptr->offset;
    }

    return processedPointers;
}

static void Pak_RunAssetLoadingJobs(PakFile_s* const pak)
{
    pak->numProcessedPointers = Pak_ProcessRemainingPagePointers(pak);

    const uint32_t numAssets = pak->processedAssetCount;

    if (numAssets == pak->memoryData.pakHeader.assetCount)
        return;

    PakAsset_s* pakAsset = &pak->memoryData.assetEntries[numAssets];

    if (pakAsset->pageEnd > pak->processedPageCount)
        return;

    for (uint32_t currentAsset = numAssets; g_pakGlobals->numAssetLoadJobs <= 0xC8u;)
    {
        pak->memoryData.loadedAssetIndices[currentAsset] = Pak_TrackAsset(pak, pakAsset);

        _InterlockedIncrement16(&g_pakGlobals->numAssetLoadJobs);

        const uint8_t assetBind = pakAsset->HashTableIndexForAssetType();

        if (g_pakGlobals->assetBindings[assetBind].loadAssetFunc)
        {
            const JobTypeID_t jobTypeId = g_pakGlobals->assetBindJobTypes[assetBind];

            // have to cast it to a bigger size to send it as param to JTGuts_AddJob().
            const int64_t pakId = pak->memoryData.pakId;

            JTGuts_AddJob(jobTypeId, pak->memoryData.assetLoadJobGroupId, (void*)pakId, (void*)(uint64_t)currentAsset);
        }
        else
        {
            if (_InterlockedExchangeAdd16(&pakAsset->numRemainingDependencies, -1) == 1)
            {
                Pak_ProcessAssetRelationsAndResolveDependencies(pak, pakAsset, currentAsset, assetBind);

                if (s_pakAssetProcessedCallback)
                    s_pakAssetProcessedCallback(pak, pakAsset);
            }

            _InterlockedDecrement16(&g_pakGlobals->numAssetLoadJobs);
        }

        currentAsset = ++pak->processedAssetCount;

        if (currentAsset == pak->memoryData.pakHeader.assetCount)
        {
            JT_EndJobGroup(pak->memoryData.assetLoadJobGroupId);
            return;
        }

        pakAsset = &pak->memoryData.assetEntries[currentAsset];

        if (pakAsset->pageEnd > pak->processedPageCount)
            return;
    }
}

//-----------------------------------------------------------------------------
// load user-requested pak files on-demand
//-----------------------------------------------------------------------------
static PakHandle_t Pak_LoadAsync(const char* const fileName, CAlignedMemAlloc* const allocator, const int logChannel, const bool bUnk)
{
    if (!V_IsValidPath(fileName))
    {
        Error(eDLL_T::RTECH, NO_ERROR, "Rejected pak file load request with unsafe path \"%s\". Report this at https://github.com/R5Reloaded/r5sdk/issues\n", fileName);
        return PAK_INVALID_HANDLE;
    }

    const int selectedLogChannel = pak_debugchannel.GetInt();

    if (selectedLogChannel && (selectedLogChannel == -1 || logChannel == selectedLogChannel))
        Msg(eDLL_T::RTECH, "Loading pak file: '%s'\n", fileName);

    const PakHandle_t pakId = v_Pak_LoadAsync(fileName, allocator, logChannel, bUnk);
    return pakId;
}

//-----------------------------------------------------------------------------
// unloads loaded pak files
//-----------------------------------------------------------------------------
static void Pak_UnloadAsync(const PakHandle_t handle)
{
    const PakLoadedInfo_s* const pakInfo = Pak_GetPakInfo(handle);

    if (pakInfo->fileName)
    {
        const int selectedLogChannel = pak_debugchannel.GetInt();

        if (selectedLogChannel && (selectedLogChannel == -1 || pakInfo->logChannel == selectedLogChannel))
            Msg(eDLL_T::RTECH, "Unloading pak file: '%s'\n", pakInfo->fileName);
    }

    v_Pak_UnloadAsync(handle);
}

// paks get decoded one at a time, even for patches. therefore we can just use
// a single context for all paks and save a bunch of runtime overhead
static ZSTDDecoder_s s_zstdPakDecoder;

#define CMD_INVALID -1

// only patch cmds 4,5,6 use this array to determine their data size
static const int s_patchCmdToBytesToProcess[] = { CMD_INVALID, CMD_INVALID, CMD_INVALID, CMD_INVALID, 3, 7, 6, 0 };
#undef CMD_INVALID
//----------------------------------------------------------------------------------
// loads and processes a pak file (handles decompression and patching)
//----------------------------------------------------------------------------------
static bool Pak_ProcessPakFile(PakFile_s* const pak)
{
    PakFileStream_s* const fileStream = &pak->fileStream;
    PakMemoryData_s* const memoryData = &pak->memoryData;

    // first request is always just the header.
    size_t readStart = sizeof(PakFileHeader_s);

    if (fileStream->numDataChunks > 0)
        readStart = fileStream->numDataChunks * PAK_READ_DATA_CHUNK_SIZE;

    for (; fileStream->numDataChunksProcessed != fileStream->numDataChunks; fileStream->numDataChunksProcessed++)
    {
        const int currentDataChunkIndex = fileStream->numDataChunksProcessed & PAK_MAX_DATA_CHUNKS_PER_STREAM_MASK;
        const uint8_t dataChunkStatus = fileStream->dataChunkStatuses[currentDataChunkIndex];

        if (dataChunkStatus != 1)
        {
            size_t bytesProcessed = 0;
            const char* statusMsg = "(no reason)";

            const uint8_t currentStatus = g_pakLoadApi->CheckAsyncRequest(fileStream->asyncRequestHandles[currentDataChunkIndex], &bytesProcessed, &statusMsg);

            if (currentStatus == AsyncHandleStatus_s::FS_ASYNC_ERROR)
                Error(eDLL_T::RTECH, EXIT_FAILURE, "Error reading pak file \"%s\" -- %s\n", pak->memoryData.fileName, statusMsg);
            else if (currentStatus == AsyncHandleStatus_s::FS_ASYNC_PENDING)
                break;

            fileStream->bytesStreamed += bytesProcessed;
            if (dataChunkStatus)
            {
                const PakFileHeader_s* pakHeader = &pak->memoryData.pakHeader;
                const uint64_t totalDataChunkSizeProcessed = fileStream->numDataChunksProcessed * PAK_READ_DATA_CHUNK_SIZE;

                if (dataChunkStatus == 2)
                {
                    fileStream->bytesStreamed = bytesProcessed + totalDataChunkSizeProcessed;
                    pakHeader = (PakFileHeader_s*)&fileStream->buffer[totalDataChunkSizeProcessed & fileStream->bufferMask];
                }

                const uint8_t fileIndex = fileStream->numLoadedFiles++ & PAK_MAX_ASYNC_STREAMED_LOAD_REQUESTS_MASK;

                fileStream->descriptors[fileIndex].dataOffset = totalDataChunkSizeProcessed + sizeof(PakFileHeader_s);
                fileStream->descriptors[fileIndex].compressedSize = totalDataChunkSizeProcessed + pakHeader->compressedSize;
                fileStream->descriptors[fileIndex].decompressedSize = pakHeader->decompressedSize;
                fileStream->descriptors[fileIndex].compressionMode = pakHeader->GetCompressionMode();
            }
        }
    }

    size_t currentOutBytePos = memoryData->processedPatchedDataSize;

    for (; pak->processedStreamCount != fileStream->numLoadedFiles; pak->processedStreamCount++)
    {
        PakFileStream_s::Descriptor* const streamDesc = &fileStream->descriptors[pak->processedStreamCount & PAK_MAX_ASYNC_STREAMED_LOAD_REQUESTS_MASK];

        if (pak->resetInBytePos)
        {
            pak->resetInBytePos = false;
            pak->inputBytePos = streamDesc->dataOffset;

            if (streamDesc->compressionMode != PakDecodeMode_e::MODE_DISABLED)
            {
                pak->updateBytePosPostProcess = false;
                pak->isCompressed = true;

                memoryData->processedPatchedDataSize = sizeof(PakFileHeader_s);
            }
            else
            {
                pak->updateBytePosPostProcess = true;
                pak->isCompressed = false;

                memoryData->processedPatchedDataSize = streamDesc->dataOffset;
            }

            if (pak->isCompressed)
            {
                if (streamDesc->compressionMode == PakDecodeMode_e::MODE_ZSTD)
                    pak->pakDecoder.zstreamContext = &s_zstdPakDecoder.dctx;

                const size_t decompressedSize = Pak_InitDecoder(&pak->pakDecoder,
                    fileStream->buffer, pak->decompBuffer,
                    PAK_DECODE_IN_RING_BUFFER_MASK, PAK_DECODE_OUT_RING_BUFFER_MASK,
                    streamDesc->compressedSize - (streamDesc->dataOffset - sizeof(PakFileHeader_s)),
                    streamDesc->dataOffset - sizeof(PakFileHeader_s), sizeof(PakFileHeader_s), streamDesc->compressionMode);

                if (decompressedSize != streamDesc->decompressedSize)
                    Error(eDLL_T::RTECH, EXIT_FAILURE,
                        "Error reading pak file \"%s\" with decoder \"%s\" -- decompressed size %zu doesn't match expected value %zu\n",
                        pak->memoryData.fileName,
                        Pak_DecoderToString(streamDesc->compressionMode),
                        decompressedSize,
                        pak->memoryData.pakHeader.decompressedSize);
            }
        }

        if (pak->isCompressed)
        {
            currentOutBytePos = pak->pakDecoder.outBufBytePos;

            if (currentOutBytePos != pak->pakDecoder.decompSize)
            {
                if (streamDesc->compressionMode == PakDecodeMode_e::MODE_ZSTD)
                    pak->pakDecoder.allChunksStreamed = fileStream->numDataChunksProcessed == fileStream->numDataChunks;

                const bool didDecode = Pak_StreamToBufferDecode(&pak->pakDecoder, 
                    fileStream->bytesStreamed, (memoryData->processedPatchedDataSize + PAK_DECODE_OUT_RING_BUFFER_SIZE), streamDesc->compressionMode);

                currentOutBytePos = pak->pakDecoder.outBufBytePos;
                pak->inputBytePos = pak->pakDecoder.inBufBytePos;

                if (didDecode)
                {
                    DevMsg(eDLL_T::RTECH, "%s: pak '%s' decoded successfully\n", __FUNCTION__, pak->GetName());
                    pak->pakDecoder.zstreamContext = nullptr;
                }
            }
        }
        else
        {
            currentOutBytePos = Min(streamDesc->compressedSize, fileStream->bytesStreamed);
        }

        if (pak->inputBytePos != streamDesc->compressedSize || memoryData->processedPatchedDataSize != currentOutBytePos)
            break;

        pak->resetInBytePos = true;
        currentOutBytePos = memoryData->processedPatchedDataSize;
    }

    size_t numBytesToProcess = currentOutBytePos - memoryData->processedPatchedDataSize;

    while (memoryData->patchSrcSize + memoryData->field_2A8)
    {
        // if there are no bytes left to process in this patch operation
        if (!memoryData->numPatchBytesToProcess)
        {
            RBitRead& bitbuf = memoryData->bitBuf;
            bitbuf.ConsumeData(memoryData->patchData, bitbuf.BitsAvailable());

            // advance patch data buffer by the number of bytes that have just been fetched
            memoryData->patchData = &memoryData->patchData[bitbuf.BitsAvailable() >> 3];

            // store the number of bits remaining to complete the data read
            bitbuf.m_bitsAvailable = bitbuf.BitsAvailable() & 7; // number of bits above a whole byte

            const __int8 cmd = memoryData->patchCommands[bitbuf.ReadBits(6)];

            bitbuf.DiscardBits(memoryData->PATCH_field_68[bitbuf.ReadBits(6)]);

            // get the next patch function to execute
            memoryData->patchFunc = g_pakPatchApi[cmd];

            if (cmd <= 3u)
            {
                const uint8_t bitExponent = memoryData->PATCH_unk2[bitbuf.ReadBits(8)]; // number of stored bits for the data size

                bitbuf.DiscardBits(memoryData->PATCH_unk3[bitbuf.ReadBits(8)]);

                memoryData->numPatchBytesToProcess = (1ull << bitExponent) + bitbuf.ReadBits(bitExponent);

                bitbuf.DiscardBits(bitExponent);
            }
            else
            {
                memoryData->numPatchBytesToProcess = s_patchCmdToBytesToProcess[cmd];
            }
        }

        if (!pak->memoryData.patchFunc(pak, &numBytesToProcess))
            break;
    }

    if (pak->updateBytePosPostProcess)
        pak->inputBytePos = memoryData->processedPatchedDataSize;

    if (!fileStream->finishedLoadingPatches)
    {
        const size_t numDataChunksProcessed = Min<size_t>(fileStream->numDataChunksProcessed, pak->inputBytePos >> 19);

        while (fileStream->numDataChunks != numDataChunksProcessed + 32)
        {
            const int8_t requestIdx = fileStream->numDataChunks & PAK_MAX_DATA_CHUNKS_PER_STREAM_MASK;
            const size_t readOffsetEnd = (fileStream->numDataChunks + 1ull) * PAK_READ_DATA_CHUNK_SIZE;

            if (fileStream->fileReadStatus == 1)
            {
                fileStream->asyncRequestHandles[requestIdx] = FS_ASYNC_REQ_INVALID;
                fileStream->dataChunkStatuses[requestIdx] = 1;

                if (((requestIdx + 1) & PAK_MAX_ASYNC_STREAMED_LOAD_REQUESTS_MASK) == 0)
                    fileStream->fileReadStatus = 2;

                ++fileStream->numDataChunks;
                readStart = readOffsetEnd;
            }
            else
            {
                if (readStart < fileStream->fileSize)
                {
                    const size_t lenToRead = Min(fileStream->fileSize, readOffsetEnd);

                    const size_t readOffset = readStart - fileStream->readOffset;
                    const size_t readSize = lenToRead - readStart;

                    fileStream->asyncRequestHandles[requestIdx] = v_FS_ReadAsyncFile(
                        fileStream->fileHandle,
                        readOffset,
                        readSize,
                        &fileStream->buffer[readStart & fileStream->bufferMask],
                        nullptr,
                        nullptr,
                        4);

                    fileStream->dataChunkStatuses[requestIdx] = fileStream->fileReadStatus;
                    fileStream->fileReadStatus = 0;

                    ++fileStream->numDataChunks;
                    readStart = readOffsetEnd;
                }
                else
                {
                    if (pak->patchCount >= pak->memoryData.pakHeader.patchIndex)
                    {
                        FS_CloseAsyncFile(fileStream->fileHandle);
                        fileStream->fileHandle = PAK_INVALID_HANDLE;
                        fileStream->readOffset = 0;
                        fileStream->finishedLoadingPatches = true;

                        return memoryData->patchSrcSize == 0;
                    }

                    if (!pak->dword14)
                        return memoryData->patchSrcSize == 0;

                    char pakPatchPath[MAX_PATH] = {};
                    sprintf(pakPatchPath, "%s%s", Pak_GetReadPath(), pak->memoryData.fileName);

                    // get path of next patch rpak to load
                    if (pak->memoryData.patchIndices[pak->patchCount])
                    {
                        char* pExtension = nullptr;

                        char* it = pakPatchPath;
                        while (*it)
                        {
                            if (*it == '.')
                                pExtension = it;
                            else if (*it == '\\' || *it == '/')
                                pExtension = nullptr;

                            ++it;
                        }

                        if (pExtension)
                            it = pExtension;

                        // replace extension '.rpak' with '(xx).rpak'
                        snprintf(it, &pakPatchPath[sizeof(pakPatchPath)] - it,
                            "(%02u).rpak", pak->memoryData.patchIndices[pak->patchCount]);
                    }

                    const int patchFileHandle = FS_OpenAsyncFile(pakPatchPath, 5, &numBytesToProcess);

                    if (patchFileHandle == FS_ASYNC_FILE_INVALID)
                        Error(eDLL_T::RTECH, EXIT_FAILURE, "Couldn't open file \"%s\".\n", pakPatchPath);

                    if (numBytesToProcess < pak->memoryData.patchHeaders[pak->patchCount].compressedSize)
                        Error(eDLL_T::RTECH, EXIT_FAILURE, "File \"%s\" appears truncated; read size: %zu < expected size: %zu.\n",
                            pakPatchPath, numBytesToProcess, pak->memoryData.patchHeaders[pak->patchCount].compressedSize);

                    FS_CloseAsyncFile(fileStream->fileHandle);

                    fileStream->fileHandle = patchFileHandle;

                    const size_t readOffset = ALIGN_VALUE(fileStream->numDataChunks, 8ull) * PAK_READ_DATA_CHUNK_SIZE;
                    fileStream->fileReadStatus = (fileStream->numDataChunks == ALIGN_VALUE(fileStream->numDataChunks, 8ull)) + 1;

                    fileStream->readOffset = readOffset;
                    fileStream->fileSize = readOffset + pak->memoryData.patchHeaders[pak->patchCount].compressedSize;

                    pak->patchCount++;
                }
            }
        }
    }

    return memoryData->patchSrcSize == 0;
}

// sets patch variables for copying the next unprocessed page into the relevant slab buffer
// if this is a header page, fetch info from the next unprocessed asset and copy over the asset's header
static bool Pak_PrepareNextPageForPatching(PakLoadedInfo_s* const loadedInfo, PakFile_s* const pak)
{
    Pak_RunAssetLoadingJobs(pak);

    // numProcessedPointers has just been set in the above function call
    pak->memoryData.numShiftedPointers = pak->numProcessedPointers;

    if (pak->processedPageCount == pak->GetPageCount())
        return false;

    const uint32_t highestProcessedPageIdx = pak->processedPageCount + pak->firstPageIdx;
    pak->processedPageCount++;

    const int currentPageIndex = highestProcessedPageIdx < pak->GetPageCount()
        ? highestProcessedPageIdx
        : highestProcessedPageIdx - pak->GetPageCount();

    const PakPageHeader_s* const nextMemPageHeader = &pak->memoryData.pageHeaders[currentPageIndex];
    const uint8_t nextSlabType = pak->memoryData.slabHeaders[nextMemPageHeader->slabIndex].typeFlags & (SF_CPU | SF_TEMP);
    if (nextSlabType != 0)
    {
        pak->memoryData.patchSrcSize = nextMemPageHeader->dataSize;
        const uint32_t pakSlotIdx = pak->memoryData.pakId & PAK_MAX_LOADED_PAKS_MASK;
        PakSharedSlot_t& sharedSlot = s_PakSharedSlots[pakSlotIdx];
        if (sharedSlot.active && sharedSlot.isFastReuse && nextSlabType == SF_CPU && sharedSlot.scratchBuf)
        {
            // Redirect decompressed SF_CPU bytes to scratch buffer so shared read-only SF_CPU is untouched
            pak->memoryData.patchDstPtr = sharedSlot.scratchBuf;
            return true;
        }
        pak->memoryData.patchDstPtr = reinterpret_cast<char*>(pak->memoryData.memPageBuffers[currentPageIndex]);

        return true;
    }

    // headers
    PakAsset_s* const pakAsset = pak->memoryData.ppAssetEntries[pak->memoryData.someAssetCount];

    pak->memoryData.patchSrcSize = pakAsset->headerSize;
    const int assetTypeIdx = pakAsset->HashTableIndexForAssetType();

    pak->memoryData.patchDstPtr = reinterpret_cast<char*>(loadedInfo->slabBuffers[0]) + pak->memoryData.unkAssetTypeBindingSizes[assetTypeIdx];
    pak->memoryData.unkAssetTypeBindingSizes[assetTypeIdx] += g_pakGlobals->assetBindings[assetTypeIdx].structSize;

    return true;
}

static bool Pak_ProcessAssets(PakLoadedInfo_s* const loadedInfo)
{
    PakFile_s* const pak = loadedInfo->pakFile;

    while (pak->processedAssetCount != pak->GetAssetCount())
    {
        // TODO: invert condition and make the branch encompass the whole loop
        if (!(pak->memoryData.patchSrcSize + pak->memoryData.field_2A8))
        {
            if (Pak_PrepareNextPageForPatching(loadedInfo, pak))
                continue;

            break;
        }

        if (!Pak_ProcessPakFile(pak))
            return false;

        // processedPageCount must be greater than 0 here otherwise the page index will be negative and cause a crash
        // if this happens, something probably went wrong with the patch data condition at the start of the loop, as that
        // function call should increment processedPageCount if it succeeded
        assert(pak->processedPageCount > 0);

        const uint32_t pageCount = pak->GetPageCount();
        const uint32_t v4 = (pak->firstPageIdx - 1) + pak->processedPageCount;

        uint32_t shiftedPageIndex = v4;

        if (v4 >= pageCount)
            shiftedPageIndex -= pageCount;

        // if "temp_" slab
        if ((pak->memoryData.slabHeaders[pak->memoryData.pageHeaders[shiftedPageIndex].slabIndex].typeFlags & (SF_CPU | SF_TEMP)) != 0)
        {
            if (Pak_PrepareNextPageForPatching(loadedInfo, pak))
                continue;

            break;
        }

        PakAsset_s* const asset = pak->memoryData.ppAssetEntries[pak->memoryData.someAssetCount];
        const uint32_t headPageOffset = asset->headPtr.offset;
        char* const v8 = pak->memoryData.patchDstPtr - asset->headerSize;

        const uint32_t newOffsetFromSlabBufferToHeader = LODWORD(pak->memoryData.patchDstPtr)
            - asset->headerSize
            - LODWORD(loadedInfo->slabBuffers[0]);
        asset->headPtr.offset = newOffsetFromSlabBufferToHeader;

        const uint32_t offsetSize = newOffsetFromSlabBufferToHeader - headPageOffset;

        for (uint32_t i = pak->memoryData.numShiftedPointers; i < pak->GetPointerCount(); pak->memoryData.numShiftedPointers = i)
        {
            PakPage_u* ptr = &pak->memoryData.virtualPointers[i];

            ASSERT_PAKPTR_VALID(pak, ptr);

            if (ptr->index != shiftedPageIndex)
                break;

            const uint32_t offsetToPointer = ptr->offset - headPageOffset;
            if (offsetToPointer >= asset->headerSize)
                break;

            PakPage_u* const pagePtr = reinterpret_cast<PakPage_u*>(v8 + offsetToPointer);

            ASSERT_PAKPTR_VALID(pak, ptr);

            ptr->offset += offsetSize;

            if (pagePtr->index == shiftedPageIndex)
                pagePtr->offset += offsetSize;

            i = pak->memoryData.numShiftedPointers + 1;
        }

        for (uint32_t j = 0; j < asset->usesCount; ++j)
        {
            PakPage_u* const descriptor = &pak->memoryData.pageDescriptors[asset->usesIndex + j];

            if (descriptor->index == shiftedPageIndex)
                descriptor->offset += offsetSize;
        }

        const uint32_t v16 = ++pak->memoryData.someAssetCount;

        PakAsset_s* v17 = nullptr;
        if (v16 < pak->GetAssetCount() && (v17 = pak->memoryData.ppAssetEntries[v16], v17->headPtr.index == shiftedPageIndex))
        {
            pak->memoryData.field_2A8 = v17->headPtr.offset - headPageOffset - asset->headerSize;
            pak->memoryData.patchSrcSize = v17->headerSize;
            const uint8_t assetTypeIdx = v17->HashTableIndexForAssetType();

            pak->memoryData.patchDstPtr = reinterpret_cast<char*>(loadedInfo->slabBuffers[0]) + pak->memoryData.unkAssetTypeBindingSizes[assetTypeIdx];

            pak->memoryData.unkAssetTypeBindingSizes[assetTypeIdx] += g_pakGlobals->assetBindings[assetTypeIdx].structSize;
        }
        else
        {
            if (Pak_PrepareNextPageForPatching(loadedInfo, pak))
                continue;

            break;
        }
    }

    if (!JT_IsJobDone(pak->memoryData.assetLoadJobGroupId))
        return false;

    // O(1) duplicate tracker lookup instead of O(N^2) linear scan over pakTracker->loadedAssetIndices
    std::unordered_set<int> trackedSet;
    bool useTrackedSet = false;
    if (g_pakGlobals->pakTracker && g_pakGlobals->pakTracker->numPaksTracked > 64)
    {
        trackedSet.reserve(g_pakGlobals->pakTracker->numPaksTracked + pak->GetHeader().assetCount);
        const int* existing = g_pakGlobals->pakTracker->loadedAssetIndices;
        for (uint32_t k = 0; k < g_pakGlobals->pakTracker->numPaksTracked; ++k)
            trackedSet.insert(existing[k]);
        useTrackedSet = true;
    }

    uint32_t i = 0;
    PakAsset_s* pAsset = nullptr;

    for (int j = pak->memoryData.pakId & PAK_MAX_LOADED_PAKS_MASK; i < pak->GetHeader().assetCount; loadedInfo->assetGuids[i - 1] = pAsset->guid)
    {
        pAsset = &pak->memoryData.assetEntries[i];
        if (pAsset->numRemainingDependencies)
        {
            //printf("[%s] processing deps for %llX (%.4s)\n", pak->GetName(), pAsset->guid, (char*)&pAsset->magic);
            Pak_ResolveAssetRelations(pak, pAsset);

            const int assetIndex = pak->memoryData.loadedAssetIndices[i];
            const PakAssetShort_s& loadedAsset = g_pakGlobals->loadedAssets[assetIndex];

            if (g_pakGlobals->trackedAssets[loadedAsset.trackerIndex].loadedPakIndex == j)
            {
                PakTracker_s* pakTracker = g_pakGlobals->pakTracker;

                if (pakTracker)
                {
                    if (useTrackedSet)
                    {
                        if (!trackedSet.insert(assetIndex).second)
                            goto LABEL_42;
                    }
                    else if (pakTracker->numPaksTracked)
                    {
                        if (pakTracker->numPaksTracked > 64)
                        {
                            trackedSet.reserve(pakTracker->numPaksTracked + (pak->GetHeader().assetCount - i));
                            for (uint32_t k = 0; k < pakTracker->numPaksTracked; ++k)
                                trackedSet.insert(pakTracker->loadedAssetIndices[k]);
                            useTrackedSet = true;
                            if (!trackedSet.insert(assetIndex).second)
                                goto LABEL_42;
                        }
                        else
                        {
                            int* trackerIndices = g_pakGlobals->pakTracker->loadedAssetIndices;
                            uint32_t count = 0;

                            while (*trackerIndices != assetIndex)
                            {
                                ++count;
                                ++trackerIndices;

                                if (count >= pakTracker->numPaksTracked)
                                    goto LABEL_41;
                            }

                            goto LABEL_42;
                        }
                    }
                }
                else
                {
                   pakTracker = reinterpret_cast<PakTracker_s*>(AlignedMemAlloc()->Alloc(sizeof(PakTracker_s), 8));
                   pakTracker->numPaksTracked = 0;
                   pakTracker->unk_4 = 0;
                   pakTracker->unk_8 = 0;

                   g_pakGlobals->pakTracker = pakTracker;
                }
            LABEL_41:

                pakTracker->loadedAssetIndices[pakTracker->numPaksTracked] = assetIndex;
                ++pakTracker->numPaksTracked;
            }
        }
    LABEL_42:
        ++i;
    }

    if (g_pakGlobals->pakTracker)
        sub_14043D870(loadedInfo, 0);

    if (Pak_IsDedicatedRuntime())
    {
        const uint32_t pakSlotIdx = pak->memoryData.pakId & PAK_MAX_LOADED_PAKS_MASK;
        PakSharedSlot_t& sharedSlot = s_PakSharedSlots[pakSlotIdx];
        if (sharedSlot.active)
        {
            if (sharedSlot.isCreator)
            {
                SharedPakCpuHeader_t* hdr = Pak_GetSharedHdr(sharedSlot);
                const uint32_t trimmed4k = Pak_TrimStubCpuPages(loadedInfo, pak, sharedSlot.cpuDataPtr, sharedSlot.cpuSize);
                hdr->stubPagesTrimmed4k = trimmed4k;

                if (v_Pak_CommitLoadedPaks)
                {
                    sharedSlot.readyTick = GetTickCount();
                    sharedSlot.pendingPublish = true;
                }
                else
                {
                    sharedSlot.pendingPublish = true;
                    Pak_FinalizeCreatorPublish(pakSlotIdx);
                }
            }
            else if (sharedSlot.isFastReuse)
            {
                // Free temporary decompression scratch buffer immediately
                if (sharedSlot.scratchBuf)
                {
                    VirtualFree(sharedSlot.scratchBuf, 0, MEM_RELEASE);
                    sharedSlot.scratchBuf = nullptr;
                    sharedSlot.scratchSize = 0;
                }
                sharedSlot.cowArmedBits.clear();
                sharedSlot.cowArmedBits.shrink_to_fit();

                const SharedPakCpuHeader_t* hdr = Pak_GetSharedHdr(sharedSlot);
                Msg(eDLL_T::RTECH, "[SharedPak] Attached '%s' SF_CPU (%.1f MB shared, trimmed %.1f MB STUB, %u COW pages, %u cpuToHead, %u cpuUses)\n",
                    loadedInfo->fileName,
                    sharedSlot.cpuSize / (1024.0 * 1024.0),
                    (hdr->stubPagesTrimmed4k * 4096.0) / (1024.0 * 1024.0),
                    sharedSlot.cowPageCount,
                    sharedSlot.cpuToHeadCursor,
                    sharedSlot.cpuUsesApplied);
            }
        }
        else if (sharedSlot.privateCpuSize >= 65536 && loadedInfo->slabBuffers[SF_CPU])
        {
            const uint32_t trimmed4k = Pak_TrimStubCpuPages(loadedInfo, pak,
                reinterpret_cast<uint8_t*>(loadedInfo->slabBuffers[SF_CPU]), sharedSlot.privateCpuSize);
            if (trimmed4k > 0)
            {
                Msg(eDLL_T::RTECH, "[PakTrim] '%s' trimmed %.1f MB STUB SF_CPU (of %.1f MB)\n",
                    loadedInfo->fileName,
                    (trimmed4k * 4096.0) / (1024.0 * 1024.0),
                    sharedSlot.privateCpuSize / (1024.0 * 1024.0));
            }
        }
    }

    loadedInfo->status = PakStatus_e::PAK_STATUS_LOADED;

    return true;
}

static constexpr uint32_t packedAudioEventTag = ('a' | ('e' << 8) | ('v' << 16) | ('t' << 24));

// Register after the native initializer loads the patch master and before
// ordinary packages allocate their asset headers.
static PakHandle_t Pak_Initialize(const int mode)
{
    const PakHandle_t patchMaster = v_Pak_Initialize(mode);

    PakAsset_s eventAsset{};
    eventAsset.magic = packedAudioEventTag;
    const auto& binding = g_pakGlobals->assetBindings[eventAsset.HashTableIndexForAssetType()];
    if (binding.type == PakAssetBinding_s::NONE)
    {
        // Descriptor version 4 carries both payload layouts. The stride must
        // fit the grouped header even when the first event uses the flat one.
        constexpr uint32_t descriptorVersion = 4;
        constexpr uint32_t headerAlignment = 8;
        // No asset job is needed. The processed-asset callback publishes it to Miles.
        v_Pak_RegisterAsset(packedAudioEventTag, descriptorVersion, "Packed WAV event",
            nullptr, nullptr, nullptr, AlignedMemAlloc(), rpakwav::bounds::FlatEventHeaderBytes,
            rpakwav::bounds::GroupedEventHeaderBytes, headerAlignment, 0, 0);
    }

    if (!Pak_IsDedicatedRuntime())
    {
        PakAsset_s prefab{};
        prefab.magic = rtk::Magic;
        if (g_pakGlobals->assetBindings[prefab.HashTableIndexForAssetType()].type == PakAssetBinding_s::NONE)
            v_Pak_RegisterAsset(rtk::Magic, 2, "RTK prefab", nullptr, nullptr, nullptr, AlignedMemAlloc(),
                sizeof(rtk::Header), sizeof(rtk::Header), alignof(rtk::Header), 0, 0);
    }

    return patchMaster;
}

static bool Pak_ValidatePackedHeaders(const PakFile_s* const pak)
{
    constexpr uint32_t packedAudioSourceTag = ('a' | ('w' << 8) | ('s' << 16) | ('r' << 24));
    using rpakwav::bounds::Kind;

    for (uint32_t i = 0; i < pak->GetAssetCount(); ++i)
    {
        const PakAsset_s& asset = pak->memoryData.assetEntries[i];
        const bool prefab = asset.magic == rtk::Magic;
        if (!prefab && asset.magic != packedAudioSourceTag && asset.magic != packedAudioEventTag)
            continue;

        const Kind kind = asset.magic == packedAudioSourceTag ? Kind::Source : Kind::Event;
        if (prefab)
        {
            const auto& binding = g_pakGlobals->assetBindings[asset.HashTableIndexForAssetType()];
            if (asset.version != 2 || binding.extension != rtk::Magic || binding.type != PakAssetBinding_s::REGISTERED ||
                binding.version != 2 || binding.structSize != sizeof(rtk::Header))
            {
                Warning(eDLL_T::RTECH, "Incompatible RTK prefab 0x%llX in pak '%s'.\n", asset.guid, pak->GetName());
                return false;
            }
        }
        else if (kind == Kind::Event)
        {
            const auto& binding = g_pakGlobals->assetBindings[asset.HashTableIndexForAssetType()];
            if (binding.type != PakAssetBinding_s::REGISTERED || binding.extension != packedAudioEventTag ||
                asset.headerSize > binding.structSize)
            {
                Warning(eDLL_T::RTECH, "Packed WAV event asset 0x%llX in pak '%s' has no compatible asset binding.\n",
                    asset.guid, pak->GetName());
                return false;
            }
        }

        const auto& head = asset.headPtr;
        const bool validSize = prefab ? asset.headerSize == sizeof(rtk::Header) : rpakwav::bounds::DescriptorSize(kind, asset.headerSize);
        if (validSize && head.index < pak->GetPageCount())
        {
            const PakPageHeader_s* const page = pak->GetPageHeader(head.index);
            if (page->slabIndex < pak->GetSlabCount() &&
                (pak->GetSlabHeader(page->slabIndex)->typeFlags & (SF_CPU | SF_TEMP)) == SF_HEAD &&
                head.offset <= page->dataSize && asset.headerSize <= page->dataSize - head.offset)
                continue;
        }

        Warning(eDLL_T::RTECH, "Invalid packed %s header for asset 0x%llX in pak '%s'.\n",
            prefab ? "RTK" : "audio", asset.guid, pak->GetName());
        return false;
    }

    return true;
}

static void Pak_StubInvalidAssetBinds(PakFile_s* const pak, PakSlabDescriptor_s* const desc)
{
    for (uint32_t i = 0; i < pak->GetAssetCount(); ++i)
    {
        PakAsset_s* const asset = &pak->memoryData.assetEntries[i];
        pak->memoryData.ppAssetEntries[i] = asset;

        const uint8_t assetTypeIndex = asset->HashTableIndexForAssetType();
        desc->assetTypeCount[assetTypeIndex]++;

        PakAssetBinding_s* const assetBinding = &g_pakGlobals->assetBindings[assetTypeIndex];

        if (assetBinding->type == PakAssetBinding_s::NONE)
        {
            assetBinding->extension = asset->magic;
            assetBinding->version = asset->version;
            assetBinding->description = "<unknown>";
            assetBinding->loadAssetFunc = nullptr;
            assetBinding->unloadAssetFunc = nullptr;
            assetBinding->replaceAssetFunc = nullptr;
            assetBinding->allocator = AlignedMemAlloc();
            assetBinding->headerSize = asset->headerSize;
            assetBinding->structSize = asset->headerSize;
            assetBinding->headerAlignment = pak->memoryData.pageHeaders[asset->headPtr.index].pageAlignment;
            assetBinding->type = PakAssetBinding_s::STUB;
        }

        // this is dev only because it could spam a lot on older paks
        // which isn't much help to the average user that can't rebuild other people's paks
        if (asset->version != assetBinding->version)
        {
            FourCCString_t assetMagic;
            FourCCToString(assetMagic, asset->magic);

            DevWarning(eDLL_T::RTECH,
                "Unexpected asset version for \"%s\" (%.4s) asset with guid 0x%llX (asset %u in pakfile '%s'). Expected %u, found %u.\n",
                assetBinding->description,
                assetMagic,
                asset->guid,
                i, pak->GetName(),
                assetBinding->version, asset->version
            );
        }
    }
}

static bool Pak_StartLoadingPak(PakLoadedInfo_s* const loadedInfo)
{
    PakFile_s* const pakFile = loadedInfo->pakFile;

    if (pakFile->memoryData.patchSrcSize && !Pak_ProcessPakFile(pakFile))
        return false;

    if (!Pak_ValidatePackedHeaders(pakFile))
    {
        JT_EndJobGroup(pakFile->memoryData.assetLoadJobGroupId);
        loadedInfo->status = PAK_STATUS_ERROR;
        return false;
    }

    PakSlabDescriptor_s slabDesc = {};

    Pak_StubInvalidAssetBinds(pakFile, &slabDesc);

    const uint32_t numAssets = pakFile->GetAssetCount();

    if (pakFile->memoryData.pakHeader.patchIndex)
        pakFile->firstPageIdx = pakFile->memoryData.patchDataHeader->pageCount;

    sub_140442740(pakFile->memoryData.ppAssetEntries, &pakFile->memoryData.ppAssetEntries[numAssets], numAssets, pakFile);

    // pak must have no more than PAK_MAX_SLABS slabs as otherwise we will overrun the above "slabSizes" array
    // and write to arbitrary locations on the stack
    if (pakFile->GetSlabCount() > PAK_MAX_SLABS)
    {
        Error(eDLL_T::RTECH, EXIT_FAILURE, "Too many slabs in pakfile '%s'. Max %hu, found %hu.\n", pakFile->GetName(), PAK_MAX_SLABS, pakFile->GetSlabCount());
        return false;
    }

    Pak_AlignSlabHeaders(pakFile, &slabDesc);
    Pak_AlignSlabData(pakFile, &slabDesc);

    // allocate slab buffers with predetermined alignments; pages will be
    // copied into here
    for (int8_t i = 0; i < PAK_SLAB_BUFFER_TYPES; ++i)
    {
        if (slabDesc.slabSizeForType[i])
        {
            if (i == SF_CPU && Pak_IsDedicatedRuntime())
            {
                const uint32_t pakSlotIdx = pakFile->memoryData.pakId & PAK_MAX_LOADED_PAKS_MASK;
                PakSharedSlot_t& sharedSlot = s_PakSharedSlots[pakSlotIdx];
                if (Pak_TrySetupSharedCpuSlab(pakSlotIdx, loadedInfo, pakFile, slabDesc.slabSizeForType[i], slabDesc.slabAlignmentForType[i], sharedSlot))
                    continue;
                sharedSlot.privateCpuSize = slabDesc.slabSizeForType[i];
            }
            loadedInfo->slabBuffers[i] = AlignedMemAlloc()->Alloc(slabDesc.slabSizeForType[i], slabDesc.slabAlignmentForType[i]);
        }
    }

    Pak_CopyPagesToSlabs(pakFile, loadedInfo, &slabDesc);

    const PakFileHeader_s& pakHdr = pakFile->GetHeader();

    if (Pak_StreamingEnabled())
        Pak_LoadStreamingData(loadedInfo);

    const __int64 v106 = pakHdr.pointerCount + 2 * (pakHdr.patchIndex + pakHdr.assetCount + 4ull * pakHdr.assetCount + pakHdr.memSlabCount);
    const __int64 patchDestOffset = pakHdr.GetTotalHeaderSize() + 2 * (pakHdr.patchIndex + 6ull * pakHdr.memPageCount + 4 * v106);

    pakFile->dword14 = 1;

    PakMemoryData_s& memoryData = pakFile->memoryData;

    memoryData.patchSrcSize = pakFile->memoryData.fileSize - patchDestOffset;
    memoryData.patchDstPtr = (char*)&pakHdr + patchDestOffset;

    loadedInfo->status = PakStatus_e::PAK_STATUS_LOAD_PAKHDR;

    return true;
}

//-----------------------------------------------------------------------------
// retrieves the patch index to load for given rpak file, returns NULL if no
// patches are to be loaded for given pak file.
//-----------------------------------------------------------------------------
static uint32 Pak_GetPatchIndexForPak(const char* const pakName)
{
    int totalPatchCount = g_pakGlobals->numPatchedPaks;

    if (!totalPatchCount)
        return 0;

    int iterator = 0;

    while (iterator < totalPatchCount)
    {
        const int index = (totalPatchCount + iterator) >> 1;
        const int compareResult = stricmp(pakName, g_pakGlobals->patchedPakFiles[index]);

        if (compareResult < 0)
            totalPatchCount = index;
        else if (compareResult > 0)
            iterator = index + 1;
        else
            return g_pakGlobals->patchNumbers[index];
    }

    return 0; // Found nothing.
}

static bool Pak_SetupBuffersAndLoad(const PakHandle_t pakId)
{
    PakLoadedInfo_s* const loadedInfo = Pak_GetPakInfo(pakId);
    loadedInfo->status = PAK_STATUS_LOAD_STARTING;

    const char* pakFilePath = loadedInfo->fileName;
    assert(pakFilePath);

    if (!V_IsValidPath(pakFilePath))
    {
        Error(eDLL_T::RTECH, loadedInfo->logChannel == 5 ? EXIT_FAILURE : NO_ERROR, "Unsafe package file path \"%s\". Report this at https://github.com/R5Reloaded/r5sdk/issues\n", pakFilePath);

        loadedInfo->status = PAK_STATUS_ERROR;
        return false;
    }

    const char* nameUnqualified = V_UnqualifiedFileName(pakFilePath);
    char relativeFilePath[MAX_OSPATH];

    // patches are only supported for paks that reside in the directory returned
    // by the API 'Pak_GetBaseLoadPath()' relative from the executable. We only
    // load a single patch master asset and it only tracks core paks.
    if (nameUnqualified == pakFilePath)
    {
        snprintf(relativeFilePath, sizeof(relativeFilePath), "%s%s", Pak_GetReadPath(), pakFilePath);
        // if this pak is patched, load the last patch file first before proceeding
        // with any other pak that is getting patched. note that the patch number
        // does not indicate which pak file is the actual last patch file; a patch
        // with number (01) can also patch (02) and base, these details are
        // determined from the pak file header
        const uint32_t patchIndexToLoad = Pak_GetPatchIndexForPak(pakFilePath);

        if (patchIndexToLoad)
        {
            char* const extension = (char*)V_GetFileExtension(relativeFilePath, true);
            snprintf(extension, &relativeFilePath[sizeof(relativeFilePath)] - extension, "(%02u).rpak", patchIndexToLoad);
        }

        pakFilePath = relativeFilePath;
    }

    // This stored the actual load path of our pak file; if the pak is being
    // loaded from a mod path, then that path will be stored here. This is
    // needed because if a pak file has a module, then we need to load that
    // from the same path as the pak file.
    char actualLoadPath[MAX_OSPATH];
    size_t totalPakFileBufSize;

    const int pakFileHandle = FS_OpenAsyncFile(pakFilePath, loadedInfo->logChannel, &totalPakFileBufSize, actualLoadPath, sizeof(actualLoadPath));

    if (pakFileHandle == FS_ASYNC_FILE_INVALID)
    {
        Error(eDLL_T::RTECH, loadedInfo->logChannel == 5 ? EXIT_FAILURE : 0, "Couldn't read package file \"%s\".\n", pakFilePath);

        loadedInfo->status = PAK_STATUS_ERROR;
        return false;
    }

    loadedInfo->fileHandle = pakFileHandle;
    pakFilePath = actualLoadPath; // Update it to our actual load path.

    // File is truncated or corrupt.
    if (totalPakFileBufSize < sizeof(PakFileHeader_s))
    {
        loadedInfo->status = PAK_STATUS_ERROR;
        return false;
    }

    PakFileHeader_s pakHdr;
    const int asyncFile = v_FS_ReadAsyncFile(pakFileHandle, 0, sizeof(PakFileHeader_s), &pakHdr, 0, 0, 4);

    const char* statusMsg = "(no reason)";
    const uint8_t currentStatus = g_pakLoadApi->WaitAndCheckAsyncRequest(asyncFile, nullptr, &statusMsg);

    if (currentStatus == AsyncHandleStatus_s::Status_e::FS_ASYNC_ERROR)
    {
        Error(eDLL_T::RTECH, EXIT_FAILURE, "Error reading pak file \"%s\" -- %s\n", pakFilePath, statusMsg);

        loadedInfo->status = PAK_STATUS_ERROR;
        return false;
    }

    if (pakHdr.magic != PAK_HEADER_MAGIC ||
        pakHdr.version != PAK_HEADER_VERSION)
    {
        loadedInfo->status = PAK_STATUS_ERROR;
        return false;
    }

    char libraryFilePath[MAX_OSPATH];

    if (pakHdr.flags & PAK_HEADER_FLAGS_HAS_MODULE_EXTENDED)
    {
        const char* const extStart = V_GetFileExtension(pakFilePath, true);

        // Loaded a pak file without an extension.
        if (extStart == pakFilePath)
        {
            loadedInfo->status = PAK_STATUS_ERROR;
            return false;
        }

        const size_t unqualifiedFileNameLen = (extStart - pakFilePath);
        const size_t numCopyBytesLeft = sizeof(libraryFilePath) - unqualifiedFileNameLen;

        const static char dllExt[] = ".dll";

        // String buffer couldn't contain new extension. This happens when the
        // .dll extension is larger than the file's original extension, and the
        // original file path was using everything but the last 4 or less bytes
        // of the buffer. This should never happen on this platform. All paks
        // always have the .rpak extension as well so this really is to prevent
        // stack smashes in exceptional cases.
        if (numCopyBytesLeft < sizeof(dllExt))
        {
            loadedInfo->status = PAK_STATUS_ERROR;
            return false;
        }

        memcpy(libraryFilePath, pakFilePath, unqualifiedFileNameLen);
        memcpy(&libraryFilePath[unqualifiedFileNameLen], dllExt, sizeof(dllExt));

        if (!V_IsValidPath(libraryFilePath))
        {
            Error(eDLL_T::RTECH, loadedInfo->logChannel == 5 ? EXIT_FAILURE : NO_ERROR, "Unsafe module path \"%s\" for package file \"%s\". Report this at https://github.com/R5Reloaded/r5sdk/issues\n", libraryFilePath, pakFilePath);

            loadedInfo->status = PAK_STATUS_ERROR;
            return false;
        }

        const HMODULE hModule = LoadLibraryA(libraryFilePath);
        loadedInfo->hModule = hModule;

        if (!hModule)
        {
            loadedInfo->status = PAK_STATUS_ERROR;
            return false;
        }
    }

    loadedInfo->fileTime = pakHdr.fileTime;
    loadedInfo->assetCount = pakHdr.assetCount;

    uint32_t assetCount = pakHdr.assetCount;
    const uint16_t patchIndex = pakHdr.patchIndex;
    const uint16_t memPageCount = pakHdr.memPageCount;
    const uint16_t memSlabCount = pakHdr.memSlabCount;
    const __int64 v32 = *(unsigned int*)&pakHdr.unk2[4];

    loadedInfo->assetGuids = (PakGuid_t*)loadedInfo->allocator->Alloc(sizeof(PakGuid_t) * assetCount, 8);

    const size_t streamingFilesBufSize = pakHdr.streamingFilesBufSize[STREAMING_SET_OPTIONAL] + pakHdr.streamingFilesBufSize[STREAMING_SET_MANDATORY];
    const size_t memPagePointersBufSize = 8 * memPageCount;

    totalPakFileBufSize = streamingFilesBufSize
        + (patchIndex != 0 ? 8 : 0)
        + 2
        * (patchIndex
            + 2
            * (pakHdr.dependentsCount
                + *(unsigned int*)pakHdr.unk2
                + 3 * memPageCount
                + 2 * (pakHdr.pointerCount + pakHdr.usesCount + 16i64 + 2 * (assetCount + patchIndex + 4 * assetCount + memSlabCount))))
        + v32;

    const __int64 v80 = 4 * assetCount;
    const uint64_t v90 = totalPakFileBufSize + 2080;
    const __int64 v33 = -((__int64)totalPakFileBufSize + 2080 + 4 * (__int64)assetCount) & 7;
    const __int64 v89 = v33;
    const __int64 v34 = 4 * assetCount + totalPakFileBufSize + 2080 + v33 + 8 * memPageCount + 12 * assetCount;
    const __int64 v35 = (-(4 * (__int64)assetCount + (__int64)totalPakFileBufSize + 2080 + (__int64)v33 + 8 * (__int64)memPageCount + 12 * (__int64)assetCount) & 7) + 4088i64;

    uint64_t ringBufferStreamSize;
    uint64_t ringBufferOutSize;

    const bool isCompressed = (pakHdr.flags & (PAK_HEADER_FLAGS_RTECH_ENCODED | PAK_HEADER_FLAGS_ZSTD_ENCODED)) != 0;

    if (isCompressed)
    {
        ringBufferStreamSize = PAK_DECODE_IN_RING_BUFFER_SIZE;
        ringBufferOutSize = PAK_DECODE_OUT_RING_BUFFER_SIZE;

        if (pakHdr.compressedSize < PAK_DECODE_IN_RING_BUFFER_SIZE && !patchIndex)
            ringBufferStreamSize = (pakHdr.compressedSize + PAK_DECODE_IN_RING_BUFFER_SMALL_MASK) & 0xFFFFFFFFFFFFF000ui64;
    }
    else
    {
        ringBufferStreamSize = 0;
        ringBufferOutSize = PAK_DECODE_IN_RING_BUFFER_SIZE;
    }

    if (ringBufferOutSize > pakHdr.decompressedSize && !patchIndex)
        ringBufferOutSize = (pakHdr.decompressedSize + PAK_DECODE_IN_RING_BUFFER_SMALL_MASK) & 0xFFFFFFFFFFFFF000ui64;

    PakFile_s* const pak = (PakFile_s*)AlignedMemAlloc()->Alloc(v34 + v35 + ringBufferOutSize + ringBufferStreamSize, 8);

    if (!pak)
    {
        loadedInfo->status = PAK_STATUS_ERROR;
        return false;
    }

    loadedInfo->pakFile = pak;

    pak->processedPageCount = 0;
    pak->firstPageIdx = 0;
    pak->patchCount = 0;
    pak->dword14 = 0;
    pak->numProcessedPointers = 0;
    pak->processedAssetCount = 0;
    pak->memoryData.someAssetCount = 0;
    pak->memoryData.numShiftedPointers = 0;

    PakGuidDescriptor_s* const guidBuf = (PakGuidDescriptor_s*)loadedInfo->allocator->Alloc(sizeof(PakGuidDescriptor_s) * pakHdr.usesCount + 8, 8);
    loadedInfo->guidDestriptors = guidBuf;

    guidBuf->unk1 = 0;
    guidBuf->unk2 = 0;

    pak->memoryData.pakHeader = pakHdr;

    pak->memoryData.pakId = pakId;
    pak->memoryData.fileSize = totalPakFileBufSize;

    pak->memoryData.assetLoadJobGroupId = pakHdr.assetCount
        ? JT_BeginJobGroup(0)
        : JT_JOB_GROUP_BASE_ID;

    uint8_t** v44 = (uint8_t**)((char*)pak + v89 + v90 + v80);
    pak->memoryData.memPageBuffers = v44;
    PakAsset_s** v45 = (PakAsset_s**)((char*)v44 + memPagePointersBufSize);
    pak->memoryData.ppAssetEntries = v45;
    pak->memoryData.loadedAssetIndices = (int*)&v45[pakHdr.assetCount];

    PakPatchFileHeader_s* p_patchDataHeader = &pak->memoryData.patchHeader;
    PakPatchFileHeader_s* p_patchFileHeader = (PakPatchFileHeader_s*)&pak->memoryData.patchHeader.decompressedSize;

    const uint16_t patchIndexCached = pak->memoryData.pakHeader.patchIndex;

    if (!patchIndexCached)
    {
        p_patchDataHeader = nullptr;
        p_patchFileHeader = &pak->memoryData.patchHeader;
    }

    pak->memoryData.patchDataHeader = (PakPatchDataHeader_s*)p_patchDataHeader;
    pak->memoryData.patchHeaders = p_patchFileHeader;
    uint16_t* v51 = (unsigned __int16*)&p_patchFileHeader[patchIndexCached];
    pak->memoryData.patchIndices = v51;
    char* v52 = (char*)&v51[patchIndexCached];
    char* v53 = &v52[pak->memoryData.pakHeader.streamingFilesBufSize[STREAMING_SET_MANDATORY]];
    pak->memoryData.streamingFilePaths[STREAMING_SET_MANDATORY] = v52;
    __int64 v54 = pak->memoryData.pakHeader.streamingFilesBufSize[STREAMING_SET_OPTIONAL];
    pak->memoryData.streamingFilePaths[STREAMING_SET_OPTIONAL] = v53;
    PakSlabHeader_s* v55 = (PakSlabHeader_s*)&v53[v54];
    __int64 v56 = pak->memoryData.pakHeader.memSlabCount;
    pak->memoryData.slabHeaders = v55;
    __int64 v57 = pak->memoryData.pakHeader.memPageCount;
    PakPageHeader_s* const v58 = (PakPageHeader_s*)&v55[v56];
    pak->memoryData.pageHeaders = v58;
    const uint32_t pointerCount = pak->memoryData.pakHeader.pointerCount;
    PakPage_u* const v60 = (PakPage_u*)&v58[v57];
    pak->memoryData.virtualPointers = v60;
    assetCount = pak->memoryData.pakHeader.assetCount;
    PakAsset_s* const v62 = (PakAsset_s*)&v60[pointerCount];
    pak->memoryData.assetEntries = v62;
    const uint32_t usesCount = pak->memoryData.pakHeader.usesCount;
    PakPage_u* pageDescriptors = (PakPage_u*)&v62[assetCount];
    pak->memoryData.pageDescriptors = pageDescriptors;
    const uint32_t dependentsCount = pak->memoryData.pakHeader.dependentsCount;
    uint32_t* const v66 = (uint32_t*)&pageDescriptors[usesCount];
    pak->memoryData.fileRelations = v66;
    const __int64 v67 = *(unsigned int*)pak->memoryData.pakHeader.unk2;
    uint32_t* const v68 = &v66[dependentsCount];
    pak->memoryData.ptr5E0 = v68;
    const __int64 v69 = *(unsigned int*)&pak->memoryData.pakHeader.unk2[4];
    pak->memoryData.ptr5F0 = nullptr;
    uint32_t* v70 = &v68[v67];
    pak->memoryData.ptr5E8 = v70;
    const __int64 v71 = (__int64)v70 + v69;
    pak->memoryData.ptr5F8 = (char*)v70 + v69;

    if (patchIndexCached)
    {
        PakPatchDataHeader_s* const patchDataHeader = pak->memoryData.patchDataHeader;
        if (patchDataHeader->editStreamSize)
        {
            *(_QWORD*)&pak->memoryData.ptr5F0 = v71;
            *(_QWORD*)&pak->memoryData.ptr5F8 = v71 + (unsigned int)patchDataHeader->editStreamSize;
        }
    }

    pak->memoryData.fileName = loadedInfo->fileName;
    pak->fileStream.readOffset = 0;
    pak->fileStream.fileSize = pakHdr.compressedSize;
    pak->fileStream.fileHandle = loadedInfo->fileHandle;
    loadedInfo->fileHandle = FS_ASYNC_FILE_INVALID;

    pak->fileStream.bufferMask = PAK_DECODE_IN_RING_BUFFER_MASK;

    uint8_t* const ringBuffer = (uint8_t*)(((unsigned __int64)pak + v35 + v34) & 0xFFFFFFFFFFFFF000ui64);

    pak->fileStream.buffer = ringBuffer;
    pak->fileStream.numDataChunksProcessed = 0;
    pak->fileStream.numDataChunks = 0;
    pak->fileStream.fileReadStatus = AsyncHandleStatus_s::Status_e::FS_ASYNC_CANCELLED;
    pak->fileStream.finishedLoadingPatches = 0;
    pak->fileStream.numLoadedFiles = 0;
    pak->fileStream.bytesStreamed = sizeof(PakFileHeader_s);
    pak->decompBuffer = &ringBuffer[ringBufferStreamSize];
    pak->inputBytePos = sizeof(PakFileHeader_s);
    pak->processedStreamCount = 0;
    pak->resetInBytePos = true;
    pak->updateBytePosPostProcess = false;
    pak->isCompressed = false;

    pak->headerSize = sizeof(PakFileHeader_s);

    pak->maxCopySize = isCompressed
        ? PAK_DECODE_OUT_RING_BUFFER_MASK
        : PAK_DECODE_IN_RING_BUFFER_MASK;

    memset(&pak->pakDecoder, 0, sizeof(pak->pakDecoder));

    pak->pakDecoder.outBufBytePos = sizeof(PakFileHeader_s);
    pak->pakDecoder.decompSize = sizeof(PakFileHeader_s);
    pak->memoryData.processedPatchedDataSize = sizeof(PakFileHeader_s);
    const uint64_t v77 = pakHdr.pointerCount + 2 * (pakHdr.patchIndex + (unsigned __int64)pakHdr.assetCount + 4i64 * pakHdr.assetCount + pakHdr.memSlabCount);

    pak->memoryData.field_2A8 = 0ull;
    pak->memoryData.patchData = nullptr;
    pak->memoryData.patchDataPtr = nullptr;
    pak->memoryData.bitBuf.m_dataBuf = 0;
    pak->memoryData.bitBuf.m_bitsAvailable = 0;
    pak->memoryData.patchDataOffset = 0;
    pak->memoryData.patchSrcSize = streamingFilesBufSize + (pakHdr.patchIndex != 0 ? 8 : 0) + 2 * (pakHdr.patchIndex + 6 * pakHdr.memPageCount + 4 * v77);
    pak->memoryData.patchDstPtr = (char*)&pak->memoryData.patchHeader;
    pak->memoryData.patchFunc = g_pakPatchApi[0];

    const bool isBasePatch = pakHdr.patchIndex == 0;
    pak->memoryData.numPatchBytesToProcess = pak->memoryData.pakHeader.decompressedSize + isBasePatch - sizeof(PakFileHeader_s);

    Pak_ProcessPakFile(pak);
    return true;
}

void V_PakParse::Detour(const bool bAttach) const
{
    if (v_Pak_Initialize && v_Pak_RegisterAsset && g_pakGlobals)
        DetourSetup(&v_Pak_Initialize, &Pak_Initialize, bAttach);

    DetourSetup(&v_Pak_SetupBuffersAndLoad, &Pak_SetupBuffersAndLoad, bAttach);

    DetourSetup(&v_Pak_LoadAsync, &Pak_LoadAsync, bAttach);
    DetourSetup(&v_Pak_UnloadAsync, &Pak_UnloadAsync, bAttach);
    if (Pak_IsDedicatedRuntime() && v_Pak_FreePakMemory)
        DetourSetup(&v_Pak_FreePakMemory, &Hk_Pak_FreePakMemory, bAttach);
    if (Pak_IsDedicatedRuntime() && v_Pak_CommitLoadedPaks)
        DetourSetup(&v_Pak_CommitLoadedPaks, &Hk_Pak_CommitLoadedPaks, bAttach);

    DetourSetup(&v_Pak_StartLoadingPak, &Pak_StartLoadingPak, bAttach);

    DetourSetup(&v_Pak_ProcessPakFile, &Pak_ProcessPakFile, bAttach);
    DetourSetup(&v_Pak_ResolveAssetRelations, &Pak_ResolveAssetRelations, bAttach);
    DetourSetup(&v_Pak_ProcessAssets, &Pak_ProcessAssets, bAttach);

    DetourSetup(&v_Pak_RunAssetLoadingJobs, &Pak_RunAssetLoadingJobs, bAttach);
}
