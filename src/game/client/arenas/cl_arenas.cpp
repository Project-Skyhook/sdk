//=============================================================================//
//
// Purpose: client support for the Arenas game mode scripts
//
//=============================================================================//
#include "core/stdafx.h"
#include "tier0/threadtools_iface.h"
#include "engine/client/cl_splitscreen.h"
#include "game/shared/vscript_gamedll_defs.h"
#include "game/client/cliententitylist.h"
#include "game/client/vscript_client.h"
#include "game/client/r1/c_weapon_x.h"
#include "public/edict.h"
#include "vscript/languages/squirrel_re/include/sqvm.h"
#include "vscript/languages/squirrel_re/vsquirrel.h"
#include "cl_arenas.h"
#include <atomic>
#include <cmath>

static bool (*v_C_BaseEntity__IsHiddenForLocalView)(C_BaseEntity*, int);

// The full native handle in the upper word prevents an old hide from affecting
// a replacement entity. The renderer can read these masks on its worker threads.
static std::atomic<uint64_t> s_scriptLocalRenderHides[MAX_EDICTS]{};

static bool SetScriptLocalRenderHidden(C_BaseEntity* entity, const CBaseHandle& handle, int viewSlot, bool hidden)
{
    if (!v_C_BaseEntity__IsHiddenForLocalView || !handle.IsValid() || entity->GetRefEHandle() != handle)
        return false;

    const auto fullHandle = static_cast<uint32_t>(handle.ToInt());
    const auto index = fullHandle & ENT_ENTRY_MASK;
    if (index == 0 || index >= MAX_EDICTS || viewSlot < 0 || viewSlot >= MAX_SPLITSCREEN_CLIENTS)
        return false;

    auto& entry = s_scriptLocalRenderHides[index];
    const uint64_t current = entry.load(std::memory_order_relaxed);
    uint32_t mask = (current >> 32) == fullHandle ? static_cast<uint32_t>(current) : 0;
    const uint32_t bit = 1u << viewSlot;
    if (((mask & bit) != 0) == hidden)
        return false;

    mask = hidden ? mask | bit : mask & ~bit;
    entry.store((static_cast<uint64_t>(fullHandle) << 32) | mask, std::memory_order_release);
    // The native local visibility setters use this virtual to refresh drawing.
    CallVFunc<void>(101, entity);
    return true;
}

static void ClearScriptLocalRenderHides()
{
    for (auto& entry : s_scriptLocalRenderHides)
        entry.store(0, std::memory_order_release);
}

static bool IsHiddenForLocalView(C_BaseEntity* entity, int viewSlot)
{
    // The native predicate at +0x618120 returns true to suppress rendering.
    if (entity && viewSlot >= 0 && viewSlot < MAX_SPLITSCREEN_CLIENTS)
    {
        const auto fullHandle = static_cast<uint32_t>(entity->GetRefEHandle().ToInt());
        const auto index = fullHandle & ENT_ENTRY_MASK;
        if (index > 0 && index < MAX_EDICTS)
        {
            const uint64_t current = s_scriptLocalRenderHides[index].load(std::memory_order_acquire);
            if ((current >> 32) == fullHandle && (static_cast<uint32_t>(current) & (1u << viewSlot)))
                return true;
        }
    }
    return v_C_BaseEntity__IsHiddenForLocalView(entity, viewSlot);
}

