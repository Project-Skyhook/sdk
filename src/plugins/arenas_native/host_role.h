#pragma once
#include <cstring>

namespace arenas
{
struct HostRole
{
    bool client;
    bool server;

    static HostRole FromModule(const char* path)
    {
        if (!path) return {};
        const char* name = path;
        for (const char* p = path; *p; ++p)
            if (*p == '/' || *p == '\\') name = p + 1;

        if (!_stricmp(name, "gamesdk.dll")) return {true, true};
        if (!_stricmp(name, "client.dll")) return {true, false};
        if (!_stricmp(name, "dedicated.dll")) return {false, true};
        return {};
    }
};
}
