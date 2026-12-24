// Lets a player hold two of the same pistol. A weapon only takes this path once a
// script binds it as a pair.
#include "core/stdafx.h"
#include "pluginsdk/ifactory.h"
#include "pluginsystem/ipluginsystem.h"
#include "vscript/languages/squirrel_re/vsquirrel_bridge.h"
#include "vscript/languages/squirrel_re/vsquirrel.h"
#include "pair_core.h"
#include "burst_pair.h"
#include "activity_modifiers.h"
#include "native_modifier_output.h"
#include "paired_zoom.h"
#include "reload_pair.h"
#include "selection_policy.h"
#include "empty_reload_context.h"
#include "native_symbol_lock.h"
#include "draw_transition.h"
#include "queue_resume.h"
#include "native_lifecycle.h"
#include "overhead_redirect.h"
#include "ability_backend.h"
#include "ability_policy.h"
#include "game/shared/shared_activity.h"

#include <array>
#include <atomic>
#include <fstream>
#include <limits>
#include <mutex>
#include <vector>

namespace
{
using namespace arenas::akimbo;
using PrimaryAttack = bool (*)(void* weapon);
using ReloadWeapon = bool (*)(void* weapon);
using FireInterval = float (*)(void* weapon);
using SetClip = void (*)(void* weapon, int amount, bool, bool);
using OwnerQuery = bool (*)(void* owner);
using SelectSequence = int (*)(void* entity, int activity, const uint16_t* modifiers, int count);
using ActivityMapper = int (*)(void* weapon, int activity);
using OneHandedQuery = bool (*)(void* weapon);
using BuildModifiers = int (*)(void* weapon, uint16_t* output);
BuildModifiers originalClientModifiers{};
using WeaponZoomNotification = void (*)(void*);
WeaponZoomNotification originalClientZoomIn{};
constexpr size_t clientModifierBuilderRva = 0xA396C0;
constexpr std::array<size_t,6> clientModifierReturns = {
    0x7E3510,0x7E8614,0xA35D1B,0xA3DD0D,0xA57A03,0xA57BF4};

constexpr unsigned maxEdicts = 1u << 14;
constexpr size_t maxPairs = 256;
constexpr char interfaceName[] = "VFactorySystem002";
IPluginSystem* pluginSystem{};
CSquirrelVMBridge* bridge{};
unsigned char* image{};
std::atomic<bool> attached{false};
std::atomic<bool> hasRegisteredVM{false};
bool dedicatedProcess = false;
arenas::native_lifecycle::Role hostRole = arenas::native_lifecycle::Role::Unknown;
bool traceEnabled = false;
// Counters only: no additional retained VM or entity pointers. Published VM
// closures capture an integer generation to reject a replaced VM's facade.
std::atomic<uint64_t> abilityGeneration[2]{};

enum class Side : unsigned { Client, Server };
struct Layout
{
    size_t pool, stride, weaponVtable, owner, name, inventory, active;
    size_t clip, capacity, reloading, lastAttack;
    size_t globals, predictionCount, predictionFlag, predictionByte;
    size_t predictionEnabled, predictionTime, isPlayerVirtual;
    size_t primaryRva, intervalRva, setClipRva, overrideAttackRva;
    size_t canZoomRva, dualPrimaryRva, scriptInt0, selectorRva, reloadRva;
    size_t mapperRva, oneHandedRva, excludedAlt;
};

// Each offset is independently established by S3 code, not copied from the
// retail executable. The two known EXEs have identical server code RVAs.
constexpr Layout layouts[] = {
    {0x1F33F58, 0x20, 0x14BAF68, 0x1300, 0x16C0, 0x16B8, 0x16F4,
     0x1334, 0x1B58, 0x134A, 0x1304,
     0x171F448, 0x18A4, 0x27E0, 0x19F1, 0x2A4C, 0x1310, 0x4B8,
     0xA45380, 0xA4D960, 0xA502B0, 0xA58EF0, 0x865EF0, 0x7D18F0, 0x1414, 0x7C84E0, 0xA4BAB0, 0xA57DC0, 0xA57D60, 0x16E8},
    {0x241F1A8, 0x30, 0x15AA678, 0x11F0, 0x15B0, 0x1690, 0x16CC,
     0x1224, 0x1AC8, 0x123A, 0x11F4,
     0xD4EC368, 0x1814, 0x2750, 0x1961, 0x29BC, 0x1200, 0x2E8,
     0x1009AB0, 0x10106B0, 0x1013010, 0x101BDA0, 0xBEE860, 0xB55660, 0x1304, 0xB4C6F0, 0x100DE00, 0x101ABA0, 0x101AB30, 0x16C0},
};

struct Identity
{
    void* pointer{};
    uint32_t index{}, serial{};
    uint32_t NativeHandle() const { return index | (serial << 16); }
};
struct Pair
{
    Identity hands[2];
    Identity owner;
    unsigned slot{};
};
struct Runtime
{
    PrimaryAttack primary{};
    OwnerQuery burstAmmo{};
    ReloadWeapon reload{};
    std::atomic<unsigned> reloadTraces{};
    FireInterval interval{};
    SetClip setClip{};
    OwnerQuery canZoom{}, dualPrimary{};
    SelectSequence selectSequence{};
    ActivityMapper mapActivity{};
    OneHandedQuery oneHanded{};
    std::atomic<unsigned> drawMapTraces{};
    std::atomic<unsigned> animationTraces{};
    std::atomic<unsigned> emptyReloadTraces{};
    std::atomic<unsigned> prepareTraces{}, firstDrawTraces{}, resumeTraces{};
    std::mutex mutex;
    std::vector<Pair> pairs;
    DWORD scriptThread{};
    std::atomic<CSquirrelVM*> scriptVM{};
    std::atomic<SQSharedState*> sharedState{};
    unsigned bindTraces{}, selectionTraces{}, attackTraces{};
    unsigned rejectedBindTraces{};
};
Runtime runtime[2];
// Never an input or gameplay state: this only scopes one original CanZoom
// stack call. Other queries, other players and other threads stay unchanged.
thread_local void* scopedZoomOwner[2]{};
thread_local void* scopedReloadPair[2]{};
struct DrawMapCall { Pair pair; void* weapon; unsigned hand; int activity; bool extended{}; };
thread_local DrawMapCall* scopedDrawMap[2]{};

size_t Index(Side side) { return static_cast<size_t>(side); }

template <Side side> bool OwnsVM(HSQUIRRELVM vm)
{
    // The engine can construct the VM on one OS thread and execute serialized
    // game scripts on another. Coroutines also have distinct SQVM pointers.
    // Authorize the registered shared-state/wrapper/context instead of the
    // construction thread. These are the matching SDK's public VM accessors;
    // no raw VM offsets or script-provided context values are used.
    auto& state = runtime[Index(side)];
    CSquirrelVM* owner = state.scriptVM.load();
    SQSharedState* shared = state.sharedState.load();
    const SQCONTEXT expected = side == Side::Server ? SQCONTEXT::SERVER : SQCONTEXT::CLIENT;
    return vm && owner && shared && vm->_sharedstate == shared &&
        shared->GetScriptVM() == owner && owner->GetContext() == expected &&
        owner->GetVM() && owner->GetVM()->_sharedstate == shared;
}

template <typename T> T Read(const void* base, size_t offset)
{
    T value{};
    memcpy(&value, static_cast<const unsigned char*>(base) + offset, sizeof(value));
    return value;
}

void Log(const char* format, ...)
{
    if (!pluginSystem) return;
    va_list arguments;
    va_start(arguments, format);
    pluginSystem->CoreMsgV(LogType_t::LOG_INFO, LogLevel_t::LEVEL_CONSOLE,
        eDLL_T::COMMON, "sdk", format, arguments, 0, nullptr);
    va_end(arguments);
}

bool ResolveIndex(Side side, unsigned index, Identity& identity)
{
    if (!image || index == 0 || index >= maxEdicts) return false;
    const auto& layout = layouts[Index(side)];
    const auto* entry = image + layout.pool + index * layout.stride;
    identity = {Read<void*>(entry, 0), index, Read<uint32_t>(entry, 8)};
    return identity.pointer && identity.serial <= 0xFFFF;
}

bool ResolveScript(Side side, SQInteger index, SQInteger encoded, Identity& identity)
{
    if (index <= 0 || index >= maxEdicts || !ResolveIndex(side, static_cast<unsigned>(index), identity))
        return false;
    const uint32_t expected = identity.index | ((identity.serial & 0x3FF) << 14);
    return encoded == static_cast<SQInteger>(expected);
}

bool Current(Side side, const Identity& identity)
{
    Identity current;
    return ResolveIndex(side, identity.index, current) &&
        current.pointer == identity.pointer && current.serial == identity.serial;
}

bool ResolveNativeHandle(Side side, uint32_t handle, Identity& identity)
{
    return handle != 0xFFFFFFFF && ResolveIndex(side, handle & 0xFFFF, identity) &&
        identity.serial == (handle >> 16);
}

bool IsPlayer(Side side, void* owner)
{
    using Query = bool (*)(void*);
    const auto* table = Read<const unsigned char*>(owner, 0);
    const auto query = Read<Query>(table, layouts[Index(side)].isPlayerVirtual);
    return query(owner);
}

bool EligibleWeapon(Side side, void* weapon)
{
    const auto& layout = layouts[Index(side)];
    if (Read<void*>(weapon, 0) != image + layout.weaponVtable) return false;
    const auto* name = static_cast<const char*>(weapon) + layout.name;
    return strcmp(name, "mp_weapon_arenas_semipistol_akimbo") == 0 ||
        strcmp(name, "mp_weapon_arenas_shotgun_pistol_akimbo") == 0 ||
        strcmp(name, "mp_weapon_arenas_wingman") == 0;
}

bool Validate(Side side, const Pair& pair)
{
    if (pair.slot > 1 || !Current(side, pair.hands[0]) || !Current(side, pair.hands[1]) ||
        !Current(side, pair.owner)) return false;
    const auto& layout = layouts[Index(side)];
    if (!EligibleWeapon(side, pair.hands[0].pointer) ||
        !EligibleWeapon(side, pair.hands[1].pointer) || !IsPlayer(side, pair.owner.pointer))
        return false;
    if (strcmp(static_cast<const char*>(pair.hands[0].pointer) + layout.name,
        static_cast<const char*>(pair.hands[1].pointer) + layout.name) != 0)
        return false;
    for (unsigned hand = 0; hand < 2; ++hand)
        if (Read<uint32_t>(pair.hands[hand].pointer, layout.owner) != pair.owner.NativeHandle() ||
            Read<uint32_t>(pair.owner.pointer, layout.inventory + (pair.slot + hand * 5) * 4) !=
                pair.hands[hand].NativeHandle())
            return false;
    return true;
}

bool Active(Side side, const Pair& pair)
{
    const auto& layout = layouts[Index(side)];
    return Read<uint32_t>(pair.owner.pointer, layout.active) == pair.hands[0].NativeHandle() &&
        Read<uint32_t>(pair.owner.pointer, layout.active + 4) == pair.hands[1].NativeHandle();
}

int PairMode(Side side, const Pair& pair)
{
    // S3 weapon ScriptInt0: CLIENT1368+AC / SERVER1258+AC. The server
    // publishes this existing INT32 field; no custom schema or command bits.
    return Read<int>(pair.hands[0].pointer, layouts[Index(side)].scriptInt0);
}

bool Find(Side side, void* weapon, Pair& pair, unsigned& hand);

int ClientBuildPairModifiers(void* weapon, uint16_t* output)
{
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress()) - reinterpret_cast<uintptr_t>(image);
    const int count = originalClientModifiers(weapon, output);
    // VM ADS preparation/reselection also calls this builder directly and can
    // bypass the weapon selector. Retain every native predicate, adding only
    // this already-active pair's hand context to the audited output buffers.
    if (!attached || std::find(clientModifierReturns.begin(),clientModifierReturns.end(),caller)==clientModifierReturns.end() ||
        !EligibleWeapon(Side::Client,weapon)) return count;
    Pair pair; unsigned hand=0;
    if (!Find(Side::Client,weapon,pair,hand) || PairMode(Side::Client,pair)!=0 ||
        !Active(Side::Client,pair)) return count;
    const auto& layout=layouts[0];
    Identity excluded;
    if (ResolveNativeHandle(Side::Client,Read<uint32_t>(pair.owner.pointer,layout.excludedAlt),excluded) &&
        excluded.pointer==pair.hands[1].pointer) return count;
    const unsigned pending=Read<uint8_t>(pair.owner.pointer,0x1701);
    if (pending!=0xFF && pending!=pair.slot+5) return count;
    return RewriteNativePairModifierOutput(output,count,
        Read<uint16_t>(image,0x2371A66),Read<uint16_t>(image,0x2371A68),hand);
}

