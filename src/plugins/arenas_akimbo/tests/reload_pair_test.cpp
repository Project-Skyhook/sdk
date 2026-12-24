#include "reload_pair.h"
#include <cassert>
#include <limits>
using namespace arenas::akimbo;
Snapshot Make(int first, int second)
{
    Snapshot s{}; s.clip[0]=first; s.clip[1]=second;
    s.capacity[0]=s.capacity[1]=12; s.now=100.0f; s.interval=0.125f;
    return s;
}
int main()
{
    auto before=Make(0,0), after=before;
    after.reloading[0]=true;
    assert(ShouldMirrorReload(before,after,0,true,100.0f));
    assert(!ShouldMirrorReload(before,after,0,false,100.0f));
    assert(!ShouldMirrorReload(before,after,2,true,100.0f));
    assert(!ShouldMirrorReload(before,after,0,true,100.01f));
    assert(!ShouldMirrorReload(before,after,0,true,std::numeric_limits<float>::infinity()));
    assert(!ShouldMirrorReload(before,after,0,true,std::numeric_limits<float>::quiet_NaN()));
    after.reloading[0]=false;
    assert(!ShouldMirrorReload(before,after,0,true,100.0f));
    after.reloading[0]=true;after.reloading[1]=true;
    assert(!ShouldMirrorReload(before,after,0,true,100.0f));
    after.reloading[1]=false;before.reloading[1]=true;
    assert(!ShouldMirrorReload(before,after,0,true,100.0f));
    before.reloading[1]=false;before.reloading[0]=true;
    assert(!ShouldMirrorReload(before,after,0,true,100.0f));
    before=Make(5,7);after=before;after.reloading[1]=true;
    assert(ShouldMirrorReload(before,after,1,true,99.5f));
    before=Make(12,0);after=before;after.reloading[1]=true;
    assert(!ShouldMirrorReload(before,after,1,true,100.0f));
    before=Make(0,0);after=before;after.reloading[0]=true;after.clip[1]=1;
    assert(!ShouldMirrorReload(before,after,0,true,100.0f));
    after=before;after.reloading[0]=true;after.capacity[1]=9;
    assert(!ShouldMirrorReload(before,after,0,true,100.0f));
    after=before;after.reloading[0]=true;after.clip[1]=-1;
    assert(!ShouldMirrorReload(before,after,0,true,100.0f));
    after=before;after.reloading[0]=true;after.now=std::numeric_limits<float>::quiet_NaN();
    assert(!ShouldMirrorReload(before,after,0,true,100.0f));
    // One successful shared start followed by the engine's second hand tick
    // must not restart either native reload or issue a second mate request.
    before=Make(0,0);after=before;after.reloading[0]=true;int mateCalls=0;
    if(ShouldMirrorReload(before,after,0,true,100.0f)){++mateCalls;after.reloading[1]=true;}
    auto next=after;
    if(ShouldMirrorReload(after,next,1,true,100.0f))++mateCalls;
    assert(mateCalls==1);
    assert(next.clip[0]+next.clip[1]==0); // No helper writes ammo.
}
