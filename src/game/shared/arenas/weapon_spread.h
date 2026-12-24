#pragma once
#include "thirdparty/detours/include/detours.h"

struct ScriptClassDescriptor_t;

// Queues a hook in the current detour transaction.
template<class T>
bool Arenas_QueueHook(T* original, T hook)
{
    return *original && DetourAttach(original, hook) == NO_ERROR;
}

enum class WeaponSpreadRole
{
    Client,
    Server
};

bool WeaponSpread_Init(bool client, bool server);
void WeaponSpread_ClearBindings(WeaponSpreadRole role);
void WeaponSpread_RegisterClientFunctions(ScriptClassDescriptor_t* descriptor);
void WeaponSpread_RegisterServerFunctions(ScriptClassDescriptor_t* descriptor);
