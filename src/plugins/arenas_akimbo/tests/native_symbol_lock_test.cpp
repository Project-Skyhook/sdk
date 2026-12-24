#include "native_symbol_lock.h"
#include <Windows.h>
#include <cassert>
#include <thread>
using namespace arenas::akimbo;
int main()
{
    NativeActivitySymbolLock lock{};
    const auto owner=GetCurrentThreadId();
    assert(!TryNativeActivitySymbolLock(lock,0));
    assert(lock.state==0 && lock.writer==0);
    assert(TryNativeActivitySymbolLock(lock,owner));
    assert(lock.state==0x10000 && lock.writer==owner);
    assert(!TryNativeActivitySymbolLock(lock,owner)); // No recursive acquisition.
    assert(!ReleaseNativeActivitySymbolLock(lock,owner+1));
    assert(lock.state==0x10000 && lock.writer==owner);
    bool contended=false;
    std::thread other([&]{contended=!TryNativeActivitySymbolLock(lock,GetCurrentThreadId());});
    other.join();assert(contended && lock.state==0x10000 && lock.writer==owner);
    assert(ReleaseNativeActivitySymbolLock(lock,owner));
    assert(lock.state==0 && lock.writer==0);
    bool second=false;
    std::thread next([&]{auto id=GetCurrentThreadId();second=TryNativeActivitySymbolLock(lock,id);
        assert(second && lock.writer==id);assert(ReleaseNativeActivitySymbolLock(lock,id));});
    next.join();assert(second && lock.state==0 && lock.writer==0);
    for(long state:{1L,7L,0xFFFFL,0x10000L,0x10001L,0x20000L})
    {
        lock.state=state;lock.writer=state&0x10000?123UL:0UL;
        const auto before=lock.writer;
        assert(!TryNativeActivitySymbolLock(lock,owner));
        assert(lock.state==state && lock.writer==before); // Never erases reader/writer ownership.
    }
}
