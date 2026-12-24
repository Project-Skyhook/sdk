#include "empty_reload_context.h"
#include <cassert>
using namespace arenas::akimbo;
int main()
{
    assert(NeedEmptyReloadContext(true,0,true,607,0,5));
    assert(!NeedEmptyReloadContext(false,0,true,607,0,5));
    assert(!NeedEmptyReloadContext(true,1,true,607,0,5));
    assert(!NeedEmptyReloadContext(true,2,true,607,0,5));
    assert(!NeedEmptyReloadContext(true,0,false,607,0,12));
    assert(!NeedEmptyReloadContext(true,0,true,606,0,5));
    assert(!NeedEmptyReloadContext(true,0,true,608,0,5));
    assert(!NeedEmptyReloadContext(true,0,true,607,1,5));
    assert(!NeedEmptyReloadContext(true,0,true,607,-1,5));
    assert(!NeedEmptyReloadContext(true,0,true,607,0,0));
    assert(!NeedEmptyReloadContext(true,0,true,607,0,1025));
    std::array<uint16_t,64> s{};s[0]=2;s[1]=3;
    assert(AppendActivitySymbol(s,2,9)==3 && s[2]==9);
    assert(AppendActivitySymbol(s,3,9)==3);
    assert(AppendActivitySymbol(s,-1,9)==-1);
    assert(AppendActivitySymbol(s,65,9)==-1);
    assert(AppendActivitySymbol(s,3,0xFFFF)==-1);
    for(unsigned i=0;i<64;++i)s[i]=static_cast<uint16_t>(i);
    assert(AppendActivitySymbol(s,64,63)==64); // Existing native token retained.
    assert(AppendActivitySymbol(s,64,100)==-1); // No overflow or caller write.
    assert(AppendActivitySymbol(s,63,100)==64 && s[63]==100);
}