void DescribePair(Side side, const Pair& pair, char* output, size_t size)
{
    const auto& layout = layouts[Index(side)];
    const size_t selected = side == Side::Server ? 0x16D8 : 0x1700;
    const size_t handField = side == Side::Server ? 0x2930 : 0x29C0;
    const size_t activeHand = side == Side::Server ? 0x2754 : 0x27E4;
    const size_t ready = side == Side::Server ? 0x1238 : 0x1348;
    if (!Validate(side, pair))
    {
        snprintf(output, size, "stale pair");
        return;
    }
    snprintf(output, size,
        "%s owner=%u main=%u alt=%u slot=%u selected=%u/%u active=%08X/%08X "
        "paired=%d mode=%d clip=%d/%d capacity=%d/%d state=%d/%d ready=%u/%u "
        "hand=%d/%d activityHand=%d/%d reload=%u/%u last=%.4f/%.4f",
        side == Side::Server ? "SERVER" : "CLIENT", pair.owner.index,
        pair.hands[0].index, pair.hands[1].index, pair.slot,
        Read<uint8_t>(pair.owner.pointer, selected), Read<uint8_t>(pair.owner.pointer, selected + 1),
        Read<uint32_t>(pair.owner.pointer, layout.active), Read<uint32_t>(pair.owner.pointer, layout.active + 4),
        Active(side, pair), PairMode(side, pair), Read<int>(pair.hands[0].pointer, layout.clip), Read<int>(pair.hands[1].pointer, layout.clip),
        Read<int>(pair.hands[0].pointer, layout.capacity), Read<int>(pair.hands[1].pointer, layout.capacity),
        Read<int>(pair.hands[0].pointer, layout.predictionFlag), Read<int>(pair.hands[1].pointer, layout.predictionFlag),
        Read<uint8_t>(pair.hands[0].pointer, ready), Read<uint8_t>(pair.hands[1].pointer, ready),
        Read<int>(pair.hands[0].pointer, activeHand), Read<int>(pair.hands[1].pointer, activeHand),
        Read<int>(pair.hands[0].pointer, handField), Read<int>(pair.hands[1].pointer, handField),
        Read<uint8_t>(pair.hands[0].pointer, layout.reloading), Read<uint8_t>(pair.hands[1].pointer, layout.reloading),
        Read<float>(pair.hands[0].pointer, layout.lastAttack), Read<float>(pair.hands[1].pointer, layout.lastAttack));
}

void TracePair(Side side, const Pair& pair, const char* event)
{
    if (!traceEnabled) return;
    char detail[768]{};
    DescribePair(side, pair, detail, sizeof(detail));
    Log("[ArenasAkimbo trace] %s %s\n", event, detail);
}

PairSelectionContext SelectionContext(Side side, const Pair& pair)
{
    PairSelectionContext context{};
    context.registered = true; // Caller obtained this pair from Find.
    context.identitiesValid = Validate(side, pair);
    context.slot = pair.slot;
    if (!context.identitiesValid) return context;
    const auto& layout = layouts[Index(side)];
    const uint32_t alt = Read<uint32_t>(pair.owner.pointer, layout.active + 4);
    context.mode = PairMode(side, pair);
    context.mainActive = Read<uint32_t>(pair.owner.pointer, layout.active) == pair.hands[0].NativeHandle();
    context.mateActive = alt == pair.hands[1].NativeHandle();
    context.foreignActiveAlt = alt != 0xFFFFFFFF && !context.mateActive;
    context.pendingMain = Read<uint8_t>(pair.owner.pointer, side == Side::Client ? 0x1700 : 0x16D8);
    context.pendingAlt = Read<uint8_t>(pair.owner.pointer, side == Side::Client ? 0x1701 : 0x16D9);
    return context;
}

PairSelectionContext ServerSelectionContext(const Pair& pair)
{ return SelectionContext(Side::Server,pair); }

bool PendingDrawAdmission(Side side,const Pair& pair,unsigned hand,int activity)
{
    const auto context=SelectionContext(side,pair);
    if (!context.identitiesValid) return false;
    Identity excludedIdentity;
    const bool excluded=ResolveNativeHandle(side,
        Read<uint32_t>(pair.owner.pointer,layouts[Index(side)].excludedAlt),excludedIdentity) &&
        excludedIdentity.pointer==pair.hands[1].pointer;
    return AdmitPendingDrawTransition(context,hand,activity,excluded);
}

bool NativePendingMateReady(const Pair& pair)
{
    auto context=ServerSelectionContext(pair);
    if (!MayResumePendingMate(context)) return false;
    // CDEF20 dispatches the owner's A10 selector. Only the independently
    // proved CPlayer BE39E0 implementation has this deferred/empty-hand path.
    const auto* ownerTable=Read<const unsigned char*>(pair.owner.pointer,0);
    if (Read<void*>(ownerTable,0xA10)!=image+0xBE39E0) return false;
    using Busy=bool (*)(void*,int);
    const bool busy=reinterpret_cast<Busy>(image+0xB55030)(pair.owner.pointer,1);
    if (busy || !Validate(Side::Server,pair)) return false;
    // Same source and flag as original BE3AB9..BE3ACE; no guessed setting,
    // global WeaponInfo mutation or replacement of native admission.
    const auto* info=Read<const unsigned char*>(pair.hands[1].pointer,0x15A8);
    if (!info) return false;
    const bool nativeFlag=Read<uint8_t>(info,0x277)!=0;
    using CanSelect=bool (*)(void*,void*,bool);
    const bool allowed=reinterpret_cast<CanSelect>(image+0xB522D0)(
        pair.owner.pointer,pair.hands[1].pointer,nativeFlag);
    if (!Validate(Side::Server,pair)) return false;
    context=ServerSelectionContext(pair);
    return NativeMateResumeReady(context,busy,allowed);
}

bool SelectServerPair(const Pair& pair, bool enable)
{
    if (!Validate(Side::Server, pair)) return false;
    constexpr size_t selected = 0x16D8;
    const unsigned altSlot = pair.slot + 5;
    const auto& layout = layouts[Index(Side::Server)];
    const bool mainActive = Read<uint32_t>(pair.owner.pointer, layout.active) == pair.hands[0].NativeHandle();
    const bool mateActive = Read<uint32_t>(pair.owner.pointer, layout.active + 4) == pair.hands[1].NativeHandle();
    if (enable)
    {
        if (PairMode(Side::Server, pair) != 0) return false;
        // Only the actual selected main weapon may raise its registered mate.
        // Ordinary switching/holstering remains the engine's responsibility.
        const unsigned queuedMain = Read<uint8_t>(pair.owner.pointer, selected);
        const unsigned queuedAlt = Read<uint8_t>(pair.owner.pointer, selected + 1);
        // Selection bytes are a consumed queue, not the active inventory.
        if (!mainActive && queuedMain != pair.slot)
            return false;
        // A pending main switch or an unrelated active/queued offhand belongs
        // to the normal ability/heal/switch pipeline. A polling controller
        // must not take that hand back before the native operation completes.
        if ((queuedMain != 0xFF && queuedMain != pair.slot) ||
            (queuedAlt != 0xFF && queuedAlt != altSlot) ||
            (!mateActive && Read<uint32_t>(pair.owner.pointer, layout.active + 4) != 0xFFFFFFFF))
            return false;
        const auto current=ServerSelectionContext(pair);
        const bool pendingResume=MayResumePendingMate(current);
        if (PairMateSelectionAccepted(current))
        {
            // Actual own mate is an immediate no-op. A pending request whose
            // main is still outgoing also waits. Once own main is actual and
            // ALT is truly empty, native admission may resume the request:
            // early stow can remove the old hand's completion callback.
            if (!pendingResume) return true;
            if (!NativePendingMateReady(pair))
                return PairMateSelectionAccepted(ServerSelectionContext(pair));
            if (!Validate(Side::Server,pair) ||
                !MayResumePendingMate(ServerSelectionContext(pair))) return false;
        }
        using Activate = void (*)(void*, int, int);
        reinterpret_cast<Activate>(image + 0xCDEF20)(pair.owner.pointer, 1, static_cast<int>(altSlot));
        if (!Validate(Side::Server, pair)) return false;
        if (runtime[1].selectionTraces++ < 16) TracePair(Side::Server, pair, "select-alt");
        if (pendingResume && traceEnabled && runtime[1].resumeTraces.fetch_add(1,std::memory_order_relaxed)<24)
            TracePair(Side::Server,pair,"resume-native-pending-alt");
        return PairMateSelectionAccepted(ServerSelectionContext(pair));
    }
    if (Read<uint8_t>(pair.owner.pointer, selected + 1) == altSlot)
    {
        // Cancel only our pending selection. Once consumed, FF alone cannot
        // deactivate the active weapon; that requires the native setter below.
        using Select = void (*)(void*, int, void*);
        reinterpret_cast<Select>(image + 0xB53240)(pair.owner.pointer, 1, nullptr);
    }
    if (mateActive)
    {
        // Exact S3 player vtable A40 implementation, also called by normal
        // selection BE3C74 and reset B53A9B. It runs old-weapon deactivation,
        // replicated active-handle updates and cleanup. Never clear an active
        // unrelated offhand ability or a different pair's gun.
        using SetActive = void (*)(void*, int, void*);
        reinterpret_cast<SetActive>(image + 0xB524D0)(pair.owner.pointer, 1, nullptr);
        if (!Validate(Side::Server, pair)) return false;
        if (runtime[1].selectionTraces++ < 16) TracePair(Side::Server, pair, "stow-alt");
    }
    return Read<uint8_t>(pair.owner.pointer, selected + 1) != altSlot &&
        Read<uint32_t>(pair.owner.pointer, layout.active + 4) != pair.hands[1].NativeHandle();
}

bool Find(Side side, void* weapon, Pair& pair, unsigned& hand)
{
    auto& state = runtime[Index(side)];
    std::lock_guard<std::mutex> lock(state.mutex);
    for (auto it = state.pairs.begin(); it != state.pairs.end();)
    {
        if (!Validate(side, *it))
        {
            it = state.pairs.erase(it);
            continue;
        }
        if (it->hands[0].pointer == weapon || it->hands[1].pointer == weapon)
        {
            pair = *it;
            hand = it->hands[1].pointer == weapon ? 1u : 0u;
            return true;
        }
        ++it;
    }
    return false;
}

void ClientPairZoomIn(void* weapon)
{
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress()) - reinterpret_cast<uintptr_t>(image);
    // A paired idle already blends both hands with the player's zoom fraction.
    // S3's extra main-hand ADS_IN clip interrupts it for one frame before
    // the idle-to-ADS transition. Preserve that notification for other weapons.
    if (!attached || caller!=0x8658E1 || !EligibleWeapon(Side::Client,weapon))
        return originalClientZoomIn(weapon);
    Pair pair; unsigned hand=0;
    if (!Find(Side::Client,weapon,pair,hand))
        return originalClientZoomIn(weapon);
    Identity excluded;
    const bool mateExcluded=ResolveNativeHandle(Side::Client,
        Read<uint32_t>(pair.owner.pointer,layouts[0].excludedAlt),excluded) &&
        excluded.pointer==pair.hands[1].pointer;
    if (!MayNotifyPairedZoom(SelectionContext(Side::Client,pair),hand,mateExcluded) ||
        !Read<uint8_t>(pair.owner.pointer,0x1881))
        return originalClientZoomIn(weapon);
    static std::atomic<unsigned> traces{};
    if (traceEnabled && traces.fetch_add(1,std::memory_order_relaxed)<24)
        TracePair(Side::Client,pair,"paired-idle-zoom-in");
}

// Do not depend on which normal slot the script controller visits first.
// Copy only this owner's current registered slot identities while holding the
// registry mutex; release it before all validation/native/script callbacks.
bool StowOutgoingServerPairs(const Pair& current)
{
    if (!Validate(Side::Server, current)) return false;
    const auto& layout = layouts[Index(Side::Server)];
    const uint32_t mainHandles[2] = {
        Read<uint32_t>(current.owner.pointer, layout.inventory),
        Read<uint32_t>(current.owner.pointer, layout.inventory + 4)};
    std::array<Pair,2> pairs{};
    std::array<bool,2> found{};
    {
        auto& state = runtime[Index(Side::Server)];
        std::lock_guard<std::mutex> lock(state.mutex);
        for (const auto& pair : state.pairs)
            if (pair.slot < 2 && pair.owner.pointer == current.owner.pointer &&
                pair.owner.NativeHandle() == current.owner.NativeHandle() &&
                pair.hands[0].NativeHandle() == mainHandles[pair.slot])
            { pairs[pair.slot] = pair; found[pair.slot] = true; }
    }
    for (unsigned slot=0;slot<2;++slot)
        if (found[slot] && Validate(Side::Server, pairs[slot]) &&
            FollowPairSelection(ServerSelectionContext(pairs[slot])) == SelectionAction::StowOwnMate)
            if (!SelectServerPair(pairs[slot], false)) return false;
    return Validate(Side::Server, current);
}

