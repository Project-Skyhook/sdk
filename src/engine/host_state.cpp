//=============================================================================//
//
// Purpose: Runs the state machine for the host & server.
//
//=============================================================================//
// host_state.cpp:.
//
/////////////////////////////////////////////////////////////////////////////////
#include "core/stdafx.h"
#include "tier0/jobthread.h"
#include "tier0/commandline.h"
#include "tier0/fasttimer.h"
#include "tier0/frametask.h"
#include "tier1/cvar.h"
#include "tier1/NetAdr.h"
#include "tier2/socketcreator.h"
#include "datacache/mdlcache.h"
#include "networksystem/stryder.h"
#ifndef CLIENT_DLL
#include "engine/server/sv_rcon.h"
#include "engine/server/server.h"
#endif // !CLIENT_DLL
#ifndef DEDICATED
#include "engine/client/cl_rcon.h"
#include "engine/client/cl_main.h"
#include "engine/client/clientstate.h"
#endif // DEDICATED
#include "engine/cmd.h"
#include "engine/net.h"
#include "engine/gl_screen.h"
#include "engine/host.h"
#include "engine/host_cmd.h"
#include "engine/host_state.h"
#include "engine/sys_engine.h"
#include "engine/modelloader.h"
#include "engine/cmodel_bsp.h"
#ifndef CLIENT_DLL
#include "engine/server/server.h"
#include "rtech/liveapi/liveapi.h"
#include "vscript/vscript.h"
#endif // !CLIENT_DLL
#include "rtech/playlists/playlists.h"
#ifndef DEDICATED
#include "vgui/vgui_baseui_interface.h"
#include "client/vengineclient_impl.h"
#include "client/cdll_engine_int.h"
#include "gameui/imgui_system.h"
#endif // DEDICATED
#include "networksystem/pylon.h"
#ifndef CLIENT_DLL
#include "networksystem/bansystem.h"
#include "networksystem/hostmanager.h"
#endif // !CLIENT_DLL
#include "networksystem/listmanager.h"
#include "networksystem/hostmigration.h"
#include "ebisusdk/EbisuSDK.h"
#include "steamsdk/steamplatform.h"
#include "public/edict.h"
#ifndef CLIENT_DLL
#include "game/server/gameinterface.h"
#endif // !CLIENT_DLL
#include "game/shared/vscript_shared.h"
#ifndef CLIENT_DLL
static ConVar host_statusRefreshRate("host_statusRefreshRate", "0.5", FCVAR_RELEASE, "Host status refresh rate (seconds).", true, 0.f, false, 0.f);

static ConVar host_autoReloadRate("host_autoReloadRate", "0", FCVAR_RELEASE, "Time in seconds between each auto-reload (disabled if null).");
static ConVar host_autoReloadRespectGameState("host_autoReloadRespectGameState", "0", FCVAR_RELEASE, "Check the game state before proceeding to auto-reload (don't reload in the middle of a match).");
#endif // !CLIENT_DLL

static ConVar host_sessionId("host_sessionId", "", FCVAR_REPLICATED|FCVAR_DEVELOPMENTONLY, "Host session ID.");
ConVar hostdesc("hostdesc", "", FCVAR_RELEASE, "Host game server description.");
#ifndef CLIENT_DLL
static ConVar sv_steam_advertise("sv_steam_advertise", "1", FCVAR_RELEASE | FCVAR_ARCHIVE, "Advertise active dedicated server on Steam Server Browser (0=off, 1=public).");
#endif // !CLIENT_DLL

#ifndef CLIENT_DLL
void HostState_HandleAutoReload()
{
	if (host_autoReloadRate.GetBool())
	{
		if (gpGlobals->curTime > host_autoReloadRate.GetFloat())
		{
			// We should respect the game state, and the game isn't finished yet so
			// don't reload the server now.
			if (host_autoReloadRespectGameState.GetBool() && !g_hostReloadState)
				return;

			Cbuf_AddText(Cbuf_GetCurrentPlayer(), "reload\n", cmd_source_t::kCommandSrcCode);
		}
	}
}
#endif // !CLIENT_DLL

bool HostState_IsTransitioningToLoad()
{
	if (g_pHostState->m_iNextState == HostStates_t::HS_NEW_GAME ||
		g_pHostState->m_iNextState == HostStates_t::HS_LOAD_GAME ||
		g_pHostState->m_iNextState == HostStates_t::HS_CHANGE_LEVEL_SP ||
		g_pHostState->m_iNextState == HostStates_t::HS_CHANGE_LEVEL_MP)
	{
		return true;
	}

	return false;
}

const char* Host_GetSessionID()
{
	return host_sessionId.GetString();
}

static void Host_UpdateSessionID()
{
	host_sessionId.SetValue(g_LogSessionUUID.c_str());
}

#ifndef CLIENT_DLL
static std::string SanitizeAdvertisedHostIp(const char* rawIp)
{
	if (!rawIp || !rawIp[0])
		return std::string();

	std::string ip(rawIp);
	while (!ip.empty() && (ip.front() == '[' || ip.front() == ' '))
		ip.erase(ip.begin());
	while (!ip.empty() && (ip.back() == ']' || ip.back() == ' '))
		ip.pop_back();

	if (ip.empty())
		return std::string();

	// Never advertise link-local IPv6 (fe80::), link-local IPv4 (169.254.),
	// loopback (127., ::1, localhost), or unspecified (0.0.0.0, ::) addresses.
	if (V_strnicmp(ip.c_str(), "fe80:", 5) == 0 ||
		V_strnicmp(ip.c_str(), "169.254.", 8) == 0 ||
		V_strnicmp(ip.c_str(), "127.", 4) == 0 ||
		V_stricmp(ip.c_str(), "::1") == 0 ||
		V_stricmp(ip.c_str(), "::") == 0 ||
		V_stricmp(ip.c_str(), "0.0.0.0") == 0 ||
		V_stricmp(ip.c_str(), "localhost") == 0)
	{
		return std::string();
	}

	return ip;
}

