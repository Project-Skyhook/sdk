//=============================================================================//
//
// Purpose: 
//
// $NoKeywords: $
//
//=============================================================================//
// server.cpp: implementation of the CServer class.
//
/////////////////////////////////////////////////////////////////////////////////
#include "core/stdafx.h"
#include "common/protocol.h"
#include "common/proto_oob.h"
#include "common/proto_version.h"
#include "tier0/frametask.h"
#include <atomic>
#include <emmintrin.h>
#include <intrin.h>
#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>
#ifdef DEDICATED
#include "tier0/tslist.h"
#include "tier0/commandline.h"
#include <algorithm>
#include <vector>
#endif // DEDICATED
#include "tier1/cvar.h"
#include "tier1/strtools.h"
#include "engine/sys_dll2.h"
#include "engine/host.h"
#include "engine/server/sv_main.h"
#include "engine/server/server.h"
#include "engine/shared/entitlements.h"
#include "engine/shared/oob_types.h"
#include "networksystem/pylon.h"
#include "networksystem/bansystem.h"
#include "ebisusdk/EbisuSDK.h"
#include "public/edict.h"
#include "pluginsystem/pluginsystem.h"
#include "game/server/gameinterface.h"
#include "game/server/entitylist.h"
#include "game/server/baseentity.h"
#include "game/server/bots/bot_manager.h"

//---------------------------------------------------------------------------------
// Console variables
//---------------------------------------------------------------------------------
ConVar sv_showconnecting("sv_showconnecting", "1", FCVAR_RELEASE, "Logs information about the connecting client to the console");

ConVar sv_globalBanlist("sv_globalBanlist", "1", FCVAR_RELEASE, "Determines whether or not to use the global banned list.", false, 0.f, false, 0.f, "0 = Disable, 1 = Enable.");
ConVar sv_banlistRefreshRate("sv_banlistRefreshRate", "30.0", FCVAR_DEVELOPMENTONLY, "Banned list refresh rate (seconds).", true, 1.f, false, 0.f);
ConVar sv_tickrate("sv_tickrate", "20", FCVAR_RELEASE, "Server simulation tickrate in Hz (20-120). Applied on match launch or level change.", true, 20.f, true, 120.f);
ConVar sv_match_join_locked("sv_match_join_locked", "0", FCVAR_RELEASE, "Locks incoming remote client joins once a Survival/BR match has started.");

static ConVar sv_validatePersonaName("sv_validatePersonaName", "1", FCVAR_RELEASE, "Validate the client's textual persona name on connect.");
static ConVar sv_minPersonaNameLength("sv_minPersonaNameLength", "1", FCVAR_RELEASE, "The minimum length of the client's textual persona name.", true, 0.f, false, 0.f);
static ConVar sv_maxPersonaNameLength("sv_maxPersonaNameLength", "63", FCVAR_RELEASE, "The maximum length of the client's textual persona name.", true, 0.f, false, 0.f);

//---------------------------------------------------------------------------------
// Purpose: Gets the number of human players on the server
// Output : int
//---------------------------------------------------------------------------------
int CServer::GetNumHumanPlayers(void) const
{
	int nHumans = 0;
	for (int i = 0; i < m_nMaxClients; i++)
	{
		const CClient* const pClient = g_pServer->GetClient(i);

		if (pClient->IsHumanPlayer())
			nHumans++;
	}

	return nHumans;
}

//---------------------------------------------------------------------------------
// Purpose: Gets the number of fake clients on the server
// Output : int
//---------------------------------------------------------------------------------
int CServer::GetNumFakeClients(void) const
{
	int nBots = 0;
	for (int i = 0; i < m_nMaxClients; i++)
	{
		const CClient* const pClient = g_pServer->GetClient(i);

		if (pClient->IsConnected() && pClient->IsFakeClient())
			nBots++;
	}

	return nBots;
}

//---------------------------------------------------------------------------------
// Purpose: Gets the number of clients on the server
// Output : int
//---------------------------------------------------------------------------------
int CServer::GetNumClients(void) const
{
	int nClients = 0;
	for (int i = 0; i < m_nMaxClients; i++)
	{
		const CClient* const pClient = g_pServer->GetClient(i);

		if (pClient->IsConnected())
			nClients++;
	}

	return nClients;
}

CClient* CServer::GetClientByAdr(const netadr_t& netAdr)
{
	if (m_nMaxClients <= 0)
		return nullptr;

	for (int i = 0; i < m_nMaxClients; i++)
	{
		CClient* const cl = &m_Clients[i];

		if (cl->IsFakeClient())
			continue;

		if (!cl->IsConnected())
			continue;

		CNetChan* const chan = cl->GetNetChan();
		Assert(chan);

		const netadr_t& adr = chan->GetRemoteAddress();

		if (!netAdr.ComparePort(adr))
			continue;

		if (!netAdr.CompareAdr(adr))
			continue;

		return cl;
	}

	return nullptr;
}

//---------------------------------------------------------------------------------
// Purpose: Rejects connection request and sends back a message
// Input  : iSocket - 
//			*pNetAdr - 
//			*pFmt - 
//			... - 
//---------------------------------------------------------------------------------
void CServer::RejectConnection(const int iSocket, const netadr_t* const pNetAdr, const char* const pFmt, ...) const
{
	va_list		argptr;
	char	text[1024];

	va_start(argptr, pFmt);
	Q_vsnprintf(text, sizeof(text), pFmt, argptr);
	va_end(argptr);

	v_NET_OutOfBandPrintf(m_Socket, pNetAdr, "%c%s", S2C_CONNREJECT, text);
}

//---------------------------------------------------------------------------------
// Purpose: Initializes a CSVClient for a new net connection. This will only be called
//			once for a player each game, not once for each level change.
// Input  : *pServer - 
//			*pChallenge - 
// Output : pointer to client instance on success, nullptr on failure
//---------------------------------------------------------------------------------
CClient* CServer::ConnectClient(CServer* pServer, user_creds_s* pChallenge)
{
	if (pServer->m_State < server_state_t::ss_active)
		return nullptr;

	char* pszPersonaName = pChallenge->personaName;
	NucleusID_t nNucleusID = pChallenge->personaId;

	const bool bEnableLogging = sv_showconnecting.GetBool();
	const int nPort = int(ntohs(pChallenge->netAdr.GetPort()));

	char szAddresBuffer[128];
	const char* pszAddresBuffer = nullptr;

	if (bEnableLogging)
	{
		// Render the client address once.
		pChallenge->netAdr.ToString(szAddresBuffer, sizeof(szAddresBuffer), true);
		pszAddresBuffer = szAddresBuffer;

		Msg(eDLL_T::SERVER, "Processing connectionless challenge for '[%s]:%i' ('%llu')\n",
			pszAddresBuffer, nPort, nNucleusID);
	}

	bool bValidName = false;

	if (VALID_CHARSTAR(pszPersonaName) &&
		V_IsValidUTF8(pszPersonaName))
	{
		if (sv_validatePersonaName.GetBool() && 
			!IsValidPersonaName(pszPersonaName, sv_minPersonaNameLength.GetInt(), sv_maxPersonaNameLength.GetInt()))
		{
			bValidName = false;
		}
		else
		{
			bValidName = true;
		}
	}

	// Only proceed connection if the client's name is valid and UTF-8 encoded.
	if (!bValidName)
	{
		pServer->RejectConnection(pServer->m_Socket, &pChallenge->netAdr, "#Valve_Reject_Invalid_Name");

		if (bEnableLogging)
		{
			Warning(eDLL_T::SERVER, "Connection rejected for '[%s]:%i' ('%llu', name='%s' is invalid!)\n",
				pszAddresBuffer, nPort, nNucleusID, pszPersonaName ? pszPersonaName : "<null>");
		}

		return nullptr;
	}

	if (g_BanSystem.IsBanned(&pChallenge->netAdr, nNucleusID))
	{
		pServer->RejectConnection(pServer->m_Socket, &pChallenge->netAdr, "#Valve_Reject_Banned");

		if (bEnableLogging)
		{
			Warning(eDLL_T::SERVER, "Connection rejected for '[%s]:%i' ('%llu' is banned from this server!)\n",
				pszAddresBuffer, nPort, nNucleusID);
		}

		return nullptr;
	}

	if (sv_match_join_locked.GetBool() && !pChallenge->netAdr.IsLoopback())
	{
		pServer->RejectConnection(pServer->m_Socket, &pChallenge->netAdr, "Match already in progress");

		if (bEnableLogging)
		{
			Warning(eDLL_T::SERVER, "Connection rejected for '[%s]:%i' ('%llu', match already in progress!)\n",
				pszAddresBuffer ? pszAddresBuffer : "<unknown>", nPort, nNucleusID);
		}

		return nullptr;
	}

	// If server is full of autofilled bots, free a slot for this incoming human player.
	if (!pChallenge->netAdr.IsLoopback() && !pServer->GetClientByAdr(pChallenge->netAdr))
	{
		g_BotManager.KickOneBotForHuman();
	}

	CClient* const pClient = CServer__ConnectClient(pServer, pChallenge);

	for (auto& callback : !PluginSystem()->GetConnectClientCallbacks())
	{
		if (!callback.Function()(pServer, pClient, pChallenge))
		{
			pClient->Disconnect(REP_MARK_BAD, "#Valve_Reject_Banned");
			return nullptr;
		}
	}

	if (pClient && sv_globalBanlist.GetBool())
	{
		if (!pClient->GetNetChan()->GetRemoteAddress().IsLoopback())
		{
			if (!pszAddresBuffer)
			{
				pChallenge->netAdr.ToString(szAddresBuffer, sizeof(szAddresBuffer), true);
				pszAddresBuffer = szAddresBuffer;
			}

			const string addressBufferCopy(pszAddresBuffer);
			const string personaNameCopy(pszPersonaName);

			std::thread th(SV_CheckForBanAndDisconnect, pClient, addressBufferCopy, nNucleusID, personaNameCopy, nPort);
			th.detach();
		}
	}

	return pClient;
}

