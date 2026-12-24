#pragma once
namespace arenas::akimbo
{
struct PairSelectionContext
{
    bool registered{}, identitiesValid{};
    unsigned slot{2};
    int mode{2};
    bool mainActive{}, mateActive{}, foreignActiveAlt{};
    unsigned pendingMain{0xFF}, pendingAlt{0xFF};
};
enum class SelectionAction { Reject, RaiseMate, StowOwnMate };
inline bool LivePairSelection(const PairSelectionContext& c)
{ return c.registered && c.identitiesValid && c.slot < 2; }
struct OwnedOutgoingAlt
{
    bool registeredLive{}, sameOwner{}, actualMateMatches{}, pendingMateMatches{};
    unsigned slot{2};
};
inline bool CanPreparePairActivation(const PairSelectionContext& c,
    const OwnedOutgoingAlt& outgoing = {})
{
    if (!LivePairSelection(c) || c.mode != 0 ||
        (c.pendingMain != 0xFF && c.pendingMain != c.slot)) return false;
    const bool owned = outgoing.registeredLive && outgoing.sameOwner &&
        outgoing.slot < 2 && outgoing.slot != c.slot;
    if (c.foreignActiveAlt && !(owned && outgoing.actualMateMatches)) return false;
    return c.pendingAlt == 0xFF || c.pendingAlt == c.slot + 5 ||
        (owned && outgoing.pendingMateMatches && c.pendingAlt == outgoing.slot + 5);
}
inline SelectionAction FollowPairSelection(const PairSelectionContext& c)
{
    if (!LivePairSelection(c)) return SelectionAction::Reject;
    if (c.mode != 0) return SelectionAction::StowOwnMate;
    // A queued destination supersedes the outgoing actual main. A new main
    // can be legitimately pending while that outgoing weapon holsters.
    if ((c.pendingMain != 0xFF && c.pendingMain != c.slot) ||
        (!c.mainActive && c.pendingMain != c.slot))
        return SelectionAction::StowOwnMate;
    if (c.foreignActiveAlt ||
        (c.pendingAlt != 0xFF && c.pendingAlt != c.slot + 5))
        return SelectionAction::Reject;
    return SelectionAction::RaiseMate;
}
// A consumed alt request is already successful while its own main is still
// legitimately queued. Foreign pending destinations retain priority.
inline bool PairMateSelectionAccepted(const PairSelectionContext& c)
{
    return FollowPairSelection(c) == SelectionAction::RaiseMate &&
        (c.mateActive || c.pendingAlt == c.slot + 5);
}
// Diagnostic admission only: this does not rewrite the engine activity or
// enable firing/reload. Runtime must prove the pending callback context first.
inline bool PendingMateFirstDraw(const PairSelectionContext& c, unsigned hand, int activity)
{
    return LivePairSelection(c) && c.mode == 0 && hand == 1 &&
        (activity == 451 || activity == 633) && c.mateActive &&
        !c.foreignActiveAlt && c.pendingMain == c.slot &&
        (c.pendingAlt == 0xFF || c.pendingAlt == c.slot + 5);
}

}
