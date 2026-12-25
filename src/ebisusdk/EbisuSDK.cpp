#include "core/stdafx.h"
#include "tier0/commandline.h"
#include "tier0/frametask.h"
#include "tier1/cvar.h"
#include "ebisusdk/EbisuSDK.h"
#include "steamsdk/steamplatform.h"
#include "networksystem/listmanager.h"
#include "engine/server/sv_main.h"

static void Steam_OverlayPosChanged_f(IConVar* var, const char* pOldValue, float flOldValue, ChangeUserData_t pUserData)
{
	const ConVar* const pCvar = g_pCVar ? g_pCVar->FindVar(var->GetName()) : nullptr;
	if (pCvar && SteamPlatform::IsInitialized())
	{
		SteamPlatform::SetOverlayNotificationPosition(pCvar->GetInt());
	}
}

static ConVar steam_overlay_pos("steam_overlay_pos", "1", FCVAR_RELEASE | FCVAR_ARCHIVE,
	"Steam overlay notification position (0=top-left, 1=top-right, 2=bottom-left, 3=bottom-right)",
	true, 0.f, true, 3.f, Steam_OverlayPosChanged_f);

ConVar steam_auth_identity("steam_auth_identity", "skyhook", FCVAR_RELEASE,
	"Service identity string passed to ISteamUser::GetAuthTicketForWebApi");

//-----------------------------------------------------------------------------
// Purpose: maps a Steam language name to an Apex locale name if supported
//-----------------------------------------------------------------------------
static std::string MapSteamLanguageToLocale(const std::string& steamLang)
{
	if (steamLang.empty())
		return {};

	const char* candidate = steamLang.c_str();
	if (V_stricmp(candidate, "brazilian") == 0)
		candidate = "portuguese";
	else if (V_stricmp(candidate, "latam") == 0)
		candidate = "spanish";

	return V_LocaleNameExists(candidate) ? std::string(candidate) : std::string();
}

//-----------------------------------------------------------------------------
// Purpose: updates the client's persona name in engine globals and name cvar
//-----------------------------------------------------------------------------
void SetClientPersonaName(const char* const pszName)
{
	char sanitized[ORIGIN_MAX_USERNAME_LENGTH];
	size_t outLen = 0;

	if (pszName && pszName[0])
	{
		const size_t maxBytes = sizeof(sanitized) - 1;
		for (size_t i = 0; pszName[i] != '\0' && outLen < maxBytes; )
		{
			const unsigned char c = static_cast<unsigned char>(pszName[i]);
			if (c < 0x20 || c == 0x7F)
			{
				++i;
				continue;
			}

			size_t seqLen = 1;
			if ((c & 0x80) == 0x00)      seqLen = 1;
			else if ((c & 0xE0) == 0xC0) seqLen = 2;
			else if ((c & 0xF0) == 0xE0) seqLen = 3;
			else if ((c & 0xF8) == 0xF0) seqLen = 4;
			else { ++i; continue; } // stray continuation or invalid lead byte

			bool validSeq = true;
			for (size_t k = 1; k < seqLen; ++k)
			{
				const unsigned char cont = static_cast<unsigned char>(pszName[i + k]);
				if (cont == '\0' || (cont & 0xC0) != 0x80)
				{
					validSeq = false;
					break;
				}
			}

			if (!validSeq)
			{
				++i;
				continue;
			}

			// Never slice a multi-byte UTF-8 sequence across the buffer limit.
			if (outLen + seqLen > maxBytes)
				break;

			memcpy(sanitized + outLen, pszName + i, seqLen);
			outLen += seqLen;
			i += seqLen;
		}
	}

	sanitized[outLen] = '\0';
	const char* pszSafeName = (outLen > 0) ? sanitized : "unnamed";

	if (g_originState)
	{
		V_strncpy(g_originState->userName, pszSafeName, sizeof(g_originState->userName));
		g_originState->userName[sizeof(g_originState->userName) - 1] = '\0';
	}

	if (g_pCVar)
	{
		if (ConVar* const pNameCvar = g_pCVar->FindVar("name"))
		{
			pNameCvar->SetValue(g_originState ? g_originState->userName : pszSafeName);
		}
	}
}

