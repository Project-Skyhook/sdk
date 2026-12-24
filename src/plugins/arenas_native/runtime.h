#pragma once
#include "core/stdafx.h"
#include "pluginsystem/iplugingameservices.h"
#include "pluginsystem/ipluginsystem.h"
#include "vscript/languages/squirrel_re/vsquirrel_bridge.h"

inline const PluginGameServices* g_host = nullptr;
inline CSquirrelVMBridge* g_vm = nullptr;

#define SCRIPT_REGISTER_FUNC(s, binding, typed) g_vm->RegisterFunction(s, &binding, typed)
#define SCRIPT_THROW_ERROR_FUNC(s, v) g_vm->ThrowError(s, v)
#include "vscript/languages/squirrel_re/vsquirrel.h"

// Stage all native hooks in a single transaction. No partial feature sets.
template<class T>
bool QueueHook(T* original, T hook, bool attach)
{
    if (!*original) return false;
    return (attach ? DetourAttach(original, hook) : DetourDetach(original, hook)) == NO_ERROR;
}

struct RuiInstance_s;
void RegisterClient(CSquirrelVM* vm);
void RegisterUi(CSquirrelVM* vm);
void LevelShutdown(bool server);
void FrameStage(int stage);
void DiscoverClient();
bool ClientHooks(bool attach);
bool ParticleHooks(bool attach);
bool RuiHooks(bool attach);
bool SpreadHooks(bool attach);
void Rui_AfterDraw(RuiInstance_s* instance);
void Rui_ClearLocalizationAliases();
void Rui_ClearLayerHides();
void Rui_SetLocalizationAlias(const char*, const char*, const char*);
bool Rui_SetLayerHidden(const char*, int, int, bool);
int Rui_SetPanelVariantFromScript(SQVM*);
int Rui_ResetPanelVariantFromScript(SQVM*);
int Rui_GetPanelLayoutNameFromScript(SQVM*);
void DiscoverRui();
class C_BaseEntity;
class C_Player;
class C_WeaponX;
class Vector3D;
struct WeaponGrenadeArcRequest;
struct WeaponGrenadeArcResult;
// Native viewmodel attachment projection; inverse=false maps a raw viewmodel
// attachment into the world renderer's projection, inverse=true reverses it.
inline void (*v_FormatViewModelAttachment)(C_BaseEntity* player, Vector3D* position, bool inverse);
inline void (*v_InitWeaponGrenadeArcRequest)(WeaponGrenadeArcRequest* request, C_Player* player, C_WeaponX* weapon);
inline void (*v_SimulateWeaponGrenadeArcSegment)(const WeaponGrenadeArcRequest* request, WeaponGrenadeArcResult* result);

bool ClientParticle_BindViewModelTrace(int effectHandle, int playerIndex, float beamLength, float traceRange, int attachment);
void ClientParticle_UnbindViewModelTrace(int effectHandle);
void ClientParticle_ClearViewModelTraces();
// Main-only world-hit cache preparation after interpolation, before render jobs.
void ClientParticle_PrepareViewModelTraces();
void ClientParticle_DiscoverViewModelTraceFunctions();

enum class WeaponSpreadRole
{
    Client,
    Server
};

void WeaponSpread_ClearBindings(WeaponSpreadRole role);
void WeaponSpread_RegisterClientFunctions(ScriptClassDescriptor_t* descriptor);
void WeaponSpread_RegisterServerFunctions(ScriptClassDescriptor_t* descriptor);
bool WeaponSpread_DiscoverFunctions(bool client, bool server);