static int GetAdvertisedMaxPlayers()
{
	int cap = gpGlobals ? gpGlobals->maxClients : 60;
	if (g_pServer && g_pServer->GetMaxPlayers() > 0)
		cap = (cap > 0) ? (std::min)(cap, g_pServer->GetMaxPlayers()) : g_pServer->GetMaxPlayers();
	return cap > 0 ? cap : 60;
}
#endif // !CLIENT_DLL

//-----------------------------------------------------------------------------
// Purpose: state machine's main processing loop
//-----------------------------------------------------------------------------
void CHostState::FrameUpdate(CHostState* pHostState, double flCurrentTime, float flFrameTime)
{
	static bool bInitialized = false;
	static bool bResetIdleName = false;
	if (!bInitialized)
	{
		g_pHostState->Setup();
		bInitialized = true;
	}

	g_pHostState->Think();
	g_HostMigration.RunFrame(flCurrentTime);
#ifdef DEDICATED
	static bool s_bSteamGSAttempted = false;
	static double s_flLastSteamGsUpdate = 0.0;

	if (!IsSteamDisabled())
	{
		if (!s_bSteamGSAttempted)
		{
			s_bSteamGSAttempted = true;
			std::string gsErr;
			const uint16_t gamePort = static_cast<uint16_t>(hostport ? hostport->GetInt() : 37015);
			const uint16_t queryPort = static_cast<uint16_t>(sv_steam_queryport.GetInt());
			const uint32_t appId = static_cast<uint32_t>(sv_steam_appid.GetInt());
			auto onLog = [](const std::string& msg)
			{
				Msg(eDLL_T::SERVER, "[SteamTransport] %s\n", msg.c_str());
			};
			auto onAuthInvalidated = [](uint64_t steamId, const std::string& reason)
			{
				g_TaskQueue.Dispatch([steamId, reason]()
				{
					if (!g_pServer)
						return;
					for (int i = 0; i < g_pServer->GetMaxClients(); ++i)
					{
						CClient* pClient = g_pServer->GetClient(i);
						if (pClient && pClient->IsConnected() && !pClient->IsFakeClient() && pClient->GetNucleusID() == steamId)
						{
							pClient->Disconnect(Reputation_t::REP_MARK_BAD, "Steam auth failed: %s", reason.c_str());
						}
					}
				}, 0);
			};

			if (SteamPlatform::InitGameServer(gamePort, queryPort, appId, onLog, onAuthInvalidated, gsErr))
			{
				Msg(eDLL_T::SERVER, "[SteamTransport] Dedicated SteamGameServer initialized (AppID %u, queryPort %u, logging on anonymously...)\n", appId, queryPort);
			}
			else
			{
				Warning(eDLL_T::SERVER, "[SteamTransport] SteamGameServer init failed (%s) - falling back to direct UDP\n", gsErr.c_str());
			}
		}

		if (SteamPlatform::IsGameServerInitialized())
		{
			SteamPlatform::SetAcceptIncomingSessions(g_pServer->IsActive() && sv_steam_transport.GetBool());
			SteamPlatform::RunGameServerCallbacks();

			if (flCurrentTime - s_flLastSteamGsUpdate >= 2.0)
			{
				s_flLastSteamGsUpdate = flCurrentTime;
				const bool isRealMap = g_pServer->IsActive() && g_pHostState->m_levelName[0] && V_stricmp(g_pHostState->m_levelName, "mp_lobby") != 0;

				SteamPlatform::HostAdvertise_t adv;
				adv.name = hostname ? hostname->GetString() : "Skyhook Server";
				adv.description = hostdesc.GetString();
				adv.map = g_pHostState->m_levelName;
				adv.playlist = v_Playlists_GetCurrent() ? v_Playlists_GetCurrent() : "";
				adv.version = SDK_VERSION;
				adv.transport = (sv_steam_transport.GetBool() && SteamPlatform::IsGameServerLoggedOn()) ? "steam" : "udp";
				adv.netKey = g_pNetKey ? g_pNetKey->GetBase64NetKey() : "";
				adv.ip = SanitizeAdvertisedHostIp(hostip ? hostip->GetString() : "");
				adv.port = static_cast<uint16_t>(hostport ? hostport->GetInt() : 37015);
				adv.checksum = g_nServerRemoteChecksum ? *g_nServerRemoteChecksum : 0;
				adv.numPlayers = g_pServer->GetNumClients();
				adv.maxPlayers = GetAdvertisedMaxPlayers();
				adv.visibility = (isRealMap && (sv_steam_advertise.GetBool() || pylon_host_visibility.GetInt() == 2)) ? 2 : 0;
				adv.pingLocation = SteamPlatform::GetLocalPingLocationString();
				adv.region = SteamPlatform::GetLocalRegionTag();
				if (g_pCommonHostState && g_pCommonHostState->interval_per_tick > 0.0001f)
					adv.tickRate = static_cast<int>(std::lround(1.0f / g_pCommonHostState->interval_per_tick));

				SteamPlatform::UpdateGameServerListing(adv);
			}
		}
	}
#elif !defined(CLIENT_DLL)
	{
		static bool s_bClientAuthCbRegistered = false;
		if (!s_bClientAuthCbRegistered && IsSteamInitialized())
		{
			s_bClientAuthCbRegistered = true;
			SteamPlatform::SetClientAuthInvalidatedCallback([](uint64_t steamId, const std::string& reason)
			{
				g_TaskQueue.Dispatch([steamId, reason]()
				{
					if (!g_pServer)
						return;
					for (int i = 0; i < g_pServer->GetMaxClients(); ++i)
					{
						CClient* pClient = g_pServer->GetClient(i);
						if (pClient && pClient->IsConnected() && !pClient->IsFakeClient() && pClient->GetNucleusID() == steamId)
						{
							pClient->Disconnect(Reputation_t::REP_MARK_BAD, "Steam auth failed: %s", reason.c_str());
						}
					}
				}, 0);
			});
		}

		static double s_flLastSteamLobbyUpdate = 0.0;
		static bool s_bPublishedPartyHostTarget = false;
		const bool isHostingMatch = g_pServer->IsActive() && g_pHostState->m_levelName[0] && V_stricmp(g_pHostState->m_levelName, "mp_lobby") != 0;
		if (!isHostingMatch)
		{
			s_bPublishedPartyHostTarget = false;
			if (sv_match_join_locked.GetBool())
				sv_match_join_locked.SetValue(0);
		}
		SteamPlatform::SetAcceptIncomingSessions(isHostingMatch && sv_steam_transport.GetBool());

		if (IsSteamInitialized() && (flCurrentTime - s_flLastSteamLobbyUpdate >= 2.0))
		{
			s_flLastSteamLobbyUpdate = flCurrentTime;
			const int vis = pylon_host_visibility.GetInt();

			if (isHostingMatch && vis > 0)
			{
				SteamPlatform::HostAdvertise_t adv;
				adv.name = hostname ? hostname->GetString() : "Skyhook Match";
				adv.description = hostdesc.GetString();
				adv.map = g_pHostState->m_levelName;
				adv.playlist = v_Playlists_GetCurrent() ? v_Playlists_GetCurrent() : "";
				adv.version = SDK_VERSION;
				adv.transport = sv_steam_transport.GetBool() ? "steam" : "udp";
				adv.netKey = g_pNetKey ? g_pNetKey->GetBase64NetKey() : "";
				adv.ip = SanitizeAdvertisedHostIp(hostip ? hostip->GetString() : "");
				adv.port = static_cast<uint16_t>(hostport ? hostport->GetInt() : 37015);
				adv.checksum = g_nServerRemoteChecksum ? *g_nServerRemoteChecksum : 0;
				adv.numPlayers = g_pServer->GetNumClients();
				adv.numBots = g_pServer->GetNumFakeClients();
				adv.maxPlayers = GetAdvertisedMaxPlayers();
				adv.visibility = vis;
				adv.joinLocked = sv_match_join_locked.GetBool();
				adv.pingLocation = SteamPlatform::GetLocalPingLocationString();
				adv.region = SteamPlatform::GetLocalRegionTag();
				if (g_pCommonHostState && g_pCommonHostState->interval_per_tick > 0.0001f)
					adv.tickRate = static_cast<int>(std::lround(1.0f / g_pCommonHostState->interval_per_tick));

				SteamPlatform::UpdateHostedLobby(adv);
				g_HostMigration.OnListenServerActive(adv.map, adv.playlist, SteamPlatform::GetHostedLobbyID(), adv.netKey);

				// If we were elected as the lowest-ping listen host by Quick Match (or are a Party Leader
				// launching a match), broadcast our live Steam SDR server listing to waiting players!
				const uint64_t hostSteamId = SteamPlatform::GetSteamID();
				if (hostSteamId != 0)
				{
					SteamPlatform::ServerListing_t readyListing;
					const uint64_t hostedLid = SteamPlatform::GetHostedLobbyID();
					readyListing.serverId = hostedLid != 0
						? ("steam_lobby:" + std::to_string(hostedLid))
						: ("steam_gs:" + std::to_string(hostSteamId));
					readyListing.name = adv.name;
					readyListing.description = adv.description;
					readyListing.map = adv.map;
					readyListing.playlist = adv.playlist;
					readyListing.version = adv.version;
					readyListing.transport = adv.transport;
					readyListing.steamId = std::to_string(hostSteamId);
					readyListing.address = adv.ip;
					readyListing.port = adv.port;
					readyListing.netKey = adv.netKey;
					readyListing.checksum = adv.checksum;
					readyListing.numPlayers = adv.numPlayers;
					readyListing.maxPlayers = adv.maxPlayers;

					const SteamPlatform::QuickMatchState_t qm = SteamPlatform::GetQuickMatchState();
					if (qm.active && qm.weAreElectedHost)
					{
						SteamPlatform::NotifyQuickMatchHostReady(readyListing);
						s_bPublishedPartyHostTarget = true;
					}
					else if (!s_bPublishedPartyHostTarget)
					{
						// Direct listen-server launch (e.g. Firing Range or Private Match):
						// automatically pull our Steam Party members in with us!
						const SteamPlatform::PartyState_t party = SteamPlatform::GetPartyState();
						if (party.inParty && party.isLeader && party.members.size() > 1)
						{
							SteamPlatform::SetPartyTargetMatch(readyListing);
							s_bPublishedPartyHostTarget = true;
						}
					}
				}
			}
			else if (SteamPlatform::GetHostedLobbyID() != 0)
			{
				SteamPlatform::LeaveHostedLobby();
			}
		}

		// Ensure newly promoted migration host notifies surviving peers immediately
		// as soon as CServer becomes active (don't wait for the 2s lobby poll).
		if (isHostingMatch && g_HostMigration.IsMigrating())
		{
			const char* curPl = v_Playlists_GetCurrent();
			g_HostMigration.OnListenServerActive(
				g_pHostState->m_levelName,
				curPl ? curPl : "",
				SteamPlatform::GetHostedLobbyID(),
				g_pNetKey ? g_pNetKey->GetBase64NetKey() : "");
		}

		// Also notify waiting Quick Match peers immediately when elected host boots CServer.
		if (isHostingMatch && IsSteamInitialized())
		{
			const SteamPlatform::QuickMatchState_t qm = SteamPlatform::GetQuickMatchState();
			if (qm.active && qm.weAreElectedHost)
			{
				const uint64_t hostSteamId = SteamPlatform::GetSteamID();
				if (hostSteamId != 0)
				{
					SteamPlatform::ServerListing_t readyListing;
					const uint64_t hostedLid = SteamPlatform::GetHostedLobbyID();
					readyListing.serverId = hostedLid != 0
						? ("steam_lobby:" + std::to_string(hostedLid))
						: ("steam_gs:" + std::to_string(hostSteamId));
					readyListing.name = hostname ? hostname->GetString() : "Skyhook Match";
					readyListing.description = hostdesc.GetString();
					readyListing.map = g_pHostState->m_levelName;
					readyListing.playlist = v_Playlists_GetCurrent() ? v_Playlists_GetCurrent() : "";
					readyListing.version = SDK_VERSION;
					readyListing.transport = sv_steam_transport.GetBool() ? "steam" : "udp";
					readyListing.steamId = std::to_string(hostSteamId);
					readyListing.address = SanitizeAdvertisedHostIp(hostip ? hostip->GetString() : "");
					readyListing.port = static_cast<uint16_t>(hostport ? hostport->GetInt() : 37015);
					readyListing.netKey = g_pNetKey ? g_pNetKey->GetBase64NetKey() : "";
					readyListing.checksum = g_nServerRemoteChecksum ? *g_nServerRemoteChecksum : 0;
					readyListing.numPlayers = g_pServer->GetNumClients();
					readyListing.maxPlayers = GetAdvertisedMaxPlayers();
					SteamPlatform::NotifyQuickMatchHostReady(readyListing);
				}
			}
		}
	}
#endif // DEDICATED
#ifndef DEDICATED
	// Keep client snapshot/interpolation and command rates automatically synced to the
	// active server's tick interval (received via SVC_ServerInfo on remote join, or set
	// by CServer::SpawnServer on local host/lobby).
	if (g_pCommonHostState && g_pCommonHostState->interval_per_tick > 0.0001f)
	{
		static int s_LastSyncedTickRate = 0;
		const int activeTickRate = clamp(static_cast<int>(std::lround(1.0f / g_pCommonHostState->interval_per_tick)), 20, 120);
		if (activeTickRate != s_LastSyncedTickRate)
		{
			s_LastSyncedTickRate = activeTickRate;
			if (cl_updaterate_mp && cl_updaterate_mp->GetInt() != activeTickRate)
				cl_updaterate_mp->SetValue(activeTickRate);

			const int targetCmdRate = (std::max)(60, activeTickRate);
			if (cl_cmdrate && cl_cmdrate->GetInt() != targetCmdRate)
				cl_cmdrate->SetValue(targetCmdRate);

			const int minChanRate = (activeTickRate >= 100) ? 1048576 : (activeTickRate >= 50 ? 524288 : 0);
			if (minChanRate > 0 && rate_cvar && rate_cvar->GetInt() < minChanRate)
				rate_cvar->SetValue(minChanRate);
		}
	}

	// Periodic Steam Rich Presence update so friends see who is playing Skyhook
	// and which server they are hosting or joined to.
	{
		static double s_flLastRichPresenceUpdate = 0.0;
		if (IsSteamInitialized() && (flCurrentTime - s_flLastRichPresenceUpdate >= 2.0))
		{
			s_flLastRichPresenceUpdate = flCurrentTime;
			SteamPlatform::RichPresenceState_t rp;

			bool handledAsHost = false;
#ifndef CLIENT_DLL
			const bool isHostingMatch = g_pServer && g_pServer->IsActive()
				&& g_pHostState && g_pHostState->m_levelName[0]
				&& V_stricmp(g_pHostState->m_levelName, "mp_lobby") != 0;

			if (isHostingMatch)
			{
				handledAsHost = true;
				const int vis = pylon_host_visibility.GetInt();
				rp.inServer = true;
				rp.serverName = (hostname && hostname->GetString()[0]) ? hostname->GetString() : "Skyhook Match";
				rp.map = g_pHostState->m_levelName;
				rp.playlist = v_Playlists_GetCurrent() ? v_Playlists_GetCurrent() : "";

				if (vis > 0)
				{
					const uint64_t lobbyId = SteamPlatform::GetHostedLobbyID();
					const uint64_t mySteamId = SteamPlatform::GetSteamID();
					rp.lobbyId = lobbyId;
					rp.hostSteamId = mySteamId ? std::to_string(mySteamId) : std::string();
					rp.serverId = lobbyId != 0
						? ("steam_lobby:" + std::to_string(lobbyId))
						: (mySteamId != 0 ? ("steam_gs:" + rp.hostSteamId) : std::string());
					rp.transport = sv_steam_transport.GetBool() ? "steam" : "udp";
					rp.address = SanitizeAdvertisedHostIp(hostip ? hostip->GetString() : "");
					rp.port = hostport ? hostport->GetInt() : 37015;
					rp.netKey = g_pNetKey ? g_pNetKey->GetBase64NetKey() : "";
				}
			}
#endif // !CLIENT_DLL

			if (!handledAsHost)
			{
				const bool inRemoteMatch = g_pClientState && g_pClientState->IsActive()
					&& !g_pClientState->m_bInMpLobbyMenu
					&& g_pClientState->m_szLevelBaseName[0]
					&& V_stricmp(g_pClientState->m_szLevelBaseName, "mp_lobby") != 0;

				if (inRemoteMatch)
				{
					rp.inServer = true;
					NetGameServer_t joined;
					if (g_ServerListManager.GetJoinedServerPresence(joined))
					{
						rp.serverId = joined.serverId;
						rp.serverName = joined.name;
						rp.hostSteamId = joined.steamId;
						rp.address = joined.address;
						rp.port = joined.port;
						rp.netKey = joined.netKey;
						rp.transport = joined.transport;
						if (joined.serverId.rfind("steam_lobby:", 0) == 0)
							rp.lobbyId = std::strtoull(joined.serverId.c_str() + 12, nullptr, 10);
					}

					rp.map = g_pClientState->m_szLevelBaseName;
					const char* curPlaylist = v_Playlists_GetCurrent();
					if (curPlaylist && curPlaylist[0])
						rp.playlist = curPlaylist;
					else if (!joined.playlist.empty())
						rp.playlist = joined.playlist;

					if (rp.serverName.empty())
						rp.serverName = rp.map;
				}
				else
				{
					rp.inServer = false;
					g_ServerListManager.ClearJoinedServerPresence();
				}
			}

			SteamPlatform::UpdateClientRichPresence(rp);
		}
	}
#endif // !DEDICATED
#ifndef CLIENT_DLL
	RCONServer()->RunFrame();
#endif // !CLIENT_DLL
#ifndef DEDICATED
	RCONClient()->RunFrame();
#endif // !DEDICATED

	// Disable "warning C4611: interaction between '_setjmp' and C++ object destruction is non-portable"
#pragma warning(push)
#pragma warning(disable : 4611)
	if (setjmp(*host_abortserver))
	{
		g_pHostState->Init();
		return;
	}
#pragma warning(pop)
	else
	{
#ifndef CLIENT_DLL
		*g_bAbortServerSet = true;
#endif // !CLIENT_DLL
		while (true)
		{
			Cbuf_Execute();

			const HostStates_t oldState = g_pHostState->m_iCurrentState;
			switch (g_pHostState->m_iCurrentState)
			{
			case HostStates_t::HS_NEW_GAME:
			{
				g_pHostState->State_NewGame();
				break;
			}
			case HostStates_t::HS_CHANGE_LEVEL_SP:
			{
				g_pHostState->State_ChangeLevelSP();
				break;
			}
			case HostStates_t::HS_CHANGE_LEVEL_MP:
			{
				g_pHostState->State_ChangeLevelMP();
				break;
			}
			case HostStates_t::HS_RUN:
			{
				if (!g_pHostState->m_bActiveGame)
				{
					if (bResetIdleName)
					{
						g_pHostState->ResetLevelName();
						bResetIdleName = false;
					}
				}
				else // Reset idle name the next non-active frame.
				{
					bResetIdleName = true;
				}

				CHostState__State_Run(&g_pHostState->m_iCurrentState, flCurrentTime, flFrameTime);
				break;
			}
			case HostStates_t::HS_GAME_SHUTDOWN:
			{
				Msg(eDLL_T::ENGINE, "%s: Shutdown host game\n", __FUNCTION__);
#ifndef CLIENT_DLL
				if (g_pServer && g_pServer->IsActive() && Script_GetScriptHandle(SQCONTEXT::SERVER))
					Script_Execute("if (\"SkyhookPersistence_OnServerShutdown\" in getroottable()) SkyhookPersistence_OnServerShutdown()", SQCONTEXT::SERVER);
				g_HostMigration.OnListenServerShuttingDownGracefully();
				if (g_pServer && g_pServer->IsActive() && Script_GetScriptHandle(SQCONTEXT::SERVER))
					Script_Execute("if (\"GetPlayerArray\" in getroottable()) { foreach ( entity _p in GetPlayerArray() ) { if ( IsValid( _p ) ) _p.ClearParent() } }", SQCONTEXT::SERVER);
#endif // !CLIENT_DLL
				CHostState__State_GameShutDown(g_pHostState);
				break;
			}
			case HostStates_t::HS_RESTART:
			{
				Msg(eDLL_T::ENGINE, "%s: Restarting state machine\n", __FUNCTION__);
#ifndef DEDICATED
				v_CL_EndMovie();
#endif // !DEDICATED
				v_Stryder_SendOfflineRequest(); // We have hostnames nulled anyway.
				g_pEngine->SetNextState(IEngine::DLL_RESTART);
				break;
			}
			case HostStates_t::HS_SHUTDOWN:
			{
				Msg(eDLL_T::ENGINE, "%s: Shutdown state machine\n", __FUNCTION__);
#ifndef DEDICATED
				v_CL_EndMovie();
#endif // !DEDICATED
				v_Stryder_SendOfflineRequest(); // We have hostnames nulled anyway.
				g_pEngine->SetNextState(IEngine::DLL_CLOSE);
				break;
			}
			default:
			{
				break;
			}
			}

			// only do a single pass at HS_RUN per frame. All other states loop until they reach HS_RUN 
			if (oldState == HostStates_t::HS_RUN && (g_pHostState->m_iNextState != HostStates_t::HS_LOAD_GAME || !single_frame_shutdown_for_reload->GetBool()))
				break;

			// shutting down
			if (oldState == HostStates_t::HS_SHUTDOWN ||
				oldState == HostStates_t::HS_RESTART)
				break;
		}
	}
}

