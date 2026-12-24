#include "burst_pair.h"
#include "pair_core.h"
#include <cassert>
#include <initializer_list>
#include <limits>

using namespace arenas::akimbo;

int main()
{
    Snapshot pair{{1, 1}, {5, 5}, {0, 0}, 1, .18f, {false, false}};
    assert(NextHand(pair) == 1); // Existing pistols retain mate-first admission.
    assert(NextHand(pair, true) == 0 && Admit(pair, 0, true));
    --pair.clip[0];
    pair.lastAttack[0] = pair.now;
    pair.now += pair.interval;
    assert(NextHand(pair, true, 1) == 1 && Admit(pair, 1, true, 1));
    assert(NextHand(pair, true, 2) == -1);
    pair.clip[0] = 1;
    pair.clip[1] = 4;
    assert(NextHand(pair, true, 0) == 0); // Owner starts even with fewer rounds.
    pair.clip[1] = 0;
    assert(NextHand(pair, true, 1) == 0); // Native pending burst can finish main.
    // Equal magazines: mate fires the first real round, then native main
    // fires the second. Unequal magazines can put the mate second instead.
    for (int mainIndex : {1})
    {
        BurstProgress before{{2, 1}, {mainIndex, 0}, {5, 5}, {1, 1}};
        auto after = before;
        after.index[1] = 1;
        --after.clip[1];
        after.lastAttack[1] = 2;
        int next = -1;
        assert(CreditRoutedMate(before, after, next) && next == mainIndex + 1);
        auto replay = after;
        replay.index[0] = next;
        assert(!CreditRoutedMate(before, replay, next));
        assert(!CreditRoutedMate(after, after, next));
        for (int fault = 0; fault < 7; ++fault)
        {
            auto bad = after;
            switch (fault)
            {
            case 0: bad.count[0] = 1; break;
            case 1: bad.count[1] = 2; break;
            case 2: bad.index[0] = mainIndex + 1; break;
            case 3: bad.index[1] = 0; break;
            case 4: bad.clip[0]--; break;
            case 5: bad.clip[1]--; break;
            case 6: bad.lastAttack[1] = std::numeric_limits<float>::quiet_NaN(); break;
            }
            assert(!CreditRoutedMate(before, bad, next));
        }
    }
    BurstProgress empty{{2, 1}, {0, 0}, {1, 0}, {1, 1}};
    assert(!CanCreditRoutedMate(empty));
    empty.clip[1] = 1;
    empty.index[0] = 2;
    assert(!CanCreditRoutedMate(empty));
}
