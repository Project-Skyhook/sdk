//=============================================================================//
//
// Purpose: weapon data parsing
//
//=============================================================================//
#include "core/stdafx.h"
#include "weapon_parse.h"

static constexpr unsigned short WEAPON_SETTING_WEAPON_TYPE_FLAGS = 0x92;

//-----------------------------------------------------------------------------
// Purpose: takes the flags the engine doesn't know out of a flag string
// Input  : *flagString -
//			*engineFlags - receives the string without the SDK flags
//			bufLen -
// Output : value of the flags that were taken out
//-----------------------------------------------------------------------------
static int WeaponParse_ExtractSDKTypeFlags(const char* const flagString, char* const engineFlags, const size_t bufLen)
{
	static constexpr const char* DELIMITERS = " |";

	int flags = 0;
	size_t outLen = 0;

	engineFlags[0] = '\0';

	for (const char* it = flagString + strspn(flagString, DELIMITERS); *it; it += strspn(it, DELIMITERS))
	{
		const size_t nameLen = strcspn(it, DELIMITERS);

		if (nameLen == sizeof(WPT_SURVIVAL_NAME) - 1 && strncmp(it, WPT_SURVIVAL_NAME, nameLen) == 0)
			flags |= WPT_SURVIVAL;
		else if (outLen + nameLen + 2 <= bufLen)
		{
			if (outLen)
				engineFlags[outLen++] = '|';

			memcpy(&engineFlags[outLen], it, nameLen);
			outLen += nameLen;
			engineFlags[outLen] = '\0';
		}

		it += nameLen;
	}

	return flags;
}

template <typename Fn>
static int WeaponParse_GetFlagsFromString(const Fn original, const unsigned short settingIdx,
	const char* const flagString, const char* const weaponName, const char* const modName)
{
	if (settingIdx != WEAPON_SETTING_WEAPON_TYPE_FLAGS || !flagString || !strstr(flagString, WPT_SURVIVAL_NAME))
		return original(settingIdx, flagString, weaponName, modName);

	char engineFlags[512];
	const int sdkFlags = WeaponParse_ExtractSDKTypeFlags(flagString, engineFlags, sizeof(engineFlags));

	return sdkFlags | (engineFlags[0] ? original(settingIdx, engineFlags, weaponName, modName) : 0);
}

static int WeaponParse_GetFlagsFromString_Client(const unsigned short settingIdx, const char* const flagString, const char* const weaponName, const char* const modName)
{
	return WeaponParse_GetFlagsFromString(v_WeaponParse_GetFlagsFromString_Client, settingIdx, flagString, weaponName, modName);
}

static int WeaponParse_GetFlagsFromString_Server(const unsigned short settingIdx, const char* const flagString, const char* const weaponName, const char* const modName)
{
	return WeaponParse_GetFlagsFromString(v_WeaponParse_GetFlagsFromString_Server, settingIdx, flagString, weaponName, modName);
}

///////////////////////////////////////////////////////////////////////////////
void V_Weapon_Parse::Detour(const bool bAttach) const
{
	DetourSetup(&v_WeaponParse_GetFlagsFromString_Client, &WeaponParse_GetFlagsFromString_Client, bAttach);
	DetourSetup(&v_WeaponParse_GetFlagsFromString_Server, &WeaponParse_GetFlagsFromString_Server, bAttach);
}
