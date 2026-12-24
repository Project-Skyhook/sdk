#pragma once
#include "selection_policy.h"
namespace arenas::akimbo
{
inline bool MayNotifyPairedZoom(const PairSelectionContext& c, unsigned hand, bool mateExcluded)
{
    return LivePairSelection(c) && c.mode==0 && hand==0 &&
        c.mainActive && c.mateActive && !c.foreignActiveAlt && !mateExcluded &&
        c.pendingMain==0xFF && c.pendingAlt==0xFF;
}
}