OwnedOutgoingAlt RegisteredOutgoingAlt(const Pair& incoming, const PairSelectionContext& context)
{
    OwnedOutgoingAlt result{};
    if (!LivePairSelection(context)) return result;
    const auto& layout = layouts[Index(Side::Server)];
    uint32_t handle = 0xFFFFFFFF;
    if (context.foreignActiveAlt)
        handle = Read<uint32_t>(incoming.owner.pointer, layout.active + 4);
    else if (context.pendingAlt >= 5 && context.pendingAlt <= 6 &&
        context.pendingAlt != incoming.slot + 5)
        handle = Read<uint32_t>(incoming.owner.pointer, layout.inventory + context.pendingAlt * 4);
    Identity identity;
    Pair outgoing;
    unsigned hand = 0;
    if (!ResolveNativeHandle(Side::Server, handle, identity) ||
        !Find(Side::Server, identity.pointer, outgoing, hand) || hand != 1 ||
        outgoing.slot == incoming.slot) return result;
    result.registeredLive = true;
    result.sameOwner = outgoing.owner.pointer == incoming.owner.pointer &&
        outgoing.owner.NativeHandle() == incoming.owner.NativeHandle();
    result.slot = outgoing.slot;
    result.actualMateMatches = Read<uint32_t>(incoming.owner.pointer, layout.active + 4) ==
        outgoing.hands[1].NativeHandle();
    result.pendingMateMatches = context.pendingAlt == outgoing.slot + 5;
    return result;
}

// Explicit SERVER grant preparation. Queue the requested main with the same
// native helper used by normal selection, then raise its own mate before the
// caller selects main through the supported engine path. No direct replicated
// field writes, sequence injection, clip changes or wait-based synchronization.
bool PrepareServerPairActivation(const Pair& pair)
{
    const auto context = ServerSelectionContext(pair);
    const auto outgoing = RegisteredOutgoingAlt(pair, context);
    const char* stage = "admission";
    bool ok = CanPreparePairActivation(context, outgoing);
    using Queue = void (*)(void*, int, void*);
    auto queue = reinterpret_cast<Queue>(image + 0xB53240);
    const bool queuedHere = ok && !context.mainActive && context.pendingMain == 0xFF;
    if (ok)
    {
        if (queuedHere) queue(pair.owner.pointer, 0, pair.hands[0].pointer);
        stage = "queued-identity";
        ok = Validate(Side::Server, pair);
        if (ok) { stage = "outgoing-stow"; ok = StowOutgoingServerPairs(pair); }
        if (ok) { stage = "mate-selection"; ok = SelectServerPair(pair, true); }
    }
    if (!ok && queuedHere && Validate(Side::Server, pair) &&
        Read<uint8_t>(pair.owner.pointer, 0x16D8) == pair.slot &&
        Read<uint32_t>(pair.owner.pointer, layouts[1].active) != pair.hands[0].NativeHandle())
        queue(pair.owner.pointer, 0, nullptr);
    if (traceEnabled && runtime[1].prepareTraces.fetch_add(1, std::memory_order_relaxed) < 24)
    {
        char detail[768]{};
        if (Validate(Side::Server, pair)) DescribePair(Side::Server, pair, detail, sizeof(detail));
        Log("Prepare SERVER stage=%s accepted=%d queuedHere=%d before=%d/%d/%u/%u %s\n",
            stage, ok, queuedHere, context.mainActive, context.mateActive,
            context.pendingMain, context.pendingAlt, detail);
    }
    return ok;
}

// Full pinned native mappers: CLIENT A57DC0 / SERVER101ABA0 each calls
// its own original one-handed query before its untouched jump-table mapping.
// The source query's paired branch requires current main/current mate and
// excludes owner16E8(CLIENT)/16C0(SERVER). For a native draw transaction only,
// use its precise pending counterpart after verifying the same exclusion.
int MapPairDrawActivity(Side side,void* weapon,int activity)
{
    auto& state=runtime[Index(side)];
    DrawMapCall call{};
    DrawMapCall* active=nullptr;
    Pair pair;unsigned hand=0;
    if (attached && NativeDrawActivity(activity) && EligibleWeapon(side,weapon) &&
        Find(side,weapon,pair,hand) && PendingDrawAdmission(side,pair,hand,activity))
    { call={pair,weapon,hand,activity};active=&call; }
    RestoringDrawScope<DrawMapCall> scope(scopedDrawMap[Index(side)],active);
    const int mapped=state.mapActivity(weapon,activity);
    if (active && traceEnabled && state.drawMapTraces.fetch_add(1,std::memory_order_relaxed)<32)
        Log("Pending draw map %s hand=%u nativeActivity=%d mapped=%d predicateExtended=%d.\n",
            side==Side::Client?"CLIENT":"SERVER",hand,activity,mapped,call.extended);
    return mapped;
}
bool OneHandedForPairDraw(Side side,void* weapon)
{
    // Preserve every original positive result and all behavior outside the
    // matching mapper's thread-local stack. No player/global flags are set.
    if (runtime[Index(side)].oneHanded(weapon)) return true;
    auto* call=scopedDrawMap[Index(side)];
    Pair fresh; unsigned hand=0;
    if (!attached || !call || call->weapon!=weapon ||
        !Find(side,weapon,fresh,hand) || hand!=call->hand || fresh.slot!=call->pair.slot ||
        fresh.owner.NativeHandle()!=call->pair.owner.NativeHandle() ||
        fresh.hands[0].NativeHandle()!=call->pair.hands[0].NativeHandle() ||
        fresh.hands[1].NativeHandle()!=call->pair.hands[1].NativeHandle() ||
        !PendingDrawAdmission(side,fresh,hand,call->activity)) return false;
    call->extended=true;
    return true;
}
int ClientMapPairDrawActivity(void* weapon,int activity)
{ return MapPairDrawActivity(Side::Client,weapon,activity); }
int ServerMapPairDrawActivity(void* weapon,int activity)
{ return MapPairDrawActivity(Side::Server,weapon,activity); }
bool ClientOneHandedForPairDraw(void* weapon)
{ return OneHandedForPairDraw(Side::Client,weapon); }
bool ServerOneHandedForPairDraw(void* weapon)
{ return OneHandedForPairDraw(Side::Server,weapon); }

// Native33EACC uses this process-owned symbol table for RSEQ modifiers,
// guarded by the adjacent native spin RW lock. Find480190 is non-allocating,
// but mutates the lookup's temporary comparison context, so it needs WRITE
// ownership. Never use this DLL's CUtlSymbol static pool or insert a token.
static_assert(sizeof(NativeActivitySymbolLock) == 8, "Native symbol lock ABI");
static_assert(ACT_VM_DRAW==449 && ACT_VM_DRAWFIRST==451 &&
    ACT_VM_ONEHANDED_DRAW==632 && ACT_VM_ONEHANDED_DRAWFIRST==633, "Pinned native draw enum");
static_assert(ACT_VM_ONEHANDED_RELOADEMPTY == nativeEmptyReloadActivity,
    "Hash-pinned S3 reload-empty activity");
enum class EmptySymbolStatus { Contended, DomainMismatch, EmptyMissing, EmptyAlias, Found };
struct EmptySymbolResult
{
    EmptySymbolStatus status{EmptySymbolStatus::Contended};
    uint16_t dual{0xFFFF}, alt{0xFFFF}, empty{0xFFFF};
    unsigned lockBefore{}, writerBefore{};
};
const char* EmptySymbolStatusName(EmptySymbolStatus status)
{
    switch (status)
    {
    case EmptySymbolStatus::Contended: return "lock-contended";
    case EmptySymbolStatus::DomainMismatch: return "domain-mismatch";
    case EmptySymbolStatus::EmptyMissing: return "empty-missing";
    case EmptySymbolStatus::EmptyAlias: return "empty-alias";
    default: return "found";
    }
}
EmptySymbolResult NativeEmptyReloadSymbol(uint16_t dual, uint16_t alt)
{
    EmptySymbolResult result{};
    const auto* rawLock = reinterpret_cast<const volatile unsigned*>(image + 0x234F4388);
    result.lockBefore = rawLock[0];
    result.writerBefore = rawLock[1];
    auto* lock = reinterpret_cast<NativeActivitySymbolLock*>(image + 0x234F4388);
    const auto thread = GetCurrentThreadId();
    if (!TryNativeActivitySymbolLock(*lock, thread)) return result;
    {
        struct Scope
        {
            NativeActivitySymbolLock* lock;
            unsigned long thread;
            ~Scope() { ReleaseNativeActivitySymbolLock(*lock, thread); }
        } scope{lock,thread};
        // RCX table, RDX output word, R8 string. No insertion, retained
        // pointers, engine callbacks or logging while owning this native lock.
        using FindSymbol = uint16_t* (*)(void*, uint16_t*, const char*);
        auto find = reinterpret_cast<FindSymbol>(image + 0x480190);
        find(image + 0x234F4328, &result.dual, "dualwield");
        find(image + 0x234F4328, &result.alt, "althand");
        find(image + 0x234F4328, &result.empty, "emptyclip");
    }
    if (result.dual != dual || result.alt != alt)
        result.status = EmptySymbolStatus::DomainMismatch;
    else if (result.empty == 0xFFFF) result.status = EmptySymbolStatus::EmptyMissing;
    else if (result.empty == dual || result.empty == alt) result.status = EmptySymbolStatus::EmptyAlias;
    else result.status = EmptySymbolStatus::Found;
    return result;
}

