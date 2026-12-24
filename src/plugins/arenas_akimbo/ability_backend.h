#pragma once
#include <cstdint>

namespace arenas::ability {
// Caller first verifies its matching supported EXE SHA256. Bind additionally
// validates all complete original caller/leaf bytes and guard signatures.
bool Bind(unsigned char* mainImage);
const char* BindFailure(); // Static stage label, safe for one startup refusal log.
void Disable();
bool Ready();
bool ServerExecutionThread();
bool ServerWorldActive();
bool FullHandle(void* player, uint32_t index, uint32_t serial);
bool Alive(void* player);
bool NotDeleting(void* player);
bool ValidEdict(void* player);
int Parity(void* player);
bool NativeAddNoInterp(void* player);
}
