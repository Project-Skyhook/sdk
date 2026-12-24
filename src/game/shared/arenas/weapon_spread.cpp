//=============================================================================//
//
// Purpose: signed weapon spread kick, for weapons that tighten while firing
//
//=============================================================================//
#include "core/stdafx.h"
#include "game/shared/vscript_gamedll_defs.h"
#include "public/const.h"
#include "public/globalvars_base.h"
#include "vscript/vscript.h"
#include "vscript/languages/squirrel_re/include/sqvm.h"
#include "vscript/languages/squirrel_re/vsquirrel.h"
#include "weapon_spread.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <unordered_map>

namespace
{
using SpreadShot = void (*)(void* weapon, void* player);
using SpreadDecay = void (*)(void* weapon);
using SpreadGetter = float (*)(void* weapon);

struct NativeFunctions
{
    SpreadShot shot = nullptr;
    SpreadDecay decay = nullptr;
    SpreadGetter getter = nullptr;
    CGlobalVarsBase** globals = nullptr;
    const unsigned char* entityPool = nullptr;
    bool attached = false;
};

struct NativeLayout
{
    size_t playerData, hip, ads, kickTime, rate, delay;
    size_t predictionCount, predictionFlag, predictionByte, predictionEnabled, predictionTime;
};

// Actual S3 accumulator/getter/decay instructions establish these offsets.
// Do not derive them from the partially reversed client C_WeaponX layout.
constexpr NativeLayout layouts[] = {
    // Client
    {
        0x1368, // playerData
        0x1380, // hip
        0x1384, // ads
        0x1388, // kickTime
        0x2028, // rate
        0x202C, // delay
        0x18A4, // predictionCount
        0x27E0, // predictionFlag
        0x19F1, // predictionByte
        0x2A4C, // predictionEnabled
        0x1310  // predictionTime
    },
    // Server
    {
        0x1258, // playerData
        0x1270, // hip
        0x1274, // ads
        0x1278, // kickTime
        0x1F98, // rate
        0x1F9C, // delay
        0x1814, // predictionCount
        0x2750, // predictionFlag
        0x1961, // predictionByte
        0x29BC, // predictionEnabled
        0x1200  // predictionTime
    }
};

struct Binding
{
    int index = -1;
    unsigned int serial = 0;
    float minimum = 0.0f;
};

struct Registry
{
    std::mutex mutex;
    std::unordered_map<void*, Binding> weapons;
};

constexpr size_t maxBindings = 1024;
NativeFunctions native[2];
Registry registries[2];

//-----------------------------------------------------------------------------
// Purpose: map the client or server role to its array index
//-----------------------------------------------------------------------------
size_t RoleIndex(WeaponSpreadRole role)
{
    return static_cast<size_t>(role);
}

//-----------------------------------------------------------------------------
// Purpose: check that the native dependencies were found and the hooks are attached
//-----------------------------------------------------------------------------
bool AreSpreadHooksReady(WeaponSpreadRole role)
{
    const auto& functions = native[RoleIndex(role)];
    return functions.attached && functions.shot && functions.decay && functions.getter && functions.globals && functions.entityPool;
}

//-----------------------------------------------------------------------------
// Purpose: verify that the native slot still holds the same weapon and serial
//-----------------------------------------------------------------------------
bool MatchesWeaponEntitySlot(WeaponSpreadRole role, void* weapon, int index, unsigned int serial)
{
    if (index <= 0 || index >= MAX_EDICTS)
        return false;
    const auto* pool = native[RoleIndex(role)].entityPool;
    if (!pool)
        return false;
    // Native client getters use index*32; server getters use index*48.
    // Both compare the full serial at +8 before reading the entity at +0.
    const size_t stride = role == WeaponSpreadRole::Client ? 0x20 : 0x30;
    const CMemory info(pool + static_cast<size_t>(index) * stride);
    return info.GetValue<void*>() == weapon && info.Offset(8).GetValue<unsigned int>() == serial;
}

//-----------------------------------------------------------------------------
// Purpose: find the weapon in the native entity pool and capture its slot and serial
//-----------------------------------------------------------------------------
bool FindWeaponEntitySlot(WeaponSpreadRole role, void* weapon, Binding& binding)
{
    // Registration is infrequent. A bounded scan avoids assuming a native
    // entity handle member offset or using the SDK's unmasked handle lookup.
    for (int index = 1; index < MAX_EDICTS; ++index)
    {
        const auto* pool = native[RoleIndex(role)].entityPool;
        if (!pool)
            return false;
        const size_t stride = role == WeaponSpreadRole::Client ? 0x20 : 0x30;
        const CMemory info(pool + static_cast<size_t>(index) * stride);
        if (info.GetValue<void*>() == weapon)
        {
            binding.index = index;
            binding.serial = info.Offset(8).GetValue<unsigned int>();
            return true;
        }
    }
    return false;
}

//-----------------------------------------------------------------------------
// Purpose: look up the weapon binding and discard it if its entity slot was recycled
//-----------------------------------------------------------------------------
bool FindLiveSpreadBinding(WeaponSpreadRole role, void* weapon, Binding& binding)
{
    auto& registry = registries[RoleIndex(role)];
    std::lock_guard<std::mutex> lock(registry.mutex);
    const auto found = registry.weapons.find(weapon);
    if (found == registry.weapons.end())
        return false;
    if (!MatchesWeaponEntitySlot(role, weapon, found->second.index, found->second.serial))
    {
        registry.weapons.erase(found);
        return false;
    }
    binding = found->second;
    return true;
}

//-----------------------------------------------------------------------------
// Purpose: update a spread kick field and notify server replication before the write
//-----------------------------------------------------------------------------
void WriteSpreadKick(WeaponSpreadRole role, void* weapon, size_t offset, float value)
{
    auto* field = reinterpret_cast<float*>(static_cast<unsigned char*>(weapon) + offset);
    if (*field == value)
        return;
    if (role == WeaponSpreadRole::Server)
    {
        // Both native SERVER spread paths notify this component before a
        // field write; preserve replication/prediction's dirty tracking.
        void* component = static_cast<unsigned char*>(weapon) + layouts[RoleIndex(role)].playerData;
        CallVFunc<void>(0, component, field);
    }
    *field = value;
}

//-----------------------------------------------------------------------------
// Purpose: enforce the registered lower bound on the hip-fire and ADS spread kicks
//-----------------------------------------------------------------------------
void ClampSpreadKicksToMinimum(WeaponSpreadRole role, void* weapon, const Binding& binding)
{
    const CMemory weaponMemory(weapon);
    const auto& layout = layouts[RoleIndex(role)];
    for (size_t offset : {layout.hip, layout.ads})
    {
        const float value = weaponMemory.Offset(offset).GetValue<float>();
        if (std::isfinite(value) && value < binding.minimum)
        {
            WriteSpreadKick(role, weapon, offset, binding.minimum);
        }
    }
}

//-----------------------------------------------------------------------------
// Purpose: read native simulation time and frame delta, including the prediction time override
//-----------------------------------------------------------------------------
bool GetSpreadSimulationTime(WeaponSpreadRole role, void* weapon, float& time, float& dt)
{
    auto* globals = *native[RoleIndex(role)].globals;
    if (!globals)
        return false;
    // Use the exact native source fields: +28 current simulation time,
    // +30 frame delta, with the same weapon prediction-time override.
    const CMemory globalsMemory(globals);
    time = globalsMemory.Offset(0x28).GetValue<float>();
    dt = globalsMemory.Offset(0x30).GetValue<float>();
    const CMemory weaponMemory(weapon);
    const auto& layout = layouts[RoleIndex(role)];
    if ((weaponMemory.Offset(layout.predictionCount).GetValue<int>() > 0 ||
         (weaponMemory.Offset(layout.predictionFlag).GetValue<int>() == 0 &&
          weaponMemory.Offset(layout.predictionByte).GetValue<unsigned char>() == 0)) &&
        weaponMemory.Offset(layout.predictionEnabled).GetValue<int>() > 0)
        time = weaponMemory.Offset(layout.predictionTime).GetValue<float>();
    return std::isfinite(time) && std::isfinite(dt) && dt >= 0.0f;
}

//-----------------------------------------------------------------------------
// Purpose: move negative spread kicks toward zero using the native delay and rate
//-----------------------------------------------------------------------------
void RecoverNegativeSpreadKicks(WeaponSpreadRole role, void* weapon, const Binding& binding)
{
    const auto& layout = layouts[RoleIndex(role)];
    float time, dt;
    if (!GetSpreadSimulationTime(role, weapon, time, dt))
        return;
    const CMemory weaponMemory(weapon);
    const float lastKick = weaponMemory.Offset(layout.kickTime).GetValue<float>();
    const float delay = weaponMemory.Offset(layout.delay).GetValue<float>();
    const float rate = weaponMemory.Offset(layout.rate).GetValue<float>();
    if (!std::isfinite(lastKick) || !std::isfinite(delay) || !std::isfinite(rate) ||
        rate < 0.0f || time < lastKick + delay)
        return;
    const float delta = rate * dt;
    if (!std::isfinite(delta) || delta <= 0.0f)
        return;
    for (size_t offset : {layout.hip, layout.ads})
    {
        const float value = weaponMemory.Offset(offset).GetValue<float>();
        if (std::isfinite(value) && value < 0.0f)
        {
            // This is the donor negative branch. Native S3 handles positive
            // recovery immediately afterward using the same rate and delay.
            const float recovered = (std::min)(0.0f, (std::max)(binding.minimum, value) + delta);
            WriteSpreadKick(role, weapon, offset, recovered);
        }
    }
}

//-----------------------------------------------------------------------------
// Purpose: enable or update signed spread for a live weapon and clamp its current kicks
//-----------------------------------------------------------------------------
bool SetSpreadKickMinimum(WeaponSpreadRole role, void* weapon, float minimum)
{
    if (!AreSpreadHooksReady(role) || !weapon || !std::isfinite(minimum) || minimum > 0.0f ||
        !ThreadInMainOrServerFrameThread())
        return false;
    Binding binding;
    if (!FindWeaponEntitySlot(role, weapon, binding))
        return false;
    binding.minimum = minimum;
    auto& registry = registries[RoleIndex(role)];
    {
        std::lock_guard<std::mutex> lock(registry.mutex);
        auto found = registry.weapons.find(weapon);
        if (found == registry.weapons.end())
        {
            for (auto entry = registry.weapons.begin(); entry != registry.weapons.end();)
                if (!MatchesWeaponEntitySlot(role, entry->first, entry->second.index, entry->second.serial))
                    entry = registry.weapons.erase(entry);
                else
                    ++entry;
            if (registry.weapons.size() >= maxBindings)
                return false;
            registry.weapons.emplace(weapon, binding);
        }
        else
        {
            if (found->second.index == binding.index && found->second.serial == binding.serial)
            {


            }
            found->second = binding;
        }
    }
    ClampSpreadKicksToMinimum(role, weapon, binding);
    return true;
}

//-----------------------------------------------------------------------------
// Purpose: release a weapon binding and keep its current spread kicks
//-----------------------------------------------------------------------------
void ClearSpreadKickMinimum(WeaponSpreadRole role, void* weapon)
{
    auto& registry = registries[RoleIndex(role)];
    std::lock_guard<std::mutex> lock(registry.mutex);
    registry.weapons.erase(weapon);
}

//-----------------------------------------------------------------------------
// Purpose: run the native shot kick, then clamp kicks for a bound weapon
//-----------------------------------------------------------------------------
void ApplyShotSpreadKick(WeaponSpreadRole role, void* weapon, void* player)
{
    native[RoleIndex(role)].shot(weapon, player);
    Binding binding;
    if (FindLiveSpreadBinding(role, weapon, binding))
        ClampSpreadKicksToMinimum(role, weapon, binding);
}

//-----------------------------------------------------------------------------
// Purpose: recover negative kicks for a bound weapon before running native recovery
//-----------------------------------------------------------------------------
void UpdateSpreadKickRecovery(WeaponSpreadRole role, void* weapon)
{
    Binding binding;
    if (FindLiveSpreadBinding(role, weapon, binding))
        RecoverNegativeSpreadKicks(role, weapon, binding);
    native[RoleIndex(role)].decay(weapon);
}

//-----------------------------------------------------------------------------
// Purpose: floor the native total spread at zero for a bound weapon when the value is finite
//-----------------------------------------------------------------------------
float GetTotalSpread(WeaponSpreadRole role, void* weapon)
{
    const float spread = native[RoleIndex(role)].getter(weapon);
    Binding binding;
    return FindLiveSpreadBinding(role, weapon, binding) && std::isfinite(spread) ? (std::max)(0.0f, spread) : spread;
}

//-----------------------------------------------------------------------------
// Purpose: route the client shot hook through the shared spread logic
//-----------------------------------------------------------------------------
void ClientApplyShotSpreadKick(void* weapon, void* player)
{
    ApplyShotSpreadKick(WeaponSpreadRole::Client, weapon, player);
}

//-----------------------------------------------------------------------------
// Purpose: route the server shot hook through the shared spread logic
//-----------------------------------------------------------------------------
void ServerApplyShotSpreadKick(void* weapon, void* player)
{
    ApplyShotSpreadKick(WeaponSpreadRole::Server, weapon, player);
}

//-----------------------------------------------------------------------------
// Purpose: route the client recovery hook through the shared spread logic
//-----------------------------------------------------------------------------
void ClientUpdateSpreadKickRecovery(void* weapon)
{
    UpdateSpreadKickRecovery(WeaponSpreadRole::Client, weapon);
}

//-----------------------------------------------------------------------------
// Purpose: route the server recovery hook through the shared spread logic
//-----------------------------------------------------------------------------
void ServerUpdateSpreadKickRecovery(void* weapon)
{
    UpdateSpreadKickRecovery(WeaponSpreadRole::Server, weapon);
}

//-----------------------------------------------------------------------------
// Purpose: route the client total spread hook through the shared getter
//-----------------------------------------------------------------------------
float ClientGetTotalSpread(void* weapon)
{
    return GetTotalSpread(WeaponSpreadRole::Client, weapon);
}

//-----------------------------------------------------------------------------
// Purpose: route the server total spread hook through the shared getter
//-----------------------------------------------------------------------------
float ServerGetTotalSpread(void* weapon)
{
    return GetTotalSpread(WeaponSpreadRole::Server, weapon);
}

//-----------------------------------------------------------------------------
// Purpose: read the requested weapon kick minimum from Squirrel and return whether it was accepted
//-----------------------------------------------------------------------------
template <WeaponSpreadRole role>
static SQRESULT ScriptSetWeaponSpreadKickMinimum(HSQUIRRELVM v)
{
    SQEntity weapon = nullptr;
    if (!v_sq_getentity(v, &weapon))
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    SQFloat minimum = 0.0f;
    const bool valid = SQ_SUCCEEDED(sq_getfloat(v, 2, &minimum));
    sq_pushbool(v, valid && SetSpreadKickMinimum(role, weapon, minimum));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: release the signed spread binding for the weapon passed by Squirrel
//-----------------------------------------------------------------------------
template <WeaponSpreadRole role>
static SQRESULT ScriptClearWeaponSpreadKickMinimum(HSQUIRRELVM v)
{
    SQEntity weapon = nullptr;
    if (!v_sq_getentity(v, &weapon))
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    ClearSpreadKickMinimum(role, weapon);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: expose the signed spread methods on the weapon script class
//-----------------------------------------------------------------------------
template <WeaponSpreadRole role>
void RegisterWeaponSpreadScriptFunctions(ScriptClassDescriptor_t* descriptor)
{
    descriptor->AddFunction("SetWeaponSpreadKickMinimum", "ScriptSetWeaponSpreadKickMinimum",
        "Opts this weapon into bounded signed spread kick and native-rate negative recovery; minimum must be finite and <= 0",
        "bool", "float minimum", false, ScriptSetWeaponSpreadKickMinimum<role>);
    descriptor->AddFunction("ClearWeaponSpreadKickMinimum", "ScriptClearWeaponSpreadKickMinimum",
        "Releases this weapon's signed spread support without resetting its current kick",
        "void", "", false, ScriptClearWeaponSpreadKickMinimum<role>);
}
} // namespace

//-----------------------------------------------------------------------------
// Purpose: clear the registered weapons for one role on reset or detachment
//-----------------------------------------------------------------------------
void WeaponSpread_ClearBindings(WeaponSpreadRole role)
{
    auto& registry = registries[RoleIndex(role)];
    std::lock_guard<std::mutex> lock(registry.mutex);
    registry.weapons.clear();
}

//-----------------------------------------------------------------------------
// Purpose: register the signed spread methods on the client weapon script class
//-----------------------------------------------------------------------------
void WeaponSpread_RegisterClientFunctions(ScriptClassDescriptor_t* descriptor)
{
    RegisterWeaponSpreadScriptFunctions<WeaponSpreadRole::Client>(descriptor);
}

//-----------------------------------------------------------------------------
// Purpose: register the signed spread methods on the server weapon script class
//-----------------------------------------------------------------------------
void WeaponSpread_RegisterServerFunctions(ScriptClassDescriptor_t* descriptor)
{
    RegisterWeaponSpreadScriptFunctions<WeaponSpreadRole::Server>(descriptor);
}

//-----------------------------------------------------------------------------
// Purpose: locate native spread functions, globals and entity pools for the requested roles
//-----------------------------------------------------------------------------
static bool WeaponSpread_DiscoverFunctions(bool discoverClient, bool discoverServer)
{
    if (discoverClient)
    {
        auto& client = native[RoleIndex(WeaponSpreadRole::Client)];
        Module_FindPattern(g_GameDll, "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 E8 ?? ?? ?? ?? 84 C0 0F 85 60 01 00 00").GetPtr(client.shot);
        Module_FindPattern(g_GameDll, "48 89 5C 24 10 48 89 6C 24 18 57 48 83 EC 20 48 8B D9 48 8D 2D ?? ?? ?? ?? 8B 89 00 13 00 00 83 F9 FF 74 27").GetPtr(client.decay);
        Module_FindPattern(g_GameDll, "40 53 48 83 EC 20 8B 81 00 13 00 00 48 8B D9 83 F8 FF 74 63 0F B7 C8 48 8D 15 ?? ?? ?? ?? 48 C1 E1 05").GetPtr(client.getter);
        if (client.decay)
        {
            const CMemory ref = CMemory(client.decay).FindPatternSelf("48 8B 05", CMemory::Direction::DOWN, 0x90);
            if (ref) CMemory(ref).ResolveRelativeAddressSelf(3, 7).GetPtr(client.globals);
        }
        if (client.getter)
        {
            const CMemory ref = CMemory(client.getter).FindPatternSelf("48 8D 15", CMemory::Direction::DOWN, 0x40);
            if (ref) CMemory(ref).ResolveRelativeAddressSelf(3, 7).GetPtr(client.entityPool);
        }
    }

    if (discoverServer)
    {
        auto& server = native[RoleIndex(WeaponSpreadRole::Server)];
        Module_FindPattern(g_GameDll, "48 89 5C 24 18 57 48 83 EC 30 48 8B FA 48 8B D9 E8 ?? ?? ?? ?? 84 C0 0F 85 EA 01 00 00").GetPtr(server.shot);
        Module_FindPattern(g_GameDll, "48 89 5C 24 10 57 48 83 EC 40 48 8B D9 8B 89 F0 11 00 00 83 F9 FF 74 33 0F B7 C1 C1 E9 10 48 8D 3C 40").GetPtr(server.decay);
        Module_FindPattern(g_GameDll, "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 8B 89 F0 11 00 00 83 F9 FF 74 59 0F B7 C1 C1 E9 10 48 8D 3C 40").GetPtr(server.getter);
        if (server.decay)
        {
            const CMemory ref = CMemory(server.decay).FindPatternSelf("48 8B 05", CMemory::Direction::DOWN, 0x90);
            if (ref) CMemory(ref).ResolveRelativeAddressSelf(3, 7).GetPtr(server.globals);
        }
        if (server.getter)
        {
            const CMemory ref = CMemory(server.getter).FindPatternSelf("48 8D 05", CMemory::Direction::DOWN, 0x40);
            if (ref) CMemory(ref).ResolveRelativeAddressSelf(3, 7).GetPtr(server.entityPool);
        }
    }
    const auto ready = [](const NativeFunctions& f) {
        return f.shot && f.decay && f.getter && f.globals && f.entityPool;
    };
    return (!discoverClient || ready(native[0])) && (!discoverServer || ready(native[1]));
}

//-----------------------------------------------------------------------------
// Purpose: queue the hooks of every side that was found
//-----------------------------------------------------------------------------
static bool WeaponSpread_AttachHooks()
{
    for (size_t i = 0; i < 2; ++i)
    {
        auto& functions = native[i];
        if (!functions.shot && !functions.decay && !functions.getter) continue;
        if (!Arenas_QueueHook(&functions.shot, i == 0 ? ClientApplyShotSpreadKick : ServerApplyShotSpreadKick) ||
            !Arenas_QueueHook(&functions.decay, i == 0 ? ClientUpdateSpreadKickRecovery : ServerUpdateSpreadKickRecovery) ||
            !Arenas_QueueHook(&functions.getter, i == 0 ? ClientGetTotalSpread : ServerGetTotalSpread))
            return false;
    }
    return true;
}

//-----------------------------------------------------------------------------
// Purpose: find the engine functions and attach the hooks, or none of them
//-----------------------------------------------------------------------------
bool WeaponSpread_Init(bool client, bool server)
{
    if (!WeaponSpread_DiscoverFunctions(client, server) || DetourTransactionBegin() != NO_ERROR)
        return false;
    if (DetourUpdateThread(GetCurrentThread()) != NO_ERROR || !WeaponSpread_AttachHooks())
    {
        DetourTransactionAbort();
        return false;
    }
    if (DetourTransactionCommit() != NO_ERROR)
        return false;

    native[RoleIndex(WeaponSpreadRole::Client)].attached = client;
    native[RoleIndex(WeaponSpreadRole::Server)].attached = server;
    return true;
}