//-----------------------------------------------------------------------------
// Purpose: state machine initialization
//-----------------------------------------------------------------------------
void CHostState::Init(void)
{
	if (m_iNextState != HostStates_t::HS_SHUTDOWN)
	{
		if (m_iNextState == HostStates_t::HS_GAME_SHUTDOWN)
		{
#ifndef CLIENT_DLL
			if (g_pServer && g_pServer->IsActive() && Script_GetScriptHandle(SQCONTEXT::SERVER))
				Script_Execute("if (\"SkyhookPersistence_OnServerShutdown\" in getroottable()) SkyhookPersistence_OnServerShutdown()", SQCONTEXT::SERVER);
			g_HostMigration.OnListenServerShuttingDownGracefully();
			if (g_pServer && g_pServer->IsActive() && Script_GetScriptHandle(SQCONTEXT::SERVER))
				Script_Execute("if (\"GetPlayerArray\" in getroottable()) { foreach ( entity _p in GetPlayerArray() ) { if ( IsValid( _p ) ) _p.ClearParent() } }", SQCONTEXT::SERVER);
#endif // !CLIENT_DLL
			CHostState__State_GameShutDown(this);
		}
		else
		{
#ifndef DEDICATED
			if (g_pHLClient)
				g_pHLClient->SetSoundState(0);
#endif // !DEDICATED

			m_iCurrentState = HostStates_t::HS_RUN;
			if (m_iNextState != HostStates_t::HS_SHUTDOWN || !single_frame_shutdown_for_reload->GetInt())
				m_iNextState = HostStates_t::HS_RUN;
		}
	}
	m_flShortFrameTime = 1.0f;
	m_bActiveGame = false;
	m_bRememberLocation = false;
	m_bBackgroundLevel = false;
	m_bWaitingForConnection = false;
	m_levelName[0] = 0;
	m_landMarkName[0] = 0;
	m_mapGroupName[0] = 0;
	m_bSplitScreenConnect = false;
	m_bGameHasShutDownAndFlushedMemory = true;
	m_vecLocation.Init();
	m_angLocation.Init();
	m_iServerState = HostStates_t::HS_NEW_GAME;
}