//-----------------------------------------------------------------------------
// Purpose: initialize the platform layer (Steam replaces Origin on client)
//-----------------------------------------------------------------------------
void HEbisuSDK_Init()
{
	const bool isDedicated = IsDedicated();

	// Engine code requires these flags to be populated even with -noorigin,
	// otherwise commands like "map" refuse to run because the inlined
	// IsOriginInitialized() check fails.
	g_originState->isInitialized = true;
	g_originState->hasProfile = true;
	g_originState->errorLevel = 0;

	Q_snprintf(g_originState->authCode, sizeof(g_originState->authCode), "%s", "INVALID_OAUTH_CODE");
	Q_snprintf(g_originState->token, sizeof(g_originState->token), "%s", "INVALID_NUCLEUS_TOKEN");

	if (isDedicated)
	{
		g_originState->userId = FAKE_BASE_NUCLEUD_ID;
		return;
	}

	if (!IsSteamDisabled())
	{
		SteamPlatform::Callbacks_t callbacks;
		callbacks.onPersonaNameChanged = [](const std::string& newName)
		{
			g_TaskQueue.Dispatch([newName]()
			{
				SetClientPersonaName(newName.c_str());
				Msg(eDLL_T::CLIENT, "Steam persona name updated: '%s'\n", g_originState->userName);
			}, 0);
		};
		callbacks.onTransportLog = [](const std::string& msg)
		{
			g_TaskQueue.Dispatch([msg]()
			{
				Msg(eDLL_T::ENGINE, "[SteamTransport] %s\n", msg.c_str());
			}, 0);
		};
		callbacks.onLobbyJoinRequested = [](const SteamPlatform::ServerListing_t& server)
		{
			g_ServerListManager.ConnectToSteamServer(server);
		};

		if (SteamPlatform::Init(callbacks))
		{
			const uint64_t steamId = SteamPlatform::GetSteamID();
			g_originState->userId = steamId ? steamId : FAKE_BASE_NUCLEUD_ID;

			if (platform_user_id)
			{
				char steamIdStr[32];
				V_snprintf(steamIdStr, sizeof(steamIdStr), "%llu", g_originState->userId);
				platform_user_id->SetValue(steamIdStr);
			}

			const std::string personaName = SteamPlatform::GetPersonaName();
			SetClientPersonaName(personaName.empty() ? "unnamed" : personaName.c_str());
			SteamPlatform::SetOverlayNotificationPosition(steam_overlay_pos.GetInt());

			Msg(eDLL_T::CLIENT, "Steam initialized: '%s' (%llu)\n", g_originState->userName, g_originState->userId);
			return;
		}

		Warning(eDLL_T::CLIENT, "SteamAPI_Init failed (is Steam running?) - falling back to offline mode\n");
		if (!CommandLine()->CheckParm("-offline"))
		{
			CommandLine()->AppendParm("-offline", "");
		}
	}

	// Offline / -nosteam fallback.
	g_originState->userId = FAKE_BASE_NUCLEUD_ID;

	if (platform_user_id)
	{
		platform_user_id->SetValue(FAKE_BASE_NUCLEUD_ID);
	}

	if (g_originState && !g_originState->userName[0])
	{
		SetClientPersonaName("unnamed");
	}
}

//-----------------------------------------------------------------------------
// Purpose: shut down the Steam platform layer cleanly
//-----------------------------------------------------------------------------
void HEbisuSDK_Shutdown()
{
	if (IsDedicated())
	{
		SteamPlatform::ShutdownGameServer();
	}
	else
	{
		SteamPlatform::Shutdown();
	}
}

//-----------------------------------------------------------------------------
// Purpose: runs the platform state machine every frame (pumps Steam callbacks)
//-----------------------------------------------------------------------------
void HEbisuSDK_RunFrame()
{
	if (!IsDedicated())
	{
		SteamPlatform::RunCallbacks();
	}
}

//-----------------------------------------------------------------------------
// Purpose: returns the currently set language
//-----------------------------------------------------------------------------
const char* HEbisuSDK_GetLanguage()
{
	static bool initialized = false;
	static char languageName[32];

	if (initialized)
	{
		return languageName;
	}

	const char* value = nullptr;
	std::string resolved;

	if (CommandLine()->CheckParm("-language", &value) && value && V_LocaleNameExists(value))
	{
		resolved = value;
	}
	else if (!IsDedicated() && SteamPlatform::IsInitialized())
	{
		resolved = MapSteamLanguageToLocale(SteamPlatform::GetGameLanguage());
	}

	if (resolved.empty())
	{
		resolved = g_LanguageNames[0];
	}

	V_strncpy(languageName, resolved.c_str(), sizeof(languageName));
	languageName[sizeof(languageName) - 1] = '\0';

	// Only lock in the cache once explicit -language is present or Steam has initialized
	// (or on dedicated/offline where Steam won't initialize later).
	if (value || IsDedicated() || IsSteamDisabled() || SteamPlatform::IsInitialized())
	{
		initialized = true;
	}

	return languageName;
}