// Purpose: add or release a per-view render hide without touching replicated effects
//-----------------------------------------------------------------------------
static SQRESULT ClientScript_SetEntityLocalRenderHidden(HSQUIRRELVM v)
{
    SQInteger entityIndex = 0;
    SQInteger encodedHandle = 0;
    SQInteger viewSlot = -1;
    SQBool hidden = false;
    const auto finish = [v](bool changed)
    {
        sq_pushbool(v, changed);
        return SQ_OK;
    };

    if (SQ_FAILED(sq_getinteger(v, 2, &entityIndex)) ||
        SQ_FAILED(sq_getinteger(v, 3, &encodedHandle)) ||
        SQ_FAILED(sq_getinteger(v, 4, &viewSlot)) ||
        SQ_FAILED(sq_getbool(v, 5, &hidden)) ||
        entityIndex <= 0 || entityIndex >= MAX_EDICTS ||
        viewSlot < 0 || viewSlot >= MAX_SPLITSCREEN_CLIENTS ||
        !ThreadInMainThread() || !g_clientEntityList ||
        (hidden && !g_pSplitScreenMgr->IsValidSplitScreenSlot(static_cast<int>(viewSlot))))
        return finish(false);

    const int index = static_cast<int>(entityIndex);
    const CBaseHandle handle = g_clientEntityList->GetNetworkableHandle(index);
    auto* const entity = static_cast<C_BaseEntity*>(g_clientEntityList->LookupEntityByNetworkIndex(index));
    if (!entity || !handle.IsValid())
        return finish(false);

    // GetEncodedEHandle packs 14 entry bits and the low 10 serial bits.
    constexpr unsigned int scriptSerialMask = 0x3FF;
    const SQInteger expectedHandle = static_cast<SQInteger>(static_cast<unsigned int>(index) |
        ((static_cast<unsigned int>(handle.GetSerialNumber()) & scriptSerialMask) << MAX_EDICT_BITS));
    if (encodedHandle != expectedHandle)
        return finish(false);

    return finish(SetScriptLocalRenderHidden(entity, handle, static_cast<int>(viewSlot), hidden != 0));
}

//-----------------------------------------------------------------------------
// Purpose: project a raw viewmodel attachment into the world renderer
//-----------------------------------------------------------------------------
static bool ClientScript_IsPlayerEntity(C_BaseEntity* const entity)
{
    // The native client entity.IsPlayer binding uses this exact virtual
    // (client thunk RVA 0x3CC32C), independently of playlist/client limits.
    return entity && CallVFunc<bool>(151, entity);
}