//-----------------------------------------------------------------------------
// Purpose: state machine setup
//-----------------------------------------------------------------------------
void CHostState::Setup(void) 
{
	g_pHostState->LoadConfig();
#ifndef CLIENT_DLL
	g_BanSystem.LoadList();
#endif // !CLIENT_DLL
	ConVar_PurgeHostNames();

#ifndef DEDICATED
	g_HostMigration.SetClientMatchStateHook(
		[]() -> bool
		{
			if (!g_pClientState || !g_pClientState->IsConnected())
				return false;
			const char* lvl = g_pClientState->m_szLevelBaseName;
			return lvl && lvl[0] && V_stricmp(lvl, "mp_lobby") != 0 && V_stricmp(lvl, "no_map") != 0;
		});
#endif // !DEDICATED

#ifndef CLIENT_DLL
	LiveAPISystem()->Init();
	g_HostMigration.SetServerHooks(
		[]() -> bool
		{
			return g_pServer && g_pServer->IsActive();
		},
		[](std::vector<uint64_t>& outPeers)
		{
			outPeers.clear();
			if (!g_pServer || !g_pServer->IsActive())
				return;
			const uint64_t mySteamId = SteamPlatform::GetSteamID();
			for (int i = 0; i < g_pServer->GetMaxClients(); ++i)
			{
				CClient* pClient = g_pServer->GetClient(i);
				if (!pClient || !pClient->IsConnected() || pClient->IsFakeClient())
					continue;
				const uint64_t sid = pClient->GetNucleusID();
				if (sid != 0 && sid != mySteamId)
					outPeers.push_back(sid);
			}
		},
		[]()
		{
			if (Script_GetScriptHandle(SQCONTEXT::SERVER))
				Script_Execute("if (\"SkyhookMigration_FlushCheckpointNow\" in getroottable()) SkyhookMigration_FlushCheckpointNow()", SQCONTEXT::SERVER);
		});
#endif // !CLIENT_DLL

	if (CommandLine()->CheckParm("-norandomkey"))
	{
		// Change callbacks sets the default.
		net_useRandomKey.SetValue(0);
	}
	else
	{
		// Generate a random net key.
		NET_GenerateKey();
	}

#if !defined (DEDICATED) && !defined (CLIENT_DLL)
	// Parallel processing of 'C_BaseAnimating::SetupBones()' is currently
	// not supported on listen servers running the local client due to an
	// engine bug specific to S3 that still needs to be addressed. Remove
	// this once the issue has been solved:
	if (cl_threaded_bone_setup->GetBool())
	{
		cl_threaded_bone_setup->SetValue(false);
	}

	// Check if 'pvs_start_early' is set to run after threaded bone setup,
	// because threaded bone setup isn't supported on the listen server.
	// In this case we need to set to run after view setup (1).
	if (pvs_start_early->GetInt() == 2)
	{
		pvs_start_early->SetValue(1);
	}
#endif // !DEDICATED && !CLIENT_DLL

	ResetLevelName();
}

