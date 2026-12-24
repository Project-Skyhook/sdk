#pragma once
#include <cstddef>
#include <intrin.h>
namespace arenas::akimbo
{
// Exact process-owned S3 symbol lock: writer bit16 + reader count below,
// followed by the Win32 thread id. This is deliberately local to the pinned
// native symbol table. The SDK helper reverses cmpxchg arguments and returns
// old value as bool; it cannot acquire a free native lock.
struct alignas(8) NativeActivitySymbolLock
{
    volatile long state{};
    volatile unsigned long writer{};
};
static_assert(sizeof(long)==4 && sizeof(NativeActivitySymbolLock)==8 &&
    offsetof(NativeActivitySymbolLock,writer)==4, "Pinned S3 symbol lock ABI");
inline bool TryNativeActivitySymbolLock(NativeActivitySymbolLock& lock, unsigned long thread)
{
    if (!thread || (lock.state & 0x10000) ||
        _InterlockedCompareExchange(&lock.state,0x10000,0)!=0) return false;
    lock.writer=thread;
    return true;
}
inline bool ReleaseNativeActivitySymbolLock(NativeActivitySymbolLock& lock, unsigned long thread)
{
    if (!thread || lock.writer!=thread || lock.state!=0x10000) return false;
    // One aligned atomic release of both words, preserving the native format
    // and publishing all protected temporary-lookup writes before release.
    _InterlockedExchange64(reinterpret_cast<volatile __int64*>(&lock),0);
    return true;
}
}
