#ifndef GAME_WEAPON_PARSE_H
#define GAME_WEAPON_PARSE_H

inline void (*WeaponParse_LoadServerData)(const bool parseScripts);
inline void (*WeaponParse_LoadClientData)(const bool parseScripts, const bool setupRumble);

// Weapon type flags added by the SDK. The engine has 8 of its own, bits 0 to 7.
#define WPT_SURVIVAL_NAME "WPT_SURVIVAL"
#define WPT_SURVIVAL (1 << 8)

// Parses the flags of "damage_flags" and "weapon_type_flags". The client and
// the server each have their own copy.
inline int (*v_WeaponParse_GetFlagsFromString_Client)(const unsigned short settingIdx, const char* const flagString, const char* const weaponName, const char* const modName);
inline int (*v_WeaponParse_GetFlagsFromString_Server)(const unsigned short settingIdx, const char* const flagString, const char* const weaponName, const char* const modName);

///////////////////////////////////////////////////////////////////////////////
class V_Weapon_Parse : public IDetour
{
	virtual void GetAdr(void) const
	{
		LogFunAdr("WeaponParse_LoadServerData", WeaponParse_LoadServerData);
		LogFunAdr("WeaponParse_LoadClientData", WeaponParse_LoadClientData);
		LogFunAdr("WeaponParse_GetFlagsFromString<client>", v_WeaponParse_GetFlagsFromString_Client);
		LogFunAdr("WeaponParse_GetFlagsFromString<server>", v_WeaponParse_GetFlagsFromString_Server);
	}
	virtual void GetFun(void) const
	{
		Module_FindPattern(g_GameDll, "40 57 41 54 48 81 EC").GetPtr(WeaponParse_LoadServerData);
		Module_FindPattern(g_GameDll, "48 8B C4 88 50 ?? 48 81 EC").GetPtr(WeaponParse_LoadClientData);

		// Both copies start with the same bytes, so find something unique in each and walk back to its start.
		Module_FindPattern(g_GameDll, "4D 85 C0 74 ?? 8B 15 ?? ?? ?? ?? 33 C9 85 D2 7E")
			.FindPatternSelf("48 89 5C 24 18 56 57 41 54 41 56 41 57", CMemory::Direction::UP).GetPtr(v_WeaponParse_GetFlagsFromString_Client);
		Module_FindPattern(g_GameDll, "80 3A 00 74 ?? 44 8B 05 ?? ?? ?? ?? 33 C9 45 85 C0 7E")
			.FindPatternSelf("48 89 5C 24 18 56 57 41 54 41 56 41 57", CMemory::Direction::UP).GetPtr(v_WeaponParse_GetFlagsFromString_Server);
	}
	virtual void GetVar(void) const { }
	virtual void GetCon(void) const { }
	virtual void Detour(const bool bAttach) const;
};
///////////////////////////////////////////////////////////////////////////////

#endif // GAME_WEAPON_PARSE_H