//-----------------------------------------------------------------------------
// Purpose: think
//-----------------------------------------------------------------------------
void CHostState::Think(void) const
{
#ifndef CLIENT_DLL
	static bool bInitialized = false;
	static CFastTimer statsTimer;
	static CFastTimer banListTimer;
#ifdef DEDICATED
	static CFastTimer pylonTimer;
#endif // DEDICATED
	static CFastTimer authTimer;

	if (!bInitialized) // Initialize clocks.
	{
		statsTimer.Start();
		banListTimer.Start();
#ifdef DEDICATED
		pylonTimer.Start();
#endif // DEDICATED
		authTimer.Start();

		bInitialized = true;
	}

	HostState_HandleAutoReload();

	if (statsTimer.GetDurationInProgress().GetSeconds() > host_statusRefreshRate.GetFloat())
	{
		SetConsoleTitleA(Format("%s - %d/%d Players (%s on %s) - %d%% Server CPU (%.3f msec on frame %d)",
			hostname->GetString(), g_pServer->GetNumClients(),
			gpGlobals->maxClients, v_Playlists_GetCurrent(), m_levelName,
			static_cast<int>(g_pServer->GetCPUUsage() * 100.0f), (g_pEngine->GetFrameTime() * 1000.0f),
			g_pServer->GetTick()).c_str());

		statsTimer.Start();
	}
	if (sv_globalBanlist.GetBool() &&
		banListTimer.GetDurationInProgress().GetSeconds() > sv_banlistRefreshRate.GetFloat())
	{
		SV_CheckClientsForBan();
		banListTimer.Start();
	}
#endif // !CLIENT_DLL
}

