#pragma once
class CSquirrelVM;

// Paired weapons and the teleport helper for Arenas. When the hooks can't be
// attached the scripts see zero capabilities and use single weapons.
bool ArenasAkimbo_Init(bool dedicated);
void ArenasAkimbo_RegisterServerFunctions(CSquirrelVM* vm);
void ArenasAkimbo_RegisterClientFunctions(CSquirrelVM* vm);
