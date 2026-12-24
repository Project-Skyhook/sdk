#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace arenas::akimbo
{
// These are values, not copies of a retail player or weapon layout. Both native
// roles read their own S3 prediction fields before constructing a snapshot.
// The mode lives in each private main weapon's existing replicated INT32.
// Unknown/transition values deliberately permit neither firing route.
enum class FireRoute { Reject, SingleMain, AlternatingPair };
inline FireRoute RouteForMode(int mode, unsigned requestedHand, bool mainActive, bool mateActive)
{
    if (requestedHand != 0 || !mainActive) return FireRoute::Reject;
    if (mode == 0 && mateActive) return FireRoute::AlternatingPair;
    if (mode == 1 && !mateActive) return FireRoute::SingleMain;
    return FireRoute::Reject;
}

struct Snapshot
{
    int clip[2]{};
    int capacity[2]{};
    float lastAttack[2]{};
    float now{};
    float interval{};
    bool reloading[2]{};
};

inline bool Valid(const Snapshot& state)
{
    if (!std::isfinite(state.now) || !std::isfinite(state.interval) ||
        state.interval < 0.001f || state.interval > 10.0f)
        return false;
    for (unsigned hand = 0; hand != 2; ++hand)
        if (state.capacity[hand] < 1 || state.capacity[hand] > 1024 ||
            state.clip[hand] < 0 || state.clip[hand] > state.capacity[hand] ||
            !std::isfinite(state.lastAttack[hand]))
            return false;
    // Native S3 offhand guns can retain their own base capacity even when the
    // main has a magazine attachment. Validate each real magazine separately;
    // equality is not an engine invariant and must not disable the whole pair.
    return true;
}

inline int NextHand(const Snapshot& state, bool mainOwnsBurst = false, int burstIndex = 0)
{
    if (!Valid(state) || state.reloading[0] || state.reloading[1] ||
        (state.clip[0] == 0 && state.clip[1] == 0))
        return -1;
    // A native burst must start on its input owner to enter firing state9.
    // The queued continuation runs before the ordinary empty-main gate.
    if (mainOwnsBurst)
    {
        if (burstIndex == 0) return state.clip[0] > 0 ? 0 : -1;
        if (burstIndex == 1) return state.clip[1] > 0 ? 1 : state.clip[0] > 0 ? 0 : -1;
        return -1;
    }
    if (state.clip[0] != state.clip[1])
        return state.clip[0] > state.clip[1] ? 0 : 1;
    // Normal S3 input is driven by the main gun. Start equal magazines on the
    // left, leaving the last actual cartridge in main so its native empty-clip
    // gate cannot strand the mate's final shot. No ammunition is transferred.
    return 1;
}

inline bool Admit(const Snapshot& state, unsigned hand, bool mainOwnsBurst = false, int burstIndex = 0)
{
    if (hand > 1 || NextHand(state, mainOwnsBurst, burstIndex) != static_cast<int>(hand))
        return false;
    // Retail schedules BOTH hands after the last shot's full native interval
    // (1F7B497..1F7B550), so fire_rate is the pair cadence, not twice that rate.
    const float last = (std::max)(state.lastAttack[0], state.lastAttack[1]);
    // Native scheduling stores a float deadline computed as last + interval.
    // Comparing a re-subtracted difference can reject that exact rounded
    // deadline at ordinary map times and strand the main attack-time cache.
    return state.now + 0.000001f >= last + state.interval;
}

struct BalancedClips { int first; int second; };

inline bool Balance(const Snapshot& state, BalancedClips& result)
{
    if (!Valid(state) || state.reloading[0] || state.reloading[1])
        return false;
    // Retail uses signed division/remainder of the difference. The hand with
    // the larger clip keeps the odd cartridge; the combined total is invariant.
    const int transfer = (state.clip[0] - state.clip[1]) / 2;
    result = {state.clip[0] - transfer, state.clip[1] + transfer};
    return result.first >= 0 && result.first <= state.capacity[0] &&
        result.second >= 0 && result.second <= state.capacity[1] &&
        result.first + result.second == state.clip[0] + state.clip[1];
}

inline bool BalanceForMainInput(const Snapshot& state, BalancedClips& result)
{
    if (!Balance(state, result)) return false;
    // After single mode, the only stored round may be in the stowed mate.
    // S3's input enters through main's nonempty-clip gate. Move that real
    // cartridge instead of minting ammunition or leaving it inaccessible.
    if (result.first == 0 && result.second > 0)
    {
        ++result.first;
        --result.second;
    }
    return result.first <= state.capacity[0] && result.second >= 0 &&
        result.first + result.second == state.clip[0] + state.clip[1];
}
}