//-----------------------------------------------------------------------------
// Purpose: load and execute configuration files
//-----------------------------------------------------------------------------
void CHostState::LoadConfig(void) const
{
	if (CommandLine()->ParmValue("-launcher", 0) < 1) // Launcher level 1 indicates everything is handled from the commandline/launcher.
	{
		if (!CommandLine()->CheckParm("-devsdk"))
		{
			Cbuf_AddText(Cbuf_GetCurrentPlayer(), "exec system/autoexec.cfg\n", cmd_source_t::kCommandSrcCode);
#ifndef CLIENT_DLL
			Cbuf_AddText(Cbuf_GetCurrentPlayer(), "exec system/autoexec_server.cfg\n", cmd_source_t::kCommandSrcCode);
			Cbuf_AddText(Cbuf_GetCurrentPlayer(), "exec tools/rcon_server.cfg\n", cmd_source_t::kCommandSrcCode);
#endif //!CLIENT_DLL
#ifndef DEDICATED
			Cbuf_AddText(Cbuf_GetCurrentPlayer(), "exec system/autoexec_client.cfg\n", cmd_source_t::kCommandSrcCode);
			Cbuf_AddText(Cbuf_GetCurrentPlayer(), "exec tools/rcon_client.cfg\n", cmd_source_t::kCommandSrcCode);
#endif // !DEDICATED
		}
		else // Development configs.
		{
			Cbuf_AddText(Cbuf_GetCurrentPlayer(), "exec system/autoexec_dev.cfg\n", cmd_source_t::kCommandSrcCode);
#ifndef CLIENT_DLL
			Cbuf_AddText(Cbuf_GetCurrentPlayer(), "exec system/autoexec_server_dev.cfg\n", cmd_source_t::kCommandSrcCode);
			Cbuf_AddText(Cbuf_GetCurrentPlayer(), "exec tools/rcon_server_dev.cfg\n", cmd_source_t::kCommandSrcCode);
#endif //!CLIENT_DLL
#ifndef DEDICATED
			Cbuf_AddText(Cbuf_GetCurrentPlayer(), "exec system/autoexec_client_dev.cfg\n", cmd_source_t::kCommandSrcCode);
			Cbuf_AddText(Cbuf_GetCurrentPlayer(), "exec tools/rcon_client_dev.cfg\n", cmd_source_t::kCommandSrcCode);
#endif // !DEDICATED
		}
		if (CommandLine()->CheckParm("-offline"))
		{
#ifndef CLIENT_DLL
			Cbuf_AddText(Cbuf_GetCurrentPlayer(), "exec system/offline_server.cfg\n", cmd_source_t::kCommandSrcCode);
#endif //!CLIENT_DLL
#ifndef DEDICATED
			Cbuf_AddText(Cbuf_GetCurrentPlayer(), "exec system/offline_client.cfg\n", cmd_source_t::kCommandSrcCode);
#endif // !DEDICATED
		}
#ifndef CLIENT_DLL
		Cbuf_AddText(Cbuf_GetCurrentPlayer(), "exec liveapi.cfg\n", cmd_source_t::kCommandSrcCode);
#endif //!CLIENT_DLL
#ifndef DEDICATED
		Cbuf_AddText(Cbuf_GetCurrentPlayer(), "exec bind.cfg\n", cmd_source_t::kCommandSrcCode);
#endif // !DEDICATED
	}
}

