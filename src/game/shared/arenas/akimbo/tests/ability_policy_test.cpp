#include "ability_policy.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <limits>
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr,"CHECK line %d: %s\n",__LINE__,#c); std::abort(); } } while(false)
using namespace arenas::ability;
using Member = bool Admission::*;
constexpr std::array<Member,12> fields{&Admission::backend,&Admission::server,&Admission::vmOwned,
    &Admission::scriptThread,&Admission::worldActive,&Admission::identityCurrent,&Admission::actualPlayer,
    &Admission::fullNativeHandle,&Admission::alive,&Admission::notDeleting,&Admission::validEdict,&Admission::validParity};
Admission Gates(unsigned mask) {
    Admission a{}; for(size_t i=0;i<fields.size();++i) a.*fields[i]=(mask&(1u<<i))!=0; return a;
}
int main() {
    unsigned cases=0;
    CHECK(CurrentGeneration(2,2));++cases;
    CHECK(!CurrentGeneration(1,2));++cases; // A previous facade cannot authorize a new VM, even if pointer addresses repeat.
    CHECK(!CurrentGeneration(0,0));++cases;
    CHECK(!CurrentGeneration(-1,static_cast<uint64_t>(-1)));++cases;
    CHECK(!CurrentGeneration(3,2));++cases;
    for(unsigned mask=0;mask<8;++mask) {
        CHECK(Capabilities((mask&1)!=0,(mask&2)!=0,(mask&4)!=0)==(mask==7?1:0)); ++cases;
    }
    for(unsigned mask=0;mask<4096;++mask) {
        unsigned calls=0,reads=0;
        const int result=MarkNoInterp([&]{return Gates(mask);},[&]{++calls;return true;},[&]{++reads;return 5;});
        CHECK(result==(mask==4095?5:-1)); CHECK(calls==(mask==4095?1u:0u)); CHECK(reads==calls); ++cases;
    }
    for(const auto field:fields) {
        unsigned snapshots=0,calls=0,reads=0;
        CHECK(MarkNoInterp([&]{auto a=Gates(4095);if(++snapshots==2)a.*field=false;return a;},
            [&]{++calls;return true;},[&]{++reads;return 3;})==-1);
        CHECK(calls==1&&reads==0); ++cases;
    }
    // Preserve true native no-change behavior rather than promise an increment.
    for(int before=0;before<8;++before) {
        int observed=before;unsigned calls=0;
        CHECK(MarkNoInterp([]{return Gates(4095);},[&]{++calls;return true;},[&]{return observed;})==before);
        CHECK(calls==1&&observed==before);++cases;
        CHECK(MarkNoInterp([]{return Gates(4095);},[&]{observed=(observed+1)%8;return true;},[&]{return observed;})==(before+1)%8);++cases;
    }
    for(int bad: {-1,8,256,std::numeric_limits<int>::max()}) {
        CHECK(MarkNoInterp([]{return Gates(4095);},[]{return true;},[&]{return bad;})==-1);++cases;
    }
    bool read=false;
    CHECK(MarkNoInterp([]{return Gates(4095);},[]{return false;},[&]{read=true;return 4;})==-1&&!read);++cases;
    CHECK(NativeHandleMatches(7,0xF345,0xF3450007));++cases;
    CHECK(!NativeHandleMatches(7,0x0345,0xF3450007));++cases; // High serial bits are significant.
    CHECK(!NativeHandleMatches(7,0xF345,0xF3450008));++cases;
    CHECK(!NativeHandleMatches(0,2,0x20000));++cases;
    CHECK(!NativeHandleMatches(1u<<14,2,0x24000));++cases;
    CHECK(!NativeHandleMatches(7,0x1FFFF,0xFFFF0007));++cases;
    std::printf("%u capability, VM-generation/thread/role/teardown admission, identity, repeat/no-change and observed-parity controls passed\n",cases);
}