//---------------------------------------------------------------------------------
// Purpose: Sends netmessage to all active clients
// Input  : *msg       -
//          onlyActive - 
//          reliable   - 
//---------------------------------------------------------------------------------
void CServer::BroadcastMessage(CNetMessage* const msg, const bool onlyActive, const bool reliable)
{
	CServer__BroadcastMessage(this, msg, onlyActive, reliable);
}

//---------------------------------------------------------------------------------
// Purpose: Runs the server frame
// Input  : *pServer - 
//---------------------------------------------------------------------------------
static int s_nEdictWarnNextThreshold = 13500;
static ULONGLONG s_uLastEdictCheckMs = 0;

static ConVar sv_opt_fix_sound_edict_leak("sv_opt_fix_sound_edict_leak", "1", FCVAR_RELEASE,
	"Fix permanent important_on_ent_sound edict leaks from missing digest aliases (dur=-1), zero-duration foley (dur=0), bot-only recipients, and dead parents.");

static FORCEINLINE bool SoundDigest_ContainsHash(uint64_t hash)
{
	if (!g_pSoundDigestBase)
		return true; // Fail-safe: assume present if table pointer was not resolved

	const uint8_t* const base = g_pSoundDigestBase;
	const uint32_t* const buckets = reinterpret_cast<const uint32_t*>(base + 0x24A310);
	uint32_t idx = buckets[static_cast<uint32_t>(hash) & 0x1FFFu];

	for (int guard = 0; guard < 64; ++guard)
	{
		const uint8_t* const entry = base + 0x410 + static_cast<size_t>(idx) * 24u;
		if (*reinterpret_cast<const uint64_t*>(entry) == hash)
			return true;
		idx = *reinterpret_cast<const uint32_t*>(entry + 8);
		if (idx == 0)
			return false;
	}
	return false;
}

static bool RecipientFilter_HasHumanRecipient(void* pRecipientFilter)
{
	if (!g_pServer)
		return true;
	if (g_pServer->GetNumHumanPlayers() == 0)
		return false;
	if (!pRecipientFilter)
		return false;

	void** const vtbl = *reinterpret_cast<void***>(pRecipientFilter);
	if (!vtbl)
		return true;

	using GetCountFn = int(*)(void*);
	using GetIdxFn = int(*)(void*, int);
	const int count = reinterpret_cast<GetCountFn>(vtbl[4])(pRecipientFilter);
	if (count <= 0)
		return false;

	const int maxClients = g_pServer->GetMaxClients();
	for (int i = 0; i < count; ++i)
	{
		const int entIdx = reinterpret_cast<GetIdxFn>(vtbl[5])(pRecipientFilter, i);
		const int slot = entIdx - 1;
		if (slot < 0 || slot >= maxClients || slot >= MAX_PLAYERS)
			continue;
		const CClient* const cl = g_pServer->GetClient(slot);
		if (cl && cl->IsConnected() && !cl->IsFakeClient())
			return true;
	}
	return false;
}

static uint64_t Hk_SV_EmitImportantSound(
	uint64_t soundNameHash,
	void* pTargetEnt,
	float seekTime,
	float duration,
	void* pRecipientFilter)
{
	if (sv_opt_fix_sound_edict_leak.GetBool())
	{
		// 1. Bots have no audio output: skip spawning important_on_ent_sound edicts (and useless
		//    temp-event network broadcasts) when 0 human players are in the recipient filter.
		if (!RecipientFilter_HasHumanRecipient(pRecipientFilter))
			return 0;

		// 2. Missing sound aliases return duration=-1.0f from the digest lookup, which the engine
		//    mistakes for an infinite looping sound (m_lifetime = -1 + 1 = 0 -> never expires!).
		//    Zero-duration foley entries (e.g. footsteps/jumps) also fall out of the (0, 5) fast path
		//    and unnecessarily allocate networked edicts. Route both through the engine's zero-edict
		//    temporary sound event path (duration = 1.0f) so real client audio still plays 1:1.
		if (duration == 0.0f)
		{
			duration = 1.0f;
		}
		else if (duration < 0.0f && !SoundDigest_ContainsHash(soundNameHash))
		{
			duration = 1.0f;
		}
	}

	return v_SV_EmitImportantSound(soundNameHash, pTargetEnt, seekTime, duration, pRecipientFilter);
}

static void Server_DumpEdictHistogram(const char* reason)
{
	if (!g_serverEntityList)
		return;

	std::unordered_map<std::string, int> counts;
	std::unordered_map<std::string, int> sndBreakdown;
	int totalNet = 0;
	int highestNet = 0;
	int sndCount = 0;
	int sndInfinite = 0;
	int sndDeadParent = 0;
	for (int i = 0; i < MAX_EDICTS; ++i)
	{
		const CEntInfo* info = g_serverEntityList->GetEntInfoPtrByIndex(i);
		if (!info || !info->m_pEntity)
			continue;
		++totalNet;
		highestNet = i;

		const char* cls = info->m_iClassName.ToCStr();
		if (!cls || !cls[0])
			cls = "<no_class>";
		const CBaseEntity* ent = reinterpret_cast<const CBaseEntity*>(info->m_pEntity);
		const char* sname = ent->GetScriptName();
		std::string key = cls;
		if (sname && sname[0])
		{
			key += " (";
			key += sname;
			key += ")";
		}
		counts[key]++;

		if (V_strcmp(cls, "important_on_ent_sound") == 0)
		{
			++sndCount;
			const uint8_t* raw = reinterpret_cast<const uint8_t*>(info->m_pEntity);
			const uint32_t soundId = *reinterpret_cast<const uint32_t*>(raw + 0xB10);
			const uint32_t hAttach = *reinterpret_cast<const uint32_t*>(raw + 0xB14);
			const float lifetime = *reinterpret_cast<const float*>(raw + 0xB1C);
			if (lifetime <= 0.0f)
				++sndInfinite;
			const char* attachCls = "<null>";
			if (hAttach != 0xFFFFFFFFu)
			{
				const uint16_t aIdx = static_cast<uint16_t>(hAttach & 0xFFFFu);
				const CEntInfo* aInfo = (aIdx < MAX_EDICTS) ? g_serverEntityList->GetEntInfoPtrByIndex(aIdx) : nullptr;
				if (aInfo && aInfo->m_pEntity && aInfo->m_SerialNumber == static_cast<int>(hAttach >> 16))
				{
					attachCls = aInfo->m_iClassName.ToCStr();
					if (!attachCls || !attachCls[0])
						attachCls = "<no_class>";
				}
				else
				{
					++sndDeadParent;
					attachCls = "<DEAD>";
				}
			}
			char sbuf[128];
			V_snprintf(sbuf, sizeof(sbuf), "sndId=%u life=%.1f on=%s", soundId, lifetime, attachCls);
			sndBreakdown[sbuf]++;
		}
	}

	std::vector<std::pair<int, std::string>> sorted;
	sorted.reserve(counts.size());
	for (const auto& kv : counts)
		sorted.emplace_back(kv.second, kv.first);
	std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first > b.first; });

	Warning(eDLL_T::SERVER, "[EdictAudit:%s] Active networkable edicts: %d / %d (highest=%d, uniqueTypes=%zu)\n",
		reason ? reason : "manual", totalNet, MAX_EDICTS, highestNet, sorted.size());
	const size_t topN = (std::min<size_t>)(sorted.size(), 20);
	for (size_t i = 0; i < topN; ++i)
	{
		Warning(eDLL_T::SERVER, "  #%02zu: %5d  %s\n", i + 1, sorted[i].first, sorted[i].second.c_str());
	}

	if (sndCount >= 20)
	{
		Warning(eDLL_T::SERVER, "[SoundAudit] live=%d infinite(life<=0)=%d deadParent=%d\n",
			sndCount, sndInfinite, sndDeadParent);
		std::vector<std::pair<int, std::string>> sSorted;
		for (const auto& kv : sndBreakdown)
			sSorted.emplace_back(kv.second, kv.first);
		std::sort(sSorted.begin(), sSorted.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
		const size_t topS = (std::min<size_t>)(sSorted.size(), 10);
		for (size_t i = 0; i < topS; ++i)
			Warning(eDLL_T::SERVER, "  [SndLive #%02zu] %5d  %s\n", i + 1, sSorted[i].first, sSorted[i].second.c_str());
	}
}

static void CC_DumpEdicts_f(const CCommand& args)
{
	Server_DumpEdictHistogram("cmd");
}
static ConCommand sv_dump_edicts("sv_dump_edicts", CC_DumpEdicts_f, "Dump active server edict count histogram by classname/scriptname.", FCVAR_RELEASE);

static void Server_CheckEdictPressure()
{
	if (!g_serverEntityList)
		return;
	const ULONGLONG nowMs = GetTickCount64();
	if ((nowMs - s_uLastEdictCheckMs) < 2000)
		return;
	s_uLastEdictCheckMs = nowMs;

	int totalNet = 0;
	const bool pruneOrphanSounds = sv_opt_fix_sound_edict_leak.GetBool() && (v_UTIL_Remove != nullptr);
	for (int i = 0; i < MAX_EDICTS; ++i)
	{
		const CEntInfo* info = g_serverEntityList->GetEntInfoPtrByIndex(i);
		if (!info || !info->m_pEntity)
			continue;
		++totalNet;

		if (pruneOrphanSounds)
		{
			const char* cls = info->m_iClassName.ToCStr();
			if (cls && V_strcmp(cls, "important_on_ent_sound") == 0)
			{
				uint8_t* const raw = reinterpret_cast<uint8_t*>(info->m_pEntity);
				const uint32_t hAttach = *reinterpret_cast<const uint32_t*>(raw + 0xB14);
				if (hAttach != 0xFFFFFFFFu)
				{
					const uint16_t aIdx = static_cast<uint16_t>(hAttach & 0xFFFFu);
					const CEntInfo* aInfo = (aIdx < MAX_EDICTS) ? g_serverEntityList->GetEntInfoPtrByIndex(aIdx) : nullptr;
					if (!aInfo || !aInfo->m_pEntity || aInfo->m_SerialNumber != static_cast<int>(hAttach >> 16))
					{
						v_UTIL_Remove(raw + 0x40);
					}
				}
			}
		}
	}
	if (totalNet >= s_nEdictWarnNextThreshold)
	{
		Server_DumpEdictHistogram("high_water");
		s_nEdictWarnNextThreshold = totalNet + 1000;
	}
}