//-----------------------------------------------------------------------------
// Purpose: set state machine
// Input  : newState  - 
//          clearNext - 
//-----------------------------------------------------------------------------
void CHostState::SetState(const HostStates_t newState)
{
	m_iCurrentState = newState;

	// If our next state isn't a shutdown, or its a forced shutdown then set
	// next state to run.
	if (m_iNextState != HostStates_t::HS_SHUTDOWN ||
		!host_hasIrreversibleShutdown->GetBool())
	{
		m_iNextState = newState;
	}
}

//-----------------------------------------------------------------------------
// Purpose: shutdown active game
//-----------------------------------------------------------------------------
void CHostState::GameShutDown(void)
{
	if (m_bActiveGame)
	{
#ifndef CLIENT_DLL
		g_pServerGameDLL->GameShutdown();
#endif // !CLIENT_DLL
		m_bActiveGame = false;
		ResetLevelName();
	}
}

//-----------------------------------------------------------------------------
// Purpose: initialize new game
//-----------------------------------------------------------------------------
void CHostState::State_NewGame(void)
{
	Msg(eDLL_T::ENGINE, "%s: Loading level: '%s'\n", __FUNCTION__, g_pHostState->m_levelName);

#ifndef CLIENT_DLL
	const bool bSplitScreenConnect = m_bSplitScreenConnect;
	m_bSplitScreenConnect = false;

	if (!g_pServerGameClients) // Init Game if it ain't valid.
	{
		SV_InitGameDLL();
	}
#endif // !CLIENT_DLL

#ifndef CLIENT_DLL
	LARGE_INTEGER time{};

	if (!CModelLoader__Map_IsValid(g_pModelLoader, m_levelName) // Check if map is valid and if we can start a new game.
		|| !v_Host_NewGame(m_levelName, nullptr, m_bBackgroundLevel, bSplitScreenConnect, time) || !g_pServerGameClients)
	{
		Error(eDLL_T::ENGINE, NO_ERROR, "%s: Level not valid\n", __FUNCTION__);
#ifndef DEDICATED
		SCR_EndLoadingPlaque();
#endif // !DEDICATED
		GameShutDown();
	}
#endif // !CLIENT_DLL

	Host_UpdateSessionID();
	SetState(HostStates_t::HS_RUN);
}