// Native S3 builds first-person modifiers from its player context. The
// newer WEPN activitymodifier1p key is not consumed by this path. Supply only
// the pair's hand/dual predicates at the existing selector boundary: preserve
// all native crouch/ADS/movement/legend predicates and all sequence choices.
int SelectPairSequence(Side side, void* weapon, int activity, const uint16_t* modifiers, int count)
{
    auto& state = runtime[Index(side)];
    auto original = state.selectSequence;
    Pair pair;
    unsigned hand = 0;
    if (!attached || !EligibleWeapon(side, weapon))
        return original(weapon, activity, modifiers, count);
    if (!Find(side, weapon, pair, hand))
    {
        if (traceEnabled && (activity == 451 || activity == 633) &&
            state.firstDrawTraces.fetch_add(1, std::memory_order_relaxed) < 32)
            Log("First draw context %s activity=%d reason=pair-not-registered.\n",
                side == Side::Client ? "CLIENT" : "SERVER", activity);
        return original(weapon, activity, modifiers, count);
    }
    const int mode = PairMode(side, pair);
    const auto& layout = layouts[Index(side)];
    const bool mainActive = Read<uint32_t>(pair.owner.pointer, layout.active) == pair.hands[0].NativeHandle();
    const bool mateActive = Read<uint32_t>(pair.owner.pointer, layout.active + 4) == pair.hands[1].NativeHandle();
    // A heal/ability owns any unrelated alt hand. Do not force its presentation
    // into a paired pose, or change an inactive unrelated weapon's selection.
    const bool pendingDraw = NativeMappedDrawActivity(activity) &&
        PendingDrawAdmission(side,pair,hand,activity);
    const bool dual = mode == 0 && ((mainActive && mateActive) || pendingDraw);
    const bool single = mode == 1 && hand == 0 && mainActive;
    if (traceEnabled && (activity == 449 || activity == 451 || activity == 632 || activity == 633) &&
        state.firstDrawTraces.fetch_add(1, std::memory_order_relaxed) < 32)
    {
        const size_t pending = side == Side::Client ? 0x1700 : 0x16D8;
        PairSelectionContext c{};
        c.registered = c.identitiesValid = true;
        c.slot = pair.slot; c.mode = mode; c.mainActive = mainActive; c.mateActive = mateActive;
        c.foreignActiveAlt = !mateActive && Read<uint32_t>(pair.owner.pointer, layout.active + 4) != 0xFFFFFFFF;
        c.pendingMain = Read<uint8_t>(pair.owner.pointer, pending);
        c.pendingAlt = Read<uint8_t>(pair.owner.pointer, pending + 1);
        Log("First draw context %s hand=%u activity=%d mode=%d main=%d mate=%d pending=%u/%u admitted=%d pendingCandidate=%d.\n",
            side == Side::Client ? "CLIENT" : "SERVER", hand, activity, mode,
            mainActive, mateActive, c.pendingMain, c.pendingAlt, dual || single,
            PendingMateFirstDraw(c, hand, activity));
    }
    if (!dual && !single)
        return original(weapon, activity, modifiers, count);
    // These initialized engine CUtlSymbol entries are shared by the client
    // and server builders (A39850/FEACCA), not symbols from this DLL's pool.
    const uint16_t dualSymbol = Read<uint16_t>(image, 0x2371A66);
    const uint16_t altSymbol = Read<uint16_t>(image, 0x2371A68);
    std::array<uint16_t, 64> scoped{};
    int used = arenas::akimbo::BuildActivityContext(scoped, modifiers, count,
        dualSymbol, altSymbol, hand, dual);
    if (used < 0) return original(weapon, activity, modifiers, count);
    if (NeedEmptyReloadContext(dual, mode,
        strcmp(static_cast<const char*>(weapon) + layout.name,
            "mp_weapon_arenas_shotgun_pistol_akimbo") == 0,
        activity, Read<int>(weapon, layout.clip), Read<int>(weapon, layout.capacity)))
    {
        const auto lookup = NativeEmptyReloadSymbol(dualSymbol, altSymbol);
        const uint16_t empty = lookup.status == EmptySymbolStatus::Found ? lookup.empty : 0xFFFF;
        const bool nativeHadEmpty = empty != 0xFFFF &&
            std::find(scoped.begin(), scoped.begin() + used, empty) != scoped.begin() + used;
        const int augmented = AppendActivitySymbol(scoped, used, empty);
        // Missing symbol, lock contention or full bounded buffer retains the
        // accepted native hand context exactly; never replace a caller token.
        if (augmented >= 0) used = augmented;
        if (traceEnabled && state.emptyReloadTraces.fetch_add(1, std::memory_order_relaxed) < 12)
            Log("Empty reload context %s hand=%u reason=%s nativeHadEmpty=%d token=%u appended=%d known=%u/%u found=%u/%u/%u lock=%X writer=%u thread=%u.\n",
                side == Side::Client ? "CLIENT" : "SERVER", hand,
                EmptySymbolStatusName(lookup.status), nativeHadEmpty, empty,
                augmented >= 0 && !nativeHadEmpty, dualSymbol, altSymbol,
                lookup.dual, lookup.alt, lookup.empty, lookup.lockBefore, lookup.writerBefore,
                GetCurrentThreadId());
    }
    const int selected = original(weapon, activity, scoped.data(), used);
    if (traceEnabled && state.animationTraces.fetch_add(1, std::memory_order_relaxed) < 24)
        Log("Animation %s hand=%u mode=%d activity=%d modifiers=%d/%d sequence=%d.\n",
            side == Side::Client ? "CLIENT" : "SERVER", hand, mode, activity, count, used, selected);
    return selected;
}
int ClientSelectPairSequence(void* weapon, int activity, const uint16_t* modifiers, int count)
{ return SelectPairSequence(Side::Client, weapon, activity, modifiers, count); }
int ServerSelectPairSequence(void* weapon, int activity, const uint16_t* modifiers, int count)
{ return SelectPairSequence(Side::Server, weapon, activity, modifiers, count); }

bool CanZoom(Side side, void* owner)
{
    auto original = runtime[Index(side)].canZoom;
    const auto& layout = layouts[Index(side)];
    Identity main;
    Pair pair;
    unsigned hand = 0;
    if (!attached || !ResolveNativeHandle(side, Read<uint32_t>(owner, layout.active), main) ||
        !Find(side, main.pointer, pair, hand) || hand != 0 ||
        pair.owner.pointer != owner || !Active(side, pair))
        return original(owner);
    // S3 checks the primary alone. If the alternate hand is still reloading,
    // zoom would start in the single ADS pose and snap to paired ADS later.
    if (PairMode(side, pair) == 0 && Read<uint8_t>(pair.hands[1].pointer, layout.reloading))
        return false;
    struct Scope
    {
        void*& current;
        void* previous;
        Scope(void*& slot, void* value) : current(slot), previous(slot) { current = value; }
        ~Scope() { current = previous; }
    } scope(scopedZoomOwner[Index(side)], owner);
    // Original CanZoom still checks reload, permissions, movement, pending
    // switches and ammunition. Only its blanket legacy-dual rejection differs.
    return original(owner);
}

bool DualPrimary(Side side, void* owner)
{
    if (attached && scopedZoomOwner[Index(side)] == owner) return false;
    return runtime[Index(side)].dualPrimary(owner);
}

bool ClientCanZoom(void* owner) { return CanZoom(Side::Client, owner); }
bool ServerCanZoom(void* owner) { return CanZoom(Side::Server, owner); }
bool ClientDualPrimary(void* owner) { return DualPrimary(Side::Client, owner); }
bool ServerDualPrimary(void* owner) { return DualPrimary(Side::Server, owner); }

bool Register(Side side, const Identity& first, const Identity& second, const char*& reason)
{
    reason = "eligible native types";
    if (!attached || first.pointer == second.pointer ||
        !EligibleWeapon(side, first.pointer) || !EligibleWeapon(side, second.pointer))
        return false;
    const auto& layout = layouts[Index(side)];
    Pair pair;
    pair.hands[0] = first;
    pair.hands[1] = second;
    reason = "resolve native owner";
    if (!ResolveNativeHandle(side, Read<uint32_t>(first.pointer, layout.owner), pair.owner))
        return false;
    const auto firstHandle = first.NativeHandle();
    reason = "main normal slot 0/1";
    for (pair.slot = 0; pair.slot < 2; ++pair.slot)
        if (Read<uint32_t>(pair.owner.pointer, layout.inventory + pair.slot * 4) == firstHandle)
            break;
    if (pair.slot >= 2) return false;
    reason = "pair lifetime/type/owner/mate slot/player";
    if (!Validate(side, pair)) return false;
    auto& state = runtime[Index(side)];
    std::lock_guard<std::mutex> lock(state.mutex);
    for (auto it = state.pairs.begin(); it != state.pairs.end();)
    {
        if (!Validate(side, *it)) { it = state.pairs.erase(it); continue; }
        for (const auto& existing : it->hands)
            if (existing.pointer == first.pointer || existing.pointer == second.pointer)
                return existing.pointer == first.pointer && it->hands[1].pointer == second.pointer;
        ++it;
    }
    reason = "registry capacity";
    if (state.pairs.size() >= maxPairs) return false;
    state.pairs.push_back(pair);
    if (state.bindTraces++ < 16) TracePair(side, pair, "bound");
    return true;
}

bool GetSnapshot(Side side, const Pair& pair, void* weapon, Snapshot& snapshot)
{
    const auto& layout = layouts[Index(side)];
    auto* globals = Read<const unsigned char*>(image, layout.globals);
    if (!globals) return false;
    snapshot.now = Read<float>(globals, 0x28);
    if ((Read<int>(weapon, layout.predictionCount) > 0 ||
        (Read<int>(weapon, layout.predictionFlag) == 0 && Read<uint8_t>(weapon, layout.predictionByte) == 0)) &&
        Read<int>(weapon, layout.predictionEnabled) > 0)
        snapshot.now = Read<float>(weapon, layout.predictionTime);
    for (unsigned hand = 0; hand < 2; ++hand)
    {
        void* current = pair.hands[hand].pointer;
        snapshot.clip[hand] = Read<int>(current, layout.clip);
        snapshot.capacity[hand] = Read<int>(current, layout.capacity);
        snapshot.reloading[hand] = Read<uint8_t>(current, layout.reloading) != 0;
        snapshot.lastAttack[hand] = Read<float>(current, layout.lastAttack);
    }
    const float first = runtime[Index(side)].interval(pair.hands[0].pointer);
    const float second = runtime[Index(side)].interval(pair.hands[1].pointer);
    // The gun that fired last advances both hands' earliest next shot in
    // retail. Its active/offhand mod can have a different native fire rate.
    snapshot.interval = snapshot.lastAttack[0] > snapshot.lastAttack[1] ? first :
        snapshot.lastAttack[1] > snapshot.lastAttack[0] ? second : (std::max)(first, second);
    // Wingman uses one main-owned S3 two-shot input queue. The mate is a
    // one-shot endpoint, not a second independently admitted burst. Its
    // private native mod uses the same pair interval to preserve the queue.
    if (strcmp(static_cast<const char*>(pair.hands[0].pointer) + layout.name,
        "mp_weapon_arenas_wingman") == 0) snapshot.interval = first;
    return Valid(snapshot);
}

// The real native Reload entry owns permission callbacks, reserve checks,
// reload state, animation selection, milestones, fill and ready events. Couple
// only a newly admitted reload transaction for an active private pair. Never
// write reload flags, animation clocks, reserve ammunition or clip contents.
bool Reload(Side side, void* weapon)
{
    auto& state = runtime[Index(side)];
    auto original = state.reload;
    Pair pair;
    unsigned hand = 0;
    Snapshot before{};
    if (!attached || !EligibleWeapon(side, weapon) || !Find(side, weapon, pair, hand) ||
        !Active(side, pair) || PairMode(side, pair) != 0 || scopedReloadPair[Index(side)] == pair.hands[0].pointer ||
        !GetSnapshot(side, pair, weapon, before) || before.reloading[hand])
        return original(weapon);
    struct Scope
    {
        void*& current;
        void* previous;
        Scope(void*& slot, void* value) : current(slot), previous(slot) { current = value; }
        ~Scope() { current = previous; }
    } scope(scopedReloadPair[Index(side)], pair.hands[0].pointer);
    const bool started = original(weapon);
    // The original can invoke script callbacks. Re-resolve the full entity
    // generations, inventory identities, ownership and mode before any read.
    if (!started || !Validate(side, pair) || !Active(side, pair) || PairMode(side, pair) != 0) return started;
    Snapshot after{};
    if (!GetSnapshot(side, pair, weapon, after)) return started;
    const auto& layout = layouts[Index(side)];
    void* other = pair.hands[1u - hand].pointer;
    const float ready = Read<float>(other, layout.lastAttack + 4);
    const float attack = Read<float>(other, layout.lastAttack + 8);
    if (!std::isfinite(ready) || !std::isfinite(attack) ||
        !arenas::akimbo::ShouldMirrorReload(before, after, hand, started,
            (std::max)(ready, attack)))
        return started;
    // Call its own trampoline once. Native refusal leaves the real requested
    // hand's successful reload intact; it never fabricates a second success.
    const bool mateStarted = original(other);
    if (traceEnabled && state.reloadTraces.fetch_add(1, std::memory_order_relaxed) < 16)
        Log("Reload %s requestedHand=%u started=%d mateStarted=%d.\n",
            side == Side::Client ? "CLIENT" : "SERVER", hand, started, mateStarted);
    return started;
}
bool ClientReload(void* weapon) { return Reload(Side::Client, weapon); }
bool ServerReload(void* weapon) { return Reload(Side::Server, weapon); }

void PropagateNativeDeadline(Side side, const Pair& pair)
{
    if (!Validate(side, pair) || !Active(side, pair)) return;
    const auto& layout = layouts[Index(side)];
    float deadline = -std::numeric_limits<float>::infinity();
    for (const auto& hand : pair.hands)
    {
        const float ready = Read<float>(hand.pointer, layout.lastAttack + 4);
        const float primary = Read<float>(hand.pointer, layout.lastAttack + 8);
        if (!std::isfinite(ready) || !std::isfinite(primary)) return;
        deadline = (std::max)(deadline, (std::max)(ready, primary));
    }
    // This is the real S3 OverrideNextAttackTime implementation, exposed by
    // that script API. It extends both native readiness/primary schedules,
    // including SERVER dirty notifications. Retail similarly advances both
    // guns after a real shot. Leaving main's schedule behind can freeze its
    // native attackTimeThisFrame on an already-consumed shot candidate.
    using OverrideAttack = void (*)(void*, float);
    auto setter = reinterpret_cast<OverrideAttack>(image + layout.overrideAttackRva);
    setter(pair.hands[0].pointer, deadline);
    if (Validate(side, pair) && Active(side, pair))
        setter(pair.hands[1].pointer, deadline);
}

BurstProgress ReadBurstProgress(Side side, const Pair& pair)
{
    const size_t count = side == Side::Client ? 0x166c : 0x155c;
    const auto& layout = layouts[Index(side)];
    BurstProgress result;
    for (unsigned hand = 0; hand != 2; ++hand)
    {
        const void* weapon = pair.hands[hand].pointer;
        result.count[hand] = Read<int>(weapon, count);
        result.index[hand] = Read<int>(weapon, count + 4);
        result.clip[hand] = Read<int>(weapon, layout.clip);
        result.lastAttack[hand] = Read<float>(weapon, layout.lastAttack);
    }
    return result;
}

