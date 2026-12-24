#include "draw_transition.h"
#include <cassert>
#include <initializer_list>
using namespace arenas::akimbo;
PairSelectionContext Live(unsigned slot)
{ PairSelectionContext c{};c.registered=c.identitiesValid=true;c.slot=slot;c.mode=0;return c; }
int main()
{
    for(unsigned slot=0;slot<2;++slot)
    {
        auto main=Live(slot);main.mainActive=true;main.pendingAlt=slot+5;
        auto mate=Live(slot);mate.mateActive=true;mate.pendingMain=slot;
        for(int activity:{449,451,632,633})
        {
            assert(AdmitPendingDrawTransition(main,0,activity,false));
            assert(AdmitPendingDrawTransition(mate,1,activity,false));
            assert(!AdmitPendingDrawTransition(main,1,activity,false));
            assert(!AdmitPendingDrawTransition(mate,0,activity,false));
            assert(!AdmitPendingDrawTransition(main,0,activity,true));
            assert(!AdmitPendingDrawTransition(mate,1,activity,true));
        }
        for(int activity:{6,468,557,579,583,587,592,606,607,580,582,0,-1})
        { assert(!AdmitPendingDrawTransition(main,0,activity,false));
          assert(!AdmitPendingDrawTransition(mate,1,activity,false)); }
        for(int mode:{1,2,-1,3})
        { auto c=main;c.mode=mode;assert(!AdmitPendingDrawTransition(c,0,449,false)); }
        auto c=main;c.pendingMain=1-slot;assert(!AdmitPendingDrawTransition(c,0,449,false));
        c=mate;c.pendingAlt=10;assert(!AdmitPendingDrawTransition(c,1,451,false));
        c=main;c.foreignActiveAlt=true;assert(!AdmitPendingDrawTransition(c,0,449,false));
        c=mate;c.foreignActiveAlt=true;assert(!AdmitPendingDrawTransition(c,1,451,false));
        c=main;c.identitiesValid=false;assert(!AdmitPendingDrawTransition(c,0,449,false));
        c=main;c.registered=false;assert(!AdmitPendingDrawTransition(c,0,449,false));
        c=main;c.slot=2;assert(!AdmitPendingDrawTransition(c,0,449,false));
        c=main;c.mainActive=false;assert(!AdmitPendingDrawTransition(c,0,449,false));
        c=mate;c.mateActive=false;assert(!AdmitPendingDrawTransition(c,1,451,false));
        c=main;c.mateActive=true;assert(!AdmitPendingDrawTransition(c,0,449,false));
        c=mate;c.mainActive=true;assert(!AdmitPendingDrawTransition(c,1,451,false));
        c=Live(slot);c.pendingMain=slot;c.pendingAlt=slot+5;
        assert(!AdmitPendingDrawTransition(c,0,449,false));
        assert(!AdmitPendingDrawTransition(c,1,451,false));
    }
    assert(NativeMappedDrawActivity(632) && NativeMappedDrawActivity(633));
    assert(!NativeMappedDrawActivity(449) && !NativeMappedDrawActivity(451));
    struct Call{int id;};Call outer{1},inner{2};Call* slot=nullptr;
    { RestoringDrawScope<Call> a(slot,&outer);assert(slot==&outer);
      { RestoringDrawScope<Call> b(slot,nullptr);assert(!slot); }
      assert(slot==&outer);
      try { RestoringDrawScope<Call> b(slot,&inner);assert(slot==&inner);throw 7; }
      catch(int){assert(slot==&outer);} }
    assert(!slot);
}