void CServer::RunFrame(CServer* pServer)
{
	CServer__RunFrame(pServer);
	g_BotManager.OnServerFrame();
	if (pServer && pServer->IsActive())
		Server_CheckEdictPressure();

	for (auto& callback : !PluginSystem()->GetServerFrameCallbacks())
		callback.Function()(pServer);
}

bool CServer::SpawnServer(CServer* pServer, const char* pszMapName, const char* pszMapGroupName)
{
	s_nEdictWarnNextThreshold = 13500;
	s_uLastEdictCheckMs = 0;
	// Apply configured server tickrate before the engine queries CServerGameDLL::GetTickInterval().
	// Keep mp_lobby at 20 Hz so the main menu background never burns high-tick CPU.
	const bool isLobby = (!pszMapName || !pszMapName[0] || V_stricmp(pszMapName, "mp_lobby") == 0);
	const int targetTickRate = isLobby ? 20 : clamp(sv_tickrate.GetInt(), 20, 120);
	const float tickInterval = 1.0f / static_cast<float>(targetTickRate);

	if (base_tickinterval_mp)
		base_tickinterval_mp->SetValue(tickInterval);

	// Keep sv_updaterate_mp, sv_minupdaterate, and sv_maxupdaterate locked to targetTickRate
	// on live maps so CClient::UpdateUserSettings always resolves snapshotIntervalTicks == 1
	// (preventing both sub-tickrate clamping and divide-by-zero when rate > 2*tickRate).
	if (sv_updaterate_mp)
		sv_updaterate_mp->SetValue(targetTickRate);
	if (sv_minupdaterate)
		sv_minupdaterate->SetValue(isLobby ? 1 : targetTickRate);
	if (sv_maxupdaterate)
		sv_maxupdaterate->SetValue(isLobby ? 120 : targetTickRate);

	// Scale usercmd burst/queue ceilings with tickrate so brief client FPS hitches don't stall movement.
	if (sv_maxUserCmdsPerPlayerPerFrame)
		sv_maxUserCmdsPerPlayerPerFrame->SetValue((std::max)(10, targetTickRate / 4));
	if (sv_usercmd_max_queued)
		sv_usercmd_max_queued->SetValue((std::max)(40, targetTickRate));

	// Scale DataBlock snapshot transfer rates, splitpacket throughput, and channel bandwidth
	// with server tickrate. Stock rates (128 KB/s fast, 64 KB/s slow) take 1.3-2.4s to deliver
	// a ~150 KB BR full snapshot, which exceeds sv_max_snapshots_multiplayer (160 ticks = 1.33s)
	// at 120 Hz and traps clients in an infinite FULL SNAPSHOT / OUT OF SNAPSHOTS loop.
	const int minDataBlockFast = (targetTickRate >= 100) ? 786432 : (targetTickRate >= 50 ? 524288 : 262144);
	const int minDataBlockSlow = (targetTickRate >= 100) ? 393216 : (targetTickRate >= 50 ? 262144 : 131072);
	if (net_datablock_fastRate && net_datablock_fastRate->GetInt() < minDataBlockFast)
		net_datablock_fastRate->SetValue(minDataBlockFast);
	if (net_datablock_slowRate && net_datablock_slowRate->GetInt() < minDataBlockSlow)
		net_datablock_slowRate->SetValue(minDataBlockSlow);

	if (net_chokeloop && !isLobby)
		net_chokeloop->SetValue(0);

	const int minSplitRate = (targetTickRate >= 100) ? 8 : (targetTickRate >= 50 ? 6 : 3);
	if (net_splitrate && net_splitrate->GetInt() < minSplitRate)
		net_splitrate->SetValue(minSplitRate);

	const int minChanRate = (targetTickRate >= 100) ? 1048576 : (targetTickRate >= 50 ? 524288 : 0);
	if (minChanRate > 0 && rate_cvar && rate_cvar->GetInt() < minChanRate)
		rate_cvar->SetValue(minChanRate);

#ifndef DEDICATED
	if (cl_updaterate_mp)
		cl_updaterate_mp->SetValue(targetTickRate);
	if (cl_cmdrate)
		cl_cmdrate->SetValue((std::max)(60, targetTickRate));
#endif // !DEDICATED

	if (!isLobby)
	{
		Msg(eDLL_T::SERVER, "SpawnServer '%s': configured tickrate %d Hz (interval %.6fs)\n",
			pszMapName, targetTickRate, tickInterval);
	}

#ifdef DEDICATED
	{
		static bool s_bStressBotsChecked = false;
		if (!s_bStressBotsChecked)
		{
			s_bStressBotsChecked = true;
			extern ConVar sv_opt_disable_stressbots_default;
			if (sv_opt_disable_stressbots_default.GetBool() && !CommandLine()->CheckParm("+sv_stressbots"))
			{
				if (ConVar* pStressBots = g_pCVar ? g_pCVar->FindVar("sv_stressbots") : nullptr)
				{
					if (pStressBots->GetInt() != 0)
					{
						pStressBots->SetValue(0);
						Msg(eDLL_T::SERVER, "Dedicated optimization: reset default sv_stressbots=1 -> 0 (pass +sv_stressbots 1 to enable bot snapshot stress testing)\n");
					}
				}
			}
		}
	}
#endif // DEDICATED

	const bool ok = CServer__SpawnServer(pServer, pszMapName, pszMapGroupName);
	if (ok)
		g_BotManager.OnLevelInit();
	return ok;
}

// todo(kawe): use V_StrToNum_Fast here?
static NucleusID_t Server_ParseNucleusID(const char* const value)
{
	Assert(value);

	if (!value)
		return 0;

	NucleusID_t result = 0;

	// Hex value
	if (value[0] == '0' &&	(value[1] == 'x' || value[1] == 'X'))
	{
		const char* current = value + 2;

		for (;; ++current)
		{
			const unsigned char c =	static_cast<unsigned char>(*current);

			if (c >= '0' && c <= '9')
			{
				result = (result * 16) + (c - '0');
			}
			else if (c >= 'a' && c <= 'f')
			{
				result = (result * 16) + (c - 'a' + 10);
			}
			else if (c >= 'A' && c <= 'F')
			{
				result = (result * 16) + (c - 'A' + 10);
			}
			else
			{
				break;
			}
		}

		return result;
	}

	if (value[0] == '\'')
	{
		// Return byte value directly.
		return static_cast<unsigned char>(value[1]);
	}

	// Dec value
	for (const char* current = value; *current >= '0' && *current <= '9'; ++current)
	{
		result = (result * 10) + (*current - '0');
	}

	return result;
}

// security_audit(kawe): helpers here since we now check far more often
// for truncation and desync.

static void Server_RejectTruncConnectPacket(CServer* const sv, const netadr_t& adr)
{
	sv->RejectConnection(sv->GetSocket(), &adr, "Truncated packet in C2S_CONNECT message\n");
}

static void Server_RejectDesyncConnectPacket(CServer* const sv, const netadr_t& adr)
{
	sv->RejectConnection(sv->GetSocket(), &adr, "C2S_CONNECT desync\n");
}