bool CanNotifyBurstProgress(Side side, void* weapon)
{
    if (side == Side::Client) return true;
    const uint16_t edict = Read<uint16_t>(weapon, 0x58);
    if (edict == 0xffff) return true;
    const auto* globals = Read<const unsigned char*>(image, layouts[Index(side)].globals);
    return edict < maxEdicts && globals && Read<void*>(globals, 0x78);
}

void CreditMainBurstProgress(Side side, void* weapon, int next)
{
    // Reproduce the pinned native Primary tail: client prediction increments
    // its local field; SERVER first marks the same network-edict dirty bit.
    // This credits an already fired mate round, never creates or spends ammo.
    if (side == Side::Server)
    {
        const uint16_t edict = Read<uint16_t>(weapon, 0x58);
        if (edict != 0xffff)
        {
            auto* globals = Read<unsigned char*>(image, layouts[Index(side)].globals);
            auto* flags = Read<unsigned char*>(globals, 0x78);
            InterlockedOr16(reinterpret_cast<volatile SHORT*>(flags + 0x40 + edict * 2), 0x200);
        }
    }
    const size_t index = side == Side::Client ? 0x1670 : 0x1560;
    memcpy(static_cast<unsigned char*>(weapon) + index, &next, sizeof(next));
}

bool HasAmmoForPendingBurst(Side side, void* weapon)
{
    auto original = runtime[Index(side)].burstAmmo;
    Pair pair;
    unsigned hand = 0;
    Snapshot snapshot;
    const auto& layout = layouts[Index(side)];
    if (!attached || !EligibleWeapon(side, weapon) ||
        strcmp(static_cast<const char*>(weapon) + layout.name, "mp_weapon_arenas_wingman") != 0 ||
        !Find(side, weapon, pair, hand) || hand != 0 || !Active(side, pair) || PairMode(side, pair) != 0 ||
        !GetSnapshot(side, pair, weapon, snapshot) || snapshot.reloading[0] || snapshot.reloading[1])
        return original(weapon);
    const BurstProgress progress = ReadBurstProgress(side, pair);
    // Native continuation checks the main magazine before calling Primary.
    // Its final queued round can belong to the real, nonempty mate instead.
    // Preserve the mate's complete native ammo query, not a fabricated true.
    if (progress.clip[0] == 0 && CanCreditRoutedMate(progress) &&
        Read<uint8_t>(pair.hands[1].pointer, side == Side::Client ? 0x1348 : 0x1238) != 0)
        return original(pair.hands[1].pointer);
    return original(weapon);
}
bool ClientBurstAmmo(void* weapon) { return HasAmmoForPendingBurst(Side::Client, weapon); }
bool ServerBurstAmmo(void* weapon) { return HasAmmoForPendingBurst(Side::Server, weapon); }

bool Primary(Side side, void* weapon)
{
    auto original = runtime[Index(side)].primary;
    Pair pair;
    unsigned hand = 0;
    if (!attached) return original(weapon);
    if (!Find(side, weapon, pair, hand))
    {
        // New private classes are usable only as a validated pair. A client
        // may receive one native entity before its mate/registry binding; do
        // not let that gap fall through to legacy per-hand RMB prediction.
        // Every ordinary and legacy class keeps its original native behavior.
        return EligibleWeapon(side, weapon) ? false : original(weapon);
    }
    const auto& layout = layouts[Index(side)];
    const bool mainActive = Read<uint32_t>(pair.owner.pointer, layout.active) == pair.hands[0].NativeHandle();
    const bool mateActive = Read<uint32_t>(pair.owner.pointer, layout.active + 4) == pair.hands[1].NativeHandle();
    const FireRoute route = RouteForMode(PairMode(side, pair), hand, mainActive, mateActive);
    if (route != FireRoute::AlternatingPair)
    {
        // A bound pair in explicit single mode uses the main gun's ordinary
        // native ammo/permission/cadence path. Keep the stored mate untouched.
        // Missing mate replication or an in-progress mode change fails closed.
        return route == FireRoute::SingleMain ? original(weapon) : false;
    }
    Snapshot snapshot;
    // The original input hook was an offhand-ABILITY loop and did not run for
    // normal inventory guns. Let the real main-hand input pipeline request a
    // shot, then execute the next real weapon's complete native attack. Its
    // native callback, ammo decrement, animation and projectile retain that
    // weapon as `this`. Do not manufacture dual-wield command/button bits.
    const bool mainOwnsBurst = strcmp(static_cast<const char*>(pair.hands[0].pointer) + layout.name,
        "mp_weapon_arenas_wingman") == 0;
    const int burstIndex = mainOwnsBurst ? ReadBurstProgress(side, pair).index[0] : 0;
    bool valid = GetSnapshot(side, pair, weapon, snapshot);
    const int next = valid ? NextHand(snapshot, mainOwnsBurst, burstIndex) : -1;
    void* target = next >= 0 ? pair.hands[next].pointer : nullptr;
    // The ordinary caller checked main's deploy/permission/cooldown. Require
    // the actual target's equivalent native fields too before routing to it.
    // Read its own prediction time just as its original attack does.
    valid = valid && target && GetSnapshot(side, pair, target, snapshot);
    const float readyTime = target ? Read<float>(target, layout.lastAttack + 4) : 0;
    const float primaryTime = target ? Read<float>(target, layout.lastAttack + 8) : 0;
    const size_t allowed = side == Side::Server ? 0x1238 : 0x1348;
    const bool targetReady = valid && Read<uint8_t>(target, allowed) != 0 &&
        std::isfinite(readyTime) && std::isfinite(primaryTime) &&
        snapshot.now + 0.000001f >= (std::max)(readyTime, primaryTime);
    bool admitted = hand == 0 && next >= 0 && targetReady &&
        Admit(snapshot, static_cast<unsigned>(next), mainOwnsBurst, burstIndex);
    const bool routedWingmanMate = admitted && next == 1 && mainOwnsBurst;
    BurstProgress beforeBurst{};
    if (routedWingmanMate)
    {
        beforeBurst = ReadBurstProgress(side, pair);
        admitted = CanCreditRoutedMate(beforeBurst) && CanNotifyBurstProgress(side, pair.hands[0].pointer);
    }
    const bool result = admitted && original(pair.hands[next].pointer);
    if (result && Validate(side, pair))
    {
        const float firedAt = Read<float>(pair.hands[next].pointer, layout.lastAttack);
        if (std::isfinite(firedAt) && firedAt != snapshot.lastAttack[next])
        {
            if (routedWingmanMate && Active(side, pair) && PairMode(side, pair) == 0 &&
                CanNotifyBurstProgress(side, pair.hands[0].pointer))
            {
                int nextMainIndex = 0;
                if (CreditRoutedMate(beforeBurst, ReadBurstProgress(side, pair), nextMainIndex))
                    CreditMainBurstProgress(side, pair.hands[0].pointer, nextMainIndex);
            }
            PropagateNativeDeadline(side, pair);
        }
    }
    if (runtime[Index(side)].attackTraces++ < 64)
    {
        char event[192]{};
        snprintf(event, sizeof(event), "primary request=%u valid=%d target=%d ready=%d admit=%d result=%d now=%.4f interval=%.4f",
            hand, valid, next, targetReady, admitted, result, snapshot.now, snapshot.interval);
        TracePair(side, pair, event);
    }
    return result;
}

bool ClientPrimary(void* weapon) { return Primary(Side::Client, weapon); }
bool ServerPrimary(void* weapon) { return Primary(Side::Server, weapon); }

template <Side side> bool ScriptIdentity(HSQUIRRELVM vm, int firstArgument, Identity& identity)
{
    SQInteger index = 0, encoded = 0;
    return SQ_SUCCEEDED(bridge->StackGetInteger(vm, firstArgument, &index)) &&
        SQ_SUCCEEDED(bridge->StackGetInteger(vm, firstArgument + 1, &encoded)) &&
        ResolveScript(side, index, encoded, identity);
}

template <Side side> SQRESULT ScriptBind(HSQUIRRELVM vm)
{
    Identity first, second;
    const char* reason = "registered VM ownership/context";
    bool ok = OwnsVM<side>(vm);
    if (ok) { reason = "first script identity"; ok = ScriptIdentity<side>(vm, 2, first); }
    if (ok) { reason = "second script identity"; ok = ScriptIdentity<side>(vm, 4, second); }
    if (ok) ok = Register(side, first, second, reason);
    if (!ok && traceEnabled && runtime[Index(side)].rejectedBindTraces++ < 16)
    {
        SQInteger a=-1, ah=-1, b=-1, bh=-1;
        bridge->StackGetInteger(vm, 2, &a); bridge->StackGetInteger(vm, 3, &ah);
        bridge->StackGetInteger(vm, 4, &b); bridge->StackGetInteger(vm, 5, &bh);
        const auto& layout = layouts[Index(side)];
        Log("[ArenasAkimbo trace] bind rejected %s stage=%s thread=%lu/%lu args=%lld:%lld/%lld:%lld native=%08X/%08X vtables=%p/%p names=%s/%s\n",
            side == Side::Server ? "SERVER" : "CLIENT", reason, GetCurrentThreadId(), runtime[Index(side)].scriptThread,
            static_cast<long long>(a), static_cast<long long>(ah), static_cast<long long>(b), static_cast<long long>(bh),
            first.NativeHandle(), second.NativeHandle(),
            first.pointer ? Read<void*>(first.pointer,0) : nullptr, second.pointer ? Read<void*>(second.pointer,0) : nullptr,
            first.pointer && Read<void*>(first.pointer,0)==image+layout.weaponVtable ? static_cast<char*>(first.pointer)+layout.name : "?",
            second.pointer && Read<void*>(second.pointer,0)==image+layout.weaponVtable ? static_cast<char*>(second.pointer)+layout.name : "?");
    }
    bridge->StackPushBool(vm, ok);
    return SQ_OK;
}

template <Side side> SQRESULT ScriptUnbind(HSQUIRRELVM vm)
{
    Identity identity;
    bool removed = false;
    if (OwnsVM<side>(vm) && ScriptIdentity<side>(vm, 2, identity))
    {
        if constexpr (side == Side::Server)
        {
            Pair pair;
            unsigned hand = 0;
            if (Find(side, identity.pointer, pair, hand) && !SelectServerPair(pair, false))
            {
                bridge->StackPushBool(vm, false);
                return SQ_OK;
            }
        }
        auto& state = runtime[Index(side)];
        std::lock_guard<std::mutex> lock(state.mutex);
        for (auto it = state.pairs.begin(); it != state.pairs.end();)
            if (it->hands[0].pointer == identity.pointer || it->hands[1].pointer == identity.pointer)
            { it = state.pairs.erase(it); removed = true; }
            else ++it;
    }
    bridge->StackPushBool(vm, removed);
    return SQ_OK;
}

template <Side side> SQRESULT ScriptCount(HSQUIRRELVM vm)
{
    Identity identity;
    Pair pair;
    unsigned hand = 0;
    Snapshot snapshot;
    int count = -1;
    if (OwnsVM<side>(vm) &&
        ScriptIdentity<side>(vm, 2, identity) && Find(side, identity.pointer, pair, hand) &&
        GetSnapshot(side, pair, identity.pointer, snapshot))
        count = PairMode(side, pair) == 1 ? snapshot.clip[0] :
            PairMode(side, pair) == 0 ? snapshot.clip[0] + snapshot.clip[1] : -1;
    bridge->StackPushInteger(vm, count);
    return SQ_OK;
}

template <Side side> SQRESULT ScriptDebugState(HSQUIRRELVM vm)
{
    Identity identity;
    Pair pair;
    unsigned hand = 0;
    char detail[768] = "invalid identity or no registered pair";
    if (OwnsVM<side>(vm) &&
        ScriptIdentity<side>(vm, 2, identity) && Find(side, identity.pointer, pair, hand))
        DescribePair(side, pair, detail, sizeof(detail));
    bridge->StackPushString(vm, detail, -1);
    return SQ_OK;
}

SQRESULT ScriptPrepareActivation(HSQUIRRELVM vm)
{
    Identity identity;
    Pair pair;
    unsigned hand = 0;
    const char* stage = "vm";
    bool ok = OwnsVM<Side::Server>(vm);
    if (ok) { stage = "identity"; ok = ScriptIdentity<Side::Server>(vm, 2, identity); }
    if (ok) { stage = "pair"; ok = Find(Side::Server, identity.pointer, pair, hand); }
    if (ok) { stage = "main-hand"; ok = hand == 0; }
    if (ok) { stage = "native"; ok = PrepareServerPairActivation(pair); }
    if (traceEnabled && runtime[1].prepareTraces.fetch_add(1, std::memory_order_relaxed) < 24)
        Log("Prepare API SERVER stage=%s accepted=%d hand=%u capabilities=255.\n", stage, ok, hand);
    bridge->StackPushBool(vm, ok);
    return SQ_OK;
}