//-----------------------------------------------------------------------------
// Purpose: change singleplayer level
//-----------------------------------------------------------------------------
void CHostState::State_ChangeLevelSP(void)
{
	Msg(eDLL_T::ENGINE, "%s: Changing singleplayer level to: '%s'\n", __FUNCTION__, m_levelName);
	m_flShortFrameTime = 1.5f; // Set frame time.

	if (CModelLoader__Map_IsValid(g_pModelLoader, m_levelName)) // Check if map is valid and if we can start a new game.
	{
		v_Host_ChangeLevel(true, m_levelName, m_mapGroupName); // Call change level as singleplayer level.
	}
	else
	{
		Error(eDLL_T::ENGINE, NO_ERROR, "%s: Unable to find level: '%s'\n", __FUNCTION__, m_levelName);
	}

	Host_UpdateSessionID();
	SetState(HostStates_t::HS_RUN); // Set current state to run.
}

//-----------------------------------------------------------------------------
// Purpose: change multiplayer level
//-----------------------------------------------------------------------------
void CHostState::State_ChangeLevelMP(void)
{
	Msg(eDLL_T::ENGINE, "%s: Changing multiplayer level to: '%s'\n", __FUNCTION__, m_levelName);
	m_flShortFrameTime = 0.5f; // Set frame time.

#ifndef CLIENT_DLL
	if (g_pServer && g_pServer->IsActive() && Script_GetScriptHandle(SQCONTEXT::SERVER))
		Script_Execute("if (\"GetPlayerArray\" in getroottable()) { foreach ( entity _p in GetPlayerArray() ) { if ( IsValid( _p ) ) _p.ClearParent() } }", SQCONTEXT::SERVER);
	g_pServerGameDLL->LevelShutdown();
#endif // !CLIENT_DLL
	if (CModelLoader__Map_IsValid(g_pModelLoader, m_levelName)) // Check if map is valid and if we can start a new game.
	{
#ifndef DEDICATED
		if (!g_HostMigration.ShouldSuppressLoadingPlaque())
			g_pEngineVGui->EnabledProgressBarForNextLoad();
#endif // !DEDICATED
		v_Host_ChangeLevel(false, m_levelName, m_mapGroupName); // Call change level as multiplayer level.
	}
	else
	{
		Error(eDLL_T::ENGINE, NO_ERROR, "%s: Unable to find level: '%s'\n", __FUNCTION__, m_levelName);
	}

	Host_UpdateSessionID();
	SetState(HostStates_t::HS_RUN); // Set current state to run.
}

//-----------------------------------------------------------------------------
// Purpose: resets the level name
//-----------------------------------------------------------------------------
void CHostState::ResetLevelName(void)
{
	static const char* szNoMap = "no_map";
	Q_snprintf(const_cast<char*>(m_levelName), sizeof(m_levelName), "%s", szNoMap);
}

void VHostState::Detour(const bool bAttach) const
{
	DetourSetup(&CHostState__FrameUpdate, &CHostState::FrameUpdate, bAttach);
}

///////////////////////////////////////////////////////////////////////////////
CHostState* g_pHostState = nullptr;

#ifndef CLIENT_DLL
bool g_hostReloadState = false;
#endif // !CLIENT_DLL