//-----------------------------------------------------------------------------
// Purpose: processes a C2S_CONNECT connectionless packet
//-----------------------------------------------------------------------------
bool CServer::ProcessConnect(const netadr_t& from, bf_read& msg)
{
	Assert(g_hostEntitlements);

	//-------------------------------------------------------------------------
	// Connection protocol.
	//-------------------------------------------------------------------------
	const int clientProtVer = msg.ReadLong();

	if (msg.IsOverflowed())
	{
		Server_RejectTruncConnectPacket(this, from);
		return false;
	}

	if (clientProtVer != PROTOCOL_VERSION)
	{
		RejectConnection(m_Socket, &from, "Client has network protocol %i, server has network protocol %i\n",
			clientProtVer, PROTOCOL_VERSION);

		return false;
	}

	if (!m_nMaxPlayers)
	{
		RejectConnection(m_Socket, &from, "Server is not running\n");
		return false;
	}

	const i32 protocolVersion = msg.ReadLong();
	const i32 challenge = msg.ReadLong();
	const u32 reservation = msg.ReadULong();

	const HardwareType_e platform = static_cast<HardwareType_e>(msg.ReadByte());

	if (msg.IsOverflowed())
	{
		Server_RejectTruncConnectPacket(this, from);
		return false;
	}

	if (platform >= HardwareType_e::PLAT_UNSPECIFIED)
	{
		RejectConnection(m_Socket, &from, "Invalid platform.\n");
		return false;
	}

	//-------------------------------------------------------------------------
	// Client identity and server filter.
	//-------------------------------------------------------------------------
	const NucleusID_t personaId = static_cast<NucleusID_t>(msg.ReadULongLong());

	if (msg.IsOverflowed())
	{
		Server_RejectTruncConnectPacket(this, from);
		return false;
	}

	if (!personaId)
	{
		RejectConnection(m_Socket, &from, "Null client user ID.\n");
		return false;
	}

	char personaName[256];

	if (!msg.ReadString(personaName, sizeof(personaName), false))
	{
		Server_RejectTruncConnectPacket(this, from);
		return false;
	}

	char serverFilter[256];

	if (!msg.ReadString(serverFilter, sizeof(serverFilter), false))
	{
		Server_RejectTruncConnectPacket(this, from);
		return false;
	}

	//-------------------------------------------------------------------------
	// Playlist / persistence information.
	//-------------------------------------------------------------------------
	const u64 playlistCRC = msg.ReadULongLong();
	const u64 persistenceVersion = msg.ReadULongLong();
	const u32 persistenceCRC = msg.ReadULong();

	if (msg.IsOverflowed())
	{
		Server_RejectTruncConnectPacket(this, from);
		return false;
	}

	//-------------------------------------------------------------------------
	// Entitlement state.
	//-------------------------------------------------------------------------
	const u64 entitlementsCRC = static_cast<u64>(msg.ReadLongLong());

	if (msg.IsOverflowed())
	{
		Server_RejectTruncConnectPacket(this, from);
		return false;
	}

	if (entitlementsCRC != g_hostEntitlements->dataCRC)
	{
		Server_RejectDesyncConnectPacket(this, from);
		return false;
	}

	u64 entitlements = 0;
	msg.ReadBits(&entitlements, 64);

	const int expectedBalanceCount = g_hostEntitlements->balances.Count();

	Assert(expectedBalanceCount >= 0);
	Assert(expectedBalanceCount <= UINT8_MAX);

	if (expectedBalanceCount < 0 ||
		expectedBalanceCount > UINT8_MAX)
	{
		Server_RejectDesyncConnectPacket(this, from);
		return false;
	}

	const unsigned int clientBalanceCount = msg.ReadUBitLong(8);

	if (msg.IsOverflowed())
	{
		Server_RejectTruncConnectPacket(this, from);
		return false;
	}

	if (clientBalanceCount != static_cast<unsigned int>(expectedBalanceCount))
	{
		Server_RejectDesyncConnectPacket(this, from);
		return false;
	}

	CUtlVector<u16> balances;
	balances.SetCount(expectedBalanceCount);

	for (int i = 0; i < expectedBalanceCount; ++i)
	{
		balances[i] = msg.ReadWord();
	}

	if (msg.IsOverflowed())
	{
		Server_RejectTruncConnectPacket(this, from);
		return false;
	}

	//-------------------------------------------------------------------------
	// Miscellaneous connection flags.
	//-------------------------------------------------------------------------
	const bool requestedSpectator = msg.ReadOneBit() != 0;
	const bool lowViolence = msg.ReadOneBit() != 0;
	const bool trial = msg.ReadOneBit() != 0;
	const bool forceEAAccess = msg.ReadOneBit() != 0;
	const bool hasOriginToken = msg.ReadOneBit() != 0;

	if (msg.IsOverflowed())
	{
		Server_RejectTruncConnectPacket(this, from);
		return false;
	}

	//-------------------------------------------------------------------------
	// note(kawe): the original consumes the Origin token here, but does not
	// use it. Should we just drop it here since we send auth token and sig?
	//-------------------------------------------------------------------------
	char originToken[1024] = {};

	if (hasOriginToken)
	{
		if (!msg.ReadString(originToken, sizeof(originToken), false))
		{
			Server_RejectTruncConnectPacket(this, from);
			return false;
		}
	}

	//-------------------------------------------------------------------------
	// Read/write synchronization marker.
	//-------------------------------------------------------------------------
	const u32 sentinel = msg.ReadULong();

	if (msg.IsOverflowed() || sentinel != CONNECTIONLESS_SENTINEL)
	{
		RejectConnection(m_Socket, &from, "Read/write desync in C2S_CONNECT message\n");
		return false;
	}

	//-------------------------------------------------------------------------
	// Client userinfo ConVars.
	//-------------------------------------------------------------------------

	// note(kawe): this can be at most 255. If you ever increase it, you need
	// to check for sizes before EnsureCapacity() !!!
	const u8 userInfoCount = msg.ReadByte();
	// I will come after you if you don't.

	if (msg.IsOverflowed())
	{
		Server_RejectTruncConnectPacket(this, from);
		return false;
	}

	NET_SetConVar::Vec_t userInfo;
	userInfo.EnsureCapacity(userInfoCount);

	for (unsigned int i = 0; i < userInfoCount; ++i)
	{
		NET_SetConVar::Cvar_s entry = {};
		const unsigned int nameIndex = msg.ReadUBitLong(6);

		if (msg.IsOverflowed())
		{
			Server_RejectTruncConnectPacket(this, from);
			return false;
		}

		if (nameIndex)
		{
			// security_audit(kawe): the original indexed the fixed userinfo
			// name table without validating the networked index.
			if (nameIndex >= V_ARRAYSIZE(g_userInfoConVarNames))
			{
				Server_RejectDesyncConnectPacket(this, from);
				return false;
			}

			strncpy(entry.name, g_userInfoConVarNames[nameIndex], sizeof(entry.name));
			entry.name[sizeof(entry.name) - 1] = '\0';
		}
		else
		{
			if (!msg.ReadString(entry.name, sizeof(entry.name), false))
			{
				Server_RejectTruncConnectPacket(this, from);
				return false;
			}
		}

		if (!msg.ReadString(entry.value, sizeof(entry.value), false))
		{
			Server_RejectTruncConnectPacket(this, from);
			return false;
		}

		userInfo.AddToTail(entry);
	}

	if (msg.IsOverflowed())
	{
		Server_RejectTruncConnectPacket(this, from);
		return false;
	}

	//-------------------------------------------------------------------------
	// Origin token connections require the generic userinfo block to contain
	// nucleus_id and nucleus_pid values matching the token-side identity.
	//
	// In this protocol revision the recovered expected values are both zero.
	//-------------------------------------------------------------------------
	if (hasOriginToken)
	{
		bool foundNucleusId = false;
		bool foundNucleusPid = false;
		bool invalidNucleusCvars = false;

		for (int i = 0; i < userInfo.Count(); ++i)
		{
			NET_SetConVar::Cvar_s& entry = userInfo[i];

			if (!foundNucleusId && V_strcmp(entry.name, "nucleus_id") == 0)
			{
				foundNucleusId = true;

				if (Server_ParseNucleusID(entry.value) != 0)
				{
					invalidNucleusCvars = true;
					break;
				}
			}
			else if (!foundNucleusPid && V_strcmp(entry.name, "nucleus_pid") == 0)
			{
				foundNucleusPid = true;

				if (Server_ParseNucleusID(entry.value) != 0)
				{
					invalidNucleusCvars = true;
					break;
				}
			}
		}

		if (invalidNucleusCvars || !foundNucleusId || !foundNucleusPid)
		{
			//SendStats("originToken.connectReject.invalidNucleusCvars:1|c\n");
			RejectConnection(m_Socket, &from, "Origin token: invalid_nucleus_cvars\n");

			return false;
		}

		// security_audit(kawe): the original uses an uninitialized balance vector
		// for the Origin token SVC_DLCNotifyOwnership path, so zero it out here.
		entitlements = 0;

		if (balances.Count() > 0)
		{
			memset(balances.Base(),	0, balances.Count() * sizeof(u16));
		}
	}

	if (msg.IsOverflowed())
	{
		Server_RejectTruncConnectPacket(this, from);
		return false;
	}

	//-------------------------------------------------------------------------
	// Construct the extended credentials blob expected by ConnectClient().
	//-------------------------------------------------------------------------
	user_creds_s creds = {};

	creds.netAdr = from;
	creds.protocolVer = protocolVersion;
	creds.challenge = challenge;
	creds.reservation = reservation;
	creds.personaId = personaId;
	creds.personaName = personaName;

	creds.serverFilter = serverFilter;
	creds.entitlements = entitlements;
	creds.balances = &balances;

	creds.hasOriginToken = hasOriginToken;

	creds.spectatorClient = sv_allowSpectatorClients->GetBool() &&
		!m_bResetMaxTeams &&
		requestedSpectator;

	creds.lowViolence = lowViolence;
	creds.trial = trial;
	creds.forceEAAccess = forceEAAccess;

	// security_audit(kawe): this bool was left uninitialized,
	// but is used in ConnectClient.
	creds.originTokenUnknown = false;
	creds.platform = platform;

	creds.playlistCRC = playlistCRC;
	creds.persistenceVersion = persistenceVersion;
	creds.persistenceCRC = persistenceCRC;

	creds.userInfo = &userInfo;

	if (!ConnectClient(this, &creds))
	{
		//SendStats("dedi.connect.fail.total:1|c\n");
		return false;
	}

	return true;
}

//-----------------------------------------------------------------------------
// Purpose: returns an existing challenge for a client or creates a new one
//-----------------------------------------------------------------------------
int CServer::GetOrCreateChallenge(const netpacket_t* const packet, const NucleusID_t nucleusId)
{
	Assert(packet);

	const netadr_t& address = packet->from;
	const int challengeCount =	m_ConnectionChallenges.Count();

	// security_audit(kawe): always make sure we delete the oldest 
	// entry instead of just entry #0!
	int oldestChallengeIndex = -1;
	float oldestChallengeTime = FLT_MAX;

	int oldestGlobalIndex = 0;
	float oldestGlobalTime = FLT_MAX;

	for (int i = 0; i < challengeCount; ++i)
	{
		ServerChallenge_s& entry = m_ConnectionChallenges[i];

		if (entry.lastRequestTime < oldestGlobalTime)
		{
			oldestGlobalTime = entry.lastRequestTime;
			oldestGlobalIndex = i;
		}

		if (entry.nucleusId != nucleusId)
			continue;

		if (address == entry.address)
		{
			entry.lastRequestTime = static_cast<float>(*g_pNetTime);
			return static_cast<int>(entry.challenge);
		}

		if (entry.lastRequestTime < oldestChallengeTime)
		{
			oldestChallengeTime = entry.lastRequestTime;
			oldestChallengeIndex = i;
		}
	}

	if (challengeCount >= MAX_SERVER_CONNECT_CHALLENGES)
	{
		const int removeIndex = oldestChallengeIndex >= 0
			? oldestChallengeIndex
			: oldestGlobalIndex;

		m_ConnectionChallenges.FastRemove(removeIndex);
	}

	const int newIndex = m_ConnectionChallenges.AddToTail();
	ServerChallenge_s& newEntry = m_ConnectionChallenges[newIndex];

	const u32 challengeHigh = static_cast<u32>(RandomInt(0, 4095)) << 16;
	const u32 challengeLow = static_cast<u32>(RandomInt(0, 65535));

	newEntry.challenge = challengeHigh | challengeLow;

	newEntry.nucleusId = nucleusId;
	newEntry.address = address;

	newEntry.lastRequestTime = static_cast<float>(*g_pNetTime);
	return static_cast<int>(newEntry.challenge);
}