static SQRESULT ClientScript_TransformViewModelPosition(HSQUIRRELVM v, const bool inverse)
{
    SQInteger playerIndex = 0;
    const SQVector3D* position = nullptr;
    if (SQ_FAILED(sq_getinteger(v, 2, &playerIndex)) ||
        SQ_FAILED(sq_getvector(v, 3, &position)) || !position ||
        !std::isfinite(position->x) || !std::isfinite(position->y) || !std::isfinite(position->z) ||
        !g_clientEntityList || playerIndex < 1 || playerIndex > MAX_PLAYERS ||
        !v_FormatViewModelAttachment)
    {
        v_SQVM_RaiseError(v, inverse
            ? "WorldToViewModelPosition requires a valid client player index and vector"
            : "ViewModelToWorldPosition requires a valid client player index and vector");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    const CBaseHandle playerHandle = g_clientEntityList->GetNetworkableHandle(playerIndex);
    C_BaseEntity* const player = static_cast<C_BaseEntity*>(g_clientEntityList->LookupEntityByNetworkIndex(playerIndex));
    if (!playerHandle.IsValid() || !ClientScript_IsPlayerEntity(player))
    {
        v_SQVM_RaiseError(v, inverse
            ? "WorldToViewModelPosition player is no longer available"
            : "ViewModelToWorldPosition player is no longer available");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    // Use the same paired FOV conversion as C_BaseViewModel::GetAttachment
    // and the native viewmodel particle attachment updater. World particles
    // use the forward direction; viewmodel particles use its inverse.
    Vector3D projected(position->x, position->y, position->z);
    v_FormatViewModelAttachment(player, &projected, inverse);
    if (!std::isfinite(projected.x) || !std::isfinite(projected.y) || !std::isfinite(projected.z))
    {
        v_SQVM_RaiseError(v, inverse
            ? "WorldToViewModelPosition produced a non-finite position"
            : "ViewModelToWorldPosition produced a non-finite position");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }
    const SQVector3D result(projected.x, projected.y, projected.z);
    sq_pushvector(v, &result);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ClientScript_ViewModelToWorldPosition(HSQUIRRELVM v)
{
    return ClientScript_TransformViewModelPosition(v, false);
}

static SQRESULT ClientScript_WorldToViewModelPosition(HSQUIRRELVM v)
{
    return ClientScript_TransformViewModelPosition(v, true);
}

struct alignas(8) WeaponGrenadeArcRequest
{
    unsigned char launchData[0x2C];
    float duration;
    unsigned char traceData[0x50];
};

struct alignas(8) WeaponGrenadeArcResult
{
    unsigned char startData[0x0C];
    float elapsedTime;
    float endpoint[3];
    unsigned char surfaceData[0x2C];
};

static_assert(sizeof(WeaponGrenadeArcRequest) == 0x80);
static_assert(offsetof(WeaponGrenadeArcRequest, duration) == 0x2C);
static_assert(sizeof(WeaponGrenadeArcResult) == 0x48);
static_assert(offsetof(WeaponGrenadeArcResult, endpoint) == 0x10);

// Runs the same first segment as the native arc preview. Weapons with
// multiple visual segments receive the endpoint before any later bounce.
static SQRESULT ClientScript_GetWeaponGrenadePreviewEndpoint(HSQUIRRELVM v)
{
    SQInteger playerIndex = 0;
    SQInteger weaponIndex = 0;
    if (SQ_FAILED(sq_getinteger(v, 2, &playerIndex)) ||
        SQ_FAILED(sq_getinteger(v, 3, &weaponIndex)) ||
        !g_clientEntityList ||
        !v_InitWeaponGrenadeArcRequest || !v_SimulateWeaponGrenadeArcSegment ||
        playerIndex < 1 || playerIndex > MAX_PLAYERS ||
        weaponIndex <= 0 || weaponIndex >= MAX_EDICTS)
    {
        v->PushNull();
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }

    const CBaseHandle playerHandle = g_clientEntityList->GetNetworkableHandle(playerIndex);
    const CBaseHandle weaponHandle = g_clientEntityList->GetNetworkableHandle(weaponIndex);
    // Resolve bounded network slots directly; retain serial-bearing handles
    // for inventory/owner equality instead of treating an encoded handle as an index.
    C_BaseEntity* const playerEntity = static_cast<C_BaseEntity*>(g_clientEntityList->LookupEntityByNetworkIndex(playerIndex));
    if (!playerHandle.IsValid() || !weaponHandle.IsValid() || !ClientScript_IsPlayerEntity(playerEntity))
    {
        v->PushNull();
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }
    C_Player* const player = static_cast<C_Player*>(playerEntity);
    if (!player->HasInventoryWeapon(weaponHandle))
    {
        v->PushNull();
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }

    // An inventory handle identifies a C_WeaponX. Check its native owner too
    // so a network update during equipping cannot preview another player's weapon.
    C_WeaponX* const weapon = reinterpret_cast<C_WeaponX*>(g_clientEntityList->LookupEntityByNetworkIndex(weaponIndex));
    if (!weapon || !weapon->IsOwnedBy(playerHandle))
    {
        v->PushNull();
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }

    WeaponGrenadeArcRequest request{};
    WeaponGrenadeArcResult result{};
    v_InitWeaponGrenadeArcRequest(&request, player, weapon);
    if (!std::isfinite(request.duration) || request.duration <= 0.0f)
    {
        v->PushNull();
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }

    v_SimulateWeaponGrenadeArcSegment(&request, &result);
    if (!std::isfinite(result.elapsedTime) || result.elapsedTime <= 0.0f ||
        !std::isfinite(result.endpoint[0]) || !std::isfinite(result.endpoint[1]) ||
        !std::isfinite(result.endpoint[2]))
    {
        v->PushNull();
        SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
    }

    const SQVector3D endpoint(result.endpoint[0], result.endpoint[1], result.endpoint[2]);
    sq_pushvector(v, &endpoint);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: substitute one localization token for a named RUI in this client level
//-----------------------------------------------------------------------------
static SQRESULT ClientScript_RuiSetLocalizationAlias(HSQUIRRELVM v)
{
    const SQChar* ruiName = nullptr;
    const SQChar* token = nullptr;
    const SQChar* replacement = nullptr;
    sq_getstring(v, 2, &ruiName);
    sq_getstring(v, 3, &token);
    sq_getstring(v, 4, &replacement);

    if (!VALID_CHARSTAR(ruiName) || !token || token[0] != '#' || !token[1] ||
        !replacement || replacement[0] != '#' || !replacement[1])
    {
        v_SQVM_RaiseError(v, "Expected a RUI name and two non-empty localization tokens beginning with #.");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    Rui_SetLocalizationAlias(ruiName, token, replacement);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ClientScript_RuiSetLayerHidden(HSQUIRRELVM v)
{
    const SQChar* ruiName = nullptr;
    SQInteger transformIndex = -1, expectedTransformCount = 0;
    SQBool hidden = false;
    const bool valid = SQ_SUCCEEDED(sq_getstring(v, 2, &ruiName)) &&
        SQ_SUCCEEDED(sq_getinteger(v, 3, &transformIndex)) &&
        SQ_SUCCEEDED(sq_getinteger(v, 4, &expectedTransformCount)) &&
        SQ_SUCCEEDED(sq_getbool(v, 5, &hidden));
    const bool applied = valid && VALID_CHARSTAR(ruiName) && transformIndex >= 0 && transformIndex < 4096 &&
        expectedTransformCount > 0 && expectedTransformCount <= 4096 &&
        Rui_SetLayerHidden(ruiName, static_cast<int>(transformIndex), static_cast<int>(expectedTransformCount), hidden != 0);
    sq_pushbool(v, applied);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//---------------------------------------------------------------------------------
// Purpose: update a laser particle effect by tracing along the forward axis
//          of its viewmodel attachment
//---------------------------------------------------------------------------------
static SQRESULT ClientScript_EffectBindViewModelTrace(HSQUIRRELVM v)
{
    SQInteger handle = -1, playerIndex = 0, attachment = 0;
    SQFloat length = 0.0f, range = 0.0f;
    const bool valid = SQ_SUCCEEDED(sq_getinteger(v, 2, &handle)) &&
        SQ_SUCCEEDED(sq_getinteger(v, 3, &playerIndex)) &&
        SQ_SUCCEEDED(sq_getfloat(v, 4, &length)) && SQ_SUCCEEDED(sq_getfloat(v, 5, &range)) &&
        SQ_SUCCEEDED(sq_getinteger(v, 6, &attachment));
    sq_pushbool(v, valid && ClientParticle_BindViewModelTrace(handle, playerIndex, length, range, attachment));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//---------------------------------------------------------------------------------
// Purpose: stop trace updates for the given laser particle effect
//---------------------------------------------------------------------------------
static SQRESULT ClientScript_EffectUnbindViewModelTrace(HSQUIRRELVM v)
{
    SQInteger handle = -1;
    if (SQ_SUCCEEDED(sq_getinteger(v, 2, &handle)))
        ClientParticle_UnbindViewModelTrace(handle);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//---------------------------------------------------------------------------------
static SQRESULT UIScript_Hud_SetRuiVariant(HSQUIRRELVM v)
{
    return Rui_SetPanelVariantFromScript(v);
}

static SQRESULT UIScript_Hud_ResetRuiVariant(HSQUIRRELVM v)
{
    return Rui_ResetPanelVariantFromScript(v);
}

static SQRESULT UIScript_RTK_Layout(HSQUIRRELVM v)
{
    return Rui_LayoutPrefabFromScript(v);
}

static SQRESULT UIScript_RTK_BindLayout(HSQUIRRELVM v)
{
    return Rui_LayoutPrefabFromScript(v);
}

static SQRESULT UIScript_Hud_GetRuiLayoutName(HSQUIRRELVM v)
{
    return Rui_GetPanelLayoutNameFromScript(v);
}


void Arenas_RegisterClientFunctions(CSquirrelVM* s)
{
    Arenas_ClientLevelShutdown();
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, EffectBindViewModelTrace, "Traces an attached viewmodel laser along its attachment's forward axis", "bool", "int effectHandle, int playerIndex, float beamLength, float traceRange, int attachment", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, EffectUnbindViewModelTrace, "Releases an opt-in viewmodel laser trace provider", "void", "int effectHandle", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, RuiSetLocalizationAlias, "Substitutes a localization token for an exact RUI header name until client level shutdown", "void", "string ruiName, string token, string replacement", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, RuiSetLayerHidden, "Opt-in hidden transform for an exact RUI header/layout until the next client level; hidden=false releases it", "bool", "string ruiName, int transformIndex, int expectedTransformCount, bool hidden", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, SetEntityLocalRenderHidden, "Sets or clears the client draw mask bit for a live entity and local view slot. Release only a hide that returned true", "bool", "int entityIndex, int encodedHandle, int viewSlot, bool hidden", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, ViewModelToWorldPosition, "Projects a raw viewmodel attachment position into the world renderer using the player's current native FOV setup", "vector", "int playerIndex, vector position", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, WorldToViewModelPosition, "Projects a world position into viewmodel particle coordinates using the player's current native FOV setup", "vector", "int playerIndex, vector position", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, GetWeaponGrenadePreviewEndpoint, "Gets the world-space endpoint of an owned weapon's first native grenade preview segment", "vector ornull", "int playerIndex, int weaponIndex", false);
}

void Arenas_RegisterUIFunctions(CSquirrelVM* s)
{
    DEFINE_UI_SCRIPTFUNC_NAMED(s, Hud_SetRuiVariant, "Sets an alternate RUI on a closed VGUI control and copies named compatible arguments", "bool", "var panel, string assetName, array< string > argsToCopy", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, Hud_ResetRuiVariant, "Restores the original RUI on a closed VGUI control", "bool", "var panel", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, RTK_Layout, "Resolves a packed RTK prefab into UI panel paths and bounds in design units", "table", "string prefab, int width, int height", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, RTK_BindLayout, "Binds a table or array and lays out the resulting RTK panels and list entries", "table", "string prefab, int width, int height, var model", false);
    DEFINE_UI_SCRIPTFUNC_NAMED(s, Hud_GetRuiLayoutName, "Returns the internal RUI layout name on a VGUI control", "string", "var panel", false);
}

void Arenas_ClientLevelShutdown()
{
    WeaponSpread_ClearBindings(WeaponSpreadRole::Client);
    ClientParticle_ClearViewModelTraces();
    Rui_ClearLocalizationAliases();
    Rui_ClearLayerHides();
    ClearScriptLocalRenderHides();
}

static void Arenas_DiscoverClient()
{
    Module_FindPattern(g_GameDll, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 81 EC B0 00 00 00 33 DB 41 0F B6 E8 48 8B F2 48 8B F9 48 85 C9")
    	.GetPtr(v_FormatViewModelAttachment);
    // These call sites belong to the client C_WeaponX arc preview, which has
    // a parallel server-side solver with a similar function prologue.
    const CMemory request = Module_FindPattern(g_GameDll, "E8 ?? ?? ?? ?? 8B 87 A0 1C 00 00 B9 03 00 00 00 F3 0F 10 45 DC 3B C1");
    if (request) CMemory(request).FollowNearCallSelf().GetPtr(v_InitWeaponGrenadeArcRequest);
    const CMemory segment = Module_FindPattern(g_GameDll, "E8 ?? ?? ?? ?? 32 DB 45 85 FF 0F 85 ?? ?? ?? ?? 44 38 BF B0 25 00 00");
    if (segment) CMemory(segment).FollowNearCallSelf().GetPtr(v_SimulateWeaponGrenadeArcSegment);
    Module_FindPattern(g_GameDll, "40 53 57 48 83 EC 28 8B DA 48 8B F9 48 85 C9 75 57 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 4C 89 74 24 50 85 DB").GetPtr(v_C_BaseEntity__IsHiddenForLocalView);
    ClientParticle_DiscoverViewModelTraceFunctions();
    Arenas_DiscoverRui();
}

static bool Arenas_AttachClientHooks()
{
    return v_FormatViewModelAttachment && v_InitWeaponGrenadeArcRequest && v_SimulateWeaponGrenadeArcSegment &&
        Arenas_QueueHook(&v_C_BaseEntity__IsHiddenForLocalView, IsHiddenForLocalView) &&
        Arenas_AttachParticleHooks() && Arenas_AttachRuiHooks();
}

//-----------------------------------------------------------------------------
// Purpose: find the engine functions and attach all client hooks, or none
//-----------------------------------------------------------------------------
bool Arenas_InitClient()
{
    Arenas_DiscoverClient();

    if (DetourTransactionBegin() != NO_ERROR)
        return false;
    if (DetourUpdateThread(GetCurrentThread()) != NO_ERROR || !Arenas_AttachClientHooks())
    {
        DetourTransactionAbort();
        return false;
    }
    return DetourTransactionCommit() == NO_ERROR;
}
