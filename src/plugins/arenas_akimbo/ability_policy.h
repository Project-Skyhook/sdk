#pragma once
#include <cstdint>

namespace arenas::ability {
constexpr int teleportNoInterpCapability = 1;
static_assert(teleportNoInterpCapability == 1, "Donor contract uses bit value 1");
inline int Capabilities(bool backend, bool attached, bool vmOwned) {
    return backend && attached && vmOwned ? teleportNoInterpCapability : 0;
}
inline bool CurrentGeneration(int64_t supplied, uint64_t active) {
    return supplied > 0 && static_cast<uint64_t>(supplied) == active;
}

struct Admission {
    bool backend{}, server{}, vmOwned{}, scriptThread{}, worldActive{};
    bool identityCurrent{}, actualPlayer{}, fullNativeHandle{}, alive{}, notDeleting{}, validEdict{}, validParity{};
};
inline bool Admitted(const Admission& a) {
    return a.backend && a.server && a.vmOwned && a.scriptThread && a.worldActive &&
        a.identityCurrent && a.actualPlayer && a.fullNativeHandle && a.alive &&
        a.notDeleting && a.validEdict && a.validParity;
}
inline bool ValidParity(int parity) { return parity >= 0 && parity < 8; }
inline bool NativeHandleMatches(uint32_t index, uint32_t serial, uint32_t handle) {
    return index > 0 && index < (1u << 14) && serial <= 0xffff && handle == (index | (serial << 16));
}
// No pointer/VM is retained. The caller supplies fresh admission both before
// and after the original native call, which can dispatch native work. Return
// observed parity unchanged if native AddEffects legitimately does no work.
template<class FreshAdmission, class NativeCall, class ReadParity>
int MarkNoInterp(FreshAdmission admission, NativeCall native, ReadParity parity) {
    if (!Admitted(admission())) return -1;
    if (!native()) return -1;
    if (!Admitted(admission())) return -1;
    const int observed = parity();
    return ValidParity(observed) ? observed : -1;
}
}
