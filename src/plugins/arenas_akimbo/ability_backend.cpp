// No new detour, SDK ABI, export, VM ownership or retained entity pointers.
#include "core/stdafx.h"
#include "ability_backend.h"
#include "ability_policy.h"
#include "ability_native_pins.h"
#include <atomic>

namespace arenas::ability {
namespace {
using AddEffects = void (*)(void* root, int mask);
using Active = bool (*)();
unsigned char* image{};
AddEffects addEffects{};
Active serverActive{};
const DWORD* mainThread{};
const DWORD* serverThread{};
std::atomic<bool> enabled{};
const char* bindFailure = "not_attempted";
bool Refuse(const char* reason) { bindFailure = reason; return false; }
template<class T> T Read(const void* root, size_t offset) {
    T result{}; memcpy(&result, static_cast<const unsigned char*>(root) + offset, sizeof(result)); return result;
}
}

bool Bind(unsigned char* mainImage) {
    enabled = false;
    if (!mainImage) return Refuse("main_image_null");
    if (mainImage != reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr))) return Refuse("main_image_mismatch");
#define VERIFY_PIN(name) if (memcmp(mainImage + pins::name##Rva, pins::name, sizeof(pins::name)) != 0) return Refuse("pin_" #name)
    VERIFY_PIN(AddEffects); VERIFY_PIN(ParityLeaf); VERIFY_PIN(ServerIsActive);
    VERIFY_PIN(LifeStateName); VERIFY_PIN(LifeStateOffset); VERIFY_PIN(HealthName); VERIFY_PIN(HealthOffset);
    VERIFY_PIN(EFlagsName); VERIFY_PIN(EFlagsOffset); VERIFY_PIN(DeleteGuard);
#undef VERIFY_PIN
    // This EXE's export-name table is unsorted. Win32 GetProcAddress binary
    // search misses these names; use the same linear resolver as SDK threadtools.
    const auto mainId = CModule::GetExportedSymbol(reinterpret_cast<QWORD>(mainImage), "g_ThreadMainThreadID").RCast<const DWORD*>();
    const auto serverId = CModule::GetExportedSymbol(reinterpret_cast<QWORD>(mainImage), "g_ThreadServerFrameThreadID").RCast<const DWORD*>();
    if (reinterpret_cast<const unsigned char*>(mainId) != mainImage + 0x241E443C) return Refuse("main_thread_export");
    if (reinterpret_cast<const unsigned char*>(serverId) != mainImage + 0x171BC84) return Refuse("server_thread_export");
    image = mainImage;
    mainThread = mainId; serverThread = serverId;
    addEffects = reinterpret_cast<AddEffects>(mainImage + pins::AddEffectsRva);
    serverActive = reinterpret_cast<Active>(mainImage + pins::ServerIsActiveRva);
    enabled = true;
    bindFailure = "none";
    return true;
}
const char* BindFailure() { return bindFailure; }
void Disable() { enabled = false; }
bool Ready() { return enabled.load(); }
bool ServerExecutionThread() {
    // Called only from an executing owned SERVER VM; registration can occur on
    // a different OS thread, so its construction-thread ID is not authority.
    if (!Ready()) return false;
    const DWORD current = GetCurrentThreadId();
    return current != 0 && (current == *mainThread || current == *serverThread);
}
bool ServerWorldActive() {
    if (!Ready() || !ServerExecutionThread() || !serverActive()) return false;
    const auto* globals = Read<const unsigned char*>(image, pins::ServerGlobalsRva);
    return globals && Read<const void*>(globals, 0x78);
}
bool FullHandle(void* player, uint32_t index, uint32_t serial) {
    return player && NativeHandleMatches(index, serial, Read<uint32_t>(player, 8));
}
bool Alive(void* player) { return player && Read<unsigned char>(player, 0x499) == 0 && Read<int>(player, 0x48C) > 0; }
bool NotDeleting(void* player) { return player && (Read<uint32_t>(player, 0x230) & 1u) == 0; }
bool ValidEdict(void* player) { return player && Read<uint16_t>(player, 0x58) < (1u << 14); }
int Parity(void* player) { return player ? Read<int>(player, 0x6D40) : -1; }
bool NativeAddNoInterp(void* player) {
    // Exact native Win64 ABI: RCX is the unadjusted server player root, EDX=8.
    // The original owns repeat suppression, queueing, modulo8 and dirty writes.
    if (!player || !Ready() || !ServerWorldActive()) return false;
    addEffects(player, 8);
    return true; // Dispatch happened; native is allowed to preserve parity.
}
}