//-----------------------------------------------------------------------------
// Purpose: processes a C2S challenge request and sends the challenge response
//-----------------------------------------------------------------------------
bool CServer::ProcessChallenge(netpacket_t* const packet, bf_read& msg)
{
	Assert(packet);

	char commandName[16] = {};
	msg.ReadString(commandName, sizeof(commandName));

	const NucleusID_t nucleusId = static_cast<NucleusID_t>(msg.ReadULongLong());
	const int challenge = GetOrCreateChallenge(packet, nucleusId);

	ALIGN4 u8 challengeBuffer[512];
	bf_write challengeMsg(challengeBuffer, sizeof(challengeBuffer));

	challengeMsg.WriteULong(CONNECTIONLESS_HEADER);
	challengeMsg.WriteByte(S2C_CHALLENGE);
	challengeMsg.WriteLong(challenge);
	challengeMsg.WriteULongLong(nucleusId);
	challengeMsg.WriteString(commandName);

	if (strcmp(commandName, "connect") == 0)
		challengeMsg.WriteLong(v_Sys_GetHostVersion());

	Assert(!challengeMsg.IsOverflowed());
	v_NET_SendPacket(
		nullptr,
		packet->source,
		packet->from,
		challengeMsg.GetData(),
		static_cast<unsigned int>(challengeMsg.GetNumBytesWritten()),
		nullptr,
		false,
		nullptr,
		packet->source != NS_RESERVED);

	return true;
}

bool CServer::ProcessDataBlockAck(const netadr_t& from, bf_read& msg)
{
	const u16 blockSeqNr = msg.ReadWord();
	const u16 cancelSeqNr = msg.ReadWord();

	CClient* const cl = GetClientByAdr(from);

	if (!cl)
		return false;

	if (!cl->IsConnected())
		return false;

	NetDataBlockSender* const sender = cl->GetDataBlockSender();

	if (!sender->IsTransfering())
		return false;

	Assert(sender->GetFragmentCount() > 0);
	Assert(sender->GetFragmentCount() <= MAX_DATABLOCK_FRAGMENTS);

	NetDataBlockSender::FragAck_s ackMsg{};

	ackMsg.blockSeqNr = blockSeqNr;
	ackMsg.cancelSeqNr = cancelSeqNr;

	// Zero here means no fragment bitmap follows.
	const bool hasFragmentAcks = msg.ReadOneBit() != 0;

	if (hasFragmentAcks)
	{
		const int numFrags = sender->GetFragmentCount();

		for (int fragId = 0; fragId < numFrags; ++fragId)
		{
			if (!msg.ReadOneBit())
				continue;

			ackMsg.ackedFragments[fragId >> 6] |= 1ull << (fragId & 63);
		}
	}

	CNetChan* const chan = cl->GetNetChan();

	if (!chan)
		return false;

	chan->SetLastReceivedTime(*g_pNetTime);
	sender->ProcessFragmentAcks(ackMsg);

	return true;
}

//-----------------------------------------------------------------------------
// Purpose: process an out-of-band packet received by the server
//-----------------------------------------------------------------------------
bool CServer::ProcessConnectionlessPacketGuts(netpacket_t* const packet)
{
	// NOTE: msg is copy-constructed from packet->message, so reading
	// from "msg" will not advance read-pointer in "packet->message"!!!
	// ... and vice-versa, hence passing "packet" to a nested function
	// will make that function receive the original unprocessed message.
	// [ this differs from client-side connectionless packet processing ]
	bf_read msg = packet->message;
	const u8 id = msg.ReadByte();

	if (!IsActive() || !v_Host_ShouldRun())
	{
		// Server should not be processing most of the traffic in this
		// state except client LAN searches

		if (IsDedicated())
			return true;

		if (id != 0)
			return true;
	}

	switch (id)
	{
	case C2S_CONNECT:
	{
		return ProcessConnect(packet->from, msg);
	}

	case C2S_CHALLENGE:
	{
		return ProcessChallenge(packet, msg);
	}

	case S2C_CHALLENGE: // todo(kawe): why is this a thing?
	{
		msg.ReadLong();
		msg.ReadLongLong();

		char challengeData[256];
		msg.ReadString(challengeData, sizeof(challengeData));

		if (msg.IsOverflowed())
			RejectConnection(packet->source, &packet->from, "Invalid challenge packet");

		break;
	}

	case C2S_DATABLOCK_ACK:
	{
		return ProcessDataBlockAck(packet->from, msg);
	}

	default:
		break;
	}

	return true;
}

bool CServer::_ProcessConnectionlessPacket(CServer* const server, netpacket_t* const packet)
{
	return server->ProcessConnectionlessPacketGuts(packet);
}

#ifdef DEDICATED
ConVar sv_opt_demand_commit_snapshots("sv_opt_demand_commit_snapshots", "1", FCVAR_RELEASE,
	"Reserve snapshot prop/entry/delta pools with on-demand OS page commit instead of pre-committing multi-GB unused tails (1:1 identical capacity).");
ConVar sv_opt_disable_stressbots_default("sv_opt_disable_stressbots_default", "1", FCVAR_RELEASE,
	"Reset the engine's default sv_stressbots=1 to 0 on dedicated server startup unless +sv_stressbots is explicitly passed on the command line.");
static ConVar sv_opt_idle_skip_snapshots("sv_opt_idle_skip_snapshots", "1", FCVAR_RELEASE,
	"Skip packing entity network snapshots into CSnapshotPool while 0 human players are connected (retains all game-side entity updates and drains tempents).");
static ConVar sv_opt_sparse_snapshot_clear("sv_opt_sparse_snapshot_clear", "1", FCVAR_RELEASE,
	"Skip zero-filling uncommitted 4KB pages in CSnapshotEntry::Clear (avoids faulting ~120MB of zeroed 0x60000 visibility arrays into physical RAM).");

uint32_t** g_ppFrameSnapshotManager = nullptr;

namespace
{
	struct DemandCommitRegion_t
	{
		uintptr_t base;
		uintptr_t end;
		size_t numPages;
		std::atomic<uint64_t>* commitBits;
	};

	static SRWLOCK s_DemandCommitLock = SRWLOCK_INIT;
	static std::vector<DemandCommitRegion_t> s_DemandRegions;
	static PVOID s_pDemandVehHandle = nullptr;

	constexpr size_t kDemandCommitThreshold = 256 * 1024;   // 256 KB
	constexpr size_t kDemandCommitChunk     = 4 * 1024;     // 4 KB single-page commit quantum for tight sparse footprint
	constexpr size_t kReserveGranularity    = 64 * 1024;    // 64 KB Windows allocation granularity

	LONG CALLBACK SnapshotDemandCommitVEH(PEXCEPTION_POINTERS pEx)
	{
		if (!pEx || !pEx->ExceptionRecord || pEx->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION)
			return EXCEPTION_CONTINUE_SEARCH;

		const uintptr_t faultAddr = static_cast<uintptr_t>(pEx->ExceptionRecord->ExceptionInformation[1]);

		AcquireSRWLockShared(&s_DemandCommitLock);
		auto it = std::upper_bound(s_DemandRegions.begin(), s_DemandRegions.end(), faultAddr,
			[](uintptr_t addr, const DemandCommitRegion_t& r) { return addr < r.base; });

		bool handled = false;
		if (it != s_DemandRegions.begin())
		{
			--it;
			if (faultAddr >= it->base && faultAddr < it->end)
			{
				const uintptr_t pageStart = faultAddr & ~(static_cast<uintptr_t>(kDemandCommitChunk) - 1u);
				const uintptr_t clampedStart = (pageStart < it->base) ? it->base : pageStart;
				const uintptr_t pageEnd = ((clampedStart + kDemandCommitChunk) > it->end) ? it->end : (clampedStart + kDemandCommitChunk);
				const size_t commitLen = static_cast<size_t>(pageEnd - clampedStart);

				if (VirtualAlloc(reinterpret_cast<void*>(clampedStart), commitLen, MEM_COMMIT, PAGE_READWRITE) != nullptr)
				{
					if (it->commitBits)
					{
						const size_t pageIdx = static_cast<size_t>((clampedStart - it->base) >> 12);
						if (pageIdx < it->numPages)
							it->commitBits[pageIdx >> 6].fetch_or(1ull << (pageIdx & 63), std::memory_order_release);
					}
					handled = true;
				}
			}
		}
		ReleaseSRWLockShared(&s_DemandCommitLock);

		return handled ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
	}

	void EnsureDemandCommitVEHInstalled()
	{
		AcquireSRWLockExclusive(&s_DemandCommitLock);
		if (!s_pDemandVehHandle)
			s_pDemandVehHandle = AddVectoredExceptionHandler(1, SnapshotDemandCommitVEH);
		ReleaseSRWLockExclusive(&s_DemandCommitLock);
	}

	void* DemandCommitAlloc(size_t sizeBytes)
	{
		if (sizeBytes == 0)
			return nullptr;

		EnsureDemandCommitVEHInstalled();

		const size_t alignedSize = (sizeBytes + (kReserveGranularity - 1)) & ~(kReserveGranularity - 1);
		void* const pBase = VirtualAlloc(nullptr, alignedSize, MEM_RESERVE, PAGE_NOACCESS);
		if (!pBase)
			return nullptr;

		const size_t numPages = alignedSize >> 12;
		const size_t numWords = (numPages + 63u) >> 6;
		std::atomic<uint64_t>* const bits = new std::atomic<uint64_t>[numWords];
		for (size_t i = 0; i < numWords; ++i)
			bits[i].store(0, std::memory_order_relaxed);

		const DemandCommitRegion_t reg{
			reinterpret_cast<uintptr_t>(pBase),
			reinterpret_cast<uintptr_t>(pBase) + alignedSize,
			numPages,
			bits
		};

		AcquireSRWLockExclusive(&s_DemandCommitLock);
		auto it = std::lower_bound(s_DemandRegions.begin(), s_DemandRegions.end(), reg.base,
			[](const DemandCommitRegion_t& r, uintptr_t addr) { return r.base < addr; });
		s_DemandRegions.insert(it, reg);
		ReleaseSRWLockExclusive(&s_DemandCommitLock);

		return pBase;
	}