//-----------------------------------------------------------------------------
// Purpose: checks if retail Origin/EbisuSDK is disabled (always true on Skyhook)
//-----------------------------------------------------------------------------
bool IsOriginDisabled()
{
	const static bool isDisabled = CommandLine()->CheckParm("-noorigin") != nullptr;
	return isDisabled;
}

//-----------------------------------------------------------------------------
// Purpose: checks if Steam integration is explicitly disabled on command line
//-----------------------------------------------------------------------------
bool IsSteamDisabled()
{
	return CommandLine()->CheckParm("-offline") != nullptr
		|| CommandLine()->CheckParm("-nosteam") != nullptr;
}

//-----------------------------------------------------------------------------
// Purpose: checks if the Steam client API is currently initialized
//-----------------------------------------------------------------------------
bool IsSteamInitialized()
{
	return !IsDedicated() && SteamPlatform::IsInitialized();
}

//-----------------------------------------------------------------------------
// Purpose: checks if the platform layer is initialized
//-----------------------------------------------------------------------------
bool IsOriginInitialized()
{
	if (IsDedicated())
	{
		return true;
	}
	else if (g_originState
		&& !g_originState->errorLevel
		&& g_originState->isInitialized
		&& g_originState->userId
		&& g_originState->hasProfile
		&& g_originState->authCode[0]
		&& g_originState->token[0])
	{
		return true;
	}

	return false;
}

//-----------------------------------------------------------------------------
// Purpose: validates if client's persona name meets Steam-friendly criteria
// Input  : *pszName -
// Output : true on success, false on failure
//-----------------------------------------------------------------------------
bool IsValidPersonaName(const char* const pszName, const int nMinLen, const int nMaxLen)
{
	if (!pszName)
		return false;

	const size_t len = strlen(pszName);

	if (len < static_cast<size_t>(nMinLen) ||
		len > static_cast<size_t>(nMaxLen))
	{
		return false;
	}

	// Allow printable ASCII and UTF-8 bytes (Steam display names); reject control characters.
	for (size_t i = 0; i < len; ++i)
	{
		const unsigned char c = static_cast<unsigned char>(pszName[i]);
		if (c < 0x20 || c == 0x7F)
			return false;
	}

	return true;
}

//-----------------------------------------------------------------------------
// Purpose: prints Steam platform status to the console
//-----------------------------------------------------------------------------
static void Steam_Status_f(const CCommand& args)
{
	Msg(eDLL_T::CLIENT, "=== Steam Platform Status ===\n");
	Msg(eDLL_T::CLIENT, "Compiled with Steamworks : %s\n", SteamPlatform::IsCompiledIn() ? "YES" : "NO");
	Msg(eDLL_T::CLIENT, "Initialized              : %s\n", IsSteamInitialized() ? "YES" : "NO");
	Msg(eDLL_T::CLIENT, "Offline / Disabled       : %s\n", IsSteamDisabled() ? "YES" : "NO");
	Msg(eDLL_T::CLIENT, "User ID                  : %llu\n", g_originState ? g_originState->userId : 0ULL);
	Msg(eDLL_T::CLIENT, "Persona Name             : %s\n", (g_originState && g_originState->userName[0]) ? g_originState->userName : "<empty>");
	Msg(eDLL_T::CLIENT, "Language                 : %s\n", HEbisuSDK_GetLanguage());

	if (IsSteamInitialized())
	{
		Msg(eDLL_T::CLIENT, "Overlay Enabled          : %s\n", SteamPlatform::IsOverlayEnabled() ? "YES" : "NO");
		Msg(eDLL_T::CLIENT, "Overlay Active           : %s\n", SteamPlatform::IsOverlayActive() ? "YES" : "NO");
	}
}
static ConCommand steam_status("steam_status", Steam_Status_f, "Displays current Steam platform status", FCVAR_RELEASE);

void VEbisuSDK::Detour(const bool bAttach) const
{
	DetourSetup(&EbisuSDK_RunFrame, &HEbisuSDK_RunFrame, bAttach);
	DetourSetup(&EbisuSDK_GetLanguage, &HEbisuSDK_GetLanguage, bAttach);
}
