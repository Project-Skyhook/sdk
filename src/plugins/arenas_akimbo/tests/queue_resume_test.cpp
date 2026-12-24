#include "queue_resume.h"
#include <cassert>
#include <initializer_list>
using namespace arenas::akimbo;
PairSelectionContext Live(unsigned slot)
{PairSelectionContext c{};c.registered=c.identitiesValid=true;c.mode=0;c.slot=slot;c.mainActive=true;c.pendingAlt=slot+5;return c;}
int main()
{
    for(unsigned slot=0;slot<2;++slot)
    {
        auto c=Live(slot);assert(MayResumePendingMate(c));
        assert(NativeMateResumeReady(c,false,true));
        assert(!NativeMateResumeReady(c,true,true));
        assert(!NativeMateResumeReady(c,false,false));
        // Native busy/refusal is a wait, not permission to clear/replace the
        // queue or activate. After readiness, a successful native activation
        // changes actual ownership and prevents every further resume.
        unsigned activations=0;
        for(bool busy:{true,true,false,false,false})
            if(NativeMateResumeReady(c,busy,true))
            {++activations;c.mateActive=true;c.pendingAlt=0xFF;}
        assert(activations==1 && !MayResumePendingMate(c));
        c=Live(slot);c.pendingMain=slot;assert(MayResumePendingMate(c));
        c.pendingMain=1-slot;assert(!MayResumePendingMate(c));
        c=Live(slot);c.pendingAlt=1;assert(!MayResumePendingMate(c));
        c=Live(slot);c.pendingAlt=0xFF;assert(!MayResumePendingMate(c));
        c=Live(slot);c.foreignActiveAlt=true;assert(!MayResumePendingMate(c));
        c=Live(slot);c.mainActive=false;c.pendingMain=slot;
        assert(!MayResumePendingMate(c)); // Still holstering another main.
        c=Live(slot);c.mateActive=true;assert(!MayResumePendingMate(c));
        c=Live(slot);c.registered=false;assert(!MayResumePendingMate(c));
        c=Live(slot);c.identitiesValid=false;assert(!MayResumePendingMate(c));
        c=Live(slot);c.slot=2;assert(!MayResumePendingMate(c));
        for(int mode:{1,2,-1,3}){c=Live(slot);c.mode=mode;assert(!MayResumePendingMate(c));}
    }
}
