#include "selection_policy.h"
#include <cassert>
#include <initializer_list>
using namespace arenas::akimbo;
PairSelectionContext Live(unsigned slot=0)
{
    PairSelectionContext c{};c.registered=true;c.identitiesValid=true;c.slot=slot;c.mode=0;return c;
}
int main()
{
    auto c=Live();
    // Empty main hand is valid for an explicit fresh grant, not an automatic
    // request to steal selection from another owned inventory weapon.
    assert(CanPreparePairActivation(c));
    assert(FollowPairSelection(c)==SelectionAction::StowOwnMate);
    c.pendingMain=0;
    assert(FollowPairSelection(c)==SelectionAction::RaiseMate);
    c.mainActive=true;c.pendingMain=1;
    assert(FollowPairSelection(c)==SelectionAction::StowOwnMate);
    assert(!CanPreparePairActivation(c));
    c=Live(1);c.pendingMain=1; // Incoming pair while old main is still active.
    assert(!c.mainActive && FollowPairSelection(c)==SelectionAction::RaiseMate);
    c.pendingMain=0xFF;c.mainActive=true;
    assert(FollowPairSelection(c)==SelectionAction::RaiseMate);
    c.foreignActiveAlt=true;
    assert(!CanPreparePairActivation(c));
    assert(FollowPairSelection(c)==SelectionAction::Reject);
    c.foreignActiveAlt=false;c.pendingAlt=2;
    assert(!CanPreparePairActivation(c));
    assert(FollowPairSelection(c)==SelectionAction::Reject);
    c.pendingAlt=6;c.mateActive=true;
    assert(CanPreparePairActivation(c));
    assert(FollowPairSelection(c)==SelectionAction::RaiseMate);
    for(int mode:{1,2,-1,3})
    {
        c.mode=mode;assert(!CanPreparePairActivation(c));
        assert(FollowPairSelection(c)==SelectionAction::StowOwnMate);
    }
    c=Live();c.mainActive=true;c.identitiesValid=false; // Destroyed/reused/null identity.
    assert(!CanPreparePairActivation(c));
    assert(FollowPairSelection(c)==SelectionAction::Reject);
    c.identitiesValid=true;c.registered=false;
    assert(!CanPreparePairActivation(c));
    assert(FollowPairSelection(c)==SelectionAction::Reject);
    c=Live(2);assert(!CanPreparePairActivation(c));
    assert(FollowPairSelection(c)==SelectionAction::Reject);
    c=Live();c.pendingMain=9;assert(!CanPreparePairActivation(c));
    assert(FollowPairSelection(c)==SelectionAction::StowOwnMate);
    // Two registered pairs: queued B first stows only A, then allows B to
    // raise before main B activates. A foreign ability always rejects B.
    auto a=Live(0),b=Live(1);a.mainActive=true;a.mateActive=true;
    a.pendingMain=b.pendingMain=1;b.foreignActiveAlt=true;
    assert(FollowPairSelection(a)==SelectionAction::StowOwnMate);
    assert(FollowPairSelection(b)==SelectionAction::Reject);
    b.foreignActiveAlt=false;
    assert(FollowPairSelection(b)==SelectionAction::RaiseMate);
    b.foreignActiveAlt=true;b.pendingAlt=4;
    assert(FollowPairSelection(b)==SelectionAction::Reject);
    // Null/unregistered context cannot queue, raise or stow anything.
    PairSelectionContext null{};
    assert(!CanPreparePairActivation(null));
    assert(FollowPairSelection(null)==SelectionAction::Reject);
    // Explicit grant may release another live registered OWNED pair's mate,
    // after queuing incoming main. Unregistered/stale/foreign hands never qualify.
    auto incoming=Live(1);incoming.foreignActiveAlt=true;
    OwnedOutgoingAlt outgoing{};outgoing.registeredLive=outgoing.sameOwner=true;
    outgoing.actualMateMatches=true;outgoing.slot=0;
    assert(CanPreparePairActivation(incoming,outgoing));
    incoming.pendingAlt=5;outgoing.pendingMateMatches=true;
    assert(CanPreparePairActivation(incoming,outgoing));
    incoming.pendingAlt=2;assert(!CanPreparePairActivation(incoming,outgoing));
    incoming.pendingAlt=0xFF;outgoing.registeredLive=false;
    assert(!CanPreparePairActivation(incoming,outgoing));
    outgoing.registeredLive=true;outgoing.sameOwner=false;
    assert(!CanPreparePairActivation(incoming,outgoing));
    outgoing.sameOwner=true;outgoing.actualMateMatches=false;
    assert(!CanPreparePairActivation(incoming,outgoing));
    outgoing.actualMateMatches=true;incoming.pendingMain=0;
    assert(!CanPreparePairActivation(incoming,outgoing));

    // Actual owned mate with a legitimately pending main is a successful
    // consumed selection. Do not activate that mate again or roll main back.
    for(unsigned slot=0;slot<2;++slot)
    {
        auto pending=Live(slot);pending.pendingMain=slot;pending.mateActive=true;
        assert(PairMateSelectionAccepted(pending));
        pending.pendingMain=0xFF;assert(!PairMateSelectionAccepted(pending));
        pending.mainActive=true;assert(PairMateSelectionAccepted(pending));
        pending.pendingMain=1-slot;assert(!PairMateSelectionAccepted(pending));
        pending.pendingMain=slot;pending.pendingAlt=2;
        assert(!PairMateSelectionAccepted(pending));
        pending.pendingAlt=0xFF;pending.foreignActiveAlt=true;
        assert(!PairMateSelectionAccepted(pending));
        pending.foreignActiveAlt=false;pending.identitiesValid=false;
        assert(!PairMateSelectionAccepted(pending));
        pending.identitiesValid=true;pending.registered=false;
        assert(!PairMateSelectionAccepted(pending));
        pending.registered=true;pending.mode=1;assert(!PairMateSelectionAccepted(pending));
        pending.mode=0;pending.mateActive=false;assert(!PairMateSelectionAccepted(pending));
        pending.pendingAlt=slot+5;assert(PairMateSelectionAccepted(pending));
    }

    // Both slot orders run a stow-only prepass before incoming admission.
    for(unsigned target=0;target<2;++target)
    {
        PairSelectionContext slots[2]={Live(0),Live(1)};
        slots[target].foreignActiveAlt=true;
        slots[1-target].mainActive=slots[1-target].mateActive=true;
        slots[0].pendingMain=slots[1].pendingMain=target;
        unsigned stowed=0;
        for(unsigned slot=0;slot<2;++slot)
            if(FollowPairSelection(slots[slot])==SelectionAction::StowOwnMate)
            {
                ++stowed;slots[target].foreignActiveAlt=false;
            }
        assert(stowed==1);
        assert(FollowPairSelection(slots[target])==SelectionAction::RaiseMate);
    }

    auto draw=Live(1);draw.mateActive=true;draw.pendingMain=1;
    assert(PendingMateFirstDraw(draw,1,451));
    assert(PendingMateFirstDraw(draw,1,633));
    for(int activity:{449,632,587,606,607,580,557})
        assert(!PendingMateFirstDraw(draw,1,activity));
    assert(!PendingMateFirstDraw(draw,0,451));
    draw.pendingMain=0xFF;assert(!PendingMateFirstDraw(draw,1,451));
    draw.pendingMain=0;assert(!PendingMateFirstDraw(draw,1,451));
    draw.pendingMain=1;draw.pendingAlt=5;assert(!PendingMateFirstDraw(draw,1,451));
    draw.pendingAlt=6;assert(PendingMateFirstDraw(draw,1,451));
    draw.foreignActiveAlt=true;assert(!PendingMateFirstDraw(draw,1,451));
    draw.foreignActiveAlt=false;draw.mode=1;assert(!PendingMateFirstDraw(draw,1,451));
    draw.mode=0;draw.identitiesValid=false;assert(!PendingMateFirstDraw(draw,1,451));
    draw.identitiesValid=true;draw.registered=false;assert(!PendingMateFirstDraw(draw,1,451));

}
