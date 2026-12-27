#pragma once
#include "game/shared/arenas/weapon_spread.h"

struct SQVM;
class CSquirrelVM;
struct RuiInstance_s;

// Called once at startup. The script functions are registered either way, and
// report failure to the script when the engine functions weren't found.
bool Arenas_InitClient();
void Arenas_RegisterClientFunctions(CSquirrelVM* s);
void Arenas_RegisterUIFunctions(CSquirrelVM* s);
void Arenas_ClientLevelShutdown();
void Arenas_ClientFrameStage(int stage);

void Arenas_DiscoverRui();
bool Arenas_AttachRuiHooks();
bool Arenas_AttachParticleHooks();

void Rui_AfterDraw(RuiInstance_s* instance);
void Rui_ClearLocalizationAliases();
void Rui_ClearLayerHides();
void Rui_SetLocalizationAlias(const char* ruiName, const char* token, const char* replacement);
bool Rui_SetLayerHidden(const char* ruiName, int transformIndex, int expectedTransformCount, bool hidden);
int Rui_SetPanelVariantFromScript(SQVM* vm);
int Rui_ResetPanelVariantFromScript(SQVM* vm);
int Rui_GetPanelLayoutNameFromScript(SQVM* vm);
int Rui_LayoutPrefabFromScript(SQVM* vm);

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