SQRESULT ScriptSetActive(HSQUIRRELVM vm)
{
    Identity identity;
    Pair pair;
    unsigned hand = 0;
    SQBool enabled = false;
    bool ok = OwnsVM<Side::Server>(vm) &&
        ScriptIdentity<Side::Server>(vm, 2, identity) &&
        SQ_SUCCEEDED(bridge->StackGetBool(vm, 4, &enabled)) &&
        Find(Side::Server, identity.pointer, pair, hand) && hand == 0;
    if (ok)
    {
        if (!enabled) ok = SelectServerPair(pair, false);
        else
        {
            // A true dual-mode request follows native current/pending main
            // selection; it does not steal an inactive pair's selection.
            ok = StowOutgoingServerPairs(pair);
            if (ok)
            {
                const auto action = FollowPairSelection(ServerSelectionContext(pair));
                ok = action != SelectionAction::Reject &&
                    SelectServerPair(pair, action == SelectionAction::RaiseMate);
            }
        }
    }
    bridge->StackPushBool(vm, ok);
    return SQ_OK;
}

template <Side side> SQRESULT ScriptBalance(HSQUIRRELVM vm)
{
    Identity identity;
    Pair pair;
    unsigned hand = 0;
    Snapshot snapshot;
    BalancedClips result{};
    bool ok = OwnsVM<side>(vm) &&
        ScriptIdentity<side>(vm, 2, identity) && Find(side, identity.pointer, pair, hand) &&
        PairMode(side, pair) == 0 &&
        GetSnapshot(side, pair, identity.pointer, snapshot) && BalanceForMainInput(snapshot, result);
    if (ok)
    {
        // Use the native setters, including their server dirty/prediction
        // notifications. Never write networked clip fields directly.
        auto setter = runtime[Index(side)].setClip;
        const auto& layout = layouts[Index(side)];
        setter(pair.hands[0].pointer, result.first, true, true);
        // A native setter can dispatch script notifications. Recheck lifetime
        // and the untouched clip before accessing the other entity afterward.
        ok = Validate(side, pair) && Read<int>(pair.hands[0].pointer, layout.clip) == result.first &&
            Read<int>(pair.hands[1].pointer, layout.clip) == snapshot.clip[1];
        if (ok)
        {
            setter(pair.hands[1].pointer, result.second, true, true);
            ok = Validate(side, pair) && Read<int>(pair.hands[0].pointer, layout.clip) == result.first &&
                Read<int>(pair.hands[1].pointer, layout.clip) == result.second;
        }
    }
    bridge->StackPushBool(vm, ok);
    return SQ_OK;
}

template <Side side> SQRESULT ScriptCapabilities(HSQUIRRELVM vm)
{
    // This reports the implemented backend API. It is not release acceptance
    // of the mod's model, shop, activation or multiplayer prediction pipeline.
    bridge->StackPushInteger(vm, attached && OwnsVM<side>(vm) ? 0x3FF : 0);
    return SQ_OK;
}

void AddBinding(CSquirrelVM* vm, const char* name, const char* result,
    const char* arguments, void* callback)
{
    ScriptFunctionBinding_t binding;
    binding.Init(name, name, "Experimental scoped Arenas akimbo backend", result,
        arguments, false, callback);
    bridge->RegisterFunction(vm, &binding, true);
}

template <Side side> bool OwnsAbilityVM(HSQUIRRELVM vm, int generationArgument)
{
    SQInteger generation = 0;
    return OwnsVM<side>(vm) && SQ_SUCCEEDED(bridge->StackGetInteger(vm, generationArgument, &generation)) &&
        arenas::ability::CurrentGeneration(generation, abilityGeneration[Index(side)].load());
}

template <Side side> SQRESULT ScriptAbilityCapabilities(HSQUIRRELVM vm)
{
    bridge->StackPushInteger(vm, arenas::ability::Capabilities(arenas::ability::Ready(), attached.load(), OwnsAbilityVM<side>(vm, 2)));
    return SQ_OK;
}

SQRESULT ScriptAbilityMarkTeleportNoInterp(HSQUIRRELVM vm)
{
    using namespace arenas::ability;
    Identity player;
    int result = -1;
    // The genuine current SERVER VM and game/script execution thread are
    // checked before touching its entity pool or reading any supplied identity.
    if (attached && Ready() && OwnsAbilityVM<Side::Server>(vm, 4) && ServerExecutionThread() &&
        ServerWorldActive() && ScriptIdentity<Side::Server>(vm, 2, player))
    {
        result = MarkNoInterp([&] {
            Admission gate{};
            gate.backend = attached && Ready(); gate.server = true;
            gate.vmOwned = OwnsAbilityVM<Side::Server>(vm, 4);
            if (!gate.backend || !gate.vmOwned) return gate;
            gate.scriptThread = ServerExecutionThread();
            if (!gate.scriptThread) return gate;
            gate.worldActive = ServerWorldActive();
            if (!gate.worldActive) return gate;
            gate.identityCurrent = Current(Side::Server, player);
            if (!gate.identityCurrent) return gate;
            gate.actualPlayer = IsPlayer(Side::Server, player.pointer);
            if (!gate.actualPlayer) return gate;
            gate.fullNativeHandle = FullHandle(player.pointer, player.index, player.serial);
            if (!gate.fullNativeHandle) return gate;
            gate.alive = Alive(player.pointer); gate.notDeleting = NotDeleting(player.pointer);
            gate.validEdict = ValidEdict(player.pointer); gate.validParity = ValidParity(Parity(player.pointer));
            return gate;
        }, [&] { return NativeAddNoInterp(player.pointer); }, [&] { return Parity(player.pointer); });
    }
    bridge->StackPushInteger(vm, result);
    return SQ_OK;
}

bool AddAbilityBinding(CSquirrelVM* vm, const char* name, const char* arguments, void* callback)
{
    ScriptFunctionBinding_t binding;
    binding.Init(name, name, "Guarded native Arenas ability backend", "int", arguments, false, callback);
    return SQ_SUCCEEDED(bridge->RegisterFunction(vm, &binding, true));
}

template <Side side> void RegisterAbilityFunctions(CSquirrelVM* vm)
{
    const uint64_t generation = abilityGeneration[Index(side)].fetch_add(1) + 1;
    if (!generation || generation > static_cast<uint64_t>((std::numeric_limits<SQInteger>::max)())) return;
    bool bound = AddAbilityBinding(vm, "ArenasAbility_GetCapabilities", "int generation",
        reinterpret_cast<void*>(ScriptAbilityCapabilities<side>));
    if constexpr (side == Side::Server)
        bound = bound && AddAbilityBinding(vm, "ArenasAbility_MarkTeleportNoInterp", "int index, int handle, int generation",
            reinterpret_cast<void*>(ScriptAbilityMarkTeleportNoInterp));
    if (!bound) { Log("Ability native binding refused; facade was not published.\n"); return; }
    std::string script = "int arenasAbilityGeneration = " + std::to_string(generation) + "\n";
    script += R"SQ(table arenasAbilityApi = {
    GetCapabilities = int function() : (arenasAbilityGeneration) { return ArenasAbility_GetCapabilities( arenasAbilityGeneration ) }
    , IsAvailable = bool function() : (arenasAbilityGeneration) { return ArenasAbility_GetCapabilities( arenasAbilityGeneration ) != 0 }
)SQ";
    if constexpr (side == Side::Server)
        script += R"SQ(    , MarkTeleportNoInterp = int function( int index, int handle ) : (arenasAbilityGeneration) { return ArenasAbility_MarkTeleportNoInterp( index, handle, arenasAbilityGeneration ) }
)SQ";
    script += "}\ntable arenasAbilityRoot = getroottable()\narenasAbilityRoot.ArenasAbility_NativeApi <- arenasAbilityApi\n";
    if (!bridge->Run(vm, script.c_str())) Log("Ability native facade publication failed.\n");
}



template <Side side> bool PublishScriptApi(CSquirrelVM* vm)
{
    // R5R coded natives need not be enumerable root-table slots. Publish a
    // fixed facade with direct coded-native calls through the official Run
    // interface, so an optional mod can look them up without VM ABI access.
    std::string script = R"SQ(table arenasApi = {
    ArenasAkimbo_GetCapabilities = int function() { return ArenasAkimbo_GetCapabilities() },
    ArenasAkimbo_BindPair = bool function( int a, int ah, int b, int bh ) { return ArenasAkimbo_BindPair( a, ah, b, bh ) },
    ArenasAkimbo_UnbindPair = bool function( int index, int handle ) { return ArenasAkimbo_UnbindPair( index, handle ) },
    ArenasAkimbo_GetSharedClip = int function( int index, int handle ) { return ArenasAkimbo_GetSharedClip( index, handle ) },
    ArenasAkimbo_DebugState = string function( int index, int handle ) { return ArenasAkimbo_DebugState( index, handle ) }
)SQ";
    if constexpr (side == Side::Server)
        script += R"SQ(
    , ArenasAkimbo_PrepareActivation = bool function( int index, int handle ) { return ArenasAkimbo_PrepareActivation( index, handle ) }
    , ArenasAkimbo_SetPairActive = bool function( int index, int handle, bool active ) { return ArenasAkimbo_SetPairActive( index, handle, active ) }
    , ArenasAkimbo_BalanceClips = bool function( int index, int handle ) { return ArenasAkimbo_BalanceClips( index, handle ) }
)SQ";
    if constexpr (side == Side::Client)
        script += R"SQ(
    , ArenasRetailPistols_UpdateUiInputs = bool function( int index, int handle, float fov, bool cloaked ) { return ArenasRetailPistols_UpdateUiInputs( index, handle, fov, cloaked ) }
)SQ";
    script += "\n}\ntable arenasRoot = getroottable()\narenasRoot.ArenasAkimbo_NativeApi <- arenasApi\n";
    return bridge->Run(vm, script.c_str());
}

SQRESULT ScriptRetailUiInputs(HSQUIRRELVM vm)
{
    Identity player;
    SQInteger index=0, encoded=0;
    SQFloat fov=0;
    SQBool cloaked=false;
    bool ok=OwnsVM<Side::Client>(vm) &&
        SQ_SUCCEEDED(bridge->StackGetInteger(vm,2,&index)) &&
        SQ_SUCCEEDED(bridge->StackGetInteger(vm,3,&encoded)) &&
        SQ_SUCCEEDED(bridge->StackGetFloat(vm,4,&fov)) &&
        SQ_SUCCEEDED(bridge->StackGetBool(vm,5,&cloaked));
    const bool clear=ok && index==0 && encoded==0;
    if(ok && !clear)ok=ResolveScript(Side::Client,index,encoded,player) && IsPlayer(Side::Client,player.pointer)
        && std::isfinite(fov) && fov>=1.0f && fov<179.0f;
    const HMODULE module=GetModuleHandleA("arenas_retail_pistols_ui_runtime.dll");
    using Setter=bool (*)(float,int,bool);
    const auto setter=module?reinterpret_cast<Setter>(GetProcAddress(module,"ArenasRetailUI_SetLocalInputs")):nullptr;
    HMODULE pinned{};
    if(ok && setter)ok=GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
        reinterpret_cast<LPCSTR>(setter),&pinned)!=0 && setter(fov,cloaked?1:0,!clear);
    else ok=false;
    bridge->StackPushBool(vm,ok); return SQ_OK;
}

