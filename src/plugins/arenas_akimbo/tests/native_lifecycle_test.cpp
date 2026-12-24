#include "native_lifecycle.h"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <array>
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr,"CHECK line %d: %s\n",__LINE__,#c); std::abort(); } } while(false)
using namespace arenas::native_lifecycle;

struct Fixture {
    bool attached{}, redirected{}, failAkimbo{}, failOverhead{}, failRollback{}, failDetachOverhead{};
    std::string events;
    bool StartAs(Role role) {
        return Start(role, [&](bool dedicated) { events += dedicated ? 'D' : 'A'; return attached = !failAkimbo; },
            [&] { events += 'O'; return redirected = !failOverhead; },
            [&] { events += 'R'; if(failRollback) return false; attached=false; return true; });
    }
    bool StopAs(Role role, bool vm=false) {
        return Stop(role,vm,[&] { events+='o'; if(failDetachOverhead) return false; redirected=false; return true; },
            [&] { events+='a'; if(failRollback) return false; attached=false; return true; });
    }
};

int main() {
    CHECK(SdkRole("gamesdk.dll")==Role::Client);
    CHECK(SdkRole("C:\\game\\GAMESDK.DLL")==Role::Client);
    CHECK(SdkRole("a/b/DEDICATED.dll")==Role::Dedicated);
    for(const char* p : std::array<const char*,7>{nullptr,"","gamesdk.dll.bak","other.dll","/dedicated.dll/","dedicated","prefixgamesdk.dll"})
        CHECK(SdkRole(p)==Role::Unknown);
    Fixture unknown; CHECK(!unknown.StartAs(Role::Unknown)); CHECK(unknown.events.empty());
    Fixture dedicated; CHECK(dedicated.StartAs(Role::Dedicated)); CHECK(dedicated.events=="D");
    CHECK(dedicated.StopAs(Role::Dedicated)); CHECK(dedicated.events=="Da");
    Fixture client; CHECK(client.StartAs(Role::Client)); CHECK(client.events=="AO");
    CHECK(client.attached&&client.redirected); CHECK(client.StopAs(Role::Client));
    CHECK(client.events=="AOoa"&&!client.attached&&!client.redirected);
    Fixture rejected; rejected.failAkimbo=true; CHECK(!rejected.StartAs(Role::Client)); CHECK(rejected.events=="A");
    Fixture rollback; rollback.failOverhead=true; CHECK(!rollback.StartAs(Role::Client));
    CHECK(rollback.events=="AOR"&&!rollback.attached&&!rollback.redirected);
    Fixture retained; retained.failOverhead=retained.failRollback=true; CHECK(!retained.StartAs(Role::Client));
    CHECK(retained.attached&&!retained.redirected); CHECK(!retained.StopAs(Role::Client));
    CHECK(retained.attached); retained.failRollback=false; CHECK(retained.StopAs(Role::Client)); CHECK(!retained.attached);
    Fixture refused; CHECK(refused.StartAs(Role::Client)); const auto before=refused.events;
    CHECK(!refused.StopAs(Role::Client,true)); CHECK(refused.events==before&&refused.attached&&refused.redirected);
    refused.failDetachOverhead=true; CHECK(!refused.StopAs(Role::Client)); CHECK(refused.events==before+"o");
    CHECK(refused.attached&&refused.redirected); refused.failDetachOverhead=false; CHECK(refused.StopAs(Role::Client));
    Fixture partial; CHECK(partial.StartAs(Role::Client)); partial.failRollback=true;
    CHECK(!partial.StopAs(Role::Client)); CHECK(partial.attached&&!partial.redirected);
    partial.failRollback=false; CHECK(partial.StopAs(Role::Client)); CHECK(!partial.attached&&!partial.redirected);
    std::puts("Exact SDK role guards, client/dedicated isolation, rollback, failed-detach retention and retry passed");
}
