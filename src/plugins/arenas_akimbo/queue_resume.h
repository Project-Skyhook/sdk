#pragma once
#include "selection_policy.h"
namespace arenas::akimbo
{
// Only a deferred native request for this current main's own mate may be
// resumed. The caller also requires original native selection/busy admission.
// A non-FF unrecognized actual alt sets foreignActiveAlt in the native reader.
inline bool MayResumePendingMate(const PairSelectionContext& c)
{
    return FollowPairSelection(c)==SelectionAction::RaiseMate &&
        c.mainActive && !c.mateActive && !c.foreignActiveAlt &&
        c.pendingAlt==c.slot+5;
}
inline bool NativeMateResumeReady(const PairSelectionContext& c,
    bool originalBusy,bool originalCanSelect)
{ return MayResumePendingMate(c) && !originalBusy && originalCanSelect; }
}