	bool DemandCommitFree(void* pBase)
	{
		if (!pBase)
			return true;

		const uintptr_t addr = reinterpret_cast<uintptr_t>(pBase);
		std::atomic<uint64_t>* bitsToDelete = nullptr;
		bool found = false;

		AcquireSRWLockExclusive(&s_DemandCommitLock);
		auto it = std::lower_bound(s_DemandRegions.begin(), s_DemandRegions.end(), addr,
			[](const DemandCommitRegion_t& r, uintptr_t a) { return r.base < a; });
		if (it != s_DemandRegions.end() && it->base == addr)
		{
			bitsToDelete = it->commitBits;
			s_DemandRegions.erase(it);
			found = true;
		}
		ReleaseSRWLockExclusive(&s_DemandCommitLock);

		if (found)
		{
			delete[] bitsToDelete;
			VirtualFree(pBase, 0, MEM_RELEASE);
			return true;
		}
		return false;
	}

	void DemandCommitZeroRange(void* ptr, size_t sizeBytes)
	{
		if (!ptr || sizeBytes == 0)
			return;

		const uintptr_t start = reinterpret_cast<uintptr_t>(ptr);
		const uintptr_t end = start + sizeBytes;

		AcquireSRWLockShared(&s_DemandCommitLock);
		auto it = std::upper_bound(s_DemandRegions.begin(), s_DemandRegions.end(), start,
			[](uintptr_t addr, const DemandCommitRegion_t& r) { return addr < r.base; });

		bool inRegion = false;
		if (it != s_DemandRegions.begin())
		{
			--it;
			if (start >= it->base && end <= it->end && it->commitBits)
			{
				inRegion = true;
				const size_t firstPage = static_cast<size_t>((start - it->base) >> 12);
				const size_t lastPage = static_cast<size_t>(((end - 1u) - it->base) >> 12);
				const size_t firstWord = firstPage >> 6;
				const size_t lastWord = lastPage >> 6;

				for (size_t w = firstWord; w <= lastWord; ++w)
				{
					uint64_t mask = it->commitBits[w].load(std::memory_order_acquire);
					if (mask == 0)
						continue;

					const size_t wordBasePage = w << 6;
					if (w == firstWord && (firstPage & 63u) != 0)
						mask &= ~((1ull << (firstPage & 63u)) - 1ull);
					if (w == lastWord && (lastPage & 63u) != 63u)
						mask &= (1ull << ((lastPage & 63u) + 1u)) - 1ull;

					while (mask)
					{
						unsigned long bit = 0;
						_BitScanForward64(&bit, mask);
						mask &= (mask - 1ull);

						const size_t pageIdx = wordBasePage + bit;
						const uintptr_t pStart = it->base + (pageIdx << 12);
						const uintptr_t pEnd = pStart + 4096u;
						const uintptr_t zStart = (pStart < start) ? start : pStart;
						const uintptr_t zEnd = (pEnd > end) ? end : pEnd;
						if (zEnd > zStart)
							memset(reinterpret_cast<void*>(zStart), 0, static_cast<size_t>(zEnd - zStart));
					}
				}
			}
		}
		ReleaseSRWLockShared(&s_DemandCommitLock);

		if (!inRegion)
			memset(ptr, 0, sizeBytes);
	}

	// Bit-exact sparse replacement of CSnapshotEntry::Clear (0x140339ec0).
	// Preserves exact cleared/untouched byte ranges (leaves [0x08..0x10) timestamp and [0x5020..0x5040) intact)
	// while skipping memset on uncommitted 4KB pages of the 384KB (0x60000) visibility block.
	void Hk_SnapshotEntry_Clear(uint64_t* pSnapshotDesc)
	{
		if (!sv_opt_sparse_snapshot_clear.GetBool() || !pSnapshotDesc)
		{
			v_SnapshotEntry_Clear(pSnapshotDesc);
			return;
		}

		uint8_t* const slot = reinterpret_cast<uint8_t*>(pSnapshotDesc[1]);
		if (!slot)
			return;

		*reinterpret_cast<uint32_t*>(slot + 0x00) = 0xFFFFFFFFu;
		*reinterpret_cast<uint32_t*>(slot + 0x04) = 0xFFFFFFFFu;

		DemandCommitZeroRange(slot + 0x10, 0x410);
		DemandCommitZeroRange(slot + 0x420, 0x4C00);
		DemandCommitZeroRange(slot + 0x5040, 0x80);
		DemandCommitZeroRange(slot + 0x50C0, 0x60000);
	}

	inline void FreeSnapshotBuffer(void* ptr)
	{
		if (!ptr)
			return;
		if (!DemandCommitFree(ptr))
			AlignedMemAlloc()->Free(ptr);
	}

	// Skip pointless snapshot packing into CSnapshotPool when 0 human clients are connected
	// and sv_stressbots == 0, while still running all game-side entity bookkeeping (CServerGameEnts
	// slots 10, 25, 12) and draining the transient event staging slot so game state stays 1:1.
	void Hk_CServer_SendClientMessages(CServer* pServer, bool bSendSnapshots)
	{
		if (bSendSnapshots && sv_opt_idle_skip_snapshots.GetBool() &&
			pServer && pServer->IsActive() && pServer->GetNumHumanPlayers() == 0)
		{
			static ConVar* s_pStressBots = nullptr;
			if (!s_pStressBots && g_pCVar)
				s_pStressBots = g_pCVar->FindVar("sv_stressbots");

			if (!s_pStressBots || s_pStressBots->GetInt() == 0)
			{
				if (g_ppServerGameEnts && *g_ppServerGameEnts)
				{
					void* const pEnts = *g_ppServerGameEnts;
					void** const vtbl = *reinterpret_cast<void***>(pEnts);
					if (vtbl)
					{
						using VFunc0_t = void(*)(void*);
						reinterpret_cast<VFunc0_t>(vtbl[10])(pEnts);
						reinterpret_cast<VFunc0_t>(vtbl[25])(pEnts);
						reinterpret_cast<VFunc0_t>(vtbl[12])(pEnts);
					}
				}

				if (g_ppFrameSnapshotManager && *g_ppFrameSnapshotManager && v_SnapshotEntry_Clear)
				{
					uint32_t* const fsm = *g_ppFrameSnapshotManager;
					const int32_t numSnaps = static_cast<int32_t>(fsm[2]);
					uint8_t* const fsmBytes = reinterpret_cast<uint8_t*>(fsm);
					const uint64_t eventsArr = *reinterpret_cast<uint64_t*>(fsmBytes + 0x110b40);
					if (eventsArr && numSnaps > 0)
					{
						uint64_t* const staging = reinterpret_cast<uint64_t*>(
							eventsArr + (static_cast<uint64_t>(numSnaps) << 5));
						if (staging[1] && *reinterpret_cast<uint32_t*>(staging[1] + 0x10) != 0)
						{
							Hk_SnapshotEntry_Clear(staging);
							const uint64_t bitmapArr = *reinterpret_cast<uint64_t*>(fsmBytes + 0x110c40);
							if (bitmapArr)
							{
								void* const stagingBitmap = reinterpret_cast<void*>(
									bitmapArr + (static_cast<uint64_t>(numSnaps << 7) << 4));
								memset(stagingBitmap, 0, 0x800);
							}
						}
					}
				}

				v_CServer_SendClientMessages(pServer, false);
				return;
			}
		}

		v_CServer_SendClientMessages(pServer, bSendSnapshots);
	}

