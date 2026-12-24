#include "pair_core.h"
#include <cassert>
#include <limits>

using namespace arenas::akimbo;

int main()
{
    // Both native roles use this exact mode/active-hand gate. In particular,
    // a late active-handle delta cannot make a single gun fire as a dual pair,
    // and a mate's legacy RMB request is never admitted in either mode.
    for (int mode : {-1, 0, 1, 2, 3, 2147483647})
        for (unsigned hand : {0u, 1u, 2u})
            for (bool main : {false, true})
                for (bool mate : {false, true})
                {
                    auto route = RouteForMode(mode, hand, main, mate);
                    auto expected = hand == 0 && main ?
                        (mode == 0 && mate ? FireRoute::AlternatingPair :
                         mode == 1 && !mate ? FireRoute::SingleMain : FireRoute::Reject) :
                        FireRoute::Reject;
                    assert(route == expected);
                }

    // Empty-main returns, including just one last stored round, preserve the
    // total while keeping the native main input pipeline usable.
    for (int capacity = 1; capacity <= 64; ++capacity)
        for (int mateClip = 0; mateClip <= capacity; ++mateClip)
        {
            Snapshot state{{0, mateClip}, {capacity, capacity}, {0, 0}, 1, .125f, {false, false}};
            BalancedClips result{};
            assert(BalanceForMainInput(state, result));
            assert(result.first + result.second == mateClip);
            assert(mateClip == 0 || result.first > 0);
            assert(result.first <= capacity && result.second <= capacity);
        }

    // All legal magazine combinations preserve ammunition, bounds and the
    // direction of an odd cartridge. This includes empty and uneven reloads.
    for (int capacity = 1; capacity <= 64; ++capacity)
        for (int first = 0; first <= capacity; ++first)
            for (int second = 0; second <= capacity; ++second)
            {
                Snapshot state{{first, second}, {capacity, capacity}, {0, 0}, 1, .125f, {false, false}};
                BalancedClips result{};
                assert(Balance(state, result));
                assert(result.first + result.second == first + second);
                assert(std::abs(result.first - result.second) <= 1);
                assert((first + second) % 2 == 0 ||
                    (first > second ? result.first > result.second : result.second > result.first));
            }

    Snapshot state{{20, 20}, {20, 20}, {0, 0}, 1, .125f, {false, false}};
    for (int shot = 0; shot != 40; ++shot)
    {
        const unsigned hand = static_cast<unsigned>((shot & 1) ^ 1);
        assert(Admit(state, hand));
        assert(!Admit(state, hand ^ 1));
        --state.clip[hand];
        state.lastAttack[hand] = state.now;
        assert(!Admit(state, hand ^ 1)); // No two shots in one simulation time.
        state.now += .125f;
    }
    assert(NextHand(state) == -1);

    // Use the same rounded float addition as native next-attack scheduling,
    // including map times where subtracting last loses enough precision to
    // reject the very deadline the engine just produced.
    for (float time : {199.4730f, 10000.0f, 65536.0f})
    {
        Snapshot scheduled{{11, 10}, {12, 12}, {time - .125f, time},
            time + 1.0f / 7.0f, 1.0f / 7.0f, {false, false}};
        assert(Admit(scheduled, 0));
        scheduled.now = time;
        assert(!Admit(scheduled, 0));
    }

    // Actual S3 private pair: purple main12, native offhand9. Different native
    // capacities must remain usable without manufacturing or moving ammo.
    for (int mainCapacity = 1; mainCapacity <= 16; ++mainCapacity)
        for (int altCapacity = 1; altCapacity <= 16; ++altCapacity)
            for (int first = 1; first <= mainCapacity; ++first)
                for (int second = 0; second <= altCapacity; ++second)
                {
                    Snapshot shots{{first, second}, {mainCapacity, altCapacity}, {0, 0}, 1, .125f, {false, false}};
                    assert(Valid(shots));
                    int remaining = first + second;
                    while (remaining > 0)
                    {
                        assert(shots.clip[0] > 0);
                        const int next = NextHand(shots);
                        assert(next >= 0 && Admit(shots, static_cast<unsigned>(next)));
                        --shots.clip[next];
                        shots.lastAttack[next] = shots.now;
                        shots.now += .125f;
                        --remaining;
                        assert(shots.clip[0] + shots.clip[1] == remaining);
                    }
                    assert(NextHand(shots) == -1);
                }

    // Prediction rewind restores existing native snapshot fields. No plugin
    // hand flag, wall clock or first-time-predicted state survives that rewind.
    Snapshot rewind{{12, 12}, {20, 20}, {.75f, .875f}, 1, .125f, {false, false}};
    assert(Admit(rewind, 1));
    const Snapshot original = rewind;
    --rewind.clip[1];
    rewind.lastAttack[1] = rewind.now;
    rewind.now += .125f;
    assert(Admit(rewind, 0));
    rewind = original;
    assert(Admit(rewind, 1));

    // Native input enters through a main gun with ammunition. Every legal
    // starting combination with a nonempty main must retain that condition
    // until the combined real magazines are empty, including uneven totals.
    for (int capacity = 1; capacity <= 64; ++capacity)
        for (int first = 1; first <= capacity; ++first)
            for (int second = 0; second <= capacity; ++second)
            {
                Snapshot shots{{first, second}, {capacity, capacity}, {0, 0}, 1, .125f, {false, false}};
                int remaining = first + second;
                while (remaining > 0)
                {
                    assert(shots.clip[0] > 0);
                    const int next = NextHand(shots);
                    assert(next >= 0 && Admit(shots, static_cast<unsigned>(next)));
                    --shots.clip[next];
                    shots.lastAttack[next] = shots.now;
                    shots.now += .125f;
                    --remaining;
                    assert(shots.clip[0] + shots.clip[1] == remaining);
                }
                assert(NextHand(shots) == -1);
            }

    state = original;
    state.reloading[0] = true;
    BalancedClips result{};
    assert(!Balance(state, result) && NextHand(state) == -1);
    state = original;
    state.interval = std::numeric_limits<float>::quiet_NaN();
    assert(!Valid(state) && !Admit(state, 0));
    state = original;
    state.clip[0] = -1;
    assert(!Balance(state, result));
    return 0;
}
