#pragma once

namespace arenas::native_lifecycle {
enum class Role { Unknown, Client, Dedicated };

inline bool EqualBasename(const char* path, const char* expected)
{
    if (!path) return false;
    const char* basename = path;
    for (const char* p = path; *p; ++p)
        if (*p == '/' || *p == '\\') basename = p + 1;
    for (; *basename && *expected; ++basename, ++expected)
    {
        const char lower = *basename >= 'A' && *basename <= 'Z' ? *basename + ('a' - 'A') : *basename;
        if (lower != *expected) return false;
    }
    return !*basename && !*expected;
}

inline Role SdkRole(const char* module)
{
    if (EqualBasename(module, "gamesdk.dll")) return Role::Client;
    if (EqualBasename(module, "dedicated.dll")) return Role::Dedicated;
    return Role::Unknown;
}

// Callbacks must be published by the caller only after this returns true.
// Detours preserve their attached state on failure. If rollback fails, the
// caller returns false and OnUnload retries; the SDK retains refused cleanup.
template<class AkimboInstall, class OverheadInstall, class AkimboRemove>
bool Start(Role role, AkimboInstall akimbo, OverheadInstall overhead, AkimboRemove rollback)
{
    if (role == Role::Unknown || !akimbo(role == Role::Dedicated)) return false;
    if (role == Role::Client && !overhead())
    {
        rollback();
        return false;
    }
    return true;
}

template<class OverheadRemove, class AkimboRemove>
bool Stop(Role role, bool hasVM, OverheadRemove overhead, AkimboRemove akimbo)
{
    if (hasVM) return false; // Native VM closures require process lifetime.
    if (role == Role::Client && !overhead()) return false;
    return akimbo();
}
}