	// Exact 1:1 replacement of CSnapshotPool::Alloc (0x14030a7b0) using on-demand commit
	// for large prop/dword/entry backing arrays. Preserves full capacity and zero-init guarantees.
	uint64_t Hk_SnapshotPool_Alloc(uint64_t* pool, int32_t numSnapshots, int32_t maxProps, int32_t maxPropDwords)
	{
		if (!sv_opt_demand_commit_snapshots.GetBool() || !pool || numSnapshots <= 0)
			return v_SnapshotPool_Alloc(pool, numSnapshots, maxProps, maxPropDwords);

		const size_t count = static_cast<size_t>(numSnapshots);
		const size_t propsBytes = static_cast<size_t>(static_cast<int64_t>(maxProps)) * 8u;
		const size_t dwordsBytes = static_cast<size_t>(static_cast<int64_t>(maxPropDwords)) * 4u;

		*reinterpret_cast<uint32_t*>(pool) = static_cast<uint32_t>(numSnapshots);

		// pool[8]: descriptor table (count * 0x20 bytes)
		uint8_t* const pDesc = reinterpret_cast<uint8_t*>(AlignedMemAlloc()->Alloc(count * 0x20u, 8));
		if (pDesc)
		{
			memset(pDesc, 0, count * 0x20u);
			for (size_t i = 0; i < count; ++i)
			{
				uint8_t* const d = pDesc + i * 0x20u;
				*reinterpret_cast<uint32_t*>(d + 0x00) = static_cast<uint32_t>(maxProps);
				*reinterpret_cast<uint32_t*>(d + 0x04) = static_cast<uint32_t>(maxPropDwords);
			}
		}
		pool[8] = reinterpret_cast<uint64_t>(pDesc);

		// pool[0x10]: snapshot entries array (count * 0x650c0 bytes, zero-initialized)
		const size_t entriesBytes = count * 0x650c0u;
		void* pEntries = nullptr;
		if (entriesBytes >= kDemandCommitThreshold)
		{
			pEntries = DemandCommitAlloc(entriesBytes); // Fresh OS-committed pages are guaranteed zeroed
		}
		if (!pEntries)
		{
			pEntries = AlignedMemAlloc()->Alloc(entriesBytes, 0x40);
			if (pEntries)
				memset(pEntries, 0, entriesBytes);
		}
		pool[0x10] = reinterpret_cast<uint64_t>(pEntries);

		// pool[0x18]: prop headers (count * 0x20080 bytes) + per-snapshot prop backing buffer
		const size_t propHdrBytes = count * 0x20080u;
		uint8_t* pPropHdrs = nullptr;
		if (propHdrBytes >= kDemandCommitThreshold)
			pPropHdrs = reinterpret_cast<uint8_t*>(DemandCommitAlloc(propHdrBytes));
		if (!pPropHdrs)
			pPropHdrs = reinterpret_cast<uint8_t*>(AlignedMemAlloc()->Alloc(propHdrBytes, 0x40));
		pool[0x18] = reinterpret_cast<uint64_t>(pPropHdrs);

		if (pPropHdrs)
		{
			for (size_t i = 0; i < count; ++i)
			{
				void* pProps = (propsBytes >= kDemandCommitThreshold) ? DemandCommitAlloc(propsBytes) : nullptr;
				if (!pProps)
					pProps = AlignedMemAlloc()->Alloc(propsBytes, 4);

				uint8_t* const slot = pPropHdrs + i * 0x20080u;
				*reinterpret_cast<uint64_t*>(slot + 0x20000) = reinterpret_cast<uint64_t>(pProps);
				*reinterpret_cast<uint32_t*>(slot + 0x20040) = static_cast<uint32_t>(maxProps);
			}
		}

		// pool[0x20]: prop-dword headers (count * 0x10040 bytes) + per-snapshot dword backing buffer
		const size_t dwordHdrBytes = count * 0x10040u;
		uint8_t* pDwordHdrs = nullptr;
		if (dwordHdrBytes >= kDemandCommitThreshold)
			pDwordHdrs = reinterpret_cast<uint8_t*>(DemandCommitAlloc(dwordHdrBytes));
		if (!pDwordHdrs)
			pDwordHdrs = reinterpret_cast<uint8_t*>(AlignedMemAlloc()->Alloc(dwordHdrBytes, 0x40));
		pool[0x20] = reinterpret_cast<uint64_t>(pDwordHdrs);

		if (pDwordHdrs)
		{
			for (size_t i = 0; i < count; ++i)
			{
				void* pDwords = (dwordsBytes >= kDemandCommitThreshold) ? DemandCommitAlloc(dwordsBytes) : nullptr;
				if (!pDwords)
					pDwords = AlignedMemAlloc()->Alloc(dwordsBytes, 4);

				uint8_t* const slot = pDwordHdrs + i * 0x10040u;
				*reinterpret_cast<uint64_t*>(slot + 0x10000) = reinterpret_cast<uint64_t>(pDwords);
			}
		}

		// Link descriptor pointers identically to sub_14030a7b0
		if (pDesc)
		{
			for (size_t i = 0; i < count; ++i)
			{
				uint8_t* const d = pDesc + i * 0x20u;
				*reinterpret_cast<uint64_t*>(d + 0x08) = pool[0x10] + i * 0x650c0u;
				*reinterpret_cast<uint64_t*>(d + 0x10) = pool[0x18] + i * 0x20080u;
				*reinterpret_cast<uint64_t*>(d + 0x18) = pool[0x20] + i * 0x10040u;
			}
		}

		DevMsg(eDLL_T::SERVER, "CSnapshotPool::Alloc(demand-commit): slots=%d, maxProps=%d (%.2f MB ea), maxDwords=%d (%.2f MB ea)\n",
			numSnapshots, maxProps, static_cast<double>(propsBytes) / (1024.0 * 1024.0),
			maxPropDwords, static_cast<double>(dwordsBytes) / (1024.0 * 1024.0));

		return pool[8];
	}

	// Exact 1:1 replacement of CSnapshotPool::Free (0x14030aa40) supporting both demand-commit and AlignedMemAlloc buffers.
	void Hk_SnapshotPool_Free(uint64_t* pool)
	{
		if (!pool)
			return;

		const int32_t count = *reinterpret_cast<int32_t*>(pool);
		if (count > 0)
		{
			const size_t n = static_cast<size_t>(count);

			if (pool[0x18])
			{
				uint8_t* const pPropHdrs = reinterpret_cast<uint8_t*>(pool[0x18]);
				for (size_t i = 0; i < n; ++i)
				{
					uint8_t* const slot = pPropHdrs + i * 0x20080u;
					void* const pProps = *reinterpret_cast<void**>(slot + 0x20000);
					if (pProps)
						FreeSnapshotBuffer(pProps);
					*reinterpret_cast<uint32_t*>(slot + 0x20040) = 0;
				}
			}

			if (pool[0x20])
			{
				uint8_t* const pDwordHdrs = reinterpret_cast<uint8_t*>(pool[0x20]);
				for (size_t i = 0; i < n; ++i)
				{
					uint8_t* const slot = pDwordHdrs + i * 0x10040u;
					void* const pDwords = *reinterpret_cast<void**>(slot + 0x10000);
					if (pDwords)
						FreeSnapshotBuffer(pDwords);
				}
			}

			if (pool[8])
			{
				uint8_t* const pDesc = reinterpret_cast<uint8_t*>(pool[8]);
				for (size_t i = 0; i < n; ++i)
				{
					uint8_t* const d = pDesc + i * 0x20u;
					*reinterpret_cast<uint64_t*>(d + 0x08) = 0;
					*reinterpret_cast<uint64_t*>(d + 0x10) = 0;
					*reinterpret_cast<uint64_t*>(d + 0x18) = 0;
				}
			}

			FreeSnapshotBuffer(reinterpret_cast<void*>(pool[8]));
			FreeSnapshotBuffer(reinterpret_cast<void*>(pool[0x10]));
			FreeSnapshotBuffer(reinterpret_cast<void*>(pool[0x18]));
			FreeSnapshotBuffer(reinterpret_cast<void*>(pool[0x20]));
		}

		pool[0] = pool[1] = pool[8] = pool[0x10] = pool[0x18] = pool[0x20] = 0;
	}
}

void* SV_DemandCommitAlloc(size_t sizeBytes)
{
	return DemandCommitAlloc(sizeBytes);
}

void SV_FreeSnapshotBuffer(void* ptr)
{
	FreeSnapshotBuffer(ptr);
}

void SV_DemandCommitZeroRange(void* ptr, size_t sizeBytes)
{
	DemandCommitZeroRange(ptr, sizeBytes);
}
#endif // DEDICATED

static ConVar sv_opt_throttle_http_poll("sv_opt_throttle_http_poll", "1", FCVAR_RELEASE,
	"Throttle engine 512-slot HTTP polling from every frame/tick to 10Hz to eliminate cold cache scans.");

static void Hk_Http_PollRequests()
{
#ifdef DEDICATED
	extern void Pak_TickSharedPublish();
	Pak_TickSharedPublish();
#endif
	if (!sv_opt_throttle_http_poll.GetBool())
	{
		v_Http_PollRequests();
		return;
	}

	static LARGE_INTEGER s_freq = []() { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return f; }();
	static std::atomic<LONGLONG> s_lastPollQpc{ 0 };

	LARGE_INTEGER now{};
	QueryPerformanceCounter(&now);
	const LONGLONG minInterval = (s_freq.QuadPart > 0) ? (s_freq.QuadPart / 10) : 0; // 100ms (10 Hz)
	LONGLONG prev = s_lastPollQpc.load(std::memory_order_relaxed);
	if (minInterval > 0 && (now.QuadPart - prev) < minInterval)
		return;

	if (!s_lastPollQpc.compare_exchange_strong(prev, now.QuadPart, std::memory_order_relaxed))
		return;

	v_Http_PollRequests();
}

static ConVar sv_opt_fast_prop_delta("sv_opt_fast_prop_delta", "1", FCVAR_RELEASE,
	"Use SSE2 vectorized entity property delta scanner with inlined small-property emission (1:1 bit-identical).");

static FORCEINLINE void CopySmallDwords(uint32_t* __restrict dst, const uint32_t* __restrict src, uint32_t count)
{
	if (count == 1)
	{
		dst[0] = src[0];
	}
	else if (count == 2)
	{
		dst[0] = src[0];
		dst[1] = src[1];
	}
	else if (count == 3)
	{
		dst[0] = src[0];
		dst[1] = src[1];
		dst[2] = src[2];
	}
	else if (count == 4)
	{
		_mm_storeu_si128(reinterpret_cast<__m128i*>(dst),
			_mm_loadu_si128(reinterpret_cast<const __m128i*>(src)));
	}
	else
	{
		memcpy(dst, src, static_cast<size_t>(count) * sizeof(uint32_t));
	}
}