template <Side side> void RegisterFunctions(CSquirrelVM* vm)
{
    // This SDK calls FreeLibrary even when OnUnload refuses. Once the VM owns
    // our native closures, pin the module so neither those closures nor the
    // installed detours can ever target unmapped code during a plugin reload.
    HMODULE pinnedModule{};
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
        reinterpret_cast<LPCSTR>(&hasRegisteredVM), &pinnedModule))
    {
        Log("Could not pin native callbacks; no akimbo script API registered.\n");
        return;
    }
    hasRegisteredVM = true;
    auto& state = runtime[Index(side)];
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        state.pairs.clear();
        state.scriptThread = GetCurrentThreadId();
        state.scriptVM = vm;
        state.sharedState = vm->GetVM() ? vm->GetVM()->_sharedstate : nullptr;
        state.bindTraces = state.selectionTraces = state.attackTraces = 0;
        state.rejectedBindTraces = 0;
    }
    AddBinding(vm, "ArenasAkimbo_GetCapabilities", "int", "", reinterpret_cast<void*>(ScriptCapabilities<side>));
    AddBinding(vm, "ArenasAkimbo_BindPair", "bool",
        "int firstIndex, int firstHandle, int secondIndex, int secondHandle", reinterpret_cast<void*>(ScriptBind<side>));
    AddBinding(vm, "ArenasAkimbo_UnbindPair", "bool", "int index, int handle", reinterpret_cast<void*>(ScriptUnbind<side>));
    AddBinding(vm, "ArenasAkimbo_GetSharedClip", "int", "int index, int handle", reinterpret_cast<void*>(ScriptCount<side>));
    AddBinding(vm, "ArenasAkimbo_DebugState", "string", "int index, int handle", reinterpret_cast<void*>(ScriptDebugState<side>));
    // Ammo writes are authoritative only. Client reads native predicted clips;
    // it must not independently rebalance a partially replicated pair.
    if constexpr (side == Side::Server)
    {
        AddBinding(vm, "ArenasAkimbo_BalanceClips", "bool", "int index, int handle", reinterpret_cast<void*>(ScriptBalance<side>));
        AddBinding(vm, "ArenasAkimbo_PrepareActivation", "bool", "int index, int handle", reinterpret_cast<void*>(ScriptPrepareActivation));
        AddBinding(vm, "ArenasAkimbo_SetPairActive", "bool", "int index, int handle, bool active", reinterpret_cast<void*>(ScriptSetActive));
    }
    if constexpr (side == Side::Client)
        AddBinding(vm, "ArenasRetailPistols_UpdateUiInputs", "bool", "int index, int handle, float fov, bool cloaked",
            reinterpret_cast<void*>(ScriptRetailUiInputs));
    const bool published = PublishScriptApi<side>(vm);
    Log("Registered %s coded natives; root API publication: %s.\n",
        side == Side::Server ? "SERVER" : "CLIENT", published ? "success" : "failed");
    RegisterAbilityFunctions<side>(vm);
}

void ServerRegister(CSquirrelVM* vm) { RegisterFunctions<Side::Server>(vm); }
void ClientRegister(CSquirrelVM* vm) { RegisterFunctions<Side::Client>(vm); }

void Callback(bool install, bool server)
{
    PluginOperation_s operation{};
    operation.commandId = install ? PluginOperation_s::PluginCommand_e::PLUGIN_INSTALL_CALLBACK :
        PluginOperation_s::PluginCommand_e::PLUGIN_REMOVE_CALLBACK;
    operation.callbackId = server ? PluginOperation_s::PluginCallback_e::OnRegisterServerScriptFunctions :
        PluginOperation_s::PluginCallback_e::OnRegisterClientScriptFunctions;
    operation.name = server ? "ArenasAkimbo_ServerRegister" : "ArenasAkimbo_ClientRegister";
    operation.function = server ? reinterpret_cast<void*>(ServerRegister) : reinterpret_cast<void*>(ClientRegister);
    pluginSystem->RunOperation(&operation);
}

bool KnownExecutable()
{
    wchar_t path[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, path, MAX_PATH)) return false;
    std::ifstream stream(path, std::ios::binary);
    if (!stream) return false;
    BCRYPT_ALG_HANDLE algorithm{};
    BCRYPT_HASH_HANDLE hash{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return false;
    DWORD size = 0, written = 0;
    bool ok = BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
        reinterpret_cast<PUCHAR>(&size), sizeof(size), &written, 0) >= 0;
    std::vector<unsigned char> object(size);
    if (ok) ok = BCryptCreateHash(algorithm, &hash, object.data(), size, nullptr, 0, 0) >= 0;
    std::array<char, 65536> buffer{};
    while (ok && stream)
    {
        stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto amount = stream.gcount();
        if (amount > 0) ok = BCryptHashData(hash, reinterpret_cast<PUCHAR>(buffer.data()),
            static_cast<ULONG>(amount), 0) >= 0;
    }
    std::array<unsigned char, 32> digest{};
    if (ok) ok = BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) >= 0;
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    char hex[65]{};
    for (size_t i = 0; i < digest.size(); ++i) sprintf_s(hex + i * 2, 3, "%02x", digest[i]);
    return ok && (strcmp(hex, "bfe9066cf13db3b72fb1017a385260ac2337442f82c4acc96fca40cb7ff306ef") == 0 ||
        strcmp(hex, "8f27a93e0fa0d5b84b86371cdd7fd566b4f374e824bd4c8a16180a5b8499f9b5") == 0);
}

bool InstallHooks(bool dedicated)
{
    constexpr unsigned char queueSignature[] = {0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x18,0x57,0x48,0x83,0xEC,0x20,0x48};
    constexpr unsigned char activateSignature[] = {0x48,0x83,0xEC,0x28,0x44,0x8B,0xDA,0x4C,0x8B,0xD1,0x83,0xFA,0x03,0x72,0x10,0x48};
    constexpr unsigned char findSignature[] = {0x40,0x53,0x56,0x41,0x56,0x48,0x83,0xEC,0x20,0x4C,0x8B,0xF2,0x48,0x8B,0xD9,0x4D};
    constexpr unsigned char symbolTableReference[] = {0x48,0x8D,0x0D,0x5C,0x58,0x1B,0x23};
    constexpr unsigned char symbolLockReference[] = {0x8B,0x05,0xF9,0x58,0x1B,0x23};
    if (memcmp(image + 0xB53240, queueSignature, sizeof(queueSignature)) != 0 ||
        memcmp(image + 0xCDEF20, activateSignature, sizeof(activateSignature)) != 0 ||
        memcmp(image + 0x480190, findSignature, sizeof(findSignature)) != 0 ||
        memcmp(image + 0x33EAC5, symbolTableReference, sizeof(symbolTableReference)) != 0 ||
        memcmp(image + 0x33EA89, symbolLockReference, sizeof(symbolLockReference)) != 0)
        return false;
    constexpr unsigned char clientPrimary[] = {0x40,0x56,0x41,0x55,0x41,0x56,0x48,0x81,0xEC,0xA0,0,0,0,0x48,0x8B,0xF1};
    constexpr unsigned char serverPrimary[] = {0x40,0x55,0x56,0x57,0x41,0x55,0x48,0x81,0xEC,0xD8,0,0,0,0x48,0x8B,0xF9};
    constexpr unsigned char canZoomSignatures[2][16] = {
        {0x40,0x57,0x48,0x83,0xEC,0x30,0x48,0x8B,0xF9,0xE8,0xF2,0xB9,0xF6,0xFF,0x84,0xC0},
        {0x40,0x57,0x48,0x83,0xEC,0x30,0x48,0x8B,0xF9,0xE8,0xF2,0x6D,0xF6,0xFF,0x84,0xC0}};
    constexpr unsigned char dualSignatures[2][16] = {
        {0x48,0x83,0xEC,0x28,0x48,0x8B,0x01,0xFF,0x90,0x50,0x08,0,0,0x8B,0x50,0x44},
        {0x48,0x83,0xEC,0x28,0x48,0x8B,0x01,0xFF,0x90,0x60,0x0A,0,0,0x44,0x8B,0x40}};
    constexpr unsigned char selectorSignature[] = {0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x6C,0x24,0x10,0x48,0x89,0x74,0x24,0x18,0x57};
    constexpr unsigned char reloadSignatures[2][16] = {
        {0x40,0x53,0x48,0x83,0xEC,0x50,0x83,0xB9,0xFC,0x13,0,0,0,0x48,0x8B,0xD9},
        {0x40,0x53,0x57,0x48,0x83,0xEC,0x78,0x80,0xB9,0x97,0x12,0,0,0,0x48,0x8B}};
    constexpr unsigned char drawMapperSignatures[2][16] = {
        {0x40,0x53,0x48,0x83,0xEC,0x20,0x8B,0xDA,0xE8,0x93,0xFF,0xFF,0xFF,0x84,0xC0,0x0F},
        {0x40,0x53,0x48,0x83,0xEC,0x20,0x8B,0xDA,0xE8,0x83,0xFF,0xFF,0xFF,0x84,0xC0,0x0F}};
    constexpr unsigned char oneHandedSignatures[2][16] = {
        {0x48,0x83,0xEC,0x28,0x8B,0x81,0x00,0x13,0x00,0x00,0x83,0xF8,0xFF,0x74,0x40,0x0F},
        {0x40,0x53,0x48,0x83,0xEC,0x20,0x8B,0x91,0xF0,0x11,0x00,0x00,0x8B,0xC2,0x83,0xFA}};
    constexpr unsigned char nativeQuerySignatures[2][16] = {
        {0x40,0x53,0x48,0x83,0xEC,0x20,0x80,0xB9,0xF0,0x1B,0x00,0x00,0x00,0x48,0x8B,0xD9},
        {0x40,0x53,0x48,0x83,0xEC,0x20,0x80,0xB9,0x90,0x5C,0x00,0x00,0x00,0x48,0x8B,0xD9}};
    constexpr unsigned char excludedSignatures[2][16] = {
        {0x8B,0x93,0xE8,0x16,0x00,0x00,0x83,0xFA,0xFF,0x74,0x16,0x44,0x0F,0xB7,0xC2,0x49},
        {0x44,0x8B,0x83,0xC0,0x16,0x00,0x00,0x41,0x83,0xF8,0xFF,0x74,0x1A,0x41,0x0F,0xB7}};
    constexpr size_t nativeQueryRvas[2] = {0x86B040,0xBF6880};
    constexpr size_t excludedCodeRvas[2] = {0x86B08C,0xBF68D0};
    constexpr unsigned char cplayerSelectSignature[] = {0x48,0x89,0x5C,0x24,0x18,0x48,0x89,0x6C,0x24,0x20,0x56,0x57,0x41,0x56,0x48,0x83};
    constexpr unsigned char nativeCanSelectSignature[] = {0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xEC,0x20,0x41};
    constexpr unsigned char nativeBusySignature[] = {0x40,0x53,0x48,0x83,0xEC,0x20,0x4C,0x8B,0xC1,0x48,0x63,0xDA,0x0F,0xB6,0xCB,0xB8};
    constexpr unsigned char infoFlagSourceSignature[] = {0x48,0x8B,0x86,0xA8,0x15,0x00,0x00,0x48,0x8B,0xD6,0x48,0x8B,0xCF,0x44,0x0F,0xB6};
    constexpr unsigned char infoFlagReadSignature[] = {0x44,0x0F,0xB6,0x80,0x77,0x02,0x00,0x00,0xE8,0xFD,0xE7,0xF6,0xFF,0x84,0xC0,0x74};
    if (memcmp(image+0xbe39e0,cplayerSelectSignature,16)!=0 ||
        memcmp(image+0xb522d0,nativeCanSelectSignature,16)!=0 ||
        memcmp(image+0xb55030,nativeBusySignature,16)!=0 ||
        memcmp(image+0xbe3ab9,infoFlagSourceSignature,16)!=0 ||
        memcmp(image+0xbe3ac6,infoFlagReadSignature,16)!=0) return false;
    // Complete native counter increment and SERVER edict-notification tails,
    // byte-identical in both supported executables; see native QA evidence.
    constexpr unsigned char clientBurstTail[] = {
        0x83,0xbe,0x6c,0x16,0x00,0x00,0x00,0x7e,0x06,0xff,0x86,0x70,0x16,0x00,0x00};
    constexpr unsigned char serverBurstTail[] = {
        0x83,0xbf,0x5c,0x15,0x00,0x00,0x00,0x7e,0x36,0x8b,0x87,0x60,0x15,0x00,0x00,
        0x44,0x8d,0x40,0x01,0x41,0x3b,0xc0,0x74,0x27,0x0f,0xb7,0x47,0x58,0x66,0x83,
        0xf8,0xff,0x74,0x16,0x48,0x0f,0xbf,0xd0,0x48,0x8b,0x05,0x6b,0x1b,0x4e,0x0c,
        0x48,0x8b,0x48,0x78,0x66,0xf0,0x44,0x09,0x7c,0x51,0x40,0x44,0x89,0x87,0x60,
        0x15,0x00,0x00};
    if ((!dedicated && memcmp(image + 0xa46041, clientBurstTail, sizeof(clientBurstTail)) != 0) ||
        memcmp(image + 0x100a7d0, serverBurstTail, sizeof(serverBurstTail)) != 0) return false;
    constexpr size_t burstAmmoRvas[] = {0xa5ac80,0x101e070};
    constexpr unsigned char burstAmmoSignatures[2][40] = {{0x40,0x53,0x48,0x83,0xec,0x20,0x83,0xb9,0x3c,0x13,0x00,0x00,0x00,0x48,0x8b,0xd9,0x75,0x08,0x32,0xc0,0x48,0x83,0xc4,0x20,0x5b,0xc3,0x80,0xb9,0x70,0x1b,0x00,0x00,0x00,0x48,0x89,0x7c,0x24,0x30,0x74,0x10},{0x40,0x53,0x48,0x83,0xec,0x20,0x83,0xb9,0x2c,0x12,0x00,0x00,0x00,0x48,0x8b,0xd9,0x75,0x08,0x32,0xc0,0x48,0x83,0xc4,0x20,0x5b,0xc3,0x80,0xb9,0xe0,0x1a,0x00,0x00,0x00,0x48,0x89,0x7c,0x24,0x30,0x74,0x10}};
    const unsigned begin = dedicated ? 1u : 0u;
    if (!dedicated)
    {
        constexpr unsigned char builderSignature[] = {0x48,0x89,0x5C,0x24,0x08,0x57,0x48,0x83,0xEC,0x20,0x48,0x8B,0xDA,0x48,0x8B,0xF9};
        if (memcmp(image+clientModifierBuilderRva,builderSignature,sizeof(builderSignature))!=0) return false;
        for (size_t ret:clientModifierReturns)
            if (image[ret-5]!=0xE8 || ret+Read<int32_t>(image,ret-4)!=clientModifierBuilderRva) return false;
        originalClientModifiers=reinterpret_cast<BuildModifiers>(image+clientModifierBuilderRva);
        constexpr unsigned char zoomSignature[] = {0x48,0x89,0x5C,0x24,0x10,0x48,0x89,0x74,0x24,0x18,0x4C,0x89,0x74,0x24,0x20,0x55};
        if (memcmp(image+0xA57910,zoomSignature,sizeof(zoomSignature))!=0 ||
            image[0x8658DC]!=0xE8 || 0x8658E1+Read<int32_t>(image,0x8658DD)!=0xA57910) return false;
        originalClientZoomIn=reinterpret_cast<WeaponZoomNotification>(image+0xA57910);
    }
    for (unsigned i = begin; i < 2; ++i)
    {
        const auto& layout = layouts[i];
        if (memcmp(image + burstAmmoRvas[i], burstAmmoSignatures[i], 40) != 0 ||
            memcmp(image + layout.primaryRva, i ? serverPrimary : clientPrimary, 16) != 0 ||
            memcmp(image + layout.canZoomRva, canZoomSignatures[i], 16) != 0 ||
            memcmp(image + layout.dualPrimaryRva, dualSignatures[i], 16) != 0 ||
            memcmp(image + layout.selectorRva, selectorSignature, 16) != 0 ||
            memcmp(image + layout.reloadRva, reloadSignatures[i], 16) != 0 ||
            memcmp(image + layout.mapperRva, drawMapperSignatures[i], 16) != 0 ||
            memcmp(image + layout.oneHandedRva, oneHandedSignatures[i], 16) != 0 ||
            memcmp(image + nativeQueryRvas[i], nativeQuerySignatures[i], 16) != 0 ||
            memcmp(image + excludedCodeRvas[i], excludedSignatures[i], 16) != 0)
            return false;
        runtime[i].primary = reinterpret_cast<PrimaryAttack>(image + layout.primaryRva);
        runtime[i].burstAmmo = reinterpret_cast<OwnerQuery>(image + burstAmmoRvas[i]);
        runtime[i].reload = reinterpret_cast<ReloadWeapon>(image + layout.reloadRva);
        runtime[i].interval = reinterpret_cast<FireInterval>(image + layout.intervalRva);
        runtime[i].setClip = reinterpret_cast<SetClip>(image + layout.setClipRva);
        runtime[i].canZoom = reinterpret_cast<OwnerQuery>(image + layout.canZoomRva);
        runtime[i].dualPrimary = reinterpret_cast<OwnerQuery>(image + layout.dualPrimaryRva);
        runtime[i].selectSequence = reinterpret_cast<SelectSequence>(image + layout.selectorRva);
        runtime[i].mapActivity = reinterpret_cast<ActivityMapper>(image + layout.mapperRva);
        runtime[i].oneHanded = reinterpret_cast<OneHandedQuery>(image + layout.oneHandedRva);
    }
    if (DetourTransactionBegin() != NO_ERROR) return false;
    LONG error = DetourUpdateThread(GetCurrentThread());
    if (error==NO_ERROR && !dedicated)
        error=DetourAttach(reinterpret_cast<PVOID*>(&originalClientModifiers),reinterpret_cast<PVOID>(ClientBuildPairModifiers));
    if (error==NO_ERROR && !dedicated)
        error=DetourAttach(reinterpret_cast<PVOID*>(&originalClientZoomIn),reinterpret_cast<PVOID>(ClientPairZoomIn));
    for (unsigned i = begin; i < 2 && error == NO_ERROR; ++i)
    {
        error = DetourAttach(reinterpret_cast<PVOID*>(&runtime[i].primary),
            i ? reinterpret_cast<PVOID>(ServerPrimary) : reinterpret_cast<PVOID>(ClientPrimary));
        if (error == NO_ERROR)
            error = DetourAttach(reinterpret_cast<PVOID*>(&runtime[i].burstAmmo),
                i ? reinterpret_cast<PVOID>(ServerBurstAmmo) : reinterpret_cast<PVOID>(ClientBurstAmmo));
        if (error == NO_ERROR)
            error = DetourAttach(reinterpret_cast<PVOID*>(&runtime[i].canZoom),
                i ? reinterpret_cast<PVOID>(ServerCanZoom) : reinterpret_cast<PVOID>(ClientCanZoom));
        if (error == NO_ERROR)
            error = DetourAttach(reinterpret_cast<PVOID*>(&runtime[i].dualPrimary),
                i ? reinterpret_cast<PVOID>(ServerDualPrimary) : reinterpret_cast<PVOID>(ClientDualPrimary));
        if (error == NO_ERROR)
            error = DetourAttach(reinterpret_cast<PVOID*>(&runtime[i].selectSequence),
                i ? reinterpret_cast<PVOID>(ServerSelectPairSequence) : reinterpret_cast<PVOID>(ClientSelectPairSequence));
        if (error == NO_ERROR)
            error = DetourAttach(reinterpret_cast<PVOID*>(&runtime[i].reload),
                i ? reinterpret_cast<PVOID>(ServerReload) : reinterpret_cast<PVOID>(ClientReload));
        if (error == NO_ERROR)
            error = DetourAttach(reinterpret_cast<PVOID*>(&runtime[i].mapActivity),
                i ? reinterpret_cast<PVOID>(ServerMapPairDrawActivity) : reinterpret_cast<PVOID>(ClientMapPairDrawActivity));
        if (error == NO_ERROR)
            error = DetourAttach(reinterpret_cast<PVOID*>(&runtime[i].oneHanded),
                i ? reinterpret_cast<PVOID>(ServerOneHandedForPairDraw) : reinterpret_cast<PVOID>(ClientOneHandedForPairDraw));

    }
    if (error != NO_ERROR) { DetourTransactionAbort(); return false; }
    if (DetourTransactionCommit() != NO_ERROR) return false;
    attached = true;
    return true;
}

