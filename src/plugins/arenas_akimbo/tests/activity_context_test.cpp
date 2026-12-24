#include "activity_modifiers.h"
#include "native_modifier_output.h"
#include "paired_zoom.h"
#include <cassert>
#include <iostream>
int main()
{
    using arenas::akimbo::BuildActivityContext;
    std::array<uint16_t,64> output{};
    const uint16_t native[] = {1,11,4,12,19,11,12};
    assert(BuildActivityContext(output,native,7,11,12,0,true)==4);
    assert((output[0]==1 && output[1]==4 && output[2]==19 && output[3]==11));
    assert(BuildActivityContext(output,native,7,11,12,1,true)==5 && output[4]==12);
    assert(BuildActivityContext(output,native,7,11,12,0,false)==3);
    assert(BuildActivityContext(output,nullptr,0,11,12,1,true)==2);
    assert(native[1]==11 && native[3]==12 && native[6]==12);
    std::array<uint16_t,62> full{};
    full.fill(77);
    assert(BuildActivityContext(output,full.data(),62,11,12,1,true)==64);
    assert(output[61]==77 && output[62]==11 && output[63]==12);
    assert(BuildActivityContext(output,full.data(),63,11,12,1,true)==-1);
    assert(BuildActivityContext(output,nullptr,1,11,12,1,true)==-1);
    assert(BuildActivityContext(output,native,-1,11,12,1,true)==-1);
    assert(BuildActivityContext(output,native,7,11,11,1,true)==-1);
    assert(BuildActivityContext(output,native,7,0xFFFF,12,1,true)==-1);
    assert(BuildActivityContext(output,native,7,11,0xFFFF,1,true)==-1);
    assert(BuildActivityContext(output,native,7,11,12,2,true)==-1);
    std::array<uint16_t,38> bounded{};
    bounded.fill(77);
    bounded.front()=1234; bounded.back()=5678;
    using arenas::akimbo::RewriteNativePairModifierOutput;
    assert(RewriteNativePairModifierOutput(bounded.data()+1,34,11,12,1)==36);
    assert(bounded[34]==77 && bounded[35]==11 && bounded[36]==12);
    assert(bounded.front()==1234 && bounded.back()==5678);
    bounded.fill(77);
    const auto before=bounded;
    assert(RewriteNativePairModifierOutput(bounded.data()+1,35,11,12,1)==35);
    assert(bounded==before); // Fallback must be transactional when two won't fit.
    assert(RewriteNativePairModifierOutput(bounded.data()+1,36,11,12,0)==36);
    assert(bounded==before);
    assert(RewriteNativePairModifierOutput(bounded.data()+1,37,11,12,0)==37);
    assert(bounded==before);
    assert(RewriteNativePairModifierOutput(nullptr,0,11,12,0)==0);
    using namespace arenas::akimbo;
    PairSelectionContext paired{true,true,0,0,true,true,false,0xFF,0xFF};
    assert(MayNotifyPairedZoom(paired,0,false));
    assert(!MayNotifyPairedZoom(paired,1,false));
    assert(!MayNotifyPairedZoom(paired,0,true));
    for (unsigned pending : {0u,1u,5u,6u})
    {
        auto c=paired;c.pendingMain=pending;
        assert(!MayNotifyPairedZoom(c,0,false));
        c=paired;c.pendingAlt=pending;
        assert(!MayNotifyPairedZoom(c,0,false));
    }
    auto c=paired;c.mode=1;assert(!MayNotifyPairedZoom(c,0,false));
    c=paired;c.identitiesValid=false;assert(!MayNotifyPairedZoom(c,0,false));
    c=paired;c.mateActive=false;assert(!MayNotifyPairedZoom(c,0,false));
    c=paired;c.foreignActiveAlt=true;assert(!MayNotifyPairedZoom(c,0,false));
    std::cout << "PASS: scoped hands, single mode, native context preservation and bounded storage\n";
}