// Bit-exact SSE2 acceleration of SV_ComputeEntityPropDelta (0x140d54580).
// On the common case (newCount == oldCount && newClientSlot == oldClientSlot), scans 4 props (32 bytes)
// per SSE2 iteration, lazily advances dword pointers only across skipped spans before emitting changed props,
// and inlines 1..4 dword copies directly into outDelta. Falls back cleanly to v_SV_ComputeEntityPropDelta
// on cross-slot, mismatched-count, or added/removed-propId edge cases.
static int32_t Hk_SV_ComputeEntityPropDelta(
	uint32_t* outDelta,
	int32_t newEntIdx,
	int32_t oldEntIdx,
	const void* newSnap,
	const void* oldSnap,
	int32_t newClientSlot,
	int32_t oldClientSlot,
	uint64_t a8,
	uint64_t a9,
	const uint8_t* filterTableBase)
{
	if (!sv_opt_fast_prop_delta.GetBool() || newClientSlot != oldClientSlot)
	{
		return v_SV_ComputeEntityPropDelta(
			outDelta, newEntIdx, oldEntIdx, newSnap, oldSnap,
			newClientSlot, oldClientSlot, a8, a9, filterTableBase);
	}

	const uint8_t* const newMetaPool = *reinterpret_cast<const uint8_t* const*>(
		reinterpret_cast<const uint8_t*>(newSnap) + 0x10);
	const uint32_t newHdr = *reinterpret_cast<const uint32_t*>(
		newMetaPool + static_cast<int64_t>(newEntIdx) * 8);
	const uint32_t newCount = newHdr & 0x7FFu;
	if (newCount == 0)
		return 0;

	const uint8_t* const oldMetaPool = *reinterpret_cast<const uint8_t* const*>(
		reinterpret_cast<const uint8_t*>(oldSnap) + 0x10);
	const uint32_t oldHdr = *reinterpret_cast<const uint32_t*>(
		oldMetaPool + static_cast<int64_t>(oldEntIdx) * 8);
	const uint32_t oldCount = oldHdr & 0x7FFu;
	if (newCount != oldCount)
	{
		return v_SV_ComputeEntityPropDelta(
			outDelta, newEntIdx, oldEntIdx, newSnap, oldSnap,
			newClientSlot, oldClientSlot, a8, a9, filterTableBase);
	}

	const uint64_t* const newProps = *reinterpret_cast<const uint64_t* const*>(newMetaPool + 0x20000) + (newHdr >> 11);
	const uint64_t* const oldProps = *reinterpret_cast<const uint64_t* const*>(oldMetaPool + 0x20000) + (oldHdr >> 11);

	// Fast SSE2 scan for the first differing 8-byte (meta, value) prop entry.
	uint32_t i = 0;
	for (; i + 4 <= newCount; i += 4)
	{
		const __m128i a0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(newProps + i));
		const __m128i b0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(oldProps + i));
		const __m128i a1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(newProps + i + 2));
		const __m128i b1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(oldProps + i + 2));
		const __m128i eq = _mm_and_si128(_mm_cmpeq_epi32(a0, b0), _mm_cmpeq_epi32(a1, b1));
		if (_mm_movemask_epi8(eq) != 0xFFFF)
			break;
	}
	while (i < newCount && newProps[i] == oldProps[i])
		++i;

	// All props identical with identical client filter slot -> guaranteed 0 emitted props.
	if (i == newCount)
		return 0;

	// At least one prop differs. Prepare cached pointers & initial cursors for rollback-safe emission.
	uint8_t* const outBase = reinterpret_cast<uint8_t*>(outDelta);
	const uint32_t initPropIdx = *reinterpret_cast<const uint32_t*>(outBase + 0x34);
	const uint32_t initDwordIdx = *reinterpret_cast<const uint32_t*>(outBase + 0x38);
	const uint32_t initPrevSlot = *reinterpret_cast<const uint32_t*>(outBase + 0x44);

	uint32_t propOutIdx = initPropIdx;
	uint32_t dwordOutIdx = initDwordIdx;
	uint32_t prevSlot = initPrevSlot;
	int32_t emitted = 0;

	uint16_t* const propIdsBuf = *reinterpret_cast<uint16_t* const*>(outBase + 0x1C080);
	uint32_t* const propDataBuf = *reinterpret_cast<uint32_t* const*>(outBase + 0x1C088);
	uint8_t* const prevValBuf = *reinterpret_cast<uint8_t* const*>(outBase + 0x1C090);
	uint16_t* const prevOffBuf = *reinterpret_cast<uint16_t* const*>(outBase + 0x1C098);

	const uint8_t* const newDataPool = *reinterpret_cast<const uint8_t* const*>(
		reinterpret_cast<const uint8_t*>(newSnap) + 0x18);
	const uint8_t* const oldDataPool = *reinterpret_cast<const uint8_t* const*>(
		reinterpret_cast<const uint8_t*>(oldSnap) + 0x18);
	const uint32_t* newDw = *reinterpret_cast<const uint32_t* const*>(newDataPool + 0x10000) +
		*reinterpret_cast<const uint32_t*>(newDataPool + static_cast<int64_t>(newEntIdx) * 4);
	const uint32_t* oldDw = *reinterpret_cast<const uint32_t* const*>(oldDataPool + 0x10000) +
		*reinterpret_cast<const uint32_t*>(oldDataPool + static_cast<int64_t>(oldEntIdx) * 4);

	const uint8_t* const filter = filterTableBase + 0x30 + static_cast<int64_t>(newClientSlot) * 0x101;
	static constexpr uint32_t kSentinelPrev[4] = { 0xFFEEFFEEu, 0xFFEEFFEEu, 0xFFEEFFEEu, 0xFFEEFFEEu };

	uint32_t dwSynced = 0;

	while (i < newCount)
	{
		const uint64_t np = newProps[i];
		const uint64_t op = oldProps[i];
		const uint32_t newMeta = static_cast<uint32_t>(np);
		const uint32_t oldMeta = static_cast<uint32_t>(op);

		if ((newMeta & 0x7FFu) != (oldMeta & 0x7FFu))
		{
			// Rare added/removed propId mid-entity: cursors in outDelta are untouched, so exact fallback is safe.
			return v_SV_ComputeEntityPropDelta(
				outDelta, newEntIdx, oldEntIdx, newSnap, oldSnap,
				newClientSlot, oldClientSlot, a8, a9, filterTableBase);
		}

		const uint8_t newFiltered = filter[(newMeta >> 21) & 0x1FFu];
		const uint8_t oldFiltered = filter[(oldMeta >> 21) & 0x1FFu];
		const uint32_t newNumDw = (newMeta >> 13) & 0xFFu;
		const uint32_t oldNumDw = (oldMeta >> 13) & 0xFFu;

		bool shouldEmit = false;
		bool useSentinelPrev = false;

		if (oldFiltered != 0)
		{
			if (newFiltered == 0)
			{
				shouldEmit = true;
				useSentinelPrev = true;
			}
		}
		else if (newFiltered == 0 && (static_cast<uint32_t>(np >> 32) != static_cast<uint32_t>(op >> 32)))
		{
			shouldEmit = true;
		}

		if (shouldEmit)
		{
			if (useSentinelPrev && ((newMeta >> 12) & 1u) != 0 && newNumDw > 4)
			{
				return v_SV_ComputeEntityPropDelta(
					outDelta, newEntIdx, oldEntIdx, newSnap, oldSnap,
					newClientSlot, oldClientSlot, a8, a9, filterTableBase);
			}

			// Lazily advance newDw and oldDw across the equal span [dwSynced, i).
			uint32_t skipDw = 0;
			for (uint32_t k = dwSynced; k < i; ++k)
				skipDw += static_cast<uint8_t>(newProps[k] >> 13);
			newDw += skipDw;
			oldDw += skipDw;

			propIdsBuf[propOutIdx] = static_cast<uint16_t>(newMeta & 0x7FFu);
			CopySmallDwords(propDataBuf + dwordOutIdx, newDw, newNumDw);
			dwordOutIdx += newNumDw;

			if (((newMeta >> 12) & 1u) != 0)
			{
				const uint16_t slot16 = static_cast<uint16_t>(prevSlot);
				prevOffBuf[propOutIdx] = slot16;
				const uint32_t* const prevSrc = useSentinelPrev ? kSentinelPrev : oldDw;
				CopySmallDwords(
					reinterpret_cast<uint32_t*>(prevValBuf + (static_cast<size_t>(slot16) << 4)),
					prevSrc, newNumDw);
				prevSlot += newNumDw;
			}
			else
			{
				prevOffBuf[propOutIdx] = 0xFFFFu;
			}

			++propOutIdx;
			++emitted;

			newDw += newNumDw;
			oldDw += oldNumDw;
			dwSynced = i + 1;
		}
		else if (newNumDw != oldNumDw)
		{
			// Keep newDw and oldDw strictly aligned if dword counts diverged on a filtered prop.
			uint32_t skipDw = 0;
			for (uint32_t k = dwSynced; k < i; ++k)
				skipDw += static_cast<uint8_t>(newProps[k] >> 13);
			newDw += skipDw + newNumDw;
			oldDw += skipDw + oldNumDw;
			dwSynced = i + 1;
		}

		// SSE2-skip the next run of unchanged props.
		++i;
		for (; i + 4 <= newCount; i += 4)
		{
			const __m128i a0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(newProps + i));
			const __m128i b0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(oldProps + i));
			const __m128i a1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(newProps + i + 2));
			const __m128i b1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(oldProps + i + 2));
			const __m128i eq = _mm_and_si128(_mm_cmpeq_epi32(a0, b0), _mm_cmpeq_epi32(a1, b1));
			if (_mm_movemask_epi8(eq) != 0xFFFF)
				break;
		}
		while (i < newCount && newProps[i] == oldProps[i])
			++i;
	}

	if (emitted > 0)
	{
		*reinterpret_cast<uint32_t*>(outBase + 0x34) = propOutIdx;
		*reinterpret_cast<uint32_t*>(outBase + 0x38) = dwordOutIdx;
		*reinterpret_cast<uint32_t*>(outBase + 0x44) = prevSlot;
	}

	return emitted;
}

///////////////////////////////////////////////////////////////////////////////
void VServer::Detour(const bool bAttach) const
{
	DetourSetup(&CServer__SpawnServer, &CServer::SpawnServer, bAttach);
	DetourSetup(&CServer__RunFrame, &CServer::RunFrame, bAttach);
	DetourSetup(&CServer__ConnectClient, &CServer::ConnectClient, bAttach);
	DetourSetup(&CServer__ProcessConnectionlessPacket, &CServer::_ProcessConnectionlessPacket, bAttach);
	if (v_SV_ComputeEntityPropDelta)
		DetourSetup(&v_SV_ComputeEntityPropDelta, &Hk_SV_ComputeEntityPropDelta, bAttach);
	if (v_Http_PollRequests)
		DetourSetup(&v_Http_PollRequests, &Hk_Http_PollRequests, bAttach);
	if (v_SV_EmitImportantSound)
		DetourSetup(&v_SV_EmitImportantSound, &Hk_SV_EmitImportantSound, bAttach);
#ifdef DEDICATED
	if (v_SnapshotPool_Alloc)
		DetourSetup(&v_SnapshotPool_Alloc, &Hk_SnapshotPool_Alloc, bAttach);
	if (v_SnapshotPool_Free)
		DetourSetup(&v_SnapshotPool_Free, &Hk_SnapshotPool_Free, bAttach);
	if (v_CServer_SendClientMessages)
		DetourSetup(&v_CServer_SendClientMessages, &Hk_CServer_SendClientMessages, bAttach);
	if (v_SnapshotEntry_Clear)
		DetourSetup(&v_SnapshotEntry_Clear, &Hk_SnapshotEntry_Clear, bAttach);
	if (!bAttach && s_pDemandVehHandle)
	{
		RemoveVectoredExceptionHandler(s_pDemandVehHandle);
		s_pDemandVehHandle = nullptr;
	}
#endif // DEDICATED
}

///////////////////////////////////////////////////////////////////////////////
CServer* g_pServer = nullptr;
CClientExtended CServer::sm_ClientsExtended[MAX_PLAYERS];

