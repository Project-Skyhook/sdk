#pragma once
#include "selection_policy.h"
namespace arenas::akimbo
{
inline bool NativeDrawActivity(int activity)
{ return activity==449 || activity==451 || activity==632 || activity==633; }
inline bool NativeMappedDrawActivity(int activity)
{ return activity==632 || activity==633; }
// Complete live identities/ownership/inventory/class are established by the
// caller's Validate. Draw presentation only: target hand must actually own
// its native active handle and the other hand must be a precise pending
// request. A foreign actual alt, destination or native excluded mate wins.
inline bool AdmitPendingDrawTransition(const PairSelectionContext& c,
    unsigned hand, int activity, bool excludedMate)
{
    if (!LivePairSelection(c) || c.mode!=0 || hand>1 || !NativeDrawActivity(activity) ||
        excludedMate || c.foreignActiveAlt ||
        (c.pendingMain!=0xFF && c.pendingMain!=c.slot) ||
        (c.pendingAlt!=0xFF && c.pendingAlt!=c.slot+5) ||
        (c.mainActive && c.mateActive)) return false;
    return hand==0 ? c.mainActive && c.pendingAlt==c.slot+5 :
        c.mateActive && c.pendingMain==c.slot;
}
// Every mapper invocation installs either its own scoped context or nullptr,
// so a nested unrelated/non-draw mapper cannot inherit an outer draw lease.
template<class T> class RestoringDrawScope
{
    T*& slot;
    T* previous;
public:
    RestoringDrawScope(T*& target,T* value):slot(target),previous(target){slot=value;}
    ~RestoringDrawScope(){slot=previous;}
    RestoringDrawScope(const RestoringDrawScope&)=delete;
    RestoringDrawScope& operator=(const RestoringDrawScope&)=delete;
};
}