bool RemoveHooks()
{
    if (!attached) return true;
    if (DetourTransactionBegin() != NO_ERROR) return false;
    LONG error = DetourUpdateThread(GetCurrentThread());
    if (error==NO_ERROR && !dedicatedProcess)
        error=DetourDetach(reinterpret_cast<PVOID*>(&originalClientModifiers),reinterpret_cast<PVOID>(ClientBuildPairModifiers));
    if (error==NO_ERROR && !dedicatedProcess)
        error=DetourDetach(reinterpret_cast<PVOID*>(&originalClientZoomIn),reinterpret_cast<PVOID>(ClientPairZoomIn));
    for (unsigned i = dedicatedProcess ? 1u : 0u; i < 2 && error == NO_ERROR; ++i)
    {
        error = DetourDetach(reinterpret_cast<PVOID*>(&runtime[i].primary),
            i ? reinterpret_cast<PVOID>(ServerPrimary) : reinterpret_cast<PVOID>(ClientPrimary));
        if (error == NO_ERROR)
            error = DetourDetach(reinterpret_cast<PVOID*>(&runtime[i].burstAmmo),
                i ? reinterpret_cast<PVOID>(ServerBurstAmmo) : reinterpret_cast<PVOID>(ClientBurstAmmo));
        if (error == NO_ERROR)
            error = DetourDetach(reinterpret_cast<PVOID*>(&runtime[i].canZoom),
                i ? reinterpret_cast<PVOID>(ServerCanZoom) : reinterpret_cast<PVOID>(ClientCanZoom));
        if (error == NO_ERROR)
            error = DetourDetach(reinterpret_cast<PVOID*>(&runtime[i].dualPrimary),
                i ? reinterpret_cast<PVOID>(ServerDualPrimary) : reinterpret_cast<PVOID>(ClientDualPrimary));
        if (error == NO_ERROR)
            error = DetourDetach(reinterpret_cast<PVOID*>(&runtime[i].selectSequence),
                i ? reinterpret_cast<PVOID>(ServerSelectPairSequence) : reinterpret_cast<PVOID>(ClientSelectPairSequence));
        if (error == NO_ERROR)
            error = DetourDetach(reinterpret_cast<PVOID*>(&runtime[i].reload),
                i ? reinterpret_cast<PVOID>(ServerReload) : reinterpret_cast<PVOID>(ClientReload));
        if (error == NO_ERROR)
            error = DetourDetach(reinterpret_cast<PVOID*>(&runtime[i].mapActivity),
                i ? reinterpret_cast<PVOID>(ServerMapPairDrawActivity) : reinterpret_cast<PVOID>(ClientMapPairDrawActivity));
        if (error == NO_ERROR)
            error = DetourDetach(reinterpret_cast<PVOID*>(&runtime[i].oneHanded),
                i ? reinterpret_cast<PVOID>(ServerOneHandedForPairDraw) : reinterpret_cast<PVOID>(ClientOneHandedForPairDraw));

    }
    if (error != NO_ERROR) { DetourTransactionAbort(); return false; }
    if (DetourTransactionCommit() != NO_ERROR) return false;
    attached = false;
    return true;
}
}

extern "C" __declspec(dllexport) bool PluginInstance_OnLoad(const char*, const char* sdkModule)
{
    if (!sdkModule || attached) return false;
    hostRole = arenas::native_lifecycle::SdkRole(sdkModule);
    if (hostRole == arenas::native_lifecycle::Role::Unknown) return false;
    const HMODULE sdk = GetModuleHandleA(sdkModule);
    const auto factory = sdk ? reinterpret_cast<InstantiateInterfaceFn>(GetProcAddress(sdk, "GetFactorySystem")) : nullptr;
    auto* interfaces = factory ? static_cast<IFactorySystem*>(factory()) : nullptr;
    if (!interfaces || strcmp(interfaces->GetVersion(), interfaceName) != 0) return false;
    pluginSystem = static_cast<IPluginSystem*>(interfaces->GetFactory(INTERFACEVERSION_PLUGINSYSTEM));
    bridge = static_cast<CSquirrelVMBridge*>(interfaces->GetFactory(SQUIRRELVM_BRIDGE_INTERFACE_VERSION));
    if (!pluginSystem || !bridge || !KnownExecutable()) return false;
    image = reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    if (!arenas::ability::Bind(image)) Log("NoInterp backend unavailable (%s); capability stays zero.\n", arenas::ability::BindFailure());
    dedicatedProcess = hostRole == arenas::native_lifecycle::Role::Dedicated;
    // Explicit local verification opt-in; shipping servers never trace player
    // identities or shots by default.
    traceEnabled = wcsstr(GetCommandLineW(), L"-arenasweaponverify") != nullptr;
    if (!arenas::native_lifecycle::Start(hostRole, InstallHooks,
        [] { return arenas::overhead_redirect::Install([](const char* line) {
            if (traceEnabled) Log("%s", line);
        }); },
        [] {
            const bool removed = RemoveHooks();
            if (!removed) Log("Akimbo rollback refused; SDK must retain this module and retry cleanup.\n");
            return removed;
        })) return false;
    Callback(true, true);
    if (!dedicatedProcess) Callback(true, false);
    Log("Experimental backend loaded; no weapons are opted in automatically.\n");
    return true;
}

extern "C" __declspec(dllexport) bool PluginInstance_OnUnload()
{
    arenas::ability::Disable();
    // A live VM retains native function pointers. Letting the loader unmap this
    // DLL would strand those pointers. This candidate therefore needs a game
    // restart for replacement and refuses runtime unloading once registered.
    if (!arenas::native_lifecycle::Stop(hostRole, hasRegisteredVM.load(),
        arenas::overhead_redirect::Remove, RemoveHooks)) return false;
    if (pluginSystem)
    {
        Callback(false, true);
        if (!dedicatedProcess) Callback(false, false);
    }
    return true;
}
